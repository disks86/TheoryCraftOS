# Adreno ir3 shader instruction set (A3xx to A8xx): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/Qualcomm/Ir3` (manifest `Driver.unit`, name `AdrenoIr3`, namespace
`hardware::adreno_ir3`) is a library unit. It registers no driver (no `register` line), is built for every architecture
(`arch: all`) and is linked by the Adreno device-family units, which call it to:

- identify the chip and its shader parameters;
- encode and decode instruction words;
- apply the hazard rules;
- size shader objects, private memory, shared memory and constants;
- find the per-stage shader registers;
- compile TGSI vertex and fragment shaders to ir3 code (`AdrenoIr3ShaderBackend`, an `IShaderBackend` per generation).

It is written from [docs/Hardware/Qualcomm/Ir3ShaderIsa.md](../../Qualcomm/Ir3ShaderIsa.md) and its companions
[Ir3ShaderIsa.Encodings.md](../../Qualcomm/Ir3ShaderIsa.Encodings.md) and
[Ir3ShaderIsa.StageRegisters.md](../../Qualcomm/Ir3ShaderIsa.StageRegisters.md). **Nothing in it has run on hardware.** QEMU emulates
no Adreno GPU. Every value is checked against the document: golden words worked out by hand from the bit tables, and values computed
by hand from the formulas.

State after implementation pass 5 and an independent review: every checklist item is implemented and tested, except E8, which is an
open gap with its cause below. The checklist is in bring-up order.

## Checklist

Identification (document 1.1, 1.2, 9.4, 16)

- [x] I1 Chip id to generation and sub-generation (1.1):
  - decimal ids by the gpu_id formula;
  - the product-code ids 0x43 (A7xx) and 0x44 (A8xx) by table;
  - 48-bit ids with a speed bin (exact bin, then 0xffff = any bin);
  - ids above 48 bits, A2xx, non-decimal and unknown ids rejected.
- [x] I2 Per-generation ISA parameters (1.2): wave size (8 / 32 / 16 on A702 / 64), instruction unit (4 / 16), constant upload unit,
  branch immediate width, boolean width, predicate count, ALU/other delays (A7xx 2/5), private-memory unit (128 / 512).
- [x] I3 Per-chip budgets (1.2, 9.4, 9.5):
  - register budget and wave granularity;
  - fibers per SP, SP count (CCU columns of the family documents);
  - instruction-cache units (64 / 127);
  - compute shared memory (16 / 32 KiB);
  - compute local buffer;
  - constant limits (A5xx 448/192, A702 128, A6xx compute 256, else 512);
  - safe constlen (256 / 128 / 100);
  - max waves 32 on A8xx gen2.
- [x] I4 Feature flags and the quirks of section 16, per sub-generation, as bit sets (`kFeature*`, `kQuirk*`).

Encodings (document 11.1, 11.2, Encodings companion)

- [x] E1 Generated encoding table: `generate_tables.py` reads the companion and writes `AdrenoIr3EncodingTable.hpp`. The table holds:
  - 271 encodings, with mask, value, generation range and write-zero bits;
  - 3524 field rows, including the cat5 bindless layout.

  The generator checks that fields do not overlap each other or the matched bits, and that the unused column agrees.
- [x] E2 Decoder: the encoding of a word on a generation. Overlapping encodings are resolved by a fixed preference (see Open gaps). It
  reports Ambiguous, NoMatch and BadGeneration. Field reads are sign-extended for signed types and follow the cat5 bindless layout.
- [x] E3 Field-level encoder. It range-checks values, refuses duplicate and unknown fields and the wrong generation, selects the
  bindless layout from S2EN_BINDLESS, and re-decodes every word it builds (NotDecodable when a value turns it into another encoding).
- [x] E4 Variant constraints of the companion's "Variants" column other than the bindless layout (`check_variants`, enforced by
  `encode()` as VariantViolation): `(nopN)` only from A6xx; alias SRC_REG_TYPE (GPR: bits 7:0 only, constant: 10:0, 3 invalid);
  alias.rt with bits 39:37 clear; stib.b/ldib.b OFFSET_HI/OFFSET_LO only with HAS_OFFSET. The cat1 a0.x/a1.x forms are the
  `cat1_form()` classification of E5.
