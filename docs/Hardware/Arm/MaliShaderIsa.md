# Arm Mali shader instruction sets: Midgard, Bifrost, Valhall

This document describes the machine code that runs on the shader cores of Arm Mali GPUs from Midgard (v4) through the
fifth-generation Valhall cores (v14) and the v15 architecture: how instructions are grouped and encoded, how operands are
named, how the hardware is told about dependencies, which registers the hardware fills before a shader starts, and how
shaders hand data to one another (attributes, varyings, blend shaders). It is written so that a shader compiler back end,
an assembler and a disassembler can be built from it, together with its generated companion files that list every opcode.

The GPU itself (job manager or command stream front end, MMU, descriptors, power) is described in the per-family documents:
[MaliUtgard.md](MaliUtgard.md) (Utgard, whose separate GP/PP instruction sets are in its own files), [MaliMidgard.md](MaliMidgard.md),
[MaliBifrost.md](MaliBifrost.md), [MaliValhallJm.md](MaliValhallJm.md) and [MaliValhallCsf.md](MaliValhallCsf.md). The Arm Ethos-U
NPU is in [EthosU.md](EthosU.md) and has nothing in common with these instruction sets.

## Companion files

| File | Contents |
|---|---|
| [MaliShaderIsa.Midgard.md](MaliShaderIsa.Midgard.md) | Midgard bundle tags, ALU opcodes with the units that may run them, load/store opcodes, texture opcodes |
| [MaliShaderIsa.Bifrost.md](MaliShaderIsa.Bifrost.md) | Every Bifrost (v6, v7) FMA and ADD instruction encoding (445 instructions) |
| [MaliShaderIsa.BifrostEnums.md](MaliShaderIsa.BifrostEnums.md) | Enumerations used by the Bifrost encodings |
| [MaliShaderIsa.BifrostMessages.md](MaliShaderIsa.BifrostMessages.md) | Bifrost message types, staging register use and placement rules per instruction |
| [MaliShaderIsa.Valhall1.md](MaliShaderIsa.Valhall1.md) | Valhall and fifth generation (v9 to v14) encodings, ACMPXCHG to ST_CHECKED |
| [MaliShaderIsa.Valhall2.md](MaliShaderIsa.Valhall2.md) | Valhall and fifth generation (v9 to v14) encodings, ST_CHECKED to ZS_EMIT |
| [MaliShaderIsa.ValhallEnums.md](MaliShaderIsa.ValhallEnums.md) | Enumerations used by the v9 to v14 encodings |
| [MaliShaderIsa.V15.md](MaliShaderIsa.V15.md) | v15 encodings (377 instructions) |
| [MaliShaderIsa.V15Enums.md](MaliShaderIsa.V15Enums.md) | Enumerations used by the v15 encodings |

### Notation used by the generated encoding files

The Bifrost, Valhall and v15 encoding files were generated from Arm's machine-readable instruction descriptions. Each
instruction has a heading with its mnemonic, then:

- **Unit**: where it executes. Bifrost: `fma.32` is the 23-bit FMA half of a tuple, `add.32` the 20-bit ADD half
  (section "Tuples"). Valhall and v15: `fma`, `cvt`, `sfu` (arithmetic units) or `msg` (message unit: memory, texture,
  varying, blend, barrier); every Valhall instruction is 64 bits whatever the unit.
- **Architecture**: the range of architecture versions in which the encoding exists. Bifrost ranges use `major.minor`
  (6.1 to 7.4 covers every Bifrost chip; an instruction from 6.2 does not exist on Mali-G71).
- **Match and mask**: an instruction word `w` decodes to this instruction when `(w & mask) == match`. The mask covers the
  opcode bits and the bits that must be zero. A decoder tries the instructions of the unit in any order; at most one
  matches a valid word.
- **Syntax**: the assembler spelling. Modifiers in braces are optional and take the default named in the field list.
  Operands: `dest` an ordinary destination, `srcN` a source, `sr` the staging register range (read, written or both),
  `#name` an immediate field.
- **Fixed**: fields whose value the opcode fixes, written `name[pos:width]=symbol(value)`.
- **Must be zero**: bit ranges `[pos:width]` that must be zero.
- **Fields**: free fields, `name[pos:width] type`. `pos` is the least significant bit of the field in the instruction
  word, counted from bit 0. The type is `uint`/`int`, an enumeration from the matching `...Enums.md` file (a name ending
  in `_m` or `_t`), or a source-operand type: `regblock_*` (Bifrost 3-bit source selector, section "Source selectors"),
  `SourceEncoding` (Valhall 8-bit source, section "Source operand byte"), `SourceEncoding64` (the same for a 64-bit
  operand). "only a/b" restricts the enumeration to the values listed; "default x" is the value used when the modifier is
  not written; "max n" bounds a numeric field.
- **Computed**: fields derived from the modifiers by an expression. `a[h:l]` is bits h down to l of a, `ones(n)` is
  `(1 << n) - 1`, `popcount` counts set bits, `(x if c; ...; else y)` picks the first true condition, and
  `first of [v if c; ...]` yields the value of the first true condition. "(virtual)" fields exist only in the syntax;
  they are split over real bit fields by the computed expressions (for example a v15 source split into an 8-bit low part
  and a 1-bit high part).
- **States**: named conditions on other fields; a field marked "when S" exists only in state S.

Bit numbering is little-endian everywhere in this document: bit 0 is the least significant bit of the first byte in
memory. Multi-byte words are stored little-endian.

## 1. Scope and identification

| Family | Architecture | Chips (product) | Instruction set |
|---|---|---|---|
| Midgard | v4 | T600 (0x600), T620 (0x620), T720 (0x720) | Midgard VLIW bundles |
| Midgard | v5 | T760 (0x750), T820 (0x820), T830 (0x830), T860 (0x860), T880 (0x880) | Midgard VLIW bundles |
| Bifrost | v6 | G71 (6.0, product 0), G72 (6.2, product 1) | Bifrost clauses |
| Bifrost | v7 | G51 (7.0.0), G31 (7.0.3), G76 (7.2.1), G52 (7.2.2), G52 r1 (7.4.2) | Bifrost clauses |
| Valhall | v9 | G57 (9.0.1, 9.0.3), G68 (9.2.4) | Valhall 64-bit instructions |
| Valhall | v10 | G710 (10.8.2), G610 (10.8.7), G310 (10.12.4, variants 0 to 4) | Valhall, command stream GPUs |
| Valhall | v11 | G715 (11.8.2), G615 (11.8.3) | Valhall |
| 5th Gen | v12 | G720 (12.8.0) | Valhall |
| 5th Gen | v13 | G725, G925 (13.8.0) | Valhall |
| 5th Gen | v14 | Mali G1-Ultra (14.8.0), G1-Premium (14.8.1), G1-Pro (14.8.3) | Valhall |
| Mali G2 | v15 | G2-Ultra (product major 0), G2-Premium (1), G2-Pro (3); architecture minors 8 and 14 exist [L] [F] | v15 encoding (9-bit sources, 128 registers) |

[L]: the v15 product names come from the kernel patch "drm/panthor: Add Mali v15 hardware support" (RFC PATCH
07/18, linux-kernel mailing list, June 2026, not merged into the 7.4-rc7 tree this document was checked against), which
maps (arch major 15, product major 0/1/3) to Mali-G2-Ultra/-Premium/-Pro and declares the firmware file under
`arm/mali/arch15.8/`. Mainline Linux 7.4-rc7 and Mesa's model table stop at v14 (G1). Arm's product announcement for
the G2 series describes up to twice as many registers per warp, which matches the move from 64 to 128 registers per
thread (Arm newsroom, "Arm Mali G2-Ultra NX" blog).

[F]: the linux-firmware tree ships command stream firmware for two v15 architecture minors, `arm/mali/arch15.8/` and
`arm/mali/arch15.14/` (its `WHENCE` file lists both). Mainline panthor builds the firmware directory name from the
GPU_ID architecture major and minor (`panthor_fw.c`), so v15 parts with architecture minor 8 and minor 14 exist. Which
G2 product has which minor is not stated anywhere (Open gaps); the minor does not change the instruction set.

The triple `a.b.c` is architecture major, architecture minor, product major. The instruction set is chosen by
architecture major alone, except where a section names a minor version.

### Decoding the GPU ID

The GPU_ID register (see the per-family documents for its address) identifies the chip:

- **Midgard**: bits 31:16 are the product ID (0x0600, 0x0620, 0x0720, 0x0750, 0x0820, 0x0830, 0x0860, 0x0880). Those eight
  values mean architecture 4 or 5 as in the table. Bits 15:12 are the major revision, bits 11:4 the minor revision, bits
  3:0 the status.
- **Bifrost and later, 32-bit ID**: bits 31:28 architecture major, 27:24 architecture minor, 23:20 architecture revision,
  19:16 product major, 15:12 version major, 11:4 version minor, 3:0 version status.
- **64-bit ID (v15 and later)**: when bits 31:28 of the 32-bit form read 0xF, the ID is 64 bits wide: bits 63:56
  architecture major, 55:48 architecture minor, 47:40 architecture revision, 39:32 product major, 23:16 version major,
  15:8 version minor, 7:0 version status.
- A software product key that sorts after every Midgard ID is `(arch_major << 16) | (arch_minor << 8) | product_major`.
  Revision is written rXpY with X the version major and Y the version minor.

## 2. Sources

Written from Mesa at commit 3a97c266 (27.0.0-devel). All files are under `src/panfrost/`:

- Midgard: `compiler/midgard/midgard.h` (word and field layouts), `disassemble.c`, `midgard_emit.c` (packing),
  `midgard_schedule.c` (bundle formation rules), `midgard_ra.c`, `midgard_compile.c`, `midgard_quirks.h`,
  `midgard_errata_lod.c`, `mir_promote_uniforms.c`, `helpers.h`, `midgard_ops.c` (the opcode tables used for the
  companion file).
- Bifrost: `compiler/bifrost/bifrost.h`, `compiler/bifrost/bifrost/bi_pack.c` (clause packing), `disassemble.c`,
  `bi_layout.c`, `bi_schedule.c`, `bi_scoreboard.c`, `bi_quirks.h`, `bi_opt_message_preload.c`, `ISA.xml` (scheduling
  attributes), `Notes.txt`, `bifrost_compile.c`.
- Valhall: `compiler/bifrost/valhall/valhall.h`, `ISA.xml`, `va_pack.c`, `va_validate.c`, `va_compiler.h`,
  `va_insert_flow.c`, `va_mark_last.c`, `va_merge_flow.c`.
- Arm's machine-readable instruction descriptions shipped with the Rust back end: `compiler/kraid/isa-v6-v7.xml`,
  `isa-v9-v14.xml`, `isa-v15.xml`, and the encoder `kraid/encode_v9.rs`, `decode.rs`, `model.rs`, `ra.rs`.
- ABI and linkage: `compiler/pan_compiler.c`, `pan_nir_collect_varyings.c`, `pan_nir_lower_vs_outputs.c`,
  `pan_nir_lower_fs_inputs.c`, `lib/pan_shader.h`, `model/pan_model.c`, `model/pan_model.h`, and
  `docs/drivers/panfrost/varyings.rst`.

Second pass (closing the open gaps), also in Mesa:

- Kraid, the Rust back end: `compiler/kraid/hw_tests.rs` (tests that run raw instructions on real GPUs and state the
  expected hardware result, including known hardware bugs), `model.rs` (FAU rules per architecture, preload registers,
  register counts), `legalize.rs` (FAU legalisation), `ra.rs` (register ranges per architecture), `encode_v9.rs`.
- Arm's descriptions compared field by field: `kraid/isa-v9-v14.xml` against `kraid/isa-v15.xml` (fixed source values,
  the `dest_width_m` enumeration, NOP and ADR encodings).
- Valhall assembler `compiler/bifrost/valhall/asm.py` and packer `va_pack.c` (destination placeholder).
- Descriptor layouts `genxml/v6.xml`, `v7.xml`, `v9.xml`, `v14.xml`, `v15.xml` (preload bits, register allocation,
  blend shader pointers, shader program descriptor).
- `vulkan/panvk_vX_shader.c`, `panvk_vX_blend.c`, `panvk_vX_physical_device.c`, `lib/pan_props.c`, `lib/pan_shader.h`
  (code alignment, v15 register count and preload use, subgroup size).
- Midgard: `midgard_compile.c` (`embedded_to_inline_constant`), `midgard_emit.c` (extended branch condition),
  `disassemble.c` (8-bit swizzle model). Bifrost: `bifrost/bi_opt_message_preload.c`, `bifrost_compile.c`,
  `bifrost/ISA.xml` (DOORBELL, EUREKA), `ci/` (the boards Mesa's conformance CI runs on).

Outside Mesa and Linux (cited where used):

- [L] The RFC patch "drm/panthor: Add Mali v15 hardware support" (linux-kernel mailing list, June 2026): v15 product
  IDs and names.
- [N] Arm newsroom, "Arm Mali G2-Ultra NX" announcement: registers per warp doubled in the G2 execution engine.
- [F] linux-firmware, `WHENCE` and the `arm/mali/arch15.8`, `arm/mali/arch15.14` directories (names only; the images
  were not examined): the v15 architecture minors that exist. Linux `drivers/gpu/drm/panthor/panthor_fw.c` for the
  directory naming rule.
- Searched without result: Arm's public documents (the "Valhall shader core" overview, document 102203, has no ISA
  detail), the Rockchip vendor kernel's Mali kbase drivers (`rockchip-linux/drivers/gpu/arm/{midgard,bifrost,valhall}`:
  GPU IDs and hardware issue lists up to v13, no shader encoding), and the other reference trees (no Mali shader code).

The Linux tree at 21eda3ea (7.4-rc7) contains no shader-ISA material: the kernel drivers (panfrost for job manager GPUs,
panthor for command stream GPUs) only load buffers and submit jobs that point at shader code. Their interfaces are in the
per-family documents.

Facts are stated in this document's own words; no code or comments were copied. What no source settles is named in
place and listed under Open gaps; behaviour that a source documents but only hardware can confirm is listed under
"Needs a hardware test" at the end of Open gaps.

## 3. Hardware overview

