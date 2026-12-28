#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <windowsx.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <ole2.h>
#include <dwmapi.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <d2d1_1.h>
#include <dwrite.h>
#include <wrl/client.h>

#include "noware/vmm.h"
#include "noware/block.h"
#include "noware/features.h"
#include "noware/ipc.h"
#include "noware/version.h"
#include "noware/soft_x86.h"
#include "noware/v13_features.h"
#include "noware/vmware_parity.h"
#include "noware/virtualbox_parity.h"
#include "noware/hypercore_vmpal.h"
#include "noware/shared_bridge.h"
#include "noware/live_hardware.h"
#include "noware/live_p1.h"
#include "noware/firmware_boot.h"
#include "noware/beginner.h"
#include <atomic>
#include <filesystem>
#include <thread>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace noware::net {
std::vector<features::PortForwardRule> GetNatPortForwards();
void AddNatPortForward(const features::PortForwardRule& rule);
}

namespace {

enum class ViewTab {
    Display = 0,       // Default: Graphical GUI Boot (UEFI GOP / Direct3D 11)
    SerialConsole = 1, // Dedicated live UEFI / COM1 Serial Console tab
    Snapshots = 2,
    Disks = 3,
    Hardware = 4,
    WslDocker = 5,
};

struct ManagedVm {
    std::wstring name;
    std::wstring badge;
    std::wstring subtitle;
    std::wstring tip;
    noware::VmConfig config;
    std::unique_ptr<noware::vmm::VmMachine> machine;
    std::vector<noware::features::SnapshotMeta> snapshots;
    noware::parity::SnapshotTree snap_tree;
    std::mutex serial_mtx;
    std::string serial_log;
    std::deque<uint64_t> exit_history;
    uint64_t last_exits = 0;
};

struct UiButton {
    D2D1_RECT_F rect{};
    std::wstring label;
    std::wstring tip_title;
    std::wstring tip_body;
    int id = 0;
    int tag = 0;
    bool primary = false;
    bool danger = false;
    bool accent = false;
};

struct InfoHitZone {
    D2D1_RECT_F rect{};
    std::wstring title;
    std::wstring body;
};

enum BtnId {
    BTN_POWER_TOGGLE = 1,
    BTN_PAUSE,
    BTN_MOUNT_ISO,
    BTN_ATTACH_DISK,
    BTN_TOGGLE_FW,
    BTN_TOGGLE_GPU,
    BTN_TOGGLE_CONSOLE,
    BTN_RAM_CYCLE,
    BTN_VCPU_CYCLE,
    BTN_GUIDE,
    BTN_START_DRIVER,
    BTN_CLOSE_GUIDE,
    BTN_CMD_PALETTE,
    BTN_CLOSE_PALETTE,
    // View tabs
    BTN_TAB_DISPLAY = 20,
    BTN_TAB_CONSOLE,
    BTN_TAB_SNAPSHOTS,
    BTN_TAB_DISKS,
    BTN_TAB_HARDWARE,
    BTN_TAB_WSL,
    // Serial Console tab quick actions & RAM input
    BTN_CONSOLE_CLEAR = 30,
    BTN_CONSOLE_ENTER,
    BTN_CONSOLE_CTRLC,
    BTN_RAM_CUSTOM,
    // Feature actions
    BTN_TAKE_SNAPSHOT = 40,
    BTN_RESTORE_SNAPSHOT,
    BTN_IMPORT_VMX,
    BTN_IMPORT_VBOX,
    BTN_INSPECT_DISK,
    BTN_COMPACT_DISK,
    BTN_TOGGLE_TPM2,
    BTN_TOGGLE_AUDIO,
    BTN_TOGGLE_USB,
    BTN_TOGGLE_NESTED,
    BTN_TOGGLE_3D,
    BTN_ADD_PORT_FWD,
    BTN_WSL_START_DAEMON,
    BTN_WSL_LAUNCH_DOCKER,
    BTN_WSL_OPEN_GUI,
    BTN_WSL_INSPECT_DISTRO,
    BTN_WSL_REGISTER_DOCKER,
    BTN_SEND_FILE,
    BTN_SEND_FOLDER,
    BTN_OPEN_SHARE,
    BTN_PASTE_CLIP,
    BTN_SOFT_X86_RUN,
    BTN_OPEN_COMPOSE,
    BTN_SVC_TOGGLE,
    BTN_CREATE_DISK,
    BTN_CONVERT_DISK,
    BTN_NEW_VM,
    BTN_MIN_TRAY,
    BTN_EXPORT_SHARE,
    BTN_REG_CONTEXT_MENU,
    BTN_SCREENSHOT,
    BTN_REC_AVI,
    BTN_FULLSCREEN,
    BTN_VNC_WEB,
    BTN_LINKED_CLONE,
    BTN_IMPORT_OVA,
    BTN_EXPORT_OVA,
    BTN_BROWSE_IMG_FILES,
    BTN_PACK_ISO,
    BTN_MK_CLOUDINIT,
    BTN_MK_UNATTEND,
    BTN_SERIAL_TCP,
    BTN_CHECK_UPDATE,
    // v2.0.0 1:1 VMware Workstation Pro Parity actions
    BTN_ACPI_SHUTDOWN = 100,
    BTN_RESET_VM,
    BTN_SUSPEND_VM,
    BTN_CTRL_ALT_DEL,
    BTN_DELETE_SNAPSHOT,
    BTN_AUTOPROTECT_TOGGLE,
    BTN_FULL_CLONE,
    BTN_EXPORT_VMX,
    BTN_ENCRYPT_VM,
    BTN_EXPAND_DISK,
    BTN_VNET_SELECT,
    BTN_VNET_SHAPER,
    // v2.1.0 1:1 VirtualBox Parity actions
    BTN_EXPORT_VBOX = 120,
    BTN_CLIP_MODE_CYCLE,
    // v2.2.0 VMPal AI Agent MCP & Scale Computing HyperCore actions
    BTN_AGENT_MCP_TOGGLE = 130,
    BTN_HEAT_CYCLE,
    BTN_HA_TOGGLE,
    BTN_DR_REPLICATE,
    BTN_ISOLATE_VM,
    // v2.3.0 Resizable UI Text, Splitters, Seamless Input & Driverless Shared Folders
    BTN_SCALE_DOWN = 140,
    BTN_SCALE_RESET,
    BTN_SCALE_UP,
    BTN_SF_ADD_FOLDER,
    BTN_SF_TOGGLE_DROP_MODE,
    BTN_SF_TOGGLE_RO,
    BTN_SF_REMOVE,
    BTN_SF_SYNC_DRIVE,
    BTN_SF_PACK_DMG,
    // v2.4.0 Live Hardware Boot Test
    BTN_LIVE_TEST_RUN = 150,
    BTN_LIVE_TEST_PROFILE,
    // v2.5.0 Bare Metal Boot + physical-disk picker
    BTN_BARE_METAL_BOOT,
    BTN_LIVE_DISK_PICK,
    BTN_LIVE_USB_TEST,
    // v2.7.0 beginner polish
    BTN_UPDATE_CHECK,
    BTN_FIRST_RUN_WIZARD,
};

static const UINT WM_NOWARE_TRAY       = WM_APP + 42;
static const UINT WM_NOWARE_GUEST_DROP = WM_APP + 43;

struct AppState {
    HWND hwnd = nullptr;
    UINT width = 1440;
    UINT height = 900;

    ComPtr<ID3D11Device> d3d_dev;
    ComPtr<ID3D11DeviceContext> d3d_ctx;
    ComPtr<IDXGISwapChain1> swapchain;
    ComPtr<ID2D1Factory1> d2d_factory;
    ComPtr<ID2D1Device> d2d_dev;
    ComPtr<ID2D1DeviceContext> d2d_ctx;
    ComPtr<ID2D1Bitmap1> target_bmp;
    ComPtr<IDWriteFactory> dwrite;
    ComPtr<IDWriteTextFormat> font_brand;
    ComPtr<IDWriteTextFormat> font_heading;
    ComPtr<IDWriteTextFormat> font_body;
    ComPtr<IDWriteTextFormat> font_bold;
    ComPtr<IDWriteTextFormat> font_small;
    ComPtr<IDWriteTextFormat> font_mono;

    HANDLE cached_shared_handle = nullptr;
    ComPtr<ID3D11Texture2D> shared_guest_tex;
    ComPtr<ID2D1Bitmap1> guest_dxgi_bmp;
    ComPtr<ID2D1Bitmap1> guest_cpu_bmp;
    uint32_t cpu_bmp_w = 0, cpu_bmp_h = 0;
    uint64_t last_fb_gen = 0;

    std::vector<std::unique_ptr<ManagedVm>> vms;
    int selected_vm = 0;
    ViewTab active_tab = ViewTab::Display;
    bool show_serial_overlay = false; // GUI Boot is clean by default; use the '>_ Console' tab anytime!
    bool show_guide = false;
    bool show_palette = false;

    // Interactive Memory (RAM) Slider & Custom MB Input
    static constexpr uint64_t kMinRamMb = 128;
    static constexpr uint64_t kMaxRamMb = 2816; // Below 3 GB PCI MMIO hole (0xB0000000)
    D2D1_RECT_F ram_slider_rect{};
    D2D1_RECT_F ram_input_rect{};
    bool dragging_ram_slider = false;
    bool hover_ram_slider = false;
    bool editing_ram = false;
    std::wstring ram_input_text;

    // Disk Inspector, Shared Files, Docker Compose, Tray & Live Watcher
    bool has_inspection = false;
    noware::features::DiskInspection inspection{};
    noware::features::WslReloadedStatus wsl_status{};
    std::vector<noware::features::SharedFileItem> shared_items;
    bool has_docker_proj = false;
    noware::features::DockerProjectSpec docker_proj{};
    NOTIFYICONDATAW tray_nid{};
    bool tray_added = false;
    HANDLE share_watch = INVALID_HANDLE_VALUE;
    int new_vm_preset_idx = 0;

    // v1.3.0 Packs 1-6 + Apple APFS state
    noware::v13::AviRecorder avi_rec;
    noware::v13::RemoteDisplayServer remote_srv;
    noware::v13::SerialTcpBridge serial_tcp;
    bool is_fullscreen = false;
    WINDOWPLACEMENT saved_wp{ sizeof(WINDOWPLACEMENT) };
    std::string browsed_fs_type;
    std::vector<noware::v13::FsEntry> browsed_files;
    std::wstring browsed_image_path;
    std::vector<noware::v13::HostUsbDeviceInfo> usb_devices;

    // v2.0.0 VMware Parity state (Virtual Network Editor + Live Display Mouse)
    std::vector<noware::parity::VirtualNetworkSwitch> vnets;
    int selected_vnet = 2; // VMnet8 NAT
    int shaper_idx = 0;
    D2D1_RECT_F display_draw_rect{};
    int last_guest_mx = -1, last_guest_my = -1;
    uint8_t guest_mouse_btns = 0;

    // v2.1.0 VirtualBox Parity state (Clipboard / DnD Mode)
    noware::vbox::ShareMode clip_mode = noware::vbox::ShareMode::Bidirectional;
    noware::vbox::ShareMode dnd_mode  = noware::vbox::ShareMode::Bidirectional;

    // v2.3.0 Seamless VM Input, Resizable Text/Splitters, and Driverless Shared Folders
    noware::share::UiSettings ui{};
    noware::share::SharedBridgeServer share_bridge;
    std::mutex guest_drop_mtx;
    std::vector<std::pair<noware::dnd::DndItem, std::wstring>> pending_guest_drops;
    std::wstring last_guest_drop_path;
    std::vector<noware::vbox::SharedFolderEntry> linked_folders;
    bool vm_input_focused = false;
    bool dragging_left_split = false;
    bool dragging_right_split = false;
    D2D1_RECT_F left_split_rect{};
    D2D1_RECT_F right_split_rect{};
    float view_scroll_y = 0.0f;
    int drop_flash_frames = 0;

    float mouse_x = 0.0f, mouse_y = 0.0f;
    int hover_btn = 0;
    int hover_tag = 0;
    int hover_vm = -1;
    std::wstring active_tip_title;
    std::wstring active_tip_body;
    std::vector<UiButton> buttons;
    std::vector<D2D1_RECT_F> vm_rects;
    std::vector<InfoHitZone> info_zones;
    std::wstring toast = L"Welcome to NoWare! Press Ctrl+K for Command Palette, click '? Guide' for beginners, or hover any item for tips.";
    nw_caps_info drv_caps{};
    std::vector<noware::gpu::HostGpuInfo> host_gpus;
    bool ring0_ok = false;
    bool whpx_ok = false;
    uint64_t frame_counter = 0;
    // v2.4.0 Live Hardware Boot Test state
    int live_profile_idx = 1; // StrictBareMetal in AllProfiles() order
    std::atomic<bool> live_test_running{false};
    std::mutex live_test_mtx;
    std::wstring live_test_toast;
    // v2.5.0 physical-disk picker (-1 = selected VM disk/ISO)
    std::vector<noware::livehw::PhysicalDiskInfo> live_disks;
    int live_disk_sel = -1;
    std::wstring pending_bare_metal; // --bare-metal <path> from context menu
};

AppState g_app;

std::wstring Utf8ToW(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
    return w;
}

std::string CurrentTimestamp() {
    std::time_t now = std::time(nullptr);
    std::tm tm{};
    localtime_s(&tm, &now);
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d",
        tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
    return buf;
}

void SetupShareWatcher() {
    if (g_app.share_watch != INVALID_HANDLE_VALUE) {
        FindCloseChangeNotification(g_app.share_watch);
        g_app.share_watch = INVALID_HANDLE_VALUE;
    }
    if (g_app.selected_vm >= 0 && g_app.selected_vm < (int)g_app.vms.size()) {
        std::wstring dir = noware::features::GetVmShareDir(g_app.vms[g_app.selected_vm]->config.id);
        g_app.share_watch = FindFirstChangeNotificationW(
            dir.c_str(), TRUE,
            FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE);
    }
}

void RefreshHostStatus() {
    g_app.ring0_ok = noware::accel::IsNowareDriverAvailable(&g_app.drv_caps);
    g_app.whpx_ok  = noware::accel::IsWhpxAvailable();
    g_app.host_gpus = noware::gpu::EnumerateHostGpus();
    g_app.wsl_status = noware::features::QueryWslReloadedStatus();
    if (g_app.selected_vm >= 0 && g_app.selected_vm < (int)g_app.vms.size()) {
        g_app.shared_items = noware::features::ListVmShareItems(g_app.vms[g_app.selected_vm]->config.id);
    }
}

void InitDefaultVms() {
    noware::accel::EnsureNowareDriverRunning();
    RefreshHostStatus();
    g_app.vnets = noware::parity::LoadVirtualNetworks();
    if (g_app.selected_vnet >= (int)g_app.vnets.size()) g_app.selected_vnet = 0;
    std::wstring snap_dir = noware::features::GetNoWareDataRoot() + L"\\snapshots";
    CreateDirectoryW(noware::features::GetNoWareDataRoot().c_str(), nullptr);
    CreateDirectoryW(snap_dir.c_str(), nullptr);

    // 1. Windows 11 UEFI + vTPM 2.0 + SVGA3D Workstation VM
    {
        auto vm = std::make_unique<ManagedVm>();
        vm->name = L"Windows 11 Pro (UEFI)";
        vm->badge = L"UEFI + 3D";
        vm->subtitle = L"OVMF x64 • vTPM 2.0 • SVGA3D";
        vm->tip = L"Ready for Windows 11/10 & UEFI installers. Includes EDK2 OVMF 64-bit UEFI, vTPM 2.0 CRB, Direct3D 11 SVGA3D, WASAPI Audio, and USB 3.0 xHCI.";
        vm->config.id = L"win11-uefi";
        vm->config.name = vm->name;
        vm->config.vcpus = 2;
        vm->config.memory_mb = 2048;
        vm->config.firmware = noware::FirmwareMode::Uefi;
        vm->config.gpu_mode = noware::gpu::GpuMode::Svga3d;
        vm->config.enable_3d = true;
        vm->config.enable_tpm2 = true;
        g_app.vms.push_back(std::move(vm));
    }

    // 2. WSL Reloaded VM (auto-detects distro.vhd + alpine.iso!)
    {
        auto vm = std::make_unique<ManagedVm>();
        vm->name = L"WSL Reloaded (Alpine + Docker)";
        vm->badge = L"WSL + VHD";
        vm->subtitle = L"VirtIO-VSOCK • VHD CoW • UEFI";
        vm->tip = L"Connects directly to your WSL Reloaded distro.vhd & alpine.iso with safe Copy-on-Write protection and VirtIO-VSOCK port 50000 for Docker Engine!";
        vm->config.id = L"wsl-reloaded";
        vm->config.name = vm->name;
        vm->config.vcpus = 2;
        vm->config.memory_mb = 512;
        vm->config.firmware = noware::FirmwareMode::Uefi;
        vm->config.gpu_mode = noware::gpu::GpuMode::Svga3d;
        vm->config.enable_vsock = true;
        vm->config.vsock_cid = 3;
        std::wstring wsl_vhd = L"C:\\Program Files\\VMware-WSL\\distro.vhd";
        if (GetFileAttributesW(wsl_vhd.c_str()) != INVALID_FILE_ATTRIBUTES) {
            noware::DiskAttachment da{};
            da.path = wsl_vhd;
            da.bus = "virtio-scsi";
            da.lun = 0;
            da.use_cow_overlay = true;
            vm->config.disks.push_back(da);
            noware::features::InspectDisk(wsl_vhd, g_app.inspection);
            g_app.has_inspection = true;
        }
        std::wstring wsl_iso = L"C:\\Program Files\\VMware-WSL\\alpine.iso";
        if (GetFileAttributesW(wsl_iso.c_str()) != INVALID_FILE_ATTRIBUTES) vm->config.iso_path = wsl_iso;
        g_app.vms.push_back(std::move(vm));
    }

    // 3. NoWare 3D Hardware Sandbox
    {
        auto vm = std::make_unique<ManagedVm>();
        vm->name = L"NoWare 3D Sandbox";
        vm->badge = L"DX11 3D";
        vm->subtitle = L"Instant VT-x • Direct3D 11 Lab";
        vm->tip = L"Instant-boot sandbox on Ring-0 Intel VT-x/EPT with live Direct3D 11 SVGA3D rendering. Great for testing live Time-Travel Snapshots & GPU acceleration!";
        vm->config.id = L"3d-sandbox";
        vm->config.name = vm->name;
        vm->config.vcpus = 2;
        vm->config.memory_mb = 256;
        vm->config.firmware = noware::FirmwareMode::BuiltInMonitor;
        vm->config.gpu_mode = noware::gpu::GpuMode::Svga3d;
        vm->config.enable_3d = true;
        g_app.vms.push_back(std::move(vm));
    }

    // 4. Linux KVM / VirtIO Workstation
    {
        auto vm = std::make_unique<ManagedVm>();
        vm->name = L"Linux KVM Workstation";
        vm->badge = L"VirtIO";
        vm->subtitle = L"UEFI • VirtIO-GPU VirGL • FS";
        vm->tip = L"Optimized for Debian, Ubuntu, Fedora, and Arch Linux with VirtIO-GPU VirGL 3D, VirtIO-FS host folder sharing, SLIRP NAT DHCP, and QCOW2/VMDK/VHDX support.";
        vm->config.id = L"linux-kvm";
        vm->config.name = vm->name;
        vm->config.vcpus = 2;
        vm->config.memory_mb = 512;
        vm->config.firmware = noware::FirmwareMode::Uefi;
        vm->config.gpu_mode = noware::gpu::GpuMode::VirtioGpu;
        vm->config.enable_3d = true;
        g_app.vms.push_back(std::move(vm));
    }

    // 5. Apple macOS Workstation (UEFI + OpenCore + Native DMG / APFS / HFS+ + Auto Shared Drive)
    {
        auto vm = std::make_unique<ManagedVm>();
        vm->name = L"macOS Workstation (DMG)";
        vm->badge = L"macOS";
        vm->subtitle = L"UEFI • DMG/APFS • Auto Share";
        vm->tip = L"Pre-configured for Apple macOS & .dmg images (UDIF UDZO/ADC/Raw, APFS & HFS+) with UEFI GOP, USB 3.0 xHCI, and auto-mapped Shared Drive (.dmg + WebDAV).";
        vm->config.id = L"macos-dmg";
        vm->config.name = vm->name;
        vm->config.vcpus = 2;
        vm->config.memory_mb = 2048;
        vm->config.firmware = noware::FirmwareMode::Uefi;
        vm->config.gpu_mode = noware::gpu::GpuMode::Svga3d;
        vm->config.enable_3d = true;
        vm->config.enable_usb_xhci = true;
        g_app.vms.push_back(std::move(vm));
    }

    for (auto& vm : g_app.vms) {
        noware::features::ApplyInstallerDefaults(vm->config);
        noware::parity::LoadSnapshotTree(vm->config.id, vm->snap_tree);
    }
}

bool CreateRenderTarget() {
    g_app.d2d_ctx->SetTarget(nullptr);
    g_app.target_bmp.Reset();
    ComPtr<IDXGISurface> backbuf;
    if (FAILED(g_app.swapchain->GetBuffer(0, IID_PPV_ARGS(&backbuf)))) return false;

    D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f);
    if (FAILED(g_app.d2d_ctx->CreateBitmapFromDxgiSurface(backbuf.Get(), &props, &g_app.target_bmp))) return false;
    g_app.d2d_ctx->SetDpi(96.0f, 96.0f);
    g_app.d2d_ctx->SetTarget(g_app.target_bmp.Get());
    return true;
}

void RebuildFonts() {
    if (!g_app.dwrite) return;
    float sc = std::clamp(g_app.ui.ui_scale, 0.75f, 1.75f);
    auto mk_font = [&](const wchar_t* fam, DWRITE_FONT_WEIGHT w, float sz, ComPtr<IDWriteTextFormat>& out) {
        out.Reset();
        g_app.dwrite->CreateTextFormat(fam, nullptr, w, DWRITE_FONT_STYLE_NORMAL,
                                       DWRITE_FONT_STRETCH_NORMAL, sz * sc, L"en-us", &out);
    };
    mk_font(L"Segoe UI Variable Display", DWRITE_FONT_WEIGHT_BOLD,      20.0f, g_app.font_brand);
    mk_font(L"Segoe UI Variable Display", DWRITE_FONT_WEIGHT_SEMI_BOLD, 16.0f, g_app.font_heading);
    mk_font(L"Segoe UI",                  DWRITE_FONT_WEIGHT_SEMI_BOLD, 13.0f, g_app.font_bold);
    mk_font(L"Segoe UI",                  DWRITE_FONT_WEIGHT_NORMAL,    13.0f, g_app.font_body);
    mk_font(L"Segoe UI",                  DWRITE_FONT_WEIGHT_NORMAL,    11.5f, g_app.font_small);
    mk_font(L"Cascadia Mono",             DWRITE_FONT_WEIGHT_NORMAL,    11.5f, g_app.font_mono);
}

void SetUiScale(float new_scale, bool save = true) {
    float clamped = std::clamp(std::round(new_scale * 20.0f) / 20.0f, 0.75f, 1.75f);
    if (std::fabs(clamped - g_app.ui.ui_scale) < 0.001f) return;
    g_app.ui.ui_scale = clamped;
    RebuildFonts();
    if (save) noware::share::SaveUiSettings(g_app.ui);
    int pct = (int)std::lround(g_app.ui.ui_scale * 100.0f);
    g_app.toast = L"UI & Text Scale set to " + std::to_wstring(pct) + L"% (Ctrl++/Ctrl+-/Ctrl+0 or A-/A+)";
}

noware::dnd::DndPolicy ToDndPolicy(noware::vbox::ShareMode m) {
    switch (m) {
        case noware::vbox::ShareMode::Disabled:      return noware::dnd::DndPolicy::Disabled;
        case noware::vbox::ShareMode::HostToGuest:   return noware::dnd::DndPolicy::HostToGuest;
        case noware::vbox::ShareMode::GuestToHost:   return noware::dnd::DndPolicy::GuestToHost;
        case noware::vbox::ShareMode::Bidirectional: return noware::dnd::DndPolicy::Bidirectional;
    }
    return noware::dnd::DndPolicy::Bidirectional;
}

void SetHostClipboardFiles(HWND hwnd, const std::vector<std::wstring>& paths) {
    if (paths.empty()) return;
    size_t chars = 1;
    for (const auto& p : paths) chars += p.size() + 1;
    size_t bytes = sizeof(DROPFILES) + chars * sizeof(wchar_t);
    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
    if (!hg) return;
    auto* df = static_cast<DROPFILES*>(GlobalLock(hg));
    df->pFiles = sizeof(DROPFILES);
    df->fWide = TRUE;
    wchar_t* dst = reinterpret_cast<wchar_t*>(reinterpret_cast<uint8_t*>(df) + sizeof(DROPFILES));
    for (const auto& p : paths) {
        std::memcpy(dst, p.data(), p.size() * sizeof(wchar_t));
        dst += p.size();
        *dst++ = L'\0';
    }
    *dst = L'\0';
    GlobalUnlock(hg);
    if (OpenClipboard(hwnd)) {
        EmptyClipboard();
        SetClipboardData(CF_HDROP, hg);
        CloseClipboard();
    } else {
        GlobalFree(hg);
    }
}

class NoWareDropSource final : public IDropSource {
    std::atomic<LONG> ref_{1};
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDropSource) {
            *ppv = static_cast<IDropSource*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)++ref_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = (ULONG)--ref_;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryContinueDrag(BOOL esc, DWORD grfKeyState) override {
        if (esc) return DRAGDROP_S_CANCEL;
        if ((grfKeyState & (MK_LBUTTON | MK_RBUTTON)) == 0) return DRAGDROP_S_DROP;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GiveFeedback(DWORD) override {
        return DRAGDROP_S_USEDEFAULTCURSORS;
    }
};

bool StartNativeHostFileDragOut(HWND hwnd, const std::wstring& full_path) {
    PIDLIST_ABSOLUTE pidl = nullptr;
    if (FAILED(SHParseDisplayName(full_path.c_str(), nullptr, &pidl, 0, nullptr)) || !pidl)
        return false;
    IShellFolder* folder = nullptr;
    PCUITEMID_CHILD child = nullptr;
    bool ok = false;
    if (SUCCEEDED(SHBindToParent(pidl, IID_IShellFolder, reinterpret_cast<void**>(&folder), &child)) && folder) {
        IDataObject* dobj = nullptr;
        if (SUCCEEDED(folder->GetUIObjectOf(hwnd, 1, &child, IID_IDataObject, nullptr, reinterpret_cast<void**>(&dobj))) && dobj) {
            auto* src = new NoWareDropSource();
            DWORD eff = DROPEFFECT_NONE;
            HRESULT hr = DoDragDrop(dobj, src, DROPEFFECT_COPY, &eff);
            ok = (hr == DRAGDROP_S_DROP || hr == DRAGDROP_S_CANCEL);
            src->Release();
            dobj->Release();
        }
        folder->Release();
    }
    CoTaskMemFree(pidl);
    return ok;
}

uint64_t QueueRecursiveHostDrop(const std::wstring& share_root, const std::wstring& staged_top_name) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path root(share_root);
    fs::path top = root / staged_top_name;
    auto to_utf8 = [](const std::wstring& w) -> std::string {
        if (w.empty()) return {};
        int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
        if (n <= 0) return {};
        std::string s(n, '\0');
        WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
        return s;
    };
    uint64_t queued = 0;
    if (fs::is_regular_file(top, ec)) {
        uint64_t sz = fs::file_size(top, ec);
        if (g_app.share_bridge.QueueHostToGuestDrop(to_utf8(staged_top_name), false, sz) > 0) queued++;
        return queued;
    }
    if (fs::is_directory(top, ec)) {
        std::string base8 = to_utf8(staged_top_name);
        if (g_app.share_bridge.QueueHostToGuestDrop(base8, true, 0) > 0) queued++;
        for (auto it = fs::recursive_directory_iterator(
                 top, fs::directory_options::skip_permission_denied, ec);
             !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            fs::path rel = fs::relative(it->path(), root, ec);
            if (ec) continue;
            std::string rel8 = to_utf8(rel.wstring());
            bool is_dir = it->is_directory(ec);
            uint64_t sz = is_dir ? 0 : fs::file_size(it->path(), ec);
            if (g_app.share_bridge.QueueHostToGuestDrop(rel8, is_dir, sz) > 0) queued++;
        }
    }
    return queued;
}

void SyncVmSharedBridge() {
    if (g_app.selected_vm < 0 || g_app.selected_vm >= (int)g_app.vms.size()) return;
    const auto& vm_id = g_app.vms[g_app.selected_vm]->config.id;
    g_app.linked_folders = noware::vbox::LoadSharedFolders(vm_id);
    std::vector<noware::share::LinkedFolder> lfs;
    for (const auto& f : g_app.linked_folders) {
        lfs.push_back({ f.name, f.host_path, f.read_only, f.auto_mount });
    }
    g_app.share_bridge.SetActiveVmShare(noware::features::GetVmShareDir(vm_id), lfs);
    g_app.share_bridge.SetDragDropPolicy(ToDndPolicy(g_app.dnd_mode));
}

bool SyncDriverlessShareDrive(ManagedVm* cur, uint32_t* out_files = nullptr, std::string* err = nullptr) {
    if (!cur) return false;
    std::wstring sdir = noware::features::GetVmShareDir(cur->config.id);
    g_app.linked_folders = noware::vbox::LoadSharedFolders(cur->config.id);
    std::vector<noware::share::LinkedFolder> lfs;
    for (const auto& f : g_app.linked_folders) {
        lfs.push_back({ f.name, f.host_path, f.read_only, f.auto_mount });
    }
    std::wstring img_path = noware::features::GetNoWareDataRoot() + L"\\shares\\" + cur->config.id + L"_share.img";
    wchar_t selfDir[MAX_PATH]{};
    GetModuleFileNameW(nullptr, selfDir, MAX_PATH);
    std::wstring agent_path = selfDir;
    size_t sl = agent_path.find_last_of(L"\\/");
    agent_path = (sl != std::wstring::npos ? agent_path.substr(0, sl) : L".") + L"\\noware-guest-agent.exe";
    if (GetFileAttributesW(agent_path.c_str()) == INVALID_FILE_ATTRIBUTES) agent_path.clear();

    if (!noware::share::BuildFat32ShareImage(img_path, sdir, lfs, agent_path, 36, out_files, err)) {
        return false;
    }
    // Also generate a native Apple UDIF (.dmg) shared drive for macOS VMs or whenever a .dmg is attached!
    bool is_mac = (cur->config.id.find(L"mac") != std::wstring::npos || cur->name.find(L"macOS") != std::wstring::npos);
    if (!is_mac) {
        for (const auto& d : cur->config.disks) {
            std::wstring lp = d.path;
            std::transform(lp.begin(), lp.end(), lp.begin(), ::towlower);
            if (lp.ends_with(L".dmg")) { is_mac = true; break; }
        }
    }
    if (is_mac) {
        std::wstring dmg_path = noware::features::GetNoWareDataRoot() + L"\\shares\\" + cur->config.id + L"_share.dmg";
        noware::share::BuildMacOsDmgShareImage(dmg_path, sdir, lfs, agent_path, 36, nullptr, nullptr);
    }
    bool already = false;
    for (const auto& d : cur->config.disks) {
        if (_wcsicmp(d.path.c_str(), img_path.c_str()) == 0) { already = true; break; }
    }
    if (!already) {
        noware::DiskAttachment da{};
        da.path = img_path;
        da.bus = "virtio-scsi";
        da.lun = (int)cur->config.disks.size();
        da.use_cow_overlay = false;
        cur->config.disks.push_back(da);
    }
    if (cur->machine && cur->machine->GetTelemetry().running) {
        cur->machine->HotAttachDisk((int)cur->config.disks.size() - 1, img_path, false, err);
    }
    return true;
}

bool InitGraphics(HWND hwnd) {
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    D3D_FEATURE_LEVEL fls[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1 };
    D3D_FEATURE_LEVEL got{};
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
                                 fls, 2, D3D11_SDK_VERSION, &g_app.d3d_dev, &got, &g_app.d3d_ctx)))
    {
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags,
                                     fls, 2, D3D11_SDK_VERSION, &g_app.d3d_dev, &got, &g_app.d3d_ctx)))
            return false;
    }

    ComPtr<IDXGIDevice> dxgi_dev;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    g_app.d3d_dev.As(&dxgi_dev);
    dxgi_dev->GetAdapter(&adapter);
    adapter->GetParent(IID_PPV_ARGS(&factory));

    DXGI_SWAP_CHAIN_DESC1 scd{};
    scd.Width = g_app.width; scd.Height = g_app.height;
    scd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    scd.SampleDesc.Count = 1;
    scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.BufferCount = 2;
    scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    if (FAILED(factory->CreateSwapChainForHwnd(g_app.d3d_dev.Get(), hwnd, &scd, nullptr, nullptr, &g_app.swapchain))) {
        scd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        if (FAILED(factory->CreateSwapChainForHwnd(g_app.d3d_dev.Get(), hwnd, &scd, nullptr, nullptr, &g_app.swapchain)))
            return false;
    }

    D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), nullptr,
                      reinterpret_cast<void**>(g_app.d2d_factory.GetAddressOf()));
    g_app.d2d_factory->CreateDevice(dxgi_dev.Get(), &g_app.d2d_dev);
    g_app.d2d_dev->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &g_app.d2d_ctx);

    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                        reinterpret_cast<IUnknown**>(g_app.dwrite.GetAddressOf()));

    RebuildFonts();
    return CreateRenderTarget();
}

