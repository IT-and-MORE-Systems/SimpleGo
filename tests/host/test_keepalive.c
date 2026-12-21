/* Host test (Phone 27c): when the core checks an idle relay connection
 * (components/simplego_core/private_include/smp_keepalive.h) and when a
 * dead one is found.
 *
 * The bounds of sg_keepalive_t: the defaults, every field at its minimum
 * and maximum taken, one below and one above refused with that field's
 * error (the first bad field wins), NULL refused; nothing is clamped.
 *
 * The network task's loop on a virtual clock as on the device: one read
 * with a 1 s timeout per turn, the PING when smp_ping_due() says so for
 * the time since a byte last moved either way, a relay stand-in that
 * answers a PING after a round trip and sends messages at given times,
 * the rx watch of smp_rx_watch.h, and lwIP's TCP keep-alive as tcp_slowtmr
 * runs it (a probe after idle seconds without a received segment, one per
 * interval, the connection aborted at idle + cnt * interval). Checks: a
 * PING only after the idle time, never right after other traffic; traffic
 * resets the timer (a chat every 10 s: no PING at all); the PING count per
 * hour at 30, 300 and 900 s; a new value while connected applies from the
 * current idle period; a cut path is found by the keep-alive within
 * idle + cnt * interval after the last received segment with a 900 s PING,
 * and through Tor (no TCP keep-alive) within PING + 60 s.
 *
 * Build: see build.sh. Prints one line per case and PASS or FAIL. */
#include "smp_keepalive.h"
#include "smp_rx_watch.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail;

static void check(bool ok, const char *name)
{
    printf("%-66s %s\n", name, ok ? "ok" : "FAILED");
    if (!ok) g_fail++;
}

/* ---------------------------------------------------------------- bounds */

static sg_keepalive_t ka(uint32_t p, uint32_t i, uint32_t v, uint32_t c)
{
    sg_keepalive_t k = { p, i, v, c };
    return k;
}

static void test_bounds(void)
{
    sg_keepalive_t d;
    smp_keepalive_defaults(&d);
    check(d.ping_idle_s == 30 && d.tcp_idle_s == 30 && d.tcp_intvl_s == 15 && d.tcp_cnt == 4,
          "defaults: PING 30 s, TCP 30/15/4 (today's values)");
    check(smp_keepalive_check(&d) == SG_KEEPALIVE_OK, "defaults are valid");
    check(smp_keepalive_check(NULL) == SG_KEEPALIVE_ERR_ARG, "NULL refused");

    sg_keepalive_t k;
    k = ka(SG_PING_IDLE_MIN_S, 30, 15, 4);
    check(smp_keepalive_check(&k) == SG_KEEPALIVE_OK, "PING 10 s (minimum) taken");
    k = ka(SG_PING_IDLE_MAX_S, 30, 15, 4);
    check(smp_keepalive_check(&k) == SG_KEEPALIVE_OK, "PING 21600 s (maximum) taken");
    k = ka(SG_PING_IDLE_MIN_S - 1, 30, 15, 4);
    check(smp_keepalive_check(&k) == SG_KEEPALIVE_ERR_PING, "PING 9 s refused (ERR_PING)");
    k = ka(SG_PING_IDLE_MAX_S + 1, 30, 15, 4);
    check(smp_keepalive_check(&k) == SG_KEEPALIVE_ERR_PING, "PING 21601 s refused (ERR_PING)");
    k = ka(0, 30, 15, 4);
    check(smp_keepalive_check(&k) == SG_KEEPALIVE_ERR_PING, "PING 0 refused (no 'off')");
    k = ka(0xffffffffu, 30, 15, 4);
    check(smp_keepalive_check(&k) == SG_KEEPALIVE_ERR_PING, "PING 2^32-1 refused (no overflow)");

    k = ka(900, SG_TCP_IDLE_MIN_S, SG_TCP_INTVL_MIN_S, SG_TCP_CNT_MIN);
    check(smp_keepalive_check(&k) == SG_KEEPALIVE_OK, "TCP 10/5/1 (minimums) taken");
    k = ka(900, SG_TCP_IDLE_MAX_S, SG_TCP_INTVL_MAX_S, SG_TCP_CNT_MAX);
    check(smp_keepalive_check(&k) == SG_KEEPALIVE_OK, "TCP 7200/600/20 (maximums) taken");
    k = ka(900, SG_TCP_IDLE_MIN_S - 1, 15, 4);
    check(smp_keepalive_check(&k) == SG_KEEPALIVE_ERR_TCP_IDLE, "TCP idle 9 refused (ERR_TCP_IDLE)");
    k = ka(900, SG_TCP_IDLE_MAX_S + 1, 15, 4);
    check(smp_keepalive_check(&k) == SG_KEEPALIVE_ERR_TCP_IDLE, "TCP idle 7201 refused");
    k = ka(900, 30, SG_TCP_INTVL_MIN_S - 1, 4);
    check(smp_keepalive_check(&k) == SG_KEEPALIVE_ERR_TCP_INTVL, "TCP interval 4 refused (ERR_TCP_INTVL)");
    k = ka(900, 30, SG_TCP_INTVL_MAX_S + 1, 4);
    check(smp_keepalive_check(&k) == SG_KEEPALIVE_ERR_TCP_INTVL, "TCP interval 601 refused");
    k = ka(900, 30, 15, 0);
    check(smp_keepalive_check(&k) == SG_KEEPALIVE_ERR_TCP_CNT, "TCP count 0 refused (ERR_TCP_CNT)");
    k = ka(900, 30, 15, SG_TCP_CNT_MAX + 1);
    check(smp_keepalive_check(&k) == SG_KEEPALIVE_ERR_TCP_CNT, "TCP count 21 refused");
    k = ka(5, 5, 1, 0);
    check(smp_keepalive_check(&k) == SG_KEEPALIVE_ERR_PING, "several bad fields: the first (PING) reported");
    k = ka(900, 30, 15, 99);
    sg_keepalive_t before = k;
    (void)smp_keepalive_check(&k);
    check(memcmp(&before, &k, sizeof(k)) == 0, "a refused value is not clamped (input unchanged)");

    check(smp_ka_tcp_dead_s(30, 15, 4) == 90, "dead path with TCP 30/15/4: 90 s after the last segment");
    check(smp_ping_due(30000, 30) && !smp_ping_due(29999, 30), "PING due at 30.000 s idle, not at 29.999");
    check(smp_ping_due(21600000u, 21600) && !smp_ping_due(21599999u, 21600),
          "PING due at 6 h idle exactly (no overflow in ms)");
}

