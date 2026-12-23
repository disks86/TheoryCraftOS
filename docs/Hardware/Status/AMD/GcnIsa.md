# AMD GCN/RDNA shader ISA (GFX6 to GFX13): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/AMD/GcnIsa` (manifest `Driver.unit`, name `AmdIsa`, namespace `hardware::amd_isa`) is a
library unit: it registers no driver of its own (no `register` line) and is linked by the AMD device-family units of wave 2
(SouthernSeaIslands, VolcanicIslandsPolaris, Vega, Navi1x to Navi4x), which call it to encode, check and lay out shader code and to
compute the SPI/COMPUTE register values that describe a shader. It offers `IShaderBackend` (`AmdIsaShaderBackend`) for vertex and
fragment programs on GFX6 to GFX12: its own TGSI compiler (`AmdIsaTgsiCompiler`, on the unit's assembler, with the unit's wait and hazard
passes run on the compiled code) and, on x86-64, the GFX8 and GFX11/GFX11.5 compilers that were in the tree; and the trap-handler,
aperture, SQ interrupt and SQ_CMD values the family units program. It is written from
[docs/Hardware/AMD/GcnShaderIsa.md](../../AMD/GcnShaderIsa.md) and its five companion tables. It is built for every architecture
(`arch: all`). **Nothing in it has run on hardware**: every encoding is checked against the document's layouts, against hand-worked
values, and (GFX8, GFX11) against the encodings LLVM's assembler produced for the existing in-tree encoders (`tests/GcnIsaFixtures.inc`,
`tests/Rdna3IsaFixtures.inc`), through those encoders. The memory, export and matrix formats of GFX12, GFX12.5, GFX13 and CDNA are
also checked against encodings from LLVM's MC tests, used as data (AmdIsaMemoryTest names each one).

Implementation pass 3 of the second series (the earlier work stands): every item of the checklist below is implemented and tested, or
recorded under "Open gaps" with its cause.

## Gap list against the existing code (contract section 2.2, row "EXISTING")

The tree already had two ISA encoders and compilers, which stay where they are and are not changed:

| Existing | What it covers | What it lacks against the document |
|---|---|---|
| `AMD/Gcn/GcnIsa` (`gcn::Code`, `GcnOpcodes.inc`) | GFX8 only: SOP1/2/K/C/P, SMEM (GFX8 form), VOP1/2/C/3 (+VOP3b), VINTRP, EXP, MUBUF (subset), MIMG (subset) | GFX6/7/9/10+ encodings; SDWA, DPP; VOP3P; DS, MTBUF, FLAT/GLOBAL/SCRATCH; opsel; operand rules per generation (M0/NULL swap, TTMP base); a decoder; hazards; waits beyond s_waitcnt GFX8 |
| `AMD/Gcn/GcnCompiler`, `GcnEmu`, `TgsiParse` | TGSI to GFX8 VS/PS (an own ABI), an emulator for that subset | every other generation; compute, geometry, tessellation stages; `IShaderBackend` |
| `AMD/Rdna3/Rdna3Isa` (`rdna3::Code`, `Rdna3Opcodes.inc`) | GFX11 wave32 subset: SOP*, SMEM, VOP1/2/C/3, VOP3b, VINTERP, LDSDIR, EXP, MUBUF, MIMG, GLOBAL | GFX10, GFX11.7, GFX12, GFX12.5, GFX13; VOP3P, VOPD, DPP; DS; a decoder; hazards; GFX12 waits |
| `AMD/Rdna3/Rdna3Compiler`, `Rdna3Emu` | TGSI to GFX11 NGG VS / PS | every other generation; `IShaderBackend` |

The unit therefore adds a generation-independent instruction model (opcode tables for all levels, operands, an assembler and decoder
for every format and level), the rules around code (waits, hazards, VOPD pairing, binary layout) and the register programming of
sections 6 to 15, and a TGSI compiler on its own assembler for the generations the existing compilers do not cover (C56). The
existing compilers are offered through `IShaderBackend` by adapters in the unit (GFX8: `gcn::compile_tgsi`, GFX11: `rdna3::compile_tgsi`),
as `Common/ShaderBackend.hpp` describes.

## Checklist (bring-up order)

Identification and tables

- [x] C1 Opcode tables generated from the four companions (`generate_opcodes.py` -> `AmdIsaOpcodes.inc`): ten opcode columns, ACO
  names, LLVM-only rows, the GFX12.5/GFX13 columns joined by GFX12 opcode, MTBUF as full VBUFFER numbers, VSAMPLE marked, VOPD/VOPD3 X/Y
  lists, the LLVM "Disagreements" applied, the 87 CDNA matrix opcodes (section 1, 5.8, 5.9, 18 item 1)
- [x] C2 GFX level, CDNA variant, chip quirks; target from GC IP version (GFX9+) and from the chip (GFX6-8); opcode column and encoding
  family per level (section 1)
- [x] C3 Register-file and memory limits per level: waves per SIMD, SGPR/VGPR counts and granules, LDS size and granules, scratch
  granule, wave sizes (3.2, 6.5, 11.3, 5.9.1)

Operands and constants

- [x] C4 Operand number space per level: SGPRs, VCC, TTMP base 108/112, TBA/TMA, M0/NULL swap, FLAT_SCRATCH, XNACK_MASK, apertures
  235-238, POPS 239, flat scratch base 230/231, LDS_DIRECT, VCCZ/EXECZ/SCC, literals 255/254; encode and decode (5.1, 5.9.7, 18 item 2)
- [x] C5 Inline constants: integers -16..64, floats in 16/32/64-bit form, 1/(2*pi) from GFX8; smallest constant operand with 32- and
  64-bit literal rules (5.1, 5.3, 5.9.6, 18 item 3)
- [x] C6 Packed 16-bit constants for VOP3P (f16, bf16, i16; opsel_hi replication; GFX11+ VOP2 v_pk_fmac_f16) (5.3)

Assembler, scalar

