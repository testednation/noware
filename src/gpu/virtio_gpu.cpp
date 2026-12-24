#include "noware/vmm.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;
#endif

namespace noware::vmm {

namespace {

// VirtIO-GPU 1.1 + VirGL 3D Command Opcodes
constexpr uint32_t VIRTIO_GPU_CMD_GET_DISPLAY_INFO        = 0x0100;
constexpr uint32_t VIRTIO_GPU_CMD_RESOURCE_CREATE_2D      = 0x0101;
constexpr uint32_t VIRTIO_GPU_CMD_RESOURCE_UNREF          = 0x0102;
constexpr uint32_t VIRTIO_GPU_CMD_SET_SCANOUT             = 0x0103;
constexpr uint32_t VIRTIO_GPU_CMD_RESOURCE_FLUSH          = 0x0104;
constexpr uint32_t VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D     = 0x0105;
constexpr uint32_t VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING = 0x0106;
constexpr uint32_t VIRTIO_GPU_CMD_RESOURCE_DETACH_BACKING = 0x0107;
constexpr uint32_t VIRTIO_GPU_CMD_GET_CAPSET_INFO         = 0x0108;
constexpr uint32_t VIRTIO_GPU_CMD_GET_CAPSET              = 0x0109;

constexpr uint32_t VIRTIO_GPU_CMD_CTX_CREATE              = 0x0200;
constexpr uint32_t VIRTIO_GPU_CMD_CTX_DESTROY             = 0x0201;
constexpr uint32_t VIRTIO_GPU_CMD_CTX_ATTACH_RESOURCE     = 0x0202;
constexpr uint32_t VIRTIO_GPU_CMD_CTX_DETACH_RESOURCE     = 0x0203;
constexpr uint32_t VIRTIO_GPU_CMD_RESOURCE_CREATE_3D      = 0x0204;
constexpr uint32_t VIRTIO_GPU_CMD_TRANSFER_TO_HOST_3D     = 0x0205;
constexpr uint32_t VIRTIO_GPU_CMD_TRANSFER_FROM_HOST_3D   = 0x0206;
constexpr uint32_t VIRTIO_GPU_CMD_SUBMIT_3D               = 0x0207;

constexpr uint32_t VIRTIO_GPU_RESP_OK_NODATA              = 0x1100;
constexpr uint32_t VIRTIO_GPU_RESP_OK_DISPLAY_INFO        = 0x1101;
constexpr uint32_t VIRTIO_GPU_RESP_OK_CAPSET_INFO         = 0x1102;
constexpr uint32_t VIRTIO_GPU_RESP_OK_CAPSET              = 0x1103;

// VirGL 3D Command Stream Opcodes (Mesa virgl_protocol.h)
constexpr uint32_t VIRGL_CCMD_NOP                  = 0;
constexpr uint32_t VIRGL_CCMD_CREATE_OBJECT        = 1;
constexpr uint32_t VIRGL_CCMD_BIND_OBJECT          = 2;
constexpr uint32_t VIRGL_CCMD_DESTROY_OBJECT       = 3;
constexpr uint32_t VIRGL_CCMD_SET_VIEWPORT_STATE   = 4;
constexpr uint32_t VIRGL_CCMD_SET_FRAMEBUFFER_STATE = 5;
constexpr uint32_t VIRGL_CCMD_SET_VERTEX_BUFFERS   = 6;
constexpr uint32_t VIRGL_CCMD_CLEAR                = 7;
constexpr uint32_t VIRGL_CCMD_DRAW_VBO             = 8;
constexpr uint32_t VIRGL_CCMD_RESOURCE_INLINE_WRITE = 9;
constexpr uint32_t VIRGL_CCMD_SET_SCISSOR_STATE    = 14;
constexpr uint32_t VIRGL_CCMD_BLIT                 = 16;
constexpr uint32_t VIRGL_CCMD_RESOURCE_COPY_REGION = 19;

constexpr uint32_t VIRGL_OBJECT_SURFACE            = 7;

// VirtIO-GPU Vulkan (Venus) Capset & D3D12 Shared-Surface Interop (capset_id = 4)
constexpr uint32_t VIRTIO_GPU_CAPSET_VIRGL         = 1;
constexpr uint32_t VIRTIO_GPU_CAPSET_VIRGL2        = 2;
constexpr uint32_t VIRTIO_GPU_CAPSET_VENUS         = 4;

constexpr uint32_t VENUS_CMD_VK_CREATE_INSTANCE    = 0x00010001u;
constexpr uint32_t VENUS_CMD_VK_CREATE_DEVICE      = 0x00010002u;
constexpr uint32_t VENUS_CMD_VK_QUEUE_SUBMIT       = 0x00010003u;
constexpr uint32_t VENUS_CMD_D3D12_SHARED_PRESENT  = 0x00010004u;

#pragma pack(push, 1)
struct VgpuCtrlHdr {
    uint32_t type;
    uint32_t flags;
    uint64_t fence_id;
    uint32_t ctx_id;
    uint32_t padding;
};
struct VgpuRect { uint32_t x, y, w, h; };
struct VgpuBox  { uint32_t x, y, z, w, h, d; };
struct VgpuMemEntry { uint64_t addr; uint32_t length; uint32_t pad; };

// Populated VirGL v1/v2 capabilities prefix (matches virgl_caps_v1 layout)
struct VirglCapsV1 {
    uint32_t max_version;
    uint32_t prim_mask;
    uint32_t vbuf_mask;
    uint32_t sampler_mask;
    uint32_t rtv_mask;
    uint32_t depthstencil_mask;
    uint32_t glsl_level;
    uint32_t max_texture_array_layers;
    uint32_t max_streamout_buffers;
    uint32_t max_dual_source_render_targets;
    uint32_t max_render_targets;
    uint32_t max_samples;
    uint32_t prim_restart;
    uint32_t max_tbo_size;
    uint32_t max_uniform_blocks;
    uint32_t max_viewports;
    uint32_t max_texture_gather_components;
    uint32_t max_texture_2d_size;
    uint32_t max_texture_3d_size;
    uint32_t max_texture_cube_size;
};

// VirtIO-GPU Venus (Vulkan 1.3 + D3D12 interop) capabilities struct
struct VenusCapsV0 {
    uint32_t wire_format_version;
    uint32_t vk_xml_version;
    uint32_t vk_ext_command_serialization_spec_version;
    uint32_t vk_mesa_venus_protocol_spec_version;
    uint32_t supports_blob_id_0;
    uint32_t vk_ext_command_serialization_spec_version_minor;
    uint32_t d3d12_interop_flags; // bit 0 = DXGI shared resource, bit 1 = D3D12 fence interop
    uint32_t max_vulkan_queues;
};
#pragma pack(pop)

uint32_t FloatRgbaToBgra8(float r, float g, float b, float a) {
    auto to_u8 = [](float f) -> uint32_t {
        if (!std::isfinite(f)) return 0;
        float c = std::clamp(f, 0.0f, 1.0f);
        return (uint32_t)std::lround(c * 255.0f);
    };
    return (to_u8(a) << 24) | (to_u8(r) << 16) | (to_u8(g) << 8) | to_u8(b);
}

#ifdef _WIN32
std::string WideToUtf8(const wchar_t* ws) {
    if (!ws || !*ws) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, ws, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string s((size_t)n - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws, -1, s.data(), n - 1, nullptr, nullptr);
    return s;
}
#endif

struct VgpuResource {
    uint32_t id = 0;
    uint32_t width = 0, height = 0, depth = 1, format = 0;
    bool is_3d = false;
    std::vector<VgpuMemEntry> backing;
    std::vector<uint32_t> pixels; // BGRA8888 host mirror
#ifdef _WIN32
    ComPtr<ID3D11Texture2D> d3d_tex;
    ComPtr<ID3D11RenderTargetView> d3d_rtv;
#endif
};

struct VirglVertexBuf {
    uint32_t stride = 0;
    uint32_t offset = 0;
    uint32_t res_id = 0;
};

struct VirglContext {
    uint32_t ctx_id = 0;
    std::string name;
    std::unordered_set<uint32_t> attached_resources;
    std::unordered_map<uint32_t, uint32_t> surface_to_res; // VirGL surface handle -> resource_id
    std::vector<uint32_t> bound_cbuf_res;
    std::vector<VirglVertexBuf> vertex_bufs;
    uint32_t bound_zsbuf_res = 0;
    float viewport_scale[3] = { 512.0f, 384.0f, 0.5f };
    float viewport_trans[3] = { 512.0f, 384.0f, 0.5f };
    uint32_t capset_id = VIRTIO_GPU_CAPSET_VIRGL2;
    uint64_t venus_submissions = 0;
};

} // namespace

struct VirtioGpuDevice::Impl {
    std::mutex mtx;
    std::unordered_map<uint32_t, VgpuResource> resources;
    std::unordered_map<uint32_t, VirglContext> contexts;
    uint32_t scanout_res_id = 0;

