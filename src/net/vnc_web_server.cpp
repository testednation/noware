#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include "noware/v13_features.h"
#include "noware/hypercore_vmpal.h"
#include "noware/version.h"
#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace noware::v13 {

struct RemoteDisplayServer::Impl {
    gpu::FramebufferHub* fb = nullptr;
    KeyCallback on_key;
    uint16_t vnc_port = 5900;
    uint16_t web_port = 6080;
    std::atomic<bool> running{false};
    std::atomic<uint32_t> clients{0};
    std::thread vnc_thread;
    std::thread web_thread;

    static bool SendAll(SOCKET s, const void* buf, size_t len) {
        const auto* p = static_cast<const char*>(buf);
        size_t sent = 0;
        while (sent < len) {
            int n = send(s, p + sent, (int)(len - sent), 0);
            if (n <= 0) return false;
            sent += (size_t)n;
        }
        return true;
    }

    static bool RecvAll(SOCKET s, void* buf, size_t len) {
        auto* p = static_cast<char*>(buf);
        size_t got = 0;
        while (got < len) {
            int n = recv(s, p + got, (int)(len - got), 0);
            if (n <= 0) return false;
            got += (size_t)n;
        }
        return true;
    }

    void SnapshotFrame(std::vector<uint32_t>& px, uint32_t& w, uint32_t& h) {
        if (fb) {
            gpu::DisplaySurface surf{};
            if (fb->Snapshot(surf, 0) && surf.width > 0 && surf.height > 0 &&
                surf.bgra_pixels.size() >= (size_t)surf.width * surf.height) {
                px = std::move(surf.bgra_pixels);
                w = surf.width;
                h = surf.height;
                return;
            }
        }
        // Fallback test card when VM is powered off
        w = 320; h = 200;
        px.assign((size_t)w * h, 0xFF0F172Au);
        for (uint32_t y = 20; y < 180; ++y) {
            for (uint32_t x = 20; x < 300; ++x) {
                if (x == 20 || x == 299 || y == 20 || y == 179) px[y * w + x] = 0xFF38BDF8u;
            }
        }
    }

