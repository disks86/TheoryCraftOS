# Arm Mali Utgard (Mali-400, Mali-450): state of the driver unit

Unit folder `src/Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/`, manifest `Driver.unit` (name `MaliUtgard`, registered as `mali-utgard` by
`hardware::mali_utgard::register_mali_utgard`), namespace `hardware::mali_utgard`, for the AArch64 kernel image (`arch: aarch64`). Written from
[MaliUtgard.md](../../Arm/MaliUtgard.md) and its companions (Registers, Descriptors, ShaderIsa, Counters). **Nothing of it has run on hardware or
in QEMU** (QEMU has no Utgard machine): everything is validated against the device model `tests/FakeMaliUtgardGpu.hpp`, written from the hardware
document. The unit is in progress: the per-unit register layer (A, B, C1-C4), the device that drives it (C5-C7, H: resources, job queues, interrupts,
recovery, runtime PM, suspend/resume, frequency scaling), the performance counters (I), the command streams and tiling (D), the rendering state (E),
the GP and PP instruction encodings with their program validators (F1, F2), the TGSI vertex compiler (F3) and fragment compiler with spilling (F4,
F4b) behind one `IShaderBackend`, the 3D device `graphics::IGraphicsDevice` (G1) and the registration (G2) are done. It registers every compatible
of 1.2 and its instance runs the GPU (`status()` names model, PP count, revision, interrupts or polling, and the clock range), offers the shader
backend for both stages and, in builds whose compiler takes the interface header (host builds; not the AArch64 kernel yet, R5), the graphics device,
whose frames run end to end on the board model with the job model `tests/FakeMaliUtgardRenderer.hpp`.

## Checklist

Bring-up order. `[x]` done and tested, `[ ]` not yet, `[gap]` recorded as an open gap with its cause. Section numbers are those of
MaliUtgard.md.

### A. Identification and resources
- [x] A1 Register and field constants generated from MaliUtgard.Registers.md (`generate_registers.py` -> `MaliUtgardRegisters.hpp`),
  with the interrupt groupings and the write-back register table; counter event tables from MaliUtgard.Counters.md.
- [x] A2 Models and unit layout (1.1, 4.1): Mali-400 / Mali-450 / Mali-470 / Mali-300 offsets, which L2 cache each PP uses, PMU domain
  masks per model (5.5), BCAST bit of each PP base (5.6), the register-space size of each unit (4.1).
- [x] A3 Device-tree compatibles to model (1.2), the vendor names, and the GP/PP `VERSION` decode (1.3) with product names.
- [x] A4 Unit discovery (7.2): MMU `DTE_ADDR` probe (0xCAFEBABE reads 0xCAFEB000), a PP is present iff its interrupt, its MMU and its
  L2 cache are, PMU present iff `pmu` interrupt, required units missing fails, present-PP mask.
- [x] A5 Resources (4.3, 7.1, 15.1): clock `bus` then `core`, resets (array), supply `mali`, power domain; power-down in reverse; every
  step undone on failure; `Unsupported` handled as "left as the firmware set it". (`MaliUtgardResources`.) The power domain is taken
  first and given back last; a `NotFound` for a resource the node references counts as firmware-managed too; the two clocks are required,
  the rest optional. Resets are addressed by name (gap below).

### B. Unit initialisation
- [x] B1 PMU (7.3, 5.5): `INT_MASK` 0, `SW_DELAY` 0xFFFF, power up what `STATUS` shows off (parallel mask) with the 100 us / 100 ms
  poll, clear; power-down with no wait on Mali-300/400 when everything goes off and a wait on Mali-450/470; the domain of every unit
  (`pmu_*_domain`). Keeping an L2 domain up while a PP that uses it is up is the device's (C5/H2).
- [x] B2 L2 cache (5.4, 7.4): flush with COMMAND_BUSY polled before and after every command, `ENABLE` 3, `MAX_READS` 0x1C, `CLEAR_PAGE`
  for up to three pages else `CLEAR_ALL`, `SIZE` decode.
- [x] B3 MMU (5.3, 7.6, 9.3): hard reset with the 0xCAFEBABE marker and the `DTE_ADDR` == 0 poll, initialisation, ENABLE_PAGING poll,
  stall (not when paging is off or a fault is active; stops when a fault appears), address-space switch, ZAP_CACHE alone for the same
  space, `ZAP_ONE_LINE` not used (gap).
- [x] B4 Address space (9.1, 9.2, 9.4): two-level 4 KiB tables with `PageTableBuilder`, flags 0x1DF, a VA allocator, the Mali-450 VA
  limit 0xFFF00000 and the DLBU page mapped at 0xFFF00000, the L2 pages to invalidate after a change (`TouchedPages`), thread-safe
  (tested from four threads). An idle MMU gets an initialised space with nothing mapped (device, C5).
- [x] B5 Fault-flush directory (15.3, vendor): 1024 directory entries to one table whose 1024 entries map one zeroed page with 0x7.
- [x] B6 GP (5.1, 7.5): `VERSION`, soft reset (started after a job, waited before the next), hard reset with the counter-limit scratch
  register and the bus-stop poll (abandoned on timeout as Linux does), interrupt masks.
- [x] B7 PP (5.2, 7.5): soft reset (`INT_RAWSTAT` written with `MASK_ALL`, wait for RENDERING_ACTIVE clear and RAWSTAT ==
  RESET_COMPLETED), hard reset.
- [x] B8 Mali-450 BCAST (5.6, 7.7) and DLBU (5.7, 7.7): initialisation, per-job masks, disable, the DLBU working page.

### C. Submission and interrupts
- [x] C1 GP job start (10.2): validation, growable heap end, `CMD` UPDATE_PLBU_ALLOC then the start command, the PLBU start address
  remembered (GX525 erratum 499714); completion classification (both lists, `STATUS` VS/PLBU active, error bits, resumable out of
  memory); heap pointer read back.
- [x] C2 Tile-heap growth (10.5), unit level: the size check, doubling from 8 pages up to the buffer, the new range, INT_MASK and
  UPDATE_PLBU_ALLOC. The range end is kept at the backed part of the buffer (10.5 step 4's advice), not Linux's start + size. Backing
  and mapping the pages, the L2 flush and the GPMMU zap are the device's (C5).
- [x] C3 PP job on Mali-400 (10.6): per-PP FRAME and STACK, 23 frame words, 3 x 12 WB words, START_RENDERING; per-PP interrupt (14).
- [x] C4 PP job on Mali-450 (10.6): DLBU or per-PP tile streams, BCAST mask, broadcast frame/WB writes, per-PP STACK/FRAME, broadcast
  start; merged-interrupt completion reading `STATUS` then `INT_STATUS`.
- [x] C5 Device: job queues per pipe, dependencies (PP job after its GP job), L2 flush before each job, VM switch, 10 s timeout, fences,
  asynchronous soft reset after success, completion through `DeferredWork` or polling (10.1, 10.8, 14). (`MaliUtgardDevice`.) Also:
  address spaces and buffers with the L2 invalidate of the written table pages, the TLB zap when a loaded space changes, the idle MMUs moved
  to the empty space before a directory is freed, a space with jobs refused for destruction; the tile heap's backing grows one
  `DmaBuffer` piece at a time (10.5 steps 3-6: map, L2 flush, GPMMU zap, then the resume).
- [x] C6 Recovery (15.3): Linux sequence (mask, hard reset of every processor, BCAST re-initialisation written to BCAST, MMU reset of
  the faulting MMUs one by one) and the vendor's gentler fault-flush sequence; hang limit; failed fences. `Recovery::Linux` (default
  for errors and timeouts) and `Recovery::Vendor` (STOP_BUS, the fault-flush directory, PAGE_FAULT_DONE, then the same resets; used only
  for a page fault, a read bus error leaves the MMU translating and is simply reset). Errors are never resubmitted; a timed-out job is
  rerun while its hangs stay under `hang_limit` (default 0, as Linux). A pipe whose reset does not finish is lost: its jobs fail with
  `Stopped`, the other pipe goes on, and the next submission power-cycles the GPU when the other pipe is idle.
