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
    [S_SEG_CONTACTS]    = { "Contacts", "Kontakte" },
    [S_SEG_UNREAD]      = { "Unread", "Ungelesen" },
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
    [S_EMPTY_UNREAD]    = { "No unread messages.", "Keine ungelesenen Nachrichten." },
    /* menu */
    [S_YOUR_PROFILE]    = { "Your profile", "Dein Profil" },
    [S_TILE_LINK]       = { "One-time link", "Einmal-Link" },
    [S_TILE_SETTINGS]   = { "Settings", "Einstellungen" },
    [S_TILE_CHATS]      = { "Chats", "Chats" },
    [S_TILE_SCAN]       = { "Scan code", "Code scannen" },
    [S_GESTURE_HINT]    = { "Swipe down: search\nRight: scan code\nLeft: create link",
                            "Nach unten wischen: Suche\nRechts: Code scannen\nLinks: Link erstellen" },
    /* scan (no camera yet) */
    [S_SCAN_HINT]       = { "Hold the QR code inside the frame", "Halte den QR-Code in den Rahmen" },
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
    [S_INFO_FILE]       = { "%s: %s", "%s: %s" },       /* Phone 18: "File: name" (the chat list) */
    [S_INFO_CALL]       = { "Call not supported on this device",
                            "Anrufe gehen auf diesem Gerät nicht" },
    [S_INFO_GROUP]      = { "Group invitation from %s. Groups are not supported on this device yet.",
                            "Gruppeneinladung von %s. Gruppen gehen auf diesem Gerät noch nicht." },
    [S_INFO_RENEG]      = { "Encryption renegotiated", "Verschlüsselung neu ausgehandelt" },
    [S_INFO_RENEG_FAILED] = { "Encryption not renegotiated: no connection. Ask your contact to try again.",
                              "Verschlüsselung nicht neu ausgehandelt: keine Verbindung. Bitte deinen Kontakt, "
                              "es erneut zu versuchen." },
    [S_INFO_UNKNOWN]    = { "Notice of a newer firmware", "Hinweis einer neueren Firmware" },
    /* Phone 15: the calculator lock (setup, settings, change flow) */
    [S_LOCK_TITLE] = { "How should SimpleGo\nPhone open?",
        "Wie soll sich SimpleGo\nPhone öffnen?" },
    [S_LOCK_TEXT] = { "You can change this later in the settings.",
        "Du kannst das später in den Einstellungen ändern." },
    [S_LOCK_CALC] = { "As a calculator",
        "Als Rechner" },
    [S_LOCK_CALC_SUB] = { "It looks and works like a calculator. Your calculation and = open your chats.",
        "Es sieht aus und rechnet wie ein Taschenrechner. Deine Rechnung und = öffnen deine Chats." },
    [S_LOCK_NONE] = { "Without protection",
        "Ohne Schutz" },
    [S_LOCK_NONE_SUB] = { "Opens straight to the chats. Anyone holding it can read them.",
        "Öffnet direkt die Chats. Wer es in der Hand hat, kann sie lesen." },
    [S_CALC_CHOOSE] = { "Choose your calculation",
        "Wähle deine Rechnung" },
    [S_CALC_CHOOSE_TEXT] = { "A number, a sign, a number. Then =.\nSafest: 6 digits per number.",
        "Eine Zahl, ein Zeichen, eine Zahl. Dann =.\nAm sichersten: 6 Ziffern pro Zahl." },
    [S_CALC_CONFIRM] = { "Confirm it once more",
        "Noch einmal bestätigen" },
    [S_CALC_CONFIRM_TEXT] = { "The same calculation, then = again.",
        "Dieselbe Rechnung, dann wieder =." },
    [S_CALC_ERROR] = { "Error",
        "Fehler" },
    [S_ONE_MOMENT] = { "One moment",
        "Einen Moment" },
    [S_CC_TITLE] = { "Change calculator code",
        "Rechnercode ändern" },
    [S_CC_INTRO] = { "First confirm your current code.\nThen choose a new one.",
        "Zuerst bestätigst du deinen jetzigen Code.\nDann legst du einen neuen fest." },
    [S_CC_R1] = { "Enter your current code",
        "Jetzigen Code eingeben" },
    [S_CC_R1B] = { "In the calculator, then press =.",
        "Im Rechner, dann = drücken." },
    [S_CC_R2] = { "Choose a new calculation",
        "Neue Rechnung festlegen" },
    [S_CC_R2B] = { "Safest: 6 digits per number.",
        "Am sichersten 6 Ziffern pro Zahl." },
    [S_CC_OPEN] = { "Open calculator",
        "Rechner öffnen" },
    [S_DONE] = { "Done",
        "Fertig" },
    [S_CC_STEP] = { "STEP %d OF %d",
        "SCHRITT %d VON %d" },
    [S_CC_Y1] = { "Current code",
        "Jetziger Code" },
    [S_CC_Y2] = { "New code",
        "Neuer Code" },
    [S_CC_Y3] = { "Confirm code",
        "Code bestätigen" },
    [S_CC_H1] = { "Type your current code, then =",
        "Tippe deinen jetzigen Code und dann =" },
    [S_CC_H2] = { "Type your new calculation, then =",
        "Tippe deine neue Rechnung und dann =" },
    [S_CC_H3] = { "The same calculation again, then =",
        "Dieselbe Rechnung noch einmal und dann =" },
    [S_CC_HIDE] = { "Your new code is not shown.",
        "Dein neuer Code wird nicht angezeigt." },
    [S_CC_WRONG] = { "That is not your current code.\nPlease try again.",
        "Das ist nicht dein jetziger Code.\nBitte noch einmal." },
    [S_CC_SAME] = { "That is your current code.\nPlease choose a new one.",
        "Das ist dein jetziger Code.\nBitte wähle einen neuen." },
    [S_CC_TAKEN] = { "That calculation is already in use.\nPlease choose another one.",
        "Diese Rechnung wird schon verwendet.\nBitte wähle eine andere." },
    [S_CC_BAD] = { "The codes do not match.\nPlease try again.",
        "Die Codes stimmen nicht überein.\nBitte noch einmal." },
    [S_CC_INVALID] = { "Please enter a calculation: number, sign, number.",
        "Bitte eine Rechnung: Zahl, Zeichen, Zahl." },
    [S_CC_FAILED] = { "That did not work. Please try again.",
        "Das hat nicht geklappt. Bitte noch einmal." },
    [S_CC_SET] = { "Set",
        "Festgelegt" },
    [S_CC_OK] = { "Confirmed",
        "Bestätigt" },
    [S_CC_STRENGTH] = { "Strength",
        "Stärke" },
    [S_CC_WEAK] = { "Weak",
        "Schwach" },
    [S_CC_MID] = { "Medium",
        "Mittel" },
    [S_CC_STRONG] = { "Strong",
        "Stark" },
    [S_CC_WT] = { "Your code is short",
        "Dein Code ist kurz" },
    [S_CC_WP] = { "Short codes are easier to guess.\nSafest are 6 digits per number.",
        "Kurze Codes sind leichter zu erraten.\nAm sichersten sind 6 Ziffern pro Zahl." },
    [S_CC_WA] = { "Choose a longer code",
        "Längeren Code wählen" },
    [S_CC_WB] = { "Use this code anyway",
        "Trotzdem diesen Code verwenden" },
    [S_CC_D1] = { "New code set",
        "Neuer Code festgelegt" },
    [S_CC_D2] = { "The old code no longer works.\nYour new calculation opens your chats.",
        "Der alte Code gilt nicht mehr.\nDeine neue Rechnung öffnet deine Chats." },
    [S_CAP_PRIVACY] = { "PRIVACY",
        "PRIVATSPHÄRE" },
    [S_CALCULATOR] = { "Calculator",
        "Rechner" },
    [S_PRIV_OFF] = { "Off: opens straight to the chats",
        "Aus: öffnet direkt die Chats" },
    [S_PRIV_ON] = { "Opens as a calculator, locks after %s",
        "Öffnet als Rechner, sperrt nach %s" },
    [S_AFTER_NOW] = { "15 seconds",
        "15 Sekunden" },
    [S_AFTER_1] = { "1 minute",
        "1 Minute" },
    [S_AFTER_5] = { "5 minutes",
        "5 Minuten" },
    [S_AFTER_15] = { "15 minutes",
        "15 Minuten" },
    [S_OPEN_AS_CALC] = { "Open as a calculator",
        "Als Rechner öffnen" },
    [S_OPEN_AS_CALC_SUB] = { "SimpleGo Phone opens and locks as a calculator",
        "SimpleGo Phone öffnet und sperrt sich als Rechner" },
    [S_CHANGE_CALC] = { "Change calculation",
        "Rechnung ändern" },
    [S_CHANGE_CALC_SUB] = { "Your current one first, then a new one",
        "Erst die jetzige, dann eine neue" },
    [S_CAP_AUTOLOCK] = { "LOCK AUTOMATICALLY",
        "AUTOMATISCH SPERREN" },
    [S_NOW] = { "Now",
        "Sofort" },
    [S_MIN_1] = { "1 min",
        "1 Min." },
    [S_MIN_5] = { "5 min",
        "5 Min." },
    [S_MIN_15] = { "15 min",
        "15 Min." },
    [S_LOCK_NOTE] = { "A wrong calculation just shows its result.\nNothing is counted, nothing gives the calculator away.",
        "Eine falsche Rechnung zeigt nur ihr Ergebnis.\nNichts wird gezählt, nichts verrät den Rechner." },
    [S_LOCK_NOW] = { "Lock now",
        "Jetzt sperren" },
    [S_CALC_ON_DONE] = { "SimpleGo Phone now opens as a calculator.",
        "SimpleGo Phone öffnet sich jetzt als Rechner." },
    [S_OFF_TITLE] = { "Switch the calculator off?",
        "Rechner ausschalten?" },
    [S_OFF_TEXT] = { "SimpleGo Phone then opens straight to the chats. Anyone holding it can read them.",
        "SimpleGo Phone öffnet dann direkt die Chats. Wer es in der Hand hat, kann sie lesen." },
    [S_OFF_TEXT_EMG] = { "SimpleGo Phone then opens straight to the chats. Your emergency profile: keep it for when the calculator is on again, or erase it.",
        "SimpleGo Phone öffnet dann direkt die Chats. Dein Notfall-Profil: behalte es für später, wenn der Rechner wieder an ist, oder lösche es." },
    [S_OFF] = { "Switch off",
        "Ausschalten" },
    [S_OFF_KEEP] = { "Switch off, keep it",
        "Ausschalten, behalten" },
    [S_OFF_ERASE] = { "Switch off, erase it",
        "Ausschalten, löschen" },
    [S_CALC_OFF_DONE] = { "The calculator is off.",
        "Der Rechner ist aus." },
    /* the emergency calculation */
    [S_EMERGENCY] = { "Emergency calculation",
        "Notfall-Rechnung" },
    [S_NOT_SET] = { "Not set",
        "Nicht festgelegt" },
    [S_EMG_KEEP_SHORT] = { "Keeps your profile closed",
        "Hält dein Profil geschlossen" },
    [S_EMG_ERASE_SHORT] = { "Erases your profile",
        "Löscht dein Profil" },
    [S_EMG_INTRO] = { "A second calculation for when someone makes you unlock.\nIt opens a different profile instead of yours.",
        "Eine zweite Rechnung für den Fall, dass dich jemand zum Entsperren zwingt.\nSie öffnet ein anderes Profil statt deines." },
    [S_EMG_R1] = { "A second profile",
        "Ein zweites Profil" },
    [S_EMG_R1S] = { "Its own contacts, chats and vault. It looks exactly like the normal one.",
        "Eigene Kontakte, Chats und Tresor. Es sieht genauso aus wie das normale." },
    [S_EMG_R2] = { "Your real profile is not opened",
        "Dein echtes Profil wird nicht geöffnet" },
    [S_EMG_R2S] = { "You choose whether it only stays closed or is erased.",
        "Du wählst, ob es nur geschlossen bleibt oder gelöscht wird." },
    [S_EMG_R3] = { "Fill it before you need it",
        "Fülle es, bevor du es brauchst" },
    [S_EMG_R3S] = { "Lock the device and enter the emergency calculation to add contacts and notes.",
        "Sperre das Gerät und gib die Notfall-Rechnung ein, um Kontakte und Notizen hinzuzufügen." },
    [S_EMG_SET] = { "Set emergency calculation",
        "Notfall-Rechnung festlegen" },
    [S_EMG_CHOOSE] = { "Choose an emergency calculation",
        "Wähle eine Notfall-Rechnung" },
    [S_EMG_CHOOSE_TEXT] = { "Different from your normal one.\nEasy to remember under stress.",
        "Anders als deine normale.\nLeicht zu merken, auch unter Stress." },
    [S_EMG_MODE_TITLE] = { "When the emergency\ncalculation is entered",
        "Wenn die Notfall-\nRechnung eingegeben wird" },
    [S_EMG_MODE_TEXT] = { "The second profile opens in both cases.\nWhat happens to your real profile?",
        "Das zweite Profil öffnet sich in beiden Fällen.\nWas passiert mit deinem echten Profil?" },
    [S_EMG_KEEP] = { "Keep it closed",
        "Geschlossen halten" },
    [S_EMG_KEEP_SUB] = { "Everything is back with your normal calculation.",
        "Mit deiner normalen Rechnung ist alles wieder da." },
    [S_EMG_ERASE] = { "Erase it",
        "Löschen" },
    [S_EMG_ERASE_SUB] = { "Keys, chats and vault are destroyed. This cannot be undone.",
        "Schlüssel, Chats und Tresor werden zerstört. Das lässt sich nicht rückgängig machen." },
    [S_SAVE] = { "Save",
        "Speichern" },
    [S_EMG_SAVED] = { "Emergency calculation set.",
        "Notfall-Rechnung festgelegt." },
    /* the vault */
    [S_VAULT] = { "Vault",
        "Tresor" },
    [S_VAULT_HEAD] = { "Only on this device",
        "Nur auf diesem Gerät" },
    [S_VAULT_HEAD_SUB] = { "Encrypted with your code,\nnever sent anywhere.",
        "Mit deinem Code verschlüsselt,\nwird nirgendwohin gesendet." },
    [S_VAULT_HEAD_SUB_OFF] = { "Encrypted on this device,\nnever sent anywhere.",
        "Auf diesem Gerät verschlüsselt,\nwird nirgendwohin gesendet." },
    [S_NOTES_1] = { "1 NOTE",
        "1 NOTIZ" },
    [S_NOTES_N] = { "%d NOTES",
        "%d NOTIZEN" },
    [S_NO_NOTES] = { "No notes yet.",
        "Noch keine Notizen." },
    [S_NEW_NOTE] = { "New note",
        "Neue Notiz" },
    [S_NOTE_EDITED] = { "Edited %s, %s",
        "Bearbeitet %s, %s" },
    [S_DELETE_NOTE] = { "Delete note",
        "Notiz löschen" },
    [S_DEL_NOTE_TITLE] = { "Delete this note?",
        "Diese Notiz löschen?" },
    [S_DEL_NOTE_TEXT] = { "It is erased from this device.\nThis cannot be undone.",
        "Sie wird von diesem Gerät gelöscht.\nDas lässt sich nicht rückgängig machen." },
    [S_NOTE_TITLE_HINT] = { "Title",
        "Titel" },
    [S_NOTE_TEXT_HINT] = { "Your note",
        "Deine Notiz" },
    [S_RETURN] = { "Return",
        "Neue Zeile" },
    [S_EDIT_NOTE] = { "Edit note",
        "Notiz bearbeiten" },
    [S_NOTE_FAILED] = { "The note could not be saved.",
        "Die Notiz konnte nicht gespeichert werden." },
    [S_VAULT_SD_TITLE] = { "The vault needs\nthe SD card",
        "Der Tresor braucht\ndie SD-Karte" },
    [S_VAULT_SD_TEXT] = { "Insert the SD card to keep notes\non this device.",
        "Setz die SD-Karte ein, um Notizen\nauf diesem Gerät zu speichern." },
    [S_GESTURE_HINT_CALC] = { "Swipe down: search\nRight: scan code\nLeft: create link\nDouble tap: calculator",
        "Nach unten wischen: Suche\nRechts: Code scannen\nLinks: Link erstellen\nDoppeltippen: Rechner" },
    [S_COL_GOLD]        = { "Gold", "Gold" },
    [S_COL_AMBER]       = { "Amber", "Bernstein" },
    [S_COL_CORAL]       = { "Coral", "Koralle" },
    [S_COL_ROSE]        = { "Rose", "Rosé" },
    [S_COL_VIOLET]      = { "Violet", "Violett" },
    [S_COL_BLUE]        = { "Blue", "Blau" },
    [S_COL_TEAL]        = { "Teal", "Petrol" },
    [S_COL_GREEN]       = { "Green", "Grün" },
    [S_COL_SILVER]      = { "Silver", "Silber" },
    [S_COLOUR_TITLE]    = { "Pick your colour", "Wähle deine Farbe" },
    [S_COLOUR_TEXT]     = { "Gold is the SimpleGo colour.\nYou can change it any time in Settings.",
                            "Gold ist die Farbe von SimpleGo.\nDu kannst sie jederzeit in den\nEinstellungen ändern." },
    [S_APPEARANCE]      = { "Appearance", "Darstellung" },
    [S_APPEARANCE_SUB]  = { "%s, %s", "%s, %s" },
    [S_CAP_ACCENT]      = { "ACCENT COLOUR", "AKZENTFARBE" },
    [S_ACCENT_NOTE]     = { "Used everywhere: GO, buttons, your messages, icons.",
                            "Überall: GO, Schaltflächen, deine Nachrichten, Symbole." },
    [S_CAP_IN_CONV]     = { "IN A CONVERSATION", "IM CHAT" },
    [S_CAP_SORT]        = { "CONTACTS SORTED BY", "KONTAKTE SORTIERT NACH" },
    [S_SORT_LAST]       = { "Last message", "Letzter Nachricht" },
    [S_SORT_NAME]       = { "Name (A-Z)", "Name (A-Z)" },
    [S_GO_IN_DOCK]      = { "GO in the dock", "GO im Dock" },
    [S_GO_IN_FIELD]     = { "GO in the field", "GO im Feld" },
    [S_TILE_GALLERY]    = { "Gallery", "Galerie" },
    [S_TILE_CAMERA]     = { "Camera", "Kamera" },
    [S_TILE_FILE]       = { "File", "Datei" },
    [S_NOTE_VOICE]      = { "Voice messages come later", "Sprachnachrichten kommen später" },
    [S_NOTE_FILES]      = { "Comes with file transfer", "Kommt mit der Dateiübertragung" },
    [S_NOTE_CAMERA]     = { "Camera not available yet", "Kamera noch nicht verfügbar" },
    [S_LINK_SENT_SUB]   = { "Invitation for a new contact", "Einladung für einen neuen Kontakt" },
    [S_EMO_RECENT]      = { "RECENT", "ZULETZT" },
    [S_EMO_SMILEYS]     = { "SMILEYS AND EMOTION", "SMILEYS UND GEFÜHLE" },
    [S_EMO_PEOPLE]      = { "PEOPLE AND BODY", "MENSCHEN UND KÖRPER" },
    [S_EMO_SYMBOLS]     = { "SYMBOLS", "SYMBOLE" },
    [S_EMO_OBJECTS]     = { "OBJECTS AND TRAVEL", "OBJEKTE UND REISEN" },
    [S_EMO_ANIMALS]     = { "ANIMALS AND NATURE", "TIERE UND NATUR" },
    [S_EMO_FOOD]        = { "FOOD AND DRINK", "ESSEN UND TRINKEN" },
    [S_EMO_ACTIVITIES]  = { "ACTIVITIES", "AKTIVITÄTEN" },
    [S_EMO_FLAGS]       = { "FLAGS", "FLAGGEN" },
    [S_BACKGROUNDS]     = { "Backgrounds", "Hintergründe" },
    [S_BG_SUB_SAME]     = { "%s in dock and chats", "%s in Dock und Chats" },
    [S_BG_SUB_TWO]      = { "Dock: %s, chats: %s", "Dock: %s, Chats: %s" },
    [S_CAP_DOCK]        = { "DOCK", "DOCK" },
    [S_CAP_CHATS]       = { "CHATS", "CHATS" },
    [S_CAP_METEORS]     = { "SHOOTING STARS", "STERNSCHNUPPEN" },
    [S_BG_STARS]        = { "Starry sky", "Sternenhimmel" },
    [S_BG_AURORA]       = { "Aurora", "Polarlicht" },
    [S_BG_DUST]         = { "Gold dust", "Goldstaub" },
    [S_BG_OFF]          = { "Off", "Aus" },
    [S_STRENGTH]        = { "Strength", "Stärke" },
    [S_SUBTLE]          = { "Subtle", "Dezent" },
    [S_MEDIUM]          = { "Medium", "Mittel" },
    [S_FULL]            = { "Full", "Voll" },
    [S_SHOW_METEORS]    = { "Show shooting stars", "Sternschnuppen zeigen" },
    [S_HOW_OFTEN]       = { "How often", "Wie oft" },
    [S_RARE]            = { "Rare", "Selten" },
    [S_SOMETIMES]       = { "Sometimes", "Manchmal" },
    [S_OFTEN]           = { "Often", "Oft" },
    [S_COLOUR]          = { "Colour", "Farbe" },
    [S_WHITE]           = { "White", "Weiß" },
    [S_BOTH]            = { "Both", "Beides" },
    [S_TYPING]          = { "Typing", "Tippen" },
    [S_TYPING_SUB]      = { "Gestures and shortcuts", "Gesten und Abkürzungen" },
    [S_KB_TAP]          = { "Tap a key", "Taste antippen" },
    [S_KB_TAP_SUB]      = { "The letter.", "Der Buchstabe." },
    [S_KB_UP]           = { "Slide up on a key", "Auf der Taste nach oben wischen" },
    [S_KB_UP_SUB]       = { "The capital letter. No Shift needed.", "Der Großbuchstabe. Ohne Shift." },
    [S_KB_DOWN]         = { "Slide down on a key", "Auf der Taste nach unten wischen" },
    [S_KB_DOWN_SUB]     = { "The small grey character: digits, @, € and more.",
                            "Das kleine graue Zeichen: Ziffern, @, € und mehr." },
    [S_KB_HOLD]         = { "Hold a key", "Taste gedrückt halten" },
    [S_KB_HOLD_SUB]     = { "Umlauts and accents. Slide to one, let go.",
                            "Umlaute und Akzente. Hingleiten, loslassen." },
    [S_KB_SPACE]        = { "Slide on the space bar", "Über die Leertaste gleiten" },
    [S_KB_SPACE_SUB]    = { "Moves the cursor left and right.", "Der Cursor wandert nach links und rechts." },
    [S_KB_WORDS]        = { "Slide left from delete", "Von der Löschtaste nach links ziehen" },
    [S_KB_WORDS_SUB]    = { "Deletes whole words.", "Löscht ganze Wörter." },
    [S_KB_CAPS]         = { "Tap Shift twice", "Shift zweimal antippen" },
    [S_KB_CAPS_SUB]     = { "Capitals until you tap it again.", "Großbuchstaben, bis du Shift wieder antippst." },
    [S_KB_STOP]         = { "Tap space twice", "Leertaste zweimal antippen" },
    [S_KB_STOP_SUB]     = { "Full stop and a space.", "Punkt und Leerzeichen." },
    [S_KB_SMILEY]       = { "Tap the smiley in the field", "Smiley im Feld antippen" },
    [S_KB_SMILEY_SUB]   = { "Emojis, also without text. Or hold GO while you type.",
                            "Emojis, auch ohne Text. Oder GO beim Tippen halten." },
    [S_AREA_PHOTOS]     = { "Photos", "Fotos" },
    [S_AREA_NOTES]      = { "Notes", "Notizen" },
    [S_AREA_FILES]      = { "Files", "Dateien" },
    [S_AREA_VOICE]      = { "Voice messages", "Sprachnachrichten" },
    [S_FILE_IN_VAULT]   = { "In the vault: %s", "Im Tresor: %s" },
    [S_FILE_LOAD]       = { "Load", "Laden" },
    [S_FILE_LOAD_SIZE]  = { "Load · %s", "Laden · %s" },
    [S_FILE_OF]         = { "%s of %s", "%s von %s" },
    [S_FILE_LOADING]    = { "Loading · %s of %s", "Lädt · %s von %s" },
    [S_FILE_ARRIVING]   = { "Arriving", "Kommt an" },
    [S_FILE_QUEUED]     = { "Waiting to load", "Wartet aufs Laden" },
    [S_FILE_NO_CARD]    = { "Insert an SD card to keep files", "Für Dateien eine SD-Karte einlegen" },
    [S_FILE_TOO_LARGE]  = { "Too large to show here", "Zu groß, um es hier zu zeigen" },
    [S_FILE_GONE]       = { "No longer on the server", "Nicht mehr auf dem Server" },
    [S_FILE_FAILED]     = { "Not loaded. Tap to try again.", "Nicht geladen. Tippe für einen neuen Versuch." },
    [S_FILE_REMOVED]    = { "Deleted from this chat", "Aus diesem Chat gelöscht" },
    [S_FILE_PICTURE]    = { "Picture", "Bild" },
    [S_FILE_VOICE]      = { "Voice message", "Sprachnachricht" },
    [S_FILE_FILE]       = { "File", "Datei" },
    [S_FILE_VIDEO]      = { "Video", "Video" },
    /* Phone 18 addendum: English as drawn, German as given (2026-12-09) */
    [S_US_ATTENTION]    = { "ATTENTION", "ACHTUNG" },
    [S_US_TITLE]        = { "Unknown file server", "Unbekannter Dateiserver" },
    [S_US_LIES_PIC]     = { "%s picture lies on a file server you have never used.",
                            "%s Bild liegt auf einem Dateiserver, den du noch nie genutzt hast." },
    [S_US_LIES_FILE]    = { "%s file lies on a file server you have never used.",
                            "%s Datei liegt auf einem Dateiserver, den du noch nie genutzt hast." },
    [S_US_LIES_VOICE]   = { "%s voice message lies on a file server you have never used.",
                            "%s Sprachnachricht liegt auf einem Dateiserver, den du noch nie genutzt hast." },
    [S_US_SEES]         = { "Without Tor, this server sees your device's address and when you load.",
                            "Ohne Tor sieht dieser Server die Adresse deines Geräts und wann du lädst." },
    [S_US_CANNOT_PIC]   = { "It cannot see the picture: the file stays end-to-end encrypted.",
                            "Das Bild selbst sieht er nicht: Die Datei bleibt Ende-zu-Ende-verschlüsselt." },
    [S_US_CANNOT_FILE]  = { "It cannot see the file: it stays end-to-end encrypted.",
                            "Die Datei selbst sieht er nicht: Sie bleibt Ende-zu-Ende-verschlüsselt." },
    [S_US_CANNOT_VOICE] = { "It cannot hear the voice message: the file stays end-to-end encrypted.",
                            "Die Sprachnachricht selbst hört er nicht: Die Datei bleibt Ende-zu-Ende-verschlüsselt." },
    [S_US_CHIP_PIC]     = { "Picture from %s · %s", "Bild von %s · %s" },
    [S_US_CHIP_FILE]    = { "File from %s · %s", "Datei von %s · %s" },
    [S_US_CHIP_VOICE]   = { "Voice message from %s · %s", "Sprachnachricht von %s · %s" },
    [S_US_ALWAYS]       = { "Always load from this server", "Von diesem Server immer laden" },
    [S_US_ALWAYS_N]     = { "Always load from these servers", "Von diesen Servern immer laden" },
    [S_US_ALWAYS_SUB]   = { "Remembered, you will not be asked again", "Wird gemerkt, du wirst nicht mehr gefragt" },
    [S_US_HOSTS_MORE]   = { "%s and %d more servers", "%s und %d weitere Server" },
    [S_US_ONCE]         = { "Load this time only", "Nur dieses Mal laden" },
    [S_US_NOT_NOW]      = { "Not now", "Jetzt nicht" },
    [S_USI_TITLE]       = { "About file servers", "Über Dateiserver" },
    [S_USI_WHAT]        = { "What is a file server?", "Was ist ein Dateiserver?" },
    [S_USI_WHAT_TEXT]   = { "Pictures, files and voice messages do not travel inside the message. The sender puts them, "
                            "encrypted, on a file server; your phone fetches them from there. The sender chooses the "
                            "server, not you.",
                            "Bilder, Dateien und Sprachnachrichten reisen nicht in der Nachricht selbst. Der Absender "
                            "legt sie verschlüsselt auf einen Dateiserver, dein Phone holt sie dort ab. Den Server "
                            "wählt der Absender, nicht du." },
    [S_USI_SEES]        = { "What the server sees", "Was der Server sieht" },
    [S_USI_SEES_1]      = { "The picture or file itself: never. It is end-to-end encrypted.",
                            "Das Bild oder die Datei selbst nie, sie ist Ende-zu-Ende-verschlüsselt." },
    [S_USI_SEES_2]      = { "Who you are, your contacts, your messages.",
                            "Wer du bist, deine Kontakte, deine Nachrichten: nein." },
    [S_USI_SEES_3]      = { "Without Tor: your device's address (and so roughly where you are) and when you load.",
                            "Ohne Tor: die Adresse deines Geräts (und damit ungefähr, wo du bist) und wann du lädst." },
    [S_USI_SEES_4]      = { "The size of the file and how many parts it has.",
                            "Die Größe der Datei und aus wie vielen Teilen sie besteht." },
    [S_USI_RISK]        = { "The risk", "Das Risiko" },
    [S_USI_RISK_TEXT]   = { "Anyone who can send you a file can run their own file server. If you load from it without "
                            "Tor, they learn your address at that moment. This is how a stranger could try to find out "
                            "where you are.",
                            "Wer dir eine Datei schicken kann, kann auch einen eigenen Dateiserver betreiben. Lädst du "
                            "ohne Tor von dort, erfährt er in diesem Moment deine Adresse. So könnte ein Fremder "
                            "versuchen herauszufinden, wo du bist." },
    [S_USI_CHOICES]     = { "Your three choices", "Deine drei Möglichkeiten" },
    [S_USI_ALWAYS_B]    = { "Always load from this server:", "Von diesem Server immer laden:" },
    [S_USI_ALWAYS_T]    = { " remembered for this profile. Every later file from it loads at once and shows your "
                            "address to it each time.",
                            " für dieses Profil gemerkt; jede weitere Datei von dort lädt sofort und zeigt ihm jedes "
                            "Mal deine Adresse." },
    [S_USI_ONCE_B]      = { "Load this time only:", "Nur dieses Mal laden:" },
    [S_USI_ONCE_T]      = { " this one file. The next file from this server asks again.",
                            " nur diese eine Datei; bei der nächsten wird wieder gefragt." },
    [S_USI_NOT_NOW_B]   = { "Not now:", "Jetzt nicht:" },
    [S_USI_NOT_NOW_T]   = { " nothing is loaded and the server learns nothing. The small preview stays, it came inside "
                            "the message.",
                            " nichts wird geladen, der Server erfährt nichts; die kleine Vorschau bleibt, sie kam in "
                            "der Nachricht mit." },
    [S_USI_PRACTICE]    = { "Good practice", "Gute Praxis" },
    [S_USI_PRACTICE_1]  = { "Trust a server only when you trust the contact who uses it.",
                            "Vertraue einem Server nur, wenn du dem Kontakt vertraust, der ihn nutzt." },
    [S_USI_PRACTICE_2]  = { "With Tor on, the server never sees your address; the phone then does not ask.",
                            "Mit Tor sieht der Server deine Adresse nie; dann fragt das Phone gar nicht." },
    [S_USI_PRACTICE_3]  = { "Unexpected file from someone new: choose Not now and ask them first.",
                            "Unerwartete Datei von jemand Neuem: Jetzt nicht wählen und erst nachfragen." },
    [S_USI_PRACTICE_4]  = { "Remove trusted servers in Settings > Relays.",
                            "Vertrauenswürdige Server entfernst du unter Einstellungen > Relays." },
    [S_N_PHOTOS_1]      = { "1 photo", "1 Foto" },
    [S_N_PHOTOS]        = { "%d photos", "%d Fotos" },
    [S_N_NOTES_1]       = { "1 note", "1 Notiz" },
    [S_N_NOTES]         = { "%d notes", "%d Notizen" },
    [S_N_FILES_1]       = { "1 file", "1 Datei" },
    [S_N_FILES]         = { "%d files", "%d Dateien" },
    [S_N_VOICE_1]       = { "1 message", "1 Nachricht" },
    [S_N_VOICE]         = { "%d messages", "%d Nachrichten" },
    [S_N_ITEMS_1]       = { "1 item", "1 Eintrag" },
    [S_N_ITEMS]         = { "%d items", "%d Einträge" },
    [S_N_VIDEOS_1]      = { "1 video", "1 Video" },
    [S_N_VIDEOS]        = { "%d videos", "%d Videos" },
    [S_AREA_VIDEOS]     = { "Videos", "Videos" },
    [S_AREA_DOCUMENTS]  = { "Documents", "Dokumente" },
    [S_AREA_AUDIO]      = { "Audio", "Audio" },
    [S_AUDIO_LATER]     = { "Audio playback comes later", "Audio abspielen kommt später" },
    [S_FREE_SLOT]       = { "Free slot", "Freier Platz" },
    [S_N_DOCS_1]        = { "1 document", "1 Dokument" },
    [S_N_DOCS]          = { "%d documents", "%d Dokumente" },
    [S_VIDEO_LATER]     = { "Video playback comes later", "Videos abspielen kommt später" },
    [S_VIEW_GRID]       = { "Show as grid", "Als Raster zeigen" },
    [S_VIEW_LIST]       = { "Show as list", "Als Liste zeigen" },
    [S_MF_LOCATION]     = { "Location", "Standort" },
    [S_MF_TAKEN]        = { "Taken", "Aufgenommen" },
    [S_MF_CREATED]      = { "Created", "Erstellt" },
    [S_MF_MODIFIED]     = { "Modified", "Geändert" },
    [S_MF_MAKE]         = { "Make", "Hersteller" },
    [S_MF_MODEL]        = { "Camera", "Kamera" },
    [S_MF_SERIAL]       = { "Serial number", "Seriennummer" },
    [S_MF_LENS]         = { "Lens", "Objektiv" },
    [S_MF_SOFTWARE]     = { "Software", "Software" },
    [S_MF_AUTHOR]       = { "Author", "Autor" },
    [S_MF_LAST_BY]      = { "Last edited by", "Zuletzt bearbeitet von" },
    [S_MF_COMPANY]      = { "Company", "Firma" },
    [S_MF_MANAGER]      = { "Manager", "Vorgesetzte" },
    [S_MF_REVIEWER]     = { "Comments, changes by", "Kommentare, Änderungen von" },
    [S_MF_COPYRIGHT]    = { "Copyright", "Urheberrecht" },
    [S_MF_TITLE]        = { "Title", "Titel" },
    [S_MF_SUBJECT]      = { "Subject", "Thema" },
    [S_MF_KEYWORDS]     = { "Keywords", "Stichwörter" },
    [S_MF_COMMENT]      = { "Comment", "Kommentar" },
    [S_MF_THUMBNAIL]    = { "Embedded preview", "Eingebettete Vorschau" },
    [S_MF_XMP]          = { "XMP data", "XMP-Daten" },
    [S_MF_IPTC]         = { "IPTC data", "IPTC-Daten" },
    [S_MF_MAKERNOTE]    = { "Maker data", "Herstellerdaten" },
    [S_MF_TEXT]         = { "Other details", "Weitere Angaben" },
    [S_MF_ORIENTATION]  = { "Orientation", "Ausrichtung" },
    [S_META_PRESENT]    = { "present", "vorhanden" },
    [S_META_MORE]       = { "More details", "Weitere Angaben" },
    [S_CAP_META]        = { "Metadata in this file", "Metadaten in dieser Datei" },
    [S_META_REMOVE]     = { "Remove metadata", "Metadaten entfernen" },
    [S_META_REMOVE_NOTE] = { "Removing writes a clean copy in place: the content stays exactly the same, only these "
                             "details go.",
                             "Entfernen schreibt an derselben Stelle eine saubere Kopie: Der Inhalt bleibt genau "
                             "gleich, nur diese Angaben verschwinden." },
    [S_META_NOT_POSSIBLE] = { "Removing is not possible for this type yet",
                              "Entfernen ist für diesen Typ noch nicht möglich" },
    [S_META_UNREADABLE] = { "This type cannot be read yet", "Dieser Typ kann noch nicht gelesen werden" },
    [S_META_NONE]       = { "Nothing identifying found", "Nichts Identifizierendes gefunden" },
    [S_META_READING]    = { "Reading the file …", "Datei wird gelesen …" },
    [S_META_DONE]       = { "Metadata removed", "Metadaten entfernt" },
    [S_META_NOTHING]    = { "There was nothing to remove", "Es gab nichts zu entfernen" },
    [S_META_FAILED]     = { "Removing failed: the file is unchanged",
                            "Entfernen fehlgeschlagen: Die Datei ist unverändert" },
    [S_OR_UPRIGHT]      = { "Upright (kept)", "Aufrecht (bleibt)" },
    [S_OR_TURNED]       = { "Turned (kept)", "Gedreht (bleibt)" },
    [S_LOC_CARD_1]      = { "1 photo shows where it was taken", "1 Foto zeigt, wo es aufgenommen wurde" },
    [S_LOC_CARD]        = { "%d photos show where they were taken", "%d Fotos zeigen, wo sie aufgenommen wurden" },
    [S_LOC_CARD_SUB]    = { "Tap to see them and remove the location.",
                            "Tippe, um sie zu sehen und den Ort zu entfernen." },
    [S_LEG_CLEAN]       = { "clean", "sauber" },
    [S_LEG_META]        = { "metadata", "Metadaten" },
    [S_LEG_LOC]         = { "location", "Ort" },
    [S_LOCATED_TITLE]   = { "With a location", "Mit Ortsangabe" },
    [S_SELECT_ALL]      = { "Select all", "Alle auswählen" },
    [S_CLEAN]           = { "Clean", "Bereinigen" },
    [S_CLEAN_PROGRESS]  = { "Cleaning %d of %d …", "Bereinige %d von %d …" },
    [S_CLEAN_SUM_DONE]  = { "%d cleaned", "%d bereinigt" },
    [S_CLEAN_SUM_NOTHING] = { "%d had nothing", "%d ohne Angaben" },
    [S_CLEAN_SUM_NOT]   = { "%d not possible", "%d nicht möglich" },
    [S_CLEAN_SUM_FAILED] = { "%d failed", "%d fehlgeschlagen" },
    [S_DOC_LATER]       = { "Opening documents comes later", "Dokumente öffnen kommt später" },
    [S_SET_AUTO_CLEAN]  = { "Remove metadata from received files", "Metadaten von empfangenen Dateien entfernen" },
    [S_SET_AUTO_CLEAN_SUB] = { "Location, camera, author and dates go as a file is stored.",
                               "Ort, Kamera, Autor und Daten verschwinden, sobald eine Datei gespeichert wird." },
    [S_TTL_FROM]        = { "From a disappearing message", "Aus einer verschwindenden Nachricht" },
    [S_CAP_RECENT]      = { "RECENTLY ADDED", "ZULETZT HINZUGEFÜGT" },
    [S_CAP_CONTACTS]    = { "FROM CONTACTS", "VON KONTAKTEN" },
    [S_CAP_MY_FOLDERS]  = { "MY FOLDERS", "MEINE ORDNER" },
    [S_CAP_FOLDERS]     = { "FOLDERS", "ORDNER" },
    [S_CAP_LOOSE]       = { "NOT IN A FOLDER · %d", "OHNE ORDNER · %d" },
    [S_CAP_TODAY]       = { "TODAY", "HEUTE" },
    [S_CAP_YESTERDAY]   = { "YESTERDAY", "GESTERN" },
    [S_CAP_WEEK]        = { "LAST WEEK", "LETZTE WOCHE" },
    [S_CAP_EARLIER]     = { "EARLIER", "FRÜHER" },
    [S_SELECT]          = { "Select", "Auswählen" },
    [S_NEW_FOLDER]      = { "New folder", "Neuer Ordner" },
    [S_ALL]             = { "All", "Alle" },
    [S_N_SELECTED]      = { "%d selected", "%d ausgewählt" },
    [S_MOVE]            = { "Move", "Verschieben" },
    [S_COPY]            = { "Copy", "Kopieren" },
    [S_RENAME]          = { "Rename", "Umbenennen" },
    [S_FROM_CHAT]       = { "%s · from the chat", "%s · aus dem Chat" },
    [S_FROM_CHAT_N]     = { "From the chat · %s", "Aus dem Chat · %s" },
    [S_IN_FOLDER]       = { "In %s", "In %s" },
    [S_MOVE_TITLE]      = { "Move %s", "%s verschieben" },
    [S_COPY_TITLE]      = { "Copy %s", "%s kopieren" },
    [S_SAVE_TITLE]      = { "Save to a folder", "In einen Ordner sichern" },
    [S_MOVE_TO]         = { "Move to %s", "Nach %s verschieben" },
    [S_COPY_TO]         = { "Copy to %s", "Nach %s kopieren" },
    [S_SAVE_TO]         = { "Save to %s", "In %s sichern" },
    [S_FOLDER_NAME]     = { "Folder name", "Ordnername" },
    [S_FILE_NAME]       = { "Name", "Name" },
    [S_DEL_ITEMS]       = { "Delete %d items?", "%d Einträge löschen?" },
    [S_DEL_ITEM_TITLE]  = { "Delete from the vault?", "Aus dem Tresor löschen?" },
    [S_DEL_ITEM_TEXT]   = { "This copy goes. A copy in the chat stays.",
                            "Diese Kopie wird gelöscht. Eine Kopie im Chat bleibt." },
    [S_DEL_FOLDER]      = { "Delete this folder?", "Diesen Ordner löschen?" },
    [S_DEL_FOLDER_N]    = { "Delete folder and %d items?", "Ordner und %d Einträge löschen?" },
    [S_DEL_CONTACT_FOLDER_TEXT] = { "It comes back with the next attachment.",
                                    "Er kommt mit dem nächsten Anhang wieder." },
    [S_VAULT_FULL]      = { "The vault is full", "Der Tresor ist voll" },
    [S_VAULT_TOO_DEEP]  = { "Folders go eight levels deep", "Ordner gehen acht Ebenen tief" },
    [S_FS_SHOW]         = { "Show in the vault", "Im Tresor zeigen" },
    [S_FS_SAVE]         = { "Save to another folder", "In anderen Ordner sichern" },
    [S_FS_SAVE_SUB]     = { "Pick a folder in %s", "Ordner in %s wählen" },
    [S_FS_DETAILS]      = { "Details", "Details" },
    [S_FS_DETAILS_SUB]  = { "Size, type, received", "Größe, Typ, Empfang" },
    [S_VIEWER_INFO]     = { "Details and metadata", "Details und Metadaten" },
    [S_FS_DELETE]       = { "Delete from this chat", "Aus diesem Chat löschen" },
    [S_FS_DELETE_SUB]   = { "The copy in the vault stays", "Die Kopie im Tresor bleibt" },
    [S_FS_FROM]         = { "from %s", "von %s" },
    [S_FD_FROM]         = { "From", "Von" },
    [S_FD_RECEIVED]     = { "Received", "Empfangen" },
    [S_FD_IN_VAULT]     = { "In the vault", "Im Tresor" },
    [S_FD_CANNOT]       = { "SimpleGo Phone cannot show %s files.\nThe file stays encrypted in your vault.",
                            "SimpleGo Phone kann %s-Dateien nicht zeigen.\nDie Datei bleibt verschlüsselt in deinem Tresor." },
    [S_FD_CANNOT_VOICE] = { "SimpleGo Phone cannot play voice messages yet.\nThe file stays encrypted in your vault.",
                            "SimpleGo Phone spielt Sprachnachrichten noch nicht ab.\nDie Datei bleibt verschlüsselt in deinem Tresor." },
    [S_FD_NOT_KEPT]     = { "Not in the vault", "Nicht im Tresor" },
    [S_SET_COPY]        = { "Copy attachments to the vault", "Anhänge in den Tresor kopieren" },
    [S_SET_COPY_SUB]    = { "Photos, files and voice messages, in a folder per contact",
                            "Fotos, Dateien und Sprachnachrichten, in einem Ordner pro Kontakt" },
    [S_CAP_TRUSTED]     = { "TRUSTED FILE SERVERS", "VERTRAUENSWÜRDIGE DATEISERVER" },
    [S_TRUSTED_SINCE]   = { "Trusted since %s", "Vertraut seit %s" },
    [S_REMOVE]          = { "Remove", "Entfernen" },
    [S_REMOVE_SERVER]   = { "Remove this server?", "Diesen Server entfernen?" },
    [S_REMOVE_SERVER_TEXT] = { "The next file from it asks again.", "Die nächste Datei von dort fragt wieder." },
    [S_MY_FOLDERS]      = { "My folders", "Meine Ordner" },
    [S_FS_DELETE_SUB_GONE] = { "Not in the vault: the file goes", "Nicht im Tresor: Die Datei wird gelöscht" },
    [S_USI_PRACTICE_5]  = { "Files are checked when they arrive: a changed file is refused, not shown.",
                            "Dateien werden beim Empfang geprüft: Eine veränderte Datei wird abgelehnt, nicht angezeigt." },
    [S_SCAN_QR]         = { "Scan QR", "QR-Code scannen" },
    /* Phone 19: the Dock (P19-Dock-prototype.html) */
    [S_DK_STANDBY]      = { "Standby", "Standby" },
    [S_DK_DEACT]        = { "Deactivated", "Deaktiviert" },
    [S_DK_MUTE]         = { "Mute", "Stumm" },
    [S_DK_MEMORY]       = { "Memory", "Speicher" },
    [S_DK_COUNT]        = { "Count", "Zähler" },
    [S_DK_FREE]         = { "Free slot", "Frei" },
    [S_DOCK_MUTE_ON]    = { "Mute on", "Stumm an" },
    [S_DOCK_MUTE_OFF]   = { "Mute off", "Stumm aus" },
    [S_DOCK_HINT_ON]    = { "Hint on: %s", "Hinweis an: %s" },
    [S_DOCK_HINT_OFF]   = { "Hint off", "Hinweis aus" },
    [S_DOCK_NEED_CALC]  = { "Switch on the calculator lock first", "Schalte zuerst die Rechner-Sperre ein" },
    [S_HELP_RIGHT]      = { "Right button", "Rechter Knopf" },
    [S_HELP_LEFT]       = { "Left button", "Linker Knopf" },
    [S_HELP_HOW]        = { "HOW", "SO GEHT'S" },
    [S_HELP_STANDBY_T]  = { "Standby", "Standby" },
    [S_HELP_STANDBY]    = { "Locks to the calculator. SimpleGo stays connected and keeps receiving; the calculator can show a hint (see the left side).",
                            "Sperrt zum Rechner. SimpleGo bleibt verbunden und empfängt weiter; der Rechner kann einen Hinweis zeigen (siehe linke Seite)." },
    [S_HELP_STANDBY_HOW] = { "Choose it here, the panel slides back. Then tap the right button, or double tap GO.",
                             "Hier auswählen, die Leiste gleitet zurück. Dann auf den rechten Knopf tippen oder GO doppelt tippen." },
    [S_HELP_DEACT_T]    = { "Deactivated", "Deaktiviert" },
    [S_HELP_DEACT]      = { "Locks to the calculator and switches the network off. The keys are wiped from memory and nothing arrives until you open SimpleGo again with your calculation.",
                            "Sperrt zum Rechner und schaltet das Netz ab. Die Schlüssel werden aus dem Speicher gelöscht, und nichts kommt an, bis du SimpleGo mit deiner Rechnung wieder öffnest." },
    [S_HELP_DEACT_HOW]  = { "Choose it here, then tap the right button, or double tap GO.",
                            "Hier auswählen, dann auf den rechten Knopf tippen oder GO doppelt tippen." },
    [S_HELP_STANDBY_HOW_BTN] = { "Choose it here, the panel slides back. Then tap the right button.",
                                 "Hier auswählen, die Leiste gleitet zurück. Dann auf den rechten Knopf tippen." },
    [S_HELP_DEACT_HOW_BTN] = { "Choose it here, then tap the right button.",
                               "Hier auswählen, dann auf den rechten Knopf tippen." },
    [S_HELP_MUTE_T]     = { "Mute", "Stumm" },
    [S_HELP_MUTE]       = { "Takes SimpleGo offline. Nothing arrives, in the open messenger and on standby, until you switch it off again.",
                            "Nimmt SimpleGo vom Netz. Nichts kommt an, weder im offenen Messenger noch im Standby, bis du es wieder ausschaltest." },
    [S_HELP_MUTE_HOW]   = { "Choose it here, then tap the left button to switch mute on or off.",
                            "Hier auswählen, dann auf den linken Knopf tippen, um Stumm ein- oder auszuschalten." },
    [S_HELP_MEM_T]      = { "Memory hint", "Speicher-Hinweis" },
    [S_HELP_MEM]        = { "On standby the calculator shows an M in its display when a message waits. The calculator has real memory keys, so an M looks normal.",
                            "Im Standby zeigt der Rechner ein M in der Anzeige, wenn eine Nachricht wartet. Der Rechner hat echte Speichertasten, ein M sieht also normal aus." },
    [S_HELP_MEM_HOW]    = { "Choose it here, then tap the left button to switch the hint on or off.",
                            "Hier auswählen, dann auf den linken Knopf tippen, um den Hinweis ein- oder auszuschalten." },
    [S_HELP_COUNT_T]    = { "Count hint", "Zähler-Hinweis" },
    [S_HELP_COUNT]      = { "On standby the calculator shows the number of waiting messages as an open bracket count, like ( 3.",
                            "Im Standby zeigt der Rechner die Zahl der wartenden Nachrichten als Zähler offener Klammern, etwa ( 3." },
    [S_HELP_COUNT_HOW]  = { "Choose it here, then tap the left button to switch the hint on or off.",
                            "Hier auswählen, dann auf den linken Knopf tippen, um den Hinweis ein- oder auszuschalten." },
    /* Phone 19: Settings > GO */
    [S_SET_GO]          = { "GO", "GO" },
    [S_SET_GO_SUB_STANDBY] = { "Double tap: Standby", "Doppeltipp: Standby" },
    [S_SET_GO_SUB_DEACT] = { "Double tap: Deactivated", "Doppeltipp: Deaktiviert" },
    [S_AP_GO_SUB]       = { "Double tap, position, connection status", "Doppeltipp, Position, Verbindungsstatus" },
    [S_CAP_DOUBLE_TAP]  = { "DOUBLE TAP", "DOPPELTIPP" },
    [S_CAP_GO_POS]      = { "POSITION OF GO", "POSITION VON GO" },
    [S_GO_DT_NOTE]      = { "Auto-lock and Lock now do the same.", "Automatische Sperre und „Jetzt sperren“ tun dasselbe." },
    [S_CONN_STATUS]     = { "Connection status", "Verbindungsstatus" },
    [S_CONN_STATUS_SUB] = { "A small bar above the dock shows what the phone is doing while it connects",
                            "Eine kleine Leiste über dem Dock zeigt, was das Gerät gerade tut, während es sich verbindet." },
    [S_CONN_STATUS_NOTE] = { "On by default. Off: GO alone shows the state.", "Standardmäßig an. Aus: Nur GO zeigt den Zustand." },
    /* Phone 19d: the Tor start screen */
    [S_TOR_POLICY]      = { "Tor only · 0 leaks", "Nur Tor · 0 Lecks" },
    [S_TOR_REMAINING]   = { "Estimated remaining", "Geschätzt verbleibend" },
    [S_TOR_ELAPSED]     = { "Elapsed", "Vergangen" },
    [S_TOR_ELAPSED_FMT] = { "%s elapsed", "%s vergangen" },
    [S_TOR_H_LINK]      = { "Joining the network", "Netzwerk verbinden" },
    [S_TOR_E_LINK]      = { "Waiting for the Wi-Fi link.", "Warte auf die WLAN-Verbindung." },
    [S_TOR_H_DHCP]      = { "Getting an address", "Adresse anfordern" },
    [S_TOR_E_DHCP]      = { "The network gives this device an address.", "Das Netzwerk vergibt eine Adresse." },
    [S_TOR_H_START]     = { "Starting Tor", "Tor startet" },
    [S_TOR_E_START]     = { "Preparing network and stored state.", "Netzwerk und Zustand werden vorbereitet." },
    [S_TOR_H_LOAD]      = { "Loading stored state", "Zustand laden" },
    [S_TOR_E_LOAD]      = { "Reading guards and directory from flash.", "Wächter und Verzeichnis aus dem Speicher." },
    [S_TOR_H_CLOCK]     = { "Confirming time", "Zeit bestätigen" },
    [S_TOR_E_CLOCK]     = { "Checking time with Tor relays.", "Abgleich der Zeit mit Tor-Relays." },
    [S_TOR_H_CLOCK_OK]  = { "Time confirmed", "Zeit bestätigt" },
    [S_TOR_E_CLOCK_OK]  = { "Trusted clock established.", "Vertrauenswürdige Uhr steht." },
    [S_TOR_H_GUARDS]    = { "Connecting to guards", "Mit Wächtern verbinden" },
    [S_TOR_E_GUARDS]    = { "Opening the first link into Tor.", "Die erste Verbindung ins Tor-Netz." },
    [S_TOR_H_DIR_STORED] = { "Checking the directory", "Verzeichnis prüfen" },
    [S_TOR_E_DIR_STORED] = { "Verifying the stored list of relays.", "Die gespeicherte Relay-Liste wird geprüft." },
    [S_TOR_H_DIR_FETCH] = { "Fetching the directory", "Verzeichnis laden" },
    [S_TOR_E_DIR_FETCH] = { "Downloading the current list of relays.", "Die aktuelle Relay-Liste wird geladen." },
    [S_TOR_H_CERTS]     = { "Checking signatures", "Signaturen prüfen" },
    [S_TOR_E_CERTS]     = { "Verifying the directory's certificates.", "Die Zertifikate des Verzeichnisses." },
    [S_TOR_H_MICRO]     = { "Reading relay details", "Relay-Details lesen" },
    [S_TOR_E_MICRO]     = { "Loading what each relay offers.", "Was jedes Relay anbietet." },
    [S_TOR_H_CIRCUIT]   = { "Building a circuit", "Verbindungsweg aufbauen" },
    [S_TOR_E_CIRCUIT]   = { "Three relays, each knows only its neighbours.", "Drei Relays, jedes kennt nur seine Nachbarn." },
    [S_TOR_H_RELAY]     = { "Reaching your relay", "Dein Relay erreichen" },
    [S_TOR_E_RELAY]     = { "Opening the messenger's relay over Tor.", "Das Relay des Messengers über Tor." },
    [S_TOR_H_READY]     = { "Connected through Tor", "Über Tor verbunden" },
    [S_TOR_E_READY]     = { "Private connection established.", "Private Verbindung steht." },
    [S_TOR_H_LOST]      = { "Network lost", "Netzwerk verloren" },
    [S_TOR_E_LOST]      = { "Waiting for the link to return.", "Warte, bis die Verbindung zurückkommt." },
    [S_TOR_H_BLOCKED]   = { "Tor cannot start", "Tor kann nicht starten" },
    [S_TOR_E_BLK_CLOCK] = { "The time could not be confirmed.", "Die Zeit ließ sich nicht bestätigen." },
    [S_TOR_E_BLK_DIR]   = { "No valid directory for this time.", "Kein gültiges Verzeichnis für diese Zeit." },
    [S_TOR_E_BLK_GUARD] = { "The Tor network cannot be reached.", "Das Tor-Netz ist nicht erreichbar." },
    [S_TOR_E_BLK_NONET] = { "No network, although connected.", "Kein Netz, obwohl verbunden." },
    [S_TOR_E_BLK_FAILED] = { "Tor stopped with an error.", "Tor wurde mit einem Fehler beendet." },
    [S_TOR_E_BLK_MEMORY] = { "Not enough memory to start Tor.", "Zu wenig Speicher für den Start." },
    [S_TOR_CANCEL]      = { "Cancel", "Abbrechen" },
    [S_TOR_KEEP]        = { "Keep trying", "Weiter versuchen" },
    [S_TOR_NETSET]      = { "Network settings", "Netzwerk-Einstellungen" },
    [S_TOR_START]       = { "Start Tor", "Tor starten" },
    [S_TOR_START_SUB]   = { "Offline: Tor stopped", "Offline: Tor angehalten" },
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

