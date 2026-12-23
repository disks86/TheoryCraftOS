# NVIDIA shader instruction sets (NV50 to Blackwell): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa` (manifest `Driver.unit`, name `NvIsa`, namespace `hardware::nv_isa`) is a
library unit: it registers no driver of its own (no `register` line) and is linked by the NVIDIA device-family units of wave 2
(NV50Tesla, NVC0Fermi, NVE0Kepler, MaxwellPascal, TuringAndLater, Tegra), which call it to pick the encoder for a chip, encode and
frame shader code, fill the scheduling information, build the shader program header, place programs, and program and decode the SM
error registers. It is written from [docs/Hardware/Nvidia/ShaderIsa.md](../../Nvidia/ShaderIsa.md) and its companion tables. It is
built for every architecture (`arch: all`; Tegra parts are AArch64). **Nothing in it has run on hardware**: encodings and register
sequences are checked against the document (golden values worked out by hand from the tables) and against register models.

Wave 1 follow-up, implementation pass 4 of at most 6 for the review's defects (pass 1: B3, B4 and B5, the SM 2.x to SM 6.x compiler
`NvIsaPreVoltaBackend`; pass 2: B6, the NV50 compiler `NvIsaNv50Backend` with the program builder `NvIsaNv50Program`; pass 3: E12b for SM
5.x/6.x and SM 7.0+, the decoders and validators built from the NAK tables; this pass: E12c, the SM 2.x/3.0 and SM 3.2-3.7 decoders and the
Kepler scheduling-word validator, run by the SM 2.x to SM 6.x compiler on every instruction and on the framed program). Every item of the
checklist is ticked; what the document leaves open is listed under Open gaps with its cause. The checklist below is the plan, in bring-up
order; ticked items are implemented and tested.

## Checklist

Identification and resources (document 1, 5)

- [x] C1 Chipset id to SM, family (NAK grouping), NAK encoder and codegen emitter (1.1), including the pre-Fermi models (0x50, 0x80-0x9f,
  0xa0-0xa2, 0xa3-0xaf), GF110 (0xc8) as SM 2.0 and GH100 (0x180) as SM 9.0; ids outside every row rejected.
- [x] C2 Per-SM resources (1.2): warps and workgroups per SM, SMs per TPC (GP100 and Volta on), shared-memory configurations, register
  file per SM (GK210 131072, GK104 on 65536, before 32768); occupancy as NAK computes it (5.1).
- [x] C3 Register files (5.1): GPR limits (127 / 63 / 255 / 253), zero register, predicates and PT, carry, NV50 address registers, uniform
  GPRs (63 below SM 10.0, 80 from SM 10.0, URZ 63 or 255), uniform predicates, convergence barriers; register count for the hardware
  (+2 from Volta, at least 4); alignment of 2/3/4-register values.
- [x] C4 Guard predicate field per generation (5.2); NV50 condition-code guard and flags write fields; NV50 and NVC0 condition codes (6.1, 6.2).
- [x] C5 System registers (5.3): the indices NAK and codegen use, the field layouts (PRIM_TYPE, VARIABLE_RATE, VIRTCFG, VIRTID,
  INVOCATION_INFO), which are warp-uniform, the 64-bit clock read rule, the NV50 `mov $sr` indices.
- [x] C6 The envydis names of the whole S2R index space (5.3, SM 2.x/3.x and SM 5.x/6.x columns), for the decoder (E12).

Framing (6.1-6.5)

- [x] F1 Bit access to 64- and 128-bit instruction words: fields up to 64 bits wide anywhere, range-checked values, signed fields,
  fields split over two ranges.
- [x] F2 Kepler scheduling words (6.3): SM 3.0 and SM 3.2 base values and byte positions, the byte values (stall n, after AST, long
  wait, dual issue, TEXBAR), groups of 7 with NOP padding, label address `(n + n/7 + 1) * 8`, codegen's read-back cost.
- [x] F3 Maxwell/Pascal control words (6.4): three 21-bit fields per bundle, stall, yield, read/write barrier (7 = none), wait mask,
  reuse; bundles of 3 with NOP padding.
- [x] F4 Volta and later control fields in the instruction (6.5): stall 108:105, yield 109, barriers, wait mask, reuse; yield and reuse
  zero on SM 12.x.
- [x] F5 Branch offsets per generation (6.1-6.5): NV50 absolute targets in 4-byte units split 26:11 / 51:46, Fermi 24-bit relative at
  49:26, SM 3.2 46:23, SM 5.x 43:20, SM 7.0-9.0 BRA 81:34 in words, SM 10.0+ BRA split 23:16 + 81:34, BSSY 63:34; range checks.
- [x] F6 NV50 short/long pairing (6.1): short forms only for GPRs 0-63 and the other conditions listed, pairs kept 8-byte aligned,
  lengthening the neighbour; exit bit on the last instruction and EXIT folding.
- [x] F7 Maxwell branch target rule: a target never a control word (NAK: blocks start bundles; codegen: point 8 bytes further).

Encoders (companion tables)

- [x] E1 SM 7.0+ opcode and field tables generated from `ShaderIsa.Sm70Volta.md` (generator in the unit folder): all 891 rows of the 98
  NAK tables and 23 helper-field condition tables, and the 676 rows of the 81 codegen (GV100 emitter) tables, looked up at compile time by
  instruction, condition and field text (`sm70_opcode`, `sm70_field`, `sm70_field2`, `sm70_field_at`, `sm70_value`, `sm70_codegen_*`).
- [x] E2 SM 7.0+ ALU operand forms 1-7 (GPR, 32-bit immediate, constant buffer 53:38/58:54, uniform GPR), source modifiers, FP16
  swizzles, the uniform datapath forms (bit 91; 6-bit / 8-bit uniform register fields).
- [x] E3 SM 7.0+ arithmetic: FADD, FFMA, FMUL, FMNMX, FSET, FSETP, MUFU, DADD, DFMA, DMUL, DSETP, HADD2, HFMA2, HMUL2, HSET2, HSETP2,
  HMNMX2, IADD3(.X), IMAD(.WIDE), IMNMX, ISETP, LEA(.X), LOP3, PLOP3, POPC, FLO, BREV, BMSK, SHF, SGXT, IABS, IDP4.
- [x] E4 SM 7.0+ conversions and moves: F2F, F2FP, F2I, I2F, FRND, MOV, PRMT, SEL, SHFL, R2UR, REDUX, VOTE, MATCH.
- [x] E5 SM 7.0+ memory: LD, ST, ATOM/RED/CAS (memory order below and from SM 8.0, eviction priority, SM 9.0 float atomics, shared
  atomics), LDC/ULDC (bindless, SM 10.0 forms), LDCG, CCTL, MEMBAR, AL2P, ALD, AST, IPA (11.4 modes), ISBERD, ISBEWR, LDTRAM, PIXLD, S2R, CS2R.
- [x] E5b SM 7.0+ LDSM and MOVM.
- [x] E6 SM 7.0+ texture and surface: TEX, TLD, TLD4, TMML, TXD, TXQ, SULD, SUST, SUATOM (SM 10.0 opcodes and bit 91 bindless forms).
- [x] E7 SM 7.0+ control: BRA (and the uniform-predicate form), BSSY, BSYNC, BREAK, BMOV, BCLEAR, WARPSYNC, EXIT, KILL, BAR (SYNC,
  ARRIVE, RED with id/count in registers or immediates), NOP, OUT, OUT.FINAL, NANOSLEEP.
- [x] E7b SM 7.0+ the ray-tracing TTU operations, HMMA, IMMA.
- [x] E8a SM 5.x/6.x encoder (`ShaderIsa.Sm50Maxwell.md`): generated tables (836 NAK rows of 87 tables, 1216 rows of the 120 GM107 codegen
  tables), the register / constant-buffer / 19-bit / 32-bit immediate forms, the three-source forms with a constant-buffer source 2; FADD,
  FFMA, FMUL, FMNMX, RRO, MUFU, FSET, FSETP, FSWZADD, DADD, DFMA, DMNMX, DMUL, DSETP, BFE, FLO, IADD(.X), IMAD, IMUL, IMNMX, ISETP, LOP,
  POPC, SHF, SHL, SHR.
- [x] E8b SM 5.x/6.x conversions and moves: F2F, F2I, I2F, I2I, MOV, PRMT, SEL, SHFL, PSETP.
- [x] E8c SM 5.x/6.x memory and attributes: LD, ST (global, local, shared; 64-bit addresses, cache operations), ATOM / RED / ATOMS and
  their compare-and-swap forms, LDC (modes, typed), CCTL (global, shared), MEMBAR, AL2P, ALD, AST, IPA (modes, locations, the indexed and
  saturating codegen forms), ISBERD, PIXLD, S2R, CS2R, OUT (register, immediate and constant stream); vector registers aligned (5.1).
- [x] E8d SM 5.x/6.x texture and surface: TEX, TLD, TLD4, TMML, TXD, TXQ in their bound and bindless forms, SULD and SUST (binary and
  formatted, register or immediate handle), SUATOM (and its reduction and compare-and-swap forms).
- [x] E8e SM 5.x/6.x control: BRA, SSY, SYNC, BRK, PBK, CONT, PCNT, EXIT, BAR (NAK's BAR.SYNC and the GM107 codegen arrive, count and
  reduction forms), KILL, NOP, VOTE.
- [x] E9 SM 3.2-3.7 encoder (`ShaderIsa.Sm32Kepler.md`): operand-order forms, short immediates. Split:
  - [x] E9a arithmetic and the ALU operand forms (`NvIsaSm32Encoder.cpp`, `NvIsaSm32Writer.hpp`, `NvIsaSm32Table.hpp`): FADD (and the 32-bit
    immediate form), FFMA, FMUL (and 32-bit), FMNMX, RRO, MUFU, FSET, FSETP, FSWZ, DADD, DFMA, DMNMX, DMUL, DSETP, BFE, FLO, IADD / IADD.X (and
    32-bit), IMAD, IMUL (and 32-bit), IMNMX, ISETP, LOP (and 32-bit), POPC, SHF, SHL, SHR; register (order 3), reg / c[] / reg (order 1),
    reg / reg / c[] (order 2) and 19-bit immediate forms. NvIsaSm32EncoderTest.
  - [x] E9b conversions and moves (`NvIsaSm32Moves.cpp`): F2F, F2I, I2F, I2I (register and c[] forms, 64-bit pairs), MOV (register, c[],
    32-bit immediate), SEL, PRMT (all three operand forms), SHFL (register and immediate lane / mask), PSETP. VOTE is in E9e. P2R, R2P and
    CSETP are not in the SM 3.2 document tables (NAK does not emit them for Kepler), so the unit has none. NvIsaSm32MovesTest.
  - [x] E9c memory and attributes (`NvIsaSm32Memory.cpp`): LD / ST (global, local, shared), LDS.LOCK, STS.UNLOCK, ATOM (global, CAS 32 / 64),
    LDC, CCTL (global, shared), MEMBAR, AL2P, ALD, AST, IPA, PIXLD, S2R, OUT, VILD, SUCLAMP, SUBFM, SUEAU, IMADSP, SULDGA, SUSTGA.
    NvIsaSm32MemoryTest.
  - [x] E9d textures (`NvIsaSm32Texture.cpp`): TEX, TLD, TLD4, TMML, TXD, TXQ, bound and bindless. NvIsaSm32TextureTest.
  - [x] E9e control (`NvIsaSm32Control.cpp`): BRA, SSY, PBK, PCNT, SYNC, BRK, CONT, EXIT, KIL, NOP, BAR (sync, arrive, reductions, register and
    immediate id / count), TEXDEPBAR, VOTE. NvIsaSm32ControlTest.
