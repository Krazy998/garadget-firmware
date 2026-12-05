#pragma once

#include <stdbool.h>
#include "lwip/netif.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Lightweight raw-UDP DHCP server (192.168.0.10..25) + Captive-Portal DNS server (* -> 192.168.0.1)
 * running directly inside LwIP's tcpip thread (zero extra FreeRTOS tasks or stacks). */
bool softap_srv_start(struct netif* nif);
void softap_srv_stop(void);

#ifdef __cplusplus
}
#endif
