/*
 * sg_tor_need.c - #154: admission of a start, a consensus download, a refresh
 * or a new identity inside Tor's one region.
 *
 * Since #130 all of Tor (its Rust heap, C heap and thread stacks) lives in the
 * region; #131 closed it to every other request. What a phase needs is
 * therefore a question about the region alone: the device's PSRAM outside it
 * is neither used by Tor nor able to help it. The totals measured before #130
 * (a cold start 10.5 MiB, a warm one 8.3 MiB of the device's free PSRAM) were
 * Tor's whole heap outside any region; with a region they double-count the
 * region and block a start that has all it needs (Phone comm-054: "needs
 * 10752 KB, free 10706 KB").
 *
 * The rule: the phase's peak in the region (SGTOR_NEED_REGION_*) must fit in
 * what the region can give it: its free bytes, plus, while Tor runs, the bytes
 * Tor holds already (they are part of the peak). A start also needs one free
 * block for its largest request. Without a region the device keeps its own
 * rule (simplego_tor_need() says so).
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_tor_need.h"

/* SG_TOR_NEED_COLD .. SG_TOR_NEED_IDENTITY (simplego_tor_start.h) */
static const uint32_t NEED[4] = {
    SGTOR_NEED_REGION_COLD, SGTOR_NEED_REGION_WARM, SGTOR_NEED_REGION_REFRESH, SGTOR_NEED_REGION_IDENTITY,
};

static uint32_t clamp32(size_t v) { return v > UINT32_MAX ? UINT32_MAX : (uint32_t)v; }

void sgtor_need_judge(unsigned kind, bool tor_running, const sgtor_need_region_t *r, sgtor_need_result_t *out)
{
    out->need = NEED[kind < 4 ? kind : 0];
    size_t have = r->free + (tor_running ? r->used : 0);
    if (have > r->len) have = r->len;
    out->have = clamp32(have);
    /* a start's large request needs one block; a running Tor's own rules
     * (the reserve, transient refusals) handle the rest */
    out->block_need = tor_running ? 0 : SGTOR_NEED_REGION_BLOCK;
    out->largest = clamp32(r->largest);
    out->short_by = out->have >= out->need ? 0 : out->need - out->have;
    out->met = out->short_by == 0 && r->largest >= out->block_need;
}