All three instruction sets run on the same kind of shader core: an array of threads executing a program fetched from
GPU memory through the instruction cache, with a register file per thread, a uniform/constant path (the FAU, "fast
access uniforms", on Bifrost and later), arithmetic units, and message-based units for everything that leaves the core
(load/store, varying interpolation, texturing, blending, tile buffer access, barriers).

| Property | Midgard (v4, v5) | Bifrost (v6, v7) | Valhall (v9 to v14) | v15 |
|---|---|---|---|---|
| Issue model | VLIW bundles of up to 5 ALU ops + branch, or 2 load/store ops, or 1 texture op | Clauses of 1 to 8 tuples; each tuple is one FMA and one ADD op | One 64-bit instruction at a time | One 64-bit instruction at a time |
| Threads in lockstep (warp) | 1 (each thread independent, vector ALUs) | 4 (v6), 8 (v7) | 16 | 16 (Mesa's subgroup size for every architecture from v9 on, v15 included; hardware test pending) |
| Registers per thread | 16 work registers r0 to r15 (fewer when uniforms are mapped), 128-bit each | 64 x 32-bit (32 in half-register mode) | 64 x 32-bit (32 in half mode) | 16 to 128 x 32-bit, in steps of 16 |
| Vector width | 128-bit registers, 8/16/32/64-bit lanes | scalar 32-bit lanes, v2i16/v4i8 SIMD within a register | as Bifrost | as Bifrost |
| Constants in code | 128-bit constant quadword per ALU bundle, inline 16-bit immediates | up to 6 x 64-bit embedded constants per clause | 32 small constants in the source field, FAU, constant pool | as Valhall |
| Dependency tracking | hardware, except texture barriers | software: 8 scoreboard slots in the clause header | software: wait flags in each instruction | as Valhall |
| End of program | next tag 1 on the last bundle | flow control `end` in the last clause header | flow `end` on the last instruction | as Valhall |

Midgard is the odd one: a VLIW machine with 128-bit vector registers, where each bundle type is tagged in a 4-bit field
and the next bundle's type is announced in advance. Bifrost and Valhall are scalar SIMT machines whose threads are
grouped into warps; vectors are split into 32-bit registers by the compiler. Bifrost groups instructions into clauses
that run without interruption and leaves operand passing between the paired FMA and ADD units to software. Valhall drops
the clause and tuple machinery: each 64-bit instruction names its own sources and destination and carries its own
wait/flow bits.

## 4. Bus resources

Not applicable: the shader core has no bus resources of its own. Shader programs live in GPU virtual memory mapped by the
GPU MMU and are referenced from shader or renderer state descriptors (per-family documents).

Placement rules that the compiler and driver must keep:

- **Midgard**: the shader address in the renderer state has the first bundle's tag ORed into its low 4 bits, so the code
  must be 16-byte aligned. A program that ends exactly on a 16 MiB boundary faults with INSTR_INVALID_PC; append 16 bytes
  of zeros after the last bundle (the Linux driver additionally keeps shader buffers from crossing 16 MiB boundaries).
- **Bifrost**: the core prefetches 128 bytes past the start of the last clause. Those bytes must be valid clauses or
  zero, so pad the program with zeros so that at least 128 bytes follow the start of the final clause. Keep an empty
  program empty (size 0).
- **Valhall and v15**: append at least 16 zero bytes and round the program up to 128 bytes (Mesa's practice; 128 bytes is
  the preferred alignment for instruction fetch). A program of only zeros is invalid and raises an encoding fault, so an
  empty program must stay empty rather than be padded.
- **Start address alignment** (Bifrost, Valhall, v15). What the descriptors and the ISA fix:
  - every Valhall instruction is 8 bytes and branch offsets count instructions, so an entry point is at least 8-byte
    aligned. The shader program descriptor's `Binary` field is a full 64-bit address with no low bits dropped, so the
    descriptor itself does not impose more;
  - a blend shader's entry point is stored in the blend descriptor as a 28-bit field holding address bits 31:4, so blend
    shaders must be 16-byte aligned and must lie in the same 4 GiB region as the fragment shaders that call them (the
    descriptor has no room for the high 32 bits);
  - the Bifrost blend return address is stored as address bits 31:3 (29 bits), so the return point in the fragment
    shader is 8-byte aligned and also in the same 4 GiB region;
  - Valhall programs that use the constant pool (section 9.8) reach it as PC plus a 32-bit offset, so a program must not
    cross a 4 GiB boundary (the Vulkan driver checks this).

  Mesa places every program at 128-byte alignment. Whether the instruction fetch unit needs more than the 8 (16 for
  blend shaders) bytes above is not stated by any source; align to 128 bytes, which is what every tested driver does
  (Needs a hardware test, section 19).
- **Bit 63 of an address** (Valhall): an address with bit 63 set is treated as out of bounds; loads return zero and
  stores are dropped. Compilers use this for robust buffer access.

## 5. Register reference

The "registers" here are the shader-visible register files, not MMIO.

### 5.1 Midgard registers

Each register is 128 bits wide and holds 16 x 8-bit, 8 x 16-bit, 4 x 32-bit or 2 x 64-bit lanes, selected per
instruction by `reg_mode`.

| Register | Use |
|---|---|
| r0 to r15 | Work registers. A shader uses as many as the renderer state's work register count says |
| r16 to r23 | Work registers, or uniforms mapped downward from r23 (uniform u lives in r23 - u) |
| r24 | Pipeline register 0 (VMUL/SADD result passed to the second stage); also the "unused source" encoding |
| r25 | Pipeline register 1 |
| r26, r27 | As an ALU destination: the load/store argument registers AL0/AL1 read by the next load/store bundle. As an ALU source, r26 reads the bundle's embedded constants (section 7.2) |
| r28, r29 | Texture registers: written by ALU code as texture inputs, written by texture operations as results |
| r30 | (unused in Mesa) |
| r31 | Condition register for branches and `csel`; reads as PC/SP in some contexts |

Register mapping of uniforms: when a shader pushes n vec4 uniforms (n at most 16, registers r23 down to r8), uniform u
(the u-th pushed vec4) is register `r(23 - u)`, so the uniforms occupy r23 down to r(24 - n). When n is 8 or more, the
work registers shrink to `24 - n`. The renderer state's uniform count gives n (push words / 4). Mesa pushes either 8
vec4 (when the shader needs all 16 work registers) or 16 vec4 (when 8 work registers suffice).

Thread count limits: a shader with more than 4 work registers runs at most 128 threads per core, more than 8 at most 64
threads. A compute kernel whose whole workgroup must be resident at once (barriers, shared memory) and has more than 64
invocations must therefore stay within 8 work registers. Blend shaders may use at most 8 registers and may clobber r0
to r3.

### 5.2 Bifrost and Valhall registers

64 general registers r0 to r63, each 32 bits. Two 32-bit registers form a 64-bit pair (even register first); vectors of
16-bit or 8-bit values pack 2 or 4 lanes into one register.

- **Register allocation modes** (renderer/shader state): a shader either uses all 64 registers or only 32. In 32-register
  mode it may use r0 to r15 and r48 to r63; r16 to r47 are not available. More threads fit in the core in 32-register
  mode (twice as many). v7 and later select "32 per thread" or "64 per thread" in the shader descriptor; a shader that
  touches any of r16 to r47 must declare 64. v6 has no such field: the v6 renderer state's properties word defines no
  bits 12 to 15 (on v7 they are the primary and secondary shader register allocation), so a v6 driver cannot ask for the
  32-register mode and every v6 shader runs with 64 registers. Blend shaders are limited to r0 to r15.
- **Register granularity on v15**: the register count is a multiple of 16 from 16 to 128 and the 32-register hole of
  v9 to v14 is gone (r0 up to the count are usable). The number of resident threads per core is the core's register
  file size divided by the rounded register count, then rounded down to the GPU's "active thread granularity" (a new
  value the v15 kernel interface reports), and at most the core's maximum thread count; before v15 no rounding applies.
- **Preloaded registers** live at the top (section 11.1) and are why the r48 to r63 range survives in 32-register mode.
- **Temporaries** (Bifrost only): T is the result of the FMA half of the current tuple read by the ADD half; T0 and T1 are
  the FMA and ADD results of the previous tuple in the same clause. They are not registers and do not survive the clause.
- **v15**: 128 registers r0 to r127. The shader declares how many it uses, from 16 to 128 in steps of 16. Destinations
  carry an 8-bit register index (up to 127) and sources a 9-bit encoding (section 9.6).

### 5.3 Uniforms and constants (FAU)

Bifrost and Valhall read uniforms through the FAU, a per-draw table of up to 64 x 64-bit words pushed by the descriptor
(Mesa limits push constants to 128 x 32-bit words). Each instruction (Valhall) or tuple (Bifrost) may read a limited
amount of FAU data (sections 8.5 and 9.5). Special FAU values (lane ID, warp ID, core ID, TLS/WLS base, blend
descriptors, program counter) are read through the same source fields.

## 6. Access patterns

How each instruction set expresses operands, summarised; the detailed encodings follow in sections 7 to 9.

- **Midgard** ALU operands are registers or a 16-bit inline immediate (second source only) or components of the bundle's
  128-bit constant quadword (named as register 26 in the src1_reg or src2_reg field; the source swizzle then picks
  constant components). Load/store and texture words name registers through small selectors.
- **Bifrost**: a tuple's register block reads up to 3 registers (ports 0, 1, 2) and one 64-bit FAU or embedded-constant
  value; each instruction source is a 3-bit selector among the ports, the FAU halves and the temporaries. Destinations
  are not in the instruction at all: the next tuple's register block writes the results (section 8.3).
- **Valhall**: each source is an 8-bit field naming a register (with a last-use bit), a uniform, a special FAU value or
  one of 32 small constants. The destination is an 8-bit field in the instruction.

## 7. Midgard instruction set

### 7.1 Bundles and tags

A Midgard program is a sequence of bundles. Each bundle is 1 to 4 quadwords (16 to 64 bytes) and starts with a byte
holding two 4-bit tags: bits 3:0 the tag (type and size) of this bundle, bits 7:4 the tag of the next bundle. The
prefetcher uses the next tag; it must be correct.

| Tag | Bundle | Quadwords |
|---|---|---|
| 0 | invalid | - |
| 1 | break: only as a next tag, meaning the program ends after this bundle | 0 |
| 2 | texture, also used for vertex texture fetch (tex/vtx) | 1 |
| 3 | texture | 1 |
| 4 | texture with barrier | 1 |
| 5 | load/store | 1 |
| 6, 7 | unknown | 1 |
| 8, 9, 10, 11 | ALU, 4/8/12/16 bytes of 32-bit words: 1, 2, 3, 4 quadwords | 1 to 4 |
| 12, 13, 14, 15 | ALU as 8 to 11, with fragment writeout (or a tile buffer wait) | 1 to 4 |

- The last bundle of a program has next tag 1.
- The shader pointer in the renderer state carries the tag of the first bundle in its low 4 bits.
- Branch instructions carry the tag of the target bundle; it must match.
- The writeout tags 12 to 15 are used for the bundle that contains a writeout branch or a tile-buffer wait, except on
  chips with the NO_UPPER_ALU quirk (T600, T620, T720, T760), which use the plain tags 8 to 11 (section 16).
- See [MaliShaderIsa.Midgard.md](MaliShaderIsa.Midgard.md) for the tag table and all opcodes.

### 7.2 ALU bundle layout

ALU bundles contain up to five ALU operations, one per unit, plus an optional branch. The units execute in two pipeline
stages:

| Stage | Units | Results passed through |
|---|---|---|
| 1 | VMUL (vector multiply), SADD (scalar add) | r24 (pipeline register 0), r25 |
| 2 | VADD (vector add), SMUL (scalar multiply), VLUT (vector lookup/transcendental) | registers |
| branch | compact or extended branch | - |

Only scalar operations can go on SADD/SMUL; vector operations go on VMUL, VADD, VLUT (the companion lists which
opcodes each unit accepts). Stage 2 may read stage 1 results in the same bundle through r24/r25 without a register file
round trip. Conditions for branches and `csel` must be written into r31 within the same bundle that consumes them:
`csel` runs in stage 2 and reads its condition from stage 1 (VMUL for the vector `csel_v` forms, SADD for scalar
`csel`), and a branch reads it from stage 2 (SMUL; or VADD for the all/any vector compares). A scalar condition is
written to r31.w (write mask w only) and read as component w. Only one condition-consuming operation fits per bundle.

Layout, from the start of the bundle:

1. **Control word** (32 bits): bits 3:0 tag, bits 7:4 next tag, then one enable bit per unit:

   | Bit | Unit present |
   |---|---|
   | 17 | VMUL |
   | 19 | SADD |
   | 21 | VADD |
   | 23 | SMUL |
   | 25 | VLUT |
   | 26 | compact branch (16-bit body) |
   | 27 | extended branch (48-bit body) |
   | 16, 18, 20, 22, 24 | meaning unknown; always zero in compiled code, and Mesa's disassembler reports a set bit as unknown. Write zero (Open gaps) |
   | 8 to 15, 28 to 31 | zero |

2. **Register words**: one 16-bit register word per enabled ALU unit (not for branches), in unit order VMUL, SADD,
   VADD, SMUL, VLUT.
3. **Bodies**, in the same unit order followed by the branch: vector bodies 48 bits, scalar bodies 32 bits, compact
   branch 16 bits, extended branch 48 bits.
4. **Padding** with zero bits up to a quadword boundary.
5. **Constants**: optionally one 16-byte quadword of embedded constants (4 x 32 bits, or 8 x 16 bits), shared by all
   operations in the bundle.

The tag's size field counts the quadwords of items 1 to 5 together. The decoder knows constants are present when the
bundle is longer than `ceil(n / 8)` quadwords, where n is the number of 16-bit halfwords of items 1 to 3 (2 for the
control word, plus 1 per register word, plus 3 per vector body, 2 per scalar body, 1 per compact branch, 3 per
extended branch).

Register word (16 bits):

| Bits | Field |
|---|---|
| 4:0 | src1_reg: register of source 1 |
| 9:5 | src2_reg: register of source 2, or the top 5 bits of an inline immediate |
| 14:10 | out_reg: destination register (24 or 25 writes the pipeline register) |
| 15 | src2_imm: source 2 is a 16-bit inline immediate |

### 7.3 Vector ALU body (48 bits)

| Bits | Field |
|---|---|
| 7:0 | op (companion, "ALU opcodes") |
| 9:8 | reg_mode: 0 8-bit lanes, 1 16-bit, 2 32-bit, 3 64-bit |
| 22:10 | src1 (13-bit vector source) |
| 35:23 | src2 (13-bit vector source, or immediate bits) |
| 37:36 | shrink_mode: 0 write the lower half of the destination, 1 the upper half, 2 no shrink |
| 39:38 | outmod (output modifier) |
| 47:40 | mask: write mask, one bit per 16 bits of the 128-bit destination |

Vector source (13 bits):

| Bits | Field |
|---|---|
| 1:0 | mod: float: bit 0 abs, bit 1 negate; integer: 0 sign-extend, 1 zero-extend, 2 replicate, 3 left shift |
| 4:2 | expand_mode |
| 12:5 | swizzle: four 2-bit lane selectors, lane 0 in bits 1:0 |

expand_mode values: 0 passthrough, 1 replicate low half, 2 replicate high half, 3 swap halves, 4 expand (widen) the low
half, 5 expand the high half, 6 expand low and swap, 7 expand high and swap.

How the swizzle and expand mode work together:

- **32-bit mode**: the four selectors pick the 32-bit lanes x, y, z, w directly.
- **16-bit mode** (8 lanes): the four selectors pick among 4 lanes of one half; `rep_low` takes them from lanes 0 to 3,
  `rep_high` from lanes 4 to 7, and the same selection serves both halves of the result. A destination in the upper half
  uses the selectors of lanes 4 to 7.
- **Widening**: a 32-bit operation reading 16-bit data uses `expand_low` (source lanes 0 to 3) or `expand_high` (4 to 7);
  a 16-bit operation reading 8-bit data likewise.
- **64-bit mode**: each 64-bit lane uses two selectors that must name a pair, (x, y) for 64-bit lane 0 or (z, w) for lane
  1. A 64-bit operation reading 32-bit data uses `expand_low` for lanes x, y or `expand_high` for z, w.
- **8-bit mode** (16 lanes): Mesa's compiler never emits it (it computes 8-bit values in 16-bit mode), so the only
  description is the disassembler's model: each 2-bit selector picks a pair of adjacent bytes (selector value c names
  lanes 2c and 2c + 1) within one 8-lane half, the four selectors fill one half of the result, and the expand mode
  chooses which source half each result half reads: passthrough low result half from source lanes 0 to 7 and high half
  from 8 to 15; `rep_low` both from 0 to 7; `rep_high` both from 8 to 15; `swap` low from 8 to 15 and high from 0 to 7.
  The widening modes (`expand_*`) would mean reading 4-bit source data, which no lane size provides; the disassembler
  gives them no separate meaning in 8-bit mode, so do not use them there. An encoder should stay in 16-bit mode as Mesa
  does (Needs a hardware test, section 19).