/* Phone 19 addendum 1: the connection steps of the status bar, the core's
 * status lines (and the device's Wi-Fi and mute) as the T-Deck shows them.
 * A text not listed here is never shown: a status line can name a contact. */
static const struct {
    const char *en, *de;
    uint8_t kind;                   /* UI_STEP_* */
} s_steps[] = {
    { "Connecting to WiFi...", "Verbinde mit dem WLAN …", UI_STEP_WORKING },
    { "WiFi connected", "WLAN verbunden", UI_STEP_WORKING },
    { "Mounting secure storage...", "Sicherer Speicher wird geöffnet …", UI_STEP_WORKING },
    { "Loading quantum encryption...", "Quantensichere Verschlüsselung wird geladen …", UI_STEP_WORKING },
    { "Loading servers...", "Server werden geladen …", UI_STEP_WORKING },
    { "Restoring encrypted session...", "Verschlüsselte Sitzung wird wiederhergestellt …", UI_STEP_WORKING },
    { "Loading contacts...", "Kontakte werden geladen …", UI_STEP_WORKING },
    { "Connecting to relay...", "Verbinde mit dem Relay …", UI_STEP_WORKING },
    { "Relay connected", "Relay verbunden", UI_STEP_DONE },
    { "Decrypting...", "Entschlüsseln …", UI_STEP_WORKING },
    { "All systems go.", "Alles bereit.", UI_STEP_DONE },
    /* its variants (simplego_core.c: a sealed vault, post-quantum on) */
    { "eFuse sealed. 5 layers. Quantum-ready.", "eFuse versiegelt. 5 Schichten. Quantensicher.", UI_STEP_DONE },
    { "eFuse sealed. 4 layers active.", "eFuse versiegelt. 4 Schichten aktiv.", UI_STEP_DONE },
    { "5 layers active. Quantum-ready.", "5 Schichten aktiv. Quantensicher.", UI_STEP_DONE },
    { "Creating contact...", "Kontakt wird erstellt …", UI_STEP_WORKING },
    { "Contact creation failed", "Kontakt konnte nicht erstellt werden", UI_STEP_PROBLEM },
    { "Fetching link...", "Link wird abgerufen …", UI_STEP_WORKING },
    { "Invitation received!", "Einladung empfangen", UI_STEP_WORKING },
    { "Connecting to peer...", "Verbinde mit dem Kontakt …", UI_STEP_WORKING },
    { "Key exchange...", "Schlüsselaustausch …", UI_STEP_WORKING },
    { "X3DH key agreement...", "X3DH-Schlüsselvereinbarung …", UI_STEP_WORKING },
    { "Sending confirmation...", "Bestätigung wird gesendet …", UI_STEP_WORKING },
    { "Waiting for peer...", "Warte auf den Kontakt …", UI_STEP_WORKING },
    { "Decrypting peer info...", "Kontaktdaten werden entschlüsselt …", UI_STEP_WORKING },
    { "Peer info received!", "Kontaktdaten empfangen", UI_STEP_WORKING },
    { "Name received!", "Name empfangen", UI_STEP_WORKING },
    { "Connected!", "Verbunden", UI_STEP_DONE },
    { "Peer unreachable, retrying...", "Kontakt nicht erreichbar, neuer Versuch …", UI_STEP_PROBLEM },
    { "Invitation no longer valid", "Einladung nicht mehr gültig", UI_STEP_PROBLEM },
    { "Peer app too old", "App des Kontakts zu alt", UI_STEP_PROBLEM },
    { "Contact changes relay...", "Kontakt wechselt das Relay …", UI_STEP_WORKING },
    { "Contact changed relay", "Kontakt hat das Relay gewechselt", UI_STEP_DONE },
    { "Relay change failed", "Relay-Wechsel fehlgeschlagen", UI_STEP_PROBLEM },
    { "Contact's queue is full", "Warteschlange des Kontakts ist voll", UI_STEP_PROBLEM },
    /* found by grep beyond the briefing's table */
    { "32 messages wait for this contact: not sent", "32 Nachrichten warten auf diesen Kontakt: nicht gesendet",
      UI_STEP_PROBLEM },
    { "Connected", "Verbunden", UI_STEP_DONE },
    { "Relay SMP version not supported", "SMP-Version des Relays nicht unterstützt", UI_STEP_PROBLEM },
    { "Relay not authenticated", "Relay nicht authentifiziert", UI_STEP_PROBLEM },
    { "Relay unreachable", "Relay nicht erreichbar", UI_STEP_PROBLEM },
    { "Tor not ready", "Tor nicht bereit", UI_STEP_PROBLEM },
    { "Connection cancelled", "Verbindung abgebrochen", UI_STEP_PROBLEM },
    { "Relay connection failed", "Relay-Verbindung fehlgeschlagen", UI_STEP_PROBLEM },
    /* Phone 19: mute */
    { "Mute on: nothing arrives", "Stumm: Es kommt nichts an", UI_STEP_INFO },
    { "Mute off", "Stumm aus", UI_STEP_INFO },
    /* Phone 19d addendum 1: Cancel on the Tor start screen */
    { "Tor stopped: offline", "Tor angehalten: offline", UI_STEP_INFO },
};

