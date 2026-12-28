// NoWare Userspace Guest Agent (Zero Kernel-Driver Signing Required!)
// Runs inside Windows 11/10/Server/WinPE/XP guests to provide:
//  1. Seamless absolute mouse & click sync from NoWare host (/api/mouse)
//  2. Bidirectional Host <-> Guest clipboard sync (/api/clipboard)
//  3. Full Bidirectional Host <-> Guest Drag-and-Drop:
//     - Host -> Guest: polls /api/dnd/host-to-guest?since=<seq> (multi-file &
//       recursive folders -> Desktop\NoWare Shared\ + Guest CF_HDROP clipboard)
//     - Guest -> Host: watches Desktop\NoWare Shared\To Host\ AND Guest Explorer
//       CF_HDROP clipboard, pushing files/folders to /api/dnd/guest-to-host
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winnetwk.h>
#include <shellapi.h>
#include <shlobj.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "mpr.lib")
#pragma comment(lib, "shell32.lib")

namespace fs = std::filesystem;

static std::string g_host = "10.0.2.2";
static uint16_t    g_port = 8088;

static std::string UrlEncodePath(const std::string& rel) {
    static const char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(rel.size() + 16);
    for (unsigned char c : rel) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' ||
            c == '.' || c == '~' || c == '/') {
            out.push_back((char)c);
        } else {
            out.push_back('%');
            out.push_back(kHex[(c >> 4) & 0xF]);
            out.push_back(kHex[c & 0xF]);
        }
    }
    return out;
}

static std::string UrlDecodePath(const std::string& enc) {
    auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
        if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
        return -1;
    };
    std::string out;
    out.reserve(enc.size());
    for (size_t i = 0; i < enc.size(); ++i) {
        if (enc[i] == '%' && i + 2 < enc.size()) {
            int hi = hex(enc[i + 1]), lo = hex(enc[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back((char)((hi << 4) | lo));
                i += 2;
                continue;
            }
        } else if (enc[i] == '+') {
            out.push_back(' ');
            continue;
        }
        out.push_back(enc[i]);
    }
    return out;
}

static std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

static std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

static bool HttpRequest(const char* method, const std::string& path,
                        const std::string& body, std::string& out_body,
                        const char* content_type = "application/octet-stream") {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return false;
    DWORD tv = 3000;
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

    char hdr[2048]{};
    int n = std::snprintf(hdr, sizeof(hdr),
        "%s %s HTTP/1.1\r\nHost: %s:%u\r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
        method, path.c_str(), g_host.c_str(), (unsigned)g_port, content_type, body.size());
    send(s, hdr, n, 0);
    size_t sent = 0;
    while (sent < body.size()) {
        int chunk = (int)std::min<size_t>(body.size() - sent, 65536);
        int w = send(s, body.data() + sent, chunk, 0);
        if (w <= 0) break;
        sent += (size_t)w;
    }

    std::string resp;
    char buf[8192];
    int r = 0;
    while ((r = recv(s, buf, sizeof(buf), 0)) > 0) resp.append(buf, r);
    closesocket(s);

    size_t sep = resp.find("\r\n\r\n");
    if (sep == std::string::npos) return false;
    std::string status_line = resp.substr(0, resp.find("\r\n"));
    if (status_line.find(" 200 ") == std::string::npos &&
        status_line.find(" 201 ") == std::string::npos &&
        status_line.find(" 204 ") == std::string::npos) {
        return false;
    }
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
            out = WideToUtf8(ws);
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return out;
}

static std::vector<std::wstring> GetGuestClipboardFiles() {
    std::vector<std::wstring> files;
    if (!OpenClipboard(nullptr)) return files;
    HDROP hd = static_cast<HDROP>(GetClipboardData(CF_HDROP));
    if (hd) {
        UINT cnt = DragQueryFileW(hd, 0xFFFFFFFFu, nullptr, 0);
        for (UINT i = 0; i < cnt && i < 64; ++i) {
            UINT len = DragQueryFileW(hd, i, nullptr, 0);
            if (len > 0 && len < 4096) {
                std::wstring p(len + 1, L'\0');
                if (DragQueryFileW(hd, i, p.data(), len + 1) > 0) {
                    p.resize(len);
                    files.push_back(std::move(p));
                }
            }
        }
    }
    CloseClipboard();
    return files;
}

