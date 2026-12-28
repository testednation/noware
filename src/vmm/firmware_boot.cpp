// NoWare firmware boot policy (v2.8.0) — see firmware_boot.h for the
// Secure Boot honesty contract. Portable except HostTrustVerifyImageBytes.
#include "noware/firmware_boot.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <wintrust.h>
#include <softpub.h>
#endif

namespace noware::fwboot {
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

// SHA-256 (FIPS 180-4), portable implementation.
struct Sha256 {
    uint32_t h[8] = {0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,
                     0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
    static uint32_t Ror(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
    void Block(const uint8_t* p) {
        static const uint32_t k[64] = {
            0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
            0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
            0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
            0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
            0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
            0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
            0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
            0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
        uint32_t w[64];
        for (int i = 0; i < 16; ++i)
            w[i] = ((uint32_t)p[i*4] << 24) | ((uint32_t)p[i*4+1] << 16) |
                   ((uint32_t)p[i*4+2] << 8) | p[i*4+3];
        for (int i = 16; i < 64; ++i) {
            uint32_t s0 = Ror(w[i-15],7) ^ Ror(w[i-15],18) ^ (w[i-15] >> 3);
            uint32_t s1 = Ror(w[i-2],17) ^ Ror(w[i-2],19) ^ (w[i-2] >> 10);
            w[i] = w[i-16] + s0 + w[i-7] + s1;
        }
        uint32_t a=h[0],b=h[1],c=h[2],d=h[3],e=h[4],f=h[5],g=h[6],hh=h[7];
        for (int i = 0; i < 64; ++i) {
            uint32_t S1 = Ror(e,6) ^ Ror(e,11) ^ Ror(e,25);
            uint32_t ch = (e & f) ^ (~e & g);
            uint32_t t1 = hh + S1 + ch + k[i] + w[i];
            uint32_t S0 = Ror(a,2) ^ Ror(a,13) ^ Ror(a,22);
            uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t t2 = S0 + mj;
            hh=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
        }
        h[0]+=a; h[1]+=b; h[2]+=c; h[3]+=d; h[4]+=e; h[5]+=f; h[6]+=g; h[7]+=hh;
    }
    void Digest(const uint8_t* data, size_t len, uint8_t out[32]) {
        size_t off = 0;
        while (off + 64 <= len) { Block(data + off); off += 64; }
        uint8_t tail[128]{};
        size_t rem = len - off;
        if (rem) std::memcpy(tail, data + off, rem);
        tail[rem] = 0x80;
        size_t tail_len = rem < 56 ? 64 : 128;
        uint64_t bits = (uint64_t)len * 8;
        for (int i = 0; i < 8; ++i)
            tail[tail_len - 1 - i] = (uint8_t)(bits >> (8 * i));
        Block(tail);
        if (tail_len == 128) Block(tail + 64);
        for (int i = 0; i < 8; ++i)
            for (int j = 0; j < 4; ++j)
                out[i*4+j] = (uint8_t)(h[i] >> (24 - 8*j));
    }
};

uint16_t R16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
uint32_t R32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}
// PE optional-header data directory entry (index 4 = certificate table).
bool PeDataDirectory(const uint8_t* d, size_t len, int index,
                     uint32_t* addr, uint32_t* size, uint16_t* subsystem) {
    if (len < 0x40 || d[0] != 'M' || d[1] != 'Z') return false;
    uint32_t pe = R32(d + 0x3C);
    if ((uint64_t)pe + 24 > len || std::memcmp(d + pe, "PE\0\0", 4) != 0)
        return false;
    const uint8_t* opt = d + pe + 24;
    size_t opt_avail = len - (pe + 24);
    if (opt_avail < 96) return false;
    uint16_t magic = R16(opt);
    bool pe32plus = magic == 0x20B;
    if (!pe32plus && magic != 0x10B) return false;
    if (subsystem) *subsystem = R16(opt + 68);
    size_t dd_off = pe32plus ? 112 : 96;
    size_t entry = dd_off + (size_t)index * 8;
    if (entry + 8 > opt_avail) return false;
    *addr = R32(opt + entry);
    *size = R32(opt + entry + 4);
    return true;
}

} // namespace

std::string Sha256Hex(const uint8_t* data, size_t len) {
    Sha256 s;
    uint8_t digest[32];
    static const uint8_t dummy = 0;
    s.Digest(data ? data : &dummy, data ? len : 0, digest);
    char buf[65];
    for (int i = 0; i < 32; ++i) std::snprintf(buf + i*2, 3, "%02x", digest[i]);
    return std::string(buf, 64);
}
bool IsSha256Hex(const std::string& s) {
    if (s.size() != 64) return false;
    for (char c : s)
        if (!std::isxdigit((unsigned char)c)) return false;
    return true;
}
bool PeHasAuthenticode(const uint8_t* data, size_t len) {
    uint32_t addr = 0, size = 0;
    // Certificate table address is a file offset (not RVA) per PE spec.
    return PeDataDirectory(data, len, 4, &addr, &size, nullptr) &&
           addr != 0 && size >= 8 && (uint64_t)addr + 8 <= len;
}
bool PeIsEfiApplication(const uint8_t* data, size_t len) {
    uint32_t addr = 0, size = 0;
    uint16_t subsystem = 0;
    return PeDataDirectory(data, len, 4, &addr, &size, &subsystem) &&
           subsystem == 10; // IMAGE_SUBSYSTEM_EFI_APPLICATION
}

// ------------------------------------------------------- Secure Boot store
const char* SecureBootModeName(SecureBootMode m) {
    switch (m) {
        case SecureBootMode::Enforce: return "enforce";
        case SecureBootMode::Off: return "off";
        case SecureBootMode::SetupMode: return "setup";
    }
    return "enforce";
}
bool ParseSecureBootMode(const std::string& name, SecureBootMode* out) {
    std::string n = Lower(Trim(name));
    if (n == "enforce" || n == "on" || n == "enabled") {
        if (out) *out = SecureBootMode::Enforce; return true;
    }
    if (n == "off" || n == "disabled" || n == "disable") {
        if (out) *out = SecureBootMode::Off; return true;
    }
    if (n == "setup" || n == "setup-mode" || n == "audit") {
        if (out) *out = SecureBootMode::SetupMode; return true;
    }
    return false;
}
bool SecureBootStore::EnrollHash(const std::string& sha256_hex, bool revoked) {
    std::string h = Lower(Trim(sha256_hex));
    if (!IsSha256Hex(h)) return false;
    auto& v = revoked ? dbx_hashes : db_hashes;
    if (std::find(v.begin(), v.end(), h) == v.end()) v.push_back(h);
    return true;
}
bool SecureBootStore::EnrollImage(const std::vector<uint8_t>& image, bool revoked) {
    if (image.empty()) return false;
    return EnrollHash(Sha256Hex(image), revoked);
}
bool SecureBootStore::EnrollCert(const std::vector<uint8_t>& cert_bytes,
                                 bool revoked) {
    std::vector<uint8_t> der;
    if (!CertBytesFromPemOrDer(cert_bytes, &der)) return false;
    if (revoked) return RevokeCertFingerprint(Sha256Hex(der));
    for (auto& c : db_certs) if (c == der) return true;
    db_certs.push_back(der);
    return true;
}
bool SecureBootStore::RevokeCertFingerprint(const std::string& sha256_hex) {
    std::string h = Lower(Trim(sha256_hex));
    if (!IsSha256Hex(h)) return false;
    if (std::find(dbx_cert_sha256.begin(), dbx_cert_sha256.end(), h) ==
        dbx_cert_sha256.end())
        dbx_cert_sha256.push_back(h);
    return true;
}
int SecureBootStore::ApplyMicrosoftPreset() {
    int added = 0;
    for (auto& anchor : MicrosoftPresetAnchors()) {
        bool exists = false;
        for (auto& a : preset_anchors)
            if (Lower(a.sha1) == Lower(anchor.sha1)) exists = true;
        if (!exists) { preset_anchors.push_back(anchor); ++added; }
    }
    return added;
}
bool SecureBootStore::HasMicrosoftPreset() const {
    return !preset_anchors.empty();
}
void SecureBootStore::Clear(bool revoked_only) {
    dbx_hashes.clear();
    dbx_cert_sha256.clear();
    if (!revoked_only) {
        db_hashes.clear();
        db_certs.clear();
        preset_anchors.clear();
    }
}
bool SecureBootStore::InDb(const std::string& h) const {
    return std::find(db_hashes.begin(), db_hashes.end(), Lower(h)) != db_hashes.end();
}
bool SecureBootStore::InDbx(const std::string& h) const {
    return std::find(dbx_hashes.begin(), dbx_hashes.end(), Lower(h)) != dbx_hashes.end();
}
std::string SecureBootStore::Serialize() const {
    std::string o = "# NoWare Secure Boot store (hash + X.509 db/dbx; see docs/live-hardware.md)\n";
    o += "NOWARE-SB1\n";
    o += std::string("mode=") + SecureBootModeName(mode) + "\n";
    for (auto& h : db_hashes) o += "db=" + h + "\n";
    for (auto& h : dbx_hashes) o += "dbx=" + h + "\n";
    for (auto& c : db_certs) o += "dbcert=" + Base64Encode(c) + "\n";
    for (auto& h : dbx_cert_sha256) o += "dbxcert=" + h + "\n";
    for (auto& a : preset_anchors)
        o += "preset=" + a.name + "|" + Lower(a.sha1) + "|" + a.role + "\n";
    return o;
}
bool SecureBootStore::Deserialize(const std::string& text, std::string* err) {
    SecureBootStore next;
    bool header = false;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t nl = text.find('\n', pos);
        std::string line = Trim(text.substr(
            pos, nl == std::string::npos ? std::string::npos : nl - pos));
        pos = nl == std::string::npos ? text.size() + 1 : nl + 1;
        if (line.empty() || line[0] == '#') continue;
        if (line == "NOWARE-SB1") { header = true; continue; }
        size_t eq = line.find('=');
        if (eq == std::string::npos) {
            if (err) *err = "bad Secure Boot store line: " + line;
            return false;
        }
        std::string key = Lower(Trim(line.substr(0, eq)));
        std::string val = Trim(line.substr(eq + 1));
        if (key == "mode") {
            if (!ParseSecureBootMode(val, &next.mode)) {
                if (err) *err = "bad Secure Boot mode in store: " + val;
                return false;
            }
        } else if (key == "db" || key == "dbx") {
            if (!next.EnrollHash(val, key == "dbx")) {
                if (err) *err = "bad SHA-256 in Secure Boot store: " + val;
                return false;
            }
        } else if (key == "dbcert") {
            std::vector<uint8_t> der;
            if (!Base64Decode(val, &der) || !next.EnrollCert(der)) {
                if (err) *err = "bad dbcert in Secure Boot store";
                return false;
            }
        } else if (key == "dbxcert") {
            if (!next.RevokeCertFingerprint(val)) {
                if (err) *err = "bad dbxcert fingerprint in Secure Boot store";
                return false;
            }
        } else if (key == "preset") {
            size_t p1 = val.find('|');
            size_t p2 = p1 == std::string::npos ? p1 : val.find('|', p1 + 1);
            if (p1 == std::string::npos || p2 == std::string::npos) {
                if (err) *err = "bad preset line in Secure Boot store: " + val;
                return false;
            }
            PresetAnchor a;
            a.name = val.substr(0, p1);
            a.sha1 = Lower(val.substr(p1 + 1, p2 - p1 - 1));
            a.role = val.substr(p2 + 1);
            if (a.sha1.size() != 40) {
                if (err) *err = "bad preset thumbprint in Secure Boot store";
                return false;
            }
            next.preset_anchors.push_back(a);
        } else {
            if (err) *err = "unknown Secure Boot store key: " + key;
            return false;
        }
    }
    if (!header) {
        if (err) *err = "not a NoWare Secure Boot store (missing NOWARE-SB1)";
        return false;
    }
    *this = next;
    return true;
}
bool SecureBootStore::SaveToFile(const std::string& path_utf8, std::string* err) const {
    std::filesystem::path p = std::filesystem::u8path(path_utf8);
    std::error_code ec;
    if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::binary);
    if (!f) { if (err) *err = "cannot write Secure Boot store " + path_utf8; return false; }
    f << Serialize();
    return (bool)f;
}
bool SecureBootStore::LoadFromFile(const std::string& path_utf8, std::string* err) {
    std::ifstream f(std::filesystem::u8path(path_utf8), std::ios::binary);
    if (!f) { if (err) *err = "cannot open Secure Boot store " + path_utf8; return false; }
    std::string text((std::istreambuf_iterator<char>(f)),
                     std::istreambuf_iterator<char>());
    return Deserialize(text, err);
}