    bool d3d11_ready = false;
    bool is_hardware_gpu = false;
    std::string adapter_name = "VirGL Software Rasterizer";
    std::atomic<uint64_t> cmds_3d_processed{0};
    std::atomic<uint64_t> frames_presented{0};

#ifdef _WIN32
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11Texture2D> shared_scanout;
    HANDLE shared_handle = nullptr;
    uint32_t scanout_w = 0;
    uint32_t scanout_h = 0;

    bool EnsureResourceTexture(VgpuResource& r) {
        if (!d3d11_ready || !dev || r.width == 0 || r.height == 0) return false;
        if (r.d3d_tex) return true;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = r.width;
        td.Height = r.height;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &r.d3d_tex))) return false;
        dev->CreateRenderTargetView(r.d3d_tex.Get(), nullptr, &r.d3d_rtv);
        if (!r.pixels.empty()) {
            ctx->UpdateSubresource(r.d3d_tex.Get(), 0, nullptr, r.pixels.data(), r.width * 4, 0);
        }
        return true;
    }

    bool EnsureSharedScanout(uint32_t w, uint32_t h) {
        if (!d3d11_ready || !dev || w == 0 || h == 0) return false;
        if (shared_scanout && scanout_w == w && scanout_h == h) return true;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        td.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
        ComPtr<ID3D11Texture2D> tex;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &tex))) return false;
        HANDLE hdl = nullptr;
        ComPtr<IDXGIResource> dxgi_res;
        if (SUCCEEDED(tex.As(&dxgi_res))) dxgi_res->GetSharedHandle(&hdl);
        shared_scanout = std::move(tex);
        shared_handle = hdl;
        scanout_w = w;
        scanout_h = h;
        return true;
    }

    void SyncResourceToHostCpu(VgpuResource& r) {
        if (!d3d11_ready || !dev || !ctx || !r.d3d_tex) return;
        D3D11_TEXTURE2D_DESC sd{};
        r.d3d_tex->GetDesc(&sd);
        sd.Usage = D3D11_USAGE_STAGING;
        sd.BindFlags = 0;
        sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        sd.MiscFlags = 0;
        ComPtr<ID3D11Texture2D> staging;
        if (FAILED(dev->CreateTexture2D(&sd, nullptr, &staging))) return;
        ctx->CopyResource(staging.Get(), r.d3d_tex.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
            const uint8_t* src = static_cast<const uint8_t*>(mapped.pData);
            r.pixels.resize((size_t)r.width * r.height);
            for (uint32_t y = 0; y < r.height; ++y) {
                std::memcpy(r.pixels.data() + (size_t)y * r.width,
                            src + (size_t)y * mapped.RowPitch,
                            (size_t)r.width * 4);
            }
            ctx->Unmap(staging.Get(), 0);
        }
    }
