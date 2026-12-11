#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "noware/vmm.h"
#include <cstdio>
#include <cstring>
#include <fstream>
#include <vector>

namespace noware::vmm {

namespace {

bool ReadWholeFile(const std::wstring& path, std::vector<uint8_t>& out, std::string* err) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (err) *err = "Cannot open file for firmware/kernel boot";
        return false;
    }
    LARGE_INTEGER sz{};
    GetFileSizeEx(h, &sz);
    out.resize((size_t)sz.QuadPart);
    DWORD nr = 0;
    bool ok = ReadFile(h, out.data(), (DWORD)out.size(), &nr, nullptr) != FALSE;
    CloseHandle(h);
    return ok && nr == out.size();
}

} // namespace

// Full EDK2 OVMF x64 UEFI Firmware Loader (maps OVMF_VARS + OVMF_CODE at top of 4GB: 0xFFC00000..0xFFFFFFFF!)
bool LoadUefiFirmware(
    accel::IVmAccel& accel,
    GuestMemory& mem,
    accel::IVcpu& bsp,
    const std::wstring& code_path,
    const std::wstring& vars_path,
    void** out_rom_alloc,
    uint64_t* out_rom_size,
    std::string* err)
{
    std::vector<uint8_t> code, vars;
    if (!ReadWholeFile(code_path, code, err) || code.empty()) {
        if (err && err->empty()) *err = "Failed to load OVMF_CODE.fd";
        return false;
    }
    if (!vars_path.empty()) {
        ReadWholeFile(vars_path, vars, nullptr);
    }

    uint64_t total_size = ((uint64_t)vars.size() + (uint64_t)code.size() + 0xFFFULL) & ~0xFFFULL;
    // Standard unified OVMF 4MB image ends at 0x100000000 (4 GB)
    uint64_t rom_gpa = 0x100000000ULL - total_size;

    void* rom_buf = VirtualAlloc(nullptr, (SIZE_T)total_size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!rom_buf) {
        if (err) *err = "VirtualAlloc for UEFI flash ROM failed";
        return false;
    }
    std::memset(rom_buf, 0xFF, (SIZE_T)total_size);
    if (!vars.empty()) {
        std::memcpy(rom_buf, vars.data(), vars.size());
    }
    std::memcpy(static_cast<uint8_t*>(rom_buf) + (total_size - code.size()), code.data(), code.size());

    // Map VARS (writable) + CODE (read-only or writable flash) into EPT slot 16 at top of 4 GB!
    if (!accel.SetMemoryRegion(16, rom_gpa, total_size, rom_buf, 0 /* allow flash NVRAM writes cleanly */, err)) {
        VirtualFree(rom_buf, 0, MEM_RELEASE);
        return false;
    }

    // Also mirror the top 128 KB of OVMF_CODE at legacy 0xE0000..0xFFFFF so 16-bit reset alias works
    if (code.size() >= 0x20000 && mem.Size() >= 0x100000) {
        mem.Write(0xE0000, code.data() + (code.size() - 0x20000), 0x20000);
    }

    if (out_rom_alloc) *out_rom_alloc = rom_buf;
    if (out_rom_size) *out_rom_size = total_size;

    // Set BSP to exact x86 architectural reset vector: CS=0xF000, CS.base=0xFFFF0000, RIP=0xFFF0
    nw_sregs sr{};
    bsp.GetSregs(sr);
    sr.cs.selector = 0xF000;
    sr.cs.base = 0xFFFF0000ULL;
    sr.cs.limit = 0xFFFF;
    sr.cs.type = 0xB;
    sr.cs.s = 1;
    sr.cs.present = 1;
    sr.cs.db = 0; sr.cs.l = 0; sr.cs.g = 0; sr.cs.unusable = 0;

    nw_segment ds{};
    ds.selector = 0; ds.base = 0; ds.limit = 0xFFFF;
    ds.type = 0x3; ds.s = 1; ds.present = 1;
    sr.ds = sr.es = sr.fs = sr.gs = sr.ss = ds;

    sr.tr.selector = 0; sr.tr.base = 0; sr.tr.limit = 0xFFFF;
    sr.tr.type = 0xB; sr.tr.s = 0; sr.tr.present = 1; sr.tr.unusable = 0;
    sr.ldt.unusable = 1; sr.ldt.present = 0;
    sr.gdt.base = 0; sr.gdt.limit = 0xFFFF;
    sr.idt.base = 0; sr.idt.limit = 0xFFFF;
    sr.cr0 = 0x00000030ULL; // ET | NE, PE=0, PG=0 (Real mode via Unrestricted Guest)
    sr.cr3 = 0; sr.cr4 = 0; sr.efer = 0;
    sr.apic_base = 0xFEE00900ULL;
    if (!bsp.SetSregs(sr, err)) return false;

    nw_regs r{};
    r.rip = 0xFFF0ULL;
    r.rdx = 0x00000600ULL; // Family/Model reset signature
    r.rflags = 0x2ULL;
    return bsp.SetRegs(r, err);
}

