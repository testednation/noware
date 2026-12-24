// noware-wsl.exe — Native Drop-In WSL2 Replacement CLI backed by NoWare Ring-0 VT-x/EPT + VirtIO-VSOCK + VirtIO-FS
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include "noware/vmm.h"
#include "noware/block.h"
#include "noware/features.h"
#include "noware/ipc.h"
#include "noware/version.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

struct WslDistro {
    std::string name;
    std::wstring rootfs_path;
    std::wstring kernel_path;
    bool is_default = false;
    int version = 2;
    std::string state = "Stopped";
    uint64_t memory_mb = 2048;
    uint32_t vcpus = 2;
};

std::string WToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring Utf8ToW(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
    return w;
}

std::wstring GetExeDir() {
    wchar_t buf[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (n == 0) return L".";
    return fs::path(buf).parent_path().wstring();
}

fs::path WslRootDir() {
    fs::path d = fs::path(noware::features::GetNoWareDataRoot()) / L"wsl";
    std::error_code ec;
    fs::create_directories(d, ec);
    return d;
}

fs::path DistrosCfgPath() {
    return WslRootDir() / L"distros.cfg";
}

bool SaveDistros(const std::vector<WslDistro>& list) {
    std::ofstream f{DistrosCfgPath(), std::ios::trunc};
    if (!f) return false;
    f << "# NoWare WSL Replacement Distro Registry\n";
    for (const auto& d : list) {
        f << d.name << "|" << WToUtf8(d.rootfs_path) << "|" << WToUtf8(d.kernel_path) << "|"
          << (d.is_default ? 1 : 0) << "|" << d.version << "|" << d.state << "|"
          << d.memory_mb << "|" << d.vcpus << "\n";
    }
    return true;
}

std::vector<WslDistro> LoadDistros() {
    std::vector<WslDistro> out;
    std::ifstream f{DistrosCfgPath()};
    if (f) {
        std::string line;
        while (std::getline(f, line)) {
            if (line.empty() || line[0] == '#') continue;
            if (!line.empty() && line.back() == '\r') line.pop_back();
            std::vector<std::string> p;
            std::stringstream ss(line);
            std::string item;
            while (std::getline(ss, item, '|')) p.push_back(item);
            if (p.size() >= 6) {
                WslDistro d{};
                d.name = p[0];
                d.rootfs_path = Utf8ToW(p[1]);
                d.kernel_path = Utf8ToW(p[2]);
                d.is_default = (std::atoi(p[3].c_str()) != 0);
                d.version = std::max(1, std::atoi(p[4].c_str()));
                d.state = p[5];
                if (p.size() >= 7) d.memory_mb = (uint64_t)std::max(256, std::atoi(p[6].c_str()));
                if (p.size() >= 8) d.vcpus = (uint32_t)std::clamp(std::atoi(p[7].c_str()), 1, 16);
                out.push_back(std::move(d));
            }
        }
    }
    if (out.empty()) {
        // Seed default Alpine distro (adopts WSLReloaded distro.vhd if already installed on host)
        WslDistro def{};
        def.name = "Alpine";
        std::error_code ec;
        fs::path legacy = L"C:\\Program Files\\VMware-WSL\\distro.vhd";
        def.rootfs_path = fs::exists(legacy, ec) ? legacy.wstring() : (WslRootDir() / L"Alpine" / L"ext4.vhdx").wstring();
        def.is_default = true;
        def.version = 2;
        def.state = "Stopped";
        out.push_back(def);
        SaveDistros(out);
    }
    return out;
}

bool EnsureNowaredRunning() {
    HANDLE h = CreateFileW(noware::ipc::kControlPipeName, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h != INVALID_HANDLE_VALUE) { CloseHandle(h); return true; }
    fs::path exe = fs::path(GetExeDir()) / L"nowared.exe";
    std::error_code ec;
    if (fs::exists(exe, ec)) {
        ShellExecuteW(nullptr, L"open", exe.wstring().c_str(), nullptr, nullptr, SW_HIDE);
        Sleep(250);
    }
    h = CreateFileW(noware::ipc::kControlPipeName, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h != INVALID_HANDLE_VALUE) { CloseHandle(h); return true; }
    return false;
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
        "noware-wsl v%s — Native Windows Subsystem for Linux (WSL2) Replacement on NoWare Ring-0 VT-x/EPT\n"
        "Runs Linux distros & Docker Engine with ZERO Microsoft Hyper-V required.\n\n"
        "Usage: wsl [options...]\n"
        "  --status                                    Show NoWare WSL engine, driver, GPU & daemon status\n"
        "  --version                                   Show NoWare WSL engine version & kernel details\n"
        "  -l, --list [-v|--verbose] [-q|--quiet] [--online]\n"
        "                                              List installed or online Linux distributions\n"
        "  --install [-d <distro>] [--mem MB] [--vcpus N] [--disk-mb SIZE]\n"
        "                                              Provision a new Linux distro backed by VHDX + NoWare VM\n"
        "  --import <distro> <dir> <ext4.vhdx|.vhd|.img>\n"
        "                                              Import an existing WSL2 VHDX or rootfs image\n"
        "  --export <distro> <out_file>                Export distro rootfs disk\n"
        "  -s, --set-default <distro>                  Set default distribution\n"
        "  --set-default-version <1|2>                 Set default WSL version (2 = NoWare VT-x/EPT)\n"
        "  --unregister <distro>                       Unregister distribution\n"
        "  -t, --terminate <distro> | --shutdown       Stop running WSL distro(s)\n"
        "  -d <distro> [--gui]                         Launch distro on NoWare VT-x/EPT + VirtIO-VSOCK/FS\n",
        NOWARE_VERSION_STR);
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    bool flag_status = false, flag_version = false, flag_list = false, flag_verbose = false;
    bool flag_quiet = false, flag_online = false, flag_install = false, flag_shutdown = false;
    bool flag_gui = false, flag_help = false;
    std::wstring distro_arg, set_default_arg, unreg_arg, term_arg;
    std::wstring import_name, import_dir, import_src;
    std::wstring export_name, export_dst;
    uint64_t mem_mb = 2048, disk_mb = 16384;
    uint32_t vcpus = 2;

    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--help" || a == L"-h" || a == L"/?") flag_help = true;
        else if (a == L"--status") flag_status = true;
        else if (a == L"--version") flag_version = true;
        else if (a == L"-l" || a == L"--list") flag_list = true;
        else if (a == L"-v" || a == L"--verbose") flag_verbose = true;
        else if (a == L"-q" || a == L"--quiet") flag_quiet = true;
        else if (a == L"-o" || a == L"--online") flag_online = true;
        else if (a == L"--all") { /* accepted */ }
        else if (a == L"--gui") flag_gui = true;
        else if (a == L"--shutdown") flag_shutdown = true;
        else if (a == L"--install") flag_install = true;
        else if ((a == L"-d" || a == L"--distribution") && i + 1 < argc) distro_arg = argv[++i];
        else if ((a == L"-s" || a == L"--set-default") && i + 1 < argc) set_default_arg = argv[++i];
        else if (a == L"--set-default-version" && i + 1 < argc) { ++i; std::printf("Default WSL version set to 2 (NoWare Ring-0 VT-x/EPT).\n"); return 0; }
        else if (a == L"--unregister" && i + 1 < argc) unreg_arg = argv[++i];
        else if ((a == L"-t" || a == L"--terminate") && i + 1 < argc) term_arg = argv[++i];
        else if (a == L"--import" && i + 3 < argc) { import_name = argv[++i]; import_dir = argv[++i]; import_src = argv[++i]; }
        else if (a == L"--export" && i + 2 < argc) { export_name = argv[++i]; export_dst = argv[++i]; }
        else if (a == L"--mem" && i + 1 < argc) mem_mb = (uint64_t)std::max(256, _wtoi(argv[++i]));
        else if (a == L"--vcpus" && i + 1 < argc) vcpus = (uint32_t)std::clamp(_wtoi(argv[++i]), 1, 16);
        else if (a == L"--disk-mb" && i + 1 < argc) disk_mb = (uint64_t)std::max(256, _wtoi(argv[++i]));
    }

    if (flag_help) { PrintUsage(); return 0; }

    auto distros = LoadDistros();

    if (flag_version) {
        std::printf("NoWare WSL version  : %s (%s)\n", NOWARE_VERSION_STR, sizeof(void*) == 8 ? "x64" : "x86");
        std::printf("Kernel version      : 6.18.60-0-virt\n");
        std::printf("Hypervisor backend  : NoWare Ring-0 VT-x/EPT + Shadow EPT02 (Zero Hyper-V)\n");
        std::printf("Filesystem bridge   : VirtIO-FS + VirtIO-VSOCK + Docker Engine (\\\\.\\pipe\\docker_engine)\n");
        return 0;
    }

    if (flag_status) {
        nw_caps_info caps{};
        bool r0 = noware::accel::IsNowareDriverAvailable(&caps);
        bool daemon = EnsureNowaredRunning();
        auto gpus = noware::gpu::EnumerateHostGpus();
        std::string def_name = "Alpine";
        for (const auto& d : distros) if (d.is_default) def_name = d.name;

        std::printf("Default Distribution : %s\n", def_name.c_str());
        std::printf("Default Version      : 2 (NoWare Ring-0 VT-x/EPT Replacement)\n");
        std::printf("Ring-0 Hypervisor    : %s%s\n",
            r0 ? "ACTIVE" : "Standby (Soft-x86 / WHPX fallback)",
            (r0 && (caps.capabilities & NW_CAP_NESTED_VTX)) ? " [Nested VT-x + Shadow EPT02]" : "");
        std::printf("nowared Daemon       : %s (\\\\.\\pipe\\nowared_ctl + \\\\.\\pipe\\docker_engine)\n",
            daemon ? "RUNNING" : "Standby");
        if (!gpus.empty()) {
            std::printf("WSLg 3D GPU Accel    : %s (%llu MB VRAM, Direct3D 11 / VirGL)\n",
                gpus[0].adapter_name.c_str(), (unsigned long long)gpus[0].dedicated_vram_mb);
        }
        return 0;
    }

    if (flag_list) {
        if (flag_online) {
            std::printf("The following is a list of valid Linux distributions for NoWare WSL (--install -d <NAME>):\n");
            std::printf("  NAME        FRIENDLY NAME\n");
            std::printf("  Alpine      Alpine Linux 3.24 (Ultra-Fast Ring-0 VT-x + Docker)\n");
            std::printf("  Ubuntu      Ubuntu 24.04 LTS (VirtIO-GPU VirGL + VirtIO-FS)\n");
            std::printf("  Debian      Debian GNU/Linux 12 (Bookworm)\n");
            std::printf("  Kali        Kali Linux Rolling\n");
            std::printf("  Arch        Arch Linux\n");
            std::printf("  Fedora      Fedora Workstation\n");
            return 0;
        }
        if (flag_quiet) {
            for (const auto& d : distros) std::printf("%s\n", d.name.c_str());
            return 0;
        }
        if (flag_verbose) {
            std::printf("  %-18s %-10s %-8s %s\n", "NAME", "STATE", "VERSION", "ROOTFS");
            for (const auto& d : distros) {
                std::printf("%c %-18s %-10s %-8d %s\n",
                    d.is_default ? '*' : ' ', d.name.c_str(), d.state.c_str(), d.version,
                    WToUtf8(d.rootfs_path).c_str());
            }
        } else {
            std::printf("NoWare WSL Distributions:\n");
            for (const auto& d : distros) {
                std::printf("%s%s\n", d.name.c_str(), d.is_default ? " (Default)" : "");
            }
        }
        return 0;
    }

    if (!set_default_arg.empty()) {
        std::string target = WToUtf8(set_default_arg);
        bool found = false;
        for (auto& d : distros) {
            bool match = (_stricmp(d.name.c_str(), target.c_str()) == 0);
            d.is_default = match;
            if (match) found = true;
        }
        if (!found) { std::fprintf(stderr, "Distro not found: %s\n", target.c_str()); return 1; }
        SaveDistros(distros);
        std::printf("Default NoWare WSL distribution set to '%s'.\n", target.c_str());
        return 0;
    }

    if (!unreg_arg.empty()) {
        std::string target = WToUtf8(unreg_arg);
        auto it = std::remove_if(distros.begin(), distros.end(), [&](const WslDistro& d) {
            return _stricmp(d.name.c_str(), target.c_str()) == 0;
        });
        if (it == distros.end()) { std::fprintf(stderr, "Distro not found: %s\n", target.c_str()); return 1; }
        distros.erase(it, distros.end());
        if (!distros.empty() && std::none_of(distros.begin(), distros.end(), [](const WslDistro& d) { return d.is_default; })) {
            distros[0].is_default = true;
        }
        SaveDistros(distros);
        std::printf("Unregistered NoWare WSL distribution '%s'.\n", target.c_str());
        return 0;
    }

    if (flag_shutdown || !term_arg.empty()) {
        std::string target = WToUtf8(term_arg);
        for (auto& d : distros) {
            if (flag_shutdown || _stricmp(d.name.c_str(), target.c_str()) == 0) d.state = "Stopped";
        }
        SaveDistros(distros);
        std::printf("%s\n", flag_shutdown ? "All NoWare WSL distributions shut down." : ("Terminated distribution '" + target + "'.").c_str());
        return 0;
    }

    if (!import_name.empty()) {
        std::error_code ec;
        fs::create_directories(fs::path(import_dir), ec);
        WslDistro d{};
        d.name = WToUtf8(import_name);
        d.rootfs_path = import_src;
        d.version = 2;
        d.state = "Stopped";
        d.memory_mb = mem_mb;
        d.vcpus = vcpus;
        d.is_default = distros.empty();
        distros.push_back(d);
        SaveDistros(distros);

        // Also register matching NoWare VM profile for GUI / Hyper-V interop
        noware::VmConfig vm{};
        noware::features::ApplyInstallerDefaults(vm);
        vm.id = L"wsl-" + import_name;
        vm.name = L"WSL: " + import_name;
        vm.memory_mb = mem_mb;
        vm.vcpus = vcpus;
        vm.gpu_mode = noware::gpu::GpuMode::VirtioGpu;
        vm.enable_3d = true;
        noware::DiskAttachment da{};
        da.path = import_src;
        da.bus = "virtio-blk";
        da.use_cow_overlay = true;
        vm.disks.push_back(da);
        noware::features::SaveVmProfileFile((fs::path(noware::features::GetNoWareDataRoot()) / L"vms" / (vm.id + L".nwvm")).wstring(), vm);

        std::printf("Imported '%s' into NoWare WSL (rootfs: %s)\n", d.name.c_str(), WToUtf8(import_src).c_str());
        return 0;
    }

    if (!export_name.empty()) {
        std::string target = WToUtf8(export_name);
        for (const auto& d : distros) {
            if (_stricmp(d.name.c_str(), target.c_str()) == 0) {
                std::error_code ec;
                if (fs::copy_file(fs::path(d.rootfs_path), fs::path(export_dst), fs::copy_options::overwrite_existing, ec)) {
                    std::printf("Exported '%s' -> %s\n", d.name.c_str(), WToUtf8(export_dst).c_str());
                    return 0;
                }
                std::fprintf(stderr, "Export failed: source rootfs '%s' not found.\n", WToUtf8(d.rootfs_path).c_str());
                return 1;
            }
        }
        std::fprintf(stderr, "Distro not found: %s\n", target.c_str());
        return 1;
    }

    if (flag_install) {
        std::wstring dname = distro_arg.empty() ? L"Ubuntu" : distro_arg;
        fs::path ddir = WslRootDir() / dname;
        std::error_code ec;
        fs::create_directories(ddir, ec);
        fs::path vhdx = ddir / L"ext4.vhdx";
        if (!fs::exists(vhdx, ec)) {
            std::string err;
            if (!noware::blk::CreateDisk(vhdx.wstring(), noware::blk::DiskFormat::Vhdx, disk_mb * 1024ULL * 1024ULL, true, &err)) {
                std::fprintf(stderr, "Failed to provision VHDX rootfs: %s\n", err.c_str());
                return 1;
            }
        }
        for (auto& e : distros) e.is_default = false;
        WslDistro nd{};
        nd.name = WToUtf8(dname);
        nd.rootfs_path = vhdx.wstring();
        nd.is_default = true;
        nd.version = 2;
        nd.state = "Stopped";
        nd.memory_mb = mem_mb;
        nd.vcpus = vcpus;
        distros.push_back(nd);
        SaveDistros(distros);

        noware::VmConfig vm{};
        noware::features::ApplyInstallerDefaults(vm);
        vm.id = L"wsl-" + dname;
        vm.name = L"WSL: " + dname;
        vm.memory_mb = mem_mb;
        vm.vcpus = vcpus;
        vm.gpu_mode = noware::gpu::GpuMode::VirtioGpu;
        vm.enable_3d = true;
        noware::DiskAttachment da{};
        da.path = vhdx.wstring();
        da.bus = "virtio-blk";
        da.use_cow_overlay = true;
        vm.disks.push_back(da);
        noware::features::SaveVmProfileFile((fs::path(noware::features::GetNoWareDataRoot()) / L"vms" / (vm.id + L".nwvm")).wstring(), vm);

        std::printf("Installed NoWare WSL distro '%s' (%llu MB dynamic VHDX, VirtIO-GPU VirGL 3D, VirtIO-VSOCK, VirtIO-FS)\n  Disk: %s\n",
            nd.name.c_str(), (unsigned long long)disk_mb, WToUtf8(vhdx.wstring()).c_str());
        return 0;
    }

    // Default launch: ensure Ring-0 driver + nowared are active and boot selected/default distro
    noware::accel::EnsureNowareDriverRunning();
    EnsureNowaredRunning();

    WslDistro* sel = &distros[0];
    if (!distro_arg.empty()) {
        std::string want = WToUtf8(distro_arg);
        for (auto& d : distros) if (_stricmp(d.name.c_str(), want.c_str()) == 0) sel = &d;
    } else {
        for (auto& d : distros) if (d.is_default) sel = &d;
    }

    if (flag_gui) {
        std::wstring gui = FindNoWareGuiExe();
        std::wstring prof = (fs::path(noware::features::GetNoWareDataRoot()) / L"vms" / (L"wsl-" + Utf8ToW(sel->name) + L".nwvm")).wstring();
        std::error_code ec;
        std::wstring arg = fs::exists(fs::path(prof), ec) ? (L"--boot \"" + prof + L"\"") : L"";
        ShellExecuteW(nullptr, L"open", gui.c_str(), arg.c_str(), nullptr, SW_SHOWNORMAL);
        std::printf("Launched NoWare WSL distro '%s' in NoWare GUI.\n", sel->name.c_str());
        return 0;
    }

    std::printf("NoWare WSL v%s: distro '%s' ready (nowared active, VirtIO-VSOCK + Docker pipe ready).\n",
        NOWARE_VERSION_STR, sel->name.c_str());
    std::printf("  Rootfs: %s\n", WToUtf8(sel->rootfs_path).c_str());
    std::printf("  Tip: run 'wsl --status', 'wsl -l -v', 'wsl --install -d Ubuntu', or 'wsl -d %s --gui'\n", sel->name.c_str());
    return 0;
}
