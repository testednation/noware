#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include "noware/vmm.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace noware::vmm {

namespace {

// VMware SVGA-II Register Indices
constexpr uint32_t SVGA_REG_ID           = 0;
constexpr uint32_t SVGA_REG_ENABLE       = 1;
constexpr uint32_t SVGA_REG_WIDTH        = 2;
constexpr uint32_t SVGA_REG_HEIGHT       = 3;
constexpr uint32_t SVGA_REG_MAX_WIDTH    = 4;
constexpr uint32_t SVGA_REG_MAX_HEIGHT   = 5;
constexpr uint32_t SVGA_REG_BPP          = 7;
constexpr uint32_t SVGA_REG_FB_START     = 13;
constexpr uint32_t SVGA_REG_VRAM_SIZE    = 15;
constexpr uint32_t SVGA_REG_FB_SIZE      = 16;
constexpr uint32_t SVGA_REG_CAPABILITIES = 17;
constexpr uint32_t SVGA_REG_FIFO_START   = 18;
constexpr uint32_t SVGA_REG_FIFO_SIZE    = 19;
constexpr uint32_t SVGA_REG_CONFIG_DONE  = 20;
constexpr uint32_t SVGA_REG_SYNC         = 21;
constexpr uint32_t SVGA_REG_BUSY         = 22;

constexpr uint32_t SVGA_ID_2              = 0x90000002u;
constexpr uint32_t SVGA_CAP_RECT_COPY     = 0x00000002u;
constexpr uint32_t SVGA_CAP_CURSOR        = 0x00000020u;
constexpr uint32_t SVGA_CAP_3D            = 0x00004000u;
constexpr uint32_t SVGA_CAP_EXTENDED_FIFO = 0x00008000u;
constexpr uint32_t SVGA_CAP_MULTIMON      = 0x00010000u;
constexpr uint32_t SVGA_CAP_GBOBJECTS     = 0x00200000u;
constexpr uint32_t SVGA_CAP_DX            = 0x00800000u;

// SVGA FIFO Ring Register Indices (in 32-bit DWORDs at start of FIFO)
constexpr uint32_t SVGA_FIFO_MIN          = 0;
constexpr uint32_t SVGA_FIFO_MAX          = 1;
constexpr uint32_t SVGA_FIFO_NEXT_CMD     = 2;
constexpr uint32_t SVGA_FIFO_STOP         = 3;
constexpr uint32_t SVGA_FIFO_CAPABILITIES = 4;
constexpr uint32_t SVGA_FIFO_FLAGS        = 5;
constexpr uint32_t SVGA_FIFO_FENCE        = 6;
constexpr uint32_t SVGA_FIFO_3D_HWVERSION = 7;

constexpr uint32_t SVGA_FIFO_CAP_FENCE    = 0x00000001u;
constexpr uint32_t SVGA3D_HWVERSION_WS8_B1 = 0x00020001u;

// SVGA 2D / 3D Command Opcodes (VMware SVGA3D WDDM ABI)
constexpr uint32_t SVGA_CMD_UPDATE                 = 1;
constexpr uint32_t SVGA_CMD_RECT_COPY              = 3;
constexpr uint32_t SVGA_CMD_FENCE                  = 30;
constexpr uint32_t SVGA_3D_CMD_SURFACE_DEFINE      = 1040;
constexpr uint32_t SVGA_3D_CMD_SURFACE_DESTROY     = 1041;
constexpr uint32_t SVGA_3D_CMD_SURFACE_COPY        = 1042;
constexpr uint32_t SVGA_3D_CMD_SURFACE_STRETCHBLT  = 1043;
constexpr uint32_t SVGA_3D_CMD_SURFACE_DMA         = 1044;
constexpr uint32_t SVGA_3D_CMD_CONTEXT_DEFINE      = 1046;
constexpr uint32_t SVGA_3D_CMD_CONTEXT_DESTROY     = 1047;
constexpr uint32_t SVGA_3D_CMD_SETTRANSFORM        = 1048;
constexpr uint32_t SVGA_3D_CMD_SETZRANGE           = 1049;
constexpr uint32_t SVGA_3D_CMD_SETRENDERSTATE      = 1050;
constexpr uint32_t SVGA_3D_CMD_SETRENDERTARGET     = 1051;
constexpr uint32_t SVGA_3D_CMD_SETTEXTURESTATE     = 1052;
constexpr uint32_t SVGA_3D_CMD_SETMATERIAL         = 1053;
constexpr uint32_t SVGA_3D_CMD_SETLIGHTDATA        = 1054;
constexpr uint32_t SVGA_3D_CMD_SETLIGHTENABLED     = 1055;
constexpr uint32_t SVGA_3D_CMD_SETVIEWPORT         = 1056;
constexpr uint32_t SVGA_3D_CMD_CLEAR               = 1057;
constexpr uint32_t SVGA_3D_CMD_PRESENT             = 1058;
constexpr uint32_t SVGA_3D_CMD_SHADER_DEFINE       = 1059;
constexpr uint32_t SVGA_3D_CMD_SHADER_DESTROY      = 1060;
constexpr uint32_t SVGA_3D_CMD_SET_SHADER          = 1061;
constexpr uint32_t SVGA_3D_CMD_SET_SHADER_CONST    = 1062;
constexpr uint32_t SVGA_3D_CMD_DRAW_PRIMITIVES     = 1064;
constexpr uint32_t SVGA_3D_CMD_SETSCISSORRECT      = 1065;
constexpr uint32_t SVGA_3D_CMD_PRESENT_READBACK    = 1081;
constexpr uint32_t SVGA_3D_CMD_SURFACE_DEFINE_V2   = 1097;

// SVGA3D surface formats (subset)
constexpr uint32_t SVGA3D_X8R8G8B8    = 1;
constexpr uint32_t SVGA3D_A8R8G8B8    = 2;
constexpr uint32_t SVGA3D_Z_D16       = 7;
constexpr uint32_t SVGA3D_Z_D24S8     = 8;
constexpr uint32_t SVGA3D_Z_D24X8     = 9;
constexpr uint32_t SVGA3D_Z_D32       = 10;
constexpr uint32_t SVGA3D_BUFFER      = 37;
constexpr uint32_t SVGA3D_A8B8G8R8    = 136;
constexpr uint32_t SVGA3D_X8B8G8R8    = 137;

constexpr uint32_t SVGA3D_CLEAR_COLOR   = 0x1u;
constexpr uint32_t SVGA3D_CLEAR_DEPTH   = 0x2u;
constexpr uint32_t SVGA3D_CLEAR_STENCIL = 0x4u;

constexpr uint32_t SVGA3D_RT_DEPTH      = 0;
constexpr uint32_t SVGA3D_RT_STENCIL    = 1;
constexpr uint32_t SVGA3D_RT_COLOR0     = 2;

constexpr uint32_t SVGA3D_WRITE_HOST_VRAM = 1;
constexpr uint32_t SVGA3D_READ_HOST_VRAM  = 2;

const char* kSvga3dShaderHlsl = R"(
cbuffer CB : register(b0) {
    float4x4 mvp;
    float time;
    float3 pad;
};
struct VSIn {
    float3 pos : POSITION;
    float3 col : COLOR;
};
struct PSIn {
    float4 pos : SV_POSITION;
    float3 col : COLOR;
};
PSIn VSMain(VSIn i) {
    PSIn o;
    o.pos = mul(float4(i.pos, 1.0), mvp);
    o.col = i.col;
    return o;
}
float4 PSMain(PSIn i) : SV_TARGET {
    float pulse = 0.85 + 0.15 * sin(time * 2.5);
    return float4(i.col * pulse, 1.0);
}
)";

