// NoWare Native macOS Guest Agent (Zero Kernel Extensions / Zero kext Signing Required!)
// Runs natively inside macOS guests (Intel & Apple Silicon) to provide:
//  1. Automatic /Volumes/NoWareShare WebDAV drive mounting (http://10.0.2.2:8088)
//  2. Seamless absolute mouse & click sync via Quartz CoreGraphics (CGEventPost)
//  3. Bidirectional Host <-> macOS Guest clipboard sync (pbcopy / pbpaste)
//  4. Live Drag-and-Drop file delivery directly to ~/Desktop/NoWare Shared
#ifdef __APPLE__
#include <ApplicationServices/ApplicationServices.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

static std::string g_host = "10.0.2.2";
static uint16_t    g_port = 8088;

static bool HttpRequest(const char* method, const std::string& path,
                        const std::string& body, std::string& out_body,
                        const char* content_type = "text/plain") {
    int s = ::socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return false;
    timeval tv{ 1, 500000 };
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(g_port);
    sa.sin_addr.s_addr = inet_addr(g_host.c_str());
    if (::connect(s, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) != 0) {
        ::close(s);
        return false;
    }

    char hdr[1024]{};
    int n = std::snprintf(hdr, sizeof(hdr),
        "%s %s HTTP/1.1\r\nHost: %s:%u\r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
        method, path.c_str(), g_host.c_str(), (unsigned)g_port, content_type, body.size());
    ::send(s, hdr, (size_t)n, 0);
    if (!body.empty()) ::send(s, body.data(), body.size(), 0);

    std::string resp;
    char buf[4096];
    ssize_t r = 0;
    while ((r = ::recv(s, buf, sizeof(buf), 0)) > 0) resp.append(buf, (size_t)r);
    ::close(s);

    size_t sep = resp.find("\r\n\r\n");
    if (sep == std::string::npos) return false;
    if (resp.find(" 200 ") == std::string::npos && resp.find(" 201 ") == std::string::npos) return false;
    out_body = resp.substr(sep + 4);
    return true;
}

static std::string RunCmdCapture(const char* cmd) {
    FILE* fp = popen(cmd, "r");
    if (!fp) return {};
    std::string out;
    char buf[1024];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), fp)) > 0) out.append(buf, n);
    pclose(fp);
    return out;
}

static void SetMacClipboard(const std::string& text) {
    FILE* fp = popen("/usr/bin/pbcopy", "w");
    if (!fp) return;
    if (!text.empty()) std::fwrite(text.data(), 1, text.size(), fp);
    pclose(fp);
}

static void AutoMountMacWebDav() {
    char cmd[512]{};
    std::snprintf(cmd, sizeof(cmd),
        "osascript -e 'mount volume \"http://%s:%u\"' >/dev/null 2>&1 || "
        "(mkdir -p /Volumes/NoWareShare && mount_webdav -i http://%s:%u /Volumes/NoWareShare) >/dev/null 2>&1",
        g_host.c_str(), (unsigned)g_port, g_host.c_str(), (unsigned)g_port);
    int rc = std::system(cmd);
    if (rc == 0) {
        std::printf("[NoWare macOS Guest Agent] Auto-mounted live Shared Drive -> /Volumes/NoWareShare\n");
    }
}

static std::string GetMacDesktopDropDir() {
    const char* home = std::getenv("HOME");
    std::string dir = home ? (std::string(home) + "/Desktop/NoWare Shared") : "/tmp/NoWare_Shared";
    mkdir(dir.c_str(), 0755);
    return dir;
}

