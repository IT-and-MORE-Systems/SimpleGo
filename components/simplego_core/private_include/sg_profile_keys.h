/**
 * SimpleGo - sg_profile_keys.h
 * The open profile's keys for the storage layer (smp_storage.c), the chat
 * history (smp_history.c), the vault (sg_vault.c) and the file store
 * (sg_store.c). Nothing here hands a key out but one stored file's own
 * key (sg_profile_store_key): names and seals are computed in sg_profile.c.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_PROFILE_KEYS_H
#define SG_PROFILE_KEYS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** Bytes a sealed record or file is longer than its plaintext */
#define SG_SEAL_OVERHEAD  (24 + 16)

/** Directory of every profile's files on the SD card */
#define SG_PROFILE_DATA_DIR  "/sdcard/simplego/data"

/** NVS namespace of the profile records */
#define SG_PROFILE_REC_NS  "sg_rec"

/** Stored NVS key of a record: "r" and 14 hex digits (15 characters). */
bool sg_profile_rec_name(const char *logical, char out[16]);

/** Seal a record: out gets len + SG_SEAL_OVERHEAD bytes (nonce, ciphertext,
 *  tag; associated data: the stored name). 0 or -1. */
int sg_profile_rec_seal(const char *stored, const void *pt, size_t len, uint8_t *out);

/** Open a sealed record into pt (in_len - SG_SEAL_OVERHEAD bytes). 0 or -1
 *  (not the open profile's, or damaged). */
int sg_profile_rec_open(const char *stored, const uint8_t *in, size_t in_len, void *pt);

/** 8.3 file name of a logical file name ("chat_03.bin", "note_0001.bin"):
 *  8 hex digits and the logical extension. */
bool sg_profile_file_name(const char *logical, char out[13]);

/** Seal and open a file's content (associated data: its 8.3 name). */
int sg_profile_file_seal(const char *name83, const void *pt, size_t len, uint8_t *out);
int sg_profile_file_open(const char *name83, const uint8_t *in, size_t in_len, void *pt);

/** The key of one file of the store (sg_store.c): HMAC-SHA256 of its id
 *  under the profile's store key (HKDF of the master key,
 *  "simplego-profile-store-v1"). The caller wipes it after use. 0 or -1
 *  (no profile open). */
int sg_profile_store_key(uint64_t id, uint8_t key[32]);

/** The store's and the file index's own files (8.3 names) into out, at
 *  most cap; returns the count (sg_files.c, for the cleanup). */
int sg_files_own_files(char (*out)[13], int cap);

/** Migration of plaintext state into the open profile (smp_storage.c and
 *  smp_history.c call it): legacy history file names to keyed names. */
void sg_profile_migrate_history_files(void);

/** The vault's own note files (8.3 names) into out, at most cap; returns
 *  the count (sg_vault.c). */
int sg_vault_own_files(char (*out)[13], int cap);

/** Test builds (CONFIG_SIMPLEGO_TEST_LINK_PASTE): the console's "ks ..."
 *  commands (listing, unlock timing, Argon2id bench, RAM scan for the
 *  master key after a lock); false for other lines. sg_profile_test_keep
 *  keeps a copy of the open master key in RTC memory for the scan. */
bool sg_profile_test_line(const char *line);
void sg_profile_test_keep(void);

#endif /* SG_PROFILE_KEYS_H */