- [x] E10 SM 2.x / 3.0 encoder (`ShaderIsa.Sm20Fermi.md`): unit field, source-1 kinds, 20-bit and Imm32 forms. Split:
  - [x] E10a arithmetic and the operand forms (`NvIsaSm20Encoder.cpp`, `NvIsaSm20Writer.hpp`, `NvIsaSm20Table.hpp`): FADD, FFMA, FMUL (and
    their 32-bit immediate forms), FMNMX, RRO, MUFU (no SQRT / TANH), FSET, FSETP, FSWZ, DADD, DFMA, DMNMX, DMUL, DSETP, BFE, FLO, IADD
    (carry in / out), IMAD, IMUL, IMNMX, ISETP, LOP (and LOP32I), POPC, SHL, SHR; register, c[] (kind 1), c[] src2 (kind 2) and 20-bit
    immediate (kind 3) forms. NvIsaSm20EncoderTest.
  - [x] E10b conversions and moves (`NvIsaSm20Moves.cpp`): F2F, F2I, I2F, I2I (64-bit pairs, F16 halves), MOV (and MOV32I), PRMT, SEL,
    SHFL (SM 3.0 split predicate), PSETP. NvIsaSm20EncoderTest.
  - [x] E10c memory and attributes (`NvIsaSm20Memory.cpp`): LD / ST (global with 64-bit addresses, local, shared), LDS.LOCK and STS.UNLOCK
    (SM 2.x and SM 3.0 forms), ATOM / RED (global; U32, S32, and U64 Add / Exch / CAS on SM 2.x; CAS), LDC, CCTL, MEMBAR, AL2P, ALD, AST,
    IPA, PIXLD, S2R, OUT, VILD, SUCLAMP, SUBFM, SUEAU, IMADSP, SULDGA, SUSTGA. NvIsaSm20MemoryTest.
  - [x] E10d textures (`NvIsaSm20Texture.cpp`): TEX, TLD, TLD4, TMML, TXD, TXQ, bound (8-bit index) and bindless. NvIsaSm20MemoryTest.
  - [x] E10e control (`NvIsaSm20Control.cpp`): BRA, SSY, PBK, PCNT, SYNC, BRK, CONT, EXIT, KIL, NOP, BAR (sync, arrive, reductions with
    their GPR / predicate results), TEXDEPBAR (SM 3.0 only), VOTE. NvIsaSm20ControlTest.
- [x] E11 NV50 encoder (`ShaderIsa.Nv50Tesla.md`, `ShaderIsa.Nv50Envydis.md`): long and short forms, source-file bits, flow control.
  - [x] E11a operands (`NvIsaNv50Writer.hpp`, `NvIsaNv50Encoder.cpp`): FlagsRd / FlagsWr, setDst (GPR, o[], discard), setSrcFileBits in
    all six modes (a[], p[] with $a, s[] with its element size, c[0..15] in source 1 or 2, the immediate form), setAReg16 ($a1-$a4), the
    add form (source 1 in slot 2), the immediate form (33:32 = 3), the short form (GPRs 0-63, unguarded, no flags, all lanes, three-source
    forms with dst == src2). Every bit is written once (a field over a written bit fails the encode). NvIsaNv50EncoderTest.
  - [x] E11b arithmetic (`NvIsaNv50Encoder.cpp`): FADD/FSUB, FMUL, FMAD, DADD, DMUL, DFMA (GT200), integer add/sub/subr/addc (b16, b32),
    IMUL and IMAD 16 x 16 (signed, saturated), ISAD, MIN/MAX (f32, f64, u16, s16, u32, s32), SET (float with unordered conditions, integer),
    CVT (the 71 rows, built from the generated table at compile time, with roundings, neg, abs, sat and the byte-source bit 46),
    PRESIN/PREEX2, RCP/RSQ/LG2/SIN/COS/EX2, NOT/AND/OR/XOR (b16, b32, inverted sources, immediates), SHL/SHR (signed, immediate), ARL,
    AADD, MOV (GPR, o[], immediate, $c to and from GPR, $a to GPR, lane masks), RDSV, VOTE. NvIsaNv50EncoderTest.
  - [x] E11c memory (`NvIsaNv50Memory.cpp`): LD from a[], p[], s[] (G84+ and the G80 MOV form; LOCK on SM 1.2), c[] with $a, l[], g[];
    ST to o[], g[], l[], s[] (UNLOCK on SM 1.2); PFETCH (GPR and $a), INTERP (flat, linear, perspective, centroid, $a index, short form),
    QUADOP, ATOM / RED on g[] (all ten operations, 64-bit on SM 1.2), TEX (bias, lod, fetch, gather and query-lod on GT21x, cube, offsets,
    live and deriv flags), TXQ, TEXPREP (GT21x). NvIsaNv50MemoryTest.
  - [x] E11d flow and program (`NvIsaNv50Control.cpp`): BRA (direct, predicated; indirect through c[] on GT21x), CALL, RET, PREBREAK,
    BREAK, JOINAT, PRERET (GT21x), QUADON, QUADPOP, TRAP, BRKPT, DISCARD, BAR (barrier, thread count, inc, wait), EMIT, RESTART, NOP, EXIT;
    `nv50_patch_target` for the code addresses after layout, `nv50_emit` writing a laid-out program (`nv50_layout`) with folded and
    appended EXITs. NvIsaNv50ControlTest.
