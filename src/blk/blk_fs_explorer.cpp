// Pack 4 + Apple APFS Support: Built-In Disk & Archive File Explorer
// Lists & extracts files WITHOUT booting from:
//   - Apple APFS (NXSB container -> OMAP B-tree -> APSB volume -> FS Root B-tree DIR_REC & FILE_EXTENT)
//   - ISO-9660 (Primary Volume Descriptor -> recursive directory records, e.g. alpine.iso)
//   - FAT16/FAT32 (BPB -> root directory entries -> file clusters)
//   - Linux ext4/ext3/ext2 (Superblock -> BGDT -> inode 2 root directory, e.g. WSL distro.vhd)

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "noware/v13_features.h"
#include "noware/features.h"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;

namespace noware::v13 {

namespace {

uint16_t R16(const uint8_t* p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
uint32_t R32(const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
uint64_t R64(const uint8_t* p) { return (uint64_t)R32(p) | ((uint64_t)R32(p + 4) << 32); }

std::string LowerStr(std::string s) {
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

// =========================================================================
// 1. Apple APFS Container (NXSB) -> OMAP B-Tree -> Volume (APSB) -> FS B-Tree
// =========================================================================
bool ApfsOmapLookup(blk::IBlockDevice& dev, uint64_t partOff, uint32_t blkSize,
                    uint64_t omapBlk, uint64_t targetOid, uint64_t& outPaddr) {
    std::vector<uint8_t> obuf(blkSize);
    if (!dev.Read(partOff + omapBlk * blkSize, obuf.data(), blkSize)) return false;
    uint64_t treeBlk = R64(obuf.data() + 48); // omap_phys_t.om_tree_oid
    if (treeBlk == 0) return false;

    std::vector<uint8_t> node(blkSize);
    uint64_t curBlk = treeBlk;
    for (int depth = 0; depth < 8; ++depth) {
        if (!dev.Read(partOff + curBlk * blkSize, node.data(), blkSize)) return false;
        uint16_t flags = R16(node.data() + 32);
        uint16_t level = R16(node.data() + 34);
        uint32_t nkeys = R32(node.data() + 36);
        uint16_t tocOff = R16(node.data() + 40);
        uint16_t tocLen = R16(node.data() + 42);
        bool isRoot = (flags & 0x0001) != 0;
        bool isLeaf = (flags & 0x0002) != 0 || level == 0;
        bool fixedKv = (flags & 0x0004) != 0;

        uint32_t keyAreaBase = 56u + tocOff + tocLen;
        uint32_t valAreaEnd  = blkSize - (isRoot ? 40u : 0u);
        if (keyAreaBase >= valAreaEnd) return false;

        bool found = false;
        uint64_t bestChild = 0;
        for (uint32_t i = 0; i < nkeys; ++i) {
            uint32_t toff = 56u + tocOff + i * (fixedKv ? 4u : 8u);
            if (toff + (fixedKv ? 4u : 8u) > blkSize) break;
            uint16_t kOff = R16(node.data() + toff);
            uint16_t vOff = fixedKv ? R16(node.data() + toff + 2) : R16(node.data() + toff + 4);
            uint32_t kPos = keyAreaBase + kOff;
            if (kPos + 16 > blkSize || vOff > valAreaEnd) continue;
            uint64_t oid = R64(node.data() + kPos);

            if (isLeaf) {
                uint32_t vPos = valAreaEnd - vOff;
                if (vPos + 16 <= blkSize && oid == targetOid) {
                    outPaddr = R64(node.data() + vPos + 8); // omap_val_t.ov_paddr
                    return true;
                }
            } else {
                uint32_t vPos = valAreaEnd - vOff;
                if (vPos + 8 <= blkSize && oid <= targetOid) {
                    bestChild = R64(node.data() + vPos);
                    found = true;
                }
            }
        }
        if (isLeaf || !found) return false;
        curBlk = bestChild;
    }
    return false;
}

bool ApfsListAndExtract(blk::IBlockDevice& dev, uint64_t partOff, const ApfsVolumeSummary& sum,
                        std::vector<FsEntry>& outEntries, const std::string* extractTarget,
                        std::vector<uint8_t>* outFileBytes) {
    uint64_t rootTreeBlk = 0;
    if (!ApfsOmapLookup(dev, partOff, sum.block_size, sum.omap_oid, sum.root_tree_oid, rootTreeBlk)) {
        return false;
    }

    std::vector<uint8_t> node(sum.block_size);
    if (!dev.Read(partOff + rootTreeBlk * sum.block_size, node.data(), sum.block_size)) return false;

    uint16_t flags = R16(node.data() + 32);
    uint32_t nkeys = R32(node.data() + 36);
    uint16_t tocOff = R16(node.data() + 40);
    uint16_t tocLen = R16(node.data() + 42);
    bool isRoot = (flags & 0x0001) != 0;
    uint32_t keyAreaBase = 56u + tocOff + tocLen;
    uint32_t valAreaEnd  = sum.block_size - (isRoot ? 40u : 0u);
    if (keyAreaBase >= valAreaEnd) return false;

    struct ExtRec { uint64_t logical; uint64_t length; uint64_t pblk; };
    std::unordered_map<uint64_t, std::vector<ExtRec>> extents;
    std::vector<FsEntry> rawDirs;

    for (uint32_t i = 0; i < nkeys; ++i) {
        uint32_t toff = 56u + tocOff + i * 8u;
        if (toff + 8 > sum.block_size) break;
        uint16_t kOff = R16(node.data() + toff + 0);
        uint16_t kLen = R16(node.data() + toff + 2);
        uint16_t vOff = R16(node.data() + toff + 4);
        uint16_t vLen = R16(node.data() + toff + 6);
        uint32_t kPos = keyAreaBase + kOff;
        if (kPos + kLen > sum.block_size || vOff > valAreaEnd || vOff < vLen) continue;
        uint32_t vPos = valAreaEnd - vOff;
        if (kLen < 8 || vPos + vLen > sum.block_size) continue;

        uint64_t idAndType = R64(node.data() + kPos);
        uint64_t objId = idAndType & 0x0FFFFFFFFFFFFFFFULL;
        uint8_t  otype = (uint8_t)(idAndType >> 60);

        if (otype == 9 && kLen >= 12 && vLen >= 18) { // APFS_TYPE_DIR_REC
            uint32_t nameLenHash = R32(node.data() + kPos + 8);
            uint32_t nameLen = nameLenHash & 0x3FFu;
            if (nameLen > 0 && kPos + 12 + nameLen <= sum.block_size) {
                std::string name(reinterpret_cast<const char*>(node.data() + kPos + 12), nameLen);
                while (!name.empty() && name.back() == '\0') name.pop_back();
                uint64_t fileId = R64(node.data() + vPos);
                uint16_t dflags = R16(node.data() + vPos + 16);
                FsEntry e{};
                e.name = name;
                e.full_path = "/" + name;
                e.inode_or_lba = fileId;
                e.is_directory = ((dflags & 0x0F) == 4); // DT_DIR
                rawDirs.push_back(std::move(e));
            }
        } else if (otype == 8 && kLen >= 16 && vLen >= 16) { // APFS_TYPE_FILE_EXTENT
            uint64_t logical = R64(node.data() + kPos + 8);
            uint64_t lenAndFlags = R64(node.data() + vPos);
            uint64_t byteLen = lenAndFlags & 0x00FFFFFFFFFFFFFFULL;
            uint64_t pblk = R64(node.data() + vPos + 8);
            extents[objId].push_back({ logical, byteLen, pblk });
        }
    }

    for (auto& e : rawDirs) {
        auto it = extents.find(e.inode_or_lba);
        if (it != extents.end()) {
            uint64_t total = 0;
            for (const auto& ex : it->second) total = std::max(total, ex.logical + ex.length);
            e.size_bytes = total;
            if (extractTarget && outFileBytes && LowerStr(e.name) == LowerStr(*extractTarget)) {
                outFileBytes->assign((size_t)std::min<uint64_t>(total, 32ULL * 1024 * 1024), 0);
                for (const auto& ex : it->second) {
                    if (ex.logical < outFileBytes->size()) {
                        size_t n = (size_t)std::min<uint64_t>(ex.length, outFileBytes->size() - ex.logical);
                        dev.Read(partOff + ex.pblk * sum.block_size, outFileBytes->data() + ex.logical, n);
                    }
                }
            }
        }
        outEntries.push_back(std::move(e));
    }
    return true;
}

// =========================================================================
// 2. ISO-9660 Directory & File Explorer (works on alpine.iso & NoWare ISOs!)
// =========================================================================
void WalkIsoDir(blk::IBlockDevice& dev, uint64_t partOff, uint32_t lba, uint32_t dirSize,
                const std::string& prefix, int depth, std::vector<FsEntry>& out,
                const std::string* extractTarget, std::vector<uint8_t>* outBytes) {
    if (depth > 4 || dirSize == 0 || dirSize > 2 * 1024 * 1024) return;
    std::vector<uint8_t> buf(dirSize);
    if (!dev.Read(partOff + (uint64_t)lba * 2048ULL, buf.data(), dirSize)) return;

    size_t pos = 0;
    while (pos < dirSize) {
        uint8_t recLen = buf[pos];
        if (recLen == 0) {
            pos = ((pos / 2048) + 1) * 2048;
            continue;
        }
        if (pos + recLen > dirSize || recLen < 33) break;
        uint32_t extLba  = R32(buf.data() + pos + 2);
        uint32_t dataLen = R32(buf.data() + pos + 10);
        uint8_t  flags   = buf[pos + 25];
        uint8_t  nameLen = buf[pos + 32];
        if (nameLen > 0 && pos + 33 + nameLen <= dirSize) {
            uint8_t first = buf[pos + 33];
            if (first != 0 && first != 1) { // skip '.' and '..'
                std::string name(reinterpret_cast<const char*>(buf.data() + pos + 33), nameLen);
                auto semi = name.find(';');
                if (semi != std::string::npos) name = name.substr(0, semi);
                if (!name.empty() && name.back() == '.') name.pop_back();
                bool isDir = (flags & 0x02) != 0;
                std::string full = prefix.empty() ? name : (prefix + "/" + name);
                out.push_back({ name, full, dataLen, extLba, isDir });

                if (!isDir && extractTarget && outBytes &&
                    (LowerStr(name) == LowerStr(*extractTarget) || LowerStr(full) == LowerStr(*extractTarget))) {
                    size_t n = (size_t)std::min<uint32_t>(dataLen, 32u * 1024u * 1024u);
                    outBytes->assign(n, 0);
                    dev.Read(partOff + (uint64_t)extLba * 2048ULL, outBytes->data(), n);
                }
                if (isDir && out.size() < 256) {
                    WalkIsoDir(dev, partOff, extLba, dataLen, full, depth + 1, out, extractTarget, outBytes);
                }
            }
        }
        pos += recLen;
    }
}

// =========================================================================
// 3. Linux ext4/ext3/ext2 Root Directory Lister (works on WSL distro.vhd!)
// =========================================================================
bool ListExt4Root(blk::IBlockDevice& dev, uint64_t partOff, std::vector<FsEntry>& out,
                  const std::string* extractTarget, std::vector<uint8_t>* outBytes) {
    uint8_t sb[1024]{};
    if (!dev.Read(partOff + 1024, sb, sizeof(sb)) || R16(sb + 56) != 0xEF53) return false;
    uint32_t blkSize = 1024u << R32(sb + 24);
    uint16_t inodeSize = R16(sb + 88);
    if (inodeSize < 128) inodeSize = 128;
    uint64_t bgdtOff = (blkSize == 1024) ? 2048ULL : (uint64_t)blkSize;

    uint8_t bgd[64]{};
    if (!dev.Read(partOff + bgdtOff, bgd, sizeof(bgd))) return false;
    uint32_t inodeTblBlk = R32(bgd + 8);
    uint64_t rootInodeOff = partOff + (uint64_t)inodeTblBlk * blkSize + (uint64_t)inodeSize; // inode 2 (index 1)

    std::vector<uint8_t> ino(inodeSize);
    if (!dev.Read(rootInodeOff, ino.data(), inodeSize)) return false;
    uint32_t flags = R32(ino.data() + 32);
    uint64_t dirBlk = 0;
    if ((flags & 0x80000u) && R16(ino.data() + 40) == 0xF30A) { // ext4 extent tree
        uint16_t entries = R16(ino.data() + 42);
        if (entries > 0) {
            uint64_t lo = R32(ino.data() + 40 + 12 + 8);
            uint64_t hi = R16(ino.data() + 40 + 12 + 6);
            dirBlk = lo | (hi << 32);
        }
    } else {
        dirBlk = R32(ino.data() + 40); // direct block 0
    }
    if (dirBlk == 0) return false;

    std::vector<uint8_t> dbuf(blkSize);
    if (!dev.Read(partOff + dirBlk * blkSize, dbuf.data(), blkSize)) return false;

    size_t pos = 0;
    while (pos + 8 <= blkSize) {
        uint32_t inoNum = R32(dbuf.data() + pos);
        uint16_t recLen = R16(dbuf.data() + pos + 4);
        uint8_t  nlen   = dbuf[pos + 6];
        uint8_t  ftype  = dbuf[pos + 7];
        if (recLen < 8 || pos + recLen > blkSize) break;
        if (inoNum != 0 && nlen > 0 && pos + 8 + nlen <= blkSize) {
            std::string name(reinterpret_cast<const char*>(dbuf.data() + pos + 8), nlen);
            if (name != "." && name != "..") {
                FsEntry e{};
                e.name = name;
                e.full_path = "/" + name;
                e.inode_or_lba = inoNum;
                e.is_directory = (ftype == 2);
                // Read inode size if regular file
                if (!e.is_directory && inoNum <= R32(sb + 40)) {
                    std::vector<uint8_t> fino(inodeSize);
                    uint64_t foff = partOff + (uint64_t)inodeTblBlk * blkSize + (uint64_t)(inoNum - 1) * inodeSize;
                    if (dev.Read(foff, fino.data(), inodeSize)) {
                        e.size_bytes = R32(fino.data() + 4);
                        if (extractTarget && outBytes && LowerStr(name) == LowerStr(*extractTarget) && e.size_bytes <= 16ULL * 1024 * 1024) {
                            uint32_t fflags = R32(fino.data() + 32);
                            uint64_t fblk = ((fflags & 0x80000u) && R16(fino.data() + 40) == 0xF30A)
                                ? (R32(fino.data() + 40 + 12 + 8) | ((uint64_t)R16(fino.data() + 40 + 12 + 6) << 32))
                                : R32(fino.data() + 40);
                            if (fblk > 0) {
                                outBytes->assign((size_t)e.size_bytes, 0);
                                dev.Read(partOff + fblk * blkSize, outBytes->data(), (size_t)e.size_bytes);
                            }
                        }
                    }
                }
                out.push_back(std::move(e));
            }
        }
        pos += recLen;
    }
    return !out.empty();
}

// =========================================================================
// 4. FAT16 / FAT32 Root Directory Explorer
// =========================================================================
bool ListFatRoot(blk::IBlockDevice& dev, uint64_t partOff, std::vector<FsEntry>& out,
                 const std::string* extractTarget, std::vector<uint8_t>* outBytes) {
    uint8_t bpb[512]{};
    if (!dev.Read(partOff, bpb, 512)) return false;
    bool isFat32 = (std::memcmp(bpb + 82, "FAT32   ", 8) == 0);
    bool isFat16 = (std::memcmp(bpb + 54, "FAT16   ", 8) == 0 || std::memcmp(bpb + 54, "FAT12   ", 8) == 0);
    if (!isFat32 && !isFat16) return false;

    uint16_t bps = R16(bpb + 11); if (bps == 0) bps = 512;
    uint8_t  spc = bpb[13]; if (spc == 0) spc = 1;
    uint16_t rsvd = R16(bpb + 14);
    uint8_t  numFats = bpb[16];
    uint16_t rootEnt = R16(bpb + 17);
    uint32_t fatSz = R16(bpb + 22) ? R16(bpb + 22) : R32(bpb + 36);
    uint64_t rootSec = rsvd + (uint64_t)numFats * fatSz;
    uint64_t dataSec = rootSec + (((uint64_t)rootEnt * 32 + bps - 1) / bps);
    uint64_t rootOff = isFat32
        ? partOff + (dataSec + (uint64_t)(R32(bpb + 44) - 2) * spc) * bps
        : partOff + rootSec * bps;

    std::vector<uint8_t> rbuf(16384, 0);
    if (!dev.Read(rootOff, rbuf.data(), rbuf.size())) return false;
    for (size_t i = 0; i + 32 <= rbuf.size(); i += 32) {
        uint8_t first = rbuf[i];
        if (first == 0x00) break;
        if (first == 0xE5 || rbuf[i + 11] == 0x0F || (rbuf[i + 11] & 0x08)) continue;
        std::string nm(reinterpret_cast<const char*>(rbuf.data() + i), 8);
        std::string ex(reinterpret_cast<const char*>(rbuf.data() + i + 8), 3);
        while (!nm.empty() && nm.back() == ' ') nm.pop_back();
        while (!ex.empty() && ex.back() == ' ') ex.pop_back();
        std::string full = ex.empty() ? nm : (nm + "." + ex);
        uint32_t clus = R16(rbuf.data() + i + 26) | ((uint32_t)R16(rbuf.data() + i + 20) << 16);
        uint32_t fsz  = R32(rbuf.data() + i + 28);
        bool isDir    = (rbuf[i + 11] & 0x10) != 0;
        out.push_back({ full, "/" + full, fsz, clus, isDir });
        if (!isDir && clus >= 2 && extractTarget && outBytes && LowerStr(full) == LowerStr(*extractTarget)) {
            uint64_t foff = partOff + (dataSec + (uint64_t)(clus - 2) * spc) * bps;
            size_t n = (size_t)std::min<uint32_t>(fsz, 16u * 1024u * 1024u);
            outBytes->assign(n, 0);
            dev.Read(foff, outBytes->data(), n);
        }
    }
    return true;
}

} // namespace

bool ProbeApfsContainer(blk::IBlockDevice& dev, uint64_t part_offset, ApfsVolumeSummary& out) {
    out = {};
    uint8_t hdr[4096]{};
    if (!dev.Read(part_offset, hdr, sizeof(hdr))) return false;
    if (std::memcmp(hdr + 32, "NXSB", 4) != 0) return false;

    uint32_t blkSize = R32(hdr + 36);
    if (blkSize < 4096 || blkSize > 65536 || (blkSize & (blkSize - 1)) != 0) blkSize = 4096;
    out.valid = true;
    out.block_size = blkSize;
    out.container_blocks = R64(hdr + 40);
    uint64_t containerOmapBlk = R64(hdr + 160);
    uint64_t vol0Oid = R64(hdr + 184);

    uint64_t volPaddr = 0;
    if (containerOmapBlk > 0 && vol0Oid > 0 &&
        ApfsOmapLookup(dev, part_offset, blkSize, containerOmapBlk, vol0Oid, volPaddr)) {
        std::vector<uint8_t> vbuf(blkSize);
        if (dev.Read(part_offset + volPaddr * blkSize, vbuf.data(), blkSize) &&
            std::memcmp(vbuf.data() + 32, "APSB", 4) == 0) {
            out.omap_oid = R64(vbuf.data() + 128);
            out.root_tree_oid = R64(vbuf.data() + 136);
            out.num_files = R64(vbuf.data() + 616);
            out.num_dirs  = R64(vbuf.data() + 624);
            if (blkSize >= 960) {
                const char* vn = reinterpret_cast<const char*>(vbuf.data() + 704);
                out.volume_name.assign(vn, strnlen(vn, 255));
            }
        }
    }
    if (out.volume_name.empty()) out.volume_name = "Macintosh HD (APFS)";
    return true;
}

bool ListImageFiles(const std::wstring& image_path, std::string& out_fs_type,
                    std::vector<FsEntry>& out_entries, std::string* err) {
    out_entries.clear();
    out_fs_type.clear();

    auto dev = blk::OpenDisk(image_path, true, blk::DiskFormat::Auto, err);
    if (!dev) return false;

    // Collect candidate partition start offsets (0 plus any GPT/MBR/APM partition offsets)
    std::vector<uint64_t> offsets = { 0 };
    features::DiskInspection ins{};
    if (features::InspectDisk(image_path, ins)) {
        for (const auto& p : ins.partitions) {
            uint64_t off = p.start_lba * 512ULL;
            if (std::find(offsets.begin(), offsets.end(), off) == offsets.end()) offsets.push_back(off);
        }
    }

    for (uint64_t off : offsets) {
        // 1. Apple APFS Container/Volume
        ApfsVolumeSummary apfs{};
        if (ProbeApfsContainer(*dev, off, apfs)) {
            out_fs_type = "Apple APFS (" + apfs.volume_name + ")";
            if (apfs.omap_oid > 0 && apfs.root_tree_oid > 0) {
                ApfsListAndExtract(*dev, off, apfs, out_entries, nullptr, nullptr);
            }
            return true;
        }
        // 2. ISO-9660
        uint8_t pvd[2048]{};
        if (dev->Read(off + 32768, pvd, sizeof(pvd)) && std::memcmp(pvd + 1, "CD001", 5) == 0) {
            out_fs_type = "ISO-9660";
            uint32_t rootLba = R32(pvd + 156 + 2);
            uint32_t rootSz  = R32(pvd + 156 + 10);
            WalkIsoDir(*dev, off, rootLba, rootSz, "", 0, out_entries, nullptr, nullptr);
            return true;
        }
        // 3. Linux ext4/ext3/ext2
        if (ListExt4Root(*dev, off, out_entries, nullptr, nullptr)) {
            out_fs_type = "Linux ext4";
            return true;
        }
        // 4. FAT16/FAT32
        if (ListFatRoot(*dev, off, out_entries, nullptr, nullptr)) {
            out_fs_type = "FAT16/FAT32";
            return true;
        }
    }

    if (err) *err = "No supported browsable filesystem (APFS/ISO-9660/ext4/FAT) found.";
    return false;
}

bool ExtractImageFile(const std::wstring& image_path, const std::string& target_name,
                      const std::wstring& host_out_path, std::string* err) {
    auto dev = blk::OpenDisk(image_path, true, blk::DiskFormat::Auto, err);
    if (!dev) return false;

    std::vector<uint64_t> offsets = { 0 };
    features::DiskInspection ins{};
    if (features::InspectDisk(image_path, ins)) {
        for (const auto& p : ins.partitions) {
            uint64_t off = p.start_lba * 512ULL;
            if (std::find(offsets.begin(), offsets.end(), off) == offsets.end()) offsets.push_back(off);
        }
    }

    std::vector<uint8_t> extracted;
    std::vector<FsEntry> dummy;
    for (uint64_t off : offsets) {
        ApfsVolumeSummary apfs{};
        if (ProbeApfsContainer(*dev, off, apfs) && apfs.omap_oid > 0 && apfs.root_tree_oid > 0) {
            ApfsListAndExtract(*dev, off, apfs, dummy, &target_name, &extracted);
            if (!extracted.empty()) break;
        }
        uint8_t pvd[2048]{};
        if (dev->Read(off + 32768, pvd, sizeof(pvd)) && std::memcmp(pvd + 1, "CD001", 5) == 0) {
            uint32_t rootLba = R32(pvd + 156 + 2);
            uint32_t rootSz  = R32(pvd + 156 + 10);
            WalkIsoDir(*dev, off, rootLba, rootSz, "", 0, dummy, &target_name, &extracted);
            if (!extracted.empty()) break;
        }
        ListExt4Root(*dev, off, dummy, &target_name, &extracted);
        if (!extracted.empty()) break;
        ListFatRoot(*dev, off, dummy, &target_name, &extracted);
        if (!extracted.empty()) break;
    }

    if (extracted.empty()) {
        if (err) *err = "File not found inside disk image: " + target_name;
        return false;
    }

    std::error_code ec;
    fs::create_directories(fs::path(host_out_path).parent_path(), ec);
    std::ofstream of{fs::path(host_out_path), std::ios::binary};
    if (!of) { if (err) *err = "Cannot create host output file."; return false; }
    of.write(reinterpret_cast<const char*>(extracted.data()), extracted.size());
    return true;
}

} // namespace noware::v13
