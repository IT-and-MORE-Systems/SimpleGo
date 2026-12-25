/**
 * sg_tor_eta.c - the estimate to READY revised from real progress (#133)
 *
 * Pure arithmetic (no ESP-IDF call), so that the host tests compile it as it
 * is (test/host_eta). sg_tor_status.c gives it the phase's measured time to
 * READY (the tables of #105), the next phase's, the time already spent in the
 * phase and, where Tor reports it, the phase's progress:
 *   DIR_CONSENSUS   kilobytes received by Tor's channels since the phase began
 *                   against the expected compressed consensus (#110: 758,951 B)
 *   DIR_CERTS,      done against total (certificates; microdescriptors fetched
 *   DIR_MICRODESCS  against needed: Arti's own bootstrap counts)
 * With progress p (5 % or more, after 3 s in the phase) the phase's rest is the
 * rate so far: elapsed * (1 - p) / p. Without it, the table's rest; once the
 * phase runs past its measured time, the rest is half the time spent so far
 * (it grows with the overrun) and the estimate is marked uncertain. The
 * estimate is never left standing: it moves with time or with progress.
 *
 * #135 (#134's cold starts under load stood at 34 s for up to 100 s):
 *  - The time rest falls 1 s per s inside the measured time and grows 0.5 s
 *    per s past it (late by x: another x / 2), from 0 at the table's end
 *    (continuous: #133 jumped from 0 to half the time spent there).
 *  - SGTOR_ETA_RATE_FLOOR (the consensus phase): the progress figure is the
 *    channels' bytes, the load's streams included, so it runs ahead of the
 *    download and reached 100 % long before the phase ended (rest 0: the
 *    plateau at the next phase's time). There the rest is never below the
 *    table's rest; the rate only lengthens it, and once the figure is used up
 *    the time rest decides.
 *  - Progress at 100 % with the phase still running: the figure is used up;
 *    the rest grows with the time spent (an eighth of it), uncertain.
 *  - An early rate (under 20 %) is weighed against the time rest (by its
 *    progress), not taken alone (#134 B: 482 s shown with 173 s left).
 *
 * #137: the consensus figure is the response body's own bytes (tor-dirclient,
 * not all of Tor's channels): SGTOR_ETA_BODY. The cold table is chosen by the
 * body's measured rate (sgtor_eta_quiet): a start without load (40 to 50 KiB/s)
 * takes the quiet table, one under load (11 to 15 KiB/s) #135's.
 *
 * #139 (#138 B: 27 rows of 65,535 while blocked, the consensus phase 240 s short):
 *  - BLOCKED while Arti retries by itself (reasons DIR_EXPIRED and FAILED:
 *    "can't make progress"): estimated as the phase it blocked in begun again
 *    (the consensus for the phases before it; sgtor_eta_retry_phase), from the
 *    block on, uncertain. Other reasons keep SG_TOR_ETA_UNKNOWN.
 *  - A consensus body after a complete one in the same phase (a refused body
 *    fetched again): the current body's rest at the phase's mean rate.
 *
 * #153 (Phone 19z5: cold showed 343 to 346 s at the start, real 199 to 214 s;
 * warm 26 s, real 54 to 62 s): the starting estimates come from the device.
 *  - A Kconfig profile for the first start of a boot: the desk tables above
 *    (SIMPLEGO_TOR_ETA_PROFILE_DESK) or the Phone's under setting (b), Tor's
 *    threads on core 0 at priority 2 (SIMPLEGO_TOR_ETA_PROFILE_PHONE_B): cold
 *    200 s, warm 58 s, the desk tables' shape scaled to those totals (the
 *    Phone's per-phase split is not measured; the progress revision corrects
 *    within a phase). The Phone profile has one cold table (the body's rate
 *    picks nothing there: its download rate is not the desk's).
 *  - Each start that reaches READY without a block is measured: every phase
 *    it entered, the time from entering it to READY. The last such start of
 *    each kind (warm, cold) gives the tables of the next starts of the boot (RAM
 *    only). A phase that start did not enter takes the time of the next phase
 *    it did enter (it took no time of its own then); none after it: the profile's.
 *  - The estimate still moves with time and progress, and is marked uncertain
 *    as before (sgtor_eta_calc is unchanged).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include <stdint.h>
#include <string.h>
#include "sg_tor_eta.h"
#ifndef CONFIG_SIMPLEGO_TOR_ETA_PROFILE_PHONE_B
#define CONFIG_SIMPLEGO_TOR_ETA_PROFILE_PHONE_B 0
#endif

/* #105: measured time from entering a phase to READY, in 0.1 s: the medians
 * of desk board starts (ESP32-P4, Ethernet, the home relay by its onion
 * address; experiments/arti-p4-desk/evidence): warm t103w1, t103w2, t103cw12,
 * t104sdw (n = 4). 0: not measured for that kind of start. GUARDS_CONNECT was
 * never seen as its own phase there: the next phase's value stands for it.
 * RECONNECTING uses RELAY_CONNECT's. */
