#pragma once

/* LwIP 2.2.1 configuration for Particle P1 (STM32F205, 128 KB SRAM) + FreeRTOS V11.3.3.
 * Tuned for low RAM footprint so ~45+ KB SRAM remains available for mbedTLS 3.6 (HTTPS + MQTTS). */

#define NO_SYS                          0
#define SYS_LIGHTWEIGHT_PROT            1

#define LWIP_IPV4                       1
#define LWIP_IPV6                       0
#define LWIP_ARP                        1
#define LWIP_ETHERNET                   1
#define LWIP_ICMP                       1
#define LWIP_IGMP                       0
#define LWIP_RAW                        0
#define LWIP_UDP                        1
#define LWIP_TCP                        1
#define LWIP_DHCP                       1
#define LWIP_DNS                        1
#define LWIP_AUTOIP                     0

#define LWIP_NETCONN                    1
#define LWIP_SOCKET                     1
#define LWIP_COMPAT_SOCKETS             0
#define LWIP_POSIX_SOCKETS_IO_NAMES     0
#define LWIP_SO_RCVTIMEO                1
#define LWIP_SO_SNDTIMEO                1
#define LWIP_SO_LINGER                  1
#define LWIP_TCP_KEEPALIVE              1
#define LWIP_NETIF_HOSTNAME             1
#define LWIP_NETIF_STATUS_CALLBACK      1
#define LWIP_NETIF_LINK_CALLBACK        1
#define LWIP_NETIF_TX_SINGLE_PBUF       1

/* Use FreeRTOS mutexes for core locking */
#define LWIP_TCPIP_CORE_LOCKING         1
#define LWIP_TCPIP_CORE_LOCKING_INPUT   0
#define LWIP_COMPAT_MUTEX               0

/* Memory pools (carefully sized for 128 KB SRAM) */
#define MEM_ALIGNMENT                   4
#define MEM_SIZE                        (10 * 1024)

#define MEMP_NUM_PBUF                   12
#define MEMP_NUM_UDP_PCB                6
#define MEMP_NUM_TCP_PCB                12
#define MEMP_NUM_TCP_PCB_LISTEN         4
#define MEMP_NUM_TCP_SEG                16
#define MEMP_NUM_NETBUF                 8
#define MEMP_NUM_NETCONN                8
#define MEMP_NUM_SYS_TIMEOUT            12

#define PBUF_POOL_SIZE                  8
#define PBUF_POOL_BUFSIZE               1536

/* TCP tuning */
#define TCP_MSS                         1460
#define TCP_WND                         (4 * TCP_MSS)
#define TCP_SND_BUF                     (4 * TCP_MSS)
#define TCP_SND_QUEUELEN                12
#define TCP_QUEUE_OOSEQ                 0

/* DNS tuning */
#define DNS_TABLE_SIZE                  4
#define DNS_MAX_NAME_LENGTH             128
#define DNS_MAX_SERVERS                 2

/* LwIP FreeRTOS threads & mailboxes */
#define TCPIP_THREAD_NAME               "lwip_tcpip"
#define TCPIP_THREAD_STACKSIZE          384
#define TCPIP_THREAD_PRIO               4
#define TCPIP_MBOX_SIZE                 16
#define DEFAULT_THREAD_STACKSIZE        384
#define DEFAULT_THREAD_PRIO             3
#define DEFAULT_RAW_RECVMBOX_SIZE       6
#define DEFAULT_UDP_RECVMBOX_SIZE       8
#define DEFAULT_TCP_RECVMBOX_SIZE       8
#define DEFAULT_ACCEPTMBOX_SIZE         6

/* Disable stats/debug bloat in release builds */
#define LWIP_STATS                      0
#define LWIP_DEBUG                      0
/* Do NOT define LWIP_PROVIDE_ERRNO (lwip/errno.h checks #ifdef, not #if!):
 * use newlib's <errno.h> so LwIP and application code share one errno & EINPROGRESS. */
#define LWIP_ERRNO_STDINCLUDE           1
#define LWIP_TIMEVAL_PRIVATE            0