static void SetGuestClipboardFiles(const std::vector<std::wstring>& paths) {
    if (paths.empty()) return;
    size_t chars = 1; // double-NUL terminator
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
    if (OpenClipboard(nullptr)) {
        EmptyClipboard();
        SetClipboardData(CF_HDROP, hg);
        CloseClipboard();
    } else {
        GlobalFree(hg);
    }
}

static void SetGuestClipboardUtf8(const std::string& utf8) {
    std::wstring w = Utf8ToWide(utf8);
    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, (w.size() + 1) * sizeof(wchar_t));
    if (!hg) return;
    wchar_t* dst = static_cast<wchar_t*>(GlobalLock(hg));
    std::memcpy(dst, w.c_str(), (w.size() + 1) * sizeof(wchar_t));
    GlobalUnlock(hg);
    if (OpenClipboard(nullptr)) {
        EmptyClipboard();
        SetClipboardData(CF_UNICODETEXT, hg);
        CloseClipboard();
    } else {
        GlobalFree(hg);
    }
}

static fs::path GetDesktopDropDir() {
    wchar_t prof[MAX_PATH]{};
    DWORD n = GetEnvironmentVariableW(L"USERPROFILE", prof, MAX_PATH);
    fs::path dir = (n > 0 && n < MAX_PATH)
        ? (fs::path(prof) / L"Desktop" / L"NoWare Shared")
        : fs::path(L"C:\\NoWare_Shared");
    std::error_code ec;
    fs::create_directories(dir, ec);
    return dir;
}

static fs::path GetGuestToHostOutboxDir() {
    fs::path outbox = GetDesktopDropDir() / L"To Host";
    std::error_code ec;
    fs::create_directories(outbox, ec);
    return outbox;
}

