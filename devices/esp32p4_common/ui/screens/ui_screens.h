/**
 * SimpleGo - ui_screens.h
 * The pages of the P4 UI (one definition each, see ui_nav.h) and the
 * helpers they share.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_SCREENS_H
#define UI_SCREENS_H

#include "ui_nav.h"
#include "ui_main.h"
#include "ui_strings.h"
#include "theme/ui_theme.h"
#include "ui_spring.h"
#include "widgets/ui_rich.h"
#include "ui_bubbles.h"
#include "simplego_core.h"
#include "p4_wifi.h"

/* Setup1Welcome, Setup2Name (arg 1: change the name from the menu),
 * Setup3Wifi (arg 1: from Settings), Setup3bPassword (arg: ui_wifi_pick_t *) */
extern const ui_page_def_t ui_pg_welcome;
extern const ui_page_def_t ui_pg_name;
extern const ui_page_def_t ui_pg_wifi;
extern const ui_page_def_t ui_pg_password;

/* Main, Menu, Link, Search, Scan, Conversation (arg: contact index) */
extern const ui_page_def_t ui_pg_chats;
extern const ui_page_def_t ui_pg_menu;
extern const ui_page_def_t ui_pg_link;
extern const ui_page_def_t ui_pg_search;
extern const ui_page_def_t ui_pg_scan;
extern const ui_page_def_t ui_pg_conv;

/** Phone 17: GO tapped or held on a conversation (its field: attachments,
 *  send, the emoji palette, the voice note) */
void ui_conv_go(ui_page_t *p, ui_go_gesture_t g);

/** Phone 18: a message's row leaves the open conversation ("Delete from
 *  this chat"): it collapses on the item spring and the list closes the
 *  gap, once the page is still (a sheet going down first). Deleted at once
 *  if it cannot move. LVGL task. */
void ui_conv_remove_row(lv_obj_t *row);

#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
/** Test builds: in the open conversation a message comes in as if sent
 *  (out) or received; shown only, nothing is sent or stored. LVGL task. */
bool ui_conv_test_in(const char *text, bool out);
/* Phone 24 tests: the same, stamped ago seconds in the past (the 5-minute edge of a group) */
bool ui_conv_test_in_ago(const char *text, bool out, int ago);
bool ui_conv_test_status(int st);       /* Phone 24c: the last test message's state, 1 sending .. 4 failed */
/** Phone 18s, test builds: in the open conversation the row shown at the
 *  top (where 0), in the middle (1) or at the bottom (2) of the visible
 *  rows of a kind (pic: attachments, else messages) leaves with the delete
 *  motion; shown only, nothing is removed from the history. LVGL task. */
bool ui_conv_test_remove(int where, bool pic);
/** Phone 19h, test builds: parts of the open conversation left out for a
 *  measurement (0: all shown again). LVGL task. */
enum { UI_CONV_PART_SKY = 1, UI_CONV_PART_PICS = 2, UI_CONV_PART_TEXT = 4, UI_CONV_PART_BUBBLES = 8 };
bool ui_conv_test_parts(int mask);
#endif

/* Phone 18: attachments in the conversation (ui_files.c). A picture, file
 * or voice message (its 'F' record) as a bubble in list; ui_files_tick
 * redraws the bubbles of list whose files changed (true: one grew). The
 * viewer shows the picture tapped. caption (Phone 19j): how a formatted
 * caption's secrets and links work (colours, key, callbacks). */
lv_obj_t *ui_file_bubble(lv_obj_t *list, int slot, const char *contact, const char *msg_id, const char *record,
                         size_t len, int64_t ts, const ui_rich_cfg_t *caption);
bool ui_files_tick(lv_obj_t *list);
/** Phone 24b: the history line h of the file bubble made next (ui_file_bubble*): its
 *  reactions show, and its message takes reactions from the menus. h must live until then. */
void ui_file_bubble_line(const history_message_t *h);
/* Phone 18f: a file the device sends, on the right in the gold: its
 * upload's ring (with the cancel cross) and "0.4 of 1.2 MB", then the
 * picture or file as sent; status: the chat line's ("sent") */
lv_obj_t *ui_file_bubble_out(lv_obj_t *list, int slot, const char *contact, const char *msg_id, const char *record,
                             size_t len, int64_t ts, ui_bub_st_t st);
