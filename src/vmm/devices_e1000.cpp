// Intel 82540EM e1000 NIC (8086:100E, class 020000).
//
// BAR0 is the 128 KiB MMIO register file, BAR2 a 64-byte I/O BAR.
// IIoDevice::Read/Write offsets are BAR-relative but do not say which BAR
// an access came through, so the I/O BAR's IOADDR (0x00) / IODATA (0x04)
// indirect window cannot be distinguished from MMIO CTRL (0x00) /
// STATUS-adjacent offsets. MMIO semantics are implemented for all
// accesses; I/O-BAR indirect register access is therefore not supported
// (inbox e1000/e1g60x64 drivers use MMIO, so this is not a practical
// limitation). ioaddr_ is reserved for a future BAR-aware interface.
//
// Legacy RX/TX descriptor rings only (no TSO, no multiple queues).
// Interrupts: MSI-X (3 vectors: RX/TX/other) when the guest enables it,
// level INTx otherwise. The link is always up at 1000 Mb/s full duplex.
// TX frames go to
// the backend callback, invoked with mtx_ held; a synchronous reply is
// delivered via InjectRxLocked directly (the public InjectRx would
// deadlock on mtx_). With no backend, transmitted frames are dropped
// and counted in TxDroppedNoBackend(); TxFrames() counts every frame
// the guest transmitted, dropped ones included.
//
// The header provides no storage for EERD/MDIC read-back or PHY
// registers, so those live in regs_fallback_: EERD/MDIC in their natural
// dword slots, PHY registers in the reserved slots at index 0xF00..
// (guest offsets 0x3C00..0x3C7C, otherwise unhandled) with a written-mask
// at index 0xF20. Multicast filtering checks MPE only; the MTA hash
// lookup is not implemented (MTA contents are stored and read back).
// No FCS is appended to received frames.

#include "noware/devices.h"

#include <algorithm>
#include <cstring>
#include <utility>
#include <vector>

namespace noware::vmm {
namespace {

// Register offsets.
constexpr uint32_t kRegCtrl = 0x0000;
constexpr uint32_t kRegStatus = 0x0008;
constexpr uint32_t kRegEecd = 0x0010;
constexpr uint32_t kRegEerd = 0x0014;
constexpr uint32_t kRegCtrlExt = 0x0018;
constexpr uint32_t kRegMdic = 0x0020;
constexpr uint32_t kRegIcr = 0x00C0;
constexpr uint32_t kRegIcs = 0x00C8;
constexpr uint32_t kRegIms = 0x00D0;
constexpr uint32_t kRegImc = 0x00D8;
constexpr uint32_t kRegRctl = 0x0100;
constexpr uint32_t kRegTctl = 0x0400;
constexpr uint32_t kRegTipg = 0x0410;
constexpr uint32_t kRegPba = 0x1000;
constexpr uint32_t kRegRdbal = 0x2800;
constexpr uint32_t kRegRdbah = 0x2804;
constexpr uint32_t kRegRdlen = 0x2808;
constexpr uint32_t kRegRdh = 0x2810;
constexpr uint32_t kRegRdt = 0x2818;
constexpr uint32_t kRegTdbal = 0x3800;
constexpr uint32_t kRegTdbah = 0x3804;
constexpr uint32_t kRegTdlen = 0x3808;
constexpr uint32_t kRegTdh = 0x3810;
constexpr uint32_t kRegTdt = 0x3818;
constexpr uint32_t kRegMta = 0x5200;  // 128 dwords, 0x5200..0x53FC
constexpr uint32_t kRegRal = 0x5400;  // 16 RAL/RAH pairs, stride 8

// CTRL bits.
constexpr uint32_t kCtrlFd = 1u << 0;
constexpr uint32_t kCtrlAsde = 1u << 5;
constexpr uint32_t kCtrlSlu = 1u << 6;
constexpr uint32_t kCtrlRst = 1u << 26;

// Interrupt cause bits (ICR/ICS/IMS/IMC share the numbering).
constexpr uint32_t kCauseTxdw = 1u << 0;
constexpr uint32_t kCauseTxqe = 1u << 1;
constexpr uint32_t kCauseLsc = 1u << 2;
constexpr uint32_t kCauseRxo = 1u << 6;
constexpr uint32_t kCauseRxt0 = 1u << 7;

// RCTL bits.
constexpr uint32_t kRctlEn = 1u << 1;
constexpr uint32_t kRctlUpe = 1u << 3;
constexpr uint32_t kRctlMpe = 1u << 4;
constexpr uint32_t kRctlBam = 1u << 15;
constexpr uint32_t kRctlBsex = 1u << 25;

// TCTL bits.
constexpr uint32_t kTctlEn = 1u << 1;

// TX descriptor command bits.
constexpr uint8_t kTxCmdEop = 1u << 0;
constexpr uint8_t kTxCmdRs = 1u << 3;

// RX descriptor status bits.
constexpr uint8_t kRxStatDd = 1u << 0;
constexpr uint8_t kRxStatEop = 1u << 1;

// Reserved regs_fallback_ slots for PHY state (see file comment).
constexpr uint32_t kPhyFallbackBase = 0xF00;  // 32 PHY registers
constexpr uint32_t kPhyMaskFallback = 0xF20;  // bitmask of written regs

constexpr size_t kDescSize = 16;
// Sanity cap on a gathered TX frame; legacy descriptors carry at most a
// jumbo frame in practice. Excess bytes are consumed but not appended.
constexpr size_t kMaxTxFrame = 128 * 1024;

uint16_t Load16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}
uint64_t Load64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; --i) v = (v << 8) | p[i];
    return v;
}
void Store16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v);
    p[1] = static_cast<uint8_t>(v >> 8);
}

} // namespace

