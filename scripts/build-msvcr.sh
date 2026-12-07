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
# Builds msvcr90.dll and msvcr80.dll, the C runtimes of Visual C++ 2008 and 2005 (src/Windows/msvcr90, Wine's dlls/msvcrt with its musl math library),
# for x86_64 (System32) or i686 (SysWOW64). One set of sources, built twice with _MSVCR_VER=90 and 80, as Wine builds them (dlls/msvcr90 and dlls/msvcr80
# take their sources from dlls/msvcrt). The C runtime is compiled against Wine's own headers (src/Windows/msvcr90/include: include/msvcrt for the C
# library, include for the Windows API), because its sources are written against their structures; the few headers Wine makes from .idl files are made
# here with widl. The export tables come from the .spec files and, for the exports Wine has as stubs, tcos_exports90.spec / tcos_exports80.spec
# (scripts/gen-msvcp-def.py).
# msvcrt.dll, the system's own C runtime, is the same sources built with _MSVCR_VER=0, as Wine builds its dlls/msvcrt; its export table is msvcrt.spec with
# tcos_exports_msvcrt.spec (the exports of Windows' msvcrt.dll that Wine has as stubs or leaves out).
# Usage: scripts/build-msvcr.sh <x86_64|i686> <output folder> <folder holding kernel32, ntdll, advapi32 and user32 to link against: lib<name>.a or <name>.dll>
#        [<dll> ...]      (msvcrt, msvcr90, msvcr80; msvcr90 and msvcr80 if none is named)
set -euo pipefail
cd "$(dirname "$0")/.."
arch=$1
out=$2
libdir=$3
shift 3
dlls=${*:-msvcr90 msvcr80}
src=src/Windows/msvcr90
cc=$arch-w64-mingw32-gcc
ar=$arch-w64-mingw32-ar
widl=${WIDL:-$(command -v $arch-w64-mingw32-widl || command -v x86_64-w64-mingw32-widl || command -v widl || true)}
if [ -z "$widl" ]; then
  echo "build-msvcr.sh: widl (mingw-w64 tools) is needed for the COM headers of Wine's msvcrt" >&2
  exit 1
fi
if [ "$arch" = i686 ]; then
  cc=${WOW64_CC:-$cc}
  ar=${WOW64_AR:-$ar}
  # (SSE2 for the floating point; the stack may come aligned to 4 bytes only, as 32-bit Windows code leaves it)
  arch_flags="-msse2 -mincoming-stack-boundary=2"
  crt0="setjmp exception"
  link_flags="-Wl,--enable-stdcall-fixup"
  widl_arch=--win32
  entry=_DllMain@12
  bases="msvcrt:0x6a800000 msvcr90:0x6b800000 msvcr80:0x6b000000"
else
  # (-fno-reorder-blocks-and-partition: a __TRY's language handler goes into its function's unwind information from the block itself,
  # compat/wine/exception.h, so the block must stay in the function's one piece of code)
  arch_flags="-fno-reorder-blocks-and-partition"
  crt0="setjmp tcos_frames_x86_64"
  link_flags=""
  widl_arch=--win64
  entry=DllMain
  bases="msvcrt:0x187400000 msvcr90:0x187000000 msvcr80:0x187200000"
fi
obj=$out/msvcr-obj-$(echo $dlls | tr ' ' -)      # (a folder of its own per set of DLLs: CMake may build msvcrt and msvcr90/msvcr80 side by side)
pids=""
wait_all() {      # (the compilers run side by side; any one failing fails the build)
  local failed=0
  for pid in $pids; do wait "$pid" || failed=1; done
  pids=""
  [ $failed = 0 ]
}
mkdir -p "$obj/include" "$obj/musl"

# The COM headers that Wine generates from its .idl files (unknwn.h for the WinRT exceptions of cppexcept.h, wtypes.h for wcs.c, and those ole2.h needs)
for idl in wtypesbase wtypes unknwn objidlbase objidl oaidl oleidl propidl; do
  "$widl" $widl_arch --nostdinc -I"$src/include" -h -o "$obj/include/$idl.h" "$src/include/$idl.idl"
done

