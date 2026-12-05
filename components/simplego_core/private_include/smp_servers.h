/**
 * SimpleGo - smp_servers.h
 * Multi-server management with single active server selection
 *
 * Three operator categories (visual grouping only):
 *   - SimpleGo (default active)
 *   - SimpleX Chat
 *   - Flux
 *   - Custom (user-added)
 *
 * One server active at a time (radio-button model).
 * Server switch takes effect on next reboot until Queue Rotation
 * is implemented.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef SMP_SERVERS_H
#define SMP_SERVERS_H

#include <stdint.h>
#include <stdbool.h>
#include "simplego_core.h"   // smp_server_t, SMP_OP_*, the UI part of the API

// ============== Constants ==============

#define MAX_SMP_SERVERS     32
#define MAX_SMP_OPERATORS   4

// Server capability bitmask (what a server CAN do)
#define SMP_SERVER_ROLE_STORAGE  0x01
#define SMP_SERVER_ROLE_PROXY    0x02
#define SMP_SERVER_ROLE_ALL      0x03

// Operator IDs SMP_OP_*: simplego_core.h

// ============== Operator Structure ==============

typedef struct {
    uint8_t id;             // SMP_OP_SIMPLEX / FLUX / SIMPLEGO / CUSTOM
    char name[16];          // "SimpleX", "Flux", "SimpleGo", "Custom"
    uint8_t enabled;        // Visual grouping: 1 = show in UI
} smp_operator_t;

// Server structure smp_server_t: simplego_core.h

// ============== Server API ==============

void smp_servers_init(void);
smp_server_t *smp_servers_find_by_host(const char *host);
int smp_servers_add_custom(const char *host, uint16_t port, const uint8_t *key_hash);
void smp_servers_save(void);

// Active server: smp_servers_get_active, _get_active_index, _set_active
// (simplego_core.h)
// Test builds: true if CONFIG_SIMPLEGO_TEST_RELAY replaces the active relay
bool smp_servers_test_relay_set(void);

// Per-operator server counts (for UI)
int smp_servers_count_for_operator(uint8_t op_id);

// ============== Operator API ==============

int smp_operators_count(void);
smp_operator_t *smp_operators_get(uint8_t op_id);

#endif // SMP_SERVERS_H
