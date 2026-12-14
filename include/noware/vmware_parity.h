#pragma once

#include "vm_config.h"
#include "features.h"
#include <cstdint>
#include <string>
#include <vector>

namespace noware::parity {

// =========================================================================
// 1. Hierarchical VMware-Style Snapshot Tree Manager + AutoProtect
// =========================================================================
struct SnapshotNode {
    std::string id;
    std::string parent_id; // Empty for root snapshot
    std::string name;
    std::string description;
    std::string timestamp;
    std::wstring file_path;
    uint64_t ram_bytes = 0;
    uint64_t compressed_bytes = 0;
    bool is_current = false;
};

struct AutoProtectPolicy {
    bool enabled = false;
    uint32_t interval_minutes = 30;
    uint32_t max_snapshots = 5;
};

struct SnapshotTree {
    std::wstring vm_id;
    std::string current_id;
    std::vector<SnapshotNode> nodes;
    AutoProtectPolicy auto_protect;
};

bool LoadSnapshotTree(const std::wstring& vm_id, SnapshotTree& out_tree);
bool SaveSnapshotTree(const SnapshotTree& tree);
std::string AddSnapshotNode(SnapshotTree& tree, const std::string& name, const std::string& desc,
                            const std::wstring& file_path, uint64_t ram_bytes, uint64_t comp_bytes);
bool SetCurrentSnapshotNode(SnapshotTree& tree, const std::string& snap_id);
bool DeleteSnapshotNode(SnapshotTree& tree, const std::string& snap_id, bool delete_file = true);
int  GetSnapshotDepth(const SnapshotTree& tree, const std::string& snap_id);

// =========================================================================
// 2. Virtual Network Editor (VMnet0 Bridged, VMnet1 Host-Only, VMnet8 NAT,
//    LAN Segments, DHCP, Port Forwarding & Traffic Shaper)
// =========================================================================
enum class VNetKind {
    Bridged = 0,    // VMnet0
    HostOnly = 1,   // VMnet1
    Nat = 2,        // VMnet8
    LanSegment = 3, // Isolated private switch
};

struct TrafficShaper {
    std::string preset_name = "Unlimited (LAN)";
    uint32_t rx_kbps = 0;         // 0 = unlimited
    uint32_t tx_kbps = 0;         // 0 = unlimited
    double   packet_loss_pct = 0.0;
    uint32_t latency_ms = 0;
};

struct VirtualNetworkSwitch {
    std::string name;       // "VMnet0", "VMnet1", "VMnet8", "LAN-Dev"
    VNetKind kind = VNetKind::Nat;
    std::string subnet = "192.168.100.0/24";
    std::string gateway = "192.168.100.2";
    std::string dhcp_start = "192.168.100.128";
    std::string dhcp_end = "192.168.100.254";
    bool dhcp_enabled = true;
    TrafficShaper shaper;
};

std::vector<VirtualNetworkSwitch> LoadVirtualNetworks();
bool SaveVirtualNetworks(const std::vector<VirtualNetworkSwitch>& vnets);
TrafficShaper GetTrafficShaperPreset(int idx); // 0=Unlimited, 1=100Mbps, 2=4G LTE, 3=3G Lossy

// =========================================================================
// 3. Full Clone + Round-Trip VMware .vmx Exporter
// =========================================================================
bool ExportVmToVmx(const VmConfig& cfg, const std::wstring& out_vmx_path, std::string* err = nullptr);
bool CreateFullCloneVm(const VmConfig& src_cfg, const std::wstring& clone_name,
                       const std::wstring& dest_dir, VmConfig& out_clone_cfg, std::string* err = nullptr);

// =========================================================================
// 4. Authenticated VM Encryption (AES-256-GCM + PBKDF2-SHA256 via Windows CNG)
// =========================================================================
bool EncryptFileAes256Gcm(const std::wstring& in_path, const std::wstring& out_path,
                          const std::string& password, std::string* err = nullptr);
bool DecryptFileAes256Gcm(const std::wstring& in_path, const std::wstring& out_path,
                          const std::string& password, std::string* err = nullptr);
bool IsEncryptedNowareFile(const std::wstring& path);

// =========================================================================
// 5. Virtual Disk Manager — Expand Disk Capacity (RAW / Fixed VHD)
// =========================================================================
bool ExpandVirtualDisk(const std::wstring& disk_path, uint64_t new_size_mb, std::string* err = nullptr);

// =========================================================================
// 6. VM Key/Value GuestInfo Variables (vmrun readVariable / writeVariable)
// =========================================================================
bool WriteVmVariable(const std::wstring& vm_id, const std::string& key, const std::string& value);
bool ReadVmVariable(const std::wstring& vm_id, const std::string& key, std::string& out_value);

} // namespace noware::parity