const char* kSvgaBlitShaderHlsl = R"(
cbuffer BlitCB : register(b0) {
    float4 uv_rect; // (u0, v0, u_scale, v_scale)
};
Texture2D srcTex : register(t0);
SamplerState linSamp : register(s0);
struct VSOut {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};
VSOut BlitVS(uint vid : SV_VertexID) {
    float2 quad[4] = {
        float2(-1.0,  1.0),
        float2( 1.0,  1.0),
        float2(-1.0, -1.0),
        float2( 1.0, -1.0)
    };
    float2 uvs[4] = {
        float2(0.0, 0.0),
        float2(1.0, 0.0),
        float2(0.0, 1.0),
        float2(1.0, 1.0)
    };
    VSOut o;
    o.pos = float4(quad[vid], 0.0, 1.0);
    o.uv  = uv_rect.xy + uvs[vid] * uv_rect.zw;
    return o;
}
float4 BlitPS(VSOut i) : SV_TARGET {
    return srcTex.Sample(linSamp, i.uv);
}
)";

struct Vertex3D { float x, y, z, r, g, b; };
struct Matrix4x4 { float m[16]; };

Matrix4x4 Identity4x4() {
    return {{ 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1 }};
}

Matrix4x4 Mul(const Matrix4x4& a, const Matrix4x4& b) {
    Matrix4x4 r{};
    for (int row = 0; row < 4; ++row)
        for (int col = 0; col < 4; ++col) {
            float s = 0.0f;
            for (int k = 0; k < 4; ++k) s += a.m[row * 4 + k] * b.m[k * 4 + col];
            r.m[row * 4 + col] = s;
        }
    return r;
}
Matrix4x4 Transpose(const Matrix4x4& a) {
    Matrix4x4 r{};
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) r.m[i * 4 + j] = a.m[j * 4 + i];
    return r;
}
Matrix4x4 Perspective(float fov_rad, float aspect, float zn, float zf) {
    float f = 1.0f / std::tan(fov_rad * 0.5f);
    Matrix4x4 r{};
    r.m[0] = f / aspect; r.m[5] = f; r.m[10] = zf / (zf - zn); r.m[11] = 1.0f; r.m[14] = (-zn * zf) / (zf - zn);
    return r;
}
Matrix4x4 RotY(float a) { float c = std::cos(a), s = std::sin(a); return {{ c,0,-s,0, 0,1,0,0, s,0,c,0, 0,0,0,1 }}; }
Matrix4x4 RotX(float a) { float c = std::cos(a), s = std::sin(a); return {{ 1,0,0,0, 0,c,s,0, 0,-s,c,0, 0,0,0,1 }}; }
Matrix4x4 Translate(float x, float y, float z) { return {{ 1,0,0,0, 0,1,0,0, 0,0,1,0, x,y,z,1 }}; }

DXGI_FORMAT SvgaFormatToDxgi(uint32_t fmt, bool& is_depth, bool& is_buffer) {
    is_depth = false;
    is_buffer = false;
    switch (fmt) {
        case SVGA3D_BUFFER:   is_buffer = true; return DXGI_FORMAT_UNKNOWN;
        case SVGA3D_Z_D16:    is_depth = true;  return DXGI_FORMAT_D16_UNORM;
        case SVGA3D_Z_D24S8:
        case SVGA3D_Z_D24X8:  is_depth = true;  return DXGI_FORMAT_D24_UNORM_S8_UINT;
        case SVGA3D_Z_D32:    is_depth = true;  return DXGI_FORMAT_D32_FLOAT;
        case SVGA3D_A8B8G8R8:
        case SVGA3D_X8B8G8R8: return DXGI_FORMAT_R8G8B8A8_UNORM;
        case SVGA3D_X8R8G8B8:
        case SVGA3D_A8R8G8B8:
        default:              return DXGI_FORMAT_B8G8R8A8_UNORM;
    }
}

std::string WideToUtf8(const wchar_t* ws) {
    if (!ws || !*ws) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, ws, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string s((size_t)n - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws, -1, s.data(), n - 1, nullptr, nullptr);
    return s;
}

struct GuestSurface {
    uint32_t sid = 0;
    uint32_t width = 0, height = 0;
    uint32_t svga_format = SVGA3D_A8R8G8B8;
    DXGI_FORMAT dxgi_format = DXGI_FORMAT_B8G8R8A8_UNORM;
    bool is_depth = false;
    bool is_buffer = false;
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11DepthStencilView> dsv;
    ComPtr<ID3D11ShaderResourceView> srv;
    std::vector<uint8_t> buf_data; // CPU backing for SVGA3D_BUFFER (vertex/index buffers)
};

struct GuestContext {
    uint32_t cid = 0;
    uint32_t bound_rt_sid = 0;
    uint32_t bound_ds_sid = 0;
    uint32_t bound_vs_shid = 0;
    uint32_t bound_ps_shid = 0;
    D3D11_VIEWPORT viewport{ 0.0f, 0.0f, 1024.0f, 640.0f, 0.0f, 1.0f };
    bool has_viewport = false;
    D3D11_RECT scissor{ 0, 0, 1024, 640 };
    bool has_scissor = false;
    Matrix4x4 world = Identity4x4();
    Matrix4x4 view = Identity4x4();
    Matrix4x4 proj = Identity4x4();
    std::unordered_map<uint32_t, uint32_t> render_states;
};

} // namespace

struct Svga3dPciDevice::Impl {
    // BAR2 MMIO adapter for direct guest reads/writes to the SVGA FIFO ring
    class FifoMmio : public IIoDevice {
    public:
        explicit FifoMmio(Impl* owner) : owner_(owner) {}
        const char* Name() const override { return "SVGA3D-FIFO-MMIO"; }
        uint64_t Read(uint64_t offset, uint32_t size) override {
            std::lock_guard<std::mutex> lk(owner_->render_mtx);
            uint64_t bytes = (uint64_t)owner_->fifo.size() * 4;
            if (offset >= bytes || size == 0 || size > 8) return 0;
            uint64_t val = 0;
            uint64_t avail = std::min<uint64_t>(size, bytes - offset);
            std::memcpy(&val, reinterpret_cast<const uint8_t*>(owner_->fifo.data()) + offset, (size_t)avail);
            return val;
        }
        void Write(uint64_t offset, uint32_t size, uint64_t value) override {
            std::lock_guard<std::mutex> lk(owner_->render_mtx);
            uint64_t bytes = (uint64_t)owner_->fifo.size() * 4;
            if (offset >= bytes || size == 0 || size > 8) return;
            uint64_t avail = std::min<uint64_t>(size, bytes - offset);
            std::memcpy(reinterpret_cast<uint8_t*>(owner_->fifo.data()) + offset, &value, (size_t)avail);
            if (offset == SVGA_FIFO_NEXT_CMD * 4 && owner_->config_done) {
                owner_->ProcessFifo();
            }
        }
    private:
        Impl* owner_;
    };

    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11Texture2D> shared_rt;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11Texture2D> depth_tex;
    ComPtr<ID3D11DepthStencilView> dsv;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11InputLayout> layout;
    ComPtr<ID3D11VertexShader> blit_vs;
    ComPtr<ID3D11PixelShader> blit_ps;
    ComPtr<ID3D11SamplerState> blit_sampler;
    ComPtr<ID3D11Buffer> blit_cb;
    ComPtr<ID3D11Buffer> dyn_vb;
    UINT dyn_vb_cap = 0;
    ComPtr<ID3D11Buffer> vb;
    ComPtr<ID3D11Buffer> ib;
    ComPtr<ID3D11Buffer> cb;
    HANDLE shared_handle = nullptr;
    uint32_t width = 1024;
    uint32_t height = 640;

    std::string adapter_name = "Uninitialized";
    std::string feature_level_name;
    bool is_hardware_gpu = false;
    bool config_done = false;
    uint64_t fb_bar_gpa = 0xE0000000ull;

    GuestMemory* mem = nullptr;
    gpu::FramebufferHub* fb = nullptr;
    FifoMmio fifo_mmio{ this };

    // SVGA3D WDDM FIFO state
    std::vector<uint32_t> fifo;
    std::unordered_map<uint32_t, GuestSurface> surfaces;
    std::unordered_map<uint32_t, GuestContext> contexts;
    std::unordered_map<uint32_t, std::vector<uint32_t>> shaders;
    std::atomic<uint64_t> fifo_cmds_processed{0};
    std::atomic<uint64_t> frames_presented{0};
    std::mutex render_mtx;

