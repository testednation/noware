#pragma once

#include "block.h"
#include "gpu.h"
#include "vm_config.h"
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace noware::v13 {

// =========================================================================
// Pack 1: Screenshot Capture (BMP + Clipboard) & Native RIFF-AVI Recorder
// =========================================================================
bool SaveFramebufferScreenshotBmp(const std::wstring& path, const uint32_t* bgra, uint32_t w, uint32_t h,
                                  bool also_copy_clipboard = true, std::string* err = nullptr);

class AviRecorder {
public:
    AviRecorder();
    ~AviRecorder();

    bool Start(const std::wstring& path, uint32_t width, uint32_t height, uint32_t fps = 15, std::string* err = nullptr);
    bool WriteFrameBgra(const uint32_t* bgra, uint32_t width, uint32_t height);
    bool Stop();
    bool IsRecording() const { return recording_; }
    uint32_t FrameCount() const { return frame_count_; }
    const std::wstring& OutputPath() const { return path_; }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    bool recording_ = false;
    uint32_t frame_count_ = 0;
    std::wstring path_;
};

// =========================================================================
// Pack 2: Built-In VNC (RFB 3.8 :5900) & Web Browser Console (:6080)
// =========================================================================
class RemoteDisplayServer {
public:
    using KeyCallback = std::function<void(uint32_t keysym, bool down)>;

    RemoteDisplayServer();
    ~RemoteDisplayServer();

    bool Start(gpu::FramebufferHub* fb, uint16_t vnc_port = 5900, uint16_t web_port = 6080,
               KeyCallback on_key = nullptr);
    void Stop();
    bool IsRunning() const;
    uint16_t VncPort() const;
    uint16_t WebPort() const;
    uint32_t ConnectedClients() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// =========================================================================
// Pack 3: Instant Linked Clones (Zero-Space CoW) & .ova/.ovf Appliances
// =========================================================================
bool CreateLinkedCloneVm(const VmConfig& base_cfg, const std::wstring& clone_name,
                         const std::wstring& out_dir, VmConfig& out_clone_cfg, std::string* err = nullptr);
bool ImportOvaOrOvfFile(const std::wstring& path, const std::wstring& extract_root,
                        VmConfig& out_cfg, std::string* err = nullptr);
bool ExportVmToOva(const VmConfig& cfg, const std::wstring& out_ova_path, std::string* err = nullptr);

// =========================================================================
// Pack 4 + Apple APFS: Built-In Disk & Archive File Explorer (APFS, HFS+, ISO-9660, FAT, ext4)
// =========================================================================
struct FsEntry {
    std::string name;
    std::string full_path;
    uint64_t size_bytes = 0;
    uint64_t inode_or_lba = 0;
    bool is_directory = false;
};

struct ApfsVolumeSummary {
    bool valid = false;
    uint32_t block_size = 4096;
    uint64_t container_blocks = 0;
    std::string volume_name;
    uint64_t num_files = 0;
    uint64_t num_dirs = 0;
    uint64_t omap_oid = 0;
    uint64_t root_tree_oid = 0;
};

bool ProbeApfsContainer(blk::IBlockDevice& dev, uint64_t part_offset, ApfsVolumeSummary& out);
bool ListImageFiles(const std::wstring& image_path, std::string& out_fs_type,
                    std::vector<FsEntry>& out_entries, std::string* err = nullptr);
bool ExtractImageFile(const std::wstring& image_path, const std::string& target_name,
                      const std::wstring& host_out_path, std::string* err = nullptr);

// =========================================================================
// Pack 5: Folder-to-ISO Builder & Unattended Auto-Install (cloud-init / autounattend.xml)
// =========================================================================
struct MemoryIsoFile {
    std::string name; // e.g. "user-data", "meta-data", "autounattend.xml"
    std::vector<uint8_t> data;
};

bool BuildIso9660FromMemoryFiles(const std::wstring& out_iso_path, const std::string& volume_id,
                                 const std::vector<MemoryIsoFile>& files, std::string* err = nullptr);
bool BuildIso9660FromFolder(const std::wstring& src_folder, const std::wstring& out_iso_path,
                            const std::string& volume_id = "NOWARE_DATA", std::string* err = nullptr);
bool BuildCloudInitSeedIso(const std::wstring& out_iso_path, const std::string& hostname,
                           const std::string& username, const std::string& password,
                           const std::string& ssh_pubkey = "", std::string* err = nullptr);
bool BuildWindowsUnattendIso(const std::wstring& out_iso_path, const std::string& computer_name,
                             const std::string& username, const std::string& password,
                             bool bypass_win11_checks = true, std::string* err = nullptr);

// =========================================================================
// Pack 6: COM1-over-TCP (:4444), Host USB Inventory & GitLab Update Checker
// =========================================================================
class SerialTcpBridge {
public:
    using RxCallback = std::function<void(const std::string&)>;

    SerialTcpBridge();
    ~SerialTcpBridge();

    bool Start(uint16_t port = 4444, RxCallback on_rx = nullptr);
    void Stop();
    void BroadcastTx(char ch);
    bool IsRunning() const;
    uint16_t Port() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

struct HostUsbDeviceInfo {
    std::string friendly_name;
    std::string hardware_id;
};

std::vector<HostUsbDeviceInfo> EnumerateHostUsbDevices();

struct UpdateCheckResult {
    bool checked = false;
    bool update_available = false;
    std::string current_version;
    std::string latest_version;
    std::string release_url;
    std::string error;
};

UpdateCheckResult CheckGitLabLatestVersion(const std::string& current_ver);

} // namespace noware::v13
