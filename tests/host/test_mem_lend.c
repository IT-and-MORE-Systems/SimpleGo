/**
 * test_mem_lend.c - Phone 19d: lending the shared block (sg_mem_arena.c,
 * sg_mem_lend) to a borrower (Tor's start) and getting it back.
 *
 * Runs the real sg_mem_arena.c on a PC (stub_arena/: pthreads for the
 * critical sections and the semaphore). The borrower is a thread that
 * hands the block back when it is asked (or never, in one case). Checks:
 * one lend at a time; page change and decoder takes fail while lent and
 * never reach the borrower; the return zeroes every byte; a calculation's
 * Argon2id, the lock's wipe and sg_mem_reclaim() get it back at once; a
 * borrower that never returns leaves the block lent and nothing stuck.
 * Prints one line per case and PASS or FAIL.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include <stdio.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>
#include "sg_mem.h"

void *sg_argon2_mmap(void *addr, size_t len, int prot, int flags, int fd, long off);
int sg_argon2_munmap(void *p, size_t len);

static int s_fail;
#define CHECK(c, ...) do { if (!(c)) { s_fail++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); \
    printf(__VA_ARGS__); printf("\n"); } } while (0)

#define SZ (1024 * 1024)

static bool all_zero(const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++) if (p[i]) return false;
    return true;
}

/* ---- the borrower: a thread that returns the block when asked ---- */

static pthread_mutex_t s_m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_c = PTHREAD_COND_INITIALIZER;
static int s_asked;             /* reclaim callbacks */
static bool s_obey = true;      /* returns when asked */
static bool s_quit;

static void borrower_asked(void *ctx)
{
    CHECK(ctx == (void *)0x5a, "ctx passed through");
    pthread_mutex_lock(&s_m);
    s_asked++;
    pthread_cond_broadcast(&s_c);
    pthread_mutex_unlock(&s_m);
}

static void *borrower(void *arg)
{
    (void)arg;
    int seen = 0;
    pthread_mutex_lock(&s_m);
    while (!s_quit) {
        if (s_asked > seen) {
            seen = s_asked;
            if (s_obey) {
                pthread_mutex_unlock(&s_m);
                usleep(20000);          /* it stops what uses the block */
                sg_mem_lend_return();
                pthread_mutex_lock(&s_m);
            }
        }
        pthread_cond_wait(&s_c, &s_m);
    }
    pthread_mutex_unlock(&s_m);
    return NULL;
}

static uint8_t *lend_dirty(void)
{
    size_t n = 0;
    uint8_t *b = sg_mem_lend(&n, borrower_asked, (void *)0x5a);
    CHECK(b && n == SZ, "lent (%p, %u)", (void *)b, (unsigned)n);
    if (b) memset(b, 0xA5, n);          /* Tor's start writes all of it */
    return b;
}

