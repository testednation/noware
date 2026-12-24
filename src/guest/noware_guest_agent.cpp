// NoWare Userspace Guest Agent (Zero Kernel-Driver Signing Required!)
// Runs inside Windows 11/10/Server/WinPE/XP guests to provide:
//  1. Seamless absolute mouse & click sync from NoWare host (/api/mouse)
//  2. Bidirectional Host <-> Guest clipboard sync (/api/clipboard)
//  3. Live Drag-and-Drop & Shared Folder sync directly to Guest Desktop (/api/files)
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winnetwk.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <cstdint>

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "mpr.lib")

static std::string g_host = "10.0.2.2";
static uint16_t    g_port = 8088;

static bool HttpRequest(const char* method, const std::string& path,
                        const std::string& body, std::string& out_body,
                        const char* content_type = "text/plain") {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return false;
    DWORD tv = 1500;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));

    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(g_port);
    sa.sin_addr.s_addr = inet_addr(g_host.c_str());
    if (connect(s, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) != 0) {
        closesocket(s);
        return false;
    }

    char hdr[1024]{};
    int n = std::snprintf(hdr, sizeof(hdr),
        "%s %s HTTP/1.1\r\nHost: %s:%u\r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
        method, path.c_str(), g_host.c_str(), (unsigned)g_port, content_type, body.size());
    send(s, hdr, n, 0);
    if (!body.empty()) send(s, body.data(), (int)body.size(), 0);

    std::string resp;
    char buf[4096];
    int r = 0;
    while ((r = recv(s, buf, sizeof(buf), 0)) > 0) resp.append(buf, r);
    closesocket(s);

    size_t sep = resp.find("\r\n\r\n");
    if (sep == std::string::npos) return false;
    if (resp.find(" 200 ") == std::string::npos && resp.find(" 201 ") == std::string::npos &&
        resp.find(" 204 ") == std::string::npos) return false;
    out_body = resp.substr(sep + 4);
    return true;
}

static std::string GetGuestClipboardUtf8() {
    if (!OpenClipboard(nullptr)) return {};
    std::string out;
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    if (h) {
        const wchar_t* ws = static_cast<const wchar_t*>(GlobalLock(h));
        if (ws) {
            int n = WideCharToMultiByte(CP_UTF8, 0, ws, -1, nullptr, 0, nullptr, nullptr);
            if (n > 1) {
                out.resize(n - 1);
                WideCharToMultiByte(CP_UTF8, 0, ws, -1, out.data(), n - 1, nullptr, nullptr);
            }
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return out;
}

static void SetGuestClipboardUtf8(const std::string& utf8) {
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, nullptr, 0);
    if (n <= 0) return;
    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, (size_t)n * sizeof(wchar_t));
    if (!hg) return;
    wchar_t* dst = static_cast<wchar_t*>(GlobalLock(hg));
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, dst, n);
    GlobalUnlock(hg);
    if (OpenClipboard(nullptr)) {
        EmptyClipboard();
        SetClipboardData(CF_UNICODETEXT, hg);
        CloseClipboard();
    } else {
        GlobalFree(hg);
    }
}

static std::string GetDesktopDropDir() {
    char prof[MAX_PATH]{};
    DWORD n = GetEnvironmentVariableA("USERPROFILE", prof, MAX_PATH);
    std::string dir = (n > 0) ? (std::string(prof) + "\\Desktop\\NoWare Shared") : "C:\\NoWare_Shared";
    CreateDirectoryA(dir.c_str(), nullptr);
    return dir;
}

static char AutoMapSharedNetworkDrive() {
    // Automatically maps Z: (or first available letter Y..M) to NoWare's live WebDAV R/W share!
    char remote[128]{};
    std::snprintf(remote, sizeof(remote), "http://%s:%u", g_host.c_str(), (unsigned)g_port);
    DWORD drives = GetLogicalDrives();
    for (char letter = 'Z'; letter >= 'M'; --letter) {
        if (drives & (1u << (letter - 'A'))) continue;
        char local[4] = { letter, ':', 0, 0 };
        NETRESOURCEA nr{};
        nr.dwType = RESOURCETYPE_DISK;
        nr.lpLocalName = local;
        nr.lpRemoteName = remote;
        DWORD rc = WNetAddConnection2A(&nr, nullptr, nullptr, 0);
        if (rc == NO_ERROR) {
            std::printf("[NoWare Guest Agent] Auto-mapped live R/W Shared Drive %s -> %s\n", local, remote);
            return letter;
        }
        // Fallback: try WebClient UNC syntax \\10.0.2.2@8088\DavWWWRoot
        char unc[128]{};
        std::snprintf(unc, sizeof(unc), "\\\\%s@%u\\DavWWWRoot", g_host.c_str(), (unsigned)g_port);
        nr.lpRemoteName = unc;
        if (WNetAddConnection2A(&nr, nullptr, nullptr, 0) == NO_ERROR) {
            std::printf("[NoWare Guest Agent] Auto-mapped live R/W Shared Drive %s -> %s\n", local, unc);
            return letter;
        }
        break;
    }
    return 0;
}

