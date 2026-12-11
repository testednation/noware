#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "noware/vmm.h"
#include <algorithm>
#include <cstring>
#include <string>
#include <unordered_map>

namespace noware::vmm {

namespace {

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
    return w;
}

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

#pragma pack(push, 1)
struct FuseInHdr  { uint32_t len, opcode; uint64_t unique, nodeid; uint32_t uid, gid, pid, pad; };
struct FuseOutHdr { uint32_t len; int32_t error; uint64_t unique; };
struct FuseAttr {
    uint64_t ino, size, blocks;
    uint64_t atime, mtime, ctime;
    uint32_t atimensec, mtimensec, ctimensec;
    uint32_t mode, nlink, uid, gid, rdev, blksize, pad;
};
struct FuseAttrOut  { FuseOutHdr hdr; uint64_t attr_valid; uint32_t attr_valid_nsec, dummy; FuseAttr attr; };
struct FuseEntryOut { FuseOutHdr hdr; uint64_t nodeid, generation, entry_valid, attr_valid; uint32_t entry_valid_nsec, attr_valid_nsec; FuseAttr attr; };
struct FuseOpenOut  { FuseOutHdr hdr; uint64_t fh; uint32_t open_flags, pad; };
struct FuseReadIn   { uint64_t fh, offset; uint32_t size, read_flags; uint64_t lock_owner; uint32_t flags, pad; };
struct FuseWriteIn  { uint64_t fh, offset; uint32_t size, write_flags; uint64_t lock_owner; uint32_t flags, pad; };
struct FuseWriteOut { FuseOutHdr hdr; uint32_t size, pad; };
struct FuseDirent   { uint64_t ino, off; uint32_t namelen, type; };
#pragma pack(pop)

void FillAttr(const std::wstring& path, uint64_t ino, FuseAttr& a) {
    std::memset(&a, 0, sizeof(a));
    a.ino = ino;
    a.blksize = 4096;
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) {
        bool dir = (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        a.mode = dir ? (0040755u) : (0100644u);
        a.nlink = dir ? 2 : 1;
        a.size = dir ? 4096 : (((uint64_t)fad.nFileSizeHigh << 32) | fad.nFileSizeLow);
        a.blocks = (a.size + 511) / 512;
    } else {
        a.mode = 0040755u;
        a.nlink = 2;
    }
}

} // namespace

// =========================================================================
// Full Read/Write VirtIO-FS PCI Device (VIRTIO_ID_FS = 26)
// Serves host_dir_ directly to Linux / WSLReloaded guests via FUSE over VirtIO!
// =========================================================================
class VirtioFsDevice final : public VirtioPciDevice {
public:
    VirtioFsDevice(GuestMemory& mem, IIrqSink& irq, uint32_t gsi, std::string tag, std::wstring host_dir)
        : VirtioPciDevice(26 /* VIRTIO_ID_FS */, mem, irq, gsi), tag_(std::move(tag)), host_dir_(std::move(host_dir))
    {
        if (!host_dir_.empty()) CreateDirectoryW(host_dir_.c_str(), nullptr);
        inodes_[1] = host_dir_; // FUSE_ROOT_ID = 1
    }

    ~VirtioFsDevice() override {
        for (auto& kv : open_files_) if (kv.second != INVALID_HANDLE_VALUE) CloseHandle(kv.second);
    }

    const char* Name() const override { return "virtio-fs-rw"; }

protected:
    uint32_t ReadDeviceConfig(uint64_t offset, uint32_t size) override {
        uint8_t cfg[40]{};
        std::memcpy(cfg, tag_.c_str(), std::min<size_t>(36, tag_.size()));
        uint32_t nq = 1;
        std::memcpy(cfg + 36, &nq, 4);
        uint32_t val = 0;
        if (offset < sizeof(cfg)) std::memcpy(&val, cfg + offset, std::min<size_t>(size, sizeof(cfg) - (size_t)offset));
        return val;
    }

