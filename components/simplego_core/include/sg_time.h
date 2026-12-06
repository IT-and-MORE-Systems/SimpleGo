/**
 * SimpleGo - sg_time.h
 * Where the clock came from, and whether it may be trusted
 *
 * API VERSION 1, frozen 2026-12-05 (proposal 2 of SimpleGo Engineering
 * Communication #004, approved by Sascha). Declarations only: the core
 * implements them in the messenger-side transport milestone. Any change
 * needs a new version number.
 *
 * Provenance (where the current time came from) and validity (what it may
 * be used for) are separate. A source never implies trust on its own:
 * - SG_TIME_SRC_RTC is trusted only while the RTC reports that it kept
 *   power since it was set from a trusted source;
 * - SG_TIME_SRC_NETWORK (SNTP, plain) is never trusted; in Tor mode SNTP is
 *   not used at all;
 * - SG_TIME_SRC_MANUAL is trusted only in development builds;
 * - SG_TIME_SRC_TOR_VERIFIED (set by the Tor component after a verified
 *   bootstrap) is for evaluation; its trust is decided later.
 * The policy lives in one place (the core) and is the same for SMP
 * certificate date checks and for Tor's consensus validity.
 *
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_TIME_H
#define SG_TIME_H

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SG_TIME_SRC_NONE = 0,       /* uptime only */
    SG_TIME_SRC_MANUAL,         /* set by the user or a developer */
    SG_TIME_SRC_RTC,            /* battery-backed real-time clock */
    SG_TIME_SRC_NETWORK,        /* SNTP or another unauthenticated source */
    SG_TIME_SRC_TOR_VERIFIED,   /* derived after a verified Tor bootstrap */
} sg_time_source_t;

typedef enum {
    SG_TIME_UNSET = 0,          /* no wall-clock time */
    SG_TIME_PLAUSIBLE,          /* set and after the firmware's build date, not trusted */
    SG_TIME_TRUSTED,            /* the policy above accepts it */
} sg_time_validity_t;

typedef struct {
    sg_time_source_t   source;
    sg_time_validity_t validity;
    time_t             set_at;  /* wall-clock time when it was set, 0 if unset */
} sg_time_status_t;

/** Current provenance and validity. Cheap, any task. */
void sg_time_status(sg_time_status_t *out);

/** Report a new time and its source; the core applies the policy. Returns
 *  the resulting validity. */
sg_time_validity_t sg_time_set(time_t now, sg_time_source_t source);

#ifdef __cplusplus
}
#endif

#endif /* SG_TIME_H */
