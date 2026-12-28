#pragma once
// NoWare Bidirectional Host <-> Guest Drag-and-Drop Engine (portable C++20)
// Supports:
//  - Policy enforcement: Disabled, HostToGuest, GuestToHost, Bidirectional
//  - Multi-file & recursive folder queuing (zero overwritten drop events)
//  - Path-traversal-safe relative path sanitization + RFC 3986 percent encoding
//  - Deterministic wire serialization for /api/dnd/host-to-guest & /api/dnd/guest-to-host
//  - Portable staging helpers for Host -> Guest (VM share) and Guest -> Host (FromGuest)
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

namespace noware::dnd {

enum class DndDirection : uint8_t {
    HostToGuest = 0,
    GuestToHost = 1,
};

enum class DndPolicy : uint8_t {
    Disabled      = 0,
    HostToGuest   = 1,
    GuestToHost   = 2,
    Bidirectional = 3,
};

struct DndItem {
    uint64_t     seq          = 0;
    DndDirection direction    = DndDirection::HostToGuest;
    std::string  rel_path;       // sanitized forward-slash relative path, e.g. "docs/My Report (1).pdf"
    bool         is_dir       = false;
    uint64_t     size_bytes   = 0;
    uint64_t     timestamp_ms = 0;
};

struct StageSummary {
    uint64_t                 files_staged = 0;
    uint64_t                 dirs_staged  = 0;
    uint64_t                 bytes_staged = 0;
    std::vector<std::string> rel_paths;
};

const char* PolicyName(DndPolicy p);
DndPolicy   ParsePolicyName(const std::string& s);

// Sanitize a relative drag-and-drop path: normalizes '\' -> '/', strips leading
// slashes, rejects empty paths, NUL/control chars, drive prefixes ("C:"), and
// any ".." traversal segment. Returns empty string if unsafe/invalid.
std::string SanitizeRelPath(const std::string& raw);

// Percent-encode/decode UTF-8 relative paths while preserving '/' separators.
std::string UrlEncodePath(const std::string& rel_path);
std::string UrlDecodePath(const std::string& encoded);

// Wire format (one item per line):
//   <seq>\t<F|D>\t<size_bytes>\t<url_encoded_rel_path>\n
std::string          SerializeItems(const std::vector<DndItem>& items);
std::vector<DndItem> ParseItems(const std::string& wire, DndDirection dir);

class DragDropQueue {
public:
    static constexpr size_t kMaxBufferedItems = 512;

    void      SetPolicy(DndPolicy p);
    DndPolicy Policy() const;
    bool      Allows(DndDirection dir) const;

    // Enqueue a single file or directory drop event. Returns monotonic seq (>0),
    // or 0 if blocked by policy or rel_path fails sanitization.
    uint64_t Enqueue(DndDirection dir, const std::string& rel_path,
                     bool is_dir, uint64_t size_bytes);

    // Return all items in `dir` with seq > since_seq in FIFO order.
    std::vector<DndItem> PollSince(DndDirection dir, uint64_t since_seq) const;

    // Return the latest item in `dir` (for legacy /api/drop compatibility).
    bool Latest(DndDirection dir, DndItem* out) const;

    // Total enqueued count per direction (diagnostics/telemetry).
    uint64_t LatestSeq(DndDirection dir) const;

    void Clear();

private:
    mutable std::mutex   mtx_;
    DndPolicy            policy_ = DndPolicy::Bidirectional;
    uint64_t             h2g_seq_ = 0;
    uint64_t             g2h_seq_ = 0;
    std::vector<DndItem> h2g_;
    std::vector<DndItem> g2h_;
};

// Recursively stage a host file or directory into `share_root` and enqueue
// every created directory and file into `queue` (HostToGuest).
bool StageHostPathToGuest(
    const std::filesystem::path& host_src,
    const std::filesystem::path& share_root,
    DragDropQueue& queue,
    StageSummary* out_summary = nullptr,
    std::string* err = nullptr);

// Stage a guest-uploaded file or directory into `share_root / "FromGuest" / rel_path`
// (and optional `host_mirror_dir / rel_path`) and enqueue into `queue` (GuestToHost).
bool StageGuestPayloadToHost(
    const std::string& raw_rel_path,
    bool is_dir,
    const void* data,
    size_t size_bytes,
    const std::filesystem::path& share_root,
    DragDropQueue& queue,
    std::filesystem::path* out_host_path = nullptr,
    DndItem* out_item = nullptr,
    std::string* err = nullptr);

} // namespace noware::dnd
