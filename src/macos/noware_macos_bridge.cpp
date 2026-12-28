// Native macOS / POSIX Shared Folders Bridge (HTTP + RFC 4918 WebDAV + Guest-Agent API + UI Settings)
#if defined(__APPLE__) || defined(__unix__)
#include "noware/shared_bridge.h"
#include <arpa/inet.h>
#include <dirent.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <strings.h>
#include <unistd.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

namespace noware::share {

static std::string WideToUtf8(const std::wstring& w) {
    std::string s;
    s.reserve(w.size());
    for (wchar_t c : w) s.push_back((char)(c & 0xFF));
    return s;
}

static std::wstring Utf8ToWide(const std::string& s) {
    std::wstring w;
    w.reserve(s.size());
    for (unsigned char c : s) w.push_back((wchar_t)c);
    return w;
}

static std::string GetMacDataRoot() {
    const char* home = std::getenv("HOME");
    std::string root = home ? (std::string(home) + "/Library/Application Support/NoWare") : "/tmp/NoWare";
    mkdir(root.c_str(), 0755);
    mkdir((root + "/shares").c_str(), 0755);
    return root;
}

static std::string XmlEsc(const std::string& s) {
    std::string o;
    for (char c : s) {
        if (c == '&') o += "&amp;";
        else if (c == '<') o += "&lt;";
        else if (c == '>') o += "&gt;";
        else if (c == '"') o += "&quot;";
        else o.push_back(c);
    }
    return o;
}

UiSettings LoadUiSettings() {
    UiSettings s{};
    std::ifstream f(GetMacDataRoot() + "/ui_settings.ini");
    if (!f) return s;
    std::string line;
    while (std::getline(f, line)) {
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        if (k == "ui_scale") s.ui_scale = std::clamp(std::strtof(v.c_str(), nullptr), 0.75f, 1.75f);
        else if (k == "sidebar_width") s.sidebar_width = std::clamp(std::strtof(v.c_str(), nullptr), 180.0f, 460.0f);
        else if (k == "inspector_width") s.inspector_width = std::clamp(std::strtof(v.c_str(), nullptr), 200.0f, 480.0f);
        else if (k == "drop_folder_links") s.drop_folder_links = (v != "0" && v != "false");
    }
    return s;
}

bool SaveUiSettings(const UiSettings& s) {
    std::ofstream f(GetMacDataRoot() + "/ui_settings.ini", std::ios::trunc);
    if (!f) return false;
    f << "ui_scale=" << std::clamp(s.ui_scale, 0.75f, 1.75f) << "\n"
      << "sidebar_width=" << std::clamp(s.sidebar_width, 180.0f, 460.0f) << "\n"
      << "inspector_width=" << std::clamp(s.inspector_width, 200.0f, 480.0f) << "\n"
      << "drop_folder_links=" << (s.drop_folder_links ? 1 : 0) << "\n";
    return true;
}

bool BuildFat32ShareImage(
    const std::wstring& out_img_path,
    const std::wstring& vm_share_dir,
    const std::vector<LinkedFolder>& linked_folders,
    const std::wstring&,
    uint32_t size_mb,
    uint32_t* out_file_count,
    std::string* err)
{
    std::string dst = WideToUtf8(out_img_path);
    std::string sdir = WideToUtf8(vm_share_dir);
    uint32_t cnt = 0;
    // Stage into a temporary directory and invoke macOS native hdiutil makehybrid/create -fs MS-DOS FAT32
    std::string stage = GetMacDataRoot() + "/.stage_fat32";
    std::system(("rm -rf \"" + stage + "\" && mkdir -p \"" + stage + "\"").c_str());
    {
        std::ofstream r(stage + "/README_NOWARE_SHARE.txt");
        r << "NoWare Workstation (macOS Host) - Auto-Mapped Shared Drive\n"
          << "WebDAV live share: http://10.0.2.2:8088\n";
        cnt++;
    }
    if (!sdir.empty()) {
        std::system(("cp -R \"" + sdir + "/.\" \"" + stage + "/\" 2>/dev/null || true").c_str());
        cnt++;
    }
    for (const auto& lf : linked_folders) {
        if (!lf.auto_mount || lf.host_path.empty()) continue;
        std::string sub = stage + "/" + (lf.name.empty() ? "SharedFolder" : lf.name);
        mkdir(sub.c_str(), 0755);
        std::system(("cp -R \"" + WideToUtf8(lf.host_path) + "/.\" \"" + sub + "/\" 2>/dev/null || true").c_str());
        cnt++;
    }
    std::string cmd = "hdiutil create -quiet -ov -size " + std::to_string(std::max<uint32_t>(36, size_mb)) +
                      "m -fs MS-DOS -volname NOWARESHAR -layout MBRSPUD -format UDTO -srcfolder \"" +
                      stage + "\" \"" + dst + "\" && mv -f \"" + dst + ".cdr\" \"" + dst + "\"";
    int rc = std::system(cmd.c_str());
    std::system(("rm -rf \"" + stage + "\"").c_str());
    if (rc != 0) {
        if (err) *err = "hdiutil FAT32 share creation failed";
        return false;
    }
    if (out_file_count) *out_file_count = cnt;
    return true;
}

bool BuildMacOsDmgShareImage(
    const std::wstring& out_dmg_path,
    const std::wstring& vm_share_dir,
    const std::vector<LinkedFolder>& linked_folders,
    const std::wstring&,
    uint32_t,
    uint32_t* out_file_count,
    std::string* err)
{
    std::string dst = WideToUtf8(out_dmg_path);
    std::string sdir = WideToUtf8(vm_share_dir);
    uint32_t cnt = 0;
    std::string stage = GetMacDataRoot() + "/.stage_dmg";
    std::system(("rm -rf \"" + stage + "\" && mkdir -p \"" + stage + "\"").c_str());
    {
        std::ofstream r(stage + "/README_NOWARE_SHARE.txt");
        r << "NoWare Workstation - macOS UDIF Shared Drive\nWebDAV: http://10.0.2.2:8088\n";
        cnt++;
    }
    if (!sdir.empty()) {
        std::system(("cp -R \"" + sdir + "/.\" \"" + stage + "/\" 2>/dev/null || true").c_str());
        cnt++;
    }
    for (const auto& lf : linked_folders) {
        if (!lf.auto_mount || lf.host_path.empty()) continue;
        std::string sub = stage + "/" + (lf.name.empty() ? "SharedFolder" : lf.name);
        mkdir(sub.c_str(), 0755);
        std::system(("cp -R \"" + WideToUtf8(lf.host_path) + "/.\" \"" + sub + "/\" 2>/dev/null || true").c_str());
        cnt++;
    }
    std::string cmd = "hdiutil create -quiet -ov -volname \"NoWare Share\" -format UDZO -srcfolder \"" +
                      stage + "\" \"" + dst + "\"";
    int rc = std::system(cmd.c_str());
    std::system(("rm -rf \"" + stage + "\"").c_str());
    if (rc != 0) {
        if (err) *err = "hdiutil UDZO .dmg creation failed";
        return false;
    }
    if (out_file_count) *out_file_count = cnt;
    return true;
}

bool SharedBridgeServer::Start(uint16_t port) {
    if (running_.load()) return true;
    int ls = ::socket(AF_INET, SOCK_STREAM, 0);
    if (ls < 0) return false;
    int opt = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::bind(ls, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) != 0 || ::listen(ls, 16) != 0) {
        ::close(ls);
        return false;
    }
    port_ = port;
    listen_sock_ = (uintptr_t)ls;
    running_.store(true);
    thread_ = std::thread([this]() { ListenLoop(); });
    return true;
}

