#include "noware/block.h"
#include "noware/features.h"
#include "noware/v13_features.h"
#include "noware/vmware_parity.h"
#include "noware/hypercore_vmpal.h"
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>
#include <windows.h>

static int g_pass = 0;
static int g_fail = 0;

static void Check(bool cond, const char* msg) {
    if (cond) {
        std::printf("[PASS] %s\n", msg);
        ++g_pass;
    } else {
        std::printf("[FAIL] %s\n", msg);
        ++g_fail;
    }
}

int main() {
    std::printf("=== NoWare v2.2.0 — Real [MS-VHDX]/ReFS + VMPal MCP + Scale HyperCore Test Suite ===\n\n");

    wchar_t tmp_dir[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tmp_dir);
    std::wstring base = std::wstring(tmp_dir) + L"noware_v220_test";
    CreateDirectoryW(base.c_str(), nullptr);

    // -------------------------------------------------------------------------
    // 1. Real Windows Server 29706 WinRE ReFS VHDX Verification
    // -------------------------------------------------------------------------
    {
        std::wstring real_vhdx = L"C:\\Users\\Administrator\\Documents\\bootloaderrevisited\\QuibbleKibble-Server29706-WinRE-ReFS.vhdx";
        if (GetFileAttributesW(real_vhdx.c_str()) != INVALID_FILE_ATTRIBUTES) {
            noware::features::DiskInspection ins{};
            std::string err;
            Check(noware::features::InspectDisk(real_vhdx, ins, &err),
                  "Opened & inspected real QuibbleKibble-Server29706-WinRE-ReFS.vhdx ([MS-VHDX] LogVer=0, Ver=1)");
            Check(ins.disk_info.format == noware::blk::DiskFormat::Vhdx &&
                  ins.disk_info.is_dynamic && ins.disk_info.block_size == 1048576 &&
                  ins.disk_info.virtual_size == 54525952000ULL,
                  "Real VHDX reports exact 52000 MB Dynamic geometry with 1 MB blocks");

            bool has_msr = false, has_esp_fat32 = false, has_refs = false;
            for (const auto& p : ins.partitions) {
                if (p.type_name.find("MSR") != std::string::npos) has_msr = true;
                if (p.type_name.find("EFI") != std::string::npos && p.fs_magic == "FAT32") has_esp_fat32 = true;
                if (p.fs_magic.find("ReFS") != std::string::npos) has_refs = true;
            }
            Check(has_msr && has_esp_fat32 && has_refs,
                  "GPT Inspector detects MSR + FAT32 EFI System Partition + Microsoft ReFS 3.x volume");

            std::string fs_type;
            std::vector<noware::v13::FsEntry> entries;
            bool listed = noware::v13::ListImageFiles(real_vhdx, fs_type, entries, &err);
            bool found_efi = false;
            for (const auto& e : entries) if (e.name == "EFI") found_efi = true;
            Check(listed && found_efi, "Disk File Explorer browses /EFI inside real ReFS VHDX ESP");
        } else {
            std::printf("[INFO] Skipping host-specific QuibbleKibble VHDX check (file absent)\n");
        }
    }

    // -------------------------------------------------------------------------
    // 2. [MS-VHDX] Spec-Compliant Create -> Write -> Dynamic Expand (4MB -> 128MB)
    // -------------------------------------------------------------------------
    {
        std::wstring vpath = base + L"\\spec_expand.vhdx";
        DeleteFileW(vpath.c_str());
        std::string err;
        Check(noware::blk::CreateDisk(vpath, noware::blk::DiskFormat::Vhdx, 4ULL * 1024 * 1024, true, &err),
              "Created 4 MB Dynamic [MS-VHDX] v1 disk");

        // Verify raw header has LogVersion=0 at +64 and Version=1 at +66 (official Microsoft spec!)
        {
            std::ifstream f(vpath.c_str(), std::ios::binary);
            f.seekg(64 * 1024);
            uint8_t h1[80]{};
            f.read(reinterpret_cast<char*>(h1), sizeof(h1));
            uint16_t log_ver = (uint16_t)h1[64] | ((uint16_t)h1[65] << 8);
            uint16_t ver     = (uint16_t)h1[66] | ((uint16_t)h1[67] << 8);
            Check(log_ver == 0 && ver == 1,
                  "Created VHDX header conforms strictly to [MS-VHDX] (LogVersion=0 @ +64, Version=1 @ +66)");
        }

        const char marker[] = "NOWARE-MS-VHDX-EXPAND-INTEGRITY-2026!";
        {
            auto d = noware::blk::OpenDisk(vpath, false, noware::blk::DiskFormat::Auto, &err);
            Check(d && d->Write(4096, marker, sizeof(marker), &err),
                  "Wrote integrity sentinel into Dynamic VHDX before resize");
        }

        Check(noware::parity::ExpandVirtualDisk(vpath, 128, &err),
              "ExpandVirtualDisk grew Dynamic VHDX from 4 MB -> 128 MB in-place");

        {
            auto d = noware::blk::OpenDisk(vpath, false, noware::blk::DiskFormat::Auto, &err);
            char r1[64]{}, r2[64]{};
            const char hi[] = "VHDX-100MB-REGION-OK!";
            bool ok = d && d->Info().virtual_size == 128ULL * 1024 * 1024 &&
                      d->Read(4096, r1, sizeof(marker), &err) &&
                      std::memcmp(r1, marker, sizeof(marker)) == 0 &&
                      d->Write(100ULL * 1024 * 1024, hi, sizeof(hi), &err) &&
                      d->Read(100ULL * 1024 * 1024, r2, sizeof(hi), &err) &&
                      std::memcmp(r2, hi, sizeof(hi)) == 0;
            Check(ok, "Expanded 128 MB VHDX preserves existing data & writes/reads cleanly at 100 MB");
        }
    }

    // -------------------------------------------------------------------------
    // 3. VMPal Per-VM AI Agent Access Policy (Default-Deny + Audit + Instant Revoke)
    // -------------------------------------------------------------------------
    {
        std::wstring vid = L"vmpal-test-vm";
        noware::hc::RevokeAgentAccess(vid);
        auto p0 = noware::hc::LoadAgentPolicy(vid);
        Check(!p0.enabled && !noware::hc::RecordAgentAction(vid, "blocked_try"),
              "VMPal Agent Access is disabled by default and blocks unauthorized actions");

        p0.enabled = true;
        Check(noware::hc::SaveAgentPolicy(p0) && noware::hc::RecordAgentAction(vid, "agent_click"),
              "Enabling per-VM VMPal Agent Access permits & audits sandboxed actions");

        auto p1 = noware::hc::LoadAgentPolicy(vid);
        Check(p1.enabled && p1.audit_actions >= 1 && p1.last_action == "agent_click",
              "VMPal Agent Audit tracks action count and last agent action");

        Check(noware::hc::RevokeAgentAccess(vid) && !noware::hc::LoadAgentPolicy(vid).enabled,
              "VMPal instant revoke disables agent access immediately");
    }

    // -------------------------------------------------------------------------
    // 4. Scale Computing HyperCore: HEAT Auto-Tiering + HA Watchdog + HUD + DR Replication
    // -------------------------------------------------------------------------
    {
        std::wstring vid = L"hypercore-test-vm";
        noware::hc::HeatDiskPolicy hp{};
        hp.vm_id = vid;
        hp.ssd_priority = 9;
        Check(noware::hc::SaveHeatPolicy(hp), "Saved Scale HEAT SSD Priority P9/11");
        auto sampled = noware::hc::RecordDiskHeatSample(vid, 2500, 1200);
        Check(sampled.active_tier.find("Tier 0") != std::string::npos && sampled.heat_score > 50.0,
              "Scale HEAT Auto-Tiering promotes hot disk to Tier 0 (NVMe / Flash Hot)");

        auto hud = noware::hc::QueryHyperCoreHud();
        std::string hud_json = noware::hc::BuildHyperCoreHudJson();
        Check(hud.cpu_cores >= 1 && hud.ram_total_mb >= 512 && hud.disk_guard_ok &&
              hud_json.find("NoWare-HyperCore") != std::string::npos,
              "Scale HyperCore HUD reports live CPU, RAM, 30GB disk guard, and JSON telemetry");

        noware::VmConfig cfg{};
        cfg.id = vid;
        cfg.name = L"HyperCore DR Test VM";
        cfg.vcpus = 2;
        cfg.memory_mb = 1024;
        cfg.firmware = noware::FirmwareMode::Uefi;

        noware::hc::ReplicationReport rep{};
        std::string err;
        Check(noware::hc::ReplicateVmToTarget(cfg, base + L"\\dr", rep, &err) &&
              rep.verified && rep.files_replicated >= 3 && rep.manifest_sha256.size() == 64,
              "Scale Async DR Replication creates & verifies SHA-256 manifest (.nwvm + .vmx + .vbox)");

        // Tamper test: modify replicated .nwvm and verify VerifyReplicaManifest rejects it!
        {
            std::ofstream tf((rep.replica_dir + L"\\hypercore-test-vm.nwvm").c_str(), std::ios::app);
            tf << "\n# tampered\n";
        }
        Check(!noware::hc::VerifyReplicaManifest(rep.replica_dir, &err),
              "DR Replica SHA-256 verification detects file tampering");
    }

    std::printf("\n=== Summary: %d PASSED, %d FAILED ===\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