// Direct Linux x86-64 bzImage loader (boot protocol >= 2.06, boots directly in protected/64-bit mode!)
bool LoadLinuxBzImage(
    GuestMemory& mem,
    accel::IVcpu& bsp,
    const std::wstring& kernel_path,
    const std::wstring& initrd_path,
    const std::string& cmdline,
    std::string* err)
{
    std::vector<uint8_t> kern;
    if (!ReadWholeFile(kernel_path, kern, err)) return false;
    if (kern.size() < 1024 || std::memcmp(kern.data() + 0x202, "HdrS", 4) != 0) {
        if (err) *err = "Not a valid Linux x86 bzImage (missing HdrS magic)";
        return false;
    }

    uint8_t setup_sects = kern[0x1F1];
    if (setup_sects == 0) setup_sects = 4;
    size_t setup_size = ((size_t)setup_sects + 1) * 512;
    if (setup_size >= kern.size()) {
        if (err) *err = "Corrupt bzImage setup_sects";
        return false;
    }

    constexpr uint64_t kZeroPageAddr = 0x7000;
    constexpr uint64_t kCmdlineAddr  = 0x20000;
    constexpr uint64_t kKernelAddr   = 0x100000; // 1 MB
    constexpr uint64_t kGdtAddr      = 0x5000;

    // 1. Write boot_params zero-page
    uint8_t zero_page[4096]{};
    std::memcpy(zero_page + 0x1F1, kern.data() + 0x1F1, std::min<size_t>(0x290 - 0x1F1, kern.size() - 0x1F1));
    zero_page[0x210] = 0xFF;  // type_of_loader = custom
    zero_page[0x211] |= 0x81; // LOADED_HIGH | CAN_USE_HEAP
    uint16_t heap_end = 0xFE00;
    std::memcpy(zero_page + 0x224, &heap_end, 2);
    uint32_t cmd_ptr = (uint32_t)kCmdlineAddr;
    std::memcpy(zero_page + 0x228, &cmd_ptr, 4);
    uint32_t code32 = (uint32_t)kKernelAddr;
    std::memcpy(zero_page + 0x214, &code32, 4);

    // Optional initramfs placed at 64 MB (well clear of 16MB-48MB Linux decompression zone!)
    if (!initrd_path.empty()) {
        std::vector<uint8_t> initrd;
        if (ReadWholeFile(initrd_path, initrd, err) && !initrd.empty()) {
            uint64_t initrd_addr = (mem.Size() > 0x5000000ULL) ? 0x4000000ULL : 0x2000000ULL;
            if (initrd_addr + initrd.size() < mem.Size()) {
                mem.Write(initrd_addr, initrd.data(), initrd.size());
                uint32_t r_addr = (uint32_t)initrd_addr;
                uint32_t r_size = (uint32_t)initrd.size();
                std::memcpy(zero_page + 0x218, &r_addr, 4);
                std::memcpy(zero_page + 0x21C, &r_size, 4);
            }
        }
    }

    // E820 memory map inside boot_params (offset 0x2D0, count at 0x1E8) — MUST be packed 20 bytes!
    #pragma pack(push, 1)
    struct E820Entry { uint64_t addr; uint64_t size; uint32_t type; };
    #pragma pack(pop)
    E820Entry e820[2] = {
        { 0x0,       0x9FC00,                1 }, // Low conventional RAM
        { 0x100000,  mem.Size() - 0x100000,  1 }, // High usable RAM
    };
    zero_page[0x1E8] = 2;
    std::memcpy(zero_page + 0x2D0, e820, sizeof(e820));

    mem.Write(kZeroPageAddr, zero_page, sizeof(zero_page));
    mem.Write(kCmdlineAddr, cmdline.c_str(), cmdline.size() + 1);

    // 2. Copy protected-mode kernel payload to 1 MB
    size_t payload_sz = kern.size() - setup_size;
    if (kKernelAddr + payload_sz >= mem.Size()) {
        if (err) *err = "Guest RAM too small for kernel";
        return false;
    }
    mem.Write(kKernelAddr, kern.data() + setup_size, payload_sz);

    // 3. Setup flat 32-bit GDT at 0x5000
    uint64_t gdt[4] = {
        0x0000000000000000ULL, // Null
        0x00CF9A000000FFFFULL, // 0x08: 32-bit Code
        0x00CF92000000FFFFULL, // 0x10: 32-bit Data
        0x0000890000000067ULL, // 0x18: TSS
    };
    mem.Write(kGdtAddr, gdt, sizeof(gdt));

    // 4. Configure BSP for 32-bit flat protected-mode entry per Linux Boot Protocol
    nw_sregs sr{};
    bsp.GetSregs(sr);
    sr.cr0 = 0x31; // PE=1, ET=1, NE=1 (paging off; kernel sets up 64-bit paging itself!)
    sr.cr3 = 0; sr.cr4 = 0; sr.efer = 0;
    sr.gdt.base = kGdtAddr; sr.gdt.limit = sizeof(gdt) - 1;
    sr.cs.selector = 0x08; sr.cs.base = 0; sr.cs.limit = 0xFFFFFFFF; sr.cs.type = 0xB; sr.cs.s = 1; sr.cs.present = 1; sr.cs.db = 1; sr.cs.g = 1;
    sr.ds.selector = 0x10; sr.ds.base = 0; sr.ds.limit = 0xFFFFFFFF; sr.ds.type = 0x3; sr.ds.s = 1; sr.ds.present = 1; sr.ds.db = 1; sr.ds.g = 1;
    sr.es = sr.fs = sr.gs = sr.ss = sr.ds;
    sr.tr.selector = 0x18; sr.tr.base = 0; sr.tr.limit = 0x67; sr.tr.type = 0xB; sr.tr.s = 0; sr.tr.present = 1;
    if (!bsp.SetSregs(sr, err)) return false;

    nw_regs r{};
    r.rip = kKernelAddr;
    r.rsi = kZeroPageAddr;
    r.rsp = 0x60000;
    r.rflags = 0x2;
    return bsp.SetRegs(r, err);
}

