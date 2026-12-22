# Adreno A3xx-A8xx shader instruction set (ir3)

This document describes the instruction set of the unified shader processor (SP) used by Qualcomm Adreno GPUs from the A3xx to
the A8xx generation. The open-source compiler names it "ir3", and so does this document. It covers what a compiler, assembler,
disassembler or driver needs to produce and run shader code: the instruction categories and their binary encodings, the register
and constant files, synchronisation and delay rules, the way each shader stage receives its inputs and hands over its outputs,
and how a shader object is laid out in memory and loaded by the command processor.

Companion files:

- [Ir3ShaderIsa.Encodings.md](Ir3ShaderIsa.Encodings.md): one row per instruction encoding (mask/value, fixed bits, fields, the
  generations it applies to), the operand sub-encodings and all enumerations, generated from the instruction description files.
- [Ir3ShaderIsa.StageRegisters.md](Ir3ShaderIsa.StageRegisters.md): the A6xx-A8xx SP/HLSQ/VPC/VFD registers that describe a shader
  program, with their bitfields, generated from the register database.

Related documents: [AdrenoA2xx.Isa.md](AdrenoA2xx.Isa.md) (the unrelated A2xx instruction set), [AdrenoA3xx.md](AdrenoA3xx.md),
[AdrenoA4xx.md](AdrenoA4xx.md), [AdrenoA5xx.md](AdrenoA5xx.md), [AdrenoA6xx.md](AdrenoA6xx.md), [AdrenoA7xx.md](AdrenoA7xx.md) and
[AdrenoA8xx.md](AdrenoA8xx.md) (per-generation program-state registers and pipeline), [AdrenoCommandStream.md](AdrenoCommandStream.md)
(PM4 packets, including the load-state packets), [AdrenoGmu.md](AdrenoGmu.md) (power management).

## 1. Scope and identification

### 1.1 Generations and chips

The ISA is the same family on every generation from A3xx on; each generation adds instructions and changes a few encodings
(listed in the Gens column of [Ir3ShaderIsa.Encodings.md](Ir3ShaderIsa.Encodings.md)). A GPU is identified by its chip id
(read by the kernel driver from the GPU or the device tree, see the device documents). The compiler works with a "GPU id"
computed from it:

```
gpu_id = ((chip_id >> 24) & 0xff) * 100 + ((chip_id >> 16) & 0xff) * 10 + ((chip_id >> 8) & 0xff)
```

so chip id 0x06030001 is 630 and the generation is `gpu_id / 100`. Newer parts have chip ids such as 0x43050a01 (A740),
0x43051401 (A750) or 0x44050a31 (A840) for which this formula does not give a meaningful number; for every chip the generation and
sub-generation must be taken from a device table keyed by chip id (Mesa's `freedreno_devices.py`), not computed. Encoding conditions
in this document and its companion use `gen` = 3..8 and GPU-id thresholds (300, 400, 500, 600, 700, 800).

| Generation | Chips (GPU ids / marketing names) |
|---|---|
| A3xx | 305, 305B, 306A, 307 (an A306), 320, 330 |
| A4xx | 405, 420, 430 |
| A5xx | 505, 506, 508, 509, 510, 512, 530, 540 |
| A6xx gen1 low | 605, 608, 610, 612, 613, 702, 704 (A702/A704 are A6xx-class cores) |
| A6xx gen1 | 615, 616, 618, 619, 620, 630 |
| A6xx gen2 | 640, 680 |
| A6xx gen3 | 621, 623, 650 |
| A6xx gen4 | 643, 644, 660, 663, 690, 7c+ Gen 3, 7c+ Gen 3 Lite, 8c Gen 3 |
| A7xx gen1 | 710, 720, 722, 725, 730 |
| A7xx gen2 | 735, 740, 740 v3, X1-45, X1-85, A32 |
| A7xx gen3 | 750, 753 |
| A8xx gen1 | 810, 812, 825, 830, 831 |
| A8xx gen2 | 829, 840 (two parts, chip ids 0x44050a31 and 0x44050a21), X2-45, X2-85, X2-90 |

The device table matches a chip id either exactly or with the top 16 bits of a 48-bit id set to 0xffff, which stands for "any
speed bin" (for example 0xffff43050a01 for every A740).

### 1.2 Per-generation ISA parameters

| Parameter | A3xx | A4xx | A5xx | A6xx | A7xx | A8xx |
|---|---|---|---|---|---|---|
| Fibers per wave ("threadsize", single) | 8 | 32 | 32 | 64 (16 on A702) | 64 | 64 |
| Double wave size (128 fibers, FS and CS only) | no | no | no | all except 605, 608, 610, 612, 613 (A702/A704 have it) | yes | no (dual-wave dispatch instead) |
| Full GPR file (vec4 per fiber, compiler limit) | r0-r47 | r0-r47 | r0-r47 | r0-r47 | r0-r47 | r0-r47 |
| Shared (uniform) registers | no | no | r48-r55 | r48-r55 | r48-r55 | r48-r55 |
| Merged half/full registers | no | no | no | yes | yes | yes |
| Predicate registers | p0.x | p0.x | p0.x | p0.x-p0.w | p0.x-p0.w (scalar) | p0.x-p0.w |
| cat0 branch immediate | 16 bit | 20 bit | 32 bit | 32 bit | 32 bit | 32 bit |
| Instruction alignment (shader size unit) | 4 instr (32 B) | 16 instr (128 B) | 16 instr | 16 instr | 16 instr | 16 instr |
| Constant upload unit | 8 vec4 | 4 vec4 | 4 vec4 | 4 vec4 | 4 vec4 | 4 vec4 |
| Boolean type in registers | u32 | u32 | u16 | u16 | u16 | u16 |
| Private memory per-fiber unit | 128 B | 512 B | 512 B | 512 B | 512 B | 512 B (A8xx gen1 per-wave layout needs double, see 16) |
| Constant file (vec4) | 512 | 512 | 512 | 512 | 512 | 512 |
| Usable constants, VS/HS/DS/GS and FS (vec4) | 512 | 512 | 448 (top 64 hold UAV descriptors) | 512 (A702: 128) | 512 | 512 |
| Usable constants, compute (vec4) | 512 | 512 | 192 | 256 (A702: 128) | 512 | 512 |
| Early preamble | no | no | no | gen3 only (gen4: off) | yes | yes |
| Scalar ALU (uniform GPR writes) | no | no | no | gen3+ | yes | yes |
| ALU result delay (ALU / other consumer, slots) | 3 / 6 | 3 / 6 | 3 / 6 | 3 / 6 | 2 / 5 | 3 / 6 |
| Max waves per SP (compiler model) | 16 | 16 | 16 | 16 | 16 | 16; 32 on 829 and both 840 parts (16 per work group) |

Register-file budget per chip (`reg_size_vec4`, the number of vec4 full registers available per fiber slot when computing
occupancy, and `wave_granularity`, waves the budget is shared over), from the device table:

| Chip | reg_size_vec4 | wave_granularity | fibers_per_sp | Instruction cache (units of 16 instructions, section 9.4) |
|---|---|---|---|---|
| A3xx | 96 (marked "to confirm" in the source) | 2 | 512 | n/a |
| A4xx | 48 (not measured) | 2 | 256 | n/a |
| 505, 506, 510 | 64 | 1 | 64 × 16 | n/a |
| 508, 530 | 64 | 2 | 64 × 16 | n/a |
| 509, 512 | 96 | 1 | 64 × 16 | n/a |
| 540 | 96 | 2 | 64 × 16 | n/a |
| 605, 610 | 48 | 1 | 128 × 16 | 64 |
| 608, 612, 613 | 32 | 1 | 128 × 16 | 64 |
| 615, 616, 618, 619, 620, 630 | 96 | 2 | 128 × 16 | 64 |
| 640, 680 | 96 | 2 | 128 × 4 × 16 | 64 (marked uncertain in the source) |
| 621, 623, 650 | 64 | 2 | 128 × 2 × 16 | 127 |
| A6xx gen4 (643, 644, 660, 663, 690, 7c+/8c Gen 3) | 64 | 2 | 128 × 2 × 16 or 128 × 4 × 16 per part | 127 |
| 702 | 64 | 1 | 128 × 16 | 64 |
| A7xx | 96 | 2 | 128 × 2 × 16 | 127 |
| A8xx gen1 | 96 | 2 | 64 × 2 × 32 | 127 in the device table, inherited from A7xx; the vendor crash dump suggests a larger store (section 9.4) |
| A8xx gen2 | 128 | 2 | 64 × 2 × 32 | as A8xx gen1 |

`fibers_per_sp` is the per-SP private-memory multiplier (section 9.2). On A3xx and A4xx it is the per-SP size the vendor driver
programs, in per-fiber units (A4xx: four-quad mode; a compute shader in two-quad mode alone gets 128); on A5xx it is the lowest value
found not to fault in a spilling test; none of these is a documented hardware count. The A4xx fiber count per wave (32) is also
marked unconfirmed in the source. Other per-chip values the shader side needs: number of SPs
(A3xx: 1 on 305/306/307, 4 on 320/330; A4xx: 16 is used as an upper bound; A5xx: 1 on 505/506/508, 2 on 509/510/512, 4 on
530/540; A6xx+: equal to the number of CCUs in the device table), compute shared memory per SP (`cs_shared_mem_size`: 16 KiB on
605/608/610/612/613/702, 32 KiB on every other A3xx-A8xx part) and the compute local-buffer size (section 9.5).

Feature flags by generation group (A6xx+), which decide whether an instruction in the companion table may be emitted:

| Feature | First available |
|---|---|
| `flat.b`, `getlast`, `shfl`, `ldg.k`, `stc`, bindless `cat6` (`ldib.b`, `stib.b`, `atomic.b.*`, `resinfo.b`), `ldc.k`, four predicates, predication (`predt`/`predf`/`prede`), merged registers | A6xx |
| `dp2acc` | A6xx gen3 and gen4, every A7xx (not A6xx gen1/gen2; removed on A8xx) |
| `getfiberid`, `movs`, `isam.v`, SSBO immediate offsets, `sad`, `sel.b` with fneg, `dp4acc` | A6xx gen4 |
| `dp4acc` for signed×signed dot products (earlier parts: only unsigned and mixed-sign use; the reason is not given) | A7xx gen3, A8xx |
| `(eolm)`/`(eogm)` end flags, scalar predicates, `lock`/`unlock`, `alias`, `ccinv`, `stsc`, `mul.f.mul2`/`div2` forms, `mad32.u16` | A7xx |
| `ray_intersection`, image processing (`img_bindless.*`), `resbase`, `mad32.bf16`, 64-bit atomics | A7xx gen2 |
| `alias.rt`, `ldg.k` for inline uniforms, constants loaded by the preamble | A7xx gen3 |
| `mova.r` (two relative ranges), shared-register source on `ldc` (SP bit), cat3 `flut`/8-bit immediates | A8xx |

## 2. Sources

All information comes from the following files; paths are relative to the Mesa tree (commit 3a97c266, 27.0.0-devel) unless
marked "Linux" (tree at commit 21eda3ea, 7.4-rc7) or named after another tree (the rows after the Mesa and Linux ones). Qualcomm
publishes no ISA documentation; most of the encoding knowledge in these files was obtained by reverse engineering, so field
names and the meaning of some bits are the reverse engineers'. The only vendor material used is the Qualcomm KGSL kernel driver,
which contains no ISA description but does contain register setups, GPU crash-dump block sizes and a few vendor-compiled shader
binaries (decoded for this document, see sections 9.1 and 11.3.5).

| Path | Used for |
|---|---|
| `src/freedreno/isa/ir3.xml`, `ir3-common.xml` | top-level instruction bitset, common operand encodings, register naming |
| `src/freedreno/isa/ir3-cat0.xml` .. `ir3-cat7.xml` | encodings of every instruction category (generated table) |
| `src/freedreno/isa/encode.c`, `ir3-disasm.c` | how the isaspec description maps to binary |
| `src/freedreno/ir3/instr-a3xx.h` | opcode numbering, type, condition and rounding enums |
| `src/freedreno/ir3/ir3.h`, `ir3.c` | register numbering (`regid`), file sizes, binary layout, half/full rules |
| `src/freedreno/ir3/ir3_delay.c`, `ir3_legalize.c` | delay slots, `(ss)`/`(sy)` rules, `(ei)`, `(jp)`, end-of-shader rules, quirks |
| `src/freedreno/ir3/ir3_compiler.c`, `ir3_compiler.h` | per-generation limits (constants, branch stack, wave size) |
| `src/freedreno/ir3/ir3_shader.c`, `ir3_shader.h` | shader object layout, private memory, output/input tables |
| `src/freedreno/ir3/ir3_compiler_nir.c`, `ir3_context.c` | stage system values, fixed registers for chained stages, outputs |
| `src/freedreno/ir3/ir3_nir_lower_tess.c` | tessellation and geometry header layout, tess factor layout |
| `src/freedreno/ir3/ir3_ra.c`, `ir3_ra.h`, `ir3_shared_ra.c` | register-file model for merged half/full and shared registers |
| `src/freedreno/ir3/ir3_legalize_relative.c`, `ir3_alias.c`, `ir3_cp.c`, `ir3_lower_subgroups.c`, `ir3_nir_imul.py` | `(ul)`, alias tables, immediate forms, multiply sequences |
| `src/compiler/nir/nir_opcodes.py` | exact arithmetic of the ir3-specific operations (`umul_16x16`, `imadsh_mix16_ir3`, 24-bit multiplies) |
| `src/freedreno/common/freedreno_dev_info.py` | per-generation defaults (fibers per SP, wave granularity, compute local buffer) |
| `src/gallium/drivers/freedreno/ir3/ir3_const.h`, `src/freedreno/ir3/ir3_nir_analyze_ubo_ranges.c` | constant-file allocation and driver parameter layout |
| `src/freedreno/common/freedreno_devices.py`, `freedreno_dev_info.h` | chips, register budgets, feature flags and quirks |
| `src/freedreno/registers/adreno/a6xx.xml`, `a6xx_descriptors.xml`, `adreno_pm4.xml` | stage registers, UBO descriptor, `CP_LOAD_STATE6` |
| `src/freedreno/vulkan/tu_shader.cc`, `tu_pipeline.cc`, `tu_cmd_buffer.cc` | A6xx-A8xx program state, shader upload, constant and shared-constant upload |
| `src/gallium/drivers/freedreno/a3xx/fd3_program.c`, `a4xx/fd4_program.c`, `a5xx/fd5_program.c`, `ir3/ir3_const.h` | A3xx-A5xx upload and constants |
| Linux `drivers/gpu/drm/msm/adreno/a6xx_gpu_state.c`, `a6xx_gpu_state.h` | SP shader-block names in the GPU crash dump |
| `src/freedreno/ir3/ir3_compiler_nir.c` (sparse loads, `fsat`, `*add_sat`/`*sub_sat`, `convert_alu_types`, `load_sample_pos_from_id`, `load_workgroup_id`), `ir3_a6xx.c` (image loads), `ir3_nir.c` (sparse residency lowering), `ir3_nir_lower_load_sample_pos.c`, `instr-a3xx.h` (`sat_is_fsat`), `ir3/tests/disasm.c` | `.rck` residency check, `(sat)` on cat1 and integer cat2, `rgetpos`, A4xx compute system values |
| `src/gallium/drivers/freedreno/a4xx/fd4_compute.c`, `src/gallium/drivers/freedreno/ir3/ir3_const.h` (`ir3_emit_cs_driver_params`), `src/freedreno/registers/adreno/a3xx.xml`, `a4xx.xml` | A3xx/A4xx compute constant injection |
| `src/gallium/drivers/freedreno/a6xx/fd6_texture.cc`, `src/freedreno/vulkan/tu_cmd_buffer.cc`, `tu_clear_blit.cc`, `tu_descriptor_set.cc`/`.h`, `tu_device.cc` | `SP_xS_TSIZE`/`USIZE` contents, descriptor-set alignment the drivers use |
| `src/freedreno/common/freedreno_devices.py` (`a8xx_gen2`, 810/812 entries), `freedreno_dev_info.h` (`has_dual_wave_dispatch`), `vulkan/tu_shader.cc` (compute `THREADSIZE` comment) | A8xx texture prefetch, compute wave-size programming |
| Qualcomm KGSL (`reference/kgsl-msm8994/drivers/gpu/msm/adreno_a3xx.c` and `adreno_a4xx.c`: `_a3xx_pwron_fixup_fs_instructions`, `_a4xx_pwron_fixup_fs_instructions` and the command sequences around them; `reference/qcom-graphics-kernel/adreno_a5xx_packets.h`: `_a5xx_critical_pkts`, `_a5xx_critical_pkts_mem01`/`mem02` and the fixup table, placed by `adreno_a5xx.c` `a5xx_critical_packet_construct`; `reference/msm-3.4-kgsl/drivers/gpu/msm/adreno_a3xx.c`, an older A3xx setup) | vendor-compiled A3xx, A4xx and A5xx shader binaries and the A4xx compute setup that runs them (padding after `end`, `(ul)`, `a0.x` delay, `HLSQ_CL_*` values) |
| Qualcomm KGSL (`reference/qcom-graphics-kernel/adreno_a6xx_snapshot.c`, `reference/kgsl-gen8/adreno_gen7_*_snapshot.h`, `adreno_gen8_*_snapshot.h`) | sizes of the SP instruction RAM and instruction tag blocks per generation (section 9.4) |
| freedreno wiki, "A3xx shader instruction set architecture" (github.com/freedreno/freedreno/wiki) | the reverse engineers' early notes; agrees with the rest on `(ul)` marking the last relative-addressing instruction and on `sel` taking its condition from the middle source |

## 3. Hardware overview

The SP executes shader code for all stages (vertex, tessellation control "HS", tessellation evaluation "DS", geometry, fragment
"PS"/"FS" and compute). Fibers (invocations) are grouped into waves of 8 (A3xx), 32 (A4xx/A5xx) or 64 fibers (A6xx+; 128 in
"double" mode on A6xx/A7xx). All fibers of a wave execute the same instruction; divergent control flow is handled with an
execution mask, a hardware branch stack and explicit reconvergence points (`(jp)`).

Execution units, as seen from the ISA (each instruction category goes to one unit):

| Unit | Categories | Latency class |
|---|---|---|
| Flow control | cat0 | no result |
| ALU (vector, per fiber) | cat1, cat2, cat3 | fixed short pipeline (3 cycles on A3xx-A6xx and A8xx, 2 on A7xx) |
| Scalar ALU (A6xx gen3+) | cat1/cat2/cat3 writing shared or uniform registers | as ALU, tracked with `(ss)` |
| SFU (special functions) | cat4 | variable, tracked with `(ss)` |
| Texture | cat5 | variable, tracked with `(sy)` |
| Load/store | cat6 | local memory tracked with `(ss)`, global with `(sy)` |
| Barrier/cache | cat7 | synchronous |

The unit names, sizes and pipelines are inferred from the compiler's scheduling model; the hardware is not documented publicly.

Storage visible to a shader:

- **GPRs** (general purpose registers): per fiber, vec4 of 32 bits, `r0.x`-`r47.w`; half (16-bit) registers `hr0.x`-`hr47.w`.
- **Shared registers** (A5xx+): `r48.x`-`r55.w`, one value per wave (uniform).
- **Address registers**: `a0.x` (relative addressing of GPRs and constants), `a1.x` (A5xx+: bindless and texture/sampler base).
- **Predicate registers**: `p0.x` (all), `p0.y`-`p0.w` (A6xx+).
- **Constant file**: `c0.x`-`c511.w`, read-only per draw, filled by the command processor or the shader preamble.
- **Local memory** (`ldl`/`stl`): per work group (compute shared memory) or per primitive for tessellation/geometry linkage.
- **Private memory** (`ldp`/`stp`): per fiber spill and array storage in system memory.
- **Global memory** (`ldg`/`stg`, `ldib`/`stib`, bindless): buffers and images through the texture/UAV path.

## 4. Bus resources

The ISA has no bus resources of its own. Shader code, constants, private memory and descriptors are fetched by the SP through the
GPU's memory interface from GPU virtual addresses programmed in the stage registers (section 5.4). Alignment requirements for
those addresses are in section 9.

## 5. Register reference

### 5.1 Register numbering in instructions

A register operand is an 8-bit number:

```
regid = (num << 2) | comp        comp: 0 = x, 1 = y, 2 = z, 3 = w
```

| regid | Name | Meaning |
|---|---|---|
| 0x00-0xbf | `r0.x`-`r47.w` (`hr0.x`-`hr47.w` when the operand is half) | GPRs |
| 0xc0-0xdf | `r48.x`-`r55.w` | shared registers (A5xx+) |
| 0xe0-0xf3 | `r56`-`r60` | not GPRs. No source gives them a meaning: no compiler emits them, the disassembler prints them as plain register names, and the register allocator models nothing between the shared file and `a0.x`. Never emit them (section 19) |
| 0xf4 | `a0.x` | address register 0 (regid(61, 0)) |
| 0xf5 | `a1.x` | address register 1 (regid(61, 1)), A5xx+ |
| 0xf8-0xfb | `p0.x`-`p0.w` | predicate registers (regid(62, c)) |
| 0xfc | `r63.x` | "invalid register": used in stage registers to mean "not used" |

Relative GPR operands (`r<a0.x + off>`) use a signed 10-bit offset added to `a0.x`, in units of scalar components; relative constants
(`c<a0.x + off>`) likewise. The register number fields of most instructions are 8 bits; constant fields are 11 bits
(`(c_num << 2) | comp`, `c_num` 0-511).

The register name printed for a destination or source depends on the half flag of the operand: the same regid reads `r2.y` or
`hr2.y`. Which operands are half is decided per instruction:

- cat1: by `SRC_TYPE` and `DST_TYPE` (f16, u16, s16, u8 are half).
- cat2 and cat4: sources are half when `FULL` (bit 52) is 0; the destination is half when `FULL == DST_CONV` (bit 46), except
  that a predicate destination (regid 0xf8-0xfb) is never half and regids above 0xf7 are never half.
- cat3: sources half according to the opcode (`.f16`, `.u16`, `.s16`, `.b16`), destination converted by `DST_CONV` as for cat2.
- cat5: `FULL` bit 0 for sources, `TYPE` (bits 44-46) for the destination (f16/u16/s16 half).
- cat6: `TYPE` (bits 49-51).

### 5.2 Half and full register files

On A3xx-A5xx the half file is separate: `hr0`-`hr47` do not overlap `r0`-`r47`. On A6xx and later ("merged registers") the half
registers alias the full ones, two half registers per full register:

```
half regid h overlaps full regid (h >> 1); the low 16 bits when h is even, the high 16 bits when h is odd
```

So `hr0.x` = low half of `r0.x`, `hr0.y` = high half of `r0.x`, `hr0.z` = low half of `r0.y`, `hr1.x` = low half of `r0.z`. Only
the first half of the full file can be addressed as half registers (`hr0`-`hr47` cover `r0`-`r23`). Consequences:

- `cov.u32u16 hrX, rY` where `hrX` is the low half of `rY` is a no-op, and `shr.b hrX, rY, 16` onto the high half likewise.
- Register footprints in the stage registers count both: `FULLREGFOOTPRINT` is the highest full vec4 used plus one, and
  `HALFREGFOOTPRINT` the highest half vec4 used plus one (with merged registers the compiler reports half use folded into the full
  footprint and sets `MERGEDREGS`).
- Mixing half and full access to the same storage costs extra delay (section 6.1).

The shared registers follow the same rule within their own file: `r48`-`r55` full (8 vec4, regids 0xc0-0xdf). A half shared
register uses the same regid range 0xc0-0xdf (`hr48.x`-`hr55.w`) and, counting from 0xc0, half regid `0xc0 + h` is the low
(even `h`) or high (odd `h`) half of full shared regid `0xc0 + h / 2`; so the 32 half shared registers cover `r48`-`r51`. This
is the register-allocation model of the open-source compiler (`ir3_ra.h`), which the hardware evidently accepts; it is not
stated as a hardware rule anywhere.

Shared registers hold one value for the whole wave. Writing one from a vector instruction with more than one fiber active is not
allowed; compilers wrap such writes in `getone` (or use the scalar ALU on A6xx gen3+, where the hardware does the write once).

### 5.3 Constants

The constant file holds 512 vec4 of 32-bit values per stage; the usable part per stage and generation is in section 1.2 (A5xx
graphics stages: 448, because the top 64 vec4 hold the UAV descriptor table; A5xx compute: 192, because UAV descriptors land at
192 and 448 and uploads wrap to 0 at `DST_OFF` 256; A6xx compute: 256; A702: 128 per stage). On A6xx the stages share a pipeline
total: with every geometry stage present the sum must stay at 512 or the GPU hangs (640 is reported to work with only VS and
FS), so the compiler keeps each stage at or below 100 vec4 when it cannot know the others ("safe" constlen; 256 before A6xx,
128 on A702). Each stage declares how many it uses (`constlen`, in vec4, rounded up to a multiple of 4 on A4xx+ and 8 on A3xx);
constants above `constlen` must not be read. Mesa never programs a fragment shader with `constlen` 0 on A7xx gen1/gen2 (quirk
QCTDD08517960, minimum 4) and never programs a vertex shader below 8 on A6xx+.

Half-precision reads of the constant file depend on `SP_MODE_CNTL.CONSTANT_DEMOTION_ENABLE` (0xab00 bit 0, A6xx+): when set, a
half constant operand `hcN.c` loads the 32-bit value of `cN.c` and converts it to 16 bits (float or integer by the operand type);
when clear, it reads 16 bits from the packed file (`hc0.y` is the high half of `c0.x`). Mesa sets it. Narrowing a 32-bit
constant to 16 bits this way is used by the compiler only for float operations.

Constants are loaded before the shader runs by `CP_LOAD_STATE*` (state type constants) or, on A6xx gen3+, from within the shader by
the preamble with `stc` (store GPRs to constants), `ldc.k` (UBO to constants) and `ldg.k` (memory to constants). How a driver
arranges the constant file is a software convention; section 11.6 gives the layout the open-source compiler uses, which the
stage registers and driver must agree on.

Ranges reserved by the hardware or firmware:

- A6xx only: "shared constants" (used for Vulkan push constants). When enabled, the hardware maps a common block to `c504`-`c511`
  of every stage. 8 vec4 are reserved in the fragment and compute constant files and 16 in the geometry stages' file (of which
  only 8 are used), so a geometry stage using them must keep `constlen` at or below 496. Sequence (section 10): write
  `SP_UPDATE_CNTL` (0xbb08) with the `GFX_SHARED_CONST` bit, then set `HLSQ_SHARED_CONSTS.ENABLE` (0xbb11) and
  `SP_MODE_CNTL.SHARED_CONSTS_ENABLE` (0xab00 bit 3), then load the data with `CP_LOAD_STATE6` (opcode 0x36, graphics, state type
  constants) or `CP_LOAD_STATE6_FRAG` (compute, state type UBO), state block `SB6_UAV`, source direct, where `DST_OFF` and
  `NUM_UNIT` count dwords instead of vec4 and `DST_OFF` must be a multiple of 16 dwords. Keep this order. Mesa's reason
  (`tu_pipeline.cc`, `tu6_emit_program_config`) is that the shared-constant bit of `SP_UPDATE_CNTL` only takes effect while
  `HLSQ_SHARED_CONSTS` is enabled, so written after shared constants are disabled it would leave a pending shared-constant load
  of the previous pipeline in place and stale values could land in a later draw's constants. Mesa states the first half as
  a plain fact and marks the consequence as presumed; section 19 lists the experiment that would settle it.
