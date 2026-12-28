#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include <mutex>
#include <atomic>
#include <thread>
#include <functional>
#include "noware/drag_drop.h"

namespace noware::share {

struct LinkedFolder {
    std::string  name;
    std::wstring host_path;
    bool         read_only = false;
    bool         auto_mount = true;
};

struct UiSettings {
    float ui_scale = 1.0f;          // 0.75 .. 1.75
    float sidebar_width = 276.0f;   // draggable left splitter (180 .. 460)
    float inspector_width = 290.0f; // draggable right splitter (200 .. 480)
    bool  drop_folder_links = true; // true = link folder in-place, false = copy into share
};

// Persistent UI scale, splitters, and drop-mode preferences
UiSettings LoadUiSettings();
bool       SaveUiSettings(const UiSettings& s);

// Driverless Live FAT32 Share Drive generator (readable by Windows 11/Server 2025/WinPE/XP, macOS & Linux with ZERO drivers!)
// Packs VM share dir + linked host folders + auto-map scripts (Win/macOS/Linux) + noware-guest-agent.exe into MBR + FAT32.
bool BuildFat32ShareImage(
    const std::wstring& out_img_path,
    const std::wstring& vm_share_dir,
    const std::vector<LinkedFolder>& linked_folders,
    const std::wstring& guest_agent_exe_path,
    uint32_t size_mb = 36,
    uint32_t* out_file_count = nullptr,
    std::string* err = nullptr);

// Native Apple macOS UDIF (.dmg with authentic 'koly' trailer + XML 'mish' blkx) Shared Drive builder!
// Mounts natively in macOS Finder / hdiutil AND inside NoWare's universal disk engine!
bool BuildMacOsDmgShareImage(
    const std::wstring& out_dmg_path,
    const std::wstring& vm_share_dir,
    const std::vector<LinkedFolder>& linked_folders,
    const std::wstring& guest_agent_exe_path,
    uint32_t size_mb = 36,
    uint32_t* out_file_count = nullptr,
    std::string* err = nullptr);

// Built-in HTTP + WebDAV (RFC 4918) + Guest Agent Bridge Server (default port 8088)
// Enables:
//  - Driverless Windows/Linux WebDAV share: http://10.0.2.2:8088 (or 127.0.0.1:8088)
//  - Seamless absolute mouse sync (/api/mouse)
//  - Bidirectional Host <-> Guest clipboard (/api/clipboard)
//  - Full Bidirectional Host <-> Guest Drag-and-Drop (/api/dnd/host-to-guest,
//    /api/dnd/guest-to-host, /api/dnd/mode, plus legacy /api/drop)
class SharedBridgeServer {
public:
    SharedBridgeServer() = default;
    ~SharedBridgeServer() { Stop(); }

    bool Start(uint16_t port = 8088);
    void Stop();
    bool IsRunning() const { return running_.load(); }
    uint16_t Port() const { return port_; }

    void SetActiveVmShare(const std::wstring& vm_share_dir, const std::vector<LinkedFolder>& linked_folders);
    void PushMouse(uint16_t abs_x, uint16_t abs_y, uint8_t buttons, int wheel);
    void SetHostClipboard(const std::string& utf8);
    void SetOnGuestClipboardCallback(std::function<void(const std::string&)> cb);

    // Bidirectional Drag-and-Drop control & multi-file/folder queue
    void SetDragDropPolicy(noware::dnd::DndPolicy policy);
    noware::dnd::DndPolicy GetDragDropPolicy() const;
    uint64_t QueueHostToGuestDrop(const std::string& rel_path, bool is_dir = false, uint64_t size_bytes = 0);
    void NotifyFileDropped(const std::string& filename); // backwards-compatible wrapper
    void SetOnGuestFileDroppedCallback(std::function<void(const noware::dnd::DndItem&, const std::wstring&)> cb);
    std::vector<noware::dnd::DndItem> PollGuestToHostDrops(uint64_t since_seq) const;

private:
    void ListenLoop();
    void HandleClient(uintptr_t client_sock);
    std::wstring ResolveSharedPath(const std::string& rel_url, bool* out_read_only = nullptr);

    std::atomic<bool> running_{false};
    uint16_t port_ = 8088;
    uintptr_t listen_sock_ = ~uintptr_t(0);
    std::thread thread_;

    std::mutex mtx_;
    std::wstring share_dir_;
    std::vector<LinkedFolder> linked_;
    uint64_t mouse_seq_ = 0;
    uint16_t mouse_x_ = 32768, mouse_y_ = 32768;
    uint8_t  mouse_btns_ = 0;
    int      mouse_wheel_ = 0;
    uint64_t clip_seq_ = 0;
    std::string clip_text_;
    std::function<void(const std::string&)> on_guest_clip_;
    std::function<void(const noware::dnd::DndItem&, const std::wstring&)> on_guest_drop_;
    noware::dnd::DragDropQueue dnd_queue_;
    uint64_t drop_seq_ = 0;
    std::string drop_filename_;
};

} // namespace noware::share
