#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include "noware/vmm.h"
#include "noware/features.h"
#include "noware/v13_features.h"
#include "noware/vmware_parity.h"
#include "noware/version.h"

#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static std::string WToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

static void PrintUsage() {
    std::printf(
        "noware-vmrun v%s — VMware Workstation 1:1 Compatible CLI\n"
        "Usage: noware-vmrun [-T ws|noware] <command> [args...]\n\n"
        "VM Power & Lifecycle:\n"
        "  list                                      List saved NoWare VMs (.nwvm)\n"
        "  start <path.vmx|path.nwvm|path.iso> [gui|nogui]  Launch VM in GUI or headless\n"
        "  captureScreen <iso|vm> <out.bmp> [sec]    Boot & capture live framebuffer BMP\n\n"
        "Snapshots (Hierarchical Tree):\n"
        "  listSnapshots <vm_id>                     Display branching snapshot tree\n"
        "  snapshot <vm_id> <name>                   Record snapshot node in VM tree\n"
        "  revertToSnapshot <vm_id> <snap_id>        Switch active snapshot pointer\n"
        "  deleteSnapshot <vm_id> <snap_id>          Delete & consolidate snapshot node\n\n"
        "Cloning, VMX Export & Encryption:\n"
        "  clone <src.nwvm|src.vmx> <dest_dir> <full|linked> [name]\n"
        "  exportVmx <src.nwvm> <out.vmx>            Export VMware Workstation 17.x .vmx\n"
        "  encrypt <in_file> <out.nwenc> <password>  AES-256-GCM + PBKDF2-SHA256 encrypt\n"
        "  decrypt <in.nwenc> <out_file> <password>  AES-256-GCM authenticate & decrypt\n\n"
        "Host-Guest Transfer, Disks, VNet & GuestInfo Variables:\n"
        "  copyFileFromHostToGuest <vm_id> <host_path>\n"
        "  copyFileFromGuestToHost <vm_id> <host_dest_dir>\n"
        "  expandDisk <disk_path> <new_size_mb>      Expand RAW/Fixed VHD capacity\n"
        "  vnet list                                 Show VMnet0/VMnet1/VMnet8 & shaper\n"
        "  writeVariable <vm_id> <key> <value>       Write VMware-style guestinfo var\n"
        "  readVariable <vm_id> <key>                Read VMware-style guestinfo var\n",
        NOWARE_VERSION_STR);
}

static bool LoadVmAny(const std::wstring& path, noware::VmConfig& cfg, std::string* err) {
    std::wstring low = path;
    for (auto& c : low) c = (wchar_t)towlower(c);
    if (low.ends_with(L".vmx")) return noware::features::ImportVmxFile(path, cfg, err);
    if (low.ends_with(L".vbox")) return noware::features::ImportVboxFile(path, cfg, err);
    if (low.ends_with(L".nwvm")) return noware::features::LoadVmProfileFile(path, cfg, err);
    if (low.ends_with(L".iso")) {
        cfg.name = fs::path(path).stem().wstring();
        cfg.id = cfg.name;
        noware::features::DetectOsFromIso(path, cfg);
        return true;
    }
    if (err) *err = "Unsupported VM descriptor (use .nwvm, .vmx, .vbox, or .iso)";
    return false;
}

