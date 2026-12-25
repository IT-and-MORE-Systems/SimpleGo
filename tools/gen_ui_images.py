#!/usr/bin/env python3
# SimpleGo - gen_ui_images.py
# SPDX-License-Identifier: AGPL-3.0
#
# Pre-renders the P4 UI's icons and glow effects from the approved
# artboards' SVG paths (24 x 24 viewBox) and CSS, as LVGL images in flash:
#
#   python tools/gen_ui_images.py FONT_DIR
#
# FONT_DIR: the font folder of tools/gen_ui_fonts.py (the GO label is
# rendered with SpaceGrotesk-Bold.ttf). Needs Pillow.
#
# Output: devices/esp32p4_common/ui/images/ui_img_*.c and ui_images.h.
#
# What is rendered here (as CSS draws it, 8x supersampled, area-averaged):
#  - Leuchtring icons: 2 or 2.5 px gold ring, radial disc from #2A2416 at
#    the top to #0F0F11 (radial-gradient(120% 140% at 50% 0%, ... 70%)),
#    outer glow box-shadow 0 0 14px gold at 25 %, inner icon stroke #FFF3C4
#    with drop-shadow(0 0 4px gold at 80 %)
#  - the GO button: its body in three parts (left cap, centre column,
#    right cap) for the stretched pill, its label in four blur steps, the
#    action labels and the search icon of its drags, the dock chevrons,
#    and the sheen ring that runs around its rim
#  - the SimpleGo mark with its radial glow (welcome), and on the light
#    disc in the centre of the QR code
#  - plain stroke icons (back, chevrons, eye, search, keyboard keys)
# CSS blur radius b is drawn as a Gaussian with sigma b / 2 (the CSS
# definition of box-shadow and drop-shadow blur).
#
# Formats (the panel runs at 24 bit, RGB888): ARGB8888 for images with
# alpha, A8 (drawn in gold) for glows that are gold only, RGB888 for opaque
# images. No dithering: at 24 bit the gradients have no visible steps.
#
# Packing (Phone 17): every image of PACK_MIN bytes or more is stored as
# raw deflate; ui/theme/ui_img_unpack.c inflates an image into PSRAM when
# it is drawn and frees it when nothing shows it (Phone 19f) (the images
# are half of the 5.25 MB app slot). Those descriptors are written without const and with data
# NULL until then; ui_img_packed.c lists them.
#
# Accent colours (Phone 17): every ARGB8888 image is drawn in gold and
# recoloured on the device for the chosen accent (ui/theme/ui_accent.c),
# except the ones in NEUTRAL (grey or another tone). Those images are
# written without const, and ui_img_accent.c lists them.

import math
import os
import zlib
import re
import sys

from PIL import Image, ImageChops, ImageDraw, ImageFilter, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, 'devices', 'esp32p4_common', 'ui', 'images')
SS = 8                       # supersampling factor

GOLD = (0xD4, 0xAF, 0x37)
GOLD_LIGHT = (0xFF, 0xF3, 0xC4)
DISC_TOP = (0x2A, 0x24, 0x16)
SHEET = (0x0F, 0x0F, 0x11)
TEXT = (0xF2, 0xF2, 0xF2)
SECONDARY = (0x9C, 0x9C, 0xA3)
CHEVRON = (0x5C, 0x5C, 0x62)
WARNING = (0xF2, 0xA2, 0x3A)       # tokens.json "warning" (dark; template release 1: #F2A23A)
GOLD_SOFT = (0xEA, 0xCB, 0x6B)     # the file icons' stroke (ConvFiles)
AMBER = (0xF2, 0xA2, 0x3A)         # Phone 18 addendum: the fixed warning amber
AMBER_LIGHT = (0xFF, 0xE2, 0xB0)   # its icon stroke
WARNING_LIGHT = (0xFF, 0xE2, 0xB0)  # its icon stroke (the amber's, template release 1)

# images without gold: never recoloured for an accent
NEUTRAL = {
    # template release 1: icons drawn dark on a gold tile
    'ui_img_sr_vault_dark', 'ui_img_sr_apps_dark', 'ui_img_sr_spaces_dark',
    'ui_img_c18_spaces_dark', 'ui_img_c18_star_dark', 'ui_img_c18_people_dark', 'ui_img_c18_folder_dark',
    'ui_img_c18_heart_dark', 'ui_img_c18_briefcase_dark', 'ui_img_c18_home_dark', 'ui_img_c18_chats_dark',
    'ui_img_play', 'ui_img_play_32',
    'ui_img_shield_dark_20', 'ui_img_timer_14', 'ui_img_free_slot_40',
    # Phone 19: the Dock's red X, its amber mute bell, the dashed free slot
    # and the icons drawn dark on a chosen (gold) tile
    'ui_img_dk_x', 'ui_img_dk_bellx', 'ui_img_dk_free_50',
    'ui_img_dk_moon_dark', 'ui_img_dk_power_dark', 'ui_img_dk_bellx_dark', 'ui_img_dk_m_dark',
    'ui_img_dk_count_dark',
    'ui_img_shield_clean', 'ui_img_shield_meta', 'ui_img_shield_loc', 'ui_img_shield_unknown',
    'ui_img_shield_clean_14', 'ui_img_shield_meta_14', 'ui_img_shield_loc_14',
    'ui_img_shield_clean_24', 'ui_img_shield_warn_56',
    'ui_img_chevron_row', 'ui_img_eye', 'ui_img_eye_off', 'ui_img_dots', 'ui_img_key_shift',
    'ui_img_key_shift_on', 'ui_img_key_backspace', 'ui_img_plate_arrow', 'ui_img_plate_arrow_off',
    'ui_img_plus_dark', 'ui_img_calc_del', 'ui_img_lr_warning_72', 'ui_img_check_dark_26',
    'ui_img_key_return', 'ui_img_go_off_cap_l', 'ui_img_go_off_mid', 'ui_img_go_off_cap_r',
    'ui_img_go_label_off',
    # Phone 18: the amber of the unknown file server is fixed, never the accent
    'ui_img_lr_amber_96', 'ui_img_eye_amber_16', 'ui_img_chevron_14', 'ui_img_check_dark_16',
    'ui_img_sec_refresh_dark',
    # Phone 23: the menus' Delete is red on every accent
    'ui_img_m20_trash', 'ui_img_lr_trash_danger_44', 'ui_img_go_label_cancel',
    # Phone 24: white glyphs, recoloured when they are placed (quick row, swipe arrow, ticks, shield arrow)
    'ui_img_q16_reply', 'ui_img_q16_react', 'ui_img_q16_edit', 'ui_img_q16_trash', 'ui_img_sw_reply_24',
    'ui_img_q_open_12', 'ui_img_tick1_14', 'ui_img_tick2_14',
} | {f'ui_img_swatch_{i}_{px}' for px in (64, 56) for i in range(9)}

# ---- icon paths of the artboards (24 x 24 viewBox) ----
ICONS = {
    # Phone 18 (phone-18-design): files in the chat, the vault's areas, the
    # unknown file server
    'document': '<path d="M6 3h9l4 4v14H6z"/><path d="M14 3v5h5"/>',
    'mic': '<path d="M12 3a3 3 0 013 3v6a3 3 0 01-6 0V6a3 3 0 013-3z"/><path d="M5.5 11a6.5 6.5 0 0013 0M12 17.5V21"/>',
    'x': '<path d="M7 7l10 10M17 7L7 17"/>',
    'folder': '<path d="M3.5 7.5a2 2 0 012-2h4l2 2.5h7a2 2 0 012 2v7.5a2 2 0 01-2 2h-13a2 2 0 01-2-2z"/>',
    'folder_move': '<path d="M3.5 7.5a2 2 0 012-2h4l2 2.5h7a2 2 0 012 2v7.5a2 2 0 01-2 2h-13a2 2 0 01-2-2z"/>'
                   '<path d="M9 13.5h6M12.5 11l2.5 2.5-2.5 2.5"/>',
    'copy': '<rect x="8.5" y="8.5" width="11" height="11" rx="2"/>'
            '<path d="M15.5 8.5V6a1.5 1.5 0 00-1.5-1.5H6A1.5 1.5 0 004.5 6v8A1.5 1.5 0 006 15.5h2.5"/>',
    'pencil': '<path d="M4 20h4l10.5-10.5a2.1 2.1 0 00-4-4L4 16z"/><path d="M13.5 6.5l4 4"/>',
    # Phone 23b: the message menu's Reply and Forward
    'reply': '<path d="M9 17l-5-5 5-5"/><path d="M20 18v-2a4 4 0 00-4-4H4"/>',
    'forward': '<path d="M15 17l5-5-5-5"/><path d="M4 18v-2a4 4 0 014-4h12"/>',
    'trash18': '<path d="M4 7h16M9 7V4h6v3M6.5 7l1 13h9l1-13"/><path d="M10 11v5M14 11v5"/>',
    'info': '<circle cx="12" cy="12" r="9"/><path d="M12 11v5M12 8h.01"/>',
    'info_i': '<path d="M12 10.6v6.2M12 7.2h.01"/>',      # Phone 18s: the viewer's "i" (the ring is the circle)
    'server': '<rect x="4" y="4" width="16" height="7" rx="1.5"/><rect x="4" y="13" width="16" height="7" rx="1.5"/>'
              '<path d="M8 7.5h.01M8 16.5h.01"/>',
    'help': '<circle cx="12" cy="12" r="9"/><path d="M9.6 9.4a2.5 2.5 0 014.8.9c0 1.7-2.4 2.2-2.4 3.7M12 17.3h.01"/>',
    'warning18': '<path d="M12 3.5l9 16H3z"/><path d="M12 10v4.5M12 17.5h.01"/>',
    'star': '<path d="M12 3.5l2.6 5.3 5.9.9-4.3 4.1 1 5.8L12 16.8l-5.2 2.8 1-5.8-4.3-4.1 5.9-.9z"/>',
    # Phone 18 addendum 3: the vault's view switch (the view it switches
    # to) and the video mark
    'view_grid': '<rect x="4" y="4" width="6.5" height="6.5" rx="1.5"/><rect x="13.5" y="4" width="6.5" height="6.5" rx="1.5"/>'
                 '<rect x="4" y="13.5" width="6.5" height="6.5" rx="1.5"/><rect x="13.5" y="13.5" width="6.5" height="6.5" rx="1.5"/>',
    'view_list': '<path d="M9 6.5h11M9 12h11M9 17.5h11"/><path d="M4.5 6.5h.01M4.5 12h.01M4.5 17.5h.01"/>',
    'play': '<path d="M8 5.5l11 6.5-11 6.5z" fill="#fff"/>',
    # Phone 18 addendum 4 (Vault6Home): the six areas
    'video': '<rect x="3" y="5.5" width="18" height="13" rx="2.5"/><path d="M10.2 9.3v5.4l4.6-2.7z"/>',
    'doc_lines': '<path d="M6 3h9l4 4v14H6z"/><path d="M14 3v5h5"/><path d="M9 12.5h7M9 15.5h7M9 18.5h4.5"/>',
    'shield_tick': '<path d="M12 3l7.5 2.8v5.7c0 4.6-3.2 8-7.5 9.4-4.3-1.4-7.5-4.8-7.5-9.4V5.8z"/>'
                   '<path d="M8.8 12l2.3 2.3 4.2-4.4"/>',
    'music': '<path d="M9.5 17.5V6.2l9-2v11"/><circle cx="7" cy="17.5" r="2.5"/><circle cx="16" cy="15.2" r="2.5"/>',
    'timer': '<circle cx="12" cy="13.2" r="7.6"/><path d="M12 9.6v3.6l2.4 1.7M9.4 2.8h5.2"/>',
    'pencil_line': '<path d="M4 21h16"/><path d="M7.5 17.5l-.6-3.6L15.2 5.6a1.9 1.9 0 012.7 0l.9.9a1.9 1.9 0 010 2.7l-8.3 8.3z"/>',
    'clock18': '<circle cx="12" cy="12" r="8.5"/><path d="M12 7.5v5l3 2"/>',
    'ban': '<circle cx="12" cy="12" r="8.5"/><path d="M8.5 8.5l7 7"/>',
    'shield_check': '<path d="M12 3l7 3v5c0 4.5-3 8-7 10-4-2-7-5.5-7-10V6z"/><path d="M9 12l2 2 4-4"/>',
    'photo': '<rect x="3.5" y="5" width="17" height="14" rx="2"/><circle cx="9" cy="10" r="1.8"/>'
             '<path d="M20 16l-5-5-8 8"/>',
    'wifi': '<path d="M3 9.5a13 13 0 0118 0M6 13a8.5 8.5 0 0112 0M9 16.5a4 4 0 016 0"/><path d="M12 20h.01"/>',
    'check': '<path d="M5 12.5l4.5 4.5L19 7.5"/>',
    'lock': '<rect x="5" y="10" width="14" height="10" rx="2"/><path d="M8 10V7.5a4 4 0 018 0V10"/>',
    'lock_small': '<rect x="5" y="11" width="14" height="10" rx="2"/><path d="M8 11V8a4 4 0 018 0v3"/>',
    'link': '<path d="M10 14a4 4 0 005.7 0l3-3a4 4 0 00-5.7-5.7l-1 1"/><path d="M14 10a4 4 0 00-5.7 0l-3 3a4 4 0 005.7 5.7l1-1"/>',
    'settings': '<circle cx="12" cy="12" r="3"/><path d="M12 3v2.5M12 18.5V21M3 12h2.5M18.5 12H21M5.6 5.6l1.8 1.8M16.6 16.6l1.8 1.8M5.6 18.4l1.8-1.8M16.6 7.4l1.8-1.8"/>',
    'relays': '<rect x="4" y="4" width="16" height="7" rx="1.5"/><rect x="4" y="13" width="16" height="7" rx="1.5"/><path d="M8 7.5h.01M8 16.5h.01"/>',
    'display': '<circle cx="12" cy="12" r="4"/><path d="M12 2.5v2M12 19.5v2M2.5 12h2M19.5 12h2M5.3 5.3l1.4 1.4M17.3 17.3l1.4 1.4M5.3 18.7l1.4-1.4M17.3 6.7l1.4-1.4"/>',
    'storage': '<path d="M7 3h8l4 4v14H7z"/><path d="M10 6v3M13 6v3M16 8v1"/>',
    # Phone 18f: Settings > Files, When you receive
    'download': '<path d="M12 4.5v9.5M8.2 10.4l3.8 3.8 3.8-3.8"/><path d="M5 15.5v3.5h14v-3.5"/>',
    'about': '<circle cx="12" cy="12" r="9"/><path d="M12 11v5M12 8h.01"/>',
    # not drawn in the artboards: a clock for the time zone (the about
    # icon's circle and stroke)
    'clock': '<circle cx="12" cy="12" r="9"/><path d="M12 7v5l3.5 2.5"/>',
    'send': '<path d="M5 12h13M13 6l6 6-6 6"/>',
    # Phone 17 (Setup2bColour, Settings): the palette of Appearance
    'palette': '<circle cx="12" cy="12" r="9"/><circle cx="8.5" cy="10" r="1.3"/><circle cx="12" cy="7.5" r="1.3"/>'
               '<circle cx="15.5" cy="10" r="1.3"/><path d="M12 21a3 3 0 010-6h2.5"/>',
    # Phone 17b (Settings): the sparkle of Backgrounds
    'sparkle': '<path d="M12 3l1.8 5.2L19 10l-5.2 1.8L12 17l-1.8-5.2L5 10l5.2-1.8z"/>'
               '<path d="M19 16l.7 2 2 .7-2 .7-.7 2-.7-2-2-.7 2-.7z"/>',
    'back': '<path d="M15 5l-7 7 7 7"/>',
    'chevron_right': '<path d="M9 6l6 6-6 6"/>',
    'eye': '<path d="M2.5 12S6 5.5 12 5.5 21.5 12 21.5 12 18 18.5 12 18.5 2.5 12 2.5 12z"/><circle cx="12" cy="12" r="3"/>',
    # not drawn in the artboards: the eye with a stroke through it, for
    # "hide password" (same stroke, same size)
    'eye_off': '<path d="M2.5 12S6 5.5 12 5.5 21.5 12 21.5 12 18 18.5 12 18.5 2.5 12 2.5 12z"/><circle cx="12" cy="12" r="3"/><path d="M4 4l16 16"/>',
    'search': '<circle cx="11" cy="11" r="6.5"/><path d="M16 16l4.5 4.5"/>',
    'shift': '<path d="M12 4l8 8h-4.5v7h-7v-7H4z"/>',
    'shift_on': '<path d="M12 4l8 8h-4.5v7h-7v-7H4z" fill="#F2F2F2"/>',
    'backspace': '<path d="M9 5h11v14H9l-6-7z"/><path d="M12.5 9.5l5 5M17.5 9.5l-5 5"/>',
    'trash': '<path d="M4.5 7h15M10 4h4M6.5 7l1 13h9l1-13"/><path d="M10 11v5M14 11v5"/>',
    # Phone 15 (phone-15-design): calculator lock, emergency profile, vault
    'calculator': '<rect x="5" y="3" width="14" height="18" rx="2"/><path d="M8 7h8M8.5 11.5h.01M12 11.5h.01M15.5 11.5h.01M8.5 15h.01M12 15h.01M15.5 15h.01M8.5 18h.01M12 18h.01"/>',
    'lock_open': '<rect x="5" y="10" width="14" height="10" rx="2"/><path d="M8 10V7.5a4 4 0 017.6-1.7"/>',
    'key': '<circle cx="8" cy="14" r="4"/><path d="M11 11l8-8M16 6l2 2M14 8l2 2"/>',
    'shield_alert': '<path d="M12 3l7 3v5c0 4.5-3 8-7 10-4-2-7-5.5-7-10V6z"/><path d="M12 8v5M12 16h.01"/>',
    'people': '<circle cx="9" cy="9" r="3"/><path d="M3.5 19c.8-3 3-4.5 5.5-4.5s4.7 1.5 5.5 4.5"/><circle cx="17" cy="8" r="2.5"/><path d="M16 13.2c2.2.2 3.9 1.6 4.5 4.3"/>',
    'erase': '<path d="M4 7h16M9 7V4h6v3M6.5 7l1 13h9l1-13"/><path d="M10 11v5M14 11v5"/>',
    'vault': '<rect x="3.5" y="5" width="17" height="14" rx="2.5"/><circle cx="12" cy="12" r="3"/><path d="M12 9v1M12 14v1M9 12h1M14 12h1M17 9.5v5"/>',
    # Phone 19e (P19e-1-SecHome): the security centre's tiles and card
    'sec_tor': '<circle cx="12" cy="12" r="9"/><circle cx="12" cy="12" r="5.5"/><circle cx="12" cy="12" r="1.8"/>',
    'sec_power': '<path d="M12 3.5v8"/><path d="M7.2 6.8a8 8 0 109.6 0"/>',
    'sec_verified': '<circle cx="9.5" cy="8" r="3.4"/><path d="M3.5 19.5c.8-3.4 3.2-5.3 6-5.3 1.5 0 2.8.4 3.9 1.2"/>'
                    '<path d="M14.2 17.3l2.2 2.2 4.3-4.6"/>',
    'sec_chip': '<rect x="6.5" y="6.5" width="11" height="11" rx="1.8"/><rect x="10" y="10" width="4" height="4" rx=".6"/>'
                '<path d="M9.5 3.5v3M14.5 3.5v3M9.5 17.5v3M14.5 17.5v3M3.5 9.5h3M3.5 14.5h3M17.5 9.5h3M17.5 14.5h3"/>',
    'sec_bars': '<path d="M5 19.5v-6M12 19.5v-11M19 19.5v-15"/>',
    'sec_refresh': '<path d="M19.5 12a7.5 7.5 0 11-2.4-5.5"/><path d="M18 3.5v4h-4"/>',
    'vault_tile': '<rect x="3.5" y="5" width="17" height="14" rx="2.5"/><circle cx="12" cy="12" r="3"/><path d="M12 9v1M12 14v1M9 12h1M14 12h1"/>',
    'note': '<path d="M6 3h9l4 4v14H6z"/><path d="M14 3v5h5M9 12h7M9 16h5"/>',
    'edit': '<path d="M5 19l1-4L16 5l3 3L9 18z"/><path d="M14 7l3 3"/>',
    'plus': '<path d="M12 5v14M5 12h14"/>',
    # not drawn in the artboards: a warning triangle for the entropy safe
    # state (the stroke of the other icons)
    'warning': '<path d="M12 4l9 16H3z"/><path d="M12 10v4.5M12 17.5h.01"/>',
    # GoReference: push GO right, the scan tile; Scan.dc.html: the camera
    'scan': '<path d="M4 8V5a1 1 0 011-1h3M16 4h3a1 1 0 011 1v3M20 16v3a1 1 0 01-1 1h-3M8 20H5a1 1 0 01-1-1v-3"/><path d="M8 12h8"/>',
    'camera': '<path d="M4 8h3l2-2.5h6L17 8h3v11H4z"/><circle cx="12" cy="13.5" r="3.5"/>',
    # ConversationReference: the reaction set (r_down is r_up turned by 180 degrees)
    'r_up': '<path d="M7 11v9H4v-9z"/><path d="M7 11l4-7c1.5 0 2.5 1 2.2 2.6L12.5 10H19a2 2 0 012 2.3l-1.2 6A2 2 0 0117.8 20H7"/>',
    'r_smile': '<circle cx="12" cy="12" r="9"/><path d="M9 10h.01M15 10h.01"/><path d="M8.5 14a4 4 0 007 0"/>',
    # Phone 17c (KbHelp): Settings > Typing, the nine gestures, and the
    # keyboard of its row in Settings (not drawn in the artboards)
    'kb_tap': '<circle cx="12" cy="12" r="3"/><path d="M12 3v3M12 18v3M3 12h3M18 12h3"/>',
    'kb_up': '<path d="M12 19V5M6 11l6-6 6 6"/>',
    'kb_down': '<path d="M12 5v14M6 13l6 6 6-6"/>',
    'kb_hold': '<circle cx="12" cy="12" r="8"/><path d="M12 8v4l3 2"/>',
    'kb_space': '<path d="M4 12h16M8 8l-4 4 4 4M16 8l4 4-4 4"/>',
    'kb_words': '<path d="M20 12H8M12 8l-4 4 4 4"/><path d="M20 6v12"/>',
    'kb_caps': '<path d="M12 4l7 7h-4v5H9v-5H5z"/><path d="M8 20h8"/>',
    'kb_stop': '<circle cx="8" cy="16" r="1.6"/><circle cx="16" cy="16" r="1.6"/><path d="M5 9h14"/>',
    'kb_smiley': '<circle cx="12" cy="12" r="9"/><path d="M8 14.5c1 1.6 2.4 2.4 4 2.4s3-.8 4-2.4"/><path d="M9 9.5h.01M15 9.5h.01"/>',
    'keyboard': '<rect x="3" y="6" width="18" height="12" rx="2"/><path d="M7 10h.01M10.3 10h.01M13.7 10h.01M17 10h.01M8 14h8"/>',
    # Phone 17c (EmojiField): the smiley at the start of the message field;
    # its eyes are dots 2.8 px wide (a stroke of 2 around r 0.4, filled)
    'field_smiley': '<circle cx="12" cy="12" r="9"/><path d="M8 14.5c1 1.6 2.4 2.4 4 2.4s3-.8 4-2.4"/>'
                    '<circle cx="9" cy="9.5" r="0.4" fill="x"/><circle cx="15" cy="9.5" r="0.4" fill="x"/>',
    'r_laugh': '<circle cx="12" cy="12" r="9"/><path d="M8 10.5c.7-1 1.8-1 2.5 0M13.5 10.5c.7-1 1.8-1 2.5 0"/><path d="M7.5 13.5h9a4.5 4.5 0 01-9 0z" fill="#D4AF37"/>',
    'r_sad': '<circle cx="12" cy="12" r="9"/><path d="M9 10h.01M15 10h.01"/><path d="M8.5 16.5a4 4 0 017 0"/><path d="M17.5 12.5c0 .9-.5 1.5-1 1.5s-1-.6-1-1.5.5-1.6 1-2.2c.5.6 1 1.3 1 2.2z" fill="#D4AF37"/>',
    'r_heart': '<path d="M12 20s-7-4.4-7-10a4 4 0 017-2.6A4 4 0 0119 10c0 5.6-7 10-7 10z" fill="#D4AF37"/>',
    'r_launch': '<path d="M12 3c3 2 5 5.5 4.5 10.5L12 17l-4.5-3.5C7 8.5 9 5 12 3z"/><circle cx="12" cy="9.5" r="1.6"/><path d="M7.5 13.5L5 16.5l3 .5M16.5 13.5l2.5 3-3 .5M10.5 19l1.5 2.5 1.5-2.5"/>',
    'r_check': '<circle cx="12" cy="12" r="9"/><path d="M8 12.5l2.7 2.7L16 9.5"/>',
    # Phone 17 (ConvMainTray, ConvMainTyping): the attachment tiles, the return key
    'gallery': '<path d="M5 5h14a2 2 0 012 2v10a2 2 0 01-2 2H5a2 2 0 01-2-2V7a2 2 0 012-2z '
               'M9 8.4a1.6 1.6 0 110 3.2 1.6 1.6 0 010-3.2z M21 16l-5-5-8 8"/>',
    'camera_tile': '<path d="M4 8h3l2-3h6l2 3h3v11H4z M12 9.5a3.5 3.5 0 110 7 3.5 3.5 0 010-7z"/>',
    'file': '<path d="M6 3h8l4 4v14H6z M14 3v4h4"/>',
    'return': '<path d="M19 6v5a3 3 0 01-3 3H6"/><path d="M10 10l-4 4 4 4"/>',
    # Phone 17b (not drawn in the artboards): a speech bubble, the menu's Chats tile
    'chats': '<path d="M5 5h14a2 2 0 012 2v8a2 2 0 01-2 2h-7l-5 4v-4H5a2 2 0 01-2-2V7a2 2 0 012-2z"/>',
}
GO_TEXT = (0xF7, 0xE7, 0xA6)     # GoReference: the action labels and the search icon
DOTS = [(12, 5.5), (12, 12), (12, 18.5)]   # three-dot menu, r 1.8, filled


