#include "blk_internal.h"
#include <algorithm>
#include <cstring>

namespace noware::blk::detail {

namespace {

constexpr uint32_t kQcow2Magic = 0x514649FB; // "QFI\xfb"
constexpr uint64_t kL2OffsetMask = 0x00FFFFFFFFFFFE00ULL;
constexpr uint64_t kL2CompressedBit = (1ULL << 62);
constexpr uint64_t kL2CopiedBit = (1ULL << 63);
constexpr uint64_t kL2ZeroBit = (1ULL << 0);

} // namespace

class Qcow2BlockDevice final : public IBlockDevice {
public:
    bool Open(const std::wstring& path, bool read_only, std::string* err) {
        if (!file_.Open(path, read_only, false, err)) return false;
        uint8_t hdr[104]{};
        if (!file_.ReadAt(0, hdr, sizeof(hdr), err)) return false;

        if (ReadBE32(hdr + 0) != kQcow2Magic) {
            if (err) *err = "Invalid QCOW2 magic";
            return false;
        }
        uint32_t version = ReadBE32(hdr + 4);
        if (version != 2 && version != 3) {
            if (err) *err = "Unsupported QCOW2 version: " + std::to_string(version);
            return false;
        }

        uint64_t backing_off = ReadBE64(hdr + 8);
        uint32_t backing_sz = ReadBE32(hdr + 16);
        cluster_bits_ = ReadBE32(hdr + 20);
        if (cluster_bits_ < 9 || cluster_bits_ > 21) {
            if (err) *err = "Invalid QCOW2 cluster_bits";
            return false;
        }
        cluster_size_ = 1u << cluster_bits_;
        uint64_t vsize = ReadBE64(hdr + 24);
        uint32_t crypt_method = ReadBE32(hdr + 32);
        if (crypt_method != 0) {
            if (err) *err = "Encrypted QCOW2 not supported";
            return false;
        }
        l1_size_ = ReadBE32(hdr + 36);
        l1_table_offset_ = ReadBE64(hdr + 40);
        l2_entries_ = cluster_size_ / 8;

        info_.format = DiskFormat::Qcow2;
        info_.path = path;
        info_.virtual_size = vsize;
        info_.actual_size = file_.GetFileSize();
        info_.sector_size = 512;
        info_.block_size = cluster_size_;
        info_.read_only = read_only;
        info_.is_dynamic = true;
        info_.subtype = (version == 3) ? "v3" : "v2";

        l1_.resize(l1_size_);
        std::vector<uint8_t> l1_raw((size_t)l1_size_ * 8);
        if (!file_.ReadAt(l1_table_offset_, l1_raw.data(), l1_raw.size(), err)) return false;
        for (uint32_t i = 0; i < l1_size_; ++i) {
            l1_[i] = ReadBE64(l1_raw.data() + (size_t)i * 8);
        }

        if (backing_off != 0 && backing_sz > 0 && backing_sz < 4096) {
            std::string bf(backing_sz, '\0');
            if (file_.ReadAt(backing_off, bf.data(), backing_sz, err)) {
                std::wstring wbf = Utf8ToWide(bf);
                if (GetFileAttributesW(wbf.c_str()) == INVALID_FILE_ATTRIBUTES) {
                    wbf = DirName(path) + L"\\" + wbf;
                }
                info_.backing_file = wbf;
                info_.is_differencing = true;
                parent_ = OpenDisk(wbf, true, DiskFormat::Auto, err);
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
        if (avail < length) std::memset(static_cast<uint8_t*>(buffer) + avail, 0, length - avail);

        std::lock_guard<std::mutex> lk(mtx_);
        auto* out = static_cast<uint8_t*>(buffer);
        size_t done = 0;
        while (done < avail) {
            uint64_t cur = offset + done;
            uint64_t cluster_idx = cur >> cluster_bits_;
            uint64_t cluster_off = cur & (cluster_size_ - 1);
            size_t chunk = (size_t)std::min<uint64_t>(avail - done, cluster_size_ - cluster_off);

            uint64_t l1_idx = cluster_idx / l2_entries_;
            uint64_t l2_idx = cluster_idx % l2_entries_;
            uint64_t l2_entry = 0;

            if (l1_idx < l1_.size()) {
                uint64_t l2_table_off = l1_[(size_t)l1_idx] & kL2OffsetMask;
                if (l2_table_off != 0) {
                    uint8_t raw[8]{};
                    if (!file_.ReadAt(l2_table_off + l2_idx * 8ULL, raw, 8, err)) return false;
                    l2_entry = ReadBE64(raw);
                }
            }

            if (l2_entry & kL2CompressedBit) {
                if (err) *err = "Compressed QCOW2 cluster encountered";
                return false;
            }
            uint64_t host_cluster = l2_entry & kL2OffsetMask;
            if ((l2_entry & kL2ZeroBit) != 0) {
                std::memset(out + done, 0, chunk);
            } else if (host_cluster != 0) {
                if (!file_.ReadAt(host_cluster + cluster_off, out + done, chunk, err)) return false;
            } else if (parent_) {
                if (!parent_->Read(cur, out + done, chunk, err)) return false;
            } else {
                std::memset(out + done, 0, chunk);
            }
            done += chunk;
        }
        return true;
    }

    bool Write(uint64_t offset, const void* buffer, size_t length, std::string* err) override {
        if (info_.read_only) {
            if (err) *err = "QCOW2 is read-only";
            return false;
        }
        if (offset + length > info_.virtual_size) {
            if (err) *err = "Write past end of QCOW2";
            return false;
        }

        std::lock_guard<std::mutex> lk(mtx_);
        const auto* src = static_cast<const uint8_t*>(buffer);
        size_t done = 0;
        while (done < length) {
            uint64_t cur = offset + done;
            uint64_t cluster_idx = cur >> cluster_bits_;
            uint64_t cluster_off = cur & (cluster_size_ - 1);
            size_t chunk = (size_t)std::min<uint64_t>(length - done, cluster_size_ - cluster_off);

            uint64_t l1_idx = cluster_idx / l2_entries_;
            uint64_t l2_idx = cluster_idx % l2_entries_;
            if (l1_idx >= l1_.size()) {
                if (err) *err = "QCOW2 L1 index out of range";
                return false;
            }

            uint64_t l2_table_off = l1_[(size_t)l1_idx] & kL2OffsetMask;
            if (l2_table_off == 0) {
                l2_table_off = AllocateClusterZeroed(err);
                if (!l2_table_off) return false;
                uint64_t new_l1 = l2_table_off | kL2CopiedBit;
                l1_[(size_t)l1_idx] = new_l1;
                uint8_t raw[8];
                WriteBE64(raw, new_l1);
                if (!file_.WriteAt(l1_table_offset_ + l1_idx * 8ULL, raw, 8, err)) return false;
            }

            uint8_t raw_l2[8]{};
            if (!file_.ReadAt(l2_table_off + l2_idx * 8ULL, raw_l2, 8, err)) return false;
            uint64_t l2_entry = ReadBE64(raw_l2);
            uint64_t host_cluster = l2_entry & kL2OffsetMask;

            if (host_cluster == 0 || (l2_entry & kL2ZeroBit) != 0) {
                std::vector<uint8_t> cbuf(cluster_size_, 0);
                if (parent_ && (l2_entry & kL2ZeroBit) == 0) {
                    if (!parent_->Read(cluster_idx << cluster_bits_, cbuf.data(), cluster_size_, err)) return false;
                }
                std::memcpy(cbuf.data() + cluster_off, src + done, chunk);
                host_cluster = AllocateClusterWithData(cbuf.data(), err);
                if (!host_cluster) return false;

                uint64_t new_l2 = host_cluster | kL2CopiedBit;
                uint8_t raw[8];
                WriteBE64(raw, new_l2);
                if (!file_.WriteAt(l2_table_off + l2_idx * 8ULL, raw, 8, err)) return false;
            } else {
                if (!file_.WriteAt(host_cluster + cluster_off, src + done, chunk, err)) return false;
            }
            done += chunk;
        }
        return true;
    }

    bool Flush(std::string* err) override { return file_.Flush(err); }

private:
    uint64_t AllocateClusterZeroed(std::string* err) {
        std::vector<uint8_t> zeros(cluster_size_, 0);
        return AllocateClusterWithData(zeros.data(), err);
    }

    uint64_t AllocateClusterWithData(const uint8_t* data, std::string* err) {
        uint64_t fsz = file_.GetFileSize(err);
        uint64_t off = (fsz + cluster_size_ - 1) & ~((uint64_t)cluster_size_ - 1);
        if (!file_.WriteAt(off, data, cluster_size_, err)) return 0;
        info_.actual_size = off + cluster_size_;
        return off;
    }

    WinFile file_;
    DiskInfo info_;
    uint32_t cluster_bits_ = 16;
    uint32_t cluster_size_ = 65536;
    uint32_t l1_size_ = 0;
    uint64_t l1_table_offset_ = 0;
    uint64_t l2_entries_ = 8192;
    std::vector<uint64_t> l1_;
    std::unique_ptr<IBlockDevice> parent_;
    std::mutex mtx_;
};

std::unique_ptr<IBlockDevice> OpenQcow2(const std::wstring& path, bool read_only, std::string* err) {
    auto dev = std::make_unique<Qcow2BlockDevice>();
    if (!dev->Open(path, read_only, err)) return nullptr;
    return dev;
}

bool CreateQcow2(const std::wstring& path, uint64_t size_bytes, std::string* err) {
    constexpr uint32_t kClusterBits = 16; // 64 KB
    constexpr uint32_t kClusterSize = 1u << kClusterBits;
    constexpr uint64_t kL2Entries = kClusterSize / 8;
    size_bytes = (size_bytes + 511ULL) & ~511ULL;
    if (size_bytes == 0) size_bytes = kClusterSize;

    uint64_t total_clusters = (size_bytes + kClusterSize - 1) / kClusterSize;
    uint32_t l1_size = (uint32_t)((total_clusters + kL2Entries - 1) / kL2Entries);
    if (l1_size == 0) l1_size = 1;
    uint64_t l1_clusters = ((uint64_t)l1_size * 8ULL + kClusterSize - 1) / kClusterSize;

    // Layout:
    // Cluster 0: Header
    // Cluster 1: Refcount table
    // Cluster 2: Refcount block 0
    // Cluster 3..: L1 table
    uint64_t refcount_table_off = kClusterSize * 1ULL;
    uint64_t refcount_block_off = kClusterSize * 2ULL;
    uint64_t l1_offset = kClusterSize * 3ULL;
    uint64_t total_init_clusters = 3 + l1_clusters;

    std::vector<uint8_t> init((size_t)(total_init_clusters * kClusterSize), 0);
    uint8_t* hdr = init.data();
    WriteBE32(hdr + 0, kQcow2Magic);
    WriteBE32(hdr + 4, 3); // QCOW2 v3
    WriteBE64(hdr + 8, 0); // backing_file_offset
    WriteBE32(hdr + 16, 0); // backing_file_size
    WriteBE32(hdr + 20, kClusterBits);
    WriteBE64(hdr + 24, size_bytes);
    WriteBE32(hdr + 32, 0); // crypt_method
    WriteBE32(hdr + 36, l1_size);
    WriteBE64(hdr + 40, l1_offset);
    WriteBE64(hdr + 48, refcount_table_off);
    WriteBE32(hdr + 56, 1); // refcount_table_clusters
    WriteBE32(hdr + 60, 0); // nb_snapshots
    WriteBE64(hdr + 64, 0); // snapshots_offset
    // v3 extensions
    WriteBE64(hdr + 72, 0); // incompatible_features
    WriteBE64(hdr + 80, 0); // compatible_features
    WriteBE64(hdr + 88, 0); // autoclear_features
    WriteBE32(hdr + 96, 4); // refcount_order (16-bit refcounts)
    WriteBE32(hdr + 100, 104); // header_length

    // Refcount table entry 0 -> refcount_block_off
    WriteBE64(init.data() + refcount_table_off, refcount_block_off);
    // Mark initial metadata clusters refcount = 1
    for (uint64_t c = 0; c < total_init_clusters; ++c) {
        WriteBE16(init.data() + refcount_block_off + c * 2, 1);
    }

    WinFile f;
    if (!f.Open(path, false, true, err)) return false;
    if (!f.WriteAt(0, init.data(), init.size(), err)) return false;
    return f.Flush(err);
}

} // namespace noware::blk::detail
