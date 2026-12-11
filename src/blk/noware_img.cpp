#include "noware/block.h"
#include "noware/features.h"
#include "noware/v13_features.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

static uint64_t ParseSize(const wchar_t* s) {
    wchar_t* end = nullptr;
    uint64_t val = _wcstoui64(s, &end, 10);
    if (end && *end) {
        switch (*end) {
            case L'k': case L'K': val *= 1024ULL; break;
            case L'm': case L'M': val *= 1024ULL * 1024ULL; break;
            case L'g': case L'G': val *= 1024ULL * 1024ULL * 1024ULL; break;
            case L't': case L'T': val *= 1024ULL * 1024ULL * 1024ULL * 1024ULL; break;
            default: break;
        }
    }
    return val;
}

static std::string Narrow(const wchar_t* w) {
    std::string s;
    while (w && *w) s.push_back((char)*w++);
    return s;
}

static void PrintUsage() {
    std::printf(
        "noware-img v1.3.0 — NoWare Universal Virtual Disk Utility (RAW/ISO/DMG/APFS/VHD/VHDX/VMDK/QCOW2/VDI)\n"
        "Usage:\n"
        "  noware-img info <path>\n"
        "  noware-img inspect <path>                       (MBR/GPT/APM partitions + APFS/HFS+/ext4/NTFS/FAT/ISO)\n"
        "  noware-img ls <path>                            (List files inside APFS/ISO-9660/ext4/FAT without booting)\n"
        "  noware-img extract <image> <file> <out_path>    (Extract a file directly from APFS/ISO/ext4/FAT image)\n"
        "  noware-img mkiso <src_folder> <out.iso> [label] (Pack host folder into ISO-9660 disc image)\n"
        "  noware-img mkcloudinit <out.iso> [user] [pass]  (Create cloud-init cidata.iso)\n"
        "  noware-img mkunattend <out.iso> [user] [pass]   (Create Windows autounattend.xml ISO)\n"
        "  noware-img compact <path>                       (Reclaim zero space in sparse disks)\n"
        "  noware-img create <format> <size(e.g. 16G|512M)> <path> [--fixed]\n"
        "  noware-img convert <src> <dst_format> <dst_path> [--fixed]\n");
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) {
        PrintUsage();
        return 1;
    }
    std::wstring cmd = argv[1];
    std::string err;

    if (cmd == L"info" && argc >= 3) {
        auto d = noware::blk::OpenDisk(argv[2], true, noware::blk::DiskFormat::Auto, &err);
        if (!d) {
            std::fprintf(stderr, "Error opening disk: %s\n", err.c_str());
            return 1;
        }
        const auto& info = d->Info();
        std::printf("Path         : %ls\n", info.path.c_str());
        std::printf("Format       : %s (%s)\n", noware::blk::FormatName(info.format), info.subtype.c_str());
        std::printf("Virtual Size : %llu bytes (%.2f MB)\n",
            (unsigned long long)info.virtual_size, (double)info.virtual_size / (1024.0 * 1024.0));
        std::printf("Actual Size  : %llu bytes (%.2f MB)\n",
            (unsigned long long)info.actual_size, (double)info.actual_size / (1024.0 * 1024.0));
        std::printf("Sector Size  : %u bytes\n", info.sector_size);
        if (info.block_size) std::printf("Block/Grain  : %u bytes\n", info.block_size);
        std::printf("Dynamic      : %s\n", info.is_dynamic ? "yes" : "no");
        if (!info.backing_file.empty()) std::printf("Backing File : %ls\n", info.backing_file.c_str());
        return 0;
    }

    if (cmd == L"inspect" && argc >= 3) {
        noware::features::DiskInspection ins{};
        if (!noware::features::InspectDisk(argv[2], ins, &err)) {
            std::fprintf(stderr, "InspectDisk failed: %s\n", err.c_str());
            return 1;
        }
        std::printf("Disk Format  : %s (%s)\n", noware::blk::FormatName(ins.disk_info.format), ins.disk_info.subtype.c_str());
        std::printf("Table Type   : %s\n", ins.table_type.c_str());
        std::printf("Reclaimable  : ~%.2f MB\n", (double)ins.zero_bytes_estimate / (1024.0 * 1024.0));
        std::printf("Partitions (%zu):\n", ins.partitions.size());
        for (const auto& p : ins.partitions) {
            std::printf("  #%d [%s] %-26s | FS=%-14s | LBA=%llu | %.2f MB%s\n",
                p.index, p.scheme.c_str(), p.type_name.c_str(), p.fs_magic.c_str(),
                (unsigned long long)p.start_lba, (double)p.size_bytes / (1024.0 * 1024.0),
                p.bootable ? " [BOOT]" : "");
        }
        return 0;
    }

    if (cmd == L"ls" && argc >= 3) {
        std::string fsType;
        std::vector<noware::v13::FsEntry> entries;
        if (!noware::v13::ListImageFiles(argv[2], fsType, entries, &err)) {
            std::fprintf(stderr, "ls failed: %s\n", err.c_str());
            return 1;
        }
        std::printf("Filesystem : %s (%zu entries)\n", fsType.c_str(), entries.size());
        for (const auto& e : entries) {
            std::printf("  %s %-36s %10llu bytes\n", e.is_directory ? "[DIR] " : "[FILE]",
                        e.full_path.c_str(), (unsigned long long)e.size_bytes);
        }
        return 0;
    }

    if (cmd == L"extract" && argc >= 5) {
        if (!noware::v13::ExtractImageFile(argv[2], Narrow(argv[3]), argv[4], &err)) {
            std::fprintf(stderr, "extract failed: %s\n", err.c_str());
            return 1;
        }
        std::printf("Extracted '%ls' from %ls -> %ls\n", argv[3], argv[2], argv[4]);
        return 0;
    }

    if (cmd == L"mkiso" && argc >= 4) {
        std::string lbl = (argc >= 5) ? Narrow(argv[4]) : "NOWARE_DATA";
        if (!noware::v13::BuildIso9660FromFolder(argv[2], argv[3], lbl, &err)) {
            std::fprintf(stderr, "mkiso failed: %s\n", err.c_str());
            return 1;
        }
        std::printf("Built ISO-9660 image -> %ls (label=%s)\n", argv[3], lbl.c_str());
        return 0;
    }

    if (cmd == L"mkcloudinit" && argc >= 3) {
        std::string u = (argc >= 4) ? Narrow(argv[3]) : "noware";
        std::string p = (argc >= 5) ? Narrow(argv[4]) : "noware";
        if (!noware::v13::BuildCloudInitSeedIso(argv[2], "noware-vm", u, p, "", &err)) {
            std::fprintf(stderr, "mkcloudinit failed: %s\n", err.c_str());
            return 1;
        }
        std::printf("Created cloud-init CIDATA ISO -> %ls (user=%s)\n", argv[2], u.c_str());
        return 0;
    }

    if (cmd == L"mkunattend" && argc >= 3) {
        std::string u = (argc >= 4) ? Narrow(argv[3]) : "Admin";
        std::string p = (argc >= 5) ? Narrow(argv[4]) : "noware";
        if (!noware::v13::BuildWindowsUnattendIso(argv[2], "NOWARE-PC", u, p, true, &err)) {
            std::fprintf(stderr, "mkunattend failed: %s\n", err.c_str());
            return 1;
        }
        std::printf("Created Windows autounattend.xml ISO -> %ls (user=%s)\n", argv[2], u.c_str());
        return 0;
    }

    if (cmd == L"compact" && argc >= 3) {
        uint64_t saved = 0;
        if (!noware::features::CompactDisk(argv[2], &saved, &err)) {
            std::fprintf(stderr, "CompactDisk failed: %s\n", err.c_str());
            return 1;
        }
        std::printf("Compacted %ls (saved %.2f MB)\n", argv[2], (double)saved / (1024.0 * 1024.0));
        return 0;
    }

    if (cmd == L"create" && argc >= 5) {
        auto fmt = noware::blk::ParseFormatName(Narrow(argv[2]));
        uint64_t sz = ParseSize(argv[3]);
        bool dyn = true;
        for (int i = 5; i < argc; ++i) {
            if (wcscmp(argv[i], L"--fixed") == 0) dyn = false;
        }
        if (!noware::blk::CreateDisk(argv[4], fmt, sz, dyn, &err)) {
            std::fprintf(stderr, "CreateDisk failed: %s\n", err.c_str());
            return 1;
        }
        std::printf("Created %s (%s, %llu bytes) -> %ls\n",
            noware::blk::FormatName(fmt), dyn ? "dynamic" : "fixed", (unsigned long long)sz, argv[4]);
        return 0;
    }

    if (cmd == L"convert" && argc >= 5) {
        auto fmt = noware::blk::ParseFormatName(Narrow(argv[3]));
        bool dyn = true;
        for (int i = 5; i < argc; ++i) {
            if (wcscmp(argv[i], L"--fixed") == 0) dyn = false;
        }
        if (!noware::blk::ConvertDisk(argv[2], argv[4], fmt, dyn, &err)) {
            std::fprintf(stderr, "ConvertDisk failed: %s\n", err.c_str());
            return 1;
        }
        std::printf("Converted %ls -> %ls (%s)\n", argv[2], argv[4], noware::blk::FormatName(fmt));
        return 0;
    }

    PrintUsage();
    return 1;
}