- [x] C7 Fast interrupt routines for every line (`gp`, `gpmmu`, `pp`, `pp<i>`, `ppmmu<i>`, `combined`), shared lines, polling when
  `attach()` is refused; the PMU line is not used (14, 4.2). The routines read and acknowledge only; the service runs in the
  `DeferredWork` thread. A power gate keeps routines off a powered-down GPU (a raised line then is not ours), and power-down waits for
  routines already inside. Lines that could not be attached are polled by the housekeeping thread every 10 ms.

### D. Command streams and tiling
- [x] D1 Frame geometry (10.5): tiles, block shifts, `max_blocks` per chip (512, 4096, H5 2048), shift_min. (`MaliUtgardTiling`.) The
  document's step-3 loop never ends for a 4096 x 4096 frame (block_h stays 256) or when the side it halves is already one block; the unit
  halves the other side there, which is the document's result wherever its loop ends (tested against a literal transcription over every
  frame size and five max_blocks values).
- [x] D2 PLB, pointer array and tile heap buffers with their alignments (9.5, 10.5); rotating sets. (`MaliUtgardPlbSets` over
  `IMaliUtgardMemory`, which `MaliUtgardDevice` implements: one buffer per set holding the PLB (4 KiB aligned) and the pointer array right
  after it (page aligned, so 64-byte aligned), written and cleaned at creation; a 16 MiB growable or 1 MiB fixed heap; 1-4 sets in turn;
  allocation failure at every point leaves nothing behind.)
- [x] D3 PLBU command writer (10.4): every command, the job head, per-draw sequence, viewport and scissor packing, PRIMITIVE_SETUP, and
  a decoder/validator with truncation and bit-flip tests. (`MaliUtgardCommands`.) The validator checks: every command listed, END last
  (or CONTINUE), the job head present and consistent (block stride against tiles and shifts, pointer array large enough and at most
  max_blocks, 64-byte aligned), all four viewport sides before the first draw (GX525 559615), RSW 64-byte aligned, scissor fields,
  draw modes and counts, semaphore pairs, INDICES/INDEXED_DEST before DRAW_ELEMENTS, finite floats, the draw limit; limadriver's
  store-state, 0xD0000000 and heap commands are accepted and counted. Viewport and scissor arithmetic in software float (no FP registers
  in the AArch64 kernel).
- [x] D4 VS command writer (10.3) and decoder, with a validator (shader, info, counts and descriptors before DRAW and consistent with each
  other, 16-byte alignment, semaphore pairs, vertex count, CONTINUE last).
- [x] D5 PP tile streams (10.7): Hilbert order, round-robin, stream offsets, the end entry; damage rectangles (only their tiles, still in
  Hilbert order); a stream decoder (`read_tile_stream`) with truncation and bit-flip tests.
- [x] D6 DLBU job words (5.7) from the geometry (`dlbu_job_for`, the `DlbuJob` the device already programs).

### E. Rendering state
- [x] E1 Attribute and varying descriptors, GP output buffer layout (11.1). (`MaliUtgardDescriptors`.) Descriptor order: gl_Position 0,
  the varyings, gl_PointSize last (the document fixes only index 0; see gaps).
- [x] E2 GP uniform buffer layout with the viewport vec4s (11.2), limit 304 vec4.
- [x] E3 Render state word (11.5, Descriptors.md "Render State"), uniform count code, Mesa's defaults: blending (MIN/MAX get ONE/ZERO,
  SRC_ALPHA_SATURATE alpha is ONE, logic op), depth (bit 0 = test and write, ALWAYS without the test, clip-off bits, shader depth,
  polygon offset clamped), stencil (one-sided copies the front), alpha test, MSAA, draw mode, colour registers, 12 varying types across
  words 10/11/15, uniforms, textures, early Z and pixel kill rules.
- [x] E4 Texture descriptor (11.6, Descriptors.md), LOD bias rule, GL_CLAMP quirk, 11 mip addresses, stride, cube, anisotropy, border.
- [x] E5 PP frame words (11.7), write-back units (11.9), render-target formats and tile-buffer layouts (11.8).
- [x] E6 Surface layouts (9.6): 16x16 u-interleaved tiling (index formula, tile/untile copies), Mesa's miptree layout (levels, layers,
  depth, 4x MSAA copies), Mesa's import check (16). (`MaliUtgardSurface`.)
- [x] E7 Static PP buffer, clear and reload programs and reload draws (11.10): colour, depth/stencil (Z24S8_RLD, Z16 without the
  depth-and-stencil bit), MSAA sample masks; the reload list passes the PLBU validator.
- The descriptor layouts are generated from MaliUtgard.Descriptors.md by `generate_descriptors.py` (`MaliUtgardDescriptorFields.hpp`:
  every enumeration and every structure field with its bit, width and modifier) and packed with `put_field`, which handles fields that
  cross word boundaries and every modifier, and fails without changing anything.

### F. Shaders
- [x] F1 GP instruction encoder/decoder (11.3, ShaderIsa.md GP layout and enumerations). (`MaliUtgardGpIsa`; the 39 fields and the enumerations
  generated by `generate_shader_isa.py` into `MaliUtgardGpIsaFields.hpp`.) `GpInstruction` with encode/decode (exact inverses), the empty
  instruction and the branch target of 11.3, and `check_gp_program`, which enforces what the code shows: unknown sources (8-11), opcodes and
  unknown_1 values; pipeline sources (one or two back, source 22 outside the ident positions) not reaching before the program or a block (blocks
  start at 0, at branch targets and after branches); a previous complex result where source 22 takes it; no store of an idle unit or of the
  complex1 result; temporary stores with unknown_1 12, address 0 and complex op 12 (or 10); branch targets inside the program with unknown_1 13; a
  memory load at least four instructions after the complex op 13-15 (or 10) that set its address register in the same block; no register store in
  the last two instructions of a block. Tested against bit positions typed in from the document, round trips, every rule, every truncation and
  every bit flip.
- [x] F2 PP instruction encoder/decoder (11.4, ShaderIsa.md PP fields). (`MaliUtgardPpIsa`; the field order and sizes, the control word, all 15
  forms of the 12 fields and every PP enumeration generated by `generate_shader_isa.py` into `MaliUtgardPpIsaFields.hpp`, with the discard words.)
  `PpInstruction` keeps each present slot's bits, so the forms of one slot (VaryingImm/VaryingReg, TempWrite/FbRead, CombineScalar/CombineVector,
  Branch/Discard) are views of the same bits; `encode()` computes `count` and `fields` and packs the fields bit-contiguously (padding zero);
  `decode()` refuses a short buffer, a count that does not match the fields and set padding bits, and is the exact inverse. Helpers: the signed
  27-bit branch target, discard, the two float16 constants, which form a slot holds, `link_pp_program` (next_count/prefetch from the next
  instruction, stop on the last only, branch targets in words and the target's length) and `encode_pp_program`. `check_pp_program` enforces: control
  word bits 31:26 zero; count and padding; next_count/prefetch links; stop on the last instruction only; sync on texture loads and dFdx/dFdy;
  sampler unknown_2 = 0x39001 (GX525 erratum 650468); the fixed fields Mesa writes (varying, sampler, uniform, temp_write, branch unknowns,
  temp_write dest 3, fb_read unknown_1 ending in binary 10); every opcode set (multipliers 0-17 and 31, vec4 adder 0-17, 20, 21, 23, 31, scalar
  adder without sum3/sum4, combiner 0-9 outside the vector form), sampler types, uniform sources and alignments; the varying source codes (1, 5, 14,
  15 refused); a read of register 12/13 (or scalar 48-55) without that constant in the instruction; mul_in without the multiplier, a select without
  the scalar multiplier (its condition), an unwritten scalar product that feeds nothing; branch targets on an instruction start inside the program
  with the target's length. Tested against bit positions typed in from the document, three instructions encoded by hand (a field across a word
  boundary, the constants, the discard), 3000 random instructions and 20000 random word sets, every decode error, every rule, every truncation and
  every single-bit flip of a seven-instruction program that uses every slot.