E1000Nic::E1000Nic(GuestMemory& mem, IIrqSink& irq, uint32_t gsi,
                   std::array<uint8_t, 6> mac, TxBackend backend)
    : mem_(mem), irq_(irq), gsi_(gsi),
      // 3 MSI-X vectors (0 = RX, 1 = TX, 2 = other/link); table/PBA in
      // BAR0 at 0x10000/0x10100, inside the 128 KiB register BAR.
      msix_(3, 0, 0x10000, 0x10100),
      backend_(std::move(backend)), mac_(mac) {
    InitStandardConfig(0x8086, 0x100E);  // subsystem 8086:100E
    cfg_[0x08] = 2;                      // revision
    cfg_[0x3C] = static_cast<uint8_t>(gsi_);
    // BAR0 stays a 32-bit 128 KiB memory BAR and BAR2 a 64-byte I/O
    // BAR, as before (only NVMe moved to a 64-bit BAR in v2.8.0).
    ConfigureBar(0, 0x20000, false);
    ConfigureBar(2, 0x40, true);
    msix_.SetSink(&irq_);
    InstallMsiX(&msix_);
    ResetLocked(); // MSI-X state survives CTRL.RST; config is not reset
}

void E1000Nic::OnMsiXChanged() {
    std::lock_guard<std::mutex> lock(mtx_);
    if (msix_.Enabled())
        RaiseMsixForCauseLocked(icr_ & ims_); // causes already pending
    UpdateIrqLocked(); // drops INTx while MSI-X is enabled
}

void E1000Nic::RaiseMsixForCauseLocked(uint32_t cause) {
    // Caller holds mtx_ and has already applied the IMS mask. Vector
    // map: 0 = RX (RXT0/RXO), 1 = TX (TXDW/TXQE), 2 = everything else
    // (link status change and any other cause bit).
    if (!msix_.Enabled() || cause == 0) return;
    constexpr uint32_t kRxCauses = kCauseRxt0 | kCauseRxo;
    constexpr uint32_t kTxCauses = kCauseTxdw | kCauseTxqe;
    if (cause & kRxCauses) msix_.Raise(0, irq_);
    if (cause & kTxCauses) msix_.Raise(1, irq_);
    if (cause & ~(kRxCauses | kTxCauses)) msix_.Raise(2, irq_);
}

