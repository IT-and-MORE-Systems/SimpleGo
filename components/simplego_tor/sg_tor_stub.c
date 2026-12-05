/* SPDX-License-Identifier: AGPL-3.0-only */
#include "sg_tor.h"
#include <string.h>

_Static_assert(SG_TRANSPORT_API_VERSION == 1, "Unsupported transport API");

static int stub_open(const char *host, uint16_t port,
                     const sg_stream_opts_t *opts, sg_stream_t **out)
{
    if (!out) return SG_STREAM_ERR_ARG;
    *out = NULL;
    if (!host || !*host || !port || !opts ||
        opts->connect_timeout_ms > SG_STREAM_TIMEOUT_MAX_MS)
        return SG_STREAM_ERR_ARG;
    return SG_STREAM_NOT_READY;
}

/* This stub never creates a stream. Nonzero-length I/O on it is invalid. */
static int stub_read(sg_stream_t *s, uint8_t *buf, size_t len, uint32_t timeout)
{
    (void)s; (void)buf; (void)timeout;
    return len == 0 ? 0 : SG_STREAM_ERR_ARG;
}
static int stub_write(sg_stream_t *s, const uint8_t *buf, size_t len, uint32_t timeout)
{
    (void)s; (void)buf; (void)timeout;
    return len == 0 ? 0 : SG_STREAM_ERR_ARG;
}
static void stub_shutdown(sg_stream_t *s) { (void)s; }
static void stub_close(sg_stream_t *s) { (void)s; }
static void stub_cancel(void) {}
static void stub_status(sg_transport_status_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->state = SG_TRANSPORT_STATE_OFF;
    memcpy(out->detail, "Tor backend not implemented", sizeof("Tor backend not implemented"));
}

static const sg_transport_t stub = {
    .api_version = SG_TRANSPORT_API_VERSION,
    .name = "tor",
    .open = stub_open,
    .read = stub_read,
    .write = stub_write,
    .shutdown = stub_shutdown,
    .close = stub_close,
    .cancel_opens = stub_cancel,
    .status = stub_status,
};

const sg_transport_t *sg_tor_stub_transport(void) { return &stub; }