static const uint16_t s_warm_ds[SG_TOR_PHASE_COUNT] = {
    [SG_TOR_PHASE_GUARDS_LOAD] = 307, [SG_TOR_PHASE_CLOCK] = 302, [SG_TOR_PHASE_GUARDS_CONNECT] = 288,
    [SG_TOR_PHASE_DIR_STORED] = 288, [SG_TOR_PHASE_DIR_CERTS] = 249, [SG_TOR_PHASE_DIR_MICRODESCS] = 212,
    [SG_TOR_PHASE_FIRST_CIRCUIT] = 200, [SG_TOR_PHASE_RELAY_CONNECT] = 184, [SG_TOR_PHASE_RECONNECTING] = 184,
};
/* #135: cold starts under load (the Phone's case): #134 B (t134h, READY 365 s)
 * and E (t134j, 349 s), the mean of the two: time left at the first `SG133 eta`
 * row of each phase plus half a row (2.5 s); FIRST_CIRCUIT from E alone (B went
 * from the microdescriptors to the relay); the three phases before the
 * consensus last about a second each (E's clock row came 5 s before its first
 * consensus row): 1 s apart above it. #105's cold table (t103c,
 * t103cc17, no load: 47 s in all) made the first estimate 47 s with 353 s left. */
static const uint16_t s_cold_ds[SG_TOR_PHASE_COUNT] = {
    [SG_TOR_PHASE_GUARDS_LOAD] = 3465, [SG_TOR_PHASE_CLOCK] = 3455, [SG_TOR_PHASE_GUARDS_CONNECT] = 3445,
    [SG_TOR_PHASE_DIR_CONSENSUS] = 3445, [SG_TOR_PHASE_DIR_CERTS] = 1975, [SG_TOR_PHASE_DIR_MICRODESCS] = 1895,
    [SG_TOR_PHASE_FIRST_CIRCUIT] = 455, [SG_TOR_PHASE_RELAY_CONNECT] = 425, [SG_TOR_PHASE_RECONNECTING] = 425,
};

/* #137: cold starts without load: #134 A (t134b) and #136 A (t136b), the mean
 * of the two, from each phase's `phase` row to READY (0.1 s). The consensus
 * body arrived at 40 to 50 KiB/s there, at 11 to 15 KiB/s under load. */
static const uint16_t s_cold_quiet_ds[SG_TOR_PHASE_COUNT] = {
    [SG_TOR_PHASE_GUARDS_LOAD] = 955, [SG_TOR_PHASE_CLOCK] = 950, [SG_TOR_PHASE_GUARDS_CONNECT] = 940,
    [SG_TOR_PHASE_DIR_CONSENSUS] = 934, [SG_TOR_PHASE_DIR_CERTS] = 538, [SG_TOR_PHASE_DIR_MICRODESCS] = 502,
    [SG_TOR_PHASE_FIRST_CIRCUIT] = 82, [SG_TOR_PHASE_RELAY_CONNECT] = 78, [SG_TOR_PHASE_RECONNECTING] = 78,
};

/* #153: the Phone under setting (b) (19z5, archives 0.145.0 and 0.150.0): cold
 * 199 to 214 s, warm 54 to 62 s to READY. The desk tables' shape: cold under
 * load scaled to 2,000 (x 2000/3465), warm to 580 (x 580/307). */
static const uint16_t s_phone_b_cold_ds[SG_TOR_PHASE_COUNT] = {
    [SG_TOR_PHASE_GUARDS_LOAD] = 2000, [SG_TOR_PHASE_CLOCK] = 1994, [SG_TOR_PHASE_GUARDS_CONNECT] = 1988,
    [SG_TOR_PHASE_DIR_CONSENSUS] = 1988, [SG_TOR_PHASE_DIR_CERTS] = 1140, [SG_TOR_PHASE_DIR_MICRODESCS] = 1094,
    [SG_TOR_PHASE_FIRST_CIRCUIT] = 263, [SG_TOR_PHASE_RELAY_CONNECT] = 245, [SG_TOR_PHASE_RECONNECTING] = 245,
};
static const uint16_t s_phone_b_warm_ds[SG_TOR_PHASE_COUNT] = {
    [SG_TOR_PHASE_GUARDS_LOAD] = 580, [SG_TOR_PHASE_CLOCK] = 571, [SG_TOR_PHASE_GUARDS_CONNECT] = 544,
    [SG_TOR_PHASE_DIR_STORED] = 544, [SG_TOR_PHASE_DIR_CERTS] = 470, [SG_TOR_PHASE_DIR_MICRODESCS] = 400,
    [SG_TOR_PHASE_FIRST_CIRCUIT] = 378, [SG_TOR_PHASE_RELAY_CONNECT] = 348, [SG_TOR_PHASE_RECONNECTING] = 348,
};