void DrawPanel(const D2D1_RECT_F& r, float rad, D2D1_COLOR_F fill, D2D1_COLOR_F border, float bw = 1.0f) {
    ComPtr<ID2D1SolidColorBrush> bf, bb;
    g_app.d2d_ctx->CreateSolidColorBrush(fill, &bf);
    g_app.d2d_ctx->CreateSolidColorBrush(border, &bb);
    D2D1_ROUNDED_RECT rr{ r, rad, rad };
    g_app.d2d_ctx->FillRoundedRectangle(rr, bf.Get());
    if (bw > 0.0f) g_app.d2d_ctx->DrawRoundedRectangle(rr, bb.Get(), bw);
}

void DrawTextBox(const std::wstring& txt, IDWriteTextFormat* fmt, const D2D1_RECT_F& r, D2D1_COLOR_F col,
                 DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING, bool single_line = false)
{
    if (!fmt || txt.empty()) return;
    ComPtr<ID2D1SolidColorBrush> br;
    g_app.d2d_ctx->CreateSolidColorBrush(col, &br);
    fmt->SetTextAlignment(align);
    fmt->SetWordWrapping(single_line ? DWRITE_WORD_WRAPPING_NO_WRAP : DWRITE_WORD_WRAPPING_WRAP);
    g_app.d2d_ctx->DrawTextW(txt.c_str(), (UINT32)txt.size(), fmt, r, br.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void AddAndDrawButton(const UiButton& b) {
    g_app.buttons.push_back(b);
    bool hov = (!g_app.show_guide && !g_app.show_palette && g_app.hover_btn == b.id && g_app.hover_tag == b.tag);
    D2D1_COLOR_F fill = b.primary ? (hov ? D2D1::ColorF(0x2EA043, 1.0f) : D2D1::ColorF(0x238636, 1.0f))
                      : b.danger  ? (hov ? D2D1::ColorF(0xDA3633, 1.0f) : D2D1::ColorF(0xB62324, 1.0f))
                      : b.accent  ? (hov ? D2D1::ColorF(0x264F78, 1.0f) : D2D1::ColorF(0x1C3454, 1.0f))
                      : (hov ? D2D1::ColorF(0x252E3D, 1.0f) : D2D1::ColorF(0x1B222F, 1.0f));
    D2D1_COLOR_F border = b.primary ? D2D1::ColorF(0x3FB950, 1.0f)
                        : b.accent  ? D2D1::ColorF(0x58A6FF, 0.9f)
                        : D2D1::ColorF(0x313D52, 1.0f);
    DrawPanel(b.rect, 8.0f, fill, border);
    float lh = 17.5f * g_app.ui.ui_scale;
    float ty = b.rect.top + std::max(1.0f, ((b.rect.bottom - b.rect.top) - lh) * 0.5f);
    DrawTextBox(b.label, g_app.font_bold.Get(), D2D1::RectF(b.rect.left + 2, ty, b.rect.right - 2, b.rect.bottom),
                D2D1::ColorF(0xF0F6FC, 1.0f), DWRITE_TEXT_ALIGNMENT_CENTER, true);
}

void SyncGuestFramebuffer(ManagedVm* vm) {
    if (!vm || !vm->machine) return;
    noware::gpu::DisplaySurface surf{};
    if (!vm->machine->Display().Snapshot(surf, g_app.last_fb_gen)) return;
    g_app.last_fb_gen = surf.generation;

    if (!surf.bgra_pixels.empty() && surf.width > 0 && surf.height > 0) {
        if (!g_app.guest_cpu_bmp || g_app.cpu_bmp_w != surf.width || g_app.cpu_bmp_h != surf.height) {
            g_app.guest_cpu_bmp.Reset();
            D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
                D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
            g_app.d2d_ctx->CreateBitmap(D2D1::SizeU(surf.width, surf.height),
                                        surf.bgra_pixels.data(), surf.width * 4, &bp, &g_app.guest_cpu_bmp);
            g_app.cpu_bmp_w = surf.width; g_app.cpu_bmp_h = surf.height;
        } else {
            D2D1_RECT_U dst{ 0, 0, surf.width, surf.height };
            g_app.guest_cpu_bmp->CopyFromMemory(&dst, surf.bgra_pixels.data(), surf.width * 4);
        }
    }
    if (surf.shared_dxgi_handle && surf.shared_dxgi_handle != g_app.cached_shared_handle) {
        g_app.cached_shared_handle = surf.shared_dxgi_handle;
        g_app.shared_guest_tex.Reset();
        g_app.guest_dxgi_bmp.Reset();
        if (SUCCEEDED(g_app.d3d_dev->OpenSharedResource(surf.shared_dxgi_handle, IID_PPV_ARGS(&g_app.shared_guest_tex)))) {
            ComPtr<IDXGISurface> gs;
            if (SUCCEEDED(g_app.shared_guest_tex.As(&gs))) {
                D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
                    D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
                g_app.d2d_ctx->CreateBitmapFromDxgiSurface(gs.Get(), &bp, &g_app.guest_dxgi_bmp);
            }
        }
    }
}

void DrawTooltip(float W, float H) {
    if (g_app.active_tip_title.empty()) return;
    float tw = 350.0f, th = 96.0f;
    float tx = g_app.mouse_x + 16.0f, ty = g_app.mouse_y + 20.0f;
    if (tx + tw > W - 14.0f) tx = W - tw - 14.0f;
    if (ty + th > H - 14.0f) ty = g_app.mouse_y - th - 14.0f;
    tx = std::max(12.0f, tx); ty = std::max(12.0f, ty);

    DrawPanel(D2D1::RectF(tx + 3, ty + 4, tx + tw + 3, ty + th + 4), 10.0f, D2D1::ColorF(0, 0.55f), D2D1::ColorF(0, 0), 0);
    DrawPanel(D2D1::RectF(tx, ty, tx + tw, ty + th), 9.0f, D2D1::ColorF(0x1B2333, 0.98f), D2D1::ColorF(0x58A6FF, 0.9f), 1.2f);
    DrawPanel(D2D1::RectF(tx + 10, ty + 10, tx + 13, ty + th - 10), 2.0f, D2D1::ColorF(0x58A6FF, 1.0f), D2D1::ColorF(0, 0), 0);
    DrawTextBox(g_app.active_tip_title, g_app.font_bold.Get(), D2D1::RectF(tx + 22, ty + 8, tx + tw - 10, ty + 28), D2D1::ColorF(0x79C0FF, 1.0f));
    DrawTextBox(g_app.active_tip_body, g_app.font_small.Get(), D2D1::RectF(tx + 22, ty + 28, tx + tw - 10, ty + th - 6), D2D1::ColorF(0xE6EDF3, 1.0f));
}

// =========================================================================
// Center Workspace Views (Display GUI Boot + Dedicated Serial Console + Pillars!)
// =========================================================================
void RenderDisplayView(const D2D1_RECT_F& vp, ManagedVm* cur, bool running) {
    // VMware Workstation Pro Guest Power & Input Control Strip
    float sc = g_app.ui.ui_scale;
    float bar_h = std::max(30.0f, 30.0f * sc);
    D2D1_RECT_F bar = D2D1::RectF(vp.left + 8, vp.top + 6, vp.right - 8, vp.top + 6 + bar_h);
    DrawPanel(bar, 7.0f, D2D1::ColorF(0x0E1420, 0.96f),
              (running && g_app.vm_input_focused) ? D2D1::ColorF(0x58A6FF, 0.95f) : D2D1::ColorF(0x232F44, 1.0f));
    float gx = bar.left + 6.0f, gy = bar.top + 3.0f, bh = bar_h - 6.0f;
    float badge_w = std::max(185.0f, 185.0f * sc);
    auto gbtn = [&](int id, const std::wstring& lbl, float bw, const std::wstring& tt, const std::wstring& tb, bool acc = false) {
        float sbw = bw * std::min(sc, 1.35f);
        if (gx + sbw > bar.right - badge_w) return;
        AddAndDrawButton({ D2D1::RectF(gx, gy, gx + sbw, gy + bh), lbl, tt, tb, id, 0, false, false, acc });
        gx += sbw + 5.0f;
    };
    gbtn(BTN_ACPI_SHUTDOWN, L"⏻ ACPI Off", 86.0f, L"Graceful ACPI Shutdown", L"Triggers the virtual PIIX4 ACPI Power Button (SCI IRQ 9) so the guest OS shuts down cleanly.");
    gbtn(BTN_RESET_VM,      L"↻ Reset",    68.0f, L"Hard Reset VM", L"Performs an instant cold reset of the selected virtual machine.");
    gbtn(BTN_SUSPEND_VM,    L"⏸ Suspend",  84.0f, L"Suspend to Disk (.nwmem)", L"Saves full guest RAM & vCPU state into a .nwmem file and powers off cleanly (VMware Suspend).");
    gbtn(BTN_CTRL_ALT_DEL,  L"⌨ Ctrl+Alt+Del", 104.0f, L"Send Ctrl+Alt+Del", L"Sends hardware PS/2 Ctrl+Alt+Del scancodes directly into the guest OS login/security screen.");
    gbtn(BTN_FULLSCREEN,    g_app.is_fullscreen ? L"🗗 Windowed" : L"⛶ Fullscreen", 94.0f, L"Toggle Fullscreen (F11)", L"Enters or exits borderless fullscreen workstation mode.");

    std::wstring mstatus = running
        ? (g_app.vm_input_focused ? L"⌨ VM Input Active • Right-Ctrl" : L"🖱 Click VM to interact • Seamless")
        : L"🖥 GUI Boot • UEFI GOP";
    DrawTextBox(mstatus, g_app.font_small.Get(), D2D1::RectF(bar.right - badge_w + 4, bar.top + 5, bar.right - 8, bar.bottom - 3),
                (running && g_app.vm_input_focused) ? D2D1::ColorF(0x58A6FF, 1.0f) : (running ? D2D1::ColorF(0x7EE787, 1.0f) : D2D1::ColorF(0x79C0FF, 1.0f)),
                DWRITE_TEXT_ALIGNMENT_TRAILING);

    D2D1_RECT_F inner = D2D1::RectF(vp.left + 8, bar.bottom + 4, vp.right - 8, vp.bottom - 8);
    auto fit_rect = [&](ID2D1Bitmap1* bmp) -> D2D1_RECT_F {
        D2D1_SIZE_F sz = bmp->GetSize();
        if (sz.width <= 0 || sz.height <= 0) return inner;
        float avail_w = inner.right - inner.left;
        float avail_h = inner.bottom - inner.top;
        float scale = std::min(avail_w / sz.width, avail_h / sz.height);
        float dw = sz.width * scale, dh = sz.height * scale;
        float ox = inner.left + (avail_w - dw) * 0.5f;
        float oy = inner.top + (avail_h - dh) * 0.5f;
        return D2D1::RectF(ox, oy, ox + dw, oy + dh);
    };
    g_app.display_draw_rect = inner;
    bool drew = false;
    if (running) {
        if (cur && cur->config.firmware == noware::FirmwareMode::Uefi && g_app.guest_cpu_bmp) {
            D2D1_RECT_F dr = fit_rect(g_app.guest_cpu_bmp.Get());
            g_app.display_draw_rect = dr;
            g_app.d2d_ctx->DrawBitmap(g_app.guest_cpu_bmp.Get(), dr, 1.0f, D2D1_INTERPOLATION_MODE_LINEAR);
            drew = true;
        } else if (g_app.guest_dxgi_bmp) {
            D2D1_RECT_F dr = fit_rect(g_app.guest_dxgi_bmp.Get());
            g_app.display_draw_rect = dr;
            g_app.d2d_ctx->DrawBitmap(g_app.guest_dxgi_bmp.Get(), dr, 1.0f, D2D1_INTERPOLATION_MODE_LINEAR);
            drew = true;
        } else if (g_app.guest_cpu_bmp) {
            D2D1_RECT_F dr = fit_rect(g_app.guest_cpu_bmp.Get());
            g_app.display_draw_rect = dr;
            g_app.d2d_ctx->DrawBitmap(g_app.guest_cpu_bmp.Get(), dr, 1.0f, D2D1_INTERPOLATION_MODE_LINEAR);
            drew = true;
        }
    }

    if (running && g_app.vm_input_focused) {
        ComPtr<ID2D1SolidColorBrush> fbr;
        g_app.d2d_ctx->CreateSolidColorBrush(D2D1::ColorF(0x388BFD, 0.92f), &fbr);
        D2D1_RECT_F fr = g_app.display_draw_rect;
        g_app.d2d_ctx->DrawRoundedRectangle(D2D1::RoundedRect(fr, 4.0f, 4.0f), fbr.Get(), 2.2f);
    }
    if (g_app.drop_flash_frames > 0) {
        g_app.drop_flash_frames--;
        D2D1_RECT_F ov = D2D1::RectF(inner.left + 20, inner.bottom - 48, inner.right - 20, inner.bottom - 12);
        DrawPanel(ov, 8.0f, D2D1::ColorF(0x12263F, 0.94f), D2D1::ColorF(0x58A6FF, 1.0f), 1.5f);
        DrawTextBox(L"📂 " + g_app.toast, g_app.font_bold.Get(), D2D1::RectF(ov.left + 12, ov.top + 8, ov.right - 12, ov.bottom - 6),
                    D2D1::ColorF(0x79C0FF, 1.0f), DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    if (drew && g_app.cpu_bmp_w > 0 && g_app.cpu_bmp_h > 0) {
        // Subtle floating live resolution badge in top-right corner of Display
        wchar_t rbadge[64]{};
        swprintf_s(rbadge, L"GUI Boot • %ux%u GOP", g_app.cpu_bmp_w, g_app.cpu_bmp_h);
        D2D1_RECT_F br = D2D1::RectF(inner.right - 168, inner.top + 6, inner.right - 6, inner.top + 28);
        DrawPanel(br, 6.0f, D2D1::ColorF(0x0D131E, 0.78f), D2D1::ColorF(0x388BFD, 0.65f));
        DrawTextBox(rbadge, g_app.font_small.Get(), D2D1::RectF(br.left + 6, br.top + 3, br.right - 6, br.bottom - 2),
                    D2D1::ColorF(0x79C0FF, 1.0f), DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    if (!drew) {
        float hx = (inner.left + inner.right) * 0.5f;
        float hy = (inner.top + inner.bottom) * 0.5f - (g_app.show_serial_overlay ? 65.0f : 6.0f);
        D2D1_RECT_F hero = D2D1::RectF(hx - 290, hy - 114, hx + 290, hy + 114);
        DrawPanel(hero, 14.0f, D2D1::ColorF(0x111724, 0.94f), D2D1::ColorF(0x28354D, 1.0f));
        DrawTextBox(running ? L"Starting Graphical GUI Boot (UEFI GOP)..." : (cur ? cur->name : L"NoWare Workstation"),
                    g_app.font_brand.Get(), D2D1::RectF(hero.left + 20, hero.top + 20, hero.right - 20, hero.top + 52),
                    D2D1::ColorF(0xF0F6FC, 1.0f), DWRITE_TEXT_ALIGNMENT_CENTER);
        std::wstring sub = running
            ? L"Booting 64-bit UEFI GOP graphics on bare-metal Intel VT-x/EPT.\nYour graphical OS display will appear here automatically.\n(Switch to the '>_ Console' tab anytime to watch live UEFI/COM1 logs.)"
            : L"GUI Boot (64-bit UEFI GOP + Direct3D 11) is enabled by default.\n\n• Click '▶ Power On' to launch Graphical Boot   • Click 'Mount ISO' for OS auto-detect\n• Drag the RAM slider (or type custom MB) on the right   • Open '>_ Console' for serial logs";
        DrawTextBox(sub, g_app.font_body.Get(), D2D1::RectF(hero.left + 22, hero.top + 60, hero.right - 22, hero.bottom - 14),
                    D2D1::ColorF(0x8B949E, 1.0f), DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    if (cur && g_app.show_serial_overlay) {
        float con_h = drew ? 112.0f : 170.0f;
        D2D1_RECT_F con = D2D1::RectF(inner.left + 10, inner.bottom - con_h, inner.right - 10, inner.bottom - 10);
        DrawPanel(con, 9.0f, D2D1::ColorF(0x090D15, drew ? 0.72f : 0.88f), D2D1::ColorF(0x2B374B, 1.0f));
        DrawTextBox(L"MINI SERIAL OVERLAY (0x3F8 & 0x402)  •  Use the '>_ Console' tab for full view", g_app.font_small.Get(),
                    D2D1::RectF(con.left + 12, con.top + 6, con.right - 12, con.top + 22), D2D1::ColorF(0x3FB950, 1.0f));
        std::string slog;
        { std::lock_guard<std::mutex> lk(cur->serial_mtx); slog = cur->serial_log; }
        if (slog.empty()) slog = "(Waiting for guest firmware / serial output — press Power On to boot)";
        size_t max_chars = drew ? 420 : 850;
        if (slog.size() > max_chars) slog = slog.substr(slog.size() - max_chars);
        DrawTextBox(Utf8ToW(slog), g_app.font_mono.Get(),
                    D2D1::RectF(con.left + 12, con.top + 24, con.right - 12, con.bottom - 8), D2D1::ColorF(0xD2E4F8, 1.0f));
    }
}

void RenderSerialConsoleView(const D2D1_RECT_F& vp, ManagedVm* cur, bool running) {
    DrawTextBox(L"Live Serial & UEFI Firmware Console (COM1 0x3F8 + DebugCon 0x402)", g_app.font_heading.Get(),
                D2D1::RectF(vp.left + 18, vp.top + 14, vp.right - 18, vp.top + 40), D2D1::ColorF(0xF0F6FC, 1.0f));

    float bx = vp.left + 18.0f, by = vp.top + 46.0f;
    AddAndDrawButton({ D2D1::RectF(bx, by, bx + 98, by + 30), L"📋 Paste",
                       L"Paste Clipboard to COM1", L"Streams host clipboard text directly into guest COM1 serial.", BTN_PASTE_CLIP, 0, true });
    bx += 104.0f;
    AddAndDrawButton({ D2D1::RectF(bx, by, bx + 92, by + 30), L"↵ Enter",
                       L"Send Enter Key", L"Sends CR/LF and PS/2 Enter to the running guest console.", BTN_CONSOLE_ENTER });
    bx += 98.0f;
    AddAndDrawButton({ D2D1::RectF(bx, by, bx + 84, by + 30), L"Ctrl+C",
                       L"Send Ctrl+C Interrupt", L"Sends ASCII ETX (0x03) over COM1 to interrupt guest commands.", BTN_CONSOLE_CTRLC });
    bx += 90.0f;
    AddAndDrawButton({ D2D1::RectF(bx, by, bx + 128, by + 30), g_app.serial_tcp.IsRunning() ? L"🔌 TCP :4444 ON" : L"🔌 COM1 TCP",
                       L"COM1-over-TCP Bridge (:4444)", L"Expose live COM1 serial over 127.0.0.1:4444 for PuTTY or telnet.", BTN_SERIAL_TCP, 0, false, false, g_app.serial_tcp.IsRunning() });
    bx += 134.0f;
    AddAndDrawButton({ D2D1::RectF(bx, by, bx + 86, by + 30), L"🗑 Clear",
                       L"Clear Console Output", L"Clears the displayed serial console buffer.", BTN_CONSOLE_CLEAR });
    bx += 92.0f;
    AddAndDrawButton({ D2D1::RectF(bx, by, bx + 122, by + 30), g_app.show_serial_overlay ? L"Overlay: ON" : L"Overlay: OFF",
                       L"Display Mini Overlay", L"Optionally show or hide a mini serial log bar at the bottom of the Display tab.", BTN_TOGGLE_CONSOLE });

    D2D1_RECT_F term = D2D1::RectF(vp.left + 16, by + 38, vp.right - 16, vp.bottom - 34);
    DrawPanel(term, 10.0f, D2D1::ColorF(0x060A10, 1.0f), D2D1::ColorF(0x28354D, 1.0f));

    std::string slog;
    if (cur) { std::lock_guard<std::mutex> lk(cur->serial_mtx); slog = cur->serial_log; }
    if (slog.empty()) {
        slog = running
            ? "(VM running — waiting for COM1 / OVMF debugcon output...)\n"
            : "(VM is powered off — click 'Power On' to boot. Graphical output renders in the 'Display' tab while firmware/kernel serial logs stream here.)\n";
    }
    if (slog.size() > 3800) slog = slog.substr(slog.size() - 3800);
    DrawTextBox(Utf8ToW(slog), g_app.font_mono.Get(),
                D2D1::RectF(term.left + 12, term.top + 10, term.right - 12, term.bottom - 10),
                D2D1::ColorF(0xD2E4F8, 1.0f));

    DrawTextBox(L"Tip: Type directly on your keyboard while on this tab to send input to guest COM1 / PS/2. Switch back to '🖥 Display' anytime for full GUI graphics.",
                g_app.font_small.Get(), D2D1::RectF(vp.left + 18, vp.bottom - 26, vp.right - 18, vp.bottom - 6),
                D2D1::ColorF(0x8B949E, 1.0f));
}

void RenderSnapshotsView(const D2D1_RECT_F& vp, ManagedVm* cur, bool running) {
    DrawTextBox(L"Hierarchical Snapshot Tree Manager & AutoProtect (VMware Parity)", g_app.font_heading.Get(),
                D2D1::RectF(vp.left + 20, vp.top + 16, vp.right - 20, vp.top + 42), D2D1::ColorF(0xF0F6FC, 1.0f));
    DrawTextBox(L"Branching parent→child snapshots (.nwsnap), Suspend-to-Disk (.nwmem), Full/Linked Clones, and AutoProtect!",
                g_app.font_body.Get(), D2D1::RectF(vp.left + 20, vp.top + 42, vp.right - 20, vp.top + 64), D2D1::ColorF(0x8B949E, 1.0f));

    float sbx = vp.left + 20.0f, sby = vp.top + 70.0f;
    float s_avail = vp.right - vp.left - 40.0f;
    float sbw = (s_avail - 24.0f) / 5.0f;
    AddAndDrawButton({ D2D1::RectF(sbx, sby, sbx + sbw, sby + 32), L"📸 Take Snapshot",
                       L"Capture Live Branching Snapshot", L"Saves live RAM + vCPU state as a child of the current snapshot node.",
                       BTN_TAKE_SNAPSHOT, 0, running, false, !running });
    sbx += sbw + 6.0f;
    AddAndDrawButton({ D2D1::RectF(sbx, sby, sbx + sbw, sby + 32), L"⏸ Suspend (.nwmem)",
                       L"Suspend VM to Disk", L"Hibernates live RAM + vCPU state to .nwmem and cleanly powers off the VM.",
                       BTN_SUSPEND_VM, 0, false, false, false });
    sbx += sbw + 6.0f;
    AddAndDrawButton({ D2D1::RectF(sbx, sby, sbx + sbw, sby + 32), L"🔁 Full Clone",
                       L"Independent Full Clone", L"Creates a standalone full copy of this VM and all attached virtual disks.",
                       BTN_FULL_CLONE, 0, false, false, true });
    sbx += sbw + 6.0f;
    AddAndDrawButton({ D2D1::RectF(sbx, sby, sbx + sbw, sby + 32), L"🧬 Linked Clone",
                       L"Zero-Space Linked Clone", L"Clones this VM instantly via Copy-on-Write .nwdiff overlay disks.",
                       BTN_LINKED_CLONE });
    sbx += sbw + 6.0f;
    bool ap_on = cur && cur->snap_tree.auto_protect.enabled;
    AddAndDrawButton({ D2D1::RectF(sbx, sby, sbx + sbw, sby + 32), ap_on ? L"⏱ AutoProtect: ON" : L"⏱ AutoProtect: OFF",
                       L"VMware AutoProtect Policy", L"Automatically schedules periodic rolling checkpoints (every 30m, keeps 5 snapshots).",
                       BTN_AUTOPROTECT_TOGGLE, 0, ap_on });

    float y = sby + 44.0f;
    if (!cur || cur->snap_tree.nodes.empty()) {
        D2D1_RECT_F empty_box = D2D1::RectF(vp.left + 20, y, vp.right - 20, y + 132);
        DrawPanel(empty_box, 10.0f, D2D1::ColorF(0x0E131C, 1.0f), D2D1::ColorF(0x232D3F, 1.0f));
        DrawTextBox(L"No snapshots captured yet for this VM.\n\n1. Click 'Power On' in the top bar\n2. Click '📸 Take Snapshot' to create a root or child branch node in the Snapshot Tree\n3. Click '⏪ Revert' to rewind live RAM/vCPU state, or '🗑 Delete' to consolidate and re-parent children!",
                    g_app.font_body.Get(), D2D1::RectF(empty_box.left + 18, empty_box.top + 16, empty_box.right - 18, empty_box.bottom - 14),
                    D2D1::ColorF(0x8B949E, 1.0f));
        return;
    }

    for (int i = 0; i < (int)cur->snap_tree.nodes.size(); ++i) {
        if (y + 68 > vp.bottom - 12) break;
        const auto& s = cur->snap_tree.nodes[i];
        int depth = std::min(5, noware::parity::GetSnapshotDepth(cur->snap_tree, s.id));
        float indent = (float)depth * 24.0f;
        D2D1_RECT_F card = D2D1::RectF(vp.left + 20 + indent, y, vp.right - 20, y + 64);
        DrawPanel(card, 9.0f, s.is_current ? D2D1::ColorF(0x132238, 1.0f) : D2D1::ColorF(0x111724, 1.0f),
                  s.is_current ? D2D1::ColorF(0x3FB950, 0.9f) : D2D1::ColorF(0x314059, 1.0f), s.is_current ? 1.4f : 1.0f);

        ComPtr<ID2D1SolidColorBrush> br;
        g_app.d2d_ctx->CreateSolidColorBrush(s.is_current ? D2D1::ColorF(0x3FB950, 1.0f) : D2D1::ColorF(0xA371F7, 1.0f), &br);
        g_app.d2d_ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(card.left + 18, card.top + 32), 5.5f, 5.5f), br.Get());

        std::wstring title = (depth > 0 ? L"↳ " : L"") + Utf8ToW(s.name) + (s.is_current ? L"   [★ CURRENT]" : L"");
        DrawTextBox(title, g_app.font_bold.Get(), D2D1::RectF(card.left + 34, card.top + 10, card.right - 204, card.top + 32),
                    s.is_current ? D2D1::ColorF(0x7EE787, 1.0f) : D2D1::ColorF(0xF0F6FC, 1.0f));
        wchar_t meta[256]{};
        swprintf_s(meta, L"%ls  •  %.2f MB sparse (from %.0f MB RAM)  •  ID: %ls",
            Utf8ToW(s.timestamp).c_str(), (double)s.compressed_bytes / (1024.0 * 1024.0),
            (double)s.ram_bytes / (1024.0 * 1024.0), Utf8ToW(s.id).c_str());
        DrawTextBox(meta, g_app.font_small.Get(), D2D1::RectF(card.left + 34, card.top + 34, card.right - 204, card.bottom - 8), D2D1::ColorF(0x8B949E, 1.0f));

        AddAndDrawButton({ D2D1::RectF(card.right - 196, card.top + 15, card.right - 102, card.top + 48), L"⏪ Revert",
                           L"Revert to Snapshot", L"Rewinds this running VM's RAM & vCPU state to this snapshot node.",
                           BTN_RESTORE_SNAPSHOT, i, false, false, true });
        AddAndDrawButton({ D2D1::RectF(card.right - 96, card.top + 15, card.right - 12, card.top + 48), L"🗑 Delete",
                           L"Delete & Consolidate Snapshot", L"Removes this snapshot node and re-parents any child branches cleanly.",
                           BTN_DELETE_SNAPSHOT, i, false, true, false });
        y += 72.0f;
    }
}

void RenderDisksView(const D2D1_RECT_F& vp) {
    DrawTextBox(L"Universal Disk Swiss-Army Knife & VM Importer", g_app.font_heading.Get(),
                D2D1::RectF(vp.left + 20, vp.top + 18, vp.right - 20, vp.top + 44), D2D1::ColorF(0xF0F6FC, 1.0f));
    DrawTextBox(L"Inspect partitions inside VHD/VHDX/VMDK/QCOW2/VDI, compact wasted space, or import VMware .vmx & VirtualBox .vbox VMs!",
                g_app.font_body.Get(), D2D1::RectF(vp.left + 20, vp.top + 44, vp.right - 20, vp.top + 68), D2D1::ColorF(0x8B949E, 1.0f));

    // Proportional button grid so nothing EVER clips or overlaps at any window size!
    float avail_w = vp.right - vp.left - 40.0f;
    float bw7 = (avail_w - 36.0f) / 7.0f;
    float bx = vp.left + 20, by = vp.top + 74;
    AddAndDrawButton({ D2D1::RectF(bx, by, bx + bw7, by + 30), L"🔍 Inspect",
                       L"Inspect Virtual Disk Partitions", L"Reads MBR/GPT partition tables & NTFS/FAT32/ext4/ISO/APFS filesystems.", BTN_INSPECT_DISK, 0, true });
    bx += bw7 + 6;
    AddAndDrawButton({ D2D1::RectF(bx, by, bx + bw7, by + 30), L"+ Create",
                       L"Visual Disk Creator", L"Creates a brand-new sparse 64 MB VHDX/QCOW2/VHD virtual disk image.", BTN_CREATE_DISK, 0, false, false, true });
    bx += bw7 + 6;
    AddAndDrawButton({ D2D1::RectF(bx, by, bx + bw7, by + 30), L"Convert...",
                       L"Format Converter", L"Converts VHD/VHDX/VMDK/QCOW2/VDI/DMG/RAW to another disk format.", BTN_CONVERT_DISK });
    bx += bw7 + 6;
    AddAndDrawButton({ D2D1::RectF(bx, by, bx + bw7, by + 30), L"Compact...",
                       L"Shrink & Compact Sparse Disk", L"Reclaims unused zero blocks from dynamic virtual disks.", BTN_COMPACT_DISK });
    bx += bw7 + 6;
    AddAndDrawButton({ D2D1::RectF(bx, by, bx + bw7, by + 30), L"↔ Expand",
                       L"Expand Disk (+64 MB)", L"Grows VirtualBox .vdi, Fixed .vhd, or RAW disk capacity in-place safely!", BTN_EXPAND_DISK, 0, false, false, true });
    bx += bw7 + 6;
    AddAndDrawButton({ D2D1::RectF(bx, by, bx + bw7, by + 30), L"Import .vmx",
                       L"VMware Importer", L"Imports a VMware Workstation .vmx VM.", BTN_IMPORT_VMX });
    bx += bw7 + 6;
    AddAndDrawButton({ D2D1::RectF(bx, by, bx + bw7, by + 30), L"📤 Export .vmx",
                       L"Export VMware Workstation .vmx", L"Exports this VM to a round-trip VMware Workstation 17.x (.vmx) config file!", BTN_EXPORT_VMX, 0, false, false, true });

    // Row 2: Disk Explorer, OVA, AES-256-GCM Encryption, Full Clone, ISO Builders
    float bx2 = vp.left + 20, by2 = by + 36;
    AddAndDrawButton({ D2D1::RectF(bx2, by2, bx2 + bw7, by2 + 30), L"📂 Browse FS",
                       L"Disk & APFS/DMG/ISO Explorer", L"Browse files inside APFS, ISO-9660, ext4, FAT32, VHD, or DMG without booting!", BTN_BROWSE_IMG_FILES, 0, true });
    bx2 += bw7 + 6;
    AddAndDrawButton({ D2D1::RectF(bx2, by2, bx2 + bw7, by2 + 30), L"🔒 Encrypt",
                       L"AES-256-GCM VM Encryption", L"Encrypts or decrypts any .nwvm / .nwsnap / disk file using Windows CNG AES-256-GCM + PBKDF2-SHA256!", BTN_ENCRYPT_VM, 0, false, false, true });
    bx2 += bw7 + 6;
    AddAndDrawButton({ D2D1::RectF(bx2, by2, bx2 + bw7, by2 + 30), L"🔁 Full Clone",
                       L"Create Independent Full Clone", L"Deep-copies the selected VM and all its virtual disks into a standalone VM.", BTN_FULL_CLONE });
    bx2 += bw7 + 6;
    AddAndDrawButton({ D2D1::RectF(bx2, by2, bx2 + bw7, by2 + 30), L"Import .vbox",
                       L"VirtualBox Importer", L"Imports a VirtualBox .vbox VM.", BTN_IMPORT_VBOX });
    bx2 += bw7 + 6;
    AddAndDrawButton({ D2D1::RectF(bx2, by2, bx2 + bw7, by2 + 30), L"📤 Export .vbox",
                       L"Export VirtualBox 7.x .vbox", L"Exports this VM to a round-trip VirtualBox 7.x XML (.vbox v1.19) file!", BTN_EXPORT_VBOX, 0, false, false, true });
    bx2 += bw7 + 6;
    AddAndDrawButton({ D2D1::RectF(bx2, by2, bx2 + bw7, by2 + 30), L"📦 .ova I/O",
                       L"Import OVA/OVF Appliance", L"Extracts and imports VMware/VirtualBox .ova or .ovf appliances.", BTN_IMPORT_OVA });
    bx2 += bw7 + 6;
    AddAndDrawButton({ D2D1::RectF(bx2, by2, bx2 + bw7, by2 + 30), L"💿 Pack ISO",
                       L"Folder-to-ISO Builder", L"Packs any folder into a real ISO-9660 .iso disc image!", BTN_PACK_ISO });

    float sc = g_app.ui.ui_scale;
    float y = by2 + 38.0f * std::min(sc, 1.25f);
    // File & Folder Transfer + Driverless Shared Folders Manager Card
    size_t lf_show = std::min<size_t>(g_app.linked_folders.size(), 3);
    float xfer_h = (156.0f + (float)lf_show * 28.0f) * std::min(sc, 1.3f);
    D2D1_RECT_F xfer = D2D1::RectF(vp.left + 20, y, vp.right - 20, y + xfer_h);
    DrawPanel(xfer, 10.0f, D2D1::ColorF(0x0E1624, 1.0f), D2D1::ColorF(0x388BFD, 0.65f));
    DrawTextBox(L"SHARED FOLDERS & DRAG-AND-DROP  (Driverless FAT32 Drive + WebDAV http://10.0.2.2:8088 + VirtIO-FS)",
                g_app.font_small.Get(), D2D1::RectF(xfer.left + 14, xfer.top + 8, xfer.right - 14, xfer.top + 28 * sc),
                D2D1::ColorF(0x79C0FF, 1.0f));
    float fx = xfer.left + 14, fy = xfer.top + 30.0f * std::min(sc, 1.25f);
    float fbh = std::max(28.0f, 30.0f * std::min(sc, 1.25f));
    float fbw = (xfer.right - xfer.left - 28.0f - 36.0f) / 7.0f;
    AddAndDrawButton({ D2D1::RectF(fx, fy, fx + fbw, fy + fbh), L"📤 File", L"Send File to Guest",
                       L"Copies any host file into this VM's share and pushes it to noware-guest-agent.exe.", BTN_SEND_FILE, 0, true });
    fx += fbw + 6;
    AddAndDrawButton({ D2D1::RectF(fx, fy, fx + fbw, fy + fbh), L"📁 + Folder", L"Link Host Shared Folder",
                       L"Pick any host folder to link directly into this VM (no copying, R/W or Read-Only toggle).", BTN_SF_ADD_FOLDER, 0, false, false, true });
    fx += fbw + 6;
    AddAndDrawButton({ D2D1::RectF(fx, fy, fx + fbw, fy + fbh), g_app.ui.drop_folder_links ? L"🔗 Link" : L"📋 Copy",
                       L"Folder Drag-and-Drop Mode", L"Switch between linking dropped folders in-place (zero disk copy) or copying files into the VM share.", BTN_SF_TOGGLE_DROP_MODE });
    fx += fbw + 6;
    AddAndDrawButton({ D2D1::RectF(fx, fy, fx + fbw, fy + fbh), L"💾 Auto Drv", L"Sync Auto-Mapped Shared Drive",
                       L"Packs shared files, linked folders, auto-map scripts (Win/macOS/Linux), and noware-guest-agent.exe into a zero-driver FAT32 drive!", BTN_SF_SYNC_DRIVE, 0, false, false, true });
    fx += fbw + 6;
    AddAndDrawButton({ D2D1::RectF(fx, fy, fx + fbw, fy + fbh), L"🍎 Pack DMG", L"Export macOS UDIF .dmg Share",
                       L"Builds a native Apple macOS UDIF (.dmg) containing your shared folders + macOS WebDAV auto-mount script!", BTN_SF_PACK_DMG });
    fx += fbw + 6;
    AddAndDrawButton({ D2D1::RectF(fx, fy, fx + fbw, fy + fbh), L"📂 Open", L"Open Shared Folder in Explorer",
                       L"Opens NoWareShare in Windows Explorer (live auto-watched!).", BTN_OPEN_SHARE });
    fx += fbw + 6;
    std::wstring clip_lbl = L"📋 " + Utf8ToW(noware::vbox::ShareModeName(g_app.clip_mode));
    AddAndDrawButton({ D2D1::RectF(fx, fy, fx + fbw, fy + fbh), clip_lbl, L"Clipboard & DnD Mode",
                       L"Cycles Bidirectional, HostToGuest, GuestToHost, or Disabled shared clipboard & drag-and-drop.", BTN_CLIP_MODE_CYCLE });

    float ly = fy + fbh + 8.0f;
    for (size_t i = 0; i < lf_show; ++i) {
        const auto& lf = g_app.linked_folders[i];
        float rh = 24.0f * std::min(sc, 1.2f);
        D2D1_RECT_F row = D2D1::RectF(xfer.left + 14, ly, xfer.right - 14, ly + rh);
        DrawPanel(row, 5.0f, D2D1::ColorF(0x121C2E, 1.0f), D2D1::ColorF(0x283850, 1.0f));
        std::wstring ltxt = L"🔗 " + Utf8ToW(lf.name) + L"  →  " + lf.host_path;
        DrawTextBox(ltxt, g_app.font_small.Get(), D2D1::RectF(row.left + 8, row.top + 3, row.right - 116, row.bottom - 2), D2D1::ColorF(0xE6EDF3, 1.0f));
        AddAndDrawButton({ D2D1::RectF(row.right - 110, row.top + 2, row.right - 46, row.bottom - 2),
                           lf.read_only ? L"RO" : L"R/W", L"Toggle Read-Only / Read-Write",
                           L"Switches this linked shared folder between Read-Only and Read-Write.", BTN_SF_TOGGLE_RO, (int)i, false, false, !lf.read_only });
        AddAndDrawButton({ D2D1::RectF(row.right - 42, row.top + 2, row.right - 4, row.bottom - 2),
                           L"✕", L"Unlink Shared Folder", L"Removes this linked folder from the VM (host files are never deleted).", BTN_SF_REMOVE, (int)i, false, true });
        ly += rh + 4.0f;
    }

    std::wstring slist = L"Shared Files (" + std::to_wstring(g_app.shared_items.size()) + L") • Linked (" + std::to_wstring(g_app.linked_folders.size()) + L"): ";
    if (g_app.shared_items.empty() && g_app.linked_folders.empty()) {
        slist += L"Drag & drop ANY file or folder onto NoWare! Run noware-guest-agent.exe inside guest for live Desktop drop & clipboard.";
    } else {
        for (size_t i = 0; i < g_app.shared_items.size() && i < 6; ++i) {
            if (i > 0) slist += L"  •  ";
            slist += (g_app.shared_items[i].is_directory ? L"📁 " : L"📄 ") + g_app.shared_items[i].name;
        }
    }
    DrawTextBox(slist, g_app.font_small.Get(), D2D1::RectF(xfer.left + 14, ly + 2, xfer.right - 14, xfer.bottom - 6), D2D1::ColorF(0xC9D1D9, 1.0f));

    y = xfer.bottom + 14;
    if (!g_app.browsed_files.empty()) {
        D2D1_RECT_F fb = D2D1::RectF(vp.left + 20, y, vp.right - 20, y + 104);
        DrawPanel(fb, 10.0f, D2D1::ColorF(0x0F172A, 1.0f), D2D1::ColorF(0x38BDF8, 0.7f));
        std::wstring fh = L"EXPLORER (" + Utf8ToW(g_app.browsed_fs_type) + L" • " + std::to_wstring(g_app.browsed_files.size()) + L" entries): ";
        for (size_t i = 0; i < g_app.browsed_files.size() && i < 10; ++i) {
            if (i > 0) fh += L"  |  ";
            fh += (g_app.browsed_files[i].is_directory ? L"📁" : L"📄") + Utf8ToW(g_app.browsed_files[i].name);
        }
        DrawTextBox(fh, g_app.font_mono.Get(), D2D1::RectF(fb.left + 12, fb.top + 10, fb.right - 12, fb.bottom - 10), D2D1::ColorF(0x79C0FF, 1.0f));
        y = fb.bottom + 10;
    }
    if (!g_app.has_inspection) {
        DrawPanel(D2D1::RectF(vp.left + 20, y, vp.right - 20, y + 100), 10.0f, D2D1::ColorF(0x0E131C, 1.0f), D2D1::ColorF(0x232D3F, 1.0f));
        DrawTextBox(L"Click 'Inspect Disk...' to view partitions, filesystems, and reclaimable space for any VHD, VHDX, VMDK, QCOW2, VDI, or ISO file.",
                    g_app.font_body.Get(), D2D1::RectF(vp.left + 36, y + 32, vp.right - 36, y + 80), D2D1::ColorF(0x8B949E, 1.0f));
        return;
    }

    const auto& ins = g_app.inspection;
    D2D1_RECT_F sum = D2D1::RectF(vp.left + 20, y, vp.right - 20, y + 96);
    DrawPanel(sum, 10.0f, D2D1::ColorF(0x111724, 1.0f), D2D1::ColorF(0x314059, 1.0f));
    wchar_t info[512]{};
    swprintf_s(info,
        L"File   : %ls\n"
        L"Format : %ls (%ls)   |   Table: %ls\n"
        L"Size   : %.2f MB virtual / %.2f MB on host   |   Reclaimable estimate: ~%.1f MB",
        ins.disk_info.path.c_str(),
        Utf8ToW(noware::blk::FormatName(ins.disk_info.format)).c_str(),
        Utf8ToW(ins.disk_info.subtype).c_str(),
        Utf8ToW(ins.table_type).c_str(),
        (double)ins.disk_info.virtual_size / (1024.0 * 1024.0),
        (double)ins.disk_info.actual_size / (1024.0 * 1024.0),
        (double)ins.zero_bytes_estimate / (1024.0 * 1024.0));
    DrawTextBox(info, g_app.font_mono.Get(), D2D1::RectF(sum.left + 14, sum.top + 12, sum.right - 14, sum.bottom - 10), D2D1::ColorF(0xE6EDF3, 1.0f));

    y += 110;
    DrawTextBox(L"DETECTED PARTITIONS & FILESYSTEMS", g_app.font_small.Get(),
                D2D1::RectF(vp.left + 20, y, vp.right - 20, y + 20), D2D1::ColorF(0x58A6FF, 1.0f));
    y += 26;
    for (const auto& p : ins.partitions) {
        if (y + 58 > vp.bottom - 16) break;
        D2D1_RECT_F pc = D2D1::RectF(vp.left + 20, y, vp.right - 20, y + 54);
        DrawPanel(pc, 8.0f, D2D1::ColorF(0x0E131C, 1.0f), D2D1::ColorF(0x28354D, 1.0f));
        wchar_t pline[256]{};
        swprintf_s(pline, L"#%d [%ls] %ls   •   Filesystem: %ls   •   %.2f MB (LBA %llu)%ls",
            p.index, Utf8ToW(p.scheme).c_str(), Utf8ToW(p.type_name).c_str(), Utf8ToW(p.fs_magic).c_str(),
            (double)p.size_bytes / (1024.0 * 1024.0), (unsigned long long)p.start_lba, p.bootable ? L"  [BOOTABLE]" : L"");
        DrawTextBox(pline, g_app.font_body.Get(), D2D1::RectF(pc.left + 14, pc.top + 16, pc.right - 14, pc.bottom - 10), D2D1::ColorF(0xE6EDF3, 1.0f));
        y += 62;
    }
}

void RenderHardwareView(const D2D1_RECT_F& vp, ManagedVm* cur) {
    DrawTextBox(L"Interactive Virtual Motherboard & Performance Advisor", g_app.font_heading.Get(),
                D2D1::RectF(vp.left + 20, vp.top + 18, vp.right - 20, vp.top + 44), D2D1::ColorF(0xF0F6FC, 1.0f));
    DrawTextBox(L"Click any hardware chip below to customize it, or hover for plain-English beginner explanations!",
                g_app.font_body.Get(), D2D1::RectF(vp.left + 20, vp.top + 44, vp.right - 20, vp.top + 68), D2D1::ColorF(0x8B949E, 1.0f));
    if (!cur) return;

    float cw = (vp.right - vp.left - 64.0f) / 3.0f;
    float ch = 84.0f;
    float x0 = vp.left + 20, y0 = vp.top + 74;

    auto draw_chip = [&](int col, int row, int btn_id, const std::wstring& title, const std::wstring& val,
                         const std::wstring& tip_body, uint32_t accent) {
        D2D1_RECT_F r = D2D1::RectF(x0 + col * (cw + 12), y0 + row * (ch + 10),
                                    x0 + col * (cw + 12) + cw, y0 + row * (ch + 10) + ch);
        bool hov = (g_app.hover_btn == btn_id && btn_id != 0);
        DrawPanel(r, 10.0f, hov ? D2D1::ColorF(0x1B2638, 1.0f) : D2D1::ColorF(0x111724, 1.0f),
                  D2D1::ColorF(accent, hov ? 1.0f : 0.65f), hov ? 1.5f : 1.0f);
        DrawTextBox(title, g_app.font_small.Get(), D2D1::RectF(r.left + 12, r.top + 8, r.right - 12, r.top + 24), D2D1::ColorF(accent, 1.0f));
        DrawTextBox(val, g_app.font_bold.Get(), D2D1::RectF(r.left + 12, r.top + 28, r.right - 12, r.bottom - 8), D2D1::ColorF(0xF0F6FC, 1.0f));
        if (btn_id != 0) {
            g_app.buttons.push_back({ r, L"", title, tip_body, btn_id });
        } else {
            g_app.info_zones.push_back({ r, title, tip_body });
        }
    };

    draw_chip(0, 0, BTN_VCPU_CYCLE, L"CPU • INTEL VT-x / EPT",
              std::to_wstring(cur->config.vcpus) + L" Virtual Cores\n(Click to cycle 1/2/4)",
              L"Runs guest instructions directly on your host CPU via NoWare's Ring-0 VT-x/EPT kernel driver or WHPX.", 0x58A6FF);
    draw_chip(1, 0, BTN_RAM_CYCLE, L"MEMORY • EPT + BALLOON",
              std::to_wstring(cur->config.memory_mb) + L" MB Guest RAM\n(Click to cycle)",
              L"Pinned guest RAM mapped through 4-level Extended Page Tables. VirtIO-Balloon automatically reclaims unused pages!", 0x3FB950);
    draw_chip(2, 0, BTN_TOGGLE_TPM2, L"SECURITY • UEFI + vTPM 2.0",
              std::wstring(L"OVMF x64 UEFI\nvTPM 2.0: ") + (cur->config.enable_tpm2 ? L"ENABLED" : L"OFF"),
              L"Virtual TPM 2.0 CRB chip at 0xFED40000 lets Windows 11 installers and BitLocker detect hardware TPM 2.0.", 0xA371F7);

    draw_chip(0, 1, BTN_TOGGLE_GPU, L"3D GPU CONTROLLER",
              cur->config.gpu_mode == noware::gpu::GpuMode::Svga3d
                  ? (L"SVGA3D (D3D11) • " + std::to_wstring(cur->config.vram_mb) + L" MB\nWindows 3D Primary")
                  : L"VirtIO-GPU (VirGL D3D11)\nLinux 3D Primary",
              L"Click to switch between Windows-first SVGA3D (Direct3D 11 FIFO) and Linux VirtIO-GPU (VirGL + D3D11 hardware accel).", 0xF0883E);
    draw_chip(1, 1, BTN_TOGGLE_AUDIO, L"AUDIO • VIRTIO-SND",
              std::wstring(L"Windows Audio Sink:\n") + (cur->config.enable_audio ? L"ENABLED (48kHz)" : L"MUTED"),
              L"Routes guest VirtIO-SND PCM audio streams straight to your host Windows speakers.", 0x79C0FF);
    draw_chip(2, 1, BTN_TOGGLE_USB, L"USB 3.0 xHCI + VIRTIO-FS",
              std::wstring(L"USB xHCI: ") + (cur->config.enable_usb_xhci ? L"ON\n" : L"OFF\n") + L"Share: NoWareShare",
              L"4-port USB 3.0 xHCI controller with virtual HID tablet plus VirtIO-FS host folder sharing (Documents\\NoWareShare).", 0x56D364);

    // Hardware Acceleration Bar: Nested VT-x + 3D GPU Accel + Detected Host GPU
    float ay = y0 + 2 * (ch + 10) + 4;
    D2D1_RECT_F acc_bar = D2D1::RectF(vp.left + 20, ay, vp.right - 20, ay + 42.0f);
    DrawPanel(acc_bar, 8.0f, D2D1::ColorF(0x0E1522, 1.0f), D2D1::ColorF(0x2F4464, 1.0f));
    bool host_nested_cap = (g_app.drv_caps.capabilities & NW_CAP_NESTED_VTX) != 0 || g_app.whpx_ok;
    std::wstring nest_lbl = std::wstring(L"Nested VT-x: ") + (cur->config.enable_nested_virt ? L"ON" : L"OFF");
    AddAndDrawButton({ D2D1::RectF(acc_bar.left + 10, acc_bar.top + 7, acc_bar.left + 162, acc_bar.bottom - 7),
                       nest_lbl, L"Toggle Nested Virtualization (VT-x / EPT)",
                       host_nested_cap
                           ? L"Exposes virtual Intel VT-x/EPT (L1 -> L2 VMCS12/VMCS02) so hypervisors like KVM, Docker/WSL2, or nested VMs can run inside this guest."
                           : L"Enables Nested VT-x on supported Ring-0 VT-x or WHPX hosts. (Host Ring-0 driver/WHPX currently inactive.)",
                       BTN_TOGGLE_NESTED, 0, cur->config.enable_nested_virt, false, !cur->config.enable_nested_virt });
    std::wstring gpu3d_lbl = std::wstring(L"3D GPU Accel: ") + (cur->config.enable_3d ? L"ON" : L"OFF");
    AddAndDrawButton({ D2D1::RectF(acc_bar.left + 170, acc_bar.top + 7, acc_bar.left + 322, acc_bar.bottom - 7),
                       gpu3d_lbl, L"Toggle Hardware 3D GPU Acceleration",
                       L"Enables host Direct3D 11 hardware acceleration for SVGA3D and VirtIO-GPU (works in UEFI mode too via PCI 3D controller subclass).",
                       BTN_TOGGLE_3D, 0, cur->config.enable_3d, false, !cur->config.enable_3d });
    std::wstring host_gpu_txt = L"Host GPU: WARP Software Fallback";
    if (!g_app.host_gpus.empty()) {
        const auto& g0 = g_app.host_gpus[0];
        host_gpu_txt = L"Host GPU: " + Utf8ToW(g0.adapter_name) + L" (" + std::to_wstring(g0.dedicated_vram_mb) +
                       L" MB, " + (g0.is_hardware ? L"HW D3D11" : L"WARP") + L")";
    }
    if (host_nested_cap) host_gpu_txt += L"  •  Nested VT-x Ready";
    DrawTextBox(host_gpu_txt, g_app.font_mono.Get(),
                D2D1::RectF(acc_bar.left + 334, acc_bar.top + 11, acc_bar.right - 12, acc_bar.bottom - 7),
                D2D1::ColorF(0x79C0FF, 1.0f));

    // Virtual Network Editor (VMnet0 / VMnet1 / VMnet8 / LAN-1) + Traffic Shaper + Port Forwarding
    float ny = acc_bar.bottom + 8;
    D2D1_RECT_F net_card = D2D1::RectF(vp.left + 20, ny, vp.right - 20, vp.bottom - 134);
    DrawPanel(net_card, 10.0f, D2D1::ColorF(0x0E131C, 1.0f), D2D1::ColorF(0x28354D, 1.0f));
    DrawTextBox(L"VIRTUAL NETWORK EDITOR (VMnet0 Bridged • VMnet1 Host-Only • VMnet8 NAT • LAN Segments)",
                g_app.font_small.Get(), D2D1::RectF(net_card.left + 14, net_card.top + 9, net_card.right - 16, net_card.top + 26),
                D2D1::ColorF(0x58A6FF, 1.0f));

    // Virtual Switch selector pills + Traffic Shaper + Port Forward + Check Update
    float vx = net_card.left + 14.0f, vy = net_card.top + 30.0f;
    for (int i = 0; i < (int)g_app.vnets.size() && i < 4; ++i) {
        const auto& vn = g_app.vnets[i];
        bool active = (i == g_app.selected_vnet);
        std::wstring lbl = Utf8ToW(vn.name);
        AddAndDrawButton({ D2D1::RectF(vx, vy, vx + 84.0f, vy + 26.0f), lbl,
                           L"Select Virtual Switch", L"Switch active VMware-compatible virtual network (VMnet0 Bridged, VMnet1 Host-Only, VMnet8 NAT, LAN Segment).",
                           BTN_VNET_SELECT, i, false, false, active });
        vx += 90.0f;
    }
    std::wstring shaper_lbl = L"📶 Shaper";
    if (g_app.selected_vnet >= 0 && g_app.selected_vnet < (int)g_app.vnets.size()) {
        shaper_lbl = L"📶 " + Utf8ToW(g_app.vnets[g_app.selected_vnet].shaper.preset_name);
    }
    AddAndDrawButton({ D2D1::RectF(vx + 4.0f, vy, net_card.right - 246.0f, vy + 26.0f), shaper_lbl,
                       L"Cycle Bandwidth / Latency Shaper", L"Simulates Unlimited LAN, 100 Mbps, 4G LTE (45ms), or 3G Lossy (140ms, 2% loss) right on this VMnet!",
                       BTN_VNET_SHAPER, 0, false, false, true });
    AddAndDrawButton({ D2D1::RectF(net_card.right - 240.0f, vy, net_card.right - 124.0f, vy + 26.0f), L"+ Port :3000",
                       L"Add NAT Port Forward", L"Maps host 127.0.0.1:3000 -> Guest 10.0.2.15:3000 for local web/dev testing.", BTN_ADD_PORT_FWD });
    AddAndDrawButton({ D2D1::RectF(net_card.right - 118.0f, vy, net_card.right - 12.0f, vy + 26.0f), L"🔄 Update",
                       L"Check GitLab for Updates", L"Checks latest.txt on gitlab.com/ibay770/noware for newer NoWare releases.", BTN_CHECK_UPDATE });

    float ry = vy + 34.0f;
    if (g_app.selected_vnet >= 0 && g_app.selected_vnet < (int)g_app.vnets.size()) {
        const auto& vn = g_app.vnets[g_app.selected_vnet];
        const wchar_t* kstr = (vn.kind == noware::parity::VNetKind::Bridged) ? L"Bridged"
                            : (vn.kind == noware::parity::VNetKind::HostOnly) ? L"Host-Only"
                            : (vn.kind == noware::parity::VNetKind::Nat) ? L"NAT" : L"LAN Segment";
        wchar_t vinfo[256]{};
        swprintf_s(vinfo, L"Switch: %ls [%ls]  •  Subnet: %ls  •  GW: %ls  •  DHCP: %ls (%ls–%ls)",
            Utf8ToW(vn.name).c_str(), kstr, Utf8ToW(vn.subnet).c_str(), Utf8ToW(vn.gateway).c_str(),
            vn.dhcp_enabled ? L"ON" : L"OFF", Utf8ToW(vn.dhcp_start).c_str(), Utf8ToW(vn.dhcp_end).c_str());
        DrawTextBox(vinfo, g_app.font_mono.Get(), D2D1::RectF(net_card.left + 16, ry, net_card.right - 16, ry + 20), D2D1::ColorF(0x79C0FF, 1.0f));
        ry += 24.0f;
    }

    auto rules = noware::net::GetNatPortForwards();
    for (const auto& r : rules) {
        if (ry + 22 > net_card.bottom - 8) break;
        wchar_t rbuf[160]{};
        swprintf_s(rbuf, L"•  [%ls]  Host 127.0.0.1:%u  →  Guest %ls:%u   (%ls)",
            Utf8ToW(r.proto).c_str(), r.host_port, Utf8ToW(r.guest_ip).c_str(), r.guest_port, Utf8ToW(r.label).c_str());
        DrawTextBox(rbuf, g_app.font_mono.Get(), D2D1::RectF(net_card.left + 16, ry, net_card.right - 16, ry + 20), D2D1::ColorF(0xC9D1D9, 1.0f));
        ry += 22;
    }

    // v2.2.0 VMPal AI Agent MCP & Scale Computing HyperCore Bar (HEAT / HA / DR / Isolated Process)
    float hcy = vp.bottom - 168.0f;
    float hc_avail = vp.right - vp.left - 40.0f;
    float hcbw = (hc_avail - 24.0f) / 5.0f;
    float hcx = vp.left + 20.0f;
    auto ap = noware::hc::LoadAgentPolicy(cur->config.id);
    auto hp = noware::hc::LoadHeatPolicy(cur->config.id);
    auto ha = noware::hc::LoadHaPolicy(cur->config.id);

    AddAndDrawButton({ D2D1::RectF(hcx, hcy, hcx + hcbw, hcy + 32), ap.enabled ? L"🤖 Agent MCP: ON" : L"🤖 Agent MCP: OFF",
                       L"VMPal Per-VM AI Agent MCP Access", L"Toggles sandboxed AI agent control (noware-mcp.exe) for this VM. Off by default with 1-click instant revoke!",
                       BTN_AGENT_MCP_TOGGLE, 0, ap.enabled, false, !ap.enabled });
    hcx += hcbw + 6.0f;
    AddAndDrawButton({ D2D1::RectF(hcx, hcy, hcx + hcbw, hcy + 32), L"🔥 HEAT: P" + std::to_wstring(hp.ssd_priority) + L"/11",
                       L"Scale HyperCore HEAT Auto-Tiering", L"Cycles SSD Priority (0=Archive, 4=Balanced, 8=Hot Flash, 11=Pin NVMe). Tier: " + Utf8ToW(hp.active_tier),
                       BTN_HEAT_CYCLE, 0, false, false, true });
    hcx += hcbw + 6.0f;
    AddAndDrawButton({ D2D1::RectF(hcx, hcy, hcx + hcbw, hcy + 32), ha.enabled ? L"🛡 HA Heal: ON" : L"🛡 HA Heal: OFF",
                       L"Scale Self-Healing HA Watchdog", L"Monitors VM health, Ring-0 VT-x status, and host 30 GB free-space guard with auto-restart.",
                       BTN_HA_TOGGLE, 0, ha.enabled });
    hcx += hcbw + 6.0f;
    AddAndDrawButton({ D2D1::RectF(hcx, hcy, hcx + hcbw, hcy + 32), L"🔁 DR Replicate",
                       L"Scale Async DR Replication", L"Replicates VM profile (.nwvm/.vmx/.vbox) & snapshots to a DR target with SHA-256 verification manifest!",
                       BTN_DR_REPLICATE });
    hcx += hcbw + 6.0f;
    AddAndDrawButton({ D2D1::RectF(hcx, hcy, hcx + hcbw, hcy + 32), L"🪟 Isolate VM",
                       L"VMPal Process Isolation", L"Launches this VM in its own dedicated standalone OS process so crashes never impact other VMs!",
                       BTN_ISOLATE_VM });

    // v2.4.0 Live Hardware Boot Test bar
    {
        float ly = vp.bottom - 164.0f;
        float ly2 = ly + 38.0f; // v2.5.0 bare-metal / picker row
        float lw = vp.right - vp.left - 40.0f;
        auto profiles = noware::livehw::AllProfiles();
        auto prof = profiles[g_app.live_profile_idx % (int)profiles.size()];
        std::wstring run_lbl = g_app.live_test_running
            ? L"\U0001F9EA Live Hardware Boot Test RUNNING\u2026 (watchdog)"
            : L"\U0001F9EA Live Hardware Boot Test";
        AddAndDrawButton({ D2D1::RectF(vp.left + 20, ly, vp.left + 20 + lw * 0.52f, ly + 32),
            run_lbl,
            L"Live Hardware Boot Test",
            L"Boots this VM's disk like a real PC would \u2014 standard hardware only, no virtual-machine shortcuts \u2014 so missing drivers and boot errors show up here first. The real disk is NEVER written: it is opened read-only and every guest write goes to a throwaway overlay. Errors are caught in a report (Documents\\NoWare\\live-test). For a physical disk use: noware-cli list-disks, then noware-cli live-test --disk \\.\\PhysicalDriveN",
            BTN_LIVE_TEST_RUN, 0, !g_app.live_test_running, false, true });
        AddAndDrawButton({ D2D1::RectF(vp.left + 26 + lw * 0.52f, ly, vp.right - 20, ly + 32),
            L"Profile: " + Utf8ToW(noware::livehw::ProfileDisplayName(prof)) + L" (click to change)",
            L"Hardware Profile",
            Utf8ToW(noware::livehw::SpecFor(prof).plain_language),
            BTN_LIVE_TEST_PROFILE, 0, false, false, true });
        // v2.5.0: Bare Metal Boot (strict, plain verdict) + disk picker + USB
        std::wstring disk_lbl = L"\U0001F4BD Target: this VM's disk/ISO (click: physical disk)";
        std::wstring disk_tip = L"Click to enumerate physical disks and cycle the live-test target. "
            L"The system/boot disk is flagged inline. Every target is opened read-only + CoW overlay; "
            L"the real disk is never written. Enumeration may need Administrator.";
        if (g_app.live_disk_sel >= 0 && g_app.live_disk_sel < (int)g_app.live_disks.size()) {
            const auto& d = g_app.live_disks[g_app.live_disk_sel];
            disk_lbl = L"\U0001F4BD PhysicalDrive" + std::to_wstring(d.number) + L" " +
                       Utf8ToW(d.model) + L" (" + Utf8ToW(d.bus) + L", " +
                       std::to_wstring(d.size_bytes / 1000000000ull) + L" GB)" +
                       (d.is_system_disk || d.is_boot_disk
                            ? L" \u26A0 SYSTEM DISK (read-only + overlay)"
                            : L" (read-only + overlay)");
            if (d.is_system_disk || d.is_boot_disk)
                disk_tip = L"\u26A0 This is the SYSTEM/BOOT disk of this PC. It is still only opened "
                           L"READ-ONLY with a throwaway overlay, so the test cannot write it - but "
                           L"expect a BitLocker recovery prompt if the volume is TPM-sealed.";
        }
        AddAndDrawButton({ D2D1::RectF(vp.left + 20, ly2, vp.left + 20 + lw * 0.34f, ly2 + 32),
            g_app.live_test_running ? L"\U0001F5A5 Bare Metal Boot RUNNING\u2026"
                                    : L"\U0001F5A5 Bare Metal Boot",
            L"Bare Metal Boot",
            L"One click: boot the target the way a real PC would - standard hardware only (strict "
            L"profile), no virtual-machine shortcuts - and get a plain-language verdict: 'Booted like "
            L"bare metal' or 'Would fail on bare metal: <reason> + next fix'. Read-only + overlay; "
            L"the real disk is never written. Standard PC hardware: AHCI storage, e1000 NIC, "
            L"Secure Boot enforced at the pre-boot gate (hash db/dbx + Windows-trusted signatures), "
            L"fresh vTPM (BitLocker may ask for its key). Legacy BIOS via CLI --profile bios.",
            BTN_BARE_METAL_BOOT, 0, !g_app.live_test_running, false, true });
        AddAndDrawButton({ D2D1::RectF(vp.left + 26 + lw * 0.34f, ly2, vp.left + 20 + lw * 0.80f, ly2 + 32),
            disk_lbl, L"Physical Disk Picker", disk_tip,
            BTN_LIVE_DISK_PICK, 0, false, false, true });
        AddAndDrawButton({ D2D1::RectF(vp.left + 26 + lw * 0.80f, ly2, vp.right - 20, ly2 + 32),
            L"\U0001F50C Test this USB",
            L"Test this USB (Bare Metal)",
            L"Finds the first removable/USB physical disk and Bare-Metal-Boots it (strict profile, "
            L"read-only + overlay, plain verdict). Great for checking a bootable USB stick before "
            L"rebooting a real PC from it.",
            BTN_LIVE_USB_TEST, 0, !g_app.live_test_running, false, true });
        // v2.7.0: update checker + first-run wizard reopen
        float ly3 = ly2 + 38.0f;
        AddAndDrawButton({ D2D1::RectF(vp.left + 20, ly3, vp.left + 20 + lw * 0.50f, ly3 + 32),
            L"\U0001F504 Check for updates",
            L"Check for updates",
            L"Asks GitLab whether a newer NoWare release exists and shows the download link. "
            L"It never downloads or installs anything by itself. Background checks at startup "
            L"happen only if you opted in during first-run setup.",
            BTN_UPDATE_CHECK, 0, false, false, true });
        AddAndDrawButton({ D2D1::RectF(vp.left + 26 + lw * 0.50f, ly3, vp.right - 20, ly3 + 32),
            L"\U0001F9ED First-run wizard",
            L"First-run wizard",
            L"Reopens the plain-language setup: what NoWare is, Bare Metal Boot, optional "
            L"ring-0 driver (unsigned warning), right-click menus, and update-check opt-in. "
            L"It normally shows only once and never re-nags.",
            BTN_FIRST_RUN_WIZARD, 0, false, false, true });
    }

    // Performance Advisor Bar
    D2D1_RECT_F adv = D2D1::RectF(vp.left + 20, vp.bottom - 50, vp.right - 20, vp.bottom - 16);
    DrawPanel(adv, 10.0f, D2D1::ColorF(0x13221A, 1.0f), D2D1::ColorF(0x2EA043, 0.7f));
    std::wstring tip_msg = L"💡 Performance Advisor: ";
    if (!g_app.ring0_ok) tip_msg += L"Ring-0 driver is stopped — click 'Start Ring-0 Driver' in the sidebar for bare-metal VT-x/EPT speed!";
    else if (cur->config.memory_mb < 512 && cur->config.firmware == noware::FirmwareMode::Uefi) tip_msg += L"Increase RAM to 512 MB+ for smoother 64-bit UEFI & OS installer boot.";
    else tip_msg += L"Optimal! Ring-0 VT-x/EPT active, VMware 0x5658 & VBoxGuest 80EE:CAFE PCI ready, vTPM 2.0 ON, and CoW safe.";
    DrawTextBox(tip_msg, g_app.font_body.Get(), D2D1::RectF(adv.left + 16, adv.top + 8, adv.right - 16, adv.bottom - 6), D2D1::ColorF(0x7EE787, 1.0f));
}

void RenderWslView(const D2D1_RECT_F& vp) {
    DrawTextBox(L"WSL Reloaded & Docker Engine Dashboard", g_app.font_heading.Get(),
                D2D1::RectF(vp.left + 20, vp.top + 18, vp.right - 20, vp.top + 44), D2D1::ColorF(0xF0F6FC, 1.0f));
    DrawTextBox(L"Run WSL2 Linux distros & Docker Engine natively on NoWare's Ring-0 VT-x/EPT + VirtIO-VSOCK — zero Hyper-V or VMware needed!",
                g_app.font_body.Get(), D2D1::RectF(vp.left + 20, vp.top + 44, vp.right - 20, vp.top + 68), D2D1::ColorF(0x8B949E, 1.0f));

    const auto& ws = g_app.wsl_status;
    D2D1_RECT_F st_card = D2D1::RectF(vp.left + 20, vp.top + 78, vp.right - 20, vp.top + 232);
    DrawPanel(st_card, 10.0f, D2D1::ColorF(0x111724, 1.0f), D2D1::ColorF(0x314059, 1.0f));

    wchar_t wbuf[512]{};
    swprintf_s(wbuf,
        L"WSLReloaded Install : %ls (%ls)\n"
        L"nowared VMM Daemon  : %ls  (\\\\.\\pipe\\noware-vmm-ctl)\n"
        L"Docker Engine Pipe  : %ls  (\\\\.\\pipe\\docker_engine)\n"
        L"Rootfs Disk (VHD)   : %ls (%llu MB)\n"
        L"Docker Data (VHD)   : %ls (%llu MB)\n"
        L"Alpine Boot ISO     : %ls",
        ws.installed ? L"INSTALLED (NoWare Backend Active!)" : L"Not Found", ws.install_dir.c_str(),
        ws.nowared_running ? L"RUNNING" : L"Stopped (click Start nowared below)",
        ws.docker_pipe_ready ? L"CONNECTED" : L"Idle",
        ws.distro_vhd_present ? L"Ready (distro.vhd)" : L"Missing", (unsigned long long)ws.distro_size_mb,
        ws.docker_vhd_present ? L"Ready (docker-data.vhd)" : L"Missing", (unsigned long long)ws.docker_size_mb,
        ws.alpine_iso_present ? L"Ready (alpine.iso)" : L"Missing");
    DrawTextBox(wbuf, g_app.font_mono.Get(), D2D1::RectF(st_card.left + 16, st_card.top + 14, st_card.right - 16, st_card.bottom - 12), D2D1::ColorF(0xE6EDF3, 1.0f));

    float bx = vp.left + 20, by = vp.top + 248;
    AddAndDrawButton({ D2D1::RectF(bx, by, bx + 178, by + 38), ws.nowared_running ? L"nowared: RUNNING" : L"▶  Start nowared",
                       L"Start NoWare Headless Daemon", L"Starts nowared.exe so WSLReloaded's computecore.dll routes VMs & Vsock directly to NoWare.", BTN_WSL_START_DAEMON, 0, !ws.nowared_running });
    bx += 188;
    AddAndDrawButton({ D2D1::RectF(bx, by, bx + 188, by + 38), L"🐳  Launch Docker WSL",
                       L"Start Docker Engine via WSLReloaded", L"Launches vmware-wsl.exe --docker using NoWare backend (bridges \\\\.\\pipe\\docker_engine & tcp://127.0.0.1:2375).", BTN_WSL_LAUNCH_DOCKER, 0, false, false, true });
    bx += 198;
    AddAndDrawButton({ D2D1::RectF(bx, by, bx + 174, by + 38), L"Open WSL Reloaded GUI",
                       L"Launch vmware-wsl-gui.exe", L"Opens the WSL Reloaded GUI launcher connected to NoWare.", BTN_WSL_OPEN_GUI });
    bx += 184;
    AddAndDrawButton({ D2D1::RectF(bx, by, bx + 166, by + 38), L"Inspect distro.vhd",
                       L"Inspect WSL Rootfs Partitions", L"Opens distro.vhd in the Disk Swiss-Army Knife to view ext4 partitions and size.", BTN_WSL_INSPECT_DISTRO });

    // Second row: Register as System Docker Engine Replacement + Open docker-compose.yml / Dockerfile!
    AddAndDrawButton({ D2D1::RectF(vp.left + 20, by + 50, vp.left + 306, by + 88), L"⚙  Register as Docker Replacement",
                       L"Register NoWare as Windows Docker Replacement",
                       L"Sets DOCKER_HOST=npipe:////./pipe/docker_engine, creates Docker context 'noware', and registers right-click launch!",
                       BTN_WSL_REGISTER_DOCKER, 0, true });
    AddAndDrawButton({ D2D1::RectF(vp.left + 316, by + 50, vp.left + 556, by + 88), L"📄  Open docker-compose.yml...",
                       L"Parse & Launch Docker Project",
                       L"Parses services, images, and ports into live Service Cards and auto-maps ports into SLIRP NAT!",
                       BTN_OPEN_COMPOSE, 0, false, false, true });

    // Pack 3: Docker Compose / Dockerfile Visual Service Cards
    float cy = by + 102;
    if (g_app.has_docker_proj && !g_app.docker_proj.services.empty()) {
        DrawTextBox(L"DOCKER PROJECT: " + Utf8ToW(g_app.docker_proj.project_name) + L"  (Ports auto-mapped to SLIRP NAT)",
                    g_app.font_small.Get(), D2D1::RectF(vp.left + 20, cy, vp.right - 20, cy + 20), D2D1::ColorF(0x79C0FF, 1.0f));
        cy += 24;
        for (int i = 0; i < (int)g_app.docker_proj.services.size(); ++i) {
            if (cy + 58 > vp.bottom - 14) break;
            const auto& svc = g_app.docker_proj.services[i];
            D2D1_RECT_F sc = D2D1::RectF(vp.left + 20, cy, vp.right - 20, cy + 54);
            DrawPanel(sc, 8.0f, D2D1::ColorF(0x0E131C, 1.0f), svc.running ? D2D1::ColorF(0x3FB950, 0.8f) : D2D1::ColorF(0x28354D, 1.0f));
            std::string pstr;
            for (const auto& pm : svc.ports) {
                if (!pstr.empty()) pstr += ", ";
                pstr += std::to_string(pm.host_port) + "->" + std::to_string(pm.container_port);
            }
            if (pstr.empty()) pstr = "internal";
            DrawTextBox(Utf8ToW(svc.name + "  [" + (svc.running ? "RUNNING" : "STOPPED") + "]"),
                        g_app.font_bold.Get(), D2D1::RectF(sc.left + 14, sc.top + 8, sc.right - 140, sc.top + 28),
                        svc.running ? D2D1::ColorF(0x7EE787, 1.0f) : D2D1::ColorF(0xF0F6FC, 1.0f));
            DrawTextBox(Utf8ToW("Image: " + svc.image + "   |   Ports: " + pstr),
                        g_app.font_small.Get(), D2D1::RectF(sc.left + 14, sc.top + 30, sc.right - 140, sc.bottom - 6), D2D1::ColorF(0x8B949E, 1.0f));
            AddAndDrawButton({ D2D1::RectF(sc.right - 118, sc.top + 11, sc.right - 14, sc.top + 43),
                               svc.running ? L"■ Stop" : L"▶ Start",
                               L"Start / Stop Container Service", L"Toggles this Docker service and syncs with NoWare Docker Engine.",
                               BTN_SVC_TOGGLE, i, !svc.running, svc.running });
            cy += 60;
        }
    } else {
        D2D1_RECT_F hint = D2D1::RectF(vp.left + 20, cy, vp.right - 20, cy + 68);
        DrawPanel(hint, 9.0f, D2D1::ColorF(0x0E131C, 1.0f), D2D1::ColorF(0x232D3F, 1.0f));
        DrawTextBox(L"Tip: Drag & drop any docker-compose.yml or Dockerfile onto NoWare (or click 'Open docker-compose.yml...') to inspect services, auto-map NAT ports, and launch containers!",
                    g_app.font_body.Get(), D2D1::RectF(hint.left + 16, hint.top + 16, hint.right - 16, hint.bottom - 12), D2D1::ColorF(0x8B949E, 1.0f));
    }
}

void DrawBeginnerGuideOverlay(float W, float H) {
    if (!g_app.show_guide) return;
    ComPtr<ID2D1SolidColorBrush> dim;
    g_app.d2d_ctx->CreateSolidColorBrush(D2D1::ColorF(0x05080F, 0.80f), &dim);
    g_app.d2d_ctx->FillRectangle(D2D1::RectF(0, 0, W, H), dim.Get());

    float cw = std::min(840.0f, W - 80.0f), ch = std::min(560.0f, H - 80.0f);
    float cx = (W - cw) * 0.5f, cy = (H - ch) * 0.5f;
    DrawPanel(D2D1::RectF(cx, cy, cx + cw, cy + ch), 14.0f, D2D1::ColorF(0x131A26, 1.0f), D2D1::ColorF(0x3B5378, 1.0f), 1.5f);

    DrawTextBox(L"NoWare Quick-Start Guide for Beginners", g_app.font_brand.Get(), D2D1::RectF(cx + 26, cy + 20, cx + cw - 120, cy + 52), D2D1::ColorF(0xF0F6FC, 1.0f));
    DrawTextBox(L"Explore all 5 tabs in the top bar, hover any chip for plain-English info, or press Ctrl+K anytime!",
                g_app.font_body.Get(), D2D1::RectF(cx + 26, cy + 50, cx + cw - 26, cy + 74), D2D1::ColorF(0x8B949E, 1.0f));
    AddAndDrawButton({ D2D1::RectF(cx + cw - 102, cy + 20, cx + cw - 22, cy + 50), L"Got It", L"Close", L"Return to workspace.", BTN_CLOSE_GUIDE, 0, true });

    struct Card { const wchar_t* n; const wchar_t* t; const wchar_t* b; uint32_t c; };
    Card cards[4] = {
        { L"1", L"Full UEFI Boot + Smart ISO Detection",
          L"Click 'Mount ISO...' on any VM — NoWare reads the ISO label (Windows 11, Ubuntu, Debian, Alpine) and auto-configures UEFI, vTPM 2.0, GPU, and RAM before you click 'Power On'!", 0x58A6FF },
        { L"2", L"Time-Travel Snapshots & Disk Swiss-Army Knife",
          L"Use the 'Snapshots' tab to freeze live RAM & vCPU state in 1 click. Use 'Disks & Import' to inspect MBR/GPT partitions inside VHD/VHDX/VMDK/QCOW2/VDI or import VMware .vmx / VirtualBox .vbox VMs!", 0x3FB950 },
        { L"3", L"Interactive Motherboard, 3D GPU & Zero-Config NAT",
          L"Open 'Hardware Map' to click & tweak CPU, RAM, vTPM 2.0, SVGA3D/VirtIO GPU, Audio, USB 3.0 xHCI, and NAT Port Forwarding rules with beginner explanations.", 0xA371F7 },
        { L"4", L"WSL Reloaded & Docker (Zero Hyper-V / VMware)",
          L"Open 'WSL & Docker' to start nowared.exe and launch Docker Engine or Linux distros straight on NoWare's Ring-0 VT-x/EPT hypervisor and VirtIO-VSOCK bridge!", 0xF0883E },
    };
    float card_w = (cw - 68.0f) * 0.5f, card_h = (ch - 122.0f) * 0.5f;
    for (int i = 0; i < 4; ++i) {
        float x = cx + 26 + (i % 2) * (card_w + 16), y = cy + 88 + (i / 2) * (card_h + 14);
        DrawPanel(D2D1::RectF(x, y, x + card_w, y + card_h), 10.0f, D2D1::ColorF(0x0E131D, 1.0f), D2D1::ColorF(0x263245, 1.0f));
        DrawPanel(D2D1::RectF(x + 14, y + 14, x + 40, y + 40), 13.0f, D2D1::ColorF(cards[i].c, 0.22f), D2D1::ColorF(cards[i].c, 0.9f));
        DrawTextBox(cards[i].n, g_app.font_bold.Get(), D2D1::RectF(x + 14, y + 18, x + 40, y + 38), D2D1::ColorF(cards[i].c, 1.0f), DWRITE_TEXT_ALIGNMENT_CENTER);
        DrawTextBox(cards[i].t, g_app.font_bold.Get(), D2D1::RectF(x + 50, y + 17, x + card_w - 14, y + 42), D2D1::ColorF(0xF0F6FC, 1.0f));
        DrawTextBox(cards[i].b, g_app.font_body.Get(), D2D1::RectF(x + 16, y + 50, x + card_w - 16, y + card_h - 12), D2D1::ColorF(0xB1BAC4, 1.0f));
    }
}

void DrawCommandPaletteOverlay(float W, float H) {
    if (!g_app.show_palette) return;
    ComPtr<ID2D1SolidColorBrush> dim;
    g_app.d2d_ctx->CreateSolidColorBrush(D2D1::ColorF(0x05080F, 0.72f), &dim);
    g_app.d2d_ctx->FillRectangle(D2D1::RectF(0, 0, W, H), dim.Get());

    float pw = 460.0f, ph = 390.0f;
    float px = (W - pw) * 0.5f, py = 96.0f;
    DrawPanel(D2D1::RectF(px, py, px + pw, py + ph), 12.0f, D2D1::ColorF(0x161D2B, 1.0f), D2D1::ColorF(0x58A6FF, 0.9f), 1.5f);
    DrawTextBox(L"⌘  Command Palette (Ctrl+K  •  Esc to close)", g_app.font_bold.Get(),
                D2D1::RectF(px + 18, py + 14, px + pw - 18, py + 36), D2D1::ColorF(0x79C0FF, 1.0f));

    struct CmdItem { int id; const wchar_t* label; };
    CmdItem items[8] = {
        { BTN_POWER_TOGGLE,     L"▶  Power On / Stop Selected VM" },
        { BTN_SUSPEND_VM,       L"⏸  Suspend VM to Disk (.nwmem)" },
        { BTN_MOUNT_ISO,        L"💿  Mount Bootable ISO (Auto-Detect OS)" },
        { BTN_TAKE_SNAPSHOT,    L"📸  Take Branching Live Snapshot" },
        { BTN_EXPORT_VMX,       L"📤  Export VMware Workstation (.vmx)" },
        { BTN_ENCRYPT_VM,       L"🔒  Encrypt / Decrypt File (AES-256-GCM)" },
        { BTN_FULL_CLONE,       L"🔁  Create Independent Full Clone" },
        { BTN_GUIDE,            L"❓  Open Beginner Quick-Start Guide" },
    };
    float iy = py + 48.0f;
    for (const auto& it : items) {
        AddAndDrawButton({ D2D1::RectF(px + 16, iy, px + pw - 16, iy + 36), it.label, L"", L"", it.id });
        iy += 41.0f;
    }
}

void RenderFrame() {
    if (!g_app.d2d_ctx) return;
    {
        std::lock_guard<std::mutex> lk(g_app.live_test_mtx);
        if (!g_app.live_test_toast.empty()) {
            g_app.toast = g_app.live_test_toast;
            g_app.live_test_toast.clear();
        }
    }
    g_app.frame_counter++;
    if ((g_app.frame_counter % 120) == 0) RefreshHostStatus();

    ManagedVm* cur = (g_app.selected_vm >= 0 && g_app.selected_vm < (int)g_app.vms.size())
                     ? g_app.vms[g_app.selected_vm].get() : nullptr;
    bool running = cur && cur->machine && cur->machine->GetTelemetry().running;
    noware::vmm::VmTelemetry tel = (cur && cur->machine) ? cur->machine->GetTelemetry() : noware::vmm::VmTelemetry{};

    if (cur && running) {
        if ((g_app.frame_counter % 4) == 0) {
            uint64_t delta = (tel.vm_exits_total >= cur->last_exits) ? (tel.vm_exits_total - cur->last_exits) : 0;
            cur->last_exits = tel.vm_exits_total;
            cur->exit_history.push_back(delta);
            if (cur->exit_history.size() > 48) cur->exit_history.pop_front();
        }
        SyncGuestFramebuffer(cur);
        if (g_app.avi_rec.IsRecording() && (g_app.frame_counter % 4) == 0) {
            noware::gpu::DisplaySurface surf{};
            if (cur->machine->Display().Snapshot(surf, 0) && surf.width > 0 && surf.height > 0 &&
                surf.bgra_pixels.size() >= (size_t)surf.width * surf.height) {
                g_app.avi_rec.WriteFrameBgra(surf.bgra_pixels.data(), surf.width, surf.height);
            }
        }
    }

    float W = (float)g_app.width, H = (float)g_app.height;
    float sc = g_app.ui.ui_scale;
    float sidebar_w = std::clamp(g_app.ui.sidebar_width * (0.85f + 0.15f * sc), 180.0f, W * 0.34f);
    float right_w   = std::clamp(g_app.ui.inspector_width * (0.85f + 0.15f * sc), 210.0f, W * 0.35f);
    float top_h = std::max(60.0f, 62.0f * std::min(sc, 1.35f));
    float tab_h = std::max(38.0f, 40.0f * std::min(sc, 1.35f));
    float status_h = std::max(26.0f, 28.0f * std::min(sc, 1.35f));

    g_app.buttons.clear();
    g_app.info_zones.clear();

    g_app.d2d_ctx->BeginDraw();
    g_app.d2d_ctx->Clear(D2D1::ColorF(0x0B0F17, 1.0f));

    // ---- Top Command Bar ----
    DrawPanel(D2D1::RectF(10, 10, W - 10, top_h), 12.0f, D2D1::ColorF(0x131924, 1.0f), D2D1::ColorF(0x253042, 1.0f));
    float logo_sz = std::min(32.0f, top_h - 24.0f);
    float logo_y = 10.0f + (top_h - 10.0f - logo_sz) * 0.5f;
    DrawPanel(D2D1::RectF(20, logo_y, 20 + logo_sz, logo_y + logo_sz), 8.0f, D2D1::ColorF(0x1F6FEB, 0.28f), D2D1::ColorF(0x58A6FF, 0.9f));
    DrawTextBox(L"N", g_app.font_brand.Get(), D2D1::RectF(20, logo_y + 1, 20 + logo_sz, logo_y + logo_sz), D2D1::ColorF(0x79C0FF, 1.0f), DWRITE_TEXT_ALIGNMENT_CENTER);
    DrawTextBox(std::wstring(L"NoWare v") + NOWARE_VERSION_WSTR, g_app.font_brand.Get(), D2D1::RectF(28 + logo_sz, 14, sidebar_w - 6, 14 + 28 * sc), D2D1::ColorF(0xF0F6FC, 1.0f));
    DrawTextBox(noware::features::IsPortableMode() ? L"PORTABLE USB • UEFI • 3D" : L"WORKSTATION • SMP • UEFI • 3D", g_app.font_small.Get(), D2D1::RectF(28 + logo_sz, top_h - 19 * std::min(sc, 1.25f), sidebar_w - 6, top_h - 2), D2D1::ColorF(0x8B949E, 1.0f));

    // Right-side utility controls: A- / 100% / A+ + Tray + Ctrl+K + Guide
    float tb_y1 = 18.0f, tb_y2 = top_h - 8.0f;
    float sbtn_w = 30.0f * std::min(sc, 1.2f);
    float spct_w = 46.0f * std::min(sc, 1.25f);
    float tray_w = 68.0f * std::min(sc, 1.2f);
    float cmdk_w = 88.0f * std::min(sc, 1.2f);
    float guid_w = 82.0f * std::min(sc, 1.2f);
    float rx = W - 18.0f;
    AddAndDrawButton({ D2D1::RectF(rx - guid_w, tb_y1, rx, tb_y2), L"? Guide",
                       L"Beginner Quick-Start Guide", L"Opens a friendly 4-step walkthrough of every NoWare feature.", BTN_GUIDE, 0, false, false, true });
    rx -= guid_w + 6.0f;
    AddAndDrawButton({ D2D1::RectF(rx - cmdk_w, tb_y1, rx, tb_y2), L"⌘ Ctrl+K",
                       L"Quick Command Palette", L"Jump to any action (Import VMX, Snapshot, Inspect Disk, WSL Daemon) from the keyboard!", BTN_CMD_PALETTE });
    rx -= cmdk_w + 6.0f;
    AddAndDrawButton({ D2D1::RectF(rx - tray_w, tb_y1, rx, tb_y2), L"⬇ Tray",
                       L"Minimize to System Tray", L"Keeps VMs & Docker running cleanly in the Windows notification tray.", BTN_MIN_TRAY });
    rx -= tray_w + 8.0f;
    AddAndDrawButton({ D2D1::RectF(rx - sbtn_w, tb_y1, rx, tb_y2), L"A+",
                       L"Increase UI & Text Size (Ctrl++)", L"Enlarges all UI fonts and panels smoothly (up to 175%).", BTN_SCALE_UP });
    rx -= sbtn_w + 3.0f;
    wchar_t pct_lbl[16]{};
    swprintf_s(pct_lbl, L"%d%%", (int)std::lround(sc * 100.0f));
    AddAndDrawButton({ D2D1::RectF(rx - spct_w, tb_y1, rx, tb_y2), pct_lbl,
                       L"Reset UI Scale to 100% (Ctrl+0)", L"Click or press Ctrl+0 to reset text & UI scaling back to 100%.", BTN_SCALE_RESET, 0, false, false, std::fabs(sc - 1.0f) > 0.01f });
    rx -= spct_w + 3.0f;
    AddAndDrawButton({ D2D1::RectF(rx - sbtn_w, tb_y1, rx, tb_y2), L"A-",
                       L"Decrease UI & Text Size (Ctrl+-)", L"Shrinks UI fonts and panels cleanly (down to 75%).", BTN_SCALE_DOWN });
    float right_ctrl_x = rx - sbtn_w - 8.0f;

    float bx = sidebar_w + 10.0f;
    auto top_btn = [&](int id, const std::wstring& lbl, float bw, const std::wstring& tt, const std::wstring& tb,
                       bool pri = false, bool dan = false, bool acc = false) {
        float sbw = bw * std::min(sc, 1.25f);
        if (bx + sbw > right_ctrl_x) return; // Keep toolbar crisp & never overlap right utility controls!
        AddAndDrawButton({ D2D1::RectF(bx, tb_y1, bx + sbw, tb_y2), lbl, tt, tb, id, 0, pri, dan, acc });
        bx += sbw + 6.0f;
    };
    top_btn(BTN_POWER_TOGGLE, running ? L"■ Stop VM" : L"▶ Power On", 98.0f,
            running ? L"Power Off VM" : L"Power On VM",
            L"Boots or stops this VM on NoWare's native Ring-0 Intel VT-x/EPT hypervisor.", !running, running);
    top_btn(BTN_PAUSE, tel.paused ? L"Resume" : L"Pause", 62.0f,
            L"Pause / Resume", L"Freezes vCPUs cleanly while preserving RAM & display.");
    top_btn(BTN_MOUNT_ISO, L"Mount ISO", 88.0f,
            L"Mount Bootable ISO (Smart Auto-Detect)", L"Pick any Windows or Linux .iso! NoWare reads its label and auto-applies UEFI, vTPM 2.0, GPU & RAM presets.");
    top_btn(BTN_ATTACH_DISK, L"Disk...", 64.0f,
            L"Attach Virtual Disk", L"Open VHD, VHDX, VMDK, QCOW2, VDI, DMG, or RAW natively with safe Copy-on-Write protection.");
    top_btn(BTN_TOGGLE_FW, (!cur || cur->config.firmware == noware::FirmwareMode::Uefi) ? L"🖥 GUI Boot" : L"🎮 3D Lab", 90.0f,
            L"Boot Mode (GUI Boot Default)", L"GUI Boot (Default): Boots full 64-bit UEFI GOP graphics in the Display tab. Click to switch to Instant 3D Sandbox.", false, false, (!cur || cur->config.firmware == noware::FirmwareMode::Uefi));
    top_btn(BTN_SCREENSHOT, L"📷 F12", 62.0f,
            L"Capture Screenshot (F12)", L"Saves live VM framebuffer to BMP and copies it to Windows Clipboard!");
    top_btn(BTN_REC_AVI, g_app.avi_rec.IsRecording() ? L"⏹ AVI" : L"⏺ AVI", 62.0f,
            L"Native AVI Video Recorder", L"Records live VM display straight to a standard .avi video (zero FFmpeg needed)!", false, g_app.avi_rec.IsRecording());
    top_btn(BTN_VNC_WEB, g_app.remote_srv.IsRunning() ? L"🌐 ON" : L"🌐 VNC", 68.0f,
            L"Built-In VNC (:5900) + Web Console (:6080)", L"Stream & control this VM from any VNC client or web browser on your LAN!", g_app.remote_srv.IsRunning());
    top_btn(BTN_LINKED_CLONE, L"🧬 Clone", 68.0f,
            L"Instant Linked Clone", L"Clones this VM using zero-space .nwdiff Copy-on-Write overlays!");

    // ---- Left Sidebar & Draggable Splitters ----
    D2D1_RECT_F side_r = D2D1::RectF(10, top_h + 10, sidebar_w, H - status_h - 10);
    g_app.left_split_rect  = D2D1::RectF(sidebar_w, top_h + 14, sidebar_w + 10.0f, H - status_h - 14);
    g_app.right_split_rect = D2D1::RectF(W - right_w - 10.0f, top_h + 14, W - right_w, H - status_h - 14);
    DrawPanel(side_r, 12.0f, D2D1::ColorF(0x131924, 1.0f), D2D1::ColorF(0x253042, 1.0f));
    auto draw_splitter = [&](const D2D1_RECT_F& sr, bool active) {
        bool hov = (g_app.mouse_x >= sr.left && g_app.mouse_x <= sr.right && g_app.mouse_y >= sr.top && g_app.mouse_y <= sr.bottom);
        if (hov || active) {
            ComPtr<ID2D1SolidColorBrush> sbr;
            g_app.d2d_ctx->CreateSolidColorBrush(D2D1::ColorF(0x58A6FF, active ? 0.9f : 0.45f), &sbr);
            float cx = (sr.left + sr.right) * 0.5f;
            g_app.d2d_ctx->DrawLine(D2D1::Point2F(cx, sr.top + 24), D2D1::Point2F(cx, sr.bottom - 24), sbr.Get(), 2.5f);
        }
    };
    draw_splitter(g_app.left_split_rect, g_app.dragging_left_split);
    draw_splitter(g_app.right_split_rect, g_app.dragging_right_split);

    float card_h = std::max(66.0f, 68.0f * std::min(sc, 1.35f));
    float host_h = std::max(132.0f, 138.0f * std::min(sc, 1.35f));
    DrawTextBox(L"VIRTUAL MACHINES", g_app.font_small.Get(), D2D1::RectF(side_r.left + 14, side_r.top + 12, side_r.right - 92 * std::min(sc, 1.25f), side_r.top + 32 * sc), D2D1::ColorF(0x7D8590, 1.0f));
    AddAndDrawButton({ D2D1::RectF(side_r.right - 88 * std::min(sc, 1.25f), side_r.top + 9, side_r.right - 12, side_r.top + 9 + 24 * std::min(sc, 1.25f)), L"+ New VM",
                       L"Beginner New VM Wizard", L"Creates & saves a new .nwvm profile (Alpine Linux, Docker Box, FreeDOS, or Windows 11).", BTN_NEW_VM, 0, true });

    g_app.vm_rects.clear();
    float vy = side_r.top + 38.0f * std::min(sc, 1.25f);
    for (int i = 0; i < (int)g_app.vms.size(); ++i) {
        if (vy + card_h > side_r.bottom - host_h - 16) break;
        D2D1_RECT_F card = D2D1::RectF(side_r.left + 10, vy, side_r.right - 10, vy + card_h);
        g_app.vm_rects.push_back(card);
        bool sel = (i == g_app.selected_vm);
        bool vm_on = g_app.vms[i]->machine && g_app.vms[i]->machine->GetTelemetry().running;
        DrawPanel(card, 9.0f,
            sel ? D2D1::ColorF(0x1A2940, 1.0f) : (g_app.hover_vm == i ? D2D1::ColorF(0x1A2230, 1.0f) : D2D1::ColorF(0x0F141E, 1.0f)),
            sel ? D2D1::ColorF(0x58A6FF, 1.0f) : D2D1::ColorF(0x232D3F, 1.0f), sel ? 1.4f : 1.0f);

        ComPtr<ID2D1SolidColorBrush> dot_br;
        g_app.d2d_ctx->CreateSolidColorBrush(vm_on ? D2D1::ColorF(0x3FB950, 1.0f) : D2D1::ColorF(0x484F58, 1.0f), &dot_br);
        g_app.d2d_ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(card.left + 16, card.top + 20 * std::min(sc, 1.2f)), 4.5f, 4.5f), dot_br.Get());
        float bdw = 58.0f * std::min(sc, 1.25f);
        DrawTextBox(g_app.vms[i]->name, g_app.font_bold.Get(), D2D1::RectF(card.left + 26, card.top + 9, card.right - bdw - 12, card.top + card_h * 0.54f), D2D1::ColorF(0xF0F6FC, 1.0f), DWRITE_TEXT_ALIGNMENT_LEADING, true);
        DrawPanel(D2D1::RectF(card.right - bdw - 8, card.top + 9, card.right - 8, card.top + 9 + 20 * std::min(sc, 1.25f)), 6.0f, D2D1::ColorF(0x1F6FEB, 0.22f), D2D1::ColorF(0x58A6FF, 0.5f));
        DrawTextBox(g_app.vms[i]->badge, g_app.font_small.Get(), D2D1::RectF(card.right - bdw - 8, card.top + 10, card.right - 8, card.top + 9 + 20 * std::min(sc, 1.25f)), D2D1::ColorF(0x79C0FF, 1.0f), DWRITE_TEXT_ALIGNMENT_CENTER, true);
        DrawTextBox(g_app.vms[i]->subtitle, g_app.font_small.Get(), D2D1::RectF(card.left + 26, card.top + card_h * 0.54f, card.right - 10, card.bottom - 5), D2D1::ColorF(0x8B949E, 1.0f), DWRITE_TEXT_ALIGNMENT_LEADING, true);
        vy += card_h + 8.0f;
    }

    // Host Hypervisor Engine Card
    D2D1_RECT_F host_card = D2D1::RectF(side_r.left + 10, side_r.bottom - host_h, side_r.right - 10, side_r.bottom - 10);
    DrawPanel(host_card, 10.0f, D2D1::ColorF(0x0E131C, 1.0f), g_app.ring0_ok ? D2D1::ColorF(0x238636, 0.8f) : D2D1::ColorF(0xD29922, 0.8f));
    g_app.info_zones.push_back({ host_card, L"Host Hypervisor Engine", L"Ring-0 Intel VT-x/EPT kernel driver (noware_hv.sys) runs bare-metal with Hyper-V Off, with WHPX fallback." });
    DrawTextBox(L"HYPERVISOR ENGINE", g_app.font_small.Get(), D2D1::RectF(host_card.left + 12, host_card.top + 10, host_card.right - 12, host_card.top + 26),
                g_app.ring0_ok ? D2D1::ColorF(0x3FB950, 1.0f) : D2D1::ColorF(0xE3B341, 1.0f));
    std::wstring hv_info = std::wstring(L"Ring-0 VT-x/EPT : ") + (g_app.ring0_ok ? L"ACTIVE\n" : L"Stopped\n")
                         + L"UEFI + vTPM 2.0 : Ready\n"
                         + L"nowared Daemon  : " + (g_app.wsl_status.nowared_running ? L"RUNNING\n" : L"Standby\n")
                         + L"Disks: VHD/X • VMDK • QCOW2 • VDI";
    DrawTextBox(hv_info, g_app.font_small.Get(), D2D1::RectF(host_card.left + 12, host_card.top + 30, host_card.right - 12, host_card.bottom - 36), D2D1::ColorF(0xC9D1D9, 1.0f));
    if (!g_app.ring0_ok) {
        AddAndDrawButton({ D2D1::RectF(host_card.left + 12, host_card.bottom - 34, host_card.right - 12, host_card.bottom - 8),
                           L"Start Ring-0 Driver", L"Start NoWareHV", L"Starts and enables auto-start for the bundled noware_hv.sys VT-x/EPT driver.", BTN_START_DRIVER, 0, true });
    }

    // ---- Center Workspace View Switcher Tabs ----
    float center_l = sidebar_w + 10.0f, center_r = W - right_w - 10.0f;
    float ty = top_h + 10.0f;
    struct TabDef { ViewTab t; int id; const wchar_t* lbl; const wchar_t* tip; };
    TabDef tabs[6] = {
        { ViewTab::Display,       BTN_TAB_DISPLAY,   L"🖥  Display",     L"Default GUI Boot view: full UEFI GOP & Direct3D 11 graphical display." },
        { ViewTab::SerialConsole, BTN_TAB_CONSOLE,   L">_  Console",    L"Dedicated live UEFI firmware & COM1 serial terminal with interactive input." },
        { ViewTab::Snapshots,     BTN_TAB_SNAPSHOTS, L"📸  Snapshots",  L"Capture & restore live RAM + vCPU Time-Travel snapshots." },
        { ViewTab::Disks,         BTN_TAB_DISKS,     L"💾  Disks",      L"Inspect MBR/GPT/APFS/DMG partitions, compact disks, or import .vmx/.vbox/.ova." },
        { ViewTab::Hardware,      BTN_TAB_HARDWARE,  L"🧩  Hardware",   L"Interactive motherboard diagram, vTPM 2.0, NAT Port Forwarding & Performance Advisor." },
        { ViewTab::WslDocker,     BTN_TAB_WSL,       L"🐳  Docker",     L"Manage WSL Reloaded, nowared daemon, distro.vhd, and Docker Engine." },
    };
    float tx = center_l;
    float tw = (center_r - center_l - 30.0f) / 6.0f;
    for (const auto& td : tabs) {
        bool active = (g_app.active_tab == td.t);
        AddAndDrawButton({ D2D1::RectF(tx, ty, tx + tw, ty + tab_h - 4), td.lbl, td.lbl, td.tip, td.id, 0, false, false, active });
        tx += tw + 6.0f;
    }

    // ---- Center Active Workspace Panel ----
    D2D1_RECT_F vp = D2D1::RectF(center_l, ty + tab_h + 2, center_r, H - status_h - 10);
    DrawPanel(vp, 12.0f, D2D1::ColorF(0x080B12, 1.0f), D2D1::ColorF(0x253042, 1.0f));
    switch (g_app.active_tab) {
        case ViewTab::Display:       RenderDisplayView(vp, cur, running); break;
        case ViewTab::SerialConsole: RenderSerialConsoleView(vp, cur, running); break;
        case ViewTab::Snapshots:     RenderSnapshotsView(vp, cur, running); break;
        case ViewTab::Disks:         RenderDisksView(vp); break;
        case ViewTab::Hardware:      RenderHardwareView(vp, cur); break;
        case ViewTab::WslDocker:     RenderWslView(vp); break;
    }

    // ---- Right Live Telemetry Inspector ----
    D2D1_RECT_F insp = D2D1::RectF(W - right_w, top_h + 10, W - 10, H - status_h - 10);
    DrawPanel(insp, 12.0f, D2D1::ColorF(0x131924, 1.0f), D2D1::ColorF(0x253042, 1.0f));
    float hdr_h = std::max(18.0f, 18.0f * sc);
    DrawTextBox(L"LIVE TELEMETRY & MEMORY", g_app.font_small.Get(), D2D1::RectF(insp.left + 14, insp.top + 10, insp.right - 14, insp.top + 10 + hdr_h), D2D1::ColorF(0x7D8590, 1.0f), DWRITE_TEXT_ALIGNMENT_LEADING, true);

    if (cur) {
        // ---- Interactive Guest Memory (RAM) Slider + Custom MB Input Card ----
        float py = insp.top + 14.0f + hdr_h;
        float rcard_h = std::max(84.0f, 84.0f * std::min(sc, 1.25f));
        D2D1_RECT_F rcard = D2D1::RectF(insp.left + 12, py, insp.right - 12, py + rcard_h);
        DrawPanel(rcard, 8.0f, D2D1::ColorF(0x0E131C, 1.0f), g_app.editing_ram ? D2D1::ColorF(0x58A6FF, 1.0f) : D2D1::ColorF(0x232D3F, 1.0f));

        float mb_box_w = std::max(88.0f, 86.0f * std::min(sc, 1.25f));
        float mb_box_h = std::max(22.0f, 22.0f * std::min(sc, 1.3f));
        wchar_t ram_hdr[64]{};
        swprintf_s(ram_hdr, L"RAM (%.2f GB)", (double)cur->config.memory_mb / 1024.0);
        DrawTextBox(ram_hdr, g_app.font_bold.Get(), D2D1::RectF(rcard.left + 10, rcard.top + 7, rcard.right - mb_box_w - 14, rcard.top + 7 + mb_box_h), D2D1::ColorF(0x79C0FF, 1.0f), DWRITE_TEXT_ALIGNMENT_LEADING, true);

        // Editable Custom MB Box (click to type custom MB value & press Enter!)
        g_app.ram_input_rect = D2D1::RectF(rcard.right - mb_box_w - 8, rcard.top + 6, rcard.right - 8, rcard.top + 6 + mb_box_h);
        DrawPanel(g_app.ram_input_rect, 5.0f,
                  g_app.editing_ram ? D2D1::ColorF(0x162235, 1.0f) : D2D1::ColorF(0x151C28, 1.0f),
                  g_app.editing_ram ? D2D1::ColorF(0x58A6FF, 1.0f) : D2D1::ColorF(0x313D52, 1.0f),
                  g_app.editing_ram ? 1.4f : 1.0f);
        std::wstring box_txt = g_app.editing_ram
            ? (g_app.ram_input_text + (((g_app.frame_counter / 25) % 2 == 0) ? L"|" : L""))
            : (std::to_wstring(cur->config.memory_mb) + L" MB");
        DrawTextBox(box_txt, g_app.font_mono.Get(),
                    D2D1::RectF(g_app.ram_input_rect.left + 3, g_app.ram_input_rect.top + 3, g_app.ram_input_rect.right - 3, g_app.ram_input_rect.bottom - 1),
                    g_app.editing_ram ? D2D1::ColorF(0xF0F6FC, 1.0f) : D2D1::ColorF(0xE6EDF3, 1.0f),
                    DWRITE_TEXT_ALIGNMENT_CENTER, true);
        g_app.info_zones.push_back({ g_app.ram_input_rect, L"Custom Memory (MB)", L"Click to type any custom RAM size (128 – 2816 MB), then press Enter to apply!" });

        // Draggable Slider Track + Glowing Thumb
        float sl_l = rcard.left + 12.0f, sl_r = rcard.right - 12.0f, sl_cy = rcard.top + mb_box_h + 24.0f;
        g_app.ram_slider_rect = D2D1::RectF(sl_l, sl_cy - 11.0f, sl_r, sl_cy + 11.0f);
        g_app.info_zones.push_back({ g_app.ram_slider_rect, L"Memory Slider (128 – 2816 MB)", L"Click or drag smoothly to adjust guest RAM in 64 MB steps, or click the MB box above for any exact custom value." });

        uint64_t clamped_ram = std::clamp<uint64_t>(cur->config.memory_mb, AppState::kMinRamMb, AppState::kMaxRamMb);
        float frac = (float)(clamped_ram - AppState::kMinRamMb) / (float)(AppState::kMaxRamMb - AppState::kMinRamMb);
        float thumb_x = sl_l + frac * (sl_r - sl_l);

        DrawPanel(D2D1::RectF(sl_l, sl_cy - 3.0f, sl_r, sl_cy + 3.0f), 3.0f, D2D1::ColorF(0x1E293B, 1.0f), D2D1::ColorF(0x313D52, 0.5f), 0.5f);
        if (thumb_x > sl_l + 2.0f) {
            DrawPanel(D2D1::RectF(sl_l, sl_cy - 3.0f, thumb_x, sl_cy + 3.0f), 3.0f, D2D1::ColorF(0x388BFD, 1.0f), D2D1::ColorF(0x58A6FF, 1.0f), 0.0f);
        }
        {
            ComPtr<ID2D1SolidColorBrush> br_ring, br_core;
            g_app.d2d_ctx->CreateSolidColorBrush(D2D1::ColorF(0x58A6FF, 1.0f), &br_ring);
            g_app.d2d_ctx->CreateSolidColorBrush(D2D1::ColorF(0xF0F6FC, 1.0f), &br_core);
            float rad = (g_app.dragging_ram_slider || g_app.hover_ram_slider) ? 8.0f : 6.8f;
            g_app.d2d_ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(thumb_x, sl_cy), rad, rad), br_ring.Get());
            g_app.d2d_ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(thumb_x, sl_cy), rad - 2.6f, rad - 2.6f), br_core.Get());
        }

        // Scale ticks under slider
        float tick_y = sl_cy + 11.0f;
        DrawTextBox(L"128M", g_app.font_small.Get(), D2D1::RectF(sl_l, tick_y, sl_l + 48 * sc, rcard.bottom - 1), D2D1::ColorF(0x6E7681, 1.0f), DWRITE_TEXT_ALIGNMENT_LEADING, true);
        DrawTextBox(L"1G",   g_app.font_small.Get(), D2D1::RectF(sl_l + (sl_r - sl_l) * 0.30f, tick_y, sl_l + (sl_r - sl_l) * 0.30f + 36 * sc, rcard.bottom - 1), D2D1::ColorF(0x6E7681, 1.0f), DWRITE_TEXT_ALIGNMENT_LEADING, true);
        DrawTextBox(L"2G",   g_app.font_small.Get(), D2D1::RectF(sl_l + (sl_r - sl_l) * 0.65f, tick_y, sl_l + (sl_r - sl_l) * 0.65f + 36 * sc, rcard.bottom - 1), D2D1::ColorF(0x6E7681, 1.0f), DWRITE_TEXT_ALIGNMENT_LEADING, true);
        DrawTextBox(L"2.75G",g_app.font_small.Get(), D2D1::RectF(sl_r - 52 * sc, tick_y, sl_r, rcard.bottom - 1), D2D1::ColorF(0x6E7681, 1.0f), DWRITE_TEXT_ALIGNMENT_TRAILING, true);

        // vCPUs + Quick Custom RAM button row
        float row2_y = rcard.bottom + 6.0f;
        float half_w = (insp.right - insp.left - 30.0f) * 0.5f;
        wchar_t cpu_lbl[64]{};
        swprintf_s(cpu_lbl, L"CPUs: %u ▾", cur->config.vcpus);
        AddAndDrawButton({ D2D1::RectF(insp.left + 12, row2_y, insp.left + 12 + half_w, row2_y + 28), cpu_lbl,
                           L"Guest vCPUs", L"Click to cycle 1 / 2 / 4 virtual CPU cores.", BTN_VCPU_CYCLE });
        AddAndDrawButton({ D2D1::RectF(insp.left + 18 + half_w, row2_y, insp.right - 12, row2_y + 28),
                           g_app.editing_ram ? L"✓ Apply MB" : L"✎ Custom MB",
                           L"Custom Guest Memory", L"Type any exact custom RAM size in megabytes (128 – 2816 MB).",
                           BTN_RAM_CUSTOM, 0, g_app.editing_ram });

        float sy = row2_y + 34.0f * std::min(sc, 1.25f);
        D2D1_RECT_F sbox = D2D1::RectF(insp.left + 12, sy, insp.right - 12, sy + 144.0f * std::min(sc, 1.35f));
        DrawPanel(sbox, 8.0f, D2D1::ColorF(0x0E131C, 1.0f), D2D1::ColorF(0x232D3F, 1.0f));
        wchar_t stats[640]{};
        std::wstring gpu_disp = running
            ? (Utf8ToW(tel.gpu_name) + (tel.gpu_adapter.empty() ? L"" : (L" [" + Utf8ToW(tel.gpu_adapter) + L"]")))
            : (cur->config.enable_3d ? L"3D Accel Ready (D3D11)" : L"2D Display (3D Off)");
        swprintf_s(stats,
            L"State     : %ls\n"
            L"Accel     : %ls\n"
            L"Display   : %ls\n"
            L"vCPUs     : %u/%u%ls\n"
            L"VM-Exits  : %llu\n"
            L"IO / MMIO : %llu / %llu\n"
            L"Snapshots : %zu tree node(s)",
            running ? (tel.paused ? L"Paused" : L"Running") : L"Powered Off",
            running ? Utf8ToW(tel.accel_name).c_str()
                    : (cur->config.enable_nested_virt ? L"Standby (Nested VT-x)" : L"Standby (VT-x Ready)"),
            gpu_disp.c_str(),
            running ? cur->machine->ActiveVcpuCount() : 0u, cur->config.vcpus,
            cur->config.enable_nested_virt ? L" (Nested VT-x)" : L" (SMP Ready)",
            (unsigned long long)tel.vm_exits_total,
            (unsigned long long)tel.io_exits, (unsigned long long)tel.mmio_exits,
            cur->snap_tree.nodes.size());
        DrawTextBox(stats, g_app.font_mono.Get(), D2D1::RectF(sbox.left + 10, sbox.top + 8, sbox.right - 10, sbox.bottom - 6), D2D1::ColorF(0xC9D1D9, 1.0f));

        // Sparkline
        float gy = sbox.bottom + 8.0f;
        D2D1_RECT_F graph = D2D1::RectF(insp.left + 12, gy, insp.right - 12, gy + std::max(78.0f, 78.0f * std::min(sc, 1.25f)));
        DrawPanel(graph, 8.0f, D2D1::ColorF(0x0A0E16, 1.0f), D2D1::ColorF(0x232D3F, 1.0f));
        DrawTextBox(L"LIVE CPU / VM-EXIT PULSE", g_app.font_small.Get(), D2D1::RectF(graph.left + 10, graph.top + 6, graph.right - 10, graph.top + 6 + hdr_h), D2D1::ColorF(0x58A6FF, 1.0f), DWRITE_TEXT_ALIGNMENT_LEADING, true);
        if (cur->exit_history.size() >= 2) {
            uint64_t max_v = 20;
            for (uint64_t v : cur->exit_history) max_v = std::max(max_v, v);
            ComPtr<ID2D1SolidColorBrush> lbr;
            g_app.d2d_ctx->CreateSolidColorBrush(D2D1::ColorF(0x3FB950, 1.0f), &lbr);
            float gw = graph.right - graph.left - 20.0f, gh = graph.bottom - graph.top - 30.0f;
            for (size_t i = 1; i < cur->exit_history.size(); ++i) {
                float x1 = graph.left + 10 + gw * (float)(i - 1) / 47.0f;
                float y1 = graph.bottom - 8 - gh * (float)cur->exit_history[i - 1] / (float)max_v;
                float x2 = graph.left + 10 + gw * (float)i / 47.0f;
                float y2 = graph.bottom - 8 - gh * (float)cur->exit_history[i] / (float)max_v;
                g_app.d2d_ctx->DrawLine(D2D1::Point2F(x1, y1), D2D1::Point2F(x2, y2), lbr.Get(), 2.0f);
            }
        }

        // Attached ISO & Disks
        float dy = graph.bottom + 10.0f;
        DrawTextBox(L"ATTACHED MEDIA", g_app.font_small.Get(), D2D1::RectF(insp.left + 14, dy, insp.right - 14, dy + 20), D2D1::ColorF(0x7D8590, 1.0f));
        dy += 22.0f;
        if (!cur->config.iso_path.empty()) {
            D2D1_RECT_F ir = D2D1::RectF(insp.left + 14, dy, insp.right - 14, dy + 42);
            DrawPanel(ir, 7.0f, D2D1::ColorF(0x161E2E, 1.0f), D2D1::ColorF(0xA371F7, 0.6f));
            size_t sl = cur->config.iso_path.find_last_of(L"\\/");
            std::wstring base = (sl == std::wstring::npos) ? cur->config.iso_path : cur->config.iso_path.substr(sl + 1);
            DrawTextBox(L"💿 " + base, g_app.font_bold.Get(), D2D1::RectF(ir.left + 8, ir.top + 4, ir.right - 8, ir.top + 22), D2D1::ColorF(0xF0F6FC, 1.0f));
            DrawTextBox(L"IDE ATAPI • UEFI Bootable", g_app.font_small.Get(), D2D1::RectF(ir.left + 8, ir.top + 22, ir.right - 8, ir.bottom - 4), D2D1::ColorF(0xD2A8FF, 1.0f));
            dy += 48.0f;
        }
        for (const auto& d : cur->config.disks) {
            if (dy + 44 > insp.bottom - 10) break;
            D2D1_RECT_F dr = D2D1::RectF(insp.left + 14, dy, insp.right - 14, dy + 42);
            DrawPanel(dr, 7.0f, D2D1::ColorF(0x0E131C, 1.0f), D2D1::ColorF(0x28354D, 1.0f));
            size_t sl = d.path.find_last_of(L"\\/");
            std::wstring base = (sl == std::wstring::npos) ? d.path : d.path.substr(sl + 1);
            DrawTextBox(base, g_app.font_bold.Get(), D2D1::RectF(dr.left + 10, dr.top + 4, dr.right - 8, dr.top + 22), D2D1::ColorF(0xF0F6FC, 1.0f));
            DrawTextBox(Utf8ToW(d.bus) + (d.use_cow_overlay ? L" • CoW Safe" : L" • Direct"), g_app.font_small.Get(),
                        D2D1::RectF(dr.left + 10, dr.top + 22, dr.right - 8, dr.bottom - 4), D2D1::ColorF(0x58A6FF, 1.0f));
            dy += 48.0f;
        }
    }

    // ---- Bottom Status Bar ----
    DrawTextBox(g_app.toast, g_app.font_small.Get(), D2D1::RectF(16, H - status_h + 5, W - 16, H - 4), D2D1::ColorF(0x8B949E, 1.0f));

    // ---- Modal Overlays & Tooltips ----
    DrawBeginnerGuideOverlay(W, H);
    DrawCommandPaletteOverlay(W, H);
    if (!g_app.show_guide && !g_app.show_palette) DrawTooltip(W, H);

    HRESULT hr = g_app.d2d_ctx->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) CreateRenderTarget();
    g_app.swapchain->Present(1, 0);
}