Output modifiers: float operations: 0 none, 1 clamp to [0, +inf), 2 clamp to [-1, 1], 3 clamp to [0, 1] (saturate).
Integer operations: 0 signed saturate, 1 unsigned saturate, 2 keep the low half (wrap), 3 keep the high half.

Write mask: one bit per 16 bits. A 32-bit lane is enabled with 2 bits, a 64-bit lane with 4 bits; for 8-bit lanes the
mask bit covers two lanes. `shrink_mode` lets a 16-bit result be written to one half of the register: then the mask
names lanes of that half.

Inline immediate (when src2_imm is set): the 16-bit immediate is spread over `src2_reg` and the src2 field. With
`f = src2 >> 2` (the 11 bits above the modifier), the immediate is `(src2_reg << 11) | ((f & 7) << 8) | (f >> 3)`. To encode
an immediate `imm`: `src2_reg = imm >> 11`, `src2 = (((imm >> 8) & 7) | ((imm & 0xFF) << 3)) << 2`. The immediate is
16 bits; float operations read it as binary16 (widened as the operation requires), integer operations as a 16-bit
integer sign-extended to the lane width. Mesa only inlines a constant in 16-bit and 32-bit modes: in 32-bit integer
operations only when the 32-bit value equals the sign extension of its low 16 bits, in 32-bit float operations only when
the value converts to binary16 and back exactly, and only when every lane the write mask enables reads the same value
(the immediate is a scalar replicated to all lanes). For 8-bit and 64-bit operations use the bundle's embedded constants:
no driver emits an inline immediate there, and how the hardware would extend it is unknown (Needs a hardware test).

### 7.4 Scalar ALU body (32 bits)

| Bits | Field |
|---|---|
| 7:0 | op |
| 13:8 | src1 (6-bit scalar source) |
| 24:14 | src2 (11-bit: a scalar source in bits 5:0, or immediate bits) |
| 25 | reserved, zero |
| 27:26 | outmod |
| 28 | output_full: 1 for a 32-bit result, 0 for 16-bit |
| 31:29 | output_component |

Scalar source (6 bits): bits 1:0 mod (as vector), bit 2 full (32-bit operand), bits 5:3 component. The component counts
16-bit halves; for a full (32-bit) source the component number is doubled (component c of a 32-bit register is encoded
as 2c). The same applies to `output_component`.

Scalar inline immediate: with `f` the 11-bit src2 field and `r` = src2_reg, the 16-bit immediate is
`(r << 11) | ((f & 3) << 9) | ((f & 4) << 6) | ((f & 0x38) << 2) | (f >> 6)`. Encode by inverting each bit group.

### 7.5 Branches

Branch opcodes (3 bits): 1 unconditional, 2 conditional, 4 discard, 6 tilebuffer pending (wait), 7 writeout.
Conditions (2 bits): 0 write0 (used with writeout), 1 false (branch if r31 is false), 2 true, 3 always.
Call modes (2 bits): 1 default (jump), 2 call, 3 return.

| Form | Layout (low bit first) |
|---|---|
| Compact unconditional (16 bits) | op 3, dest_tag 4, call_mode 2, offset 7 (signed) |
| Compact conditional (16 bits) | op 3, dest_tag 4, offset 7 (signed), cond 2 |
| Extended (48 bits) | op 3, dest_tag 4, call_mode 2, offset 23 (signed), cond 16 |

- Offsets count quadwords from the start of the next bundle.
- dest_tag is the tag of the target bundle.
- The 2-bit condition is itself a truth table of one input bit (the condition in r31): bit 0 of the value is the
  result when the condition is false, bit 1 when it is true, so 0 never branches (the writeout encoding), 1 branches on
  false, 2 on true, 3 always. The extended form's 16-bit `cond` is the same idea with four input bits taken from r31
  (two from r31.w and two from r31.x): bit i of `cond` is the branch decision for input combination i. The ordinary
  scalar condition (the one Mesa writes to r31.w) is input bit 0, so a branch on that single condition writes its 2-bit
  value 8 times (`cond = v * 0x5555`); this is the only form any driver emits. Which r31 bits are inputs 1 to 3 is not
  known (Open gaps).
- Unconditional extended branches are unreliable on some chips; emit a conditional extended branch with condition
  "always" instead.
- **Discard**: op 4 with offset 2 and dest_tag 0 (fixed values).
- **Tile buffer wait**: op 6 branching to itself (offset -1, dest_tag = own tag).
- **Writeout** (fragment shaders): op 7, in a bundle with a writeout tag (12 to 15) except on NO_UPPER_ALU chips. The
  writeout branch must be repeated until it succeeds: the program loops on the writeout bundle. The value to write must
  be fully computed in the same bundle (no outstanding dependencies). See section 11.2 for the registers it reads.

### 7.6 Load/store bundles

A load/store bundle is one quadword: bits 3:0 tag 5, bits 7:4 next tag, then two 60-bit load/store words (bits 67:8 and
127:68). An unused word is the no-op value 3 (opcode 3).

Load/store word (60 bits):

| Bits | Field |
|---|---|
| 7:0 | op (companion, "Load/store opcodes") |
| 12:8 | reg: data register (destination of loads, source of stores) |
| 16:13 | mask: component write mask |
| 24:17 | swizzle: four 2-bit selectors |
| 26:25 | arg_comp: component of the address/argument register |
| 29:27 | arg_reg: argument register selector |
| 30 | bitsize_toggle |
| 32:31 | index_format: 1 u64, 2 u32, 3 s32 |
| 34:33 | index_comp |
| 37:35 | index_reg |
| 41:38 | index_shift |
| 59:42 | signed_offset (18 bits) |

Argument/index register selectors (3 bits): 0 r26 (AL0), 1 r27 (AL1), 2 PC/SP, 3 local storage pointer (x, y thread
local storage; z, w workgroup local storage), 4 local thread ID, 5 group ID, 6 global thread ID, 7 zero.

The address is the argument register value plus the shifted index plus the offset; how `signed_offset` is used depends
on the operation class:

- **UBO loads** (LD_UBO_*): the byte offset shifted left by 2 is stored in signed_offset; bit 0 set means "the UBO index
  is an immediate". An immediate UBO index (8 bits) is split as: bits 1:0 in arg_comp, bits 4:2 in arg_reg, bit 5 in
  bitsize_toggle, bits 7:6 in index_format. With bit 0 clear the UBO index is read from register arg_reg (component
  arg_comp). An indirect offset is added from index_reg/index_comp shifted left by index_shift.
- **Attribute, image and special loads**: the index or offset (LD_SPECIAL: the selector) is stored shifted left by 9.
- **Vertex offset**: for attribute ops with bitsize_toggle set (explicit indexing), a signed 9-bit vertex offset is in the
  low 9 bits; the vertex index comes from arg_reg/arg_comp.
- **Memory (global, shared, scratch)**: the signed byte offset as is. The address is
  `base + (index << index_shift) + offset`, where the index register is extended as index_format says (1 u64, 2 u32 zero
  extended, 3 s32 sign extended) and the base is either a register (arg_reg/arg_comp; bitsize_toggle 1 for a 64-bit
  base, 0 for 32-bit) or, with no base register, one of these fixed bases selected with bitsize_toggle = 1: global
  memory arg_reg 7 (zero) component x; shared memory arg_reg 3 component z (workgroup local storage pointer); scratch
  arg_reg 2 component z (stack pointer). An unused index uses index_reg 7.
- **bitsize_toggle** in other classes: 32-bit data for LD_CUBEMAP_COORDS and the perspective-divide ops; explicit
  indexing for LD_ATTR; 64-bit coordinates for LD_IMAGE.
- **Compute IDs**: an LDST_MOV (opcode 0x10) with arg_reg 4, 5 or 6 copies the local thread ID, workgroup ID or global
  thread ID (x, y, z) into the data register.
- **Tile buffer loads** (v5, LD_TILEBUFFER_*): the render target index goes in index_comp (bits 1:0) and index_reg
  (higher bits); an immediate sample index goes in arg_comp (bits 1:0) and arg_reg (higher bits), or, with
  signed_offset bit 0 set, the sample index comes from a register. On v4 use LD_SPECIAL instead (section 11.2).
- **LD_SPECIAL selectors used by Mesa** (index_reg 7, selector in signed_offset bits 17:9): 1 tile buffer colour,
  converted (LD_SPECIAL_32F/16F); 16 tile buffer raw data (LD_SPECIAL_32U); 96 input sample mask
  (gl_SampleMaskIn); 97 sample ID. No source names any other selector (Open gaps); do not use others.
- **PACK/UNPACK_COLOUR**: the format specifier is `(signed_offset << 4) | index_shift` (22 bits). No driver emits these
  opcodes and no source decodes the specifier (Open gaps); convert colours with ALU code instead.
- **Varying loads**: the low 9 bits are interpolation parameters: bits 2:0 modifier (0 none, 1 to 3 perspective divide by
  y, z, w, 4 cube map), bit 3 flat, bit 4 perspective correction, bit 5 centroid, bit 6 sample, bit 7 zero; then
  4 bits direct sample position x and 4 bits y.
- **Attribute and varying ops**: index_format bit 0 selects automatic 32-bit conversion, bit 1 selects the secondary
  descriptor table. Varyings use the secondary table.
- **Atomics**: swizzle bits 1:0 give the component of the source value, bit 2 selects r26 or r27. Compare-and-swap
  takes the compare value in index_reg.

Store masks count bytes: one bit per byte for 32-bit stores, per 2 bytes for 64-bit, per 4 bytes for 128-bit.

At most two load/store operations per bundle, and the pair together may use at most 2 x 128 bits of pipeline registers
(r26/r27) for their sources (Mesa counts the vector source as up to 16 bytes and every further source as 4 bytes).

### 7.7 Texture bundles

A texture bundle is one quadword with tag 2, 3 or 4:

| Bits | Field |
|---|---|
| 3:0 | tag |
| 7:4 | next tag |
| 11:8 | op: 1 normal sample, 2 gradient, 4 fetch (texelFetch), 9 gradient from derivatives, 10 mov, 11 barrier, 12 gradient from coordinates, 13 derivative |
| 15:12 | mode: 1 normal, 5 shadow compare, 6 gather with compare, 8 to 11 gather component x, y, z, w; for op 13: 0 dFdx, 1 dFdy |
| 17:16 | exec: 1 skip, 2 kill, 3 none (helper thread behaviour) |
| 19:18 | format: 0 cube, 1 1D, 2 2D, 3 3D |
| 20 | sampler_register: sampler index comes from a register |
| 21 | texture_register: texture index comes from a register |
| 22 | lod_register: LOD/bias comes from a register |
| 23 | offset_register: texel offset comes from a register |
| 24 | in_reg_full |
| 25 | in_reg_select: r28 or r29 for coordinates |
| 26 | in_reg_upper |
| 34:27 | in_reg_swizzle |
| 36:35 | unknown |
| 37 | out_full |
| 39:38 | sampler_type: 1 float, 2 unsigned, 3 signed |
| 40 | out_reg_select: r28 or r29 for the result |
| 41 | out_upper |
| 45:42 | mask |
| 47:46 | outmod |
| 55:48 | swizzle of the result |
| 59:56 | out_of_order: number of following ALU/load-store bundles that may execute before the result arrives (0 to 15, v5) |
| 67:60 | unknown |
| 79:68 | offset: with offset_register clear, immediate texel offsets x (71:68), y (75:72), z (79:76), signed 4 bits each; with offset_register set, bit 68 full, 69 select, 70 upper, 78:71 swizzle, 79 zero |
| 87:80 | bias: immediate mode: fractional part of the bias or LOD x 256 (texel fetch: the LOD itself); register mode (lod_register): a register selector as below |
| 95:88 | bias_int: signed integer part of the bias or LOD (zero in register mode) |
| 111:96 | sampler_handle: immediate sampler index, or (sampler_register set) a register selector in bits 103:96 with 111:104 zero |
| 127:112 | texture_handle: immediate texture index, or (texture_register set) a register selector in bits 119:112 with 127:120 zero |

Immediate texel offsets cover -8 to 7 for texel fetches; for filtered sampling the top bit of each offset must be zero
(0 to 7), and other offsets need the register form.

Register selector for LOD, offset and index registers (8 bits): bit 0 full, bit 1 select (r28/r29), bit 2 upper, bits
4:3 component, bits 7:5 zero.

The texture barrier word (op 11, tag 4) waits for outstanding texture operations: bits 13:8 op (6 bits, value 11), bits
15:14 zero, bit 16 "cont" = 1, bit 17 "last" = 1, bits 55:18 zero, bits 59:56 out_of_order, bits 127:60 zero. Normal sampling of mipmapped textures with implicit derivatives
must use a barrier (tag 4) when helper threads must stay alive.

On T720 and T820/T830 (INTERPIPE_REG_ALIASING) texture coordinates come from the load/store registers r26/r27 and
results go to r0/r1 instead of r28/r29.

Texture operations need a sampler bound; texelFetch (op 4) requires a sampler at index 0 even though it does not filter.

## 8. Bifrost instruction set

### 8.1 Clauses

A Bifrost program is a sequence of clauses. A clause is 1 to 8 tuples plus up to 6 embedded 64-bit constants, encoded in
1 to 13 quadwords (128-bit words). It begins with a 45-bit header and runs from start to end without the warp being
switched out, except at message instructions. Each tuple is one FMA-unit and one ADD-unit instruction issued together.

### 8.2 Clause header (45 bits)

| Bits | Field |
|---|---|
| 4:0 | zero |
| 6:5 | flush_to_zero: 0 disable, 1 DX11 rules, 2 always, 3 abrupt |
| 7 | suppress_inf |
| 8 | suppress_nan |
| 10:9 | float_exceptions: 0 enabled, 1 disabled, 2 precise division, 3 precise square root |
| 13:11 | flow_control (below) |
| 14 | zero |
| 15 | terminate_discarded_threads |
| 16 | next_clause_prefetch |
| 17 | staging_barrier |
| 23:18 | staging_register: first register of the clause's staging range |
| 31:24 | dependency_wait: bit mask of scoreboard slots to wait for before the next clause |
| 34:32 | dependency_slot: scoreboard slot this clause's message signals |
| 39:35 | message_type of this clause |
| 44:40 | next_message_type: message type of the next clause (for prefetch) |

The header is exactly 45 bits; the clause encoding (section 8.6) stores bits 29:0 and bits 44:30 in different
sub-fields of the first quadword.

