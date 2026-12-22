#!/usr/bin/env python3
# TheoryCraftOS - a minimal UEFI operating system.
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
"""The one reader of driver unit manifests (<unit folder>/Driver.unit) and of the list of units in the build
(src/Hardware/Driver/Units.list). The kernel build (cmake/driver-units.cmake), the host tests (tests/run_host_tests.sh), the unit
check (scripts/driver-unit-check.sh) and the integrator (scripts/driver-unit-integrate.sh) all go through it, so a manifest means
the same thing everywhere. See docs/Hardware/DriverArchitecture.md for the format.

  driver_units.py show <unit folder>                      what the manifest resolves to
  driver_units.py cmake --arch A --out DIR                DIR/DriverUnits.cmake and DIR/DriverUnitList.cpp for the listed units
  driver_units.py tests                                   the test names of the listed units, one per line
  driver_units.py test-command <Test> [--unit U]          line 1: the sources, line 2: the extra compiler flags
  driver_units.py integrate <unit folder> [--apply]       what the unit adds to the build; --apply lists it in Units.list
  driver_units.py sources <unit folder>                   the unit's sources, one per line
  driver_units.py field <unit folder> name|arch|tests|register|folder
  driver_units.py kernel-flags <build dir>                the compiler and flags of that build's kernel image

Every subcommand takes --units-list FILE to use another list than src/Hardware/Driver/Units.list (the environment variable
TCOS_DRIVER_UNITS_LIST does the same).
"""
import argparse
import zlib
import fcntl
import os
import re
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_LIST = os.environ.get("TCOS_DRIVER_UNITS_LIST") or os.path.join(REPO, "src", "Hardware", "Driver", "Units.list")
MANIFEST = "Driver.unit"
ARCHES = ("x86_64", "aarch64", "riscv64", "loongarch64")
# The shared driver sources a host test can link (@driver). The kernel-only ones (KernelInterruptLines.cpp, AcpiPlatformBus.cpp
# with its AML interpreter) are named in cmake/driver-units.cmake.
DRIVER_HOST_SOURCES = [
    "src/Hardware/Driver/Fdt.cpp",
    "src/Hardware/Driver/FdtPlatformBus.cpp",
    "src/Hardware/Driver/PageTableBuilder.cpp",
    "src/Hardware/Driver/DriverRegistry.cpp",
]
KEYS = ("name", "register", "arch", "needs", "source", "test")
NAME_RE = re.compile(r"^[A-Z][A-Za-z0-9]*$")
TEST_RE = re.compile(r"^[A-Z][A-Za-z0-9]*Test$")
FUNCTION_RE = re.compile(r"^[a-z_][a-z0-9_]*(::[A-Za-z_][A-Za-z0-9_]*)+$")
FLAG_RE = re.compile(r"^-[A-Za-z0-9_=+./,:-]+$")
PATH_RE = re.compile(r"^[A-Za-z0-9_+./-]+$")


class ManifestError(Exception):
    pass


def fail(where, line, text):
    raise ManifestError("%s:%s: %s" % (os.path.relpath(where, REPO), line, text) if line else "%s: %s" % (os.path.relpath(where, REPO), text))


def inside_repo(path):
    """The repo-relative form of a path that must lie inside the repository, or None."""
    real = os.path.realpath(path)
    root = os.path.realpath(REPO)
    if real != root and not real.startswith(root + os.sep):
        return None
    return os.path.relpath(real, root)


class Test:
    def __init__(self, name, tokens, line):
        self.name, self.tokens, self.line = name, tokens, line


class Unit:
    def __init__(self, folder):
        self.folder = folder          # repo relative
        self.manifest = os.path.join(REPO, folder, MANIFEST)
        self.name = None
        self.register = None
        self.arches = []
        self.needs = []               # repo-relative unit folders, as written
        self.sources = []             # repo relative
        self.tests = []


def unit_folder(text, where=None, line=0):
    """A unit folder given on the command line or in a file, as a repo-relative path."""
    path = text if os.path.isabs(text) else os.path.join(REPO, text)
    if not os.path.isabs(text) and not os.path.exists(path) and os.path.exists(os.path.abspath(text)):
        path = os.path.abspath(text)   # (relative to the current directory)
    relative = inside_repo(path)
    if relative is None:
        if where:
            fail(where, line, "'%s' leaves the repository" % text)
        raise ManifestError("'%s' is not inside the repository" % text)
    return relative


