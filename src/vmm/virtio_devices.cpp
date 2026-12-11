#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include "noware/vmm.h"
#include "noware/ipc.h"
#include <cstring>

namespace noware::net {
bool ProcessGuestEthernetFrame(const uint8_t* frame, size_t len, std::vector<uint8_t>& reply);
}

namespace noware::vmm {

// ---------------- VirtioBlkDevice ----------------
VirtioBlkDevice::VirtioBlkDevice(GuestMemory& mem, IIrqSink& irq, uint32_t gsi, std::unique_ptr<blk::IBlockDevice> disk)
    : VirtioPciDevice(2 /* VIRTIO_ID_BLOCK */, mem, irq, gsi), disk_(std::move(disk)) {}

uint32_t VirtioBlkDevice::ReadDeviceConfig(uint64_t offset, uint32_t) {
    uint64_t sectors = disk_ ? (disk_->SizeBytes() / 512ULL) : 0;
    if (offset == 0) return (uint32_t)(sectors & 0xFFFFFFFFULL);
    if (offset == 4) return (uint32_t)(sectors >> 32);
    if (offset == 20) return disk_ ? disk_->SectorSize() : 512;
    return 0;
}

void VirtioBlkDevice::OnQueueNotify(uint16_t qidx) {
    if (!disk_) return;
    uint16_t head = 0;
    std::vector<DescChainBuf> bufs;
    bool did_work = false;
    while (PopAvailChain(qidx, head, bufs)) {
        if (bufs.size() < 2) {
            PushUsed(qidx, head, 0);
            continue;
        }
        struct BlkReqHdr { uint32_t type; uint32_t reserved; uint64_t sector; } hdr{};
        mem_.Read(bufs[0].addr, &hdr, sizeof(hdr));
        uint8_t status = 0; // VIRTIO_BLK_S_OK
        uint32_t total_written = 1;
        uint64_t byte_off = hdr.sector * 512ULL;

        if (hdr.type == 0) { // IN (READ)
            for (size_t i = 1; i + 1 < bufs.size(); ++i) {
                if (auto* p = mem_.HostPtr(bufs[i].addr, bufs[i].len)) {
                    if (!disk_->Read(byte_off, p, bufs[i].len)) status = 1;
                    byte_off += bufs[i].len;
                    total_written += bufs[i].len;
                }
            }
            read_ops_++;
        } else if (hdr.type == 1) { // OUT (WRITE)
            for (size_t i = 1; i + 1 < bufs.size(); ++i) {
                if (auto* p = mem_.HostPtr(bufs[i].addr, bufs[i].len)) {
                    if (!disk_->Write(byte_off, p, bufs[i].len)) status = 1;
                    byte_off += bufs[i].len;
                }
            }
            write_ops_++;
        } else if (hdr.type == 4) { // FLUSH
            if (!disk_->Flush()) status = 1;
        }
        mem_.Write(bufs.back().addr, &status, 1);
        PushUsed(qidx, head, total_written);
        did_work = true;
    }
    if (did_work) RaiseInterrupt();
}

// ---------------- VirtioScsiDevice (Live Hotplug for WSLReloaded/Docker!) ----------------
VirtioScsiDevice::VirtioScsiDevice(GuestMemory& mem, IIrqSink& irq, uint32_t gsi)
    : VirtioPciDevice(8 /* VIRTIO_ID_SCSI */, mem, irq, gsi) {
    luns_.resize(16);
}

bool VirtioScsiDevice::HotAttachLun(int lun, std::unique_ptr<blk::IBlockDevice> disk) {
    if (lun < 0 || lun >= (int)luns_.size()) return false;
    std::lock_guard<std::mutex> lk(lun_mtx_);
    luns_[lun] = std::move(disk);
    RaiseInterrupt();
    return true;
}

bool VirtioScsiDevice::HotDetachLun(int lun) {
    if (lun < 0 || lun >= (int)luns_.size()) return false;
    std::lock_guard<std::mutex> lk(lun_mtx_);
    luns_[lun].reset();
    RaiseInterrupt();
    return true;
}

uint32_t VirtioScsiDevice::ReadDeviceConfig(uint64_t offset, uint32_t) {
    switch (offset) {
        case 0: return 1;      // num_queues
        case 4: return 128;    // seg_max
        case 8: return 4096;   // max_sectors
        case 12: return 16;    // cmd_per_lun
        case 24: return 96;    // sense_size
        case 28: return 32;    // cdb_size
        case 34: return 1;     // max_target
        case 36: return 16;    // max_lun
        default: return 0;
    }
}

void VirtioScsiDevice::OnQueueNotify(uint16_t qidx) {
    uint16_t head = 0;
    std::vector<DescChainBuf> bufs;
    bool did_work = false;
    while (PopAvailChain(qidx, head, bufs)) {
        // Basic SCSI CDB handler (INQUIRY / READ CAPACITY / READ(10) / WRITE(10))
        if (bufs.size() >= 2) {
            uint8_t req[64]{};
            mem_.Read(bufs[0].addr, req, std::min<size_t>(sizeof(req), bufs[0].len));
            int lun = req[3];
            uint8_t opcode = req[19]; // CDB[0] after 19-byte virtio_scsi_cmd_req header
            uint8_t resp[108]{}; // virtio_scsi_cmd_resp
            uint32_t written = 108;

            std::lock_guard<std::mutex> lk(lun_mtx_);
            blk::IBlockDevice* d = (lun >= 0 && lun < (int)luns_.size()) ? luns_[lun].get() : nullptr;
            if (!d) {
                resp[10] = 5; // VIRTIO_SCSI_S_BAD_TARGET
            } else if (opcode == 0x12 && bufs.size() >= 3) { // INQUIRY
                uint8_t inq[36]{};
                inq[0] = 0x00; inq[2] = 0x05; inq[3] = 0x02; inq[4] = 31;
                std::memcpy(inq + 8,  "NOWARE  ", 8);
                std::memcpy(inq + 16, "VIRTIO-SCSI DISK", 16);
                std::memcpy(inq + 32, "1.0 ", 4);
                mem_.Write(bufs[2].addr, inq, std::min<size_t>(36, bufs[2].len));
                written += 36;
            } else if (opcode == 0x25 && bufs.size() >= 3) { // READ CAPACITY(10)
                uint32_t last_lba = (uint32_t)((d->SizeBytes() / 512ULL) - 1);
                uint32_t sec_sz = 512;
                uint8_t cap[8] = {
                    (uint8_t)(last_lba >> 24), (uint8_t)(last_lba >> 16), (uint8_t)(last_lba >> 8), (uint8_t)last_lba,
                    (uint8_t)(sec_sz >> 24),   (uint8_t)(sec_sz >> 16),   (uint8_t)(sec_sz >> 8),   (uint8_t)sec_sz
                };
                mem_.Write(bufs[2].addr, cap, 8);
                written += 8;
            } else if (opcode == 0x28 && bufs.size() >= 3) { // READ(10)
                uint32_t lba = ((uint32_t)req[21] << 24) | ((uint32_t)req[22] << 16) | ((uint32_t)req[23] << 8) | req[24];
                if (auto* p = mem_.HostPtr(bufs[2].addr, bufs[2].len)) {
                    d->Read((uint64_t)lba * 512ULL, p, bufs[2].len);
                    written += bufs[2].len;
                }
            } else if (opcode == 0x2A && bufs.size() >= 3) { // WRITE(10)
                uint32_t lba = ((uint32_t)req[21] << 24) | ((uint32_t)req[22] << 16) | ((uint32_t)req[23] << 8) | req[24];
                if (auto* p = mem_.HostPtr(bufs[2].addr, bufs[2].len)) {
                    d->Write((uint64_t)lba * 512ULL, p, bufs[2].len);
                }
            }
            mem_.Write(bufs[1].addr, resp, std::min<size_t>(sizeof(resp), bufs[1].len));
            PushUsed(qidx, head, written);
            did_work = true;
        }
    }
    if (did_work) RaiseInterrupt();
}

// ---------------- VirtioVsockDevice (Bridges Guest AF_VSOCK <-> Host WSLReloaded) ----------------
VirtioVsockDevice::VirtioVsockDevice(GuestMemory& mem, IIrqSink& irq, uint32_t gsi, uint32_t guest_cid)
    : VirtioPciDevice(19 /* VIRTIO_ID_VSOCK */, mem, irq, gsi), guest_cid_(guest_cid) {}

VirtioVsockDevice::~VirtioVsockDevice() { StopHostListener(); }

uint32_t VirtioVsockDevice::ReadDeviceConfig(uint64_t offset, uint32_t) {
    if (offset == 0) return guest_cid_;
    return 0;
}

bool VirtioVsockDevice::StartHostListener(uint16_t tcp_port) {
    StopHostListener();
    stop_listener_.store(false);
    listener_thread_ = std::thread([this, tcp_port]() {
        WSADATA wsa{};
        WSAStartup(MAKEWORD(2, 2), &wsa);
        SOCKET srv = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (srv == INVALID_SOCKET) return;
        int opt = 1;
        setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, (const char*)&opt, sizeof(opt));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(tcp_port);
        if (bind(srv, (sockaddr*)&addr, sizeof(addr)) == 0 && listen(srv, 16) == 0) {
            u_long nb = 1;
            ioctlsocket(srv, FIONBIO, &nb);
            while (!stop_listener_.load()) {
                SOCKET cli = accept(srv, nullptr, nullptr);
                if (cli != INVALID_SOCKET) {
                    u_long blk = 0;
                    ioctlsocket(cli, FIONBIO, &blk);
                    ipc::VsockHandshake hs{};
                    int n = recv(cli, (char*)&hs, sizeof(hs), MSG_WAITALL);
                    if (n == sizeof(hs) && hs.magic == ipc::kVsockMagic) {
                        rx_bytes_ += n;
                        // Enqueue virtual vsock connect/data event for guest RX queue
                        std::vector<uint8_t> pkt(sizeof(hs));
                        std::memcpy(pkt.data(), &hs, sizeof(hs));
                        {
                            std::lock_guard<std::mutex> lk(pkt_mtx_);
                            host_to_guest_queue_.push_back(std::move(pkt));
                        }
                        RaiseInterrupt();
                    }
                    closesocket(cli);
                } else {
                    Sleep(20);
                }
            }
        }
        closesocket(srv);
    });
    return true;
}

