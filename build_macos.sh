#!/usr/bin/env bash
# NoWare Workstation — Native macOS Build, Entitlement Signing, Self-Test & .dmg Packager
# Supports Apple Silicon (arm64), Intel (x86_64), and Universal2 (--universal).
set -euo pipefail

VER="2.3.0"
ROOT_DIR="$(cd "$(dirname "$0")" && pwd)"
BUILD_DIR="${ROOT_DIR}/build/macos"
APP_DIR="${BUILD_DIR}/NoWare.app"
RELEASE_DIR="${ROOT_DIR}/release/v${VER}"

ARCH_FLAGS=""
ARCH_LABEL="$(uname -m)"
if [[ "${1:-}" == "--universal" ]]; then
    ARCH_FLAGS="-arch arm64 -arch x86_64"
    ARCH_LABEL="Universal2 (arm64 + x86_64)"
fi

echo "================================================================"
echo " NoWare Workstation v${VER} — Native macOS Builder"
echo " Target Arch : ${ARCH_LABEL}"
echo " Compiler    : $(clang++ --version | head -n 1)"
echo "================================================================"

rm -rf "${BUILD_DIR}"
mkdir -p "${BUILD_DIR}/obj" \
         "${APP_DIR}/Contents/MacOS" \
         "${APP_DIR}/Contents/Resources" \
         "${RELEASE_DIR}"

CXX_COMMON="-std=c++20 -O2 -Wall -Wextra -Wno-unused-parameter -I${ROOT_DIR}/include ${ARCH_FLAGS}"

BLK_SRCS=(
    src/blk/blk_raw.cpp
    src/blk/blk_vhd.cpp
    src/blk/blk_vhdx.cpp
    src/blk/blk_vmdk.cpp
    src/blk/blk_qcow2.cpp
    src/blk/blk_vdi.cpp
    src/blk/blk_dmg.cpp
    src/blk/blk_cow.cpp
    src/blk/blk_factory.cpp
)

CORE_SRCS=(
    src/macos/noware_macos_bridge.cpp
    src/accel/accel_factory.cpp
    src/accel/hvf_accel.cpp
    src/accel/soft_x86_accel.cpp
)

echo "[1/6] Compiling Universal Disk Engine (RAW/ISO/DMG/VHD/VHDX/VMDK/QCOW2/VDI/CoW)..."
BLK_OBJS=()
for src in "${BLK_SRCS[@]}"; do
    obj="${BUILD_DIR}/obj/$(basename "${src%.cpp}.o")"
    clang++ ${CXX_COMMON} -c "${ROOT_DIR}/${src}" -o "${obj}"
    BLK_OBJS+=("${obj}")
done
ar rcs "${BUILD_DIR}/libnoware_blk.a" "${BLK_OBJS[@]}"

echo "[2/6] Compiling Apple Hypervisor.framework, Soft-x86 & POSIX Shared Bridge..."
CORE_OBJS=()
for src in "${CORE_SRCS[@]}"; do
    obj="${BUILD_DIR}/obj/$(basename "${src%.cpp}.o")"
    clang++ ${CXX_COMMON} -c "${ROOT_DIR}/${src}" -o "${obj}"
    CORE_OBJS+=("${obj}")
done

echo "[3/6] Building noware-img CLI & noware-guest-agent-macos..."
clang++ ${CXX_COMMON} \
    "${ROOT_DIR}/src/macos/noware_img_macos.cpp" \
    "${BUILD_DIR}/obj/noware_macos_bridge.o" \
    "${BUILD_DIR}/libnoware_blk.a" \
    -lpthread -o "${BUILD_DIR}/noware-img"

clang++ ${CXX_COMMON} \
    "${ROOT_DIR}/src/guest/noware_guest_agent_macos.cpp" \
    -framework ApplicationServices -framework CoreFoundation \
    -o "${BUILD_DIR}/noware-guest-agent-macos"

