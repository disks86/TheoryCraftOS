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
#
# A sampling profiler for the OS running under QEMU: reads every virtual CPU's instruction pointer through the human monitor
# (-monitor unix:<socket>,server=on,wait=off) `info registers -a` as often as it can for a while, then names the places by the
# kernel's symbols (BOOTX64.efi, loaded at the TCOS_IMAGE_BASE the boot prints) and by the symbols of the user-mode modules the
# kernel's program report lists ("  module <name> at <base>", found in the given folders by name). Idle CPUs (HLT) are counted apart.
# The second line of the report gives the CPUs and how many of them each module keeps busy. QEMU_PROFILE_ROWS=<n> lists that many places (60 otherwise).
# QEMU_PROFILE_FOLDED=<file>: call stacks too. The machine is stopped for each sample, and for every CPU in the kernel 3 KiB of its stack above RSP are read
# and the words that name kernel code taken as the return addresses, QEMU_PROFILE_DEPTH of them (12 otherwise): a scan, not an unwind, so a stale word can
# show as a caller that is none. The file gets one line a stack, outermost first, "a;b;c <count>" (the folded form flame graph tools
# take); user-mode samples are one frame. The guest runs 4 ms between two samples and stands still while one is read, so there are far fewer samples a second
# than without and the guest is somewhat slower meanwhile.
# Usage: scripts/qemu-profile.py <monitor socket> <seconds> <BOOTX64.efi> <debugcon.log> [dll folder...]
import collections
import os
import re
import socket
import subprocess
import sys
import time


def symbols(path, base):
    """Sorted (address, name) of the text symbols of a PE file, rebased to `base` (None: as linked)."""
    try:
        out = subprocess.run(["nm", "--defined-only", "-C", path], capture_output=True, text=True, check=False).stdout
    except OSError:
        return []
    image_base = None
    try:
        head = subprocess.run(["objdump", "-p", path], capture_output=True, text=True, check=False).stdout
        m = re.search(r"^ImageBase\s+([0-9a-fA-F]+)", head, re.M)
        if m:
            image_base = int(m.group(1), 16)
    except OSError:
        pass
    result = []
    for line in out.splitlines():
        parts = line.split(" ", 2)
        if len(parts) < 3 or parts[1] not in "tTwW":
            continue
        address = int(parts[0], 16)
        if base is not None and image_base is not None:
            address = address - image_base + base
        result.append((address, parts[2]))
    result.sort()
    return result


def is_i386(path):
    try:
        return "pei-i386" in subprocess.run(["objdump", "-f", path], capture_output=True, text=True, check=False).stdout
    except OSError:
        return False


def lookup(table, address):
    lo, hi = 0, len(table)
    while lo < hi:
        mid = (lo + hi) // 2
        if table[mid][0] <= address:
            lo = mid + 1
        else:
            hi = mid
    return table[lo - 1][1] if lo else None