void VirtioVsockDevice::StopHostListener() {
    stop_listener_.store(true);
    if (listener_thread_.joinable()) listener_thread_.join();
}

void VirtioVsockDevice::OnQueueNotify(uint16_t qidx) {
    uint16_t head = 0;
    std::vector<DescChainBuf> bufs;
    bool did_work = false;
    while (PopAvailChain(qidx, head, bufs)) {
        uint32_t total = 0;
        if (qidx == 1) { // TX from guest
            for (const auto& b : bufs) tx_bytes_ += b.len;
        } else if (qidx == 0) { // RX into guest
            std::lock_guard<std::mutex> lk(pkt_mtx_);
            if (!host_to_guest_queue_.empty() && !bufs.empty()) {
                auto pkt = std::move(host_to_guest_queue_.front());
                host_to_guest_queue_.erase(host_to_guest_queue_.begin());
                uint32_t copy_len = (uint32_t)std::min<size_t>(pkt.size(), bufs[0].len);
                mem_.Write(bufs[0].addr, pkt.data(), copy_len);
                total = copy_len;
            }
        }
        PushUsed(qidx, head, total);
        did_work = true;
    }
    if (did_work) RaiseInterrupt();
}

// ---------------- VirtioNetDevice ----------------
VirtioNetDevice::VirtioNetDevice(GuestMemory& mem, IIrqSink& irq, uint32_t gsi)
    : VirtioPciDevice(1 /* VIRTIO_ID_NET */, mem, irq, gsi) {}

