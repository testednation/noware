#!/usr/bin/env bash
# NoWare ring-0 driver cross-build (Linux -> Windows .sys, x64 + x86).
#
# Uses llvm-mingw clang + mingw-w64 DDK headers and the mingw
# libntoskrnl/libhal import libraries. The MASM trampoline is translated
# in vmx_asm_gas.S; VMX intrinsics are inline-asm wrappers in
# noware_km_compat.h. The WDK/MSVC route remains build_driver.cmd.
#
# Output: build-mingw/driver-x64/noware_hv.sys (Win7+ x64, VT-x/EPT)
#         build-mingw/driver-x86/noware_hv.sys (XP SP3+ x86, loads and
#         reports unsupported: VM-entry is 64-bit, runtime-gated off)
# Both are UNSIGNED and not load-tested here.
#
# Usage: ./driver/build_driver_mingw.sh [x64|x86|all]
set -euo pipefail
cd "$(dirname "$0")/.."
export TMPDIR="$PWD/build-mingw/tmp"
mkdir -p "$TMPDIR"
# Locate llvm-mingw (SEH __try support) in workspace toolchains or PATH.
TC=""
for d in "$HOME"/workspace/toolchains/llvm-mingw-*/; do
  [ -x "${d}bin/x86_64-w64-mingw32-clang" ] && TC="${d%/}"
done
if [ -z "$TC" ] && command -v x86_64-w64-mingw32-clang >/dev/null; then
  TC="$(dirname "$(dirname "$(command -v x86_64-w64-mingw32-clang)")")"
fi
[ -n "$TC" ] || { echo "llvm-mingw clang not found" >&2; exit 1; }
echo "== driver cross-build with $TC =="

build_driver() {
  local arch="$1" triple="$2" defs="$3" entry="$4" sysver="$5"
  local out="build-mingw/driver-$arch"
  mkdir -p "$out"
  local cc="$TC/bin/$triple-clang"
  local flags="-O2 -ffreestanding -fno-stack-protector -mno-red-zone
    -mgeneral-regs-only -fms-extensions -Wno-pragma-pack
    -D_KERNEL_MODE $defs -DPOOL_ZERO_DOWN_LEVEL_SUPPORT
    -I$TC/$triple/include/ddk -Iinclude"
  echo "-- $arch ($triple) --"
  for f in driver vmx nested_vmx ept; do
    $cc $flags -c "driver/$f.c" -o "$out/$f.o"
  done
  $cc -c driver/vmx_asm_gas.S -o "$out/vmx_asm.o"
  "$TC/bin/$triple-windres" driver/noware_hv.rc -O coff -o "$out/noware_hv.res.o"
  $cc -nostdlib -shared \
    -Wl,--entry,"$entry" -Wl,--subsystem,native -Wl,--nxcompat \
    -Wl,--major-subsystem-version,"${sysver%.*}" \
    -Wl,--minor-subsystem-version,"${sysver#*.}" \
    -Wl,--major-os-version,"${sysver%.*}" \
    -Wl,--minor-os-version,"${sysver#*.}" \
    -o "$out/noware_hv.sys" \
    "$out/driver.o" "$out/vmx.o" "$out/nested_vmx.o" "$out/ept.o" "$out/vmx_asm.o" \
    "$out/noware_hv.res.o" -lntoskrnl -lhal
  cp driver/noware_hv.inf driver/install_driver.cmd \
     driver/install_autostart.cmd driver/uninstall_driver.cmd \
     driver/driver_ctl.cmd "$out/"
  echo "   -> $out/noware_hv.sys ($(stat -c%s "$out/noware_hv.sys") bytes, unsigned)"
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
echo "== driver done (unsigned, not load-tested) =="
