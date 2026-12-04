/**
 * SimpleGo - smp_parser.h
 * Agent message parser interface
 *
 * Copyright (c) 2025-2026 Sascha Dämgen, IT and More Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef SMP_PARSER_H
#define SMP_PARSER_H

#include <stdbool.h>
#include "smp_types.h"

// Parse agent message (after SMP decryption). Answers an invitation with
// our confirmation. Returns -1 if an invitation could not be answered
// (the caller then leaves it unacknowledged on the relay), else 0.
int parse_agent_message(contact_t *contact, const uint8_t *plain, int plain_len);

// Message type constants
#define AGENT_MSG_CONFIRMATION  'C'
#define AGENT_MSG_INVITATION    'I'
#define AGENT_MSG_ENVELOPE      'M'
#define AGENT_MSG_RATCHET_KEY   'R'

#endif // SMP_PARSER_H
