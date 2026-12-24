#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "noware/accelerator.h"
#include <cstring>

#if defined(_WIN64)
#include <WinHvPlatform.h>
#endif

namespace noware::accel {

#if !defined(_WIN64)
bool IsWhpxAvailable() { return false; }
std::unique_ptr<IVmAccel> CreateWhpxAccelerator(std::string* err) {
    if (err) *err = "WHPX requires 64-bit Windows (use Ring-0 NoWareHV on x86)";
    return nullptr;
}
#else

namespace {

struct WhpxApi {
    HMODULE dll = nullptr;
    decltype(&WHvGetCapability) GetCapability = nullptr;
    decltype(&WHvCreatePartition) CreatePartition = nullptr;
    decltype(&WHvDeletePartition) DeletePartition = nullptr;
    decltype(&WHvSetPartitionProperty) SetPartitionProperty = nullptr;
    decltype(&WHvSetupPartition) SetupPartition = nullptr;
    decltype(&WHvMapGpaRange) MapGpaRange = nullptr;
    decltype(&WHvUnmapGpaRange) UnmapGpaRange = nullptr;
    decltype(&WHvCreateVirtualProcessor) CreateVirtualProcessor = nullptr;
    decltype(&WHvDeleteVirtualProcessor) DeleteVirtualProcessor = nullptr;
    decltype(&WHvRunVirtualProcessor) RunVirtualProcessor = nullptr;
    decltype(&WHvCancelRunVirtualProcessor) CancelRunVirtualProcessor = nullptr;
    decltype(&WHvGetVirtualProcessorRegisters) GetVirtualProcessorRegisters = nullptr;
    decltype(&WHvSetVirtualProcessorRegisters) SetVirtualProcessorRegisters = nullptr;

    bool Load() {
        if (dll) return true;
        dll = LoadLibraryW(L"WinHvPlatform.dll");
        if (!dll) return false;
        GetCapability = (decltype(GetCapability))GetProcAddress(dll, "WHvGetCapability");
        CreatePartition = (decltype(CreatePartition))GetProcAddress(dll, "WHvCreatePartition");
        DeletePartition = (decltype(DeletePartition))GetProcAddress(dll, "WHvDeletePartition");
        SetPartitionProperty = (decltype(SetPartitionProperty))GetProcAddress(dll, "WHvSetPartitionProperty");
        SetupPartition = (decltype(SetupPartition))GetProcAddress(dll, "WHvSetupPartition");
        MapGpaRange = (decltype(MapGpaRange))GetProcAddress(dll, "WHvMapGpaRange");
        UnmapGpaRange = (decltype(UnmapGpaRange))GetProcAddress(dll, "WHvUnmapGpaRange");
        CreateVirtualProcessor = (decltype(CreateVirtualProcessor))GetProcAddress(dll, "WHvCreateVirtualProcessor");
        DeleteVirtualProcessor = (decltype(DeleteVirtualProcessor))GetProcAddress(dll, "WHvDeleteVirtualProcessor");
        RunVirtualProcessor = (decltype(RunVirtualProcessor))GetProcAddress(dll, "WHvRunVirtualProcessor");
        CancelRunVirtualProcessor = (decltype(CancelRunVirtualProcessor))GetProcAddress(dll, "WHvCancelRunVirtualProcessor");
        GetVirtualProcessorRegisters = (decltype(GetVirtualProcessorRegisters))GetProcAddress(dll, "WHvGetVirtualProcessorRegisters");
        SetVirtualProcessorRegisters = (decltype(SetVirtualProcessorRegisters))GetProcAddress(dll, "WHvSetVirtualProcessorRegisters");
        return GetCapability && CreatePartition && SetupPartition && RunVirtualProcessor;
    }
};

WhpxApi g_whpx;

WHV_X64_SEGMENT_REGISTER ToWhvSeg(const nw_segment& s) {
    WHV_X64_SEGMENT_REGISTER r{};
    r.Base = s.base;
    r.Limit = s.limit;
    r.Selector = s.selector;
    r.SegmentType = s.type;
    r.NonSystemSegment = s.s;
    r.DescriptorPrivilegeLevel = s.dpl;
    r.Present = s.present;
    r.Available = s.avl;
    r.Long = s.l;
    r.Default = s.db;
    r.Granularity = s.g;
    return r;
}

nw_segment FromWhvSeg(const WHV_X64_SEGMENT_REGISTER& r) {
    nw_segment s{};
    s.base = r.Base;
    s.limit = r.Limit;
    s.selector = r.Selector;
    s.type = (nw_u8)r.SegmentType;
    s.s = (nw_u8)r.NonSystemSegment;
    s.dpl = (nw_u8)r.DescriptorPrivilegeLevel;
    s.present = (nw_u8)r.Present;
    s.avl = (nw_u8)r.Available;
    s.l = (nw_u8)r.Long;
    s.db = (nw_u8)r.Default;
    s.g = (nw_u8)r.Granularity;
    s.unusable = r.Present ? 0 : 1;
    return s;
}

class WhpxVcpu final : public IVcpu {
public:
    WhpxVcpu(WHV_PARTITION_HANDLE part, uint32_t id) : part_(part), id_(id) {}
    ~WhpxVcpu() override {
        g_whpx.DeleteVirtualProcessor(part_, id_);
    }

