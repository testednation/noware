#!/usr/bin/env bash
# NoWare ring-0 driver cross-build (Linux -> Windows .sys, x64 + x86).
#
# Supports both llvm-mingw (x86_64/i686-w64-mingw32-clang) and standard system
# clang + lld + mingw-w64-dev packages. The MASM trampoline is translated in
# vmx_asm_gas.S; VMX intrinsics are inline-asm wrappers in noware_km_compat.h.
# The WDK/MSVC route remains build_driver.cmd.
#
# Output: build-mingw/driver-x64/noware_hv.sys (Win7+ x64, VT-x/EPT + Nested VT-x + Shadow EPT02)
#         build-mingw/driver-x86/noware_hv.sys (XP SP3+ x86, loads cleanly, runtime-gated)
#
# Usage: bash driver/build_driver_mingw.sh [x64|x86|all]
set -euo pipefail
cd "$(dirname "$0")/.."
export TMPDIR="$PWD/build-mingw/tmp"
mkdir -p "$TMPDIR"

TC=""
for d in "$HOME"/workspace/toolchains/llvm-mingw-*/; do
  [ -x "${d}bin/x86_64-w64-mingw32-clang" ] && TC="${d%/}"
done
if [ -z "$TC" ] && command -v x86_64-w64-mingw32-clang >/dev/null; then
  TC="$(dirname "$(dirname "$(command -v x86_64-w64-mingw32-clang)")")"
fi

if [ -n "$TC" ]; then
  echo "== driver cross-build with llvm-mingw: $TC =="
elif command -v clang >/dev/null && command -v lld >/dev/null; then
  echo "== driver cross-build with system clang + lld + mingw-w64-dev =="
else
  echo "Neither llvm-mingw nor system clang+lld found" >&2
  exit 1
fi

build_driver() {
  local arch="$1" triple="$2" defs="$3" entry="$4" sysver="$5"
  local out="build-mingw/driver-$arch"
  mkdir -p "$out"
  echo "-- $arch ($triple) --"

  local cc_arr=() windres_bin="" extra_inc=() extra_ld=()
  if [ -n "$TC" ]; then
    cc_arr=("$TC/bin/$triple-clang")
    windres_bin="$TC/bin/$triple-windres"
    extra_inc=("-I$TC/$triple/include/ddk")
  else
    cc_arr=(clang --target="$triple")
    windres_bin="${triple}-windres"
    extra_inc=("-I/usr/$triple/include/ddk" "-I/usr/$triple/include")
    extra_ld=(-fuse-ld=lld "-L/usr/$triple/lib" -Wl,--allow-multiple-definition)
  fi

  local flags=(-O2 -ffreestanding -fno-stack-protector -mno-red-zone
    -mgeneral-regs-only -fms-extensions -Wno-pragma-pack
    -D_KERNEL_MODE $defs -DPOOL_ZERO_DOWN_LEVEL_SUPPORT
    "${extra_inc[@]}" -Iinclude)

  for f in driver vmx nested_vmx ept svm; do
    "${cc_arr[@]}" "${flags[@]}" -c "driver/$f.c" -o "$out/$f.o"
  done
  "${cc_arr[@]}" -c driver/vmx_asm_gas.S -o "$out/vmx_asm.o"
  local res_objs=()
  if command -v "$windres_bin" >/dev/null; then
    "$windres_bin" driver/noware_hv.rc -O coff -o "$out/noware_hv.res.o"
    res_objs=("$out/noware_hv.res.o")
  fi

  "${cc_arr[@]}" "${extra_ld[@]}" -nostdlib -shared \
    -Wl,--entry,"$entry" -Wl,--subsystem,native -Wl,--nxcompat \
    -Wl,--major-subsystem-version,"${sysver%.*}" \
    -Wl,--minor-subsystem-version,"${sysver#*.}" \
    -Wl,--major-os-version,"${sysver%.*}" \
    -Wl,--minor-os-version,"${sysver#*.}" \
    -o "$out/noware_hv.sys" \
    "$out/driver.o" "$out/vmx.o" "$out/nested_vmx.o" "$out/ept.o" "$out/svm.o" "$out/vmx_asm.o" \
    "${res_objs[@]}" -lntoskrnl -lhal

  cp driver/noware_hv.inf driver/install_driver.cmd \
     driver/install_autostart.cmd driver/uninstall_driver.cmd \
     driver/driver_ctl.cmd driver/test_sign_driver.cmd \
     driver/generate_cat.cmd "$out/"

  local sign_state="unsigned"
  if [ "${NOWARE_NO_SIGN:-0}" != "1" ] && command -v osslsigncode >/dev/null 2>&1; then
    bash driver/sign_driver_linux.sh "$out/noware_hv.sys" "$out/noware_test.cer"
    sign_state="test-signed SHA-256 Authenticode + FORCE_INTEGRITY"
  fi
  bash driver/generate_cat_linux.sh "$out" "$arch"
  echo "   -> $out/noware_hv.sys ($(stat -c%s "$out/noware_hv.sys") bytes, $sign_state)"
}

case "${1:-all}" in
  x64) build_driver x64 x86_64-w64-mingw32 "-D_AMD64_ -DAMD64" DriverEntry 6.1 ;;
  x86) build_driver x86 i686-w64-mingw32 "-D_X86_ -Di386" _DriverEntry@8 5.1 ;;
  all)
    build_driver x64 x86_64-w64-mingw32 "-D_AMD64_ -DAMD64" DriverEntry 6.1
    build_driver x86 i686-w64-mingw32 "-D_X86_ -Di386" _DriverEntry@8 5.1
    ;;
  *) echo "usage: $0 [x64|x86|all]" >&2; exit 2 ;;
esac
if [ "${NOWARE_NO_SIGN:-0}" != "1" ] && command -v osslsigncode >/dev/null 2>&1; then
  echo "== driver done (test-signed SHA-256 Authenticode, public noware_test.cer packaged) =="
else
  echo "== driver done (unsigned; install osslsigncode or unset NOWARE_NO_SIGN to test-sign) =="
fi
