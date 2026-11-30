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
# Who calls a hot function of a 32-bit program running under QEMU (scripts/qemu-profile.py says where the time goes, not why): whenever a CPU's instruction
# pointer is in [lo, hi) - a loop of the function, where the stack pointer does not move - the words at its stack pointer are read through the monitor, and kept
# if the CPU is still there with the same stack pointer afterwards (the machine is not stopped: stopping it for every sample shows mostly interrupt handling).
# Prints the most frequent values of two stack slots (a return address and an argument, counted in words from the stack pointer) and the chains of words that
# lie in the module's code [module lo, module hi): likely return addresses, nearest caller first.
# Usage: scripts/qemu-callers.py <monitor socket> <seconds> <lo> <hi> <module lo> <module hi> <return slot> <argument slot>      (addresses in hex)
#    or: scripts/qemu-callers.py <monitor socket> <seconds> --kernel <BOOTX64.efi> <debugcon.log> <part of a function's name> ...
# The second form is for the kernel: samples in any function whose name has one of the given parts, 64-bit stack words, and the chains named by the kernel's
# symbols (loaded at the TCOS_IMAGE_BASE the boot prints), each function once.
import collections, re, socket, subprocess, sys, time


def symbols(path, base):
    """Sorted (address, name) of the text symbols of a PE file, rebased to `base`."""
    out = subprocess.run(["nm", "--defined-only", "-C", path], capture_output=True, text=True, check=False).stdout
    head = subprocess.run(["objdump", "-p", path], capture_output=True, text=True, check=False).stdout
    m = re.search(r"^ImageBase\s+([0-9a-fA-F]+)", head, re.M)
    image_base = int(m.group(1), 16) if m else 0
    result = []
    for line in out.splitlines():
        parts = line.split(" ", 2)
        if len(parts) < 3 or parts[1] not in "tTwW":
            continue
        result.append((int(parts[0], 16) - image_base + base, parts[2]))
    result.sort()
    return result


sock_path, seconds = sys.argv[1], float(sys.argv[2])
kernel = len(sys.argv) > 3 and sys.argv[3] == "--kernel"
table, ranges = [], []
if kernel:
    log = open(sys.argv[5], "rb").read().decode(errors="replace")
    m = re.search(r"TCOS_IMAGE_BASE=0x([0-9a-fA-F]+)", log)
    if not m:
        sys.exit("no TCOS_IMAGE_BASE in the log")
    table = symbols(sys.argv[4], int(m.group(1), 16))
    for i, (address, name) in enumerate(table[:-1]):
        if any(part in name for part in sys.argv[6:]):
            ranges.append((address, table[i + 1][0]))
    if not ranges:
        sys.exit("no such function")
    mlo, mhi = table[0][0], table[-1][0] + 0x1000
    ret_slot = arg_slot = 0
else:
    lo, hi, mlo, mhi = (int(x, 16) for x in sys.argv[3:7])
    ranges = [(lo, hi)]
    ret_slot, arg_slot = int(sys.argv[7]), int(sys.argv[8])


def inside(ip):
    return any(a <= ip < b for a, b in ranges)


def name_of(address):
    lo, hi = 0, len(table)
    while lo < hi:
        mid = (lo + hi) // 2
        if table[mid][0] <= address:
            lo = mid + 1
        else:
            hi = mid
    name = table[lo - 1][1] if lo else "?"
    return re.sub(r"\(.*", "", name)      # (without the arguments)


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


def cpus(text):
    # (each CPU's block: its stack pointer is printed before its instruction pointer)
    out = {}
    for block in re.split(r"(?=CPU#\d+)", text):
        n = re.match(r"CPU#(\d+)", block)
        ip = re.search(r"(?:RIP|EIP)=([0-9a-fA-F]+)", block)
        sp = re.search(r"(?:RSP|ESP)=([0-9a-fA-F]+)", block)
        if n and ip and sp:
            out[int(n.group(1))] = (int(ip.group(1), 16), int(sp.group(1), 16))
    return out


command("")
rets, args, chains = collections.Counter(), collections.Counter(), collections.Counter()
hits = total = 0
end = time.time() + seconds
digits = 16 if kernel else 8
while time.time() < end:
    for cpu, (ip, sp) in cpus(command("info registers -a")).items():
        total += 1
        if not inside(ip):
            continue
        command("cpu %d" % cpu)
        dump = command("x /%s 0x%x" % ("240xg" if kernel else "160xw", sp))
        # (not stopped: taken only if the CPU is still in the function with the same stack pointer afterwards - the loop it spins in keeps both)
        again = cpus(command("info registers -a"))
        if cpu not in again or again[cpu][1] != sp or not inside(again[cpu][0]):
            continue
        words = [int(w, 16) for line in dump.splitlines() if ":" in line for w in re.findall(r"0x([0-9a-fA-F]{%d})" % digits, line.split(":", 1)[1])]
        if len(words) <= max(ret_slot, arg_slot):
            continue
        hits += 1
        if kernel:
            names = [name_of(ip)]
            for w in words:
                if mlo <= w < mhi:
                    n = name_of(w)
                    if n not in names:
                        names.append(n)
            chains[tuple(names[:12])] += 1
        else:
            rets[words[ret_slot]] += 1
            args[words[arg_slot]] += 1
            chains[tuple(w for w in words[ret_slot:] if mlo <= w < mhi)[:12]] += 1
print("%d cpu samples, %d in the function" % (total, hits))
if not kernel:
    print("return addresses:")
    for a, c in rets.most_common(8):
        print("  %6d  0x%08x" % (c, a))
    print("arguments:")
    for a, c in args.most_common(12):
        print("  %6d  %u" % (c, a))
print("chains of likely return addresses:")
for ch, c in chains.most_common(14):
    print("  %6d  %s" % (c, " <- ".join(w if kernel else "0x%08x" % w for w in ch)))
