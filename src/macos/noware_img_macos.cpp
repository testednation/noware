// Native macOS Universal Disk Utility CLI (RAW / ISO / Apple DMG / VHD / VHDX / VMDK / QCOW2 / VDI)
#include "noware/block.h"
#include "noware/shared_bridge.h"
#include "noware/version.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

static std::wstring ToWide(const char* s) {
    std::wstring w;
    while (s && *s) w.push_back((wchar_t)(unsigned char)*s++);
    return w;
}

static uint64_t ParseSize(const char* s) {
    char* end = nullptr;
    uint64_t val = std::strtoull(s, &end, 10);
    if (end && *end) {
        if (*end == 'k' || *end == 'K') val *= 1024ULL;
        else if (*end == 'm' || *end == 'M') val *= 1024ULL * 1024ULL;
        else if (*end == 'g' || *end == 'G') val *= 1024ULL * 1024ULL * 1024ULL;
    }
    return val;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("noware-img v%s (macOS Universal Disk Engine)\n"
                    "Usage:\n"
                    "  noware-img info <path>\n"
                    "  noware-img create <raw|vhd|vhdx|vmdk|qcow2|vdi> <size> <out_path> [--fixed]\n"
                    "  noware-img convert <src> <raw|vhd|vhdx|vmdk|qcow2|vdi> <dst_path> [--fixed]\n"
                    "  noware-img mkdmg <src_folder> <out.dmg>\n", NOWARE_VERSION_STR);
        return 1;
    }
    std::string cmd = argv[1], err;
    if (cmd == "info" && argc >= 3) {
        auto d = noware::blk::OpenDisk(ToWide(argv[2]), true, noware::blk::DiskFormat::Auto, &err);
        if (!d) { std::fprintf(stderr, "Error: %s\n", err.c_str()); return 1; }
        const auto& info = d->Info();
        std::printf("Path         : %s\nFormat       : %s (%s)\nVirtual Size : %llu bytes (%.2f MB)\nActual Size  : %llu bytes (%.2f MB)\nDynamic      : %s\n",
            argv[2], noware::blk::FormatName(info.format), info.subtype.c_str(),
            (unsigned long long)info.virtual_size, (double)info.virtual_size / (1024.0 * 1024.0),
            (unsigned long long)info.actual_size, (double)info.actual_size / (1024.0 * 1024.0),
            info.is_dynamic ? "yes" : "no");
        return 0;
    }
    if (cmd == "create" && argc >= 5) {
        auto fmt = noware::blk::ParseFormat(argv[2]);
        bool dyn = !(argc >= 6 && std::strcmp(argv[5], "--fixed") == 0);
        if (!noware::blk::CreateDisk(ToWide(argv[4]), fmt, ParseSize(argv[3]), dyn, &err)) {
            std::fprintf(stderr, "Create failed: %s\n", err.c_str()); return 1;
        }
        std::printf("Created %s disk: %s\n", noware::blk::FormatName(fmt), argv[4]);
        return 0;
    }
    if (cmd == "convert" && argc >= 5) {
        auto fmt = noware::blk::ParseFormat(argv[3]);
        bool dyn = !(argc >= 6 && std::strcmp(argv[5], "--fixed") == 0);
        if (!noware::blk::ConvertDisk(ToWide(argv[2]), ToWide(argv[4]), fmt, dyn, &err)) {
            std::fprintf(stderr, "Convert failed: %s\n", err.c_str()); return 1;
        }
        std::printf("Converted %s -> %s (%s)\n", argv[2], argv[4], noware::blk::FormatName(fmt));
        return 0;
    }
    if (cmd == "mkdmg" && argc >= 4) {
        uint32_t cnt = 0;
        if (!noware::share::BuildMacOsDmgShareImage(ToWide(argv[3]), ToWide(argv[2]), {}, L"", 36, &cnt, &err)) {
            std::fprintf(stderr, "mkdmg failed: %s\n", err.c_str()); return 1;
        }
        std::printf("Built macOS UDIF .dmg (%u items): %s\n", cnt, argv[3]);
        return 0;
    }
    std::fprintf(stderr, "Unknown command: %s\n", cmd.c_str());
    return 1;
}
