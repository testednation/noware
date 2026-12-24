// NoWare Virtual TPM 2.0 Persistent Encrypted NVRAM & BitLocker PCR Testing (src/vmm/vtpm_nvram.cpp)
// Implements SHA-256 PCR_Extend, NV index storage, BitLocker-style PCR-bound Seal/Unseal
// (PCRs 0/2/4/7/11), and encrypted + MAC-authenticated host-side NVRAM persistence.

#include "noware/v212_features.h"
#include <cstring>
#include <fstream>

namespace noware::vtpm {

namespace {
constexpr uint32_t kVtpmMagic = 0x5054574Eu; // "NWTP"
constexpr uint32_t kVtpmVersion = 1;

std::vector<uint8_t> HexToBytes(const std::string& hex) {
    std::vector<uint8_t> out(hex.size() / 2, 0);
    auto nib = [](char c) -> uint8_t {
        if (c >= '0' && c <= '9') return (uint8_t)(c - '0');
        if (c >= 'a' && c <= 'f') return (uint8_t)(10 + c - 'a');
        if (c >= 'A' && c <= 'F') return (uint8_t)(10 + c - 'A');
        return 0;
    };
    for (size_t i = 0; i < out.size(); ++i) {
        out[i] = (uint8_t)((nib(hex[i*2]) << 4) | nib(hex[i*2+1]));
    }
    return out;
}

std::vector<uint8_t> Sha256Bytes(const uint8_t* data, size_t len) {
    return HexToBytes(noware::assets::Sha256Hex(data, len));
}

// Deterministic SHA-256-CTR stream cipher XOR (self-contained, zero external dependencies)
void XorKeystream(const std::vector<uint8_t>& key32, const uint8_t* nonce16,
                  uint8_t* data, size_t len) {
    uint32_t ctr = 0;
    size_t pos = 0;
    while (pos < len) {
        uint8_t blk_in[32 + 16 + 4]{};
        std::memcpy(blk_in, key32.data(), std::min<size_t>(32, key32.size()));
        std::memcpy(blk_in + 32, nonce16, 16);
        blk_in[48] = (uint8_t)(ctr & 0xFF);
        blk_in[49] = (uint8_t)((ctr >> 8) & 0xFF);
        blk_in[50] = (uint8_t)((ctr >> 16) & 0xFF);
        blk_in[51] = (uint8_t)((ctr >> 24) & 0xFF);
        auto ks = Sha256Bytes(blk_in, sizeof(blk_in));
        size_t chunk = std::min<size_t>(32, len - pos);
        for (size_t i = 0; i < chunk; ++i) data[pos + i] ^= ks[i];
        pos += chunk;
        ctr++;
    }
}

std::vector<uint8_t> ComputeMac(const std::vector<uint8_t>& key32, const uint8_t* data, size_t len) {
    std::vector<uint8_t> buf;
    buf.reserve(key32.size() + len + 4);
    buf.insert(buf.end(), key32.begin(), key32.end());
    buf.insert(buf.end(), data, data + len);
    buf.push_back('M'); buf.push_back('A'); buf.push_back('C'); buf.push_back('1');
    return Sha256Bytes(buf.data(), buf.size());
}

void PushU32(std::vector<uint8_t>& b, uint32_t v) {
    for (int i = 0; i < 4; ++i) b.push_back((uint8_t)((v >> (i * 8)) & 0xFF));
}
bool PopU32(const std::vector<uint8_t>& b, size_t& pos, uint32_t& v) {
    if (pos + 4 > b.size()) return false;
    v = (uint32_t)b[pos] | ((uint32_t)b[pos+1] << 8) | ((uint32_t)b[pos+2] << 16) | ((uint32_t)b[pos+3] << 24);
    pos += 4;
    return true;
}

} // namespace

PersistentVtpm2::PersistentVtpm2() { Reset(); }

void PersistentVtpm2::Reset() {
    std::memset(pcrs_, 0, sizeof(pcrs_));
    nvram_.clear();
}

bool PersistentVtpm2::ExtendPcr(uint32_t pcr_idx, const uint8_t* data, size_t len) {
    if (pcr_idx >= 24) return false;
    auto event_hash = Sha256Bytes(data, len);
    uint8_t concat[64]{};
    std::memcpy(concat, pcrs_[pcr_idx], 32);
    std::memcpy(concat + 32, event_hash.data(), 32);
    auto next = Sha256Bytes(concat, sizeof(concat));
    std::memcpy(pcrs_[pcr_idx], next.data(), 32);
    return true;
}

std::vector<uint8_t> PersistentVtpm2::ReadPcr(uint32_t pcr_idx) const {
    if (pcr_idx >= 24) return {};
    return std::vector<uint8_t>(pcrs_[pcr_idx], pcrs_[pcr_idx] + 32);
}

bool PersistentVtpm2::WriteNvIndex(uint32_t nv_index, const std::vector<uint8_t>& data) {
    if (data.size() > 64u * 1024u) return false;
    nvram_[nv_index] = data;
    return true;
}

bool PersistentVtpm2::ReadNvIndex(uint32_t nv_index, std::vector<uint8_t>& out) const {
    auto it = nvram_.find(nv_index);
    if (it == nvram_.end()) return false;
    out = it->second;
    return true;
}

bool PersistentVtpm2::SealToPcrs(const std::vector<uint32_t>& pcr_indices,
                                 const std::vector<uint8_t>& secret,
                                 SealedBlob& out_blob) const {
    if (pcr_indices.empty()) return false;
    out_blob = {};
    out_blob.policy.required_pcrs = pcr_indices;

    std::vector<uint8_t> policy_material;
    for (uint32_t idx : pcr_indices) {
        if (idx >= 24) return false;
        auto d = ReadPcr(idx);
        out_blob.policy.expected_digests[idx] = d;
        policy_material.insert(policy_material.end(), d.begin(), d.end());
    }

    auto seal_key = Sha256Bytes(policy_material.data(), policy_material.size());
    static const uint8_t kSealNonce[16] = {
        'N','W','B','L','P','C','R','S','E','A','L','V','2','1','2','!'
    };
    out_blob.ciphertext = secret;
    XorKeystream(seal_key, kSealNonce, out_blob.ciphertext.data(), out_blob.ciphertext.size());
    out_blob.mac_sha256 = ComputeMac(seal_key, out_blob.ciphertext.data(), out_blob.ciphertext.size());
    return true;
}

bool PersistentVtpm2::UnsealFromPcrs(const SealedBlob& blob,
                                     std::vector<uint8_t>& out_secret,
                                     std::string* failure_reason) const {
    std::vector<uint8_t> policy_material;
    for (uint32_t idx : blob.policy.required_pcrs) {
        if (idx >= 24) {
            if (failure_reason) *failure_reason = "Invalid PCR index in policy";
            return false;
        }
        auto cur = ReadPcr(idx);
        auto it = blob.policy.expected_digests.find(idx);
        if (it == blob.policy.expected_digests.end() || it->second != cur) {
            if (failure_reason) {
                *failure_reason = "PCR " + std::to_string(idx) + " mismatch -> BitLocker recovery required";
            }
            return false;
        }
        policy_material.insert(policy_material.end(), cur.begin(), cur.end());
    }

    auto seal_key = Sha256Bytes(policy_material.data(), policy_material.size());
    auto mac = ComputeMac(seal_key, blob.ciphertext.data(), blob.ciphertext.size());
    if (mac != blob.mac_sha256) {
        if (failure_reason) *failure_reason = "Sealed blob MAC verification failed";
        return false;
    }

    static const uint8_t kSealNonce[16] = {
        'N','W','B','L','P','C','R','S','E','A','L','V','2','1','2','!'
    };
    out_secret = blob.ciphertext;
    XorKeystream(seal_key, kSealNonce, out_secret.data(), out_secret.size());
    return true;
}

bool PersistentVtpm2::SaveEncryptedState(const std::string& path, const std::string& host_key, std::string* err) const {
    std::vector<uint8_t> plain;
    plain.reserve(24 * 32 + 64);
    for (int i = 0; i < 24; ++i) {
        plain.insert(plain.end(), pcrs_[i], pcrs_[i] + 32);
    }
    PushU32(plain, static_cast<uint32_t>(nvram_.size()));
    for (const auto& [idx, val] : nvram_) {
        PushU32(plain, idx);
        PushU32(plain, static_cast<uint32_t>(val.size()));
        plain.insert(plain.end(), val.begin(), val.end());
    }

    auto key32 = Sha256Bytes(reinterpret_cast<const uint8_t*>(host_key.data()), host_key.size());
    static const uint8_t kNvNonce[16] = {
        'N','W','V','T','P','M','2','N','V','R','A','M','0','0','0','1'
    };
    std::vector<uint8_t> enc = plain;
    XorKeystream(key32, kNvNonce, enc.data(), enc.size());
    auto mac = ComputeMac(key32, enc.data(), enc.size());

    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) {
        if (err) *err = "Cannot write vTPM NVRAM file: " + path;
        return false;
    }
    uint32_t magic = kVtpmMagic, ver = kVtpmVersion, elen = static_cast<uint32_t>(enc.size());
    f.write(reinterpret_cast<const char*>(&magic), 4);
    f.write(reinterpret_cast<const char*>(&ver), 4);
    f.write(reinterpret_cast<const char*>(&elen), 4);
    f.write(reinterpret_cast<const char*>(mac.data()), 32);
    f.write(reinterpret_cast<const char*>(enc.data()), (std::streamsize)enc.size());
    return (bool)f;
}