    void OnQueueNotify(uint16_t qidx) override {
        uint16_t head = 0;
        std::vector<DescChainBuf> bufs;
        bool did_work = false;
        while (PopAvailChain(qidx, head, bufs)) {
            if (bufs.size() >= 2) {
                std::vector<uint8_t> req(bufs[0].len);
                mem_.Read(bufs[0].addr, req.data(), req.size());
                if (req.size() < sizeof(FuseInHdr)) { PushUsed(qidx, head, 0); continue; }
                FuseInHdr in{};
                std::memcpy(&in, req.data(), sizeof(in));

                std::vector<uint8_t> rsp;
                HandleFuseRequest(in, req.data() + sizeof(FuseInHdr), req.size() - sizeof(FuseInHdr), rsp);
                uint32_t wlen = (uint32_t)std::min<size_t>(rsp.size(), bufs.back().len);
                mem_.Write(bufs.back().addr, rsp.data(), wlen);
                PushUsed(qidx, head, wlen);
                did_work = true;
            }
        }
        if (did_work) RaiseInterrupt();
    }

private:
    uint64_t InternInode(const std::wstring& full_path) {
        auto it = path_to_ino_.find(full_path);
        if (it != path_to_ino_.end()) return it->second;
        uint64_t id = next_ino_++;
        inodes_[id] = full_path;
        path_to_ino_[full_path] = id;
        return id;
    }

    static bool IsSafeChildName(const std::string& name) {
        if (name.empty() || name == "." || name == "..") return false;
        return name.find('/') == std::string::npos && name.find('\\') == std::string::npos;
    }

