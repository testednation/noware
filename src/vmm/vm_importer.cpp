#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "noware/features.h"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <filesystem>
#include <sstream>

namespace noware::features {

namespace {

std::wstring Utf8ToW(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
    return w;
}

std::wstring DirOf(const std::wstring& p) {
    size_t sl = p.find_last_of(L"\\/");
    return (sl == std::wstring::npos) ? L"." : p.substr(0, sl);
}

std::wstring ResolvePath(const std::wstring& dir, const std::wstring& rel) {
    if (rel.size() >= 2 && (rel[1] == L':' || (rel[0] == L'\\' && rel[1] == L'\\'))) return rel;
    return dir + L"\\" + rel;
}

std::string Trim(std::string s) {
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) i++;
    s.erase(0, i);
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"') s = s.substr(1, s.size() - 2);
    return s;
}

std::string ExtractXmlAttr(const std::string& line, const std::string& attr) {
    std::string pat = attr + "=\"";
    size_t pos = line.find(pat);
    if (pos == std::string::npos) return "";
    pos += pat.size();
    size_t end = line.find('"', pos);
    if (end == std::string::npos) return "";
    return line.substr(pos, end - pos);
}

} // namespace

bool ImportVmxFile(const std::wstring& vmx_path, VmConfig& out_cfg, std::string* err) {
    std::ifstream f{std::filesystem::path(vmx_path)};
    if (!f) {
        if (err) *err = "Cannot open VMware .vmx file";
        return false;
    }

    out_cfg = VmConfig{};
    out_cfg.vm_dir = DirOf(vmx_path);
    out_cfg.id = L"imported-vmx";
    out_cfg.name = L"Imported VMware VM";
    out_cfg.firmware = FirmwareMode::Uefi;
    out_cfg.gpu_mode = gpu::GpuMode::Svga3d;

    std::string line;
    while (std::getline(f, line)) {
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = Trim(line.substr(0, eq));
        std::string val = Trim(line.substr(eq + 1));
        std::string lkey = key;
        std::transform(lkey.begin(), lkey.end(), lkey.begin(), [](unsigned char c) { return (char)std::tolower(c); });

        if (lkey == "displayname" && !val.empty()) {
            out_cfg.name = Utf8ToW(val);
        } else if (lkey == "memsize") {
            int mb = std::atoi(val.c_str());
            if (mb >= 64) out_cfg.memory_mb = (uint64_t)mb;
        } else if (lkey == "numvcpus") {
            int c = std::atoi(val.c_str());
            if (c >= 1 && c <= 16) out_cfg.vcpus = (uint32_t)c;
        } else if (lkey == "vhv.enable") {
            out_cfg.enable_nested_virt = (_stricmp(val.c_str(), "true") == 0 || val == "1");
        } else if (lkey == "mks.enable3d") {
            out_cfg.enable_3d = (_stricmp(val.c_str(), "true") == 0 || val == "1");
        } else if (lkey == "svga.vramsize") {
            uint64_t bytes = std::strtoull(val.c_str(), nullptr, 10);
            if (bytes >= 32ULL * 1024 * 1024) out_cfg.vram_mb = (uint32_t)std::clamp<uint64_t>(bytes / (1024ULL * 1024ULL), 32, 1024);
        } else if (lkey == "guestos") {
            std::string lo = val;
            std::transform(lo.begin(), lo.end(), lo.begin(), [](unsigned char c) { return (char)std::tolower(c); });
            if (lo.find("linux") != std::string::npos || lo.find("ubuntu") != std::string::npos || lo.find("debian") != std::string::npos) {
                out_cfg.gpu_mode = gpu::GpuMode::VirtioGpu;
            }
        } else if (lkey.find(".filename") != std::string::npos && !val.empty()) {
            std::wstring full = ResolvePath(out_cfg.vm_dir, Utf8ToW(val));
            std::string lval = val;
            std::transform(lval.begin(), lval.end(), lval.begin(), [](unsigned char c) { return (char)std::tolower(c); });
            if (lval.ends_with(".iso")) {
                out_cfg.iso_path = full;
            } else if (lval.ends_with(".vmdk") || lval.ends_with(".vhd") || lval.ends_with(".vhdx") ||
                       lval.ends_with(".qcow2") || lval.ends_with(".vdi") || lval.ends_with(".raw") ||
                       lval.ends_with(".img") || lval.ends_with(".dmg")) {
                DiskAttachment da{};
                da.path = full;
                da.bus = (lkey.rfind("ide", 0) == 0) ? "ide" : "virtio-scsi";
                da.lun = (int)out_cfg.disks.size();
                da.use_cow_overlay = true;
                out_cfg.disks.push_back(da);
            }
        }
    }
    return true;
}

