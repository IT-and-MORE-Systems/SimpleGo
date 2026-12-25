/**
 * sg_tor_need.h - #154: the memory a phase of Tor needs inside its region
 * (pure, no ESP-IDF; host-tested in test/host_need).
 * SPDX-License-Identifier: AGPL-3.0
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* What Tor holds in its region at the phase's peak, its thread stacks, its C
 * heap and the heap's overhead included (docs/engineering/130, #128 board
 * figures summed in one heap: cold 7.20 MB, warm 6.77 MB, a refresh under
 * load 7.68 MB; plus about 0.1 MB of TLSF overhead). A start in a region of
 * 8,000,000 B passes with all of these; a smaller region, or a region still
 * holding the bytes of an earlier start, does not. */
#define SGTOR_NEED_REGION_COLD      7300000u
#define SGTOR_NEED_REGION_WARM      6900000u
/* A refresh and a new identity run while Tor holds its directory; the region's
 * own rules (the 256 KiB reserve, #153's transient refusals, the refresh hold)
 * guard them inside Tor. The admission asks that the region can hold them. */
#define SGTOR_NEED_REGION_REFRESH   7300000u
#define SGTOR_NEED_REGION_IDENTITY  6900000u
/* A start's largest single request (alloc.rs CONTIG plus its header). */
#define SGTOR_NEED_REGION_BLOCK     ((1u << 20) + 64u)

typedef struct {
    size_t len;        /* the region's length */
    size_t free;       /* its free bytes in total */
    size_t largest;    /* its largest free block */
    size_t used;       /* bytes in use now (Tor's blocks, stacks included) */
} sgtor_need_region_t;

typedef struct {
    uint32_t need;     /* what the phase needs in the region at its peak */
    uint32_t have;     /* what the region can give it: free, plus what Tor holds already when running */
    uint32_t block_need;
    uint32_t largest;
    uint32_t short_by; /* need - have, or 0 */
    bool met;
} sgtor_need_result_t;

/* kind: SG_TOR_NEED_* (simplego_tor_start.h). tor_running: Tor's service runs
 * (its bytes in the region are its own, part of the phase's need); stopped,
 * everything in use is held against the start. */
void sgtor_need_judge(unsigned kind, bool tor_running, const sgtor_need_region_t *r, sgtor_need_result_t *out);
