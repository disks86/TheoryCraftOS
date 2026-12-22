# AMD GCN/RDNA shader ISA (GFX6 to GFX12)

This document describes the shader instruction set of AMD graphics cores from Southern Islands (GCN 1, GFX6) to Navi 4x (RDNA 4,
GFX12), as the Mesa ACO compiler and the RADV and radeonsi drivers use it. It covers the instruction formats and their encodings,
the register file and operand numbering, the wait counters and hazards a code generator must respect, the shader ABI of each
hardware stage (what the hardware loads into SGPRs and VGPRs when a wave starts), the SPI/COMPUTE registers that describe a shader
to the hardware, and the layout and upload of shader binaries.

Companion files:

- [GcnShaderIsa.Opcodes.md](GcnShaderIsa.Opcodes.md): every instruction ACO knows, with its opcode in every generation (1,567
  instructions, generated).
- [GcnShaderIsa.ShaderRegisters.md](GcnShaderIsa.ShaderRegisters.md): the SPI_SHADER_*, COMPUTE_*, SPI_PS_* and SQ_WAVE_*
  registers with their fields per generation (generated).
- [GcnShaderIsa.LlvmOpcodes.md](GcnShaderIsa.LlvmOpcodes.md): opcodes that the LLVM AMDGPU assembler encodes but ACO does not
  know, per generation, and the one opcode where the two disagree (generated from LLVM's MC tests).
- [GcnShaderIsa.CdnaMatrix.md](GcnShaderIsa.CdnaMatrix.md): the CDNA matrix (MFMA, SMFMAC, AccVGPR) opcodes of MI100 to MI350
  (generated from LLVM; see section 5.8).
- [GcnShaderIsa.Gfx125Gfx13.md](GcnShaderIsa.Gfx125Gfx13.md): the opcodes of GFX12.5 (gfx1250, with the gfx1251 additions) and
  GFX13 (gfx1310) beside GFX12, and LLVM's feature matrix for the three (generated from LLVM; see section 5.9).

Buffer, image and sampler descriptor layouts (the 128/256-bit resource words that shaders load into SGPRs) are not repeated here.
They are in the device documents and their register companions: [SouthernSeaIslands.md](SouthernSeaIslands.md) and
[SouthernSeaIslands.StateRegisters.md](SouthernSeaIslands.StateRegisters.md) (GFX6/7),
[VolcanicIslandsPolaris.Registers.md](VolcanicIslandsPolaris.Registers.md) (GFX8), [Vega.Registers.md](Vega.Registers.md) (GFX9),
[Navi1x.Registers.md](Navi1x.Registers.md) (GFX10, also used by GFX10.3 in [Navi2x.md](Navi2x.md)),
[Navi3x.Registers.md](Navi3x.Registers.md) (GFX11) and [Navi4x.Registers.md](Navi4x.Registers.md) (GFX12).

## 1. Scope and identification

The shader core has no PCI identity of its own. It is part of the graphics engine (GC) of every AMD GPU and APU since 2012. The
generation, which this document calls the "GFX level", decides the encoding. It follows from the GC IP version reported by the
IP discovery table (GFX9 and later) or from the chip family (earlier chips); see [AmdgpuCore.md](AmdgpuCore.md) and
[RadeonKmsCore.md](RadeonKmsCore.md).

| GFX level | Architecture | Chips (examples) | Device document |
|---|---|---|---|
| GFX6 | GCN 1 | Tahiti, Pitcairn, Cape Verde, Oland, Hainan | [SouthernSeaIslands.md](SouthernSeaIslands.md) |
| GFX7 | GCN 2 | Bonaire, Hawaii, Kaveri, Kabini, Mullins | [SouthernSeaIslands.md](SouthernSeaIslands.md) |
| GFX8 | GCN 3/4 | Tonga, Iceland, Fiji, Carrizo, Stoney, Polaris 10/11/12, VegaM | [VolcanicIslandsPolaris.md](VolcanicIslandsPolaris.md) |
| GFX9 | GCN 5 | Vega 10/12/20, Raven, Renoir and the other Vega APUs | [Vega.md](Vega.md) |
| GFX10 | RDNA 1 | Navi 10/12/14 | [Navi1x.md](Navi1x.md) |
| GFX10.3 | RDNA 2 | Navi 21-24, Van Gogh, Rembrandt, Raphael, Mendocino | [Navi2x.md](Navi2x.md) |
| GFX11 | RDNA 3 | Navi 31/32/33, Phoenix | [Navi3x.md](Navi3x.md) |
| GFX11.5 | RDNA 3.5 | Strix Point, Strix Halo, Krackan | [Navi3x.md](Navi3x.md) |
| GFX11.7 | RDNA 3.x ("RDNA 4m" in LLVM) | APUs with GC IP 11.7.0 and 11.7.1 (Mesa `CHIP_GFX1170`/`CHIP_GFX1171`, LLVM targets gfx1170, gfx1171, gfx1172); no product names published in any source | [Navi3x.md](Navi3x.md) |
| GFX12 | RDNA 4 | Navi 44/48 | [Navi4x.md](Navi4x.md) |
| GFX12.5 | GC IP 12.1.0 (Mesa `GFX12_1`, `CHIP_GFX1210`; amdkfd target 120500; LLVM gfx1250) | Linux drives it as a multi-die compute accelerator (SoC v1.0, several XCCs, no graphics engine); LLVM's processor table calls gfx1250 an APU; no product name published | [Navi4x.md](Navi4x.md) section 16.6; encodings in section 5.9 |
| GFX13 | "RDNA 5" in LLVM (Mesa `GFX13`, `CHIP_GFX1310`; LLVM gfx1310) | dGPU in LLVM's table; no product name published | [Navi4x.Gfx13Registers.md](Navi4x.Gfx13Registers.md); encodings in section 5.9 |

GFX11.7 is an RDNA 3 core that takes some RDNA 4 features, hence its own opcode column. Mesa (`common/amd_family.c`,
`common/ac_gpu_info.c`) maps GC IP 11.7 to GFX11_7 and family `FAMILY_GFX1170`, both chips being APUs; Linux
(`amdgpu/amdgpu_discovery.c`) handles GC 11.7.0 and 11.7.1 and loads `gc_11_7_0_*` firmware. LLVM (`docs/AMDGPUUsage.md`,
processor table) lists gfx1170 to gfx1172 as "GCN GFX11.7 (RDNA 4m)" APUs that accept the cumode and wavefrontsize64 target features, with architected flat
scratch and packed work-item IDs. The marketing names are "TBA" in all three trees.

GFX12.5 and GFX13 are the two levels after GFX12. Mesa (`common/ac_gpu_info.c`, `common/amd_family.c`) maps GC IP 12.1 to
`GFX12_1` (`CHIP_GFX1210`, family `FAMILY_NV4` with a different minor) and GC IP 13 to `GFX13` (`CHIP_GFX1310`). Linux handles GC
12.1.0 (`gfx_v12_1.c`, `gmc_v12_0.c`), and amdkfd reports it as `gfx_target_version` 120500 (`amdkfd/kfd_device.c`), the same
number as LLVM's gfx1250. LLVM's processor table (`docs/AMDGPUUsage.md`) lists gfx1250 (triple `amdgpu12.50`, ELF machine 0x049)
as a wave32-only APU with xnack, architected flat scratch, packed work-item IDs, "Globally Accessible Scratch" and workgroup
clusters, and gfx1310 (`amdgpu13.10`, 0x050) as a "GCN GFX13 (RDNA 5)" dGPU that accepts cumode and wavefrontsize64 (LLVM).
LLVM also defines gfx1251 (`amdgpu12.51`, 0x05a, APU with xnack), gfx1260 (`amdgpu12.60`, 0x060, an APU that LLVM lists without
xnack and whose comment says it has no XNACK replay), gfx1250-strict (`amdgpu12.50s`, 0x0eb, listed as a dGPU, the gfx1250
feature set plus a few hazard features and the cube, lerp, SAD and normalising-conversion instructions), the gfx12-5-generic
target (`amdgpu12.5`, 0x05b, covering gfx1250, gfx1251 and gfx1260, "functionally equivalent to gfx1250") and gfx13-generic
(`amdgpu13`, 0x063); all product names are "TBA" (LLVM `docs/AMDGPUUsage.md` processor, generic-processor and
`EF_AMDGPU_MACH` tables, `GCNFeatures.td`). Mesa's ACO compiler does not yet generate code for either level (its GFX12_1 ELF writer is unfinished), so their
encodings in section 5.9 and in [GcnShaderIsa.Gfx125Gfx13.md](GcnShaderIsa.Gfx125Gfx13.md) are taken from LLVM. The compute-only CDNA
cores (GFX9.0.8 MI100, GFX9.0.a MI200, GFX9.4.2 MI300, GFX9.5.0 MI350; Mesa `gfx940.json`) share the GFX9 encoding; their only
additions, the matrix instructions and the accumulation registers, are in section 5.8, taken from LLVM because Mesa has no
compiler for them.

The encoding changes in large steps. ACO uses one opcode table per group:

| Opcode column | Used for |
|---|---|
| gfx6, gfx7 | GFX6 and GFX7 (identical except where an instruction is only in one of them) |
| gfx8, gfx9 | GFX8 and GFX9 |
| gfx10 | GFX10 and GFX10.3 |
| gfx11 | GFX11 and GFX11.5 |
| gfx11_7 | GFX11.7 |
| gfx12 | GFX12 |
| GFX12.5, GFX13 columns of GcnShaderIsa.Gfx125Gfx13.md | GFX12.5 and GFX13 (from LLVM; ACO has no table for them) |

The older radeon-era cores (R300 to Northern Islands, VLIW ISA) are covered in [R300.md](R300.md), [R600R700.md](R600R700.md) and
[EvergreenNorthernIslands.md](EvergreenNorthernIslands.md); their instruction set is unrelated.

## 2. Sources

All facts come from these trees, read but not modified:

Mesa (3a97c266, 27.0.0-devel), under `src/amd/`:

- `compiler/aco_opcodes.py`: the opcode table, formats, instruction classes. Source of GcnShaderIsa.Opcodes.md.
- `compiler/aco_assembler.cpp`: the bit layout of every format per generation, branch fixups, padding, constant data.
- `compiler/aco_ir.h`, `compiler/aco_ir.cpp`: register numbering, inline constants, wait counter packing, device limits, hardware
  register IDs, cache-policy bits.
- `compiler/aco_insert_NOPs.cpp`, `compiler/README-ISA.md`: hazards and hardware bugs.
- `compiler/aco_insert_waitcnt.cpp`: which instruction increments which counter.
- `compiler/aco_builder_h.py`: DPP control values, swizzle patterns, message IDs.
- `compiler/aco_lower_to_hw_instr.cpp`, `compiler/instruction_selection/aco_isel_helpers.cpp`,
  `compiler/instruction_selection/aco_select_trap_handler.cpp`, `compiler/aco_shader_info.h`: scratch setup, interpolation
  sequences, trap handler, relocation symbols.
- `common/ac_shader_util.c`, `common/ac_gpu_info.c`, `common/ac_binary.c`: PS input VGPRs, export formats, scratch and LDS
  granularity, wave and register limits, prefetch padding.
- `common/nir/ac_nir_lower_intrinsics_to_args.c`, `common/nir/ac_nir_prerast_utils.c`: bit layouts of packed system values, the
  NGG primitive export word and the GS_ALLOC_REQ message.
- `vulkan/radv_shader_args.c`, `vulkan/radv_shader.c`, `vulkan/radv_shader_graphics.c`, `vulkan/radv_shader_compute.c`,
  `vulkan/radv_cmd_buffer.c`, `vulkan/radv_queue.c`: argument order per stage, RSRC programming, register emission.
- `registers/gfx6.json` to `registers/gfx12.json`: register database. Source of GcnShaderIsa.ShaderRegisters.md.
- `../gallium/drivers/radeonsi/si_shader.h`, `../gallium/drivers/radeonsi/gfx/si_shader_aco.c`,
  `../gallium/drivers/radeonsi/gfx/si_shader_binary.c`: radeonsi user SGPR layout, symbol patching, upload.

Linux (21eda3ea, 7.4-rc7), under `drivers/gpu/drm/amd/`:

- `amdgpu/gfx_v9_0.c`, `amdgpu/gmc_v9_0.c` (and the v7, v8, v10, v11 equivalents): SH_MEM_CONFIG/SH_MEM_BASES and the flat
  apertures.
- `amdkfd/kfd_flat_memory.c`, `amdkfd/kfd_priv.h`, `amdkfd/cwsr_trap_handler_gfx*.asm`: compute apertures and the CWSR trap
  handler.
- `include/asic_reg/gc/gc_*_offset.h`, `gc_*_sh_mask.h`: register offsets, indirect SQ_WAVE_* register indexes and field masks
  (used to check GcnShaderIsa.ShaderRegisters.md).
- `include/vega10_enum.h`, `include/asic_reg/gca/gfx_8_0_enum.h`: operand numbers, message IDs and hardware register IDs that
  ACO does not name.
- `amdgpu/soc15_int.h`, `amdkfd/kfd_int_process_v9.c`, `amdkfd/kfd_int_process_v11.c`: the SQ interrupt word (section 14).
- `amdgpu/amdgpu_amdkfd_gfx_v9.c`, `amdgpu/amdgpu_amdkfd_gfx_v10.c`, `amdkfd/kfd_device_queue_manager.c`: trap handler
  (TBA/TMA) registers per VMID.

Mesa additionally: `vulkan/tools/radv_debug_hang.c` (TTMP0/1 decoding after a trap) and `../gallium/drivers/radeonsi/si_descriptors.c`
(the merged-stage s0/s1 pointer).

LLVM AMDGPU back end (llvm-project f872d7e2, `reference/llvm-amdgpu`, a sparse checkout of `llvm/lib/Target/AMDGPU`,
`llvm/docs` and `llvm/test/MC/AMDGPU`). Facts taken from it are marked "(LLVM)" beside them:

- `SIDefines.h`, `Utils/AMDGPUAsmUtils.cpp`, `Utils/AMDGPUBaseInfo.{h,cpp}`: message, hardware-register and swizzle encodings,
  cache-policy bits, packed inline constants, VOPD bank rules, MFMA source formats.
- `SIInstrFormats.td`, `SMInstructions.td`, `BUFInstructions.td`, `FLATInstructions.td`, `MIMGInstructions.td`,
  `VOPInstructions.td`, `VOP3Instructions.td`, `VOP3PInstructions.td`, `VINTERPInstructions.td`, `DSInstructions.td`: bit layouts
  (GFX12 SMEM and VBUFFER, GFX10 MUBUF, VOP3P, VOP3P-MAI) and the CDNA opcode list (source of GcnShaderIsa.CdnaMatrix.md).
- `GCNVOPDUtils.cpp`, `GCNHazardRecognizer.cpp`, `SIFrameLowering.cpp`, `AsmParser/AMDGPUAsmParser.cpp`: VOPD pairing, MFMA
  hazards, scratch setup, which generations accept an operand.
- `docs/AMDGPUUsage.md`, `docs/AMDGPUOperandSyntax.md`: processor table, initial kernel register state, flat scratch, LDS_DIRECT,
  ACCUM_OFFSET.
- `test/MC/AMDGPU/*.s`: assembler tests with expected encodings per generation (source of GcnShaderIsa.LlvmOpcodes.md).

AMD "AMD matrix cores" lab notes (GPUOpen, `gpuopen.com/learn/amd-lab-notes/amd-lab-notes-matrix-cores-readme`, also on the
ROCm blog): the meaning of the MFMA cbsz/abid/blgp modifiers (5.8).

AMD PAL (c5e80007, 2025-04-29, `reference/pal`): `src/core/hw/gfxip/gfx9/gfx9QueueContexts.cpp`,
`gfx9PipelineChunkVsPs.cpp`, `gfx12/gfx12QueueContexts.cpp` (section 10.1, marked "(PAL)").

Linux additionally: `amdkfd/kfd_int_process_v10.c`, `amdkfd/kfd_int_process_v12_1.c` (section 14), `amdgpu/amdgpu_discovery.c`,
`amdgpu/amdgpu_amdkfd_gfx_v10.c`, `_v11.c`, `_v12.c`, `include/navi10_enum.h`, `include/soc21_enum.h` (SQ_CMD).
Mesa additionally: `compiler/aco_scheduler_ilp.cpp` (VOPD), `compiler/aco_optimizer.cpp` (packed constants),
`common/amd_family.c`.

For GFX12.5 and GFX13 (section 5.9 and the GFX12.1 column of section 9):

- Linux: `amdgpu/gmc_v12_0.c` (apertures, 57-bit VM size), `amdgpu/gfx_v12_1.c` (SH_MEM_CONFIG/SH_MEM_BASES programming),
  `amdkfd/kfd_flat_memory.c` (`kfd_init_apertures_v12`), `amdkfd/kfd_device.c` (target version), `amdgpu/amdgpu_gmc.h` (VA hole),
  `include/asic_reg/gc/gc_12_1_0_offset.h`, `gc_12_1_0_sh_mask.h`, `include/soc_v1_0_enum.h`,
  `amdkfd/kfd_device_queue_manager_v12_1.c`, and `amdkfd/cwsr_trap_handler_gfx12.asm` (its GC 12.1 build, `CHIP_GC_12_0_3`:
  the s_set_vgpr_msb fix-up, VGPR MSB save, VOP3PX2 PC rewind; 5.9.2, 5.9.5).
- Mesa: `common/ac_gpu_info.c`, `common/amd_family.c`, `compiler/aco_elf.cpp`,
  `compiler/instruction_selection/aco_select_nir_intrinsics.cpp` and `aco_select_vs_prolog.cpp` (the GFX13 five-dword buffer
  descriptor), `registers/gfx13-rsrc.json` (GFX13 buffer descriptor words, 5.9.1).
- LLVM: `SMInstructions.td`, `FLATInstructions.td`, `BUFInstructions.td`, `MIMGInstructions.td`, `DSInstructions.td`,
  `DSDIRInstructions.td`, `VINTERPInstructions.td`, `VOPDInstructions.td`, `VOP3PInstructions.td` (VOP3PX2), `SOPInstructions.td`,
  `SIInstrFormats.td`, `SIInstrInfo.td`, `SIRegisterInfo.td`, `GCNFeatures.td`, `AMDGPU.td`, `SIDefines.h`, `SIISelLowering.cpp`
  (globally addressable scratch), `AMDGPULowerVGPREncoding.cpp`, `Utils/AMDGPUAsmUtils.cpp`, `Utils/AMDGPUBaseInfo.cpp`,
  `MCTargetDesc/AMDGPUMCCodeEmitter.cpp` (64-bit literals), `AsmParser/AMDGPUAsmParser.cpp`, `docs/AMDGPUUsage.md` (processor
  table, kernel descriptor, "Memory Model GFX12.5"), and the `gfx12*`, `gfx1250*`, `gfx1251*` and `gfx13*` tests under
  `test/MC/AMDGPU` (source of GcnShaderIsa.Gfx125Gfx13.md).

AMD "Vega" Instruction Set Architecture reference guide (GFX9), read in the HTML rendering of AMD's ROCm documentation
(`cgmb-rocm-docs.readthedocs.io`, GCN_ISA_Manuals): only the "LDS Direct Reads" section (M0 layout of LDS_DIRECT, 5.1), marked
"(Vega ISA)". Its DS_SWIZZLE_B32 entry gives no decoding of the FFT and rotate modes. The other ISA manuals (PDFs) could not be
fetched from this environment. Where no source explains a value, this document says so.

## 3. Hardware overview

### 3.1 Execution model

- A **wave** (wavefront) is the unit of execution: 64 lanes on GCN (GFX6 to GFX9); 32 or 64 lanes on RDNA (GFX10 and later), chosen
  per shader. One program counter, one set of scalar registers, one set of per-lane vector registers.
- **SALU** (scalar ALU) runs once per wave on 32/64-bit SGPR values; **VALU** runs once per lane on VGPRs. Lane masks (EXEC, VCC,
  compare results) are 64-bit SGPR pairs in wave64 and single 32-bit SGPRs in wave32.
- **EXEC** selects which lanes a vector instruction writes. Branching is done by changing EXEC (divergent control flow) or by
  scalar branches on SCC, VCCZ or EXECZ (uniform control flow).
- **SMEM** (scalar memory) loads constants and descriptors through the scalar cache into SGPRs. **VMEM** (buffer, image, flat,
  global, scratch) moves per-lane data. **DS** accesses LDS (local data share, the workgroup's on-chip memory) and GDS (global data
  share, GFX6 to GFX11). **EXP** sends results to fixed-function hardware (colour, depth, position, parameters, primitives).
- A **CU** (compute unit) on GCN has 4 SIMD16 units, each running wave64 over 4 cycles. On RDNA a **WGP** (workgroup processor)
  pairs two CUs; each CU has 2 SIMD32 units. Mesa uses 4 SIMDs per CU before GFX10 and 2 from GFX10 on.
- On RDNA a workgroup runs in **CU mode** (its waves share one CU's LDS half) or **WGP mode** (spread over both CUs, sharing all LDS).
  This is the WGP_MODE bit of RSRC1.

### 3.2 Register file limits

| Item | GFX6/7 | GFX8 | GFX9 | GFX10 | GFX10.3 | GFX11/11.5 | GFX12 |
|---|---|---|---|---|---|---|---|
| Max waves per SIMD | 10 | 10 (8 on Polaris to VegaM) | 10 | 20 | 16 | 16 | 16 |
| Physical SGPRs per SIMD | 512 | 800 | 800 | 108 per wave slot | same | same | same |
| SGPRs allocated per wave (max) | 104 | 102 (always 96 on Tonga, Iceland) | 102 | 108, fixed (includes VCC as s106/s107) | same | same | same |
| SGPR allocation granule | 8 | 16 | 16 | fixed | fixed | fixed | fixed |
| VGPRs per SIMD (wave64 units) | 256 | 256 | 256 | 512 | 512 | 512, or 768 on Navi 31/32 and Strix Halo | 768 |
| VGPR allocation granule (wave64) | 4 | 4 | 4 | 4 | physical/64 (8 or 12) | as GFX10.3 | as GFX10.3 |
| LDS per workgroup | 32 KiB | 64 KiB | 64 KiB | 64 KiB | 64 KiB | 64 KiB | 64 KiB |

VGPR numbers are per lane; a wave can address up to 256 VGPRs. Whatever the allocation granule, the VGPRS field of RSRC1 counts
units of 4 VGPRs for wave64 and 8 for wave32 (section 11.3). The chip's own count can also come from the kernel
(num_shader_visible_vgprs, given in wave32 units on GFX10+), which Mesa prefers over its built-in table.

### 3.3 Memory and counters

Each outstanding memory operation is tracked by a counter that the shader waits on with s_waitcnt (GFX6 to GFX11) or the split
s_wait_* instructions (GFX12):

| Counter | Counts | Generations |
|---|---|---|
| vmcnt / loadcnt | VMEM loads (and stores before GFX10); returns in order | all |
| vscnt / storecnt | VMEM stores and atomics without return | GFX10+ |
| expcnt | exports, and on GFX6 the release of store data VGPRs; GFX11+ LDSDIR loads | all |
| lgkmcnt | LDS, GDS, SMEM, s_sendmsg; SMEM may return out of order | GFX6 to GFX11 |
| dscnt | LDS | GFX12 |
| kmcnt | SMEM and messages | GFX12 |
| samplecnt | image sample/gather | GFX12 |
| bvhcnt | BVH (ray tracing) intersect | GFX12 |

FLAT instructions may go to LDS or memory, so they count on both vmcnt and lgkmcnt.

## 5. Register reference

This section covers the registers inside the shader core: the operand number space, the instruction formats, the hardware
registers that s_getreg/s_setreg reach, and the encodings of waits and messages. The memory-mapped SPI and COMPUTE registers that
configure a shader are in section 11 and in GcnShaderIsa.ShaderRegisters.md.

### 5.1 Operand number space

Scalar operand fields are 7 bits (destinations) or 8 bits (sources); vector source fields are 9 bits, where 256 and up are VGPRs.

| Number | Meaning | Notes |
|---|---|---|
| 0-105 | s0-s105 | 0-103 on GFX6/7 |
| 102, 103 | FLAT_SCRATCH lo/hi | GFX8 and GFX9 (on GFX6/7 FLAT_SCRATCH is encoded differently; on GFX10+ it is a hardware register, see 5.6) |
| 104, 105 | XNACK_MASK lo/hi on chips with XNACK | GFX8/GFX9 (operand enum of the Linux register headers; ACO never uses it) |
| 106, 107 | VCC lo/hi | |
| 108-111 | TBA lo/hi, TMA lo/hi | GFX6 to GFX8 |
| 108-123 | TTMP0-15 | GFX9+ (trap temporaries, writable only by the trap handler) |
| 112-123 | TTMP0-11 | GFX6 to GFX8 |
| 124 | M0 before GFX11; NULL (reads 0, writes discarded) on GFX11+ | ACO numbers M0 = 125 and NULL = 124 internally and swaps them when assembling for GFX10 and earlier |
| 125 | NULL on GFX10/10.3; M0 on GFX11+ | GFX10 has NULL at 125 |
| 126, 127 | EXEC lo/hi | |
| 128-192 | inline integer 0 to 64 | value = number - 128 |
| 193-208 | inline integer -1 to -16 | value = 192 - number |
| 233 | DPP8 marker (src0) | GFX10+; 234 = DPP8 with fetch-inactive (GFX11+) |
| 235-238 | SHARED_BASE, SHARED_LIMIT, PRIVATE_BASE, PRIVATE_LIMIT (flat aperture bounds, read-only) | GFX9+ (Linux vega10_enum.h; ACO does not emit them) |
| 239 | POPS_EXITING_WAVE_ID | GFX9 to GFX10.3 |
| 240-247 | inline float 0.5, -0.5, 1.0, -1.0, 2.0, -2.0, 4.0, -4.0 | in the operand's own float size (16, 32 or 64 bit) |
| 248 | inline 1/(2*pi) | GFX8+; 0x3e22f983 as f32, 0x3118 as f16 |
| 249 | SDWA marker (src0) | GFX8 to GFX10.3 |
| 250 | DPP16 marker (src0) | GFX8+ |
| 251 | VCCZ | |
| 252 | EXECZ | |
| 253 | SCC | |
| 254 | LDS_DIRECT: reads one 32-bit value from LDS at an address taken from M0 | GFX6 to GFX10.3 except GFX90A (LLVM); src0 only, not with SDWA or the reversed-operand opcodes; ACO does not use it; GFX11+ has the LDSDIR format instead |
| 255 | literal constant: a 32-bit dword follows the instruction | |
| 256-511 | v0-v255 | |

LDS_DIRECT (LLVM `docs/AMDGPUOperandSyntax.md`, `AsmParser/AMDGPUAsmParser.cpp`; the GFX10 encoding 0xFE is in the MC test
`gfx11_asm_operands.s`): the assembler accepts it on GFX6 to GFX10.3, rejects it on GFX90A and GFX11+, and only in the src0 slot
of a VOP1/VOP2/VOPC/VOP3 instruction without SDWA and without a "rev" opcode (v_subrev, v_lshlrev and similar). The read takes
its address and type from M0 (AMD "Vega" Shader ISA, chapter "Data Share Operations", section "LDS Direct Reads"; not in Mesa,
Linux or LLVM):

| M0 bits | Field |
|---|---|
| 15:0 | LDS byte address |
| 18:16 | data type: 0 unsigned byte, 1 unsigned short, 2 dword, 3 unused, 4 signed byte, 5 signed short (6, 7 not listed) |
| 31:19 | zero |

The byte and short types are zero- or sign-extended to the 32-bit operand. On GFX9 an SALU write of M0 needs one wait state
before an instruction that reads LDS_DIRECT (LLVM `GCNHazardRecognizer.cpp`, `hasReadM0LdsDirectHazard`). The manual read was the
GFX9 one; that GFX6-8 and GFX10 use the same M0 layout is assumed from the shared operand number (unverified).

A literal is one extra dword after the instruction (after the DPP/SDWA dword when present). Before GFX10 VOP3 and VOP3P could not
take a literal; GFX10 and later allow one literal per instruction in every VALU format. ACO uses only a single literal per
instruction.

On GFX11 and later, 16-bit VALU operations address half registers ("true16"): bit 7 of an 8-bit VGPR field in VOP1/VOP2/VOPC
selects the high half, so only v0-v127 can be used in those short forms. ACO switches to VOP3 (with opsel bits) when a VGPR at or
above v128 is involved.

### 5.2 Instruction formats

Every instruction is one, two or three dwords (plus an optional literal). The top bits of the first dword select the format.
Fields are given as bit positions in the dword; "w0" is the first dword, "w1" the second.

#### 5.2.1 Scalar ALU formats (all generations)

| Format | w0 layout |
|---|---|
| SOP2 | [31:30]=0b10, op [29:23], sdst [22:16], ssrc1 [15:8], ssrc0 [7:0] |
| SOPK | [31:28]=0b1011, op [27:23], sdst [22:16], simm16 [15:0] |
| SOP1 | [31:23]=0b101111101, sdst [22:16], op [15:8], ssrc0 [7:0] |
| SOPC | [31:23]=0b101111110, op [22:16], ssrc1 [15:8], ssrc0 [7:0] |
| SOPP | [31:23]=0b101111111, op [22:16], simm16 [15:0] |

- SOPK instructions that compare against the immediate (s_cmpk_*) put their SGPR operand in the sdst field.
- Branches (SOPP s_branch, s_cbranch_*) take a signed 16-bit offset in dwords, relative to the instruction after the branch:
  target = PC + 4 + simm16 * 4.
- s_waitcnt, s_sendmsg, s_setprio, s_sleep, s_nop and the GFX12 s_wait_* instructions are SOPP; their simm16 meaning is in 5.4.
- s_getreg_b32/s_setreg_b32 are SOPK; s_setreg_imm32_b32 takes its value as a literal.

#### 5.2.2 Scalar memory

| Generation | Encoding |
|---|---|
| GFX6, GFX7 (SMRD, one dword) | [31:27]=0b11000, op [26:22], sdst [21:15], sbase/2 [14:9], imm [8], offset [7:0]. With imm=1, offset is in dwords (8 bits); with imm=0 it is an SGPR number, or 255 with a literal byte offset divided by 4 following (GFX7 only, used for offsets of 1024 bytes and more). |
| GFX8, GFX9 | w0: [31:26]=0b110000, op [25:18], imm [17], glc [16], soe [14] (GFX9: both an SGPR and an immediate offset), sdata [12:6], sbase/2 [5:0]. w1: offset [19:0] (byte offset if imm=1, else an SGPR number), soffset [31:25] when soe=1. |
| GFX10, GFX11 | w0: [31:26]=0b111101, op [25:18], glc [16] (GFX11: [14]), dlc [14] (GFX11: [13]), sdata [12:6], sbase/2 [5:0]. w1: offset [20:0] signed byte offset, soffset [31:25] (NULL for none). |
| GFX12 | w0: [31:26]=0b111101, th [24:23], scope [22:21], nv [20], op [18:13] (6 bits), sdata [12:6], sbase/2 [5:0]. w1: soffset [31:25], scale_offset [24] (GFX12.5 and GFX13), offset [23:0] signed. GFX13 renumbers the opcodes (5.9.2). |

GFX12 SMEM fields (LLVM `SMInstructions.td`, `SMEM_Real_gfx12` and `SMEM_Real_Load_gfx12`): the opcode is 6 bits at [18:13]; the
cache policy is scope at [22:21] and only the two low th bits at [24:23] (bit 25 and bits 19 are not assigned). ACO writes
`scope | th << 2` at bit 21 and the opcode at bit 13, which lands on the same bits because every SMEM opcode is below 64 and SMEM
never uses th bit 2. Bit 20 (nv, non-volatile) and w1 bit 24 (scaled offset) are set only by LLVM, for GFX12.5 and GFX13 (section 5.9). The s_prefetch_*
instructions (GFX12) use only 5 bits of sdata, at [10:6], to hold a prefetch length.

Maximum immediate offsets that ACO accepts: GFX6 0x3ff dwords, GFX7 any 32-bit value (through the literal), GFX8 to GFX11 0xfffff
bytes, GFX12 0x7fffff bytes. sbase must be an even SGPR pair holding a 64-bit address or a 128-bit buffer descriptor
(s_buffer_load_*).

#### 5.2.3 Vector ALU formats

| Format | Layout |
|---|---|
| VOP2 | w0: [31]=0, op [30:25], vdst [24:17], vsrc1 [16:9], src0 [8:0] |
| VOP1 | w0: [31:25]=0b0111111, vdst [24:17], op [16:9], src0 [8:0] |
| VOPC | w0: [31:25]=0b0111110, op [24:17], vsrc1 [16:9], src0 [8:0]. Result goes to VCC (or to EXEC for v_cmpx on GFX10+; on GFX6 to GFX9 v_cmpx writes both VCC and EXEC). |
| VOP3 (GFX6, GFX7) | w0: [31:26]=0b110100, op [25:17], clamp [11], abs [10:8], vdst [7:0] (sdst [14:8] for instructions with a scalar second result). w1: neg [31:29], omod [28:27], src2 [26:18], src1 [17:9], src0 [8:0]. |
| VOP3 (GFX8, GFX9) | w0: [31:26]=0b110100, op [25:16], clamp [15], opsel [14:11] (GFX9), abs [10:8], vdst [7:0]. w1 as above. |
| VOP3 (GFX10+) | w0: [31:26]=0b110101, op [25:16], clamp [15], opsel [14:11], abs [10:8], vdst [7:0]. w1 as above. Unused sources are encoded as inline 0 (128). |
| VOP3P (GFX9) | w0: [31:23]=0b110100111, op [22:16], clamp [15], opsel_hi[2] [14], opsel [13:11], neg_hi [10:8], vdst [7:0]. w1: neg_lo [31:29], opsel_hi[1:0] [28:27], src2, src1, src0. |
| VOP3P (GFX10+) | w0: [31:24]=0b11001100, op [23:16] (8 bits), rest as GFX9 (LLVM `VOP3Pe_gfx10`). ACO writes 0b110011 at [31:26] and a 7-bit opcode at bit 16, which gives the same bits since its opcodes are below 128 (the VINTERP sub-encoding 0b11001101 uses bit 24). |
| VOPD (GFX11+) | w0: [31:26]=0b110010, opX [25:22], opY [21:17], vsrcX1 [16:9], srcX0 [8:0]. w1: vdstX [31:24], vdstY>>1 [23:17], vsrcY1 [16:9], srcY0 [8:0]. |

VOP3 with a scalar second result (v_add_co_u32, v_div_scale, v_cmp in VOP3 form) puts the SGPR destination in w0 [14:8] instead of
abs/opsel.

When an instruction that has a VOP1, VOP2 or VOPC opcode is encoded as VOP3 (to use modifiers, a third source, an SGPR destination
other than VCC, or a VGPR above 127 in true16 mode), the VOP3 opcode is:

| Source format | GFX6, GFX7 | GFX8, GFX9 | GFX10+ |
|---|---|---|---|
| VOPC | op + 0 | op + 0 | op + 0 |
| VOP2 | op + 0x100 | op + 0x100 | op + 0x100 |
| VOP1 | op + 0x180 | op + 0x140 | op + 0x180 |
| VINTRP (32-bit v_interp_p1/p2/mov, GFX8 to GFX10.3) | - | op + 0x270 | op + 0x200 (LLVM); ACO uses op + 0x270 |

The 16-bit interpolation instructions (v_interp_p1ll_f16, v_interp_p1lv_f16, v_interp_p2_f16, v_interp_p2_legacy_f16) have no
VINTRP form: they are VOP3-only with their own opcodes (for example 0x274 on GFX8/9 and 0x342 on GFX10 for v_interp_p1ll_f16; see
GcnShaderIsa.Opcodes.md). The GFX9 value of the offset is confirmed by SQ_V_INTRP_OFFSET (0x270) in Linux vega10_enum.h.

The GFX10 VOP3 forms of the three 32-bit VINTRP instructions disagree between the two compilers. LLVM (`VOP3Instructions.td`,
`VOP3Interp_Real_gfx10`; MC test `gfx10_asm_vop3.s`) gives v_interp_p1_f32, v_interp_p2_f32 and v_interp_mov_f32 the VOP3
opcodes 0x200, 0x201 and 0x202. ACO's assembler (`emit_vop3_instruction`) adds 0x270, the GFX8/9 offset, on every generation.
The VOP3 form is only emitted when a modifier the VINTRP format lacks is needed. This document follows LLVM, whose encodings are
checked by its MC tests; which value the hardware accepts is in the "Needs a hardware test" list (section 19).

VOPD dual issue (GFX11+, wave32 only) combines two independent VALU operations into one instruction (opX from the 16 VOPD X
opcodes, opY from the 32 Y opcodes; some operations exist only as Y). Mesa's scheduler (`compiler/aco_scheduler_ilp.cpp`) and LLVM
(`GCNVOPDUtils.cpp`, `Utils/AMDGPUBaseInfo.cpp` `getVOPDInstInfo`/`hasInvalidOperand`) apply the same rules, with "bank" meaning
the VGPR number modulo 4:

1. vdstX and vdstY must have opposite parity (one even, one odd): the field stores vdstY >> 1 and the hardware supplies the low
   bit as the inverse of vdstX's. The halves must not write the same register.
2. src0 of X and src0 of Y must be in different banks; likewise vsrc1 of X and vsrc1 of Y. The third source (the accumulator of
   v_fmac_f32 and v_dot2acc_f32_f16) must have opposite parity in the two halves. For a 64-bit operand both of its registers
   are checked.
3. GFX11.0 and GFX11.5 only (LLVM feature `VOPDInterlockHazard`, set for gfx1100 to gfx1153 and not for gfx1170): the two src0
   operands, and the two vsrc1 operands, must also have opposite parity, not only different banks; LLVM's feature description
   gives the reason: with distinct VGPRs of equal parity the forwarding from the VOPD destination buffer loses its interlock. Mesa applies the same rule up to GFX11.5.
4. GFX11.7 and GFX12: when both halves are v_mov_b32, the Y source is read through the src2 port and the source checks are
   skipped. GFX12 only: the same VGPR may feed the same port of both halves (it is read once) if both read it at the same size;
   Mesa does not allow this for v_dot2acc.
5. At most one literal for the pair, shared by both halves (both must use the same value); each half may read at most one SGPR or
   one literal, not both, and the pair may read at most two different scalar values (VCC read by v_cndmask counts).
6. No DPP, SDWA, opsel, clamp, omod, abs or neg (GFX12.5 and GFX13 add a three-dword VOPD3 with neg, section 5.9.4).
7. A commutable X or Y operation may swap its sources to satisfy rule 2; both compilers try that.

#### 5.2.4 DPP, SDWA and DPP8 extension dwords

These attach to VOP1/VOP2/VOPC (and VOP3/VOP3P for DPP on GFX11+) by putting a marker in src0 and following the instruction with
one extra dword whose low byte is the real src0.

| Extension | Marker | Extra dword |
|---|---|---|
| DPP16 (GFX8+) | src0 = 250 | row_mask [31:28], bank_mask [27:24], src1_abs [23], src1_neg [22], src0_abs [21], src0_neg [20], bound_ctrl [19], fetch_inactive [18] (GFX11+), dpp_ctrl [16:8], src0 VGPR [7:0] |
| DPP8 (GFX10+) | src0 = 233, or 234 with fetch-inactive | lane_sel [31:8] (eight 3-bit lane selects), src0 VGPR [7:0] |
| SDWA (GFX8 to GFX10.3) | src0 = 249 | src1_sgpr [31], src1_abs [29], src1_neg [28], src1_sext [27], src1_sel [26:24], src0_sgpr [23], src0_abs [21], src0_neg [20], src0_sext [19], src0_sel [18:16], omod [15:14], clamp [13], dst_unused [12:11], dst_sel [10:8], src0 [7:0]. For VOPC: sdst [14:8] with bit 15 set means "write this SGPR instead of VCC". |

SDWA select values: 0-3 byte 0-3, 4 word 0, 5 word 1, 6 dword. dst_unused: 0 pad with zero, 1 sign-extend (ACO sets 1 when the
destination select is a sign-extending one), 2 preserve the unwritten bits.

DPP16 dpp_ctrl values:

| Value | Operation |
|---|---|
| 0x000-0x0FF | quad_perm: lane i of each quad reads lane ((ctrl >> 2i) & 3) |
| 0x101-0x10F | row_shl 1-15 (within a row of 16 lanes) |
| 0x111-0x11F | row_shr 1-15 |
| 0x121-0x12F | row_ror 1-15 |
| 0x130 | wave_shl 1 (GFX8, GFX9) |
| 0x134 | wave_rol 1 (GFX8, GFX9) |
| 0x138 | wave_shr 1 (GFX8, GFX9) |
| 0x13C | wave_ror 1 (GFX8, GFX9) |
| 0x140 | row_mirror |
| 0x141 | row_half_mirror |
| 0x142 | row_bcast 15 (GFX8, GFX9) |
| 0x143 | row_bcast 31 (GFX8, GFX9) |
| 0x150-0x15F | row_share n (GFX10+): every lane reads lane n of its row |
| 0x160-0x16F | row_xmask n (GFX10+): lane reads lane (own ^ n) within its row |

bound_ctrl = 1 makes reads from invalid or disabled lanes return 0. row_mask/bank_mask disable writes to whole rows (16 lanes) or
4-lane banks.

ds_swizzle_b32 (DS format, exchanges data between lanes without touching LDS) takes its pattern in offset0/offset1 as one 16-bit
value. The modes, as LLVM encodes them (`SIDefines.h` namespace Swizzle, `AsmParser/AMDGPUAsmParser.cpp`; ACO builds the first
two):

| offset[15:12] | Mode | Remaining fields |
|---|---|---|
| 0xxx (bit 15 clear) | bit mode over each 32-lane group: lane reads lane ((own & and_mask) \| or_mask) ^ xor_mask | and_mask [4:0], or_mask [9:5], xor_mask [14:10] |
| 1000 (0x8000 \| ...) | quad permute (GFX6+): lane i of each quad reads lane perm[2i+1:2i] | perm [7:0] |
| 1100 (0xC000 \| ...) | rotate within groups (GFX9+ in LLVM; ACO uses it on GFX10+): direction [10] (0 left, 1 right), rotate amount [9:5] | ACO names the low bits `mask` [4:0] and LLVM leaves them 0 |
| 1110 (0xE000 \| ...) | FFT (GFX9+): swizzle value [4:0], any of 0 to 31 | |

LLVM's broadcast, swap and reverse spellings are bit-mode patterns. Mesa's README-ISA.md notes that the rotate and FFT modes first
documented for GFX9 already work on GFX8 (LLVM's assembler rejects them there). Which lanes each FFT value pairs is defined only by
pseudo-code in AMD's GFX9 ISA manual, which was not available (section 19).

#### 5.2.5 Interpolation and LDS-direct formats

| Format | Layout |
|---|---|
| VINTRP (GFX6/7, GFX10/10.3) | w0: [31:26]=0b110010, vdst [25:18], op [17:16], attr [15:10], chan [9:8], vsrc [7:0] |
| VINTRP (GFX8, GFX9) | same fields with [31:26]=0b110101 |
| VINTRP 16-bit (GFX8 to GFX10.3, VOP3 form) | w0: VOP3 prefix (0b110100 on GFX8/9, 0b110101 on GFX10), op [25:16], opsel [14:11] (0x8 selects the high half of the destination), vdst. w1: src2 [26:18], src0 [17:9], high [8], chan [7:6], attr [5:0] |
| VINTERP (GFX11+) | w0: [31:24]=0b11001101, op [22:16], clamp [15], opsel [14:11], wait_exp [10:8], vdst [7:0]. w1: neg [31:29], src2, src1, src0 (9 bits each). |
| LDSDIR (GFX11+) | w0: [31:24]=0b11001110, wait_vsrc [23] (GFX12), op [21:20], wait_vdst [19:16], attr [15:10], chan [9:8], vdst [7:0] |

For v_interp_mov_f32 the vsrc field selects the vertex: 0 = P10, 1 = P20, 2 = P0. M0 holds the primitive's parameter base (the
prim_mask system SGPR) for all VINTRP and LDSDIR instructions.

#### 5.2.6 LDS/GDS

DS: w0 [31:26]=0b110110; op [24:17] and gds [16] on GFX8/9, op [25:18] and gds [17] on others; offset1 [15:8], offset0 [7:0]
(read2/write2 forms use two 8-bit offsets in units of the element size; single forms use the 16 bits as one byte offset).
w1: vdst [31:24], data1 [23:16], data0 [15:8], addr [7:0].

On GFX6 to GFX8, LDS instructions use M0 as an address limit and ACO sets M0 to 0xFFFFFFFF before them. From GFX9 on, M0 needs no
initialisation for LDS: Mesa's README-ISA.md records (confirmed with AMD) that only the `_addtid` variants (ds_read_addtid_b32,
ds_write_addtid_b32) still read M0, despite the Vega manual. GDS instructions also use M0 on every generation that has GDS. On GFX9
a SALU write of M0 needs one wait state before an `_addtid` DS instruction, an LDS-loading buffer/global/scratch instruction or a
VINTRP (section 16).

#### 5.2.7 Buffer formats (MUBUF, MTBUF, VBUFFER)

MUBUF (GFX6 to GFX11), two dwords:

| Field | GFX6/7 | GFX8/9 | GFX10/10.3 | GFX11 |
|---|---|---|---|---|
| prefix | w0 [31:26]=0b111000 | same | same | same |
| op | w0 [24:18] | w0 [24:18] | w0 [24:18] and opcode bit 7 at w0 [25] (LLVM `MUBUF_Real_gfx10`) | w0 [25:18] |
| slc | w1 [22] | w0 [17] | w1 [22] | w0 [12] |
| lds | w0 [16] | w0 [16] | w0 [16] | w0 [16] |
| addr64 | w0 [15] | - | - | - |
| dlc | - | - | w0 [15] | w0 [13] |
| glc | w0 [14] | w0 [14] | w0 [14] | w0 [14] |
| idxen | w0 [13] | w0 [13] | w0 [13] | w1 [23] |
| offen | w0 [12] | w0 [12] | w0 [12] | w1 [22] |
| offset (12 bits) | w0 [11:0] | same | same | same |
| soffset | w1 [31:24] | same | same | same |
| tfe | w1 [23] | w1 [23] | w1 [23] | w1 [21] |
| srsrc/4 | w1 [20:16] | same | same | same |
| vdata | w1 [15:8] | same | same | same |
| vaddr | w1 [7:0] | same | same | same |

MTBUF uses [31:26]=0b111010 and a 7-bit format field at w0 [25:19] (data format and number format combined on GFX10+, separate dfmt
and nfmt subfields before; see the device docs). Its opcode is at w0 [18:16] on GFX6/7, w0 [18:15] on GFX8/9 and GFX11, and on
GFX10 the low 3 bits at w0 [18:16] with bit 3 at w1 [21]. MTBUF has no lds bit, and its other fields do not all sit where MUBUF
puts them:

| Field | GFX6/7 | GFX8/9 | GFX10/10.3 | GFX11 |
|---|---|---|---|---|
| glc | w0 [14] | w0 [14] | w0 [14] | w0 [14] |
| idxen, offen | w0 [13], [12] | same | same | w1 [23], [22] |
| dlc | - | - | w0 [15] | w0 [13] |
| slc | w1 [22] | w1 [22] (not w0 [17] as in MUBUF) | w1 [22] | w0 [12] |
| tfe | w1 [23] | w1 [23] | w1 [23] | w1 [21] |
| addr64 | not used by ACO | - | - | - |

offset, soffset, srsrc, vdata and vaddr are at the MUBUF positions.

GFX12 VBUFFER (three dwords, both untyped and typed):

- w0: [31:26]=0b110001, tfe [22], op [21:14] (8 bits), nv [7] (GFX12.5, GFX13), cache fill size [9:8] (GFX13), soffset [6:0] (NULL = none). Typed (MTBUF) opcodes are
  4 bits encoded as 0b1000xxxx, that is op | 0x80, which is why ACO sets bit 21.
- w1: idxen [31], offen [30], format [29:23] (typed; untyped forms are encoded with format = 1, ACO sets bit 23), th [22:20],
  scope [19:18], rsrc [17:9] (9 bits, the SGPR number itself, not divided by 4), vdata [7:0]. Atomics that return a value always
  have th bit 0 set.
- w2: offset [31:8] (24-bit unsigned), vaddr [7:0].

(LLVM `BUFInstructions.td`, `VBUFFER_Real` and `VBUFFER_MTBUF_Real`; ACO's 5-bit cpol at w1 [22:18] is the same scope and th.)

#### 5.2.8 Image formats (MIMG, VIMAGE, VSAMPLE)

MIMG (GFX6 to GFX11): w0 [31:26]=0b111100.

| Field | GFX6 to GFX9 | GFX10/10.3 | GFX11 |
|---|---|---|---|
| op | w0 [24:18] (and [0] for bit 7 of the opcode) | same | w0 [25:18] |
| slc | w0 [25] | w0 [25] | w0 [12] |
| lwe | w0 [17] | w0 [17] | w1 [22] |
| tfe | w0 [16] | w0 [16] | w1 [21] |
| r128 | w0 [15] (a16 on GFX9) | w0 [15] | w0 [15] |
| da (array) | w0 [14] | - (dim) | - (dim) |
| glc | w0 [13] | w0 [13] | w0 [14] |
| unrm | w0 [12] | w0 [12] | w0 [7] |
| dmask | w0 [11:8] | same | same |
| dlc | - | w0 [7] | w0 [13] |
| dim | - | w0 [5:3] | w0 [4:2] |
| nsa (non-sequential address) | - | w0 [2:1] (number of extra dwords) | w0 [0] |
| a16 | (GFX9: w0 [15]) | w1 [30] | w0 [16] |
| d16 | w1 [31] (GFX8, GFX9; not GFX6/7) | w1 [31] | w0 [17] |
| ssamp/4 | w1 [25:21] | w1 [25:21] | w1 [30:26] |
| srsrc/4 | w1 [20:16] | same | same |
| vdata | w1 [15:8] | same | same |
| vaddr | w1 [7:0] | same | same |

NSA: the remaining address VGPRs follow in extra dwords, one byte per VGPR. Address VGPR limits: GFX10 up to 5 in NSA form (one
extra dword; Mesa caps it there because of a hardware bug, see 16), GFX10.3 up to 13, GFX11 up to 4 (more are packed into the
last one as a contiguous vector), GFX12 up to 4 (vaddr0-3, the fourth may be a contiguous vector). dim values: 0 1D, 1 2D, 2 3D,
3 cube, 4 1D array, 5 2D array, 6 2D MSAA, 7 2D MSAA array.

GFX12 uses two new three-dword formats:

- VSAMPLE (sampling): w0 [31:26]=0b111001, dmask [25:22], op [21:14], unrm [13], a16 [6], d16 [5], r128 [4], tfe [3], dim
  [2:0]. w1: sampler SGPR number [31:23], cpol [22:18], rsrc SGPR number [17:9], lwe [8], vdata [7:0]. w2: vaddr3 [31:24], vaddr2
  [23:16], vaddr1 [15:8], vaddr0 [7:0]. image_msaa_load is a VSAMPLE opcode without a sampler.
- VIMAGE (load, store, atomics, BVH): w0 [31:26]=0b110100, dmask [25:22], op [21:14], a16 [6], d16 [5], r128 [4], dim [2:0].
  w1: vaddr4 [31:24], tfe [23], cpol [22:18], rsrc [17:9], vdata [7:0]. w2 as VSAMPLE.

Unlike the older formats, the GFX12 formats store the full SGPR number of the resource and sampler, not the number divided by 4.

#### 5.2.9 Flat, global and scratch

FLAT, GLOBAL and SCRATCH share an encoding; a segment field selects the address space: 0 flat, 1 scratch, 2 global (GFX9+;
GFX7/GFX8 have only flat).

| Field | GFX7, GFX8 | GFX9 | GFX10/10.3 | GFX11 |
|---|---|---|---|---|
| prefix | w0 [31:26]=0b110111 | same | same | same |
| op | w0 [24:18] | same | same | w0 [24:18] |
| slc | w0 [17] | w0 [17] | w0 [17] | w0 [15] |
| glc | w0 [16] | w0 [16] | w0 [16] | w0 [14] |
| seg | - | w0 [15:14] | w0 [15:14] | w0 [17:16] |
| lds | - | w0 [13] | w0 [13] | - (bit 13 is dlc on GFX11) |
| dlc | - | - | w0 [12] | w0 [13] |
| offset | - | w0 [12:0] (13 bits) | w0 [11:0] (12 bits, signed; FLAT must use 0) | w0 [12:0] (13 bits, signed) |
| vdst | w1 [31:24] | same | same | same |
| nv / sve | - | - | - | w1 [23] (sve: scratch with a VGPR address) |
| saddr | - | w1 [22:16], 0x7F = none | w1 [22:16], NULL = none | same |
| data | w1 [15:8] | same | same | same |
| addr | w1 [7:0] | same | same | same |

Usable immediate offsets in ACO: GFX8 none for flat; GFX9 0 to 4095 (negative offsets are broken with saddr); GFX10 -2048 to 2047
for global/scratch and only 0 for FLAT; GFX11 -4096 to 4095; GFX12 -8 MiB to 8 MiB - 1.

GFX12 (three dwords): w0 [31:26]=0b111011, seg [25:24], op from bit 14, saddr [6:0] (NULL = none). w1: data [30:23], cpol [22:18],
sve [17] (scratch with a VGPR address), vdst [7:0]. w2: offset [31:8] (24 bits signed), addr [7:0].

#### 5.2.10 Export

EXP: w0 prefix 0b110001 at [31:26] on GFX8/9 and 0b111110 on the other generations; vm [12] (GFX6 to GFX10.3: the exec mask is
valid, required on the last export of a pixel shader), done [11], compr [10] (GFX6 to GFX10.3: two 16-bit pairs packed per VGPR),
row_en [13] (GFX11+), target [9:4], en [3:0] (channel mask). w1: vsrc3 [31:24], vsrc2 [23:16], vsrc1 [15:8], vsrc0 [7:0].

| Target | Meaning |
|---|---|
| 0-7 | MRT 0-7 (colour) |
| 8 | MRTZ (depth, stencil, sample mask, alpha-to-coverage alpha) |
| 9 | NULL (GFX6 to GFX10.3; see 11.5 for when a pixel shader needs it) |
| 12-16 | POS 0-4 (position and the misc/clip-distance vectors) |
| 20 | PRIM (NGG primitive connectivity, GFX10+) |
| 21, 22 | dual-source blend outputs (GFX11+) |
| 32-63 | PARAM 0-31 (vertex attributes; not used on GFX11+, where attributes go through memory) |

### 5.3 Inline constants and modifiers

- Integer inline constants (5.1) are sign- or zero-extended to the operand size. Float inline constants are in the operand's
  float format; for 16-bit operands the 16-bit encodings are used (0x3800 for 0.5 and so on).
- Packed 16-bit math (VOP3P, GFX9+): an inline constant supplies one 32-bit value, and opsel/opsel_hi then pick the half that
  each lane half reads. Integer constants are sign-extended to 32 bits (so -1 is 0xFFFFFFFF and both halves see -1, while 5 is
  0x00000005 and the high half sees 0 unless opsel_hi selects the low half). Float constants of f16 instructions are the f16
  value in [15:0] with 0 in [31:16]; 16-bit integer instructions given a float constant see its f32 bit pattern; bf16
  instructions use the bf16 values (0.5 = 0x3F00, 1/(2*pi) = 0x3E22). To apply a constant to both halves, the instruction must
  set opsel_hi so that the high half also reads bits [15:0]. The exception is the VOP2 v_pk_fmac_f16 on GFX11 and later, which
  has no opsel and receives the f16 constant in both halves. (LLVM `Utils/AMDGPUBaseInfo.cpp` `getInlineEncodingV216` and
  `isInlinableLiteralV2*`; Mesa `aco_ir.h` and `aco_optimizer.cpp` build packed constants the same way. An earlier version of
  this document said GFX9/10 duplicate the constant into both halves; neither compiler does that.)
- 1/(2*pi) is only an inline constant from GFX8 on.
- abs and neg act on float operands only. omod multiplies the result by 2 (1), 4 (2) or 0.5 (3); omod and clamp are ignored by
  integer operations except where an instruction defines clamp as saturation.
- opsel selects the high 16 bits of each 32-bit source (bits 0-2) and of the destination (bit 3) for 16-bit operations on GFX9+.

### 5.4 Wait and scheduling instructions

s_waitcnt simm16 packing (wait until the counter is at most the given value; the maximum value means "do not wait on this
counter"):

| Generation | vmcnt | expcnt | lgkmcnt | Unused bits that must be set |
|---|---|---|---|---|
| GFX6 to GFX8 | [3:0] | [6:4] | [11:8] | 0xC000 and 0x3000 (so the GFX9/10 extensions read as "no wait") |
| GFX9 | [3:0] and [15:14] (6 bits) | [6:4] | [11:8] | 0x3000 |
| GFX10/10.3 | [3:0] and [15:14] | [6:4] | [13:8] (6 bits) | - |
| GFX11/11.5 | [15:10] (6 bits) | [2:0] | [9:4] (6 bits) | - |

Maximums: vmcnt 15 (GFX6-8) or 63, expcnt 7, lgkmcnt 15 (GFX6-9) or 63. GFX10 and GFX11 add s_waitcnt_vscnt (SOPK: SGPR operand,
normally NULL, plus an immediate count up to 63) and the separate SOPK forms s_waitcnt_vmcnt/expcnt/lgkmcnt.

GFX12 replaces s_waitcnt with one SOPP instruction per counter (s_wait_loadcnt, s_wait_storecnt, s_wait_samplecnt,
s_wait_bvhcnt, s_wait_expcnt, s_wait_dscnt, s_wait_kmcnt) and the combined s_wait_loadcnt_dscnt and s_wait_storecnt_dscnt, whose
immediate is `(first << 8) | dscnt` with 0x3F meaning "no wait". Maximums: loadcnt/storecnt/samplecnt/dscnt 63, bvhcnt 7, expcnt 7,
kmcnt 31. GFX12.5 and GFX13 change the set of counters (xcnt, asynccnt, tensorcnt; no expcnt, samplecnt or bvhcnt on
GFX12.5): section 5.9.8.

s_waitcnt_depctr (GFX10+, SOPP) waits for internal dependency counters that are not tied to memory. ACO's immediate layout:

| Bits | Field | Meaning (as ACO uses it) |
|---|---|---|
| 15:12 | va_vdst | outstanding VALU writes of VGPRs |
| 11:9 | va_sdst | outstanding VALU writes of SGPRs |
| 8 | va_ssrc | outstanding VALU reads of SGPRs |
| 7 | hold_cnt | |
| 6:5 | (always 1 in ACO's encodings) | |
| 4:2 | vm_vsrc | outstanding VMEM reads of VGPRs |
| 1 | va_vcc | outstanding VALU writes of VCC |
| 0 | sa_sdst | outstanding SALU writes of SGPRs |

A field value of 0 waits for the counter to drain; all ones means no wait (0xFFFF is a no-op). Common values: 0xFFE3 (vm_vsrc = 0),
0xFFFE (sa_sdst = 0), 0x0FFF (va_vdst = 0), 0xFFFD (va_vcc = 0), 0xF1FF (va_sdst = 0).

s_delay_alu (GFX11+, SOPP) tells the hardware how far back the dependency of the next VALU instructions lies, so it can stall
exactly as long as needed: id0 [3:0], skip [6:4], id1 [10:7]. id values: 0 no dependency, 1-4 the result of the 1st-4th previous
VALU instruction, 5-7 the 1st-3rd previous transcendental instruction, 8 FMA accumulation cycle, 9-11 wait 1-3 SALU cycles
(SALU_CYCLE_1 to 3; not "the Nth previous SALU instruction"). skip says how many instructions after the first one the second id
applies to.

s_nop n inserts n + 1 wait states (the hazard tables in section 16 count wait states).

### 5.5 Messages (s_sendmsg, s_sendmsg_rtn)

The low bits of the s_sendmsg immediate select the message; M0 carries data for some messages.

| ID | Message | Generations |
|---|---|---|
| 0 | none (reserved) | all |
| 1 | INTERRUPT: raise an SQ interrupt to the kernel with M0 as data (Linux vega10_enum.h SQ_MSG_INTERRUPT; ACO never sends it) | all (ID checked for GFX9; amdkfd decodes the resulting interrupt on GFX9 to GFX12) |
| 2 | GS (legacy geometry shader: emit/cut); HS_TESSFACTOR on GFX11+ | GS: GFX6 to GFX10.3 |
| 3 | GS_DONE; DEALLOC_VGPRS on GFX11+ | |
| 4 | SAVE_WAVE | GFX8 to GFX10.3 |
| 5 | STALL_WAVE_GEN | GFX9 to GFX11.x (LLVM; removed on GFX12) |
| 6 | HALT_WAVES | GFX9 to GFX11.x (LLVM; removed on GFX12) |
| 7 | ORDERED_PS_DONE | GFX9 to GFX10.3 (LLVM) |
| 8 | EARLY_PRIM_DEALLOC | GFX9 to GFX10.3 |
| 9 | GS_ALLOC_REQ (NGG: reserve output space) | GFX9+ |
| 10 | GET_DOORBELL | GFX9 to GFX10.3 |
| 11 | GET_DDID | GFX10, GFX10.3 |
| 15 | SYSMSG (system messages; Linux vega10_enum.h SQ_MSG_SYSMSG, not used by ACO) | all (LLVM) |

The message ID field is bits [3:0] before GFX11 and [7:0] from GFX11 on (LLVM `SIDefines.h` SendMsg). SYSMSG carries an
operation in bits [6:4] (LLVM): 1 ECC_ERR_INTERRUPT, 2 REG_RD, 3 HOST_TRAP_ACK (GFX6 to GFX8 only), 4 TTRACE_PC.

For GS messages the operation is in bits [5:4] (0 nop, 1 cut, 2 emit, 3 emit-cut) and the vertex stream in bits [9:8]; M0 holds the
GS wave ID. GS_ALLOC_REQ takes M0 = vertex count [10:0] | primitive count << 12 ([22:12]). DEALLOC_VGPRS releases the wave's VGPRs
early when it only has to wait for outstanding stores.

s_sendmsg_rtn_b32/b64 (GFX11+, SOP1) returns a value into an SGPR. ACO numbers the messages 0 doorbell, 1 DDID, 2 TMA, 3 REALTIME
(a 64-bit constant-rate clock), 4 SAVE_WAVE, 5 TBA; in the instruction's immediate they are 128 plus that number (LLVM
`ID_RTN_*`: 128 to 133), and LLVM adds 134 TBA_TO_PC (GFX11+), 135 SE_AID_ID (GFX12+), 136 GET_CLUSTER_BARRIER_STATE and 152 SAVE_WAVE_HAS_TDM
(GFX12.5+).

s_wait_event (GFX11+, SOPP): bit 0 DONT_WAIT_EXPORT_READY on GFX11, bit 1 EXPORT_READY on GFX12 (LLVM `SIDefines.h` WaitEvent;
the two generations have opposite senses, which is why ACO sets a different bit per generation).

### 5.6 Hardware registers (s_getreg_b32 / s_setreg_b32)

The SOPK immediate is `(size - 1) << 11 | offset << 6 | id`, so one instruction reads or writes a bit field of a hardware register.

| ID | Register | Generations / notes |
|---|---|---|
| 1 | MODE | rounding, denormals, IEEE/DX10 clamp, exception enables |
| 2 | STATUS | SCC, EXEC/VCC zero flags, priority, trap/halt state; GFX12 moves most fields to STATE_PRIV |
| 3 | TRAPSTS | exception status (GFX6 to GFX11.5) |
| 4 | HW_ID (wave, SIMD, CU, SH, SE, queue IDs) on GFX6 to GFX9; HW_ID_LEGACY on GFX10.1 and GFX10.3; nothing defined on GFX11; STATE_PRIV on GFX12 | see below |
| 5 | GPR_ALLOC | VGPR base/size, SGPR base/size |
| 6 | LDS_ALLOC | LDS base and size |
| 7 | IB_STS | outstanding counters |
| 8-14 | PC_LO, PC_HI, INST_DW0, INST_DW1, IB_DBG0, IB_DBG1, FLUSH_IB | GFX9 (Linux vega10_enum.h; debugger use, not ACO) |
| 10, 11, 12 | PERF_SNAPSHOT_DATA, PERF_SNAPSHOT_PC_LO, PERF_SNAPSHOT_PC_HI | GFX12 (LLVM) |
| 15 | SH_MEM_BASES (read the flat aperture bases) | GFX9 to GFX11.x (vega10_enum.h; LLVM); PERF_SNAPSHOT_DATA1 on GFX12 |
| 16, 17 | TBA_LO, TBA_HI | GFX9, GFX10 (vega10_enum.h; LLVM); 16 is PERF_SNAPSHOT_DATA2 and 17 EXCP_FLAG_PRIV on GFX12 |
| 18, 19 | TMA_LO, TMA_HI (GFX9, GFX10; ACO reads 18 as "TMA") | PERF_SNAPSHOT_PC_LO/HI on GFX11 (LLVM); 18 is EXCP_FLAG_USER and 19 TRAP_CTRL on GFX12 |
| 20, 21 | FLAT_SCRATCH_LO/HI | GFX10, GFX11 (the scratch base for flat/scratch instructions); named SCRATCH_BASE_LO/HI on GFX12 (LLVM). On GFX9.4 (MI300) 20 is XCC_ID and 21-24 SQ_PERF_SNAPSHOT_DATA, DATA1, PC_LO, PC_HI (LLVM) |
| 22 | XNACK_MASK | GFX10.1 only (LLVM) |
| 23 | HW_ID1: wave [4:0], SIMD [9:8], WGP [13:10], SA [16], SE [19:18] (Linux gc_10_1_0_sh_mask.h) | GFX10+ |
| 24 | HW_ID2: queue, pipe, ME (ME_ID at offset 8 per LLVM), state, workgroup and VM IDs | GFX10+ |
| 25 | POPS_PACKER: bit 0 POPS enabled, bits 2:1 packer ID | ACO writes it on GFX10/10.3 (the GFX11 headers still define it); GFX9 has the packer in MODE bits 24/25 instead |
| 26 | SCHED_MODE | GFX12 (LLVM); the GFX11 headers also define it (index 0x11a) |
| 28 | IB_STS2 | GFX11 headers (index 0x11c); LLVM accepts it from GFX12.5 on |
| 27 | PERF_SNAPSHOT_DATA | GFX11 (LLVM) |
| 29 | SHADER_CYCLES (ACO reads 20 bits on GFX10.3/GFX11, all 32 bits as the low word on GFX12) | GFX10.3+ |
| 30 | SHADER_CYCLES_HI (high word of the 64-bit cycle counter) | ACO uses it on GFX12: reads HI, LO, HI and uses LO = 0 when the two HI reads differ |
| 31, 32 | DVGPR_ALLOC_LO/HI (dynamic VGPR allocation) | GFX12 (LLVM) |
| 33, 34 | XNACK_STATE_PRIV, XNACK_MASK | GFX12.5+ (LLVM; section 5.9.7) |

On GFX12.5 MODE also holds the VGPR MSBs [19:12], REPLAY_MODE [25] and FLAT_SCRATCH_IS_NV [26] (section 5.9.5).

Register 4 on GFX10 and GFX11: ACO's trap handler reads id 4 as "HW_ID" on every generation before GFX12, and LLVM's assembler
names id 4 HW_ID only before GFX10 (on GFX10 its name HW_REG_HW_ID means 23). The Linux register headers define index 4 as
SQ_WAVE_HW_ID_LEGACY (the GFX9 field layout: wave [3:0] with its fifth bit at [15], SIMD [5:4], pipe [7:6], CU [11:8], SH [12], SE [14:13],
TG [19:16], VM [23:20], queue [26:24], state [29:27], ME [31:30]) on GFX10.1 and GFX10.3 (`gc_10_1_0` and `gc_10_3_0` headers,
index 0x104); the GFX11 headers define no register at index 4, and GFX12 puts STATE_PRIV there. What a read of id 4 returns on
GFX11 is in the "Needs a hardware test" list.

MODE fields (GFX6 to GFX11.x layout):

| Bits | Field | Values |
|---|---|---|
| 1:0 | round mode for f32 | 0 nearest even, 1 +inf, 2 -inf, 3 toward zero |
| 3:2 | round mode for f16/f64 | same |
| 5:4 | denormal mode for f32 | 0 flush inputs and outputs, 1 keep inputs (flush outputs), 2 keep outputs (flush inputs), 3 keep both |
| 7:6 | denormal mode for f16/f64 | same |
| 8 | DX10_CLAMP | NaN clamps to 0 |
| 9 | IEEE | IEEE-754 NaN handling for min/max |
| 10 | LOD_CLAMP | (LLVM) |
| 11 | DEBUG | debug mode (LLVM) |
| 12-18 | EXCP_EN | trap on: 12 invalid, 13 input denormal, 14 divide by zero, 15 overflow, 16 underflow, 17 inexact, 18 integer divide by zero (LLVM) |
| 23 | FP16_OVFL | f16 overflow clamps to max finite instead of infinity (GFX9+) |
| 24, 25 | POPS packer (GFX9) | |
| 27 | GPR_IDX_EN | s_set_gpr_idx mode active (GFX8/9; LLVM) |
| 28 | VSKIP | skip vector instructions (debugging aid) |
| 31:29 | CSP | call-stack pointer of s_cbranch_fork/join (LLVM) |

The same 8-bit round/denorm value is the FLOAT_MODE field of SPI_SHADER_PGM_RSRC1_* (bits 19:12), which sets MODE at wave launch.
From GFX10 on the shader changes it with s_round_mode (immediate = the 4 rounding bits) and s_denorm_mode (the 4 denormal bits)
instead of s_setreg. The register database lists the full SQ_WAVE_* layouts per generation in
GcnShaderIsa.ShaderRegisters.md.

GPR_ALLOC: VGPR_SIZE at offset 8 width 6 (GFX6 to GFX9), offset 8 width 8 on GFX10/10.3, offset 12 width 8 on GFX11 and GFX12;
SGPR_SIZE at offset 24 width 3 on GFX8/GFX9 (ACO's trap handler and the Linux CWSR handlers agree). LDS_ALLOC: LDS_SIZE at offset
12, width 9; on GFX10 VGPR_SHARED_SIZE at offset 24, width 4. ACO's trap handler and the CWSR handler read these to know how many
registers and how much LDS to save.

### 5.7 Cache-policy bits

Before GFX12 memory instructions carry individual bits whose meaning changed per generation. As Mesa uses them:

| Generation | glc | slc | dlc |
|---|---|---|---|
| GFX6 to GFX9 | loads: device scope (coherent) instead of CU scope; stores: device scope (GFX6; GFX7+ stores are device scope anyway); atomics: return the old value. SMEM glc (device scope) exists only on GFX8+ | non-temporal in L2 (stream) | - |
| GFX10, GFX10.3 | loads: shader-array scope alone, device scope with dlc; stores: device scope; atomics: return the old value | non-temporal (L0/L1 hit-evict, L2 stream); with dlc, L2 coherent bypass | loads: bypass L1 (GL1); stores: L2 non-coherent bypass |
| GFX11, GFX11.5 | loads only: device scope (stores and atomics are always device scope); atomics: return the old value | non-temporal in L1 and L2 (not available for SMEM) | non-temporal in the MALL (no allocate) |

Mesa's choice for a coherent load is glc (GFX6 to GFX9), glc + dlc (GFX10) or glc (GFX11); for a non-temporal access it adds slc
(and dlc on GFX11). The "return pre-op value" meaning of glc on atomics holds on all generations before GFX12 (bit 0 of th on
GFX12).

GFX12 replaces them with one cpol field: scope [1:0] (0 CU, 1 shader engine, 2 device, 3 system) and temporal hint th [4:2]. For
loads th is 0 regular, 1 non-temporal, 2 high-temporal, 3 last-use, 4-6 combinations of those for the near and far caches; for
stores 0 regular, 1 non-temporal, 2 high-temporal, 3 high-temporal and keep the line dirty, 4-7 combinations; for atomics bit 0
means "return the old value", bit 1 non-temporal and bit 2 "cascade".

The full th table (LLVM `SIDefines.h` CPol; for the combined values the first policy applies to the CU and shader-engine caches,
the second to the MALL):

| th | Loads | Stores | Atomics (bit field) |
|---|---|---|---|
| 0 | RT: regular | RT: regular | bit 0: return the old value |
| 1 | NT: non-temporal | NT: non-temporal | bit 1: non-temporal |
| 2 | HT: high-temporal | HT: high-temporal | bit 2: cascade (LLVM gives only the name, contrasted with a regular atomic) |
| 3 | LU: last use | WB: regular in CU/SE, high-temporal with write-back in the MALL | |
| 4 | NT_RT: non-temporal CU/SE, regular MALL | NT_RT | |
| 5 | RT_NT: regular CU/SE, non-temporal MALL | RT_NT | |
| 6 | NT_HT: non-temporal CU/SE, high-temporal MALL | NT_HT | |
| 7 | reserved for loads | NT_WB: non-temporal CU/SE, high-temporal with write-back in the MALL | |

th = 3 together with scope 3 (system) means bypass (LLVM `TH_BYPASS`). The cpol operand in LLVM also has nv (non-volatile, bit
5 of its internal value; GFX12.5 and GFX13) and a cache fill size (bits 7-8; GFX13 only); neither exists on GFX12.0. See section
5.9.2 for both and for the GFX12.5 prefetch th values.
On GFX6, 8- and 16-bit stores need glc set (a hardware quirk Mesa works around).

### 5.8 CDNA matrix instructions and accumulation registers (MI100 to MI350)

Mesa has no compiler for the compute-only CDNA cores, so this section comes from LLVM (`VOPInstructions.td` `VOP3Pe_MAI` and
`VOP3PXe`, `VOP3PInstructions.td`, `GCNHazardRecognizer.cpp`, `docs/AMDGPUUsage.md`, `docs/AMDGPUModifierSyntax.md`). The
cores keep the GFX9 encodings of section 5.2 and add:

- **Accumulation VGPRs (AGPRs, a0-a255)**, written by matrix instructions and moved with v_accvgpr_read_b32 (AGPR to VGPR) and
  v_accvgpr_write_b32 (VGPR or inline constant to AGPR). On gfx908 (MI100) they are a separate file of 256 per lane besides the
  256 VGPRs, and only those two instructions and the matrix instructions reach them. From gfx90a (MI200) on VGPRs and AGPRs share
  one unified file of 512 per lane: COMPUTE_PGM_RSRC3 ACCUM_OFFSET [5:0] gives the first AGPR in units of 4 (value + 1) * 4, the
  VGPR count in RSRC1 covers both (granule 8: `align(arch_vgprs, 4) + acc_vgprs`), and memory instructions can load and store
  AGPRs directly through an acc bit: MUBUF/MTBUF/FLAT/GLOBAL/SCRATCH w1 [23] (MUBUF tfe and FLAT nv on the other GFX9 chips), DS
  w0 [25].
- **The VOP3P-MAI encoding**, two dwords: w0 [31:23] = 0b110100111 (the VOP3P prefix), op [22:16] (7 bits), acc_cd [15] (the
  destination and src2 are AGPRs), abid [14:11], cbsz [10:8], vdst [7:0]; w1 blgp [31:29], acc(src1) [28], acc(src0) [27], src2
  [26:18], src1 [17:9], src0 [8:0]. cbsz (0-7) is the A broadcast size, abid (0-15) the A broadcast source and blgp (0-7) the B lane
  group pattern (ranges from LLVM). Their effect, from AMD's "AMD matrix cores" lab notes (GPUOpen / ROCm blog; not in
  LLVM, Mesa or Linux): for instructions whose A operand holds several blocks, the blocks form groups of 2^cbsz and every
  block of a group receives the A values of the group's block number abid (cbsz = 2, abid = 1: block 1 feeds blocks 0-3,
  block 5 feeds 4-7, ...); cbsz = 0 means no broadcast. blgp moves the B operand between lanes of the wave64 before the
  multiply: 0 none; 1 lanes 32-63 take the data of lanes 0-31; 2 lanes 0-31 take the data of lanes 32-63; 3 every lane L
  takes the data of lane (L + 16) mod 64; 4, 5, 6, 7 all four 16-lane groups take the data of group 0, 1, 2 or 3
  respectively. For the gfx950 f8f6f4 instructions cbsz and blgp instead select the A and B number
  formats (GcnShaderIsa.CdnaMatrix.md).
- **SMFMAC** (sparse matrix multiply, gfx942+): the same encoding, with src2 holding the VGPR of the sparsity index and the
  accumulator being the destination itself.
- **gfx950 scaled MFMA** (VOP3PX, four dwords): a v_mfma_ld_scale_b32 dword pair (VOP3P opcode 0x2c, w0 [31:16] = 0xD3AC, scale
  sources at w1 [8:0] and [17:9], their opsel at w0 [12:11] and opsel_hi at w1 [28:27]) followed by the MFMA pair with abid = 1.
- **Packed f32 VALU** (gfx90a+, VOP3P): v_pk_fma_f32 0x30, v_pk_mul_f32 0x31, v_pk_add_f32 0x32, v_pk_mov_b32 0x33.

The opcode list with the targets of each instruction and the scheduling variant LLVM assigns it is in
[GcnShaderIsa.CdnaMatrix.md](GcnShaderIsa.CdnaMatrix.md) (87 rows). A matrix instruction that writes registers another
instruction reads needs independent instructions or s_nop in between; the hardware does not interlock. Wait states LLVM inserts
(`GCNHazardRecognizer.cpp`; "N" is the pass count from the companion's variant column):

| Writer | Reader | gfx908 | gfx90a | gfx942 / gfx950 |
|---|---|---|---|---|
| VALU writes EXEC | MFMA or v_accvgpr_write | 4 | 4 | 4 |
| VALU writes a VGPR | MFMA reads it | 2 | 2 | 2 |
| MFMA (4x4 / 16x16 / 32x32) | v_accvgpr_read of its result | 4 / 10 / 18 | - | - |
| MFMA (4x4 / 16x16 / 32x32) | v_accvgpr_write overwriting its result | 1 / 7 / 15 | - | - |
| v_accvgpr_write | MFMA srcC / srcA,B / v_accvgpr_read | 1 / 3 / 3 | - | - |
| MFMA reads srcC (4x4 / 16x16 / 32x32) | v_accvgpr_write to that srcC | 0 / 5 / 13 | - | - |
| non-DGEMM MFMA (4x4 / 16x16 / 32x32) | MFMA or SMFMAC srcC overlapping its result | - | 2 / 8 / 16 | XDL writer: N + 1 (gfx950: N + 2); non-XDL writer: N |
| same | DGEMM srcC overlapping its result | - | 3 / 9 / 17 | XDL writer: N + 1 (gfx950: N + 2 unless N = 2) |
| same | srcA or srcB overlapping its result | - | 5 / 11 / 19 | XDL writer: N + 3 (gfx950: N + 4 unless N = 2); non-XDL writer: N + 2 |
| same | VALU, VMEM, LDS or export reading its result | - | 5 / 11 / 19 | XDL writer: N + 3 (gfx950: N + 4 unless N = 2); non-XDL writer: N + 2 |
| DGEMM 16x16x4 f64 | MFMA srcC / srcA,B | - | 9 / 11 | gfx942 9 / 11, gfx950 17 / 19 |
| DGEMM 4x4x4 f64 | MFMA srcC / srcA,B | - | 4 / 6 | 4 / 6 |
| DGEMM 4x4 / 16x16 | VMEM, LDS or export reading its result | - | 9 / 18 | 9 / 18 |
| DGEMM 4x4 / 16x16 | VALU reading its result | - | 6 / 11 | 6 / 11 (gfx950 16x16: 19) |
| any DGEMM | v_fma_f64 / v_fmac_f64 | - | 2 | 2 |
| non-DGEMM MFMA (4x4 / 16x16 / 32x32) | VALU or memory instruction writing a VGPR the MFMA writes (WAW) | - | 5 / 11 / 19 | XDL writer: N + 3 (gfx950: N + 4 unless N = 2); non-XDL writer: N + 2 |
| DGEMM 4x4 / 16x16 | VALU or memory instruction writing a VGPR it writes (WAW) | - | 6 / 11 | 6 / 11 |
| non-DGEMM MFMA reading srcC (4x4 / 16x16 / 32x32) | VALU or memory instruction overwriting that srcC (WAR) | - | 1 / 7 / 15 | XDL reader only: 2 passes 1, 4 passes 3, 8 passes 7, 16 passes 15 |

"XDL" and "non-XDL" follow LLVM's split of the matrix instructions (the companion's variant column); LLVM's own name for the
non-XDL single-precision ones is SMFMA, not to be confused with SMFMAC.

gfx90a also has a hardware bug: with a DGEMM between a VALU write and a VMEM read of the same VGPR, the SQ does not insert the two
wait states it should, so LLVM adds them (`DMFMABetweenVALUWriteVMEMRead`).

### 5.9 GFX12.5 (gfx1250) and GFX13 (gfx1310) encodings

Everything in this section is from LLVM (the files listed in section 2), checked against its assembler tests, because Mesa's ACO
does not yet emit code for either level. The opcode of every instruction is in
[GcnShaderIsa.Gfx125Gfx13.md](GcnShaderIsa.Gfx125Gfx13.md), beside GFX12, with LLVM's feature matrix for the three. Both levels
start from the GFX12 encoding of section 5.2: the same format prefixes, the same operand numbers of section 5.1 and the same
GFX12 cpol (scope and th) of section 5.7. In LLVM, GFX13 includes the GFX12.5 instruction feature (`FeatureGFX1250Insts`), so
an instruction gated on "GFX12.5 or later" is also on GFX13 unless a narrower feature removes it.

#### 5.9.1 What each level has and lacks

| Area | GFX12 | GFX12.5 (gfx1250) | GFX13 (gfx1310) |
|---|---|---|---|
| Wave size | 32 or 64 | 32 only | 32 or 64 |
| WGP mode / CU mode | both | CU mode only: LLVM gives it no `SupportsWGP` and sets `CuMode`, although LLVM's memory model still calls the unit a WGP with one WGP cache | both |
| Architectural VGPRs per wave (LLVM) | 256 | 1024 in wave32 (512 in wave64 by the same rule), reached through the VGPR MSBs (5.9.5) | 256 |
| VGPR granule in wave32, allocation / RSRC1 encoding (LLVM) | 24 / 8 (1536-VGPR file) | 16 / 16 | 16 / 8 |
| LDS per workgroup (LLVM) | 64 KiB | 320 KiB, 64 banks | 192 KiB, 32 banks |
| LDS size unit in the kernel descriptor | 128 dwords (512 bytes) | 512 dwords (2 KiB) | 256 dwords (1 KiB) |
| Graphics: exports, image and sampler instructions, typed buffers (MTBUF), formatted buffer loads, NSA image addresses | yes | none of them (compute only) | yes |
| Ray tracing (image_bvh*, dual and BVH8 intersect) | yes | no | no |
| LDS parameter loads (ds_param_load, ds_direct_load) and VINTERP | yes | no | yes |
| WMMA / SWMMAC | GFX12 set | a new set (larger shapes, f4/f6/f8, scaled WMMA in a four-dword VOP3PX2 form) | none: the assembler rejects every WMMA tested |
| 64-bit literals (5.9.6) | no | yes | yes |
| VOPD3 (5.9.4) | no | yes | yes |
| Indexed resources (5.9.3) | no | no | yes |
| Cache fill size (5.9.2) | no | no | yes |
| scale_offset, nv in SMEM/VMEM | no | yes | yes |
| XNACK (retry on page fault) | no | yes | no |
| Buffer descriptor | 48-bit base, 32-bit NumRecords | 57-bit base, 45-bit NumRecords (4 dwords) | 45-bit NumRecords; a fifth dword holds the format (5.9.3) |
| Workgroup clusters | no | yes | yes |
| Tensor data mover (TDM), async LDS loads and stores | no | TDM, async loads and stores | async loads to LDS only (`AsyncLoadToLDSInsts`); the assembler still encodes s_wait_asynccnt and s_wait_tensorcnt |

Sources for the rows: `GCNFeatures.td` (the feature matrix in the companion), `Utils/AMDGPUBaseInfo.cpp` (VGPR counts and granules),
`docs/AMDGPUUsage.md` (LDS unit, buffer resource sizes, processor table), all LLVM; Mesa `aco_select_nir_intrinsics.cpp` and
`aco_select_vs_prolog.cpp` for the five-dword GFX13 buffer descriptor.

Buffer descriptor layout with the 45-bit NumRecords, as a 128-bit value (bit 0 = dword 0 bit 0):

| Bits | GFX12.5 (LLVM `SIISelLowering.cpp`, buffer resource construction) | GFX13 (Mesa `registers/gfx13-rsrc.json`) |
|---|---|---|
| [47:0] | base address | base address (BASE_ADDRESS, BASE_ADDRESS_HI) |
| [56:48] | base address bits 56:48 (57-bit base) | not named by Mesa |
| [63:57] | NumRecords [6:0] | NUM_RECORDS_1 |
| [95:64] | NumRecords [38:7] | NUM_RECORDS_2 |
| [101:96] | NumRecords [44:39] | NUM_RECORDS_3 |
| [107:102] | zero | WRITE_COMPRESS_ENABLE [102], COMPRESSION_EN [103], COMPRESSION_ACCESS_MODE [105:104] |
| [123:108] | the 16-bit stride field (stride and its scale) | STRIDE [121:108], STRIDE_SCALE [123:122] |
| [127:124] | the low four bits of the flags word passed to `llvm.amdgcn.make.buffer.rsrc` | SWIZZLE_ENABLE [124], OOB_SELECT [125], TYPE [127:126] (must be 0) |
| dword 4 | - | format word (5.9.3) |

LLVM does not name the four GFX12.5 flag bits; that they are the same SWIZZLE_ENABLE, OOB_SELECT and TYPE as on GFX13 is an
inference from the matching positions (unverified).

#### 5.9.2 Format layout changes

Bit positions are given as dword w0, w1, w2 [high:low]. Only the differences from the GFX12 layouts of section 5.2 are listed.

| Format | GFX12.5 | GFX13 |
|---|---|---|
| SMEM | as GFX12, with nv at w0 [20] and scale_offset at w1 [24] in use | as GFX12.5, but most opcodes are renumbered (s_load_b32 to s_load_b512 keep 0x00-0x04, s_load_b96 moves to 0x0e; s_buffer_load_b32 0x08 to b512 0x0c and b96 0x0d; the signed and unsigned 8/16-bit loads 0x30-0x37; s_dcache_inv 0x20; prefetches 0x22, 0x23, 0x2c-0x2e; s_atc_probe 0x26, s_atc_probe_buffer 0x27) |
| VFLAT (flat, global, scratch) | as GFX12 (w0: 0b111011 in [31:26], seg [25:24], op [21:14], saddr [6:0]; w1: data [30:23], th [22:20], scope [19:18], sve [17], vdst [7:0]; w2: offset [31:8] signed, addr [7:0]), plus nv at w0 [7] and scale_offset at w1 [16] | as GFX12.5, plus cache fill size at w0 [9:8] |
| VBUFFER | as GFX12; nv at w0 [7]; typed forms are absent | adds cache fill size at w0 [9:8]; the resource field may be an index (5.9.3) |
| VIMAGE / VSAMPLE | absent | as GFX12, plus cache fill size at w0 [9:8]; the rsrc field (w1 [17:9]) may be an index (5.9.3) |
| DS | as GFX12 (offset0 [7:0], offset1 [15:8], gds [17], op [25:18], prefix 0b110110 (0x36) in [31:26]) | same |
| LDSDIR | absent | as GFX12 (prefix 0xce in [31:24], waitvsrc [23], op [21:20], waitvdst [19:16], attr [15:10], chan [9:8], vdst [7:0]) |
| VINTERP | absent | as GFX12 (5-bit op at [20:16]) |
| EXP | absent | as GFX12 |
| VOP1/VOP2/VOPC/VOP3, SOP* | as GFX12; promotion VOP1 + 0x180, VOP2 + 0x100, VOPC + 0 | same rules; many opcodes renumbered |
| VOPD | two-dword VOPD as GFX12; adds VOPD3 | same |
| VOP3P | as GFX12 (8-bit op [23:16] under the 0xcc prefix); the new WMMA opcodes use the upper half, 0x80-0x88; adds the four-dword VOP3PX2 (below) | as GFX12, without WMMA |

VOP3PX2 (GFX12.5 only, LLVM `VOP3PInstructions.td` `VOP3PX2e`) is a scaled WMMA written as one four-dword instruction: dwords
0-1 are a VOP3P `v_wmma_ld_scale_paired_b32` (op 0x35) or `v_wmma_ld_scale16_paired_b64` (op 0x3a) that loads the scales, dwords
2-3 the WMMA itself (op 0x33 for the 16x16x128 f8f6f4 shape, 0x88 for 32x16x128 f4). In dwords 0-1: prefix 0xcc [31:24], op
[23:16], matrix A scale selector [11], A reuse [13], B reuse [14], matrix B scale format [9:8], scale_src0 [40:32], scale_src1
[49:41], matrix B scale selector [59], matrix A scale format [62:61]. In dwords 2-3: vdst [71:64], neg_hi [74:72], matrix A
format [77:75], matrix B format in bits [78], [124] and [123] (a three-bit value spread over those bits, 7 when the shape has
no format field), clamp [79], op [87:80], prefix 0xcc [95:88], src0 [104:96], src1 [113:105], src2 [122:114], neg_lo [127:125].
The CWSR trap handler of GC 12.1 (Linux `amdkfd/cwsr_trap_handler_gfx12.asm`) recognises a PC 8 bytes into such an instruction
(dword 2 starting 0xcc33 or 0xcc88) and rewinds the PC to its start before resuming.

Cache fill size (GFX13 only, cpol bits 7-8 inside LLVM, encoded at w0 [9:8]): how much is fetched into the cache on a miss, 0 =
256 bytes (the default), 1 = 128 bytes, 2 = 64 bytes, 3 = 32 bytes. GFX13 has no 32-byte fetch and treats 3 as 64 bytes, and it
honours the field only for loads and atomics (LLVM `docs/AMDGPUUsage.md`, `amdgpu.cfs` metadata). The scale_offset bit (LLVM
cpol bit 9) tells the hardware to multiply the register offset by the access size; nv (cpol bit 5) marks the access
non-volatile. For flat instructions on GFX12.5 the kernel descriptor's FLAT_SCRATCH_IS_NV bit (RSRC1 [27]) forces nv = 1 for the
lanes whose flat address falls in scratch, so global and scratch accesses of one instruction can differ (LLVM).

GFX12.5 also adds the TH values for prefetches (LLVM `SIDefines.h`): 0 RT speculative, 1 RT non-speculative, 2 HT speculative,
3 HT non-speculative, 4 NT_RT speculative, 5 RT_NT speculative, 6 NT_HT speculative.

#### 5.9.3 GFX13 indexed resources and the five-dword buffer descriptor

On GFX13 (LLVM feature `IndexedResources`) the 9-bit resource field of VBUFFER (w1 [17:9]) and of VIMAGE/VSAMPLE (the rsrc field,
w1 [17:9]) has a second meaning, written `rsrcidx(reg)` in LLVM's assembler:

| Field value | Meaning |
|---|---|
| bit 8 = 0, bit 7 = 0, bits [6:0] = n | the descriptor is in SGPRs starting at s[n] (as on GFX12) |
| bit 8 = 0, bit 7 = 1, bits [6:0] = n | the descriptor is selected by the 32-bit index in SGPR s[n] (uniform index) |
| bit 8 = 1, bits [7:0] = n | the descriptor is selected by a per-lane index in VGPR v[n] (v0-v255) |

Examples from the tests: `buffer_load_b32 v5, off, rsrcidx(s8)` puts 0x88 in the field and `rsrcidx(v8)` puts 0x108. The index
register must be a single 32-bit scalar register (by its operand number, so `rsrcidx(vcc_lo)` is accepted too) or a VGPR. The
non-indexed form keeps bits 8:7 zero. Typed buffer (tbuffer) instructions take the same indexed forms. The sampler field of VSAMPLE has no indexed form in LLVM. Which table the index
selects from, and in what units, is not in LLVM, Mesa or Linux (see section 19).

Mesa (`aco_select_nir_intrinsics.cpp`, `aco_select_vs_prolog.cpp`) shows that on GFX13 a buffer descriptor used for formatted
access is five dwords: dwords 0-3 as before, dword 4 the format (SQ_BUF_RSRC_WORD4: DST_SEL_X..W and FORMAT [18:12], listed with
the other GFX13 descriptor words in [Navi4x.Gfx13Registers.md](Navi4x.Gfx13Registers.md)). buffer_load_format and
buffer_store_format take the four-dword descriptor in srsrc and the format dword in the soffset operand. Image-buffer descriptors are eight dwords with the format at
dword 4; atomics use a plain four-dword descriptor. RADV's vertex-input prolog stores the format dwords of four vertex buffers
together, then their four descriptors (80 bytes per group of four).

#### 5.9.4 VOPD3

A three-dword dual-issue form, GFX12.5 and GFX13 (LLVM `VOPDInstructions.td` `VOPD3e`):

- w0: prefix 0xcf [31:24], opX [23:18] (6 bits), opY [17:12] (6 bits), src0X [8:0].
- w1: vsrc2X [31:24], vsrc1X [23:16], negate modifiers [14:9] for src0X, vsrc1X, vsrc2X, src0Y, vsrc1Y, vsrc2Y in that order (bit 9
  = src0X), src0Y [8:0]. Unused source fields are don't-care.
- w2: vdstY [31:24], vsrc2Y [23:16] (or the bitop3 immediate for v_bitop2/bitop3 in the Y half), vsrc1Y [15:8], vdstX [7:0].

Unlike the two-dword VOPD, vdstY is a full 8-bit register number and the destinations need no odd/even pairing; they must still
not overlap. The X and Y opcode lists are separate tables in the companion. On GFX12.5 and GFX13 the two-dword VOPD loses
v_dual_dot2acc_f32_f16 and v_dual_dot2acc_f32_bf16 and gains max_i32, min_i32, sub_nc_u32, lshrrev_b32 and ashrrev_i32 as Y
operations; VOPD3 adds three-source operations
(v_fma_f32 and others) and, on GFX12.5, 64-bit ones (v_fma_f64, v_add_f64, v_mul_f64, v_max_num_f64, v_min_num_f64). On GFX12.5,
when VGPR MSBs are in use, the X and Y operand in the same position must have the same MSBs (LLVM `AMDGPUBaseInfo.cpp`).

#### 5.9.5 GFX12.5 VGPR MSBs

gfx1250 addresses 1024 VGPRs per wave32 lane, but operand fields stay 8 bits (v0-v255). The two high bits of each VGPR operand come
from the MODE register (LLVM `SIDefines.h` `Hwreg`):

| MODE bits | Field | Applies to |
|---|---|---|
| 13:12 | DST_VGPR_MSB | the destination (vdst, vdata of loads, DS vdst) |
| 15:14 | SRC0_VGPR_MSB | src0 / DS addr / flat vaddr / buffer vaddr / image vaddr0 |
| 17:16 | SRC1_VGPR_MSB | src1 / DS data0 / flat vdata / image vaddr1 |
| 19:18 | SRC2_VGPR_MSB | src2 / DS data1 / image vaddr2 |
| 25 | REPLAY_MODE | |
| 26 | FLAT_SCRATCH_IS_NV | |

The register number used is `MSB << 8 | field`, so the field value 0 with SRC0_VGPR_MSB = 1 names v256. Which operand of each
format a slot covers is LLVM's `getVGPRLoweringOperandTables` (the table above; for buffer instructions the destination slot is
vdata, for images it is vdata, and v_wmma_ld_scale* ignore the MSBs).

s_set_vgpr_msb (SOPP 0x06, GFX12.5 only) sets the four fields from its immediate: bits [7:0] are the new value packed as src0
[1:0], src1 [3:2], src2 [5:4], dst [7:6], and bits [15:8] carry the MSBs in force before the instruction, in the same packing.
The compiler fills the upper byte (`AMDGPULowerVGPREncoding.cpp`), and the GC 12.1 trap handler reads it (Linux
`amdkfd/cwsr_trap_handler_gfx12.asm`, `fixup_instruction`, built for GC 12.1 only): before returning from a trap and before
saving the wave's context, it decodes the length of the VALU instruction at the saved PC (VOP1/VOP2/VOPC, VOP3/VOP3SD, VOP3P, VOPD, VOPD3, with 32- or 64-bit literals and DPP), and if
the next dword is an s_set_vgpr_msb (upper half 0xbf86) it writes that instruction's bits [15:8] back into MODE [19:12] (dst
from [15:14] to MODE [13:12], src0-src2 from [13:8] to MODE [19:14]), so the instruction being returned to runs with the MSBs it
was compiled for (the hardware has evidently already applied the following s_set_vgpr_msb when the trap is taken; Linux states
the fix-up, not the reason). A trap handler for GFX12.5 must do the same. When saving the context, the same handler moves MODE
[17:12] (dst, src0, src1) into bits [30:25] of the saved PC high word and clears them so it can address v0-v255, and puts them
back into the MODE value it writes to the save area, from which the restore path reloads MODE.

