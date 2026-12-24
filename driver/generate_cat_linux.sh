#!/usr/bin/env bash
# NoWare Ring-0 Driver Catalog Manifest & WHQL Attestation Metadata Generator (Linux cross-build)
#
# Produces deterministic SHA-256 catalog manifest (noware_hv.cat.json) and
# Windows MakeCAB DDF descriptor (noware_whql_<arch>.ddf) alongside the
# test-signed noware_hv.sys + noware_hv.inf so Windows CI runners can run
# Inf2Cat + WHQL Attestation submission with zero manual steps.
#
# Usage: bash driver/generate_cat_linux.sh <driver_dir> <arch>
set -euo pipefail

if [ $# -lt 2 ]; then
  echo "Usage: $0 <driver_dir> <x64|x86>" >&2
  exit 2
fi

DRV_DIR="$1"
ARCH="$2"
SYS="$DRV_DIR/noware_hv.sys"
INF="$DRV_DIR/noware_hv.inf"
CER="$DRV_DIR/noware_test.cer"

if [ ! -f "$SYS" ] || [ ! -f "$INF" ]; then
  echo "ERROR: missing noware_hv.sys or noware_hv.inf in $DRV_DIR" >&2
  exit 1
fi

SYS_SHA="$(sha256sum "$SYS" | awk '{print $1}')"
INF_SHA="$(sha256sum "$INF" | awk '{print $1}')"
CER_SHA=""
if [ -f "$CER" ]; then
  CER_SHA="$(sha256sum "$CER" | awk '{print $1}')"
fi
VERSION="$(sed -n 's/.*NOWARE_VERSION_STR[[:space:]]*"\([^"]*\)".*/\1/p' include/noware/version.h 2>/dev/null || echo "2.12.0")"

OS_TARGETS='["10_X64","Server10_X64"]'
if [ "$ARCH" = "x86" ]; then
  OS_TARGETS='["10_X86","7_X86","XP_X86"]'
fi

cat > "$DRV_DIR/noware_hv.cat.json" <<EOF
{
  "schema": "noware-driver-catalog/v1",
  "version": "$VERSION",
  "arch": "$ARCH",
  "catalog_file": "noware_hv.cat",
  "os_targets": $OS_TARGETS,
  "files": {
    "noware_hv.sys": { "sha256": "$SYS_SHA", "bytes": $(stat -c%s "$SYS") },
    "noware_hv.inf": { "sha256": "$INF_SHA", "bytes": $(stat -c%s "$INF") },
    "noware_test.cer": { "sha256": "$CER_SHA" }
  },
  "attestation_workflow": "driver/generate_cat.cmd $ARCH --attestation-cab"
}
EOF

cat > "$DRV_DIR/noware_whql_${ARCH}.ddf" <<EOF
.OPTION EXPLICIT
.Set CabinetFileCountThreshold=0
.Set FolderFileCountThreshold=0
.Set FolderSizeThreshold=0
.Set MaxCabinetSize=0
.Set MaxDiskFileCount=0
.Set MaxDiskSize=0
.Set CompressionType=MSZIP
.Set Cabinet=on
.Set Compress=on
.Set CabinetNameTemplate=noware_hv_${ARCH}_attestation.cab
.Set DestinationDir=noware_hv
noware_hv.sys
noware_hv.inf
noware_hv.cat
EOF

echo "   [CATALOG] $DRV_DIR/noware_hv.cat.json + noware_whql_${ARCH}.ddf"