echo "[4/6] Building Native Cocoa/AppKit NoWare.app Bundle..."
clang++ ${CXX_COMMON} -fobjc-arc -x objective-c++ \
    "${ROOT_DIR}/src/ui/main_macos.mm" \
    "${CORE_OBJS[@]}" \
    "${BUILD_DIR}/libnoware_blk.a" \
    -framework Cocoa \
    -framework Hypervisor \
    -framework QuartzCore \
    -framework CoreGraphics \
    -lpthread \
    -o "${APP_DIR}/Contents/MacOS/NoWare"

cp "${ROOT_DIR}/macos/Info.plist" "${APP_DIR}/Contents/Info.plist"
cp "${BUILD_DIR}/noware-img" "${APP_DIR}/Contents/MacOS/noware-img"
cp "${BUILD_DIR}/noware-guest-agent-macos" "${APP_DIR}/Contents/MacOS/noware-guest-agent-macos"

# Generate native .icns app icon from assets/noware_icon.png if iconutil & sips exist
if [[ -f "${ROOT_DIR}/assets/noware_icon.png" ]] && command -v sips >/dev/null && command -v iconutil >/dev/null; then
    ICONSET="${BUILD_DIR}/noware.iconset"
    mkdir -p "${ICONSET}"
    for sz in 16 32 128 256 512; do
        sips -z ${sz} ${sz} "${ROOT_DIR}/assets/noware_icon.png" --out "${ICONSET}/icon_${sz}x${sz}.png" >/dev/null 2>&1 || true
        sz2=$((sz * 2))
        sips -z ${sz2} ${sz2} "${ROOT_DIR}/assets/noware_icon.png" --out "${ICONSET}/icon_${sz}x${sz}@2x.png" >/dev/null 2>&1 || true
    done
    iconutil -c icns "${ICONSET}" -o "${APP_DIR}/Contents/Resources/noware.icns" || true
fi

echo "[5/6] Signing NoWare.app with com.apple.security.hypervisor entitlement..."
codesign --force --deep --sign - \
    --entitlements "${ROOT_DIR}/macos/entitlements.plist" \
    "${APP_DIR}"
codesign --verify --deep --strict "${APP_DIR}"

echo "[6/6] Running macOS Disk Engine Self-Test & Packaging Release .dmg..."
TMP_TEST="${BUILD_DIR}/selftest"
mkdir -p "${TMP_TEST}/share"
echo "NoWare macOS Self-Test OK" > "${TMP_TEST}/share/hello.txt"
"${BUILD_DIR}/noware-img" create vhdx 4M "${TMP_TEST}/test.vhdx"
"${BUILD_DIR}/noware-img" info "${TMP_TEST}/test.vhdx"
"${BUILD_DIR}/noware-img" convert "${TMP_TEST}/test.vhdx" qcow2 "${TMP_TEST}/test.qcow2"
"${BUILD_DIR}/noware-img" info "${TMP_TEST}/test.qcow2"
"${BUILD_DIR}/noware-img" mkdmg "${TMP_TEST}/share" "${TMP_TEST}/share.dmg"
"${BUILD_DIR}/noware-img" info "${TMP_TEST}/share.dmg"
rm -rf "${TMP_TEST}"

DMG_STAGE="${BUILD_DIR}/dmg_stage"
rm -rf "${DMG_STAGE}"
mkdir -p "${DMG_STAGE}"
cp -R "${APP_DIR}" "${DMG_STAGE}/NoWare.app"
ln -s /Applications "${DMG_STAGE}/Applications"

OUT_DMG="${RELEASE_DIR}/NoWare-v${VER}-macOS.dmg"
hdiutil create -quiet -ov -volname "NoWare Workstation v${VER}" \
    -srcfolder "${DMG_STAGE}" -format UDZO "${OUT_DMG}"

echo "================================================================"
echo " SUCCESS!"
echo " App Bundle  : ${APP_DIR}"
echo " Disk CLI    : ${BUILD_DIR}/noware-img"
echo " Guest Agent : ${BUILD_DIR}/noware-guest-agent-macos"
echo " Release DMG : ${OUT_DMG}"
echo "================================================================"
