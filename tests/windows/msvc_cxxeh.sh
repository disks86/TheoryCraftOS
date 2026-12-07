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
# msvcrt.dll's C++ exceptions and RTTI as code of the Microsoft C++ ABI uses them (tests/windows/msvc_cxxeh.cpp), for x86-64 and i386.
# Builds the program with clang for x86_64-pc-windows-msvc and i686-pc-windows-msvc, linked by lld-link against msvcrt.dll alone (an import library
# made from the export table scripts/gen-msvcp-def.py makes of src/Windows/msvcr90/msvcrt.spec), and runs both in the OS through scripts/winetest.sh
# as the tests msvcrt_cxxeh64 and msvcrt_cxxeh32. Needs clang, lld-link and llvm-dlltool.
#   tests/windows/msvc_cxxeh.sh            build and run
#   tests/windows/msvc_cxxeh.sh --build    build only (into build/winetests)
set -euo pipefail
cd "$(dirname "$0")/../.."
out=build/winetests
mkdir -p "$out/msvc_cxxeh"
work=$out/msvc_cxxeh
for arch in x86_64 i686; do
  case $arch in
    x86_64) target=x86_64-pc-windows-msvc; machine=i386:x86-64; bits=64 ;;
    i686) target=i686-pc-windows-msvc; machine=i386; bits=32 ;;
  esac
  # (the import library: every export of msvcrt.spec and its additions, a stdcall function of i386 with its decoration "@<bytes of arguments>")
  python3 - "$arch" > "$work/msvcrt_$bits.def" <<'PY'
import re, sys
sys.path.insert(0, "scripts")
gen = __import__("gen-msvcp-def")
arch = sys.argv[1]
sizes = {"int64": 8, "double": 8, "int128": 16}
names = {}
for spec in ("src/Windows/msvcr90/msvcrt.spec", "src/Windows/msvcr90/tcos_exports_msvcrt.spec"):
    for _where, kind, flags, name, _target in gen.read_spec(spec, arch):
        if kind == "stub":
            continue
        args = re.search(re.escape(name) + r"\s*\((.*?)\)", open(spec).read())
        export = name
        if arch == "i686" and kind == "stdcall":
            export += "@%d" % sum(sizes.get(a, 4) for a in (args.group(1).split() if args else []))
        names[name] = ('"%s"' % export if not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_@]*", export) else export) + (" DATA" if kind == "extern" else "")
print("LIBRARY msvcrt.dll\nEXPORTS\n" + "".join("  %s\n" % v for v in names.values()))
PY
  llvm-dlltool -m $machine -k -d "$work/msvcrt_$bits.def" -l "$work/msvcrt_$bits.lib"
  # (-fno-threadsafe-statics, -fno-sized-deallocation: the guarded statics and the sized operator delete of Visual C++ 2015 and later are vcruntime's,
  # not msvcrt's)
  clang++ --target=$target -O1 -fms-extensions -fexceptions -fcxx-exceptions -frtti -fno-threadsafe-statics -fno-sized-deallocation -fno-stack-protector -nostdinc++ \
    -c -o "$work/msvc_cxxeh_$bits.obj" tests/windows/msvc_cxxeh.cpp
  lld-link -nologo -entry:mainCRTStartup -subsystem:console -nodefaultlib -out:"$out/msvcrt_cxxeh$bits.exe" "$work/msvc_cxxeh_$bits.obj" "$work/msvcrt_$bits.lib"
done
[ "${1:-}" = --build ] && exit 0
scripts/winetest.sh msvcrt cxxeh64 cxxeh32
