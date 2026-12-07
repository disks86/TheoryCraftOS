#!/usr/bin/env python3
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
"""kernelbase.dll's .def, made from the exports of the kernel32.dll that was built (src/Windows/kernelbase/kernelbase.c says why).

kernelbase.dll implements a part of the base API itself (its own exports: the functions kernel32.def forwards to kernelbase). Every other function kernel32.dll
exports by name is exported by kernelbase.dll too, as a forwarder to where it is: kernel32.Name, or the library kernel32 forwards it to. So GetProcAddress on
kernelbase.dll finds what it finds on Windows, wherever the function lives here today.

Usage: gen-kernelbase-def.py <kernel32.dll> <out.def>
"""
import struct
import sys

# kernelbase's own exports that are not functions of Windows' interface: by ordinal only (kernel32.dll looks them up by number).
PRIVATE = (("TcosResetConsoleCtrlHandlers", 4000),)


def exports(path):
    """(name, forwarder or None) for each export of the PE file with a name."""
    data = open(path, "rb").read()
    if data[:2] != b"MZ":
        raise SystemExit("%s: not a PE file" % path)
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe:pe + 4] != b"PE\0\0":
        raise SystemExit("%s: not a PE file" % path)
    sections_count = struct.unpack_from("<H", data, pe + 6)[0]
    optional_size = struct.unpack_from("<H", data, pe + 20)[0]
    optional = pe + 24
    magic = struct.unpack_from("<H", data, optional)[0]
    directories = optional + (112 if magic == 0x20B else 96)
    export_rva, export_size = struct.unpack_from("<II", data, directories)
    sections = []
    table = optional + optional_size
    for i in range(sections_count):
        virtual_size, virtual_address, raw_size, raw_pointer = struct.unpack_from("<IIII", data, table + i * 40 + 8)
        sections.append((virtual_address, max(virtual_size, raw_size), raw_pointer))

    def offset(rva):
        for address, size, raw in sections:
            if address <= rva < address + size:
                return raw + rva - address
        raise SystemExit("%s: RVA %#x is in no section" % (path, rva))

    def text(rva):
        at = offset(rva)
        end = data.index(b"\0", at)
        return data[at:end].decode("ascii")

    if not export_rva:
        return []
    directory = offset(export_rva)
    count_functions, count_names, functions, names, ordinals = struct.unpack_from("<IIIII", data, directory + 20)
    result = []
    for i in range(count_names):
        name = text(struct.unpack_from("<I", data, offset(names) + 4 * i)[0])
        index = struct.unpack_from("<H", data, offset(ordinals) + 2 * i)[0]
        if index >= count_functions:
            continue
        rva = struct.unpack_from("<I", data, offset(functions) + 4 * index)[0]
        forwarder = text(rva) if export_rva <= rva < export_rva + export_size else None
        result.append((name, forwarder))
    return result


def main():
    kernel32, out = sys.argv[1:3]
    lines = ["LIBRARY kernelbase.dll", "EXPORTS"]
    for name, ordinal in PRIVATE:
        lines.append("%s @%d NONAME" % (name, ordinal))
    for name, forwarder in sorted(exports(kernel32)):
        if forwarder and forwarder.lower().startswith("kernelbase."):
            continue      # (kernelbase's own: it exports them itself)
        lines.append("%s = %s" % (name, forwarder if forwarder else "kernel32." + name))
    with open(out, "w", encoding="utf-8") as target:
        target.write("\n".join(lines) + "\n")


if __name__ == "__main__":
    main()
