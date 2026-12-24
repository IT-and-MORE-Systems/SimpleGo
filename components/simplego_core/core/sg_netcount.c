/**
 * SimpleGo - sg_netcount.c
 * Test builds (CONFIG_SIMPLEGO_TEST_NET_COUNT): every outgoing TCP
 * connection, UDP datagram (DNS, SNTP) and name lookup counted at lwIP's
 * entry points, wrapped at link time (CMakeLists.txt). Nothing about the
 * destination is kept or logged. Phone 27c: TCP bytes both ways, keep-alive
 * probes, and a cut of one remote port (netbytes, netcut).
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
#include "smp_tasks.h"      /* smp_tasks_pings_sent */
#include <stdio.h>
#include "lwip/pbuf.h"
#include "lwip/ip4.h"

static atomic_uint s_tcp, s_udp, s_gai, s_dns;
static int64_t s_since;

/* Phone 19t: the leak counters (sg_netleaks.h); from 0 again only by
 * sg_netleaks_reset() and the lock's reset of the core's static state */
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

void sg_netleaks_reset(void)
{
    atomic_store(&s_leak_tcp, 0);
    atomic_store(&s_leak_dns, 0);
    atomic_store(&s_leak_udp, 0);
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
/* Phone 27c: the device's TCP bytes as a carrier counts them (IPv4 header,
 * TCP header and data, both ways), lwIP's keep-alive probes, and a cut of
 * every TCP connection to one remote port (both directions dropped at the
 * IP layer: a dead path, nothing answers, nothing is closed). Wrapped:
 * ip4_input, ip4_output_if, tcp_keepalive. No address is kept. */
static atomic_uint s_in_bytes, s_in_pkts, s_out_bytes, s_out_pkts, s_ka_probes;
static atomic_uint s_cut_port, s_cut_in, s_cut_out;
static int64_t s_bytes_since;

static uint16_t be16(const uint8_t *b) { return (uint16_t)((b[0] << 8) | b[1]); }

err_t __real_ip4_input(struct pbuf *p, struct netif *inp);
err_t __wrap_ip4_input(struct pbuf *p, struct netif *inp)
{
    if (p && p->len >= 20) {
        const uint8_t *ip = (const uint8_t *)p->payload;
        unsigned ihl = (ip[0] & 0x0fu) * 4u;
        if ((ip[0] >> 4) == 4 && ip[9] == 6 && ihl >= 20 && p->len >= ihl + 4) {
            uint16_t src_port = be16(ip + ihl);
            unsigned cut = atomic_load(&s_cut_port);
            if (cut && src_port == cut) {
                atomic_fetch_add(&s_cut_in, 1);
                pbuf_free(p);           /* ip4_input owns p */
                return ERR_OK;
            }
            atomic_fetch_add(&s_in_bytes, be16(ip + 2));
            atomic_fetch_add(&s_in_pkts, 1);
        }
    }
    return __real_ip4_input(p, inp);
}

err_t __real_ip4_output_if(struct pbuf *p, const ip4_addr_t *src, const ip4_addr_t *dest, u8_t ttl,
                           u8_t tos, u8_t proto, struct netif *netif);
err_t __wrap_ip4_output_if(struct pbuf *p, const ip4_addr_t *src, const ip4_addr_t *dest, u8_t ttl,
                           u8_t tos, u8_t proto, struct netif *netif)
{
    if (p && proto == 6 && p->len >= 4) {
        uint16_t dst_port = be16((const uint8_t *)p->payload + 2);
        unsigned cut = atomic_load(&s_cut_port);
        if (cut && dst_port == cut) {
            atomic_fetch_add(&s_cut_out, 1);
            return ERR_OK;              /* dropped; the caller still owns p */
        }
        atomic_fetch_add(&s_out_bytes, (unsigned)p->tot_len + 20u);
        atomic_fetch_add(&s_out_pkts, 1);
    }
    return __real_ip4_output_if(p, src, dest, ttl, tos, proto, netif);
}

struct tcp_pcb;
err_t __real_tcp_keepalive(struct tcp_pcb *pcb);
err_t __wrap_tcp_keepalive(struct tcp_pcb *pcb)
{
    atomic_fetch_add(&s_ka_probes, 1);
    return __real_tcp_keepalive(pcb);
}

static bool netbytes_line(const char *line)
{
    if (strcmp(line, "netbytes reset") == 0) {
        atomic_store(&s_in_bytes, 0);
        atomic_store(&s_in_pkts, 0);
        atomic_store(&s_out_bytes, 0);
        atomic_store(&s_out_pkts, 0);
        atomic_store(&s_ka_probes, 0);
        s_bytes_since = esp_timer_get_time();
        ESP_LOGW("NETCOUNT", "TEST: netbytes cleared (pings sent so far %lu)",
                 (unsigned long)smp_tasks_pings_sent());
        return true;
    }
    if (strcmp(line, "netbytes") == 0) {
        unsigned in = atomic_load(&s_in_bytes), out = atomic_load(&s_out_bytes);
        ESP_LOGW("NETCOUNT", "TEST: netbytes in %lld s: tcp up %u B / %u pkts, down %u B / %u pkts, "
                 "both %u B, keep-alive probes %u, pings sent total %lu",
                 (esp_timer_get_time() - s_bytes_since) / 1000000, out, atomic_load(&s_out_pkts), in,
                 atomic_load(&s_in_pkts), in + out, atomic_load(&s_ka_probes),
                 (unsigned long)smp_tasks_pings_sent());
        return true;
    }
    unsigned port = 0;
    if (strcmp(line, "netcut off") == 0) {
        atomic_store(&s_cut_port, 0);
        ESP_LOGW("NETCOUNT", "TEST: netcut off (dropped in %u, out %u)", atomic_load(&s_cut_in),
                 atomic_load(&s_cut_out));
        return true;
    }
    if (sscanf(line, "netcut %u", &port) == 1 && port > 0 && port < 65536) {
        atomic_store(&s_cut_in, 0);
        atomic_store(&s_cut_out, 0);
        atomic_store(&s_cut_port, port);
        ESP_LOGW("NETCOUNT", "TEST: netcut on: TCP to and from remote port %u dropped", port);
        return true;
    }
    return false;
}

bool sg_netcount_line(const char *line)
{
    if (netbytes_line(line)) return true;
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

void sg_netleaks_reset(void)
{
}

#endif
