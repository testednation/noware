#include "noware/vmm.h"
#include <algorithm>
#include <cstring>
#include <unordered_map>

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

#pragma pack(push, 1)
struct VgpuCtrlHdr {
    uint32_t type;
    uint32_t flags;
    uint64_t fence_id;
    uint32_t ctx_id;
    uint32_t padding;
};
struct VgpuRect { uint32_t x, y, w, h; };
struct VgpuMemEntry { uint64_t addr; uint32_t length; uint32_t pad; };
struct VgpuRes2d {
    uint32_t id = 0;
    uint32_t width = 0, height = 0, format = 0;
    bool is_3d = false;
    std::vector<VgpuMemEntry> backing;
    std::vector<uint32_t> pixels;
};
#pragma pack(pop)

// Per-device VirtIO-GPU resource/context state keyed by device pointer
struct VgpuState {
    std::unordered_map<uint32_t, VgpuRes2d> resources;
    std::unordered_map<uint32_t, std::string> contexts;
    uint32_t scanout_res_id = 0;
};
std::unordered_map<const VirtioGpuDevice*, VgpuState> g_vgpu_states;

} // namespace

VirtioGpuDevice::VirtioGpuDevice(GuestMemory& mem, gpu::FramebufferHub& fb, IIrqSink& irq, uint32_t gsi)
    : VirtioPciDevice(16 /* VIRTIO_ID_GPU */, mem, irq, gsi), fb_(fb)
{
    fb_.Resize(width_, height_);
    g_vgpu_states[this] = {};
}

uint32_t VirtioGpuDevice::ReadDeviceConfig(uint64_t offset, uint32_t) {
    if (offset == 0) return 0; // events_read
    if (offset == 4) return 0; // events_clear
    if (offset == 8) return 1; // num_scanouts
    if (offset == 12) return 2; // num_capsets (VirGL v1 + VirGL v2)
    return 0;
}

