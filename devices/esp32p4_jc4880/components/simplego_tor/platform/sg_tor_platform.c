/**
 * sg_tor_platform.c - the C services the Tor archive imports (#105)
 *
 * The production counterpart of the laboratory desk app's lab.c,
 * flash_owner.c and posix_ids.c (CONFIG_SIMPLEGO_TOR_PLATFORM): allocation
 * in PSRAM, the Guard state as NVS on its own partition, the tor_dir
 * partition if the image has one, priorities, the libc clock, resource
 * counters and the POSIX identity answers. No console, no lab rows.
 *
 * Every NVS operation on the Guard state and every access to tor_dir runs on
 * one owner task with an internal-RAM stack (Tor's threads have PSRAM
 * stacks). Guard state jobs are served before directory jobs.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sys/time.h>
#include "sdkconfig.h"
#include "esp_heap_caps.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

#define PSRAM (MALLOC_CAP_8BIT | MALLOC_CAP_SPIRAM)
#define INTERNAL (MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL)

/* ---- allocation ---------------------------------------------------------- */

/* Every Rust allocation of the archive goes to PSRAM (its global allocator).
 * #130: with a region (simplego_tor_set_arena) to the region only
 * (sg_tor_arena.c). */
extern void *sgtor_heap_alloc(size_t bytes, size_t align);
extern void sgtor_heap_free(void *p);
extern void *sgtor_heap_realloc(void *p, size_t bytes);
extern size_t sgtor_heap_largest_free(void);
extern void sgtor_heap_info(multi_heap_info_t *out);
void *lab_alloc(size_t bytes, size_t alignment) { return sgtor_heap_alloc(bytes, alignment); }
void lab_free(void *p) { sgtor_heap_free(p); }
/* #112: the heap's own realloc (in place when it can be: always for a
 * shrink; null keeps the old block), and the largest block a request of 1 MiB
 * or more must fit before it is tried. */
void *lab_realloc(void *p, size_t bytes) { return sgtor_heap_realloc(p, bytes); }
size_t lab_largest_free(void) { return sgtor_heap_largest_free(); }

/* The C libraries inside the archive (zstd, SQLite, ring; renamed by the
 * archive's build) allocate from PSRAM, counted. #130: from the region. */
static atomic_int_fast64_t c_now, c_peak, c_take;
static void c_add(int64_t d)
{
    int64_t now = atomic_fetch_add(&c_now, d) + d;
    int64_t p = atomic_load(&c_peak);
    while (now > p && !atomic_compare_exchange_weak(&c_peak, &p, now)) {}
    p = atomic_load(&c_take);
    while (now > p && !atomic_compare_exchange_weak(&c_take, &p, now)) {}
}
void *tor_c_malloc(size_t bytes)
{
    void *p = sgtor_heap_alloc(bytes, 0);
    if (p) c_add((int64_t)heap_caps_get_allocated_size(p));
    return p;
}
void *tor_c_calloc(size_t n, size_t bytes)
{
    size_t total;
    if (__builtin_mul_overflow(n, bytes, &total)) return NULL;
    void *p = sgtor_heap_alloc(total, 0);
    if (p) { memset(p, 0, total); c_add((int64_t)heap_caps_get_allocated_size(p)); }
    return p;
}
void *tor_c_realloc(void *old, size_t bytes)
{
    int64_t before = old ? (int64_t)heap_caps_get_allocated_size(old) : 0;
    void *p = sgtor_heap_realloc(old, bytes);
    if (p) c_add((int64_t)heap_caps_get_allocated_size(p) - before);
    else if (bytes == 0 && old) c_add(-before);
    return p;
}
void tor_c_free(void *p)
{
    if (!p) return;
    c_add(-(int64_t)heap_caps_get_allocated_size(p));
    sgtor_heap_free(p);
}
size_t tor_c_heap(size_t *out, size_t n)
{
    if (n < 2) return 0;
    int64_t now = atomic_load(&c_now);
    out[0] = now > 0 ? (size_t)now : 0;
    out[1] = (size_t)atomic_load(&c_peak);
    return 2;
}
size_t tor_c_heap_take(void)
{
    int64_t now = atomic_load(&c_now);
    int64_t p = atomic_exchange(&c_take, now);
    return p > 0 ? (size_t)p : 0;
}

/* ---- system ------------------------------------------------------------- */

