// NoWare Live Hardware Boot Test P1 slices (v2.5.0) — see live_p1.h.
// Portable: operates on blk::IBlockDevice (the CoW overlay for faults, the
// base+overlay view for extraction) and plain files for BMP/JSON/JUnit.
#include "noware/live_p1.h"
#include "noware/soft_x86.h"
#include "noware/version.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>

namespace noware::livehw {
namespace {

std::string Lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return (char)std::tolower(c); });
    return s;
}
std::string Trim(const std::string& s) {
    size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return "";
    size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}
std::string JsonEsc(const std::string& s) {
    std::string o;
    for (unsigned char c : s) {
        switch (c) {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\r': o += "\\r"; break;
            case '\t': o += "\\t"; break;
            default:
                if (c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); o += b; }
                else o += (char)c;
        }
    }
    return o;
}
std::string XmlEsc(const std::string& s) {
    std::string o;
    for (char c : s) {
        switch (c) {
            case '&': o += "&amp;"; break;
            case '<': o += "&lt;"; break;
            case '>': o += "&gt;"; break;
            case '"': o += "&quot;"; break;
            case '\'': o += "&apos;"; break;
            default: if ((unsigned char)c >= 0x20 || c == '\n') o += c;
        }
    }
    return o;
}
uint16_t R16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
uint32_t R32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}
uint64_t R64(const uint8_t* p) { return (uint64_t)R32(p) | ((uint64_t)R32(p + 4) << 32); }
void W16(uint8_t* p, uint16_t v) { p[0] = v & 0xFF; p[1] = (v >> 8) & 0xFF; }
void W32(uint8_t* p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = (v >> (8 * i)) & 0xFF; }
uint32_t Crc32(const uint8_t* data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int k = 0; k < 8; ++k)
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(crc & 1));
    }
    return crc ^ 0xFFFFFFFFu;
}
bool ReadAt(blk::IBlockDevice& dev, uint64_t off, void* buf, size_t len) {
    return dev.Read(off, buf, len, nullptr);
}
bool WriteAt(blk::IBlockDevice& dev, uint64_t off, const void* buf, size_t len) {
    return dev.Write(off, buf, len, nullptr);
}

// ------------------------------------------------------------- partitions
struct Partition {
    uint64_t off = 0, size = 0;
    bool is_esp = false;
    bool gpt = false;
    uint64_t entry_off = 0; // GPT entry / MBR entry offset in overlay
    std::string kind;       // "gpt" | "mbr" | "superfloppy"
};
const uint8_t kEspGuid[16] = {0x28,0x73,0x2A,0xC1,0x1F,0xF8,0xD2,0x11,
                              0xBA,0x4B,0x00,0xA0,0xC9,0x3E,0xC9,0x3B};

std::vector<Partition> ListPartitions(blk::IBlockDevice& dev) {
    std::vector<Partition> out;
    uint8_t hdr[512]{};
    if (ReadAt(dev, 512, hdr, 512) && std::memcmp(hdr, "EFI PART", 8) == 0) {
        uint64_t entries_lba = R64(hdr + 72);
        uint32_t count = R32(hdr + 80);
        uint32_t entry_size = R32(hdr + 84);
        if (entry_size >= 128 && count > 0 && count <= 1024) {
            for (uint32_t i = 0; i < count; ++i) {
                uint64_t eoff = entries_lba * 512 + (uint64_t)i * entry_size;
                uint8_t e[128]{};
                if (!ReadAt(dev, eoff, e, 128)) break;
                bool zero = true;
                for (int k = 0; k < 16; ++k) if (e[k]) zero = false;
                if (zero) continue;
                uint64_t first = R64(e + 32), last = R64(e + 40);
                if (last < first) continue;
                Partition p;
                p.off = first * 512;
                p.size = (last - first + 1) * 512;
                p.is_esp = std::memcmp(e, kEspGuid, 16) == 0;
                p.gpt = true;
                p.entry_off = eoff;
                p.kind = "gpt";
                out.push_back(p);
            }
        }
        if (!out.empty()) return out;
    }
    uint8_t mbr[512]{};
    if (ReadAt(dev, 0, mbr, 512) && mbr[510] == 0x55 && mbr[511] == 0xAA) {
        // Detect unpartitioned FAT12/16/32 superfloppy images (such as El Torito
        // efisys.img) whose boot-sector error strings occupy bytes 446..509.
        bool looks_like_fat_bpb = false;
        if (mbr[0] == 0xEB || mbr[0] == 0xE9) {
            uint16_t bps = R16(mbr + 11);
            uint8_t spc = mbr[13];
            uint16_t rsvd = R16(mbr + 14);
            uint8_t nfats = mbr[16];
            uint32_t tot = R16(mbr + 19) ? R16(mbr + 19) : R32(mbr + 32);
            uint32_t fsz = R16(mbr + 22) ? R16(mbr + 22) : R32(mbr + 36);
            if ((bps == 512 || bps == 1024 || bps == 2048 || bps == 4096) &&
                spc && (spc & (spc - 1)) == 0 && rsvd && nfats >= 1 && nfats <= 2 &&
                tot > rsvd && fsz > 0) {
                looks_like_fat_bpb = true;
            }
        }
        if (!looks_like_fat_bpb) {
            for (int i = 0; i < 4; ++i) {
                const uint8_t* e = mbr + 446 + i * 16;
                if (e[4] == 0) continue;
                if (e[0] != 0x00 && e[0] != 0x80) continue;
                uint32_t lba = R32(e + 8), secs = R32(e + 12);
                if (!lba || !secs) continue;
                if ((uint64_t)lba * 512 >= dev.SizeBytes()) continue;
                Partition p;
                p.off = (uint64_t)lba * 512;
                p.size = (uint64_t)secs * 512;
                p.is_esp = e[4] == 0xEF;
                p.entry_off = 446 + (uint64_t)i * 16;
                p.kind = "mbr";
                out.push_back(p);
            }
        }
    }
    if (out.empty()) {
        Partition p; p.off = 0; p.size = dev.SizeBytes(); p.kind = "superfloppy";
        out.push_back(p);
    }
    return out;
}

// ---------------------------------------------------------------- FAT vols
struct FatVol {
    Partition part;
    uint32_t bps = 512, spc = 1, rsvd = 1, nfats = 2, root_ent = 0;
    uint32_t fat_sz = 0, root_clus = 2, total_secs = 0;
    uint64_t fat_off = 0, root_off = 0, data_off = 0;
    uint32_t cluster_bytes = 512;
    uint32_t cluster_count = 0;
    int fat_bits = 32; // 12/16/32
    bool valid = false;
};

bool ParseFat(blk::IBlockDevice& dev, const Partition& part, FatVol* out) {
    uint8_t b[512]{};
    if (!ReadAt(dev, part.off, b, 512)) return false;
    if (!(b[0] == 0xEB || b[0] == 0xE9)) return false;
    FatVol v;
    v.part = part;
    v.bps = R16(b + 11);
    if (v.bps != 512 && v.bps != 1024 && v.bps != 2048 && v.bps != 4096) return false;
    v.spc = b[13];
    if (!v.spc || (v.spc & (v.spc - 1))) return false;
    v.rsvd = R16(b + 14);
    v.nfats = b[16];
    v.root_ent = R16(b + 17);
    v.total_secs = R16(b + 19) ? R16(b + 19) : R32(b + 32);
    v.fat_sz = R16(b + 22) ? R16(b + 22) : R32(b + 36);
    v.root_clus = R32(b + 44);
    if (!v.rsvd || !v.nfats || !v.fat_sz || !v.total_secs) return false;
    uint64_t root_secs = ((uint64_t)v.root_ent * 32 + v.bps - 1) / v.bps;
    uint64_t data_secs = v.total_secs - (v.rsvd + (uint64_t)v.nfats * v.fat_sz + root_secs);
    v.cluster_count = (uint32_t)(data_secs / v.spc);
    v.fat_bits = v.cluster_count < 4085 ? 12 : (v.cluster_count < 65525 ? 16 : 32);
    v.fat_off = part.off + (uint64_t)v.rsvd * v.bps;
    v.root_off = part.off + ((uint64_t)v.rsvd + (uint64_t)v.nfats * v.fat_sz) * v.bps;
    v.data_off = v.root_off + root_secs * v.bps;
    v.cluster_bytes = v.spc * v.bps;
    v.valid = true;
    *out = v;
    return true;
}

uint64_t ClusterOff(const FatVol& v, uint32_t clus) {
    return v.data_off + (uint64_t)(clus - 2) * v.cluster_bytes;
}
uint32_t FatNext(blk::IBlockDevice& dev, const FatVol& v, uint32_t clus) {
    if (v.fat_bits == 32) {
        uint8_t b[4]{}; if (!ReadAt(dev, v.fat_off + (uint64_t)clus * 4, b, 4)) return 0x0FFFFFFF;
        return R32(b) & 0x0FFFFFFF;
    }
    if (v.fat_bits == 16) {
        uint8_t b[2]{}; if (!ReadAt(dev, v.fat_off + (uint64_t)clus * 2, b, 2)) return 0xFFFF;
        return R16(b);
    }
    uint64_t off = v.fat_off + clus + clus / 2;
    uint8_t b[2]{}; if (!ReadAt(dev, off, b, 2)) return 0xFFF;
    uint16_t val = R16(b);
    return (clus & 1) ? (val >> 4) : (val & 0xFFF);
}
bool FatSet(blk::IBlockDevice& dev, const FatVol& v, uint32_t clus, uint32_t value) {
    bool ok = true;
    for (uint32_t f = 0; f < v.nfats; ++f) {
        uint64_t fat = v.fat_off + (uint64_t)f * v.fat_sz * v.bps;
        if (v.fat_bits == 32) {
            uint8_t b[4]{}; ReadAt(dev, fat + (uint64_t)clus * 4, b, 4);
            W32(b, (R32(b) & 0xF0000000u) | (value & 0x0FFFFFFF));
            ok &= WriteAt(dev, fat + (uint64_t)clus * 4, b, 4);
        } else if (v.fat_bits == 16) {
            uint8_t b[2]; W16(b, (uint16_t)value);
            ok &= WriteAt(dev, fat + (uint64_t)clus * 2, b, 2);
        } else {
            uint64_t off = fat + clus + clus / 2;
            uint8_t b[2]{}; ReadAt(dev, off, b, 2);
            uint16_t cur = R16(b);
            cur = (clus & 1) ? (uint16_t)((cur & 0x000F) | (value << 4))
                             : (uint16_t)((cur & 0xF000) | (value & 0xFFF));
            W16(b, cur);
            ok &= WriteAt(dev, off, b, 2);
        }
    }
    return ok;
}
uint32_t FatEoc(const FatVol& v) {
    return v.fat_bits == 32 ? 0x0FFFFFFF : v.fat_bits == 16 ? 0xFFFF : 0xFFF;
}
std::vector<uint32_t> ClusterChain(blk::IBlockDevice& dev, const FatVol& v,
                                   uint32_t first, size_t cap = 1048576) {
    std::vector<uint32_t> chain;
    std::set<uint32_t> seen;
    uint32_t c = first;
    while (c >= 2 && c < v.cluster_count + 2 && chain.size() < cap &&
           !seen.count(c)) {
        seen.insert(c);
        chain.push_back(c);
        uint32_t nxt = FatNext(dev, v, c);
        if (nxt >= FatEoc(v) - 8) break;
        c = nxt;
    }
    return chain;
}

struct FatFile {
    std::string path; // "EFI/Microsoft/Boot/BCD"
    std::string name;
    uint32_t size = 0;
    uint32_t first_cluster = 0;
    bool is_dir = false;
    uint64_t entry_off = 0;
    std::vector<uint64_t> lfn_entry_offs;
};

std::string ShortName(const uint8_t* e) {
    std::string nm((const char*)e, 8), ex((const char*)e + 8, 3);
    if ((uint8_t)nm[0] == 0x05) nm[0] = (char)0xE5;
    auto trim = [](std::string s) {
        while (!s.empty() && s.back() == ' ') s.pop_back();
        return s;
    };
    nm = trim(nm); ex = trim(ex);
    // NT lowercase flags (byte 12): bit3 = base lower, bit4 = ext lower.
    if (e[12] & 0x08) nm = Lower(nm);
    if (e[12] & 0x10) ex = Lower(ex);
    return ex.empty() ? nm : nm + "." + ex;
}

