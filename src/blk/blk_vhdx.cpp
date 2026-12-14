#include "blk_internal.h"
#include <algorithm>
#include <cstring>

namespace noware::blk::detail {

namespace {

// Microsoft VHDX 1.0 GUIDs (mixed-endian binary layout)
const uint8_t kGuidRegionBat[16]      = { 0x66,0x77,0xC2,0x2D, 0x23,0xF6, 0x00,0x42, 0x9D,0x64, 0x11,0x5E,0x9B,0xFD,0x4A,0x08 };
const uint8_t kGuidRegionMeta[16]     = { 0x06,0xA2,0x7C,0x8B, 0x90,0x47, 0x9A,0x4B, 0xB8,0xFE, 0x57,0x5F,0x05,0x0F,0x88,0x6E };

const uint8_t kGuidMetaFileParams[16] = { 0x37,0x67,0xA1,0xCA, 0x36,0xFA, 0x43,0x4D, 0xB3,0xB6, 0x33,0xF0,0xAA,0x44,0xE7,0x6B };
const uint8_t kGuidMetaDiskSize[16]   = { 0x24,0x42,0xA5,0x2F, 0x1B,0xCD, 0x76,0x48, 0xB2,0x11, 0x5D,0xBE,0xD8,0x3B,0xF4,0xB8 };
const uint8_t kGuidMetaLogSecSize[16] = { 0x1D,0xBF,0x41,0x81, 0x6F,0xA9, 0x09,0x47, 0xBA,0x47, 0xF2,0x33,0xA8,0xFA,0xAB,0x5F };
const uint8_t kGuidMetaPhySecSize[16] = { 0xC7,0x48,0xA3,0xCD, 0x5D,0x44, 0x71,0x44, 0x9C,0xC9, 0xE9,0x88,0x52,0x51,0xC5,0x56 };
const uint8_t kGuidMetaPage83[16]     = { 0xAB,0x12,0xCA,0xBE, 0xE6,0xB2, 0x23,0x45, 0x93,0xEF, 0xC3,0x09,0xE0,0x00,0xC7,0x46 };

constexpr uint64_t kPayloadNotPresent = 0;
constexpr uint64_t kPayloadUndefined  = 1;
constexpr uint64_t kPayloadZero       = 2;
constexpr uint64_t kPayloadUnmapped   = 3;
constexpr uint64_t kPayloadPresent    = 6;

bool VerifyVhdxCrc(const uint8_t* buf, size_t len, size_t crc_off) {
    uint32_t expected = ReadLE32(buf + crc_off);
    std::vector<uint8_t> tmp(buf, buf + len);
    WriteLE32(tmp.data() + crc_off, 0);
    return Crc32c(tmp.data(), len) == expected;
}

void StampVhdxCrc(uint8_t* buf, size_t len, size_t crc_off) {
    WriteLE32(buf + crc_off, 0);
    uint32_t crc = Crc32c(buf, len);
    WriteLE32(buf + crc_off, crc);
}

} // namespace

class VhdxBlockDevice final : public IBlockDevice {
public:
    bool Open(const std::wstring& path, bool read_only, std::string* err) {
        if (!file_.Open(path, read_only, false, err)) return false;
        uint64_t fsz = file_.GetFileSize(err);
        if (fsz < 1024 * 1024) {
            if (err) *err = "VHDX file too small";
            return false;
        }

        uint8_t ident[8]{};
        if (!file_.ReadAt(0, ident, 8, err)) return false;
        if (std::memcmp(ident, "vhdxfile", 8) != 0) {
            if (err) *err = "Invalid VHDX signature";
            return false;
        }

        // Read both headers (64 KB and 128 KB) and select highest valid sequence number
        uint8_t h1[4096]{}, h2[4096]{};
        if (!file_.ReadAt(64 * 1024, h1, 4096, err)) return false;
        if (!file_.ReadAt(128 * 1024, h2, 4096, err)) return false;

        bool v1 = (std::memcmp(h1, "head", 4) == 0) && VerifyVhdxCrc(h1, 4096, 4);
        bool v2 = (std::memcmp(h2, "head", 4) == 0) && VerifyVhdxCrc(h2, 4096, 4);
        if (!v1 && !v2) {
            if (err) *err = "No valid VHDX header found";
            return false;
        }
        const uint8_t* hdr = (v1 && (!v2 || ReadLE64(h1 + 8) >= ReadLE64(h2 + 8))) ? h1 : h2;
        // Official [MS-VHDX] Section 2.2.2 Header layout:
        //   +64 (uint16): LogVersion (0)
        //   +66 (uint16): Version (1)
        // Also accept legacy NoWare-created VHDX where version=1 was written at +64 and +66 was 0.
        uint16_t log_ver = ReadLE16(hdr + 64);
        uint16_t version = ReadLE16(hdr + 66);
        if (!(version == 1 || (version == 0 && log_ver == 1))) {
            if (err) *err = "Unsupported VHDX version";
            return false;
        }

        // Read Region Table at 192 KB (fallback 256 KB)
        uint8_t reg[65536]{};
        if (!file_.ReadAt(192 * 1024, reg, sizeof(reg), err)) return false;
        if (std::memcmp(reg, "regi", 4) != 0 || !VerifyVhdxCrc(reg, sizeof(reg), 4)) {
            if (!file_.ReadAt(256 * 1024, reg, sizeof(reg), err)) return false;
            if (std::memcmp(reg, "regi", 4) != 0 || !VerifyVhdxCrc(reg, sizeof(reg), 4)) {
                if (err) *err = "Invalid VHDX region table";
                return false;
            }
        }

        uint32_t reg_count = ReadLE32(reg + 8);
        uint64_t bat_file_off = 0, meta_file_off = 0;
        uint32_t bat_len = 0, meta_len = 0;

        for (uint32_t i = 0; i < reg_count && i < 2047; ++i) {
            const uint8_t* ent = reg + 16 + (size_t)i * 32;
            if (std::memcmp(ent, kGuidRegionBat, 16) == 0) {
                bat_file_off = ReadLE64(ent + 16);
                bat_len = ReadLE32(ent + 24);
            } else if (std::memcmp(ent, kGuidRegionMeta, 16) == 0) {
                meta_file_off = ReadLE64(ent + 16);
                meta_len = ReadLE32(ent + 24);
            }
        }

        if (!bat_file_off || !meta_file_off || meta_len < 64 * 1024) {
            if (err) *err = "VHDX missing BAT or Metadata region";
            return false;
        }

        // Parse Metadata Table
        std::vector<uint8_t> meta(meta_len);
        if (!file_.ReadAt(meta_file_off, meta.data(), meta_len, err)) return false;
        if (std::memcmp(meta.data(), "metadata", 8) != 0) {
            if (err) *err = "Invalid VHDX metadata signature";
            return false;
        }
        uint16_t meta_count = ReadLE16(meta.data() + 10);

        uint32_t file_params_flags = 0;
        for (uint16_t i = 0; i < meta_count && i < 2047; ++i) {
            const uint8_t* ent = meta.data() + 32 + (size_t)i * 32;
            uint32_t off = ReadLE32(ent + 16);
            uint32_t len = ReadLE32(ent + 20);
            if ((uint64_t)off + len > meta_len) continue;
            const uint8_t* val = meta.data() + off;

            if (std::memcmp(ent, kGuidMetaFileParams, 16) == 0 && len >= 8) {
                block_size_ = ReadLE32(val);
                file_params_flags = ReadLE32(val + 4);
            } else if (std::memcmp(ent, kGuidMetaDiskSize, 16) == 0 && len >= 8) {
                info_.virtual_size = ReadLE64(val);
            } else if (std::memcmp(ent, kGuidMetaLogSecSize, 16) == 0 && len >= 4) {
                info_.sector_size = ReadLE32(val);
            }
        }

        if (block_size_ == 0 || info_.virtual_size == 0 || info_.sector_size == 0) {
            if (err) *err = "VHDX metadata missing required fields";
            return false;
        }

        bool leave_allocated = (file_params_flags & 1u) != 0;
        bool has_parent = (file_params_flags & 2u) != 0;

        info_.format = DiskFormat::Vhdx;
        info_.path = path;
        info_.actual_size = fsz;
        info_.block_size = block_size_;
        info_.read_only = read_only;
        info_.is_dynamic = !leave_allocated;
        info_.is_differencing = has_parent;
        info_.subtype = has_parent ? "Differencing" : (leave_allocated ? "Fixed" : "Dynamic");

        // Chunk ratio: ((1 << 23) * logical_sector_size) / block_size
        chunk_ratio_ = ((1ULL << 23) * (uint64_t)info_.sector_size) / block_size_;
        if (chunk_ratio_ == 0) chunk_ratio_ = 1;

        bat_file_off_ = bat_file_off;
        uint64_t num_data_blocks = (info_.virtual_size + block_size_ - 1) / block_size_;
        uint64_t total_bat_entries = num_data_blocks + ((num_data_blocks - 1) / chunk_ratio_);
        if (has_parent) {
            total_bat_entries = ((num_data_blocks + chunk_ratio_ - 1) / chunk_ratio_) * (chunk_ratio_ + 1);
        }
        size_t max_entries_in_region = bat_len / 8;
        if (total_bat_entries > max_entries_in_region) total_bat_entries = max_entries_in_region;

        bat_.resize((size_t)total_bat_entries);
        std::vector<uint8_t> bat_raw((size_t)total_bat_entries * 8);
        if (!file_.ReadAt(bat_file_off_, bat_raw.data(), bat_raw.size(), err)) return false;
        for (size_t i = 0; i < bat_.size(); ++i) {
            bat_[i] = ReadLE64(bat_raw.data() + i * 8);
        }
        return true;
    }

