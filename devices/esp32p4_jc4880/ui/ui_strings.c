/**
 * SimpleGo - ui_strings.c
 * The string table of the P4 UI: English and German (see ui_strings.h).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_strings.h"

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "nvs.h"
#include "esp_heap_caps.h"
#include "simplego_core.h"
#include "esp_log.h"

static const char *TAG = "UI_STR";

static ui_lang_t s_lang = UI_LANG_EN;

static const char *const s_text[S_COUNT][UI_LANG_COUNT] = {
    /* setup */
    [S_WELCOME_TITLE]   = { "Welcome to\nSimpleGo Phone",
                            "Willkommen bei\nSimpleGo Phone" },
    [S_WELCOME_TEXT]    = { "Private messages without a phone number,\non hardware that belongs to you.",
                            "Private Nachrichten ohne Telefonnummer,\nauf Hardware, die dir gehört." },
    [S_SET_UP]          = { "Set up", "Einrichten" },
    [S_NAME_TITLE]      = { "What should your\ncontacts see?",
                            "Welchen Namen sollen\ndeine Kontakte sehen?" },
    [S_NAME_TEXT]       = { "Any name works. It is shared only\nwith the people you connect to.",
                            "Jeder Name passt. Nur die Menschen,\nmit denen du dich verbindest, sehen ihn." },
    [S_NAME_HINT]       = { "Your name", "Dein Name" },
    [S_CONTINUE]        = { "Continue", "Weiter" },
    [S_WIFI_TITLE]      = { "Choose a\nWi-Fi network", "Wähle ein\nWLAN" },
    [S_WIFI_TEXT]       = { "SimpleGo Phone reaches your relays\nover this network.",
                            "SimpleGo Phone erreicht deine Relays\nüber dieses Netzwerk." },
    [S_SIGNAL_STRONG]   = { "Strong signal", "Starkes Signal" },
    [S_SIGNAL_MEDIUM]   = { "Medium signal", "Mittleres Signal" },
    [S_SIGNAL_WEAK]     = { "Weak signal", "Schwaches Signal" },
    [S_OPEN_SUFFIX]     = { ", open", ", offen" },
    [S_SCANNING]        = { "Searching for networks…", "Suche nach Netzwerken…" },
    [S_NO_NETWORKS]     = { "No networks found", "Keine Netzwerke gefunden" },
    [S_SCAN_AGAIN]      = { "Search again", "Erneut suchen" },
    [S_CONNECT]         = { "Connect", "Verbinden" },
    [S_PW_TITLE]        = { "Password for\n%s", "Passwort für\n%s" },
    [S_PW_HINT]         = { "Password", "Passwort" },
    [S_JOINING]         = { "Connecting…", "Verbinde…" },
    [S_ERR_WRONG_PW]    = { "Wrong password.\nCheck it and try again.",
                            "Falsches Passwort.\nPrüfe es und versuche es erneut." },
    [S_ERR_NOT_FOUND]   = { "Network not found.\nMove closer and try again.",
                            "Netzwerk nicht gefunden.\nGeh näher heran und versuche es erneut." },
    [S_ERR_FAILED]      = { "No connection.\nPlease try again.",
                            "Keine Verbindung.\nVersuche es bitte erneut." },
    /* keyboard */
    [S_KEY_SPACE]       = { "space", "Leerzeichen" },
    [S_KEY_DONE]        = { "Done", "Fertig" },
    [S_KEY_SEND]        = { "Send", "Senden" },
    [S_KEY_JOIN]        = { "Join", "Verbinden" },
    /* chats */
    [S_CHATS]           = { "Chats", "Chats" },
    [S_ST_CONNECTED]    = { "Connected", "Verbunden" },
    [S_ST_CONNECTING]   = { "Connecting", "Verbinde" },
    [S_ST_OFFLINE]      = { "Offline", "Offline" },
    [S_ST_TOR_WAIT]     = { "Tor not ready", "Tor nicht bereit" },
    [S_SEG_ALL]         = { "All", "Alle" },
    [S_SEG_CONTACTS]    = { "Contacts", "Kontakte" },
    [S_WAITING]         = { "Waiting for confirmation", "Wartet auf Bestätigung" },
    [S_CONTACT_DELETED] = { "Contact deleted this chat", "Kontakt hat den Chat gelöscht" },
    [S_CONTACT_BLOCKED] = { "Blocked by the relay", "Vom Relay gesperrt" },
    [S_CONTACT_UNUSABLE]= { "Old connection, add again", "Alte Verbindung, neu hinzufügen" },
    [S_NO_MESSAGES]     = { "No messages yet", "Noch keine Nachrichten" },
    [S_MSG_DELETED]     = { "Message deleted", "Nachricht gelöscht" },
    [S_YOU_PREFIX]      = { "You: ", "Du: " },
    [S_TODAY]           = { "Today", "Heute" },
    [S_YESTERDAY]       = { "Yesterday", "Gestern" },
    [S_EMPTY_CHATS]     = { "No chats yet.\nPush GO to the left for a link.",
                            "Noch keine Chats.\nSchieb GO nach links für einen Link." },
    [S_EMPTY_CONTACTS]  = { "No contacts yet.", "Noch keine Kontakte." },
    /* menu */
    [S_YOUR_PROFILE]    = { "Your profile", "Dein Profil" },
    [S_TILE_LINK]       = { "One-time link", "Einmal-Link" },
    [S_TILE_SETTINGS]   = { "Settings", "Einstellungen" },
    [S_TILE_SCAN]       = { "Scan code", "Code scannen" },
    [S_GESTURE_HINT]    = { "Swipe down: search\nRight: scan code\nLeft: create link",
                            "Nach unten wischen: Suche\nRechts: Code scannen\nLinks: Link erstellen" },
    /* scan (no camera yet) */
    [S_SCAN_TITLE]      = { "Scan code", "Code scannen" },
    [S_SCAN_CAMERA]     = { "Camera not\nconnected yet", "Kamera noch\nnicht verbunden" },
    [S_SCAN_TEXT]       = { "The camera module comes with a later update.\nUntil then, push GO to the left for a link.",
                            "Das Kameramodul kommt mit einem späteren Update.\nBis dahin: GO nach links schieben für einen Link." },
    /* entropy safe state */
    [S_SAFE_TITLE]      = { "Device stopped", "Gerät angehalten" },
    [S_SAFE_TEXT1]      = { "The random number source failed its self-test twice. No keys are made and nothing is sent.",
                            "Die Zufallsquelle hat ihren Selbsttest zweimal nicht bestanden. Es werden keine Schlüssel erzeugt und nichts gesendet." },
    [S_SAFE_TEXT2]      = { "Disconnect the power to test again.",
                            "Trenne die Stromversorgung, um erneut zu testen." },
    /* link */
    [S_LINK_TITLE]      = { "One-time link", "Einmal-Link" },
    [S_LINK_TEXT]       = { "Works for exactly one contact.\nLet them scan the code with their SimpleX app.",
                            "Gilt für genau einen Kontakt.\nDein Kontakt scannt den Code mit der SimpleX-App." },
    [S_NEW_LINK]        = { "New link", "Neuer Link" },
    [S_LINK_MAKING]     = { "Creating the link…", "Link wird erstellt…" },
    [S_LINK_OFFLINE]    = { "A link needs the relay.\nIt is created once you are online.",
                            "Ein Link braucht das Relay.\nEr entsteht, sobald du online bist." },
    [S_LINK_SCANNED]    = { "Your contact is connecting…", "Dein Kontakt verbindet sich…" },
    /* search */
    [S_SEARCH]          = { "Search", "Suche" },
    [S_RESULTS_ONE]     = { "1 CHAT", "1 CHAT" },
    [S_RESULTS_MANY]    = { "%d CHATS", "%d CHATS" },
    [S_NO_RESULTS]      = { "No matches", "Keine Treffer" },
    [S_SEARCH_HINT]     = { "Names and last messages", "Namen und letzte Nachrichten" },
    /* conversation */
    [S_E2E]             = { "End-to-end encrypted", "Ende-zu-Ende-verschlüsselt" },
    [S_E2E_PQ]          = { "End-to-end encrypted, quantum resistant",
                            "Verschlüsselt, quantensicher" },
    [S_MESSAGE_HINT]    = { "Message", "Nachricht" },
    [S_EDITED]          = { "edited", "bearbeitet" },
    [S_ST_SENDING]      = { "sending", "wird gesendet" },
    [S_ST_SENT]         = { "sent", "gesendet" },
    [S_ST_DELIVERED]    = { "delivered", "zugestellt" },
    [S_ST_FAILED]       = { "not sent", "nicht gesendet" },
    [S_TAP_TO_JOIN]     = { "Tap to join", "Tippen zum Verbinden" },
    [S_DELETE_CONTACT]  = { "Delete contact", "Kontakt löschen" },
    [S_DELETE_TITLE]    = { "Delete %s?", "%s löschen?" },
    [S_DELETE_TEXT]     = { "The chat and its keys are removed\nfrom this device. This cannot be undone.",
                            "Chat und Schlüssel werden von diesem\nGerät entfernt. Das ist endgültig." },
    [S_CANCEL]          = { "Cancel", "Abbrechen" },
    [S_DELETE]          = { "Delete", "Löschen" },
    [S_JOIN_CHECKING]   = { "Checking the link…", "Link wird geprüft…" },
    [S_JOIN_TITLE]      = { "Connect with\n%s?", "Mit %s\nverbinden?" },
    [S_JOIN_TEXT_INVITE]= { "This one-time link connects you\nwith exactly one contact.",
                            "Dieser Einmal-Link verbindet dich\nmit genau einem Kontakt." },
    [S_JOIN_TEXT_ADDRESS]={ "This is a contact address.\nThey confirm your request.",
                            "Das ist eine Kontaktadresse.\nDein Kontakt bestätigt die Anfrage." },
    [S_JOIN_SENT]       = { "Request sent. The chat appears\nwhen your contact confirms.",
                            "Anfrage gesendet. Der Chat erscheint,\nsobald dein Kontakt bestätigt." },
    [S_JOIN_FAILED]     = { "Joining failed", "Verbinden fehlgeschlagen" },
    [S_OK]              = { "OK", "OK" },
    [S_CHAT_EMPTY]      = { "No messages yet.\nSay hello.", "Noch keine Nachrichten.\nSag hallo." },
    [S_CHAT_WAITING]    = { "Waiting for your contact\nto confirm the connection.",
                            "Warte darauf, dass dein Kontakt\ndie Verbindung bestätigt." },
    [S_CANNOT_SEND]     = { "This contact cannot receive messages.",
                            "Dieser Kontakt kann keine Nachrichten empfangen." },
    /* settings */
    [S_SETTINGS]        = { "Settings", "Einstellungen" },
    [S_CAP_CONNECTION]  = { "CONNECTION", "VERBINDUNG" },
    [S_CAP_DEVICE]      = { "DEVICE", "GERÄT" },
    [S_WIFI]            = { "Wi-Fi", "WLAN" },
    [S_RELAYS]          = { "Relays", "Relays" },
    [S_RELAYS_SUB]      = { "%d of %d reachable", "%d von %d erreichbar" },
    [S_RELAYS_CHECKING] = { "Checking reachability…", "Erreichbarkeit wird geprüft…" },
    [S_DISPLAY_LANG]    = { "Display and language", "Anzeige und Sprache" },
    [S_DISPLAY_SUB]     = { "Brightness %d %%, English, %s", "Helligkeit %d %%, Deutsch, %s" },
    [S_STORAGE]         = { "Storage", "Speicher" },
    [S_STORAGE_SUB]     = { "SD card, %s free", "SD-Karte, %s frei" },
    [S_NO_SD]           = { "No SD card", "Keine SD-Karte" },
    [S_ABOUT]           = { "About", "Über" },
    [S_ABOUT_SUB]       = { "Version and licences", "Version und Lizenzen" },
    [S_WIFI_NONE]       = { "No network chosen", "Kein Netzwerk gewählt" },
    [S_WIFI_CONNECTED]  = { "Connected", "Verbunden" },
    [S_WIFI_NOT_CONNECTED] = { "Not connected", "Nicht verbunden" },
    [S_CAP_CURRENT]     = { "CURRENT NETWORK", "AKTUELLES NETZWERK" },
    [S_CAP_NETWORKS]    = { "OTHER NETWORKS", "WEITERE NETZWERKE" },
    [S_CAP_HOME_RELAY]  = { "HOME RELAY", "HAUPT-RELAY" },
    [S_CAP_OTHER_RELAYS]= { "OTHER RELAYS", "WEITERE RELAYS" },
    [S_RELAY_REACHABLE] = { "Reachable", "Erreichbar" },
    [S_RELAY_UNREACHABLE] = { "Not reachable", "Nicht erreichbar" },
    [S_RELAY_CHECKING]  = { "Checking…", "Wird geprüft…" },
    [S_RELAY_NOT_CHECKABLE] = { "Can't check", "Nicht prüfbar" },
    [S_RELAYS_NOT_CHECKABLE] = { "Can't check: Tor not ready", "Nicht prüfbar: Tor nicht bereit" },
    [S_RELAYS_NOTE]     = { "Your messages wait on the home relay.\nChoosing relays comes in a later update.",
                            "Deine Nachrichten warten auf dem Haupt-Relay.\nRelays wählen kommt mit einem späteren Update." },
    [S_BRIGHTNESS]      = { "Brightness", "Helligkeit" },
    [S_LANGUAGE]        = { "Language", "Sprache" },
    [S_TIME_ZONE]       = { "Time zone", "Zeitzone" },
    [S_SD_CARD]         = { "SD card", "SD-Karte" },
    [S_SD_SIZE]         = { "%s free of %s", "%s frei von %s" },
    [S_HISTORY_SIZE]    = { "Chat history", "Chatverlauf" },
    [S_HISTORY_SUB]     = { "%s, encrypted", "%s, verschlüsselt" },
    [S_CAP_FIRMWARE]    = { "FIRMWARE", "FIRMWARE" },
    [S_CAP_LICENCES]    = { "LICENCES", "LIZENZEN" },
    [S_VERSION]         = { "Version", "Version" },
    [S_BUILD]           = { "Build", "Build" },
    /* the core's info records */
    [S_INFO_FILE]       = { "File received: %s, %s. Files are not supported on this device yet.",
                            "Datei empfangen: %s, %s. Dateien gehen auf diesem Gerät noch nicht." },
    [S_INFO_CALL]       = { "Call not supported on this device",
                            "Anrufe gehen auf diesem Gerät nicht" },
    [S_INFO_GROUP]      = { "Group invitation from %s. Groups are not supported on this device yet.",
                            "Gruppeneinladung von %s. Gruppen gehen auf diesem Gerät noch nicht." },
    [S_INFO_RENEG]      = { "Encryption renegotiated", "Verschlüsselung neu ausgehandelt" },
    [S_INFO_RENEG_FAILED] = { "Encryption not renegotiated: no connection. Ask your contact to try again.",
                              "Verschlüsselung nicht neu ausgehandelt: keine Verbindung. Bitte deinen Kontakt, "
                              "es erneut zu versuchen." },
    [S_INFO_UNKNOWN]    = { "Notice of a newer firmware", "Hinweis einer neueren Firmware" },
};

