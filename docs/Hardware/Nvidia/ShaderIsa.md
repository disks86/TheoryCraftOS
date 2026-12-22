# NVIDIA shader instruction sets (NV50 to Blackwell, as Mesa emits them)

This document describes the machine code that runs on NVIDIA streaming multiprocessors (SMs) from the G80 to Blackwell, as far as
the open-source compilers in Mesa know it: the old nv50_ir "codegen" compiler used by the Gallium driver, and NAK, the Rust compiler
used by the NVK Vulkan driver. It gives the instruction framing of each generation (instruction size, scheduling and control words,
dependency barriers), the register files and their encodings, the operand forms (register, constant buffer, immediate, uniform
register), every opcode and modifier field that Mesa encodes, the shader program header (SPH) that precedes every graphics shader,
the attribute and system-value address spaces, the constant-buffer conventions of the drivers and the latency rules a scheduler must
honour. It is written so that a compiler back end, an assembler or a disassembler can be built from it.

The per-instruction bit tables are long and are kept in companion files:

| File | Contents |
|---|---|
| [ShaderIsa.Nv50Tesla.md](ShaderIsa.Nv50Tesla.md) | NV50/G80 to GT21x encodings (codegen) |
| [ShaderIsa.Nv50Envydis.md](ShaderIsa.Nv50Envydis.md) | The complete NV50/G80 to GT21x decoding tables of envytools' disassembler, including the forms codegen never emits |
| [ShaderIsa.Sm20Fermi.md](ShaderIsa.Sm20Fermi.md) | SM 2.x Fermi encodings, also used by SM 3.0 Kepler GK10x (NAK and codegen) |
| [ShaderIsa.Sm32Kepler.md](ShaderIsa.Sm32Kepler.md) | SM 3.2/3.5/3.7 Kepler GK110/GK208/GK20A/GK210 encodings (NAK and codegen) |
| [ShaderIsa.Sm50Maxwell.md](ShaderIsa.Sm50Maxwell.md) | SM 5.x Maxwell and SM 6.x Pascal encodings (NAK and codegen) |
| [ShaderIsa.Sm70Volta.md](ShaderIsa.Sm70Volta.md) | SM 7.0 and later 128-bit encodings: Volta, Turing, Ampere, Ada, Hopper, Blackwell (NAK and codegen) |
| [ShaderIsa.ProgramHeader.md](ShaderIsa.ProgramHeader.md) | Every field of SPH version 3 and version 4 |
| [ShaderIsa.Latencies.md](ShaderIsa.Latencies.md) | Latency categories and RAW/WAR/WAW tables for Turing, Ampere/Ada and Blackwell |

Related documents: the 3D and compute classes that load and launch shaders are in [NV50Tesla.md](NV50Tesla.md),
[NVC0Fermi.md](NVC0Fermi.md), [NVE0Kepler.md](NVE0Kepler.md), [MaxwellPascal.md](MaxwellPascal.md) and
[TuringAndLater.md](TuringAndLater.md); the pre-programmable NV30/NV40 fragment and vertex programs are in [NV30NV40.md](NV30NV40.md);
the channel and memory machinery is in [MemoryAndFifo.md](MemoryAndFifo.md); Tegra parts in [Tegra.md](Tegra.md). The Falcon
micro-controllers ([Falcon.md](Falcon.md)) run a different instruction set that is not covered here.

## 1. Scope and identification

### 1.1 Generations

The shader model ("SM", NVIDIA's compute capability times ten) selects the encoder. Mesa derives it from the chipset id read from
PMC_BOOT_0 (see [MemoryAndFifo.md](MemoryAndFifo.md) and [VideoBios.md](VideoBios.md) for chip identification):

| Chipset id | Family | SM | Instruction word | Scheduling information | NAK encoder | Codegen emitter |
|---|---|---|---|---|---|---|
| 0x50, 0x84-0xaf | G80, G84-G98, GT200, GT21x, MCP7x | 1.0-1.3 | 32-bit short and 64-bit long | none (hardware interlocks) | not supported | NV50 |
| 0xc0, 0xc8 | GF100, GF110 | 2.0 | 64-bit | none (hardware interlocks) | sm20 | NVC0 |
| 0xc1-0xdf except 0xc8 | GF104, GF106, GF108, GF114, GF116, GF117, GF119 | 2.1 | 64-bit | none | sm20 | NVC0 |
| 0xe0-0xe9 | GK104, GK106, GK107 (Kepler A) | 3.0 | 64-bit | one 64-bit scheduling word per 7 instructions | sm20 encodings, Kepler framing | NVC0 |
| 0xea-0xef | GK20A (Tegra K1) | 3.2 | 64-bit | one scheduling word per 7 instructions | sm32 | GK110 |
| 0xf0-0x10f | GK110, GK110B, GK208, GK208B, GK210 (Kepler B) | 3.5 (3.7 for GK210, not distinguished by Mesa) | 64-bit | one scheduling word per 7 instructions | sm32 | GK110 |
| 0x110-0x11f | GM107, GM108 | 5.0 | 64-bit | one 64-bit control word per 3 instructions | sm50 | GM107 |
| 0x120-0x12a | GM200, GM204, GM206 | 5.2 | 64-bit | per 3 instructions | sm50 | GM107 |
| 0x12b-0x12f | GM20B (Tegra X1) | 5.3 | 64-bit | per 3 instructions | sm50 | GM107 |
| 0x130-0x131 | GP100 | 6.0 | 64-bit | per 3 instructions | sm50 | GM107 |
| 0x132-0x13a | GP102-GP108 | 6.1 | 64-bit | per 3 instructions | sm50 | GM107 |
| 0x13b-0x13f | GP10B (Tegra X2) | 6.2 | 64-bit | per 3 instructions | sm50 | GM107 |
| 0x140-0x14a | GV100 | 7.0 | 128-bit | in every instruction | sm70 | GV100 |
| 0x14b-0x15f | GV11B (Tegra Xavier) | 7.2 | 128-bit | in every instruction | sm70 | GV100 |
| 0x160-0x16f | TU10x, TU11x | 7.5 | 128-bit | in every instruction | sm70 | GV100 |
| 0x170-0x171 | GA100 | 8.0 | 128-bit | in every instruction | sm70 | GV100 |
| 0x172-0x17a, 0x17c-0x17f | GA10x | 8.6 | 128-bit | in every instruction | sm70 | GV100 |
| 0x17b | GA10B (Tegra Orin) | 8.7 | 128-bit | in every instruction | sm70 | GV100 |
| 0x180-0x18f | GH100 | 9.0 | 128-bit | in every instruction | sm70 | none |
| 0x190-0x19f | AD10x | 8.9 | 128-bit | in every instruction | sm70 | GV100 |
| 0x1a0-0x1af | GB10x | 10.0 | 128-bit | in every instruction | sm70 (SM100 variants) | none |
| 0x1b0 and up | GB20x | 12.0 | 128-bit | in every instruction | sm70 (SM100 and SM120 variants) | none |

Notes:

- Mesa uses one encoder for SM 2.0 and SM 2.1.
- Kepler A (SM 3.0) reuses the Fermi instruction encodings unchanged and adds scheduling words; Kepler B (SM 3.2 and later) changed
  the encoding of almost every instruction.
- Maxwell and Pascal share one encoding. SM 6.x adds half-precision and a few new instructions in the same format.
- Volta introduced the 128-bit encoding that all later chips use. Turing added the uniform datapath (NAK enables it for SM >= 7.3; the
  only such chips Mesa maps below SM 8.0 are Turing, SM 7.5); Blackwell (SM 10.0) widened the uniform register fields and moved
  several opcodes; SM 12.0 dropped the yield
  and register-reuse control bits.
- The GV100 codegen emitter is used for every chip from 0x140 that the Gallium driver accepts: the Gallium winsys and screen accept
  chipset families 0x140 (Volta), 0x160 (Turing), 0x170 (Ampere) and 0x190 (Ada), but not 0x180 (Hopper) or Blackwell. The emitter
  uses the Volta encodings for all of them, never the uniform datapath, and switches only the memory-ordering field of loads, stores
  and atomics to the Ampere form for chipsets 0x170 and above (6.5); Gallium leaves the GPU-family specifics to the 3D class code
  (see [TuringAndLater.md](TuringAndLater.md)). The Volta encodings therefore execute unchanged on Turing, Ampere and Ada; the
  uniform datapath, the Ampere memory-ordering form and the newer instructions of the NAK tables are additions that a Volta-only
  encoder simply never uses. Code from it is correct on those chips but leaves the uniform datapath idle.

Mesa's mapping also covers the pre-Fermi parts: chipset 0x50 is SM 1.0, 0x80-0x9f SM 1.1, 0xa0-0xa2 (GT200) SM 1.3 and 0xa3-0xaf SM
1.2. GF110 (0xc8) is SM 2.0 although its neighbours are SM 2.1, and GH100 (0x180) is SM 9.0 although its chipset number lies between
Ampere and Ada. NAK groups the models as Fermi (2.x), Kepler A (3.0, 3.1), Kepler B (3.2-3.9), Maxwell (5.x), Pascal (6.x), Volta
(7.0-7.2), Turing (7.3-7.9), Ampere (8.0-8.8), Ada (8.9), Hopper (9.x), Blackwell A (10.x) and Blackwell B (12.x).

### 1.2 Per-SM resources

The limits the drivers assume per SM (`src/nouveau/winsys/nouveau_device.c`). They bound occupancy (section 5.1) and the shared memory
configurations a QMD or 3D class may select:

| SM | Max warps per SM | Max workgroups per SM | SMs per TPC | Shared memory configurations (KiB per SM) |
|---|---|---|---|---|
| 1.0, 1.1 | 24 | 8 | 1 | 16 |
| 1.2, 1.3 | 32 | 8 | 1 | 16 |
| 2.0, 2.1 | 48 | 8 | 1 | 16 or 48 (`SET_L1_CONFIGURATION`) |
| 3.0, 3.2, 3.5 | 64 | 16 | 1 | 16, 32 or 48 (QMD L1 configuration) |
| 3.7 | 64 | 16 | 1 | 80, 96 or 112 (unused by Mesa, which treats GK210 as 3.5); at most 48 KiB per workgroup |
| 5.0, 5.3, 6.0, 6.2 | 64 | 32 | 1 (2 on GP100, chipset 0x130) | 64 |
| 5.2, 6.1 | 64 | 32 | 1 | 96 |
| 7.0, 7.2 | 64 | 32 | 2 | 0, 8, 16, 32, 64, 96 |
| 7.5 | 32 | 16 | 2 | 32, 64 |
| 8.0, 8.7 | 64 (8.7: 48) | 32 (8.7: 16) | 2 | 0, 8, 16, 32, 64, 100, 132, 164 |
| 8.6 | 48 | 16 | 2 | 0, 8, 16, 32, 64, 100 |
| 8.9 | 48 | 24 | 2 | 0, 8, 16, 32, 64, 100 |
| 9.0 | 64 | 32 | 2 | 0, 8, 16, 32, 64, 100, 132, 164, 196, 228 |
| 10.0 | 64 | 32 | 2 | 0, 8, 16, 32, 64, 100, 132, 164, 196, 228 |
| 12.0 | 48 | 24 | 2 | 0, 8, 16, 32, 64, 100 |

Every chip from Volta (chipset 0x140) on has two SMs per TPC; before that only GP100 does.

GK210 (SM 3.7) differs from GK110 (SM 3.5) only in its resources, not in its instruction set: NVIDIA's Kepler Tuning Guide
(CUDA 10.2 archive, sections on GK210) gives a register file twice as large as GK110's (131072 32-bit registers per SM instead
of 65536, so a 63-register, 256-thread workgroup reaches 64 resident warps instead of 32), 64 KiB more shared memory in each
shared/L1 split (112, 96 or 80 KiB), and an unchanged 48 KiB limit per workgroup. The CUDA C Programming Guide (10.2, section
3.1.2) states that SM 3.5 binary code runs unchanged on SM 3.7, so the SM 3.2 encodings of
[ShaderIsa.Sm32Kepler.md](ShaderIsa.Sm32Kepler.md) apply. A driver that treats GK210 as SM 3.5, as Mesa does, is correct but
leaves half the register file and the extra shared memory unused.

### 1.3 Programs

A graphics program in memory is the shader program header (section 11.1) followed immediately by the instructions. A compute program
has no header: its parameters (register count, shared and local memory sizes, barrier count, constant buffers) are in the queue
meta-data (QMD) described in [MaxwellPascal.md](MaxwellPascal.md) and [TuringAndLater.md](TuringAndLater.md). NV50 has no header at
all: the equivalent parameters are 3D-class methods (see [NV50Tesla.md](NV50Tesla.md)).

## 2. Sources

All facts were taken from these files; nothing was copied from them. Mesa commit 3a97c266f80c1b2851ef3390827b0e915b8802db
(27.0.0-devel), Linux commit 21eda3ea57c561749b61dfd15776c6da0dd9dc74 (7.4-rc7).

Mesa, NAK (`src/nouveau/compiler/nak/`):

- `sm20.rs`, `sm32.rs`, `sm50.rs`, `sm70.rs`, `sm70_encode.rs`: encoders, register-file sizes, CRS sizing, fixed latencies.
- `sm30_instr_latencies.rs`: Kepler scheduling bytes, Kepler latencies, Kepler framing.
- `sm75_instr_latencies.rs`, `sm80_instr_latencies.rs`, `sm120_instr_latencies.rs`: latency categories and tables.
- `calc_instr_deps.rs`: scoreboard assignment, delay calculation, Kepler texture-queue barriers.
- `sph.rs`: shader program header writer. `ir.rs`: register files, `has_fixed_latency`, I/O address bookkeeping, `InstrDeps`.
- `api.rs`, `from_nir.rs`: shader info, fragment outputs, attribute and system-value usage.
- `src/nouveau/compiler/nak.h`, `nak_private.h`, `nak_nir.c`: shader info returned to the driver, NIR-level system values and attribute
  addresses.
- `src/nouveau/compiler/latencies/sm100/*.csv`, `latencies/lat_rs_gen.py`: Blackwell latency matrices and their meaning.

Mesa, headers and drivers:

- `src/nouveau/headers/nvidia/classes/cla097sph.h` (SPH version 3), `clc797sph.h` and `clcb97sph.h` (SPH version 4).
- `src/nouveau/vulkan/nvk_shader.c`, `nvk_cmd_buffer.h`, `nvk_private.h`, `nvk_descriptor_types.h`: program upload, alignment, root
  descriptor table.
- `src/nouveau/winsys/nouveau_device.c`: chipset to SM mapping, warps and workgroups per SM, SMs per TPC, shared-memory
  configurations.
