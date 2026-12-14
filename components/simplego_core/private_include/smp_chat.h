/**
 * SimpleGo - smp_chat.h
 * Chat message bodies of the SimpleX Chat protocol (the msgBody of A_MSG
 * and the connInfo of a confirmation).
 *
 * A body is one of:
 *   '{' ...        one JSON chat message
 *   '[' ...        a JSON array of chat messages (batch)
 *   'X' n items    compressed batch: n (1 byte) items, each
 *                  '0' len(1) bytes          (passthrough, short)
 *                  '1' len(2, BE) zstd frame (content size in the frame)
 *                  every item is again a '{' or '[' body; the decompressed
 *                  sizes must be known, each and their sum <= 65536
 *   '=' / '/' / '>' / 'F'  binary batch, signed or forwarded elements and
 *                  file chunks: group and file transfer only, ignored
 * At most 255 messages per body.
 *
 * The decoder is pure (no ESP-IDF): it calls back once per chat message.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef SMP_CHAT_H
#define SMP_CHAT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CHAT_MAX_BATCH          255
#define CHAT_MAX_DECOMPRESSED   65536

typedef enum {
    CHAT_EV_TEXT = 1,      /* x.msg.new: text (msg_id may be NULL) */
    CHAT_EV_FILE,          /* x.msg.new with a file, or x.file: name, size, text = caption */
    CHAT_EV_UPDATE,        /* x.msg.update: ref_id, text */
    CHAT_EV_DELETE,        /* x.msg.del: ref_id */
    CHAT_EV_REACT,         /* x.msg.react: ref_id, reaction, add */
    CHAT_EV_PROFILE,       /* x.info: name = display name */
    CHAT_EV_CALL,          /* x.call.inv: call_id */
    CHAT_EV_GROUP_INV,     /* x.grp.inv: name = group name */
    CHAT_EV_CONTACT_DEL,   /* x.direct.del */
    CHAT_EV_IGNORED,       /* probes, x.ok, call signalling, other file
                            * control, other group events, unknown events */
    CHAT_EV_FILE_DESCR,    /* x.msg.file.descr: ref_id, descr_* (one part of
                            * the XFTP description of the file of ref_id) */
    CHAT_EV_FILE_CANCEL,   /* x.file.cancel: ref_id (the sender cancelled) */
} chat_ev_type_t;

/* Reactions the apps allow, as one code letter each */
#define CHAT_REACT_THUMBS_UP    'u'
#define CHAT_REACT_THUMBS_DOWN  'd'
#define CHAT_REACT_SMILE        's'
#define CHAT_REACT_LAUGH        'l'
#define CHAT_REACT_CRY          'c'
#define CHAT_REACT_HEART        'h'
#define CHAT_REACT_ROCKET       'r'
#define CHAT_REACT_CHECK        'k'
#define CHAT_REACT_OTHER        '?'

typedef struct {
    chat_ev_type_t type;
    const char *event;     /* event name, never NULL */
    const char *msg_id;    /* the message's own id, NULL if none */
    const char *ref_id;    /* update, delete, react: the message changed */
    const char *text;      /* text or caption, never NULL ("" if none) */
    const char *name;      /* profile, file or group name, never NULL */
    uint64_t size;         /* file size in bytes */
    char reaction;         /* CHAT_REACT_* */
    bool add;              /* react: true adds, false removes */
    const char *call_id;   /* call: the call id, NULL if none */

    /* x.msg.new with a file (CHAT_EV_FILE) */
    const char *content_type; /* "image", "file", "voice", "video", ... ("" if none) */
    const char *image;     /* image and video: the data URI preview, NULL if none */
    int32_t duration;      /* voice and video: seconds, -1 if none */
    int32_t ttl;           /* a disappearing message's time to live (s), 0 none */
    bool has_descr;        /* the file comes with a fileDescr: it travels by XFTP */

    /* CHAT_EV_FILE (part 0, inline) and CHAT_EV_FILE_DESCR */
    const char *descr_text;   /* the YAML part, "" if none */
    int32_t descr_part_no;    /* -1 if missing or not a number */
    bool descr_complete;
} chat_event_t;

typedef void (*chat_event_cb)(const chat_event_t *ev, void *ctx);

/**
 * Decode one body. Calls cb once per chat message in order; strings in
 * the event are valid only during the call.
 * Returns the number of messages, or -1 if the body is malformed or over
 * a limit (cb may have been called for messages before the error).
 */
int smp_chat_decode(const uint8_t *body, size_t len, chat_event_cb cb, void *ctx);

/** True if the sender expects a delivery receipt for this event. */
bool smp_chat_wants_receipt(chat_ev_type_t type);

/** The reaction code of an emoji (UTF-8), CHAT_REACT_OTHER if unknown. */
char smp_chat_reaction_code(const char *emoji);

/** A short ASCII mark for a reaction code (the device font has no emoji). */
const char *smp_chat_reaction_mark(char code);

/** The emoji (UTF-8) of a reaction code, NULL for CHAT_REACT_OTHER. */
const char *smp_chat_reaction_emoji(char code);

/** Sets the allocator of the JSON parser (the device: PSRAM). */
void smp_chat_set_allocator(void *(*alloc_fn)(size_t), void (*free_fn)(void *));

/**
 * Write s as the inside of a JSON string: '"' and '\' escaped, newline as
 * \n, other control characters as \u00XX; UTF-8 is copied. out is
 * NUL-terminated. Returns the length (without the NUL), or -1 if it does
 * not fit (out is then empty).
 */
int smp_chat_json_escape(const char *s, char *out, size_t cap);

/* Phone 18f: a file the device sends (x.msg.new with its file invitation;
 * the description follows in x.msg.file.descr parts, as the apps send
 * it after the upload) */
typedef struct {
    const char *msg_id;    /* the message's own id */
    const char *type;      /* "image", "video", "voice", "file" */
    const char *text;      /* caption, NULL: "" */
    const char *preview;   /* image, video: the data URI ("data:image/jpg;base64,..."), NULL none */
    int32_t duration;      /* voice, video: seconds; -1 none */
    const char *name;      /* the file's name */
    uint64_t size;         /* the bytes the recipient gets */
} chat_file_msg_t;

/** The x.msg.new of a file. Returns the length, or -1 if it does not fit. */
int smp_chat_file_msg_json(char *out, size_t cap, const chat_file_msg_t *m);

/** One part (from 1) of a file's description: msg_id the event's own id,
 *  file_msg_id the file message's. Returns the length, or -1. */
int smp_chat_file_descr_json(char *out, size_t cap, const char *msg_id, const char *file_msg_id,
                             const char *part, size_t part_len, int part_no, bool complete);

/**
 * The device's connInfo: an x.info chat message with its profile
 * (display name escaped, empty full name). Returns the length, or -1.
 */
int smp_chat_conn_info_json(char *out, size_t cap, const char *display_name);

/**
 * The user data of the device's own short link: the chat's link profile
 * {"profile":{"displayName":..,"fullName":""},"business":false}.
 * Returns the length, or -1.
 */
int smp_chat_link_user_data_json(char *out, size_t cap, const char *display_name);

/**
 * The profile display name in a short link's user data (JSON, or 'X' and a
 * zstd frame). Control characters become spaces; the name is cut to fit
 * at a character boundary. Returns its length, or -1 if there is none.
 */
int smp_chat_link_profile_name(const uint8_t *data, size_t len, char *out, size_t cap);

#endif /* SMP_CHAT_H */
