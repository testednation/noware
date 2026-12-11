#include "noware/gpu.h"
#include <algorithm>
#include <cstring>

namespace noware::gpu {

void FramebufferHub::Resize(uint32_t width, uint32_t height) {
    if (width == 0 || height == 0) return;
    std::lock_guard<std::mutex> lk(mtx_);
    surface_.width = width;
    surface_.height = height;
    surface_.pitch = width * 4;
    surface_.bgra_pixels.assign((size_t)width * height, 0xFF10141Cu);
    surface_.generation++;
}

void FramebufferHub::UpdateRegion(uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint32_t* bgra, uint32_t src_pitch_px) {
    if (!bgra || w == 0 || h == 0) return;
    std::lock_guard<std::mutex> lk(mtx_);
    if (surface_.bgra_pixels.empty()) {
        surface_.width = std::max(surface_.width, x + w);
        surface_.height = std::max(surface_.height, y + h);
        surface_.pitch = surface_.width * 4;
        surface_.bgra_pixels.assign((size_t)surface_.width * surface_.height, 0xFF10141Cu);
    }
    uint32_t cw = std::min(w, (x < surface_.width) ? (surface_.width - x) : 0u);
    uint32_t ch = std::min(h, (y < surface_.height) ? (surface_.height - y) : 0u);
    for (uint32_t row = 0; row < ch; ++row) {
        std::memcpy(
            surface_.bgra_pixels.data() + (size_t)(y + row) * surface_.width + x,
            bgra + (size_t)row * src_pitch_px,
            (size_t)cw * 4);
    }
    surface_.generation++;
}

void FramebufferHub::UpdateFull(const uint32_t* bgra, uint32_t width, uint32_t height) {
    if (!bgra || width == 0 || height == 0) return;
    std::lock_guard<std::mutex> lk(mtx_);
    surface_.width = width;
    surface_.height = height;
    surface_.pitch = width * 4;
    surface_.bgra_pixels.assign(bgra, bgra + (size_t)width * height);
    surface_.generation++;
}

void FramebufferHub::SetSharedDxgiHandle(void* handle, uint32_t width, uint32_t height, bool is_3d) {
    std::lock_guard<std::mutex> lk(mtx_);
    surface_.shared_dxgi_handle = handle;
    surface_.width = width;
    surface_.height = height;
    surface_.pitch = width * 4;
    surface_.accelerated_3d = is_3d;
    surface_.generation++;
}

bool FramebufferHub::Snapshot(DisplaySurface& out, uint64_t last_seen_gen) const {
    std::lock_guard<std::mutex> lk(mtx_);
    if (surface_.generation == last_seen_gen) return false;
    out = surface_;
    return true;
}

void FramebufferHub::GetDimensions(uint32_t& w, uint32_t& h, bool& is_3d) const {
    std::lock_guard<std::mutex> lk(mtx_);
    w = surface_.width;
    h = surface_.height;
    is_3d = surface_.accelerated_3d;
}

} // namespace noware::gpu
