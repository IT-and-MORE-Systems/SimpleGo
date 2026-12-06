/**
 * SimpleGo - sg_netcount.c
 * Test builds (CONFIG_SIMPLEGO_TEST_NET_COUNT): every outgoing TCP
 * connection, UDP datagram (DNS, SNTP) and name lookup counted at lwIP's
 * entry points, wrapped at link time (CMakeLists.txt). Nothing about the
 * destination is kept or logged.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sdkconfig.h"

#if CONFIG_SIMPLEGO_TEST_NET_COUNT

#include <stdatomic.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "lwip/tcp.h"
#include "lwip/udp.h"
#include "lwip/dns.h"
#include "lwip/netdb.h"
#include "sg_netcount.h"

static atomic_uint s_tcp, s_udp, s_gai, s_dns;
static int64_t s_since;

err_t __real_tcp_connect(struct tcp_pcb *pcb, const ip_addr_t *ipaddr, u16_t port,
                         tcp_connected_fn connected);
err_t __wrap_tcp_connect(struct tcp_pcb *pcb, const ip_addr_t *ipaddr, u16_t port,
                         tcp_connected_fn connected)
{
    atomic_fetch_add(&s_tcp, 1);
    return __real_tcp_connect(pcb, ipaddr, port, connected);
}

err_t __real_udp_sendto(struct udp_pcb *pcb, struct pbuf *p, const ip_addr_t *dst_ip, u16_t dst_port);
err_t __wrap_udp_sendto(struct udp_pcb *pcb, struct pbuf *p, const ip_addr_t *dst_ip, u16_t dst_port)
{
    atomic_fetch_add(&s_udp, 1);
    return __real_udp_sendto(pcb, p, dst_ip, dst_port);
}

int __real_lwip_getaddrinfo(const char *nodename, const char *servname,
                            const struct addrinfo *hints, struct addrinfo **res);
int __wrap_lwip_getaddrinfo(const char *nodename, const char *servname,
                            const struct addrinfo *hints, struct addrinfo **res)
{
    atomic_fetch_add(&s_gai, 1);
    return __real_lwip_getaddrinfo(nodename, servname, hints, res);
}

err_t __real_dns_gethostbyname_addrtype(const char *hostname, ip_addr_t *addr,
                                        dns_found_callback found, void *callback_arg,
                                        u8_t dns_addrtype);
err_t __wrap_dns_gethostbyname_addrtype(const char *hostname, ip_addr_t *addr,
                                        dns_found_callback found, void *callback_arg,
                                        u8_t dns_addrtype)
{
    atomic_fetch_add(&s_dns, 1);
    return __real_dns_gethostbyname_addrtype(hostname, addr, found, callback_arg, dns_addrtype);
}

bool sg_netcount_line(const char *line)
{
    if (strcmp(line, "netcount reset") == 0) {
        atomic_store(&s_tcp, 0);
        atomic_store(&s_udp, 0);
        atomic_store(&s_gai, 0);
        atomic_store(&s_dns, 0);
        s_since = esp_timer_get_time();
        ESP_LOGW("NETCOUNT", "TEST: counts cleared");
        return true;
    }
    if (strcmp(line, "netcount") == 0) {
        ESP_LOGW("NETCOUNT", "TEST: in %lld s: tcp_connect %u, udp_sendto %u, getaddrinfo %u, dns_gethostbyname %u",
                 (esp_timer_get_time() - s_since) / 1000000, atomic_load(&s_tcp), atomic_load(&s_udp),
                 atomic_load(&s_gai), atomic_load(&s_dns));
        return true;
    }
    return false;
}

#endif /* CONFIG_SIMPLEGO_TEST_NET_COUNT */