_cache = {}


def load(folder):
    if folder in _cache:
        return _cache[folder]
    unit = Unit(folder)
    path = unit.manifest
    if not os.path.isfile(path):
        raise ManifestError("%s: no manifest (%s)" % (folder, MANIFEST))
    with open(path, encoding="utf-8") as f:
        lines = f.read().split("\n")
    seen_tests = set()
    for number, raw in enumerate(lines, 1):
        text = raw.split("#", 1)[0].strip()
        if not text:
            continue
        if ":" not in text:
            fail(path, number, "expected 'key: value'")
        key, value = text.split(":", 1)
        key, value = key.strip(), value.strip()
        if key not in KEYS:
            fail(path, number, "unknown key '%s' (known: %s)" % (key, ", ".join(KEYS)))
        if not value:
            fail(path, number, "'%s' has no value" % key)
        if key == "name":
            if unit.name is not None:
                fail(path, number, "'name' given twice")
            if not NAME_RE.match(value):
                fail(path, number, "the name '%s' is not a PascalCase prefix" % value)
            unit.name = value
        elif key == "register":
            if unit.register is not None:
                fail(path, number, "'register' given twice")
            if not FUNCTION_RE.match(value):
                fail(path, number, "'%s' is not a qualified function name (hardware::unit::register_unit)" % value)
            unit.register = value
        elif key == "arch":
            if unit.arches:
                fail(path, number, "'arch' given twice")
            words = value.split()
            if words == ["all"]:
                words = list(ARCHES)
            for word in words:
                if word not in ARCHES:
                    fail(path, number, "unknown architecture '%s' (known: all %s)" % (word, " ".join(ARCHES)))
                if words.count(word) > 1:
                    fail(path, number, "architecture '%s' named twice" % word)
            unit.arches = words
        elif key == "needs":
            if not PATH_RE.match(value):
                fail(path, number, "bad path '%s'" % value)
            needed = unit_folder(os.path.join(REPO, value), path, number)
            if not os.path.isfile(os.path.join(REPO, needed, MANIFEST)):
                fail(path, number, "the needed unit '%s' has no %s" % (value, MANIFEST))
            if needed == folder or needed in unit.needs:
                fail(path, number, "'%s' is needed twice or is the unit itself" % value)
            unit.needs.append(needed)
        elif key == "source":
            if not PATH_RE.match(value):
                fail(path, number, "bad path '%s'" % value)
            source = inside_repo(os.path.join(REPO, folder, value))
            if source is None or not (source + "/").startswith(folder.rstrip("/") + "/"):
                fail(path, number, "the source '%s' leaves the unit folder" % value)
            if not os.path.isfile(os.path.join(REPO, source)):
                fail(path, number, "the source '%s' does not exist" % value)
            if source in unit.sources:
                fail(path, number, "the source '%s' is listed twice" % value)
            unit.sources.append(source)
        elif key == "test":
            tokens = value.split()
            name = tokens[0]
            if not TEST_RE.match(name):
                fail(path, number, "the test name '%s' must be PascalCase and end in Test" % name)
            if name in seen_tests:
                fail(path, number, "the test '%s' is given twice" % name)
            seen_tests.add(name)
            if len(tokens) < 2:
                fail(path, number, "the test '%s' has no sources" % name)
            for token in tokens[1:]:
                if token in ("@unit", "@needs", "@driver"):
                    continue
                if token.startswith("-"):
                    if not FLAG_RE.match(token):
                        fail(path, number, "bad compiler flag '%s'" % token)
                    continue
                if token.startswith("@"):
                    fail(path, number, "unknown group '%s' (known: @unit @needs @driver)" % token)
                if not PATH_RE.match(token):
                    fail(path, number, "bad path '%s'" % token)
                source = inside_repo(os.path.join(REPO, token))
                if source is None:
                    fail(path, number, "the test source '%s' leaves the repository" % token)
                if not os.path.isfile(os.path.join(REPO, source)):
                    fail(path, number, "the test source '%s' does not exist" % token)
            unit.tests.append(Test(name, tokens[1:], number))
    if unit.name is None:
        fail(path, 0, "no 'name'")
    if not unit.arches:
        fail(path, 0, "no 'arch'")
    if unit.register and not unit.sources:
        fail(path, 0, "a 'register' function but no sources")
    _cache[folder] = unit
    return unit


