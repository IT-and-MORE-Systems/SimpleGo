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

/* For a test log, never a host: the operators the profile's relays
 * belong to (XFTP_OP_*), and the operator whose preset a server is (0:
 * none), by key hash and port. */
int xftp_policy_ops_used(void);
/* Phone 18f: where files are uploaded: the device's own servers if it has
 * any, else the presets of the operators the profile's relays belong to
 * (SimpleX's when none). Returns how many (at most cap). */
int xftp_policy_upload_servers(xftp_server_t *out, int cap);
int xftp_policy_preset_op(const xftp_server_t *srv);
/* the approvals: how many, and for each the operator whose preset its
 * shown host is (0: none) */
int xftp_policy_approvals(uint8_t *ops, int cap);
/* what kind of host approval i shows: 1 under simplex.im, 2 under
 * simplexonflux.com, 3 an onion, 4 an IP address, 5 another name, 0 none */
int xftp_policy_approval_kind(int i);
/* the server's first host is the shown host of an approval (index, -1) */
int xftp_policy_host_approval(const xftp_server_t *srv);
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