/* the attachment of message msg_id was deleted from this chat (its row
 * is not shown) */
bool ui_files_removed(int slot, const char *msg_id);
void ui_files_wipe(void);
extern const ui_page_def_t ui_pg_viewer;
/* Phone 24d: a long message read in full (a tap on a bubble that shows
 * only its start); the copy of its text is wiped at the lock */
extern const ui_page_def_t ui_pg_reader;
void ui_reader_open(int slot, bool out, int64_t ts, const char *text, size_t len, bool copy);
void ui_reader_wipe(void);
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
bool ui_reader_test_scroll(int y);       /* Phone 24e */
bool ui_conv_test_scroll(int from_end);  /* Phone 24f: the open chat's list from_end px above its end */
#endif

/* Phone 18 addendum (ui_fileserver.c): the warning for a file on a server
 * the profile does not know (it comes up over the conversation), its info
 * page */
void ui_files_warn(int slot, const char *msg_id, const char *contact);
/* the viewer for a vault photo */
void ui_files_view_item(uint32_t item, int64_t ts);

/* Phone 18: the vault's areas and folders (ui_vault_files.c). Area page
 * (arg: sg_area_t), folder page (arg: folder id), selection, the folder
 * picker, a file's page, the name page. */
extern const ui_page_def_t ui_pg_vault_area;
extern const ui_page_def_t ui_pg_vault_text;      /* addendum 4: a plain-text document */
extern const ui_page_def_t ui_pg_vault_folder;
extern const ui_page_def_t ui_pg_vault_select;
extern const ui_page_def_t ui_pg_vault_move;
extern const ui_page_def_t ui_pg_vault_name;
extern const ui_page_def_t ui_pg_file_detail;
const char *ui_vault_area_name(int area);
/* a file's type from its name ("PDF", "JPG"; "File" without one) */
void ui_file_type(const char *name, char *out, size_t cap);
/* Phone 24d: a file's name on one line of maxw: a long one loses its middle,
 * its extension stays (as the bubbles show it) */
void ui_file_name_fit(const char *name, const lv_font_t *font, int32_t maxw, char *out, size_t cap);
void ui_vault_count(int area, int n, char *out, size_t cap);
/* what an area (folder 0) or a folder holds ("12 photos · 2 videos") */
void ui_vault_count_in(int area, uint32_t folder, char *out, size_t cap);
/* addendum 4: the items that show where they were taken, to choose and clean */
void ui_vault_located_open(void);
/** Template release 1: a Space's editor (ui_spaces.c) */
extern const ui_page_def_t ui_pg_space_edit;
/** Template release 1: the main view changed (Everything or a Space):
 *  the list as it shows it now */
void ui_chats_view_changed(void);
/** Template release 1: the Vault page (its level-2 builder) */
void ui_vault_page_init(void);
/** Template release 1: a new folder at the top of an area */
void ui_vault_new_folder(int area);

/* "Save to another folder": the folder picker for an attachment */
void ui_vault_save_chat(int slot, const char *msg_id, int area);
/* a file's page: a vault item, or an attachment only in the chat (item 0) */
void ui_vault_file_detail(uint32_t item, int slot, const char *msg_id, const char *from);
void ui_vault_open_item(uint32_t id);
void ui_vault_files_wipe(void);
/* counts every change of the vault made on these pages */
uint32_t ui_vault_gen(void);
void ui_fileserver_wipe(void);
extern const ui_page_def_t ui_pg_unknown;
extern const ui_page_def_t ui_pg_unknown_info;