- `src/nouveau/vulkan/nvk_physical_device.h`: minimum constant-buffer alignment. `src/util/rust/bitview.rs`: split-field rule.
- `src/nouveau/compiler/nak_nir.c`, `nak_nir_lower_vtg_io.c`: system-register field layouts.
- `src/nouveau/compiler/nak/qmd.rs`: QMD writer (described in the GPU-family documents).

Mesa, Gallium codegen (`src/gallium/drivers/nouveau/codegen/`):

- `nv50_ir_emit_nv50.cpp`, `nv50_ir_emit_nvc0.cpp`, `nv50_ir_emit_gk110.cpp`, `nv50_ir_emit_gm107.cpp`, `nv50_ir_emit_gv100.cpp`
  and `.h`: emitters; link-time fixups.
- `nv50_ir_sched_gm107.h`, `nv50_ir_target_gm107.cpp`, `nv50_ir_target_nvc0.cpp`, `nv50_ir_target_nv50.cpp`: scheduling rules, file
  sizes, latencies.
- `nv50_ir_target.cpp`: relocation; `nv50_ir.h`: interpolation mode values; `nv50_ir_driver.h`: driver interface.
- `lib/gf100.asm`, `lib/gk104.asm`, `lib/gk110.asm`, `lib/gm107.asm` and the generated `.asm.h`: built-in library routines.
- `src/gallium/drivers/nouveau/nvc0/nvc0_context.h`, `nvc0/nvc0_program.c`, `nv50/nv50_context.h`, `nv50/nv50_program.c`: driver
  constant-buffer layouts, program placement. `src/gallium/winsys/nouveau/drm/nouveau_drm_winsys.c`: chipsets the Gallium driver
  accepts.

Linux (`drivers/gpu/drm/nouveau/nvkm/engine/gr/`): `gf100.c`, `gf100.h`, `gm107.c`, `gp100.c`, `gv100.c` (and the per-chip files
that select these functions, such as `gk104.c`, `gp102.c`, `tu102.c`, `ga102.c`): SM warp and global error reporting, TPC exception
status and the exception-enable writes.

Sources other than mainline Mesa and Linux (each fact taken from them is marked with the source where it is used; they may
disagree with mainline, and where they do the text says which one the mainline driver follows):

- nvgpu, NVIDIA's Tegra kernel driver (`reference/nvgpu`): the generated register headers
  `drivers/gpu/nvgpu/include/nvgpu/hw/{gk20a,gm20b,gp10b,gv11b,gv100}/hw_gr_*.h` (SM error, report-mask, debugger, SM_CFG and
  SM_ARCH registers with field names), and `gm20b/gr_gm20b.c`, `gv11b/gr_gv11b.c` (the report masks NVIDIA's own driver
  programs). Used in section 14.
- NVIDIA open GPU documentation (`reference/nvidia-open-gpu-doc`): `Shader-Program-Header/Shader-Program-Header.html`
  ("Shader Program Header Specification", last updated 2015-05-18; field semantics of SPH version 3) and
  `classes/compute/cl90c0.h`, `cla0c0.h` (local-memory methods). Used in sections 9 and 11.1.
- envytools (`reference/envytools`): `rnndb/graph/gf100_shaders.xml` (reverse-engineered SPH names),
  `rnndb/graph/gf100_compute.xml` and `gk104_compute.xml` (local-memory and call-stack methods),
  `envydis/g80.c`, `gf100.c`, `gk110.c`, `gm107.c` (disassembler tables: system-register names, the full G80 ISA),
  `docs/hw/graph/fermi/cuda/isa.rst` (Kepler scheduling bytes and dual issue). Used in sections 5.3, 6.1, 6.3, 9 and 11.1, and
  for [ShaderIsa.Nv50Envydis.md](ShaderIsa.Nv50Envydis.md).
- Mesa Gallium code the earlier passes did not use: `nvc0/nvc0_program.c` (`nvc0_tcp_gen_header`, `nvc0_tep_gen_header`),
  `nvc0/nve4_compute.c` (QMD local-memory fields), `codegen/nv50_ir_lowering_gm107.cpp` (`handlePFETCH`), `codegen/nv50_ir_target_nvc0.cpp` (`canDualIssue`), NAK's
  `ir.rs` (`can_isbe_space_sharing_be_enabled`) and `sm50.rs` (Maxwell latencies), and the
  post-encoding adjustments of the `nv50_ir_emit_*.cpp` emitters (6.7). Mesa NVK `vulkan/nvk_physical_device.c`
  (`nvk_is_conformant`).
- NVIDIA CUDA documentation: Kepler Tuning Guide and CUDA C Programming Guide, CUDA 10.2 archive
  (`docs.nvidia.com/cuda/archive/10.2/`), for GK210 (1.2); current CUDA Programming Guide, appendix "Compute Capabilities"
  (Table 35, shared-memory capacities), which matches the configurations of 1.2.
- Z. Jia, M. Maggioni, B. Staiger, D. P. Scarpazza, "Dissecting the NVIDIA Volta GPU Architecture via Microbenchmarking",
  arXiv:1804.06826 (2018): sections 2.1 (control information), 3.5 (register banks) and 4.1 (Table 4.1, measured latencies).
  Used in sections 6.4 to 6.6.
- S. Gray, maxas wiki (`github.com/NervanaSystems/maxas/wiki`), pages "Control-Codes" and "SGEMM": reverse-engineered Maxwell
  control codes, operand reuse cache and register banks. Used in 6.4.

## 3. Hardware overview

An SM runs threads in groups of 32 called warps. All threads of a warp share one instruction stream; divergent branches are handled
by a reconvergence mechanism (a hardware stack before Volta, convergence barrier registers from Volta on). Each thread has its own
general-purpose registers (GPRs) and predicate registers; from Turing on each warp also has uniform registers shared by all its
threads. Operands come from GPRs, from constant buffers (`c[index][offset]`), or from immediates in the instruction. Memory spaces are:
global (virtual addresses, 64-bit from Fermi on), local (per-thread scratch, `l[]`), shared (per-workgroup, `s[]`), constant
(`c[]`), the attribute space of graphics stages (`a[]`, per vertex inputs and outputs), and texture/surface descriptors.

From Maxwell on the hardware does not check register data hazards (Kepler checks them but stalls 32 cycles when it finds one). A
compiler must state, per instruction, how many cycles to wait before
issuing the next one (fixed-latency results) and which of six dependency barriers ("scoreboards") a variable-latency instruction
will release when its result is written or its sources have been read; consumers wait on those barriers. On Kepler the information is
a stall count per instruction; from Maxwell on it is the full control field described in section 6.

Fermi and earlier interlock in hardware: no scheduling information is encoded.

## 5. Register reference

"Registers" here are the architectural register files an instruction names. Hardware MMIO registers of the SM (error status, debug)
are in section 14 and in the GPU-family documents.

### 5.1 Register files

| File | NV50 | SM 2.x / 3.0 | SM 3.2-6.x | SM 7.0-7.2 | SM 7.5-9.0 | SM 10.x-12.x |
|---|---|---|---|---|---|---|
| GPRs (32-bit) | up to 127 (`$r0`-`$r126`), 6-bit numbers in short forms | 63 (`R0`-`R62`) | 255 (`R0`-`R254`) | 253 usable (2 reserved for the per-thread PC) | 253 usable | 253 usable |
| Zero register | none (`$r127` is the discard destination) | `RZ` = 63 | `RZ` = 255 | `RZ` = 255 | `RZ` = 255 | `RZ` = 255 |
| Predicates | none (4 condition-code registers `$c0`-`$c3`) | `P0`-`P6`, `PT` = 7 | `P0`-`P6`, `PT` = 7 | `P0`-`P6`, `PT` = 7 | same | same |
| Carry / condition code | flags in `$c` | one carry flag (`CC`) | one carry flag | none (carry goes to predicates) | none | none |
| Address registers | 4 (`$a`), encoded as number + 1 with 0 = no index | none | none | none | none | none |
| Uniform GPRs | none | none | none | none | `UR0`-`UR62`, `URZ` = 63 | `UR0`-`UR79`, `URZ` = 255 |
| Uniform predicates | none | none | none | none | `UP0`-`UP6`, `UPT` = 7 | same |
| Convergence barriers | none | none | none | `B0`-`B15` | `B0`-`B15` | `B0`-`B15` |

Facts behind the table:

- NAK limits: SM 2.x 63 GPRs, SM 3.2 to 6.x 255 GPRs, SM 7.0 and later 255 - 2 = 253 GPRs. The two GPRs are taken by the per-thread
  program counter that independent thread scheduling introduced with Volta. Uniform GPRs exist when SM >= 7.3: 63 below SM 10.0, 80 from
  SM 10.0. Seven predicates and seven uniform predicates. Sixteen barrier registers on SM 7.0 and later. One carry register on SM 2.x to
  6.x and none from Volta.
- Codegen limits: 253 GPRs on GV100 and later, 255 on GK20A and later Kepler, 63 on Fermi and GK10x, but never more than
  (register file size / threads per workgroup), with a 65536-register file from GK104 and 32768 before. Codegen's NV50 model:
  127 GPRs (254 16-bit halves), 4 condition-code and 4 address registers, input and output spaces of 0x200 bytes, a 16 KiB shared and a
  48 KiB local address space.
- The register count given to the hardware (`SET_PIPELINE_REGISTER_COUNT` or the QMD register count) is the number of GPRs the
  program uses plus the two reserved ones from Volta on, and at least 4.
- Register file per SM: 65536 32-bit registers from GK104 on (GK210: 131072, see 1.2), 32768 on Fermi.
- Register banks (published microbenchmark studies, not Mesa): Maxwell and Pascal split the register file into 4 banks of 32-bit
  registers, bank = register number modulo 4, and an instruction reads one value per bank per cycle (maxas wiki, "SGEMM"; Jia et
  al. 2018, section 3.5); Volta has 2 banks of 64 bits, bank = register number modulo 2, so a three-source instruction conflicts
  only when all three sources are in one bank (Jia et al. 2018, section 3.5). A conflict costs issue cycles, not correctness;
  the operand reuse cache (6.4) hides it.
- Occupancy as NAK computes it: `max_warps_per_sm = min(prev_multiple_of_4((65536 / 32) / round_up_to_8(gprs)), warps_per_sm)`,
  that is, the register count is taken in multiples of 8 and warps in multiples of 4.
- 64-bit and wider values occupy consecutive registers; NAK aligns a 2-register value to an even register and 3- or 4-register
  values to a multiple of 4 (the next power of two); an operand field names only the first register.
- NV50: register numbers 0-126 are GPRs in long forms; the destination code 127 (`0x1fc` in bits 8:2 with bit 35 set) discards the
  result. Short forms carry 6-bit register numbers, so only `$r0`-`$r63` are reachable there. The file holds 254 16-bit halves in
  codegen's model.

### 5.2 Predicate guard

Every instruction from Fermi on can be predicated. The guard field holds a predicate number (7 = `PT`, always true) and an invert bit:

| Generation | Predicate number | Invert |
|---|---|---|
| SM 2.x / 3.0 | bits 12:10 | bit 13 |
| SM 3.2-3.7 | bits 20:18 | bit 21 |
| SM 5.x / 6.x | bits 18:16 | bit 19 |
| SM 7.0+ | bits 14:12 | bit 15 |

NV50 predicates on condition codes instead: a long instruction reads condition-code register `$cN` (number at bit 44, 2 bits) and tests
the 5-bit condition at bits 43:39 (`0x0780` in word 1, condition 0xf on `$c0`, means "always"). A flags write sets bit 38 (`0x40` in
word 1) and puts the register number at bit 36 (word 1 bit 4).

### 5.3 System registers

`S2R` (and `CS2R` for the 64-bit clock and a few others) reads system registers. NAK and codegen use these indices:

| Index | Register |
|---|---|
| 0x00 | LANEID |
| 0x02 | VIRTCFG |
| 0x03 | VIRTID |
| 0x0f | ORDERING_TICKET (fragment interlock) |
| 0x10 | PRIM_TYPE (codegen GM107 also reads the vertex count of a geometry input here) |
| 0x11 | INVOCATION_ID |
| 0x13 | THREAD_KILL (helper invocation) |
| 0x1c | AFFINITY |
| 0x1d | INVOCATION_INFO |
| 0x20 | COMBINED_TID (x, y, z packed) |
| 0x21-0x23 | TID.X, TID.Y, TID.Z |
| 0x25-0x27 | CTAID.X, CTAID.Y, CTAID.Z |
| 0x38-0x3c | LANEMASK_EQ, LANEMASK_LT, LANEMASK_LE, LANEMASK_GT, LANEMASK_GE |
| 0x50, 0x51 | CLOCKLO, CLOCKHI |
| 0x84 | VARIABLE_RATE (fragment shading rate) |

Field layouts NAK relies on (`src/nouveau/compiler/nak_nir.c`, `nak_nir_lower_vtg_io.c`):

| Register | Fields |
|---|---|
| PRIM_TYPE | bits 15:8: number of vertices per input patch (tessellation `patch_vertices_in`, geometry vertex count) |
| VARIABLE_RATE | bits 15:8: fragment shading-rate width in pixels (1, 2 or 4), bits 23:16: height |
| VIRTCFG | bits 28:20: number of SMs |
| VIRTID | bits 14:8: warp id within the SM, bits 28:20: SM id |
| INVOCATION_INFO | byte 0 and byte 2: their product plus the vertex index gives the ISBE map index used by ISBERD to read a per-vertex input in tessellation and geometry programs (SM 5.0 and later) |
| THREAD_KILL | non-zero for helper invocations |
| CLOCKLO/CLOCKHI | 64-bit cycle counter; CS2R reads both halves but not atomically: read HI, LO, HI and repeat until two consecutive HI values agree |

CTAID, VIRTCFG, PRIM_TYPE, the clock and VARIABLE_RATE are uniform across a warp; the others may differ per thread. Codegen's
GM107 lowering of a primitive-vertex fetch (`handlePFETCH`, `nv50_ir_lowering_gm107.cpp`) uses INVOCATION_INFO the same way as
NAK: it extracts byte 0 and byte 2 with two PRMTs (selectors 0x4440 and 0x4442), multiplies them and adds the vertex index. Neither
compiler, nor envytools, says what the two bytes are individually; only the product is defined (Open gaps).

The complete index space, as envytools' disassemblers name it (`envydis/gf100.c` and `gk110.c` for SM 2.x/3.x, `gm107.c` for SM
5.x/6.x; the names come from NVIDIA's disassembler output and are not used by Mesa except where the table above lists them):