extern unsigned sgtor_task_priority_cap(unsigned p);
void tor_lower_priority(void) { vTaskPrioritySet(NULL, tskIDLE_PRIORITY); }
/* #112: never above CONFIG_SIMPLEGO_TOR_TASK_PRIORITY. */
void tor_task_priority(unsigned p) { vTaskPrioritySet(NULL, sgtor_task_priority_cap(p)); }
unsigned tor_wdt_events(void) { return 0; }
void tor_stacks(unsigned phase) { (void)phase; }
void tor_set_libc_time(int64_t ms)
{
    struct timeval tv = {.tv_sec = ms / 1000, .tv_usec = (ms % 1000) * 1000};
    settimeofday(&tv, NULL);
}

/* Link changes (simplego_tor_network_changed): odd while the address is up. */
static atomic_uint s_epoch;
void sgtor_platform_net(bool up)
{
    unsigned e = atomic_load(&s_epoch);
    if ((e & 1u) != (up ? 1u : 0u)) atomic_fetch_add(&s_epoch, 1);
}
unsigned network_epoch(void) { return atomic_load(&s_epoch); }
/* The device decides about its own link; Tor never asks for a loss. */
int network_request_loss(void) { return -1; }
/* No RTC reading or laboratory start time: the clock comes from the floor. */
void desk_start_readings(int64_t *rtc_ms, int64_t *lab_ms) { *rtc_ms = 0; *lab_ms = 0; }
/* The lwIP counters are the device's (simplego_tor_status_set_net_counts). */
size_t netcount_totals(uint32_t *out, size_t n) { for (size_t i = 0; i < n; i++) out[i] = 0; return 0; }
size_t netcount_targets(uint32_t *ip, uint16_t *port, size_t n) { (void)ip; (void)port; (void)n; return 0; }

size_t tor_resources(int64_t *out, size_t n)
{
    if (n < 10) return 0;
    multi_heap_info_t in, ps;
    heap_caps_get_info(&in, INTERNAL);
    sgtor_heap_info(&ps);   /* #130: the region when Tor has one */
    out[0] = in.total_free_bytes; out[1] = in.minimum_free_bytes; out[2] = in.largest_free_block;
    out[3] = ps.total_free_bytes; out[4] = ps.minimum_free_bytes; out[5] = ps.largest_free_block;
    out[6] = heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    out[7] = uxTaskGetNumberOfTasks();
    out[8] = network_epoch();
    out[9] = 0;
    return 10;
}

/* ---- POSIX identities ----------------------------------------------------
 * One process, no user database: one fixed non-root identity, an empty
 * user and group database (the setuid check sees uid == euid). */
#define SG_TOR_UID 1000
unsigned getuid(void) { return SG_TOR_UID; }
unsigned geteuid(void) { return SG_TOR_UID; }
unsigned getgid(void) { return SG_TOR_UID; }
unsigned getegid(void) { return SG_TOR_UID; }
int getgroups(int size, unsigned *list) { (void)size; (void)list; return 0; }
static int none(void **result) { if (result) *result = NULL; return 0; }
int getpwuid_r(unsigned uid, void *pwd, char *buf, size_t len, void **result) { (void)uid; (void)pwd; (void)buf; (void)len; return none(result); }
int getpwnam_r(const char *name, void *pwd, char *buf, size_t len, void **result) { (void)name; (void)pwd; (void)buf; (void)len; return none(result); }
int getgrgid_r(unsigned gid, void *grp, char *buf, size_t len, void **result) { (void)gid; (void)grp; (void)buf; (void)len; return none(result); }
int getgrnam_r(const char *name, void *grp, char *buf, size_t len, void **result) { (void)name; (void)grp; (void)buf; (void)len; return none(result); }

/* ---- the flash owner ------------------------------------------------------ */

typedef int (*job_fn)(void *);
typedef struct { job_fn fn; void *arg; int rc; SemaphoreHandle_t done; } job_t;
static TaskHandle_t s_owner;
static QueueHandle_t s_high, s_low;
static SemaphoreHandle_t s_work;
static atomic_uint_least64_t n_jobs, n_state_sets, state_bytes, dir_erase_bytes, dir_write_bytes, dir_read_bytes,
    max_job_us, max_wait_us;

static void bump_max(atomic_uint_least64_t *m, uint64_t v)
{
    uint64_t old = atomic_load(m);
    while (v > old && !atomic_compare_exchange_weak(m, &old, v)) {}
}