    const DiskInfo& Info() const override { return info_; }

    bool Read(uint64_t offset, void* buffer, size_t length, std::string* err) override {
        if (offset >= info_.virtual_size) {
            std::memset(buffer, 0, length);
            return true;
        }
        size_t avail = (size_t)std::min<uint64_t>(length, info_.virtual_size - offset);
        if (avail < length) {
            std::memset(static_cast<uint8_t*>(buffer) + avail, 0, length - avail);
        }

        std::lock_guard<std::mutex> lk(mtx_);
        auto* out = static_cast<uint8_t*>(buffer);
        size_t done = 0;
        while (done < avail) {
            uint64_t cur = offset + done;
            uint64_t blk_idx = cur / block_size_;
            uint64_t blk_off = cur % block_size_;
            size_t chunk = (size_t)std::min<uint64_t>(avail - done, block_size_ - blk_off);

            uint64_t bat_idx = blk_idx + (blk_idx / chunk_ratio_);
            if (bat_idx >= bat_.size()) {
                std::memset(out + done, 0, chunk);
                done += chunk;
                continue;
            }
            uint64_t entry = bat_[(size_t)bat_idx];
            uint64_t state = entry & 0x7ULL;
            uint64_t file_mb = (entry >> 20) & 0xFFFFFFFFFFFULL;

            if (state == kPayloadPresent) {
                uint64_t pos = (file_mb << 20) + blk_off;
                if (!file_.ReadAt(pos, out + done, chunk, err)) return false;
            } else {
                std::memset(out + done, 0, chunk);
            }
            done += chunk;
        }
        return true;
    }