- [x] E12 Decoder of each encoder's output for the forms it emits (the validator the backends run before code leaves the unit; the
  parser tests with truncation and bit flips).
  - [x] E12a NV50 (`NvIsaNv50Decoder.hpp/.cpp`): the envydis tables walked from [root] with the first-match rule and the ptype / fmask
    restrictions, every operand kind, an account of the bits read (`unused_bits`), `nv50_validate` for a whole program. Tests: hand-written
    words, restrictions, truncation, every single-bit flip of eight encoder outputs, and a sweep of several thousand arithmetic and memory
    encodes that must all decode with every bit read. NvIsaNv50DecoderTest.
  - [x] E12b SM 5.x/6.x and SM 7.0+ (`NvIsaDecoder.hpp/.cpp`, tables `NvIsaSm70DecodeRows.inc` and `NvIsaSm50DecodeRows.inc` generated by
    `generate_decoders.py` from the NAK tables of ShaderIsa.Sm70Volta.md and ShaderIsa.Sm50Maxwell.md): each table's condition paths are
    resolved into entries (opcode mask and value, shader-model range from `e.sm` / `has_ugpr` clauses, the rows that hold for the entry,
    the rows behind operand conditions kept as possible fields), the SM 7.0+ ALU forms 1-7 and the uniform datapath (6.5), the guard and
    the control fields (6.4, 6.5), enumerated values checked against their tables, fixed rows checked, an account of the bits read; the
    most constrained matching entry wins. `validate_program` walks Volta instructions and Maxwell bundles (control word bit 63, barrier
    6). Both compilers decode every instruction before code leaves the unit (`an instruction the decoder does not accept`). Tests:
    NvIsaDecoderTest (hand-written words, shared opcodes, shader-model gating, every truncation of instructions and programs, every
    single-bit flip of encoder outputs on eight generations, 60000 random words, framed programs); every encode of NvIsaSm70EncoderTest,
    NvIsaSm70TextureTest, NvIsaSm50EncoderTest, NvIsaSm50MemoryTest and NvIsaSm50TextureTest and every program the compiler tests build
    is decoded (`tests/FakeNvIsaDecodeCheck.hpp`).
  - [x] E12c SM 2.x / 3.0 and SM 3.2-3.7 (`NvIsaDecoder.hpp/.cpp`, tables `NvIsaSm20DecodeRows.inc` and `NvIsaSm32DecodeRows.inc` generated
    by `generate_decoders.py` from the NAK tables of ShaderIsa.Sm20Fermi.md and ShaderIsa.Sm32Kepler.md): the Fermi form rows ("form A / B,
    unit, opcode", "(no dst)", "imm32") become entries whose opcode includes the unit (2:0), decoded with the 6.2 operand layout (source-1
    kinds 0-3 at 47:46, c[] at 45:26, the 20-bit immediate with its sign at 45, source 2 at 54:49, the 32-bit immediate at 57:26); the SM 3.2
    ALU rows ("0x... (immediate form) / 0x... (register or c[] form)") become two entries each (selector 1 with the 19-bit immediate and its
    sign at 59; selector 2 with the operand order at 63:62: registers, c[] as source 1, c[] as source 2); the unit and form-selector rows of
    the single-form tables join the opcode. The forms the encoders take from the codegen tables are accepted with values read from those
    rows (32-bit address atomics, CCTL's opcodes, the SM 2.x lock pair, BAR's result, immediates and sub-operations, the SM 3.2 local / shared
    LD and ST opcodes, the SM 3.2 bound TLD / TMML / TXD, IPA's index and saturate). `sm20_decode`, `sm32_decode`, `decode_instruction`;
    `validate_program` walks Fermi code, and Kepler groups whose scheduling word must have its generation's fixed bits, bytes with a
    documented meaning (`kepler_byte_known`) and never dual issue on two instructions in a row (6.3). Among the entries that match, one
    that reads every set bit wins over one that leaves some unread (NAK's BAR.SYNC beside codegen's BAR with a result register), then
    the most constrained. `NvIsaPreVoltaBackend` decodes every instruction it emits on all of SM 2.x to 6.x and validates the framed
    Kepler and Maxwell programs (`a scheduling word or instruction the validator does not accept`). Tests: NvIsaSm20DecoderTest
    (hand-written words for every operand kind and order, the codegen forms, model gating, refusals, truncation, every single-bit flip of
    eight encoder outputs on SM 2.0, 3.0, 3.2 and 3.5, 120000 random words, Fermi and Kepler programs with bad scheduling words); every
    encode of the eight SM 2.x / 3.2 encoder tests and every program NvIsaPreVoltaBackendTest compiles is decoded
    (`tests/FakeNvIsaDecodeCheck.hpp`).

Scheduling (6.3, 6.6)

- [x] S1 Fixed- and variable-latency classification; the scoreboard-exempt list.
- [x] S2 Scoreboards: write and read scoreboards, six of them, the oldest freed when all are busy; wait masks; branches and EXIT wait
  on all.
- [x] S3 Stall counts: Kepler, Maxwell/Pascal, Volta/Hopper fixed latencies; across blocks; NOP splitting above the generation's maximum.
- [x] S4 Turing, Ampere/Ada and Blackwell latency tables generated from `ShaderIsa.Latencies.md`; the SM 12.x adjustment applied to all
  Blackwell lookups; stand-in reader categories.
- [x] S5 Stall-2 NOP after long-execution instructions (with the execution latencies of each generation; not after TTUMACROFUSE);
  yield on BAR, BSYNC, NANOSLEEP.
- [x] S6 The serial debug scheme (6.6) as a selectable mode.
- [x] S7 Kepler: TEXDEPBAR insertion from the texture queue (n at most 62); SM 3.0 MEMBAR waits for predicate and carry writes.

Program header, memory, placement (7, 9, 11)

- [x] H1 SPH field tables generated from `ShaderIsa.ProgramHeader.md` (versions 3 and 4, types 1 and 2, arrays with their stride).
- [x] H2 SPH builder: type, version (4 from SM 7.3), shader type per stage (task, mesh), SASS version 1, MRT, kills pixels, store and
  load/store and FP64 flags (version 3 positions also in version 4), local memory low size (16-byte rounding, 24 bits, high size 0),
  CRS size from the nesting depth (NAK formula, version 3 only), per-patch count in both places, threads per input primitive, output
  topology, max output vertices, STORE_REQ range, ISBE space sharing (bit 25) and passthrough (bit 24), IMAP/OMAP from attribute
  addresses (11.2) with the pixel interpolation modes, OMAP targets, sample mask, depth, tessellation coordinate OMAP bits forced for
  tessellation evaluation, version 4 interlock and inner coverage, mesh per-primitive geometry header; compute has none.
- [x] H3 Attribute address space (11.2) and pixel output register assignment (11.3) as functions the backends use.
- [x] H4 Interpolation mode and sample mode encodings and positions (11.4), SELP select-predicate bit per generation.
- [x] H5 Program placement (7): Fermi 0x40, Kepler-Volta first instruction 0x80 (header at 0x30), Turing 0x80; codegen's allocation
  offsets; constant data appended (64 / 256 bytes); relocation entries `(word & ~mask) | ((base + offset) shifted & mask)`.
- [x] H6 Constant-buffer conventions (11.5): NVK root table offsets and the Turing buffer-24 mapping, Gallium nvc0 and nv50 layouts.
- [x] H7 What the compiler hands the driver (17): register count, barrier count, local and CRS sizes, compute, pixel, tessellation,
  mesh, task and vertex-pipeline items, as `ShaderMetadata::target` words named in the unit's header.
- [x] H8 Local-memory and CRS sizing for the class methods and QMD (9): low area only, 16-byte rounding, shared memory 256-byte
  granularity, Ampere and later shared/L1 configurations.

Shader errors (14)

- [x] X1 Enabling SM error reporting per generation and per GPC/TPC (Fermi-Kepler, Maxwell, Pascal, Volta-Ampere values), including
  the writes of TPC + 0x508/0x50c/0x084 before it; the nvgpu Volta warp report mask as an option; both masks 0 for
  SET_SHADER_EXCEPTIONS off; broadcast offsets.
- [x] X2 Trap decoding and clearing: TPC exception status (TEX, SM, POLY, L1C, MPC, unknown bits), warp error code and names (0x01-0x20),
  Pascal address-valid / type, Volta warp id / address type / 64-bit PC, global error bits, SM_TPC_ESR_SM_SEL; clear per generation
  (TEX/POLY/L1C/MPC 0xc0000000, warp ESR 0, global ESR written back, on every generation as Linux does); SM_CFG and SM_ARCH decode.

Compiler back ends (upper interface, contract 4.4)

- [x] B1 TGSI to a scalar SSA-free IR (`NvIsaIr.hpp/.cpp`): one value per TGSI temporary or output component (so IF / ELSE needs no
  merges), swizzles and modifiers folded into operands, CONST[i].c as `c[1][16 i + 4 c]`, immediates as bit patterns (no float
  arithmetic in the unit), saturation folded into the producing FADD / FMUL / FFMA, comparisons as a predicate plus SEL, every TGSI
  opcode the parser accepts for the two stages (arithmetic, transcendental, compare, integer, bit, conversions, TEX / TXB / TXL,
  KILL / KILL_IF, IF / ELSE / ENDIF), the attribute addresses of 11.2; linear-scan register allocation over first-to-last-appearance
  ranges (valid because TGSI here has no loops) with width alignment (register_alignment), a reserved low range for pixel outputs, and
  TooLarge past the generation's GPR or predicate count. NvIsaIrTest runs the IR on a one-thread model before and after allocation.
- [x] B2 `IShaderBackend` for SM 7.0 to SM 12.x (`NvIsaSm70Backend.hpp/.cpp`), vertex and fragment: legalisation to the 128-bit operand
  forms, MUFU.SIN / COS in turns, perspective inputs as IPA.PASS x w, IF / ELSE / ENDIF as BSSY B<depth> / @!P BRA / BRA / BSYNC (16
  levels), KILL, textures through the bindless handle in `c[2][4 sampler]` (from SM 7.3 through the uniform datapath: ULDC into UR0,
  MOV), packed texture sources (layer as an integer first), pixel outputs MOVed into the 11.3 registers before EXIT, vertex outputs by
  AST; blocks and successors for the scheduler, control fields and branch offsets after layout, the SPH (version 3 / 4) in front, and
  the metadata: ShaderInfo words 0-20 plus backend words 21-25. NvIsaSm70BackendTest.
- [x] B3 `IShaderBackend` for SM 5.x/6.x, B4 for SM 3.2-3.7, B5 for SM 2.x/3.0 (`NvIsaPreVoltaBackend.hpp/.cpp`, one emitter templated
  on the three encoders, which share the SM 5.x operation structures), vertex and fragment. Legalisation to the 64-bit operand forms:
  source 0 always a register; immediates only in source 1, 20-bit (a float with its low 12 bits zero, an integer that sign-extends from
  20 bits) except the 32-bit forms of FADD / FMUL / IADD / IMUL / LOP / MOV (none with the modifiers those forms lack); c[] only in source
  1 (or source 2 of FFMA / IMAD, never both); commutative operands swapped before anything is moved; FFMA / FMUL product signs folded;
  three-source IADD and double negation split; LOP3 tables decomposed into two-input LOPs (`pre_volta_lop`, all 16 functions of two
  inputs with source inversion, PassB last since LOP32I lacks it); shift counts masked to 0-31; MUFU.SQRT only from SM 5.2 (RSQ + RCP
  before). Emission: RRO.SINCOS / RRO.EX2 before MUFU; F2F rounding for FRND; I2I.ABS; IMUL + IMUL.HI for the wide product; IPA with the
  11.4 modes (constant, linear PASS, perspective by PASS a[0x7c] and RCP, then MULW with w); IF / ELSE / ENDIF as SSY merge, @!P BRA else,
  THEN, SYNC, ELSE, SYNC (64 levels; the CRS size in the header and ShaderInfo); KIL; texture sources packed per generation (Maxwell:
  [layer, coords] and [handle, bias or level]; Kepler: one stream [handle, layer, coords, lod] split over two vectors; Fermi: bound
  texture slot, [layer, coords, lod]); TEXDEPBAR from the scheduler on Kepler. Placement: in order on Fermi (0x40 program alignment);
  `schedule_program` with Kepler scheduling bytes per 7 instructions or Maxwell control words per 3, every Maxwell block padded to a bundle
  start (F7, so no branch lands on a control word); branch offsets after layout. Metadata as B2 (ShaderInfo words 0-20, backend words
  21-25). NvIsaPreVoltaBackendTest: the LOP mapping for all 256 tables, the legalised IR of eight programs run on the IR model before and
  after legalisation and allocation for nine chips (GF100 to GP10B), operand-form invariants, 64 random three-input LOP3s, then whole
  compiles: header, framing bits, EXIT, SSY / BRA / SYNC targets, RRO before MUFU.SIN, TEXDEPBAR on Kepler only, ALD / AST and header of
  a pass-through program against the unit's own builders, register pressure on the 63-register files, code-size limit, generation and
  stage errors, and out of memory at every allocation.
- [x] B6 `IShaderBackend` for NV50 (`NvIsaNv50Backend.hpp/.cpp`) over `Nv50ProgramBuilder` (`NvIsaNv50Program.hpp/.cpp`). The builder
  takes encoded instructions and labels, orders blocks, pairs short forms and places the exit bit through `nv50_layout`, writes absolute
  targets (6.1, 4-byte units at 26:11 and 51:46) with `nv50_patch_target`, and gives PRERET natively on GT21x and before it as codegen's
  PRERETEmu (at the site BRA target + 8; at the target BRA target + 16 and CALL site + 8, so a later RET lands at target + 16);
  `nv50_relocate` adds the program's place in the code segment afterwards. The compiler: TGSI lowered to the IR, `legalize_nv50` (no
  zero register; FADD / FMUL / FMAD without absolute value; MIN / MAX / SET without immediates; 32-bit IMUL / IMAD / UMUL_HI built from
  16 x 16 multiplies of half registers, shifts, masks and adds; three-input LOP3 by Shannon expansion into AND / OR / XOR with inverted
  sources, NOT or MOV; shift counts masked; SQRT as RSQ then RCP; PRESIN / PREEX2 before SIN / COS / EX2; textures in place in the
  destination vector with the cube direction divided by its largest magnitude and the array layer as U32 clamped to 511, level 0 for
  implicit-lod lookups in vertex programs; perspective INTERP with 1 / linear w), register allocation in R0-R62 and $c0-$c3, the NV50
  attribute layout (packed a[] with VP_ATTR_EN, VERTEXID then INSTANCEID; o[] by output; v[] position components, non-flat then flat
  inputs; colour n in R(4 n), depth after), IF / ELSE / ENDIF as JOINAT, a BRA on the inverted predicate and a NOP with the join bit,
  KILL as DISCARD, and every emitted word validated by the envydis-table decoder before it leaves the unit. Metadata as B2 plus NV50
  words 26-31 (VP_ATTR_EN, system values, position mask, interpolant counts, result count, flags, code targets).
  NvIsaNv50ProgramTest: loops and forward branches run on an NV50 thread model (`tests/FakeNvIsaNv50Machine.hpp`), PRERET native on GT215
  and emulated on G80 / G84 / GT200 run end to end (a RET after it and the fall-through into the target), every word validated, open-ended
  code, relocation with truncation and bit-flip cases, misuse errors, out of memory at every allocation. NvIsaNv50BackendTest: the 16 x 16
  multiplies against 32- and 64-bit products for 121 operand pairs, all 256 LOP3 tables, eleven programs legalised and run on the IR model
  before and after legalisation and allocation, then compiled for G80, G84, GT200 and GT215 and run on the NV50 model against the lowered
  IR through the attribute and result layout, metadata words, relocation of a compiled program, generation / stage / cube-array / register
  pressure / code-size errors, out of memory at every allocation.
