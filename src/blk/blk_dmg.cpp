// Native Apple macOS .dmg (UDIF koly + XML plist blkx/mish + Zlib/UDZO + ADC + Raw/UDRW) Block Device
// Zero external dependencies (includes built-in RFC 1950/1951 DEFLATE/zlib & Apple ADC decompressors).

#define NOMINMAX
#include "blk_internal.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace noware::blk::detail {

namespace {

// ---- Built-in Base64 Decoder for UDIF XML <data> blocks ----
std::vector<uint8_t> Base64Decode(const std::string& in) {
    static const int8_t kDec[256] = {
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63,
        52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-1,-1,-1,
        -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,
        15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
        -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,
        41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
    };
    std::vector<uint8_t> out;
    out.reserve((in.size() * 3) / 4);
    uint32_t val = 0;
    int bits = -8;
    for (unsigned char c : in) {
        if (c == '=') break;
        int8_t d = kDec[c];
        if (d < 0) continue;
        val = (val << 6) | (uint32_t)d;
        bits += 6;
        if (bits >= 0) {
            out.push_back((uint8_t)((val >> bits) & 0xFF));
            bits -= 8;
        }
    }
    return out;
}

// ---- Built-in RFC 1950/1951 Zlib / DEFLATE Decompressor (for Apple UDZO chunks) ----
struct BitReader {
    const uint8_t* data = nullptr;
    size_t len = 0;
    size_t pos = 0;
    uint32_t bitbuf = 0;
    int bitcnt = 0;

    bool Need(int n) {
        while (bitcnt < n) {
            if (pos >= len) return false;
            bitbuf |= ((uint32_t)data[pos++]) << bitcnt;
            bitcnt += 8;
        }
        return true;
    }
    uint32_t ReadBits(int n) {
        if (n == 0) return 0;
        if (!Need(n)) return 0;
        uint32_t v = bitbuf & ((1u << n) - 1u);
        bitbuf >>= n;
        bitcnt -= n;
        return v;
    }
    void AlignByte() {
        int drop = bitcnt & 7;
        bitbuf >>= drop;
        bitcnt -= drop;
    }
    bool ReadBytes(uint8_t* dst, size_t n) {
        AlignByte();
        for (size_t i = 0; i < n; ++i) {
            if (bitcnt >= 8) {
                dst[i] = (uint8_t)(bitbuf & 0xFF);
                bitbuf >>= 8;
                bitcnt -= 8;
            } else if (pos < len) {
                dst[i] = data[pos++];
            } else {
                return false;
            }
        }
        return true;
    }
};

struct HuffTable {
    static constexpr int kMaxBits = 15;
    int count[kMaxBits + 1]{};
    int symbol[288]{};

    bool Build(const int* lengths, int num_syms) {
        std::memset(count, 0, sizeof(count));
        for (int i = 0; i < num_syms; ++i) {
            if (lengths[i] < 0 || lengths[i] > kMaxBits) return false;
            count[lengths[i]]++;
        }
        int offs[kMaxBits + 1]{};
        for (int b = 1; b < kMaxBits; ++b) offs[b + 1] = offs[b] + count[b];
        for (int i = 0; i < num_syms; ++i) {
            if (lengths[i] != 0) symbol[offs[lengths[i]]++] = i;
        }
        return true;
    }

