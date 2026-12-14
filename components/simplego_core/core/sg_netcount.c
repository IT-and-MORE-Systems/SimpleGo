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
#include <stdbool.h>
#include <stdint.h>
#include "sg_netleaks.h"

#if CONFIG_SIMPLEGO_TEST_NET_COUNT || CONFIG_SIMPLEGO_NET_LEAK_COUNT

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

/* Phone 19t: the leak counters (sg_netleaks.h), never reset */
static atomic_uint s_leak_tcp, s_leak_dns, s_leak_udp;
static sg_netleaks_is_tor_fn s_is_tor;

void sg_netleaks_set_classifier(sg_netleaks_is_tor_fn fn)
{
    s_is_tor = fn;
}

void sg_netleaks_get(uint32_t *tcp_not_tor, uint32_t *dns, uint32_t *udp_other)
{
    if (tcp_not_tor) *tcp_not_tor = atomic_load(&s_leak_tcp);
    if (dns) *dns = atomic_load(&s_leak_dns);
    if (udp_other) *udp_other = atomic_load(&s_leak_udp);
}

err_t __real_tcp_connect(struct tcp_pcb *pcb, const ip_addr_t *ipaddr, u16_t port,
                         tcp_connected_fn connected);
err_t __wrap_tcp_connect(struct tcp_pcb *pcb, const ip_addr_t *ipaddr, u16_t port,
                         tcp_connected_fn connected)
{
    atomic_fetch_add(&s_tcp, 1);
    sg_netleaks_is_tor_fn is_tor = s_is_tor;
    if (!ipaddr || !IP_IS_V4(ipaddr) || !is_tor || !is_tor(ip_2_ip4(ipaddr)->addr, port))
        atomic_fetch_add(&s_leak_tcp, 1);
    return __real_tcp_connect(pcb, ipaddr, port, connected);
}

err_t __real_udp_sendto(struct udp_pcb *pcb, struct pbuf *p, const ip_addr_t *dst_ip, u16_t dst_port);
err_t __wrap_udp_sendto(struct udp_pcb *pcb, struct pbuf *p, const ip_addr_t *dst_ip, u16_t dst_port)
{
    atomic_fetch_add(&s_udp, 1);
    if (dst_port != 67) atomic_fetch_add(&s_leak_udp, 1);   /* DHCP goes through udp_sendto_if */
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
    atomic_fetch_add(&s_leak_dns, 1);
    return __real_dns_gethostbyname_addrtype(hostname, addr, found, callback_arg, dns_addrtype);
}

#if CONFIG_SIMPLEGO_TEST_NET_COUNT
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

#else /* no counter in this build */

void sg_netleaks_set_classifier(sg_netleaks_is_tor_fn fn)
{
    (void)fn;
}

void sg_netleaks_get(uint32_t *tcp_not_tor, uint32_t *dns, uint32_t *udp_other)
{
    if (tcp_not_tor) *tcp_not_tor = 0;
    if (dns) *dns = 0;
    if (udp_other) *udp_other = 0;
}

#endif