    bool RecreateSwapSurfaces(uint32_t w, uint32_t h) {
        if (!dev) return false;
        w = std::clamp(w, 64u, 3840u);
        h = std::clamp(h, 64u, 2160u);

        ComPtr<ID3D11Texture2D> new_rt;
        ComPtr<ID3D11RenderTargetView> new_rtv;
        ComPtr<ID3D11Texture2D> new_depth;
        ComPtr<ID3D11DepthStencilView> new_dsv;

        D3D11_TEXTURE2D_DESC td{};
        td.Width = w; td.Height = h;
        td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        td.MiscFlags = D3D11_RESOURCE_MISC_SHARED;

        if (FAILED(dev->CreateTexture2D(&td, nullptr, &new_rt))) return false;
        if (FAILED(dev->CreateRenderTargetView(new_rt.Get(), nullptr, &new_rtv))) return false;

        HANDLE new_handle = nullptr;
        ComPtr<IDXGIResource> dxgi_res;
        if (SUCCEEDED(new_rt.As(&dxgi_res))) dxgi_res->GetSharedHandle(&new_handle);

        D3D11_TEXTURE2D_DESC dd = td;
        dd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
        dd.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        dd.MiscFlags = 0;
        if (FAILED(dev->CreateTexture2D(&dd, nullptr, &new_depth))) return false;
        if (FAILED(dev->CreateDepthStencilView(new_depth.Get(), nullptr, &new_dsv))) return false;

        width = w;
        height = h;
        shared_rt = std::move(new_rt);
        rtv = std::move(new_rtv);
        depth_tex = std::move(new_depth);
        dsv = std::move(new_dsv);
        shared_handle = new_handle;
        if (fb) fb->SetSharedDxgiHandle(shared_handle, width, height, true);
        return true;
    }

    void CopyTextureSafe(ID3D11Texture2D* dst, uint32_t dst_w, uint32_t dst_h,
                         ID3D11Texture2D* src, uint32_t src_w, uint32_t src_h,
                         uint32_t src_x = 0, uint32_t src_y = 0,
                         uint32_t dst_x = 0, uint32_t dst_y = 0,
                         uint32_t copy_w = 0, uint32_t copy_h = 0) {
        if (!ctx || !dst || !src) return;
        if (copy_w == 0) copy_w = std::min(src_w, dst_w);
        if (copy_h == 0) copy_h = std::min(src_h, dst_h);
        if (src_x == 0 && src_y == 0 && dst_x == 0 && dst_y == 0 &&
            src_w == dst_w && src_h == dst_h && copy_w == dst_w && copy_h == dst_h) {
            ctx->CopyResource(dst, src);
            return;
        }
        if (src_x >= src_w || src_y >= src_h || dst_x >= dst_w || dst_y >= dst_h) return;
        uint32_t cw = std::min({ copy_w, src_w - src_x, dst_w - dst_x });
        uint32_t ch = std::min({ copy_h, src_h - src_y, dst_h - dst_y });
        if (cw == 0 || ch == 0) return;
        D3D11_BOX box{ src_x, src_y, 0, src_x + cw, src_y + ch, 1 };
        ctx->CopySubresourceRegion(dst, 0, dst_x, dst_y, 0, src, 0, &box);
    }

    void ProcessFifo() {
        if (fifo.size() < 293) return;
        uint32_t min_off = fifo[SVGA_FIFO_MIN];
        uint32_t max_off = fifo[SVGA_FIFO_MAX];
        uint32_t next_cmd = fifo[SVGA_FIFO_NEXT_CMD];
        uint32_t stop_off = fifo[SVGA_FIFO_STOP];
        if (min_off < 16 || max_off > fifo.size() * 4 || max_off <= min_off || stop_off == next_cmd) return;

        auto read_dw = [&](uint32_t& pos) -> uint32_t {
            uint32_t v = fifo[(pos / 4) % fifo.size()];
            pos += 4;
            if (pos >= max_off) pos = min_off;
            return v;
        };

        int guard = 0;
        while (stop_off != next_cmd && guard++ < 1024) {
            uint32_t cmd = read_dw(stop_off);
            fifo_cmds_processed.fetch_add(1, std::memory_order_relaxed);

            if (cmd == SVGA_CMD_UPDATE) {
                uint32_t x = read_dw(stop_off);
                uint32_t y = read_dw(stop_off);
                uint32_t w = read_dw(stop_off);
                uint32_t h = read_dw(stop_off);
                (void)x; (void)y; (void)w; (void)h;
                if (shared_rt && fb) {
                    frames_presented.fetch_add(1, std::memory_order_relaxed);
                    fb->SetSharedDxgiHandle(shared_handle, width, height, true);
                }
            } else if (cmd == SVGA_CMD_RECT_COPY) {
                uint32_t sx = read_dw(stop_off), sy = read_dw(stop_off);
                uint32_t dx = read_dw(stop_off), dy = read_dw(stop_off);
                uint32_t cw = read_dw(stop_off), ch = read_dw(stop_off);
                if (shared_rt) {
                    CopyTextureSafe(shared_rt.Get(), width, height,
                                    shared_rt.Get(), width, height,
                                    sx, sy, dx, dy, cw, ch);
                }
            } else if (cmd == SVGA_CMD_FENCE) {
                uint32_t fence_val = read_dw(stop_off);
                fifo[SVGA_FIFO_FENCE] = fence_val;
            } else if (cmd >= 1040 && cmd <= 1300) {
                uint32_t byte_len = read_dw(stop_off);
                uint32_t dw_len = std::min<uint32_t>((byte_len + 3) / 4, 65536u);
                std::vector<uint32_t> body(dw_len);
                for (uint32_t i = 0; i < dw_len && stop_off != next_cmd; ++i) body[i] = read_dw(stop_off);
                Execute3dCmd(cmd, body);
            } else {
                stop_off = next_cmd;
                break;
            }
        }
        fifo[SVGA_FIFO_STOP] = stop_off;
    }