int wmain(int argc, wchar_t** argv) {
    int argi = 1;
    // Accept optional VMware-compatible `-T ws` / `-T noware` prefix
    if (argi + 1 < argc && _wcsicmp(argv[argi], L"-T") == 0) argi += 2;
    if (argi >= argc) { PrintUsage(); return 1; }

    std::wstring cmd = argv[argi++];

    if (_wcsicmp(cmd.c_str(), L"list") == 0) {
        auto vms = noware::features::LoadAllSavedVmProfiles();
        std::printf("Total saved VMs: %zu\n", vms.size());
        for (const auto& v : vms) {
            std::printf("  [%s] %s (%llu MB RAM, %u vCPUs, %s)\n",
                WToUtf8(v.id).c_str(), WToUtf8(v.name).c_str(),
                (unsigned long long)v.memory_mb, v.vcpus,
                v.firmware == noware::FirmwareMode::Uefi ? "UEFI-GUI" : "BIOS/3D");
        }
        return 0;
    }

    if (_wcsicmp(cmd.c_str(), L"start") == 0 && argi < argc) {
        std::wstring target = argv[argi++];
        bool nogui = (argi < argc && _wcsicmp(argv[argi], L"nogui") == 0);
        if (!nogui) {
            std::wstring exe = L"C:\\Users\\Administrator\\Documents\\NoWare\\build\\NoWare.exe";
            std::wstring args = L"--boot \"" + target + L"\"";
            ShellExecuteW(nullptr, L"open", exe.c_str(), args.c_str(), nullptr, SW_SHOWNORMAL);
            std::printf("Launched NoWare GUI for %s\n", WToUtf8(target).c_str());
            return 0;
        }
        noware::VmConfig cfg{}; std::string err;
        if (!LoadVmAny(target, cfg, &err)) { std::fprintf(stderr, "Error: %s\n", err.c_str()); return 1; }
        noware::vmm::VmMachine vm(cfg);
        vm.SetSerialOutputCallback([](char ch) { std::putchar(ch); });
        if (!vm.Start(&err)) { std::fprintf(stderr, "Start failed: %s\n", err.c_str()); return 1; }
        Sleep(5000);
        vm.Stop();
        return 0;
    }

    if (_wcsicmp(cmd.c_str(), L"listSnapshots") == 0 && argi < argc) {
        noware::parity::SnapshotTree tree{};
        noware::parity::LoadSnapshotTree(argv[argi], tree);
        std::printf("Total snapshots: %zu\n", tree.nodes.size());
        for (const auto& n : tree.nodes) {
            int d = noware::parity::GetSnapshotDepth(tree, n.id);
            for (int i = 0; i < d; ++i) std::printf("  ");
            std::printf("%s%s [%s] (%s)\n", n.is_current ? "* " : "  ",
                n.name.c_str(), n.id.c_str(), n.timestamp.c_str());
        }
        return 0;
    }

    if (_wcsicmp(cmd.c_str(), L"snapshot") == 0 && argi + 1 < argc) {
        noware::parity::SnapshotTree tree{};
        noware::parity::LoadSnapshotTree(argv[argi], tree);
        std::string id = noware::parity::AddSnapshotNode(tree, WToUtf8(argv[argi + 1]), "Created via noware-vmrun", L"", 0, 0);
        std::printf("Created snapshot node: %s\n", id.c_str());
        return 0;
    }

    if (_wcsicmp(cmd.c_str(), L"revertToSnapshot") == 0 && argi + 1 < argc) {
        noware::parity::SnapshotTree tree{};
        noware::parity::LoadSnapshotTree(argv[argi], tree);
        if (!noware::parity::SetCurrentSnapshotNode(tree, WToUtf8(argv[argi + 1]))) {
            std::fprintf(stderr, "Snapshot not found\n"); return 1;
        }
        std::printf("Reverted active snapshot to %s\n", WToUtf8(argv[argi + 1]).c_str());
        return 0;
    }

    if (_wcsicmp(cmd.c_str(), L"deleteSnapshot") == 0 && argi + 1 < argc) {
        noware::parity::SnapshotTree tree{};
        noware::parity::LoadSnapshotTree(argv[argi], tree);
        if (!noware::parity::DeleteSnapshotNode(tree, WToUtf8(argv[argi + 1]))) {
            std::fprintf(stderr, "Snapshot not found\n"); return 1;
        }
        std::printf("Deleted & consolidated snapshot %s\n", WToUtf8(argv[argi + 1]).c_str());
        return 0;
    }

    if (_wcsicmp(cmd.c_str(), L"clone") == 0 && argi + 2 < argc) {
        noware::VmConfig src{}, dst{}; std::string err;
        if (!LoadVmAny(argv[argi], src, &err)) { std::fprintf(stderr, "Load failed: %s\n", err.c_str()); return 1; }
        std::wstring dest_dir = argv[argi + 1];
        std::wstring mode = argv[argi + 2];
        std::wstring cname = (argi + 3 < argc) ? argv[argi + 3] : (src.name + L" Clone");
        bool ok = (_wcsicmp(mode.c_str(), L"linked") == 0)
            ? noware::v13::CreateLinkedCloneVm(src, cname, dest_dir, dst, &err)
            : noware::parity::CreateFullCloneVm(src, cname, dest_dir, dst, &err);
        if (!ok) { std::fprintf(stderr, "Clone failed: %s\n", err.c_str()); return 1; }
        std::printf("Created %s clone '%s' in %s\n", WToUtf8(mode).c_str(), WToUtf8(dst.name).c_str(), WToUtf8(dst.vm_dir).c_str());
        return 0;
    }

    if (_wcsicmp(cmd.c_str(), L"exportVmx") == 0 && argi + 1 < argc) {
        noware::VmConfig cfg{}; std::string err;
        if (!LoadVmAny(argv[argi], cfg, &err)) { std::fprintf(stderr, "Load failed: %s\n", err.c_str()); return 1; }
        if (!noware::parity::ExportVmToVmx(cfg, argv[argi + 1], &err)) { std::fprintf(stderr, "Export failed: %s\n", err.c_str()); return 1; }
        std::printf("Exported VMware Workstation 17.x .vmx -> %s\n", WToUtf8(argv[argi + 1]).c_str());
        return 0;
    }

    if (_wcsicmp(cmd.c_str(), L"encrypt") == 0 && argi + 2 < argc) {
        std::string err;
        if (!noware::parity::EncryptFileAes256Gcm(argv[argi], argv[argi + 1], WToUtf8(argv[argi + 2]), &err)) {
            std::fprintf(stderr, "Encrypt failed: %s\n", err.c_str()); return 1;
        }
        std::printf("Encrypted (AES-256-GCM + PBKDF2-SHA256) -> %s\n", WToUtf8(argv[argi + 1]).c_str());
        return 0;
    }

    if (_wcsicmp(cmd.c_str(), L"decrypt") == 0 && argi + 2 < argc) {
        std::string err;
        if (!noware::parity::DecryptFileAes256Gcm(argv[argi], argv[argi + 1], WToUtf8(argv[argi + 2]), &err)) {
            std::fprintf(stderr, "Decrypt failed: %s\n", err.c_str()); return 1;
        }
        std::printf("Decrypted cleanly -> %s\n", WToUtf8(argv[argi + 1]).c_str());
        return 0;
    }

    if (_wcsicmp(cmd.c_str(), L"expandDisk") == 0 && argi + 1 < argc) {
        std::string err;
        uint64_t mb = _wcstoui64(argv[argi + 1], nullptr, 10);
        if (!noware::parity::ExpandVirtualDisk(argv[argi], mb, &err)) {
            std::fprintf(stderr, "Expand failed: %s\n", err.c_str()); return 1;
        }
        std::printf("Expanded virtual disk to %llu MB\n", (unsigned long long)mb);
        return 0;
    }

    if (_wcsicmp(cmd.c_str(), L"vnet") == 0) {
        auto vnets = noware::parity::LoadVirtualNetworks();
        std::printf("NoWare Virtual Network Editor Switches (%zu):\n", vnets.size());
        for (const auto& v : vnets) {
            const char* k = v.kind == noware::parity::VNetKind::Bridged ? "Bridged" :
                            v.kind == noware::parity::VNetKind::HostOnly ? "Host-Only" :
                            v.kind == noware::parity::VNetKind::Nat ? "NAT" : "LAN Segment";
            std::printf("  %-8s | %-11s | Subnet=%-16s | GW=%-13s | DHCP=%s | Shaper=%s\n",
                v.name.c_str(), k, v.subnet.c_str(), v.gateway.c_str(),
                v.dhcp_enabled ? "ON" : "OFF", v.shaper.preset_name.c_str());
        }
        return 0;
    }

    if (_wcsicmp(cmd.c_str(), L"copyFileFromHostToGuest") == 0 && argi + 1 < argc) {
        uint64_t files = 0, bytes = 0; std::string err;
        if (!noware::features::TransferToVmShare(argv[argi], argv[argi + 1], &files, &bytes, &err)) {
            std::fprintf(stderr, "Transfer failed: %s\n", err.c_str()); return 1;
        }
        std::printf("Copied %llu file(s) (%llu bytes) to guest VirtIO-FS share\n",
            (unsigned long long)files, (unsigned long long)bytes);
        return 0;
    }

    if (_wcsicmp(cmd.c_str(), L"copyFileFromGuestToHost") == 0 && argi + 1 < argc) {
        std::wstring shareDir = noware::features::GetVmShareDir(argv[argi]);
        if (argi + 2 < argc) {
            std::wstring src = shareDir + L"\\" + argv[argi + 1];
            if (!CopyFileW(src.c_str(), argv[argi + 2], FALSE)) {
                std::fprintf(stderr, "Export failed (error %lu)\n", GetLastError()); return 1;
            }
            std::wprintf(L"Exported guest file %ls -> %ls\n", src.c_str(), argv[argi + 2]);
            return 0;
        }
        auto items = noware::features::ListVmShareItems(argv[argi]);
        CreateDirectoryW(argv[argi + 1], nullptr);
        uint64_t copied = 0;
        for (const auto& it : items) {
            if (!it.is_directory) {
                std::wstring dst = std::wstring(argv[argi + 1]) + L"\\" + it.name;
                if (CopyFileW(it.full_path.c_str(), dst.c_str(), FALSE)) ++copied;
            }
        }
        std::printf("Exported %llu file(s) from guest VirtIO-FS share\n", (unsigned long long)copied);
        return 0;
    }

    if (_wcsicmp(cmd.c_str(), L"writeVariable") == 0 && argi + 2 < argc) {
        if (!noware::parity::WriteVmVariable(argv[argi], WToUtf8(argv[argi + 1]), WToUtf8(argv[argi + 2]))) return 1;
        std::printf("OK\n");
        return 0;
    }

    if (_wcsicmp(cmd.c_str(), L"readVariable") == 0 && argi + 1 < argc) {
        std::string val;
        if (!noware::parity::ReadVmVariable(argv[argi], WToUtf8(argv[argi + 1]), val)) {
            std::fprintf(stderr, "Variable not found\n"); return 1;
        }
        std::printf("%s\n", val.c_str());
        return 0;
    }

    PrintUsage();
    return 1;
}