Written through s_setreg on MODE, the same eight bits are rotated left by two (dst first): MODE [13:12] dst, [15:14] src0,
[17:16] src1, [19:18] src2. s_set_vgpr_msb also waits for xcnt = 0: LLVM treats it as an implicit s_wait_xcnt 0 and deletes
s_wait_xcnt instructions that follow it before the next memory instruction (`AMDGPULowerVGPREncoding.cpp`, `XCntIsZero`).

LLVM's code generator keeps every MSB zero at function entry, before calls and branches, and at the start of every block that
is not reached by falling through (its ABI expects zero MSBs on entry), and inserts an s_nop before s_set_vgpr_msb when it would directly follow an s_setreg of MODE, because gfx1250 drops it
otherwise (`AMDGPULowerVGPREncoding.cpp`; the feature `SetregVGPRMSBFixup` also says such an s_setreg may clobber MODE [19:12]).

#### 5.9.6 64-bit literals

GFX12.5 and GFX13 (`Feature64BitLiterals`) accept a 64-bit literal operand in encodings that are not VOP3-like (SOP1, SOP2, SOPC,
VOP1, VOP2, VOPC): source operand 254 means "a 64-bit literal follows the instruction" (two dwords, low first), while 255 keeps
its meaning of a 32-bit literal. For a 64-bit floating-point operand the assembler uses 255 when the low 32 bits are zero (the
32-bit literal supplies the high half, as on older chips) and 254 otherwise; for a 64-bit integer operand it uses 254 when the
value is not representable as a sign- or zero-extended 32-bit value. Example: `s_mov_b64 s[2:3], 0x10abcdef12345678` is
0xbe8201fe followed by 0x12345678 and 0x10abcdef (LLVM `AMDGPUMCCodeEmitter.cpp`, `gfx1250_asm_salu_lit64.s`). VOP3-like
encodings still take only 32-bit literals.