void E1000Nic::OnBarMapped(int bar_index, uint64_t addr, uint64_t size, bool is_io) {
    if (bar_cb_) bar_cb_(bar_index, addr, size, is_io);
}

void E1000Nic::ResetLocked() {
    ctrl_ = kCtrlFd | kCtrlAsde | kCtrlSlu;  // 0x61
    // FD | LU | ASDV=2 (1000 Mb/s) | MTXCKOK; PCI66 = 0.
    status_ = (1u << 0) | (1u << 1) | (2u << 8) | (1u << 10);
    ctrl_ext_ = 0;
    icr_ = 0;
    ims_ = 0;
    rctl_ = 0;
    tctl_ = 0;
    tipg_ = 0;
    rdba_ = tdba_ = 0;
    rdlen_ = tdlen_ = 0;
    rdh_ = rdt_ = tdh_ = tdt_ = 0;
    ioaddr_ = 0;
    for (uint32_t& v : ral_) v = 0;
    for (uint32_t& v : rah_) v = 0;
    for (uint32_t& v : mta_) v = 0;
    for (uint32_t& v : regs_fallback_) v = 0;
    regs_fallback_[kRegPba / 4] = 0x30;  // 48 KiB RX packet buffer
    // MAC (preserved across reset) in receive-address pair 0, AV set.
    ral_[0] = mac_[0] | (mac_[1] << 8) | (mac_[2] << 16) |
              (static_cast<uint32_t>(mac_[3]) << 24);
    rah_[0] = mac_[4] | (mac_[5] << 8) | (1u << 31);
    // Link came up with the reset: report it once the guest unmasks LSC.
    RaiseCauseLocked(kCauseLsc);
}

void E1000Nic::UpdateIrqLocked() {
    // While MSI-X is enabled the INTx line stays deasserted; causes
    // raise MSI-X vectors from RaiseCauseLocked instead.
    irq_.SetIrqLine(gsi_, !msix_.Enabled() && (icr_ & ims_) != 0);
}

void E1000Nic::RaiseCauseLocked(uint32_t bits) {
    icr_ |= bits;
    RaiseMsixForCauseLocked(bits & ims_);
    UpdateIrqLocked();
}

uint16_t E1000Nic::EepromWord(int addr) const {
    // 64-word EEPROM. Words 0..2 hold the MAC, word 0x0A the device ID,
    // word 0x0D the checksum making words 0..0x0D sum to 0xBABA.
    uint16_t words[14]{};
    words[0] = static_cast<uint16_t>(mac_[0] | (mac_[1] << 8));
    words[1] = static_cast<uint16_t>(mac_[2] | (mac_[3] << 8));
    words[2] = static_cast<uint16_t>(mac_[4] | (mac_[5] << 8));
    words[3] = 0x0000;  // compatibility
    words[0x0A] = 0x100E;
    uint32_t sum = 0;
    for (int i = 0; i < 0x0D; ++i) sum += words[i];
    words[0x0D] = static_cast<uint16_t>(0xBABA - (sum & 0xFFFF));
    addr &= 63;
    return addr < 14 ? words[addr] : 0;
}