    void DefineSurface(const std::vector<uint32_t>& body, bool is_v2) {
        // V1: [0]=sid, [1]=flags, [2]=format, [3..8]=face[6].numMipLevels, [9]=w, [10]=h, [11]=d
        // V2: [0]=sid, [1]=flags, [2]=format, [3..8]=face[6].numMipLevels, [9]=multisampleCount, [10]=autogenFilter, [11]=w, [12]=h, [13]=d
        size_t w_idx = is_v2 ? 11 : 9;
        // Also support compact legacy layout (body.size()==10 where width=body[7], height=body[8])
        if (!is_v2 && body.size() == 10) w_idx = 7;
        if (body.size() <= w_idx + 1) return;

        GuestSurface gs{};
        gs.sid = body[0];
        gs.svga_format = body[2];
        gs.dxgi_format = SvgaFormatToDxgi(gs.svga_format, gs.is_depth, gs.is_buffer);

        if (gs.is_buffer) {
            uint32_t byte_sz = std::clamp(body[w_idx], 1u, 16u * 1024u * 1024u);
            gs.width = byte_sz;
            gs.height = 1;
            gs.buf_data.assign(byte_sz, 0);
            surfaces[gs.sid] = std::move(gs);
            return;
        }

        gs.width = std::clamp(body[w_idx], 1u, 3840u);
        gs.height = std::clamp(body[w_idx + 1], 1u, 2160u);

        D3D11_TEXTURE2D_DESC td{};
        td.Width = gs.width;
        td.Height = gs.height;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = gs.dxgi_format;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = gs.is_depth
            ? D3D11_BIND_DEPTH_STENCIL
            : (D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);

        if (SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &gs.tex))) {
            if (gs.is_depth) {
                dev->CreateDepthStencilView(gs.tex.Get(), nullptr, &gs.dsv);
            } else {
                dev->CreateRenderTargetView(gs.tex.Get(), nullptr, &gs.rtv);
                dev->CreateShaderResourceView(gs.tex.Get(), nullptr, &gs.srv);
            }
            surfaces[gs.sid] = std::move(gs);
        }
    }

    void ExecuteSurfaceDma(const std::vector<uint32_t>& body) {
        // SVGA3dCmdSurfaceDMA:
        // [0]=guest.ptr.gmrId, [1]=guest.ptr.offset, [2]=guest.pitch,
        // [3]=host.sid, [4]=host.face, [5]=host.mipmap, [6]=transfer (1=WRITE_HOST, 2=READ_HOST)
        // [7..12]=box (x, y, z, w, h, d)
        if (!mem || body.size() < 7) return;
        uint32_t gmr_id = body[0];
        uint32_t guest_off = body[1];
        uint32_t guest_pitch = body[2];
        uint32_t sid = body[3];
        uint32_t transfer = body[6];

        auto sit = surfaces.find(sid);
        if (sit == surfaces.end()) return;
        auto& gs = sit->second;

        uint64_t gpa = (gmr_id == 0xFFFFFFFEu /* SVGA_GMR_FRAMEBUFFER */)
            ? (fb_bar_gpa + guest_off)
            : (uint64_t)guest_off;

        if (gs.is_buffer) {
            uint32_t copy_len = (body.size() >= 11 && body[10] > 0)
                ? std::min<uint32_t>(body[10], (uint32_t)gs.buf_data.size())
                : (uint32_t)gs.buf_data.size();
            uint32_t dst_off = (body.size() >= 8) ? std::min<uint32_t>(body[7], (uint32_t)gs.buf_data.size()) : 0;
            copy_len = std::min<uint32_t>(copy_len, (uint32_t)gs.buf_data.size() - dst_off);
            if (copy_len == 0) return;
            if (transfer == SVGA3D_WRITE_HOST_VRAM) {
                mem->Read(gpa, gs.buf_data.data() + dst_off, copy_len);
            } else if (transfer == SVGA3D_READ_HOST_VRAM) {
                mem->Write(gpa, gs.buf_data.data() + dst_off, copy_len);
            }
            return;
        }

        if (!gs.tex || gs.is_depth) return;
        uint32_t bx = (body.size() >= 13) ? std::min(body[7], gs.width) : 0;
        uint32_t by = (body.size() >= 13) ? std::min(body[8], gs.height) : 0;
        uint32_t bw = (body.size() >= 13 && body[10] > 0) ? std::min(body[10], gs.width - bx) : (gs.width - bx);
        uint32_t bh = (body.size() >= 13 && body[11] > 0) ? std::min(body[11], gs.height - by) : (gs.height - by);
        if (bw == 0 || bh == 0) return;

        uint32_t row_pitch = guest_pitch >= bw * 4 ? guest_pitch : bw * 4;
        if (transfer == SVGA3D_WRITE_HOST_VRAM) {
            std::vector<uint8_t> tmp((size_t)row_pitch * bh, 0);
            if (!mem->Read(gpa, tmp.data(), tmp.size())) return;
            D3D11_BOX box{ bx, by, 0, bx + bw, by + bh, 1 };
            ctx->UpdateSubresource(gs.tex.Get(), 0, &box, tmp.data(), row_pitch, 0);
        } else if (transfer == SVGA3D_READ_HOST_VRAM) {
            D3D11_TEXTURE2D_DESC sd{};
            gs.tex->GetDesc(&sd);
            sd.Usage = D3D11_USAGE_STAGING;
            sd.BindFlags = 0;
            sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            sd.MiscFlags = 0;
            ComPtr<ID3D11Texture2D> staging;
            if (FAILED(dev->CreateTexture2D(&sd, nullptr, &staging))) return;
            ctx->CopyResource(staging.Get(), gs.tex.Get());
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
                const uint8_t* src = static_cast<const uint8_t*>(mapped.pData);
                for (uint32_t row = 0; row < bh; ++row) {
                    mem->Write(gpa + (uint64_t)row * row_pitch,
                               src + (size_t)(by + row) * mapped.RowPitch + (size_t)bx * 4,
                               (size_t)bw * 4);
                }
                ctx->Unmap(staging.Get(), 0);
            }
        }
    }

    void Execute3dCmd(uint32_t cmd, const std::vector<uint32_t>& body) {
        if (!dev || !ctx) return;
        switch (cmd) {
            case SVGA_3D_CMD_SURFACE_DEFINE:
                DefineSurface(body, false);
                break;
            case SVGA_3D_CMD_SURFACE_DEFINE_V2:
                DefineSurface(body, true);
                break;
            case SVGA_3D_CMD_SURFACE_DESTROY:
                if (!body.empty()) surfaces.erase(body[0]);
                break;
            case SVGA_3D_CMD_SURFACE_COPY: {
                // [0..2]=src (sid,face,mip), [3..5]=dst (sid,face,mip), [6..14]=copybox (x,y,z,w,h,d,srcx,srcy,srcz)
                if (body.size() >= 6) {
                    auto src_it = surfaces.find(body[0]);
                    auto dst_it = surfaces.find(body[3]);
                    if (src_it != surfaces.end() && dst_it != surfaces.end() &&
                        src_it->second.tex && dst_it->second.tex &&
                        src_it->second.dxgi_format == dst_it->second.dxgi_format) {
                        uint32_t dx = (body.size() >= 15) ? body[6] : 0;
                        uint32_t dy = (body.size() >= 15) ? body[7] : 0;
                        uint32_t cw = (body.size() >= 15) ? body[9] : 0;
                        uint32_t ch = (body.size() >= 15) ? body[10] : 0;
                        uint32_t sx = (body.size() >= 15) ? body[12] : 0;
                        uint32_t sy = (body.size() >= 15) ? body[13] : 0;
                        CopyTextureSafe(dst_it->second.tex.Get(), dst_it->second.width, dst_it->second.height,
                                        src_it->second.tex.Get(), src_it->second.width, src_it->second.height,
                                        sx, sy, dx, dy, cw, ch);
                    }
                }
                break;
            }
            case SVGA_3D_CMD_SURFACE_STRETCHBLT: {
                // [0..2]=src, [3..5]=dst, [6..11]=boxSrc(x,y,z,w,h,d), [12..17]=boxDst(x,y,z,w,h,d)
                if (body.size() >= 6) {
                    auto src_it = surfaces.find(body[0]);
                    auto dst_it = surfaces.find(body[3]);
                    if (src_it != surfaces.end() && dst_it != surfaces.end() &&
                        src_it->second.tex && dst_it->second.tex) {
                        uint32_t sx = (body.size() >= 18) ? body[6] : 0;
                        uint32_t sy = (body.size() >= 18) ? body[7] : 0;
                        uint32_t sw = (body.size() >= 18 && body[9] > 0) ? body[9] : src_it->second.width;
                        uint32_t sh = (body.size() >= 18 && body[10] > 0) ? body[10] : src_it->second.height;
                        uint32_t dx = (body.size() >= 18) ? body[12] : 0;
                        uint32_t dy = (body.size() >= 18) ? body[13] : 0;
                        uint32_t dw = (body.size() >= 18 && body[15] > 0) ? body[15] : dst_it->second.width;
                        uint32_t dh = (body.size() >= 18 && body[16] > 0) ? body[16] : dst_it->second.height;
                        if (sw == dw && sh == dh && src_it->second.dxgi_format == dst_it->second.dxgi_format) {
                            CopyTextureSafe(dst_it->second.tex.Get(), dst_it->second.width, dst_it->second.height,
                                            src_it->second.tex.Get(), src_it->second.width, src_it->second.height,
                                            sx, sy, dx, dy, sw, sh);
                        } else if (src_it->second.srv && dst_it->second.rtv && blit_vs && blit_ps && blit_sampler && blit_cb) {
                            // True GPU bilinear textured stretch-blit via HLSL shader
                            float u0 = (float)sx / (float)std::max(1u, src_it->second.width);
                            float v0 = (float)sy / (float)std::max(1u, src_it->second.height);
                            float us = (float)sw / (float)std::max(1u, src_it->second.width);
                            float vs_s = (float)sh / (float)std::max(1u, src_it->second.height);
                            float rect[4] = { u0, v0, us, vs_s };
                            ctx->UpdateSubresource(blit_cb.Get(), 0, nullptr, rect, 0, 0);
                            ID3D11RenderTargetView* rtvs[] = { dst_it->second.rtv.Get() };
                            ctx->OMSetRenderTargets(1, rtvs, nullptr);
                            D3D11_VIEWPORT vp{ (float)dx, (float)dy, (float)dw, (float)dh, 0.0f, 1.0f };
                            ctx->RSSetViewports(1, &vp);
                            ID3D11ShaderResourceView* srvs[] = { src_it->second.srv.Get() };
                            ID3D11SamplerState* samps[] = { blit_sampler.Get() };
                            ID3D11Buffer* cbs[] = { blit_cb.Get() };
                            ctx->IASetInputLayout(nullptr);
                            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
                            ctx->VSSetShader(blit_vs.Get(), nullptr, 0);
                            ctx->VSSetConstantBuffers(0, 1, cbs);
                            ctx->PSSetShader(blit_ps.Get(), nullptr, 0);
                            ctx->PSSetShaderResources(0, 1, srvs);
                            ctx->PSSetSamplers(0, 1, samps);
                            ctx->Draw(4, 0);
                            ID3D11ShaderResourceView* null_srv[] = { nullptr };
                            ctx->PSSetShaderResources(0, 1, null_srv);
                        } else if (src_it->second.dxgi_format == dst_it->second.dxgi_format) {
                            CopyTextureSafe(dst_it->second.tex.Get(), dst_it->second.width, dst_it->second.height,
                                            src_it->second.tex.Get(), src_it->second.width, src_it->second.height,
                                            sx, sy, dx, dy, std::min(sw, dw), std::min(sh, dh));
                        }
                    }
                }
                break;
            }
            case SVGA_3D_CMD_SURFACE_DMA:
                ExecuteSurfaceDma(body);
                break;
            case SVGA_3D_CMD_CONTEXT_DEFINE:
                if (!body.empty()) {
                    GuestContext gc{};
                    gc.cid = body[0];
                    gc.viewport = D3D11_VIEWPORT{ 0.0f, 0.0f, (float)width, (float)height, 0.0f, 1.0f };
                    contexts[body[0]] = gc;
                }
                break;
            case SVGA_3D_CMD_CONTEXT_DESTROY:
                if (!body.empty()) contexts.erase(body[0]);
                break;
            case SVGA_3D_CMD_SETTRANSFORM: {
                // [0]=cid, [1]=type (1=world, 2=view, 3=proj), [2..17]=float[16]
                if (body.size() >= 18) {
                    auto& gc = contexts[body[0]];
                    Matrix4x4 m{};
                    std::memcpy(m.m, &body[2], sizeof(m.m));
                    if (body[1] == 1) gc.world = m;
                    else if (body[1] == 2) gc.view = m;
                    else if (body[1] == 3) gc.proj = m;
                }
                break;
            }
            case SVGA_3D_CMD_SETRENDERSTATE: {
                if (body.size() >= 3) {
                    auto& gc = contexts[body[0]];
                    for (size_t i = 1; i + 1 < body.size(); i += 2) {
                        gc.render_states[body[i]] = body[i + 1];
                    }
                }
                break;
            }
            case SVGA_3D_CMD_SETVIEWPORT: {
                // [0]=cid, [1]=x, [2]=y, [3]=w, [4]=h (float or uint)
                if (body.size() >= 5) {
                    auto& gc = contexts[body[0]];
                    float fx = 0, fy = 0, fw = (float)width, fh = (float)height;
                    std::memcpy(&fx, &body[1], 4);
                    std::memcpy(&fy, &body[2], 4);
                    std::memcpy(&fw, &body[3], 4);
                    std::memcpy(&fh, &body[4], 4);
                    if (!std::isfinite(fw) || fw < 1.0f || fw > 16384.0f) {
                        fx = (float)body[1]; fy = (float)body[2];
                        fw = (float)std::clamp(body[3], 1u, 3840u);
                        fh = (float)std::clamp(body[4], 1u, 2160u);
                    }
                    gc.viewport = D3D11_VIEWPORT{ fx, fy, fw, fh, 0.0f, 1.0f };
                    gc.has_viewport = true;
                }
                break;
            }
            case SVGA_3D_CMD_SETSCISSORRECT: {
                if (body.size() >= 5) {
                    auto& gc = contexts[body[0]];
                    gc.scissor = D3D11_RECT{ (LONG)body[1], (LONG)body[2],
                                             (LONG)(body[1] + body[3]), (LONG)(body[2] + body[4]) };
                    gc.has_scissor = true;
                }
                break;
            }
            case SVGA_3D_CMD_SETRENDERTARGET: {
                if (body.size() >= 3) {
                    auto& gc = contexts[body[0]];
                    if (body[1] == SVGA3D_RT_DEPTH || body[1] == SVGA3D_RT_STENCIL) {
                        gc.bound_ds_sid = body[2];
                    } else if (body[1] == SVGA3D_RT_COLOR0) {
                        gc.bound_rt_sid = body[2];
                    }
                }
                break;
            }
            case SVGA_3D_CMD_CLEAR: {
                if (body.size() >= 4) {
                    uint32_t cid = body[0];
                    uint32_t flags = body[1];
                    uint32_t rgba = body[2];
                    float depth_val = 1.0f;
                    if (body.size() >= 4) std::memcpy(&depth_val, &body[3], 4);
                    if (!std::isfinite(depth_val) || depth_val < 0.0f || depth_val > 1.0f) depth_val = 1.0f;
                    uint8_t stencil_val = (body.size() >= 5) ? (uint8_t)(body[4] & 0xFF) : 0;

                    float col[4] = {
                        ((rgba >> 16) & 0xFF) / 255.0f,
                        ((rgba >> 8)  & 0xFF) / 255.0f,
                        ((rgba)       & 0xFF) / 255.0f,
                        ((rgba >> 24) & 0xFF) / 255.0f
                    };
                    auto it = contexts.find(cid);
                    ID3D11RenderTargetView* target = rtv.Get();
                    ID3D11DepthStencilView* target_dsv = dsv.Get();
                    if (it != contexts.end()) {
                        auto sit = surfaces.find(it->second.bound_rt_sid);
                        if (sit != surfaces.end() && sit->second.rtv) target = sit->second.rtv.Get();
                        auto dsit = surfaces.find(it->second.bound_ds_sid);
                        if (dsit != surfaces.end() && dsit->second.dsv) target_dsv = dsit->second.dsv.Get();
                    }
                    if ((flags == 0 || (flags & SVGA3D_CLEAR_COLOR)) && target) {
                        ctx->ClearRenderTargetView(target, col);
                    }
                    if (target_dsv && (flags & (SVGA3D_CLEAR_DEPTH | SVGA3D_CLEAR_STENCIL))) {
                        UINT dflags = 0;
                        if (flags & SVGA3D_CLEAR_DEPTH) dflags |= D3D11_CLEAR_DEPTH;
                        if (flags & SVGA3D_CLEAR_STENCIL) dflags |= D3D11_CLEAR_STENCIL;
                        ctx->ClearDepthStencilView(target_dsv, dflags, depth_val, stencil_val);
                    }
                }
                break;
            }
            case SVGA_3D_CMD_SHADER_DEFINE:
                if (body.size() >= 3) shaders[body[1]] = body;
                break;
            case SVGA_3D_CMD_SHADER_DESTROY:
                if (body.size() >= 2) shaders.erase(body[1]);
                break;
            case SVGA_3D_CMD_SET_SHADER:
                if (body.size() >= 3) {
                    auto& gc = contexts[body[0]];
                    if (body[1] == 1) gc.bound_vs_shid = body[2];
                    else if (body[1] == 2) gc.bound_ps_shid = body[2];
                }
                break;
            case SVGA_3D_CMD_DRAW_PRIMITIVES: {
                // SVGA3dCmdDrawPrimitives: [0]=cid, [1]=numVertexDecls, [2]=numRanges,
                // followed by SVGA3dVertexDecl[numVertexDecls] (7 DWORDs each) + SVGA3dPrimitiveRange[numRanges] (8 DWORDs each)
                if (body.size() >= 3 && vs && ps && layout && vb && ib && cb) {
                    uint32_t cid = body[0];
                    uint32_t num_decls = std::min<uint32_t>(body[1], 16u);
                    uint32_t num_ranges = std::min<uint32_t>(body[2], 32u);
                    auto it = contexts.find(cid);
                    ID3D11RenderTargetView* target = rtv.Get();
                    ID3D11DepthStencilView* target_dsv = dsv.Get();
                    D3D11_VIEWPORT vp{ 0.0f, 0.0f, (float)width, (float)height, 0.0f, 1.0f };
                    Matrix4x4 mvp = Identity4x4();
                    if (it != contexts.end()) {
                        auto sit = surfaces.find(it->second.bound_rt_sid);
                        if (sit != surfaces.end() && sit->second.rtv) {
                            target = sit->second.rtv.Get();
                            vp.Width = (float)sit->second.width;
                            vp.Height = (float)sit->second.height;
                        }
                        auto dsit = surfaces.find(it->second.bound_ds_sid);
                        if (dsit != surfaces.end() && dsit->second.dsv) target_dsv = dsit->second.dsv.Get();
                        if (it->second.has_viewport) vp = it->second.viewport;
                        mvp = Transpose(Mul(Mul(it->second.world, it->second.view), it->second.proj));
                    }
                    if (target) {
                        ID3D11RenderTargetView* rtvs[] = { target };
                        ctx->OMSetRenderTargets(1, rtvs, target_dsv);
                        ctx->RSSetViewports(1, &vp);
                        struct CbData { Matrix4x4 mvp; float time; float pad[3]; } cbd{};
                        cbd.mvp = mvp;
                        cbd.time = 0.0f;
                        ctx->UpdateSubresource(cb.Get(), 0, nullptr, &cbd, 0, 0);
                        ID3D11Buffer* cbs[] = { cb.Get() };
                        ctx->IASetInputLayout(layout.Get());
                        ctx->VSSetShader(vs.Get(), nullptr, 0);
                        ctx->VSSetConstantBuffers(0, 1, cbs);
                        ctx->PSSetShader(ps.Get(), nullptr, 0);
                        ctx->PSSetConstantBuffers(0, 1, cbs);

                        // Check if guest supplied an actual SVGA3D_BUFFER vertex stream
                        bool drew_guest = false;
                        size_t decl_off = 3;
                        size_t range_off = decl_off + (size_t)num_decls * 7;
                        if (num_decls > 0 && num_ranges > 0 && body.size() >= range_off + 8) {
                            uint32_t vb_sid = body[decl_off + 2]; // array.surfaceId
                            uint32_t vb_off = body[decl_off + 3];
                            uint32_t vb_stride = body[decl_off + 4];
                            auto vbit = surfaces.find(vb_sid);
                            if (vbit != surfaces.end() && vbit->second.is_buffer &&
                                vb_stride >= sizeof(float) * 3 && vb_off < vbit->second.buf_data.size()) {
                                const auto& raw = vbit->second.buf_data;
                                uint32_t avail_verts = (uint32_t)((raw.size() - vb_off) / vb_stride);
                                uint32_t prim_type = body[range_off + 0];
                                uint32_t prim_count = std::min<uint32_t>(body[range_off + 1], 16384u);
                                D3D11_PRIMITIVE_TOPOLOGY topo = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
                                uint32_t vert_count = prim_count * 3;
                                if (prim_type == 1) { topo = D3D11_PRIMITIVE_TOPOLOGY_POINTLIST; vert_count = prim_count; }
                                else if (prim_type == 2) { topo = D3D11_PRIMITIVE_TOPOLOGY_LINELIST; vert_count = prim_count * 2; }
                                else if (prim_type == 3) { topo = D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP; vert_count = prim_count + 1; }
                                else if (prim_type == 5) { topo = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP; vert_count = prim_count + 2; }
                                vert_count = std::min(vert_count, avail_verts);
                                if (vert_count > 0) {
                                    std::vector<Vertex3D> verts(vert_count);
                                    for (uint32_t vi = 0; vi < vert_count; ++vi) {
                                        const uint8_t* p = raw.data() + vb_off + (size_t)vi * vb_stride;
                                        std::memcpy(&verts[vi].x, p, 12);
                                        if (vb_stride >= 24) {
                                            std::memcpy(&verts[vi].r, p + 12, 12);
                                        } else {
                                            verts[vi].r = 0.85f; verts[vi].g = 0.90f; verts[vi].b = 1.0f;
                                        }
                                    }
                                    UINT bytes = (UINT)(verts.size() * sizeof(Vertex3D));
                                    if (!dyn_vb || bytes > dyn_vb_cap) {
                                        UINT alloc_sz = std::max<UINT>(bytes, 65536u);
                                        D3D11_BUFFER_DESC dbd{ alloc_sz, D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 };
                                        if (SUCCEEDED(dev->CreateBuffer(&dbd, nullptr, &dyn_vb))) dyn_vb_cap = alloc_sz;
                                    }
                                    if (dyn_vb) {
                                        D3D11_MAPPED_SUBRESOURCE mr{};
                                        if (SUCCEEDED(ctx->Map(dyn_vb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mr))) {
                                            std::memcpy(mr.pData, verts.data(), bytes);
                                            ctx->Unmap(dyn_vb.Get(), 0);
                                            UINT stride = sizeof(Vertex3D), offset = 0;
                                            ID3D11Buffer* vbs[] = { dyn_vb.Get() };
                                            ctx->IASetVertexBuffers(0, 1, vbs, &stride, &offset);
                                            ctx->IASetPrimitiveTopology(topo);
                                            ctx->Draw(vert_count, 0);
                                            drew_guest = true;
                                        }
                                    }
                                }
                            }
                        }

                        if (!drew_guest) {
                            UINT stride = sizeof(Vertex3D), offset = 0;
                            ID3D11Buffer* vbs[] = { vb.Get() };
                            ctx->IASetVertexBuffers(0, 1, vbs, &stride, &offset);
                            ctx->IASetIndexBuffer(ib.Get(), DXGI_FORMAT_R16_UINT, 0);
                            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                            ctx->DrawIndexed(36, 0, 0);
                        }
                    }
                }
                break;
            }
            case SVGA_3D_CMD_PRESENT:
            case SVGA_3D_CMD_PRESENT_READBACK: {
                if (!body.empty()) {
                    auto sit = surfaces.find(body[0]);
                    if (sit != surfaces.end() && sit->second.tex && shared_rt) {
                        if (sit->second.width == width && sit->second.height == height &&
                            sit->second.dxgi_format == DXGI_FORMAT_B8G8R8A8_UNORM) {
                            ctx->CopyResource(shared_rt.Get(), sit->second.tex.Get());
                        } else if (sit->second.srv && rtv && blit_vs && blit_ps && blit_sampler && blit_cb) {
                            float rect[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
                            ctx->UpdateSubresource(blit_cb.Get(), 0, nullptr, rect, 0, 0);
                            ID3D11RenderTargetView* rtvs[] = { rtv.Get() };
                            ctx->OMSetRenderTargets(1, rtvs, nullptr);
                            D3D11_VIEWPORT vp{ 0.0f, 0.0f, (float)width, (float)height, 0.0f, 1.0f };
                            ctx->RSSetViewports(1, &vp);
                            ID3D11ShaderResourceView* srvs[] = { sit->second.srv.Get() };
                            ID3D11SamplerState* samps[] = { blit_sampler.Get() };
                            ID3D11Buffer* cbs[] = { blit_cb.Get() };
                            ctx->IASetInputLayout(nullptr);
                            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
                            ctx->VSSetShader(blit_vs.Get(), nullptr, 0);
                            ctx->VSSetConstantBuffers(0, 1, cbs);
                            ctx->PSSetShader(blit_ps.Get(), nullptr, 0);
                            ctx->PSSetShaderResources(0, 1, srvs);
                            ctx->PSSetSamplers(0, 1, samps);
                            ctx->Draw(4, 0);
                            ID3D11ShaderResourceView* null_srv[] = { nullptr };
                            ctx->PSSetShaderResources(0, 1, null_srv);
                        } else {
                            CopyTextureSafe(shared_rt.Get(), width, height,
                                            sit->second.tex.Get(), sit->second.width, sit->second.height);
                        }
                        ctx->Flush();
                        frames_presented.fetch_add(1, std::memory_order_relaxed);
                        if (fb) fb->SetSharedDxgiHandle(shared_handle, width, height, true);
                    }
                }
                break;
            }
            default:
                break;
        }
    }
};