/* Settings and its pages */
extern const ui_page_def_t ui_pg_settings;
extern const ui_page_def_t ui_pg_set_relays;
extern const ui_page_def_t ui_pg_set_display;
extern const ui_page_def_t ui_pg_set_tz;
extern const ui_page_def_t ui_pg_set_storage;
extern const ui_page_def_t ui_pg_set_files;      /* Phone 18f: Settings > Files */
extern const ui_page_def_t ui_pg_contact;        /* Phone 18f: the contact's page (arg: its slot) */
extern const ui_page_def_t ui_pg_seccode;        /* Phone 23c: the security code (arg: the contact's slot) */
extern const ui_page_def_t ui_pg_forward;        /* Phone 23b: "Forward to" (ui_forward_open) */
extern const ui_page_def_t ui_pg_pick;           /* Phone 18f: the picker (arg: slot | tab << 8) */
extern const ui_page_def_t ui_pg_set_about;
extern const ui_page_def_t ui_pg_set_appear;   /* Phone 17: Appearance */
extern const ui_page_def_t ui_pg_set_go;       /* Phone 19: Settings > GO */
extern const ui_page_def_t ui_pg_set_bg;       /* Phone 17b: Backgrounds */
extern const ui_page_def_t ui_pg_set_typing;   /* Phone 17c: Typing */
extern const ui_page_def_t ui_pg_colour;       /* Phone 17: setup step 2b */

/** Phone 19e: the relays listed, and the home relay online */
bool ui_relay_home_online(void);

/* Phone 19e (ui_security.c): the security centre (GO held 2 s on the chat
 * list), its Tor page and the short pages of the tiles (arg: ui_sec_info_t) */
extern const ui_page_def_t ui_pg_security;
extern const ui_page_def_t ui_pg_security_tor, ui_pg_security_relays;
extern const ui_page_def_t ui_pg_security_info;
typedef enum {
    UI_SEC_INFO_CONTACTS = 0,
    UI_SEC_INFO_LEVEL,
    UI_SEC_INFO_DEVICE,
} ui_sec_info_t;
/** Phone 37: Tor's state in a word; *good: it carries connections */
const char *ui_tor_state_text(bool *good);
/** Phone 37: the search for lost files: its line, and start or stop it */
void ui_recover_text(char *out, size_t cap);
void ui_recover_toggle(void);
/** The lock: a new identity's status watcher goes */
void ui_security_wipe(void);
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
/** Test builds, "secmeasure": every tile line and value against its box */
void ui_security_measure(void);
#endif

/* The calculator, the App Incognito's (ui_calc_pages.c): the code entry
 * (arg: ui_code_mode_t), the change flow (intro, then the calculator),
  EmergencyIntro, EmergencyMode (arg 1: change
 * the mode of the set calculation) */
extern const ui_page_def_t ui_pg_code;
extern const ui_page_def_t ui_pg_cc_intro;
extern const ui_page_def_t ui_pg_cc;
extern const ui_page_def_t ui_pg_emg_intro;
extern const ui_page_def_t ui_pg_emg_mode;

/* Phone 37 (ui_pin_pages.c): Settings > Lock, and the PIN's page (arg:
 * ui_pin_mode_t) */
extern const ui_page_def_t ui_pg_set_lock;
extern const ui_page_def_t ui_pg_pin;
typedef enum {
    UI_PIN_SET = 0,         /* a new one, twice */
    UI_PIN_CHANGE,          /* the present one, then a new one twice */
    UI_PIN_OFF,             /* the present one, then it is off */
    UI_PIN_INCOGNITO,       /* the present one, then the calculation */
} ui_pin_mode_t;
/** The Settings row "Lock": its subtitle */
void ui_lock_summary(char *out, size_t cap);

typedef enum {
    UI_CODE_ON = 0,         /* activate Incognito: choose, confirm */
    UI_CODE_OFF,            /* switch it off: the current code, then a sheet */
    UI_CODE_REMOVE,         /* remove it (confirmed before): the current code */
    UI_CODE_EMG,            /* EmergencyCode: choose, confirm, then the mode */
} ui_code_mode_t;

/* The vault (ui_vault.c): the notes (Vault.dc.html), a note
 * (NoteView.dc.html, arg: note id), editing (NoteEdit.dc.html, arg: note
 * id, 0 for a new note) */
/* Phone 18: VaultHome, the chat list's Vault tab (ui_vault.c): built into
 * col (a scrolling column with a 12 px gap); free it before col is
 * cleaned or deleted; stale once the vault or the files changed */
typedef struct ui_vault_home ui_vault_home_t;
ui_vault_home_t *ui_vault_home_build(lv_obj_t *col);
void ui_vault_home_free(ui_vault_home_t *h);
/* test builds: the vault page's tiles measured (addendum 5) */
void ui_vault_measure(void);
bool ui_vault_home_stale(const ui_vault_home_t *h);
/* the chat list on one of its tabs (0 Contacts, 1 Unread, 2 Vault), from
 * any page (the GO menu's tile opens the Vault) */