    int Decode(BitReader& br) const {
        int code = 0, first = 0, index = 0;
        for (int len = 1; len <= kMaxBits; ++len) {
            if (!br.Need(1)) return -1;
            code |= (int)br.ReadBits(1);
            int c = count[len];
            if (code - c < first) return symbol[index + (code - first)];
            index += c;
            first = (first + c) << 1;
            code <<= 1;
        }
        return -1;
    }
};

bool InflateZlib(const uint8_t* src, size_t srcLen, std::vector<uint8_t>& out, size_t maxOut) {
    out.clear();
    if (srcLen < 2) return false;
    // Skip 2-byte zlib header (CMF/FLG) if valid CM=8 and (CMF*256+FLG)%31==0
    size_t start = 0;
    if ((src[0] & 0x0F) == 8 && ((((uint32_t)src[0] << 8) | src[1]) % 31) == 0) {
        start = 2;
        if (src[1] & 0x20) start += 4; // FDICT
        if (start > srcLen) return false;
    }

    BitReader br{ src + start, srcLen - start, 0, 0, 0 };
    static const int kLenBase[29]  = { 3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258 };
    static const int kLenExtra[29] = { 0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0 };
    static const int kDstBase[30]  = { 1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577 };
    static const int kDstExtra[30] = { 0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13 };
    static const int kOrder[19]    = { 16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15 };

    bool bfinal = false;
    while (!bfinal) {
        if (!br.Need(3)) return false;
        bfinal = br.ReadBits(1) != 0;
        uint32_t btype = br.ReadBits(2);
        if (btype == 0) {
            uint8_t hdr[4]{};
            if (!br.ReadBytes(hdr, 4)) return false;
            uint16_t len = (uint16_t)(hdr[0] | (hdr[1] << 8));
            uint16_t nlen = (uint16_t)(hdr[2] | (hdr[3] << 8));
            if ((uint16_t)(len ^ 0xFFFFu) != nlen) return false;
            if (out.size() + len > maxOut) return false;
            size_t old = out.size();
            out.resize(old + len);
            if (!br.ReadBytes(out.data() + old, len)) return false;
        } else if (btype == 1 || btype == 2) {
            HuffTable litLen, distTab;
            if (btype == 1) {
                int ll[288]{}, dl[32]{};
                for (int i = 0; i <= 143; ++i) ll[i] = 8;
                for (int i = 144; i <= 255; ++i) ll[i] = 9;
                for (int i = 256; i <= 279; ++i) ll[i] = 7;
                for (int i = 280; i <= 287; ++i) ll[i] = 8;
                for (int i = 0; i < 32; ++i) dl[i] = 5;
                litLen.Build(ll, 288);
                distTab.Build(dl, 32);
            } else {
                int hlit = (int)br.ReadBits(5) + 257;
                int hdist = (int)br.ReadBits(5) + 1;
                int hclen = (int)br.ReadBits(4) + 4;
                if (hlit > 286 || hdist > 30) return false;
                int cl[19]{};
                for (int i = 0; i < hclen; ++i) cl[kOrder[i]] = (int)br.ReadBits(3);
                HuffTable codeTab;
                if (!codeTab.Build(cl, 19)) return false;
                int lens[320]{};
                int idx = 0;
                while (idx < hlit + hdist) {
                    int sym = codeTab.Decode(br);
                    if (sym < 0) return false;
                    if (sym < 16) {
                        lens[idx++] = sym;
                    } else if (sym == 16) {
                        if (idx == 0) return false;
                        int rep = 3 + (int)br.ReadBits(2);
                        int prev = lens[idx - 1];
                        while (rep-- && idx < hlit + hdist) lens[idx++] = prev;
                    } else if (sym == 17) {
                        int rep = 3 + (int)br.ReadBits(3);
                        while (rep-- && idx < hlit + hdist) lens[idx++] = 0;
                    } else if (sym == 18) {
                        int rep = 11 + (int)br.ReadBits(7);
                        while (rep-- && idx < hlit + hdist) lens[idx++] = 0;
                    }
                }
                if (!litLen.Build(lens, hlit) || !distTab.Build(lens + hlit, hdist)) return false;
            }
            for (;;) {
                int sym = litLen.Decode(br);
                if (sym < 0) return false;
                if (sym < 256) {
                    if (out.size() >= maxOut) return false;
                    out.push_back((uint8_t)sym);
                } else if (sym == 256) {
                    break;
                } else {
                    int li = sym - 257;
                    if (li < 0 || li >= 29) return false;
                    int length = kLenBase[li] + (int)br.ReadBits(kLenExtra[li]);
                    int di = distTab.Decode(br);
                    if (di < 0 || di >= 30) return false;
                    int dist = kDstBase[di] + (int)br.ReadBits(kDstExtra[di]);
                    if ((size_t)dist > out.size() || out.size() + length > maxOut) return false;
                    for (int k = 0; k < length; ++k) {
                        out.push_back(out[out.size() - (size_t)dist]);
                    }
                }
            }
        } else {
            return false;
        }
    }
    return true;
}

// ---- Built-in Apple Data Compression (ADC, type 0x80000004) Decompressor ----
bool DecompressAdc(const uint8_t* src, size_t srcLen, std::vector<uint8_t>& out, size_t maxOut) {
    out.clear();
    size_t p = 0;
    while (p < srcLen && out.size() < maxOut) {
        uint8_t b = src[p++];
        if (b & 0x80) {
            size_t cnt = (b & 0x7F) + 1;
            if (p + cnt > srcLen || out.size() + cnt > maxOut) break;
            out.insert(out.end(), src + p, src + p + cnt);
            p += cnt;
        } else if (b & 0x40) {
            if (p + 2 > srcLen) break;
            size_t cnt = (b & 0x3F) + 4;
            size_t off = (((size_t)src[p] << 8) | src[p + 1]) + 1;
            p += 2;
            if (off > out.size()) return false;
            for (size_t i = 0; i < cnt && out.size() < maxOut; ++i) out.push_back(out[out.size() - off]);
        } else {
            if (p + 1 > srcLen) break;
            size_t cnt = ((b & 0x3C) >> 2) + 3;
            size_t off = ((((size_t)(b & 0x03)) << 8) | src[p++]) + 1;
            if (off > out.size()) return false;
            for (size_t i = 0; i < cnt && out.size() < maxOut; ++i) out.push_back(out[out.size() - off]);
        }
    }
    return true;
}

struct DmgChunk {
    uint32_t type = 0;
    uint64_t start_sector = 0;
    uint64_t sector_count = 0;
    uint64_t comp_offset = 0;
    uint64_t comp_length = 0;
};

class DmgBlockDevice : public IBlockDevice {
public:
    bool Open(const std::wstring& path, bool read_only, std::string* err) {
        if (!file_.Open(path, true, false, err)) return false;
        uint64_t fsz = file_.GetFileSize(err);
        info_.format = DiskFormat::Dmg;
        info_.path = path;
        info_.actual_size = fsz;
        info_.sector_size = 512;
        info_.read_only = true; // UDIF DMGs are read-only (wrap with CoW overlay for writes!)

        // Check for 512-byte Apple UDIF 'koly' trailer at EOF - 512
        if (fsz >= 512) {
            uint8_t koly[512]{};
            if (file_.ReadAt(fsz - 512, koly, 512, nullptr) && std::memcmp(koly, "koly", 4) == 0) {
                uint64_t data_fork_off = ReadBE64(koly + 24);
                uint64_t xml_off       = ReadBE64(koly + 216);
                uint64_t xml_len       = ReadBE64(koly + 224);
                uint64_t total_sectors = ReadBE64(koly + 492);
                if (xml_len > 0 && xml_len <= 16ULL * 1024 * 1024 && xml_off + xml_len <= fsz) {
                    std::string xml((size_t)xml_len, '\0');
                    if (file_.ReadAt(xml_off, xml.data(), xml.size(), err)) {
                        ParseBlkxXml(xml, data_fork_off);
                    }
                }
                if (!chunks_.empty()) {
                    is_udif_ = true;
                    std::sort(chunks_.begin(), chunks_.end(), [](const DmgChunk& a, const DmgChunk& b) {
                        return a.start_sector < b.start_sector;
                    });
                    uint64_t max_sec = total_sectors;
                    for (const auto& c : chunks_) {
                        max_sec = std::max(max_sec, c.start_sector + c.sector_count);
                    }
                    info_.virtual_size = max_sec * 512ULL;
                    info_.is_dynamic = true;
                    bool has_zlib = false, has_adc = false;
                    for (const auto& c : chunks_) {
                        if (c.type == 0x80000005u) has_zlib = true;
                        else if (c.type == 0x80000004u) has_adc = true;
                    }
                    if (has_zlib) info_.subtype = "Apple UDIF (UDZO zlib)";
                    else if (has_adc) info_.subtype = "Apple UDIF (ADC)";
                    else info_.subtype = "Apple UDIF (UDRW/Raw)";
                    return true;
                }
            }
        }

        // Fallback: Uncompressed Raw macOS .dmg (UDRW / UDTO / raw HFS+ / APFS image)
        is_udif_ = false;
        if (!read_only) {
            file_.Close();
            if (file_.Open(path, false, false, nullptr)) {
                info_.read_only = false;
            } else {
                file_.Open(path, true, false, err);
                info_.read_only = true;
            }
        }
        info_.virtual_size = fsz;
        info_.is_dynamic = false;
        info_.subtype = "Apple Raw DMG (UDRW/UDTO)";
        return true;
    }

