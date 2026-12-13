#include "noware/vmm.h"
#include <algorithm>
#include <cstring>

namespace noware::vmm {

// =========================================================================
// Legacy ATA / ATAPI IDE Controller (Primary 0x1F0/0x3F6, Secondary 0x170/0x376)
// Allows OVMF UEFI & Windows/Linux installers to boot ISO CD-ROMs and VHD/VHDX/VMDK/QCOW2!
// =========================================================================
class IdeChannel final : public IIoDevice {
public:
    IdeChannel(IIrqSink& irq, uint32_t gsi, std::unique_ptr<blk::IBlockDevice> master, std::unique_ptr<blk::IBlockDevice> slave)
        : irq_(irq), gsi_(gsi)
    {
        drives_[0].disk = std::move(master);
        drives_[0].is_atapi = drives_[0].disk && (drives_[0].disk->Info().format == blk::DiskFormat::Iso);
        drives_[1].disk = std::move(slave);
        drives_[1].is_atapi = drives_[1].disk && (drives_[1].disk->Info().format == blk::DiskFormat::Iso);
        ResetSignatures();
    }

    const char* Name() const override { return "IDE-ATA/ATAPI"; }

    uint64_t Read(uint64_t offset, uint32_t size) override {
        auto& d = drives_[sel_];
        if (offset == 0x3F6 || offset == 0x376) return d.disk ? d.status : 0x00;
        if (!d.disk) return (offset == 7) ? 0x00 : 0xFF;

        switch (offset) {
            case 0: { // Data port (16-bit or 32-bit PIO transfer)
                uint32_t val = 0;
                uint32_t bytes = (size == 4) ? 4 : (size == 2 ? 2 : 1);
                for (uint32_t i = 0; i < bytes; ++i) {
                    uint8_t b = (d.buf_pos < d.buf.size()) ? d.buf[d.buf_pos++] : 0;
                    val |= ((uint32_t)b << (i * 8));
                }
                if (d.buf_pos >= d.buf.size()) {
                    d.status &= ~0x08; // Clear DRQ
                    d.status |= 0x40;  // DRDY
                    d.buf.clear();
                    d.buf_pos = 0;
                    d.chunk_end = 0;
                    if (d.is_atapi) {
                        d.sec_count = 0x03; // CoD=1, IO=1 (status phase complete)
                        irq_.SetIrqLine(gsi_, true);
                    }
                } else if (d.is_atapi && d.chunk_end > 0 && d.buf_pos >= d.chunk_end) {
                    // Advance to next ATAPI PIO DRQ chunk for transfers > 64 KB (e.g., Windows boot.wim!)
                    size_t rem = d.buf.size() - d.buf_pos;
                    size_t limit = d.atapi_byte_limit ? d.atapi_byte_limit : 0xFFFE;
                    size_t next_chunk = std::min<size_t>(rem, limit);
                    d.chunk_end = d.buf_pos + next_chunk;
                    d.lba1 = (uint8_t)(next_chunk & 0xFF);
                    d.lba2 = (uint8_t)(next_chunk >> 8);
                    d.sec_count = 0x02; // CoD=0, IO=1 (data to host)
                    d.status = 0x58;    // DRDY | DSC | DRQ
                    irq_.SetIrqLine(gsi_, true);
                }
                return val;
            }
            case 1: return d.error;
            case 2: return d.sec_count;
            case 3: return d.lba0;
            case 4: return d.lba1;
            case 5: return d.lba2;
            case 6: return d.drive_head;
            case 7: return d.status;
            default: return 0;
        }
    }