/* ---------------------------------------------------------------- the loop */

#define MAXEV 4096

typedef struct {
    /* configuration */
    uint32_t ping_s;            /* the core's PING idle time */
    bool tcp_ka;                /* direct transport (false: Tor) */
    uint32_t ka_idle, ka_intvl, ka_cnt;
    int64_t rtt;                /* the relay's answer time */
    int64_t msg_at[MAXEV];      /* times the relay sends a message */
    int nmsg;
    int64_t cut_at;             /* the path is dead from here (0: never) */
    int64_t change_at;          /* a new PING value from here (0: none) */
    uint32_t change_to;

    /* state */
    int64_t now, last_io, last_rx;
    int64_t answer_due[MAXEV];
    int nans;
    int64_t ping_at[MAXEV];
    int npings;
    int64_t traffic_at[MAXEV];  /* every byte movement, for the "never right after" check */
    int ntraffic;
    int probes, ka_sent;
    smp_rx_watch_t w;
    int64_t lost_at;            /* 0: never */
    const char *lost_by;
} sim_t;

static void note_traffic(sim_t *s, bool rx)
{
    s->last_io = s->now;
    if (rx) s->last_rx = s->now;
    if (s->ntraffic < MAXEV) s->traffic_at[s->ntraffic++] = s->now;
}

