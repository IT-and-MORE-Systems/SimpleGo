/**
 * SimpleGo - p4_console.c
 * Phone 19t: standard output and standard error never fail (p4_console.h).
 *
 * The console is the USB Serial/JTAG port. Its write returns -1 (EIO)
 * whenever no USB host is seen: always on a phone without a cable, and for
 * a moment now and then with one. C code ignores that; the Tor archive's Rust
 * code does not: a failed write to stderr panics and aborts (Phone 19t run
 * A: "failed printing to stderr: I/O error (os error 5)"). File descriptors 1
 * and 2 are moved to a small VFS that hands every write to the console and
 * reports it as written, whatever the console did with it.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "p4_console.h"

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "esp_log.h"
#include "esp_vfs.h"

static const char *TAG = "P4_CON";

#define SGCON_PATH  "/dev/sgcon"

static int s_real = -1;     /* the console's own descriptor */

static ssize_t con_write(int fd, const void *data, size_t size)
{
    (void)fd;
    if (s_real >= 0 && size) (void)write(s_real, data, size);
    return (ssize_t)size;
}

static int con_open(const char *path, int flags, int mode)
{
    (void)path;
    (void)flags;
    (void)mode;
    return 0;
}

static int con_close(int fd)
{
    (void)fd;
    return 0;
}

static int con_fstat(int fd, struct stat *st)
{
    (void)fd;
    memset(st, 0, sizeof(*st));
    st->st_mode = S_IFCHR;
    return 0;
}

static const esp_vfs_t s_vfs = {
    .flags = ESP_VFS_FLAG_DEFAULT,
    .write = con_write,
    .open = con_open,
    .close = con_close,
    .fstat = con_fstat,
};

void p4_console_harden(void)
{
    s_real = open("/dev/console", O_WRONLY);
    if (s_real < 0) {
        ESP_LOGW(TAG, "no console to forward to: unchanged");
        return;
    }
    if (esp_vfs_register(SGCON_PATH, &s_vfs, NULL) != ESP_OK) {
        ESP_LOGW(TAG, "no forwarding file system: unchanged");
        return;
    }
    fflush(stdout);
    fflush(stderr);
    /* the lowest free descriptor is taken: 1, then 2 */
    int ok = 0;
    for (int want = 1; want <= 2; want++) {
        close(want);
        int fd = open(SGCON_PATH, O_WRONLY);
        if (fd == want) ok++;
        else if (fd >= 0) close(fd);
    }
    ESP_LOGI(TAG, "standard output and error forwarded (%d of 2): writes never fail", ok);
}