void WalkFatDir(blk::IBlockDevice& dev, const FatVol& v, uint32_t dir_cluster,
                bool is_root_region, const std::string& prefix, int depth,
                std::vector<FatFile>& out) {
    if (depth > 8 || out.size() > 20000) return;
    std::vector<std::pair<uint64_t, std::vector<uint8_t>>> chunks; // (off, bytes)
    if (is_root_region) {
        size_t bytes = (size_t)v.root_ent * 32;
        std::vector<uint8_t> buf(bytes);
        if (!ReadAt(dev, v.root_off, buf.data(), bytes)) return;
        chunks.push_back({v.root_off, std::move(buf)});
    } else {
        for (uint32_t c : ClusterChain(dev, v, dir_cluster, 4096)) {
            std::vector<uint8_t> buf(v.cluster_bytes);
            if (!ReadAt(dev, ClusterOff(v, c), buf.data(), buf.size())) break;
            chunks.push_back({ClusterOff(v, c), std::move(buf)});
        }
    }
    std::string lfn;
    std::vector<uint64_t> lfn_offs;
    for (auto& [base_off, buf] : chunks) {
        for (size_t i = 0; i + 32 <= buf.size(); i += 32) {
            const uint8_t* e = buf.data() + i;
            uint64_t eoff = base_off + i;
            if (e[0] == 0x00) return;
            if (e[0] == 0xE5) { lfn.clear(); lfn_offs.clear(); continue; }
            if (e[11] == 0x0F) { // LFN entry
                std::string part;
                auto add16 = [&](int off, int n) {
                    for (int k = 0; k < n; ++k) {
                        uint16_t ch = R16(e + off + k * 2);
                        if (ch == 0 || ch == 0xFFFF) return;
                        part += ch < 128 ? (char)ch : '?';
                    }
                };
                add16(1, 5); add16(14, 6); add16(28, 2);
                lfn = part + lfn;
                lfn_offs.push_back(eoff);
                continue;
            }
            if (e[11] & 0x08) { lfn.clear(); lfn_offs.clear(); continue; } // volume label
            std::string name = lfn.empty() ? ShortName(e) : lfn;
            std::vector<uint64_t> my_lfn = lfn_offs;
            lfn.clear(); lfn_offs.clear();
            if (name == "." || name == "..") continue;
            FatFile f;
            f.name = name;
            f.path = prefix.empty() ? name : prefix + "/" + name;
            f.is_dir = (e[11] & 0x10) != 0;
            f.size = R32(e + 28);
            f.first_cluster = R16(e + 26) | ((uint32_t)R16(e + 20) << 16);
            f.entry_off = eoff;
            f.lfn_entry_offs = my_lfn;
            out.push_back(f);
            if (f.is_dir && f.first_cluster >= 2)
                WalkFatDir(dev, v, f.first_cluster, false, f.path, depth + 1, out);
            if (out.size() > 20000) return;
        }
    }
}

std::vector<FatFile> ListFatFiles(blk::IBlockDevice& dev, const FatVol& v) {
    std::vector<FatFile> out;
    if (v.fat_bits == 32)
        WalkFatDir(dev, v, v.root_clus, false, "", 0, out);
    else
        WalkFatDir(dev, v, 0, true, "", 0, out);
    return out;
}

const FatFile* FindFatFile(const std::vector<FatFile>& files, const std::string& path) {
    std::string want = Lower(path);
    for (auto& f : files)
        if (!f.is_dir && Lower(f.path) == want) return &f;
    return nullptr;
}

bool ReadFatFile(blk::IBlockDevice& dev, const FatVol& v, const FatFile& f,
                 std::vector<uint8_t>* out, size_t cap = 64u * 1024 * 1024) {
    size_t want = std::min<size_t>(f.size, cap);
    out->assign(want, 0);
    size_t done = 0;
    for (uint32_t c : ClusterChain(dev, v, f.first_cluster)) {
        if (done >= want) break;
        size_t n = std::min<size_t>(v.cluster_bytes, want - done);
        if (!ReadAt(dev, ClusterOff(v, c), out->data() + done, n)) return false;
        done += n;
    }
    out->resize(done);
    return true;
}

// Find the ESP volume: GPT ESP type first, else a FAT volume with EFI/Boot.
bool FindEspVolume(blk::IBlockDevice& dev, FatVol* out, std::vector<FatFile>* files) {
    auto parts = ListPartitions(dev);
    for (auto& p : parts) {
        FatVol v;
        if (p.is_esp && ParseFat(dev, p, &v)) {
            *out = v;
            if (files) *files = ListFatFiles(dev, v);
            return true;
        }
    }
    for (auto& p : parts) {
        FatVol v;
        if (!ParseFat(dev, p, &v)) continue;
        auto fs = ListFatFiles(dev, v);
        for (auto& f : fs) {
            std::string lp = Lower(f.path);
            if (lp.rfind("efi/boot", 0) == 0 || lp.rfind("efi/microsoft", 0) == 0) {
                *out = v;
                if (files) *files = fs;
                return true;
            }
        }
    }
    // Check ISO9660 El Torito platform 0xEF embedded FAT EFI System Partition image.
    auto et = fwboot::ParseElTorito([&dev](uint64_t lba2048, uint8_t* out2048) {
        return ReadAt(dev, lba2048 * 2048ULL, out2048, 2048);
    });
    if (et.efi_found && et.efi.load_lba > 0) {
        Partition p;
        p.off = (uint64_t)et.efi.load_lba * 2048ULL;
        p.size = (p.off < dev.SizeBytes()) ? (dev.SizeBytes() - p.off) : 0;
        p.is_esp = true;
        p.kind = "eltorito-efi";
        FatVol v;
        if (p.size >= 512 && ParseFat(dev, p, &v)) {
            *out = v;
            if (files) *files = ListFatFiles(dev, v);
            return true;
        }
    }
    return false;
}

FaultResult DeleteEspFile(blk::IBlockDevice& dev, const std::string& path,
                          const char* what) {
    FatVol v; std::vector<FatFile> files;
    if (!FindEspVolume(dev, &v, &files))
        return {false, false, std::string("no FAT ESP volume found; cannot delete ") + what};
    const FatFile* f = FindFatFile(files, path);
    if (!f)
        return {false, false, std::string(what) + " not found on ESP at " + path +
                              " (nothing changed)"};
    uint8_t del = 0xE5;
    bool ok = WriteAt(dev, f->entry_off, &del, 1);
    for (uint64_t o : f->lfn_entry_offs) ok &= WriteAt(dev, o, &del, 1);
    return {ok, false,
            std::string("deleted ") + path + " in the overlay ESP directory "
            "(base disk untouched; clusters left allocated so it is recoverable "
            "from the kept overlay)"};
}
FaultResult CorruptEspFile(blk::IBlockDevice& dev, const std::string& path,
                           const char* what) {
    FatVol v; std::vector<FatFile> files;
    if (!FindEspVolume(dev, &v, &files))
        return {false, false, std::string("no FAT ESP volume found; cannot corrupt ") + what};
    const FatFile* f = FindFatFile(files, path);
    if (!f)
        return {false, false, std::string(what) + " not found on ESP at " + path +
                              " (nothing changed)"};
    auto chain = ClusterChain(dev, v, f->first_cluster);
    if (chain.empty())
        return {false, false, std::string(what) + " has no data clusters to corrupt"};
    std::vector<uint8_t> junk(4096);
    for (size_t i = 0; i < junk.size(); ++i) junk[i] = (uint8_t)(0xDE ^ (i & 0xFF));
    size_t total = std::min<size_t>(std::max<uint32_t>(f->size, 1), 4096);
    bool ok = WriteAt(dev, ClusterOff(v, chain[0]), junk.data(),
                      std::min<size_t>(total, v.cluster_bytes));
    return {ok, false,
            "corrupted first " + std::to_string(total) + " byte(s) of " + path +
            " in the overlay only (base disk untouched)"};
}


// ---------------------------------------------------------------- NTFS vols
// Read-only NTFS parser (v2.7.0) for log extraction, plus same-length
// rename edits through the CoW overlay for the storage-driver / CiPolicy
// faults. Parses: boot sector/BPB, $MFT (incl. fragmented $MFT data runs),
// MFT records with fixup, resident + non-resident $DATA (data runs, sparse
// holes, $ATTRIBUTE_LIST extension records), $FILE_NAME, and directory
// indexes ($INDEX_ROOT resident + $INDEX_ALLOCATION INDX blocks).
// Compressed/encrypted/reparse files are reported, never guessed at.
// Nothing here mounts a volume read-write: extraction only reads, and
// fault renames write only through the overlay device handed in.
struct NtfsVol {
    Partition part;
    uint32_t bps = 512;
    uint64_t cluster_bytes = 4096;
    uint64_t mft_off = 0;          // absolute offset of MFT record 0
    uint32_t record_size = 1024;
    uint32_t index_record_size = 4096;
    // $MFT's own $DATA runs: (start cluster, length clusters) in VCN order.
    std::vector<std::pair<int64_t, uint64_t>> mft_runs;
    bool valid = false;
};

bool ParseNtfs(blk::IBlockDevice& dev, const Partition& part, NtfsVol* out) {
    uint8_t b[512]{};
    if (!ReadAt(dev, part.off, b, 512)) return false;
    if (std::memcmp(b + 3, "NTFS    ", 8) != 0) return false;
    NtfsVol v;
    v.part = part;
    v.bps = R16(b + 11);
    if (v.bps != 512 && v.bps != 1024 && v.bps != 2048 && v.bps != 4096)
        return false;
    uint8_t spc = b[13];
    if (spc == 0) return false;
    if (spc > 0x80) v.cluster_bytes = 1ull << (256 - spc);
    else v.cluster_bytes = (uint64_t)v.bps * spc;
    if (v.cluster_bytes < 512 || v.cluster_bytes > 64ull * 1024 * 1024)
        return false;
    uint64_t mft_lcn = R64(b + 48);
    v.mft_off = part.off + mft_lcn * v.cluster_bytes;
    int8_t cpr = (int8_t)b[64]; // clusters per MFT record (signed)
    v.record_size = cpr < 0 ? (1u << (-cpr))
                            : (uint32_t)(cpr * v.cluster_bytes);
    int8_t cpi = (int8_t)b[68]; // clusters per index record
    v.index_record_size = cpi < 0 ? (1u << (-cpi))
                                  : (uint32_t)(cpi * v.cluster_bytes);
    if (v.record_size < 512 || v.record_size > 65536) return false;
    v.valid = true;
    *out = v;
    return true;
}

// Decode an NTFS runlist into (start cluster or -1 for sparse hole,
// length clusters) pairs in VCN order.
std::vector<std::pair<int64_t, uint64_t>> DecodeRuns(const uint8_t* p,
                                                     size_t avail) {
    std::vector<std::pair<int64_t, uint64_t>> runs;
    int64_t cur = 0;
    size_t i = 0;
    while (i < avail && p[i] != 0) {
        uint8_t hdr = p[i++];
        int len_sz = hdr & 0x0F, off_sz = hdr >> 4;
        if (len_sz == 0 || i + len_sz + off_sz > avail) break;
        uint64_t len = 0;
        for (int k = 0; k < len_sz; ++k) len |= (uint64_t)p[i + k] << (8 * k);
        i += len_sz;
        if (off_sz == 0) {
            runs.push_back({-1, len}); // sparse hole
        } else {
            int64_t delta = 0;
            for (int k = 0; k < off_sz; ++k)
                delta |= (int64_t)p[i + k] << (8 * k);
            if (p[i + off_sz - 1] & 0x80)
                delta -= (int64_t)1 << (8 * off_sz);
            i += off_sz;
            cur += delta;
            runs.push_back({cur, len});
        }
    }
    return runs;
}