| Index | SM 2.x / 3.x name | SM 5.x / 6.x name |
|---|---|---|
| 0x00 | laneid | laneid |
| 0x01 | - | clock |
| 0x02 | nphysid (bits 14:8 warps per SM, 28:20 SMs) | virtcfg |
| 0x03 | physid (bits 12:8 warp id, 28:20 SM id) | virtid (envydis: bits 13:8 warp id, 28:20 SM id; NAK reads 14:8) |
| 0x04-0x0b | pm0-pm7 (performance counters) | pm0-pm7 |
| 0x0f | - | ordering_ticket (SM 6.0 and later) |
| 0x10 | vtxcnt (patch vertex count) | prim_type |
| 0x11 | invoc | invocation_id |
| 0x12 | ydir (+1.0 or -1.0) | y_direction |
| 0x13 | thread_kill | thread_kill |
| 0x14 | - | shader_type |
| 0x15-0x17 | - | directbewriteaddresslow, directbewriteaddresshigh, directbewriteenabled |
| 0x18-0x1b | - | machine_id_0 to machine_id_3 |
| 0x1c | - | affinity |
| 0x1d | - | invocation_info |
| 0x1e, 0x1f | - | wscalefactor_xy, wscalefactor_z |
| 0x20-0x23 | tid, tid.x, tid.y, tid.z | the same |
| 0x24 | launcharg | cta_param |
| 0x25-0x27 | ctaid.x, .y, .z | the same |
| 0x28 | ntid | ntid |
| 0x29-0x2b | ntid.x, .y, .z | cirqueueincrminusone, nlatc (0x2a), - |
| 0x2c | gridid | sm_spa_version (SM 6.0 and later) |
| 0x2d-0x2f | nctaid.x, .y, .z | multipassshaderinfo, lwinhi, swinhi (SM 6.0 and later) |
| 0x30, 0x31 | swinbase, swinsz (shared-memory window in the generic address space) | swinlo, swinsz |
| 0x32, 0x33 | smemsz, smembanks | the same |
| 0x34, 0x35 | lwinbase, lwinsz (local-memory window) | lwinlo, lwinsz |
| 0x36, 0x37 | lpossz (size of the positive local area), lnegstart (lowest valid address of the negative local area) | lmemlosz, lmemhioff (see 9) |
| 0x38-0x3c | lanemask_eq, _lt, _le, _gt, _ge | eqmask, ltmask, lemask, gtmask, gemask (the same registers) |
| 0x3d | - | regalloc |
| 0x3e | - | ctxaddr (SM 5.x), barrieralloc (SM 6.x) |
| 0x40 | trapstat | globalerrorstatus |
| 0x42 | warperr | warperrorstatus |
| 0x43 | - | warperrorstatusclear |
| 0x48-0x4f | - | pm_hi0-pm_hi7 |
| 0x50, 0x51 | clock (`gf100.c`, with a note that the value appears shifted) or clocklo (`gk110.c`), clockhi | clocklo, clockhi |
| 0x52, 0x53 | globaltimerlo, globaltimerhi (SM 3.x) | the same |
| 0x60-0x63 | - | hwtaskid, circularqueueentryindex, circularqueueentryaddresslow, circularqueueentryaddresshigh |

The NV50 (G80) `mov $sr` form has its own small space (envydis `g80.c`): 0 physid, 1 clock, 3 vstride, 4-7 pm0-pm3, 8 sampleid
(GT21x only).

NV50 has no S2R; thread and block ids arrive in registers and in shared memory at launch (see [NV50Tesla.md](NV50Tesla.md)).

## 6. Access patterns: instruction framing and scheduling

### 6.1 NV50 (Tesla) encoding

NV50 instructions are 32 or 64 bits. Bit 0 of the first word is 1 for a long (64-bit) instruction. Short instructions must come in
pairs so that every long instruction stays 8-byte aligned; when a short instruction has to become long, its neighbour is lengthened too.
Short forms are only possible when all operands are GPRs 0-63 (or, in fragment programs, inputs), the instruction has no join or exit
flag, writes all four lanes, has no flags operand, and (for a three-source multiply-add) the destination equals the third source. Most
long instructions put the opcode in bits 31:28 of word 0 and a sub-opcode in bits 31:29 of word 1.

Long-form fields used throughout:

| Field | Bits |
|---|---|
| Long flag | 0 |
| Destination | 8:2 (register number); bit 35 set means the destination is an output register `o[]` or the discard target |
| Source slot 0 | starts at bit 9 |
| Source slot 1 | starts at bit 16 |
| Source slot 2 | starts at bit 46 (word 1 bit 14) |
| Immediate (long) | bits 33:32 = 3 marks the immediate form; low 6 bits at bit 16, the remaining 26 bits from bit 34 |
| Address register (index) | bits 27:26 hold the low two bits of the address register number + 1, bit 34 the third bit |
| Source files | bit 24 (`0x01000000`) and bit 23 (`0x00800000`) of word 0, bit 53 (`0x00200000` of word 1); constant buffer index from bit 54 |
| Join | bit 33 (word 1 bit 1) |
| Exit | bit 32 (word 1 bit 0) |
| Saturate (FADD long) | bit 61 |

Source-file combinations (per source: GPR, input/shared, constant, immediate) map onto those three bits as listed in the
`setSrcFileBits` table of [ShaderIsa.Nv50Tesla.md](ShaderIsa.Nv50Tesla.md). In compute programs a shared-memory source also carries a
2-bit size (u8 = 0, u16 = 1, s16 = 2, 32-bit = 3) at bit 14 (bit 13 when source 1 is an immediate).

Flow control instructions are long, with word 0 = `3 | op << 28` and the target address in 4-byte units split between bits 26:11 (low
16 bits) and bits 51:46 (high 6 bits). Targets are absolute addresses relative to the start of the code segment, so the driver relocates
them when the program is placed:

| Op | Value | Op | Value |
|---|---|---|---|
| DISCARD | 0 | QUADON | 6 |
| BRA | 1 | QUADPOP | 7 |
| CALL | 2 | JOINAT | 0xa |
| RET | 3 | PRERET | 0xd |
| PREBREAK | 4 | BREAK | 5 |

The remaining values of the same 4-bit field, which codegen does not emit, are given by envytools (`envydis/g80.c`, table `c`):
BAR 8 (barrier number in bits 24:21, thread count in bits 20:9 or "all threads" when bit 46 is set; bit 25 = the `inc` modifier,
bit 26 = the `wait` modifier; envytools does not define them further), TRAP 9, BRKPT 0xb (G84 and later), indirect BRA 0xc (target read from `c[]`, GT21x only) and the GT21x-only
PRERET 0xd. CALL and BRA through `c[]` take a "lim" flag at bit 38; JOINAT, PREBREAK, CALL, QUADON, QUADPOP, BAR and TRAP ignore
the predicate. Every other G80 encoding, including the short texture forms, interpolation, the program-type-specific forms
and the 16-bit register halves, is listed in [ShaderIsa.Nv50Envydis.md](ShaderIsa.Nv50Envydis.md).

Condition codes (5 bits): FL 0, LT 1, EQ 2, LE 3, GT 4, NE 5, GE 6, TR 0xf; add 8 for the unordered variant (LTU 9 ... NEU 0xd,
GEU 0xe); O 0x10, C 0x11, A 0x12, S 0x13, NS 0x1c, NA 0x1d, NC 0x1e, NO 0x1f.

Global/local store sizes: u8 0, s8 1, u16 2, s16 3, 64-bit 4, 128-bit 5, 32-bit 6.

The last instruction of a program carries the exit bit; codegen folds an explicit EXIT into the preceding long instruction when that
instruction is not a flow operation with side effects, has no immediate operand and is not predicated.

### 6.2 Fermi encoding (SM 2.x, also SM 3.0)

Every instruction is 64 bits. Bits 2:0 select the functional unit and bits 63:58 hold the 6-bit opcode:

| Unit value | Unit |
|---|---|
| 0 | Float |
| 1 | Double |
| 2 | Imm32 (forms with a full 32-bit immediate) |
| 3 | Int |
| 4 | Move |
| 5 | Mem |
| 6 | Tex |
| 7 | Exec (flow control) |

Operand fields: destination GPR 19:14, source 0 GPR 25:20, source 1 GPR 31:26, source 2 GPR 54:49. Bits 47:46 select the kind of source 1:
0 = register, 1 = constant buffer, 2 = constant buffer while the register that would have been source 1 moves into the source-2 slot,
3 = 20-bit immediate. A constant-buffer operand has a 16-bit byte offset in bits 41:26 and the buffer index (0-15) in bits 45:42. A
20-bit immediate occupies bits 44:26 with its sign (bit 19 of the value) in bit 45: integers must sign-extend from 20 bits, floats must
have their low 12 bits zero (the top 20 bits are stored). Forms on unit Imm32 hold a full 32-bit immediate in bits 57:26. Float
modifiers on most ALU ops: source 1 abs bit 6, source 0 abs bit 7, source 1 negate bit 8, source 0 negate bit 9; FTZ bit 5;
saturate bit 49; rounding bits 56:55 (RN 0, RM 1, RP 2, RZ 3).

Branch targets are relative: target byte address minus (branch address + 8), in a 24-bit field at bits 49:26. Codegen's NVC0 condition
codes in flow instructions use the NV50 values except A 0x14, NA 0x13, S 0x15, NS 0x12, C 0x16, NC 0x11, O 0x17, NO 0x10; "always" is
0xf at bits 8:5.

### 6.3 Kepler scheduling words

From SM 3.0 a 64-bit scheduling word precedes every group of seven instructions; the group is 64 bytes. The scheduling word is never
executed and must never be a branch target. Its fixed bits:

| Generation | Fixed bits | Per-instruction byte i (0-6) |
|---|---|---|
| SM 3.0 | bits 3:0 = 0b0111, bits 63:60 = 0b0010 (base value `0x2000000000000007`) | bits 8i+11:8i+4 |
| SM 3.2-3.7 | bits 1:0 = 0, bits 63:58 = 0b000010 (base value `0x0800000000000000`) | bits 8i+9:8i+2 |

Scheduling byte values:

| Value | Meaning |
|---|---|
| `0x20 \| (n - 1)` | Stall n cycles (1-32) before issuing the next instruction |
| `0x40 \| (n - 1)` | The same, used when the previous instruction was an attribute store (AST) |
| `0x00` | Long wait: 16 cycles according to NAK's comment, 32 according to envytools; used for SYNC (and by codegen for join points) |
| `0x04` | Dual-issue with the next instruction |
| `0xc2` | Used for a TEXBAR / TEXDEPBAR instruction |
| `0x80` | Meaning unknown: NAK's comment calls it the "global memory bit" but NAK never emits it; envytools lists it as unknown; codegen only reads it back (cost `(s & 0x0f) * 2 + 1`) |

envytools (`docs/hw/graph/fermi/cuda/isa.rst`, "Notes about scheduling data and dual-issue on GK104+") describes the same byte
from hardware experiments and differs from NAK in three points: it gives 0x00 as "no scheduling information, suspend the warp for
32 cycles" (NAK's comment says 16; codegen also costs 0x00 at 32 when it reads a byte back); it lists 0x40 as unknown where NAK
uses it after an attribute store; and it reads `0x20 | n` as a stall of n cycles (n = 0-31), where NAK and codegen read it as
n + 1 cycles. If envytools is right, NAK's bytes stall one cycle less than intended, which the Kepler interlock (below) turns
into a short wait, not a wrong result. NAK and codegen are what the mainline driver emits; both values work, since a too-long stall
is only slow.

The hardware still detects register hazards on Kepler. NAK's comments say that an instruction whose sources are not ready is
stalled for 32 cycles; envytools observed instead that it is re-issued every cycle until its dependencies are met. Either way,
correct stall counts avoid the penalty and wrong ones cost only time.

Dual issue (`0x04`) on GK104 and later, from envytools' measurements (same section): 0x04 must not be set on two consecutive
instructions, and two instructions cannot be dual-issued when they write the same destination, when they read different 16-byte
ranges of `c[]`, when either accesses memory wider than 32 bits, or when either accesses `g[]` (global loads appear to take two
issue slots even at 32 bits); FP64 instructions count as three issues and pair with nothing (observed on GeForce parts). A
dependence of the second on the first (`a = b`, then `b = c`) is allowed. Pairs envytools found impossible: shift, integer
multiply, conversion, bit insert and POPC with any other of that group; MOV from a special register with another such MOV;
SET with SET; local load with local or shared load.

NAK never dual-issues. Codegen (`TargetNVC0::canDualIssue`, `nv50_ir_target_nvc0.cpp`; `SchedDataCalculator::setDelay`,
`nv50_ir_emit_nvc0.cpp`) writes 0x04 on chipset 0xe4 and later (all Kepler), only when the instruction needs no stall, the previous
byte was not already 0x04, a next instruction exists, and the pair passes these tests: the first is not a texture or flow
instruction; neither writes what the other writes and the second does not read what the first writes; then a pair with a MOV is
allowed; a pair of the same class is allowed only for arithmetic (at least one FP32 or one integer add) or for MIN/MAX with
MIN/MAX; TEXBAR pairs with nothing; a load and a store to the same memory space do not pair; nothing wider than 32 bits pairs.
These rules are stricter than envytools' list except for the MOV rule, which envytools contradicts for MOV from a special
register.

NAK pads the last group with NOPs (stall 1). Codegen reads back the cost of a byte as `(s & 0x0f) * 2 + 1` if
bit 7 is set, `(s & 0x1f) + 1` if either of bits 6:5 is set, 0 for 0x04 and 32 for any other value; it writes a stall field of at
least 14 (15 cycles) on EXIT and RET, and caps a stall field at 0x1f (32 cycles). Codegen places SM 3.0 scheduling words itself: whenever
the code offset is a multiple of 0x40 it inserts the word `0x2000000000000007` and then ORs each following instruction's byte in at bit
`8 * slot + 4`.

Label addresses account for the scheduling words: an instruction with index n (counting only real instructions) sits at byte
`(n + n / 7 + 1) * 8` from the start of the code.

SM 3.2 encoding (see [ShaderIsa.Sm32Kepler.md](ShaderIsa.Sm32Kepler.md)): bits 63:52 hold the opcode and bits 1:0 a unit/form
selector. Destination 9:2, source 0 17:10, source 1 GPR 30:23 or constant buffer 41:23 (offset / 4 in 36:23, index in 41:37) or 19-bit
immediate 41:23 with the sign in bit 59; source 2 GPR 49:42. For three-source ALU forms bits 63:62 choose the operand order: 1 = reg,
cbuf, reg; 2 = reg, reg, cbuf; 3 = reg, reg, reg (immediate forms use those bits as part of the opcode). Branch offsets are
target - (branch address + 8), a multiple of 8, in bits 46:23; the addresses include the scheduling words.

Kepler texture results come back through a queue. A consumer of a texture result must be preceded by `TEXDEPBAR n`, which waits until at
most n texture operations are outstanding. NAK tracks for each destination register its position in the queue and inserts the barrier
with the largest n that still covers the use; n is at most 62 (63 is encodable, but the queue must keep one free entry and NVIDIA's
compiler starts emitting 0x3e at 62 outstanding operations). On SM 3.0 a MEMBAR must also wait for every outstanding predicate and
carry write.