    bool Write(uint64_t offset, const void* buffer, size_t length, std::string* err) override {
        if (info_.read_only) {
            if (err) *err = "VHDX is read-only";
            return false;
        }
        if (offset + length > info_.virtual_size) {
            if (err) *err = "Write past end of VHDX";
            return false;
        }

        std::lock_guard<std::mutex> lk(mtx_);
        const auto* src = static_cast<const uint8_t*>(buffer);
        size_t done = 0;
        while (done < length) {
            uint64_t cur = offset + done;
            uint64_t blk_idx = cur / block_size_;
            uint64_t blk_off = cur % block_size_;
            size_t chunk = (size_t)std::min<uint64_t>(length - done, block_size_ - blk_off);

            uint64_t bat_idx = blk_idx + (blk_idx / chunk_ratio_);
            if (bat_idx >= bat_.size()) {
                if (err) *err = "VHDX BAT index out of bounds";
                return false;
            }

            uint64_t entry = bat_[(size_t)bat_idx];
            uint64_t state = entry & 0x7ULL;
            if (state != kPayloadPresent) {
                if (!AllocateBlock(bat_idx, err)) return false;
                entry = bat_[(size_t)bat_idx];
            }

            uint64_t file_mb = (entry >> 20) & 0xFFFFFFFFFFFULL;
            uint64_t pos = (file_mb << 20) + blk_off;
            if (!file_.WriteAt(pos, src + done, chunk, err)) return false;
            done += chunk;
        }
        return true;
    }

