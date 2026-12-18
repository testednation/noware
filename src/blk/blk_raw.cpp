#include "blk_internal.h"
#ifdef _WIN32
#include <winioctl.h>
#endif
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

namespace noware::blk {

bool IsPhysicalDrivePath(const std::wstring& path) {
    std::wstring l = path;
    for (auto& c : l) if (c >= L'A' && c <= L'Z') c = (wchar_t)(c + 32);
    const std::wstring key = L"physicaldrive";
    size_t pos = l.find(key);
    if (pos == std::wstring::npos) return false;
    std::wstring prefix = l.substr(0, pos);
    if (!prefix.empty() && prefix != L"\\\\.\\" && prefix != L"\\\\?\\") return false;
    std::wstring rest = l.substr(pos + key.size());
    if (rest.empty() || rest.size() > 3) return false;
    for (wchar_t c : rest) if (c < L'0' || c > L'9') return false;
    return true;
}

#ifdef _WIN32
namespace {
namespace {
class PhysicalDiskReadOnlyDevice final : public IBlockDevice {
public:
    bool Open(const std::wstring& path, std::string* err) {
        // GENERIC_READ only. There is deliberately no write path in this
        // class: Write() always fails, so even a caller that forgets the
        // CoW overlay cannot modify the real disk through NoWare.
        handle_ = CreateFileW(path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              OPEN_EXISTING, FILE_FLAG_RANDOM_ACCESS, nullptr);
        if (handle_ == INVALID_HANDLE_VALUE) {
            if (err) *err = "open physical disk read-only failed (Win32 error " +
                            std::to_string(GetLastError()) +
                            "; run elevated)";
            return false;
        }
        DWORD bytes = 0;
        GET_LENGTH_INFORMATION len{};
        if (DeviceIoControl(handle_, IOCTL_DISK_GET_LENGTH_INFO, nullptr, 0,
                            &len, sizeof len, &bytes, nullptr))
            info_.virtual_size = (uint64_t)len.Length.QuadPart;
        DISK_GEOMETRY_EX geo{};
        if (DeviceIoControl(handle_, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, nullptr, 0,
                            &geo, sizeof geo, &bytes, nullptr)) {
            info_.sector_size = geo.Geometry.BytesPerSector ? geo.Geometry.BytesPerSector : 512;
            if (info_.virtual_size == 0) info_.virtual_size = (uint64_t)geo.DiskSize.QuadPart;
        }
        if (info_.virtual_size == 0) {
            if (err) *err = "could not determine physical disk size (IOCTL_DISK_GET_LENGTH_INFO)";
            CloseHandle(handle_); handle_ = INVALID_HANDLE_VALUE;
            return false;
        }
        info_.format = DiskFormat::Raw;
        info_.path = path;
        info_.actual_size = info_.virtual_size;
        info_.read_only = true;
        info_.subtype = "PhysicalDiskReadOnly";
        return true;
    }
    ~PhysicalDiskReadOnlyDevice() override {
        if (handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_);
    }
    const DiskInfo& Info() const override { return info_; }
    bool Read(uint64_t offset, void* buffer, size_t length, std::string* err) override {
        auto* dst = static_cast<uint8_t*>(buffer);
        size_t done = 0;
        while (done < length) {
            uint64_t cur = offset + done;
            if (cur >= info_.virtual_size) {
                std::memset(dst + done, 0, length - done);
                return true;
            }
            // Physical disks require sector-aligned reads; bounce unaligned
            // or tail requests through an aligned buffer.
            uint32_t sector = info_.sector_size ? info_.sector_size : 512;
            uint64_t aligned = cur - (cur % sector);
            size_t want = length - done;
            size_t span = (size_t)((cur - aligned) + want);
            span = (span + sector - 1) / sector * sector;
            std::vector<uint8_t> bounce(span);
            OVERLAPPED ov{};
            ov.Offset = (DWORD)(aligned & 0xFFFFFFFFULL);
            ov.OffsetHigh = (DWORD)(aligned >> 32);
            DWORD nr = 0;
            if (!ReadFile(handle_, bounce.data(), (DWORD)span, &nr, &ov)) {
                DWORD e = GetLastError();
                if (e == ERROR_HANDLE_EOF) {
                    std::memset(dst + done, 0, length - done);
                    return true;
                }
                if (err) *err = "physical disk read failed (Win32 error " +
                                std::to_string(e) + ")";
                return false;
            }
            size_t avail = nr > (cur - aligned) ? nr - (size_t)(cur - aligned) : 0;
            size_t take = std::min(want, avail);
            std::memcpy(dst + done, bounce.data() + (cur - aligned), take);
            if (take < want) std::memset(dst + done + take, 0, want - take);
            done += want;
        }
        return true;
    }
    bool Write(uint64_t, const void*, size_t, std::string* err) override {
        if (err) *err = "physical disk is READ-ONLY in live-test; guest writes belong in the CoW overlay";
        return false;
    }
    bool Flush(std::string*) override { return true; }
private:
    HANDLE handle_ = INVALID_HANDLE_VALUE;
    DiskInfo info_;
};
} // namespace


} // namespace
std::unique_ptr<IBlockDevice> OpenPhysicalDiskReadOnly(const std::wstring& path, std::string* err) {
    if (!IsPhysicalDrivePath(path)) {
        if (err) *err = "not a physical drive path (expected \\\\.\\PhysicalDriveN)";
        return nullptr;
    }
    auto dev = std::make_unique<PhysicalDiskReadOnlyDevice>();
    if (!dev->Open(path, err)) return nullptr;
    return dev;
}
#else
std::unique_ptr<IBlockDevice> OpenPhysicalDiskReadOnly(const std::wstring&, std::string* err) {
    if (err) *err = "physical-disk targets are Windows-only; use an image file on this OS";
    return nullptr;
}
#endif
} // namespace noware::blk
