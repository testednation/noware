#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "noware/v13_features.h"
#include "noware/features.h"
#include <algorithm>
#include <cctype>
#include <cwctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace noware::v13 {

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

uint64_t ParseOctal(const char* p, size_t n) {
    uint64_t v = 0;
    for (size_t i = 0; i < n && p[i]; ++i) {
        if (p[i] >= '0' && p[i] <= '7') v = (v << 3) | (uint64_t)(p[i] - '0');
    }
    return v;
}

void WriteTarEntry(std::ofstream& out, const std::string& name, const std::vector<uint8_t>& data) {
    uint8_t hdr[512]{};
    std::strncpy(reinterpret_cast<char*>(hdr), name.c_str(), 99);
    std::snprintf(reinterpret_cast<char*>(hdr + 100), 8, "%07o", 0644);
    std::snprintf(reinterpret_cast<char*>(hdr + 108), 8, "%07o", 0);
    std::snprintf(reinterpret_cast<char*>(hdr + 116), 8, "%07o", 0);
    std::snprintf(reinterpret_cast<char*>(hdr + 124), 12, "%011llo", (unsigned long long)data.size());
    std::snprintf(reinterpret_cast<char*>(hdr + 136), 12, "%011o", 0);
    std::memset(hdr + 148, ' ', 8);
    hdr[156] = '0'; // regular file
    std::memcpy(hdr + 257, "ustar", 6);
    hdr[263] = '0'; hdr[264] = '0';
    uint32_t csum = 0;
    for (int i = 0; i < 512; ++i) csum += hdr[i];
    std::snprintf(reinterpret_cast<char*>(hdr + 148), 8, "%06o", csum);
    hdr[154] = 0; hdr[155] = ' ';

    out.write(reinterpret_cast<const char*>(hdr), 512);
    if (!data.empty()) {
        out.write(reinterpret_cast<const char*>(data.data()), data.size());
        size_t rem = data.size() % 512;
        if (rem != 0) {
            uint8_t pad[512]{};
            out.write(reinterpret_cast<const char*>(pad), 512 - rem);
        }
    }
}

bool ParseOvfXml(const std::string& xml, const fs::path& baseDir, VmConfig& out_cfg) {
    out_cfg = VmConfig{};
    out_cfg.vcpus = 2;
    out_cfg.memory_mb = 1024;
    out_cfg.firmware = FirmwareMode::Uefi;

    auto extractTag = [&](const std::string& tag) -> std::string {
        std::string open = "<" + tag + ">";
        std::string close = "</" + tag + ">";
        auto a = xml.find(open);
        if (a == std::string::npos) return "";
        auto b = xml.find(close, a + open.size());
        if (b == std::string::npos) return "";
        return xml.substr(a + open.size(), b - (a + open.size()));
    };

    std::string vmName = extractTag("Name");
    if (vmName.empty()) vmName = extractTag("VirtualSystem");
    if (vmName.empty()) vmName = "Imported-OVF-VM";
    out_cfg.name = Utf8ToW(vmName);
    out_cfg.id = L"ova-" + out_cfg.name;
    for (auto& ch : out_cfg.id) {
        if (!std::iswalnum(ch) && ch != L'-') ch = L'-';
    }

    // Parse ResourceType=3 (CPU) and ResourceType=4 (RAM MB)
    size_t pos = 0;
    while ((pos = xml.find("<Item", pos)) != std::string::npos) {
        size_t end = xml.find("</Item>", pos);
        if (end == std::string::npos) break;
        std::string item = xml.substr(pos, end - pos);
        pos = end + 7;
        auto findVal = [&](const std::string& key) -> int {
            auto k = item.find(key + ">");
            if (k == std::string::npos) return -1;
            return std::atoi(item.c_str() + k + key.size() + 1);
        };
        int rtype = findVal("ResourceType");
        int vq = findVal("VirtualQuantity");
        if (rtype == 3 && vq > 0 && vq <= 32) out_cfg.vcpus = (uint32_t)vq;
        if (rtype == 4 && vq >= 64) out_cfg.memory_mb = (uint64_t)vq;
    }

    // Find referenced disks (<File ... ovf:href="...">)
    pos = 0;
    while ((pos = xml.find("href=\"", pos)) != std::string::npos) {
        size_t end = xml.find('"', pos + 6);
        if (end == std::string::npos) break;
        std::string href = xml.substr(pos + 6, end - (pos + 6));
        pos = end + 1;
        fs::path dp = baseDir / fs::path(Utf8ToW(href));
        std::error_code ec;
        if (fs::exists(dp, ec)) {
            DiskAttachment da{};
            da.path = dp.wstring();
            da.bus = "virtio-scsi";
            da.lun = (int)out_cfg.disks.size();
            da.use_cow_overlay = true;
            out_cfg.disks.push_back(da);
        }
    }
    return true;
}

} // namespace