bool PickFile(const wchar_t* filter, std::wstring& out_path) {
    wchar_t file[MAX_PATH]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_app.hwnd;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (GetOpenFileNameW(&ofn)) { out_path = file; return true; }
    return false;
}

bool PickSaveFile(const wchar_t* filter, const wchar_t* def_ext, const wchar_t* def_name, std::wstring& out_path) {
    wchar_t file[MAX_PATH]{};
    if (def_name) wcsncpy_s(file, def_name, MAX_PATH - 1);
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_app.hwnd;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrDefExt = def_ext;
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
    if (GetSaveFileNameW(&ofn)) { out_path = file; return true; }
    return false;
}

bool PickFolder(const wchar_t* title, std::wstring& out_path) {
    BROWSEINFOW bi{};
    bi.hwndOwner = g_app.hwnd;
    bi.lpszTitle = title;
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE | BIF_USENEWUI;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    if (!pidl) return false;
    wchar_t buf[MAX_PATH]{};
    bool ok = (SHGetPathFromIDListW(pidl, buf) != FALSE);
    CoTaskMemFree(pidl);
    if (ok) out_path = buf;
    return ok;
}

void MinimizeToTray() {
    if (!g_app.tray_added) {
        g_app.tray_nid.cbSize = sizeof(g_app.tray_nid);
        g_app.tray_nid.hWnd = g_app.hwnd;
        g_app.tray_nid.uID = 1;
        g_app.tray_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
        g_app.tray_nid.uCallbackMessage = WM_NOWARE_TRAY;
        g_app.tray_nid.hIcon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_NOWARE_ICON));
        std::wstring tip = std::wstring(L"NoWare v") + NOWARE_VERSION_WSTR + L" — Click to restore Workstation";
        wcsncpy_s(g_app.tray_nid.szTip, tip.c_str(), _TRUNCATE);
        Shell_NotifyIconW(NIM_ADD, &g_app.tray_nid);
        g_app.tray_added = true;
    }
    ShowWindow(g_app.hwnd, SW_HIDE);
}