/* #153: the profile (Kconfig; host tests: sgtor_eta_set_profile). */
static uint8_t s_profile = CONFIG_SIMPLEGO_TOR_ETA_PROFILE_PHONE_B ? SGTOR_ETA_PROFILE_PHONE_B : SGTOR_ETA_PROFILE_DESK;
void sgtor_eta_set_profile(uint8_t profile) { s_profile = profile; }
uint8_t sgtor_eta_profile(void) { return s_profile; }

/* #153: the device's own times, kept for the boot: [cold, warm]. */
static uint16_t s_learned[2][SG_TOR_PHASE_COUNT];
static uint8_t s_learned_ok[2];
static uint32_t s_entered_ms[SG_TOR_PHASE_COUNT];
static uint8_t s_entered[SG_TOR_PHASE_COUNT];
static uint8_t s_start_on, s_start_tainted;

static const uint16_t *profile_table(bool warm, bool quiet)
{
    if (s_profile == SGTOR_ETA_PROFILE_PHONE_B) return warm ? s_phone_b_warm_ds : s_phone_b_cold_ds;
    return warm ? s_warm_ds : (quiet ? s_cold_quiet_ds : s_cold_ds);
}

void sgtor_eta_learn_begin(void)
{
    memset(s_entered, 0, sizeof(s_entered));
    s_start_on = 1;
    s_start_tainted = 0;
}

void sgtor_eta_learn_phase(uint8_t phase, uint32_t ms)
{
    if (!s_start_on) return;
    if (phase == SG_TOR_PHASE_BLOCKED || phase == SG_TOR_PHASE_LINK_LOST) { s_start_tainted = 1; return; }
    if (phase >= SG_TOR_PHASE_GUARDS_LOAD && phase <= SG_TOR_PHASE_RELAY_CONNECT && !s_entered[phase]) {
        s_entered[phase] = 1;
        s_entered_ms[phase] = ms;
    }
}

int sgtor_eta_learn_ready(bool warm, uint32_t ms)
{
    if (!s_start_on) return 0;
    s_start_on = 0;
    if (s_start_tainted) return 0;
    uint16_t t[SG_TOR_PHASE_COUNT];
    memset(t, 0, sizeof(t));
    const uint16_t *base = profile_table(warm, false);
    unsigned n = 0;
    uint16_t later = 0;   /* the next entered phase's time (boot order: the enum's) */
    for (int p = SG_TOR_PHASE_RELAY_CONNECT; p >= SG_TOR_PHASE_GUARDS_LOAD; p--) {
        if (s_entered[p]) {
            uint32_t ds = (ms - s_entered_ms[p]) / 100u;
            if (ds > 0xFFFEu) ds = 0xFFFEu;
            if (ds < later) ds = later;   /* never below a later phase's */
            t[p] = (uint16_t)ds;
            later = t[p];
            n++;
        } else if (base[p]) {
            /* not entered: no time of its own; the profile's when nothing later was measured */
            t[p] = later ? later : base[p];
        }
    }
    if (!n) return 0;
    t[SG_TOR_PHASE_RECONNECTING] = t[SG_TOR_PHASE_RELAY_CONNECT];
    memcpy(s_learned[warm ? 1 : 0], t, sizeof(t));
    s_learned_ok[warm ? 1 : 0] = 1;
    return (int)n;
}

void sgtor_eta_learn_forget(void) { memset(s_learned_ok, 0, sizeof(s_learned_ok)); s_start_on = 0; }
bool sgtor_eta_learned(bool warm) { return s_learned_ok[warm ? 1 : 0] != 0; }

uint8_t sgtor_eta_retry_phase(uint8_t before)
{
    switch (before) {
    case SG_TOR_PHASE_GUARDS_LOAD: case SG_TOR_PHASE_CLOCK: case SG_TOR_PHASE_GUARDS_CONNECT:
    case SG_TOR_PHASE_DIR_CONSENSUS:
        return SG_TOR_PHASE_DIR_CONSENSUS;
    case SG_TOR_PHASE_DIR_CERTS: case SG_TOR_PHASE_DIR_MICRODESCS: case SG_TOR_PHASE_FIRST_CIRCUIT:
    case SG_TOR_PHASE_RELAY_CONNECT:
        return before;
    default:
        return SG_TOR_PHASE_COUNT;
    }
}

/* #153: the device's own times when a start of that kind was measured, else the profile's. */
const uint16_t *sgtor_eta_table(bool warm)
{
    if (s_learned_ok[warm ? 1 : 0]) return s_learned[warm ? 1 : 0];
    return profile_table(warm, false);
}
const uint16_t *sgtor_eta_table_cold(bool quiet)
{
    if (s_learned_ok[0]) return s_learned[0];
    return profile_table(false, quiet);
}