void SharedBridgeServer::Stop() {
    if (!running_.exchange(false)) return;
    if (listen_sock_ != ~uintptr_t(0)) {
        ::close((int)listen_sock_);
        listen_sock_ = ~uintptr_t(0);
    }
    if (thread_.joinable()) thread_.join();
}

void SharedBridgeServer::SetActiveVmShare(const std::wstring& vm_share_dir, const std::vector<LinkedFolder>& linked_folders) {
    std::lock_guard<std::mutex> lk(mtx_);
    share_dir_ = vm_share_dir;
    linked_ = linked_folders;
}

void SharedBridgeServer::PushMouse(uint16_t abs_x, uint16_t abs_y, uint8_t buttons, int wheel) {
    std::lock_guard<std::mutex> lk(mtx_);
    mouse_x_ = abs_x; mouse_y_ = abs_y; mouse_btns_ = buttons; mouse_wheel_ = wheel; mouse_seq_++;
}

void SharedBridgeServer::SetHostClipboard(const std::string& utf8) {
    std::lock_guard<std::mutex> lk(mtx_);
    clip_text_ = utf8; clip_seq_++;
}

void SharedBridgeServer::SetOnGuestClipboardCallback(std::function<void(const std::string&)> cb) {
    std::lock_guard<std::mutex> lk(mtx_);
    on_guest_clip_ = std::move(cb);
}

