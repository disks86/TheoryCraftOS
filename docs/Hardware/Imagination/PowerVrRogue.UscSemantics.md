# PowerVR Rogue: USC instruction semantics

Companion to [PowerVrRogue.md](PowerVrRogue.md) and [PowerVrRogue.UscIsa.md](PowerVrRogue.UscIsa.md) (the binary encodings
Mesa's compiler emits). This file says what the instructions compute. Source: Imagination's public "PowerVR Instruction Set
Reference" (docs.imgtec.com, `reference-manuals/powervr-instruction-set-reference/html/`), written for the Series6 USC; the pages
named per section below. The facts are restated here in other words; where the reference is incomplete or contradicts itself
that is said. The full instruction set reference (bit-exact rounding, denormal and NaN rules for every opcode) is only available
from Imagination under NDA and is not covered.

## 1. Execution model (pages "PowerVR USC Series 6 Core Overview", "Main Instruction Group", "Bitwise Instruction Group")

- A USC runs many instances (one per vertex, pixel or work item) in groups of 16 that execute the same instruction stream.
  The reference also mentions 1024 instances sharing a unified store; it does not reconcile the two numbers.
- An instruction group is executed by either the main ALU or the bitwise ALU, never both.
- Main ALU group, in phase order: phase 0 (one instruction), phase 1 (one instruction, only if phase 0 is used), phase 2 (pack,
  test and/or move; a test must come before the move), and the backend (one instruction; it can stand alone or go with phases 0
  and 2). Sources come in two triples, S0-S2 and S3-S5, each used from the lowest number up. Phases write the feed-through
  values FT0, FT1, FT2; phase 2 may also read two preselected sources IS0 and IS1. Results leave through W0 and W1; by default W0
  takes FT2's path and W1 takes FT1, and `MOVC` can change the routing.
- Complex and trigonometric operations (`FRCP`, `FRSQ`, `FSQRT`, `FLOG`, `FEXP`, `FSINC`, `FARCTANC`, ...) occupy the whole main
  ALU with fixed sources and destinations; issued in phase 1 they leave phase 0 free. `FRED` can never share a group. The group page
  says 32- and 64-bit integer operations cannot go in phase 0, yet the `UMADD32` page gives only a phase-0 form; the
  contradiction is in the source.
- Example co-issue sets the reference names: two F16 sum-of-products plus conversions plus a move; an F32 multiply-add, an
  F32/integer multiply-add or unpack, a test and a move (a conditional move); in the bitwise ALU a mask or shift/count, a logical
  operation, a second shift, a test and a move; one complex operation and a move; one sample or iteration and a move.
- Bitwise group phases: phase 0 holds the mask, first shift and bit-count units; phase 1 the logical unit; phase 2 the second
  shift and the bit test. No bitwise instruction spans phases and there are no bitwise backend instructions.

## 2. Register banks (page "Types of Registers")

| Bank | Assembly | Scope | Access | Count | Notes |
|---|---|---|---|---|---|
| Temporary | `Rn` | instance | read/write | 248 | Unified store, uninitialised, indexable |
| Vertex input | `VIn` | instance | read/write | 248 | Unified store, preloaded per instance |
| Coefficient | `CFn`, `CFAn` (alternate) | all instances of a task | normally read only (no hazard checks) | implementation-defined | Common store; plane coefficients for iteration |
| Shared | `SHn` | whole task | normally read only (no hazard checks) | 4096 | Common store; uniforms |
| Index | `IDX0`, `IDX1` | instance | read/write | 2 | Index the other banks |
| Pixel output | `On` | pixel instance | read/write | implementation-defined | Partition store (or common store); read by the PBE |
| Special constant / special | `SCn` / `SRn` | per task or instance | SC read only, some SR writable | 240 | Not in a store; groups of 32 interleaved, with 8 slot/internal offsets (36-43) |
| Vertex output | `VOn` | instance | write only, through `UVSW` | 256 | Lives outside the USC (UVS) |
| Dynamic constant (optional) | `DCn` | instance (16-register window) | read only | 16384 | Constant arrays in memory; must be indexed |
| Internal (optional) | `In` | instance | read/write | 0 to 8 by configuration | Not in the unified store, not indexable, not usable for DMA or iteration |
| Slot (optional) | `SLn` | per task, one writer per instruction | read/write | 0 to 8 by configuration | Data-independent values such as loop counters |

Indexing syntax `bank[IDXi, D]` scales the index by D = 1, 2, 4, 8 or 16.

## 3. Modifiers (page "Instruction Modifiers")

| Modifier | Effect |
|---|---|
| `.ABS`, `.NEG` | Absolute value, negation of a source |
| `.FLR` | Floor, applied before abs/neg; NaN, infinities and signed zeros pass unchanged |
| `.CLAMP` | Clamp to [+0, 1], after abs and before neg |
| `.ONEMINUS` | Replace x with 1 - x |
| `.SAT` | Saturate (iteration results to 0.0..1.0) |
| `.ROUNDZERO` | Round toward zero |
| `.LP` | Low precision |
| `.E0`..`.E3` | Sub-32-bit element select: on a source, bits 7:0, 15:8, 23:16, 31:24; on a destination, broadcast to those elements |
| `.F16`, `.F32` | Packed F16 or F32 result |
| type | `.F32`, `.U32`, `.S32`, `.U16`, `.S16`, `.U8`, `.S8` |
| `.DIRECT` | DMA instruction that bypasses the main ALU pipeline |
| Sampling: `.PROJ`, `.FCNORM` (fixed-point texel data converted to float), `.NNCOORDS` (unnormalised coordinates), `.LODM` = `.BIAS`/`.REPLACE`/`.GRADIENT`, `.PPLOD` (per-pixel LOD, only with BIAS or REPLACE), `.TAO` (texture address override), `.SOO` (sample offset supplied), `.SNO` (sample number supplied), `.SBMode` = `.DATA`/`.INFO`/`.BOTH`, `.ARRAY`, `.INTEGER` (coordinates are integers), `.COMPARISON` (depth-compare filtering) | The reference gives `.PROJ` the same text as `.PPLOD`, which is an error in the source; its meaning (projective divide) is not stated. |

## 4. Floating point (pages under `floating-point-instructions/`)

| Instruction | Computes |
|---|---|
| `FMAD` | Phase 0: FT0 = S0 x S1 + S2; phase 1: FT1 = S3 x S4 + S5. Sources take abs/neg, the addend also floor; `.LP`, `.SAT` on the opcode |
| `FADD`, `FMUL` | Floating add and multiply (separate pages; no further detail beyond the names) |
| `FRCP`, `FRSQ`, `FSQRT`, `FLOG`, `FEXP` | Reciprocal, reciprocal square root, square root, logarithm, exponential (whole-ALU complex operations; the reference's index gives no base or precision, Mesa's compiler uses them as base-2 log and exp) |
| `GCMP`, `GEXP` | Gamma compression and its inverse of one value, with F16 element options; the curve is not given |
| `F16SOP` | F16 sum of products. With operands a..d, e..h, v..y from the sources and z = min(S1, 1 - S0) usable among e..h: the `mad` form gives four results a*e+v, b*f+x, c*g+w, d*h+y (into the two halves of W0 and W1); otherwise j = (a*e) op (b*f) and k = (c*g) op (d*h) with op in add, sub, min, max, reverse-sub, and the result format either converts j and k to F32 in W0 and W1 or packs two 16-bit values (j or a or b, and k or c or d) into W0 in either order. Sources take negate and one-minus |
| `SOPMOV`, `F16SOP.MAD`, `F16SOP.U8`, `SOPMOV.U8`, `F16SOP.U8MAD`, `SOPU8MADMOV` | Variants of the SOP unit (move, multiply-add, 8-bit unorm inputs) |
| `MBYP` | Main-ALU bypass (name only; no description on the page index) |
| `FDSX`, `FDSY`, `FDSXF`, `FDSYF` | Screen-space derivatives in x and y; the `F` forms are a second variant the index does not explain |
| `CONVERTTOF64`, `CONVERTFROMF64` | Conversion to and from double precision |
| `FRED` | Range reduction for sine (`FRED.SIN`) and cosine (`FRED.COS`, same operands), with an iteration-count operand; run as part A then part B (`.PARTB`), both required. S0 is the angle, S3 the previous part's W1 (unused in iteration 0, part A); W0 gets the reduced value (only meaningful from part B), W1 data for the next part or iteration. The page names a predicate for further iterations but does not define when it is set |
| `FSINC` | W0 = sin(x)/x of a reduced argument in [-1, 1] (undefined outside); its predicate output P0 says whether a final multiply is still needed (presumably by the argument; the page does not say). NaN in gives +NaN. The page's example for sin(a) is `FRED.SIN` part A, `FRED.SIN` part B, then `FSINC`; the remaining multiply, the small-exponent special case (its threshold is garbled on the page) and the full cosine chain are not shown |
| `FARCTANC` | The arctangent counterpart of `FSINC`; the page gives no detail |
| `GTA` | Texture-address unit: computes texture addresses for four instances at once, occupying all phases |

## 5. Data movement (pages under `data-movement-instructions/`)

| Instruction | Computes |
|---|---|
| `MOV` | Phase-2 move of a feed-through or internal source to W0/W1, with a byte write mask (default all four) |
| `MOVC` | Conditional move after a test in the same group: test true, W0 as for `MOV` and W1 from the second selected source (FT0, FT1, FT2 or FTE); test false, W0 and W1 from IS4 and IS5 |
| `PCK` | Phase 2: pack IS3 into FT2 in a format; with a repeat count n, n consecutive registers are packed into one result. `.SCALE` (normalise) and `.ROUNDZERO` options |
| `UNPCK` | Phase 0: unpack S0 (with element select) into FT0; a repeat of n writes n consecutive registers |

Pack/unpack formats: U8888, S8888, S8888OGL, O8888, U1616, S1616, S1616OGL, O1616, F16F16, U32, S32, F32, F32MASK, U1010102,
S1010102, 2F102F10F10, U111110, S111110, F111110, SE9995, U565U565, S8D24, D24S8, and for `PCK` only COVERAGEMASK, CONST0 and
CONST1. The reference does not explain the "OGL" and "O" variants.

## 6. Integer (pages under `integer-instructions/`)

All are phase-0 operations of the form FT0 = S0 x S1 + S2 with abs/neg source modifiers:

| Instruction | Width and signedness |
|---|---|
| `UADD8`, `UMUL8`, `UMAD8` / `IADD8`, `IMUL8`, `IMAD8` | 8-bit unsigned / signed lanes, element-selected sources, optional `.SAT` |
| `UADD16`, `UMUL16`, `UMAD16` / `IADD16`, `IMUL16`, `IMAD16` | 16-bit unsigned / signed |
| `UMADD32`, `SMADD32` | 32 x 32 + 32 unsigned / signed, plus an optional carry-in predicate P0 |
| `UMADD64`, `SMADD64` | 64-bit result forms |
| `ADD64`, `UADD6432`, `SADD6432` | 64-bit add and 64-bit plus 32-bit add (unsigned / signed); details not read |

## 7. Tests (pages under `test-instructions/`)

Each test is a phase-2 instruction with a type suffix that compares IS1 (and IS2) and writes the result to the test output FTT,
optionally also to predicate P0 (`_` for none). FTT then drives a following `MOV`/`MOVC`.

| Instruction | True when |
|---|---|
| `TSTZ`, `TSTGZ`, `TSTGEZ` | IS1 == 0, > 0, >= 0 |
| `TSTE`, `TSTNE`, `TSTG`, `TSTGE`, `TSTL`, `TSTLE` | IS1 ==, !=, >, >=, <, <= IS2 |
| `TSTMIN`, `TSTMAX` | IS1 < IS2, IS1 > IS2 (used to select the minimum or maximum) |
| `TSTC` | The preceding integer operation produced a carry |

## 8. Bitwise (pages under `bitwise-instructions/`)

| Instruction | Computes |
|---|---|
| `AND`, `OR`, `XOR`, `NAND`, `NOR`, `XNOR` | Logical operations (phase 1) |
| `LSL`, `SHR`, `ASR`, `ROL` | Shift left, logical right, arithmetic right, rotate left |
| `SHFL` | Interleave the low 16 bits of two sources: result bit 2i+1 from the first, bit 2i from the second (the reference lists the operands in opposite orders in two places) |
| `REV` | Bit reverse (from the name; page not read) |
| `MSK` | From a width w (S0) and a start s (S1), both 6-bit: FT0 = s + w - 1, FT1 = ((1 << w) - 1) << s |
| `CBS` | Population count into FT3 |
| `FTB` | Index of the highest set bit (31..0), or -1 for zero. `FTB_SHI` and `FTB_MSB` are variants whose pages were not read |
| `CPS` | Phase 2: FT5 = (S4 with the bits of FT4 cleared) OR (FT4 if P0 else 0) |
| `TZ`, `TNZ` | Bit tests (phase 2) for zero / not zero |
| `BYP` | Bypass (name only) |

## 9. Flow control and conditional execution (pages "Flow Control Instructions" and `conditional-instructions/`)

Branches: `BA` (absolute), `BR` (relative), `BAL` and `BRL` (the same, saving the link address), each optionally `.ALLINST` or
`.ANYINST` (take the branch only if all, or any, running instances want it; the reference names but does not define them).
`BPRET` returns to the breakpoint return address (predicate must be "always"). `LAPC` returns to the link address. `SAVL` copies
the link address into W0, counted in 16-bit units.

Divergence is handled per instance with a mask counter (a register value) and the execute flag Pe. Each `CND*` instruction takes
the instance's current mask count S0 and writes the new count to W0 and the new Pe. Pe = 1 means the instance runs; a count of 0
means the instance takes part, and the rules below show larger values being raised and lowered by the adjust value (1 or 2) as
blocks are entered and left. (This reading of the count is drawn from the rules; the reference does not define Pe or the count in
words.)

| Instruction | Rule (condition C is a predicate, its negation, true or false) |
|---|---|
| `CNDST` (start, "if") | If C and count = 0: count 0, Pe 1. Otherwise count + adjust, Pe 0 |
| `CNDEF` ("else if") | If count = 0: count + adjust, Pe = (adjust = 0). Else if C and count = 1: count 0, Pe 1. Else unchanged, Pe 0 |
| `CNDSM` (set mask) | If C and count = 0: count = S2, Pe = (S2 = 0). Else count unchanged, Pe = (count = 0) |
| `CNDEND` (end) | If count > adjust: count - adjust, Pe 0. Else count 0, Pe 1 |
| `CNDLT` (loop test) | If no running instance passes the loop test: P0 = 0 (leave the loop) and the count is reduced as for `CNDEND`. Else if this instance is running, fails the test and count = 0: P0 1, count = adjust, Pe 0. Else P0 1, count unchanged, Pe = (count = 0) |
| `CNDSETL` (set for call, parts A and B with the same arguments) | Part B selects the call address S2 of the first instance with Pe = 1; instances with count 0 but another address get count 1, Pe 0; the rest keep their count, Pe = (count = 0) |
| `CNDLPC` (loop for call) | Count 0 becomes 2 (done, Pe 0); count 1 becomes 0 (re-enabled, Pe 1); other counts unchanged, Pe 0 |

## 10. Backend and data access (pages "Backend Instructions" and `data-access-instructions/`)

Memory and unit requests are asynchronous: they name a data-return counter `DRC0` or `DRC1`, and `WDF drc` waits until all
requests on that counter have returned.

| Instruction | Function |
|---|---|
| `UVSW` | Write a vertex output (W0 or W1, or an immediate 0..255 register) to the UVS |
| `TESSW` | Write tessellator data at an immediate address |
| `ATST` | Alpha test of S1 against reference S0 with state word S2; optional predicate output and `.IFB` |
| `DEPTHF` | Depth feedback from W0 |
| `FITR`, `FITRP` | Iterate 1..max varyings from coefficients at S0 into S3 (`FITRP` also multiplies by 1/W using W coefficients at S2); `.SAT` |
| `DITR` | Iterate from supplied coefficients straight into temporaries R0..R251: up to 16 values, a perspective control 0..3, a W coefficient, raster state and a forced sample count; scheduling options `.SCHEDSWAP` / `.SCHEDWDF` |
| `ITRSMP` (1D/2D/3D) | Combined iterate-and-sample (from the name and its place beside `DITR` and `SMP`; page not read) |
| `SMP1D`, `SMP2D`, `SMP3D` | Texture sample: texture state S0, coordinates S1, sampler state S2, optional shared LOD S3, destination pointer S4, channel count; sampling modifiers of section 3 |
| `LD` | Load a burst of 1..16 dwords from the address in a source into S3 |
| `ST` | Store data of size 0..2 with a burst of 1..16 to an address, with optional coverage mask; `.TILED` |
| `ST.TEXELMODE` | Store in texel mode |
| `ATOM` | Read memory, combine with the supplied value by the opcode, write back and return the old value (opcode list not given) |
| `IDF` | Issue a data fence for the first valid instance of the task (instances 16-31 checked before 0-15) |
| `SBO.COEFF`, `SBO.SHARED` | Set the base offset (0..255) of the coefficient or shared bank |
