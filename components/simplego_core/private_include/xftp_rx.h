/**
 * SimpleGo - xftp_rx.h
 * Received files: offers, previews and description parts (xftp_rx.c)
 *
 * The chat receive path hands every CHAT_EV_FILE with a fileDescr,
 * CHAT_EV_FILE_DESCR and CHAT_EV_FILE_CANCEL here. Parts are assembled as
 * simplex-chat 7.1.5 does (Store/Files.hs 600-632): part n follows part
 * n - 1 (the x.msg.new is part 0), nothing after the complete one, at most
 * 1,024 parts and 1 M characters; a part that breaks a rule makes the file
 * FAILED. The complete text is parsed once (xftp_descr.c).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef XFTP_RX_H
#define XFTP_RX_H

#include <stdbool.h>
#include "sg_xftp.h"
#include "smp_chat.h"
#include "xftp_client.h"
#include "xftp_descr.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XFTP_RX_MAX_PARTS     1024
#define XFTP_RX_PREVIEW_MAX   14000    /* the data URI, upstream maxImagePreviewSize */

/* A chat event of contact; returns the file's handle, or -1 (not a file
 * event, or refused). */
int xftp_rx_on_chat_event(int contact, const chat_event_t *ev);

/* The parsed description of a READY file (valid while the file stays). */
const xftp_descr_t *xftp_rx_descr(int handle);
/* A copy of the file's servers (public data): their number, at most cap */
int xftp_rx_servers(int handle, xftp_server_t *out, int cap);

/* Drop every file and wipe it (tests; the lock frees the memory anyway). */
void xftp_rx_clear(void);

/* sg_xftp_rx_download with the options given (the device's are the
 * core's transport and the policy; the tests give their own). peer_slot,
 * slot_generation, expect_size and cancel are filled in here. */
int xftp_rx_download_opts(int handle, const xftp_get_opts_t *o, const sg_xftp_sink_t *sink,
                          sg_xftp_stats_t *stats);

#ifdef __cplusplus
}
#endif

#endif /* XFTP_RX_H */