static void owner_task(void *arg)
{
    (void)arg;
    for (;;) {
        job_t *j = NULL;
        xSemaphoreTake(s_work, portMAX_DELAY);
        if (xQueueReceive(s_high, &j, 0) != pdTRUE && xQueueReceive(s_low, &j, 0) != pdTRUE) continue;
        int64_t t = esp_timer_get_time();
        j->rc = j->fn(j->arg);
        bump_max(&max_job_us, esp_timer_get_time() - t);
        atomic_fetch_add(&n_jobs, 1);
        xSemaphoreGive(j->done);
    }
}

static int owner_start(void)
{
    static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
    static bool starting;
    portENTER_CRITICAL(&mux);
    bool first = !starting;
    starting = true;
    portEXIT_CRITICAL(&mux);
    if (!first) {
        while (!s_owner) vTaskDelay(1);
        return 0;
    }
    s_high = xQueueCreate(4, sizeof(job_t *));
    s_low = xQueueCreate(4, sizeof(job_t *));
    s_work = xSemaphoreCreateCounting(8, 0);
    if (!s_high || !s_low || !s_work) return -1;
    TaskHandle_t h = NULL;
    if (xTaskCreatePinnedToCore(owner_task, "sgtorflash", 4096, NULL, 6, &h, 0) != pdPASS) return -2;
    s_owner = h;
    return 0;
}

static int run(job_fn fn, void *arg, bool urgent)
{
    if (!s_owner && owner_start() != 0) return ESP_ERR_INVALID_STATE;
    if (xTaskGetCurrentTaskHandle() == s_owner) return fn(arg);
    job_t j = {.fn = fn, .arg = arg, .rc = -1, .done = xSemaphoreCreateBinary()};
    if (!j.done) return ESP_ERR_NO_MEM;
    job_t *p = &j;
    int64_t t = esp_timer_get_time();
    if (xQueueSend(urgent ? s_high : s_low, &p, portMAX_DELAY) != pdTRUE) { vSemaphoreDelete(j.done); return ESP_FAIL; }
    xSemaphoreGive(s_work);
    xSemaphoreTake(j.done, portMAX_DELAY);
    bump_max(&max_wait_us, esp_timer_get_time() - t);
    vSemaphoreDelete(j.done);
    return j.rc;
}

/* ---- the Guard state: NVS on its own partition (any data subtype) ---- */
#define STATE_LABEL CONFIG_SIMPLEGO_TOR_STATE_PARTITION
static nvs_handle_t s_state;
static bool s_mounted;
typedef struct { bool provision; } mount_args;
static int do_mount(void *a)
{
    bool provision = ((mount_args *)a)->provision;
    const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, STATE_LABEL);
    if (!p || p->size < 3 * 4096) return ESP_ERR_NOT_FOUND;
    if (s_state) { nvs_close(s_state); s_state = 0; }
    if (s_mounted) {
        esp_err_t err = nvs_flash_deinit_partition(STATE_LABEL);
        if (err != ESP_OK) return err;
        s_mounted = false;
    }
    /* By pointer: NVS's own lookup wants the NVS subtype; this partition may
     * have its own (SimpleGo Phone: 0x43). */
    esp_err_t err = nvs_flash_init_partition_ptr(p);
    if (err != ESP_OK) return err;
    s_mounted = true;
    if (!provision) {
        /* Never provisions on its own: a missing state stays missing. */
        nvs_handle_t existing;
        err = nvs_open_from_partition(STATE_LABEL, "arti", NVS_READONLY, &existing);
        if (err != ESP_OK) return err;
        nvs_close(existing);
    }
    return nvs_open_from_partition(STATE_LABEL, "arti", NVS_READWRITE, &s_state);
}
int state_mount(bool provision) { mount_args a = {provision}; return run(do_mount, &a, true); }

typedef struct { uint8_t *out; size_t *len; } get_args;
static int do_get(void *a) { get_args *g = a; return nvs_get_blob(s_state, "snapshot", g->out, g->len); }
int state_get(uint8_t *out, size_t *len) { get_args a = {out, len}; return run(do_get, &a, true); }

typedef struct { const uint8_t *bytes; size_t len; } set_args;
static int do_set(void *a)
{
    set_args *s = a;
    atomic_fetch_add(&n_state_sets, 1);
    atomic_fetch_add(&state_bytes, s->len);
    return nvs_set_blob(s_state, "snapshot", s->bytes, s->len);
}
int state_set(const uint8_t *bytes, size_t len) { set_args a = {bytes, len}; return run(do_set, &a, true); }
static int do_commit(void *a) { (void)a; return nvs_commit(s_state); }
int state_commit(void) { return run(do_commit, NULL, true); }

