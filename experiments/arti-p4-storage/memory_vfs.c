/* Private SQLite pager for the offline #023 laboratory. No file handles exist. */
#include "sqlite3.h"
#include <stdlib.h>
#include <sys/time.h>

#ifdef ESP_PLATFORM
#include <unistd.h>
#include "bootloader_random.h"
#include "esp_random.h"

static int entropy_ready;

/* Called once by the standalone app before starting Rust or any SQLite users.
 * This application owns the SAR ADC for its lifetime. */
void lab_storage_start(void)
{
    bootloader_random_enable();
    entropy_ready = 1;
}
#elif defined(_WIN32)
#include <windows.h>
#include <bcrypt.h>
#else
#error "Unsupported laboratory platform"
#endif

static int reject_open(sqlite3_vfs *v, const char *path, sqlite3_file *file, int flags, int *out)
{
    (void)v; (void)path; (void)flags;
    if (out) *out = 0;
    file->pMethods = NULL;
    return SQLITE_CANTOPEN;
}

static int reject_delete(sqlite3_vfs *v, const char *path, int sync)
{
    (void)v; (void)path; (void)sync;
    return SQLITE_IOERR_DELETE;
}

static int reject_access(sqlite3_vfs *v, const char *path, int flags, int *out)
{
    (void)v; (void)path; (void)flags;
    *out = 0;
    return SQLITE_IOERR_ACCESS;
}

static int reject_path(sqlite3_vfs *v, const char *path, int size, char *out)
{
    (void)v; (void)path;
    if (size > 0) out[0] = 0;
    return SQLITE_CANTOPEN;
}

static int random_bytes(sqlite3_vfs *v, int n, char *out)
{
    (void)v;
    if (n <= 0) return 0;
#ifdef ESP_PLATFORM
    esp_fill_random(out, (size_t)n);
#else
    if (BCryptGenRandom(NULL, (PUCHAR)out, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
        abort();
#endif
    return n;
}

static int sleep_us(sqlite3_vfs *v, int us)
{
    (void)v;
    if (us <= 0) return 0;
#ifdef ESP_PLATFORM
    if (usleep((useconds_t)us) != 0) abort();
#else
    Sleep((DWORD)(((unsigned)us + 999u) / 1000u));
#endif
    return us;
}

static int julian_ms(sqlite3_vfs *v, sqlite3_int64 *out)
{
    (void)v;
    struct timeval tv;
    if (gettimeofday(&tv, NULL) != 0) return SQLITE_IOERR;
    /* SQLite's Julian-day epoch, expressed in milliseconds at the Unix epoch. */
    *out = 210866760000000LL + (sqlite3_int64)tv.tv_sec * 1000 + tv.tv_usec / 1000;
    return SQLITE_OK;
}

static int julian_days(sqlite3_vfs *v, double *out)
{
    sqlite3_int64 ms;
    int rc = julian_ms(v, &ms);
    if (rc == SQLITE_OK) *out = ms / 86400000.0;
    return rc;
}

static sqlite3_vfs memory_only = {
    .iVersion = 2,
    .szOsFile = sizeof(sqlite3_file),
    .mxPathname = 256,
    .zName = "lab-memory-only",
    .xOpen = reject_open,
    .xDelete = reject_delete,
    .xAccess = reject_access,
    .xFullPathname = reject_path,
    .xRandomness = random_bytes,
    .xSleep = sleep_us,
    .xCurrentTime = julian_days,
    .xCurrentTimeInt64 = julian_ms,
};

int sqlite3_os_init(void)
{
#ifdef ESP_PLATFORM
    if (!entropy_ready) return SQLITE_ERROR;
#endif
    return sqlite3_vfs_register(&memory_only, 1);
}

int sqlite3_os_end(void)
{
    return sqlite3_vfs_unregister(&memory_only);
}
