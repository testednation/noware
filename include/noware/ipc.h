#pragma once

#include <cstdint>

namespace noware::ipc {

inline constexpr wchar_t kControlPipeName[] = L"\\\\.\\pipe\\noware-vmm-ctl";
inline constexpr wchar_t kVsockPipePrefix[] = L"\\\\.\\pipe\\noware-vsock-";
inline constexpr uint16_t kDefaultVsockTcpPort = 51900; // Localhost loopback fallback for cross-arch x86/x64 shims

// Simple binary/JSON framed IPC header over named pipe
struct MsgHeader {
    uint32_t magic;   // 'NWM1' = 0x314D574E
    uint32_t type;    // Command ID
    uint32_t payload_len;
    uint32_t status;  // 0 = OK, otherwise Win32/HRESULT error
};

inline constexpr uint32_t kMsgMagic = 0x314D574Eu;

enum MsgType : uint32_t {
    MSG_PING              = 1,
    MSG_CREATE_VM         = 2,
    MSG_START_VM          = 3,
    MSG_STOP_VM           = 4,
    MSG_QUERY_VM          = 5,
    MSG_LIST_VMS          = 6,
    MSG_HOTPLUG_DISK      = 7,
    MSG_UNPLUG_DISK       = 8,
    MSG_VSOCK_CONNECT     = 20, // Host connects to guest CID:port
    MSG_VSOCK_BIND        = 21, // Host listens on port for guest connect
};

// Lightweight Vsock handshake frame sent at the start of a bridged TCP/Pipe stream
struct VsockHandshake {
    uint32_t magic;      // 'NWVS' = 0x5356574E
    uint32_t op;         // 1 = CONNECT (host->guest), 2 = LISTEN (host accepts guest)
    uint32_t cid;        // Guest CID (0 = active default VM)
    uint32_t port;       // Vsock port (e.g. 50000 for WSL lxinit)
};

inline constexpr uint32_t kVsockMagic = 0x5356574Eu;

} // namespace noware::ipc
