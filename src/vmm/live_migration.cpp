// NoWare Live RAM Snapshots, Instant Restore & Multi-Round Live Migration (src/vmm/live_migration.cpp)
// Sparse zero-run compressed full-VM checkpoints (NWLM v1 format) + pre-copy
// dirty-page convergence for instant restore and LAN migration between nowared nodes.

#include "noware/v212_features.h"
#include <algorithm>
#include <cstring>
#include <fstream>

namespace noware::migrate {

namespace {
constexpr uint32_t kSnapMagic = 0x4D4C574Eu; // "NWLM"
constexpr uint32_t kSnapVersion = 1;

void WriteU32(std::ostream& os, uint32_t v) { os.write(reinterpret_cast<const char*>(&v), 4); }
void WriteU64(std::ostream& os, uint64_t v) { os.write(reinterpret_cast<const char*>(&v), 8); }
bool ReadU32(std::istream& is, uint32_t& v) { return (bool)is.read(reinterpret_cast<char*>(&v), 4); }
bool ReadU64(std::istream& is, uint64_t& v) { return (bool)is.read(reinterpret_cast<char*>(&v), 8); }
} // namespace

uint32_t ComputeCrc32(const uint8_t* data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(crc & 1u));
        }
    }
    return ~crc;
}

// Sparse RLE encoder optimized for guest RAM (tag 0x00 + u32 count = zero run;
// tag 0x01 + u32 count + raw bytes = literal run).
std::vector<uint8_t> CompressSparseRam(const uint8_t* ram, size_t len) {
    std::vector<uint8_t> out;
    out.reserve(std::min<size_t>(len / 2 + 64, 64u * 1024u * 1024u));
    size_t i = 0;
    while (i < len) {
        if (ram[i] == 0) {
            size_t j = i;
            while (j < len && ram[j] == 0 && (j - i) < 0x7FFFFFFFu) ++j;
            if (j - i >= 8) {
                uint32_t cnt = (uint32_t)(j - i);
                out.push_back(0x00);
                for (int k = 0; k < 4; ++k) out.push_back((uint8_t)((cnt >> (k * 8)) & 0xFF));
                i = j;
                continue;
            }
        }
        size_t start = i;
        while (i < len && (i - start) < 0x10000u) {
            if (ram[i] == 0) {
                size_t z = i;
                while (z < len && ram[z] == 0 && (z - i) < 8) ++z;
                if (z - i >= 8) break;
            }
            ++i;
        }
        uint32_t cnt = (uint32_t)(i - start);
        out.push_back(0x01);
        for (int k = 0; k < 4; ++k) out.push_back((uint8_t)((cnt >> (k * 8)) & 0xFF));
        out.insert(out.end(), ram + start, ram + i);
    }
    return out;
}

bool DecompressSparseRam(const uint8_t* comp, size_t comp_len, size_t expected_len, std::vector<uint8_t>& out) {
    out.clear();
    out.reserve(expected_len);
    size_t p = 0;
    while (p < comp_len) {
        if (p + 5 > comp_len) return false;
        uint8_t tag = comp[p++];
        uint32_t cnt = (uint32_t)comp[p] | ((uint32_t)comp[p + 1] << 8) |
                       ((uint32_t)comp[p + 2] << 16) | ((uint32_t)comp[p + 3] << 24);
        p += 4;
        if (out.size() + cnt > expected_len) return false;
        if (tag == 0x00) {
            out.insert(out.end(), cnt, 0);
        } else if (tag == 0x01) {
            if (p + cnt > comp_len) return false;
            out.insert(out.end(), comp + p, comp + p + cnt);
            p += cnt;
        } else {
            return false;
        }
    }
    return out.size() == expected_len;
}

bool CaptureLiveSnapshot(const std::string& vm_id,
                         const std::vector<VcpuStateRecord>& vcpus,
                         const uint8_t* ram, size_t ram_len,
                         const std::vector<uint8_t>& device_state,
                         LiveSnapshot& out) {
    if (!ram && ram_len > 0) return false;
    out.vm_id = vm_id;
    out.ram_size = ram_len;
    out.vcpus = vcpus;
    out.device_state = device_state;
    out.ram_crc32 = ComputeCrc32(ram, ram_len);
    out.compressed_ram = CompressSparseRam(ram, ram_len);
    out.generation++;
    return true;
}

bool SaveLiveSnapshotFile(const std::string& path, const LiveSnapshot& snap, std::string* err) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) {
        if (err) *err = "Failed to open snapshot file for writing: " + path;
        return false;
    }
    WriteU32(f, kSnapMagic);
    WriteU32(f, kSnapVersion);
    WriteU64(f, snap.ram_size);
    WriteU32(f, snap.ram_crc32);
    WriteU64(f, snap.generation);
    WriteU32(f, (uint32_t)snap.vm_id.size());
    f.write(snap.vm_id.data(), (std::streamsize)snap.vm_id.size());
    WriteU32(f, (uint32_t)snap.vcpus.size());
    for (const auto& vc : snap.vcpus) {
        f.write(reinterpret_cast<const char*>(&vc), sizeof(vc));
    }
    WriteU32(f, (uint32_t)snap.device_state.size());
    if (!snap.device_state.empty()) {
        f.write(reinterpret_cast<const char*>(snap.device_state.data()), (std::streamsize)snap.device_state.size());
    }
    WriteU32(f, (uint32_t)snap.compressed_ram.size());
    if (!snap.compressed_ram.empty()) {
        f.write(reinterpret_cast<const char*>(snap.compressed_ram.data()), (std::streamsize)snap.compressed_ram.size());
    }
    return (bool)f;
}

