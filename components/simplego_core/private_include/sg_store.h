/**
 * SimpleGo - sg_store.h
 * The open profile's encrypted file store on the SD card (sg_store.c)
 *
 * One stored file ("blob") per received file, its id a random 64-bit
 * number. On the card: SG_PROFILE_DATA_DIR/<8.3 name>, the name keyed
 * from the id (sg_profile_file_name("b<16 hex>.bin")), the content a
 * libsodium secretstream (XChaCha20-Poly1305) under the blob's own key
 * (sg_profile_store_key). Every file is a whole number of 4,096-byte
 * blocks, each block one secretstream message:
 *
 *   block 0:  stream header (24) | message (4,072)
 *   block n:  message (4,096)
 *   message:  ciphertext of [length (u16 LE) | data | zero padding],
 *             the last one tagged FINAL
 *
 * so a file shows its size only to the next 4 KB, and nothing plain
 * (name, type, size) is outside the encryption. A file is written in
 * order and read in order; a cut-off, reordered, swapped or damaged file
 * is refused.
 *
 * Deleting (Phone 34) overwrites block 0 with random bytes, waits until
 * the card has them and removes the file. The other blocks stay on the
 * card as they are until something else is written there. They cannot be
 * read any more, not even with the profile's key: a stream's own key is
 * HChaCha20(blob key, the first 16 bytes of the header) and the other 8
 * bytes of the header are in every nonce, the header is random and is
 * nowhere but in block 0. The limit of that: an SD card writes to other
 * cells than the old ones and may keep a copy of any block that was
 * overwritten, this one or every one. What protects a deleted file from
 * someone who reads the card's chips is the encryption under the
 * profile's key, not the overwriting.
 *
 * Every buffer comes from the core's heap (PSRAM, tracked by sg_mem on
 * the P4) and is wiped before it is freed. Any task; the SD card is
 * taken through sg_platform_storage_lock for each access.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_STORE_H
#define SG_STORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SG_STORE_BLOCK       4096u
#define SG_STORE_HEADER      24u      /* crypto_secretstream_xchacha20poly1305_HEADERBYTES */
#define SG_STORE_ABYTES      17u      /* crypto_secretstream_xchacha20poly1305_ABYTES */
/* data in block 0 and in the others */
#define SG_STORE_DATA0       (SG_STORE_BLOCK - SG_STORE_HEADER - SG_STORE_ABYTES - 2u)
#define SG_STORE_DATA        (SG_STORE_BLOCK - SG_STORE_ABYTES - 2u)

enum {
    SG_STORE_OK = 0,
    SG_STORE_ERR_ARG = -1,
    SG_STORE_ERR_NOMEM = -2,
    SG_STORE_ERR_IO = -3,       /* no card, a write or read failed */
    SG_STORE_ERR_NOKEY = -4,    /* no profile open */
    SG_STORE_ERR_AUTH = -5,     /* damaged, cut off or not this profile's */
    SG_STORE_ERR_TOO_LARGE = -6,
    SG_STORE_ERR_CANCELLED = -7, /* sg_store_load_into: stop() said so */
};

/** Bytes a file of len bytes takes on the card. */
uint64_t sg_store_disk_size(uint64_t len);

/** The 8.3 name of blob id (false: no profile open). */
bool sg_store_name(uint64_t id, char out[13]);

/* Writing: create, write in order, finish (or abort: removed as by
 * sg_store_delete). Nothing of it is readable before finish. */
typedef struct sg_store_w sg_store_w_t;
int sg_store_create(uint64_t *id, sg_store_w_t **w);
int sg_store_write(sg_store_w_t *w, const uint8_t *data, size_t len);
int sg_store_finish(sg_store_w_t *w, uint64_t *len);
void sg_store_abort(sg_store_w_t *w);

/* Reading in order: open, read until 0 bytes come back, close. */
typedef struct sg_store_r sg_store_r_t;
int sg_store_open(uint64_t id, sg_store_r_t **r);
/** Up to cap bytes into buf; *got 0 at the end, which is only reached
 *  after the FINAL message verified. */
int sg_store_read(sg_store_r_t *r, uint8_t *buf, size_t cap, size_t *got);
void sg_store_close(sg_store_r_t *r);

/** The whole file into a new buffer (free with sg_store_free): refused
 *  when it is longer than max. */
int sg_store_load(uint64_t id, size_t max, uint8_t **buf, size_t *len);
void sg_store_free(uint8_t *buf, size_t len);

/** Phone 19u: the whole file into the caller's buffer dst (cap bytes),
 *  read in steps of SG_STORE_STEP; stop (NULL: none) is asked before each
 *  step and ends the read when it says true (SG_STORE_ERR_CANCELLED). On
 *  any error what was read is zeroed. Refused when longer than cap. */
#define SG_STORE_STEP        (32u * 1024u)
typedef bool (*sg_store_stop_t)(void *ctx);
int sg_store_load_into(uint64_t id, uint8_t *dst, size_t cap, size_t *len, sg_store_stop_t stop, void *ctx);

/** Block 0 destroyed, then removed (see above): the same short time for
 *  every size. SG_STORE_OK also when it was not there. */
int sg_store_delete(uint64_t id);
#ifdef SG_FILES_TEST_HOOKS
/* host tests: called with block 0 destroyed and the file not yet removed */
extern void (*sg_store_test_destroyed)(void);
#endif

/** A whole buffer as a new blob (descriptions, previews). */
int sg_store_put(const uint8_t *data, size_t len, uint64_t *id);

/** Test builds (CONFIG_SIMPLEGO_TEST_RX_LOAD): the block writes to the card since the last
 *  reset: how many, their time together and the longest, in microseconds.
 *  "waited" is the time for the card's lock. */
typedef struct {
    uint32_t n;
    uint64_t us, us_waited;
    uint32_t us_max, us_waited_max;
} sg_store_writes_t;
void sg_store_test_writes(sg_store_writes_t *out, bool reset);

#endif /* SG_STORE_H */
