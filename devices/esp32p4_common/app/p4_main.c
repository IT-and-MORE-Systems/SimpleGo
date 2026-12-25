/**
 * SimpleGo - p4_main.c
 * SimpleGo on an ESP32-P4 board (the SimpleGo Phone): the board with
 * its boot screen (or, with the calculator lock on, the calculator that
 * opens the profile: ui_lock.c), plain NVS, the core's stored state, the SD card for
 * the chat history, the user interface (ui/), Wi-Fi through the ESP32-C6,
 * and the core on the main task (internal RAM stack); in bring-up builds
 * the core's self-tests first. The core's events go to the serial log and
 * the UI (p4_events.c).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "nvs_flash.h"
#include "esp_chip_info.h"
#include "esp_heap_caps.h"
#include "esp_cpu.h"
#include "esp_rom_sys.h"
#include "hal/cache_ll.h"

#include "simplego_core.h"
#include "sg_profile.h"
#include "sg_mem.h"
#include "p4_board.h"
#include "p4_platform.h"
#include "p4_wifi.h"
#include "p4_c6_update.h"
#include "p4_events.h"
#include "p4_files.h"
#include "p4_send.h"
#include "p4_memwatch.h"
#include "p4_tor.h"
#include "p4_apps.h"
#include "p4_console.h"
#include "p4_scrub.h"
#include "ui_main.h"
#include "ui_images.h"
#include "ui_preview.h"
#include "ui_img_cache.h"
#include "widgets/ui_emoji.h"
#include "esp_lvgl_port.h"

#if CONFIG_SIMPLEGO_P4_BRINGUP
#include "sntrup761.h"
#include "sodium.h"
#endif

static const char *TAG = "P4_MAIN";

#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
/* Phone 19i, tests: the chat state loaded before Tor's start, as up to
 * 19h (test console "chatsdefer off"), for the before/after measurement */
bool g_p4_chats_defer_off;
#endif

/* Phone 09, section 12, and esp-idf#19369: the L1 data cache needs its
 * "undefined operation" field back at 0 (round robin, hold the bus until
 * the fetch is done), as early as possible. ESP-IDF 6.1.1 sets the
 * arbitrary strategy (2) for all caches in cache_hal_init. Priority 101:
 * before other constructors (esp_hosted starts its SDIO link in one). */
__attribute__((constructor(101)))
static void p4_l1_dcache_workaround(void)
{
    cache_ll_preload_set_strategy(1, CACHE_TYPE_DATA, CACHE_LL_ID_ALL,
                                  CACHE_LL_PRELOAD_UNTIL_FETCH_DONE);
}

