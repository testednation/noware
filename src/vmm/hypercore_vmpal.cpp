#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>

#include "noware/hypercore_vmpal.h"
#include "noware/accelerator.h"
#include "noware/features.h"
#include "noware/vmware_parity.h"
#include "noware/virtualbox_parity.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

#pragma comment(lib, "bcrypt.lib")

namespace fs = std::filesystem;

namespace noware::hc {

namespace {

std::string WToUtf8(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring SanitizeId(const std::wstring& in) {
    std::wstring out;
    for (wchar_t c : in) {
        if ((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') || c == L'-' || c == L'_')
            out.push_back(c);
        else out.push_back(L'_');
    }
    return out.empty() ? L"default" : out;
}

std::wstring HyperCoreDir() {
    std::wstring d = features::GetNoWareDataRoot() + L"\\hypercore";
    CreateDirectoryW(d.c_str(), nullptr);
    return d;
}

std::string Sha256BytesHex(const uint8_t* data, size_t len) {
    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_HASH_HANDLE hHash = nullptr;
    uint8_t digest[32]{};
    bool ok = false;
    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0 &&
        BCryptCreateHash(hAlg, &hHash, nullptr, 0, nullptr, 0, 0) == 0) {
        uint8_t dummy = 0;
        if (BCryptHashData(hHash, (PUCHAR)(len ? data : &dummy), (ULONG)len, 0) == 0 &&
            BCryptFinishHash(hHash, digest, sizeof(digest), 0) == 0) {
            ok = true;
        }
    }
    if (hHash) BCryptDestroyHash(hHash);
    if (hAlg) BCryptCloseAlgorithmProvider(hAlg, 0);
    if (!ok) return "";
    char hex[65]{};
    for (int i = 0; i < 32; ++i) std::snprintf(hex + i * 2, 3, "%02x", digest[i]);
    return hex;
}

std::string Sha256FileHex(const std::wstring& path) {
    std::ifstream f{ fs::path(path), std::ios::binary };
    if (!f) return "";
    std::vector<uint8_t> buf((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return Sha256BytesHex(buf.data(), buf.size());
}

uint16_t ReadLE16(const uint8_t* p) { uint16_t v = 0; std::memcpy(&v, p, 2); return v; }
uint32_t ReadLE32(const uint8_t* p) { uint32_t v = 0; std::memcpy(&v, p, 4); return v; }
uint64_t ReadLE64(const uint8_t* p) { uint64_t v = 0; std::memcpy(&v, p, 8); return v; }
void WriteLE32(uint8_t* p, uint32_t v) { std::memcpy(p, &v, 4); }
void WriteLE64(uint8_t* p, uint64_t v) { std::memcpy(p, &v, 8); }

uint32_t Crc32cLocal(const uint8_t* data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            crc = (crc & 1u) ? ((crc >> 1) ^ 0x82F63B78u) : (crc >> 1);
        }
    }
    return ~crc;
}

} // namespace

// =========================================================================
// 1. VMPal Per-VM AI Agent MCP Access Policy
// =========================================================================
static std::wstring AgentPolicyPath(const std::wstring& vm_id) {
    return HyperCoreDir() + L"\\agent_" + SanitizeId(vm_id) + L".cfg";
}

AgentAccessPolicy LoadAgentPolicy(const std::wstring& vm_id) {
    AgentAccessPolicy p{};
    p.vm_id = vm_id;
    std::ifstream f{ fs::path(AgentPolicyPath(vm_id)) };
    if (!f) return p;
    std::string line;
    while (std::getline(f, line)) {
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        if (k == "enabled") p.enabled = (v == "1");
        else if (k == "allow_screen") p.allow_screen = (v == "1");
        else if (k == "allow_input") p.allow_input = (v == "1");
        else if (k == "allow_snapshots") p.allow_snapshots = (v == "1");
        else if (k == "allow_storage") p.allow_storage = (v == "1");
        else if (k == "audit_actions") p.audit_actions = std::strtoull(v.c_str(), nullptr, 10);
        else if (k == "last_action") p.last_action = v;
    }
    return p;
}

bool SaveAgentPolicy(const AgentAccessPolicy& p) {
    std::ofstream f{ fs::path(AgentPolicyPath(p.vm_id)), std::ios::trunc };
    if (!f) return false;
    f << "enabled=" << (p.enabled ? 1 : 0) << "\n";
    f << "allow_screen=" << (p.allow_screen ? 1 : 0) << "\n";
    f << "allow_input=" << (p.allow_input ? 1 : 0) << "\n";
    f << "allow_snapshots=" << (p.allow_snapshots ? 1 : 0) << "\n";
    f << "allow_storage=" << (p.allow_storage ? 1 : 0) << "\n";
    f << "audit_actions=" << p.audit_actions << "\n";
    f << "last_action=" << p.last_action << "\n";
    return f.good();
}

bool RevokeAgentAccess(const std::wstring& vm_id) {
    auto p = LoadAgentPolicy(vm_id);
    p.enabled = false;
    p.last_action = "revoked_by_user";
    return SaveAgentPolicy(p);
}

bool RecordAgentAction(const std::wstring& vm_id, const std::string& action_desc) {
    auto p = LoadAgentPolicy(vm_id);
    if (!p.enabled) return false;
    p.audit_actions++;
    p.last_action = action_desc;
    return SaveAgentPolicy(p);
}

// =========================================================================
// 2. Scale Computing SCRIBE / HEAT Auto-Tiering (0..11 SSD Priority)
// =========================================================================
static std::wstring HeatPolicyPath(const std::wstring& vm_id) {
    return HyperCoreDir() + L"\\heat_" + SanitizeId(vm_id) + L".cfg";
}

std::string ComputeHeatTier(uint32_t ssd_priority, double heat_score) {
    if (ssd_priority == 0) return "Tier 2 (Archive / HDD Only)";
    if (ssd_priority >= 8 || (ssd_priority >= 5 && heat_score >= 60.0)) return "Tier 0 (NVMe / Flash Hot)";
    if (ssd_priority >= 3 || heat_score >= 25.0) return "Tier 1 (Balanced Hybrid)";
    return "Tier 2 (Cold Capacity)";
}

HeatDiskPolicy LoadHeatPolicy(const std::wstring& vm_id) {
    HeatDiskPolicy h{};
    h.vm_id = vm_id;
    std::ifstream f{ fs::path(HeatPolicyPath(vm_id)) };
    if (f) {
        std::string line;
        while (std::getline(f, line)) {
            size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string k = line.substr(0, eq), v = line.substr(eq + 1);
            if (k == "ssd_priority") h.ssd_priority = std::min<uint32_t>(11u, (uint32_t)std::strtoul(v.c_str(), nullptr, 10));
            else if (k == "read_ops") h.read_ops = std::strtoull(v.c_str(), nullptr, 10);
            else if (k == "write_ops") h.write_ops = std::strtoull(v.c_str(), nullptr, 10);
            else if (k == "heat_score") h.heat_score = std::atof(v.c_str());
        }
    }
    h.active_tier = ComputeHeatTier(h.ssd_priority, h.heat_score);
    return h;
}

bool SaveHeatPolicy(const HeatDiskPolicy& h) {
    std::ofstream f{ fs::path(HeatPolicyPath(h.vm_id)), std::ios::trunc };
    if (!f) return false;
    f << "ssd_priority=" << std::min<uint32_t>(11u, h.ssd_priority) << "\n";
    f << "read_ops=" << h.read_ops << "\n";
    f << "write_ops=" << h.write_ops << "\n";
    f << "heat_score=" << h.heat_score << "\n";
    return f.good();
}

HeatDiskPolicy RecordDiskHeatSample(const std::wstring& vm_id, uint64_t reads, uint64_t writes) {
    auto h = LoadHeatPolicy(vm_id);
    h.read_ops += reads;
    h.write_ops += writes;
    double weighted = (double)(h.read_ops + h.write_ops * 2ULL);
    double io_heat = std::min(100.0, weighted / 100.0);
    h.heat_score = std::min(100.0, io_heat * 0.65 + (double)h.ssd_priority * 3.5);
    h.active_tier = ComputeHeatTier(h.ssd_priority, h.heat_score);
    SaveHeatPolicy(h);
    return h;
}

// =========================================================================
// 3. Scale Computing Self-Healing HA Watchdog & Cluster HUD
// =========================================================================
static std::wstring HaPolicyPath(const std::wstring& vm_id) {
    return HyperCoreDir() + L"\\ha_" + SanitizeId(vm_id) + L".cfg";
}

HaWatchdogPolicy LoadHaPolicy(const std::wstring& vm_id) {
    HaWatchdogPolicy p{};
    p.vm_id = vm_id;
    std::ifstream f{ fs::path(HaPolicyPath(vm_id)) };
    if (!f) return p;
    std::string line;
    while (std::getline(f, line)) {
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        if (k == "enabled") p.enabled = (v == "1");
        else if (k == "auto_restart") p.auto_restart_on_crash = (v == "1");
        else if (k == "min_free_gb") p.min_host_free_gb = (uint32_t)std::strtoul(v.c_str(), nullptr, 10);
        else if (k == "restart_count") p.restart_count = (uint32_t)std::strtoul(v.c_str(), nullptr, 10);
    }
    return p;
}

bool SaveHaPolicy(const HaWatchdogPolicy& p) {
    std::ofstream f{ fs::path(HaPolicyPath(p.vm_id)), std::ios::trunc };
    if (!f) return false;
    f << "enabled=" << (p.enabled ? 1 : 0) << "\n";
    f << "auto_restart=" << (p.auto_restart_on_crash ? 1 : 0) << "\n";
    f << "min_free_gb=" << p.min_host_free_gb << "\n";
    f << "restart_count=" << p.restart_count << "\n";
    return f.good();
}

HyperCoreHudMetrics QueryHyperCoreHud() {
    HyperCoreHudMetrics m{};
    SYSTEM_INFO si{}; GetSystemInfo(&si);
    m.cpu_cores = si.dwNumberOfProcessors;

    MEMORYSTATUSEX ms{ sizeof(ms) };
    if (GlobalMemoryStatusEx(&ms)) {
        m.ram_total_mb = ms.ullTotalPhys / (1024ULL * 1024ULL);
        m.ram_avail_mb = ms.ullAvailPhys / (1024ULL * 1024ULL);
    }

    ULARGE_INTEGER avail{}, total{}, free_b{};
    if (GetDiskFreeSpaceExW(L"C:\\", &avail, &total, &free_b)) {
        m.disk_total_gb = (double)total.QuadPart / (1024.0 * 1024.0 * 1024.0);
        m.disk_free_gb  = (double)avail.QuadPart / (1024.0 * 1024.0 * 1024.0);
        m.disk_guard_ok = (m.disk_free_gb >= 30.0);
    }

    nw_caps_info caps{};
    m.ring0_vtx_active = accel::IsNowareDriverAvailable(&caps);
    m.registered_vms = (uint32_t)features::LoadAllSavedVmProfiles().size();

    uint32_t score = 100;
    if (!m.ring0_vtx_active) score -= 20;
    if (!m.disk_guard_ok) score -= 35;
    if (m.ram_avail_mb < 1024) score -= 15;
    m.health_score = score;
    m.health_status = (score >= 85) ? "HEALTHY" : (score >= 60 ? "DEGRADED" : "ATTENTION");
    return m;
}

std::string BuildHyperCoreHudJson() {
    auto m = QueryHyperCoreHud();
    char buf[768]{};
    std::snprintf(buf, sizeof(buf),
        "{\"engine\":\"NoWare-HyperCore\",\"cpu_cores\":%u,\"ram_total_mb\":%llu,\"ram_avail_mb\":%llu,"
        "\"disk_total_gb\":%.2f,\"disk_free_gb\":%.2f,\"disk_guard_30gb_ok\":%s,"
        "\"ring0_vtx_active\":%s,\"registered_vms\":%u,\"health_score\":%u,\"health_status\":\"%s\"}",
        m.cpu_cores,
        (unsigned long long)m.ram_total_mb, (unsigned long long)m.ram_avail_mb,
        m.disk_total_gb, m.disk_free_gb,
        m.disk_guard_ok ? "true" : "false",
        m.ring0_vtx_active ? "true" : "false",
        m.registered_vms, m.health_score, m.health_status.c_str());
    return buf;
}

// =========================================================================
// 4. Scale Computing Built-In Async DR Replication + SHA-256 Manifest
// =========================================================================
bool ReplicateVmToTarget(const VmConfig& cfg, const std::wstring& target_root_dir,
                         ReplicationReport& out_rep, std::string* err)
{
    out_rep = {};
    CreateDirectoryW(target_root_dir.c_str(), nullptr);
    std::wstring rep_dir = target_root_dir + L"\\replica_" + SanitizeId(cfg.id);
    CreateDirectoryW(rep_dir.c_str(), nullptr);
    out_rep.replica_dir = rep_dir;

    std::vector<std::wstring> files;
    std::wstring nwvm = rep_dir + L"\\" + SanitizeId(cfg.id) + L".nwvm";
    std::wstring vmx  = rep_dir + L"\\" + SanitizeId(cfg.id) + L".vmx";
    std::wstring vbox = rep_dir + L"\\" + SanitizeId(cfg.id) + L".vbox";

    if (!features::SaveVmProfileFile(nwvm, cfg, err)) return false;
    files.push_back(nwvm);
    if (parity::ExportVmToVmx(cfg, vmx, err)) files.push_back(vmx);
    if (vbox::ExportVmToVbox(cfg, vbox, vbox::ShareMode::Bidirectional, vbox::ShareMode::Bidirectional, err)) files.push_back(vbox);

    // Replicate snapshot tree files if present
    parity::SnapshotTree tree;
    if (parity::LoadSnapshotTree(cfg.id, tree)) {
        for (const auto& n : tree.nodes) {
            if (!n.file_path.empty() && GetFileAttributesW(n.file_path.c_str()) != INVALID_FILE_ATTRIBUTES) {
                std::wstring dst = rep_dir + L"\\" + fs::path(n.file_path).filename().wstring();
                if (CopyFileW(n.file_path.c_str(), dst.c_str(), FALSE)) files.push_back(dst);
            }
        }
    }

    // Build SHA-256 verification manifest
    std::ostringstream man;
    for (const auto& fp : files) {
        std::string h = Sha256FileHex(fp);
        std::string fname = WToUtf8(fs::path(fp).filename().wstring());
        man << h << "  " << fname << "\n";
        out_rep.files_replicated++;
        std::error_code ec;
        out_rep.bytes_replicated += fs::file_size(fs::path(fp), ec);
    }

    std::string man_str = man.str();
    std::wstring man_path = rep_dir + L"\\replica_manifest.sha256";
    {
        std::ofstream mf{ fs::path(man_path), std::ios::binary | std::ios::trunc };
        if (!mf) { if (err) *err = "Cannot write replica SHA-256 manifest"; return false; }
        mf.write(man_str.data(), (std::streamsize)man_str.size());
    }
    out_rep.manifest_sha256 = Sha256BytesHex(reinterpret_cast<const uint8_t*>(man_str.data()), man_str.size());
    out_rep.verified = VerifyReplicaManifest(rep_dir, err);
    return out_rep.verified;
}

bool VerifyReplicaManifest(const std::wstring& replica_dir, std::string* err) {
    std::wstring man_path = replica_dir + L"\\replica_manifest.sha256";
    std::ifstream mf{ fs::path(man_path) };
    if (!mf) { if (err) *err = "Replica manifest missing"; return false; }
    std::string line;
    int checked = 0;
    while (std::getline(mf, line)) {
        if (line.size() < 67) continue;
        std::string expected = line.substr(0, 64);
        std::string fname = line.substr(66);
        while (!fname.empty() && (fname.back() == '\r' || fname.back() == '\n')) fname.pop_back();
        std::wstring fpath = replica_dir + L"\\" + fs::path(fname).wstring();
        std::string actual = Sha256FileHex(fpath);
        if (actual != expected) {
            if (err) *err = "SHA-256 mismatch on replicated file: " + fname;
            return false;
        }
        checked++;
    }
    if (checked == 0) { if (err) *err = "Replica manifest empty"; return false; }
    return true;
}

// =========================================================================
// 5. Dynamic VHDX Capacity Expander ([MS-VHDX] v1)
// =========================================================================
bool ExpandVhdxDisk(const std::wstring& vhdx_path, uint64_t new_size_mb, std::string* err) {
    static const uint8_t kGuidRegionBat[16]      = { 0x66,0x77,0xC2,0x2D, 0x23,0xF6, 0x00,0x42, 0x9D,0x64, 0x11,0x5E, 0x9B,0xFD, 0x4A,0x08 };
    static const uint8_t kGuidRegionMeta[16]     = { 0x06,0xA2,0x7C,0x8B, 0x90,0x47, 0x9A,0x4B, 0xB8,0xFE, 0x57,0x5F, 0x05,0x0F, 0x88,0x6E };
    static const uint8_t kGuidMetaFileParams[16] = { 0x37,0x67,0xA1,0xCA, 0x36,0xFA, 0x43,0x4D, 0xB3,0xB6, 0x33,0xF0, 0xAA,0x44, 0xE7,0x6B };
    static const uint8_t kGuidMetaDiskSize[16]   = { 0x24,0x42,0xA5,0x2F, 0x1B,0xCD, 0x76,0x48, 0xB2,0x11, 0x5D,0xBE, 0xD8,0x3B, 0xF4,0xB8 };
    static const uint8_t kGuidMetaLogSecSize[16] = { 0x1D,0xBF,0x41,0x81, 0x6F,0xA9, 0x09,0x47, 0xBA,0x47, 0xF2,0x33, 0xA8,0xFA, 0xAB,0x5F };

    if (new_size_mb < 1 || new_size_mb > 65536ULL * 1024ULL) {
        if (err) *err = "VHDX target size out of range";
        return false;
    }
    HANDLE h = CreateFileW(vhdx_path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) { if (err) *err = "Cannot open VHDX for resize"; return false; }

    auto read_at = [&](uint64_t off, void* buf, size_t len) -> bool {
        LARGE_INTEGER li{}; li.QuadPart = (LONGLONG)off;
        DWORD nr = 0;
        return SetFilePointerEx(h, li, nullptr, FILE_BEGIN) && ReadFile(h, buf, (DWORD)len, &nr, nullptr) && nr == len;
    };
    auto write_at = [&](uint64_t off, const void* buf, size_t len) -> bool {
        LARGE_INTEGER li{}; li.QuadPart = (LONGLONG)off;
        DWORD nw = 0;
        return SetFilePointerEx(h, li, nullptr, FILE_BEGIN) && WriteFile(h, buf, (DWORD)len, &nw, nullptr) && nw == len;
    };

    uint8_t sig[8]{};
    if (!read_at(0, sig, 8) || std::memcmp(sig, "vhdxfile", 8) != 0) {
        CloseHandle(h); if (err) *err = "Not a valid VHDX file"; return false;
    }

    uint8_t reg[65536]{};
    if (!read_at(192 * 1024, reg, sizeof(reg)) || std::memcmp(reg, "regi", 4) != 0) {
        CloseHandle(h); if (err) *err = "Cannot read VHDX region table"; return false;
    }
    uint32_t reg_count = ReadLE32(reg + 8);
    uint64_t bat_off = 0, meta_off = 0;
    uint32_t bat_len = 0, meta_len = 0;
    for (uint32_t i = 0; i < reg_count && i < 2047; ++i) {
        const uint8_t* ent = reg + 16 + (size_t)i * 32;
        if (std::memcmp(ent, kGuidRegionBat, 16) == 0) { bat_off = ReadLE64(ent + 16); bat_len = ReadLE32(ent + 24); }
        else if (std::memcmp(ent, kGuidRegionMeta, 16) == 0) { meta_off = ReadLE64(ent + 16); meta_len = ReadLE32(ent + 24); }
    }
    if (!bat_off || !meta_off || meta_len < 65536) {
        CloseHandle(h); if (err) *err = "VHDX missing BAT or Metadata region"; return false;
    }

    std::vector<uint8_t> meta(meta_len);
    if (!read_at(meta_off, meta.data(), meta_len) || std::memcmp(meta.data(), "metadata", 8) != 0) {
        CloseHandle(h); if (err) *err = "Invalid VHDX metadata region"; return false;
    }
    uint16_t meta_cnt = ReadLE16(meta.data() + 10);
    uint32_t block_size = 0, flags = 0, lss = 512;
    uint64_t cur_vsize = 0;
    uint32_t vsize_val_off = 0;
    for (uint16_t i = 0; i < meta_cnt && i < 2047; ++i) {
        const uint8_t* ent = meta.data() + 32 + (size_t)i * 32;
        uint32_t off = ReadLE32(ent + 16), len = ReadLE32(ent + 20);
        if ((uint64_t)off + len > meta_len) continue;
        if (std::memcmp(ent, kGuidMetaFileParams, 16) == 0 && len >= 8) {
            block_size = ReadLE32(meta.data() + off);
            flags = ReadLE32(meta.data() + off + 4);
        } else if (std::memcmp(ent, kGuidMetaDiskSize, 16) == 0 && len >= 8) {
            cur_vsize = ReadLE64(meta.data() + off);
            vsize_val_off = off;
        } else if (std::memcmp(ent, kGuidMetaLogSecSize, 16) == 0 && len >= 4) {
            lss = ReadLE32(meta.data() + off);
        }
    }

    if ((flags & 1u) != 0 || (flags & 2u) != 0) {
        CloseHandle(h); if (err) *err = "In-place VHDX resize supports Dynamic VHDX images"; return false;
    }
    uint64_t new_bytes = new_size_mb * 1024ULL * 1024ULL;
    if (block_size == 0 || vsize_val_off == 0 || new_bytes <= cur_vsize) {
        CloseHandle(h); if (err) *err = "New VHDX size must exceed current virtual size"; return false;
    }

    uint64_t chunk_ratio = ((1ULL << 23) * (uint64_t)lss) / block_size;
    if (chunk_ratio == 0) chunk_ratio = 1;
    uint64_t new_blocks = (new_bytes + block_size - 1) / block_size;
    uint64_t needed_entries = new_blocks + ((new_blocks > 0) ? ((new_blocks - 1) / chunk_ratio) : 0);
    if (needed_entries * 8ULL > bat_len) {
        // Relocate expanded BAT cleanly to end of file (1 MB aligned) and update both Region Tables!
        LARGE_INTEGER fsz{}; GetFileSizeEx(h, &fsz);
        uint64_t new_bat_off = ((uint64_t)fsz.QuadPart + 0xFFFFFULL) & ~0xFFFFFULL;
        uint32_t new_bat_len = (uint32_t)(((needed_entries * 8ULL) + 0xFFFFFULL) & ~0xFFFFFULL);
        std::vector<uint8_t> old_bat(bat_len, 0);
        if (!read_at(bat_off, old_bat.data(), bat_len)) { CloseHandle(h); return false; }
        std::vector<uint8_t> new_bat(new_bat_len, 0);
        std::memcpy(new_bat.data(), old_bat.data(), old_bat.size());
        if (!write_at(new_bat_off, new_bat.data(), new_bat.size())) { CloseHandle(h); return false; }

        for (uint32_t i = 0; i < reg_count && i < 2047; ++i) {
            uint8_t* ent = reg + 16 + (size_t)i * 32;
            if (std::memcmp(ent, kGuidRegionBat, 16) == 0) {
                WriteLE64(ent + 16, new_bat_off);
                WriteLE32(ent + 24, new_bat_len);
            }
        }
        WriteLE32(reg + 4, 0);
        WriteLE32(reg + 4, Crc32cLocal(reg, sizeof(reg)));
        write_at(192 * 1024, reg, sizeof(reg));
        write_at(256 * 1024, reg, sizeof(reg));
    }

    // Update VirtualDiskSize in Metadata Region
    uint8_t sz_raw[8]{};
    WriteLE64(sz_raw, new_bytes);
    if (!write_at(meta_off + vsize_val_off, sz_raw, 8)) {
        CloseHandle(h); if (err) *err = "Failed updating VHDX VirtualDiskSize metadata"; return false;
    }

    FlushFileBuffers(h);
    CloseHandle(h);
    return true;
}

} // namespace noware::hc