### 6.4 Maxwell and Pascal control words

From SM 5.0 a 64-bit control word precedes every group of three instructions (a 32-byte bundle). It holds three 21-bit fields, the one
for instruction i at bits 21i+20:21i; bit 63 is zero. Each field:

| Bits | Field | Meaning |
|---|---|---|
| 3:0 | Stall | Cycles to wait before issuing the next instruction (0-15) |
| 4 | Yield | Allow the scheduler to switch to another warp |
| 7:5 | Write barrier | Scoreboard (0-5) released when the results are written; 7 = none |
| 10:8 | Read barrier | Scoreboard (0-5) released when the sources have been read; 7 = none |
| 16:11 | Wait mask | Bit n set: wait until scoreboard n is released before issuing this instruction |
| 20:17 | Reuse | Bit n set: keep source operand slot n in the operand reuse cache |

NAK starts each basic block on a new bundle (padding the previous block with NOPs, all-default control fields: stall 0, no barriers), so
a label is the byte address of the first instruction after a control word. Codegen's rules for the same field: stall 1-15; EXIT, BAR and
MEMBAR use 15; flow instructions and join points use 13; a predicate written by an ALU instruction can be read 13 cycles later; a
barrier takes one extra cycle to be set, so an instruction that waits on a barrier set by the immediately preceding instruction needs
that one to stall 2. QUADON and QUADPOP also use 13. Codegen sets reuse bits only for arithmetic, compare, logic, move and shift
instructions and INSBF/EXTBF; NAK never sets them.

What the fields do, as published reverse-engineering describes them (not used by Mesa beyond the rules above):

- Reuse (Jia et al. 2018, section 2.1, for Maxwell, Pascal and Volta; maxas wiki "SGEMM" for Maxwell): there are four operand
  slots and a reuse cache of 8 bytes per slot. Bit n of the reuse field (bit 0 = first source operand slot, bit 3 = fourth) asks
  the hardware to keep the value read through slot n; a later instruction that names the same register in the same slot then
  takes it from the cache instead of the register bank, which avoids bank conflicts (5.1). A reuse flag is only an optimisation:
  it is only valid while the register has not been written since (the assembler must not set it across a write of that
  register), and it is lost when the warp scheduler switches warps (see yield). Setting no reuse bits is always correct.
- Yield (Jia et al. 2018, section 2.1; maxas wiki "Control-Codes"): the bit is a "stay" hint, not a "yield" hint. With the bit set
  the scheduler prefers to issue the next instruction from the same warp; with it clear the scheduler prefers to switch to
  another warp, which costs one cycle and invalidates the reuse flags of the next instruction. maxas prints the bit inverted for
  that reason. This disagrees with NAK, which sets the raw bit (bit 4 here, bit 109 from Volta) to 1 on BAR, BSYNC and
  NANOSLEEP, exactly where the warp is expected to give up the scheduler; read with the paper's sense, NAK asks those
  instructions to keep the warp. The mainline driver follows NAK and passes conformance, so the bit's value only affects
  performance either way; which reading is right is listed under "Needs a hardware test" (19).
- Stall (maxas wiki "Control-Codes"): stall 0 on Maxwell and Pascal asks for dual issue with the next instruction, legal only when
  the two use different units; stalls of 12 to 15 cycles are only honoured fully when maxas' "yield" mark is present (maxas
  prints that mark when the raw bit is 0, so in raw terms: bit 4 clear; the page itself does not reconcile its notation with the
  raw value); BAR, BRA, CAL, RET and EXIT need a stall of at least 5. Global-memory sources are read 4 cycles after issue and shared-
  memory sources 2 cycles after issue, which matches codegen's read latencies below; a read barrier is released about 20 cycles
  after issue. NAK and codegen never emit stall 0.
- Barriers (maxas wiki "Control-Codes"): a write barrier must only be set by an instruction that writes a register; maxas reports
  that barrier sets and waits combined with a guard predicate cannot be relied on, and advises putting such an instruction
  under a branch instead of a predicate (NAK and codegen do set barriers on predicated instructions; their tested output is
  the mainline behaviour). Waiting on a barrier that is not set, or already released, costs nothing.

Codegen's own Maxwell latency model (`nv50_ir_target_gm107.cpp`), an alternative to NAK's:

| Class | Stall cycles to the consumer |
|---|---|
| EMIT, EXPORT (attribute store), PIXLD, RESTART, stores, SUST | 1 |
| SHFL | 2 |
| ALU (add, logic, FMA/MAD/MUL, min/max, MOV, SET/SELP/SLCT, shifts, VOTE, XMAD, PRESIN/PREEX2, QUADOP), not FP64 | 6 |
| Conversions to or from a predicate | 6 |
| S2R of the clock (CS2R) | 6; any other S2R 15 |
| BFIND, POPC, MUFU (COS, EX2, LG2, RCP, RSQ, SIN, SQRT), QUADON, QUADPOP | 13 |
| everything else | 15 |

It gives a write scoreboard to every FP64 instruction, every load, store, atomic, surface and texture instruction, MUFU and
interpolation, BFIND/POPC, EMIT/RESTART, attribute and pixel loads, SHFL, any S2R except the clock, integer MUL/MAD (XMAD sequences)
and conversions not involving predicates. Its read latency (cycles before sources are consumed, after which a read scoreboard is
not needed) is 4 for MUFU, conversions, POPC/BFIND and surface operations, 2 for indirect shared or constant memory accesses, 4 for
indirect global or local accesses, 2 for attribute stores, primitive fetches, SHFL and vertex fetches, and 0 otherwise. Up to six
scoreboards are allocated in order; when none is free, scoreboard 5 is reused.

SM 5.0 instruction fields (see [ShaderIsa.Sm50Maxwell.md](ShaderIsa.Sm50Maxwell.md)): opcode bits 63:48 (fewer bits for some forms);
destination 7:0; source 0 15:8; source 1 GPR 27:20, constant buffer 38:20 (offset / 4 in 33:20, index in 38:34), or 19-bit immediate
38:20 with its sign in bit 56; source 2 GPR 46:39. Register, constant-buffer and immediate forms of an ALU operation differ in the top
opcode byte (for example FADD: 0x5c58 register, 0x4c58 constant buffer, 0x3858 immediate, 0x08 with a 32-bit immediate at 51:20).
Branches store target - (branch address + 8) in bits 43:20 and put the condition code "always" (0xf) in bits 4:0.

### 6.5 Volta and later control fields

From SM 7.0 every instruction is 128 bits (four 32-bit words, bit n of the instruction is bit n%32 of word n/32). The control
information is in the instruction:

| Bits | Field |
|---|---|
| 108:105 | Stall (0-15) |
| 109 | Yield (SM below 12.0; zero on SM 12.x) |
| 112:110 | Write barrier (7 = none) |
| 115:113 | Read barrier (7 = none) |
| 121:116 | Wait mask (6 scoreboards) |
| 125:122 | Reuse (SM below 12.0; zero on SM 12.x) |

Common fields (see [ShaderIsa.Sm70Volta.md](ShaderIsa.Sm70Volta.md) for each instruction):

| Bits | Field |
|---|---|
| 11:0 | Opcode. ALU instructions put the operation in 8:0 and the operand form in 11:9 |
| 14:12, 15 | Guard predicate and invert |
| 23:16 | Destination GPR |
| 31:24 | Source 0 GPR (abs bit 73, negate bit 72; FP16 swizzle 75:74) |
| 39:32 / 63:32 | Source 1: GPR in 39:32, 32-bit immediate in 63:32, or constant buffer (offset in 53:38, index in 58:54); abs bit 62, negate bit 63, FP16 swizzle 61:60 |
| 71:64 | Source 2 GPR (abs 74 and negate 75; for FP16 operations abs 83, negate 84, swizzle 82:81) |
| 91 | Uniform form: the instruction runs on the uniform datapath, source 1 is a uniform register, or a constant-buffer operand is addressed bindlessly through a uniform register (handle UGPR in the low 6 bits of the constant-buffer field, 37:32 for an ALU source 1; 29:24 for LDC) |

ALU operand forms (bits 11:9):

| Value | Source 1 | Source 2 |
|---|---|---|
| 1 | GPR | GPR |
| 2 | GPR | 32-bit immediate |
| 3 | GPR | constant buffer |
| 4 | 32-bit immediate | GPR |
| 5 | constant buffer | GPR |
| 6 | uniform GPR | GPR |
| 7 | GPR | uniform GPR |

The 32-bit field at 63:32 holds only one operand. When the operand that is not a GPR is source 2 (forms 2, 3 and 7), it takes the
63:32 field and the GPR source 1 moves into the 71:64 slot, with source 2's modifier bits. A missing source 1 or 2 is encoded as form
1 with the zero register. Source swizzles of FP16 operands are 0 (none, or `.H0` of a scalar F16 source), 1 (`.H1` of a scalar F16
source), 2 (`.H0_H0` of an F16x2 source), 3 (`.H1_H1`).

Uniform-datapath ALU instructions (SM 7.3 and later) always set bit 91. Their destination and sources are uniform registers in the
same positions (6-bit numbers below SM 10.0, 8-bit from SM 10.0): destination at 16, source 0 at 24, source 1 at 32, source 2 at 64.
Only forms 1 (all registers), 2 (source 2 immediate) and 4 (source 1 immediate) exist; constant-buffer operands are not allowed. NAK
runs these operations on the uniform datapath: R2UR, REDUX, S2R (S2UR), BMSK, BREV, FLO, IADD3, IADD3.X, IMAD, IMAD.WIDE, ISETP, LEA,
LEA.X, LOP3, MOV, PLOP3, POPC, PRMT, PSETP, SEL, SGXT, SHF, VOTE, LDCG, LDC without a register offset and, from SM
8.6, F2FP; on SM 12.x also the FP32 ALU (FADD, FFMA, FMNMX, FMUL, FSET, FSETP), conversions (F2F, F2I, I2F, FRND), IABS and IMNMX, but
not their FP64 forms.

Branch targets are encoded as (target byte address - address of the next instruction) / 4, signed; the next instruction is 16 bytes
after the branch. BRA puts the offset in 81:34 (48 bits) on SM 7.0-9.0. On SM 10.0 and later BRA's offset is 56 bits split over two
fields: bits 7:0 of the offset in 23:16 and bits 55:8 in 81:34. The offset counts 32-bit words (four per instruction), so every
branch uses the low field and every backward branch (sign bits) or forward branch of 64 or more instructions also uses the
high field; NVK reports Vulkan conformance (1.4.3) on Blackwell B (SM 12.x, `nvk_is_conformant`
in `nvk_physical_device.c`) with this encoding, which tests it on SM 12.x. No NVIDIA document gives it, and SM 10.x is not in
NVK's conformant list (Open gaps, hardware tests). BSSY keeps a 30-bit offset in 63:34 on every generation. Convergence uses `BSSY Bn, target` (opcode 0x945, barrier
register in 19:16) before a divergent region and
`BSYNC Bn` (0x941) at the reconvergence point; `BREAK`, `BMOV` and `BCLEAR` manipulate the barrier registers, and `WARPSYNC` waits for a
mask of threads.

Memory ordering of loads, stores and atomics (bits 80:77): below SM 8.0 the scope is in 78:77 (CTA 0, GPU 2, system 3) and the
order in 80:79 (constant 0, weak 1, strong 2; MMIO would be 3); a constant access uses system scope and a weak one CTA scope. From
SM 8.0 the four bits hold one combined value: weak 0x0, constant 0x4, strong CTA 0x5, strong GPU 0x7, strong system 0xa. The
eviction priority is in 86:84 (first 0, normal 1, last 2; see the helper tables of [ShaderIsa.Sm70Volta.md](ShaderIsa.Sm70Volta.md)
for the remaining values).

The control fields keep their Maxwell meaning (6.4); Jia et al. (2018, section 2.1) confirm for Volta the same four reuse bits
(bit 122 = first source slot), the six-bit wait mask, the read and write barrier indices, the yield bit and the 4-bit stall,
and found that Volta has one dispatcher per processing block and does not dual-issue, so a stall of 0 has no dual-issue
meaning there. Warps are assigned to the four processing blocks of a Volta SM by warp id modulo 4 (same source, section 2.2).

Changes on SM 10.0 and later: uniform register fields grow to 8 bits and `URZ` becomes 255; several instructions get new opcodes (for
example the uniform `LDC` is 0x7ac instead of 0xab9, bindless `TEX` is 0xd61 with bit 91 instead of 0x361 with bit 59); texture
offset and derivative modes move. All such differences are in the condition column of the SM 7.0 tables.

### 6.6 Dependency tracking and scoreboards

A compiler for SM 5.0 and later must fill the control fields so that no hazard is ever observed. NAK's method, which reproduces the
behaviour NVIDIA's compiler shows:

1. Classify each instruction as fixed-latency or variable-latency. Variable-latency instructions are memory, texture, surface,
   attribute and interpolation operations, conversions (F2F, F2I, I2F, I2I, FRND), MUFU, double precision, BREV/FLO/POPC, SHFL, matrix
   operations, flow control, barriers, S2R and similar; fixed-latency ones are the float and integer ALU (IMAD/IMUL from SM 7.0),
   moves, PRMT/SEL/SGXT, predicate logic, NOP and VOTE. On Turing, Ampere, Ada and Blackwell the latency category tables in
   [ShaderIsa.Latencies.md](ShaderIsa.Latencies.md) decide instead (for example FP64 and HMMA are "redirected" there and need
   scoreboards).
   Some variable-latency instructions never get a scoreboard because their effect is ordered otherwise: BCLEAR, BREAK, BSSY, BSYNC,
   SSY, SYNC, BRK, PBK, CONT, PCNT, BRA, NANOSLEEP, EXIT and the ray-tracing TTUOPEN/TTUGO.
2. Give each variable-latency instruction a write scoreboard if any later instruction reads or overwrites its destination, and a read
   scoreboard if any later instruction overwrites one of its sources. There are six scoreboards; when all are busy, the one allocated
   longest ago is freed by making the current instruction wait on it first.
3. Set the wait mask of an instruction to every scoreboard guarding a register it reads or writes. A guard predicate is waited on in
   the same way. Branches and EXIT wait on every outstanding scoreboard.
4. Compute stall counts for fixed-latency dependencies by a backward data-flow over the program: an instruction may not issue before
   `max(producer issue cycle + latency)` over its RAW, WAR and WAW dependencies, including dependencies that cross block boundaries.
   Stalls above the maximum (15 from SM 5.0, 32 on Kepler) are split by inserting NOPs with the remainder.