def needed_units(unit):
    """Every unit the given one needs, directly or not, each once, dependencies first. A cycle is an error."""
    order, state = [], {}

    def visit(folder, trail):
        if state.get(folder) == 2:
            return
        if state.get(folder) == 1:
            raise ManifestError("%s: 'needs' cycle: %s" % (unit.folder, " -> ".join(trail + [folder])))
        state[folder] = 1
        for needed in load(folder).needs:
            visit(needed, trail + [folder])
        state[folder] = 2
        if folder != unit.folder:
            order.append(load(folder))

    visit(unit.folder, [])
    return order


def unique(items):
    seen, out = set(), []
    for item in items:
        if item not in seen:
            seen.add(item)
            out.append(item)
    return out


def test_command(unit, test):
    """(sources, flags) of one test, repo-relative, each source once."""
    sources, flags = [], []
    for token in test.tokens:
        if token == "@unit":
            sources += unit.sources
        elif token == "@needs":
            for needed in needed_units(unit):
                sources += needed.sources
        elif token == "@driver":
            sources += DRIVER_HOST_SOURCES
        elif token.startswith("-"):
            flags.append(token)
        else:
            sources.append(inside_repo(os.path.join(REPO, token)))
    return unique(sources), flags


def read_list(path):
    """The units of a list file, checked as a whole: every manifest loads, names and test names are unique, needs resolve."""
    units = []
    if not os.path.isfile(path):
        raise ManifestError("%s: no such units list" % path)
    with open(path, encoding="utf-8") as f:
        lines = f.read().split("\n")
    for number, raw in enumerate(lines, 1):
        text = raw.split("#", 1)[0].strip()
        if not text:
            continue
        if not PATH_RE.match(text):
            fail(path, number, "bad path '%s'" % text)
        folder = unit_folder(os.path.join(REPO, text), path, number)
        if any(u.folder == folder for u in units):
            fail(path, number, "the unit '%s' is listed twice" % text)
        try:
            units.append(load(folder))
        except ManifestError as error:
            fail(path, number, str(error))
    names, tests, functions = {}, {}, {}
    for unit in units:
        if unit.name in names:
            raise ManifestError("%s: the name '%s' is also the name of %s" % (unit.folder, unit.name, names[unit.name]))
        names[unit.name] = unit.folder
        if unit.register:
            if unit.register in functions:
                raise ManifestError("%s: the register function '%s' is also that of %s" % (unit.folder, unit.register, functions[unit.register]))
            functions[unit.register] = unit.folder
        for test in unit.tests:
            if test.name in tests:
                raise ManifestError("%s: the test '%s' is also a test of %s" % (unit.folder, test.name, tests[test.name]))
            tests[test.name] = unit.folder
        listed = {u.folder for u in units}
        for needed in needed_units(unit):
            if needed.folder not in listed:
                raise ManifestError("%s: needs %s, which is not in the list (list it first)" % (unit.folder, needed.folder))
            missing = [a for a in unit.arches if a not in needed.arches]
            if missing:
                raise ManifestError("%s: is built for %s but the needed unit %s is not" % (unit.folder, " ".join(missing), needed.folder))
    return units


def write_if_changed(path, content):
    try:
        with open(path, encoding="utf-8") as f:
            if f.read() == content:
                return False
    except OSError:
        pass
    temporary = "%s.%d.tmp" % (path, os.getpid())
    with open(temporary, "w", encoding="utf-8") as f:
        f.write(content)
    os.replace(temporary, path)
    return True


def split_function(qualified):
    parts = qualified.split("::")
    return "::".join(parts[:-1]), parts[-1]