bool CreateLinkedCloneVm(const VmConfig& base_cfg, const std::wstring& clone_name,
                         const std::wstring& out_dir, VmConfig& out_clone_cfg, std::string* err) {
    std::error_code ec;
    fs::create_directories(fs::path(out_dir), ec);

    out_clone_cfg = base_cfg;
    out_clone_cfg.name = clone_name;
    out_clone_cfg.id = base_cfg.id + L"-clone";
    out_clone_cfg.disks.clear();

    for (size_t i = 0; i < base_cfg.disks.size(); ++i) {
        const auto& srcDisk = base_cfg.disks[i];
        auto baseDev = blk::OpenDisk(srcDisk.path, true, blk::DiskFormat::Auto, err);
        if (!baseDev) return false;
        fs::path diffPath = fs::path(out_dir) / (out_clone_cfg.id + L"_disk" + std::to_wstring(i) + L".nwdiff");
        auto cow = blk::OpenCowOverlay(std::move(baseDev), diffPath.wstring(), 65536, err);
        if (!cow) return false;
        cow->Flush(nullptr);
        cow.reset();

        DiskAttachment da = srcDisk;
        da.use_cow_overlay = true;
        out_clone_cfg.disks.push_back(da);
    }

    fs::path profPath = fs::path(out_dir) / (out_clone_cfg.id + L".nwvm");
    return features::SaveVmProfileFile(profPath.wstring(), out_clone_cfg, err);
}

bool ImportOvaOrOvfFile(const std::wstring& path, const std::wstring& extract_root,
                        VmConfig& out_cfg, std::string* err) {
    fs::path p(path);
    std::wstring ext = p.extension().wstring();
    std::transform(ext.begin(), ext.end(), ext.begin(), ::towlower);

    if (ext == L".ovf") {
        std::ifstream f{p};
        if (!f) { if (err) *err = "Cannot open .ovf file."; return false; }
        std::stringstream ss; ss << f.rdbuf();
        return ParseOvfXml(ss.str(), p.parent_path(), out_cfg);
    }

    // .ova = POSIX USTAR tar archive containing .ovf + .vmdk/.vhd disks!
    std::ifstream tar{p, std::ios::binary};
    if (!tar) { if (err) *err = "Cannot open .ova archive."; return false; }

    fs::path destDir = fs::path(extract_root) / p.stem();
    std::error_code ec;
    fs::create_directories(destDir, ec);

    std::string ovfXml;
    char hdr[512];
    while (tar.read(hdr, 512)) {
        bool allZero = true;
        for (int i = 0; i < 512; ++i) if (hdr[i] != 0) { allZero = false; break; }
        if (allZero) break;

        std::string name(hdr, strnlen(hdr, 100));
        uint64_t fsz = ParseOctal(hdr + 124, 12);
        // Strip leading "./" or path traversal safely
        fs::path safeName = fs::path(Utf8ToW(name)).filename();
        fs::path outFile = destDir / safeName;

        std::vector<uint8_t> data((size_t)std::min<uint64_t>(fsz, 128ULL * 1024 * 1024));
        if (!data.empty()) tar.read(reinterpret_cast<char*>(data.data()), data.size());
        if (fsz > data.size()) tar.seekg((std::streamoff)(fsz - data.size()), std::ios::cur);
        uint64_t rem = fsz % 512;
        if (rem != 0) tar.seekg((std::streamoff)(512 - rem), std::ios::cur);

        if (!safeName.empty()) {
            std::ofstream of{outFile, std::ios::binary};
            if (!data.empty()) of.write(reinterpret_cast<const char*>(data.data()), data.size());
            std::wstring lext = safeName.extension().wstring();
            std::transform(lext.begin(), lext.end(), lext.begin(), ::towlower);
            if (lext == L".ovf") {
                ovfXml.assign(reinterpret_cast<const char*>(data.data()), data.size());
            }
        }
    }

    if (ovfXml.empty()) {
        if (err) *err = "No .ovf descriptor found inside .ova archive.";
        return false;
    }
    return ParseOvfXml(ovfXml, destDir, out_cfg);
}

