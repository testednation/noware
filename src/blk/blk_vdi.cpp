#include "blk_internal.h"
#include <algorithm>
#include <cstring>

namespace noware::blk::detail {

namespace {

constexpr uint32_t kVdiMagic = 0xBEDA107Fu;
constexpr uint32_t kVdiTypeDynamic = 1;
constexpr uint32_t kVdiTypeFixed = 2;
constexpr uint32_t kVdiBlockFree = 0xFFFFFFFFu;
constexpr uint32_t kVdiBlockZero = 0xFFFFFFFEu;

} // namespace

class VdiBlockDevice final : public IBlockDevice {
public:
    bool Open(const std::wstring& path, bool read_only, std::string* err) {
        if (!file_.Open(path, read_only, false, err)) return false;
        uint8_t hdr[512]{};
        if (!file_.ReadAt(0, hdr, sizeof(hdr), err)) return false;

        if (ReadLE32(hdr + 0x40) != kVdiMagic) {
            if (err) *err = "Invalid VDI signature";
            return false;
        }
        uint32_t image_type = ReadLE32(hdr + 0x4C);
        blocks_offset_ = ReadLE32(hdr + 0x154);
        data_offset_ = ReadLE32(hdr + 0x158);
        uint64_t disk_size = ReadLE64(hdr + 0x170);
        block_size_ = ReadLE32(hdr + 0x178);
        blocks_in_hdd_ = ReadLE32(hdr + 0x180);
        blocks_allocated_ = ReadLE32(hdr + 0x184);

        if (block_size_ == 0 || blocks_in_hdd_ == 0) {
            if (err) *err = "Invalid VDI geometry";
            return false;
        }

        info_.format = DiskFormat::Vdi;
        info_.path = path;
        info_.virtual_size = disk_size;
        info_.actual_size = file_.GetFileSize();
        info_.sector_size = 512;
        info_.block_size = block_size_;
        info_.read_only = read_only;
        info_.is_dynamic = (image_type == kVdiTypeDynamic);
        info_.subtype = (image_type == kVdiTypeFixed) ? "Fixed" : "Dynamic";

        bam_.resize(blocks_in_hdd_);
        if (!file_.ReadAt(blocks_offset_, bam_.data(), (size_t)blocks_in_hdd_ * 4, err)) return false;
        return true;
    }

    const DiskInfo& Info() const override { return info_; }

    bool Read(uint64_t offset, void* buffer, size_t length, std::string* err) override {
        if (offset >= info_.virtual_size) {
            std::memset(buffer, 0, length);
            return true;
        }
        size_t avail = (size_t)std::min<uint64_t>(length, info_.virtual_size - offset);
        if (avail < length) std::memset(static_cast<uint8_t*>(buffer) + avail, 0, length - avail);

        std::lock_guard<std::mutex> lk(mtx_);
        auto* out = static_cast<uint8_t*>(buffer);
        size_t done = 0;
        while (done < avail) {
            uint64_t cur = offset + done;
            uint32_t blk_idx = (uint32_t)(cur / block_size_);
            uint32_t blk_off = (uint32_t)(cur % block_size_);
            size_t chunk = std::min<size_t>(avail - done, block_size_ - blk_off);

            uint32_t phys_blk = (blk_idx < bam_.size()) ? bam_[blk_idx] : kVdiBlockFree;
            if (phys_blk == kVdiBlockFree || phys_blk == kVdiBlockZero) {
                std::memset(out + done, 0, chunk);
            } else {
                uint64_t pos = (uint64_t)data_offset_ + (uint64_t)phys_blk * block_size_ + blk_off;
                if (!file_.ReadAt(pos, out + done, chunk, err)) return false;
            }
            done += chunk;
        }
        return true;
    }

