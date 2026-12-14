#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "noware/features.h"
#include <algorithm>
#include <cstring>

namespace noware::features {

namespace {

uint16_t R16(const uint8_t* p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
uint32_t R32(const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
uint64_t R64(const uint8_t* p) { return (uint64_t)R32(p) | ((uint64_t)R32(p + 4) << 32); }

std::string ProbeFilesystem(blk::IBlockDevice& dev, uint64_t byte_offset) {
    uint8_t buf[2048]{};
    if (!dev.Read(byte_offset, buf, sizeof(buf))) return "Unknown";
    if (std::memcmp(buf + 3, "NTFS    ", 8) == 0) return "NTFS";
    if (std::memcmp(buf + 3, "ReFS", 4) == 0 || std::memcmp(buf, "FSRS", 4) == 0) {
        // ReFS boot sector stores major/minor version at offsets 40..41 (e.g., 3.14 on Server 2025 / 29706!)
        uint8_t maj = buf[40], min = buf[41];
        if (maj >= 1 && maj <= 9) {
            return "Microsoft ReFS " + std::to_string(maj) + "." + std::to_string(min);
        }
        return "Microsoft ReFS";
    }
    if (std::memcmp(buf + 82, "FAT32   ", 8) == 0) return "FAT32";
    if (std::memcmp(buf + 54, "FAT16   ", 8) == 0 || std::memcmp(buf + 54, "FAT12   ", 8) == 0) return "FAT16/12";
    if (std::memcmp(buf + 3, "EXFAT   ", 8) == 0) return "exFAT";
    if (R16(buf + 1024 + 56) == 0xEF53) return "ext4/ext3/ext2";
    // Apple HFS+ / HFSX volume header at +1024 ("H+" or "HX") and APFS container superblock ("NXSB" at +32)
    if ((buf[1024] == 'H' && buf[1025] == '+') || (buf[1024] == 'H' && buf[1025] == 'X')) return "Apple HFS+";
    if (std::memcmp(buf + 32, "NXSB", 4) == 0) return "Apple APFS";
    // Check ISO9660 primary volume descriptor at +32768
    uint8_t iso[8]{};
    if (dev.Read(byte_offset + 32768, iso, sizeof(iso)) && std::memcmp(iso + 1, "CD001", 5) == 0) {
        return "ISO9660";
    }
    return "Raw/Unknown";
}

std::string MbrTypeName(uint8_t t) {
    switch (t) {
        case 0x07: return "NTFS / exFAT / HPFS";
        case 0x0B: case 0x0C: return "FAT32 (LBA)";
        case 0x82: return "Linux Swap";
        case 0x83: return "Linux Filesystem";
        case 0xEE: return "GPT Protective MBR";
        case 0xEF: return "EFI System Partition";
        default:   return "Partition Type 0x" + std::to_string(t);
    }
}

std::string GptTypeName(const uint8_t guid[16]) {
    static const uint8_t kEfiSys[16]  = { 0x28,0x73,0x2A,0xC1, 0x1F,0xF8, 0xD2,0x11, 0xBA,0x4B, 0x00,0xA0,0xC9,0x3E,0xC9,0x3B };
    static const uint8_t kMsRes[16]   = { 0x16,0xE3,0xC9,0xE3, 0x5C,0x0B, 0xB8,0x4D, 0x81,0x7D, 0xF9,0x2D,0xF0,0x02,0x15,0xAE };
    static const uint8_t kMsBasic[16] = { 0xA2,0xA0,0xD0,0xEB, 0xE5,0xB9, 0x33,0x44, 0x87,0xC0, 0x68,0xB6,0xB7,0x26,0x99,0xC7 };
    static const uint8_t kWinRe[16]   = { 0xA4,0xBB,0x94,0xDE, 0xD1,0x06, 0x40,0x4D, 0xA1,0x6A, 0xBF,0xD5,0x01,0x79,0xD6,0xAC };
    static const uint8_t kLinuxFs[16] = { 0xAF,0x3D,0xC6,0x0F, 0x83,0x84, 0x72,0x47, 0x8E,0x79, 0x3D,0x69,0xD8,0x47,0x7D,0xE4 };
    static const uint8_t kAppleHfs[16]= { 0x00,0x53,0x46,0x48, 0x00,0x00, 0xAA,0x11, 0xAA,0x11, 0x00,0x30,0x65,0x43,0xEC,0xAC };
    static const uint8_t kAppleApfs[16]={ 0xEF,0x57,0x34,0x7C, 0x00,0x00, 0xAA,0x11, 0xAA,0x11, 0x00,0x30,0x65,0x43,0xEC,0xAC };
    if (std::memcmp(guid, kEfiSys, 16) == 0)   return "EFI System Partition (ESP)";
    if (std::memcmp(guid, kMsRes, 16) == 0)    return "Microsoft Reserved (MSR)";
    if (std::memcmp(guid, kMsBasic, 16) == 0)  return "Microsoft Basic Data";
    if (std::memcmp(guid, kWinRe, 16) == 0)    return "Windows Recovery (WinRE)";
    if (std::memcmp(guid, kLinuxFs, 16) == 0)  return "Linux Filesystem Data";
    if (std::memcmp(guid, kAppleHfs, 16) == 0) return "Apple HFS+ Volume";
    if (std::memcmp(guid, kAppleApfs, 16) == 0)return "Apple APFS Container";
    return "GPT Partition";
}

} // namespace

bool InspectDisk(const std::wstring& path, DiskInspection& out, std::string* err) {
    out = {};
    auto dev = blk::OpenDisk(path, true, blk::DiskFormat::Auto, err);
    if (!dev) return false;
    out.disk_info = dev->Info();

    uint64_t lss = (out.disk_info.sector_size == 4096) ? 4096ULL : 512ULL;
    uint8_t sec0[512]{}, sec1[512]{};
    if (!dev->Read(0, sec0, 512, err)) return false;
    dev->Read(lss, sec1, 512, nullptr);
    if (std::memcmp(sec1, "EFI PART", 8) != 0 && lss == 512ULL) {
        // Fallback probe at 4096-byte LBA 1 in case disk uses 4Kn GPT inside 512e container
        uint8_t sec4k[512]{};
        if (dev->Read(4096, sec4k, 512, nullptr) && std::memcmp(sec4k, "EFI PART", 8) == 0) {
            std::memcpy(sec1, sec4k, 512);
            lss = 4096ULL;
        }
    }

    // Check GPT signature at LBA 1 ("EFI PART")
    if (std::memcmp(sec1, "EFI PART", 8) == 0) {
        out.table_type = (lss == 4096ULL) ? "GPT (GUID Partition Table, 4Kn)" : "GPT (GUID Partition Table)";
        uint64_t part_lba = R64(sec1 + 72);
        uint32_t num_parts = std::min<uint32_t>(R32(sec1 + 80), 128);
        uint32_t entry_sz  = R32(sec1 + 84);
        if (entry_sz >= 128 && entry_sz <= 512) {
            std::vector<uint8_t> table((size_t)num_parts * entry_sz);
            if (dev->Read(part_lba * lss, table.data(), table.size())) {
                for (uint32_t i = 0; i < num_parts; ++i) {
                    const uint8_t* e = table.data() + (size_t)i * entry_sz;
                    bool empty = true;
                    for (int k = 0; k < 16; ++k) if (e[k] != 0) { empty = false; break; }
                    if (empty) continue;
                    uint64_t first_lba = R64(e + 32);
                    uint64_t last_lba  = R64(e + 40);
                    if (last_lba < first_lba) continue;
                    PartitionInfo pi{};
                    pi.index = (int)out.partitions.size() + 1;
                    pi.scheme = "GPT";
                    pi.type_name = GptTypeName(e);
                    pi.start_lba = first_lba;
                    pi.sector_count = last_lba - first_lba + 1;
                    pi.size_bytes = pi.sector_count * lss;
                    pi.fs_magic = ProbeFilesystem(*dev, first_lba * lss);
                    pi.bootable = (pi.type_name.find("EFI") != std::string::npos);
                    out.partitions.push_back(std::move(pi));
                }
            }
        }
    } else if (sec0[0] == 'E' && sec0[1] == 'R' && sec1[0] == 'P' && sec1[1] == 'M') {
        // Apple Partition Map (APM — common in macOS .dmg images!)
        out.table_type = "Apple Partition Map (APM)";
        uint32_t map_entries = ((uint32_t)sec1[4] << 24) | ((uint32_t)sec1[5] << 16) | ((uint32_t)sec1[6] << 8) | sec1[7];
        if (map_entries > 32) map_entries = 32;
        for (uint32_t i = 0; i < map_entries; ++i) {
            uint8_t pme[512]{};
            if (!dev->Read((uint64_t)(i + 1) * 512ULL, pme, 512)) break;
            if (pme[0] != 'P' || pme[1] != 'M') break;
            uint32_t pstart = ((uint32_t)pme[8] << 24) | ((uint32_t)pme[9] << 16) | ((uint32_t)pme[10] << 8) | pme[11];
            uint32_t pcnt   = ((uint32_t)pme[12] << 24) | ((uint32_t)pme[13] << 16) | ((uint32_t)pme[14] << 8) | pme[15];
            char ptype[33]{};
            std::memcpy(ptype, pme + 48, 32);
            PartitionInfo pi{};
            pi.index = (int)out.partitions.size() + 1;
            pi.scheme = "APM";
            pi.type_name = ptype[0] ? std::string(ptype) : "Apple Partition";
            pi.start_lba = pstart;
            pi.sector_count = pcnt;
            pi.size_bytes = (uint64_t)pcnt * 512ULL;
            pi.fs_magic = ProbeFilesystem(*dev, (uint64_t)pstart * 512ULL);
            out.partitions.push_back(std::move(pi));
        }
    } else if (sec0[510] == 0x55 && sec0[511] == 0xAA) {
        // Check standard MBR partition entries at offset 446
        bool has_mbr_parts = false;
        for (int i = 0; i < 4; ++i) {
            const uint8_t* e = sec0 + 446 + i * 16;
            uint8_t ptype = e[4];
            uint32_t start = R32(e + 8);
            uint32_t cnt   = R32(e + 12);
            if (ptype == 0 || cnt == 0) continue;
            has_mbr_parts = true;
            PartitionInfo pi{};
            pi.index = i + 1;
            pi.scheme = "MBR";
            pi.type_name = MbrTypeName(ptype);
            pi.start_lba = start;
            pi.sector_count = cnt;
            pi.size_bytes = (uint64_t)cnt * 512ULL;
            pi.bootable = (e[0] == 0x80);
            pi.fs_magic = ProbeFilesystem(*dev, (uint64_t)start * 512ULL);
            out.partitions.push_back(std::move(pi));
        }
        out.table_type = has_mbr_parts ? "MBR (Master Boot Record)" : "Superfloppy / Direct Filesystem";
    }

    if (out.partitions.empty()) {
        std::string direct_fs = ProbeFilesystem(*dev, 0);
        if (direct_fs != "Raw/Unknown") {
            out.table_type = "Direct Filesystem (" + direct_fs + ")";
            PartitionInfo pi{};
            pi.index = 1;
            pi.scheme = "RawFS";
            pi.type_name = direct_fs + " Volume";
            pi.fs_magic = direct_fs;
            pi.start_lba = 0;
            pi.sector_count = dev->SizeBytes() / 512ULL;
            pi.size_bytes = dev->SizeBytes();
            out.partitions.push_back(std::move(pi));
        } else if (out.table_type.empty()) {
            out.table_type = "Empty / Uninitialized Disk";
        }
    }

    // Quick sample-based zero-block estimator (samples 64 evenly spaced 64KB blocks for Performance Advisor)
    uint64_t vsize = dev->SizeBytes();
    if (vsize >= 65536) {
        constexpr int kSamples = 64;
        std::vector<uint8_t> sbuf(4096);
        int zero_hits = 0;
        for (int i = 0; i < kSamples; ++i) {
            uint64_t off = (vsize / kSamples) * i;
            if (dev->Read(off, sbuf.data(), sbuf.size())) {
                bool z = true;
                for (uint8_t b : sbuf) if (b != 0) { z = false; break; }
                if (z) zero_hits++;
            }
        }
        out.zero_bytes_estimate = (uint64_t)((double)out.disk_info.actual_size * ((double)zero_hits / kSamples));
    }
    return true;
}

bool CompactDisk(const std::wstring& path, uint64_t* bytes_saved, std::string* err) {
    auto probe = blk::OpenDisk(path, true, blk::DiskFormat::Auto, err);
    if (!probe) return false;
    auto fmt = probe->Info().format;
    uint64_t before = probe->Info().actual_size;
    probe.reset();

    if (fmt == blk::DiskFormat::Iso || fmt == blk::DiskFormat::Raw || fmt == blk::DiskFormat::Dmg) {
        if (err) *err = "RAW/ISO/DMG images cannot be compacted in-place; convert to VHDX/QCOW2 to compact.";
        return false;
    }

    std::wstring tmp_path = path + L".compact.tmp";
    if (!blk::ConvertDisk(path, tmp_path, fmt, true, err)) {
        DeleteFileW(tmp_path.c_str());
        return false;
    }

    WIN32_FILE_ATTRIBUTE_DATA fad{};
    uint64_t after = before;
    if (GetFileAttributesExW(tmp_path.c_str(), GetFileExInfoStandard, &fad)) {
        after = ((uint64_t)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
    }

    if (!MoveFileExW(tmp_path.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp_path.c_str());
        if (err) *err = "Failed to replace disk file after compaction";
        return false;
    }
    if (bytes_saved) *bytes_saved = (before > after) ? (before - after) : 0;
    return true;
}

} // namespace noware::features