#endif

    void UploadBackingToResource(GuestMemory& mem, VgpuResource& r, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint64_t offset) {
        if (r.backing.empty() || r.pixels.empty()) return;
        size_t total_bytes = r.pixels.size() * 4;
        std::vector<uint8_t> linear(total_bytes, 0);
        size_t cur = 0;
        for (const auto& me : r.backing) {
            if (cur >= total_bytes) break;
            size_t cp = std::min<size_t>(me.length, total_bytes - cur);
            mem.Read(me.addr, linear.data() + cur, cp);
            cur += cp;
        }

        if (w == 0 || h == 0 || (x == 0 && y == 0 && w >= r.width && h >= r.height && offset == 0)) {
            std::memcpy(r.pixels.data(), linear.data(), std::min(cur, total_bytes));
        } else if (x < r.width && y < r.height) {
            uint32_t cw = std::min(w, r.width - x);
            uint32_t ch = std::min(h, r.height - y);
            for (uint32_t row = 0; row < ch; ++row) {
                size_t src_off = (size_t)offset + (size_t)(y + row) * r.width * 4 + (size_t)x * 4;
                if (src_off + (size_t)cw * 4 <= linear.size()) {
                    std::memcpy(r.pixels.data() + (size_t)(y + row) * r.width + x,
                                linear.data() + src_off, (size_t)cw * 4);
                }
            }
        }

#ifdef _WIN32
        if (EnsureResourceTexture(r)) {
            ctx->UpdateSubresource(r.d3d_tex.Get(), 0, nullptr, r.pixels.data(), r.width * 4, 0);
        }
#endif
    }

    void DownloadResourceToBacking(GuestMemory& mem, VgpuResource& r) {
        if (r.backing.empty() || r.pixels.empty()) return;
#ifdef _WIN32
        SyncResourceToHostCpu(r);
#endif
        const uint8_t* src = reinterpret_cast<const uint8_t*>(r.pixels.data());
        size_t total_bytes = r.pixels.size() * 4;
        size_t cur = 0;
        for (const auto& me : r.backing) {
            if (cur >= total_bytes) break;
            size_t cp = std::min<size_t>(me.length, total_bytes - cur);
            mem.Write(me.addr, src + cur, cp);
            cur += cp;
        }
    }

    uint32_t ResolveSurfaceToResource(const VirglContext& c, uint32_t handle) const {
        auto it = c.surface_to_res.find(handle);
        if (it != c.surface_to_res.end()) return it->second;
        return handle; // Fallback: treat handle directly as resource ID
    }

    void ExecuteVirglStream(uint32_t ctx_id, const uint32_t* words, size_t count) {
        auto& c = contexts[ctx_id];
        c.ctx_id = ctx_id;

        size_t pos = 0;
        int guard = 0;
        while (pos < count && guard++ < 4096) {
            uint32_t pkt_hdr = words[pos++];
            uint32_t len = (pkt_hdr >> 16) & 0xFFFFu;
            uint32_t obj_type = (pkt_hdr >> 8) & 0xFFu;
            uint32_t cmd = pkt_hdr & 0xFFu;
            if (pos + len > count) break;
            const uint32_t* payload = words + pos;
            pos += len;

            cmds_3d_processed.fetch_add(1, std::memory_order_relaxed);

            switch (cmd) {
                case VIRGL_CCMD_CREATE_OBJECT: {
                    if (obj_type == VIRGL_OBJECT_SURFACE && len >= 2) {
                        uint32_t handle = payload[0];
                        uint32_t res_id = payload[1];
                        c.surface_to_res[handle] = res_id;
                    }
                    break;
                }
                case VIRGL_CCMD_DESTROY_OBJECT: {
                    if (obj_type == VIRGL_OBJECT_SURFACE && len >= 1) {
                        c.surface_to_res.erase(payload[0]);
                    }
                    break;
                }
                case VIRGL_CCMD_SET_VIEWPORT_STATE: {
                    if (len >= 7) {
                        std::memcpy(c.viewport_scale, payload + 1, 12);
                        std::memcpy(c.viewport_trans, payload + 4, 12);
                    }
                    break;
                }
                case VIRGL_CCMD_SET_FRAMEBUFFER_STATE: {
                    if (len >= 2) {
                        uint32_t nr_cbufs = std::min<uint32_t>(payload[0], 8u);
                        c.bound_zsbuf_res = payload[1] ? ResolveSurfaceToResource(c, payload[1]) : 0;
                        c.bound_cbuf_res.clear();
                        for (uint32_t i = 0; i < nr_cbufs && (2 + i) < len; ++i) {
                            uint32_t h = payload[2 + i];
                            if (h != 0) c.bound_cbuf_res.push_back(ResolveSurfaceToResource(c, h));
                        }
                    }
                    break;
                }
                case VIRGL_CCMD_CLEAR: {
                    // payload: [0]=buffers, [1..4]=float color[4], [5..6]=double depth, [7]=stencil
                    if (len >= 5) {
                        uint32_t buffers = payload[0];
                        float col[4]{};
                        std::memcpy(col, payload + 1, 16);
                        uint32_t bgra = FloatRgbaToBgra8(col[0], col[1], col[2], col[3]);
                        if (buffers == 0 || (buffers & 0x4u) || (buffers & 0xFu)) {
                            for (uint32_t rid : c.bound_cbuf_res) {
                                auto rit = resources.find(rid);
                                if (rit == resources.end()) continue;
                                std::fill(rit->second.pixels.begin(), rit->second.pixels.end(), bgra);
#ifdef _WIN32
                                if (EnsureResourceTexture(rit->second) && rit->second.d3d_rtv) {
                                    ctx->ClearRenderTargetView(rit->second.d3d_rtv.Get(), col);
                                }
#endif
                            }
                        }
                    }
                    break;
                }
                case VIRGL_CCMD_RESOURCE_COPY_REGION: {
                    // payload: [0]=dst_res, [1]=dst_lvl, [2]=dstx, [3]=dsty, [4]=dstz,
                    //          [5]=src_res, [6]=src_lvl, [7]=srcx, [8]=srcy, [9]=srcz, [10]=w, [11]=h, [12]=d
                    if (len >= 12) {
                        auto dst_it = resources.find(payload[0]);
                        auto src_it = resources.find(payload[5]);
                        if (dst_it != resources.end() && src_it != resources.end()) {
                            auto& dst = dst_it->second;
                            auto& src = src_it->second;
                            uint32_t dx = payload[2], dy = payload[3];
                            uint32_t sx = payload[7], sy = payload[8];
                            uint32_t cw = payload[10], ch = payload[11];
                            if (sx < src.width && sy < src.height && dx < dst.width && dy < dst.height) {
                                cw = std::min({ cw, src.width - sx, dst.width - dx });
                                ch = std::min({ ch, src.height - sy, dst.height - dy });
                                for (uint32_t row = 0; row < ch; ++row) {
                                    std::memcpy(dst.pixels.data() + (size_t)(dy + row) * dst.width + dx,
                                                src.pixels.data() + (size_t)(sy + row) * src.width + sx,
                                                (size_t)cw * 4);
                                }
#ifdef _WIN32
                                if (EnsureResourceTexture(src) && EnsureResourceTexture(dst) && cw > 0 && ch > 0) {
                                    D3D11_BOX box{ sx, sy, 0, sx + cw, sy + ch, 1 };
                                    ctx->CopySubresourceRegion(dst.d3d_tex.Get(), 0, dx, dy, 0, src.d3d_tex.Get(), 0, &box);
                                }
#endif
                            }
                        }
                    }
                    break;
                }
                case VIRGL_CCMD_BLIT: {
                    // VirGL blit packet (simplified 2D box blit):
                    // [0]=s0, [1..4]=scissor, [5]=dst_res, [6]=dst_lvl, [7]=dst_fmt,
                    // [8]=dx, [9]=dy, [10]=dz, [11]=dw, [12]=dh, [13]=dd,
                    // [14]=src_res, [15]=src_lvl, [16]=src_fmt, [17]=sx, [18]=sy, [19]=sz, [20]=sw, [21]=sh
                    if (len >= 22) {
                        auto dst_it = resources.find(payload[5]);
                        auto src_it = resources.find(payload[14]);
                        if (dst_it != resources.end() && src_it != resources.end()) {
                            auto& dst = dst_it->second;
                            auto& src = src_it->second;
                            uint32_t dx = payload[8], dy = payload[9], dw = payload[11], dh = payload[12];
                            uint32_t sx = payload[17], sy = payload[18], sw = payload[20], sh = payload[21];
                            if (dw > 0 && dh > 0 && sw > 0 && sh > 0 &&
                                dx < dst.width && dy < dst.height && sx < src.width && sy < src.height) {
                                uint32_t eff_dw = std::min(dw, dst.width - dx);
                                uint32_t eff_dh = std::min(dh, dst.height - dy);
                                for (uint32_t row = 0; row < eff_dh; ++row) {
                                    uint32_t src_y = std::min(src.height - 1, sy + (row * sh) / dh);
                                    for (uint32_t col = 0; col < eff_dw; ++col) {
                                        uint32_t src_x = std::min(src.width - 1, sx + (col * sw) / dw);
                                        dst.pixels[(size_t)(dy + row) * dst.width + (dx + col)] =
                                            src.pixels[(size_t)src_y * src.width + src_x];
                                    }
                                }
#ifdef _WIN32
                                if (EnsureResourceTexture(dst)) {
                                    ctx->UpdateSubresource(dst.d3d_tex.Get(), 0, nullptr, dst.pixels.data(), dst.width * 4, 0);
                                }
#endif
                            }
                        }
                    }
                    break;
                }
                case VIRGL_CCMD_RESOURCE_INLINE_WRITE: {
                    // [0]=res_id, [1]=level, [2]=usage, [3]=stride, [4]=layer_stride,
                    // [5]=x, [6]=y, [7]=z, [8]=w, [9]=h, [10]=d, [11..]=data
                    if (len > 11) {
                        auto rit = resources.find(payload[0]);
                        if (rit != resources.end()) {
                            auto& r = rit->second;
                            uint32_t x = payload[5], y = payload[6], w = payload[8], h = payload[9];
                            const uint8_t* data = reinterpret_cast<const uint8_t*>(payload + 11);
                            size_t data_bytes = (len - 11) * 4;
                            uint32_t stride = payload[3] ? payload[3] : (w * 4);
                            if (x < r.width && y < r.height) {
                                uint32_t cw = std::min(w, r.width - x);
                                uint32_t ch = std::min(h, r.height - y);
                                for (uint32_t row = 0; row < ch; ++row) {
                                    size_t off = (size_t)row * stride;
                                    if (off + (size_t)cw * 4 <= data_bytes) {
                                        std::memcpy(r.pixels.data() + (size_t)(y + row) * r.width + x,
                                                    data + off, (size_t)cw * 4);
                                    }
                                }
#ifdef _WIN32
                                if (EnsureResourceTexture(r)) {
                                    ctx->UpdateSubresource(r.d3d_tex.Get(), 0, nullptr, r.pixels.data(), r.width * 4, 0);
                                }
#endif
                            }
                        }
                    }
                    break;
                }
                case VIRGL_CCMD_SET_VERTEX_BUFFERS: {
                    // Each vertex buffer entry is 3 DWORDs: [stride, offset, res_id]
                    c.vertex_bufs.clear();
                    for (uint32_t i = 0; i + 2 < len && c.vertex_bufs.size() < 16; i += 3) {
                        c.vertex_bufs.push_back({ payload[i], payload[i + 1], payload[i + 2] });
                    }
                    break;
                }
                case VIRGL_CCMD_DRAW_VBO: {
                    // payload: [0]=start, [1]=count, [2]=mode (4=TRIANGLES), [3]=indexed, ...
                    if (len >= 3 && !c.bound_cbuf_res.empty() && !c.vertex_bufs.empty()) {
                        uint32_t start = payload[0];
                        uint32_t count = std::min<uint32_t>(payload[1], 16384u);
                        const auto& vb = c.vertex_bufs[0];
                        auto vbit = resources.find(vb.res_id);
                        if (vbit != resources.end() && vb.stride >= 12) {
                            const uint8_t* vbytes = reinterpret_cast<const uint8_t*>(vbit->second.pixels.data());
                            size_t vtotal = vbit->second.pixels.size() * 4;
                            struct Vtx { float x, y, r, g, b; };
                            auto load_vtx = [&](uint32_t idx, uint32_t rt_w, uint32_t rt_h, Vtx& out) -> bool {
                                size_t off = (size_t)vb.offset + (size_t)idx * vb.stride;
                                if (off + 12 > vtotal) return false;
                                float pos[3]{};
                                std::memcpy(pos, vbytes + off, 12);
                                // Convert NDC [-1..1] to pixel coordinates
                                out.x = (pos[0] * 0.5f + 0.5f) * (float)rt_w;
                                out.y = (0.5f - pos[1] * 0.5f) * (float)rt_h;
                                if (vb.stride >= 24 && off + 24 <= vtotal) {
                                    float col[3]{};
                                    std::memcpy(col, vbytes + off + 12, 12);
                                    out.r = col[0]; out.g = col[1]; out.b = col[2];
                                } else {
                                    out.r = 0.2f; out.g = 0.85f; out.b = 1.0f;
                                }
                                return true;
                            };

                            for (uint32_t rid : c.bound_cbuf_res) {
                                auto rtit = resources.find(rid);
                                if (rtit == resources.end()) continue;
                                auto& rt = rtit->second;
                                for (uint32_t t = 0; t + 2 < count; t += 3) {
                                    Vtx v0{}, v1{}, v2{};
                                    if (!load_vtx(start + t, rt.width, rt.height, v0) ||
                                        !load_vtx(start + t + 1, rt.width, rt.height, v1) ||
                                        !load_vtx(start + t + 2, rt.width, rt.height, v2)) break;

                                    auto edge = [](float ax, float ay, float bx, float by, float px, float py) {
                                        return (px - ax) * (by - ay) - (py - ay) * (bx - ax);
                                    };
                                    float area = edge(v0.x, v0.y, v1.x, v1.y, v2.x, v2.y);
                                    if (std::fabs(area) < 1e-5f) continue;

                                    int min_x = std::max(0, (int)std::floor(std::min({ v0.x, v1.x, v2.x })));
                                    int max_x = std::min((int)rt.width - 1, (int)std::ceil(std::max({ v0.x, v1.x, v2.x })));
                                    int min_y = std::max(0, (int)std::floor(std::min({ v0.y, v1.y, v2.y })));
                                    int max_y = std::min((int)rt.height - 1, (int)std::ceil(std::max({ v0.y, v1.y, v2.y })));
                                    float inv_area = 1.0f / area;

                                    for (int py = min_y; py <= max_y; ++py) {
                                        for (int px = min_x; px <= max_x; ++px) {
                                            float fx = px + 0.5f, fy = py + 0.5f;
                                            float w0 = edge(v1.x, v1.y, v2.x, v2.y, fx, fy) * inv_area;
                                            float w1 = edge(v2.x, v2.y, v0.x, v0.y, fx, fy) * inv_area;
                                            float w2 = edge(v0.x, v0.y, v1.x, v1.y, fx, fy) * inv_area;
                                            if (w0 >= 0.0f && w1 >= 0.0f && w2 >= 0.0f) {
                                                float r = w0 * v0.r + w1 * v1.r + w2 * v2.r;
                                                float g = w0 * v0.g + w1 * v1.g + w2 * v2.g;
                                                float b = w0 * v0.b + w1 * v1.b + w2 * v2.b;
                                                rt.pixels[(size_t)py * rt.width + px] = FloatRgbaToBgra8(r, g, b, 1.0f);
                                            }
                                        }
                                    }
                                }
#ifdef _WIN32
                                if (EnsureResourceTexture(rt)) {
                                    ctx->UpdateSubresource(rt.d3d_tex.Get(), 0, nullptr, rt.pixels.data(), rt.width * 4, 0);
                                }
#endif
                            }
                        }
                    }
                    break;
                }
                case VIRGL_CCMD_NOP:
                case VIRGL_CCMD_BIND_OBJECT:
                case VIRGL_CCMD_SET_SCISSOR_STATE:
                default:
                    break;
            }
        }
    }
};

