#include "noware/gpu.h"
#include <algorithm>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dxgi.h>
#include <wrl/client.h>
#endif

namespace noware::gpu {

std::vector<HostGpuInfo> EnumerateHostGpus() {
    std::vector<HostGpuInfo> out;
#ifdef _WIN32
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(factory.GetAddressOf())))) {
        return out;
    }
    for (UINT i = 0; i < 16; ++i) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(i, &adapter) == DXGI_ERROR_NOT_FOUND) break;
        if (!adapter) continue;
        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(adapter->GetDesc1(&desc))) continue;
        HostGpuInfo info{};
        int n = WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, nullptr, 0, nullptr, nullptr);
        if (n > 1) {
            info.adapter_name.resize((size_t)n - 1);
            WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, info.adapter_name.data(), n - 1, nullptr, nullptr);
        }
        info.dedicated_vram_mb = (uint64_t)(desc.DedicatedVideoMemory / (1024ULL * 1024ULL));
        info.vendor_id = desc.VendorId;
        info.device_id = desc.DeviceId;
        info.is_hardware = (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0;
        info.feature_level = "Direct3D 11";
        out.push_back(std::move(info));
    }
    // Prefer discrete/hardware adapters first, sorted by dedicated VRAM descending
    std::stable_sort(out.begin(), out.end(), [](const HostGpuInfo& a, const HostGpuInfo& b) {
        if (a.is_hardware != b.is_hardware) return a.is_hardware > b.is_hardware;
        return a.dedicated_vram_mb > b.dedicated_vram_mb;
    });
#endif
    return out;
}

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