SbDecision EvaluateSecureBoot(const SecureBootStore& store,
                              const std::string& image_name,
                              const std::vector<uint8_t>& image,
                              bool host_trusted) {
    SbDecision d;
    d.image_name = image_name;
    d.has_authenticode = PeHasAuthenticode(image);
    if (image.empty()) {
        d.kind = SbDecisionKind::RefusedEmpty;
        d.allowed = store.mode != SecureBootMode::Enforce;
        d.reason = image_name + " is empty/unreadable";
        return d;
    }
    d.sha256 = Sha256Hex(image);
    if (store.mode == SecureBootMode::Off) {
        d.kind = SbDecisionKind::AllowedOff;
        d.allowed = true;
        d.reason = "Secure Boot off for this run";
        return d;
    }
    if (store.InDbx(d.sha256)) {
        d.kind = SbDecisionKind::RefusedRevoked;
        d.allowed = store.mode == SecureBootMode::SetupMode;
        d.reason = image_name + " hash is in dbx (revoked): " + d.sha256;
        return d;
    }
    if (store.InDb(d.sha256)) {
        d.kind = SbDecisionKind::AllowedDbHash;
        d.allowed = true;
        d.reason = image_name + " hash enrolled in db: " + d.sha256;
        return d;
    }
    if (d.has_authenticode &&
        (!store.db_certs.empty() || !store.preset_anchors.empty() ||
         !store.dbx_cert_sha256.empty())) {
        auto auth = VerifyPeAuthenticode(image, store.db_certs,
                                         store.dbx_cert_sha256,
                                         store.preset_anchors);
        d.signer_cn = auth.signer_cn;
        d.anchor_name = auth.anchor_name;
        if (auth.revoked) {
            d.kind = SbDecisionKind::RefusedRevoked;
            d.allowed = store.mode == SecureBootMode::SetupMode;
            d.reason = image_name + ": " + auth.reason;
            return d;
        }
        if (auth.chain_trusted && auth.signature_ok &&
            auth.content_digest_ok) {
            d.kind = SbDecisionKind::AllowedDbCert;
            d.allowed = true;
            d.reason = image_name + ": " + auth.reason;
            return d;
        }
        if (!host_trusted) {
            d.kind = SbDecisionKind::RefusedCertChain;
            d.allowed = store.mode == SecureBootMode::SetupMode;
            d.reason = image_name + ": " + auth.reason +
                ". Enroll its CA with: noware-cli secure-boot enroll "
                "--store <file> --cert <ca.der>, apply the Microsoft "
                "preset (secure-boot preset microsoft), enroll the image "
                "hash, or re-run with --secure-boot setup/off";
            if (store.mode == SecureBootMode::SetupMode)
                d.reason += " [Setup Mode: allowed this run]";
            return d;
        }
    }
    if (host_trusted) {
        d.kind = SbDecisionKind::AllowedHostTrusted;
        d.allowed = true;
        d.reason = image_name + " Authenticode signature verified against the "
                   "Windows host trust store (WinVerifyTrust)";
        return d;
    }
    d.kind = SbDecisionKind::RefusedUnenrolled;
    d.allowed = store.mode == SecureBootMode::SetupMode;
    d.reason = image_name + (d.has_authenticode
        ? " is Authenticode-signed but no db certificate/preset anchor "
          "is enrolled to verify its chain and its hash is not in db"
        : " is unsigned and its hash is not enrolled in db") +
        " (sha256 " + d.sha256 + "). Enroll it with: noware-cli secure-boot "
        "enroll --store <file> --efi <path-to-this-.efi>, or re-run with "
        "--secure-boot setup/off";
    if (store.mode == SecureBootMode::SetupMode)
        d.reason += " [Setup Mode: allowed this run, enrollment pending]";
    return d;
}