def generated_list_source(units, arch):
    out = ["// Generated by scripts/driver_units.py from src/Hardware/Driver/Units.list and the units' manifests (%s). Do not edit." % arch,
           '#include "Hardware/Driver/DriverRegistry.hpp"', ""]
    registered = [u for u in units if arch in u.arches and u.register]
    for unit in registered:
        namespace, function = split_function(unit.register)
        out.append("namespace %s {\nvoid %s(hardware::driver::DriverRegistry& registry);   // %s\n}" % (namespace, function, unit.folder))
    out += ["", "namespace hardware::driver {", "", "void register_all_units(DriverRegistry& registry) {"]
    if not registered:
        out.append("  (void)registry;   // no unit of this architecture is listed")
    for unit in registered:
        out.append("  ::%s(registry);" % unit.register)
    out += ["}", "", "}  // namespace hardware::driver", ""]
    return "\n".join(out)


def command_cmake(args):
    if args.arch not in ARCHES:
        raise ManifestError("unknown architecture '%s'" % args.arch)
    units = read_list(args.units_list)
    sources, manifests = [], [os.path.abspath(args.units_list)]
    for unit in units:
        manifests.append(unit.manifest)
        if args.arch in unit.arches:
            sources += unit.sources
    sources = unique(sources)
    os.makedirs(args.out, exist_ok=True)
    listed = [u.folder for u in units if args.arch in u.arches]
    cmake = ["# Generated by scripts/driver_units.py (%s). Do not edit." % args.arch, "set(TCOS_DRIVER_UNIT_SOURCES"]
    cmake += ["  %s" % os.path.join(REPO, s) for s in sources]
    cmake += [")", "set(TCOS_DRIVER_UNIT_MANIFESTS"] + ["  %s" % m for m in manifests] + [")"]
    cmake += ["set(TCOS_DRIVER_UNIT_FOLDERS"] + ["  %s" % f for f in listed] + [")", ""]
    write_if_changed(os.path.join(args.out, "DriverUnits.cmake"), "\n".join(cmake))
    write_if_changed(os.path.join(args.out, "DriverUnitList.cpp"), generated_list_source(units, args.arch))
    return 0


def command_show(args):
    unit = load(unit_folder(args.unit))
    needed = needed_units(unit)
    print("unit:     %s" % unit.folder)
    print("name:     %s" % unit.name)
    print("register: %s" % (unit.register or "(none)"))
    print("arch:     %s" % " ".join(unit.arches))
    print("needs:    %s" % (" ".join(n.folder for n in needed) or "(none)"))
    print("sources:")
    for source in unit.sources:
        print("  %s" % source)
    for test in unit.tests:
        sources, flags = test_command(unit, test)
        print("test %s:%s" % (test.name, " [%s]" % " ".join(flags) if flags else ""))
        for source in sources:
            print("  %s" % source)
    return 0


def command_sources(args):
    unit = load(unit_folder(args.unit))
    needed_units(unit)
    print("\n".join(unit.sources))
    return 0


def command_field(args):
    unit = load(unit_folder(args.unit))
    needed_units(unit)
    value = {"name": unit.name, "register": unit.register or "", "arch": " ".join(unit.arches),
             "tests": " ".join(t.name for t in unit.tests), "folder": unit.folder}[args.field]
    print(value)
    return 0


def command_tests(args):
    for unit in read_list(args.units_list):
        for test in unit.tests:
            print(test.name)
    return 0


def find_test(name, args):
    units = [load(unit_folder(args.unit))] if args.unit else read_list(args.units_list)
    for unit in units:
        for test in unit.tests:
            if test.name == name:
                return unit, test
    return None, None


def command_test_command(args):
    unit, test = find_test(args.test, args)
    if not unit:
        return 3   # no such test: the caller says so
    sources, flags = test_command(unit, test)
    print(" ".join(sources))
    print(" ".join(flags))
    return 0