# ---------------------------------------------------------------------------
# SVG path flattening (the commands the artboards use)
# ---------------------------------------------------------------------------

def _tokens(d):
    for m in re.finditer(r'[MmLlHhVvAaZzCcSsQq]|-?(?:\d+\.?\d*|\.\d+)(?:e-?\d+)?', d):
        yield m.group(0)


def _arc_points(x1, y1, rx, ry, phi, fa, fs, x2, y2):
    """SVG elliptical arc to points (endpoint parameterisation, F.6.5)."""
    if rx == 0 or ry == 0:
        return [(x2, y2)]
    phi = math.radians(phi)
    cp, sp = math.cos(phi), math.sin(phi)
    dx, dy = (x1 - x2) / 2, (y1 - y2) / 2
    x1p = cp * dx + sp * dy
    y1p = -sp * dx + cp * dy
    rx, ry = abs(rx), abs(ry)
    lam = (x1p ** 2) / (rx ** 2) + (y1p ** 2) / (ry ** 2)
    if lam > 1:
        s = math.sqrt(lam)
        rx, ry = rx * s, ry * s
    num = rx * rx * ry * ry - rx * rx * y1p * y1p - ry * ry * x1p * x1p
    den = rx * rx * y1p * y1p + ry * ry * x1p * x1p
    co = math.sqrt(max(0.0, num / den)) if den else 0.0
    if fa == fs:
        co = -co
    cxp = co * rx * y1p / ry
    cyp = -co * ry * x1p / rx
    cx = cp * cxp - sp * cyp + (x1 + x2) / 2
    cy = sp * cxp + cp * cyp + (y1 + y2) / 2

    def ang(ux, uy, vx, vy):
        a = math.atan2(ux * vy - uy * vx, ux * vx + uy * vy)
        return a
    t1 = ang(1, 0, (x1p - cxp) / rx, (y1p - cyp) / ry)
    dt = ang((x1p - cxp) / rx, (y1p - cyp) / ry, (-x1p - cxp) / rx, (-y1p - cyp) / ry)
    if not fs and dt > 0:
        dt -= 2 * math.pi
    elif fs and dt < 0:
        dt += 2 * math.pi
    n = max(8, int(abs(dt) / (math.pi / 64)))
    pts = []
    for i in range(1, n + 1):
        t = t1 + dt * i / n
        x = cp * rx * math.cos(t) - sp * ry * math.sin(t) + cx
        y = sp * rx * math.cos(t) + cp * ry * math.sin(t) + cy
        pts.append((x, y))
    return pts


def _cubic(p0, p1, p2, p3, n=24):
    pts = []
    for i in range(1, n + 1):
        t = i / n
        a = (1 - t) ** 3
        b = 3 * (1 - t) ** 2 * t
        c = 3 * (1 - t) * t * t
        d = t ** 3
        pts.append((a * p0[0] + b * p1[0] + c * p2[0] + d * p3[0],
                    a * p0[1] + b * p1[1] + c * p2[1] + d * p3[1]))
    return pts


def path_to_polys(d):
    """List of (points, closed)."""
    toks = list(_tokens(d))
    i = 0
    polys = []
    cur = None
    x = y = 0.0
    sx = sy = 0.0
    cmd = None
    last_ctrl = None

    def num():
        nonlocal i
        v = float(toks[i])
        i += 1
        return v

    def flag():
        # arc flags may be written without separators ("a4 4 0 005.7 0")
        nonlocal i
        t = toks[i]
        if t in ('0', '1'):
            i += 1
            return int(t)
        # "005.7" was tokenised as one number: split the leading flag
        v = t[0]
        toks[i] = t[1:]
        return int(v)

    while i < len(toks):
        t = toks[i]
        if re.fullmatch(r'[A-Za-z]', t):
            cmd = t
            i += 1
            if cmd in 'Zz':
                if cur:
                    polys.append((cur, True))
                cur = None
                x, y = sx, sy
                continue
        rel = cmd.islower()
        c = cmd.upper()
        if c == 'M':
            nx, ny = num(), num()
            if rel:
                nx, ny = x + nx, y + ny
            if cur:
                polys.append((cur, False))
            cur = [(nx, ny)]
            x, y = sx, sy = nx, ny
            cmd = 'l' if rel else 'L'
            last_ctrl = None
        elif c == 'L':
            nx, ny = num(), num()
            if rel:
                nx, ny = x + nx, y + ny
            cur.append((nx, ny))
            x, y = nx, ny
            last_ctrl = None
        elif c == 'H':
            nx = num()
            x = x + nx if rel else nx
            cur.append((x, y))
            last_ctrl = None
        elif c == 'V':
            ny = num()
            y = y + ny if rel else ny
            cur.append((x, y))
            last_ctrl = None
        elif c == 'A':
            rx, ry, phi = num(), num(), num()
            fa = flag()
            fs = flag()
            nx, ny = num(), num()
            if rel:
                nx, ny = x + nx, y + ny
            cur.extend(_arc_points(x, y, rx, ry, phi, fa, fs, nx, ny))
            x, y = nx, ny
            last_ctrl = None
        elif c == 'C':
            x1, y1, x2, y2, nx, ny = num(), num(), num(), num(), num(), num()
            if rel:
                x1, y1, x2, y2, nx, ny = x + x1, y + y1, x + x2, y + y2, x + nx, y + ny
            cur.extend(_cubic((x, y), (x1, y1), (x2, y2), (nx, ny)))
            last_ctrl = (x2, y2)
            x, y = nx, ny
        elif c == 'Q':
            qx, qy, nx, ny = num(), num(), num(), num()
            if rel:
                qx, qy, nx, ny = x + qx, y + qy, x + nx, y + ny
            c1 = (x + 2 / 3 * (qx - x), y + 2 / 3 * (qy - y))
            c2 = (nx + 2 / 3 * (qx - nx), ny + 2 / 3 * (qy - ny))
            cur.extend(_cubic((x, y), c1, c2, (nx, ny)))
            last_ctrl = None
            x, y = nx, ny
        elif c == 'S':
            x2, y2, nx, ny = num(), num(), num(), num()
            if rel:
                x2, y2, nx, ny = x + x2, y + y2, x + nx, y + ny
            x1, y1 = (2 * x - last_ctrl[0], 2 * y - last_ctrl[1]) if last_ctrl else (x, y)
            cur.extend(_cubic((x, y), (x1, y1), (x2, y2), (nx, ny)))
            last_ctrl = (x2, y2)
            x, y = nx, ny
        else:
            raise ValueError(f'path command {cmd}')
    if cur:
        polys.append((cur, False))
    return polys


def circle_poly(cx, cy, r, n=96):
    return [(cx + r * math.cos(2 * math.pi * k / n), cy + r * math.sin(2 * math.pi * k / n)) for k in range(n)]


def rect_poly(x, y, w, h, rx):
    if rx <= 0:
        return [(x, y), (x + w, y), (x + w, y + h), (x, y + h)]
    pts = []
    for cx, cy, a0 in ((x + w - rx, y + rx, -90), (x + w - rx, y + h - rx, 0),
                       (x + rx, y + h - rx, 90), (x + rx, y + rx, 180)):
        for k in range(13):
            a = math.radians(a0 + 90 * k / 12)
            pts.append((cx + rx * math.cos(a), cy + rx * math.sin(a)))
    return pts


def parse_icon(svg):
    """(stroked polys, filled polys) of an icon snippet ('r_down': r_up
    turned by 180 degrees about the centre, as the reference's
    transform="rotate(180 12 12)")."""
    if svg == 'r_down':
        s, f = parse_icon(ICONS['r_up'])
        turn = lambda polys: [([(24 - x, 24 - y) for x, y in pts], c) for pts, c in polys]
        return turn(s), turn(f)
    strokes, fills = [], []
    for m in re.finditer(r'<(path|circle|rect)([^>]*)/?>', svg):
        tag, attrs = m.group(1), m.group(2)
        a = dict(re.findall(r'(\w+)="([^"]*)"', attrs))
        if tag == 'path':
            polys = path_to_polys(a['d'])
        elif tag == 'circle':
            polys = [(circle_poly(float(a['cx']), float(a['cy']), float(a['r'])), True)]
        else:
            polys = [(rect_poly(float(a['x']), float(a['y']), float(a['width']),
                                float(a['height']), float(a.get('rx', 0))), True)]
        strokes.extend(polys)
        if a.get('fill') and a['fill'] != 'none':
            fills.extend(polys)
    return strokes, fills


# ---------------------------------------------------------------------------
# Rasterising (masks at SS x)
# ---------------------------------------------------------------------------

