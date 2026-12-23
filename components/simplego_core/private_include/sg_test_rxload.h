/**
 * SimpleGo - sg_test_rxload.h
 * Phone 32, test builds: further receiving connections beside the main one
 * (core/sg_test_rxload.c, CONFIG_SIMPLEGO_TEST_RX_LOAD).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_TEST_RXLOAD_H
#define SG_TEST_RXLOAD_H

#include <stdbool.h>

/** True if line was "rxload ..." or "storewrites [reset]" */
bool sg_rxload_line(const char *line);

/** The core stops (smp_tasks_stop, every stream is shut down already): the
 *  test's tasks end and are deleted. Their queues stay on the relay (their
 *  number is logged). 0, or -1 if a task did not end. */
int sg_rxload_stop(void);

#endif /* SG_TEST_RXLOAD_H */