void ui_chats_open_tab(int mode);
/** Template release 1, section 3: home (a GO tap anywhere): the chat list
 *  as it starts; at_home: it shows so already */
void ui_home(void);
bool ui_chats_at_home(void);
/** The chat list reads its summaries again, soon */
void ui_chats_refresh(void);
extern const ui_page_def_t ui_pg_note;
extern const ui_page_def_t ui_pg_note_edit;

/** The network chosen for the password page */
typedef struct {
    char ssid[33];
    bool from_settings;
} ui_wifi_pick_t;

/** Signal in words: strong, medium, weak */
ui_str_t ui_wifi_signal_str(int8_t rssi);

/** Join a network from a page; the result goes to the password page or
 *  back to the network list. Open networks join straight away. */
void ui_wifi_join(const ui_wifi_pick_t *pick, const char *password);

/** Test builds: select the network ssid in the network list (the row
 *  shows as chosen). False if the list is not on top or has no such row. */
bool ui_wifi_pick_test(const char *ssid);

/** A chat row (Main.dc.html; compact: Search.dc.html) for contact idx */
lv_obj_t *ui_chat_row(lv_obj_t *list, int idx, bool compact, bool with_time);

/* The GO gestures (ui_go.h): what each opens or closes */
void ui_go_gesture(ui_go_gesture_t gesture, int x, int y);

/* ---- Phone 19d: the locked Tor start screen (ui_torstart.c) ---- */

extern const ui_page_def_t ui_pg_torstart;
/** At the UI's start: Tor's start is running and not ready, so the start
 *  screen is the first page and everything else is locked. False: none. */
bool ui_torstart_begin(void);
/** Phone 37: Tor was switched on while the messenger is open: the start
 *  screen, if Tor is not ready (LVGL task) */
void ui_torstart_open(void);
/** The start screen locks the UI (no other page opens) */
bool ui_torstart_locked(void);
/** The start screen is the UI now */
bool ui_torstart_on(void);
/** GO's status while it shows (connecting, connected at the end); false:
 *  not shown */
bool ui_torstart_go_status(ui_go_status_t *st);
/** Reduced motion: no fades, every state at once */
void ui_torstart_reduced(bool on);
/** The lock: the screen's state and images go */
void ui_torstart_wipe(void);
/** Addendum 1: offline after Cancel: Tor's start again and its screen
 *  (the status bar's tap, Settings > Start Tor) */
void ui_torstart_restart(void);

/** Phone 23c (ui_link.c): a text of digits as a QR code picture (RGB565, the
 *  accent-free link colours), the plate with its quiet zone at most max_px
 *  wide, its size in *plate_px. Free it with ui_qr_free. NULL: no room. */
lv_draw_buf_t *ui_qr_make(const char *text, int max_px, int *plate_px);
void ui_qr_free(lv_obj_t *img, lv_draw_buf_t *buf);

/** The name of the next invitation's contact ("Contact N") */
void ui_contact_name_new(char *buf, size_t cap);

/* ---- sheets (built from the tokens: sheet colour, radius 32) ---- */

typedef void (*ui_sheet_cb_t)(void *user);

/** A bottom sheet over the page: Leuchtring icon (may be NULL), title,
 *  text, a main plate and a Cancel plate. danger: the main plate in the
 *  warning colour. Returns the sheet (closes itself on either plate). */
lv_obj_t *ui_sheet(lv_obj_t *page_root, const lv_image_dsc_t *icon, const char *title, const char *text,
                   const char *main_label, bool danger, ui_sheet_cb_t on_main, void *user);

/** Change a sheet's texts (title, text; NULL keeps) and the main plate:
 *  main_label NULL hides it. */
void ui_sheet_update(lv_obj_t *sheet, const char *title, const char *text, const char *main_label);

void ui_sheet_close(lv_obj_t *sheet);

typedef enum {
    UI_SHEET_OUTLINE = 0,       /* outlined plate, gold label */
    UI_SHEET_DANGER,            /* outlined plate, label in the warning colour */
    UI_SHEET_TEXT,              /* a plain text button (secondary) */
} ui_sheet_style_t;