- [x] B7 Integer division inline (11.6 recurrence), as NAK does: `emit_udiv` / `emit_idiv` in `NvIsaIr.cpp` (I2F.U32, MUFU.RCP, scale by
  0x4f7ffffe, F2I.U32, one Newton step with IMAD.WIDE high words, two corrections, D3D's 0xffffffff for division by zero; the signed
  form through IABS and the sign of the dividend or of a ^ b). Checked on edge operands and 20000 random pairs with an exact and a
  faithfully rounded reciprocal (up and down). TGSI has no division opcodes yet (see Integration requests), so only the builder reaches it.

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| 1.1 generations, 1.2 resources, 5.1 register files, 5.2 guard, 6.1/6.2 condition codes | `NvIsaGeneration.hpp/.cpp` | NvIsaGenerationTest | complete |
| 5.3 system registers, the envydis names of the S2R index space and the NV50 `mov $sr` space | `NvIsaSystemRegisters.hpp/.cpp` | NvIsaGenerationTest | complete |
| 6.1-6.5 bit fields, scheduling words, control words, control fields, branch offsets; 16 Maxwell branch targets | `NvIsaBits.hpp`, `NvIsaFraming.hpp/.cpp` | NvIsaFramingTest | complete for F1-F5, F7 (F6 in `NvIsaNv50Layout`) |
| `ShaderIsa.Sm70Volta.md` NAK and codegen tables | `NvIsaSm70Table.hpp`, `NvIsaSm70Rows.inc`, `NvIsaSm70CodegenRows.inc` (generated by `generate_tables.py`) | NvIsaSm70TableTest | complete |
| 6.5 operand forms, SM 7.0+ ALU, conversion, control instructions | `NvIsaSm70Encoder.hpp/.cpp`, `NvIsaSm70Writer.hpp` (internal) | NvIsaSm70EncoderTest | complete for E2-E4, E7 |
| SM 7.0+ memory, attribute and interpolation instructions | `NvIsaSm70Memory.cpp` | NvIsaSm70EncoderTest | complete for E5 |
| SM 7.0+ textures, surfaces, LDSM, MOVM, TTU, HMMA, IMMA | `NvIsaSm70Texture.cpp` | NvIsaSm70TextureTest | complete for E5b, E6, E7b |
| 11.1 shader program header, `ShaderIsa.ProgramHeader.md` | `NvIsaProgramHeader.hpp/.cpp`, `NvIsaSphFields.hpp` (generated by `generate_tables.py`) | NvIsaProgramHeaderTest | complete for H1-H2 |
| 14 shader errors | `NvIsaSmErrors.hpp/.cpp` | NvIsaSmErrorsTest | complete against the register model |
| 11.2 attribute addresses, 11.3 pixel outputs, 11.4 interpolation fields and SELP bit, NV50 per-sample and alpha fixups | `NvIsaInterface.hpp/.cpp` | NvIsaInterfaceTest | complete for H3-H4 |
| 7 placement and relocations, 9 local/CRS/shared sizes and shared configurations | `NvIsaPlacement.hpp/.cpp` | NvIsaInterfaceTest | complete for H5, H8 |
| 11.5 constant-buffer conventions (NVK root table, Turing buffer 24, Gallium nvc0 and nv50) | `NvIsaConstantBuffers.hpp` | NvIsaInterfaceTest | complete for H6 |
| 17 what the compiler hands the driver, as 21 `ShaderMetadata::target` words | `NvIsaShaderInfo.hpp/.cpp` | NvIsaInterfaceTest | complete for H7 (xfb attribute lists: gap) |
| 6.6 latency classes and numbers; `ShaderIsa.Latencies.md` | `NvIsaSchedIr.hpp`, `NvIsaLatency.hpp/.cpp`, `NvIsaLatencyTables.inc` (generated by `generate_latencies.py`) | NvIsaLatencyTest | complete for S1, S4, S5 (execution latencies) |
| 6.3, 6.4, 6.6 scheduler: scoreboards, waits, stalls, NOPs, yield, TEXDEPBAR, serial mode | `NvIsaScheduler.hpp/.cpp` | NvIsaSchedulerTest | complete for S2, S3, S5-S7 |
| 6.1 NV50 short/long pairing, the exit and join bits, EXIT folding | `NvIsaNv50Layout.hpp/.cpp` | NvIsaNv50LayoutTest | complete for F6 |
| `ShaderIsa.Sm50Maxwell.md` NAK and GM107 codegen tables; SM 5.x/6.x arithmetic, conversions and moves | `NvIsaSm50Table.hpp`, `NvIsaSm50Rows.inc`, `NvIsaSm50CodegenRows.inc` (generated by `generate_tables.py`), `NvIsaSm50Encoder.hpp/.cpp`, `NvIsaSm50Control.cpp`, `NvIsaSm50Writer.hpp` (internal) | NvIsaSm50EncoderTest | complete for E8a, E8b, E8e |
| SM 5.x/6.x memory, attributes, interpolation, system values, OUT | `NvIsaSm50Memory.cpp` | NvIsaSm50MemoryTest | complete for E8c |
| SM 5.x/6.x textures and surfaces | `NvIsaSm50Texture.cpp` | NvIsaSm50TextureTest | complete for E8d |
| `ShaderIsa.Sm32Kepler.md` NAK and GK110 codegen tables | `NvIsaSm32Table.hpp`, `NvIsaSm32Rows.inc`, `NvIsaSm32CodegenRows.inc` (generated by `generate_tables.py`); SM 3.2-3.7 encoder: `NvIsaSm32Encoder.hpp/.cpp` (arithmetic), `NvIsaSm32Moves.cpp`, `NvIsaSm32Memory.cpp`, `NvIsaSm32Texture.cpp`, `NvIsaSm32Control.cpp`, `NvIsaSm32Writer.hpp` (internal) | NvIsaSm32EncoderTest, NvIsaSm32MovesTest, NvIsaSm32MemoryTest, NvIsaSm32TextureTest, NvIsaSm32ControlTest | complete |
| `ShaderIsa.Sm20Fermi.md` NAK and NVC0 codegen tables | `NvIsaSm20Table.hpp`, `NvIsaSm20Rows.inc`, `NvIsaSm20CodegenRows.inc` (generated by `generate_tables.py`); SM 2.x / 3.0 encoder: `NvIsaSm20Encoder.hpp/.cpp` (arithmetic), `NvIsaSm20Moves.cpp`, `NvIsaSm20Memory.cpp`, `NvIsaSm20Texture.cpp`, `NvIsaSm20Control.cpp`, `NvIsaSm20Writer.hpp` (internal) | NvIsaSm20EncoderTest, NvIsaSm20MemoryTest, NvIsaSm20ControlTest | complete |
| `ShaderIsa.Nv50Tesla.md` codegen tables, `ShaderIsa.Nv50Envydis.md` decoding tables | `NvIsaNv50Table.hpp`, `NvIsaNv50CodegenRows.inc`, `NvIsaNv50EnvydisRows.inc` (generated by `generate_tables.py`) | NvIsaNv50EncoderTest | complete |
| NV50 encoder: operands, arithmetic, moves; memory, attributes, textures; flow control, EXIT, the program writer | `NvIsaNv50Encoder.hpp/.cpp`, `NvIsaNv50Memory.cpp`, `NvIsaNv50Control.cpp`, `NvIsaNv50Writer.hpp` (internal) | NvIsaNv50EncoderTest, NvIsaNv50MemoryTest, NvIsaNv50ControlTest | complete for E11 |
| NV50 decoder and validator | `NvIsaNv50Decoder.hpp/.cpp` | NvIsaNv50DecoderTest | complete for E12a |
| SM 2.x/3.0, SM 3.2-3.7, SM 5.x/6.x and SM 7.0+ decoders and validators | `NvIsaDecoder.hpp/.cpp`, `NvIsaDecodeTable.hpp`, `NvIsaSm70DecodeRows.inc`, `NvIsaSm50DecodeRows.inc`, `NvIsaSm32DecodeRows.inc`, `NvIsaSm20DecodeRows.inc` (generated by `generate_decoders.py`) | NvIsaDecoderTest, NvIsaSm20DecoderTest; the encoder and compiler tests through `tests/FakeNvIsaDecodeCheck.hpp` | complete for E12b, E12c |
| Scalar IR, TGSI lowering, register allocation, 11.6 integer division | `NvIsaIr.hpp/.cpp` | NvIsaIrTest (model: `tests/FakeNvIsaIrMachine.hpp`) | complete for B1, B7 |
| SM 7.0+ `IShaderBackend` (Volta to Blackwell, uniform datapath from SM 7.3) | `NvIsaSm70Backend.hpp/.cpp` | NvIsaSm70BackendTest, NvIsaThreadTest (threads, TSan; all three backends) | complete for B2 |
| SM 5.x/6.x, SM 3.2-3.7, SM 2.x/3.0 `IShaderBackend` | `NvIsaPreVoltaBackend.hpp/.cpp` | NvIsaPreVoltaBackendTest | complete for B3-B5 |
| NV50 program builder (labels, PRERET emulation, relocation) and NV50 `IShaderBackend` | `NvIsaNv50Program.hpp/.cpp`, `NvIsaNv50Backend.hpp/.cpp` | NvIsaNv50ProgramTest, NvIsaNv50BackendTest (models: `tests/FakeNvIsaNv50Machine.hpp`, `tests/FakeNvIsaIrMachine.hpp`) | complete for B6 |

Decisions a reader needs first:

- The unit follows NAK where NAK and codegen differ (stall bytes, padding, scoreboards), since NAK is what NVK passes conformance with; codegen's
  values appear only where the document gives no NAK rule (the Kepler byte read-back cost, the Maxwell dense-packing branch rule).
- The SM 7.0+ encoder takes every opcode and field position from the generated rows through compile-time lookups keyed by the document's
  own text, so a regenerated table that moves or renames a field stops the build instead of producing wrong code.
- `generate_tables.py` reads the companion files; `python3 -I src/Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/generate_tables.py` writes
  `NvIsaSphFields.hpp` (493 fields), `NvIsaSm70Rows.inc` (122 headings, 891 rows; only the "Condition" tables of the helper encodings are
  taken, the selector tables are prose) and `NvIsaSm70CodegenRows.inc` (81 tables, 676 rows), and from `ShaderIsa.Sm50Maxwell.md` `NvIsaSm50Rows.inc` (87 headings, 836 rows) and `NvIsaSm50CodegenRows.inc`
  (120 tables, 1216 rows), looked up by `NvIsaSm50Table.hpp`, and from `ShaderIsa.Sm32Kepler.md` `NvIsaSm32Rows.inc` (90 headings, 679 rows)
  and `NvIsaSm32CodegenRows.inc` (76 tables, 823 rows), looked up by `NvIsaSm32Table.hpp`, and from `ShaderIsa.Sm20Fermi.md`
  `NvIsaSm20Rows.inc` (88 headings, 599 rows) and `NvIsaSm20CodegenRows.inc` (86 tables, 827 rows), looked up by `NvIsaSm20Table.hpp`
  (which parses each form row, "form A / B unit ... opcode 0x...", "(no dst)", "imm32", "(immediate typed as Float)", at compile time),
  and from `ShaderIsa.Nv50Tesla.md` `NvIsaNv50CodegenRows.inc` (57 tables, 635 rows) and from `ShaderIsa.Nv50Envydis.md`
  `NvIsaNv50EnvydisRows.inc` (107 tables, 655 entries, 102 operand fields), looked up by `NvIsaNv50Table.hpp`.
  The SM 2.x / 3.0 encoder (`Sm20Encoder`) takes the SM 5.x and SM 3.2 operation structures where an operation means the same. The SM 5.x encoder (`Sm50Encoder`) shares the SM
  7.0 operand types and status; the SM 3.2 encoder (`Sm32Encoder`) also takes the SM 5.x operation structures where an operation means the
  same, and parses each ALU-form row ("opcode 0x... (immediate form) / 0x... (register or c[] form)") at compile time.
- The NV50 encoder (`Nv50Encoder`) takes its words and bit positions from the codegen rows (compile-time lookups that check the row's own
  text, as for the other encoders) and the values codegen does not write (the SFU function numbers, flow operations, BAR fields, the
  FADD / DADD roundings, the indirect BRA) from the envydis entries. It is checked by a decoder built only from the envydis tables
  (`nv50_decode`): every word the tests encode must decode to the expected text with no bit left unread. Where codegen writes a bit that
  envydis does not read, the unit refuses the form rather than emit a bit no decoder confirms (see the gaps). Registers of 16-bit
  operations are half-register numbers (2r + h), as in the hardware fields.
- The SM 7.0+ encoder (`Sm70Encoder`) takes one operation structure per instruction and returns `Sm70Status`; the output is written only on
  success, every register number, modifier, immediate and offset is checked against its field, and a source modifier whose bit an
  instruction uses for something else (IMAD's signed flag at 73, LOP3's LUT) is refused (`BadModifier`) rather than silently dropped.
  Operand slots the document marks unused are left zero, and a missing destination is RZ. The control fields 125:105 are not part of
  the encoder's output: `volta_set_control` writes them afterwards. The SPH table gives arrays' strides but not
  their lengths; lengths run to the next field, except the ten texture-coordinate vectors, whose count comes from the prose of 11.1.

- `generate_latencies.py` reads `ShaderIsa.Latencies.md`; `python3 -I src/Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/generate_latencies.py`
  writes `NvIsaLatencyTables.inc` (10 category models, 629 category rules, 12 register-file tables: SM 7.5 GPR/predicate and uniform
  pair rules, SM 8.x GPR/predicate/UGPR/UPred pair rules, SM 12.x dense matrices). A RAW row's `if read_idx == N` condition is kept as a
  field of the rule; the tables' `pred(has_pred, a, b)` cells keep both values.
- The scheduler (`schedule_program`) takes a small scheduling IR (`SchedInstr`: operation class, up to 2 destination and 5 source register
  ranges, guard, MMA shape/types, flags) and the basic blocks with their successors, and returns the instructions in order with the
  inserted NOPs and TEXDEPBARs, each with its stall and control fields, plus where each block starts. Three passes: later uses
  (with a backward branch making everything "used later"), scoreboard allocation and waits (or Kepler TEXDEPBARs), and cycle timing per
  block with the residual latencies carried into successor blocks until a fixpoint, paid with NOPs at the block start. Working state
  comes from the caller's allocator and is freed before the call returns; nothing is shared, so there is no threaded test.
- Latency lookups whose pair the tables mark "not allowed", or whose instruction has no category, cost the generation's upper bound (24,
  14, 15, 25, 30 cycles), never less. A guard predicate is read through the tables' stand-in reader category (GuardPredicate, UGuard,
  or the documented RedirectedFP64/Uldc stand-ins). A source covered by a read scoreboard has no fixed WAR distance (the writer waits).
- In the serial mode every instruction with a destination sets scoreboard 0 and with sources scoreboard 1, the next waits on both, the
  stall is the larger of 2 and the execution latency, and the scoreboards still set at a fall-through edge are carried into the next
  block (a branch waits on all six).

## Never run on hardware

Nothing here has been tried on an NVIDIA GPU. The SM error registers are checked against a `RegisterModel` that follows section 14;
the encodings against values worked out by hand from the companion tables. The unit has no device of its own: the family units of
wave 2 reach it, and it reaches no kernel image's boot path by itself.

## Open gaps

