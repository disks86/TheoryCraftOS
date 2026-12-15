#!/usr/bin/env python3
"""Compares the NPU compiler's array configuration with the one AMD's open source compiler makes for the same array.

The host test writes our PDI (TCOS_AIE_KEEP=<folder> build of AieCompilerTest: <folder>/matmul64.pdi). This script describes the same tiles, routes, locks
and descriptors in MLIR, has aiecc (from an mlir-aie release, with the matching llvm-aie) build it, and compares every register but the programs.

  scripts/aie-reference-check.py <matmul64.pdi> --aiecc <mlir_aie>/bin/aiecc --peano <llvm-aie>
"""
import argparse
import pathlib
import struct
import subprocess
import sys
import tempfile


def design():
    out=["module {"," aie.device(npu2) @main {","  %u = arith.constant 1 : i32"]
    for c in range(8):
        out.append(f'''  %s{c} = aie.tile({c}, 0)
      %m{c} = aie.tile({c}, 1)
      %a{c} = aie.tile({c}, 2)
      %b{c} = aie.tile({c}, 3)
      aie.shim_mux(%s{c}) {{
        aie.connect<DMA : 0, North : 3>
        aie.connect<DMA : 1, North : 7>
        aie.connect<North : 2, DMA : 0>
        aie.connect<North : 3, DMA : 1>
      }}
      aie.switchbox(%s{c}) {{
        aie.connect<South : 3, North : 0>
        aie.connect<South : 7, North : 1>
        aie.connect<North : 0, South : 2>
        aie.connect<North : 1, South : 3>
      }}
      aie.switchbox(%m{c}) {{
        aie.connect<South : 0, North : 0>
        aie.connect<South : 1, North : 1>
        aie.connect<North : 0, South : 0>
        aie.connect<North : 1, South : 1>
      }}
      aie.switchbox(%a{c}) {{
        aie.connect<South : 0, DMA : 0>
        aie.connect<DMA : 0, South : 0>
        aie.connect<South : 1, North : 1>
        aie.connect<North : 1, South : 1>
      }}
      aie.switchbox(%b{c}) {{
        aie.connect<South : 1, DMA : 0>
        aie.connect<DMA : 0, South : 1>
      }}''')
        for n in "ab":
            t=f"%{n}{c}"; q=f"{n}{c}"
            for i in range(4):
                out.append(f'  %i{q}_{i} = aie.buffer({t}) {{address = {0x4000+i*4096} : i32, sym_name = "i{q}_{i}"}} : memref<4096xi8>')
                out.append(f'  %o{q}_{i} = aie.buffer({t}) {{address = {0x8000+i*4096} : i32, sym_name = "o{q}_{i}"}} : memref<1024xi32>')
            for i,v in enumerate([4,0,4,0]): out.append(f'  %l{q}_{i} = aie.lock({t}, {i}) {{init = {v} : i32}}')
            out.append(f'  aie.mem({t}) {{\n    %0 = aie.dma_start(S2MM, 0, ^r0, ^n)')
            for i in range(4):
                out.append(f'''  ^r{i}:
        aie.use_lock(%l{q}_0, AcquireGreaterEqual, %u)
        aie.dma_bd(%i{q}_{i} : memref<4096xi8> offset = 0 len = 4096) {{bd_id = {i} : i32}}
        aie.use_lock(%l{q}_1, Release, %u)
        aie.next_bd ^r{(i+1)%4}''')
            out.append('  ^n:\n    %1 = aie.dma_start(MM2S, 0, ^w0, ^e)')
            for i in range(4):
                out.append(f'''  ^w{i}:
        aie.use_lock(%l{q}_3, AcquireGreaterEqual, %u)
        aie.dma_bd(%o{q}_{i} : memref<1024xi32> offset = 0 len = 1024) {{bd_id = {4+i} : i32}}
        aie.use_lock(%l{q}_2, Release, %u)
        aie.next_bd ^w{(i+1)%4}''')
            out.append('  ^e:\n    aie.end\n  }')
            out.append(f'  aie.core({t}) {{\n    aie.end\n  }}')
    out+=[" }","}"]
    return "\n".join(out)


def registers(path):
    data = pathlib.Path(path).read_bytes()
    words = struct.unpack("<%dI" % (len(data) // 4), data)
    found = {}
    at = 0x164 // 4
    end = at + words[(0x150 + 12) // 4]
    while at < end:
        count, operation = words[at] >> 16 & 255, words[at] & 0xFFFF
        at += 1
        if count == 255:
            count = words[at]
            at += 1
        payload = words[at:at + count]
        at += count
        if operation == 0x103:
            found[payload[0]] = payload[1]
        elif operation == 0x102:
            found[payload[0]] = (found.get(payload[0], 0) & ~payload[1]) | (payload[2] & payload[1])
        elif operation == 0x105:
            for i, value in enumerate(payload[2:]):
                found[payload[1] + 4 * i] = value
    return {a: v for a, v in found.items() if not 0x20000 <= (a & 0xFFFFF) < 0x24000}


def main():
    arguments = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    arguments.add_argument("pdi")
    arguments.add_argument("--aiecc", required=True)
    arguments.add_argument("--peano", required=True)
    options = arguments.parse_args()
    with tempfile.TemporaryDirectory() as folder:
        source = pathlib.Path(folder) / "array.mlir"
        source.write_text(design())
        subprocess.run([str(pathlib.Path(options.aiecc).resolve()), "--peano=" + str(pathlib.Path(options.peano).resolve()), "--get-pdi", "--get-cdo", "--get-core-elfs",
                        "--tmpdir=tmp", "--output-dir=out", "array.mlir"], cwd=folder, check=True, stdout=subprocess.DEVNULL)
        theirs = registers(pathlib.Path(folder) / "out" / "main.pdi")
    ours = registers(options.pdi)
    different = [a for a in sorted(set(ours) | set(theirs)) if ours.get(a) != theirs.get(a)]
    for a in different[:40]:
        print("%08x: ours %s, theirs %s" % (a, *("%08x" % m[a] if a in m else "-" for m in (ours, theirs))))
    print("%d registers, %d differ" % (len(ours), len(different)))
    return 1 if different else 0


if __name__ == "__main__":
    sys.exit(main())