void RestoreFromTray() {
    ShowWindow(g_app.hwnd, SW_SHOW);
    SetForegroundWindow(g_app.hwnd);
}

void ApplyRamFromSliderX(float x) {
    if (g_app.selected_vm < 0 || g_app.selected_vm >= (int)g_app.vms.size()) return;
    ManagedVm* cur = g_app.vms[g_app.selected_vm].get();
    float w = g_app.ram_slider_rect.right - g_app.ram_slider_rect.left;
    if (w <= 1.0f) return;
    float t = std::clamp((x - g_app.ram_slider_rect.left) / w, 0.0f, 1.0f);
    uint64_t raw = AppState::kMinRamMb + (uint64_t)std::llround(t * (double)(AppState::kMaxRamMb - AppState::kMinRamMb));
    uint64_t snapped = ((raw + 32) / 64) * 64;
    cur->config.memory_mb = std::clamp<uint64_t>(snapped, AppState::kMinRamMb, AppState::kMaxRamMb);
    if (g_app.editing_ram) g_app.ram_input_text = std::to_wstring(cur->config.memory_mb);
}

void BeginRamEdit() {
    if (g_app.selected_vm < 0 || g_app.selected_vm >= (int)g_app.vms.size()) return;
    g_app.editing_ram = true;
    g_app.ram_input_text = std::to_wstring(g_app.vms[g_app.selected_vm]->config.memory_mb);
    g_app.toast = L"Type custom RAM in MB (128 – 2816), then press Enter to apply or Esc to cancel.";
}