// Read bytes at a VCN-mapped position through decoded runs.
bool ReadViaRuns(blk::IBlockDevice& dev, const NtfsVol& v,
                 const std::vector<std::pair<int64_t, uint64_t>>& runs,
                 uint64_t byte_off, uint8_t* buf, size_t len) {
    size_t done = 0;
    uint64_t vcn_base = 0; // clusters covered before current run
    for (auto& [lcn, clen] : runs) {
        uint64_t run_bytes = clen * v.cluster_bytes;
        uint64_t run_start = vcn_base * v.cluster_bytes;
        vcn_base += clen;
        if (byte_off + len <= run_start || byte_off >= run_start + run_bytes)
            continue;
        uint64_t within = byte_off > run_start ? byte_off - run_start : 0;
        size_t skip = (size_t)(run_start + within - byte_off);
        size_t n = (size_t)std::min<uint64_t>(run_bytes - within,
                                              len - skip);
        if (lcn < 0) {
            std::memset(buf + skip, 0, n); // sparse hole reads as zeros
        } else {
            uint64_t abs = v.part.off + (uint64_t)lcn * v.cluster_bytes + within;
            if (!ReadAt(dev, abs, buf + skip, n)) return false;
        }
        done += n;
        if (done >= len) return true;
    }
    return done >= len;
}

struct NtfsAttr {
    uint32_t type = 0;
    bool nonresident = false;
    uint16_t flags = 0; // 0x0001 compressed, 0x4000 encrypted, 0x8000 sparse
    uint16_t id = 0;
    std::string name;   // attribute name ("" = unnamed)
    // resident
    uint32_t value_len = 0;
    uint32_t value_off = 0; // within record
    // nonresident
    uint64_t lowest_vcn = 0, highest_vcn = 0;
    uint64_t real_size = 0, init_size = 0;
    std::vector<std::pair<int64_t, uint64_t>> runs;
    uint32_t hdr_off = 0; // attribute header offset within record
};

struct NtfsRecord {
    uint64_t number = 0;
    uint64_t abs_off = 0; // absolute offset of record start (overlay view)
    bool in_use = false, is_dir = false;
    std::vector<uint8_t> raw; // fixup-applied copy
    std::vector<NtfsAttr> attrs;
    bool valid = false;
};

// Apply NTFS fixup (update sequence array) in-place on a record/block.
bool ApplyFixup(uint8_t* rec, size_t len, uint32_t bps) {
    if (len < 8) return false;
    uint16_t usa_off = R16(rec + 4);
    uint16_t usa_count = R16(rec + 6);
    if (usa_off + usa_count * 2 > len || usa_count == 0) return false;
    uint16_t usn = R16(rec + usa_off);
    for (uint32_t i = 1; i < usa_count; ++i) {
        size_t pos = (size_t)i * bps - 2;
        if (pos + 2 > len) break;
        if (R16(rec + pos) != usn) return false; // torn/corrupt record
        W16(rec + pos, R16(rec + usa_off + i * 2));
    }
    return true;
}

std::vector<NtfsAttr> ParseNtfsAttrs(const uint8_t* rec, size_t len) {
    std::vector<NtfsAttr> out;
    if (len < 0x38) return out;
    uint32_t off = R16(rec + 20); // first attribute offset
    while (off + 16 <= len) {
        uint32_t type = R32(rec + off);
        if (type == 0xFFFFFFFF) break;
        uint32_t alen = R32(rec + off + 4);
        if (alen < 16 || off + alen > len) break;
        NtfsAttr a;
        a.type = type;
        a.nonresident = rec[off + 8] != 0;
        uint8_t name_len = rec[off + 9];
        uint16_t name_off = R16(rec + off + 10);
        a.flags = R16(rec + off + 12);
        a.id = R16(rec + off + 14);
        a.hdr_off = off;
        for (int k = 0; k < name_len; ++k) {
            uint32_t p = off + name_off + k * 2;
            if (p + 2 > off + alen) break;
            uint16_t ch = R16(rec + p);
            a.name += ch < 128 ? (char)ch : '?';
        }
        if (!a.nonresident && alen >= 24) {
            a.value_len = R32(rec + off + 16);
            a.value_off = R16(rec + off + 20);
            a.real_size = a.value_len;
            a.init_size = a.value_len;
        } else if (a.nonresident && alen >= 64) {
            a.lowest_vcn = R64(rec + off + 16);
            a.highest_vcn = R64(rec + off + 24);
            uint16_t runs_off = R16(rec + off + 32);
            a.real_size = R64(rec + off + 48);
            a.init_size = R64(rec + off + 56);
            if (runs_off < alen)
                a.runs = DecodeRuns(rec + off + runs_off, alen - runs_off);
        }
        out.push_back(std::move(a));
        off += alen;
    }
    return out;
}

// Absolute offset of MFT record N via $MFT runs (record 0 bootstraps).
uint64_t NtfsRecordOff(const NtfsVol& v, uint64_t number) {
    uint64_t byte_off = number * v.record_size;
    if (v.mft_runs.empty()) return v.mft_off + byte_off;
    uint64_t vcn_base = 0;
    for (auto& [lcn, clen] : v.mft_runs) {
        uint64_t run_bytes = clen * v.cluster_bytes;
        uint64_t run_start = vcn_base * v.cluster_bytes;
        vcn_base += clen;
        if (byte_off >= run_start && byte_off < run_start + run_bytes) {
            if (lcn < 0) return 0;
            return v.part.off + (uint64_t)lcn * v.cluster_bytes +
                   (byte_off - run_start);
        }
    }
    return 0;
}

bool ReadNtfsRecord(blk::IBlockDevice& dev, const NtfsVol& v,
                    uint64_t number, NtfsRecord* out) {
    uint64_t off = NtfsRecordOff(v, number);
    if (!off && number != 0) return false;
    if (number == 0) off = v.mft_off;
    NtfsRecord r;
    r.number = number;
    r.abs_off = off;
    r.raw.assign(v.record_size, 0);
    if (!ReadAt(dev, off, r.raw.data(), r.raw.size())) return false;
    if (std::memcmp(r.raw.data(), "FILE", 4) != 0) return false;
    if (!ApplyFixup(r.raw.data(), r.raw.size(), v.bps)) return false;
    uint16_t rec_flags = R16(r.raw.data() + 22);
    r.in_use = (rec_flags & 1) != 0;
    r.is_dir = (rec_flags & 2) != 0;
    r.attrs = ParseNtfsAttrs(r.raw.data(), r.raw.size());
    r.valid = true;
    *out = std::move(r);
    return true;
}

// Bootstrap $MFT runs from record 0 so fragmented MFTs resolve.
bool NtfsBootstrap(blk::IBlockDevice& dev, NtfsVol* v) {
    NtfsRecord r0;
    if (!ReadNtfsRecord(dev, *v, 0, &r0)) return false;
    for (auto& a : r0.attrs)
        if (a.type == 0x80 && a.name.empty() && a.nonresident) {
            v->mft_runs = a.runs;
            return true;
        }
    return false;
}

std::string Utf16ToUtf8Lossy(const uint8_t* p, size_t chars) {
    std::string o;
    for (size_t i = 0; i < chars; ++i) {
        uint16_t ch = R16(p + i * 2);
        if (ch == 0) break;
        if (ch < 0x80) o += (char)ch;
        else if (ch < 0x800) {
            o += (char)(0xC0 | (ch >> 6));
            o += (char)(0x80 | (ch & 0x3F));
        } else {
            o += (char)(0xE0 | (ch >> 12));
            o += (char)(0x80 | ((ch >> 6) & 0x3F));
            o += (char)(0x80 | (ch & 0x3F));
        }
    }
    return o;
}

struct NtfsEntry {
    std::string path; // "Windows/System32/drivers/storahci.sys"
    std::string name;
    uint64_t record = 0;
    bool is_dir = false;
    // Rename-edit locations (overlay faults): absolute offset of the
    // UTF-16 name inside the directory index entry, and inside the
    // file's own $FILE_NAME attribute. 0 = unknown.
    uint64_t index_name_abs = 0;
    uint32_t index_name_chars = 0;
};

// Parse one index-entry block (entries area) appending child entries.
// `abs_base` = absolute offset corresponding to buf[0] in overlay view,
// used to record rename-edit locations (0 when unknown).
void ParseNtfsIndexEntries(const uint8_t* buf, size_t len, uint64_t abs_base,
                           const std::string& prefix,
                           std::vector<NtfsEntry>* children,
                           std::vector<uint64_t>* subnode_vcns) {
    size_t off = 0;
    while (off + 16 <= len) {
        uint64_t ref = R64(buf + off) & 0xFFFFFFFFFFFFull;
        uint16_t elen = R16(buf + off + 8);
        uint16_t slen = R16(buf + off + 10);
        uint16_t eflags = R16(buf + off + 12);
        if (elen < 16 || off + elen > len) break;
        if ((eflags & 1) && elen >= 24)
            subnode_vcns->push_back(R64(buf + off + elen - 8));
        if (eflags & 2) break; // last entry marker (may carry a subnode)
        // Stream is a $FILE_NAME: parent(8) times(32) alloc(8) real(8)
        // flags(4) reparse(4) name_len(1) namespace(1) name...
        if (slen >= 66 && off + 16 + slen <= len) {
            const uint8_t* fn = buf + off + 16;
            uint8_t nlen = fn[64];
            uint8_t ns = fn[65];
            if (66 + (size_t)nlen * 2 <= slen && ns != 2 /*not DOS-only*/) {
                std::string name = Utf16ToUtf8Lossy(fn + 66, nlen);
                if (name != "." && name != ".." && !name.empty()) {
                    NtfsEntry e;
                    e.name = name;
                    e.path = prefix.empty() ? name : prefix + "/" + name;
                    e.record = ref;
                    e.is_dir = (R32(fn + 56) & 0x10000000) != 0;
                    if (abs_base)
                        e.index_name_abs = abs_base + off + 16 + 66;
                    e.index_name_chars = nlen;
                    children->push_back(e);
                }
            }
        }
        off += elen;
    }
}

// List a directory's children via $INDEX_ROOT + $INDEX_ALLOCATION.
std::vector<NtfsEntry> ListNtfsDir(blk::IBlockDevice& dev, const NtfsVol& v,
                                   const NtfsRecord& dir,
                                   const std::string& prefix) {
    std::vector<NtfsEntry> children;
    std::vector<uint64_t> subnodes;
    const NtfsAttr* alloc = nullptr;
    for (auto& a : dir.attrs) {
        if (a.type == 0x90 && Lower(a.name) == "$i30" && !a.nonresident) {
            const uint8_t* val = dir.raw.data() + a.hdr_off + a.value_off;
            if (a.value_len >= 32 && R32(val) == 0x30) {
                uint32_t entries_off = R32(val + 16);
                uint32_t entries_len = R32(val + 20);
                size_t start = 16 + entries_off;
                if (start < a.value_len) {
                    size_t n = std::min<size_t>(entries_len,
                                                a.value_len - start);
                    uint64_t abs = dir.abs_off + a.hdr_off + a.value_off + start;
                    ParseNtfsIndexEntries(val + start, n, abs, prefix,
                                          &children, &subnodes);
                }
            }
        }
        if (a.type == 0xA0 && Lower(a.name) == "$i30" && a.nonresident)
            alloc = &a;
    }
    if (alloc && !subnodes.empty()) {
        std::set<uint64_t> seen;
        std::vector<uint64_t> queue = subnodes;
        while (!queue.empty() && seen.size() < 4096) {
            uint64_t vcn = queue.back();
            queue.pop_back();
            if (!seen.insert(vcn).second) continue;
            std::vector<uint8_t> blk(v.index_record_size, 0);
            uint64_t byte_off = vcn * v.cluster_bytes;
            if (!ReadViaRuns(dev, v, alloc->runs, byte_off, blk.data(),
                             blk.size()))
                continue;
            if (std::memcmp(blk.data(), "INDX", 4) != 0) continue;
            // Absolute offset of this INDX block (for rename edits):
            // resolve through runs when contiguous in one run.
            uint64_t abs_base = 0;
            {
                uint64_t vb = 0;
                for (auto& [lcn, clen] : alloc->runs) {
                    uint64_t rb = clen * v.cluster_bytes;
                    if (byte_off >= vb * v.cluster_bytes &&
                        byte_off < vb * v.cluster_bytes + rb && lcn >= 0)
                        abs_base = v.part.off +
                                   (uint64_t)lcn * v.cluster_bytes +
                                   (byte_off - vb * v.cluster_bytes);
                    vb += clen;
                }
            }
            if (!ApplyFixup(blk.data(), blk.size(), v.bps)) continue;
            uint32_t entries_off = R32(blk.data() + 24);
            uint32_t entries_len = R32(blk.data() + 28);
            size_t start = 24 + entries_off;
            if (start >= blk.size()) continue;
            size_t n = std::min<size_t>(entries_len, blk.size() - start);
            std::vector<uint64_t> more;
            ParseNtfsIndexEntries(blk.data() + start, n,
                                  abs_base ? abs_base + start : 0, prefix,
                                  &children, &more);
            queue.insert(queue.end(), more.begin(), more.end());
        }
    }
    // Dedupe (Win32 + Win32&DOS entries can repeat a name).
    std::vector<NtfsEntry> uniq;
    std::set<std::string> seen_names;
    for (auto& e : children)
        if (seen_names.insert(Lower(e.path)).second) uniq.push_back(e);
    return uniq;
}

