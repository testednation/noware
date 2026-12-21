// Intel ICH9-class AHCI HBA (8086:2922, class 010601), ABAR on BAR5.
//
// Synchronous device model: writing PxCI executes the slot(s) immediately
// (data moved through the PRDT scatter-gather list via GuestMemory), then
// the received-FIS area, PxIS / HBA IS, PxTFD and the interrupt (MSI-X
// per-port vector when enabled, level INTx otherwise) are updated exactly
// as a completed command would leave them. There is no
// command queueing delay to model — NCQ tags complete in issue order and
// are reported through the Set Device Bits FIS / PxSACT like hardware.
//
// Portable C++20: no OS headers.

#include "noware/devices.h"

#include <algorithm>
#include <cstring>
#include <vector>

namespace noware::vmm {
namespace {

// ---- HBA register offsets ----
constexpr uint32_t kHbaCap = 0x00;
constexpr uint32_t kHbaGhc = 0x04;
constexpr uint32_t kHbaIs = 0x08;
constexpr uint32_t kHbaPi = 0x0C;
constexpr uint32_t kHbaVs = 0x10;
constexpr uint32_t kHbaCccCtl = 0x14;
constexpr uint32_t kHbaCccPorts = 0x18;
constexpr uint32_t kHbaEmLoc = 0x1C;
constexpr uint32_t kHbaEmCtl = 0x20;
constexpr uint32_t kHbaCap2 = 0x24;
constexpr uint32_t kHbaBohc = 0x28;

// GHC bits. The header provides no storage for BOHC, so its five defined
// bits are parked in otherwise-unused GHC bits 8..12 of ghc_ (never
// visible through the GHC register, which reads back AE/IE only).
constexpr uint32_t kGhcHr = 1u << 0;
constexpr uint32_t kGhcIe = 1u << 1;
constexpr uint32_t kGhcAe = 1u << 31;
constexpr uint32_t kBohcShift = 8;
constexpr uint32_t kBohcMask = 0x1Fu << kBohcShift;
constexpr uint32_t kBohcBos = 1u << 0; // BIOS owned semaphore
constexpr uint32_t kBohcOos = 1u << 1; // OS owned semaphore

// ---- Port register offsets (base 0x100 + p*0x80) ----
constexpr uint32_t kPortBase = 0x100;
constexpr uint32_t kPortStride = 0x80;
constexpr uint32_t kPxClb = 0x00;
constexpr uint32_t kPxClbu = 0x04;
constexpr uint32_t kPxFb = 0x08;
constexpr uint32_t kPxFbu = 0x0C;
constexpr uint32_t kPxIs = 0x10;
constexpr uint32_t kPxIe = 0x14;
constexpr uint32_t kPxCmd = 0x18;
constexpr uint32_t kPxTfd = 0x20;
constexpr uint32_t kPxSig = 0x24;
constexpr uint32_t kPxSsts = 0x28;
constexpr uint32_t kPxSctl = 0x2C;
constexpr uint32_t kPxSerr = 0x30;
constexpr uint32_t kPxSact = 0x34;
constexpr uint32_t kPxCi = 0x38;
constexpr uint32_t kPxSntf = 0x3C;
constexpr uint32_t kPxFbs = 0x40;

// PxCMD bits
constexpr uint32_t kCmdSt = 1u << 0;
constexpr uint32_t kCmdClo = 1u << 3;
constexpr uint32_t kCmdFre = 1u << 4;
constexpr uint32_t kCmdFr = 1u << 14;
constexpr uint32_t kCmdCr = 1u << 15;
constexpr uint32_t kCmdAtapi = 1u << 24;

// PxIS bits we raise
constexpr uint32_t kIsDhrs = 1u << 0; // D2H Register FIS received
constexpr uint32_t kIsPss = 1u << 1;  // PIO Setup FIS received
constexpr uint32_t kIsSdbs = 1u << 3; // Set Device Bits FIS received
constexpr uint32_t kIsTfes = 1u << 30; // Task file error

// ATA status / error values
constexpr uint8_t kStatusDrdy = 0x40;
constexpr uint8_t kStatusErr = 0x41;      // DRDY | ERR
constexpr uint8_t kStatusAbort = 0x51;    // DRDY | DSC | ERR (identify/packet abort)
constexpr uint8_t kErrorAbort = 0x04;     // ABRT
constexpr uint8_t kErrorUnc = 0x10;       // UNC (out of range / media error)

// fis_regs convention between ExecuteSlot and CompleteCommand (private
// interface): a 32-byte block whose first 16 bytes are the register image
// to echo in the D2H / PIO Setup FIS (same layout as the H2D FIS:
// [4..6] LBA, [7] device, [8..10] LBA exp, [12..13] count), followed by
// metadata: [16..19] transfer byte count (LE), [20] direction
// (1 = device->host), [21] NCQ tag.
constexpr int kFisMetaCount = 16;
constexpr int kFisMetaDir = 20;
constexpr int kFisMetaTag = 21;

uint32_t Load32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

void Store32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

// ---- PRDT scatter-gather ----

struct PrdtEntry {
    uint64_t dba = 0;
    uint32_t bytes = 0;
    bool ioc = false;
};

std::vector<PrdtEntry> ReadPrdt(GuestMemory& mem, uint64_t ctba, uint32_t prdtl) {
    std::vector<PrdtEntry> entries;
    entries.reserve(prdtl);
    for (uint32_t i = 0; i < prdtl; ++i) {
        uint8_t raw[16]{};
        PrdtEntry e;
        if (mem.Read(ctba + 0x80 + (uint64_t)i * 16, raw, sizeof(raw))) {
            e.dba = (uint64_t)Load32(raw) | ((uint64_t)Load32(raw + 4) << 32);
            uint32_t dbc = Load32(raw + 12);
            e.bytes = (dbc & 0x3FFFFFu) + 1; // DBC = byte count - 1
            e.ioc = (dbc & 0x80000000u) != 0;
        }
        entries.push_back(e);
    }
    return entries;
}

uint64_t PrdtCapacity(const std::vector<PrdtEntry>& entries) {
    uint64_t cap = 0;
    for (const auto& e : entries) cap += e.bytes;
    return cap;
}

// Copy a small host buffer (IDENTIFY data, ATAPI sense/inquiry/...) into
// the guest through the PRDT, truncating to PRDT capacity.
uint64_t ScatterToGuest(GuestMemory& mem, const std::vector<PrdtEntry>& entries,
                        const uint8_t* src, size_t len) {
    uint64_t done = 0;
    for (const auto& e : entries) {
        if (done >= len) break;
        size_t chunk = (size_t)std::min<uint64_t>(e.bytes, len - done);
        if (chunk == 0) continue;
        if (!mem.Write(e.dba, src + done, chunk)) break;
        done += chunk;
    }
    return done;
}

// Stream disk -> guest PRDT in bounded chunks (never buffer a whole
// 32 MiB DMA EXT transfer). Returns false on disk/guest access failure;
// `done` reports bytes actually transferred.
bool StreamDiskToGuest(GuestMemory& mem, blk::IBlockDevice& disk, uint64_t disk_off,
                       const std::vector<PrdtEntry>& entries, uint64_t len, uint64_t& done) {
    done = 0;
    if (len == 0) return true;
    std::vector<uint8_t> buf((size_t)std::min<uint64_t>(len, 256 * 1024));
    for (const auto& e : entries) {
        uint32_t entry_off = 0;
        while (entry_off < e.bytes && done < len) {
            size_t sub = (size_t)std::min<uint64_t>(
                {e.bytes - entry_off, len - done, (uint64_t)buf.size()});
            if (!disk.Read(disk_off + done, buf.data(), sub)) return false;
            if (!mem.Write(e.dba + entry_off, buf.data(), sub)) return false;
            entry_off += (uint32_t)sub;
            done += sub;
        }
        if (done >= len) break;
    }
    return true;
}

bool StreamGuestToDisk(GuestMemory& mem, blk::IBlockDevice& disk, uint64_t disk_off,
                       const std::vector<PrdtEntry>& entries, uint64_t len, uint64_t& done) {
    done = 0;
    if (len == 0) return true;
    std::vector<uint8_t> buf((size_t)std::min<uint64_t>(len, 256 * 1024));
    for (const auto& e : entries) {
        uint32_t entry_off = 0;
        while (entry_off < e.bytes && done < len) {
            size_t sub = (size_t)std::min<uint64_t>(
                {e.bytes - entry_off, len - done, (uint64_t)buf.size()});
            if (!mem.Read(e.dba + entry_off, buf.data(), sub)) return false;
            if (!disk.Write(disk_off + done, buf.data(), sub)) return false;
            entry_off += (uint32_t)sub;
            done += sub;
        }
        if (done >= len) break;
    }
    return true;
}

// ---- IDENTIFY data (mirrors storage_ide.cpp conventions) ----

void PutIdentifyString(uint16_t* id, int word_off, int word_cnt, const char* s) {
    size_t slen = std::strlen(s);
    for (int i = 0; i < word_cnt; ++i) {
        char c1 = (size_t)(i * 2) < slen ? s[i * 2] : ' ';
        char c2 = (size_t)(i * 2 + 1) < slen ? s[i * 2 + 1] : ' ';
        id[word_off + i] = (uint16_t)(((uint8_t)c1 << 8) | (uint8_t)c2);
    }
}

void FinishIdentify(uint16_t id[256]) {
    // Word 255: signature 0xA5 in the low byte, checksum in the high byte
    // so the sum of all 512 bytes is zero.
    id[255] = 0x00A5;
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(id);
    uint32_t sum = 0;
    for (int i = 0; i < 512; ++i) sum += bytes[i];
    uint8_t check = (uint8_t)((256 - (sum & 0xFF)) & 0xFF);
    id[255] = (uint16_t)(((uint16_t)check << 8) | 0xA5);
}

void BuildIdentify(blk::IBlockDevice& disk, bool atapi, uint16_t id[256]) {
    std::memset(id, 0, 512);
    uint64_t secs = disk.SizeBytes() / 512ULL;

    if (atapi) {
        id[0] = 0x8580; // ATAPI CD-ROM, 12-byte packet, removable
        PutIdentifyString(id, 10, 10, "NWCDROM001");
        PutIdentifyString(id, 23, 4, "1.0");
        PutIdentifyString(id, 27, 20, "NoWare AHCI Virtual DVD-ROM");
        id[49] = 0x0200; // LBA (mirrors IDE ATAPI identify)
        id[76] = 0x090E; // SATA Gen1/2/3 + NCQ-capable link
        id[80] = 0x01F0; // ATA8-ACS and earlier
        id[88] = 0x407F; // UDMA modes 0-6 supported, mode 6 selected
        FinishIdentify(id);
        return;
    }

    id[0] = 0x0040;
    id[1] = 16383;
    id[3] = 16;
    id[6] = 63;
    PutIdentifyString(id, 10, 10, "NWAHCI0001");
    PutIdentifyString(id, 23, 4, "1.0");
    PutIdentifyString(id, 27, 20, "NoWare AHCI Virtual Disk");
    id[47] = 0x8010; // READ/WRITE MULTIPLE max 16 sectors per block
    id[49] = 0x0300; // LBA + DMA
    id[50] = 0x4000; // Standby timer values as specified
    id[51] = 0x0200; // PIO mode 2 cycle timing (legacy)
    id[52] = 0x0200; // DMA mode 2 cycle timing (legacy)
    id[53] = 0x0007; // Words 64-70 and 88 are valid
    id[54] = 16383;
    id[55] = 16;
    id[56] = 63;
    uint32_t cap28 = (uint32_t)std::min<uint64_t>(secs, 0x0FFFFFFFULL);
    id[57] = (uint16_t)(cap28 & 0xFFFF);
    id[58] = (uint16_t)(cap28 >> 16);
    id[59] = 0x0110; // Multiple sector setting valid, 16 sectors
    id[60] = (uint16_t)(cap28 & 0xFFFF);
    id[61] = (uint16_t)(cap28 >> 16);
    id[63] = 0x0407; // Multiword DMA modes 0-2 supported, mode 2 selected
    id[64] = 0x0003; // Advanced PIO modes 3-4 supported
    id[65] = 120;    // Min multiword DMA cycle time (ns)
    id[66] = 120;    // Recommended multiword DMA cycle time (ns)
    id[67] = 120;    // Min PIO cycle time without flow control (ns)
    id[68] = 120;    // Min PIO cycle time with IORDY (ns)
    id[75] = 31;     // NCQ queue depth - 1 (32 tags)
    id[76] = 0x090E; // SATA Gen1/2/3, NCQ, READ LOG DMA EXT
    id[77] = 0x0002; // Non-zero buffer offsets supported
    id[78] = 0x0048; // DIPM + software settings preservation supported
    id[79] = 0x0048; // ... and enabled
    id[80] = 0x01F0; // ATA8-ACS and earlier
    id[81] = 0x003B; // Minor version (ATA8-ACS)
    // Command sets: SMART, power management, write cache, look-ahead, NOP.
    id[82] = 0x4069;
    // LBA48, FLUSH CACHE, FLUSH CACHE EXT (bits 15:14 = 01, valid).
    id[83] = 0x7400;
    id[84] = 0x4027; // SMART self-test/error log, GPL (validity bits set)
    id[85] = id[82]; // Enabled mirrors of 82-84
    id[86] = id[83];
    id[87] = id[84];
    id[88] = 0x407F; // UDMA modes 0-6 supported, mode 6 selected
    id[100] = (uint16_t)(secs & 0xFFFF);
    id[101] = (uint16_t)((secs >> 16) & 0xFFFF);
    id[102] = (uint16_t)((secs >> 32) & 0xFFFF);
    id[103] = (uint16_t)((secs >> 48) & 0xFFFF);
    id[106] = 0x6009; // Physical/logical sector size info (512B logical)
    id[117] = 256;    // Logical sector size: 256 words = 512 bytes
    id[118] = 0;
    id[209] = 0x4000; // Logical block alignment offset 0 (validity bit)
    id[217] = 1;      // Non-rotating media (SSD)
    id[222] = 0x0105; // Transport: SATA 3.x
    id[223] = 0x0000; // Transport additional info
    FinishIdentify(id);
}

} // namespace

// ------------------------------------------------------------------ ctor

AhciController::AhciController(GuestMemory& mem, IIrqSink& irq, uint32_t gsi)
    : mem_(mem), irq_(irq), gsi_(gsi),
      // 7 MSI-X vectors (0 = global, 1..6 = ports 0..5); table/PBA in
      // BAR5 above the port register blocks (0x100..0x400).
      msix_(7, 5, 0x800, 0x900) {
    InitStandardConfig(0x8086, 0x2922);
    // BAR5 (ABAR): 32-bit 4 KiB memory BAR, as on ICH9 hardware; the
    // MSI-X table (0x800) and PBA (0x900) fit inside it.
    ConfigureBar(5, 0x1000, false);
    cfg_[0x3C] = (uint8_t)(gsi & 0xFF); // Interrupt line
    cfg_[0x08] = 2;                     // Revision ID
    msix_.SetSink(&irq_);
    InstallMsiX(&msix_);
}

void AhciController::OnMsiXChanged() {
    std::lock_guard<std::mutex> lock(mtx_);
    UpdateIrqLocked(); // drop INTx; raise vectors for pending port IS
}

void AhciController::OnBarMapped(int bar_index, uint64_t addr, uint64_t size, bool is_io) {
    if (bar_cb_) bar_cb_(bar_index, addr, size, is_io);
}

bool AhciController::AttachDisk(int port, std::unique_ptr<blk::IBlockDevice> disk) {
    if (port < 0 || port >= kPorts) return false;
    std::lock_guard<std::mutex> lock(mtx_);
    Port& p = ports_[port];
    p.disk = std::move(disk);
    p.atapi = p.disk && (p.disk->Info().format == blk::DiskFormat::Iso);
    if (p.atapi)
        p.cmd |= kCmdAtapi;
    else
        p.cmd &= ~kCmdAtapi;
    ResetPort(port);
    UpdateIrqLocked();
    return true;
}

bool AhciController::PortHasDisk(int port) const {
    if (port < 0 || port >= kPorts) return false;
    return ports_[port].disk != nullptr;
}

// ------------------------------------------------------------------ resets

void AhciController::ResetPort(int p) {
    // COMRESET / attach state: signature and link status are derived from
    // the attached disk on read, so only the latched state is cleared.
    // CLB/FB/IE/CMD/SCTL survive a port reset, as on hardware.
    Port& port = ports_[p];
    port.is = 0;
    port.msix_signalled = false;
    port.serr = 0;
    port.ci = 0;
    port.sact = 0;
    port.tfd_status = kStatusDrdy;
    port.tfd_error = 0;
    port.sense_key = 0;
    port.sense_asc = 0;
    port.sense_ascq = 0;
}

void AhciController::ResetHba() {
    ghc_ &= kBohcMask; // AE/IE/HR cleared; BIOS handoff state preserved
    hba_is_ = 0;
    for (int i = 0; i < kPorts; ++i) {
        Port& port = ports_[i];
        port.clb_lo = port.clb_hi = 0;
        port.fb_lo = port.fb_hi = 0;
        port.ie = 0;
        port.cmd = port.atapi ? kCmdAtapi : 0;
        port.sctl = 0;
        ResetPort(i);
    }
    UpdateIrqLocked();
}

void AhciController::UpdateIrqLocked() {
    if (msix_.Enabled()) {
        // MSI-X mode: INTx held deasserted; each port whose IS is
        // asserting (HBA IS bit + PxIS & PxIE, GHC.IE set) raises its
        // per-port vector once per assertion. The signalled flag is
        // cleared when the assertion drops (guest W1C of PxIS/HBA IS,
        // IE cleared, reset), so the next completion raises again. A
        // masked vector lands in the PBA pending bit instead.
        irq_.SetIrqLine(gsi_, false);
        for (int i = 0; i < kPorts; ++i) {
            bool asserting = (ghc_ & kGhcIe) && (hba_is_ & (1u << i)) &&
                             (ports_[i].is & ports_[i].ie);
            if (asserting && !ports_[i].msix_signalled) {
                ports_[i].msix_signalled = true;
                msix_.Raise(static_cast<uint32_t>(1 + i), irq_);
            } else if (!asserting) {
                ports_[i].msix_signalled = false;
            }
        }
        return;
    }
    // INTx fallback (MSI-X disabled): level line from the same state.
    bool level = false;
    if (ghc_ & kGhcIe) {
        for (int i = 0; i < kPorts; ++i) {
            ports_[i].msix_signalled = false;
            if ((hba_is_ & (1u << i)) && (ports_[i].is & ports_[i].ie))
                level = true;
        }
    }
    irq_.SetIrqLine(gsi_, level);
}

// ------------------------------------------------------------------ MMIO

uint64_t AhciController::Read(uint64_t offset, uint32_t size) {
    std::lock_guard<std::mutex> lock(mtx_);
    if (size == 0) return 0;
    uint64_t msix_val = 0;
    if (msix_.MmioRead(offset, size, msix_val)) return msix_val;

    auto read_dword = [this](uint64_t off) -> uint32_t {
        if (off >= kPortBase && off < kPortBase + (uint64_t)kPorts * kPortStride) {
            int p = (int)((off - kPortBase) / kPortStride);
            uint32_t reg = (uint32_t)((off - kPortBase) % kPortStride);
            return PortRead(p, reg);
        }
        switch (off) {
            case kHbaCap:
                // S64A | SNCQ | SSS | SAL | SCLO | SAM | NCS=31 | NP
                return (1u << 31) | (1u << 30) | (1u << 27) | (1u << 25) |
                       (1u << 24) | (1u << 18) | (31u << 8) | (uint32_t)(kPorts - 1);
            case kHbaGhc:
                return ghc_ & (kGhcAe | kGhcIe);
            case kHbaIs:
                return hba_is_;
            case kHbaPi:
                return (1u << kPorts) - 1;
            case kHbaVs:
                return 0x00010301; // AHCI 1.3.1
            case kHbaCap2:
                return 1u << 0; // BOH: BIOS/OS handoff supported
            case kHbaBohc:
                return (ghc_ & kBohcMask) >> kBohcShift;
            case kHbaCccCtl:
            case kHbaCccPorts:
            case kHbaEmLoc:
            case kHbaEmCtl:
            default:
                // CCC / enclosure management are not advertised in CAP
                // (CCCS/EMS clear), so these read as zero.
                return 0;
        }
    };

    if (size > 4) { // 64-bit (or wider) access: two dwords, low first
        uint64_t lo = read_dword(offset & ~3ULL);
        uint64_t hi = read_dword((offset & ~3ULL) + 4);
        return lo | (hi << 32);
    }
    uint32_t shift = (uint32_t)(offset & 3) * 8;
    uint32_t dword = read_dword(offset & ~3ULL);
    uint32_t mask = (size == 4) ? 0xFFFFFFFFu : ((1u << (size * 8)) - 1);
    return (dword >> shift) & mask;
}

void AhciController::Write(uint64_t offset, uint32_t size, uint64_t value) {
    std::lock_guard<std::mutex> lock(mtx_);
    if (size == 0) return;
    if (msix_.MmioWrite(offset, size, value)) return;

    auto write_dword = [this](uint64_t off, uint32_t v) {
        if (off >= kPortBase && off < kPortBase + (uint64_t)kPorts * kPortStride) {
            int p = (int)((off - kPortBase) / kPortStride);
            uint32_t reg = (uint32_t)((off - kPortBase) % kPortStride);
            PortWrite(p, reg, v);
            return;
        }
        switch (off) {
            case kHbaGhc:
                if (v & kGhcHr) {
                    ResetHba(); // HR self-clears; AE/IE cleared by reset
                } else {
                    ghc_ = (ghc_ & kBohcMask) | (v & (kGhcAe | kGhcIe));
                    UpdateIrqLocked();
                }
                break;
            case kHbaIs:
                hba_is_ &= ~v; // W1C
                UpdateIrqLocked();
                break;
            case kHbaBohc: {
                uint32_t bohc = v & 0x1Fu;
                if (bohc & kBohcOos) bohc &= ~kBohcBos; // no BIOS to hold it
                ghc_ = (ghc_ & ~kBohcMask) | (bohc << kBohcShift);
                break;
            }
            default:
                // CAP/PI/VS/CAP2/CCC/EM and everything else: read-only
                // or unsupported, writes ignored.
                break;
        }
    };

    if (size > 4) {
        write_dword(offset & ~3ULL, (uint32_t)(value & 0xFFFFFFFFu));
        write_dword((offset & ~3ULL) + 4, (uint32_t)(value >> 32));
        return;
    }
    if (size == 4) {
        write_dword(offset & ~3ULL, (uint32_t)value);
        return;
    }
    // Sub-dword write: align down and shift. For plain stored registers,
    // merge with the current value so byte/halfword writes preserve the
    // other bytes; for W1C / action registers (IS, SERR, CI, SACT) the
    // shifted value alone is the write, as merging would re-trigger bits
    // the guest never wrote.
    uint64_t aligned = offset & ~3ULL;
    uint32_t shift = (uint32_t)(offset & 3) * 8;
    uint32_t mask = ((1u << (size * 8)) - 1) << shift;
    uint32_t shifted = ((uint32_t)value << shift) & mask;
    bool action_reg = (aligned == kHbaIs);
    if (aligned >= kPortBase && aligned < kPortBase + (uint64_t)kPorts * kPortStride) {
        uint32_t reg = (uint32_t)((aligned - kPortBase) % kPortStride);
        action_reg = (reg == kPxIs || reg == kPxSerr || reg == kPxCi || reg == kPxSact);
    }
    if (action_reg) {
        write_dword(aligned, shifted);
    } else {
        // Read back through the same dword path (no side effects on read).
        uint32_t current = 0;
        if (aligned >= kPortBase && aligned < kPortBase + (uint64_t)kPorts * kPortStride) {
            int p = (int)((aligned - kPortBase) / kPortStride);
            current = PortRead(p, (uint32_t)((aligned - kPortBase) % kPortStride));
        } else if (aligned == kHbaGhc) {
            current = ghc_ & (kGhcAe | kGhcIe);
        } else if (aligned == kHbaBohc) {
            current = (ghc_ & kBohcMask) >> kBohcShift;
        }
        write_dword(aligned, (current & ~mask) | shifted);
    }
}

uint32_t AhciController::PortRead(int p, uint32_t reg) {
    const Port& port = ports_[p];
    switch (reg) {
        case kPxClb: return port.clb_lo;
        case kPxClbu: return port.clb_hi;
        case kPxFb: return port.fb_lo;
        case kPxFbu: return port.fb_hi;
        case kPxIs: return port.is;
        case kPxIe: return port.ie;
        case kPxCmd: {
            // CR/FR are read-only reflections of ST/FRE in this
            // synchronous model (the command list engine is never
            // observably mid-flight).
            uint32_t cmd = port.cmd & ~(kCmdCr | kCmdFr | kCmdClo);
            if (port.cmd & kCmdSt) cmd |= kCmdCr;
            if (port.cmd & kCmdFre) cmd |= kCmdFr;
            return cmd;
        }
        case kPxTfd:
            return (uint32_t)port.tfd_status | ((uint32_t)port.tfd_error << 8);
        case kPxSig:
            if (!port.disk) return 0xFFFFFFFFu;
            return port.atapi ? 0xEB140101u : 0x00000101u;
        case kPxSsts:
            // DET=3 (device present, PHY ready), SPD=3 (6 Gbps), IPM=1
            return port.disk ? 0x133u : 0u;
        case kPxSctl: return port.sctl;
        case kPxSerr: return port.serr;
        case kPxSact: return port.sact;
        case kPxCi: return port.ci;
        case kPxSntf: return 0;
        case kPxFbs: return 0; // FIS-based switching not supported
        default: return 0;
    }
}

void AhciController::PortWrite(int p, uint32_t reg, uint32_t value) {
    Port& port = ports_[p];
    switch (reg) {
        case kPxClb: port.clb_lo = value; break;
        case kPxClbu: port.clb_hi = value; break;
        case kPxFb: port.fb_lo = value; break;
        case kPxFbu: port.fb_hi = value; break;
        case kPxIs:
            port.is &= ~value; // W1C
            UpdateIrqLocked();
            break;
        case kPxIe:
            port.ie = value;
            UpdateIrqLocked(); // pending IS may now assert the line
            break;
        case kPxCmd:
            if (value & kCmdClo) { // Command list override
                port.ci = 0;
                port.sact = 0;
            }
            // CLO self-clears; CR/FR are read-only. Everything else,
            // including ST/FRE and the ATAPI bit, is stored as written.
            port.cmd = value & ~(kCmdCr | kCmdFr | kCmdClo);
            break;
        case kPxSctl: {
            uint32_t old_det = port.sctl & 0xFu;
            port.sctl = value;
            if (old_det == 1 && (value & 0xFu) == 0) {
                ResetPort(p); // COMRESET: signature/link state restored
                UpdateIrqLocked();
            }
            break;
        }
        case kPxSerr:
            port.serr &= ~value; // W1C
            break;
        case kPxSact:
            port.sact = value;
            break;
        case kPxCi: {
            port.ci |= value;
            // Execute synchronously. CMD.ST is not required (lenient:
            // drivers set ST first anyway); an empty port completes
            // with an abort error rather than leaving CI bits stuck.
            for (int slot = 0; slot < 32; ++slot) {
                if (value & (1u << slot)) ExecuteSlot(p, slot);
            }
            break;
        }
        default:
            // TFD/SIG/SSTS read-only; SNTF/FBS unsupported; reserved.
            break;
    }
}

// ------------------------------------------------------------------ command execution

void AhciController::CompleteCommand(int p, int slot, bool ok, uint8_t ata_status,
                                     uint8_t ata_error, const uint8_t* fis_regs,
                                     uint32_t prdbc, bool ncq, bool pio_data) {
    Port& port = ports_[p];

    uint8_t regs[32]{};
    if (fis_regs) std::memcpy(regs, fis_regs, sizeof(regs));
    int tag = fis_regs ? regs[kFisMetaTag] & 31 : slot;
    bool to_host = fis_regs ? regs[kFisMetaDir] != 0 : true;

    // PRDBC back into the command header (DW1).
    uint64_t clb = (uint64_t)port.clb_lo | ((uint64_t)port.clb_hi << 32);
    if (clb != 0) {
        uint8_t raw[4];
        Store32(raw, prdbc);
        mem_.Write(clb + (uint64_t)slot * 32 + 4, raw, sizeof(raw));
    }

    port.ci &= ~(1u << slot);
    if (ncq) port.sact &= ~(1u << tag);
    port.tfd_status = ata_status;
    port.tfd_error = ata_error;

    uint64_t fb = (uint64_t)port.fb_lo | ((uint64_t)port.fb_hi << 32);
    if (fb != 0) {
        if (ncq) {
            // Set Device Bits FIS at FB+0x58.
            uint8_t sdb[8]{};
            sdb[0] = 0xA1;
            sdb[1] = 0x40; // I bit
            sdb[2] = ata_status;
            sdb[3] = ata_error;
            Store32(sdb + 4, port.sact); // mask after clearing completed tag
            mem_.Write(fb + 0x58, sdb, sizeof(sdb));
        } else {
            if (pio_data) {
                // PIO Setup FIS at FB+0x20.
                uint8_t ps[20]{};
                ps[0] = 0x5F;
                ps[1] = (uint8_t)(0x40 | (to_host ? 0x20 : 0x00)); // I | D
                ps[2] = ata_status;
                ps[3] = ata_error;
                ps[4] = regs[4];
                ps[5] = regs[5];
                ps[6] = regs[6];
                ps[7] = regs[7];
                ps[8] = regs[8];
                ps[9] = regs[9];
                ps[10] = regs[10];
                ps[12] = regs[12];
                ps[13] = regs[13];
                uint32_t xfer = fis_regs ? Load32(regs + kFisMetaCount) : prdbc;
                ps[16] = (uint8_t)(xfer & 0xFF);
                ps[17] = (uint8_t)((xfer >> 8) & 0xFF);
                mem_.Write(fb + 0x20, ps, sizeof(ps));
            }
            // D2H Register FIS at FB+0x40.
            uint8_t rfis[20]{};
            rfis[0] = 0x34;
            rfis[1] = 0x40; // I bit
            rfis[2] = ata_status;
            rfis[3] = ata_error;
            rfis[4] = regs[4];
            rfis[5] = regs[5];
            rfis[6] = regs[6];
            rfis[7] = regs[7];
            rfis[8] = regs[8];
            rfis[9] = regs[9];
            rfis[10] = regs[10];
            rfis[11] = 0;
            rfis[12] = regs[12];
            rfis[13] = regs[13];
            mem_.Write(fb + 0x40, rfis, sizeof(rfis));
        }
        // Unknown FIS area stays zeroed.
        uint8_t ufis[64]{};
        mem_.Write(fb + 0x60, ufis, sizeof(ufis));
    }

    uint32_t is_bits = ncq ? kIsSdbs : (pio_data ? kIsPss : kIsDhrs);
    if (!ok) is_bits |= kIsTfes;
    port.is |= is_bits;
    hba_is_ |= (1u << p);
    ++cmds_done_;
    UpdateIrqLocked();
}

void AhciController::ExecuteSlot(int p, int slot) {
    Port& port = ports_[p];

    uint8_t regs[32]{}; // echo image + metadata (see kFisMeta*)
    regs[kFisMetaDir] = 1;
    regs[kFisMetaTag] = (uint8_t)slot;

    auto complete_ok = [&](uint32_t prdbc, bool ncq = false, bool pio = false) {
        Store32(regs + kFisMetaCount, prdbc);
        CompleteCommand(p, slot, true, kStatusDrdy, 0, regs, prdbc, ncq, pio);
    };
    auto complete_err = [&](uint8_t status, uint8_t error, uint32_t prdbc = 0,
                            bool ncq = false) {
        Store32(regs + kFisMetaCount, prdbc);
        CompleteCommand(p, slot, false, status, error, regs, prdbc, ncq, false);
    };

    // Fetch command header + command table FIS.
    uint64_t clb = (uint64_t)port.clb_lo | ((uint64_t)port.clb_hi << 32);
    uint8_t hdr[32]{};
    if (clb == 0 || !mem_.Read(clb + (uint64_t)slot * 32, hdr, sizeof(hdr))) {
        complete_err(kStatusErr, kErrorAbort);
        return;
    }
    uint32_t hdr_dw0 = Load32(hdr);
    uint32_t prdtl = (hdr_dw0 >> 16) & 0xFFFF;
    uint64_t ctba = (uint64_t)Load32(hdr + 8) | ((uint64_t)Load32(hdr + 12) << 32);

    uint8_t cfis[64]{};
    if (ctba == 0 || !mem_.Read(ctba, cfis, sizeof(cfis))) {
        complete_err(kStatusErr, kErrorAbort);
        return;
    }
    std::memcpy(regs, cfis, 16); // echo image defaults to the H2D registers
    regs[kFisMetaDir] = 1;
    regs[kFisMetaTag] = (uint8_t)slot;

    if (!port.disk || cfis[0] != 0x27) { // empty port / not an H2D FIS
        complete_err(kStatusErr, kErrorAbort);
        return;
    }
    blk::IBlockDevice& disk = *port.disk;
    uint8_t cmd = cfis[2];
    uint8_t features = cfis[3];
    uint8_t features_exp = cfis[11];
    uint32_t count16 = (uint32_t)cfis[12] | ((uint32_t)cfis[13] << 8);
    uint64_t lba48 = (uint64_t)cfis[4] | ((uint64_t)cfis[5] << 8) |
                     ((uint64_t)cfis[6] << 16) | ((uint64_t)cfis[8] << 24) |
                     ((uint64_t)cfis[9] << 32) | ((uint64_t)cfis[10] << 40);
    uint64_t lba28 = (uint64_t)cfis[4] | ((uint64_t)cfis[5] << 8) |
                     ((uint64_t)cfis[6] << 16) |
                     ((uint64_t)(cfis[7] & 0x0F) << 24);

    auto write_dsfis = [&](bool to_host, uint64_t xfer_bytes) {
        uint64_t fb = (uint64_t)port.fb_lo | ((uint64_t)port.fb_hi << 32);
        if (fb == 0) return;
        uint8_t ds[28]{};
        ds[0] = 0x41; // DMA Setup FIS
        ds[1] = to_host ? 0x40 : 0x00; // D bit (I clear: completion via D2H)
        Store32(ds + 20, (uint32_t)xfer_bytes); // DMA transfer count
        mem_.Write(fb + 0x00, ds, sizeof(ds));
    };

    // ATA data command (DMA / PIO / NCQ share the transfer machinery).
    auto ata_data = [&](bool write, bool ext, bool pio_cmd, bool ncq_cmd) {
        regs[kFisMetaDir] = write ? 0 : 1;
        uint64_t lba;
        uint32_t sectors;
        if (ncq_cmd) {
            int tag = (cfis[12] >> 3) & 31;
            regs[kFisMetaTag] = (uint8_t)tag;
            lba = lba48;
            sectors = (uint32_t)features | ((uint32_t)features_exp << 8);
            if (sectors == 0) sectors = 65536;
        } else if (ext) {
            lba = lba48;
            sectors = count16 ? count16 : 65536;
        } else {
            lba = lba28;
            sectors = count16 ? count16 : 256;
        }
        if (port.atapi) { // ATA data commands are not valid on ATAPI
            complete_err(kStatusAbort, kErrorAbort, 0, ncq_cmd);
            return;
        }
        uint64_t total_sectors = disk.SizeBytes() / 512ULL;
        if (lba > total_sectors || (uint64_t)sectors > total_sectors - lba) {
            complete_err(kStatusErr, kErrorUnc, 0, ncq_cmd);
            return;
        }
        if (write && disk.IsReadOnly()) {
            complete_err(kStatusErr, kErrorAbort, 0, ncq_cmd);
            return;
        }
        std::vector<PrdtEntry> entries = ReadPrdt(mem_, ctba, prdtl);
        uint64_t xfer = std::min<uint64_t>((uint64_t)sectors * 512ULL,
                                           PrdtCapacity(entries));
        if (!pio_cmd) write_dsfis(!write, xfer);
        uint64_t done = 0;
        bool ok = write ? StreamGuestToDisk(mem_, disk, lba * 512ULL, entries, xfer, done)
                        : StreamDiskToGuest(mem_, disk, lba * 512ULL, entries, xfer, done);
        if (!ok) {
            complete_err(kStatusErr, kErrorUnc, (uint32_t)done, ncq_cmd);
            return;
        }
        complete_ok((uint32_t)done, ncq_cmd, pio_cmd);
    };

    switch (cmd) {
        case 0xEC:   // IDENTIFY DEVICE
        case 0xA1: { // IDENTIFY PACKET DEVICE
            bool want_atapi = (cmd == 0xA1);
            if (want_atapi != port.atapi) {
                complete_err(kStatusAbort, kErrorAbort);
                return;
            }
            uint16_t id[256];
            BuildIdentify(disk, port.atapi, id);
            std::vector<PrdtEntry> entries = ReadPrdt(mem_, ctba, prdtl);
            uint64_t done = ScatterToGuest(
                mem_, entries, reinterpret_cast<const uint8_t*>(id), 512);
            complete_ok((uint32_t)done, false, true);
            return;
        }
        case 0x25: ata_data(false, true, false, false); return;  // READ DMA EXT
        case 0xC8: ata_data(false, false, false, false); return; // READ DMA
        case 0x35: ata_data(true, true, false, false); return;   // WRITE DMA EXT
        case 0xCA: ata_data(true, false, false, false); return;  // WRITE DMA
        case 0x20: ata_data(false, false, true, false); return;  // READ SECTORS
        case 0x24: ata_data(false, true, true, false); return;   // READ SECTORS EXT
        case 0x30: ata_data(true, false, true, false); return;   // WRITE SECTORS
        case 0x34: ata_data(true, true, true, false); return;    // WRITE SECTORS EXT
        case 0x60: ata_data(false, true, false, true); return;   // READ FPDMA QUEUED
        case 0x61: ata_data(true, true, false, true); return;    // WRITE FPDMA QUEUED
        case 0xE7:   // FLUSH CACHE
        case 0xEA: { // FLUSH CACHE EXT
            if (!disk.Flush()) {
                complete_err(kStatusErr, kErrorAbort);
                return;
            }
            complete_ok(0);
            return;
        }
        case 0xEF: // SET FEATURES
        case 0x91: // INITIALIZE DEVICE PARAMETERS
        case 0xC6: // SET MULTIPLE MODE
        case 0x00: // NOP
            complete_ok(0);
            return;
        case 0xE5: // CHECK POWER MODE: count = 0xFF (active/idle)
            regs[12] = 0xFF;
            regs[13] = 0x00;
            complete_ok(0);
            return;
        case 0x08: { // DEVICE RESET
            ResetPort(p);
            regs[4] = 1;
            regs[5] = port.atapi ? 0x14 : 0x00;
            regs[6] = port.atapi ? 0xEB : 0x00;
            regs[7] = 0x00;
            regs[8] = regs[9] = regs[10] = 0;
            regs[12] = 1;
            regs[13] = 0;
            complete_ok(0);
            return;
        }
        case 0xA0: { // PACKET (ATAPI)
            if (!port.atapi) {
                complete_err(kStatusAbort, kErrorAbort);
                return;
            }
            uint8_t cdb[16]{};
            mem_.Read(ctba + 0x40, cdb, sizeof(cdb)); // ACMD: 12-byte CDB
            bool dma = (features & 0x01) != 0;

            std::vector<uint8_t> data;
            bool stream_read = false;
            uint64_t stream_off = 0, stream_len = 0;
            bool sense_error = false;

            auto set_sense = [&](uint8_t key, uint8_t asc, uint8_t ascq) {
                port.sense_key = key;
                port.sense_asc = asc;
                port.sense_ascq = ascq;
                sense_error = true;
            };

            switch (cdb[0]) {
                case 0x00: // TEST UNIT READY
                case 0x1B: // START/STOP UNIT
                case 0x1E: // PREVENT/ALLOW MEDIUM REMOVAL
                    port.sense_key = port.sense_asc = port.sense_ascq = 0;
                    break;
                case 0x03: { // REQUEST SENSE
                    uint8_t alen = cdb[4] ? cdb[4] : 18;
                    data.assign(18, 0);
                    data[0] = 0x70;
                    data[2] = port.sense_key;
                    data[7] = 10;
                    data[12] = port.sense_asc;
                    data[13] = port.sense_ascq;
                    if (alen < data.size()) data.resize(alen);
                    port.sense_key = port.sense_asc = port.sense_ascq = 0;
                    break;
                }
                case 0x12: { // INQUIRY
                    if (cdb[1] & 0x01) { // EVPD: vital product data
                        if (cdb[2] == 0x00) {
                            data = {0x05, 0x00, 0x00, 0x01, 0x00};
                        } else if (cdb[2] == 0x80) {
                            data.assign(16, 0);
                            data[0] = 0x05;
                            data[1] = 0x80;
                            data[3] = 10;
                            std::memcpy(data.data() + 4, "NWCDROM001", 10);
                        } else {
                            set_sense(0x05, 0x24, 0x00); // invalid field in CDB
                            break;
                        }
                    } else {
                        data.assign(36, 0);
                        data[0] = 0x05; // CD-ROM
                        data[1] = 0x80; // removable
                        data[2] = 0x05;
                        data[3] = 0x02;
                        data[4] = 31;
                        std::memcpy(data.data() + 8, "NOWARE  ", 8);
                        std::memcpy(data.data() + 16, "VIRTUAL DVD-ROM ", 16);
                        std::memcpy(data.data() + 32, "1.0 ", 4);
                    }
                    if (cdb[4] > 0 && cdb[4] < data.size()) data.resize(cdb[4]);
                    port.sense_key = port.sense_asc = port.sense_ascq = 0;
                    break;
                }
                case 0x25: { // READ CAPACITY (10)
                    uint64_t total_blocks = disk.SizeBytes() / 2048ULL;
                    uint32_t last = total_blocks > 0 ? (uint32_t)(total_blocks - 1) : 0u;
                    uint32_t bsz = 2048;
                    data = {(uint8_t)(last >> 24), (uint8_t)(last >> 16),
                            (uint8_t)(last >> 8),  (uint8_t)last,
                            (uint8_t)(bsz >> 24),  (uint8_t)(bsz >> 16),
                            (uint8_t)(bsz >> 8),   (uint8_t)bsz};
                    port.sense_key = port.sense_asc = port.sense_ascq = 0;
                    break;
                }
                case 0x43: { // READ TOC
                    uint16_t alen = ((uint16_t)cdb[7] << 8) | cdb[8];
                    uint32_t sectors = (uint32_t)(disk.SizeBytes() / 2048ULL);
                    data = {0x00, 0x12, 0x01, 0x01,
                            0x00, 0x14, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
                            0x00, 0x14, 0xAA, 0x00,
                            (uint8_t)(sectors >> 24), (uint8_t)(sectors >> 16),
                            (uint8_t)(sectors >> 8),  (uint8_t)sectors};
                    if (alen > 0 && alen < data.size()) data.resize(alen);
                    port.sense_key = port.sense_asc = port.sense_ascq = 0;
                    break;
                }
                case 0x46: { // GET CONFIGURATION
                    uint16_t alen = ((uint16_t)cdb[7] << 8) | cdb[8];
                    data = {0x00, 0x00, 0x00, 0x04,
                            0x00, 0x00, 0x00, 0x10}; // DVD-ROM current profile
                    if (alen > 0 && alen < data.size()) data.resize(alen);
                    port.sense_key = port.sense_asc = port.sense_ascq = 0;
                    break;
                }
                case 0x4A: { // GET EVENT STATUS NOTIFICATION
                    uint16_t alen = ((uint16_t)cdb[7] << 8) | cdb[8];
                    data = {0x00, 0x06, 0x04, 0x10,
                            0x00, 0x02, 0x00, 0x00}; // media present, no change
                    if (alen > 0 && alen < data.size()) data.resize(alen);
                    port.sense_key = port.sense_asc = port.sense_ascq = 0;
                    break;
                }
                case 0x5A: { // MODE SENSE (10)
                    uint16_t alen = ((uint16_t)cdb[7] << 8) | cdb[8];
                    data.assign(8, 0);
                    data[1] = 0x06;
                    data[2] = 0x70; // DVD-ROM media present
                    if (alen > 0 && alen < data.size()) data.resize(alen);
                    port.sense_key = port.sense_asc = port.sense_ascq = 0;
                    break;
                }
                case 0x28:   // READ (10)
                case 0xA8: { // READ (12)
                    uint32_t lba = ((uint32_t)cdb[2] << 24) | ((uint32_t)cdb[3] << 16) |
                                   ((uint32_t)cdb[4] << 8) | cdb[5];
                    uint32_t cnt = (cdb[0] == 0x28)
                        ? (((uint32_t)cdb[7] << 8) | cdb[8])
                        : (((uint32_t)cdb[6] << 24) | ((uint32_t)cdb[7] << 16) |
                           ((uint32_t)cdb[8] << 8) | cdb[9]);
                    uint64_t total_blocks = disk.SizeBytes() / 2048ULL;
                    if (cnt > 0 &&
                        ((uint64_t)lba > total_blocks ||
                         (uint64_t)cnt > total_blocks - lba)) {
                        set_sense(0x05, 0x21, 0x00); // logical block out of range
                        break;
                    }
                    stream_read = cnt > 0;
                    stream_off = (uint64_t)lba * 2048ULL;
                    stream_len = (uint64_t)cnt * 2048ULL;
                    port.sense_key = port.sense_asc = port.sense_ascq = 0;
                    break;
                }
                default:
                    set_sense(0x05, 0x20, 0x00); // invalid command operation code
                    break;
            }

            if (sense_error) {
                // CHECK CONDITION: sense key in the high nibble of the
                // error register, details retrievable via REQUEST SENSE.
                complete_err(kStatusAbort, (uint8_t)(port.sense_key << 4));
                return;
            }

            std::vector<PrdtEntry> entries = ReadPrdt(mem_, ctba, prdtl);
            uint64_t capacity = PrdtCapacity(entries);
            uint64_t want = stream_read ? stream_len : (uint64_t)data.size();
            uint64_t xfer = std::min(want, capacity);
            if (dma && want > 0) write_dsfis(true, xfer);
            uint64_t done = 0;
            if (stream_read) {
                if (!StreamDiskToGuest(mem_, disk, stream_off, entries, xfer, done)) {
                    port.sense_key = 0x03; // medium error
                    port.sense_asc = 0x11; // unrecovered read error
                    port.sense_ascq = 0x00;
                    complete_err(kStatusAbort, (uint8_t)(port.sense_key << 4),
                                 (uint32_t)done);
                    return;
                }
            } else if (!data.empty()) {
                done = ScatterToGuest(mem_, entries, data.data(), data.size());
            }
            // Data phase completes via PIO Setup FIS (or D2H when the
            // guest requested ATAPI DMA); no-data commands via D2H.
            complete_ok((uint32_t)done, false, want > 0 && !dma);
            return;
        }
        default:
            complete_err(kStatusErr, kErrorAbort);
            return;
    }
}

} // namespace noware::vmm