Flow control: 0 end of shader, 1 not back-to-back with PC-encoded reconvergence, 2 not back-to-back with unconditional
reconvergence, 3 not back-to-back without reconvergence, 4 back-to-back with unconditional reconvergence, 5 back-to-back
without reconvergence, 6 write elision with unconditional reconvergence, 7 write elision without reconvergence.
"Back-to-back" means the next clause runs immediately for the same warp; "non back-to-back" lets the scheduler switch
warps between clauses. Write elision is back-to-back and drops the slot-3 register write of the clause. A clause needs
reconvergence if a successor may run without the clause itself running first (branch merges, loop exits whose trip
count varies across the warp). Mesa uses 3 for every clause, 2 for the last clause of a block that ends in a divergent
branch or needs reconvergence, and 0 for the final clause.

Message types: 0 none, 1 varying, 2 attribute, 3 texture, 4 varying+texture (VAR_TEX), 5 load, 6 store, 7 atomic, 8 barrier,
9 blend, 10 tile, 11 reserved, 12 depth/stencil emit, 13 alpha test (ATEST), 14 job, 15 64-bit. The message type of every
message instruction is listed in [MaliShaderIsa.BifrostMessages.md](MaliShaderIsa.BifrostMessages.md).

The header describes the transition out of the clause: `dependency_wait` and `staging_barrier` are those required by
the next clause (Mesa takes the union over both successors of a branch), and `next_message_type` is the next clause's
type. For the first clause of the program there is no previous header, so its waits on slots 6 and 7 are passed through
the renderer state descriptor instead (section 11).

### 8.3 Dependency scoreboard

Each clause contains at most one message instruction. When it issues the message, the clause signals the slot named in
`dependency_slot`; a later clause that consumes the result waits on that slot through the previous clause's
`dependency_wait`.

- Slots 0 to 5: general purpose. Clauses without a message use slot 0.
- Slot 6: the eldest depth/stencil operation; slot 7: the eldest colour operation of the pixel (tile ordering).
- Wait on slot 6 before BLEND or ATEST, and on slot 7 before BLEND or ST_TILE (tile access must happen in primitive
  order).
- ATEST and ZS_EMIT use slot 0. BARRIER uses slot 7 and the clause after it waits on all slots it needs; Mesa simply
  sets the slot-7 wait immediately after a barrier.
- Set `staging_barrier` on the clause before a clause that overwrites a staging register a pending message still reads.
- LD_VAR loads must be serialised per quad (the hardware does not track overlapping varying loads).
- Mesa also serialises loads, stores, atomics and image loads (LD_ATTR_TEX) against each other by waiting on the slot
  of the previous one; this is the compiler's simple model, not a stated hardware rule.
- DISCARD.f32 must be scheduled as if it were a message instruction (alone in its clause's message position, nothing
  reordered across it); otherwise INSTR_INVALID_ENC faults have been observed on hardware. No source explains the
  cause; treat it as a rule of the encoding, not an optional workaround. BARRIER and DISCARD.f32 also act as scheduling
  barriers.
- **v6 has no "wait before the first clause" bits.** The renderer state fields that pass the first clause's slot 6/7
  waits exist from v7 on (properties word bits 30 and 31); the v6 descriptor has no such fields and Mesa drops the bits
  there. On v6 the first clause of a fragment shader must therefore not depend on slots 6 or 7. Following the header
  semantics above, an encoder that needs such a wait puts a NOP clause first and sets the wait in that clause's header.

### 8.4 Tuples and register block

A tuple is 78 bits:

| Bits | Field |
|---|---|
| 34:0 | register block (35 bits) |
| 57:35 | FMA instruction (23 bits: bits 2:0 source 0 selector, bits 22:3 the rest) |
| 77:58 | ADD instruction (20 bits: bits 2:0 source 0 selector, bits 19:3 the rest) |

The FMA and ADD instruction bit positions in [MaliShaderIsa.Bifrost.md](MaliShaderIsa.Bifrost.md) are relative to the
start of the 23-bit FMA or 20-bit ADD field.

Register block (35 bits, low bit first): fau_idx 8, reg3 6, reg2 6, reg0 5, reg1 6, ctrl 4.

The block names up to four register slots:

- Slot 0 and slot 1: register reads (ports 0 and 1).
- Slot 2: a register read (port 2) or a write of the previous tuple's FMA result.
- Slot 3: a write of the previous tuple's FMA or ADD result.

Decoding the reads:

- If `ctrl == 0`, slot 1 is unused. The real 4-bit control value is in reg1 bits 5:2, reg1 bit 0 is bit 5 of the slot 0
  register number (slot 0 register = reg0 | (reg1 bit 0) << 5), and reg1 bit 1 set means slot 0 is unused as well.
- Otherwise both slots are read. If `reg0 <= reg1`, slot 0 is reg0 and slot 1 is reg1; otherwise slot 0 is `63 - reg0` and
  slot 1 is `63 - reg1`. To encode two reads a < b: if a < 32 store reg0 = a, reg1 = b; else store reg0 = 63 - a,
  reg1 = 63 - b. Two reads of the same register use one slot.

Decoding the writes (slot 2 and 3 operation): take the control value c from above. In the first tuple of a clause, move
bit 3 to bit 4 (`c = (c & 7) | ((c & 8) << 1)`); in any other tuple, add 16 when reg2 == reg3. Index the mode table:

| Mode | Slot 2 | Slot 3 | Slot 3 written by |
|---|---|---|---|
| 1 | read | write low half | FMA |
| 2 | read | write high half | FMA |
| 3 | read | write | FMA |
| 4 | read | write low half | ADD |
| 5 | read | write high half | ADD |
| 6 | read | write | ADD |
| 7 | write low (FMA) | write low | ADD |
| 8 | write low (FMA) | write high | ADD |
| 9 | write low (FMA) | write | ADD |
| 10 | write high (FMA) | write low | ADD |
| 11 | write high (FMA) | write high | ADD |
| 12 | write high (FMA) | write | ADD |
| 13 | write (FMA) | write low | ADD |
| 14 | write (FMA) | write high | ADD |
| 15 | write (FMA) | write | ADD |
| 16 | idle | idle | - (first tuple, nothing written) |
| 17 | idle | write | FMA |
| 18 | idle | write low half | FMA |
| 19 | idle | write high half | FMA |
| 20 | read | idle | - |
| 21 | idle | write | ADD |
| 22 | idle | write low half | ADD |
| 23 | idle | write high half | ADD |
| 24 | write low (FMA) | write high, same register | ADD |
| 26 | write high (FMA) | write low, same register | ADD |
| 27 | idle | idle | - |
| 0, 25, 28 to 31 | reserved | | |

Slot 2 writes always come from the FMA result; slot 3 from the unit in the last column. Half writes write 16 bits of the
register.

Writes are delayed by one tuple: the register block of tuple i writes the results of tuple i - 1, and the block of the
first tuple writes the results of the last tuple of the clause. Consequences:

- The last tuple of a clause can write only through the first tuple's block, which only has modes 16 to 23 (one write):
  the last tuple may write at most one register.
- When the first tuple uses only one of slots 2/3, it must set reg2 = reg3, or the hardware raises an
  INSTR_INVALID_ENC fault.
- A tuple may read at most 3 registers (slots 0, 1 and 2), and reads plus writes in one block at most 4.
- Staging registers of message instructions are not read through the register block (section 8.7).

### 8.5 Source selectors, FAU and embedded constants

Every source field in an FMA or ADD instruction is a 3-bit selector:

| Value | FMA source | ADD source |
|---|---|---|
| 0 | port 0 (slot 0 register) | port 0 |
| 1 | port 1 (slot 1 register) | port 1 |
| 2 | port 2 (slot 2 register, when it is a read) | port 2 |
| 3 | zero | T: this tuple's FMA result |
| 4 | FAU value, low 32 bits | FAU value, low 32 bits |
| 5 | FAU value, high 32 bits | FAU value, high 32 bits |
| 6 | T0: previous tuple's FMA result | T0 |
| 7 | T1: previous tuple's ADD result | T1 |

Some sources accept fewer selectors (the enumeration types `regblock_fma_01_t`, `regblock_fma_23_t`, `regblock_add_t`
and their `nozero`/`notemps` variants in [MaliShaderIsa.BifrostEnums.md](MaliShaderIsa.BifrostEnums.md)). Also:

- Branch offsets, table-based instructions (the "No T sources" column of
  [MaliShaderIsa.BifrostMessages.md](MaliShaderIsa.BifrostMessages.md)), staging registers, descriptor sources and JUMP
  targets cannot use T, T0 or T1.
- CLPER may only take a temporary as its source 0; ATEST must take its coverage (source 0) from a register (r60 in
  practice).
- On G72 and later, certain swizzles on temporaries are not supported: a 16-to-32-bit conversion or MKVEC.v2i16 reading
  T must use the h00 swizzle; FADD/FCMP/FROUND/FREXP/LOGB/BRANCH.f32 must not swizzle a temporary; 32-bit and v4i8
  IADD/ISUB source 1 from T must use the identity; 8-bit conversions need b0; v2i8 conversions need b0022; v2i16
  IADD/ISUB source 1 must not use h11 or higher.

`fau_idx` (8 bits) selects the single 64-bit FAU value a tuple may read:

- Bit 7 set: uniform; bits 6:0 index the 64-bit uniform slot (0 to 127 x 64 bits addressable; the descriptor pushes up
  to 64).
- 0x20 to 0x7F: embedded constant. The constant number is `{2: 4, 3: 5, 4: 0, 5: 1, 6: 2, 7: 3}[fau_idx >> 4]`, and the
  low 4 bits of fau_idx are ORed into the constant's low 4 bits (constants are stored with those 4 bits removed, so a
  tuple can apply its own low nibble).
- 0x00 to 0x1F: special values: 0 zero, 1 lane ID, 2 warp ID, 3 core ID, 4 framebuffer size, 5 ATEST datum, 6 sample
  positions pointer, 8 to 15 blend descriptors 0 to 7. Other values are reserved.

Selectors 4 and 5 pick the low or high 32 bits of the chosen value.

### 8.6 Clause encoding

The header, tuples and constants are packed into quadwords by one of 14 formats. Each 128-bit word has an 8-bit tag
field in its low byte and sub-fields s0_s3 (60 bits), s4 (15), s5_s6 (30), s7 (15):

`lo = tag | (s0_s3 & (2^56 - 1)) << 8`, `hi = (s0_s3 >> 56) | s4 << 4 | s5_s6 << 19 | s7 << 49`.

The tag byte is made of tag3 (bits 2:0), tag2 (bits 5:3) and tag1 (bits 7:6). In the table, L(n) is the literal n,
U(n) the top 3 bits (bits 77:75) of tuple n, T(n) bits of tuple n (sub-word k is tuple bits 15k + 14 to 15k), H the
header, EC embedded constant bits, M the PC-relative marker, R reserved zero. Z appears only in the row used for the last
instruction word of a clause: it is written into bit 6 as 1 when no constant quadwords follow (the clause ends with this
word) and 0 when constant quadwords follow; bit 7 is then 0.

| Row | Format | Position | tag1 | tag2 | tag3 | s0_s3 | s4 | s5_s6 | s7 |
|---|---|---|---|---|---|---|---|---|---|
| 0 | 0 | 0 | L0 | L5 | U0 | T0 | T0 | H | H |
| 1 | 0 | 0 | Z | L1 | U0 | T0 | T0 | H | H |
| 2 | 1 | 1 | Z | L0 | L3 | T1 | T1 | R | U1 |
| 3 | 2 | 1 | L0 | L4 | U1 | T1 | T1 | T2 | T2 |
| 4 | 3 | 2 | Z | L0 | L4 | EC | M | T2 | U2 |
| 5 | 4 | 2 | L0 | L0 | L1 | T3 | T3 | T2 | U23 |
| 6 | 4 | 2 | Z | L0 | L5 | T3 | T3 | T2 | U23 |
| 7 | 5 | 2 | L2 | U3 | U2 | T3 | T3 | T2 | EC |
| 8 | 6 | 3 | Z | L2 | U4 | T4 | T4 | EC | EC |
| 9 | 7 | 3 | L1 | L4 | U4 | T4 | T4 | T5 | T5 |
| 10 | 8 | 4 | Z | L0 | L6 | EC | M | T5 | U5 |
| 11 | 9 | 4 | Z | L0 | L7 | T6 | T6 | T5 | U56 |
| 12 | 10 | 4 | L3 | U6 | U5 | T6 | T6 | T5 | EC |
| 13 | 11 | 5 | Z | L3 | U7 | T7 | T7 | EC | EC |

Field sources:

- s0_s3 holding T(n): tuple n bits 59:0.
- s4 holding T(n): tuple n bits 74:60. s7 holding T(n): tuple n bits 44:30.
- s5_s6 holding T(n): tuple n bits 29:0 in rows 3 and 9 (formats 2 and 7), tuple n bits 74:45 in every other row.
- H in s5_s6: header bits 29:0. H in s7: header bits 44:30.
- U(n) in a tag field: the 3 bits as is. U(n) in s7: `U(n) << 12`. U23 = `(U(2) << 12) | (U(3) << 9)`, U56 =
  `(U(5) << 12) | (U(6) << 9)`.
- EC0 is the first embedded constant with its low 4 bits removed (60 bits). EC in s0_s3: all 60 bits. EC in s4 or s7:
  bits 14:0 in rows 7 and 12 (formats 5 and 10), otherwise bits 59:45. EC in s5_s6: bits 44:15.
- M (s4 of rows 4 and 10, quadword bits 82:68): bits 71:68 are M1 and bits 75:72 are M2 for EC0 (section on
  PC-relative constants below); Mesa writes 4 (M1 = 4, M2 = 0) when EC0 is PC-relative, else 0.

Each tuple's 78 bits are thereby spread over one or two quadwords: for example tuple 2 has bits 29:0 and 44:30 in row 3
(s5_s6, s7), and bits 74:45 and its upper bits in row 4 or row 5.

Rows used for each tuple count, in order (one quadword per row, then the constant quadwords):

| Tuples | Rows | Instruction quadwords | Free constant (EC0 in the instruction words) | EC0 may be PC-relative |
|---|---|---|---|---|
| 1 | 1 | 1 | no | - |
| 2 | 0, 2 | 2 | no | - |
| 3 | 0, 3, 4 | 3 | yes (row 4) | yes |
| 4 | 0, 3, 6 | 3 | no | - |
| 5 | 0, 3, 7, 8 | 4 | yes (rows 7 and 8) | no |
| 6 | 0, 3, 5, 9, 10 | 5 | yes (row 10) | yes |
| 7 | 0, 3, 5, 9, 11 | 5 | no | - |
| 8 | 0, 3, 5, 9, 12, 13 | 6 | yes (rows 12 and 13) | no |

The last row of each list is the one with Z in tag1.

Decoding the tag of each word (bits 7:0 of the low half). Bit 6 is called "stop" below:

- Bit 7 set: format 5 (stop clear) or format 10 (stop set). Bits 5:3 and 2:0 carry tuple upper bits.
- Otherwise bits 5:3 select:
  - 0: by bits 2:0: 3 format 1, 4 format 3, 1 or 5 format 4 (5 = last instruction word), 6 format 8, 7 format 9.
  - 1: format 0 as the only instruction word (one tuple).
  - 2 or 3: format 6 or format 11.
  - 4: format 2 (stop clear) or format 7 (stop set).
  - 5: format 0 followed by more instruction words.
  - 6 or 7: format 12, a constant quadword (its 4-bit position field overlaps bits 3:0).
