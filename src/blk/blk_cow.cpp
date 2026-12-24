#include "blk_internal.h"
#include <algorithm>
#include <cstring>
#include <unordered_map>
#include <atomic>

namespace noware::blk {
namespace {
std::atomic<uint64_t> g_cow_write_count{0};
std::atomic<uint64_t> g_cow_write_bytes{0};
} // namespace
uint64_t CowOverlayWriteCount() { return g_cow_write_count.load(); }
uint64_t CowOverlayWriteBytes() { return g_cow_write_bytes.load(); }


namespace {

constexpr uint64_t kCowMagic = 0x31574F43574EULL; // "NWCOW1\0\0"

class CowOverlayDevice final : public IBlockDevice {
public:
    bool Init(std::unique_ptr<IBlockDevice> base, const std::wstring& overlay_path, uint32_t cluster_size, std::string* err) {
        if (!base) {
            if (err) *err = "Null base disk for CoW overlay";
            return false;
        }
        base_ = std::move(base);
        cluster_size_ = (cluster_size >= 4096) ? cluster_size : 65536;
        overlay_path_ = overlay_path;

        info_ = base_->Info();
        info_.format = DiskFormat::CowOverlay;
        info_.read_only = false;
        info_.is_dynamic = true;
        info_.is_differencing = true;
        info_.block_size = cluster_size_;
        info_.backing_file = base_->Info().path;
        info_.path = overlay_path.empty() ? L"<ephemeral-ram-cow>" : overlay_path;
        info_.subtype = overlay_path.empty() ? "EphemeralRAM" : "PersistentNWDiff";

        if (!overlay_path.empty()) {
            // Load existing overlay or create a new persistent CoW overlay file
            if (detail::PathExistsW(overlay_path)) {
                if (!file_.Open(overlay_path, false, false, err)) return false;
                uint64_t fsz = file_.GetFileSize(err);
                if (fsz >= 24) {
                    uint8_t hdr[24]{};
                    if (!file_.ReadAt(0, hdr, 24, err)) return false;
                    if (detail::ReadLE64(hdr) == kCowMagic) {
                        uint32_t hdr_cluster = detail::ReadLE32(hdr + 8);
                        if (hdr_cluster < 4096 || hdr_cluster > (16u * 1024u * 1024u) ||
                            (hdr_cluster & (hdr_cluster - 1u)) != 0) {
                            if (err) *err = "Corrupt CoW overlay header: invalid cluster size";
                            return false;
                        }
                        cluster_size_ = hdr_cluster;
                        info_.block_size = cluster_size_;
                        uint64_t pos = 24;
                        while (pos + 8 + cluster_size_ <= fsz) {
                            uint8_t idx_raw[8]{};
                            if (!file_.ReadAt(pos, idx_raw, 8, err)) break;
                            uint64_t cidx = detail::ReadLE64(idx_raw);
                            file_index_[cidx] = pos + 8;
                            pos += 8 + cluster_size_;
                        }
                        return true;
                    }
                }
            }
            if (!file_.Open(overlay_path, false, true, err)) return false;
            uint8_t hdr[24]{};
            detail::WriteLE64(hdr + 0, kCowMagic);
            detail::WriteLE32(hdr + 8, cluster_size_);
            detail::WriteLE64(hdr + 16, info_.virtual_size);
            if (!file_.WriteAt(0, hdr, 24, err)) return false;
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
            uint64_t cidx = cur / cluster_size_;
            uint32_t coff = (uint32_t)(cur % cluster_size_);
            size_t chunk = std::min<size_t>(avail - done, cluster_size_ - coff);

            if (overlay_path_.empty()) {
                auto it = ram_clusters_.find(cidx);
                if (it != ram_clusters_.end()) {
                    std::memcpy(out + done, it->second.data() + coff, chunk);
                } else {
                    if (!base_->Read(cur, out + done, chunk, err)) return false;
                }
            } else {
                auto it = file_index_.find(cidx);
                if (it != file_index_.end()) {
                    if (!file_.ReadAt(it->second + coff, out + done, chunk, err)) return false;
                } else {
                    if (!base_->Read(cur, out + done, chunk, err)) return false;
                }
            }
            done += chunk;
        }
        return true;
    }

    bool Write(uint64_t offset, const void* buffer, size_t length, std::string* err) override {
        if (offset > info_.virtual_size || (uint64_t)length > info_.virtual_size - offset) {
            if (err) *err = "Write past end of CoW disk";
            return false;
        }
        g_cow_write_count.fetch_add(1);
        g_cow_write_bytes.fetch_add(length);
        std::lock_guard<std::mutex> lk(mtx_);
        const auto* src = static_cast<const uint8_t*>(buffer);
        size_t done = 0;
        while (done < length) {
            uint64_t cur = offset + done;
            uint64_t cidx = cur / cluster_size_;
            uint32_t coff = (uint32_t)(cur % cluster_size_);
            size_t chunk = std::min<size_t>(length - done, cluster_size_ - coff);

            if (overlay_path_.empty()) {
                auto it = ram_clusters_.find(cidx);
                if (it == ram_clusters_.end()) {
                    std::vector<uint8_t> cbuf(cluster_size_, 0);
                    uint64_t base_off = cidx * cluster_size_;
                    size_t base_len = (size_t)std::min<uint64_t>(cluster_size_, info_.virtual_size - base_off);
                    if (!base_->Read(base_off, cbuf.data(), base_len, err)) return false;
                    it = ram_clusters_.emplace(cidx, std::move(cbuf)).first;
                }
                std::memcpy(it->second.data() + coff, src + done, chunk);
            } else {
                auto it = file_index_.find(cidx);
                if (it == file_index_.end()) {
                    std::vector<uint8_t> cbuf(cluster_size_, 0);
                    uint64_t base_off = cidx * cluster_size_;
                    size_t base_len = (size_t)std::min<uint64_t>(cluster_size_, info_.virtual_size - base_off);
                    if (!base_->Read(base_off, cbuf.data(), base_len, err)) return false;
                    std::memcpy(cbuf.data() + coff, src + done, chunk);

                    uint64_t pos = file_.GetFileSize(err);
                    uint8_t idx_raw[8];
                    detail::WriteLE64(idx_raw, cidx);
                    if (!file_.WriteAt(pos, idx_raw, 8, err)) return false;
                    if (!file_.WriteAt(pos + 8, cbuf.data(), cbuf.size(), err)) return false;
                    file_index_[cidx] = pos + 8;
                    info_.actual_size = pos + 8 + cluster_size_;
                } else {
                    if (!file_.WriteAt(it->second + coff, src + done, chunk, err)) return false;
                }
            }
            done += chunk;
        }
        return true;
    }

    bool Flush(std::string* err) override {
        if (!overlay_path_.empty()) return file_.Flush(err);
        return true;
    }

private:
    std::unique_ptr<IBlockDevice> base_;
    std::wstring overlay_path_;
    uint32_t cluster_size_ = 65536;
    DiskInfo info_;
    detail::WinFile file_;
    std::unordered_map<uint64_t, std::vector<uint8_t>> ram_clusters_;
    std::unordered_map<uint64_t, uint64_t> file_index_;
    std::mutex mtx_;
};

} // namespace

std::unique_ptr<IBlockDevice> OpenCowOverlay(
    std::unique_ptr<IBlockDevice> base,
    const std::wstring& overlay_path,
    uint32_t cluster_size,
    std::string* err)
{
    auto dev = std::make_unique<CowOverlayDevice>();
    if (!dev->Init(std::move(base), overlay_path, cluster_size, err)) return nullptr;
    return dev;
}

} // namespace noware::blk