def main():
    if len(sys.argv) < 5:
        sys.exit("usage: qemu-profile.py <monitor socket> <seconds> <BOOTX64.efi> <debugcon.log> [dll folder...]")
    sock_path, seconds, kernel_file, log_file = sys.argv[1], float(sys.argv[2]), sys.argv[3], sys.argv[4]
    folders = sys.argv[5:]
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.connect(sock_path)
    s.settimeout(5)

    def command(text):
        s.sendall(text.encode() + b"\n")
        data = b""
        while not data.endswith(b"(qemu) "):
            try:
                chunk = s.recv(65536)
            except socket.timeout:
                break
            if not chunk:
                break
            data += chunk
        return data.decode(errors="replace")

    # (everything the monitor has said so far - its greeting and first prompt - is read away, so that each command below gets its own answer and not the one before)
    s.sendall(b"\n")
    s.settimeout(0.5)
    try:
        while s.recv(65536):
            pass
    except socket.timeout:
        pass
    s.settimeout(5)
    folded = os.environ.get("QEMU_PROFILE_FOLDED")
    depth = int(os.environ.get("QEMU_PROFILE_DEPTH", "12"))
    kernel_text = None
    if folded:
        try:
            early = open(log_file, "rb").read().decode(errors="replace")
            em = re.search(r"TCOS_IMAGE_BASE=0x([0-9a-fA-F]+)", early)
            table = symbols(kernel_file, int(em.group(1), 16) if em else None)
            if table:
                kernel_text = (table[0][0], table[-1][0] + 0x100000)
        except OSError:
            pass
    stacks = collections.Counter()
    kWindowWords = 384   # (3 KiB of stack: a dozen frames of ordinary size)
    kRunSeconds = 0.004

    def words(address, count):
        """`count` 64-bit words of the guest's memory at `address` (fewer when it cannot be read)."""
        text = command(f"x /{count}gx {address:#x}")
        found = []
        # (the lines of the dump only, "<address>: 0x<word> 0x<word>": the monitor echoes the command, address and all, before them)
        for line in re.findall(r"^[0-9a-fA-F]{16}:((?: 0x[0-9a-fA-F]{16})+)\s*$", text, re.M):
            found.extend(int(w, 16) for w in line.split())
        return found

    def in_kernel(address):
        return kernel_text is not None and kernel_text[0] <= address < kernel_text[1]

    samples = collections.Counter()
    idle = 0
    total = 0
    rounds = 0
    end = time.time() + seconds
    while time.time() < end:
        if folded:
            command("stop")
        text = command("info registers -a")
        rounds += 1
        for m in re.finditer(r"(?:RIP|EIP)=([0-9a-fA-F]+)[^\n]*?HLT=(\d)", text):
            total += 1
            if m.group(2) == "1":
                idle += 1
                continue
            samples[int(m.group(1), 16)] += 1
        if folded:
            # (each CPU's block of the answer: its RIP, RSP and RBP)
            for block in re.split(r"\n(?=\S*CPU#\d+)", text):
                rip = re.search(r"RIP=([0-9a-fA-F]{16})[^\n]*?HLT=(\d)", block)
                rsp = re.search(r"RSP=([0-9a-fA-F]{16})", block)
                if not rip or rip.group(2) == "1":
                    continue
                pc = int(rip.group(1), 16)
                chain = [pc]
                if in_kernel(pc) and rsp:
                    # (one read of the stack above RSP: the frames of the chain lie in it, each a saved RBP and the return address after it)
                    # (read as that CPU: the monitor reads memory the way its current CPU addresses it, and one in a 32-bit program cuts the address short)
                    number = re.search(r"CPU#(\d+)", block)
                    if number:
                        command(f"cpu {number.group(1)}")
                    base = int(rsp.group(1), 16)
                    window = words(base, kWindowWords)
                    # (the words of it that name kernel code, nearest first: return addresses, in the order of the calls. The kernel's frames are not a chain to
                    # follow - its compiler points RBP into the middle of a large frame - so this is a scan, and a word a finished call left behind in a part
                    # of a frame that was not written since reads as one more caller: the nearest callers are the ones to trust)
                    chain.extend([w for w in window if in_kernel(w)][:depth])
                stacks[tuple(chain)] += 1
            command("cont")
            time.sleep(kRunSeconds)   # (the guest runs most of the time: a sample taken right after the last would mostly find what waits for QEMU)
    log = open(log_file, "rb").read().decode(errors="replace")
    m = re.search(r"TCOS_IMAGE_BASE=0x([0-9a-fA-F]+)", log)
    kernel = symbols(kernel_file, int(m.group(1), 16) if m else None)
    # (every module of every program the reports list: a 32-bit program's DLLs have the names of the 64-bit ones, at other places)
    modules = {}
    for name, base in set(re.findall(r"^  module (\S+) at 0x([0-9a-fA-F]+)", log, re.M)):
        modules[(name.lower(), int(base, 16))] = int(base, 16)
    tables = []
    for (name, _), base in modules.items():
        # (the file of the module's machine: one loaded below 4 GiB that has an i386 build is that build - the 64-bit one's symbols would be nonsense there)
        found = []
        for folder in folders:
            for candidate in (name, name.replace(".dll", "") + ".dll"):
                path = os.path.join(folder, candidate)
                if os.path.exists(path):
                    found.append(path)
                    break
        want32 = base < (1 << 32)
        chosen = None
        for path in found:
            if is_i386(path) == want32:
                chosen = path
                break
        if chosen:
            tables.append((base, name, symbols(chosen, base)))
    by_name = collections.Counter()
    for address, count in samples.items():
        name = lookup(kernel, address) if kernel and address >= kernel[0][0] and address < kernel[-1][0] + 0x100000 else None
        where = "kernel" if name else None
        if not name:
            best = None
            for base, module, table in tables:
                if address >= base and (best is None or base > best[0]):
                    best = (base, module, table)
            if best:
                sym = lookup(best[2], address)
                name = best[1] + "!" + (sym or hex(address - best[0]))
            elif modules:
                below = [(b, n) for (n, _), b in modules.items() if b <= address]
                name = (max(below)[1] + "+" + hex(address - max(below)[0])) if below else hex(address)
            else:
                name = hex(address)
        by_name[(where or "user") + " " + name] += count
    # QEMU_PROFILE_RAW=<file>: every sampled address with its count and module (module base, file offset by the module's own addresses) - for addr2line
    raw = os.environ.get("QEMU_PROFILE_RAW")
    if raw:
        with open(raw, "w") as f:
            for address, count in samples.most_common():
                best = None
                for base, module, table in tables:
                    if address >= base and (best is None or base > best[0]):
                        best = (base, module, table)
                f.write(f"{address:#x} {count} {best[1] if best else '-'} {hex(address - best[0]) if best else '-'}\n")
    if folded:
        def named(address):
            if kernel and kernel[0][0] <= address < kernel[-1][0] + 0x100000:
                return lookup(kernel, address) or hex(address)
            best = None
            for base, module, table in tables:
                if address >= base and (best is None or base > best[0]):
                    best = (base, module, table)
            return (best[1] + "!" + (lookup(best[2], address) or hex(address - best[0]))) if best else hex(address)
        lines = collections.Counter()
        for chain, count in stacks.items():
            lines[";".join(named(a).replace(";", ",").replace(" ", "") for a in reversed(chain))] += count
        with open(folded, "w") as f:
            for line, count in lines.most_common():
                f.write(f"{line} {count}\n")
    busy = total - idle
    print(f"{total} samples, {idle} idle ({100.0 * idle / max(total, 1):.1f}%), {busy} busy")
    # (how many CPUs' worth of work each module is: one thread that never waits is 1.00)
    by_module = collections.Counter()
    for name, count in by_name.items():
        where, _, rest = name.partition(" ")
        by_module["kernel" if where == "kernel" else rest.split("!")[0].split("+")[0]] += count
    print(f"{total / max(rounds, 1):.0f} CPUs, {busy / max(rounds, 1):.2f} busy; by module: " + ", ".join(f"{m} {c / max(rounds, 1):.2f}" for m, c in by_module.most_common(12)))
    # (QEMU_PROFILE_ROWS=<n>: that many places listed, 60 otherwise)
    for name, count in by_name.most_common(int(os.environ.get("QEMU_PROFILE_ROWS", "60"))):
        print(f"{100.0 * count / max(busy, 1):6.2f}%  {name}")


if __name__ == "__main__":
    main()
