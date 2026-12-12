#pragma once
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Web access policy (CODE_REVIEW 2026-12-12, Lin decision):
 * config read/write endpoints are reachable only through the setup
 * AP interface while Web (AP) mode is actually running. STA/LAN
 * clients may only view the dashboard/status (read-only); config
 * writes from LAN get HTTP 403. The decision uses BOTH socket
 * addresses so a home LAN that happens to use 192.168.4.0/24 cannot
 * spoof AP origin: the local (destination) address must be the AP
 * gateway itself, which only AP-interface traffic can target.
 * IPv4 values are host order: (a<<24)|(b<<16)|(c<<8)|d. */

#define WEB_AP_GATEWAY_IPV4  0xC0A80401U /* 192.168.4.1 */
#define WEB_AP_SUBNET_IPV4   0xC0A80400U /* 192.168.4.0/24 */
#define WEB_AP_SUBNET_MASK   0xFFFFFF00U

static inline bool web_access_config_allowed(bool ap_running,
                                             uint32_t local_ipv4,
                                             uint32_t peer_ipv4)
{
    if (!ap_running) return false; /* Web mode off: nobody may configure */
    if (local_ipv4 != WEB_AP_GATEWAY_IPV4) return false; /* via STA/LAN */
    if ((peer_ipv4 & WEB_AP_SUBNET_MASK) != WEB_AP_SUBNET_IPV4) return false;
    uint32_t host = peer_ipv4 & 0xFFU;
    return host != 0U && host != 1U && host != 255U; /* net/gateway/bcast */
}
#ifdef __cplusplus
}
#endif
