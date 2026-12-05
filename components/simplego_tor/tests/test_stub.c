/* SPDX-License-Identifier: AGPL-3.0-only */
#include "sg_tor.h"
#include "sg_entropy.h"
#include "sg_time.h"
#include <assert.h>
#include <string.h>
#include <stdio.h>

static void check_open(const sg_transport_t *t, const char *host, uint16_t port,
                       const sg_stream_opts_t *opts, sg_stream_result_t expected)
{
    /* A non-NULL initial value detects a missing write to the output slot. */
    max_align_t marker;
    sg_stream_t *stream = (sg_stream_t *)(void *)&marker;
    assert(t->open(host, port, opts, &stream) == expected);
    assert(stream == NULL);
}

static void check_off(const sg_transport_t *t)
{
    sg_transport_status_t status = {
        .state = SG_TRANSPORT_STATE_READY, .progress = 100, .detail = "stale"
    };
    t->status(&status);
    assert(status.state == SG_TRANSPORT_STATE_OFF && status.progress == 0);
    assert(strcmp(status.detail, "Tor backend not implemented") == 0);
}

int main(void)
{
    const sg_transport_t *t = sg_tor_stub_transport();
    sg_stream_opts_t opts = {0};
    const uint8_t relay_id[SG_RELAY_ID_LEN] = {1};
    sg_stream_isolation_init(&opts.isolation, relay_id, SG_PURPOSE_MAIN, -1, 0);
    opts.connect_timeout_ms = 1000;
    uint8_t byte = 0;
    assert(t && t == sg_tor_stub_transport());
    assert(t->api_version == 1 && strcmp(t->name, "tor") == 0);
    check_off(t);
    check_open(t, "example.invalid", 5223, &opts, SG_STREAM_NOT_READY);
    check_open(t, "192.0.2.1", 5223, &opts, SG_STREAM_NOT_READY);
    check_open(t, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa.onion",
               5223, &opts, SG_STREAM_NOT_READY);
    assert(t->open("example.invalid", 5223, &opts, NULL) == SG_STREAM_ERR_ARG);
    check_open(t, NULL, 5223, &opts, SG_STREAM_ERR_ARG);
    check_open(t, "", 5223, &opts, SG_STREAM_ERR_ARG);
    check_open(t, "example.invalid", 0, &opts, SG_STREAM_ERR_ARG);
    check_open(t, "example.invalid", 5223, NULL, SG_STREAM_ERR_ARG);
    opts.connect_timeout_ms = SG_STREAM_TIMEOUT_MAX_MS + 1u;
    check_open(t, "example.invalid", 5223, &opts, SG_STREAM_ERR_ARG);
    opts.connect_timeout_ms = SG_STREAM_TIMEOUT_MAX_MS;
    check_open(t, "example.invalid", 5223, &opts, SG_STREAM_NOT_READY);
    opts.connect_timeout_ms = 0;
    check_open(t, "example.invalid", 5223, &opts, SG_STREAM_NOT_READY);
    assert(t->read(NULL, &byte, 1, 0) == SG_STREAM_ERR_ARG);
    assert(t->write(NULL, &byte, 1, 0) == SG_STREAM_ERR_ARG);
    assert(t->read(NULL, NULL, 0, 0) == 0);
    assert(t->write(NULL, NULL, 0, 0) == 0);
    t->cancel_opens(); t->shutdown(NULL); t->close(NULL); t->status(NULL);
    check_off(t);
    puts("PASS: unavailable transport foundation (API v1)");
    return 0;
}