bool ExportVmToOva(const VmConfig& cfg, const std::wstring& out_ova_path, std::string* err) {
    std::error_code ec;
    fs::create_directories(fs::path(out_ova_path).parent_path(), ec);
    std::ofstream tar{fs::path(out_ova_path), std::ios::binary};
    if (!tar) { if (err) *err = "Cannot create .ova file."; return false; }

    std::string name = WToUtf8(cfg.name);
    std::string refs;
    for (size_t i = 0; i < cfg.disks.size(); ++i) {
        std::string fn = WToUtf8(fs::path(cfg.disks[i].path).filename().wstring());
        refs += "    <File ovf:id=\"file" + std::to_string(i) + "\" ovf:href=\"" + fn + "\"/>\n";
    }
    std::string ovf =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<Envelope xmlns=\"http://schemas.dmtf.org/ovf/envelope/1\" xmlns:ovf=\"http://schemas.dmtf.org/ovf/envelope/1\" xmlns:rasd=\"http://schemas.dmtf.org/wbem/wscim/1/cim-schema/2/CIM_ResourceAllocationSettingData\">\n"
        "  <References>\n" + refs + "  </References>\n"
        "  <VirtualSystem ovf:id=\"" + WToUtf8(cfg.id) + "\">\n"
        "    <Name>" + name + "</Name>\n"
        "    <VirtualHardwareSection>\n"
        "      <Item><rasd:ResourceType>3</rasd:ResourceType><rasd:VirtualQuantity>" + std::to_string(cfg.vcpus) + "</rasd:VirtualQuantity></Item>\n"
        "      <Item><rasd:ResourceType>4</rasd:ResourceType><rasd:VirtualQuantity>" + std::to_string(cfg.memory_mb) + "</rasd:VirtualQuantity></Item>\n"
        "    </VirtualHardwareSection>\n"
        "  </VirtualSystem>\n"
        "</Envelope>\n";

    std::vector<uint8_t> ovfBytes(ovf.begin(), ovf.end());
    WriteTarEntry(tar, WToUtf8(cfg.id) + ".ovf", ovfBytes);

    // Include small attached disks (<= 64 MB) inline in the OVA
    for (const auto& d : cfg.disks) {
        fs::path dp(d.path);
        if (fs::exists(dp, ec) && fs::file_size(dp, ec) <= 64ULL * 1024 * 1024) {
            std::ifstream df{dp, std::ios::binary};
            std::vector<uint8_t> dbytes((std::istreambuf_iterator<char>(df)), std::istreambuf_iterator<char>());
            WriteTarEntry(tar, WToUtf8(dp.filename().wstring()), dbytes);
        }
    }

    uint8_t eofPad[1024]{};
    tar.write(reinterpret_cast<const char*>(eofPad), sizeof(eofPad));
    return true;
}

} // namespace noware::v13