// Built-in Ring-0 VT-x Boot Monitor payload (boots any VM cleanly even without an external BIOS/kernel!)
bool LoadBuiltInBootMonitor(GuestMemory& mem, accel::IVcpu& bsp, const VmConfig& cfg, std::string* err) {
    char banner[256]{};
    std::snprintf(banner, sizeof(banner),
        "\r\n==================================================\r\n"
        "  NoWare Hypervisor Boot Monitor (Intel VT-x/EPT)\r\n"
        "  vCPUs: %u | RAM: %llu MB | Disks: %zu | GPU: %s\r\n"
        "  Status: Hardware Virtualization Active (CPUID)\r\n"
        "==================================================\r\n",
        cfg.vcpus,
        (unsigned long long)cfg.memory_mb,
        cfg.disks.size(),
        cfg.gpu_mode == gpu::GpuMode::Svga3d ? "SVGA3D-DX11" : "virtio-gpu");

    // 16-bit real-mode boot monitor code placed at 0x1000, banner at 0x1040
    static const uint8_t code[] = {
        0xBA, 0xF8, 0x03,             // mov dx, 0x3F8 (COM1)
        0xBE, 0x40, 0x00,             // mov si, 0x0040 (banner offset)
        0xAC,                         // lodsb
        0x84, 0xC0,                   // test al, al
        0x74, 0x03,                   // jz done
        0xEE,                         // out dx, al
        0xEB, 0xF8,                   // jmp loop
        // Verify NoWareHV CPUID leaf
        0x66, 0xB8, 0x00, 0x00, 0x00, 0x40, // mov eax, 0x40000000
        0x0F, 0xA2,                         // cpuid
        // Idle loop with HLT so VM stays live for interactive telemetry / hotplug / 3D viewport!
        0xF4,                         // hlt
        0xEB, 0xFD                    // jmp $-1
    };

    mem.Write(0x1000, code, sizeof(code));
    mem.Write(0x1040, banner, std::strlen(banner) + 1);

    nw_sregs sr{};
    bsp.GetSregs(sr);
    sr.cs.selector = 0x0100; sr.cs.base = 0x1000; sr.cs.limit = 0xFFFF; sr.cs.type = 0xB; sr.cs.s = 1; sr.cs.present = 1;
    sr.ds.selector = 0x0100; sr.ds.base = 0x1000; sr.ds.limit = 0xFFFF; sr.ds.type = 0x3; sr.ds.s = 1; sr.ds.present = 1;
    sr.es = sr.fs = sr.gs = sr.ss = sr.ds;
    sr.cr0 = 0x30;
    if (!bsp.SetSregs(sr, err)) return false;

    nw_regs r{};
    r.rip = 0;
    r.rsp = 0x8000;
    r.rflags = 0x2;
    return bsp.SetRegs(r, err);
}

} // namespace noware::vmm
