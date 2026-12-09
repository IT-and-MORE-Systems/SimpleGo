/**
 * SimpleGo - xftp_policy.h
 * Which XFTP servers files may come from without asking (xftp_policy.c)
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef XFTP_POLICY_H
#define XFTP_POLICY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sg_xftp.h"
#include "xftp_descr.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XFTP_OP_SIMPLEX     0x1
#define XFTP_OP_FLUX        0x2
#define XFTP_APPROVED_MAX   64          /* 2 KB in the profile's records */
#define XFTP_POLICY_KEY     "xftp_ok"

/* Tor mode: any server; else own and preset servers and approved ones */
bool xftp_policy_allowed(const xftp_server_t *srv, bool tor);
bool xftp_policy_known(const xftp_server_t *srv);
bool xftp_policy_approved(const xftp_server_t *srv);
int  xftp_policy_approve(const xftp_server_t *srv);
/* SHA-256 over key hash, port and hosts: what an approval stores */
void xftp_policy_identity(const xftp_server_t *srv, uint8_t out[32]);
/* forget the loaded approvals (they are read again from the profile) */
void xftp_policy_wipe(void);

/* Where approvals are kept (the device: the profile's sealed records). */
typedef struct {
    bool (*load)(uint8_t *buf, size_t cap, size_t *len);
    bool (*save)(const uint8_t *buf, size_t len);
} xftp_policy_store_t;

/* tests */
void xftp_policy_set_store(const xftp_policy_store_t *st);
void xftp_policy_set_operators(int op_mask);   /* -1: from the relay list */
void xftp_policy_set_own(const char *list);    /* NULL: the Kconfig list */

#ifdef __cplusplus
}
#endif

#endif /* XFTP_POLICY_H */