bool HostTrustVerifyImageBytes(const std::string& image_name,
                               const std::vector<uint8_t>& image) {
#ifdef _WIN32
    if (!PeHasAuthenticode(image)) return false;
    wchar_t tmp_dir[MAX_PATH]{};
    if (!GetTempPathW(MAX_PATH, tmp_dir)) return false;
    wchar_t tmp_file[MAX_PATH]{};
    if (!GetTempFileNameW(tmp_dir, L"nwsb", 0, tmp_file)) return false;
    bool ok = false;
    {
        HANDLE h = CreateFileW(tmp_file, GENERIC_WRITE, 0, nullptr,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            ok = WriteFile(h, image.data(), (DWORD)image.size(), &written, nullptr) &&
                 written == image.size();
            CloseHandle(h);
        }
    }
    if (ok) {
        WINTRUST_FILE_INFO file_info{};
        file_info.cbStruct = sizeof(file_info);
        file_info.pcwszFilePath = tmp_file;
        GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
        WINTRUST_DATA data{};
        data.cbStruct = sizeof(data);
        data.dwUIChoice = WTD_UI_NONE;
        data.fdwRevocationChecks = WTD_REVOKE_NONE;
        data.dwUnionChoice = WTD_CHOICE_FILE;
        data.pFile = &file_info;
        data.dwStateAction = WTD_STATEACTION_VERIFY;
        LONG status = WinVerifyTrust(nullptr, &action, &data);
        data.dwStateAction = WTD_STATEACTION_CLOSE;
        WinVerifyTrust(nullptr, &action, &data);
        ok = status == ERROR_SUCCESS;
    }
    DeleteFileW(tmp_file);
    (void)image_name;
    return ok;
#else
    (void)image_name; (void)image;
    return false; // no host trust store off-Windows; hash db only (stated)
#endif
}