void CommitRamEdit() {
    if (!g_app.editing_ram) return;
    g_app.editing_ram = false;
    if (g_app.selected_vm < 0 || g_app.selected_vm >= (int)g_app.vms.size()) return;
    ManagedVm* cur = g_app.vms[g_app.selected_vm].get();
    if (!g_app.ram_input_text.empty()) {
        uint64_t v = _wcstoui64(g_app.ram_input_text.c_str(), nullptr, 10);
        if (v > 0) {
            cur->config.memory_mb = std::clamp<uint64_t>(v, AppState::kMinRamMb, AppState::kMaxRamMb);
            bool running = cur->machine && cur->machine->GetTelemetry().running;
            g_app.toast = L"Custom Guest RAM set to " + std::to_wstring(cur->config.memory_mb) + L" MB"
                        + (running ? L" (applied on next Power On)" : L"!");
        }
    }
}

void HandleDroppedPath(const std::wstring& path);


// ---- Live Hardware Boot Test (v2.4.0) ------------------------------------
// Boots the selected VM's disk as bare-metal hardware would (strict profile
// by default), read-only + CoW overlay, watchdog + verdict toast + report.
// v2.5.0: GUI physical-disk picker + Bare Metal Boot button + USB test;
// CLI adds matrix/fault/golden/baseline/extract/CI on the same engine.
void RunLiveHardwareTestAsync(noware::VmConfig cfg, std::wstring target,
                              noware::livehw::HardwareProfile profile,
                              bool bare_metal = false) {
    using namespace noware::livehw;
    g_app.live_test_running = true;
    std::thread([cfg, target, profile, bare_metal]() mutable {
        auto finish = [](const std::wstring& msg) {
            std::lock_guard<std::mutex> lk(g_app.live_test_mtx);
            g_app.live_test_toast = msg;
            g_app.live_test_running = false;
        };
        LiveTestReport report;
        report.profile = profile;
        report.target_kind = IsPhysicalDrivePath(target) ? "physical-disk" : "image";
        if (IsPhysicalDrivePath(target)) {
            PhysicalDiskInfo info; std::string perr;
            if (ProbePhysicalDisk(ParsePhysicalDrivePath(target), &info, &perr)) {
                report.target_is_system_disk = info.is_system_disk || info.is_boot_disk;
                report.target_detail = info.model + " (" + info.bus + ")";
                if (report.target_is_system_disk)
                    report.warnings.push_back(
                        "SYSTEM/BOOT DISK selected: opened read-only + CoW overlay, never written");
            }
        }
        {
            int n = target.size();
            std::string t;
            for (int i = 0; i < n; ++i) t += (char)target[i];
            report.target = t;
        }
        cfg.disks.clear();
        noware::DiskAttachment da{};
        da.path = target;
        da.read_only = true;
        da.use_cow_overlay = true; // always; real disk is never written
        cfg.disks.push_back(da);
        AppliedProfile applied = ApplyProfile(cfg, profile, true);
        report.actual_devices = applied.actual_devices;
        report.profile_gaps = applied.gaps;
        report.memory_mb = cfg.memory_mb;
        report.vcpus = cfg.vcpus;
        report.overlay_mode = "ephemeral-ram";
        // v2.6.1 Secure Boot gate: strict/mirror/win11 enforce before the
        // VM starts (hash db/dbx empty store + WinVerifyTrust host trust).
        // A refused primary boot image never executes.
        if (cfg.enable_secure_boot && profile != HardwareProfile::LegacyBios) {
            report.secure_boot_mode = cfg.secure_boot_mode.empty()
                ? "enforce" : cfg.secure_boot_mode;
            std::string gerr;
            auto base = noware::blk::OpenDisk(target, true,
                                              noware::blk::DiskFormat::Auto, &gerr);
            std::unique_ptr<noware::blk::IBlockDevice> view;
            if (base)
                view = noware::blk::OpenCowOverlay(std::move(base), L"", 65536, &gerr);
            if (view) {
                noware::fwboot::SecureBootStore store;
                noware::fwboot::ParseSecureBootMode(report.secure_boot_mode,
                                                    &store.mode);
                auto gate = EvaluateEspSecureBoot(
                    *view, store,
                    [](const std::string& name,
                       const std::vector<uint8_t>& img) {
                        return noware::fwboot::HostTrustVerifyImageBytes(name, img);
                    });
                for (auto& d : gate.decisions)
                    report.secure_boot_decisions.push_back(
                        std::string(d.allowed ? "ALLOW " : "REFUSE ") + d.reason);
                if (!gate.evaluated)
                    report.secure_boot_decisions.push_back(gate.detail);
                if (gate.refused) {
                    report.verdict = Verdict::SecureBootViolation;
                    report.furthest_stage = BootStage::Firmware;
                    report.recommendations =
                        RecommendationsFor(report.verdict, report.errors);
                    wchar_t docs[MAX_PATH] = {};
                    std::wstring report_dir;
                    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_PERSONAL,
                                                   nullptr, 0, docs)))
                        report_dir = std::wstring(docs) + L"\\NoWare\\live-test";
                    else
                        report_dir = L"C:\\Users\\Administrator\\Documents\\NoWare\\live-test";
                    CreateDirectoryW(report_dir.substr(
                        0, report_dir.rfind(L'\\')).c_str(), nullptr);
                    CreateDirectoryW(report_dir.c_str(), nullptr);
                    std::string rd;
                    for (wchar_t ch : report_dir) rd += (ch < 128) ? (char)ch : '?';
                    WriteReportFiles(rd, report, nullptr);
                    finish(Utf8ToW(BareMetalVerdictText(report)) +
                           L" Report: Documents\\NoWare\\live-test\\");
                    return;
                }
            }
        }
        uint64_t writes_before = noware::blk::CowOverlayWriteCount();
        uint64_t bytes_before = noware::blk::CowOverlayWriteBytes();

        noware::vmm::VmMachine vm(cfg);
        std::mutex serial_mtx;
        std::string serial_pending;
        vm.SetSerialOutputCallback([&](char ch) {
            std::lock_guard<std::mutex> lk(serial_mtx);
            serial_pending.push_back(ch);
        });
        std::string err;
        if (!vm.Start(&err)) {
            finish(L"Live Hardware Boot Test could not start: " + Utf8ToW(err) +
                   L" (target opened read-only; nothing was written)");
            return;
        }
        BootClassifier classifier(20.0);
        auto t0 = std::chrono::steady_clock::now();
        bool timed_out = false;
        double elapsed = 0.0;
        const int kSeconds = 120;
        while (true) {
            Sleep(500);
            elapsed = std::chrono::duration<double>(
                          std::chrono::steady_clock::now() - t0).count();
            Observation obs;
            obs.t_seconds = elapsed;
            {
                std::lock_guard<std::mutex> lk(serial_mtx);
                obs.serial_chunk = serial_pending;
                serial_pending.clear();
            }
            noware::gpu::DisplaySurface surf{};
            if (vm.Display().Snapshot(surf, 0) && !surf.bgra_pixels.empty()) {
                obs.has_frame = true;
                obs.frame = AnalyzeFramebuffer(surf.bgra_pixels.data(),
                                               surf.width, surf.height);
            }
            auto tel = vm.GetTelemetry();
            obs.disk_reads = tel.disk_reads;
            obs.disk_writes = tel.disk_writes;
            obs.vm_exits = tel.vm_exits_total;
            classifier.Observe(obs);
            if (classifier.DefinitiveErrorSeen()) break;
            if (classifier.Stalled(elapsed) && elapsed > 25.0) break;
            if (elapsed >= kSeconds) { timed_out = true; break; }
        }
        wchar_t docs[MAX_PATH] = {};
        std::wstring report_dir;
        if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_PERSONAL, nullptr, 0, docs)))
            report_dir = std::wstring(docs) + L"\\NoWare\\live-test";
        else
            report_dir = L"C:\\Users\\Administrator\\Documents\\NoWare\\live-test";
        CreateDirectoryW((report_dir.substr(0, report_dir.rfind(L'\\'))).c_str(), nullptr);
        CreateDirectoryW(report_dir.c_str(), nullptr);
        {
            noware::gpu::DisplaySurface surf{};
            if (vm.Display().Snapshot(surf, 0) && !surf.bgra_pixels.empty()) {
                std::wstring shot = report_dir + L"\\live-test-verdict.bmp";
                std::string serr;
                if (noware::v13::SaveFramebufferScreenshotBmp(
                        shot, surf.bgra_pixels.data(), surf.width, surf.height,
                        false, &serr))
                    report.screenshots.push_back("live-test-verdict.bmp (in report dir)");
            }
        }
        vm.Stop();
        report.duration_seconds = elapsed;
        report.timeline = classifier.Timeline();
        report.errors = classifier.Errors();
        report.furthest_stage = classifier.FurthestStage();
        report.serial_tail = classifier.SerialTail();
        report.verdict = classifier.Finalize(timed_out, elapsed);
        report.overlay_writes = noware::blk::CowOverlayWriteCount() - writes_before;
        report.overlay_write_bytes = noware::blk::CowOverlayWriteBytes() - bytes_before;
        report.recommendations = RecommendationsFor(report.verdict, report.errors);
        {
            std::string rd;
            for (wchar_t ch : report_dir) rd += (ch < 128) ? (char)ch : '?';
            WriteReportFiles(rd, report, nullptr);
        }
        std::wstring msg = bare_metal
            ? Utf8ToW(BareMetalVerdictText(report)) + L" Report: Documents\\NoWare\\live-test\\"
            : L"Live Hardware Boot Test: " +
            Utf8ToW(VerdictDisplay(report.verdict)) + L" (stage: " +
            Utf8ToW(StageName(report.furthest_stage)) + L"). Real disk was NOT written. "
            L"Report + screenshot: Documents\\NoWare\\live-test\\";
        if (!report.errors.empty())
            msg += L" First error: " + Utf8ToW(report.errors[0].code + " " +
                                               report.errors[0].name);
        finish(msg);
    }).detach();
}

// ---- First-run wizard + update checker (v2.7.0) -------------------------
std::wstring ExeDirW() {
    wchar_t self[MAX_PATH]{};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring p = self;
    size_t sl = p.find_last_of(L"\\/");
    return sl != std::wstring::npos ? p.substr(0, sl) : L".";
}

void RunUpdateCheckAsync(bool only_if_available) {
    std::thread([only_if_available]() {
        auto u = noware::beginner::CheckForUpdates(NOWARE_VERSION_STR);
        if (only_if_available && !u.update_available) return;
        std::wstring msg = Utf8ToW(u.detail);
        UINT type = MB_ICONINFORMATION;
        if (u.update_available) {
            msg += L"\n\nOpen the download page now? (Nothing is "
                   L"downloaded or installed automatically.)";
            type = MB_YESNO | MB_ICONINFORMATION;
        } else if (!u.ok) {
            type = MB_ICONWARNING;
        }
        int r = MessageBoxW(g_app.hwnd, msg.c_str(),
                            L"NoWare update check", type);
        if (u.update_available && r == IDYES)
            ShellExecuteW(g_app.hwnd, L"open",
                          Utf8ToW(u.download_url).c_str(), nullptr,
                          nullptr, SW_SHOWNORMAL);
    }).detach();
}

// Plain-language first-run wizard: welcome -> Bare Metal Boot -> driver
// (optional, unsigned warning) -> context menus (optional, per-user) ->
// update opt-in. Skip/finish both mark completed: never re-nags.
void RunFirstRunWizard(bool force) {
    using namespace noware::beginner;
    std::string path = DefaultWizardStatePath();
    if (!force && !WizardShouldRun(path)) return;
    WizardState st;
    LoadWizardState(path, &st);
    auto& steps = WizardSteps();
    auto ask = [&](size_t i, UINT type) {
        std::wstring body = Utf8ToW(steps[i].body);
        if (i == 2) // driver step: live status first
            body = Utf8ToW(DriverStatusText(g_app.ring0_ok)) + L"\n\n" + body;
        std::wstring title = L"NoWare setup (" +
                             std::to_wstring(i + 1) + L"/" +
                             std::to_wstring(steps.size()) + L") - " +
                             Utf8ToW(steps[i].title);
        return MessageBoxW(g_app.hwnd, body.c_str(), title.c_str(), type);
    };
    bool skipped = false;
    if (ask(0, MB_OKCANCEL | MB_ICONINFORMATION) != IDOK) {
        skipped = true;
    } else {
        ask(1, MB_OK | MB_ICONINFORMATION);
        st.driver_offered = true;
        if (!g_app.ring0_ok &&
            ask(2, MB_YESNO | MB_ICONWARNING) == IDYES) {
            std::wstring script = ExeDirW() + L"\\driver\\install_driver.cmd";
            if (GetFileAttributesW(script.c_str()) !=
                INVALID_FILE_ATTRIBUTES) {
                // Driver service install needs admin: explicit UAC prompt
                // via runas; the script itself never changes signing
                // settings and warns about the unsigned driver.
                std::wstring args = L"/c \"" + script + L"\"";
                ShellExecuteW(g_app.hwnd, L"runas", L"cmd.exe",
                              args.c_str(), ExeDirW().c_str(),
                              SW_SHOWNORMAL);
            } else {
                MessageBoxW(g_app.hwnd,
                            L"driver\\install_driver.cmd was not found "
                            L"next to NoWare.exe. The driver always ships "
                            L"in the portable/installer driver folder.",
                            L"NoWare setup", MB_ICONWARNING);
            }
        }
        if (ask(3, MB_YESNO | MB_ICONQUESTION) == IDYES) {
            st.context_menu = true;
            std::wstring script = ExeDirW() + L"\\register_context_menu.cmd";
            std::wstring args = L"/c \"" + script + L"\"";
            ShellExecuteW(g_app.hwnd, L"open", L"cmd.exe", args.c_str(),
                          ExeDirW().c_str(), SW_HIDE);
        }
        st.update_opt_in =
            ask(4, MB_YESNO | MB_ICONQUESTION) == IDYES;
    }
    st.completed = true;
    st.skipped = skipped;
    st.completed_version = NOWARE_VERSION_STR;
    std::string err;
    SaveWizardState(path, st, &err);
    g_app.toast = skipped
        ? L"Setup skipped - reopen it any time with the 'First-run wizard' "
          L"button on the Hardware tab."
        : L"Setup done. Bare Metal Boot is on the Hardware tab; "
          L"'Check for updates' is next to it.";
}

