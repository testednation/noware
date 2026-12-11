#pragma once

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "noware/block.h"
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace noware::blk::detail {

inline uint16_t ReadLE16(const uint8_t* p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}
inline uint32_t ReadLE32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
inline uint64_t ReadLE64(const uint8_t* p) {
    return (uint64_t)ReadLE32(p) | ((uint64_t)ReadLE32(p + 4) << 32);
}
inline void WriteLE16(uint8_t* p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
}
inline void WriteLE32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}
inline void WriteLE64(uint8_t* p, uint64_t v) {
    WriteLE32(p, (uint32_t)(v & 0xFFFFFFFFu));
    WriteLE32(p + 4, (uint32_t)(v >> 32));
}

inline uint16_t ReadBE16(const uint8_t* p) {
    return ((uint16_t)p[0] << 8) | (uint16_t)p[1];
}
inline uint32_t ReadBE32(const uint8_t* p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}
inline uint64_t ReadBE64(const uint8_t* p) {
    return ((uint64_t)ReadBE32(p) << 32) | (uint64_t)ReadBE32(p + 4);
}
inline void WriteBE16(uint8_t* p, uint16_t v) {
    p[0] = (uint8_t)((v >> 8) & 0xFF);
    p[1] = (uint8_t)(v & 0xFF);
}
inline void WriteBE32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)((v >> 24) & 0xFF);
    p[1] = (uint8_t)((v >> 16) & 0xFF);
    p[2] = (uint8_t)((v >> 8) & 0xFF);
    p[3] = (uint8_t)(v & 0xFF);
}
inline void WriteBE64(uint8_t* p, uint64_t v) {
    WriteBE32(p, (uint32_t)(v >> 32));
    WriteBE32(p + 4, (uint32_t)(v & 0xFFFFFFFFu));
}

inline uint32_t Crc32c(const void* data, size_t len, uint32_t crc = 0) {
    static uint32_t table[256];
    static bool initialized = false;
    if (!initialized) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1) ? (0x82F63B78u ^ (c >> 1)) : (c >> 1);
            }
            table[i] = c;
        }
        initialized = true;
    }
    const auto* p = static_cast<const uint8_t*>(data);
    crc = ~crc;
    for (size_t i = 0; i < len; ++i) {
        crc = table[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
    }
    return ~crc;
}

inline std::string Win32ErrorString(const char* prefix, DWORD err) {
    return std::string(prefix) + " (Win32 error " + std::to_string(err) + ")";
}

inline std::wstring DirName(const std::wstring& path) {
    size_t pos = path.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return L".";
    return path.substr(0, pos);
}

inline std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring out(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), out.data(), n);
    return out;
}

inline std::string WideToUtf8(const std::wstring& s) {
    if (s.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    std::string out(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), out.data(), n, nullptr, nullptr);
    return out;
}

// Thread-safe random-access Windows file handle using explicit OVERLAPPED offsets
class WinFile {
public:
    WinFile() = default;
    ~WinFile() { Close(); }

    WinFile(const WinFile&) = delete;
    WinFile& operator=(const WinFile&) = delete;

    bool Open(const std::wstring& path, bool read_only, bool create_new, std::string* err = nullptr) {
        Close();
        DWORD access = read_only ? GENERIC_READ : (GENERIC_READ | GENERIC_WRITE);
        DWORD share = read_only ? (FILE_SHARE_READ | FILE_SHARE_WRITE) : FILE_SHARE_READ;
        DWORD disp = create_new ? CREATE_ALWAYS : OPEN_EXISTING;
        handle_ = CreateFileW(path.c_str(), access, share, nullptr, disp, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle_ == INVALID_HANDLE_VALUE) {
            if (err) *err = Win32ErrorString("CreateFileW failed", GetLastError());
            return false;
        }
        read_only_ = read_only;
        return true;
    }

    void Close() {
        if (handle_ != INVALID_HANDLE_VALUE) {
            CloseHandle(handle_);
            handle_ = INVALID_HANDLE_VALUE;
        }
    }

    bool IsOpen() const { return handle_ != INVALID_HANDLE_VALUE; }
    bool IsReadOnly() const { return read_only_; }

    uint64_t GetFileSize(std::string* err = nullptr) const {
        LARGE_INTEGER li{};
        if (!GetFileSizeEx(handle_, &li)) {
            if (err) *err = Win32ErrorString("GetFileSizeEx failed", GetLastError());
            return 0;
        }
        return (uint64_t)li.QuadPart;
    }