    bool Write(uint64_t offset, const void* buffer, size_t length, std::string* err) override {
        if (info_.read_only) {
            if (err) *err = "VDI is read-only";
            return false;
        }
        if (offset + length > info_.virtual_size) {
            if (err) *err = "Write past end of VDI";
            return false;
        }

        std::lock_guard<std::mutex> lk(mtx_);
        const auto* src = static_cast<const uint8_t*>(buffer);
        size_t done = 0;
        while (done < length) {
            uint64_t cur = offset + done;
            uint32_t blk_idx = (uint32_t)(cur / block_size_);
            uint32_t blk_off = (uint32_t)(cur % block_size_);
            size_t chunk = std::min<size_t>(length - done, block_size_ - blk_off);

            if (blk_idx >= bam_.size()) {
                if (err) *err = "VDI block index out of range";
                return false;
            }
            uint32_t phys_blk = bam_[blk_idx];
            if (phys_blk == kVdiBlockFree || phys_blk == kVdiBlockZero) {
                phys_blk = blocks_allocated_++;
                uint64_t new_pos = (uint64_t)data_offset_ + (uint64_t)phys_blk * block_size_;
                std::vector<uint8_t> zeros(block_size_, 0);
                std::memcpy(zeros.data() + blk_off, src + done, chunk);
                if (!file_.WriteAt(new_pos, zeros.data(), zeros.size(), err)) return false;

                bam_[blk_idx] = phys_blk;
                if (!file_.WriteAt(blocks_offset_ + (uint64_t)blk_idx * 4ULL, &phys_blk, 4, err)) return false;
                if (!file_.WriteAt(0x184, &blocks_allocated_, 4, err)) return false;
                info_.actual_size = new_pos + block_size_;
            } else {
                uint64_t pos = (uint64_t)data_offset_ + (uint64_t)phys_blk * block_size_ + blk_off;
                if (!file_.WriteAt(pos, src + done, chunk, err)) return false;
            }
            done += chunk;
        }
        return true;
    }

    bool Flush(std::string* err) override { return file_.Flush(err); }

private:
    WinFile file_;
    DiskInfo info_;
    uint32_t blocks_offset_ = 0;
    uint32_t data_offset_ = 0;
    uint32_t block_size_ = 0;
    uint32_t blocks_in_hdd_ = 0;
    uint32_t blocks_allocated_ = 0;
    std::vector<uint32_t> bam_;
    std::mutex mtx_;
};

std::unique_ptr<IBlockDevice> OpenVdi(const std::wstring& path, bool read_only, std::string* err) {
    auto dev = std::make_unique<VdiBlockDevice>();
    if (!dev->Open(path, read_only, err)) return nullptr;
    return dev;
}

bool CreateVdi(const std::wstring& path, uint64_t size_bytes, bool dynamic, std::string* err) {
    constexpr uint32_t kBlockSize = 1024 * 1024; // 1 MB standard VDI block
    size_bytes = (size_bytes + 511ULL) & ~511ULL;
    if (size_bytes == 0) size_bytes = kBlockSize;

    uint32_t blocks_in_hdd = (uint32_t)((size_bytes + kBlockSize - 1) / kBlockSize);
    uint32_t blocks_offset = 4096;
    uint32_t bam_bytes = ((blocks_in_hdd * 4u) + 4095u) & ~4095u;
    uint32_t data_offset = blocks_offset + bam_bytes;

    std::vector<uint8_t> hdr(blocks_offset, 0);
    const char* banner = "<<< NoWare VirtualBox Disk Image >>>\n";
    std::memcpy(hdr.data(), banner, std::strlen(banner));
    WriteLE32(hdr.data() + 0x40, kVdiMagic);
    WriteLE32(hdr.data() + 0x44, 0x00010001u); // v1.1
    WriteLE32(hdr.data() + 0x48, 400);         // header size
    WriteLE32(hdr.data() + 0x4C, dynamic ? kVdiTypeDynamic : kVdiTypeFixed);
    WriteLE32(hdr.data() + 0x154, blocks_offset);
    WriteLE32(hdr.data() + 0x158, data_offset);
    WriteLE32(hdr.data() + 0x168, 512);        // sector size
    WriteLE64(hdr.data() + 0x170, size_bytes);
    WriteLE32(hdr.data() + 0x178, kBlockSize);
    WriteLE32(hdr.data() + 0x180, blocks_in_hdd);
    WriteLE32(hdr.data() + 0x184, dynamic ? 0u : blocks_in_hdd);

    std::vector<uint32_t> bam(bam_bytes / 4, kVdiBlockFree);
    if (!dynamic) {
        for (uint32_t i = 0; i < blocks_in_hdd; ++i) bam[i] = i;
    }

    WinFile f;
    if (!f.Open(path, false, true, err)) return false;
    if (!f.WriteAt(0, hdr.data(), hdr.size(), err)) return false;
    if (!f.WriteAt(blocks_offset, bam.data(), bam_bytes, err)) return false;
    if (!dynamic) {
        if (!f.SetFileSize((uint64_t)data_offset + (uint64_t)blocks_in_hdd * kBlockSize, err)) return false;
    }
    return f.Flush(err);
}

} // namespace noware::blk::detail
