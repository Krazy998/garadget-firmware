#include "softap_srv_p1.h"

#include "lwip/ip_addr.h"
#include "lwip/pbuf.h"
#include "lwip/tcpip.h"
#include "lwip/udp.h"

#include <cstdint>
#include <cstring>

namespace {

constexpr uint8_t  kApIp0        = 192u;
constexpr uint8_t  kApIp1        = 168u;
constexpr uint8_t  kApIp2        = 0u;
constexpr uint8_t  kApIp3        = 1u;
constexpr uint8_t  kPoolStart    = 10u;
constexpr size_t   kMaxLeases    = 16u;

constexpr uint16_t kDhcpSrvPort  = 67u;
constexpr uint16_t kDhcpCliPort  = 68u;
constexpr uint16_t kDnsPort      = 53u;

constexpr uint8_t  kDhcpDiscover = 1u;
constexpr uint8_t  kDhcpOffer    = 2u;
constexpr uint8_t  kDhcpRequest  = 3u;
constexpr uint8_t  kDhcpAck      = 5u;

struct DhcpLease {
    bool    used;
    uint8_t mac[6];
};

struct netif*   s_nif      = nullptr;
struct udp_pcb* s_dhcp_pcb = nullptr;
struct udp_pcb* s_dns_pcb  = nullptr;
DhcpLease       s_leases[kMaxLeases];
size_t          s_next_evict = 0;

uint8_t assign_lease_octet(const uint8_t mac[6]) {
    for (size_t i = 0; i < kMaxLeases; ++i) {
        if (s_leases[i].used && std::memcmp(s_leases[i].mac, mac, 6) == 0) {
            return static_cast<uint8_t>(kPoolStart + i);
        }
    }
    for (size_t i = 0; i < kMaxLeases; ++i) {
        if (!s_leases[i].used) {
            s_leases[i].used = true;
            std::memcpy(s_leases[i].mac, mac, 6);
            return static_cast<uint8_t>(kPoolStart + i);
        }
    }
    const size_t idx = s_next_evict % kMaxLeases;
    s_next_evict = (idx + 1u) % kMaxLeases;
    s_leases[idx].used = true;
    std::memcpy(s_leases[idx].mac, mac, 6);
    return static_cast<uint8_t>(kPoolStart + idx);
}

void dhcp_recv_cb(void* arg, struct udp_pcb* pcb, struct pbuf* p,
                  const ip_addr_t* addr, u16_t port) {
    (void)arg;
    (void)addr;
    (void)port;
    if (!p || !s_nif) {
        if (p) pbuf_free(p);
        return;
    }

    /* Minimum BOOTP header (236 B) + 4 B magic cookie */
    if (p->tot_len < 240u) {
        pbuf_free(p);
        return;
    }

    uint8_t req[384];
    const uint16_t copyLen = (p->tot_len > sizeof(req)) ? sizeof(req) : p->tot_len;
    pbuf_copy_partial(p, req, copyLen, 0);
    pbuf_free(p);

    /* op=1 (BOOTREQUEST), htype=1 (Ethernet), hlen=6, magic cookie 99.130.83.99 */
    if (req[0] != 1u || req[1] != 1u || req[2] != 6u) {
        return;
    }
    if (req[236] != 99u || req[237] != 130u || req[238] != 83u || req[239] != 99u) {
        return;
    }

    /* Scan DHCP options for Option 53 (Message Type) */
    uint8_t msgType = 0;
    size_t pos = 240u;
    while (pos < copyLen) {
        const uint8_t opt = req[pos++];
        if (opt == 0u) continue;
        if (opt == 255u) break;
        if (pos >= copyLen) break;
        const uint8_t olen = req[pos++];
        if (pos + olen > copyLen) break;
        if (opt == 53u && olen >= 1u) {
            msgType = req[pos];
        }
        pos += olen;
    }

    uint8_t replyType = 0;
    if (msgType == kDhcpDiscover) {
        replyType = kDhcpOffer;
    } else if (msgType == kDhcpRequest) {
        replyType = kDhcpAck;
    } else {
        return;
    }

    const uint8_t clientOctet = assign_lease_octet(req + 28);

    uint8_t resp[300];
    std::memset(resp, 0, sizeof(resp));
    resp[0] = 2u;                   /* BOOTREPLY */
    resp[1] = 1u;                   /* Ethernet */
    resp[2] = 6u;                   /* MAC len */
    std::memcpy(resp + 4, req + 4, 4);   /* xid */
    resp[10] = req[10];             /* flags */
    resp[11] = req[11];
    /* yiaddr (offered/assigned client IP) */
    resp[16] = kApIp0;
    resp[17] = kApIp1;
    resp[18] = kApIp2;
    resp[19] = clientOctet;
    /* siaddr (server IP) */
    resp[20] = kApIp0;
    resp[21] = kApIp1;
    resp[22] = kApIp2;
    resp[23] = kApIp3;
    /* chaddr (client MAC) */
    std::memcpy(resp + 28, req + 28, 6);
    /* RFC 2131 magic cookie */
    resp[236] = 99u;
    resp[237] = 130u;
    resp[238] = 83u;
    resp[239] = 99u;

    size_t o = 240u;
    /* Option 53: DHCP Message Type */
    resp[o++] = 53u; resp[o++] = 1u; resp[o++] = replyType;
    /* Option 54: Server Identifier (192.168.0.1) */
    resp[o++] = 54u; resp[o++] = 4u;
    resp[o++] = kApIp0; resp[o++] = kApIp1; resp[o++] = kApIp2; resp[o++] = kApIp3;
    /* Option 51: Lease Time = 3600 s */
    resp[o++] = 51u; resp[o++] = 4u;
    resp[o++] = 0u; resp[o++] = 0u; resp[o++] = 0x0Eu; resp[o++] = 0x10u;
    /* Option 1: Subnet Mask (255.255.255.0) */
    resp[o++] = 1u; resp[o++] = 4u;
    resp[o++] = 255u; resp[o++] = 255u; resp[o++] = 255u; resp[o++] = 0u;
    /* Option 3: Router (192.168.0.1) */
    resp[o++] = 3u; resp[o++] = 4u;
    resp[o++] = kApIp0; resp[o++] = kApIp1; resp[o++] = kApIp2; resp[o++] = kApIp3;
    /* Option 6: DNS Server (192.168.0.1) */
    resp[o++] = 6u; resp[o++] = 4u;
    resp[o++] = kApIp0; resp[o++] = kApIp1; resp[o++] = kApIp2; resp[o++] = kApIp3;
    /* End */
    resp[o++] = 255u;

    struct pbuf* q = pbuf_alloc(PBUF_TRANSPORT, static_cast<u16_t>(o), PBUF_RAM);
    if (!q) {
        return;
    }
    pbuf_take(q, resp, static_cast<u16_t>(o));
    udp_sendto_if(pcb, q, IP_ADDR_BROADCAST, kDhcpCliPort, s_nif);
    pbuf_free(q);
}

void dns_recv_cb(void* arg, struct udp_pcb* pcb, struct pbuf* p,
                 const ip_addr_t* addr, u16_t port) {
    (void)arg;
    if (!p || !addr || !s_nif) {
        if (p) pbuf_free(p);
        return;
    }
    if (p->tot_len < 12u || p->tot_len > 256u) {
        pbuf_free(p);
        return;
    }

    uint8_t buf[288];
    const uint16_t reqLen = p->tot_len;
    pbuf_copy_partial(p, buf, reqLen, 0);
    pbuf_free(p);

    /* Must be a standard query (QR == 0) with >= 1 question */
    if ((buf[2] & 0x80u) != 0u) {
        return;
    }
    const uint16_t qdCount = static_cast<uint16_t>((buf[4] << 8) | buf[5]);
    if (qdCount == 0u) {
        return;
    }

    /* Walk first QNAME safely */
    size_t pos = 12u;
    while (pos < reqLen) {
        const uint8_t lbl = buf[pos++];
        if (lbl == 0u) break;
        if ((lbl & 0xC0u) != 0u) {
            /* Unexpected compression pointer in query */
            return;
        }
        pos += lbl;
        if (pos >= reqLen) return;
    }
    if (pos + 4u > reqLen) {
        return;
    }
    const uint16_t qtype  = static_cast<uint16_t>((buf[pos] << 8) | buf[pos + 1u]);
    const uint16_t qclass = static_cast<uint16_t>((buf[pos + 2u] << 8) | buf[pos + 3u]);
    const size_t qEnd = pos + 4u;

    /* Build response in place: keep TXID + question, set QR=1 AA=1 RA=1 RCODE=0 */
    buf[2] = 0x85u;
    buf[3] = 0x80u;
    buf[4] = 0x00u; buf[5] = 0x01u; /* QDCOUNT = 1 */
    buf[8] = 0x00u; buf[9] = 0x00u; /* NSCOUNT = 0 */
    buf[10] = 0x00u; buf[11] = 0x00u; /* ARCOUNT = 0 */

    size_t outLen = qEnd;
    if ((qtype == 1u || qtype == 255u) && qclass == 1u && (qEnd + 16u <= sizeof(buf))) {
        buf[6] = 0x00u; buf[7] = 0x01u; /* ANCOUNT = 1 */
        buf[outLen++] = 0xC0u; buf[outLen++] = 0x0Cu; /* Name ptr -> offset 12 */
        buf[outLen++] = 0x00u; buf[outLen++] = 0x01u; /* TYPE = A */
        buf[outLen++] = 0x00u; buf[outLen++] = 0x01u; /* CLASS = IN */
        buf[outLen++] = 0x00u; buf[outLen++] = 0x00u;
        buf[outLen++] = 0x00u; buf[outLen++] = 0x3Cu; /* TTL = 60 s */
        buf[outLen++] = 0x00u; buf[outLen++] = 0x04u; /* RDLENGTH = 4 */
        buf[outLen++] = kApIp0;
        buf[outLen++] = kApIp1;
        buf[outLen++] = kApIp2;
        buf[outLen++] = kApIp3;
    } else {
        /* Clean NOERROR empty answer for AAAA/HTTPS/SRV queries */
        buf[6] = 0x00u; buf[7] = 0x00u;
    }

    struct pbuf* q = pbuf_alloc(PBUF_TRANSPORT, static_cast<u16_t>(outLen), PBUF_RAM);
    if (!q) {
        return;
    }
    pbuf_take(q, buf, static_cast<u16_t>(outLen));
    udp_sendto_if(pcb, q, addr, port, s_nif);
    pbuf_free(q);
}

}  // namespace

