# Intel execution unit instruction set: state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/Intel/EuIsa` (manifest `Driver.unit`, name `IntelEu`, namespace `hardware::intel_eu`) is a
library unit: it has no device of its own and therefore no `register` line. The Intel family units of wave 2 (Gen4Gen5 to Xe2Xe3) link it
(`needs:`) and call it to encode, decode, compact, validate and schedule EU instructions, to build the shared-function messages and to lay
out thread payloads, and, for Gen4 to Xe3P, through its shader back end `IntelEuShaderBackend` (`hardware::gpu::IShaderBackend`). It is built into every kernel image
(`arch: all`). It is written from [docs/Hardware/Intel/ExecutionUnitIsa.md](../../Intel/ExecutionUnitIsa.md) and its companions
(Encoding, Opcodes, Compaction, Media, Vme). **Nothing of it has run on hardware**: what the tests prove is that the bits agree with the
document and its generated tables.

State: implementation pass 11 done (the workflow's pass 6, then an independent review pass, then passes 2 and 3 of the second round). Identification, the generated tables, the bit encoding of every generation from Gen4 to Xe3P
including every SEND form (SEND, SENDC, SENDS, SENDSC, SENDG, SENDGC, register and immediate descriptors) and every branch form (Gen4/5
jump and pop counts, Gen6 jump counts, JIP/UIP, JMPI, CALL, CALLA, RET, BRD, BRC, GOTO, JOIN), the r0 header helpers, the whole software
scoreboard (field, pipes, the pass), the validator of sections 6, 11.3 to 11.5 and 11.10.1, and the structured control-flow linker with
the live-channel mask, and the shared-function messages of 11.11.2 to 11.11.10 (sampler, render target, URB, LSC, the Gen7 to Gen12.0
data port, pixel interpolator, message gateway with barriers, bindless thread dispatch and trace ray, the Gen4 to Gen6 math shared
function, data port, scratch, dual blocks, stream output and thread spawner: descriptors of every generation, headers and their set-up
code, payload layouts and lengths, parsers, the Xe3P 64-bit descriptors), the media block, AVC loop-filter, VME and CRE messages with
their generated field layouts, and the thread payloads of every stage (vertex, tessellation, geometry, fragment of all three eras with the
generated IZ table, compute, task, mesh, bindless, the VUE header), the Gen4/5 and Gen6 fixed-function kernels' fields and message
sequences, and instruction compaction of every generation from G45 (expansion, compaction with its immediate, canonicalisation and
refusal rules, three sources and DPAS, whole kernels with branch fix-up and padding) are implemented and tested, and so are the section 16 workarounds
with the platform table, the kernel binary rules and the kernel builder and assembler (labels, fix-ups, workarounds, scoreboard,
compaction, relocations). The shader back end (K2a, K2b, K2c, K2d1, K2d2) compiles TGSI vertex and fragment programs for Gen4 to
Xe3P, fragment kernels at SIMD8, SIMD16 or SIMD32 (not SIMD32 before Gen7), vertex kernels of Gen4 to Gen7.5 as 4x2 Align16 kernels,
with values that do not fit the register file spilled to scratch space, and is tested against an independently written EU model (K3a,
K3b); the loops and compute parts of the 18.12 test order wait for the TGSI parser (K3c, integration request R2). The checklist below
is the plan; ticked items are implemented and tested. Notes after an unticked item say what of it already exists.

## Checklist

Derived from section 18 of the document and from every other section, in bring-up order. An item is ticked only when its behaviour is
fully implemented and covered by a host test.

### A. Identification (sections 1.1, 1.2, 3)

- [x] A1. Generations Gen4 to Xe3P, graphics version to generation, encoding family, GRF count and width, compaction availability (1.1).
- [x] A2. Xe3 variable register count: allowed counts and the "Registers Per Thread" value (registers / 32) - 1 (1.1).
- [x] A3. Feature table of 1.2 and per-device properties (64-bit float, 64-bit integer, 32x32 multiply, CHV/BXT/GLK restrictions, MTL math-pipe DF).
- [x] A4. Opcode availability per generation (Opcodes companion corrected by 11.4 "Opcode availability per platform").

### B. Generated tables (companions; `generate_tables.py`)

- [x] B1. Field layouts of every encoding family (Encoding companion), with split ranges.
- [x] B2. Opcode numbers per encoding and the Gen4 to Gen8 table (Opcodes companion).
- [x] B3. Every enumeration of the Opcodes companion (conditions, predicates, math, SYNC, ARF, SFIDs, LSC, sampler, data port, URB, gateway, ...).
- [x] B4. Sampler message payload table (Opcodes companion, Gen9 and later).
- [x] B5. Every compaction table with its key layout (Compaction companion).
- [x] B6. VME field layouts (Vme companion), and the AVC loop-filter response and record (Media companion 2.3, 2.4), the IZ table (11.12.9).
  `generate_tables.py` -> `IntelEuMediaTables.hpp` (894 VME fields of 8 blocks, 3 generations; 176 + 81 loop-filter fields) and
  `IntelEuPayloadTables.hpp`.

### C. Bit-level encoding (section 18 items 2 and 3, sections 5, 11.1 to 11.3)

- [x] C1. 128-bit and 64-bit instruction words with split-field read and write, width checks (18.2).
- [x] C2. Data types and type codes per generation: register, immediate, three-source codes (5.4).
- [x] C3. Immediates: 32-bit, replicated 16-bit, 64-bit, V, UV, VF packing and expansion (5.4, 11.3).
- [x] C4. Numeric codes of the control fields: execution size, strides, width, channel offset, quarter and nibble control (5.5).
- [x] C5. Operand packing, Gen4 to Gen8 file-coded form incl. Align16, indirect and MRF (11.2.1).
- [x] C6. Operand packing, Gen9 to Gen11 (11.2.1, Gen8 layout).
- [x] C7. Operand packing, Gen12 and Gen12.5 14-bit operands (11.2.2).
- [x] C8. Operand packing, Xe2 and Xe3: 2-byte subregister units with the extra bit, 3-bit vertical stride, 11-bit indirect offset (11.2.2).
- [x] C9. Operand packing, Xe3P: source 1 scalar bit and the two-source execution-data-type form (11.2.2).
- [x] C10. Three-source packing: Align16 Gen6 to Gen9, Align1 Gen11, Gen12 and later (11.2.1, 11.2.2).
- [x] C11. Instruction encoder for every family and format (one, two, three sources, branch, send, nop) (11.1).
  Every branch form of E1 to E5 included. Gen6 CALL, RET, CASE, FORK and Gen4/5 MSAVE, MREST, PUSH, POP answer `NotSupportedYet`: the
  document gives no operand form for them (open gaps).
- [x] C12. Decoder for every family, the inverse of C11, checked by round trip (18.11).
  40000 random round trips per generation including every branch form, 6000 random sends per generation, hostile words and bit flips.
- [x] C13. MATH function field, SYNC function field, BFN function and condition, DPAS fields, math-macro extension (mme) positions (11.4, 11.5, 11.8).
  The mme operand positions are not in the document (section 2 names GED as their only source): see open gaps.

### D. Validation (sections 6, 11.4, 11.5, 11.10.1)

- [x] D1. Region rules 1 to 6 and destination rules (6.1, 6.2, 6.3).
- [x] D2. Source modifiers, conditional modifiers and predicates per instruction (6.4, 6.5).
- [x] D3. Accumulator rules (6.6) and mixed-size and 64-bit restrictions (6.7).
  The MACH-after-MUL and Gen7+ MUL source 1 rules span two instructions and are checked by `validate_program`.
- [x] D4. Scalar register rules and gather lists (6.8).
- [x] D5. Per-instruction rules: MATH (11.5), SEND (11.10.1), CSEL, BFN, immediates, vector-immediate destinations (11.3, 11.4).

### E. Flow control (section 11.6, 11.7)

- [x] E1. Gen7 and later: block structure, JIP and UIP in the generation's units, operand conventions per family.
  `link_control_flow` matches IF/ELSE/ENDIF, DO/WHILE, BREAK, CONTINUE and HALT and writes the offsets of the 11.6 tables.
- [x] E2. Gen8 and Gen9 ELSE workaround (Wa_220160235).
- [x] E3. Gen6 jump counts and the embedded comparison of IF.
- [x] E4. Gen4 and Gen5 jump and pop counts, IFF, DO, thread control "switch", SPF mode (ip arithmetic).
- [x] E5. JMPI, CALL, CALLA, RET, BRD, BRC, GOTO, JOIN operand forms and offsets.
  Gen7 and later; Gen6 CALL and RET are an open gap. The linker refuses unstructured branches (`FlowStatus::Unstructured`); K1 places them.
- [x] E6. Live-channel mask sequence (11.7).

### F. Software scoreboard (section 11.9, Gen12 and later)

- [x] F1. SWSB field encoding and decoding: Gen12, Gen12.5 (long pipe 0x50 + d), Xe2 and later, combined forms, Xe3P SBID counter.
- [x] F2. Pipe inference (11.9.2).
- [x] F3. Scoreboard pass (11.9.3): register tracking, RegDist, SBID allocation, SYNC.nop insertion, untracked registers, joins.

### G. Messages (sections 11.10, 11.11; Media and Vme companions)

- [x] G1. SEND forms per generation, 32-bit descriptor, register descriptors, Skylake bits 31:29 rule (11.10.1, 11.10.2).
- [x] G2. Extended descriptor, immediate scattering on Gen12 and later, ExBSO, Xe2 LSC base offset, gather send (11.10.3).
- [x] G3. SENDG 64-bit descriptor and indirect descriptors (11.10.4).
- [x] G4. r0 header fields (11.11.1).
- [x] G5. Sampler: descriptor, SIMD modes, header, payload per generation (11.11.2, Opcodes companion).
- [x] G6. Render target write and read (11.11.3).
- [x] G7. URB: Gen8 to Gen12.5 SIMD8, Gen4 to Gen7 block writes, FF_SYNC, vec4 headers, Xe2 LSC form (11.11.4).
- [x] G8. LSC descriptors, extended descriptors, payload sizes, fences, 64-bit Xe3P forms (11.11.5).
  Wa_14012437816 is a per-fence flag until J1 gives the device traits a platform list.
- [x] G9. Legacy data port messages Gen7 to Gen12.0 (11.11.6).
  Atomic counters, the SIMD4x2 forms and the A64 scattered subtypes other than byte are classified by the tables but not built (open gaps).
- [x] G10. Pixel interpolator (11.11.7).
- [x] G11. Message gateway: barrier per generation, other functions, Gen4/5 open, close, forward (11.11.8).
  Payloads of the gateway functions other than the barrier and the Gen4/5 open and forward are not in the document (open gap); their
  descriptors are built.
- [x] G12. Bindless thread dispatch and trace ray (11.11.9).
- [x] G13. Gen4 to Gen6 messages: math shared function, data port read and write, scratch, thread spawner, streamed vertex buffer write, dual block (11.5, 11.11.10).
  Render target unorm read and write, flush render cache and the Gen6 dword atomic write have no payload in the document (open gaps).
- [x] G14. Media block read and write, AVC loop-filter read (Media companion 1, 2), the Gen4 expanded-data block read (1.4).
- [x] G15. VME and CRE messages (Media companion 3, Vme companion): Gen6 to Gen9; Gen10/Gen11 are an open gap.

### H. Thread payloads (section 11.12)

- [x] H1. Vertex (SIMD8 and 4x2), tessellation control, tessellation evaluation, geometry layouts.
- [x] H2. Fragment Gen6 to Gen12.5, Xe2 and later, Gen4 and Gen5 with the IZ table; pixel position and interpolation helpers.
  The Gen12.5-and-later pixel position code is an open gap (see there).
- [x] H3. Compute, task, mesh, bindless layouts; VUE header contents.
- [x] H4. Gen4/5 clip, strips-and-fans and geometry kernels, Gen6 stream-output kernel (11.12.10).
  `IntelEuFixedFunction.hpp/.cpp`: topology codes, clip r0 DW2 fields, plane mask, fixed plane table, every layout, the message
  sequence of each kernel (FF_SYNC, URB writes with allocate/complete/EOT, SF transpose writes, SVB writes with commit), SOL indices.
  The kernels' arithmetic (clipping, plane equations) is EU code the family unit builds with K1; this unit has no floating point.

### I. Compaction (section 11.13)

- [x] I1. Compaction and expansion of one- and two-source instructions, every generation from G45.
- [x] I2. Three-source and DPAS compaction.
- [x] I3. Compact immediates, canonicalisation rules, refusals.
- [x] I4. Branch offset fix-up after compaction, NOP and NENOP padding.
  `IntelEuCompaction.hpp/.cpp` (`expand`, `compact`, `compact_instruction`, `compact_immediate`, `canonicalize_for_compaction`) and
  `IntelEuCompactProgram.cpp` (`compact_program`). A compaction is kept only when the word expands back to the native bits (outside the
  unused source 1 fields of a one-source instruction, see the open gaps).

### J. Workarounds and kernel layout (sections 10, 16)

- [x] J1. Every workaround of section 16, applied for the platforms it names. `IntelEuWorkarounds.hpp/.cpp`: the platform list of
  each row (`workaround_applies`, `Platform` and `platform_device_traits` with stepping in `IntelEuGeneration`), the program pass
  `apply_workarounds` (EOT payload range, ClearArf, Wa_14010017096, Wa_14015360517, Wa_22013689345, Wa_14014063774, Wa_1407528679,
  Wa_18035690555, Wa_22016140776, Wa_1604601757, cr0 thread control, Gen6 MATH, dword multiply, the Xe2 region restriction refused,
  Wa_16012383669 refused), the scoreboard options (Wa_14013672992, Wa_14010017096 accumulator, Wa_1407528679 SYNC waits), the
  compiler decisions (Wa_14012437816 fence flush, Wa_18019110168, Wa_16020916187, Wa_22012725308, Wa_14012688258, Wa_14017468336,
  Wa_22012766191) and the Wa_1805992985 TES end. IntelEuWorkaroundTest; the multiply lowerings are executed on `FakeIntelEuMachine`.
- [x] J2. Kernel binary rules: 64-byte start, 16-byte padding, prefetch padding, relocatable constant placeholder, several entry points (10).
  `IntelEuKernelImage.hpp/.cpp`, the placeholder MOV in `KernelBuilder::emit_relocatable_constant`; IntelEuAssemblerTest.

### K. Upper interface (contract section 4.4)

- [x] K1. Instruction builder and kernel assembler for family units (emit, labels, fix-ups). `IntelEuAssembler.hpp/.cpp`
  (`KernelBuilder`, `assemble`: workarounds, structured linking, label branches, basic blocks for the scoreboard, compaction with the
  relocations kept native, the Xe2 line option of `compact_program`); IntelEuAssemblerTest decodes the binaries of seven generations
  and checks every branch target.
- [x] K2a. `IShaderBackend` for Gen8, Gen9, Gen11, Gen12 and Gen12.5 (`IntelEuShaderBackend.hpp/.cpp`): TGSI vertex and fragment
  programs to SIMD8 Align1 kernels, one TGSI component per GRF, linear-scan allocation over the program's (loop-free) live ranges;
  the vertex payload of 11.12.1 (r1 URB handles, constants, four registers per element, the SGV element for VERTEXID/INSTANCEID),
  the VUE written by SIMD8 URB writes (Gen6 header with the point size, position, other outputs) ending in EOT; the fragment payload
  of 11.12.5 (barycentrics, source depth and W, constants, setup data), PLN or MAD interpolation, flat inputs, POSITION (pixel
  centre, depth, 1/W) and FACE; every ALU opcode of TgsiParse (MAD three-source from Gen11, MUL+ADD before; FDIV and POW lowered on
  Gen12.5, which has neither; the 16 x 16 high multiply; float masks from CMP), IF/UIF/ELSE/ENDIF, KILL and KILL_IF on a live-pixel
  flag, TEX/TXB/TXL as sampler messages (sample_l with LOD 0 in a vertex shader), the render target writes of 11.11.3 (one per colour
  target, COLOR0_WRITES_ALL_CBUFS, computed depth, the null target, the Gen8 to Gen10 header when there are several targets, the Gen11
  render target index through a register extended descriptor); assembly through `assemble` (workarounds, flow, scoreboard,
  compaction on or off), `validate_program`, the metadata and the 22 target words of `shader_target`. Failures are reported, never
  hidden: Parse with the line, Unsupported (partial programs, KILL or TXB in a vertex shader, saturate on integers, fragment outputs
  other than COLOR and POSITION, COLOR above 7, POSITION.xy on Gen12.5, TXB/TXL on cube arrays), TooLarge, OutOfMemory. Since K2c and
  K3b the same code generator covers every width and generation from Gen8 (below).
- [x] K2b. Back end for Gen6, Gen7 and Gen7.5 (`IntelEuShaderVec4.cpp` for vertex kernels, the scalar generator for fragment kernels;
  shared helpers in `IntelEuShaderBackendInternal.hpp`). Vertex (11.12.8): 4x2 threads, two vertices, one GRF per TGSI register (vertex
  0 in DW0 to DW3, vertex 1 in DW4 to DW7), Align16 SIMD8 instructions with TGSI swizzles and write masks (6.2), DP2/DP3/DP4 and the
  cross product through swizzles; payload r0, constants from r1 (vertical stride 0 so both vertices read the row), one register per
  vertex element; MATH and the dword multiply (and UMUL_HI's 16 x 16 halves) in Align1 on whole registers after the swizzled sources
  are copied (11.5: Gen6 MATH takes Align1 GRF operands of stride 1 only); immediates built per component with masked MOVs; IF on .x
  replicated into each vertex's four channels; texture fetches as SIMD8 sample_l messages whose parameter registers carry each vertex's
  coordinate in its four channels (Gen6: u, v, r, the fourth slot, LOD; Gen7: LOD, u, v, r), the four response registers gathered back
  with write masks; the VUE (Gen6 header in slot 0 with the point size in W, the position in slot 1) in interleaved block URB writes
  (11.11.4, even data counts padded, global offset = slot / 2, Gen7 header DW5 bits 15:8 set, the last write "complete" with EOT), at
  most 14 data registers per message on Gen7 (in r113 to r127) and 10 in m2 to m11 on Gen6; spills one register per value to scratch:
  scratch block messages on Gen7/7.5 (11.11.6), OWord block read/write of two OWords to the stateless surface 255 through the render
  cache with a copy of r0 (offset in OWords in DW2) on Gen6 (11.11.10). Fragment: the scalar generator on Gen6 builds every message
  payload in the message registers (sampler and render target from m1, scratch in m13 to m15), maps channel offsets to compression
  control (16 wide = compressed, channels 8 to 15 = second half), refuses SIMD32 (compression control cannot name channels 16 to 31),
  has one flag register (the workarounds get no scratch flag) and lays the sampler payload out as Gen5/6 does (u, v, r, fourth slot, LOD
  or bias; cube arrays refused: Sandy Bridge has none); MATH is split to 8 channels on Gen6 and Gen7; before Gen8 a kernel without colour
  outputs writes binding table entry 0, there being no null render target bit. Gen6 IF/ELSE carry jump counts (the ELSE's to the ENDIF),
  Gen7 JIP/UIP, through the linker. IntelEuShaderBackendTest runs the whole K3a/K3b order on Sandy Bridge (SIMD8, SIMD16), Ivy Bridge
  and Haswell (SIMD8, SIMD16, SIMD32), compaction on and off, against the EU model extended with Align16 operands and DP2/3/4, MRF
  m0 to m15, Gen6 compression control, Gen6 MATH limits, the interleaved block URB write of both generations, the Gen6/Gen7 sampler and
  render target descriptor positions and both scratch forms; the vertex spill case keeps 110 vec4 temporaries live.
- [x] K2c. Back end for Xe2, Xe3 and Xe3P (same files): 64-byte registers (a value of SIMD16 is one register, four vec4 constant rows a
  register), SIMD16 vertex kernels and SIMD16 or SIMD32 fragment kernels (SIMD8 refused, it does not exist there); the VUE written with
  one LSC store per slot to the URB SFID (11.11.4: A32 flat, D32, vector 4, the handles as addresses, the slot in the base offset, the
  last with EOT); the Xe2 fragment payload of 11.12.6 through `fragment_payload` (subspan fields in the upper half of r0/r1: back-facing
  DW9 bit 11, pixel mask DW15; barycentrics per 16 channels; the packed 12-byte setup data) with MAD interpolation; the Xe2 render
  target SIMD16/SIMD32 subtypes and extended descriptor (source depth bit 13, index from bit 21) through `build_render_target_write`;
  the Xe2 sampler SIMD modes (1 = SIMD16, 2 = SIMD32); the 32x32 dword multiply in place of the W regions that Wa_16012383669 restricts
  on Xe2 (UMUL_HI); no FDIV/POW (lowered as on Gen12.5). Xe3 and Xe3P kernels use the device's register count (256 by default, at
  least 128): the temporaries and the EOT payload sit in its last registers, and the target word `kRegistersUsed` tells the family unit
  the count to program. Xe3P uses SEND/SENDC, which it keeps (11.10.1); a contiguous row region <W;W,1> in source 1 is written as the
  full-vector <1;1,0> that Xe3P encodes with one bit (11.2.2), and comparisons write a destination of the sources' type, since there the
  destination type selects the execution type. Ray tracing, the per-polygon and coarse-pixel payload parts are outside what TGSI
  programs use.
- [x] K2d1. Vertex back end for Gen4, G45 and Gen5 (`IntelEuShaderVec4.cpp`, the 4x2 generator of K2b with a Gen4/5 path;
  `supports(Vertex)` is true there, `shader_backend_supports(g, stage)` answers per stage). Payloads in the message registers m1 upward,
  named by the SEND's base MRF, with a null source 0, or r0 as source 0 where the header is a copy of r0 (the implied move: URB writes,
  the Gen4/G45 sampler header); at least one constant register pushed (11.12.8 rule 2, `kConstantRegisters` is never 0 there); RCP, RSQ,
  SQRT, EX2, LG2, SIN, COS and POW through the math shared function (SFID 1, operand by implied move into m11, POW's second operand in
  m12), DIV as a reciprocal and a multiplication (no FDIV in the function); MAX/MIN and the integer forms as CMP and a predicated SEL (no
  condition modifier on SEL before Gen6); TRUNC and ROUND as RNDZ/RNDE with the round-increment condition R and a predicated ADD of 1.0;
  comparisons through the flag (MOV 0, predicated MOV of 1.0 or all ones); IF, ELSE and ENDIF with mask control disabled (the linker
  adds thread control "switch", jump and pop counts, IFF); vertex fetches as SIMD16 sample_lod messages with a header on Gen4 and G45
  (channels 0 to 7 used, parameters and results two registers apart) and as SIMD8 sample_l with the Gen5/6 layout on Gen5; the Gen4/5
  VUE: slot 0 the header (W = the point width as fixed point, size x 2^11 converted to unsigned and masked to bits 18:8; on Gen4 bit 6
  and a zeroed NDC position where the clip-space W is negative), slot 1 the NDC position (x/w, y/w, z/w, 1/w with 1/w from the math
  function), slot 2 the position, the other outputs from slot 3 (`ShaderLink::location`); interleaved block URB writes of at most eight
  data registers (global offsets stay whole rows), odd counts allowed, complete and EOT on the last; spills by OWord blocks to the
  stateless surface 255 (header m13, data m14, offset in bytes), each write with the commit, whose response register the kernel reads at
  once so that a later fill cannot pass the store. IntelEuShaderBackendTest runs on 965, G45 and Ironlake (compaction on and off) the
  vertex copy, the 77 ALU cases, the vertex texture fetch, a vertex program with divergent nested IF/ELSE/IFF, rounding at halves,
  MAX/MIN, the header and NDC cases (point width 300 wrapping, negative W on Gen4 and not on G45/Gen5, no PSIZE, a position with .z
  unwritten), the math SEND count and forms, a VUE of 11 slots in two messages, and the 110-temporary spill program, on the EU model
  extended with the Gen4/5 rules listed under Parts.
- [x] K2d2. Fragment back end for Gen4, G45 and Gen5, from the scalar generator at SIMD8 or SIMD16 (SIMD32 refused: compression
  control names channels 0 to 15 only). The pipeline state the payload depends on comes in through `ShaderBackendConfig::gen4_fragment`
  (`Gen4FragmentState`: alpha test, depth write and test, stencil write and test, line antialiasing off/sometimes/always, statistics);
  with the program's kill and computed depth it gives the IZ index and `gen4_fragment_payload` the layout (11.12.9); target words
  `kIzIndex`, `kAaStencilRegister`, `kDestinationDepth` and `kSourceDepthToTarget` tell the family unit what the kernel was built for.
  The setup data start with the VUE position (setup input 0, its .w the 1/W plane), the program's inputs follow (ShaderLink::location
  = setup input = VUE slot - 2). The prologue builds the pixel deltas (the 11.12.5 pixel positions minus the plane origin r1.0/r1.1)
  per 8 channels and 1 / (the interpolated 1/W) with the math shared function; inputs are interpolated with PLN (G45, Gen5) or LINE and
  MAC through the accumulator (Gen4) and multiplied by it; flat inputs are the constant term; POSITION.xy the pixel centres, .z the
  payload's source depth, .w the interpolated 1/W; FACE r1.6 bit 31. The Gen4/5 rules of the vertex path apply: message registers
  (payloads from m1, null source 0 and base MRF; math in m11/m12, scratch in m13 to m15), the math shared function per SIMD8 half (the
  second half with compression "second half"), DIV as a product with the reciprocal, CMP and a predicated SEL for MAX/MIN, comparisons
  and KILL_IF through the flag or bit 0, RNDZ/RNDE with R and a predicated ADD, IF/ELSE/ENDIF NoMask, scratch OWord blocks with the
  write commit. Textures: Gen5 as Gen6 (u, v, r, slot, LOD/bias); Gen4/G45 with the header from r0 and the Gen4 types, SIMD8 sample
  for TEX in a SIMD8 kernel and SIMD16 sample_l/sample_b messages (channels 8 to 15 off) for TXL/TXB. The render target write (11.11.3):
  the data port write SEND per target, header r0 by the implied move and r1 (the live-pixel mask in r0.0's low word when the kernel
  discards), the AA alpha / destination stencil register, the colours (SIMD16 interleaved R, G, B, A of channels 0 to 7, then 8 to 15),
  the computed or passed-through source depth, the destination depth; every operand is read (fills included) before the first message
  register is written, since the payload can reach m15. With line antialiasing "sometimes" and no stencil in the register, AND.nz of
  r1.6 bit 26 and a predicated JMPI choose between two complete write sequences (the JMPI is placed with a builder label). Also fixed
  here: `compact_program` refused a branch as too far when an earlier branch of the same round had made its instructions native after
  the layout was measured (it showed on G45 with a long IF/ELSE); the branch now waits for the next round's layout.
  IntelEuCompactionTest (`test_program_layouts`) compacts 256 nested IF/ELSE shapes with mixed compactable and native bodies on every
  compacting generation; without the fix G45 fails on the first shapes.
  IntelEuShaderBackendTest runs on 965, G45 and Ironlake at SIMD8 and SIMD16 (compaction on and off) the fragment cases of K3a (constant
  colour, interpolation with POSITION and FACE, the five texture forms, KILL_IF/KILL inside IF and NaN, nested IF/ELSE, three render
  targets with computed depth, a gap target, the null target), the 77 ALU cases as fragment kernels with flat inputs, the 40-temporary
  fragment spill program, and nine depth/stencil/alpha/statistics/line-antialiasing states with three programs each (source depth read,
  kill, kill with computed depth), both values of r1.6 bit 26: the payload layout, IZ index, LINE/PLN choice, the JMPI and every value
  of the write (colours, source depth passed through or computed, AA register, destination depth). The EU model gained LINE and MAC
  with the accumulator, JMPI, and the Gen4/5 render target write (message type 4 of the data port write, header pixel mask, interleaved
  colours, AA and depth registers by the windower's state), and the Gen4 SIMD16 sample_b form.
- [x] K3a. Test order of 18.12 for the K2a generations against an independently written EU model (`tests/FakeIntelEuShaderMachine.hpp`,
  IntelEuShaderBackendTest): Broadwell, Cherryview, Skylake, Broxton, Ice Lake, Tiger Lake, DG2 and Meteor Lake, each with compaction
  on and off; the binary decoded again (compacted words expanded) and run with payloads laid out from the document by the test: vertex
  copy to the URB, constant colour with EOT, interpolation, sampler messages, discard, nested IF/ELSE with divergent channels, 77 ALU
  cases against a host reference, several render targets, depth, the null target, the target words, every failure path and every
  out-of-memory point.
- [x] K3b. SIMD16 and SIMD32 variants and scratch spills of the 18.12 order. The back end takes `ShaderBackendConfig::fragment_simd`
  (8, 16 or 32; 0 = SIMD8 before Xe2, SIMD16 from Xe2). A value is 1, 2 or 4 registers (SIMD x 4 bytes / register size); an instruction
  whose operands would span more than two registers (SIMD32 before Xe2) is split into two SIMD16 halves with channel offsets 0 and 16
  (6.1 rule 6, 6.3); SIMD32 before Xe2 sends two SIMD16 sampler messages and two SIMD16 render target writes per target (slot groups 0
  and 1, 11.11.3 rule 3; "last render target" on both halves of the last target, EOT on the final message); the payload of each
  16-channel half (second subspan register r2, barycentrics, depth and W per half; pixel positions per 8 channels; back-facing and the
  pixel mask per half; the live-pixel flag f1 as two words for SIMD32). Spills: the linear scan takes, when no register unit is free,
  the value whose interval ends last to scratch space (target words `kScratchBytes` and `kSpilledValues` give the per-thread scratch
  size); it is filled into a temporary before every use and before every write (so a partial or predicated write keeps the other
  channels) and stored after the write, by the scratch block messages on Gen8 (header r0, offset in 32-byte units, 11.11.6), OWord block
  messages to binding table index 253 with a scratch header on Gen9 to Gen12.0, and transposed LSC D32 loads and stores with the scratch
  surface from r0.5 in a0.2 on Gen12.5 and later (11.11.5; ExBSO and the instruction's source 1 length from Xe2). On Tiger Lake-family
  parts (Wa_1407528679) a SIMD32 kernel that discards has no free flag for the workaround's live-channel mask: f1 is saved to a register
  around each scratch SEND. IntelEuShaderBackendTest runs every K3a case on 22 targets (Gen8 to Xe3P, SIMD8/16/32, compaction on and
  off), plus a vertex program with 60 live temporaries and a fragment program with 40 live temporaries, a divergent IF and a KILL_IF
  that spill on every target with 128 registers; the EU model keeps the scratch space as memory and checks each message form.
- [ ] K3c. Loops and compute with a barrier from the 18.12 order. TGSI as TgsiParse reads it has no loops and no compute stage
  (integration request R2, outside the unit); the allocator then has to extend live ranges over loop bodies (and spill slots with them).

### Sections without content

Sections 4, 7, 8, 12, 13, 14, 15 and 17 of the template are left out by the document itself (an instruction set has no bus resources,
initialization, firmware, display, engines, interrupts, power or kernel interface). Section 9 (memory) and 10 (submission) are covered
by G8, G9 and J2.

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| 1.1, 1.2, 3, 11.4 availability | `IntelEuGeneration.hpp/.cpp` | IntelEuTablesTest | generations, device traits, opcode numbers per generation |
| companions (Encoding, Opcodes, Compaction, Media 2.3/2.4, Vme), 11.12.9 | `generate_tables.py` -> `IntelEuFieldTables.hpp`, `IntelEuOpcodeTables.hpp`, `IntelEuCompactionTables.hpp`, `IntelEuMediaTables.hpp`, `IntelEuPayloadTables.hpp` | IntelEuTablesTest | generated; regenerate with `python3 generate_tables.py` in the unit folder |
| 5.4, 5.5, 11.3 | `IntelEuTypes.hpp/.cpp` | IntelEuTablesTest | type codes per era, immediates, control codes |
| 18.2 | `IntelEuBits.hpp` | IntelEuTablesTest | 128-bit word, split fields |
| 11.1, 11.2 | `IntelEuInstruction.hpp/.cpp`, `IntelEuInstructionInternal.hpp` | IntelEuEncodingTest | instruction model, dispatch, shared checks |
| 11.2.1 (Gen4 to Gen8) | `IntelEuEncodeLegacy.cpp` | IntelEuEncodingTest | Align1, Align16, MRF, COMPR4, compression control, Gen6 to Gen8 three sources, Gen7/Gen8 branches, DIM |
| 11.2.1 (Gen9, Gen11) | `IntelEuEncodePreXe.cpp` | IntelEuEncodingTest | Align1, Align16 (Gen9), Gen9 Align16 and Gen11 Align1 three sources, branches; golden IGT Gen9 render-copy kernel |
| 11.2.2 (Gen12 to Xe3P) | `IntelEuEncodeXe.cpp` | IntelEuEncodingTest | 14-bit operands, Xe2 2-byte subregisters, Xe3P scalar and two-source type forms, BFN, DPAS, SYNC, branches |
| 11.10.1 to 11.10.4 (bit layout) | `IntelEuEncodeLegacy.cpp`, `IntelEuEncodePreXe.cpp`, `IntelEuEncodeXe.cpp`, `send_checks` in `IntelEuInstruction.cpp` | IntelEuSendTest, IntelEuEncodingTest | SEND fields (`SendFields`) of every generation: Gen4/G45 SFID in the descriptor, Gen5 SFID field, Gen6 MRF payload, Gen7+ a0.0 descriptor, Gen9/11 SEND and SENDS with extended descriptors, Gen12+ scattered descriptors, ExBSO, fusion, Xe2 LSC base offset, Xe3 gather send, Xe3P SENDG with indirect descriptors |
| 11.10, 11.11.1 | `IntelEuSend.hpp/.cpp` | IntelEuSendTest | descriptor and extended-descriptor builders and parsers, `build_send`, message lengths, end-of-thread message per generation, r0 header constants and copy/zero/set/mask helpers |
| 11.9.1, 11.9.2 | `IntelEuScoreboard.hpp/.cpp` | IntelEuScoreboardTest | SWSB logical form, 8-bit and 10-bit encodings (exhaustive), instruction classes, pipe inference |
| 6, 11.3 to 11.5, 11.10.1 | `IntelEuValidate.hpp/.cpp` | IntelEuValidateTest | `validate` (one instruction: regions, destinations, Align16, indirect, modifiers, conditions, predicates, accumulator, mixed sizes, 64-bit restrictions, s0, immediates, MATH, CSEL, BFN, SEND lengths and ranges, EOT payload), `validate_program` (MACH after MUL, MUL source 1), `execution_type`, the violation and the operand it concerns |
| 11.6, 11.7 | `IntelEuFlow.hpp/.cpp`; branch forms in the three encoders and `subroutine_wire` in `IntelEuInstruction.cpp` | IntelEuFlowTest, IntelEuEncodingTest | Gen4/5 jump and pop counts, Gen6 jump counts and IF comparison, JMPI per generation, CALL/CALLA/RET/BRD/BRC; `link_control_flow` (Gen4/5 mask stacks with IFF and pop counts, SPF ip arithmetic, Gen6 counts, Gen7+ JIP/UIP, Gen8/9 ELSE workaround, HALT targets, output index map) and `live_channel_mask` |
| 11.9.3 | `IntelEuScoreboardPass.cpp` | IntelEuScoreboardPassTest | `assign_scoreboard`: per-register last writer per pipe and tokens, RegDist and SBID waits, round-robin tokens, SYNC.nop insertion, untracked registers (rule 7), optional SYNC.allwr before EOT, block joins and back edges to a fixed point, output index map for branch fix-ups |
| 11.11 shared helpers | `IntelEuMessageCode.hpp/.cpp`; `InstructionSequence` in `IntelEuSend.hpp` | (through the message tests) | one-channel header and descriptor arithmetic, every instruction checked by the native encoder |
| 11.11.2 | `IntelEuSampler.hpp/.cpp` | IntelEuSamplerTest | descriptor of every generation (Gen4 table by width, G45, Gen5/6, Gen7+, bits 29/30, Xe2 bit 31), SIMD modes, message availability, header DW2, sampler index of 16 and more, run-time index and descriptor code, bindless extended descriptors, payload order (Gen9 table with the Xe2 packed forms, Gen7/8 ld, Gen5/6 and Gen4 fixed layouts), response lengths, Xe3P 64-bit descriptor |
| 11.11.3 | `IntelEuRenderTarget.hpp/.cpp` | IntelEuRenderTargetTest | subtypes, descriptor of Gen4/5, Gen6, Gen7+, extended descriptor of Gen9, Gen11 to Gen12.5 and Xe2, header rules and set-up code, payload order and lengths, the SENDC with EOT/last, Gen8 null target bit, predication, render target read and its header, Xe3P 64-bit descriptor |
| 11.11.4 | `IntelEuUrb.hpp/.cpp` | IntelEuUrbTest | SIMD8 write/read and the Gen12.5 fence, block descriptors of Gen4 to Gen6, Gen7 and Gen8, write splitting with padding, DW5 channel enables, FF_SYNC header, descriptor and response, fixed-function DW2, vec4 header fields, the Xe2 LSC form (32-bit and SENDG) with the run-time channel mask |
| 11.11.5 | `IntelEuLsc.hpp/.cpp` | IntelEuLscTest | opcode classes, lengths, 32-bit descriptor and parser, fences with Wa_14012437816, 2D blocks, extended descriptors (flat, BTI, BSS/SS base offset, 2D), scratch surface code, Xe3P 64-bit load/store/atomic, typed, 2D block and fence descriptors |
| 11.11.6 | `IntelEuDataPort.hpp/.cpp` | IntelEuDataPortTest | untyped, A64, typed, scattered, OWord block, constant-cache, fence and scratch messages: SFID and type per generation (Ivy Bridge data and render cache, Haswell data cache 0 and 1), message control, header rules, payload and response lengths, split sends, descriptor parser, block/A64/typed/r0 header code, the SEND |
| 11.11.7 | `IntelEuInterpolator.hpp/.cpp` | IntelEuSharedFunctionTest | descriptor (message data, slot group, type, perspective, coarse, SIMD), lengths per register size, parser, run-time message data through a0.0, the SEND |
| 11.11.8 | `IntelEuGateway.hpp/.cpp` | IntelEuSharedFunctionTest | function codes per era (Gen4/5 open, close, forward; Gen7 barrier; IGA's Gen7.5+ table with Gen12.5 and Xe2 codes), descriptors, parser, barrier payloads of compute and tessellation-control kernels per generation, WAIT / SYNC.bar, the Gen4/5 open and forward payloads |
| 11.11.9 | `IntelEuRayTracing.hpp/.cpp` | IntelEuSharedFunctionTest | bindless thread dispatch and trace ray descriptors and lengths, source 0 code (globals, stack ID release, r1 copy, synchronous flag), per-channel trace payload value and code, the upper-half globals offset, SENDs, Xe3P 64-bit descriptors and parsers |
| 11.5, 11.11.10 | `IntelEuLegacyMessages.hpp/.cpp` | IntelEuLegacyMessageTest | Gen4/5 math shared function (descriptor, parser, SIMD8 and SIMD16 SENDs), Gen4 to Gen6 data port (types and fields per generation, read caches, write commit, lengths, parser, SEND), scratch message and offset, dual-block offsets, stream-output header, thread spawner and the root's spawn payload |
| Media companion 1 | `IntelEuMedia.hpp/.cpp` | IntelEuMediaTest | media block read and write of Gen4 to Gen12.0: SFID, type position and read path per generation, field-access bits, Gen5 sampler cache field mode, write commit, pitch and length table, parser, header DW2 and set-up code, the SEND |
| Media companion 2, 1.4 | `IntelEuLoopFilter.hpp/.cpp`, generated `IntelEuMediaTables.hpp` | IntelEuLoopFilterTest | G45/Gen5 AVC loop-filter read: descriptor, parser (bits 10:8 ignored), header code, SEND; packed record and expanded response fields read and written; the Gen4 16x16 block read of expanded data |
| Media companion 3, Vme companion | `IntelEuVme.hpp/.cpp`, generated `IntelEuMediaTables.hpp` | IntelEuVmeTest | VME and CRE descriptors of Gen6 to Gen9 (Gen7 QP cost-set index, IME stream modes and lengths, SIC, FBR, IDM), parser, blocks and their registers, every field of the 8 blocks read and written in an image, the EU code of a field write, message start code, SEND, Gen6/Gen7 result fields and vectors |
| 11.12.1 to 11.12.4, 11.12.7, 11.12.8 | `IntelEuPayload.hpp/.cpp` | IntelEuPayloadTest | vertex (SIMD8, 4x2), TCS (single and multi-patch, ICP handles, instance field), TES, GS (SIMD8, Gen7 4x2), compute, task, mesh, bindless payloads, their r0 and handle fields, VUE header of both eras with the fixed-point point width, position slots |
| 11.12.10 | `IntelEuFixedFunction.hpp/.cpp` | IntelEuFixedFunctionTest | Gen4/5 clip (r0 DW2, plane mask with the Gen4 negative 1/W rule, fixed plane bytes, plane offsets, layout, polygon edge flags, output DW2, vertex writes, empty end), SF (payload, r1 setup, z/w copy, sprite coefficients, transpose attribute writes), geometry (layout, output topology, 14-register split writes, Gen6 polygon gates), Gen6 stream output (SVBI payload, room check, destination indices with TRISTRIP_REVERSE, header sources, SVB writes with commit), Gen6 GS thread end |
| 11.13, Compaction companion | `IntelEuCompaction.hpp/.cpp`, generated `IntelEuCompactionTables.hpp` | IntelEuCompactionTest | table layouts of G45/Gen5, Gen6, Gen7/7.5, Gen8 (and Cherryview's three-source keys), Gen9, Gen11, Gen12, Gen12.5, Xe2/Xe3 and Xe3P; direct fields; expansion; compaction by table search with the 13-bit and 12-bit typed immediate rules; three-source (Gen8 and later) and DPAS (Xe2 and later) tables; canonicalisation (<N;N,1> to <1;1,0>, MOV F 0 to VF, MOV D to UD); refusals |
| 11.13 (programs) | `IntelEuCompactProgram.cpp` | IntelEuCompactionTest | `compact_program`: JIP/UIP patched to compacted positions, branches whose offsets do not fit made native, CALL-family and JMPI native, SPF ip arithmetic keeps a program native, G45 NENOP alignment, final compacted NOP, compaction off |
| 11.12.5, 11.12.6, 11.12.9 | `IntelEuFragmentPayload.hpp/.cpp`, generated `IntelEuPayloadTables.hpp` | IntelEuFragmentPayloadTest | fragment payloads of Gen6 to Gen12.5 (halves, polygons), Xe2 and later, Gen4/5 with the IZ table, statistics and line antialiasing; setup locations; subspan fields; pixel position, PLN and MAD interpolation and flat-input code |
| 16 | `IntelEuWorkarounds.hpp/.cpp`, platforms in `IntelEuGeneration.hpp/.cpp`, scoreboard options in `IntelEuScoreboardPass.cpp` | IntelEuWorkaroundTest | platform lists, program pass, scoreboard options, compiler decisions, Wa_1805992985 |
| 10 | `IntelEuKernelImage.hpp/.cpp` | IntelEuAssemblerTest | entries on 64-byte boundaries, relocations, prefetch padding, patching |
| contract 4.4 (builder) | `IntelEuAssembler.hpp/.cpp`, `keep_native` and `native_within_line` in `IntelEuCompactProgram.cpp` | IntelEuAssemblerTest | labels, fix-ups, assembly pipeline, relocations |
| contract 4.4 (shader back end), 11.11.2 to 11.11.6, 11.11.10, 11.12.1, 11.12.5, 11.12.6, 11.12.8, 11.12.9 | `IntelEuShaderBackend.hpp/.cpp`, `IntelEuShaderVec4.cpp`, `IntelEuShaderBackendInternal.hpp`; model `tests/FakeIntelEuShaderMachine.hpp` | IntelEuShaderBackendTest | complete against the EU model for Gen6 to Xe3P (vertex: SIMD8/16, 4x2 before Gen8; fragment SIMD8/16/32; scratch spills, metadata and target words, concurrent compiles from four threads) and for Gen4 to Gen5 vertex (K2d1) and fragment (K2d2, SIMD8/16) kernels. The EU model's Gen4/5 rules: LINE and MAC with the accumulator, JMPI, the render target write of the data port (header pixel mask, interleaved SIMD16 colours, AA and depth registers), MRF payloads with the base MRF and implied move, the Gen4/G45 descriptor lengths, the IF/IFF/ELSE/ENDIF mask stacks of 11.6.2 (refusing them without NoMask and thread switch), the math SFID, SEL without a condition, RNDE/RNDZ with the R condition, MATH refused, the URB write without the even rule and with an r0 header, the data port scratch blocks with commit, the Gen4/G45 sampler type fields, the G45 NENOP filler |
| registration | none: a library unit (`Driver.unit` has no `register` line) | - | the family units link it with `needs: IntelEu` |

Structural decisions. The unit is a library: it owns no device and no state shared between calls, so every function is reentrant and
needs no lock (`IntelEuShaderBackend::compile` is `const`; IntelEuShaderBackendTest compiles from four threads at once, also under
TSan). The row of DriverArchitecture.md 2.2 names `Graphics/Graphics3D/IntelGen9` as code to reuse: what exists there is
`Gen9GraphicsDevice`'s choice between the four built-in programs `graphics::EuProgram::{Colored,Textured}{Vertex,Fragment}`, with no
EU encoder or TGSI compiler of its own, so nothing of it is duplicated here and nothing here depends on it. Replacing those built-in
programs with kernels from `IntelEuShaderBackend` belongs to the Skylake family unit of wave 2 (it calls the back end from
`create_shader_module`, contract 4.4).

## Never run on hardware

No EU instruction built by this unit has been executed: there is no Intel GPU on the test machine and QEMU has no Intel GPU model. The
tests compare the encoder, decoder and compactor with the document's tables and with each other, and run the shader back end's kernels
on the independent EU model `tests/FakeIntelEuShaderMachine.hpp`. The unit has no device of its own, so no kernel image reaches it by
itself: it is compiled into every image (`arch: all`, checked with the kernel flags of x86_64, aarch64, riscv64 and loongarch64) and is
reached only through the Intel family units of wave 2 that name it in `needs:`. On real hardware the first thing to look at is the
family unit's boot-log line for the first kernel it submits (a hang or a GPU fault on the first draw points at the encoding, the
scoreboard or a message descriptor here).

## Open gaps

| Gap | Cause |
|---|---|
| Xe2 and later: only the destination and source 0 carry the extra subregister bit (bits 33, 87); source 1 and the three-source operands store subregister / 2 with no extra bit | The document says the subregister is "stored >> 1 with an extra bit" without naming the operands; resolved from the Mesa brw_eu_defines reference. Wrong for hardware if the other operands have a bit the reference does not use. |
| Gen8 and Gen9 Align16 three sources: the one-bit source 1 and source 2 type fields mean "this source is HF" | The companion names the fields without their meaning; taken from the Mesa reference. |
| Gen11 Align1 three sources: the destination subregister is stored in dwords (byte offset / 4) | Follows the document's GED-derived note; Mesa stores it raw. Not checked on hardware. |
| Three-source vertical stride code 3 means 8 or 16 (16 when 16 elements fill a GRF) | The decoder cannot tell them apart and reports 8; an encoder user gets the code it asked for. |
| VF immediates: 0.125 and other values below the 3-bit exponent range are not representable | Format limit (5.4); the packer refuses them. |
| Math-macro extension (mme) operand positions for INVM, RSQRTM and MADM | The document names GED's autogenerated tables as the only source and gives no positions; the encoder treats mme registers as ordinary accumulator ARFs. Needs those positions. |
| Align16 register-indirect operands on Gen4 to Gen7.5 | The Encoding companion gives the Align16 immediate layout for Gen8 only; the encoder refuses (`NotSupportedYet`). |
| G45 and Gen5 "mask control ex" (bit 28) | Not modelled; always written 0. |
| SENDG indirect descriptor 1 index (bits 40:38) overlaps descriptor bits 44:42 (11.10.4) | The document's two tables overlap and the Mesa reference has the same overlap. The encoder refuses a nonzero desc[44:42] together with indirect descriptor 1, and the decoder reports those bits as 0 then. Needs a hardware reference. |
| SENDG: the atomic-control bit (32) is the EOT bit of the SENDG layout | The encoder refuses atomic on SENDG; from the field tables, not stated in the text. |
| Gen9 and Gen11 one-block SEND with a register descriptor: bit 77 set and source 1 written as ARF with no register number; SENDS source 0 subregister 0 or 16 only (bit 68) | Positions resolved from the Mesa reference; the document gives the layout without these details. |
| Gen4 to Gen8: a decoded SEND descriptor immediate must have type UD, other types are refused | Convention of the Mesa reference; the document does not say what other types mean. |
| Gen12.5 "CPS" extended-descriptor bit | The document does not give its position; not modelled (the bit is written 0 and refused on decode where the layout has no room). |
| Extended descriptor bit 5 and bits 3:0 | Refused (bits 3:0 hold the SFID on the older layouts, bit 5 has no meaning in the document). |
| Xe3 gather send (s0 offset in bits 103:99, source 1 null) | Derived from 6.8 rules 4 and 6 and the scattered SEND layout; not checked against a reference encoding. |
| Gen12 and Gen12.5 combined SWSB forms (0x80 + (d << 4) + sbid): the RegDist pipe is implicit | Stored as `Pipe::None`; on Gen12.5 the pass only uses the form when the instruction's inferred pipe (`combined_inferred_pipe`) is the RegDist pipe and not the long pipe, and on a SEND only for a wait on all pipes. |
| Xe2 and later: a SEND carrying a pure DST or SRC token wait is refused | Rule 6 of 11.9.3; the pass moves such waits to a SYNC.nop. |
| Scoreboard pass: RegDist 1 against all pipes is taken to mean every earlier in-order instruction has completed (rule 7) | The document states rule 7 without the exact hardware semantics. |
| Scoreboard pass: register tracking is per whole GRF, flags, acc0/acc1, a0, s0; an indirect operand or gather send counts as reading every GRF, a SEND with a register descriptor as touching every register from its operands up | Conservative by design (rule 1 allows byte ranges); costs extra waits, never misses one. Flags are tracked on Gen12.0 too, where the document only names Gen12.5 and later. |
| Legacy (Gen4 to Gen8) Align16 SEND | Refused: the document gives SEND only in Align1. |
| Gen6 CALL and RET, Gen6 CASE and FORK, Gen4/5 MSAVE, MREST, PUSH, POP | The document lists the opcodes and nothing of their operands or offset units; IGA, the only source of the CALL forms, starts at Gen7.5. They answer `NotSupportedYet`. |
| CALL, CALLA, RET, BRD, BRC operand forms | From IGA's encoder as the document cites it (section 11.6 table): CALL/CALLA source 0 region <2;2,1> / <2;4,1> per generation, BRD/BRC destination ip:D with a W immediate (8-byte units) before Gen8, the register forms (CALL: GRF D; BRD/BRC: W before Gen8, D after), the return register taken as a direct GRF of type D or UD. CALL offsets are taken as bytes from the CALL itself on Gen7 to Gen11 (IGA's patching), Gen7 assumed like Gen7.5. Branch control is refused on them: the Opcodes companion lists the column, the document gives its meaning for ELSE and GOTO only. |
| Gen9 to Gen11 and Gen8 BRD: the unused source 1 bits hold what every one-source immediate has (ARF with source 0's type) | The document names that rule for the JIP-only branches; assumed for BRD. |
| Branch operand details resolved from the Mesa reference | Gen4/5 and JMPI ip operands written with the region <4;1,0> on every generation; DO with null UD operands; Gen6 IF/ELSE/ENDIF/WHILE destination file "immediate" with type W; Gen4/5 HALT encoded like BREAK (the document does not give its count); the linker keeps the caller's mask control on Gen4/5 IF (Mesa leaves the mask enabled), where the document says "mask control disabled" in one place. |
| JMPI units on G45, Gen6 and Gen7 | G45 is assumed to count 16-byte instructions like Gen4, Gen6 8-byte units from the next instruction like Gen5, Gen7 bytes like Gen7.5; a Gen4/5 backward JMPI keeps the 16-bit count with the upper half of the immediate zero. |
| Linker: HALT on Gen4 and Gen5 and unstructured branches (GOTO, JOIN, JMPI, CALL, ...) | The linker refuses them (`BadHaltTarget`, `Unstructured`): the document gives no Gen4/5 HALT rule, and placing other branches belongs to the kernel builder (K1). SPF mode refuses BREAK, CONTINUE and an unpredicated IF. |
| Validator: execution type | Taken as the widest source type, float winning a tie (B to W, UB to UW, V to W, UV to UW, VF to F); the document uses the term without defining it. |
| Validator: destination stride | Must equal the execution type size over the destination size, except a packed HF destination of a float operation (Gen8+) and a raw MOV; packed byte destinations only for raw MOV on every generation; indirect destinations only for MOV, MOVI and SMOV. Interpretations of 6.1 and 6.3. |
| Validator: three-source Align1 regions | Treated as one-dimensional (the stride is the horizontal or vertical stride), rules 1 to 5 skipped for them. |
| Validator: 64-bit restrictions (CHV, BXT, GLK, MTL) | "Same subregister and equal byte strides" read as source subregister equal to destination subregister and equal byte strides; whether DF immediates are allowed on Cherryview is unclear and they are allowed. |
| Validator: mixed float rules | Applied to Gen8 to Gen12.5 only, as the Mesa amber validator does; the document does not say whether Xe2 and later keep them. |
| Validator: MATH | Saturate refused on every generation (the document's 11.5 note); where 6.7 and 11.5 disagree on MATH types before Gen12.5, 11.5 is followed; TANH (function 9 on some generations) is not modelled. |
| Sampler: Gen4 SIMD8 KILLPIX | The Gen4 table lists the value; the document gives no payload or meaning and no Gen5 message corresponds. Not offered. |
| Sampler: SIMD4x2 payloads | The document names the vec4 mode but not its payload layout: `sampler_payload` refuses 4x2 (descriptor and response length are offered). |
| Sampler: Gen4 layouts of sample_d, ld and resinfo | sample_d coordinates are not padded (the document pads only before a LOD, bias or reference); ld is laid out like sample_l (three coordinate slots, then the LOD); resinfo takes the LOD alone as on Gen5/6. Interpretations, not checked. |
| Sampler: Gen4 to Gen6 lod (type 9), gather4 | No layout before Gen7 in the document: refused there. |
| Sampler: Xe2 types 18 and 19 | The enumeration gives 18 to both gather4_po_c and sample_mlod on Xe2; the payload table has the packed gather4_po_c row and none for sample_mlod or sample_compare_mlod (19), whose payloads are therefore refused. |
| Sampler: 16-bit return format | Descriptor bit 30, taken to exist from Gen8 (the enumeration's GFX8 name); refused on Gen7. The 16-bit parameter modes from Gen11 as the document says, though bit 29 exists on Gen9. |
| Sampler: bindless surface with an immediate extended descriptor | Taken as offset / 64 in bits 31:12 (offsets below 64 MiB); the document says "a multiple of 64 bytes in bits 31:12" without the shift. |
| Sampler: Xe3P bits 10:7 | Taken as an enable mask ("write mask"), the opposite sense of the header's write-disable bits. |
| Render target: Gen8 null render target | Instruction bit 80 is the low bit of source 0's horizontal stride code on Gen8: the builder writes source 0 as <8;8,1> for a null target and <0;1,0> otherwise. Gen9 and Gen11 put it in extended descriptor bit 20 (through SENDS, whose non-split SEND cannot hold that bit). |
| Render target: oMask before Xe2 | The payload carries it, but the document names no flag that tells the hardware before Xe2 (extended descriptor bit 12 from Xe2). |
| Render target: per-sample bit | Allowed from Gen7 (the table is headed "Gen7 and later"). Gen4/5 cannot select a render target index (refused) and have no source 0 alpha or oMask. |
| Render target: Gen12 read header DW9 | Written on Gen12 and Gen12.5 for the upper 16 channels ("Gen12" in the document). |
| Render target: Gen4/5 SIMD16 colour order | The payload builder counts the eight colour registers; the COMPR4 interleave is the caller's MOVs. |
| URB: Gen12.5 fence response | The document gives a one-register header; the builder asks for a one-register response like the LSC fence. |
| URB: block reads and atomics | Opcodes 2 to 5 from Gen7 (their names), 6 from Gen8; Gen4 to Gen6 offer writes and FF_SYNC only. |
| LSC: fence address size field | Left 0: the document gives scope, flush type and routing only. |
| LSC: 2D blocks | Gen12.5 takes the 4-bit cache field raw (the document gives 19:16 without a Gen12.5 table); the block payload and its lengths are the caller's (no layout in the document). |
| LSC: IGA-only opcodes | Strided load and store, uncompressed stores, the compression-control operation and the Xe2 append counters are classified but have no builder: their payloads are not in the document. |
| LSC: Wa_14012437816 | Applied when the fence request says so; the platform list (DG2, ATS-M, ARL-U) is not in the device traits yet (J1). |
| LSC: 64-bit stateless UGM | Address types 0 to 2 (all flat A64 forms) are taken as stateless, 3 as stateful; the document names only 2 and 3. Index scale counts the element size in memory. |
| LSC: lengths | Execution sizes 1 to 32 in powers of two on every LSC generation; the builder refuses only what the length fields cannot hold. |
| Data port: Ivy Bridge typed messages | 11.11.6 says all Ivy Bridge typed/untyped messages go to SFID 10, but the companion's Ivy Bridge data cache table has no typed types and the render cache table has them (5, 6, 13); Mesa's scheduler also files them under the render cache. Built as render cache (SFID 5) messages. |
| Data port: header rules | Read from 11.11.6: "[header on Gen7]" for untyped messages is taken as required on Gen7 and the caller's choice later; typed messages need the header before Gen11 and leave it to the caller from Gen11 (Mesa says Gen11 removed it; the document's table gives a header on every generation); A64 vector messages take none; blocks, fences and scratch always do. Mesa also gives stateless A32 messages a header: left to the caller. |
| Data port: memory fence on Gen7 | The 11.11.6 row says "Gen7.5 and later", the companion's Ivy Bridge table lists type 7; built from Gen7 with the commit bit on every generation. |
| Data port: constant cache | SFID 9 takes the data cache's read types (block 0, unaligned 1, dword scattered 3), as Mesa's pull-constant loads use them; the document says only "OWord block or dword scattered read controls". |
| Data port: scratch block messages | Gen7 to Gen8 only, as 11.11.6 heads the row (Mesa also uses them on Gen9 to Gen12.0); block size code 3 (8 registers) from Haswell, codes 0 to 2 on Ivy Bridge. |
| Data port: A64 OWord blocks and A64 atomics | A64 blocks require binding table index 253 or 255 like the other A64 messages, and have no 16-OWord form (the Gen12 code is given for the surface blocks); A64 atomics are SIMD8 only because bit 4 means 64-bit data there. |
| Data port: atomic counters (types 11, 12), SIMD4x2 untyped and typed atomics (3, 7), SIMD4x2 untyped surface messages, A64 scattered subtypes dword, qword and hword | Named by the companion, no control layout or payload in the document: not built (the parser answers empty). |
| Gateway: barrier response length | IGA's table gives 1 before Gen12.5, the 11.11.8 procedure (Mesa's practice) sends it with rlen 0; rlen 0 is used on every generation. |
| Gateway: Gen6 functions, Gen7 functions other than the barrier | Only Mesa's names exist for them (no payload in any source): refused. The compute barrier payload before Gen9 is the caller's (the document says so); a Gen12.5 tessellation-control barrier uses the compute form with no instance count. |
| Gateway: payloads of signal/monitor/wait event, save/restore barrier state, end of restore, restore BTD stack, system-routine barrier | IGA cites unreadable Bspec pages; the descriptors are built, the payloads are the caller's. |
| Gateway: Gen4/5 open and forward payloads | From the intel-vaapi-driver kernels' code and comments as the document reads them: the open keeps r0's DW4 bits 31:16 and clears DW5 bits other than the window, size and dispatch ID; the forward starts from a copy of r0. The open gets a response register although its descriptor (0x03100000 / 0x02000000) asks for none. SEND execution size 8 (16 from Xe2), as the end-of-thread message. |
| Pixel interpolator: Xe2 and later SIMD8 | Lengths are computed as one vector of channels x 4 bytes rounded up to whole registers (one 64-byte register for SIMD8); the document gives the 32-byte-register lengths only. Per-slot offset values (D, 1/16 pixel, -8 to 7) are the caller's. |
| Ray tracing: lengths on Xe2 | "Two registers per 8 channels" (BTD) and "one register per 8 channels" (trace ray) are read as 8 and 4 bytes per channel, so Xe2's 64-byte registers hold twice as many. Xe3P's ray query check and release opcodes (3, 4) are named by the companion with no payload: not built. |
| Gen4/5 math shared function | FDIV is refused there (11.5 gives no length for it); SIMD16 is offered for one-operand, one-register-response functions only, as two SENDs with base MRF + 1 and operand and destination registers + 1 (11.5 does not say where the second operand of a SIMD16 two-operand message goes). |
| Gen4 to Gen6 data port | Every message is sent with a header (Gen4: the implied r0); dual blocks only in the documented one-OWord form; the Gen4 and Gen5 stream-output write (type 5), render target unorm read and write, flush render cache and the Gen6 dword atomic write have no payload in the document and are not built; Gen6 scratch reads go through the render cache. |
| Thread spawner | The kernels' "descriptor 0" and "0x12" are taken as function control with message length 1 (the r0 payload); spawn, child and interrupted bits only on Gen4 and Gen5, Gen6 to Gen8 the end-of-thread forms. The spawn payload's DW3 takes sr0.0 bits 15:0. |
| Media block: generations and paths | The 1.1 table stops at Gen9; Gen11 and Gen12.0 are built like Gen9 (data cache 1, the Gen9 enumeration's types). Gen7.5 writes go to data cache 1 like Gen8's; the sampler cache field mode only on Gen5 and not with the frame override (stride 0); a Gen4 read and every Gen4/5 write need a width that is a multiple of 4. The FFTID placement (DW4 or DW5) is left as the copy of r0 provides it. |
| AVC loop filter: the derived part of the response | The data port computes alpha, beta, tc0 and the edge maps from the record (Media 2.4, from the H.264 tables, which the document cites but does not give); the unit lays out the message and both layouts and does not model that computation. |
| VME: Gen10 and Gen11 | The HEVC mode (descriptor bit 18, operations in bits 10:8) and the Gen11 message type 0 on SFID 13 used by igt have no lengths or payloads in the document, and the Vme companion covers Gen7.5 to Gen9 only: `vme_route` refuses Gen10 and later. |
| VME: Gen6 and Gen7 inter messages (type 1) | The 3.1 table gives the lengths of intra and mixed only: refused. Gen6 and Gen7 input fields exist only as Media 3.3/3.4's prose for the bytes vaapi sets; the field accessors start at Gen7.5 (the caller writes Gen6/Gen7 M0/M1 doublewords itself). |
| VME: universal input `Rec1_16x16_RefID` | The companion places this universal-input accessor at r4 byte 18, past the universal input (3 or 4 registers); kept as generated, an access needs an image that covers r4. |
| VME: field code | Immediate values only, written by AND/OR on the containing doubleword; no field of the companion fills a whole doubleword, so there is no MOV form. Gen6 MRF payloads cannot be read back: the code needs a GRF (built there, then moved). |
| VME: Gen6 motion vectors | Gen6 returns unsigned byte components inside the window; the byte arrangement in wb1 to wb4 is not given: only the per-pair conversion (subtract 4 x the window origin) is offered. |
| Payloads: Xe2 and later vertex-type stages | 11.12.1 to 11.12.4 say "Gen8 and later" without a 64-byte form: the same register counts are used on Xe2 and later. |
| Payloads: compute stack IDs | One word per channel (as the bindless r1) is taken for the compute stack-ID block's size; the document gives no size. |
| Payloads: TCS instance field on Gen7 and Gen8 | The document gives the single-patch instance number position from Gen9 only: `tcs_instance_field` refuses Gen7 and Gen8. |
| Fragment: sample positions and coverage before Xe2 | 11.12.5's note that Gen6 to Gen8 put the positions before the coverage mask "the reverse of the table" contradicts its own table, which already has that order; the Mesa references (elk and brw payload setup) use that order on every generation from Gen6, which is what is built. Coverage from Gen7 (Mesa asserts it). |
| Fragment: Xe2 "once" blocks | The sample position and sample offset registers are placed in the first 16-channel group after its coverage register, before the second group (Mesa's gfx20 payload); the document lists them as "once" without a position. Sample IDs on Xe2 are taken as DW8 bits 15:0. |
| Fragment: several polygons | Allowed from Gen12, up to 8 (the document gives no limit); before Xe2 the setup data of several polygons has no layout in the document, so setup inputs with more than one polygon are refused there. Per-primitive inputs (Xe2's two-components-per-32-bytes layout) are not modelled. |
| Fragment: Gen12.5 and later pixel positions | The document gives the immediates 0x01000100 and 0x01010000 without their element layout and instruction sequence (Mesa replicates each subspan twice and discards every other element): `pixel_position_code` refuses Gen12.5 and later. |
| Fixed-function kernels: "used" bit | Every vertex and attribute write sets URB "used" (the document names "unused" only for the header-only thread end and the FF_SYNC); the Mesa reference sets it on all other writes. |
| Fixed-function kernels: Gen6 geometry writes of an odd register count | 11.11.4 requires an even data count from Gen6, so the last part is padded by one register (the Mesa ff_gs kernel does not pad); the pad register's content is don't-care. |
| Fixed-function kernels: register order after the vertices | The document fixes only that the Gen5 FF_SYNC register and the temporaries follow the clip vertices; the unit puts the FF_SYNC register first. |
| Fixed-function kernels: point sprite sign | "+-1 / point width (sign from the sprite origin)": a lower-left origin is taken to give the negative Cy.y and C0.y = 1, an upper-left origin the positive one and C0.y = 0. |
| Fixed-function kernels: Gen4 negative 1/W flag (bit 20 or 21) | Mesa reads bit 20, the PRMs name bit 21 (document 19): bit 20 is followed, a hardware test on a pre-E0 965 settles it. |
| Compaction: unused source 1 fields of one-source instructions | The tables were built from encodings that fill a one-source instruction's source 1 type, file, register and region with particular values; this encoder writes zeros (or, before Gen12, ARF with source 0's type beside an immediate). When the exact word has no row, `compact_instruction` lets those fields take a row's values, provided the expansion decodes to the same instruction. Assumes the hardware ignores those fields, which the document's "non-present operands" rule says (and the tables themselves break). |
| Compaction: immediates on G45 and Gen5 | Refused: the Mesa reference refuses every instruction with an immediate before Gen6; the document's step 5 does not exclude them. |
| Compaction: three sources | Refused with an immediate (Gen11 file bits 43/45, Gen12 and later bits 46/47) and on Gen8 with bits 36:35 set; Gen11 Align1 three sources find no row in the Gen8 Align16 tables and stay native. From Gen12.5 the three-source tables hold <1;1,0> for contiguous sources and no conversion is made for three-source instructions (the decoder reads <8;8,1> and <1;1,0> differently). |
| Compaction: shared key bits | Where two tables of one instruction cover the same native bit (bit 49 of the Xe3P DPAS control and source keys), expansion takes it from the later table and compaction ignores it in the earlier. |
| Compaction: programs | JMPI, CALL, CALLA, RET, BRD and BRC stay native (their offsets are not patched); a program with ip arithmetic (Gen4/5 SPF) is not compacted at all; on G45 and Gen5 an instruction writing ip stays native. Canonicalisation choices (D to UD only for MOV without condition or saturate, VF only for a unit-stride F destination) follow step 2 as the Mesa reference applies it. |
| Workarounds: instruction prefetch padding | The document asks for padding "past the end" without an amount; 3584 bytes (56 lines, Bspec 56653 as quoted in Mesa's anv shader heap) is used for every generation (`kInstructionPrefetchBytes`). |
| Workarounds: ARL rows | "ARL" is taken as ARL-S, ARL-H and ARL-U where the document writes ARL; Wa_22013689345 and Wa_14012437816 name ARL-U only (the DG2-derived die) and apply there alone. |
| Workarounds: stepping ranges | A range "A0 to B0" is taken as A0 up to but not including B0 (`kSteppingB0`); a production part is `kSteppingProduction`. |
| Workarounds: Wa_16012383669 | The fix needs the subregister equations of BSpec 56640, which the document does not give: an instruction that hits it is detected and refused (`Unsupported`), not rewritten. |
| Workarounds: Wa_22013689345 | Applied after every UGM store or non-returning atomic whose cache control is not write-through or streaming; a descriptor in a register (unknown cache control) is taken as needing the fence. |
| Workarounds: Wa_1407528679 | Applied to NoMask SENDs inside control flow (the only NoMask instructions whose effect leaves the thread); NoMask ALU instructions are left alone. |
| Workarounds: mesh rows | Wa_18019110168 and Wa_16020916187 are given as predicates for the mesh compiler of the family units; the unit has no mesh stage of its own (TGSI has none). |
| Workarounds: Xe2 native line rule | `native_within_line` is an option of `compact_program`, off by default: the document states it as a recommendation. |
| Shader back end: generations | Vertex and fragment Gen4 to Xe3P. Gen10 has no generation of its own in the unit. |
| Shader back end: loops and compute (K3c) | TgsiParse, outside the unit, reads no loops and no compute stage (integration request R2), so the 18.12 loop and barrier cases cannot be written; the register allocator would then have to extend live ranges over loop bodies. |
| Gen4/5 fragment: plane origin | The pixel deltas are the pixel positions minus r1.0 (X) and r1.1 (Y) read as floats (`kGen4PlaneStartXByte`, `kGen4PlaneStartYByte`). 11.12.9 names r1 the subspan register but not these fields; taken from the reference compiler (Mesa `emit_interpolation_setup_gfx4`). The EU model and the test use the same reading, so only hardware can confirm it. |
| Gen4/5 fragment: back facing | FACE reads r1.6 bit 31 (`kGen4BackFacingBit`); not in the document, from Mesa `emit_frontfacing_interpolation`. |
| Gen4/5 fragment: perspective protocol | The setup data of input 0 are the VUE position with 1/W in .w (the SF kernel's layout, 11.12.10), the attribute planes are of attribute/W, and the kernel multiplies by 1 / (the interpolated 1/W); POSITION.w is that interpolated 1/W. The document gives the SF kernel's output but not what the fragment kernel must do with it; this is the reading the reference compiler implements. The setup layout per input is taken as the PLN operand layout (Cx, Cy, unused, C0) of 11.12.5. |
| Gen4/5 fragment: LINE and the accumulator | Gen4 has no accumulator write control bit (the Encoding companion gives it from Gen6); LINE into null then MAC relies on Gen4/5 arithmetic writing the accumulator implicitly, which 6.6 does not state. From the reference compiler, which emits the same pair; the EU model writes the accumulator on LINE and MAC only. |
| Gen4/5 fragment: the AA register with line antialiasing "sometimes" | Sent unconditionally when the IZ entry puts the destination stencil in it; otherwise r1.6 bit 26 chooses at run time. The document gives the bit but not the stencil case; the reference compiler decides so. |
| Gen4/5 fragment: header pixel mask of a kernel that does not discard | The kernel leaves r0.0's low word as dispatched; what the windower puts there is not in the document. The EU model takes the write's pixels as the execution mask AND that word, and the test dispatches 0xFFFF there. |
| Gen4/5 fragment: render target selection | Gen4/5 have no render target index: each colour target is its binding table entry (and the blend state follows it); `render_target_header_code` refuses an index other than 0 there. |
| Shader back end: Gen4/G45 vertex texture fetch | The Gen4 sampler table has no SIMD8 sample_l and the document gives no SIMD4x2 payload: a 4x2 thread sends a SIMD16 sample_lod message (header, u, v, r, LOD, two registers each) of which channels 0 to 7 are its two vertices and 8 to 15 are disabled. Correct by the Gen4 SIMD16 layout of 11.11.2; Mesa uses SIMD4x2 messages there. The EU model takes the Gen4 message's width from the SEND's execution size (the type field has no SIMD mode), an assumption. |
| Shader back end: Gen4/5 RNDZ and RNDE | 11.4 says the "R" condition marks the channels that need the follow-up ADD of 1.0, not what the instruction writes before it: the EU model writes the rounded-down value and flags where the exact result is one more, which makes RNDZ + ADD and RNDE + ADD exact. If the hardware writes something else the TRUNC/ROUND results are off by one at the flagged channels; the ROUND/TRUNC test at halves would show it on hardware first. |
| Shader back end: Gen4/5 comparisons | SEQ, SLT and the integer comparisons are built from the flag (a MOV of 0 and a predicated MOV of 1.0 or all ones), not from CMP's destination, because Mesa treats only bit 0 of a Gen4/5 CMP destination as defined while the document gives all ones or zero: the flag is right under either reading. |
| Shader back end: Gen4/5 VUE header | No user clip flags (TGSI as parsed has no clip distances); the point width is converted with a float-to-unsigned MOV after MUL by 2048, so a negative size gives the converted value of the MOV (11.4) masked, which the document leaves undefined (`vue_point_width_fixed` is empty there). The negative-W fix-up applies on Gen4 only, as 11.12.8 says ("parts with the negative-1/W bug"), not on G45. |
| Shader back end: Gen4/5 scratch commit | A spill store asks for the write commit (11.11.10) and the kernel reads its response register with a one-channel MOV to null straight after, so that the dependency stalls the thread until the commit returns; the document says the commit is needed but not how a kernel waits, and this follows the general rule that reading a SEND's response waits for it. |
| Shader back end: 4x2 vertex texture fetches | The document gives no SIMD4x2 sampler payload, only SIMD8 and SIMD16 (11.11.2): a vertex kernel before Gen8 sends a SIMD8 message whose channels 0 to 3 carry vertex 0's coordinate and 4 to 7 vertex 1's, and takes R, G, B, A of each vertex from its own channels of the four response registers. Correct by the document's SIMD8 layout; Mesa uses the SIMD4x2 form instead. |
| Shader back end: 4x2 URB writes | The vertex's URB entry is named by the copy of r0 in the message header (11.12.8 says r0 carries the handles; the field positions are not given). The "used" bit of the Gen6 descriptor (11.11.4) is left clear: the document gives no meaning for it, and FF_SYNC is documented with it clear. The EU model takes the two halves of the thread as the two vertices' entries. |
| Shader back end: no null render target before Gen8 | A fragment kernel without colour outputs writes binding table entry 0 (target word `kRenderTargetMask` 0); the family unit must bind a null surface there. |
| Shader back end: 4x2 MAD and LRP | Lowered to MUL and ADD (two roundings) rather than the Align16 three-source MAD; the Gen8 and later scalar generator's MAD is fused. The ALU tests compare with a tolerance and pass; a program depending on the single rounding sees a different last bit. |
| Shader back end: Gen6 SIMD32 fragment kernels | Refused (Unsupported): Gen6 names the channels of an instruction only by compression control, channels 0 to 15 (5.5). |
| Shader back end: Xe2 vertex width | SIMD16 vertex kernels from Xe2: the document gives the SIMD8 vertex payload (11.12.1) and says SIMD16 is the minimum dispatch with 64-byte registers; the vertex width is resolved from Mesa (`brw_compile_vs`: dispatch width 16 from version 20). Not checked on hardware. |
| Shader back end: scratch header before LSC | Gen9 to Gen12.0 spill through OWord block messages to binding table index 253 whose header is zero except DW2 = offset in OWords, DW3 = r0.3 bits 3:0 and DW5 = r0.5 bits 31:10. The document lists the OWord block messages and index 253 for scratch, but not the header beyond DW2: the rest is resolved from Mesa (`brw_reg_allocate.cpp`, `generate_scratch_header`). The Gen8 scratch block messages need no such choice (header r0). |
| Shader back end: LSC scratch offsets | The transposed LSC scratch messages take the address in bytes (slot x value size), as Mesa's spill code does; the document's one sentence on Gen12.5 scratch says "offsets in dwords". Resolved from the reference; check on hardware first if spilled values come back wrong. |
| Shader back end: SIMD32 discard and spills on Tiger Lake-family parts | The live-pixel flag f1 is copied to a register and back around each scratch SEND so that Wa_1407528679 can build its mask in f1; correct by the model, never run on hardware. Mesa instead drops SIMD32 kernels that spill. |
| Shader back end: array index of 1D and 2D array textures | Sent in the slot after the last coordinate (v for 1D arrays, r for 2D arrays) and in ai for cube arrays, as Mesa does; the payload table names the slots without saying which carries the layer. TXB and TXL on cube arrays need a fifth parameter TGSI's four components cannot hold: refused. |
| Shader back end: POSITION.w | Delivered as 1 / (source W), the reciprocal of what the payload holds (Mesa's gl_FragCoord.w); POSITION.xy on Gen12.5 is refused because `pixel_position_code` is (see the fragment gap above). |
| Shader back end: VERTEXID and INSTANCEID | Taken from one SGV element after the attributes, component 0 and component 1; the target words tell the pipeline state (3DSTATE_VF_SGVS) which. |
| Shader back end: KILL | A live-pixel flag (f0.1 for SIMD8 and SIMD16, f1.0 as two words for SIMD32, from the dispatch mask of each half's subspan register) cleared by the discards; the render target writes are predicated on it, or carry it as the header's pixel mask. A thread whose pixels are all killed still sends its writes, predicated off, and ends through the EOT of the last one, which is taken to be honoured when every channel is predicated off. |
| Shader back end: Gen11 render target index | Bits 15:12 of the extended descriptor, which the immediate SENDS form cannot hold (bits 31:16 and the length only): written to a0.2 with the SFID in bits 3:0 and sent as SENDS with a register extended descriptor. Not checked on hardware. |
| Shader back end: spill cost | A spilled value is filled before every access and stored after every write, with no reuse of a fill between instructions and no rematerialisation; the choice of what to spill is the longest remaining interval. Correct, not tuned (no hardware to measure on). |
| EU model of the back-end test: three-source Align1 width | The decoded operands carry a vertical and a horizontal stride but no width: the model takes vstride / hstride, a scalar per row when hstride is 0 and one row when vstride is 0 (source 2 has only hstride). The document gives the stride codes, not how the width follows. |
| EU model of the back-end test: conditions and predication | A condition modifier writes the flag bits of enabled channels only, a predicated SEND's EOT still ends the thread, and the fake sampler returns its first four parameters; assumptions of the model, as Mesa relies on them. |

## Integration requests

### R1: report the TGSI parser's out-of-memory as OutOfMemory
- File: src/Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.hpp/.cpp (`parse_tgsi`) and
  src/Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp (`shader_parsed_source`)
- Change: give `parse_tgsi` a distinct result for an allocation failure (for example an `out_of_memory` flag in its error out-parameter
  beside the message and line) and have `shader_parsed_source` set `*error = ShaderError::OutOfMemory` for it instead of `Parse`.
- Why: an allocation failure inside the parser reaches every back end as `ShaderError::Parse` with the message "out of memory", so a
  caller cannot tell a bad program from a full heap.
- Without it: allocation failures in the parser are reported as Parse errors; the back end's own allocations already return
  OutOfMemory (IntelEuShaderBackendTest walks every one with a pre-parsed program).

### R2: loops and the compute stage in TgsiParse
- File: src/Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.hpp/.cpp
- Change: parse BGNLOOP, ENDLOOP, BRK and CONT into `gcn::TgsiShader` (with their nesting, as IF/ELSE/ENDIF are), and a COMP processor
  with its block size property and BARRIER.
- Why: section 18.12's test order (loops, compute with a barrier: checklist K3c) cannot be expressed in the parsed form.
- Without it: vertex and fragment programs without loops compile; a program with loops or a compute stage is refused by the parser.
  The back end's register allocator assumes loop-free live ranges and must extend them over loop bodies when R2 lands.

## How to check

The shader back end calls `gcn::parse_tgsi`, so every test that links the unit's sources (`@unit`, and a family unit's `@needs`) also
links `src/Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.cpp` and `src/Emulation/SoftFloat.cpp` (both in every kernel image).

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/EuIsa --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/EuIsa --no-compile --test IntelEuShaderBackendTest   # one test
```

Threads: only IntelEuShaderBackendTest runs threads (four threads compiling through one shared back end on every target of the test and
comparing with a lone compile); it was also built with `-fsanitize=thread` (flags of tests/run_host_tests.sh without ASan/UBSan, output
under build/hosttmp/IntelEuTsan, `TSAN_OPTIONS=halt_on_error=1`) and passed with no report on all 30 targets (Gen6 to Xe3P, the 4x2
vertex generator included) in pass 10, and again with the Gen4/5 fragment kernels (K2d2) in the review after pass 11. The other tests are single-threaded: the unit has no shared state.

Twenty-four host tests (`IntelEuShaderBackendTest`: TGSI programs compiled for 30 targets from Sandy Bridge to Xe3P (SIMD8/16/32, 4x2 vertex kernels before Gen8) and vertex programs for 965, G45 and Ironlake, with compaction on
and off, decoded and run on an independent EU model against host references, the metadata and target words, every failure and
out-of-memory path; `IntelEuWorkaroundTest`: platform lists of every row on 21 platforms and four steppings, each program rewrite and its refusals, the multiply lowerings run on an EU model; `IntelEuAssemblerTest`: kernels with structured flow, JMPI, GOTO/JOIN, HALT and relocations assembled for seven generations and decoded again, builder and assembler refusals, the kernel binary; `IntelEuFixedFunctionTest`: the Gen4 to Gen6 fixed-function kernels' fields, layouts and message sequences;
`IntelEuCompactionTest`: hand-built compacted words of Gen9, Gen12 and Xe2 against companion rows, round trips of moves, arithmetic,
immediates and three sources on all 13 compacting generations, every 12-bit immediate of every type, canonicalisation, refusals, 20000
random words per generation with bit flips, whole kernels with structured branches on every generation, 256 nested IF/ELSE layouts per
generation, G45 NENOPs, padding): `IntelEuTablesTest` (generated tables against facts written out by hand from the document, generations, types,
immediates, control codes), `IntelEuEncodingTest` (field positions per family, the golden Gen9 kernel with its two SENDS, refusals,
random round trips on all 14 generations, hostile words and bit flips), `IntelEuSendTest` (SEND field positions of every layout,
6000 random sends per generation with bit flips, descriptors, `build_send`, end-of-thread messages, r0 header helpers),
`IntelEuScoreboardTest` (every row of the 11.9.1 tables, all 256 / 1024 field values of every generation and class, pipe rules) and
`IntelEuScoreboardPassTest` (RegDist, tokens, SYNC.nop insertion, Xe2 rules, rule 7, EOT, joins and back edges, refusals),
`IntelEuValidateTest` (each rule of sections 6, 11.3 to 11.5 and 11.10.1 accepted and refused per generation, the golden Gen9 kernel,
ordinary code of every generation, 20000 hostile decoded words per generation) and `IntelEuFlowTest` (Gen4/5 and Gen6 branch fields,
JMPI, CALL, CALLA, RET, BRD and BRC fields per generation, the linker's offsets on every family, the ELSE workaround, SPF, HALT,
refusals, the live-channel sequence on all 14 generations), `IntelEuSamplerTest`, `IntelEuRenderTargetTest`, `IntelEuUrbTest` and
`IntelEuLscTest` (descriptor bits per generation against 11.11.2 to 11.11.5 and the Encoding companion, every refusal, random
descriptors through the parsers, 64-bit descriptors with bit flips, header code, payload layouts, SENDs encoded and decoded). `IntelEuDataPortTest` (Gen7 to Gen12.0 data port: SFID and type of every operation per generation written out by hand, field
positions against the Encoding companion, message controls, lengths, every refusal, 20000 random messages per generation through the
parser with bit flips, hostile descriptors on every SFID, header code, SENDs and split sends), `IntelEuSharedFunctionTest` (pixel
interpolator, gateway and ray tracing: every descriptor value through the parsers, barrier payloads and Gen4/5 gateway, BTD and trace ray
header code run on a small interpreter against the 11.11.8 and 11.11.9 formulas, SENDs) and `IntelEuLegacyMessageTest` (Gen4/5 math,
Gen4 to Gen6 data port fields per generation and every function control through the parser, scratch, dual blocks, stream output,
thread spawner with the documented descriptor values, SENDs), `IntelEuMediaTest` (every example descriptor of the Media companion's
1.1 table rebuilt, pitch and length tables, refusals, every function control through the parser, header code, SENDs),
`IntelEuLoopFilterTest` (the 2.1 descriptors, every bit flipped through the parser, header code, SENDs, the generated layouts against
facts written out by hand and the 2.4 claim that the response starts with the record, field access with random values and bit flips),
`IntelEuVmeTest` (every descriptor of Media 3.1, the Gen7 QP formula for every QP, stream-mode lengths, every valid message and 20000
random descriptors per generation through the parser, field positions by hand, every field of every block in range and through an image,
the field code run on a small interpreter, SENDs), `IntelEuPayloadTest` and `IntelEuFragmentPayloadTest` (every layout of 11.12 written
out by hand per generation, refusals, r0 and subspan fields, the point width against an exact model over 200000 floats, pixel positions
evaluated against the 11.12.5 formula, interpolation code encoded per generation, the IZ table and the Gen4/5 layouts). The loongarch64 compile reports the toolchain's "triple-implied ABI" notice
twice per source; the unit's own code compiles without warnings on all four architectures.