typedef struct { size_t used, free_entries; } stats_args;
static int do_stats(void *a)
{
    stats_args *s = a;
    nvs_stats_t st;
    esp_err_t rc = nvs_get_stats(STATE_LABEL, &st);
    if (rc == ESP_OK) { s->used = st.used_entries; s->free_entries = st.free_entries; }
    return rc;
}
int state_stats(size_t *used, size_t *free_entries)
{
    stats_args a = {0, 0};
    int rc = run(do_stats, &a, true);
    *used = a.used;
    *free_entries = a.free_entries;
    return rc;
}

/* tor-persist's gate hooks are unused by the live client. */
void gate_set_begin(size_t len) { (void)len; }
void gate_set_end(void) {}

/* ---- tor_dir: the directory slots in flash, if the image has the partition ---- */
static const esp_partition_t *dir_part(void)
{
    static const esp_partition_t *p;
    static bool looked;
    if (!looked) {
        p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "tor_dir");
        looked = true;
    }
    return p && p->size >= 2 * 1024 * 1024 ? p : NULL;
}
uint32_t tor_dir_size(void) { const esp_partition_t *p = dir_part(); return p ? (uint32_t)p->size : 0; }

typedef struct { uint32_t off; void *buf; size_t len; } io_args;
/* PSRAM buffers move in 2 KB pieces: esp_flash bounces an external-RAM buffer
 * through an internal one; small pieces keep the internal RAM peak low. */
#define DIR_IO_PIECE 2048
static int do_read(void *a)
{
    io_args *r = a;
    const esp_partition_t *p = dir_part();
    if (!p) return ESP_ERR_NOT_FOUND;
    atomic_fetch_add(&dir_read_bytes, r->len);
    for (size_t done = 0; done < r->len;) {
        size_t n = r->len - done < DIR_IO_PIECE ? r->len - done : DIR_IO_PIECE;
        esp_err_t rc = esp_partition_read(p, r->off + done, (uint8_t *)r->buf + done, n);
        if (rc != ESP_OK) return rc;
        done += n;
    }
    return ESP_OK;
}
static int do_erase(void *a)
{
    io_args *r = a;
    const esp_partition_t *p = dir_part();
    if (!p) return ESP_ERR_NOT_FOUND;
    esp_err_t rc = esp_partition_erase_range(p, r->off, r->len);
    if (rc == ESP_OK) atomic_fetch_add(&dir_erase_bytes, r->len);
    return rc;
}
static int do_write(void *a)
{
    io_args *r = a;
    const esp_partition_t *p = dir_part();
    if (!p) return ESP_ERR_NOT_FOUND;
    for (size_t done = 0; done < r->len;) {
        size_t n = r->len - done < DIR_IO_PIECE ? r->len - done : DIR_IO_PIECE;
        esp_err_t rc = esp_partition_write(p, r->off + done, (const uint8_t *)r->buf + done, n);
        if (rc != ESP_OK) return rc;
        done += n;
        atomic_fetch_add(&dir_write_bytes, n);
    }
    return ESP_OK;
}
int tor_dir_read(uint32_t off, void *buf, size_t len) { io_args a = {off, buf, len}; return run(do_read, &a, false); }
int tor_dir_erase(uint32_t off, size_t len) { io_args a = {off, NULL, len}; return run(do_erase, &a, false); }
int tor_dir_write(uint32_t off, const void *buf, size_t len) { io_args a = {off, (void *)buf, len}; return run(do_write, &a, false); }

/* jobs, state sets, state bytes, dir erase bytes, dir write bytes, dir read
 * bytes, max job us, max state set us (not kept: -1), max caller wait us,
 * denied (0), owner stack low water, most-erased block (not kept: -1) */
size_t flash_owner_stats(int64_t *out, size_t n)
{
    if (n < 12) return 0;
    out[0] = atomic_load(&n_jobs); out[1] = atomic_load(&n_state_sets); out[2] = atomic_load(&state_bytes);
    out[3] = atomic_load(&dir_erase_bytes); out[4] = atomic_load(&dir_write_bytes); out[5] = atomic_load(&dir_read_bytes);
    out[6] = atomic_load(&max_job_us); out[7] = -1; out[8] = atomic_load(&max_wait_us);
    out[9] = 0; out[10] = s_owner ? (int64_t)uxTaskGetStackHighWaterMark(s_owner) : -1; out[11] = -1;
    return 12;
}
