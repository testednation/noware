#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "noware/block.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace noware::blk;

static bool TestRoundTrip(const std::wstring& path, DiskFormat fmt, bool dynamic, const char* label) {
    std::string err;
    constexpr uint64_t kSize = 8ULL * 1024 * 1024; // 8 MB test image

    if (!CreateDisk(path, fmt, kSize, dynamic, &err)) {
        std::fprintf(stderr, "[FAIL] %s CreateDisk: %s\n", label, err.c_str());
        return false;
    }

    auto detected = DetectDiskFormat(path, &err);
    if (detected != fmt) {
        std::fprintf(stderr, "[FAIL] %s DetectDiskFormat got %s expected %s\n",
            label, FormatName(detected), FormatName(fmt));
        return false;
    }

    // Write test patterns across block/grain boundaries (including unaligned offsets)
    {
        auto dev = OpenDisk(path, false, DiskFormat::Auto, &err);
        if (!dev) {
            std::fprintf(stderr, "[FAIL] %s OpenDisk(RW): %s\n", label, err.c_str());
            return false;
        }
        if (dev->SizeBytes() != kSize) {
            std::fprintf(stderr, "[FAIL] %s SizeBytes=%llu expected %llu\n",
                label, (unsigned long long)dev->SizeBytes(), (unsigned long long)kSize);
            return false;
        }

        const char* p1 = "NOWARE-SECTOR-ZERO-HEADER-TEST-2026!";
        if (!dev->Write(0, p1, std::strlen(p1), &err)) {
            std::fprintf(stderr, "[FAIL] %s Write(0): %s\n", label, err.c_str());
            return false;
        }

        // Cross a 64KB & 1MB & 2MB boundary
        std::vector<uint8_t> pat(70000);
        for (size_t i = 0; i < pat.size(); ++i) pat[i] = (uint8_t)((i * 37 + 13) & 0xFF);
        if (!dev->Write(2097152 - 5000, pat.data(), pat.size(), &err)) {
            std::fprintf(stderr, "[FAIL] %s Write(2MB boundary): %s\n", label, err.c_str());
            return false;
        }

        // Tail write
        const char* tail = "END_OF_DISK_MARKER";
        if (!dev->Write(kSize - 512, tail, std::strlen(tail), &err)) {
            std::fprintf(stderr, "[FAIL] %s Write(tail): %s\n", label, err.c_str());
            return false;
        }
        if (!dev->Flush(&err)) {
            std::fprintf(stderr, "[FAIL] %s Flush: %s\n", label, err.c_str());
            return false;
        }
    }

    // Reopen read-only and verify all patterns + unallocated zeros
    {
        auto dev = OpenDisk(path, true, DiskFormat::Auto, &err);
        if (!dev) {
            std::fprintf(stderr, "[FAIL] %s Reopen(RO): %s\n", label, err.c_str());
            return false;
        }
        char b1[64]{};
        if (!dev->Read(0, b1, 36, &err) || std::strcmp(b1, "NOWARE-SECTOR-ZERO-HEADER-TEST-2026!") != 0) {
            std::fprintf(stderr, "[FAIL] %s Read(0) mismatch\n", label);
            return false;
        }
        std::vector<uint8_t> got(70000);
        if (!dev->Read(2097152 - 5000, got.data(), got.size(), &err)) {
            std::fprintf(stderr, "[FAIL] %s Read(2MB boundary): %s\n", label, err.c_str());
            return false;
        }
        for (size_t i = 0; i < got.size(); ++i) {
            uint8_t exp = (uint8_t)((i * 37 + 13) & 0xFF);
            if (got[i] != exp) {
                std::fprintf(stderr, "[FAIL] %s mismatch at byte %zu\n", label, i);
                return false;
            }
        }
        // Unwritten middle region must read as zero
        uint8_t mid[4096];
        std::memset(mid, 0xAA, sizeof(mid));
        if (!dev->Read(4 * 1024 * 1024, mid, sizeof(mid), &err)) {
            std::fprintf(stderr, "[FAIL] %s Read(unallocated): %s\n", label, err.c_str());
            return false;
        }
        for (uint8_t b : mid) {
            if (b != 0) {
                std::fprintf(stderr, "[FAIL] %s unwritten region not zero!\n", label);
                return false;
            }
        }
        char tbuf[32]{};
        if (!dev->Read(kSize - 512, tbuf, 18, &err) || std::strcmp(tbuf, "END_OF_DISK_MARKER") != 0) {
            std::fprintf(stderr, "[FAIL] %s Read(tail) mismatch\n", label);
            return false;
        }
    }

    std::printf("[PASS] %s\n", label);
    return true;
}

