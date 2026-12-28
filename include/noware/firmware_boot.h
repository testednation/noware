#pragma once
// NoWare firmware boot policy (v2.8.0): Secure Boot enforcement gate +
// legacy-BIOS / El Torito boot-image parsing.
//
// Secure Boot honesty contract:
//  - Enforcement is REAL at NoWare's pre-boot firmware gate: when a profile
//    asks for Secure Boot, the target ESP's boot images are checked
//    against an enrolled db/dbx store BEFORE the VM starts; a refused
//    primary boot image never executes and the run ends with the
//    secure-boot-violation verdict (exit 20).
//  - v2.8.0 portable core verifies X.509/Authenticode chains itself
//    (clean-room DER/PKCS#7, RSA + ECDSA P-256/P-384; see
//    secure_boot_x509.h) to enrolled db certificates, plus SHA-256
//    hash db/dbx entries like UEFI EFI_IMAGE_SECURITY_DATABASE.
//  - Microsoft preset: fingerprint-only anchors (published SHA-1
//    thumbprints, no redistributed cert bytes). A chain is trusted
//    only when the anchor certificate is present in the image's
//    PKCS#7 and its thumbprint matches; name-only trust never happens.
//  - On a Windows host, HostTrustVerifyImageBytes() additionally asks
//    WinVerifyTrust to verify against the host trust store.
//  - OVMF NVRAM: the store can be exported to a vars sidecar carrying
//    real EFI_SIGNATURE_LIST db/dbx blobs + SecureBoot/SetupMode
//    variables and QEMU/OVMF pflash launch args (secure-boot nvram).
//    No OVMF binary is bundled, so in-firmware enforcement runs only
//    when the user supplies OVMF_CODE/vars; NoWare's gate is in front
//    of the firmware either way. CRL/OCSP are not checked (dbx is the
//    revocation mechanism, as in UEFI).
#include <cstdint>
#include <functional>
#include <string>
#include <vector>
#include "noware/secure_boot_x509.h"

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
    std::vector<std::vector<uint8_t>> db_certs; // enrolled X.509 certs (DER)
    std::vector<std::string> dbx_cert_sha256;   // revoked cert fingerprints
    std::vector<PresetAnchor> preset_anchors;   // fingerprint-only anchors
    bool EnrollHash(const std::string& sha256_hex, bool revoked = false);
    bool EnrollImage(const std::vector<uint8_t>& image, bool revoked = false);
    // Enroll/revoke an X.509 certificate (DER or PEM bytes).
    bool EnrollCert(const std::vector<uint8_t>& cert_bytes, bool revoked = false);
    bool RevokeCertFingerprint(const std::string& sha256_hex);
    // Add the Microsoft preset fingerprint anchors (idempotent).
    int ApplyMicrosoftPreset();
    bool HasMicrosoftPreset() const;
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
    AllowedDbCert,       // X.509 chain verified to db cert / preset anchor
    AllowedHostTrusted,  // Authenticode chain trusted by Windows host
    RefusedRevoked,      // hash or certificate in dbx
    RefusedCertChain,    // signed, but chain/tamper/expiry check failed
    RefusedUnenrolled,   // signed or not, not in db, not host-trusted
    RefusedEmpty,        // zero-length / unreadable image
};
struct SbDecision {
    SbDecisionKind kind = SbDecisionKind::RefusedEmpty;
    bool allowed = false;
    std::string image_name;
    std::string sha256;
    bool has_authenticode = false;
    std::string signer_cn;   // Authenticode signer, when present
    std::string anchor_name;  // db cert / preset anchor that trusted it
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
    bool efi_found = false;
    ElToritoEntry efi;
};
// Parse an ISO9660 image held in a byte reader: sector(lba2048, out2048).
ElToritoInfo ParseElTorito(
    const std::function<bool(uint64_t lba2048, uint8_t* out2048)>& read_sector);

// --------------------------------------------------------- BIOS capability
// One honest paragraph for reports/docs: what the legacy BIOS mode does
// and does not do in this build.
std::string LegacyBiosCapabilityText();
std::string SecureBootCapabilityText();

// --------------------------------------------------------- OVMF NVRAM
// Export the store as an OVMF vars sidecar: NOWARE-OVMF-VARS1 container
// holding EFI variables SecureBoot, SetupMode, db and dbx, where db/dbx
// values are genuine EFI_SIGNATURE_LIST blobs (EFI_CERT_X509_GUID cert
// entries + EFI_CERT_SHA256_GUID hash entries) an EDK2 build can
// consume. ParseOvmfVars round-trips it back into a store.
std::vector<uint8_t> BuildOvmfVars(const SecureBootStore& store);
bool ParseOvmfVars(const std::vector<uint8_t>& vars, SecureBootStore* out,
                   std::string* err = nullptr);
// QEMU/OVMF pflash argument string for the exported vars file.
std::string OvmfLaunchArgs(const std::string& ovmf_code_path,
                           const std::string& vars_path, bool secure);

} // namespace noware::fwboot