- For the rows that carry Z, stop set means the clause ends after this word; stop clear means constant quadwords follow.
- Any other combination is an invalid encoding (the hardware raises INSTR_INVALID_ENC).

Constant quadword (format 12): bits 3:0 position, bits 7:4 tag (0b0011 more words follow, 0b0111 final word), bits 67:8
first constant (60 bits), bits 127:68 second constant (60 bits). The 60 bits are the constant's bits 63:4; the low 4 bits
come from the fau_idx of the reading tuple. The position nibble says which constant pair and which clause size the word
belongs to: for tuple count t and constant word j, position = `{1: [0], 2: [1], 3: [3], 4: [2, 5], 5: [4, 8], 6: [7, 11, 14],
7: [6, 10, 13], 8: [9, 12]}[t][j]`.

Constant numbering: the clause's constants are numbered 0 to 5 (the number the tuples select through fau_idx). For
tuple counts 3, 5, 6 and 8, constant 0 is EC0 inside the instruction words and constant word j holds constants
`2j + 1` (bits 67:8) and `2j + 2` (bits 127:68); for the other tuple counts word j holds constants `2j` and `2j + 1`.
A decoder recovers the pair from the position nibble alone: position p gives (first constant, tuple count) =
0: (0, 1), 1: (0, 2), 2: (0, 4), 3: (1, 3), 4: (1, 5), 5: (2, 4), 6: (0, 7), 7: (1, 6), 8: (3, 5), 9: (1, 8),
10: (2, 7), 11: (3, 6), 12: (3, 8), 13: (4, 7), 14: (5, 6); position 15 is invalid, and a position whose tuple count
differs from the clause's is an invalid encoding. An unused second constant in the last word is padding (see the M1
rule below for its top nibble).

Quadwords per clause: `Y + ceil(C / 2)`, where Y is the instruction quadword count above and C the number of constants not
carried for free. A clause may hold at most 13 - (t + 1) 64-bit constant words, and at most 6 constants.

PC-relative constants: a constant can be marked as relative to the clause's address, so that branch targets and
constant-pool addresses survive relocation. The marking is encoded in the difference of nibbles between words
(called M1 and M2):

- M1 = (A1 - B1) mod 16, where A1 is bits 3:0 of the third 32-bit word of the constant quadword (quadword bits 67:64,
  the top nibble of the first constant) and B1 is bits 31:28 of the fourth word (bits 127:124, the top nibble of the
  second constant). M2 likewise from bits 3:0 of the second word (bits 35:32) and bits 31:28 of the third (bits 95:92),
  the top nibbles of the low 28-bit halves.
- Because the markers are differences of data nibbles, an encoder must arrange every constant pair so that it decodes
  unmodified unless it is meant to be PC-relative. Mesa's procedure: compute M1 for the pair; if it is 1 to 7, swap the
  two constants of the pair (and every reference to them), which turns the difference into 9 to 15; if the second slot of
  the last pair is unused, copy the first constant's top nibble into it instead, giving M1 = 0. Mesa only uses pc_hi
  (M1 = 4) for PC-relative values: the PC-relative constant goes first in its pair, and its top nibble is set to the
  second constant's top nibble plus 4 (mod 16). Its true high bits are then recovered by the 28-bit sign extension, so
  the value placed there must fit in 28 bits.
- For EC0 carried in the instruction words (rows 4 and 10) the marker is not a difference: the M sub-field holds M1
  (bits 71:68) and M2 (bits 75:72) directly (Mesa writes M1 = 4 for a PC-relative EC0 and 0 otherwise).
