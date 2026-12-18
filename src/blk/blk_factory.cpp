#include "blk_internal.h"
#include <algorithm>
#include <cctype>
#include <cstring>

namespace noware::blk {

const char* FormatName(DiskFormat fmt) {
    switch (fmt) {
        case DiskFormat::Auto:       return "auto";
        case DiskFormat::Raw:        return "raw";
        case DiskFormat::Iso:        return "iso";
        case DiskFormat::Vhd:        return "vhd";
        case DiskFormat::Vhdx:       return "vhdx";
        case DiskFormat::Vmdk:       return "vmdk";
        case DiskFormat::Qcow2:      return "qcow2";
        case DiskFormat::Vdi:        return "vdi";
        case DiskFormat::Dmg:        return "dmg";
        case DiskFormat::CowOverlay: return "cow";
    }
    return "unknown";
}

DiskFormat ParseFormatName(const std::string& name) {
    std::string low = name;
    std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    if (low == "raw" || low == "img") return DiskFormat::Raw;
    if (low == "iso") return DiskFormat::Iso;
    if (low == "vhd") return DiskFormat::Vhd;
    if (low == "vhdx") return DiskFormat::Vhdx;
    if (low == "vmdk") return DiskFormat::Vmdk;
    if (low == "qcow2" || low == "qcow") return DiskFormat::Qcow2;
    if (low == "vdi") return DiskFormat::Vdi;
    if (low == "dmg" || low == "udif") return DiskFormat::Dmg;
    return DiskFormat::Auto;
}

static bool HasExtension(const std::wstring& path, const wchar_t* ext) {
    size_t elen = std::wcslen(ext);
    if (path.size() < elen) return false;
    return detail::EqualsIgnoreCaseW(path.c_str() + path.size() - elen, ext);
}

DiskFormat DetectDiskFormat(const std::wstring& path, std::string* err) {
    if (IsPhysicalDrivePath(path)) return DiskFormat::Raw;
    detail::WinFile f;
    if (!f.Open(path, true, false, err)) return DiskFormat::Raw;
    uint64_t fsz = f.GetFileSize(err);

    uint8_t head[512]{};
    if (fsz >= 8) {
        size_t to_read = (size_t)std::min<uint64_t>(512, fsz);
        if (f.ReadAt(0, head, to_read, nullptr)) {
            if (to_read >= 8 && std::memcmp(head, "vhdxfile", 8) == 0) return DiskFormat::Vhdx;
            if (to_read >= 4 && detail::ReadBE32(head) == 0x514649FBu) return DiskFormat::Qcow2;
            if (to_read >= 4 && detail::ReadLE32(head) == 0x564D444Bu) return DiskFormat::Vmdk;
            if (to_read >= 0x44 && detail::ReadLE32(head + 0x40) == 0xBEDA107Fu) return DiskFormat::Vdi;
            if (to_read >= 8 && std::memcmp(head, "conectix", 8) == 0) return DiskFormat::Vhd;
            if (to_read >= 22 && std::memcmp(head, "# Disk DescriptorFile", 21) == 0) return DiskFormat::Vmdk;
        }
    }

    // Check trailing VHD ("conectix") or Apple UDIF DMG ("koly") footer at EOF - 512
    if (fsz >= 512) {
        uint8_t tail[8]{};
        if (f.ReadAt(fsz - 512, tail, 8, nullptr)) {
            if (std::memcmp(tail, "conectix", 8) == 0) return DiskFormat::Vhd;
            if (std::memcmp(tail, "koly", 4) == 0) return DiskFormat::Dmg;
        }
    }

    // Fallback to extension hints
    if (HasExtension(path, L".iso")) return DiskFormat::Iso;
    if (HasExtension(path, L".dmg")) return DiskFormat::Dmg;
    if (HasExtension(path, L".vmdk")) return DiskFormat::Vmdk;
    if (HasExtension(path, L".vhdx")) return DiskFormat::Vhdx;
    if (HasExtension(path, L".vhd")) return DiskFormat::Vhd;
    if (HasExtension(path, L".qcow2")) return DiskFormat::Qcow2;
    if (HasExtension(path, L".vdi")) return DiskFormat::Vdi;
    return DiskFormat::Raw;
}

std::unique_ptr<IBlockDevice> OpenDisk(
    const std::wstring& path,
    bool read_only,
    DiskFormat hint,
    std::string* err)
{
    // Physical disks are ALWAYS read-only through NoWare (live-test safety
    // invariant); guest writes belong in a CoW overlay on top.
    if (IsPhysicalDrivePath(path)) return OpenPhysicalDiskReadOnly(path, err);
    DiskFormat fmt = (hint == DiskFormat::Auto) ? DetectDiskFormat(path, err) : hint;
    switch (fmt) {
        case DiskFormat::Raw:   return detail::OpenRaw(path, read_only, false, err);
        case DiskFormat::Iso:   return detail::OpenRaw(path, true, true, err);
        case DiskFormat::Vhd:   return detail::OpenVhd(path, read_only, err);
        case DiskFormat::Vhdx:  return detail::OpenVhdx(path, read_only, err);
        case DiskFormat::Vmdk:  return detail::OpenVmdk(path, read_only, err);
        case DiskFormat::Qcow2: return detail::OpenQcow2(path, read_only, err);
        case DiskFormat::Vdi:   return detail::OpenVdi(path, read_only, err);
        case DiskFormat::Dmg:   return detail::OpenDmg(path, read_only, err);
        default:
            if (err) *err = "Unsupported disk format";
            return nullptr;
    }
}

bool CreateDisk(
    const std::wstring& path,
    DiskFormat format,
    uint64_t virtual_size_bytes,
    bool dynamic,
    std::string* err)
{
    switch (format) {
        case DiskFormat::Raw:   return detail::CreateRaw(path, virtual_size_bytes, err);
        case DiskFormat::Vhd:   return detail::CreateVhd(path, virtual_size_bytes, dynamic, err);
        case DiskFormat::Vhdx:  return detail::CreateVhdx(path, virtual_size_bytes, dynamic, err);
        case DiskFormat::Vmdk:  return detail::CreateVmdk(path, virtual_size_bytes, dynamic, err);
        case DiskFormat::Qcow2: return detail::CreateQcow2(path, virtual_size_bytes, err);
        case DiskFormat::Vdi:   return detail::CreateVdi(path, virtual_size_bytes, dynamic, err);
        default:
            if (err) *err = "Cannot create disk of this format";
            return false;
    }
}

bool ConvertDisk(
    const std::wstring& src_path,
    const std::wstring& dst_path,
    DiskFormat dst_format,
    bool dynamic,
    std::string* err)
{
    auto src = OpenDisk(src_path, true, DiskFormat::Auto, err);
    if (!src) return false;
    uint64_t vsize = src->SizeBytes();
    if (!CreateDisk(dst_path, dst_format, vsize, dynamic, err)) return false;
    auto dst = OpenDisk(dst_path, false, dst_format, err);
    if (!dst) return false;

    constexpr size_t kChunk = 1024 * 1024; // 1 MB copy buffer
    std::vector<uint8_t> buf(kChunk);
    for (uint64_t off = 0; off < vsize; off += kChunk) {
        size_t len = (size_t)std::min<uint64_t>(kChunk, vsize - off);
        if (!src->Read(off, buf.data(), len, err)) return false;
        // Skip all-zero chunks on dynamic targets for fast sparse conversion
        bool all_zero = true;
        if (dynamic) {
            const uint64_t* q = reinterpret_cast<const uint64_t*>(buf.data());
            size_t qcnt = len / 8;
            for (size_t i = 0; i < qcnt; ++i) {
                if (q[i] != 0) { all_zero = false; break; }
            }
            if (all_zero) {
                for (size_t i = qcnt * 8; i < len; ++i) {
                    if (buf[i] != 0) { all_zero = false; break; }
                }
            }
        } else {
            all_zero = false;
        }
        if (!all_zero) {
            if (!dst->Write(off, buf.data(), len, err)) return false;
        }
    }
    return dst->Flush(err);
}

} // namespace noware::blk
