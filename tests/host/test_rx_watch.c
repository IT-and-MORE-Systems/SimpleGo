/* Host test (Phone 18t): a connection whose receive direction died is lost
 * (components/simplego_core/private_include/smp_rx_watch.h).
 *
 * The network task's loop is simulated on a virtual clock as it runs on
 * the device: a read with a 1 s timeout per turn, a PING every 30 s, the
 * watch noting every command written and every frame read. The relay is a
 * fault-injecting stand-in: it answers each command after a delay, and a
 * fault makes its answers (and every other frame) vanish while writes
 * still succeed, as in the Tor run d6-r2.
 *
 * Checks: "Connection lost" comes SMP_RX_DEAD_MS (plus at most one ping
 * interval) after the first unanswered PING; the reconnect gives a fresh
 * connection on which messages flow again; a relay that answers slowly
 * but within the limit is never cut; later PINGs never move the start of
 * the wait.
 *
 * Build: see build.sh. Prints one line per case and PASS or FAIL. */
#include "smp_rx_watch.h"

#include <stdio.h>
#include <string.h>

static int g_fail;

static void check(bool ok, const char *name) {
    printf("%-62s %s\n", name, ok ? "ok" : "FAILED");
    if (!ok) g_fail++;
}

#define PING_MS   30000
#define READ_MS    1000
#define MAXQ        64

typedef struct {
    int64_t due[MAXQ];       /* when an answer or message frame arrives */
    int n;
    int64_t answer_delay;    /* relay's answer time for a command */
    int64_t dead_from;       /* reads return nothing from here (0: never) */
    int64_t dead_until;      /* ... until here (0: until reconnect) */
} relay_t;

typedef struct {
    smp_rx_watch_t w;
    int64_t now, last_ping, first_unanswered_ping;
    int pings, frames, lost, reconnects, msgs_in;
    int64_t lost_at;
    relay_t r;
} sim_t;

static void push(relay_t *r, int64_t t) {
    if (r->n < MAXQ) r->due[r->n++] = t;
}

/* one frame due by now? (the read of one loop turn) */
static bool read_frame(sim_t *s, int64_t *t_out) {
    relay_t *r = &s->r;
    bool dead = r->dead_from && s->now >= r->dead_from &&
                (r->dead_until == 0 || s->now < r->dead_until);
    int best = -1;
    for (int i = 0; i < r->n; i++)
        if (r->due[i] <= s->now && (best < 0 || r->due[i] < r->due[best])) best = i;
    if (best < 0) return false;
    *t_out = r->due[best];
    r->due[best] = r->due[--r->n];
    return !dead;            /* a dead receive direction drops the frame */
}

static void write_cmd(sim_t *s) {
    smp_rx_watch_sent(&s->w, s->now);
    push(&s->r, s->now + s->r.answer_delay);
}

static void reconnect(sim_t *s) {
    memset(&s->w, 0, sizeof(s->w));
    s->r.n = 0;
    s->last_ping = s->now;   /* the task's ping tick is reset; first PING after 30 s */
    s->first_unanswered_ping = 0;
    s->reconnects++;
    if (s->r.dead_until == 0) s->r.dead_from = 0;   /* a new stream works */
}

/* Run the loop until end_ms. msg_every: the relay delivers a message frame
 * this often (0: none). */
static void run(sim_t *s, int64_t end_ms, int64_t msg_every, bool stop_at_lost) {
    int64_t next_msg = msg_every ? s->now + msg_every : 0;
    while (s->now < end_ms) {
        s->now += READ_MS;
        if (next_msg && s->now >= next_msg) {
            push(&s->r, s->now);
            next_msg += msg_every;
        }
        int64_t t;
        int got = 0;
        while (read_frame(s, &t)) { got++; }
        if (got) {
            smp_rx_watch_received(&s->w);
            s->frames += got;
            s->msgs_in += got;
            s->first_unanswered_ping = 0;
        } else if (smp_rx_watch_dead(&s->w, s->now, SMP_RX_DEAD_MS)) {
            s->lost++;
            s->lost_at = s->now;
            if (stop_at_lost) return;
            reconnect(s);
            continue;
        }
        if (s->now - s->last_ping >= PING_MS) {
            if (!s->first_unanswered_ping) s->first_unanswered_ping = s->now;
            write_cmd(s);
            s->last_ping = s->now;
            s->pings++;
        }
    }
}

static void sim_init(sim_t *s, int64_t answer_delay) {
    memset(s, 0, sizeof(*s));
    s->r.answer_delay = answer_delay;
}