    void Write(uint64_t offset, uint32_t size, uint64_t value) override {
        if (offset == 0x3F6 || offset == 0x376) {
            if (value & 0x04) ResetSignatures(); // SRST software reset
            return;
        }
        switch (offset) {
            case 0: { // Data port write (ATA sector write or ATAPI 12-byte CDB packet)
                auto& d = drives_[sel_];
                if (!d.disk) return;
                uint32_t bytes = (size == 4) ? 4 : (size == 2 ? 2 : 1);
                for (uint32_t i = 0; i < bytes; ++i) {
                    if (d.write_pos < d.write_buf.size()) {
                        d.write_buf[d.write_pos++] = (uint8_t)((value >> (i * 8)) & 0xFF);
                    }
                }
                if (!d.write_buf.empty() && d.write_pos >= d.write_buf.size()) {
                    if (d.expecting_packet) {
                        d.expecting_packet = false;
                        HandleAtapiPacket(d, d.write_buf.data());
                    } else {
                        d.disk->Write(d.write_lba * 512ULL, d.write_buf.data(), d.write_buf.size());
                        d.status = 0x50;
                        irq_.SetIrqLine(gsi_, true);
                    }
                    d.write_buf.clear();
                    d.write_pos = 0;
                }
                return;
            }
            case 1: drives_[sel_].features = (uint8_t)value; return;
            case 2: drives_[sel_].sec_count = (uint8_t)value; return;
            case 3: drives_[sel_].lba0 = (uint8_t)value; return;
            case 4: drives_[sel_].lba1 = (uint8_t)value; return;
            case 5: drives_[sel_].lba2 = (uint8_t)value; return;
            case 6:
                sel_ = (value & 0x10) ? 1 : 0;
                drives_[sel_].drive_head = (uint8_t)value;
                return;
            case 7:
                HandleCommand(drives_[sel_], (uint8_t)value);
                return;
        }
    }

private:
    struct Drive {
        std::unique_ptr<blk::IBlockDevice> disk;
        bool is_atapi = false;
        uint8_t features = 0, error = 0, sec_count = 1;
        uint8_t lba0 = 1, lba1 = 0, lba2 = 0, drive_head = 0xA0, status = 0x50;
        std::vector<uint8_t> buf;
        size_t buf_pos = 0;
        size_t chunk_end = 0;
        size_t atapi_byte_limit = 0xFFFE;
        std::vector<uint8_t> write_buf;
        size_t write_pos = 0;
        uint64_t write_lba = 0;
        bool expecting_packet = false;
        uint8_t sense_key = 0, sense_asc = 0, sense_ascq = 0;
    };

    void ResetSignatures() {
        for (auto& d : drives_) {
            if (!d.disk) { d.status = 0; continue; }
            d.sec_count = 1;
            d.lba0 = 1;
            if (d.is_atapi) {
                d.lba1 = 0x14; d.lba2 = 0xEB; // ATAPI signature
                d.status = 0x50;
            } else {
                d.lba1 = 0x00; d.lba2 = 0x00; // ATA signature
                d.status = 0x50;
            }
        }
    }

    static void PutIdentifyString(uint16_t* id, int word_off, int word_cnt, const char* s) {
        size_t slen = std::strlen(s);
        for (int i = 0; i < word_cnt; ++i) {
            char c1 = (size_t)(i * 2) < slen ? s[i * 2] : ' ';
            char c2 = (size_t)(i * 2 + 1) < slen ? s[i * 2 + 1] : ' ';
            id[word_off + i] = (uint16_t)(((uint8_t)c1 << 8) | (uint8_t)c2);
        }
    }