# (-w: Wine's sources as they are; the warnings of this OS's own code do not apply to them. -nostdinc: Wine's headers only, never mingw's)
includes="-nostdinc -I$src/compat -I$src/include/msvcrt -I$src/include -I$obj/include"
common="-O2 -w -fno-builtin -fno-strict-aliasing -fno-stack-protector -fasynchronous-unwind-tables -D__WINE_PE_BUILD -DTCOS_MSVCR $arch_flags"

# musl's math functions (Wine's libs/musl, which Wine links into msvcrt as libmusl.a)
musl_objects=""
while read -r name; do
  [ -n "$name" ] || continue
  o="$obj/musl/$(echo "$name" | tr / _).o"
  $cc $common $includes -I$src/musl/src/internal -D_ACRTIMP= -D_NO_CRT_MATH_INLINE -c -o "$o" "$src/musl/$name" &
  pids="$pids $!"
  musl_objects="$musl_objects $o"
done < "$src/musl/sources.txt"
wait_all
rm -f "$obj/libmusl.a"
$ar rcs "$obj/libmusl.a" $musl_objects

# The parts of Wine's winecrt0 that msvcrt's __TRY blocks need (on x86_64, handlers of this OS's own: see tcos_frames_x86_64.c)
crt0_objects=""
mkdir -p "$obj/winecrt0"
for name in $crt0; do
  $cc $common $includes -c -o "$obj/winecrt0/$name.o" "$src/winecrt0/$name.c" &
  pids="$pids $!"
  crt0_objects="$crt0_objects $obj/winecrt0/$name.o"
done
wait_all

lib() {      # (an import library made by the build, else the DLL itself, which ld links against directly)
  if [ -f "$libdir/lib$1.a" ]; then echo "$libdir/lib$1.a"; elif [ -f "$libdir/$1.dll" ]; then echo "$libdir/$1.dll"; else echo "build-msvcr.sh: no $1 in $libdir" >&2; exit 1; fi
}
# (Wine delay-loads advapi32 and user32; here they are ordinary imports)
libs="$(lib ntdll) $(lib kernel32) $(lib advapi32) $(lib user32)"
if [ "$arch" = i686 ]; then
  dlltool=${WOW64_DLLTOOL:-$arch-w64-mingw32-dlltool}
  $dlltool -k -d "$src/kernel32_forwarded.def" -l "$obj/libkernel32_forwarded.a"
  libs="$libs $obj/libkernel32_forwarded.a"
fi

sources="console cpp ctype data dir environ errno except except_i386 except_x86_64 exception_ptr exit file heap iob locale lock main math mathf mbcs misc
         onexit process scanf sincos string thread time undname wcs
         tcos_conio tcos_cxx tcos_mbcs tcos_misc tcos_msvcrt tcos_printf"
for dll in $dlls; do
  base=
  for pair in $bases; do [ "${pair%%:*}" = "$dll" ] && base=${pair#*:}; done
  [ -n "$base" ] || { echo "build-msvcr.sh: unknown C runtime $dll" >&2; exit 1; }
  case $dll in
    msvcrt) version=0; additions=$src/tcos_exports_msvcrt.spec ;;
    *) version=${dll#msvcr}; additions=$src/tcos_exports$version.spec ;;
  esac
  vobj=$obj/$version
  mkdir -p "$vobj"
  objects=""
  for name in $sources; do
    $cc $common $includes -I$src -D__WINESRC__ -D_CORECRT_BUILD -D_MSVCR_VER=$version -c -o "$vobj/$name.o" "$src/$name.c" &
    pids="$pids $!"
    objects="$objects $vobj/$name.o"
  done
  wait_all
  # (the "@ stub" lines of Wine's spec, exports Wine has no code for, are implemented by the tcos_*.c files: the additions spec maps each to its
  # function)
  python3 scripts/gen-msvcp-def.py "$src/$dll.spec" "$arch" "$dll.dll" "$vobj/$dll.def" "$additions"
  $cc -shared -nostdlib -Wl,--entry=$entry -Wl,--image-base=$base $link_flags \
      -o "$out/$dll.dll" $objects $crt0_objects "$vobj/$dll.def" "$obj/libmusl.a" $libs -lgcc
done
