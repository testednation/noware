#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace noware::blk {

enum class DiskFormat {
    Auto,
    Raw,
    Iso,
    Vhd,
    Vhdx,
    Vmdk,
    Qcow2,
    Vdi,
    Dmg,
    CowOverlay
};

struct DiskInfo {
    DiskFormat format = DiskFormat::Raw;
    std::wstring path;
    uint64_t virtual_size = 0;      // bytes
    uint64_t actual_size = 0;       // bytes on host disk
    uint32_t sector_size = 512;
    uint32_t block_size = 0;        // cluster/block/grain size if sparse
    bool read_only = false;
    bool is_dynamic = false;
    bool is_differencing = false;
    std::wstring backing_file;
    std::string subtype;            // e.g. "Fixed", "Dynamic", "monolithicSparse", "v3"
};

class IBlockDevice {
public:
    virtual ~IBlockDevice() = default;

    virtual const DiskInfo& Info() const = 0;
    virtual uint64_t SizeBytes() const { return Info().virtual_size; }
    virtual uint32_t SectorSize() const { return Info().sector_size; }
    virtual bool IsReadOnly() const { return Info().read_only; }

    // Synchronous read/write at arbitrary byte offset (handles unaligned & multi-block spans)
    virtual bool Read(uint64_t offset, void* buffer, size_t length, std::string* err = nullptr) = 0;
    virtual bool Write(uint64_t offset, const void* buffer, size_t length, std::string* err = nullptr) = 0;
    virtual bool Flush(std::string* err = nullptr) = 0;
    virtual bool Discard(uint64_t offset, uint64_t length, std::string* err = nullptr) {
        (void)offset; (void)length; (void)err;
        return true;
    }
};

const char* FormatName(DiskFormat fmt);
DiskFormat ParseFormatName(const std::string& name);

// Detect disk image format from magic bytes & extension
DiskFormat DetectDiskFormat(const std::wstring& path, std::string* err = nullptr);

// Open any supported virtual disk format (RAW, ISO, VHD, VHDX, VMDK, QCOW2, VDI, CoW overlay)
std::unique_ptr<IBlockDevice> OpenDisk(
    const std::wstring& path,
    bool read_only = false,
    DiskFormat hint = DiskFormat::Auto,
    std::string* err = nullptr);

// Physical disk target (Windows \\.\PhysicalDriveN), opened strictly
// READ-ONLY. Write() on the returned device always fails; wrap it in
// OpenCowOverlay before giving it to a guest (live-test always does).
bool IsPhysicalDrivePath(const std::wstring& path);
std::unique_ptr<IBlockDevice> OpenPhysicalDiskReadOnly(
    const std::wstring& path, std::string* err = nullptr);

// Cumulative CoW overlay write counters (process-wide; live-test runs one VM).
uint64_t CowOverlayWriteCount();
uint64_t CowOverlayWriteBytes();

// Wrap any base disk (even read-only) in a persistent or in-memory Copy-on-Write snapshot overlay
std::unique_ptr<IBlockDevice> OpenCowOverlay(
    std::unique_ptr<IBlockDevice> base,
    const std::wstring& overlay_path, // empty = ephemeral RAM overlay (great for WSL RO mode!)
    uint32_t cluster_size = 65536,
    std::string* err = nullptr);

// Create a new virtual disk image (Fixed or Dynamic)
bool CreateDisk(
    const std::wstring& path,
    DiskFormat format,
    uint64_t virtual_size_bytes,
    bool dynamic = true,
    std::string* err = nullptr);

// Convert between any two supported formats (e.g. VHD -> VHDX, VMDK -> QCOW2, VHDX -> VMDK, etc.)
bool ConvertDisk(
    const std::wstring& src_path,
    const std::wstring& dst_path,
    DiskFormat dst_format,
    bool dynamic = true,
    std::string* err = nullptr);

} // namespace noware::blk
