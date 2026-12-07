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
"""The export table of msvcp90.dll / msvcp80.dll (src/Windows/msvcp90) from Wine's .spec file of the library.

  scripts/gen-msvcp-def.py <spec> <x86_64|i686> <dll name> <output .def> [<additions spec>]

Each line of the spec is an export: "@ cdecl|thiscall|stdcall [-arch=...] [-ret64] [-norelay] NAME(args) function", "@ extern [-arch=...] NAME variable".
The ordinals are those Microsoft's linker gives a DLL without a .def of ordinals, which the real msvcp80/msvcp90 are: 1, 2, 3 ... in the byte order of
the names. The additions spec (src/Windows/msvcp90/tcos_exports90.spec, ...) gives the exports Wine has no code for: one for each "@ stub" line of the spec
and for each of its commented-out entries ("# extern", "# stub", ...: the exports of the Windows library that Wine leaves out), in the same syntax. An
addition marked "-windows" is an export of the Windows library that Wine's spec does not even mention (msvcrt.dll's __ExceptionPtr*, say). A stub without
an addition is an error: every export of these libraries is implemented here."""
import re
import sys

LINE = re.compile(r"^@\s+(\w+)\s+((?:-\S+\s+)*)(\S+?)(?:\s*\((.*?)\))?(?:\s+(\S+))?\s*$")


def arch_matches(flags, arch):
    for flag in flags.split():
        if flag.startswith("-arch="):
            arches = flag[6:].split(",")
            wanted = {"x86_64": ("win64", "x86_64"), "i686": ("win32", "i386")}[arch]
            excluded = [a[1:] for a in arches if a.startswith("!")]
            if excluded:      # ("-arch=!i386,!arm64ec": every architecture but those)
                return not any(a in wanted for a in excluded)
            return any(a in wanted for a in arches)
    return True


def read_spec(path, arch, commented_externs=None):
    """The entries of a spec for the architecture: (line number, kind, flags, name, target). The names of its "# extern" lines (Wine's commented-out
    exports) go to commented_externs."""
    entries = []
    for number, line in enumerate(open(path, encoding="utf-8"), 1):
        line = line.strip()
        commented = re.match(r"#\s*(extern|stub|cdecl|stdcall|thiscall|varargs)\s+(.*)$", line)
        if commented and commented_externs is not None:
            m = LINE.match("@ %s %s" % (commented.group(1), re.sub(r"\s+#.*$", "", commented.group(2))))
            if m and arch_matches(m.group(2), arch):
                commented_externs.add(m.group(3))
            continue
        line = re.sub(r"\s+#.*$", "", line)      # (a comment after the entry)
        if not line or line.startswith("#"):
            continue
        m = LINE.match(line)
        if not m:
            sys.exit(f"{path}:{number}: cannot read the line {line!r}")
        kind, flags, name, _args, target = m.groups()
        if arch_matches(flags, arch):
            entries.append((f"{path}:{number}", kind, flags, name, target))
    return entries


def main():
    spec, arch, dll, out = sys.argv[1:5]
    commented_externs = set()
    entries = read_spec(spec, arch, commented_externs)
    additions = {}
    for entry in read_spec(sys.argv[5], arch) if len(sys.argv) > 5 else []:
        if entry[1] == "stub":
            sys.exit(f"{entry[0]}: an addition must not be a stub")
        if entry[3] in additions:
            sys.exit(f"{entry[0]}: {entry[3]} is added twice")
        additions[entry[3]] = entry
    stubs = {name for _where, kind, _flags, name, _target in entries if kind == "stub"}
    for name, entry in additions.items():
        if name not in stubs and name not in commented_externs and "-windows" not in entry[2].split():
            sys.exit(f"{entry[0]}: {name} is neither a stub nor a commented-out entry of {spec} (nor marked -windows)")
        if "-windows" in entry[2].split() and (name in stubs or name in commented_externs or name in {e[3] for e in entries}):
            sys.exit(f"{entry[0]}: {name} is in {spec}: it is not marked -windows")
    entries += [entry for name, entry in additions.items() if name not in stubs]
    exports = {}
    for where, kind, flags, name, target in entries:
        if kind == "stub":
            if name not in additions:
                sys.exit(f"{where}: {name} has no implementation")
            where, kind, flags, name, target = additions[name]
        if kind == "varargs":      # (a cdecl function with a variable argument list)
            kind = "cdecl"
        if kind not in ("cdecl", "thiscall", "stdcall", "extern"):
            sys.exit(f"{where}: unknown kind of export {kind}")
        target = target or name
        if name in exports and exports[name][:2] != (kind, target):
            sys.exit(f"{where}: {name} is exported twice")
        exports[name] = (kind, target, "-private" in flags.split())
    with open(out, "w", encoding="utf-8") as f:
        f.write(f"; generated by scripts/gen-msvcp-def.py from {spec.split('/')[-1]} for {arch}\nLIBRARY {dll}\nEXPORTS\n")
        for ordinal, name in enumerate(sorted(exports, key=lambda n: n.encode()), 1):
            kind, target, private = exports[name]
            quoted = f'"{name}"' if not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", name) else name
            f.write(f"{quoted} = {target} @{ordinal}{' DATA' if kind == 'extern' else ''}{' PRIVATE' if private else ''}\n")


if __name__ == "__main__":
    main()