int sgtor_eta_quiet(int32_t body_kib, uint32_t in_ms)
{
    if (body_kib < 37 || in_ms < 3000u) return -1;   /* 5 % of 742 KiB, 3 s */
    return (uint64_t)body_kib * 1000u / in_ms >= SGTOR_ETA_QUIET_KIBPS ? 1 : 0;
}

static uint32_t time_rest(uint32_t in_ds, uint32_t phase_ds, uint8_t *uncertain)
{
    if (in_ds < phase_ds) return phase_ds - in_ds;
    *uncertain = 1;
    return (in_ds - phase_ds) / 2u;   /* late by x: another x / 2 */
}

uint16_t sgtor_eta_calc(uint16_t table_ds, uint16_t next_ds, uint32_t in_ms, int32_t done, int32_t total,
                        uint8_t flags, uint8_t *uncertain, uint8_t *by_progress, uint16_t *permille)
{
    *uncertain = 0;
    *by_progress = 0;
    *permille = 0xFFFF;
    if (next_ds > table_ds) next_ds = table_ds;
    uint32_t in_ds = in_ms / 100u;
    uint32_t phase_ds = (uint32_t)table_ds - next_ds;   /* the phase's own measured time */
    uint8_t t_unc = 0;
    uint32_t t_rest = time_rest(in_ds, phase_ds, &t_unc);
    uint32_t rest_ds;
    if (total > 0 && done >= 0) {
        uint32_t pm = (uint64_t)(done > total ? total : done) * 1000u / (uint32_t)total;
        *permille = (uint16_t)pm;
        if ((flags & SGTOR_ETA_BODY) && done > total + total / 20) {
            /* #139: another body after a complete one (#138 B: two bodies refused as older than the
             * device's floor, the third taken): the current body's rest at the phase's mean rate, then
             * the phase's work after the body; uncertain. */
            uint32_t cur = (uint32_t)(done % total);
            uint32_t cpm = (uint32_t)((uint64_t)cur * 1000u / (uint32_t)total);
            *permille = (uint16_t)cpm;
            *uncertain = 1;
            if (cpm >= 900u || cpm < 50u) {
                /* that body is complete too (bodies run 1 to 3 % either side): the time rest */
                rest_ds = t_rest;
            } else {
                rest_ds = (uint32_t)((uint64_t)in_ds * ((uint32_t)total - cur) / (uint32_t)done) + phase_ds * 5u / 8u;
                *by_progress = 1;
            }
        } else if (pm >= 900u && (flags & SGTOR_ETA_BODY)) {
            /* #137: the body is complete (bodies run 1 to 3 % either side of
             * 742 KiB: #134 B's ended at 736 KiB); the phase's own work after
             * it: the time rest */
            rest_ds = t_rest;
            *uncertain = t_unc;
        } else if (pm >= 1000u) {
            /* used up while the phase still runs: grows with the time spent */
            rest_ds = (flags & SGTOR_ETA_RATE_FLOOR) ? t_rest : in_ds / 8u;
            *uncertain = 1;
        } else if (pm >= 50u && in_ms >= 3000u) {
            uint32_t rate = (uint32_t)((uint64_t)in_ds * (1000u - pm) / pm);
            *by_progress = 1;
            if (flags & SGTOR_ETA_BODY) {
                /* #137: the body's rest at its rate, then the phase's work after the body */
                uint32_t after = phase_ds * 5u / 8u;
                rest_ds = rate + after;
                if (pm < 200u) rest_ds = (uint32_t)(((uint64_t)rest_ds * pm + (uint64_t)t_rest * (200u - pm)) / 200u);
            } else if (flags & SGTOR_ETA_RATE_FLOOR) {
                /* never below the table's rest; past it the rate (an honest slow download) decides */
                uint32_t table = in_ds < phase_ds ? phase_ds - in_ds : 0;
                rest_ds = rate > table ? rate : table;
            } else if (pm < 200u) {
                /* an early rate, weighed against the time rest by its progress */
                rest_ds = (uint32_t)(((uint64_t)rate * pm + (uint64_t)t_rest * (200u - pm)) / 200u);
            } else {
                rest_ds = rate;
            }
            if (pm < 200u) *uncertain = 1;   /* an early rate */
        } else {
            rest_ds = t_rest;
            *uncertain = 1;
        }
    } else {
        rest_ds = t_rest;
        *uncertain = t_unc;
    }
    uint32_t left = rest_ds + next_ds;
    if (left > 0xFFFEu * 10u) left = 0xFFFEu * 10u;
    return (uint16_t)((left + 9u) / 10u);
}