- A7xx and later have no hardware shared constants. Instead the command stream writes the values into the registers
  `SP_SHARED_CONSTANT_GFX[n]` (A7xx: 64 dwords at 0xab40; A8xx: 128 dwords at 0xab30) with a plain register write, and the
  shader's preamble copies them into its own constant file with `stsc c[DST], SRC, SIZE`, which reads `SIZE` dwords starting at
  dword `SRC` of that store and writes them to constant dwords starting at `DST` (13-bit dword index). Quirk QCTDD08901551 (A7xx
  gen2): the last `stsc` before the code that reads the constants must be repeated after a `(ss)nop` (`stsc; (ss)nop; stsc`,
  the copy may have size 1), so that the following `(ss)` really waits for it.
- `alias.rt` (A7xx gen3) needs the output-to-constant mapping registers `SP_PS_OUTPUT_CONST_CNTL` (0xaa02) and
  `SP_PS_OUTPUT_CONST_MASK` (0xaa03, one bit per render-target component that is aliased).

### 5.4 Stage registers

The command stream describes each shader to the hardware through per-stage registers: code address, register footprint, branch
stack depth, private memory, the number of textures/samplers/UAVs, and where the system values, inputs and outputs are. On A3xx-A5xx
these are documented per generation in [AdrenoA3xx.md](AdrenoA3xx.md) (section 11.3), [AdrenoA4xx.md](AdrenoA4xx.md) ("Shaders and
program state") and [AdrenoA5xx.Registers.md](AdrenoA5xx.Registers.md). The A6xx-A8xx registers are listed in full in
[Ir3ShaderIsa.StageRegisters.md](Ir3ShaderIsa.StageRegisters.md). The A6xx-A8xx per-stage block for the vertex stage starts at
0xa800 (`SP_VS_CNTL_0`); the other blocks start with `SP_HS_CNTL_0` at 0xa830, `SP_DS_CNTL_0` at 0xa840, `SP_GS_CNTL_0` at 0xa870,
`SP_PS_CNTL_0` at 0xa980 and `SP_CS_CNTL_0` at 0xa9b0. Not every block has every register below (HS has no outputs, PS and CS
have their own layouts after the first registers); the generated table is authoritative. The vertex-stage layout:

| Offset in block | Register | Contents |
|---|---|---|
| +0x00 | `SP_xS_CNTL_0` | `THREADMODE`[0], `HALFREGFOOTPRINT`[6:1], `FULLREGFOOTPRINT`[12:7], `BRANCHSTACK`[19:13], `MERGEDREGS`[20] (VS only; the VS bit applies to every geometry stage, the FS has its own), `EARLYPREAMBLE`[21]; A8xx: `FULLREGFOOTPRINT_LSB`[27], `HALFREGFOOTPRINT_LSB`[30]. HS, DS and GS have no `MERGEDREGS` and put `EARLYPREAMBLE` at bit 20; PS and CS have their own upper bits (`THREADSIZE`[20], CS `EARLYPREAMBLE`[23], PS `EARLYPREAMBLE`[28], `MERGEDREGS`[31]) |
| +0x01 | `SP_xS_BOOLEAN_CF_MASK` | bit N supplies the condition tested by `brac.N` (section 11.2.1); Mesa never uses `brac` and writes 0 |
| +0x02 (VS/DS) | `SP_xS_OUTPUT_CNTL` | number of output registers |
| +0x03 (VS/DS/GS) | `SP_xS_OUTPUT[16]` | two outputs per register: `A_REGID`[7:0], `A_COMPMASK`[11:8], `B_REGID`[23:16], `B_COMPMASK`[27:24] |
| +0x13 (VS/DS/GS) | `SP_xS_VPC_DEST[8]` | four 8-bit output locations per register |
| +0x1b | `SP_xS_PROGRAM_COUNTER_OFFSET` | entry point offset in instructions |
| +0x1c | `SP_xS_BASE` (64-bit) | code address; the register database declares 32-byte alignment, Mesa always uses one `instrlen` unit (128 bytes) |
| +0x1e | `SP_xS_PVT_MEM_PARAM` | `MEMSIZEPERITEM`[7:0] (bytes >> 9), `HWSTACKSIZEPERTHREAD`[31:24] (call-stack depth in units of 4 nested calls) |
| +0x1f | `SP_xS_PVT_MEM_BASE` (64-bit) | private memory address, 32-byte aligned |
| +0x21 | `SP_xS_PVT_MEM_SIZE` | `TOTALPVTMEMSIZE`[17:0] (bytes >> 12), `PERWAVEMEMLAYOUT`[31] |
| +0x22 | `SP_xS_TSIZE` | [7:0] number of non-bindless texture descriptors (16 dwords each) in the table at `SP_xS_TEXMEMOBJ_BASE`; both Mesa drivers write it together with that base and `SP_xS_SAMPLER_BASE` whenever the table changes (Gallium: the stage's texture count; Turnip: 2 per input attachment, 1 for a blit, 0 for compute without textures). The compute and graphics UAV tables have the matching `SP_CS_USIZE` (0xaa00, [6:0]) and `SP_GFX_USIZE` (0xab20 on A6xx/A7xx, 0xab09 on A8xx) |
| +0x23 | `SP_xS_CONFIG` | `BINDLESS_TEX`[0], `BINDLESS_SAMP`[1], `BINDLESS_UAV`[2], `BINDLESS_UBO`[3], `ENABLED`[8], `NTEX`[16:9], `NSAMP`[21:17], `NUAV`[28:22] |
| +0x24 | `SP_xS_INSTR_SIZE` | code size in units of 16 instructions (`instrlen`) |
| +0x25 | `SP_xS_PVT_MEM_STACK_OFFSET` | offset of the hardware stack in each SP's private area (bytes >> 11); Mesa writes the per-SP private size, so the stack follows the spill area |

The values written are derived from the compiled shader as follows:

- `FULLREGFOOTPRINT` = highest full vec4 register used + 1 (shared registers excluded); `HALFREGFOOTPRINT` likewise for half.
- `BRANCHSTACK` = the maximum nesting of divergent branches; before A5xx the raw depth, on A5xx+ `align(min(depth, 64), 2)`.
- `MERGEDREGS` = 1 when the shader uses the merged half/full register model (always on A6xx+).
- `THREADMODE`: 0 multi (normal), 1 single.
- `INSTR_SIZE` = `instrlen` (section 9.1); `CONFIG.NTEX`/`NSAMP`/`NUAV` = highest index used + 1 for non-bindless resources.

Offsets of the program registers in every stage (A6xx, A7xx and A8xx alike: the register database gives no per-generation
variant for any of them; "-" means the stage has no such register):

| Register | VS | HS | DS | GS | PS | CS |
|---|---|---|---|---|---|---|
| `CNTL_0` | 0xa800 | 0xa830 | 0xa840 | 0xa870 | 0xa980 | 0xa9b0 |
| `CNTL_1` | - | 0xa831 ([7:0]) | - | 0xa871 ([7:0]) | 0xa9ae (A7xx+) | 0xa9b1 |
| `BOOLEAN_CF_MASK` | 0xa801 | 0xa832 | 0xa841 | 0xa872 | 0xa981 | 0xa9b2 |
| `OUTPUT_CNTL` | 0xa802 | - | 0xa842 | 0xa873 | 0xa98c (`SP_PS_OUTPUT_CNTL`, own layout) | - |
| `OUTPUT[n]` | 0xa803 (16) | - | 0xa843 (16) | 0xa874 (16) | 0xa98e (8, `SP_PS_OUTPUT_REG`) | - |
| `VPC_DEST[n]` | 0xa813 (8) | - | 0xa853 (8) | 0xa884 (8) | - | - |
| `PROGRAM_COUNTER_OFFSET` | 0xa81b | 0xa833 | 0xa85b | 0xa88c | 0xa982 | 0xa9b3 |
| `BASE` (64-bit) | 0xa81c | 0xa834 | 0xa85c | 0xa88d | 0xa983 | 0xa9b4 |
| `PVT_MEM_PARAM` | 0xa81e | 0xa836 | 0xa85e | 0xa88f | 0xa985 | 0xa9b6 |
| `PVT_MEM_BASE` (64-bit) | 0xa81f | 0xa837 | 0xa85f | 0xa890 | 0xa986 | 0xa9b7 |
| `PVT_MEM_SIZE` | 0xa821 | 0xa839 | 0xa861 | 0xa892 | 0xa988 | 0xa9b9 |
| `TSIZE` | 0xa822 | 0xa83a | 0xa862 | 0xa893 | 0xa9a7 | 0xa9ba |
| `CONFIG` | 0xa823 | 0xa83b | 0xa863 | 0xa894 | 0xab04 | 0xa9bb |
| `INSTR_SIZE` | 0xa824 | 0xa83c | 0xa864 | 0xa895 | 0xab05 | 0xa9bc |
| `PVT_MEM_STACK_OFFSET` | 0xa825 | 0xa83d | 0xa865 | 0xa896 | 0xa9a9 | 0xa9bd |
| `SAMPLER_BASE` (64-bit, 16-byte aligned) | 0xa8a0 | 0xa8a2 | 0xa8a4 | 0xa8a6 | 0xa9e0 | 0xa9e2 |
| `TEXMEMOBJ_BASE` (64-bit, 64-byte aligned) | 0xa8a8 | 0xa8aa | 0xa8ac | 0xa8ae | 0xa9e4 | 0xa9e6 |

`SP_HS_CNTL_1` and `SP_GS_CNTL_1` describe the local-memory input of the stage, as the Gallium driver computes them
(`fd6_program.cc`): HS: the local memory one wave's patches take, in 256-byte units, `ceil(patches_per_wave * cp * vs_out * 4 / 256)`
with `vs_out` the VS output size in dwords, `cp` the input control points, `patches_per_wave = min(16384 / (cp * vs_out * 4),
64 / max(cp, output vertices))` (on chips with `tess_use_shared` the divisor is the output vertex count alone); GS: the previous
stage's output size in dwords, written as 63 when it is exactly 64 and as 64 when it is larger. The field layouts of all of them are
in [Ir3ShaderIsa.StageRegisters.md](Ir3ShaderIsa.StageRegisters.md).

## 6. Access patterns

### 6.1 Instruction-level hazards and delay slots

The hardware does not interlock on all dependencies. The compiler must place enough independent instructions or `nop`s between a
producer and a consumer, or set a synchronisation flag on the consumer.

**Fixed-latency (ALU) results** (cat1, cat2, cat3 producers), counted in instruction slots between producer and consumer:

| Consumer | A3xx-A6xx and A8xx | A7xx |
|---|---|---|
| ALU (cat1-cat3) | 3 | 2 |
| Anything else (cat0 branch condition, cat4, cat5, cat6, cat7) | 6 | 5 |
| cat3 `mad*`/`madsh*` reading the value as source 3 (source 3 is read late) | 2 less | 1 less |
| `end`, `chmask` | 0 | 0 |
| ALU consumer reading a half value produced as full or the reverse (merged registers) | +3 | +3 |
| any consumer of `a0.x`/`a1.x` written by a `mov`/`mova` | 6 | 5 |
| scalar-ALU consumer of a scalar-ALU result of the same size (A6xx gen3+) | 0 | 0 |

Only A7xx (all of gen1-gen3) uses the shorter values; the A8xx entries return to the A6xx numbers.

A repeated instruction (`(rptN)`) issues one register per cycle; source `n` of `gat`/`swz` is read at cycle `n`, destination `n`
of `sct`/`swz` is written at cycle `n`, which shifts the required delay per component.

Ways to express the delay:

1. Independent instructions in between.
2. `nop` with `(rptN)`: one `nop` with repeat N fills N+1 slots (up to 6).
3. On A6xx+, a `(nopN)` modifier on a cat2 or cat3 instruction adds up to 3 nop slots after it. Encoding: with `REPEAT` = 0, the
   bits `SRC1_R` (bit 43) and `SRC2_R` (bit 51 in cat2, bit 15 in cat3) form N = `SRC1_R | (SRC2_R << 1)`. Because those bits mean
   "relative source with repeat" when `REPEAT` ≠ 0, `(nopN)` and `(rptN)` cannot be combined.

**Variable-latency results** are tracked by two scoreboard flags; a consumer waits when the flag is set on it:

- `(ss)` (bit 44 in cat0-cat4 and cat7): wait for all outstanding "short" results: cat4 (SFU), local memory loads (`ldl`, `ldlv`,
  `ldlw`), local atomics, `shfl`, `resinfo`/`resbase` that write a real destination, ALU writes to shared or uniform registers
  (a scalar-ALU consumer of a scalar-ALU result of the same register size does not need it), and, inside an early preamble,
  writes to `a1.x`. cat5 and cat6 have no `SS` bit; when they consume such a value, put `(ss)` on a `nop` before them. A
  `resinfo` with a real destination is followed by an `(ss)nop` in Mesa.
- `(sy)` (bit 60, every category): wait for all outstanding "long" results: cat5 texture instructions and texture prefetch,
  non-local loads (`ldg`, `ldg.a`, `ldgb`, `ldib`, `ldp`, `l2g`, `ldc` with a real destination), non-local atomics,
  `ray_intersection`.
- Constant-file writers: a constant written by `stc`, `stsc` or the shared-constant path must be waited for with `(ss)` before
  it is read; one written by `ldc.k` or `ldg.k` with `(sy)`.
- `shpe` (end of preamble) always carries both `(ss)` and `(sy)`.
- On A6xx+ outside fragment and compute shaders, the gather opcodes `samgp2`/`samgp3` are issued as four separate gathers and
  the later ones get `(sy)` (`samgq` split; reason not stated).

Write-after-read hazards: texture, memory, the `(ss)`-tracked instructions and `stc` read their sources late, so an instruction that
overwrites one of their source registers must carry `(ss)` (or `(sy)` if the reader was a `(sy)` producer).

Soft latencies the scheduler uses, counted as the `nop` slots needed instead of the flag, measured on A6xx with the data already
in cache (estimates, not guarantees; uncached results take much longer):

| Producer | Vertex, tessellation, geometry stages | Fragment and compute stages (double-rate issue) |
|---|---|---|
| SFU, local-memory load | 8 (one wave), 9 (two), 10 (four); 10 used | same |
| other `(ss)` producers | 6 | 6 |
| texture, 1/2/3/4 components | 51 / 53 / 62 / 64 | 58 / 60 / 77 / 79, halved |
| `ldc` | 18 + 4 per component | (21 + 8 per component) / 2 |
| other memory | 109 + components | (172 + components) / 2 |

### 6.2 Fragment-shader varyings and `(ei)`

Fragment inputs are fetched with `bary.f` (interpolate with i/j barycentrics), `flat.b` (A6xx+, flat), or `ldlv` (direct load of a
varying vec4 from local memory). The `(ei)` flag (bit 47 of cat2) on the last varying fetch tells the hardware the shader is done
with the varying storage, so the next primitive can start using it. Rules:

1. Put `(ei)` on the last `bary.f` that runs in uniform control flow (not inside a divergent branch).
2. If the last input is fetched with `ldlv` (or with `flat.b` on chips with the QCTDD10204462 quirk, A7xx), add a dummy
   `(ss)bary.f (ei)r63.x, 0, r0.x` after it.
3. A fragment shader with texture prefetch and no varying fetches also needs that dummy at the start.
4. A fragment shader that fetches no varyings at all needs no `(ei)`.

### 6.3 Control flow, reconvergence and helper invocations

- Branches (`br`, `brao`, `braa`, `brac`, `bany`, `ball`, `brax`, `jump`) take a signed offset in instructions relative to the
  branch itself. Divergent branches push onto the branch stack (depth limits in section 9.5).
- Every instruction that is a reconvergence point (the target of a forward branch where diverged fibers meet, a loop header) must
  carry `(jp)` (bit 59). The compiler computes these from the control-flow graph.
- `(eq)` (bit 48 on cat0) on a `nop` after the last instruction that needs helper invocations (derivatives, texture with implicit
  LOD) lets the hardware stop running helper fibers. Used only in A6xx+ fragment shaders and not inside a preamble. If no
  instruction other than the texture prefetches needs helpers, `SP_PS_INITIAL_TEX_LOAD_CNTL.ENDOFQUAD` (bit 4) is set instead,
  which drops the helpers once the prefetches are done.
  On A7xx and A8xx a texture prefetch (dummy `sam.s2en`) reads its sampler/texture source from fiber 0, so helper fibers must stay
  alive at least until after the prefetch (`prefetch_sam_helpers_quirk`).
- `kill`: in a compute shader ends the fiber; in a fragment shader turns it into a helper invocation (demote) so derivatives keep
  working. `predt`/`predf`/`prede` give predicated execution without branches (section 11.2.1).
- End of shader: the last instruction is `end` (or `chsh` for a stage that chains to the next stage). If the instruction before
  `end` would need `(jp)` on `end` itself, insert a `nop` that takes the `(jp)` (A5xx only; other generations accept `(jp)` on
  `end`). On A7xx+, in fragment and compute shaders only, set `(eolm)` on a `nop` after the last cat6 instruction and `(eogm)` on a
  `nop` after the last cat5/cat6 instruction to release local/global memory resources early.

## 7. Initialization

There is no ISA-level initialization. A shader begins executing at `SP_xS_BASE + PROGRAM_COUNTER_OFFSET * 8` with:

- GPRs holding the stage's inputs at the registers named in the stage registers (section 11.3); all other GPRs undefined.
- `a0.x`, `a1.x`, predicates undefined.
- The constant file loaded for the draw or dispatch.

When the shader has a preamble (A6xx gen3+), the preamble runs once per wave group before the main body (section 11.5).

## 8. Firmware

The SP runs no firmware. Shader code is loaded by the command processor (CP), whose firmware is described in
[AdrenoCommandStream.md](AdrenoCommandStream.md) and the device documents.

## 9. Memory management

### 9.1 Shader object layout

A compiled shader is a flat array of 64-bit instructions, followed (optionally) by its constant data:

```
instr_align  = 4 (A3xx) or 16 (A4xx+)              instructions
instrlen     = ceil(instruction_count / instr_align) units
code_size    = max(instrlen * instr_align, instruction_count + 4) * 8 bytes   (padding is nop: all-zero words)
const_offset = align(code_size, const_upload_unit * 16)                        (16 = bytes per vec4)
total_size   = align(const_offset + const_data_size, instr_align * 8)
```

- Every instruction is two little-endian dwords; the low dword holds bits 0-31.
- Mesa starts the code at a 128-byte (one 16-instruction unit) aligned GPU address on A6xx+; the A6xx register database only
  declares 32-byte alignment for `SP_xS_BASE`, so 128 bytes is the safe choice. No source states the hardware minimum; section 19 gives
  the experiment. The vendor samples below say nothing about it: four are loaded inline with a direct-source load-state packet,
  and the A5xx compute sample (`_a5xx_critical_pkts_mem01`) is loaded with an indirect `CP_LOAD_STATE4` (state block
  `SB4_CS_SHADER`, `NUM_UNIT` 2) from 0x160 bytes into a page-aligned buffer, i.e. a source address that is 32-byte but not
  128-byte aligned, without any write to the A5xx compute code-address register. That shows only that the A5xx load-state
  source needs no more than 32-byte alignment (Qualcomm KGSL `qcom-graphics-kernel/adreno_a5xx.c`, `a5xx_critical_packet_construct`,
  and the fixup table in `adreno_a5xx_packets.h`).
- Mesa pads with at least 4 `nop` instructions after the last one so that a disassembler that does not stop at `end` does not
  decode the following data as code. The vendor's own shaders need less: the vendor-compiled binaries in the Qualcomm kernel
  driver (A3xx and A4xx power-on workaround shaders, `adreno_a3xx.c`/`adreno_a4xx.c` in `reference/kgsl-msm8994`; the A5xx
  "critical packets" in `reference/qcom-graphics-kernel/adreno_a5xx_packets.h`) end with `end` (or `chsh`) followed only by the
  all-zero `nop`s that fill the last instruction unit: A3xx 51 instructions plus 1 `nop` (13 units of 4), A4xx 102 plus 10 (7 units
  of 16), A5xx 22 plus 10 and a lone `end` plus 15 (both loaded inline, units of 16), and a 30-instruction A5xx shader plus 2 `nop`s
  that is fetched from memory (`_a5xx_critical_pkts_mem01`, starting at byte 0x160 of that buffer). Padding to the end of the `instrlen` unit is therefore enough on
  A3xx-A5xx; none of the samples has `end` as the very last word of a unit, and none is for A6xx or later (section 19).
- The constant data (immediates and inline constants that did not fit as instruction immediates) is either uploaded to the
  constant file by the driver (`CP_LOAD_STATE*`, state type constants) or, on A7xx gen3+, loaded by the preamble.
- A3xx: the program buffer is padded to its 4-instruction unit plus at least 4 instructions (see [AdrenoA3xx.md](AdrenoA3xx.md)).

### 9.2 Private memory

Private memory holds register spills, large local arrays and the hardware call stack. It lives in system memory at
`SP_xS_PVT_MEM_BASE` (32-byte aligned) and is accessed with `ldp`/`stp` (and the hardware stack for `call`/`ret` and deep branch
nesting, `HWSTACKSIZEPERTHREAD`). The per-fiber size is rounded to 512 bytes (128 on A3xx). Two layouts exist on A6xx+:

| Layout | Address bits, from low to high |
|---|---|
| Per-fiber (`PERWAVEMEMLAYOUT` = 0) | byte offset within the fiber's area, fiber index % 4, wave id, fiber index / 4, SP id |
| Per-wave (`PERWAVEMEMLAYOUT` = 1) | byte offset % 4, fiber index, byte offset / 4, wave id (stride `MEMSIZEPERITEM * 128`), SP id (stride `TOTALPVTMEMSIZE`) |

Mesa uses the per-wave layout for compute shaders unless a private access is wider than one dword. Sizes, in bytes:

```
per_fiber = next_power_of_two(align(private_bytes_per_fiber, 512))       -> MEMSIZEPERITEM = per_fiber >> 9
per_sp    = align(per_fiber * fibers_per_sp, 4096)                        -> TOTALPVTMEMSIZE = per_sp >> 12
            (x2 in the per-wave layout on A8xx gen1, quirk QCTDD10982019: the hardware
             computes per-wave addresses as if waves had 128 fibers)
total     = per_sp * number_of_SPs                                         (one buffer at SP_xS_PVT_MEM_BASE)
```

The power-of-two rounding is Mesa's choice, so that one buffer can be reused by many pipelines; the hardware unit is 512 bytes
(`MEMSIZEPERITEM`). The hardware places SP `n`'s area at `PVT_MEM_BASE + n * TOTALPVTMEMSIZE`. When the shader also needs a
hardware call stack, the stack lies after the per-SP area (`PVT_MEM_STACK_OFFSET`, section 5.4). `fibers_per_sp` per chip is in
section 1.2.

### 9.3 Local memory

Local memory (`ldl`/`stl`, `ldlw`/`stlw`, local atomics) is on-chip storage shared by the fibers of a compute work group or used to
pass data between linked geometry stages:

- Compute: the work group's shared memory. Its size is programmed as `max((size - 1) / 1024, 1)` (1 KiB units) in `SP_CS_CNTL_1`
  on A6xx+ (`SHARED_SIZE`: 0 = all 32 KiB, `n` = `n + 1` KiB). An `ldl`/`stl` offset beyond that size is observed to be replaced
  by 0, whereas `ldlw`/`stlw` addresses wrap at 64 KiB (A640 has 36 KiB of such storage; reads between 36 KiB and 64 KiB return
  0). The local buffer is split between shared memory and constants (section 9.5).
- VS to HS/GS and DS to GS: the producing stage stores its outputs with `stlw` (A6xx; `stl` on chips that link through shared
  memory) at an offset derived from the header register (section 11.3.3); the consumer reads them with `ldlw`.
- Fragment varyings: `ldlv` reads a varying vec4 directly from the varying storage.

### 9.4 Instruction cache

A6xx+ chips cache shader code; the per-chip instruction cache size is 64 units (gen1/gen2) or 127 units (gen3+, A7xx) of 16
instructions. On A6xx Mesa preloads a shader up to that size with one `CP_LOAD_STATE6` (`NUM_UNIT = min(instrlen, cache size)`);
larger shaders, and every shader on A7xx/A8xx where the preload is not emitted, are fetched on demand from `SP_xS_BASE`. The
cache line is treated as 16 instructions: on A7xx+ an `alias` ... texture sequence that crosses a 16-instruction boundary can hang
the GPU, so the compiler pads with `nop`s (or splits an `(rptN)nop`/`(nopN)`) to keep each sequence within one line. A3xx-A5xx
have a shared instruction buffer whose partitioning between stages is part of the program state (see the A3xx and A4xx/A5xx
documents).

Sizes of the SP's instruction memories as the Qualcomm kernel driver dumps them after a hang (KGSL snapshot tables; sizes in
dwords of one copy, which A7xx/A8xx dump once per SP and uSPTP; an instruction is 2 dwords). Mainline Linux dumps the same A6xx and A7xx blocks.

| Generation (KGSL list) | `SP_INST_DATA` blocks | Total instructions | `SP_INST_TAG` entries | `SP_L0_INST_BUF` |
|---|---|---|---|---|
| A6xx (one list for every A6xx, `adreno_a6xx_snapshot.c`) | 1 × 0x800 | 1024 | 0x80 | not dumped |
| A730 (gen7_0_0) | 0x800 + 0x800 + 0x200 | 2304 | 0x90 | 0x50 |
| A710 (gen7_3_0), gen7_14_0 | 2 × 0x800 | 2048 | 0x90 | 0x50 |
| A740 (gen7_2_0), A750 (gen7_9_0), gen7_11_0 | 3 × 0x800 | 3072 | 0xc0 | 0x50 |
| A8xx (gen8_0_0, gen8_3_0, gen8_6_0) | 4 × 0x800 | 4096 | 0x100 | 0x80 |
| A8xx (gen8_2_0) | one `SP_INST_DATA_RAM` block of 0x800, read 4 times by context index (`num_ctx` = 4) | 4096 | 0x100 | 0x80 |

The A6xx figure, 1024 instructions, is exactly 64 units of 16, the cache size Mesa gives A6xx gen1/gen2; but the same single block
is dumped for A650 and A660, for which Mesa uses 127, so the dump does not prove the A6xx gen3+ value. The A7xx and A8xx dumps are
larger than 127 units, and A8xx has twice the A710 store and a 0x100-entry tag RAM against 0x90-0xc0 on A7xx, which suggests that
the A8xx cache is larger than the 127 units Mesa inherits from A7xx. Neither the dump sizes nor Mesa say how many of these
instructions the preload or the cache may hold (a part may be the separate L0 buffer, reserved, or per pipe); keep to the device
table's value, which is known to work, until the experiment in section 19 is done.

### 9.5 Wave occupancy, branch stack and the compute local buffer

Waves per SP for a shader using `regs` full vec4 registers:

```
waves = min(max_waves, (reg_size_vec4 / (regs * (double_wave ? 2 : 1))) * wave_granularity)
```

On A8xx in fragment "wave pair" mode the result is rounded down to an even number. Further limits the compiler applies (the
smallest wins):

- Branch stack: `waves <= branchstack_size_per_SP / hw_branchstack`, where `hw_branchstack` is the `BRANCHSTACK` value of section
  5.4 (256 entries per SP, 512 with A8xx dual-wave dispatch; at most 64 per wave).
- Compute shared memory: `waves <= (cs_shared_mem_size / align(shared_bytes, 1024)) * waves_per_workgroup`, with
  `waves_per_workgroup = ceil(workgroup_size / wave_size)` (shared memory is allocated in 1 KiB pieces).
- A compute work group that uses a barrier must fit entirely: if the limits above leave fewer waves than one work group needs, the
  shader cannot run (it would hang at the barrier).
- Round-robin erratum (`round_robin_errata`, A6xx and A7xx): fair round-robin scheduling between waves, needed when a compute
  shader relies on forward progress between waves, is only guaranteed with at most 8 resident waves of the 16. Such a shader is
  limited to 8 waves, and its register count is raised to at least
  `reg_size_vec4 / ((8 / wave_granularity) * (double_wave ? 2 : 1) + 1) + 1` so that no more than 8 fit.

Double wave size (128 fibers) exists only for fragment and compute shaders on A6xx/A7xx (geometry stages have no such bit). It is
rejected when the hardware branch-stack value would exceed 64 per wave. Otherwise it is possible while `regs * 2 <= reg_size_vec4`;
Mesa additionally requires `regs * 2 <= reg_size_vec4 / 4` for fragment shaders that do not use much 16-bit arithmetic (a tuning
choice measured on X1-85, not a hardware rule).

Compute local buffer (A6xx+): the work group's shared memory and the compute constants share the local buffer. Its size,
`compute_lb_size`, is a per-chip value where the device table gives one, otherwise
`max_const_compute * 16 * wave_granularity + cs_shared_mem_size` bytes. The constants each wave can have resident are

```
lb_const_size = (compute_lb_size - shared_memory_size) / wave_granularity / 16     (in vec4)
```

where `shared_memory_size` is the work group's shared memory, or all of `cs_shared_mem_size` when the work-group size is only known
at dispatch time. If `lb_const_size` is below the compute constant limit it is quantised down to 512, 256, 192 or 128; the
shader's `constlen` must fit. `compute_lb_size` is 40 KiB on A7xx and A8xx. The mode is programmed as `CONSTANTRAMMODE`:
`constlen > 256` → 512, `> 192` → 256, `> 128` → 192, otherwise 128.

## 10. Command submission

Shaders are loaded with the load-state packets (encodings in [AdrenoCommandStream.md](AdrenoCommandStream.md)):

| Generation | Packet | Code | Constants |
|---|---|---|---|
| A3xx | `CP_LOAD_STATE` | state block VS/FS shader, `ST_SHADER`, `NUM_UNIT = instrlen` (BUFFER mode only) | state type constants |
| A4xx, A5xx | `CP_LOAD_STATE4` | `SB4_xS_SHADER`, `ST4_SHADER`, `SS4_INDIRECT`, `NUM_UNIT = instrlen` | `ST4_CONSTANTS` |
| A6xx-A8xx | `CP_LOAD_STATE6_GEOM` (0x32) for VS/HS/DS/GS, `CP_LOAD_STATE6_FRAG` (0x34) for FS and CS, `CP_LOAD_STATE6` (0x36) for state common to all stages (A6xx shared constants) | `SB6_xS_SHADER`, `ST6_SHADER`, `SS6_INDIRECT` (A6xx only; A7xx+ fetch code on demand) | `ST6_CONSTANTS` |

A3xx-A5xx (Gallium driver) load the code with `SS_INDIRECT`/`SS4_INDIRECT` from the shader buffer, or with the code inline in the
packet (direct source) when a debug option asks for it.

`CP_LOAD_STATE6` dword 0: `DST_OFF`[13:0] (vec4 offset for constants, 0 for code), `STATE_TYPE`[15:14] (0 shader, 1 constants,
2 UBO descriptors, 3 UAV descriptors), `STATE_SRC`[17:16] (0 direct: data follows in the packet, 1 bindless, 2 indirect: data at
the address in dwords 1-2, 3 from a UBO), `STATE_BLOCK`[21:18] (0x8 VS, 0x9 HS, 0xa DS, 0xb GS, 0xc FS, 0xd CS shader; 0x0-0x5
the stage's texture state; 0xe/0xf UAV), `NUM_UNIT`[31:22]. Dwords 1-2: the 64-bit source address (low 2 bits zero).

Sequence for one A6xx+ stage, in the order Mesa emits it:

1. Program `SP_xS_CNTL_0`, `SP_xS_CONFIG`, `SP_xS_INSTR_SIZE`, `SP_xS_BASE`, `SP_xS_PVT_MEM_*` and, for compute, the compute
   control registers (section 11.3.5).
2. A6xx only: `CP_LOAD_STATE6_{GEOM,FRAG}` with `STATE_TYPE` shader, `STATE_SRC` indirect, `STATE_BLOCK` the stage's shader
   block, `NUM_UNIT = min(instrlen, instruction cache size)`, address = `SP_xS_BASE` (a preload of the instruction cache).
3. Immediates: `CP_LOAD_STATE6_*` with `STATE_TYPE` constants, `STATE_SRC` direct, `DST_OFF` = the first immediate vec4
   (section 11.6), followed by the values, cut short so that nothing is written at or above the stage's `constlen`. Not done on
   A7xx gen3 and A8xx, where the shader's preamble loads its own constants.
4. Constant data appended to the binary (section 9.1) is not copied: a `CP_LOAD_STATE6_*` with `STATE_TYPE` UBO, `STATE_SRC`
   direct, `NUM_UNIT` 1 writes one UBO descriptor pointing at it, a 64-bit value with the address in bits 0-48 and the size in
   vec4 in bits 49-63 (`A6XX_UBO` dword 1: `BASE_HI`[16:0], `SIZE`[31:17]); the shader reads it with `ldc`.
5. Driver parameters and user constants: more `CP_LOAD_STATE6_*` constant loads at their offsets (section 11.6). `STATE_SRC` = 3
   (from a UBO) loads constants straight from a UBO descriptor's memory instead of from the packet or an address.
6. A6xx shared constants, when used: the `SP_UPDATE_CNTL` / `HLSQ_SHARED_CONSTS` / `SP_MODE_CNTL` sequence of section 5.3, then a
   `CP_LOAD_STATE6` in dword units.

`SP_UPDATE_CNTL` (A6xx 0xbb08, A7xx/A8xx 0xab1f) discards loads queued by earlier `CP_LOAD_STATE6` packets for the selected kinds
of state (per stage, UAVs, shared constants); Mesa writes it with every stage selected before programming a new pipeline.

## 11. Rendering and compute state

### 11.1 Instruction format

Every instruction is 64 bits. Bits [63:61] select the category. Common flags:

| Bit(s) | Name | Categories | Meaning |
|---|---|---|---|
| 63:61 | category | all | 0-7 |
| 60 | `SY` | all | wait for `(sy)`-tracked results before issuing |
| 59 | `JP` | all | reconvergence point |
| 44 | `SS` | 0, 1, 2, 3, 4, 7 | wait for `(ss)`-tracked results |
| 45 | `UL` | 1, 2, 3, 4 | `(ul)`: the compiler sets it on the last instruction that addresses relative to `a0.x` before `a0.x` is written again or the block ends (also when the block ends inside a loop). The vendor compiler does the same: in the vendor-compiled A5xx vertex shader of the Qualcomm kernel driver (`adreno_a5xx_packets.h`) a `mova a0.x` is followed by `(rpt5)nop` and four `c<a0.x + n>` moves, of which only the last carries `(ul)`. What the hardware does with the bit is not described anywhere (section 19); always set it as above |
| 42:40 | `REPEAT` | 0 | repeat count (3 bits) |
| 41:40 | `REPEAT` | 1, 2, 3, 4 | `(rptN)`: execute N+1 times, advancing each register operand marked `(r)` |
| 42 | `SAT` | 2, 3, 4 | float operations: clamp the result to [0, 1]; `add.u`/`sub.u`/`add.s`/`sub.s`: saturating integer arithmetic (clamp to the type's range instead of wrapping; Mesa emits them for NIR `uadd_sat`, `usub_sat`, `iadd_sat`, `isub_sat`). Mesa treats `(sat)` as the float clamp only on the cat2 float opcodes, `mad.f16`/`mad.f32` and `sel.f16`/`sel.f32`; it does not work on cat4 on A6xx, and on `dp4acc` it works for the signed forms but not the unsigned one, where Mesa adds the accumulator with a separate `(sat)add.u` |
| 48 | `EQ` | 0 | end of helper-invocation use |

`(rptN)` semantics: the instruction is issued N+1 times; on iteration k the destination register is regid + k and every source
with its `(r)` bit set (`SRC1_R` bit 43, `SRC2_R` bit 51 for cat2, bit 15 for cat3, `SRC3_R` bit 29) is also advanced by k; other
sources stay fixed. With `REPEAT` = 0 the `(r)` bits have the `(nopN)` meaning (section 6.1).

Opcode numbers inside a category are listed below; the full layouts with all fields are in
[Ir3ShaderIsa.Encodings.md](Ir3ShaderIsa.Encodings.md).

Shared enumerations:

| Enum | Values |
|---|---|
| type (3 bits) | 0 f16, 1 f32, 2 u16, 3 u32, 4 s16, 5 s32, 6 u8 (in A7xx atomics: u64), 7 u8_32 (8-bit value in a 32-bit register) |
| cond (3 bits) | 0 lt, 1 le, 2 gt, 3 ge, 4 eq, 5 ne |
| round (2 bits) | 0 toward zero, 1 to nearest even, 2 toward +inf, 3 toward -inf |
| absneg (2 bits) | 0 none, 1 neg, 2 abs, 3 abs then neg; for bitwise operations bit 0 means bitwise not |
| wrmask (4 bits) | bit 0 = x ... bit 3 = w |

#### 11.1.1 General source operand ("multisrc", 16 bits, cat2 and cat4)

| Bits 13:11 | Form | Low bits |
|---|---|---|
| 000 | GPR | [7:0] regid, [9:8] = 0, [10] `LAST` (A7xx+: `(last)`, set by the compiler on a source whose register is not read again before it is overwritten; with two identical sources only the first carries it, as the vendor compiler does. Mesa sets it only on A7xx+ and only on GPR sources (not constants, immediates or shared registers). Its hardware effect is not described, and no source says whether code without it is slower or wrong on A7xx+ (section 19)) |
| x10 | constant | [10:0] constant regid |
| 100 | immediate | [10:0] signed 11-bit integer (sign-extended); used by the compiler only for integer and bitwise operations and for the non-float cat2 opcodes. A float operation is never given one: the compiler converts the value to a float-lookup index or moves it to the constant file. What a float operation does with this form is unknown (section 19) |
| 101 | float lookup | [9:0] table index, [10] 1 = half |
| 001 | relative | [9:0] signed offset from `a0.x`; [10] 0 = GPR, 1 = constant |

Bits [15:14] are `absneg`. Float operations take immediates only through the float lookup table; a float constant that is not in
the table goes to the constant file. Table (index, value, 32-bit pattern, 16-bit pattern):

| Index | Value | f32 | f16 |
|---|---|---|---|
| 0 | 0.0 | 0x00000000 | 0x0000 |
| 1 | 0.5 | 0x3f000000 | 0x3800 |
| 2 | 1.0 | 0x3f800000 | 0x3c00 |
| 3 | 2.0 | 0x40000000 | 0x4000 |
| 4 | e | 0x402df854 | 0x4170 |
| 5 | π | 0x40490fdb | 0x4248 |
| 6 | 1/π | 0x3ea2f983 | 0x3518 |
| 7 | 1/log2(e) = ln 2 | 0x3f317218 | 0x398c |
| 8 | log2(e) | 0x3fb8aa3b | 0x3dc5 |
| 9 | 1/log2(10) = log10(2) | 0x3e9a209b | 0x34d1 |
| 10 | log2(10) | 0x40549a78 | 0x42a5 |
| 11 | 4.0 | 0x40800000 | 0x4400 |

A negated value is expressed with the `absneg` bits, not with a table entry.

#### 11.1.2 cat3 source (13 bits, sources 1 and 3)

| Bits 12:11 (and more) | Form |
|---|---|
| 00, [9:8] = 00 | GPR: [7:0] regid, [10] `LAST` |
| 10 | constant: [10:2] constant vec4, [1:0] component; in the immediate variant of some opcodes, a 12-bit immediate in [11:0] |
| 01 | relative: [9:0] offset, [10] 0 = GPR, 1 = constant |
| [12:8] = 00111 (A8xx) | float lookup: [3:0] index, [7] half |
| [12:8] = 00110 (A8xx) | 8-bit signed immediate in [7:0] |

Source 2 of cat3 (bits 54:47) is always a GPR. Each source has its own negate bit (`SRC1_NEG` 14, `SRC2_NEG` 30, `SRC3_NEG` 31).

### 11.2 Instruction categories

#### 11.2.1 Category 0: flow control

Layout: `IMMED`[31:0] (branch offset in instructions, signed; 16 bits on A3xx, 20 on A4xx), `INDEX`[36:32] (`brac`), `BRTYPE`[39:37],
`REPEAT`[42:40], `SS`[44], `INV2`[45] and `COMP2`[47:46] (second condition), `EQ`[48], opcode high bit [49], `INV1`[52] and
`COMP1`[54:53] (first condition: component of `p0`), `OPC`[58:55]. With no condition operand, bits 32-34 are the end flags
`EOLM`, `EOGM`, `EOSTSC` (A7xx+).

| OPC_HI | OPC | Mnemonic | Operation |
|---|---|---|---|
| 0 | 0000 | `nop` | no operation; `(rptN)` makes it N+1 slots |
| 0 | 0001 | `br` family | branch by `BRTYPE` (below) |
| 0 | 0010 | `jump` | unconditional relative jump |
| 0 | 0011 | `call` | call subroutine (return address on the hardware stack) |
| 0 | 0100 | `ret` | return |
| 0 | 0101 | `kill` | kill or demote fibers where `p0.c` (xor `INV1`) is true |
| 0 | 0110 | `end` | end of shader; outputs must be in their registers |
| 0 | 0111 | `emit` | geometry: emit vertex |
| 0 | 1000 | `cut` | geometry: end primitive |
| 0 | 1001 | `chmask` | change execution mask (end of VS/DS part before chaining) |
| 0 | 1010 | `chsh` | chain to the next shader stage |
| 0 | 1011 | `flow_rev` | unknown: no compiler emits it and no source describes it (section 19) |
| 1 | 0000 | `bkt` | unknown: no compiler emits it and no source describes it (section 19); the name suggests "break target" |
| 1 | 0100 | `getlast.w<n>` | A6xx+: jump for every fiber of the first cluster that has active fibers, except the last fiber of that cluster; `W`[54:52] encodes the cluster size `2 << W`, but the hardware behaves as if it were always 8 |
| 1 | 0101 | `getone` | jump for all active fibers but one, so that the following code runs on a single fiber (used to write shared registers; semantics as the compiler uses it) |
| 1 | 0111 | `shps` | start of the preamble's body that runs once ("shader preamble start") |
| 1 | 1000 | `shpe` | end of preamble |
| 1 | 1101 | `predt` | start predication: latch `p0.x` of every fiber, execute following instructions only where true |
| 1 | 1110 | `predf` | switch to the fibers where the latched predicate was false |
| 1 | 1111 | `prede` | end predication |

`BRTYPE` for the `br` family: 000 `br` (on `p0.c1`), 001 `brao` (`p0.c1` or `p0.c2`), 010 `braa` (`p0.c1` and `p0.c2`), 011 `brac`
(branch when bit `INDEX` of the stage's `SP_xS_BOOLEAN_CF_MASK` register is set; the bit is the same for every fiber, so the
branch cannot diverge, but no source says whether the hardware treats it as uniform, for example by not pushing the branch stack),
100 `bany` (if any active fiber's condition is true, uniform branch), 101 `ball` (if all are true), 110 `brax` (unknown: the
disassembler knows the encoding, no compiler emits it, and the older Mesa branch-type list in mesa-amber's `instr-a3xx.h` marks it with question marks). For each
condition, `INVn` inverts it and `COMPn` selects the `p0` component.

#### 11.2.2 Category 1: moves and conversions

Layout: `SRC`[31:0] (form depends on bits 54:53), `DST`[39:32], `REPEAT`[41:40], `DM`[42] (printed `(sat)`, see below),
`SRC_R`[43], `SS`[44], `UL`[45], `DST_TYPE`[48:46], `DST_REL`[49] (destination relative to `a0.x`, 8-bit unsigned offset in
`DST`), `SRC_TYPE`[52:50], source kind [54:53] (00 GPR or relative, 01 constant, 10 immediate), `ROUND`[56:55], `OPC`[58:57].

| OPC | Instruction | Operation |
|---|---|---|
| 00 | `mov.<src><dst>` / `cov.<src><dst>` | move with conversion from `SRC_TYPE` to `DST_TYPE` (named `mov` when the types match, `cov` otherwise), rounding by `ROUND` |
| 00 | `mova a0.x, src` | `DST` = 0xf4, both types s16 |
| 00 | `mova1 a1.x, src` | `DST` = 0xf5, both types u16 |
| 00 | `mova.r` (A8xx) | `DST` 0xf4 with `DST_REL` = 1 and both types s16; `R0`[22:14] and `R1`[31:23] are two 9-bit values printed after the source (`mova.r.u (sat)a0.x, hr48.x, 0, 1` in Mesa's disassembler test). Mesa's compiler never sets them; their meaning (the names suggest two relative-addressing ranges) is unknown (section 19) |
| 00 | `movs` (A6xx gen4+) | bit 31 = 1: read the source from another fiber; bit 30 = 0: fiber index in [29:23], 1: from `a0.x` |
| 10 | `swz`, `gat`, `sct` (A5xx+) | sub-opcode [41:40]: 00 `swz` (swap two pairs), 01 `gat` (gather 4 registers into a vec4), 10 `sct` (scatter a vec4); register numbers packed at bits 0, 8, 16, 24 and 32 |
| 11 | `movmsk` | write the active-fiber mask: `(REPEAT + 1) * 32` bits into consecutive registers; types u32 |

Source forms: GPR (bits [7:0], [9:8] = 0, [10] `LAST`, [31:11] = 0); relative (bit 11 = 1, [9:0] offset, bit 10 0 = GPR,
1 = constant); constant ([10:0]); immediate (16 bits for f16/u16/s16, 32 bits otherwise).

`DM` (bit 42, printed `(sat)`): Mesa sets it on the `cov` it emits for a conversion that NIR marks as saturating (OpenCL
`convert_<type>_sat`), and its disassembler tests contain it on `cov` and on the A8xx `mova.r` (`cov.s32s16 (sat)hr48.x, r48.x`,
`mova.r.u (sat)a0.x, hr48.x, 0, 1`). The `fsat` folding that puts `(sat)` on cat2/cat3 float instructions never targets cat1. The compiler treats it as "clamp to the range of the destination type": it refuses to swap the
signedness of a conversion that carries it, because signed and unsigned saturation give different results. This is the
compiler's model; no source states what the hardware does for a float-to-float `cov` with the bit set (section 19). The A8xx
uniform-register narrowing quirk (section 16) is a case where the hardware saturates without the bit.

#### 11.2.3 Category 2: one and two source ALU

Layout: `SRC1`[15:0] multisrc, `SRC2`[31:16] multisrc, `DST`[39:32], `REPEAT`[41:40], `SAT`[42], `SRC1_R`[43], `SS`[44], `UL`[45],
`DST_CONV`[46], `EI`[47], `COND`[50:48] (compare instructions), `SRC2_R`[51], `FULL`[52], `OPC`[58:53].

| Opc | Mnemonic | Opc | Mnemonic | Opc | Mnemonic | Opc | Mnemonic |
|---|---|---|---|---|---|---|---|
| 0 | `add.f` | 16 | `add.u` | 33 | `cmpv.u` | 54 | `shl.b` |
| 1 | `min.f` | 17 | `add.s` | 34 | `cmpv.s` | 55 | `shr.b` |
| 2 | `max.f` | 18 | `sub.u` | 35 | `mul.f` mul2 form (A7xx+) | 56 | `ashr.b` |
| 3 | `mul.f` | 19 | `sub.s` | 36 | `add.f` mul2 form (A7xx+) | 57 | `bary.f` / `flat.b` |
| 4 | `sign.f` | 20 | `cmps.u` | 37 | `mul.f` div2 form (A7xx+) | 58 | `mgen.b` |
| 5 | `cmps.f` | 21 | `cmps.s` | 38 | `add.f` div2 form (A7xx+) | 59 | `getbit.b` |
| 6 | `absneg.f` | 22 | `min.u` | 48 | `mul.u24` | 60 | `setrm` |
| 7 | `cmpv.f` | 23 | `min.s` | 49 | `mul.s24` | 61 | `cbits.b` |
| 9 | `floor.f` | 24 | `max.u` | 50 | `mull.u` | 62 | `shb` |
| 10 | `ceil.f` | 25 | `max.s` | 51 | `bfrev.b` | 63 | `msad` |
| 11 | `rndne.f` | 26 | `absneg.s` | 52 | `clz.s` | | |
| 12 | `rndaz.f` | 28 | `and.b` | 53 | `clz.b` | | |
| 13 | `trunc.f` | 29 | `or.b` | | | | |
| | | 30 | `not.b` | | | | |
| | | 31 | `xor.b` | | | | |

Semantics worth stating precisely:

- `cmps.*` write 1 or 0 (boolean in the generation's boolean width) for `src1 COND src2`. `cmpv.f`/`cmpv.u`/`cmpv.s` take the
  same operands and conditions and accept the same source modifiers as the matching `cmps` (float abs/neg on `cmpv.f`, none on
  the integer forms); what they write is unknown, since no compiler emits them (section 19). A compare can write a predicate register (`p0.c`) directly.
- `mul.u24`/`mul.s24`: multiply the low 24 bits of each source, zero- or sign-extended, giving the low 32 bits of the product.
- `mull.u`: multiply the low 16 bits of each source as unsigned values, giving a 32-bit result (as the compiler uses it).
- `madsh.m16` (cat3): `((low16(src1) * high16(src2)) << 16) + src3`, low 32 bits. A full 32x32 → 32-bit multiply is
  `mull.u` + `madsh.m16` + `madsh.m16` (one with the sources swapped). Plain `mul`/`imul` instructions do not exist.
- `mgen.b`/`bfm` (bit-field mask) give wrong results on every A3xx (observed on 307), so the compiler does not use them there.
- `mgen.b`: `((1 << (s0 & (bits - 1))) - 1) << (s1 & (bits - 1))`; `getbit.b`: `(s0 >> (s1 & (bits - 1))) & 1`, where `bits` is
  16 or 32 by operand size.
- `bary.f dst, inloc, ij`: interpolate varying component at location `inloc` (immediate or register) using the i/j pair in the GPR
  given as src2; `flat.b` (bit 50 = 1, A6xx+): fetch the flat (provoking vertex) value.
- `setrm` (opcode 60) is a one-source cat2 instruction (the freedreno wiki lists it among the cat2 instructions that use only
  the first source, and Mesa's `ir3-cat2.xml` encodes it with the generic one-source cat2 layout); the name suggests "set rounding
  mode". What its source value means and what it changes are unknown; no compiler emits it, and
  rounding is chosen per instruction instead (cat1 `ROUND`) (section 19).
- A destination encoded as `a0.c` on a cat2 instruction from the scalar ALU means a write to `p0.c` (`up0`, A7xx).

#### 11.2.4 Category 3: three source ALU

Layout: `SRC1`[12:0], `AL`[13] (selects the alternate opcode table), `SRC1_NEG`[14], `SRC2_R`[15], `SRC3`[28:16], `SRC3_R`[29],
`SRC2_NEG`[30], `SRC3_NEG`[31], `DST`[39:32], `REPEAT`[41:40], `SAT`[42], `SRC1_R`[43], `SS`[44], `UL`[45], `DST_CONV`[46],
`SRC2`[54:47] (GPR), `OPC`[58:55].

| Opc | AL = 0 | AL = 1 |
|---|---|---|
| 0 | `mad.u16` | `mad32.u16` (A7xx+) |
| 1 | `madsh.u16` | |
| 2 | `mad.s16` | `mad32.bf16` (A7xx gen2+) |
| 3 | `madsh.m16` | |
| 4 | `mad.u24` | `mad.f16` mul2 (A7xx+) |
| 5 | `mad.s24` | `mad.f32` mul2 (A7xx+) |
| 6 | `mad.f16` | `mad.f16` div2 (A7xx+) |
| 7 | `mad.f32` | `mad.f32` div2 (A7xx+) |
| 8 | `sel.b16` | `shrm`: `(s2 >> s1) & s3` (A5xx+) |
| 9 | `sel.b32` | `shlm`: `(s2 << s1) & s3` |
| 10 | `sel.s16` | `shrg`: `(s2 >> s1) \| s3` |
| 11 | `sel.s32` | `shlg`: `(s2 << s1) \| s3` |
| 12 | `sel.f16` | `andg`: `(s2 & s1) \| s3` |
| 13 | `sel.f32` | `dp2acc` (bit 46 = 0, A6xx gen3-A7xx) / `dp4acc` (bit 46 = 1, A6xx gen4+; bits 14 and 30 select signed) |
| 14 | `sad.s16` | `wmm` (bit 42 = 0) / `wmm.accu` (bit 42 = 1), A6xx+; `FULL` = bit 31, destination full = bit 46 |
| 15 | `sad.s32` | |

- `mad.*`: `s1 * s2 + s3`. `madsh.m16`: `((low16(s1) * high16(s2)) << 16) + s3` (section 11.2.3). `madsh.u16` (cat3 opcode 1): accepts no source modifiers and has the late-read third source of the `mad` family; its arithmetic is
  unknown, since no compiler emits it (section 19).
- `sel.b16`/`sel.b32`: `s2 != 0 ? s1 : s3`; the condition `s2` must have the same size (half or full) as the other sources. This
  is how the compiler uses them, and the freedreno wiki gives `sel.f32` the same operand order (condition in the middle source).
  `sel.f16`/`sel.f32` accept a float negate on their sources and `(sat)`; `sel.s16`/`sel.s32` accept no modifiers. Mesa only ever
  emits `sel.b*`; what condition `sel.s*` and `sel.f*` test (sign, float non-zero) is unknown (section 19).
- In the alternate (AL = 1) bitwise forms, `FULL` is bit 42 and there is no `SAT`.
- Source 3 of `mad`/`madsh` is read later than the others (delay rule in section 6.1).

#### 11.2.5 Category 4: special functions

Layout: `SRC`[15:0] multisrc, `DST`[39:32], `REPEAT`[41:40], `SAT`[42], `SRC_R`[43], `SS`[44], `UL`[45], `DST_CONV`[46], `FULL`[52],
`OPC`[58:53]. Results are tracked with `(ss)`.

| Opc | Mnemonic | Operation |
|---|---|---|
| 0 | `rcp` | 1 / x |
| 1 | `rsq` | 1 / sqrt(x) |
| 2 | `log2` | log2(x) |
| 3 | `exp2` | 2^x |
| 4 | `sin` | sin(x), radians |
| 5 | `cos` | cos(x) |
| 6 | `sqrt` | sqrt(x) |
| 9 | `hrsq` | half-precision rsq |
| 10 | `hlog2` | half-precision log2 |
| 11 | `hexp2` | half-precision exp2 |

`(sat)` does not work on cat4 on A6xx; clamp with a separate instruction.

#### 11.2.6 Category 5: texture and quad operations

Layout: `FULL`[0] (coordinate sources full), `SRC1`[8:1], `SRC2`[16:9], bit 17 (unknown: seen set in vendor traces of `samgp0`-`samgp3`, never set by Mesa, section 19), `CLP`/`1D`[18], `SAMP`[24:21], `TEX`[31:25],
`DST`[39:32], `WRMASK`[43:40], `TYPE`[46:44] (result type; 7 = `.rck`, the residency check described below), bit 47 `BASE_LO`, `3D`[48], `A`[49]
(array), `SV`[50] (`.s`: sample/`.v`), `S2EN_BINDLESS`[51], `O`[52] (offset), `P`[53] (projected / immediate offset for `isam`),
`OPC`[58:54].

When `S2EN_BINDLESS` is set, the sampler and texture come from elsewhere: `BASE_HI`[20:19] and `BASE_LO`[47] form the bindless base
(descriptor set 0-7), `SRC3`[28:21] holds a register or an immediate, and `DESC_MODE`[31:29] selects:

| DESC_MODE | Mode | Sampler / texture come from |
|---|---|---|
| 0 | uniform | register `SRC3`, uniform across the wave (layout below) |
| 1 | bindless, a1, uniform | `a1.x` plus `SRC3` |
| 2 | bindless, non-uniform | register `SRC3`, may differ per fiber |
| 3 | bindless, a1, non-uniform | `a1.x` plus `SRC3` |
| 4 | non-uniform | register `SRC3` |
| 5 | bindless, uniform | register `SRC3` |
| 6 | bindless, immediate | sampler = `SRC3`[3:0], texture = `SRC3`[7:4] |
| 7 | bindless, a1, immediate | `a1.x` base plus the immediate |

Register layout in the register modes: without bindless, `SRC3` names a pair of half registers, the first holding the texture
index and the second the sampler index (with merged registers that is one full register: texture in the low 16 bits, sampler in
the high 16 bits). With bindless, `SRC3` names a full-register pair (texture descriptor index, sampler descriptor index).

In the `a1` immediate mode (7) Mesa writes `a1.x = (index << 3) | sampler_base`: the low 3 bits select the descriptor set of the
sampler. On A6xx the index in `a1.x` is the texture and `SRC3` is the 8-bit sampler index; on A7xx+ it is the reverse (`a1.x`
holds the sampler index, `SRC3` the texture index). In the `a1` register modes (1, 3) `a1.x` holds only the sampler's
descriptor set, used when it differs from the texture's set in `BASE`.

| Opc | Mnemonic | Operation |
|---|---|---|
| 0 | `isam` | integer-coordinate texel fetch (A6xx gen4: `.v` form with bit 50) |
| 1 | `isaml` | texel fetch with explicit LOD |
| 2 | `isamm` | texel fetch from a multisample texture (sample index as an extra coordinate); used on A4xx+, while A3xx uses `isam` with the x coordinate scaled by the sample count |
| 3 | `sam` | sample |
| 4 | `samb` | sample with LOD bias |
| 5 | `saml` | sample with explicit LOD |
| 6 | `samgq` | sample with explicit gradients |
| 7 | `getlod` | query LOD |
| 8 | `conv` | two coordinate sources, a sampler and a texture, a result type; its operation is unknown (no compiler emits it; section 19) |
| 9 | `convm` | same operand shape as `conv`; operation unknown (section 19) |
| 10 | `getsize` | texture size at a LOD |
| 11 | `getbuf` | buffer size |
| 12 | `getpos` | sample position |
| 13 | `getinfo` | x = channel data type code, y = channel order code (tables differ A3xx/A4xx vs A5xx/A6xx), z = levels, w = samples |
| 14, 15 | `dsx`, `dsy` | fine derivatives |
| 16-19 | `gather4r`/`g`/`b`/`a` | gather one channel |
| 20-23 | `samgp0`-`samgp3` | per-component pieces of `samgq` |
| 24, 25 | `dsxpp.1`, `dsypp.1` | coarse derivatives |
| 26 | `rgetpos` | position of a sample within the pixel, for the sample index in its one source, relative to the pixel centre (0.0, 0.0 is the centre; add 0.5 for the usual 0-to-1 convention). A5xx: the result is f16 and the instruction writes all four components (write mask xyzw, `(f16)` type); Mesa reads x and y and ignores z and w, whose contents no source gives. A6xx+: f32, x and y (write mask xy). No sampler or texture |
| 27 | `rgetinfo` | no sources, no sampler or texture, a result type and write mask (Mesa's disassembler test: `rgetinfo (u16)(xyzw)hr0.x`); what it returns is unknown (section 19) |
| 28 | `tcinv` | texture cache invalidate |

Residency check (`.rck`, sparse textures and images, A6xx+ where Mesa exposes sparse residency): a texture instruction with
`TYPE` = 7 is printed with `.rck` and returns, instead of texels, one 32-bit residency code in the x component of its destination
(write mask x). To implement a sparse fetch, issue the normal instruction and then the same instruction (same opcode, coordinates,
sampler, texture, bindless and non-uniform modes) with `TYPE` 7 and write mask x. A code of 0 means every texel the fetch touched
was resident; codes of several fetches combine with bitwise OR. The `ldib.b` image load has the same check as its own bit 40
(`RCK`, printed `.rck` after the type): issue it with a one-component u32 result. Mesa puts no barrier on the `.rck` form, since
residency cannot change during a shader. The meaning of individual non-zero code bits is not given.

Quad and subgroup operations share cat5 with 6-bit opcodes in [58:53]: 111110 `brcst.active` (broadcast within clusters of
`2 << W` fibers, `W`[20:19]) and 111111 `quad_shuffle` (sub-op [20:19]: 00 broadcast, 01 horizontal, 10 vertical, 11 diagonal).
Image-processing instructions (A7xx gen2) use 7-bit opcodes in [58:52]: 1110100 `img_bindless.hof` / `.pcmn`, 1110101
`img_bindless` SAD/SSD.

#### 11.2.7 Category 6: memory

Two encodings exist. The original one (A3xx onward) has `TYPE`[51:49] and `OPC`[58:54]:

| Opc | Mnemonic | Opc | Mnemonic |
|---|---|---|---|
| 0 | `ldg` (global load) | 16-26 | atomics: add, sub, xchg, inc, dec, cmpxchg, min, max, and, or, xor (local when `G`[52] = 0) |
| 1 | `ldl` (local load) | 27 | `ldgb` (A3xx-A5xx); `shfl` (A6xx+) |
| 2 | `ldp` (private load) | 28 | `stgb` (A3xx-A5xx); `stc` (A6xx+) |
| 3 | `stg` | 29 | `stib` (A3xx-A5xx); `stsc` (A7xx+) |
| 4 | `stl` | 30 | `ldc` (load from UBO) |
| 5 | `stp` | 31 | `ldlv` (load varying) |
| 6 | `ldib` | | |
| 7, 8 | `g2l`, `l2g` (up to A5xx) | | |
| 10, 11 | `ldlw`, `stlw` (local, linkage) | | |
| 14 | `resfmt` (named by the compiler, no encoding in the ISA description); `ray_intersection` (A7xx+) | | |
| 15 | `resinfo` | | |

Address forms:

- `ldg dst, [src1 + off], size`: bit 0 = 1, `OFF`[13:1] signed, `SRC1`[21:14] (64-bit address in a register pair, or a constant),
  bit 23 = 1, `SIZE`[26:24] (components), `DST`[39:32].
- `ldg.a` (A5xx-A6xx): `SRC2`[8:1], `OFF`[10:9], `SRC2_SHIFT`[13:12], bit 22 = 1; address =
  `SRC1 + (((SRC2 << SRC2_SHIFT) + OFF) << type_shift)` with `type_shift` 0/1/2 for 8/16/32-bit types. A7xx+: `OFF`[48:41],
  `SRC1_CONST`[13].
- `ldg.k` (A6xx+): load straight into the constant file: `LOAD_SIZE_IM`[23], `LOAD_SIZE - 1`[31:24], constant destination [40:32]
  (bit 8 of the field: relative to `a1.x`), bit 52 = 1.
- `stg [src1 + off], src3, size`: `SRC3`[8:1], offset split `OFF_HI`[13:9] and `OFF_LO`[39:32], `SRC1`[48:41], `SIZE`[26:24].
- `ldl`/`ldp`/`ldlw`: `OFF`[13:1], `SRC`[21:14], `SIZE`[31:24], `DST`[39:32]. `stl`/`stp`/`stlw`: `SRC`[8:1], `OFF_HI`[13:9],
  `SIZE`[31:24], `OFF_LO`[39:32], bit 40 = 1, `DST`[48:41] (address register).
- `ldlv`: bit 0 = 0, `OFF`[13:1], bits [23:22] = 11.
- `stc` (A6xx+): `SRC`[8:1], `SIZE`[26:24], constant destination [40:32]. `stsc` (A7xx+): destination `DST_HI`[13:9] << 8 |
  `DST_LO`[39:32] in the shared-constant store.
- `ldc` (A4xx: address in `SRC2`; A5xx: `OFFSET`[2:1]); A6xx+: bits [19:14] = 011110, `SP`[21] (A8xx shared-register source),
  bit 22 = 1, `SRC1_IM`[23], `SRC1`[31:24] (offset), `UBO`[48:41], bits [51:49] = x11, [53:52] = 10, `U`[11] (uniform),
  `OFFSET`[10:9]. `ldc.k`: bits [53:52] = 11, `LOAD_SIZE - 1`[39:32], destination `c[a1.x]`.
- A3xx-A5xx typed buffer and image access (`ldgb`, `stgb`, `ldib`, `stib`, `resinfo`): `D - 1`[10:9] (dimensions), `TYPED`[11],
  `TYPE_SIZE - 1`[13:12], `UAV`[48:41], `UAV_IM`[53].

The A6xx+ encoding for bindless and descriptor-based access: `BASE`[3:1] (bindless descriptor set), `MODE`[7:6] (0 immediate index,
1 uniform register, 2 non-uniform register), `BINDLESS`[8], sub-opcode [19:14]:

| Sub-opcode | Mnemonic |
|---|---|
| 000110 | `ldib.b` (image/SSBO load) |
| 001100 | `resbase` (A7xx gen2) |
| 001111 | `resinfo.b` |
| 010000-011010 | `atomic.b.*` (add, sub, xchg, cmpxchg, min, max, and, or, xor; the inc and dec slots have no bindless encoding in the ISA description) |
| 011101 | `stib.b` |
| 100100 | `getspid` (SP index; A5xx+, the A5xx form uses the same sub-opcode field) |
| 100101 | `getwid` (wave index; A5xx+) |
| 100110 | `getfiberid` (A6xx gen4) |

`stib.b`/`ldib.b` with `HAS_OFFSET`[23] add an immediate offset `OFFSET_HI`[5:4] << 5 | `OFFSET_LO`[58:54] (A6xx gen4).
Global atomics: `atomic.s` (A3xx-A5xx, `G` = 1; bit 0 is 0 on A4xx, 1 on A5xx) and `atomic.g` (A6xx+, `G` = 1, `SRC1` = 64-bit
address). `shfl` (A6xx+): `MODE`[47:45]: 1 xor, 2 up, 3 down, 6 rotate up, 7 rotate down. `ray_intersection` (A7xx+; ray
queries are exposed by Mesa from A7xx gen2): opcode 14 (01110) of the original encoding with bit 0 = 1, `SRC1`[21:14] (64-bit
address of the acceleration-structure descriptor, GPR or constant with `SRC1_CONST`[13]), `SRC2`[8:1], `SRC3`[31:24], plus a fourth
source; field details in the generated companion.

Descriptor modes for the A6xx+ form: 0 immediate, 1 uniform, 2 non-uniform, 4 bindless immediate, 5 bindless uniform, 6 bindless
non-uniform.

#### 11.2.8 Category 7: barriers, caches, alias

`OPC`[58:55]:

| Opc | Mnemonic | Fields |
|---|---|---|
| 0 | `bar` | `W`[51] (writes), `R`[52] (reads), `L`[53] (local), `G`[54] (global); bits [50:45] = x1xxxx |
| 1 | `fence` | same flags as `bar` |
| 2 | `sleep` | bit 51: 0 `.s` (short), 1 `.l` (long, about 20 times longer) |
| 3 | `icinv` | instruction cache invalidate |
| 4 | `dccln` | data cache clean; bit 51: 0 `.shr` (shared), 1 `.all` |
| 5 | `dcinv` | data cache invalidate (bit 51 as above); `ccinv` (A7xx) is opcode 0101 with bits [54:51] = 1010 |
| 6 | `dcflu` | data cache flush (bit 51 as above) |
| 7 | `lock` / `unlock` | A7xx+; bits [54:45] = 1000010000 (`lock`) / 1001010000 (`unlock`). Seen at the end of compute shaders as `(sy)(jp)lock; unlock; end`; Mesa emits this on A7xx gen1 (quirk QCTDD08407086, with `(ss)(sy)(jp)` on `lock`) and keeps both from dead-code removal; they have no operands, and what they lock is not described anywhere (section 19) |
| 8 | `alias` | A7xx; see below |

`alias.<scope>.<type><size>.<n> dst, src` (A7xx) declares that, for the following instructions, the register `dst` reads as `src`
(GPR, constant or immediate), letting a texture or render-target operand refer to a constant or immediate without a move:
`SRC`[31:0], `DST`[39:32] (render-target form: `RT`[4:2] plus component), `TABLE_SIZE - 1`[43:40] (number of alias entries that
follow), `SCOPE` = bit 49 << 1 | bit 47 (0 tex, 1 rt, 2/3 mem), `TYPE`[48] (0 float, 1 bits), `TYPE_SIZE`[50] (0 16-bit, 1 32-bit),
`SRC_REG_TYPE`[52:51] (0 GPR, 1 constant, 2 immediate). An `alias.tex` table holds at most 16 entries and applies to the next cat5
instruction. `alias.rt` (A7xx gen3) must be in the preamble and requires the output-to-constant registers.

### 11.3 Stage calling conventions

A shader receives its inputs in GPRs chosen by the compiler and reported to the driver, which writes them into the stage registers.
The hardware places the values there before the first instruction. Outputs are left in GPRs at `end`, and the stage registers say
where. Register numbers in this section are regids (section 5.1); 0xfc means "not used".

#### 11.3.1 Vertex shader

Inputs:

- Vertex attributes: the vertex fetch decoder writes each attribute to a GPR range. A6xx+: `VFD_DEST_CNTL_INSTR[i]` holds
  `WRITEMASK` and `REGID` per attribute; `VFD_CNTL_0` gives the fetch and decode counts.
- System values (A6xx+), as regids: `VFD_CNTL_1` (0xa001) `REGID4VTX`[7:0] vertex id, `REGID4INST`[15:8] instance id,
  `REGID4PRIMID`[23:16], `REGID4VIEWID`[31:24]; `VFD_CNTL_2` `REGID_HSRELPATCHID`[7:0], `REGID_INVOCATIONID`[15:8];
  `VFD_CNTL_3` `REGID_DSPRIMID`[7:0], `REGID_DSRELPATCHID`[15:8], `REGID_TESSX`[23:16], `REGID_TESSY`[31:24]; `VFD_CNTL_4`
  `REGID_DSVIEWID`[7:0]; `VFD_CNTL_5` `REGID_GSHEADER`[7:0], `REGID_GSVIEWID`[15:8]; `VFD_CNTL_6` `PRIMID4PSEN`[0]. Unused
  values are 0xfc. A8xx: `PC_VS_INPUT_CNTL` gives the number of sideband values (vertex id, instance id, view id).
- Base vertex, base instance and draw id come from the driver-parameter constants (section 11.6), not registers.

Outputs: `SP_VS_OUTPUT_CNTL` (count), `SP_VS_OUTPUT[n]` (regid and component mask of each output), `SP_VS_VPC_DEST[n]` (varying
location of each). Position and point size registers are given separately in the VPC/PC registers. Outputs go through the VPC to
the fragment stage (section 11.4).

When the VS feeds tessellation or geometry, it does not end with plain `end`: it stores its outputs to local memory, then executes
`chmask` with the values that must survive in registers and `chsh` to chain into the next stage on the same fibers (11.3.3).

#### 11.3.2 Fragment shader

Inputs placed by the hardware (A6xx+ registers `SP_REG_PROG_ID_0`-`3`, at 0xb983 on A6xx and 0xa9c8 on A7xx+):

| Register field | Value |
|---|---|
| `FACEREGID` | front-facing flag |
| `SAMPLEID` | sample index |
| `SAMPLEMASK` | coverage mask |
| `CENTERRHW` | 1/w at the pixel center |
| `IJ_PERSP_PIXEL`, `IJ_LINEAR_PIXEL`, `IJ_PERSP_CENTROID`, `IJ_LINEAR_CENTROID`, `IJ_PERSP_SAMPLE`, `IJ_LINEAR_SAMPLE` | barycentric i/j pairs (two consecutive components) |
| `XYCOORDREGID` | fragment x, y; `ZWCOORDREGID` = z, w at `XYCOORDREGID + 2` |
| `LINELENGTHREGID` | line length (Mesa: always 0xfc) |
| `FOVEATIONQUALITYREGID` | the fragment shading rate (Vulkan `FragShadingRate` input); 0xfc when unused |

On A7xx `SP_PS_CNTL_1` also declares how many system-value registers are loaded: 2 per i/j pair (1 for `CENTERRHW`), 1 each for face,
sample id, sample mask and shading rate, 2 each for xy and zw. The barycentric enables must match in `GRAS_CL_INTERP_CNTL` and
`RB_INTERP_CNTL`, with two extra rules: before A7xx gen2 the linear per-pixel i/j enable must also be set whenever the shader
reads the front-facing flag or the fragment coordinate (later chips do this implicitly), and reading `CENTERRHW` needs the linear
per-pixel enable (per-sample enable under sample shading). On A3xx-A5xx the corresponding fields are in the HLSQ control
registers (device documents).

Varyings are not delivered in registers; the shader fetches them with `bary.f`/`flat.b`/`ldlv` from locations assigned by the VPC
(section 11.4). `VPC_VARYING_LM_TRANSFER_CNTL_DISABLE` is the inverse of the mask of varying components the shader reads.

Texture prefetch: up to 4 texture samples can be issued by the hardware before the shader starts, with results in GPRs
(`SP_PS_INITIAL_TEX_LOAD_CNTL`: `COUNT`, `IJ_WRITE_DISABLE` (set when the shader does not use the perspective per-pixel i/j),
`ENDOFQUAD`, and on A7xx+ `CONSTSLOTID` and `CONSTSLOTID4COORD`, both 0x1ff in Mesa; per prefetch `SP_PS_INITIAL_TEX_LOAD_CMD[i]`:
source varying location, sampler, texture, destination regid, write mask, half, bindless, command `SAM`). For bindless prefetches
`SP_PS_INITIAL_TEX_INDEX_CMD[i]` holds the sampler and texture descriptor indices. The prefetch coordinates are interpolated
with the i/j pair that must be at `r0.x`/`r0.y` (`r0.x` holds i and `r0.y` j). Results are tracked with `(sy)`. On A7xx and A8xx
helper fibers must stay alive until the prefetch has run (section 6.3).

Outputs: `SP_PS_OUTPUT_CNTL` gives the regids of depth, sample mask and stencil reference outputs (0xfc if unused) and the
dual-source blend flag; `SP_PS_OUTPUT_REG[i]` gives the regid of colour output i with the `HALF_PRECISION` bit (0x100 in Mesa's
regid encoding); `SP_PS_OUTPUT_MASK` and `RB_PS_OUTPUT_CNTL`/`MASK` the enabled components. On A5xx and earlier the colour output
regids are in the device documents.

#### 11.3.3 Tessellation control (HS), tessellation evaluation (DS) and geometry

These stages run on the same fibers as the stage before them when it chains with `chsh`, so the values passed between them must
be in fixed registers:

| Pipeline | Register | Value |
|---|---|---|
| VS → HS | `r0.x` | tessellation header |
| VS → HS | `r0.y` | relative patch id |
| VS → HS | `r0.z` | primitive id (if used) |
| VS or DS → GS | `r0.x` | geometry header |
| VS or DS → GS | `r0.y` | primitive id (if used) |
| VS → GS | `r0.z` | view index (multiview) |

The header layouts, as decoded by the compiler:

| Header | Bits | Field |
|---|---|---|
| Tessellation header | [10:6] | vertex index within the patch |
| | [15:11] | invocation id (output control point) |
| | [5:0] | local primitive id (patch index within the wave group) |
| | [21:16] | local primitive id instead of [5:0], for the HS on chips that link VS→HS through shared memory (`tess_use_shared`) |
| Geometry header | [10:6] | vertex index |
| | [15:11] | invocation id |
| | [5:0] | local primitive id |
| | [25:16] | local thread id (which output vertex this fiber writes) |

Linkage through local memory: the producer stores each output at
`local_primitive_id * primitive_stride + vertex * vertex_stride + location_offset` with `stlw`, and the consumer reads with `ldlw`.
The strides come from driver constants ("primitive params", section 11.6); the location offsets from a per-pipeline "primitive map"
(a table of vec4 offsets per varying slot), also in constants.

HS outputs (per-vertex and per-patch) and tessellation factors go to memory with `stg` at addresses from the "tess param" and
"tess factor" base constants. The tessellation-factor record of one patch is `1 + inner + outer` dwords: primitive id, then the
outer levels, then the inner levels (triangles: 3 outer, 1 inner, stride 20 bytes; quads: 4 outer, 2 inner, 28 bytes; isolines:
2 outer, 12 bytes).

The DS receives the tessellation coordinate (u, v) and the relative patch id as system values (register ids in the stage registers;
the third coordinate is computed `1 - u - v` for triangles).

Geometry: each fiber runs the whole shader and writes the outputs of the vertex whose index equals its local thread id; `emit`/`cut`
mark vertices and primitive ends. A per-vertex "vertex flags" output carries, in its low bits, the stream number, and bit 2 (value
4) marks the first vertex of a new primitive: it is set at the start and after each `EndPrimitive`, and cleared after each emitted
vertex. No source uses or describes the other bits; write them as 0 (section 19). Streams cannot be interleaved; a shader using several streams must be split so that each copy
emits one stream.

#### 11.3.4 Chaining sequence for VS feeding HS or GS

1. VS body writes its outputs to local memory with `stlw` (A6xx; `stl` where linking uses shared memory).
2. VS places the header, relative patch id, primitive id and view index in the registers of the table above.
3. `chmask` with those registers as operands (changes the execution mask for the next stage).
4. `chsh` hands the fibers to the next stage's code, which starts with those registers live.

#### 11.3.5 Compute shader

Inputs (A6xx+ registers in [Ir3ShaderIsa.StageRegisters.md](Ir3ShaderIsa.StageRegisters.md)):

- `SP_CS_CONST_CONFIG_0` (A6xx, 0xb997) and its copy `SP_CS_WIE_CNTL_0` (0xa9c2, added in A6xx gen4, the only one on A7xx+;
  likewise `SP_CS_WGE_CNTL` 0xb998 / `SP_CS_WIE_CNTL_1` 0xa9c3, and on A7xx+ `SP_CS_WGE_CNTL` moves to 0xa9db): `WGIDCONSTID` =
  regid of the work-group id (x, y, z in three consecutive components), `LOCALIDREGID` = regid of the local invocation id,
  `WGSIZECONSTID` and `WGOFFSETCONSTID` = 0xfc in Mesa.
- `SP_CS_WGE_CNTL` / `SP_CS_WIE_CNTL_1`: `LINEARLOCALIDREGID` (0xfc in Mesa) and the wave size.
- `SP_CS_CNTL_0` (0xa9b0): the common footprint fields plus `THREADSIZE`[20] (64 or 128 fibers), `COMPUTERRMODEEN`[22]
  (round-robin wave scheduling), `EARLYPREAMBLE`[23], `MERGEDREGS`[31]; `SP_CS_CNTL_1` (0xa9b1): `SHARED_SIZE`[4:0] (section 9.3) and
  `CONSTANTRAMMODE`[6:5] (0 = 128, 1 = 192, 2 = 256, 3 = 512 vec4; section 9.5).
- Wave size programming as Mesa does it: on chips without double wave size (605/608/610/612/613 and all A8xx) the compute
  `THREADSIZE` fields (`SP_CS_CNTL_0`, `SP_CS_WGE_CNTL`, `SP_CS_WIE_CNTL_1`) are written as `THREAD128`, and on A6xx the wave size
  actually used is then taken from the fragment setting `SP_PS_WAVE_CNTL.THREADSIZE`; on A7xx+ the compute configuration also
  writes `SP_PS_WAVE_CNTL` with `THREAD64`. Turnip states the behaviour as a hardware fact (`tu_shader.cc`): on chips without
  double wave size the compute wave size is taken from `SP_PS_WAVE_CNTL.THREADSIZE`, not from `SP_CS_WGE_CNTL.THREADSIZE`, which is
  then always written as `THREAD128`. Why the compute fields must hold `THREAD128` there is not given; section 19 has the test.
  On A8xx, dual-wave dispatch replaces double wave size, and a pair of waves can diverge even where one wave cannot (Mesa marks
  `(jp)` accordingly, `freedreno_dev_info.h`).
- `SHARED_SIZE` encoding in `SP_CS_CNTL_1`: 0 means all 32 KiB, otherwise `n` enables `n + 1` KiB (section 9.3).
- `CONSTANTRAMMODE` value 3 (512 vec4) is valid on A7xx only (marked so in the register database); A6xx compute is limited to
  256 vec4 anyway (section 1.2). On A6xx gen4 `HLSQ_CS_CTRL_REG1` (0xb9d0) repeats `SHARED_SIZE` and `CONSTANTRAMMODE`.
- Number of work groups, work dimension, base group and local size come from driver constants (section 11.6), which the driver
  uploads on A5xx and later.
- A4xx: the hardware writes the compute values itself, and the driver uploads no compute driver parameters at all
  (`ir3_emit_cs_driver_params` returns early for A3xx/A4xx). The local invocation id goes to the GPR named by
  `HLSQ_CL_CONTROL_0.LOCALIDREGID` ([31:24], a regid); the other values are written into the constant file at the 12-bit constant
  component ids (`(vec4 << 2) | component`) in `HLSQ_CL_CONTROL_0` (0x23d4): `WGIDCONSTID`[11:0] work-group id (x, y, z),
  `KERNELDIMCONSTID`[23:12] work dimension; `HLSQ_CL_CONTROL_1` (0x23d5): `WORKGROUPSIZECONSTID`[23:12] local size (x, y, z),
  `UNK0CONSTID`[11:0]; `HLSQ_CL_KERNEL_CONST` (0x23d6): `NUMWGCONSTID`[23:12] number of work groups, `UNK0CONSTID`[11:0];
  `HLSQ_CL_WG_OFFSET` (0x23da): `UNK0CONSTID`[11:0]. Mesa points the three unknown fields at the base-group slot of its
  driver-parameter area and believes one of them is the work-group offset (`fd4_compute.c`); the register database's comments
  guess global size (`HLSQ_CL_CONTROL_1`), global offset (`HLSQ_CL_KERNEL_CONST`) and work-group offset (`HLSQ_CL_WG_OFFSET`). The vendor's A4xx compute setup in the Qualcomm kernel driver (`adreno_a4xx.c`, power-on
  workaround) writes `HLSQ_CL_CONTROL_0` = 0x0001201f, `HLSQ_CL_CONTROL_1` = 0x0000f003, `HLSQ_CL_KERNEL_CONST` = 0x0001800b and
  `HLSQ_CL_WG_OFFSET` = 0x00000022 for a shader that reads none of them, so it only confirms the field positions (local id in
  `r0.x`, the rest at arbitrary constants).
- A3xx: Mesa has no compute support and the register database gives the A3xx `HLSQ_CL_CONTROL_0_REG` (0x2211),
  `HLSQ_CL_CONTROL_1_REG` (0x2212), `HLSQ_CL_KERNEL_CONST_REG` (0x2214) and `HLSQ_CL_WG_OFFSET_REG` (0x221a) without fields. The
  vendor's A3xx power-on workaround (`adreno_a3xx.c` in `reference/kgsl-msm8994`) runs a compute job through the fragment-shader
  state (state block 6, the `SP_FS_*` registers, `CP_EXEC_CL`) with all four registers written as 0 and a shader that reads no
  system value, so which A3xx values the hardware supplies, and where, stays open (section 19).

### 11.4 Varying linkage

Outputs of the last geometry stage are packed into varying locations by the VPC:

- Each output component gets a location (`OUTLOC`, in components). The VS (or DS/GS) output map (`SP_xS_OUTPUT` + `SP_xS_VPC_DEST`)
  pairs a regid with its location; the fragment shader fetches with `bary.f`/`flat.b` at the same location. On A3xx/A4xx the
  location seen by `bary.f` is `OUTLOC + 8` (the first 8 locations are reserved for position).
- `VPC_PS_CNTL` (A6xx+): number of non-position varyings (padded by 4 when the vec4 count is odd on chips with quirk QCTDD08049535),
  and the locations of primitive id and view id.
- Interpolation per component (A6xx+): `VPC_VARYING_INTERP_MODE` (2 bits per component) and `VPC_VARYING_REPLACE_MODE`
  (point-sprite replacement); flat varyings use `flat.b` or the flat mode.
- On A5xx and earlier, the VS output map must contain an entry for every location that the FS reads, even unwritten ones (point
  them at `r0.x`, not 0xfc), or the GPU hangs.

### 11.5 Preamble and early preamble (A6xx gen3+)

A shader may start with a preamble that runs once per wave group (not per fiber) and computes values used by every fiber, typically
loading constants:

```
    <early preamble instructions>          optional, A7xx: runs before the wave group is set up
    shps  #end_of_preamble                  starts the one-fiber part (branch target is the end)
    getone #skip                            (optional) one fiber
    <preamble body: ldc.k, ldg.k, stc, stsc, alias.rt>
    shpe                                    end of preamble
end_of_preamble:
    <main shader>
```

Rules:

- Writes to the constant file from the preamble (`stc`, `ldc.k`, `ldg.k`) are visible to the main shader; writes to shared
  registers are not.
- Early preamble (A7xx; `SP_xS_CNTL_0.EARLYPREAMBLE`): may use only shared registers, `a1.x` and constants; no cat5 or cat6 except
  `stc`/`ldc` variants; use `mova.u`/`ldc.u`-style uniform forms. Everything before `shps` belongs to it. Mesa uses an early
  preamble only when the preamble touches no normal GPR and no predicate register. 750/753 must not use `a0.x` there (quirk
  QCTDD10789828).
- Before `shpe` at the end of an early preamble: `(sy)nop` if uniform-register (shared GPR) writes are still pending (A8xx), or,
  on A7xx gen2, if `ldc.k` wrote constants at or above c255.x (quirk QCTDD11168486). `shpe` itself always carries `(ss)(sy)`.
- On A7xx+ the early preamble synchronises `a1.x` differently: a read after a write of `a1.x` needs `(ss)`, and the `mova1` source
  carries the `(r)` bit (which on an immediate source means "hazard resolution", not repeat).

### 11.6 Constant file conventions

The hardware fixes nothing about the constant layout except the reserved ranges in section 5.3 and the alignment of loads. The
compiler and driver must agree on it; a driver that runs code from Mesa's compiler must use the layout that the compiler reports
for each shader. The areas are allocated in vec4 units, each only if used; the offsets are whatever the allocation produced (the
order below is the usual one, not fixed), and the driver reads them from the compiled shader:

| Area | Contents |
|---|---|
| Push constants / user uniforms | application constants (Vulkan push constants, GL uniforms) |
| Dynamic descriptors, inline uniform addresses | Vulkan only |
| Driver parameters | stage-specific (below) |
| UBO ranges | UBO data promoted to constants |
| Preamble results | values computed by the preamble |
| Global (inline uniforms) | Vulkan inline uniform blocks, loaded by the preamble with `ldg.k` on A7xx gen3+ |
| UBO pointers | A3xx/A4xx: UBO base addresses, since the compiler reads UBOs with `ldg` there (it uses `ldc` from A5xx on) |
| Transform feedback buffers | A3xx/A4xx VS: TFBO addresses |
| Primitive params | tessellation and geometry strides (below) |
| Primitive map | varying offsets for local-memory linkage |
| Bindless base addresses | descriptor-set base addresses when not read from a UBO |
| Immediates | instruction immediates that did not fit (uploaded at the first vec4 after all others) |

Driver parameters (dword offsets inside the area):

| Stage | Layout |
|---|---|
| Compute | 0-2 number of work groups x/y/z (vec4 aligned so an indirect dispatch can copy them), 3 work dimension, 4-6 base group, 7 subgroup size, 8-10 local size, 11 subgroup id shift, 12-14 work-group id, 15 pad |
| Vertex | 0 draw id, 1 base vertex, 2 base instance, 3 maximum vertex count (transform feedback), 4 is-indexed (0 or ~0), 5 view index (software multiview), 6 draw id offset, 7-38 user clip planes (8 × vec4), 39 padding (40 dwords) |
| Tessellation control | 0-3 default outer levels, 4-5 default inner levels, 6-7 pad |
| Fragment | 0 subgroup size, 4 fragment invocation count, 5 alpha-to-coverage enable, 8 fragment size, 10 fragment offset, 12 GMEM fragment scale, 14 GMEM fragment offset; the other dwords are padding (16 dwords) |

Primitive params: for VS and GS `uvec4(primitive_stride, vertex_stride, 0, 0)`; for HS and DS
`uvec4(primitive_stride, vertex_stride, patch_stride, patch_vertices_in)` followed by `uvec4(tess_param_base (64-bit),
tess_factor_base (64-bit))`.

For indirect compute dispatch the command stream copies the three work-group counts into the compute driver parameters. Bindless
descriptors: the base registers `SP_CS_BINDLESS_BASE[n]` (0xa9e8) and `SP_GFX_BINDLESS_BASE[n]` (A6xx: 0xab10; A7xx+: 0xab0a),
5 sets on A6xx and 8 on A7xx+, two registers per set, mirrored on A6xx by `HLSQ_CS_BINDLESS_BASE` (0xb9c0) and
`HLSQ_BINDLESS_BASE` (0xbb20), which Mesa writes as well, are 64-bit: `ADDR` in bits 63:2 and
`DESC_SIZE` in bits 1:0, the descriptor stride being `2 << DESC_SIZE` dwords (Mesa uses 1 = 16 bytes and 3 = 64 bytes). The
field allows any 4-byte-aligned set address; both Mesa drivers place descriptor sets at 64-byte (one texture descriptor)
alignment, and Turnip reports a descriptor-buffer offset alignment of 64 bytes (`tu_descriptor_set.h`, `tu_device.cc`). Use 64
bytes; whether the hardware accepts less is not known (section 19). Texture/image descriptors are 16 dwords,
sampler descriptors 4 dwords.

### 11.7 Assembly syntax

The textual form used by the reverse-engineering tools (and expected by the open-source assembler) is:

```
[(sy)][(ss)][(jp)][(rptN)|(nopN)][(ul)][(sat)][(ei)] opcode[.modifiers] dst, src1[, src2[, src3]]
```

Registers print as `r3.y`, `hr3.y`, `c12.x`, `r<a0.x + 4>`, `c<a0.x - 2>`, `a0.x`, `a1.x`, `p0.x`; `(r)` marks a source advanced by
`(rptN)`; `(neg)`, `(abs)`, `(not)` the source modifiers; immediates print as numbers and float-table entries as their values.
cat5 prints, in order: flags, name, the modifiers `.3d`, `.a`, `.o`, `.p`, `.s`/`.v`, `.1d`, `.clp`, `.rck` (and the bindless
modifiers), then `(type)(wrmask)`, destination, sources, sampler and texture. Exact spellings of every form are the `display`
templates in the instruction description files (section 2).

## 12. Display

Not applicable: the ISA has no display function. See [DisplayMdpDpu.md](DisplayMdpDpu.md).

## 13. Video and other engines

Not applicable: video codecs are separate hardware. The A7xx gen2 image-processing instructions (`img_bindless.*`, cat5) and the
`wmm` matrix instruction (cat3) are the ISA's only accelerator-style operations.

## 14. Interrupts

The ISA raises no interrupts directly. Faults caused by shaders (an illegal instruction, out-of-range addresses, a hang caused by a
missing varying or a wrong `(ei)`) appear as GPU hang or fault interrupts handled by the kernel driver; see the device documents.

## 15. Power, clocks, thermal, reset

Not applicable at the ISA level. `sleep.s`/`sleep.l` (cat7) only pause a wave. See [AdrenoGmu.md](AdrenoGmu.md).

## 16. Quirks and workarounds

Chip groups are those of section 1.1 (A7xx gen1: 710-730; gen2: 735, 740, 740 v3, X1-45, X1-85, A32; gen3: 750, 753). Every
A8xx part also carries the A7xx base and A7xx gen3 settings unless noted. The `QCTDD` numbers are the vendor's bug identifiers as
recorded in Mesa; the effects below are what the sources state.

| Quirk | Chips | Effect and workaround |
|---|---|---|
| `(jp)` on `end` | A5xx | `end` must not carry `(jp)`; insert a `nop` before `end` to take it |
| `samgq` outside compute and fragment | A6xx+ | split into `samgp0`-`samgp3`, `(sy)` on `samgp2` and `samgp3` |
| `(sat)` ignored on cat4 | A6xx | clamp with a separate instruction |
| `cat3_rel_offset_0_quirk` | A3xx-A5xx | a cat3 instruction whose source 3 is relative with offset 0 does not work; keep such a value in a register |
| `predtf_nop_quirk` | A6xx gen4, A7xx, A8xx | after the second `predt`/`predf` of a pair, 4 `nop` slots (Mesa: a repeated `nop` at the start of that block) |
| `prede_nop_quirk` | A6xx gen3, gen4, A7xx, A8xx | 6 `nop` slots after `prede` |
| `round_robin_errata` | A6xx gen3, gen4, A7xx (not A8xx) | fair wave scheduling only with at most 8 resident waves (section 9.5) |
| alias…texture across an instruction-cache line | A7xx, A8xx | an `alias` table plus the cat5 instruction it applies to must lie within one 16-instruction line (hang otherwise); pad with `nop`s |
| QCTDD06363318 | A6xx (all, including A702; not A7xx) | `movs` converts half to full whenever the source type is half, whatever the destination type; do not fold a conversion to a half destination into `movs`. Separately, `movs.u8…` does not work on any generation |
| QCTDD07824087 | A7xx gen1 | `alias.tex` gives wrong results when one texture instruction has a half and a full alias register with the same number (`hr40.x` and `r40.x`); allocate them apart |
| QCTDD08049535 | A7xx gen1, gen2 | when the fragment varyings take an odd number of vec4 slots, pad `VPC_PS_CNTL.NUMNONPOSVAR` by 4 more components, or loaded varyings can be garbage |
| QCTDD08407086 | A7xx gen1 | compute shaders end with `(ss)(sy)(jp)lock; unlock; end` |
| QCTDD08517960 | A7xx gen1, gen2 | a fragment shader with zero `constlen` can corrupt the constants of later fragment shaders (cause unknown); always give the FS at least 4 vec4 |
| QCTDD08901551 | A7xx gen2 (not gen3) | the last `stsc` before code that reads its constants must be repeated after an `(ss)nop` (the copy may have size 1), so the next `(ss)` really waits |
| QCTDD10204462 | A7xx (not A8xx) | `flat.b` as the last varying fetch needs the dummy `(ss)bary.f (ei)` (section 6.2) |
| QCTDD10789828 | 750, 753 | `a0.x` (relative addressing) must not be used in an early preamble; Mesa disables the early preamble when the preamble needs it |
| QCTDD10982019 | A8xx gen1 (810, 812, 825, 830, 831) | the hardware computes per-wave private-memory addresses as if waves had 128 fibers; double the per-SP private size in the per-wave layout |
| QCTDD11147232 | A7xx (not A8xx) | `alias.tex` may hang between a `mova` and the `(ul)` that ends its use; keep aliases out of that range |
| QCTDD11168486 | A7xx gen2 | when `ldc.k` in an early preamble writes constants at or above c255.x (the description says c256), the draw's constants may be lost; a `(sy)nop` before `shpe` is needed (the `(sy)` on `shpe` is not enough); all stages |
| QCTDD11183148 | A7xx, A8xx | `alias.tex` may hang inside a `predt`/`predf` … `prede` sequence; do not alias there |
| QCTDD13523866 | 750, 753, all A8xx | when the main shader has exactly one ALU instruction (moves not counted) and it reads a constant, add a dummy `mov.f32f32 r0.x, r0.x` before `end` |
| `prefetch_sam_helpers_quirk` | A7xx, A8xx | the dummy `sam.s2en` of a texture prefetch reads its source 2 from fiber 0, so helper fibers must not be dropped before it (section 6.3) |
| `has_salu_int_narrowing_quirk` | A8xx gen1, gen2 | an integer narrowing conversion from a GPR to a uniform (shared) register does not truncate: if any high bit is set the result saturates to 0x7fff or 0xffff by source signedness (float conversions are fine); only narrow from constants, immediates or shared registers |
| `reading_shading_rate_requires_smask_quirk` | A7xx gen1, gen2 | reading the shading-rate system value also needs the sample-mask system value enabled |
| missing FS input in VS output map | A3xx-A5xx | map every FS-read location, pointing unwritten ones at `r0.x`; A3xx also needs a position output (use `r0.x` if the VS has none) |
| bit-field mask (`mgen.b`/`bfm`) | all A3xx (observed on 307) | gives wrong results; build the mask with shifts (see [AdrenoA3xx.md](AdrenoA3xx.md)) |
| no texture prefetch | 810, 812 and every A8xx gen2 part (829, 840, X2-45, X2-85, X2-90) | Mesa disables fragment texture prefetch (`has_fs_tex_prefetch` off in the 810/812 entry and in `a8xx_gen2`); 825, 830 and 831 keep it. The 810/812 entry says it may be needed on all A8xx, which would add 825/830/831 |

## 17. Kernel-to-user interface

The kernel driver does not interpret shader code. Shaders reach the GPU as buffer objects whose addresses user space writes into
command streams (section 10). On A6xx+ the kernel's GPU crash-state capture reads the SP's internal memories through the debug
path, among them the instruction RAM (`SP_INST_DATA`, 0x800 dwords), the local buffers (`SP_LB_0_DATA`-`SP_LB_5_DATA`), the
constant buffers (`SP_CB_BINDLESS_DATA`, `SP_CB_LEGACY_DATA`) and the instruction tags (`SP_INST_TAG`); a dump can be decoded with
this ISA. The capture mechanism is described in the device documents.

## 18. Implementation checklist

1. Read the chip id; derive the generation and the per-chip parameters of section 1.2 (wave size, register budget, instruction
   cache, feature flags, quirks).
2. Encoder/decoder: implement the categories from [Ir3ShaderIsa.Encodings.md](Ir3ShaderIsa.Encodings.md), selecting encodings by
   generation; check round-tripping against the instruction/disassembly pairs in Mesa's `src/freedreno/ir3/tests/disasm.c` (and the
   delay rules against `ir3/tests/delay.c`). The vendor-compiled A3xx, A4xx and A5xx binaries in the Qualcomm kernel driver
   (section 9.1) are a second, independent decode test: every word must decode, and the `(rptN)nop` gaps in them match the delay
   rules of section 6.1 (for example 6 slots between `mova a0.x` and its first relative use on A5xx).
3. Register allocation honouring half/full rules (separate files before A6xx, merged on A6xx+), shared registers written only
   from one fiber or the scalar ALU, and the fixed registers of section 11.3.
4. Scheduler and legaliser: delay slots, `(ss)`/`(sy)` including write-after-read, `(nopN)` packing on A6xx+, `(ei)`, `(jp)`, `(eq)`,
   end-of-shader rules, and the quirks of section 16.
5. Shader object: pad to `instrlen`, append constant data, align as in section 9.1.
6. Driver: program the stage registers (section 5.4 and the device documents), load code and constants (section 10), allocate private
   memory (section 9.2), size compute shared memory and `CONSTANTRAMMODE` (section 9.5).
7. Linkage: build the VPC map and the primitive map, the tessellation/geometry constants and the fragment system-value registers.
8. Validate with known shaders: a passthrough VS/FS, a texture sample, a compute shader using local memory and barriers, a shader
   with spilling (private memory), tessellation and geometry pipelines, on real hardware (QEMU does not emulate Adreno GPUs).

## 19. Open gaps

Searched for every entry below: the Mesa tree (instruction description files, the ir3 compiler and its tests, the Gallium and Turnip
drivers, `docs/drivers/freedreno`), mesa-amber's older ir3, the Linux msm driver, the Qualcomm KGSL trees under `reference/`
(`qcom-graphics-kernel`, `qcom-graphics-kernel-lnx16`, `kgsl-gen8`, `kgsl-msm8994`, `kgsl-apq8084`, `msm-3.4-kgsl`; register headers, snapshot
tables and the vendor shader binaries named in section 2) and the freedreno wiki's A3xx ISA page. Qualcomm publishes no ISA
specification. Most of the remaining entries can only be settled on a real GPU; the common method is a small compute shader that
executes the instruction under test on known inputs and stores its destination registers to a buffer with `stg`, run on the chip
named, compared with the expected outcomes listed.

Closed in this revision: `.rck` (section 11.2.6), `rgetpos` (11.2.6), `SP_xS_TSIZE` (5.4), the per-stage register offsets (5.4),
which compute values A4xx injects (11.3.5), cat1 `DM` as the compiler uses it and integer `(sat)` (11.1, 11.2.2), the A8xx gen2
texture-prefetch state (16), padding after `end` on A3xx-A5xx (9.1), and the A5xx load-state source alignment (9.1).

The entries below are grouped by what would settle them.

### Needs a hardware test (sources document the expected behaviour)

- **Instruction-cache size on A6xx gen3+, A7xx and A8xx** (section 9.4): Mesa uses 127 units of 16 instructions (inherited for A8xx);
  the vendor dump sizes suggest more on A8xx. Test on an 830 or 840: preload a shader of `n` units with `CP_LOAD_STATE6` and
  `NUM_UNIT = n`, place the program in memory that is then overwritten (or unmapped) before the draw, and find the largest `n` that
  still runs correctly; repeat on an A740 to confirm 127.
- **Minimum `SP_xS_BASE` alignment** (section 9.1): register database 32 bytes, Mesa 128. Test on an A6xx/A7xx: run the same shader
  at base addresses 32, 64 and 96 bytes past a 128-byte boundary; wrong results or a fault mean 128 is required.
- **Padding after `end` on A6xx+** (section 9.1): the vendor binaries for A3xx-A5xx pad only to the unit. Test on an A6xx/A7xx:
  place a shader whose `end` is the last instruction of its last unit at the end of a mapped page with an unmapped page after it; a
  page fault means the SP reads ahead.
- **Descriptor-set alignment** (section 11.6): the field allows 4 bytes, the drivers use 64. Test on an A6xx: place a bindless set
  at 16 and at 32 bytes past a 64-byte boundary and sample from it.
- **`SP_UPDATE_CNTL` and A6xx shared constants** (section 5.3): Mesa states that the shared-constant bit only acts while
  `HLSQ_SHARED_CONSTS` is enabled. Test on an A630: load shared constants for draw 1, disable shared constants, write
  `SP_UPDATE_CNTL`, then enable them again for draw 2 without loading; seeing draw 1's values in draw 2 confirms the rule.
- **Compute `THREADSIZE` on chips without double wave size** (section 11.3.5): Turnip states that the wave size comes from
  `SP_PS_WAVE_CNTL`. Test on an A610 or A612 (A618 has double wave size and does not qualify): dispatch with
  `SP_CS_CNTL_0.THREADSIZE` = 64 and `SP_PS_WAVE_CNTL` = 128 and the reverse, recording the subgroup size each fiber sees.
- **`(sat)` on a float-to-float `cov`** (section 11.2.2): Mesa uses `DM` as clamp-to-type on conversions. Test `cov.f32f16 (sat)`
  with 2.0 and 1e6 on an A6xx: 1.0 for both means [0, 1] clamping, 2.0 and 65504 mean clamping to the f16 range, 2.0 and
  infinity mean the bit has no effect on float conversions.
- **A8xx texture prefetch on 825, 830 and 831** (section 16): Mesa keeps it on; the 810/812 entry suspects every A8xx. Test a
  fragment shader using prefetch against the same shader with normal `sam`s on an 830.
- **A3xx/A4xx occupancy parameters** (section 1.2): `reg_size_vec4` for A3xx (96, "to confirm" in the source) and A4xx (48, not
  measured), the A4xx wave size (32 fibers, unconfirmed) and the empirical A3xx-A5xx `fibers_per_sp` values. The values to use are
  recorded; they are tuning and sizing inputs, not correctness ones, except `fibers_per_sp`, which must not be smaller than the real
  count (use the recorded value). Measure by occupancy: on an A330 and an A420 run a compute shader with a rising register
  footprint in which each wave increments a global counter with an atomic on entry and decrements it before `end` while recording
  the maximum it saw, and find the footprints at which that maximum (the resident wave count) halves. The A4xx wave size shows in
  the same test with one counter increment per fiber instead of per wave: the ratio of the two maxima.
- Nothing in this document has been checked on hardware. All values come from the sources in section 2: Mesa, the Linux kernel's
  crash-dump block list, and the Qualcomm KGSL driver's register setups, dump tables and vendor shader binaries.

### No public source

- **A3xx compute system values**: the A3xx `HLSQ_CL_CONTROL_0_REG`/`_1_REG`/`KERNEL_CONST_REG`/`WG_OFFSET_REG` have no known fields
  in any tree (Mesa's and mesa-amber's register databases, `kgsl-msm8994` and `msm-3.4-kgsl`, whose A3xx setups write all four as 0,
  section 11.3.5). Mesa has no A3xx compute support, so a driver that also leaves compute out on A3xx does not need them. Test on
  an A320/A330 with the A4xx field layout: point `LOCALIDREGID` ([31:24]) at `r1.x` and `WGIDCONSTID` ([11:0]) at a constant,
  dispatch 2 × 2 work groups of 4 fibers through `CP_EXEC_CL`, and store `r1.x`/the constant; per-fiber ids confirm the A4xx layout.

### Not needed by a driver (hardware internals; the compiler rules that work are documented)

- **Never-emitted opcodes**: `flow_rev`, `bkt`, `brax` (cat0); `cmpv.*` results, `setrm` (cat2); `madsh.u16`, the condition of
  `sel.s*`/`sel.f*` (cat3); `conv`, `convm`, `rgetinfo` (cat5); the `mova.r` (A8xx) `R0`/`R1` values. The encodings are known (the
  companion table); the operations are not. Mesa's compiler implements every API without them. Test per opcode on an A6xx or A7xx
  (A8xx for `mova.r`): for `cmpv`, run `cmpv.f.lt r2.x, r0.x, r1.x` with true and false inputs and check whether the result is
  src1, 1 or ~0, and what a false compare leaves; for `sel.s32 r2.x, r0.x, r1.x, r0.y` set `r1.x` to -1, 0, 1 (and for `sel.f32` to
  -0.0, +0.0, NaN) and see which source is chosen; for `madsh.u16` use inputs whose high halves differ from their low halves and
  compare with the `madsh.m16` formula and its variants; for `setrm`, follow it with `add.f` of two values whose sum rounds
  differently in each mode.
- **Opcodes without an encoding in the description files** (named only in Mesa's opcode list): cat0 `stks` (0/17), `stkr`
  (0/18), `xset` (0/19), `xclr` (0/20), `dbg` (0/22); cat6 `resfmt` (opcode 14, shared with `ray_intersection` from A7xx), `pipr`,
  `pipc`, `emit2`, `endls` (Mesa's internal numbers 32-35, marked with question marks; their hardware opcodes are unknown); the
  texture prefetch exists only as fragment-shader state (section 11.3.2), not as an instruction.
- **Bits whose effect is unknown**: `(ul)` (bit 45), `(last)` (bit 10 of a GPR source, A7xx+), cat5 bit 17 (seen in vendor
  traces of `samgpN`), geometry vertex-flags bits other than the stream and bit 2, and what `lock`/`unlock` lock. Set them as
  the compiler (and, for `(ul)`, the vendor compiler) does (sections 11.1, 11.1.1, 11.3.3, 11.2.8). Whether a missing `(ul)` or
  `(last)` costs speed or correctness can be tested on an A7xx by running the same relative-addressing loop with and without them
  and comparing results and the SP's busy cycles.
- **Integer immediate on a float cat2 operation**: never emitted (section 11.1.1). Run `add.f r1.x, r0.x, <immediate form 100,
  value 1>` with `r0.x` = 0.0 on an A6xx; a result of 1.0 means the hardware converts, 1.4e-45 (0x00000001) means it reinterprets
  the bits, 0.5 means it reads the value as a float-table index.
- **`brac` uniformity**: Mesa never uses `brac`. Whether it skips the branch stack can be seen by nesting `brac` deeper than the
  `BRANCHSTACK` value programmed for the shader on an A6xx: no hang means it does not push.
- **Root causes** of the vendor quirks of section 16 (for QCTDD08517960 Mesa says the cause is unknown) and the reason for the
  `samgq` split; their effects and workarounds, which are what a compiler needs, are documented.
- **Registers `r56`-`r60`** (regids 0xe0-0xf3): never emitted. Read and write them on an A6xx from a compute shader; a fault, a
  constant value or plain storage each tells what they are.
- **The A3xx `(nopN)` encoding**: the vendor A3xx/A4xx binaries use `(rptN)nop` only, and so must a compiler for A3xx. Encode
  `(nop3)` on a cat2 instruction feeding a dependent ALU instruction with no other gap on an A320 and check the result; a wrong
  value means A3xx has no `(nopN)`.

### Covered by another document

- **A8xx register-level changes** beyond the generated stage-register table: described in [AdrenoA8xx.md](AdrenoA8xx.md) (the
  differences from A7xx a user-mode driver must follow) and its register companion
  [AdrenoA8xx.StateRegisters.md](AdrenoA8xx.StateRegisters.md).
