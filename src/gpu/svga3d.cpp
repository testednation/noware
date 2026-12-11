#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include "noware/vmm.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>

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

// SVGA 2D / 3D Command Opcodes (VMware SVGA3D WDDM ABI)
constexpr uint32_t SVGA_CMD_UPDATE                 = 1;
constexpr uint32_t SVGA_3D_CMD_SURFACE_DEFINE      = 1040;
constexpr uint32_t SVGA_3D_CMD_SURFACE_DESTROY     = 1041;
constexpr uint32_t SVGA_3D_CMD_CONTEXT_DEFINE      = 1046;
constexpr uint32_t SVGA_3D_CMD_CONTEXT_DESTROY     = 1047;
constexpr uint32_t SVGA_3D_CMD_SETRENDERTARGET     = 1051;
constexpr uint32_t SVGA_3D_CMD_CLEAR               = 1057;
constexpr uint32_t SVGA_3D_CMD_PRESENT             = 1058;
constexpr uint32_t SVGA_3D_CMD_SHADER_DEFINE       = 1059;
constexpr uint32_t SVGA_3D_CMD_SHADER_DESTROY      = 1060;
constexpr uint32_t SVGA_3D_CMD_DRAW_PRIMITIVES     = 1064;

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

struct Vertex3D { float x, y, z, r, g, b; };
struct Matrix4x4 { float m[16]; };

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

struct GuestSurface {
    uint32_t sid = 0;
    uint32_t width = 0, height = 0;
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11RenderTargetView> rtv;
};

struct GuestContext {
    uint32_t cid = 0;
    uint32_t bound_rt_sid = 0;
    uint32_t bound_vs_shid = 0;
    uint32_t bound_ps_shid = 0;
};

} // namespace

struct Svga3dPciDevice::Impl {
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11Texture2D> shared_rt;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11Texture2D> depth_tex;
    ComPtr<ID3D11DepthStencilView> dsv;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11InputLayout> layout;
    ComPtr<ID3D11Buffer> vb;
    ComPtr<ID3D11Buffer> ib;
    ComPtr<ID3D11Buffer> cb;
    HANDLE shared_handle = nullptr;
    uint32_t width = 1024;
    uint32_t height = 640;

    // SVGA3D WDDM FIFO state
    std::vector<uint32_t> fifo;
    std::unordered_map<uint32_t, GuestSurface> surfaces;
    std::unordered_map<uint32_t, GuestContext> contexts;
    std::unordered_map<uint32_t, std::vector<uint32_t>> shaders;
    uint64_t fifo_cmds_processed = 0;
    std::mutex render_mtx;