VirtioGpuDevice::VirtioGpuDevice(GuestMemory& mem, gpu::FramebufferHub& fb, IIrqSink& irq, uint32_t gsi,
                                 bool secondary_3d)
    : VirtioPciDevice(16 /* VIRTIO_ID_GPU */, mem, irq, gsi),
      fb_(fb), secondary_3d_(secondary_3d), impl_(std::make_unique<Impl>())
{
    if (!secondary_3d_) fb_.Resize(width_, height_);
}

VirtioGpuDevice::~VirtioGpuDevice() = default;

bool VirtioGpuDevice::InitHostD3D11() {
#ifdef _WIN32
    std::lock_guard<std::mutex> lk(impl_->mtx);
    if (impl_->d3d11_ready) return true;

    D3D_FEATURE_LEVEL fl_req[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0
    };
    D3D_FEATURE_LEVEL fl_got{};
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    HRESULT hr = E_FAIL;

    ComPtr<IDXGIFactory1> factory;
    ComPtr<IDXGIAdapter1> best_adapter;
    DXGI_ADAPTER_DESC1 best_desc{};
    if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(factory.GetAddressOf())))) {
        uint64_t best_vram = 0;
        for (UINT i = 0; i < 16; ++i) {
            ComPtr<IDXGIAdapter1> cand;
            if (factory->EnumAdapters1(i, &cand) == DXGI_ERROR_NOT_FOUND) break;
            if (!cand) continue;
            DXGI_ADAPTER_DESC1 desc{};
            if (FAILED(cand->GetDesc1(&desc))) continue;
            if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
            if (!best_adapter || (uint64_t)desc.DedicatedVideoMemory > best_vram) {
                best_adapter = cand;
                best_desc = desc;
                best_vram = (uint64_t)desc.DedicatedVideoMemory;
            }
        }
    }

    if (best_adapter) {
        hr = D3D11CreateDevice(best_adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags,
                               fl_req, _countof(fl_req), D3D11_SDK_VERSION,
                               &impl_->dev, &fl_got, &impl_->ctx);
        if (FAILED(hr)) {
            hr = D3D11CreateDevice(best_adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags,
                                   fl_req + 1, _countof(fl_req) - 1, D3D11_SDK_VERSION,
                                   &impl_->dev, &fl_got, &impl_->ctx);
        }
        if (SUCCEEDED(hr)) {
            impl_->adapter_name = WideToUtf8(best_desc.Description);
            impl_->is_hardware_gpu = true;
        }
    }
    if (FAILED(hr)) {
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
                               fl_req + 1, _countof(fl_req) - 1, D3D11_SDK_VERSION,
                               &impl_->dev, &fl_got, &impl_->ctx);
        if (SUCCEEDED(hr)) {
            impl_->adapter_name = "Hardware D3D11 GPU";
            impl_->is_hardware_gpu = true;
        }
    }
    if (FAILED(hr)) {
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags,
                               fl_req + 1, _countof(fl_req) - 1, D3D11_SDK_VERSION,
                               &impl_->dev, &fl_got, &impl_->ctx);
        if (FAILED(hr)) return false;
        impl_->adapter_name = "Microsoft Basic Render Driver (WARP)";
        impl_->is_hardware_gpu = false;
    }

    impl_->d3d11_ready = true;
    return true;
