#include "noware/drag_drop.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace noware::dnd {

namespace {

uint64_t NowMs() {
    using namespace std::chrono;
    return (uint64_t)duration_cast<milliseconds>(
        system_clock::now().time_since_epoch()).count();
}

int HexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

std::string PathToUtf8(const std::filesystem::path& p) {
    auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

std::filesystem::path Utf8ToPath(const std::string& s) {
    return std::filesystem::path(
        std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

} // namespace

const char* PolicyName(DndPolicy p) {
    switch (p) {
        case DndPolicy::Disabled:      return "Disabled";
        case DndPolicy::HostToGuest:   return "HostToGuest";
        case DndPolicy::GuestToHost:   return "GuestToHost";
        case DndPolicy::Bidirectional: return "Bidirectional";
    }
    return "Bidirectional";
}

DndPolicy ParsePolicyName(const std::string& s) {
    std::string low = s;
    std::transform(low.begin(), low.end(), low.begin(),
                   [](unsigned char c) { return (char)std::tolower(c); });
    if (low == "disabled" || low == "off" || low == "none" || low == "0")
        return DndPolicy::Disabled;
    if (low == "hosttoguest" || low == "host-to-guest" || low == "h2g")
        return DndPolicy::HostToGuest;
    if (low == "guesttohost" || low == "guest-to-host" || low == "g2h")
        return DndPolicy::GuestToHost;
    return DndPolicy::Bidirectional;
}

std::string SanitizeRelPath(const std::string& raw) {
    if (raw.empty()) return {};
    std::string norm;
    norm.reserve(raw.size());
    for (unsigned char c : raw) {
        if (c < 0x20 || c == 0x7F) return {}; // reject NUL & control chars
        if (c == '\\') norm.push_back('/');
        else norm.push_back((char)c);
    }
    // Reject Windows drive prefix like "C:/..." or UNC "//..."
    if (norm.size() >= 2 && std::isalpha((unsigned char)norm[0]) && norm[1] == ':')
        return {};
    if (norm.size() >= 2 && norm[0] == '/' && norm[1] == '/')
        return {};

    // Split into clean path segments and reject "..", ":", "*", "?", "\"", "<", ">", "|"
    std::vector<std::string> segs;
    size_t i = 0;
    while (i < norm.size()) {
        while (i < norm.size() && norm[i] == '/') ++i;
        if (i >= norm.size()) break;
        size_t j = norm.find('/', i);
        if (j == std::string::npos) j = norm.size();
        std::string seg = norm.substr(i, j - i);
        i = j;
        if (seg.empty() || seg == ".") continue;
        if (seg == "..") return {};
        for (char c : seg) {
            if (c == ':' || c == '*' || c == '?' || c == '"' ||
                c == '<' || c == '>' || c == '|') {
                return {};
            }
        }
        segs.push_back(std::move(seg));
    }
    if (segs.empty()) return {};

    std::string out;
    for (size_t k = 0; k < segs.size(); ++k) {
        if (k > 0) out.push_back('/');
        out += segs[k];
    }
    return out;
}

std::string UrlEncodePath(const std::string& rel_path) {
    static const char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(rel_path.size() + 16);
    for (unsigned char c : rel_path) {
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

std::string UrlDecodePath(const std::string& encoded) {
    std::string out;
    out.reserve(encoded.size());
    for (size_t i = 0; i < encoded.size(); ++i) {
        if (encoded[i] == '%' && i + 2 < encoded.size()) {
            int hi = HexVal(encoded[i + 1]);
            int lo = HexVal(encoded[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back((char)((hi << 4) | lo));
                i += 2;
                continue;
            }
        } else if (encoded[i] == '+') {
            out.push_back(' ');
            continue;
        }
        out.push_back(encoded[i]);
    }
    return out;
}

std::string SerializeItems(const std::vector<DndItem>& items) {
    std::ostringstream oss;
    for (const auto& it : items) {
        oss << it.seq << '\t'
            << (it.is_dir ? 'D' : 'F') << '\t'
            << it.size_bytes << '\t'
            << UrlEncodePath(it.rel_path) << '\n';
    }
    return oss.str();
}

std::vector<DndItem> ParseItems(const std::string& wire, DndDirection dir) {
    std::vector<DndItem> out;
    std::istringstream iss(wire);
    std::string line;
    while (std::getline(iss, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n'))
            line.pop_back();
        if (line.empty()) continue;
        size_t t1 = line.find('\t');
        size_t t2 = (t1 == std::string::npos) ? std::string::npos : line.find('\t', t1 + 1);
        size_t t3 = (t2 == std::string::npos) ? std::string::npos : line.find('\t', t2 + 1);
        if (t1 == std::string::npos || t2 == std::string::npos || t3 == std::string::npos)
            continue;
        DndItem it;
        it.seq = std::strtoull(line.c_str(), nullptr, 10);
        it.direction = dir;
        it.is_dir = (t2 > t1 + 1 && (line[t1 + 1] == 'D' || line[t1 + 1] == 'd'));
        it.size_bytes = std::strtoull(line.c_str() + t2 + 1, nullptr, 10);
        it.rel_path = SanitizeRelPath(UrlDecodePath(line.substr(t3 + 1)));
        if (it.seq > 0 && !it.rel_path.empty())
            out.push_back(std::move(it));
    }
    return out;
}

void DragDropQueue::SetPolicy(DndPolicy p) {
    std::lock_guard<std::mutex> lk(mtx_);
    policy_ = p;
}

DndPolicy DragDropQueue::Policy() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return policy_;
}

bool DragDropQueue::Allows(DndDirection dir) const {
    std::lock_guard<std::mutex> lk(mtx_);
    if (policy_ == DndPolicy::Bidirectional) return true;
    if (policy_ == DndPolicy::HostToGuest && dir == DndDirection::HostToGuest) return true;
    if (policy_ == DndPolicy::GuestToHost && dir == DndDirection::GuestToHost) return true;
    return false;
}

uint64_t DragDropQueue::Enqueue(DndDirection dir, const std::string& rel_path,
                                bool is_dir, uint64_t size_bytes) {
    std::string clean = SanitizeRelPath(rel_path);
    if (clean.empty()) return 0;

    std::lock_guard<std::mutex> lk(mtx_);
    bool allowed = (policy_ == DndPolicy::Bidirectional) ||
        (policy_ == DndPolicy::HostToGuest && dir == DndDirection::HostToGuest) ||
        (policy_ == DndPolicy::GuestToHost && dir == DndDirection::GuestToHost);
    if (!allowed) return 0;

    auto& vec = (dir == DndDirection::HostToGuest) ? h2g_ : g2h_;
    uint64_t& seq = (dir == DndDirection::HostToGuest) ? h2g_seq_ : g2h_seq_;
    ++seq;

    DndItem item;
    item.seq = seq;
    item.direction = dir;
    item.rel_path = std::move(clean);
    item.is_dir = is_dir;
    item.size_bytes = size_bytes;
    item.timestamp_ms = NowMs();
    vec.push_back(std::move(item));
    if (vec.size() > kMaxBufferedItems) {
        vec.erase(vec.begin(), vec.begin() + (ptrdiff_t)(vec.size() - kMaxBufferedItems));
    }
    return seq;
}

std::vector<DndItem> DragDropQueue::PollSince(DndDirection dir, uint64_t since_seq) const {
    std::lock_guard<std::mutex> lk(mtx_);
    const auto& vec = (dir == DndDirection::HostToGuest) ? h2g_ : g2h_;
    std::vector<DndItem> out;
    for (const auto& it : vec) {
        if (it.seq > since_seq) out.push_back(it);
    }
    return out;
}

bool DragDropQueue::Latest(DndDirection dir, DndItem* out) const {
    std::lock_guard<std::mutex> lk(mtx_);
    const auto& vec = (dir == DndDirection::HostToGuest) ? h2g_ : g2h_;
    if (vec.empty()) return false;
    if (out) *out = vec.back();
    return true;
}

uint64_t DragDropQueue::LatestSeq(DndDirection dir) const {
    std::lock_guard<std::mutex> lk(mtx_);
    return (dir == DndDirection::HostToGuest) ? h2g_seq_ : g2h_seq_;
}

void DragDropQueue::Clear() {
    std::lock_guard<std::mutex> lk(mtx_);
    h2g_.clear();
    g2h_.clear();
}

bool StageHostPathToGuest(
    const std::filesystem::path& host_src,
    const std::filesystem::path& share_root,
    DragDropQueue& queue,
    StageSummary* out_summary,
    std::string* err) {
    namespace fs = std::filesystem;
    if (!queue.Allows(DndDirection::HostToGuest)) {
        if (err) *err = "Drag-and-drop Host -> Guest is disabled by current policy";
        return false;
    }
    std::error_code ec;
    if (!fs::exists(host_src, ec)) {
        if (err) *err = "Source path does not exist";
        return false;
    }
    fs::create_directories(share_root, ec);

    std::string base = SanitizeRelPath(PathToUtf8(host_src.filename()));
    if (base.empty()) {
        if (err) *err = "Invalid source filename";
        return false;
    }

    StageSummary sum;
    if (fs::is_regular_file(host_src, ec)) {
        fs::path dst = share_root / Utf8ToPath(base);
        fs::copy_file(host_src, dst, fs::copy_options::overwrite_existing, ec);
        if (ec) {
            if (err) *err = "Failed to copy file to VM share: " + ec.message();
            return false;
        }
        uint64_t sz = fs::file_size(dst, ec);
        queue.Enqueue(DndDirection::HostToGuest, base, false, sz);
        sum.files_staged = 1;
        sum.bytes_staged = sz;
        sum.rel_paths.push_back(base);
        if (out_summary) *out_summary = std::move(sum);
        return true;
    }

    if (fs::is_directory(host_src, ec)) {
        fs::path dst_root = share_root / Utf8ToPath(base);
        fs::create_directories(dst_root, ec);
        queue.Enqueue(DndDirection::HostToGuest, base, true, 0);
        sum.dirs_staged++;
        sum.rel_paths.push_back(base);

        for (auto it = fs::recursive_directory_iterator(
                 host_src, fs::directory_options::skip_permission_denied, ec);
             !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            fs::path rel = fs::relative(it->path(), host_src, ec);
            if (ec) continue;
            std::string rel_u8 = SanitizeRelPath(base + "/" + PathToUtf8(rel));
            if (rel_u8.empty()) continue;
            fs::path dst = share_root / Utf8ToPath(rel_u8);
            if (it->is_directory(ec)) {
                fs::create_directories(dst, ec);
                queue.Enqueue(DndDirection::HostToGuest, rel_u8, true, 0);
                sum.dirs_staged++;
                sum.rel_paths.push_back(rel_u8);
            } else if (it->is_regular_file(ec)) {
                fs::create_directories(dst.parent_path(), ec);
                fs::copy_file(it->path(), dst, fs::copy_options::overwrite_existing, ec);
                if (!ec) {
                    uint64_t sz = fs::file_size(dst, ec);
                    queue.Enqueue(DndDirection::HostToGuest, rel_u8, false, sz);
                    sum.files_staged++;
                    sum.bytes_staged += sz;
                    sum.rel_paths.push_back(rel_u8);
                }
            }
        }
        if (out_summary) *out_summary = std::move(sum);
        return true;
    }

    if (err) *err = "Unsupported source filesystem entry type";
    return false;
}

bool StageGuestPayloadToHost(
    const std::string& raw_rel_path,
    bool is_dir,
    const void* data,
    size_t size_bytes,
    const std::filesystem::path& share_root,
    DragDropQueue& queue,
    std::filesystem::path* out_host_path,
    DndItem* out_item,
    std::string* err) {
    namespace fs = std::filesystem;
    if (!queue.Allows(DndDirection::GuestToHost)) {
        if (err) *err = "Drag-and-drop Guest -> Host is disabled by current policy";
        return false;
    }
    std::string clean = SanitizeRelPath(raw_rel_path);
    if (clean.empty()) {
        if (err) *err = "Rejected unsafe or empty guest drop path";
        return false;
    }
    std::error_code ec;
    fs::path dst_root = share_root / "FromGuest";
    fs::path dst = dst_root / Utf8ToPath(clean);
    if (is_dir) {
        fs::create_directories(dst, ec);
        if (ec) {
            if (err) *err = "Failed to create guest directory: " + ec.message();
            return false;
        }
    } else {
        fs::create_directories(dst.parent_path(), ec);
        std::ofstream f(dst, std::ios::binary | std::ios::trunc);
        if (!f) {
            if (err) *err = "Failed to write guest-dropped file";
            return false;
        }
        if (data && size_bytes > 0) {
            f.write(reinterpret_cast<const char*>(data), (std::streamsize)size_bytes);
        }
        f.close();
        if (!f) {
            if (err) *err = "Failed to flush guest-dropped file";
            return false;
        }
    }

    uint64_t seq = queue.Enqueue(DndDirection::GuestToHost, clean, is_dir, is_dir ? 0 : size_bytes);
    if (seq == 0) {
        if (err) *err = "Failed to enqueue Guest -> Host drop event";
        return false;
    }
    if (out_host_path) *out_host_path = dst;
    if (out_item) {
        out_item->seq = seq;
        out_item->direction = DndDirection::GuestToHost;
        out_item->rel_path = clean;
        out_item->is_dir = is_dir;
        out_item->size_bytes = is_dir ? 0 : size_bytes;
        out_item->timestamp_ms = NowMs();
    }
    return true;
}

} // namespace noware::dnd