    void ProcessFifo() {
        if (fifo.size() < 293) return;
        uint32_t min_off = fifo[SVGA_FIFO_MIN];
        uint32_t max_off = fifo[SVGA_FIFO_MAX];
        uint32_t next_cmd = fifo[SVGA_FIFO_NEXT_CMD];
        uint32_t stop_off = fifo[SVGA_FIFO_STOP];
        if (min_off < 16 || max_off > fifo.size() * 4 || stop_off == next_cmd) return;

        auto read_dw = [&](uint32_t& pos) -> uint32_t {
            uint32_t v = fifo[(pos / 4) % fifo.size()];
            pos += 4;
            if (pos >= max_off) pos = min_off;
            return v;
        };

        int guard = 0;
        while (stop_off != next_cmd && guard++ < 512) {
            uint32_t cmd = read_dw(stop_off);
            fifo_cmds_processed++;

            if (cmd == SVGA_CMD_UPDATE) {
                (void)read_dw(stop_off); (void)read_dw(stop_off);
                (void)read_dw(stop_off); (void)read_dw(stop_off);
            } else if (cmd >= 1040 && cmd <= 1150) {
                uint32_t byte_len = read_dw(stop_off);
                uint32_t dw_len = (byte_len + 3) / 4;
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

    void Execute3dCmd(uint32_t cmd, const std::vector<uint32_t>& body) {
        if (!dev || !ctx) return;
        switch (cmd) {
            case SVGA_3D_CMD_SURFACE_DEFINE: {
                if (body.size() >= 10) {
                    GuestSurface gs{};
                    gs.sid = body[0];
                    gs.width = std::clamp(body[7], 1u, 3840u);
                    gs.height = std::clamp(body[8], 1u, 2160u);
                    D3D11_TEXTURE2D_DESC td{};
                    td.Width = gs.width; td.Height = gs.height;
                    td.MipLevels = 1; td.ArraySize = 1;
                    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                    td.SampleDesc.Count = 1;
                    td.Usage = D3D11_USAGE_DEFAULT;
                    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
                    if (SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &gs.tex))) {
                        dev->CreateRenderTargetView(gs.tex.Get(), nullptr, &gs.rtv);
                        surfaces[gs.sid] = std::move(gs);
                    }
                }
                break;
            }
            case SVGA_3D_CMD_SURFACE_DESTROY:
                if (!body.empty()) surfaces.erase(body[0]);
                break;
            case SVGA_3D_CMD_CONTEXT_DEFINE:
                if (!body.empty()) contexts[body[0]] = GuestContext{ body[0] };
                break;
            case SVGA_3D_CMD_CONTEXT_DESTROY:
                if (!body.empty()) contexts.erase(body[0]);
                break;
            case SVGA_3D_CMD_SETRENDERTARGET:
                if (body.size() >= 3) contexts[body[0]].bound_rt_sid = body[2];
                break;
            case SVGA_3D_CMD_CLEAR: {
                if (body.size() >= 4) {
                    uint32_t cid = body[0];
                    uint32_t rgba = body[2];
                    float col[4] = {
                        ((rgba >> 16) & 0xFF) / 255.0f,
                        ((rgba >> 8)  & 0xFF) / 255.0f,
                        ((rgba)       & 0xFF) / 255.0f,
                        ((rgba >> 24) & 0xFF) / 255.0f
                    };
                    auto it = contexts.find(cid);
                    ID3D11RenderTargetView* target = rtv.Get();
                    if (it != contexts.end()) {
                        auto sit = surfaces.find(it->second.bound_rt_sid);
                        if (sit != surfaces.end() && sit->second.rtv) target = sit->second.rtv.Get();
                    }
                    if (target) ctx->ClearRenderTargetView(target, col);
                }
                break;
            }
            case SVGA_3D_CMD_SHADER_DEFINE:
                if (body.size() >= 3) shaders[body[1]] = body;
                break;
            case SVGA_3D_CMD_SHADER_DESTROY:
                if (body.size() >= 2) shaders.erase(body[1]);
                break;
            case SVGA_3D_CMD_PRESENT: {
                if (!body.empty()) {
                    auto sit = surfaces.find(body[0]);
                    if (sit != surfaces.end() && sit->second.tex && shared_rt) {
                        ctx->CopyResource(shared_rt.Get(), sit->second.tex.Get());
                        ctx->Flush();
                    }
                }
                break;
            }
            default: break;
        }
    }
};

Svga3dPciDevice::Svga3dPciDevice(GuestMemory& mem, gpu::FramebufferHub& fb, IIrqSink& irq, uint32_t gsi)
    : mem_(mem), fb_(fb), irq_(irq), gsi_(gsi), impl_(std::make_unique<Impl>())
{
    InitStandardConfig(0x15AD, 0x0405);
    ConfigureBar(0, 0x10, true, false);        // I/O BAR
    ConfigureBar(1, 0x08000000, false, false); // 128 MB VRAM BAR
    ConfigureBar(2, 0x00200000, false, false); // 2 MB FIFO BAR

    impl_->fifo.assign(512 * 1024, 0); // 2 MB FIFO ring
    impl_->fifo[SVGA_FIFO_MIN] = 293 * 4;
    impl_->fifo[SVGA_FIFO_MAX] = (uint32_t)(impl_->fifo.size() * 4);
    impl_->fifo[SVGA_FIFO_NEXT_CMD] = 293 * 4;
    impl_->fifo[SVGA_FIFO_STOP] = 293 * 4;

    regs_[SVGA_REG_ID]           = SVGA_ID_2;
    regs_[SVGA_REG_WIDTH]        = impl_->width;
    regs_[SVGA_REG_HEIGHT]       = impl_->height;
    regs_[SVGA_REG_MAX_WIDTH]    = 3840;
    regs_[SVGA_REG_MAX_HEIGHT]   = 2160;
    regs_[SVGA_REG_BPP]          = 32;
    regs_[SVGA_REG_FB_START]     = 0xE0000000u;
    regs_[SVGA_REG_VRAM_SIZE]    = 128 * 1024 * 1024;
    regs_[SVGA_REG_FB_SIZE]      = 128 * 1024 * 1024;
    regs_[SVGA_REG_CAPABILITIES] = SVGA_CAP_RECT_COPY | SVGA_CAP_CURSOR | SVGA_CAP_3D
                                 | SVGA_CAP_EXTENDED_FIFO | SVGA_CAP_MULTIMON | SVGA_CAP_GBOBJECTS | SVGA_CAP_DX;
    regs_[SVGA_REG_FIFO_START]   = 0xE8000000u;
    regs_[SVGA_REG_FIFO_SIZE]    = 2 * 1024 * 1024;
    fb_.Resize(impl_->width, impl_->height);
}

Svga3dPciDevice::~Svga3dPciDevice() = default;

bool Svga3dPciDevice::InitHostD3D11() {
    {
        std::lock_guard<std::mutex> lk(impl_->render_mtx);
        if (d3d11_ready_) return true;

        D3D_FEATURE_LEVEL fl_req[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0 };
        D3D_FEATURE_LEVEL fl_got{};
        UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        HRESULT hr = D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
            fl_req, _countof(fl_req), D3D11_SDK_VERSION,
            &impl_->dev, &fl_got, &impl_->ctx);
        if (FAILED(hr)) {
            hr = D3D11CreateDevice(
                nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags,
                fl_req, _countof(fl_req), D3D11_SDK_VERSION,
                &impl_->dev, &fl_got, &impl_->ctx);
            if (FAILED(hr)) return false;
        }

        D3D11_TEXTURE2D_DESC td{};
        td.Width = impl_->width; td.Height = impl_->height;
        td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        td.MiscFlags = D3D11_RESOURCE_MISC_SHARED;

        if (FAILED(impl_->dev->CreateTexture2D(&td, nullptr, &impl_->shared_rt))) return false;
        if (FAILED(impl_->dev->CreateRenderTargetView(impl_->shared_rt.Get(), nullptr, &impl_->rtv))) return false;

        ComPtr<IDXGIResource> dxgi_res;
        if (SUCCEEDED(impl_->shared_rt.As(&dxgi_res))) dxgi_res->GetSharedHandle(&impl_->shared_handle);

        D3D11_TEXTURE2D_DESC dd = td;
        dd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
        dd.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        dd.MiscFlags = 0;
        if (FAILED(impl_->dev->CreateTexture2D(&dd, nullptr, &impl_->depth_tex))) return false;
        if (FAILED(impl_->dev->CreateDepthStencilView(impl_->depth_tex.Get(), nullptr, &impl_->dsv))) return false;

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
            }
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
        fb_.SetSharedDxgiHandle(impl_->shared_handle, impl_->width, impl_->height, true);
    }
    RenderDemo3DFrame(0.0f);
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
    fb_.SetSharedDxgiHandle(impl_->shared_handle, impl_->width, impl_->height, true);
}

void Svga3dPciDevice::OnBarMapped(int, uint64_t, uint64_t, bool) {}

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
            if (index_reg_ == SVGA_REG_SYNC) {
                std::lock_guard<std::mutex> lk(impl_->render_mtx);
                impl_->ProcessFifo();
                regs_[SVGA_REG_BUSY] = 0;
                irq_.SetIrqLine(gsi_, true);
            }
        }
    }
}

} // namespace noware::vmm