def command_integrate(args):
    folder = unit_folder(args.unit)
    unit = load(folder)
    needed = needed_units(unit)
    listed = [u.folder for u in read_list(args.units_list)]
    print("# Unit %s (%s), kernel images: %s" % (unit.name, folder, " ".join(unit.arches)))
    for other in needed:
        print("# needs %s%s" % (other.folder, "" if other.folder in listed else "   (NOT in the list yet: integrate it first)"))
    print("#\n# CMake: sources added to TCOS_DRIVER_UNIT_SOURCES (cmake/driver-units.cmake reads them from the manifest):")
    for source in unit.sources:
        print("  %s" % source)
    if unit.register:
        print("#\n# Registration: the generated DriverUnitList.cpp calls\n  %s(registry);" % unit.register)
    print("#\n# tests/run_host_tests.sh cases (the script takes them from the manifest: nothing to paste):")
    for test in unit.tests:
        sources, flags = test_command(unit, test)
        line = "    %s) build_and_run %s %s ;;" % (test.name, test.name, " ".join(sources + flags))
        print(line)
    if not args.apply:
        print("#\n# Not applied. With --apply this unit is added to %s." % os.path.relpath(args.units_list, REPO))
        return 0
    missing = [o.folder for o in needed if o.folder not in listed]
    if missing:
        raise ManifestError("%s: integrate the units it needs first: %s" % (folder, " ".join(missing)))
    # One integrator at a time: the list is read again under the lock, checked together with the new unit in a copy, then replaced.
    # (The lock file lives with the other build scratch, not beside the list: nothing is left in the source tree.)
    lock_dir = os.path.join(REPO, "build", "hosttmp")
    os.makedirs(lock_dir, exist_ok=True)
    lock_name = "units-list-%08x.lock" % (zlib.crc32(os.path.abspath(args.units_list).encode("utf-8")) & 0xFFFFFFFF)
    with open(os.path.join(lock_dir, lock_name), "w") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        with open(args.units_list, encoding="utf-8") as f:
            content = f.read()
        if folder in [l.split("#", 1)[0].strip().rstrip("/") for l in content.split("\n")]:
            print("#\n# Already in %s: nothing to do." % os.path.relpath(args.units_list, REPO))
            return 0
        updated = content + ("" if content.endswith("\n") or not content else "\n") + folder + "\n"
        trial = "%s.%d.trial" % (args.units_list, os.getpid())
        try:
            with open(trial, "w", encoding="utf-8") as f:
                f.write(updated)
            _cache.clear()
            read_list(trial)   # names, test names and register functions stay unique
            os.replace(trial, args.units_list)
        finally:
            if os.path.exists(trial):
                os.unlink(trial)
    print("#\n# Added to %s. Configure the build again (cmake does it by itself on the next build)." % os.path.relpath(args.units_list, REPO))
    return 0


def command_kernel_flags(args):
    """The compiler and flags the kernel image of a build directory is compiled with: the command of a representative kernel source
    (src/Kernel/Sync.cpp, in every image) from compile_commands.json, without its input and output. One shell-quoted line."""
    import json
    import shlex
    path = os.path.join(args.build_dir, "compile_commands.json")
    try:
        with open(path, encoding="utf-8") as f:
            entries = json.load(f)
    except (OSError, ValueError) as error:
        raise ManifestError("%s: %s" % (path, error))
    wanted = os.path.join(REPO, "src", "Kernel", "Sync.cpp")
    for entry in entries:
        if os.path.realpath(entry.get("file", "")) != os.path.realpath(wanted):
            continue
        words = entry.get("arguments") or shlex.split(entry.get("command", ""))
        out, skip = [], False
        for word in words:
            if skip:
                skip = False
            elif word == "-o":
                skip = True
            elif word == "-c" or os.path.realpath(os.path.join(entry.get("directory", ""), word)) == os.path.realpath(wanted):
                pass
            else:
                out.append(word)
        print(" ".join(shlex.quote(w) for w in out))
        return 0
    raise ManifestError("%s: no command for src/Kernel/Sync.cpp" % path)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)

    def add(name, function):
        p = sub.add_parser(name)
        p.add_argument("--units-list", default=DEFAULT_LIST)
        p.set_defaults(function=function)
        return p

    add("show", command_show).add_argument("unit")
    add("sources", command_sources).add_argument("unit")
    p = add("field", command_field)
    p.add_argument("unit")
    p.add_argument("field", choices=("name", "register", "arch", "tests", "folder"))
    p = add("cmake", command_cmake)
    p.add_argument("--arch", required=True)
    p.add_argument("--out", required=True)
    add("tests", command_tests)
    p = add("test-command", command_test_command)
    p.add_argument("test")
    p.add_argument("--unit")
    add("kernel-flags", command_kernel_flags).add_argument("build_dir")
    p = add("integrate", command_integrate)
    p.add_argument("unit")
    p.add_argument("--apply", action="store_true")
    args = parser.parse_args()
    try:
        return args.function(args)
    except ManifestError as error:
        print("driver_units.py: %s" % error, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