- [x] E5 Operand sub-encodings (`AdrenoIr3Operands`): regid (num << 2 | comp), register classes and validity per chip (shared from
  A5xx, a1.x from A5xx, p0.y-w from A6xx, reserved numbers), merged half-to-full mapping; the 16-bit multisrc forms (GPR with LAST,
  constant, 11-bit immediate, float lookup, relative GPR/constant, absneg); the float lookup table (f32 and f16 patterns, negative
  values through absneg); cat3 sources per generation (A8xx float lookup and 8-bit immediate); cat1 source forms (GPR, constant,
  immediate, relative, mova/mova1); half/full operand sizes per category (5.1); constant destinations (stc/stsc, a1-relative); cat5
  DESC_MODE 0-7 texture/sampler selection and its fields. Every 16-bit multisrc and every 13-bit cat3 source pattern is decoded and
  re-encoded in the test.
- [x] E6 Typed instruction builders per category (`AdrenoIr3Builder`), with the generation's feature checks (dp2acc, dp4acc signed,
  shared registers, scalar ALU, alias, mova.r, ldc shared-register source), the single-instruction quirks of 16 and `build_raw` for
  the encodings without a typed builder.
- [x] E7 Disassembler text in the assembly syntax of section 11.7 (`AdrenoIr3Disasm`): golden texts per category, every encoding's
  pattern and every single-bit flip of golden words within the buffer, truncation.
- [ ] E8 Decode test against the vendor A3xx-A5xx binaries (see Open gaps: the binaries are not used).

Hazards (document 6.1-6.3, 16)

- [x] H1 Fixed delays (6.1) by producer and consumer:
  - ALU to ALU, and ALU to anything else;
  - late source 3 of mad*;
  - end/chmask;
  - half/full mismatch +3;
  - a0/a1 writes;
  - scalar ALU of the same size.
- [x] H2 Scoreboard classes: (ss) and (sy) producers, including those that only count with a real destination; constant writers;
  write-after-read flags; which categories carry the (ss) bit; soft latencies.
- [x] H3a Delay fillers: (rptN)nop for 1-6 slots, and the A6xx+ (nopN) modifier on cat2/cat3 (refused with a repeat or a relative
  source).
- [x] H3b The legaliser (`AdrenoIr3Legalize`): a forward data-flow over the basic blocks inserts the delays ((nopN) on A6xx+, else
  (rptN)nop) and the (ss)/(sy) flags for read-after-write, write-after-read and write-after-write, including the `(rptN)` and
  gat/swz/sct per-component cycles; branch offsets are rewritten.
- [x] H4 `(ei)` (and the dummy bary.f), `(jp)` (and the A5xx nop before end), `(eq)`/ENDOFQUAD, `(eolm)`/`(eogm)`, shpe with (ss)(sy)
  (6.2, 6.3, 11.5).
- [x] H5 Section 16 workarounds applied by the legaliser (samgq split, predt/predf/prede nops, A7xx gen1 lock/unlock, the single-ALU
  dummy mov, the stsc repeat, the (sy)nop before shpe, alias cache lines and the refused placements) and by the builders.

Registers (document 5.1, 5.2, 11.3)

- [x] R1 Merged register model (half h overlaps full h >> 1 on A6xx+, also inside the shared file), separate files before A6xx,
  range checks per chip, and the CNTL_0 footprints (`AdrenoIr3Registers`: `check_range`, `ranges_overlap`, `RegisterFootprint`).
  The A8xx LSB bits are an open gap.
- [x] R2 Register allocator (`AdrenoIr3RegAlloc`): linear scan over live intervals in half-register storage units, separate half
  file on A3xx-A5xx and merged on A6xx+ (also inside the shared file), shared registers on request, fixed registers of 11.3,
  alignment, footprints through `RegisterFootprint`. No spilling (OutOfRegisters).

Memory (document 9.1-9.5, 5.3)

- [x] M1 Shader object layout (9.1): instrlen, code size `max(instrlen * unit, n + 4) * 8`, constant offset, total size. A writer
  appends the object to a `ByteBuffer` and is tested with out-of-memory at every allocation.
- [x] M2 Private memory (9.2):
  - per fiber: the next power of two of the size aligned to the unit;
  - per SP: aligned to 4 KiB, doubled in the per-wave layout on A8xx gen1;
  - total;
  - the MEMSIZEPERITEM, TOTALPVTMEMSIZE and stack-offset values, range-checked;
  - HWSTACKSIZEPERTHREAD;
  - the per-wave/per-fiber choice.
- [x] M3 Compute shared memory: the SHARED_SIZE value `max((size - 1) / 1024, 1)` and its inverse, range-checked against the chip.
- [x] M4 Occupancy (register budget, granularity, double wave, branch stack 256/512 per SP, compute shared memory, barrier fit, A8xx
  wave pairs, the round-robin erratum), the BRANCHSTACK value, the double-wave test, the compute constant limit from the local
  buffer and CONSTANTRAMMODE.