    void HandleCommand(Drive& d, uint8_t cmd) {
        if (!d.disk) { d.status = 0; return; }
        d.error = 0;

        if (cmd == 0x08) { // DEVICE RESET
            ResetSignatures();
            return;
        }
        if (cmd == 0xEC) { // IDENTIFY DEVICE (ATA)
            if (d.is_atapi) {
                d.lba1 = 0x14; d.lba2 = 0xEB;
                d.error = 0x04; d.status = 0x51; // Abort so OS uses 0xA1 IDENTIFY PACKET
                return;
            }
            uint16_t id[256]{};
            uint64_t secs = d.disk->SizeBytes() / 512ULL;
            id[0] = 0x0040;
            id[1] = 16383; id[3] = 16; id[6] = 63;
            PutIdentifyString(id, 10, 10, "NW00000001");
            PutIdentifyString(id, 23, 4,  "1.0");
            PutIdentifyString(id, 27, 20, "NoWare Virtual Hard Disk");
            id[49] = 0x0300; // LBA + DMA
            uint32_t s28 = (uint32_t)std::min<uint64_t>(secs, 0x0FFFFFFFULL);
            id[60] = (uint16_t)(s28 & 0xFFFF);
            id[61] = (uint16_t)(s28 >> 16);
            id[83] = 0x4400; // LBA48 supported
            id[100] = (uint16_t)(secs & 0xFFFF);
            id[101] = (uint16_t)((secs >> 16) & 0xFFFF);
            id[102] = (uint16_t)((secs >> 32) & 0xFFFF);
            id[103] = (uint16_t)((secs >> 48) & 0xFFFF);
            d.buf.assign(reinterpret_cast<uint8_t*>(id), reinterpret_cast<uint8_t*>(id) + 512);
            d.buf_pos = 0;
            d.status = 0x58; // DRDY | DSC | DRQ
            irq_.SetIrqLine(gsi_, true);
            return;
        }
        if (cmd == 0xA1) { // IDENTIFY PACKET DEVICE (ATAPI)
            if (!d.is_atapi) { d.error = 0x04; d.status = 0x51; return; }
            uint16_t id[256]{};
            id[0] = 0x8580; // ATAPI CD-ROM, 12-byte packet, removable
            PutIdentifyString(id, 10, 10, "NWCDROM001");
            PutIdentifyString(id, 23, 4,  "1.0");
            PutIdentifyString(id, 27, 20, "NoWare Virtual DVD-ROM");
            id[49] = 0x0200; // LBA
            d.buf.assign(reinterpret_cast<uint8_t*>(id), reinterpret_cast<uint8_t*>(id) + 512);
            d.buf_pos = 0;
            d.status = 0x58;
            irq_.SetIrqLine(gsi_, true);
            return;
        }
        if (cmd == 0x20 || cmd == 0x24) { // READ SECTORS (28/48)
            uint32_t cnt = d.sec_count ? d.sec_count : 256;
            uint64_t lba = (uint64_t)d.lba0 | ((uint64_t)d.lba1 << 8) | ((uint64_t)d.lba2 << 16)
                         | ((uint64_t)(d.drive_head & 0x0F) << 24);
            d.buf.assign((size_t)cnt * 512, 0);
            d.disk->Read(lba * 512ULL, d.buf.data(), d.buf.size());
            d.buf_pos = 0;
            d.status = 0x58;
            irq_.SetIrqLine(gsi_, true);
            return;
        }
        if (cmd == 0x30 || cmd == 0x34) { // WRITE SECTORS
            uint32_t cnt = d.sec_count ? d.sec_count : 256;
            d.write_lba = (uint64_t)d.lba0 | ((uint64_t)d.lba1 << 8) | ((uint64_t)d.lba2 << 16)
                        | ((uint64_t)(d.drive_head & 0x0F) << 24);
            d.write_buf.assign((size_t)cnt * 512, 0);
            d.write_pos = 0;
            d.expecting_packet = false;
            d.status = 0x58;
            return;
        }
        if (cmd == 0xA0 && d.is_atapi) { // PACKET
            uint32_t lim = ((uint32_t)d.lba2 << 8) | d.lba1;
            if (lim == 0 || lim > 0xFFFE) lim = 0xFFFE;
            lim &= ~1u;
            d.atapi_byte_limit = lim ? lim : 0xFFFE;
            d.write_buf.assign(12, 0);
            d.write_pos = 0;
            d.expecting_packet = true;
            d.sec_count = 0x01; // CoD=1, IO=0 (awaiting CDB)
            d.status = 0x58;
            return;
        }
        if (cmd == 0xEF || cmd == 0x91 || cmd == 0xC6) { // SET FEATURES / INIT DEV PARAMS / SET MULTIPLE
            d.status = 0x50;
            irq_.SetIrqLine(gsi_, true);
            return;
        }
        if (cmd == 0xE5) { // CHECK POWER MODE
            d.sec_count = 0xFF; // Active/idle
            d.status = 0x50;
            irq_.SetIrqLine(gsi_, true);
            return;
        }
        if (cmd == 0xE7 || cmd == 0xEA) { // FLUSH CACHE
            d.disk->Flush();
            d.status = 0x50;
            irq_.SetIrqLine(gsi_, true);
            return;
        }
        d.error = 0x04; // ABORT
        d.status = 0x51;
    }