uint32_t E1000Nic::ReadRegLocked(uint32_t reg) {
    switch (reg) {
        case kRegCtrl: return ctrl_;
        case kRegStatus: return status_;
        case kRegEecd: return 0x100;  // EEP_PRES; SK/CS/DI/DO idle low
        case kRegCtrlExt: return ctrl_ext_;
        case kRegIcr: {
            uint32_t v = icr_;
            icr_ = 0;
            UpdateIrqLocked();
            return v;
        }
        case kRegIcs: return icr_;
        case kRegIms: return ims_;
        case kRegImc: return ims_;
        case kRegRctl: return rctl_;
        case kRegTctl: return tctl_;
        case kRegTipg: return tipg_;
        case kRegRdbal: return static_cast<uint32_t>(rdba_);
        case kRegRdbah: return static_cast<uint32_t>(rdba_ >> 32);
        case kRegRdlen: return rdlen_;
        case kRegRdh: return rdh_;
        case kRegRdt: return rdt_;
        case kRegTdbal: return static_cast<uint32_t>(tdba_);
        case kRegTdbah: return static_cast<uint32_t>(tdba_ >> 32);
        case kRegTdlen: return tdlen_;
        case kRegTdh: return tdh_;
        case kRegTdt: return tdt_;
        default: break;
    }
    if (reg >= kRegMta && reg < kRegMta + 128 * 4) return mta_[(reg - kRegMta) / 4];
    if (reg >= kRegRal && reg < kRegRal + 16 * 8) {
        uint32_t idx = (reg - kRegRal) / 8;
        return ((reg - kRegRal) % 8 == 0) ? ral_[idx] : rah_[idx];
    }
    // Stored-only registers (ITR, FCT, AIT, LEDCTL, PBA, RDTR, RXDCTL,
    // RADV, TIDV, TXDCTL, TADV, RXCSUM, RFCTL, EERD/MDIC read-back, ...)
    // and anything else below 0x4000.
    if (reg < 0x4000) return regs_fallback_[reg / 4];
    return 0;
}

void E1000Nic::WriteRegLocked(uint32_t reg, uint32_t value) {
    switch (reg) {
        case kRegCtrl:
            if (value & kCtrlRst) {
                ResetLocked();  // RST is self-clearing; other bits ignored
            } else {
                ctrl_ = value;
            }
            return;
        case kRegStatus:
            return;  // read-only
        case kRegEecd:
            return;  // bit-bang pins not modelled; read returns EEP_PRES
        case kRegEerd: {
            uint32_t result = value;
            if (value & (1u << 0)) {  // START: complete immediately
                int addr = static_cast<int>((value >> 8) & 0xFF) & 63;
                result &= ~(1u << 0);            // START cleared
                result |= (1u << 4);             // DONE
                result = (result & 0xFFFFu) |
                         (static_cast<uint32_t>(EepromWord(addr)) << 16);
            }
            regs_fallback_[kRegEerd / 4] = result;
            return;
        }
        case kRegCtrlExt:
            ctrl_ext_ = value;
            return;
        case kRegMdic: {
            uint32_t data = value & 0xFFFF;
            uint32_t phy_reg = (value >> 16) & 0x1F;
            uint32_t opcode = (value >> 26) & 0x3;  // 1=write, 2=read
            uint32_t result = value & ~(1u << 30);  // ERROR clear
            result |= (1u << 28);                   // READY: completes now
            if (opcode == 1) {
                regs_fallback_[kPhyFallbackBase + phy_reg] = data;
                regs_fallback_[kPhyMaskFallback] |= (1u << phy_reg);
            } else if (opcode == 2) {
                uint16_t phy_value;
                if (regs_fallback_[kPhyMaskFallback] & (1u << phy_reg)) {
                    phy_value = static_cast<uint16_t>(
                        regs_fallback_[kPhyFallbackBase + phy_reg]);
                } else {
                    switch (phy_reg) {
                        case 0:  phy_value = 0x1340; break;  // BMCR: autoneg, FD
                        case 1:  // BMSR: link up + autoneg complete
                            phy_value = static_cast<uint16_t>(
                                0x796D | (1u << 2) | (1u << 5));
                            break;
                        case 2:  phy_value = 0x0141; break;  // PHYID1
                        case 3:  phy_value = 0x0C22; break;  // PHYID2
                        case 4:  phy_value = 0x01E1; break;  // ANAR
                        case 5:  phy_value = 0x41E1; break;  // ANLPAR
                        case 9:  phy_value = 0x0300; break;  // 1000BASE-T control
                        case 10: phy_value = 0x7800; break;  // 1000BASE-T status
                        case 0x10:  // PHY-specific status: 1000 Mb/s, FD, link
                            phy_value = static_cast<uint16_t>(
                                (2u << 14) | (1u << 13) | (1u << 10));
                            break;
                        default: phy_value = 0; break;
                    }
                }
                result = (result & ~0xFFFFu) | phy_value;
            } else {
                result |= (1u << 30);  // ERROR: invalid opcode
            }
            regs_fallback_[kRegMdic / 4] = result;
            return;
        }
        case kRegIcr:
            return;  // cleared by reading; writes ignored
        case kRegIcs:
            RaiseCauseLocked(value);
            return;
        case kRegIms:
            ims_ |= value;
            // Causes already latched in ICR that this write unmasks
            // raise their MSI-X vector now (INTx re-evaluates below).
            RaiseMsixForCauseLocked(icr_ & value);
            UpdateIrqLocked();
            return;
        case kRegImc:
            ims_ &= ~value;
            UpdateIrqLocked();
            return;
        case kRegRctl: rctl_ = value; return;
        case kRegTctl: tctl_ = value; return;
        case kRegTipg: tipg_ = value; return;
        case kRegRdbal:
            rdba_ = (rdba_ & 0xFFFFFFFF00000000ull) | value;
            return;
        case kRegRdbah:
            rdba_ = (rdba_ & 0xFFFFFFFFull) | (static_cast<uint64_t>(value) << 32);
            return;
        case kRegRdlen: rdlen_ = value; return;
        case kRegRdh: rdh_ = value; return;
        case kRegRdt: rdt_ = value; return;
        case kRegTdbal:
            tdba_ = (tdba_ & 0xFFFFFFFF00000000ull) | value;
            return;
        case kRegTdbah:
            tdba_ = (tdba_ & 0xFFFFFFFFull) | (static_cast<uint64_t>(value) << 32);
            return;
        case kRegTdlen: tdlen_ = value; return;
        case kRegTdh: tdh_ = value; return;
        case kRegTdt:
            tdt_ = value;
            if (tctl_ & kTctlEn) ProcessTxLocked();
            return;
        default: break;
    }
    if (reg >= kRegMta && reg < kRegMta + 128 * 4) {
        mta_[(reg - kRegMta) / 4] = value;
        return;
    }
    if (reg >= kRegRal && reg < kRegRal + 16 * 8) {
        uint32_t idx = (reg - kRegRal) / 8;
        if ((reg - kRegRal) % 8 == 0) ral_[idx] = value;
        else rah_[idx] = value;
        return;
    }
    if (reg < 0x4000) regs_fallback_[reg / 4] = value;
    // Unhandled registers at/above 0x4000 are dropped.
}