    // ---- Native RFB 3.8 VNC Protocol Client Handler ----
    void HandleVncClient(SOCKET cli) {
        clients.fetch_add(1);
        u_long blk = 0; ioctlsocket(cli, FIONBIO, &blk);

        // 1. ProtocolVersion handshake
        const char ver[] = "RFB 003.008\n";
        char cver[12]{};
        if (!SendAll(cli, ver, 12) || !RecvAll(cli, cver, 12)) { closesocket(cli); clients.fetch_sub(1); return; }

        // 2. Security handshake (Type 1 = None)
        uint8_t secTypes[2] = { 1, 1 };
        uint8_t chosen = 0;
        if (!SendAll(cli, secTypes, 2) || !RecvAll(cli, &chosen, 1)) { closesocket(cli); clients.fetch_sub(1); return; }
        uint8_t secOk[4] = { 0, 0, 0, 0 };
        if (!SendAll(cli, secOk, 4)) { closesocket(cli); clients.fetch_sub(1); return; }

        // 3. ClientInit
        uint8_t sharedFlag = 0;
        if (!RecvAll(cli, &sharedFlag, 1)) { closesocket(cli); clients.fetch_sub(1); return; }

        // 4. ServerInit (32-bit BGRA little-endian pixel format)
        std::vector<uint32_t> px;
        uint32_t w = 0, h = 0;
        SnapshotFrame(px, w, h);

        const char name[] = "NoWare v1.3.0 VNC";
        uint32_t nameLen = (uint32_t)std::strlen(name);
        std::vector<uint8_t> init(24 + nameLen, 0);
        init[0] = (uint8_t)(w >> 8); init[1] = (uint8_t)(w & 0xFF);
        init[2] = (uint8_t)(h >> 8); init[3] = (uint8_t)(h & 0xFF);
        init[4] = 32; // bpp
        init[5] = 24; // depth
        init[6] = 0;  // big-endian flag = 0 (little-endian)
        init[7] = 1;  // true-colour
        init[8] = 0; init[9] = 255;  // red-max
        init[10] = 0; init[11] = 255;// green-max
        init[12] = 0; init[13] = 255;// blue-max
        init[14] = 16; // red-shift
        init[15] = 8;  // green-shift
        init[16] = 0;  // blue-shift
        init[20] = (uint8_t)(nameLen >> 24);
        init[21] = (uint8_t)(nameLen >> 16);
        init[22] = (uint8_t)(nameLen >> 8);
        init[23] = (uint8_t)(nameLen & 0xFF);
        std::memcpy(init.data() + 24, name, nameLen);
        if (!SendAll(cli, init.data(), init.size())) { closesocket(cli); clients.fetch_sub(1); return; }

        // 5. Client message loop
        while (running.load()) {
            uint8_t msgType = 0;
            if (!RecvAll(cli, &msgType, 1)) break;
            if (msgType == 0) { // SetPixelFormat (19 bytes)
                uint8_t skip[19]; if (!RecvAll(cli, skip, 19)) break;
            } else if (msgType == 2) { // SetEncodings
                uint8_t hdr[3]; if (!RecvAll(cli, hdr, 3)) break;
                uint16_t cnt = (uint16_t)((hdr[1] << 8) | hdr[2]);
                std::vector<uint8_t> enc((size_t)cnt * 4);
                if (!enc.empty() && !RecvAll(cli, enc.data(), enc.size())) break;
            } else if (msgType == 3) { // FramebufferUpdateRequest (9 bytes)
                uint8_t req[9]; if (!RecvAll(cli, req, 9)) break;
                SnapshotFrame(px, w, h);
                uint8_t upd[16]{};
                upd[0] = 0; // FramebufferUpdate
                upd[2] = 0; upd[3] = 1; // 1 rectangle
                upd[4] = 0; upd[5] = 0; // x=0
                upd[6] = 0; upd[7] = 0; // y=0
                upd[8]  = (uint8_t)(w >> 8); upd[9]  = (uint8_t)(w & 0xFF);
                upd[10] = (uint8_t)(h >> 8); upd[11] = (uint8_t)(h & 0xFF);
                // encoding = 0 (Raw)
                if (!SendAll(cli, upd, 16)) break;
                if (!SendAll(cli, px.data(), px.size() * 4)) break;
            } else if (msgType == 4) { // KeyEvent (7 bytes)
                uint8_t ke[7]; if (!RecvAll(cli, ke, 7)) break;
                bool down = (ke[0] != 0);
                uint32_t keysym = ((uint32_t)ke[3] << 24) | ((uint32_t)ke[4] << 16) | ((uint32_t)ke[5] << 8) | ke[6];
                if (on_key) on_key(keysym, down);
            } else if (msgType == 5) { // PointerEvent (5 bytes)
                uint8_t pe[5]; if (!RecvAll(cli, pe, 5)) break;
            } else if (msgType == 6) { // ClientCutText
                uint8_t hdr[7]; if (!RecvAll(cli, hdr, 7)) break;
                uint32_t len = ((uint32_t)hdr[3] << 24) | ((uint32_t)hdr[4] << 16) | ((uint32_t)hdr[5] << 8) | hdr[6];
                if (len < 1024 * 1024) {
                    std::vector<uint8_t> txt(len);
                    if (len > 0 && !RecvAll(cli, txt.data(), len)) break;
                }
            } else {
                break;
            }
        }
        closesocket(cli);
        clients.fetch_sub(1);
    }