extern "C" {

bool softap_srv_start(struct netif* nif) {
    if (!nif) return false;
    softap_srv_stop();

    LOCK_TCPIP_CORE();
    s_nif = nif;
    std::memset(s_leases, 0, sizeof(s_leases));
    s_next_evict = 0;

    s_dhcp_pcb = udp_new();
    s_dns_pcb  = udp_new();
    bool ok = (s_dhcp_pcb != nullptr && s_dns_pcb != nullptr);
    if (ok) {
        ok = (udp_bind(s_dhcp_pcb, IP_ADDR_ANY, kDhcpSrvPort) == ERR_OK) &&
             (udp_bind(s_dns_pcb, IP_ADDR_ANY, kDnsPort) == ERR_OK);
    }
    if (ok) {
        udp_recv(s_dhcp_pcb, dhcp_recv_cb, nullptr);
        udp_recv(s_dns_pcb, dns_recv_cb, nullptr);
    } else {
        if (s_dhcp_pcb) { udp_remove(s_dhcp_pcb); s_dhcp_pcb = nullptr; }
        if (s_dns_pcb)  { udp_remove(s_dns_pcb);  s_dns_pcb  = nullptr; }
        s_nif = nullptr;
    }
    UNLOCK_TCPIP_CORE();
    return ok;
}

void softap_srv_stop(void) {
    LOCK_TCPIP_CORE();
    if (s_dhcp_pcb) {
        udp_remove(s_dhcp_pcb);
        s_dhcp_pcb = nullptr;
    }
    if (s_dns_pcb) {
        udp_remove(s_dns_pcb);
        s_dns_pcb = nullptr;
    }
    s_nif = nullptr;
    UNLOCK_TCPIP_CORE();
}

}  // extern "C"
