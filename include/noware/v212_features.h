#pragma once
// NoWare v2.12.0 Portable Subsystem Interfaces:
//   #4  WSLg-Style Seamless Linux GUI Windows (noware::wslg)
//   #5  Live RAM Snapshots, Instant Restore & Live Migration (noware::migrate)
//   #6  Hyper-V Gen-2 Enlightenments & VHDX Differencing Chains (noware::hyperv)
//   #7  USB-IP & PCIe / VFIO Passthrough Manager (noware::passthrough)
//   #8  Built-In OVMF / SeaBIOS / WSL Rootfs Auto-Downloader (noware::assets)
//   #9  Windows on ARM64 (aarch64) Accelerator Backend (noware::arm64)
//   #10 Live AI / MCP Guest Control & Crash Diagnostics (noware::mcp_diag)
//   #12 Virtual TPM 2.0 Persistent NVRAM & BitLocker PCR Testing (noware::vtpm)

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace noware::wslg {

constexpr uint16_t kDefaultWslgVsockPort = 51910;

enum class MsgType : uint16_t {
    SurfaceCreate   = 1,
    SurfaceCommit   = 2,
    SurfaceDestroy  = 3,
    InputMouse      = 4,
    InputKey        = 5,
    ClipboardSync   = 6,
    AudioPcm        = 7,
};

struct SeamlessSurface {
    uint32_t surface_id = 0;
    std::string title;
    int32_t x = 100;
    int32_t y = 100;
    uint32_t width = 640;
    uint32_t height = 480;
    uint32_t dpi_scale_pct = 100;
    bool visible = true;
    uint64_t commit_count = 0;
    std::vector<uint32_t> pixels; // BGRA32
};

struct WirePacket {
    MsgType type = MsgType::SurfaceCreate;
    uint32_t surface_id = 0;
    std::vector<uint8_t> payload;
};

std::vector<uint8_t> EncodePacket(const WirePacket& pkt);
bool DecodePacket(const uint8_t* data, size_t len, WirePacket& out, size_t* consumed = nullptr);

class SeamlessCompositor {
public:
    bool HandlePacket(const WirePacket& pkt);
    WirePacket MakeSurfaceCreate(uint32_t id, const std::string& title, uint32_t w, uint32_t h, uint32_t dpi_pct = 100) const;
    WirePacket MakeSurfaceCommit(uint32_t id, uint32_t w, uint32_t h, const uint32_t* bgra) const;
    WirePacket MakeClipboardSync(const std::string& utf8_text) const;
    WirePacket MakeInputKey(uint32_t id, uint32_t scancode, bool pressed) const;
    WirePacket MakeInputMouse(uint32_t id, int32_t x, int32_t y, uint32_t buttons) const;

    const SeamlessSurface* FindSurface(uint32_t id) const;
    size_t SurfaceCount() const { return surfaces_.size(); }
    const std::string& ClipboardUtf8() const { return clipboard_utf8_; }
    uint64_t InputEventsForwarded() const { return input_events_; }
    uint64_t AudioFramesQueued() const { return audio_frames_; }

private:
    std::map<uint32_t, SeamlessSurface> surfaces_;
    std::string clipboard_utf8_;
    uint64_t input_events_ = 0;
    uint64_t audio_frames_ = 0;
};

} // namespace noware::wslg