    bool SetFileSize(uint64_t new_size, std::string* err = nullptr) {
        std::lock_guard<std::mutex> lk(mtx_);
        LARGE_INTEGER li{};
        li.QuadPart = (LONGLONG)new_size;
        if (!SetFilePointerEx(handle_, li, nullptr, FILE_BEGIN) || !SetEndOfFile(handle_)) {
            if (err) *err = Win32ErrorString("SetEndOfFile failed", GetLastError());
            return false;
        }
        return true;
    }

    bool ReadAt(uint64_t offset, void* buf, size_t len, std::string* err = nullptr) const {
        auto* dst = static_cast<uint8_t*>(buf);
        size_t done = 0;
        while (done < len) {
            DWORD chunk = (DWORD)((len - done) > 0x40000000ULL ? 0x40000000ULL : (len - done));
            OVERLAPPED ov{};
            uint64_t cur = offset + done;
            ov.Offset = (DWORD)(cur & 0xFFFFFFFFULL);
            ov.OffsetHigh = (DWORD)(cur >> 32);
            DWORD nr = 0;
            if (!ReadFile(handle_, dst + done, chunk, &nr, &ov)) {
                DWORD e = GetLastError();
                if (e == ERROR_HANDLE_EOF) {
                    std::memset(dst + done, 0, len - done);
                    return true;
                }
                if (err) *err = Win32ErrorString("ReadFile failed", e);
                return false;
            }
            if (nr == 0) {
                std::memset(dst + done, 0, len - done);
                return true;
            }
            done += nr;
        }
        return true;
    }

    bool WriteAt(uint64_t offset, const void* buf, size_t len, std::string* err = nullptr) {
        if (read_only_) {
            if (err) *err = "File opened read-only";
            return false;
        }
        const auto* src = static_cast<const uint8_t*>(buf);
        size_t done = 0;
        while (done < len) {
            DWORD chunk = (DWORD)((len - done) > 0x40000000ULL ? 0x40000000ULL : (len - done));
            OVERLAPPED ov{};
            uint64_t cur = offset + done;
            ov.Offset = (DWORD)(cur & 0xFFFFFFFFULL);
            ov.OffsetHigh = (DWORD)(cur >> 32);
            DWORD nw = 0;
            if (!WriteFile(handle_, src + done, chunk, &nw, &ov)) {
                if (err) *err = Win32ErrorString("WriteFile failed", GetLastError());
                return false;
            }
            done += nw;
        }
        return true;
    }

    bool Flush(std::string* err = nullptr) {
        if (read_only_) return true;
        if (!FlushFileBuffers(handle_)) {
            if (err) *err = Win32ErrorString("FlushFileBuffers failed", GetLastError());
            return false;
        }
        return true;
    }

private:
    HANDLE handle_ = INVALID_HANDLE_VALUE;
    bool read_only_ = false;
    mutable std::mutex mtx_;
};

// Format-specific openers & creators
std::unique_ptr<IBlockDevice> OpenRaw(const std::wstring& path, bool read_only, bool is_iso, std::string* err);
bool CreateRaw(const std::wstring& path, uint64_t size_bytes, std::string* err);

std::unique_ptr<IBlockDevice> OpenVhd(const std::wstring& path, bool read_only, std::string* err);
bool CreateVhd(const std::wstring& path, uint64_t size_bytes, bool dynamic, std::string* err);

std::unique_ptr<IBlockDevice> OpenVhdx(const std::wstring& path, bool read_only, std::string* err);
bool CreateVhdx(const std::wstring& path, uint64_t size_bytes, bool dynamic, std::string* err);

std::unique_ptr<IBlockDevice> OpenVmdk(const std::wstring& path, bool read_only, std::string* err);
bool CreateVmdk(const std::wstring& path, uint64_t size_bytes, bool dynamic, std::string* err);

std::unique_ptr<IBlockDevice> OpenQcow2(const std::wstring& path, bool read_only, std::string* err);
bool CreateQcow2(const std::wstring& path, uint64_t size_bytes, std::string* err);

std::unique_ptr<IBlockDevice> OpenVdi(const std::wstring& path, bool read_only, std::string* err);
bool CreateVdi(const std::wstring& path, uint64_t size_bytes, bool dynamic, std::string* err);

std::unique_ptr<IBlockDevice> OpenDmg(const std::wstring& path, bool read_only, std::string* err);

} // namespace noware::blk::detail