void E1000Nic::ProcessTxLocked() {
    uint32_t count = tdlen_ / static_cast<uint32_t>(kDescSize);
    if (count == 0) return;
    tdh_ %= count;
    const uint32_t target = tdt_ % count;

    // A frame is only consumed once its EOP descriptor is in the ring:
    // scan ahead first so a partial frame survives across TDT writes
    // (there is no member storage for a half-gathered frame).
    uint32_t budget = count * 4;  // corrupt-ring guard
    while (tdh_ != target && budget > 0) {
        std::vector<uint8_t> frame;
        uint32_t scan = tdh_;
        bool found_eop = false;
        while (scan != target && budget > 0) {
            --budget;
            uint8_t desc[kDescSize];
            if (!mem_.Read(tdba_ + static_cast<uint64_t>(scan) * kDescSize,
                           desc, kDescSize)) {
                break;
            }
            uint16_t len = Load16(desc + 8);
            uint8_t cmd = desc[11];
            if (len > 0 && frame.size() < kMaxTxFrame) {
                size_t take = std::min<size_t>(len, kMaxTxFrame - frame.size());
                size_t old = frame.size();
                frame.resize(old + take);
                if (!mem_.Read(Load64(desc), frame.data() + old, take)) {
                    frame.resize(old);  // unreadable payload: send what we have
                }
            }
            scan = (scan + 1) % count;
            if (cmd & kTxCmdEop) {
                found_eop = true;
                break;
            }
        }
        if (!found_eop) break;  // wait for the rest of the frame

        // Write back DD on descriptors that asked for a report (RS),
        // then advance the head past the whole frame.
        for (uint32_t i = tdh_; i != scan; i = (i + 1) % count) {
            uint8_t desc[kDescSize];
            uint64_t desc_gpa = tdba_ + static_cast<uint64_t>(i) * kDescSize;
            if (mem_.Read(desc_gpa, desc, kDescSize) && (desc[11] & kTxCmdRs)) {
                uint8_t status = static_cast<uint8_t>(desc[12] | 1u);  // DD
                mem_.Write(desc_gpa + 12, &status, 1);
            }
        }
        tdh_ = scan;

        ++tx_frames_;
        if (backend_) {
            std::vector<uint8_t> reply;
            // Invoked under mtx_; the reply re-enters via InjectRxLocked.
            if (backend_(frame.data(), frame.size(), reply) && !reply.empty()) {
                InjectRxLocked(reply.data(), reply.size());
            }
        } else {
            ++tx_dropped_;
        }
    }

    uint32_t cause = kCauseTxdw;
    if (tdh_ == target) cause |= kCauseTxqe;
    RaiseCauseLocked(cause);
}