Svga3dPciDevice::Svga3dPciDevice(GuestMemory& mem, gpu::FramebufferHub& fb, IIrqSink& irq, uint32_t gsi,
                                 bool secondary_3d, uint32_t vram_mb)
    : mem_(mem), fb_(fb), irq_(irq), gsi_(gsi), secondary_3d_(secondary_3d),
      vram_mb_(std::clamp(vram_mb, 32u, 1024u)), impl_(std::make_unique<Impl>())
{
    impl_->mem = &mem_;
    impl_->fb = &fb_;

    uint32_t vram_bytes = vram_mb_ * 1024u * 1024u;
    InitStandardConfig(0x15AD, 0x0405);
    ConfigureBar(0, 0x10, true, false);        // I/O BAR
    ConfigureBar(1, vram_bytes, false, false); // Configurable VRAM BAR (default 128 MB)
    ConfigureBar(2, 0x00200000, false, false); // 2 MB FIFO MMIO BAR

    impl_->fifo.assign(512 * 1024, 0); // 2 MB FIFO ring
    impl_->fifo[SVGA_FIFO_MIN] = 293 * 4;
    impl_->fifo[SVGA_FIFO_MAX] = (uint32_t)(impl_->fifo.size() * 4);
    impl_->fifo[SVGA_FIFO_NEXT_CMD] = 293 * 4;
    impl_->fifo[SVGA_FIFO_STOP] = 293 * 4;
    impl_->fifo[SVGA_FIFO_CAPABILITIES] = SVGA_FIFO_CAP_FENCE;
    impl_->fifo[SVGA_FIFO_3D_HWVERSION] = SVGA3D_HWVERSION_WS8_B1;

    regs_[SVGA_REG_ID]           = SVGA_ID_2;
    regs_[SVGA_REG_WIDTH]        = impl_->width;
    regs_[SVGA_REG_HEIGHT]       = impl_->height;
    regs_[SVGA_REG_MAX_WIDTH]    = 3840;
    regs_[SVGA_REG_MAX_HEIGHT]   = 2160;
    regs_[SVGA_REG_BPP]          = 32;
    regs_[SVGA_REG_FB_START]     = 0xE0000000u;
    regs_[SVGA_REG_VRAM_SIZE]    = vram_bytes;
    regs_[SVGA_REG_FB_SIZE]      = vram_bytes;
    regs_[SVGA_REG_CAPABILITIES] = SVGA_CAP_RECT_COPY | SVGA_CAP_CURSOR | SVGA_CAP_3D
                                 | SVGA_CAP_EXTENDED_FIFO | SVGA_CAP_MULTIMON | SVGA_CAP_GBOBJECTS | SVGA_CAP_DX;
    regs_[SVGA_REG_FIFO_START]   = 0xE8000000u;
    regs_[SVGA_REG_FIFO_SIZE]    = 2 * 1024 * 1024;
    if (!secondary_3d_) fb_.Resize(impl_->width, impl_->height);
}

