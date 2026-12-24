#!/usr/bin/env bash
# NoWare Ring-0 Driver Authenticode Test-Signer (Linux cross-build)
#
# Sets IMAGE_DLLCHARACTERISTICS_FORCE_INTEGRITY (/INTEGRITYCHECK, 0x0080) on
# the PE driver image, embeds a SHA-256 Authenticode signature via osslsigncode,
# verifies the signature cryptographically, and exports ONLY the public
# certificate (noware_test.cer) alongside the driver. Private keys are NEVER
# copied into packages or committed to git.
#
# Certificate selection (in order):
#   1. NOWARE_SIGN_PFX (+ optional NOWARE_SIGN_PASS)
#   2. NOWARE_SIGN_CERT + NOWARE_SIGN_KEY
#   3. Ephemeral build-local RSA-2048 SHA-256 Code Signing cert generated in
#      build-mingw/driver-cert/ (gitignored).
#
# Optional:
#   NOWARE_TIMESTAMP_URL  RFC 3161 timestamp server URL (offline by default)
#
# Usage: bash driver/sign_driver_linux.sh <path/to/noware_hv.sys> [out_cer_path]
set -euo pipefail

if [ $# -lt 1 ]; then
  echo "Usage: $0 <driver.sys> [out_cer_path]" >&2
  exit 2
fi

SYS="$1"
OUT_CER="${2:-$(dirname "$SYS")/noware_test.cer}"

if [ ! -f "$SYS" ]; then
  echo "ERROR: driver binary not found: $SYS" >&2
  exit 1
fi

if ! command -v osslsigncode >/dev/null 2>&1; then
  echo "ERROR: osslsigncode not installed (install with: sudo apt-get install osslsigncode)" >&2
  exit 1
fi

if ! command -v openssl >/dev/null 2>&1; then
  echo "ERROR: openssl not installed" >&2
  exit 1
fi

# 1. Normalize PE driver headers BEFORE signing:
#    - Clear IMAGE_FILE_DLL (0x2000) set by -shared so COFF Characteristics
#      matches a real WDK /DRIVER native image (while retaining .reloc).
#    - Set IMAGE_DLLCHARACTERISTICS_FORCE_INTEGRITY (0x0080, MSVC /INTEGRITYCHECK)
#      so Windows Code Integrity accepts the kernel driver and osslsigncode
#      includes both flags in the Authenticode digest & PE checksum.
python3 - "$SYS" <<'PY'
import struct, sys
p = sys.argv[1]
data = bytearray(open(p, "rb").read())
if data[:2] != b"MZ":
    raise SystemExit("Not a valid MZ/PE binary: " + p)
pe_off = struct.unpack_from("<I", data, 0x3C)[0]
if data[pe_off:pe_off+4] != b"PE\x00\x00":
    raise SystemExit("Missing PE signature in: " + p)
coff_chars_off = pe_off + 4 + 18
coff_chars = struct.unpack_from("<H", data, coff_chars_off)[0]
coff_chars &= ~0x2000  # Clear IMAGE_FILE_DLL
struct.pack_into("<H", data, coff_chars_off, coff_chars)
opt_off = pe_off + 24
magic = struct.unpack_from("<H", data, opt_off)[0]
if magic not in (0x10B, 0x20B):
    raise SystemExit(f"Unsupported PE Optional Header magic: 0x{magic:04x}")
dll_chars_off = opt_off + 70
dll_chars = struct.unpack_from("<H", data, dll_chars_off)[0]
# 0x0080 = IMAGE_DLLCHARACTERISTICS_FORCE_INTEGRITY
dll_chars |= 0x0080
struct.pack_into("<H", data, dll_chars_off, dll_chars)
open(p, "wb").write(data)
PY

CERT_DIR="$(dirname "$SYS")/../driver-cert"
mkdir -p "$CERT_DIR"
VERIFY_CA=""
SIGN_ARGS=()

if [ -n "${NOWARE_SIGN_PFX:-}" ] && [ -f "$NOWARE_SIGN_PFX" ]; then
  SIGN_ARGS=(-pkcs12 "$NOWARE_SIGN_PFX")
  if [ -n "${NOWARE_SIGN_PASS:-}" ]; then
    SIGN_ARGS+=(-pass "$NOWARE_SIGN_PASS")
  fi
  VERIFY_CA="$CERT_DIR/provided_ca.crt"
  openssl pkcs12 -in "$NOWARE_SIGN_PFX" -clcerts -nokeys \
    -passin "pass:${NOWARE_SIGN_PASS:-}" -out "$VERIFY_CA" 2>/dev/null
  openssl x509 -in "$VERIFY_CA" -outform DER -out "$OUT_CER"
elif [ -n "${NOWARE_SIGN_CERT:-}" ] && [ -n "${NOWARE_SIGN_KEY:-}" ] \
     && [ -f "$NOWARE_SIGN_CERT" ] && [ -f "$NOWARE_SIGN_KEY" ]; then
  SIGN_ARGS=(-certs "$NOWARE_SIGN_CERT" -key "$NOWARE_SIGN_KEY")
  VERIFY_CA="$NOWARE_SIGN_CERT"
  openssl x509 -in "$NOWARE_SIGN_CERT" -outform DER -out "$OUT_CER"
else
  # Generate a build-local ephemeral RSA-2048 SHA-256 Code Signing cert (never committed).
  # Uses standard end-entity Code Signing extensions (matching WDK New-SelfSignedCertificate
  # -Type CodeSigningCert) so Windows ci.dll never fails CERT_E_PURPOSE / BasicConstraints.
  LOCAL_CRT="$CERT_DIR/noware_test.crt"
  LOCAL_KEY="$CERT_DIR/noware_test.key"
  LOCAL_CNF="$CERT_DIR/noware_test.cnf"
  if [ ! -f "$LOCAL_CRT" ] || [ ! -f "$LOCAL_KEY" ]; then
    cat > "$LOCAL_CNF" <<'EOF'
[req]
distinguished_name = dn
x509_extensions = v3_codesign
prompt = no

[dn]
CN = NoWareHV Test Signer
O = NoWare Hypervisor Project
OU = Ring-0 Driver Test Signing

[v3_codesign]
basicConstraints = CA:FALSE
keyUsage = critical, digitalSignature
extendedKeyUsage = codeSigning
subjectKeyIdentifier = hash
EOF
    openssl req -x509 -newkey rsa:2048 -sha256 -days 3650 -nodes \
      -keyout "$LOCAL_KEY" -out "$LOCAL_CRT" -config "$LOCAL_CNF" 2>/dev/null
    chmod 600 "$LOCAL_KEY"
  fi
  SIGN_ARGS=(-certs "$LOCAL_CRT" -key "$LOCAL_KEY")
  VERIFY_CA="$LOCAL_CRT"
  openssl x509 -in "$LOCAL_CRT" -outform DER -out "$OUT_CER"
fi

if [ -n "${NOWARE_TIMESTAMP_URL:-}" ]; then
  SIGN_ARGS+=(-ts "$NOWARE_TIMESTAMP_URL")
fi

# Strip any prior signature only if PE Security Directory (entry 4) is non-empty
# (osslsigncode 2.8 can segfault if remove-signature is run on an unsigned PE).
HAS_SIG="$(python3 - "$SYS" <<'PY'
import struct, sys
data = open(sys.argv[1], "rb").read()
pe_off = struct.unpack_from("<I", data, 0x3C)[0]
opt_off = pe_off + 24
magic = struct.unpack_from("<H", data, opt_off)[0]
# DataDirectory starts at opt+96 (PE32) or opt+112 (PE32+); Security Directory is entry #4 (+32)
dd_off = opt_off + (112 if magic == 0x20B else 96) + 4 * 8
sec_rva, sec_sz = struct.unpack_from("<II", data, dd_off)
print("1" if (sec_rva != 0 and sec_sz != 0) else "0")
PY
)"
TMP_CLEAN="${SYS}.clean.tmp"
TMP_SIGNED="${SYS}.signed.tmp"
rm -f "$TMP_CLEAN" "$TMP_SIGNED"
if [ "$HAS_SIG" = "1" ]; then
  if osslsigncode remove-signature -in "$SYS" -out "$TMP_CLEAN" >/dev/null 2>&1; then
    mv "$TMP_CLEAN" "$SYS"
  else
    rm -f "$TMP_CLEAN"
  fi
fi

# Sign with SHA-256 + PE page hashes (-ph) required by Windows 10/11 ci.dll
osslsigncode sign "${SIGN_ARGS[@]}" \
  -h sha256 -ph \
  -n "NoWareHV Ring-0 Hypervisor Driver" \
  -i "https://github.com/testednation/noware" \
  -in "$SYS" -out "$TMP_SIGNED" >/dev/null

mv "$TMP_SIGNED" "$SYS"

# Cryptographically verify the embedded Authenticode signature & PE checksum
osslsigncode verify -CAfile "$VERIFY_CA" "$SYS" >/dev/null

FP="$(openssl x509 -in "$VERIFY_CA" -noout -fingerprint -sha256 | sed 's/.*=//')"
echo "   [SIGNED] $SYS (SHA-256 Authenticode + PageHashes + FORCE_INTEGRITY, cert=$OUT_CER, SHA256=$FP)"
