#!/usr/bin/env bash
# TheoryCraftOS - a minimal UEFI x86_64 operating system.
# Copyright (C) 2026 Christopher Schaefer
#
# This program is free software: you can redistribute it and/or modify
# it under the terms of the GNU Affero General Public License as published
# by the Free Software Foundation, either version 3 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU Affero General Public License for more details.
#
# You should have received a copy of the GNU Affero General Public License
# along with this program.  If not, see <https://www.gnu.org/licenses/>.
#
# Builds msvcp90.dll and msvcp80.dll, the C++ standard libraries of Visual C++ 2008 and 2005 (src/Windows/msvcp90, adapted from Wine's dlls/msvcp90),
# for x86_64 (System32, called by CMakeLists.txt) or i686 (SysWOW64, called by scripts/build-wow64-dlls.sh). One set of sources, built twice with
# _MSVCP_VER=90 and 80, as Wine builds them. They are linked with mingw's headers, against kernel32.dll and msvcr90.dll / msvcr80.dll, which are
# this OS's msvcrt.dll (the loader folds the versioned C runtimes into it); the export tables come from the .spec files (scripts/gen-msvcp-def.py).
# Usage: scripts/build-msvcp.sh <x86_64|i686> <output folder> <kernel32 to link against: kernel32.dll or libkernel32.a>
set -euo pipefail
cd "$(dirname "$0")/.."
arch=$1
out=$2
kernel32=$3
src=src/Windows/msvcp90
cc=$arch-w64-mingw32-gcc
dlltool=$arch-w64-mingw32-dlltool
if [ "$arch" = i686 ]; then
  cc=${WOW64_CC:-$cc}
  dlltool=${WOW64_DLLTOOL:-$dlltool}
  # (SSE2 for the floating point; the stack may come aligned to 4 bytes only, as 32-bit Windows code leaves it)
  arch_flags="-msse2 -mincoming-stack-boundary=2 -Wl,--enable-stdcall-fixup"
  entry=_DllMain@12
else
  arch_flags=""
  entry=DllMain
fi
mkdir -p "$out/msvcp-obj"
# (-w: Wine's sources as they are; the warnings of this OS's own code do not apply to them)
flags="-O2 -w -fno-builtin -fno-strict-aliasing -fno-stack-protector -fasynchronous-unwind-tables -I$src/compat -I$src -include $src/compat/tcos_wine_compat.h
       -D__USE_MINGW_ANSI_STDIO=0 -D__WINE_PE_BUILD -D_WIN32_WINNT=0x0a00 -D__MSVCRT_VERSION__=0x900 $arch_flags"
sources="exception ios locale math memory misc msvcp_main string"
for version in 90 80; do
  obj=$out/msvcp-obj/$version
  mkdir -p "$obj"
  objects=""
  for name in $sources; do
    $cc $flags -D_MSVCP_VER=$version -c -o "$obj/$name.o" "$src/$name.c" &
    objects="$objects $obj/$name.o"
  done
  wait
  # (the names are the i386 ones, "_CxxThrowException@8" for a stdcall function; x86_64 has no such decoration)
  if [ "$arch" = i686 ]; then
    sed "s/^LIBRARY msvcr90.dll/LIBRARY msvcr$version.dll/" "$src/msvcr90.def" > "$obj/msvcr$version.def"
    $dlltool -k -d "$obj/msvcr$version.def" -l "$obj/libmsvcr$version.a"
    $dlltool -k -d "$src/kernel32_forwarded.def" -l "$obj/libkernel32_forwarded.a"
    extra_libs="$obj/libkernel32_forwarded.a"
  else
    sed "s/^LIBRARY msvcr90.dll/LIBRARY msvcr$version.dll/; s/@[0-9]*$//" "$src/msvcr90.def" > "$obj/msvcr$version.def"
    $dlltool -d "$obj/msvcr$version.def" -l "$obj/libmsvcr$version.a"
    extra_libs=""
  fi
  python3 scripts/gen-msvcp-def.py "$src/msvcp$version.spec" "$arch" "msvcp$version.dll" "$obj/msvcp$version.def" "$src/tcos_exports$version.spec"
  $cc -shared -nostdlib -Wl,--entry=$entry -Wl,--image-base=$([ "$arch" = i686 ] && echo 0x6c000000 || echo 0x180380000) $arch_flags \
      -o "$out/msvcp$version.dll" $objects "$obj/msvcp$version.def" "$obj/libmsvcr$version.a" "$kernel32" $extra_libs -lgcc
done
