// NoWare WSLg-Style Seamless Linux GUI Window Bridge (src/vmm/wslg_bridge.cpp)
// Streams individual Wayland/X11 surfaces, input events, clipboard UTF-8, and PCM
// audio over VirtIO-VSOCK (port 51910) / localhost TCP without Hyper-V.

#include "noware/v212_features.h"
#include <algorithm>
#include <cstring>

namespace noware::wslg {

namespace {
constexpr uint32_t kWireMagic = 0x474C5357u; // "WSLG"

void PutU16(std::vector<uint8_t>& b, uint16_t v) {
    b.push_back((uint8_t)(v & 0xFF));
    b.push_back((uint8_t)((v >> 8) & 0xFF));
}
void PutU32(std::vector<uint8_t>& b, uint32_t v) {
    for (int i = 0; i < 4; ++i) b.push_back((uint8_t)((v >> (i * 8)) & 0xFF));
}
uint16_t GetU16(const uint8_t* p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}
uint32_t GetU32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
} // namespace

std::vector<uint8_t> EncodePacket(const WirePacket& pkt) {
    std::vector<uint8_t> out;
    out.reserve(16 + pkt.payload.size());
    PutU32(out, kWireMagic);
    PutU16(out, static_cast<uint16_t>(pkt.type));
    PutU16(out, 0);
    PutU32(out, pkt.surface_id);
    PutU32(out, static_cast<uint32_t>(pkt.payload.size()));
    out.insert(out.end(), pkt.payload.begin(), pkt.payload.end());
    return out;
}

bool DecodePacket(const uint8_t* data, size_t len, WirePacket& out, size_t* consumed) {
    if (!data || len < 16) return false;
    if (GetU32(data) != kWireMagic) return false;
    uint16_t type = GetU16(data + 4);
    uint32_t sid = GetU32(data + 8);
    uint32_t plen = GetU32(data + 12);
    if (plen > 64u * 1024u * 1024u || 16u + plen > len) return false;
    out.type = static_cast<MsgType>(type);
    out.surface_id = sid;
    out.payload.assign(data + 16, data + 16 + plen);
    if (consumed) *consumed = 16u + plen;
    return true;
}

WirePacket SeamlessCompositor::MakeSurfaceCreate(uint32_t id, const std::string& title,
                                                 uint32_t w, uint32_t h, uint32_t dpi_pct) const {
    WirePacket p;
    p.type = MsgType::SurfaceCreate;
    p.surface_id = id;
    PutU32(p.payload, w);
    PutU32(p.payload, h);
    PutU32(p.payload, dpi_pct);
    PutU32(p.payload, static_cast<uint32_t>(title.size()));
    p.payload.insert(p.payload.end(), title.begin(), title.end());
    return p;
}

WirePacket SeamlessCompositor::MakeSurfaceCommit(uint32_t id, uint32_t w, uint32_t h, const uint32_t* bgra) const {
    WirePacket p;
    p.type = MsgType::SurfaceCommit;
    p.surface_id = id;
    PutU32(p.payload, w);
    PutU32(p.payload, h);
    size_t bytes = (size_t)w * h * 4;
    if (bgra && bytes > 0) {
        const auto* raw = reinterpret_cast<const uint8_t*>(bgra);
        p.payload.insert(p.payload.end(), raw, raw + bytes);
    }
    return p;
}

WirePacket SeamlessCompositor::MakeClipboardSync(const std::string& utf8_text) const {
    WirePacket p;
    p.type = MsgType::ClipboardSync;
    p.surface_id = 0;
    p.payload.assign(utf8_text.begin(), utf8_text.end());
    return p;
}

WirePacket SeamlessCompositor::MakeInputKey(uint32_t id, uint32_t scancode, bool pressed) const {
    WirePacket p;
    p.type = MsgType::InputKey;
    p.surface_id = id;
    PutU32(p.payload, scancode);
    PutU32(p.payload, pressed ? 1u : 0u);
    return p;
}

WirePacket SeamlessCompositor::MakeInputMouse(uint32_t id, int32_t x, int32_t y, uint32_t buttons) const {
    WirePacket p;
    p.type = MsgType::InputMouse;
    p.surface_id = id;
    PutU32(p.payload, static_cast<uint32_t>(x));
    PutU32(p.payload, static_cast<uint32_t>(y));
    PutU32(p.payload, buttons);
    return p;
}

bool SeamlessCompositor::HandlePacket(const WirePacket& pkt) {
    switch (pkt.type) {
        case MsgType::SurfaceCreate: {
            if (pkt.payload.size() < 16) return false;
            uint32_t w = std::clamp(GetU32(pkt.payload.data() + 0), 1u, 7680u);
            uint32_t h = std::clamp(GetU32(pkt.payload.data() + 4), 1u, 4320u);
            uint32_t dpi = std::clamp(GetU32(pkt.payload.data() + 8), 50u, 400u);
            uint32_t tlen = GetU32(pkt.payload.data() + 12);
            if (16u + tlen > pkt.payload.size()) return false;
            SeamlessSurface s;
            s.surface_id = pkt.surface_id;
            s.width = w;
            s.height = h;
            s.dpi_scale_pct = dpi;
            s.title.assign(reinterpret_cast<const char*>(pkt.payload.data() + 16), tlen);
            s.pixels.assign((size_t)w * h, 0xFF181C24u);
            surfaces_[pkt.surface_id] = std::move(s);
            return true;
        }
        case MsgType::SurfaceCommit: {
            auto it = surfaces_.find(pkt.surface_id);
            if (it == surfaces_.end() || pkt.payload.size() < 8) return false;
            uint32_t w = std::clamp(GetU32(pkt.payload.data() + 0), 1u, 7680u);
            uint32_t h = std::clamp(GetU32(pkt.payload.data() + 4), 1u, 4320u);
            size_t need = (size_t)w * h * 4;
            if (8u + need > pkt.payload.size()) return false;
            it->second.width = w;
            it->second.height = h;
            it->second.pixels.resize((size_t)w * h);
            std::memcpy(it->second.pixels.data(), pkt.payload.data() + 8, need);
            it->second.commit_count++;
            return true;
        }
        case MsgType::SurfaceDestroy:
            return surfaces_.erase(pkt.surface_id) > 0;
        case MsgType::InputKey:
        case MsgType::InputMouse:
            input_events_++;
            return true;
        case MsgType::ClipboardSync:
            clipboard_utf8_.assign(pkt.payload.begin(), pkt.payload.end());
            return true;
        case MsgType::AudioPcm:
            audio_frames_++;
            return true;
        default:
            return false;
    }
}

const SeamlessSurface* SeamlessCompositor::FindSurface(uint32_t id) const {
    auto it = surfaces_.find(id);
    return (it == surfaces_.end()) ? nullptr : &it->second;
}

} // namespace noware::wslg