void WalkNtfsDir(blk::IBlockDevice& dev, const NtfsVol& v, uint64_t rec_no,
                 const std::string& prefix, int depth,
                 std::set<uint64_t>& visited_dirs,
                 std::vector<NtfsEntry>& out) {
    if (depth > 10 || out.size() > 50000) return;
    if (!visited_dirs.insert(rec_no).second) return;
    NtfsRecord dir;
    if (!ReadNtfsRecord(dev, v, rec_no, &dir) || !dir.in_use) return;
    for (auto& e : ListNtfsDir(dev, v, dir, prefix)) {
        out.push_back(e);
        if (e.is_dir)
            WalkNtfsDir(dev, v, e.record, e.path, depth + 1, visited_dirs,
                        out);
        if (out.size() > 50000) return;
    }
}

std::vector<NtfsEntry> ListNtfsFiles(blk::IBlockDevice& dev, NtfsVol& v) {
    std::vector<NtfsEntry> out;
    if (!NtfsBootstrap(dev, &v)) return out;
    std::set<uint64_t> visited;
    WalkNtfsDir(dev, v, 5, "", 0, visited, out); // record 5 = root "."
    return out;
}

// Collect unnamed $DATA attribute segments, following $ATTRIBUTE_LIST.
std::vector<std::pair<NtfsRecord, NtfsAttr>> NtfsDataSegments(
    blk::IBlockDevice& dev, const NtfsVol& v, const NtfsRecord& base) {
    std::vector<std::pair<NtfsRecord, NtfsAttr>> segs;
    const NtfsAttr* attr_list = nullptr;
    for (auto& a : base.attrs) {
        if (a.type == 0x80 && a.name.empty()) segs.push_back({base, a});
        if (a.type == 0x20) attr_list = &a;
    }
    if (attr_list) {
        std::vector<uint8_t> list;
        if (!attr_list->nonresident) {
            const uint8_t* val =
                base.raw.data() + attr_list->hdr_off + attr_list->value_off;
            list.assign(val, val + attr_list->value_len);
        } else {
            list.assign((size_t)std::min<uint64_t>(attr_list->real_size,
                                                   1024 * 1024), 0);
            ReadViaRuns(dev, v, attr_list->runs, 0, list.data(), list.size());
        }
        size_t off = 0;
        std::set<uint64_t> ext_records;
        while (off + 26 <= list.size()) {
            uint32_t type = R32(list.data() + off);
            uint16_t elen = R16(list.data() + off + 4);
            if (elen < 26 || off + elen > list.size()) break;
            uint64_t rec_no = R64(list.data() + off + 16) &
                              0xFFFFFFFFFFFFull;
            if (type == 0x80 && rec_no != base.number)
                ext_records.insert(rec_no);
            off += elen;
        }
        for (uint64_t rec_no : ext_records) {
            NtfsRecord ext;
            if (!ReadNtfsRecord(dev, v, rec_no, &ext)) continue;
            for (auto& a : ext.attrs)
                if (a.type == 0x80 && a.name.empty())
                    segs.push_back({ext, a});
        }
    }
    std::sort(segs.begin(), segs.end(),
              [](const auto& x, const auto& y) {
                  return x.second.lowest_vcn < y.second.lowest_vcn;
              });
    return segs;
}

// Read a file's unnamed $DATA (cap bytes). Returns false + note for
// compressed/encrypted/reparse data we honestly cannot decode.
bool ReadNtfsFile(blk::IBlockDevice& dev, const NtfsVol& v,
                  const NtfsEntry& e, std::vector<uint8_t>* out,
                  uint64_t* real_size, std::string* note,
                  size_t cap = 64u * 1024 * 1024) {
    NtfsRecord rec;
    if (!ReadNtfsRecord(dev, v, e.record, &rec) || !rec.in_use) {
        *note = "MFT record unreadable/inactive";
        return false;
    }
    for (auto& a : rec.attrs)
        if (a.type == 0xC0) { // $REPARSE_POINT
            *note = "reparse point (symlink/junction) - not followed";
            return false;
        }
    auto segs = NtfsDataSegments(dev, v, rec);
    if (segs.empty()) {
        *note = "no unnamed $DATA attribute";
        return false;
    }
    uint64_t total = 0;
    for (auto& [r, a] : segs) {
        if (a.flags & 0x0001) { *note = "NTFS-compressed data - unsupported"; return false; }
        if (a.flags & 0x4000) { *note = "NTFS-encrypted (EFS) data - unsupported"; return false; }
        total = std::max(total, a.real_size);
    }
    *real_size = total;
    size_t want = (size_t)std::min<uint64_t>(total, cap);
    out->assign(want, 0);
    for (auto& [r, a] : segs) {
        if (!a.nonresident) {
            const uint8_t* val = r.raw.data() + a.hdr_off + a.value_off;
            size_t n = std::min<size_t>(a.value_len, want);
            std::memcpy(out->data(), val, n);
            return true;
        }
        uint64_t seg_start = a.lowest_vcn * v.cluster_bytes;
        if (seg_start >= want) continue;
        size_t n = (size_t)std::min<uint64_t>(want - seg_start,
                                              a.init_size);
        if (n && !ReadViaRuns(dev, v, a.runs, 0, out->data() + seg_start, n)) {
            *note = "data runs unreadable";
            return false;
        }
    }
    return true;
}

// Find an NTFS volume that looks like a Windows install (has
// Windows/System32), else the first NTFS volume with any files.
bool FindNtfsWindowsVolume(blk::IBlockDevice& dev, NtfsVol* out,
                           std::vector<NtfsEntry>* files) {
    auto parts = ListPartitions(dev);
    NtfsVol fallback;
    std::vector<NtfsEntry> fallback_files;
    bool have_fallback = false;
    for (auto& p : parts) {
        NtfsVol v;
        if (!ParseNtfs(dev, p, &v)) continue;
        auto fs = ListNtfsFiles(dev, v);
        if (fs.empty()) continue;
        for (auto& e : fs) {
            std::string lp = Lower(e.path);
            if (lp == "windows/system32" ||
                lp.rfind("windows/system32/", 0) == 0) {
                *out = v;
                if (files) *files = fs;
                return true;
            }
        }
        if (!have_fallback) {
            fallback = v;
            fallback_files = fs;
            have_fallback = true;
        }
    }
    if (have_fallback) {
        *out = fallback;
        if (files) *files = fallback_files;
        return true;
    }
    return false;
}

// Same-length rename of an NTFS file through the overlay: last name
// character -> '_' in BOTH the directory index entry and the file's
// $FILE_NAME attribute(s). Lengths/offsets are unchanged, so no index
// restructuring is needed; the base disk is never written (overlay only).
FaultResult RenameNtfsFileLastChar(blk::IBlockDevice& dev, const NtfsVol& v,
                                   const NtfsEntry& e, const char* what) {
    if (!e.index_name_abs || e.index_name_chars == 0)
        return {false, false,
                std::string("cannot locate directory index entry for ") +
                e.path + " (nothing changed)"};
    NtfsRecord rec;
    if (!ReadNtfsRecord(dev, v, e.record, &rec))
        return {false, false,
                std::string("cannot read MFT record for ") + e.path};
    uint8_t under[2] = {'_', 0};
    bool ok = WriteAt(dev, e.index_name_abs +
                               (uint64_t)(e.index_name_chars - 1) * 2,
                      under, 2);
    int renamed_attrs = 0;
    for (auto& a : rec.attrs) {
        if (a.type != 0x30 || a.nonresident) continue;
        const uint8_t* val = rec.raw.data() + a.hdr_off + a.value_off;
        if (a.value_len < 66) continue;
        uint8_t nlen = val[64];
        std::string nm = Utf16ToUtf8Lossy(val + 66, nlen);
        if (Lower(nm) != Lower(e.name)) continue;
        uint64_t abs = rec.abs_off + a.hdr_off + a.value_off + 66 +
                       (uint64_t)(nlen - 1) * 2;
        ok &= WriteAt(dev, abs, under, 2);
        renamed_attrs++;
    }
    if (!ok || renamed_attrs == 0)
        return {false, false,
                std::string("rename edit failed for ") + e.path};
    std::string new_name = e.name;
    if (!new_name.empty()) new_name.back() = '_';
    return {true, false,
            std::string(what) + " renamed in overlay NTFS volume: " + e.path +
            " -> " + new_name + " (directory index + $FILE_NAME, same "
            "length; base disk untouched, recoverable from kept overlay)"};
}

} // namespace

// ------------------------------------------------------------ A/B matrix
bool ParseProfilesCsv(const std::string& csv, std::vector<HardwareProfile>* out,
                      std::string* bad_token) {
    out->clear();
    size_t pos = 0;
    while (pos <= csv.size()) {
        size_t comma = csv.find(',', pos);
        std::string tok = Trim(csv.substr(
            pos, comma == std::string::npos ? std::string::npos : comma - pos));
        if (!tok.empty()) {
            HardwareProfile p;
            if (!ParseProfile(tok, &p)) {
                if (bad_token) *bad_token = tok;
                return false;
            }
            if (std::find(out->begin(), out->end(), p) == out->end())
                out->push_back(p);
        }
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
    return !out->empty();
}

std::string MatrixSummary(const std::vector<LiveTestReport>& reports) {
    if (reports.empty()) return "no runs";
    std::string parts;
    int pass = 0;
    bool any_bsod = false, any_recovery = false;
    for (size_t i = 0; i < reports.size(); ++i) {
        const auto& r = reports[i];
        if (i) parts += ", ";
        parts += std::string(ProfileCliName(r.profile)) + "=" + VerdictName(r.verdict);
        if (r.verdict == Verdict::PassProgressed) pass++;
        if (r.verdict == Verdict::Bsod) any_bsod = true;
        if (r.verdict == Verdict::WindowsRecovery) any_recovery = true;
    }
    std::string signal;
    if (pass == (int)reports.size())
        signal = "boots under every profile tested";
    else if (pass > 0 && (any_bsod || any_recovery))
        signal = "boots under gentler profile(s) but fails strict — classic "
                 "missing-inbox-driver / hardware-class signal";
    else if (pass > 0)
        signal = "boots under some profiles only — compare per-profile stages";
    else
        signal = "does not boot under any profile tested — fix the earliest "
                 "failing stage first";
    return parts + " — " + signal;
}

std::string MatrixReportToJson(const std::vector<LiveTestReport>& reports) {
    std::string o = "{\n  \"tool\": \"noware live-test matrix\",\n";
    o += "  \"noware_version\": \"" NOWARE_VERSION_STR "\",\n";
    o += "  \"summary\": \"" + JsonEsc(MatrixSummary(reports)) + "\",\n";
    o += "  \"runs\": [";
    for (size_t i = 0; i < reports.size(); ++i) {
        if (i) o += ",";
        o += "\n";
        std::string one = ReportToJson(reports[i]);
        // Indent the nested report by two spaces.
        std::string ind = "  ";
        for (char c : one) { ind += c; if (c == '\n') ind += "  "; }
        o += ind;
    }
    o += "]\n}\n";
    return o;
}

std::string MatrixReportToText(const std::vector<LiveTestReport>& reports) {
    std::string o = "NoWare Live Hardware Boot Test — A/B profile matrix (v" NOWARE_VERSION_STR ")\n";
    o += "================================================================\n";
    o += "Summary: " + MatrixSummary(reports) + "\n\n";
    char buf[512];
    for (auto& r : reports) {
        std::snprintf(buf, sizeof buf, "%-8s %-22s stage=%-14s exit=%d  %.1f s\n",
                      ProfileCliName(r.profile), VerdictName(r.verdict),
                      StageName(r.furthest_stage), VerdictExitCode(r.verdict),
                      r.duration_seconds);
        o += buf;
    }
    o += "\nSafety: every run opened the base READ-ONLY; guest writes and any "
         "fault injection went to that run's CoW overlay only.\n";
    for (auto& r : reports) {
        o += "\n----------------------------------------------------------------\n";
        o += ReportToText(r);
    }
    return o;
}

bool WriteTextFile(const std::string& path_utf8, const std::string& body,
                   std::string* err) {
    std::filesystem::path p = std::filesystem::u8path(path_utf8);
    std::error_code ec;
    if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::binary);
    if (!f) { if (err) *err = "cannot write " + path_utf8; return false; }
    f << body;
    return (bool)f;
}