- [x] M5 Constlen (5.3): upload granule, FS minimum 4 (QCTDD08517960), VS minimum 8 on A6xx+, per-stage limits, A6xx shared
  constants (496/504), the safe limit.

Stage registers and loading (document 5.4, 10, 11.3, 11.4, 11.6)

- [x] S1 Generated stage-register table: `generate_tables.py` writes `AdrenoIr3StageRegisters.hpp`. It holds 403 registers with
  their dword offsets, array counts and strides, `RegField`s and enum values, plus a `kRegisters[]` table. The per-stage offsets and
  the fields of section 5.4 are checked in the layout test.
- [x] S2 Per-stage register values (`AdrenoIr3Program`: `stage_cntl0`, `write_stage_program`), A6xx-A8xx: CNTL_0 (footprints,
  branch stack, thread mode, THREADSIZE, COMPUTERRMODEEN, MERGEDREGS and EARLYPREAMBLE at their per-stage bits), CONFIG (bindless
  bits, ENABLED, NTEX/NSAMP/NUAV), INSTR_SIZE, BASE (128-byte aligned), PROGRAM_COUNTER_OFFSET, PVT_MEM_PARAM/BASE/SIZE/STACK_OFFSET,
  the A6xx or A7xx+ CONST_CONFIG, as masked writes to an `AdrenoIr3StateSink`.
- [x] S3 CP_LOAD_STATE6 dword 0, the opcode per stage, the A6xx instruction-cache preload (NUM_UNIT = min(instrlen, cache)), the
  immediates cut at constlen in direct packets (refused on A7xx gen3 and A8xx, whose preamble loads them), the UBO descriptor of the
  constant data, direct constant loads, and the A6xx shared-constant sequence of 5.3.
- [x] S4 A3xx-A5xx code load: CP_LOAD_STATE (A3xx block numbers, SS_INDIRECT) and CP_LOAD_STATE4 (SB4_xS_SHADER, SS4_INDIRECT, the
  high address dword on A5xx only), 32-byte source alignment.
- [x] S5a HS CNTL_1 (patches per wave, both divisors) and GS CNTL_1 (63 for 64, 64 above).
- [x] S5b The tessellation and geometry constants (`AdrenoIr3Constants`): the VS/GS, HS and DS primitive parameters (vertex and
  primitive strides, output size, patch and output vertex counts), the tess factor records (triangles 3+1, quads 4+2, isolines 2+0
  dwords) and their offsets, the tess param/factor base registers, the HS/DS/GS header fields (vertex index, invocation id, local
  primitive id, GS local thread id), the GS vertex flags, and the primitive map (VS/DS/GS 16-byte slots; HS per-patch slots first,
  stride aligned to 16 dwords) with its constants.
- [x] S6a Compute registers A6xx-A8xx: CS CNTL_1 (SHARED_SIZE, CONSTANTRAMMODE), the work-group and local id registers
  (CONST_CONFIG_0 on A6xx, WIE_CNTL_0 from A6xx gen4), WGE_CNTL / WIE_CNTL_1 THREADSIZE (THREAD128 written for compute on chips
  without double wave), HLSQ_CS_CTRL_REG1 on A6xx gen4, the A7xx SP_PS_WAVE_CNTL THREADSIZE field.
- [x] S6b The A4xx compute registers (HLSQ_CL_CONTROL_0/1, HLSQ_CL_KERNEL_CONST, HLSQ_CL_WG_OFFSET, checked against the
  vendor values of 11.3.5) and the injected compute values (work-group size, base, count, local size, the indirect-dispatch dwords) in
  the compute driver parameters. A5xx compute registers belong to the A5xx family document; A3xx has no known HLSQ_CL fields
  (Open gaps).
- [x] S7 (`AdrenoIr3Linkage`) VS attribute destinations (VFD_DEST_CNTL_INSTR) and system values (VFD_CNTL_1-6, the A8xx
  PC_VS_INPUT_CNTL SIDEBAND_CNT); fragment system values (SP_REG_PROG_ID_0-3 at the A6xx and A7xx+ offsets, SYSVAL_REGS_COUNT,
  GRAS_CL_INTERP_CNTL at the A6xx/A7xx and A8xx offsets, RB_INTERP_CNTL, RB_PS_INPUT_CNTL), the linear-pixel rule before A7xx gen2,
  CENTERRHW, the shading-rate sample-mask quirk; texture prefetch (CNTL, CMD in the A6xx and A7xx+ layouts, INDEX_CMD, the r0.x i/j
  rule, CONSTSLOTID on A7xx+, none on A810 and A8xx gen2); fragment outputs (SP_PS_OUTPUT_CNTL, OUTPUT_REG, the output masks, the RB
  mirrors, dual source).