    void HandleAtapiPacket(Drive& d, const uint8_t cdb[12]) {
        uint8_t op = cdb[0];
        d.buf.clear();
        d.buf_pos = 0;
        d.chunk_end = 0;

        if (op == 0x00 || op == 0x1E || op == 0x1B) { // TEST UNIT READY / PREVENT-ALLOW REMOVAL / START-STOP
            d.sense_key = 0; d.sense_asc = 0; d.sense_ascq = 0;
            d.sec_count = 0x03; d.status = 0x50;
            irq_.SetIrqLine(gsi_, true);
            return;
        }
        if (op == 0x03) { // REQUEST SENSE
            uint8_t alen = cdb[4] ? cdb[4] : 18;
            d.buf.assign(18, 0);
            d.buf[0] = 0x70;
            d.buf[2] = d.sense_key;
            d.buf[7] = 10;
            d.buf[12] = d.sense_asc;
            d.buf[13] = d.sense_ascq;
            if (alen < d.buf.size()) d.buf.resize(alen);
            d.sense_key = 0; d.sense_asc = 0; d.sense_ascq = 0;
        } else if (op == 0x12) { // INQUIRY
            d.buf.assign(36, 0);
            d.buf[0] = 0x05; d.buf[1] = 0x80; d.buf[2] = 0x05; d.buf[3] = 0x02; d.buf[4] = 31;
            std::memcpy(d.buf.data() + 8,  "NOWARE  ", 8);
            std::memcpy(d.buf.data() + 16, "VIRTUAL DVD-ROM ", 16);
            std::memcpy(d.buf.data() + 32, "1.0 ", 4);
            if (cdb[4] > 0 && cdb[4] < d.buf.size()) d.buf.resize(cdb[4]);
        } else if (op == 0x25) { // READ CAPACITY (10)
            uint64_t total_blocks = d.disk->SizeBytes() / 2048ULL;
            uint32_t last = total_blocks > 0 ? (uint32_t)(total_blocks - 1) : 0u;
            uint32_t bsz = 2048;
            d.buf = {
                (uint8_t)(last >> 24), (uint8_t)(last >> 16), (uint8_t)(last >> 8), (uint8_t)last,
                (uint8_t)(bsz >> 24),  (uint8_t)(bsz >> 16),  (uint8_t)(bsz >> 8),  (uint8_t)bsz
            };
        } else if (op == 0x43) { // READ TOC
            uint16_t alen = ((uint16_t)cdb[7] << 8) | cdb[8];
            uint32_t sectors = (uint32_t)(d.disk->SizeBytes() / 2048ULL);
            d.buf = {
                0x00, 0x12, 0x01, 0x01,
                0x00, 0x14, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
                0x00, 0x14, 0xAA, 0x00,
                (uint8_t)(sectors >> 24), (uint8_t)(sectors >> 16), (uint8_t)(sectors >> 8), (uint8_t)sectors
            };
            if (alen > 0 && alen < d.buf.size()) d.buf.resize(alen);
        } else if (op == 0x46) { // GET CONFIGURATION
            uint16_t alen = ((uint16_t)cdb[7] << 8) | cdb[8];
            d.buf = { 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x10 }; // DVD-ROM current profile
            if (alen > 0 && alen < d.buf.size()) d.buf.resize(alen);
        } else if (op == 0x4A) { // GET EVENT STATUS NOTIFICATION
            uint16_t alen = ((uint16_t)cdb[7] << 8) | cdb[8];
            d.buf = { 0x00, 0x06, 0x04, 0x10, 0x00, 0x02, 0x00, 0x00 }; // Media present, no change
            if (alen > 0 && alen < d.buf.size()) d.buf.resize(alen);
        } else if (op == 0x5A) { // MODE SENSE (10)
            uint16_t alen = ((uint16_t)cdb[7] << 8) | cdb[8];
            d.buf.assign(8, 0);
            d.buf[1] = 0x06;
            d.buf[2] = 0x70; // DVD-ROM media present
            if (alen > 0 && alen < d.buf.size()) d.buf.resize(alen);
        } else if (op == 0x28 || op == 0xA8) { // READ(10) / READ(12)
            uint32_t lba = ((uint32_t)cdb[2] << 24) | ((uint32_t)cdb[3] << 16) | ((uint32_t)cdb[4] << 8) | cdb[5];
            uint32_t cnt = (op == 0x28)
                ? (((uint32_t)cdb[7] << 8) | cdb[8])
                : (((uint32_t)cdb[6] << 24) | ((uint32_t)cdb[7] << 16) | ((uint32_t)cdb[8] << 8) | cdb[9]);
            if (cnt == 0) {
                d.sec_count = 0x03; d.status = 0x50;
                irq_.SetIrqLine(gsi_, true);
                return;
            }
            if (cnt <= 4096) {
                d.buf.assign((size_t)cnt * 2048, 0);
                d.disk->Read((uint64_t)lba * 2048ULL, d.buf.data(), d.buf.size());
            }
        } else {
            d.sec_count = 0x03; d.status = 0x50;
            irq_.SetIrqLine(gsi_, true);
            return;
        }

        size_t limit = d.atapi_byte_limit ? d.atapi_byte_limit : 0xFFFE;
        uint16_t xfer = (uint16_t)std::min<size_t>(d.buf.size(), limit);
        d.chunk_end = xfer;
        d.lba1 = (uint8_t)(xfer & 0xFF);
        d.lba2 = (uint8_t)(xfer >> 8);
        d.sec_count = d.buf.empty() ? 0x03 : 0x02; // CoD=0, IO=1 (data to host)
        d.status = d.buf.empty() ? 0x50 : 0x58;
        irq_.SetIrqLine(gsi_, true);
    }

