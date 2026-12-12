/**
 * SimpleGo - p4_main.c
 * SimpleGo on the ESP32-P4 JC4880 board (SimpleGo Phone): the board with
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
#include "p4_memwatch.h"
#include "p4_tor.h"
#include "ui_main.h"
#include "ui_images.h"
#include "ui_img_cache.h"
#include "esp_lvgl_port.h"

#if CONFIG_SIMPLEGO_P4_BRINGUP
#include "sntrup761.h"
#include "sodium.h"
#endif

static const char *TAG = "P4_MAIN";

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
static void p4_scrub_free_ram(void)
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

/* The lock without a restart (Phone 15b): the free heap zeroed while the
 * other tasks run (the calculator, Wi-Fi, the LVGL task), so no block can
 * be taken from them. Each free block is cleared in place, the heap's own
 * fields kept: TLSF keeps two list links at the start of a free block's
 * data and the next block's back link in its last word. The walk holds
 * the heap's lock, with the interrupts of this core off, so a pass clears
 * at most SCRUB_CHUNK bytes, a large block in parts too, and the next pass
 * goes on where the last one stopped. Phone 15c: a pass that cleared a
 * whole 20 MB block took 85 ms; the panel's DMA, started again for every
 * frame from an interrupt, stopped meanwhile and the DSI bridge sent its
 * fill colour, blue, for five frames.
 * Phone 17: what counts is how long one heap's lock is held (the walk to
 * where the last pass stopped and the clearing), not the pass: between
 * the heaps the lock is free. A pass stops clearing SCRUB_HOLD_US after
 * it took the lock of the heap it clears in, checked every SCRUB_SLICE
 * bytes: the LP RAM heap clears at about 120 us per KB, so a check every
 * 1 KB from the pass's start let a hold reach 250 to 320 us. */
#define SCRUB_CHUNK     (64 * 1024)
#define SCRUB_SLICE     256
#define SCRUB_HOLD_US   200
#define TLSF_FREE_HEAD  (2 * sizeof(void *))
#define TLSF_FREE_TAIL  sizeof(void *)

typedef struct {
    int heap;                   /* the heap (1, 2, ... in walk order) this pass works in */
    uintptr_t after;            /* and its free bytes from here on */
    int cur;                    /* the heap the walk is in */
    intptr_t cur_start;
    size_t budget, bytes;
    uint32_t hold;              /* cycles a pass may hold a heap's lock */
    uint32_t c0, c1;            /* cycle count at the heap's first and last block */
    bool full;                  /* the pass's budget is used up */
} scrub_t;

static unsigned s_passes;
static int64_t s_pass_max;      /* the longest pass, us */
static uint32_t s_hold_max;     /* the longest hold of a heap's lock, cycles */
static intptr_t s_hold_heap;    /* in this heap */

/* the walk left a heap: how long its lock was held */
static void scrub_heap_done(scrub_t *s)
{
    if (!s->cur_start) return;
    uint32_t c = s->c1 - s->c0;
    if (c > s_hold_max) {
        s_hold_max = c;
        s_hold_heap = s->cur_start;
    }
}

/* heap_caps_walk: false ends the walk of the current heap only */
static bool scrub_block(walker_heap_into_t h, walker_block_info_t b, void *user)
{
    scrub_t *s = user;
    uint32_t now = esp_cpu_get_cycle_count();
    if (h.start != s->cur_start) {
        scrub_heap_done(s);
        s->cur_start = h.start;
        s->cur++;
        s->c0 = now;
    }
    s->c1 = now;
    if (s->full || s->cur < s->heap) return false;
    if (s->cur > s->heap) {
        /* the heap before is done: this pass goes on here */
        s->heap = s->cur;
        s->after = 0;
    }
    if (b.used || b.size <= TLSF_FREE_HEAD + TLSF_FREE_TAIL) return true;
    uintptr_t lo = (uintptr_t)b.ptr + TLSF_FREE_HEAD;
    uintptr_t hi = (uintptr_t)b.ptr + b.size - TLSF_FREE_TAIL;
    if (hi <= s->after) return true;
    if (lo < s->after) lo = s->after;
    /* at least one slice per pass, then while the hold allows */
    while (lo < hi && s->budget) {
        size_t n = hi - lo;
        if (n > s->budget) n = s->budget;
        if (n > SCRUB_SLICE) n = SCRUB_SLICE;
        memset((void *)lo, 0, n);
        lo += n;
        s->bytes += n;
        s->budget -= n;
        if (esp_cpu_get_cycle_count() - s->c0 >= s->hold) s->budget = 0;
    }
    s->c1 = esp_cpu_get_cycle_count();
    s->after = lo;
    s->full = s->budget == 0;
    return !s->full;
}