- M1: 0 neither constant PC-relative; 1 low constant pc_lo; 2 both pc_lo; 3 invalid; 4 low pc_hi; 5 both pc_hi; 6 low
  pc_lo (Mesa's decoder table gives it the same meaning as 1; no encoder emits it); 7 consult M2; 8 to 15 none.
- M2 (when M1 = 7): 0 lohi/none, 1 lohi/pc_hi, 2 lohi/lohi, 3 lohi/pc_hi (1 and 3 decode alike in Mesa's table).
- pc_lo: the 60 stored bits are sign-extended and the clause address is added. pc_hi: the low 32 bits are kept, the high
  half is sign-extended from 28 bits and the clause address is added to it (Mesa describes it as the sign-extended
  constant plus the PC shifted left by 32). lohi: Mesa's disassembler treats each 32-bit half separately, sign-extends
  it from its bit 27 and prints it as a clause offset; what the hardware adds to each half (the full clause address or
  only its low or high word) is not stated anywhere. An encoder needs only M1 = 0, 4 and 8 to 15 (and 5 for two pc_hi
  constants, below); the other values are listed for disassemblers.
- Why every ordinary pair is encodable: for two constants that are not PC-relative, let d be (top nibble of the first
  minus top nibble of the second) mod 16. If d is 0 or 8 to 15 the pair already decodes as "none"; if d is 1 to 7,
  swapping the two gives 16 - d, which is 9 to 15. So any pair of real 60-bit constants can be stored unmodified, at the
  cost of renumbering the references; no top-nibble choice is ever forced. A single PC-relative constant (pc_hi) gives
  up its own top nibble (it is recovered by sign extension), so its value must fit in 28 bits of high half, and it goes
  first with its top nibble set to the other constant's top nibble plus 4. Two pc_hi constants in one pair use M1 = 5:
  both top nibbles are then replaced by the 28-bit sign extension, so both values must fit in 28 bits of high half and
  any pair of nibbles with first = second + 5 (mod 16) works (for example the second constant's own sign-extension
  nibble and that plus 5). Mesa never emits this case (Needs a hardware test).
- Branch offsets are byte offsets (quadwords x 16) relative to the start of the current clause, in the high 32 bits of
  the constant, with bits 31:28 of that half cleared.
- For clauses of 5 and 8 tuples the free constant (EC0) has no M field, so a PC-relative value cannot be EC0 there:
  swap it with constant 1 (adding an unused constant 1 if needed) and renumber the references.
- Encoder procedure for one clause (Mesa's): merge the constants into 64-bit pairs (a tuple needing two 32-bit
  constants gets one 64-bit constant with the PC-relative value, if any, in the high half; single 32-bit constants share
  a 64-bit constant where possible), then walk the constant words from the first one that is not EC0: for the pair
  holding the PC-relative constant, put it first and set its top nibble to the other constant's top nibble + 4; for
  every other pair compute M1 and swap the pair when M1 is 1 to 7, or, for an unpaired last constant, copy the first
  constant's top nibble into the padding constant.

### 8.7 Message instructions and staging registers

Message instructions (load, store, atomics, varyings, texturing, blend, tile access, ATEST, ZS_EMIT, barrier) live in the
ADD half of a tuple. Their bulk data goes through the clause's staging register range: `staging_register` in the header
gives the first register; the instruction's `sr_count` or format gives the count (see the companion). Staging reads
bypass the register block and therefore cannot come from temporaries; staging writes happen when the message completes.

Rules:

- One message instruction per clause; its type goes into the header.
- Branches, JUMP, BLEND, BARRIER and the atomics split into FMA halves (ATOM_C*) must be in the last tuple.
- The FMA half of the split atomics pairs with an ADD half (ATOM_C/ATOM_C1 lowering).
- LD_VAR_ADDR followed by ST_VAR or ST_CVT stores a varying: the first computes the address and conversion descriptor, the
  second stores with format conversion.
- BLEND takes the colour from the staging registers and the coverage as a source; ATEST takes the coverage (r60) and alpha.

### 8.8 Texture operation descriptor

TEXC and related instructions take a 32-bit texture operation descriptor, usually from an embedded constant:

| Bits | Field |
|---|---|
| 3:0 | sampler index (immediate modes) or index mode |
| 10:4 | texture index |
| 11 | immediate_indices |
| 14:12 | op: 4 gradient descriptor from derivatives, 5 gradient descriptor, 6 fetch, 7 sample |
| 15 | offset_or_bias_disable |
| 16 | shadow_or_clamp_disable |
| 17 | array |
| 19:18 | dimension: 0 cube, 1 1D, 2 2D, 3 3D |
| 22:20 | lod_or_fetch: LOD mode 3 from gradient descriptor, 4 explicit (8.8 fixed point), 5 bias with clamp, 6 zero, 7 computed; fetch mode 1 texel, 3 gather4 RGBA, 4 to 7 gather4 R, G, B, A |
| 23 | zero |
| 27:24 | result format: 0 to 3 f16 (plain, positive, [-1, 1], [0, 1]), 4 to 7 f32 likewise, 12 u16, 13 s16, 14 u32, 15 s32 |
| 31:28 | write mask |

When immediate_indices is set, bits 3:0 are the sampler index and bits 10:4 the texture index. When it is clear, bits
1:0 are the index mode and bits 3:2 the operation mode (3 single texturing; 1 dual texturing, which uses the dual
descriptor below). Index modes: 0 both indices immediate (shared index in bits 10:4), 1 sampler index immediate and
texture index from a staging register, 2 texture index immediate and sampler index from a staging register, 3 both
from separate staging registers.

Other per-field meanings: offset_or_bias_disable set on TEX/FETCH loads texel offsets and the multisample index from a
staging register (packed as below); on the gradient-descriptor ops it disables the LOD bias. shadow_or_clamp_disable
set on TEX/FETCH loads an fp32 shadow reference from a staging register (implies gather component R for gathers); on
the gradient-descriptor ops it disables LOD clamping. array loads a uint32 array index from a staging register. FETCH
takes a staging register with the LOD level and face index packed 16:16. LOD mode 3 takes two staging registers
holding a 64-bit gradient descriptor; mode 4 a staging register whose low 16 bits are the LOD in 8.8 fixed point; mode 5
a staging register whose low 16 bits are the 8.8 bias and high 16 bits an 8.8 lower clamp. Gather mode 3 (RGBA of a
4 x u8 texture as 4 x u32) is deprecated.

Dual texture descriptor (for TEXC_DUAL): primary sampler 2 bits, mode 2 bits (= 1), primary texture 2, secondary sampler 2,
secondary texture 2, reserved 1, index_mode_zero 1, secondary register 6, secondary format 3, secondary mask 4, primary
format 3, primary mask 4 (low bit first).

Texel offsets are packed in one 32-bit word as four signed 8-bit fields: x, y, z, and the multisample index; offsets range
from -31 to +31.

Pixel index word for tile buffer access (LD_TILE, ST_TILE) and blending: bits 7:0 sample, 15:8 render target, 23:16 x,
31:24 y. y = 255 selects the current pixel (Mesa then leaves x at 0). Sample 255 means all samples. Mesa also
defines the sample value 128 ("mega sample") but never uses it and no source says what it does (Open gaps); do not
use it.

### 8.9 Instruction semantics notes

The encodings and syntax of all 445 instructions are in [MaliShaderIsa.Bifrost.md](MaliShaderIsa.Bifrost.md). Points a
compiler writer needs that the syntax does not show:

- 64-bit address arithmetic: LSHIFT_ADD_LOW32 (FMA half) and LSHIFT_ADD_HIGH32.i32 (ADD half) must sit in the same tuple;
  the FMA half adds `src2 << shift` (shift 0 to 7, encoded in the third source position) to src1 and passes the carry,
  the shift overflow and the extra bits straight to the ADD half. Variants: `.i64` full 64-bit add (high halves in the
  ADD op); `.u32` add a zero-extended 32-bit value; `.i32` add a sign-extended 32-bit value (for the last two the ADD
  op's second operand is ignored). A load or store taking a 64-bit pointer performs the HIGH32 step itself: put
  LSHIFT_ADD_LOW32.i64 (pointer.x, offset.x) in the FMA half and give the memory op pointer.y and offset.y; or compute
  the low word with the `.u32`/`.i32` form and give the memory op that result and pointer.y.
- MUX computes `(src2 & src0) | (~src2 & src1)` bit by bit.
- Exponent/mantissa helpers, for an input m x 2^e: FRCP_FREXPM returns m x 2^-1 (the frexp mantissa); FSQRT_FREXPM
  scales by a power of 4 into [0.25, 1) (m x 2^-2 when e is even, m x 2^-1 when odd); FRCP_FREXPE returns -e - 1 as an
  integer (0 for zero, infinity and NaN); FSQRT_FREXPE returns floor(e / 2) + 1; FRSQ_FREXPE returns -floor(e / 2) - 1;
  LOG_FREXPM / FLOG_FREXPE split v into x1 x 2^s with x1 in a range around 1 (mantissa and exponent part).
- FRCP_TABLE gives a table approximation of 2/m from the top 17 mantissa bits (sign copied; infinity, NaN and zero
  handled); FRSQ_TABLE does the same for the inverse square root using the top 17 mantissa bits and the exponent's low
  bit. FRCP_APPROX (used for log argument reduction) approximates 1/m from the top 4 mantissa bits, exponent forced to
  0, only the top 5 bits non-zero; it returns 1.0 for 0, infinity and NaN. The FRCP_FAST forms exist from G51/G72 on
  (not on G71), except FRCP_FAST.f16, which G71 has.
- F16_TO_F32 with lane X widens the low 16 bits, with lane Y the high 16 bits. The canonical MOV is a swizzle-free move.
- LD_VAR_ADDR (vertex shaders) computes a varying's address and conversion descriptor into three registers; ST_VAR
  then stores with those three as its normal operands.
- DISCARD.f32 compares its first two sources and kills the thread when the comparison is true.
- ATEST: source 0 is the current coverage mask (r60, possibly modified by the shader's sample mask), source 1 the
  alpha value; it applies alpha-to-coverage and writes the updated mask at once through its destination, then the
  hardware updates it again after the late depth/stencil tests.
- BLEND takes the coverage mask from ATEST as an ordinary source and the colour (vec4) from its staging registers.
- Mali-G71 (v6.0, v6.1) has no full-precision FP32 transcendentals: FRCP_FAST and related fast forms do not exist there;
  use the approximation sequences (quirk NO_FP32_TRANSCENDENTALS, any v6 with minor version below 2).
- CLPER (cross-lane permute): every v6 chip and v7 chips with minor version below 2 only have the old form CLPER_OLD
  (inactive lanes read zero, subgroup of 4, no lane operation) (quirk LIMITED_CLPER); v7.2 and later have the full form
  with the inactive-result, lane-operation and subgroup-size modifiers. In the companion both are named CLPER.i32: the
  old form is the ADD encoding with match 0x3F0C0, the full form the one with match 0x7C000 (architecture 7.2 to 7.4).

## 9. Valhall instruction set (v9 to v14) and v15

### 9.1 Instruction word

Every instruction is 64 bits. Fields common to most instructions (v9 to v14):

| Bits | Field |
|---|---|
| 7:0 | source 0 |
| 15:8 | source 1 |
| 23:16 | source 2 |
| 47:40 | destination: bits 45:40 register, bits 47:46 write mask (1 low half, 2 high half, 3 whole register) |
| 56:48 | primary opcode (9 bits, together with the instruction class) |
| 58:57 | FAU page |
| 62:59 | flow control (section 9.3) |
| 63 | zero |

Other fields depend on the instruction class and are listed per instruction in the companions. Frequently used ones:

| Bits | Field |
|---|---|
| 32:30 | message slot (message instructions) |
| 35:33 | staging register count (sr_count) |
| 45:40 | staging register (message instructions use the destination byte for it) |
| 47:46 | staging register control: 1 read, 2 write, 3 read and write |
| 38:36 | staging write count minus 1 (where reads and writes differ) |
| 21:16 | staging write register (where reads and writes differ) |
| 29:28 | vector size (where present) |
| 26:24 | register format |
| 38 - 2i, 39 - 2i | negate and absolute value of source i (i = 0, 1; source 2 uses bits 34 and 35 where present) |
| 30, 35 | NOT of the result and NOT of source 2 for bitwise operations (bits 24 to 25 select the bitwise operation, 34:32 the shift operation) |
| 36 to 39, 28 to 29 | swizzle, widen or lane selection of source 0 (4 bits at 36 in most classes, 2 bits at 28 in others) |
| 26 to 29 | swizzle, widen or lane selection of source 1 (2 or 4 bits at 26) |
| 30 | saturate (1 bit), result type (2 bits) or rounding mode (3 bits), depending on the class |
| 32 | clamp (2 bits) or comparison function (3 bits), depending on the class |
| 23:8 | load/store immediate byte offset (16 bits, signed) |
| 26:24 | memory access hint |
| 29:27 | memory access width |
| 39 | unsigned (zero-extend) flag of loads |
| 36 | load lane |
| 34:8 | branch offset (27 bits, signed, in 8-byte instructions, relative to the next instruction) |
| 36 | branch condition: set = branch when the source equals zero, clear = when it is not zero (BRANCHZ, BRANCHZI) |
| 39:37 | branch condition combine mode across the source lanes |
| 40 | absolute jump address (JUMP) |
| 7:0, 15:8, 23:16, 29:28 | BLEND: bits 7:0 the 64-bit blend descriptor source (an even register pair or a blend-descriptor FAU), bits 15:8 the byte offset to continue at after a fixed-function blend divided by 8 (multiple of 8, at most 2040 bytes), bits 23:16 the coverage source, bits 26:24 the register format, bits 29:28 vector size (fixed at 3, four components) |

The staging register count of texture instructions uses its own encoding in which 0 means 8 registers (1 to 7 as
is); all other sr_count fields count 0 to 7.

Naming: Arm's description, and so the companion files, call the conditional relative branch BRANCH and the indirect
branch JUMP; Mesa calls them BRANCHZ and BRANCHZI. A NOP is `0x0000C00000000000` with only the flow field set (it is the
usual carrier for an extra flow value).

The exact position and width of every field for every instruction is in [MaliShaderIsa.Valhall1.md](MaliShaderIsa.Valhall1.md)
and [MaliShaderIsa.Valhall2.md](MaliShaderIsa.Valhall2.md), which take precedence over this summary.

Instructions without a destination: in Arm's description the non-message encodings without a result (NOP, BRANCH,
DISCARD.f32, JUMP, JUMP_EX) and the message encodings that use no staging register (BARRIER, DOORBELL, EUREKA, KABOOM)
fix `dest_width` (bits 47:46) to 3, which the `dest_width_m` enumeration names "none" (no half selected, the
whole-register value), and fix or reserve bits 45:40 as zero, except JUMP, whose bit 40 is its absolute/relative
address mode. Their destination byte is therefore 0xC0 (0xC1 for an absolute JUMP) and is part of the opcode match,
not a placeholder that writes r0. A write width of 0 does not exist in the enumeration; Mesa's assembler notes that
leaving it zero raises an encoding fault. Message instructions without a result (stores, ATOM, BLEND and so on) use the
byte for their staging register instead (below). The same value 3 is also fixed on some instructions that do have a
destination (ADR, FROUND.f32, MMUL), where it means a whole-register write. An instruction
that has a destination always writes a real register: Arm's description has no "discard the result" register, so a
result nobody reads still needs a scratch register, or the variant without a result where one exists (for example
ATOM instead of ATOM_RETURN). v15 keeps the same rule with `dest_width` at bits 54:53.

### 9.2 Instruction classes (v9 to v14)

The class field (5 bits at 56:52 in the companion, overlapping the opcode range above) tells the decoder how many sources
the instruction has and where its secondary opcode lives. Values: N0 to N3 (0 to 3, no destination with 0 to 3
sources), S0 to S3 (4 to 7, staging), R0 to R3 (8 to 11, register destination), R3A 12, R2A 13 (v14), S2X 14, R3_CMP 15,
M3 16, R1I 17, S2RW 18, S3A 19, R4_CSEL 21, R4_FMAR 22, S4 23, D1 to D3 (25 to 27, 64-bit destination), D3_CMP 31
([MaliShaderIsa.ValhallEnums.md](MaliShaderIsa.ValhallEnums.md), `instruction_class_t`).

### 9.3 Flow control and dependency waits

The 4-bit flow field tells the hardware what to wait for before executing the instruction and what control-flow event
follows it:

| Value | Meaning |
|---|---|
| 0 | none |
| 1 | wait for slot 0 |
| 2 | wait for slot 1 |
| 3 | wait for slots 0 and 1 |
| 4 | wait for slot 2 |
| 5 | wait for slots 0 and 2 |
| 6 | wait for slots 1 and 2 |
| 7 | wait for slots 0, 1 and 2 |
| 8 | wait for slots 0, 1, 2 and 6 (the depth/stencil slot) |
| 9 | wait for everything (slots 0, 1, 2, 6, 7) |
| 10 | reconverge |
| 11 | reserved |
| 12 | wait for resources (v10 and later) |
| 13 | discard (end the thread if it was discarded) |
| 14 | continue (v14 and later) |
| 15 | end of shader |

Message instructions pick a scoreboard slot in their own `message_slot` field: 0, 1 or 2 for general messages, 7 for
BARRIER. ATEST and ZS_EMIT must use slot 0; Mesa hands the other messages slots 0, 1, 2 in rotation. Slots 6 (eldest
depth/stencil) and 7 (eldest colour, and barriers) are waited on through flows 8 and 9 only. A consumer of a message
result waits on that slot in the flow field of the instruction that reads it (or of an earlier instruction); a wait
is also needed before overwriting a register a pending message will write (write after write). Rules:

- ATEST: flow 8 (wait 0126) on the instruction immediately before it, and a wait on slot 0 (flow 1) immediately after
  it.
- ZS_EMIT: flow 8 immediately before it (not in blend shaders).
- BLEND and ST_TILE: flow 9 (wait on everything, including slot 7) immediately before them (not in blend shaders, whose
  caller has already waited).
- LD_TILE: flow 9 immediately before it, or on v10 and later flow 12 (wait for resource) when only the resource read has
  to be waited for (not in blend shaders).
- BARRIER: wait for every general slot with a pending message before it (Arm's own compiler does the same; without it
  barriers misbehave), BARRIER itself on slot 7, then flow 9 on the instruction right after it.
- Varying loads that update the hidden varying state must wait for earlier such loads in the quad: before such a load,
  wait for every slot that still has a varying load pending, and at the end of a block wait for all pending varying
  loads.
- Reconverge (10) goes on the last instruction before anything that may change the set of active threads (a divergent
  branch or a merge point), and on the last instruction of a block whose fall-through successor is also a branch target.
- End (15) and reconverge go on the last instruction of a block. A shader ends on an instruction with flow 15. End
  implies every other wait except the wait on slot 7 for a barrier.
- Discard (13), fragment shaders only: terminates helper threads; place it right after the last instruction that needs
  helper threads (derivatives, implicit-LOD texturing), or at the start of the program if none does.
- Only one flow value fits per instruction; when several are needed, insert a NOP to carry the extra one. Two waits
  combine as their union: wait 9 absorbs everything, else wait 8 absorbs the general slots, else the values 1 to 7 are a
  bit mask of slots 0, 1, 2 and are ORed. Reconverge, end, discard and wait-resource cannot be combined with a wait.
- An empty program (no instructions) gets no NOP with flow 15: leave it empty so the driver can omit it.
- Unlike Bifrost, the hardware itself stalls an instruction that would overwrite a staging register still being read by a
  pending message, so the compiler does not track outbound staging reads.

### 9.4 Source operand byte (v9 to v14)

| Bits 7:6 | Bit 5 | Meaning |
|---|---|---|
| 00 | - | register r0 to r63 in bits 5:0 |
| 01 | - | register in bits 5:0, last use: the register's value may be discarded after this read |
| 10 | - | uniform: bits 5:1 the 64-bit uniform slot within the FAU page, bit 0 the 32-bit half |
| 11 | 0 | small constant: bits 4:0 index the table below |
| 11 | 1 | special FAU value: bits 4:1 the special index within the FAU page, bit 0 the 32-bit half |

- The FAU page field (bits 58:57) gives the high bits of the uniform slot: slot = page x 32 + (bits 5:1). Uniform reads
  by different sources of one instruction must be in the same page.
- For a 64-bit operand (`SourceEncoding64`) a register must be even and names the pair; a uniform or special uses bit 0 =
  0. On v14, bit 0 of a 64-bit source set to 1 means "zero-extend a 32-bit value" (.zext).
- The byte 0xC0 is the constant zero (small constant 0).
- Last-use marking: set the last-use bit on the final read of a register in program order, but not while a pending
  staging read still uses it; when a 64-bit pair is read, mark both halves together.

Special FAU values (the page selects the group; bit 0 the word):

| Page | Index | Value |
|---|---|---|
| 0 | 2 | warp ID (with the number of warps per core minus 1) |
| 0 | 4 | framebuffer size (bounding box maximum x, y) |
| 0 | 5 | ATEST datum |
| 0 | 6 | sample position array pointer |
| 0 | 8 to 15 | blend descriptors 0 to 7 (64-bit each) |
| 1 | 1 | thread local storage pointer |
| 1 | 3 | workgroup local storage pointer |
| 1 | 7 | resource table pointer |
| 3 | 1 | lane ID |
| 3 | 3 | core ID |
| 3 | 4 | shader output mask (IDVS, v12 and later) |
| 3 | 5 | prepass state (v13 and later) |
| 3 | 15 | program counter (address of the next instruction) |

### 9.5 Small constants and FAU limits

| Index | Value | Meaning |
|---|---|---|
| 0 | 0x00000000 | zero |
| 1 | 0xFFFFFFFF | -1 / all ones |
| 2 | 0x7FFFFFFF | INT32_MAX |
| 3 | 0xFAFCFDFE | bytes, lowest first: -2, -3, -4, -6 |
| 4 | 0x01000000 | 16-bit halves (0, 256): 2^8 in the high half |
| 5 | 0x80002000 | bytes (0, 32, 0, 128) |
| 6 | 0x70605030 | bytes (48, 80, 96, 112) |
| 7 | 0xC0B0A090 | bytes (144, 160, 176, 192) |
| 8 | 0x03020100 | bytes 0 to 3, lowest first (byte ramps for swizzles and shifts) |
| 9 | 0x07060504 | 4 to 7 |
| 10 | 0x0B0A0908 | 8 to 11 |
| 11 | 0x0F0E0D0C | 12 to 15 |
| 12 | 0x13121110 | 16 to 19 |
| 13 | 0x17161514 | 20 to 23 |
| 14 | 0x1B1A1918 | 24 to 27 |
| 15 | 0x1F1E1D1C | 28 to 31 |
| 16 | 0x3F800000 | 1.0f |
| 17 | 0x3DCCCCCD | 0.1f |
| 18 | 0x3EA2F983 | 1/pi |
| 19 | 0x3F317218 | ln 2 |
| 20 | 0x40490FDB | pi |
| 21 | 0x00000000 on v9, v10 (spare; Mesa's table calls it float 0.0); 0x272428E0 on v11 to v15 | v11+: the bit pattern is fixed by Arm's description (name "kvgf"); as binary32 it is about 2.278e-15, as two binary16 values 0.0381 (low) and 0.0279 (high). What it is meant for is not stated; an encoder uses it only where that exact bit pattern is wanted |
| 22 | 0x477FFF00 | 65535.0f |
| 23 | 0x5C005BF8 | half pair 255.0, 256.0 |
| 24 | 0x2E660000 | half pair 0.0, 0.1 |
| 25 | 0x34000000 | half pair 0.0, 0.25 |
| 26 | 0x38000000 | half pair 0.0, 0.5 |
| 27 | 0x3C000000 | half pair 0.0, 1.0 |
| 28 | 0x40000000 | half pair 0.0, 2.0 |
| 29 | 0x44000000 | half pair 0.0, 4.0 |
| 30 | 0x48000000 | half pair 0.0, 8.0 |
| 31 | 0x42480000 | half pair 0.0, pi |

Values 24 to 31 are pairs of binary16 values (low half 0.0); swizzles pick either half. A constant that is not in the
table must come from a uniform (push constant) or from the program's constant pool (section 9.8), or be built with
arithmetic.

FAU limits per instruction:

- At most one 64-bit uniform slot, and at most 64 bits of FAU plus small constants overall (the two 32-bit halves of one
  slot, or a uniform half and a small constant, and so on).
- At most one special value, and all FAU sources (uniforms and specials) from the page in the FAU page field.
- Arithmetic instructions may name only one FAU index: a uniform slot and a special value cannot be combined.
- Message instructions may name two different FAU indices (a uniform slot and a special value), and their small
  constants do not count against the 64-bit limit. ATEST and BLEND are excluded from this relaxation (they may run in
  the arithmetic engine).
- Message-unit instructions, ATEST and BLEND included, cannot read warp ID or any page-3 special value.
- v12 and later: the zero constant (byte 0xC0) no longer counts against the 64-bit FAU limit; on v9 to v11 it uses one
  32-bit word of it, so an arithmetic instruction that reads zero and a 64-bit uniform is illegal there (Kraid's FAU
  model, `is_zero_free`).
- Before v14 all FAU words read by one arithmetic instruction must come from the same 64-bit FAU slot (two different
  32-bit words are allowed only as the two halves of one slot). From v14 the words may come from different slots of
  the same page, still within the 64-bit and one-special limits (Kraid's FAU model, `single_fau_ram_index`).

### 9.6 v15 differences

The v15 encoding ([MaliShaderIsa.V15.md](MaliShaderIsa.V15.md)) keeps the 64-bit word and the opcode names but
rearranges the fields:

- 128 registers: destinations have an 8-bit register index (bits 47:40, maximum 127) and the destination write width moves
  to bits 54:53.
- Sources are 9 bits: the low 8 bits stay at bits 7:0, 15:8, 23:16 (and a fourth source's low byte where present), and
  the ninth bit of source n sits at bit 48 + n (sources 0 to 3: bits 48, 49, 50, 51). No decoder for v15 exists (Kraid
  refuses v15 and Mesa's C back end packs v9 to v14 only), but Arm's own description fixes the source field of some
  encodings, and comparing those with the same encodings in v9 to v14 shows how constants and special values are coded.
  Arm's v15 description fixes 68 source fields (zero for the AND/shift aliases and for NOP, BARRIER and the job
  signals, 1.0 for FADD_RSCALE, half 2.0 for FEXP.f16, the program counter for ADR). 60 of them are also fixed in the
  v9 to v14 description, and in each of those 60 the v15 value is the v9 to v14 byte with the ninth bit set. The other
  8 (NOP, BARRIER, DOORBELL, EUREKA, KABOOM, LD_GCLK, LD_VAR_FLAT_IMM, LD_VAR_BUF_FLAT_IMM) are 0x1C0 on v15 where
  v9 to v14 leave the field reserved as zero bits:

  | v9 to v14 byte | v15 9-bit value | Meaning |
  |---|---|---|
  | 0xC0 | 0x1C0 | small constant 0 (zero) |
  | 0xD0 | 0x1D0 | small constant 16 (1.0) |
  | 0xDC | 0x1DC | small constant 28 (half pair 0.0, 2.0) |
  | 0xFE | 0x1FE | special value 15 of the FAU page, with FAU page 3: the program counter (ADR fixes page 3 in both) |

  So for v15: a value with bit 8 set and bits 7:5 = 110 is small constant (bits 4:0), with bits 7:5 = 111 a special FAU
  value (bits 4:1 index within the page, bit 0 the word), exactly as in section 9.4 plus the ninth bit. The small
  constant table and the special FAU indices are unchanged (`small_constant_t`, `fau_special_index_page*_t` in
  [MaliShaderIsa.V15Enums.md](MaliShaderIsa.V15Enums.md)). Not settled by any fixed field: how registers r0 to r127,
  the last-use flag and uniforms are coded in the remaining values. The layout the above suggests (bit 8 clear:
  register in bits 6:0 with bit 7 last use; bit 8 set and bits 7:6 = 10: uniform) is an inference only (Needs a
  hardware test).
- The v15 NOP is `0x02A10000_01E000C0` plus the flow field (bits 61:58): source 0 = 0x1C0 (zero), opcode2 NOP (0) at bits
  20:16, opcode1 ZERO_OPERANDS (15) at bits 24:21, operands 0 at bits 52:51, subclass dst0 (1) at bits 54:53, major class
  misc (5) at bits 57:55, FAU page 0.
- Flow control moves to bits 61:58 and the FAU page to bits 63:62.
- The instruction class becomes a 3-bit major class at bits 57:55 (dst32_operands01 0, dst32_operands2 1,
  dst32_operands3 2, dst32_operands3cmp 3, dst32_operands4 4, misc 5, msg_group_a 6, msg_group_b 7) with sub-classes
  (`instruction_misc_subclass_t`, `instruction_msg_group_b_subclass_t`, `dst0_operands_t`, `dst64_operands_t` in
  [MaliShaderIsa.V15Enums.md](MaliShaderIsa.V15Enums.md)).
- Rounding modes gain round-to-odd (the `round_extended_m` enumeration).
- Register count: v9 to v14 keep the two-bit "register allocation" field of the shader program descriptor (bits 31:30
  of word 0: 0 = 64 per thread, 2 = 32 per thread; Mesa picks 32 when the shader uses at most 32 registers). v15 replaces
  it with a 5-bit register count at bits 24:20 of word 0, encoded as `count / 8 - 1` after rounding the count up to a
  multiple of 16 (16 to 128; Mesa uses at least 16, even for an empty shader). RUN_COMPUTE on v15 takes a "shader
  program pointer" with the same 5-bit count in bits 4:0 and the 32-byte-aligned address shifted right by 5 above it
  (see [MaliValhallCsf.md](MaliValhallCsf.md)).
- Preloads: the v15 shader program descriptor's 16-bit preload field (word 1 bits 15:0) is defined as enable bits for
  r0 to r15 (bit n enables rn), where v9 to v14 had r48 to r63, and the Vulkan driver for v15 fills it from the low 16
  bits of the shader's live-in register mask. So on v15 the hardware writes its preloaded values into r0 to r15. Which
  value lands in which of those registers is not given: the descriptor XML names only the bits, Kraid's preload table
  (r55 to r63, section 11.1) covers v9 to v14, and no compiler in Mesa generates v15 code yet. A hardware test that
  enables one bit at a time and stores r0 to r15 settles it (section 19).

### 9.7 Units and operand order

Mesa's internal unit numbering: 0 FMA, 1 CVT, 2 SFU (special functions, transcendentals), 3 V (varying), 4 LS
(load/store), 5 T (texture), 6 VT (varying+texture), 7 none. The companions group them as `fma`, `cvt`, `sfu` and `msg`.

Operand order differs from Bifrost for some operations: bitwise shift operations take (A, shift, B) and BLEND takes
(descriptor, coverage).

Resources (textures, samplers, buffers, images) are named by a 32-bit handle `(table << 24) | index` into the resource
tables of the shader's resource descriptor set, with table < 64. Driver tables 0 to 11 hold API resources; tables 60 to
63 are internal (Mesa uses table 61 for the IDVS varying buffers). When the resource table number is packed into small
fields, tables 60 to 63 fold to 12 to 15 (folded = table + 12 - 60).

LD_VAR_BUF and LD_VAR_BUF_IMM address the varying buffer by byte offset: the maximum offset is 256 bytes on v9 and v10 and
2048 bytes on v11 and later.

### 9.8 Constant pool and PC-relative data

Valhall programs can carry data after the instructions. Mesa places it at the first 128-byte boundary at or after the
end of the instructions plus 8 bytes, and reaches it through the program counter special value (page 3 index 15, the
address of the next instruction): an instruction at index i adds `pool_offset - (i + 1) * 8` to the PC.

### 9.9 Branches and calls

BRANCHZ and its variants compare a source with zero and branch by a signed 27-bit offset counted in instructions from the
next instruction. BRANCHZI branches to an absolute address taken from a source (used to call blend shaders and to
return from them). A blend shader call sequence (non-blend fragment shaders on v9+):

1. Write the return address into the blend link register r48: PC (next instruction) + 8, so the return lands after the
   call; or zero when the blend is the last thing the shader does (the blend shader then ends the thread).
2. BRANCHZI with "equal to zero" on a zero source to the blend descriptor's shader address.
3. The fixed-function blend path skips these two instructions (the BLEND instruction's branch offset of 16 bytes).

### 9.10 Behaviour checked on hardware by Mesa's tests (v9 to v15)

Kraid's hardware test suite (`compiler/kraid/hw_tests.rs`) runs single instructions on real GPUs and compares the result
with a CPU model. Its stated expectations are the only operation-level hardware facts in the sources:

- **LD_PKA hardware bug** (v9 to v15): a byte-lane load into lane b1 behaves as b0, and b3 as b2 (the byte lands in the
  wrong lane). Lanes b0, b2, h0, h1 and the full register work. Load into a full register and extract the byte with an
  ALU operation instead.
- **ST_CHECKED** (v12 and later): for every byte i of the value, the byte is written only if `offset + i < bound`;
  bytes past the bound are dropped and no fault is raised, including when `offset + i` wraps past 2^32 (tested with
  offset 0xFFFFFFFE). Widths 8, 16, 24, 32, 48, 64, 96 and 128 bits.
- **Precision**: FRCP has a maximum error strictly below 1 ulp (Arm's documentation, as quoted by the test); FRSQ is
  within 1 ulp; FSIN_TABLE and FROUND (all five rounding modes) are exact.
- **Removed forms**: 8-bit integer comparisons and other 8-bit lane forms exist only up to v10; 16-bit FROUND only up to
  v10; HADD was removed in v11 (the companions' architecture ranges show the same).
- **Operand limits**: IADD, ISUB and IMUL accept no `w1` (upper word) widening on source 0; saturating 64-bit IADD,
  ISUB and IMUL do not exist; IMUL.64 is a 32 x 32 to 64-bit multiply and its sources must carry a 32-bit widening
  swizzle (the plain 64-bit form is not supported).
- **CLZ.mask**: returns all ones only for an input of zero (CLZ of zero is 32).

## 10. Command submission

Not applicable to the instruction set. Shaders are referenced from renderer state, shader program and draw descriptors
and run by jobs or command streams; see [MaliMidgard.md](MaliMidgard.md), [MaliBifrost.md](MaliBifrost.md),
[MaliValhallJm.md](MaliValhallJm.md) and [MaliValhallCsf.md](MaliValhallCsf.md).

## 11. Rendering and compute state: the shader ABI

### 11.1 Preloaded registers (Bifrost and Valhall)

Before a shader starts, the hardware fills some registers. The renderer state / shader program descriptor has one
preload enable bit per value; the driver sets the bits matching the registers the shader reads.

Vertex shaders (and other geometry stages run as vertex jobs):

| Register | v6, v7 | v9 and later |
|---|---|---|
| r58, r59 | position result pointer (64-bit) | - |
| r59 | - | internal vertex index (used to address IDVS output buffers) |
| r60 | - | vertex ID |
| r61 | vertex ID | instance ID |
| r62 | instance ID | draw ID |
| r63 | - | view ID (multiview) |

Fragment shaders (all versions from v6):

| Register | Value |
|---|---|
| r57 | primitive ID |
| r58 | primitive flags: bit 0 set when the primitive is back-facing (more fields on v11 and later) |
| r59 | pixel position x, y as two 16-bit integers |
| r60 | cumulative coverage mask, bits 15:0 |
| r61 | bits 15:0 rasterizer coverage, bits 23:16 sample ID, bits 31:24 centroid ID |
| r62, r63 | frame argument (64-bit) |

On v9 and later, fragment shaders always preload r60 and r61 because the blend shaders they call expect them.

Compute shaders:

| Register | Value |
|---|---|
| r55 | local invocation ID x (bits 15:0) and y (bits 31:16) |
| r56 | local invocation ID z |
| r57, r58, r59 | workgroup ID x, y, z |
| r60, r61, r62 | global invocation ID x, y, z |

Preload enable bits (Bifrost renderer state; on Valhall one bit per register r48 to r63, see the Valhall item below): vertex: r58
and r59 (position result pointer low/high), r61 (vertex ID), r62 (instance ID); fragment: r57, r58, r59, r61 (one bit
covering sample mask and ID), and the coverage r60, which Mesa always enables; compute: one bit each for r55 to r62.
Notes: the fragment "sample ID" is read as `(r61 >> 16) & 0x1F` by Mesa; the front-facing test is
`(r58 & 1) == 0` (on v11 and later mask bit 0 first, as other bits are used); on Bifrost the preloaded vertex ID is
zero-based.

Blend shaders: source colour 0 in r0 to r3, source colour 1 (dual source) in r4 to r7, return address in r48, other
working registers r8 to r15 only. Calling a blend shader (a BLEND that may run one) clobbers r0 to r15 and r48 of the
caller, so nothing live across a BLEND may sit there. Blend shaders can read the caller's sample ID (r61) and coverage
(r60), so the caller must keep them intact. On v9 and later the blend shader may use 16 registers of the caller (the
blend arena).

Message preload (v7 only): the renderer state can ask the hardware to run up to two varying messages before the
fragment shader starts. Each preload slot holds a type (disabled, LD_VAR, VAR_TEX), the varying index, the register
format (f32 or f16) and, for LD_VAR, the component count, or for VAR_TEX the texture index, the skip flag and the
zero-LOD flag. The varying is interpolated at the sample position (usable in place of `.center` or `.sample` with
r61 as the sample source). The results arrive in r0 to r3 for the first preload and r4 to r7 for the second (register
`4 x slot + component`). Mesa enables this optimisation by default for every v7 fragment shader whose first block starts
with a suitable LD_VAR_IMM or VAR_TEX, and its conformance CI runs dEQP on v7 hardware (Mali-G52, `ci/deqp-panfrost-g52*`),
so this register placement is exercised on real chips. The packed descriptor layout is in
[MaliBifrost.Descriptors.md](MaliBifrost.Descriptors.md).

Preload bit numbering (v6, v7): within the 32-bit preload word, bit n (for n from 6 to 14) enables register r(48 + n),
the same mapping v9 uses for its 16-bit mask, with one exception: the fragment coverage (r60) is enabled by bit 7. The
bits are: compute 7 r55, 8 r56, 9 to 11 r57 to r59, 12 to 14 r60 to r62; vertex 10 r58, 11 r59, 13 r61, 14 r62; fragment
7 coverage (r60), 9 r57, 10 r58, 11 r59, 13 r61. Bit 6 is named "PC" in all three layouts; by the mapping it would load
r54, but no driver sets it and no source says what value it loads (Open gaps). The uniform count sits at bits 21:15 of the
same word, and the vertex form also carries a 2-bit warp limit in bits 1:0 (0 none, 1 to 3 limit 2, 4, 8 warps; see
[MaliBifrost.Descriptors.md](MaliBifrost.Descriptors.md)).

Descriptor fields that come from the compiler:

- **Midgard**: uniform count (push words / 4), work register count, floating-point mode, "shader reads tile buffer",
  force early-Z. Push uniforms on Midgard live in registers (section 5.1), at most 16 vec4 (64 words).
- **Bifrost**: uniform count in 64-bit FAU slots (`ceil(words / 2)`), preload bits, register allocation (32 or 64),
  "wait on dependency slot 6/7 before the first clause" (from the first clause's waits), message preload 1 and 2, the
  secondary shader for IDVS.
- **Valhall**: as Bifrost minus the clause waits and message preloads (the preload bits sit in the shader program
  descriptor as a 16-bit mask whose bit n enables r(48 + n) on v9 to v14), plus the IDVS position and varying shaders;
  the register allocation (v9 to v14) or register count (v15, also in the compute program pointer) as in section 9.6.
- Mesa pushes at most 128 x 32-bit words; the FAU holds 64 x 64-bit slots.

### 11.2 Midgard ABI

- Vertex ID and instance ID are read as attributes 16 and 17 through the attribute load path.
- Fragment output: the colour to write is in r0; depth in r1.x, stencil in r1.y, the render target index in r1.z; r1.w
  holds the blend shader return address. Dual-source blending takes the second colour in r2.
- The writeout argument `(render_target << 8) | sample`, or 0xFF for a depth/stencil-only write, goes in r1.z: Mesa writes
  it with a SADD move of an inline immediate in the writeout bundle itself. In the same bundle a VADD writes r1.w: in an
  ordinary fragment shader `r31.x + 0` (an integer add with inline immediate 0), in a blend shader the r1.w value the
  blend shader received, so that the writeout returns to the caller. r0 (colour), r1.x (depth) and r1.y (stencil) must
  be fully written by the time the writeout bundle runs.
- No other operation in a writeout bundle may write r1: any r1 write there is interpreted as writeout state (for
  example an r1.x write becomes the fragment depth).
- Blend shaders use at most 8 registers and may clobber r0 to r3.
- v4 has no LD_TILEBUFFER: read the tile buffer with LD_SPECIAL_32F/16F selector 1 (converted colour) or LD_SPECIAL_32U
  selector 16 (raw data), with index_reg 7. On every Midgard, LD_SPECIAL_32U selector 96 reads the input sample mask and
  selector 97 the sample ID. No source names other selector values (Open gaps).

### 11.3 Varying and attribute linkage

Midgard:

- Vertex shaders store varyings with ST_VARY through attribute descriptors in the secondary table; fragment shaders load
  them with LD_VARY (interpolation parameters in the offset field, section 7.6). Attributes are read with LD_ATTR through
  the primary table.
- Some fragment inputs are special: position (gl_FragCoord), point coordinate and front-facing are computed by the
  hardware from special descriptors rather than from memory. Point coordinates may replace texture coordinate varyings
  depending on rasterizer state.

Bifrost:

- Vertex shaders store with LEA_ATTR (address plus conversion descriptor in three registers) followed by ST_CVT. Fragment
  shaders read with LD_VAR / LD_VAR_IMM (interpolated) and LD_VAR_FLAT, and read special values (point coordinate,
  fragment coordinate, front facing) with LD_VAR_SPECIAL. Attributes use LD_ATTR / LD_ATTR_IMM.
- Conversion between the memory format and the register format only works int to int and float to float.

Valhall (IDVS, index-driven vertex shading):

- The vertex shader is compiled into a position shader and a varying shader (v9 to v11 compile two specialised variants;
  v12 and later can use one program that tests the shader output mask special value, page 3 index 4). Outputs are
  written as plain stores (STORE with LEA_BUF) into hardware-managed buffers: position and the "attribs" values (point
  size, layer, viewport, primitive ID) into the position FIFO (resource table 61, index 0), generic varyings into the
  varying buffer (table 61 index 0 up to v11, index 1 on v12 and later). The buffer index is the internal vertex index
  preload (r59) plus `view_index x stride` (stride 4 for generic varyings, 4 or 8 for the position FIFO depending on
  whether the extended FIFO format is used), plus 4 for the attribs section. Stores to generic varyings use the
  "stream" cache hint (ESTREAM), position and attribs the "internal stream" hint (ISTREAM).
- The extended FIFO format is needed when the shader writes point size, layer, viewport or other extended values, or
  writes per-view outputs; the point-size store is tagged specially so the driver can patch it out when not drawing
  points.
- Generic varyings are packed in order: each slot aligned to the next power of two of its size (components x bytes), the
  total under 4096 bytes. Supported types are 32-bit float, uint and int, and 16-bit float, uint and int, 1 to 4
  components.
- Fragment shaders read generic varyings with LD_VAR_BUF / LD_VAR_BUF_IMM, which carry the byte offset and format in the
  instruction (maximum offset in section 9.7), or with LD_VAR through attribute descriptors when that does not fit.
- Special varyings: position (1), point size (2), point coordinate (3), front facing (4), fragment coordinate (5) are
  Mesa's numbering for the special slots handled by descriptors or LD_VAR_SPECIAL.

## 12. Display

Not applicable.

## 13. Video and other engines

Not applicable. (The Ethos-U NPU is unrelated; see [EthosU.md](EthosU.md).)

## 14. Interrupts

Not applicable to the instruction set. Faults raised by bad shader code (INSTR_INVALID_PC, INSTR_INVALID_ENC,
INSTR_BARRIER_FAULT and so on) are reported through the job or command stream fault status described in the per-family
documents.

## 15. Power, clocks, thermal, reset

Not applicable to the instruction set.

## 16. Quirks and workarounds

| Chip / condition | Quirk | Workaround |
|---|---|---|
| T600 (0x600), T620 (0x620) | BROKEN_BLEND_LOADS: typed (format-converting) tile buffer loads are broken (Arm issues 10607 and 10632) | load raw data and unpack the format in shader code |
| T600, T620, T720, T760 (0x750) | NO_UPPER_ALU: the writeout tags 12 to 15 raise INSTR_INVALID_ENC | use tags 8 to 11 for writeout and tile-wait bundles |
| T720, T820, T830 | INTERPIPE_REG_ALIASING | texture inputs come from r26/r27 and outputs go to r0/r1 instead of r28/r29 |
| T860, T880 | none | |
| v4 (T600, T620, T720) | textureLod ignores the sampler's minimum/maximum LOD and LOD bias | apply bias and clamp in the shader before the sample |
| v4 | no LD_TILEBUFFER | LD_SPECIAL with selector 1 for converted colour, 16 for raw tile data |
| Midgard, any | a program ending on a 16 MiB boundary faults | pad with 16 zero bytes |
| Midgard, any | unconditional extended branch unreliable | conditional extended branch with "always" |
| Midgard, any | texelFetch needs a sampler | bind a sampler at index 0 |
| G71 (v6, minor < 2) | NO_FP32_TRANSCENDENTALS; no FRCP_FAST | approximation sequences |
| all v6; v7 with minor < 2 | LIMITED_CLPER | use the old CLPER form (CLPER_OLD) |
| Bifrost, any | first tuple must set reg2 = reg3 when it uses one of slots 2/3 | encoder rule |
| v6 | no register allocation field and no first-clause slot 6/7 wait bits in the renderer state | 64 registers always; put a NOP clause first when the first real clause needs a slot 6/7 wait (section 8.3) |
| Bifrost, any | prefetch of 128 bytes past the last clause | pad with zeros |
| Bifrost, any | DISCARD behaves like a message instruction | schedule as one |
| Bifrost G72 and later | temporaries cannot be swizzled freely | see section 8.5 |
| Bifrost, any | ATEST coverage must come from a register (r60) | do not feed it from a temporary |
| Valhall, any | an all-zero program raises an encoding fault | keep empty programs empty |
| Valhall, any | an instruction without a destination with write width 0 raises an encoding fault | the destination byte is fixed at 0xC0 (section 9.1) |
| v9 to v15 | LD_PKA into byte lane b1 or b3 writes lane b0 or b2 instead (Kraid hardware test) | load the full register and extract with ALU code |
| v9 to v11 | the zero constant uses FAU bandwidth | count it against the 64-bit limit (section 9.5) |
| Valhall, any | blend shaders and fragment shaders share one 4 GiB region; blend entry 16-byte aligned | place them in one code heap (section 4) |

## 17. Kernel-to-user interface

Nothing ISA-specific. Shader binaries are ordinary buffer objects allocated executable through the panfrost (job
manager) or panthor (command stream) DRM drivers; see the per-family documents.

## 18. Implementation checklist

1. **Disassembler first** for each family, driven by the companion tables. Test with programs produced by Mesa's
   compiler (dump them with the Mesa debug options on a host build) and compare text output. For Bifrost, check every
   one of the 14 word formats and all clause sizes 1 to 8; for Valhall, every instruction class.
2. **Assembler and encoder** with round-trip tests: encode, decode, compare. Add truncation and bit-flip tests: every
   decoder must reject or survive a corrupted word without reading out of bounds.
3. **Minimal programs** under the driver: a compute shader that writes a constant to a buffer (Midgard: one ALU bundle
   plus one store; Bifrost: one clause with a STORE and flow `end`; Valhall: a STORE with flow `end`). Check the result
   buffer.
4. **Preloads**: compute shader that stores the local and global invocation IDs; vertex shader that stores vertex and
   instance IDs.
5. **Dependencies**: a load followed by a use with the scoreboard slot/wait set, then deliberately without it to see
   that the test detects stale data.
6. **Fragment path**: a shader that writes a constant colour (Midgard writeout loop, Bifrost/Valhall BLEND or ST_TILE with
   the slot 6/7 waits and ATEST). Then varyings (LD_VAR / LD_VAR_BUF), then textures.
7. **Control flow**: divergent if/else and loops with the reconvergence rules; compare against a CPU reference.
8. **Blend shaders** and the blend call ABI, then IDVS on Valhall.
9. Run conformance suites (dEQP-GLES, dEQP-VK) once the API drivers exist; fix any encoding the GPU rejects with
   INSTR_INVALID_ENC.
10. **Per-instruction hardware tests** in the style of Mesa's Kraid suite (section 9.10): run one instruction over
    curated inputs (signed zeros, infinities, NaNs with payloads, subnormals, ulp neighbours, integer boundaries) and
    compare with a CPU model at the documented precision. Run the "Needs a hardware test" items of section 19 at the same
    time.
11. **v15** last: encode the known constant and special sources (section 9.6) first, then settle the register/uniform
    source coding and the preload register assignment with the experiments in section 19 before compiling real shaders.

## 19. Open gaps

Second pass, December 2026: every item below was searched for in the parts of Mesa the first pass had not read (Kraid's
hardware tests, FAU model and encoder, the genxml descriptor layouts, the Vulkan driver, the Midgard and Bifrost
compiler passes), in the Rockchip vendor Mali kbase drivers, in Arm's public documents and on the linux-kernel mailing
list. A third, checking pass the same month re-read every source cited for the second pass's additions and searched
linux-firmware and the other reference trees again (it added the v15 architecture minors). Each entry says what is
unknown and the experiment that settles it. "Write a test shader" means: a compute job
(or fragment job where stated) built from raw words, as Kraid's raw test builder does, that stores the registers in
question to a buffer the CPU reads back.

### Not needed by a driver (no public source; a driver works without it)

Each of these is a value no compiler or driver emits; leaving it out (writing zero, or not using the feature) gives a
complete driver. They are listed so that a disassembler can flag them and so that the experiment is on record.

- **Midgard ALU control word bits 16, 18, 20, 22, 24.** Write zero; every compiled program does. Experiment (T760 or
  T860): take a bundle with VMUL, SADD, VADD, SMUL and VLUT all enabled and set one of these bits at a time. Outcomes:
  an INSTR_INVALID_ENC fault (reserved); unchanged results (ignored); a change in the result of the neighbouring unit
  (bit 2k sits just below the enable bit of unit k, so a per-unit modifier is the obvious candidate).
- **Midgard tags 6 and 7.** Never used. Experiment: point the renderer state at a one-quadword bundle with tag 6 (then
  7) followed by a store; a fault means invalid, otherwise compare the bundle's effect with the texture and load/store
  forms.
- **Midgard texture word bits 36:35 and 67:60, and the 13 bits after the writeout opcode.** Write zero. Experiment: set
  each bit in a texture fetch of a known texture and compare the texels, mask and fault status.
- **Midgard extended branch inputs 1 to 3** (section 7.5). Drivers branch on one condition, input 0, with
  `cond = v * 0x5555`. Experiment: write r31.x and r31.w with all 16 combinations of the two compare results each,
  branch with `cond` = 1 << i for i = 0 to 15, and record which combinations take the branch.
- **Midgard LD_SPECIAL selectors other than 1, 16, 96, 97** and **PACK/UNPACK_COLOUR format fields.** Colour conversion
  is done with ALU code instead. Experiment: on a fragment job with a known tile buffer, sweep the 9-bit selector of
  LD_SPECIAL_32U and record the values returned or the fault; for PACK/UNPACK, sweep the 22-bit specifier field by
  field with a known colour and compare against the pixel-format encoding of [MaliMidgard.md](MaliMidgard.md).
- **Bifrost job_management message type** of DOORBELL and EUREKA (KABOOM is type 14, "job"). Job-chaining
  instructions that Mesa marks unused; Arm's description has no clause message types. Experiment (G52): a clause with
  EUREKA and message type 14, then 15, then 11; the value that does not fault (INSTR_INVALID_ENC) is the type.
- **Bifrost M1 = 6, M2 = 1 versus 3, and the hardware arithmetic of "lohi"** (section 8.6). An encoder needs only
  M1 = 0, 4 and 8 to 15. Experiment: a clause whose constant pair is a branch target or address, encoded once with each
  marker, run at two load addresses; the difference between the results gives the relocation each marker applies.
- **Bifrost pixel-index sample value 128** ("mega sample"). Experiment: LD_TILE with sample 128 on a 4x MSAA target
  with distinct sample values; compare with samples 0 to 3 and 255.
- **Bifrost and Valhall preload bit 6** ("PC" in Mesa's descriptor layout, register r54 by the bit mapping). No driver
  sets it. Experiment: enable it in a compute shader that stores r54; a value equal to the shader's start address or
  its descriptor address identifies it.
- **Valhall small constant 21 on v11 and later** (0x272428E0, "kvgf"): its value is exact and usable; only its intended
  purpose is unknown. Nothing to test.

### No public source

- **v15 product details**: which architecture minor (8 or 14, the two that linux-firmware ships firmware for) belongs to
  which of G2-Ultra, G2-Premium and G2-Pro, their revision numbers, and their 64-bit GPU_ID values. The instruction set
  is chosen by architecture major 15 alone, and the firmware file follows from the minor read from GPU_ID, so a driver
  does not need the table; reading GPU_ID on a G2 board settles it.

### Needs a hardware test (a source documents the expected behaviour)

- **Valhall and v15 program start alignment** (section 4): the encoding implies 8 bytes (16 for blend shaders) and
  every driver uses 128. Experiment (G610, then G925): run a shader placed at offsets 8, 16, 32 and 64 from a 128-byte
  boundary; a fault or wrong result at some offset gives the real requirement.
- **v15 register, last-use and uniform source coding** (section 9.6). The constant and special encodings are fixed by
  Arm's description; the rest is inferred. Experiment (any G2): MOV.i32 from source values 0x000 to 0x0FF and 0x100 to
  0x1BF into r0, with known values in r0 to r127 and a known uniform page, storing r0 after each; the map from value to
  result shows which values are registers (and whether bit 7 is last use: a register read with it set should still
  return the value), and which are uniforms.
- **v15 preload register assignment** (section 9.6): the descriptor names r0 to r15. Experiment: a compute shader with a
  single preload bit n set (n = 0 to 15) that stores r0 to r15; with a known dispatch (workgroup 4 x 2 x 1, grid 3 x 2 x 1)
  the stored values identify each preloaded value (local ID, workgroup ID, global ID); repeat for vertex and fragment
  jobs.
- **v15 warp size**: Mesa reports 16 for every architecture from v9 on. Experiment: a compute shader storing the lane ID
  special value (page 3 index 1) for 64 invocations; the largest lane ID plus one is the warp size.
- **Bifrost DISCARD.f32 placement**: documented to fault with INSTR_INVALID_ENC unless scheduled as a message
  (section 8.3); the cause is not known. The rule is safe; confirming it needs only a clause with DISCARD.f32 next to
  another message instruction.
- **Bifrost clause with two pc_hi constants in one pair** (M1 = 5, section 8.6): derived from the decoder table, never
  emitted by Mesa. Experiment: two branch targets in one constant pair, at two load addresses.
- **v6 first-clause waits through a leading NOP clause** (section 8.3): derived from the header semantics. Experiment
  (G71 or G72): a fragment shader whose first clause performs ATEST with and without the leading NOP clause, drawing
  overlapping primitives; wrong depth/colour ordering without it confirms the need.
- **Midgard 8-bit ALU mode swizzles** (section 7.3): only the disassembler's model exists. Experiment (T860): an 8-bit
  `iadd` of a register holding bytes 0 to 15 with zero, once per expand mode and with swizzles 0xE4 and 0x1B; the stored
  result shows which bytes each selector picks.
- **Midgard inline immediates in 8-bit and 64-bit modes** (section 7.3). Experiment: `iadd` in each mode with immediate
  0x8001 and source zero; the stored lanes show sign or zero extension and replication.

### Not covered by this document

- None of the companion encodings or the rules here have been checked on hardware in this project; they come from Mesa,
  Arm's machine-readable descriptions and Mesa's own hardware tests (section 9.10). The v15 encodings in particular come
  only from Arm's description; the comparison of fixed fields in section 9.6 is the only cross-check made.
- Utgard (Mali-400/450) shader instruction sets are in [MaliUtgard.md](MaliUtgard.md).
- Instruction semantics (exact rounding, NaN and denormal behaviour of each operation, transcendental precision) are
  given by mnemonic and modifiers, by the helper-operation notes of section 8.9 and by the measured results of
  section 9.10, not specified operation by operation. Arm publishes no operation-level ISA reference for these GPUs; the
  way to obtain the rest is the per-instruction hardware test of checklist step 10.