int main(void)
{
    pthread_t th;
    CHECK(sg_mem_lend(NULL, NULL, NULL) == NULL, "nothing to lend before the reserve");
    CHECK(sg_mem_arena_reserve(SZ, false), "reserve");
    uint8_t *base = sg_mem_arena_take(SG_ARENA_UI, 0);
    CHECK(base, "the block itself");
    sg_mem_arena_give(SG_ARENA_UI, 0);
    pthread_create(&th, NULL, borrower, NULL);

    printf("case 1: lend, one borrower at a time\n");
    uint8_t *b = lend_dirty();
    CHECK(b == base, "the block's base");
    CHECK(sg_mem_lent() && sg_mem_arena_holder() == SG_ARENA_LENT, "lent");
    CHECK(sg_mem_lend(NULL, NULL, NULL) == NULL, "a second lend fails");

    printf("case 2: page change and decoder while lent\n");
    CHECK(sg_mem_arena_take(SG_ARENA_UI, 0) == NULL, "page change gets nothing");
    CHECK(sg_mem_arena_take(SG_ARENA_DECODE, 60) == NULL, "decoder gets nothing");
    CHECK(s_asked == 0, "the borrower was not asked (%d)", s_asked);
    CHECK(!sg_mem_arena_wanted(), "no waiter left behind");

    printf("case 3: the borrower returns it (Tor ready)\n");
    int64_t us = sg_mem_lend_return();
    CHECK(us > 0, "returned");
    CHECK(!sg_mem_lent() && sg_mem_arena_holder() == SG_ARENA_NONE, "free");
    CHECK(all_zero(base, SZ), "every byte zeroed");
    CHECK(sg_mem_lend_return() == 0, "a second return does nothing");
    b = sg_mem_arena_take(SG_ARENA_UI, 0);
    CHECK(b == base, "page change gets it again");
    CHECK(sg_mem_lend(NULL, NULL, NULL) == NULL, "no lend while held");
    sg_mem_arena_give(SG_ARENA_UI, 0);

    printf("case 4: a calculation check (Argon2id) while lent\n");
    lend_dirty();
    void *a = sg_argon2_mmap(NULL, SZ, 0, 0, -1, 0);
    CHECK(a == base, "Argon2id got the block (%p)", a);
    CHECK(s_asked == 1, "the borrower was asked once (%d)", s_asked);
    CHECK(all_zero(base, SZ), "the borrower's bytes zeroed before Argon2id");
    memset(base, 0x3C, SZ);
    sg_argon2_munmap(a, SZ);
    CHECK(all_zero(base, SZ) && sg_mem_arena_holder() == SG_ARENA_NONE, "Argon2id's bytes zeroed, free");

    printf("case 5: the lock's wipe while lent\n");
    lend_dirty();
    int64_t w = sg_mem_arena_wipe(1000);
    CHECK(w >= 0, "wiped (%lld)", (long long)w);
    CHECK(s_asked == 2, "asked (%d)", s_asked);
    CHECK(all_zero(base, SZ) && sg_mem_arena_holder() == SG_ARENA_NONE, "zero and free");
    CHECK(!sg_mem_arena_wanted(), "no waiter left");

    printf("case 6: sg_mem_reclaim while lent\n");
    lend_dirty();
    CHECK(sg_mem_reclaim(1000), "back");
    CHECK(all_zero(base, SZ) && !sg_mem_lent(), "zero, not lent");
    CHECK(!sg_mem_arena_wanted(), "no waiter left");
    b = sg_mem_arena_take(SG_ARENA_UI, 0);
    CHECK(b == base, "page change gets it after the reclaim");
    sg_mem_arena_give(SG_ARENA_UI, 0);
    CHECK(sg_mem_reclaim(10), "nothing lent: true at once");

    printf("case 7: a borrower that never returns\n");
    s_obey = false;
    lend_dirty();
    CHECK(!sg_mem_reclaim(100), "not back in time");
    CHECK(sg_mem_lent(), "still lent");
    CHECK(!sg_mem_arena_wanted(), "no waiter stuck");
    CHECK(sg_mem_arena_wipe(100) < 0, "the wipe does not touch a lent block");
    CHECK(!sg_mem_arena_wanted(), "no waiter stuck after the wipe");
    sg_mem_lend_return();
    CHECK(all_zero(base, SZ) && !sg_mem_lent(), "a late return still zeroes");
    b = sg_mem_arena_take(SG_ARENA_UI, 0);
    CHECK(b == base, "page change after the late return");
    sg_mem_arena_give(SG_ARENA_UI, 0);
    s_obey = true;

    printf("case 8: the page images hold it, cleared for a lend\n");
    b = sg_mem_arena_take(SG_ARENA_UI, 0);
    CHECK(b == base, "page change holds it");
    CHECK(sg_mem_lend(NULL, NULL, NULL) == NULL, "no lend while held");
    sg_mem_arena_give(SG_ARENA_UI, 0);      /* as its reclaim callback would */
    CHECK(sg_mem_arena_reclaim(SG_ARENA_LENT, 100), "cleared");
    CHECK(sg_mem_lend(NULL, borrower_asked, (void *)0x5a) == base, "lent after the clear");
    CHECK(!sg_mem_arena_wanted(), "no waiter left");
    sg_mem_lend_return();

    sg_mem_lend_stats_t st;
    sg_mem_lend_stats(&st);
    printf("stats: lends %u, returns %u, reclaims %u (failed %u)\n", (unsigned)st.lends,
           (unsigned)st.returns, (unsigned)st.reclaims, (unsigned)st.reclaim_fails);
    CHECK(st.lends == 6 && st.returns == 6 && st.reclaims == 5, "counts");
    CHECK(st.reclaim_fails == 2, "failed reclaims (%u)", (unsigned)st.reclaim_fails);

    pthread_mutex_lock(&s_m);
    s_quit = true;
    pthread_cond_broadcast(&s_c);
    pthread_mutex_unlock(&s_m);
    pthread_join(th, NULL);
    printf("%s\n", s_fail ? "FAIL" : "PASS");
    return s_fail ? 1 : 0;
}
