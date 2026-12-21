/**
 * SimpleGo - sg_keepalive.c
 * Phone 27c: the PING interval and the TCP keep-alive an App sets
 * (simplego_core.h, "CONNECTION HEALTH"; the rule in smp_keepalive.h)
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "simplego_core.h"
#include "smp_keepalive.h"
#include "smp_tasks.h"
#include "sg_transport_direct.h"

#include "esp_log.h"

static const char *TAG = "KEEPALIVE";

void simplego_core_keepalive_defaults(sg_keepalive_t *out)
{
    if (out) smp_keepalive_defaults(out);
}

int simplego_core_set_keepalive(const sg_keepalive_t *ka)
{
    int rc = smp_keepalive_check(ka);
    if (rc != SG_KEEPALIVE_OK) {
        ESP_LOGW(TAG, "refused (%d): nothing changed", rc);
        return rc;
    }
    smp_tasks_set_ping_idle(ka->ping_idle_s);
    sg_transport_direct_set_keepalive(ka->tcp_idle_s, ka->tcp_intvl_s, ka->tcp_cnt);
    ESP_LOGI(TAG, "PING after %lu s idle, TCP keep-alive %lu/%lu/%lu (a dead path found within %lu s)",
             (unsigned long)ka->ping_idle_s, (unsigned long)ka->tcp_idle_s,
             (unsigned long)ka->tcp_intvl_s, (unsigned long)ka->tcp_cnt,
             (unsigned long)smp_ka_tcp_dead_s(ka->tcp_idle_s, ka->tcp_intvl_s, ka->tcp_cnt));
    return SG_KEEPALIVE_OK;
}

void simplego_core_get_keepalive(sg_keepalive_t *out)
{
    if (!out) return;
    out->ping_idle_s = smp_tasks_ping_idle();
    sg_transport_direct_get_keepalive(&out->tcp_idle_s, &out->tcp_intvl_s, &out->tcp_cnt);
}