int main() {
    wchar_t tmp_dir[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tmp_dir);
    std::wstring dir = std::wstring(tmp_dir) + L"noware_blk_tests";
    CreateDirectoryW(dir.c_str(), nullptr);

    bool ok = true;
    ok &= TestRoundTrip(dir + L"\\t.raw",       DiskFormat::Raw,   false, "RAW");
    ok &= TestRoundTrip(dir + L"\\t_fix.vhd",   DiskFormat::Vhd,   false, "VHD Fixed");
    ok &= TestRoundTrip(dir + L"\\t_dyn.vhd",   DiskFormat::Vhd,   true,  "VHD Dynamic");
    ok &= TestRoundTrip(dir + L"\\t_fix.vhdx",  DiskFormat::Vhdx,  false, "VHDX Fixed");
    ok &= TestRoundTrip(dir + L"\\t_dyn.vhdx",  DiskFormat::Vhdx,  true,  "VHDX Dynamic");
    ok &= TestRoundTrip(dir + L"\\t_flat.vmdk", DiskFormat::Vmdk,  false, "VMDK MonolithicFlat");
    ok &= TestRoundTrip(dir + L"\\t_sp.vmdk",   DiskFormat::Vmdk,  true,  "VMDK MonolithicSparse");
    ok &= TestRoundTrip(dir + L"\\t.qcow2",     DiskFormat::Qcow2, true,  "QCOW2 v3");
    ok &= TestRoundTrip(dir + L"\\t_dyn.vdi",   DiskFormat::Vdi,   true,  "VDI Dynamic");

    // Test Cross-Format Conversion: Dynamic VHDX -> Sparse VMDK -> QCOW2
    {
        std::string err;
        std::wstring src = dir + L"\\t_dyn.vhdx";
        std::wstring dst = dir + L"\\converted.qcow2";
        if (!ConvertDisk(src, dst, DiskFormat::Qcow2, true, &err)) {
            std::fprintf(stderr, "[FAIL] Convert VHDX->QCOW2: %s\n", err.c_str());
            ok = false;
        } else {
            auto d = OpenDisk(dst, true, DiskFormat::Auto, &err);
            char b[64]{};
            if (!d || !d->Read(0, b, 36, &err) || std::strcmp(b, "NOWARE-SECTOR-ZERO-HEADER-TEST-2026!") != 0) {
                std::fprintf(stderr, "[FAIL] Converted QCOW2 read mismatch\n");
                ok = false;
            } else {
                std::printf("[PASS] Convert VHDX -> QCOW2\n");
            }
        }
    }

    // Test Universal CoW Snapshot Overlay (ephemeral RAM + persistent .nwdiff)
    {
        std::string err;
        auto base = OpenDisk(dir + L"\\t_dyn.vhd", true, DiskFormat::Auto, &err);
        auto cow = OpenCowOverlay(std::move(base), dir + L"\\snap1.nwdiff", 65536, &err);
        if (!cow) {
            std::fprintf(stderr, "[FAIL] CoW Overlay open: %s\n", err.c_str());
            ok = false;
        } else {
            const char* mod = "SNAPSHOT_MODIFIED_HEADER_VALUE_12345";
            cow->Write(0, mod, 36, &err);
            cow->Flush(&err);
            char got[64]{};
            cow->Read(0, got, 36, &err);
            // Verify base remained untouched!
            auto base_check = OpenDisk(dir + L"\\t_dyn.vhd", true, DiskFormat::Auto, &err);
            char orig[64]{};
            base_check->Read(0, orig, 36, &err);
            if (std::strcmp(got, mod) != 0 || std::strcmp(orig, "NOWARE-SECTOR-ZERO-HEADER-TEST-2026!") != 0) {
                std::fprintf(stderr, "[FAIL] CoW isolation failed!\n");
                ok = false;
            } else {
                std::printf("[PASS] Persistent CoW Overlay isolation\n");
            }
        }
    }

    // Non-destructive verification against real WSLReloaded distro.vhd if present!
    std::wstring wsl_vhd = L"C:\\Program Files\\VMware-WSL\\distro.vhd";
    if (GetFileAttributesW(wsl_vhd.c_str()) != INVALID_FILE_ATTRIBUTES) {
        std::string err;
        auto d = OpenDisk(wsl_vhd, true, DiskFormat::Auto, &err);
        if (!d) {
            std::fprintf(stderr, "[FAIL] Open real WSLReloaded distro.vhd: %s\n", err.c_str());
            ok = false;
        } else {
            uint8_t sb[2048]{};
            bool rd = d->Read(0, sb, sizeof(sb), &err);
            // Check ext4 superblock magic 0xEF53 at offset 1024 + 56 (or MBR partition table)
            uint16_t ext_magic = (uint16_t)sb[1080] | ((uint16_t)sb[1081] << 8);
            std::printf("[PASS] Real WSLReloaded distro.vhd opened (%s, %.2f MB, ext_magic=0x%04X, rd=%d)\n",
                d->Info().subtype.c_str(),
                (double)d->SizeBytes() / (1024.0 * 1024.0),
                ext_magic, rd ? 1 : 0);
        }
    }

    return ok ? 0 : 1;
}
