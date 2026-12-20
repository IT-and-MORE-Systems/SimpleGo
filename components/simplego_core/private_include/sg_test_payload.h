/**
 * SimpleGo - sg_test_payload.h
 * Phone 27, test builds: the serial console's limit and App payload lines
 * (core/sg_test_payload.c).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_TEST_PAYLOAD_H
#define SG_TEST_PAYLOAD_H

#include <stdbool.h>

/** True if line was one of "msgtest ..." or "apptest ..." */
bool sg_test_payload_line(const char *line);

#endif /* SG_TEST_PAYLOAD_H */