void VirtioGpuDevice::OnQueueNotify(uint16_t qidx) {
    auto& st = g_vgpu_states[this];
    uint16_t head = 0;
    std::vector<DescChainBuf> bufs;
    bool did_work = false;

    while (PopAvailChain(qidx, head, bufs)) {
        if (bufs.size() < 2) { PushUsed(qidx, head, 0); continue; }

        std::vector<uint8_t> req_buf(bufs[0].len);
        mem_.Read(bufs[0].addr, req_buf.data(), req_buf.size());
        if (req_buf.size() < sizeof(VgpuCtrlHdr)) { PushUsed(qidx, head, 0); continue; }

        VgpuCtrlHdr hdr{};
        std::memcpy(&hdr, req_buf.data(), sizeof(hdr));
        VgpuCtrlHdr resp{ VIRTIO_GPU_RESP_OK_NODATA, 0, hdr.fence_id, hdr.ctx_id, 0 };
        uint32_t written = sizeof(resp);

        switch (hdr.type) {
            case VIRTIO_GPU_CMD_GET_DISPLAY_INFO: {
                struct { VgpuCtrlHdr h; struct { uint32_t x, y, w, h, en, fl; } p[16]; } di{};
                di.h = { VIRTIO_GPU_RESP_OK_DISPLAY_INFO, 0, hdr.fence_id, 0, 0 };
                di.p[0] = { 0, 0, width_, height_, 1, 0 };
                mem_.Write(bufs.back().addr, &di, std::min<size_t>(sizeof(di), bufs.back().len));
                written = sizeof(di);
                break;
            }
            case VIRTIO_GPU_CMD_RESOURCE_CREATE_2D: {
                if (req_buf.size() >= sizeof(VgpuCtrlHdr) + 16) {
                    uint32_t args[4]{};
                    std::memcpy(args, req_buf.data() + sizeof(VgpuCtrlHdr), 16);
                    VgpuRes2d r{};
                    r.id = args[0]; r.format = args[1];
                    r.width = std::clamp(args[2], 1u, 3840u);
                    r.height = std::clamp(args[3], 1u, 2160u);
                    r.pixels.assign((size_t)r.width * r.height, 0xFF10141Cu);
                    st.resources[r.id] = std::move(r);
                }
                mem_.Write(bufs.back().addr, &resp, std::min<size_t>(sizeof(resp), bufs.back().len));
                break;
            }
            case VIRTIO_GPU_CMD_RESOURCE_CREATE_3D: {
                if (req_buf.size() >= sizeof(VgpuCtrlHdr) + 24) {
                    uint32_t args[6]{};
                    std::memcpy(args, req_buf.data() + sizeof(VgpuCtrlHdr), 24);
                    VgpuRes2d r{};
                    r.id = args[0]; r.format = args[2];
                    r.width = std::clamp(args[4], 1u, 3840u);
                    r.height = std::clamp(args[5], 1u, 2160u);
                    r.is_3d = true;
                    r.pixels.assign((size_t)r.width * r.height, 0xFF101828u);
                    st.resources[r.id] = std::move(r);
                }
                mem_.Write(bufs.back().addr, &resp, std::min<size_t>(sizeof(resp), bufs.back().len));
                break;
            }
            case VIRTIO_GPU_CMD_RESOURCE_UNREF: {
                if (req_buf.size() >= sizeof(VgpuCtrlHdr) + 4) {
                    uint32_t rid = 0; std::memcpy(&rid, req_buf.data() + sizeof(VgpuCtrlHdr), 4);
                    st.resources.erase(rid);
                }
                mem_.Write(bufs.back().addr, &resp, std::min<size_t>(sizeof(resp), bufs.back().len));
                break;
            }
            case VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING: {
                if (req_buf.size() >= sizeof(VgpuCtrlHdr) + 8) {
                    uint32_t rid = 0, nr = 0;
                    std::memcpy(&rid, req_buf.data() + sizeof(VgpuCtrlHdr), 4);
                    std::memcpy(&nr,  req_buf.data() + sizeof(VgpuCtrlHdr) + 4, 4);
                    auto it = st.resources.find(rid);
                    if (it != st.resources.end()) {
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
                mem_.Write(bufs.back().addr, &resp, std::min<size_t>(sizeof(resp), bufs.back().len));
                break;
            }
            case VIRTIO_GPU_CMD_RESOURCE_DETACH_BACKING: {
                if (req_buf.size() >= sizeof(VgpuCtrlHdr) + 4) {
                    uint32_t rid = 0; std::memcpy(&rid, req_buf.data() + sizeof(VgpuCtrlHdr), 4);
                    if (auto it = st.resources.find(rid); it != st.resources.end()) it->second.backing.clear();
                }
                mem_.Write(bufs.back().addr, &resp, std::min<size_t>(sizeof(resp), bufs.back().len));
                break;
            }
            case VIRTIO_GPU_CMD_SET_SCANOUT: {
                if (req_buf.size() >= sizeof(VgpuCtrlHdr) + 24) {
                    uint32_t rid = 0;
                    std::memcpy(&rid, req_buf.data() + sizeof(VgpuCtrlHdr) + 20, 4);
                    st.scanout_res_id = rid;
                }
                mem_.Write(bufs.back().addr, &resp, std::min<size_t>(sizeof(resp), bufs.back().len));
                break;
            }
            case VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D: {
                if (req_buf.size() >= sizeof(VgpuCtrlHdr) + 28) {
                    uint32_t rid = 0;
                    std::memcpy(&rid, req_buf.data() + sizeof(VgpuCtrlHdr) + 24, 4);
                    auto it = st.resources.find(rid);
                    if (it != st.resources.end() && !it->second.backing.empty()) {
                        auto* dst = reinterpret_cast<uint8_t*>(it->second.pixels.data());
                        size_t max_bytes = it->second.pixels.size() * 4;
                        size_t cur = 0;
                        for (const auto& me : it->second.backing) {
                            if (cur >= max_bytes) break;
                            size_t cp = std::min<size_t>(me.length, max_bytes - cur);
                            mem_.Read(me.addr, dst + cur, cp);
                            cur += cp;
                        }
                    }
                }
                mem_.Write(bufs.back().addr, &resp, std::min<size_t>(sizeof(resp), bufs.back().len));
                break;
            }
            case VIRTIO_GPU_CMD_RESOURCE_FLUSH: {
                if (req_buf.size() >= sizeof(VgpuCtrlHdr) + 20) {
                    uint32_t rid = 0;
                    std::memcpy(&rid, req_buf.data() + sizeof(VgpuCtrlHdr) + 16, 4);
                    auto it = st.resources.find(rid);
                    if (it != st.resources.end()) {
                        fb_.UpdateFull(it->second.pixels.data(), it->second.width, it->second.height);
                    }
                }
                mem_.Write(bufs.back().addr, &resp, std::min<size_t>(sizeof(resp), bufs.back().len));
                break;
            }
            case VIRTIO_GPU_CMD_GET_CAPSET_INFO: {
                struct { VgpuCtrlHdr h; uint32_t id, ver, size, pad; } ci{};
                ci.h = { VIRTIO_GPU_RESP_OK_CAPSET_INFO, 0, hdr.fence_id, 0, 0 };
                ci.id = 1; ci.ver = 2; ci.size = 512; // VirGL v2 capset
                mem_.Write(bufs.back().addr, &ci, std::min<size_t>(sizeof(ci), bufs.back().len));
                written = sizeof(ci);
                break;
            }
            case VIRTIO_GPU_CMD_GET_CAPSET: {
                std::vector<uint8_t> cap(sizeof(VgpuCtrlHdr) + 512, 0);
                VgpuCtrlHdr ch{ VIRTIO_GPU_RESP_OK_CAPSET, 0, hdr.fence_id, 0, 0 };
                std::memcpy(cap.data(), &ch, sizeof(ch));
                mem_.Write(bufs.back().addr, cap.data(), std::min<size_t>(cap.size(), bufs.back().len));
                written = (uint32_t)cap.size();
                break;
            }
            case VIRTIO_GPU_CMD_CTX_CREATE:
                st.contexts[hdr.ctx_id] = "virgl-ctx";
                mem_.Write(bufs.back().addr, &resp, std::min<size_t>(sizeof(resp), bufs.back().len));
                break;
            case VIRTIO_GPU_CMD_CTX_DESTROY:
                st.contexts.erase(hdr.ctx_id);
                mem_.Write(bufs.back().addr, &resp, std::min<size_t>(sizeof(resp), bufs.back().len));
                break;
            case VIRTIO_GPU_CMD_SUBMIT_3D:
            case VIRTIO_GPU_CMD_TRANSFER_TO_HOST_3D:
            case VIRTIO_GPU_CMD_TRANSFER_FROM_HOST_3D:
            case VIRTIO_GPU_CMD_CTX_ATTACH_RESOURCE:
            case VIRTIO_GPU_CMD_CTX_DETACH_RESOURCE:
            default:
                mem_.Write(bufs.back().addr, &resp, std::min<size_t>(sizeof(resp), bufs.back().len));
                break;
        }

        PushUsed(qidx, head, written);
        did_work = true;
    }
    if (did_work) RaiseInterrupt();
}

} // namespace noware::vmm