    uint32_t Id() const override { return id_; }

    bool GetRegs(nw_regs& regs, std::string* err) override {
        static const WHV_REGISTER_NAME names[18] = {
            WHvX64RegisterRax, WHvX64RegisterRbx, WHvX64RegisterRcx, WHvX64RegisterRdx,
            WHvX64RegisterRsi, WHvX64RegisterRdi, WHvX64RegisterRsp, WHvX64RegisterRbp,
            WHvX64RegisterR8,  WHvX64RegisterR9,  WHvX64RegisterR10, WHvX64RegisterR11,
            WHvX64RegisterR12, WHvX64RegisterR13, WHvX64RegisterR14, WHvX64RegisterR15,
            WHvX64RegisterRip, WHvX64RegisterRflags
        };
        WHV_REGISTER_VALUE vals[18]{};
        HRESULT hr = g_whpx.GetVirtualProcessorRegisters(part_, id_, names, 18, vals);
        if (FAILED(hr)) {
            if (err) *err = "WHvGetVirtualProcessorRegisters failed";
            return false;
        }
        regs.rax = vals[0].Reg64; regs.rbx = vals[1].Reg64; regs.rcx = vals[2].Reg64; regs.rdx = vals[3].Reg64;
        regs.rsi = vals[4].Reg64; regs.rdi = vals[5].Reg64; regs.rsp = vals[6].Reg64; regs.rbp = vals[7].Reg64;
        regs.r8  = vals[8].Reg64; regs.r9  = vals[9].Reg64; regs.r10 = vals[10].Reg64; regs.r11 = vals[11].Reg64;
        regs.r12 = vals[12].Reg64; regs.r13 = vals[13].Reg64; regs.r14 = vals[14].Reg64; regs.r15 = vals[15].Reg64;
        regs.rip = vals[16].Reg64; regs.rflags = vals[17].Reg64;
        return true;
    }

    bool SetRegs(const nw_regs& regs, std::string* err) override {
        static const WHV_REGISTER_NAME names[18] = {
            WHvX64RegisterRax, WHvX64RegisterRbx, WHvX64RegisterRcx, WHvX64RegisterRdx,
            WHvX64RegisterRsi, WHvX64RegisterRdi, WHvX64RegisterRsp, WHvX64RegisterRbp,
            WHvX64RegisterR8,  WHvX64RegisterR9,  WHvX64RegisterR10, WHvX64RegisterR11,
            WHvX64RegisterR12, WHvX64RegisterR13, WHvX64RegisterR14, WHvX64RegisterR15,
            WHvX64RegisterRip, WHvX64RegisterRflags
        };
        WHV_REGISTER_VALUE vals[18]{};
        vals[0].Reg64 = regs.rax; vals[1].Reg64 = regs.rbx; vals[2].Reg64 = regs.rcx; vals[3].Reg64 = regs.rdx;
        vals[4].Reg64 = regs.rsi; vals[5].Reg64 = regs.rdi; vals[6].Reg64 = regs.rsp; vals[7].Reg64 = regs.rbp;
        vals[8].Reg64 = regs.r8;  vals[9].Reg64 = regs.r9;  vals[10].Reg64 = regs.r10; vals[11].Reg64 = regs.r11;
        vals[12].Reg64 = regs.r12; vals[13].Reg64 = regs.r13; vals[14].Reg64 = regs.r14; vals[15].Reg64 = regs.r15;
        vals[16].Reg64 = regs.rip; vals[17].Reg64 = regs.rflags | 2ULL;
        HRESULT hr = g_whpx.SetVirtualProcessorRegisters(part_, id_, names, 18, vals);
        if (FAILED(hr)) {
            if (err) *err = "WHvSetVirtualProcessorRegisters failed";
            return false;
        }
        return true;
    }

