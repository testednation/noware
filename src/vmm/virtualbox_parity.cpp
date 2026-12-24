#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "noware/virtualbox_parity.h"
#include "noware/features.h"
#include "noware/vmware_parity.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <vector>

namespace fs = std::filesystem;

namespace noware::vbox {

namespace {

std::string WToUtf8(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring Utf8ToW(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
    return w;
}

std::wstring SanitizeId(const std::wstring& in) {
    std::wstring out;
    for (wchar_t c : in) {
        if ((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') || c == L'-' || c == L'_')
            out.push_back(c);
        else out.push_back(L'_');
    }
    return out.empty() ? L"default" : out;
}

std::string XmlEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '&') out += "&amp;";
        else if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else if (c == '"') out += "&quot;";
        else out.push_back(c);
    }
    return out;
}

std::string DeterministicUuid(const std::string& seed) {
    uint64_t h1 = 14695981039346656037ULL;
    uint64_t h2 = 0x9E3779B97F4A7C15ULL;
    for (unsigned char c : seed) {
        h1 = (h1 ^ c) * 1099511628211ULL;
        h2 = (h2 ^ (c + 0x55)) * 0xBF58476D1CE4E5B9ULL;
    }
    char buf[64]{};
    std::snprintf(buf, sizeof(buf), "{%08x-%04x-4%03x-8%03x-%012llx}",
        (uint32_t)(h1 & 0xFFFFFFFFu),
        (uint32_t)((h1 >> 32) & 0xFFFFu),
        (uint32_t)((h1 >> 48) & 0x0FFFu),
        (uint32_t)(h2 & 0x0FFFu),
        (unsigned long long)((h2 >> 12) & 0xFFFFFFFFFFFFULL));
    return buf;
}

} // namespace

// =========================================================================
// 1. Clipboard / Drag-and-Drop Mode Helpers
// =========================================================================
const char* ShareModeName(ShareMode m) {
    switch (m) {
        case ShareMode::Disabled:      return "Disabled";
        case ShareMode::HostToGuest:   return "HostToGuest";
        case ShareMode::GuestToHost:   return "GuestToHost";
        case ShareMode::Bidirectional: return "Bidirectional";
    }
    return "Bidirectional";
}

ShareMode ParseShareMode(const std::string& s) {
    std::string lo = s;
    std::transform(lo.begin(), lo.end(), lo.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    if (lo == "disabled" || lo == "off" || lo == "none") return ShareMode::Disabled;
    if (lo == "hosttoguest" || lo == "host") return ShareMode::HostToGuest;
    if (lo == "guesttohost" || lo == "guest") return ShareMode::GuestToHost;
    return ShareMode::Bidirectional;
}

// =========================================================================
// 2. VirtualBox Named Shared Folders Manager
// =========================================================================
static std::wstring SharedFolderCfgPath(const std::wstring& vm_id) {
    std::wstring dir = features::GetNoWareDataRoot() + L"\\vbox_sharedfolders";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir + L"\\" + SanitizeId(vm_id) + L".cfg";
}

std::vector<SharedFolderEntry> LoadSharedFolders(const std::wstring& vm_id) {
    std::vector<SharedFolderEntry> out;
    std::ifstream f{ fs::path(SharedFolderCfgPath(vm_id)) };
    if (!f) return out;
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> p;
        std::stringstream ss(line);
        std::string item;
        while (std::getline(ss, item, '|')) p.push_back(item);
        if (p.size() >= 4) {
            SharedFolderEntry e{};
            e.name = p[0];
            e.host_path = Utf8ToW(p[1]);
            e.auto_mount = (std::atoi(p[2].c_str()) != 0);
            e.read_only  = (std::atoi(p[3].c_str()) != 0);
            out.push_back(std::move(e));
        }
    }
    return out;
}

bool SaveSharedFolders(const std::wstring& vm_id, const std::vector<SharedFolderEntry>& folders) {
    std::ofstream f{ fs::path(SharedFolderCfgPath(vm_id)), std::ios::trunc };
    if (!f) return false;
    f << "# NoWare VirtualBox Shared Folders\n";
    for (const auto& e : folders) {
        f << e.name << "|" << WToUtf8(e.host_path) << "|"
          << (e.auto_mount ? 1 : 0) << "|" << (e.read_only ? 1 : 0) << "\n";
    }
    return true;
}

bool AddSharedFolder(const std::wstring& vm_id, const SharedFolderEntry& entry) {
    auto list = LoadSharedFolders(vm_id);
    for (auto& existing : list) {
        if (existing.name == entry.name) {
            existing = entry;
            return SaveSharedFolders(vm_id, list);
        }
    }
    list.push_back(entry);
    return SaveSharedFolders(vm_id, list);
}

bool RemoveSharedFolder(const std::wstring& vm_id, const std::string& name) {
    auto list = LoadSharedFolders(vm_id);
    auto before = list.size();
    list.erase(std::remove_if(list.begin(), list.end(),
        [&](const SharedFolderEntry& e) { return e.name == name; }), list.end());
    if (list.size() == before) return false;
    return SaveSharedFolders(vm_id, list);
}

// =========================================================================
// 3. VirtualBox Guest Properties (VBoxManage guestproperty)
// =========================================================================
static std::wstring GuestPropPath(const std::wstring& vm_id) {
    std::wstring dir = features::GetNoWareDataRoot() + L"\\vbox_guestprops";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir + L"\\" + SanitizeId(vm_id) + L".props";
}

bool SetGuestProperty(const std::wstring& vm_id, const std::string& key, const std::string& value) {
    auto list = EnumerateGuestProperties(vm_id);
    bool updated = false;
    for (auto& kv : list) {
        if (kv.first == key) { kv.second = value; updated = true; break; }
    }
    if (!updated) list.push_back({ key, value });
    std::ofstream f{ fs::path(GuestPropPath(vm_id)), std::ios::trunc };
    if (!f) return false;
    for (const auto& kv : list) f << kv.first << "=" << kv.second << "\n";
    return true;
}

bool GetGuestProperty(const std::wstring& vm_id, const std::string& key, std::string& out_value) {
    for (const auto& kv : EnumerateGuestProperties(vm_id)) {
        if (kv.first == key) { out_value = kv.second; return true; }
    }
    return false;
}

std::vector<std::pair<std::string, std::string>> EnumerateGuestProperties(const std::wstring& vm_id) {
    std::vector<std::pair<std::string, std::string>> out;
    std::ifstream f{ fs::path(GuestPropPath(vm_id)) };
    if (!f) return out;
    std::string line;
    while (std::getline(f, line)) {
        size_t eq = line.find('=');
        if (eq != std::string::npos) out.push_back({ line.substr(0, eq), line.substr(eq + 1) });
    }
    return out;
}

// =========================================================================
// 4. Round-Trip VirtualBox 7.x (.vbox XML v1.19) Exporter
// =========================================================================
bool ExportVmToVbox(const VmConfig& cfg, const std::wstring& out_vbox_path,
                    ShareMode clipboard_mode, ShareMode dnd_mode, std::string* err)
{
    std::ofstream f{ fs::path(out_vbox_path), std::ios::trunc };
    if (!f) {
        if (err) *err = "Cannot create .vbox output file";
        return false;
    }

    std::string vm_name = WToUtf8(cfg.name.empty() ? cfg.id : cfg.name);
    std::string vm_uuid = DeterministicUuid("vm:" + vm_name);
    std::string os_type = (cfg.gpu_mode == gpu::GpuMode::VirtioGpu) ? "Ubuntu_64" : "Windows11_64";

    f << "<?xml version=\"1.0\"?>\n";
    f << "<!-- Generated by NoWare Workstation v2.1.0 (1:1 VirtualBox 7.x Parity) -->\n";
    f << "<VirtualBox xmlns=\"http://www.virtualbox.org/\" version=\"1.19-windows\">\n";
    f << "  <Machine uuid=\"" << vm_uuid << "\" name=\"" << XmlEscape(vm_name)
      << "\" OSType=\"" << os_type << "\" snapshotFolder=\"Snapshots\">\n";

    // Media Registry
    f << "    <MediaRegistry>\n";
    f << "      <HardDisks>\n";
    std::vector<std::string> disk_uuids;
    for (size_t i = 0; i < cfg.disks.size(); ++i) {
        std::string loc = WToUtf8(cfg.disks[i].path);
        std::string duuid = DeterministicUuid("disk:" + loc + ":" + std::to_string(i));
        disk_uuids.push_back(duuid);
        std::string fmt = "VDI";
        std::string lo = loc;
        std::transform(lo.begin(), lo.end(), lo.begin(), [](unsigned char c) { return (char)std::tolower(c); });
        if (lo.ends_with(".vhd")) fmt = "VHD";
        else if (lo.ends_with(".vhdx")) fmt = "VHDX";
        else if (lo.ends_with(".vmdk")) fmt = "VMDK";
        else if (lo.ends_with(".qcow2")) fmt = "QCOW2";
        else if (lo.ends_with(".raw") || lo.ends_with(".img")) fmt = "RAW";
        f << "        <HardDisk uuid=\"" << duuid << "\" location=\"" << XmlEscape(loc)
          << "\" format=\"" << fmt << "\" type=\"Normal\"/>\n";
    }
    f << "      </HardDisks>\n";
    f << "      <DVDImages>\n";
    std::string iso_uuid;
    if (!cfg.iso_path.empty()) {
        std::string iloc = WToUtf8(cfg.iso_path);
        iso_uuid = DeterministicUuid("iso:" + iloc);
        f << "        <Image uuid=\"" << iso_uuid << "\" location=\"" << XmlEscape(iloc) << "\"/>\n";
    }
    f << "      </DVDImages>\n";
    f << "    </MediaRegistry>\n";

    // Hardware
    f << "    <Hardware>\n";
    f << "      <CPU count=\"" << (cfg.vcpus ? cfg.vcpus : 2) << "\">\n";
    f << "        <PAE enabled=\"true\"/>\n";
    f << "        <LongMode enabled=\"true\"/>\n";
    f << "        <HardwareVirtExLargePages enabled=\"true\"/>\n";
    f << "        <NestedHWVirt enabled=\"" << (cfg.enable_nested_virt ? "true" : "false") << "\"/>\n";
    f << "      </CPU>\n";
    f << "      <Memory RAMSize=\"" << (cfg.memory_mb ? cfg.memory_mb : 1024) << "\"/>\n";
    f << "      <Firmware type=\"" << (cfg.firmware == FirmwareMode::Uefi ? "EFI" : "BIOS") << "\"/>\n";
    f << "      <TPM type=\"" << (cfg.enable_tpm2 ? "v2_0" : "None") << "\"/>\n";
    f << "      <Display controller=\"" << (cfg.gpu_mode == gpu::GpuMode::Svga3d ? "VBoxSVGA" : "VMSVGA")
      << "\" VRAMSize=\"" << (cfg.vram_mb ? cfg.vram_mb : 128)
      << "\" accelerate3D=\"" << (cfg.enable_3d ? "true" : "false") << "\"/>\n";
    f << "      <Clipboard mode=\"" << ShareModeName(clipboard_mode) << "\"/>\n";
    f << "      <DragAndDrop mode=\"" << ShareModeName(dnd_mode) << "\"/>\n";
    f << "      <USB>\n";
    f << "        <Controllers>\n";
    if (cfg.enable_usb_xhci) f << "          <Controller name=\"xHCI\" type=\"XHCI\"/>\n";
    f << "        </Controllers>\n";
    f << "      </USB>\n";
    f << "      <Network>\n";
    f << "        <Adapter slot=\"0\" enabled=\"true\" MACAddress=\"0800274E5701\" type=\"virtio\">\n";
    f << "          <NAT/>\n";
    f << "        </Adapter>\n";
    f << "      </Network>\n";
    f << "      <AudioAdapter driver=\"WAS\" enabled=\"" << (cfg.enable_audio ? "true" : "false")
      << "\" enabledOut=\"" << (cfg.enable_audio ? "true" : "false") << "\"/>\n";
    f << "    </Hardware>\n";

    // Storage Controllers
    f << "    <StorageControllers>\n";
    f << "      <StorageController name=\"SATA\" type=\"AHCI\" PortCount=\"4\" useHostIOCache=\"false\">\n";
    for (size_t i = 0; i < disk_uuids.size(); ++i) {
        f << "        <AttachedDevice type=\"HardDisk\" port=\"" << i << "\" device=\"0\">\n";
        f << "          <Image uuid=\"" << disk_uuids[i] << "\"/>\n";
        f << "        </AttachedDevice>\n";
    }
    if (!iso_uuid.empty()) {
        f << "        <AttachedDevice passthrough=\"false\" type=\"DVD\" port=\"" << disk_uuids.size() << "\" device=\"0\">\n";
        f << "          <Image uuid=\"" << iso_uuid << "\"/>\n";
        f << "        </AttachedDevice>\n";
    }
    f << "      </StorageController>\n";
    f << "    </StorageControllers>\n";

    // Shared Folders
    auto sfs = LoadSharedFolders(cfg.id);
    f << "    <SharedFolders>\n";
    for (const auto& sf : sfs) {
        f << "      <SharedFolder name=\"" << XmlEscape(sf.name) << "\" hostPath=\"" << XmlEscape(WToUtf8(sf.host_path))
          << "\" writable=\"" << (sf.read_only ? "false" : "true")
          << "\" autoMount=\"" << (sf.auto_mount ? "true" : "false") << "\"/>\n";
    }
    f << "    </SharedFolders>\n";

    // Guest Properties
    auto gprops = EnumerateGuestProperties(cfg.id);
    f << "    <GuestProperties>\n";
    for (const auto& kv : gprops) {
        f << "      <GuestProperty name=\"" << XmlEscape(kv.first) << "\" value=\"" << XmlEscape(kv.second) << "\"/>\n";
    }
    f << "    </GuestProperties>\n";

    f << "  </Machine>\n";
    f << "</VirtualBox>\n";
    return f.good();
}

// =========================================================================
// 5. Native VirtualBox Dynamic / Fixed .vdi Capacity Expander
// =========================================================================
static uint32_t ReadLE32(const uint8_t* p) {
    uint32_t v = 0; std::memcpy(&v, p, 4); return v;
}
static uint64_t ReadLE64(const uint8_t* p) {
    uint64_t v = 0; std::memcpy(&v, p, 8); return v;
}
static void WriteLE32(uint8_t* p, uint32_t v) { std::memcpy(p, &v, 4); }
static void WriteLE64(uint8_t* p, uint64_t v) { std::memcpy(p, &v, 8); }

bool ExpandVdiDisk(const std::wstring& vdi_path, uint64_t new_size_mb, std::string* err) {
    if (new_size_mb < 1 || new_size_mb > 2097152) {
        if (err) *err = "VDI target size must be between 1 MB and 2 TB";
        return false;
    }
    HANDLE h = CreateFileW(vdi_path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (err) *err = "Cannot open VDI disk for expansion";
        return false;
    }

    uint8_t hdr[512]{};
    DWORD nr = 0;
    if (!ReadFile(h, hdr, 512, &nr, nullptr) || nr != 512 || ReadLE32(hdr + 0x40) != 0xBEDA107Fu) {
        CloseHandle(h);
        if (err) *err = "Not a valid VirtualBox VDI image (missing 0xBEDA107F magic)";
        return false;
    }

    uint32_t image_type       = ReadLE32(hdr + 0x4C); // 1=Dynamic, 2=Fixed
    uint32_t blocks_offset    = ReadLE32(hdr + 0x154);
    uint32_t data_offset      = ReadLE32(hdr + 0x158);
    uint64_t cur_disk_size    = ReadLE64(hdr + 0x170);
    uint32_t block_size       = ReadLE32(hdr + 0x178);
    uint32_t old_blocks       = ReadLE32(hdr + 0x180);
    uint32_t blocks_allocated = ReadLE32(hdr + 0x184);

    if (block_size == 0 || old_blocks == 0) {
        CloseHandle(h);
        if (err) *err = "Invalid VDI block geometry";
        return false;
    }

    uint64_t new_bytes = new_size_mb * 1024ULL * 1024ULL;
    if (new_bytes <= cur_disk_size) {
        CloseHandle(h);
        if (err) *err = "New VDI size must be strictly larger than current size";
        return false;
    }

    uint32_t new_blocks = (uint32_t)((new_bytes + block_size - 1) / block_size);
    uint32_t new_bam_bytes = ((new_blocks * 4u) + 4095u) & ~4095u;
    uint32_t new_data_offset = data_offset;
    if (blocks_offset + new_bam_bytes > data_offset) {
        new_data_offset = blocks_offset + new_bam_bytes;
    }

    // Read existing BAM
    std::vector<uint32_t> bam(new_blocks, 0xFFFFFFFFu);
    {
        LARGE_INTEGER pos{}; pos.QuadPart = blocks_offset;
        SetFilePointerEx(h, pos, nullptr, FILE_BEGIN);
        if (!ReadFile(h, bam.data(), old_blocks * 4u, &nr, nullptr) || nr != old_blocks * 4u) {
            CloseHandle(h);
            if (err) *err = "Failed to read VDI Block Allocation Map";
            return false;
        }
    }

    // If BAM grew past old data_offset, shift existing allocated data blocks forward safely (back-to-front!)
    if (new_data_offset > data_offset && blocks_allocated > 0) {
        std::vector<uint8_t> blk_buf(block_size);
        for (int64_t p = (int64_t)blocks_allocated - 1; p >= 0; --p) {
            LARGE_INTEGER src{}; src.QuadPart = (LONGLONG)data_offset + (LONGLONG)p * block_size;
            SetFilePointerEx(h, src, nullptr, FILE_BEGIN);
            DWORD r = 0, w = 0;
            if (!ReadFile(h, blk_buf.data(), block_size, &r, nullptr) || r != block_size) {
                CloseHandle(h);
                if (err) *err = "Failed shifting VDI data block during expansion";
                return false;
            }
            LARGE_INTEGER dst{}; dst.QuadPart = (LONGLONG)new_data_offset + (LONGLONG)p * block_size;
            SetFilePointerEx(h, dst, nullptr, FILE_BEGIN);
            if (!WriteFile(h, blk_buf.data(), block_size, &w, nullptr) || w != block_size) {
                CloseHandle(h);
                if (err) *err = "Failed writing shifted VDI data block";
                return false;
            }
        }
    }

    // For Fixed VDI (type 2), allocate & map the newly added blocks as zero-filled physical blocks
    if (image_type == 2) {
        std::vector<uint8_t> zeros(block_size, 0);
        for (uint32_t i = old_blocks; i < new_blocks; ++i) {
            uint32_t phys = blocks_allocated++;
            bam[i] = phys;
            LARGE_INTEGER dst{}; dst.QuadPart = (LONGLONG)new_data_offset + (LONGLONG)phys * block_size;
            SetFilePointerEx(h, dst, nullptr, FILE_BEGIN);
            DWORD w = 0;
            WriteFile(h, zeros.data(), block_size, &w, nullptr);
        }
    }

    // Write expanded BAM (4KB padded)
    std::vector<uint8_t> bam_disk(new_bam_bytes, 0xFF);
    std::memcpy(bam_disk.data(), bam.data(), (size_t)new_blocks * 4u);
    {
        LARGE_INTEGER pos{}; pos.QuadPart = blocks_offset;
        SetFilePointerEx(h, pos, nullptr, FILE_BEGIN);
        DWORD w = 0;
        if (!WriteFile(h, bam_disk.data(), new_bam_bytes, &w, nullptr) || w != new_bam_bytes) {
            CloseHandle(h);
            if (err) *err = "Failed to write expanded VDI BAM";
            return false;
        }
    }

    // Update VDI Header (data_offset, disk_size, blocks_in_hdd, blocks_allocated)
    WriteLE32(hdr + 0x158, new_data_offset);
    WriteLE64(hdr + 0x170, new_bytes);
    WriteLE32(hdr + 0x180, new_blocks);
    WriteLE32(hdr + 0x184, blocks_allocated);
    {
        LARGE_INTEGER z{}; z.QuadPart = 0;
        SetFilePointerEx(h, z, nullptr, FILE_BEGIN);
        DWORD w = 0;
        if (!WriteFile(h, hdr, 512, &w, nullptr) || w != 512) {
            CloseHandle(h);
            if (err) *err = "Failed to update VDI header";
            return false;
        }
    }

    FlushFileBuffers(h);
    CloseHandle(h);
    return true;
}

// =========================================================================
// 6. VirtualBox Guest Additions PCI Device (0x80EE:0xCAFE + VMMDev Channel)
// =========================================================================
namespace {

class VBoxGuestPciDevice final : public vmm::IPciDevice, public vmm::IIoDevice {
public:
    VBoxGuestPciDevice(vmm::GuestMemory& mem, vmm::IIrqSink& irq, uint32_t gsi)
        : mem_(mem), irq_(irq), gsi_(gsi)
    {
        FILETIME ft{};
        GetSystemTimeAsFileTime(&ft);
        stats_.session_id = (((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime) ^ 0x56424F584E573231ULL;
    }

    const char* Name() const override { return "VBoxGuest-VMMDev"; }
    uint16_t VendorId() const override { return 0x80EE; } // InnoTek / Oracle VirtualBox
    uint16_t DeviceId() const override { return 0xCAFE; } // VBoxGuest VMMDev PCI
    uint8_t  ClassCode() const override { return 0x08; }  // Base System Peripheral
    uint8_t  SubClass() const override { return 0x80; }

    void OnBarMapped(int, uint64_t, uint64_t, bool) override {}

    void SetHostMouse(uint32_t abs_x, uint32_t abs_y) {
        std::lock_guard<std::mutex> lk(mtx_);
        stats_.mouse_x = abs_x;
        stats_.mouse_y = abs_y;
    }

    void SetHostDisplayHint(uint32_t w, uint32_t h) {
        std::lock_guard<std::mutex> lk(mtx_);
        stats_.display_w = w;
        stats_.display_h = h;
    }

    VBoxGuestStats GetStats() {
        std::lock_guard<std::mutex> lk(mtx_);
        return stats_;
    }

    uint64_t Read(uint64_t offset, uint32_t) override {
        if (offset == 0x00) return 0x00010001u; // VMMDev version
        if (offset == 0x04) return 0x00000001u; // Host events pending bitmask
        return 0;
    }

    void Write(uint64_t offset, uint32_t size, uint64_t value) override {
        if (offset != 0x00 || size < 4) return;
        uint64_t gpa = value & 0xFFFFFFFFULL;
        HandleVmmDevRequest(gpa);
    }

private:
    void HandleVmmDevRequest(uint64_t gpa) {
        VMMDevRequestHeader hdr{};
        if (!mem_.Read(gpa, &hdr, sizeof(hdr))) return;
        if (hdr.size < sizeof(hdr) || hdr.version != 0x00010001u) {
            hdr.rc = -12; // VERR_INVALID_PARAMETER
            mem_.Write(gpa, &hdr, sizeof(hdr));
            return;
        }

        std::lock_guard<std::mutex> lk(mtx_);
        stats_.requests_handled++;
        hdr.rc = 0; // VINF_SUCCESS

        switch (hdr.requestType) {
            case VMMDevReq_GetMouseStatus: {
                // Layout after header: uint32_t mouseFeatures, int32_t pointerXPos, int32_t pointerYPos
                uint32_t payload[3] = {
                    stats_.mouse_features | 0x01u /* GUEST_CAN_ABSOLUTE */ | 0x10u /* HOST_WANTS_ABSOLUTE */,
                    stats_.mouse_x,
                    stats_.mouse_y
                };
                if (hdr.size >= sizeof(hdr) + sizeof(payload)) {
                    mem_.Write(gpa + sizeof(hdr), payload, sizeof(payload));
                }
                break;
            }
            case VMMDevReq_SetMouseStatus: {
                uint32_t feats = 0;
                if (hdr.size >= sizeof(hdr) + 4 && mem_.Read(gpa + sizeof(hdr), &feats, 4)) {
                    stats_.mouse_features = feats;
                }
                break;
            }
            case VMMDevReq_GetHostTime: {
                FILETIME ft{};
                GetSystemTimeAsFileTime(&ft);
                uint64_t t100ns = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
                uint64_t unix_ms = (t100ns > 116444736000000000ULL) ? ((t100ns - 116444736000000000ULL) / 10000ULL) : 0ULL;
                if (hdr.size >= sizeof(hdr) + 8) {
                    mem_.Write(gpa + sizeof(hdr), &unix_ms, 8);
                }
                break;
            }
            case VMMDevReq_ReportGuestInfo: {
                uint32_t info[2]{}; // interfaceVersion, osType
                if (hdr.size >= sizeof(hdr) + 8 && mem_.Read(gpa + sizeof(hdr), info, 8)) {
                    stats_.guest_additions_ver = info[0];
                    stats_.guest_os_type = info[1];
                }
                break;
            }
            case VMMDevReq_GetDisplayChangeRequest:
            case VMMDevReq_GetDisplayChangeRequest2: {
                // Layout after header: uint32_t xres, yres, bpp, eventAck
                uint32_t disp[4] = { stats_.display_w, stats_.display_h, 32u, 1u };
                if (hdr.size >= sizeof(hdr) + sizeof(disp)) {
                    mem_.Write(gpa + sizeof(hdr), disp, sizeof(disp));
                }
                break;
            }
            case VMMDevReq_GetSessionId: {
                if (hdr.size >= sizeof(hdr) + 8) {
                    mem_.Write(gpa + sizeof(hdr), &stats_.session_id, 8);
                }
                break;
            }
            case VMMDevReq_HGCMConnect: {
                // Assign a valid non-zero HGCM client ID (e.g. 1 = VBoxSharedFolders / Clipboard / GuestProp)
                uint32_t client_id = 1;
                if (hdr.size >= sizeof(hdr) + 140) {
                    mem_.Write(gpa + sizeof(hdr) + 136, &client_id, 4);
                }
                break;
            }
            case VMMDevReq_HGCMDisconnect:
            case VMMDevReq_HGCMCall32:
                break;
            default:
                hdr.rc = -37; // VERR_NOT_IMPLEMENTED
                break;
        }

        mem_.Write(gpa, &hdr, sizeof(hdr));
        irq_.SetIrqLine(gsi_, true);
    }

    vmm::GuestMemory& mem_;
    vmm::IIrqSink& irq_;
    uint32_t gsi_ = 11;
    std::mutex mtx_;
    VBoxGuestStats stats_{};
};

} // namespace

std::shared_ptr<vmm::IPciDevice> CreateVBoxGuestPciDevice(
    vmm::GuestMemory& mem,
    vmm::IIrqSink& irq,
    uint32_t gsi,
    vmm::IIoDevice** out_io,
    std::function<void(uint32_t, uint32_t)>* out_set_mouse,
    std::function<void(uint32_t, uint32_t)>* out_set_display,
    std::function<VBoxGuestStats()>* out_get_stats)
{
    auto dev = std::make_shared<VBoxGuestPciDevice>(mem, irq, gsi);
    if (out_io) *out_io = dev.get();
    if (out_set_mouse) {
        *out_set_mouse = [dev](uint32_t x, uint32_t y) { dev->SetHostMouse(x, y); };
    }
    if (out_set_display) {
        *out_set_display = [dev](uint32_t w, uint32_t h) { dev->SetHostDisplayHint(w, h); };
    }
    if (out_get_stats) {
        *out_get_stats = [dev]() { return dev->GetStats(); };
    }
    return dev;
}

} // namespace noware::vbox