static void mem_report(const char *label)
{
    ESP_LOGI(TAG, "MEM [%s]: internal free %u KB (largest block %u KB, minimum ever %u KB), PSRAM free %u KB",
             label,
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
}

#if CONFIG_SIMPLEGO_P4_BRINGUP
static int cmp_i64(const void *a, const void *b)
{
    int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return (x > y) - (x < y);
}

/* Ten sntrup761 key pairs (the slow step of a post-quantum contact):
 * median, minimum and maximum. */
static void time_sntrup761(void)
{
    enum { RUNS = 10 };
    uint8_t *pk = malloc(SNTRUP761_PUBLICKEYBYTES);
    uint8_t *sk = malloc(SNTRUP761_SECRETKEYBYTES);
    int64_t ms[RUNS];
    if (!pk || !sk) {
        ESP_LOGE(TAG, "sntrup761 timing: out of memory");
        free(pk);
        free(sk);
        return;
    }
    for (int i = 0; i < RUNS; i++) {
        int64_t t0 = esp_timer_get_time();
        sntrup761_keypair(pk, sk);
        ms[i] = (esp_timer_get_time() - t0) / 1000;
        vTaskDelay(1);                   /* let the idle task feed the watchdog */
    }
    sodium_memzero(sk, SNTRUP761_SECRETKEYBYTES);
    free(pk);
    free(sk);
    qsort(ms, RUNS, sizeof(ms[0]), cmp_i64);
    ESP_LOGI(TAG, "sntrup761 key pair, %d runs: median %lld ms, min %lld ms, max %lld ms",
             RUNS, (ms[RUNS / 2 - 1] + ms[RUNS / 2]) / 2, ms[0], ms[RUNS - 1]);
}

/* Write, read back and delete 64 KB on the SD card (next to the chat
 * history, which lives in /sdcard/simplego/msgs). */
static void sd_roundtrip(void)
{
    enum { LEN = 64 * 1024 };
    const char *path = "/sdcard/simplego/p4test.bin";
    uint8_t *a = heap_caps_malloc(LEN, MALLOC_CAP_SPIRAM);
    uint8_t *b = heap_caps_malloc(LEN, MALLOC_CAP_SPIRAM);
    if (!a || !b) goto out;
    randombytes_buf(a, LEN);
    int64_t t0 = esp_timer_get_time();
    FILE *f = fopen(path, "wb");
    size_t w = f ? fwrite(a, 1, LEN, f) : 0;
    if (f) fclose(f);
    int64_t t1 = esp_timer_get_time();
    f = fopen(path, "rb");
    size_t r = f ? fread(b, 1, LEN, f) : 0;
    if (f) fclose(f);
    int64_t t2 = esp_timer_get_time();
    remove(path);
    ESP_LOGI(TAG, "SD %u KB: write %s in %lld ms, read back %s in %lld ms",
             LEN / 1024, w == LEN ? "OK" : "FAILED", (t1 - t0) / 1000,
             (r == LEN && memcmp(a, b, LEN) == 0) ? "equal" : "DIFFERENT", (t2 - t1) / 1000);
out:
    heap_caps_free(a);
    heap_caps_free(b);
}

static void list_partitions(void)
{
    esp_partition_iterator_t it = esp_partition_find(ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, NULL);
    for (; it; it = esp_partition_next(it)) {
        const esp_partition_t *p = esp_partition_get(it);
        ESP_LOGI(TAG, "partition %-9s type %d/0x%02x at 0x%06lx, %lu KB", p->label, p->type, p->subtype,
                 (unsigned long)p->address, (unsigned long)(p->size / 1024));
    }
}
#endif

/* RAM keeps its contents through a software reset (a crash, the restart
 * after a C6 update, a lock that failed: lock_in_place), so before
 * anything else the free heap of the last run (ratchet keys, messages,
 * the pages' text) is zeroed: every free block is allocated, cleared and
 * given back. A constructor after the cache workaround (101) and before
 * every default one (esp_hosted starts its link in one): nothing else
 * allocates yet, and no lock is held while the memory is cleared. */
static size_t s_scrub_bytes;
static int64_t s_scrub_us;

__attribute__((constructor(102)))
static void boot_scrub_free_ram(void)
{
    int64_t t0 = esp_timer_get_time();
    static const uint32_t caps[] = { MALLOC_CAP_INTERNAL, MALLOC_CAP_SPIRAM };
    void *head = NULL;
    for (size_t k = 0; k < sizeof(caps) / sizeof(caps[0]); k++) {
        for (;;) {
            size_t n = heap_caps_get_largest_free_block(caps[k]);
            if (n < sizeof(void *)) break;
            void *b = heap_caps_malloc(n, caps[k]);
            if (!b) break;
            memset(b, 0, n);
            *(void **)b = head;
            head = b;
            s_scrub_bytes += n;
        }
    }
    while (head) {
        void *next = *(void **)head;
        heap_caps_free(head);
        head = next;
    }
    /* the scrub took every free byte: "minimum ever free" counts from here,
     * or it would stay at 0 */
    heap_caps_monitor_local_minimum_free_size_start();
    s_scrub_us = esp_timer_get_time() - t0;
}

/* Plain NVS: the core keeps its state in namespace "simplego". Encrypted
 * NVS needs the P4's own eFuse key setup (a later step). */
static esp_err_t nvs_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS: %s, erasing", esp_err_to_name(err));
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    nvs_stats_t st = {0};
    if (err == ESP_OK) nvs_get_stats(NULL, &st);
    ESP_LOGI(TAG, "NVS (plain): %s, %u of %u entries used", esp_err_to_name(err),
             (unsigned)st.used_entries, (unsigned)st.total_entries);
    return err;
}

