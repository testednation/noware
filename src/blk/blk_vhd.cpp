#include "blk_internal.h"
#include <algorithm>
#include <cstring>

namespace noware::blk::detail {

namespace {

constexpr uint32_t kVhdTypeFixed = 2;
constexpr uint32_t kVhdTypeDynamic = 3;
constexpr uint32_t kVhdTypeDiff = 4;
constexpr uint32_t kVhdBatUnused = 0xFFFFFFFFu;

uint32_t VhdChecksum(const uint8_t* buf, size_t len, size_t checksum_offset) {
    uint32_t sum = 0;
    for (size_t i = 0; i < len; ++i) {
        if (i >= checksum_offset && i < checksum_offset + 4) continue;
        sum += buf[i];
    }
    return ~sum;
}

void ComputeVhdChs(uint64_t total_sectors, uint16_t& cyl, uint8_t& heads, uint8_t& spt) {
    if (total_sectors > 65535ULL * 16 * 255) {
        total_sectors = 65535ULL * 16 * 255;
    }
    uint64_t cth = 0;
    if (total_sectors >= 65535ULL * 16 * 63) {
        spt = 255;
        heads = 16;
        cth = total_sectors / spt;
    } else {
        spt = 17;
        cth = total_sectors / spt;
        heads = (uint8_t)((cth + 1023) / 1024);
        if (heads < 4) heads = 4;
        if (cth >= (uint64_t)heads * 1024 || heads > 16) {
            spt = 31;
            heads = 16;
            cth = total_sectors / spt;
        }
        if (cth >= (uint64_t)heads * 1024) {
            spt = 63;
            heads = 16;
            cth = total_sectors / spt;
        }
    }
    cyl = (uint16_t)std::min<uint64_t>(cth / heads, 65535ULL);
}

void BuildVhdFooter(uint8_t footer[512], uint64_t virtual_size, uint32_t disk_type, uint64_t data_offset) {
    std::memset(footer, 0, 512);
    std::memcpy(footer, "conectix", 8);
    WriteBE32(footer + 8, 0x00000002u);       // features
    WriteBE32(footer + 12, 0x00010000u);      // format version 1.0
    WriteBE64(footer + 16, data_offset);      // data offset (0xFFFFFFFFFFFFFFFF for fixed, 512 for dynamic)
    WriteBE32(footer + 24, 0x30000000u);      // timestamp
    std::memcpy(footer + 28, "nwr ", 4);      // creator app
    WriteBE32(footer + 32, 0x00010000u);      // creator version
    std::memcpy(footer + 36, "Wi2k", 4);      // creator host OS
    WriteBE64(footer + 40, virtual_size);     // original size
    WriteBE64(footer + 48, virtual_size);     // current size
    uint16_t cyl = 0; uint8_t heads = 0, spt = 0;
    ComputeVhdChs(virtual_size / 512, cyl, heads, spt);
    WriteBE16(footer + 56, cyl);
    footer[58] = heads;
    footer[59] = spt;
    WriteBE32(footer + 60, disk_type);
    // Simple deterministic pseudo-UUID
    WriteLE64(footer + 68, virtual_size ^ 0x4E4F574152455648ULL);
    WriteLE64(footer + 76, data_offset ^ 0x20261210A5A55A5AULL);
    uint32_t csum = VhdChecksum(footer, 512, 64);
    WriteBE32(footer + 64, csum);
}

} // namespace

class VhdBlockDevice final : public IBlockDevice {
public:
    bool Open(const std::wstring& path, bool read_only, std::string* err) {
        if (!file_.Open(path, read_only, false, err)) return false;
        uint64_t fsz = file_.GetFileSize(err);
        if (fsz < 512) {
            if (err) *err = "VHD file too small";
            return false;
        }
        uint8_t footer[512]{};
        if (!file_.ReadAt(fsz - 512, footer, 512, err)) return false;
        if (std::memcmp(footer, "conectix", 8) != 0) {
            if (err) *err = "Invalid VHD footer cookie";
            return false;
        }
        std::memcpy(footer_, footer, 512);
        data_offset_ = ReadBE64(footer + 16);
        uint64_t current_size = ReadBE64(footer + 48);
        disk_type_ = ReadBE32(footer + 60);

        info_.format = DiskFormat::Vhd;
        info_.path = path;
        info_.virtual_size = current_size;
        info_.actual_size = fsz;
        info_.sector_size = 512;
        info_.read_only = read_only;

        if (disk_type_ == kVhdTypeFixed) {
            info_.is_dynamic = false;
            info_.subtype = "Fixed";
            return true;
        }

        if (disk_type_ != kVhdTypeDynamic && disk_type_ != kVhdTypeDiff) {
            if (err) *err = "Unsupported VHD disk type: " + std::to_string(disk_type_);
            return false;
        }

        info_.is_dynamic = true;
        info_.is_differencing = (disk_type_ == kVhdTypeDiff);
        info_.subtype = (disk_type_ == kVhdTypeDiff) ? "Differencing" : "Dynamic";

        uint8_t dyn[1024]{};
        if (!file_.ReadAt(data_offset_, dyn, 1024, err)) return false;
        if (std::memcmp(dyn, "cxsparse", 8) != 0) {
            if (err) *err = "Invalid VHD dynamic header cookie";
            return false;
        }
        bat_offset_ = ReadBE64(dyn + 16);
        max_bat_entries_ = ReadBE32(dyn + 28);
        block_size_ = ReadBE32(dyn + 32);
        if (block_size_ == 0 || (block_size_ & 511) != 0) {
            if (err) *err = "Invalid VHD block size";
            return false;
        }
        info_.block_size = block_size_;
        sectors_per_block_ = block_size_ / 512;
        uint32_t raw_bitmap_bytes = (sectors_per_block_ + 7) / 8;
        bitmap_bytes_padded_ = (raw_bitmap_bytes + 511) & ~511u;

        bat_.resize(max_bat_entries_);
        std::vector<uint8_t> bat_raw((size_t)max_bat_entries_ * 4);
        if (!file_.ReadAt(bat_offset_, bat_raw.data(), bat_raw.size(), err)) return false;
        for (uint32_t i = 0; i < max_bat_entries_; ++i) {
            bat_[i] = ReadBE32(bat_raw.data() + (size_t)i * 4);
        }

        // For differencing VHD, load parent if specified (UTF-16BE parent unicode name at offset 64..575)
        if (disk_type_ == kVhdTypeDiff) {
            std::wstring parent_name;
            for (int i = 0; i < 256; ++i) {
                uint16_t ch = ReadBE16(dyn + 64 + i * 2);
                if (ch == 0) break;
                parent_name.push_back((wchar_t)ch);
            }
            if (!parent_name.empty()) {
                info_.backing_file = parent_name;
                std::wstring try_path = parent_name;
                if (GetFileAttributesW(try_path.c_str()) == INVALID_FILE_ATTRIBUTES) {
                    try_path = DirName(path) + L"\\" + parent_name;
                }
                parent_ = OpenDisk(try_path, true, DiskFormat::Auto, err);
                if (!parent_) return false;
            }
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
        if (disk_type_ == kVhdTypeFixed) {
            return file_.ReadAt(offset, buffer, avail, err);
        }

        std::lock_guard<std::mutex> lk(mtx_);
        auto* out = static_cast<uint8_t*>(buffer);
        size_t done = 0;
        std::vector<uint8_t> bitmap(bitmap_bytes_padded_);

        while (done < avail) {
            uint64_t cur = offset + done;
            uint32_t blk_idx = (uint32_t)(cur / block_size_);
            uint32_t blk_off = (uint32_t)(cur % block_size_);
            size_t chunk = std::min<size_t>(avail - done, block_size_ - blk_off);

            if (blk_idx >= max_bat_entries_ || bat_[blk_idx] == kVhdBatUnused) {
                if (parent_) {
                    if (!parent_->Read(cur, out + done, chunk, err)) return false;
                } else {
                    std::memset(out + done, 0, chunk);
                }
                done += chunk;
                continue;
            }

            uint64_t blk_file_off = (uint64_t)bat_[blk_idx] * 512ULL;
            if (!file_.ReadAt(blk_file_off, bitmap.data(), bitmap_bytes_padded_, err)) return false;

            // Read sector-by-sector inside this block respecting sector bitmap
            size_t sub_done = 0;
            while (sub_done < chunk) {
                uint32_t cur_in_blk = blk_off + (uint32_t)sub_done;
                uint32_t sec_idx = cur_in_blk / 512;
                uint32_t sec_off = cur_in_blk % 512;
                size_t sec_chunk = std::min<size_t>(chunk - sub_done, 512 - sec_off);

                bool present = (bitmap[sec_idx / 8] & (0x80u >> (sec_idx % 8))) != 0;
                if (present) {
                    uint64_t data_pos = blk_file_off + bitmap_bytes_padded_ + cur_in_blk;
                    if (!file_.ReadAt(data_pos, out + done + sub_done, sec_chunk, err)) return false;
                } else if (parent_) {
                    if (!parent_->Read(cur + sub_done, out + done + sub_done, sec_chunk, err)) return false;
                } else {
                    std::memset(out + done + sub_done, 0, sec_chunk);
                }
                sub_done += sec_chunk;
            }
            done += chunk;
        }
        return true;
    }

    bool Write(uint64_t offset, const void* buffer, size_t length, std::string* err) override {
        if (info_.read_only) {
            if (err) *err = "VHD is read-only";
            return false;
        }
        if (offset + length > info_.virtual_size) {
            if (err) *err = "Write past end of VHD";
            return false;
        }
        if (disk_type_ == kVhdTypeFixed) {
            return file_.WriteAt(offset, buffer, length, err);
        }

        std::lock_guard<std::mutex> lk(mtx_);
        const auto* src = static_cast<const uint8_t*>(buffer);
        size_t done = 0;
        std::vector<uint8_t> bitmap(bitmap_bytes_padded_);

        while (done < length) {
            uint64_t cur = offset + done;
            uint32_t blk_idx = (uint32_t)(cur / block_size_);
            uint32_t blk_off = (uint32_t)(cur % block_size_);
            size_t chunk = std::min<size_t>(length - done, block_size_ - blk_off);

            if (blk_idx >= max_bat_entries_) {
                if (err) *err = "VHD block index out of BAT range";
                return false;
            }

            if (bat_[blk_idx] == kVhdBatUnused) {
                if (!AllocateBlock(blk_idx, err)) return false;
            }

            uint64_t blk_file_off = (uint64_t)bat_[blk_idx] * 512ULL;
            if (!file_.ReadAt(blk_file_off, bitmap.data(), bitmap_bytes_padded_, err)) return false;

            size_t sub_done = 0;
            bool bitmap_dirty = false;
            while (sub_done < chunk) {
                uint32_t cur_in_blk = blk_off + (uint32_t)sub_done;
                uint32_t sec_idx = cur_in_blk / 512;
                uint32_t sec_off = cur_in_blk % 512;
                size_t sec_chunk = std::min<size_t>(chunk - sub_done, 512 - sec_off);

                uint8_t mask = (uint8_t)(0x80u >> (sec_idx % 8));
                bool was_present = (bitmap[sec_idx / 8] & mask) != 0;

                // If partial sector write on an unallocated sector in a diff VHD, seed from parent first
                if (!was_present && (sec_off != 0 || sec_chunk != 512)) {
                    uint8_t sec_buf[512]{};
                    if (parent_) {
                        uint64_t sec_gpa = (uint64_t)blk_idx * block_size_ + (uint64_t)sec_idx * 512ULL;
                        if (!parent_->Read(sec_gpa, sec_buf, 512, err)) return false;
                    }
                    std::memcpy(sec_buf + sec_off, src + done + sub_done, sec_chunk);
                    uint64_t sec_pos = blk_file_off + bitmap_bytes_padded_ + (uint64_t)sec_idx * 512ULL;
                    if (!file_.WriteAt(sec_pos, sec_buf, 512, err)) return false;
                } else {
                    uint64_t data_pos = blk_file_off + bitmap_bytes_padded_ + cur_in_blk;
                    if (!file_.WriteAt(data_pos, src + done + sub_done, sec_chunk, err)) return false;
                }

                if (!was_present) {
                    bitmap[sec_idx / 8] |= mask;
                    bitmap_dirty = true;
                }
                sub_done += sec_chunk;
            }

            if (bitmap_dirty) {
                if (!file_.WriteAt(blk_file_off, bitmap.data(), bitmap_bytes_padded_, err)) return false;
            }
            done += chunk;
        }
        return true;
    }

    bool Flush(std::string* err) override {
        return file_.Flush(err);
    }

private:
    bool AllocateBlock(uint32_t blk_idx, std::string* err) {
        uint64_t fsz = file_.GetFileSize(err);
        if (fsz < 512) return false;
        // Overwrite old trailing footer at fsz - 512, align to 512
        uint64_t new_blk_off = ((fsz - 512) + 511ULL) & ~511ULL;
        uint64_t total_blk_bytes = (uint64_t)bitmap_bytes_padded_ + block_size_;
        uint64_t new_footer_off = new_blk_off + total_blk_bytes;

        // Zero bitmap + block data + rewrite trailing footer
        std::vector<uint8_t> zeros(65536, 0);
        uint64_t rem = total_blk_bytes;
        uint64_t pos = new_blk_off;
        while (rem > 0) {
            size_t w = (size_t)std::min<uint64_t>(rem, zeros.size());
            if (!file_.WriteAt(pos, zeros.data(), w, err)) return false;
            pos += w;
            rem -= w;
        }
        if (!file_.WriteAt(new_footer_off, footer_, 512, err)) return false;

        uint32_t sector_num = (uint32_t)(new_blk_off / 512ULL);
        bat_[blk_idx] = sector_num;
        uint8_t be_entry[4];
        WriteBE32(be_entry, sector_num);
        if (!file_.WriteAt(bat_offset_ + (uint64_t)blk_idx * 4ULL, be_entry, 4, err)) return false;

        info_.actual_size = new_footer_off + 512;
        return true;
    }

    WinFile file_;
    DiskInfo info_;
    uint8_t footer_[512]{};
    uint64_t data_offset_ = 0;
    uint32_t disk_type_ = 0;
    uint64_t bat_offset_ = 0;
    uint32_t max_bat_entries_ = 0;
    uint32_t block_size_ = 0;
    uint32_t sectors_per_block_ = 0;
    uint32_t bitmap_bytes_padded_ = 0;
    std::vector<uint32_t> bat_;
    std::unique_ptr<IBlockDevice> parent_;
    std::mutex mtx_;
};

std::unique_ptr<IBlockDevice> OpenVhd(const std::wstring& path, bool read_only, std::string* err) {
    auto dev = std::make_unique<VhdBlockDevice>();
    if (!dev->Open(path, read_only, err)) return nullptr;
    return dev;
}

bool CreateVhd(const std::wstring& path, uint64_t size_bytes, bool dynamic, std::string* err) {
    // Round up to 512-byte sector boundary
    size_bytes = (size_bytes + 511ULL) & ~511ULL;
    if (size_bytes == 0) size_bytes = 512;

    WinFile f;
    if (!f.Open(path, false, true, err)) return false;

    uint8_t footer[512]{};
    if (!dynamic) {
        BuildVhdFooter(footer, size_bytes, kVhdTypeFixed, 0xFFFFFFFFFFFFFFFFULL);
        if (!f.SetFileSize(size_bytes + 512, err)) return false;
        if (!f.WriteAt(size_bytes, footer, 512, err)) return false;
        return f.Flush(err);
    }

    // Dynamic VHD (2 MB block size)
    constexpr uint32_t kBlockSize = 2 * 1024 * 1024;
    uint32_t max_entries = (uint32_t)((size_bytes + kBlockSize - 1) / kBlockSize);
    uint64_t bat_offset = 1536; // 512 header copy + 1024 dynamic header
    uint64_t bat_bytes = (((uint64_t)max_entries * 4ULL) + 511ULL) & ~511ULL;

    BuildVhdFooter(footer, size_bytes, kVhdTypeDynamic, 512);

    uint8_t dyn[1024]{};
    std::memcpy(dyn, "cxsparse", 8);
    WriteBE64(dyn + 8, 0xFFFFFFFFFFFFFFFFULL); // data offset unused
    WriteBE64(dyn + 16, bat_offset);
    WriteBE32(dyn + 24, 0x00010000u);          // header version 1.0
    WriteBE32(dyn + 28, max_entries);
    WriteBE32(dyn + 32, kBlockSize);
    uint32_t dcsum = VhdChecksum(dyn, 1024, 36);
    WriteBE32(dyn + 36, dcsum);

    std::vector<uint8_t> bat((size_t)bat_bytes, 0xFF);

    if (!f.WriteAt(0, footer, 512, err)) return false;
    if (!f.WriteAt(512, dyn, 1024, err)) return false;
    if (!f.WriteAt(bat_offset, bat.data(), bat.size(), err)) return false;
    if (!f.WriteAt(bat_offset + bat_bytes, footer, 512, err)) return false;
    return f.Flush(err);
}

} // namespace noware::blk::detail
