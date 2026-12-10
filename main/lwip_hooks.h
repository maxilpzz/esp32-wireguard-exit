#pragma once
/*
 * Custom lwIP hooks (included from lwip_default_hooks.h through
 * ESP_IDF_LWIP_HOOK_FILENAME, see main/CMakeLists.txt).
 */
#include <stdint.h>

struct pbuf;
/* Implemented in router.c: 0 drops the packet, -1 lets lwIP decide. */
int router_ip4_canforward(struct pbuf *p, uint32_t dest_host_order);

#define LWIP_HOOK_IP4_CANFORWARD(p, dest) router_ip4_canforward((p), (dest))
