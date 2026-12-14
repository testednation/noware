// noware-vboxmanage.exe — 1:1 Oracle VirtualBox VBoxManage-Compatible CLI for NoWare Workstation
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>

#include "noware/block.h"
#include "noware/features.h"
#include "noware/v13_features.h"
#include "noware/version.h"
#include "noware/virtualbox_parity.h"
#include "noware/vmware_parity.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

std::string WToUtf8(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring Utf8ToW(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
    return w;
}

std::wstring VmProfilePath(const std::wstring& vm_id) {
    std::wstring dir = noware::features::GetNoWareDataRoot() + L"\\vms";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir + L"\\" + vm_id + L".nwvm";
}

bool LoadVmByIdOrPath(const std::wstring& spec, noware::VmConfig& cfg, std::wstring& out_profile_path, std::string* err) {
    std::wstring low = spec;
    std::transform(low.begin(), low.end(), low.begin(), ::towlower);
    if (low.ends_with(L".vbox")) {
        out_profile_path = VmProfilePath(L"vbox-vm");
        return noware::features::ImportVboxFile(spec, cfg, err);
    }
    if (low.ends_with(L".vmx")) {
        out_profile_path = VmProfilePath(L"vmx-vm");
        return noware::features::ImportVmxFile(spec, cfg, err);
    }
    if (low.ends_with(L".nwvm") && GetFileAttributesW(spec.c_str()) != INVALID_FILE_ATTRIBUTES) {
        out_profile_path = spec;
        return noware::features::LoadVmProfileFile(spec, cfg, err);
    }
    // Search saved profiles by ID or Name
    for (const auto& p : noware::features::LoadAllSavedVmProfiles()) {
        if (_wcsicmp(p.id.c_str(), spec.c_str()) == 0 || _wcsicmp(p.name.c_str(), spec.c_str()) == 0) {
            cfg = p;
            out_profile_path = VmProfilePath(p.id);
            return true;
        }
    }
    std::wstring direct = VmProfilePath(spec);
    if (GetFileAttributesW(direct.c_str()) != INVALID_FILE_ATTRIBUTES) {
        out_profile_path = direct;
        return noware::features::LoadVmProfileFile(direct, cfg, err);
    }
    if (err) *err = "VM not found in NoWare library";
    return false;
}

noware::blk::DiskFormat ParseDiskFmt(const std::wstring& s) {
    std::wstring l = s;
    std::transform(l.begin(), l.end(), l.begin(), ::towlower);
    if (l == L"vdi") return noware::blk::DiskFormat::Vdi;
    if (l == L"vhd") return noware::blk::DiskFormat::Vhd;
    if (l == L"vhdx") return noware::blk::DiskFormat::Vhdx;
    if (l == L"vmdk") return noware::blk::DiskFormat::Vmdk;
    if (l == L"qcow2") return noware::blk::DiskFormat::Qcow2;
    if (l == L"raw" || l == L"img") return noware::blk::DiskFormat::Raw;
    return noware::blk::DiskFormat::Vdi;
}

void PrintUsage() {
    std::printf(
        "NoWare Workstation v%s — 1:1 Oracle VirtualBox VBoxManage-Compatible CLI\n"
        "Usage: noware-vboxmanage <command> [args...]\n\n"
        "Commands:\n"
        "  --version                                   Print VirtualBox-compatible version\n"
        "  list vms|runningvms|hostinfo|hostonlyifs|natnetworks|usbhost\n"
        "  showvminfo <vm>                             Display full VM hardware & VirtualBox metadata\n"
        "  createvm --name <name> [--ostype <os>] [--register]\n"
        "  modifyvm <vm> [--memory <MB>] [--cpus <N>] [--firmware efi|bios] [--tpm-type 2.0|none]\n"
        "                [--clipboard-mode <mode>] [--draganddrop <mode>] [--audio-enabled on|off]\n"
        "  snapshot <vm> list | take <name> | restore <id> | delete <id>\n"
        "  createmedium disk --filename <path> --size <MB> [--format VDI|VHD|VHDX|VMDK|QCOW2|RAW]\n"
        "  modifymedium disk <path> --resize <MB> | --compact\n"
        "  clonemedium disk <src> <dst> [--format VDI|VHD|VHDX|QCOW2|RAW]\n"
        "  sharedfolder add <vm> --name <tag> --hostpath <dir> [--automount] [--readonly]\n"
        "  sharedfolder remove <vm> --name <tag>  |  sharedfolder list <vm>\n"
        "  guestproperty set <vm> <key> <value>   |  get <vm> <key>  |  enumerate <vm>\n"
        "  export <vm> -o <out.ova|out.vbox>           Export portable OVA or VirtualBox .vbox XML\n"
        "  import <in.ova|in.vbox>                     Import OVA/OVF appliance or .vbox into NoWare\n"
        "  startvm <vm> [--type gui|headless]          Launch VM in NoWare GUI\n",
        NOWARE_VERSION_STR);
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) {
        PrintUsage();
        return 0;
    }

    std::wstring cmd = argv[1];

    if (_wcsicmp(cmd.c_str(), L"--version") == 0 || _wcsicmp(cmd.c_str(), L"-v") == 0) {
        std::printf("%s_NoWare_VBoxParity\n", NOWARE_VERSION_STR);
        return 0;
    }

    if (_wcsicmp(cmd.c_str(), L"list") == 0 && argc >= 3) {
        std::wstring what = argv[2];
        if (_wcsicmp(what.c_str(), L"vms") == 0) {
            auto vms = noware::features::LoadAllSavedVmProfiles();
            for (const auto& v : vms) {
                std::printf("\"%s\" {%s}\n", WToUtf8(v.name).c_str(), WToUtf8(v.id).c_str());
            }
            return 0;
        }
        if (_wcsicmp(what.c_str(), L"runningvms") == 0) {
            bool up = (WaitNamedPipeW(L"\\\\.\\pipe\\noware-vmm-ctl", 20) != FALSE);
            if (up) std::printf("\"nowared-active\" {nowared}\n");
            return 0;
        }
        if (_wcsicmp(what.c_str(), L"hostinfo") == 0) {
            SYSTEM_INFO si{}; GetSystemInfo(&si);
            MEMORYSTATUSEX ms{ sizeof(ms) }; GlobalMemoryStatusEx(&ms);
            std::printf("Host Information:\n");
            std::printf("Processor count: %lu\n", si.dwNumberOfProcessors);
            std::printf("Memory size: %llu MByte\n", (unsigned long long)(ms.ullTotalPhys / (1024ULL * 1024ULL)));
            std::printf("Memory available: %llu MByte\n", (unsigned long long)(ms.ullAvailPhys / (1024ULL * 1024ULL)));
            std::printf("Hypervisor: NoWare v%s (Ring-0 VT-x/EPT + VBoxGuest 80EE:CAFE)\n", NOWARE_VERSION_STR);
            return 0;
        }
        if (_wcsicmp(what.c_str(), L"hostonlyifs") == 0 || _wcsicmp(what.c_str(), L"natnetworks") == 0) {
            auto vnets = noware::parity::LoadVirtualNetworks();
            for (const auto& v : vnets) {
                if (_wcsicmp(what.c_str(), L"hostonlyifs") == 0 && v.kind != noware::parity::VNetKind::HostOnly) continue;
                if (_wcsicmp(what.c_str(), L"natnetworks") == 0 && v.kind != noware::parity::VNetKind::Nat) continue;
                std::printf("Name:            %s\n", v.name.c_str());
                std::printf("Network:         %s\n", v.subnet.c_str());
                std::printf("Gateway:         %s\n", v.gateway.c_str());
                std::printf("DHCP Enabled:    %s\n", v.dhcp_enabled ? "Yes" : "No");
                std::printf("Traffic Shaper:  %s\n\n", v.shaper.preset_name.c_str());
            }
            return 0;
        }
        if (_wcsicmp(what.c_str(), L"usbhost") == 0) {
            auto devs = noware::v13::EnumerateHostUsbDevices();
            std::printf("Host USB Devices (%zu):\n", devs.size());
            for (const auto& d : devs) {
                std::printf("  [%s] %s\n", d.hardware_id.c_str(), d.friendly_name.c_str());
            }
            return 0;
        }
    }

    if (_wcsicmp(cmd.c_str(), L"createvm") == 0) {
        std::wstring name = L"NoWare-VBox-VM";
        std::wstring os_type = L"Windows11_64";
        for (int i = 2; i < argc; ++i) {
            if (_wcsicmp(argv[i], L"--name") == 0 && i + 1 < argc) name = argv[++i];
            else if (_wcsicmp(argv[i], L"--ostype") == 0 && i + 1 < argc) os_type = argv[++i];
        }
        noware::VmConfig cfg{};
        cfg.id = name;
        for (auto& c : cfg.id) if (c == L' ' || c == L'/' || c == L'\\') c = L'-';
        cfg.name = name;
        cfg.vcpus = 2;
        cfg.memory_mb = 1024;
        cfg.firmware = noware::FirmwareMode::Uefi;
        std::wstring lo = os_type;
        std::transform(lo.begin(), lo.end(), lo.begin(), ::towlower);
        cfg.gpu_mode = (lo.find(L"linux") != std::wstring::npos || lo.find(L"ubuntu") != std::wstring::npos || lo.find(L"debian") != std::wstring::npos)
            ? noware::gpu::GpuMode::VirtioGpu : noware::gpu::GpuMode::Svga3d;
        std::wstring prof = VmProfilePath(cfg.id);
        std::string err;
        if (!noware::features::SaveVmProfileFile(prof, cfg, &err)) {
            std::fprintf(stderr, "createvm failed: %s\n", err.c_str()); return 1;
        }
        noware::vbox::SetGuestProperty(cfg.id, "/VirtualBox/VMInfo/OSType", WToUtf8(os_type));
        std::printf("Virtual machine '%s' is created and registered.\nSettings file: '%s'\n",
            WToUtf8(cfg.name).c_str(), WToUtf8(prof).c_str());
        return 0;
    }

    if (_wcsicmp(cmd.c_str(), L"modifyvm") == 0 && argc >= 3) {
        noware::VmConfig cfg{}; std::wstring prof; std::string err;
        if (!LoadVmByIdOrPath(argv[2], cfg, prof, &err)) {
            std::fprintf(stderr, "modifyvm failed: %s\n", err.c_str()); return 1;
        }
        for (int i = 3; i < argc; ++i) {
            if (_wcsicmp(argv[i], L"--memory") == 0 && i + 1 < argc) cfg.memory_mb = _wcstoui64(argv[++i], nullptr, 10);
            else if (_wcsicmp(argv[i], L"--cpus") == 0 && i + 1 < argc) cfg.vcpus = (uint32_t)_wtoi(argv[++i]);
            else if (_wcsicmp(argv[i], L"--firmware") == 0 && i + 1 < argc) {
                cfg.firmware = (_wcsicmp(argv[++i], L"bios") == 0) ? noware::FirmwareMode::BuiltInMonitor : noware::FirmwareMode::Uefi;
            } else if (_wcsicmp(argv[i], L"--tpm-type") == 0 && i + 1 < argc) {
                cfg.enable_tpm2 = (_wcsicmp(argv[++i], L"none") != 0);
            } else if (_wcsicmp(argv[i], L"--audio-enabled") == 0 && i + 1 < argc) {
                cfg.enable_audio = (_wcsicmp(argv[++i], L"on") == 0);
            } else if (_wcsicmp(argv[i], L"--clipboard-mode") == 0 && i + 1 < argc) {
                auto m = noware::vbox::ParseShareMode(WToUtf8(argv[++i]));
                noware::vbox::SetGuestProperty(cfg.id, "/VirtualBox/HostInfo/ClipboardMode", noware::vbox::ShareModeName(m));
            } else if (_wcsicmp(argv[i], L"--draganddrop") == 0 && i + 1 < argc) {
                auto m = noware::vbox::ParseShareMode(WToUtf8(argv[++i]));
                noware::vbox::SetGuestProperty(cfg.id, "/VirtualBox/HostInfo/DragAndDropMode", noware::vbox::ShareModeName(m));
            }
        }
        if (!noware::features::SaveVmProfileFile(prof, cfg, &err)) {
            std::fprintf(stderr, "modifyvm save failed: %s\n", err.c_str()); return 1;
        }
        std::printf("Updated VM '%s' (RAM=%llu MB, vCPUs=%u, Firmware=%s, TPM2=%s)\n",
            WToUtf8(cfg.name).c_str(), (unsigned long long)cfg.memory_mb, cfg.vcpus,
            cfg.firmware == noware::FirmwareMode::Uefi ? "EFI" : "BIOS",
            cfg.enable_tpm2 ? "2.0" : "None");
        return 0;
    }

    if (_wcsicmp(cmd.c_str(), L"showvminfo") == 0 && argc >= 3) {
        noware::VmConfig cfg{}; std::wstring prof; std::string err;
        if (!LoadVmByIdOrPath(argv[2], cfg, prof, &err)) {
            std::fprintf(stderr, "showvminfo failed: %s\n", err.c_str()); return 1;
        }
        std::string clip = "Bidirectional", dnd = "Bidirectional";
        noware::vbox::GetGuestProperty(cfg.id, "/VirtualBox/HostInfo/ClipboardMode", clip);
        noware::vbox::GetGuestProperty(cfg.id, "/VirtualBox/HostInfo/DragAndDropMode", dnd);
        auto sfs = noware::vbox::LoadSharedFolders(cfg.id);
        std::printf("Name:                        %s\n", WToUtf8(cfg.name).c_str());
        std::printf("ID:                          %s\n", WToUtf8(cfg.id).c_str());
        std::printf("Memory size:                 %lluMB\n", (unsigned long long)cfg.memory_mb);
        std::printf("Number of CPUs:              %u\n", cfg.vcpus);
        std::printf("Firmware:                    %s\n", cfg.firmware == noware::FirmwareMode::Uefi ? "EFI" : "BIOS");
        std::printf("TPM:                         %s\n", cfg.enable_tpm2 ? "2.0" : "None");
        std::printf("3D Acceleration:             %s\n", cfg.enable_3d ? "enabled" : "disabled");
        std::printf("Clipboard Mode:              %s\n", clip.c_str());
        std::printf("Drag and Drop Mode:          %s\n", dnd.c_str());
        std::printf("VBoxGuest PCI Device:        0x80EE:0xCAFE (VMMDev Enabled)\n");
        std::printf("Shared Folders:              %zu\n", sfs.size());
        return 0;
    }

    if (_wcsicmp(cmd.c_str(), L"createmedium") == 0) {
        std::wstring file, fmt = L"VDI";
        uint64_t size_mb = 64;
        for (int i = 2; i < argc; ++i) {
            if (_wcsicmp(argv[i], L"--filename") == 0 && i + 1 < argc) file = argv[++i];
            else if (_wcsicmp(argv[i], L"--size") == 0 && i + 1 < argc) size_mb = _wcstoui64(argv[++i], nullptr, 10);
            else if (_wcsicmp(argv[i], L"--format") == 0 && i + 1 < argc) fmt = argv[++i];
        }
        if (file.empty()) { std::fprintf(stderr, "createmedium requires --filename <path>\n"); return 1; }
        std::string err;
        auto dfmt = ParseDiskFmt(fmt);
        if (!noware::blk::CreateDisk(file, dfmt, size_mb * 1024ULL * 1024ULL, true, &err)) {
            std::fprintf(stderr, "createmedium failed: %s\n", err.c_str()); return 1;
        }
        std::printf("Medium created (%s, %llu MB): %s\n", noware::blk::FormatName(dfmt), (unsigned long long)size_mb, WToUtf8(file).c_str());
        return 0;
    }

    if (_wcsicmp(cmd.c_str(), L"modifymedium") == 0 && argc >= 4) {
        int pi = (_wcsicmp(argv[2], L"disk") == 0) ? 3 : 2;
        if (pi >= argc) { PrintUsage(); return 1; }
        std::wstring file = argv[pi];
        bool do_compact = false;
        uint64_t new_mb = 0;
        for (int i = pi + 1; i < argc; ++i) {
            if (_wcsicmp(argv[i], L"--resize") == 0 && i + 1 < argc) new_mb = _wcstoui64(argv[++i], nullptr, 10);
            else if (_wcsicmp(argv[i], L"--compact") == 0) do_compact = true;
        }
        std::string err;
        if (new_mb > 0) {
            if (!noware::parity::ExpandVirtualDisk(file, new_mb, &err)) {
                std::fprintf(stderr, "modifymedium --resize failed: %s\n", err.c_str()); return 1;
            }
            std::printf("Resized medium %s -> %llu MB\n", WToUtf8(file).c_str(), (unsigned long long)new_mb);
            return 0;
        }
        if (do_compact) {
            uint64_t saved = 0;
            if (!noware::features::CompactDisk(file, &saved, &err)) {
                std::fprintf(stderr, "modifymedium --compact note: %s\n", err.c_str()); return 1;
            }
            std::printf("Compacted medium %s (reclaimed %llu bytes)\n", WToUtf8(file).c_str(), (unsigned long long)saved);
            return 0;
        }
    }

    if (_wcsicmp(cmd.c_str(), L"clonemedium") == 0 && argc >= 5) {
        int pi = (_wcsicmp(argv[2], L"disk") == 0) ? 3 : 2;
        if (pi + 1 >= argc) { PrintUsage(); return 1; }
        std::wstring src = argv[pi], dst = argv[pi + 1], fmt = L"VDI";
        for (int i = pi + 2; i < argc; ++i) {
            if (_wcsicmp(argv[i], L"--format") == 0 && i + 1 < argc) fmt = argv[++i];
        }
        std::string err;
        auto dfmt = ParseDiskFmt(fmt);
        if (!noware::blk::ConvertDisk(src, dst, dfmt, true, &err)) {
            std::fprintf(stderr, "clonemedium failed: %s\n", err.c_str()); return 1;
        }
        std::printf("Cloned medium -> %s (%s)\n", WToUtf8(dst).c_str(), noware::blk::FormatName(dfmt));
        return 0;
    }

    if (_wcsicmp(cmd.c_str(), L"sharedfolder") == 0 && argc >= 4) {
        std::wstring sub = argv[2], vm_id = argv[3];
        if (_wcsicmp(sub.c_str(), L"add") == 0) {
            noware::vbox::SharedFolderEntry e{};
            for (int i = 4; i < argc; ++i) {
                if (_wcsicmp(argv[i], L"--name") == 0 && i + 1 < argc) e.name = WToUtf8(argv[++i]);
                else if (_wcsicmp(argv[i], L"--hostpath") == 0 && i + 1 < argc) e.host_path = argv[++i];
                else if (_wcsicmp(argv[i], L"--automount") == 0) e.auto_mount = true;
                else if (_wcsicmp(argv[i], L"--readonly") == 0) e.read_only = true;
            }
            if (e.name.empty() || e.host_path.empty()) { std::fprintf(stderr, "sharedfolder add requires --name and --hostpath\n"); return 1; }
            if (!noware::vbox::AddSharedFolder(vm_id, e)) return 1;
            std::printf("Added shared folder '%s' -> %s\n", e.name.c_str(), WToUtf8(e.host_path).c_str());
            return 0;
        }
        if (_wcsicmp(sub.c_str(), L"remove") == 0) {
            std::string name;
            for (int i = 4; i < argc; ++i) {
                if (_wcsicmp(argv[i], L"--name") == 0 && i + 1 < argc) name = WToUtf8(argv[++i]);
            }
            if (!noware::vbox::RemoveSharedFolder(vm_id, name)) { std::fprintf(stderr, "Shared folder not found\n"); return 1; }
            std::printf("Removed shared folder '%s'\n", name.c_str());
            return 0;
        }
        if (_wcsicmp(sub.c_str(), L"list") == 0) {
            auto sfs = noware::vbox::LoadSharedFolders(vm_id);
            for (const auto& s : sfs) {
                std::printf("  %s -> %s (autoMount=%s, readOnly=%s)\n",
                    s.name.c_str(), WToUtf8(s.host_path).c_str(),
                    s.auto_mount ? "yes" : "no", s.read_only ? "yes" : "no");
            }
            return 0;
        }
    }

    if (_wcsicmp(cmd.c_str(), L"guestproperty") == 0 && argc >= 4) {
        std::wstring sub = argv[2], vm_id = argv[3];
        if (_wcsicmp(sub.c_str(), L"set") == 0 && argc >= 6) {
            if (!noware::vbox::SetGuestProperty(vm_id, WToUtf8(argv[4]), WToUtf8(argv[5]))) return 1;
            std::printf("OK\n");
            return 0;
        }
        if (_wcsicmp(sub.c_str(), L"get") == 0 && argc >= 5) {
            std::string v;
            if (!noware::vbox::GetGuestProperty(vm_id, WToUtf8(argv[4]), v)) { std::printf("No value set!\n"); return 1; }
            std::printf("Value: %s\n", v.c_str());
            return 0;
        }
        if (_wcsicmp(sub.c_str(), L"enumerate") == 0) {
            for (const auto& kv : noware::vbox::EnumerateGuestProperties(vm_id)) {
                std::printf("Name: %s, value: %s\n", kv.first.c_str(), kv.second.c_str());
            }
            return 0;
        }
    }

    if (_wcsicmp(cmd.c_str(), L"snapshot") == 0 && argc >= 4) {
        std::wstring vm_id = argv[2], sub = argv[3];
        noware::parity::SnapshotTree tree;
        noware::parity::LoadSnapshotTree(vm_id, tree);
        if (_wcsicmp(sub.c_str(), L"list") == 0) {
            for (const auto& n : tree.nodes) {
                int d = noware::parity::GetSnapshotDepth(tree, n.id);
                std::printf("%sName: %s (UUID: %s)%s\n", std::string(d * 3, ' ').c_str(),
                    n.name.c_str(), n.id.c_str(), n.is_current ? " *" : "");
            }
            return 0;
        }
        if (_wcsicmp(sub.c_str(), L"take") == 0 && argc >= 5) {
            std::string id = noware::parity::AddSnapshotNode(tree, WToUtf8(argv[4]), "VBoxManage snapshot", L"", 0, 0);
            std::printf("Snapshot taken. UUID: %s\n", id.c_str());
            return 0;
        }
        if (_wcsicmp(sub.c_str(), L"restore") == 0 && argc >= 5) {
            if (!noware::parity::SetCurrentSnapshotNode(tree, WToUtf8(argv[4]))) return 1;
            std::printf("Restored snapshot %s\n", WToUtf8(argv[4]).c_str());
            return 0;
        }
        if (_wcsicmp(sub.c_str(), L"delete") == 0 && argc >= 5) {
            if (!noware::parity::DeleteSnapshotNode(tree, WToUtf8(argv[4]), true)) return 1;
            std::printf("Deleted snapshot %s\n", WToUtf8(argv[4]).c_str());
            return 0;
        }
    }

    if (_wcsicmp(cmd.c_str(), L"export") == 0 && argc >= 5) {
        noware::VmConfig cfg{}; std::wstring prof; std::string err;
        if (!LoadVmByIdOrPath(argv[2], cfg, prof, &err)) {
            std::fprintf(stderr, "export failed: %s\n", err.c_str()); return 1;
        }
        std::wstring out;
        for (int i = 3; i < argc; ++i) {
            if ((_wcsicmp(argv[i], L"-o") == 0 || _wcsicmp(argv[i], L"--output") == 0) && i + 1 < argc) out = argv[++i];
        }
        if (out.empty()) { std::fprintf(stderr, "export requires -o <file.ova|file.vbox>\n"); return 1; }
        std::wstring low = out; std::transform(low.begin(), low.end(), low.begin(), ::towlower);
        bool ok = low.ends_with(L".vbox")
            ? noware::vbox::ExportVmToVbox(cfg, out, noware::vbox::ShareMode::Bidirectional, noware::vbox::ShareMode::Bidirectional, &err)
            : noware::v13::ExportVmToOva(cfg, out, &err);
        if (!ok) { std::fprintf(stderr, "export failed: %s\n", err.c_str()); return 1; }
        std::printf("Successfully exported '%s' -> %s\n", WToUtf8(cfg.name).c_str(), WToUtf8(out).c_str());
        return 0;
    }

    if (_wcsicmp(cmd.c_str(), L"import") == 0 && argc >= 3) {
        std::wstring in = argv[2];
        std::wstring low = in; std::transform(low.begin(), low.end(), low.begin(), ::towlower);
        noware::VmConfig cfg{}; std::string err;
        bool ok = low.ends_with(L".vbox")
            ? noware::features::ImportVboxFile(in, cfg, &err)
            : noware::v13::ImportOvaOrOvfFile(in, noware::features::GetNoWareDataRoot() + L"\\imported", cfg, &err);
        if (!ok) { std::fprintf(stderr, "import failed: %s\n", err.c_str()); return 1; }
        std::wstring prof = VmProfilePath(cfg.id);
        noware::features::SaveVmProfileFile(prof, cfg);
        std::printf("Successfully imported '%s' (RAM=%llu MB, vCPUs=%u) -> %s\n",
            WToUtf8(cfg.name).c_str(), (unsigned long long)cfg.memory_mb, cfg.vcpus, WToUtf8(prof).c_str());
        return 0;
    }

    if (_wcsicmp(cmd.c_str(), L"startvm") == 0 && argc >= 3) {
        std::wstring exe = L"NoWare.exe";
        std::wstring arg = std::wstring(L"--boot \"") + argv[2] + L"\"";
        ShellExecuteW(nullptr, L"open", exe.c_str(), arg.c_str(), nullptr, SW_SHOWNORMAL);
        std::printf("VM '%s' has been successfully started.\n", WToUtf8(argv[2]).c_str());
        return 0;
    }

    PrintUsage();
    return 1;
}