    bool GetSregs(nw_sregs& sr, std::string* err) override {
        static const WHV_REGISTER_NAME names[16] = {
            WHvX64RegisterCs, WHvX64RegisterDs, WHvX64RegisterEs, WHvX64RegisterFs,
            WHvX64RegisterGs, WHvX64RegisterSs, WHvX64RegisterTr, WHvX64RegisterLdtr,
            WHvX64RegisterGdtr, WHvX64RegisterIdtr,
            WHvX64RegisterCr0, WHvX64RegisterCr2, WHvX64RegisterCr3, WHvX64RegisterCr4,
            WHvX64RegisterCr8, WHvX64RegisterEfer
        };
        WHV_REGISTER_VALUE v[16]{};
        if (FAILED(g_whpx.GetVirtualProcessorRegisters(part_, id_, names, 16, v))) {
            if (err) *err = "WHvGetSregs failed";
            return false;
        }
        sr.cs = FromWhvSeg(v[0].Segment); sr.ds = FromWhvSeg(v[1].Segment);
        sr.es = FromWhvSeg(v[2].Segment); sr.fs = FromWhvSeg(v[3].Segment);
        sr.gs = FromWhvSeg(v[4].Segment); sr.ss = FromWhvSeg(v[5].Segment);
        sr.tr = FromWhvSeg(v[6].Segment); sr.ldt = FromWhvSeg(v[7].Segment);
        sr.gdt.base = v[8].Table.Base; sr.gdt.limit = v[8].Table.Limit;
        sr.idt.base = v[9].Table.Base; sr.idt.limit = v[9].Table.Limit;
        sr.cr0 = v[10].Reg64; sr.cr2 = v[11].Reg64; sr.cr3 = v[12].Reg64;
        sr.cr4 = v[13].Reg64; sr.cr8 = v[14].Reg64; sr.efer = v[15].Reg64;
        return true;
    }

    bool SetSregs(const nw_sregs& sr, std::string* err) override {
        static const WHV_REGISTER_NAME names[16] = {
            WHvX64RegisterCs, WHvX64RegisterDs, WHvX64RegisterEs, WHvX64RegisterFs,
            WHvX64RegisterGs, WHvX64RegisterSs, WHvX64RegisterTr, WHvX64RegisterLdtr,
            WHvX64RegisterGdtr, WHvX64RegisterIdtr,
            WHvX64RegisterCr0, WHvX64RegisterCr2, WHvX64RegisterCr3, WHvX64RegisterCr4,
            WHvX64RegisterCr8, WHvX64RegisterEfer
        };
        WHV_REGISTER_VALUE v[16]{};
        v[0].Segment = ToWhvSeg(sr.cs); v[1].Segment = ToWhvSeg(sr.ds);
        v[2].Segment = ToWhvSeg(sr.es); v[3].Segment = ToWhvSeg(sr.fs);
        v[4].Segment = ToWhvSeg(sr.gs); v[5].Segment = ToWhvSeg(sr.ss);
        v[6].Segment = ToWhvSeg(sr.tr); v[7].Segment = ToWhvSeg(sr.ldt);
        v[8].Table.Base = sr.gdt.base; v[8].Table.Limit = sr.gdt.limit;
        v[9].Table.Base = sr.idt.base; v[9].Table.Limit = sr.idt.limit;
        v[10].Reg64 = sr.cr0; v[11].Reg64 = sr.cr2; v[12].Reg64 = sr.cr3;
        v[13].Reg64 = sr.cr4; v[14].Reg64 = sr.cr8; v[15].Reg64 = sr.efer;
        if (FAILED(g_whpx.SetVirtualProcessorRegisters(part_, id_, names, 16, v))) {
            if (err) *err = "WHvSetSregs failed";
            return false;
        }
        return true;
    }