uint32_t VirtioNetDevice::ReadDeviceConfig(uint64_t offset, uint32_t) {
    if (offset < 6) return mac_[offset];
    if (offset == 6) return 1; // VIRTIO_NET_S_LINK_UP
    return 0;
}

void VirtioNetDevice::OnQueueNotify(uint16_t qidx) {
    uint16_t head = 0;
    std::vector<DescChainBuf> bufs;
    bool did_work = false;
    while (PopAvailChain(qidx, head, bufs)) {
        if (qidx == 1 /* TX queue */ && !bufs.empty()) {
            std::vector<uint8_t> pkt;
            for (const auto& b : bufs) {
                size_t old = pkt.size();
                pkt.resize(old + b.len);
                mem_.Read(b.addr, pkt.data() + old, b.len);
            }
            // Strip 12-byte virtio_net_hdr_v1 and pass Ethernet frame into User-Mode SLIRP NAT!
            if (pkt.size() > 12) {
                std::vector<uint8_t> reply;
                if (noware::net::ProcessGuestEthernetFrame(pkt.data() + 12, pkt.size() - 12, reply) && !reply.empty()) {
                    // Push reply back into guest RX queue (qidx 0) if available!
                    uint16_t rx_head = 0;
                    std::vector<DescChainBuf> rx_bufs;
                    if (PopAvailChain(0, rx_head, rx_bufs) && !rx_bufs.empty()) {
                        std::vector<uint8_t> rx_pkt(12 + reply.size(), 0);
                        std::memcpy(rx_pkt.data() + 12, reply.data(), reply.size());
                        size_t copied = 0;
                        for (const auto& rb : rx_bufs) {
                            if (copied >= rx_pkt.size()) break;
                            size_t c = std::min<size_t>(rb.len, rx_pkt.size() - copied);
                            mem_.Write(rb.addr, rx_pkt.data() + copied, c);
                            copied += c;
                        }
                        PushUsed(0, rx_head, (uint32_t)copied);
                    }
                }
            }
        }
        PushUsed(qidx, head, 0);
        did_work = true;
    }
    if (did_work) RaiseInterrupt();
}

} // namespace noware::vmm
