#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "noware/features.h"
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace noware::features {

namespace {

std::wstring GetExeDir() {
    wchar_t buf[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (n == 0) return L".";
    return fs::path(buf).parent_path().wstring();
}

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

} // namespace

bool IsPortableMode() {
    fs::path flag = fs::path(GetExeDir()) / L"portable.flag";
    std::error_code ec;
    return fs::exists(flag, ec);
}

std::wstring GetNoWareDataRoot() {
    if (IsPortableMode()) {
        fs::path p = fs::path(GetExeDir()) / L"NoWareData";
        std::error_code ec;
        fs::create_directories(p, ec);
        return p.wstring();
    }
    wchar_t prof[MAX_PATH]{};
    DWORD n = GetEnvironmentVariableW(L"USERPROFILE", prof, MAX_PATH);
    fs::path base = (n > 0 && n < MAX_PATH) ? fs::path(prof) / L"Documents" / L"NoWare" : fs::path(GetExeDir());
    std::error_code ec;
    fs::create_directories(base, ec);
    return base.wstring();
}

bool SaveVmProfileFile(const std::wstring& path, const VmConfig& cfg, std::string* err) {
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    std::ofstream f{fs::path(path)};
    if (!f) {
        if (err) *err = "Cannot write VM profile file.";
        return false;
    }
    f << "# NoWare VM Profile (.nwvm) v1.1.0\n";
    f << "id=" << WToUtf8(cfg.id) << "\n";
    f << "name=" << WToUtf8(cfg.name) << "\n";
    f << "vcpus=" << cfg.vcpus << "\n";
    f << "memory_mb=" << cfg.memory_mb << "\n";
    f << "firmware=" << (int)cfg.firmware << "\n";
    f << "gpu_mode=" << (int)cfg.gpu_mode << "\n";
    f << "enable_3d=" << (cfg.enable_3d ? 1 : 0) << "\n";
    f << "vram_mb=" << cfg.vram_mb << "\n";
    f << "enable_nested_virt=" << (cfg.enable_nested_virt ? 1 : 0) << "\n";
    f << "enable_tpm2=" << (cfg.enable_tpm2 ? 1 : 0) << "\n";
    f << "enable_audio=" << (cfg.enable_audio ? 1 : 0) << "\n";
    f << "enable_usb_xhci=" << (cfg.enable_usb_xhci ? 1 : 0) << "\n";
    f << "iso_path=" << WToUtf8(cfg.iso_path) << "\n";
    f << "kernel_path=" << WToUtf8(cfg.kernel_path) << "\n";
    f << "initrd_path=" << WToUtf8(cfg.initrd_path) << "\n";
    for (size_t i = 0; i < cfg.disks.size(); ++i) {
        f << "disk" << i << "=" << WToUtf8(cfg.disks[i].path) << "\n";
    }
    return true;
}

bool LoadVmProfileFile(const std::wstring& path, VmConfig& out_cfg, std::string* err) {
    std::ifstream f{fs::path(path)};
    if (!f) {
        if (err) *err = "Cannot read VM profile file.";
        return false;
    }
    out_cfg = VmConfig{};
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq);
        std::string v = line.substr(eq + 1);
        if (!v.empty() && v.back() == '\r') v.pop_back();

        if (k == "id") out_cfg.id = Utf8ToW(v);
        else if (k == "name") out_cfg.name = Utf8ToW(v);
        else if (k == "vcpus") out_cfg.vcpus = (uint32_t)std::max(1, std::atoi(v.c_str()));
        else if (k == "memory_mb") out_cfg.memory_mb = (uint64_t)std::max(64, std::atoi(v.c_str()));
        else if (k == "firmware") out_cfg.firmware = (FirmwareMode)std::atoi(v.c_str());
        else if (k == "gpu_mode") out_cfg.gpu_mode = (gpu::GpuMode)std::atoi(v.c_str());
        else if (k == "enable_3d") out_cfg.enable_3d = (v == "1");
        else if (k == "vram_mb") out_cfg.vram_mb = (uint32_t)std::max(32, std::atoi(v.c_str()));
        else if (k == "enable_nested_virt") out_cfg.enable_nested_virt = (v == "1");
        else if (k == "enable_tpm2") out_cfg.enable_tpm2 = (v == "1");
        else if (k == "enable_audio") out_cfg.enable_audio = (v == "1");
        else if (k == "enable_usb_xhci") out_cfg.enable_usb_xhci = (v == "1");
        else if (k == "iso_path") out_cfg.iso_path = Utf8ToW(v);
        else if (k == "kernel_path") out_cfg.kernel_path = Utf8ToW(v);
        else if (k == "initrd_path") out_cfg.initrd_path = Utf8ToW(v);
        else if (k.rfind("disk", 0) == 0 && !v.empty()) {
            DiskAttachment da{};
            da.path = Utf8ToW(v);
            da.bus = "virtio-blk";
            da.use_cow_overlay = true;
            out_cfg.disks.push_back(da);
        }
    }
    if (out_cfg.id.empty()) out_cfg.id = fs::path(path).stem().wstring();
    if (out_cfg.name.empty()) out_cfg.name = out_cfg.id;
    return true;
}

std::vector<VmConfig> LoadAllSavedVmProfiles() {
    std::vector<VmConfig> out;
    fs::path dir = fs::path(GetNoWareDataRoot()) / L"vms";
    std::error_code ec;
    if (!fs::exists(dir, ec)) return out;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (!entry.is_regular_file()) continue;
        if (entry.path().extension() == L".nwvm") {
            VmConfig cfg{};
            if (LoadVmProfileFile(entry.path().wstring(), cfg)) {
                out.push_back(std::move(cfg));
            }
        }
    }
    return out;
}

void ApplyInstallerDefaults(VmConfig& cfg) {
    // 1. Read user-level registry defaults written by Inno Setup (HKCU\Software\NoWare\Defaults)
    HKEY hkey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\NoWare\\Defaults", 0, KEY_READ, &hkey) == ERROR_SUCCESS) {
        auto read_dw = [&](const wchar_t* name, DWORD& out_val) -> bool {
            DWORD type = 0, sz = sizeof(DWORD);
            return RegQueryValueExW(hkey, name, nullptr, &type, reinterpret_cast<LPBYTE>(&out_val), &sz) == ERROR_SUCCESS
                && type == REG_DWORD;
        };
        DWORD dw = 0;
        if (read_dw(L"enable_nested_virt", dw)) cfg.enable_nested_virt = (dw != 0);
        if (read_dw(L"enable_3d", dw))          cfg.enable_3d = (dw != 0);
        if (read_dw(L"vram_mb", dw) && dw >= 32 && dw <= 1024) cfg.vram_mb = (uint32_t)dw;
        RegCloseKey(hkey);
    }

    // 2. Portable/install-directory override file written by configure_accel.cmd
    fs::path cfg_path = fs::path(GetExeDir()) / L"noware_defaults.cfg";
    std::ifstream f{cfg_path};
    if (!f) return;
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq);
        std::string v = line.substr(eq + 1);
        if (!v.empty() && v.back() == '\r') v.pop_back();
        if (k == "enable_nested_virt") cfg.enable_nested_virt = (v == "1" || v == "true");
        else if (k == "enable_3d")     cfg.enable_3d = (v == "1" || v == "true");
        else if (k == "vram_mb") {
            int mb = std::atoi(v.c_str());
            if (mb >= 32 && mb <= 1024) cfg.vram_mb = (uint32_t)mb;
        }
    }
}

} // namespace noware::features