static size_t scrub_free_heap(void)
{
    scrub_t s = { .heap = 1, .hold = SCRUB_HOLD_US * esp_rom_get_cpu_ticks_per_us() };
    s_pass_max = 0;
    s_hold_max = 0;
    s_hold_heap = 0;
    for (unsigned pass = 1;; pass++) {
        s.cur = 0;
        s.cur_start = 0;
        s.full = false;
        s.budget = SCRUB_CHUNK;
        int64_t t = esp_timer_get_time();
        heap_caps_walk(MALLOC_CAP_8BIT, scrub_block, &s);
        scrub_heap_done(&s);
        t = esp_timer_get_time() - t;
        if (t > s_pass_max) s_pass_max = t;
        s_passes = pass;
        if (!s.full) break;     /* the walk reached the end of the last heap */
        if ((pass & 15) == 0) vTaskDelay(1);
    }
    return s.bytes;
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
 * stack of this task, all free RAM. Then the core starts again as at
 * boot, the profile locked. False: something did not stop. */
static bool lock_in_place(void)
{
    int64_t t0 = esp_timer_get_time();
    /* Phone 18: no download, no decode, before anything else goes */
    if (!p4_files_stop()) return false;
    /* Phone 19d: Tor's start (simulated in test builds) ends; a lent
     * shared block comes back (the wipe below asks for it too) */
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
    size_t z = scrub_free_heap();
    int64_t t2 = esp_timer_get_time();
    ESP_LOGI(TAG, "lock steps (ms after the start): events %lld, UI %lld, Wi-Fi %lld, core %lld, "
             "shared block %lld, RAM %lld",
             (long long)((te - t0) / 1000), (long long)((tu - t0) / 1000), (long long)((tw - t0) / 1000),
             (long long)((t1 - t0) / 1000), (long long)((tb - t0) / 1000), (long long)((t2 - t0) / 1000));
    if (ta >= 0) ESP_LOGI(TAG, "lock: the shared block (%u KB) zeroed in %lld ms",
                          (unsigned)(sg_mem_arena_size() / 1024), (long long)(ta / 1000));
    p4_platform_register();
    if (simplego_core_init() != 0) return false;
    if (sg_profile_boot() != SG_PROFILE_LOCKED) return false;
    simplego_core_mount_storage();
    ui_lock_rearm();
    int64_t t3 = esp_timer_get_time();
    ESP_LOGI(TAG, "locked in place in %lld ms: taken down %lld ms, %u KB free RAM zeroed in %lld ms "
             "(%u passes, the longest %lld us, a heap's lock held at most %lu us, in the heap at %p), the core "
             "again %lld ms", (long long)((t3 - t0) / 1000), (long long)((t1 - t0) / 1000), (unsigned)(z / 1024),
             (long long)((t2 - t1) / 1000), s_passes, (long long)s_pass_max,
             (unsigned long)(s_hold_max / esp_rom_get_cpu_ticks_per_us()), (void *)s_hold_heap,
             (long long)((t3 - t2) / 1000));
    mem_report("locked");
    p4_board_stream_log("while the profile was taken apart", t0);
    return true;
}

void app_main(void)
{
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
    /* the UI images stay packed in the app image; each is unpacked into
     * PSRAM when drawn (ui_img_cache.h) */
    ui_images_unpack();

    /* with the calculator on, nothing shows SimpleGo: black until the
     * calculator is drawn */
    bool locked = sg_profile_calc_enabled();
    if (p4_board_init(!locked) == ESP_OK && lvgl_port_lock(0)) {
        ui_images_start();          /* before anything draws an image */
        lvgl_port_unlock();
    }
    mem_report("board up");

    p4_platform_register();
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
        ESP_LOGI(TAG, "calculator after %lld ms", (long long)(esp_timer_get_time() / 1000));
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
            mem_report("unlocked");
        }
        /* Phone 19d: Argon2id has handed the shared block back: Tor's
         * start may borrow it until Tor is ready (p4_tor.h) */
        p4_tor_begin();

        /* contacts, ratchets and settings from NVS; arrays in PSRAM */
        if (simplego_core_load() != 0) {
            ESP_LOGE(TAG, "simplego_core_load failed");
            return;
        }
        p4_events_start();
        /* Phone 18: received files (pending ones back, loading by the rules) */
        p4_files_start();

        /* the chat list's last messages (SD), then the UI: setup or chats,
         * coming in over the calculator */
        sg_chat_summaries_load();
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