void HandleButtonClick(int id, int tag = 0) {
    if (id != BTN_RAM_CUSTOM && g_app.editing_ram) CommitRamEdit();
    g_app.vm_input_focused = false;
    if (id == BTN_SCALE_DOWN)  { SetUiScale(g_app.ui.ui_scale - 0.10f); return; }
    if (id == BTN_SCALE_RESET) { SetUiScale(1.0f); return; }
    if (id == BTN_SCALE_UP)    { SetUiScale(g_app.ui.ui_scale + 0.10f); return; }
    if (id == BTN_GUIDE) { g_app.show_palette = false; g_app.show_guide = !g_app.show_guide; return; }
    if (id == BTN_CLOSE_GUIDE) { g_app.show_guide = false; return; }
    if (id == BTN_CMD_PALETTE) { g_app.show_guide = false; g_app.show_palette = !g_app.show_palette; return; }
    if (id == BTN_CLOSE_PALETTE) { g_app.show_palette = false; return; }
    g_app.show_palette = false;

    if (id == BTN_TAB_DISPLAY)   { g_app.active_tab = ViewTab::Display; return; }
    if (id == BTN_TAB_CONSOLE)   { g_app.active_tab = ViewTab::SerialConsole; return; }
    if (id == BTN_TAB_SNAPSHOTS) { g_app.active_tab = ViewTab::Snapshots; return; }
    if (id == BTN_TAB_DISKS)     { g_app.active_tab = ViewTab::Disks; return; }
    if (id == BTN_TAB_HARDWARE)  { g_app.active_tab = ViewTab::Hardware; return; }
    if (id == BTN_TAB_WSL)       { RefreshHostStatus(); g_app.active_tab = ViewTab::WslDocker; return; }

    if (id == BTN_START_DRIVER) {
        std::string drv_detail;
        if (!noware::accel::EnsureNowareDriverRunning(&drv_detail)) {
            // If non-elevated or service not installed, elevate install_driver.cmd --auto via UAC
            std::wstring script = ExeDirW() + L"\\driver\\install_driver.cmd";
            if (GetFileAttributesW(script.c_str()) != INVALID_FILE_ATTRIBUTES) {
                std::wstring args = L"/c \"" + script + L"\" --auto";
                ShellExecuteW(g_app.hwnd, L"runas", L"cmd.exe", args.c_str(), ExeDirW().c_str(), SW_SHOWNORMAL);
            } else {
                ShellExecuteW(g_app.hwnd, L"runas", L"sc.exe", L"start NoWareHV", nullptr, SW_HIDE);
            }
            Sleep(600);
        }
        RefreshHostStatus();
        if (g_app.ring0_ok) {
            g_app.toast = L"Ring-0 Intel VT-x/EPT Driver started (auto-start enabled)!";
        } else if (!drv_detail.empty()) {
            g_app.toast = Utf8ToW(drv_detail);
        } else {
            g_app.toast = L"Could not start NoWareHV — check UAC prompt or Secure Boot/test-signing.";
        }
        return;
    }

    if (g_app.selected_vm < 0 || g_app.selected_vm >= (int)g_app.vms.size()) return;
    ManagedVm* cur = g_app.vms[g_app.selected_vm].get();

    if (id == BTN_POWER_TOGGLE) {
        if (cur->machine && cur->machine->GetTelemetry().running) {
            cur->machine->Stop(); cur->machine.reset();
            g_app.cached_shared_handle = nullptr; g_app.guest_dxgi_bmp.Reset(); g_app.guest_cpu_bmp.Reset(); g_app.last_fb_gen = 0;
            g_app.toast = L"Powered off: " + cur->name;
        } else {
            // Automatically map & sync the driverless Shared Drive (FAT32 + WebDAV + macOS .dmg if macOS) on every Power On!
            SyncVmSharedBridge();
            uint32_t auto_shared_cnt = 0;
            SyncDriverlessShareDrive(cur, &auto_shared_cnt, nullptr);

            { std::lock_guard<std::mutex> lk(cur->serial_mtx); cur->serial_log.clear(); }
            cur->exit_history.clear(); cur->last_exits = 0; g_app.last_fb_gen = 0;
            cur->machine = std::make_unique<noware::vmm::VmMachine>(cur->config);
            cur->machine->SetSerialOutputCallback([cur](char ch) {
                if (g_app.serial_tcp.IsRunning()) g_app.serial_tcp.BroadcastTx(ch);
                std::lock_guard<std::mutex> lk(cur->serial_mtx);
                cur->serial_log.push_back(ch);
                if (cur->serial_log.size() > 8192) cur->serial_log.erase(0, 2048);
            });
            std::string err;
            if (!cur->machine->Start(&err)) { g_app.toast = L"Start failed: " + Utf8ToW(err); cur->machine.reset(); }
            else {
                g_app.active_tab = ViewTab::Display;
                g_app.toast = L"GUI Boot running: " + cur->name + L" • Auto-mapped Shared Drive (" + std::to_wstring(auto_shared_cnt) + L" files + :8088 WebDAV)!";
            }
        }
    } else if (id == BTN_PAUSE && cur->machine) {
        bool p = !cur->machine->GetTelemetry().paused;
        cur->machine->Pause(p);
        g_app.toast = p ? L"VM Paused" : L"VM Resumed";
    } else if (id == BTN_MOUNT_ISO) {
        std::wstring file;
        if (PickFile(L"ISO & macOS DMG Images (*.iso;*.dmg)\0*.iso;*.dmg\0All Files\0*.*\0", file)) {
            std::wstring low = file;
            std::transform(low.begin(), low.end(), low.begin(), ::towlower);
            if (low.ends_with(L".dmg")) {
                cur->config.firmware = noware::FirmwareMode::Uefi;
                cur->config.enable_usb_xhci = true;
                noware::DiskAttachment da{}; da.path = file; da.bus = "virtio-scsi"; da.lun = (int)cur->config.disks.size(); da.use_cow_overlay = true;
                cur->config.disks.push_back(da);
                noware::features::InspectDisk(file, g_app.inspection); g_app.has_inspection = true;
                std::string fst, berr;
                if (noware::v13::ListImageFiles(file, fst, g_app.browsed_files, &berr)) {
                    g_app.browsed_fs_type = fst; g_app.browsed_image_path = file;
                }
                g_app.toast = L"Mounted Apple macOS DMG (" + Utf8ToW(g_app.inspection.disk_info.subtype) + L", UEFI + CoW + Auto Share)!";
            } else {
                std::string os = noware::features::DetectOsFromIso(file, cur->config);
                g_app.toast = L"Smart Auto-Detect: " + Utf8ToW(os) + L" mounted!";
            }
        }
    } else if (id == BTN_ATTACH_DISK) {
        std::wstring file;
        if (PickFile(L"Virtual Disks & Mac DMG (*.vhd;*.vhdx;*.vmdk;*.qcow2;*.vdi;*.dmg;*.img;*.raw)\0*.vhd;*.vhdx;*.vmdk;*.qcow2;*.vdi;*.dmg;*.img;*.raw\0All Files\0*.*\0", file)) {
            std::string err;
            auto probe = noware::blk::OpenDisk(file, true, noware::blk::DiskFormat::Auto, &err);
            if (!probe) g_app.toast = L"Cannot open disk: " + Utf8ToW(err);
            else {
                noware::DiskAttachment da{}; da.path = file; da.bus = "virtio-scsi"; da.lun = (int)cur->config.disks.size(); da.use_cow_overlay = true;
                cur->config.disks.push_back(da);
                if (cur->machine && cur->machine->GetTelemetry().running) cur->machine->HotAttachDisk(da.lun, da.path, true, &err);
                noware::features::InspectDisk(file, g_app.inspection); g_app.has_inspection = true;
                g_app.toast = L"Attached " + Utf8ToW(noware::blk::FormatName(probe->Info().format)) + L" (" + Utf8ToW(probe->Info().subtype) + L", Safe CoW)";
            }
        }
    } else if (id == BTN_TOGGLE_FW) {
        cur->config.firmware = (cur->config.firmware == noware::FirmwareMode::Uefi) ? noware::FirmwareMode::BuiltInMonitor : noware::FirmwareMode::Uefi;
        g_app.toast = (cur->config.firmware == noware::FirmwareMode::Uefi) ? L"Boot mode: GUI Boot (Full 64-bit OVMF UEFI GOP)" : L"Boot mode: Instant 3D Sandbox";
    } else if (id == BTN_TOGGLE_GPU) {
        cur->config.gpu_mode = (cur->config.gpu_mode == noware::gpu::GpuMode::Svga3d) ? noware::gpu::GpuMode::VirtioGpu : noware::gpu::GpuMode::Svga3d;
        g_app.toast = (cur->config.gpu_mode == noware::gpu::GpuMode::Svga3d) ? L"GPU: SVGA3D (Direct3D 11)" : L"GPU: VirtIO-GPU (VirGL)";
    } else if (id == BTN_TOGGLE_CONSOLE) {
        g_app.show_serial_overlay = !g_app.show_serial_overlay;
        g_app.toast = g_app.show_serial_overlay ? L"Mini serial overlay enabled on Display tab" : L"Mini serial overlay hidden (use '>_ Console' tab for full view)";
    } else if (id == BTN_CONSOLE_CLEAR) {
        std::lock_guard<std::mutex> lk(cur->serial_mtx);
        cur->serial_log.clear();
        g_app.toast = L"Cleared serial console buffer";
    } else if (id == BTN_CONSOLE_ENTER) {
        if (cur->machine && cur->machine->GetTelemetry().running) {
            cur->machine->SendKey(0x1C); cur->machine->SendKey(0x9C);
            cur->machine->SendSerialInput("\r\n");
            g_app.toast = L"Sent Enter key to guest console";
        }
    } else if (id == BTN_CONSOLE_CTRLC) {
        if (cur->machine && cur->machine->GetTelemetry().running) {
            cur->machine->SendSerialInput(std::string(1, '\x03'));
            g_app.toast = L"Sent Ctrl+C (ETX) to guest COM1";
        }
    } else if (id == BTN_RAM_CUSTOM) {
        if (g_app.editing_ram) CommitRamEdit();
        else BeginRamEdit();
    } else if (id == BTN_RAM_CYCLE) {
        uint64_t m = cur->config.memory_mb;
        cur->config.memory_mb = (m < 512) ? 512 : (m < 1024 ? 1024 : (m < 2048 ? 2048 : (m < 2816 ? 2816 : 256)));
        g_app.toast = L"Guest RAM set to " + std::to_wstring(cur->config.memory_mb) + L" MB";
    } else if (id == BTN_VCPU_CYCLE) {
        uint32_t c = cur->config.vcpus;
        cur->config.vcpus = (c == 1) ? 2 : (c == 2 ? 4 : 1);
        g_app.toast = L"Guest vCPUs set to " + std::to_wstring(cur->config.vcpus);
    } else if (id == BTN_TOGGLE_TPM2) {
        cur->config.enable_tpm2 = !cur->config.enable_tpm2;
        g_app.toast = cur->config.enable_tpm2 ? L"vTPM 2.0 CRB enabled (Windows 11 ready)" : L"vTPM 2.0 disabled";
    } else if (id == BTN_TOGGLE_AUDIO) {
        cur->config.enable_audio = !cur->config.enable_audio;
        g_app.toast = cur->config.enable_audio ? L"VirtIO-SND Windows Audio enabled" : L"Audio muted";
    } else if (id == BTN_TOGGLE_USB) {
        cur->config.enable_usb_xhci = !cur->config.enable_usb_xhci;
        g_app.toast = cur->config.enable_usb_xhci ? L"USB 3.0 xHCI controller enabled" : L"USB 3.0 xHCI disabled";
    } else if (id == BTN_TOGGLE_NESTED) {
        cur->config.enable_nested_virt = !cur->config.enable_nested_virt;
        g_app.toast = cur->config.enable_nested_virt
            ? L"Nested Virtualization (VT-x/EPT) ENABLED (takes effect on next Power On)"
            : L"Nested Virtualization disabled";
    } else if (id == BTN_TOGGLE_3D) {
        cur->config.enable_3d = !cur->config.enable_3d;
        g_app.toast = cur->config.enable_3d
            ? L"Hardware 3D GPU Acceleration (Direct3D 11) ENABLED"
            : L"3D GPU Acceleration disabled (2D software display)";
    } else if (id == BTN_ADD_PORT_FWD) {
        noware::net::AddNatPortForward({ "tcp", 3000, "10.0.2.15", 3000, "Dev Server :3000", true });
        g_app.toast = L"Added NAT Port Forward: Host 127.0.0.1:3000 -> Guest 10.0.2.15:3000";
    } else if (id == BTN_TAKE_SNAPSHOT) {
        if (!cur->machine || !cur->machine->GetTelemetry().running) {
            g_app.toast = L"Power On the VM first to capture a live RAM + vCPU snapshot!";
            return;
        }
        int idx = (int)cur->snap_tree.nodes.size() + 1;
        std::wstring snap_dir = noware::features::GetNoWareDataRoot() + L"\\snapshots";
        CreateDirectoryW(snap_dir.c_str(), nullptr);
        std::wstring sp = snap_dir + L"\\" + cur->config.id + L"_snap" + std::to_wstring(idx) + L".nwsnap";
        uint64_t bytes = 0; std::string err;
        if (cur->machine->SaveSnapshot(sp, &bytes, &err)) {
            noware::parity::AddSnapshotNode(
                cur->snap_tree, "Snapshot #" + std::to_string(idx),
                "Captured live on " + CurrentTimestamp(),
                sp, cur->config.memory_mb * 1024ULL * 1024ULL, bytes);
            noware::parity::SaveSnapshotTree(cur->snap_tree);
            g_app.active_tab = ViewTab::Snapshots;
            g_app.toast = L"Captured branching snapshot (" + std::to_wstring(bytes / 1024) + L" KB sparse RAM + vCPU state)!";
        } else {
            g_app.toast = L"Snapshot failed: " + Utf8ToW(err);
        }
    } else if (id == BTN_RESTORE_SNAPSHOT) {
        if (!cur->machine || !cur->machine->GetTelemetry().running) {
            g_app.toast = L"Power On the VM first to revert to a live snapshot!";
            return;
        }
        if (tag >= 0 && tag < (int)cur->snap_tree.nodes.size()) {
            std::string err;
            if (cur->machine->RestoreSnapshot(cur->snap_tree.nodes[tag].file_path, &err)) {
                noware::parity::SetCurrentSnapshotNode(cur->snap_tree, cur->snap_tree.nodes[tag].id);
                noware::parity::SaveSnapshotTree(cur->snap_tree);
                g_app.toast = L"Reverted VM state to " + Utf8ToW(cur->snap_tree.nodes[tag].name) + L"!";
            } else {
                g_app.toast = L"Revert failed: " + Utf8ToW(err);
            }
        }
    } else if (id == BTN_DELETE_SNAPSHOT) {
        if (tag >= 0 && tag < (int)cur->snap_tree.nodes.size()) {
            std::string name = cur->snap_tree.nodes[tag].name;
            noware::parity::DeleteSnapshotNode(cur->snap_tree, cur->snap_tree.nodes[tag].id, true);
            noware::parity::SaveSnapshotTree(cur->snap_tree);
            g_app.toast = L"Deleted & consolidated snapshot: " + Utf8ToW(name);
        }
    } else if (id == BTN_AUTOPROTECT_TOGGLE) {
        cur->snap_tree.auto_protect.enabled = !cur->snap_tree.auto_protect.enabled;
        noware::parity::SaveSnapshotTree(cur->snap_tree);
        g_app.toast = cur->snap_tree.auto_protect.enabled
            ? L"AutoProtect ENABLED (rolling checkpoint every 30 min, max 5 snapshots)"
            : L"AutoProtect disabled";
    } else if (id == BTN_ACPI_SHUTDOWN) {
        if (cur->machine && cur->machine->GetTelemetry().running) {
            cur->machine->SendAcpiPowerButton();
            g_app.toast = L"Sent ACPI Power Button (PIIX4 SCI IRQ 9) graceful shutdown signal!";
        } else g_app.toast = L"VM is powered off.";
    } else if (id == BTN_RESET_VM) {
        if (cur->machine && cur->machine->GetTelemetry().running) {
            std::string err;
            if (cur->machine->Reset(&err)) g_app.toast = L"Cold reset completed: " + cur->name;
            else g_app.toast = L"Reset failed: " + Utf8ToW(err);
        } else g_app.toast = L"Power On the VM first to reset.";
    } else if (id == BTN_SUSPEND_VM) {
        if (cur->machine && cur->machine->GetTelemetry().running) {
            std::wstring snap_dir = noware::features::GetNoWareDataRoot() + L"\\snapshots";
            CreateDirectoryW(snap_dir.c_str(), nullptr);
            std::wstring sp = snap_dir + L"\\" + cur->config.id + L"_suspended.nwmem";
            std::string err;
            if (cur->machine->SuspendToDisk(sp, nullptr, &err)) {
                cur->machine.reset();
                g_app.cached_shared_handle = nullptr; g_app.guest_dxgi_bmp.Reset(); g_app.guest_cpu_bmp.Reset(); g_app.last_fb_gen = 0;
                g_app.toast = L"Suspended VM to disk: " + sp;
            } else g_app.toast = L"Suspend failed: " + Utf8ToW(err);
        } else g_app.toast = L"Power On the VM first to suspend to disk (.nwmem).";
    } else if (id == BTN_CTRL_ALT_DEL) {
        if (cur->machine && cur->machine->GetTelemetry().running) {
            cur->machine->SendCtrlAltDel();
            g_app.toast = L"Sent hardware Ctrl+Alt+Del (PS/2 0x1D + 0x38 + E0 0x53) to guest!";
        } else g_app.toast = L"Power On the VM first to send Ctrl+Alt+Del.";
    } else if (id == BTN_FULL_CLONE) {
        noware::VmConfig cloneCfg{}; std::string err;
        std::wstring cloneDir = noware::features::GetNoWareDataRoot() + L"\\vms\\clones";
        if (noware::parity::CreateFullCloneVm(cur->config, cur->name + L" (Full Clone)", cloneDir, cloneCfg, &err)) {
            auto vm = std::make_unique<ManagedVm>();
            vm->name = cloneCfg.name; vm->badge = L"FULL"; vm->config = cloneCfg;
            vm->subtitle = L"Independent Full Clone";
            vm->tip = L"Standalone Full Clone with independent copies of all virtual disks.";
            noware::parity::LoadSnapshotTree(vm->config.id, vm->snap_tree);
            g_app.vms.push_back(std::move(vm));
            g_app.selected_vm = (int)g_app.vms.size() - 1;
            g_app.toast = L"Created independent Full Clone: " + cloneCfg.name;
        } else g_app.toast = L"Full clone failed: " + Utf8ToW(err);
    } else if (id == BTN_EXPORT_VMX) {
        std::wstring outVmx;
        if (PickSaveFile(L"VMware Workstation Config (*.vmx)\0*.vmx\0", L"vmx", (cur->config.id + L".vmx").c_str(), outVmx)) {
            std::string err;
            if (noware::parity::ExportVmToVmx(cur->config, outVmx, &err))
                g_app.toast = L"Exported VMware Workstation 17.x config -> " + outVmx;
            else g_app.toast = L"Export .vmx failed: " + Utf8ToW(err);
        }
    } else if (id == BTN_ENCRYPT_VM) {
        std::wstring inFile;
        if (PickFile(L"NoWare VM / Snapshot / Encrypted (*.nwvm;*.nwsnap;*.nwenc;*.vhd;*.img)\0*.nwvm;*.nwsnap;*.nwenc;*.vhd;*.img\0All Files\0*.*\0", inFile)) {
            bool is_enc = noware::parity::IsEncryptedNowareFile(inFile);
            std::wstring outFile;
            if (is_enc) {
                if (PickSaveFile(L"Decrypted Output (*.*)\0*.*\0", L"nwvm", L"decrypted_vm.nwvm", outFile)) {
                    std::string err;
                    if (noware::parity::DecryptFileAes256Gcm(inFile, outFile, "noware-vault-v2", &err))
                        g_app.toast = L"Unlocked (AES-256-GCM decrypted) -> " + outFile;
                    else g_app.toast = L"Decrypt failed: " + Utf8ToW(err);
                }
            } else {
                if (PickSaveFile(L"Encrypted NoWare File (*.nwenc)\0*.nwenc\0", L"nwenc", L"encrypted_vm.nwenc", outFile)) {
                    std::string err;
                    if (noware::parity::EncryptFileAes256Gcm(inFile, outFile, "noware-vault-v2", &err))
                        g_app.toast = L"Encrypted with AES-256-GCM + PBKDF2-SHA256 (100k iters) -> " + outFile;
                    else g_app.toast = L"Encrypt failed: " + Utf8ToW(err);
                }
            }
        }
    } else if (id == BTN_EXPAND_DISK) {
        std::wstring file;
        if (PickFile(L"VHDX / VDI / Fixed VHD / RAW Disks (*.vhdx;*.vdi;*.vhd;*.raw;*.img)\0*.vhdx;*.vdi;*.vhd;*.raw;*.img\0", file)) {
            noware::features::DiskInspection ins{}; std::string err;
            if (noware::features::InspectDisk(file, ins, &err)) {
                uint64_t new_mb = (ins.disk_info.virtual_size / (1024ULL * 1024ULL)) + 64ULL;
                if (noware::parity::ExpandVirtualDisk(file, new_mb, &err)) {
                    noware::features::InspectDisk(file, g_app.inspection);
                    g_app.has_inspection = true;
                    g_app.toast = L"Expanded virtual disk capacity to " + std::to_wstring(new_mb) + L" MB!";
                } else g_app.toast = L"Expand failed: " + Utf8ToW(err);
            } else g_app.toast = L"Expand inspect failed: " + Utf8ToW(err);
        }
    } else if (id == BTN_EXPORT_VBOX) {
        std::wstring outVbox;
        if (PickSaveFile(L"Oracle VirtualBox Config (*.vbox)\0*.vbox\0", L"vbox", (cur->config.id + L".vbox").c_str(), outVbox)) {
            std::string err;
            if (noware::vbox::ExportVmToVbox(cur->config, outVbox, g_app.clip_mode, g_app.dnd_mode, &err))
                g_app.toast = L"Exported VirtualBox 7.x config (.vbox v1.19) -> " + outVbox;
            else g_app.toast = L"Export .vbox failed: " + Utf8ToW(err);
        }
    } else if (id == BTN_CLIP_MODE_CYCLE) {
        int next = ((int)g_app.clip_mode + 1) % 4;
        g_app.clip_mode = (noware::vbox::ShareMode)next;
        g_app.dnd_mode  = g_app.clip_mode;
        noware::vbox::SetGuestProperty(cur->config.id, "/VirtualBox/HostInfo/ClipboardMode", noware::vbox::ShareModeName(g_app.clip_mode));
        noware::vbox::SetGuestProperty(cur->config.id, "/VirtualBox/HostInfo/DragAndDropMode", noware::vbox::ShareModeName(g_app.dnd_mode));
        SyncVmSharedBridge();
        g_app.toast = L"Clipboard & Drag-and-Drop Mode: " + Utf8ToW(noware::vbox::ShareModeName(g_app.clip_mode));
    } else if (id == BTN_AGENT_MCP_TOGGLE) {
        auto ap = noware::hc::LoadAgentPolicy(cur->config.id);
        if (ap.enabled) {
            noware::hc::RevokeAgentAccess(cur->config.id);
            g_app.toast = L"VMPal AI Agent MCP access REVOKED immediately for " + cur->name;
        } else {
            ap.enabled = true;
            noware::hc::SaveAgentPolicy(ap);
            g_app.toast = L"VMPal AI Agent MCP access ENABLED (sandboxed via noware-mcp.exe) for " + cur->name;
        }
    } else if (id == BTN_HEAT_CYCLE) {
        auto hp = noware::hc::LoadHeatPolicy(cur->config.id);
        hp.ssd_priority = (hp.ssd_priority == 0) ? 4 : (hp.ssd_priority < 8 ? 8 : (hp.ssd_priority < 11 ? 11 : 0));
        hp.active_tier = noware::hc::ComputeHeatTier(hp.ssd_priority, hp.heat_score);
        noware::hc::SaveHeatPolicy(hp);
        g_app.toast = L"Scale HEAT SSD Priority -> P" + std::to_wstring(hp.ssd_priority) + L"/11 (" + Utf8ToW(hp.active_tier) + L")";
    } else if (id == BTN_HA_TOGGLE) {
        auto ha = noware::hc::LoadHaPolicy(cur->config.id);
        ha.enabled = !ha.enabled;
        noware::hc::SaveHaPolicy(ha);
        auto hud = noware::hc::QueryHyperCoreHud();
        g_app.toast = std::wstring(ha.enabled ? L"Scale HA Watchdog ON" : L"Scale HA Watchdog OFF")
                    + L" • Cluster Health: " + std::to_wstring(hud.health_score) + L"% (" + Utf8ToW(hud.health_status) + L")";
    } else if (id == BTN_DR_REPLICATE) {
        noware::hc::ReplicationReport rep{}; std::string err;
        std::wstring drRoot = noware::features::GetNoWareDataRoot() + L"\\dr_replicas";
        if (noware::hc::ReplicateVmToTarget(cur->config, drRoot, rep, &err)) {
            g_app.toast = L"Scale DR Replica VERIFIED (" + std::to_wstring(rep.files_replicated) + L" files, SHA-256 OK) -> " + rep.replica_dir;
        } else g_app.toast = L"DR Replication failed: " + Utf8ToW(err);
    } else if (id == BTN_ISOLATE_VM) {
        wchar_t selfExe[MAX_PATH]{};
        GetModuleFileNameW(nullptr, selfExe, MAX_PATH);
        std::wstring args = L"--isolated \"" + cur->config.id + L"\"";
        ShellExecuteW(g_app.hwnd, L"open", selfExe, args.c_str(), nullptr, SW_SHOWNORMAL);
        g_app.toast = L"Launched VMPal Isolated VM Process for " + cur->name + L"!";
    } else if (id == BTN_VNET_SELECT) {
        if (tag >= 0 && tag < (int)g_app.vnets.size()) {
            g_app.selected_vnet = tag;
            g_app.toast = L"Active Virtual Switch: " + Utf8ToW(g_app.vnets[tag].name + " (" + g_app.vnets[tag].subnet + ")");
        }
    } else if (id == BTN_VNET_SHAPER) {
        if (g_app.selected_vnet >= 0 && g_app.selected_vnet < (int)g_app.vnets.size()) {
            g_app.shaper_idx = (g_app.shaper_idx + 1) % 4;
            g_app.vnets[g_app.selected_vnet].shaper = noware::parity::GetTrafficShaperPreset(g_app.shaper_idx);
            noware::parity::SaveVirtualNetworks(g_app.vnets);
            g_app.toast = L"Traffic Shaper on " + Utf8ToW(g_app.vnets[g_app.selected_vnet].name + ": " + g_app.vnets[g_app.selected_vnet].shaper.preset_name);
        }
    } else if (id == BTN_INSPECT_DISK) {
        std::wstring file;
        if (PickFile(L"Virtual Disks & Mac DMG (*.vhd;*.vhdx;*.vmdk;*.qcow2;*.vdi;*.dmg;*.iso;*.img;*.raw)\0*.vhd;*.vhdx;*.vmdk;*.qcow2;*.vdi;*.dmg;*.iso;*.img;*.raw\0All Files\0*.*\0", file)) {
            std::string err;
            if (noware::features::InspectDisk(file, g_app.inspection, &err)) {
                g_app.has_inspection = true;
                g_app.active_tab = ViewTab::Disks;
                g_app.toast = L"Inspected disk: " + Utf8ToW(g_app.inspection.table_type);
            } else g_app.toast = L"Inspect failed: " + Utf8ToW(err);
        }
    } else if (id == BTN_COMPACT_DISK) {
        std::wstring file;
        if (PickFile(L"Sparse Disks (*.vhd;*.vhdx;*.vmdk;*.qcow2;*.vdi)\0*.vhd;*.vhdx;*.vmdk;*.qcow2;*.vdi\0", file)) {
            uint64_t saved = 0; std::string err;
            if (noware::features::CompactDisk(file, &saved, &err)) {
                g_app.toast = L"Compacted disk — reclaimed " + std::to_wstring(saved / (1024 * 1024)) + L" MB!";
            } else g_app.toast = L"Compact note: " + Utf8ToW(err);
        }
    } else if (id == BTN_IMPORT_VMX || id == BTN_IMPORT_VBOX) {
        std::wstring file;
        const wchar_t* flt = (id == BTN_IMPORT_VMX) ? L"VMware VM (*.vmx)\0*.vmx\0" : L"VirtualBox VM (*.vbox)\0*.vbox\0";
        if (PickFile(flt, file)) {
            noware::VmConfig imported{}; std::string err;
            bool ok = (id == BTN_IMPORT_VMX) ? noware::features::ImportVmxFile(file, imported, &err)
                                             : noware::features::ImportVboxFile(file, imported, &err);
            if (ok) {
                auto vm = std::make_unique<ManagedVm>();
                vm->name = imported.name;
                vm->badge = (id == BTN_IMPORT_VMX) ? L"VMX" : L"VBOX";
                vm->subtitle = std::to_wstring(imported.memory_mb) + L" MB • " + std::to_wstring(imported.disks.size()) + L" disks";
                vm->tip = L"Imported directly into NoWare with safe Copy-on-Write disk protection.";
                vm->config = imported;
                g_app.vms.push_back(std::move(vm));
                g_app.selected_vm = (int)g_app.vms.size() - 1;
                g_app.toast = L"Imported VM: " + imported.name;
            } else g_app.toast = L"Import failed: " + Utf8ToW(err);
        }
    } else if (id == BTN_WSL_START_DAEMON) {
        std::wstring daemon_exe = ExeDirW() + L"\\nowared.exe";
        ShellExecuteW(g_app.hwnd, L"open", daemon_exe.c_str(), nullptr, ExeDirW().c_str(), SW_SHOWMINNOACTIVE);
        Sleep(400); RefreshHostStatus();
        g_app.toast = g_app.wsl_status.nowared_running ? L"nowared.exe daemon running — WSLReloaded is now backed by NoWare!" : L"Launched nowared.exe";
    } else if (id == BTN_WSL_LAUNCH_DOCKER) {
        ShellExecuteW(g_app.hwnd, L"open", L"C:\\Program Files\\VMware-WSL\\vmware-wsl.exe", L"--docker", nullptr, SW_SHOWNORMAL);
        g_app.toast = L"Launched WSL Reloaded Docker Engine (NoWare backend)!";
    } else if (id == BTN_WSL_OPEN_GUI) {
        ShellExecuteW(g_app.hwnd, L"open", L"C:\\Program Files\\VMware-WSL\\vmware-wsl-gui.exe", nullptr, nullptr, SW_SHOWNORMAL);
        g_app.toast = L"Opened WSL Reloaded GUI!";
    } else if (id == BTN_WSL_INSPECT_DISTRO) {
        std::string err;
        if (noware::features::InspectDisk(L"C:\\Program Files\\VMware-WSL\\distro.vhd", g_app.inspection, &err)) {
            g_app.has_inspection = true; g_app.active_tab = ViewTab::Disks;
            g_app.toast = L"Inspected WSLReloaded distro.vhd (" + Utf8ToW(g_app.inspection.table_type) + L")";
        }
    } else if (id == BTN_WSL_REGISTER_DOCKER) {
        std::wstring script = ExeDirW() + L"\\register_docker_replacement.cmd";
        std::wstring args = L"/c \"" + script + L"\"";
        ShellExecuteW(g_app.hwnd, L"open", L"cmd.exe", args.c_str(), ExeDirW().c_str(), SW_HIDE);
        Sleep(400);
        RefreshHostStatus();
        g_app.toast = L"Registered NoWare as Windows Docker Engine Replacement (DOCKER_HOST + context 'noware' + docker-compose.yml)!";
    } else if (id == BTN_SF_ADD_FOLDER) {
        std::wstring folder;
        if (PickFolder(L"Select a Host Folder to Link as a Live Shared Folder", folder)) {
            size_t sl = folder.find_last_of(L"\\/");
            std::wstring wname = (sl != std::wstring::npos && sl + 1 < folder.size()) ? folder.substr(sl + 1) : L"SharedFolder";
            int n = WideCharToMultiByte(CP_UTF8, 0, wname.c_str(), -1, nullptr, 0, nullptr, nullptr);
            std::string name8(n > 1 ? n - 1 : 0, '\0');
            if (n > 1) WideCharToMultiByte(CP_UTF8, 0, wname.c_str(), -1, name8.data(), n - 1, nullptr, nullptr);
            if (name8.empty()) name8 = "SharedFolder";
            noware::vbox::SharedFolderEntry sf{};
            sf.name = name8; sf.host_path = folder; sf.auto_mount = true; sf.read_only = false;
            noware::vbox::AddSharedFolder(cur->config.id, sf);
            SyncVmSharedBridge();
            g_app.toast = L"Linked live Shared Folder '" + wname + L"' (R/W, WebDAV http://10.0.2.2:8088 + Sync Drv ready)!";
        }
    } else if (id == BTN_SF_TOGGLE_DROP_MODE) {
        g_app.ui.drop_folder_links = !g_app.ui.drop_folder_links;
        noware::share::SaveUiSettings(g_app.ui);
        g_app.toast = g_app.ui.drop_folder_links
            ? L"Folder Drag-and-Drop Mode: LINK IN-PLACE (zero duplicate disk usage!)"
            : L"Folder Drag-and-Drop Mode: COPY INTO VM SHARE (isolated copy)";
    } else if (id == BTN_SF_TOGGLE_RO) {
        if (tag >= 0 && tag < (int)g_app.linked_folders.size()) {
            auto sf = g_app.linked_folders[tag];
            sf.read_only = !sf.read_only;
            noware::vbox::AddSharedFolder(cur->config.id, sf);
            SyncVmSharedBridge();
            g_app.toast = L"Shared Folder '" + Utf8ToW(sf.name) + L"' -> " + (sf.read_only ? L"Read-Only (RO)" : L"Read-Write (R/W)");
        }
    } else if (id == BTN_SF_REMOVE) {
        if (tag >= 0 && tag < (int)g_app.linked_folders.size()) {
            std::string nm = g_app.linked_folders[tag].name;
            noware::vbox::RemoveSharedFolder(cur->config.id, nm);
            SyncVmSharedBridge();
            g_app.toast = L"Unlinked Shared Folder '" + Utf8ToW(nm) + L"' (host files untouched).";
        }
    } else if (id == BTN_SF_SYNC_DRIVE) {
        uint32_t fcnt = 0; std::string serr;
        if (SyncDriverlessShareDrive(cur, &fcnt, &serr)) {
            g_app.toast = L"Auto-mapped Shared Drive synced (" + std::to_wstring(fcnt) + L" files + Win/macOS/Linux mount scripts + Guest Agent)!";
        } else {
            g_app.toast = L"Share Drive sync failed: " + Utf8ToW(serr);
        }
    } else if (id == BTN_LIVE_TEST_PROFILE) {
        auto profiles = noware::livehw::AllProfiles();
        g_app.live_profile_idx = (g_app.live_profile_idx + 1) % (int)profiles.size();
        auto prof = profiles[g_app.live_profile_idx];
        g_app.toast = L"Live-test profile: " + Utf8ToW(noware::livehw::ProfileDisplayName(prof)) +
                      L" \u2014 " + Utf8ToW(noware::livehw::SpecFor(prof).plain_language);
    } else if (id == BTN_LIVE_TEST_RUN) {
        if (g_app.live_test_running) {
            g_app.toast = L"Live Hardware Boot Test is already running (watchdog up to 120 s)\u2026";
        } else if (cur->machine && cur->machine->GetTelemetry().running) {
            g_app.toast = L"Power off this VM first, then run the Live Hardware Boot Test on its disk.";
        } else {
            std::wstring target;
            if (g_app.live_disk_sel >= 0 &&
                g_app.live_disk_sel < (int)g_app.live_disks.size())
                target = g_app.live_disks[g_app.live_disk_sel].path;
            else if (!cur->config.disks.empty()) target = cur->config.disks[0].path;
            else if (!cur->config.iso_path.empty()) target = cur->config.iso_path;
            if (target.empty()) {
                g_app.toast = L"Attach a disk or mount an ISO first \u2014 the Live Hardware Boot Test boots that target like a real PC (read-only, real disk never written). For a physical disk: noware-cli list-disks + live-test --disk.";
            } else {
                auto profiles = noware::livehw::AllProfiles();
                auto prof = profiles[g_app.live_profile_idx % (int)profiles.size()];
                g_app.toast = L"Live Hardware Boot Test started (" +
                    Utf8ToW(noware::livehw::ProfileDisplayName(prof)) +
                    L"): booting like a real PC, real disk read-only + throwaway overlay, watchdog catching errors\u2026";
                RunLiveHardwareTestAsync(cur->config, target, prof);
            }
        }
    } else if (id == BTN_LIVE_DISK_PICK) {
        std::string err;
        auto disks = noware::livehw::EnumeratePhysicalDisks(&err);
        if (disks.empty()) {
            g_app.live_disks.clear(); g_app.live_disk_sel = -1;
            g_app.toast = L"No physical disks enumerated" +
                (err.empty() ? std::wstring(L" - try running NoWare as Administrator.")
                             : L": " + Utf8ToW(err) + L" (try Administrator)");
        } else {
            g_app.live_disks = disks;
            // cycle: VM target -> disk0 -> disk1 -> ... -> VM target
            g_app.live_disk_sel++;
            if (g_app.live_disk_sel >= (int)g_app.live_disks.size()) g_app.live_disk_sel = -1;
            if (g_app.live_disk_sel < 0) {
                g_app.toast = L"Live-test target: this VM's disk/ISO again.";
            } else {
                const auto& d = g_app.live_disks[g_app.live_disk_sel];
                g_app.toast = L"Live-test target: PhysicalDrive" + std::to_wstring(d.number) +
                    L" " + Utf8ToW(d.model) + L" (" + Utf8ToW(d.bus) + L")" +
                    ((d.is_system_disk || d.is_boot_disk)
                         ? L" \u26A0 SYSTEM/BOOT DISK - still read-only + overlay, never written."
                         : L" - read-only + overlay, never written.");
            }
        }
    } else if (id == BTN_BARE_METAL_BOOT || id == BTN_LIVE_USB_TEST) {
        if (g_app.live_test_running) {
            g_app.toast = L"Bare Metal Boot is already running (watchdog up to 120 s)\u2026";
        } else if (cur->machine && cur->machine->GetTelemetry().running) {
            g_app.toast = L"Power off this VM first, then Bare Metal Boot its disk.";
        } else {
            std::wstring target;
            if (id == BTN_LIVE_USB_TEST) {
                std::string err;
                auto disks = noware::livehw::EnumeratePhysicalDisks(&err);
                for (auto& d : disks)
                    if (d.removable || d.bus == "USB") { target = d.path; break; }
                if (target.empty()) {
                    g_app.toast = L"No removable/USB disk found - plug in the USB stick "
                                  L"(enumeration may need Administrator), or pick a disk with the picker.";
                }
            } else if (g_app.live_disk_sel >= 0 &&
                       g_app.live_disk_sel < (int)g_app.live_disks.size()) {
                target = g_app.live_disks[g_app.live_disk_sel].path;
            } else if (!cur->config.disks.empty()) target = cur->config.disks[0].path;
            else if (!cur->config.iso_path.empty()) target = cur->config.iso_path;
            if (!target.empty()) {
                g_app.live_profile_idx = 1; // strict preselected
                g_app.toast = L"\U0001F5A5 Bare Metal Boot: booting like a real PC (strict, "
                              L"read-only + overlay, real disk never written)\u2026";
                RunLiveHardwareTestAsync(cur->config, target,
                                         noware::livehw::HardwareProfile::StrictBareMetal,
                                         true);
            } else if (id == BTN_BARE_METAL_BOOT) {
                g_app.toast = L"Attach a disk, mount an ISO, or pick a physical disk first - "
                              L"then Bare Metal Boot it like a real PC.";
            }
        }
    } else if (id == BTN_UPDATE_CHECK) {
        g_app.toast = L"Checking GitLab for a newer NoWare release...";
        RunUpdateCheckAsync(false);
    } else if (id == BTN_FIRST_RUN_WIZARD) {
        RunFirstRunWizard(true);
    } else if (id == BTN_SF_PACK_DMG) {
        std::wstring outDmg;
        if (PickSaveFile(L"Apple macOS Disk Image (*.dmg)\0*.dmg\0", L"dmg", (cur->config.id + L"_share.dmg").c_str(), outDmg)) {
            std::wstring sdir = noware::features::GetVmShareDir(cur->config.id);
            g_app.linked_folders = noware::vbox::LoadSharedFolders(cur->config.id);
            std::vector<noware::share::LinkedFolder> lfs;
            for (const auto& f : g_app.linked_folders) lfs.push_back({ f.name, f.host_path, f.read_only, f.auto_mount });
            uint32_t fcnt = 0; std::string serr;
            if (noware::share::BuildMacOsDmgShareImage(outDmg, sdir, lfs, L"", 36, &fcnt, &serr)) {
                noware::features::InspectDisk(outDmg, g_app.inspection); g_app.has_inspection = true;
                g_app.toast = L"Built Apple macOS UDIF .dmg Share (" + std::to_wstring(fcnt) + L" files + macOS auto-mount script) -> " + outDmg;
            } else {
                g_app.toast = L"Pack macOS DMG failed: " + Utf8ToW(serr);
            }
        }
    } else if (id == BTN_SEND_FILE) {
        if (g_app.dnd_mode == noware::vbox::ShareMode::Disabled || g_app.dnd_mode == noware::vbox::ShareMode::GuestToHost) {
            g_app.toast = L"Host -> Guest transfer is disabled (mode: " + Utf8ToW(noware::vbox::ShareModeName(g_app.dnd_mode)) + L"). Cycle DnD mode to enable.";
        } else {
            std::wstring file;
            if (PickFile(L"All Files (*.*)\0*.*\0", file)) {
                uint64_t files = 0, bytes = 0; std::string err;
                if (noware::features::TransferToVmShare(cur->config.id, file, &files, &bytes, &err)) {
                    g_app.shared_items = noware::features::ListVmShareItems(cur->config.id);
                    SyncVmSharedBridge();
                    size_t sl = file.find_last_of(L"\\/");
                    std::wstring wbase = (sl != std::wstring::npos) ? file.substr(sl + 1) : file;
                    QueueRecursiveHostDrop(noware::features::GetVmShareDir(cur->config.id), wbase);
                    g_app.toast = L"Transferred file (" + std::to_wstring(bytes / 1024) + L" KB) -> Guest Share & Desktop Agent!";
                } else g_app.toast = L"Transfer failed: " + Utf8ToW(err);
            }
        }
    } else if (id == BTN_SEND_FOLDER) {
        if (g_app.dnd_mode == noware::vbox::ShareMode::Disabled || g_app.dnd_mode == noware::vbox::ShareMode::GuestToHost) {
            g_app.toast = L"Host -> Guest transfer is disabled (mode: " + Utf8ToW(noware::vbox::ShareModeName(g_app.dnd_mode)) + L"). Cycle DnD mode to enable.";
        } else {
            // Lightweight folder picker using SHBrowseForFolder-free dialog fallback: select any file inside folder or transfer parent dir
            std::wstring file;
            if (PickFile(L"Pick any file inside the folder to transfer its entire folder (*.*)\0*.*\0", file)) {
                size_t sl = file.find_last_of(L"\\/");
                std::wstring folder = (sl != std::wstring::npos) ? file.substr(0, sl) : file;
                uint64_t files = 0, bytes = 0; std::string err;
                if (noware::features::TransferToVmShare(cur->config.id, folder, &files, &bytes, &err)) {
                    g_app.shared_items = noware::features::ListVmShareItems(cur->config.id);
                    SyncVmSharedBridge();
                    size_t sl2 = folder.find_last_of(L"\\/");
                    std::wstring wbase = (sl2 != std::wstring::npos) ? folder.substr(sl2 + 1) : folder;
                    QueueRecursiveHostDrop(noware::features::GetVmShareDir(cur->config.id), wbase);
                    g_app.toast = L"Transferred folder (" + std::to_wstring(files) + L" files, " + std::to_wstring(bytes / 1024) + L" KB) -> Guest Share & Desktop Agent!";
                } else g_app.toast = L"Folder transfer failed: " + Utf8ToW(err);
            }
        }
    } else if (id == BTN_OPEN_SHARE) {
        std::wstring dir = noware::features::GetVmShareDir(cur->config.id);
        ShellExecuteW(g_app.hwnd, L"explore", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    } else if (id == BTN_EXPORT_SHARE) {
        std::wstring src_path = g_app.last_guest_drop_path;
        if (src_path.empty() || GetFileAttributesW(src_path.c_str()) == INVALID_FILE_ATTRIBUTES) {
            src_path.clear();
            for (const auto& it : g_app.shared_items) {
                if (!it.is_directory) { src_path = it.full_path; break; }
            }
        }
        if (src_path.empty()) {
            g_app.toast = L"Shared folder has no files yet — drop files into Guest Desktop\\NoWare Shared\\To Host first.";
        } else if (GetAsyncKeyState(VK_SHIFT) & 0x8000) {
            SetHostClipboardFiles(g_app.hwnd, { src_path });
            if (StartNativeHostFileDragOut(g_app.hwnd, src_path))
                g_app.toast = L"Dragged guest file out to Host Explorer/Desktop!";
            else
                g_app.toast = L"Copied guest file to Host Clipboard (Ctrl+V anywhere on Host).";
        } else {
            size_t sl = src_path.find_last_of(L"\\/");
            std::wstring fname = (sl != std::wstring::npos) ? src_path.substr(sl + 1) : src_path;
            SetHostClipboardFiles(g_app.hwnd, { src_path });
            std::wstring savePath;
            if (PickSaveFile(L"All Files (*.*)\0*.*\0", L"", fname.c_str(), savePath)) {
                if (CopyFileW(src_path.c_str(), savePath.c_str(), FALSE)) {
                    g_app.toast = L"Exported guest file to: " + savePath + L" (also ready on Host Clipboard)";
                } else {
                    g_app.toast = L"Export failed (selected item may be a folder — click Open Shared Folder).";
                }
            }
        }
    } else if (id == BTN_PASTE_CLIP) {
        if (!cur->machine || !cur->machine->GetTelemetry().running) {
            g_app.toast = L"Power On the VM first to paste clipboard into the guest console!";
        } else if (OpenClipboard(g_app.hwnd)) {
            HANDLE hd = GetClipboardData(CF_UNICODETEXT);
            if (hd) {
                const wchar_t* ws = static_cast<const wchar_t*>(GlobalLock(hd));
                if (ws) {
                    int n = WideCharToMultiByte(CP_UTF8, 0, ws, -1, nullptr, 0, nullptr, nullptr);
                    std::string utf8(n > 0 ? n - 1 : 0, '\0');
                    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, ws, -1, utf8.data(), n - 1, nullptr, nullptr);
                    cur->machine->SendSerialInput(utf8);
                    cur->machine->SetGuestClipboardText(utf8);
                    g_app.toast = L"Synced " + std::to_wstring(utf8.size()) + L" bytes to Guest COM1 & VMware Tools Clipboard!";
                    GlobalUnlock(hd);
                }
            }
            CloseClipboard();
        }
    } else if (id == BTN_SOFT_X86_RUN) {
        noware::softx86::SoftX86Machine sx;
        sx.LoadBuiltInDemoBootSector();
        sx.Step(5000);
        {
            std::lock_guard<std::mutex> lk(cur->serial_mtx);
            cur->serial_log += "\n[Soft-x86 BIOS] " + sx.SerialOutput()
                            + "VGA Row 0: " + sx.GetVgaTextLine(0) + "\n";
        }
        g_app.active_tab = ViewTab::SerialConsole;
        g_app.toast = L"Soft-x86 BIOS Engine executed " + std::to_wstring(sx.InstructionsExecuted()) + L" instructions (AX=0x1337)!";
    } else if (id == BTN_OPEN_COMPOSE) {
        std::wstring file;
        if (PickFile(L"Docker Compose / Dockerfile\0*.yml;*.yaml;Dockerfile\0All Files\0*.*\0", file)) {
            HandleDroppedPath(file);
        }
    } else if (id == BTN_SVC_TOGGLE) {
        if (g_app.has_docker_proj && tag >= 0 && tag < (int)g_app.docker_proj.services.size()) {
            auto& svc = g_app.docker_proj.services[tag];
            svc.running = !svc.running;
            g_app.toast = Utf8ToW("Docker service '" + svc.name + "' (" + svc.image + ") -> " + (svc.running ? "RUNNING" : "STOPPED"));
        }
    } else if (id == BTN_CREATE_DISK) {
        std::wstring outPath;
        if (PickSaveFile(L"VHDX Disk (*.vhdx)\0*.vhdx\0QCOW2 Disk (*.qcow2)\0*.qcow2\0VHD Disk (*.vhd)\0*.vhd\0RAW Image (*.img)\0*.img\0",
                         L"vhdx", L"noware-disk-64mb.vhdx", outPath)) {
            std::wstring low = outPath;
            std::transform(low.begin(), low.end(), low.begin(), ::towlower);
            noware::blk::DiskFormat fmt = noware::blk::DiskFormat::Vhdx;
            if (low.ends_with(L".qcow2")) fmt = noware::blk::DiskFormat::Qcow2;
            else if (low.ends_with(L".vhd")) fmt = noware::blk::DiskFormat::Vhd;
            else if (low.ends_with(L".img") || low.ends_with(L".raw")) fmt = noware::blk::DiskFormat::Raw;
            std::string err;
            if (noware::blk::CreateDisk(outPath, fmt, 64ULL * 1024 * 1024, true, &err)) {
                noware::features::InspectDisk(outPath, g_app.inspection);
                g_app.has_inspection = true;
                g_app.toast = L"Created new 64 MB " + Utf8ToW(noware::blk::FormatName(fmt)) + L" disk: " + outPath;
            } else g_app.toast = L"Create disk failed: " + Utf8ToW(err);
        }
    } else if (id == BTN_CONVERT_DISK) {
        std::wstring srcPath, dstPath;
        if (PickFile(L"Source Disk / Mac DMG\0*.vhd;*.vhdx;*.vmdk;*.qcow2;*.vdi;*.dmg;*.iso;*.img;*.raw\0All Files\0*.*\0", srcPath) &&
            PickSaveFile(L"QCOW2 (*.qcow2)\0*.qcow2\0VHDX (*.vhdx)\0*.vhdx\0VHD (*.vhd)\0*.vhd\0RAW (*.raw)\0*.raw\0",
                         L"qcow2", L"converted.qcow2", dstPath)) {
            std::wstring low = dstPath;
            std::transform(low.begin(), low.end(), low.begin(), ::towlower);
            noware::blk::DiskFormat fmt = noware::blk::DiskFormat::Qcow2;
            if (low.ends_with(L".vhdx")) fmt = noware::blk::DiskFormat::Vhdx;
            else if (low.ends_with(L".vhd")) fmt = noware::blk::DiskFormat::Vhd;
            else if (low.ends_with(L".raw") || low.ends_with(L".img")) fmt = noware::blk::DiskFormat::Raw;
            std::string err;
            if (noware::blk::ConvertDisk(srcPath, dstPath, fmt, true, &err)) {
                noware::features::InspectDisk(dstPath, g_app.inspection);
                g_app.has_inspection = true;
                g_app.toast = L"Converted disk successfully -> " + dstPath;
            } else g_app.toast = L"Convert failed: " + Utf8ToW(err);
        }
    } else if (id == BTN_NEW_VM) {
        struct Preset { const wchar_t* id; const wchar_t* name; const wchar_t* badge; const wchar_t* sub; uint32_t vcpus; uint64_t ram; };
        Preset presets[5] = {
            { L"macos-workstation", L"macOS (DMG / APFS)", L"macOS", L"2048 MB • UEFI + DMG + Auto Share", 2, 2048 },
            { L"alpine-linux",      L"Alpine Linux 3.24",  L"LINUX", L"512 MB • VirtIO • Fast Boot", 2, 512 },
            { L"docker-box",        L"Docker Engine Box",  L"DOCKER", L"1024 MB • SLIRP NAT • Vsock", 2, 1024 },
            { L"freedos-retro",     L"FreeDOS / x86 Retro",L"BIOS",  L"256 MB • Soft-x86 / VT-x", 1, 256 },
            { L"win-workstation",   L"Windows Dev Box",    L"WIN11", L"2048 MB • UEFI + vTPM 2.0", 4, 2048 },
        };
        const auto& pr = presets[g_app.new_vm_preset_idx++ % 5];
        auto vm = std::make_unique<ManagedVm>();
        vm->name = pr.name;
        vm->badge = pr.badge;
        vm->subtitle = pr.sub;
        vm->tip = L"Created via NoWare Beginner Wizard & persisted as .nwvm profile.";
        vm->config.id = std::wstring(pr.id) + L"-" + std::to_wstring(g_app.vms.size() + 1);
        vm->config.name = vm->name;
        vm->config.vcpus = pr.vcpus;
        vm->config.memory_mb = pr.ram;
        vm->config.firmware = noware::FirmwareMode::Uefi;
        vm->config.gpu_mode = noware::gpu::GpuMode::Svga3d;
        std::wstring profPath = noware::features::GetNoWareDataRoot() + L"\\vms\\" + vm->config.id + L".nwvm";
        noware::features::SaveVmProfileFile(profPath, vm->config);
        g_app.vms.push_back(std::move(vm));
        g_app.selected_vm = (int)g_app.vms.size() - 1;
        SetupShareWatcher();
        RefreshHostStatus();
        g_app.toast = L"Created & saved new VM profile: " + g_app.vms.back()->name + L" (.nwvm)";
    } else if (id == BTN_MIN_TRAY) {
        MinimizeToTray();
    } else if (id == BTN_REG_CONTEXT_MENU) {
        std::wstring script = ExeDirW() + L"\\register_context_menu.cmd";
        std::wstring args = L"/c \"" + script + L"\"";
        ShellExecuteW(g_app.hwnd, L"open", L"cmd.exe", args.c_str(), ExeDirW().c_str(), SW_HIDE);
        Sleep(350);
        g_app.toast = L"Registered 'Boot with NoWare' context menu for all 15 VM/disk/ISO/DMG/OVA formats!";
    } else if (id == BTN_FULLSCREEN) {
        DWORD style = (DWORD)GetWindowLongW(g_app.hwnd, GWL_STYLE);
        if (!g_app.is_fullscreen) {
            MONITORINFO mi{ sizeof(mi) };
            if (GetWindowPlacement(g_app.hwnd, &g_app.saved_wp) &&
                GetMonitorInfoW(MonitorFromWindow(g_app.hwnd, MONITOR_DEFAULTTOPRIMARY), &mi)) {
                SetWindowLongW(g_app.hwnd, GWL_STYLE, style & ~WS_OVERLAPPEDWINDOW);
                SetWindowPos(g_app.hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
                             mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
                             SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
                g_app.is_fullscreen = true;
                g_app.toast = L"Borderless Fullscreen ON (press F11 to exit)";
            }
        } else {
            SetWindowLongW(g_app.hwnd, GWL_STYLE, style | WS_OVERLAPPEDWINDOW);
            SetWindowPlacement(g_app.hwnd, &g_app.saved_wp);
            SetWindowPos(g_app.hwnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
            g_app.is_fullscreen = false;
            g_app.toast = L"Exited Fullscreen";
        }
    } else if (id == BTN_SCREENSHOT) {
        noware::gpu::DisplaySurface surf{};
        if (cur->machine) cur->machine->Display().Snapshot(surf, 0);
        if (surf.bgra_pixels.empty() || surf.width == 0 || surf.height == 0) {
            surf.width = 640; surf.height = 400; surf.bgra_pixels.assign(640 * 400, 0xFF0F172Au);
        }
        std::wstring sp = noware::features::GetNoWareDataRoot() + L"\\screenshots\\noware_" + std::to_wstring(GetTickCount()) + L".bmp";
        std::string err;
        if (noware::v13::SaveFramebufferScreenshotBmp(sp, surf.bgra_pixels.data(), surf.width, surf.height, true, &err)) {
            g_app.toast = L"Screenshot saved & copied to Clipboard: " + sp;
        } else g_app.toast = L"Screenshot failed: " + Utf8ToW(err);
    } else if (id == BTN_REC_AVI) {
        if (g_app.avi_rec.IsRecording()) {
            uint32_t frames = g_app.avi_rec.FrameCount();
            std::wstring p = g_app.avi_rec.OutputPath();
            g_app.avi_rec.Stop();
            g_app.toast = L"Saved AVI recording (" + std::to_wstring(frames) + L" frames): " + p;
        } else {
            uint32_t fw = 640, fh = 480;
            noware::gpu::DisplaySurface surf{};
            if (cur->machine && cur->machine->Display().Snapshot(surf, 0) && surf.width > 0 && surf.height > 0) {
                fw = surf.width; fh = surf.height;
            }
            std::wstring ap = noware::features::GetNoWareDataRoot() + L"\\recordings\\noware_" + std::to_wstring(GetTickCount()) + L".avi";
            std::string err;
            if (g_app.avi_rec.Start(ap, fw, fh, 15, &err)) {
                g_app.toast = L"Recording live AVI video (" + std::to_wstring(fw) + L"x" + std::to_wstring(fh) + L" @ 15fps) -> " + ap;
            } else g_app.toast = L"AVI start failed: " + Utf8ToW(err);
        }
    } else if (id == BTN_VNC_WEB) {
        if (g_app.remote_srv.IsRunning()) {
            g_app.remote_srv.Stop();
            g_app.toast = L"Stopped VNC (:5900) & Web Console (:6080)";
        } else {
            noware::gpu::FramebufferHub* fb = cur->machine ? &cur->machine->Display() : nullptr;
            g_app.remote_srv.Start(fb, 5900, 6080, [cur](uint32_t keysym, bool down) {
                if (down && keysym < 128 && cur && cur->machine) cur->machine->SendSerialInput(std::string(1, (char)keysym));
            });
            g_app.toast = L"Remote Display LIVE! VNC: 127.0.0.1:5900  |  Web Browser: http://127.0.0.1:6080";
        }
    } else if (id == BTN_LINKED_CLONE) {
        noware::VmConfig cloneCfg{}; std::string err;
        std::wstring cloneDir = noware::features::GetNoWareDataRoot() + L"\\vms";
        if (noware::v13::CreateLinkedCloneVm(cur->config, cur->name + L" (Clone)", cloneDir, cloneCfg, &err)) {
            auto vm = std::make_unique<ManagedVm>();
            vm->name = cloneCfg.name; vm->badge = L"CLONE"; vm->config = cloneCfg;
            vm->subtitle = L"Zero-Space Linked CoW Clone";
            vm->tip = L"Instant Linked Clone sharing read-only base disks via .nwdiff overlay.";
            g_app.vms.push_back(std::move(vm));
            g_app.selected_vm = (int)g_app.vms.size() - 1;
            g_app.toast = L"Created instant zero-space Linked Clone: " + cloneCfg.name;
        } else g_app.toast = L"Linked clone failed: " + Utf8ToW(err);
    } else if (id == BTN_IMPORT_OVA) {
        std::wstring file;
        if (PickFile(L"OVA / OVF Appliances (*.ova;*.ovf)\0*.ova;*.ovf\0All Files\0*.*\0", file)) {
            noware::VmConfig cfg{}; std::string err;
            if (noware::v13::ImportOvaOrOvfFile(file, noware::features::GetNoWareDataRoot() + L"\\imported", cfg, &err)) {
                auto vm = std::make_unique<ManagedVm>();
                vm->name = cfg.name; vm->badge = L"OVA"; vm->config = cfg;
                vm->subtitle = std::to_wstring(cfg.memory_mb) + L" MB • Imported OVA/OVF";
                g_app.vms.push_back(std::move(vm));
                g_app.selected_vm = (int)g_app.vms.size() - 1;
                g_app.toast = L"Imported OVA/OVF Appliance: " + cfg.name;
            } else g_app.toast = L"OVA import failed: " + Utf8ToW(err);
        }
    } else if (id == BTN_EXPORT_OVA) {
        std::wstring outOva;
        if (PickSaveFile(L"Open Virtualization Appliance (*.ova)\0*.ova\0", L"ova", (cur->config.id + L".ova").c_str(), outOva)) {
            std::string err;
            if (noware::v13::ExportVmToOva(cur->config, outOva, &err)) g_app.toast = L"Exported portable .ova appliance -> " + outOva;
            else g_app.toast = L"OVA export failed: " + Utf8ToW(err);
        }
    } else if (id == BTN_BROWSE_IMG_FILES) {
        std::wstring file;
        if (PickFile(L"Disk / ISO / Mac DMG / APFS\0*.iso;*.dmg;*.vhd;*.vhdx;*.vmdk;*.qcow2;*.vdi;*.img;*.raw\0All Files\0*.*\0", file)) {
            std::string err;
            if (noware::v13::ListImageFiles(file, g_app.browsed_fs_type, g_app.browsed_files, &err)) {
                g_app.browsed_image_path = file;
                g_app.active_tab = ViewTab::Disks;
                g_app.toast = L"Browsed " + Utf8ToW(g_app.browsed_fs_type) + L": found " + std::to_wstring(g_app.browsed_files.size()) + L" file(s)/folder(s)!";
            } else g_app.toast = L"Browse failed: " + Utf8ToW(err);
        }
    } else if (id == BTN_PACK_ISO) {
        std::wstring file, outIso;
        if (PickFile(L"Pick any file inside the folder to pack into an ISO (*.*)\0*.*\0", file) &&
            PickSaveFile(L"ISO-9660 Disc Image (*.iso)\0*.iso\0", L"iso", L"noware-pack.iso", outIso)) {
            size_t sl = file.find_last_of(L"\\/");
            std::wstring folder = (sl != std::wstring::npos) ? file.substr(0, sl) : file;
            std::string err;
            if (noware::v13::BuildIso9660FromFolder(folder, outIso, "NOWARE_PACK", &err)) {
                cur->config.iso_path = outIso;
                g_app.toast = L"Packed folder into ISO-9660 & mounted in VM: " + outIso;
            } else g_app.toast = L"Pack ISO failed: " + Utf8ToW(err);
        }
    } else if (id == BTN_MK_CLOUDINIT) {
        std::wstring outIso;
        if (PickSaveFile(L"cloud-init Seed ISO (*.iso)\0*.iso\0", L"iso", L"cidata.iso", outIso)) {
            std::string err;
            if (noware::v13::BuildCloudInitSeedIso(outIso, "noware-linux", "noware", "noware", "", &err)) {
                cur->config.iso_path = outIso;
                g_app.toast = L"Created cloud-init CIDATA ISO (user=noware / pass=noware) & mounted!";
            } else g_app.toast = L"cloud-init ISO failed: " + Utf8ToW(err);
        }
    } else if (id == BTN_MK_UNATTEND) {
        std::wstring outIso;
        if (PickSaveFile(L"Windows Autounattend ISO (*.iso)\0*.iso\0", L"iso", L"autounattend.iso", outIso)) {
            std::string err;
            if (noware::v13::BuildWindowsUnattendIso(outIso, "NOWARE-WIN11", "Admin", "noware", true, &err)) {
                cur->config.iso_path = outIso;
                g_app.toast = L"Created Windows autounattend.xml ISO (with Win11 TPM/RAM bypass) & mounted!";
            } else g_app.toast = L"Unattend ISO failed: " + Utf8ToW(err);
        }
    } else if (id == BTN_SERIAL_TCP) {
        if (g_app.serial_tcp.IsRunning()) {
            g_app.serial_tcp.Stop();
            g_app.toast = L"Stopped COM1-over-TCP bridge (:4444)";
        } else {
            g_app.serial_tcp.Start(4444, [cur](const std::string& rx) {
                if (cur && cur->machine) cur->machine->SendSerialInput(rx);
            });
            g_app.toast = L"COM1-over-TCP active on 127.0.0.1:4444 (connect with PuTTY / telnet)!";
        }
    } else if (id == BTN_CHECK_UPDATE) {
        auto r = noware::v13::CheckGitLabLatestVersion(NOWARE_VERSION_STR);
        if (!r.checked) g_app.toast = L"Update check note: " + Utf8ToW(r.error);
        else if (r.update_available) g_app.toast = L"New NoWare v" + Utf8ToW(r.latest_version) + L" available on GitLab! (Current: v" + NOWARE_VERSION_WSTR + L")";
        else g_app.toast = L"You are running the latest NoWare v" + std::wstring(NOWARE_VERSION_WSTR) + L"!";
    }
}

void HandleDroppedPath(const std::wstring& path) {
    if (g_app.selected_vm < 0 || g_app.selected_vm >= (int)g_app.vms.size()) return;
    ManagedVm* cur = g_app.vms[g_app.selected_vm].get();

    std::wstring low = path;
    std::transform(low.begin(), low.end(), low.begin(), ::towlower);
    std::string err;

    if (low.ends_with(L".iso")) {
        std::string os = noware::features::DetectOsFromIso(path, cur->config);
        g_app.toast = L"Dropped ISO — Auto-detected: " + Utf8ToW(os);
        return;
    }
    if (low.ends_with(L".vmx")) {
        noware::VmConfig cfg{};
        if (noware::features::ImportVmxFile(path, cfg, &err)) {
            auto vm = std::make_unique<ManagedVm>();
            vm->name = cfg.name; vm->badge = L"VMX"; vm->config = cfg;
            vm->subtitle = std::to_wstring(cfg.memory_mb) + L" MB • Imported VMX";
            g_app.vms.push_back(std::move(vm));
            g_app.selected_vm = (int)g_app.vms.size() - 1;
            g_app.toast = L"Imported VMware VM via Drag & Drop: " + cfg.name;
        }
        return;
    }
    if (low.ends_with(L".vbox")) {
        noware::VmConfig cfg{};
        if (noware::features::ImportVboxFile(path, cfg, &err)) {
            auto vm = std::make_unique<ManagedVm>();
            vm->name = cfg.name; vm->badge = L"VBOX"; vm->config = cfg;
            vm->subtitle = std::to_wstring(cfg.memory_mb) + L" MB • Imported VBOX";
            g_app.vms.push_back(std::move(vm));
            g_app.selected_vm = (int)g_app.vms.size() - 1;
            g_app.toast = L"Imported VirtualBox VM via Drag & Drop: " + cfg.name;
        }
        return;
    }
    if (low.ends_with(L".ova") || low.ends_with(L".ovf")) {
        noware::VmConfig cfg{};
        if (noware::v13::ImportOvaOrOvfFile(path, noware::features::GetNoWareDataRoot() + L"\\imported", cfg, &err)) {
            auto vm = std::make_unique<ManagedVm>();
            vm->name = cfg.name; vm->badge = L"OVA"; vm->config = cfg;
            vm->subtitle = std::to_wstring(cfg.memory_mb) + L" MB • Imported OVA/OVF";
            g_app.vms.push_back(std::move(vm));
            g_app.selected_vm = (int)g_app.vms.size() - 1;
            g_app.toast = L"Imported OVA/OVF Appliance via Drag & Drop: " + cfg.name;
        }
        return;
    }
    if (low.ends_with(L".nwvm")) {
        noware::VmConfig cfg{};
        if (noware::features::LoadVmProfileFile(path, cfg, &err)) {
            auto vm = std::make_unique<ManagedVm>();
            vm->name = cfg.name; vm->badge = L"NWVM"; vm->config = cfg;
            vm->subtitle = std::to_wstring(cfg.memory_mb) + L" MB • Saved Profile";
            g_app.vms.push_back(std::move(vm));
            g_app.selected_vm = (int)g_app.vms.size() - 1;
            g_app.toast = L"Loaded NoWare VM profile: " + cfg.name;
        }
        return;
    }
    if (low.ends_with(L".vhd") || low.ends_with(L".vhdx") || low.ends_with(L".vmdk") ||
        low.ends_with(L".qcow2") || low.ends_with(L".vdi") || low.ends_with(L".dmg") ||
        low.ends_with(L".img") || low.ends_with(L".raw") || low.ends_with(L".flp")) {
        if (low.ends_with(L".dmg")) {
            cur->config.firmware = noware::FirmwareMode::Uefi;
            cur->config.enable_usb_xhci = true;
        }
        noware::DiskAttachment da{}; da.path = path; da.bus = "virtio-scsi"; da.lun = (int)cur->config.disks.size(); da.use_cow_overlay = true;
        cur->config.disks.push_back(da);
        if (cur->machine && cur->machine->GetTelemetry().running) cur->machine->HotAttachDisk(da.lun, path, true, &err);
        noware::features::InspectDisk(path, g_app.inspection); g_app.has_inspection = true;
        if (low.ends_with(L".dmg")) {
            std::string fst, berr;
            if (noware::v13::ListImageFiles(path, fst, g_app.browsed_files, &berr)) {
                g_app.browsed_fs_type = fst; g_app.browsed_image_path = path;
            }
        }
        g_app.drop_flash_frames = 150;
        g_app.toast = (low.ends_with(L".dmg") ? L"Mounted Apple macOS DMG (UEFI + Safe CoW + Auto Share): " : L"Attached virtual disk (Safe CoW): ") + path;
        return;
    }
    if (low.ends_with(L"docker-compose.yml") || low.ends_with(L"docker-compose.yaml") || low.ends_with(L"compose.yml") || low.ends_with(L"dockerfile")) {
        // Pack 3: Parse docker-compose.yml / Dockerfile into visual Service Cards & auto-map SLIRP NAT ports!
        bool parsed = low.ends_with(L"dockerfile")
            ? noware::features::ParseDockerfile(path, g_app.docker_proj, &err)
            : noware::features::ParseDockerComposeFile(path, g_app.docker_proj, &err);
        if (parsed) g_app.has_docker_proj = true;
        size_t sl = path.find_last_of(L"\\/");
        std::wstring proj_dir = (sl != std::wstring::npos) ? path.substr(0, sl) : path;
        uint64_t files = 0, bytes = 0;
        noware::features::TransferToVmShare(L"wsl-reloaded", proj_dir, &files, &bytes, &err);
        g_app.selected_vm = (g_app.vms.size() > 1) ? 1 : 0;
        g_app.active_tab = ViewTab::WslDocker;
        g_app.shared_items = noware::features::ListVmShareItems(L"wsl-reloaded");
        g_app.toast = parsed
            ? (L"Parsed " + std::to_wstring(g_app.docker_proj.services.size()) + L" Docker service(s) + auto-mapped NAT ports & staged " + std::to_wstring(files) + L" files!")
            : (L"Docker project staged (" + std::to_wstring(files) + L" files) in WSL Reloaded share!");
        return;
    }

    // Any other file or entire folder -> enforce DnD policy, link folder in-place (if enabled) OR copy into VM share + queue recursively for Guest Agent!
    if (g_app.dnd_mode == noware::vbox::ShareMode::Disabled || g_app.dnd_mode == noware::vbox::ShareMode::GuestToHost) {
        g_app.toast = L"Host -> Guest Drag-and-Drop is disabled (mode: " + Utf8ToW(noware::vbox::ShareModeName(g_app.dnd_mode)) + L"). Click Clipboard/DnD mode to enable.";
        return;
    }
    DWORD attr = GetFileAttributesW(path.c_str());
    bool is_dir = (attr != INVALID_FILE_ATTRIBUTES) && ((attr & FILE_ATTRIBUTE_DIRECTORY) != 0);
    if (is_dir && g_app.ui.drop_folder_links) {
        size_t sl = path.find_last_of(L"\\/");
        std::wstring wname = (sl != std::wstring::npos && sl + 1 < path.size()) ? path.substr(sl + 1) : L"SharedFolder";
        int n = WideCharToMultiByte(CP_UTF8, 0, wname.c_str(), -1, nullptr, 0, nullptr, nullptr);
        std::string name8(n > 1 ? n - 1 : 0, '\0');
        if (n > 1) WideCharToMultiByte(CP_UTF8, 0, wname.c_str(), -1, name8.data(), n - 1, nullptr, nullptr);
        noware::vbox::SharedFolderEntry sf{};
        sf.name = name8.empty() ? "SharedFolder" : name8;
        sf.host_path = path; sf.auto_mount = true; sf.read_only = false;
        noware::vbox::AddSharedFolder(cur->config.id, sf);
        SyncVmSharedBridge();
        g_app.drop_flash_frames = 150;
        g_app.toast = L"Linked Shared Folder '" + wname + L"' (R/W, zero copy • http://10.0.2.2:8088)!";
        return;
    }

    uint64_t files = 0, bytes = 0;
    if (noware::features::TransferToVmShare(cur->config.id, path, &files, &bytes, &err)) {
        g_app.shared_items = noware::features::ListVmShareItems(cur->config.id);
        SyncVmSharedBridge();
        size_t sl = path.find_last_of(L"\\/");
        std::wstring wbase = (sl != std::wstring::npos) ? path.substr(sl + 1) : path;
        uint64_t queued = QueueRecursiveHostDrop(noware::features::GetVmShareDir(cur->config.id), wbase);
        g_app.drop_flash_frames = 150;
        g_app.toast = L"Host -> Guest Drag & Drop queued " + std::to_wstring(queued) + L" item(s) (" + std::to_wstring(files) + L" file(s), " + std::to_wstring(bytes / 1024) + L" KB) -> Guest Desktop!";
    } else {
        g_app.toast = L"Drop transfer failed: " + Utf8ToW(err);
    }
}

void ForwardGuestMouse(float x, float y, uint8_t buttons, int wheel_delta = 0) {
    if (g_app.active_tab != ViewTab::Display || g_app.show_guide || g_app.show_palette) return;
    if (g_app.selected_vm < 0 || g_app.selected_vm >= (int)g_app.vms.size()) return;
    ManagedVm* cur = g_app.vms[g_app.selected_vm].get();
    if (!cur || !cur->machine || !cur->machine->GetTelemetry().running) return;
    const auto& r = g_app.display_draw_rect;
    float rw = r.right - r.left, rh = r.bottom - r.top;
    if (rw <= 4.0f || rh <= 4.0f) return;
    if (x < r.left || x > r.right || y < r.top || y > r.bottom) {
        g_app.last_guest_mx = -1;
        g_app.last_guest_my = -1;
        return;
    }
    int ix = (int)x, iy = (int)y;
    int dx = (g_app.last_guest_mx >= 0) ? (ix - g_app.last_guest_mx) : 0;
    int dy = (g_app.last_guest_my >= 0) ? (iy - g_app.last_guest_my) : 0;
    g_app.last_guest_mx = ix;
    g_app.last_guest_my = iy;
    uint16_t abs_x = (uint16_t)std::clamp<int>((int)(((x - r.left) / rw) * 65535.0f), 0, 65535);
    uint16_t abs_y = (uint16_t)std::clamp<int>((int)(((y - r.top) / rh) * 65535.0f), 0, 65535);
    cur->machine->SendMouse(dx, dy, abs_x, abs_y, buttons, wheel_delta);
    g_app.share_bridge.PushMouse(abs_x, abs_y, buttons, wheel_delta);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_SIZE:
            g_app.width = std::max<UINT>(640, LOWORD(lp));
            g_app.height = std::max<UINT>(480, HIWORD(lp));
            if (g_app.swapchain && g_app.d2d_ctx) {
                g_app.d2d_ctx->SetTarget(nullptr);
                g_app.target_bmp.Reset();
                g_app.swapchain->ResizeBuffers(0, g_app.width, g_app.height, DXGI_FORMAT_UNKNOWN, 0);
                CreateRenderTarget();
            }
            return 0;

        case WM_SETCURSOR: {
            if (LOWORD(lp) == HTCLIENT) {
                bool on_split = g_app.dragging_left_split || g_app.dragging_right_split
                    || (g_app.mouse_x >= g_app.left_split_rect.left && g_app.mouse_x <= g_app.left_split_rect.right &&
                        g_app.mouse_y >= g_app.left_split_rect.top  && g_app.mouse_y <= g_app.left_split_rect.bottom)
                    || (g_app.mouse_x >= g_app.right_split_rect.left && g_app.mouse_x <= g_app.right_split_rect.right &&
                        g_app.mouse_y >= g_app.right_split_rect.top  && g_app.mouse_y <= g_app.right_split_rect.bottom);
                if (on_split) {
                    SetCursor(LoadCursorW(nullptr, IDC_SIZEWE));
                    return TRUE;
                }
            }
            break;
        }

        case WM_MOUSEMOVE: {
            float x = (float)GET_X_LPARAM(lp), y = (float)GET_Y_LPARAM(lp);
            g_app.mouse_x = x; g_app.mouse_y = y;
            if (g_app.dragging_left_split) {
                g_app.ui.sidebar_width = std::clamp(x, 180.0f, (float)g_app.width * 0.34f);
                return 0;
            }
            if (g_app.dragging_right_split) {
                g_app.ui.inspector_width = std::clamp((float)g_app.width - x, 210.0f, (float)g_app.width * 0.35f);
                return 0;
            }
            if (g_app.dragging_ram_slider) {
                ApplyRamFromSliderX(x);
                return 0;
            }
            ForwardGuestMouse(x, y, g_app.guest_mouse_btns, 0);
            g_app.hover_ram_slider = (x >= g_app.ram_slider_rect.left && x <= g_app.ram_slider_rect.right &&
                                      y >= g_app.ram_slider_rect.top && y <= g_app.ram_slider_rect.bottom);
            g_app.hover_btn = 0; g_app.hover_tag = 0; g_app.hover_vm = -1;
            g_app.active_tip_title.clear(); g_app.active_tip_body.clear();
            for (const auto& b : g_app.buttons) {
                if (x >= b.rect.left && x <= b.rect.right && y >= b.rect.top && y <= b.rect.bottom) {
                    g_app.hover_btn = b.id; g_app.hover_tag = b.tag;
                    g_app.active_tip_title = b.tip_title; g_app.active_tip_body = b.tip_body;
                    break;
                }
            }
            if (g_app.active_tip_title.empty()) {
                for (int i = 0; i < (int)g_app.vm_rects.size(); ++i) {
                    const auto& r = g_app.vm_rects[i];
                    if (x >= r.left && x <= r.right && y >= r.top && y <= r.bottom) {
                        g_app.hover_vm = i;
                        g_app.active_tip_title = g_app.vms[i]->name; g_app.active_tip_body = g_app.vms[i]->tip;
                        break;
                    }
                }
            }
            if (g_app.active_tip_title.empty()) {
                for (const auto& iz : g_app.info_zones) {
                    if (x >= iz.rect.left && x <= iz.rect.right && y >= iz.rect.top && y <= iz.rect.bottom) {
                        g_app.active_tip_title = iz.title; g_app.active_tip_body = iz.body;
                        break;
                    }
                }
            }
            return 0;
        }

        case WM_LBUTTONDBLCLK: {
            float x = (float)GET_X_LPARAM(lp), y = (float)GET_Y_LPARAM(lp);
            const auto& dr = g_app.display_draw_rect;
            if (g_app.active_tab == ViewTab::Display && !g_app.show_guide && !g_app.show_palette &&
                x >= dr.left && x <= dr.right && y >= dr.top && y <= dr.bottom) {
                g_app.vm_input_focused = true;
                g_app.guest_mouse_btns |= 0x01;
                ForwardGuestMouse(x, y, g_app.guest_mouse_btns, 0);
                g_app.guest_mouse_btns &= ~0x01u;
                ForwardGuestMouse(x, y, g_app.guest_mouse_btns, 0);
                return 0;
            }
            break;
        }

        case WM_LBUTTONDOWN: {
            float x = (float)GET_X_LPARAM(lp), y = (float)GET_Y_LPARAM(lp);
            // Check draggable left/right panel splitters
            if (!g_app.show_guide && !g_app.show_palette) {
                if (x >= g_app.left_split_rect.left && x <= g_app.left_split_rect.right &&
                    y >= g_app.left_split_rect.top  && y <= g_app.left_split_rect.bottom) {
                    g_app.dragging_left_split = true; g_app.vm_input_focused = false;
                    SetCapture(hwnd); return 0;
                }
                if (x >= g_app.right_split_rect.left && x <= g_app.right_split_rect.right &&
                    y >= g_app.right_split_rect.top  && y <= g_app.right_split_rect.bottom) {
                    g_app.dragging_right_split = true; g_app.vm_input_focused = false;
                    SetCapture(hwnd); return 0;
                }
            }
            // Check interactive RAM Custom MB input box & draggable RAM slider first (when no modal overlay is open)
            if (!g_app.show_guide && !g_app.show_palette) {
                if (x >= g_app.ram_input_rect.left && x <= g_app.ram_input_rect.right &&
                    y >= g_app.ram_input_rect.top && y <= g_app.ram_input_rect.bottom) {
                    BeginRamEdit();
                    return 0;
                }
                if (x >= g_app.ram_slider_rect.left && x <= g_app.ram_slider_rect.right &&
                    y >= g_app.ram_slider_rect.top && y <= g_app.ram_slider_rect.bottom) {
                    if (g_app.editing_ram) CommitRamEdit();
                    g_app.dragging_ram_slider = true;
                    SetCapture(hwnd);
                    ApplyRamFromSliderX(x);
                    return 0;
                }
            }
            // Reverse iterate so topmost overlay buttons (Guide / Ctrl+K palette) take priority!
            for (auto it = g_app.buttons.rbegin(); it != g_app.buttons.rend(); ++it) {
                if (x >= it->rect.left && x <= it->rect.right && y >= it->rect.top && y <= it->rect.bottom) {
                    HandleButtonClick(it->id, it->tag);
                    return 0;
                }
            }
            if (g_app.editing_ram) CommitRamEdit();
            if (g_app.show_palette) { g_app.show_palette = false; return 0; }
            {
                const auto& dr = g_app.display_draw_rect;
                bool in_vp = (g_app.active_tab == ViewTab::Display && !g_app.show_guide &&
                              x >= dr.left && x <= dr.right && y >= dr.top && y <= dr.bottom);
                g_app.vm_input_focused = in_vp;
                if (in_vp) {
                    g_app.guest_mouse_btns |= 0x01;
                    ForwardGuestMouse(x, y, g_app.guest_mouse_btns, 0);
                }
            }
            if (!g_app.show_guide) {
                for (int i = 0; i < (int)g_app.vm_rects.size(); ++i) {
                    const auto& r = g_app.vm_rects[i];
                    if (x >= r.left && x <= r.right && y >= r.top && y <= r.bottom) {
                        g_app.selected_vm = i;
                        g_app.vm_input_focused = false;
                        g_app.cached_shared_handle = nullptr; g_app.guest_dxgi_bmp.Reset(); g_app.guest_cpu_bmp.Reset(); g_app.last_fb_gen = 0;
                        SetupShareWatcher();
                        SyncVmSharedBridge();
                        RefreshHostStatus();
                        return 0;
                    }
                }
            }
            return 0;
        }

        case WM_LBUTTONUP:
        case WM_CAPTURECHANGED: {
            if (g_app.dragging_left_split || g_app.dragging_right_split) {
                g_app.dragging_left_split = false;
                g_app.dragging_right_split = false;
                if (msg == WM_LBUTTONUP) ReleaseCapture();
                noware::share::SaveUiSettings(g_app.ui);
                return 0;
            }
            g_app.guest_mouse_btns &= ~0x01u;
            if (msg == WM_LBUTTONUP) ForwardGuestMouse((float)GET_X_LPARAM(lp), (float)GET_Y_LPARAM(lp), g_app.guest_mouse_btns, 0);
            if (g_app.dragging_ram_slider) {
                g_app.dragging_ram_slider = false;
                if (msg == WM_LBUTTONUP) ReleaseCapture();
                if (g_app.selected_vm >= 0 && g_app.selected_vm < (int)g_app.vms.size()) {
                    auto* cur = g_app.vms[g_app.selected_vm].get();
                    bool running = cur->machine && cur->machine->GetTelemetry().running;
                    g_app.toast = L"Guest RAM set to " + std::to_wstring(cur->config.memory_mb) + L" MB"
                                + (running ? L" (applied on next Power On)" : L"!");
                }
            }
            return 0;
        }

        case WM_RBUTTONDOWN:
            g_app.guest_mouse_btns |= 0x02;
            ForwardGuestMouse((float)GET_X_LPARAM(lp), (float)GET_Y_LPARAM(lp), g_app.guest_mouse_btns, 0);
            return 0;
        case WM_RBUTTONUP:
            g_app.guest_mouse_btns &= ~0x02u;
            ForwardGuestMouse((float)GET_X_LPARAM(lp), (float)GET_Y_LPARAM(lp), g_app.guest_mouse_btns, 0);
            return 0;
        case WM_MBUTTONDOWN:
            g_app.guest_mouse_btns |= 0x04;
            ForwardGuestMouse((float)GET_X_LPARAM(lp), (float)GET_Y_LPARAM(lp), g_app.guest_mouse_btns, 0);
            return 0;
        case WM_MBUTTONUP:
            g_app.guest_mouse_btns &= ~0x04u;
            ForwardGuestMouse((float)GET_X_LPARAM(lp), (float)GET_Y_LPARAM(lp), g_app.guest_mouse_btns, 0);
            return 0;
        case WM_MOUSEWHEEL: {
            POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            ScreenToClient(hwnd, &pt);
            int dz = GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA;
            if ((GetKeyState(VK_CONTROL) & 0x8000) && !g_app.vm_input_focused) {
                SetUiScale(g_app.ui.ui_scale + (dz > 0 ? 0.10f : -0.10f));
                return 0;
            }
            ForwardGuestMouse((float)pt.x, (float)pt.y, g_app.guest_mouse_btns, dz);
            return 0;
        }

        case WM_KEYDOWN: {
            if (g_app.editing_ram) {
                if (wp == VK_RETURN) { CommitRamEdit(); return 0; }
                if (wp == VK_ESCAPE) { g_app.editing_ram = false; g_app.toast = L"Cancelled custom RAM edit"; return 0; }
                if (wp == VK_BACK && !g_app.ram_input_text.empty()) { g_app.ram_input_text.pop_back(); return 0; }
                return 0;
            }
            bool is_ext = (lp & (1 << 24)) != 0;
            // Right-Ctrl releases seamless VM keyboard focus cleanly without trapping host mouse
            if (wp == VK_CONTROL && is_ext && g_app.vm_input_focused) {
                g_app.vm_input_focused = false;
                g_app.toast = L"Released VM keyboard focus (click inside VM viewport anytime to resume)";
                return 0;
            }
            if (!g_app.vm_input_focused) {
                if ((GetKeyState(VK_CONTROL) & 0x8000)) {
                    if (wp == VK_OEM_PLUS || wp == VK_ADD)      { SetUiScale(g_app.ui.ui_scale + 0.10f); return 0; }
                    if (wp == VK_OEM_MINUS || wp == VK_SUBTRACT){ SetUiScale(g_app.ui.ui_scale - 0.10f); return 0; }
                    if (wp == '0' || wp == VK_NUMPAD0)          { SetUiScale(1.0f); return 0; }
                }
                if (wp == VK_F11) { HandleButtonClick(BTN_FULLSCREEN); return 0; }
                if (wp == VK_F12) { HandleButtonClick(BTN_SCREENSHOT); return 0; }
                if (wp == 'K' && (GetKeyState(VK_CONTROL) & 0x8000)) {
                    g_app.show_guide = false;
                    g_app.show_palette = !g_app.show_palette;
                    return 0;
                }
                if (wp == VK_ESCAPE) { g_app.show_guide = false; g_app.show_palette = false; return 0; }
            }
            if (g_app.selected_vm >= 0 && g_app.selected_vm < (int)g_app.vms.size()) {
                auto* cur = g_app.vms[g_app.selected_vm].get();
                if (cur && cur->machine && cur->machine->GetTelemetry().running &&
                    (g_app.vm_input_focused || g_app.active_tab == ViewTab::SerialConsole)) {
                    cur->machine->SendExtendedKey((uint8_t)((lp >> 16) & 0x7F), is_ext);
                }
            }
            return 0;
        }

        case WM_KEYUP: {
            if (g_app.editing_ram) return 0;
            bool is_ext = (lp & (1 << 24)) != 0;
            if (g_app.selected_vm >= 0 && g_app.selected_vm < (int)g_app.vms.size()) {
                auto* cur = g_app.vms[g_app.selected_vm].get();
                if (cur && cur->machine && cur->machine->GetTelemetry().running &&
                    (g_app.vm_input_focused || g_app.active_tab == ViewTab::SerialConsole)) {
                    cur->machine->SendExtendedKey((uint8_t)(((lp >> 16) & 0x7F) | 0x80), is_ext);
                }
            }
            return 0;
        }

        case WM_CHAR: {
            if (g_app.editing_ram) {
                if (wp >= L'0' && wp <= L'9' && g_app.ram_input_text.size() < 5) {
                    g_app.ram_input_text.push_back((wchar_t)wp);
                }
                return 0;
            }
            if (g_app.selected_vm >= 0 && g_app.selected_vm < (int)g_app.vms.size() && wp >= 1 && wp < 128 && !g_app.show_palette) {
                auto* cur = g_app.vms[g_app.selected_vm].get();
                if (cur && cur->machine && cur->machine->GetTelemetry().running) {
                    cur->machine->SendSerialInput(std::string(1, (char)wp));
                }
            }
            return 0;
        }

        case WM_DROPFILES: {
            HDROP hd = (HDROP)wp;
            UINT cnt = DragQueryFileW(hd, 0xFFFFFFFFu, nullptr, 0);
            for (UINT i = 0; i < cnt; ++i) {
                UINT len = DragQueryFileW(hd, i, nullptr, 0);
                if (len > 0 && len < 32768) {
                    std::wstring p(len + 1, L'\0');
                    if (DragQueryFileW(hd, i, p.data(), len + 1) > 0) {
                        p.resize(len);
                        HandleDroppedPath(p);
                    }
                }
            }
            DragFinish(hd);
            return 0;
        }

        case WM_NOWARE_GUEST_DROP: {
            std::vector<std::pair<noware::dnd::DndItem, std::wstring>> batch;
            {
                std::lock_guard<std::mutex> lk(g_app.guest_drop_mtx);
                batch.swap(g_app.pending_guest_drops);
            }
            std::vector<std::wstring> clip_files;
            std::wstring last_rel;
            uint64_t total_bytes = 0;
            wchar_t prof[MAX_PATH]{};
            DWORD pn = GetEnvironmentVariableW(L"USERPROFILE", prof, MAX_PATH);
            std::filesystem::path recv_root = (pn > 0 && pn < MAX_PATH)
                ? (std::filesystem::path(prof) / L"Desktop" / L"NoWare Received")
                : std::filesystem::path(L"C:\\NoWare_Received");
            for (const auto& kv : batch) {
                const auto& item = kv.first;
                const auto& host_path = kv.second;
                if (item.is_dir) continue;
                std::error_code ec;
                std::filesystem::path mirrored = recv_root / Utf8ToW(item.rel_path);
                std::filesystem::create_directories(mirrored.parent_path(), ec);
                std::filesystem::copy_file(host_path, mirrored, std::filesystem::copy_options::overwrite_existing, ec);
                std::wstring final_p = ec ? host_path : mirrored.wstring();
                clip_files.push_back(final_p);
                g_app.last_guest_drop_path = final_p;
                last_rel = Utf8ToW(item.rel_path);
                total_bytes += item.size_bytes;
            }
            if (!clip_files.empty()) {
                SetHostClipboardFiles(hwnd, clip_files);
                if (g_app.selected_vm >= 0 && g_app.selected_vm < (int)g_app.vms.size()) {
                    g_app.shared_items = noware::features::ListVmShareItems(g_app.vms[g_app.selected_vm]->config.id);
                }
                g_app.drop_flash_frames = 150;
                g_app.toast = L"Guest -> Host Drop: received " + std::to_wstring(clip_files.size()) +
                              L" file(s) (" + last_rel + L", " + std::to_wstring(total_bytes / 1024) +
                              L" KB) -> Desktop\\NoWare Received & Host Clipboard (Ctrl+V)!";
            }
            return 0;
        }

        case WM_NOWARE_TRAY:
            if (lp == WM_LBUTTONDBLCLK || lp == WM_LBUTTONUP || lp == WM_RBUTTONUP) {
                RestoreFromTray();
            }
            return 0;

        case WM_TIMER:
            if (g_app.share_watch != INVALID_HANDLE_VALUE && WaitForSingleObject(g_app.share_watch, 0) == WAIT_OBJECT_0) {
                RefreshHostStatus();
                FindNextChangeNotification(g_app.share_watch);
            }
            RenderFrame();
            return 0;

        case WM_DESTROY:
            g_app.share_bridge.Stop();
            g_app.avi_rec.Stop();
            g_app.remote_srv.Stop();
            g_app.serial_tcp.Stop();
            if (g_app.tray_added) { Shell_NotifyIconW(NIM_DELETE, &g_app.tray_nid); g_app.tray_added = false; }
            if (g_app.share_watch != INVALID_HANDLE_VALUE) { FindCloseChangeNotification(g_app.share_watch); g_app.share_watch = INVALID_HANDLE_VALUE; }
            for (auto& vm : g_app.vms) if (vm && vm->machine) vm->machine->Stop();
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hinst, HINSTANCE, PWSTR cmdline, int show) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    OleInitialize(nullptr);
    g_app.ui = noware::share::LoadUiSettings();
    InitDefaultVms();
    // Load any saved .nwvm profiles from user library or portable USB folder
    for (const auto& savedCfg : noware::features::LoadAllSavedVmProfiles()) {
        auto vm = std::make_unique<ManagedVm>();
        vm->name = savedCfg.name;
        vm->badge = L"SAVED";
        vm->subtitle = std::to_wstring(savedCfg.memory_mb) + L" MB • " + std::to_wstring(savedCfg.vcpus) + L" vCPUs";
        vm->tip = L"Loaded from saved .nwvm profile.";
        vm->config = savedCfg;
        noware::parity::LoadSnapshotTree(vm->config.id, vm->snap_tree);
        g_app.vms.push_back(std::move(vm));
    }
    SetupShareWatcher();
    if (g_app.selected_vm >= 0 && g_app.selected_vm < (int)g_app.vms.size()) {
        g_app.shared_items = noware::features::ListVmShareItems(g_app.vms[g_app.selected_vm]->config.id);
    }
    g_app.share_bridge.SetOnGuestFileDroppedCallback([](const noware::dnd::DndItem& item, const std::wstring& host_path) {
        {
            std::lock_guard<std::mutex> lk(g_app.guest_drop_mtx);
            g_app.pending_guest_drops.emplace_back(item, host_path);
        }
        if (g_app.hwnd) PostMessageW(g_app.hwnd, WM_NOWARE_GUEST_DROP, 0, 0);
    });
    g_app.share_bridge.Start(8088);
    SyncVmSharedBridge();

    HICON hAppIcon = LoadIconW(hinst, MAKEINTRESOURCEW(IDI_NOWARE_ICON));
    WNDCLASSEXW wc{ sizeof(wc) };
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hinst;
    wc.hIcon = hAppIcon;
    wc.hIconSm = hAppIcon;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"NoWareMainWindow";
    RegisterClassExW(&wc);

    std::wstring title = std::wstring(L"NoWare v") + NOWARE_VERSION_WSTR + L" — Native KVM-Class Hypervisor & 3D Workstation";
    if (noware::features::IsPortableMode()) title += L" [PORTABLE]";
    HWND hwnd = CreateWindowExW(
        WS_EX_ACCEPTFILES, wc.lpszClassName, title.c_str(),
        WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, g_app.width, g_app.height,
        nullptr, nullptr, hinst, nullptr);
    g_app.hwnd = hwnd;
    DragAcceptFiles(hwnd, TRUE);

    // Handle command-line launched file (including "--boot <path>" from 'Boot with NoWare' context menu!)
    bool auto_boot = false;
    {
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        if (argv) {
            for (int i = 1; i < argc; ++i) {
                if (_wcsicmp(argv[i], L"--boot") == 0) {
                    auto_boot = true;
                } else if (_wcsicmp(argv[i], L"--bare-metal") == 0 && i + 1 < argc) {
                    g_app.pending_bare_metal = argv[++i];
                } else if (_wcsicmp(argv[i], L"--scale") == 0 && i + 1 < argc) {
                    int pct = _wtoi(argv[++i]);
                    if (pct >= 75 && pct <= 175) g_app.ui.ui_scale = (float)pct / 100.0f;
                } else if (_wcsicmp(argv[i], L"--isolated") == 0 && i + 1 < argc) {
                    std::wstring want = argv[++i];
                    for (int k = 0; k < (int)g_app.vms.size(); ++k) {
                        if (_wcsicmp(g_app.vms[k]->config.id.c_str(), want.c_str()) == 0) {
                            g_app.selected_vm = k;
                            break;
                        }
                    }
                } else if (GetFileAttributesW(argv[i]) != INVALID_FILE_ATTRIBUTES) {
                    HandleDroppedPath(argv[i]);
                }
            }
            LocalFree(argv);
        }
    }

    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark));
    DWORD backdrop = 2;
    DwmSetWindowAttribute(hwnd, 38, &backdrop, sizeof(backdrop));

    RECT cr{};
    GetClientRect(hwnd, &cr);
    if (cr.right > cr.left && cr.bottom > cr.top) {
        g_app.width  = std::max<UINT>(640, (UINT)(cr.right - cr.left));
        g_app.height = std::max<UINT>(480, (UINT)(cr.bottom - cr.top));
    }

    if (!InitGraphics(hwnd)) {
        MessageBoxW(hwnd, L"Failed to initialize Direct3D 11 / Direct2D 1.1 graphics.", L"NoWare", MB_ICONERROR);
        return 1;
    }

    ShowWindow(hwnd, show);
    UpdateWindow(hwnd);
    if (!auto_boot && g_app.pending_bare_metal.empty()) {
        // v2.7.0: first-run wizard once (skip = never re-nag), then the
        // opt-in background update check (only if user enabled it).
        RunFirstRunWizard(false);
        noware::beginner::WizardState wst;
        if (noware::beginner::LoadWizardState(
                noware::beginner::DefaultWizardStatePath(), &wst) &&
            wst.update_opt_in)
            RunUpdateCheckAsync(true);
    }
    SetTimer(hwnd, 1, 16, nullptr);
    if (auto_boot) {
        HandleButtonClick(BTN_POWER_TOGGLE);
    }
    if (!g_app.pending_bare_metal.empty() && !g_app.vms.empty()) {
        // "Boot as Bare Metal with NoWare" context menu: strict, read-only.
        g_app.toast = L"\U0001F5A5 Bare Metal Boot: booting like a real PC (strict, "
                      L"read-only + overlay, real disk never written)\u2026";
        RunLiveHardwareTestAsync(g_app.vms[0]->config, g_app.pending_bare_metal,
                                 noware::livehw::HardwareProfile::StrictBareMetal, true);
    }

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    OleUninitialize();
    return 0;
}