bool WriteMatrixReportFiles(const std::string& dir_utf8,
                            const std::vector<LiveTestReport>& reports,
                            std::string* err) {
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::u8path(dir_utf8), ec);
    return WriteTextFile(dir_utf8 + "/live-test-matrix.json",
                         MatrixReportToJson(reports), err) &&
           WriteTextFile(dir_utf8 + "/live-test-matrix.txt",
                         MatrixReportToText(reports), err);
}

// ------------------------------------------------------- fault injection
const std::vector<FaultInfo>& AllFaultScenarios() {
    static const std::vector<FaultInfo> kFaults = {
        {FaultScenario::LowRam, "low-ram",
         "512 MB RAM regardless of profile floor (config fault)", true, "",
         {Verdict::Bsod, Verdict::WindowsRecovery, Verdict::TimeoutStillLoading,
          Verdict::HungBlack},
         "bsod/windows-recovery/timeout/hang (Win11-class installs starve)"},
        {FaultScenario::SingleVcpu, "single-vcpu",
         "1 vCPU regardless of profile floor (config fault)", true, "",
         {Verdict::PassProgressed, Verdict::TimeoutStillLoading},
         "pass-progressed (slower) or timeout-still-loading"},
        {FaultScenario::RtcSkew, "rtc-skew",
         "CMOS RTC offset -10 years (config fault)", true, "",
         {Verdict::PassProgressed, Verdict::WindowsRecovery, Verdict::TimeoutStillLoading},
         "usually pass-progressed with wrong guest clock; some installs complain"},
        {FaultScenario::DuplicateSignature, "duplicate-signature",
         "fixed MBR disk signature / GPT disk GUID in overlay (cloned-disk collision)",
         true, "",
         {Verdict::PassProgressed, Verdict::BootloaderMissing, Verdict::WindowsRecovery},
         "pass-progressed alone; with the original disk attached Windows may offline one copy"},
        {FaultScenario::MissingEsp, "missing-esp",
         "ESP partition type cleared in overlay GPT/MBR", true, "",
         {Verdict::NoBootableDevice, Verdict::BootloaderMissing},
         "no-bootable-device / bootloader-missing"},
        {FaultScenario::CorruptEsp, "corrupt-esp",
         "ESP FAT boot-sector jump/OEM zeroed in overlay", true, "",
         {Verdict::NoBootableDevice, Verdict::BootloaderMissing},
         "no-bootable-device / bootloader-missing"},
        {FaultScenario::DeleteBootStl, "delete-boot-stl",
         "delete EFI/Microsoft/Boot/boot.stl on overlay ESP", true, "",
         {Verdict::Bsod}, "bsod (0xc0430001 CiPolicy)"},
        {FaultScenario::CorruptBootStl, "corrupt-boot-stl",
         "corrupt EFI/Microsoft/Boot/boot.stl on overlay ESP", true, "",
         {Verdict::Bsod}, "bsod (0xc0430001 CiPolicy)"},
        {FaultScenario::DeleteBcd, "delete-bcd",
         "delete EFI/Microsoft/Boot/BCD on overlay ESP", true, "",
         {Verdict::BootloaderMissing, Verdict::WindowsRecovery},
         "bootloader-missing (BCD error)"},
        {FaultScenario::CorruptBcd, "corrupt-bcd",
         "corrupt EFI/Microsoft/Boot/BCD on overlay ESP", true, "",
         {Verdict::BootloaderMissing, Verdict::WindowsRecovery},
         "bootloader-missing (BCD error 0xc0000098-class)"},
        {FaultScenario::MissingBootx64, "missing-bootx64",
         "delete EFI/Boot/bootx64.efi on overlay ESP", true, "",
         {Verdict::NoBootableDevice, Verdict::BootloaderMissing, Verdict::PassProgressed},
         "no-bootable-device unless firmware falls back to bootmgfw.efi (then pass)"},
        {FaultScenario::CorruptBootx64, "corrupt-bootx64",
         "corrupt EFI/Boot/bootx64.efi on overlay ESP", true, "",
         {Verdict::NoBootableDevice, Verdict::BootloaderMissing, Verdict::PassProgressed},
         "no-bootable-device/bootloader-missing unless bootmgfw fallback boots"},
        {FaultScenario::FillEsp, "fill-esp",
         "allocate every free ESP cluster to a filler file in overlay", true, "",
         {Verdict::PassProgressed, Verdict::TimeoutStillLoading, Verdict::WindowsRecovery},
         "boot usually still passes; updates/servicing that need ESP space fail"},
        {FaultScenario::StorageDriverRemoval, "storage-driver-removal",
         "rename storage boot driver .sys on overlay NTFS volume "
         "(storahci/stornvme/iaStor*; expect 0x7B)", true, "",
         {Verdict::Bsod},
         "bsod (0x7B inaccessible boot device) when the renamed driver is "
         "the boot storage driver; pass if Windows falls back to another"},
        {FaultScenario::BitLockerPcr, "bitlocker-pcr",
         "BitLocker volume without its TPM / PCR changes", false,
         "PCR state is sealed inside the real TPM; a fresh vTPM already "
         "produces the recovery prompt on sealed volumes without any fault",
         {Verdict::BitLockerRecovery}, "bitlocker-recovery — NOT a fault, see reason"},
        {FaultScenario::SecureBootRevokedShim, "secure-boot-revoked-shim",
         "primary ESP boot image hash added to dbx at the Secure Boot gate "
         "(revoked shim simulation; overlay/base untouched)", true, "",
         {Verdict::SecureBootViolation},
         "secure-boot-violation (exit 20): gate refuses the revoked boot image"},
        {FaultScenario::CiPolicyActive, "cipolicy-active",
         "rename a CiPolicies\\Active policy (.cip) on overlay NTFS volume",
         true, "",
         {Verdict::Bsod, Verdict::PassProgressed},
         "bsod (0xc0430001) when the renamed policy is enforced at boot; "
         "pass if the policy was audit-only/inactive"},
    };
    return kFaults;
}
const FaultInfo* FindFault(FaultScenario s) {
    for (auto& f : AllFaultScenarios()) if (f.scenario == s) return &f;
    return nullptr;
}
bool ParseFault(const std::string& name, FaultScenario* out) {
    std::string n = Lower(Trim(name));
    if (n.empty() || n == "none") { *out = FaultScenario::None; return true; }
    for (auto& f : AllFaultScenarios())
        if (n == f.cli_name) { *out = f.scenario; return true; }
    return false;
}
std::string FaultHelpText() {
    std::string o = "Fault scenarios (--fault NAME, overlay/config only, base never written):\n";
    for (auto& f : AllFaultScenarios()) {
        o += "  ";
        o += f.cli_name;
        o += " — ";
        o += f.description;
        if (!f.supported) {
            o += " [UNSUPPORTED: ";
            o += f.unsupported_reason;
            o += "]";
        }
        o += "\n";
    }
    return o;
}
bool FaultVerdictMatches(FaultScenario s, Verdict actual) {
    const FaultInfo* f = FindFault(s);
    if (!f) return false;
    return std::find(f->expected.begin(), f->expected.end(), actual) != f->expected.end();
}

FaultResult ApplyFaultToConfig(VmConfig& cfg, FaultScenario s) {
    switch (s) {
        case FaultScenario::LowRam:
            cfg.memory_mb = 512;
            return {true, false, "config fault: RAM forced to 512 MB (profile floor overridden)"};
        case FaultScenario::SingleVcpu:
            cfg.vcpus = 1;
            return {true, false, "config fault: vCPUs forced to 1 (profile floor overridden)"};
        case FaultScenario::RtcSkew:
            cfg.rtc_offset_years = -10;
            return {true, false, "config fault: CMOS RTC offset -10 years"};
        default:
            return {false, false, ""};
    }
}