static int step_find(const char *en, size_t n)
{
    for (size_t i = 0; i < sizeof(s_steps) / sizeof(s_steps[0]); i++) {
        if (strlen(s_steps[i].en) == n && strncmp(en, s_steps[i].en, n) == 0) return (int)i;
    }
    return -1;
}

bool ui_status_step(const char *en, char *out, size_t cap, int *kind)
{
    if (!en || !out || !cap) return false;
    int i = step_find(en, strlen(en));
    if (i >= 0) {
        snprintf(out, cap, "%s", s_lang == UI_LANG_DE ? s_steps[i].de : s_steps[i].en);
        *kind = s_steps[i].kind;
        return true;
    }
    /* Phone 19b: the queues' SUBs while they run: "Subscribing... n of m" */
    int done, total;
    if (sscanf(en, "Subscribing... %d of %d", &done, &total) == 2 && done >= 0 && total > 0) {
        if (s_lang == UI_LANG_DE) snprintf(out, cap, "Abonniere … %d von %d", done, total);
        else snprintf(out, cap, "Subscribing … %d of %d", done, total);
        *kind = UI_STEP_WORKING;
        return true;
    }
    /* the relay's reconnect: "<error>. Retry in N s" */
    const char *r = strstr(en, ". Retry in ");
    unsigned long sec;
    if (r && sscanf(r, ". Retry in %lu s", &sec) == 1) {
        i = step_find(en, (size_t)(r - en));
        if (i < 0) return false;
        if (s_lang == UI_LANG_DE) snprintf(out, cap, "%s. Neuer Versuch in %lu s", s_steps[i].de, sec);
        else snprintf(out, cap, "%s. Retry in %lu s", s_steps[i].en, sec);
        *kind = UI_STEP_PROBLEM;
        return true;
    }
    return false;
}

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
            /* Phone 18: the attachment shows as a bubble; here the words of
             * the chat list: "Picture", "Voice message", "File: name" */
            int n;
            if (info->kind == SG_INFO_KIND_PICTURE) n = snprintf(out, cap, "%s", ui_str(S_FILE_PICTURE));
            else if (info->kind == SG_INFO_KIND_VOICE) n = snprintf(out, cap, "%s", ui_str(S_FILE_VOICE));
            else n = snprintf(out, cap, ui_str(S_INFO_FILE),
                              ui_str(info->kind == SG_INFO_KIND_VIDEO ? S_FILE_VIDEO : S_FILE_FILE),
                              info->name[0] ? info->name : "?");
            if (info->caption[0] && n > 0 && (size_t)n < cap - 2) {
                snprintf(&out[n], cap - (size_t)n, " · %s", info->caption);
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