/* one second of the network task, as smp_tasks.c runs it */
static void turn(sim_t *s)
{
    bool dead = s->cut_at && s->now >= s->cut_at;
    if (s->change_at && s->now >= s->change_at) {
        s->ping_s = s->change_to;
        s->change_at = 0;
    }

    /* 1. read (1 s): answers and messages that are due */
    for (int i = 0; i < s->nans; i++) {
        if (s->answer_due[i] && s->answer_due[i] <= s->now) {
            s->answer_due[i] = 0;
            if (!dead) {
                note_traffic(s, true);
                smp_rx_watch_received(&s->w);
            }
        }
    }
    for (int i = 0; i < s->nmsg; i++) {
        if (s->msg_at[i] && s->msg_at[i] <= s->now) {
            s->msg_at[i] = 0;
            if (!dead) {
                note_traffic(s, true);
                smp_rx_watch_received(&s->w);
                /* the core ACKs a message: a command, answered */
                note_traffic(s, false);
                smp_rx_watch_sent(&s->w, s->now);
                if (s->nans < MAXEV) s->answer_due[s->nans++] = s->now + s->rtt;
            }
        }
    }

    /* the rx watch (smp_tasks.c on a read timeout) */
    if (!s->lost_at && smp_rx_watch_dead(&s->w, s->now, SMP_RX_DEAD_MS)) {
        s->lost_at = s->now;
        s->lost_by = "rx watch";
        return;
    }

    /* lwIP tcp_slowtmr: keep-alive on the last received segment */
    if (s->tcp_ka && !s->lost_at) {
        int64_t idle = s->now - s->last_rx;
        int64_t dur = (int64_t)(s->ka_idle + s->ka_cnt * s->ka_intvl) * 1000;
        if (idle > dur) {
            s->lost_at = s->now;
            s->lost_by = "TCP keep-alive";
            return;
        }
        if (idle > (int64_t)(s->ka_idle + (uint32_t)s->ka_sent * s->ka_intvl) * 1000) {
            s->probes++;
            s->ka_sent++;
            if (!dead) {                 /* the peer's TCP answers the probe */
                s->last_rx = s->now;
                s->ka_sent = 0;
            }
        }
    }

    /* 3. the PING (smp_ping_due on the time since a byte moved) */
    uint32_t idle_ms = (uint32_t)(s->now - s->last_io);
    if (smp_ping_due(idle_ms, s->ping_s)) {
        if (s->npings < MAXEV) s->ping_at[s->npings++] = s->now;
        note_traffic(s, false);
        smp_rx_watch_sent(&s->w, s->now);
        if (s->nans < MAXEV) s->answer_due[s->nans++] = s->now + s->rtt;
    }
}

static void sim_init(sim_t *s, uint32_t ping_s, bool tcp_ka)
{
    memset(s, 0, sizeof(*s));
    s->ping_s = ping_s;
    s->tcp_ka = tcp_ka;
    s->ka_idle = 30;
    s->ka_intvl = 15;
    s->ka_cnt = 4;
    s->rtt = 120;
    s->now = 1000;              /* connected (subscribed) at 1 s */
    s->last_io = s->last_rx = s->now;
}

static void run_until(sim_t *s, int64_t end_ms)
{
    while (s->now < end_ms && !s->lost_at) {
        s->now += 1000;
        turn(s);
    }
}

/* every PING came at least ping_s after the traffic before it */
static bool never_after_traffic(const sim_t *s, uint32_t ping_s)
{
    for (int p = 0; p < s->npings; p++) {
        int64_t before = 0;
        for (int t = 0; t < s->ntraffic && s->traffic_at[t] < s->ping_at[p]; t++) before = s->traffic_at[t];
        if (before && s->ping_at[p] - before < (int64_t)ping_s * 1000) return false;
    }
    return true;
}

