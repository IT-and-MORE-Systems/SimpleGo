/**
 * SimpleGo - ui_strings.h
 * Every text of the P4 UI in English and German.
 *
 * German uses "du". Titles and multi-line texts carry their line breaks
 * ("\n") by hand, as in the approved design. No em dashes, no emoji, no
 * exclamation marks. The language is stored in NVS (namespace "p4ui",
 * key "lang") and switches without a restart (ui_nav_rebuild_all).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_STRINGS_H
#define UI_STRINGS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    UI_LANG_EN = 0,
    UI_LANG_DE,
    UI_LANG_COUNT,
} ui_lang_t;

typedef enum {
    /* setup */
    S_WELCOME_TITLE,
    S_WELCOME_TEXT,
    S_SET_UP,
    S_NAME_TITLE,
    S_NAME_TEXT,
    S_NAME_HINT,
    S_CONTINUE,
    S_WIFI_TITLE,
    S_WIFI_TEXT,
    S_SIGNAL_STRONG,
    S_SIGNAL_MEDIUM,
    S_SIGNAL_WEAK,
    S_OPEN_SUFFIX,
    S_SCANNING,
    S_NO_NETWORKS,
    S_SCAN_AGAIN,
    S_CONNECT,
    S_PW_TITLE,                 /* %s: network name */
    S_PW_HINT,
    S_JOINING,
    S_ERR_WRONG_PW,
    S_ERR_NOT_FOUND,
    S_ERR_FAILED,
    /* keyboard */
    S_KEY_SPACE,
    S_KEY_DONE,
    S_KEY_SEND,
    S_KEY_JOIN,
    /* chats */
    S_SEG_UNREAD,
    S_SEG_CONTACTS,
    S_WAITING,
    S_CONTACT_DELETED,
    S_CONTACT_BLOCKED,
    S_CONTACT_UNUSABLE,
    S_NO_MESSAGES,
    S_MSG_DELETED,
    S_YOU_PREFIX,
    S_TODAY,
    S_YESTERDAY,
    S_EMPTY_CHATS,
    S_EMPTY_CONTACTS,
    S_EMPTY_UNREAD,
    /* menu */
    S_YOUR_PROFILE,
    S_TILE_LINK,
    S_TILE_SETTINGS,
    S_TILE_CHATS,           /* Phone 17b: the menu's way to the chat list */
    S_TILE_SCAN,
    S_GESTURE_HINT,
    /* scan */
    S_SCAN_HINT,
    S_SCAN_CAMERA,
    S_SCAN_TEXT,
    /* entropy safe state */
    S_SAFE_TITLE,
    S_SAFE_TEXT1,
    S_SAFE_TEXT2,
    /* link */
    S_LINK_TITLE,
    S_LINK_TEXT,
    S_NEW_LINK,
    S_LINK_MAKING,
    S_LINK_OFFLINE,
    S_LINK_SCANNED,
    /* search */
    S_SEARCH,
    S_RESULTS_ONE,
    S_RESULTS_MANY,             /* %d */
    S_NO_RESULTS,
    S_SEARCH_HINT,
    /* conversation */
    S_E2E,
    S_E2E_PQ,
    S_MESSAGE_HINT,
    S_EDITED,
    S_ST_SENDING,
    S_ST_SENT,
    S_ST_DELIVERED,
    S_ST_FAILED,
    /* Phone 33: what did not happen, where nothing was to be sent */
    S_SETTING_NOT_SAVED, S_SERVER_NOT_REMOVED, S_SEARCH_NOT_STARTED, S_NOT_COPIED, S_NOT_DELETED, S_NOT_OPENED,
    S_EDIT_NOT_POSSIBLE, S_SELECT_NOT_POSSIBLE, S_LINK_NOT_CREATED,
    S_BAR_SENDING, S_BAR_SENT, S_BAR_DELIVERED, S_BAR_FAILED,   /* Phone 24c: the info bar's words */
    S_FI_VAULT, S_FI_NOT_VAULT,                 /* Phone 24c: a file bubble's info lines */
    S_FI_M_LOC, S_FI_M_META, S_FI_M_NONE, S_FI_M_UNK,
    S_FI_M_NOREC,                               /* Phone 24d: a sent file from before the send record */
    S_FI_DL_WAIT, S_FI_DL_PCT, S_FI_DL_FAIL,    /* %d: percent */
    S_TAP_TO_JOIN,
    S_DELETE_CONTACT,
    S_DELETE_TITLE,             /* %s: contact name */
    S_DELETE_TEXT,
    S_CANCEL,
    S_DELETE,
    S_JOIN_CHECKING,
    S_JOIN_TITLE,               /* %s: name in the link */
    S_JOIN_TEXT_INVITE,
    S_JOIN_TEXT_ADDRESS,
    S_JOIN_SENT,
    S_JOIN_FAILED,
    S_OK,
    S_CHAT_EMPTY,
    S_CHAT_WAITING,
    S_CANNOT_SEND,
    /* settings */
    S_SETTINGS,
    S_CAP_CONNECTION,
    S_CAP_DEVICE,
    S_WIFI,
    S_RELAYS,
    S_RELAYS_SUB,               /* %d %d: reachable, count */
    S_RELAYS_CHECKING,
    S_DISPLAY_LANG,
    S_DISPLAY_SUB,              /* %d %s: brightness, time zone */
    S_STORAGE,
    S_STORAGE_SUB,              /* %s: free space */
    S_NO_SD,
    S_ABOUT,
    S_ABOUT_SUB,
    S_WIFI_NONE,
    S_WIFI_CONNECTED,
    S_WIFI_NOT_CONNECTED,
    S_CAP_CURRENT,
    S_CAP_NETWORKS,
    S_CAP_HOME_RELAY,
    S_CAP_OTHER_RELAYS,
    S_RELAY_REACHABLE,
    S_RELAY_UNREACHABLE,
    S_RELAY_CHECKING,
    S_RELAY_NOT_CHECKABLE,
    S_RELAYS_NOT_CHECKABLE,
    S_RELAYS_NOTE,
    S_BRIGHTNESS,
    S_LANGUAGE,
    S_TIME_ZONE,
    S_SD_CARD,
    S_SD_SIZE,                  /* %s %s: free, total */
    S_HISTORY_SIZE,
    S_HISTORY_SUB,              /* %s: size */
    S_CAP_FIRMWARE,
    S_CAP_LICENCES,
    S_VERSION,
    S_BUILD,
    /* the core's info records (sg_info_t) */
    S_INFO_FILE,                /* %s %s: kind, file name */
    S_INFO_CALL,
    S_INFO_GROUP,               /* %s: who */
    S_INFO_RENEG,
    S_INFO_RENEG_FAILED,
    S_INFO_UNKNOWN,
    /* Phone 15: the calculator lock (setup, settings, change flow) */
    S_CALC_CHOOSE,
    S_CALC_CHOOSE_TEXT,
    S_CALC_CONFIRM,
    S_CALC_CONFIRM_TEXT,
    S_CALC_ERROR,
    S_ONE_MOMENT,
    S_CC_TITLE,
    S_CC_INTRO,
    S_CC_R1,
    S_CC_R1B,
    S_CC_R2,
    S_CC_R2B,
    S_CC_OPEN,
    S_DONE,
    S_CC_STEP,
    S_CC_Y1,
    S_CC_Y2,
    S_CC_Y3,
    S_CC_H1,
    S_CC_H2,
    S_CC_H3,
    S_CC_HIDE,
    S_CC_WRONG,
    S_CC_SAME,
    S_CC_TAKEN,
    S_CC_BAD,
    S_CC_INVALID,
    S_CC_FAILED,
    S_CC_SET,
    S_CC_OK,
    S_CC_STRENGTH,
    S_CC_WEAK,
    S_CC_MID,
    S_CC_STRONG,
    S_CC_WT,
    S_CC_WP,
    S_CC_WA,
    S_CC_WB,
    S_CC_D1,
    S_CC_D2,
    S_CAP_PRIVACY,
    S_CALCULATOR,
    S_AFTER_1,
    S_AFTER_5,
    S_AFTER_15,
    S_CHANGE_CALC,
    S_CHANGE_CALC_SUB,
    S_CAP_AUTOLOCK,
    S_MIN_1,
    S_MIN_5,
    S_MIN_15,
    S_LOCK_NOTE,
    S_LOCK_NOW,
    S_CALC_ON_DONE,
    S_OFF_TITLE,
    S_OFF_TEXT,
    S_OFF_TEXT_EMG,
    S_OFF,
    S_OFF_KEEP,
    S_OFF_ERASE,
    S_CALC_OFF_DONE,
    /* the emergency calculation */
    S_EMERGENCY,
    S_NOT_SET,
    S_EMG_KEEP_SHORT,
    S_EMG_ERASE_SHORT,
    S_EMG_INTRO,
    S_EMG_R1,
    S_EMG_R1S,
    S_EMG_R2,
    S_EMG_R2S,
    S_EMG_R3,
    S_EMG_R3S,
    S_EMG_SET,
    S_EMG_CHOOSE,
    S_EMG_CHOOSE_TEXT,
    S_EMG_MODE_TITLE,
    S_EMG_MODE_TEXT,
    S_EMG_KEEP,
    S_EMG_KEEP_SUB,
    S_EMG_ERASE,
    S_EMG_ERASE_SUB,
    S_SAVE,
    S_EMG_SAVED,
    /* the vault */
    S_VAULT,
    S_VAULT_HEAD,
    S_VAULT_HEAD_SUB,
    S_VAULT_HEAD_SUB_OFF,
    S_NOTES_1,
    S_NOTES_N,
    S_NO_NOTES,
    S_NEW_NOTE,
    S_NOTE_EDITED,
    S_DELETE_NOTE,
    S_DEL_NOTE_TITLE,
    S_DEL_NOTE_TEXT,
    S_NOTE_TITLE_HINT,
    S_NOTE_TEXT_HINT,
    S_RETURN,
    S_EDIT_NOTE,
    S_NOTE_FAILED,
    S_VAULT_SD_TITLE,
    S_VAULT_SD_TEXT,

    /* Phone 17: accent colours and appearance (the colours in ui_accent order) */
    S_COL_GOLD,
    S_COL_AMBER,
    S_COL_CORAL,
    S_COL_ROSE,
    S_COL_VIOLET,
    S_COL_BLUE,
    S_COL_TEAL,
    S_COL_GREEN,
    S_COL_SILVER,
    S_COLOUR_TITLE,
    S_COLOUR_TEXT,
    S_APPEARANCE,
    S_APPEARANCE_SUB,
    S_CAP_ACCENT,
    S_ACCENT_NOTE,
    S_CAP_IN_CONV,
    S_CAP_SORT,                 /* how the chat list's Contacts are sorted */
    S_SORT_LAST,
    S_SORT_NAME,
    S_GO_IN_DOCK,
    S_GO_IN_FIELD,
    /* Phone 17: a conversation's field */
    S_TILE_GALLERY,
    S_TILE_CAMERA,
    S_TILE_FILE,
    S_NOTE_VOICE,
    S_NOTE_FILES,
    S_NOTE_CAMERA,
    S_LINK_SENT_SUB,
    /* the emoji palette's section titles (Phone 17) */
    S_EMO_RECENT,
    S_EMO_SMILEYS,
    S_EMO_PEOPLE,
    S_EMO_SYMBOLS,
    S_EMO_OBJECTS,
    S_EMO_ANIMALS,
    S_EMO_FOOD,
    S_EMO_ACTIVITIES,
    S_EMO_FLAGS,                /* Phone 17c */
    /* Phone 17b: Settings > Backgrounds */
    S_BACKGROUNDS,
    S_BG_SUB_SAME,
    S_BG_SUB_TWO,
    S_CAP_DOCK,
    S_CAP_CHATS,
    S_CAP_METEORS,
    S_BG_STARS,
    S_BG_AURORA,
    S_BG_DUST,
    S_BG_OFF,
    S_STRENGTH,
    S_SUBTLE,
    S_MEDIUM,
    S_FULL,
    S_SHOW_METEORS,
    S_HOW_OFTEN,
    S_RARE,
    S_SOMETIMES,
    S_OFTEN,
    S_COLOUR,
    S_WHITE,
    S_BOTH,
    /* Phone 17c: Settings > Typing (KbHelp; guide-typing.md) */
    S_TYPING,
    S_TYPING_SUB,
    S_KB_TAP,
    S_KB_TAP_SUB,
    S_KB_UP,
    S_KB_UP_SUB,
    S_KB_DOWN,
    S_KB_DOWN_SUB,
    S_KB_HOLD,
    S_KB_HOLD_SUB,
    S_KB_SPACE,
    S_KB_SPACE_SUB,
    S_KB_WORDS,
    S_KB_WORDS_SUB,
    S_KB_CAPS,
    S_KB_CAPS_SUB,
    S_KB_STOP,
    S_KB_STOP_SUB,
    S_KB_SMILEY,
    S_KB_SMILEY_SUB,
    S_SCAN_QR,                  /* Phone 17c: the scanner's header */
    /* Phone 18: files in the chat (ConvPicture, ConvFiles) */
    S_AREA_PHOTOS,
    S_AREA_NOTES,
    S_AREA_FILES,
    S_AREA_VOICE,
    S_FILE_IN_VAULT,            /* %s: "Photos / Anna" */
    S_FILE_LOAD,
    S_FILE_LOAD_SIZE,           /* %s: the size */
    S_FILE_OF,                  /* %s %s: done, size */
    S_FILE_LOADING,             /* %s %s: done, size */
    S_FILE_ARRIVING,
    S_FILE_QUEUED,
    S_FILE_NO_CARD,
    S_FILE_TOO_LARGE,
    S_FILE_GONE,
    S_FILE_FAILED,
    S_FILE_REMOVED,
    S_FILE_PICTURE,
    S_FILE_VOICE,
    S_FILE_FILE,
    S_FILE_VIDEO,
    /* Phone 18 addendum: the unknown file server (UnknownServerFull, UnknownServerInfo) */
    S_US_ATTENTION,
    S_US_TITLE,
    S_US_LIES_PIC,              /* %s: the contact's name with its possessive ending */
    S_US_LIES_FILE,
    S_US_LIES_VOICE,
    S_US_SEES,
    S_US_CANNOT_PIC,
    S_US_CANNOT_FILE,
    S_US_CANNOT_VOICE,
    S_US_CHIP_PIC,              /* %s %s: contact, size */
    S_US_CHIP_FILE,
    S_US_CHIP_VOICE,
    S_US_ALWAYS,
    S_US_ALWAYS_N,              /* the file comes from several unknown servers */
    S_US_ALWAYS_SUB,
    S_US_HOSTS_MORE,            /* %s: the first host, %d: how many more servers */
    S_US_ONCE,
    S_US_NOT_NOW,
    S_USI_TITLE,
    S_USI_WHAT,
    S_USI_WHAT_TEXT,
    S_USI_SEES,
    S_USI_SEES_1,
    S_USI_SEES_2,
    S_USI_SEES_3,
    S_USI_SEES_4,
    S_USI_RISK,
    S_USI_RISK_TEXT,
    S_USI_CHOICES,
    S_USI_ALWAYS_B,             /* the bold start of a choice, then its text */
    S_USI_ALWAYS_T,
    S_USI_ONCE_B,
    S_USI_ONCE_T,
    S_USI_NOT_NOW_B,
    S_USI_NOT_NOW_T,
    S_USI_PRACTICE,
    S_USI_PRACTICE_1,
    S_USI_PRACTICE_2,
    S_USI_PRACTICE_3,
    S_USI_PRACTICE_4,
    S_USI_PRACTICE_5,
    /* Phone 18: the vault's areas and folders, the attachment sheet, the
     * file page, Settings */
    S_N_PHOTOS_1, S_N_PHOTOS,       /* "1 photo", "%d photos" */
    S_N_NOTES_1, S_N_NOTES,
    S_N_FILES_1, S_N_FILES,
    S_N_VOICE_1, S_N_VOICE,
    S_N_ITEMS_1, S_N_ITEMS,
    /* Phone 18 addendum 3: Photos & videos */
    S_N_VIDEOS_1, S_N_VIDEOS,       /* "1 video", "%d videos" */
    S_AREA_VIDEOS, S_AREA_DOCUMENTS,            /* addendum 4: six areas */
    S_AREA_AUDIO, S_AUDIO_LATER, S_FREE_SLOT,   /* addendum 5: eight places */
    S_N_DOCS_1, S_N_DOCS,
    S_VIDEO_LATER,                  /* the viewer on a video */
    S_VIEW_GRID, S_VIEW_LIST,       /* the view switch's names (the view it switches to) */
    /* addendum 4: metadata (the names in sg_meta_field_t's order) */
    S_MF_LOCATION, S_MF_TAKEN, S_MF_CREATED, S_MF_MODIFIED, S_MF_MAKE, S_MF_MODEL, S_MF_SERIAL, S_MF_LENS,
    S_MF_SOFTWARE, S_MF_AUTHOR, S_MF_LAST_BY, S_MF_COMPANY, S_MF_MANAGER, S_MF_REVIEWER, S_MF_COPYRIGHT,
    S_MF_TITLE, S_MF_SUBJECT, S_MF_KEYWORDS, S_MF_COMMENT, S_MF_THUMBNAIL, S_MF_XMP, S_MF_IPTC, S_MF_MAKERNOTE,
    S_MF_TEXT, S_MF_ORIENTATION,
    S_META_PRESENT, S_META_MORE, S_CAP_META, S_META_REMOVE, S_META_REMOVE_NOTE, S_META_NOT_POSSIBLE,
    S_META_UNREADABLE, S_META_NONE, S_META_READING, S_META_DONE, S_META_NOTHING, S_META_FAILED,
    S_OR_UPRIGHT, S_OR_TURNED,
    S_LOC_CARD_1, S_LOC_CARD, S_LOC_CARD_SUB, S_LEG_CLEAN, S_LEG_META, S_LEG_LOC, S_LOCATED_TITLE,
    S_SELECT_ALL, S_CLEAN, S_CLEAN_PROGRESS, S_CLEAN_SUM_DONE, S_CLEAN_SUM_NOTHING, S_CLEAN_SUM_NOT,
    S_CLEAN_SUM_FAILED, S_DOC_LATER, S_SET_AUTO_CLEAN, S_SET_AUTO_CLEAN_SUB, S_TTL_FROM,
    S_CAP_RECENT,
    S_CAP_CONTACTS,
    S_CAP_MY_FOLDERS,
    S_CAP_FOLDERS,
    S_CAP_LOOSE,                    /* %d */
    S_CAP_TODAY,
    S_CAP_YESTERDAY,
    S_CAP_WEEK,
    S_CAP_EARLIER,
    S_SELECT,
    S_NEW_FOLDER,
    S_ALL,
    S_N_SELECTED,                   /* %d */
    S_MOVE,
    S_COPY,
    S_RENAME,
    S_FROM_CHAT,                    /* %s: "Photos · from the chat" */
    S_FROM_CHAT_N,                  /* %s: "From the chat · 24 photos" */
    S_IN_FOLDER,                    /* %s: "In My folders" */
    S_MOVE_TITLE,                   /* %s: "Move 3 photos" */
    S_COPY_TITLE,
    S_SAVE_TITLE,
    S_MOVE_TO,                      /* %s: the folder */
    S_COPY_TO,
    S_SAVE_TO,
    S_FOLDER_NAME,
    S_FILE_NAME,
    S_DEL_ITEMS,                    /* %d */
    S_DEL_ITEM_TITLE,
    S_DEL_ITEM_TEXT,
    S_DEL_FOLDER,
    S_DEL_FOLDER_N,                 /* %d */
    S_DEL_CONTACT_FOLDER_TEXT,
    S_VAULT_FULL,
    S_VAULT_TOO_DEEP,
    S_FS_SHOW,
    S_FS_SAVE,
    S_FS_SAVE_SUB,
    S_FS_SPACE,
    S_FS_SPACE_SUB,
    S_FS_DETAILS,
    S_FS_DETAILS_SUB,
    S_VIEWER_INFO,              /* Phone 18s: the viewer's "i" (its accessible name) */
    S_FS_DELETE,
    S_FS_DELETE_SUB,
    S_FS_FROM,                      /* %s */
    S_FD_FROM,
    S_FD_RECEIVED,
    S_FD_IN_VAULT,
    S_FD_CANNOT,                    /* %s: the type */
    S_FD_CANNOT_VOICE,
    S_FD_NOT_KEPT,
    S_SET_COPY,
    S_SET_COPY_SUB,
    S_CAP_TRUSTED,
    S_TRUSTED_SINCE,                /* %s: the day */
    S_REMOVE,
    S_REMOVE_SERVER,
    S_REMOVE_SERVER_TEXT,
    S_MY_FOLDERS,
    S_FS_DELETE_SUB_GONE,
    /* Phone 19: the Dock, its help and Settings > GO */
    S_DK_STANDBY, S_DK_DEACT, S_DK_MUTE, S_DK_MEMORY, S_DK_COUNT, S_DK_FREE,
    S_DOCK_MUTE_ON, S_DOCK_MUTE_OFF, S_DOCK_HINT_ON, S_DOCK_HINT_OFF,
    S_HELP_RIGHT, S_HELP_LEFT, S_HELP_HOW,
    S_HELP_STANDBY_T, S_HELP_STANDBY, S_HELP_STANDBY_HOW,
    S_HELP_DEACT_T, S_HELP_DEACT, S_HELP_DEACT_HOW,
    S_HELP_STANDBY_HOW_BTN, S_HELP_DEACT_HOW_BTN,     /* Phone 19: GO's double tap set to the other */
    S_HELP_MUTE_T, S_HELP_MUTE, S_HELP_MUTE_HOW,
    S_HELP_MEM_T, S_HELP_MEM, S_HELP_MEM_HOW,
    S_HELP_COUNT_T, S_HELP_COUNT, S_HELP_COUNT_HOW,
    S_SET_GO, S_SET_GO_SUB_STANDBY, S_SET_GO_SUB_DEACT, S_AP_GO_SUB,
    S_CAP_DOUBLE_TAP, S_CAP_GO_POS, S_GO_DT_NOTE,
    S_CONN_STATUS, S_CONN_STATUS_SUB, S_CONN_STATUS_NOTE,
    /* Phone 19d: the Tor start screen (Tor-Overture-01.html): a heading
     * and one line per phase of simplego_tor_status.h */
    S_TOR_POLICY, S_TOR_REMAINING, S_TOR_LONGER, S_TOR_ELAPSED, S_TOR_ELAPSED_FMT,
    S_TOR_H_LINK, S_TOR_E_LINK, S_TOR_H_DHCP, S_TOR_E_DHCP, S_TOR_H_START, S_TOR_E_START,
    S_TOR_H_LOAD, S_TOR_E_LOAD, S_TOR_H_CLOCK, S_TOR_E_CLOCK, S_TOR_H_CLOCK_OK, S_TOR_E_CLOCK_OK,
    S_TOR_H_GUARDS, S_TOR_E_GUARDS, S_TOR_H_DIR_STORED, S_TOR_E_DIR_STORED,
    S_TOR_H_DIR_FETCH, S_TOR_E_DIR_FETCH, S_TOR_H_CERTS, S_TOR_E_CERTS, S_TOR_H_MICRO, S_TOR_E_MICRO,
    S_TOR_H_CIRCUIT, S_TOR_E_CIRCUIT, S_TOR_H_RELAY, S_TOR_E_RELAY, S_TOR_H_READY, S_TOR_E_READY,
    S_TOR_H_LOST, S_TOR_E_LOST, S_TOR_H_BLOCKED, S_TOR_E_BLK_CLOCK, S_TOR_E_BLK_DIR, S_TOR_E_BLK_GUARD,
    S_TOR_E_BLK_NONET, S_TOR_E_BLK_FAILED, S_TOR_E_BLK_MEMORY,
    /* Phone 19d addendum 1: Cancel, the way out after 3 minutes, Tor again */
    S_TOR_CANCEL, S_TOR_KEEP, S_TOR_NETSET, S_TOR_START, S_TOR_START_SUB,
    /* Phone 19e: the security centre (P19e-1-SecHome, P19e-2-SecTor) */
    S_SEC_PROTECTED, S_SEC_LEAK, S_SEC_STANDARD, S_SEC_ELEVATED, S_SEC_MAXIMUM, S_SEC_CUSTOM,
    S_SEC_LINE_TOR, S_SEC_LINE_TOR_1, S_SEC_DIRECT, S_SEC_LINE_DIRECT,
    S_SEC_T_TOR, S_SEC_T_RELAYS, S_SEC_T_LOCK, S_SEC_T_EMG, S_SEC_T_CONTACTS, S_SEC_T_FILES, S_SEC_T_DEVICE,
    S_SEC_T_LEVEL,
    S_SEC_READY, S_SEC_REBUILDING, S_SEC_RECONNECTING, S_SEC_LINK_LOST, S_SEC_STARTING, S_SEC_BLOCKED, S_SEC_OFF,
    S_SEC_CABLE, S_SEC_STANDBY, S_SEC_DEACT, S_SEC_EMG_SET, S_SEC_NOT_SET,
    S_SEC_VERIFIED_NONE, S_SEC_VERIFIED_1, S_SEC_VERIFIED_N, S_SEC_CODES_T,
    S_SEC_META_REMOVED, S_SEC_META_KEPT, S_SEC_SEALED,
    S_SEC_NEW_ID, S_SEC_NEW_ID_NONE, S_SEC_ID_TITLE, S_SEC_ID_TEXT, S_SEC_REBUILD,
    S_SEC_CAP_PROT, S_SEC_CAP_NET,
    S_SEC_STATE, S_SEC_MODE, S_SEC_MODE_V, S_SEC_UPTIME, S_SEC_RECONNECT_1, S_SEC_RECONNECT_N,
    S_SEC_CLOCK, S_SEC_CLOCK_V, S_SEC_GUARDS, S_SEC_GUARDS_V, S_SEC_VANGUARDS, S_SEC_NOT_REPORTED, S_SEC_VG_LITE, S_SEC_VG_FULL,
    S_SEC_LEAKS, S_SEC_LEAKS_V, S_SEC_CIRCUITS, S_SEC_ONION, S_SEC_DIRECTORY, S_SEC_DIRECTORY_V,
    S_SEC_MEMORY, S_SEC_UNKNOWN,
    S_SEC_NO_TOR, S_SEC_RELAY, S_SEC_CONNECTED, S_SEC_DISCONNECTED, S_SEC_ENCRYPTION,
    S_SEC_CONTACTS_TEXT, S_SEC_LEVEL_TEXT,
    S_SEC_STORAGE, S_SEC_ENCRYPTED, S_SEC_KEYS, S_SEC_KEYS_STORE, S_SEC_OPENS, S_SEC_OPENS_CALC,
    S_SEC_OPENS_BOOT, S_SEC_FIRMWARE,
    S_SEC_CHECKING,
    S_SEC_RELAYS_DOWN,
    S_SEC_RELAYS_OK,
    S_SEC_CAP_SMP,
    S_SEC_CAP_XFTP,
    S_SEC_OP_OWN,
    S_SEC_RELAY_N,
    S_SEC_SERVER_N,
    S_SEC_REACHABLE,
    S_SEC_NOT_REACHABLE,
    S_SEC_ROUTE,
    S_SEC_ROUTE_ONION,
    S_SEC_ROUTE_TOR,
    S_SEC_ROUTE_DIRECT,
    S_SEC_QUEUES,
    S_SEC_QUEUES_V,
    S_SEC_ANSWER,
    S_SEC_RECEIVED_V,
    S_SEC_NO_XFTP,
    S_SEC_SHOW_ADDR,
    S_SEC_HIDE_ADDR,
    /* Phone 19j: formatted messages */
    S_SECRET, S_MSG_LINK, S_LINK_COPIED, S_PASTE_TOO_LONG,
    /* Phone 27: a message over the core's limit */
    S_MSG_TOO_LONG, S_FWD_TOO_LONG,
    /* Phone 18f: sending files */
    S_PICK_TITLE, S_PICK_SELECTED, S_PICK_CLEANED, S_PICK_SEND, S_PICK_EMPTY, S_PICK_MAX, S_PICK_PREPARING,
    S_SEND_TITLE, S_SEND, S_SEND_REMOVED, S_SEND_NOTHING, S_SEND_DIMS, S_SEND_FAILED_PREP,
    S_CAT_LOCATION, S_CAT_CAMERA, S_CAT_TIME, S_CAT_AUTHOR, S_CAT_SOFTWARE, S_CAT_AND,
    S_WARN_TITLE, S_WARN_KNOWN, S_WARN_UNKNOWN, S_SEND_ANYWAY,
    S_OUT_WAITING, S_OUT_FAILED, S_OUT_ONION, S_OUT_SENDING,
    S_SET_FILES, S_SET_FILES_ON, S_SET_FILES_OFF, S_FILES_CAP_SEND, S_FILES_SEND_LINE, S_FILES_SEND_NOTE,
    S_FILES_CAP_RECV, S_FILES_RECV_LINE, S_FILES_RECV_NOTE,
    S_CT_CAP_FILES, S_CT_SEG_INHERIT, S_CT_SEG_ON, S_CT_SEG_OFF, S_CT_ST_INH_ON, S_CT_ST_INH_OFF, S_CT_ST_ON,
    S_CT_ST_OFF, S_CT_NOTE,
    /* Template release 1: GO opens sideways */
    S_GO_SCAN_QR, S_GO_CREATE_LINK,
    /* Template release 1: the header bar */
    S_HOME_MESSAGES, S_HEAD_TOR, S_HEAD_DIRECT, S_HEAD_TOR_WAIT, S_HEAD_WAIT, S_HEAD_OFFLINE, S_HEAD_E2EE, S_HEAD_A11Y,
    /* Template release 1: the section row */
    S_SEC_VAULT, S_SEC_APPS, S_SEC_SPACES,
    /* Template release 1: the Apps */
    S_APP_TOR, S_APP_INCOGNITO, S_APPS_INSTALLED, S_APPS_ACTIVE, S_APPS_STORAGE, S_APP_ST_ACTIVE, S_APP_ST_OFF, S_APP_ST_REQUIRED, S_APP_NOT_BUILT, S_APPS_UPDATES, S_APPS_STORE, S_APP_OPEN, S_APP_SETTINGS, S_APP_INFO, S_APP_DEACTIVATE, S_APP_ACTIVATE, S_APP_REMOVE, S_APP_REMOVE_T, S_APP_LOST_VAULT, S_APP_LOST_TOR, S_APP_LOST_INCOGNITO, S_APP_TOR_ON_T, S_APP_TOR_ON, S_APP_TOR_OFF_T, S_APP_TOR_OFF, S_APP_BUSY, S_APP_REMOVED, S_APPS_ORDER_T, S_APPS_ORDER,
    /* Phone 37: the Store, an App's page, its settings */
    S_APPS_IN_STORE,
    S_APPS_NONE_T,
    S_APPS_NONE,
    S_APPS_OPEN_STORE,
    S_APPS_UP_NOTE,
    S_STORE_SUB,
    S_STORE_GET,
    S_STORE_NOTE,
    S_APP_ST_INST_OFF,
    S_APP_ST_INSTALLING,
    S_APP_ST_NOSTOP_1,
    S_APP_DOES,
    S_APP_ON_SUB,
    S_APP_OFF_SUB,
    S_APP_SET_OFF,
    S_APP_FIRST,
    S_APP_SET_SUB,
    S_APP_ABOUT,
    S_APP_ABOUT_SUB,
    S_APPS_LIST_T,
    S_APPS_LIST_SUB,
    S_APPS_LIST_NONE,
    S_APPS_ORDER_SUB,
    S_APPS_ROW_SUB,
    S_APP_IS_ON,
    S_APP_IS_OFF,
    S_AV_LINE,
    S_AV_ABOUT,
    S_AV_D1,
    S_AV_D2,
    S_AV_D3,
    S_AV_SET,
    S_AT_LINE,
    S_AT_ABOUT,
    S_AT_D1,
    S_AT_D2,
    S_AT_D3,
    S_AT_SET,
    S_AT_STATE_SUB,
    S_AT_RELAYS_SUB,
    S_AI_LINE,
    S_AI_ABOUT,
    S_AI_D1,
    S_AI_D3,
    S_AI_SET,
    S_EMG_SUB,
    S_SET_HINTS,
    S_SET_HINTS_SUB,
    S_SET_ON,
    S_FS_DELETE_SUB_NOV,
    S_NEED_VAULT,
    S_CLEAR_TEXT_NOV,
    /* Phone 37, addendum 1: an App's page as in a store */
    S_AI_D4, S_AI_D5, S_AI_D6, S_AI_N1, S_AI_N2, S_AP_C_PROT, S_AI_STORED, S_AI_U1, S_AI_U2, S_AI_K1, S_AI_K2,
    S_AI_K3, S_AI_K4, S_AP_WORKS, S_AV_D4, S_AV_D5, S_AV_N1, S_AV_N2, S_AP_C_FILES, S_AP_PROFILE, S_AP_THIS_PROF,
    S_AV_STORED, S_AV_LEAVES, S_AV_U1, S_AV_U2, S_AV_K1, S_AV_K2, S_AV_K3, S_AP_N_CARD, S_AT_D4, S_AT_D5, S_AT_N1,
    S_AT_N2, S_AP_C_CONN, S_AP_DEVICE, S_AP_ALL_PROF, S_AT_STORED, S_AT_LEAVES, S_AT_SEES, S_AT_U1, S_AT_U2,
    S_AT_K1, S_AT_K2, S_AT_K3, S_AT_K4, S_AT_NEEDS, S_AT_OFF, S_AP_NOTHING, S_AP_BY, S_AP_TURN_ON, S_AP_SIZE,
    S_AP_SIZE_SUB, S_AP_SIZE_L, S_AP_VERSION, S_AP_CATEGORY, S_AP_CATEGORY_SUB, S_AP_SCOPE, S_AP_LANG, S_AP_LANG_V,
    S_AP_LANG_SUB, S_AP_PREVIEW, S_AP_ABOUT, S_AP_NEWS, S_AP_DATA, S_AP_STORED, S_AP_LEAVES, S_AP_SEES, S_AP_USE,
    S_AP_U_CARD, S_AP_U_NET, S_AP_U_LOCK, S_AP_U_CHATS, S_AP_U_DOCK, S_AP_KNOW, S_AP_INFO, S_AP_PUBLISHER,
    S_AP_CHECKED, S_AP_LANGS, S_AP_LANGS_V, S_AP_NEEDS, S_AP_OFFLINE, S_AP_LICENCE, S_AP_PRICE, S_AP_FREE,
    S_APP_IS_GOT, S_APP_GOT_NO_MEM, S_APP_GOT_FAIL,
    /* Phone 37: the host's lock */
    S_PIN,
    S_PIN_SUB,
    S_PIN_SUB_CALC,
    S_PIN_CHANGE,
    S_PIN_CHANGE_SUB,
    S_PIN_ENTER,
    S_PIN_WRONG,
    S_PIN_WAIT,
    S_PIN_PRESENT,
    S_PIN_NEW,
    S_PIN_NEW_TEXT,
    S_PIN_AGAIN,
    S_PIN_AGAIN_TEXT,
    S_PIN_DIFFER,
    S_PIN_SET_DONE,
    S_PIN_OFF_DONE,
    S_LOCK_DARK_NOTE,
    S_LOCK_KEYS_NOTE,
    S_LOCK_SUM_PIN,
    S_LOCK_SUM_CALC,
    S_AI_ENDS_PIN,
    S_SEC_OPENS_PIN,
    /* Phone 26: the App host */
    S_APP_CONFLICT_T, S_APP_CONFLICT_REQ, S_APP_ST_CONFLICT, S_APP_NO_MEM_T, S_APP_NO_MEM, S_APP_START_FAIL,
    S_APP_WIPE_FAIL_T, S_APP_WIPE_FAIL, S_APP_RETRY, S_APP_LAB_CONFLICT, S_APP_LAB_LOST, S_APP_ST_REMOVING,
    S_APP_ST_STOPPING, S_APP_ST_NOSTOP, S_APP_NOSTOP_T, S_APP_NOSTOP, S_TOR_STOPPING_SCREEN,
    S_RESTART, S_RESTART_SUB, S_RESTART_T, S_RESTART_TEXT,
    /* Template release 1: the Vault page */
    S_VF_FILE_T, S_VF_COPY_FOLDERS, S_VF_SEVERAL, S_VP_ITEMS, S_VP_LOCATED, S_VP_FREE, S_VP_SELECT, S_VP_NEW_FOLDER, S_VP_CLEAN, S_VP_PICK_AREA,
    /* Template release 1: Spaces */
    S_VF_COPY_SPACE, S_VF_DEL_LINKED, S_SP_FULL, S_SP_NAME_EMPTY, S_SP_EDIT_T, S_SP_NEW, S_SP_NAME, S_SP_COLOUR, S_SP_ICON, S_SP_ADDED, S_SP_ADD_T, S_SP_ADD, S_SP_ADD_NONE, S_SP_DELETE_T, S_SP_DELETE, S_SP_PICK, S_SP_ORDER, S_SP_SPACES, S_SP_UNREAD, S_SP_FILES, S_SP_EVERYTHING, S_SP_EVERYTHING_LINE, S_SP_CURRENT, S_SP_EDIT, S_SP_ALL, S_SP_CHATS, S_SP_NO_FILES, S_SP_EMPTY,
    /* Template release 1: Spaces, counts */
    S_SP_CHAT1, S_SP_CHATN, S_SP_FILE1, S_SP_FILEN,
    /* Phone 23: the long press on a chat */
    S_MENU_MARK_READ, S_MENU_CONTACT_INFO,
    /* Phone 23: the long press on a message */
    S_MENU_INFO, S_MSG_INFO_T, S_MSG_SENT_AT, S_MSG_RECV_AT,
    S_MSG_DEL_ME, S_MSG_DEL_T, S_MSG_DEL_TEXT, S_MSG_DEL_N_T, S_MSG_DEL_N_TEXT,
    /* Phone 23b: replies, edits, deletions for everyone, reactions, forwards */
    S_MENU_REPLY, S_MENU_EDIT, S_MENU_FORWARD, S_FORWARDED, S_YOU, S_REPLY_TO, S_EDITING,
    S_MSG_DEL_ALL, S_MSG_DEL_CHOOSE, S_FWD_T, S_FWD_DONE, S_FWD_NONE, S_ACT_FAILED, S_REACT_MAX,
    /* Phone 23c: chat functions that stay on the device */
    S_MENU_MARK_UNREAD, S_MENU_VERIFY, S_MENU_CLEAR, S_CLEAR_TITLE, S_CLEAR_TEXT, S_CLEAR, S_CLEARED,
    S_SC_TITLE, S_SC_INFO, S_SC_MAKING, S_SC_NONE, S_SC_VERIFY, S_SC_UNVERIFY, S_SC_VERIFIED, S_SC_NOT_VERIFIED,
    S_SC_SET, S_SC_UNSET, S_SC_FAILED, S_CT_CAP_SEC,
    /* Phone 24: the new conversation bubbles */
    S_MENU_REACT, S_QUOTE_GONE, S_QUOTE_OPEN,
    /* Phone 24d: the singular of a count (ui_str_n) */
    S_DEL_ITEMS_1, S_DEL_FOLDER_1, S_US_HOSTS_MORE_1, S_VP_ITEMS_1, S_SP_SPACES_1, S_SP_FILES_1,
    /* Phone 24e: recovery of lost files (Settings > Files) */
    S_REC_TITLE, S_REC_LINE, S_REC_LOOKING, S_REC_CHECKING, S_REC_NONE, S_REC_DONE_1,
    S_REC_DONE_N, S_REC_STOPPED, S_REC_FAILED, S_REC_NOTE, S_REC_FOLDER, S_REC_TOAST_1, S_REC_TOAST_N,
    /* Phone 24f: the warning's first line for a file on several servers (%s: whose, %d: how many) */
    S_US_LIES_PIC_N, S_US_LIES_FILE_N, S_US_LIES_VOICE_N,
    /* Phone 29: and the rest of that warning in the plural */
    S_US_TITLE_N, S_US_SEES_N, S_US_CANNOT_PIC_N, S_US_CANNOT_FILE_N, S_US_CANNOT_VOICE_N,
    S_COUNT
} ui_str_t;

