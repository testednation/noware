#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace noware::gpu {

enum class GpuMode {
    VgaBochs,
    Svga3d,     // VMware SVGA-II / SVGA3D -> Host Direct3D 11 (Windows guest 3D primary)
    VirtioGpu,  // virtio-gpu 2D/3D (VirGL/Venus -> Host D3D11/OpenGL)
};

struct HostGpuInfo {
    std::string adapter_name;
    uint64_t dedicated_vram_mb = 0;
    uint32_t vendor_id = 0;
    uint32_t device_id = 0;
    bool is_hardware = false;
    std::string feature_level;
};

// Enumerates host GPUs via DXGI (Windows) or returns an empty list on non-Windows hosts.
std::vector<HostGpuInfo> EnumerateHostGpus();

struct DisplaySurface {
    uint32_t width = 1024;
    uint32_t height = 768;
    uint32_t pitch = 1024 * 4;
    uint64_t generation = 0;
    bool accelerated_3d = false;
    void* shared_dxgi_handle = nullptr; // HANDLE to shared ID3D11Texture2D for zero-copy UI present
    std::vector<uint32_t> bgra_pixels;  // CPU-side BGRA8888 shadow/fallback framebuffer
};

class FramebufferHub {
public:
    void Resize(uint32_t width, uint32_t height);
    void UpdateRegion(uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint32_t* bgra, uint32_t src_pitch_px);
    void UpdateFull(const uint32_t* bgra, uint32_t width, uint32_t height);
    void SetSharedDxgiHandle(void* handle, uint32_t width, uint32_t height, bool is_3d);

    bool Snapshot(DisplaySurface& out, uint64_t last_seen_gen) const;
    void GetDimensions(uint32_t& w, uint32_t& h, bool& is_3d) const;

private:
    mutable std::mutex mtx_;
    DisplaySurface surface_;
};

} // namespace noware::gpu