5. After every instruction with an execution latency above one cycle (except TTUMACROFUSE, which must be followed only by ray-tracing
   instructions), insert a NOP with stall 2 (NVIDIA's compiler does the same;
   the reason is not known). Execution latencies: on SM 5.x/6.x CCTL, MEMBAR, branches, SYNC/BRK/CONT and their PBK/PCNT/SSY pushes,
   EXIT, BAR, KILL and the final OUT (OUT.FINAL) take 13; on SM 7.0 and later BAR and MEMBAR take 5 (6 from SM 8.0), NANOSLEEP 5, CCTL
   11, the ray-tracing unit operations 1-6.
6. Set the yield bit on BAR, BSYNC and NANOSLEEP.

Latencies NAK uses where there are no tables:

| Generation | RAW GPR | RAW predicate | WAR | WAW | Other |
|---|---|---|---|---|---|
| Kepler (SM 3.x) | 9; IPA 15; LD and ALD 24; IMUL 15; ISETP, PSETP and IADD with carry-out 13; texture 17; any FP64 20 | as GPR | 4 | as RAW of the first writer | predicate read by a later guard 13; execution latency: texture 17, MEMBAR 16, EXIT 15, CONT/BRK 5 on SM 3.0; upper bound 24 |
| Maxwell, Pascal (SM 5.x, 6.x) | 6; FP64 and FP16 13 | 13; FP64 and FP16 14 | 4 | as RAW of the first writer | carry 6; predicate read by a later guard 13; upper bound 14 |
| Volta (SM 7.0, 7.2) and Hopper (SM 9.0) | 6; FP64 and FP16 13 on Volta | 13; FP64 and FP16 15 on Volta | 4 | as RAW of the first writer | uniform GPR 12, uniform predicate 11; guard predicate after DSETP/HSETP2 15 on Volta, 13 otherwise; upper bound 15 |
| Turing (SM 7.5) | tables | tables | tables | tables | upper bound 25 |
| Ampere, Ada, Blackwell | tables | tables | tables | tables | upper bound 30 |

All Blackwell chips (SM 10.x and 12.x) use the SM 10.0 (B100) tables with a correction that was found necessary on the SM 12.x
consumer chips; NAK applies it to SM 10.x as well: a RAW distance on GPRs gets `max(adjust(writer), adjust(reader), 1)` added,
where adjust is 9 for HMMA and 7 for IMMA categories and 0 otherwise; WAR and WAW on GPRs add `max(adjust(a), adjust(b))`; uniform-GPR,
predicate and uniform-predicate RAW distances get 1 added. The HMMA/IMMA values were derived by Mesa developers from the RAW distances NVIDIA's compiler leaves in
disassembled CUDA programs for SM 12.x; NAK
applies the larger WAR/WAW distances as a precaution that no source has measured (Open gaps, hardware tests). NVK passes Vulkan
conformance on SM 12.x with these corrections in place.

The Volta row of the table above is NAK's conservative choice, not a measured table. The only published measurements are those
of Jia et al. (2018, Table 4.1, Tesla V100), the dependent-issue latency of fixed-latency instructions:

| Volta (SM 7.0) instructions | Measured latency (cycles) | NAK uses |
|---|---|---|
| IADD3, SHF, LOP3, SEL, MOV, FADD, FFMA, FMUL, ISETP, FSET, FSETP | 4 | 6 (13 for a predicate result) |
| IMAD, FMNMX, DSET, DSETP | 5 | 6 (FP64 compare: variable latency, scoreboard) |
| HADD2, HMUL2, HFMA2 | 6 | 13 |
| DADD, DMUL, DFMA | 8 | variable latency, scoreboard (NAK's fixed-latency rule lists 13 for FP64, but FP64 instructions never use it) |
| POPC | 10 | variable latency, scoreboard |
| FLO, BREV, MUFU | 14 | variable latency, scoreboard |

For comparison the same study measured Pascal (SM 6.x) at 6 cycles for the integer and FP32 ALU, HADD2/HMUL2/HFMA2, LOP3, XMAD
and moves, 8 for DADD/DMUL/DFMA/DMNMX, 12 for FSET/DSET/DSETP/ISETP/FSETP, 14 for POPC, FLO, MUFU and conversions, and about 86
for IMUL/IMAD, which Maxwell and Pascal emulate. On Volta NAK's values are never below the measured ones, so its code is correct
but slower than necessary. On Pascal they disagree in one place: the study gives 12 cycles for FSET/ISETP/FSETP/DSET/DSETP,
while NAK and codegen both use 6 for a comparison that writes a GPR (13 or 14 when it writes a predicate). The paper does not say
whether its 12 cycles were measured to a GPR or a predicate consumer; NVK, whose NAK uses 6 to a GPR, reports Vulkan conformance
on every discrete GPU from Kepler to Ada (`nvk_is_conformant`), so the mainline value is followed here. A driver may use the measured values only after checking them on the chip (Open gaps); Hopper (SM 9.0) has
no published table.

When a write has no known reader (for example at a block boundary or for the worst-case latency of a result), the tables are
looked up with a fixed stand-in reader category: on Blackwell `RedirectedFp64` for GPRs and predicates, `Uldc` for uniform GPRs and
`UGuard` for uniform predicates; the Turing and Ampere modules do the same with their own categories (see the `raw` rows of
[ShaderIsa.Latencies.md](ShaderIsa.Latencies.md)). Writes to convergence-barrier registers need no distance (they are scoreboarded in
hardware).

A simpler correct scheme (NAK's serial debug mode), applied per basic block: BAR, BCLEAR, BSSY and BSYNC only get the yield bit;
branches (BRA, SYNC, BRK, CONT, EXIT) wait on all six scoreboards; every other instruction waits on the scoreboards already used
earlier in the block, then sets write scoreboard 0 if it has a destination and read scoreboard 1 if it has sources or a guard
predicate. Stall counts are not computed in this mode.

### 6.7 Codegen adjustments applied after a field is encoded

The codegen companion tables list each emitter's fields in the order the emitter writes them. A few emitters change an
already-written bit afterwards (exclusive-or or clear). These changes are part of the encoding and are collected here; bit
numbers count from bit 0 of word 0 of the instruction (`code[1]` bit n is instruction bit 32 + n).

| Emitter (file) | Form | Adjustment |
|---|---|---|
| NVC0 FADD (`nv50_ir_emit_nvc0.cpp`) | 32-bit immediate form (`0x28000000_00000002`) | If source 1 has abs, clear bit 57; if the operation is a subtraction XOR source 1's negate is set, flip bit 57 (the sign of the float immediate) |
| NVC0 FMUL | all forms | If the product is negated (source 0 negate XOR source 1 negate), flip bit 57; in the 32-bit immediate form this is the immediate's sign bit |
| GK110 FADD (`nv50_ir_emit_gk110.cpp`) | 32-bit immediate form | Source 1's modifiers are combined with a negation for subtraction before the immediate is written |
| GK110 FADD, DADD | short-immediate form (bit 0 set) | Source 1 abs clears bit 59, source 1 negate flips bit 59 (the immediate's sign), and a subtraction flips bit 59 again |
| GK110 FADD, DADD | register and constant-buffer forms | Source 1 negate at bit 48 and abs at bit 52 (FADD), then a subtraction flips bit 48 |
| GK110 FMAD, DMAD, DMUL, FMUL | short-immediate form | A negated product flips bit 59 (the immediate's sign) |
| GK110 FMAD, DMAD, DMUL, FMUL | register and constant-buffer forms | A negated product sets bit 51 |
| GK110 FMUL | 32-bit immediate form | A negated product flips bit 54 |
| GK110 integer add (UADD) | all forms | The 2-bit add operation (bit 1 = negate source 0, bit 0 = negate source 1) has bit 0 flipped for a subtraction |
| GM107 FADD, DADD (`nv50_ir_emit_gm107.cpp`) | register, constant-buffer and 19-bit immediate forms | A subtraction flips bit 45 (source 1 negate) |
| GM107 FADD | 32-bit immediate form (opcode 0x08) | A subtraction flips bit 51 (the sign of the 32-bit float immediate at 51:20), not the negate bit 53 |
| GM107 FMUL | 32-bit immediate form (opcode 0x1e) | If source 0 negate XOR source 1 negate, flip bit 51 (the immediate's sign) |
| GM107 IADD | all forms | A subtraction flips bit 48 (source 1 negate in the register, constant-buffer and 19-bit immediate forms). The emitter applies the same flip in the 32-bit immediate form (opcode 0x1c), where bit 48 is bit 28 of the immediate at 51:20, which changes the constant instead of negating it; an encoder of its own should negate the immediate for a subtraction in that form instead of copying this |
| GM107 scheduling | control field | Write and read barrier fields start at 7 (none); setting a barrier first clears the 7 and then ORs the index in |
| GV100 32-bit immediate operand (`emitFormA_I32`, `nv50_ir_emit_gv100.cpp`) | any ALU form with an immediate | Source abs clears bit 63, source negate flips bit 63 (the float immediate's sign) |
| NV50 CVT (`nv50_ir_emit_nv50.cpp`) | long form | Source 0 negate flips bit 61 (word 1 bit 29), which the NEG operation also sets, so NEG of a negated source cancels |

## 7. Initialization: placing a program

- Fermi: the program start (header included) must be 0x40-byte aligned.
- Kepler to Volta (3D classes from KEPLER_A up to, not including, TURING_A): the first instruction must be 0x80-byte aligned, because
  the scheduling words are expected only at those positions. With the 0x50-byte header this means the header starts 0x30 bytes into a
  0x80-aligned block. Compute programs (no header) start 0x80-aligned. Codegen achieves the same from 0x40-aligned allocations that are
  0x70 bytes (graphics) or 0x40 bytes (compute) larger than needed: a graphics program starts 0x70 bytes in if the allocation address
  modulo 0x100 is 0x40 or 0xc0 and 0x30 bytes in if it is 0x00 or 0x80; a compute program starts 0x40 bytes in if bit 6 of the address
  is set.
- Turing and later: the header is 0x80 bytes; header and code start on a 0x80-byte boundary.
- Before Volta, shader addresses given to the 3D class are 32-bit offsets from the code segment base (the program region set with the
  class methods); from Volta they are full 64-bit virtual addresses (see the class documents).
- NVK appends the program's constant data (aligned to the minimum constant-buffer alignment: 64 bytes from TURING_A, 256 bytes
  before) after the code in the same upload and binds it as a constant buffer. Mesh shaders that write per-primitive outputs get a
  second header (a geometry-stage header, see 11.1) placed after the code, aligned the same way.
- Codegen relocations: branch and call targets that need absolute addresses (NV50 flow control, calls to built-in library functions)
  are recorded as (word, shift, mask, base) entries and patched at upload with the code position, the built-in library position or the
  data position: `word = (word & ~mask) | (((base + offset) shifted) & mask)`.

## 9. Memory management: per-thread and per-workgroup memory

- Local memory (`l[]`, register spills and private arrays): the size per thread is rounded up to 16 bytes and written to
  `SHADER_LOCAL_MEMORY_LOW_SIZE` in the SPH (24 bits, bytes per thread) or in the QMD for compute. The window and the backing
  buffer are set up by the class methods (see [NVC0Fermi.md](NVC0Fermi.md), [TuringAndLater.md](TuringAndLater.md)).
- `SHADER_LOCAL_MEMORY_HIGH_SIZE` is not the upper part of the size. NVIDIA's SPH specification says only that the low and high
  sizes together give the thread-private memory the program needs. The reverse-engineered sources describe two separate areas of
  the per-thread local window: envytools names the SPH words LMEM_POS_ALLOC (low) and LMEM_NEG_ALLOC (high)
  (`rnndb/graph/gf100_shaders.xml`) and the Fermi compute methods 0x204/0x208 (NVIDIA's `SET_SHADER_LOCAL_MEMORY_LOW_SIZE` and
  `_HIGH_SIZE`, `cl90c0.h`) LOCAL_POS_ALLOC and LOCAL_NEG_ALLOC, each 24 bits and 16-byte aligned (`gf100_compute.xml`); its
  disassemblers name system registers 0x36 and 0x37 "size of the positive local area" and "lowest valid address of the negative
  local area" (`envydis/gf100.c`), "lmemlosz" and "lmemhioff" on Maxwell (`envydis/gm107.c`). So the low size covers local
  addresses from 0 upwards and the high size a second area at the top of the window, addressed with negative (wrapping) offsets.
  Mesa never uses the second area: codegen writes 0 to the high size in every QMD (`nve4_compute.c`) and never sets SPH word 2
  bits 23:0, and NAK writes size bits 55:32 there, which is 0 for every size below 4 GiB. A driver should write 0 to the high
  size and put all local memory in the low area. How the hardware lays out the negative area (whether `l[-n]` reaches it and how
  the window size must account for it) is not documented (Open gaps).
- Call/return/sync (CRS) stack, Fermi to Pascal: the hardware holds 16 reconvergence entries per warp on chip; deeper nesting
  spills to local memory in the area given by `SHADER_LOCAL_MEMORY_CRS_SIZE` (bytes per warp). The 16 on-chip entries are
  documented by envytools (`gf100_shaders.xml`: with a size of 0 only the 16 on-chip slots exist, and the area holds 48 slots
  per 0x200 bytes; `gf100_compute.xml`, method 0x20c WARP_CSTACK_SIZE: x * 0x200 bytes allow a call chain x * 48 deep, so
  whether the 16 on-chip slots come in addition to the spilled ones is not stated), and NVIDIA's SPH specification calls the
  field the additional, off-chip call/return stack and gives its limits: a multiple of 512 bytes, at most 1 MiB.
  NAK sizes the spill area from the maximum nesting depth d: 0 bytes if d <= 16, 1024 bytes if d <= 32, otherwise
  `(d + 32) * 16` rounded up to a multiple of 512, that is 16 bytes per entry, more than envytools' 48 entries per 512 bytes
  (about 10.7 bytes each) would need; codegen's (commented-out) formula `((2 * depth + 47) / 48) * 0x200` follows envytools
  (it would OR the value into header word 2, the high local-memory size, not word 3, so it must not be copied as written), and
  codegen's compute QMDs use a fixed 0x800 (`nve4_compute.c`). NAK's larger size is safe either way. The value goes to the SPH or
  the QMD. Volta and later have no CRS stack (convergence barriers are registers).
- Shared memory: sized per workgroup in the QMD (compute, task and mesh); the QMD field has 256-byte granularity. For task and mesh
  shaders shared memory lives in the ISBE attribute space, allocated in 128-byte lines and accessed in 1- or 4-byte units. Ampere and
  later configure the shared/L1 split per SM from 0, 8, 16, 32, 64,
  100 KiB (SM 8.6, 8.9, 12.x), up to 164 KiB (SM 8.0, 8.7) or 228 KiB (SM 9.0, 10.x).
- On Kepler, a shader that uses local memory must also set `DOES_LOAD_OR_STORE` in the SPH; NAK sets it on all generations when the
  shader accesses global memory, and `DOES_GLOBAL_STORE` when it writes it, `DOES_FP64` when it uses double precision.

## 11. Rendering and compute state

### 11.1 Shader program header

The SPH is 20 32-bit words (version 3, Fermi to Volta, 0x50 bytes) or 32 words (version 4, Turing and later, 0x80 bytes). Type 1 is
used by vertex, tessellation-control ("tessellation init"), tessellation-evaluation ("tessellation") and geometry programs; type 2 by
pixel programs. All fields are listed in [ShaderIsa.ProgramHeader.md](ShaderIsa.ProgramHeader.md). Bits count from bit 0 of word 0.

Common part (version 3 names; the differences of version 4 follow the table):

| Bits | Field | Values |
|---|---|---|
| 4:0 | SPH_TYPE | 1 = VTG, 2 = PS |
| 9:5 | VERSION | 3 or 4 |
| 13:10 | SHADER_TYPE | 1 vertex, 2 tessellation init, 3 tessellation, 4 geometry, 5 pixel |
| 14 | MRT_ENABLE | pixel: outputs go to each render target separately (NAK always sets it; clear means colour 0 is broadcast). NVIDIA's SPH specification: ANDed with the 3D class `SetCtMrtEnable`, so the driver can force broadcast; per-target blend enables are unaffected |
| 15 | KILLS_PIXELS | pixel program may discard (NAK also sets it when the depth/stencil attachment is read in the same pass). SPH specification: when clear, KIL is a no-op and raises an exception; when set, early Z and Zcull's visible-pixel counting are turned off |
| 16 | DOES_GLOBAL_STORE | SPH specification: when clear, global stores, atomics and SUST are dropped and raise an exception (STL to local memory still works) |
| 20:17 | SASS_VERSION | NAK writes 1 |
| 25:21 | RESERVED_COMMON_A | NAK uses bit 24 for geometry passthrough and bit 25 for ISBE space sharing in vertex programs |
| 26 | DOES_LOAD_OR_STORE | reserved in version 4. SPH specification: a power hint; when clear, every LD/ST variant is dropped, and with a CRS size of 0 the load/store path may be powered down |
| 27 | DOES_FP64 | reserved in version 4. SPH specification: when clear for all work on an SM, the FP64 unit may be powered down and FP64 instructions are dropped |
| 31:28 | STREAM_OUT_MASK | geometry: one bit per transform-feedback stream; a disabled stream is never written even with a buffer bound |
| 55:32 | SHADER_LOCAL_MEMORY_LOW_SIZE | bytes per thread, multiple of 16, bits 23:0 of the size |
| 63:56 | PER_PATCH_ATTRIBUTE_COUNT | tessellation init |
| 87:64 | SHADER_LOCAL_MEMORY_HIGH_SIZE | size of a second, negatively addressed local area, not the upper size bits; write 0 (section 9) |
| 95:88 | THREADS_PER_INPUT_PRIMITIVE | geometry invocations, or the output patch size of tessellation init (threads per patch); unused by other stages |
| 119:96 | SHADER_LOCAL_MEMORY_CRS_SIZE | bytes per warp, multiple of 512, at most 1 MiB; reserved in version 4 |
| 123:120 | OUTPUT_TOPOLOGY | geometry: 1 point list, 6 line strip, 7 triangle strip |
| 127:124 | RESERVED_COMMON_B | see the per-patch count below |
| 139:128 | MAX_OUTPUT_VERTEX_COUNT | geometry: 1 to 1024; OUT instructions beyond it are dropped |
| 147:140 | STORE_REQ_START | first attribute that can be read back after being written (below) |
| 151:148 | RESERVED_COMMON_C | see the per-patch count below |
| 159:152 | STORE_REQ_END | last such attribute; START > END means none |

Version 4 removes DOES_LOAD_OR_STORE, DOES_FP64 and the CRS size (Volta and later have no CRS stack; NAK still writes the first two
through the version 3 positions), names bit 183 IMAP_VPRS_TABLE_INDEX, adds viewport-mask bits, and adds the pixel fields
READS_INTERLOCK_TICKET (bit 610, the program reads the fragment-interlock ticket) and USES_INNER_COVERAGE (bit 611, underestimate
conservative rasterization).

Input and output maps (IMAP/OMAP) are bit masks over the attribute space (11.2): one bit per 32-bit attribute component, set when the
program reads (IMAP) or writes (OMAP) it.

| Map | Covers attribute addresses | Type 1 bits | Type 2 bits |
|---|---|---|---|
| IMAP system values A/B | 0x000-0x07c (one bit per word) | 191:160 | 191:160 |
| IMAP generic vectors | 0x080-0x27c (128 components) | 319:192 (1 bit each) | 447:192 (2 bits each: 0 unused, 1 constant/flat, 2 perspective, 3 screen-linear) |
| IMAP system values C | 0x2c0-0x2fc (clip distances, point sprite, fog, tessellation coordinate, instance and vertex id) | 351:336 | 479:464 |
| IMAP system values D | 0x3a0-0x3bc | 399:392 (1 bit each) | 575:560 (2 bits each) |
| OMAP system values A/B | 0x000-0x07c | 431:400 | |
| OMAP generic vectors | 0x080-0x27c | 559:432 | |
| OMAP system values C | 0x2c0-0x2fc | 591:576 | |
| OMAP system values D | 0x3a0-0x3bc | 639:632 | |
| OMAP targets | render targets 0-7, 4 bits (R, G, B, A) each | | 607:576 |
| OMAP sample mask, depth | | | 608 (sample mask), 609 (depth) |
| Per-vertex IMAP (version 4) | generic components read per vertex (barycentric) | | 799:672 |

Attribute addresses 0x280-0x2bf (fixed-function front and back colours) are not handled by NAK. `STORE_REQ_START`/`STORE_REQ_END`
hold the first and last attribute word index (address / 4) written with AST or ISBEWR; NAK starts them at 0xff and 0 and widens them
per store. Their meaning, from NVIDIA's SPH specification: an output attribute normally cannot be read back by the program
that wrote it, because the attribute buffer slot exists only if the next stage reads it; attributes in the START..END range are
kept whether or not the next stage reads them, so the program may store an output and load it back later (ALD of an output),
which saves registers. The range is ignored for geometry and pixel programs (a geometry program may not read its outputs back,
since one thread emits many vertices).

Per-patch attribute count: the tessellation-init program writes the number of per-patch attribute words it outputs (the
highest end address / 4 over its patch-space stores). NAK writes it to PER_PATCH_ATTRIBUTE_COUNT and, on every generation it
supports, also stores the count's low 4 bits in RESERVED_COMMON_B (127:124) and its high 4 bits in 151:148 (bits 3:0 of
RESERVED_COMMON_C). The reason is in codegen (`nvc0_tcp_gen_header`, `nvc0/nvc0_program.c`): from GM107 (Maxwell) the hardware
reads the per-patch output count from these two nibbles, while NVIDIA's compiler still fills the old field as well; codegen
writes the new position only for GM107 and later, NAK for all chips (harmless before Maxwell, where the bits are reserved and
NVIDIA's 2015 SPH specification still lists them as reserved). Codegen counts the per-patch words as 6 when only the
tessellation levels are written and as 8 + 4 x (number of per-patch vec4 outputs) otherwise, the same "highest address / 4"
as NAK. The nibbles share words 3 and 4 with OUTPUT_TOPOLOGY and the STORE_REQ fields, so an encoder must merge them rather than
overwrite those words.

Patch-space accesses (ALD.P/AST.P, section 11.2) set no IMAP or OMAP bits: NAK marks IMAP/OMAP only for per-vertex attributes. The
IMAP system-value A/B bits follow the rule bit = 160 + address / 4 for the per-vertex addresses 0x000-0x07c (for example bit 184 is the
primitive ID at 0x060, bits 188-191 the position at 0x070-0x07c). The version 3 header and NVIDIA's SPH specification
(ImapSystemValuesA) name bits 164-169 as tessellation levels (LOD left, right, bottom, top, interior U, V) and the matching OMAP
bits 404-409 (OmapSystemValuesA) likewise; the specification gives them no further meaning. NAK and codegen never set them, since
tessellation levels are read and written in patch space, which has no map bits, and both pass conformance that way. A driver
leaves them 0; what setting them would do is unknown (Open gaps).

NVIDIA's SPH specification also defines the fixed-function maps that NAK leaves at zero: IMAP/OMAP colour (front and back,
diffuse and specular, RGBA; 16 bits in type 1 headers at the colour addresses 0x280-0x2bc; in type 2 the diffuse and specular
colour components with 2 bits each, the same PixelImap values as the generic vectors) and ten fixed-function texture coordinate
vectors (S, T, R, Q; 40 bits in type 1, 80 bits in type 2), followed by 8 (type 1 IMAP and OMAP) or 16 (type 2 IMAP) bits that the 2015 specification calls reserved and the version 4
headers use for system values D (table above).
Note that the specification's prose swaps the SphType values (it says PS = 1); its tables, the class headers and both Mesa
compilers use VTG = 1 and PS = 2.

A tessellation-evaluation program must have the OMAP system-value C bits of the tessellation coordinate (u and v at 0x2f0 and 0x2f4,
OMAP bits 588 and 589) set even though it only reads the coordinate; without them the hardware raises an SPH error. NAK always sets
them.

Which SHADER_TYPE each stage uses: vertex 1; tessellation control 2; tessellation evaluation 3; geometry 4; pixel 5 (SPH type 2).
Task programs use the vertex type; mesh programs use the tessellation type when a task stage precedes them and the vertex type
otherwise. Version 4 headers are written for SM 7.3 and later, version 3 before. NAK always writes SASS_VERSION = 1. DOES_LOAD_OR_STORE
is set when the program accesses global memory, or on Kepler when it uses any local memory; DOES_GLOBAL_STORE when it writes global
memory; DOES_FP64 when it uses double precision. A vertex program sets bit 25 (ISBE space sharing) only when no attribute load
(ALD, ISBERD) can execute after an attribute store (AST, ISBEWR) on any path through the program; NAK's analysis calls the
condition "inputs and outputs can overlap" (`can_isbe_space_sharing_be_enabled`, `nak/ir.rs`), that is, the hardware may place the
vertex's outputs in the attribute-buffer space of its inputs, so an input read after an output write could see the output.
Leaving the bit clear is always correct. NVIDIA's SPH specification lists bits 25:21 as reserved and envytools names only bit 24;
a geometry program sets bit 24 (envytools: PASSTHROUGH_ENABLE) for a passthrough geometry shader.

Compute shaders: NAK returns an all-zero header and the driver does not upload one.

Mesh shaders that use per-primitive outputs get an additional geometry header: type 1, SASS version 1, passthrough enabled, stream-out
mask 0, one thread per input primitive, output topology point list, max output vertices 1, and the primitive outputs as its OMAP.

### 11.2 Attribute address space (`a[]`)

Vertex, tessellation and geometry programs read inputs with ALD and write outputs with AST (OUT emits geometry vertices); pixel
programs read inputs with IPA. Addresses are bytes. There are two spaces: the per-patch space, reached with the patch flag of ALD/AST
(tessellation programs only), and the per-vertex space used by everything else.

Per-patch space:

| Address | Attribute |
|---|---|
| 0x000-0x00c | Tessellation outer levels (left, right, bottom, top) |
| 0x010, 0x014 | Tessellation inner levels (U, V) |
| 0x018-0x01c | Not used by NAK |
| 0x020 and up | Per-patch generic attributes |

Per-vertex space:

| Address | Attribute |
|---|---|
| 0x000-0x058 | System values A (NAK uses none of these addresses) |
| 0x05c | Viewport-relative (VPRS) table index |
| 0x060 | Primitive ID |
| 0x064 | Layer |
| 0x068 | Viewport index |
| 0x06c | Point size |
| 0x070-0x07c | Position x, y, z, w |
| 0x080-0x27c | Generic attributes 0-31, 16 bytes each |
| 0x280-0x2bc | Front/back colours (fixed function) |
| 0x2c0-0x2dc | Clip/cull distances 0-7 |
| 0x2e0, 0x2e4 | Point sprite coordinate s, t |
| 0x2e8 | Fog coordinate |
| 0x2f0, 0x2f4 | Tessellation coordinate u, v |
| 0x2f8 | Instance ID |
| 0x2fc | Vertex ID |
| 0x3a0 | Viewport mask |
| 0x3a8-0x3b0 | Barycentric coordinates, no perspective |
| 0x3b4-0x3bc | Barycentric coordinates, perspective |
| 0x3fc | Front face |

Codegen also uses 0x040 for the primitive ID as a geometry output on Fermi and, in its compute model, 0x00 (NTID), 0x0c (NCTAID), 0x18
(grid id) and 0x1c (work dimension) relative to its grid-info base.

### 11.3 Pixel shader outputs

A pixel program ends with its outputs in GPRs, read by the hardware at EXIT. Registers are assigned in order starting at R0: four
registers (R, G, B, A) for each render target whose OMAP target bits are non-zero, in increasing target order; then one register for
the sample mask if it is written (if depth is written but the mask is not, the register is still reserved and its value ignored); then
one register for depth. NAK models these as output addresses 16n for colour target n, 0x80 for the sample mask and 0x84 for depth.

### 11.4 Interpolation

IPA takes an attribute address, an interpolation mode and a sample mode. Codegen's mode encoding, which link-time fixups rewrite:

| Value | Interpolation mode | Value | Sample mode |
|---|---|---|---|
| 0 | linear (pass) | 0 | default (pixel centre) |
| 1 | perspective (multiply by 1/w) | 1 | centroid |
| 2 | flat (constant) | 2 | at offset (offset in a register) |
| 3 | screen colour (follows the flat-shade state) | 3 | at sample id |

Position of these fields, as the fixups patch them:

| Generation | Mode bits | Register operand |
|---|---|---|
| NV50 | per-sample flag: bit 48 (long) or bit 24 (short) | |
| SM 2.x / 3.0 | 4-bit value `mode \| sample << 2` at bits 9:6 | bits 31:26 (63 = none) |
| SM 3.2 | interpolation mode at 54:53, sample mode at 52:51 | bits 30:23 (255 = none) |
| SM 5.x | interpolation mode at 55:54, sample mode at 53:52 | bits 27:20 (255 = none) |
| SM 7.x | sample mode at 77:76 (0 default, 1 centroid, 2 offset), interpolation at 79:78 (0 pass/perspective, 1 flat, 2 screen colour) | |

Codegen also flips the select predicate of a SELP at upload to switch between per-sample and per-pixel paths or between MSAA and
non-MSAA: the bit is 52 (SM 2.x), 45 (SM 3.2), 42 (SM 5.x) or 90 (SM 7.x). The NV50 alpha test is a SET instruction whose condition
code (NV50 values)
is patched at bits 50:46 to the current alpha function.

### 11.5 Constant buffers

ALU instruction encodings carry a 4-bit constant-buffer index on Fermi and a 5-bit index from Kepler; the class methods bind the
buffers (see the class documents). Driver conventions:

NVK (Vulkan, NAK):

- Constant buffer 0 holds the root descriptor table (0x800 bytes):

| Offset | Size | Contents |
|---|---|---|
| 0x000 | 4 | Draw: base vertex. Compute: base workgroup x (0x000-0x008), group count (0x00c-0x014) |
| 0x004 | 4 | Draw: base instance |
| 0x008 | 12 | Mesh/task: group count x, y, z |
| 0x014 | 4 | Draw index |
| 0x018 | 4 | View index |
| 0x01c | 8 | Sample locations: one byte per sample, x in bits 3:0 and y in bits 7:4 (1/16 pixel units) |
| 0x024 | 16 | Sample masks: one 16-bit mask per sample (pass-sample masks) |
| 0x038 | 512 | Descriptor set addresses: 32 entries of {64-bit base address, 32-bit size, 32-bit zero} |
| 0x238 | 32 | Per set: index of its first dynamic buffer |
| 0x258 | 8 | printf buffer address |
| 0x260 | 0xa0 | Padding (keeps the next arrays inside 256-byte banks) |
| 0x300 | 1024 | Dynamic buffer descriptors: 4 words x 64 buffers, stored component-major |
| 0x700 | 256 | Push constants |

- On Turing and later, graphics shaders see the root table through the hardware root-table mechanism as eight 256-byte constant
  buffers starting at index 24 (buffer 24 + offset / 256, offset % 256 within it). NAK is told where the sample tables and the printf
  address are: buffer 0 at the offsets above, or for Turing graphics the corresponding buffer 24 + n and offset.
- The largest constant buffer is 64 KiB. The printf buffer is 0x40000 bytes.

Gallium nvc0 (codegen), driver buffer in slot 15 (slot 7 for compute shaders on GK104 and later), per shader stage s:

| Offset | Contents |
|---|---|
| 0x000 | Unused |
| 0x020 + 4i | Texture handles (Kepler and later) |
| 0x0c0 | Multisample sample-offset table |
| 0x100 | Compute: grid information. Fragment: framebuffer-fetch texture handle |
| 0x120 | User clip planes (vertex stages); compute: UBO information, 16 bytes per buffer |
| 0x1a0 | Fragment: sample positions. Vertex: draw parameters |
| 0x2a0 + 16i | Buffer (SSBO) information |
| 0x4a0 + 64i | Surface (image) information |
| 0x6a0 | Performance-monitor information |
| 0x6b0 + 64i | Bindless image information |

User constant buffers are at `s << 16` and the auxiliary data at `(6 + s) << 16` in the driver's constant area (64 KiB per stage,
six stages), followed by the vertex runout data at `12 << 16`. The texture-handle table (0x020, 40 entries), the framebuffer-fetch
handle and the bindless image table exist from GK104 on; Fermi binds textures by slot instead.

Gallium nv50 (codegen): constant slots 123 (vertex), 124 (geometry), 125 (fragment), 126 (compute) hold user data and 127 auxiliary
data, which every program sees as `c15[]` (the auxiliary buffer is 64 KiB): user clip planes at 0x000, multisample texture tables
at 0x080, multisample information at 0x280, sample positions at 0x380, alpha reference at 0x3c0, buffer information at 0x3c4 + 48i,
memory-barrier scratch at 0x6c4 (a global read used to emulate MEMBAR), an area 0x800 bytes before the end that compute programs only
read for their memory barriers, and the vertex runout (four floats) in the last 16 bytes.

### 11.6 Built-in library

Codegen links a per-generation library (32-bit unsigned and signed division, 64-bit float reciprocal and reciprocal square root on
Fermi to Maxwell) into the driver's code area and calls it with absolute addresses. Integer division uses a reciprocal recurrence:
find z with `2^32 - b <= b * z < 2^32`, then the quotient q satisfies `q - 1 <= (a * z) >> 32 <= q`, corrected with one compare. NAK
expands these operations inline.

## 14. Interrupts: shader errors

When an SM raises an error, the graphics engine reports it per TPC (see [NVC0Fermi.md](NVC0Fermi.md) for the trap tree). Registers,
with `TPC(g, t) = 0x504000 + g * 0x8000 + t * 0x800`:

| Generation | Warp error | Global error |
|---|---|---|
| Fermi to Pascal | TPC + 0x648 (write 0 to clear) | TPC + 0x650 (write back the value to clear) |
| Volta and later | TPC + 0x730 + sm * 0x80, sm = 0 or 1 | TPC + 0x734 + sm * 0x80 |

Warp error codes (low 16 bits): 0x01 stack error, 0x02 API stack error, 0x03 return with empty stack, 0x04 PC wrap, 0x05 misaligned PC,
0x06 PC overflow, 0x07 misaligned immediate-constant address, 0x08 misaligned register, 0x09 illegal instruction encoding, 0x0a
instruction not allowed with this SPH, 0x0b illegal instruction parameter, 0x0c invalid constant address, 0x0d register out of range,
0x0e address out of range, 0x0f misaligned address, 0x10 invalid address space, 0x11 illegal instruction parameter (second kind), 0x12
invalid LDC constant address, 0x13 geometry SM error, 0x14 divergent, 0x15 warp exit.

Global error bits: 0 SM-to-SM fault, 1 L1 error, 2 multiple warp errors, 3 physical stack overflow, 4 breakpoint interrupt, 5
breakpoint pause, 6 single step complete, 29 ECC single-bit error, 30 ECC double-bit error, 31 timeout.

TPC + 0x508 is the TPC exception status. Its bits as the Linux trap handler decodes them, with the register that holds each unit's
error and how it is cleared:

| Bit | Unit | Error register | Clear |
|---|---|---|---|
| 0 | TEX | TPC + 0x224 | write 0xc0000000 |
| 1 | SM (MP) | the warp and global error registers above | as in the table above |
| 2 | POLY | TPC + 0x084 | write 0xc0000000 |
| 3 | L1C | TPC + 0x48c | write 0xc0000000 |
| 4 | MPC | TPC + 0x430 | write 0xc0000000 |

Any other bit is reported as unknown.

Enabling SM error reporting (done for every GPC g and TPC t during graphics-engine initialisation, after TPC + 0x508 and TPC + 0x50c
are written with 0xffffffff and TPC + 0x084 with 0xc0000000):

| Chips | Writes |
|---|---|
| Fermi and Kepler (GF100-GF119, GK104, GK110, GK110B, GK208) | TPC + 0x644 = 0x001ffffe; TPC + 0x64c = 0x0000000f |
| Maxwell (GM107, GM200) | TPC + 0x644 = 0x00dffffe; TPC + 0x64c = 0x00000005 |
| Pascal (GP100, GP102, GP104, GP107, GP10B) | TPC + 0x644 = 0x00dffffe; TPC + 0x64c = 0x00000105 |
| Volta, Turing, Ampere (GV100, TU102 family, GA102 family) | for sm = 0 and 1: TPC + 0x610 = 0x00000001; TPC + 0x72c + sm * 0x80 = 0x00000004 |

GK20A and GM20B have no such step in the Linux driver; NVIDIA's own Tegra driver nvgpu programs them (below).

#### Register names and fields (nvgpu)

NVIDIA's Tegra driver nvgpu (generated headers `hw_gr_gk20a.h`, `hw_gr_gm20b.h`, `hw_gr_gp10b.h`, `hw_gr_gv11b.h`) names these
registers; its headers for the discrete GP106 (`hw_gr_gp106.h`) and GV100 (`hw_gr_gv100.h`) give the same offsets and fields
as GP10B and GV11B, and nvgpu programs those chips with the GM20B and GV11B masks. Offsets are from `TPC(g, t)`; before Volta the same registers exist in a broadcast copy that writes every TPC of every
GPC at `0x419800 + offset` (for example 0x419e44 for 0x644, 0x419d0c for 0x50c); Volta's broadcast copies of the per-SM
registers (all SMs) are at 0x419ea8 (warp report mask), 0x419eac (global report mask) and 0x419eb4 (global error). Fermi to Pascal
(one SM per TPC):

| Offset | nvgpu name | Fields |
|---|---|---|
| 0x508 | TPCCS_TPC_EXCEPTION | bit 0 TEX pending, bit 1 SM pending (Linux also decodes 2 POLY, 3 L1C, 4 MPC, table above) |
| 0x50c | TPCCS_TPC_EXCEPTION_EN | bit 1 SM exception enable (Volta adds bit 4 MPC) |
| 0x60c | SM_DBGR_STATUS0 | bit 0 SM in trap mode, bit 4 locked down |
| 0x610 | SM_DBGR_CONTROL0 | bit 0 debugger mode, bit 1 stop on any warp, bit 2 stop on any SM, bit 3 single-step mode, bit 30 run trigger, bit 31 stop trigger |
| 0x624, 0x628, 0x750 | SM_DBGR_BPT_PAUSE_MASK (0, 1, 2) | one bit per warp (GM20B) |
| 0x634, 0x638, 0x758 | SM_DBGR_BPT_TRAP_MASK (0, 1, 2) | one bit per warp (GM20B) |
| 0x644 | SM_HWW_WARP_ESR_REPORT_MASK | one bit per warp error, below |
| 0x648 | SM_HWW_WARP_ESR | bits 15:0 error code; Pascal adds bit 24 address valid and bits 27:25 address error type |
| 0x64c | SM_HWW_GLOBAL_ESR_REPORT_MASK | one bit per global error bit |
| 0x650 | SM_HWW_GLOBAL_ESR | global error bits |
| 0x654 | SM_HWW_WARP_ESR_PC | PC of the faulting warp |
| 0x698 | SM_CFG | bits 15:0 SM id |
| 0x69c | SM_ARCH | bits 7:0 warp count, bits 19:8 SPA version, bits 31:20 SM version |

Volta and later (two SMs per TPC; per-SM registers at `+ sm * 0x80`, sm = 0 or 1):

| Offset | nvgpu name | Fields |
|---|---|---|
| 0x330 | SM_ARCH | as above |
| 0x608 | SM_CFG | bits 15:0 TPC id |
| 0x60c | SM_TPC_ESR_SM_SEL | bit 0 SM 0 has an error, bit 1 SM 1 has an error |
| 0x700 | SM0_DBGR_STATUS0 | as above |
| 0x704 | SM0_DBGR_CONTROL0 | as above |
| 0x708, 0x70c | SM0_WARP_VALID_MASK 0, 1 | one bit per warp |
| 0x710, 0x714 | SM0_DBGR_BPT_PAUSE_MASK 0, 1 | |
| 0x718, 0x71c | SM0_DBGR_BPT_TRAP_MASK 0, 1 | |
| 0x728 | SM0_HWW_WARP_ESR_REPORT_MASK | |
| 0x72c | SM0_HWW_GLOBAL_ESR_REPORT_MASK | |
| 0x730 | SM0_HWW_WARP_ESR | bits 15:0 error code, bits 23:16 warp id, bits 27:24 address error type |
| 0x734 | SM0_HWW_GLOBAL_ESR | |
| 0x738, 0x73c | SM0_HWW_WARP_ESR_PC, _PC_HI | 64-bit PC of the faulting warp |

Warp error codes added by nvgpu to the list above (named only in its Volta headers, `hw_gr_gv11b.h` and `hw_gr_gv100.h`): 0x16
stack overflow, 0x17 MMU fault, 0x18 texture format, 0x19 texture layout, 0x20 MMU NACK. The pre-Volta headers name no error
codes beyond "none", but their report masks already have stack-overflow and MMU-fault bits. The warp report mask has bit n for
code n for codes 0x01-0x14, 0x16 (stack overflow, bit 22) and 0x17 (MMU fault, bit 23); MMU NACK (code 0x20) is bit 26 (Volta).
Codes 0x15, 0x18 and 0x19 have no report bit in any nvgpu header. The global
report mask uses the same bit positions as the global error register; Volta adds global bit 8, ERROR_IN_TRAP (an error while the
SM is already in the trap handler). nvgpu names no bit 8 for Pascal, where Linux sets it in the report mask (0x105).

What the Linux values mean with these names:

| Value | Meaning |
|---|---|
| 0x644 = 0x001ffffe (Fermi, Kepler) | report warp errors 0x01-0x14 |
| 0x644 = 0x00dffffe (Maxwell, Pascal) | report warp errors 0x01-0x14, stack overflow and MMU fault (the mask nvgpu writes for GM20B, register by register) |
| 0x64c = 0x0f (Fermi, Kepler) | report SM-to-SM fault, L1 error, multiple warp errors, physical stack overflow |
| 0x64c = 0x05 (Maxwell; nvgpu GM20B the same) | report SM-to-SM fault and multiple warp errors |
| 0x64c = 0x105 (Pascal) | the same plus bit 8 |
| 0x72c + sm * 0x80 = 0x04 (Volta and later) | report multiple warp errors only (nvgpu GV11B writes the same value and notes that the VAT alarm is deliberately not enabled) |

Linux leaves the Volta warp report mask (0x728) at its reset value. nvgpu GV11B writes it with stack error, API stack error, PC
wrap, misaligned PC, PC overflow, misaligned register, illegal instruction encoding, illegal instruction parameter, register out
of range, address out of range, misaligned address, invalid address space, invalid LDC constant address, stack overflow, MMU fault
and MMU NACK, through the broadcast register 0x419ea8, and writes both masks 0 when user space disables shader
exceptions with the class method SET_SHADER_EXCEPTIONS. nvgpu clears the global error register by writing 0xffffffff to it.

The Volta write `TPC + 0x610 = 1` of Linux has no counterpart in nvgpu GV11B: before Volta 0x610 is SM_DBGR_CONTROL0 (bit 0 =
debugger mode), but Volta moved the per-SM debugger control to 0x704, and no source names 0x610 on Volta (Open gaps).

Recovery: the handler logs both error words, clears them as in the first table and lets the channel's fault handling decide whether to
kill the context (see [NVC0Fermi.md](NVC0Fermi.md) and [MemoryAndFifo.md](MemoryAndFifo.md)). Tesla reports SM traps differently
(see [NV50Tesla.md](NV50Tesla.md)).

## 16. Quirks and workarounds

- Kepler A scheduling and encodings: SM 3.0 uses the Fermi encodings with the SM 3.0 scheduling word, not the GK110 encodings.
- On Kepler the hardware interlock (a 32-cycle stall according to NAK, a re-issue every cycle according to envytools, 6.3) makes
  wrong stall counts slow, not incorrect; from Maxwell, wrong control fields give wrong results.
- NAK inserts a NOP with stall 2 after every instruction with an execution latency above 1 (step 5 in 6.6), following NVIDIA's
  compiler, without a known reason.
- Volta reserves two GPRs per thread for the program counter: allocate at most 253.
- From Maxwell the hardware reads the tessellation-init program's per-patch attribute count from header bits 127:124 and 151:148
  (formerly reserved); NVIDIA's compiler, codegen and NAK also keep it in PER_PATCH_ATTRIBUTE_COUNT (11.1).
- A tessellation-evaluation program must set the OMAP bits of the tessellation coordinate or the hardware reports an SPH error (11.1).
- On Maxwell and Pascal a branch target must never be a control word. NAK starts every basic block at a bundle boundary (the label
  is the first instruction after the control word); codegen packs blocks densely and, when a target's position is a multiple of 0x20
  (a control word), points the branch 8 bytes further, at the first instruction of that bundle.
- HMMA/IMMA on SM 12.x need longer distances than the SM 10.0 tables give; NAK pads all Blackwell lookups (6.6).
- On SM 3.0, MEMBAR must wait for outstanding predicate and carry writes.
- TEXDEPBAR counts above 62 are avoided even though 63 is encodable.
- SPH power and permission bits (DOES_GLOBAL_STORE, DOES_LOAD_OR_STORE, DOES_FP64, KILLS_PIXELS) silently turn the matching
  instructions into no-ops when clear, and DOES_GLOBAL_STORE and KILLS_PIXELS also raise an exception (NVIDIA SPH specification,
  11.1): a missing bit shows up as lost stores or discards, not as a decode error.
- `SHADER_LOCAL_MEMORY_HIGH_SIZE` is a separate local area, not the size's upper bits (9); write 0.
- Codegen's GM107 IADD flips bit 48 for a subtraction even in the 32-bit immediate form, where that bit belongs to the immediate
  (6.7).

## 17. Kernel-to-user interface

The kernel does not touch shader code: programs are written by user space into GPU memory and referenced by class methods or the QMD.
The kernel's only shader-related duty is reporting the SM errors of section 14 and providing the local-memory and CRS backing buffers'
mappings for the channel (see [MemoryAndFifo.md](MemoryAndFifo.md) and [GspRm.md](GspRm.md) for GSP-managed chips).

What a compiler must hand to the driver besides the code (NAK's `nak_shader_info`, `src/nouveau/compiler/nak.h`), because the driver
programs these into class methods or the QMD:

| Item | Use |
|---|---|
| GPR count | used GPRs + 2 reserved on Volta and later, at least 4 (`SET_PIPELINE_REGISTER_COUNT`, QMD register count) |
| Control-barrier count | number of `BAR` barriers used (0 or 1 for Vulkan; QMD barrier count) |
| Local memory size per thread, CRS size per warp | SPH words 1-3 (11.1) and the driver's local-memory window sizing (9) |
| Compute: workgroup size (3 x 16 bits), shared memory size | QMD; shared memory rounded as in section 9 |
| Pixel: writes depth, reads sample mask, post-depth coverage, sample shading, early fragment tests, depth min/max bounded | 3D-class state |
| Tessellation evaluation: domain (isoline 0, triangle 1, quad 2), spacing (integer 0, fractional odd 1, fractional even 2), counter-clockwise, point mode | tessellation unit state |
| Mesh: max primitives, max vertices, workgroup size, shared memory, topology (points 0, lines 1, triangles 4), whether a geometry header is needed, whether a task stage precedes | mesh/task state |
| Task: workgroup size, payload and shared memory sizes | task state |
| Vertex-pipeline outputs: writes layer, point size, VPRS table index; clip and cull distance enables; transform-feedback layout (per buffer: stride, stream, attribute count and a list of up to 128 attribute word indices) | 3D-class state |
| SPH (32 words) and, for mesh, the extra geometry SPH | uploaded before the code (7) |

The QMD itself (`nak/qmd.rs`) is documented in [TuringAndLater.Qmd.md](TuringAndLater.Qmd.md) and [MaxwellPascal.md](MaxwellPascal.md).

## 18. Implementation checklist

1. Map the chipset to an SM (1.1) and pick the encoder: NV50, Fermi (also Kepler A with scheduling words), Kepler B, Maxwell/Pascal,
   or the 128-bit format.
2. Implement the register files and limits (5.1): 63/255/253 GPRs, zero register, 7 predicates, uniform files from SM 7.5.
3. Implement the operand forms of the generation: register, constant buffer (byte or word offsets as per 6.2-6.5), 20-bit or 32-bit
   immediates (float immediates need their low 12 bits zero in the 20-bit form), uniform register forms on SM 7.5+.
4. Encode each instruction from the companion tables; encode the guard predicate (5.2).
5. Frame the program: NV50 short/long pairing; Kepler scheduling words every 7 instructions; Maxwell control words every 3 with
   block-aligned bundles; per-instruction control fields from Volta.
6. Compute branch offsets with the correct base (6.1-6.5) after the final layout, including scheduling words.
7. Fill stalls, scoreboards, wait masks and yield bits (6.6) with the latency rules of the generation; add the stall-2 NOP after
   long-execution instructions; on Kepler insert TEXDEPBAR for texture results.
8. For graphics stages build the SPH (11.1) from the attribute usage (11.2), outputs (11.3), local memory and CRS sizes (9): set
   DOES_GLOBAL_STORE, DOES_LOAD_OR_STORE, DOES_FP64 and KILLS_PIXELS whenever the program may need them (a clear bit drops the
   instructions), write the per-patch count into both places on Maxwell and later, and write 0 to the local-memory high size.
9. Place the program with the generation's alignment (7) and upload header and code; for compute fill the QMD instead.
10. Bind the constant buffers the driver convention expects (11.5).
11. Test: compare encodings against Mesa's NAK or codegen output for the same instruction (both compilers have disassembly dumps under
    `NAK_DEBUG=print` and `NV50_PROG_DEBUG`), then run conformance tests. Enable the warp and global report masks (14) during
    graphics-engine initialisation so that illegal encodings, SPH mismatches and bad addresses trap instead of failing silently,
    and decode the warp error code, the warp PC register and SM_TPC_ESR_SM_SEL (Volta and later) on every trap.

## 19. Open gaps

Nothing in this document was checked on real hardware. The facts come from Mesa 3a97c266 and Linux 21eda3ea, and, where marked,
from nvgpu, NVIDIA's published documentation, envytools and the published studies listed in section 2.

Closed in this revision (kept here so a reader of an older copy can find the answers): GK210 (SM 3.7) resources (1.2); the
Turing-to-Ada use of the Volta encodings (1.1); the SM exception registers and report masks, including the meaning of TPC + 0x644,
0x64c and of the Volta 0x72c (14); the 16-entry on-chip CRS stack (9); the meaning of `SHADER_LOCAL_MEMORY_HIGH_SIZE` (9); why the
per-patch count is duplicated (11.1); the reuse bits and the published description of the yield bit (6.4, 6.5; its sense
disagrees with NAK and stays a hardware test); the NV50 encodings codegen does not use
([ShaderIsa.Nv50Envydis.md](ShaderIsa.Nv50Envydis.md)); codegen's post-encoding bit flips (6.7); and measured Volta latencies
(6.6). The QMD is not a gap: it is documented in [TuringAndLater.Qmd.md](TuringAndLater.Qmd.md) and
[MaxwellPascal.md](MaxwellPascal.md).

Unknown and not needed by a driver (no public source answers them, but a driver that follows the rule given for each, as NAK
and the Linux driver do, works without the answer; the experiment that would settle each is recorded for completeness):

- Kepler scheduling byte 0x80. NAK's comment calls it a "global memory bit" but never emits it; envytools lists it as unknown;
  codegen only costs it. Searched: NAK, codegen, envytools docs and envydis, the published Kepler assembler papers. To settle it on
  a GK104 or GK110: run a loop of dependent global loads and of ALU instructions with and without 0x80 ORed into their
  scheduling bytes and compare cycle counts (CLOCKLO) and results; a change only on memory instructions confirms the NAK
  comment, no change anywhere means it is a hint the chip ignores.
- Why NVIDIA's compiler, and NAK after it, puts a NOP with stall 2 after every instruction with an execution latency above one
  cycle (6.6 step 5). NAK's own comment guesses at the yield bit. To settle it on a Maxwell and a Turing chip: remove the NOP after
  BAR, MEMBAR, branches and EXIT in a stress test (many warps, divergent control flow, `NAK_DEBUG` serial mode off) and look for
  wrong results or SM warp errors (14); also try replacing it by setting the yield bit on the long instruction itself.
- What the hardware does with the SPH tessellation-level map bits (IMAP 164-169, OMAP 404-409). NVIDIA's SPH specification names
  them but gives no meaning; NAK and codegen never set them. To settle it on any Fermi or later chip: set the IMAP bits in a
  tessellation-evaluation program and read per-vertex `a[0x010-0x024]` with ALD, and set the OMAP bits in a tessellation-init
  program and write those addresses; compare with the patch-space levels and check the SM warp error register for an SPH error
  (code 0x0a).
- The individual meaning of bytes 0 and 2 of the INVOCATION_INFO system register (0x1d). NAK and codegen only use their product
  plus the vertex index as an ISBE map index; envytools names the register but not its fields. To settle it on a Maxwell or later
  chip: in geometry programs with points, lines, triangles and adjacency inputs and 1 to 32 invocations, and in tessellation
  programs with different patch sizes, store the whole register for every thread and compare the bytes with the primitive size,
  the invocation count and the thread's position in the warp.
- The purpose of SPH bit 25 (ISBE space sharing) beyond NAK's "inputs and outputs can overlap": NVIDIA's specification lists it as
  reserved. To settle it on Turing: set it in a vertex program that loads an input after storing an output and see whether the
  load returns the stored value.
- The Volta and later write `TPC + 0x610 = 1` in Linux's `gv100_gr_init_shader_exceptions`. Before Volta 0x610 is the SM debugger
  control (nvgpu); on Volta nvgpu has no register at 0x610, and NVIDIA's published GV100 register manual
  (`nvidia-open-gpu-doc/manuals/volta/gv100/dev_graphics.ref.txt`) lists only the SM clock-gating registers of the TPC, not the
  SM debug and error block. To settle it on a Volta or Turing chip: read TPC + 0x610 before and after
  the write, and compare SM error reporting with the write left out.
- How the negative ("high") local-memory area is addressed (9): envytools names the bounds (system registers 0x36/0x37) but gives no
  layout, and Mesa never uses it. To settle it on Fermi or Maxwell: set a high size of 0x100 and a low size of 0x10, read system
  registers 0x36 and 0x37, and store to `l[-16]` and `l[0x20]` checking for address-out-of-range warp errors (code 0x0e).
No public source (a driver for these chips or features needs them):

- Hopper (SM 9.0) and Blackwell instructions that NAK does not emit (TMA, tensor memory, cluster operations): no open source,
  envytools included, encodes or documents them. They can only be learned by disassembling NVIDIA compiler output with NVIDIA's
  `nvdisasm` on SM 9.0/10.0 binaries, a proprietary tool that is not among the sources used here; the gap stays open until
  NVIDIA or an open-source project publishes the encodings.
- Hopper (SM 9.0) fixed latencies: NAK uses its conservative Volta-style rules (6.6) and no study has published measured values.
  To measure on a GH100: for each fixed-latency instruction, lower the stall count of a producer followed by a dependent consumer
  until the result becomes wrong (the method of Jia et al. 2018, section 4.1).

Needs a hardware test (a source documents the expected behaviour):

- Volta (SM 7.0/7.2) fixed latencies: Jia et al. (2018) measured 4 to 14 cycles (6.6), below NAK's values. Before using them,
  repeat that measurement on GV100 and GV11B with the method above; if any instruction needs more than the published value, keep
  NAK's.
- Blackwell HMMA/IMMA padding for WAR and WAW (6.6, [ShaderIsa.Latencies.md](ShaderIsa.Latencies.md)): derived by Mesa developers
  from RAW distances in NVIDIA-compiled SM 12.x code only and applied by NAK to WAR, WAW and SM 10.x as a precaution. To check on an SM 12.x and an SM 10.x chip:
  overwrite an HMMA source (WAR) or destination (WAW) with distances from the table value up to table value + 9 and see from which
  distance the results stay correct.
- SM 10.x BRA offset split (6.5): NAK's encoding passes Vulkan conformance on SM 12.x; it has not been run on a conformant SM 10.x
  configuration. Check on a GB10x with backward branches and branches of 64 or more instructions.
- Maxwell to Volta reuse flags (6.4): described by Jia et al. and maxas, never relied on by NAK and only partly by codegen. A
  compiler that sets them should verify on each generation that a flagged source followed by a write of the same register and a
  reuse of the slot returns the new value (expected: the assembler must not flag it; the hardware does not check).
- Sense of the Maxwell-and-later yield bit (6.4): Jia et al. and maxas describe the raw bit set as "stay on this warp", while
  NAK sets it where a warp is expected to give up the scheduler (BAR, BSYNC, NANOSLEEP). Either value is correct, only the
  speed differs. Check on a Maxwell and a Volta chip: run many warps that each spin on a BAR or NANOSLEEP loop with the bit set
  and clear, and compare the throughput of a second, independent group of warps on the same SM.
- Kepler `0x20 | n` stall byte: n + 1 cycles (NAK, codegen) or n cycles (envytools, 6.3). Time a chain of dependent ALU
  instructions with each value on a GK104 and GK110.
- Kepler 0x00 scheduling byte: 16 cycles (NAK comment) or 32 (envytools, codegen's cost model). Both are safe. Measure with
  CLOCKLO around a 0x00-scheduled instruction on a GK104.
- Pascal FSET/ISETP latency to a GPR: 12 cycles measured by Jia et al. against 6 in NAK and codegen (6.6). Check on a GP10x whether
  a consumer 6 cycles after an FSET writing a GPR reads the new value.
- The field meanings of the warp and global report masks (14) on discrete Kepler and Maxwell chips: nvgpu covers them only for
  the Tegra GK20A and GM20B. For Pascal and Volta nvgpu also has the discrete GP106 and GV100, whose headers give identical
  offsets and fields and which it programs with the GM20B and GV11B masks, so only Kepler and Maxwell discrete boards remain:
  trigger an illegal instruction (code 0x09) with its report bit cleared and set on a GK104/GK110 and a GM107/GM204 board and
  check that the trap follows the bit.

Coverage limits of the companion files:

- The codegen companion tables keep some expression-style rows (helper calls such as `emitNEG(pos, src)` and C-like conditions); the
  notation is explained in each file's introduction. The adjustments that codegen applies after a field is written are collected
  in 6.7; the NAK tables cover every instruction NAK encodes.
- [ShaderIsa.Nv50Envydis.md](ShaderIsa.Nv50Envydis.md) is reverse-engineered (envytools); where it and codegen disagree, codegen's
  forms are the ones run in the mainline driver.
