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
import collections, re, socket, sys, time
sock_path, seconds = sys.argv[1], float(sys.argv[2])
lo, hi, mlo, mhi = (int(x, 16) for x in sys.argv[3:7])
ret_slot, arg_slot = int(sys.argv[7]), int(sys.argv[8])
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
command("")
rets, args, chains = collections.Counter(), collections.Counter(), collections.Counter()
hits = total = 0
end = time.time() + seconds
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
while time.time() < end:
    for cpu, (ip, sp) in cpus(command("info registers -a")).items():
        total += 1
        if not (lo <= ip < hi):
            continue
        command("cpu %d" % cpu)
        dump = command("x /160xw 0x%x" % sp)
        # (not stopped: taken only if the CPU is still in the function with the same stack pointer afterwards - the loop it spins in keeps both)
        again = cpus(command("info registers -a"))
        if cpu not in again or again[cpu][1] != sp or not (lo <= again[cpu][0] < hi):
            continue
        words = [int(w, 16) for line in dump.splitlines() if ":" in line for w in re.findall(r"0x([0-9a-fA-F]{8})", line.split(":", 1)[1])]
        if len(words) <= max(ret_slot, arg_slot):
            continue
        hits += 1
        rets[words[ret_slot]] += 1
        args[words[arg_slot]] += 1
        chain = tuple(w for w in words[ret_slot:] if mlo <= w < mhi)[5:16]
        chains[chain] += 1
print("%d cpu samples, %d in the function" % (total, hits))
print("return addresses:")
for a, c in rets.most_common(8): print("  %6d  0x%08x" % (c, a))
print("size arguments:")
for a, c in args.most_common(12): print("  %6d  %u" % (c, a))
print("chains of likely return addresses:")
for ch, c in chains.most_common(10): print("  %6d  %s" % (c, " <- ".join("0x%08x" % w for w in ch)))
