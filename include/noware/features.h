#pragma once

#include "block.h"
#include "vm_config.h"
#include <cstdint>
#include <string>
#include <vector>

namespace noware::features {

// ---- Pillar 1A: Disk Partition & Filesystem Inspector + Compactor ----
struct PartitionInfo {
    int index = 0;
    std::string scheme;     // "MBR" or "GPT" or "RawFS"
    std::string type_name;  // e.g. "EFI System", "Microsoft Basic Data (NTFS)", "Linux ext4"
    std::string fs_magic;   // "ext4", "NTFS", "FAT32", "ISO9660", "Unknown"
    uint64_t start_lba = 0;
    uint64_t sector_count = 0;
    uint64_t size_bytes = 0;
    bool bootable = false;
};

struct DiskInspection {
    blk::DiskInfo disk_info;
    std::string table_type; // "GPT", "MBR", "Superfloppy/RawFS", "Empty/Uninitialized"
    std::vector<PartitionInfo> partitions;
    uint64_t zero_bytes_estimate = 0;
};

bool InspectDisk(const std::wstring& path, DiskInspection& out, std::string* err = nullptr);
bool CompactDisk(const std::wstring& path, uint64_t* bytes_saved = nullptr, std::string* err = nullptr);

// ---- Pillar 1B: One-Click VMware .vmx & VirtualBox .vbox Importer ----
bool ImportVmxFile(const std::wstring& vmx_path, VmConfig& out_cfg, std::string* err = nullptr);
bool ImportVboxFile(const std::wstring& vbox_path, VmConfig& out_cfg, std::string* err = nullptr);
std::string DetectOsFromIso(const std::wstring& iso_path, VmConfig& recommended_cfg);

// ---- Pillar 1C: Live Time-Travel Snapshots (.nwsnap: RAM + vCPU + Metadata) ----
struct SnapshotMeta {
    std::string id;
    std::string name;
    std::string parent_id;
    std::string timestamp;
    std::wstring file_path;
    uint64_t ram_size_bytes = 0;
    uint64_t compressed_bytes = 0;
    uint32_t vcpu_count = 1;
};

// ---- Pillar 3A: NAT Port Forwarding Rule ----
struct PortForwardRule {
    std::string proto = "tcp"; // "tcp" or "udp"
    uint16_t host_port = 8080;
    std::string guest_ip = "10.0.2.15";
    uint16_t guest_port = 80;
    std::string label = "HTTP";
    bool active = true;
};

// ---- Pillar 4: WSL Reloaded & Docker Live Status ----
struct WslReloadedStatus {
    bool installed = false;
    bool nowared_running = false;
    bool docker_pipe_ready = false;
    bool distro_vhd_present = false;
    bool docker_vhd_present = false;
    bool alpine_iso_present = false;
    uint64_t distro_size_mb = 0;
    uint64_t docker_size_mb = 0;
    std::wstring install_dir;
};

WslReloadedStatus QueryWslReloadedStatus();

// ---- File & Folder Transfer (Host <-> Guest Shared Folder + Drag-and-Drop) ----
struct SharedFileItem {
    std::wstring name;
    std::wstring full_path;
    uint64_t size_bytes = 0;
    bool is_directory = false;
};

std::wstring GetVmShareDir(const std::wstring& vm_id);
bool TransferToVmShare(const std::wstring& vm_id, const std::wstring& src_path,
                       uint64_t* out_files = nullptr, uint64_t* out_bytes = nullptr,
                       std::string* err = nullptr);
std::vector<SharedFileItem> ListVmShareItems(const std::wstring& vm_id);

// ---- Pack 3: Docker Compose / Dockerfile Project Parser & Service Cards ----
struct DockerPortMap {
    uint16_t host_port = 0;
    uint16_t container_port = 0;
    std::string proto = "tcp";
};

struct DockerServiceSpec {
    std::string name;
    std::string image;
    std::vector<DockerPortMap> ports;
    std::vector<std::string> volumes;
    std::vector<std::string> environment;
    bool running = false;
    std::string container_id;
    std::string logs;
};

struct DockerProjectSpec {
    std::string project_name;
    std::wstring source_path;
    std::wstring project_dir;
    std::vector<DockerServiceSpec> services;
};

bool ParseDockerComposeFile(const std::wstring& path, DockerProjectSpec& out, std::string* err = nullptr);
bool ParseDockerfile(const std::wstring& path, DockerProjectSpec& out, std::string* err = nullptr);

// ---- Pack 5: Multi-VM Library (.nwvm Profiles) & Portable USB Mode ----
bool IsPortableMode();
std::wstring GetNoWareDataRoot();
bool SaveVmProfileFile(const std::wstring& path, const VmConfig& cfg, std::string* err = nullptr);
bool LoadVmProfileFile(const std::wstring& path, VmConfig& out_cfg, std::string* err = nullptr);
std::vector<VmConfig> LoadAllSavedVmProfiles();
void ApplyInstallerDefaults(VmConfig& cfg);

} // namespace noware::features
