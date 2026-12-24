#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "noware/vmm.h"
#include "noware/features.h"
#include <cstdio>
#include <cstring>
#include <ctime>
#include <vector>

namespace noware::vmm {

namespace {

constexpr uint64_t kSnapMagic = 0x3150414E53574EULL; // "NWSNAP1\0"

#pragma pack(push, 1)
struct SnapHeader {
    uint64_t magic;
    uint32_t version;
    uint32_t vcpu_count;
    uint64_t ram_size;
    uint32_t nonzero_pages;
    uint32_t reserved;
    nw_regs  bsp_regs;
    nw_sregs bsp_sregs;
};
#pragma pack(pop)

bool IsZeroPage(const uint8_t* p) {
    const uint64_t* q = reinterpret_cast<const uint64_t*>(p);
    for (int i = 0; i < 512; ++i) {
        if (q[i] != 0) return false;
    }
    return true;
}

} // namespace

// Sparse Page-Level Live VM State Snapshot (saves only non-zero 4KB pages + full vCPU regs/sregs!)
bool SaveVmSnapshotFile(
    const std::wstring& path,
    const GuestMemory& mem,
    accel::IVcpu& bsp,
    uint32_t vcpu_count,
    uint64_t* out_file_bytes,
    std::string* err)
{
    SnapHeader hdr{};
    hdr.magic = kSnapMagic;
    hdr.version = 1;
    hdr.vcpu_count = vcpu_count;
    hdr.ram_size = mem.Size();
    if (!bsp.GetRegs(hdr.bsp_regs, err) || !bsp.GetSregs(hdr.bsp_sregs, err)) return false;

    uint64_t total_pages = mem.Size() / 4096ULL;
    std::vector<uint32_t> dirty_indices;
    dirty_indices.reserve(4096);
    for (uint64_t i = 0; i < total_pages; ++i) {
        if (!IsZeroPage(mem.Base() + i * 4096ULL)) {
            dirty_indices.push_back((uint32_t)i);
        }
    }
    hdr.nonzero_pages = (uint32_t)dirty_indices.size();

    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (err) *err = "Cannot create .nwsnap snapshot file";
        return false;
    }

    DWORD nw = 0;
    bool ok = WriteFile(h, &hdr, sizeof(hdr), &nw, nullptr) && nw == sizeof(hdr);
    for (uint32_t idx : dirty_indices) {
        if (!ok) break;
        ok = WriteFile(h, &idx, sizeof(idx), &nw, nullptr) && nw == sizeof(idx);
        if (ok) {
            ok = WriteFile(h, mem.Base() + (uint64_t)idx * 4096ULL, 4096, &nw, nullptr) && nw == 4096;
        }
    }
    LARGE_INTEGER fsz{};
    GetFileSizeEx(h, &fsz);
    CloseHandle(h);
    if (out_file_bytes) *out_file_bytes = (uint64_t)fsz.QuadPart;
    return ok;
}

bool RestoreVmSnapshotFile(
    const std::wstring& path,
    GuestMemory& mem,
    accel::IVcpu& bsp,
    std::string* err)
{
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (err) *err = "Cannot open .nwsnap snapshot file";
        return false;
    }

    SnapHeader hdr{};
    DWORD nr = 0;
    bool ok = ReadFile(h, &hdr, sizeof(hdr), &nr, nullptr) && nr == sizeof(hdr);
    if (!ok || hdr.magic != kSnapMagic) {
        CloseHandle(h);
        if (err) *err = "Invalid .nwsnap file magic";
        return false;
    }
    if (hdr.ram_size > mem.Size() || hdr.nonzero_pages > mem.Size() / 4096ULL) {
        CloseHandle(h);
        if (err) *err = "Snapshot RAM size or page count exceeds current VM memory";
        return false;
    }

    // Zero guest RAM and restore all sparse non-zero pages in one pass
    std::memset(mem.Base(), 0, (size_t)mem.Size());
    std::vector<uint8_t> page(4096);
    for (uint32_t i = 0; i < hdr.nonzero_pages; ++i) {
        uint32_t idx = 0;
        if (!ReadFile(h, &idx, sizeof(idx), &nr, nullptr) || nr != sizeof(idx)) { ok = false; break; }
        if (!ReadFile(h, page.data(), 4096, &nr, nullptr) || nr != 4096) { ok = false; break; }
        if ((uint64_t)idx * 4096ULL + 4096ULL <= mem.Size()) {
            std::memcpy(mem.Base() + (uint64_t)idx * 4096ULL, page.data(), 4096);
        }
    }
    CloseHandle(h);
    if (!ok) {
        if (err) *err = "Truncated .nwsnap file";
        return false;
    }
    if (!bsp.SetSregs(hdr.bsp_sregs, err)) return false;
    return bsp.SetRegs(hdr.bsp_regs, err);
}

} // namespace noware::vmm