def stroke_mask(size, polys, scale, ox, oy, width, round_caps=True):
    """Alpha mask (L, size x size at SS) of stroked polylines."""
    W = size * SS
    m = Image.new('L', (W, W), 0)
    dr = ImageDraw.Draw(m)
    hw = width * SS / 2

    def P(p):
        return ((ox + p[0] * scale) * SS, (oy + p[1] * scale) * SS)
    for pts, closed in polys:
        q = [P(p) for p in pts]
        if closed and q[0] != q[-1]:
            q = q + [q[0]]
        if len(q) == 1:
            q = [q[0], (q[0][0] + 0.01 * SS, q[0][1])]
        for (x1, y1), (x2, y2) in zip(q, q[1:]):
            dx, dy = x2 - x1, y2 - y1
            ln = math.hypot(dx, dy)
            if ln < 1e-9:
                continue
            nx, ny = -dy / ln * hw, dx / ln * hw
            dr.polygon([(x1 + nx, y1 + ny), (x2 + nx, y2 + ny), (x2 - nx, y2 - ny), (x1 - nx, y1 - ny)], fill=255)
        if round_caps or closed:
            for (x1, y1) in q:
                dr.ellipse([x1 - hw, y1 - hw, x1 + hw, y1 + hw], fill=255)
    return m


def fill_mask(size, polys, scale, ox, oy):
    W = size * SS
    m = Image.new('L', (W, W), 0)
    dr = ImageDraw.Draw(m)
    for pts, _ in polys:
        dr.polygon([((ox + x * scale) * SS, (oy + y * scale) * SS) for x, y in pts], fill=255)
    return m


def disc_mask(size, cx, cy, r):
    W = size * SS
    m = Image.new('L', (W, W), 0)
    ImageDraw.Draw(m).ellipse([(cx - r) * SS, (cy - r) * SS, (cx + r) * SS, (cy + r) * SS], fill=255)
    return m


def down(m, size):
    return m.resize((size, size), Image.BOX)


def blur(m, sigma):
    return m.filter(ImageFilter.GaussianBlur(sigma)) if sigma > 0 else m


def solid(size, rgb):
    return Image.new('RGBA', (size, size), rgb + (255,))


def layer(rgb, alpha):
    im = Image.new('RGBA', alpha.size, rgb + (255,))
    im.putalpha(alpha)
    return im


def scale_alpha(m, f):
    return m.point(lambda v: int(round(v * f)))


def over(dst, src):
    return Image.alpha_composite(dst, src)


def lr_disc_rgb(size, cx, cy, d):
    """radial-gradient(120% 140% at 50% 0%, #2A2416 0%, #0F0F11 70%) of a
    d x d box centred at (cx, cy)."""
    im = Image.new('RGBA', (size, size), (0, 0, 0, 0))
    px = im.load()
    x0, y0 = cx - d / 2, cy - d / 2
    rx, ry = 1.2 * d, 1.4 * d                       # ellipse radii
    for y in range(size):
        for x in range(size):
            u = ((x + 0.5 - (x0 + d / 2)) / rx) ** 2 + ((y + 0.5 - y0) / ry) ** 2
            t = min(1.0, math.sqrt(u) / 0.7)
            px[x, y] = tuple(int(round(DISC_TOP[i] + (SHEET[i] - DISC_TOP[i]) * t)) for i in range(3)) + (255,)
    return im


def leuchtring(d, border, icon=None, icon_px=0, stroke=1.8, glow_blur=14, glow_opa=0.25,
               glow_y=0, icon_glow=True, margin=None, tone=None, centre=False):
    """A Leuchtring circle of diameter d (and its icon), with its glow.
    tone: (ring and glow, icon) colours; default gold. The warning tone is
    for warnings only, as the token says."""
    ring_rgb, icon_rgb = tone or (GOLD, GOLD_LIGHT)
    m = margin if margin is not None else glow_blur + abs(glow_y)
    size = d + 2 * m
    c = size / 2
    img = Image.new('RGBA', (size, size), (0, 0, 0, 0))
    # outer glow: the box blurred, gold
    sh = disc_mask(size, c, c + glow_y, d / 2)
    sh = down(blur(sh, glow_blur / 2 * SS), size)
    img = over(img, layer(ring_rgb, scale_alpha(sh, glow_opa)))
    disc = down(disc_mask(size, c, c, d / 2), size)
    grad = lr_disc_rgb(size, c, c, d)
    grad.putalpha(disc)
    img = over(img, grad)
    ring = ImageChops.subtract(disc_mask(size, c, c, d / 2), disc_mask(size, c, c, d / 2 - border))
    img = over(img, layer(ring_rgb, down(ring, size)))
    if icon:
        strokes, fills = parse_icon(ICONS[icon])
        sc = icon_px / 24
        ox = oy = c - icon_px / 2
        sm = stroke_mask(size, strokes, sc, ox, oy, stroke)
        if fills:
            sm = ImageChops.lighter(sm, fill_mask(size, fills, sc, ox, oy))
        if centre:
            # centred by its drawn shape, not its 24 x 24 box (addendum 5)
            bb = sm.getbbox()
            if bb:
                W = size * SS
                sm = ImageChops.offset(sm, round(W / 2 - (bb[0] + bb[2]) / 2), round(W / 2 - (bb[1] + bb[3]) / 2))
        sm = down(sm, size)
        if icon_glow:
            g = blur(sm, 2)           # drop-shadow(0 0 4px gold .8)
            img = over(img, layer(ring_rgb, scale_alpha(g, 0.8)))
        img = over(img, layer(icon_rgb, sm))
    return img


SHIELD = '<path d="M12 2.5l8 3v6c0 5-3.4 8.6-8 10-4.6-1.4-8-5-8-10v-6z"/>'
SHIELD_GLYPH = {
    'tick': '<path d="M8.3 12.2l2.5 2.5 4.9-5.1"/>',
    'bang': '<path d="M12 7.4v5.2M12 16.2h.01"/>',
    'pin': '<path d="M12 16.6s-2.9-2.9-2.9-5.3a2.9 2.9 0 015.8 0c0 2.4-2.9 5.3-2.9 5.3z"/>',
    'ask': '<path d="M9.9 9.4a2.2 2.2 0 014.2.8c0 1.5-2.1 1.9-2.1 3.2M12 16.3h.01"/>',
}


def dashed_ring(d, width, rgb, dashes=14):
    """Addendum 5: a circle of diameter d, a dashed line of width px."""
    W = d * SS
    m = Image.new('L', (W, W), 0)
    dr = ImageDraw.Draw(m)
    r = (d - width) / 2 * SS
    c = W / 2
    step = 360 / dashes
    for k in range(dashes):
        a0 = k * step
        dr.arc([c - r - width * SS / 2, c - r - width * SS / 2, c + r + width * SS / 2, c + r + width * SS / 2],
               a0, a0 + step * 0.55, fill=255, width=int(width * SS))
    return layer(rgb, down(m, d))


def shield_mark(px, rgb, glyph, glow=True):
    """Addendum 4 (VaultSelectMeta): a shield filled in rgb with a dark
    glyph, px high, with a soft glow of its colour (0 0 6px at .45)."""
    m = 4 if glow else 1
    size = px + 2 * m
    sc = px / 24
    s_strokes, s_fills = parse_icon(SHIELD)
    body = fill_mask(size, s_strokes, sc, m, m)
    img = Image.new('RGBA', (size, size), (0, 0, 0, 0))
    if glow:
        g = down(blur(body, 3 * SS), size)
        img = over(img, layer(rgb, scale_alpha(g, 0.45)))
    img = over(img, layer(rgb, down(body, size)))
    strokes, fills = parse_icon(SHIELD_GLYPH[glyph])
    gm = stroke_mask(size, strokes, sc, m, m, 2.2)
    if fills:
        gm = ImageChops.lighter(gm, fill_mask(size, fills, sc, m, m))
    img = over(img, layer((0x0A, 0x0A, 0x0B), down(gm, size)))
    return img


def plain_icon(icon, px, rgb, stroke, box=None, dots=False):
    """A stroked icon without ring, icon px x px centred in box x box."""
    box = box or px
    sc = px / 24
    o = (box - px) / 2
    if dots:
        polys = [(circle_poly(x, y, 1.8), True) for x, y in DOTS]
        m = fill_mask(box, polys, sc, o, o)
    else:
        strokes, fills = parse_icon(ICONS.get(icon, icon))
        m = stroke_mask(box, strokes, sc, o, o, stroke)
        if fills:
            m = ImageChops.lighter(m, fill_mask(box, fills, sc, o, o))
    return layer(rgb, down(m, box))


def mark(size_px, bg=None, box=None):
    """The SimpleGo mark (400 units: gold disc r 200, black r 185, three
    gold dots r 33)."""
    box = box or size_px
    sc = size_px / 400
    o = (box - size_px) / 2
    img = Image.new('RGBA', (box, box), (0, 0, 0, 0))
    if bg:
        img = over(img, layer(bg, down(disc_mask(box, box / 2, box / 2, box / 2), box)))
    img = over(img, layer(GOLD, down(disc_mask(box, o + 200 * sc, o + 200 * sc, 200 * sc), box)))
    img = over(img, layer((0, 0, 0), down(disc_mask(box, o + 200 * sc, o + 200 * sc, 185 * sc), box)))
    for cx, cy in ((117.5, 142.5), (282.5, 142.5), (200, 277.5)):
        img = over(img, layer(GOLD, down(disc_mask(box, o + cx * sc, o + cy * sc, 33 * sc), box)))
    return img


def alpha8(v):
    """v (0..1) as 8-bit alpha."""
    return max(0, min(255, int(round(v * 255))))


def mark_glow():
    """Welcome: the 168 px mark in a radial glow inset -40 px:
    radial-gradient(circle, gold .28 0%, gold .08 45%, gold 0 70%)."""
    box = 168 + 80
    img = Image.new('RGBA', (box, box), (0, 0, 0, 0))
    a = Image.new('L', (box, box), 0)
    px = a.load()
    r_far = box / 2 * math.sqrt(2)            # 'circle' = farthest-corner
    for y in range(box):
        for x in range(box):
            t = math.hypot(x + 0.5 - box / 2, y + 0.5 - box / 2) / r_far
            if t <= 0.45:
                v = 0.28 + (0.08 - 0.28) * t / 0.45
            elif t <= 0.70:
                v = 0.08 * (1 - (t - 0.45) / 0.25)
            else:
                v = 0
            px[x, y] = alpha8(v)
    # the span is a circle (border-radius 50 %)
    a = ImageChops.multiply(a, down(disc_mask(box, box / 2, box / 2, box / 2), box))
    img = over(img, layer(GOLD, a))
    m = mark(168)
    img.alpha_composite(m, (40, 40))
    return img


def sheen_ring():
    """The GO sheen at angle 0: a ring from r GO_R to GO_R + 2.5 (the 2.5 px
    band around the button, inset -2.5 px) with
    conic-gradient(light 0 0deg, light .95 28deg, light 0 64deg)."""
    size = GO_PX + 5 + 2
    c = size / 2
    ring = ImageChops.subtract(disc_mask(size, c, c, GO_R + 2.5), disc_mask(size, c, c, GO_R))
    ring = down(ring, size)
    a = Image.new('L', (size, size), 0)
    px, rp = a.load(), ring.load()
    for y in range(size):
        for x in range(size):
            if not rp[x, y]:
                continue
            ang = math.degrees(math.atan2(x + 0.5 - c, -(y + 0.5 - c))) % 360   # 0 = up, clockwise
            if ang <= 28:
                v = 0.95 * ang / 28
            elif ang <= 64:
                v = 0.95 * (1 - (ang - 28) / 36)
            else:
                v = 0
            px[x, y] = int(round(v * rp[x, y]))
    return layer(GOLD_LIGHT, a)


GO_MARGIN = 44                   # glow margin of the GO body images
# Template release 1, section 3: GO is 66 u (was 72); 1 u = 1 px on the Phone
GO_PX = 66
GO_R = GO_PX / 2
GO_GLOW_STEPS = 9                # the glow from at rest to the menu open


def go_body():
    """The GO button without its label and without its glow (GoReference:
    2.5 px gold border, radial disc), 72 x 72. The pill is drawn from three
    parts of it: the left half, the centre column (repeated for the
    stretched middle) and the right half. Template release 1: 66 x 66."""
    img = leuchtring(GO_PX, 2.5, glow_blur=0, glow_opa=0, margin=0)
    c = img.size[0] // 2
    return (img.crop((0, 0, c, GO_PX)), img.crop((c, 0, c + 1, GO_PX)), img.crop((c, 0, GO_PX, GO_PX)))


def go_glow(glow_blur, glow_opa, glow_y):
    """The GO button's glow (box-shadow 0 glow_y glow_blur gold glow_opa) on
    its own, below the body: A8 (drawn gold), the 72 px disc in a 160 px
    image, in the body's three parts. GoReference: 0 0 22px .3; the menu
    open (Menu.dc.html): 0 10px 32px .35."""
    size = GO_PX + 2 * GO_MARGIN
    c = size / 2
    sh = disc_mask(size, c, c + glow_y, GO_R)
    sh = down(blur(sh, glow_blur / 2 * SS), size)
    img = layer(GOLD, scale_alpha(sh, glow_opa))
    h = size // 2
    return (img.crop((0, 0, h, size)), img.crop((h, 0, h + 1, size)), img.crop((h, 0, size, size)))


