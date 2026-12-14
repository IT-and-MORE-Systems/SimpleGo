/**
 * SimpleGo - p4_console.h
 * Phone 19t: standard output and standard error never fail, also without a
 * USB host (the Tor archive's Rust code aborts on a failed write to stderr).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef P4_CONSOLE_H
#define P4_CONSOLE_H

/** Once, first in app_main: descriptors 1 and 2 to a forwarding VFS */
void p4_console_harden(void);

#endif /* P4_CONSOLE_H */