/* Phone 15b: the lock without a restart. The calculator shows, the core
 * stopped its loops (ui_lock.c). Everything that held the profile goes,
 * in this order: the events and the pages (they use the core's memory),
 * the network, the core with every key and heap block of it, the free
 * stack of this task, the shared block. Then all free RAM is zeroed
 * (Phone 19h: on a task of its own, p4_scrub.c) while the core starts
 * again as at boot, the profile locked; app_main waits for the zeroing
 * only before it loads a profile again. False: something did not stop. */
static bool lock_in_place(void)
{
    int64_t t0 = esp_timer_get_time();
    int64_t tap = ui_lock_started_us();
    /* Phone 18: no download, no decode, before anything else goes */
    if (!p4_files_stop()) return false;
    /* Phone 18f: no upload either (a queued file is uploaded again later) */
    if (!p4_send_stop()) return false;
    /* Phone 26: the Apps' running services hear the lock (Tor's ends its
     * start), in the reverse order of activation; their hooks and grants go */
    p4_apps_close(ui_lock_closing_is_switch() ? SG_LOCK_PROFILE_SWITCH : SG_LOCK_DEACTIVATED);
    /* Phone 19d: Tor's start (simulated in test builds) ends; done already
     * when the Tor App runs (its lock_state), needed for the simulator */
    p4_tor_end();
    p4_events_stop();
    int64_t te = esp_timer_get_time();
    ui_lock_teardown();
    /* the pages are gone: the pictures they showed go */
    p4_files_wipe();
    int64_t tu = esp_timer_get_time();
    p4_wifi_stop();
    int64_t tw = esp_timer_get_time();
    if (simplego_core_reset() != 0) return false;
    int64_t t1 = esp_timer_get_time();
    ui_stack_wipe();
    /* the shared block (Argon2id, the page images): all of it zeroed, once
     * a calculation's check still running has handed it back */
    int64_t ta = sg_mem_arena_wipe(5000);
    if (ta < 0) ESP_LOGE(TAG, "lock: the shared block is still held (%s): not zeroed",
                         sg_mem_arena_user_name(sg_mem_arena_holder()));
    int64_t tb = esp_timer_get_time();
    p4_scrub_start();
    ESP_LOGI(TAG, "lock steps (ms after the start): events %lld, UI %lld, Wi-Fi %lld, core %lld, "
             "shared block %lld; the keys zeroed %lld ms after the lock was tapped, the core's part took %lld ms",
             (long long)((te - t0) / 1000), (long long)((tu - t0) / 1000), (long long)((tw - t0) / 1000),
             (long long)((t1 - t0) / 1000), (long long)((tb - t0) / 1000),
             (long long)(tap ? (t1 - tap) / 1000 : -1), (long long)((t1 - tw) / 1000));
    if (ta >= 0) ESP_LOGI(TAG, "lock: the shared block (%u KB) zeroed in %lld ms",
                          (unsigned)(sg_mem_arena_size() / 1024), (long long)(ta / 1000));
    p4_platform_register();
    if (simplego_core_init() != 0) return false;
    p4_tor_register();
    /* Phone 37: with nothing to type the profile stays closed until the dark
     * screen is touched (app_main opens it then) */
    if (sg_profile_lock_kind() != SG_LOCK_KIND_NONE) {
        if (sg_profile_boot() != SG_PROFILE_LOCKED) return false;
        simplego_core_mount_storage();
    }
    ui_lock_rearm();
    int64_t t3 = esp_timer_get_time();
    ESP_LOGI(TAG, "locked in place in %lld ms: taken down %lld ms, the core again %lld ms (the free RAM "
             "is zeroed meanwhile)", (long long)((t3 - t0) / 1000), (long long)((t1 - t0) / 1000),
             (long long)((t3 - tb) / 1000));
    p4_board_stream_log("while the profile was taken apart", t0);
    return true;
}