bool PersistentVtpm2::LoadEncryptedState(const std::string& path, const std::string& host_key, std::string* err) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        if (err) *err = "Cannot open vTPM NVRAM file: " + path;
        return false;
    }
    uint32_t magic = 0, ver = 0, elen = 0;
    std::vector<uint8_t> mac(32, 0);
    if (!f.read(reinterpret_cast<char*>(&magic), 4) || magic != kVtpmMagic ||
        !f.read(reinterpret_cast<char*>(&ver), 4) || ver != kVtpmVersion ||
        !f.read(reinterpret_cast<char*>(&elen), 4) || elen < 24 * 32 + 4 || elen > 16u * 1024u * 1024u ||
        !f.read(reinterpret_cast<char*>(mac.data()), 32)) {
        if (err) *err = "Invalid vTPM NVRAM header";
        return false;
    }
    std::vector<uint8_t> enc(elen, 0);
    if (!f.read(reinterpret_cast<char*>(enc.data()), (std::streamsize)elen)) {
        if (err) *err = "Truncated vTPM NVRAM payload";
        return false;
    }

    auto key32 = Sha256Bytes(reinterpret_cast<const uint8_t*>(host_key.data()), host_key.size());
    if (ComputeMac(key32, enc.data(), enc.size()) != mac) {
        if (err) *err = "vTPM NVRAM integrity check failed (wrong host key or tampered file)";
        return false;
    }

    static const uint8_t kNvNonce[16] = {
        'N','W','V','T','P','M','2','N','V','R','A','M','0','0','0','1'
    };
    XorKeystream(key32, kNvNonce, enc.data(), enc.size());

    size_t pos = 0;
    for (int i = 0; i < 24; ++i) {
        std::memcpy(pcrs_[i], enc.data() + pos, 32);
        pos += 32;
    }
    uint32_t nv_count = 0;
    if (!PopU32(enc, pos, nv_count) || nv_count > 1024) return false;
    nvram_.clear();
    for (uint32_t i = 0; i < nv_count; ++i) {
        uint32_t idx = 0, sz = 0;
        if (!PopU32(enc, pos, idx) || !PopU32(enc, pos, sz) || pos + sz > enc.size()) return false;
        nvram_[idx].assign(enc.begin() + (std::ptrdiff_t)pos, enc.begin() + (std::ptrdiff_t)(pos + sz));
        pos += sz;
    }
    return true;
}

} // namespace noware::vtpm