static const char *const s_wday[UI_LANG_COUNT][7] = {
    { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" },
    { "So", "Mo", "Di", "Mi", "Do", "Fr", "Sa" },
};

static const char *const s_month[UI_LANG_COUNT][12] = {
    { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" },
    { "Jan.", "Feb.", "März", "Apr.", "Mai", "Juni", "Juli", "Aug.", "Sep.", "Okt.", "Nov.", "Dez." },
};

const char *ui_str(ui_str_t id)
{
    if ((unsigned)id >= S_COUNT) return "";
    const char *t = s_text[id][s_lang];
    return t ? t : (s_text[id][UI_LANG_EN] ? s_text[id][UI_LANG_EN] : "");
}

/* The core's link error texts (smp_short_link.c sl_err_str, smp_invite.c,
 * smp_tasks.c): fixed English strings the UI shows as they come */
static const char *const s_core[][2] = {
    { "Not a SimpleX short link", "Kein SimpleX-Kurzlink" },
    { "Group and channel links are not supported", "Gruppen- und Kanal-Links gehen noch nicht" },
    { "Link server unknown (no key hash)", "Link-Server unbekannt (ohne Schlüssel-Hash)" },
    { "Link data does not match the link", "Link-Daten passen nicht zum Link" },
    { "Link data malformed", "Link-Daten fehlerhaft" },
    { "Link data signature invalid", "Signatur der Link-Daten ungültig" },
    { "Link profile signature invalid", "Signatur des Link-Profils ungültig" },
    { "Link owners invalid", "Link-Besitzer ungültig" },
    { "Link points to a different address", "Link zeigt auf eine andere Adresse" },
    { "Link data of the wrong kind", "Link-Daten der falschen Art" },
    { "Link data too large", "Link-Daten zu groß" },
    { "Link error", "Link-Fehler" },
    { "Address needs a relay: not supported", "Adresse braucht ein Relay: geht noch nicht" },
    { "App too old for this device", "App zu alt für dieses Gerät" },
    { "Confirmation not sent", "Bestätigung nicht gesendet" },
    { "Contact request not sent", "Kontaktanfrage nicht gesendet" },
    { "Encryption version not supported", "Verschlüsselungsversion nicht unterstützt" },
    { "Invitation queue not supported", "Einladungs-Queue nicht unterstützt" },
    { "Keys not created", "Schlüssel nicht erzeugt" },
    { "Link already used or deleted", "Link schon benutzt oder gelöscht" },
    { "Link refused by its relay", "Das Relay des Links lehnt ab" },
    { "No link to join", "Kein Link zum Verbinden" },
    { "Only onion hosts: not supported", "Nur Onion-Hosts: geht noch nicht" },
    { "Our queue was not created", "Unsere Queue wurde nicht erstellt" },
    { "Out of memory", "Kein Speicher frei" },
    { "Relay of the address not reachable", "Relay der Adresse nicht erreichbar" },
    { "Relay of the link not reachable", "Relay des Links nicht erreichbar" },
    { "Request does not fit", "Anfrage zu groß" },
    { "Device busy, try again", "Gerät beschäftigt. Versuche es erneut." },
    { "Contact not created", "Kontakt nicht erstellt" },
};

const char *ui_core_text(const char *text)
{
    if (!text || s_lang == UI_LANG_EN) return text ? text : "";
    for (size_t i = 0; i < sizeof(s_core) / sizeof(s_core[0]); i++) {
        if (strcmp(text, s_core[i][0]) == 0) return s_core[i][1];
    }
    return text;
}

void ui_size_text(uint64_t bytes, char *out, size_t cap)
{
    static const char *const unit[] = { "B", "KB", "MB", "GB", "TB" };
    double v = (double)bytes;
    int u = 0;
    while (v >= 1024.0 && u < 4) {
        v /= 1024.0;
        u++;
    }
    if (u == 0) snprintf(out, cap, "%u B", (unsigned)bytes);
    else if (v < 10.0) snprintf(out, cap, "%.1f %s", v, unit[u]);
    else snprintf(out, cap, "%.0f %s", v, unit[u]);
    if (s_lang == UI_LANG_DE) {
        for (char *s = out; *s; s++) if (*s == '.') *s = ',';
    }
}

bool ui_info_text(uint8_t flags, const char *text, size_t len, char *out, size_t cap)
{
    if (!(flags & HISTORY_FLAG_INFO_REC) || !text || !out || cap == 0) return false;
    /* about 800 bytes: not on the LVGL task's stack */
    sg_info_t *info = heap_caps_malloc(sizeof(*info), MALLOC_CAP_SPIRAM);
    if (!info) return false;
    bool ok = sg_info_parse(text, len, info);
    if (ok) {
        switch (info->type) {
        case SG_INFO_FILE: {
            char size[24];
            ui_size_text(info->size, size, sizeof(size));
            int n = snprintf(out, cap, ui_str(S_INFO_FILE), info->name[0] ? info->name : "?", size);
            if (info->caption[0] && n > 0 && (size_t)n < cap - 2) {
                snprintf(&out[n], cap - (size_t)n, "\n%s", info->caption);
            }
            break;
        }
        case SG_INFO_CALL:
            snprintf(out, cap, "%s", ui_str(S_INFO_CALL));
            break;
        case SG_INFO_GROUP_INV:
            snprintf(out, cap, ui_str(S_INFO_GROUP), info->name);
            break;
        case SG_INFO_RENEGOTIATED:
            snprintf(out, cap, "%s", ui_str(S_INFO_RENEG));
            break;
        case SG_INFO_RENEG_FAILED:
            snprintf(out, cap, "%s", ui_str(S_INFO_RENEG_FAILED));
            break;
        default:
            snprintf(out, cap, "%s", ui_str(S_INFO_UNKNOWN));
            break;
        }
    }
    memset(info, 0, sizeof(*info));
    heap_caps_free(info);
    return ok;
}

ui_lang_t ui_lang(void)
{
    return s_lang;
}

const char *ui_weekday_short(int wday)
{
    return s_wday[s_lang][((wday % 7) + 7) % 7];
}

const char *ui_month_short(int mon)
{
    return s_month[s_lang][((mon % 12) + 12) % 12];
}

void ui_lang_set(ui_lang_t lang)
{
    if ((unsigned)lang >= UI_LANG_COUNT) return;
    s_lang = lang;
    nvs_handle_t h;
    if (nvs_open("p4ui", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "lang", (uint8_t)lang);
        nvs_commit(h);
        nvs_close(h);
    }
    ESP_LOGI(TAG, "language: %s", lang == UI_LANG_DE ? "de" : "en");
}

void ui_lang_load(void)
{
    nvs_handle_t h;
    uint8_t v = 0;
    if (nvs_open("p4ui", NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, "lang", &v) == ESP_OK && v < UI_LANG_COUNT) s_lang = (ui_lang_t)v;
        nvs_close(h);
    }
}
