#pragma once

#include "vm_config.h"
#include <cstdint>
#include <string>
#include <vector>

namespace noware::hc {

// =========================================================================
// 1. VMPal-Inspired Per-VM AI Agent MCP Sandboxed Access Policy
//    Disabled by default; per-VM toggle with instant revoke & audit count.
// =========================================================================
struct AgentAccessPolicy {
    std::wstring vm_id;
    bool enabled = false;           // Off by default for safety (VMPal security model)
    bool allow_screen = true;       // Read framebuffer screenshots
    bool allow_input = true;        // Keyboard / mouse injection inside guest
    bool allow_snapshots = true;    // Create / revert rollback checkpoints
    bool allow_storage = true;      // Inspect / transfer files to guest share
    uint64_t audit_actions = 0;
    std::string last_action = "none";
};

AgentAccessPolicy LoadAgentPolicy(const std::wstring& vm_id);
bool SaveAgentPolicy(const AgentAccessPolicy& policy);
bool RevokeAgentAccess(const std::wstring& vm_id);
bool RecordAgentAction(const std::wstring& vm_id, const std::string& action_desc);

// =========================================================================
// 2. Scale Computing HyperCore: SCRIBE Storage Pool & HEAT Auto-Tiering (0-11)
// =========================================================================
struct HeatDiskPolicy {
    std::wstring vm_id;
    uint32_t ssd_priority = 4;      // 0 = Archive/HDD, 4 = Balanced, 8-11 = Pin to Flash/NVMe
    uint64_t read_ops = 0;
    uint64_t write_ops = 0;
    double   heat_score = 0.0;      // 0..100 computed from IOPS & priority
    std::string active_tier = "Tier 1 (Balanced)";
};

HeatDiskPolicy LoadHeatPolicy(const std::wstring& vm_id);
bool SaveHeatPolicy(const HeatDiskPolicy& policy);
std::string ComputeHeatTier(uint32_t ssd_priority, double heat_score);
HeatDiskPolicy RecordDiskHeatSample(const std::wstring& vm_id, uint64_t reads, uint64_t writes);

// =========================================================================
// 3. Scale Computing HyperCore: Self-Healing HA Watchdog & Cluster HUD
// =========================================================================
struct HaWatchdogPolicy {
    std::wstring vm_id;
    bool enabled = true;
    bool auto_restart_on_crash = true;
    uint32_t min_host_free_gb = 30;
    uint32_t restart_count = 0;
};

HaWatchdogPolicy LoadHaPolicy(const std::wstring& vm_id);
bool SaveHaPolicy(const HaWatchdogPolicy& policy);

struct HyperCoreHudMetrics {
    uint32_t cpu_cores = 0;
    uint64_t ram_total_mb = 0;
    uint64_t ram_avail_mb = 0;
    double   disk_total_gb = 0.0;
    double   disk_free_gb = 0.0;
    bool     disk_guard_ok = true;   // True when free GB >= 30 GB
    bool     ring0_vtx_active = false;
    uint32_t registered_vms = 0;
    uint32_t health_score = 100;     // 0..100 composite cluster health
    std::string health_status = "HEALTHY";
};

HyperCoreHudMetrics QueryHyperCoreHud();
std::string BuildHyperCoreHudJson();

// =========================================================================
// 4. Scale Computing HyperCore: Async DR Replication + SHA-256 Verification
// =========================================================================
struct ReplicationReport {
    std::wstring replica_dir;
    uint32_t files_replicated = 0;
    uint64_t bytes_replicated = 0;
    std::string manifest_sha256;
    bool verified = false;
};

bool ReplicateVmToTarget(const VmConfig& cfg, const std::wstring& target_root_dir,
                         ReplicationReport& out_rep, std::string* err = nullptr);
bool VerifyReplicaManifest(const std::wstring& replica_dir, std::string* err = nullptr);

// =========================================================================
// 5. Dynamic VHDX Capacity Expander (supports Microsoft [MS-VHDX] v1 disks!)
// =========================================================================
bool ExpandVhdxDisk(const std::wstring& vhdx_path, uint64_t new_size_mb, std::string* err = nullptr);

} // namespace noware::hc
