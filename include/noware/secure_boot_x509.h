#pragma once
// NoWare Secure Boot X.509 / Authenticode verification (v2.8.0).
//
// Clean-room ASN.1/DER + X.509 + PKCS#7 SignedData parser and verifier:
// no OpenSSL/WinCrypt dependency in the portable core, so the same gate
// runs under Wine, Linux CI and Windows. Supported signature schemes:
//   - RSA PKCS#1 v1.5 with SHA-256/384/512 (SHA-1 accepted but flagged)
//   - ECDSA over NIST P-256 / P-384 with SHA-256/384/512
// Not supported (reported plainly, never silently allowed): RSASSA-PSS,
// Ed25519, DSA, CRL/OCSP revocation (dbx fingerprint/hash revocation is
// the revocation mechanism, as in UEFI), and timestamp countersignatures
// beyond reading the PKCS#9 signingTime signed attribute for leaf
// validity. Certificate-chain building follows issuer/subject name
// matching plus signature verification to an enrolled db certificate or
// to a Microsoft-preset fingerprint anchor (see firmware_boot.h).
#include <cstdint>
#include <string>
#include <vector>

namespace noware::fwboot {

// ------------------------------------------------------------ hashes
std::string Sha1Hex(const uint8_t* data, size_t len);
inline std::string Sha1Hex(const std::vector<uint8_t>& v) {
    return Sha1Hex(v.data(), v.size());
}
std::string Base64Encode(const std::vector<uint8_t>& v);
bool Base64Decode(const std::string& s, std::vector<uint8_t>* out);

// ------------------------------------------------------------ X.509
struct X509CertInfo {
    std::vector<uint8_t> der;
    std::string sha256;        // fingerprint (lowercase hex)
    std::string sha1;          // thumbprint (lowercase hex)
    std::string subject_cn;
    std::string issuer_cn;
    std::string serial_hex;
    int64_t not_before = 0;    // unix seconds
    int64_t not_after = 0;
    bool is_ca = false;
    bool self_signed = false;  // subject == issuer (signature checked apart)
    std::string key_alg;       // "RSA-2048", "EC-P256", "unknown"
    std::string sig_alg;       // e.g. "sha256WithRSAEncryption"
    bool parsed = false;
    std::string error;
};
X509CertInfo ParseX509(const std::vector<uint8_t>& der);
// PEM ("-----BEGIN CERTIFICATE-----") or raw DER -> DER bytes.
bool CertBytesFromPemOrDer(const std::vector<uint8_t>& in,
                           std::vector<uint8_t>* der_out);
// Verify child's TBS signature with parent's public key.
bool VerifyCertSignature(const X509CertInfo& child,
                         const X509CertInfo& parent, std::string* why = nullptr);

// A fingerprint-only trust anchor (Microsoft preset): the certificate
// itself is NOT bundled. Chain verification trusts a certificate found
// in the image's PKCS#7 whose SHA-1 thumbprint matches a preset record,
// after verifying every signature below it. If the anchor certificate
// is not present in the signature, the chain cannot be verified and
// the image is refused with that reason (never name-only trust).
struct PresetAnchor {
    std::string name;       // e.g. "Microsoft Corporation UEFI CA 2011"
    std::string sha1;       // published thumbprint, lowercase hex
    std::string role;       // "db" (boot images) etc.
};
std::vector<PresetAnchor> MicrosoftPresetAnchors();

// ------------------------------------------------------- Authenticode
struct AuthenticodeResult {
    bool present = false;          // PE certificate table exists
    bool pkcs7_parsed = false;
    bool content_digest_ok = false; // SpcIndirectData digest == PE hash
    bool message_digest_ok = false; // signed attr == hash of content
    bool signature_ok = false;      // signerInfo signature verifies
    bool chain_trusted = false;     // chain ends at db cert / preset anchor
    bool revoked = false;           // signer/chain cert in dbx
    bool expired = false;           // leaf/intermediate outside validity
    std::string signer_cn;
    std::string issuer_cn;
    std::string anchor_name;        // db cert CN or preset name that trusted it
    std::string digest_alg;         // "sha256" etc.
    std::string reason;             // plain language, first failure or success
    std::vector<X509CertInfo> certs; // certificates carried in the PKCS#7
};

// now_unix <= 0 means "use the system clock".
AuthenticodeResult VerifyPeAuthenticode(
    const std::vector<uint8_t>& image,
    const std::vector<std::vector<uint8_t>>& db_certs_der,
    const std::vector<std::string>& dbx_cert_sha256,
    const std::vector<PresetAnchor>& preset_anchors,
    int64_t now_unix = 0);

// Authenticode PE hash (excludes checksum field, certificate-table
// directory entry and the certificate table itself). alg: sha1/256/384/512.
std::string AuthenticodePeHashHex(const std::vector<uint8_t>& image,
                                  const std::string& alg);

} // namespace noware::fwboot