FaultResult ApplyFaultToOverlay(blk::IBlockDevice& dev, FaultScenario s) {
    const FaultInfo* info = FindFault(s);
    if (s == FaultScenario::None) return {false, false, ""};
    if (info && !info->supported)
        return {false, true, std::string("unsupported: ") + info->unsupported_reason};
    switch (s) {
        case FaultScenario::LowRam:
        case FaultScenario::SingleVcpu:
        case FaultScenario::RtcSkew:
            return {false, false, ""}; // config fault, handled separately
        case FaultScenario::DeleteBootStl:
            return DeleteEspFile(dev, "EFI/Microsoft/Boot/boot.stl", "boot.stl");
        case FaultScenario::CorruptBootStl:
            return CorruptEspFile(dev, "EFI/Microsoft/Boot/boot.stl", "boot.stl");
        case FaultScenario::DeleteBcd:
            return DeleteEspFile(dev, "EFI/Microsoft/Boot/BCD", "BCD");
        case FaultScenario::CorruptBcd:
            return CorruptEspFile(dev, "EFI/Microsoft/Boot/BCD", "BCD");
        case FaultScenario::SecureBootRevokedShim:
            // No overlay write: the CLI/GUI gate adds the primary boot
            // image's hash to dbx in memory and must refuse it. Returning
            // applied here only satisfies the pre-check; enforcement is
            // the gate's, and the report says so.
            return {true, false,
                    "secure-boot-revoked-shim: primary boot image hash will be "
                    "added to dbx at the Secure Boot gate (no overlay/base write)"};
        case FaultScenario::MissingBootx64:
            return DeleteEspFile(dev, "EFI/Boot/bootx64.efi", "bootx64.efi");
        case FaultScenario::CorruptBootx64:
            return CorruptEspFile(dev, "EFI/Boot/bootx64.efi", "bootx64.efi");
        case FaultScenario::DuplicateSignature: {
            uint8_t hdr[512]{};
            if (ReadAt(dev, 512, hdr, 512) && std::memcmp(hdr, "EFI PART", 8) == 0) {
                // Fixed disk GUID + valid header CRC, so firmware still
                // accepts the GPT but the identity collides with a clone.
                static const uint8_t guid[16] = {0x4E,0x4F,0x57,0x52,0x44,0x55,0x50,0x4C,
                                                 0x49,0x43,0x41,0x54,0x45,0x44,0x21,0x00};
                std::memcpy(hdr + 56, guid, 16);
                uint32_t hsz = R32(hdr + 12);
                if (hsz < 92 || hsz > 512) hsz = 92;
                W32(hdr + 16, 0);
                W32(hdr + 16, Crc32(hdr, hsz));
                bool ok = WriteAt(dev, 512, hdr, 512);
                return {ok, false, "overlay GPT disk GUID set to a fixed value "
                                   "(duplicate-signature clone collision; header CRC recomputed)"};
            }
            uint8_t mbr[512]{};
            if (!ReadAt(dev, 0, mbr, 512)) return {false, false, "cannot read MBR"};
            W32(mbr + 440, 0x4E4F5752u); // "NOWR"
            bool ok = WriteAt(dev, 0, mbr, 512);
            return {ok, false, "overlay MBR disk signature set to 0x4E4F5752 "
                               "(duplicate-signature clone collision)"};
        }
        case FaultScenario::MissingEsp: {
            auto parts = ListPartitions(dev);
            for (auto& p : parts) {
                if (!p.is_esp) continue;
                if (p.gpt) {
                    uint8_t zero[16]{};
                    bool ok = WriteAt(dev, p.entry_off, zero, 16);
                    // Recompute partition-entries CRC + header CRC.
                    uint8_t hdr[512]{};
                    if (ReadAt(dev, 512, hdr, 512)) {
                        uint64_t elba = R64(hdr + 72);
                        uint32_t count = R32(hdr + 80), esz = R32(hdr + 84);
                        std::vector<uint8_t> entries((size_t)count * esz);
                        if (ReadAt(dev, elba * 512, entries.data(), entries.size())) {
                            W32(hdr + 88, Crc32(entries.data(), entries.size()));
                            uint32_t hsz = R32(hdr + 12);
                            if (hsz < 92 || hsz > 512) hsz = 92;
                            W32(hdr + 16, 0);
                            W32(hdr + 16, Crc32(hdr, hsz));
                            ok &= WriteAt(dev, 512, hdr, 512);
                        }
                    }
                    return {ok, false, "ESP partition type GUID cleared in overlay GPT "
                                       "(CRCs recomputed; base untouched)"};
                }
                uint8_t zero = 0;
                bool ok = WriteAt(dev, p.entry_off + 4, &zero, 1);
                return {ok, false, "ESP partition type (0xEF) cleared in overlay MBR"};
            }
            return {false, false, "no ESP partition found to remove (nothing changed)"};
        }
        case FaultScenario::CorruptEsp: {
            FatVol v;
            if (!FindEspVolume(dev, &v, nullptr))
                return {false, false, "no FAT ESP volume found to corrupt"};
            uint8_t b[512]{};
            if (!ReadAt(dev, v.part.off, b, 512)) return {false, false, "cannot read ESP boot sector"};
            b[0] = b[1] = b[2] = 0;
            std::memcpy(b + 3, "NOWARE!!", 8);
            b[510] = b[511] = 0;
            bool ok = WriteAt(dev, v.part.off, b, 512);
            return {ok, false, "ESP FAT boot-sector jump/OEM/signature zeroed in overlay"};
        }
        case FaultScenario::FillEsp: {
            FatVol v; std::vector<FatFile> files;
            if (!FindEspVolume(dev, &v, &files))
                return {false, false, "no FAT ESP volume found to fill"};
            std::vector<uint32_t> free_clus;
            for (uint32_t c = 2; c < v.cluster_count + 2; ++c)
                if (FatNext(dev, v, c) == 0) free_clus.push_back(c);
            if (free_clus.empty())
                return {true, false, "ESP already 100% full (no free clusters)"};
            // Find a free root-directory slot for the filler file.
            uint64_t slot_off = 0;
            if (v.fat_bits == 32) {
                for (uint32_t c : ClusterChain(dev, v, v.root_clus, 4096)) {
                    std::vector<uint8_t> buf(v.cluster_bytes);
                    ReadAt(dev, ClusterOff(v, c), buf.data(), buf.size());
                    for (size_t i = 0; i + 32 <= buf.size(); i += 32)
                        if (buf[i] == 0x00 || buf[i] == 0xE5) {
                            slot_off = ClusterOff(v, c) + i; break;
                        }
                    if (slot_off) break;
                }
            } else {
                std::vector<uint8_t> buf((size_t)v.root_ent * 32);
                ReadAt(dev, v.root_off, buf.data(), buf.size());
                for (size_t i = 0; i + 32 <= buf.size(); i += 32)
                    if (buf[i] == 0x00 || buf[i] == 0xE5) { slot_off = v.root_off + i; break; }
            }
            if (!slot_off)
                return {false, false, "ESP root directory full; cannot add filler file entry"};
            bool ok = true;
            for (size_t i = 0; i < free_clus.size(); ++i) {
                uint32_t nxt = (i + 1 < free_clus.size()) ? free_clus[i + 1] : FatEoc(v);
                ok &= FatSet(dev, v, free_clus[i], nxt);
            }
            uint8_t e[32]{};
            std::memcpy(e, "NWFILL  BIN", 11);
            e[11] = 0x20; // archive
            W16(e + 20, (uint16_t)(free_clus[0] >> 16));
            W16(e + 26, (uint16_t)(free_clus[0] & 0xFFFF));
            uint64_t bytes = (uint64_t)free_clus.size() * v.cluster_bytes;
            W32(e + 28, (uint32_t)std::min<uint64_t>(bytes, 0xFFFFFFFFull));
            ok &= WriteAt(dev, slot_off, e, 32);
            return {ok, false,
                    "ESP filled in overlay: allocated all " +
                    std::to_string(free_clus.size()) + " free cluster(s) (" +
                    std::to_string(bytes) + " bytes) to NWFILL.BIN; free space now 0 "
                    "(filler data not zeroed — allocation is the fault)"};
        }
        case FaultScenario::StorageDriverRemoval: {
            NtfsVol v; std::vector<NtfsEntry> files;
            if (!FindNtfsWindowsVolume(dev, &v, &files))
                return {false, false,
                        "no NTFS Windows volume found; cannot rename a "
                        "storage driver (nothing changed)"};
            static const char* kDrivers[] = {
                "windows/system32/drivers/storahci.sys",
                "windows/system32/drivers/stornvme.sys",
                "windows/system32/drivers/iastora.sys",
                "windows/system32/drivers/iastorv.sys",
                "windows/system32/drivers/iastorac.sys",
                "windows/system32/drivers/nvstor.sys",
                "windows/system32/drivers/amdsata.sys",
                "windows/system32/drivers/amdsbs.sys",
                "windows/system32/drivers/megasr.sys",
                "windows/system32/drivers/lsi_sas.sys",
                "windows/system32/drivers/lsi_sas2i.sys",
                "windows/system32/drivers/lsi_sas3i.sys",
                "windows/system32/drivers/percsas2i.sys",
                "windows/system32/drivers/vioscsi.sys",
                "windows/system32/drivers/viostor.sys",
            };
            for (const char* want : kDrivers)
                for (auto& e : files)
                    if (!e.is_dir && Lower(e.path) == want)
                        return RenameNtfsFileLastChar(
                            dev, v, e, "storage boot driver");
            return {false, false,
                    "no known storage boot driver .sys found under "
                    "Windows/System32/drivers on the NTFS volume "
                    "(nothing changed)"};
        }
        case FaultScenario::CiPolicyActive: {
            NtfsVol v; std::vector<NtfsEntry> files;
            if (!FindNtfsWindowsVolume(dev, &v, &files))
                return {false, false,
                        "no NTFS Windows volume found; cannot rename a "
                        "CiPolicies\\Active policy (nothing changed)"};
            for (auto& e : files) {
                std::string lp = Lower(e.path);
                if (!e.is_dir &&
                    lp.rfind("windows/system32/codeintegrity/cipolicies/"
                             "active/", 0) == 0 &&
                    lp.size() > 4 &&
                    (lp.substr(lp.size() - 4) == ".cip" ||
                     lp.substr(lp.size() - 4) == ".p7b"))
                    return RenameNtfsFileLastChar(
                        dev, v, e, "CiPolicies\\Active policy");
            }
            return {false, false,
                    "no .cip/.p7b policy found under "
                    "Windows/System32/CodeIntegrity/CiPolicies/Active "
                    "(nothing changed; use delete-boot-stl for the "
                    "ESP-side 0xc0430001 test)"};
        }
        default:
            return {false, true, "unsupported scenario"};
    }
}

// ---------------------------------------------------- golden screenshot
bool LoadBmp(const std::string& path_utf8, BmpImage* out, std::string* err) {
    std::ifstream f(std::filesystem::u8path(path_utf8), std::ios::binary);
    if (!f) { if (err) *err = "cannot open BMP " + path_utf8; return false; }
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(f)),
                              std::istreambuf_iterator<char>());
    if (data.size() < 54 || data[0] != 'B' || data[1] != 'M') {
        if (err) *err = "not a BMP file: " + path_utf8; return false;
    }
    uint32_t data_off = R32(data.data() + 10);
    int32_t w = (int32_t)R32(data.data() + 18);
    int32_t h = (int32_t)R32(data.data() + 22);
    uint16_t bpp = R16(data.data() + 28);
    uint32_t compression = R32(data.data() + 30);
    if (w <= 0 || h == 0 || (bpp != 24 && bpp != 32) || compression != 0) {
        if (err) *err = "unsupported BMP (need uncompressed 24/32bpp): " + path_utf8;
        return false;
    }
    bool top_down = h < 0;
    uint32_t height = (uint32_t)std::abs(h);
    uint32_t stride = ((uint32_t)w * bpp + 31) / 32 * 4;
    if ((uint64_t)data_off + (uint64_t)stride * height > data.size()) {
        if (err) *err = "truncated BMP: " + path_utf8; return false;
    }
    out->width = (uint32_t)w;
    out->height = height;
    out->bgra.assign((size_t)w * height, 0xFF000000u);
    for (uint32_t y = 0; y < height; ++y) {
        uint32_t src_y = top_down ? y : (height - 1 - y);
        const uint8_t* row = data.data() + data_off + (uint64_t)src_y * stride;
        for (uint32_t x = 0; x < (uint32_t)w; ++x) {
            const uint8_t* px = row + (size_t)x * (bpp / 8);
            out->bgra[(size_t)y * w + x] =
                0xFF000000u | ((uint32_t)px[2] << 16) | ((uint32_t)px[1] << 8) | px[0];
        }
    }
    return true;
}

bool SaveBmp24(const std::string& path_utf8, const uint32_t* bgra,
               uint32_t w, uint32_t h, std::string* err) {
    uint32_t stride = (w * 24 + 31) / 32 * 4;
    uint32_t img_bytes = stride * h;
    std::vector<uint8_t> data(54 + img_bytes, 0);
    data[0] = 'B'; data[1] = 'M';
    W32(data.data() + 2, (uint32_t)data.size());
    W32(data.data() + 10, 54);
    W32(data.data() + 14, 40);
    W32(data.data() + 18, w);
    W32(data.data() + 22, h);
    W16(data.data() + 26, 1);
    W16(data.data() + 28, 24);
    W32(data.data() + 34, img_bytes);
    for (uint32_t y = 0; y < h; ++y) {
        uint8_t* row = data.data() + 54 + (uint64_t)(h - 1 - y) * stride;
        for (uint32_t x = 0; x < w; ++x) {
            uint32_t px = bgra[(size_t)y * w + x];
            row[x * 3 + 0] = px & 0xFF;
            row[x * 3 + 1] = (px >> 8) & 0xFF;
            row[x * 3 + 2] = (px >> 16) & 0xFF;
        }
    }
    std::filesystem::path p = std::filesystem::u8path(path_utf8);
    std::error_code ec;
    if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::binary);
    if (!f) { if (err) *err = "cannot write BMP " + path_utf8; return false; }
    f.write((const char*)data.data(), data.size());
    return (bool)f;
}

GoldenResult CompareGolden(const uint32_t* bgra, uint32_t w, uint32_t h,
                           const BmpImage& golden,
                           const std::string& diff_bmp_path_utf8) {
    GoldenResult r;
    if (!bgra || !w || !h || golden.bgra.empty()) {
        r.detail = "no verdict frame or empty golden image";
        return r;
    }
    r.compared = true;
    r.size_mismatch = (w != golden.width || h != golden.height);
    uint32_t cw = std::min(w, golden.width), ch = std::min(h, golden.height);
    r.total_pixels = (uint64_t)std::max(w, golden.width) * std::max(h, golden.height);
    std::vector<uint32_t> diff((size_t)w * h, 0xFF000000u);
    uint64_t diffs = r.total_pixels - (uint64_t)cw * ch; // size mismatch area
    for (uint32_t y = 0; y < ch; ++y) {
        for (uint32_t x = 0; x < cw; ++x) {
            uint32_t a = bgra[(size_t)y * w + x];
            uint32_t b = golden.bgra[(size_t)y * golden.width + x];
            int dr = std::abs((int)((a >> 16) & 0xFF) - (int)((b >> 16) & 0xFF));
            int dg = std::abs((int)((a >> 8) & 0xFF) - (int)((b >> 8) & 0xFF));
            int db = std::abs((int)(a & 0xFF) - (int)(b & 0xFF));
            if (dr > 16 || dg > 16 || db > 16) {
                diffs++;
                diff[(size_t)y * w + x] = 0xFFFF0000u; // red = changed
            }
        }
    }
    r.diff_pixels = diffs;
    r.diff_percent = r.total_pixels
        ? 100.0 * (double)diffs / (double)r.total_pixels : 0.0;
    char buf[256];
    std::snprintf(buf, sizeof buf,
                  "%.3f%% of pixels differ (%llu/%llu, channel tolerance 16)%s",
                  r.diff_percent, (unsigned long long)diffs,
                  (unsigned long long)r.total_pixels,
                  r.size_mismatch ? " [frame size differs from golden]" : "");
    r.detail = buf;
    if (!diff_bmp_path_utf8.empty()) {
        std::string err;
        if (!SaveBmp24(diff_bmp_path_utf8, diff.data(), w, h, &err))
            r.detail += "; diff BMP write failed: " + err;
    }
    return r;
}