#### 5.9.7 Operands, registers and messages

| Item | Value | Level |
|---|---|---|
| src_flat_scratch_base_lo / _hi | operands 230 / 231; read as a 64-bit operand, 230 gives the whole scratch base | GFX12.5, GFX13 ("globally addressable scratch") |
| src_private_base / src_private_limit (237, 238) | not available | GFX12.5, GFX13 |
| hwreg 28 IB_STS2 | readable | GFX12.5+ |
| hwreg 33 XNACK_STATE_PRIV, 34 XNACK_MASK | readable and writable | GFX12.5+ (LLVM also names them on GFX13, which has no XNACK) |
| hwreg 26 SCHED_MODE, 31/32 DVGPR_ALLOC_LO/HI | as GFX12 | GFX12.5 |
| hwreg 29 SHADER_CYCLES | a single register (`ShaderCyclesRegister`); GFX12/12.5 have the HI/LO pair | GFX13 |
| s_sendmsg_rtn 135 GET_SE_AID_ID | as GFX12 | GFX12+ |
| s_sendmsg_rtn 136 GET_CLUSTER_BARRIER_STATE | new | GFX12.5+ |
| s_sendmsg_rtn 152 SAVE_WAVE_HAS_TDM | new | GFX12.5+ |
| s_wait_event | bit 1 EXPORT_READY, as GFX12 (SOPP 0x2f) | GFX13 |
| M0 of s_barrier_init / s_barrier_signal with a named barrier | barrier ID in [5:0], member count from bit 16: 8 bits ([23:16]) on GFX13, 6 bits ([21:16]) on GFX12 and GFX12.5 (LLVM `SIISelLowering.cpp`) | GFX13 |