    // ---- Built-In HTTP Live Web Console (:6080) ----
    void HandleWebClient(SOCKET cli) {
        u_long blk = 0; ioctlsocket(cli, FIONBIO, &blk);
        char buf[4096]{};
        int n = recv(cli, buf, sizeof(buf) - 1, 0);
        if (n <= 0) { closesocket(cli); return; }
        std::string req(buf, n);

        if (req.find("GET /frame.bmp") != std::string::npos) {
            std::vector<uint32_t> px;
            uint32_t w = 0, h = 0;
            SnapshotFrame(px, w, h);
            uint32_t rowStride = ((w * 3u) + 3u) & ~3u;
            uint32_t imgBytes = rowStride * h;
            BITMAPFILEHEADER bfh{};
            bfh.bfType = 0x4D42;
            bfh.bfOffBits = sizeof(bfh) + sizeof(BITMAPINFOHEADER);
            bfh.bfSize = bfh.bfOffBits + imgBytes;
            BITMAPINFOHEADER bih{};
            bih.biSize = sizeof(bih); bih.biWidth = (LONG)w; bih.biHeight = (LONG)h;
            bih.biPlanes = 1; bih.biBitCount = 24; bih.biSizeImage = imgBytes;

            std::vector<uint8_t> bmp(bfh.bfSize, 0);
            std::memcpy(bmp.data(), &bfh, sizeof(bfh));
            std::memcpy(bmp.data() + sizeof(bfh), &bih, sizeof(bih));
            uint8_t* dib = bmp.data() + bfh.bfOffBits;
            for (uint32_t y = 0; y < h; ++y) {
                uint8_t* dst = dib + (size_t)(h - 1 - y) * rowStride;
                const uint32_t* src = px.data() + (size_t)y * w;
                for (uint32_t x = 0; x < w; ++x) {
                    dst[x * 3 + 0] = (uint8_t)(src[x] & 0xFF);
                    dst[x * 3 + 1] = (uint8_t)((src[x] >> 8) & 0xFF);
                    dst[x * 3 + 2] = (uint8_t)((src[x] >> 16) & 0xFF);
                }
            }
            std::string hdr = "HTTP/1.1 200 OK\r\nContent-Type: image/bmp\r\nCache-Control: no-store\r\nContent-Length: "
                            + std::to_string(bmp.size()) + "\r\nConnection: close\r\n\r\n";
            SendAll(cli, hdr.data(), hdr.size());
            SendAll(cli, bmp.data(), bmp.size());
        } else if (req.find("GET /api/hud") != std::string::npos) {
            std::string body = noware::hc::BuildHyperCoreHudJson();
            std::string resp = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nCache-Control: no-store\r\nContent-Length: "
                             + std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
            SendAll(cli, resp.data(), resp.size());
        } else if (req.find("GET /hud") != std::string::npos) {
            std::string html =
                "<!doctype html><html><head><meta charset='utf-8'><title>NoWare HyperCore HUD</title>"
                "<style>body{background:#0b0f17;color:#e6edf3;font-family:Segoe UI,sans-serif;margin:24px}"
                ".grid{display:grid;grid-template-columns:repeat(4,1fr);gap:14px;margin:18px 0}"
                ".card{background:#131924;border:1px solid #263245;border-radius:10px;padding:16px}"
                ".val{font-size:26px;font-weight:700;color:#58a6ff}.lbl{font-size:12px;color:#8b949e;text-transform:uppercase}"
                "img{max-width:100%;border:2px solid #38bdf8;border-radius:10px;background:#000}</style></head>"
                "<body><h2>NoWare v" NOWARE_VERSION_STR " — Scale HyperCore Single-Pane Web HUD</h2>"
                "<div class='grid'>"
                "<div class='card'><div class='lbl'>Cluster Health</div><div class='val' id='hlth'>--</div></div>"
                "<div class='card'><div class='lbl'>CPU / Ring-0 VT-x</div><div class='val' id='cpu'>--</div></div>"
                "<div class='card'><div class='lbl'>Host RAM Available</div><div class='val' id='ram'>--</div></div>"
                "<div class='card'><div class='lbl'>SCRIBE Storage Free</div><div class='val' id='dsk'>--</div></div>"
                "</div><div><img id='fb' src='/frame.bmp'/></div>"
                "<script>async function tick(){const r=await fetch('/api/hud');const j=await r.json();"
                "document.getElementById('hlth').textContent=j.health_score+'% '+j.health_status;"
                "document.getElementById('cpu').textContent=j.cpu_cores+' cores • '+(j.ring0_vtx_active?'VT-x ON':'SW');"
                "document.getElementById('ram').textContent=Math.round(j.ram_avail_mb/1024*10)/10+' / '+Math.round(j.ram_total_mb/1024*10)/10+' GB';"
                "document.getElementById('dsk').textContent=j.disk_free_gb.toFixed(1)+' GB'+(j.disk_guard_30gb_ok?' ✓':' ⚠');"
                "document.getElementById('fb').src='/frame.bmp?t='+Date.now();}tick();setInterval(tick,1000);</script></body></html>";
            std::string resp = "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: "
                             + std::to_string(html.size()) + "\r\nConnection: close\r\n\r\n" + html;
            SendAll(cli, resp.data(), resp.size());
        } else if (req.find("GET /status") != std::string::npos) {
            std::string body = std::string("{\"service\":\"NoWare Web Console\",\"version\":\"") + NOWARE_VERSION_STR +
                               "\",\"vnc_port\":" + std::to_string(vnc_port) +
                               ",\"web_port\":" + std::to_string(web_port) +
                               ",\"vnc_clients\":" + std::to_string(clients.load()) + "}";
            std::string resp = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: "
                             + std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
            SendAll(cli, resp.data(), resp.size());
        } else if (req.find("POST /key") != std::string::npos) {
            auto bp = req.find("\r\n\r\n");
            if (bp != std::string::npos && on_key) {
                std::string body = req.substr(bp + 4);
                for (char c : body) { on_key((uint32_t)(uint8_t)c, true); on_key((uint32_t)(uint8_t)c, false); }
            }
            const char* resp = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nOK";
            SendAll(cli, resp, std::strlen(resp));
        } else {
            std::string html =
                "<!doctype html><html><head><meta charset='utf-8'><title>NoWare Web Console</title>"
                "<style>body{background:#0b0f17;color:#e6edf3;font-family:Segoe UI,sans-serif;text-align:center;margin:20px}"
                "img{max-width:95vw;border:2px solid #38bdf8;border-radius:10px;background:#000}"
                "input{padding:8px 12px;width:320px;border-radius:6px;border:1px solid #334155;background:#131924;color:#fff}"
                "button{padding:8px 14px;border-radius:6px;border:0;background:#2563eb;color:#fff;cursor:pointer}</style></head>"
                "<body><h2>NoWare v" NOWARE_VERSION_STR " Live Web Console (VNC :" + std::to_string(vnc_port) + ") • <a href='/hud' style='color:#58a6ff'>HyperCore HUD</a></h2>"
                "<div><img id='fb' src='/frame.bmp'/></div><p>"
                "<input id='k' placeholder='Type command to send to VM...'/> "
                "<button onclick=\"fetch('/key',{method:'POST',body:document.getElementById('k').value+'\\n'});document.getElementById('k').value=''\">Send</button>"
                "</p><script>setInterval(()=>{document.getElementById('fb').src='/frame.bmp?t='+Date.now()},400);</script></body></html>";
            std::string resp = "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: "
                             + std::to_string(html.size()) + "\r\nConnection: close\r\n\r\n" + html;
            SendAll(cli, resp.data(), resp.size());
        }
        closesocket(cli);
    }