    bool Run(nw_run_vcpu& run, std::string* err) override {
        WHV_RUN_VP_EXIT_CONTEXT ctx{};
        HRESULT hr = g_whpx.RunVirtualProcessor(part_, id_, &ctx, sizeof(ctx));
        if (FAILED(hr)) {
            if (err) *err = "WHvRunVirtualProcessor failed";
            return false;
        }
        run.rip = ctx.VpContext.Rip;
        run.instruction_length = ctx.VpContext.InstructionLength;
        run.hw_exit_reason = (nw_u32)ctx.ExitReason;

        switch (ctx.ExitReason) {
            case WHvRunVpExitReasonX64IoPortAccess: {
                run.exit_reason = NW_EXIT_IO;
                run.u.io.direction = ctx.IoPortAccess.AccessInfo.IsWrite ? 1 : 0;
                run.u.io.size = (nw_u8)ctx.IoPortAccess.AccessInfo.AccessSize;
                run.u.io.port = ctx.IoPortAccess.PortNumber;
                run.u.io.data = ctx.IoPortAccess.Rax;
                run.u.io.is_string = ctx.IoPortAccess.AccessInfo.StringOp ? 1 : 0;
                run.u.io.is_rep = ctx.IoPortAccess.AccessInfo.RepPrefix ? 1 : 0;
                run.u.io.count = run.u.io.is_rep ? (nw_u32)ctx.IoPortAccess.Rcx : 1;
                // Advance RIP past I/O instruction
                WHV_REGISTER_NAME rname = WHvX64RegisterRip;
                WHV_REGISTER_VALUE rval{};
                rval.Reg64 = ctx.VpContext.Rip + ctx.VpContext.InstructionLength;
                g_whpx.SetVirtualProcessorRegisters(part_, id_, &rname, 1, &rval);
                break;
            }
            case WHvRunVpExitReasonMemoryAccess: {
                run.exit_reason = NW_EXIT_MMIO;
                run.u.mmio.phys_addr = ctx.MemoryAccess.Gpa;
                run.u.mmio.is_write = (ctx.MemoryAccess.AccessInfo.AccessType == WHvMemoryAccessWrite) ? 1 : 0;
                std::memcpy(run.instruction_bytes, ctx.MemoryAccess.InstructionBytes,
                            sizeof(run.instruction_bytes) < ctx.MemoryAccess.InstructionByteCount
                                ? sizeof(run.instruction_bytes) : ctx.MemoryAccess.InstructionByteCount);
                break;
            }
            case WHvRunVpExitReasonX64Halt:
                run.exit_reason = NW_EXIT_HLT;
                break;
            case WHvRunVpExitReasonCanceled:
                run.exit_reason = NW_EXIT_CANCELLED;
                break;
            default:
                run.exit_reason = NW_EXIT_UNKNOWN;
                break;
        }
        return true;
    }

    bool InjectIrq(const nw_irq_inject& irq, std::string* err) override {
        WHV_REGISTER_NAME name = WHvRegisterPendingInterruption;
        WHV_REGISTER_VALUE val{};
        val.PendingInterruption.InterruptionPending = 1;
        val.PendingInterruption.InterruptionType = WHvX64PendingInterrupt;
        val.PendingInterruption.InterruptionVector = (UINT16)irq.vector;
        if (FAILED(g_whpx.SetVirtualProcessorRegisters(part_, id_, &name, 1, &val))) {
            if (err) *err = "WHv InjectIrq failed";
            return false;
        }
        return true;
    }

    void CancelRun() override {
        g_whpx.CancelRunVirtualProcessor(part_, id_, 0);
    }

private:
    WHV_PARTITION_HANDLE part_ = nullptr;
    uint32_t id_ = 0;
};

class WhpxVm final : public IVmAccel {
public:
    ~WhpxVm() override {
        if (part_) g_whpx.DeletePartition(part_);
    }