// ------------------------------------------------- boot-time regression
bool ParseBaselineJson(const std::string& json, BaselineReport* out, std::string* err) {
    *out = BaselineReport{};
    // Timeline entries in our report JSON: {"t_seconds": N, "stage": "x", ...}
    size_t pos = 0;
    while (true) {
        size_t tp = json.find("\"t_seconds\"", pos);
        if (tp == std::string::npos) break;
        size_t colon = json.find(':', tp);
        if (colon == std::string::npos) break;
        double t = std::strtod(json.c_str() + colon + 1, nullptr);
        size_t sp = json.find("\"stage\"", colon);
        if (sp == std::string::npos) break;
        size_t q1 = json.find('"', json.find(':', sp) + 1);
        size_t q2 = q1 == std::string::npos ? q1 : json.find('"', q1 + 1);
        if (q1 == std::string::npos || q2 == std::string::npos) break;
        out->stages.push_back({json.substr(q1 + 1, q2 - q1 - 1), t});
        pos = q2;
    }
    size_t dp = json.find("\"duration_seconds\"");
    if (dp != std::string::npos) {
        size_t colon = json.find(':', dp);
        if (colon != std::string::npos)
            out->duration_seconds = std::strtod(json.c_str() + colon + 1, nullptr);
    }
    size_t vp = json.find("\"verdict\"");
    if (vp != std::string::npos) {
        size_t q1 = json.find('"', json.find(':', vp) + 1);
        size_t q2 = q1 == std::string::npos ? q1 : json.find('"', q1 + 1);
        if (q1 != std::string::npos && q2 != std::string::npos)
            out->verdict = json.substr(q1 + 1, q2 - q1 - 1);
    }
    if (out->stages.empty() && out->duration_seconds <= 0) {
        if (err) *err = "no timeline/duration found — not a live-test report.json?";
        return false;
    }
    return true;
}
bool LoadBaselineFile(const std::string& path_utf8, BaselineReport* out,
                      std::string* err) {
    std::ifstream f(std::filesystem::u8path(path_utf8), std::ios::binary);
    if (!f) { if (err) *err = "cannot open baseline " + path_utf8; return false; }
    std::string json((std::istreambuf_iterator<char>(f)),
                     std::istreambuf_iterator<char>());
    return ParseBaselineJson(json, out, err);
}

RegressionResult CompareBaseline(const LiveTestReport& current,
                                 const BaselineReport& baseline,
                                 double max_slowdown_percent) {
    RegressionResult r;
    r.compared = true;
    r.max_slowdown_percent = max_slowdown_percent;
    auto check = [&](const std::string& what, double cur, double base) {
        char buf[256];
        if (base <= 0) {
            std::snprintf(buf, sizeof buf, "%s: current %.1f s, baseline n/a", what.c_str(), cur);
            r.lines.push_back(buf);
            return;
        }
        double pct = 100.0 * (cur - base) / base;
        bool reg = pct > max_slowdown_percent && (cur - base) >= 1.0;
        if (reg) r.regression = true;
        std::snprintf(buf, sizeof buf, "%s: current %.1f s vs baseline %.1f s (%+.1f%%)%s",
                      what.c_str(), cur, base, pct, reg ? "  <-- REGRESSION" : "");
        r.lines.push_back(buf);
    };
    // Earliest time each stage was reached, both sides.
    std::set<std::string> stages;
    for (auto& s : baseline.stages) stages.insert(s.stage);
    for (auto& e : current.timeline) stages.insert(StageName(e.stage));
    for (auto& stage : stages) {
        double base = -1, cur = -1;
        for (auto& s : baseline.stages)
            if (s.stage == stage && (base < 0 || s.t_seconds < base)) base = s.t_seconds;
        for (auto& e : current.timeline)
            if (stage == StageName(e.stage) && (cur < 0 || e.t_seconds < cur))
                cur = e.t_seconds;
        if (base >= 0 && cur < 0) {
            r.lines.push_back("stage " + stage + ": reached in baseline at " +
                              std::to_string(base) + " s, NOT reached now  <-- REGRESSION");
            r.regression = true;
        } else if (base >= 0 && cur >= 0) {
            check("stage " + stage, cur, base);
        }
    }
    if (baseline.duration_seconds > 0)
        check("duration", current.duration_seconds, baseline.duration_seconds);
    r.detail = r.regression
        ? "boot-time regression beyond " + std::to_string(max_slowdown_percent) +
              "% slowdown threshold"
        : "within " + std::to_string(max_slowdown_percent) + "% slowdown threshold";
    return r;
}

// ------------------------------------------------------ log extraction
ExtractResult ExtractLogs(blk::IBlockDevice& dev, const std::string& out_dir_utf8) {
    ExtractResult res;
    static const std::set<std::string> kWanted = {
        "srttrail.txt", "setupact.log", "setuperr.log", "ntbtlog.txt",
        "bcd-template.log", "setupapi.dev.log", "dism.log", "cbs.log",
        "winload.log", "bootstat.dat",
    };
    std::set<std::string> found_names;
    auto parts = ListPartitions(dev);
    int fat_vols = 0;
    for (auto& p : parts) {
        FatVol v;
        if (ParseFat(dev, p, &v)) {
            fat_vols++;
            auto files = ListFatFiles(dev, v);
            for (auto& f : files) {
                if (f.is_dir) continue;
                std::string lp = Lower(f.path), ln = Lower(f.name);
                bool want = kWanted.count(ln) > 0 ||
                            (lp.find("minidump/") != std::string::npos &&
                             ln.size() > 4 && ln.substr(ln.size() - 4) == ".dmp") ||
                            (ln.size() > 4 && ln.substr(ln.size() - 4) == ".dmp") ||
                            lp.find("journal/") != std::string::npos ||
                            ln.find(".journal") != std::string::npos ||
                            lp.find("panther/") != std::string::npos;
                if (!want) continue;
                ExtractedLog e;
                e.guest_path = f.path;
                e.size_bytes = f.size;
                std::vector<uint8_t> bytes;
                if (ReadFatFile(dev, v, f, &bytes)) {
                    std::string rel = f.path;
                    std::replace(rel.begin(), rel.end(), '\\', '/');
                    std::string host = out_dir_utf8 + "/" + rel;
                    std::string err;
                    std::filesystem::path hp = std::filesystem::u8path(host);
                    std::error_code ec;
                    std::filesystem::create_directories(hp.parent_path(), ec);
                    std::ofstream of(hp, std::ios::binary);
                    if (of) {
                        of.write((const char*)bytes.data(), bytes.size());
                        e.extracted = (bool)of;
                        e.host_path = host;
                        e.note = "extracted from FAT volume (overlay view, read-only)";
                    } else {
                        e.note = "found but host write failed";
                    }
                } else {
                    e.note = "found in directory but data clusters unreadable";
                }
                if (e.extracted) { res.found++; found_names.insert(ln); }
                res.entries.push_back(e);
            }
            continue;
        }
        NtfsVol nv;
        if (ParseNtfs(dev, p, &nv)) {
            fat_vols++; // readable-volume counter (FAT or NTFS)
            auto files = ListNtfsFiles(dev, nv);
            if (files.empty())
                res.notes.push_back(
                    "partition at offset " + std::to_string(p.off) +
                    " is NTFS but its MFT/directories could not be parsed "
                    "(corrupt or unsupported NTFS variant); logs there "
                    "were NOT read");
            for (auto& f : files) {
                if (f.is_dir) continue;
                std::string lp = Lower(f.path), ln = Lower(f.name);
                bool want = kWanted.count(ln) > 0 ||
                            (lp.find("minidump/") != std::string::npos &&
                             ln.size() > 4 &&
                             ln.substr(ln.size() - 4) == ".dmp") ||
                            (ln.size() > 4 &&
                             ln.substr(ln.size() - 4) == ".dmp") ||
                            lp.find("journal/") != std::string::npos ||
                            ln.find(".journal") != std::string::npos ||
                            lp.find("panther/") != std::string::npos;
                if (!want) continue;
                ExtractedLog e;
                e.guest_path = f.path;
                std::vector<uint8_t> bytes;
                uint64_t real_size = 0;
                std::string note;
                if (ReadNtfsFile(dev, nv, f, &bytes, &real_size, &note)) {
                    e.size_bytes = real_size;
                    std::string rel = f.path;
                    std::replace(rel.begin(), rel.end(), '\\', '/');
                    // Sanitize: never let a guest path escape out_dir.
                    if (rel.find("..") != std::string::npos)
                        rel = f.name;
                    std::string host = out_dir_utf8 + "/" + rel;
                    std::filesystem::path hp = std::filesystem::u8path(host);
                    std::error_code ec;
                    std::filesystem::create_directories(hp.parent_path(), ec);
                    std::ofstream of(hp, std::ios::binary);
                    if (of) {
                        of.write((const char*)bytes.data(), bytes.size());
                        e.extracted = (bool)of;
                        e.host_path = host;
                        e.note = "extracted from NTFS volume (overlay view, "
                                 "read-only MFT parser)";
                        if (real_size > bytes.size())
                            e.note += "; truncated at 64 MiB cap";
                    } else {
                        e.note = "found but host write failed";
                    }
                } else {
                    e.note = "found in NTFS directory but not extracted: " +
                             note;
                }
                if (e.extracted) { res.found++; found_names.insert(ln); }
                res.entries.push_back(e);
            }
            continue;
        }
        // Honest unsupported-FS notes instead of silent skips.
        uint8_t sig[512]{};
        std::string fs = "unknown";
        if (ReadAt(dev, p.off, sig, 512)) {
            if (std::memcmp(sig + 3, "NTFS    ", 8) == 0) fs = "NTFS";
            else if (std::memcmp(sig + 3, "EXFAT   ", 8) == 0) fs = "exFAT";
            else if (std::memcmp(sig + 82, "FAT32   ", 8) == 0) fs = "FAT32 (unparseable BPB)";
        }
        uint8_t ext_magic[2]{};
        if (fs == "unknown" && ReadAt(dev, p.off + 1080, ext_magic, 2) &&
            ext_magic[0] == 0x53 && ext_magic[1] == 0xEF)
            fs = "ext2/3/4";
        uint8_t apfs[4]{};
        if (fs == "unknown" && ReadAt(dev, p.off + 32, apfs, 4) &&
            std::memcmp(apfs, "NXSB", 4) == 0)
            fs = "APFS";
        if (p.kind != "superfloppy" || fs != "unknown")
            res.notes.push_back("partition at offset " + std::to_string(p.off) +
                                " is " + fs + " — log extraction supports FAT "
                                "and NTFS volumes; logs there were NOT read "
                                "(no exFAT/ext4/APFS reader in this path)");
    }
    if (fat_vols == 0)
        res.notes.push_back("no FAT or NTFS volume found on target; "
                            "nothing extracted");
    for (auto& w : kWanted) {
        if (!found_names.count(w)) {
            ExtractedLog e;
            e.guest_path = w;
            e.note = "not found on any FAT/NTFS volume searched";
            res.entries.push_back(e);
        }
    }
    return res;
}


// ------------------------------------------- Secure Boot gate (v2.6.1)
std::vector<EspBootImage> ScanEspBootImages(blk::IBlockDevice& dev) {
    std::vector<EspBootImage> out;
    FatVol v; std::vector<FatFile> files;
    if (!FindEspVolume(dev, &v, &files)) return out;
    static const char* kPrimary[] = {
        "efi/boot/bootx64.efi", "efi/boot/bootia32.efi", "efi/boot/bootaa64.efi",
        "efi/microsoft/boot/bootmgfw.efi", "efi/boot/shimx64.efi",
        "efi/boot/grubx64.efi", "efi/systemd/systemd-bootx64.efi",
        "efi/boot/boot.efi",
    };
    bool has_x64_primary = false;
    for (auto& f : files) {
        if (f.is_dir) continue;
        std::string lp = Lower(f.path);
        if (lp == "efi/boot/bootx64.efi" || lp == "efi/microsoft/boot/bootmgfw.efi") {
            has_x64_primary = true;
            break;
        }
    }
    for (auto& f : files) {
        if (f.is_dir) continue;
        std::string lp = Lower(f.path);
        if (lp.rfind("efi/", 0) != 0) continue;
        if (lp.size() < 4 || lp.substr(lp.size() - 4) != ".efi") continue;
        EspBootImage img;
        img.path = f.path;
        for (const char* prim : kPrimary) {
            if (lp == prim) {
                if (has_x64_primary &&
                    (lp == "efi/boot/bootia32.efi" || lp == "efi/boot/bootaa64.efi")) {
                    continue;
                }
                img.primary = true;
            }
        }
        if (!ReadFatFile(dev, v, f, &img.bytes)) continue;
        out.push_back(std::move(img));
        if (out.size() >= 64) break;
    }
    // If no known primary path exists, the first .efi is what firmware
    // would try via fallback/boot entries — treat it as primary.
    bool any_primary = false;
    for (auto& i : out) any_primary |= i.primary;
    if (!any_primary && !out.empty()) out[0].primary = true;
    return out;
}

