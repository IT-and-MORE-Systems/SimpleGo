/**
 * SimpleGo - sg_mem.h
 * The tracked allocator of the core (see CMakeLists.txt).
 *
 * Blocks carry a 16-byte header and sit on one list. sg_mem_free() and
 * sg_mem_realloc() accept pointers that did not come from sg_mem (a
 * library's own malloc): those go to the heap as they are.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef SG_MEM_H
#define SG_MEM_H

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* malloc and friends: placed like malloc() (internal RAM below the board's
 * SPIRAM_MALLOC_ALWAYSINTERNAL, PSRAM above) */
void *sg_mem_malloc(size_t n);
void *sg_mem_calloc(size_t count, size_t size);
void *sg_mem_realloc(void *p, size_t n);
void sg_mem_free(void *p);
char *sg_mem_strdup(const char *s);
char *sg_mem_strndup(const char *s, size_t n);

/* heap_caps_* with the same caps */
void *sg_mem_caps_malloc(size_t n, uint32_t caps);
void *sg_mem_caps_calloc(size_t count, size_t size, uint32_t caps);
void *sg_mem_caps_realloc(void *p, size_t n, uint32_t caps);

/* Blocks that must stay valid after sg_mem_release_all() (freed later by
 * a callback of another task): not on the list, zeroed when freed */
void *sg_mem_untracked_calloc(size_t count, size_t size, uint32_t caps);
void sg_mem_untracked_free(void *p, size_t size);

typedef struct {
    size_t blocks;      /* live blocks */
    size_t bytes;       /* live bytes (without the headers) */
    size_t peak_bytes;  /* the most live bytes since the start */
    size_t released;    /* blocks the last sg_mem_release_all() freed */
} sg_mem_stats_t;

void sg_mem_stats(sg_mem_stats_t *out);

/* Zero and free every block still on the list. Only when no task uses
 * them any more (the core is stopped). Returns the number of blocks. */
size_t sg_mem_release_all(void);

/* The static state (.data and .bss) of the core, sntrup761, wolfSSL and
 * zstd back to what the program loaded: only while no task runs their
 * code and after their kernel objects are deleted. Returns the bytes. */
size_t sg_mem_state_reset(void);

/* ---- The shared block (the P4, Phone 17b) ----
 *
 * One fixed PSRAM block, reserved once at start and never freed, that
 * the large passing users take in turn behind one latch: Argon2id's 9 MB
 * (every check and change of a calculation), the composer's page images
 * during a page change, and later the image decoding. The block is all
 * zero whenever no one holds it: each holder hands it back with the
 * bytes it wrote, sg_mem_arena_give() zeroes them (in PSRAM, not only in
 * the cache) before the latch opens. sg_mem_arena_wipe() zeroes all of
 * it (the lock). Without sg_mem_arena_reserve() (the T-Deck) every take
 * fails and the users fall back to the heap. */

typedef enum {
    SG_ARENA_NONE = 0,
    SG_ARENA_ARGON2,    /* the calculation's Argon2id (sg_profile.c) */
    SG_ARENA_UI,        /* the page images of a page change (ui_nav.c) */
    SG_ARENA_DECODE,    /* image decoding (Phone 18) */
    SG_ARENA_WIPE,      /* sg_mem_arena_wipe() itself */
    SG_ARENA_LENT,      /* lent out (sg_mem_lend(): Tor's start, Phone 19d) */
    SG_ARENA_USERS
} sg_arena_user_t;

/* Reserve the block (bytes, 128-aligned). Once, early at start, while the
 * PSRAM is still in one piece. zero_free: all free RAM was zeroed already
 * (the P4's start), so the block is not zeroed again. False: no block. */
bool sg_mem_arena_reserve(size_t bytes, bool zero_free);

/* The block's size (0: not reserved) */
size_t sg_mem_arena_size(void);

/* Take the block for who: its base, or NULL. wait_ms 0: only if it is
 * free and nobody waits for it. Otherwise who waits up to wait_ms and is
 * marked as waiting (sg_mem_arena_wanted()), so the holder hands it back
 * at its next chance and takes nothing new. Never from a task the holder
 * needs to hand it back (the UI's from the LVGL task). */
void *sg_mem_arena_take(sg_arena_user_t who, uint32_t wait_ms);

/* Hand the block back: the first dirty bytes are zeroed first (the rest
 * is zero already). Only by its holder. */
void sg_mem_arena_give(sg_arena_user_t who, size_t dirty);

/* p lies in the block */
bool sg_mem_arena_owns(const void *p);

