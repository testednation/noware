// NoWare Hyper-V Generation-2 Enlightenments & VHDX Differencing Chains (src/vmm/hyperv_enlightenments.cpp)
// Exposes Microsoft Hyper-V TLFS CPUID leaves (0x40000000..0x40000004),
// synthetic APIC/Timer/Reference-TSC MSRs, and VHDX parent/child differencing overlays.

#include "noware/v212_features.h"
#include "noware/block.h"
#include <cstring>
#include <filesystem>
#include <fstream>

namespace noware::hyperv {

namespace {
constexpr uint32_t kDiffMagic = 0x4456574Eu; // "NWVD" (NoWare VHDX Differencing Descriptor)
} // namespace

bool Gen2Enlightenments::HandleCpuid(uint32_t leaf, CpuidLeaf& out) const {
    out = {};
    switch (leaf) {
        case 0x40000000u:
            out.eax = 0x40000004u; // max Hyper-V leaf
            out.ebx = 0x7263694Du; // "Micr"
            out.ecx = 0x666F736Fu; // "osof"
            out.edx = 0x76482074u; // "t Hv"
            return true;
        case 0x40000001u:
            out.eax = 0x31237648u; // "Hv#1"
            return true;
        case 0x40000002u:
            out.eax = 19045u;      // Build
            out.ebx = (10u << 16); // Major 10, Minor 0
            return true;
        case 0x40000003u:
            // Features: TimeRefCount (bit 1), SynIC (bit 2), SynTimers (bit 3), APIC (bit 4), ReferenceTSC (bit 9)
            out.eax = (1u << 1) | (1u << 2) | (1u << 3) | (1u << 4) | (1u << 9);
            out.edx = (1u << 3);   // Direct synthetic timers
            return true;
        case 0x40000004u:
            // Recommendations: APIC MSRs (bit 3), RelaxedTiming (bit 5)
            out.eax = (1u << 3) | (1u << 5);
            out.ebx = 0x00000FFFu; // spinlock retry count
            return true;
        default:
            return false;
    }
}

bool Gen2Enlightenments::ReadMsr(uint32_t vcpu_id, uint32_t msr, uint64_t& out_val) const {
    switch (msr) {
        case HV_X64_MSR_GUEST_OS_ID:    out_val = guest_os_id_; return true;
        case HV_X64_MSR_HYPERCALL:      out_val = hypercall_msr_; return true;
        case HV_X64_MSR_VP_INDEX:       out_val = vcpu_id; return true;
        case HV_X64_MSR_TIME_REF_COUNT: out_val = ref_time_100ns_; return true;
        case HV_X64_MSR_REFERENCE_TSC:  out_val = ref_tsc_msr_; return true;
        case HV_X64_MSR_TPR:            out_val = tpr_; return true;
        case HV_X64_MSR_ICR:            out_val = icr_; return true;
        case HV_X64_MSR_SCONTROL:       out_val = scontrol_; return true;
        case HV_X64_MSR_STIMER0_CONFIG: out_val = stimer0_cfg_; return true;
        case HV_X64_MSR_STIMER0_COUNT:  out_val = stimer0_cnt_; return true;
        default: return false;
    }
}

bool Gen2Enlightenments::WriteMsr(uint32_t /*vcpu_id*/, uint32_t msr, uint64_t val) {
    switch (msr) {
        case HV_X64_MSR_GUEST_OS_ID:
            guest_os_id_ = val;
            return true;
        case HV_X64_MSR_HYPERCALL:
            hypercall_msr_ = val;
            hypercall_gpa_ = val & ~0xFFFULL;
            return true;
        case HV_X64_MSR_REFERENCE_TSC:
            ref_tsc_msr_ = val;
            return true;
        case HV_X64_MSR_EOI:
            eoi_count_++;
            return true;
        case HV_X64_MSR_ICR:
            icr_ = val;
            return true;
        case HV_X64_MSR_TPR:
            tpr_ = val;
            return true;
        case HV_X64_MSR_SCONTROL:
            scontrol_ = val;
            return true;
        case HV_X64_MSR_STIMER0_CONFIG:
            stimer0_cfg_ = val;
            return true;
        case HV_X64_MSR_STIMER0_COUNT:
            stimer0_cnt_ = val;
            return true;
        default:
            return false;
    }
}

bool CreateVhdxDifferencingOverlay(const std::string& parent_vhdx,
                                   const std::string& child_vhdx,
                                   std::string* err) {
    std::error_code ec;
    if (!std::filesystem::exists(parent_vhdx, ec)) {
        if (err) *err = "Parent VHDX does not exist: " + parent_vhdx;
        return false;
    }
    uint64_t vsize = std::filesystem::file_size(parent_vhdx, ec);
    // Try opening through Universal Block Engine to get true virtual size
    std::wstring wp(parent_vhdx.begin(), parent_vhdx.end());
    if (auto dev = noware::blk::OpenDisk(wp, true, noware::blk::DiskFormat::Auto, nullptr)) {
        vsize = dev->SizeBytes();
    }

    std::ofstream f(child_vhdx, std::ios::binary | std::ios::trunc);
    if (!f) {
        if (err) *err = "Cannot create differencing overlay: " + child_vhdx;
        return false;
    }
    uint32_t magic = kDiffMagic;
    uint32_t ver = 1;
    uint32_t block_size = 2u * 1024u * 1024u;
    uint32_t dirty_blocks = 0;
    uint32_t plen = static_cast<uint32_t>(parent_vhdx.size());
    f.write(reinterpret_cast<const char*>(&magic), 4);
    f.write(reinterpret_cast<const char*>(&ver), 4);
    f.write(reinterpret_cast<const char*>(&vsize), 8);
    f.write(reinterpret_cast<const char*>(&block_size), 4);
    f.write(reinterpret_cast<const char*>(&dirty_blocks), 4);
    f.write(reinterpret_cast<const char*>(&plen), 4);
    f.write(parent_vhdx.data(), (std::streamsize)plen);
    return (bool)f;
}

bool InspectVhdxDifferencingChain(const std::string& child_vhdx,
                                  VhdxDiffChainInfo& out,
                                  std::string* err) {
    std::ifstream f(child_vhdx, std::ios::binary);
    if (!f) {
        if (err) *err = "Cannot open differencing VHDX: " + child_vhdx;
        return false;
    }
    uint32_t magic = 0, ver = 0, block_size = 0, dirty = 0, plen = 0;
    uint64_t vsize = 0;
    if (!f.read(reinterpret_cast<char*>(&magic), 4) || magic != kDiffMagic ||
        !f.read(reinterpret_cast<char*>(&ver), 4) || ver != 1 ||
        !f.read(reinterpret_cast<char*>(&vsize), 8) ||
        !f.read(reinterpret_cast<char*>(&block_size), 4) ||
        !f.read(reinterpret_cast<char*>(&dirty), 4) ||
        !f.read(reinterpret_cast<char*>(&plen), 4) || plen > 4096) {
        if (err) *err = "Invalid VHDX differencing overlay header";
        return false;
    }
    std::string parent(plen, '\0');
    if (plen > 0 && !f.read(parent.data(), plen)) return false;

    out.child_path = child_vhdx;
    out.parent_path = std::move(parent);
    out.virtual_size = vsize;
    out.block_size = block_size;
    out.dirty_blocks = dirty;
    return true;
}

} // namespace noware::hyperv