    IIrqSink& irq_;
    uint32_t gsi_ = 14;
    int sel_ = 0;
    Drive drives_[2];
};

class Piix3IdePci final : public IPciDevice {
public:
    Piix3IdePci() {
        InitStandardConfig(0x1AF4, 0x1100);
        cfg_[0x09] = 0x80; // Bus Master IDE
        cfg_[0x40] = 0x00; cfg_[0x41] = 0x80; // Primary IDE decode enabled
        cfg_[0x42] = 0x00; cfg_[0x43] = 0x80; // Secondary IDE decode enabled
    }
    const char* Name() const override { return "PIIX3-IDE"; }
    uint16_t VendorId() const override { return 0x8086; }
    uint16_t DeviceId() const override { return 0x7010; }
    uint8_t  ClassCode() const override { return 0x01; }
    uint8_t  SubClass() const override { return 0x01; }
    uint8_t  IrqPin() const override { return 0; }
};

std::unique_ptr<IIoDevice> CreateIdeChannel(IIrqSink& irq, uint32_t gsi,
                                            std::unique_ptr<blk::IBlockDevice> master,
                                            std::unique_ptr<blk::IBlockDevice> slave) {
    return std::make_unique<IdeChannel>(irq, gsi, std::move(master), std::move(slave));
}
std::shared_ptr<IPciDevice> CreatePiix3IdePci() { return std::make_shared<Piix3IdePci>(); }

} // namespace noware::vmm
