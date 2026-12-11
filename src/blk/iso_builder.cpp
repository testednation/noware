// Pack 5: Pure-C++ Zero-Dependency ISO-9660 Builder & Unattended OS Install Generator
// Builds real ISO-9660 .iso discs from host folders or in-memory files (cloud-init cidata.iso & Windows autounattend.xml).

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "noware/v13_features.h"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

namespace fs = std::filesystem;

namespace noware::v13 {

namespace {

void PutBoth16(uint8_t* p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFF); p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 8);   p[3] = (uint8_t)(v & 0xFF);
}

void PutBoth32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFF); p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF); p[3] = (uint8_t)(v >> 24);
    p[4] = (uint8_t)(v >> 24); p[5] = (uint8_t)((v >> 16) & 0xFF);
    p[6] = (uint8_t)((v >> 8) & 0xFF); p[7] = (uint8_t)(v & 0xFF);
}

void PutStrPad(uint8_t* dst, size_t len, const std::string& src) {
    std::memset(dst, ' ', len);
    size_t n = std::min(len, src.size());
    for (size_t i = 0; i < n; ++i) dst[i] = (uint8_t)std::toupper((unsigned char)src[i]);
}

void AppendDirRec(std::vector<uint8_t>& dir, uint32_t lba, uint32_t size, uint8_t flags, const std::string& ident) {
    uint8_t recLen = (uint8_t)(33 + ident.size() + ((ident.size() % 2 == 0) ? 1 : 0));
    // ISO-9660 directory records must not cross a 2048-byte sector boundary
    size_t secRem = 2048 - (dir.size() % 2048);
    if (secRem < recLen) dir.insert(dir.end(), secRem, 0);

    size_t base = dir.size();
    dir.resize(base + recLen, 0);
    uint8_t* r = dir.data() + base;
    r[0] = recLen;
    PutBoth32(r + 2, lba);
    PutBoth32(r + 10, size);
    r[18] = 126; r[19] = 12; r[20] = 11; // 2026-12-11
    r[25] = flags;
    PutBoth16(r + 28, 1); // volume sequence 1
    r[32] = (uint8_t)ident.size();
    std::memcpy(r + 33, ident.data(), ident.size());
}

std::string SanitizeIsoName(const std::string& in) {
    std::string out;
    for (char c : in) {
        if (std::isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-') out.push_back(c);
        else out.push_back('_');
    }
    if (out.empty()) out = "FILE";
    if (out.size() > 30) out.resize(30);
    return out;
}

} // namespace