- [x] F3 GP compiler from TGSI with the scheduling rules (`IShaderBackend`). (`MaliUtgardGpCompiler`: `compile_gp_tgsi`; the backend's Vertex stage.)
  TGSI to a graph of scalar operations (IF / ELSE / ENDIF flattened into selects on a 1.0/0.0 skip condition, nested, NaN taken as true), list-
  scheduled instruction by instruction, longest latency chain first, under 11.3: one-back (16-20) and two-back (23-27) sources, every result with a
  reader also stored to a register component (16 vec4 = 64 components, free once the last reader is placed, reusable by that reader's own result)
  and read back from three instructions later through register load 0, load 1 or the previous instruction's load 0 (28-31; a free load 0 of the
  previous instruction is taken for it); one memory-load row and at most two attributes per operation (moves for the rest); the shared acc_op and
  mul_op; the store0 x/y and store1 z/w lanes; the mov encodings of 11.3 (add with -ident, mul by ident, pass); the transcendental sequence for exp2
  (after preexp2), log2 (then postlog2), rsqrt and rcp over N, N+1, N+3; select (mul0_src1 condition, mul1_src0 true, mul0_src0 false); clamp
  through the pass unit with the literal row (0, 1); no register store in the last two instructions. Every float op of the parsed form: MOV ABS NEG
  ADD SUB MUL MAD MAX MIN, the six SET comparisons (SEQ = min(ge, ge), SNE = max(lt, lt)), FLR CEIL (-floor(-x)) FRC TRUNC ROUND SSG, RCP RSQ SQRT
  (rcp(rsqrt), so sqrt(0) = 0) EX2 LG2 POW DIV, SIN/COS (range reduction to [-0.5, 0.5) turns and a degree-17 odd polynomial: the GP has no
  sin/cos), DP2-4 XPD CMP LRP, saturation, source negate/abs/swizzle, masks. Uniforms (11.2): CONST rows, viewport scale and translate, the
  literals (`ShaderBinary::uniforms`, Kind::Literal, 0 and 1 first). Outputs in the descriptor order of E1: POSITION as varying 0 with the viewport
  transform (x/w x scale + translate, ..., 1/w), GENERIC/COLOR/FOG at 1..n in declaration order (all four components, fp32), PSIZE last; the
  output links carry the descriptor index, inputs their attribute stream. Target words (`gp_target`): instruction count, prefetch (10.3),
  attribute count, varying count, point size, uniform layout (application, viewport, literal and total rows), registers. Every program passes
  `check_gp_program`. Refused: integer and mask ops, texture loads, KILL, INSTANCEID/VERTEXID inputs, other output semantics, no or two POSITION,
  two PSIZE, more than 12 varyings, two ELSE (Parse); TooLarge past 64 live scalar values, 512 instructions or `max_code_bytes`. Tested on a GP
  model (`tests/FakeMaliUtgardGpShader.hpp`, written from 11.3, which fails on any read of a store not yet visible, an idle unit's result, a
  pipeline source before the program, a wrong transcendental step or a stored complex1 result; its own checks are tested on hand-written
  programs) against a TGSI interpreter: every op, modifier and mask, three CONST rows / attributes / literal rows in one instruction, nested
  control flow, the transform shader (18 instructions), twelve varyings, 400 random programs, the limits, every refusal, both stages of the
  backend and memory failure at every allocation.
- [x] F4 PP compiler from TGSI (`IShaderBackend`). (`MaliUtgardPpCompiler`: `compile_pp_tgsi`, `MaliUtgardShaderBackend`, which sends
  vertex programs to F3.) Every float TGSI op of the parsed form: MOV ABS NEG ADD SUB MUL MAD MAX MIN, the six SET comparisons (1.0/0.0), FRC FLR CEIL TRUNC ROUND
  SSG, RCP RSQ SQRT EX2 LG2 SIN COS (the combiner, replicated), POW DIV LRP DP2 DP3 DP4 (sum3/sum4 on the product) XPD (w = 1) CMP (per component:
  the select's condition is the scalar product), TEX TXB TXL (2D, 3D, 1D as 2D, cube; the coordinates through the varying field's register form into
  the coordinate register, the result used in the same instruction), KILL, KILL_IF (minimum of the four, branch over a discard), IF/ELSE/ENDIF
  nested (branch on x == 0); saturation as the clamp output modifier, source negate/abs/swizzle, write masks; immediates as float16 instruction
  constants (round to nearest even, `float32_to_float16`), CONST rows as float16 uniform loads; at most two constants and one uniform row per
  instruction (the rest moved into a register first). Inputs: GENERIC/COLOR/FOG varyings at compact vec4 locations in declaration order
  (`ShaderLink::location`), POSITION as gl_FragCoord with w turned into 1/w, FACE as +1/-1. Outputs: COLOR[0], COLOR[1], POSITION.z (moved into
  the depth register's x by the last instruction). Virtual registers by live range onto $0-$5 (linear scan in program order: TGSI here has no
  loops). Every program passes `check_pp_program` before it is returned. Target words (`pp_target`): first instruction length, colour, colour 1 and
  depth registers, varying count, instruction count, stack slots (F4b). Refused with Unsupported and a message: integer and mask ops, flat inputs,
  array textures, other semantics, more than one colour target; TooLarge past 64 spill slots or `max_code_bytes`. Tested by running the compiled code
  on a PP model (`tests/FakeMaliUtgardPpShader.hpp`, written from 11.4) against host arithmetic for every op, modifier, mask, constant/uniform mix,
  control-flow shape, texture type, input and output, plus the metadata, every refusal, the float16 conversion of all 65536 values and memory
  failure at every allocation.
- [x] F4b Register spilling for the fragment compiler: values past six live registers to the fragment stack (temp_write stores, uniform-field
  loads with source 3, negative indices from the stack pointer, 11.4), with the stack size in a target word for the PP frame's STACK registers
  (10.6). When the linear scan finds no register, the spillable virtual register live there with the longest range (not the outputs of the stop
  instruction, not a range a spill made) is spilled everywhere: slot k (index -k, 16 bits), a load before every instruction naming it (uniform
  field source 3, alignment 2, then a vec4 move out of register 15) except the first, a store after every one writing it (temp_write dest 3,
  alignment 2, source = register x 4, offset_reg = index >> 2, offset_en 0), each in its own instruction; labels move to the loads in front of
  their target, so both sides of an IF see the slot; then the scan runs again. `pp_target::kStackSlots` gives the slot count (frame word 13 =
  slots << 16 | slots; PP i's stack at base + i x slots x 0x400, `pp_stack_address`), at most 64. Tested on the PP model, which now has the stack
  (a load of a slot never stored, or outside -1..-slots, fails): seven live values, twelve live across IF / ELSE on both paths, the encodings of
  every spill instruction, more than 64 slots refused, memory failure at every allocation of the spill path.

### G. Upper interface and registration
- [x] G1 `graphics::IGraphicsDevice` (`MaliUtgardGraphicsDevice`): buffers and images in the device's own address space (`create_buffer`;
  attachments linear, sampled-only images 16x16 u-interleaved, 9.6), shader modules through `MaliUtgardShaderBackend` (GP compiler for vertex, PP
  compiler for fragment programs), pipelines (attribute streams, varying linking into vec4 fp32 slots at 16-byte steps, the GP uniform buffer of
  11.2 with the literal rows, the RSW of 11.5 from the PP target words), command buffers turned into parts of one GP job (VS list 10.3, PLBU list
  10.4 with the job head, the reload draws of 11.10 and fill draws for a plane cleared while the other is kept) and one PP job (frame 11.7, WB
  11.9, per-PP tile streams 10.7 on Mali-400, DLBU 5.7 or per-PP streams through BCAST on Mali-450 (`GdLimits::dlbu`), the fragment stack from
  `pp_target::kStackSlots`), `submit_gp` then `submit_pp` with `after_gp`, waited on their fences. A part ends when its lists, data region or
  draw count are full and the next part reloads. Feature bits: blend state with the constant, lines, address modes, multisample (4x). Section 18
  items 4-7 run end to end in `MaliUtgardGraphicsDeviceTest`: the PP clear job on every Mali-400 PP, through BCAST with tile streams and through
  the DLBU on Mali-450, the first triangle against a reference rasterization (both colour formats, culling, interpolation), textures (linear and
  tiled, nearest and linear, address modes), blending, depth/stencil write-back and reload, and 4x MSAA: per-sample coverage, depth and
  stencil, the four write-back copies (MRT bits 0xF, MRT pitch), the per-sample reload when a pass is split (colour and depth/stencil), alpha to
  coverage, and `resolve_image` (Average of a colour image) as a PP job whose program averages the four copies (`write_resolve_draw`), into
  linear and tiled images, on Mali-400 and Mali-450. Also push constants in both stages, indexed draws, points and lines, and every failure
  path (`GdFailure`). The two section 16 rows of the draw path are done (audit table).
- [x] G2 `MaliUtgardRegistration.cpp`: every compatible of 1.2 (generic, vendor driver, SoC), the factory (needs an allocator, a clock and a
  platform device), an instance whose `start()` maps the node's region through `driver_register_space`, reads `operating-points`, starts the
  device and fails cleanly at each step with the step in `status()` ("did not start: clock core (failed)", "not supported: Mali-200 is not
  supported", "the register region could not be mapped", "did not start: out of memory"); `suspend()`/`resume()`/`stop()` through the device.

### H. Power
- [x] H1 Suspend/resume (15.1): units down in reverse, PMU last, then supply, resets, clocks; resume runs section 7 again.
  Suspend waits for the queues to drain (each job ends or times out), then powers down; jobs are refused until a resume succeeds.
  Every MMU is hard reset on power-down (paging off, so none points at a freed directory and a GPU without a PMU meets the next bring-up
  as after power-on).
- [x] H2 Runtime PM: power down 200 ms after idle, never with jobs in flight. The next job powers up again (section 7) and fails with
  `PowerFailed` if that fails; `autosuspend_us` 0 keeps the GPU on.
- [x] H3 Frequency scaling (15.2, 15.4): (`MaliUtgardFrequency`.) The node's `operating-points` (kHz, microvolt pairs; sorted, duplicates, zero
  and more than 16 points refused); the on-demand governor (up threshold 30 %, down differential 5 %, every 50 ms) on the busy time of either pipe,
  counted from job start to job end; steps through `IResourceControl::set_operating_point`, or where the platform answers Unsupported through the
  `mali` supply and the `core` clock (voltage first going up, clock first going down, the voltage put back when the clock refuses; a supply that
  refuses caps the GPU at its present point; no `mali` supply: the clock alone); the start moves to the found clock's point (rounded up) or, when
  the rate is unknown, to the highest; a cap for a cooling device (`set_frequency_cap`, 15.4). No samples while powered down.
  `operating-points-v2` cannot be read (R3).

### I. Performance counters
- [x] I1 GP, PP and L2 counters (5.1, 5.2, 5.4, 18 item 11): (`MaliUtgardPerfCounters`, `MaliUtgardDevice::set_counters`.) Events checked
  against MaliUtgard.Counters.md (L2 port events at the master port, all slave ports or one of five; hit/miss/invalidate only at slave ports). GP
  and PP: SRC then ENABLE before each job (after the soft reset), read and switched off when the job ends (also after an error or a timeout, before
  the recovery), the counts of the last 16 jobs per pipe kept (`job_counters`, the PP sum and each PP's). L2: programmed at once and after every
  power-up, read with VAL = 0 restarts into 64-bit totals, also just before each power-down. No counter limit is ever enabled, so the two-write
  turn-off of GX525 548681 (limit enable first) never applies; the enable alone is cleared.

### J. Quirks (16) and things the document lists as not applicable
- [x] J1 Every row of section 16 applied where the driver owns it, with a test (table "Section 16 audit" below). Two rows belong to the draw path
  of G1 and are listed there; four concern Mali-200 only, which the unit refuses.
- [x] J2 Display (12) and video/other engines (13): not applicable (render-only GPU); firmware (8): none.
- [x] J3 Kernel-to-user interface (17): decided and recorded below ("Kernel-to-user interface"); the `lima` ioctls for Linux processes are an
  integration request (R4).

## Parts

| Section of the document | File | Host test | State |
|-------------------------|------|-----------|-------|
| 5, Registers.md (register constants) | `MaliUtgardRegisters.hpp` (generated by `generate_registers.py`) | `MaliUtgardLayoutTest` | complete |
| Counters.md | `MaliUtgardCounters.hpp` (generated) | `MaliUtgardLayoutTest`, `MaliUtgardCountersTest` | complete (programming: I1) |
| 1, 4.1, 5.5, 5.6, 7.2 (models, layout, identification, discovery) | `MaliUtgardLayout.hpp/.cpp` | `MaliUtgardLayoutTest` | complete against the model |
| 5.5, 7.3 (PMU) | `MaliUtgardPmu.hpp/.cpp` | `MaliUtgardUnitsTest` | complete against the model |
| 5.4, 7.4 (L2 cache) | `MaliUtgardL2Cache.hpp/.cpp` | `MaliUtgardUnitsTest` | complete against the model |
| 5.3, 7.6, 9.3, 14 (MMU) | `MaliUtgardMmu.hpp/.cpp` | `MaliUtgardUnitsTest` | complete against the model |
| 9.1-9.4, 15.3 flush directory (address spaces) | `MaliUtgardAddressSpace.hpp/.cpp` | `MaliUtgardUnitsTest` | complete against the model |
| 5.1, 7.5, 10.2, 10.5 (GP) | `MaliUtgardGp.hpp/.cpp` | `MaliUtgardProcessorTest` | complete against the model |
| 5.2, 7.5, 10.6, 14 (PP) | `MaliUtgardPp.hpp/.cpp` | `MaliUtgardProcessorTest` | complete against the model |
| 5.6, 5.7, 7.7 (BCAST, DLBU) | `MaliUtgardBroadcast.hpp/.cpp` | `MaliUtgardProcessorTest` | complete against the model |
| 4.3, 7.1, 15.1 (clocks, resets, supply, power domain) | `MaliUtgardResources.hpp/.cpp` | `MaliUtgardDeviceTest` | complete against `FakeResourceControl` |
| 9.1, 9.3, 10.5 (buffers, growable heap) | `MaliUtgardMemory.hpp/.cpp` | `MaliUtgardDeviceTest` | complete against the model |
| 7, 10.1, 10.8, 14, 15.1, 15.3 (device: queues, fences, interrupts, recovery, power) | `MaliUtgardDevice.hpp/.cpp` | `MaliUtgardDeviceTest`, `MaliUtgardDeviceThreadTest` | complete against the model |
| Board (device node, resources, lines, GPU model wired together) | `tests/FakeMaliUtgardBoard.hpp` | (device tests) | |
| Device model | `tests/FakeMaliUtgardGpu.hpp` | (used by every test) | unit bases and PMU domains typed in from 4.1 and 5.5, not taken from the driver |
| 5.7, 9.5, 10.5, 10.7 (geometry, PLB, pointer array, tile streams, DLBU words) | `MaliUtgardTiling.hpp/.cpp` | `MaliUtgardCommandsTest` | complete |
| 9.5, 10.5 (rotating PLB / heap sets) | `MaliUtgardPlbSets.hpp/.cpp` | `MaliUtgardCommandsTest` | complete |
| 10.3, 10.4 (VS and PLBU lists: writers, decoders, validators) | `MaliUtgardCommands.hpp/.cpp` | `MaliUtgardCommandsTest` | complete |
| Descriptors.md (field and enumeration tables) | `MaliUtgardDescriptorFields.hpp` (generated by `generate_descriptors.py`) | `MaliUtgardDescriptorsTest` | complete |
| 11.1, 11.2, 11.5-11.10 (descriptors, uniforms, RSW, textures, PP frame, WB, formats, static buffer, reload) | `MaliUtgardDescriptors.hpp/.cpp` | `MaliUtgardDescriptorsTest` | complete |
| 9.6, 16 (surface layouts, miptree, import check) | `MaliUtgardSurface.hpp/.cpp` | `MaliUtgardDescriptorsTest` | complete |
| 5.1, 5.2, 5.4, Counters.md (counter programming) | `MaliUtgardPerfCounters.hpp/.cpp`, `MaliUtgardDevice` | `MaliUtgardCountersTest` | complete against the model |
| 15.2, 15.4 (OPP table, governor, steps, cap) | `MaliUtgardFrequency.hpp/.cpp`, `MaliUtgardDevice` | `MaliUtgardFrequencyTest` | complete against `FakeResourceControl`; `operating-points-v2` not readable (R3) |
| 11.3, ShaderIsa.md GP (instruction, program validator) | `MaliUtgardGpIsa.hpp/.cpp`, `MaliUtgardGpIsaFields.hpp` (generated by `generate_shader_isa.py`) | `MaliUtgardGpIsaTest` | complete |
| Registration (1.2, 3.14 of the contract) | `MaliUtgardRegistration.hpp/.cpp` | `MaliUtgardRegistrationTest` | complete against the board model through `DriverHost` |
| 11.4, ShaderIsa.md PP (instruction, program validator, linking) | `MaliUtgardPpIsa.hpp/.cpp`, `MaliUtgardPpIsaFields.hpp` (generated by `generate_shader_isa.py`) | `MaliUtgardPpIsaTest` | complete |
| 11.4 (TGSI fragment compiler with spilling, `IShaderBackend` for both stages) | `MaliUtgardPpCompiler.hpp/.cpp` | `MaliUtgardPpCompilerTest` | complete against the PP model |
| PP shader model | `tests/FakeMaliUtgardPpShader.hpp` | (compiler test) | written from 11.4 and the Mesa facts under "Open gaps" |
| 11.1-11.3 (TGSI vertex compiler) | `MaliUtgardGpCompiler.hpp/.cpp` | `MaliUtgardGpCompilerTest` | complete against the GP model |
| GP shader model | `tests/FakeMaliUtgardGpShader.hpp` | (GP compiler test) | written from 11.3; its readings under "Open gaps" |
| 4.3 of the contract, 10, 11, 18 items 4-7 (`graphics::IGraphicsDevice`) | `MaliUtgardGraphicsDevice.hpp/.cpp` (with `write_resolve_draw` in `MaliUtgardDescriptors`) | `MaliUtgardGraphicsDeviceTest`, `MaliUtgardDescriptorsTest` | complete against the job model; AArch64 kernel needs R5 |
| GP/PP job model (VS and PLBU lists, binning, tiles, RSW, textures, 4x tile buffer, WB) | `tests/FakeMaliUtgardRenderer.hpp` | (graphics device test) | written from 9.2, 9.6, 10.3-10.7, 11.1-11.10, 16; its own decisions are listed in its header and under "Open gaps" |

## Never run on hardware

No Utgard board is available and QEMU emulates none, so every register sequence has only met `tests/FakeMaliUtgardGpu.hpp`, a model
written from the hardware document. The model validates the driver against the document, not against hardware.

How the kernel reaches the unit: on AArch64, `arch::driver_units_bringup` runs `DriverHost::start_platform_devices` over the `FdtPlatformBus`;
the GPU node matches `mali-utgard` by its compatible, and the boot log shows one line with the instance's `status()`, e.g. `running: Mali-400 MP2
r1p1, interrupts, core clock 200-400 MHz`, or the step that failed. No other architecture's image has the unit. The instance offers the vertex
and fragment compilers through `shader_backend()` while it runs, and `graphics_device()` in host builds (on AArch64 after R5).

## Open gaps

| Gap | Cause |
|-----|-------|
| Mali-200 | No public source gives its unit offsets, MMU or L2 (MaliUtgard.md 19); it has no soft reset. `products_match()` rejects a Mali-200 GP/PP `VERSION` (0x0A07/0xC807); the device start (C5) is to refuse it with "Mali-200 is not supported". |
| Single `combined` interrupt line | Nothing tells whether a PMU exists when only one line is listed (no ID register, 7.2); the unit takes the PMU as absent and leaves the power state as the firmware set it. |
| L2 cache 2 on Mali-450 | Taken to exist exactly when a PP4-PP7 is found (4.1: it serves those PPs); a PP4-PP7 whose cache lies outside the region is not used. |
| `ZAP_ONE_LINE` | The operand the hardware expects is unknown (19, "Needs a hardware test"); the unit always uses ZAP_CACHE. |
| Reads through the broadcast regions | How they combine the units' values is unknown (6, 19); the unit reads every PP's and every MMU's own registers. |
| `PAGE_FAULT_DONE` semantics | Replay or drop is unknown (19); the unit uses it only in the vendor's recovery, after which the core is hard reset anyway. |
| PP watchdog (`HANG`), GP `HANG` source | Register offset unknown (19); HANG stays masked, the unit's job timeout detects hangs. |
| Write-bound registers, counter limit-enable bit | Layouts unknown (19); not programmed. |
| PP heat map | Record format unknown (5.2, 19); not offered. |
| Mali-450 DMA unit (0x12000) | Only its address is known (4.1); not touched. |
| Mali-470 GP product ID | Unknown (19); a Mali-470 is identified by its compatible and its PP ID 0xCF08. |
| Several unnamed reset lines | `IResourceControl` addresses a reset by name, so two `resets` entries without `reset-names` are one line to it; the unit switches the first one and `resets_truncated()` says so (R2). Up to four named lines are switched in order. |
| More than eight interrupt lines | `PlatformDevice` holds eight interrupts (`kMaxInterrupts`); a Mali-450 MP4 lists twelve (gp, gpmmu, pp, pmu, pp0-3, ppmmu0-3), an MP6/MP8 more. The lines past the eighth are not seen, so their PPs are taken as absent (7.2) and the GPU runs with fewer PPs (R1). The tests use at most eight. |
| `operating-points-v2` | The table is its own node whose entries are child nodes without `compatible`; `IPlatformBus` describes only nodes with one, so the unit cannot read them (R3). Such a node keeps the clock the firmware set; `status()` says "operating-points-v2 not readable". Only the legacy `operating-points` property is read. |
| On-demand governor details | 15.2 gives the thresholds and the interval only. Below the band the unit picks the lowest point at or above f x load / 27.5 % (the middle of the band), above 30 % the highest point, in the band it stays: the usual on-demand rule, not checked against a Linux trace. |
| Counter values per job | Whether the GP/PP counters restart at the job start or at the enable is not documented; the unit programs them before each start and reads them after the job, as the vendor driver does. The model restarts them at the start. Soft and hard resets are assumed to leave the counter registers alone. |
| L2 counter read-and-restart | Counts between the VAL read and the VAL = 0 write are lost (a few cycles per read). |
| Counter limits | The limit-enable bit's position is unknown (19); limits are never programmed and `PERF_CNT_n_LIMIT` interrupts cannot occur from the driver's setup. |
| 4x sample positions | The document gives none; the job model uses Direct3D's standard 4x pattern and the tests compare against it. `DeviceInfo::d3d_sample_order` stays false. On hardware, check edge pixels of a resolved triangle. |
| Multisample off on a 4x pass | 11.5 has only the multisample field (0xD whenever the frame has samples, Mesa); no mode gives a triangle all-or-nothing coverage by the pixel centre on a 4x frame, so the device refuses triangles of a pipeline without `multisample` on a 4x pass (`GdFailure::Unsupported`). Points and lines are drawn with 0xD; the model covers all their samples by the centre, which hardware may not do. |
| Alpha to coverage pattern | Which samples a partial alpha keeps is the hardware's; the model keeps the first round(alpha x 4) covered samples. |
| Resolve by write-back downsampling | The WB "Target AA Format" encoding is unknown (11.9, 19); `resolve_image` averages the four per-sample copies with a fragment program instead (float16 arithmetic on the PP: within one unorm8 step). Depth resolve and the other resolve modes are not offered. |
| MSAA field 0 on a 4x tile buffer | Not documented; the device never draws a triangle that way (above). The fill, reload and guard draws of a 4x pass carry 0xD. |
| GP program validator | Rules that need the program's meaning (whether a value is read before a register store has become visible three instructions later, temporaries four later) are the compiler's (F3): the validator checks what the encoding alone shows. Blocks are taken to start at branch targets and after branches; that pipeline values do not cross block starts is the unit's reading of Mesa's per-block scheduling (11.3). |
| Error dump (17) | Not offered: `failure()`, `last_fault()` and `job_counters()` give what the dump's frame-register chunks would. The binary `LIMA` dump format belongs to the Linux interface (R4). |
| Mali-470 `max_blocks` | No source gives it (the vendor driver takes the PLB from user space); the unit uses the Mali-450 value 4096, as Mali-470 uses the Mali-450 layout (1.1). |
| VS semaphore sequence | 10.3's "[SEMAPHORE_BEGIN_1, SEMAPHORE_BEGIN_2 for non-indexed draws only]" is read as: both begins only for non-indexed draws, an indexed draw ends with SEMAPHORE_END 0x18000 and opens none. The VS validator enforces that reading. |
| gl_PointSize descriptor index | 11.1 fixes gl_Position at index 0 only; the unit puts gl_PointSize after the other varyings, and the GP compiler (F3) stores it there (its x). |
| GP transcendental sequence | 11.3 gives the steps; three readings are the unit's: in instruction N both multipliers run complex2 of x (mul_op is shared, and N+1's "previous mul1 result" is then complex2(x) too); "the complex1 result takes two cycles" is read as readable only through the two-back mul0 source (26) at N+3, not at N+2; and exp2's preexp2 result is the x of every step. The GP model enforces exactly this reading, so hardware that differs would not be caught by the tests. |
| GP floor/sign src1, select negation | The one-operand accumulator ops get src1 = 21 (unused); the document gives no second operand. Select's negate bits are never set and its sources are never negated (a move negates first). |
| GP select condition | 11.3 does not say which values count as true; the compiler gives select only 1.0/0.0 conditions, and the model refuses anything else. |
| GP varying stores per component | A varying component is stored by the instruction that computes it, so the components of one varying may be stored by different instructions (store_src 7 in the others). 11.3 does not say that a varying store writes only the selected components; the unit takes it that it does. |
| GP temporaries | Not used: their encodings come only from the limadriver wiki and Mesa does not emit them (11.3). A vertex program with more than 64 live scalar values is refused with TooLarge instead of spilled. |
| GP system values | INSTANCEID and VERTEXID inputs are refused: no source of 11.3 gives the GP such a value. |
| GP sin/cos and the complex unit's precision | The GP has no sin/cos; the compiler evaluates a degree-17 odd polynomial after range reduction (truncation error below 3e-8 on [-pi, pi] before float rounding; the test allows 2e-4). How exact exp2/log2/rsqrt/rcp are on hardware is not documented; the model computes them exactly. |
| PP spill encodings | 11.4 says only that temp_write "stores a register to the temporary area" at negative indices from the stack pointer and that the uniform field with source 3 reads it. The rest is from Mesa (mesa-amber `ppir_codegen_encode_store_temp`, `ppir_regalloc`, `lima_job.c`): source = the register's scalar index (register x 4), alignment 2 for a vec4, index = -slot unshifted, offset_reg = index >> 2 with offset_en 0, slot k at index -k, frame word 13 = size << 16 \| size, 0x400 bytes per slot and PP. Whether a temp_write in the instruction that produces the value stores the new value is not known, so loads and stores are instructions of their own. Whether the stack keeps fp32 or fp16 is not documented; the model keeps fp32. |
| fp16 clear colour words 8-9 | 11.7 gives words 6-7 for an fp16 tile buffer and nothing for 8-9; the unit repeats 6-7 there, as the 8-bit case repeats its word. |
| WB MRT bits without MSAA | 11.9 gives 0xF for 4x and nothing for one sample; the unit writes 0 (the reset value). |
| LOD / offset rounding | `ulod`/`slod` and the polygon offset scale are rounded to nearest even; Descriptors.md says "value x 16, clamped" without the rounding. |
| Tiled ETC1 alignment | 9.6 tiles ETC1 in 16 x 16 blocks while the miptree aligns to 16 pixels; a tiled compressed level is aligned to 16 blocks (64 pixels) so its tiles are whole. Linear ETC1 follows 9.6 step 3 exactly. |
| PP pipeline registers | 11.4 says the texture result "appears in register 14 in a later instruction after a sync"; Mesa (which runs on hardware) uses ^texture, ^uniform, ^vmul, ^fmul and the coordinate register only inside the instruction that produces them (`node_to_instr.c`, `lower.c`). The compiler follows Mesa; the PP model makes pipeline values exist only inside their instruction, so a program relying on the other reading fails there. |
| Select condition | 11.4 says "multiplier result ? arg0 : arg1" without saying which multiplier; Mesa's `ppir_lower_select` puts the condition in the scalar multiplier (^fmul) for both adders ("Utgard PP has only 1 component condition"). The validator, the compiler (CMP per component) and the model follow Mesa. |
| Combiner sin/cos argument | ShaderIsa.md says "table based, scaled argument" without the scale; Mesa's fragment compiler passes nir `fsin`/`fcos` to the combiner unscaled (`fs_nir_options` has no `lower_sincos`), so the compiler gives it radians. |
| gl_FragCoord.w, gl_FrontFacing | Not in the document: Mesa runs `nir_lower_fragcoord_wtrans` (the PP's w is the clip w, so the shader takes 1/w) and treats booleans as 1.0/0.0 (`nir_lower_bool_to_float`); the compiler turns w into 1/w and FACE into 2f - 1. |
| Depth output register | RSW word 3 names the register holding the depth (11.5) but not the component; Mesa writes the scalar output into a whole register with nothing to place it elsewhere, which the unit reads as component x. The compiler moves POSITION.z there. |
| PP registers $6-$11, fp16/fp32 | 19 leaves them open; the compiler allocates $0-$5 only, as Mesa does. |
| fb_read unknown_1 | ShaderIsa.md: "a value ending in binary 10 (middle bits 0)"; the validator checks only the two low bits (the other bits are not described). |
| dFdx/dFdy operands | The document gives the opcodes only; Mesa's `ppir_lower_ddxy` passes the operand twice (arg1 negated for dFdx, arg0 for dFdy). TGSI's parsed form has no DDX/DDY, so the compiler never emits them; the validator only requires `sync`. |
| ROUND ties | TGSI ROUND is lowered to floor(x + 0.5), so halves round up (GLSL leaves the direction to the implementation). |
| Model assumptions | `tests/FakeMaliUtgardGpu.hpp` lists them at its top; `tests/FakeMaliUtgardPpShader.hpp` its own (units in field order, every unit reading the registers as before the instruction, float32 arithmetic). The absent-MMU `DTE_ADDR` probe of 7.2 is allowed by the model (it writes and reads back 0). |

## Section 16 audit

| Row of section 16 | Where | Test |
|-------------------|-------|------|
| Flush every L2 cache before each job | `MaliUtgardDevice::start_gp/start_pp` | `MaliUtgardDeviceTest` (`test_gp_jobs`, Mali-450 two groups) |
| PMU `SW_DELAY` 0xFFFF | `MaliUtgardPmu::initialize` | `MaliUtgardUnitsTest` |
| Mali-400 PMU power-down without completion | `MaliUtgardPmu::power_down` | `MaliUtgardUnitsTest` |
| `max_blocks` 512 / 4096 / H5 2048 | `max_plb_blocks`, `MaliUtgardTiling` | `MaliUtgardLayoutTest`, `MaliUtgardCommandsTest` |
| PLB block dimensions at most 255 | `MaliUtgardTiling` | `MaliUtgardCommandsTest` (`test_geometry`) |
| Wide lines widen the viewport | `plbu_viewport` | `MaliUtgardCommandsTest` (`test_plbu_writer`) |
| MMU hard reset once after 0xCAFEBABE, end by `DTE_ADDR` 0 | `MaliUtgardMmu::hard_reset` | `MaliUtgardUnitsTest` |
| GP/PP hard reset end by the scratch register | `MaliUtgardGp/Pp::hard_reset` | `MaliUtgardProcessorTest` |
| PP soft reset: RENDERING_ACTIVE clear and RAWSTAT exactly RESET_COMPLETED | `MaliUtgardPp::wait_soft_reset` | `MaliUtgardProcessorTest` |
| Origin Y (Mesa's 2 x height) | `pp_frame` | `MaliUtgardDescriptorsTest` |
| GL_CLAMP / mirror clamp with nearest | `texture_descriptor` | `MaliUtgardDescriptorsTest` |
| Nearest minification LOD bias (+0.5, or -1/16) | `texture_descriptor` | `MaliUtgardDescriptorsTest` |
| Hard reset abandoned when the bus does not stop in 100 us | `MaliUtgardGp/Pp::hard_reset` | `MaliUtgardProcessorTest` |
| Mali-450 BCAST values written to BCAST in recovery | `MaliUtgardDevice::recover_pp` | `MaliUtgardDeviceTest` (Mali-450 recovery) |
| Mali-450 PP soft reset once through the broadcast region | `MaliUtgardDevice::after_success` | `MaliUtgardDeviceTest` (`test_mali450`) |
| Imported render targets: strides | `import_acceptable` | `MaliUtgardDescriptorsTest` (`test_surfaces`) |
| B5G5R5A1 tile-buffer layout as B5G6R5 | format table (`MaliUtgardDescriptors`) | `MaliUtgardDescriptorsTest` |
| Imported buffers: offset 64-aligned, linear stride a multiple of 8 | `import_acceptable` | `MaliUtgardDescriptorsTest` |
| Mali-450 VA space ends at 0xFFF00000 | `MaliUtgardAddressSpace` | `MaliUtgardUnitsTest` |
| 32-bit physical addresses | every allocation `DmaZone::Below4G` | every device test (`DmaArena` checks the range) |
| Mali-400 r0p0/r0p1 points after degenerate triangles (DX920 716303) | full-screen transparent quad (`write_fill_draw`, colour mask 0) between triangles and following points of a job (`MaliUtgardGraphicsDevice::try_emit`, `erratum_points_after_degenerate`) | `MaliUtgardGraphicsDeviceTest` (`test_errata`: with the model's emulation of the erratum, points are lost without the quad and drawn with it) |
| Mali-400 r0p0/r0p1 last attribute stream across 16 bytes (DX920 724627) | the last stream copied as vec4 fp32 at stride 16 (`try_emit`, `erratum_last_attribute_stream`) | `MaliUtgardGraphicsDeviceTest` (`test_errata`: a Float3 stream at stride 12 reads garbage in the model without the copy, correctly with it) |
| Mali-200 r0p4-r0p5 GP write ordering, r0p4 alignment, PP counters 28 and 46 | Mali-200 is refused at start (`products_match`, 19) | `MaliUtgardRegistrationTest` ("not supported: Mali-200 is not supported") |
| Performance counter limit (two writes) | limits never enabled (`MaliUtgardPerfCounters`) | `MaliUtgardCountersTest` (no limit register written) |
| PLBU viewport and screen size before the first draw | PLBU validator | `MaliUtgardCommandsTest` |

## Kernel-to-user interface

Section 17 describes Linux's `lima` DRM interface. In this OS the kernel side of it is `MaliUtgardDevice`, and each ioctl maps onto it:

| `lima` | `MaliUtgardDevice` |
|--------|--------------------|
| GET_PARAM GPU_ID, NUM_PP, GP_VERSION, PP_VERSION | `topology().model`, `topology().pp_count`, `gp_version()`, `pp_version()` |
| CTX_CREATE / CTX_FREE (a GPU address space per process) | `create_address_space` / `destroy_address_space` (refused while a job uses it) |
| GEM_CREATE (HEAP flag: growable tile heap, 8 pages first) / GEM_INFO (GPU VA) | `create_buffer` / `create_heap` (`va`, `bus` of the result) |
| GEM_SUBMIT GP (6 job words) | `submit_gp` (`GpSubmit::job` is the six words, `heap` the HEAP buffer) |
| GEM_SUBMIT PP (frame[23], num_pp, wb[36], plbu_array_address / dlbu_regs, use_dlbu, fragment_stack_address) | `submit_pp` (`PpSubmit::frame`, `pp_count`, `tile_lists`, `dlbu`, `use_dlbu`, `stacks`); the in-fence of a PP job on its GP job is `after_gp` |
| GEM_WAIT / out syncobj | `wait(handle, timeout)` on the pipe's fence timeline |
| Module parameters `sched_timeout_ms`, `heap_init_nr_pages`, `job_hang_limit` | `Config::job_timeout_us`, `kHeapInitialBytes`, `Config::hang_limit` |
| Error dump | not offered (open gaps); `failure()`, `last_fault()` |

The ioctl layer itself (handles, BO lists, syncobjs, mmap offsets) belongs to the Linux compatibility layer and is integration request R4. Native
programs reach the GPU through `graphics::IGraphicsDevice` (G1) instead.

## Integration requests

### R1: room for every interrupt of a Mali-450 MP8
- File: `src/Hardware/Driver/PlatformDevice.hpp` (`PlatformDevice::kMaxInterrupts`)
- Change: raise `kMaxInterrupts` from 8 to 20 (Mali-450 MP8: gp, gpmmu, pp, pmu, pp0-7, ppmmu0-7).
- Why: a Mali-450 MP4 lists twelve lines; the ones past the eighth are not in the description, so their PPs are taken as absent (7.2).
- Without it: the GPU runs with the PPs whose lines fit; `MaliUtgardLayoutTest` and the device tests use at most eight lines.

### R2: the n-th reset of a node without `reset-names`
- File: `src/Hardware/Driver/ResourceControl.hpp` (`IResourceControl`)
- Change: `reset_assert(device, name, index)` / `reset_release(device, name, index)` (or an index form of the name) addressing the n-th entry of
  `resets` when the node gives no names.
- Why: two unnamed `resets` entries are one line to the interface; the unit switches the first one only (`resets_truncated()`).
- Without it: boards with one reset line (all mainline Utgard trees but a few) are unaffected; `MaliUtgardDeviceTest` covers named and unnamed lines.

### R3: OPP tables of the `operating-points-v2` form
- File: `src/Hardware/Driver/PlatformDevice.hpp` (`IPlatformBus`) and `FdtPlatformBus`
- Change: a way to read the child nodes of a node by phandle, e.g. `bool child_property(uint32_t phandle, uint32_t nth_child, StringView name,
  ConstByteView* out) const` (false past the last child), so that `opp-hz` (u64, big-endian) and `opp-microvolt` of each entry of the table that
  `operating-points-v2` points at can be read.
- Why: every mainline Utgard tree with frequency scaling uses `operating-points-v2`; the unit reads only `operating-points`.
- Without it: those boards run at the clock the firmware set; `MaliUtgardFrequencyTest` and `MaliUtgardRegistrationTest` cover the legacy table
  and the v2 status text. The unit would add a parser for the v2 entries into the same `OppTable`.

### R4: the `lima` render-node ioctls for Linux programs
- File: the Linux DRM emulation (render node `/dev/dri/renderD*`), outside the unit
- Change: the ioctls of section 17 on top of `MaliUtgardDevice` as mapped under "Kernel-to-user interface" (GEM handles to `MaliUtgardBuffer`/
  `MaliUtgardHeap`, contexts to address spaces, GEM_SUBMIT to `submit_gp`/`submit_pp`, syncobjs to the fences, GEM_INFO's mmap offset to a CPU
  mapping of the buffer's `DmaBuffer`), and a way for the layer to find the started device (the instance offers none yet).
- Why: Mesa's `lima` driver in a Linux process talks to the kernel only through these.
- Without it: Linux programs get no Utgard acceleration; the device API is tested by the unit's device tests.

### R5: the graphics interface header in the AArch64 kernel
- File: `src/Graphics/Graphics3D/IGraphicsDevice.hpp` (and `CommandRecorder.hpp`)
- Change: keep `float` members (clear values, viewports, blend constants, sampler LODs, point sizes) out of the structures the kernel compiles,
  e.g. as their IEEE bit patterns (`uint32_t`) with float accessors only for user-mode code, so that a unit built with `-mgeneral-regs-only` can
  include the header.
- Why: the AArch64 kernel cannot compile the header, so `MaliUtgardGraphicsDevice` is compiled only where the header builds
  (`MALI_UTGARD_GRAPHICS_DEVICE`, every non-AArch64 build) and the AArch64 instance's `graphics_device()` returns null. The device itself reads
  every float as its bit pattern and computes with `emulation::softfloat`, so it needs no other change.
- Without it: the GPU runs jobs and offers the shader backend on AArch64, but nothing there draws through `IGraphicsDevice`; the host tests cover
  the device in full.

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Arm/MaliUtgard --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Arm/MaliUtgard --test MaliUtgardUnitsTest
python3 -I src/Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/generate_registers.py     # regenerates the register and counter tables
python3 -I src/Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/generate_descriptors.py   # regenerates the descriptor field tables
python3 -I src/Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/generate_shader_isa.py     # regenerates the GP and PP instruction fields
```

Last run (2026-12-28): `compile aarch64: ok (24 sources, 0 warnings)`, all 15 tests passed, `driver-unit-check: MaliUtgard passed`.

Tests: `MaliUtgardCountersTest` (event tables against the document, exact counter writes, GP, Mali-400 and Mali-450 PP job counts, a failed job,
L2 totals across a power cycle, the last 16 jobs), `MaliUtgardFrequencyTest` (OPP parser with every truncation and bit flip, the governor by
hand, steps in both orders with every refusal, the device's governor on the virtual clock), `MaliUtgardGpIsaTest` (layout, round trips, empty
instruction, branch, every validator rule, truncations and bit flips), `MaliUtgardPpIsaTest` (typed-in layouts, hand-encoded instructions, random
round trips, decode errors, branch and discard, linking and its refusals, every validator rule, truncations and bit flips), `MaliUtgardPpCompilerTest`
(compiled programs run on the PP model against host arithmetic, metadata, spilling to the fragment stack, refusals, float16, backend, memory failure at
every allocation), `MaliUtgardGpCompilerTest` (the GP model's own rules on hand-written programs, then compiled vertex programs on the GP model against
a TGSI interpreter: every op, control flow, the viewport transform and descriptor order, metadata and literal uniforms, 400 random programs, limits,
refusals, both backend stages, memory failure at every allocation), `MaliUtgardRegistrationTest` (every compatible, the life cycle through
`DriverHost`, polling and the v2 status, every start failure and memory running out at every allocation), `MaliUtgardCommandsTest` (geometry against the literal 10.5 loop for every frame size, pointer array, Hilbert order, tile streams with
damage rectangles, stream decoding under every truncation and bit flip, DLBU words, VS and PLBU writers against the document's words,
decoders, both validators with every error, every truncation and every single-bit flip, the PLB sets with allocation failure at every
point), `MaliUtgardDescriptorsTest` (field packer, conversions, vertex descriptors and GP output layout, uniforms, RSW, texture
descriptors, PP frame, WB and the format table, static buffer and reload draws checked by the PLBU validator, u-interleave formula,
tiling round trips, miptrees, import check, the 4x resolve draw and its refusals), `MaliUtgardGraphicsDeviceTest` (frames through the device on the
board model and the job model: clears on every PP, Mali-450 through the DLBU and through BCAST with tile streams, reload, the first triangle,
textures, blending, depth/stencil, parts, push constants, indexed draws, points and lines, both draw-path errata, 4x MSAA with per-sample reload,
alpha to coverage and resolves, every failure), `MaliUtgardLayoutTest` (constants, layout, identification, interrupt names, discovery), `MaliUtgardUnitsTest` (PMU, L2, MMU,
address spaces, flush directory, allocation failure at every point, four threads), `MaliUtgardProcessorTest` (GP, PP, heap growth,
BCAST/DLBU, merged line, timeouts), `MaliUtgardDeviceTest` (resources and their undo, start and every start failure, allocation failure
at every point of start, GP and PP job flow with the exact MMU-switch writes, dependencies, heap growth and exhaustion, both recoveries
for GP and PP MMU faults, timeouts and the hang limit, a lost pipe and its revival, polling, the combined line, Mali-450 broadcast/DLBU
and recovery, two PP groups, runtime PM, suspend/resume, buffers and spaces), `MaliUtgardDeviceThreadTest` (four submitters with a
thread raising every line, then the same polled; also run under ThreadSanitizer, clean, 2026-12-23, again after the counters and the frequency governor were added to the device).