    void HandleFuseRequest(const FuseInHdr& in, const uint8_t* body, size_t body_len, std::vector<uint8_t>& rsp) {
        auto write_err = [&](int32_t err_code) {
            FuseOutHdr h{ sizeof(FuseOutHdr), err_code, in.unique };
            rsp.assign(reinterpret_cast<uint8_t*>(&h), reinterpret_cast<uint8_t*>(&h) + sizeof(h));
        };

        auto dir_it = inodes_.find(in.nodeid);
        std::wstring node_path = (dir_it != inodes_.end()) ? dir_it->second : host_dir_;

        switch (in.opcode) {
            case 26: { // FUSE_INIT
                #pragma pack(push, 1)
                struct FuseInitOut {
                    FuseOutHdr hdr;
                    uint32_t major, minor, max_readahead, flags;
                    uint16_t max_background, congestion_threshold;
                    uint32_t max_write, time_gran, max_pages, map_alignment, reserved[8];
                } out{};
                #pragma pack(pop)
                out.hdr = { sizeof(out), 0, in.unique };
                out.major = 7; out.minor = 31;
                out.max_readahead = 131072; out.max_write = 131072;
                rsp.assign(reinterpret_cast<uint8_t*>(&out), reinterpret_cast<uint8_t*>(&out) + sizeof(out));
                return;
            }
            case 1: { // FUSE_LOOKUP
                std::string name(reinterpret_cast<const char*>(body), strnlen(reinterpret_cast<const char*>(body), body_len));
                if (!IsSafeChildName(name)) { write_err(-2 /* -ENOENT */); return; }
                std::wstring child = node_path + L"\\" + Utf8ToWide(name);
                if (GetFileAttributesW(child.c_str()) == INVALID_FILE_ATTRIBUTES) { write_err(-2); return; }
                uint64_t ino = InternInode(child);
                FuseEntryOut out{};
                out.hdr = { sizeof(out), 0, in.unique };
                out.nodeid = ino; out.generation = 1; out.entry_valid = 1; out.attr_valid = 1;
                FillAttr(child, ino, out.attr);
                rsp.assign(reinterpret_cast<uint8_t*>(&out), reinterpret_cast<uint8_t*>(&out) + sizeof(out));
                return;
            }
            case 3: { // FUSE_GETATTR
                FuseAttrOut out{};
                out.hdr = { sizeof(out), 0, in.unique };
                out.attr_valid = 1;
                FillAttr(node_path, in.nodeid ? in.nodeid : 1, out.attr);
                rsp.assign(reinterpret_cast<uint8_t*>(&out), reinterpret_cast<uint8_t*>(&out) + sizeof(out));
                return;
            }
            case 9: { // FUSE_MKDIR
                if (body_len <= 8) { write_err(-22); return; }
                std::string name(reinterpret_cast<const char*>(body + 8), strnlen(reinterpret_cast<const char*>(body + 8), body_len - 8));
                if (!IsSafeChildName(name)) { write_err(-22); return; }
                std::wstring child = node_path + L"\\" + Utf8ToWide(name);
                CreateDirectoryW(child.c_str(), nullptr);
                uint64_t ino = InternInode(child);
                FuseEntryOut out{};
                out.hdr = { sizeof(out), 0, in.unique };
                out.nodeid = ino; out.generation = 1;
                FillAttr(child, ino, out.attr);
                rsp.assign(reinterpret_cast<uint8_t*>(&out), reinterpret_cast<uint8_t*>(&out) + sizeof(out));
                return;
            }
            case 14: { // FUSE_OPEN
                HANDLE h = CreateFileW(node_path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                       nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (h == INVALID_HANDLE_VALUE) {
                    h = CreateFileW(node_path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                }
                if (h == INVALID_HANDLE_VALUE) { write_err(-2); return; }
                uint64_t fh = next_fh_++;
                open_files_[fh] = h;
                FuseOpenOut out{ { sizeof(out), 0, in.unique }, fh, 0, 0 };
                rsp.assign(reinterpret_cast<uint8_t*>(&out), reinterpret_cast<uint8_t*>(&out) + sizeof(out));
                return;
            }
            case 35: { // FUSE_CREATE
                if (body_len <= 16) { write_err(-22); return; }
                std::string name(reinterpret_cast<const char*>(body + 16), strnlen(reinterpret_cast<const char*>(body + 16), body_len - 16));
                if (!IsSafeChildName(name)) { write_err(-22); return; }
                std::wstring child = node_path + L"\\" + Utf8ToWide(name);
                HANDLE h = CreateFileW(child.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                       nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (h == INVALID_HANDLE_VALUE) { write_err(-13); return; }
                uint64_t ino = InternInode(child);
                uint64_t fh = next_fh_++;
                open_files_[fh] = h;
                struct { FuseEntryOut e; uint64_t fh; uint32_t oflags, pad; } out{};
                out.e.hdr = { sizeof(out), 0, in.unique };
                out.e.nodeid = ino; out.e.generation = 1;
                FillAttr(child, ino, out.e.attr);
                out.fh = fh;
                rsp.assign(reinterpret_cast<uint8_t*>(&out), reinterpret_cast<uint8_t*>(&out) + sizeof(out));
                return;
            }
            case 15: { // FUSE_READ
                if (body_len < sizeof(FuseReadIn)) { write_err(-22); return; }
                FuseReadIn r{}; std::memcpy(&r, body, sizeof(r));
                auto fit = open_files_.find(r.fh);
                if (fit == open_files_.end()) { write_err(-9); return; }
                uint32_t want = std::min<uint32_t>(r.size, 65536);
                rsp.resize(sizeof(FuseOutHdr) + want, 0);
                OVERLAPPED ov{}; ov.Offset = (DWORD)r.offset; ov.OffsetHigh = (DWORD)(r.offset >> 32);
                DWORD nr = 0;
                ReadFile(fit->second, rsp.data() + sizeof(FuseOutHdr), want, &nr, &ov);
                rsp.resize(sizeof(FuseOutHdr) + nr);
                FuseOutHdr h{ (uint32_t)rsp.size(), 0, in.unique };
                std::memcpy(rsp.data(), &h, sizeof(h));
                return;
            }
            case 16: { // FUSE_WRITE
                if (body_len < sizeof(FuseWriteIn)) { write_err(-22); return; }
                FuseWriteIn w{}; std::memcpy(&w, body, sizeof(w));
                auto fit = open_files_.find(w.fh);
                if (fit == open_files_.end()) { write_err(-9); return; }
                uint32_t avail = (uint32_t)std::min<size_t>(w.size, body_len - sizeof(FuseWriteIn));
                OVERLAPPED ov{}; ov.Offset = (DWORD)w.offset; ov.OffsetHigh = (DWORD)(w.offset >> 32);
                DWORD nw = 0;
                WriteFile(fit->second, body + sizeof(FuseWriteIn), avail, &nw, &ov);
                FuseWriteOut out{ { sizeof(out), 0, in.unique }, nw, 0 };
                rsp.assign(reinterpret_cast<uint8_t*>(&out), reinterpret_cast<uint8_t*>(&out) + sizeof(out));
                return;
            }
            case 18: // FUSE_RELEASE
            case 29: { // FUSE_RELEASEDIR
                if (body_len >= 8) {
                    uint64_t fh = 0; std::memcpy(&fh, body, 8);
                    auto fit = open_files_.find(fh);
                    if (fit != open_files_.end()) { CloseHandle(fit->second); open_files_.erase(fit); }
                }
                write_err(0);
                return;
            }
            case 27: { // FUSE_OPENDIR
                FuseOpenOut out{ { sizeof(out), 0, in.unique }, next_fh_++, 0, 0 };
                rsp.assign(reinterpret_cast<uint8_t*>(&out), reinterpret_cast<uint8_t*>(&out) + sizeof(out));
                return;
            }
            case 28: { // FUSE_READDIR
                if (body_len < sizeof(FuseReadIn)) { write_err(-22); return; }
                FuseReadIn r{}; std::memcpy(&r, body, sizeof(r));
                rsp.assign(sizeof(FuseOutHdr), 0);
                if (r.offset == 0) {
                    WIN32_FIND_DATAW fd{};
                    HANDLE h = FindFirstFileW((node_path + L"\\*").c_str(), &fd);
                    uint64_t idx = 1;
                    if (h != INVALID_HANDLE_VALUE) {
                        do {
                            std::string nm = WideToUtf8(fd.cFileName);
                            size_t rec_sz = (sizeof(FuseDirent) + nm.size() + 7) & ~7ULL;
                            if (rsp.size() + rec_sz > sizeof(FuseOutHdr) + std::min<uint32_t>(r.size, 32768)) break;
                            FuseDirent de{};
                            de.ino = InternInode(node_path + L"\\" + fd.cFileName);
                            de.off = idx++;
                            de.namelen = (uint32_t)nm.size();
                            de.type = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 4 /* DT_DIR */ : 8 /* DT_REG */;
                            size_t pos = rsp.size();
                            rsp.resize(pos + rec_sz, 0);
                            std::memcpy(rsp.data() + pos, &de, sizeof(de));
                            std::memcpy(rsp.data() + pos + sizeof(de), nm.data(), nm.size());
                        } while (FindNextFileW(h, &fd));
                        FindClose(h);
                    }
                }
                FuseOutHdr h{ (uint32_t)rsp.size(), 0, in.unique };
                std::memcpy(rsp.data(), &h, sizeof(h));
                return;
            }
            default:
                write_err(-38 /* -ENOSYS */);
                return;
        }
    }

    std::string tag_;
    std::wstring host_dir_;
    uint64_t next_ino_ = 2;
    uint64_t next_fh_ = 1;
    std::unordered_map<uint64_t, std::wstring> inodes_;
    std::unordered_map<std::wstring, uint64_t> path_to_ino_;
    std::unordered_map<uint64_t, HANDLE> open_files_;
};

// =========================================================================
// VirtIO-Balloon PCI Device (VIRTIO_ID_BALLOON = 5) — Live Host RAM Reclaim
// =========================================================================
class VirtioBalloonDevice final : public VirtioPciDevice {
public:
    VirtioBalloonDevice(GuestMemory& mem, IIrqSink& irq, uint32_t gsi)
        : VirtioPciDevice(5 /* VIRTIO_ID_BALLOON */, mem, irq, gsi) {}

    const char* Name() const override { return "virtio-balloon"; }
    void SetTargetPages(uint32_t pages) { num_pages_ = pages; RaiseInterrupt(); }
    uint32_t ReclaimedPages() const { return actual_pages_; }

protected:
    uint32_t ReadDeviceConfig(uint64_t offset, uint32_t) override {
        if (offset == 0) return num_pages_;
        if (offset == 4) return actual_pages_;
        return 0;
    }
    void WriteDeviceConfig(uint64_t offset, uint32_t, uint32_t val) override {
        if (offset == 4) actual_pages_ = val;
    }

    void OnQueueNotify(uint16_t qidx) override {
        uint16_t head = 0;
        std::vector<DescChainBuf> bufs;
        bool did_work = false;
        while (PopAvailChain(qidx, head, bufs)) {
            if (!bufs.empty() && qidx == 0) {
                uint32_t count = bufs[0].len / 4;
                std::vector<uint32_t> pfns(count);
                if (mem_.Read(bufs[0].addr, pfns.data(), pfns.size() * 4)) {
                    for (uint32_t pfn : pfns) {
                        if (auto* ptr = mem_.HostPtr((uint64_t)pfn << 12, 4096)) {
                            VirtualAlloc(ptr, 4096, MEM_RESET, PAGE_READWRITE);
                        }
                    }
                    actual_pages_ += count;
                }
            } else if (!bufs.empty() && qidx == 1) {
                uint32_t count = bufs[0].len / 4;
                actual_pages_ = (actual_pages_ > count) ? (actual_pages_ - count) : 0;
            }
            PushUsed(qidx, head, 0);
            did_work = true;
        }
        if (did_work) RaiseInterrupt();
    }

private:
    uint32_t num_pages_ = 0;
    uint32_t actual_pages_ = 0;
};

std::shared_ptr<IPciDevice> CreateVirtioFsDevice(GuestMemory& mem, IIrqSink& irq, uint32_t gsi,
                                                 const std::string& tag, const std::wstring& host_dir) {
    return std::make_shared<VirtioFsDevice>(mem, irq, gsi, tag, host_dir);
}
std::shared_ptr<IPciDevice> CreateVirtioBalloonDevice(GuestMemory& mem, IIrqSink& irq, uint32_t gsi) {
    return std::make_shared<VirtioBalloonDevice>(mem, irq, gsi);
}

} // namespace noware::vmm