void SharedBridgeServer::SetDragDropPolicy(noware::dnd::DndPolicy policy) {
    dnd_queue_.SetPolicy(policy);
}

noware::dnd::DndPolicy SharedBridgeServer::GetDragDropPolicy() const {
    return dnd_queue_.Policy();
}

uint64_t SharedBridgeServer::QueueHostToGuestDrop(const std::string& rel_path, bool is_dir, uint64_t size_bytes) {
    uint64_t seq = dnd_queue_.Enqueue(noware::dnd::DndDirection::HostToGuest, rel_path, is_dir, size_bytes);
    if (seq > 0 && !is_dir) {
        std::lock_guard<std::mutex> lk(mtx_);
        drop_filename_ = noware::dnd::SanitizeRelPath(rel_path);
        drop_seq_ = seq;
    }
    return seq;
}

void SharedBridgeServer::NotifyFileDropped(const std::string& filename) {
    QueueHostToGuestDrop(filename, false, 0);
}

void SharedBridgeServer::SetOnGuestFileDroppedCallback(
    std::function<void(const noware::dnd::DndItem&, const std::wstring&)> cb) {
    std::lock_guard<std::mutex> lk(mtx_);
    on_guest_drop_ = std::move(cb);
}

std::vector<noware::dnd::DndItem> SharedBridgeServer::PollGuestToHostDrops(uint64_t since_seq) const {
    return dnd_queue_.PollSince(noware::dnd::DndDirection::GuestToHost, since_seq);
}

std::wstring SharedBridgeServer::ResolveSharedPath(const std::string& rel_url, bool* out_read_only) {
    if (out_read_only) *out_read_only = false;
    if (rel_url.find("..") != std::string::npos) return {};
    std::string rel = rel_url;
    while (!rel.empty() && rel.front() == '/') rel.erase(rel.begin());
    std::lock_guard<std::mutex> lk(mtx_);
    size_t sl = rel.find('/');
    std::string head = (sl == std::string::npos) ? rel : rel.substr(0, sl);
    std::string tail = (sl == std::string::npos) ? "" : rel.substr(sl + 1);
    for (const auto& lf : linked_) {
        if (!lf.name.empty() && strcasecmp(lf.name.c_str(), head.c_str()) == 0) {
            if (out_read_only) *out_read_only = lf.read_only;
            std::string p = WideToUtf8(lf.host_path);
            if (!tail.empty()) p += "/" + tail;
            return Utf8ToWide(p);
        }
    }
    if (share_dir_.empty()) return {};
    std::string p = WideToUtf8(share_dir_);
    if (!rel.empty()) p += "/" + rel;
    return Utf8ToWide(p);
}

void SharedBridgeServer::ListenLoop() {
    while (running_.load()) {
        int ls = (int)listen_sock_;
        fd_set fds; FD_ZERO(&fds); FD_SET(ls, &fds);
        timeval tv{ 0, 200000 };
        if (select(ls + 1, &fds, nullptr, nullptr, &tv) <= 0) continue;
        int cs = ::accept(ls, nullptr, nullptr);
        if (cs >= 0) {
            HandleClient((uintptr_t)cs);
            ::close(cs);
        }
    }
}