int main(int argc, char** argv) {
    bool auto_map = true;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--host") == 0 && i + 1 < argc) g_host = argv[++i];
        else if (std::strcmp(argv[i], "--port") == 0 && i + 1 < argc) g_port = (uint16_t)std::atoi(argv[++i]);
        else if (std::strcmp(argv[i], "--no-map") == 0) auto_map = false;
        else if (std::strcmp(argv[i], "--once") == 0) {
            std::string body;
            bool ok = HttpRequest("GET", "/api/ping", "", body);
            std::printf("NoWare macOS Guest Agent (%s:%u): %s (%s)\n", g_host.c_str(), (unsigned)g_port, ok ? "CONNECTED" : "OFFLINE", body.c_str());
            return ok ? 0 : 1;
        }
    }

    std::printf("NoWare macOS Guest Agent v2.12.1 active -> http://%s:%u\n", g_host.c_str(), (unsigned)g_port);
    if (auto_map) AutoMountMacWebDav();

    uint64_t last_mouse_seq = 0, last_clip_seq = 0, last_drop_seq = 0;
    uint32_t last_btns = 0;
    std::string last_mac_clip = RunCmdCapture("/usr/bin/pbpaste");
    int tick = 0;

    while (true) {
        // 1. Seamless absolute mouse + clicks + scroll wheel via Quartz CoreGraphics
        std::string mresp;
        if (HttpRequest("GET", "/api/mouse", "", mresp)) {
            unsigned long long seq = 0;
            unsigned ax = 0, ay = 0, btns = 0;
            int wheel = 0;
            if (std::sscanf(mresp.c_str(), "%llu %u %u %u %d", &seq, &ax, &ay, &btns, &wheel) >= 4 && seq != last_mouse_seq) {
                last_mouse_seq = seq;
                CGRect bounds = CGDisplayBounds(CGMainDisplayID());
                CGPoint pt = CGPointMake(bounds.origin.x + ((double)ax / 65535.0) * bounds.size.width,
                                         bounds.origin.y + ((double)ay / 65535.0) * bounds.size.height);
                CGEventType et = (btns & 1) ? kCGEventLeftMouseDragged : kCGEventMouseMoved;
                CGMouseButton mb = kCGMouseButtonLeft;
                if ((btns & 1) && !(last_btns & 1)) { et = kCGEventLeftMouseDown; mb = kCGMouseButtonLeft; }
                else if (!(btns & 1) && (last_btns & 1)) { et = kCGEventLeftMouseUp; mb = kCGMouseButtonLeft; }
                else if ((btns & 2) && !(last_btns & 2)) { et = kCGEventRightMouseDown; mb = kCGMouseButtonRight; }
                else if (!(btns & 2) && (last_btns & 2)) { et = kCGEventRightMouseUp; mb = kCGMouseButtonRight; }
                if (CGEventRef ev = CGEventCreateMouseEvent(nullptr, et, pt, mb)) {
                    CGEventPost(kCGHIDEventTap, ev);
                    CFRelease(ev);
                }
                if (wheel != 0) {
                    if (CGEventRef sev = CGEventCreateScrollWheelEvent(nullptr, kCGScrollEventUnitLine, 1, wheel * 3)) {
                        CGEventPost(kCGHIDEventTap, sev);
                        CFRelease(sev);
                    }
                }
                last_btns = btns;
            }
        }

        // 2. Bidirectional Host <-> macOS Guest clipboard + live Desktop drag-and-drop
        if ((++tick % 20) == 0) {
            std::string cur_clip = RunCmdCapture("/usr/bin/pbpaste");
            if (cur_clip != last_mac_clip) {
                last_mac_clip = cur_clip;
                std::string ack;
                HttpRequest("POST", "/api/clipboard", cur_clip, ack);
            } else {
                std::string cresp;
                if (HttpRequest("GET", "/api/clipboard", "", cresp)) {
                    size_t nl = cresp.find('\n');
                    if (nl != std::string::npos) {
                        uint64_t seq = std::strtoull(cresp.c_str(), nullptr, 10);
                        if (seq > last_clip_seq) {
                            last_clip_seq = seq;
                            std::string txt = cresp.substr(nl + 1);
                            SetMacClipboard(txt);
                            last_mac_clip = txt;
                        }
                    }
                }
            }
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
                            std::string dst = GetMacDesktopDropDir() + "/" + fname;
                            if (FILE* fp = std::fopen(dst.c_str(), "wb")) {
                                if (!fdata.empty()) std::fwrite(fdata.data(), 1, fdata.size(), fp);
                                std::fclose(fp);
                            }
                        }
                    }
                }
            }
        }
        usleep(16000);
    }
    return 0;
}
#else
#include <cstdio>
int main() {
    std::printf("noware_guest_agent_macos.cpp is built on macOS via build_macos.sh.\n");
    return 0;
}
#endif