/* Someone waits for the block: its holder hands it back soon */
bool sg_mem_arena_wanted(void);

/* Who holds the block now */
sg_arena_user_t sg_mem_arena_holder(void);

/* A user's name for the log ("none", "Argon2id", "page change", ...) */
const char *sg_mem_arena_user_name(sg_arena_user_t u);

/* How a holder is asked for the block, on the asking task (it only starts
 * the release, e.g. on the LVGL task): now false, a take waits for it (hand
 * it back once done with it); now true, sg_mem_arena_reclaim() (hand it back
 * at once, ending what uses it) */
typedef void (*sg_arena_reclaim_cb_t)(bool now);
void sg_mem_arena_on_reclaim(sg_arena_user_t holder, sg_arena_reclaim_cb_t cb);

/* Clear the block for who: its holder is asked to hand it back at once
 * (its reclaim callback), then up to wait_ms for it. True: free now. */
bool sg_mem_arena_reclaim(sg_arena_user_t who, uint32_t wait_ms);

/* The lock: the whole block zeroed (waits up to wait_ms for a holder to
 * hand it back first). Returns the microseconds the zeroing took, or -1
 * if the block was still held (then it is not touched). */
int64_t sg_mem_arena_wipe(uint32_t wait_ms);

typedef struct {
    size_t size;                    /* the block */
    sg_arena_user_t holder;
    uint32_t takes[SG_ARENA_USERS]; /* per user since the start */
    uint32_t busy[SG_ARENA_USERS];  /* takes that found it held */
    uint32_t waited_ms_max;         /* the longest wait of a take */
    uint32_t reclaims;              /* sg_mem_arena_reclaim() calls */
    size_t zero_bytes_last;         /* the last give's zeroing */
    uint32_t zero_us_last, zero_us_max;
    size_t dirty_max;               /* the most bytes one holder wrote */
} sg_mem_arena_stats_t;

void sg_mem_arena_stats(sg_mem_arena_stats_t *out);

/* ---- Lending the shared block (Phone 19d: Tor's start) ----
 *
 * After the unlock's Argon2id the block is idle until the UI's first
 * page change. It is lent to one borrower (Tor, for its start) and comes
 * back when the borrower is done (Tor ready: sgtor_release_start_memory()
 * calls sg_mem_lend_return()) or when the Phone needs it at once: a lock
 * (sg_mem_arena_wipe), a calculation check (Argon2id), sg_mem_reclaim().
 * The rules of Phone 15c hold for the borrower's bytes too: every byte of
 * the block is zeroed (in PSRAM, not only in the cache) before anyone
 * else gets it, since the Phone cannot know what the borrower wrote.
 * Page changes and the image decoder never take it while it is lent:
 * their takes fail at once (page change) or wait without asking the
 * borrower (decoder; the UI is not built during Tor's start anyway). */

/* Asked for the block back, on the asking task: stop using it and call
 * sg_mem_lend_return() as soon as possible (another task may do that);
 * the asker waits for it. ctx as given to sg_mem_lend(). */
typedef void (*sg_mem_lend_reclaim_cb_t)(void *ctx);

/* Lend the block if nobody holds it: its base, its size in *size (may be
 * NULL), or NULL (held, not reserved, or lent already). reclaim may be
 * NULL (then the Phone can only wait for the return). To clear it from a
 * holder first: sg_mem_arena_reclaim(SG_ARENA_LENT, wait), then lend. */
void *sg_mem_lend(size_t *size, sg_mem_lend_reclaim_cb_t reclaim, void *ctx);

/* The borrower hands the block back: all of it zeroed, then free. Any
 * task; nothing when it is not lent. Returns the microseconds the
 * zeroing took (0: not lent). */
int64_t sg_mem_lend_return(void);

/* The block is lent now */
bool sg_mem_lent(void);

/* The Phone wants the block back now: the borrower's reclaim callback,
 * then up to wait_ms for sg_mem_lend_return(). True: not lent (any
 * more). Never from the task that has to return it. */
bool sg_mem_reclaim(uint32_t wait_ms);

typedef struct {
    uint32_t lends;             /* sg_mem_lend() that lent it */
    uint32_t returns;           /* sg_mem_lend_return() of a lent block */
    uint32_t reclaims;          /* sg_mem_reclaim() (or a lock, a check) that asked */
    uint32_t reclaim_fails;     /* of them, not back in time */
    uint32_t zero_us_last;      /* the last return's zeroing */
    int64_t lent_us_last;       /* how long it was lent the last time */
} sg_mem_lend_stats_t;

void sg_mem_lend_stats(sg_mem_lend_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif /* SG_MEM_H */
