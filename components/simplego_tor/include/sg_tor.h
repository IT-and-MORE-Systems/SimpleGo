/* SPDX-License-Identifier: AGPL-3.0-only */
#ifndef SG_TOR_H
#define SG_TOR_H
#include "sg_transport.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Foundation only: returns a static, immutable, unavailable transport.
 * No network access, no crypto and no runtime lifecycle yet.
 * Do not register this stub in production device code. */
const sg_transport_t *sg_tor_stub_transport(void);
#ifdef __cplusplus
}
#endif
#endif