    const DiskInfo& Info() const override { return info_; }

    bool Read(uint64_t offset, void* buffer, size_t length, std::string* err) override {
        if (!is_udif_) {
            if (offset >= info_.virtual_size) {
                std::memset(buffer, 0, length);
                return true;
            }
            size_t avail = (size_t)std::min<uint64_t>(length, info_.virtual_size - offset);
            if (!file_.ReadAt(offset, buffer, avail, err)) return false;
            if (avail < length) std::memset(static_cast<uint8_t*>(buffer) + avail, 0, length - avail);
            return true;
        }

        std::lock_guard<std::mutex> lk(mtx_);
        auto* dst = static_cast<uint8_t*>(buffer);
        std::memset(dst, 0, length);
        size_t done = 0;

        while (done < length) {
            uint64_t cur_byte = offset + done;
            uint64_t cur_sec  = cur_byte / 512ULL;
            size_t sec_off    = (size_t)(cur_byte % 512ULL);

            // Binary search for chunk covering cur_sec
            const DmgChunk* hit = nullptr;
            size_t lo = 0, hi = chunks_.size();
            while (lo < hi) {
                size_t mid = lo + (hi - lo) / 2;
                const auto& c = chunks_[mid];
                if (cur_sec < c.start_sector) hi = mid;
                else if (cur_sec >= c.start_sector + c.sector_count) lo = mid + 1;
                else { hit = &c; break; }
            }

            if (!hit) {
                // Gap between partitions/chunks -> zeros until next chunk or end
                size_t step = (size_t)std::min<uint64_t>(length - done, 512ULL - sec_off);
                done += step;
                continue;
            }

            uint64_t chunk_byte_off = (cur_sec - hit->start_sector) * 512ULL + sec_off;
            uint64_t chunk_total_bytes = hit->sector_count * 512ULL;
            size_t to_copy = (size_t)std::min<uint64_t>(length - done, chunk_total_bytes - chunk_byte_off);

            if (hit->type == 0x00000000u || hit->type == 0x00000002u) {
                // Zero-fill / ignored chunk (dst already zeroed)
                done += to_copy;
            } else if (hit->type == 0x00000001u) {
                // Raw uncompressed chunk
                if (!file_.ReadAt(hit->comp_offset + chunk_byte_off, dst + done, to_copy, err)) return false;
                done += to_copy;
            } else if (hit->type == 0x80000005u || hit->type == 0x80000004u) {
                // Compressed chunk (zlib or ADC) with single-chunk cache
                if (!EnsureChunkDecompressed(*hit, err)) return false;
                if (chunk_byte_off < cache_data_.size()) {
                    size_t avail = (size_t)std::min<uint64_t>(to_copy, cache_data_.size() - chunk_byte_off);
                    std::memcpy(dst + done, cache_data_.data() + chunk_byte_off, avail);
                }
                done += to_copy;
            } else {
                // Unsupported codec (e.g. bzip2/LZFSE) -> return zeros safely
                done += to_copy;
            }
        }
        return true;
    }

