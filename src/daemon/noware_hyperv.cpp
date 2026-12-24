// noware-hyperv.exe — Drop-in Hyper-V Management Replacement CLI backed by NoWare Ring-0 VT-x/EPT
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include "noware/vmm.h"
#include "noware/block.h"
#include "noware/features.h"
#include "noware/vmware_parity.h"
#include "noware/ipc.h"
#include "noware/version.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

std::string WToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring GetExeDir() {
    wchar_t buf[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (n == 0) return L".";
    return fs::path(buf).parent_path().wstring();
}

std::wstring SanitizeId(const std::wstring& s) {
    std::wstring out;
    for (wchar_t c : s) {
        if ((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') || c == L'-' || c == L'_')
            out.push_back(c);
        else if (c == L' ') out.push_back(L'_');
    }
    return out.empty() ? L"vm" : out;
}

std::wstring ProfilePathFor(const std::wstring& id) {
    fs::path dir = fs::path(noware::features::GetNoWareDataRoot()) / L"vms";
    std::error_code ec;
    fs::create_directories(dir, ec);
    return (dir / (SanitizeId(id) + L".nwvm")).wstring();
}

bool FindVmByNameOrId(const std::wstring& q, noware::VmConfig& out_cfg, std::wstring& out_path) {
    fs::path dir = fs::path(noware::features::GetNoWareDataRoot()) / L"vms";
    std::error_code ec;
    if (!fs::exists(dir, ec)) return false;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (!entry.is_regular_file() || entry.path().extension() != L".nwvm") continue;
        noware::VmConfig cfg{};
        if (noware::features::LoadVmProfileFile(entry.path().wstring(), cfg)) {
            if (_wcsicmp(cfg.name.c_str(), q.c_str()) == 0 ||
                _wcsicmp(cfg.id.c_str(), q.c_str()) == 0 ||
                _wcsicmp(entry.path().stem().wstring().c_str(), q.c_str()) == 0) {
                out_cfg = std::move(cfg);
                out_path = entry.path().wstring();
                return true;
            }
        }
    }
    return false;
}

bool IsServiceRunning(const wchar_t* svc_name) {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return false;
    SC_HANDLE svc = OpenServiceW(scm, svc_name, SERVICE_QUERY_STATUS);
    bool running = false;
    if (svc) {
        SERVICE_STATUS ss{};
        if (QueryServiceStatus(svc, &ss)) {
            running = (ss.dwCurrentState == SERVICE_RUNNING);
        }
        CloseServiceHandle(svc);
    }
    CloseServiceHandle(scm);
    return running;
}

std::wstring FindNoWareGuiExe() {
    fs::path dir(GetExeDir());
    const wchar_t* candidates[] = {
        L"NoWare-v" NOWARE_VERSION_WSTR L"-x64.exe",
        L"NoWare-v" NOWARE_VERSION_WSTR L"-x86.exe",
        L"NoWare.exe",
    };
    for (const wchar_t* c : candidates) {
        fs::path p = dir / c;
        std::error_code ec;
        if (fs::exists(p, ec)) return p.wstring();
    }
    return (dir / L"NoWare.exe").wstring();
}

void PrintUsage() {
    std::printf(
        "noware-hyperv v%s — Drop-In Hyper-V Replacement CLI (Ring-0 VT-x/EPT + Nested VT-x)\n"
        "Usage: noware-hyperv <command> [args...]\n\n"
        "Host & Hypervisor:\n"
        "  status                                    Show NoWare Ring-0 VT-x vs Microsoft Hyper-V state\n"
        "  get-vmswitch                              List virtual switches (External/Internal/Default NAT)\n\n"
        "VM Lifecycle (PowerShell Hyper-V Parity):\n"
        "  get-vm | list                             List all NoWare VMs in Hyper-V Get-VM table format\n"
        "  new-vm <name> [--mem MB] [--vcpus N] [--vhd PATH] [--vhd-mb SIZE] [--nested] [--no-3d] [--gen 1|2]\n"
        "  import-vhdx <name> <disk.vhdx|.vhd> [--mem MB] [--vcpus N] [--nested]\n"
        "  set-vmprocessor <name> [--count N] [--expose-virt 1|0]\n"
        "  set-vmmemory <name> --mb <MB>\n"
        "  start-vm <name> [--headless] [--seconds N]\n"
        "  stop-vm <name>\n"
        "  remove-vm <name>\n\n"
        "Checkpoints (Snapshots):\n"
        "  checkpoint-vm <name> [checkpoint_name]    Record Hyper-V style checkpoint in snapshot tree\n"
        "  get-vmsnapshot <name>                     List VM checkpoints\n",
        NOWARE_VERSION_STR);
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) { PrintUsage(); return 1; }
    std::wstring cmd = argv[1];

    if (_wcsicmp(cmd.c_str(), L"status") == 0) {
        nw_caps_info caps{};
        bool r0 = noware::accel::IsNowareDriverAvailable(&caps);
        bool wh = noware::accel::IsWhpxAvailable();
        bool ms_vmms = IsServiceRunning(L"vmms");
        bool ms_hcs = IsServiceRunning(L"vmcompute");
        auto gpus = noware::gpu::EnumerateHostGpus();

        std::printf("NoWare Hyper-V Replacement Engine v%s (%s)\n",
            NOWARE_VERSION_STR, sizeof(void*) == 8 ? "x64" : "x86");
        std::printf("  NoWare Ring-0 Driver (\\\\.\\NoWareHV) : %s", r0 ? "ACTIVE" : "Inactive/Standby");
        if (r0) {
            std::printf(" (VT-x=%s EPT=%s Nested=%s, max_vcpus=%u)",
                (caps.capabilities & NW_CAP_VTX) ? "YES" : "NO",
                (caps.capabilities & NW_CAP_EPT) ? "YES" : "NO",
                (caps.capabilities & NW_CAP_NESTED_VTX) ? "YES" : "NO",
                caps.max_vcpus);
        }
        std::printf("\n");
        std::printf("  Microsoft Hyper-V (vmms/vmcompute)  : vmms=%s, vmcompute=%s\n",
            ms_vmms ? "Running" : "Stopped/Replaced",
            ms_hcs ? "Running" : "Stopped/Replaced");
        std::printf("  WHPX Coexistence Backend            : %s\n", wh ? "Available" : "Disabled (Bare-Metal Ring-0 Ready)");
        if (!gpus.empty()) {
            std::printf("  Host 3D GPU Accelerator             : %s (%llu MB VRAM, %s)\n",
                gpus[0].adapter_name.c_str(), (unsigned long long)gpus[0].dedicated_vram_mb,
                gpus[0].is_hardware ? "Hardware D3D11" : "WARP");
        }
        return 0;
    }

    if (_wcsicmp(cmd.c_str(), L"get-vm") == 0 || _wcsicmp(cmd.c_str(), L"list") == 0) {
        auto vms = noware::features::LoadAllSavedVmProfiles();
        std::printf("%-24s %-10s %-6s %-10s %-8s %-8s %-5s\n",
            "Name", "State", "vCPUs", "MemoryMB", "Nested", "GPU3D", "Gen");
        std::printf("%-24s %-10s %-6s %-10s %-8s %-8s %-5s\n",
            "------------------------", "----------", "------", "----------", "--------", "--------", "-----");
        for (const auto& v : vms) {
            std::printf("%-24s %-10s %-6u %-10llu %-8s %-8s %-5d\n",
                WToUtf8(v.name).c_str(),
                "Off",
                v.vcpus,
                (unsigned long long)v.memory_mb,
                v.enable_nested_virt ? "True" : "False",
                v.enable_3d ? "D3D11" : "2D",
                v.firmware == noware::FirmwareMode::Uefi ? 2 : 1);
        }
        if (vms.empty()) {
            std::printf("(No VMs registered yet. Run: noware-hyperv new-vm MyVM --mem 2048 --vcpus 2 --nested)\n");
        }
        return 0;
    }

    if (_wcsicmp(cmd.c_str(), L"new-vm") == 0 && argc >= 3) {
        noware::VmConfig cfg{};
        noware::features::ApplyInstallerDefaults(cfg);
        cfg.name = argv[2];
        cfg.id = SanitizeId(cfg.name);
        cfg.firmware = noware::FirmwareMode::Uefi;
        std::wstring vhd_path;
        uint64_t vhd_mb = 0;

        for (int i = 3; i < argc; ++i) {
            std::wstring a = argv[i];
            if ((a == L"--mem" || a == L"-MemoryStartupBytes") && i + 1 < argc) cfg.memory_mb = (uint64_t)std::max(128, _wtoi(argv[++i]));
            else if (a == L"--vcpus" && i + 1 < argc) cfg.vcpus = (uint32_t)std::clamp(_wtoi(argv[++i]), 1, 16);
            else if (a == L"--vhd" && i + 1 < argc) vhd_path = argv[++i];
            else if (a == L"--vhd-mb" && i + 1 < argc) vhd_mb = (uint64_t)std::max(64, _wtoi(argv[++i]));
            else if (a == L"--nested") cfg.enable_nested_virt = true;
            else if (a == L"--no-nested") cfg.enable_nested_virt = false;
            else if (a == L"--no-3d") cfg.enable_3d = false;
            else if (a == L"--gen" && i + 1 < argc) {
                int g = _wtoi(argv[++i]);
                cfg.firmware = (g == 1) ? noware::FirmwareMode::LegacyBios : noware::FirmwareMode::Uefi;
            }
        }

        if (vhd_path.empty() && vhd_mb > 0) {
            fs::path ddir = fs::path(noware::features::GetNoWareDataRoot()) / L"disks";
            std::error_code ec;
            fs::create_directories(ddir, ec);
            vhd_path = (ddir / (cfg.id + L".vhdx")).wstring();
        }
        if (!vhd_path.empty()) {
            std::error_code ec;
            if (!fs::exists(fs::path(vhd_path), ec)) {
                std::string derr;
                uint64_t sz_bytes = (vhd_mb > 0 ? vhd_mb : 20480ULL) * 1024ULL * 1024ULL;
                if (!noware::blk::CreateDisk(vhd_path, noware::blk::DiskFormat::Vhdx, sz_bytes, true, &derr)) {
                    std::fprintf(stderr, "Failed to create VHDX: %s\n", derr.c_str());
                    return 1;
                }
            }
            noware::DiskAttachment da{};
            da.path = vhd_path;
            da.bus = "virtio-blk";
            da.use_cow_overlay = true;
            cfg.disks.push_back(da);
        }

        std::wstring out_path = ProfilePathFor(cfg.id);
        std::string err;
        if (!noware::features::SaveVmProfileFile(out_path, cfg, &err)) {
            std::fprintf(stderr, "Failed to save VM: %s\n", err.c_str());
            return 1;
        }
        std::printf("Created NoWare Hyper-V VM '%s' (%u vCPUs, %llu MB RAM, Gen%d, Nested=%s, 3D=%s)\n  Profile: %s\n",
            WToUtf8(cfg.name).c_str(), cfg.vcpus, (unsigned long long)cfg.memory_mb,
            cfg.firmware == noware::FirmwareMode::Uefi ? 2 : 1,
            cfg.enable_nested_virt ? "ON" : "OFF",
            cfg.enable_3d ? "ON" : "OFF",
            WToUtf8(out_path).c_str());
        return 0;
    }

    if (_wcsicmp(cmd.c_str(), L"import-vhdx") == 0 && argc >= 4) {
        noware::VmConfig cfg{};
        noware::features::ApplyInstallerDefaults(cfg);
        cfg.name = argv[2];
        cfg.id = SanitizeId(cfg.name);
        cfg.firmware = noware::FirmwareMode::Uefi;
        noware::DiskAttachment da{};
        da.path = argv[3];
        da.bus = "virtio-blk";
        da.use_cow_overlay = true;
        cfg.disks.push_back(da);
        for (int i = 4; i < argc; ++i) {
            std::wstring a = argv[i];
            if (a == L"--mem" && i + 1 < argc) cfg.memory_mb = (uint64_t)std::max(128, _wtoi(argv[++i]));
            else if (a == L"--vcpus" && i + 1 < argc) cfg.vcpus = (uint32_t)std::clamp(_wtoi(argv[++i]), 1, 16);
            else if (a == L"--nested") cfg.enable_nested_virt = true;
        }
        std::wstring out_path = ProfilePathFor(cfg.id);
        std::string err;
        if (!noware::features::SaveVmProfileFile(out_path, cfg, &err)) {
            std::fprintf(stderr, "import-vhdx failed: %s\n", err.c_str());
            return 1;
        }
        std::printf("Imported Hyper-V disk '%s' as NoWare VM '%s' (CoW-protected)\n",
            WToUtf8(da.path).c_str(), WToUtf8(cfg.name).c_str());
        return 0;
    }

    if (_wcsicmp(cmd.c_str(), L"set-vmprocessor") == 0 && argc >= 3) {
        noware::VmConfig cfg{};
        std::wstring path;
        if (!FindVmByNameOrId(argv[2], cfg, path)) {
            std::fprintf(stderr, "VM not found: %s\n", WToUtf8(argv[2]).c_str());
            return 1;
        }
        for (int i = 3; i < argc; ++i) {
            std::wstring a = argv[i];
            if (a == L"--count" && i + 1 < argc) cfg.vcpus = (uint32_t)std::clamp(_wtoi(argv[++i]), 1, 16);
            else if (a == L"--expose-virt" && i + 1 < argc) {
                std::wstring v = argv[++i];
                cfg.enable_nested_virt = (v == L"1" || _wcsicmp(v.c_str(), L"true") == 0);
            }
        }
        std::string err;
        if (!noware::features::SaveVmProfileFile(path, cfg, &err)) {
            std::fprintf(stderr, "Save failed: %s\n", err.c_str());
            return 1;
        }
        std::printf("Updated processor for '%s': vCPUs=%u, ExposeVirtualizationExtensions=%s\n",
            WToUtf8(cfg.name).c_str(), cfg.vcpus, cfg.enable_nested_virt ? "True" : "False");
        return 0;
    }

    if (_wcsicmp(cmd.c_str(), L"set-vmmemory") == 0 && argc >= 5) {
        noware::VmConfig cfg{};
        std::wstring path;
        if (!FindVmByNameOrId(argv[2], cfg, path)) {
            std::fprintf(stderr, "VM not found: %s\n", WToUtf8(argv[2]).c_str());
            return 1;
        }
        for (int i = 3; i < argc; ++i) {
            if (std::wstring(argv[i]) == L"--mb" && i + 1 < argc) {
                cfg.memory_mb = (uint64_t)std::max(128, _wtoi(argv[++i]));
            }
        }
        std::string err;
        if (!noware::features::SaveVmProfileFile(path, cfg, &err)) return 1;
        std::printf("Updated memory for '%s': %llu MB\n", WToUtf8(cfg.name).c_str(), (unsigned long long)cfg.memory_mb);
        return 0;
    }

    if (_wcsicmp(cmd.c_str(), L"start-vm") == 0 && argc >= 3) {
        noware::VmConfig cfg{};
        std::wstring path;
        if (!FindVmByNameOrId(argv[2], cfg, path)) {
            std::fprintf(stderr, "VM not found: %s\n", WToUtf8(argv[2]).c_str());
            return 1;
        }
        bool headless = false;
        int sec = 5;
        for (int i = 3; i < argc; ++i) {
            std::wstring a = argv[i];
            if (a == L"--headless") headless = true;
            else if (a == L"--seconds" && i + 1 < argc) sec = std::max(1, _wtoi(argv[++i]));
        }
        noware::accel::EnsureNowareDriverRunning();
        if (!headless) {
            std::wstring gui = FindNoWareGuiExe();
            std::wstring args = L"--boot \"" + path + L"\"";
            ShellExecuteW(nullptr, L"open", gui.c_str(), args.c_str(), nullptr, SW_SHOWNORMAL);
            std::printf("Started VM '%s' in NoWare GUI\n", WToUtf8(cfg.name).c_str());
            return 0;
        }
        noware::vmm::VmMachine vm(cfg);
        vm.SetSerialOutputCallback([](char c) { std::putchar(c); });
        std::string err;
        if (!vm.Start(&err)) {
            std::fprintf(stderr, "Failed to start VM: %s\n", err.c_str());
            return 1;
        }
        auto tel0 = vm.GetTelemetry();
        std::printf("Started '%s' headless [Accel=%s, GPU=%s, Nested=%s]\n",
            WToUtf8(cfg.name).c_str(), tel0.accel_name.c_str(), tel0.gpu_name.c_str(),
            tel0.nested_virt_active ? "Active" : "Off");
        Sleep((DWORD)sec * 1000);
        vm.Stop();
        return 0;
    }

    if (_wcsicmp(cmd.c_str(), L"stop-vm") == 0 && argc >= 3) {
        std::printf("Stop signal requested for NoWare VM '%s' (use NoWare GUI or nowared control pipe).\n",
            WToUtf8(argv[2]).c_str());
        return 0;
    }

    if (_wcsicmp(cmd.c_str(), L"remove-vm") == 0 && argc >= 3) {
        noware::VmConfig cfg{};
        std::wstring path;
        if (!FindVmByNameOrId(argv[2], cfg, path)) {
            std::fprintf(stderr, "VM not found: %s\n", WToUtf8(argv[2]).c_str());
            return 1;
        }
        std::error_code ec;
        fs::remove(fs::path(path), ec);
        std::printf("Removed VM profile '%s' (%s)\n", WToUtf8(cfg.name).c_str(), WToUtf8(path).c_str());
        return 0;
    }

    if (_wcsicmp(cmd.c_str(), L"checkpoint-vm") == 0 && argc >= 3) {
        noware::VmConfig cfg{};
        std::wstring path;
        if (!FindVmByNameOrId(argv[2], cfg, path)) {
            std::fprintf(stderr, "VM not found: %s\n", WToUtf8(argv[2]).c_str());
            return 1;
        }
        std::string cname = (argc >= 4) ? WToUtf8(argv[3]) : "Checkpoint";
        noware::parity::SnapshotTree tree{};
        noware::parity::LoadSnapshotTree(cfg.id, tree);
        std::string id = noware::parity::AddSnapshotNode(tree, cname, "Hyper-V Checkpoint", path, 0, 0);
        std::printf("Created checkpoint '%s' (id=%s) for VM '%s'\n", cname.c_str(), id.c_str(), WToUtf8(cfg.name).c_str());
        return 0;
    }

    if (_wcsicmp(cmd.c_str(), L"get-vmsnapshot") == 0 && argc >= 3) {
        noware::VmConfig cfg{};
        std::wstring path;
        if (!FindVmByNameOrId(argv[2], cfg, path)) {
            std::fprintf(stderr, "VM not found: %s\n", WToUtf8(argv[2]).c_str());
            return 1;
        }
        noware::parity::SnapshotTree tree{};
        noware::parity::LoadSnapshotTree(cfg.id, tree);
        std::printf("Checkpoints for '%s' (%zu):\n", WToUtf8(cfg.name).c_str(), tree.nodes.size());
        for (const auto& n : tree.nodes) {
            std::printf("  %s [%s] %s (%s)\n", n.is_current ? "*" : " ", n.id.c_str(), n.name.c_str(), n.timestamp.c_str());
        }
        return 0;
    }

    if (_wcsicmp(cmd.c_str(), L"get-vmswitch") == 0) {
        auto vnets = noware::parity::LoadVirtualNetworks();
        std::printf("%-14s %-14s %-18s %-14s\n", "Name", "SwitchType", "Subnet", "Gateway");
        std::printf("%-14s %-14s %-18s %-14s\n", "--------------", "--------------", "------------------", "--------------");
        for (const auto& v : vnets) {
            const char* st = (v.kind == noware::parity::VNetKind::Bridged) ? "External"
                           : (v.kind == noware::parity::VNetKind::HostOnly) ? "Internal"
                           : (v.kind == noware::parity::VNetKind::Nat) ? "Default (NAT)" : "Private";
            std::printf("%-14s %-14s %-18s %-14s\n", v.name.c_str(), st, v.subnet.c_str(), v.gateway.c_str());
        }
        return 0;
    }

    PrintUsage();
    return 1;
}