int main(void) {
    sim_t s;

    /* the watch alone */
    smp_rx_watch_t w = {0};
    check(!smp_rx_watch_dead(&w, 1000000, SMP_RX_DEAD_MS) && smp_rx_watch_waiting(&w, 5) == 0,
          "watch: nothing sent, never dead");
    smp_rx_watch_sent(&w, 1000);
    smp_rx_watch_sent(&w, 31000);        /* a later PING does not move it */
    check(w.since_ms == 1000 && smp_rx_watch_waiting(&w, 61000) == 60000 &&
          smp_rx_watch_dead(&w, 61000, SMP_RX_DEAD_MS) && !smp_rx_watch_dead(&w, 60999, SMP_RX_DEAD_MS),
          "watch: counts from the first unanswered command");
    smp_rx_watch_received(&w);
    check(!smp_rx_watch_dead(&w, 999999, SMP_RX_DEAD_MS), "watch: any byte received clears it");
    smp_rx_watch_sent(&w, 0);
    check(w.since_ms != 0, "watch: a command at time 0 still counts");
    check(SMP_RX_DEAD_MS == 60000, "limit: 60 s by default (Kconfig SIMPLEGO_RX_DEAD_SEC)");

    /* 1. reads stop while writes succeed: lost 60 s (+ at most one ping
     * interval) after the first unanswered PING, then a reconnect */
    sim_init(&s, 800);
    run(&s, 120000, 7000, false);
    int msgs_before = s.msgs_in;
    s.r.dead_from = s.now;               /* from here every frame vanishes */
    int64_t fault_at = s.now;
    int pings_at_fault = s.pings;
    run(&s, s.now + 400000, 7000, true);
    int64_t first_ping = s.first_unanswered_ping;
    int64_t after = s.lost_at - first_ping;
    printf("    fault at %lld s, first unanswered PING at %lld s, lost at %lld s (+%lld s), "
           "%d PING(s) into the dead stream\n",
           (long long)fault_at / 1000, (long long)first_ping / 1000, (long long)s.lost_at / 1000,
           (long long)after / 1000, s.pings - pings_at_fault);
    check(msgs_before > 10 && s.lost == 1, "dead receive: lost once, messages flowed before");
    check(first_ping >= fault_at && after >= SMP_RX_DEAD_MS && after <= SMP_RX_DEAD_MS + PING_MS,
          "dead receive: lost 60 s (+<= 30 s) after the first unanswered PING");
    check(s.lost_at - fault_at <= SMP_RX_DEAD_MS + 2 * PING_MS,
          "dead receive: lost at most 120 s after the fault");
    reconnect(&s);
    int in = s.msgs_in;
    run(&s, s.now + 120000, 7000, false);
    check(s.reconnects == 1 && s.lost == 1 && s.msgs_in - in >= 15,
          "after the reconnect: messages flow again, no second loss");

    /* 2. without the watch (old behaviour) the same stall never ended:
     * 16 minutes, 32 PINGs (Tor run d6-r2) - here the watch cuts it */
    sim_init(&s, 800);
    s.r.dead_from = 60000;
    run(&s, 60000 + 16 * 60000, 0, false);
    check(s.lost >= 1 && s.reconnects >= 1, "16-minute stall: cut, not 32 PINGs into it");

    /* 3. slow but working: the relay answers every command after 50 s,
     * no other traffic, for 30 minutes: never cut */
    sim_init(&s, 50000);
    run(&s, 30 * 60000, 0, false);
    check(s.lost == 0 && s.frames > 0, "slow relay, answers after 50 s: never cut (30 min)");
    sim_init(&s, 59000);
    run(&s, 30 * 60000, 0, false);
    check(s.lost == 0, "slow relay, answers after 59 s: never cut");
    sim_init(&s, 59000);
    run(&s, 30 * 60000, 20000, false);
    check(s.lost == 0, "slow relay with message traffic: never cut");
    sim_init(&s, 62000);
    run(&s, 10 * 60000, 0, false);
    check(s.lost >= 1, "a relay answering after 62 s is cut (limit 60 s)");

    /* 4. a short stall within the limit is not a loss */
    sim_init(&s, 800);
    s.r.dead_from = 100000;
    s.r.dead_until = 140000;             /* 40 s without frames */
    run(&s, 400000, 0, false);
    check(s.lost == 0, "a 40 s gap in the receive direction: not a loss");

    printf("%s (%d failed)\n", g_fail ? "FAIL" : "PASS", g_fail);
    return g_fail ? 1 : 0;
}
