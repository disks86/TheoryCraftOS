# Arm Mali shader instruction sets (Midgard, Bifrost, Valhall, v15): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/Arm/MaliIsa` (manifest `Driver.unit`, name `MaliIsa`, a library unit with no `register`
line: the Mali family units of wave 2 include it and offer its shader back ends through their `shader_backend()`) is written from
[docs/Hardware/Arm/MaliShaderIsa.md](../../Arm/MaliShaderIsa.md) and its companion files. The latest pass (the review after implementation pass 6, which
added the concurrency test and made the Valhall and Bifrost back ends leave `ShaderBinary::message` an empty text, not null, after a successful compile) is finished; the checklist below is the plan and the record. **Nothing in it has run on a Mali GPU.**

## Checklist

In bring-up order. `[x]` done and tested, `[ ]` remaining, `[gap]` an open gap with its cause (section "Open gaps").

### Identification (document sections 1, 16)

- [x] I1 GPU_ID decoding: Midgard product IDs, the 32-bit Bifrost-and-later form, the 64-bit v15 form, the product key, rXpY
- [x] I2 chip table: family, architecture, product name, instruction set chosen by architecture major
- [x] I3 quirk table per chip (section 16)

### Generated tables (companion files)

- [x] T1 generator for the Bifrost, Valhall (v9 to v14) and v15 encodings and enumerations (`generate_tables.py`)
- [x] T2 Midgard tag, ALU, load/store and texture opcode tables generated from MaliShaderIsa.Midgard.md
- [x] T3 Bifrost message and scheduling properties generated from MaliShaderIsa.BifrostMessages.md (25 rows name instructions with no
  Bifrost encoding: see the gaps)

### Instruction word codec, shared by Bifrost, Valhall and v15

- [x] C1 expression evaluator for computed fields and states
- [x] C2 decoder: match/mask, aliases, virtual fields recovered from the computed fields, states, per-state fields
- [x] C3 encoder: fields, defaults, `only`, `max`, `encoded align/shr`, computed fields; refuses what the description does not allow
- [x] C4 text form of one instruction (disassembly) and its parser (assembly), round trip on every instruction of every architecture

### Valhall (v9 to v14), section 9

- [x] V1 source operand byte (register, last use, uniform, small constant, special FAU value; 64-bit sources; v14 `.zext`)
- [x] V2 small constant table per architecture (index 21 differs from v11)
- [x] V3 special FAU values per page
- [x] V4 flow control values, the union of two waits, NOP as carrier (`MaliIsaValhall`; `nop_word`, `with_flow` in `MaliIsaValhallProgram`)
- [x] V5 FAU limit validator per architecture (section 9.5)
- [x] V6 instruction validator: destination byte 0xC0 without a result, message slots (ATEST/ZS_EMIT 0, BARRIER 7), texture sr_count 0 = 8
- [x] V7 program layout: padding to 128 with at least 16 zero bytes, empty stays empty, no all-zero program, constant pool and PC offset, 4 GiB rule
- [x] V8 program disassembler and assembler (labels, branch offsets in instructions)
- [x] V9 resource handles and table folding, LD_VAR_BUF offset limits
- [x] V10 blend call sequence (r48 through ADR, BRANCHZI) and BLEND continue offset
- [x] V11 dependency pass: message slots, waits, ATEST/ZS_EMIT/BLEND/ST_TILE/LD_TILE/BARRIER rules, reconverge, end, discard

### v15, section 9.6