- [x] S8 Varying linkage: the VS/DS/GS output maps (OUTPUT_REG pairs, VPC_DEST bytes, GS FLAGS_REGID), the fragment varying
  control (NUMNONPOSVAR with the QCTDD08049535 padding on A7xx gen1/gen2, PRIMIDLOC, VIEWIDLOC, LM_TRANSFER_DISABLE), the 2-bit
  interpolation and replace modes, the A3xx/A4xx varying base of 8, and the legacy output map completion (r0.x for locations the FS
  reads and the VS does not write, the A3xx position). Primitive map, tess factors and headers are in S5b.
- [x] S3b The A7xx+ replacement of shared constants (5.3): `write_shared_constant_store` writes `SP_SHARED_CONSTANT_GFX[n]` (A7xx 64
  dwords from 0xab40, A8xx 128 from 0xab30); `write_constant_demotion` sets `SP_MODE_CNTL.CONSTANT_DEMOTION_ENABLE` (field only); and
  `write_output_const_alias` programs the alias.rt registers `SP_PS_OUTPUT_CONST_CNTL`/`SP_PS_OUTPUT_CONST_MASK` (A7xx gen3+).
- [x] S9a Bindless base descriptors (11.6): SP_CS/SP_GFX_BINDLESS_BASE (5 sets on A6xx with the HLSQ mirrors, 8 later), 64-byte
  aligned, DESC_SIZE.
- [x] S9b Constant file layout (`const_layout`: 12 areas in the document's order, aligned to the upload unit, per-stage and
  per-chip availability, size checks, the stage limit), the driver parameters of the compute, vertex, tessellation-control and
  fragment stages dword by dword, and the A6xx+ upload of an area (cut at constlen).

Compiler (contract section 6, Common/ShaderBackend.hpp)

- [x] C1 `AdrenoIr3ShaderBackend` (`AdrenoIr3Compiler`): one per chip, `name()` "ir3 a3xx" to "ir3 a8xx", `supports()` vertex and
  fragment, `compile()` from the parsed TGSI of AMD/Gcn/TgsiParse (`shader_parsed_source`), and `compile_tgsi` for an already parsed
  program. What TgsiParse cannot express (compute, geometry, tessellation, loops) cannot reach the backend; `supports()` says no and
  `compile()` returns BadArgument for those stages.
- [x] C2 Instruction selection for every TGSI opcode TgsiParse has, through the E6 builders: the float arithmetic (cat2, mad.f32,
  the cat4 functions, DIV as rcp and mul, LRP, FRC, POW as log2/mul/exp2, the dot products as mul + mad chains, XPD), the comparisons
  (cmps with the 16-bit boolean of A5xx+ or the 32-bit one of A3xx/A4xx, turned into 1.0/0.0 or all-ones masks), CMP and UCMP as
  sel.b32, the integer and bitwise operations, UMUL/UMAD/UMUL_HI as mull.u and madsh.m16, the conversions as cov (float to integer
  towards zero, integer to float to nearest), the source modifiers (absneg bits, folded into immediates), saturation (folded into
  the instruction or (sat)absneg.f), constants as c[] operands, immediates as float-table entries, 11-bit immediates or mov; texture
  lookups (sam, samb, saml; saml with level 0 in a vertex shader; 2D, 1D as 2D with t = 0.5, 3D and cube as .3d), KILL and KILL_IF
  (cmps to p0.x, kill), IF/UIF/ELSE/ENDIF (cmps to p0.x, br inverted, jump, with a merge register per variable a region writes).
- [x] C3 The pipeline: live intervals over the linear code, R2 allocation (inputs and outputs in their own vectors, the i/j pair
  fixed at r0.x), encoding, H3b-H5 legalisation (Vertex or Fragment, so (ei) goes on the last varying fetch), the M1 object with
  instrlen; OutOfRegisters is TooLarge (no spilling), `max_code_bytes` is enforced.