    bool Write(uint64_t offset, const void* buffer, size_t length, std::string* err) override {
        if (!is_udif_ && !info_.read_only) {
            return file_.WriteAt(offset, buffer, length, err);
        }
        if (err) *err = "Compressed Apple UDIF .dmg is read-only (attach with CoW overlay for writes)";
        return false;
    }

    bool Flush(std::string* err) override {
        return is_udif_ ? true : file_.Flush(err);
    }

private:
    void ParseBlkxXml(const std::string& xml, uint64_t data_fork_off) {
        size_t blkx_pos = xml.find("<key>blkx</key>");
        if (blkx_pos == std::string::npos) return;
        size_t pos = blkx_pos;
        while ((pos = xml.find("<data>", pos)) != std::string::npos) {
            size_t end = xml.find("</data>", pos + 6);
            if (end == std::string::npos) break;
            std::string b64 = xml.substr(pos + 6, end - (pos + 6));
            pos = end + 7;
            auto raw = Base64Decode(b64);
            if (raw.size() < 204 || std::memcmp(raw.data(), "mish", 4) != 0) continue;

            uint64_t base_sec = ReadBE64(raw.data() + 8);
            uint64_t base_data_off = ReadBE64(raw.data() + 24);
            uint32_t num_chunks = ReadBE32(raw.data() + 200);
            for (uint32_t i = 0; i < num_chunks; ++i) {
                size_t off = 204 + (size_t)i * 40;
                if (off + 40 > raw.size()) break;
                uint32_t ctype = ReadBE32(raw.data() + off);
                if (ctype == 0xFFFFFFFFu) break;
                if (ctype == 0x7FFFFFFEu) continue; // comment
                uint64_t sec_num  = ReadBE64(raw.data() + off + 8);
                uint64_t sec_cnt  = ReadBE64(raw.data() + off + 16);
                uint64_t comp_off = ReadBE64(raw.data() + off + 24);
                uint64_t comp_len = ReadBE64(raw.data() + off + 32);
                if (sec_cnt == 0) continue;
                DmgChunk ch{};
                ch.type = ctype;
                ch.start_sector = base_sec + sec_num;
                ch.sector_count = sec_cnt;
                ch.comp_offset = data_fork_off + base_data_off + comp_off;
                ch.comp_length = comp_len;
                chunks_.push_back(ch);
            }
        }
    }

