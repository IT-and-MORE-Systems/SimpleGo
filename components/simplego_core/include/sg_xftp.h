/**
 * SimpleGo - sg_xftp.h
 * Files from SimpleX contacts (XFTP), the API for the device
 *
 * A picture, file or voice message arrives as an x.msg.new chat message
 * with the file's name and size (and, for a picture, a small preview as a
 * data URI), then its XFTP description in x.msg.file.descr parts. The core
 * keeps each such file in RAM (sg_xftp_rx_*), assembles the description,
 * and downloads it when the device asks (sg_xftp_rx_download), through
 * the transport of the current mode, into a sink the device gives. The
 * plaintext only counts once the whole file passed its SHA-512 and its
 * authentication tag: until the sink's commit, nothing may be shown.
 *
 * Servers (Sascha, 2026-12-06): a file is loaded from an XFTP server the
 * profile does not know only after the user agreed, once per server, as
 * the apps do; in Tor mode there is no question. Known: the device's own
 * servers (CONFIG_SIMPLEGO_XFTP_OWN_SERVERS) and the SimpleX presets of
 * the operators the profile's relays belong to. Approvals are stored per
 * profile (sealed) and go with it.
 *
 * Every block of the XFTP code is in PSRAM and, on the P4, tracked by
 * sg_mem; a lock cancels a download (sg_xftp_cancel_all, called by
 * simplego_core_request_stop) and the core's reset wipes the rest.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef SG_XFTP_H
#define SG_XFTP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The apps' limits for pictures: resized to at most this before sending
 * (Kotlin MAX_IMAGE_SIZE, iOS), and accepted without asking up to the
 * second (pictures and voice). */
#define SG_XFTP_PICTURE_MAX       261120u
#define SG_XFTP_AUTO_ACCEPT_MAX   522240u

typedef enum {
    SG_XFTP_OK               =   0,
    SG_XFTP_ERR_ARG          =  -1,
    SG_XFTP_ERR_NOMEM        =  -2,
    SG_XFTP_ERR_CANCELLED    =  -3,  /* cancelled, by the sender or a lock */
    SG_XFTP_ERR_NOT_APPROVED =  -4,  /* a server needs the user's approval first */
    SG_XFTP_ERR_TOO_LARGE    =  -5,  /* over the sink's or this build's limit */
    SG_XFTP_ERR_DESCR        =  -6,  /* description missing or invalid */
    SG_XFTP_ERR_CONNECT      =  -7,  /* no replica's server reachable */
    SG_XFTP_ERR_TLS          =  -8,  /* server not authenticated (key hash) */
    SG_XFTP_ERR_HANDSHAKE    =  -9,  /* XFTP hello: session, identity or version */
    SG_XFTP_ERR_PROTOCOL     = -10,  /* HTTP/2 or XFTP data malformed */
    SG_XFTP_ERR_AUTH         = -11,  /* server: AUTH (expired after 48 h and deleted,
                                      * deleted by the sender, or a wrong key) */
    SG_XFTP_ERR_NO_FILE      = -12,  /* server: NO_FILE (never fully uploaded) */
    SG_XFTP_ERR_BLOCKED      = -13,  /* server: blocked by moderation */
    SG_XFTP_ERR_SERVER       = -14,  /* any other server error */
    SG_XFTP_ERR_TIMEOUT      = -15,
    SG_XFTP_ERR_CHUNK_DIGEST = -16,  /* a chunk's SHA-256 did not match */
    SG_XFTP_ERR_TRANSIT_TAG  = -17,  /* a chunk's transit encryption did not verify */
    SG_XFTP_ERR_FILE_DIGEST  = -18,  /* the file SHA-512 did not match */
    SG_XFTP_ERR_FILE_TAG     = -19,  /* the file encryption did not verify (wrong key) */
    SG_XFTP_ERR_HEADER       = -20,  /* file header invalid, or size not the announced */
    SG_XFTP_ERR_SINK         = -21,  /* the sink refused */
    SG_XFTP_ERR_NOT_READY    = -22,  /* the transport of the mode is not ready (Tor) */
    SG_XFTP_ERR_IO           = -23,  /* the connection broke during a transfer */
} sg_xftp_result_t;

const char *sg_xftp_strerror(int rc);

/* Where the plaintext goes. begin, then write in order (the file's
 * content without its header), then commit when the file verified, or
 * abort (wipe everything written) at any point. Nothing written counts
 * before commit. Return 0 to go on. */
typedef struct {
    int  (*begin)(void *ctx, uint64_t size, const char *name);
    int  (*write)(void *ctx, const uint8_t *data, size_t len);
    int  (*commit)(void *ctx);
    void (*abort)(void *ctx);
    void *ctx;
} sg_xftp_sink_t;

typedef struct {
    uint32_t chunks;            /* chunks received and verified */
    uint32_t replicas_tried;    /* FGET attempts */
    uint32_t connections;       /* TLS connections opened */
    uint64_t bytes_in;          /* chunk bytes received (with transit tags) */
    uint32_t ms_total;
    uint32_t ms_connect_max;    /* the slowest TCP + TLS + hello */
    uint16_t version;           /* XFTP version of the last connection */
    int last_error;             /* the last error of a failed replica */
} sg_xftp_stats_t;

/*----------------------------------------------------------------------------
 * The RAM sink: the file in one PSRAM block (pictures)
 *--------------------------------------------------------------------------*/

typedef struct {
    uint8_t *buf;
    size_t cap;          /* the largest file it takes */
    size_t len;          /* bytes written */
    uint64_t size;       /* announced by begin */
    bool committed;
} sg_xftp_ram_t;