// ------------------------------------------------------------ El Torito
ElToritoInfo ParseElTorito(
    const std::function<bool(uint64_t, uint8_t*)>& read_sector) {
    ElToritoInfo info;
    uint8_t sec[2048];
    // Boot record volume descriptor is sector 17 in El Torito.
    if (!read_sector(17, sec)) {
        info.detail = "cannot read ISO sector 17 (boot record volume descriptor)";
        return info;
    }
    if (sec[0] != 0 || std::memcmp(sec + 1, "CD001", 5) != 0 ||
        std::memcmp(sec + 7, "EL TORITO SPECIFICATION", 23) != 0) {
        info.detail = "no El Torito boot record at ISO sector 17";
        return info;
    }
    uint32_t catalog_lba = R32(sec + 0x47);
    if (!read_sector(catalog_lba, sec)) {
        info.detail = "cannot read El Torito boot catalog";
        return info;
    }
    // Validation entry: header 1, platform, checksum words sum to 0, 55 AA.
    if (sec[0] != 1 || sec[30] != 0x55 || sec[31] != 0xAA) {
        info.detail = "El Torito validation entry malformed";
        return info;
    }
    uint32_t sum = 0;
    for (int i = 0; i < 16; ++i) sum += R16(sec + i * 2);
    if ((sum & 0xFFFF) != 0) {
        info.detail = "El Torito validation entry checksum bad";
        return info;
    }
    const uint8_t* e = sec + 32; // initial/default entry
    info.found = true;
    info.initial.bootable = e[0] == 0x88;
    info.initial.media_type = e[1] & 0x0F;
    info.initial.load_segment = R16(e + 2);
    info.initial.sector_count = R16(e + 6);
    info.initial.load_lba = R32(e + 8);
    static const char* kMedia[] = {"no-emulation", "1.2MB floppy emulation",
                                   "1.44MB floppy emulation",
                                   "2.88MB floppy emulation", "hard-disk emulation"};
    auto fmt_entry = [&](const char* label, const ElToritoEntry& ent) {
        return std::string(label) + ": " +
            (ent.bootable ? "bootable, " : "NOT bootable, ") +
            (ent.media_type < 5 ? kMedia[ent.media_type] : "unknown media") +
            ", load LBA " + std::to_string(ent.load_lba) +
            ", " + std::to_string(ent.sector_count) + " virtual sector(s)";
    };
    info.initial.detail = fmt_entry("El Torito initial entry", info.initial);

    // If the validation entry itself specifies platform 0xEF (UEFI-only ISO),
    // expose the initial entry as the EFI boot image too.
    if (sec[1] == 0xEF && info.initial.bootable && info.initial.load_lba > 0) {
        info.efi_found = true;
        info.efi = info.initial;
        info.efi.detail = fmt_entry("El Torito EFI entry", info.efi);
    }

    // Walk El Torito section headers (0x90 = more sections follow, 0x91 = final section)
    // to locate platform 0xEF (UEFI) boot image entries in dual-mode BIOS+UEFI ISOs.
    size_t pos = 64;
    while (pos + 32 <= 2048) {
        uint8_t hdr_id = sec[pos];
        if (hdr_id != 0x90 && hdr_id != 0x91) break;
        uint8_t platform = sec[pos + 1];
        uint16_t count = R16(sec + pos + 2);
        pos += 32;
        for (uint16_t i = 0; i < count && pos + 32 <= 2048; ++i, pos += 32) {
            const uint8_t* se = sec + pos;
            if (platform == 0xEF && !info.efi_found && se[0] == 0x88) {
                info.efi_found = true;
                info.efi.bootable = true;
                info.efi.media_type = se[1] & 0x0F;
                info.efi.load_segment = R16(se + 2);
                info.efi.sector_count = R16(se + 6);
                info.efi.load_lba = R32(se + 8);
                info.efi.detail = fmt_entry("El Torito EFI entry", info.efi);
            }
            // Skip any extension entries following this section entry (bit 5 of media byte)
            while ((se[1] & 0x20) && pos + 32 < 2048) {
                pos += 32;
                se = sec + pos;
            }
        }
        if (hdr_id == 0x91) break;
    }

    info.detail = info.initial.detail +
        (info.efi_found ? ("; " + info.efi.detail) : "");
    return info;
}