Private (scratch) addresses on these levels are global: a generic pointer to lane L's scratch is (L << (57 - wave-size log2)) +
the 64-bit flat scratch base + the private offset, that is L at bits [56:52] in wave32 and [56:51] in wave64, and a generic to
private conversion subtracts the low word of the scratch base (LLVM `SIISelLowering.cpp`). There is therefore no private
aperture for the compiler; the aperture registers of section 9 still exist for the kernel driver.

#### 5.9.8 Wait counters and SOPP

The GFX12 per-counter waits stay (5.4), with these differences (opcodes in the companion's SOPP table):

- GFX12.5 has no expcnt, samplecnt or bvhcnt waits (no exports, images or BVH). It adds s_wait_xcnt (0x45), s_wait_asynccnt
  (0x4a) and s_wait_tensorcnt (0x4b), each with a 6-bit count.
- xcnt counts memory instructions issued but not yet past address translation. Waiting for any memory counter to reach N also
  waits for xcnt to reach N. A wave must wait for xcnt = 0 before a flat or global atomic store or read-modify-write, so that the
  atomic is not split when an XNACK replay repeats the instruction (LLVM "Memory Model GFX12.5").
- asynccnt counts asynchronous LDS loads and stores, tensorcnt the tensor data mover. LLVM never inserts these two waits by itself.
- GFX13 renumbers most SOPP control instructions (s_endpgm 0x01, s_sendmsg 0x10, s_delay_alu 0x2e, s_barrier_wait 0x2b and
  others) and the PC instructions (s_get_pc_i64 0x1f, s_set_pc_i64 0x20, s_swap_pc_i64 0x21, s_rfe_i64 0x22, s_call_i64 0x16);
  it keeps the counter waits at their GFX12 numbers (including s_wait_expcnt 0x44, since GFX13 has exports). s_wait_alu (the
  s_waitcnt_depctr of 5.4, already named s_wait_alu on GFX12 at 0x08) moves to 0x23, GFX10's s_waitcnt_depctr number, with the
  same field layout.
- s_wait_xcnt is GFX12.5 only (LLVM `SOPInstructions.td` defines it for gfx1250 and not for GFX13, which has no XNACK);
  s_wait_asynccnt and s_wait_tensorcnt keep 0x4a and 0x4b on GFX13.
- GFX13 has no s_movrel*, v_movrel*/v_swaprel or s_set_vgpr_msb, and no WMMA in LLVM yet.

#### 5.9.9 Kernel descriptor differences (GFX12.5)

From LLVM `docs/AMDGPUUsage.md`:

| Field | GFX12.5 |
|---|---|
| RSRC1 [27] FLAT_SCRATCH_IS_NV | 1: flat accesses that land in scratch use nv = 1 whatever the instruction's nv |
| RSRC2 [6:1] USER_SGPR_COUNT | 6 bits (5 bits on GFX12) |
| RSRC3 [16:14] NAMED_BAR_CNT | named barriers per workgroup in units of 4 (0-4: 0, 4, 8, 12, 16) |
| RSRC3 [17] ENABLE_DYNAMIC_VGPR | dynamic VGPR mode; on GFX12.0 this is RSRC2 [6], which GFX12.5 gives to USER_SGPR_COUNT |
| RSRC3 [20:18] TCP_SPLIT | LDS / vector-cache split of the 448 KiB WGP cache: 0 no preference, 1 LDS 0 and cache 448 KiB, then +64 KiB LDS and -64 KiB cache per step up to 7 = LDS 384 KiB, cache 64 KiB |
| RSRC3 [21] ENABLE_DIDT_THROTTLE | di/dt throttling for all ACE pipes |
| RSRC3 [31] IMAGE_OP | as GFX12 |
| GROUP_SEGMENT size unit | roundup(LDS bytes / 2048); GFX13 roundup(LDS bytes / 1024) |

## 6. Access patterns

### 6.1 Loading descriptors and constants

User SGPRs hold 32-bit pointers (the high half is the fixed "address32_hi" the driver programs, see 10.1) or inline constants.
A shader builds a 64-bit address from the pointer and the constant high half, then uses s_load_dwordx4/x8 to fetch a buffer (4
dwords), image (8 dwords) or sampler (4 dwords) descriptor into an aligned SGPR group. Buffer descriptor SGPRs must be 4-aligned,
image descriptors 4-aligned (8 dwords), as the format fields store the SGPR number divided by 4.

### 6.2 Waiting for results

Every result of an SMEM, VMEM, DS or export must be waited for with the right counter before its destination is read, and before
the source VGPRs of a store are overwritten on GFX6 (expcnt). Because SMEM returns out of order, the only safe SMEM wait is
lgkmcnt(0) (kmcnt(0) on GFX12) unless only one SMEM is outstanding. VMEM loads of one type return in order, so vmcnt(n) waits for
all but the last n. On GFX12 image samples, BVH and other loads have separate counters and may complete in any order relative to
each other.

### 6.3 Divergent control flow

ACO lowers divergent branches to: save EXEC, s_and_saveexec with the condition mask, a uniform s_cbranch_execz around the block,
then s_or/s_andn2 to restore. In wave32 all lane-mask instructions use the _b32 forms and EXEC_LO; in wave64 the _b64 forms.

### 6.4 Pixel shader interpolation

GFX6 to GFX10.3 (parameters in LDS, read by VINTRP):

1. M0 = prim_mask (PS system SGPR).
2. v_interp_p1_f32 tmp, i, attr.chan (i = first barycentric).
3. v_interp_p2_f32 dst, j, attr.chan, accumulating onto tmp (j = second barycentric).
4. Flat inputs: v_interp_mov_f32 with P0 (2).
5. 16-bit: v_interp_p1ll_f16 then v_interp_p2_f16 (v_interp_p2_legacy_f16 on GFX8); chips with 16-bank LDS (Kabini, Stoney)
   use v_interp_mov_f32 P0 + v_interp_p1lv_f16 + v_interp_p2_legacy_f16.

GFX11+ (parameters loaded into VGPRs, interpolated in registers):

1. M0 = prim_mask.
2. lds_param_load v, attr.chan loads the three vertex values packed across the quad's lanes; it must run in whole-quad mode and
   its result must stay valid for helper lanes.
3. v_interp_p10_f32 tmp, v, i, v then v_interp_p2_f32 dst, v, j, tmp (the _f16_f32 forms for 16-bit results, with opsel for the
   high half).
4. Flat inputs: v_mov_b32 with DPP quad_perm(k,k,k,k) on the loaded value selects vertex k.
5. The VINTERP wait_exp field and the LDSDIR wait_vdst/wait_vsrc fields replace s_waitcnt for these short dependencies.

### 6.5 Scratch setup

- The driver gives each wave a private scratch slice. Compute waves get a 64-bit scratch base (the "private segment buffer" or
  ring offsets user SGPRs); graphics waves get a pointer to a table and load the 64-bit base with s_load_dwordx2 (ACO does this for
  non-compute stages). radeonsi instead patches the scratch address into the code as literal constants (relocation symbols
  scratch_addr_lo/hi).
- The per-wave offset arrives in the scratch_offset system SGPR (GFX6 to GFX10.3). From GFX11 on the hardware adds it itself and
  there is no scratch_offset SGPR.
- For MUBUF scratch access (GFX6 to GFX8 and as a fallback) ACO builds a buffer descriptor: the 64-bit base, num_records =
  0xFFFFFFFF, ADD_TID_ENABLE, an index stride of 64 (wave64) or 32 (wave32), element size 4 on GFX8 and earlier, and raw
  out-of-bounds checking on GFX10+. The high word of the base carries SWIZZLE_ENABLE.
- For flat/scratch instructions (GFX9+) FLAT_SCRATCH must hold base + wave offset: on GFX9 it is the SGPR pair 102/103; on GFX10+
  it is written with s_setreg_b32 (all 32 bits) to hardware registers 20 and 21. ACO adds the wave offset to the descriptor's low
  word, then forms the high word with one add-with-carry of 0x7FFF0000 to the descriptor's high word. That word holds address bits
  47:32 in [15:0] and only SWIZZLE_ENABLE (bit 31) above, so the result is address bits 47:32 plus the carry in [15:0] and 0xFFFF in
  [31:16]. LLVM (`SIFrameLowering.cpp`, the PAL path) does the opposite: it masks the high word with 0xFFFF, leaving 0 in
  [31:16]. Since both compilers produce working code, the hardware evidently ignores FLAT_SCRATCH_HI [31:16] (address bits
  63:48); no source says so directly, so it is in the "Needs a hardware test" list.
- How FLAT_SCRATCH is set up per generation (LLVM `docs/AMDGPUUsage.md`, "Flat Scratch"):

  | Generation | Kind | Who sets it |
  |---|---|---|
  | GFX6 | no flat instructions | - |
  | GFX7, GFX8 | offset flat scratch: FLAT_SCRATCH_HI = wave offset from the aperture base in 256-byte units (offset >> 8), FLAT_SCRATCH_LO = the per-lane scratch size in bytes | the kernel prologue, from the flat-scratch-init SGPR pair; it sits in SGPRs n-4/n-3 of the allocation on GFX7 and n-6/n-5 on GFX8 |
  | GFX9 (including gfx908/gfx90a), GFX10, GFX10.3 | absolute flat scratch: FLAT_SCRATCH = 64-bit base address of this wave's slice (base + wave offset) | the prologue (SGPR pair 102/103 on GFX9, s_setreg of hardware registers 20/21 on GFX10) |
  | GFX11 to GFX12, and the CDNA cores gfx942/gfx950 | architected flat scratch: the hardware sets FLAT_SCRATCH itself at launch | nobody; there is no flat-scratch-init or scratch-offset SGPR |
- Scratch sizing (ac_gpu_info.c, ac_shader_util.c): the WAVESIZE granule is 1024 bytes before GFX11 and 256 bytes from GFX11 on.
  A non-zero size per wave is ORed with one granule so the number of granules is odd, which spreads waves over the memory
  channels. The scratch ring is sized for `max(32 * CUs per SA * SAs per SE * SEs, 32)` waves; on GFX11+ WAVES is divided by the
  number of shader engines.
- Scratch base registers: before GFX11 the base goes into the scratch descriptor (first two user SGPRs, for compute
  COMPUTE_USER_DATA_0/1). From GFX11 on the graphics base is written to the two registers after SPI_TMPRING_SIZE
  (address >> 8, then address >> 40) and the compute base to COMPUTE_DISPATCH_SCRATCH_BASE_LO/HI (0xB840/0xB844, same shifts).

### 6.6 End of program

A shader ends with s_endpgm. Pixel shaders must have issued their last export with done (and vm before GFX11) set. On GFX11+ ACO
sends DEALLOC_VGPRS before s_endpgm when the wave still waits for stores, so another wave can take the VGPRs earlier. NGG shaders
must send GS_ALLOC_REQ from the first wave before any position or primitive export (11.6).

## 7. Initialization (wave launch state)

When the SPI launches a wave it:

- Sets PC to the program address (SPI_SHADER_PGM_LO/HI or COMPUTE_PGM_LO/HI, in units of 256 bytes, see 10.1).
- Loads the user SGPRs from SPI_SHADER_USER_DATA_*_n (or COMPUTE_USER_DATA_n), starting at s0, as many as RSRC2.USER_SGPR (plus
  USER_SGPR_MSB on GFX9+ graphics, giving up to 32).
- Appends system SGPRs after the user SGPRs for each feature enabled in RSRC2 (workgroup IDs, thread-group size, scratch offset,
  and the stage-specific values in 11.2).
- Loads the stage's system VGPRs from v0 up (11.2). The number of VGPRs it writes is set by VGPR_COMP_CNT (vertex/geometry stages)
  or TIDIG_COMP_CNT (compute) and by SPI_PS_INPUT_ENA (pixel shaders).
- Sets EXEC to the live lanes and MODE from FLOAT_MODE/DX10_CLAMP/IEEE in RSRC1.
- M0 is not part of the launch state. LLVM's description of the initial kernel state (`docs/AMDGPUUsage.md`, "Initial Kernel
  Execution State") lists every SGPR and VGPR the hardware initialises and M0 is not among them; both compilers write M0 before
  any instruction reads it. On GFX6 to GFX8 the kernel prologue must set M0 to at least the LDS size before an LDS access,
  because the hardware checks LDS addresses against M0; the largest LDS size of the target is enough (0x7FFF on GFX6, 0xFFFF on
  GFX7/GFX8 per LLVM; ACO writes 0xFFFFFFFF). From GFX9 on M0 is not used for that check. Registers that are not listed (M0, SGPRs
  and VGPRs above the enabled inputs) must be treated as undefined; the value they actually hold is in the "Needs a hardware
  test" list.
- Packs the compute work-item IDs into v0 when the target has packed work-item IDs (gfx90a, gfx942, gfx950, GFX11, GFX11.5,
  GFX11.7 and GFX12 per LLVM's processor table): X [9:0], Y [19:10],
  Z [29:20], bits [31:30] 0, and a component that is not enabled reads as 0 (LLVM `docs/AMDGPUUsage.md`). Otherwise X, Y and Z
  come in v0, v1, v2.
- Allocates LDS (RSRC2.LDS_SIZE plus whatever the stage needs) and scratch (when SCRATCH_EN is set).

GFX9 and later merge LS+HS (the HS stage) and ES+GS (the GS stage) into one hardware stage. The merged program starts with 8 system
SGPRs before the user SGPRs (11.2) and both halves of the work run in one wave, split by thread counts from merged_wave_info.

Driver set-up order before the first draw or dispatch (RADV, radeonsi):

1. The kernel has already programmed SH_MEM_CONFIG/SH_MEM_BASES for the VMID (section 9) and, for amdkfd compute queues, the
   trap handler registers (section 8).
2. The driver uploads the code (10.2) and the ring buffers (scratch, ES-GS, GS-VS, tessellation, task, attribute ring) and writes
   their descriptors to a table; in RADV the first two user SGPRs of every stage (the s0/s1 system pair of the merged stages)
   point at that table.
3. It programs SPI_TMPRING_SIZE / COMPUTE_TMPRING_SIZE and the scratch base (6.5), then per bound shader PGM_LO/HI, RSRC1-4 and the
   user data registers (10.1), then the stage enables (VGT_SHADER_STAGES_EN, SPI_PS_INPUT_ENA/ADDR, SPI_SHADER_*_FORMAT).

Merged-stage pointer: s0/s1 of the merged HS and GS stages is a 64-bit pointer that the hardware loads from
SPI_SHADER_USER_DATA_ADDR_LO/HI_HS (0xB408/0xB40C) or _GS (0xB208/0xB20C) on GFX9/GFX10. On GFX11 the drivers put it in
SPI_SHADER_PGM_LO/HI_HS (0xB420/0xB424) or _GS (0xB220/0xB224), on GFX12 in the registers at 0xB410/0xB414 and 0xB210/0xB214
(radv_queue.c, radeonsi si_descriptors.c).

## 8. Firmware: trap handler

### 8.1 Trap base and trap memory addresses

Each wave may have a trap handler. Its address is TBA (trap base address) and its data area is TMA (trap memory address).

- GFX6 to GFX8: TBA and TMA are SGPR-visible (operands 108-111) and set per stage through SPI_SHADER_TBA_LO_<stage> and the three
  registers after it: +0 TBA_LO = address >> 8, +4 TBA_HI = address >> 40, +8 TMA_LO, +12 TMA_HI. The TBA_LO registers are at
  PS 0xB000, VS 0xB100, GS 0xB200, ES 0xB300, HS 0xB400 and LS 0xB500; compute uses COMPUTE_TBA_LO 0xB838, TBA_HI 0xB83C,
  TMA_LO 0xB840, TMA_HI 0xB844. RADV writes all of them when its trap handler is enabled, which happens only on GFX8
  (has_trap_handler_support in ac_gpu_info.c).
- GFX9 and later: TBA and TMA are privileged and set by the kernel per VMID, under SRBM VMID select, in SQ_SHADER_TBA_LO/HI and
  SQ_SHADER_TMA_LO/HI (value = address >> 8 split over LO and HI; the HI address part is bits 7:0). From GFX10 on TBA_HI bit 31
  (TRAP_EN) must also be set. Register offsets: GFX9 0x031C to 0x031F (base index 0); GFX10 0x10BC onward (base index 0);
  GFX11/12 0x09E6 onward (base index 1). With the MES scheduler (GFX11+) the kernel passes the addresses in the ADD_QUEUE request
  instead (trap_handler_addr, tma_addr).
- A shader reads TMA with s_getreg id 18 (GFX9/10) or s_sendmsg_rtn TMA (GFX11+).
- amdkfd reserves two GPU pages per process for the CWSR handler: TBA at the start and TMA at TBA + page size + 2048
  (KFD_CWSR_TBA_TMA_SIZE, KFD_CWSR_TMA_OFFSET).

### 8.2 Trap entry

On a trap the hardware stores the return PC and the cause in TTMP0/TTMP1 and jumps to TBA (layout from RADV's hang decoder):

| Generation | TTMP0 | TTMP1 |
|---|---|---|
| GFX6 to GFX11.x | PC [31:0] | PC [47:32] in [15:0], trap ID [23:16] (the s_trap immediate), HT [24] (host trap), pc_rewind [28:25] |
| GFX12 | PC [31:0] | PC [47:32] in [15:0], trap ID in [31:28] (4 bits) |

Before GFX12 the faulting instruction is at PC - pc_rewind * 4. The handler may only use TTMPs and must save anything else
first. A handler that resumes the wave returns with s_rfe_b64 on the saved PC pair (the Linux CWSR handlers do this; they also
check TRAPSTS for exceptions before looking at the trap ID).

RSRC2.TRAP_PRESENT and EXCP_EN choose which exceptions (invalid, denormal, divide by zero, overflow, underflow, inexact, integer
divide by zero, address watch, memory violation) trap.

### 8.3 RADV's debug trap handler

ACO builds a small handler (aco_select_trap_handler.cpp; it can be built for GFX8 to GFX12, though RADV only installs it on GFX8)
that dumps the wave into a buffer described by a buffer descriptor
stored at TMA offset 0. The dump starts at TMA + 16 bytes (aco_shader_info.h):

1. saved_vgprs: 2 VGPRs x 64 lanes, used as temporaries by the handler.
2. ttmp0, ttmp1.
3. Ten hardware registers. GFX12 order: STATE_PRIV, MODE, STATUS, GPR_ALLOC, LDS_ALLOC, IB_STS, EXCP_FLAG_PRIV, EXCP_FLAG_USER,
   TRAP_CTRL, HW_ID. GFX8 to GFX11 order: STATUS, MODE, TRAPSTS, HW_ID, GPR_ALLOC, LDS_ALLOC, IB_STS and three reserved dwords.
4. M0, EXEC_LO, EXEC_HI.
5. 108 SGPRs, then up to 256 VGPRs x 64 lanes, then 16,384 dwords of LDS.

The handler saves STATUS (STATE_PRIV on GFX12) first, reads GPR_ALLOC and LDS_ALLOC to know how much to save, and before GFX11
clears pending exceptions with v_clrexcp. It restores its temporaries, M0, EXEC and SCC and ends the wave with s_endpgm; RADV
reads the dump after a hang.

### 8.4 Compute wave save/restore (CWSR)

amdkfd installs the compute-wave-save-restore handler (`cwsr_trap_handler_gfx8/9/10/12.asm` in Linux) used to preempt compute
queues. It saves the whole wave state (SGPRs, VGPRs, shared VGPRs, LDS, hardware registers) to a per-queue save area and restores
it when the queue is resumed. The same handler also deals with exceptions and s_trap traps for the KFD debugger (it tests
TRAPSTS and the trap ID in TTMP1 on entry).

## 9. Memory management

Address spaces a shader sees:

| Space | Access | Notes |
|---|---|---|
| Global (GPU virtual address) | SMEM, MUBUF/MTBUF (through descriptors), GLOBAL, FLAT | 48-bit (GFX9 to GFX12.0), 40-bit (GFX6 to GFX8) or 57-bit (GFX12.1, five-level page tables) VA |
| Constant 32-bit | SMEM with a 32-bit pointer | the high 32 bits are the driver's fixed address32_hi |
| LDS | DS, FLAT (through the shared aperture), LDSDIR | per workgroup, allocated at launch |
| GDS / GWS | DS with gds=1 | GFX6 to GFX11 |
| Scratch (private) | MUBUF with the scratch descriptor, SCRATCH, FLAT (through the private aperture) | per lane, swizzled |

FLAT addresses are routed by aperture: an address inside the shared (LDS) aperture goes to LDS, one inside the private (scratch)
aperture goes to scratch, everything else to memory. Linux programs the aperture bases in SH_MEM_BASES per VMID (fields
PRIVATE_BASE and SHARED_BASE, each the top 16 bits of the 64-bit address, that is address >> 48; on GFX12.1 PRIVATE_BASE is
address bits [63:58] instead, see below):

| Who / VMIDs | GFX7, GFX8 | GFX9 to GFX12.0 | GFX12.1+ |
|---|---|---|---|
| amdgpu, graphics VMIDs | shared 0x2000_0000_0000_0000, private 0x2000_0001_0000_0000 | private 0x1000_0000_0000_0000, shared 0x2000_0000_0000_0000 | private 0x1000_0000_0000_0000 (2^57 bytes), shared 0x2000_0000_0000_0000 (4 GiB); VMIDs 1-15, VMID 0 gets no bases |
| amdkfd, compute processes | LDS 0x2000_0000_0000_0000 (1 << 61), scratch 0x2000_0001_0000_0000 | LDS 0x0001_0000_0000_0000 (1 << 48), scratch 0x0002_0000_0000_0000 | the memory controller's values, the same as for graphics: LDS 0x2000_0000_0000_0000 to 0x2000_0000_ffff_ffff, scratch 0x1000_0000_0000_0000 to 0x11ff_ffff_ffff_ffff |

GFX12.1 (GC IP 12.1.0, GFX12.5 in this document; Linux `gmc_v12_0.c`, `gfx_v12_1.c`, `amdkfd/kfd_flat_memory.c`
`kfd_init_apertures_v12`, `amdkfd/kfd_device_queue_manager_v12_1.c`, `gc_12_1_0_sh_mask.h`, `soc_v1_0_enum.h`):

1. The memory controller code fixes the apertures for every GC 12 chip: shared (LDS) from 0x2000_0000_0000_0000, 4 GiB; private
   (scratch) from 0x1000_0000_0000_0000, 2^57 bytes (128 PiB, up to 0x11ff_ffff_ffff_ffff) on GC 12.1 and 4 GiB on GC 12.0. The
   GPU VM is 57 bits with four page-table levels below the root (5-level paging, 52-bit physical addresses); its hole is
   0x0100_0000_0000_0000 to 0xfeff_ffff_ffff_ffff (`amdgpu_gmc.h`), so canonical addresses sign-extend from bit 56.
2. For GC 12.1 and later amdkfd takes the LDS and scratch apertures of every process from those memory controller values instead of
   choosing its own, as it does on GFX9 to GFX12.0. Its GPUVM aperture runs from the reserved bottom of the VA space to the VM size
   - 1, and the trap handler (TBA/TMA) area is placed at the reserved trap address on the other side of the VA hole.
3. SH_MEM_BASES (GC register offset 0x09e3, base index 1) on GFX12.1: PRIVATE_BASE [15:10] (6 bits) = private aperture start >> 58,
   SHARED_BASE [31:16] = shared aperture start >> 48. With the values above PRIVATE_BASE is 4 and SHARED_BASE 0x2000, so the
   register reads 0x2000_1000. GFX12.0 keeps a 16-bit PRIVATE_BASE at [15:0]. amdgpu writes this to graphics VMIDs 1-15 and the
   VMIDs reserved for amdkfd at init, once per XCC; amdkfd writes the same per process.
4. SH_MEM_CONFIG (offset 0x09e4, base index 1) on GFX12.1: ADDRESS_MODE [0] (0 = 64-bit), ALIGNMENT_MODE [2] (one bit: 0 dword,
   1 unaligned; GFX12.0 has two bits [3:2] where unaligned is 3), F8_MODE [8], INITIAL_INST_PREFETCH [15:14], ICACHE_USE_GL1
   [18], RETRY_DISABLE [19], RETRY_DEBUG [20], XCNT_DEBUG [21]. amdgpu writes 64-bit mode, unaligned (1), instruction prefetch 3
   and RETRY_DISABLE = 1 (XNACK cannot be enabled on GFX12.1, so page faults are not retried); amdkfd writes the same plus
   F8_MODE = 1 and also clears RETRY_PERMISSION_OR_INVALID_PAGE_FAULT in the VM context control. For the amdkfd VMIDs amdgpu
   also sets SPI_GDBG_PER_VMID_CNTL.TRAP_EN and SQ_DEBUG.DISABLE_VGPR_DEALLOC, and it writes TCP_PERFCOUNTER_FILTER
   COMPRESSION_ENABLE = 0, which Linux uses as the chicken bit that turns XNACK off in each XCC.
5. Shaders do not use the private aperture through src_private_base on these chips: LLVM rejects operands 237/238 and converts
   scratch pointers with the 64-bit flat scratch base (operand 230) and the lane number at bits [56:52] (wave32), section 5.9.7.
   32 lanes of 2^52 bytes fill exactly the 2^57-byte private aperture. How the hardware derives the end of an aperture from the
   6-bit base is not in any source read (section 19).

Each aperture is 4 GiB. On GFX7/GFX8 amdkfd also puts the GPU number into bits 63:61 of its GPUVM aperture, not of the LDS or
scratch apertures (kfd_flat_memory.c). At init amdgpu sets the VMIDs reserved for amdkfd to SH_MEM_BASES = 0x6000 | 0x6000 << 16
with 64-bit address mode and unaligned access (gfx_v9_0.c); the per-process values above replace this when a queue is mapped.
SH_MEM_CONFIG selects the unaligned alignment mode and, on GFX9, RETRY_DISABLE follows the amdgpu noretry option. A shader can read
the bounds through operands 235-238 (SHARED_BASE, SHARED_LIMIT, PRIVATE_BASE, PRIVATE_LIMIT, 5.1) on GFX9+, and on GFX9 also through
s_getreg SH_MEM_BASES (5.6).

Scratch is laid out per wave: the slice is `waves * bytes_per_wave`, and inside a slice lanes are interleaved (swizzled) in units
of the element size so consecutive lanes hit consecutive dwords. The size per wave is programmed in SPI_TMPRING_SIZE /
COMPUTE_TMPRING_SIZE (11.4).

## 10. Command submission

### 10.1 Binding a shader

The command processor sets a shader's registers with SET_SH_REG packets (see [AmdgpuCore.md](AmdgpuCore.md) and the device docs
for PM4):

- PGM_LO = virtual address >> 8 (address bits 39:8), so the program must be 256-byte aligned. PGM_HI.MEM_BASE holds address bits
  47:40 (address >> 40). RADV and radeonsi keep all shaders in one 4 GiB window whose upper address bits are the device's
  "address32_hi". RADV writes PGM_HI with the shader's own address for the legacy VS and ES stages, and otherwise programs it once
  at init (ES PGM_HI on GFX6 to GFX8 and VS PGM_HI before GFX11, from address32_hi >> 8); for the other stages it writes only
  PGM_LO. PGM_HI is ordinary persistent SH state: the value last written stays until it is written again, which is what makes
  writing it once work. AMD's PAL driver (`gfx9QueueContexts.cpp`) does the same: it writes SPI_SHADER_PGM_HI_ES and _LS as 0
  once at queue initialisation, writes 0 to COMPUTE_PGM_HI there too, and for the VS and PS stages computes MEM_BASE from the
  address and asserts that it is 0, because PAL places all shader code below 1 TiB (address bit 40). On GFX12 PAL lists
  PGM_HI_LS/ES/PS among the shadowed persistent registers it sets once (`gfx12QueueContexts.cpp`). So a driver must either keep
  every shader in the window that PGM_HI already points at, or write PGM_HI with each PGM_LO.
- RSRC1 and RSRC2 (and RSRC3/RSRC4 where present) describe the register counts, scratch, LDS, user SGPR count and enables
  (11.3).
- User data registers carry the user SGPR values.
- GFX12 uses "pushed" SH registers (gfx12_push_sh_reg in RADV, a packed form of SET_SH_REG) but the registers are the same.

Program address registers per hardware stage (address of PGM_LO; RSRC1 is +8 and RSRC2 is +0xC from the LO register except where
noted):

| Hardware stage | GFX6 to GFX8 | GFX9 | GFX10/10.3 | GFX11/11.5 | GFX12 |
|---|---|---|---|---|---|
| PS | 0xB020 | 0xB020 | 0xB020 | 0xB020 | 0xB020 |
| VS (legacy) | 0xB120 | 0xB120 | 0xB120 | - | - |
| GS (legacy, or merged ES+GS) | 0xB220 | 0xB210 (ES address of the merged stage) | 0xB320 (ES) | - | - |
| NGG (merged ES+GS) | - | - | 0xB320 | 0xB320 | 0xB224 (RSRC1/2 at 0xB228/0xB22C) |
| ES | 0xB320 | - | - | - | - |
| HS (or merged LS+HS) | 0xB420 | 0xB410 | 0xB520 | 0xB520 | 0xB424 (RSRC1/2 at 0xB428/0xB42C) |
| LS | 0xB520 | - | - | - | - |
| Compute | 0xB830 (RSRC1 0xB848, RSRC2 0xB84C, RSRC3 0xB8A0 on GFX10+) | same | same | same | same |

For the merged stages RSRC1/RSRC2 stay at the GS (0xB228/0xB22C) and HS (0xB428/0xB42C) addresses while PGM_LO uses the ES or LS
slot on GFX9 to GFX11. The register database lists the aliases (SPI_SHADER_PGM_LO_ES_GS, _LS_HS) in GcnShaderIsa.ShaderRegisters.md.
RSRC3 (CU enable mask, wave limit) and RSRC4 (late alloc, instruction prefetch size on GFX11+) are per stage: RSRC4_GS at 0xB204
(GFX10/11) or 0xB220 (GFX12), RSRC4_HS at 0xB404 (GFX11) or 0xB420 (GFX12), RSRC4_PS at 0xB004 (GFX11) or 0xB01C (GFX12).

### 10.2 Binary layout and upload

ACO produces a flat code blob:

1. The instructions, with branch offsets resolved. ACO pads with s_nop 0 (0xBF800000) to align small loops to 64-byte
   instruction cache lines. On GFX10.3 to GFX11, when a loop spans 2 or 3 cache lines, it puts s_inst_prefetch with mode 1 (3
   lines) or 2 (2 lines) before the loop and s_inst_prefetch 3 (the default) at the loop exit. It does not use s_inst_prefetch on
   GFX10, where it may hang.
2. Optionally five s_code_end instructions (0xBF9F0000) after the last instruction, as end-of-code markers for the UMR
   disassembler. The real protection against the prefetcher is the upload padding below.
3. Constant data (shader-embedded constants, for example large lookup tables), after the code. The shader finds it with s_getpc_b64
   plus a literal offset, patched by the assembler.
4. A list of relocation symbols (offset of a dword to patch, and what to put there): the constant data address, the scratch
   address low/high words (radeonsi), and RADV's shader-abort buffer address and size. The driver patches these when it uploads
   the binary.

Upload rules:

- The upload size is padded for the instruction prefetcher: `align(size + prefetch_distance * 64, 64)` (128 on GFX11+), where the
  prefetch distance is 3 cache lines on GFX10 and later.
- RSRC3/RSRC4.INST_PREF_SIZE (GFX11+) is the number of 128-byte lines the hardware prefetches at wave launch: `ceil(size / 128)`,
  capped at 63 on GFX11 (6-bit field) and at 128 on GFX12 (8-bit field; the cap is Mesa's).
- radeonsi allocates shader buffers with 256-byte alignment and uploads through a staging buffer and CP DMA when the VRAM is not
  CPU-visible.
- Scratch per wave in the binary metadata is rounded to 1024 bytes (256 on GFX11+) when the TMPRING register is programmed.

### 10.3 Shader statistics stored with the binary

The RADV binary header carries the register counts (num_sgprs, num_vgprs, num_shared_vgprs), scratch bytes per wave, LDS size,
float mode, and the precomputed RSRC1/RSRC2/RSRC3 values. Older LLVM-produced binaries used "config register" pairs in an ELF
note; Mesa decodes them as VGPRs = (field + 1) * granule (doubled for wave32 on GFX10+) and SGPRs = (field + 1) * 8.

## 11. Rendering and compute state: the shader ABI

### 11.1 Hardware stages

| API stages | GFX6 to GFX8 | GFX9 | GFX10/10.3 | GFX11+ |
|---|---|---|---|---|
| VS only | VS | VS | VS or NGG (GS stage) | NGG |
| VS + TCS + TES | LS, HS, VS | HS (LS+HS merged), VS | HS, VS or NGG | HS, NGG |
| VS + GS | ES, GS, VS (copy shader) | GS (ES+GS merged), VS (copy) | GS legacy or NGG | NGG |
| Task + mesh | - | - | NGG (GFX10.3, mesh) and compute (task) | same |
| PS | PS | PS | PS | PS |
| Compute | CS | CS | CS | CS |

NGG ("next generation geometry", GFX10+) runs vertex and geometry work in the GS hardware stage. The shader itself allocates its
outputs (GS_ALLOC_REQ), exports positions with POS and the primitive connectivity with PRIM, and on GFX11+ writes attributes to an
attribute ring in memory instead of exporting PARAM.

### 11.2 Input registers per stage

Order of SGPRs: user SGPRs first (from s0), then the system SGPRs the RSRC2 enables request. For the merged stages on GFX9+, 8
system SGPRs come first and the user SGPRs start at s8. The tables below give the system values in the order the hardware loads
them, as RADV declares them.

**Merged HS (LS+HS), GFX9+, s0-s7:**

| SGPR | GFX9, GFX10 | GFX11+ |
|---|---|---|
| s0, s1 | two driver-defined SGPRs from USER_DATA_ADDR_LO/HI_HS (section 7); RADV: 64-bit ring table pointer, radeonsi: per-stage descriptor pointers | same, from the GFX11/GFX12 registers in section 7 |
| s2 | tess off-chip ring offset | same |
| s3 | merged_wave_info | same |
| s4 | tess factor ring offset | same |
| s5 | scratch offset | TCS wave ID |
| s6, s7 | (unused) | same |

**Merged GS (ES+GS) and NGG, GFX9+, s0-s7:**

| SGPR | GFX9, GFX10 | GFX11+ |
|---|---|---|
| s0, s1 | two driver-defined SGPRs from USER_DATA_ADDR_LO/HI_GS (as for HS) | same |
| s2 | GS-to-VS ring offset (legacy) or gs_tg_info (NGG) | gs_tg_info |
| s3 | merged_wave_info | same |
| s4 | tess off-chip offset | same |
| s5 | scratch offset | attribute ring offset (gs_attr_offset) |
| s6, s7 | (unused) | same |

Sources: RADV radv_shader_args.c (merged TCS and GS cases) and radeonsi gfx/si_shader_args.c agree on this order; both then
declare the user SGPRs from s8.

**Other system SGPRs:**

| Stage | System SGPRs after the user SGPRs |
|---|---|
| Legacy VS (GFX6 to GFX10.3) | streamout config, streamout write index, streamout offsets 0-3 (as enabled), scratch offset |
| ES (GFX6 to GFX8) | ES-to-GS ring offset, scratch offset |
| TES as ES (GFX6 to GFX8) | tess off-chip offset, one unused SGPR, ES-to-GS ring offset, scratch offset |
| Legacy GS (GFX6 to GFX8) | GS-to-VS ring offset, GS wave ID, scratch offset |
| LS (GFX6 to GFX8) | scratch offset |
| HS (GFX6 to GFX8) | tess off-chip offset, tess factor offset, scratch offset |
| TES as VS (legacy) | streamout values as VS (without streamout: one unused SGPR in their place), tess off-chip offset, scratch offset |
| PS | prim_mask; POPS collision wave ID (GFX9 to GFX10.3, when POPS is used); provoking vertex info; scratch offset (before GFX11) |
| CS | workgroup ID x, y, z (each if TGID_*_EN), thread-group info (if TG_SIZE_EN), scratch offset (before GFX11) |

On GFX12 compute the workgroup IDs are not in SGPRs: TTMP9 holds the X ID and TTMP7 holds Y in bits 15:0 and Z in bits 31:16;
TTMP8 holds the wave ID within the group in bits 29:25. On GFX11 compute and task shaders, the user SGPRs start with the 2-SGPR
ring offset pointer only in configurations that need it (RADV leaves it out there).

**Vertex stage VGPRs (v0 upward):**

| Hardware stage / generation | v0 | v1 | v2 | v3 |
|---|---|---|---|---|
| VS, GFX6 to GFX9 | vertex ID | instance ID | primitive ID | (unused) |
| VS legacy, GFX10/10.3 | vertex ID | (user) | primitive ID | instance ID |
| VS as NGG, GFX10/11 | vertex ID | (user) | (user) | instance ID |
| LS, GFX6 to GFX9 | vertex ID | relative patch ID | instance ID | (unused) |
| LS, GFX10/10.3 | vertex ID | relative patch ID | (user) | instance ID |
| LS, GFX11 | vertex ID | (user) | (user) | instance ID |
| VS/LS, GFX12 | vertex ID | instance ID | | |

On GFX9+ merged stages the LS/ES VGPRs follow the HS/GS VGPRs: the merged HS program has the two HS inputs in v0 and v1 and the
LS inputs from v2; the merged GS/NGG program has the five GS inputs in v0 to v4 and the ES inputs from v5.
Mesa handles a hardware bug: when the HS thread count of a merged wave is 0, the LS VGPRs are loaded
starting at v0 instead (16).

**Tessellation:**

| Stage | VGPRs |
|---|---|
| HS (merged, GFX9+) | v0 patch ID, v1 tcs_rel_ids (relative patch ID [7:0], invocation ID [12:8]) |
| HS (GFX6 to GFX8) | same two values |
| TES (as VS or ES or NGG) | v0 u, v1 v, v2 relative patch ID, v3 patch ID |

**Geometry:**

| Generation | VGPRs |
|---|---|
| Legacy GS, GFX6 to GFX8 | v0, v1 vertex offsets 0 and 1, v2 primitive ID, v3-v6 vertex offsets 2-5, v7 GS invocation ID |
| GS/NGG, GFX9 to GFX11 | v0 vertex offsets 0 and 1, v1 vertex offsets 2 and 3, v2 primitive ID, v3 invocation ID, v4 vertex offsets 4 and 5 (two offsets per VGPR) |
| NGG, GFX12 | v0 vertex offsets 0-2 (and GS invocation ID in [31:27]), v1 primitive ID, v2 vertex offsets 3-5 |

Packing (ac_nir_lower_intrinsics_to_args.c): on GFX9 to GFX11 each of v0, v1 and v4 holds two 16-bit vertex offsets, the
even-numbered vertex in [15:0] and the odd one in [31:16]. On GFX12 v0 holds vertices 0, 1, 2 as 8-bit indices at bits [7:0],
[16:9] and [25:18], and v2 holds vertices 3, 4, 5 in the same positions. In non-passthrough NGG on GFX9 to GFX11 the three edge
flags of the input primitive arrive in bits 8, 9 and 10 of the invocation ID VGPR (v3).

Triangle strips with adjacency (GFX6 to GFX9 quirk): for odd primitive IDs the hardware supplies the vertices rotated, so Mesa
reads vertex i from index (i + 4) % 6 on GFX6 to GFX8 and, on GFX9, from the VGPR (i + 2) % 3 of the three offset pairs. GFX10
and later deliver them in order.

For NGG passthrough on GFX10/11 v0 holds the ready-made primitive export word (11.6).

**Pixel shader VGPRs.** SPI_PS_INPUT_ENA selects which values the hardware loads; they are packed from v0 in this order, each taking
the given number of VGPRs only when enabled:

| Bit | Value | VGPRs |
|---|---|---|
| 0 | perspective barycentrics at sample (i, j) | 2 |
| 1 | perspective barycentrics at pixel centre | 2 |
| 2 | perspective barycentrics at centroid | 2 |
| 3 | perspective pull-model (1/w, i/w, j/w) | 3 |
| 4 | linear barycentrics at sample | 2 |
| 5 | linear at centre | 2 |
| 6 | linear at centroid | 2 |
| 7 | line stipple texture coordinate | 1 |
| 8-11 | fragment position x, y, z, w (float) | 1 each |
| 12 | front face (float: > 0 means front) | 1 |
| 13 | ancillary: VRS rate x [3:2] and y [5:4], sample ID [11:8], render target layer [28:16] (14 bits on GFX12) | 1 |
| 14 | sample coverage mask | 1 |
| 15 | fixed-point position: x in [15:0], y in [31:16] | 1 |

SPI_PS_INPUT_ADDR has the same bits and says which inputs the shader was compiled to expect in its VGPR layout; ENA says which the
hardware actually loads. A disabled input that ADDR still declares keeps its slot (the shader compiler's "placeholder"). The
hardware requires at least one of the PERSP_*, LINEAR_* or LINE_STIPPLE_TEX enables. RADV turns on LINE_STIPPLE_TEX when none is
set (it loads the fewest VGPRs), except on GFX12, where that bit limits primitive throughput to one shader engine, so it uses a
barycentric enable instead. POS_W_FLOAT also requires one set of perspective barycentrics; RADV adds PERSP_CENTER when needed.
ps_iter_mask for per-sample shading: 1 sample 0xFF, 2 samples 0x55, 4 samples 0x11, 8 samples 0x01 (sample positions mask).

**Compute VGPRs:** v0, v1, v2 = local invocation ID x, y, z (TIDIG_COMP_CNT = number of components minus 1). On GFX11+ the three
are packed into v0: x [9:0], y [19:10], z [29:20]. Task and mesh shaders on GFX11+ use the packed form; earlier mesh shaders use
the vertex layout (vertex ID, two user VGPRs, instance ID).

**Packed system SGPR values:**

| Value | Layout |
|---|---|
| merged_wave_info | ES/LS thread count [7:0], GS/HS thread count [15:8], GS wave ID [23:16], wave index in group [27:24], waves in group [31:28] |
| gs_tg_info (NGG) | ordered wave ID [11:0], vertex count [20:12], primitive count [30:22] |
| CS thread-group info | waves in group [5:0]; wave ID in the group [11:6] (GFX6 to GFX10) or [24:20] (GFX10.3, GFX11); on GFX12 the wave ID is in TTMP8 [29:25] |
| gs_attr_offset (GFX11+) | attribute ring offset in units of 512 bytes in [14:0]; mesh shaders get the Z workgroup ID in the high half |
| tcs_wave_id (GFX11) | [2:0] |
| prim_mask (PS) | parameter base for M0; bit 31 set when the barycentric optimisation is active |
| POPS collision wave ID (PS, GFX9 to GFX10.3) | current wave ID [9:0], newest overlapped wave ID [25:16], packer ID [28] (GFX9) or [29:28] (GFX10+), overlap occurred [31] (README-ISA.md; the 2020 RDNA manuals give wrong positions) |

### 11.3 Program resource registers

RSRC1. The low fields are the same for every stage and generation:

| Field | Meaning |
|---|---|
| VGPRS [5:0] | (VGPRs - 1) / 4 for wave64, (VGPRs - 1) / 8 for wave32 |
| SGPRS [9:6] | (SGPRs - 1) / 8 on GFX6 to GFX9; ignored on GFX10+ (fixed allocation). RADV programs at least the used SGPRs + 5 (2 for the ring offsets, 3 for the scratch wave offset and VCC) |
| PRIORITY [11:10] | wave priority |
| FLOAT_MODE [19:12] | initial MODE round/denorm bits (5.6) |
| PRIV [20] | privileged |

The bits from 21 up differ per stage and generation (checked against the Linux gc_*_sh_mask.h masks; the VS, ES and LS
registers of the older generations follow PS, GS and HS respectively, see GcnShaderIsa.ShaderRegisters.md):

| Bit | PS | GS | HS | Compute |
|---|---|---|---|---|
| 21 | DX10_CLAMP (GFX6-11.5); WG_RR_EN (GFX12) | same | same | same |
| 22 | DEBUG_MODE (GFX6-9, GFX12; absent on GFX10-11.5) | same | same | same |
| 23 | IEEE_MODE (GFX6-11.5); DISABLE_PERF (GFX12) | same | same | same |
| 24 | CU_GROUP_DISABLE | CU_GROUP_ENABLE | CACHE_CTL [26:24] (GFX6-8); MEM_ORDERED (GFX10-11.5) | BULKY |
| 25 | CACHE_CTL [27:25] (GFX6-8); MEM_ORDERED (GFX10-11.5) | CACHE_CTL [27:25] (GFX6-8); MEM_ORDERED (GFX10-11.5) | FWD_PROGRESS (GFX10+) | CDBG_USER (GFX6-9, GFX12) |
| 26 | FWD_PROGRESS (GFX10+) | FWD_PROGRESS (GFX10+) | WGP_MODE (GFX10+) | FP16_OVFL (GFX9+) |
| 27 | LOAD_PROVOKING_VTX (GFX10.3+) | WGP_MODE (GFX10+) | CDBG_USER (GFX6-9, GFX12) | - |
| 28 | CDBG_USER (GFX6-9, GFX12) | CDBG_USER (GFX6-9, GFX12) | LS_VGPR_COMP_CNT [29:28] (GFX9+) | - |
| 29 | FP16_OVFL (GFX9+) | GS_VGPR_COMP_CNT [30:29] (GFX9+) | (in LS_VGPR_COMP_CNT) | WGP_MODE (GFX10+) |
| 30 | - | (in GS_VGPR_COMP_CNT) | FP16_OVFL (GFX9+) | MEM_ORDERED (GFX10+) |
| 31 | - | FP16_OVFL (GFX9+) | - | FWD_PROGRESS (GFX10+) |

Notes:

- GFX12 removes MEM_ORDERED from the graphics stages (bit 25 of PS and GS, bit 24 of HS are empty) but keeps it in compute (bit 30).
  Mesa sets MEM_ORDERED on GFX10 to GFX11.x.
- Mesa sets DX10_CLAMP below GFX11.7. The ES count of the merged GS stage is RSRC2_GS bits 17:16.
- RADV enables WGP_MODE only when the shader uses no LDS (LDS is faster in CU mode), never for PS, and never for NGG above GFX10
  (WGP mode on NGG hung a GFX10.3 APU).

RSRC2 (graphics):

| Field | Meaning |
|---|---|
| SCRATCH_EN [0] | allocate scratch |
| USER_SGPR [5:1] | user SGPR count (low 5 bits); USER_SGPR_MSB adds bit 5 on GFX9+ graphics |
| TRAP_PRESENT [6] | trap handler installed |
| per-stage enables | streamout (SO_EN, SO_BASE0-3_EN, before GFX11), OC_LDS_EN (off-chip tessellation), EXCP_EN, ES_VGPR_COMP_CNT / VGPR_COMP_CNT, LDS_SIZE (HS, GS, PS), SHARED_VGPR_CNT (GFX10, in blocks of 8) |

RSRC2 (compute): SCRATCH_EN [0], USER_SGPR [5:1], TRAP_PRESENT [6] (DYNAMIC_VGPR on GFX12), TGID_X/Y/Z_EN [9:7], TG_SIZE_EN [10],
TIDIG_COMP_CNT [12:11], EXCP_EN_MSB [14:13], LDS_SIZE [23:15], EXCP_EN [30:24], SKIP_USGPR0 [31] (GFX9) or WGP_TAKEOVER (GFX12).
The memory-violation exception is bit 8 of EXCP_EN for graphics and bit 1 of EXCP_EN_MSB for compute.

VGPR_COMP_CNT fields name the last input VGPR the hardware must load (0 = v0 only, 3 = v0 to v3), so a shader that does not need
the later inputs saves initialisation work. RADV's choices:

- Legacy VS (GFX6 to GFX10.3): 3 when the instance ID is needed on GFX10+, 2 for the primitive ID, 1 for the instance ID on
  GFX6 to GFX9, else 0. LS (GFX6 to GFX8): 2 with instance ID, else 1. ES (GFX6 to GFX8): 1 with instance ID, else 0.
- TES (legacy VS or ES): 3 with primitive ID, else 2.
- Merged HS (LS_VGPR_COMP_CNT, GFX9+): GFX9 2 with instance ID else 1; GFX10/10.3 3 with instance ID else 1; GFX11 3 with instance
  ID else 0; GFX12 1 with instance ID else 0.
- Merged GS/NGG (ES_VGPR_COMP_CNT for the vertex part): vertex shader 3 with instance ID on GFX10/11 (1 on GFX9 and GFX12), else 0;
  TES 3 with primitive ID, else 2; mesh 0.
- GS_VGPR_COMP_CNT (GFX9 to GFX11): 3 for the invocation ID, 2 for the primitive ID, 1 when vertex offsets 2/3 are needed, else 0.
  On GFX9 legacy GS, if vertex offsets 4/5 are used the hardware ignores the field and loads v0 to v4. On GFX12: 2 when the
  primitive has 4 or more vertices (offsets 3-5 in v2), 1 for the primitive ID, else 0. Mesh shaders on GFX11+: 0.

LDS is allocated in blocks of 256 bytes on GFX6, 512 bytes on GFX7 to GFX10 and 1024 bytes on GFX10.3 and later; the size is
rounded up to that block. The LDS_SIZE field counts 256-byte units on GFX6, 512-byte units on GFX7 and later, and 1024-byte units
for pixel shaders on GFX11 and later.

RSRC3 (graphics, GFX7 to GFX11.5):

- PS, VS and GS: CU_EN [15:0] (which CUs may run the stage), WAVE_LIMIT [21:16] (max waves per SH, 0x3F = no limit in RADV),
  LOCK_LOW_THRESHOLD [25:22]; GS adds GROUP_FIFO_DEPTH [31:26] on GFX8 and GFX10 to GFX11.5; GFX9 has SIMD_DISABLE [29:26]
  instead; on GFX11 RSRC3_PS replaces LOCK_LOW_THRESHOLD with LDS_GROUP_SIZE [23:22].
- HS uses another layout: WAVE_LIMIT [5:0], LOCK_LOW_THRESHOLD [9:6], GROUP_FIFO_DEPTH [15:10] (SIMD_DISABLE [13:10] on GFX9),
  CU_EN [31:16] (GFX9+).
- GFX12: RSRC3_PS moves to 0xB018 and keeps only CU_EN; RSRC3_GS and RSRC3_HS have no fields left (the limits moved to RSRC4).

RSRC3 (compute, GFX10+): SHARED_VGPR_CNT [3:0], INST_PREF_SIZE ([9:4] on GFX11, [11:4] on GFX12), TRAP_ON_START/END [10]/[11]
(GFX11), GLG_EN [13] (GFX12).

RSRC4 per stage:

| Register | GFX9 | GFX10/10.3 | GFX11/11.5 | GFX12 |
|---|---|---|---|---|
| RSRC4_PS | - | CU_EN [15:0] | CU_EN [15:0], INST_PREF_SIZE [21:16] | WAVE_LIMIT [9:0], LDS_GROUP_SIZE [11:10], INST_PREF_SIZE [23:16] |
| RSRC4_VS | - | CU_EN [15:0] | - | - |
| RSRC4_GS | GROUP_FIFO_DEPTH [6:0], LATE_ALLOC_GS [13:7] | CU_EN [15:0], LATE_ALLOC_GS [22:16] | CU_EN [0], PH/SPI_THROTTLE_EN [14]/[15], LATE_ALLOC_GS [22:16], INST_PREF_SIZE [28:23] | WAVE_LIMIT [9:0], GLG_EN_OVERRIDE [10], GLG_FORCE_DISABLE [11], throttle [15:14], LATE_ALLOC_GS [22:16], INST_PREF_SIZE [30:23] |
| RSRC4_HS | GROUP_FIFO_DEPTH [6:0] | CU_EN [15:0] | CU_EN [15:0], INST_PREF_SIZE [21:16] | WAVE_LIMIT [9:0], GLG bits [11:10], INST_PREF_SIZE [23:16] |

CU_EN in RSRC4 covers the upper CUs (16 and up) that the 16-bit CU_EN of RSRC3 cannot name. LATE_ALLOC_GS (full name
SPI_SHADER_LATE_ALLOC_GS) is how many waves may start before their parameter cache space is allocated. GFX11+ RSRC4 registers
also carry TRAP_ON_START/TRAP_ON_END (GFX11 only) and IMAGE_OP [31].

Compute dispatch also programs COMPUTE_NUM_THREAD_X/Y/Z (workgroup size) and COMPUTE_RESOURCE_LIMITS (waves per SH, thread groups
per CU, CU group count).

Late allocation (VS and NGG on GFX7+): Mesa computes a wave count from the CU count and disables CU0 of each SH for the stage on
some configurations to avoid deadlocks with scratch; it also limits late alloc when NGG culling is on (ac_compute_late_alloc in
ac_shader_util.c).

### 11.4 Scratch size registers

SPI_TMPRING_SIZE (graphics, context register 0x286E8) and COMPUTE_TMPRING_SIZE (0xB860): WAVES [11:0] (how many waves have
scratch in the ring) and WAVESIZE (bytes per wave in units of 1024 bytes, 256 on GFX11+) at [24:12] up to GFX10.3, [26:12] on
GFX11 and [29:12] on GFX12. On GFX11+ WAVES counts per shader engine. Mesa makes the granule count odd (6.5). The register acts
as the scratch ring's descriptor: WAVESIZE must not change while waves use the ring, so Mesa only grows it and switches to a new,
larger scratch buffer instead of shrinking.

### 11.5 Pixel shader outputs

- SPI_SHADER_Z_FORMAT chooses the MRTZ export layout from what the shader writes (depth, stencil, sample mask, alpha-to-coverage
  alpha): ZERO, 32_R, 32_GR, 32_AR or 32_ABGR.
- SPI_SHADER_COL_FORMAT has a 4-bit format per MRT (ZERO, 32_R, 32_GR, 32_AR, FP16_ABGR, UNORM16_ABGR, SNORM16_ABGR, UINT16_ABGR,
  SINT16_ABGR, 32_ABGR). The 16-bit formats use compressed exports (compr=1 before GFX11, packed VGPRs on GFX11+). The CB_SHADER_MASK
  follows: 32_R 0x1, 32_GR 0x3, 32_AR 0x9, all 16-bit formats and 32_ABGR 0xF.
- A pixel shader with no colour or depth outputs must still export with done and vm set on GFX6 to GFX9: a NULL target export
  (target 9) with no channels. From GFX10 on the export can be left out, except when the shader uses discard, POPS, framebuffer
  fetch, dual-source blending or (GFX11) DCC decompression. GFX11+ has no NULL target: such a shader exports MRT0 with no channels
  instead.
- SPI_PS_INPUT_CNTL_n per input: OFFSET (parameter index; 0x20 plus DEFAULT_VAL 0-3 selects a constant (0,0,0,0), (0,0,0,1),
  (1,1,1,0), (1,1,1,1)), FLAT_SHADE, PT_SPRITE_TEX, FP16_INTERP_MODE, ATTR0_VALID/ATTR1_VALID, ROTATE_PC_PTR, PRIM_ATTR (GFX11+,
  per-primitive input).
- SPI_PS_IN_CONTROL: NUM_INTERP, PARAM_GEN, PS_W32_EN (wave32 pixel shader, GFX10+). GFX11 needs PARAM_GEN set when there are no
  inputs but the shader uses LDS (Mesa workaround).

### 11.6 NGG specifics

- The first wave of a group sends GS_ALLOC_REQ with the group's vertex and primitive counts (5.5). If either is 0 both must be 0.
  On GFX10 a group with 0 primitives can hang the GPU: Mesa then allocates 1 vertex and 1 primitive and exports a degenerate
  triangle (vertex indices 0, 0, 0) with a NaN position from lane 0.
- PRIM export (one VGPR per lane): GFX10/11 vertex indices at bits [8:0], [18:10], [28:20], edge flags at bits 9, 19, 29, bit 31 =
  null (culled) primitive. GFX12: vertex indices 8 bits each with a 9-bit stride, at [7:0], [16:9], [25:18], edge flags at bits 8,
  17 and 26, bit 31 null primitive. The export is always this one dword: an NGG primitive has at most three vertices, and Mesa's
  packing (`ac_nir_pack_ngg_prim_exp_arg` in `common/nir/ac_nir_prerast_utils.c`) builds exactly one 32-bit value on every
  generation. The GS input VGPRs of GFX12 (11.2) use the same 9-bit stride with the invocation ID in [31:27]; their vertices 3-5
  are the adjacency inputs of triangles and lines with adjacency, which a shader reads but never exports.
- GE_CNTL / VGT_GS_ONCHIP_CNTL carry the maximum vertices and primitives per subgroup; GFX11 limits PRIM_GRP_SIZE to 252 for
  performance (256 on GFX12).
- Attributes on GFX11+ are written by the NGG shader to the attribute ring with buffer stores; the pixel shader reads them through
  the parameter cache as before.

### 11.7 Workgroup size and wave size

Compute and NGG workgroups are 1 to 1024 threads (NGG: Mesa clamps to 256). Wave32 is selected per stage with the W32_EN bits
(COMPUTE_DISPATCH_INITIATOR.CS_W32_EN, SPI_PS_IN_CONTROL.PS_W32_EN, VGT_SHADER_STAGES_EN for the geometry stages; see the device
docs).

## 14. Interrupts and exceptions

Inside a wave, exceptions and s_trap enter the trap handler (section 8). Toward the kernel the shader core (SQ) raises interrupts
through the interrupt handler ring (IH; see [AmdgpuCore.md](AmdgpuCore.md)) with source ID 239 (SOC15_INTSRC_SQ_INTERRUPT_MSG),
from the SE0SH to SE3SH clients and from GRBM_CP. A wave raises one with s_sendmsg INTERRUPT (message 1, 5.5), passing data in M0.
Memory faults from shader instructions arrive as VM faults instead; with XNACK/retry enabled (GFX9+ compute) the wave is stalled
and replayed after the page fault is handled.

The SQ interrupt carries two context dwords (ctx0, ctx1). amdkfd decodes them as follows.

GFX9 (kfd_int_process_v9.c):

| Field | Position |
|---|---|
| encoding (interrupt type) | ctx0 [27:26]: 0 auto, 1 wave (s_sendmsg), 2 error |
| auto (encoding 0) | ctx0 bits 0-8: thread trace, WLT, thread trace buffer full, register timestamp, command timestamp, host command overflow, host register overflow, immediate overflow, thread trace UTC error |
| wave / error (encoding 1, 2) | SH_ID ctx0 [12], PRIV ctx0 [13], WAVE_ID ctx0 [17:14], SIMD_ID ctx0 [19:18], CU_ID ctx0 [23:20], SE_ID ctx0 [25:24] |
| 24-bit data | ctx0 [11:0], then ctx0 [31:28] as data [15:12], then ctx1 [7:0] as data [23:16] |
| error type (encoding 2) | data [23:20]: 0 EDC_FUE, 1 ILLEGAL_INST, 2 MEMVIOL, 3 EDC_FED |

GFX10 and GFX10.3 (kfd_int_process_v10.c, used by amdkfd for GC 10.1.x and 10.3.x):

| Field | Position |
|---|---|
| encoding | ctx1 [7:6] (same values) |
| auto (encoding 0) | ctx0 bit 0 thread trace, 1 WLT, 2 thread-trace buffer 0 full, 3 buffer 1 full, 7 thread-trace UTC error; SE_ID ctx1 [5:4] |
| wave / error (encoding 1, 2) | data ctx0 [22:0] (23 bits), SA_ID ctx0 [23], PRIV ctx0 [24], WAVE_ID ctx0 [29:25], SIMD_ID ctx0 [31:30], WGP_ID ctx1 [3:0], SE_ID ctx1 [5:4] |
| error type (encoding 2) | ctx0 [22:19] (same type values as GFX9) |
| PRIV set | doorbell ID ctx0 [9:0], trap code ctx0 [18:10]; a CP bad-opcode report carries its error code in ctx0 [25:10] |

GFX11 to GFX12.0 (kfd_int_process_v11.c): encoding in ctx1 [7:6] (same values); data ctx0 [23:0]; SH_ID ctx0 [25], PRIV ctx0
[26], WAVE_ID ctx0 [31:27], SIMD_ID ctx1 [1:0], WGP_ID ctx1 [5:2]; for errors the type is ctx0 [24:21] and the detail ctx0 [20:0].

GFX12.1 (kfd_int_process_v12_1.c): the same layout as GFX11 for the wave fields (data ctx0 [23:0], SA_ID [25], PRIV [26], WAVE_ID
[31:27], SIMD_ID ctx1 [1:0], WGP_ID ctx1 [5:2], encoding ctx1 [7:6]); errors split the detail into detail ctx0 [18:0] and a
memory-violation kind ctx0 [20:19], type ctx0 [24:21]; the auto word moves the thread-trace UTC error to bit 8. With PRIV set the
trap code is ctx0 [23:10] (14 bits) and the doorbell ID [9:0]. GFX9.4.3 and later CDNA parts use a separate class
(event_interrupt_class_v9_4_3) not covered here.

When PRIV is set (the message came from a trap handler, such as the CWSR handler on behalf of the KFD debugger), the data holds a
doorbell ID in [9:0] and a trap code from bit 10 (to bit 18 on GFX9 to GFX12.0), which amdkfd uses to find the queue and signal the
debugger event.

Handling order in amdkfd: filter the IH entry by source and client ID, read the encoding, then decode the auto, wave or error
fields. For illegal-instruction and memory-violation errors, and for wave messages, it signals the process's event with the
24-bit data (and, with PRIV set, a debugger event). The EDC (ECC) error types go to the RAS poison-consumption handler instead.

## 15. Hang detection and recovery

Only the parts that concern shaders are given here; GPU reset itself is in [AmdgpuCore.md](AmdgpuCore.md).

- A shader that never ends (an endless loop, a wait on a counter that never drains) shows up as a job timeout of its ring. Before a
  full reset, amdgpu tries soft recovery (amdgpu_ring_soft_recovery): on GFX9 it writes SQ_CMD (GC offset 0x037B) with CMD = 3
  (KILL), MODE = 1 (broadcast), CHECK_VMID = 1 and VM_ID = the hung job's VMID, under RLC safe mode, which kills every wave of that
  VMID. SQ_CMD fields on GFX9: CMD [2:0] (0 null, 1 set halt, 2 save context, 3 kill, 4 debug, 5 trap, 6 set SPI priority, 7 set
  fatal halt), MODE [6:4] (0 single wave, 1 broadcast, 2 to 4 broadcast to a queue, pipe or ME), CHECK_VMID [7], DATA [11:8],
  WAVE_ID [19:16], SIMD_ID [21:20], QUEUE_ID [26:24], VM_ID [31:28]. Single-wave commands are targeted with GRBM_GFX_INDEX first
  (amdkfd's wave_control_execute does the same for the debugger).
- SQ_CMD on GFX10 to GFX12 (Linux `gc_10_1_0`, `gc_11_0_0`, `gc_12_0_0` offset and sh_mask headers): register 0x111B (base
  index 0) on all three. CMD is 4 bits [3:0], MODE [6:4], CHECK_VMID [7], DATA [11:8], WAVE_ID [20:16] (5 bits), QUEUE_ID
  [26:24], VM_ID [31:28]; there is no SIMD_ID field (the wave is chosen by WAVE_ID within the GRBM_GFX_INDEX target). CMD values
  (`navi10_enum.h`, `soc21_enum.h`): 0 null, 1 set halt, 2 save context, 3 kill, 4 debug (GFX10; "trap after instruction" on
  GFX11+), 5 trap, 6 set SPI priority, 7 set fatal halt, 8 single step. MODE values as on GFX9. On these generations amdgpu has no
  soft recovery through SQ_CMD; only amdkfd writes it, through wave_control_execute (`amdgpu_amdkfd_gfx_v10.c`, `_v10_3.c`,
  `_v11.c`, `_v12.c`).
- amdkfd preempts compute queues through CWSR (8.4). When the scheduler firmware does not finish a preemption within
  queue_preemption_timeout_ms, amdkfd treats the scheduler as hung (kfd_hws_hang) and resets the GPU.
- For post-mortem debugging RADV's hang report (vulkan/tools/radv_debug_hang.c) runs umr to dump the waves (umr reads them through
  SQ_IND_INDEX/SQ_IND_DATA, see GcnShaderIsa.ShaderRegisters.md) and the ring. On GFX8 it can also use the dump of its trap
  handler (8.3), whose TTMP0/1 give the faulting PC (8.2).

## 16. Quirks and workarounds

Hazards (the hardware does not interlock these; the compiler must insert s_nop, s_waitcnt_depctr or other instructions):

GFX6 to GFX9:

| Hazard | Required separation |
|---|---|
| VALU writes an SGPR, then SMRD/SMEM reads it as address (GFX6) | 4 wait states |
| SALU writes a buffer descriptor SGPR, then SMEM uses it (GFX6) | 4 wait states (undocumented; ACO follows LLVM) |
| s_setreg, then s_getreg/s_setreg of the same register | 2 |
| SALU writes M0, then GDS, s_sendmsg, s_ttracedata, or on GFX9 s_movrels/s_movreld, VINTRP, ds_*_addtid, buffer_store_lds_dword or a global/scratch load to LDS | 1 |
| VALU writes EXEC, then DPP | 5 |
| VALU writes a VGPR, then DPP reads it | 2 |
| VALU writes VCC, then v_div_fmas | 4 |
| VALU writes an SGPR, then v_readlane/v_writelane uses it as lane select | 4 |
| VALU writes an SGPR, then a VMEM instruction reads it | 5 |
| store with more than 64 bits of data, then a VALU overwrites the data VGPRs | 1 |
| VINTRP, then v_readlane/v_readfirstlane (GFX6) | 1 |
| s_setreg of MODE.vskip, then a vector instruction | 2 |
| SMEM clause (consecutive SMEM instructions, GFX8+) containing stores or atomics, or, with XNACK on, one whose instructions write a register another instruction of the clause reads | break the clause with any non-SMEM instruction |

GFX10 / GFX10.3 (several are GFX10.1 only):

| Hazard | Workaround |
|---|---|
| floating-point atomic then a denormal-mode change | 3 wait states |
| VMEM, FLAT or DS reads an SGPR (or EXEC, M0), then a SALU/SMEM writes it (VMEMtoScalarWriteHazard) | any VALU or a vmcnt/lgkmcnt/vscnt(0) wait in between, else s_waitcnt_depctr 0xFFE3 |
| v_cmpx then v_permlane (VcmpxPermlaneHazard) | v_mov_b32 v0, v0 in between |
| a non-VALU instruction reads EXEC, then a VALU writes EXEC (VcmpxExecWARHazard) | a VALU that writes an SGPR in between, else s_waitcnt_depctr 0xFFFE |
| SMEM reads an SGPR, then a VALU writes it (SMEMtoVectorWriteHazard) | a non-SOPP SALU with a destination or lgkmcnt(0) in between, else s_mov_b32 null, 0 |
| VMEM/global/scratch, branch, DS, or DS, branch, VMEM (LdsBranchVmemWARHazard), even when the first is a load | s_waitcnt_vscnt null, 0 (nothing else mitigates it) |
| NSA image instruction (4+ dwords) right after a SALU write of EXEC (GFX10 and GFX10.3) | s_nop |
| NSA image instruction then MUBUF with offset bits 1-2 set (NSAToVMEMBug) | s_nop |
| NSA after v_writelane | s_nop |
| a branch whose encoded offset (simm16) is exactly 0x3F misbehaves (GFX10) | insert an s_nop after the branch so the offset changes |
| FLAT (segment 0) instructions with a non-zero offset (FlatSegmentOffsetBug) | use offset 0 |
| NSA addresses beyond 5 VGPRs on GFX10.1 (one extra dword) | Mesa limits NSA size |

GFX11 and GFX12:

| Hazard | Workaround |
|---|---|
| s_sendmsg DEALLOC_VGPRS directly after another instruction | s_nop 0 before it (ACO, undocumented hazard) |
| v_cmpx (VOPC writing EXEC) then v_permlane16/x16/64 (VcmpxPermlaneHazard) | v_nop (GFX10 needs a v_mov instead, see above) |
| VALU reads a VGPR written by a transcendental op with fewer than 6 VALU or 2 transcendental instructions in between (GFX11, not 11.5) | s_waitcnt_depctr 0x0FFF |
| VALU partial forwarding (before GFX12) | s_waitcnt_depctr va_vdst = 0 |
| wave64, GFX11: a VALU reads an SGPR as a lane mask, then SALU or VALU writes it, then SALU or VALU reads it (VALUMaskWriteHazard) | depctr 0xFFFE after a SALU write, 0xF1FF after a non-VCC VALU write, 0xFFFD after a VCC write |
| GFX12: a VALU reads an SGPR, then SALU or VALU writes it, then SALU or VALU reads it (VALUReadSGPRHazard; ACO tracks a SALU write for 10 SALU or 11 VALU instructions) | depctr sa_sdst = 0 (0xFFFE) after the SALU write; va_sdst = 0 (0xF1FF) or va_vcc = 0 (0xFFFD) after a VALU write |
| LDSDIR after VMEM that reads the same VGPR | depctr 0xFFE3 (GFX11) or LDSDIR wait_vsrc = 0 (GFX12) |
| a WMMA directly after another WMMA (no VALU between) reads the first one's result as matrix A or B (or the third source of the sparse form) | v_nop |
| GFX11.5 export priority: NGG and PS waves must raise priority | s_setprio 2 at the start; after the last export s_setprio 0, s_waitcnt_expcnt 0, two s_nop, s_setprio 2 |

Other quirks:

- GFX6 Tahiti, Pitcairn and Cape Verde: an MRT or MRTZ export must have channel enable bit 0 set even if the shader writes no red
  channel (hardware bug).
- Tonga and Iceland (GFX8) have the SGPR init bug: the SGPR count must be programmed as the fixed maximum (96).
- 16-bank LDS (Kabini, Stoney) needs the alternative 16-bit interpolation sequence (6.4).
- GFX8 (except Stoney) stores 16-bit image data unpacked (one component per VGPR) for D16 instructions.
- Merged LS+HS on GFX9/10: when the HS thread count is 0 the hardware loads LS VGPRs starting at v0 ("LS VGPR init bug").
- GFX9 global/scratch instructions cannot use negative immediate offsets together with saddr.
- GFX10 NGG with every primitive culled hangs unless one degenerate primitive is exported (11.6).
- GFX10: v_mac_legacy_f32 exists again (as on GFX6/7) and v_fmac_legacy_f32 exists on GFX10.3 to GFX11 only.
- GFX11 pixel shaders with no inputs but LDS use need SPI_PS_IN_CONTROL.PARAM_GEN.
- The instruction prefetcher reads up to 3 cache lines past the end of a shader on GFX10+, so uploads must be padded (10.2).
- s_inst_prefetch may hang GFX10 (Navi 1x); ACO only uses it on GFX10.3 to GFX11.
- GFX6/GFX7: an SMEM instruction can corrupt VCCZ; the fix is to wait for the SMEM and then rewrite VCC (README-ISA.md notes
  that ACO does not apply it). A MUBUF access with an SGPR offset does not get address clamping; use a VGPR offset instead.
- GFX10: an s_buffer_load right after an s_buffer_store to the same address returns wrong data unless lgkmcnt(0) is waited for
  (an s_nop does not help). The DLC bit must not be set on stores or atomics (they always bypass L1); doing so can hang or
  corrupt rendering. LdsMisalignedBug: misaligned multi-dword FLAT accesses in WGP mode must be split (ACO avoids FLAT there).
- GFX11: unused lanes of a VMEM or DS destination VGPR must not be read or written until the load has completed.
- GFX10+ legacy VS and NGG: with NO_PC_EXPORT set (no parameter exports), rasterization and even PS waves can start as soon as the
  position export with done is seen, so a vertex shader's memory stores must be waited for before that export.

Mesa's README-ISA.md also corrects the AMD manuals in places that matter to an emulator or assembler: v_sad_u32 uses the unsigned
distance of its operands; the s_bfe_* instructions do write SCC; v_bcnt_u32_b32 takes two operands and adds the second; only bits
1:0 of v_alignbyte_b32's third operand are used; v_cvt_pk_u8_f32 saturates and uses the f32 rounding mode; an SMEM store without
an immediate offset takes its offset from M0; the GFX8 manual lists wrong opcodes for image_atomic_swap/cmpswap/add/sub (the Vega
manual's are right, and the opcode tables follow them); the Vega VINTRP prefix is 0b110101, not the documented 0b110010; the
RDNA VOP1-to-VOP3 offset is 0x180, not 0x140; v_mac_legacy_f32 is not really present on GFX9; DPP on integer subrev and shift
opcodes applies to src1, not src0; GFX11 v_pk_fmac_f16 does not work with DPP; on GFX9 A16 also makes derivatives 16-bit, while
GFX10+ has separate A16 and G16; GFX7+ workgroups can use 64 KiB of LDS (GFX6 32 KiB of the CU's 64 KiB).

## 17. Kernel-to-user interface

- The kernel driver does not compile, check or patch shaders. User-mode drivers (RADV, radeonsi, other compilers) put the binary
  in a buffer object, map it into the GPU VM and program PGM_LO/HI and the RSRC registers through command buffers.
- The kernel programs SH_MEM_CONFIG and SH_MEM_BASES (flat apertures) per VMID at init, the trap handler and CWSR areas for
  compute queues (amdkfd), and enables XNACK/retry per process where supported.
- Shader-visible addresses: the user-mode driver must place shaders where the 32-bit "address32_hi" window it programs into
  PGM_HI and uses in the shader covers them (RADV and radeonsi use a 4 GiB window for shaders and descriptors).
- Debuggers read wave state through SQ_IND_INDEX/SQ_IND_DATA (indexes in GcnShaderIsa.ShaderRegisters.md) via the kernel's
  debugfs or KFD debug API.

## 18. Implementation checklist

For a shader compiler/assembler and a driver binding shaders on these GPUs:

1. Pick the opcode column from the GFX level (section 1) and encode each format with the per-generation layouts of 5.2. Use
   GcnShaderIsa.Opcodes.md for opcode numbers; treat "-" as "not available". Instructions ACO never emits are in
   GcnShaderIsa.LlvmOpcodes.md, and the CDNA matrix instructions in GcnShaderIsa.CdnaMatrix.md (5.8). For GFX12.5 and GFX13 use
   GcnShaderIsa.Gfx125Gfx13.md and the layout changes of 5.9 (VOPD3, 64-bit literals, cache fill size, indexed resources, and
   on GFX12.5 the VGPR MSBs in MODE, which must be zero at every function entry and branch target).
2. Map registers to operand numbers (5.1), swapping M0 and NULL for GFX10 and earlier, and using TTMP base 108 on GFX9+ and 112
   before.
3. Prefer inline constants, then one literal; check that the format can take a literal on the generation.
4. Track counters per 3.3 and emit s_waitcnt (GFX6-GFX11) or s_wait_* (GFX12 and later) before every use of a memory result;
   use the packing of 5.4. On GFX12.5 also wait for xcnt = 0 before flat and global atomics (5.9.8).
5. Run a hazard pass with the tables of section 16 for the target generation (and of 5.8 on CDNA), and pair VOPD halves only
   under the rules of 5.2.3.
6. Lay out the binary (10.2): code, s_code_end padding, constant data; record relocations; pad the upload for prefetch and align
   to 256 bytes.
7. Compute RSRC1/RSRC2/RSRC3/RSRC4 (11.3) from the register counts, scratch, LDS and enabled inputs, and the VGPR_COMP_CNT and
   SPI_PS_INPUT_ENA/ADDR values for the stage.
8. Lay out user SGPRs (descriptor table pointers, push constants, draw parameters) from s0 (s8 for merged stages) and program
   SPI_SHADER_USER_DATA_*.
9. Program scratch: TMPRING_SIZE, the scratch base for the stage, FLAT_SCRATCH init in the shader where flat/scratch instructions
   are used.
10. Program PS input control, Z/colour export formats and CB_SHADER_MASK; NGG ge_cntl and alloc limits; compute thread counts and
    resource limits.
11. Install a trap handler only when debugging; otherwise leave TRAP_PRESENT clear.
12. Verify with Mesa's own disassembler output (RADV_DEBUG=shaders, AMD_DEBUG) on a real chip of each generation you support.

## 19. Open gaps

AMD's published ISA manuals (Southern Islands to RDNA 4, CDNA 1 to 4) could not be fetched from this environment as PDFs; only
the HTML rendering of the Vega manual was read, and only for LDS_DIRECT. The document otherwise rests on Mesa, Linux, LLVM, PAL
and AMD's matrix-core lab notes. The remaining gaps, by kind:

No public source:

- What the GFX13 indexed-resource operand selects (5.9.3): LLVM encodes `rsrcidx(sN)` and `rsrcidx(vN)` but says nothing of the
  table the index points into, its base register, its stride or bounds checking. Searched: LLVM (`AMDGPUMCCodeEmitter.cpp`,
  `AMDGPUAsmParser.cpp`, `SIRegisterInfo.td`, `docs/AMDGPUUsage.md`, the gfx13 MC tests), Mesa (ACO and RADV GFX13 paths, which
  do not emit it; `registers/gfx13.json` as summarised in Navi4x.Gfx13Registers.md), Linux (no GFX13 driver in the tree).
  Experiment: on a GFX13 chip, place distinct descriptors at candidate strides after a candidate heap base (a new SPI/COMPUTE
  user register or a descriptor-heap register, if the register database names one) and see which one an indexed load uses.
- GFX13 flat apertures and SH_MEM_* programming: there is no GFX13 kernel driver in the Linux tree, and Mesa does not program
  them. LLVM says only that GFX13 has globally addressable scratch (no src_private_base). Read SH_MEM_BASES and
  SH_MEM_CONFIG on a GFX13 chip once a driver exists.
- The names of the four flag bits [127:124] of the GFX12.5 buffer descriptor (5.9.1): LLVM sets them from the flags argument
  of `llvm.amdgcn.make.buffer.rsrc` without naming them, Mesa has no GFX12.1 descriptor code and Linux builds no buffer
  descriptors. Reading them as SWIZZLE_ENABLE, OOB_SELECT and TYPE, as on GFX13, is marked unverified. Searched: LLVM
  `SIISelLowering.cpp`, `docs/AMDGPUUsage.md`; Mesa `registers/` (no gfx12.1 file), `common/ac_descriptors.c`.

Not needed by a driver or compiler (no compiler emits them; leaving them unused is safe):

- The marketing names of GFX12.5 (gfx1250, gfx1251, gfx1250-strict), gfx1260 and GFX13 (gfx1310), and of the GFX11.7 chips
  (gfx1170 to gfx1172): LLVM gives "TBA", Mesa and Linux none. Searched: Mesa `amd_family.c`/`ac_gpu_info.c`, Linux
  `amdgpu_discovery.c`, `kfd_device.c`, LLVM `AMDGPUUsage.md`. A driver identifies the chip by its GC IP version (section 1), so
  it does not need the names.

- The lane pattern of each ds_swizzle FFT value (5.2.4): the encoding is known (LLVM); the meaning is in the pseudo-code of the
  ISA manuals' DS_SWIZZLE_B32 entry, which could not be read (the Vega manual's HTML text describes the instruction in one line).
  Searched: Mesa, LLVM (`SIDefines.h`, the asm parser and MC tests), the LLVM review of the FFT/rotate patch, the Vega manual's
  HTML text. Neither ACO nor LLVM's code generator uses FFT mode. Experiment if wanted: run ds_swizzle with each FFT value 0-31 on
  lane IDs and record the source lane.
- What GFX12 atomic th bit 2 ("cascade") does (5.7): LLVM names it only; neither ACO nor LLVM's code generator sets it.
- The behaviour of `v_cmps*`/`v_cmpsx*` (GFX6/7), `s_cbranch_cdbg*` and `s_setkill` (GcnShaderIsa.LlvmOpcodes.md): known only
  by name and encoding; they are debugger and signalling variants that no compiler emits.

Needs a hardware test (documented behaviour recorded, not confirmed on a chip):

- The LDS_DIRECT M0 layout (5.1) comes from the GFX9 manual; that GFX6-8 and GFX10 use the same layout, and what data types 6
  and 7 do, is unverified. Set M0 to known LDS offsets and types and read through LDS_DIRECT on each generation. (ACO does not use
  LDS_DIRECT.)
- The GFX10 VOP3 opcodes of v_interp_p1_f32/p2_f32/mov_f32: LLVM 0x200-0x202, ACO 0x270-0x272 (5.2.3). Run both encodings on a
  GFX10 chip and see which one interpolates.
- FLAT_SCRATCH_HI [31:16] (6.5): ACO writes 0xFFFF and LLVM writes 0 there; both work, so the bits are evidently ignored.
  Confirm by a scratch access with each value.
- Wave launch state of M0 and of registers beyond the declared inputs (7): documented as undefined (LLVM's initial-state tables
  omit them). Read them at shader entry on each generation if a value is ever relied on.
- s_getreg of hardware register 4 on GFX11 (5.6): ACO's trap handler reads it as HW_ID, but the GFX11 register headers define no
  register at index 4 (GFX10.1 and GFX10.3 define HW_ID_LEGACY there) and LLVM no longer accepts it from GFX10. Read it on a GFX11
  chip.
- The rotate and FFT ds_swizzle modes on GFX8 (Mesa's README-ISA.md says they work; LLVM's assembler rejects them).
- The MFMA cbsz/abid/blgp effects (5.8) come from AMD's lab notes rather than the CDNA ISA manuals; check them with AMD's matrix
  instruction calculator or a run on an MI-series chip.
- GFX12.5 and GFX13 encodings (5.9, GcnShaderIsa.Gfx125Gfx13.md) come only from LLVM's assembler and code generator; no chip
  of either level was available. In particular: the end of the GFX12.1 private aperture (section 9: Linux records 2^57 bytes
  from 0x1000_0000_0000_0000 while SH_MEM_BASES.PRIVATE_BASE holds only address bits [63:58]; issue flat loads at
  0x1200_0000_0000_0000 and 0x13ff_ffff_ffff_fff0 and see whether they reach scratch or fault as global addresses), that the
  hardware has already applied an s_set_vgpr_msb that follows the trapping VALU instruction (inferred from the Linux trap
  handler's fix-up, 5.9.5), that s_set_vgpr_msb waits for xcnt = 0 (LLVM's assumption), that gfx1250 drops an s_set_vgpr_msb
  placed directly after an s_setreg of MODE (LLVM inserts s_nop), that GFX13 treats cache fill size 3 as 64 bytes and ignores the field on stores, and that s_wait_xcnt 0
  before a flat or global atomic keeps it atomic across an XNACK replay. Each needs a run on the chip.
- Nothing in this document has been checked on hardware or by TheoryCraftOS code; no encoder exists in the project yet.