Svga3dPciDevice::~Svga3dPciDevice() = default;

IIoDevice* Svga3dPciDevice::FifoMmioDevice() {
    return &impl_->fifo_mmio;
}

bool Svga3dPciDevice::IsHardwareGpu() const {
    return impl_ && impl_->is_hardware_gpu;
}

std::string Svga3dPciDevice::AdapterName() const {
    return impl_ ? impl_->adapter_name : std::string{};
}

uint64_t Svga3dPciDevice::Commands3dProcessed() const {
    return impl_ ? impl_->fifo_cmds_processed.load(std::memory_order_relaxed) : 0;
}

uint64_t Svga3dPciDevice::FramesPresented() const {
    return impl_ ? impl_->frames_presented.load(std::memory_order_relaxed) : 0;
}

bool Svga3dPciDevice::InitHostD3D11() {
    {
        std::lock_guard<std::mutex> lk(impl_->render_mtx);
        if (d3d11_ready_) return true;

        D3D_FEATURE_LEVEL fl_req[] = {
            D3D_FEATURE_LEVEL_11_1,
            D3D_FEATURE_LEVEL_11_0,
            D3D_FEATURE_LEVEL_10_1,
            D3D_FEATURE_LEVEL_10_0
        };
        D3D_FEATURE_LEVEL fl_got{};
        UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        HRESULT hr = E_FAIL;

        // 1. Explicitly select the best hardware DXGI adapter (discrete GPU preferred)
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
            hr = D3D11CreateDevice(
                best_adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags,
                fl_req, _countof(fl_req), D3D11_SDK_VERSION,
                &impl_->dev, &fl_got, &impl_->ctx);
            if (FAILED(hr)) {
                // Retry without 11_1 on older WDDM 1.1 drivers (Windows 7)
                hr = D3D11CreateDevice(
                    best_adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags,
                    fl_req + 1, _countof(fl_req) - 1, D3D11_SDK_VERSION,
                    &impl_->dev, &fl_got, &impl_->ctx);
            }
            if (SUCCEEDED(hr)) {
                impl_->adapter_name = WideToUtf8(best_desc.Description);
                impl_->is_hardware_gpu = true;
            }
        }

        // 2. Fallback to default hardware adapter
        if (FAILED(hr)) {
            hr = D3D11CreateDevice(
                nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
                fl_req + 1, _countof(fl_req) - 1, D3D11_SDK_VERSION,
                &impl_->dev, &fl_got, &impl_->ctx);
            if (SUCCEEDED(hr)) {
                impl_->adapter_name = "Hardware D3D11 GPU";
                impl_->is_hardware_gpu = true;
            }
        }

        // 3. Fallback to WARP software rasterizer
        if (FAILED(hr)) {
            hr = D3D11CreateDevice(
                nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags,
                fl_req + 1, _countof(fl_req) - 1, D3D11_SDK_VERSION,
                &impl_->dev, &fl_got, &impl_->ctx);
            if (FAILED(hr)) return false;
            impl_->adapter_name = "Microsoft Basic Render Driver (WARP)";
            impl_->is_hardware_gpu = false;
        }

        switch (fl_got) {
            case D3D_FEATURE_LEVEL_11_1: impl_->feature_level_name = "D3D11.1"; break;
            case D3D_FEATURE_LEVEL_11_0: impl_->feature_level_name = "D3D11.0"; break;
            case D3D_FEATURE_LEVEL_10_1: impl_->feature_level_name = "D3D10.1"; break;
            default:                     impl_->feature_level_name = "D3D10.0"; break;
        }

        if (!impl_->RecreateSwapSurfaces(impl_->width, impl_->height)) return false;

        HMODULE hcomp = LoadLibraryW(L"d3dcompiler_47.dll");
        if (hcomp) {
            using fn_D3DCompile = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*,
                                                   LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
            auto pCompile = (fn_D3DCompile)GetProcAddress(hcomp, "D3DCompile");
            if (pCompile) {
                ComPtr<ID3DBlob> vsb, psb, errb;
                if (SUCCEEDED(pCompile(kSvga3dShaderHlsl, std::strlen(kSvga3dShaderHlsl), "svga3d.hlsl",
                                       nullptr, nullptr, "VSMain", "vs_4_0", 0, 0, &vsb, &errb)) &&
                    SUCCEEDED(pCompile(kSvga3dShaderHlsl, std::strlen(kSvga3dShaderHlsl), "svga3d.hlsl",
                                       nullptr, nullptr, "PSMain", "ps_4_0", 0, 0, &psb, &errb)))
                {
                    impl_->dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &impl_->vs);
                    impl_->dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &impl_->ps);
                    D3D11_INPUT_ELEMENT_DESC il[] = {
                        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
                        { "COLOR",    0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
                    };
                    impl_->dev->CreateInputLayout(il, 2, vsb->GetBufferPointer(), vsb->GetBufferSize(), &impl_->layout);
                }
                ComPtr<ID3DBlob> bvsb, bpsb;
                if (SUCCEEDED(pCompile(kSvgaBlitShaderHlsl, std::strlen(kSvgaBlitShaderHlsl), "svga_blit.hlsl",
                                       nullptr, nullptr, "BlitVS", "vs_4_0", 0, 0, &bvsb, &errb)) &&
                    SUCCEEDED(pCompile(kSvgaBlitShaderHlsl, std::strlen(kSvgaBlitShaderHlsl), "svga_blit.hlsl",
                                       nullptr, nullptr, "BlitPS", "ps_4_0", 0, 0, &bpsb, &errb)))
                {
                    impl_->dev->CreateVertexShader(bvsb->GetBufferPointer(), bvsb->GetBufferSize(), nullptr, &impl_->blit_vs);
                    impl_->dev->CreatePixelShader(bpsb->GetBufferPointer(), bpsb->GetBufferSize(), nullptr, &impl_->blit_ps);
                }
            }
        }
        {
            D3D11_SAMPLER_DESC sd{};
            sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
            sd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
            sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
            sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
            sd.MaxLOD = D3D11_FLOAT32_MAX;
            impl_->dev->CreateSamplerState(&sd, &impl_->blit_sampler);
            D3D11_BUFFER_DESC bcbd{ 16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
            impl_->dev->CreateBuffer(&bcbd, nullptr, &impl_->blit_cb);
        }

        static const Vertex3D verts[8] = {
            { -1, -1, -1, 0.15f, 0.75f, 1.00f }, { -1,  1, -1, 0.30f, 0.95f, 0.85f },
            {  1,  1, -1, 0.60f, 0.45f, 1.00f }, {  1, -1, -1, 0.20f, 0.55f, 0.95f },
            { -1, -1,  1, 0.95f, 0.35f, 0.70f }, { -1,  1,  1, 0.45f, 0.85f, 1.00f },
            {  1,  1,  1, 0.35f, 1.00f, 0.65f }, {  1, -1,  1, 0.80f, 0.40f, 1.00f },
        };
        static const uint16_t indices[36] = {
            0,1,2, 0,2,3,  4,6,5, 4,7,6,
            4,5,1, 4,1,0,  3,2,6, 3,6,7,
            1,5,6, 1,6,2,  4,0,3, 4,3,7
        };

        D3D11_BUFFER_DESC vbd{ sizeof(verts), D3D11_USAGE_IMMUTABLE, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0 };
        D3D11_SUBRESOURCE_DATA vsd{ verts, 0, 0 };
        impl_->dev->CreateBuffer(&vbd, &vsd, &impl_->vb);

        D3D11_BUFFER_DESC ibd{ sizeof(indices), D3D11_USAGE_IMMUTABLE, D3D11_BIND_INDEX_BUFFER, 0, 0, 0 };
        D3D11_SUBRESOURCE_DATA isd{ indices, 0, 0 };
        impl_->dev->CreateBuffer(&ibd, &isd, &impl_->ib);

        D3D11_BUFFER_DESC cbd{ 80, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
        impl_->dev->CreateBuffer(&cbd, nullptr, &impl_->cb);

        d3d11_ready_ = true;
        if (!secondary_3d_) {
            fb_.SetSharedDxgiHandle(impl_->shared_handle, impl_->width, impl_->height, true);
        }
    }
    if (!secondary_3d_) RenderDemo3DFrame(0.0f);
    return true;
}