void SharedBridgeServer::HandleClient(uintptr_t client_sock) {
    int cs = (int)client_sock;
    timeval tv{ 2, 0 };
    setsockopt(cs, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    std::string req;
    char buf[4096];
    ssize_t n = ::recv(cs, buf, sizeof(buf), 0);
    if (n <= 0) return;
    req.append(buf, (size_t)n);
    while (req.find("\r\n\r\n") == std::string::npos && req.size() < 65536) {
        n = ::recv(cs, buf, sizeof(buf), 0);
        if (n <= 0) break;
        req.append(buf, (size_t)n);
    }
    size_t hdr_end = req.find("\r\n\r\n");
    if (hdr_end == std::string::npos) return;
    std::string hdrs = req.substr(0, hdr_end), body = req.substr(hdr_end + 4);
    size_t cl_pos = hdrs.find("Content-Length:");
    if (cl_pos == std::string::npos) cl_pos = hdrs.find("content-length:");
    if (cl_pos != std::string::npos) {
        size_t want = (size_t)std::strtoull(hdrs.c_str() + cl_pos + 15, nullptr, 10);
        if (want > 64 * 1024 * 1024) want = 64 * 1024 * 1024;
        while (body.size() < want) {
            n = ::recv(cs, buf, sizeof(buf), 0);
            if (n <= 0) break;
            body.append(buf, (size_t)n);
        }
    }
    std::istringstream iss(hdrs);
    std::string method, target;
    iss >> method >> target;

    auto send_resp = [&](int code, const char* st, const char* ct, const std::string& pay) {
        std::ostringstream o;
        o << "HTTP/1.1 " << code << " " << st << "\r\nContent-Type: " << ct
          << "\r\nContent-Length: " << pay.size() << "\r\nDAV: 1, 2\r\nConnection: close\r\n\r\n";
        std::string h = o.str();
        ::send(cs, h.data(), h.size(), 0);
        if (!pay.empty() && method != "HEAD") ::send(cs, pay.data(), pay.size(), 0);
    };

    if (method == "OPTIONS") { send_resp(200, "OK", "text/plain", ""); return; }
    if (target == "/api/ping") { send_resp(200, "OK", "text/plain", "NoWare-Bridge-OK"); return; }
    if (target == "/api/mouse") {
        std::lock_guard<std::mutex> lk(mtx_);
        char ln[128]{};
        std::snprintf(ln, sizeof(ln), "%llu %u %u %u %d", (unsigned long long)mouse_seq_,
                      (unsigned)mouse_x_, (unsigned)mouse_y_, (unsigned)mouse_btns_, mouse_wheel_);
        mouse_wheel_ = 0;
        send_resp(200, "OK", "text/plain", ln);
        return;
    }
    if (target == "/api/clipboard") {
        if (method == "POST") {
            std::function<void(const std::string&)> cb;
            { std::lock_guard<std::mutex> lk(mtx_); clip_text_ = body; clip_seq_++; cb = on_guest_clip_; }
            if (cb) cb(body);
            send_resp(200, "OK", "text/plain", "OK");
        } else {
            std::lock_guard<std::mutex> lk(mtx_);
            send_resp(200, "OK", "text/plain; charset=utf-8", std::to_string(clip_seq_) + "\n" + clip_text_);
        }
        return;
    }
    if (target == "/api/drop") {
        std::lock_guard<std::mutex> lk(mtx_);
        send_resp(200, "OK", "text/plain; charset=utf-8", std::to_string(drop_seq_) + "\n" + drop_filename_);
        return;
    }
    if (method == "PROPFIND") {
        std::ostringstream xml;
        xml << "<?xml version=\"1.0\" encoding=\"utf-8\"?><D:multistatus xmlns:D=\"DAV:\">"
            << "<D:response><D:href>" << XmlEsc(target) << "</D:href><D:propstat><D:prop><D:resourcetype><D:collection/></D:resourcetype></D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response>";
        std::lock_guard<std::mutex> lk(mtx_);
        for (const auto& lf : linked_) {
            xml << "<D:response><D:href>/files/" << XmlEsc(lf.name) << "/</D:href><D:propstat><D:prop><D:displayname>"
                << XmlEsc(lf.name) << "</D:displayname><D:resourcetype><D:collection/></D:resourcetype></D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response>";
        }
        xml << "</D:multistatus>";
        send_resp(207, "Multi-Status", "application/xml; charset=utf-8", xml.str());
        return;
    }
    if (target.rfind("/files/", 0) == 0) {
        bool ro = false;
        std::string fp = WideToUtf8(ResolveSharedPath(target.substr(7), &ro));
        if (fp.empty()) { send_resp(403, "Forbidden", "text/plain", "Invalid"); return; }
        if (method == "PUT") {
            if (ro) { send_resp(403, "Forbidden", "text/plain", "Read-Only"); return; }
            std::ofstream out(fp, std::ios::binary | std::ios::trunc);
            if (!out) { send_resp(500, "Error", "text/plain", "Write error"); return; }
            if (!body.empty()) out.write(body.data(), (std::streamsize)body.size());
            send_resp(201, "Created", "text/plain", "Saved");
            return;
        }
        std::ifstream in(fp, std::ios::binary | std::ios::ate);
        if (!in) { send_resp(404, "Not Found", "text/plain", "Not Found"); return; }
        auto sz = in.tellg(); in.seekg(0);
        std::string data((size_t)sz, '\0');
        if (sz > 0) in.read(data.data(), sz);
        send_resp(200, "OK", "application/octet-stream", data);
        return;
    }
    send_resp(200, "OK", "text/html; charset=utf-8",
              "<html><body style='background:#0e131b;color:#e6edf3;font-family:-apple-system,sans-serif;padding:24px'>"
              "<h2>NoWare Workstation (macOS) — Live Shared Drive</h2>"
              "<p>WebDAV: <code>http://10.0.2.2:" + std::to_string(port_) + "</code></p></body></html>");
}

} // namespace noware::share
#endif
