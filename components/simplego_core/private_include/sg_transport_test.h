/**
 * SimpleGo - sg_transport_test.h
 * The fault-injecting test transport (CONFIG_SIMPLEGO_TEST_TRANSPORT):
 * see sg_transport_test.c for its console commands. Test builds only.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_TRANSPORT_TEST_H
#define SG_TRANSPORT_TEST_H

#include <stdbool.h>
#include "sg_transport.h"

/** The test transport's table (wraps the direct transport, name "tor"). */
const sg_transport_t *sg_test_transport(void);

/** A serial console line "tt ...". True if it was one. */
bool sg_test_transport_line(const char *line);

#endif /* SG_TRANSPORT_TEST_H */