bool ImportVboxFile(const std::wstring& vbox_path, VmConfig& out_cfg, std::string* err) {
    std::ifstream f{std::filesystem::path(vbox_path)};
    if (!f) {
        if (err) *err = "Cannot open VirtualBox .vbox file";
        return false;
    }
    std::ostringstream ss;
    ss << f.rdbuf();
    std::string xml = ss.str();

    out_cfg = VmConfig{};
    out_cfg.vm_dir = DirOf(vbox_path);
    out_cfg.id = L"imported-vbox";
    out_cfg.name = L"Imported VirtualBox VM";
    out_cfg.firmware = FirmwareMode::Uefi;

    auto tag_slice = [&](const std::string& tag, size_t start_pos, size_t& next_pos) -> std::string {
        size_t p = xml.find(tag, start_pos);
        if (p == std::string::npos) { next_pos = std::string::npos; return ""; }
        size_t end = xml.find('>', p);
        if (end == std::string::npos) { next_pos = std::string::npos; return ""; }
        next_pos = end + 1;
        return xml.substr(p, end - p + 1);
    };

    size_t pos = 0;
    std::string mtag = tag_slice("<Machine ", 0, pos);
    if (!mtag.empty()) {
        std::string nm = ExtractXmlAttr(mtag, "name");
        if (!nm.empty()) out_cfg.name = Utf8ToW(nm);
        std::string os = ExtractXmlAttr(mtag, "OSType");
        if (os.find("Linux") != std::string::npos || os.find("Ubuntu") != std::string::npos || os.find("Debian") != std::string::npos) {
            out_cfg.gpu_mode = gpu::GpuMode::VirtioGpu;
        }
    }
    std::string memtag = tag_slice("<Memory ", 0, pos);
    if (!memtag.empty()) {
        int v = std::atoi(ExtractXmlAttr(memtag, "RAMSize").c_str());
        if (v >= 64) out_cfg.memory_mb = (uint64_t)v;
    }
    std::string cputag = tag_slice("<CPU ", 0, pos);
    if (!cputag.empty()) {
        int v = std::atoi(ExtractXmlAttr(cputag, "count").c_str());
        if (v >= 1 && v <= 16) out_cfg.vcpus = (uint32_t)v;
    }
    std::string nesttag = tag_slice("<NestedHWVirt ", 0, pos);
    if (!nesttag.empty()) {
        std::string en = ExtractXmlAttr(nesttag, "enabled");
        if (!en.empty()) out_cfg.enable_nested_virt = (_stricmp(en.c_str(), "true") == 0);
    }
    std::string fwtag = tag_slice("<Firmware ", 0, pos);
    if (!fwtag.empty()) {
        std::string ft = ExtractXmlAttr(fwtag, "type");
        if (_stricmp(ft.c_str(), "BIOS") == 0) out_cfg.firmware = FirmwareMode::BuiltInMonitor;
        else out_cfg.firmware = FirmwareMode::Uefi;
    }
    std::string tpmtag = tag_slice("<TPM ", 0, pos);
    if (!tpmtag.empty()) {
        std::string tt = ExtractXmlAttr(tpmtag, "type");
        out_cfg.enable_tpm2 = (_stricmp(tt.c_str(), "None") != 0 && !tt.empty());
    }
    std::string disptag = tag_slice("<Display ", 0, pos);
    if (!disptag.empty()) {
        std::string a3d = ExtractXmlAttr(disptag, "accelerate3D");
        if (!a3d.empty()) out_cfg.enable_3d = (_stricmp(a3d.c_str(), "true") == 0);
        std::string vr = ExtractXmlAttr(disptag, "VRAMSize");
        if (!vr.empty()) {
            int mb = std::atoi(vr.c_str());
            if (mb >= 32) out_cfg.vram_mb = (uint32_t)std::clamp(mb, 32, 1024);
        }
    }
    for (size_t p = 0; p != std::string::npos;) {
        std::string hd = tag_slice("<HardDisk ", p, p);
        if (hd.empty()) break;
        std::string loc = ExtractXmlAttr(hd, "location");
        if (!loc.empty()) {
            DiskAttachment da{};
            da.path = ResolvePath(out_cfg.vm_dir, Utf8ToW(loc));
            da.bus = "virtio-scsi";
            da.lun = (int)out_cfg.disks.size();
            da.use_cow_overlay = true;
            out_cfg.disks.push_back(da);
        }
    }
    for (size_t p = 0; p != std::string::npos;) {
        std::string im = tag_slice("<Image ", p, p);
        if (im.empty()) break;
        std::string loc = ExtractXmlAttr(im, "location");
        if (loc.size() > 4 && _stricmp(loc.c_str() + loc.size() - 4, ".iso") == 0) {
            out_cfg.iso_path = ResolvePath(out_cfg.vm_dir, Utf8ToW(loc));
        }
    }
    return true;
}

