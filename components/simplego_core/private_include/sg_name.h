/**
 * SimpleGo - sg_name.h
 * Phone 24d: one way to keep a file's name. Every place of the core that
 * stores a file name (the chat's record, the received file's table, the
 * vault's index, the queue of files to send) cuts it the same way, so the
 * name the vault keeps and the one the chat shows agree.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_NAME_H
#define SG_NAME_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/** A file name into out (cap bytes with the NUL; cap of at least 24).
 *  file: control characters, '/' and '\\' become '_' (a received file's
 *  name); else control characters become spaces (a name the device made).
 *  A name of more than cap - 1 bytes loses its middle: the start, "…"
 *  (U+2026), then the extension (a '.' and 1 to 10 bytes after it, not at
 *  the start) and the three characters before it, as the bubbles shorten
 *  a name; a UTF-8 character is never split. Returns the length. */
size_t sg_name_fit(char *out, size_t cap, const char *in, bool file);
/** The same for the first len bytes of in (up to a NUL). */
size_t sg_name_fitn(char *out, size_t cap, const char *in, size_t len, bool file);

#ifdef __cplusplus
}
#endif

#endif /* SG_NAME_H */