namespace noware::migrate {

struct VcpuStateRecord {
    uint32_t vcpu_id = 0;
    uint64_t rip = 0, rsp = 0, rflags = 2;
    uint64_t cr0 = 0, cr3 = 0, cr4 = 0, efer = 0;
    uint64_t gprs[16]{};
};

struct LiveSnapshot {
    std::string vm_id;
    uint64_t ram_size = 0;
    std::vector<VcpuStateRecord> vcpus;
    std::vector<uint8_t> compressed_ram;
    std::vector<uint8_t> device_state;
    uint32_t ram_crc32 = 0;
    uint64_t generation = 0;
};

struct MigrationDeltaFrame {
    uint32_t round = 0;
    bool is_final_stop_and_copy = false;
    std::vector<uint64_t> page_indices;
    std::vector<uint8_t> compressed_pages;
    std::vector<VcpuStateRecord> final_vcpus;
    std::vector<uint8_t> final_device_state;
};

uint32_t ComputeCrc32(const uint8_t* data, size_t len);
std::vector<uint8_t> CompressSparseRam(const uint8_t* ram, size_t len);
bool DecompressSparseRam(const uint8_t* comp, size_t comp_len, size_t expected_len, std::vector<uint8_t>& out);

bool CaptureLiveSnapshot(const std::string& vm_id,
                         const std::vector<VcpuStateRecord>& vcpus,
                         const uint8_t* ram, size_t ram_len,
                         const std::vector<uint8_t>& device_state,
                         LiveSnapshot& out);
bool SaveLiveSnapshotFile(const std::string& path, const LiveSnapshot& snap, std::string* err = nullptr);
bool LoadLiveSnapshotFile(const std::string& path, LiveSnapshot& out, std::string* err = nullptr);
bool RestoreRamFromSnapshot(const LiveSnapshot& snap, std::vector<uint8_t>& out_ram);

class LiveMigrationSession {
public:
    static constexpr size_t kPageSize = 4096;

    void Begin(const uint8_t* initial_ram, size_t ram_len);
    MigrationDeltaFrame ProduceDeltaRound(const uint8_t* current_ram, size_t ram_len,
                                          bool final_stop_and_copy,
                                          const std::vector<VcpuStateRecord>& vcpus = {},
                                          const std::vector<uint8_t>& device_state = {});
    static bool ApplyDeltaFrame(const MigrationDeltaFrame& frame, std::vector<uint8_t>& target_ram,
                                std::vector<VcpuStateRecord>* out_vcpus = nullptr,
                                std::vector<uint8_t>* out_device_state = nullptr);

    uint32_t RoundsCompleted() const { return round_; }
    uint64_t TotalDirtyPagesSent() const { return total_pages_sent_; }

private:
    std::vector<uint8_t> shadow_copy_;
    uint32_t round_ = 0;
    uint64_t total_pages_sent_ = 0;
};

} // namespace noware::migrate

namespace noware::hyperv {

// Synthetic Hyper-V Generation-2 Enlightenments (TLFS)
constexpr uint32_t HV_X64_MSR_GUEST_OS_ID     = 0x40000000u;
constexpr uint32_t HV_X64_MSR_HYPERCALL       = 0x40000001u;
constexpr uint32_t HV_X64_MSR_VP_INDEX        = 0x40000002u;
constexpr uint32_t HV_X64_MSR_TIME_REF_COUNT  = 0x40000020u;
constexpr uint32_t HV_X64_MSR_REFERENCE_TSC   = 0x40000021u;
constexpr uint32_t HV_X64_MSR_EOI             = 0x40000070u;
constexpr uint32_t HV_X64_MSR_ICR             = 0x40000071u;
constexpr uint32_t HV_X64_MSR_TPR             = 0x40000072u;
constexpr uint32_t HV_X64_MSR_SCONTROL        = 0x40000080u;
constexpr uint32_t HV_X64_MSR_STIMER0_CONFIG  = 0x400000B0u;
constexpr uint32_t HV_X64_MSR_STIMER0_COUNT   = 0x400000B1u;

struct CpuidLeaf { uint32_t eax = 0, ebx = 0, ecx = 0, edx = 0; };

class Gen2Enlightenments {
public:
    bool HandleCpuid(uint32_t leaf, CpuidLeaf& out) const;
    bool ReadMsr(uint32_t vcpu_id, uint32_t msr, uint64_t& out_val) const;
    bool WriteMsr(uint32_t vcpu_id, uint32_t msr, uint64_t val);