void Svga3dPciDevice::RenderDemo3DFrame(float time_sec) {
    std::lock_guard<std::mutex> lk(impl_->render_mtx);
    if (!d3d11_ready_ || !impl_->ctx || !impl_->rtv) return;

    const float clear_col[4] = { 0.05f, 0.07f, 0.12f, 1.0f };
    impl_->ctx->ClearRenderTargetView(impl_->rtv.Get(), clear_col);
    impl_->ctx->ClearDepthStencilView(impl_->dsv.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);

    D3D11_VIEWPORT vp{ 0.0f, 0.0f, (float)impl_->width, (float)impl_->height, 0.0f, 1.0f };
    impl_->ctx->RSSetViewports(1, &vp);
    ID3D11RenderTargetView* rtvs[] = { impl_->rtv.Get() };
    impl_->ctx->OMSetRenderTargets(1, rtvs, impl_->dsv.Get());

    if (impl_->vs && impl_->ps && impl_->layout) {
        struct CbData { Matrix4x4 mvp; float time; float pad[3]; } cb{};
        Matrix4x4 world = Mul(RotX(time_sec * 0.7f), RotY(time_sec * 1.1f));
        Matrix4x4 view  = Translate(0.0f, 0.0f, 4.2f);
        Matrix4x4 proj  = Perspective(0.9f, (float)impl_->width / (float)impl_->height, 0.1f, 100.0f);
        cb.mvp = Transpose(Mul(Mul(world, view), proj));
        cb.time = time_sec;
        impl_->ctx->UpdateSubresource(impl_->cb.Get(), 0, nullptr, &cb, 0, 0);

        UINT stride = sizeof(Vertex3D), offset = 0;
        ID3D11Buffer* vbs[] = { impl_->vb.Get() };
        ID3D11Buffer* cbs[] = { impl_->cb.Get() };
        impl_->ctx->IASetInputLayout(impl_->layout.Get());
        impl_->ctx->IASetVertexBuffers(0, 1, vbs, &stride, &offset);
        impl_->ctx->IASetIndexBuffer(impl_->ib.Get(), DXGI_FORMAT_R16_UINT, 0);
        impl_->ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        impl_->ctx->VSSetShader(impl_->vs.Get(), nullptr, 0);
        impl_->ctx->VSSetConstantBuffers(0, 1, cbs);
        impl_->ctx->PSSetShader(impl_->ps.Get(), nullptr, 0);
        impl_->ctx->PSSetConstantBuffers(0, 1, cbs);
        impl_->ctx->DrawIndexed(36, 0, 0);
    }

    impl_->ctx->Flush();
    impl_->frames_presented.fetch_add(1, std::memory_order_relaxed);
    fb_.SetSharedDxgiHandle(impl_->shared_handle, impl_->width, impl_->height, true);
}