/* cap: the largest file (e.g. SG_XFTP_AUTO_ACCEPT_MAX); the block is
 * allocated at begin, for the announced size only. */
void sg_xftp_ram_init(sg_xftp_ram_t *r, size_t cap);
void sg_xftp_ram_sink(sg_xftp_ram_t *r, sg_xftp_sink_t *out);
/* The file once committed, else NULL. */
const uint8_t *sg_xftp_ram_data(const sg_xftp_ram_t *r, size_t *len);
/* Zero and free. */
void sg_xftp_ram_free(sg_xftp_ram_t *r);

/*----------------------------------------------------------------------------
 * Received files
 *--------------------------------------------------------------------------*/

#define SG_XFTP_RX_MAX       16      /* files kept in RAM; the oldest goes */
#define SG_XFTP_NAME_MAX     192     /* Phone 24d: as SG_FILES_NAME_MAX */
#define SG_XFTP_MSGID_MAX    32

typedef enum {
    SG_XFTP_KIND_FILE = 0,
    SG_XFTP_KIND_IMAGE,
    SG_XFTP_KIND_VOICE,
    SG_XFTP_KIND_VIDEO,
} sg_xftp_kind_t;

typedef enum {
    SG_XFTP_RX_WAITING = 0,   /* description parts still to come */
    SG_XFTP_RX_READY,         /* description complete and valid */
    SG_XFTP_RX_LOADING,
    SG_XFTP_RX_DONE,
    SG_XFTP_RX_FAILED,        /* see error */
    SG_XFTP_RX_CANCELLED,     /* the sender cancelled */
} sg_xftp_rx_state_t;

typedef struct {
    int contact;
    char msg_id[SG_XFTP_MSGID_MAX + 1];
    sg_xftp_kind_t kind;
    sg_xftp_rx_state_t state;
    int error;                         /* SG_XFTP_ERR_* in FAILED */
    uint64_t size;                     /* announced file size */
    char name[SG_XFTP_NAME_MAX];
    int32_t duration;                  /* voice, video: seconds; -1 */
    int32_t ttl;                       /* a disappearing message's time to live (s); 0 none */
    bool has_preview;
    bool preview_png;                  /* else JPEG */
} sg_xftp_rx_info_t;

/* The file of (contact, msg_id), or -1. */
int sg_xftp_rx_find(int contact, const char *msg_id);
int sg_xftp_rx_info(int handle, sg_xftp_rx_info_t *out);
/* The preview's image bytes (JPEG or PNG, from the data URI), valid until
 * the file leaves the table or the core is reset. NULL if none. */
const uint8_t *sg_xftp_rx_preview(int handle, size_t *len);
/* How many of the file's servers need the user's approval (0: none). */
int sg_xftp_rx_unapproved(int handle, bool tor);
/* Approve every server of the file for this profile. */
int sg_xftp_rx_approve(int handle);
/* Download it (blocking: a task of the device, not the UI's). */
int sg_xftp_rx_download(int handle, const sg_xftp_sink_t *sink, sg_xftp_stats_t *stats);
/* "Load this time only": the same, from servers not approved too; no
 * approval is stored. */
int sg_xftp_rx_download_once(int handle, const sg_xftp_sink_t *sink, sg_xftp_stats_t *stats);
/* The first host of the file's first server that needs an approval
 * (shown on the warning, never logged); false when none does. */
bool sg_xftp_rx_unknown_host(int handle, bool tor, char *out, size_t cap);
/* Test aid: the servers of every file in the table, one line per file,
 * each server a letter by its key hash (no host), with port, number of
 * host names and known / approved / unknown. */
void sg_xftp_rx_log_servers(bool tor);
/* The user stops its download (any task): the download returns
 * SG_XFTP_ERR_CANCELLED and the file is ready to load again. */
void sg_xftp_rx_cancel(int handle);
/* Forget it (and wipe its description). */
void sg_xftp_rx_forget(int handle);
/* A file kept by the file store (sg_files.h) back into the table after a
 * lock or a restart: its description (NUL not needed) and preview.
 * Returns the handle (READY, or FAILED for a description that does not
 * parse) or -1. */
int sg_xftp_rx_restore(int contact, const char *msg_id, sg_xftp_kind_t kind, uint64_t size, int32_t duration,
                       const char *name, const char *descr, size_t descr_len, const uint8_t *preview,
                       size_t preview_len);

/* Stop every download (any task); later ones run again after
 * sg_xftp_resume(). The lock calls it. */
void sg_xftp_cancel_all(void);
void sg_xftp_resume(void);

/*----------------------------------------------------------------------------
 * Servers
 *--------------------------------------------------------------------------*/

/* An address xftp://keyhash@host[,host][:port]: may files be loaded from
 * it without asking (own, a preset the profile uses, approved, Tor)? */
bool sg_xftp_allowed(const char *address, bool tor);
/* The user agreed: store it for this profile. 0 or -1. */
int sg_xftp_approve(const char *address);

/* The servers the user trusts ("Always load from this server"), newest
 * first: the first host and the time of the approval (Unix seconds).
 * Returns how many there are; out gets at most cap. */
#define SG_XFTP_HOST_MAX  48
typedef struct {
    char host[SG_XFTP_HOST_MAX];
    int64_t since;
} sg_xftp_trusted_t;
int sg_xftp_trusted_list(sg_xftp_trusted_t *out, int cap);
/* Remove one (its index in the list): the next file from it asks. */
int sg_xftp_trusted_remove(int index);

#ifdef __cplusplus
}
#endif

#endif /* SG_XFTP_H */