    uint64_t GuestOsId() const { return guest_os_id_; }
    uint64_t HypercallPageGpa() const { return hypercall_gpa_; }
    bool HypercallEnabled() const { return (hypercall_msr_ & 1ULL) != 0; }
    uint64_t SyntheticEoiCount() const { return eoi_count_; }
    void AdvanceTicks100ns(uint64_t delta) { ref_time_100ns_ += delta; }

private:
    uint64_t guest_os_id_ = 0;
    uint64_t hypercall_msr_ = 0;
    uint64_t hypercall_gpa_ = 0;
    uint64_t ref_tsc_msr_ = 0;
    uint64_t ref_time_100ns_ = 0;
    uint64_t scontrol_ = 0;
    uint64_t stimer0_cfg_ = 0;
    uint64_t stimer0_cnt_ = 0;
    uint64_t tpr_ = 0;
    uint64_t icr_ = 0;
    uint64_t eoi_count_ = 0;
};

// Native VHDX parent/child differencing chain helper
struct VhdxDiffChainInfo {
    std::string child_path;
    std::string parent_path;
    uint64_t virtual_size = 0;
    uint32_t block_size = 0;
    uint32_t dirty_blocks = 0;
};

bool CreateVhdxDifferencingOverlay(const std::string& parent_vhdx,
                                   const std::string& child_vhdx,
                                   std::string* err = nullptr);
bool InspectVhdxDifferencingChain(const std::string& child_vhdx,
                                  VhdxDiffChainInfo& out,
                                  std::string* err = nullptr);

} // namespace noware::hyperv

namespace noware::passthrough {

// USB/IP v1.1.1 wire protocol constants
constexpr uint16_t kUsbIpVersion        = 0x0111;
constexpr uint16_t kUsbIpOpReqDevlist   = 0x8005;
constexpr uint16_t kUsbIpOpRepDevlist   = 0x0005;
constexpr uint16_t kUsbIpOpReqImport    = 0x8003;
constexpr uint16_t kUsbIpOpRepImport    = 0x0003;
constexpr uint32_t kUsbIpCmdSubmit      = 0x00000001;
constexpr uint32_t kUsbIpRetSubmit      = 0x00000003;

struct UsbIpDevice {
    std::string bus_id;
    uint16_t vendor_id = 0;
    uint16_t product_id = 0;
    uint8_t dev_class = 0;
    std::string description;
    bool attached_to_vm = false;
    std::string owner_vm;
};

struct PcieVfioDevice {
    std::string bdf; // e.g. "0000:01:00.0"
    uint16_t vendor_id = 0;
    uint16_t device_id = 0;
    uint32_t iommu_group = 0;
    bool iommu_isolated = false;
    std::string driver_name;
    std::string owner_vm;
};

std::vector<uint8_t> BuildUsbIpReqDevlist();
std::vector<uint8_t> BuildUsbIpReqImport(const std::string& bus_id);
std::vector<uint8_t> BuildUsbIpCmdSubmit(uint32_t seqnum, uint32_t devid, uint32_t ep,
                                         bool dir_in, const std::vector<uint8_t>& payload);

class PassthroughManager {
public:
    void RegisterUsbDevice(const UsbIpDevice& dev);
    void RegisterPcieDevice(const PcieVfioDevice& dev);
    bool AttachUsbToVm(const std::string& bus_id, const std::string& vm_id, std::string* err = nullptr);
    bool DetachUsb(const std::string& bus_id);
    bool AttachPcieToVm(const std::string& bdf, const std::string& vm_id, std::string* err = nullptr);
    bool DetachPcie(const std::string& bdf);
    std::vector<UsbIpDevice> ListUsbDevices() const;
    std::vector<PcieVfioDevice> ListPcieDevices() const;
    std::string ToJson() const;

private:
    std::vector<UsbIpDevice> usb_devs_;
    std::vector<PcieVfioDevice> pcie_devs_;
};

} // namespace noware::passthrough

