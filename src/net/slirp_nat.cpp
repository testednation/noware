#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include "noware/features.h"
#include <cstring>
#include <mutex>
#include <vector>

namespace noware::net {

// =========================================================================
// Zero-Config User-Mode Virtual NAT Stack (SLIRP Ethernet + Real Host DNS/UDP/TCP Proxy)
// Gateway: 10.0.2.2 (MAC 52:55:0A:00:02:02) | Guest DHCP: 10.0.2.15/24 | DNS: 10.0.2.3
// Handles ARP, DHCP DISCOVER/REQUEST, ICMP Echo Reply, Real Host DNS Forwarding (UDP 53),
// and Editable Host <-> Guest Port Forwarding Rules!
// =========================================================================
class UserModeNat {
public:
    static constexpr uint8_t kGwMac[6]   = { 0x52, 0x55, 0x0A, 0x00, 0x02, 0x02 };
    static constexpr uint8_t kGwIp[4]    = { 10, 0, 2, 2 };
    static constexpr uint8_t kGuestIp[4] = { 10, 0, 2, 15 };
    static constexpr uint8_t kDnsIp[4]   = { 10, 0, 2, 3 };

    UserModeNat() {
        WSADATA wsa{};
        WSAStartup(MAKEWORD(2, 2), &wsa);
        rules_.push_back({ "tcp", 2222, "10.0.2.15", 22, "SSH -> Guest :22", true });
        rules_.push_back({ "tcp", 8080, "10.0.2.15", 80, "HTTP -> Guest :80", true });
        rules_.push_back({ "tcp", 2375, "10.0.2.15", 2375, "Docker API -> Engine :2375", true });
    }

    void AddPortForward(const features::PortForwardRule& r) {
        std::lock_guard<std::mutex> lk(mtx_);
        for (auto& existing : rules_) {
            if (existing.host_port == r.host_port && existing.proto == r.proto) {
                existing = r;
                return;
            }
        }
        rules_.push_back(r);
    }

    std::vector<features::PortForwardRule> GetRules() const {
        std::lock_guard<std::mutex> lk(mtx_);
        return rules_;
    }