SecureBootGateResult EvaluateEspSecureBoot(
    blk::IBlockDevice& dev, const fwboot::SecureBootStore& store,
    const std::function<bool(const std::string&, const std::vector<uint8_t>&)>& host_trust) {
    SecureBootGateResult r;
    auto images = ScanEspBootImages(dev);
    if (images.empty()) {
        r.detail = "no ESP boot images (*.efi under EFI/) found to evaluate; "
                   "Secure Boot gate had nothing to refuse (boot will fail "
                   "later as no-bootable-device if the ESP is really empty)";
        return r;
    }
    r.evaluated = true;
    for (auto& img : images) {
        bool trusted = host_trust && host_trust(img.path, img.bytes);
        auto d = fwboot::EvaluateSecureBoot(store, img.path, img.bytes, trusted);
        if (img.primary && !d.allowed) r.refused = true;
        r.decisions.push_back(d);
    }
    r.detail = r.refused
        ? "Secure Boot gate REFUSED the primary boot image; VM not started"
        : "Secure Boot gate allowed the primary boot image";
    return r;
}

// ------------------------------------------- legacy BIOS boot (v2.6.1)
BiosBootResult RunLegacyBiosBoot(blk::IBlockDevice& dev, bool is_iso,
                                 uint64_t max_instructions) {
    BiosBootResult r;
    softx86::SoftX86Machine machine;
    std::string serial;
    machine.SetSerialCallback([&](char c) { serial.push_back(c); });

    auto attach = [&](uint8_t drive) {
        machine.AttachDisk(
            [&dev](uint64_t lba, uint32_t count, uint8_t* dst) {
                return dev.Read(lba * 512ULL, dst, (size_t)count * 512, nullptr);
            },
            [&dev](uint64_t lba, uint32_t count, const uint8_t* src) {
                // dev is the base+CoW overlay view in live-test: writes
                // land in the overlay only, never the real disk.
                return dev.Write(lba * 512ULL, src, (size_t)count * 512, nullptr);
            },
            dev.SizeBytes(), drive);
    };

    std::vector<uint8_t> boot_image; // El Torito payload, if any
    uint16_t load_segment = 0x07C0;
    uint8_t boot_drive = 0x80;
    std::string how;

    if (is_iso) {
        auto read_cd = [&dev](uint64_t lba2048, uint8_t* out2048) {
            return dev.Read(lba2048 * 2048ULL, out2048, 2048, nullptr);
        };
        auto et = fwboot::ParseElTorito(read_cd);
        if (!et.found) {
            r.detail = "legacy BIOS ISO boot: " + et.detail +
                       " (no El Torito boot image; UEFI ISO needs a UEFI profile)";
            return r;
        }
        if (!et.initial.bootable) {
            r.detail = "legacy BIOS ISO boot: " + et.detail;
            return r;
        }
        if (et.initial.media_type == 4) {
            r.detail = "legacy BIOS ISO boot: El Torito hard-disk emulation "
                       "is reported, not booted in this build (" + et.detail + ")";
            return r;
        }
        uint32_t sectors = et.initial.sector_count ? et.initial.sector_count : 1;
        boot_image.assign((size_t)sectors * 512, 0);
        if (!dev.Read((uint64_t)et.initial.load_lba * 2048ULL,
                      boot_image.data(), boot_image.size(), nullptr)) {
            r.detail = "legacy BIOS ISO boot: cannot read El Torito boot image";
            return r;
        }
        load_segment = et.initial.load_segment ? et.initial.load_segment : 0x07C0;
        boot_drive = et.initial.media_type == 0 ? 0xE0 : 0x00;
        how = et.detail + "; loaded at segment " +
              std::to_string(load_segment) + ", DL=" +
              std::to_string(boot_drive);
        attach(boot_drive);
    } else {
        uint8_t sector[512]{};
        if (!dev.Read(0, sector, 512, nullptr)) {
            r.detail = "legacy BIOS boot: cannot read MBR/boot sector (LBA 0)";
            return r;
        }
        if (sector[510] != 0x55 || sector[511] != 0xAA) {
            r.detail = "legacy BIOS boot: no 55 AA boot signature at LBA 0 — "
                       "not an MBR/BIOS-bootable disk (GPT/UEFI disks need a "
                       "UEFI profile; this is the honest BIOS verdict)";
            return r;
        }
        // Active partition note (MBR): firmware chainloads the MBR code,
        // which normally loads the active partition's boot sector via
        // INT 13h — our disk backend serves those reads from the overlay.
        int active = -1;
        for (int i = 0; i < 4; ++i)
            if (sector[446 + i * 16] == 0x80) active = i;
        boot_image.assign(sector, sector + 512);
        load_segment = 0x07C0;
        boot_drive = 0x80;
        how = "MBR boot sector at 0000:7C00, DL=0x80" +
              std::string(active >= 0
                  ? ", active partition " + std::to_string(active + 1)
                  : ", no active partition flagged");
        attach(boot_drive);
    }

    const int kMaxReboots = 3;
    uint64_t budget = max_instructions;
    for (int attempt = 0; attempt <= kMaxReboots; ++attempt) {
        bool loaded = is_iso
            ? machine.LoadBootImageAt(boot_image.data(), boot_image.size(),
                                      load_segment, boot_drive)
            : machine.LoadBootSector(boot_image.data(), boot_drive);
        if (!loaded) {
            r.detail = "legacy BIOS boot: boot image load refused";
            return r;
        }
        r.started = true;
        while (budget > 0 && !machine.IsHalted()) {
            uint32_t chunk = (uint32_t)std::min<uint64_t>(budget, 1000000);
            uint64_t before = machine.InstructionsExecuted();
            machine.Step(chunk);
            uint64_t ran = machine.InstructionsExecuted() - before;
            budget -= std::min(budget, ran ? ran : chunk);
            if (ran == 0) break;
        }
        r.instructions += machine.InstructionsExecuted();
        r.disk_reads += machine.DiskReads();
        r.disk_writes += machine.DiskWrites();
        r.vga_text = machine.GetVgaText();
        r.unsupported_opcode = machine.UnsupportedOpcode();
        if (!machine.RebootRequested()) break;
        if (attempt == kMaxReboots) {
            r.reboot_loop = true;
            break;
        }
        // INT 19h: reload the same boot image (bounded).
    }
    r.halted = machine.IsHalted();
    r.serial = serial;
    char op_hex[16]{};
    std::snprintf(op_hex, sizeof(op_hex), "0x%02X", (unsigned)r.unsupported_opcode);
    r.detail = "legacy BIOS boot: " + how + "; executed " +
               std::to_string(r.instructions) + " instruction(s), INT 13h " +
               std::to_string(r.disk_reads) + " sector read(s) / " +
               std::to_string(r.disk_writes) + " overlay write(s)" +
               (r.reboot_loop ? "; INT 19h reboot loop (bounded at 3)" : "") +
               (r.unsupported_opcode
                    ? "; halted on unsupported opcode " + std::string(op_hex) +
                      " (protected-mode/32-bit boot code is beyond this "
                      "real-mode engine — stated, not faked)"
                    : r.halted ? "; guest halted (HLT)"
                               : "; instruction budget exhausted");
    return r;
}

// ------------------------------------------------- Bare Metal Boot verdict
std::string BareMetalVerdictText(const LiveTestReport& r) {
    std::string stage = StageName(r.furthest_stage);
    switch (r.verdict) {
    case Verdict::PassProgressed:
        return "Booted like bare metal \xE2\x9C\x93 (reached " + stage +
               "). This target should start on a real PC with standard hardware.";
    case Verdict::Bsod: {
        std::string code = r.errors.empty() ? "" : " (" + r.errors[0].code + ")";
        return "Would fail on bare metal: Windows blue-screened" + code +
               " at " + stage + ". Next fix: if it boots with --profile mirror/uefi but not strict, "
               "a storage/chipset driver for standard hardware is missing - install the AHCI/NVMe "
               "driver in the image, or check boot.stl/CiPolicies for 0xc0430001.";
    }
    case Verdict::WindowsRecovery:
        return "Would fail on bare metal: Windows went to recovery/Startup Repair at " + stage +
               ". Next fix: repair the BCD/boot files, or run with --extract-logs and read SrtTrail.txt.";
    case Verdict::BootloaderMissing:
        return "Would fail on bare metal: the bootloader is missing or broken (" + stage +
               "). Next fix: restore EFI\\Boot\\bootx64.efi and EFI\\Microsoft\\Boot\\BCD on the ESP "
               "(bcdboot), then retest.";
    case Verdict::NoBootableDevice:
        return "Would fail on bare metal: firmware found nothing to boot. Next fix: check the ESP "
               "exists and is FAT32, the disk is GPT for UEFI (or MBR+active for BIOS), and "
               "EFI\\Boot\\bootx64.efi is present.";
    case Verdict::BitLockerRecovery:
        return "Would ask for a BitLocker recovery key on new hardware. That is expected: the volume "
               "is sealed to the original TPM. Next fix: have the 48-digit recovery key ready, or "
               "suspend BitLocker before moving the disk.";
    case Verdict::KernelPanic:
        return "Would fail on bare metal: the kernel panicked at " + stage +
               ". Next fix: check the serial log in the report for the panic line (often a missing "
               "storage driver or wrong root= device).";
    case Verdict::HungBlack:
        return "Would hang on bare metal: boot stalled at " + stage +
               " with no progress. Next fix: try --profile mirror to see if standard-hardware "
               "devices are the cause, and check the screenshot in the report.";
    case Verdict::TimeoutStillLoading:
        return "Inconclusive: still booting when the time limit ran out (stage " + stage +
               "). Next fix: retest with a longer --seconds.";
    case Verdict::SecureBootViolation:
        return "Would fail on bare metal with Secure Boot on: firmware refused the boot image "
               "(unsigned, unenrolled or revoked). Next fix: enroll its hash with "
               "noware-cli secure-boot enroll, use a signed bootloader/shim, or test with "
               "--secure-boot setup to observe without enforcing.";
    case Verdict::StartFailed:
    default:
        return "Inconclusive: NoWare could not tell whether this would boot on bare metal (stage " +
               stage + "). Next fix: check the report/screenshot and retest with more --seconds.";
    }
}

// ---------------------------------------------------------- headless CI
std::string ReportsToJUnit(const std::vector<LiveTestReport>& reports,
                           const std::vector<Verdict>& fail_on) {
    int failures = 0;
    std::string cases;
    for (auto& r : reports) {
        bool fail = ShouldFail(r.verdict, fail_on) || r.golden_exceeded ||
                    r.baseline_regression;
        if (fail) failures++;
        char buf[512];
        std::snprintf(buf, sizeof buf, "%.3f", r.duration_seconds);
        cases += "  <testcase classname=\"noware.live-test\" name=\"" +
                 XmlEsc(std::string(ProfileCliName(r.profile)) + " " + r.target) +
                 "\" time=\"" + buf + "\">\n";
        if (fail) {
            std::string msg = std::string(VerdictDisplay(r.verdict)) + " [" +
                              VerdictName(r.verdict) + "]";
            if (r.golden_exceeded) msg += "; golden diff exceeded threshold";
            if (r.baseline_regression) msg += "; boot-time regression vs baseline";
            cases += "    <failure message=\"" + XmlEsc(msg) + "\">" +
                     XmlEsc(ReportToText(r)) + "</failure>\n";
        }
        cases += "  </testcase>\n";
    }
    std::string o = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
    o += "<testsuites><testsuite name=\"noware-live-test\" tests=\"" +
         std::to_string(reports.size()) + "\" failures=\"" +
         std::to_string(failures) + "\" errors=\"0\">\n";
    o += cases;
    o += "</testsuite></testsuites>\n";
    return o;
}

} // namespace noware::livehw