std::string SecureBootCapabilityText() {
    return "Secure Boot: enforced at NoWare's pre-boot gate (ESP boot images "
           "checked vs enrolled db/dbx before the VM starts; refused primary "
           "image never executes, verdict secure-boot-violation/exit 20). "
           "Portable core verifies X.509/Authenticode chains (RSA + ECDSA "
           "P-256/P-384) to enrolled db certificates and Microsoft-preset "
           "fingerprint anchors, plus SHA-256 hash db/dbx; on a Windows host "
           "WinVerifyTrust additionally allows host-trusted signed images. "
           "OVMF vars export (EFI_SIGNATURE_LIST db/dbx + pflash args) is "
           "available via secure-boot nvram; no OVMF binary is bundled, so "
           "in-firmware enforcement needs user-supplied OVMF. CRL/OCSP are "
           "not checked (dbx revocation, as in UEFI).";
}
std::string LegacyBiosCapabilityText() {
    return "Legacy BIOS: NoWare CSM-style real-mode boot (soft-x86 engine): "
           "MBR/boot-sector chainload at 0000:7C00 with DL=boot drive, "
           "INT 10h VGA text (teletype/mode/cursor/write-string), INT 13h "
           "CHS + EDD LBA reads (writes go to the CoW overlay only), "
           "INT 16h keyboard, INT 1Ah timer, INT 12h memory, INT 19h "
           "reboot; El Torito no-emulation + floppy-emulation ISO boot. "
           "Limits: limited 16-bit instruction set (protected-mode boot "
           "code halts with an unsupported-opcode note), no VGA graphics "
           "modes, no PnP/ACPI BIOS services, hard-disk-emulation El Torito "
           "and multi-entry boot catalogs are reported, not booted.";
}

} // namespace noware::fwboot