void app_main(void)
{
    /* Phone 19t: stdout and stderr never fail (Tor's Rust code aborts on a
     * failed write to stderr; the USB console fails without a host) */
    p4_console_harden();
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    ESP_LOGI(TAG, "SimpleGo %s on ESP32-P4 rev v%d.%d, %d cores",
             simplego_core_version(), chip.revision / 100, chip.revision % 100, chip.cores);
    p4_mem_init();
    ESP_LOGI(TAG, "free RAM zeroed at start: %u KB in %lld ms", (unsigned)(s_scrub_bytes / 1024),
             (long long)(s_scrub_us / 1000));
    mem_report("app_main");
    /* the shared block (sg_mem.h) while the PSRAM is in one piece: Argon2id
     * of every calculation check, the page images of a page change; zero
     * already (all free RAM was zeroed just now) */
    int64_t tr = esp_timer_get_time();
    bool arena = sg_mem_arena_reserve(SG_PROFILE_ARGON2_BYTES, true);
    ESP_LOGI(TAG, "shared block: %s %u KB in %lld ms", arena ? "reserved" : "NOT reserved",
             (unsigned)(SG_PROFILE_ARGON2_BYTES / 1024), (long long)((esp_timer_get_time() - tr) / 1000));
    /* Phone 19v: Tor's region (7 MiB) right after it, while the PSRAM is
     * still in one piece, only when Tor is to run (the stored mode is
     * TOR_STRICT); in DIRECT nothing is reserved */
    tr = esp_timer_get_time();
    if (p4_tor_region_reserve())
        ESP_LOGI(TAG, "Tor region: reserved %u KB in %lld ms", (unsigned)(P4_TOR_REGION_BYTES / 1024),
                 (long long)((esp_timer_get_time() - tr) / 1000));
    else
        ESP_LOGI(TAG, "Tor region: not reserved (Tor is not to run)");
    /* the UI images stay packed in the app image; each is unpacked into
     * PSRAM when drawn (ui_img_cache.h) */
    ui_images_unpack();

    /* with the calculator on, nothing shows SimpleGo: black until it (or
     * the PIN entry) is drawn */
    bool locked = sg_profile_lock_kind() != SG_LOCK_KIND_NONE;
    bool board = p4_board_init(!locked) == ESP_OK;
    /* Phone 19u: the texts' first emoji block right after the frame
     * buffers, not later in the middle of the free PSRAM */
    ui_emoji_reserve();
    if (board && lvgl_port_lock(0)) {
        ui_images_start();          /* before anything draws an image */
        lvgl_port_unlock();
    }
    mem_report("board up");

    p4_platform_register();
    p4_tor_init();              /* Phone 19t: Tor (if the image has it), status OFF */
    int rc = simplego_core_init();
    if (rc == SIMPLEGO_CORE_SAFE_STATE) {
        /* entropy safe state (sg_entropy.h): the screen only. NVS is read
         * for the language, never written; no network, no SD card. */
        nvs_flash_init();
        ui_test_start();        /* test builds: screenshot of the screen */
        ui_safe_state_show();
        return;
    }
    if (rc != 0) {
        ESP_LOGE(TAG, "simplego_core_init failed");
        return;
    }
    p4_tor_register();
    if (nvs_init() != ESP_OK) {
        ESP_LOGE(TAG, "cannot continue without NVS");
        return;
    }
    ui_test_start();            /* test builds: the console drives the UI */

    /* the profile key store (docs/security/profiles-and-keys.md): opens
     * the profile, moving plaintext state of an older version into it;
     * with the calculator on, the calculator opens it */
    sg_profile_boot_t pb = sg_profile_boot();
    if (pb == SG_PROFILE_FAILED) {
        ESP_LOGE(TAG, "no profile");
        return;
    }
    if (pb == SG_PROFILE_LOCKED) {
        ui_lock_show();
        ESP_LOGI(TAG, "lock shown after %lld ms", (long long)(esp_timer_get_time() / 1000));
    }

#if CONFIG_SIMPLEGO_P4_BRINGUP
    list_partitions();
    int fails = simplego_core_selftest();
    time_sntrup761();
    ESP_LOGI(TAG, "RESULT: %s (%d failed)", fails ? "FAIL" : "PASS", fails);
#endif

    /* The C6 link before the SD card: if the C6 needs an update, the P4
     * restarts after it, and esp_hosted can only release the shared SDMMC
     * controller while slot 0 (the SD card) is not in use. */
    if (p4_wifi_link_init() != ESP_OK) {
        ESP_LOGE(TAG, "no link to the ESP32-C6: no network");
        return;
    }
    p4_c6_update_check();       /* restarts the P4 if it updated the C6 */

    /* the SD card holds only sealed files under keyed names: mounted
     * while the calculator may still be locked */
    simplego_core_mount_storage();
#if CONFIG_SIMPLEGO_P4_BRINGUP
    sd_roundtrip();
#endif
    mem_report("storage");

    for (;;) {
        if (pb == SG_PROFILE_LOCKED) {
            ui_lock_wait();
            /* Phone 19h: the free RAM of the last profile zeroed before
             * anything of this one is loaded (it is done long before an
             * unlock's check ends: then this does not wait) */
            int64_t w = p4_scrub_wait();
            if (w > 0) ESP_LOGI(TAG, "unlock: waited %lld ms for the zeroing of the free RAM", (long long)(w / 1000));
            if (!sg_profile_is_open()) {
                /* no PIN and no calculator: the touch opened it */
                if (sg_profile_boot() != SG_PROFILE_OPEN) {
                    ESP_LOGE(TAG, "the profile did not open again: restarting");
                    esp_restart();
                }
                simplego_core_mount_storage();
            }
            mem_report("unlocked");
        }
        /* Phone 19d: Argon2id has handed the shared block back: Tor's
         * start may borrow it until Tor is ready (p4_tor.h) */
        p4_tor_begin();
        /* Phone 19i: with Tor's start first, the ratchets, the vault's file
         * index and the chat list's summaries come when it is done (Tor
         * ready, or Cancel: ui_torstart.c); nothing reads them before */
        bool tor_first = p4_tor_start_pending();
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
        if (g_p4_chats_defer_off) tor_first = false;
#endif
        simplego_core_defer_chats(tor_first);

        /* contacts and settings from NVS (and ratchets); arrays in PSRAM */
        if (simplego_core_load() != 0) {
            ESP_LOGE(TAG, "simplego_core_load failed");
            return;
        }
        p4_events_start();
        /* Phone 18: received files (pending ones back, loading by the rules) */
        p4_files_start();
        /* Phone 18f: files the user sends (the upload task) */
        p4_send_start();

        /* the chat list's last messages (SD), then the UI: setup or chats,
         * coming in over the calculator */
        /* Phone 19j: the previews without SimpleX's markup, secrets as a word */
        sg_history_set_preview_filter(ui_preview_filter);
        if (!tor_first) sg_chat_summaries_load();
        ui_start();
        ui_lock_opened();
        mem_report("UI");

        /* joins the stored network (again after an unlock); without one
         * the setup chooses it */
        if (p4_wifi_start() != ESP_OK) {
            ESP_LOGE(TAG, "Wi-Fi did not start");
            return;
        }
        mem_report("Wi-Fi started");

        /* connects to the home relay, subscribes and runs the app loop on
         * this task: returns when a lock stops the core */
        simplego_core_run();
        ui_lock_wait_closed();
        if (!lock_in_place()) {
            /* a part did not stop: the keys may still be in RAM. The
             * restart and the scrub at boot take everything (fail closed). */
            ESP_LOGE(TAG, "lock without a restart failed: restarting");
            esp_restart();
        }
        pb = SG_PROFILE_LOCKED;
    }
}