| Gap | Cause |
|---|---|
| Texture source packing before SM 7.0 | Maxwell [layer as U32, coords] + [handle, bias or level]; Kepler one stream [handle, layer, coords, lod] over two vectors; Fermi [layer, coords, lod] with the texture bound by slot (sampler index = texture index). The document gives the TEX fields, not the order of the source vectors: taken from NAK's nak_nir_lower_tex (SM 3.x / 5.x) and codegen's NVC0 handleTEX (Fermi), consulted in the reference tree; needs hardware |
| Perspective interpolation before SM 7.0 | 11.4 gives the IPA modes (pass, multiply by w, constant, sc) but not where w comes from; the unit reads a[0x7c] with IPA.PASS, takes MUFU.RCP of it and passes that to IPA.MULW, as codegen does; needs hardware |
| SM 2.x - 6.x MUFU.SIN / COS / EX2 argument | the unit emits RRO.SINCOS / RRO.EX2 into the destination and MUFU of that, as codegen does (the document gives RRO's fields, not when it is required); MUFU.SQRT below SM 5.2 is replaced by RSQ then RCP (the table marks SQRT not encodable there) |
| RRO in the scheduler | `SchedOp` has no RRO class; the backend schedules RRO as MUFU (variable latency, a scoreboard on Maxwell), which can only wait longer than needed |
| Maxwell bundle-start padding | the NOPs that pad a block to a bundle start carry stall 0 and no barriers (the scheduler pays latencies inside blocks); not tried on hardware |
| Unsupported in the SM 2.x - 6.x compiler | IF nested deeper than 64 levels, more colour targets than the generation has, attributes the program header cannot describe, the same TGSI limits as B2 (FACE / VERTEXID / INSTANCEID, cube-array TXB / TXL): Unsupported |
| Decoder: rows behind operand conditions | a NAK row under a condition on an operand ("if src1 is a 32-bit immediate", "if dst.is_none()") that the opcode row does not share becomes a possible field: its bits count as read, but its value is not checked; a word that sets them against the condition decodes as the entry. The constants the entry's own path fixes are checked |
| Decoder: rows the encoders take from codegen | the decoder accepts, beside the NAK rows, the codegen rows the encoders use where NAK lacks them: SM 7.0+ F2F / F2I / FRND opcodes (the codegen variable opcodes 0x104/0x110, 0x105/0x111, 0x107/0x113), the three GV100 BAR forms (0x31d, 0x91d, 0xb1d); SM 5.x BAR (0xf0a8), the bound TEX opcode 0xc038, IPA's indexed and saturate bits (38, 51), and the surface instructions' immediate handle (SUHandle: 51, 48:36). Each list is in `generate_decoders.py` with its reason |
| Decoder: SM 2.x / 3.2 codegen forms | the decoders accept, beside the NAK rows, the codegen forms the SM 2.x and SM 3.2 encoders use (listed in `generate_decoders.py` with the codegen row each value is read from): SM 2.x CCTL opcodes 0x26 / 0x34 (NAK writes "opcode op"), the atomics' 32-bit address (bit 58 clear; NAK only writes A64), the SM 2.x lock pair 0x31 / 0x33 (below SM 3.0 only), BAR with result register, immediates and sub-operations (NAK writes only BAR.SYNC 0), IPA's index register and saturate; SM 3.2 local / shared LD and ST opcodes (NAK writes "opcode opc"), the bound TLD, TMML and TXD forms, BAR, IPA. NAK's own lock forms (0x2a / 0x2e) are accepted on every model, since the document does not say whether SM 2.x has them |
| Decoder: SM 2.x SULDGA / SUSTGA constant-buffer rows | the rows 39:26, 44:40 and 53 = true read "always" in the document but contradict the register rows' 53 = false; the decoder (as the encoder) takes them as the c[] format's arm, so neither arm's rows are checked as constants (the format is not visible in a chain the opcode fixes) |
| Decoder: helper enumerations | rows that name a helper ("set_float_cmp_op: cmp_op", "set_mem_type: mem_type") are read as values on every generation; the helper's value list (in the Helper field encodings tables) is not checked against them, so a comparison code no helper lists decodes. The tables' own inline enumerations are checked |
| Kepler scheduling bytes the document does not explain | `validate_program` refuses a byte other than 0x00, 0x04, 0x20-0x5f and 0xc2 (0x80 among them: "meaning unknown", 6.3), and dual issue on two instructions in a row (envytools' rule). Code from another compiler that uses such bytes is refused, not guessed at |
| Decoder: the SM 7.0+ control bits of a few operations | rows the NAK tables place inside 125:105 (NANOSLEEP's 111:106 among them) are not checked as fields there; those bits are read as the control fields |
| No register spilling | `allocate_registers` fails with TooLarge when more values are live than the 253 GPRs (or 7 predicates) hold; there is no local-memory spill path yet |
| Perspective interpolation on SM 7.x | 11.4 gives only "0 pass/perspective" for the SM 7.x field; that a perspective input is IPA.PASS times 1 / IPA(a[0x7c]) (the SPH map still PERSPECTIVE) is taken from codegen's GV100 PINTERP lowering and NAK, not the document; needs hardware |
| MUFU.SIN / COS argument on SM 7.0+ | taken in turns (x / 2 pi, multiplier 0x3e22f983) as NAK lowers them for SM 7.0+ (RRO before); the document does not say; needs hardware |
| Texture source packing on SM 7.0+ | source 0 = [array layer as U32] + coordinates, source 1 = [handle] [bias or level], channel mask 0xf filling dst0 then dst1 pairs: from NAK's SM 5.0+ packing, not the document; the handle is the NVK form (texture header index 19:0 or sampler index 31:20), its layout in `c[2]` is the compiler's own convention for the family unit |
| SM 7.0+ shifts | SHL as SHF.L.W.I32 (x, n, RZ), SHR as SHF.R.W.{I32,U32}.HI (RZ, n, x), as NAK; the document gives the fields, not the idiom |
| 11.6 division corrections | the document's single "r >= b" correction assumes an exact z; with the float reciprocal (NIR's 4294966784 scale and one Newton step) q can be two below, so the unit corrects twice, as NIR's lowering does |
| Unsupported in the SM 7.0+ compiler | pixel FACE / VERTEXID / INSTANCEID inputs, generic attributes beyond 29, more than 8 colour targets, IF nested deeper than 16 (convergence barriers), TXB in vertex programs (no derivatives; TEX there reads level 0), TXB / TXL on a cube array (a fifth source component): Unsupported, the device falls back to the CPU renderer. KILL inside an IF region is emitted as a guarded KILL within the BSSY region, as NAK; not tried on hardware |
| SM 7.0+ compiler golden code | the instruction words come from the unit's encoder (themselves checked against the document); no disassembler (nvdisasm) was run on whole programs in this environment |
| Kepler scheduling byte 0x80 is never emitted | its meaning is unknown (document 19); the framing encodes only the documented values |
| Kepler `0x20 \| (n - 1)` read as n cycles by envytools | the unit follows NAK and codegen (n + 1 cycles); a too-long stall is only slow (document 6.3, 19) |
| Yield bit sense | the unit sets it where NAK does (BAR, BSYNC, NANOSLEEP); published studies read the bit the other way; needs hardware (19) |
| Volta `TPC + 0x610 = 1` | written as Linux does; no source names the register on Volta (19) |
| Kepler and Maxwell discrete report-mask field meanings | taken from nvgpu's Tegra headers; needs a board (19) |
| Hopper/Blackwell instructions NAK does not emit (TMA, tensor memory, clusters) | no public encoding (19); not encodable by the unit |
| GK20A SM error masks | Linux has no step for GK20A and the document gives nvgpu's values only for GM20B; the unit uses the Kepler values (0x001ffffe / 0x0f) |
| nvgpu Volta warp mask: "illegal instruction parameter" | the document lists it once though two codes (0x0b, 0x11) carry the name; the unit sets bit 0x0b only |
| Occupancy on Fermi | NAK's formula is written with 65536 registers; the unit divides the generation's register file (32768 on Fermi), the same for every later chip |
| NV50 register file per SM | no source gives it; `SmResources::register_file` is 0 and occupancy is not computed for NV50 |
| GV11B (0x14b-0x15f) codegen emitter | the 1.1 table names GV100 although the Gallium winsys lists only family 0x140; the unit follows the table |
| Fixed-function colour attributes (0x280-0x2bc) in the SPH maps | NAK does not handle them and the document does not say which colour bits of a type 2 header each address takes; refused with `HeaderError::BadAttribute` |
| Version 4 pixel per-vertex maps other than generics (system values A/B/C, colours, texture coordinates, `_EXT` fields) | the document gives the fields but not their address mapping; only generic components are accepted |
| Slots NAK marks "unused" | the document does not say what is written; the unit leaves them zero, as NAK's encoder does (resolved from the NAK source) |
| LEA third operand | the document's row is cut ("c = if dst_high {"); the unit puts `a_high` there for LEA.HI and RZ otherwise, as NAK does |
| NANOSLEEP bits 111:106 = 0x3f | the row lies inside the control fields, which overwrite it in NAK; the unit does not write it and leaves the bits to `volta_set_control` |
| BAR forms, F2F/F2I/FRND opcodes | the NAK rows are cut in the document; the unit takes them from the codegen (GV100 emitter) tables of the same file |
| SHFL lane/c forms | the NAK condition rows are garbled; the unit reads them by their fields (0x389 both registers, 0x589 c immediate, 0x989 lane immediate, 0xf89 both immediate) |
| IMAD carry-in (89:87) | NVCC output carries !PT there; neither the NAK nor the codegen table writes it, so the unit leaves it zero; needs hardware or a disassembler |
| STG bit 76 | NVCC sets it on some stores; no table names it, so the unit never sets it |
| Shared-memory float atomics on SM 9.0+ | the 4-bit type table gives float values but the shared atomic uses the integer opcode; the unit refuses them (`BadOperand`) |
| Matrix instructions, LDSM and MOVM before SM 7.5; IMMA shapes other than M8N8K16 and HMMA M16N8K4 before SM 8.0; IMMA element widths per shape | the tables give the fields but not the shader models; the unit refuses them (`WrongGeneration` / `BadOperand`) as NAK does |
| Formatted surface channel masks other than R, RG, RGBA | the table gives a 4-bit mask; NAK accepts only these three, and the unit follows it (`OutOfRange`) |
| Constant-buffer texture handle forms on SM 10.0+ | the SM 10.0 uniform register (47:40) and offset mode (57:56) overlap the 19-bit handle reference at 58:40; the unit refuses the form there (`WrongGeneration`) and needs the bindless (register) handle |
| TEX ForceDivergent / DerivXY values | written in the row as asserts ("sm >= 100 && sm < 110", "sm >= 120"); the values 2 and 3 and their models are taken from that text |
| Lower-case categories `vcoupled`, `coupled`, `vdecoupled`, `decoupled` in the uniform and SM 12.x category tables | the document does not say what they stand for; the unit resolves them as NAK does (uniform instruction: Udp; otherwise the Bindless form when a source is bindless, else the plain Vector/Coupled/Decoupled category), resolved from NAK's `sm75/sm80/sm120_instr_latencies.rs` |
| TTU execution latency | the document gives 1-6 cycles across the TTU operations without saying which; the unit uses 6 for all, which is only slower if wrong |
| Kepler SYNC (the 0x00 long-wait byte) | NAK costs it 16 cycles and envytools 32; the unit assumes 16 for the timing of what follows; needs hardware |
| Kepler: TEXDEPBAR and the 17-cycle texture stall | the unit applies both (TEXDEPBAR before the first use, at most 62 outstanding; the stall-2 NOP rule is applied only from Maxwell, which the document states) |
| Volta guard predicate after DSETP / HSETP2 | the 15/13-cycle guard distances of 6.6 apply on top of the scoreboard, as the Volta row names those (variable-latency) producers itself |
| Transform-feedback attribute index lists | 17 gives up to 128 indices per buffer; they do not fit the 32 `ShaderMetadata::target` words. The unit packs stride, stream and count per buffer; the lists need a larger metadata field (integration request below) |
| NV50 pairs across basic blocks | 6.1 does not say whether a short pair may span a block boundary; the unit keeps pairs inside a block so every block (a branch target) starts 8-byte aligned, which can only cost a lengthened instruction |
| NV50 EXIT folding into the first instruction of a block, and a predicated EXIT | 6.1 lists the conditions on the preceding instruction only; the unit also keeps an EXIT that starts a block (a branch may target it) or is predicated (its condition would be lost) |
| SM 5.x FSET with a negated constant-buffer source 1 | the table puts that negate at bit 6, inside the GPR destination 7:0 written after it (the FSETP/DSETP position, whose destination is a predicate at 5:3); the unit refuses it (`BadModifier`) |
| SM 5.x F2F immediate | the table gives F2F's immediate as a signed 20-bit integer (where F2I has the float form); the unit follows the table, so a float such as 1.0 is refused (`OutOfRange`); a backend passes it through a register or a constant |
| SM 5.x opcode rows and later fields | the 32-bit immediate forms put the immediate's top bits and flags inside 63:48 and IMUL32I's signedness bits clear bits of its opcode 0x1fc0; the unit writes the opcode first and lets the fields override it, as NAK does, and refuses an opcode written after such a field |
| SM 5.x modifiers the forms lack (FFMA/FMUL/DMUL abs, FMUL32I product sign and rounding, FADD32I rounding and saturation) | not in the tables; refused (`BadModifier`) rather than folded into the immediate |
| SM 5.x SSY, PBK and PCNT guard | NAK's tables write them through the common encoder (guard PT); codegen marks them "no predicate field"; the unit refuses any other guard (`BadOperand`) |
| SM 5.x BAR forms beyond NAK's BAR.SYNC 0 | taken from the GM107 codegen table (sub-operation at 39:32 overridden at 41:39 by the predicate, as codegen writes them); a BAR without a thread count leaves 27:20 and bit 44 zero, as NAK's form does |
| SM 5.x load and store cache operation | the document gives the values of `set_ld_cache_op` / `set_st_cache_op` but not how NAK picks one from the memory order (`access.ld_cache_op(e.sm)`); the backend names it (`Sm50LdCache`, `Sm50StCache`) |
| SM 5.x local and shared cache field | NAK writes the cache operation at 47:46 for every space, codegen's LDL / STL at 45:44 (where NAK puts the address type); the unit accepts only the default (CacheAll / WriteBack, 32-bit address) for local and shared memory, where the two agree (`BadModifier` otherwise) |
| SM 5.x ATOM table | the NAK table lists the global compare-and-swap rows (data 27:20, type 49, layout 51:50, sub-operation 15) under "mem_space is Global" without their condition and gives no data-type values; the unit takes them from the GM107 codegen ATOM / ATOMS / RED tables (U32 0, S32 1, U64 2, F32 3, S64 5; shared U32 0, S32 1, U64 2, S64 3; compare-and-swap 0 / 1, layout 0 = the packed compare and new value, shared sub-operation 4 or 5), each checked against both tables at compile time |
| SM 5.x float atomics | the codegen type tables give F32 for global and surface atomics without the operations; the unit accepts F32 with Add only and refuses F64 and F16x2 (no value), and shared float atomics (`BadOperand`) |
| SM 5.x offset fields of ATOM (20 bits), shared ATOM (22 bits of offset / 4) and CCTL | the tables do not say whether they are signed; the unit writes them in two's complement, as the LD / ST offsets |
| SM 5.x bound TEX opcode | NAK's table writes 0x0380, which leaves 63:58 clear and does not decode as TEX in envytools' gm107 table; the unit uses the GM107 codegen opcode 0xc038, which envytools confirms (NVK samples through bindless handles, so NAK's bound path is unexercised) |
| SM 5.x SUATOM immediate handle | codegen's immediate handle slot (48:36, bit 51) overlaps the atomic type at 38:36; SUATOM takes a register handle only (`BadOperand`) |
| SM 5.x IPA | NAK writes RZ at 15:8 and 0 at bits 38 and 51; the unit also encodes codegen's indexed attribute (index register, bit 38) and saturation (51), and requires 1/w with PassMulW only and the offset register with the Offset location only, as codegen writes RZ otherwise |
| SM 5.x PIXLD source | codegen writes a source register at 15:8 that the document does not explain; the unit writes RZ there, as NAK does |
| SM 5.x TLD level | TLD has one bit (55) for its level: the unit takes Zero or Lod only (`BadModifier` for Auto and Bias) |
| SM 3.2 register-form opcodes | the NAK rows give the register-form opcode with 63:62 clear; the operand-order bits (1 reg/cbuf/reg, 2 reg/reg/cbuf, 3 reg/reg/reg, 6.3) are written over it, and the immediate form sets 1:0 = 1, the others 1:0 = 2 (6.3 and the codegen Form_21 table) |
| SM 3.2 SHF type field | the type (41:40) lies inside source 1's immediate / c[] field (41:23); the encoder refuses a c[] shift and an immediate shift of 2^17 or more instead of letting one field clobber the other (shift counts are below 64, so nothing real is lost) |
| SM 3.2 FSWZ source rows | the table names both 17:10 and 30:23 "src1"; the encoder reads 17:10 as source 0's slot (6.3: source 0 is always at 17:10) |
| SM 3.2 golden words | NvIsaSm32EncoderTest's expected words are worked out by hand from the document; no disassembler (nvdisasm, envydis) was run on them in this environment |
| SM 3.2 bound TLD, TMML and TXD | NAK's rows put the bound index at 59:47, which for TMML (0x768) and TXD (0x760) would overwrite opcode bits 55-58; the unit writes the GK110 codegen forms (form 2, index from 45 for TLD and from 41 for TMML and TXD, the same opcodes). A bound TMML cannot be non-divergent (its index starts at the NDV bit, `BadModifier`) |
| SM 3.2 MEMBAR scope | NAK writes the scope at 11:10, codegen at 9:8; the unit follows NAK (envydis agrees) |
| SM 3.2 64-bit CAS type | NAK puts the U64 flag at bit 52, codegen at 53; the unit follows NAK (envydis' cas b64 agrees) |
| SM 3.2 TEXDEPBAR, SSY / PBK / PCNT, VOTE | codegen writes 0xf at 5:2 for TEXDEPBAR, no predicate for the stack pushes and the vote invert at 13; the unit writes NAK's forms (PT and 0xf at 7:2 for the pushes, the invert at 45) and refuses a guarded push (`BadOperand`) |
| SM 3.2 local / shared LD and ST | NAK names the opcodes "opc"; the unit takes them from codegen (0x7a0, 0x7a4, 0x7a8, 0x7ac). Codegen writes no cache field for shared access, so the unit takes only the default cache there (`BadModifier`) |
| SM 3.2 SULDGA / SUSTGA address | the document's IR comment gives the address as [addr >> 8, addr & 0xff]; the unit takes it as an aligned register pair |
| SM 3.2 SUCLAMP mode and rounding | the mode bases (0, 5, 10) and the five roundings come from codegen; NAK's table lists the field only |
| SM 3.2 IMADSP source-2 sign | no bit holds src2's sign: the unit accepts S32 as U32 (a 32-bit addend's sign does not change the sum) and refuses a signed 24- or 16-bit src2 (`BadModifier`) |
| SM 3.2 BAR count | codegen's forms leave the count unused for its arrive and reduction encodings; the unit writes RZ for an unused count and takes a 12-bit immediate or register otherwise |
| SM 3.2 atomics | ATOM.EXCH without a result is refused (codegen encodes it differently, not in the document); F32 atomics take Add only; Kepler has no shared or local ATOM (`BadOperand`) |
| SM 3.2 E9b-E9e golden words | the new tests' expected words are worked out by hand from the document; no disassembler was run on them in this environment |
| SM 2.x form B source 0 | form B rows (conversions, MOV) leave 25:20 unnamed; the unit writes zero there, as NAK's encoder does (resolved from NAK's sm20.rs) |
| SM 2.x FFMA32I | the table gives the 32-bit immediate form without saying that its src2 is the destination; NAK requires src2 == dst and no saturation or rounding, and so does the unit (`BadOperand` / `BadModifier`) (resolved from NAK's sm20.rs) |
| SM 2.x ATOM opcodes and data types | NAK's opcodes 0x11 (ATOM) and 0x1 (RED) include bit 58 (A64, which NAK always sets) and give no type values; the unit writes A64 from the address and takes U32 4, S32 7, U64 5 from the codegen ATOM words (bit 9 and 61:59), checked against NAK's opcodes at compile time (resolved from NAK's sm20.rs and codegen) |
| SM 2.x F32 atomics | NAK's source gives F32 the type 0xd, codegen's ATOM word 0x687e0000 / 0x205 gives 0xb: the unit refuses F32 atomics (`BadOperand`) until hardware decides; I64, F64 and F16x2 have no value and are refused too |
| SM 2.x / 3.0 64-bit atomics | codegen emits U64 Add, Exch and CAS on Fermi; NAK reports them as illegal instructions on Kepler A; the unit takes them on SM 2.x only (`BadOperand` on SM 3.0 and for the other operations) |
| SM 2.x shared atomics | the document has no shared ATOM for SM 2.x / 3.0 (they are built from LDS.LOCK / STS.UNLOCK); refused (`BadOperand`) |
| SM 2.x CCTL opcode | NAK's row names the opcode "op"; the unit takes codegen's 0x26 (global, word 1 0x98000000) and 0x34 (shared, 0xd0000000) with A64 at 58; no local form |
| SM 2.x LDS.LOCK / STS.UNLOCK | NAK's forms (0x2a / 0x2e, predicate split over 9:8 and 58) are codegen's GK104 forms; below GK104 codegen writes 0x31 with the lock predicate at 52:50 and 0x33 with no predicate, which the unit uses on SM 2.x (a non-PT `locked` for STS.UNLOCK is refused there) |
| SM 2.x BAR | NAK emits BAR.SYNC 0 only; the other forms are codegen's (arrive bit 7, RED.AND 6:5 = 1, RED.OR 6:5 = 2, id immediate flag 47, a 12-bit count from 26 with flag 46, predicate 51:49 / 52, GPR result 19:14, predicate result 55:53). RED.POPC has the same sub-operation bits as SYNC (0) in codegen: the unit requires its GPR result, which is what tells them apart; needs hardware |
| SM 2.x SSY / PBK / PCNT guard | codegen's Flow writes no predicate for them (leaving 12:10 zero), NAK writes the common guard (PT); the unit writes PT and refuses any other guard (`BadOperand`) |
| SM 2.x texture sampler | codegen writes the sampler (tex.s) at 44:40 and NAK leaves it 0; the unit's `Sm50TexRef` has one index, so 44:40 is left zero (one sampler per texture slot, as NVK's bound path and Gallium's linked TSC mode) |
| SM 2.x bound texture index | 8 bits at 39:32 with 0xff the bindless marker; the unit refuses index 0xff for a bound texture (`OutOfRange`) |
| SM 2.x TXQ query values | Dimension 0, TextureType 1, SamplerPos 2 (NAK's SM20 rows and codegen's TXQ agree) differ from SM 5.x's; the unit maps `Sm50TexQuery` onto them and refuses the others |
| SM 2.x TEXDEPBAR | NAK and codegen emit TEXBAR only from GK104 (Fermi interlocks texture results); refused on SM 2.x (`WrongGeneration`) |
| SM 2.x PIXLD MsCount | "other = not encodable" in the table; refused (`BadOperand`) |
| SM 2.x SULDGA / SUSTGA constant-buffer format rows | the c[] format rows (39:26, 44:40, bit 53 = true) are listed under "always" (their condition is lost) and contradict the register rows' bit 53 = false; the unit reads them as the c[] form's |
| SM 2.x golden words | NvIsaSm20EncoderTest, NvIsaSm20MemoryTest and NvIsaSm20ControlTest's expected words are worked out by hand from the document (and cross-checked at compile time against the codegen words); no disassembler (nvdisasm, envydis) was run on them in this environment |
| NV50 code placement alignment | 7 gives none for NV50; the unit uses 8 bytes (one long instruction) |
| SM 3.0 constant buffers | 11.5 gives 16 buffers for Fermi and 32 for Kepler on; the unit takes SM 3.0 (GK104) as Kepler (32) |
| NV50 DMUL negate | codegen sets bit 59, which envydis' DMUL does not read (its only negate is [m1neg] at 58, which DFMA uses in both); refused (`BadModifier`); a backend negates through DFMA or DADD |
| NV50 SFU sources and flags | codegen's SFnOp goes through Form_MAD (a[] / s[] sources, FlagsWr); envydis' RCP ... EX2 read a GPR (LSRC) and write no $c, and PRESIN / PREEX2 write no $c; refused (`BadOperand`) |
| NV50 CVT roundings | roundMode_CVT writes any rounding; envydis decodes none for integer-to-integer, only rn/rm/rp/rz when narrowing between floats, only rni..rzi between floats of one size, none when widening; the unit takes only what envydis decodes (`BadModifier`) |
| NV50 CVT U8 / S8 from F16 | codegen's words 0x80080000 / 0x88080000 set bit 51, which envydis reads only for integer sources; refused (`BadOperand`), the backend converts to 16 bits first |
| NV50 MIN / MAX S16 | codegen's row sets only bit 63, which leaves the operation unsigned; the unit adds envydis' [lm2us16] sign (59) |
| NV50 G80 shared load | codegen's G80 LOAD row ORs the size (47:46) into the lane mask (49:46); the unit writes envydis' [realls] MOV form (size at 15:14, 5-bit element offset) |
| NV50 EXIT word | codegen ends a program by setting the exit bit on the last instruction or appending a NOP with it; the unit's explicit EXIT is codegen's NOP word with FlagsRd (TR or the guard) and bit 32, which envydis decodes as "exit nop" |
| NV50 NOP condition | codegen's NOP leaves 43:39 zero ("never" in envydis); the unit writes the same word (a NOP has no effect either way) and refuses a guarded NOP |
| NV50 PRERET before GT21x | envydis gives PRERET for D3D10_1 only; codegen emulates it with CALL and BRA (PRERETEmu); the encoder refuses it (`WrongGeneration`) and `Nv50ProgramBuilder::preret` emits the emulation (one PRERET per target block, as codegen). The TGSI the compiler takes has no CAL / RET, so compiled programs never contain a PRERET; the builder is checked directly (NvIsaNv50ProgramTest) |
| NV50 forms envydis decodes that codegen does not emit | SLCT, 24-bit MUL / MAD, PMEVENT, TEXCSAA, the integer saturating add, the short SFU MOV, the post-increment address forms: not encoded |
| MCP7x (0xaa, 0xac) | the generation table puts them in SM 1.2 with GT21x; the unit gives them the D3D10.1 forms (gather, TEXPREP, PRERET, indirect BRA) as GT21x, which no source confirms for MCP7x |
| NV50 interface layout | the document gives the a[] / v[] / o[] address spaces but not how a compiler packs them; the unit follows codegen's nv50_program.c as consulted in the reference tree: vertex inputs packed four components per read input with VP_ATTR_EN bit 4 i + c, VERTEXID then INSTANCEID after them; outputs packed per written output; pixel v[] the used position components first (w always), then non-flat, then flat inputs; colour n in R(4 n + c), the depth in the register after the last colour target, FP_RESULT_COUNT at least 4. The family unit programs the 3D methods from the metadata; needs hardware |
| NV50 predicates | a predicate is the flags of SET's 0 / 0xffffffff result in $c0-$c3, tested with NE (true) and EQ (false); the document gives the condition codes but not this idiom, which is codegen's; the thread model in the tests follows the same rule, so only hardware confirms it |
| NV50 FFMA | NV50 has no fused multiply-add for F32: TGSI MAD and the IR's FFMA become FMAD (rounded product); results can differ from a fused FMA in the last bit |
| NV50 integer multiply | IMUL / IMAD encode 16 x 16 products only (half registers 2 r + h in 7 bits), so the compiler builds 32-bit products from three and UMUL_HI from four of them; registers are limited to R0-R62 so every half has a field value; more live values than that is TooLarge (no spilling) |
| NV50 textures | the cube direction is scaled by 1 / max(abs x, abs y, abs z) and the array layer converted to U32 and clamped to 511 before TEX, as codegen's NV50 handleTEX; a cube array needs TEXPREP (GT21x), whose result layout the document does not give: Unsupported. TXB / TXL count the bias / level as the last coordinate register; the dimensionality comes from the bound TIC (the instruction has only the cube flag) |
| NV50 SIN / COS / EX2 | PRESIN / PREEX2 into the destination, then the SFU function of it, as codegen; the document gives the fields, not the requirement |
| Unsupported in the NV50 compiler | cube-array lookups, the sample-mask output, IF nested deeper than 64, more than 128 a[] or o[] words, more than 0x200 bytes of v[], the IR's own limits (pixel FACE / VERTEXID / INSTANCEID): Unsupported |
| NV50 golden words | the tests' words are checked by the unit's envydis-table decoder (an independent reading of another document), not by envydis itself or hardware |
| LoongArch compile warnings (38 sources, 76 warnings: "triple-implied ABI conflicts with provided target-abi 'lp64s'") | emitted by the compiler driver for the flags of `build-loongarch64`, twice per source, for any source; not from the unit's code (integration request R4) |

## Integration requests

### R1: TGSI integer division and loops in the shared parser
- File: src/Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.hpp / TgsiParse.cpp (`TgsiOp`, the opcode table and the parser)
- Change: add the opcodes UDIV, IDIV, UMOD, MOD (two sources, one destination, integer) and BGNLOOP, ENDLOOP, BRK, CONT to `TgsiOp` and
  to the text parser, with the same operand rules as UADD.
- Why: TGSI programs cannot reach the unit's 11.6 division builders (`emit_udiv`, `emit_idiv` in `NvIsaIr.cpp`), and programs with loops
  are refused at parse time. Once the opcodes exist, `lower_tgsi` maps the four division opcodes onto those builders (the quotient, and
  `a - q * b` for the remainder); loops also need the allocator's live ranges extended over the loop body (a unit change).
- Without it: TGSI without division or loops compiles; NvIsaIrTest checks the division builders directly on the IR model.

### R2: report allocation failure while parsing as OutOfMemory
- File: src/Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.cpp (the IMM and declaration paths that push into lists)
- Change: when a `List::push_back` or buffer growth fails, return `ShaderError::OutOfMemory` instead of `ShaderError::Parse` ("malformed IMM").
- Why: a backend that parses `ShaderSource::text` itself passes the parser's error on; out of memory is then reported as a malformed program.
- Without it: NvIsaSm70BackendTest's out-of-memory sweep hands the backend an already parsed program (`ShaderSource::parsed`), which works.

### R3: transform-feedback attribute lists in ShaderMetadata
- File: src/Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp (`gpu::ShaderMetadata`, contract 4.4)
- Change: add a variable-length field (for example `List<uint8_t> xfb_attributes[4]` in `ShaderBinary`, allocator-backed) for the
  per-buffer transform-feedback attribute word indices of document section 17 (up to 128 per buffer).
- Why: the 32 `ShaderMetadata::target` words cannot hold the lists.
- Without it: `ShaderInfo` carries per-buffer stride, stream and count only (NvIsaInterfaceTest); the unit's backends compile no
  transform-feedback programs (TGSI here has no stream output), so nothing fails today.

### R4: LoongArch target-ABI warning in the check script's compile flags
- File: scripts/driver-unit-check.sh (the flags it takes from `build-loongarch64`) or the LoongArch toolchain file in cmake/
- Change: pass a target triple that implies the `lp64s` ABI (or drop the explicit `-target-abi lp64s` where the triple already gives it),
  so that clang stops warning "triple-implied ABI conflicts with provided target-abi 'lp64s'".
- Why: every LoongArch compile of every unit reports two such warnings per source (76 here, none from unit code), so "no warnings"
  (contract 8.6) cannot hold on LoongArch for any unit.
- Without it: the sources compile; the warnings are the toolchain's note only.

## How to check

`scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa --clean` compiles every source with the kernel flags of
each architecture and runs every test under ASan and UBSan. One test: `--test NvIsaFramingTest`. The tests: NvIsaGenerationTest,
NvIsaFramingTest, NvIsaProgramHeaderTest, NvIsaSmErrorsTest, NvIsaSm70TableTest, NvIsaSm70EncoderTest, NvIsaInterfaceTest,
NvIsaLatencyTest, NvIsaSchedulerTest, NvIsaSm70TextureTest, NvIsaNv50LayoutTest, NvIsaSm50EncoderTest, NvIsaSm50MemoryTest,
NvIsaSm50TextureTest, NvIsaSm32EncoderTest, NvIsaSm32MovesTest, NvIsaSm32MemoryTest, NvIsaSm32TextureTest, NvIsaSm32ControlTest, NvIsaSm20EncoderTest, NvIsaSm20MemoryTest, NvIsaSm20ControlTest,
NvIsaNv50EncoderTest, NvIsaNv50MemoryTest, NvIsaNv50DecoderTest, NvIsaDecoderTest, NvIsaSm20DecoderTest, NvIsaNv50ControlTest, NvIsaIrTest, NvIsaSm70BackendTest, NvIsaPreVoltaBackendTest, NvIsaThreadTest, NvIsaNv50ProgramTest, NvIsaNv50BackendTest (the scheduler test replays 440 random straight-line programs on eleven chips and checks every RAW, WAR and
WAW pair against the latency model and the scoreboard waits; all single-threaded: the unit keeps no shared state and
every function is reentrant). NvIsaThreadTest is the threaded test: eight threads share one backend per generation (twelve chips:
`NvIsaSm70Backend` on SM 7.0, 7.5, 8.6, 8.9 and 12.0, `NvIsaPreVoltaBackend` on SM 2.0, 3.0, 3.5, 5.0 and 6.1, `NvIsaNv50Backend` on G84
and GT215, so every encoder, decoder and the scheduler run concurrently) and compile two programs 2304 times in all, every result
byte-identical to a reference compiled before the threads start; it runs with `tests/HostThreads.cpp` and was also built with
`-fsanitize=thread` (in build/hosttmp/NvIsaReviewTsan): no report.

Last run (wave 1 follow-up, pass 4):

```
compile x86_64: ok (38 sources, 0 warnings)
compile aarch64: ok (38 sources, 0 warnings)
compile riscv64: ok (38 sources, 0 warnings)
compile loongarch64: ok (38 sources, 76 warnings)     (toolchain ABI notes, see Open gaps)
test NvIsaGenerationTest: passed
test NvIsaFramingTest: passed
test NvIsaProgramHeaderTest: passed
test NvIsaSmErrorsTest: passed
test NvIsaSm70TableTest: passed
test NvIsaSm70EncoderTest: passed
test NvIsaSm70TextureTest: passed
test NvIsaInterfaceTest: passed
test NvIsaLatencyTest: passed
test NvIsaSchedulerTest: passed
test NvIsaNv50LayoutTest: passed
test NvIsaSm50EncoderTest: passed
test NvIsaDecoderTest: passed
test NvIsaSm20DecoderTest: passed
test NvIsaSm50MemoryTest: passed
test NvIsaSm50TextureTest: passed
test NvIsaSm32EncoderTest: passed
test NvIsaSm32MovesTest: passed
test NvIsaSm32MemoryTest: passed
test NvIsaSm32TextureTest: passed
test NvIsaSm32ControlTest: passed
test NvIsaSm20EncoderTest: passed
test NvIsaSm20MemoryTest: passed
test NvIsaSm20ControlTest: passed
test NvIsaNv50EncoderTest: passed
test NvIsaNv50MemoryTest: passed
test NvIsaNv50DecoderTest: passed
test NvIsaNv50ControlTest: passed
test NvIsaIrTest: passed
test NvIsaSm70BackendTest: passed
test NvIsaPreVoltaBackendTest: passed
test NvIsaThreadTest: passed
test NvIsaNv50ProgramTest: passed
test NvIsaNv50BackendTest: passed
driver-unit-check: NvIsa passed
```

On real hardware, look first at what the family unit logs from `service_tpc_trap` (`warp_error_name`, the PC, SM_TPC_ESR_SM_SEL): an
illegal-encoding (0x09) or SPH (0x0a) warp error points at this unit.