- [x] C7 SOP2, SOP1, SOPC, SOPK (with s_setreg_imm32_b32's literal), SOPP; branches with forward patching (5.2.1)
- [x] C8 SMEM in its four families (SMRD GFX6/7 with the GFX7 literal offset, GFX8/9 with soe, GFX10/11 glc/dlc positions, GFX12 cpol
  with nv and scale_offset on GFX12.5/13) (5.2.2)

Assembler, vector ALU

- [x] C9 VOP1, VOP2 (with madmk/madak/fmamk/fmaak K), VOPC, literal rules per level, true16 high halves (5.2.3, 5.1)
- [x] C10 VOP3 in three families, VOP3b (scalar second result), promotion offsets (VOP1 +0x180/+0x140, VOP2 +0x100, VOPC +0, VINTRP
  +0x270/+0x200), unused sources, opsel, literals from GFX10, DPP on VOP3 from GFX11 (5.2.3)
- [x] C11 VOP3P GFX9 and GFX10+ prefixes, opsel/opsel_hi/neg_lo/neg_hi (5.2.3)
- [x] C12 DPP16 (all control values with their generation limits), DPP8 (with fetch-inactive), SDWA (selects, sext, SGPR sources on
  GFX9+, VOPC sdst) (5.2.4)
- [x] C13 GFX12.5 VGPR MSBs: s_set_vgpr_msb packing (new and previous value), operand checking against the MSBs in force (5.9.5)
- [x] C14 VOPD (two-dword, shared literal / K) and VOPD3 (three-dword, negate bits, bitop2 truth table, f64 destination overlap) encodings
  (5.2.3, 5.9.4)
- [x] C15 VOPD pairing rules 1-5 per level (`vopd_check`), including the GFX11.0/11.5 parity interlock, the GFX11.7/12 v_mov rule, the GFX12
  shared read, scalar-value counting with VCC and K, the GFX12.5 MSB rule (through the assembler's MSB check) and VOPD3's unpaired
  destinations (5.2.3, 5.9.4; 18 item 5). Rule 6 is structural (the API has no modifier fields); rule 7 (swap commutable sources) is
  the caller's retry
- [x] C16 CDNA VOP3P-MAI encoding (acc_cd, abid, cbsz, blgp, acc bits), gfx950 VOP3PX scaled MFMA, the AGPR acc bit of memory formats
  (5.8)
- [x] C17 64-bit literals (operand 254) in SOP1/SOP2/SOPC/VOP1/VOP2/VOPC on GFX12.5 and GFX13, refused in VOP3-like formats (5.9.6;
  the document's `s_mov_b64` example is a test)
- [x] C17a gfx1251: its nine added VOP3P instructions (generated `kGfx1251Opcodes`, encodable only with `kQuirkGfx1251`)
- [x] C17b gfx1251 DPALU_DPP: DPP16 row_share on 64-bit VALU and 32-bit multiplies (Gfx125Gfx13.md, "Instructions added by gfx1251")

Assembler, memory and other formats

- [x] C18 DS (both opcode/gds placements; read2/write2 offsets; acc bit on CDNA) (5.2.6)
- [x] C19 MUBUF GFX6-11 (every field per family incl. GFX10 opcode bit 7), MTBUF (format field, opcode split on GFX10, slc placement),
  GFX12 VBUFFER (typed/untyped, cpol, nv, cache fill size on GFX13, rsrc as SGPR number) (5.2.7)
- [x] C20 MIMG GFX6-11 (dim, NSA dwords and limits, a16/d16/r128 per family), GFX12 VIMAGE and VSAMPLE (5.2.8)
- [x] C21 FLAT/GLOBAL/SCRATCH GFX7-11 (segment, offsets per level, saddr none, sve) and GFX12 VFLAT (nv, scale_offset, cache fill size)
  (5.2.9, 5.9.2)
- [x] C22 EXP (prefix per level, vm/compr/row_en, targets 0-63 with their generation limits) (5.2.10)
- [x] C23 VINTRP (prefix per level), VINTRP 16-bit VOP3 form, VINTERP and LDSDIR (with wait fields) (5.2.5)
- [x] C24 GFX13 indexed resources (`rsrcidx(sN)`, `rsrcidx(vN)`) and the GFX12.5 VOP3PX2 scaled WMMA (5.9.2, 5.9.3)
- [x] C25 Cache-policy helpers: glc/slc/dlc meanings per level for coherent and non-temporal accesses, GFX12 scope/th including the
  GFX12.5 prefetch values (5.7, 5.9.2)

Decoder

- [x] C26 Instruction length and format/opcode identification for every format and level (literals, DPP/SDWA/DPP8, NSA, 64-bit
  literals, three-dword GFX12 formats); used as the validator in front of code upload, with truncation and bit-flip tests
  (`decode_instruction`, `validate_code`; the upload paths that call it belong to the wave 2 family units and to C57)

Encodings of waits, messages and hardware registers

- [x] C27 s_waitcnt packing and decoding per level (GFX6-8, GFX9, GFX10, GFX11), s_waitcnt_vscnt, GFX12 s_wait_* with the combined
  loadcnt/storecnt + dscnt forms, GFX12.5 xcnt, asynccnt/tensorcnt (`emit_wait`; 5.4, 5.9.8)
- [x] C28 s_waitcnt_depctr / s_wait_alu fields, s_delay_alu (id0, skip, id1), s_nop wait states (5.4)
- [x] C29 s_sendmsg IDs per level (GS op and stream, GS_ALLOC_REQ M0, SYSMSG ops), s_sendmsg_rtn per level, s_wait_event bit per level
  (5.5, 5.9.7)
- [x] C30 s_getreg/s_setreg immediates and the hardware register IDs per level (including gfx9.4), MODE fields (FLOAT_MODE byte, bits,
  GFX12.5 MSBs), s_round_mode / s_denorm_mode immediates, GPR_ALLOC / LDS_ALLOC fields, HW_ID (GFX9 / legacy) and HW_ID1 decoding
  (5.6, 5.9.5). HW_ID2 decoding: only ME_ID's offset is given (open gap)

Code generation rules

- [x] C31 Wait-counter tracker: which instruction increments which counter (3.3), out-of-order SMEM, FLAT on two counters, GFX12 split
  counters, xcnt before atomics on GFX12.5 (6.2, 18 item 4)
- [x] C32 Hazard pass GFX6-9 (section 16 first table)
- [x] C33 Hazard pass GFX10/10.3 (second table, incl. the branch offset 0x3F bug, FlatSegmentOffsetBug, NSA limits)
- [x] C34 Hazard pass GFX11/12 (third table, incl. VALUMaskWriteHazard, VALUReadSGPRHazard, transcendental, DEALLOC_VGPRS, WMMA,
  GFX11.5 export priority)
- [x] C35 CDNA matrix hazards (5.8 table, DMFMABetweenVALUWriteVMEMRead)
- [x] C36 GFX12.5 VGPR-MSB rules: zero at function entry and branch targets, s_nop before s_set_vgpr_msb after an s_setreg of MODE
  (5.9.5)
- [x] C37 Divergent control flow helpers (saveexec, execz skip, restore) for wave32/wave64 (6.3)

Binary layout and upload

- [x] C38 Code blob: loop alignment with s_nop, s_inst_prefetch on GFX10.3-11 only, s_code_end markers, constant data, relocation list
  (10.2)
- [x] C39 Upload size padding for the prefetcher, 256-byte alignment, INST_PREF_SIZE (10.2)
- [x] C40 Binary statistics header and the LLVM config-register decoding (10.3)

Register programming (sections 6 to 11)

- [x] C41 Shader register tables generated from GcnShaderIsa.ShaderRegisters.md (`generate_registers.py` -> `AmdIsaRegisterNames.inc`,
  `AmdIsaRegisterTables.inc`: 103 registers, 241 generation groups, 1353 fields, 760 enumerated values; `RegisterBuilder` refuses a
  field the level lacks or a value that does not fit)
- [x] C42 RSRC1 (VGPR/SGPR fields, FLOAT_MODE, per-stage high bits per level), RSRC2 graphics and compute, RSRC3/RSRC4 per stage and
  level (11.3, 5.9.9)
- [x] C43 VGPR_COMP_CNT choices per stage/level, SPI_PS_INPUT_ENA/ADDR packing and the PS input VGPR layout, the barycentric
  requirement (11.2, 11.3)
- [x] C44 Program address registers per stage/level, PGM_LO/HI from an address with the 256-byte and address32_hi rules (10.1)
- [x] C45 Scratch: TMPRING_SIZE (WAVES, WAVESIZE odd granules, ring size from the topology, grow-only update), scratch base registers
  per level, FLAT_SCRATCH setup kind per level with the init SGPR pair, the offset values and the prologue code (GFX8, GFX9, GFX10/10.3)
  (6.5, 11.4). The MUBUF scratch descriptor is built under C54 (its word-3 fields are not in this document)
- [x] C46 Wave launch state: system SGPR layout per stage and level (merged stages s0-s7, CS workgroup IDs, GFX12 TTMP IDs), packed
  values (merged_wave_info, gs_tg_info, thread-group info, gs_attr_offset, POPS, NGG PRIM export word, GS vertex offsets per level),
  packed work-item IDs (7, 11.2, 11.6)
- [x] C47 Pixel shader outputs: SPI_SHADER_Z_FORMAT, COL_FORMAT, CB_SHADER_MASK, the NULL/MRT0 empty export rule, SPI_PS_INPUT_CNTL,
  SPI_PS_IN_CONTROL (11.5)
- [x] C48 NGG: GS_ALLOC_REQ M0, the GFX10 zero-primitive workaround, PRIM_GRP_SIZE limits, workgroup and wave-size rules (11.6, 11.7)

Firmware, memory, interrupts, recovery

- [x] C49 Trap handler registers: per-stage TBA/TMA (GFX6-8, through the register database where it names the register), SQ_SHADER_TBA/TMA
  per VMID with TRAP_EN (GFX9+), the CWSR TBA/TMA placement, and the code that reads TMA per level (8.1)
- [x] C50 Trap entry decoding: TTMP0/TTMP1 per level, faulting PC with pc_rewind; RADV debug-trap dump layout and a bounds-checked view of
  a dump, with truncation and bit-flip tests (8.2, 8.3)
- [x] C51 Flat apertures and SH_MEM_BASES / SH_MEM_CONFIG values per level and owner (amdgpu, amdkfd), the amdkfd init value, the
  register offsets, FLAT address routing, GFX12.1 layout, private address conversion for GFX12.5/13 (9, 5.9.7). GFX13 apertures and
  GFX6-8 SH_MEM_CONFIG are open gaps
- [x] C52 SQ interrupt context decoding (GFX9, GFX10/10.3, GFX11-12.0, GFX12.1) and amdkfd's action per kind (14)
- [x] C53 SQ_CMD encoding and decoding per level (kill by VMID for soft recovery, halt, trap, single step; GRBM_GFX_INDEX targeting) (15)
- [x] C54 Buffer descriptor builders where the ISA document defines them: the MUBUF scratch descriptor (6.5; word-3 positions from
  the family documents, recorded as such), the GFX12.5 45-bit NumRecords
  layout, the GFX13 five-dword format word (5.9.1, 5.9.3, 6.5)

Upper interface

- [x] C55 `IShaderBackend` for GFX8 and GFX11/GFX11.5 over the existing compilers (adapters), with ShaderMetadata target words named in
  the unit's header (`AmdIsaShaderBackend.hpp`); x86-64 image only until R1 (the compilers use floating point)
- [x] C56 `IShaderBackend` compilers for GFX6/7, GFX9, GFX10/10.3, GFX11.7, GFX12 from the parsed TGSI, on this unit's assembler
  (`AmdIsaTgsiCompiler.hpp/.cpp`): one compiler with two ABIs, legacy (GFX6-10.3: VS + PS, wave64, VINTRP, 32_ABGR exports) and NGG
  (GFX11-12: NGG VS with GS_ALLOC_REQ, the PRIM export and the attribute ring, PS with LDSDIR + VINTERP and FP16_ABGR exports, wave32,
  the GFX11.5 export priority, the GFX12 split counters); it also serves GFX8 and GFX11/11.5 on images without the old compilers. It uses
  no floating point (immediates are bit patterns), so it builds for every architecture. GFX12.5/13 compute is an open gap (the parsed
  TGSI form has no compute stage: R2), as is GFX13 graphics (no launch state in the document)
- [x] C57 Self-check of compiled code: the decoder validates every compiled program (the backend refuses one it rejects), and the
  unit's compiler runs the wait pass (`compute_waits`, waits become instructions) and the hazard pass (`compute_hazards`, the fixes
  emitted in front of their instructions, `fix_branch_offset_bug` on GFX10/10.3) on its own instruction descriptions. AmdIsaCompilerTest
  runs the GFX8 output on the GFX8 emulator and the GFX11 and GFX11.5 output on the RDNA3 emulator, which stops on a missing wait, against
  the old compilers' output for the same programs

Wrap-up

- [x] C58 Every open gap of section 19 and every assumption recorded below with its cause; integration requests written (R1-R4)
- [x] C59 Concurrency: several threads using the unit at once (AmdIsaThreadTest), also run under TSan (contract 7.3); every function
  that returns an `Optional` or a `bool` result is `[[nodiscard]]`

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| 1, 5.8 and 5.9 opcode tables, companions | `generate_opcodes.py`, `AmdIsaOpcodes.inc`, `AmdIsaOpcodes.hpp` | AmdIsaOpcodeTest | complete |
| 1 identification, 3.2 limits | `AmdIsaGeneration.hpp/.cpp` | AmdIsaOpcodeTest | complete |
| 5.1, 5.3 operands and constants | `AmdIsaOperands.hpp/.cpp` | AmdIsaOperandTest | complete |
| 5.2.1-5.2.4, 5.9.4-5.9.6 assembler (scalar, SMEM, VALU, VOPD, VOPD3) | `AmdIsaAssembler.hpp/.cpp` | AmdIsaAssemblerTest | complete for C7-C17a |
| 5.2.5-5.2.10, 5.8, 5.9.2, 5.9.3 memory, export, interpolation, matrix formats; gfx1251 DPALU_DPP | `AmdIsaMemory.cpp` (methods of `AmdIsaAssembler`) | AmdIsaMemoryTest | complete (C16, C17b, C18-C24) |
| 5.2, 5.8, 5.9 instruction length and identification, code validation | `AmdIsaDecoder.hpp/.cpp` | AmdIsaDecoderTest | complete (C26) |
| 5.7, 5.9.2 cache policy | `AmdIsaCachePolicy.hpp/.cpp` | AmdIsaMemoryTest | complete (C25) |
| 5.4-5.6, 5.9.7, 5.9.8 control immediates | `AmdIsaControl.hpp/.cpp` | AmdIsaControlTest | complete (C27-C30) |
| 3.3, 6.2, 16, 5.8, 18 wait counters and hazards; GFX10 branch offset bug; GFX11.5 export priority | `AmdIsaSchedule.hpp/.cpp` | AmdIsaScheduleTest | complete (C31-C35) |
| 5.9.5 VGPR-MSB rules | `AmdIsaAssembler.cpp` (branches, labels, calls, s_setreg tracking) | AmdIsaControlFlowTest | complete (C36) |
| 6.3 divergent control flow | `AmdIsaControlFlow.hpp/.cpp` | AmdIsaControlFlowTest | complete (C37) |
| 10.2, 10.3 code blob, upload, statistics, config registers | `AmdIsaBinary.hpp/.cpp` | AmdIsaBinaryTest | complete (C38-C40) |
| GcnShaderIsa.ShaderRegisters.md register database | `generate_registers.py`, `AmdIsaRegisterNames.inc`, `AmdIsaRegisterTables.inc`, `AmdIsaRegisters.hpp/.cpp` | AmdIsaRegisterTest | complete (C41) |
| 10.1, 11.1, 11.3, 5.9.9 program binding: PGM_LO/HI, RSRC1-4, user data, merged-stage pointers, VGPR_COMP_CNT | `AmdIsaProgram.hpp/.cpp` | AmdIsaRegisterTest | complete (C42, C44, the VGPR_COMP_CNT part of C43) |
| 6.5, 11.4 scratch | `AmdIsaScratch.hpp/.cpp` | AmdIsaShaderStateTest | complete (C45 without the descriptor) |
| 11.2, 11.5 pixel shader inputs and outputs | `AmdIsaPixelState.hpp/.cpp` | AmdIsaShaderStateTest | complete (C43, C47) |
| 7, 11.2, 11.6, 11.7 launch state, packed values, NGG, workgroups | `AmdIsaLaunchState.hpp/.cpp` | AmdIsaShaderStateTest | complete (C46, C48) |
| 8.1 to 8.3 trap handler: TBA/TMA per stage and per VMID, CWSR area, TMA read, TTMP decoding, RADV trap dump | `AmdIsaTrap.hpp/.cpp`, `AmdIsaGcRegisters.hpp` | AmdIsaFirmwareTest | complete (C49, C50); GFX11.7, GFX12.5, GFX13 per-VMID registers and GFX12.5/13 TTMP layout not given |
| 9, 5.9.7 apertures, SH_MEM_BASES / SH_MEM_CONFIG, private addresses | `AmdIsaApertures.hpp/.cpp` | AmdIsaAddressTest | complete (C51) except GFX13 and GFX6-8 SH_MEM_CONFIG (open gaps) |
| 14, 15 SQ interrupts, SQ_CMD | `AmdIsaSq.hpp/.cpp` | AmdIsaFirmwareTest | complete (C52, C53); gfx942/gfx950 interrupts and GFX11.7 SQ_CMD not given |
| 6.5, 5.9.1, 5.9.3 scratch, GFX12.5 and GFX13 buffer descriptors | `AmdIsaDescriptors.hpp/.cpp` | AmdIsaAddressTest | complete (C54) |
| Upper interface: `IShaderBackend` (DriverArchitecture.md 4.4) | `AmdIsaShaderBackend.hpp/.cpp` | AmdIsaBackendTest, AmdIsaThreadTest (concurrent use) | complete: GFX8 and GFX11/11.5 through the existing compilers on x86-64 (C55), GFX6-12 through the unit's compiler (C56); GFX12.5, GFX13 and CDNA refused |
| 5, 6.3, 6.4, 7, 11.2, 11.5, 11.6, 16 TGSI compiler (VS/PS, legacy and NGG ABIs), wait and hazard passes on its code | `AmdIsaTgsiCompiler.hpp/.cpp` | AmdIsaCompilerTest | complete (C56, C57) for the stages of the parsed TGSI form |

## Never run on hardware

No AMD GPU is driven by this unit yet: it is a library used by the wave 2 family units. The encodings are checked against the document
and, for GFX8 and GFX11, against LLVM's encodings through the existing encoders; QEMU has no AMD GPU model.

## Open gaps

| Gap | Cause |
|---|---|
| VOP3 form of v_cmp: the document (5.2.3) lists v_cmp among the instructions with the scalar destination in w0 [14:8]; LLVM's encodings in the tree (`tests/GcnIsaFixtures.inc`, `tests/Rdna3IsaFixtures.inc`) put it in [7:0] | The document's sentence is ambiguous; the unit follows LLVM's encodings (a VOPC promoted to VOP3 takes its SGPR destination as `dst`), and keeps [14:8] for the VOP3b instructions (carry-out, v_div_scale, v_mad_*64) |
| Unused VOP3/VOP3P source fields | The document gives "inline 0 (128)" for GFX10+ (ACO); LLVM writes 0 on every level (`tests/Rdna3IsaFixtures.inc`: `v_mul_hi_u32 v1, v2, s3` = 0xD72D0001, 0x00000702). The unit writes 0, as LLVM; the field is not read |
| s_waitcnt bits 15:12 on GFX6-8 and 13:12 on GFX9 | The unit sets them as 5.4 asks (ACO); LLVM leaves them clear (`tests/GcnIsaFixtures.inc`: `s_waitcnt vmcnt(0)` = 0xBF8C0F70). Both are accepted by the hardware the in-tree compilers ran on |
| s_wait_event immediates | The document gives the bits and says GFX11 and GFX12 have opposite senses; `wait_event_imm` reads GFX11 bit 0 as DONT_WAIT_EXPORT_READY (0 waits) and GFX12 bit 1 as EXPORT_READY (2 waits) |
| GPR_ALLOC VGPR_SIZE on GFX12.5 and GFX13 | 5.6 gives offset 12 width 8 for "GFX11 and GFX12" only; `gpr_alloc_vgpr_size` returns width 0 there |
| GPR_ALLOC SGPR_SIZE on GFX6/7 and GFX10+ | Given for GFX8/9 only; width 0 elsewhere |
| HW_ID2 fields | 5.6 names the fields but gives only ME_ID's offset (8); not decoded |
| Literals in VOPD3, bank rules for VOPD3 | 5.9.4 gives no literal field or bank rule for VOPD3; the unit refuses literals there and checks only the destination overlap and the MSBs. Section 16's VOPD3 hazards (VOPD3F64OPYSrcHazard, VOPD3OPYSGPRPairHazard) belong to the hazard pass (C34) |
| VOPD wave size | VOPD is wave32 only (5.2.3); the assembler does not know the wave size, so the caller must not emit VOPD in wave64 code |
| 1/(2*pi) as a 64-bit inline constant | The document gives only the f32 and f16 values; the unit uses the IEEE double of the same constant (0x3FC45F306DC9C882) |
| Float inline constants for 16-bit integer operands of non-packed instructions | Defined by the document only for packed math; `inline_constant` offers integers only for 16-bit integer operands |
| Sign or zero extension of a 32-bit literal for a 64-bit integer operand | Not in the document; `constant_operand` uses a 32-bit literal only for 0 to 0x7FFFFFFF, where both readings agree, and a 64-bit literal (GFX12.5/13) otherwise |
| SDWA with SGPR sources | The document gives the src0_sgpr/src1_sgpr bits without generations; the unit allows them from GFX9 (as LLVM does) |
| Waves per SIMD of GFX11.7, GFX12.5, GFX13 | Not in table 3.2; taken as 16 like GFX12 |
| GC IP versions of the CDNA cores | Section 1 names CDNA by LLVM target, not GC IP; `cdna_target()` builds them explicitly |
| The constant-bus limit (scalar operands per VALU instruction) | Not in the document; the assembler does not check it |
| v_accvgpr_read/write encoding | 5.8 names the instructions but not their fields; taken from LLVM's MC tests (`mai.s`): plain VOP3P with opsel_hi = 7 (w0 [14], w1 [28:27]), the AGPR implied by the opcode |
| gfx908 MFMA register kinds | 5.8 gives acc_cd without generations; LLVM's gfx908 encodings have no acc_cd (destination and srcC are always AGPRs) while the src0/src1 acc bits exist. The unit refuses VGPR destinations on gfx908 |
| gfx908 memory instructions with AGPRs | The acc bit of DS/MUBUF/FLAT is a gfx90a+ feature in LLVM (`gfx90a_ldst_acc.s`); the unit refuses AGPR data on gfx908. On gfx90a the acc bit takes the place of tfe, so tfe with AGPR data is refused |
| VOP3PX2 (scaled WMMA) matrix-B format bits | 5.9.3 names matrix_b_fmt without its positions; taken from LLVM's gfx1250 encodings: bit 78 = fmt[2], bit 124 = fmt[1], bit 123 = fmt[0]. The unused src2 of the scale dword pair is inline 0 (128), as LLVM writes |
| CDNA packed f32 (v_pk_fma_f32, v_pk_mul_f32, v_pk_add_f32, v_pk_mov_b32) | Not rows of the VOP3P companion table; encoded by the explicit `CdnaPackedF32` opcodes 0x30-0x33 of 5.8 (gfx90a+). v_pk_mov_b32's operand rules are not given and it is refused |
| MTBUF addr64 on GFX6/7 | 5.2.7 does not give its position in MTBUF; refused (MUBUF addr64 is supported) |
| MTBUF data/number format split before GFX10 | The document gives a 7-bit format field; the unit takes the raw 7-bit value and leaves dfmt/nfmt packing to the caller |
| GFX12 unused image address fields | Written 0 (LLVM's gfx12 encodings), not NULL |
| EXP on GFX13 | The generated table has no GFX13 cell for EXP; the document says EXP is absent only on GFX12.5, so the level check allows GFX13 with the GFX12 layout |
| EXP PARAM targets on GFX11+ | Parameters go through attribute rings from GFX11 (5.2.10); the unit refuses PARAM targets there, and the NULL target, which GFX11 has no use for |
| FLAT/GLOBAL/SCRATCH offsets on GFX9 | FLAT 0..4095 (unsigned), GLOBAL/SCRATCH 13-bit signed; a negative offset with an SGPR base is refused (the GFX9 negative-offset bug). Global and scratch are refused before GFX9 although the generated table has ACO GFX8 cells |
| SCRATCH with both an SGPR and a VGPR address before GFX11 | 5.2.9 gives sve from GFX11 only; before it the unit takes one of the two and refuses both |
| VINTRP in VOP3 form, abs/neg | The VOP3 abs/neg bits are applied to the VOP3 source slots (src0 = the VGPR, src2 = the 16-bit source); inferred from the VOP3 layout, not stated |
| gfx1251 DPALU_DPP instruction list | Gfx125Gfx13.md lists the instructions only by the tests that show them; the unit allows DPP16 row_share (0x150-0x15F) on v_cvt_f64_f32/i32/u32, v_mov_b64 and the twelve VOP3 instructions of that list, and nothing else |
| v_fmamk_f64 / v_fmaak_f64 K width | The companion lists the opcodes only; LLVM's GFX13 encodings write K as a 64-bit literal (12-byte instruction). `vop2_k` takes a 64-bit K for them, `vop2` now refuses every K instruction, and the decoder counts two literal dwords |
| GFX11 MIMG NSA length | GFX11 has a single NSA bit; the decoder takes it as one extra dword, which holds every address the assembler's GFX11 NSA limit allows. A longer NSA form, if one exists, is not in the document |
| What the decoder checks | Format, opcode on the level (with gfx1251's additions and the CDNA matrix rows), length, the source operand numbers of the scalar and vector ALU formats (literal rules per level), the DPP16 control, SDWA selects and the layout-selecting fields (segment, NSA count, DS acc bit, scale pairs). Destination fields, memory operand fields and modifiers are not validated: the document gives no reserved values for them |
| Duplicate mnemonics across tables | GFX6/7 list some VOP2/VOPC instructions among the VOP3 rows as well (v_bcnt_u32_b32, v_cmpsx_*); a VOP3 encoding of them decodes to the VOP3 row, which has the same name and number |
| Cache-policy choices | `cache_policy` follows 5.7 and 5.9.2: loads glc when coherent beyond the CU, GFX10 dlc for device/system, stores glc only on GFX6 and GFX10 (device), atomics with return glc, non-temporal slc (+ dlc on GFX11); GFX12 th/scope values from the tables. Combinations the document marks invalid (store LastUse, atomic HT/LU, non-regular scalar hints before GFX12, scalar coherence on GFX6/7) return no policy |
| VALU partial-forwarding hazard condition (GFX11) | The document names the hazard but not its condition; taken from LLVM's GCNHazardRecognizer (wave64, two or more VGPR sources, an exec write by SALU between VALU writes) and applied as a superset: on GFX11 to GFX11.7 wave64, `compute_hazards` inserts va_vdst=0 before any VALU with two or more distinct VGPR sources that comes 1 to 7 VALUs after a SALU write of EXEC which followed a VALU write, without checking which VGPRs those VALUs wrote |
| VALUMaskWriteHazard / VALUReadSGPRHazard levels | The document lists both under "GFX11/12"; following LLVM, the mask hazard is applied to GFX11 to GFX11.7 wave64 and the SGPR-read hazard to GFX12 only (not GFX12.5) |
| GFX10 hazards on GFX10.3 | Section 16 says several GFX10 hazards are GFX10.1 only without naming them; the pass applies the whole table to GFX10 and GFX10.3 (conservative) |
| GFX12 FLAT counters | FLAT is taken to count on both loadcnt/storecnt and dscnt on GFX12 as on earlier levels (vm and lgkm); the document does not restate it for the split counters |
| Mixed event kinds on one counter | When instructions that complete out of order with each other (SMEM and LDS, sendmsg) are pending on one counter, the tracker waits for 0 instead of a count |
| Wait and hazard state across blocks | The wait tracker drains every counter at a branch, branch target or indirect jump; the hazard pass merges state over branch targets (to a fixed point, 64 rounds at most, then NotConverged) and treats a `kEntry` instruction as an unknown predecessor (worst case) |
| SMEM as a reader of VALU-written SGPRs | The tables give VMEM/VALU readers; the pass also counts SMEM (conservative) |
| CDNA matrix table details | A non-XDL writer feeding a DGEMM srcC uses the XDL value; f8f6f4 MFMAs (passes not given) are treated as XDL with 16 passes; SMFMAC as XDL |
| NSA hazards | "4 or more dwords" taken as two or more NSA dwords; NSA-to-VMEM applied to every NSA instruction. FlatSegmentOffsetBug and the NSA length limit are enforced by the assembler (C20, C21), not the hazard pass |
| VGPR MSBs after s_setreg of MODE | Any s_setreg_b32 of MODE makes the MSBs unknown (the assembler then refuses high VGPRs until s_set_vgpr_msb); s_setreg_imm32_b32 keeps them known when its range covers MODE [19:12] and records the written value. "MSB before byte" uses the last known values. LDSDIR and VINTERP are refused on GFX12.5 by the hazard pass |
| LDSDIR WAR tracking | The set of VGPRs read by a pending LDSDIR is cleared only by depctr vm_vsrc=0 or a full vm drain; the VALU mask read set only by va_ssrc=0 |
| Loop alignment rule | 10.2 says ACO aligns "small loops"; `emit_loop_alignment` pads only when the padding makes the loop span fewer 64-byte lines, and emits s_inst_prefetch for loops of 2 or 3 aligned lines on GFX10.3 to GFX11.7 |
| Statistics header layout | 10.3 lists RADV's fields but not their layout; the unit defines its own 48-byte little-endian header (magic "AISA", version 1) with a strict parser, not RADV's on-disk format |
| Config-register decoding | 10.3 gives the VGPR/SGPR formulas; the unit also reads FLOAT_MODE, SCRATCH_EN, the compute LDS_SIZE and TMPRING_SIZE.WAVESIZE from the pairs; unknown registers are counted, not refused |
| Register database levels | GcnShaderIsa.ShaderRegisters.md covers GFX6 to GFX12 only: register programming on GFX11.7 and GFX13, and graphics on GFX12.5, returns NotOnLevel. GFX12.5 compute uses the GFX12 layout with the differences of 5.9.9 |
| USER_SGPR limit | 7 says USER_SGPR plus USER_SGPR_MSB gives "up to 32" on GFX9+ graphics; the unit refuses 33 to 63 although the two fields could encode them |
| Barycentric enable on GFX12 | 11.2 says RADV uses "a barycentric enable" instead of LINE_STIPPLE_TEX on GFX12 without naming it; `ps_inputs_for` adds PERSP_CENTER, the one it adds for POS_W_FLOAT |
| "A set of perspective barycentrics" for POS_W_FLOAT | Any of the four PERSP_* enables (including the pull model) is taken to satisfy it |
| SPI_PS_INPUT_CNTL count | The companion lists SPI_PS_INPUT_CNTL_0 only; the unit allows indices 0-31 at 4-byte steps (OFFSET and NUM_INTERP both count up to 32) |
| SPI_SHADER_GS_OUT_CONFIG_PS (GFX12) | The companion gives the field widths but not whether VS_EXPORT_COUNT/PRIM_EXPORT_COUNT are counts or counts minus 1; the unit writes the caller's raw values |
| GFX11 PARAM_GEN workaround | 11.5 says "GFX11"; the unit applies it to GFX11 and GFX11.5 (same family). GFX10.3 has no PARAM_GEN field and refuses it |
| SPI_SHADER_Z_FORMAT choice | 11.5 names the layouts, not the rule; `z_export_format` picks the smallest layout covering the written MRTZ channels (R depth, G stencil, B sample mask, A alpha; 5.2.10) |
| CB_SHADER_MASK address | Not in the register companion; `build_ps_output_registers` returns the value for the device unit to write |
| Graphics scratch base registers (GFX11+) | 6.5 places them after SPI_TMPRING_SIZE (0x286EC, 0x286F0) without naming them; they are written with no ShaderReg |
| WAVESIZE change rule | 11.4 says WAVESIZE must not change while waves use the ring; `tmpring_can_update_in_place` accepts the same WAVESIZE with an equal or larger WAVES only |
| FLAT_SCRATCH on GFX7 | 5.1 says it is "encoded differently" on GFX6/7 without the encoding; `emit_flat_scratch_init` returns NotOnLevel for GFX7 (the values and the init SGPR are still computed) |
| FLAT_SCRATCH init pair contents (GFX7/8) | 6.5 gives where the pair sits and what FLAT_SCRATCH must hold, not which init SGPR holds what; the GFX8 prologue takes the wave's offset from the aperture base and the per-lane size in SGPRs the caller names |
| Merged-stage s5 and fixed slots | The merged stages list s5 as the scratch offset (GFX9-10.3) whether or not SCRATCH_EN is set (11.2 gives it as a fixed slot); the other stages list it only with SCRATCH_EN (7: "for each feature enabled") |
| Provoking vertex SGPR | 11.2 lists it for PS without a level; the unit ties it to LOAD_PROVOKING_VTX, which exists from GFX10.3 |
| ES VGPRs (GFX6-8) and the vertex part of GFX9/GFX12 merged GS | Not in the VGPR table; taken from the VGPR_COMP_CNT choices of 11.3 (vertex ID, then instance ID). The vertex part of a GFX12 merged GS starts at v3, after its three GS VGPRs (11.2 gives v5 for GFX9-11 only) |
| GS VGPR v4 (vertex offsets 4/5, GFX9-11) | GS_VGPR_COMP_CNT reaches v3; the layout keeps v4 as the fifth GS input in every case (the vertex part starts at v5), and 11.3's GFX9 note says the hardware loads it when offsets 4/5 are used |
| Packed work-item IDs on GFX12.5 and GFX13 | Section 7 lists GFX11 to GFX12 (LLVM); 11.2 says "GFX11+". The unit packs on every level from GFX11 |
| NGG levels | The PRIM export, GS_ALLOC_REQ counts and subgroup limits are given for GFX10 to GFX12; GFX11.7 takes the GFX11 rules, GFX12.5 (no graphics) and GFX13 (no data) are refused. PRIM_GRP_SIZE on GFX10/10.3 is not given and is taken as the NGG workgroup clamp (256); GFX11.7 has no limit given (empty) |
| GFX10 zero-primitive workaround | Applied to GFX10 only (11.6 says GFX10); the NaN written to the position is the quiet NaN 0x7FC00000 (the document says only "NaN"). A group with vertices but no primitives allocates 0/0 (or 1/1 on GFX10), as "if either is 0 both must be 0" requires |
| CDNA trap and SQ registers | The CDNA cores (GFX9 encoding) take the GFX9 SQ_SHADER_TBA/TMA, SH_MEM_* and SQ_CMD offsets and values; the document gives them for "GFX9" without singling out gfx908 to gfx950. Their SQ interrupts are decoded for gfx908/gfx90a only: gfx942/gfx950 (GC 9.4.3+) use another class the document does not cover, and `decode_sq_interrupt` returns nothing for them |
| Per-VMID TBA/TMA on GFX11.7, GFX12.5, GFX13 | 8.1 gives offsets for GFX9, GFX10 and "GFX11/12" only; `trap_vmid_registers` returns NotOnLevel for the three levels. GFX6-8 per-stage TBA/TMA: the high words are written although the GFX6-8 VA is 40 bits (address >> 40 is 0 for every valid address); addresses up to 2^48 are accepted because the registers hold 48 bits |
| TTMP layout on GFX12.5 and GFX13 | 8.2 gives GFX6 to GFX11.x and GFX12; `decode_trap_entry` returns nothing for GFX12.5 and GFX13 rather than guess. On GFX12 the faulting PC is not recoverable (no pc_rewind): `has_rewind` is false and `faulting_pc` is the return PC |
| RADV trap dump array sizes | 8.3 says "up to 256 VGPRs"; the unit takes ACO's layout as a fixed structure (108 SGPRs, 256 x 64 VGPR dwords, 16384 LDS dwords at fixed offsets, 132076 bytes after TMA + 16), so a dump view refuses a shorter area. The handler is built for GFX8 to GFX12; the register order of GFX11.7 is taken as GFX8-11's |
| GFX7/GFX8 SH_MEM_BASES | Section 9 gives the aperture addresses (private 4 GiB above shared) and that both fields are address >> 48; `sh_mem_bases` writes the same top 16 bits in both fields (0x2000_2000) and refuses any other layout. How GFX7/8 hardware derives the private aperture's 4 GiB offset is not stated |
| SH_MEM_CONFIG on GFX6 to GFX8, GFX11.7, GFX13 | GFX7/8 SH_MEM_CONFIG carries MTYPE fields whose values are the family units' (VolcanicIslandsPolaris.md 7); GFX11.7 and GFX13 are not given. `sh_mem_config` returns nothing for them |
| SH_MEM_CONFIG ADDRESS_MODE on GFX9 | Vega.md says ADDRESS_MODE 1 = 64-bit; Linux's `vega10_enum.h` (read to resolve the conflict) has SH_MEM_ADDRESS_MODE_64 = 0, and Vega's golden value (0x1000) has bit 0 clear. The unit writes 0 (64-bit) with ALIGNMENT_MODE [4:3] = 3 and RETRY_DISABLE [12] from noretry. The GFX10 to GFX12 positions (ALIGNMENT_MODE [3:2], INITIAL_INST_PREFETCH [15:14]) come from the family register lists (Navi1x/Navi3x/Navi4x KernelRegisters) and give Navi1x's 0x0000C00C |
| amdkfd init SH_MEM_BASES | Given as 0x6000 \| 0x6000 << 16 for GFX9 (section 9), GFX8 (VolcanicIslandsPolaris.md) and GFX10 (Navi1x.md, Navi2x "as GFX10"); `sh_mem_bases_kfd_init` covers GFX8 to GFX10.3 only |
| GFX13 apertures | Section 19: no source; `flat_apertures`, `sh_mem_bases`, `sh_mem_config` and the register offsets return nothing on GFX13. `gpu_va_bits` is not given for GFX13 either |
| GFX12.1 private aperture end | Section 19: Linux records 2^57 bytes while PRIVATE_BASE holds bits [63:58]; `classify_flat_address` uses the 2^57 size. Needs a hardware test |
| SQ interrupt auto causes on GFX11 to GFX12.0 | 14 gives the auto bits for GFX9, GFX10 and (as a change) GFX12.1; GFX11-12.0 are taken to have GFX10's (thread-trace UTC error at bit 7), which 12.1's "moves ... to bit 8" implies. SE_ID is given for GFX9 and GFX10/10.3 only. GFX11.7 is decoded with the GFX11 layout (the document's "GFX11 to GFX12.0") |
| SQ_CMD levels | 15 gives GFX9 and GFX10 to GFX12; GFX12.5 uses the same register and fields from Navi4x.Gc121Registers.md. GFX6-8, GFX11.7 and GFX13 return NotOnLevel. RLC safe mode around the GFX9 soft-recovery write is the family unit's |
| MUBUF scratch descriptor fields | 6.5 lists ADD_TID_ENABLE, the index stride, element size 4 (GFX6-8), raw OOB checking (GFX10+) and SWIZZLE_ENABLE; the positions and encodings come from the family register lists: INDEX_STRIDE 3 = 64 and 2 = 32 (Navi3x.md: 2 = 32 elements), ELEMENT_SIZE 1 = 4 bytes (inferred from VolcanicIslandsPolaris.md's scratch SH_STATIC_MEM_CONFIG), RESOURCE_LEVEL = 1 on GFX10/10.3 ("must be 1"), and the two-bit GFX11/12 SWIZZLE_ENABLE = 1 for 4-byte elements (Navi3x.md gives 3 = 16 bytes; 1 = 4 bytes is the power-of-two reading, unverified). DST_SEL and the data format stay 0 (untyped access; the format must be 0 with ADD_TID_ENABLE). GFX12.5 and GFX13 have no MUBUF scratch descriptor in the documents (NotOnLevel) |
| GFX12.5 descriptor flag bits | 5.9.1: LLVM does not name [127:124]; `gfx125_buffer_descriptor` takes the four bits raw. GFX13 base bits [56:48] are not named by Mesa: the GFX13 builder refuses a base above 2^48 |
| Shader backend images | gcn::compile_tgsi and rdna3::compile_tgsi use floating point (TGSI immediates as floats) and do not build in the AArch64 kernel (checked with its flags); the RISC-V and LoongArch images do not link them. `AmdIsaShaderBackend` uses them on x86-64 (or where TCOS_AMD_TGSI_COMPILERS is defined, R1) for GFX8 and GFX11/11.5, so the code those levels get on x86-64 is unchanged; everywhere else those levels go through the unit's compiler, with its own ABIs (a family unit must read `kTargetAbi`). Every host test that links the whole unit also links those compilers |
| Shader backend metadata | The old compilers report no depth export (`writes_depth` false for them); the unit's compiler reports MRTZ, SPI_SHADER_COL_FORMAT, SPI_SHADER_Z_FORMAT and VGPR_COMP_CNT in target words 11-13 (0 for the old compilers). `options.standalone = false` is refused (every compiler ends with s_endpgm); `target_revision` is ignored (the backend object is made for one target). The GFX8 compiler takes no colour-target count. ShaderLink locations: vertex inputs are their attribute index when fetched, vertex outputs their parameter, fragment inputs their parameter slot, COLOR[n] the MRT n |
| TGSI compiler: stages | The parsed TGSI form (`gcn::TgsiShader`) has vertex and fragment programs only: no compute, geometry, tessellation, loops, subroutines or system values beyond VERTEXID, INSTANCEID, POSITION and FACE. GFX12.5 (compute only, 5.9.1) and compute on GFX13 therefore have no compiler (`tgsi_compiler_serves` is false, the backend returns Unsupported): the parser needs compute declarations first (R2). GFX13 graphics is refused as well: the document gives no GFX13 shader launch state (section 7, 11.2) |
| TGSI compiler: constant bus | The limit on scalar operands per VALU instruction is not in the document; the compiler keeps the strictest one on every level (one SGPR or literal, the same value twice counting once), and literals in VOP3 only from GFX10 (5.2.3); other operands go through a VGPR |
| TGSI compiler: SGPR limits | s0-s103 on GFX6/7, s0-s101 on GFX8/9 (102-105 are FLAT_SCRATCH and XNACK_MASK, 5.1), s0-s105 from GFX10, and no more than `limits().max_sgprs_per_wave`; 256 VGPRs. A program that needs more is refused with TooLarge (no spilling: the parsed form has 32 temporaries at most) |
| TGSI compiler: NGG vertex shader | The hardware's EXEC at NGG wave start is not stated; the code sets EXEC to every lane first (the in-tree GFX11 compiler saw one lane on Strix Halo). GS_ALLOC_REQ is sent from the subgroup's first wave (merged_wave_info [27:24] = 0) with the counts of gs_tg_info, as 11.6 requires (the old GFX11 compiler does not send it; its device programs the counts otherwise). The attribute ring V# is a user-SGPR input (s[12:15]) the family unit builds (its word-1/word-3 fields are the family document's), stored to by the lanes below the ES count rounded up to 8 at index wave * 32 + lane and soffset gs_attr_offset [14:0] * 512, with a store-counter wait before POS0 (16) |
| TGSI compiler: GFX12 NGG inputs | 11.2 gives the GFX9-11 merged-GS VGPRs; for GFX12 the GS inputs v0 (vertex indices 0-2 at the PRIM export positions [7:0], [16:9], [25:18], invocation in [31:27]), v1 (primitive ID), v2 and the vertex part from v3 were confirmed in RADV's shader-argument setup (read to resolve the gap, not copied). The PRIM export word is v0 & 0x03FDFEFF (indices only, no edge flags, not null) |
| TGSI compiler: pixel inputs | POSITION: x, y, z from POS_X/Y/Z_FLOAT, w = 1 / POS_W_FLOAT (TGSI's fragment position holds 1/w; the hardware gives w). FACE: +1.0 where FRONT_FACE is positive, else -1.0, (y, z, w) = (0, 0, 1). Flat inputs: VINTRP mov from P0 (GFX6-10.3), v_interp_p10 with i = 0 (GFX11+). The NGG pixel shader interpolates in whole quad mode always (lds_param_load spreads P0/P10/P20 over the quad, 6.4) and the legacy one when the body samples textures |
| TGSI compiler: outputs | PSIZE (and any second position) is not exported: the channel layout of the POS1 misc vector is not in the document. Colour exports are 32_ABGR (legacy) or FP16_ABGR (NGG, what the 8-bit targets of the in-tree GFX11 path need), reported in kTargetColorFormat; depth is MRTZ with 32_R from POSITION.z. A pixel shader without colour or depth exports what `empty_ps_export` gives (NULL before GFX10 or with discard, MRT0 enable 0 on GFX11+) |
| TGSI compiler: GFX11.5 export priority | 16 says "after the last export"; the NGG vertex shader runs the sequence after the PRIM export and after the POS0 export (a wave without vertex lanes ends after the first), so a wave with both lowers and restores its priority twice |
| TGSI compiler: descriptors | More than eight fetched vertex attributes, or more than four samplers, share one set of descriptor SGPRs, each fetch or sample waiting for the previous one (the explicit wait is in the code); a cube array takes TEX only (its fourth coordinate is the layer: no room for a bias or lod in the parsed form) |
| GFX8 emulator and 1/(2 pi) | The in-tree GFX8 emulator (`GcnEmu`) does not accept the inline constant 0xF8 (1/(2 pi), which GFX8 has, 5.2.3), so the SIN/COS case runs on the RDNA3 emulator only (R3) |
| ds_swizzle FFT and rotate modes (section 19) | The lane pattern of each FFT value is not in any readable source; the assembler takes the raw offset and no code in the unit emits FFT or rotate mode (on GFX8 LLVM rejects them) |
| GFX12 atomic th bit 2, "cascade" (section 19) | Named by LLVM only; `kThAtomicCascade` exists but `cache_policy` never sets it |
| FLAT_SCRATCH_HI [31:16] (section 19) | ACO writes 0xFFFF, LLVM 0; the unit's GFX9+ prologue writes the high word of the 64-bit scratch base (with the carry), as LLVM, so the bits hold the address's own bits. Needs a hardware test |
| Launch state of M0 and of registers beyond the inputs (section 19) | Undefined; nothing in the unit relies on it (the compiler sets M0 before every VINTRP, LDSDIR and s_sendmsg) |
| s_getreg of hardware register 4 on GFX11 (section 19) | `decode_hw_id` reads the GFX6-9 / HW_ID_LEGACY layout; whether GFX11 has a register there needs a hardware read |
| Chip names of GFX11.7, GFX12.5, GFX13 (section 19) | Not given anywhere; the unit identifies chips by GC IP version, and the backend names GFX11.7 "AMD GFX11.7" |
| CS thread-group info on GFX11.7 | 11.2 gives the wave ID at [24:20] for GFX10.3 and GFX11; the unit uses it for the whole GFX11 family |
## Integration requests

### R1: link the GFX8 and GFX11 TGSI compilers into the RISC-V and LoongArch images (optional since C56)
- File: cmake/riscv64.cmake and cmake/loongarch64.cmake (the kernel source lists), and their compile definitions
- Change: add `src/Hardware/GraphicsProcessingUnit/AMD/Gcn/GcnIsa.cpp`, `Gcn/GcnCompiler.cpp`, `Rdna3/Rdna3Isa.cpp`,
  `Rdna3/Rdna3Compiler.cpp` (and `Gcn/TgsiParse.cpp`, `src/Emulation/SoftFloat.cpp`, `src/Math/FloatMath.cpp` if not already there) to
  both images, and define `TCOS_AMD_TGSI_COMPILERS=1` for them. They compile with the riscv64 flags (checked); loongarch64 was not
  tried. Do not do this for AArch64: the compilers use `float` and fail with `-mgeneral-regs-only`.
- Why: `AmdIsaShaderBackend` adapts those compilers (C55); without them in an image it can only return Unsupported there.
- Without it: x86-64 (where the compilers are already linked) uses them for GFX8 and GFX11/11.5; RISC-V, LoongArch and AArch64 compile
  those levels with the unit's own compiler (C56), with its ABIs. The request only matters if a family unit wants the old compilers'
  ABIs on those images. AmdIsaBackendTest covers both paths on the host.

### R2: compute (and geometry / tessellation) declarations in the parsed TGSI form
- File: src/Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.hpp/.cpp (`gcn::TgsiShader`, `parse_tgsi`)
- Change: a `COMP` processor with `PROPERTY CS_FIXED_BLOCK_WIDTH/HEIGHT/DEPTH`, `DCL SV[n], THREAD_ID / BLOCK_ID / BLOCK_SIZE`, `DCL
  BUFFER`/`IMAGE`/`MEMORY` and the LOAD/STORE/ATOM* and BARRIER opcodes (and, for the graphics stages, GEOM/TESS_CTRL/TESS_EVAL with
  their properties and EMIT/ENDPRIM), plus loops (BGNLOOP/ENDLOOP/BRK/CONT) for any stage.
- Why: C56's "GFX12.5/13 compute" needs a compute program to compile; GFX12.5 has no graphics stages at all, so without compute in the
  parsed form the unit has nothing to compile for it.
- Without it: `tgsi_compiler_serves` is false for GFX12.5 and GFX13 and the backend returns Unsupported for every stage there; on the
  other levels compute, geometry and tessellation return BadArgument ("only vertex and fragment shaders are compiled from TGSI").

### R3: the 1/(2 pi) inline constant in the GFX8 emulator
- File: src/Hardware/GraphicsProcessingUnit/AMD/Gcn/GcnEmu.cpp (source operand decoding, `src32`)
- Change: accept source code 0xF8 on GFX8 as the f32 constant 0x3E22F983 (5.2.3: GFX8+ has it).
- Why: the unit's compiler uses it for SIN and COS (as the hardware allows); the emulator stops with BadInstruction there.
- Without it: AmdIsaCompilerTest runs that case on the RDNA3 emulator only (the `no_gfx8_run` flag), and checks the GFX8 code with the
  decoder.

### R4: a soft-float LoongArch triple, so the loongarch64 compile has no ABI warning
- File: cmake/toolchain-loongarch64-uefi.cmake (`set(TRIPLE loongarch64-unknown-elf)`), and wherever scripts/driver-unit-check.sh takes
  its loongarch64 target from
- Change: use a triple whose environment implies LP64S, for example `loongarch64-unknown-elfsf` (or `loongarch64-unknown-linux-gnusf`),
  matching the `-mabi=lp64s -mfpu=none` that cmake/loongarch64.cmake passes.
- Why: with `loongarch64-unknown-elf` the triple implies LP64D, so clang's backend prints "triple-implied ABI conflicts with provided
  target-abi 'lp64s'" twice for every translation unit (42 lines for this unit's 21 sources). Checked on 2026-12-22 with this host's
  clang: a one-line source compiled with `--target=loongarch64-unknown-elf -march=loongarch64 -mabi=lp64s -mfpu=none` prints the warning
  twice, and with `--target=loongarch64-unknown-elfsf` or `loongarch64-unknown-linux-gnusf` prints nothing and exits 0. The warning is
  printed by the backend, not by a `-W` diagnostic, so no flag or pragma in a source file can silence it.
- Without it: every unit (not only this one) shows these warnings on loongarch64; the code generated is the same (the backend already
  uses the provided LP64S ABI). The unit's sources add no warnings of their own on any architecture.

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/GcnIsa --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/GcnIsa --test AmdIsaAssemblerTest
python3 -I src/Hardware/GraphicsProcessingUnit/AMD/GcnIsa/generate_opcodes.py     # regenerate the opcode tables from the documents
python3 -I src/Hardware/GraphicsProcessingUnit/AMD/GcnIsa/generate_registers.py   # regenerate the shader register tables
```

Tests: AmdIsaOpcodeTest, AmdIsaOperandTest, AmdIsaAssemblerTest, AmdIsaControlTest, AmdIsaMemoryTest, AmdIsaDecoderTest, AmdIsaScheduleTest, AmdIsaControlFlowTest, AmdIsaBinaryTest, AmdIsaRegisterTest, AmdIsaShaderStateTest, AmdIsaFirmwareTest, AmdIsaAddressTest, AmdIsaBackendTest, AmdIsaCompilerTest, AmdIsaThreadTest.

The unit keeps no shared mutable state (no statics, no caches; `AmdIsaShaderBackend::compile` is const and keeps nothing between calls).
AmdIsaThreadTest (tests/HostThreads.cpp, -pthread) has six threads share one backend per level (GFX8 and GFX11 through the old
compilers, GFX10.3 and GFX12 through the unit's compiler) and compile, assemble and validate at the same time, each result compared with
the one computed before the threads started. It passes under ASan/UBSan in the check script and, built by hand with
`-fsanitize=thread` instead of `address,undefined` (same sources and flags otherwise, output in build/hosttmp/AmdIsa/tsan), with no
ThreadSanitizer report (2026-12-22). That TSan build at -O1 prints three GCC -Wmaybe-uninitialized notes inside
`src/Utility/Optional.hpp` (copying an empty `Optional<uint8_t>` of `SqInterrupt`): they come from the shared header's copy of empty
storage, not from a read of it, and do not appear with the kernel or ASan flags.

The loongarch64 compile prints two toolchain warnings per source ("triple-implied ABI conflicts with provided target-abi 'lp64s'") that
come from the kernel's flags for that architecture (`-mabi=lp64s` in `cmake/loongarch64.cmake` against the LP64D-implying triple
`loongarch64-unknown-elf` in `cmake/toolchain-loongarch64-uefi.cmake`), not from the unit's code; integration request R4 gives the
checked fix. The other three architectures compile with no warnings.
