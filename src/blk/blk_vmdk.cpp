#include "blk_internal.h"
#include <algorithm>
#include <cstring>
#include <sstream>

namespace noware::blk::detail {

namespace {

constexpr uint32_t kVmdkSparseMagic = 0x564D444Bu; // 'KDMV' (little-endian 'VMDK')

#pragma pack(push, 1)
struct VmdkSparseHeader {
    uint32_t magic;
    uint32_t version;
    uint32_t flags;
    uint64_t capacity;           // in 512-byte sectors
    uint64_t grain_size;         // in sectors (typically 128 = 64 KB)
    uint64_t descriptor_offset;  // in sectors
    uint64_t descriptor_size;    // in sectors
    uint32_t num_gtes_per_gt;    // typically 512
    uint64_t rgd_offset;         // redundant grain directory offset (sectors)
    uint64_t gd_offset;          // grain directory offset (sectors)
    uint64_t over_head;          // metadata overhead (sectors)
    uint8_t  unclean_shutdown;
    char     single_end_line_char;
    char     non_end_line_char;
    char     double_end_line_char1;
    char     double_end_line_char2;
    uint16_t compress_algorithm;
};
#pragma pack(pop)

// Single-extent sparse VMDK reader/writer
class SparseVmdkExtent {
public:
    bool Open(const std::wstring& path, bool read_only, std::string* err) {
        if (!file_.Open(path, read_only, false, err)) return false;
        if (!file_.ReadAt(0, &hdr_, sizeof(hdr_), err)) return false;
        if (hdr_.magic != kVmdkSparseMagic) {
            if (err) *err = "Invalid VMDK sparse magic";
            return false;
        }
        if (hdr_.compress_algorithm != 0) {
            if (err) *err = "Compressed streamOptimized VMDK is read-only / requires inflate";
            return false;
        }
        grain_bytes_ = hdr_.grain_size * 512ULL;
        capacity_bytes_ = hdr_.capacity * 512ULL;
        if (grain_bytes_ == 0 || hdr_.num_gtes_per_gt == 0) {
            if (err) *err = "Invalid VMDK grain geometry";
            return false;
        }

        uint64_t num_grains = (hdr_.capacity + hdr_.grain_size - 1) / hdr_.grain_size;
        uint64_t num_gdes = (num_grains + hdr_.num_gtes_per_gt - 1) / hdr_.num_gtes_per_gt;
        gd_.resize((size_t)num_gdes);
        if (!file_.ReadAt(hdr_.gd_offset * 512ULL, gd_.data(), gd_.size() * 4, err)) return false;

        // Read embedded descriptor if present
        if (hdr_.descriptor_offset > 0 && hdr_.descriptor_size > 0 && hdr_.descriptor_size < 1024) {
            descriptor_.resize((size_t)(hdr_.descriptor_size * 512ULL));
            file_.ReadAt(hdr_.descriptor_offset * 512ULL, descriptor_.data(), descriptor_.size(), nullptr);
        }
        return true;
    }

    uint64_t CapacityBytes() const { return capacity_bytes_; }
    uint64_t GrainBytes() const { return grain_bytes_; }
    uint64_t FileSize() const { return file_.GetFileSize(); }
    const std::string& Descriptor() const { return descriptor_; }