    bool EnsureChunkDecompressed(const DmgChunk& ch, std::string* err) {
        if (cache_valid_ && cache_start_sec_ == ch.start_sector && cache_comp_off_ == ch.comp_offset) {
            return true;
        }
        if (ch.comp_length > 64ULL * 1024 * 1024) {
            if (err) *err = "DMG compressed chunk too large";
            return false;
        }
        std::vector<uint8_t> comp((size_t)ch.comp_length);
        if (!file_.ReadAt(ch.comp_offset, comp.data(), comp.size(), err)) return false;

        size_t expected = (size_t)std::min<uint64_t>(ch.sector_count * 512ULL, 64ULL * 1024 * 1024);
        bool ok = false;
        if (ch.type == 0x80000005u) {
            ok = InflateZlib(comp.data(), comp.size(), cache_data_, expected + 4096);
        } else if (ch.type == 0x80000004u) {
            ok = DecompressAdc(comp.data(), comp.size(), cache_data_, expected + 4096);
        }
        if (!ok) {
            if (err) *err = "Failed to decompress Apple DMG chunk";
            return false;
        }
        cache_valid_ = true;
        cache_start_sec_ = ch.start_sector;
        cache_comp_off_ = ch.comp_offset;
        return true;
    }

    WinFile file_;
    DiskInfo info_{};
    bool is_udif_ = false;
    std::vector<DmgChunk> chunks_;
    std::mutex mtx_;
    bool cache_valid_ = false;
    uint64_t cache_start_sec_ = 0;
    uint64_t cache_comp_off_ = 0;
    std::vector<uint8_t> cache_data_;
};

} // namespace

std::unique_ptr<IBlockDevice> OpenDmg(const std::wstring& path, bool read_only, std::string* err) {
    auto dev = std::make_unique<DmgBlockDevice>();
    if (!dev->Open(path, read_only, err)) return nullptr;
    return dev;
}

} // namespace noware::blk::detail