static bool UploadGuestPathToHost(const fs::path& src, const std::string& rel_prefix) {
    std::error_code ec;
    if (!fs::exists(src, ec)) return false;
    std::string base = WideToUtf8(src.filename().wstring());
    if (base.empty()) return false;
    std::string rel = rel_prefix.empty() ? base : (rel_prefix + "/" + base);

    if (fs::is_directory(src, ec)) {
        std::string ack;
        HttpRequest("POST", "/api/dnd/guest-to-host?dir=1&path=" + UrlEncodePath(rel), "", ack);
        for (auto it = fs::directory_iterator(src, fs::directory_options::skip_permission_denied, ec);
             !ec && it != fs::directory_iterator(); it.increment(ec)) {
            UploadGuestPathToHost(it->path(), rel);
        }
        return true;
    }

    if (!fs::is_regular_file(src, ec)) return false;
    uint64_t sz = fs::file_size(src, ec);
    if (ec || sz > 64ULL * 1024 * 1024) return false; // 64 MiB cap per single dragged file

    std::ifstream f(src, std::ios::binary);
    if (!f) return false;
    std::string payload((size_t)sz, '\0');
    if (sz > 0) f.read(payload.data(), (std::streamsize)sz);

    std::string ack;
    bool ok = HttpRequest("POST", "/api/dnd/guest-to-host?path=" + UrlEncodePath(rel), payload, ack);
    if (ok) {
        std::printf("[NoWare Guest Agent] Guest -> Host Drop uploaded: %s (%llu B)\n",
                    rel.c_str(), (unsigned long long)sz);
    }
    return ok;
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
    std::printf("NoWare Guest Agent v2.13.0 active -> http://%s:%u (Mouse + Clipboard + Bidirectional Drag-and-Drop)\n",
                g_host.c_str(), (unsigned)g_port);
    if (auto_map) AutoMapSharedNetworkDrive();

    fs::path drop_dir = GetDesktopDropDir();
    fs::path outbox_dir = GetGuestToHostOutboxDir();

    uint64_t last_mouse_seq = 0;
    uint32_t last_buttons = 0;
    uint64_t last_clip_seq = 0;
    DWORD    last_guest_clip_seq = GetClipboardSequenceNumber();
    uint64_t last_h2g_seq = 0;
    std::map<std::wstring, std::pair<uint64_t, int64_t>> outbox_seen;
    std::set<std::wstring> received_from_host;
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

        // 2. Every ~320 ms sync Host <-> Guest clipboard and Bidirectional Drag-and-Drop
        if ((++tick % 20) == 0) {
            DWORD cur_clip = GetClipboardSequenceNumber();
            if (cur_clip != last_guest_clip_seq) {
                last_guest_clip_seq = cur_clip;
                // Guest -> Host CF_HDROP (files copied/dragged in Guest Explorer)
                auto cfiles = GetGuestClipboardFiles();
                if (!cfiles.empty()) {
                    for (const auto& cf : cfiles) {
                        if (received_from_host.count(cf)) continue;
                        UploadGuestPathToHost(fs::path(cf), "");
                    }
                } else {
                    std::string txt = GetGuestClipboardUtf8();
                    if (!txt.empty()) {
                        std::string ack;
                        HttpRequest("POST", "/api/clipboard", txt, ack, "text/plain; charset=utf-8");
                    }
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

            // 3. Host -> Guest Bidirectional Drag-and-Drop queue (multi-file & recursive folders)
            std::string h2g_resp;
            if (HttpRequest("GET", "/api/dnd/host-to-guest?since=" + std::to_string(last_h2g_seq), "", h2g_resp) &&
                !h2g_resp.empty()) {
                std::vector<std::wstring> staged_batch;
                std::istringstream iss(h2g_resp);
                std::string line;
                while (std::getline(iss, line)) {
                    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
                    if (line.empty()) continue;
                    size_t t1 = line.find('\t');
                    size_t t2 = (t1 == std::string::npos) ? std::string::npos : line.find('\t', t1 + 1);
                    size_t t3 = (t2 == std::string::npos) ? std::string::npos : line.find('\t', t2 + 1);
                    if (t1 == std::string::npos || t2 == std::string::npos || t3 == std::string::npos) continue;
                    uint64_t seq = std::strtoull(line.c_str(), nullptr, 10);
                    bool is_dir = (line[t1 + 1] == 'D' || line[t1 + 1] == 'd');
                    std::string rel_enc = line.substr(t3 + 1);
                    std::string rel = UrlDecodePath(rel_enc);
                    if (seq <= last_h2g_seq || rel.empty() || rel.find("..") != std::string::npos) continue;
                    last_h2g_seq = seq;

                    fs::path dst = drop_dir / Utf8ToWide(rel);
                    std::error_code ec;
                    if (is_dir) {
                        fs::create_directories(dst, ec);
                    } else {
                        fs::create_directories(dst.parent_path(), ec);
                        std::string fdata;
                        if (HttpRequest("GET", "/files/" + UrlEncodePath(rel), "", fdata)) {
                            std::ofstream fp(dst, std::ios::binary | std::ios::trunc);
                            if (fp) {
                                if (!fdata.empty()) fp.write(fdata.data(), (std::streamsize)fdata.size());
                                fp.close();
                                staged_batch.push_back(dst.wstring());
                                received_from_host.insert(dst.wstring());
                                std::printf("[NoWare Guest Agent] Host -> Guest Drop received: %s (%zu B)\n",
                                            rel.c_str(), fdata.size());
                            }
                        }
                    }
                }
                if (!staged_batch.empty()) {
                    SetGuestClipboardFiles(staged_batch);
                    last_guest_clip_seq = GetClipboardSequenceNumber();
                }
            }

            // 4. Guest -> Host Outbox watcher (Desktop\NoWare Shared\To Host\)
            std::error_code ec;
            for (auto it = fs::recursive_directory_iterator(
                     outbox_dir, fs::directory_options::skip_permission_denied, ec);
                 !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
                if (!it->is_regular_file(ec)) continue;
                fs::path p = it->path();
                uint64_t sz = it->file_size(ec);
                auto wt = it->last_write_time(ec).time_since_epoch().count();
                if (ec) continue;
                auto key = p.wstring();
                auto found = outbox_seen.find(key);
                if (found != outbox_seen.end() && found->second.first == sz && found->second.second == (int64_t)wt) {
                    continue;
                }
                fs::path rel_p = fs::relative(p, outbox_dir, ec);
                if (ec) continue;
                std::string rel_u8 = WideToUtf8(rel_p.wstring());
                for (char& c : rel_u8) if (c == '\\') c = '/';
                if (sz <= 64ULL * 1024 * 1024) {
                    std::ifstream f(p, std::ios::binary);
                    if (f) {
                        std::string payload((size_t)sz, '\0');
                        if (sz > 0) f.read(payload.data(), (std::streamsize)sz);
                        std::string ack;
                        if (HttpRequest("POST", "/api/dnd/guest-to-host?path=" + UrlEncodePath(rel_u8), payload, ack)) {
                            outbox_seen[key] = { sz, (int64_t)wt };
                            std::printf("[NoWare Guest Agent] Guest -> Host Outbox sent: %s (%llu B)\n",
                                        rel_u8.c_str(), (unsigned long long)sz);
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