    bool Read(uint64_t offset, void* buffer, size_t length, IBlockDevice* parent, std::string* err) {
        auto* out = static_cast<uint8_t*>(buffer);
        size_t done = 0;
        while (done < length) {
            uint64_t cur = offset + done;
            uint64_t grain_idx = cur / grain_bytes_;
            uint64_t grain_off = cur % grain_bytes_;
            size_t chunk = (size_t)std::min<uint64_t>(length - done, grain_bytes_ - grain_off);

            uint64_t gde_idx = grain_idx / hdr_.num_gtes_per_gt;
            uint64_t gte_idx = grain_idx % hdr_.num_gtes_per_gt;

            uint32_t grain_sector = 0;
            if (gde_idx < gd_.size() && gd_[(size_t)gde_idx] != 0) {
                uint64_t gt_off = (uint64_t)gd_[(size_t)gde_idx] * 512ULL + gte_idx * 4ULL;
                if (!file_.ReadAt(gt_off, &grain_sector, 4, err)) return false;
            }

            if (grain_sector != 0) {
                uint64_t pos = (uint64_t)grain_sector * 512ULL + grain_off;
                if (!file_.ReadAt(pos, out + done, chunk, err)) return false;
            } else if (parent) {
                if (!parent->Read(cur, out + done, chunk, err)) return false;
            } else {
                std::memset(out + done, 0, chunk);
            }
            done += chunk;
        }
        return true;
    }

    bool Write(uint64_t offset, const void* buffer, size_t length, IBlockDevice* parent, std::string* err) {
        const auto* src = static_cast<const uint8_t*>(buffer);
        size_t done = 0;
        while (done < length) {
            uint64_t cur = offset + done;
            uint64_t grain_idx = cur / grain_bytes_;
            uint64_t grain_off = cur % grain_bytes_;
            size_t chunk = (size_t)std::min<uint64_t>(length - done, grain_bytes_ - grain_off);

            uint64_t gde_idx = grain_idx / hdr_.num_gtes_per_gt;
            uint64_t gte_idx = grain_idx % hdr_.num_gtes_per_gt;
            if (gde_idx >= gd_.size()) {
                if (err) *err = "VMDK GDE out of range";
                return false;
            }

            if (gd_[(size_t)gde_idx] == 0) {
                // Allocate new grain table
                uint64_t fsz = file_.GetFileSize(err);
                uint64_t gt_off = (fsz + 511ULL) & ~511ULL;
                std::vector<uint8_t> zeros((size_t)hdr_.num_gtes_per_gt * 4, 0);
                if (!file_.WriteAt(gt_off, zeros.data(), zeros.size(), err)) return false;
                uint32_t gt_sec = (uint32_t)(gt_off / 512ULL);
                gd_[(size_t)gde_idx] = gt_sec;
                if (!file_.WriteAt(hdr_.gd_offset * 512ULL + gde_idx * 4ULL, &gt_sec, 4, err)) return false;
                if (hdr_.rgd_offset > 0) {
                    file_.WriteAt(hdr_.rgd_offset * 512ULL + gde_idx * 4ULL, &gt_sec, 4, nullptr);
                }
            }

            uint64_t gte_pos = (uint64_t)gd_[(size_t)gde_idx] * 512ULL + gte_idx * 4ULL;
            uint32_t grain_sector = 0;
            if (!file_.ReadAt(gte_pos, &grain_sector, 4, err)) return false;

            if (grain_sector == 0) {
                uint64_t fsz = file_.GetFileSize(err);
                uint64_t new_grain_off = (fsz + 511ULL) & ~511ULL;
                std::vector<uint8_t> grain_buf((size_t)grain_bytes_, 0);
                if (parent) {
                    if (!parent->Read(grain_idx * grain_bytes_, grain_buf.data(), grain_buf.size(), err)) return false;
                }
                std::memcpy(grain_buf.data() + grain_off, src + done, chunk);
                if (!file_.WriteAt(new_grain_off, grain_buf.data(), grain_buf.size(), err)) return false;

                grain_sector = (uint32_t)(new_grain_off / 512ULL);
                if (!file_.WriteAt(gte_pos, &grain_sector, 4, err)) return false;
            } else {
                uint64_t pos = (uint64_t)grain_sector * 512ULL + grain_off;
                if (!file_.WriteAt(pos, src + done, chunk, err)) return false;
            }
            done += chunk;
        }
        return true;
    }