bool BuildIso9660FromMemoryFiles(const std::wstring& out_iso_path, const std::string& volume_id,
                                 const std::vector<MemoryIsoFile>& files, std::string* err) {
    // Layout:
    // LBA 0..15  : System Area (32 KB zeros)
    // LBA 16     : Primary Volume Descriptor ('CD001')
    // LBA 17     : Volume Descriptor Set Terminator
    // LBA 18     : Root Directory Extent (1 or more 2048-byte sectors)
    // LBA 18+N   : File Data Extents (sector-aligned)
    const uint32_t rootLba = 18;
    // Estimate root dir sectors first (2 passes for exact LBA)
    uint32_t rootSectors = 1;
    std::vector<uint8_t> rootDir;

    for (int pass = 0; pass < 2; ++pass) {
        rootDir.clear();
        uint32_t curLba = rootLba + rootSectors;
        AppendDirRec(rootDir, rootLba, rootSectors * 2048u, 0x02, std::string(1, '\0')); // '.'
        AppendDirRec(rootDir, rootLba, rootSectors * 2048u, 0x02, std::string(1, '\1')); // '..'
        for (const auto& f : files) {
            std::string nm = SanitizeIsoName(f.name) + ";1";
            uint32_t fsz = (uint32_t)f.data.size();
            AppendDirRec(rootDir, curLba, fsz, 0x00, nm);
            uint32_t secs = (fsz + 2047u) / 2048u;
            if (secs == 0) secs = 1;
            curLba += secs;
        }
        size_t pad = (2048 - (rootDir.size() % 2048)) % 2048;
        rootDir.insert(rootDir.end(), pad, 0);
        uint32_t needed = (uint32_t)(rootDir.size() / 2048);
        if (needed == rootSectors) break;
        rootSectors = needed;
    }

    uint32_t totalSectors = rootLba + rootSectors;
    for (const auto& f : files) {
        uint32_t secs = ((uint32_t)f.data.size() + 2047u) / 2048u;
        totalSectors += (secs ? secs : 1);
    }

    std::error_code ec;
    fs::create_directories(fs::path(out_iso_path).parent_path(), ec);
    std::ofstream of{fs::path(out_iso_path), std::ios::binary};
    if (!of) { if (err) *err = "Cannot create output .iso file."; return false; }

    // LBA 0..15: System area
    std::vector<uint8_t> zeros(16 * 2048, 0);
    of.write(reinterpret_cast<const char*>(zeros.data()), zeros.size());

    // LBA 16: Primary Volume Descriptor
    uint8_t pvd[2048]{};
    pvd[0] = 1;
    std::memcpy(pvd + 1, "CD001", 5);
    pvd[6] = 1;
    PutStrPad(pvd + 8, 32, "NOWARE");
    PutStrPad(pvd + 40, 32, volume_id.empty() ? "NOWARE_ISO" : volume_id);
    PutBoth32(pvd + 80, totalSectors);
    PutBoth16(pvd + 120, 1);
    PutBoth16(pvd + 124, 1);
    PutBoth16(pvd + 128, 2048);
    // Embedded root directory record at offset 156 (34 bytes)
    pvd[156] = 34;
    PutBoth32(pvd + 156 + 2, rootLba);
    PutBoth32(pvd + 156 + 10, (uint32_t)rootDir.size());
    pvd[156 + 25] = 0x02;
    PutBoth16(pvd + 156 + 28, 1);
    pvd[156 + 32] = 1;
    pvd[156 + 33] = 0;
    of.write(reinterpret_cast<const char*>(pvd), 2048);

    // LBA 17: Volume Descriptor Set Terminator
    uint8_t term[2048]{};
    term[0] = 255;
    std::memcpy(term + 1, "CD001", 5);
    term[6] = 1;
    of.write(reinterpret_cast<const char*>(term), 2048);

    // LBA 18+: Root directory
    of.write(reinterpret_cast<const char*>(rootDir.data()), rootDir.size());

    // File data extents
    uint8_t secPad[2048]{};
    for (const auto& f : files) {
        if (!f.data.empty()) {
            of.write(reinterpret_cast<const char*>(f.data.data()), f.data.size());
            size_t rem = f.data.size() % 2048;
            if (rem != 0) of.write(reinterpret_cast<const char*>(secPad), 2048 - rem);
        } else {
            of.write(reinterpret_cast<const char*>(secPad), 2048);
        }
    }
    return true;
}