/** One more choice, above Cancel: the sheet closes, then cb(user) */
lv_obj_t *ui_sheet_option(lv_obj_t *sheet, const char *label, ui_sheet_style_t style, ui_sheet_cb_t cb, void *user);

/** No Cancel plate (a choice must be made) */
void ui_sheet_hide_cancel(lv_obj_t *sheet);
/* Phone 18f: the text line hidden; the main plate (to put content before
 * it); a tap on the dim closes the sheet like Cancel (LV_EVENT_CANCEL);
 * the panel placed again after its content changed */
void ui_sheet_hide_text(lv_obj_t *sheet);
/** Phone 24b: the title line hidden too (a menu without a heading) */
void ui_sheet_hide_title(lv_obj_t *sheet);
/** Phone 24b: the menu rises out of the dock (its top line) and ends above it; GO is a red X meanwhile.
 *  Only for a page with a dock (ui_menu checks); hides Cancel. */
void ui_sheet_dock(lv_obj_t *sheet);
/** Phone 24b: pre(user) runs when the sheet starts to go down, before its pictures are taken */
void ui_sheet_on_close(lv_obj_t *sheet, void (*pre)(void *user), void *user);
/** Phone 24b: the sheet's panel */
lv_obj_t *ui_sheet_panel(lv_obj_t *sheet);
/** A GO gesture while such a menu shows: a tap closes it; true: swallowed */
bool ui_sheet_dock_gesture(bool tap);
lv_obj_t *ui_sheet_main_plate(lv_obj_t *sheet);
void ui_sheet_dim_closes(lv_obj_t *sheet);
void ui_sheet_relayout(lv_obj_t *sheet);
/* Phone 24b (ui_menu.c): layers over the dim that fade with it, up to 8 (a lifted
 * message, the reaction bar), and page rows (screen coordinates) that stay
 * undimmed; and a call after the panel is placed, just before it rises */
void ui_sheet_layers(lv_obj_t *sheet, lv_obj_t *const *fades, int nf, const lv_area_t *hole);
void ui_sheet_on_show(lv_obj_t *sheet, void (*pre)(void *user), void *user);

/* Phone 18f (ui_send.c): the files chosen in the picker for the contact
 * in slot, read by p4_send_prepare: one file gets the send sheet, a file
 * that keeps its metadata the warning first; the others go straight into
 * the chat. Runs over the conversation on top. LVGL task. */
void ui_send_flow(int slot, const char *name, const void *preps, int n);
/* the category list of a cleaned file ("Location, camera and time") */
void ui_send_categories(uint8_t cats, char *out, size_t cap);
void ui_send_wipe(void);
/* the open conversation's list is the bubble cache's again (ui_bcache.h) */
void ui_conv_bcache_view(void);

/* ---- calculator displays (ui_lock.c) ---- */

/** Set text in the first of fonts (n, largest first) it fits w px in */
void ui_calc_label_fit(lv_obj_t *l, const char *text, int w, const lv_font_t *const *fonts, int n);

/* ---- worker task for blocking calls (scan, SD) ---- */

typedef void (*ui_work_fn_t)(void *arg);

/** Run fn(arg) on the worker task, then done(arg) on the LVGL task (under
 *  the lock). False if the queue is full. */
bool ui_work(ui_work_fn_t fn, ui_work_fn_t done, void *arg);

/** The same for a job that waits for the network (a relay check): on a task
 *  of its own, so nothing else waits for it. Its stack lies in PSRAM: fn
 *  writes no flash (no NVS). */
bool ui_work_net(ui_work_fn_t fn, ui_work_fn_t done, void *arg);

/** How long a relay check waits: DIRECT 4 s, over Tor longer (the first
 *  connection to an onion host needs its descriptor and new circuits). */
uint32_t ui_relay_probe_ms(void);

void ui_work_start(void);
/** Block until every job queued so far has run, the network's too (done
 *  steps included); the workers' free stacks are wiped. Not on the LVGL task. */
void ui_work_quiesce(void);
/** The lock: state kept outside the pages (the emergency calculation
 *  between two pages, relay and storage results) zeroed. LVGL task. */
void ui_calc_pages_wipe(void);
void ui_settings_wipe(void);

#endif /* UI_SCREENS_H */