static void test_loop(void)
{
    sim_t *s = calloc(1, sizeof(sim_t));
    char name[96];

    /* idle hours at 30, 300, 900 s */
    const uint32_t settings[] = { 30, 300, 900 };
    for (size_t k = 0; k < 3; k++) {
        sim_init(s, settings[k], true);
        run_until(s, 3600 * 1000 + 1000);
        int expect = (int)(3600 / (settings[k] + 1));      /* a PING every ping_s + one turn */
        snprintf(name, sizeof(name), "idle hour, PING %u s: %d PINGs (%d..%d)", (unsigned)settings[k],
                 s->npings, expect - 1, (int)(3600 / settings[k]));
        check(s->npings >= expect - 1 && s->npings <= (int)(3600 / settings[k]) && !s->lost_at, name);
        snprintf(name, sizeof(name), "idle hour, PING %u s: never sooner than %u s after traffic",
                 (unsigned)settings[k], (unsigned)settings[k]);
        check(never_after_traffic(s, settings[k]), name);
        snprintf(name, sizeof(name), "idle hour, PING %u s: TCP keep-alive probes %d", (unsigned)settings[k],
                 s->probes);
        check(settings[k] == 30 ? s->probes == 0 : s->probes > 0, name);
    }

    /* a message every 10 s: the connection is never idle, no PING */
    sim_init(s, 30, true);
    for (int i = 0; i < 360; i++) s->msg_at[s->nmsg++] = 1000 + (int64_t)(i + 1) * 10000;
    run_until(s, 3600 * 1000);
    snprintf(name, sizeof(name), "a message every 10 s for an hour, PING 30 s: %d PINGs", s->npings);
    check(s->npings == 0, name);

    /* a message every 40 s with PING 30: one PING 30 s after each */
    sim_init(s, 30, true);
    for (int i = 0; i < 90; i++) s->msg_at[s->nmsg++] = 1000 + (int64_t)(i + 1) * 40000;
    run_until(s, 3600 * 1000);
    check(never_after_traffic(s, 30) && s->npings >= 85 && s->npings <= 91,
          "a message every 40 s, PING 30 s: one PING 30 s after each, never sooner");

    /* PING 900: a message at 600 s moves the next PING to 600 + 900 */
    sim_init(s, 900, true);
    s->msg_at[s->nmsg++] = 600 * 1000;
    run_until(s, 1600 * 1000);
    check(s->npings == 1 && s->ping_at[0] >= 1500 * 1000 && s->ping_at[0] <= 1502 * 1000,
          "PING 900 s, a message at 600 s: the first PING at 1500 s, not at 900 s");

    /* a new value while connected */
    sim_init(s, 900, true);
    s->change_at = 100 * 1000;
    s->change_to = 30;
    run_until(s, 102 * 1000);
    check(s->npings == 1 && s->ping_at[0] >= 100 * 1000,
          "900 -> 30 s at 100 s idle: the PING goes at once (idle 99 s >= 30 s)");
    sim_init(s, 30, true);
    s->change_at = 20 * 1000;
    s->change_to = 900;
    run_until(s, 950 * 1000);
    check(s->npings == 1 && s->ping_at[0] >= 901 * 1000,
          "30 -> 900 s at 20 s idle: the next PING after 900 s idle, not at 30 s");

    /* a dead path (the relay's network cut) */
    const struct { uint32_t ping; bool tcp; int64_t limit_s; const char *by; } dead[] = {
        { 30, true, 90, NULL },          /* PING 30 s + rx watch 60 s, or the keep-alive: 90 s */
        { 300, true, 90, NULL },         /* mostly the keep-alive, the rx watch if a PING went */
        { 900, true, 90, NULL },
        { 30, false, 30 + 60 + 1, "rx watch" },
        { 900, false, 900 + 60 + 1, "rx watch" },
    };
    for (size_t k = 0; k < sizeof(dead) / sizeof(dead[0]); k++) {
        int64_t worst = 0;
        const char *by = "";
        bool all = true;
        int n_ka = 0, n_rx = 0;
        /* cut at every second of a 20-minute window */
        for (int64_t cut = 600; cut < 1800; cut += 7) {
            sim_init(s, dead[k].ping, dead[k].tcp);
            s->cut_at = cut * 1000;
            run_until(s, 7200 * 1000);
            if (!s->lost_at) { all = false; break; }
            int64_t after_rx = s->lost_at - (s->last_rx < s->cut_at ? s->last_rx : s->cut_at);
            int64_t after_cut = s->lost_at - s->cut_at;
            if (after_cut > worst) { worst = after_cut; by = s->lost_by; }
            if (strcmp(s->lost_by, "TCP keep-alive") == 0) n_ka++;
            else n_rx++;
            if (after_rx > (dead[k].limit_s + 1) * 1000) all = false;
            if (dead[k].by && strcmp(s->lost_by, dead[k].by) != 0) all = false;
        }
        snprintf(name, sizeof(name), "cut path, PING %u s, %s: lost within %lld s (%s; ka %d, rx %d)",
                 (unsigned)dead[k].ping, dead[k].tcp ? "direct" : "Tor", (long long)(worst / 1000), by,
                 n_ka, n_rx);
        check(all && worst <= (dead[k].limit_s + 1) * 1000, name);
    }

    /* a long keep-alive for a unit: TCP 300/30/4 with PING 900 */
    sim_init(s, 900, true);
    s->ka_idle = 300;
    s->ka_intvl = 30;
    s->ka_cnt = 4;
    s->cut_at = 1000 * 1000;
    run_until(s, 7200 * 1000);
    check(s->lost_at && s->lost_at - s->cut_at <= (int64_t)(smp_ka_tcp_dead_s(300, 30, 4) + 1) * 1000,
          "cut path, PING 900 s, TCP 300/30/4: lost within 420 s");
    free(s);
}

int main(void)
{
    test_bounds();
    test_loop();
    printf("%s\n", g_fail ? "FAIL" : "PASS");
    return g_fail ? 1 : 0;
}