bool LoadLiveSnapshotFile(const std::string& path, LiveSnapshot& out, std::string* err) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        if (err) *err = "Failed to open snapshot file: " + path;
        return false;
    }
    uint32_t magic = 0, ver = 0, id_len = 0, nv = 0, dev_len = 0, cram_len = 0;
    if (!ReadU32(f, magic) || magic != kSnapMagic || !ReadU32(f, ver) || ver != kSnapVersion) {
        if (err) *err = "Invalid NWLM snapshot header";
        return false;
    }
    if (!ReadU64(f, out.ram_size) || !ReadU32(f, out.ram_crc32) || !ReadU64(f, out.generation) || !ReadU32(f, id_len)) {
        return false;
    }
    if (id_len > 4096) return false;
    out.vm_id.resize(id_len);
    if (id_len > 0 && !f.read(out.vm_id.data(), id_len)) return false;

    if (!ReadU32(f, nv) || nv > 256) return false;
    out.vcpus.resize(nv);
    for (uint32_t i = 0; i < nv; ++i) {
        if (!f.read(reinterpret_cast<char*>(&out.vcpus[i]), sizeof(VcpuStateRecord))) return false;
    }
    if (!ReadU32(f, dev_len) || dev_len > 64u * 1024u * 1024u) return false;
    out.device_state.resize(dev_len);
    if (dev_len > 0 && !f.read(reinterpret_cast<char*>(out.device_state.data()), dev_len)) return false;

    if (!ReadU32(f, cram_len) || cram_len > 512u * 1024u * 1024u) return false;
    out.compressed_ram.resize(cram_len);
    if (cram_len > 0 && !f.read(reinterpret_cast<char*>(out.compressed_ram.data()), cram_len)) return false;
    return true;
}

bool RestoreRamFromSnapshot(const LiveSnapshot& snap, std::vector<uint8_t>& out_ram) {
    if (!DecompressSparseRam(snap.compressed_ram.data(), snap.compressed_ram.size(),
                             static_cast<size_t>(snap.ram_size), out_ram)) {
        return false;
    }
    return ComputeCrc32(out_ram.data(), out_ram.size()) == snap.ram_crc32;
}

void LiveMigrationSession::Begin(const uint8_t* initial_ram, size_t ram_len) {
    shadow_copy_.assign(ram_len, 0);
    if (initial_ram && ram_len > 0) {
        // Start with inverted sentinel on first byte of non-zero pages so round 0 sends all non-zero pages
        std::memset(shadow_copy_.data(), 0, ram_len);
    }
    round_ = 0;
    total_pages_sent_ = 0;
}

MigrationDeltaFrame LiveMigrationSession::ProduceDeltaRound(
    const uint8_t* current_ram, size_t ram_len, bool final_stop_and_copy,
    const std::vector<VcpuStateRecord>& vcpus, const std::vector<uint8_t>& device_state) {
    MigrationDeltaFrame frame;
    frame.round = round_++;
    frame.is_final_stop_and_copy = final_stop_and_copy;
    if (shadow_copy_.size() != ram_len) shadow_copy_.assign(ram_len, 0);

    std::vector<uint8_t> dirty_raw;
    size_t pages = (ram_len + kPageSize - 1) / kPageSize;
    for (size_t pg = 0; pg < pages; ++pg) {
        size_t off = pg * kPageSize;
        size_t sz = std::min<size_t>(kPageSize, ram_len - off);
        if (std::memcmp(current_ram + off, shadow_copy_.data() + off, sz) != 0) {
            frame.page_indices.push_back(pg);
            dirty_raw.insert(dirty_raw.end(), current_ram + off, current_ram + off + sz);
            if (sz < kPageSize) dirty_raw.insert(dirty_raw.end(), kPageSize - sz, 0);
            std::memcpy(shadow_copy_.data() + off, current_ram + off, sz);
        }
    }
    total_pages_sent_ += frame.page_indices.size();
    frame.compressed_pages = CompressSparseRam(dirty_raw.data(), dirty_raw.size());
    if (final_stop_and_copy) {
        frame.final_vcpus = vcpus;
        frame.final_device_state = device_state;
    }
    return frame;
}

bool LiveMigrationSession::ApplyDeltaFrame(const MigrationDeltaFrame& frame,
                                           std::vector<uint8_t>& target_ram,
                                           std::vector<VcpuStateRecord>* out_vcpus,
                                           std::vector<uint8_t>* out_device_state) {
    size_t expected = frame.page_indices.size() * kPageSize;
    std::vector<uint8_t> raw;
    if (!DecompressSparseRam(frame.compressed_pages.data(), frame.compressed_pages.size(), expected, raw)) {
        return false;
    }
    for (size_t i = 0; i < frame.page_indices.size(); ++i) {
        size_t off = static_cast<size_t>(frame.page_indices[i]) * kPageSize;
        if (off >= target_ram.size()) return false;
        size_t sz = std::min<size_t>(kPageSize, target_ram.size() - off);
        std::memcpy(target_ram.data() + off, raw.data() + i * kPageSize, sz);
    }
    if (frame.is_final_stop_and_copy) {
        if (out_vcpus) *out_vcpus = frame.final_vcpus;
        if (out_device_state) *out_device_state = frame.final_device_state;
    }
    return true;
}

} // namespace noware::migrate