bool BuildIso9660FromFolder(const std::wstring& src_folder, const std::wstring& out_iso_path,
                            const std::string& volume_id, std::string* err) {
    std::vector<MemoryIsoFile> files;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(fs::path(src_folder), ec)) {
        if (!entry.is_regular_file()) continue;
        if (entry.file_size(ec) > 32ULL * 1024 * 1024) continue;
        std::ifstream f{entry.path(), std::ios::binary};
        if (!f) continue;
        MemoryIsoFile mf{};
        mf.name = entry.path().filename().string();
        mf.data.assign((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        files.push_back(std::move(mf));
    }
    if (files.empty()) {
        if (err) *err = "Source folder contains no files to pack into ISO.";
        return false;
    }
    return BuildIso9660FromMemoryFiles(out_iso_path, volume_id, files, err);
}

bool BuildCloudInitSeedIso(const std::wstring& out_iso_path, const std::string& hostname,
                           const std::string& username, const std::string& password,
                           const std::string& ssh_pubkey, std::string* err) {
    std::string meta = "instance-id: noware-" + hostname + "\nlocal-hostname: " + hostname + "\n";
    std::string user =
        "#cloud-config\n"
        "hostname: " + hostname + "\n"
        "ssh_pwauth: true\n"
        "users:\n"
        "  - name: " + username + "\n"
        "    sudo: ALL=(ALL) NOPASSWD:ALL\n"
        "    groups: sudo,docker\n"
        "    shell: /bin/sh\n"
        "    lock_passwd: false\n"
        "    plain_text_passwd: \"" + password + "\"\n";
    if (!ssh_pubkey.empty()) {
        user += "    ssh_authorized_keys:\n      - " + ssh_pubkey + "\n";
    }
    std::vector<MemoryIsoFile> files = {
        { "meta-data", std::vector<uint8_t>(meta.begin(), meta.end()) },
        { "user-data", std::vector<uint8_t>(user.begin(), user.end()) },
    };
    return BuildIso9660FromMemoryFiles(out_iso_path, "CIDATA", files, err);
}

bool BuildWindowsUnattendIso(const std::wstring& out_iso_path, const std::string& computer_name,
                             const std::string& username, const std::string& password,
                             bool bypass_win11_checks, std::string* err) {
    std::string bypassXml;
    if (bypass_win11_checks) {
        bypassXml =
            "      <RunSynchronous>\n"
            "        <RunSynchronousCommand wcm:action=\"add\"><Order>1</Order><Path>reg add HKLM\\SYSTEM\\Setup\\LabConfig /v BypassTPMCheck /t REG_DWORD /d 1 /f</Path></RunSynchronousCommand>\n"
            "        <RunSynchronousCommand wcm:action=\"add\"><Order>2</Order><Path>reg add HKLM\\SYSTEM\\Setup\\LabConfig /v BypassSecureBootCheck /t REG_DWORD /d 1 /f</Path></RunSynchronousCommand>\n"
            "        <RunSynchronousCommand wcm:action=\"add\"><Order>3</Order><Path>reg add HKLM\\SYSTEM\\Setup\\LabConfig /v BypassRAMCheck /t REG_DWORD /d 1 /f</Path></RunSynchronousCommand>\n"
            "      </RunSynchronous>\n";
    }
    std::string xml =
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
        "<unattend xmlns=\"urn:schemas-microsoft-com:unattend\" xmlns:wcm=\"http://schemas.microsoft.com/WMIConfig/2002/State\">\n"
        "  <settings pass=\"windowsPE\">\n"
        "    <component name=\"Microsoft-Windows-Setup\" processorArchitecture=\"amd64\" publicKeyToken=\"31bf3856ad364e35\" language=\"neutral\" versionScope=\"nonSxS\">\n"
        + bypassXml +
        "    </component>\n"
        "  </settings>\n"
        "  <settings pass=\"specialize\">\n"
        "    <component name=\"Microsoft-Windows-Shell-Setup\" processorArchitecture=\"amd64\" publicKeyToken=\"31bf3856ad364e35\" language=\"neutral\" versionScope=\"nonSxS\">\n"
        "      <ComputerName>" + computer_name + "</ComputerName>\n"
        "    </component>\n"
        "  </settings>\n"
        "  <settings pass=\"oobeSystem\">\n"
        "    <component name=\"Microsoft-Windows-Shell-Setup\" processorArchitecture=\"amd64\" publicKeyToken=\"31bf3856ad364e35\" language=\"neutral\" versionScope=\"nonSxS\">\n"
        "      <UserAccounts><LocalAccounts><LocalAccount wcm:action=\"add\">\n"
        "        <Name>" + username + "</Name><Group>Administrators</Group>\n"
        "        <Password><Value>" + password + "</Value><PlainText>true</PlainText></Password>\n"
        "      </LocalAccount></LocalAccounts></UserAccounts>\n"
        "    </component>\n"
        "  </settings>\n"
        "</unattend>\n";

    std::vector<MemoryIsoFile> files = {
        { "autounattend.xml", std::vector<uint8_t>(xml.begin(), xml.end()) },
    };
    return BuildIso9660FromMemoryFiles(out_iso_path, "UNATTEND", files, err);
}

} // namespace noware::v13