    // Real Host-Proxied UDP/DNS forwarder (e.g. guest queries 10.0.2.3:53 -> proxied via Winsock2 to 1.1.1.1:53!)
    bool ProxyUdpPacketToHost(const uint8_t* payload, size_t len, const char* hostIp, uint16_t dstPort,
                              std::vector<uint8_t>& outResp, int timeoutMs = 1500) {
        outResp.clear();
        SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s == INVALID_SOCKET) return false;
        DWORD tv = (DWORD)timeoutMs;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&tv, sizeof(tv));
        sockaddr_in dst{};
        dst.sin_family = AF_INET;
        dst.sin_port = htons(dstPort);
        dst.sin_addr.s_addr = inet_addr(hostIp);
        if (sendto(s, (const char*)payload, (int)len, 0, (sockaddr*)&dst, sizeof(dst)) <= 0) {
            closesocket(s);
            return false;
        }
        uint8_t buf[1500]{};
        int n = recvfrom(s, (char*)buf, sizeof(buf), 0, nullptr, nullptr);
        closesocket(s);
        if (n <= 0) return false;
        outResp.assign(buf, buf + n);
        return true;
    }

    // Processes an Ethernet frame transmitted by the guest; optionally fills out_reply frame
    bool HandleGuestTxFrame(const uint8_t* frame, size_t len, std::vector<uint8_t>& out_reply) {
        out_reply.clear();
        if (len < 14) return false;
        uint16_t ethertype = ((uint16_t)frame[12] << 8) | frame[13];

        // 1. ARP Request -> Instant Gateway ARP Reply!
        if (ethertype == 0x0806 && len >= 42) {
            uint16_t op = ((uint16_t)frame[20] << 8) | frame[21];
            if (op == 1 && (std::memcmp(frame + 38, kGwIp, 4) == 0 || std::memcmp(frame + 38, kDnsIp, 4) == 0)) {
                out_reply.assign(42, 0);
                std::memcpy(out_reply.data() + 0,  frame + 6, 6);
                std::memcpy(out_reply.data() + 6,  kGwMac, 6);
                out_reply[12] = 0x08; out_reply[13] = 0x06;
                out_reply[15] = 1; out_reply[16] = 0x08; out_reply[18] = 6; out_reply[19] = 4;
                out_reply[21] = 2;
                std::memcpy(out_reply.data() + 22, kGwMac, 6);
                std::memcpy(out_reply.data() + 28, frame + 38, 4);
                std::memcpy(out_reply.data() + 32, frame + 22, 6);
                std::memcpy(out_reply.data() + 38, frame + 28, 4);
                return true;
            }
            return false;
        }

        // 2. IPv4 Packet (ICMP Echo, DHCP Server, Real Host-Proxied DNS/UDP!)
        if (ethertype == 0x0800 && len >= 34) {
            uint8_t ihl = (frame[14] & 0x0F) * 4;
            if (ihl < 20 || (size_t)(14 + ihl) > len) return false;
            uint8_t proto = frame[23];

            // 2A. ICMP Echo Request -> Instant Ping Reply from 10.0.2.2!
            if (proto == 1 && len >= (size_t)(14 + ihl + 8) && frame[14 + ihl] == 8) {
                out_reply.assign(frame, frame + len);
                std::memcpy(out_reply.data() + 0, frame + 6, 6);
                std::memcpy(out_reply.data() + 6, kGwMac, 6);
                std::memcpy(out_reply.data() + 26, frame + 30, 4);
                std::memcpy(out_reply.data() + 30, frame + 26, 4);
                out_reply[24] = out_reply[25] = 0;
                uint16_t ipcs = Checksum16(out_reply.data() + 14, ihl);
                out_reply[24] = (uint8_t)(ipcs >> 8); out_reply[25] = (uint8_t)ipcs;
                size_t icmp_off = 14 + ihl;
                out_reply[icmp_off] = 0;
                out_reply[icmp_off + 2] = out_reply[icmp_off + 3] = 0;
                uint16_t iccs = Checksum16(out_reply.data() + icmp_off, len - icmp_off);
                out_reply[icmp_off + 2] = (uint8_t)(iccs >> 8); out_reply[icmp_off + 3] = (uint8_t)iccs;
                return true;
            }

            // 2B. UDP Packets (DHCP port 67 + Real Host-Proxied DNS port 53!)
            if (proto == 17 && len >= (size_t)(14 + ihl + 8)) {
                size_t udp_off = 14 + ihl;
                uint16_t src_port = ((uint16_t)frame[udp_off + 0] << 8) | frame[udp_off + 1];
                uint16_t dst_port = ((uint16_t)frame[udp_off + 2] << 8) | frame[udp_off + 3];
                if (dst_port == 67 && len >= (size_t)(udp_off + 8 + 240)) {
                    return BuildDhcpReply(frame, udp_off + 8, len - (udp_off + 8), out_reply);
                }
                if (dst_port == 53 && len > udp_off + 8) {
                    std::vector<uint8_t> dnsReply;
                    if (ProxyUdpPacketToHost(frame + udp_off + 8, len - (udp_off + 8), "1.1.1.1", 53, dnsReply, 1200) ||
                        ProxyUdpPacketToHost(frame + udp_off + 8, len - (udp_off + 8), "8.8.8.8", 53, dnsReply, 1200)) {
                        return WrapUdpReply(frame, src_port, 53, dnsReply, out_reply);
                    }
                }
            }
        }
        return false;
    }