bool E1000Nic::InjectRx(const uint8_t* frame, size_t len) {
    std::lock_guard<std::mutex> lock(mtx_);
    return InjectRxLocked(frame, len);
}

bool E1000Nic::InjectRxLocked(const uint8_t* frame, size_t len) {
    if (!(rctl_ & kRctlEn) || frame == nullptr || len < 6) return false;

    // Destination filter.
    bool broadcast = true;
    for (int i = 0; i < 6; ++i) broadcast &= (frame[i] == 0xFF);
    if (broadcast) {
        if (!(rctl_ & (kRctlBam | kRctlUpe | kRctlMpe))) return false;
    } else if (frame[0] & 1u) {  // multicast: MPE only, no MTA hash
        if (!(rctl_ & kRctlMpe)) return false;
    } else if (!(rctl_ & kRctlUpe)) {
        bool match = false;
        for (int i = 0; i < 16 && !match; ++i) {
            if (!(rah_[i] & (1u << 31))) continue;  // AV
            uint8_t addr[6] = {
                static_cast<uint8_t>(ral_[i]),
                static_cast<uint8_t>(ral_[i] >> 8),
                static_cast<uint8_t>(ral_[i] >> 16),
                static_cast<uint8_t>(ral_[i] >> 24),
                static_cast<uint8_t>(rah_[i]),
                static_cast<uint8_t>(rah_[i] >> 8),
            };
            match = std::memcmp(addr, frame, 6) == 0;
        }
        if (!match) return false;
    }

    uint32_t count = rdlen_ / static_cast<uint32_t>(kDescSize);
    if (count == 0) return false;
    rdh_ %= count;
    const uint32_t tail = rdt_ % count;

    uint32_t bsize = (rctl_ >> 16) & 0x3;
    uint32_t bufsize;
    if (rctl_ & kRctlBsex) {
        bufsize = (bsize == 1) ? 16384 : (bsize == 2) ? 8192
                  : (bsize == 3) ? 4096 : 2048;
    } else {
        bufsize = (bsize == 0) ? 2048 : (bsize == 1) ? 1024
                  : (bsize == 2) ? 512 : 256;
    }

    // Slots from RDH up to but not including RDT are available.
    uint32_t available = (tail + count - rdh_) % count;
    size_t needed = (len + bufsize - 1) / bufsize;
    if (needed > available) {
        RaiseCauseLocked(kCauseRxo);
        return false;
    }

    // Validate every descriptor and payload buffer before writing any,
    // so a bad descriptor cannot leave a half-delivered frame.
    std::vector<uint64_t> buffers;
    buffers.reserve(needed);
    for (size_t i = 0; i < needed; ++i) {
        uint32_t slot = (rdh_ + static_cast<uint32_t>(i)) % count;
        uint8_t desc[kDescSize];
        uint64_t desc_gpa = rdba_ + static_cast<uint64_t>(slot) * kDescSize;
        if (!mem_.Read(desc_gpa, desc, kDescSize)) return false;
        size_t chunk = std::min<size_t>(bufsize, len - i * bufsize);
        if (mem_.HostPtr(Load64(desc), chunk) == nullptr) return false;
        buffers.push_back(Load64(desc));
    }

    for (size_t i = 0; i < needed; ++i) {
        uint32_t slot = (rdh_ + static_cast<uint32_t>(i)) % count;
        uint64_t desc_gpa = rdba_ + static_cast<uint64_t>(slot) * kDescSize;
        size_t chunk = std::min<size_t>(bufsize, len - i * bufsize);
        mem_.Write(buffers[i], frame + i * bufsize, chunk);
        uint8_t tail_bytes[8] = {};  // length, checksum, status, errors, special
        Store16(tail_bytes, static_cast<uint16_t>(chunk));
        tail_bytes[4] = static_cast<uint8_t>(
            kRxStatDd | (i + 1 == needed ? kRxStatEop : 0));
        mem_.Write(desc_gpa + 8, tail_bytes, sizeof(tail_bytes));
        rdh_ = (slot + 1) % count;
    }

    ++rx_frames_;
    RaiseCauseLocked(kCauseRxt0);
    return true;
}