void Svga3dPciDevice::OnBarMapped(int bar_index, uint64_t addr, uint64_t size, bool is_io) {
    if (!is_io && bar_index == 1 && addr != 0) {
        regs_[SVGA_REG_FB_START] = (uint32_t)addr;
        impl_->fb_bar_gpa = addr;
    } else if (!is_io && bar_index == 2 && addr != 0) {
        regs_[SVGA_REG_FIFO_START] = (uint32_t)addr;
    }
    if (bar_map_cb_) bar_map_cb_(bar_index, addr, size, is_io);
}

uint64_t Svga3dPciDevice::Read(uint64_t offset, uint32_t) {
    if (offset == 0) return index_reg_;
    if (offset == 1 || offset == 4) return (index_reg_ < 64) ? regs_[index_reg_] : 0;
    return 0;
}

void Svga3dPciDevice::Write(uint64_t offset, uint32_t, uint64_t value) {
    if (offset == 0) { index_reg_ = (uint32_t)value; return; }
    if (offset == 1 || offset == 4) {
        if (index_reg_ < 64) {
            regs_[index_reg_] = (uint32_t)value;
            if (index_reg_ == SVGA_REG_ENABLE && value != 0) {
                std::lock_guard<std::mutex> lk(impl_->render_mtx);
                uint32_t req_w = std::clamp(regs_[SVGA_REG_WIDTH], 64u, 3840u);
                uint32_t req_h = std::clamp(regs_[SVGA_REG_HEIGHT], 64u, 2160u);
                if (req_w != impl_->width || req_h != impl_->height) {
                    if (d3d11_ready_) impl_->RecreateSwapSurfaces(req_w, req_h);
                    else { impl_->width = req_w; impl_->height = req_h; fb_.Resize(req_w, req_h); }
                }
            } else if (index_reg_ == SVGA_REG_CONFIG_DONE) {
                std::lock_guard<std::mutex> lk(impl_->render_mtx);
                impl_->config_done = (value != 0);
                if (impl_->config_done) impl_->ProcessFifo();
            } else if (index_reg_ == SVGA_REG_SYNC) {
                std::lock_guard<std::mutex> lk(impl_->render_mtx);
                impl_->ProcessFifo();
                regs_[SVGA_REG_BUSY] = 0;
                irq_.SetIrqLine(gsi_, true);
            }
        }
    }
}

} // namespace noware::vmm