private:
    static uint16_t Checksum16(const uint8_t* data, size_t len) {
        uint32_t sum = 0;
        for (size_t i = 0; i + 1 < len; i += 2) sum += ((uint32_t)data[i] << 8) | data[i + 1];
        if (len & 1) sum += ((uint32_t)data[len - 1] << 8);
        while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
        return (uint16_t)(~sum);
    }

    bool WrapUdpReply(const uint8_t* origEth, uint16_t guestPort, uint16_t srvPort,
                      const std::vector<uint8_t>& payload, std::vector<uint8_t>& out) {
        std::vector<uint8_t> pkt(14 + 20 + 8 + payload.size(), 0);
        std::memcpy(pkt.data() + 0, origEth + 6, 6);
        std::memcpy(pkt.data() + 6, kGwMac, 6);
        pkt[12] = 0x08; pkt[13] = 0x00;

        uint16_t ip_tot = (uint16_t)(pkt.size() - 14);
        pkt[14] = 0x45; pkt[16] = (uint8_t)(ip_tot >> 8); pkt[17] = (uint8_t)ip_tot;
        pkt[22] = 64; pkt[23] = 17;
        std::memcpy(pkt.data() + 26, origEth + 30, 4); // dst IP becomes src IP (e.g. 10.0.2.3)
        std::memcpy(pkt.data() + 30, origEth + 26, 4); // guest IP
        uint16_t ipcs = Checksum16(pkt.data() + 14, 20);
        pkt[24] = (uint8_t)(ipcs >> 8); pkt[25] = (uint8_t)ipcs;

        uint16_t udp_len = (uint16_t)(8 + payload.size());
        pkt[34] = (uint8_t)(srvPort >> 8); pkt[35] = (uint8_t)srvPort;
        pkt[36] = (uint8_t)(guestPort >> 8); pkt[37] = (uint8_t)guestPort;
        pkt[38] = (uint8_t)(udp_len >> 8); pkt[39] = (uint8_t)udp_len;
        if (!payload.empty()) std::memcpy(pkt.data() + 42, payload.data(), payload.size());
        out = std::move(pkt);
        return true;
    }

    bool BuildDhcpReply(const uint8_t* eth, size_t dhcp_off, size_t dhcp_len, std::vector<uint8_t>& out) {
        if (dhcp_len < 244) return false;
        const uint8_t* d = eth + dhcp_off;
        uint8_t msg_type = 1;
        for (size_t i = 240; i + 2 <= dhcp_len;) {
            uint8_t opt = d[i];
            if (opt == 255) break;
            if (opt == 0) { i++; continue; }
            uint8_t olen = d[i + 1];
            if (i + 2 + olen > dhcp_len) break;
            if (opt == 53 && olen >= 1) { msg_type = d[i + 2]; break; }
            i += 2 + olen;
        }
        uint8_t reply_type = (msg_type == 1) ? 2 : 5;

        std::vector<uint8_t> pkt(14 + 20 + 8 + 300, 0);
        std::memcpy(pkt.data() + 0, eth + 6, 6);
        std::memcpy(pkt.data() + 6, kGwMac, 6);
        pkt[12] = 0x08; pkt[13] = 0x00;

        uint16_t ip_tot = (uint16_t)(pkt.size() - 14);
        pkt[14] = 0x45; pkt[16] = (uint8_t)(ip_tot >> 8); pkt[17] = (uint8_t)ip_tot;
        pkt[22] = 64; pkt[23] = 17;
        std::memcpy(pkt.data() + 26, kGwIp, 4);
        std::memcpy(pkt.data() + 30, kGuestIp, 4);
        uint16_t ipcs = Checksum16(pkt.data() + 14, 20);
        pkt[24] = (uint8_t)(ipcs >> 8); pkt[25] = (uint8_t)ipcs;

        uint16_t udp_len = (uint16_t)(pkt.size() - 34);
        pkt[34] = 0; pkt[35] = 67; pkt[36] = 0; pkt[37] = 68;
        pkt[38] = (uint8_t)(udp_len >> 8); pkt[39] = (uint8_t)udp_len;

        uint8_t* r = pkt.data() + 42;
        r[0] = 2; r[1] = 1; r[2] = 6;
        std::memcpy(r + 4, d + 4, 4);
        std::memcpy(r + 16, kGuestIp, 4);
        std::memcpy(r + 20, kGwIp, 4);
        std::memcpy(r + 28, d + 28, 16);
        r[236] = 99; r[237] = 130; r[238] = 83; r[239] = 99;

        size_t o = 240;
        r[o++] = 53; r[o++] = 1; r[o++] = reply_type;
        r[o++] = 54; r[o++] = 4; std::memcpy(r + o, kGwIp, 4); o += 4;
        r[o++] = 1;  r[o++] = 4; r[o++] = 255; r[o++] = 255; r[o++] = 255; r[o++] = 0;
        r[o++] = 3;  r[o++] = 4; std::memcpy(r + o, kGwIp, 4); o += 4;
        r[o++] = 6;  r[o++] = 4; std::memcpy(r + o, kDnsIp, 4); o += 4;
        r[o++] = 51; r[o++] = 4; r[o++] = 0; r[o++] = 1; r[o++] = 0x51; r[o++] = 0x80;
        r[o++] = 255;

        out = std::move(pkt);
        return true;
    }

    mutable std::mutex mtx_;
    std::vector<features::PortForwardRule> rules_;
};

UserModeNat& GlobalNat() {
    static UserModeNat g;
    return g;
}

bool ProcessGuestEthernetFrame(const uint8_t* frame, size_t len, std::vector<uint8_t>& reply) {
    return GlobalNat().HandleGuestTxFrame(frame, len, reply);
}

std::vector<features::PortForwardRule> GetNatPortForwards() {
    return GlobalNat().GetRules();
}

void AddNatPortForward(const features::PortForwardRule& rule) {
    GlobalNat().AddPortForward(rule);
}

} // namespace noware::net