/** The text of id in the current language */
const char *ui_str(ui_str_t id);

/** Phone 24d: one's text for a count of 1, else many's (EN and DE use the
 *  singular for 1 only, never for 0) */
const char *ui_str_n(ui_str_t one, ui_str_t many, long n);

/** Phone 19 addendum 1: a connection step of the status bar from the core's
 *  English status line (or the device's own), in the current language;
 *  false for a text that is not a step (it is never shown) */
enum { UI_STEP_WORKING = 0, UI_STEP_PROBLEM, UI_STEP_DONE, UI_STEP_INFO };
bool ui_status_step(const char *en, char *out, size_t cap, int *kind);

/** One of the core's fixed English texts (a link error) in the current
 *  language; any other text as it is. */
const char *ui_core_text(const char *text);

/** A size in bytes as the UI shows it ("1.2 MB", German "1,2 MB") */
void ui_size_text(uint64_t bytes, char *out, size_t cap);

/** The words of a message with HISTORY_FLAG_INFO_REC (or a chat
 *  summary's preview of one) in the current language. False if flags do
 *  not mark an info record or text is not one: show text as it is (an
 *  older record holds English words). */
bool ui_info_text(uint8_t flags, const char *text, size_t len, char *out, size_t cap);

ui_lang_t ui_lang(void);

/** Set and store the language (call ui_nav_rebuild_all afterwards). */
void ui_lang_set(ui_lang_t lang);

/** Read the stored language (NVS); English if none. */
void ui_lang_load(void);

/** Short weekday (0 = Sunday) and month (0 = January) names */
const char *ui_weekday_short(int wday);
const char *ui_month_short(int mon);

#endif /* UI_STRINGS_H */