- [x] C4 `ShaderMetadata`: code size and alignment (128 bytes on A6xx+, 32 before), the input and output links (VS input location =
  first regid of its vector, FS input location = varying location 4 * input (+8 on A3xx/A4xx), output location = regid), attributes,
  colour outputs (FS_COLOR0_WRITES_ALL_CBUFS included), samplers, constant rows, register count, discard and depth, and the target
  words of `AdrenoIr3Compiler.hpp` the family units read (instruction count, instrlen, footprints, constlen from M5, branch stack,
  merged/end-of-quad/i-j/kill flags, the i/j, vertex-id, instance-id, position, point-size and depth registers, the varying base and
  count, the generation, and 4-bit masks per input and output). No preamble is emitted: TGSI programs read their constants straight
  from the constant file, which the family unit uploads (S3), and have no UBO loads or immediates in constant data to move into one.

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| 1.1, 1.2, 9.4, 16 (identification, parameters, quirk bits) | `AdrenoIr3Chip.hpp/.cpp` | AdrenoIr3ChipTest | complete (I1-I4) |
| 11.1, 11.2, Encodings companion (table, decoder, field encoder) | `generate_tables.py`, `AdrenoIr3EncodingTable.hpp` (generated), `AdrenoIr3Isa.hpp/.cpp` | AdrenoIr3EncodingTest | complete (E1-E4); E8 open gap |
| 11.2, 16 typed builders, 11.7 text | `AdrenoIr3Builder.hpp/.cpp`, `AdrenoIr3Disasm.hpp/.cpp` | AdrenoIr3BuilderTest | complete (E6, E7) |
| 6.1 hazards | `AdrenoIr3Hazards.hpp/.cpp` | AdrenoIr3HazardsTest | complete (H1, H2, H3a) |
| 6.1-6.3, 11.5, 16 legaliser | `AdrenoIr3Legalize.hpp/.cpp` | AdrenoIr3LegalizeTest | complete (H3b, H4, H5) |
| 9.1-9.3, 9.5, 5.3 sizes and limits | `AdrenoIr3Layout.hpp/.cpp` | AdrenoIr3LayoutTest | complete (M1-M5) |
| 5.4, StageRegisters companion | `generate_tables.py`, `AdrenoIr3StageRegisters.hpp` (generated) | AdrenoIr3LayoutTest | table complete (S1); values in AdrenoIr3Program |
| 5.1, 5.2, 11.1.1, 11.1.2, Variants column (operand forms) | `AdrenoIr3Operands.hpp/.cpp`, `check_variants` in `AdrenoIr3Isa.cpp` | AdrenoIr3OperandsTest | complete (E4, E5) |
| 5.1, 5.4 register ranges and footprints | `AdrenoIr3Registers.hpp/.cpp` | AdrenoIr3RegistersTest | complete (R1) |
| 5.1, 5.2, 11.3 register allocation | `AdrenoIr3RegAlloc.hpp/.cpp` | AdrenoIr3RegAllocTest | complete (R2) |
| 5.3, 5.4, 10, 11.3.5, 11.6 program registers and load packets | `AdrenoIr3Program.hpp/.cpp` | AdrenoIr3ProgramTest | S2, S3, S3b, S4, S5a, S6a, S9a complete |
| 11.3.3, 11.3.5, 11.4, 11.6 constant layout, driver parameters, tessellation and geometry constants, A4xx compute | `AdrenoIr3Constants.hpp/.cpp` | AdrenoIr3ConstantsTest | complete (S5b, S6b, S9b) |
| 11.3.1, 11.3.2, 11.3.4, 11.4 VS inputs, fragment inputs and outputs, texture prefetch, varying linkage | `AdrenoIr3Linkage.hpp/.cpp` | AdrenoIr3LinkageTest | complete (S7, S8) |
| `IShaderBackend`, TGSI to ir3 | `AdrenoIr3Compiler.hpp/.cpp` | AdrenoIr3CompilerTest | complete (C1-C4) |

The two generated headers are written by `python3 -I src/Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/generate_tables.py` from the
companion documents. Change a document, then generate again; do not edit the headers.

Structural decisions:

- The ISA generation is the compiler's generation, not the core byte of the chip id. The A702 and A704 (core 7) are A6xx designs:
  A6xx encodings, gen1-low parameters.
- The decoder is a structure-of-arrays scan over the word's category (at most 92 encodings). Field rows are 5 bytes.

## Never run on hardware

No Adreno board is available and QEMU has no Adreno model, so every result has been checked only against the document. The unit
contains pure functions over the document's tables. It touches no MMIO, and no kernel image calls it until the Adreno family units
(A3xx to A8xx) link it. It compiles with the kernel flags of x86_64, aarch64, riscv64 and loongarch64.

## Open gaps

