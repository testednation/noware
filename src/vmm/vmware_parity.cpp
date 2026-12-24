#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#include "noware/vmware_parity.h"
#include "noware/virtualbox_parity.h"
#include "noware/hypercore_vmpal.h"
#include "noware/block.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>

#pragma comment(lib, "bcrypt.lib")

namespace fs = std::filesystem;

namespace noware::parity {

namespace {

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

std::string NowTimestamp() {
    std::time_t t = std::time(nullptr);
    std::tm tm{};
    localtime_s(&tm, &t);
    char b[32]{};
    std::snprintf(b, sizeof(b), "%04d-%02d-%02d %02d:%02d:%02d",
        tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
    return b;
}

std::wstring SanitizeName(const std::wstring& s) {
    std::wstring out;
    for (wchar_t c : s) {
        if ((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') || c == L'-' || c == L'_')
            out.push_back(c);
        else if (c == L' ') out.push_back(L'_');
    }
    return out.empty() ? L"vm" : out;
}

std::wstring SnapTreeFilePath(const std::wstring& vm_id) {
    std::wstring dir = features::GetNoWareDataRoot() + L"\\snapshots";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir + L"\\" + SanitizeName(vm_id) + L"_tree.cfg";
}

} // namespace

// =========================================================================
// 1. Hierarchical Snapshot Tree Manager
// =========================================================================
bool LoadSnapshotTree(const std::wstring& vm_id, SnapshotTree& out_tree) {
    out_tree = SnapshotTree{};
    out_tree.vm_id = vm_id;
    std::ifstream f{ fs::path(SnapTreeFilePath(vm_id)) };
    if (!f) return false;
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        if (line.rfind("current=", 0) == 0) { out_tree.current_id = line.substr(8); continue; }
        if (line.rfind("autoprotect=", 0) == 0) {
            int en = 0, iv = 30, mx = 5;
            if (std::sscanf(line.c_str() + 12, "%d,%d,%d", &en, &iv, &mx) >= 1) {
                out_tree.auto_protect.enabled = (en != 0);
                out_tree.auto_protect.interval_minutes = (uint32_t)std::max(1, iv);
                out_tree.auto_protect.max_snapshots = (uint32_t)std::max(1, mx);
            }
            continue;
        }
        if (line.rfind("node=", 0) == 0) {
            std::vector<std::string> parts;
            std::stringstream ss(line.substr(5));
            std::string item;
            while (std::getline(ss, item, '|')) parts.push_back(item);
            if (parts.size() >= 8) {
                SnapshotNode n{};
                n.id = parts[0];
                n.parent_id = parts[1];
                n.name = parts[2];
                n.description = parts[3];
                n.timestamp = parts[4];
                n.file_path = Utf8ToW(parts[5]);
                n.ram_bytes = std::strtoull(parts[6].c_str(), nullptr, 10);
                n.compressed_bytes = std::strtoull(parts[7].c_str(), nullptr, 10);
                n.is_current = (n.id == out_tree.current_id);
                out_tree.nodes.push_back(std::move(n));
            }
        }
    }
    return true;
}

bool SaveSnapshotTree(const SnapshotTree& tree) {
    std::ofstream f{ fs::path(SnapTreeFilePath(tree.vm_id)) };
    if (!f) return false;
    f << "# NoWare Workstation v2.0 Snapshot Tree\n";
    f << "current=" << tree.current_id << "\n";
    f << "autoprotect=" << (tree.auto_protect.enabled ? 1 : 0) << ","
      << tree.auto_protect.interval_minutes << "," << tree.auto_protect.max_snapshots << "\n";
    auto clean = [](std::string s) {
        for (char& c : s) if (c == '|' || c == '\n' || c == '\r') c = ' ';
        return s;
    };
    for (const auto& n : tree.nodes) {
        f << "node=" << clean(n.id) << "|" << clean(n.parent_id) << "|"
          << clean(n.name) << "|" << clean(n.description) << "|"
          << clean(n.timestamp) << "|" << clean(WToUtf8(n.file_path)) << "|"
          << n.ram_bytes << "|" << n.compressed_bytes << "\n";
    }
    return true;
}

std::string AddSnapshotNode(SnapshotTree& tree, const std::string& name, const std::string& desc,
                            const std::wstring& file_path, uint64_t ram_bytes, uint64_t comp_bytes) {
    SnapshotNode n{};
    n.id = "snap-" + std::to_string(tree.nodes.size() + 1) + "-" + std::to_string((unsigned long long)GetTickCount64() % 10000);
    n.parent_id = tree.current_id;
    n.name = name.empty() ? ("Snapshot #" + std::to_string(tree.nodes.size() + 1)) : name;
    n.description = desc;
    n.timestamp = NowTimestamp();
    n.file_path = file_path;
    n.ram_bytes = ram_bytes;
    n.compressed_bytes = comp_bytes;
    for (auto& existing : tree.nodes) existing.is_current = false;
    n.is_current = true;
    tree.current_id = n.id;
    tree.nodes.push_back(n);
    SaveSnapshotTree(tree);
    return n.id;
}

bool SetCurrentSnapshotNode(SnapshotTree& tree, const std::string& snap_id) {
    bool found = false;
    for (auto& n : tree.nodes) {
        n.is_current = (n.id == snap_id);
        if (n.is_current) found = true;
    }
    if (!found) return false;
    tree.current_id = snap_id;
    SaveSnapshotTree(tree);
    return true;
}

bool DeleteSnapshotNode(SnapshotTree& tree, const std::string& snap_id, bool delete_file) {
    auto it = std::find_if(tree.nodes.begin(), tree.nodes.end(), [&](const SnapshotNode& n) { return n.id == snap_id; });
    if (it == tree.nodes.end()) return false;
    std::string parent = it->parent_id;
    std::wstring fpath = it->file_path;
    tree.nodes.erase(it);
    // Re-parent direct children cleanly to deleted node's parent (VMware Snapshot Consolidation semantics!)
    for (auto& n : tree.nodes) {
        if (n.parent_id == snap_id) n.parent_id = parent;
    }
    if (tree.current_id == snap_id) {
        tree.current_id = parent;
        for (auto& n : tree.nodes) n.is_current = (n.id == tree.current_id);
    }
    if (delete_file && !fpath.empty()) DeleteFileW(fpath.c_str());
    SaveSnapshotTree(tree);
    return true;
}

int GetSnapshotDepth(const SnapshotTree& tree, const std::string& snap_id) {
    int depth = 0;
    std::string cur = snap_id;
    for (int guard = 0; guard < 32 && !cur.empty(); ++guard) {
        auto it = std::find_if(tree.nodes.begin(), tree.nodes.end(), [&](const SnapshotNode& n) { return n.id == cur; });
        if (it == tree.nodes.end() || it->parent_id.empty()) break;
        cur = it->parent_id;
        depth++;
    }
    return depth;
}

// =========================================================================
// 2. Virtual Network Editor (VMnet0 / VMnet1 / VMnet8 + Traffic Shaper)
// =========================================================================
TrafficShaper GetTrafficShaperPreset(int idx) {
    switch (idx % 4) {
        case 0: return { "Unlimited (LAN)",         0,     0,    0.0,   0 };
        case 1: return { "100 Mbps Office",    100000, 100000,  0.0,   2 };
        case 2: return { "4G LTE (25M / 40ms)", 25000, 10000,   0.2,  40 };
        default:return { "3G Edge (1M / 2% Loss)",1000,  512,   2.0, 180 };
    }
}

static std::vector<VirtualNetworkSwitch> DefaultVirtualNetworks() {
    return {
        { "VMnet0", VNetKind::Bridged,    "Auto-Bridged",      "Host LAN",       "",                "",                false, GetTrafficShaperPreset(0) },
        { "VMnet1", VNetKind::HostOnly,   "192.168.56.0/24",   "192.168.56.1",   "192.168.56.100",  "192.168.56.200",  true,  GetTrafficShaperPreset(0) },
        { "VMnet8", VNetKind::Nat,        "10.0.2.0/24",       "10.0.2.2",       "10.0.2.15",       "10.0.2.250",      true,  GetTrafficShaperPreset(0) },
        { "LAN-1",  VNetKind::LanSegment, "172.16.10.0/24",    "Isolated",       "",                "",                false, GetTrafficShaperPreset(0) },
    };
}

static std::wstring VNetConfigPath() {
    return features::GetNoWareDataRoot() + L"\\vnet_config.cfg";
}

std::vector<VirtualNetworkSwitch> LoadVirtualNetworks() {
    std::ifstream f{ fs::path(VNetConfigPath()) };
    if (!f) return DefaultVirtualNetworks();
    std::vector<VirtualNetworkSwitch> out;
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> p;
        std::stringstream ss(line);
        std::string item;
        while (std::getline(ss, item, '|')) p.push_back(item);
        if (p.size() >= 12) {
            VirtualNetworkSwitch v{};
            v.name = p[0];
            v.kind = (VNetKind)std::atoi(p[1].c_str());
            v.subnet = p[2];
            v.gateway = p[3];
            v.dhcp_start = p[4];
            v.dhcp_end = p[5];
            v.dhcp_enabled = (std::atoi(p[6].c_str()) != 0);
            v.shaper.preset_name = p[7];
            v.shaper.rx_kbps = (uint32_t)std::strtoul(p[8].c_str(), nullptr, 10);
            v.shaper.tx_kbps = (uint32_t)std::strtoul(p[9].c_str(), nullptr, 10);
            v.shaper.packet_loss_pct = std::atof(p[10].c_str());
            v.shaper.latency_ms = (uint32_t)std::strtoul(p[11].c_str(), nullptr, 10);
            out.push_back(std::move(v));
        }
    }
    return out.empty() ? DefaultVirtualNetworks() : out;
}

bool SaveVirtualNetworks(const std::vector<VirtualNetworkSwitch>& vnets) {
    std::ofstream f{ fs::path(VNetConfigPath()) };
    if (!f) return false;
    f << "# NoWare Virtual Network Editor Configuration\n";
    for (const auto& v : vnets) {
        f << v.name << "|" << (int)v.kind << "|" << v.subnet << "|" << v.gateway << "|"
          << v.dhcp_start << "|" << v.dhcp_end << "|" << (v.dhcp_enabled ? 1 : 0) << "|"
          << v.shaper.preset_name << "|" << v.shaper.rx_kbps << "|" << v.shaper.tx_kbps << "|"
          << v.shaper.packet_loss_pct << "|" << v.shaper.latency_ms << "\n";
    }
    return true;
}

// =========================================================================
// 3. Full Clone + Round-Trip VMware Workstation 17.x .vmx Exporter
// =========================================================================
bool ExportVmToVmx(const VmConfig& cfg, const std::wstring& out_vmx_path, std::string* err) {
    std::ofstream f{ fs::path(out_vmx_path) };
    if (!f) {
        if (err) *err = "Cannot create .vmx file";
        return false;
    }
    f << ".encoding = \"UTF-8\"\n";
    f << "config.version = \"8\"\n";
    f << "virtualHW.version = \"21\"\n";
    f << "displayName = \"" << WToUtf8(cfg.name) << "\"\n";
    f << "memsize = \"" << cfg.memory_mb << "\"\n";
    f << "numvcpus = \"" << cfg.vcpus << "\"\n";
    f << "firmware = \"" << (cfg.firmware == FirmwareMode::Uefi ? "efi" : "bios") << "\"\n";
    f << "guestOS = \"windows11-64\"\n";
    f << "vhv.enable = \"" << (cfg.enable_nested_virt ? "TRUE" : "FALSE") << "\"\n";
    f << "mks.enable3d = \"" << (cfg.enable_3d ? "TRUE" : "FALSE") << "\"\n";
    f << "svga.vramSize = \"" << ((uint64_t)(cfg.vram_mb ? cfg.vram_mb : 128) * 1024ULL * 1024ULL) << "\"\n";
    f << "vtpm.present = \"" << (cfg.enable_tpm2 ? "TRUE" : "FALSE") << "\"\n";
    f << "sound.present = \"" << (cfg.enable_audio ? "TRUE" : "FALSE") << "\"\n";
    f << "usb_xhci.present = \"" << (cfg.enable_usb_xhci ? "TRUE" : "FALSE") << "\"\n";
    f << "ethernet0.present = \"" << (cfg.enable_net ? "TRUE" : "FALSE") << "\"\n";
    f << "ethernet0.connectionType = \"" << (cfg.net_mode.empty() ? "nat" : cfg.net_mode) << "\"\n";
    f << "ethernet0.virtualDev = \"e1000e\"\n";
    f << "scsi0.present = \"TRUE\"\n";
    f << "scsi0.virtualDev = \"lsisas1068\"\n";
    for (size_t i = 0; i < cfg.disks.size(); ++i) {
        f << "scsi0:" << i << ".present = \"TRUE\"\n";
        f << "scsi0:" << i << ".fileName = \"" << WToUtf8(cfg.disks[i].path) << "\"\n";
    }
    if (!cfg.iso_path.empty()) {
        f << "ide1:0.present = \"TRUE\"\n";
        f << "ide1:0.deviceType = \"cdrom-image\"\n";
        f << "ide1:0.fileName = \"" << WToUtf8(cfg.iso_path) << "\"\n";
        f << "ide1:0.startConnected = \"TRUE\"\n";
    }
    f << "isolation.tools.copy.disable = \"FALSE\"\n";
    f << "isolation.tools.paste.disable = \"FALSE\"\n";
    f << "sharedFolder0.present = \"TRUE\"\n";
    f << "sharedFolder0.enabled = \"TRUE\"\n";
    f << "sharedFolder0.hostPath = \"" << WToUtf8(cfg.shared_folder_path) << "\"\n";
    f << "sharedFolder0.guestName = \"noware\"\n";
    f << "sharedFolder.maxNum = \"1\"\n";
    return true;
}

bool CreateFullCloneVm(const VmConfig& src_cfg, const std::wstring& clone_name,
                       const std::wstring& dest_dir, VmConfig& out_clone_cfg, std::string* err) {
    std::wstring safe = SanitizeName(clone_name);
    std::wstring clone_dir = dest_dir + L"\\" + safe;
    std::error_code ec;
    fs::create_directories(fs::path(clone_dir), ec);

    out_clone_cfg = src_cfg;
    out_clone_cfg.id = safe;
    out_clone_cfg.name = clone_name;
    out_clone_cfg.vm_dir = clone_dir;
    out_clone_cfg.disks.clear();

    for (size_t i = 0; i < src_cfg.disks.size(); ++i) {
        const auto& sd = src_cfg.disks[i];
        fs::path sp(sd.path);
        fs::path dp = fs::path(clone_dir) / (L"disk" + std::to_wstring(i) + sp.extension().wstring());
        if (fs::exists(sp, ec)) {
            if (!fs::copy_file(sp, dp, fs::copy_options::overwrite_existing, ec)) {
                if (err) *err = "Failed to copy disk for full clone: " + ec.message();
                return false;
            }
        }
        DiskAttachment nd = sd;
        nd.path = dp.wstring();
        nd.use_cow_overlay = false; // Full clone owns an independent writable copy!
        out_clone_cfg.disks.push_back(nd);
    }

    features::SaveVmProfileFile(clone_dir + L"\\" + safe + L".nwvm", out_clone_cfg, nullptr);
    ExportVmToVmx(out_clone_cfg, clone_dir + L"\\" + safe + L".vmx", nullptr);
    return true;
}

// =========================================================================
// 4. Authenticated VM Encryption (AES-256-GCM + PBKDF2-SHA256 via Windows CNG)
// =========================================================================
namespace {

#pragma pack(push, 1)
struct NwEncHeader {
    char magic[8];     // "NWENC200"
    uint32_t version;  // 1
    uint32_t iters;    // 100000
    uint8_t salt[16];
    uint8_t nonce[12];
    uint8_t tag[16];
    uint64_t plain_size;
};
#pragma pack(pop)

bool DeriveKeyPbkdf2(const std::string& password, const uint8_t salt[16], uint32_t iters, uint8_t out_key[32]) {
    BCRYPT_ALG_HANDLE hPrf = nullptr;
    if (BCryptOpenAlgorithmProvider(&hPrf, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG) != 0)
        return false;
    NTSTATUS st = BCryptDeriveKeyPBKDF2(
        hPrf,
        (PUCHAR)password.data(), (ULONG)password.size(),
        (PUCHAR)salt, 16,
        iters,
        out_key, 32, 0);
    BCryptCloseAlgorithmProvider(hPrf, 0);
    return st == 0;
}

} // namespace

bool IsEncryptedNowareFile(const std::wstring& path) {
    std::ifstream f{ fs::path(path), std::ios::binary };
    if (!f) return false;
    char magic[8]{};
    f.read(magic, 8);
    return f.gcount() == 8 && std::memcmp(magic, "NWENC200", 8) == 0;
}

bool EncryptFileAes256Gcm(const std::wstring& in_path, const std::wstring& out_path,
                          const std::string& password, std::string* err) {
    if (password.empty()) { if (err) *err = "Password cannot be empty"; return false; }
    std::ifstream fin{ fs::path(in_path), std::ios::binary };
    if (!fin) { if (err) *err = "Cannot open input file"; return false; }
    std::vector<uint8_t> plain((std::istreambuf_iterator<char>(fin)), std::istreambuf_iterator<char>());

    NwEncHeader hdr{};
    std::memcpy(hdr.magic, "NWENC200", 8);
    hdr.version = 1;
    hdr.iters = 100000;
    hdr.plain_size = plain.size();
    BCryptGenRandom(nullptr, hdr.salt, sizeof(hdr.salt), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    BCryptGenRandom(nullptr, hdr.nonce, sizeof(hdr.nonce), BCRYPT_USE_SYSTEM_PREFERRED_RNG);

    uint8_t key[32]{};
    if (!DeriveKeyPbkdf2(password, hdr.salt, hdr.iters, key)) {
        if (err) *err = "PBKDF2 key derivation failed";
        return false;
    }

    BCRYPT_ALG_HANDLE hAes = nullptr;
    BCRYPT_KEY_HANDLE hKey = nullptr;
    bool ok = false;
    std::vector<uint8_t> cipher(plain.size());

    if (BCryptOpenAlgorithmProvider(&hAes, BCRYPT_AES_ALGORITHM, nullptr, 0) == 0 &&
        BCryptSetProperty(hAes, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_GCM, sizeof(BCRYPT_CHAIN_MODE_GCM), 0) == 0 &&
        BCryptGenerateSymmetricKey(hAes, &hKey, nullptr, 0, key, 32, 0) == 0)
    {
        BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO auth{};
        BCRYPT_INIT_AUTH_MODE_INFO(auth);
        auth.pbNonce = hdr.nonce;
        auth.cbNonce = sizeof(hdr.nonce);
        auth.pbTag = hdr.tag;
        auth.cbTag = sizeof(hdr.tag);
        auth.pbAuthData = (PUCHAR)hdr.magic;
        auth.cbAuthData = 8;

        ULONG out_len = 0;
        uint8_t dummy = 0;
        NTSTATUS st = BCryptEncrypt(
            hKey,
            plain.empty() ? &dummy : plain.data(), (ULONG)plain.size(),
            &auth, nullptr, 0,
            cipher.empty() ? &dummy : cipher.data(), (ULONG)cipher.size(),
            &out_len, 0);
        ok = (st == 0);
    }
    if (hKey) BCryptDestroyKey(hKey);
    if (hAes) BCryptCloseAlgorithmProvider(hAes, 0);
    SecureZeroMemory(key, sizeof(key));

    if (!ok) { if (err) *err = "AES-256-GCM encryption failed"; return false; }

    std::ofstream fout{ fs::path(out_path), std::ios::binary | std::ios::trunc };
    if (!fout) { if (err) *err = "Cannot create encrypted output file"; return false; }
    fout.write(reinterpret_cast<const char*>(&hdr), sizeof(hdr));
    if (!cipher.empty()) fout.write(reinterpret_cast<const char*>(cipher.data()), cipher.size());
    return fout.good();
}

bool DecryptFileAes256Gcm(const std::wstring& in_path, const std::wstring& out_path,
                          const std::string& password, std::string* err) {
    std::ifstream fin{ fs::path(in_path), std::ios::binary };
    if (!fin) { if (err) *err = "Cannot open encrypted file"; return false; }
    NwEncHeader hdr{};
    fin.read(reinterpret_cast<char*>(&hdr), sizeof(hdr));
    if (fin.gcount() != sizeof(hdr) || std::memcmp(hdr.magic, "NWENC200", 8) != 0) {
        if (err) *err = "Not a valid NoWare AES-256-GCM encrypted file";
        return false;
    }
    std::vector<uint8_t> cipher((std::istreambuf_iterator<char>(fin)), std::istreambuf_iterator<char>());
    if (cipher.size() != hdr.plain_size) {
        if (err) *err = "Encrypted file size mismatch";
        return false;
    }

    uint8_t key[32]{};
    if (!DeriveKeyPbkdf2(password, hdr.salt, hdr.iters, key)) {
        if (err) *err = "PBKDF2 key derivation failed";
        return false;
    }

    BCRYPT_ALG_HANDLE hAes = nullptr;
    BCRYPT_KEY_HANDLE hKey = nullptr;
    bool ok = false;
    std::vector<uint8_t> plain(cipher.size());

    if (BCryptOpenAlgorithmProvider(&hAes, BCRYPT_AES_ALGORITHM, nullptr, 0) == 0 &&
        BCryptSetProperty(hAes, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_GCM, sizeof(BCRYPT_CHAIN_MODE_GCM), 0) == 0 &&
        BCryptGenerateSymmetricKey(hAes, &hKey, nullptr, 0, key, 32, 0) == 0)
    {
        BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO auth{};
        BCRYPT_INIT_AUTH_MODE_INFO(auth);
        auth.pbNonce = hdr.nonce;
        auth.cbNonce = sizeof(hdr.nonce);
        auth.pbTag = hdr.tag;
        auth.cbTag = sizeof(hdr.tag);
        auth.pbAuthData = (PUCHAR)hdr.magic;
        auth.cbAuthData = 8;

        ULONG out_len = 0;
        uint8_t dummy = 0;
        NTSTATUS st = BCryptDecrypt(
            hKey,
            cipher.empty() ? &dummy : cipher.data(), (ULONG)cipher.size(),
            &auth, nullptr, 0,
            plain.empty() ? &dummy : plain.data(), (ULONG)plain.size(),
            &out_len, 0);
        ok = (st == 0);
    }
    if (hKey) BCryptDestroyKey(hKey);
    if (hAes) BCryptCloseAlgorithmProvider(hAes, 0);
    SecureZeroMemory(key, sizeof(key));

    if (!ok) { if (err) *err = "Decryption failed (wrong password or corrupted/tampered data)"; return false; }

    std::ofstream fout{ fs::path(out_path), std::ios::binary | std::ios::trunc };
    if (!fout) { if (err) *err = "Cannot create decrypted output file"; return false; }
    if (!plain.empty()) fout.write(reinterpret_cast<const char*>(plain.data()), plain.size());
    return fout.good();
}

// =========================================================================
// 5. Virtual Disk Manager — Expand Disk Capacity (RAW / Fixed VHD)
// =========================================================================
static uint32_t BSwap32(uint32_t v) { return _byteswap_ulong(v); }
static uint64_t BSwap64(uint64_t v) { return _byteswap_uint64(v); }

bool ExpandVirtualDisk(const std::wstring& disk_path, uint64_t new_size_mb, std::string* err) {
    if (new_size_mb < 1 || new_size_mb > 1048576) {
        if (err) *err = "Target size must be between 1 MB and 1 TB";
        return false;
    }
    HANDLE h = CreateFileW(disk_path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (err) *err = "Cannot open disk image for resize";
        return false;
    }
    LARGE_INTEGER cur_sz{};
    GetFileSizeEx(h, &cur_sz);
    uint64_t new_bytes = new_size_mb * 1024ULL * 1024ULL;

    // Check if Microsoft VHDX ("vhdxfile" at offset 0) or VirtualBox VDI (0xBEDA107F at offset 0x40)
    if (cur_sz.QuadPart >= 512) {
        uint8_t vdi_hdr[0x44]{};
        DWORD vnr = 0;
        if (ReadFile(h, vdi_hdr, sizeof(vdi_hdr), &vnr, nullptr) && vnr == sizeof(vdi_hdr)) {
            if (std::memcmp(vdi_hdr, "vhdxfile", 8) == 0) {
                CloseHandle(h);
                return hc::ExpandVhdxDisk(disk_path, new_size_mb, err);
            }
            uint32_t vmagic = 0;
            std::memcpy(&vmagic, vdi_hdr + 0x40, 4);
            if (vmagic == 0xBEDA107Fu) {
                CloseHandle(h);
                return vbox::ExpandVdiDisk(disk_path, new_size_mb, err);
            }
        }
    }

    // Check if Fixed VHD ("conectix" footer in last 512 bytes)
    bool is_fixed_vhd = false;
    uint8_t footer[512]{};
    if (cur_sz.QuadPart >= 512) {
        LARGE_INTEGER off{}; off.QuadPart = cur_sz.QuadPart - 512;
        SetFilePointerEx(h, off, nullptr, FILE_BEGIN);
        DWORD nr = 0;
        if (ReadFile(h, footer, 512, &nr, nullptr) && nr == 512 && std::memcmp(footer, "conectix", 8) == 0) {
            uint32_t disk_type = BSwap32(*reinterpret_cast<uint32_t*>(footer + 60));
            if (disk_type == 2) is_fixed_vhd = true;
            else {
                CloseHandle(h);
                if (err) *err = "Only RAW/IMG and Fixed VHD direct in-place expansion supported; convert dynamic VHD first";
                return false;
            }
        }
    }

    uint64_t cur_data_bytes = is_fixed_vhd ? (uint64_t)(cur_sz.QuadPart - 512) : (uint64_t)cur_sz.QuadPart;
    if (new_bytes <= cur_data_bytes) {
        CloseHandle(h);
        if (err) *err = "New size must be strictly larger than current disk size";
        return false;
    }

    if (is_fixed_vhd) {
        // Zero old footer position, extend file to new_bytes + 512, update VHD footer sizes & checksum!
        uint8_t zeros[512]{};
        LARGE_INTEGER old_foot{}; old_foot.QuadPart = cur_sz.QuadPart - 512;
        SetFilePointerEx(h, old_foot, nullptr, FILE_BEGIN);
        DWORD nw = 0;
        WriteFile(h, zeros, 512, &nw, nullptr);

        uint64_t be_sz = BSwap64(new_bytes);
        std::memcpy(footer + 40, &be_sz, 8); // original_size
        std::memcpy(footer + 48, &be_sz, 8); // current_size
        std::memset(footer + 64, 0, 4);      // zero checksum before recomputing
        uint32_t sum = 0;
        for (int i = 0; i < 512; ++i) sum += footer[i];
        uint32_t cksum = BSwap32(~sum);
        std::memcpy(footer + 64, &cksum, 4);

        LARGE_INTEGER new_foot{}; new_foot.QuadPart = (LONGLONG)new_bytes;
        SetFilePointerEx(h, new_foot, nullptr, FILE_BEGIN);
        WriteFile(h, footer, 512, &nw, nullptr);
        SetEndOfFile(h);
    } else {
        LARGE_INTEGER target{}; target.QuadPart = (LONGLONG)new_bytes;
        SetFilePointerEx(h, target, nullptr, FILE_BEGIN);
        SetEndOfFile(h);
    }

    CloseHandle(h);
    return true;
}

// =========================================================================
// 6. VM Key/Value GuestInfo Variables (vmrun readVariable / writeVariable)
// =========================================================================
static std::wstring VarsFilePath(const std::wstring& vm_id) {
    std::wstring dir = features::GetNoWareDataRoot() + L"\\vars";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir + L"\\" + SanitizeName(vm_id) + L".vars";
}

bool WriteVmVariable(const std::wstring& vm_id, const std::string& key, const std::string& value) {
    std::vector<std::pair<std::string, std::string>> kvs;
    {
        std::ifstream fin{ fs::path(VarsFilePath(vm_id)) };
        std::string line;
        while (std::getline(fin, line)) {
            size_t eq = line.find('=');
            if (eq != std::string::npos) kvs.push_back({ line.substr(0, eq), line.substr(eq + 1) });
        }
    }
    bool updated = false;
    for (auto& kv : kvs) {
        if (kv.first == key) { kv.second = value; updated = true; break; }
    }
    if (!updated) kvs.push_back({ key, value });
    std::ofstream fout{ fs::path(VarsFilePath(vm_id)), std::ios::trunc };
    if (!fout) return false;
    for (const auto& kv : kvs) fout << kv.first << "=" << kv.second << "\n";
    return true;
}

bool ReadVmVariable(const std::wstring& vm_id, const std::string& key, std::string& out_value) {
    std::ifstream fin{ fs::path(VarsFilePath(vm_id)) };
    if (!fin) return false;
    std::string line;
    while (std::getline(fin, line)) {
        size_t eq = line.find('=');
        if (eq != std::string::npos && line.substr(0, eq) == key) {
            out_value = line.substr(eq + 1);
            return true;
        }
    }
    return false;
}

} // namespace noware::parity
