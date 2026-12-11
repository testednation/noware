#include "blk_internal.h"
#include <algorithm>

namespace noware::blk::detail {

class RawBlockDevice final : public IBlockDevice {
public:
    bool Open(const std::wstring& path, bool read_only, bool is_iso, std::string* err) {
        if (!file_.Open(path, read_only || is_iso, false, err)) return false;
        uint64_t sz = file_.GetFileSize(err);
        info_.format = is_iso ? DiskFormat::Iso : DiskFormat::Raw;
        info_.path = path;
        info_.virtual_size = sz;
        info_.actual_size = sz;
        info_.sector_size = is_iso ? 2048 : 512;
        info_.read_only = read_only || is_iso;
        info_.subtype = is_iso ? "ISO9660" : "FlatRaw";
        return true;
    }

    const DiskInfo& Info() const override { return info_; }

    bool Read(uint64_t offset, void* buffer, size_t length, std::string* err) override {
        if (offset >= info_.virtual_size) {
            std::memset(buffer, 0, length);
            return true;
        }
        size_t to_read = (size_t)std::min<uint64_t>(length, info_.virtual_size - offset);
        if (!file_.ReadAt(offset, buffer, to_read, err)) return false;
        if (to_read < length) {
            std::memset(static_cast<uint8_t*>(buffer) + to_read, 0, length - to_read);
        }
        return true;
    }

    bool Write(uint64_t offset, const void* buffer, size_t length, std::string* err) override {
        if (info_.read_only) {
            if (err) *err = "RAW/ISO disk is read-only";
            return false;
        }
        if (offset + length > info_.virtual_size) {
            if (err) *err = "Write past end of RAW disk";
            return false;
        }
        return file_.WriteAt(offset, buffer, length, err);
    }

    bool Flush(std::string* err) override {
        return file_.Flush(err);
    }

private:
    WinFile file_;
    DiskInfo info_;
};

std::unique_ptr<IBlockDevice> OpenRaw(const std::wstring& path, bool read_only, bool is_iso, std::string* err) {
    auto dev = std::make_unique<RawBlockDevice>();
    if (!dev->Open(path, read_only, is_iso, err)) return nullptr;
    return dev;
}

bool CreateRaw(const std::wstring& path, uint64_t size_bytes, std::string* err) {
    WinFile f;
    if (!f.Open(path, false, true, err)) return false;
    if (!f.SetFileSize(size_bytes, err)) return false;
    return f.Flush(err);
}

} // namespace noware::blk::detail