    bool Flush(std::string* err) { return file_.Flush(err); }

private:
    WinFile file_;
    VmdkSparseHeader hdr_{};
    uint64_t grain_bytes_ = 0;
    uint64_t capacity_bytes_ = 0;
    std::vector<uint32_t> gd_;
    std::string descriptor_;
};

struct VmdkExtentEntry {
    uint64_t start_byte = 0;
    uint64_t length_bytes = 0;
    uint64_t flat_offset_bytes = 0;
    bool is_sparse = false;
    bool is_zero = false;
    bool read_only = false;
    std::unique_ptr<WinFile> flat_file;
    std::unique_ptr<SparseVmdkExtent> sparse;
};

} // namespace

class VmdkBlockDevice final : public IBlockDevice {
public:
    bool Open(const std::wstring& path, bool read_only, std::string* err) {
        WinFile probe;
        if (!probe.Open(path, true, false, err)) return false;
        uint32_t magic = 0;
        if (!probe.ReadAt(0, &magic, 4, err)) return false;
        uint64_t fsz = probe.GetFileSize(err);
        probe.Close();

        info_.format = DiskFormat::Vmdk;
        info_.path = path;
        info_.sector_size = 512;
        info_.read_only = read_only;
        info_.actual_size = fsz;

        if (magic == kVmdkSparseMagic) {
            auto sp = std::make_unique<SparseVmdkExtent>();
            if (!sp->Open(path, read_only, err)) return false;
            info_.virtual_size = sp->CapacityBytes();
            info_.block_size = (uint32_t)sp->GrainBytes();
            info_.is_dynamic = true;
            info_.subtype = "monolithicSparse";

            // Check embedded descriptor for parentFileNameHint
            ParseParentHint(sp->Descriptor(), DirName(path), err);

            VmdkExtentEntry e;
            e.start_byte = 0;
            e.length_bytes = sp->CapacityBytes();
            e.is_sparse = true;
            e.read_only = read_only;
            e.sparse = std::move(sp);
            extents_.push_back(std::move(e));
            return true;
        }

        // Otherwise parse as VMDK text descriptor file
        if (fsz > 256 * 1024) {
            if (err) *err = "Unrecognized VMDK binary file (not KDMV sparse or text descriptor)";
            return false;
        }
        WinFile desc_file;
        if (!desc_file.Open(path, true, false, err)) return false;
        std::string text((size_t)fsz, '\0');
        if (!desc_file.ReadAt(0, text.data(), text.size(), err)) return false;
        desc_file.Close();

        std::wstring base_dir = DirName(path);
        std::istringstream iss(text);
        std::string line;
        uint64_t cursor = 0;
        std::string create_type = "descriptor";

        while (std::getline(iss, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ')) line.pop_back();
            if (line.empty() || line[0] == '#') continue;

            if (line.rfind("createType=", 0) == 0) {
                create_type = line.substr(11);
                if (create_type.size() >= 2 && create_type.front() == '"' && create_type.back() == '"') {
                    create_type = create_type.substr(1, create_type.size() - 2);
                }
                continue;
            }
            if (line.rfind("parentFileNameHint=", 0) == 0) {
                std::string ph = line.substr(19);
                if (ph.size() >= 2 && ph.front() == '"' && ph.back() == '"') ph = ph.substr(1, ph.size() - 2);
                if (!ph.empty()) {
                    std::wstring wp = ResolveRelative(base_dir, Utf8ToWide(ph));
                    info_.backing_file = wp;
                    info_.is_differencing = true;
                    parent_ = OpenDisk(wp, true, DiskFormat::Auto, err);
                    if (!parent_) return false;
                }
                continue;
            }

            // Extent line: ACCESS SIZE TYPE ["FILENAME" [OFFSET]]
            std::istringstream ls(line);
            std::string access, type;
            uint64_t sectors = 0;
            if (!(ls >> access >> sectors >> type)) continue;
            if (access != "RW" && access != "RDONLY" && access != "NOACCESS") continue;

            VmdkExtentEntry ext;
            ext.start_byte = cursor;
            ext.length_bytes = sectors * 512ULL;
            ext.read_only = read_only || (access != "RW");
            cursor += ext.length_bytes;

            if (type == "ZERO" || access == "NOACCESS") {
                ext.is_zero = true;
                extents_.push_back(std::move(ext));
                continue;
            }

            // Extract quoted filename
            size_t q1 = line.find('"');
            size_t q2 = (q1 != std::string::npos) ? line.find('"', q1 + 1) : std::string::npos;
            if (q1 == std::string::npos || q2 == std::string::npos) {
                if (err) *err = "Malformed VMDK extent line: " + line;
                return false;
            }
            std::string fname = line.substr(q1 + 1, q2 - q1 - 1);
            uint64_t flat_sec_off = 0;
            if (q2 + 1 < line.size()) {
                std::istringstream tail(line.substr(q2 + 1));
                tail >> flat_sec_off;
            }
            std::wstring ext_path = ResolveRelative(base_dir, Utf8ToWide(fname));

            if (type == "FLAT" || type == "VMFS") {
                ext.flat_offset_bytes = flat_sec_off * 512ULL;
                ext.flat_file = std::make_unique<WinFile>();
                if (!ext.flat_file->Open(ext_path, ext.read_only, false, err)) return false;
                info_.actual_size += ext.flat_file->GetFileSize();
            } else if (type == "SPARSE" || type == "VMFSSPARSE") {
                ext.is_sparse = true;
                info_.is_dynamic = true;
                ext.sparse = std::make_unique<SparseVmdkExtent>();
                if (!ext.sparse->Open(ext_path, ext.read_only, err)) return false;
                info_.actual_size += ext.sparse->FileSize();
                info_.block_size = (uint32_t)ext.sparse->GrainBytes();
            } else {
                if (err) *err = "Unsupported VMDK extent type: " + type;
                return false;
            }
            extents_.push_back(std::move(ext));
        }

        if (extents_.empty()) {
            if (err) *err = "VMDK descriptor contained no extents";
            return false;
        }
        info_.virtual_size = cursor;
        info_.subtype = create_type;
        return true;
    }

    const DiskInfo& Info() const override { return info_; }

    bool Read(uint64_t offset, void* buffer, size_t length, std::string* err) override {
        if (offset >= info_.virtual_size) {
            std::memset(buffer, 0, length);
            return true;
        }
        size_t avail = (size_t)std::min<uint64_t>(length, info_.virtual_size - offset);
        if (avail < length) std::memset(static_cast<uint8_t*>(buffer) + avail, 0, length - avail);

        std::lock_guard<std::mutex> lk(mtx_);
        auto* out = static_cast<uint8_t*>(buffer);
        size_t done = 0;
        while (done < avail) {
            uint64_t cur = offset + done;
            VmdkExtentEntry* ext = FindExtent(cur);
            if (!ext) {
                std::memset(out + done, 0, avail - done);
                break;
            }
            uint64_t rel = cur - ext->start_byte;
            size_t chunk = (size_t)std::min<uint64_t>(avail - done, ext->length_bytes - rel);
            if (ext->is_zero) {
                std::memset(out + done, 0, chunk);
            } else if (ext->is_sparse) {
                if (!ext->sparse->Read(rel, out + done, chunk, parent_.get(), err)) return false;
            } else {
                if (!ext->flat_file->ReadAt(ext->flat_offset_bytes + rel, out + done, chunk, err)) return false;
            }
            done += chunk;
        }
        return true;
    }

    bool Write(uint64_t offset, const void* buffer, size_t length, std::string* err) override {
        if (info_.read_only) {
            if (err) *err = "VMDK is read-only";
            return false;
        }
        if (offset + length > info_.virtual_size) {
            if (err) *err = "Write past end of VMDK";
            return false;
        }

        std::lock_guard<std::mutex> lk(mtx_);
        const auto* src = static_cast<const uint8_t*>(buffer);
        size_t done = 0;
        while (done < length) {
            uint64_t cur = offset + done;
            VmdkExtentEntry* ext = FindExtent(cur);
            if (!ext || ext->read_only) {
                if (err) *err = "Target VMDK extent is read-only or missing";
                return false;
            }
            uint64_t rel = cur - ext->start_byte;
            size_t chunk = (size_t)std::min<uint64_t>(length - done, ext->length_bytes - rel);
            if (ext->is_sparse) {
                if (!ext->sparse->Write(rel, src + done, chunk, parent_.get(), err)) return false;
            } else if (ext->flat_file) {
                if (!ext->flat_file->WriteAt(ext->flat_offset_bytes + rel, src + done, chunk, err)) return false;
            }
            done += chunk;
        }
        return true;
    }

    bool Flush(std::string* err) override {
        std::lock_guard<std::mutex> lk(mtx_);
        for (auto& e : extents_) {
            if (e.flat_file && !e.flat_file->Flush(err)) return false;
            if (e.sparse && !e.sparse->Flush(err)) return false;
        }
        return true;
    }

private:
    static std::wstring ResolveRelative(const std::wstring& dir, const std::wstring& p) {
        if (!p.empty() && p[0] == L'/') return p;
        if (p.size() >= 2 && (p[1] == L':' || (p[0] == L'\\' && p[1] == L'\\'))) return p;
        return dir + PathSepW() + p;
    }

    void ParseParentHint(const std::string& desc, const std::wstring& dir, std::string* err) {
        std::istringstream iss(desc);
        std::string line;
        while (std::getline(iss, line)) {
            if (line.rfind("parentFileNameHint=", 0) == 0) {
                std::string ph = line.substr(19);
                while (!ph.empty() && (ph.back() == '\r' || ph.back() == '\n' || ph.back() == '\0')) ph.pop_back();
                if (ph.size() >= 2 && ph.front() == '"' && ph.back() == '"') ph = ph.substr(1, ph.size() - 2);
                if (!ph.empty()) {
                    std::wstring wp = ResolveRelative(dir, Utf8ToWide(ph));
                    info_.backing_file = wp;
                    info_.is_differencing = true;
                    parent_ = OpenDisk(wp, true, DiskFormat::Auto, err);
                }
            }
        }
    }

    VmdkExtentEntry* FindExtent(uint64_t offset) {
        for (auto& e : extents_) {
            if (offset >= e.start_byte && offset < e.start_byte + e.length_bytes) return &e;
        }
        return nullptr;
    }

    DiskInfo info_;
    std::vector<VmdkExtentEntry> extents_;
    std::unique_ptr<IBlockDevice> parent_;
    std::mutex mtx_;
};

std::unique_ptr<IBlockDevice> OpenVmdk(const std::wstring& path, bool read_only, std::string* err) {
    auto dev = std::make_unique<VmdkBlockDevice>();
    if (!dev->Open(path, read_only, err)) return nullptr;
    return dev;
}

bool CreateVmdk(const std::wstring& path, uint64_t size_bytes, bool dynamic, std::string* err) {
    size_bytes = (size_bytes + 511ULL) & ~511ULL;
    if (size_bytes == 0) size_bytes = 65536;
    uint64_t sectors = size_bytes / 512ULL;

    if (!dynamic) {
        // Create monolithicFlat: <name>-flat.vmdk + descriptor <name>.vmdk
        std::wstring flat_path = path + L"-flat.vmdk";
        if (path.size() > 5 && EqualsIgnoreCaseW(path.c_str() + path.size() - 5, L".vmdk")) {
            flat_path = path.substr(0, path.size() - 5) + L"-flat.vmdk";
        }
        if (!CreateRaw(flat_path, size_bytes, err)) return false;

        size_t sl = flat_path.find_last_of(L"\\/");
        std::string flat_name = WideToUtf8(sl == std::wstring::npos ? flat_path : flat_path.substr(sl + 1));
        uint64_t cyl = std::max<uint64_t>(1, sectors / 16065ULL);

        std::ostringstream desc;
        desc << "# Disk DescriptorFile\n"
             << "version=1\n"
             << "CID=fffffffe\n"
             << "parentCID=ffffffff\n"
             << "createType=\"monolithicFlat\"\n\n"
             << "RW " << sectors << " FLAT \"" << flat_name << "\" 0\n\n"
             << "ddb.virtualHWVersion = \"20\"\n"
             << "ddb.geometry.cylinders = \"" << cyl << "\"\n"
             << "ddb.geometry.heads = \"255\"\n"
             << "ddb.geometry.sectors = \"63\"\n"
             << "ddb.adapterType = \"lsilogic\"\n";
        std::string s = desc.str();
        WinFile f;
        if (!f.Open(path, false, true, err)) return false;
        if (!f.WriteAt(0, s.data(), s.size(), err)) return false;
        return f.Flush(err);
    }

    // Create monolithicSparse VMDK (64 KB grains = 128 sectors, 512 GTEs per GT)
    constexpr uint64_t kGrainSectors = 128;
    constexpr uint32_t kGtesPerGt = 512;
    constexpr uint64_t kDescOffset = 1;
    constexpr uint64_t kDescSectors = 20;

    uint64_t num_grains = (sectors + kGrainSectors - 1) / kGrainSectors;
    uint64_t num_gdes = (num_grains + kGtesPerGt - 1) / kGtesPerGt;
    uint64_t gd_sectors = (num_gdes * 4ULL + 511ULL) / 512ULL;
    uint64_t rgd_offset = kDescOffset + kDescSectors;
    uint64_t gd_offset = rgd_offset + gd_sectors;
    uint64_t overhead = ((gd_offset + gd_sectors + kGrainSectors - 1) / kGrainSectors) * kGrainSectors;

    VmdkSparseHeader hdr{};
    hdr.magic = kVmdkSparseMagic;
    hdr.version = 1;
    hdr.flags = 3; // valid new line detection + redundant grain table
    hdr.capacity = sectors;
    hdr.grain_size = kGrainSectors;
    hdr.descriptor_offset = kDescOffset;
    hdr.descriptor_size = kDescSectors;
    hdr.num_gtes_per_gt = kGtesPerGt;
    hdr.rgd_offset = rgd_offset;
    hdr.gd_offset = gd_offset;
    hdr.over_head = overhead;
    hdr.single_end_line_char = '\n';
    hdr.non_end_line_char = ' ';
    hdr.double_end_line_char1 = '\r';
    hdr.double_end_line_char2 = '\n';

    size_t sl = path.find_last_of(L"\\/");
    std::string fname = WideToUtf8(sl == std::wstring::npos ? path : path.substr(sl + 1));
    uint64_t cyl = std::max<uint64_t>(1, sectors / 16065ULL);
    std::ostringstream desc;
    desc << "# Disk DescriptorFile\n"
         << "version=1\n"
         << "CID=fffffffe\n"
         << "parentCID=ffffffff\n"
         << "createType=\"monolithicSparse\"\n\n"
         << "RW " << sectors << " SPARSE \"" << fname << "\"\n\n"
         << "ddb.virtualHWVersion = \"20\"\n"
         << "ddb.geometry.cylinders = \"" << cyl << "\"\n"
         << "ddb.geometry.heads = \"255\"\n"
         << "ddb.geometry.sectors = \"63\"\n"
         << "ddb.adapterType = \"lsilogic\"\n";
    std::string desc_str = desc.str();

    std::vector<uint8_t> init_area((size_t)(overhead * 512ULL), 0);
    std::memcpy(init_area.data(), &hdr, sizeof(hdr));
    std::memcpy(init_area.data() + kDescOffset * 512ULL, desc_str.data(),
                std::min<size_t>(desc_str.size(), (size_t)(kDescSectors * 512ULL)));

    WinFile f;
    if (!f.Open(path, false, true, err)) return false;
    if (!f.WriteAt(0, init_area.data(), init_area.size(), err)) return false;
    return f.Flush(err);
}

} // namespace noware::blk::detail
