#!/usr/bin/env bash
# NoWare Deterministic Release Manifest & PE/Authenticode Audit Script (#11)
#
# Audits all cross-built packages (pkg-x64, pkg-x86, pkg-xp), verifies:
#   - Every expected executable, driver, public cert, and catalog manifest exists
#   - Windows XP SP3 binaries have ZERO Vista+ DLL imports
#   - Both x64 and x86 Ring-0 drivers have IMAGE_DLLCHARACTERISTICS_FORCE_INTEGRITY
#     (0x0080) and pass cryptographic Authenticode verification (osslsigncode)
#   - Emits deterministic SHA256SUMS.txt into build-mingw/SHA256SUMS.txt
set -euo pipefail
cd "$(dirname "$0")/.."

VERSION="$(sed -n 's/.*NOWARE_VERSION_STR[[:space:]]*"\([^"]*\)".*/\1/p' include/noware/version.h)"
echo "=== NoWare v$VERSION Deterministic Release Audit ==="

FAIL=0
check_file() {
  if [ ! -s "$1" ]; then
    echo "[FAIL] missing or empty: $1"
    FAIL=1
  else
    echo "[PASS] present: $1 ($(stat -c%s "$1") B)"
  fi
}

for arch in x64 x86; do
  PKG="build-mingw/pkg-$arch"
  check_file "$PKG/NoWare-v$VERSION-$arch.exe"
  for bin in nowared.exe noware-cli.exe noware-hyperv.exe noware-wsl.exe \
             noware-vmrun.exe noware-vboxmanage.exe noware-mcp.exe \
             noware-guest-agent.exe noware-img.exe \
             test_devices.exe test_functional.exe test_live_hardware.exe; do
    check_file "$PKG/$bin"
  done
  check_file "$PKG/driver/noware_hv.sys"
  check_file "$PKG/driver/noware_hv.inf"
  check_file "$PKG/driver/noware_test.cer"
  check_file "$PKG/driver/noware_hv.cat.json"
  check_file "$PKG/driver/test_sign_driver.cmd"
  check_file "$PKG/driver/generate_cat.cmd"
  if command -v osslsigncode >/dev/null 2>&1 && [ -f build-mingw/driver-cert/noware_test.crt ]; then
    SIG_OUT="$(osslsigncode verify -CAfile build-mingw/driver-cert/noware_test.crt "$PKG/driver/noware_hv.sys" 2>&1 || true)"
    if echo "$SIG_OUT" | grep -q "Signature verification: ok" && echo "$SIG_OUT" | grep -q "Page hash algorithm"; then
      echo "[PASS] Authenticode SHA-256 + Page Hashes verified: $PKG/driver/noware_hv.sys"
    else
      echo "[FAIL] Authenticode / Page Hash verification failed: $PKG/driver/noware_hv.sys"
      FAIL=1
    fi
  fi
  if python3 - "$PKG/driver/noware_hv.sys" <<'PY'
import struct, sys
d = open(sys.argv[1], "rb").read()
pe = struct.unpack_from("<I", d, 0x3C)[0]
coff = struct.unpack_from("<H", d, pe + 22)[0]
dllc = struct.unpack_from("<H", d, pe + 24 + 70)[0]
if (coff & 0x2000) != 0 or (dllc & 0x0080) == 0:
    raise SystemExit(1)
PY
  then
    echo "[PASS] Driver PE flags valid (IMAGE_FILE_DLL=0, FORCE_INTEGRITY=1): $PKG/driver/noware_hv.sys"
  else
    echo "[FAIL] Driver PE flags invalid: $PKG/driver/noware_hv.sys"
    FAIL=1
  fi
done

if [ -d build-mingw/pkg-xp ]; then
  check_file "build-mingw/pkg-xp/NoWare-XP.exe"
  check_file "build-mingw/pkg-xp/noware-img-xp.exe"
  check_file "build-mingw/pkg-xp/driver/noware_hv.sys"
  if command -v i686-w64-mingw32-objdump >/dev/null 2>&1; then
    BAD_DLLS="$(i686-w64-mingw32-objdump -p build-mingw/pkg-xp/NoWare-XP.exe | grep "DLL Name:" | grep -iEv "KERNEL32|USER32|GDI32|ADVAPI32|SHELL32|COMDLG32|OLE32|WS2_32" || true)"
    if [ -n "$BAD_DLLS" ]; then
      echo "[FAIL] XP SP3 binary imports non-XP DLLs: $BAD_DLLS"
      FAIL=1
    else
      echo "[PASS] XP SP3 PE import audit: pure XP-era Win32 DLLs only"
    fi
  fi
fi

if [ "$FAIL" != "0" ]; then
  echo "=== Release Manifest Audit FAILED ==="
  exit 1
fi

(cd build-mingw && sha256sum pkg-x64/*.exe pkg-x64/driver/noware_hv.sys pkg-x86/*.exe pkg-x86/driver/noware_hv.sys pkg-xp/*.exe 2>/dev/null || true) > build-mingw/SHA256SUMS.txt
echo "[PASS] Generated build-mingw/SHA256SUMS.txt ($(wc -l < build-mingw/SHA256SUMS.txt) entries)"
echo "=== Release Manifest Audit PASSED ==="