uint64_t E1000Nic::Read(uint64_t offset, uint32_t size) {
    std::lock_guard<std::mutex> lock(mtx_);
    if (size == 0) return 0;
    uint64_t msix_val = 0;
    if (msix_.MmioRead(offset, size, msix_val)) return msix_val;
    if (size > 4) {  // dword register file: split wide accesses
        uint64_t lo = 0, hi = 0;
        {
            uint32_t reg = static_cast<uint32_t>(offset & ~3ull);
            uint32_t shift = static_cast<uint32_t>(offset & 3) * 8;
            lo = (ReadRegLocked(reg) >> shift) & 0xFFFFFFFFull;
            hi = ReadRegLocked(reg + 4);
        }
        uint64_t v = lo | (hi << 32);
        if (size < 8) v &= (1ull << (size * 8)) - 1;
        return v;
    }
    uint32_t reg = static_cast<uint32_t>(offset & ~3ull);
    uint32_t shift = static_cast<uint32_t>(offset & 3) * 8;
    uint64_t v = ReadRegLocked(reg) >> shift;
    if (size < 4) v &= (1ull << (size * 8)) - 1;
    return v;
}

void E1000Nic::Write(uint64_t offset, uint32_t size, uint64_t value) {
    std::lock_guard<std::mutex> lock(mtx_);
    if (size == 0) return;
    if (msix_.MmioWrite(offset, size, value)) return;
    if (size > 4) {
        uint32_t reg = static_cast<uint32_t>(offset & ~3ull);
        WriteRegLocked(reg, static_cast<uint32_t>(value));
        WriteRegLocked(reg + 4, static_cast<uint32_t>(value >> 32));
        return;
    }
    uint32_t reg = static_cast<uint32_t>(offset & ~3ull);
    if (size == 4 && (offset & 3) == 0) {
        WriteRegLocked(reg, static_cast<uint32_t>(value));
        return;
    }
    uint32_t shift = static_cast<uint32_t>(offset & 3) * 8;
    uint32_t mask = ((1u << (size * 8)) - 1) << shift;
    uint32_t bits = (static_cast<uint32_t>(value) << shift) & mask;
    // Set/clear-semantics registers take the shifted bits alone; a
    // read-modify-write merge would re-apply bits outside the access
    // (for IMC, clearing mask bits the guest never wrote).
    if (reg == kRegIcs || reg == kRegIms || reg == kRegImc) {
        WriteRegLocked(reg, bits);
        return;
    }
    // ICR is read-to-clear: never read it back for a merge.
    uint32_t current = (reg == kRegIcr) ? 0 : ReadRegLocked(reg);
    WriteRegLocked(reg, (current & ~mask) | bits);
}

} // namespace noware::vmm