    bool Init(std::string* err) {
        if (!IsWhpxAvailable()) {
            if (err) *err = "WHPX not available (Hyper-V is disabled)";
            return false;
        }
        if (FAILED(g_whpx.CreatePartition(&part_))) {
            if (err) *err = "WHvCreatePartition failed";
            return false;
        }
        WHV_PARTITION_PROPERTY prop{};
        prop.ProcessorCount = 4;
        g_whpx.SetPartitionProperty(part_, WHvPartitionPropertyCodeProcessorCount, &prop, sizeof(prop));
        caps_.api_version = NOWARE_HV_API_VERSION;
        caps_.max_vcpus = 16;
        caps_.max_memory_slots = 32;
        caps_.capabilities = NW_CAP_VTX | NW_CAP_EPT | NW_CAP_UNRESTRICTED_GUEST | NW_CAP_NESTED_VTX;
        return true;
    }

    bool EnsureSetup(std::string* err) {
        if (setup_done_) return true;
        if (FAILED(g_whpx.SetupPartition(part_))) {
            if (err) *err = "WHvSetupPartition failed";
            return false;
        }
        setup_done_ = true;
        return true;
    }

    AccelKind Kind() const override { return AccelKind::Whpx; }
    const char* Name() const override { return "Windows Hypervisor Platform (WHPX)"; }
    nw_caps_info Caps() const override { return caps_; }

    bool SetNestedVirtualization(bool enabled, std::string* err) override {
        if (!enabled) return true;
        if (setup_done_) {
            if (err) *err = "WHPX nested virtualization must be configured before creating vCPUs";
            return false;
        }
        // WHvPartitionPropertyCodeNestedVirtualization = 0x00001012 (Win10 2004+ / Win11)
        BOOL nest = TRUE;
        HRESULT hr = g_whpx.SetPartitionProperty(
            part_, static_cast<WHV_PARTITION_PROPERTY_CODE>(0x00001012), &nest, sizeof(nest));
        if (FAILED(hr)) {
            if (err) *err = "WHPX host refused nested virtualization (needs Win10 2004+/Win11 + VT-x/SVM)";
            return false;
        }
        return true;
    }

    bool SetMemoryRegion(uint32_t, uint64_t gpa, uint64_t size, void* host_ptr, uint32_t flags, std::string* err) override {
        if (!EnsureSetup(err)) return false;
        WHV_MAP_GPA_RANGE_FLAGS f = WHvMapGpaRangeFlagRead | WHvMapGpaRangeFlagExecute;
        if ((flags & NW_MEM_READONLY) == 0) f |= WHvMapGpaRangeFlagWrite;
        if (FAILED(g_whpx.MapGpaRange(part_, host_ptr, gpa, size, f))) {
            if (err) *err = "WHvMapGpaRange failed";
            return false;
        }
        return true;
    }

    std::unique_ptr<IVcpu> CreateVcpu(uint32_t vcpu_id, std::string* err) override {
        if (!EnsureSetup(err)) return false;
        if (FAILED(g_whpx.CreateVirtualProcessor(part_, vcpu_id, 0))) {
            if (err) *err = "WHvCreateVirtualProcessor failed";
            return nullptr;
        }
        return std::make_unique<WhpxVcpu>(part_, vcpu_id);
    }

private:
    WHV_PARTITION_HANDLE part_ = nullptr;
    bool setup_done_ = false;
    nw_caps_info caps_{};
};

} // namespace

bool IsWhpxAvailable() {
    if (!g_whpx.Load()) return false;
    WHV_CAPABILITY cap{};
    UINT32 written = 0;
    HRESULT hr = g_whpx.GetCapability(WHvCapabilityCodeHypervisorPresent, &cap, sizeof(cap), &written);
    return SUCCEEDED(hr) && cap.HypervisorPresent != FALSE;
}

std::unique_ptr<IVmAccel> CreateWhpxAccelerator(std::string* err) {
    auto vm = std::make_unique<WhpxVm>();
    if (!vm->Init(err)) return nullptr;
    return vm;
}

#endif // _WIN64

} // namespace noware::accel