    bool Flush(std::string* err) override {
        return file_.Flush(err);
    }

private:
    bool AllocateBlock(uint64_t bat_idx, std::string* err) {
        uint64_t fsz = file_.GetFileSize(err);
        uint64_t new_off = (fsz + 0xFFFFFULL) & ~0xFFFFFULL; // 1 MB aligned
        if (!file_.SetFileSize(new_off + block_size_, err)) return false;

        uint64_t new_entry = ((new_off >> 20) << 20) | kPayloadPresent;
        bat_[(size_t)bat_idx] = new_entry;
        uint8_t raw[8];
        WriteLE64(raw, new_entry);
        if (!file_.WriteAt(bat_file_off_ + bat_idx * 8ULL, raw, 8, err)) return false;
        info_.actual_size = new_off + block_size_;
        return true;
    }

    WinFile file_;
    DiskInfo info_;
    uint32_t block_size_ = 0;
    uint64_t chunk_ratio_ = 1;
    uint64_t bat_file_off_ = 0;
    std::vector<uint64_t> bat_;
    std::mutex mtx_;
};

std::unique_ptr<IBlockDevice> OpenVhdx(const std::wstring& path, bool read_only, std::string* err) {
    auto dev = std::make_unique<VhdxBlockDevice>();
    if (!dev->Open(path, read_only, err)) return nullptr;
    return dev;
}

bool CreateVhdx(const std::wstring& path, uint64_t size_bytes, bool dynamic, std::string* err) {
    constexpr uint32_t kSectorSize = 512;
    constexpr uint32_t kBlockSize = 32 * 1024 * 1024; // 32 MB standard VHDX block size
    size_bytes = (size_bytes + 4095ULL) & ~4095ULL;
    if (size_bytes == 0) size_bytes = 1024 * 1024;

    WinFile f;
    if (!f.Open(path, false, true, err)) return false;

    // Layout:
    // 0x000000 - 0x0FFFFF (1 MB): File ID + Header1 (64K) + Header2 (128K) + RegionTable1 (192K) + RegionTable2 (256K)
    // 0x100000 - 0x1FFFFF (1 MB): Log region (empty, log_length = 1MB)
    // 0x200000 - 0x2FFFFF (1 MB): Metadata region
    // 0x300000 - ...      (N MB): BAT region (1MB aligned)
    // Data blocks start after BAT
    uint64_t chunk_ratio = ((1ULL << 23) * kSectorSize) / kBlockSize;
    uint64_t num_blocks = (size_bytes + kBlockSize - 1) / kBlockSize;
    uint64_t total_bat_entries = num_blocks + ((num_blocks > 0) ? ((num_blocks - 1) / chunk_ratio) : 0);
    uint64_t bat_bytes = ((total_bat_entries * 8ULL) + 0xFFFFFULL) & ~0xFFFFFULL;
    if (bat_bytes < 0x100000ULL) bat_bytes = 0x100000ULL;

    const uint64_t log_off  = 0x100000ULL;
    const uint64_t meta_off = 0x200000ULL;
    const uint64_t bat_off  = 0x300000ULL;
    const uint64_t data_off = bat_off + bat_bytes;

    // 1. File Type Identifier (offset 0)
    std::vector<uint8_t> hdr_area(0x100000, 0);
    std::memcpy(hdr_area.data(), "vhdxfile", 8);
    const wchar_t* creator = L"NoWare VHDX Engine";
    for (size_t i = 0; creator[i]; ++i) {
        WriteLE16(hdr_area.data() + 8 + i * 2, (uint16_t)creator[i]);
    }

    // 2. Header 1 & Header 2
    auto build_header = [&](uint8_t* h, uint64_t seq) {
        std::memcpy(h, "head", 4);
        WriteLE64(h + 8, seq);
        WriteLE64(h + 16, size_bytes ^ 0x4E4F574152453130ULL); // FileWriteGuid
        WriteLE64(h + 24, 0x1122334455667788ULL);
        WriteLE64(h + 32, size_bytes ^ 0x5648445844415441ULL); // DataWriteGuid
        WriteLE64(h + 40, 0x8877665544332211ULL);
        // LogGuid = 0 (clean, no log replay needed)
        WriteLE16(h + 64, 0);          // LogVersion = 0 ([MS-VHDX] 2.2.2)
        WriteLE16(h + 66, 1);          // Version = 1 ([MS-VHDX] 2.2.2)
        WriteLE32(h + 68, 0x100000u);  // LogLength = 1MB
        WriteLE64(h + 72, log_off);    // LogOffset
        StampVhdxCrc(h, 4096, 4);
    };
    build_header(hdr_area.data() + 64 * 1024, 1);
    build_header(hdr_area.data() + 128 * 1024, 2);

    // 3. Region Table 1 & 2
    auto build_region_table = [&](uint8_t* r) {
        std::memcpy(r, "regi", 4);
        WriteLE32(r + 8, 2); // 2 entries: BAT + Metadata
        // Entry 0: BAT
        std::memcpy(r + 16, kGuidRegionBat, 16);
        WriteLE64(r + 32, bat_off);
        WriteLE32(r + 40, (uint32_t)bat_bytes);
        WriteLE32(r + 44, 1); // Required
        // Entry 1: Metadata
        std::memcpy(r + 48, kGuidRegionMeta, 16);
        WriteLE64(r + 64, meta_off);
        WriteLE32(r + 72, 0x100000u);
        WriteLE32(r + 76, 1); // Required
        StampVhdxCrc(r, 65536, 4);
    };
    build_region_table(hdr_area.data() + 192 * 1024);
    build_region_table(hdr_area.data() + 256 * 1024);

    if (!f.WriteAt(0, hdr_area.data(), hdr_area.size(), err)) return false;

    // 4. Metadata Region (1 MB)
    std::vector<uint8_t> meta(0x100000, 0);
    std::memcpy(meta.data(), "metadata", 8);
    WriteLE16(meta.data() + 10, 5); // 5 items

    uint32_t val_cursor = 65536; // Metadata values start at offset 64 KB
    auto add_meta = [&](int idx, const uint8_t guid[16], const void* val, uint32_t len, uint32_t flags) {
        uint8_t* e = meta.data() + 32 + idx * 32;
        std::memcpy(e, guid, 16);
        WriteLE32(e + 16, val_cursor);
        WriteLE32(e + 20, len);
        WriteLE32(e + 24, flags);
        std::memcpy(meta.data() + val_cursor, val, len);
        val_cursor += (len + 7u) & ~7u;
    };

    uint8_t file_params[8]{};
    WriteLE32(file_params, kBlockSize);
    WriteLE32(file_params + 4, dynamic ? 0u : 1u); // LeaveBlocksAllocated = 1 for Fixed
    add_meta(0, kGuidMetaFileParams, file_params, 8, 0x4); // IsRequired

    uint8_t vd_size[8]{};
    WriteLE64(vd_size, size_bytes);
    add_meta(1, kGuidMetaDiskSize, vd_size, 8, 0x6); // IsVirtualDisk | IsRequired

    uint8_t page83[16]{};
    WriteLE64(page83, size_bytes ^ 0xA5A55A5A12345678ULL);
    WriteLE64(page83 + 8, 0xDEADBEEFCAFEBABEULL);
    add_meta(2, kGuidMetaPage83, page83, 16, 0x6);

    uint8_t lsec[4]{};
    WriteLE32(lsec, kSectorSize);
    add_meta(3, kGuidMetaLogSecSize, lsec, 4, 0x6);

    uint8_t psec[4]{};
    WriteLE32(psec, 4096);
    add_meta(4, kGuidMetaPhySecSize, psec, 4, 0x6);

    if (!f.WriteAt(meta_off, meta.data(), meta.size(), err)) return false;

    // 5. BAT Region
    std::vector<uint8_t> bat((size_t)bat_bytes, 0);
    if (!dynamic) {
        uint64_t cur_data = data_off;
        for (uint64_t blk = 0; blk < num_blocks; ++blk) {
            uint64_t bat_idx = blk + (blk / chunk_ratio);
            uint64_t entry = ((cur_data >> 20) << 20) | kPayloadPresent;
            WriteLE64(bat.data() + bat_idx * 8ULL, entry);
            cur_data += kBlockSize;
        }
        if (!f.WriteAt(bat_off, bat.data(), bat.size(), err)) return false;
        if (!f.SetFileSize(cur_data, err)) return false;
    } else {
        if (!f.WriteAt(bat_off, bat.data(), bat.size(), err)) return false;
    }

    return f.Flush(err);
}

} // namespace noware::blk::detail