def go_label(font_dir, blur_px):
    """The "GO" label (template release 1: Space Grotesk 700 20 px, was 22,
    letter-spacing 3 px, padding-left 3 px, #FFF3C4, text-shadow 0 0 6px
    gold .45, was 14 at .75) with
    filter: blur(blur_px), centred in an 80 x 64 image whose centre is the
    button's centre."""
    w, h = 80, 64
    font = ImageFont.truetype(os.path.join(font_dir, 'SpaceGrotesk-Bold.ttf'), 20 * SS)
    tm = Image.new('L', (w * SS, h * SS), 0)
    dr = ImageDraw.Draw(tm)
    wG = dr.textlength('G', font=font)
    wO = dr.textlength('O', font=font)
    total = 3 * SS + wG + 3 * SS + wO + 3 * SS
    asc, desc = font.getmetrics()
    x0 = w * SS / 2 - total / 2 + 3 * SS
    y0 = h * SS / 2 - (asc + desc) / 2
    dr.text((x0, y0), 'G', font=font, fill=255)
    dr.text((x0 + wG + 3 * SS, y0), 'O', font=font, fill=255)
    tmask = tm.resize((w, h), Image.BOX)
    img = Image.new('RGBA', (w, h), (0, 0, 0, 0))
    img = over(img, layer(GOLD, scale_alpha(blur(tmask, 3), 0.45)))
    img = over(img, layer(GOLD_LIGHT, tmask))
    if blur_px > 0:
        # CSS filter blur: a Gaussian of sigma blur_px on the whole layer
        # (premultiplied, so the colour does not run into the clear pixels)
        r, g, b, a = img.split()
        pm = [ImageChops.multiply(ch, a) for ch in (r, g, b)]
        pm = [ch.filter(ImageFilter.GaussianBlur(blur_px)) for ch in pm]
        a2 = a.filter(ImageFilter.GaussianBlur(blur_px))
        ap = a2.load()
        out = Image.new('RGBA', (w, h))
        op = out.load()
        pr, pg, pb = (ch.load() for ch in pm)
        for y in range(h):
            for x in range(w):
                al = ap[x, y]
                if al == 0:
                    op[x, y] = (0, 0, 0, 0)
                else:
                    op[x, y] = (min(255, pr[x, y] * 255 // al), min(255, pg[x, y] * 255 // al),
                                min(255, pb[x, y] * 255 // al), al)
        img = out
    return img


# ---------------------------------------------------------------------------
# Phone 17: GO in a conversation (ConvMainTyping, ConvMainEmoji, ConvMainTray,
# and the alternative layout's GO in the field: ConvAlt, ConvTyping, ConvTray,
# ConvEmoji)
# ---------------------------------------------------------------------------

GOLD_TOP = (0xEA, 0xCB, 0x6B)
GOLD_BOTTOM = (0xB8, 0x95, 0x2A)
GO_FILL_RING = (0x6B, 0x54, 0x18)      # box-shadow 0 0 0 2.5px #6B5418 (base mixed with black, .5)
GO_ON_GOLD = (0x0A, 0x0A, 0x0B)
SMILE_INK = (0x16, 0x13, 0x0B)
GO_FILL_PAD = 3                        # the ring outside the GO_PX disc, rounded up


def radial_disc(size, cx, cy, d, top, bottom):
    """radial-gradient(120% 140% at 50% 0%, top 0%, bottom 70%) of a d x d
    box centred at (cx, cy), cut to its circle (lr_disc_rgb in two colours)."""
    im = Image.new('RGBA', (size, size), (0, 0, 0, 0))
    px = im.load()
    x0, y0 = cx - d / 2, cy - d / 2
    rx, ry = 1.2 * d, 1.4 * d
    for y in range(size):
        for x in range(size):
            u = ((x + 0.5 - (x0 + d / 2)) / rx) ** 2 + ((y + 0.5 - y0) / ry) ** 2
            t = min(1.0, math.sqrt(u) / 0.7)
            px[x, y] = tuple(int(round(top[i] + (bottom[i] - top[i]) * t)) for i in range(3)) + (255,)
    im.putalpha(down(disc_mask(size, cx, cy, d / 2), size))
    return im


def amber_ring():
    """UnknownServerFull: the 96 px warning ring, 3 px #F2A23A, disc
    radial-gradient(120% 140% at 50% 0%, #3A2610, #120E0A 72%), glow
    0 0 28px amber .55, the triangle 44 px #FFE2B0 1.9 with
    drop-shadow(0 0 6px amber .9)."""
    d, m = 96, 28
    size = d + 2 * m
    c = size / 2
    img = Image.new('RGBA', (size, size), (0, 0, 0, 0))
    sh = down(blur(disc_mask(size, c, c, d / 2), 28 / 2 * SS), size)
    img = over(img, layer(AMBER, scale_alpha(sh, 0.55)))
    img = over(img, radial_disc(size, c, c, d, (0x3A, 0x26, 0x10), (0x12, 0x0E, 0x0A)))
    ring = ImageChops.subtract(disc_mask(size, c, c, d / 2), disc_mask(size, c, c, d / 2 - 3))
    img = over(img, layer(AMBER, down(ring, size)))
    strokes, _ = parse_icon(ICONS['warning18'])
    sm = down(stroke_mask(size, strokes, 44 / 24, c - 22, c - 22, 1.9), size)
    img = over(img, layer(AMBER, scale_alpha(blur(sm, 3), 0.9)))
    return over(img, layer(AMBER_LIGHT, sm))


def amber_halo():
    """UnknownServerFull: radial-gradient(circle, amber .30 0%, .08 42%,
    0 70%) over 236 px (the ring's inset -70px), as A8 (drawn in amber)."""
    size = 236
    c = size / 2
    im = Image.new('L', (size, size), 0)
    px = im.load()
    far = c * math.sqrt(2)          # "circle" reaches the farthest corner
    for y in range(size):
        for x in range(size):
            t = math.hypot(x + 0.5 - c, y + 0.5 - c) / far
            if t < 0.42:
                a = 0.30 + (0.08 - 0.30) * t / 0.42
            elif t < 0.70:
                a = 0.08 * (1 - (t - 0.42) / 0.28)
            else:
                a = 0.0
            px[x, y] = int(round(a * 255))
    return layer(AMBER, im)


def gold_disc(size, cx, cy, d):
    """linear-gradient(180deg, #EACB6B 0%, #D4AF37 55%, #B8952A 100%) over a
    d x d box centred at (cx, cy), cut to its circle."""
    im = Image.new('RGBA', (size, size), (0, 0, 0, 0))
    px = im.load()
    y0 = cy - d / 2
    for y in range(size):
        t = min(1.0, max(0.0, (y + 0.5 - y0) / d))
        if t <= 0.55:
            c = [GOLD_TOP[k] + (GOLD[k] - GOLD_TOP[k]) * t / 0.55 for k in range(3)]
        else:
            c = [GOLD[k] + (GOLD_BOTTOM[k] - GOLD[k]) * (t - 0.55) / 0.45 for k in range(3)]
        c = tuple(int(round(v)) for v in c) + (255,)
        for x in range(size):
            px[x, y] = c
    im.putalpha(down(disc_mask(size, cx, cy, d / 2), size))
    return im


def ring_layer(size, cx, cy, r_out, width, rgb):
    ring = ImageChops.subtract(disc_mask(size, cx, cy, r_out), disc_mask(size, cx, cy, r_out - width))
    return layer(rgb, down(ring, size))


def split3(img, c):
    """left half, centre column, right half about column c"""
    h = img.size[1]
    return img.crop((0, 0, c, h)), img.crop((c, 0, c + 1, h)), img.crop((c, 0, img.size[0], h))


def go_body_lit():
    """GO while the attachment tiles are open (ConvMainTray): 2.5 px #EACB6B
    border, radial-gradient(120% 140% at 50% 0%, #3A3424 0%, #141210 70%).
    Its scale(1.06) is the button's (ui_go.c); the glow is go_glow."""
    img = radial_disc(GO_PX, GO_R, GO_R, GO_PX, (0x3A, 0x34, 0x24), (0x14, 0x12, 0x10))
    img = over(img, ring_layer(GO_PX, GO_R, GO_R, GO_R, 2.5, GOLD_TOP))
    return split3(img, GO_PX // 2)


def go_body_fill():
    """GO with text in the field and with the palette open (ConvMainTyping,
    ConvMainEmoji): the gold gradient, with box-shadow 0 0 0 2.5px #6B5418
    outside the 72 px disc: 78 x 78 (GO_FILL_PAD px around the disc)."""
    size = GO_PX + 2 * GO_FILL_PAD
    c = size / 2
    img = Image.new('RGBA', (size, size), (0, 0, 0, 0))
    img = over(img, layer(GO_FILL_RING, down(disc_mask(size, c, c, GO_R + 2.5), size)))
    img = over(img, gold_disc(size, c, c, GO_PX))
    return split3(img, size // 2)


def text_mask(font_path, px, text, spacing, pad_left, w, h, scale=1.0):
    """A line of text as an alpha mask w x h, centred as a CSS box with
    letter-spacing (after each letter) and padding-left would be."""
    font = ImageFont.truetype(font_path, int(round(px * scale * SS)))
    tm = Image.new('L', (w * SS, h * SS), 0)
    dr = ImageDraw.Draw(tm)
    widths = [dr.textlength(ch, font=font) for ch in text]
    sp = spacing * scale * SS
    total = pad_left * scale * SS + sum(widths) + sp * len(text)
    asc, desc = font.getmetrics()
    x = w * SS / 2 - total / 2 + pad_left * scale * SS
    y0 = h * SS / 2 - (asc + desc) / 2
    for ch, cw in zip(text, widths):
        dr.text((x, y0), ch, font=font, fill=255)
        x += cw + sp
    return tm.resize((w, h), Image.BOX)


def go_label_tone(font_dir, rgb, shadow_blur=0.0, shadow_opa=0.0):
    """The 72 px GO's label (go_label) in another tone: #0A0A0B on the gold
    (ConvMainTyping), or #FFF3C4 with text-shadow 0 0 16px gold .95 (ConvMainTray)."""
    w, h = 80, 64
    m = text_mask(os.path.join(font_dir, 'SpaceGrotesk-Bold.ttf'), 20, 'GO', 3, 3, w, h)
    img = Image.new('RGBA', (w, h), (0, 0, 0, 0))
    if shadow_opa:
        img = over(img, layer(GOLD, scale_alpha(blur(m, shadow_blur / 2), shadow_opa)))
    return over(img, layer(rgb, m))


def smiley_mask(box, cx, cy, smile, eyes, w_smile, w_eyes, scale=1.0):
    """The smiley glyph of the GO held while typing (ConvMainEmoji,
    ConvEmoji): a smile and two eyes, round caps, the path's (0, 0) at
    (cx, cy)."""
    W = box
    sm = stroke_mask(W, path_to_polys(smile), scale, cx, cy, w_smile * scale)
    ey = stroke_mask(W, path_to_polys(eyes), scale, cx, cy, w_eyes * scale)
    return down(ImageChops.lighter(sm, ey), W)


def go_smiley_label():
    """ConvMainEmoji: stroke #16130B, smile M-16.6 6.9Q0 24.9 16.6 6.9 at
    4.2, eyes M-11.1 -9.7v2.8 at 5.8, centred on the button; 80 x 64 as the
    labels."""
    w, h = 80, 64
    m = smiley_mask(w, w / 2, h / 2, 'M-16.6 6.9Q0 24.9 16.6 6.9', 'M-11.1 -9.7v2.8M11.1 -9.7v2.8', 4.2, 5.8,
                    GO_PX / 72)
    return layer(SMILE_INK, m.crop((0, 0, w, h)))


def go_cancel_label():
    """Phone 24b: GO while a menu is open: a fine X in the menus' danger red
    (#E8857B), 12.5 px across (no larger than "GO"), 2.5 px round-capped strokes, with a soft glow of
    its own colour as "GO" has its gold one; 80 x 64 as the labels."""
    w, h = 80, 64
    k = 8
    big = Image.new('L', (w * k, h * k), 0)
    d = ImageDraw.Draw(big)
    r = 6.25 * k
    cx, cy = w * k / 2, h * k / 2
    sw = 2.5 * k
    for a, b in (((cx - r, cy - r), (cx + r, cy + r)), ((cx - r, cy + r), (cx + r, cy - r))):
        d.line([a, b], fill=255, width=int(sw))
        for ex, ey in (a, b):
            d.ellipse([ex - sw / 2, ey - sw / 2, ex + sw / 2, ey + sw / 2], fill=255)
    m = big.resize((w, h), Image.LANCZOS)
    glow = m.filter(ImageFilter.GaussianBlur(4)).point(lambda v: int(v * 0.4))
    a = ImageChops.lighter(m, glow)
    return layer(MENU_DANGER, a)


GO52_M = 28                    # margin of the 52 px GO images: 0 6px 18px


def go52(font_dir, look):
    """The alternative layout's GO in the field's end cap, 52 px, with its
    label, in a (52 + 2 * GO52_M) px square:
      rest    2px #D4AF37 border, radial #2C2C31 -> #0F0F11, "GO" Space
              Grotesk 700 17px, letter-spacing 2px, padding-left 2px,
              #FFF3C4, text-shadow 0 0 10px gold .7 (ConvAlt)
      lit     2px #EACB6B, radial #3A3424 -> #141210, scale(1.06),
              text-shadow 0 0 12px gold .9 (ConvTray)
      gold    the gold gradient, "GO" #0A0A0B (ConvTyping)
      smiley  the same with the smiley: M-12 5Q0 18 12 5 at 3, M-8 -7v2 at
              4.2, #16130B (ConvEmoji)
    Sascha (Phone 17): GO in a conversation has no glow around it; the
    artboards' box-shadows (lit 0 0 18px gold .45, gold 0 6px 18px gold
    .35) are left out."""
    s = 1.06 if look == 'lit' else 1.0
    size = 52 + 2 * GO52_M
    c = size / 2
    d = 52 * s
    img = Image.new('RGBA', (size, size), (0, 0, 0, 0))
    if look == 'rest':
        img = over(img, radial_disc(size, c, c, d, (0x2C, 0x2C, 0x31), SHEET))
        img = over(img, ring_layer(size, c, c, d / 2, 2, GOLD))
    elif look == 'lit':
        img = over(img, radial_disc(size, c, c, d, (0x3A, 0x34, 0x24), (0x14, 0x12, 0x10)))
        img = over(img, ring_layer(size, c, c, d / 2, 2 * s, GOLD_TOP))
    else:
        img = over(img, gold_disc(size, c, c, d))
    if look == 'smiley':
        m = smiley_mask(size, c, c, 'M-12 5Q0 18 12 5', 'M-8 -7v2M8 -7v2', 3, 4.2)
        return over(img, layer(SMILE_INK, m))
    m = text_mask(os.path.join(font_dir, 'SpaceGrotesk-Bold.ttf'), 17, 'GO', 2, 2, size, size, s)
    if look == 'gold':
        return over(img, layer(GO_ON_GOLD, m))
    sb, so = (12 * s, 0.9) if look == 'lit' else (10, 0.7)
    img = over(img, layer(GOLD, scale_alpha(blur(m, sb / 2), so)))
    return over(img, layer(GOLD_LIGHT, m))


def glow_icon(icon, px, stroke, margin=6):
    """A #F7E7A6 stroke icon with drop-shadow(0 0 4px gold .8)."""
    box = px + 2 * margin
    sc = px / 24
    strokes, fills = parse_icon(ICONS.get(icon, icon))
    m = stroke_mask(box, strokes, sc, margin, margin, stroke)
    if fills:
        m = ImageChops.lighter(m, fill_mask(box, fills, sc, margin, margin))
    m = down(m, box)
    img = Image.new('RGBA', (box, box), (0, 0, 0, 0))
    img = over(img, layer(GOLD, scale_alpha(blur(m, 2), 0.8)))
    return over(img, layer(GO_TEXT, m))


# Phone 19: the Dock (P19-Dock-prototype.html). Every glyph is drawn in a 24
# box and moved so that its drawn shape sits exactly on the centre (the
# prototype's centerAll), stroke 2, drop-shadow(0 0 5px gold .85).
DOCK_ICONS = {
    'moon': '<path d="M19.5 14.5A8 8 0 019.5 4.5a8 8 0 1010 10z"/>',
    'power': '<path d="M12 3.5v8"/><path d="M7 6.5a7.5 7.5 0 1010 0"/>',
    'bell': '<path d="M6 16.5V11a6 6 0 0112 0v5.5l1.5 2h-15z"/><path d="M10 20.5a2 2 0 004 0"/>',
    'bellx': '<path d="M6 16.5V11a6 6 0 0112 0v5.5l1.5 2h-15z"/><path d="M10 20.5a2 2 0 004 0"/>'
             '<path d="M3.5 3.5l17 17"/>',
    'x': '<path d="M6.5 6.5l11 11M17.5 6.5l-11 11"/>',
}
DOCK_MARGIN = 8
DOCK_DARK = (0x1A, 0x16, 0x0C)
DOCK_AMBER_LIGHT = (0xF2, 0xC8, 0x8A)
DOCK_RED = (0xE8, 0x85, 0x7B)


def _centre_mask(m):
    """The mask (at SS) moved so its drawn box is centred."""
    bb = m.getbbox()
    if not bb:
        return m
    W, H = m.size
    dx = round(W / 2 - (bb[0] + bb[2]) / 2)
    dy = round(H / 2 - (bb[1] + bb[3]) / 2)
    out = Image.new('L', m.size, 0)
    out.paste(m, (dx, dy))
    return out


def dock_icon(font_dir, what, rgb, glow=True, stroke=2.0):
    """A Dock icon in a 24 box plus DOCK_MARGIN on each side (for the glow):
    what is a DOCK_ICONS name or ('text', string, px) in Space Grotesk 700."""
    box = 24 + 2 * DOCK_MARGIN
    if isinstance(what, tuple):
        font = ImageFont.truetype(os.path.join(font_dir, 'SpaceGrotesk-Bold.ttf'), int(round(what[2] * SS)))
        m = Image.new('L', (box * SS, box * SS), 0)
        ImageDraw.Draw(m).text((box * SS / 2, box * SS / 2), what[1], font=font, fill=255, anchor='mm')
    else:
        strokes, fills = parse_icon(DOCK_ICONS[what])
        m = stroke_mask(box, strokes, 1, DOCK_MARGIN, DOCK_MARGIN, stroke)
        if fills:
            m = ImageChops.lighter(m, fill_mask(box, fills, 1, DOCK_MARGIN, DOCK_MARGIN))
    m = down(_centre_mask(m), box)
    img = Image.new('RGBA', (box, box), (0, 0, 0, 0))
    if glow:
        img = over(img, layer(GOLD_SOFT, scale_alpha(blur(m, 2.5), 0.85)))
    return over(img, layer(rgb, m))


def dock_ring(d, selected):
    """A tile's 50 px ring: 2 px gold border on #14120C, glow 0 0 12px gold
    .28; chosen: the gold gradient (#EACB6B, gold at 55 %, #B8952A) with the
    glow 0 0 18px .55."""
    m = 20 if selected else 14
    size = d + 2 * m
    disc = disc_mask(size, size / 2, size / 2, d / 2)
    img = Image.new('RGBA', (size, size), (0, 0, 0, 0))
    g = down(blur(disc, (9 if selected else 6) * SS), size)
    img = over(img, layer(GOLD, scale_alpha(g, 0.55 if selected else 0.28)))
    if selected:
        fill = Image.new('RGBA', (size, size), (0, 0, 0, 0))
        px = fill.load()
        top, bot = size / 2 - d / 2, size / 2 + d / 2
        for y in range(size):
            t = min(1, max(0, (y + 0.5 - top) / (bot - top)))
            if t < 0.55:
                k = t / 0.55
                c = tuple(round(GOLD_SOFT[i] + (GOLD[i] - GOLD_SOFT[i]) * k) for i in range(3))
            else:
                k = (t - 0.55) / 0.45
                c = tuple(round(GOLD[i] + ((0xB8, 0x95, 0x2A)[i] - GOLD[i]) * k) for i in range(3))
            for x in range(size):
                px[x, y] = c + (255,)
        fill.putalpha(down(disc, size))
        img = over(img, fill)
    else:
        img = over(img, layer((0x14, 0x12, 0x0C), down(disc, size)))
        inner = disc_mask(size, size / 2, size / 2, d / 2 - 2)
        ring = ImageChops.subtract(disc, inner)
        img = over(img, layer(GOLD, down(ring, size)))
    return img


def dock_images(font_dir):
    L = GOLD_LIGHT
    T = lambda t, px: ('text', t, px)
    return [
        ('ui_img_dk_moon', dock_icon(font_dir, 'moon', L), 'Dock: Standby'),
        ('ui_img_dk_power', dock_icon(font_dir, 'power', L), 'Dock: Deactivated'),
        ('ui_img_dk_bell', dock_icon(font_dir, 'bell', L), 'Dock: Mute, off'),
        ('ui_img_dk_bellx', dock_icon(font_dir, 'bellx', DOCK_AMBER_LIGHT), 'Dock: Mute, on (and its tile)'),
        ('ui_img_dk_m', dock_icon(font_dir, T('M', 20), L), 'Dock: the Memory hint'),
        ('ui_img_dk_count', dock_icon(font_dir, T('( 3', 16), L), 'Dock: the Count hint'),
        ('ui_img_dk_x', dock_icon(font_dir, 'x', DOCK_RED, glow=False, stroke=2.4), 'Dock: the closing surface'),
        ('ui_img_dk_close', dock_icon(font_dir, 'x', L), 'Dock help: close'),
        ('ui_img_dk_moon_dark', dock_icon(font_dir, 'moon', DOCK_DARK, glow=False), 'Dock: Standby, chosen'),
        ('ui_img_dk_power_dark', dock_icon(font_dir, 'power', DOCK_DARK, glow=False), 'Dock: Deactivated, chosen'),
        ('ui_img_dk_bellx_dark', dock_icon(font_dir, 'bellx', DOCK_DARK, glow=False), 'Dock: Mute, chosen'),
        ('ui_img_dk_m_dark', dock_icon(font_dir, T('M', 20), DOCK_DARK, glow=False), 'Dock: Memory, chosen'),
        ('ui_img_dk_count_dark', dock_icon(font_dir, T('( 3', 16), DOCK_DARK, glow=False), 'Dock: Count, chosen'),
        ('ui_img_dk_ring', dock_ring(50, False), 'Dock: a tile'),
        ('ui_img_dk_ring_sel', dock_ring(50, True), 'Dock: the chosen tile'),
        ('ui_img_dk_free_50', dashed_ring(50, 2, (0x34, 0x34, 0x3A)), 'Dock: a free slot'),
    ]


# ---------------------------------------------------------------------------
# Template release 1 (Phone 22): header bar, section row, level-2 pages
# ---------------------------------------------------------------------------

TPL_ICONS = {
    # Phone 37: an App's page, what it may use
    'sd_card': '<path d="M6 3h8l4 4v14H6zM9.5 7v3.5M12.8 7.5v3"/>',
    'dock_go': '<rect x="3" y="7" width="18" height="10" rx="5"/><path d="M9.5 12h5"/>',
    # Phone 24: the quick row's reaction, the shield's arrow, the delivery ticks (14 u)
    'smile': '<circle cx="12" cy="12" r="9"/><path d="M8.4 14.2s1.3 2.1 3.6 2.1 3.6-2.1 3.6-2.1"/><path d="M9 9.6h.01M15 9.6h.01"/>',
    'north_east': '<path d="M7 17L17 7"/><path d="M8.5 7H17v8.5"/>',
    'tick1': '<path d="M3 12.5l5.5 5.5L21 6.5"/>',
    'tick2': '<path d="M1.5 12.5l5.5 5.5L18 7M10 15.5l2.5 2.5L22.5 6.5"/>',
    'fold': '<path d="M6 9l6 6 6-6"/>',
    'spaces': '<path d="M12 3.5l8.5 4.5-8.5 4.5-8.5-4.5z"/><path d="M3.5 12l8.5 4.5 8.5-4.5"/><path d="M3.5 16l8.5 4.5 8.5-4.5"/>',
    'bag': '<path d="M5.5 8h13l-1.2 12H6.7z"/><path d="M9 8V7a3 3 0 016 0v1"/>',
    'order': '<path d="M8 20V4M4.5 7.5L8 4l3.5 3.5M16 4v16M12.5 16.5L16 20l3.5-3.5"/>',
    'heart': '<path d="M12 20s-7.5-4.6-7.5-10A4.3 4.3 0 0112 7.3 4.3 4.3 0 0119.5 10c0 5.4-7.5 10-7.5 10z"/>',
    'briefcase': '<rect x="3.5" y="7.5" width="17" height="12" rx="2"/><path d="M9 7.5V6a1.5 1.5 0 011.5-1.5h3A1.5 1.5 0 0115 6v1.5M3.5 13h17"/>',
    'home': '<path d="M4 11l8-6.5 8 6.5M6 9.5V20h12V9.5"/>',
    'm_read': '<path d="M2.5 12.5l4.5 4.5L17 7M12.5 16.5l.5.5L22 8"/>',
    'm_person': '<circle cx="12" cy="8" r="3.8"/><path d="M5 20c.9-3.8 3.6-5.6 7-5.6s6.1 1.8 7 5.6"/>',
    # Phone 23c: Mark as unread (a letter), Clear history (an eraser)
    'm_unread': '<rect x="3.5" y="5.5" width="17" height="13" rx="2.5"/><path d="M4.5 8l7.5 5.5L19.5 8"/>',
    'm_clear': '<path d="M4.6 14.2l8.1-8.1a2.2 2.2 0 013.1 0l3 3a2.2 2.2 0 010 3.1L11.6 19H8.4L4.6 15.2a1.1 1.1 0 010-1z"/>'
               '<path d="M8.6 10.2l6.2 6.2M12.5 19H20"/>',
}
MENU_RED = (0xF2, 0x64, 0x5A)      # Phone 23: the long-press menus' Delete
MENU_DANGER = (0xE8, 0x85, 0x7B)   # Phone 24b: the danger row of every context menu
MENU_DANGER_LIGHT = (0xFF, 0xD9, 0xD3)
TPL_RING_BACK = (0x6B, 0x54, 0x18)
TPL_RING_OFF = (0x4A, 0x3D, 0x16)


def tpl_icon(icon, px, rgb, glow=True, stroke=None, alpha=1.0):
    """A stroke icon px x px with 6 px around it for the glow: the
    Leuchtring's icon (#FFF3C4, drop-shadow 0 0 4px gold .8) or, without
    glow, a plain one in rgb."""
    m6 = 6
    box = px + 2 * m6
    sc = px / 24
    strokes, fills = parse_icon(TPL_ICONS.get(icon) or ICONS[icon])
    m = stroke_mask(box, strokes, sc, m6, m6, stroke if stroke else 1.9 * sc * 24 / 24)
    if fills:
        m = ImageChops.lighter(m, fill_mask(box, fills, sc, m6, m6))
    m = down(m, box)
    img = Image.new('RGBA', (box, box), (0, 0, 0, 0))
    if glow:
        img = over(img, layer(GOLD, scale_alpha(blur(m, 2), 0.8 * alpha)))
    return over(img, layer(rgb, scale_alpha(m, alpha)))


def tpl_ring(d, look):
    """A Leuchtring of d without icon: 'on' 2 px gold on #14120C with 0 0
    12px .28; 'gold' the gold gradient with 0 0 18px .55; 'back' #6B5418 on
    #0F0F11 without glow (a section tile while another one is open); 'off'
    #4A3D16 on #14120C without glow (an App switched off)."""
    if look in ('on', 'gold'):
        return dock_ring(d, look == 'gold')
    m = 14
    size = d + 2 * m
    disc = disc_mask(size, size / 2, size / 2, d / 2)
    img = Image.new('RGBA', (size, size), (0, 0, 0, 0))
    ground = SHEET if look == 'back' else (0x14, 0x12, 0x0C)
    img = over(img, layer(ground, down(disc, size)))
    ring = ImageChops.subtract(disc, disc_mask(size, size / 2, size / 2, d / 2 - 2))
    return over(img, layer(TPL_RING_BACK if look == 'back' else TPL_RING_OFF, down(ring, size)))


def app_off_ring(d, icon, px):
    """An App's ring on its own page while it is off or not installed."""
    img = tpl_ring(d, 'off')
    ic = tpl_icon(icon, px, GOLD_LIGHT, glow=False, stroke=2.4, alpha=0.55)
    img.alpha_composite(ic, ((img.width - ic.width) // 2, (img.height - ic.height) // 2))
    return img


def tpl_images():
    L, D = GOLD_LIGHT, DOCK_DARK
    out = [
        ('ui_img_fold_22', tpl_icon('fold', 22, GOLD, glow=False, stroke=2.2 * 22 / 24), 'Header bar: the fold chevron'),
        ('ui_img_ring50_back', tpl_ring(50, 'back'), 'Section row: a tile that steps back'),
        ('ui_img_ring40_on', tpl_ring(40, 'on'), 'Level-2 cell: Leuchtring 40'),
        ('ui_img_ring40_gold', tpl_ring(40, 'gold'), 'Level-2 cell: the current Space'),
        ('ui_img_ring40_off', tpl_ring(40, 'off'), 'Level-2 cell: an App switched off'),
    ]
    # the section row's icons, 24 u, light and dark (on the gold tile)
    for name, icon in (('vault', 'vault'), ('apps', 'view_grid'), ('spaces', 'spaces')):
        out.append((f'ui_img_sr_{name}', tpl_icon(icon, 24, L), f'Section row: {name}'))
        out.append((f'ui_img_sr_{name}_dark', tpl_icon(icon, 24, D, glow=False), f'Section row: {name}, open'))
    # the cells' icons, 18 u: light, dark (current), and dim (an App off, 45 %)
    cells = ['vault', 'sec_tor', 'calculator', 'spaces', 'star', 'people', 'folder', 'heart', 'briefcase',
             'home', 'photo', 'video', 'music', 'mic', 'document', 'file', 'note', 'chats']
    for icon in cells:
        out.append((f'ui_img_c18_{icon}', tpl_icon(icon, 18, L), f'Level-2 cell icon: {icon}'))
    for icon in ('spaces', 'star', 'people', 'folder', 'heart', 'briefcase', 'home', 'chats'):
        out.append((f'ui_img_c18_{icon}_dark', tpl_icon(icon, 18, D, glow=False), f'Level-2 cell icon: {icon}, current'))
    for icon in ('vault', 'sec_tor', 'calculator'):
        out.append((f'ui_img_c18_{icon}_off', tpl_icon(icon, 18, L, glow=False, alpha=0.45), f'Level-2 cell icon: {icon}, off'))
    # the actions row: 18 u #EACB6B, no glow
    for icon in ('sec_refresh', 'bag', 'settings', 'edit', 'plus', 'order', 'check', 'folder', 'sparkle'):
        out.append((f'ui_img_a18_{icon}', tpl_icon(icon, 18, GOLD_TOP, glow=False), f'Level-2 action: {icon}'))
    # Phone 37: an App's own page (84 u, icon 38 u; off: the dim ring, the icon at 55 %)
    for icon in ('vault', 'sec_tor', 'calculator'):
        out.append((f'ui_img_app84_{icon}', leuchtring(84, 2, icon, 38, stroke=2.4, glow_blur=12, glow_opa=0.28),
                    f'App page: {icon}'))
        out.append((f'ui_img_app84_{icon}_off', app_off_ring(84, icon, 38), f'App page: {icon}, off'))
    # what an App may use: 20 u #EACB6B, no glow
    for name, icon in (('card', 'sd_card'), ('net', 'sec_tor'), ('lock', 'lock'), ('chats', 'chats'), ('dock', 'dock_go')):
        out.append((f'ui_img_a20_{name}', tpl_icon(icon, 20, GOLD_TOP, glow=False), f'App page, what it may use: {name}'))
    ICONS.setdefault('bag', TPL_ICONS['bag'])
    out.append(('ui_img_lr_bag_84', leuchtring(84, 2, 'bag', 36, stroke=2.4, glow_blur=12, glow_opa=0.28),
                'Apps page: no App yet'))
    out.append(('ui_img_link_14', tpl_icon('link', 14, GOLD, glow=False), 'Vault: a file linked into a Space'))
    # Phone 23: the long-press menus' entries, 20 u #EACB6B, Delete in #F2645A
    for name, icon in (('space', 'spaces'), ('read', 'm_read'), ('person', 'm_person'), ('copy', 'copy'),
                       ('info', 'info'), ('select', 'r_check'), ('reply', 'reply'), ('edit', 'pencil'),
                       ('forward', 'forward'), ('unread', 'm_unread'), ('clear', 'm_clear'),
                       ('verify', 'shield_check')):
        out.append((f'ui_img_m20_{name}', tpl_icon(icon, 20, GOLD_SOFT, glow=False, stroke=1.8 * 20 / 24),
                    f'Long-press menu: {name}'))
    out.append(('ui_img_m20_trash', tpl_icon('trash18', 20, MENU_RED, glow=False, stroke=1.8 * 20 / 24),
                'Long-press menu: delete'))
    # Phone 24: the bubbles. White glyphs, recoloured where they are placed.
    W = (0xFF, 0xFF, 0xFF)
    for name, icon in (('reply', 'reply'), ('react', 'smile'), ('edit', 'pencil'), ('trash', 'trash18')):
        out.append((f'ui_img_q16_{name}', tpl_icon(icon, 16, W, glow=False, stroke=1.7 * 16 / 24),
                    f'Quick row in the bubble: {name}'))
    out.append(('ui_img_sw_reply_24', tpl_icon('reply', 24, W, glow=False, stroke=2.0), 'Swipe to reply: the arrow'))
    out.append(('ui_img_q_open_12', tpl_icon('north_east', 12, W, glow=False, stroke=2.2 * 12 / 24),
                'Reply shield: open the quoted message'))
    out.append(('ui_img_tick1_14', tpl_icon('tick1', 14, W, glow=False, stroke=2.4 * 14 / 24), 'Info bar: one tick'))
    out.append(('ui_img_tick2_14', tpl_icon('tick2', 14, W, glow=False, stroke=2.4 * 14 / 24), 'Info bar: the double tick'))
    out.append(('ui_img_lr_file_36', leuchtring(36, 2, 'file', 17, 1.8), 'Bubble: the file chip'))
    return out


def action_label(font_dir, text, icon, icon_first):
    """The label that wipes into the stretched GO pill (GoReference: Inter
    600 16 px, letter-spacing .2px, #F7E7A6, text-shadow 0 0 10px gold .6;
    icon 20 px, stroke 2, drop-shadow 0 0 4px gold .8; gap 8 px). The
    image is 40 px high, the label centred in it; 10 px of glow on each
    side."""
    font = ImageFont.truetype(os.path.join(font_dir, 'Inter-SemiBold.ttf'), 16 * SS)
    probe = ImageDraw.Draw(Image.new('L', (1, 1)))
    ls = 0.2 * SS
    tw = sum(probe.textlength(ch, font=font) for ch in text) + ls * len(text)
    tw_px = int(math.ceil(tw / SS))
    mg = 10
    w = mg + tw_px + 8 + 20 + mg
    h = 40
    tm = Image.new('L', (w * SS, h * SS), 0)
    dr = ImageDraw.Draw(tm)
    asc, desc = font.getmetrics()
    tx = (mg + (28 if icon_first else 0)) * SS
    ty = h * SS / 2 - (asc + desc) / 2
    x = tx
    for ch in text:
        dr.text((x, ty), ch, font=font, fill=255)
        x += dr.textlength(ch, font=font) + ls
    tmask = tm.resize((w, h), Image.BOX)
    img = Image.new('RGBA', (w, h), (0, 0, 0, 0))
    img = over(img, layer(GOLD, scale_alpha(blur(tmask, 5), 0.6)))
    img = over(img, layer(GO_TEXT, tmask))
    ic = glow_icon(icon, 20, 2.0, margin=6)
    ix = mg - 6 if icon_first else mg + tw_px + 8 - 6
    img.alpha_composite(ic, (ix, h // 2 - ic.size[1] // 2))
    return img


def chevron_glow(right):
    """The GO dock's chevrons (10 x 18, stroke 2.2, #F7E7A6) with
    .go-chase's drop-shadow(0 0 4px gold .7), 6 px margin."""
    mg = 6
    w, h = 10 + 2 * mg, 18 + 2 * mg
    pts = [(2, 2), (8, 9), (2, 16)] if right else [(8, 2), (2, 9), (8, 16)]
    W = max(w, h)
    m = stroke_mask(W, [(pts, False)], 1, mg, mg, 2.2)
    m = down(m, W).crop((0, 0, w, h))
    img = Image.new('RGBA', (w, h), (0, 0, 0, 0))
    img = over(img, layer(GOLD, scale_alpha(blur(m, 2), 0.7)))
    return over(img, layer(GO_TEXT, m))


# Phone 17b: GO's connection status (MainConnecting, MainOffline)
GO_OFF_RING = (0x4A, 0x4A, 0x50)
GO_OFF_TEXT = (0x8A, 0x8A, 0x92)
GO_PULSE_STEPS = 9


def go_disc():
    """GO's disc without its rim (the rim pulses on its own while GO
    connects): the body's radial disc, in the body's three parts."""
    img = radial_disc(GO_PX, GO_R, GO_R, GO_PX, DISC_TOP, SHEET)
    return split3(img, GO_PX // 2)


def go_ring():
    """GO's 2.5 px rim alone, A8 (drawn in the accent, its opacity pulsing
    from .45 to 1), in the body's three parts."""
    ring = ImageChops.subtract(disc_mask(GO_PX, GO_R, GO_R, GO_R), disc_mask(GO_PX, GO_R, GO_R, GO_R - 2.5))
    img = layer(GOLD, down(ring, GO_PX))
    return split3(img, GO_PX // 2)


def go_pulse_glow(t):
    """MainConnecting's sgpulse at t (0: the keyframe 0 %, 1: 50 %): box-shadow
    0 0 0 (6t)px gold (.10t), 0 0 (10 + 16t)px gold (.15 + .30t), A8, in the
    glow images' 160 px box, in three parts."""
    size = GO_PX + 2 * GO_MARGIN
    c = size / 2
    spread = down(disc_mask(size, c, c, GO_R + 6 * t), size)
    spread = scale_alpha(spread, 0.10 * t)
    sh = disc_mask(size, c, c, GO_R)
    sh = down(blur(sh, (10 + 16 * t) / 2 * SS), size)
    sh = scale_alpha(sh, 0.15 + 0.30 * t)
    # the two shadows over each other: 1 - (1 - a)(1 - b)
    inv = ImageChops.multiply(ImageChops.invert(spread), ImageChops.invert(sh))
    img = layer(GOLD, ImageChops.invert(inv))
    h = size // 2
    return (img.crop((0, 0, h, size)), img.crop((h, 0, h + 1, size)), img.crop((h, 0, size, size)))


def go_spinner():
    """MainConnecting: the turning arc that stands for "GO" while GO
    connects, 34 x 34: track circle r 13, stroke 3.2, #FFF3C4 at .18; the
    arc M17 4a13 13 0 0 1 13 13, #FFF3C4, round caps (turned by the device)."""
    size = 34
    track = ImageChops.subtract(disc_mask(size, 17, 17, 13 + 1.6), disc_mask(size, 17, 17, 13 - 1.6))
    img = layer(GOLD_LIGHT, scale_alpha(down(track, size), 0.18))
    arc = stroke_mask(size, path_to_polys('M17 4a13 13 0 0 1 13 13'), 1, 0, 0, 3.2)
    # the arc over the track (the track shows through nowhere under it)
    return over(img, layer(GOLD_LIGHT, down(arc, size)))


def go_body_off():
    """MainOffline: 2.5 px #4A4A50 rim, radial #1E1E22 -> #0F0F11, no glow."""
    img = radial_disc(GO_PX, GO_R, GO_R, GO_PX, (0x1E, 0x1E, 0x22), SHEET)
    img = over(img, ring_layer(GO_PX, GO_R, GO_R, GO_R, 2.5, GO_OFF_RING))
    return split3(img, GO_PX // 2)


def back_glow():
    """Phone 17b, the Back of the dock (variant D): the back chevron 36 px
    (viewBox 24), stroke 3.2 in the viewBox (4.8 px), gold, round caps,
    drop-shadow(0 0 6px gold .6), centred in its 60 x 60 tap area."""
    box, px = 60, 36
    sc = px / 24
    o = (box - px) / 2
    strokes, _ = parse_icon(ICONS['back'])
    m = down(stroke_mask(box, strokes, sc, o, o, 3.2 * sc), box)
    img = Image.new('RGBA', (box, box), (0, 0, 0, 0))
    img = over(img, layer(GOLD, scale_alpha(blur(m, 3), 0.6)))
    return over(img, layer(GOLD, m))


def profile_disc(d, border, glow_blur, glow_opa):
    """Profile circles (setup name, GO menu): Leuchtring disc without icon."""
    return leuchtring(d, border, glow_blur=glow_blur, glow_opa=glow_opa)


# ---------------------------------------------------------------------------
# C output
# ---------------------------------------------------------------------------

def setup_glow(box_h):
    """The two gold glows behind the setup screens:
    radial-gradient(70% 36% at 22% 14%, gold .09, transparent 70%) and the
    same at 78%, over a 480 x box_h box. Alpha only (A8, drawn in gold);
    cut below the last row the glows reach."""
    w = 480
    rx, ry = 0.70 * w, 0.36 * box_h
    cy = 0.14 * box_h
    h = int(cy + 0.70 * ry) + 2
    im = Image.new('RGBA', (w, h), GOLD + (0,))
    px = im.load()
    for y in range(h):
        for x in range(w):
            a_tot = 0.0
            for cx in (0.22 * w, 0.78 * w):
                t = math.hypot((x + 0.5 - cx) / rx, (y + 0.5 - cy) / ry) / 0.70
                a = 0.09 * (1 - t) if t < 1 else 0.0
                a_tot = a_tot + a * (1 - a_tot)
            px[x, y] = GOLD + (alpha8(a_tot),)
    return im


PLATE_W, PLATE_H = 432, 58   # UI_W - 2 * UI_SPACE_6, the plate's height
PLATE_ARROW = '<path d="M5 12h13M13 6l6 6-6 6"/>'


def gold_plate(h=PLATE_H):
    """The setup plate (PushReference: linear-gradient(180deg, #EACB6B 0%,
    #D4AF37 55%, #B8952A 100%), inset 0 1px 0 rgba(255,243,196,.6), pill
    radius). Its outer shadow is LVGL's. The pill is cut into the left cap,
    a 4 px centre tile (repeated) and the right cap.
    Pressed, the plate is scale(.97): 56 px high, drawn from its own set
    (the width only changes where the centre tile repeats)."""
    w, r = PLATE_W, h / 2
    W, H = w * SS, h * SS
    pill = Image.new('L', (W, H), 0)
    ImageDraw.Draw(pill).rounded_rectangle([0, 0, W - 1, H - 1], radius=r * SS, fill=255)
    lower = Image.new('L', (W, H), 0)
    ImageDraw.Draw(lower).rounded_rectangle([0, SS, W - 1, H - 1 + SS], radius=r * SS, fill=255)
    hl = ImageChops.subtract(pill, lower)
    pill = pill.resize((w, h), Image.BOX)
    hl = hl.resize((w, h), Image.BOX)
    stops = ((0.0, (0xEA, 0xCB, 0x6B)), (0.55, (0xD4, 0xAF, 0x37)), (1.0, (0xB8, 0x95, 0x2A)))
    im = Image.new('RGBA', (w, h))
    px, pp, hp = im.load(), pill.load(), hl.load()
    for y in range(h):
        t = (y + 0.5) / h
        i = 0 if t <= stops[1][0] else 1
        (t0, c0), (t1, c1) = stops[i], stops[i + 1]
        f = (t - t0) / (t1 - t0)
        base = [c0[k] + (c1[k] - c0[k]) * f for k in range(3)]
        for x in range(w):
            a = hp[x, y] / 255 * 0.6
            col = [base[k] + ((0xFF, 0xF3, 0xC4)[k] - base[k]) * a for k in range(3)]
            px[x, y] = tuple(int(round(v)) for v in col) + (pp[x, y],)
    c = int(r)
    m = w // 2 - (w // 2) % 4
    return im.crop((0, 0, c, h)), im.crop((m, 0, m + 4, h)), im.crop((w - c, 0, w, h))


# ConversationReference: the particles of the reaction effects (playEffect),
# alpha only (A8, drawn in each particle's colour). The heart and the
# falling drop keep their size while they move: one image per size, drawn
# without a transform. Stars, chips and the bursting drop turn and scale:
# one image each, transformed. The rocket flies turned by 35 degrees: drawn
# turned. The rings (a 3 px border scaled up to 6 times) are drawn on the
# device, per frame, along their border only.
FX_HEART = '<path d="M12 20s-7-4.4-7-10a4 4 0 017-2.6A4 4 0 0119 10c0 5.6-7 10-7 10z"/>'
FX_STAR = '<path d="M12 1l2.2 8.8L23 12l-8.8 2.2L12 23l-2.2-8.8L1 12l8.8-2.2z"/>'
FX_DROP = '<path d="M12 2c4 5.5 6 9 6 12a6 6 0 01-12 0c0-3 2-6.5 6-12z"/>'
FX_HEART_SIZES = range(14, 35, 2)      # w 14..34
FX_DROP_SIZES = range(5, 18)           # w 8..14 times s .7..1.2, and 10 for the burst
FX_STAR_SIZES = (14, 26)               # w 8..14 (smile, launch), 10..18 times 1.4 (up)


def fx_shape(svg, px):
    """A filled 24 x 24 shape at px x px (the svg at 100 % of the box)."""
    _, polys = parse_icon(svg.replace('/>', ' fill="#FFF"/>'))
    return layer(GOLD, down(fill_mask(px, polys, px / 24, 0, 0), px))


def fx_chip():
    """The confetti chip at its largest, 10 x 14 with radius 2."""
    W, H = 10, 14
    m = Image.new('L', (W * SS, H * SS), 0)
    ImageDraw.Draw(m).rounded_rectangle([0, 0, W * SS - 1, H * SS - 1], radius=2 * SS, fill=255)
    return layer(GOLD, m.resize((W, H), Image.BOX))


def fx_rocket():
    """The rocket of "launch": 56 px, stroke 1.8 of 24, gold, turned by
    35 degrees about its centre (sg-fly), in an 80 px box."""
    box, px, a = 80, 56, math.radians(35)
    strokes, _ = parse_icon(ICONS['r_launch'])
    ca, sa = math.cos(a), math.sin(a)
    turn = [([(12 + (x - 12) * ca - (y - 12) * sa, 12 + (x - 12) * sa + (y - 12) * ca) for x, y in pts], c)
            for pts, c in strokes]
    o = (box - px) / 2
    return layer(GOLD, down(stroke_mask(box, turn, px / 24, o, o, 1.8 * px / 24), box))


# Phone 17: the nine accent colours (ui_accent.c) and their swatches
ACCENTS = (0xD4AF37, 0xF0953A, 0xF2645A, 0xEE6A95, 0xA97CF0, 0x4D9BFF, 0x35C2CF, 0x4CC377, 0xB9BEC8)


def _rgb(v):
    return ((v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF)


def _mix(a, b, t):
    return tuple(int((x * (1000 - t) + y * t + 500) // 1000) for x, y in zip(a, b))


def swatch(px, base):
    """An accent swatch (Setup2bColour, SettingsAppearance): a px circle,
    linear-gradient(180deg, top 0%, base 55%, bottom 100%); gold keeps its
    approved top and bottom, the others are mixed as ui_accent.c does."""
    b = _rgb(base)
    if base == 0xD4AF37:
        top, bot = (0xEA, 0xCB, 0x6B), (0xB8, 0x95, 0x2A)
    else:
        top, bot = _mix(b, (255, 255, 255), 300), _mix(b, (0, 0, 0), 140)
    img = Image.new('RGBA', (px, px))
    pxs = img.load()
    for y in range(px):
        t = (y + 0.5) / px
        if t <= 0.55:
            c = tuple(round(u + (v - u) * t / 0.55) for u, v in zip(top, b))
        else:
            c = tuple(round(u + (v - u) * (t - 0.55) / 0.45) for u, v in zip(b, bot))
        for x in range(px):
            pxs[x, y] = c + (255,)
    mask = down(disc_mask(px, px / 2, px / 2, px / 2), px)
    img.putalpha(mask)
    return img


def fx_images():
    out = [(f'ui_img_fx_heart_{w}', fx_shape(FX_HEART, w), f'reaction effect: heart, {w} px', 'A8')
           for w in FX_HEART_SIZES]
    out += [(f'ui_img_fx_drop_{w}', fx_shape(FX_DROP, w), f'reaction effect: drop, {w} px', 'A8')
            for w in FX_DROP_SIZES]
    out += [(f'ui_img_fx_star_{w}', fx_shape(FX_STAR, w), f'reaction effect: star, {w} px (scaled)', 'A8')
            for w in FX_STAR_SIZES]
    out += [('ui_img_fx_chip', fx_chip(), 'reaction effect: confetti chip (scaled)', 'A8'),
            ('ui_img_fx_rocket', fx_rocket(), 'reaction effect: the rocket, turned by 35 degrees', 'A8')]
    return out


PACK_MIN = 1024
PACKED = []                 # (name, raw size, packed size)


def write_c(name, img, fmt, accent=False):
    w, h = img.size
    px = img.load()
    data = bytearray()
    if fmt == 'RGB888':
        for y in range(h):
            for x in range(w):
                r, g, b = px[x, y][:3]
                data += bytes((b, g, r))
        stride = w * 3
        cf = 'LV_COLOR_FORMAT_RGB888'
    elif fmt == 'A8':
        for y in range(h):
            for x in range(w):
                data.append(px[x, y][3])
        stride = w
        cf = 'LV_COLOR_FORMAT_A8'
    else:
        for y in range(h):
            for x in range(w):
                r, g, b, a = px[x, y]
                data += bytes((b, g, r, a))
        stride = w * 4
        cf = 'LV_COLOR_FORMAT_ARGB8888'
    pack = len(data) >= PACK_MIN
    if pack:
        z = zlib.compressobj(9, zlib.DEFLATED, -15, 9)
        stored = z.compress(bytes(data)) + z.flush()
        PACKED.append((name, len(data), len(stored)))
    else:
        stored = data
    lines = []
    for i in range(0, len(stored), 24):
        lines.append('    ' + ', '.join(f'0x{v:02x}' for v in stored[i:i + 24]) + ',')
    if pack:
        arr = (f'/* raw deflate of {len(data)} bytes, inflated on demand (ui_img_unpack.c) */\n'
               f'const uint8_t {name}_z[{len(stored)}] = {{\n')
        dsc = f'    .data_size = {len(data)},\n    .data = NULL,\n'
    else:
        arr = f'static const uint8_t {name}_map[] = {{\n'
        dsc = f'    .data_size = sizeof({name}_map),\n    .data = {name}_map,\n'
    src = (f'/* GENERATED by tools/gen_ui_images.py: do not edit. */\n'
           f'#include "lvgl.h"\n\n'
           + arr + '\n'.join(lines) + '\n};\n\n'
           f'{"" if accent or pack else "const "}lv_image_dsc_t {name} = {{\n'
           f'    .header = {{\n'
           f'        .magic = LV_IMAGE_HEADER_MAGIC,\n'
           f'        .cf = {cf},\n'
           f'        .w = {w},\n'
           f'        .h = {h},\n'
           f'        .stride = {stride},\n'
           f'    }},\n'
           + dsc +
           f'}};\n')
    with open(os.path.join(OUT, name + '.c'), 'w', encoding='utf-8', newline='\n') as f:
        f.write(src)
    return len(data)


def main() -> int:
    # Phone 24b: the menu rings use icons the template release defined
    for k in ('spaces', 'm_read', 'm_person', 'm_unread', 'm_clear', 'north_east', 'order'):
        ICONS.setdefault(k, TPL_ICONS[k])
    if len(sys.argv) != 2:
        print('usage: gen_ui_images.py FONT_DIR', file=sys.stderr)
        return 2
    font_dir = sys.argv[1]
    os.makedirs(OUT, exist_ok=True)
    for f in os.listdir(OUT):
        if f.startswith('ui_img_') and f.endswith('.c'):
            os.remove(os.path.join(OUT, f))
    body = go_body()
    # the glow at rest (template release 1, section 3: 0 0 8px .22) to the
    # menu open (Menu.dc.html 0 10px 32px .35), its values interpolated as
    # a CSS transition of box-shadow does
    glows = [go_glow(8 + 24 * k / (GO_GLOW_STEPS - 1), 0.22 + 0.13 * k / (GO_GLOW_STEPS - 1),
                     10 * k / (GO_GLOW_STEPS - 1)) for k in range(GO_GLOW_STEPS)]
    # Phone 19: the rim's flash when GO connects (0 0 46px .85)
    flash = go_glow(46, 0.85, 0)
    plate = gold_plate()
    plate_p = gold_plate(56)
    lit = go_body_lit()
    fill = go_body_fill()
    disc = go_disc()
    ring = go_ring()
    off = go_body_off()
    pulse = [go_pulse_glow(k / (GO_PULSE_STEPS - 1)) for k in range(GO_PULSE_STEPS)]
    imgs = [
        # Leuchtring icons: (name, image, comment)
        ('ui_img_lr_wifi_72', leuchtring(72, 2.5, 'wifi', 32), 'Setup3Wifi: header icon'),
        ('ui_img_lr_wifi_44', leuchtring(44, 2, 'wifi', 20), 'Setup3Wifi, Settings: rows'),
        ('ui_img_lr_check_28', leuchtring(28, 2, 'check', 14, 2.6), 'Setup3Wifi: chosen network'),
        ('ui_img_lr_lock_56', leuchtring(56, 2.5, 'lock', 24), 'Setup3bPassword: header icon'),
        ('ui_img_lr_link_54', leuchtring(54, 2.5, 'link', 24), 'Menu: one-time link tile'),
        ('ui_img_lr_settings_54', leuchtring(54, 2.5, 'settings', 24), 'Menu: settings tile'),
        ('ui_img_lr_relays_44', leuchtring(44, 2, 'relays', 20), 'Settings: relays'),
        ('ui_img_lr_display_44', leuchtring(44, 2, 'display', 20), 'Settings: display and language'),
        ('ui_img_lr_storage_44', leuchtring(44, 2, 'storage', 20), 'Settings: storage'),
        ('ui_img_lr_about_44', leuchtring(44, 2, 'about', 20), 'Settings: about'),
        ('ui_img_lr_clock_44', leuchtring(44, 2, 'clock', 20), 'Display and language: time zone'),
        ('ui_img_lr_send_56', leuchtring(56, 2.5, 'send', 22, 2.0), 'Conversation: send button'),
        ('ui_img_lr_trash_56', leuchtring(56, 2.5, 'trash', 24), 'Delete-contact sheet (built from the tokens)'),
        ('ui_img_lr_link_56', leuchtring(56, 2.5, 'link', 24), 'Join-link sheet (built from the tokens)'),
        ('ui_img_profile_104', profile_disc(104, 2.5, 26, 0.30), 'Setup2Name: initial circle'),
        ('ui_img_profile_92', profile_disc(92, 3, 30, 0.30), 'Menu: profile circle'),
        ('ui_img_mark_glow', mark_glow(), 'Setup1Welcome: the mark with its glow'),
        ('ui_img_mark_qr', mark(52, bg=(0xF2, 0xF2, 0xF2), box=64), 'Link: the mark in the QR code'),
        ('ui_img_chevron_row', plain_icon('chevron_right', 18, CHEVRON, 2.2), 'Settings: row chevron'),
        ('ui_img_chevron_gold', plain_icon('chevron_right', 14, GOLD, 2.4), 'Menu: "Your profile"'),
        ('ui_img_eye', plain_icon('eye', 22, SECONDARY, 1.9), 'Setup3bPassword: show password'),
        ('ui_img_eye_off', plain_icon('eye_off', 22, SECONDARY, 1.9), 'Setup3bPassword: hide password'),
        ('ui_img_dots', plain_icon(None, 22, SECONDARY, 0, dots=True), 'Conversation: menu'),
        ('ui_img_view_grid', plain_icon('view_grid', 22, GOLD, 2.0), 'Vault area: show as grid (addendum 3)'),
        ('ui_img_view_list', plain_icon('view_list', 22, GOLD, 2.0), 'Vault area: show as list (addendum 3)'),
        ('ui_img_play', plain_icon('play', 16, TEXT, 1.2), 'Vault: a video\'s mark (addendum 3)'),
        ('ui_img_play_32', plain_icon('play', 32, TEXT, 1.2), 'Viewer: a video\'s mark (addendum 3)'),
        ('ui_img_lock_small', plain_icon('lock_small', 12, GOLD, 2.4), 'Conversation: encryption line'),
        ('ui_img_search', plain_icon('search', 22, GOLD, 2.0), 'Search: field'),
        ('ui_img_key_shift', plain_icon('shift', 22, TEXT, 1.9), 'keyboard: shift'),
        ('ui_img_key_shift_on', plain_icon('shift_on', 22, TEXT, 1.9), 'keyboard: shift on'),
        ('ui_img_key_backspace', plain_icon('backspace', 24, TEXT, 1.9), 'keyboard: delete'),
        ('ui_img_field_smiley', plain_icon('field_smiley', 26, GOLD, 2.0),
         'conversation field: the emoji palette (Phone 17c, EmojiField)'),
        # the GO button (GoReference): body in three parts, label in four blur steps
        ('ui_img_go_cap_l', body[0], 'GO: left half of the body (pill cap)'),
        ('ui_img_go_mid', body[1], 'GO: centre column of the body (pill middle, tiled)'),
        ('ui_img_go_cap_r', body[2], 'GO: right half of the body (pill cap)'),
    ] + [
        (f'ui_img_go_glow_{k}_{part}', glows[k][i], f'GO: {what} of the glow, step {k} of {GO_GLOW_STEPS - 1}', 'A8')
        for k in range(GO_GLOW_STEPS) for i, (part, what) in enumerate((('l', 'left half'), ('mid', 'centre column'),
                                                                         ('r', 'right half')))
    ] + [
        (f'ui_img_go_pglow_{k}_{part}', pulse[k][i], f'GO connecting: {what} of the pulsing glow, step {k}', 'A8')
        for k in range(GO_PULSE_STEPS) for i, (part, what) in enumerate((('l', 'left half'), ('mid', 'centre column'),
                                                                          ('r', 'right half')))
    ] + [
        (f'ui_img_go_flash_{part}', flash[i], f'GO connected: {what} of the flash of the rim glow', 'A8')
        for i, (part, what) in enumerate((('l', 'left half'), ('mid', 'centre column'), ('r', 'right half')))
    ] + [
        ('ui_img_go_label_0', go_label(font_dir, 0), 'GO: label', 'ARGB8888'),
        # the setup plate (PushReference): gold gradient, in three parts
        ('ui_img_plate_l', plate[0], 'Setup: left cap of the gold plate'),
        ('ui_img_plate_mid', plate[1], 'Setup: centre tile of the gold plate (repeated)'),
        ('ui_img_plate_r', plate[2], 'Setup: right cap of the gold plate'),
        ('ui_img_plate_p_l', plate_p[0], 'Setup: left cap of the pressed gold plate'),
        ('ui_img_plate_p_mid', plate_p[1], 'Setup: centre tile of the pressed gold plate'),
        ('ui_img_plate_p_r', plate_p[2], 'Setup: right cap of the pressed gold plate'),
        ('ui_img_plate_arrow', plain_icon(PLATE_ARROW, 18, (0x0A, 0x0A, 0x0B), 2.4), 'Setup: the plate arrow'),
        ('ui_img_plate_arrow_off', plain_icon(PLATE_ARROW, 18, (0x5C, 0x5C, 0x62), 2.4),
         'Setup: the plate arrow, disabled'),
        ('ui_img_go_label_1', go_label(font_dir, 1), 'GO: label, blur 1 px', 'ARGB8888'),
        ('ui_img_go_label_2', go_label(font_dir, 2), 'GO: label, blur 2 px', 'ARGB8888'),
        ('ui_img_go_label_3', go_label(font_dir, 3), 'GO: label, blur 3 px', 'ARGB8888'),
        ('ui_img_go_search', glow_icon('search', 22, 2.0), 'GO dragged down: search icon', 'ARGB8888'),
        ('ui_img_go_chev_l', chevron_glow(False), 'GO dock: chevron left'),
        ('ui_img_go_chev_r', chevron_glow(True), 'GO dock: chevron right'),
        ('ui_img_go_back', back_glow(), 'GO dock: Back, bottom left (Phone 17b)'),
        # Phone 17b: GO's connection status
        ('ui_img_go_disc_cap_l', disc[0], 'GO connecting: left half of the disc without its rim'),
        ('ui_img_go_disc_mid', disc[1], 'GO connecting: centre column of the disc'),
        ('ui_img_go_disc_cap_r', disc[2], 'GO connecting: right half of the disc'),
        ('ui_img_go_ring_l', ring[0], 'GO connecting: left half of the rim (pulsing)', 'A8'),
        ('ui_img_go_ring_mid', ring[1], 'GO connecting: centre column of the rim', 'A8'),
        ('ui_img_go_ring_r', ring[2], 'GO connecting: right half of the rim', 'A8'),
        ('ui_img_go_spin', go_spinner(), 'GO connecting: the turning arc'),
        ('ui_img_go_off_cap_l', off[0], 'GO offline: left half of the grey body'),
        ('ui_img_go_off_mid', off[1], 'GO offline: centre column of the grey body'),
        ('ui_img_go_off_cap_r', off[2], 'GO offline: right half of the grey body'),
        ('ui_img_go_label_off', go_label_tone(font_dir, GO_OFF_TEXT), 'GO offline: label'),
        # the action labels in the stretched pill, per language: the words of
        # S_TILE_SCAN and S_GESTURE_HINT in ui_strings.c
        ('ui_img_go_act_scan_en', action_label(font_dir, 'Scan code', 'scan', False), 'GO right: "Scan code"'),
        ('ui_img_go_act_scan_de', action_label(font_dir, 'Code scannen', 'scan', False), 'GO right: "Code scannen"'),
        ('ui_img_go_act_link_en', action_label(font_dir, 'Create link', 'link', True), 'GO left: "Create link"'),
        ('ui_img_go_act_link_de', action_label(font_dir, 'Link erstellen', 'link', True), 'GO left: "Link erstellen"'),
        # template release 1, addendum 1: the icons in GO's extension (16 u,
        # stroke 2 of the 24 viewBox), A8 drawn #D4AF37 or, armed, #F0D77A
        ('ui_img_go_ic_scan_16', plain_icon('scan', 16, GOLD, 2.0 * 16 / 24), 'GO opens right: Scan QR', 'A8'),
        ('ui_img_go_ic_link_16', plain_icon('link', 16, GOLD, 2.0 * 16 / 24), 'GO opens left: Create link', 'A8'),
        ('ui_img_lr_scan_54', leuchtring(54, 2.5, 'scan', 24), 'Menu: scan tile'),
        ('ui_img_lr_chats_54', leuchtring(54, 2.5, 'chats', 24), 'Menu: chats tile (Phone 17b)'),
        ('ui_img_lr_camera_64', leuchtring(64, 2.5, 'camera', 28), 'Scan: camera not connected'),
        ('ui_img_lr_warning_72', leuchtring(72, 2.5, 'warning', 32, tone=(WARNING, WARNING_LIGHT)),
         'Safe state: entropy source failed (built from the tokens)'),
        # Phone 15: the calculator lock, the emergency profile, the vault
        ('ui_img_lr_lock_open_46', leuchtring(46, 2, 'lock_open', 22), 'The sheet that switches a lock off'),
        # Phone 37: the PIN entry (the lock of the host)
        ('ui_img_lr_lock_84', leuchtring(84, 2.5, 'lock', 36), 'PIN entry: the lock'),
        ('ui_img_lr_apps_44', leuchtring(44, 2, 'view_grid', 20), 'Settings: Apps'),
        ('ui_img_lr_lock_44', leuchtring(44, 2, 'lock', 20), 'Settings: Privacy row; EmergencyIntro'),
        ('ui_img_lr_key_44', leuchtring(44, 2, 'key', 20), 'SettingsLock: change calculation; EmergencyIntro'),
        ('ui_img_lr_shield_44', leuchtring(44, 2, 'shield_alert', 20), 'SettingsLock: emergency calculation'),
        ('ui_img_lr_people_44', leuchtring(44, 2, 'people', 20), 'EmergencyIntro: a second profile'),
        ('ui_img_lr_shield_72', leuchtring(72, 2.5, 'shield_alert', 32), 'EmergencyIntro: header icon'),
        ('ui_img_lr_lock_46', leuchtring(46, 2, 'lock', 22), 'EmergencyMode: keep it closed'),
        ('ui_img_lr_erase_46', leuchtring(46, 2, 'erase', 22), 'EmergencyMode: erase it'),
        ('ui_img_lr_key_72', leuchtring(72, 2.5, 'key', 32), 'ChangeCalculationReference: intro icon'),
        ('ui_img_lr_check_96', leuchtring(96, 2.5, 'check', 40), 'ChangeCalculationReference: done icon'),
        ('ui_img_lr_blank_40', leuchtring(40, 2), 'ChangeCalculationReference: step numbers'),
        ('ui_img_lr_vault_56', leuchtring(56, 2.5, 'vault', 26), 'Vault: header card'),
        ('ui_img_lr_vault_52', leuchtring(52, 2, 'vault', 22), 'Main: the vault row'),
        ('ui_img_lr_vault_54', leuchtring(54, 2.5, 'vault_tile', 24), 'Menu: vault tile'),
        ('ui_img_lr_note_44', leuchtring(44, 2, 'note', 20), 'Vault: note rows'),
        ('ui_img_edit', plain_icon('edit', 22, GOLD, 1.9), 'NoteView: edit'),
        ('ui_img_plus_dark', plain_icon('plus', 20, (0x0A, 0x0A, 0x0B), 2.4), 'Vault: "New note" plate'),
        ('ui_img_lock_gold', plain_icon('lock', 20, GOLD, 2.0), 'SettingsLock, Vault: "Lock now"'),
        ('ui_img_calc_del', plain_icon('backspace', 30, TEXT, 2.0), 'Lock: the delete key'),
        ('ui_img_check_gold_14', plain_icon('check', 14, GOLD, 3.0), 'ChangeCalculationReference: the flash chip'),
        # ConversationReference: reactions, 14 px gold, stroke 1.8
        ('ui_img_r_up', plain_icon('r_up', 14, GOLD, 1.8), 'reaction: thumbs up'),
        ('ui_img_r_down', plain_icon('r_down', 14, GOLD, 1.8), 'reaction: thumbs down'),
        ('ui_img_r_smile', plain_icon('r_smile', 14, GOLD, 1.8), 'reaction: smile'),
        ('ui_img_r_laugh', plain_icon('r_laugh', 14, GOLD, 1.8), 'reaction: laugh'),
        ('ui_img_r_sad', plain_icon('r_sad', 14, GOLD, 1.8), 'reaction: sad'),
        ('ui_img_r_heart', plain_icon('r_heart', 14, GOLD, 1.8), 'reaction: heart'),
        ('ui_img_r_launch', plain_icon('r_launch', 14, GOLD, 1.8), 'reaction: launch'),
        ('ui_img_r_check', plain_icon('r_check', 14, GOLD, 1.8), 'reaction: check'),
        # Phone 17: appearance
        ('ui_img_lr_palette_72', leuchtring(72, 2.5, 'palette', 32), 'Setup2bColour: header icon'),
        ('ui_img_lr_palette_44', leuchtring(44, 2, 'palette', 20), 'Settings: Appearance row'),
        ('ui_img_lr_sparkle_44', leuchtring(44, 2, 'sparkle', 20), 'Settings: Backgrounds row (Phone 17b)'),
        ('ui_img_lr_keyboard_44', leuchtring(44, 2, 'keyboard', 20), 'Settings: Typing row (Phone 17c)'),
        ('ui_img_lr_kb_tap_44', leuchtring(44, 2, 'kb_tap', 20, 2.0), 'Settings > Typing: tap (Phone 17c, KbHelp)'),
        ('ui_img_lr_kb_up_44', leuchtring(44, 2, 'kb_up', 20, 2.0), 'Settings > Typing: slide up (Phone 17c, KbHelp)'),
        ('ui_img_lr_kb_down_44', leuchtring(44, 2, 'kb_down', 20, 2.0), 'Settings > Typing: slide down (Phone 17c, KbHelp)'),
        ('ui_img_lr_kb_hold_44', leuchtring(44, 2, 'kb_hold', 20, 2.0), 'Settings > Typing: hold (Phone 17c, KbHelp)'),
        ('ui_img_lr_kb_space_44', leuchtring(44, 2, 'kb_space', 20, 2.0), 'Settings > Typing: space bar (Phone 17c, KbHelp)'),
        ('ui_img_lr_kb_words_44', leuchtring(44, 2, 'kb_words', 20, 2.0), 'Settings > Typing: delete words (Phone 17c, KbHelp)'),
        ('ui_img_lr_kb_caps_44', leuchtring(44, 2, 'kb_caps', 20, 2.0), 'Settings > Typing: caps lock (Phone 17c, KbHelp)'),
        ('ui_img_lr_kb_stop_44', leuchtring(44, 2, 'kb_stop', 20, 2.0), 'Settings > Typing: double space (Phone 17c, KbHelp)'),
        ('ui_img_lr_kb_smiley_44', leuchtring(44, 2, 'kb_smiley', 20, 2.0), 'Settings > Typing: the smiley (Phone 17c, KbHelp)'),
        ('ui_img_check_dark_26', plain_icon('check', 26, (0x0A, 0x0A, 0x0B), 2.8), 'accent swatch: the chosen one'),
        # Phone 17: the conversation's field, GO and attachment tiles
        ('ui_img_key_return', plain_icon('return', 22, TEXT, 1.9), 'keyboard: return (a new line)'),
        ('ui_img_lr_gallery_46', leuchtring(46, 2, 'gallery', 21, 1.8), 'attachments: gallery'),
        ('ui_img_lr_camera_46', leuchtring(46, 2, 'camera_tile', 21, 1.8), 'attachments: camera'),
        ('ui_img_lr_file_46', leuchtring(46, 2, 'file', 21, 1.8), 'attachments: file'),
        ('ui_img_lr_link_46', leuchtring(46, 2, 'link', 21, 1.8), 'attachments: one-time link; the link card'),
        # Phone 18: files in the chat (ConvFiles, ConvPicture, ConvFileSheet, FileDetail)
        ('ui_img_doc_26', plain_icon('document', 26, GOLD_SOFT, 1.8), 'file bubble: a file'),
        ('ui_img_mic_26', plain_icon('mic', 26, GOLD_SOFT, 1.8), 'file bubble: a voice message'),
        ('ui_img_vault_15', plain_icon('vault', 15, GOLD, 2.0), 'file bubble: "In the vault"'),
        ('ui_img_x_22', plain_icon('x', 22, GOLD_LIGHT, 2.2), 'picture loading: cancel'),
        ('ui_img_lr_vault_44', leuchtring(44, 2, 'vault', 20), 'ConvFileSheet: show in the vault; VaultHome'),
        ('ui_img_lr_folder_44', leuchtring(44, 2, 'folder', 20), 'ConvFileSheet: save to another folder'),
        ('ui_img_lr_info_44', leuchtring(44, 2, 'info', 20), 'ConvFileSheet: details'),
        ('ui_img_lr_info_40', leuchtring(40, 2, 'info_i', 20, 2.4), 'Viewer: details and metadata (Phone 18s)'),
        ('ui_img_lr_trash_44', leuchtring(44, 2, 'trash18', 20), 'ConvFileSheet: delete from this chat'),
        # Phone 24b: the one context-menu component (ui_menu.c): every row has a Leuchtring 44
        ('ui_img_lr_reply_44', leuchtring(44, 2, 'reply', 20), 'Menu: reply'),
        ('ui_img_lr_copy_44', leuchtring(44, 2, 'copy', 20), 'Menu: copy'),
        ('ui_img_lr_forward_44', leuchtring(44, 2, 'forward', 20), 'Menu: forward'),
        ('ui_img_lr_select_44', leuchtring(44, 2, 'r_check', 20), 'Menu: select, choose several'),
        ('ui_img_lr_space_44', leuchtring(44, 2, 'spaces', 20), 'Menu: add to Space'),
        ('ui_img_lr_read_44', leuchtring(44, 2, 'm_read', 20), 'Menu: mark as read'),
        ('ui_img_lr_unread_44', leuchtring(44, 2, 'm_unread', 20), 'Menu: mark as unread'),
        ('ui_img_lr_person_44', leuchtring(44, 2, 'm_person', 20), 'Menu: contact info'),
        ('ui_img_lr_clear_44', leuchtring(44, 2, 'm_clear', 20), 'Menu: clear history'),
        ('ui_img_lr_open_44', leuchtring(44, 2, 'north_east', 20), 'Menu: open'),
        ('ui_img_lr_settings_44', leuchtring(44, 2, 'settings', 20), 'Menu: settings'),
        ('ui_img_lr_power_44', leuchtring(44, 2, 'sec_power', 20, centre=True), 'Menu: activate, deactivate'),
        ('ui_img_lr_order_44', leuchtring(44, 2, 'order', 20), 'Menu: order'),
        ('ui_img_lr_trash_danger_44', leuchtring(44, 2, 'trash18', 20, tone=(MENU_DANGER, MENU_DANGER_LIGHT)),
         'Menu: the danger row (delete, remove)'),
        ('ui_img_doc_48', plain_icon('document', 48, GOLD_SOFT, 1.6), 'FileDetail: a file'),
        ('ui_img_mic_48', plain_icon('mic', 48, GOLD_SOFT, 1.6), 'FileDetail: a voice message'),
        ('ui_img_lr_move_52', leuchtring(52, 2.5, 'folder_move', 22), 'FileDetail, VaultSelect: move'),
        ('ui_img_lr_copy_52', leuchtring(52, 2.5, 'copy', 22), 'FileDetail, VaultSelect: copy'),
        ('ui_img_lr_pencil_52', leuchtring(52, 2.5, 'pencil', 22), 'FileDetail: rename'),
        ('ui_img_lr_trash_52', leuchtring(52, 2.5, 'trash18', 22), 'FileDetail, VaultSelect: delete'),
        ('ui_img_lr_shield_52', leuchtring(52, 2.5, 'shield_tick', 22), 'VaultSelectMeta: clean (addendum 4)'),
        ('ui_img_timer_14', plain_icon('timer', 14, TEXT, 2.2), 'Vault: from a disappearing message (addendum 4)'),
        ('ui_img_shield_dark_20', plain_icon('shield_tick', 20, (0x0A, 0x0A, 0x0B), 2.0), 'FileMeta: Remove metadata'),
        # Phone 18 addendum: the unknown file server (UnknownServerFull, UnknownServerInfo)
        ('ui_img_lr_amber_96', amber_ring(), 'UnknownServerFull: the warning ring'),
        ('ui_img_amber_halo', amber_halo(), 'UnknownServerFull: the glow behind the ring (drawn in amber)', 'A8'),
        ('ui_img_lr_help_40', leuchtring(40, 2, 'help', 20), 'UnknownServerFull: about file servers'),
        ('ui_img_server_16', plain_icon('server', 16, GOLD, 2.2), 'UnknownServerFull: a line'),
        ('ui_img_eye_amber_16', plain_icon('eye', 16, AMBER, 2.2), 'UnknownServerFull, Info: what the server sees'),
        ('ui_img_lock_16', plain_icon('lock', 16, GOLD, 2.2), 'UnknownServerFull: a line'),
        ('ui_img_lr_server_44', leuchtring(44, 2, 'server', 20), 'UnknownServerInfo: what is a file server'),
        ('ui_img_lr_eye_44', leuchtring(44, 2, 'eye', 20), 'UnknownServerInfo: what the server sees'),
        ('ui_img_lr_warning_44', leuchtring(44, 2, 'warning18', 20), 'UnknownServerInfo: the risk'),
        ('ui_img_lr_star_44', leuchtring(44, 2, 'star', 20), 'UnknownServerInfo: your three choices'),
        ('ui_img_lr_shield_check_44', leuchtring(44, 2, 'shield_check', 20), 'UnknownServerInfo: good practice'),
        ('ui_img_x_16', plain_icon('x', 16, GOLD, 2.2), 'UnknownServerInfo: never'),
        ('ui_img_star_16', plain_icon('star', 16, GOLD, 2.2), 'UnknownServerInfo: always load'),
        ('ui_img_clock_16', plain_icon('clock18', 16, GOLD, 2.2), 'UnknownServerInfo: this time only'),
        ('ui_img_ban_16', plain_icon('ban', 16, GOLD, 2.2), 'UnknownServerInfo: not now'),
        ('ui_img_check_16', plain_icon('check', 16, GOLD, 2.2), 'UnknownServerInfo: good practice'),
        # Phone 18: the vault's areas and folders (VaultHome, VaultArea, VaultMove, VaultSelect)
        ('ui_img_lr_photo_44', leuchtring(44, 2, 'photo', 20), 'VaultHome: Photos'),
        ('ui_img_lr_doc_44', leuchtring(44, 2, 'document', 20), 'VaultHome: Files (a plain page)'),
        ('ui_img_lr_mic_44', leuchtring(44, 2, 'mic', 20), 'VaultHome: Voice messages'),
        ('ui_img_lr_plus_44', leuchtring(44, 2, 'plus', 20), 'VaultMove: new folder'),
        ('ui_img_doc_20', plain_icon('document', 20, GOLD, 1.8), 'vault rows: a file'),
        ('ui_img_lr_video_44', leuchtring(44, 2, 'video', 20), 'Vault6Home: Videos'),
        # addendum 5 (Vault8-B): 40 px, each icon centred by its drawn shape
        ('ui_img_lr_photo_40', leuchtring(40, 2, 'photo', 18, centre=True), 'Vault8: Photos'),
        ('ui_img_lr_video_40', leuchtring(40, 2, 'video', 18, centre=True), 'Vault8: Videos'),
        ('ui_img_lr_music_40', leuchtring(40, 2, 'music', 18, centre=True), 'Vault8: Audio'),
        ('ui_img_lr_mic_40', leuchtring(40, 2, 'mic', 18, centre=True), 'Vault8: Voice messages'),
        ('ui_img_lr_docs_40', leuchtring(40, 2, 'doc_lines', 18, centre=True), 'Vault8: Documents'),
        ('ui_img_lr_doc_40', leuchtring(40, 2, 'document', 18, centre=True), 'Vault8: Files'),
        ('ui_img_lr_pencil_40', leuchtring(40, 2, 'pencil_line', 18, centre=True), 'Vault8: Notes'),
        ('ui_img_free_slot_40', dashed_ring(40, 2, (0x3A, 0x3A, 0x40)), 'Vault8: the free slot'),
        ('ui_img_lr_sec_shield_72', leuchtring(72, 2.5, 'shield_check', 34), 'SecurityCentre: the status card'),
        ('ui_img_lr_sec_tor_40', leuchtring(40, 2, 'sec_tor', 20, centre=True), 'SecurityCentre: Tor'),
        ('ui_img_lr_sec_server_40', leuchtring(40, 2, 'server', 20, centre=True), 'SecurityCentre: Relays'),
        ('ui_img_lr_sec_lock_40', leuchtring(40, 2, 'lock', 18, centre=True), 'SecurityCentre: Lock'),
        ('ui_img_lr_sec_power_40', leuchtring(40, 2, 'sec_power', 20, centre=True), 'SecurityCentre: Emergency'),
        ('ui_img_lr_sec_verified_40', leuchtring(40, 2, 'sec_verified', 20, centre=True), 'SecurityCentre: Contacts'),
        ('ui_img_lr_sec_files_40', leuchtring(40, 2, 'shield_check', 20, centre=True), 'SecurityCentre: Files'),
        ('ui_img_lr_sec_chip_40', leuchtring(40, 2, 'sec_chip', 20, centre=True), 'SecurityCentre: This device'),
        ('ui_img_lr_sec_bars_40', leuchtring(40, 2, 'sec_bars', 18, centre=True), 'SecurityCentre: Security level'),
        ('ui_img_sec_refresh_dark', plain_icon('sec_refresh', 22, (0x0A, 0x0A, 0x0B), 2.4), 'SecurityCentre: New Tor identity'),
        ('ui_img_lr_sec_refresh_56', leuchtring(56, 2.5, 'sec_refresh', 24), 'New Tor identity: the sheet'),
        ('ui_img_music_22', plain_icon('music', 22, GOLD, 1.8), 'vault rows: an audio file'),
        ('ui_img_shield_clean', shield_mark(22, (0x4C, 0xC3, 0x77), 'tick'), 'Vault: nothing identifying found'),
        ('ui_img_shield_meta', shield_mark(22, (0xF2, 0xA2, 0x3A), 'bang'), 'Vault: metadata present'),
        ('ui_img_shield_loc', shield_mark(22, (0xF2, 0x64, 0x5A), 'pin'), 'Vault: a location present'),
        ('ui_img_shield_unknown', shield_mark(22, (0x8A, 0x8A, 0x92), 'ask'), 'Vault: a type not read yet'),
        ('ui_img_shield_clean_14', shield_mark(14, (0x4C, 0xC3, 0x77), 'tick', False), 'Vault6Home legend: clean'),
        # Phone 18f: sending files
        ('ui_img_shield_clean_24', shield_mark(24, (0x4C, 0xC3, 0x77), 'tick'), 'SendClean: metadata removed'),
        ('ui_img_shield_warn_56', shield_mark(56, (0xF2, 0xA2, 0x3A), 'bang'), 'SendWarn: the file keeps its metadata'),
        ('ui_img_lr_download_44', leuchtring(44, 2, 'download', 20), 'Settings > Files: when you receive'),
        ('ui_img_lr_timer_44', leuchtring(44, 2, 'timer', 20), 'Contact: disappearing messages'),
        ('ui_img_shield_meta_14', shield_mark(14, (0xF2, 0xA2, 0x3A), 'bang', False), 'Vault6Home legend: metadata'),
        ('ui_img_shield_loc_14', shield_mark(14, (0xF2, 0x64, 0x5A), 'pin', False), 'Vault6Home legend: location'),
        ('ui_img_lr_docs_44', leuchtring(44, 2, 'doc_lines', 20), 'Vault6Home: Documents'),
        ('ui_img_lr_pencil_44', leuchtring(44, 2, 'pencil_line', 20), 'Vault6Home: Notes'),
        ('ui_img_mic_22', plain_icon('mic', 22, GOLD, 1.8), 'vault rows: a voice message'),
        ('ui_img_folder_22', plain_icon('folder', 22, GOLD, 1.8), 'vault rows: a folder'),
        ('ui_img_folder_14', plain_icon('folder', 14, GOLD, 2.2), 'vault rows: a contact folder badge'),
        ('ui_img_chevron_14', plain_icon('chevron_right', 14, CHEVRON, 2.4), 'VaultMove: the path'),
        ('ui_img_check_dark_16', plain_icon('check', 16, (0x0A, 0x0A, 0x0B), 3.0), 'VaultSelect: chosen'),
        ('ui_img_go_lit_cap_l', lit[0], 'GO, attachments open: left half of the body'),
        ('ui_img_go_lit_mid', lit[1], 'GO, attachments open: centre column of the body'),
        ('ui_img_go_lit_cap_r', lit[2], 'GO, attachments open: right half of the body'),
        ('ui_img_go_fill_cap_l', fill[0], 'GO, text in the field: left half of the gold body with its ring'),
        ('ui_img_go_fill_mid', fill[1], 'GO, text in the field: centre column of the gold body'),
        ('ui_img_go_fill_cap_r', fill[2], 'GO, text in the field: right half of the gold body'),
        ('ui_img_go_label_dark', go_label_tone(font_dir, GO_ON_GOLD), 'GO, text in the field: label'),
        ('ui_img_go_label_lit', go_label_tone(font_dir, GOLD_LIGHT, 16, 0.95), 'GO, attachments open: label'),
        ('ui_img_go_smiley', go_smiley_label(), 'GO held while typing: the smiley'),
        ('ui_img_go_label_cancel', go_cancel_label(), 'GO while a menu is open: the red X'),
        ('ui_img_go52_rest', go52(font_dir, 'rest'), 'GO in the field (52 px)'),
        ('ui_img_go52_lit', go52(font_dir, 'lit'), 'GO in the field, attachments open'),
        ('ui_img_go52_gold', go52(font_dir, 'gold'), 'GO in the field, text typed'),
        ('ui_img_go52_smiley', go52(font_dir, 'smiley'), 'GO in the field, palette open'),
    ] + [
        (f'ui_img_swatch_{i}_{px}', swatch(px, c), f'accent swatch {i}, {px} px')
        for px in (64, 56) for i, c in enumerate(ACCENTS)
    ] + fx_images() + dock_images(font_dir) + tpl_images()
    hdr = ['/**', ' * SimpleGo - ui_images.h', ' * Pre-rendered icons and effects of the P4 UI.', ' *',
           ' * GENERATED by tools/gen_ui_images.py: do not edit.', ' *',
           ' * SPDX-License-Identifier: AGPL-3.0', ' */',
           '#ifndef UI_IMAGES_H', '#define UI_IMAGES_H', '', '#include "lvgl.h"', '']
    total = 0
    accent = []
    for entry in imgs:
        name, img, what = entry[:3]
        fmt = entry[3] if len(entry) > 3 else 'ARGB8888'
        acc = fmt == 'ARGB8888' and name not in NEUTRAL
        n = write_c(name, img, fmt, acc)
        total += n
        if acc:
            accent.append(name)
            hdr.append(f'extern lv_image_dsc_t {name};   /* {img.size[0]}x{img.size[1]}, {what} (accent) */')
        else:
            hdr.append(f'LV_IMAGE_DECLARE({name});   /* {img.size[0]}x{img.size[1]}, {what} */')
        print(f'{name}: {img.size[0]}x{img.size[1]}, {n} bytes')
    for name, box_h, what in (('ui_img_setup_glow', 800, 'Setup1Welcome, Setup2Name, Setup3Wifi: background glow'),
                              ('ui_img_setup_glow_420', 420, 'Setup3bPassword: background glow')):
        img = setup_glow(box_h)
        n = write_c(name, img, 'A8')
        total += n
        hdr.append(f'LV_IMAGE_DECLARE({name});   /* {img.size[0]}x{img.size[1]} A8 (gold), {what} */')
        print(f'{name}: {img.size[0]}x{img.size[1]}, {n} bytes')
    n = write_c('ui_img_sheen', sheen_ring(), 'ARGB8888', True)
    total += n
    accent.append('ui_img_sheen')
    hdr.append('extern lv_image_dsc_t ui_img_sheen;   /* the GO sheen ring at angle 0 (ARGB8888, rotated; accent) */')
    print(f'ui_img_sheen: {n} bytes')
    packed = {n for n, _, _ in PACKED}
    hdr = [f'extern lv_image_dsc_t {l[17:].split(")")[0]};{l.split(";", 1)[1]}'
           if l.startswith('LV_IMAGE_DECLARE(') and l[17:].split(')')[0] in packed else l for l in hdr]
    hdr += ['', '/* the packed images (raw deflate), inflated into PSRAM on demand */',
            'typedef struct {',
            '    lv_image_dsc_t *dsc;',
            '    const uint8_t *z;',
            '    uint32_t z_size;',
            '} ui_img_packed_t;',
            f'#define UI_IMG_PACKED_N {len(PACKED)}',
            'extern const ui_img_packed_t ui_img_packed[UI_IMG_PACKED_N];',
            '',
            '/** Make every packed image and every accent image one that is unpacked',
            ' *  into PSRAM when drawn (ui_img_cache.h). Once, at start, before LVGL',
            ' *  draws anything (ui_img_unpack.c). */',
            'void ui_images_unpack(void);']
    hdr += ['', '/* the images drawn in gold, recoloured for the accent (ui_accent.c) */',
            f'#define UI_IMG_ACCENT_N {len(accent)}',
            'extern lv_image_dsc_t *const ui_img_accent[UI_IMG_ACCENT_N];',
            '', '#endif /* UI_IMAGES_H */', '']
    lst = ['/* GENERATED by tools/gen_ui_images.py: do not edit. */', '#include "ui_images.h"', '',
           '/* the ARGB8888 images drawn in gold */',
           'lv_image_dsc_t *const ui_img_accent[UI_IMG_ACCENT_N] = {']
    lst += [f'    &{a},' for a in accent] + ['};', '']
    with open(os.path.join(OUT, 'ui_img_accent.c'), 'w', encoding='utf-8', newline='\n') as f:
        f.write('\n'.join(lst))
    print(f'{len(accent)} accent images')
    lst = ['/* GENERATED by tools/gen_ui_images.py: do not edit. */', '#include "ui_images.h"', '']
    lst += [f'extern const uint8_t {n}_z[{z}];' for n, _, z in PACKED]
    lst += ['', 'const ui_img_packed_t ui_img_packed[UI_IMG_PACKED_N] = {']
    lst += [f'    {{ &{n}, {n}_z, {z} }},' for n, _, z in PACKED] + ['};', '']
    with open(os.path.join(OUT, 'ui_img_packed.c'), 'w', encoding='utf-8', newline='\n') as f:
        f.write('\n'.join(lst))
    raw = sum(r for _, r, _ in PACKED)
    zs = sum(z for _, _, z in PACKED)
    print(f'{len(PACKED)} packed images: {raw} bytes as {zs}')
    with open(os.path.join(OUT, 'ui_images.h'), 'w', encoding='utf-8', newline='\n') as f:
        f.write('\n'.join(hdr))
    print(f'total {total} bytes of image data')
    if os.environ.get('UI_IMG_PREVIEW'):
        # contact sheet on black for a visual check
        d = os.environ['UI_IMG_PREVIEW']
        os.makedirs(d, exist_ok=True)
        for name, img, *_ in imgs:
            bg = Image.new('RGBA', img.size, (0x0A, 0x0A, 0x0B, 255))
            Image.alpha_composite(bg, img).save(os.path.join(d, name + '.png'))
        bg = Image.new('RGBA', (79, 79), (0x0A, 0x0A, 0x0B, 255))
        Image.alpha_composite(bg, sheen_ring()).save(os.path.join(d, 'ui_img_sheen.png'))
    return 0


if __name__ == '__main__':
    sys.exit(main())