    void RunListener(uint16_t port, bool is_vnc) {
        SOCKET srv = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (srv == INVALID_SOCKET) return;
        int opt = 1;
        setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, (const char*)&opt, sizeof(opt));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        addr.sin_port = htons(port);
        if (bind(srv, (sockaddr*)&addr, sizeof(addr)) != 0 || listen(srv, 8) != 0) {
            closesocket(srv);
            return;
        }
        u_long nb = 1;
        ioctlsocket(srv, FIONBIO, &nb);
        while (running.load()) {
            SOCKET cli = accept(srv, nullptr, nullptr);
            if (cli != INVALID_SOCKET) {
                if (is_vnc) std::thread(&Impl::HandleVncClient, this, cli).detach();
                else std::thread(&Impl::HandleWebClient, this, cli).detach();
            } else {
                Sleep(30);
            }
        }
        closesocket(srv);
    }
};

RemoteDisplayServer::RemoteDisplayServer() : impl_(std::make_unique<Impl>()) {}
RemoteDisplayServer::~RemoteDisplayServer() { Stop(); }

bool RemoteDisplayServer::Start(gpu::FramebufferHub* fb, uint16_t vnc_port, uint16_t web_port, KeyCallback on_key) {
    Stop();
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    impl_->fb = fb;
    impl_->vnc_port = vnc_port;
    impl_->web_port = web_port;
    impl_->on_key = std::move(on_key);
    impl_->running.store(true);
    impl_->vnc_thread = std::thread(&Impl::RunListener, impl_.get(), vnc_port, true);
    impl_->web_thread = std::thread(&Impl::RunListener, impl_.get(), web_port, false);
    return true;
}

void RemoteDisplayServer::Stop() {
    if (!impl_->running.exchange(false)) return;
    if (impl_->vnc_thread.joinable()) impl_->vnc_thread.join();
    if (impl_->web_thread.joinable()) impl_->web_thread.join();
}

bool RemoteDisplayServer::IsRunning() const { return impl_->running.load(); }
uint16_t RemoteDisplayServer::VncPort() const { return impl_->vnc_port; }
uint16_t RemoteDisplayServer::WebPort() const { return impl_->web_port; }
uint32_t RemoteDisplayServer::ConnectedClients() const { return impl_->clients.load(); }

} // namespace noware::v13