namespace noware::assets {

struct PinnedAsset {
    std::string id;
    std::string category; // "firmware", "wsl-rootfs", "drivers"
    std::string filename;
    std::string url;
    std::string sha256_hex; // lowercase 64-hex pinned digest
    uint64_t expected_min_bytes = 0;
};

std::string Sha256Hex(const uint8_t* data, size_t len);
std::string Sha256FileHex(const std::string& path, std::string* err = nullptr);
std::vector<PinnedAsset> DefaultAssetCatalog();
bool VerifyFileAgainstPin(const std::string& path, const std::string& expected_sha256_hex,
                          std::string* actual_hex = nullptr, std::string* err = nullptr);
bool DownloadAndVerifyAsset(const PinnedAsset& asset, const std::string& cache_dir,
                            std::string& out_local_path, std::string* err = nullptr);

} // namespace noware::assets

namespace noware::arm64 {

struct Arm64HostCaps {
    bool is_arm64_host = false;
    bool whpx_arm64_available = false;
    bool el2_virt_supported = false;
    bool gicv3_emulation_ready = true;
    std::string cpu_model;
};

struct Arm64VcpuContext {
    uint64_t x[31]{};
    uint64_t sp = 0;
    uint64_t pc = 0;
    uint64_t pstate = 0x3C5; // EL1h, DAIF masked
    uint64_t sctlr_el1 = 0;
    uint64_t ttbr0_el1 = 0;
    uint64_t ttbr1_el1 = 0;
    uint64_t vbar_el1 = 0;
};

Arm64HostCaps ProbeArm64Host();
Arm64VcpuContext CreateResetArm64Vcpu(uint64_t entry_pc, uint64_t dtb_gpa);
bool DecodeAArch64MmioTrap(uint32_t esr_el2, uint32_t& out_len, bool& out_is_write, uint32_t& out_reg_idx);

} // namespace noware::arm64

namespace noware::mcp_diag {

struct CrashDiagnosis {
    bool crash_detected = false;
    std::string os_kind;       // "Windows", "Linux", "UEFI", "Unknown"
    std::string stop_code;     // e.g. "0x0000007B (INACCESSIBLE_BOOT_DEVICE)" or "Kernel panic - not syncing"
    std::string summary;
    std::string recommendation;
};

CrashDiagnosis DiagnoseSerialLog(const std::string& serial_log);
std::string FormatDiagnosisJson(const CrashDiagnosis& d);

} // namespace noware::mcp_diag

namespace noware::vtpm {

struct BitLockerPcrPolicy {
    std::vector<uint32_t> required_pcrs{0, 2, 4, 7, 11};
    std::map<uint32_t, std::vector<uint8_t>> expected_digests; // PCR idx -> 32B SHA-256
};

struct SealedBlob {
    BitLockerPcrPolicy policy;
    std::vector<uint8_t> ciphertext;
    std::vector<uint8_t> mac_sha256;
};

class PersistentVtpm2 {
public:
    PersistentVtpm2();

    void Reset();
    bool ExtendPcr(uint32_t pcr_idx, const uint8_t* data, size_t len);
    std::vector<uint8_t> ReadPcr(uint32_t pcr_idx) const;
    bool WriteNvIndex(uint32_t nv_index, const std::vector<uint8_t>& data);
    bool ReadNvIndex(uint32_t nv_index, std::vector<uint8_t>& out) const;

    // BitLocker-style PCR-bound seal/unseal
    bool SealToPcrs(const std::vector<uint32_t>& pcr_indices,
                    const std::vector<uint8_t>& secret,
                    SealedBlob& out_blob) const;
    bool UnsealFromPcrs(const SealedBlob& blob,
                        std::vector<uint8_t>& out_secret,
                        std::string* failure_reason = nullptr) const;

    // Encrypted persistent NVRAM file Save/Load (XOR-SHA256-CTR stream + HMAC-like integrity tag)
    bool SaveEncryptedState(const std::string& path, const std::string& host_key, std::string* err = nullptr) const;
    bool LoadEncryptedState(const std::string& path, const std::string& host_key, std::string* err = nullptr);

private:
    uint8_t pcrs_[24][32]{};
    std::map<uint32_t, std::vector<uint8_t>> nvram_;
};

} // namespace noware::vtpm
