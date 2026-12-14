#pragma once

#include "vm_config.h"
#include "vmm.h"
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace noware::vbox {

// =========================================================================
// 1. VirtualBox Clipboard & Drag-and-Drop Modes
// =========================================================================
enum class ShareMode {
    Disabled = 0,
    HostToGuest = 1,
    GuestToHost = 2,
    Bidirectional = 3,
};

const char* ShareModeName(ShareMode m);
ShareMode ParseShareMode(const std::string& s);

// =========================================================================
// 2. VirtualBox Named Shared Folders Manager (VBoxManage sharedfolder)
// =========================================================================
struct SharedFolderEntry {
    std::string name;
    std::wstring host_path;
    bool auto_mount = true;
    bool read_only = false;
};

std::vector<SharedFolderEntry> LoadSharedFolders(const std::wstring& vm_id);
bool SaveSharedFolders(const std::wstring& vm_id, const std::vector<SharedFolderEntry>& folders);
bool AddSharedFolder(const std::wstring& vm_id, const SharedFolderEntry& entry);
bool RemoveSharedFolder(const std::wstring& vm_id, const std::string& name);

// =========================================================================
// 3. VirtualBox Guest Properties (VBoxManage guestproperty get/set/enumerate)
// =========================================================================
bool SetGuestProperty(const std::wstring& vm_id, const std::string& key, const std::string& value);
bool GetGuestProperty(const std::wstring& vm_id, const std::string& key, std::string& out_value);
std::vector<std::pair<std::string, std::string>> EnumerateGuestProperties(const std::wstring& vm_id);

// =========================================================================
// 4. Round-Trip VirtualBox 7.x (.vbox XML v1.19) Exporter
// =========================================================================
bool ExportVmToVbox(const VmConfig& cfg, const std::wstring& out_vbox_path,
                    ShareMode clipboard_mode = ShareMode::Bidirectional,
                    ShareMode dnd_mode = ShareMode::Bidirectional,
                    std::string* err = nullptr);

// =========================================================================
// 5. Native VirtualBox Dynamic / Fixed .vdi Capacity Expander
//    (VBoxManage modifymedium disk <file.vdi> --resize <MB>)
// =========================================================================
bool ExpandVdiDisk(const std::wstring& vdi_path, uint64_t new_size_mb, std::string* err = nullptr);

// =========================================================================
// 6. VirtualBox Guest Additions PCI Device (Vendor 0x80EE, Device 0xCAFE)
//    Full VMMDev Request Channel (Mouse, HostTime, DisplayResize, GuestInfo, HGCM)
// =========================================================================
enum VMMDevReqType : uint32_t {
    VMMDevReq_GetMouseStatus          = 1,
    VMMDevReq_SetMouseStatus          = 2,
    VMMDevReq_GetHostTime             = 10,
    VMMDevReq_ReportGuestInfo         = 50,
    VMMDevReq_GetDisplayChangeRequest = 51,
    VMMDevReq_GetDisplayChangeRequest2= 54,
    VMMDevReq_GetSessionId            = 57,
    VMMDevReq_HGCMConnect             = 60,
    VMMDevReq_HGCMDisconnect          = 61,
    VMMDevReq_HGCMCall32              = 62,
};

struct VMMDevRequestHeader {
    uint32_t size;
    uint32_t version;      // 0x00010001
    uint32_t requestType;
    int32_t  rc;           // 0 = VINF_SUCCESS
    uint32_t reserved1;
    uint32_t reserved2;
};

struct VBoxGuestStats {
    uint32_t guest_additions_ver = 0;
    uint32_t guest_os_type = 0;
    uint32_t mouse_features = 0;
    uint32_t mouse_x = 32768;
    uint32_t mouse_y = 32768;
    uint32_t display_w = 1280;
    uint32_t display_h = 800;
    uint64_t requests_handled = 0;
    uint64_t session_id = 0;
};

std::shared_ptr<vmm::IPciDevice> CreateVBoxGuestPciDevice(
    vmm::GuestMemory& mem,
    vmm::IIrqSink& irq,
    uint32_t gsi,
    vmm::IIoDevice** out_io,
    std::function<void(uint32_t, uint32_t)>* out_set_mouse = nullptr,
    std::function<void(uint32_t, uint32_t)>* out_set_display = nullptr,
    std::function<VBoxGuestStats()>* out_get_stats = nullptr);

} // namespace noware::vbox