- [x] W1 9-bit sources: small constants and special values (fixed by Arm's description); registers and uniforms as inferred
- [x] W2 NOP, flow at 61:58, FAU page at 63:62, register count encoding, RUN_COMPUTE program pointer
- [x] W3 preload enable bits r0 to r15 (the meaning of each register is a gap)

### Bifrost (v6, v7), section 8

- [x] B1 clause header (45 bits): fields, zero bits, widths (`MaliIsaBifrostClause`)
- [x] B2 register block: control value, the 63 - x trick, the write-mode table, "+16 when reg2 == reg3", the first tuple's bit moves and reg2 = reg3
  rule, one write at most in the first tuple
- [x] B3 source selectors (passthroughs T, T0, T1 per unit), FAU index (uniforms, embedded constants with their nibble, special values)
- [x] B4 tuple packing (78 bits)
- [x] B5 clause encoding: the 14 formats, rows per tuple count, tag matching, stop bit, constant word positions; the decoder packs again and refuses any
  difference (reserved bits, literals, positions)
- [x] B6 constant quadwords: position nibble, constant numbering, M1/M2 markers read back, pc_hi placement, the pair swap, the padding nibble, a
  PC-relative EC0 of 5 and 8 tuples moved to constant 1, references renumbered (`arrange_constants`)
- [x] B7 clause decoder and disassembler over a program (`MaliIsaBifrostProgram`); invalid encodings refused
- [x] B8 scheduling validator: one message per clause (DISCARD.f32 included), header type, slots (ATEST/ZS_EMIT 0, BARRIER 7, others 0 to 5),
  staging range, last-tuple-only, ports and FAU values a source names, no passthrough in the first tuple, for table instructions, CLPER source 0
  or branch/JUMP offsets, ATEST coverage from a register, the G72+ temporary swizzle limits, slot 6/7 waits, the wait after BARRIER, serialised
  varying loads, the scoreboard (missing waits, staging barrier), next message type, end flow, the v6 first clause
- [x] B9 program layout: 128 bytes of prefetch padding after the last clause start, empty stays empty
- [x] B10 texture operation descriptor, dual descriptor, texel offset word, pixel index word (`MaliIsaBifrostTexture`)
- [x] B11 per-chip encoding selection (NO_FP32_TRANSCENDENTALS, LIMITED_CLPER: `instruction_allowed`, `clper_instruction`)

### Midgard (v4, v5), section 7

- [x] M1 bundle tags and sizes, ALU control word, register words, bodies, padding, embedded constants (`MaliIsaMidgardBundle`)
- [x] M2 vector ALU body and vector sources (modifiers, expand modes, swizzles), output modifiers, masks, shrink; scalar sources; the unit
  lists of the companion per body
- [x] M3 inline immediates, vector and scalar
- [x] M4 scalar ALU body
- [x] M5 branches (compact, extended, discard, tile wait, writeout)
- [x] M6 load/store words and bundles (address modes, UBO index split, varying parameters, atomics)
- [x] M7 texture and texture barrier words
- [x] M8 program layout (tags, break tag, first tag in the shader pointer, 16 bytes of trailing zeros)
- [x] M9 disassembler, assembler and validator (units per opcode, writeout tags per quirk, register aliasing quirk) (`MaliIsaMidgardAsm`,
  `MaliIsaMidgardValidate`)

### Shader ABI, section 11

- [x] A1 preloaded registers and preload enable words (v6/v7, v9 to v14, v15)
- [x] A2 descriptor fields from the compiler: uniform slots, the v7 to v14 register allocation, the v15 register count (`MaliIsaAbi`); the
  first-clause slot 6/7 waits and the v7 renderer state bits 30/31 (`first_clause_waits`, `renderer_state_wait_bits`; none on v6)
- [x] A3 Midgard ABI (uniform registers, work register count, thread limits, writeout registers) (`MaliIsaMidgardAbi`, `analyze_program`)
- [x] A4 varying linkage (IDVS packing, special varyings) (`MaliIsaVarying`)
- [x] A5 v7 message preload descriptor (`pack_message_preload`, `message_preload_for` in `MaliIsaAbi`)

### Shader back ends (DriverArchitecture.md 4.4)

- [x] S1 Valhall back end (`IShaderBackend`, `MaliIsaValhallBackend`) for TGSI vertex and fragment programs on v9 to v14: every TGSI
  operation except the ones in S1b (arithmetic with source modifiers and saturate, DP/XPD/LRP/CMP/SSG, RCP/RSQ/SQRT/EX2/DIV, the float, integer
  and set comparisons, the integer ALU with UMUL_HI, conversions, IF/UIF/ELSE/ENDIF, KILL/KILL_IF), CONST rows 0 to 31 as FAU uniforms, IMM
  through the small constant table or MOV_IMM, legalized to the FAU limits of section 9.5; LD_ATTR_IMM inputs, VERTEXID/INSTANCEID (r60/r61);
  IDVS position and varying variants (LEA_BUF_IMM + STORE.i128 istream/estream); fragment varyings by LD_VAR_BUF_IMM (flat, v14
  LD_VAR_BUF_FLAT_IMM) or, past the offset limit, LD_VAR_IMM/LD_VAR_FLAT_IMM through table 61; POSITION (pixel position + 0.5, frag_z, frag_w)
  and FACE inputs; ATEST, ZS_EMIT.z for depth, one BLEND call per bound render target (FS_COLOR0_WRITES_ALL_CBUFS); dead code removal, linear
  scan allocation over r0 to r47 (values live across a blend call kept out of r0 to r15), `schedule_flow`, `validate_instruction` on every word,
  `layout_program`; metadata, uniforms and the target words of `valhall_target`
- [x] S1b Valhall LG2, POW, SIN, COS, texturing and the PSIZE output: LG2 from the bits of the argument (denormals scaled by 2^24, the sqrt(2)
  fold) and the atanh series with FRCP, POW as EX2(b * LG2(a)), SIN and COS by the reduction to [-1/4, 1/4] of a turn (FROUND, FMIN/FMAX
  reflections) and the Taylor series (`MaliIsaMathSequences.hpp`), every special input (0, -0, negative, infinities, NaN, denormals, the
  largest float) handled by CSEL; TEX, TXB and TXL of 1D, 2D and 3D textures by TEX_SINGLE (coordinates, then the 8.8 LOD or bias clamped to
  [-16, 16] in the staging registers; computed LOD in fragment TEX, an explicit LOD of 0 in vertex TEX; the `.wide` sampler/texture handle
  pair of tables 3 and 4); the discard of section 9.3 moved to where every path meets after a texture in an IF or ELSE block; PSIZE as a 16-bit
  float at byte 0 of the attribs section (r59 + 4, ISTREAM) plus a second position program without that store (`kNoPointSize*` target words,
  `kFlagPointSize`)
- [gap] S1b-cube Valhall cube and array textures: refused with `Unsupported` (the cube descriptor and the array index input are not in
  MaliShaderIsa.md), as in the Midgard back end
- [gap] S1c Valhall compute programs: the TGSI dialect of `TgsiParse` has no compute programs (VERT and FRAG only), so there is nothing to compile
- [x] S2 Bifrost back end (`IShaderBackend`, `MaliIsaBifrostBackend`) for TGSI vertex and fragment programs on the seven Bifrost chips (G71,
  G72, G51, G31, G76, G52, G52 r1; v6 and v7): every TGSI operation the Valhall back end takes (on G71, which has no FP32 transcendentals, RCP,
  RSQ, SQRT, DIV and EX2 are refused: see the gaps) plus the PSIZE output; FMA or ADD half chosen per operation by parsing and
  `instruction_allowed`, FAU legalization (one 64-bit value per tuple: a uniform slot, a special value or an embedded constant pair), the FMA
  `zr` zero, CSEL with four registers split into mask/AND/AND.not/OR; LD_ATTR_IMM inputs with r61/r62; LEA_ATTR(_IMM) + ST_CVT outputs to the
  varying records of `bifrost_link`; LD_VAR(_IMM), LD_VAR_FLAT(_IMM) and LD_VAR_SPECIAL inputs, POSITION and FACE; ATEST, ZS_EMIT.z, one BLEND
  per render target with the r48 return address; IF/UIF/ELSE through BRANCHZ.i32 with a pc_hi constant; KILL/KILL_IF as DISCARD.f32; dead code
  removal, linear scan over r0 to r47 (r0 to r15 avoided across BLEND); clauses of up to eight tuples with passthroughs, the first-tuple rules,
  `arrange_constants`, the message waits, next message type, reconverge/end flow, the v6 NOP clause or the v7 renderer state bits for the
  first-clause slot 6/7 waits; `validate_program` on every program, `layout_program`; metadata, uniforms and the target words of
  `bifrost_target`
- [x] S3 Midgard back end (`IShaderBackend`, `MaliIsaMidgardBackend`) for TGSI vertex and fragment programs on every Midgard chip (T600 to
  T880, v4 and v5): every TGSI operation the Valhall back end takes plus LG2, POW, SIN, COS (FLOG2, FEXP2, FSINPI/FCOSPI after a multiply by
  1/pi), TEX and TXB (fragment) of 1D, 2D and 3D textures through the texture pipeline registers (r28/r29, or r26/r27 in and r0/r1 out on
  INTERPIPE_REG_ALIASING chips) and the PSIZE output; scalar lowering onto 32-bit vector lanes with source modifiers, swizzles and output modifiers;
  embedded constants; IF/UIF/ELSE through r31.w with compact or extended branches (a conditional "always" for the extended jump); deferred
  discard; LD_ATTR inputs with VERTEXID/INSTANCEID from the special records 16 and 17; ST_VARY outputs with the transformed position (viewport
  from push rows 0 and 1); LD_VARY inputs (flat, POSITION, FACE); the r0/r1 writeout per render target with the NO_UPPER_ALU tag choice,
  COLOR0 to every target, depth in r1.x, the depth-only writeout; CONST rows pushed into r23 downward, the rest by LD_UBO.128, with a second
  compile at 8 pushed rows when registers run out; dead code removal, linear scan over lane slots of the work registers of section 5.1,
  load/store pairing, `validate_program` and `analyze_program` on every program, `layout_program`; metadata, uniforms and the target words of
  `midgard_target`
- [gap] S4 v15 back end: every v15 graphics program reads preloaded registers (vertex and instance IDs, the pixel position, coverage), and
  section 9.6 gives only the 16 enable bits for r0 to r15, not which value each register receives; the register and uniform source coding is
  inferred (see the gaps). A back end built on those guesses would produce code that cannot be checked against anything, so it is not written
- [x] S5 an instruction-level model in the tests that runs the compiled programs and compares with a CPU reference: Valhall
  (`tests/FakeMaliIsaValhallCore.hpp` against a TGSI interpreter in `MaliIsaValhallBackendTest`)
- [x] S5b-Midgard the same for the Midgard back end: `tests/FakeMaliIsaMidgardCore.hpp` runs the compiled bytes against the TGSI interpreter
  (now shared as `tests/FakeMaliIsaTgsiReference.hpp` by the Valhall and Midgard tests) in `MaliIsaMidgardBackendTest`
- [x] S5b-Bifrost the same for the Bifrost back end: `tests/FakeMaliIsaBifrostCore.hpp` runs the compiled clauses against the TGSI
  interpreter in `MaliIsaBifrostBackendTest`
- [gap] S5b-v15 nothing to run without S4
- [x] S2b Bifrost LG2, POW, SIN and COS by the sequences of S1b (SIN and COS on every chip, Mali-G71 included; LG2 and POW need FRCP.f32 and
  FEXP.f32, so G71 refuses them: see the gaps)
- [x] S2c Bifrost texturing: TEX, TXB and TXL of 1D, 2D, 3D, 1D array and 2D array textures through TEXC with the section 8.8 descriptor from an
  embedded constant (`bifrost_texc_descriptor`: immediate indices, sampler and texture n for SAMP[n], op 7, the dimension and array bit, LOD
  mode 7 computed in a fragment TEX, 6 zero in a vertex TEX, 4 explicit for TXL, 5 bias for TXB, f32 results, mask 0xF); x and y in sources 0
  and 1 (y zero for 1D targets); the staging range (four registers, `sr_count` 4) holding z (3D), the 8.8 LOD or bias clamped to [-16, 16]
  (lower clamp zero) and the array index (F32_TO_U32, nearest with ties to even, negative layers 0) in that order, replaced by the four results;
  the staging inputs never written by the TEXC's own tuple's block; `kFlagTextures` and `samplers_used`; modelled in
  `tests/FakeMaliIsaBifrostCore.hpp`, which refuses every descriptor field value it was not written for
- [x] S6 concurrency: the three back ends shared by eight threads (`MaliIsaConcurrencyTest`, also run under TSan)
- [gap] S2c-cube Bifrost cube textures: refused with `Unsupported` (dimension 0 needs the cube-map coordinate transform, CUBEFACE in Mesa, which
  MaliShaderIsa.md does not describe); TXB in a vertex program is refused as on Valhall (no implicit LOD to bias)

## Parts

| File | What it is |
|---|---|
| `generate_tables.py` | Reads the companion files and writes `MaliIsaTables{Bifrost,Valhall,V15,Midgard,BifrostMessages}.cpp`; for the first three: names, enumerations per architecture range, instructions (match, mask, ignored bits, architecture range, unit), slots (fixed, field, virtual, computed, per-state), compiled expressions, operands and modifiers of the syntax line. Run `python3 -I generate_tables.py` in the unit folder after a companion file changes. |
| `MaliIsaTables.hpp` | The table structures the generated files fill. |
| `MaliIsaBits.hpp` | Bit-field helpers, sign extension, a portable population count (no libgcc call in the kernel). |
| `MaliIsaCodec.*` | The instruction word codec: expression evaluator, encoder (defaults, `only`, `max`, `align`, `shr`, computed fields, states, collisions with match bits), decoder (candidates by mask, search over per-state fields and virtual enumerations, verified by encoding again), canonical spellings. |
| `MaliIsaText.*` | Disassembly and assembly of one Bifrost half, Valhall or v15 instruction (form described in the header). |
| `MaliIsaValhall.*` | Valhall and v15 operands: source bytes, FAU pages, small constants, special values, flow control, FAU limits. |
| `MaliIsaGpuId.*` | GPU_ID decoding, the chip table, warp width, the shader quirks. |
| `MaliIsaValhallProgram.*` | Valhall and v15 programs: `analyze` (role, registers read and written, staging counts, message slot), `validate_instruction` (section 9.4 and 9.5 rules, register ranges in 32- and 64-register modes and the v15 count, LD_PKA lanes), NOP and flow carriers, resource handles and table folding, LD_VAR_BUF limits, program layout (padding, constant pool, PC offsets, 4 GiB rule), branch target resolution, the dependency pass `schedule_flow` (slots, waits, the section 9.3 placement rules, reconverge, discard, end), the blend call. |
| `MaliIsaValhallAsm.*` | Program assembler (labels, comments, line numbers in errors) and disassembler (labels in address order) over the one-instruction text form. |
| `MaliIsaAbi.*` | Section 11.1: preload registers per stage and architecture, the v6/v7 preload bits, the v9 to v14 and v15 preload masks, the register allocation (v7 to v14) and register count (v15) fields, the v15 program pointer and resident threads, FAU uniform slots. |
| `MaliIsaMidgardTables.*`, `MaliIsaTablesMidgard.cpp` | Midgard bundle tags and the ALU (units, flags, channels), load/store (size, flags) and texture opcode tables, generated; lookups by opcode and by name (the spellings are not unique). |
| `MaliIsaBifrostClause.*` | Section 8.2 to 8.6: the clause header, the register block (encode from reads and writes, decode, the mode table), source selectors and the FAU index, tuples, the 14 quadword formats (`pack_clause`, `unpack_clause`), the constant markers (`constant_modes`, `logical_constant`) and the constant procedure (`arrange_constants`). |
| `MaliIsaBifrostTexture.*` | Section 8.8: the texture operation descriptor, the dual texture descriptor, the texel offset and pixel index words, each refusing undefined values. |
| `MaliIsaBifrostProgram.*` | Tuple analysis (selectors, message row, staging counts from vecsize and register format), programs in memory (`decode_program`, `layout_program`), text (`format_clause`, `disassemble_program`), the scheduling validator (`validate_program`), the first-clause waits and renderer state bits, the per-chip selection. |
| `MaliIsaMidgardBundle.*` | Sections 4 and 7.1 to 7.7: ALU bundles (control word, register words, vector and scalar bodies and sources, inline immediates, compact and extended branches, padding, embedded constants), load/store words and bundles with the address, UBO, varying and atomic forms, texture and barrier words, programs (`layout_program`, `decode_program`, `shader_pointer`). |
| `MaliIsaMidgardAsm.*` | Midgard programs as text: every field of every bundle (ALU units with sources, modifiers, expand modes and immediates, branches with labels or raw targets, embedded constants, load/store and texture words as `key=value`), the assembler (labels, offsets and tags resolved, errors with line numbers) and the disassembler (labels in address order). |
| `MaliIsaMidgardValidate.*` | The Midgard program rules of sections 5.1, 7, 11.2 and 16 (writeout tags and NO_UPPER_ALU, branch targets and tags, self-looping tile wait and writeout, stages, r31 conditions per pipeline stage, the writeout bundle's r1 writes, immediates per register mode, constants, LD_TILEBUFFER and BROKEN_BLEND_LOADS, LD_SPECIAL selectors, pipeline register budget, texture coordinates and INTERPIPE_REG_ALIASING, uniform, work and blend registers) and `analyze_program` (registers, work register count, tile buffer reads, depth/stencil writes, discard, writeout). |
| `MaliIsaMidgardAbi.*` | Section 5.1 and 11.2: uniform registers r23 downward, the uniform count field, work registers left, the work register count, thread limits and workgroup residency, the writeout registers and argument, blend limits, vertex/instance ID attributes, LD_SPECIAL selectors. |
| `MaliIsaVarying.*` | Section 11.3: varying packing (power-of-two alignment, under 4096 bytes), the IDVS buffers (table 61, the varying buffer index by architecture, strides, the attribs offset, ESTREAM/ISTREAM hints, the extended FIFO), the fragment read path by offset limit, the special varyings, the Bifrost conversion rule, the Midgard table selection. |
| `MaliIsaMathSequences.hpp` | The constants of the LG2, SIN and COS sequences the Valhall and Bifrost back ends emit, with their derivation and error bounds. |
| `MaliIsaValhallBackend.*` | The Valhall `IShaderBackend`: TGSI to an internal list of machine operations (lowering, FAU legalization, source modifiers, aliasing, the LG2/POW/SIN/COS sequences, TEX_SINGLE), the vertex prologue and IDVS epilogue (with the point-size store and the program without it), the fragment varying loads and ATEST/ZS_EMIT/BLEND epilogue, dead code removal per vertex variant, linear scan register allocation, emission through the one-instruction assembler, `schedule_flow`, validation, layout and metadata. The header documents the target words (`valhall_target`) and the device conventions (attribute table 1, varying table 61, location * 16 offsets). |
| `MaliIsaMidgardBackend.*` | The Midgard `IShaderBackend`: TGSI to scalar machine operations on virtual registers (lowering, source and output modifiers, the texture pipeline registers, IF/ELSE branches through r31, deferred discard), the vertex attribute prologue and varying epilogue with the viewport transform, the fragment varying prologue and writeout epilogue, dead code removal, linear scan allocation over lane slots, bundle emission with embedded constants, load/store pairing, branch resolution (compact, then extended), validation, layout and metadata. The header documents the target words (`midgard_target`), the push words (`midgard_uniform`) and the device conventions (`midgard_link`: attribute and varying records). |
| `MaliIsaBifrostBackend.*` | The Bifrost `IShaderBackend`: TGSI to scalar machine operations (lowering, FAU legalization, unit choice, source modifiers, the G71 refusals), the vertex attribute prologue and LEA_ATTR/ST_CVT epilogue, the fragment varying prologue and ATEST/ZS_EMIT/BLEND epilogue, TEXC texturing, dead code removal, linear scan allocation, the clause scheduler (tuples, register blocks, passthroughs, FAU values, constants, branches, waits and flow), validation, layout and metadata. The header documents the target words (`bifrost_target`) and the device conventions (`bifrost_link`: attribute and varying records). |
| `MaliIsaBifrostMessages.*`, `MaliIsaTablesBifrostMessages.cpp` | Bifrost message type, staging use and count, last-tuple-only, no-T-sources and destinations per instruction, generated; lookups by name and unit, by codec instruction (the NOPs by encoding), staging count. |

Tests: `MaliIsaCodecTest` (every instruction of every table on each of its architectures, random values, decode and encode again, every single-bit
flip), `MaliIsaTextTest` (operand model, flow, FAU limits, known lines, every instruction written as text and read back, every truncation of a
line), `MaliIsaGpuIdTest` (each chip of section 1, the quirks of section 16, unknown and malformed IDs), `MaliIsaProgramTest` (analyze over every
encodable instruction, validator refusals, layout, the dependency pass on hand-written compute, barrier, fragment, blend and control-flow programs and
on 1 500 random programs over five architectures checked by an independent scoreboard model, `tests/FakeMaliIsaScoreboard.hpp`, that walks random
paths through the encoded words; allocation failure at every step; the assembler's refusals with line numbers, truncations and bit flips read
back), `MaliIsaAbiTest` (section 11.1 tables, preload bits and masks, register fields, program pointer), `MaliIsaTablesTest` (Midgard tags and
opcode rows, Bifrost message rows, every message row checked against the Bifrost instruction tables), `MaliIsaBifrostClauseTest` (header bit
positions; every register-block combination built and read back, every refusal, 4 million random blocks decoded and encoded again; all 256 FAU
values; clauses of 1 to 8 tuples with every constant count: quadword counts, tags, positions, round trip, every truncation, every single-bit flip
refused or read back consistently; the constant procedure on random constants with PC-relative ones, read back through the renumbered references;
the texture words with 2 million random descriptors), `MaliIsaBifrostProgramTest` (tuple analysis and staging counts; layout, padding, decode,
misalignment, non-zero padding, bad clauses, every truncation and bit flip of a program, allocation failure; the disassembler's text; each
scheduling rule kept and broken; 3 000 random load/store programs checked against a scoreboard model; first-clause waits and renderer state bits;
per-chip selection on every Bifrost chip), `MaliIsaMidgardBundleTest` (bit positions of every word against section 7; all 65 536 inline
immediates both ways; every compact branch word; ALU bundle sizes and tags, random bundles with every unit combination round trip, 152 704
single-bit flips refused or packing back to the flipped bytes, every truncation; load/store address forms, all 256 UBO indices, all varying
parameter values; texture word rules and the barrier word; programs with next tags, break, trailing zeros, shader pointer and each decode
failure, 300 random programs round trip), `MaliIsaMidgardAsmTest` (a canonical program written, assembled, laid out, disassembled from memory and
compared character by character, its fields checked against section 7; 2 000 random programs over every ALU opcode per unit, every load/store
opcode, texture words and every branch form, read back as text to the same bytes; every bit flip of a program; each assembler error with its line;
every truncation of the text; allocation failure at every index; each validator rule kept and broken; `analyze_program`; the Midgard ABI),
`MaliIsaVaryingTest` (packing of every type and size, the 4096-byte limit, the IDVS buffers and handles, strides, hints, read path), in
`MaliIsaAbiTest` the message preload (all 65 536 values: the 513 defined ones pack back, the others are refused; the eligibility rules), and
`MaliIsaValhallBackendTest` (18 hand-written vertex programs and 14 fragment programs covering every supported operation, modifiers, swizzle
aliasing, branches, discard, depth, flat and high varyings, frag coord and face, several render targets and COLOR0 to every target, LG2/POW/SIN/COS
over wide ranges and every special input, vertex and fragment TEX/TXB/TXL of 1D, 2D and 3D textures (a texture in an IF block, a result fed back as
coordinates, biases past the 8.8 range), PSIZE with and without varyings (the program without the point-size store run too), plus 24 random
programs, each compiled for v9, v10, v11, v12, v13 and v14 and run on `tests/FakeMaliIsaValhallCore.hpp`, a one-thread model that decodes the
words through the codec and disassembler and executes them, against a CPU interpreter of the TGSI program; fragment programs on both the
fixed-function blend path and the blend shader path, where the model's blend shader clobbers r0 to r15 and r48; every word validated and the flow
fields checked by the scoreboard model; 26 refusals with their error and line; register pressure; architectures, `target_revision`,
`max_code_bytes`, `standalone`; metadata and target words; allocation failure at every allocation with no leak; repeated compiles identical), and
`MaliIsaMidgardBackendTest` (18 vertex programs and 15 fragment programs, among them LG2/POW/SIN/COS, vertex and fragment texturing with TXB,
a texture result fed back as coordinates, PSIZE, the viewport transform, branches long enough for the extended forms, constant rows past the push
limit read from the uniform buffer, depth only and no colour, plus 20 random programs, each compiled for all eight Midgard chips and run on
`tests/FakeMaliIsaMidgardCore.hpp`, a one-thread model that decodes the bytes with `decode_program` and executes ALU bundles in pipeline stage
order, branches, writeouts, discard, LD_ATTR/LD_VARY/ST_VARY/LD_UBO and texture words, refusing every field value it was not written for,
against the TGSI interpreter; every program validated, analysed and read back through the text form to the same bytes; 26 refusals; register
pressure and the second compile; products, `target_revision`, `max_code_bytes`, `standalone`; metadata, uniforms and target words; allocation
failure at every allocation with no leak; repeated compiles identical; the model's own refusals), and `MaliIsaBifrostBackendTest` (21 vertex
programs and 18 fragment programs covering every supported operation, LG2/POW/SIN/COS over wide ranges and every special input (SIN/COS on G71 too), modifiers, swizzle aliasing, four-register selects, branches and a branch to
the end, discard, KILL in a branch, depth, flat and high varyings, frag coord and face, several render targets and COLOR0 to every target, a
target without a colour, no colour output, PSIZE and high varying records, many embedded constants, vertex and fragment TEX/TXB/TXL of 1D, 2D, 3D,
1D array and 2D array textures (a texture in an IF block, a result fed back as coordinates, biases past the 8.8 range, layers rounded and negative,
coordinates from immediates and uniforms, KILL after textures), plus 24 random programs, each compiled for all
seven Bifrost chips and run on `tests/FakeMaliIsaBifrostCore.hpp`, a one-thread clause model that decodes the bytes with `decode_program` and
`analyze_tuple`, executes each half's text form with the register block's read-at-start and write-in-the-next-tuple rule (the first block at the
end of the clause), passthroughs, FAU values (uniforms, specials, embedded constants with their nibble and the PC added to pc_hi), branches,
the message effects and a scoreboard over the staging registers (and the slot 6/7 waits on the path actually taken), against the TGSI interpreter;
fragment programs on the fixed-function blend path and the blend shader path (r48 must hold the return address; r0 to r15 and r48 clobbered);
every program decoded, validated with `validate_program` and disassembled again; 35 refusals, among them the G71 transcendentals, cube and cube
array textures, TXB in a vertex program and an undeclared sampler; the TEXC descriptors a program runs and `samplers_used`; register pressure;
chips, `target_revision`, `max_code_bytes`, `standalone`; metadata, uniforms, preload bits and target words; the v6 NOP clause and the v7 renderer
state bits; allocation failure at every allocation with no leak; repeated compiles identical). Concurrency: `MaliIsaConcurrencyTest` (real threads, `tests/HostThreads.cpp`) compiles six
programs (vertex, fragment with discard, fragment textures in an IF block, a refused cube texture, a parse error) once on one thread for all 21
chips (6 Valhall, 7 Bifrost, 8 Midgard), then eight threads compile random (chip, program) pairs through the same shared const back end objects
and the same allocator, and every result (code, uniforms, metadata, target words, error, message, line) must equal the single-threaded one, with
no allocation left behind. The back ends keep no state between `compile()` calls and the unit has no mutable namespace-scope or static data, so
no lock is needed. The test also passed once built with `-fsanitize=thread` in place of ASan/UBSan (no report).

## Open gaps

| Gap | Cause |
|---|---|
| Everything | Never run on a Mali GPU: no board in this environment, and no QEMU machine emulates a Mali shader core |
| v15 register and uniform source coding | Section 9.6 and 19: only constants and special values are fixed by Arm's description. `valhall::kV15SourceCodingInferred` marks the inferred coding (bit 8 clear: register in 6:0, last use in bit 7; bit 8 set, 7:6 = 10: uniform); values with bit 8 set and 7:6 = 00 or 01 are kept and written as `raw0x...` |
| v15 product names by architecture minor | Section 1 gives the G2 products by product major only; any minor (8 or 14) matches |
| Mali-G71 table architecture | GPU_ID says 6.0, the companion tables start at 6.1; 6.0 is read with the 6.1 tables (`table_architecture`) |
| CLPER on Mali-G71 | The companion file gives the old CLPER form for 6.2 to 7.0 only, so on 6.0/6.1 CLPER does not encode; the main document's text suggests G71 has the limited form. Kept as the table says |
| `encoded align(N)` and `encoded shr(N)` | The companion notation does not say it in words; read as "a multiple of N stored as is" and "stored shifted right by N" (BRANCH offsets, ACMPXCHG offsets match the main document) |
| `order(a, b)` in computed fields | Read as the source ordering lt = 0, eq = 1, gt = 2 used to pick commutative encodings; only checked by round trip, not against a hardware encoding |
| Blend shader address in the blend descriptor's high word | The blend call jumps to `blend_descriptor_N.w1`. That w1 holds the shader address is inferred from MaliValhallJm.md 11.7 (the descriptor's second word), not stated by the ISA document |
| r48 as the v15 return register of a blend call | Section 11 gives r48 for v9 to v14; v15 is assumed to keep it |
| Dependency pass is conservative | Every pending message is waited for at the end of a block and before every branch; every branch is treated as divergent (reconverge before it) unless the item is flagged `kItemUniform`; LD_TILE always gets flow 9 before it, never the v10+ wait-resource value 12; the discard carrier is always a NOP; a wait owed "before" an instruction is never merged into a message instruction, so a NOP carries it. Correct per section 9.3, but not minimal |
| Blend call JUMP not reconverged | The JUMP to the blend shader is uniform (one descriptor for the draw), so no reconverge precedes it; the document does not say whether the hardware requires one |
| Scoreboard model shares the instruction decoding | `FakeMaliIsaScoreboard.hpp` reads flow, registers and slots through `analyze()`, so a mistake in the register sets of one instruction would be shared by the pass and the model; the per-instruction sets are checked separately against the tables in `MaliIsaProgramTest` |
| v15 preload register meaning | Section 9.6 gives the 16 enable bits for r0 to r15 but not which value each register receives |
| Bifrost message rows for Valhall instructions | MaliShaderIsa.BifrostMessages.md was made from a description shared with Valhall: 25 rows (ATOM.i32/i64, ATOM1_RETURN, ATOM_RETURN, BRANCHZI, LD_PKA.*, LD_TEX, LD_TEX_IMM, LD_VAR_BUF*, LEA_BUF_IMM, TEXC_DUAL, TEX_FETCH, TEX_GATHER, TEX_SINGLE) name instructions with no Bifrost encoding. They are kept; `MaliIsaTablesTest` lists them so that a new mismatch fails |
| Midgard FREDUCE units | The companion file lists no unit for FREDUCE (0x3F); the table keeps 0 units, so a scheduler cannot place it |
| Bifrost first tuple modes 1 to 7 | Section 8.4 says the first tuple's block "only has modes 16 to 23"; its own decoding rule (bit 3 moved to bit 4) also reaches modes 1 to 7. The unit decodes those by the table (port 2 read plus one write of the last tuple), encodes modes 1 to 6 when the first tuple reads port 2 and the last tuple writes, and refuses mode 7 (two writes) in the first tuple. The control-value rule was checked against Mesa's disassembler; which modes the hardware accepts there Needs a hardware test |
| Bifrost PC-relative constants other than pc_hi | pc_lo and lohi (M1 = 1, 2, 6, 7) are decoded and shown, but what the hardware adds to each half is a section 19 gap; the encoder emits only absolute and pc_hi constants. Two pc_hi constants in one pair (M1 = 5) are encoded as section 8.6 describes but no driver emits it (Needs a hardware test). M1 = 7 with M2 above 3 is refused as an invalid marker (the document lists M2 0 to 3 only) |
| Bifrost "descriptor sources" without passthrough | Section 8.5 says descriptor sources cannot use T, T0 or T1 but does not say which encoded operand is the descriptor of LD_CVT, ST_CVT, LD_TILE, ST_TILE, TEXC and BLEND (Mesa's rule is written in its IR source numbering, which does not map one to one onto the encoding's fields). The validator does not check it; branch and JUMP offsets (src2), table instructions, CLPER source 0 and ATEST are checked |
| Bifrost staging counts from the compiler | The sr_count rows (atomics, BLEND, TEXC and relatives) have no count in their encoding; the validator takes it from the caller (`ValidateOptions::sr_counts`) and skips the staging-range and scoreboard checks of such a message when it is not given. The vecsize/format count of a 64-bit register format (f64, i64) is taken as two registers per component, of a 16-bit one as half a register per component (Mesa's rule for 16-bit; the 64-bit case is not stated) |
| Bifrost scoreboard model | The validator follows clauses in address order and does not follow branches; a program whose waits depend on the path is checked as straight-line code. The G72+ swizzle rule "v2i8 conversions need b0022" is read as the swizzle `b02` (bytes 0 and 2) of the v2i8 conversions' `swz` modifier |
| Bifrost texture LOD values of the gradient operations | Section 8.8 gives LOD modes for sampling and fetch modes for TEX_FETCH; for the gradient-descriptor operations (4, 5) it gives no value set, so every lod_or_fetch value is accepted there |
| Midgard varying parameter bit 8 | Section 7.6 calls the low 9 bits of a varying load's offset the interpolation parameters and describes bits 7:0 only (bit 7 zero), then places the sample position after them. Bit 8 is refused as undescribed |
| Midgard texture fields | Bits 36:35 and 67:60 of the texture word have no stated meaning; they are kept as read and written back. The register form of the offset field (bit 68 full, 69 select, 70 upper, 78:71 swizzle) is stored as the raw 12 bits. sampler_type 1 to 3 and exec 1 to 3 are required of every operation but the barrier (the document gives no other values; whether MOV and DERIVATIVE accept 0 there Needs a hardware test) |
| Midgard text form | The disassembler writes this unit's own syntax (every field by name), not Mesa's; section 18 asks for a comparison with Mesa's disassembly of compiled programs, and no Mesa build or dumped Midgard binaries are available here. The round trip and the field positions are tested instead |
| Midgard registers r16 to r(23 - n) below 8 uniforms | Section 5.1 shrinks the work registers only from 8 uniforms on, and the renderer state counts work registers from r0; with fewer uniforms the registers between r15 and the lowest uniform are refused (`max_work_registers` is min(16, 24 - n)) |
| Midgard writeout bundle | The validator requires the SADD r1.z and VADD r1.w writes in the writeout bundle itself, as section 11.2 describes the form; an r1.z written earlier is not accepted. VADD must write r1.w with mask 0xC0 in 32-bit mode |
| Midgard branch conditions | A VADD condition for a branch must have the write mask 0xC0 (r31.w as a 32-bit lane), a SADD/SMUL condition output component w; the extended branch's four r31 inputs (section 19) are not modelled: any extended condition other than 0 and 0xFFFF needs an r31 write by SMUL or VADD |
| Midgard pipeline register budget | Section 7.6's "2 x 128 bits" is counted as: a store's data register in r26/r27 16 bytes; an argument register r26/r27 of an address, attribute or register-indexed UBO operation 4; an index register r26/r27 of an address or UBO operation 4; the atomic value 4 |
| Midgard texture coordinates | The validator checks that some earlier bundle in address order wrote the coordinate register (r28/r29, or r26/r27 on INTERPIPE_REG_ALIASING chips); it does not follow branches |
| Midgard undocumented operations | ST_SPECIAL, PACK/UNPACK_COLOUR and trap decode and assemble but the validator refuses them (no source documents their selectors or behaviour); LD_SPECIAL only with selectors 1, 16, 96, 97 as section 7.6 lists |
| Varying record size | Section 11.3 gives the slot alignment and the 4096-byte limit; the record size is taken as the end of the last slot (no rounding of the stride is stated) |
| v7 message preload eligibility | Taken from section 11.1: LD_VAR_IMM .center or .sample with r61 as the sample source, VAR_TEX .center, update store, an explicit f32/f16 register format. Never run on a v7 GPU |
| Midgard UBO offsets | The 18-bit signed field holds the byte offset shifted left by 2 plus the immediate-index flag, so only byte offsets below 32 KiB are encodable; a larger offset must go through the index register |
| loongarch64 compile warnings | The warnings are the toolchain's "triple-implied ABI conflicts with target-abi 'lp64s'" from the check's flags (per compiled file, from the toolchain), none from this code |
| Valhall back end: operands the document leaves open | Resolved from Mesa's Valhall description (`ISA.xml`) and compiler, and not checked on hardware: CSEL's sources are (left, right, value if true, value if false); BRANCH (`BRANCHZ`) is taken when its source is nonzero, or zero with `.not`; FEXP.f32 takes the argument as 8:24 fixed point in src0 and as a float in src1; ZS_EMIT takes depth, stencil and the coverage and returns the updated coverage; ATEST takes coverage, alpha and the ATEST datum and returns the coverage; LD_ATTR_IMM takes the vertex and instance IDs; LEA_BUF_IMM takes the internal vertex index (r59) as the structure index and the store adds the slot offset (location * 16); LD_VAR_SPECIAL frag_z and frag_w use the clobber update mode. The source and destination registers, flow and encodings are the document's |
| Valhall back end: device conventions | Vertex attributes in resource table 1 (attribute IN[k] is descriptor k), the varying record at location * 16 bytes (GENERIC 0 to 31, COLOR 0 and 1 at 32 and 33, FOG at 34), fragment varyings past the LD_VAR_BUF limit through table 61 by location: these are the conventions of Mesa's Gallium driver (MaliValhallJm.md 11.3, 11.4); the wave 2 family unit must lay out its descriptors the same way. The pixel position in r59 as two 16-bit halves and back-facing as bit 0 of r58 are from section 11.1 |
| Valhall back end: texturing conventions | Resolved from Mesa's Valhall compiler and Gallium driver and not checked on hardware: TEX_SINGLE's staging registers hold the coordinates and then the LOD or bias register (the order of the companion's sr_count formula), the LOD (`.explicit`) and bias (`.computed_bias`) as signed 8.8 fixed point in the low 16 bits clamped to [-16, 16] with a zero lower clamp in the high 16 bits (the section 8.8 Bifrost description applied to Valhall); src0 with `.wide` is the register pair (sampler handle, texture handle); samplers in resource table 3 and textures in table 4 (`valhall_target::kSamplerTable`, `kTextureTable`); vertex TEX uses `.explicit` with LOD 0 (vertex shaders have no derivatives). The narrow (packed) handle form is not used. Cube and array textures are refused |
| Valhall back end: point size | Resolved from Mesa and not checked on hardware: gl_PointSize is a 16-bit float at byte 0 of the attribs section of the position FIFO (LEA_BUF_IMM of r59 + 4, STORE.i16 ISTREAM); the "special tag" of section 11.3 is Mesa's second copy of the position program without that store, appended to the code (`kNoPointSizeProgramOffset`), which the driver runs for draws that are not points. The f16 conversion is V2F32_TO_V2F16 of the value twice on v9 and v10 (the half order then does not matter) and the F32_TO_F16 alias into h0 from v11. The full position program needs the extended FIFO format (`kFlagPointSize`) |
| Valhall and Bifrost LG2, SIN, COS sequences | The table instructions (FLOG_TABLE, FLOGD, FSIN_TABLE, FCOS_TABLE) return values the document gives only in outline, so the back ends compute these functions with documented arithmetic instead (`MaliIsaMathSequences.hpp`): truncation errors below 2e-9 (log2) and 6e-8 (sin, cos), plus the rounding of the FMAs and of FRCP. The hardware's FRCP precision is "below 1 ulp" (section 9.10); the model computes FRCP exactly and the tests allow 2e-5. Slower than the table forms (about 25 instructions for LG2, 15 for SIN/COS) |
| Valhall discard placement | Section 9.3 says to put the discard "right after the last instruction that needs helper threads". After such an instruction inside an IF or ELSE block that point is not on every path, so `schedule_flow` puts the discard where the paths meet (the target of every branch that jumps over it, past every loop around it); the model checks that every path reaches it |
| Valhall back end: no spilling | More values live at once than r0 to r47 hold returns `TooLarge`; there is no spill to thread-local storage |
| Valhall back end: two vertex variants on v12 and later | v12+ could run one program for position and varyings (`idvs_single_program`, the shader output mask); the back end always emits the two variants, which every architecture accepts. One variant program per draw is an optimisation left open |
| Valhall back end: SQRT before v14, EX2 precision | FSQRT.f32 exists on v14 only; before it SQRT is FRCP(FRSQ(x)). EX2 goes through the 8:24 fixed-point argument (24 fraction bits). The hardware's precision of FRCP/FRSQ/FEXP is not stated; the model computes them exactly and the test allows 2e-5 relative |
| Midgard back end: operand conventions the document leaves open | Inferred and not checked on hardware: LD_ATTR, LD_VARY and ST_VARY take the record index shifted left by 9 in the offset field (for LD_VARY above the 9 interpolation parameter bits, which collides with the sample position bits section 7.6 places there; no sample position is used) with arg_reg and index_reg 7 (zero); index_format 1 (automatic 32-bit conversion) for attributes and 3 (the secondary table) for varyings; the operand of a one-source operation (FMOV, IMOV) is source 2 with source 1 r24, of FRCP and the other unary operations source 1 with source 2 r24; integer results use output modifier 2 (keep low) and UMUL_HI the keep-high modifier 3 on zero-extended sources; comparisons give all ones or zero; F2I/F2U are the round-toward-zero forms and saturate. Section 7 gives the fields, not these choices |
| Midgard back end: the position the tiler reads | MaliMidgard.md says the tiler reads transformed positions without giving the form; the back end stores (x/w, y/w, z/w) times the viewport scale plus the offset and 1/w in w, the form of Mesa's Panfrost driver (a fact the document leaves open). The family unit supplies the scale and offset through the Target uniforms |
| Midgard back end: front-facing record | The special varying record for gl_FrontFacing (record 2 here) is read as an integer that is nonzero for a front-facing primitive; the value convention is not stated. FACE becomes +1.0 or -1.0 |
| Midgard back end: TXL, cube and array textures | The document's texture word has one bias/LOD field and the lod_register bit; whether a register LOD replaces or adds to the computed level is not stated, so TXL (and TXB in vertex shaders, which have no derivatives) is refused with `Unsupported`; cube maps (format 0) need the cube coordinate transform and array textures the layer component, neither described, so both are refused |
| Midgard back end: not minimal | One ALU operation per bundle (no packing of independent operations into the five units); no FMA (the document gives no third source), so MAD and the dot products are a multiply then an add (two roundings, which the model and the reference both use); discard deferred to the end of the program; no spilling (more than the work registers hold is `TooLarge`); texture words use exec 3 and out_of_order 0 and every texture is followed by its copies, with no assumption about load/store latency |
| Midgard back end: no writeout without outputs | A fragment program with no colour and no depth output ends without a writeout; whether the hardware needs one there (for the tile) is not stated |
| Midgard model shares the decoder | `FakeMaliIsaMidgardCore.hpp` reads the bytes through `decode_program` (checked bit by bit against section 7 by `MaliIsaMidgardBundleTest`); its semantics are written from the document and the facts above, so a misreading of an operand order would be shared by the back end and the model. Transcendentals are computed exactly; the hardware's precision is not stated and the test allows 2e-5 relative |
| Bifrost back end: operands and conventions the document leaves open | Resolved from Mesa's Bifrost compiler and not checked on hardware: LEA_ATTR(_IMM) addresses the varying table with the record index (the vertex ID and instance ID as sources) and returns the address and the conversion descriptor in three staging registers that ST_CVT takes as its sources; LEA_ATTR and LD_VAR_FLAT use the `.auto` register format; ATEST writes the coverage both to its staging register and through the register block; BLEND returns the address of the following clause through the register block, which the allocation places in r48; BLEND's f32 colour takes four staging registers (`sr_count` 4); FEXP.f32 takes the argument as 8:24 fixed point and as a float; CSEL's sources are (left, right, value if true, value if false); BRANCHZ.i32.eq is taken when its source is zero. Record numbers (0 position, 1 to 35 linked varyings, 36 point size) are this unit's convention, which the wave 2 Bifrost family unit must follow when it lays out the attribute and varying descriptors |
| Bifrost back end: G71 transcendentals | Mali-G71 (NO_FP32_TRANSCENDENTALS) has no FRCP.f32, FRSQ.f32 or FEXP.f32; the replacement sequences (the table-based approximations of the older encodings) are not described by MaliShaderIsa.md, so RCP, RSQ, SQRT, DIV, EX2, LG2 and POW are refused with `Unsupported` there (the device falls back to the CPU renderer). SIN and COS need none of them and run on G71. `target_revision` can choose another chip |
| Bifrost back end: TEXC operand layout | Section 8.8 gives the descriptor but not TEXC's operands; resolved from Mesa's Bifrost compiler (`pan_nir_lower_tex.c`, `bifrost_compile.c`) and not checked on hardware: source 0 is the x coordinate, source 1 y (an immediate 0 for 1D targets), source 2 the descriptor; the optional staging inputs go in the order z, (y deltas), LOD/bias, (two gradient words), (shadow reference), array index, (texel offsets), (sampler index), (texture index), packed without gaps, and the results overwrite the same range (`staging="rw"`); the array index is an integer the shader rounds (nearest, ties to even, per OpenGL ES 3.2 section 8.14.2), the upper clamp being the texture descriptor's; `.skip` is left clear (helper threads run every texture). SAMP[n] uses sampler and texture index n, which the wave 2 Bifrost family unit must follow when it binds its tables. Discarded threads keep running as helpers (the clause header's terminate_discarded_threads stays clear), so a texture after KILL still has its derivatives |
| Bifrost back end: cube textures | Refused with `Unsupported`: the cube-map coordinate transform TEXC expects for dimension 0 is not described |
| Bifrost back end: not minimal | One operation per tuple (the other half a NOP); every message ends its clause and is waited for by the next one, so no message is in flight across a clause; no spilling (more than r0 to r47 hold is `TooLarge`); every clause ending a block reconverges. Correct per sections 8.3 to 8.5, but slower than a packing scheduler |
| Bifrost model shares the decoder | `FakeMaliIsaBifrostCore.hpp` reads the bytes through `decode_program` and `analyze_tuple` (checked against section 8 by `MaliIsaBifrostClauseTest` and `MaliIsaBifrostProgramTest`) and executes the disassembler's text; its semantics are written from the document and the facts above, so a misreading of an operand order would be shared by the back end and the model. Transcendentals are computed exactly; the test allows 2e-5 relative |
| Valhall model shares the decoder | `FakeMaliIsaValhallCore.hpp` reads the words through the codec and the disassembler (both checked against the tables by the codec and text sweeps) and executes the text form; its semantics are written from the document and the facts above, so a misreading of an operand order would be shared by the back end and the model |

## Integration requests

- `src/Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp` (`shader_parsed_source`): a successful `gcn::parse_tgsi` stores its null error
  pointer through `&out.message`, so `ShaderBinary::message` is null after a successful parse although the header calls it a static text. Every
  back end has to reset it (this unit's three do). `shader_parsed_source` should restore `""` on success.
- `src/Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp` (`shader_parsed_source`) and `gcn::parse_tgsi`: an allocation failure while
  parsing is reported as `ShaderError::Parse` with the message "out of memory". It should be `ShaderError::OutOfMemory`. The Valhall back end's
  allocation-failure test passes the parsed program in `ShaderSource::parsed`, so that this shared path is not part of it.
- A kernel that links the Valhall back end needs `src/Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.cpp` and `src/Emulation/SoftFloat.cpp`
  (the parser), which the Adreno ir3 unit already uses. The unit check lists them only in the test's sources.

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Arm/MaliIsa --clean
```

Last result (this pass): compile x86_64, aarch64, riscv64 with 0 warnings, loongarch64 with only the toolchain warnings above (45 over 25 sources,
all "triple-implied ABI conflicts with provided target-abi 'lp64s'");
`MaliIsaCodecTest`, `MaliIsaGpuIdTest`, `MaliIsaTextTest`, `MaliIsaProgramTest`, `MaliIsaAbiTest`, `MaliIsaTablesTest`, `MaliIsaBifrostClauseTest`,
`MaliIsaBifrostProgramTest`, `MaliIsaMidgardBundleTest`, `MaliIsaMidgardAsmTest`, `MaliIsaVaryingTest`, `MaliIsaValhallBackendTest` (73 701 checks),
`MaliIsaMidgardBackendTest` (40 969 checks; 944 vertex and 680 fragment runs on the model), `MaliIsaBifrostBackendTest` (42 862 checks), `MaliIsaConcurrencyTest` (8 threads x 60 compiles) passed under ASan and UBSan; `MaliIsaConcurrencyTest` also passed under TSan. Midgard: 2 000 random
programs read back through text; 1 152 bit flips of the canonical program, 682 decoding and read back. Bifrost: 2 926 008 of 4 000 000 random register blocks decode and encode back; 44 160 clause
bit flips (40 749 still a valid clause, each packing back to the flipped words); 8 833 PC-relative constant references read back; 3 000 random
programs (2 473 valid, 527 refused) agree with the scoreboard model.