| Gap | Cause |
|---|---|
| Overlapping encodings | The table has overlapping encodings: mova-r-gpr/immed (A8xx) inside mov-gpr, mov-immed, movs-*, mov-relgpr and mov-relconst; ldib.b/stib.b (A6xx+) inside ldl, ldp, ldlw, stl, stp and stlw; ray_intersection (A7xx+) with ldib.b. The document gives no precedence. The decoder prefers, in order: a match whose write-zero bits are clear, then the encoding valid on fewer generations, then the one with more fixed bits. The test proves no tie exists. A word that sets write-zero bits of both ray_intersection and ldib.b decodes as ray_intersection. |
| Local atomics | `atomic.*` (no `.s`/`.g`/`.b`) are taken to be the local-memory atomics ((ss)); `.s`, `.g` and `.b` are taken to be non-local ((sy)). The table names do not say "local". |
| `g2l` | No scoreboard class is listed in 6.1. It is treated as a late-source reader with no register result. |
| `(rptN)nop` | Limited to 6 slots, per "up to 6" in 6.1. The cat0 REPEAT field is 3 bits wide. |
| Vendor binaries not used | The checklist item 18.2 decode test against the vendor A3xx-A5xx binaries (E8) is not done. Those binaries are in the GPL KGSL trees, which this unit must not copy from. The encoding test uses hand-built golden words, every encoding's own pattern on every generation, random field fills and every single-bit flip. |
| A845 (0x44041400), A850 (0x44051401) | Not in the compiler's device table that the document follows, so they are refused. |
| A8xx base chip ids without the slice count (for example 0x44050a01) | Not matched. The family unit must form the full id. |
| safe_constlen 100 | Applied to every A6xx and later chip; the document says "On A6xx". |
| A3xx/A4xx occupancy values, A4xx wave size, fibers_per_sp | Recorded values from the document, unmeasured (document 19). |
| Instruction-cache size on A6xx gen3+, A7xx, A8xx | 127 units, as Mesa uses (document 19). |
| A8xx FULLREGFOOTPRINT_LSB / HALFREGFOOTPRINT_LSB meaning | The register companion lists the bits (27 and 30) with no meaning, and the document says nothing more. `stage_cntl0` leaves them 0. |
| Merged half footprint | On merged-register chips half use is folded into FULLREGFOOTPRINT and HALFREGFOOTPRINT is written 0. This follows the document's statement that the compiler reports it so with MERGEDREGS; no other source confirms the hardware ignores the field. |
| cat3 12-bit IMMED_ENCODING immediate | The companion shows the form but not which opcodes accept it, so `encode_cat3_src` does not produce it; it is decoded as a reserved pattern. |
| mad32.u16 / mad32.bf16 operand sizes | Treated as full sources and a full destination: the document names the opcodes (A7xx, A7xx gen2) without a size rule. |
| UBO descriptor state block | `write_shader_load` loads the constant-data descriptor with ST6_UBO into the stage's shader block (SB6_xS_SHADER), the only block the document names for per-stage state; unverified. |
| Bindless base alignment | 64 bytes is required (both open drivers align so); the field would allow 4. |
| A3xx-A5xx code alignment | 32 bytes, from the A5xx vendor sample of 9.1; A3xx/A4xx alignment is not stated. |
| Never-emitted opcodes and unknown bits (`cmpv`, `sel` condition, `madsh.u16`, `setrm`, `conv`, `mova.r` R0/R1, `(ul)`, `(last)`) | Encodable and decodable through the table. Their effects are unknown (document 19); no builder will emit them. |
| Not applicable sections | Document sections 4 (bus), 7 (initialization), 8 (firmware), 12-15 (display, video, interrupts, power) and 17 (kernel interface) belong to the device-family units. This unit has no device. |
| TGSI front end | TgsiParse has no compute, geometry or tessellation stage, no loops, no UBOs, buffers or images, no derivatives and no TXP/TXF/TXQ, so the backend compiles vertex and fragment shaders only and cannot emit what TgsiParse cannot express. The ISA side of those (cat6 memory, barriers, the other stages' registers) is in the unit for a later front end. Integration request R3. |
| Fragment position and face inputs | Refused as Unsupported. The document names the registers (XYCOORDREGID, FACEREGID) but not the format of their values. |
| Array textures (1D/2D array, cube array) | Refused as Unsupported: how the layer is passed (float or integer, rounding) is not in the document. |
| 1D textures | Sampled as 2D with t = 0.5, the open driver's convention (read from Mesa, not copied); unverified. |
| Flat inputs before A6xx | Fetched with bary.f; the family unit sets the flat interpolation mode from `ShaderLink::flat` (S8). From A6xx they use flat.b. |
| No spilling | More live values than the chip's registers is TooLarge. The TGSI programs of the OS stay far below the limit. |
| Merge copies at IF | Every variable an IF region writes gets a merge register and copies at each branch end, which a coalescing pass could remove. Correct, not minimal. |
| Consecutive samgp writes | The legaliser checks no write-after-write between the pieces of a samgp0-3 sequence; the document gives (sy) only on samgp2/3. |
| Undefined reads | A TGSI temporary read before it is written reads a register that nothing wrote, as TGSI leaves its value undefined. |
| LoongArch compile warnings (28: "triple-implied ABI conflicts with provided target-abi 'lp64s'") | Emitted by the compiler driver for the flags of `build-loongarch64`, twice per source, for any unit. They do not come from this unit's code. |
| Facts taken from Mesa (read-only reference, not copied) | The document leaves these open; they were resolved from the freedreno/turnip sources and are unverified on hardware: the primitive map layout (16-byte slots for VS/DS/GS producers; HS dword slots, per-patch first, slot size output vertices x 4, stride aligned to 16 dwords); the HS/DS primitive parameter values (vertex stride = output size x 4 bytes, primitive stride = vertex stride x vertices, HS output size, patch and output vertex counts); COORD_MASK = the frag-coord component mask; RB_INTERP_CNTL INTERP_EN = varyings present; the RB_PS_INPUT_CNTL fields set (sample mask, faceness, sample id, frag-coord sample mode SAMPLE = 3 under sample shading, CENTERRHW, foveation = shading rate); VPC_PS_CNTL VARYING = any varying, unused PRIMIDLOC/VIEWIDLOC = 0xff; how SYSVAL_REGS_COUNT counts (2 per i/j pair and per frag-coord half, 1 per single); with bindless prefetch, SAMP/TEX hold descriptor sets and INDEX_CMD the indices. |
| VFD_CNTL_2-6 offsets | 0xa002-0xa006, from the A6xx/A7xx/A8xx device register documents; the ISA document gives VFD_CNTL_1 (0xa001) only. |
| Interpolation and replace mode codes | Passed through as 2-bit values: the document gives the field layout but no code meanings. |
| SP_PS_MRT_CNTL / RB_PS_MRT_CNTL | Written as the colour-target count; the document names the registers without their field. |
| Family-owned fields | VFD_CNTL_0, PC_VS_INPUT_CNTL.INSTR_CNT, the other SP_PS_CNTL_1 fields (DEFER_WAVE_ALLOC_DIS, EVICT_BUF_MODE, WAVE_PAIR_MODE) and WRITE_COLOR_TO_OUTPUT are left to the family units (masked writes leave them alone). |
| Legacy constant uploads (A3xx-A5xx) | Left to the family units: the NUM_UNIT unit of CP_LOAD_STATE/CP_LOAD_STATE4 for constants is not documented. `write_const_area` refuses them (WrongGeneration). |
| A3xx HLSQ_CL registers, A5xx compute registers | A3xx: the document lists no fields. A5xx: in the A5xx family document, written by that unit. |
| `SP_SHARED_CONSTANT_GFX` offsets | 0xab40 (A7xx, 64 dwords) and 0xab30 (A8xx, 128 dwords) come from the text of section 5.3; the register companion does not list them, so they are constants in `AdrenoIr3Program.hpp` instead of generated ones. Which `stsc` sizes and sources the A7xx gen2 repeat quirk needs is handled by the legaliser (H5). |
| Constant area alignment | Every area starts at a multiple of the chip's upload unit (own decision, so each area can be uploaded alone); the document gives the order, not the alignment. |

## Integration requests

### R1: link the TGSI parser and soft-float with any kernel that links this unit
- File: the kernel source lists of each architecture that links an Adreno family unit (CMakeLists.txt / cmake/ kernel source lists)
- Change: add `src/Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.cpp` and `src/Emulation/SoftFloat.cpp` to that kernel image. The
  x86_64 and aarch64 kernels already list both; riscv64 and loongarch64 need them only if an Adreno family unit is ever linked there.
- Why: `AdrenoIr3Compiler.cpp` calls `gcn::parse_tgsi` (through `gpu::shader_parsed_source`), which uses `emulation::softfloat`.
- Without it: everything except `AdrenoIr3ShaderBackend::compile` links; the compiler is covered by AdrenoIr3CompilerTest and
  AdrenoIr3ThreadsTest, which link both files themselves.

### R2: register the backend from the Adreno family units
- File: the A3xx-A8xx family units' registration sources (other units of the GPU wave, written against their documents)
- Change: construct one `hardware::adreno_ir3::AdrenoIr3ShaderBackend(allocator, chip)` per device from the `ChipInfo` that
  `identify_chip(chip_id)` returns, and register it with the shader backend registry of `Common/ShaderBackend.hpp`.
- Why: this unit is a library (no `register` line in `Driver.unit`); it has no device to attach to.
- Without it: no kernel image compiles shaders for Adreno; the unit's functions are all reachable and tested on the host.

### R3: a TGSI front end with compute, geometry, tessellation, loops, UBOs and images
- File: `src/Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.hpp/.cpp` (shared parser, not this unit)
- Change: parse the compute/geometry/tessellation stages, `BGNLOOP`/`ENDLOOP`/`BRK`/`CONT`, `CONST[x][y]` UBO operands, `BUFFER`/`IMAGE`
  declarations and their load/store/atomic opcodes, `DDX`/`DDY`, `TXP`/`TXF`/`TXQ`, and expose them in `gcn::TgsiShader`.
- Why: `AdrenoIr3ShaderBackend::supports()` can only accept what the parser can express; the ISA side (cat6 memory, barriers, the
  other stages' registers, local-memory linkage, tessellation constants) is already in the unit.
- Without it: vertex and fragment shaders compile; compute, geometry and tessellation report `supports() == false` and `compile()`
  returns BadArgument for them.

## How to check

- `scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Qualcomm/Ir3 --clean`: compiles the sources with the kernel
  flags of every architecture and runs the tests under ASan and UBSan in `build/hosttmp/AdrenoIr3/`.
- `tests/run_host_tests.sh AdrenoIr3EncodingTest` runs one test by name.
- Tests (AdrenoIr3ThreadsTest uses threads, through `tests/HostThreads.cpp`; it was also built and run with `-fsanitize=thread`
  instead of `address,undefined`, with no report):
  - AdrenoIr3ChipTest
  - AdrenoIr3EncodingTest
  - AdrenoIr3LayoutTest
  - AdrenoIr3HazardsTest
  - AdrenoIr3OperandsTest
  - AdrenoIr3RegistersTest
  - AdrenoIr3ProgramTest
  - AdrenoIr3ConstantsTest
  - AdrenoIr3LinkageTest
  - AdrenoIr3BuilderTest
  - AdrenoIr3LegalizeTest
  - AdrenoIr3RegAllocTest
  - AdrenoIr3CompilerTest
  - AdrenoIr3ThreadsTest: eight threads share one `AdrenoIr3ShaderBackend` per chip (11 chips, A320 to A840) and one allocator,
    compile the same programs at once (2112 compiles), and must match the serial results byte for byte, metadata included; they
    decode every word and recompute the object layout in the same threads. The unit keeps no state outside a call.
  The compiler test runs every program on an ir3 interpreter written in the test from 11.2 (separate or merged half registers,
  16- or 32-bit booleans) and compares the outputs with the shared TGSI interpreter (`tests/TgsiMachine.hpp`) on chips of every
  generation, then checks the metadata, a golden program, the refusals, damaged programs and out of memory at every allocation.
  The constants and linkage tests use the recording sink of `tests/FakeAdrenoIr3StateSink.hpp`, and drive every write with a sink
  that refuses it.
- On real hardware, look first at the chip the family unit reports from `identify_chip`, then disassemble the first words of a
  compiled shader with `decode`.

Last check (review pass, `--clean`):

```
compile x86_64: ok (14 sources, 0 warnings)
compile aarch64: ok (14 sources, 0 warnings)
compile riscv64: ok (14 sources, 0 warnings)
compile loongarch64: ok (14 sources, 28 warnings)
test AdrenoIr3ChipTest: passed
test AdrenoIr3EncodingTest: passed
test AdrenoIr3LayoutTest: passed
test AdrenoIr3HazardsTest: passed
test AdrenoIr3OperandsTest: passed
test AdrenoIr3RegistersTest: passed
test AdrenoIr3ProgramTest: passed
test AdrenoIr3ConstantsTest: passed
test AdrenoIr3LinkageTest: passed
test AdrenoIr3BuilderTest: passed
test AdrenoIr3LegalizeTest: passed
test AdrenoIr3RegAllocTest: passed
test AdrenoIr3CompilerTest: passed
test AdrenoIr3ThreadsTest: passed
driver-unit-check: AdrenoIr3 passed
```