int main(int argc, char** argv) {
    bool auto_map = true;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--host") == 0 && i + 1 < argc) g_host = argv[++i];
        else if (std::strcmp(argv[i], "--port") == 0 && i + 1 < argc) g_port = (uint16_t)std::atoi(argv[++i]);
        else if (std::strcmp(argv[i], "--no-map") == 0) auto_map = false;
        else if (std::strcmp(argv[i], "--once") == 0) {
            WSADATA wsa{}; WSAStartup(MAKEWORD(2, 2), &wsa);
            std::string body;
            bool ok = HttpRequest("GET", "/api/ping", "", body);
            std::printf("NoWare Guest Agent probe (%s:%u): %s (%s)\n", g_host.c_str(), (unsigned)g_port, ok ? "CONNECTED" : "OFFLINE", body.c_str());
            WSACleanup();
            return ok ? 0 : 1;
        }
    }

    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    std::printf("NoWare Guest Agent v2.12.2 active -> http://%s:%u (Seamless Mouse + Clipboard + Auto-Mapped Share)\n",
                g_host.c_str(), (unsigned)g_port);
    if (auto_map) AutoMapSharedNetworkDrive();

    uint64_t last_mouse_seq = 0;
    uint32_t last_buttons = 0;
    uint64_t last_clip_seq = 0;
    DWORD    last_guest_clip_seq = GetClipboardSequenceNumber();
    uint64_t last_drop_seq = 0;
    int tick = 0;

    while (true) {
        // 1. Poll host seamless absolute mouse (~60 Hz when moving/clicking)
        std::string mresp;
        if (HttpRequest("GET", "/api/mouse", "", mresp)) {
            unsigned long long seq = 0;
            unsigned x = 0, y = 0, btns = 0;
            int wh = 0;
            if (std::sscanf(mresp.c_str(), "%llu %u %u %u %d", &seq, &x, &y, &btns, &wh) >= 4 && seq != last_mouse_seq) {
                last_mouse_seq = seq;
                DWORD flags = MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_MOVE;
                if ((btns & 1) && !(last_buttons & 1)) flags |= MOUSEEVENTF_LEFTDOWN;
                if (!(btns & 1) && (last_buttons & 1)) flags |= MOUSEEVENTF_LEFTUP;
                if ((btns & 2) && !(last_buttons & 2)) flags |= MOUSEEVENTF_RIGHTDOWN;
                if (!(btns & 2) && (last_buttons & 2)) flags |= MOUSEEVENTF_RIGHTUP;
                if ((btns & 4) && !(last_buttons & 4)) flags |= MOUSEEVENTF_MIDDLEDOWN;
                if (!(btns & 4) && (last_buttons & 4)) flags |= MOUSEEVENTF_MIDDLEUP;
                DWORD mdata = 0;
                if (wh != 0) { flags |= MOUSEEVENTF_WHEEL; mdata = (DWORD)(wh * WHEEL_DELTA); }
                mouse_event(flags, x, y, mdata, 0);
                last_buttons = btns;
            }
        }

        // 2. Every ~500 ms sync Host <-> Guest clipboard and newly dropped files
        if ((++tick % 20) == 0) {
            DWORD cur_clip = GetClipboardSequenceNumber();
            if (cur_clip != last_guest_clip_seq) {
                last_guest_clip_seq = cur_clip;
                std::string txt = GetGuestClipboardUtf8();
                if (!txt.empty()) {
                    std::string ack;
                    HttpRequest("POST", "/api/clipboard", txt, ack);
                }
            } else {
                std::string cresp;
                if (HttpRequest("GET", "/api/clipboard", "", cresp)) {
                    size_t nl = cresp.find('\n');
                    if (nl != std::string::npos) {
                        uint64_t seq = std::strtoull(cresp.c_str(), nullptr, 10);
                        if (seq > last_clip_seq) {
                            last_clip_seq = seq;
                            SetGuestClipboardUtf8(cresp.substr(nl + 1));
                            last_guest_clip_seq = GetClipboardSequenceNumber();
                        }
                    }
                }
            }

            // Pull latest host-dropped file notification into Desktop\NoWare Shared
            std::string dresp;
            if (HttpRequest("GET", "/api/drop", "", dresp)) {
                size_t nl = dresp.find('\n');
                if (nl != std::string::npos) {
                    uint64_t seq = std::strtoull(dresp.c_str(), nullptr, 10);
                    std::string fname = dresp.substr(nl + 1);
                    while (!fname.empty() && (fname.back() == '\r' || fname.back() == '\n')) fname.pop_back();
                    if (seq > last_drop_seq && !fname.empty()) {
                        last_drop_seq = seq;
                        std::string fdata;
                        if (HttpRequest("GET", "/files/" + fname, "", fdata)) {
                            std::string dst = GetDesktopDropDir() + "\\" + fname;
                            FILE* fp = std::fopen(dst.c_str(), "wb");
                            if (fp) {
                                if (!fdata.empty()) std::fwrite(fdata.data(), 1, fdata.size(), fp);
                                std::fclose(fp);
                            }
                        }
                    }
                }
            }
        }
        Sleep(16);
    }
    WSACleanup();
    return 0;
}