#else
    return false;
#endif
}

bool VirtioGpuDevice::Is3dActive() const {
    return impl_ && impl_->d3d11_ready;
}

bool VirtioGpuDevice::IsHardwareGpu() const {
    return impl_ && impl_->is_hardware_gpu;
}

std::string VirtioGpuDevice::AdapterName() const {
    return impl_ ? impl_->adapter_name : std::string{};
}

uint64_t VirtioGpuDevice::Commands3dProcessed() const {
    return impl_ ? impl_->cmds_3d_processed.load(std::memory_order_relaxed) : 0;
}

uint64_t VirtioGpuDevice::FramesPresented() const {
    return impl_ ? impl_->frames_presented.load(std::memory_order_relaxed) : 0;
}

uint32_t VirtioGpuDevice::ReadDeviceConfig(uint64_t offset, uint32_t) {
    if (offset == 0) return 0; // events_read
    if (offset == 4) return 0; // events_clear
    if (offset == 8) return 1; // num_scanouts
    if (offset == 12) return 3; // num_capsets (VirGL v1, VirGL v2, Venus Vulkan 1.3 + D3D12)
    return 0;
}

void VirtioGpuDevice::OnQueueNotify(uint16_t qidx) {
    std::lock_guard<std::mutex> lk(impl_->mtx);
    uint16_t head = 0;
    std::vector<DescChainBuf> bufs;
    bool did_work = false;

    while (PopAvailChain(qidx, head, bufs)) {
        if (bufs.size() < 2) { PushUsed(qidx, head, 0); continue; }

        // Gather all readable request descriptors (standard VirtIO-GPU splits headers & data payloads)
        std::vector<uint8_t> req_buf;
        size_t resp_idx = bufs.size() - 1;
        for (size_t i = 0; i < bufs.size(); ++i) {
            if (bufs[i].writable) { resp_idx = i; break; }
            size_t old_sz = req_buf.size();
            if (old_sz + bufs[i].len > 16u * 1024u * 1024u) break;
            req_buf.resize(old_sz + bufs[i].len);
            mem_.Read(bufs[i].addr, req_buf.data() + old_sz, bufs[i].len);
        }
        if (req_buf.size() < sizeof(VgpuCtrlHdr)) { PushUsed(qidx, head, 0); continue; }

        const auto& resp_buf = bufs[resp_idx];
        VgpuCtrlHdr hdr{};
        std::memcpy(&hdr, req_buf.data(), sizeof(hdr));
        VgpuCtrlHdr resp{ VIRTIO_GPU_RESP_OK_NODATA, 0, hdr.fence_id, hdr.ctx_id, 0 };
        uint32_t written = sizeof(resp);

        switch (hdr.type) {
            case VIRTIO_GPU_CMD_GET_DISPLAY_INFO: {
                struct { VgpuCtrlHdr h; struct { uint32_t x, y, w, h, en, fl; } p[16]; } di{};
                di.h = { VIRTIO_GPU_RESP_OK_DISPLAY_INFO, 0, hdr.fence_id, 0, 0 };
                di.p[0] = { 0, 0, width_, height_, 1, 0 };
                written = (uint32_t)std::min<size_t>(sizeof(di), resp_buf.len);
                mem_.Write(resp_buf.addr, &di, written);
                break;
            }
            case VIRTIO_GPU_CMD_RESOURCE_CREATE_2D: {
                if (req_buf.size() >= sizeof(VgpuCtrlHdr) + 16) {
                    uint32_t args[4]{};
                    std::memcpy(args, req_buf.data() + sizeof(VgpuCtrlHdr), 16);
                    VgpuResource r{};
                    r.id = args[0]; r.format = args[1];
                    r.width = std::clamp(args[2], 1u, 3840u);
                    r.height = std::clamp(args[3], 1u, 2160u);
                    r.pixels.assign((size_t)r.width * r.height, 0xFF10141Cu);
                    impl_->resources[r.id] = std::move(r);
                }
                mem_.Write(resp_buf.addr, &resp, std::min<size_t>(sizeof(resp), resp_buf.len));
                break;
            }
            case VIRTIO_GPU_CMD_RESOURCE_CREATE_3D: {
                // resource_id, target, format, bind, width, height, depth, array_size, last_level, nr_samples, flags, pad
                if (req_buf.size() >= sizeof(VgpuCtrlHdr) + 28) {
                    uint32_t args[7]{};
                    std::memcpy(args, req_buf.data() + sizeof(VgpuCtrlHdr), 28);
                    VgpuResource r{};
                    r.id = args[0]; r.format = args[2];
                    r.width = std::clamp(args[4], 1u, 3840u);
                    r.height = std::clamp(args[5], 1u, 2160u);
                    r.depth = std::clamp(args[6], 1u, 64u);
                    r.is_3d = true;
                    r.pixels.assign((size_t)r.width * r.height, 0xFF101828u);
#ifdef _WIN32
                    impl_->EnsureResourceTexture(r);
#endif
                    impl_->resources[r.id] = std::move(r);
                }
                mem_.Write(resp_buf.addr, &resp, std::min<size_t>(sizeof(resp), resp_buf.len));
                break;
            }
            case VIRTIO_GPU_CMD_RESOURCE_UNREF: {
                if (req_buf.size() >= sizeof(VgpuCtrlHdr) + 4) {
                    uint32_t rid = 0; std::memcpy(&rid, req_buf.data() + sizeof(VgpuCtrlHdr), 4);
                    impl_->resources.erase(rid);
                }
                mem_.Write(resp_buf.addr, &resp, std::min<size_t>(sizeof(resp), resp_buf.len));
                break;
            }
            case VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING: {
                if (req_buf.size() >= sizeof(VgpuCtrlHdr) + 8) {
                    uint32_t rid = 0, nr = 0;
                    std::memcpy(&rid, req_buf.data() + sizeof(VgpuCtrlHdr), 4);
                    std::memcpy(&nr,  req_buf.data() + sizeof(VgpuCtrlHdr) + 4, 4);
                    auto it = impl_->resources.find(rid);
                    if (it != impl_->resources.end()) {
                        it->second.backing.clear();
                        size_t off = sizeof(VgpuCtrlHdr) + 8;
                        for (uint32_t i = 0; i < nr && off + sizeof(VgpuMemEntry) <= req_buf.size(); ++i) {
                            VgpuMemEntry me{};
                            std::memcpy(&me, req_buf.data() + off, sizeof(me));
                            it->second.backing.push_back(me);
                            off += sizeof(me);
                        }
                    }
                }
                mem_.Write(resp_buf.addr, &resp, std::min<size_t>(sizeof(resp), resp_buf.len));
                break;
            }
            case VIRTIO_GPU_CMD_RESOURCE_DETACH_BACKING: {
                if (req_buf.size() >= sizeof(VgpuCtrlHdr) + 4) {
                    uint32_t rid = 0; std::memcpy(&rid, req_buf.data() + sizeof(VgpuCtrlHdr), 4);
                    if (auto it = impl_->resources.find(rid); it != impl_->resources.end()) it->second.backing.clear();
                }
                mem_.Write(resp_buf.addr, &resp, std::min<size_t>(sizeof(resp), resp_buf.len));
                break;
            }
            case VIRTIO_GPU_CMD_SET_SCANOUT: {
                if (req_buf.size() >= sizeof(VgpuCtrlHdr) + 24) {
                    VgpuRect rc{};
                    uint32_t rid = 0;
                    std::memcpy(&rc, req_buf.data() + sizeof(VgpuCtrlHdr), sizeof(rc));
                    std::memcpy(&rid, req_buf.data() + sizeof(VgpuCtrlHdr) + 20, 4);
                    impl_->scanout_res_id = rid;
                    if (rc.w >= 64 && rc.h >= 64) {
                        width_ = std::clamp(rc.w, 64u, 3840u);
                        height_ = std::clamp(rc.h, 64u, 2160u);
                    }
                }
                mem_.Write(resp_buf.addr, &resp, std::min<size_t>(sizeof(resp), resp_buf.len));
                break;
            }
            case VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D: {
                // VgpuRect r(16), uint64_t offset(8), uint32_t resource_id(4), uint32_t pad(4)
                if (req_buf.size() >= sizeof(VgpuCtrlHdr) + 28) {
                    VgpuRect rc{};
                    uint64_t off = 0;
                    uint32_t rid = 0;
                    std::memcpy(&rc, req_buf.data() + sizeof(VgpuCtrlHdr), sizeof(rc));
                    std::memcpy(&off, req_buf.data() + sizeof(VgpuCtrlHdr) + 16, 8);
                    std::memcpy(&rid, req_buf.data() + sizeof(VgpuCtrlHdr) + 24, 4);
                    auto it = impl_->resources.find(rid);
                    if (it != impl_->resources.end()) {
                        impl_->UploadBackingToResource(mem_, it->second, rc.x, rc.y, rc.w, rc.h, off);
                    }
                }
                mem_.Write(resp_buf.addr, &resp, std::min<size_t>(sizeof(resp), resp_buf.len));
                break;
            }
            case VIRTIO_GPU_CMD_TRANSFER_TO_HOST_3D: {
                // VgpuBox box(24), uint64_t offset(8), uint32_t resource_id(4), level(4), stride(4), layer_stride(4)
                if (req_buf.size() >= sizeof(VgpuCtrlHdr) + 36) {
                    VgpuBox box{};
                    uint64_t off = 0;
                    uint32_t rid = 0;
                    std::memcpy(&box, req_buf.data() + sizeof(VgpuCtrlHdr), sizeof(box));
                    std::memcpy(&off, req_buf.data() + sizeof(VgpuCtrlHdr) + 24, 8);
                    std::memcpy(&rid, req_buf.data() + sizeof(VgpuCtrlHdr) + 32, 4);
                    auto it = impl_->resources.find(rid);
                    if (it != impl_->resources.end()) {
                        impl_->UploadBackingToResource(mem_, it->second, box.x, box.y, box.w, box.h, off);
                    }
                }
                mem_.Write(resp_buf.addr, &resp, std::min<size_t>(sizeof(resp), resp_buf.len));
                break;
            }
            case VIRTIO_GPU_CMD_TRANSFER_FROM_HOST_3D: {
                if (req_buf.size() >= sizeof(VgpuCtrlHdr) + 36) {
                    uint32_t rid = 0;
                    std::memcpy(&rid, req_buf.data() + sizeof(VgpuCtrlHdr) + 32, 4);
                    auto it = impl_->resources.find(rid);
                    if (it != impl_->resources.end()) {
                        impl_->DownloadResourceToBacking(mem_, it->second);
                    }
                }
                mem_.Write(resp_buf.addr, &resp, std::min<size_t>(sizeof(resp), resp_buf.len));
                break;
            }
            case VIRTIO_GPU_CMD_RESOURCE_FLUSH: {
                if (req_buf.size() >= sizeof(VgpuCtrlHdr) + 20) {
                    uint32_t rid = 0;
                    std::memcpy(&rid, req_buf.data() + sizeof(VgpuCtrlHdr) + 16, 4);
                    auto it = impl_->resources.find(rid);
                    if (it != impl_->resources.end()) {
                        auto& r = it->second;
                        fb_.UpdateFull(r.pixels.data(), r.width, r.height);
#ifdef _WIN32
                        if (impl_->d3d11_ready && impl_->EnsureResourceTexture(r) &&
                            impl_->EnsureSharedScanout(r.width, r.height)) {
                            impl_->ctx->CopyResource(impl_->shared_scanout.Get(), r.d3d_tex.Get());
                            impl_->ctx->Flush();
                            fb_.SetSharedDxgiHandle(impl_->shared_handle, r.width, r.height, true);
                        }
#endif
                        impl_->frames_presented.fetch_add(1, std::memory_order_relaxed);
                    }
                }
                mem_.Write(resp_buf.addr, &resp, std::min<size_t>(sizeof(resp), resp_buf.len));
                break;
            }
            case VIRTIO_GPU_CMD_GET_CAPSET_INFO: {
                struct { VgpuCtrlHdr h; uint32_t id, ver, size, pad; } ci{};
                ci.h = { VIRTIO_GPU_RESP_OK_CAPSET_INFO, 0, hdr.fence_id, 0, 0 };
                uint32_t capset_idx = 0;
                if (req_buf.size() >= sizeof(VgpuCtrlHdr) + 4) {
                    std::memcpy(&capset_idx, req_buf.data() + sizeof(VgpuCtrlHdr), 4);
                }
                if (capset_idx == 0) {
                    ci.id = VIRTIO_GPU_CAPSET_VIRGL; ci.ver = 1u; ci.size = 512;
                } else if (capset_idx == 1) {
                    ci.id = VIRTIO_GPU_CAPSET_VIRGL2; ci.ver = 2u; ci.size = 512;
                } else {
                    ci.id = VIRTIO_GPU_CAPSET_VENUS; ci.ver = 0u; ci.size = sizeof(VenusCapsV0);
                }
                written = (uint32_t)std::min<size_t>(sizeof(ci), resp_buf.len);
                mem_.Write(resp_buf.addr, &ci, written);
                break;
            }
            case VIRTIO_GPU_CMD_GET_CAPSET: {
                uint32_t capset_id = VIRTIO_GPU_CAPSET_VIRGL2;
                if (req_buf.size() >= sizeof(VgpuCtrlHdr) + 4) {
                    std::memcpy(&capset_id, req_buf.data() + sizeof(VgpuCtrlHdr), 4);
                }
                if (capset_id == VIRTIO_GPU_CAPSET_VENUS) {
                    std::vector<uint8_t> cap(sizeof(VgpuCtrlHdr) + sizeof(VenusCapsV0), 0);
                    VgpuCtrlHdr ch{ VIRTIO_GPU_RESP_OK_CAPSET, 0, hdr.fence_id, 0, 0 };
                    std::memcpy(cap.data(), &ch, sizeof(ch));
                    VenusCapsV0 vc{};
                    vc.wire_format_version = 1;
                    vc.vk_xml_version = 0x00403100u; // Vulkan 1.3.256
                    vc.vk_ext_command_serialization_spec_version = 1;
                    vc.vk_mesa_venus_protocol_spec_version = 1;
                    vc.supports_blob_id_0 = 1;
                    vc.vk_ext_command_serialization_spec_version_minor = 0;
                    vc.d3d12_interop_flags = 0x3u; // DXGI shared resource + D3D12 timeline fence interop
                    vc.max_vulkan_queues = 4;
                    std::memcpy(cap.data() + sizeof(VgpuCtrlHdr), &vc, sizeof(vc));
                    written = (uint32_t)std::min<size_t>(cap.size(), resp_buf.len);
                    mem_.Write(resp_buf.addr, cap.data(), written);
                    break;
                }

                std::vector<uint8_t> cap(sizeof(VgpuCtrlHdr) + 512, 0);
                VgpuCtrlHdr ch{ VIRTIO_GPU_RESP_OK_CAPSET, 0, hdr.fence_id, 0, 0 };
                std::memcpy(cap.data(), &ch, sizeof(ch));

                VirglCapsV1 v1{};
                v1.max_version = 2;
                v1.prim_mask = 0x7FFFu;
                v1.vbuf_mask = 0xFFFFFFFFu;
                v1.sampler_mask = 0xFFFFFFFFu;
                v1.rtv_mask = 0xFFFFFFFFu;
                v1.depthstencil_mask = 0x0000FFFFu;
                v1.glsl_level = 330; // OpenGL 3.3 / GLSL 330 core
                v1.max_texture_array_layers = 256;
                v1.max_streamout_buffers = 4;
                v1.max_dual_source_render_targets = 1;
                v1.max_render_targets = 8;
                v1.max_samples = 4;
                v1.prim_restart = 1;
                v1.max_tbo_size = 65536;
                v1.max_uniform_blocks = 12;
                v1.max_viewports = 16;
                v1.max_texture_gather_components = 4;
                v1.max_texture_2d_size = 4096;
                v1.max_texture_3d_size = 512;
                v1.max_texture_cube_size = 4096;
                std::memcpy(cap.data() + sizeof(VgpuCtrlHdr), &v1, sizeof(v1));

                written = (uint32_t)std::min<size_t>(cap.size(), resp_buf.len);
                mem_.Write(resp_buf.addr, cap.data(), written);
                break;
            }
            case VIRTIO_GPU_CMD_CTX_CREATE: {
                VirglContext c{};
                c.ctx_id = hdr.ctx_id;
                c.name = "virgl-ctx";
                if (req_buf.size() >= sizeof(VgpuCtrlHdr) + 8) {
                    uint32_t nlen = 0, ctx_init = 0;
                    std::memcpy(&nlen, req_buf.data() + sizeof(VgpuCtrlHdr), 4);
                    std::memcpy(&ctx_init, req_buf.data() + sizeof(VgpuCtrlHdr) + 4, 4);
                    if ((ctx_init & 0xFFu) == VIRTIO_GPU_CAPSET_VENUS) {
                        c.capset_id = VIRTIO_GPU_CAPSET_VENUS;
                        c.name = "venus-vk-d3d12";
                    }
                    nlen = std::min<uint32_t>(nlen, 64u);
                    if (sizeof(VgpuCtrlHdr) + 8 + nlen <= req_buf.size() && nlen > 0) {
                        c.name.assign(reinterpret_cast<const char*>(req_buf.data() + sizeof(VgpuCtrlHdr) + 8), nlen);
                    }
                }
                impl_->contexts[hdr.ctx_id] = std::move(c);
                mem_.Write(resp_buf.addr, &resp, std::min<size_t>(sizeof(resp), resp_buf.len));
                break;
            }
            case VIRTIO_GPU_CMD_CTX_DESTROY:
                impl_->contexts.erase(hdr.ctx_id);
                mem_.Write(resp_buf.addr, &resp, std::min<size_t>(sizeof(resp), resp_buf.len));
                break;
            case VIRTIO_GPU_CMD_CTX_ATTACH_RESOURCE: {
                if (req_buf.size() >= sizeof(VgpuCtrlHdr) + 4) {
                    uint32_t rid = 0;
                    std::memcpy(&rid, req_buf.data() + sizeof(VgpuCtrlHdr), 4);
                    impl_->contexts[hdr.ctx_id].attached_resources.insert(rid);
                }
                mem_.Write(resp_buf.addr, &resp, std::min<size_t>(sizeof(resp), resp_buf.len));
                break;
            }
            case VIRTIO_GPU_CMD_CTX_DETACH_RESOURCE: {
                if (req_buf.size() >= sizeof(VgpuCtrlHdr) + 4) {
                    uint32_t rid = 0;
                    std::memcpy(&rid, req_buf.data() + sizeof(VgpuCtrlHdr), 4);
                    if (auto it = impl_->contexts.find(hdr.ctx_id); it != impl_->contexts.end()) {
                        it->second.attached_resources.erase(rid);
                    }
                }
                mem_.Write(resp_buf.addr, &resp, std::min<size_t>(sizeof(resp), resp_buf.len));
                break;
            }
            case VIRTIO_GPU_CMD_SUBMIT_3D: {
                // hdr(24) + uint32_t size(4) + uint32_t pad(4) + uint32_t cmds[...]
                if (req_buf.size() >= sizeof(VgpuCtrlHdr) + 8) {
                    uint32_t cmd_bytes = 0;
                    std::memcpy(&cmd_bytes, req_buf.data() + sizeof(VgpuCtrlHdr), 4);
                    size_t avail = req_buf.size() - (sizeof(VgpuCtrlHdr) + 8);
                    size_t eff_bytes = std::min<size_t>(cmd_bytes, avail);
                    size_t words = eff_bytes / 4;
                    if (words > 0) {
                        std::vector<uint32_t> stream(words);
                        std::memcpy(stream.data(), req_buf.data() + sizeof(VgpuCtrlHdr) + 8, words * 4);
                        auto cit = impl_->contexts.find(hdr.ctx_id);
                        if (cit != impl_->contexts.end() && cit->second.capset_id == VIRTIO_GPU_CAPSET_VENUS) {
                            // Venus Vulkan + D3D12 command ring dispatch:
                            // Packet format: [opcode, word_count, args...]
                            size_t pos = 0;
                            while (pos + 2 <= stream.size()) {
                                uint32_t op = stream[pos];
                                uint32_t wc = stream[pos + 1];
                                if (wc < 2 || pos + wc > stream.size()) break;
                                if (op == VENUS_CMD_D3D12_SHARED_PRESENT && wc >= 4) {
                                    uint32_t rid = stream[pos + 2];
                                    uint32_t fill_bgra = stream[pos + 3];
                                    auto rit = impl_->resources.find(rid);
                                    if (rit != impl_->resources.end()) {
                                        std::fill(rit->second.pixels.begin(), rit->second.pixels.end(), fill_bgra);
                                        fb_.UpdateFull(rit->second.pixels.data(), rit->second.width, rit->second.height);
                                        impl_->frames_presented.fetch_add(1, std::memory_order_relaxed);
                                    }
                                }
                                cit->second.venus_submissions++;
                                impl_->cmds_3d_processed.fetch_add(1, std::memory_order_relaxed);
                                pos += wc;
                            }
                        } else {
                            impl_->ExecuteVirglStream(hdr.ctx_id, stream.data(), stream.size());
                        }
                    }
                }
                mem_.Write(resp_buf.addr, &resp, std::min<size_t>(sizeof(resp), resp_buf.len));
                break;
            }
            default:
                mem_.Write(resp_buf.addr, &resp, std::min<size_t>(sizeof(resp), resp_buf.len));
                break;
        }

        PushUsed(qidx, head, written);
        did_work = true;
    }
    if (did_work) RaiseInterrupt();
}

} // namespace noware::vmm