std::string DetectOsFromIso(const std::wstring& iso_path, VmConfig& cfg) {
    // Combine filename + ISO9660 Volume ID (offset 32808, 32 bytes) for smart OS detection!
    std::string combined;
    for (wchar_t c : iso_path) combined.push_back((char)std::tolower((unsigned char)(c & 0x7F)));

    auto d = blk::OpenDisk(iso_path, true, blk::DiskFormat::Iso);
    uint64_t iso_bytes = 0;
    if (d) {
        iso_bytes = d->SizeBytes();
        char vol[33]{};
        if (d->Read(32808, vol, 32)) {
            for (int i = 0; i < 32; ++i) combined.push_back((char)std::tolower((unsigned char)vol[i]));
        }
    }

    cfg.iso_path = iso_path;
    cfg.firmware = FirmwareMode::Uefi;
    if (combined.find("win11") != std::string::npos || combined.find("windows 11") != std::string::npos ||
        combined.find("cccoma") != std::string::npos || combined.find("server2025") != std::string::npos ||
        combined.find("server2022") != std::string::npos || combined.find("stardesktop") != std::string::npos ||
        combined.find("w11") != std::string::npos) {
        cfg.memory_mb = 2048; cfg.vcpus = 2; cfg.gpu_mode = gpu::GpuMode::Svga3d; cfg.enable_3d = true;
        return "Windows 11 / Server 2025 PE (UEFI + 2 GB RAM + vTPM 2.0)";
    }
    if (combined.find("win10") != std::string::npos || combined.find("windows") != std::string::npos ||
        combined.find("winpe") != std::string::npos || combined.find("_pe") != std::string::npos ||
        combined.find("pe.iso") != std::string::npos || combined.find("server") != std::string::npos) {
        cfg.memory_mb = 2048; cfg.vcpus = 2; cfg.gpu_mode = gpu::GpuMode::Svga3d; cfg.enable_3d = true;
        return "Windows / WinPE (UEFI + 2 GB RAM + GOP Display)";
    }
    if (combined.find("alpine") != std::string::npos) {
        cfg.memory_mb = 512; cfg.vcpus = 2; cfg.gpu_mode = gpu::GpuMode::VirtioGpu; cfg.enable_vsock = true;
        return "Alpine Linux (UEFI + VirtIO-VSOCK + VirtIO-GPU)";
    }
    if (combined.find("ubuntu") != std::string::npos || combined.find("debian") != std::string::npos ||
        combined.find("fedora") != std::string::npos || combined.find("arch") != std::string::npos) {
        cfg.memory_mb = 1024; cfg.vcpus = 2; cfg.gpu_mode = gpu::GpuMode::VirtioGpu; cfg.enable_3d = true;
        return "Linux Desktop (UEFI + VirtIO-GPU VirGL)";
    }
    cfg.memory_mb = (iso_bytes > 250ULL * 1024 * 1024) ? 2048 : 1024;
    cfg.vcpus = 2;
    return "Generic UEFI OS Image";
}

WslReloadedStatus QueryWslReloadedStatus() {
    WslReloadedStatus st{};
    st.install_dir = L"C:\\Program Files\\VMware-WSL";
    st.installed = (GetFileAttributesW((st.install_dir + L"\\computecore.dll").c_str()) != INVALID_FILE_ATTRIBUTES);
    st.nowared_running = (WaitNamedPipeW(L"\\\\.\\pipe\\noware-vmm-ctl", 20) != FALSE);
    st.docker_pipe_ready = (WaitNamedPipeW(L"\\\\.\\pipe\\docker_engine", 20) != FALSE);

    auto probe_mb = [](const std::wstring& p, bool& present, uint64_t& mb) {
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &fad)) {
            present = true;
            uint64_t sz = ((uint64_t)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
            mb = sz / (1024ULL * 1024ULL);
        }
    };
    probe_mb(st.install_dir + L"\\distro.vhd", st.distro_vhd_present, st.distro_size_mb);
    probe_mb(st.install_dir + L"\\docker-data.vhd", st.docker_vhd_present, st.docker_size_mb);
    uint64_t iso_mb = 0;
    probe_mb(st.install_dir + L"\\alpine.iso", st.alpine_iso_present, iso_mb);
    return st;
}

} // namespace noware::features
