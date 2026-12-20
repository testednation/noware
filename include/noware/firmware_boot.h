#pragma once
// NoWare firmware boot policy (v2.6.0): Secure Boot enforcement gate +
// legacy-BIOS / El Torito boot-image parsing.
//
// Secure Boot honesty contract:
//  - Enforcement is REAL at NoWare's pre-boot firmware gate: when a profile
//    asks for Secure Boot, the target ESP's boot images are hashed and
//    checked against an enrolled db/dbx store BEFORE the VM starts; a
//    refused primary boot image never executes and the run ends with the
//    secure-boot-violation verdict (exit 20).
//  - The portable core is HASH-based (SHA-256 db/dbx, like UEFI
//    EFI_IMAGE_SECURITY_DATABASE hash entries). It does NOT verify X.509 /
//    Authenticode certificate chains itself, and no Microsoft UEFI CA
//    preset is bundled (those hashes/certs are not derivable in-tree).
//  - On a Windows host, HostTrustVerifyImageBytes() additionally asks
//    WinVerifyTrust to verify the image's Authenticode signature against
//    the host trust store; a host-trusted signed image is allowed even
//    without a db hash. Off-Windows that check returns false, so only
//    enrolled hashes pass. Both limits are stated in every report.
//  - OVMF variable enforcement (db/dbx NVRAM inside EDK2) is NOT wired;
//    the gate is NoWare's, in front of the firmware. It cannot stop a
//    bootloader that chain-loads a second unsigned image after passing
//    the gate — that needs in-firmware enforcement (future work).
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace noware::fwboot {

// --------------------------------------------------------------- SHA-256
std::string Sha256Hex(const uint8_t* data, size_t len);
inline std::string Sha256Hex(const std::vector<uint8_t>& v) {
    return Sha256Hex(v.data(), v.size());
}
bool IsSha256Hex(const std::string& s);

// PE/COFF: does the image carry an Authenticode certificate table?
// (Presence only — chain verification is HostTrustVerifyImageBytes.)
bool PeHasAuthenticode(const uint8_t* data, size_t len);
inline bool PeHasAuthenticode(const std::vector<uint8_t>& v) {
    return PeHasAuthenticode(v.data(), v.size());
}
bool PeIsEfiApplication(const uint8_t* data, size_t len);

// ------------------------------------------------------- Secure Boot store
enum class SecureBootMode {
    Enforce,   // refuse unsigned/unenrolled/revoked primary boot image
    Off,       // no gate
    SetupMode, // gate observes + reports, allows everything (enrollment)
};
const char* SecureBootModeName(SecureBootMode m);
bool ParseSecureBootMode(const std::string& name, SecureBootMode* out);

struct SecureBootStore {
    SecureBootMode mode = SecureBootMode::Enforce;
    std::vector<std::string> db_hashes;  // allowed SHA-256 (lowercase hex)
    std::vector<std::string> dbx_hashes; // revoked SHA-256 (wins over db)
    bool EnrollHash(const std::string& sha256_hex, bool revoked = false);
    bool EnrollImage(const std::vector<uint8_t>& image, bool revoked = false);
    void Clear(bool revoked_only = false);
    bool InDb(const std::string& h) const;
    bool InDbx(const std::string& h) const;
    // Text format (NOWARE-SB1): mode/db/dbx lines. Beginner-editable.
    std::string Serialize() const;
    bool Deserialize(const std::string& text, std::string* err = nullptr);
    bool SaveToFile(const std::string& path_utf8, std::string* err = nullptr) const;
    bool LoadFromFile(const std::string& path_utf8, std::string* err = nullptr);
};

enum class SbDecisionKind {
    AllowedOff,          // Secure Boot off
    AllowedSetupMode,    // Setup Mode: observed, allowed
    AllowedDbHash,       // hash enrolled in db
    AllowedHostTrusted,  // Authenticode chain trusted by Windows host
    RefusedRevoked,      // hash in dbx
    RefusedUnenrolled,   // signed or not, not in db, not host-trusted
    RefusedEmpty,        // zero-length / unreadable image
};
struct SbDecision {
    SbDecisionKind kind = SbDecisionKind::RefusedEmpty;
    bool allowed = false;
    std::string image_name;
    std::string sha256;
    bool has_authenticode = false;
    std::string reason; // plain language, goes in the report
};

// host_trusted: result of HostTrustVerifyImageBytes (false off-Windows).
SbDecision EvaluateSecureBoot(const SecureBootStore& store,
                              const std::string& image_name,
                              const std::vector<uint8_t>& image,
                              bool host_trusted);

// Windows: WinVerifyTrust over a temp copy of the image (Authenticode
// chain vs host trust store). Other OSes: always false (stated in reports).
bool HostTrustVerifyImageBytes(const std::string& image_name,
                               const std::vector<uint8_t>& image);

// ------------------------------------------------------------ El Torito
struct ElToritoEntry {
    bool bootable = false;
    uint8_t media_type = 0; // 0=no-emul,1=1.2M,2=1.44M,3=2.88M,4=HDD
    uint16_t load_segment = 0; // 0 => 0x07C0
    uint16_t sector_count = 0; // virtual 512-byte sectors to load
    uint32_t load_lba = 0;     // in 2048-byte CD sectors
    std::string detail;
};
struct ElToritoInfo {
    bool found = false;
    std::string detail; // why not, when found=false
    ElToritoEntry initial;
};
// Parse an ISO9660 image held in a byte reader: sector(lba2048, out2048).
ElToritoInfo ParseElTorito(
    const std::function<bool(uint64_t lba2048, uint8_t* out2048)>& read_sector);

// --------------------------------------------------------- BIOS capability
// One honest paragraph for reports/docs: what the legacy BIOS mode does
// and does not do in this build.
std::string LegacyBiosCapabilityText();
std::string SecureBootCapabilityText();

} // namespace noware::fwboot
