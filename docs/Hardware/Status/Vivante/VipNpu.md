# Vivante / VeriSilicon VIP NPU: state of the driver unit

The unit `src/Hardware/NeuralProcessingUnit/Vivante/VipNpu` (manifest `Driver.unit`, namespace `hardware::viv_vip`, prefix `VivVip`) is
written from [docs/Hardware/Vivante/VipNpu.md](../../Vivante/VipNpu.md) and its companions `VipNpu.Descriptors.md`, `VipNpu.Chips.md`
and `VipNpu.VendorReference.md`. It is a wave 2 unit built on the wave 1 unit `src/Hardware/GraphicsProcessingUnit/Vivante/GCSeries`
(`hardware::viv_gc`), which already drives the host interface, power-up, reset, MMUv2, the kernel ring, events, fences, the hang check and
runtime power of every Vivante core: this unit adds what is NPU-specific (the chip database, the NN and TP descriptors, the coefficient
formats, the lookup tables, tiling and SRAM caching, the lowering of operations, the job streams and the `INeuralProcessingUnit`).
**It has never run on hardware or in an emulator** (no QEMU machine models a Vivante core); everything is validated against the document's
reference vectors and host models. Implementation pass 4 of at most 6, then an independent review: every item of the checklist below is implemented and tested against the
models, or recorded under Open gaps with its cause.

## Checklist

Derived from section 18 (Implementation checklist) and every other section of the document, in bring-up order. `[x]` = implemented to
the document's behaviour and covered by a host test; `[ ]` = remaining; `[gap]` = recorded under Open gaps with its cause.

### A. Tables generated from the companions (`generate_tables.py`)
- [x] A1. Chip database `VivVipChipTable.hpp` from `VipNpu.Chips.md`: the 21 entries of table 1 (identity, NN version, core counts,
  SRAM sizes, ZRL bits, buffer depths, the four Mesa flags), the 61 numeric values of table 2 (the `VIP_SRAM_SIZE_ARRAY` row is the per-entry `vip_sram_bytes`) and the 254 feature bits of table 3, with "absent"
  (`?`) kept apart from 0.
- [x] A2. Descriptor layouts `VivVipFields.hpp` from `VipNpu.Descriptors.md`: every field of the NN descriptor (34 words), the TP
  descriptor (31 words) and the NN v8 coefficient header, as {word, shift, bits}.
- [x] A3. The NPU stream registers of sections 5.5 and 5.6 (offsets and fields) in `VivVipFields.hpp`.

### B. Identification and per-chip decisions (sections 1, 4, 10.4, 11.11, 16, 17.4)
- [x] B1. Database lookup (1.2): a formal entry on the exact five-tuple, else an informal entry on model, product, ECO, customer and the
  revision masked with 0xFFF0; model 0 or no entry: no NPU; NN core count 0: a GPU, not an NPU.
- [x] B2. Per-chip decisions: NN version (8: NN_XYDP0, 7: VIP_V7, 6: refused), coefficient format, descriptor size (64 v6 / 128 / 192 with
  NN_TENSOR_ADD_FIELD_MOVE_TO_EXT_CMD), input-offset bits, kernel size limit (NN_KERNEL_X_SIZE), the vendor `GL_NN_CONFIG` rule (with
  the 0x7120 customer 0x80/0x92 exception and the database burst size), the v8 12-core header limit, the flop-reset classification
  of 16.3, the register 0x090 bit 6 rule of 7.3, both-GPU-and-NPU (COMPUTE_ONLY = 0).

### C. Command streams (sections 7.5, 10.1, 10.3, 10.4, 10.5)
- [x] C1. NN job start (10.4): OCB remap start/end 0, `GL_NN_CONFIG`, `PS_NN_INST_ADDR` (64-byte aligned address, low bits 0),
  `PS_UNK10A4` = 0; the galcore form (SRAM remap twice, `GL_UNK03950`, `GL_SHADER_INDEX`) as an option.
- [x] C2. TP job start for core j of n (10.4): OCB remap, `GL_TP_CONFIG` 0, `GL_UNK03950` (8 for pad/ReLU/abs on j < n - 1), the
  instruction address with bit 0 on j < n - 1 (the vendor rule, not Mesa's core-count rule), `PS_UNK10A4` after the last; galcore form.
- [x] C3. The epilogue of one inference (10.3: `GL_FLUSH_CACHE` 0xC23 twice) and the optional first-submission block of 7.5
  (`PA_SYSTEM_MODE` 0x11, `GL_API_MODE` 2). Every command the unit writes is a one-value `LOAD_STATE` (two words), so no filler is
  needed; Mesa's two zero words after the epilogue are left out (10.1: no source defines opcode 0).
- [x] C5. The stream of one inference (10.3, 10.5, 9.4; `VivVipCompile`): an interface operation compiled (lowered, tiled, coefficients
  coded, SRAM planned, TP plans checked) into the layout of one 64-byte-aligned device buffer, then emitted: coefficients and every
  descriptor into the buffer, and the stream transpose, [reshuffle], NN job, detranspose, epilogue (an addition: the NN job and the
  epilogue). VivVipCompileTest runs every emitted stream whole on the stream executor (L2) against `hardware::quantized` within one
  step, on v7 and v8, both job forms, square and non-square shapes; the exact stream words; every refusal; allocation failure at every
  index of a compile.
- [x] C4. The vendor NN and TP command streams (VendorReference 1 and 4) rebuilt word for word.

### D. Descriptors (VipNpu.Descriptors.md; sections 11.2, 11.3, 11.11)
- [x] D1. NN descriptor writer: every field with its range checked, the split fields (offset bits 3 and 4, data-type bits 2 and 3,
  multiplier bits 0 / 6:1 / 14:7 / 22:15, shift bits 4:0 / 6:5), 128-byte and 192-byte forms (words beyond 31 left 0).
- [x] D2. TP descriptor writer with the defaults of 11.7.
- [x] D3. The vendor NN descriptor (VendorReference 2) rebuilt word for word from its job parameters.
- [x] D4. The three vendor TP descriptors (VendorReference 5) rebuilt word for word.

### E. Arithmetic without floating-point registers (sections 11.3, 11.8)
- [x] E1. Requantisation multiplier and shift for NN v7, v8 and `NN_FLOAT_POST_MULT` from the bit pattern of in x weight / out scale.
- [x] E2. fp21 conversion both ways, the ReLU, absolute-value and logistic tables (sigma through integer/softfloat arithmetic), the
  `TP_BFLOAT16` block swap and trailer, the TP output scale fields.

### F. Coefficient formats (sections 11.5, 11.6)
- [x] F1. NN v7 zero-run-length coder (`VivVipCoefficients`): header, per-core streams on 64-byte boundaries, the three kernel orders
  (core 6, interleaved, sequential with the b split for depthwise or inputs wider than 64), bias correction, output offset or
  `addition_offset`, the record rule at 2^z - 1, the flushes before 32-bit fields, the z search (z = 0 for additions and 1x1 kernels),
  the coefficient cache size. Hand-worked streams for z = 0 and z = 2 (VendorReference 7.1's shape).
- [x] F2. NN v8 coder: the symbol map from the histogram with the sorting network, the value code of every byte (hand-worked parts for
  each symbol), the pipelined order, end of stream with the odd 0x00 and the two filler pairs, kernels per core, channel selection
  (ordinary and depthwise), 9-value blocks and the depthwise tail, biases after the streams, header (version 1, `stream_size` in bits).
  A hand-worked 48-bit stream.
- [x] F3. Decoder models of both formats (`tests/FakeVivVipCoefficients.hpp`, written from the document with its assumptions listed):
  round trips over many shapes, core counts, superblock counts and every z; every truncated prefix rejected; every single-bit flip
  rejected or decoded to different contents; every superblock count the tiling of 11.9 produces accepted by both coders.

### G. Tiling and VIP SRAM (sections 11.9, 11.10)
- [x] G1. Interleave mode, tile width and height, superblocks and `kernels_per_core` for v7 and v8 (`VivVipTiling`); galcore's stored
  job (2 x 1 tile, one superblock) and hand-worked A311D and i.MX 8M Plus cases; the 7-bit field limits refused.
- [x] G2. Kernel and image caching modes and addresses, every row of the partial-cache pattern table and each branch of the rules; v8
  without partial caching; a VIP SRAM no larger than the reserved 0x800 bytes refused (C1 stores 512 B).

### H. Lowering (section 11.4, 11.1, 11.2)
- [x] H1. Weight order [OC][Z][a][b], pointwise with one input channel as 2x2, padding as the input offset (`VivVipLowering`).
- [x] H2. Depthwise: v7 expansion, v8 native with reordered weights (expanded on v8 too when 1 < C < NN cores), average pooling as a
  depthwise convolution.
- [x] H3. Stride 2: first-pixel pooling (descriptor sizes doubled) and space-to-depth weights over the reshuffled input (option, and on
  v7 for strided depthwise inputs 3 to 7 rows high).
- [x] H4. Fully connected (X, Y, Z factorisation; limited by the chip's kernel size).
- [x] H5. Addition and subtraction on both versions through the general form of 11.4 step 8 (see Open gaps for the weights).
- [x] H6. Refusals as precise errors: strides other than 1 and 2 or unequal, non-square kernels, kernels above NN_KERNEL_X_SIZE,
  offsets that do not fit NN_INIMAGE_OFFSET_BITS, sizes beyond the descriptor fields, fully connected layers of 1280 or more inputs,
  scales the shift cannot hold. (Dilation and fused activations do not occur: the interface has neither.)
  Every lowering runs end to end on the NN core model (descriptor packed, coefficients coded, tiling and SRAM planned) against
  `hardware::quantized` within one output step, on the A311D (v7) and the i.MX 8M Plus (v8): VivVipLoweringTest.

### I. TP operations (section 11.7)
Every operation is a `VivVipTpPlan` (one descriptor per core, `VivVipTp`), packed 128 bytes apart and started with the job starts of C2;
VivVipTpTest checks every field against the document's tables for square shapes and runs every operation on the TP model (L1) against
a CPU reference over many shapes (square and not), paddings and core counts, every output element written exactly once.
- [x] I1. Transpose (NHWC to planar) and detranspose (planar to NHWC), one core.
- [x] I2. Space-to-depth reshuffle split over the TP cores: Mesa's core-count rule, the split dimension, the shares, the per-core
  windows, tiles, loops and bases (X, Y and C splits all exercised), fewer cores when the input runs out; Mesa's X' and pad.
- [x] I3. Pad split over Z, both axis arrangements (planar and NHWC), Z padding through the overfetch fields (at most 3 per side),
  differing zero points.
- [x] I4. Lookup-table operations (ReLU, absolute value, logistic, the TP_BFLOAT16 table layout) split over Z with the output scale of
  11.8, the narrow-input rule.

### J. Device (sections 7, 9, 10.2, 14, 15 through `VivGcGpu`)
- [x] J1. `VivVipDevice` over `viv_gc::VivGcGpu`: start identifies the core first (powered just long enough to read the identity, 7.1
  steps 1 to 3) and refuses a core not in the NPU database, a dead core and NN v6 with the core powered down again, the FE never started
  and nothing allocated; buffers are 4 KiB-aligned DMA allocations softpinned in the core's address space above the VIP SRAM window
  [4 MiB, 4 MiB + VIP_SRAM_SIZE), each with an owner tag (`owner_of`); a run emits the operation into its buffer, submits on the 3D pipe,
  waits for the fence, then for `HI_IDLE_STATE` bits 17 and 18 (3), with one deadline for both.
- [x] J2. A failed fence is classified from the GC core's counters: an MMU exception (14: the decoded codes and addresses, and the owner
  of the buffer the first faulting address lies in), a hang (15.3: the GC hang check and recovery), another failure; an AXI error raised
  during the run (14, bit 31) makes the run `AxiError` with `HI_AXI_STATUS` decoded; engines that never go idle time out. The robustness
  case of 18 item 13 (an unmapped descriptor, and one running into an unmapped page) is reported and the next job runs.
- [x] J3. System suspend (refused while a run is in flight, 15.2; work refused while suspended) and resume, runtime suspend and resume
  through the GC core's autosuspend.
- [x] J4. The vendor NN and TP flop reset of 16.3 (`VivVipFlopReset`): the buffer (stored coefficients, kernel and inputs, descriptors
  built from the job parameters at their real addresses), the two streams, the idle wait for 0x7FFFFFFF (bit 14 ignored by the 16.3
  rule), run at the end of `start()`, after every system resume, before the first job after a recovery or runtime resume, and on
  request; option `vendor_flop_reset`, only on chips with the stored jobs (0x8000/0x8002 customers 0x9F, 0xA0). The descriptors equal
  VendorReference 2 and 5 at the vendor's placeholder addresses, the streams VendorReference 1 and 4 (VivVipFlopResetTest).

### K. Upper interface and registration
- [x] K1. `VivVipNpu` (`INeuralProcessingUnit`): kept convolutions (standard, depthwise, average pooling) compiled once with their own
  copy of the tensors and buffer, run in hardware; a refused compile kept all the same and computed on the CPU (`last_refusal()`); a
  failed job computed again on the CPU (the caller always gets the CPU reference's result or one step from it), the hardware path given
  up after three failures in a row; flat additions as c planes of h rows of up to 1024 columns within the 13-bit fields, the tail filled
  with the zero points, the compiled addition reused while shape and quantizations stay; matrix work and float activations to the
  fallback (`computes_in_hardware()` false: the NN core has no exact 32-bit output). A device stopped and started again under the adapter
  (a new session) gets new buffers mapped for the kept convolutions and the addition rather than failing every run (VivVipDeviceTest,
  `test_adapter_restart`).
- [x] K2. `VivVipRegistration.cpp`: `register_viv_vip`, `vivante,gc` at priority 1 (the GC unit has 0), kind NeuralProcessingUnit, the
  instance offering `neural_processing_unit()`, a watchdog thread polling the GC core every 100 ms; a GPU core (not in the NPU database)
  fails `start()` powered down and untouched and the host gives it to the GC unit.

### L. Models
- [x] L1. NN/TP engine model written from the document (`tests/FakeVivVipEngine.hpp`): the NN core (descriptor, coefficient decoding,
  window and border, requantisation, first-pixel pooling, v7 offsets and v8 planes; assumptions E1 to E7) and the TP core (window,
  tiles, overfetch planes, the six output loops as one counter with tile-sized loops and resets, zero points, border, the
  piecewise-linear table with interpolation and the output scale; assumptions T1 to T4), both at the top of the file.
- [x] L2. Board harness `tests/FakeVivVipBoard.hpp` over `tests/FakeVivGcBoard.hpp`: every `PS_NN_INST_ADDR` / `PS_TP_INST_ADDR`
  write the GC board's FE executes starts the job on the NN or TP model, which reads the descriptor and every buffer through the GC
  unit's MMU; unmapped accesses raise an MMU exception and stop the FE; AXI errors and busy engines on request (assumptions B1 to B4 at
  the top of the file). The stream executor (`vivvipmodel::StreamExecutor`) still checks the 10.4 rules on whole streams.

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| Chips companion (tables 1 to 3) | `VivVipChipTable.hpp` (generated by `generate_tables.py`) | VivVipChipsTest | complete |
| Descriptors companion, 5.5 and 5.6 registers | `VivVipFields.hpp` (generated by `generate_tables.py`) | VivVipDescriptorTest | complete |
| 1 identification, per-chip decisions of 4, 10.4, 11.11, 16 | `VivVipChips.hpp/.cpp` | VivVipChipsTest | complete |
| NN and TP descriptors (Descriptors companion, 11.2, 11.11) | `VivVipDescriptor.hpp/.cpp` | VivVipDescriptorTest | complete; vendor reference reproduced |
| 10.1, 10.3, 10.4 job streams, 7.5 | `VivVipStream.hpp/.cpp` | VivVipStreamTest | complete; vendor reference reproduced |
| 11.3 requantisation | `VivVipQuant.hpp/.cpp` | VivVipQuantTest | complete |
| 11.8 TP lookup tables and output scaling | `VivVipLut.hpp/.cpp` | VivVipLutTest | complete |
| 11.5, 11.6 coefficient formats | `VivVipCoefficients.hpp/.cpp`; decoders `tests/FakeVivVipCoefficients.hpp` | VivVipCoefficientsTest | complete |
| 11.9 tiling, 11.10 VIP SRAM caching | `VivVipTiling.hpp/.cpp` | VivVipTilingTest | complete |
| 11.1, 11.2, 11.4 lowering; the NN descriptor of a job | `VivVipLowering.hpp/.cpp`; NN core model `tests/FakeVivVipEngine.hpp` | VivVipLoweringTest | complete; validated on the model only |
| 11.7 TP operations (transpose, detranspose, reshuffle, pad, lookup tables) | `VivVipTp.hpp/.cpp`; TP core model `tests/FakeVivVipEngine.hpp` | VivVipTpTest | complete against the TP model; Mesa's fields reproduced for square shapes |
| 9.4, 10.3, 10.5 one operation's buffer and stream | `VivVipCompile.hpp/.cpp`; stream executor `tests/FakeVivVipEngine.hpp` | VivVipCompileTest | complete against the models |
| 5.1 to 5.4, 6, 7.1 to 7.4, 8, 9.1 to 9.3, 10.2, 14, 15, 16.1, 16.2 (PPU flop reset of model 0x8000 revision 0x6205) | the GC unit `src/Hardware/GraphicsProcessingUnit/Vivante/GCSeries` (`VivGcGpu`), which this unit drives | the GC unit's tests; through it VivVipDeviceTest | done by the dependency; the NPU extras of 7.3 need R1 |
| 16.3 vendor NN and TP flop reset | `VivVipFlopReset.hpp/.cpp`; stored buffers `VivVipVendorReference.hpp` (generated) | VivVipFlopResetTest, VivVipDeviceTest | complete; outputs never checked (Open gaps) |
| Device over `VivGcGpu` (3, 7.1, 9.1, 14, 15) | `VivVipDevice.hpp/.cpp`; board `tests/FakeVivVipBoard.hpp` | VivVipDeviceTest (pumped, interrupt-driven and polled; allocation failure at every index of start and of a buffer) | complete against the board model |
| `INeuralProcessingUnit` | `VivVipNpu.hpp/.cpp` | VivVipDeviceTest, VivVipRegistrationTest, VivVipRegistrationThreadTest | complete against the board model |
| Registration (1, 4, 7.1) | `VivVipRegistration.cpp` | VivVipRegistrationTest (KernelStubs) and VivVipRegistrationThreadTest (HostThreads: watchdog, four threads using the unit; also clean under TSan), next to the GC unit through `DriverHost` | complete against the board model |

## Never run on hardware

Nothing here has been tried on an A311D, an i.MX 8M Plus, an A523 or an ST part. No QEMU machine models a Vivante core. The unit is built
for the AArch64 and RISC-V images (those of its GC dependency); it reaches the kernel only once the integrator lists it after the GC unit
in `Units.list`.

## Open gaps

| Gap | Cause |
|---|---|
| NN v6 chips are refused (`start()` fails with "NN v6 not supported") | No public source describes v6 beyond galcore's compiled-out plain convolution (19, "NN v6"); no v6 chip is in the database. |
| 192-byte NN descriptor (NN_TENSOR_ADD_FIELD_MOVE_TO_EXT_CMD: C4, C15, C17 to C21) | The contents of bytes 128 to 191 have no public source (19). The unit allocates 192 bytes and leaves 128 to 191 zero, the experiment the document proposes. |
| NN v8 with more than 9 NN cores (C16, C18, C20) | The per-core stream-size array of the 64-byte header holds 9 entries, and how a 12-core part finds the streams of cores 9 to 11 has no public source (19, needs a hardware test). `VivVipChip::coefficient_header_fits` is false for these chips and the unit will not code NN layers for them (the operations fall back to the CPU) rather than guess a layout; TP operations are unaffected. |
| `GL_NN_CONFIG` value | The document gives Mesa's 0x10, galcore's stored 0x40 and the generator's rule (0x50 on the i.MX 8M Plus); which is best is a hardware test (19). The unit uses the generator's rule, which follows the database's `DDR_KERNEL_BURST_SIZE`, the one field with a visible bus effect (10.4). |
| TP bit 0 with fewer cores than the chip has | The unit follows the vendor pattern (bit 0 and `GL_UNK03950` = 8 on j < n - 1), not Mesa's rule against the core count (10.4); a hardware test (19). |
| Mesa's zero filler words | Left out: the unit's commands are all two-word `LOAD_STATE`s and need no padding, and no source defines opcode 0 (10.1). |
| Logistic table on another libm | Mesa builds the table with its host's `expf`; the unit computes e^x in binary64 soft-float and rounds once to binary32 (VivVipLutTest: every entry equal to the host's binary64 `exp` rounded once, for six scales). glibc's `expf` is within 0.502 ulp, so a table built by Mesa on another libm can differ from this one by one fp21 step in rare entries. |
| Channels past OC in the v7 kernel order | With OC not a multiple of the cores used, the order of 11.5 has u x k slots (10 channels on 6 cores: 12); Mesa reads past its weight and bias tensors for the extra ones. This unit codes them as zero-point kernels with bias 0 and their usual output offset, and reports `padded_channels` so that the output buffer holds their planes: whether the core skips them is a hardware test. |
| Kernel orientation | Under the reading of 11.2 and 11.4 (a over kernel_xy_size = KH, b over kernel_y_size = KW) a runs over rows and b over columns; only square kernels are lowered (`NonSquareKernel` otherwise), because Mesa writes no other (11.2). The interleaved order's second b loop is bounded by K2 (the document notes Mesa bounds it with K1, equal for square kernels). |
| Fully connected orientation | The input vector is taken as X rows of Y columns (in_image_y_size = X, in_image_x_size = Y) so that neither input nor weights are reordered; the document only says "an X x Y x Z image". Validated on the model; which axis the core walks first for a non-square FC kernel is a hardware test. The factors are limited by the chip's NN_KERNEL_X_SIZE (11 on the A311D) as well as 15. 1x1 FC kernels are coded in the interleaved order, as Mesa (its `pointwise` flag is off for them). |
| Padding offsets | The unit writes offset = -pad (the first window's position). Mesa's table (11.2) agrees for kernels up to 6 but writes -2 for every kernel of 5 or more and a -1 or -2 for some small stride-2 inputs where "same" padding has no padding before; the model and the reference agree with -pad. Needs a hardware test for kernels of 7 and more. |
| First-pixel pooling for every stride-2 convolution | Mesa uses it for depthwise and some pointwise convolutions and space-to-depth for the rest; this unit uses it for all (space-to-depth is an option, and the v7 rule for strided depthwise inputs 3 to 7 high is kept). The output pitch under pooling (the descriptor carries doubled strides, 11.2) is taken to be the pooled one (model assumption E5). Needs a hardware test. |
| Addition weights | Mesa's weights for the addition reshape (11.4 step 8: wzp = round(-min(m, 1) / ws) mod 256, second weight without the zero point) do not compute a + b under the datapath of 11.3. The unit quantises {0, 1, m} the usual way (ws = (max(1, m) - min(0, m)) / 255, wzp = round(-min(0, m) / ws)), which does, and uses the general third case on both versions (11.4 allows any equivalent method); v7's dedicated addition form (step 7) and v8's first two reshapes are not used. Whether the core takes a 1x1 two-channel kernel this way on v7 is a hardware test. |
| v8 depthwise with 1 < C < NN cores | The channel selection of 11.6 leaves the range for these (Mesa's formula reads out of bounds); the coder refuses them and the lowering expands such convolutions as on v7. |
| v8 symbol map input | The map is chosen from the bit lengths of the values actually coded (w - wzp), which the document calls the better input; Mesa histograms the raw bytes. Any permutation decodes (11.6). |
| 16-bit coefficient forms | Only 8-bit coefficients (data type 0) are produced: the interface is 8-bit, and the 16-bit forms (11.11: 16 more zero bits after the v7 bias, the v8 `bit16` header bit) have no tested source. |
| VIP SRAM of 512 B (C1) | The database stores 0x200 for C1, below the 0x800 bytes the kernel cache starts after; `plan_sram` refuses it (`SramTooSmall`), so NN jobs on C1 fall back to the CPU. |
| TP loop nesting (11.7, 19 "TP loop nesting") | No source states it. The TP model (assumptions T1 to T4 in `tests/FakeVivVipEngine.hpp`) reads the six output loops as one mixed-radix counter over the elements in tile order (tiles X then Y, each row by row), a count of 0 with a reset bit meaning the tile's extent; under that reading every configuration of 11.7 does what its operation means for any shape. Needs a hardware test. |
| Non-square TP shapes (11.7, 19) | The document's detranspose puts H on X, and Mesa's reshuffle Y split advances the output by Y' rows; both agree with the loop reading only for square images. The unit uses X = W for the detranspose and X' per output row for the Y split (identical to Mesa for square shapes, which VivVipTpTest checks field by field). The experiment of 19 (a 6 x 4 x 3 tensor) decides. |
| TP core counts | Capped at the extent being split (Mesa could hand a core zero planes), and a reshuffle whose input runs out before the last core is given fewer cores. Mesa's "narrow" and "1 wide" rules are read on its width, TensorFlow Lite H (the split dimension of the LUT operations); the reshuffle rules on X = W. Square inputs make the two readings agree. |
| Z padding on one TP core | The document gives the overfetch fields "with more than one core"; on one core the unit sets both on that core (it is first and last). Z padding is limited to 3 planes per side by the 2-bit fields (`TpError::Padding` beyond). |
| Padding and border value (11.7, 19 "Padding value") | Pad and reshuffle write `in_image_border_const` = 0 with both zero points set, the setting under which Mesa gets the output zero point if the border is applied after the zero-point subtraction (the TP model's reading, T4). Mesa's reshuffle table gives no zero points; the unit sets the input zero point on both sides. Needs the hardware test of 19. |
| TP piecewise-linear lookup (11.8) | The model indexes the table with the fp21 code of the input (entry code >> 11, + 512 for negative inputs) and interpolates linearly by the low 11 bits, and VivVipTpTest finds every ReLU, absolute-value and logistic output within one step of the exact result; how the hardware interpolates is not documented. |
| TP output shift sign | `alu_output_postshift` is taken as a 7-bit two's-complement number: t = 0x7F - exponent is negative for scales of 2 and more, which every logistic with the usual output scale 1/256 needs (1 / out_scale = 256, t = -8, 0x78 as Mesa encodes it with t & 0x1F and (t >> 5) & 3). Scales outside 2^-63 to 2^64 are refused. Needs a hardware test. |
| Chips without TP cores (C4, C20, C21) | A convolution needs the TP transposes between the interface's NHWC tensors and the NN core's planar images; on these chips `compile_convolution` answers `NoTpCores` and the operation falls back to the CPU (additions need no transpose). |
| Mesa's eight zero words before the first job | Left out with the two after the epilogue (10.1): the stream is LOAD_STATEs only. |
| The first-submission block of 7.5 | Not needed for NN and TP descriptors (7.5); built by `append_first_submission()` but not emitted by default. |
| Flop reset outputs | The engine models do not execute the stored vendor jobs (the v8 ZRL mode of the stored kernel and the TP `alu_horz_processing` are not modelled), so the check of the outputs against 0x33 (`flop_reset_outputs_match`) never passes on the board: a mismatch is counted (`flop_reset_mismatches`), not treated as a failure. Only hardware can say whether the outputs are expected to match. |
| Flop reset timing after a recovery | Without R1 the unit learns of a GC recovery or runtime resume only from the GC counters, so the flop reset runs before this unit's next job, not inside the reset sequence: jobs that the GC core restarts from its ring after the reset run before it. Linux runs these chips without the flop reset, so the option is off by default; R1 would let it run where galcore does. |
| Flop reset idle rule for VIP scaler cores | 16.3 also ignores bit 14 on VIP scaler cores; the database has none and no source identifies them, so only customer 0x15 and 0x7000/0x6205/0x70007/0x12 get the rule. |
| AXI error attribution | The GC unit logs an AXI error without failing a job (14); the device marks a run `AxiError` when the GC core's AXI counter rose while it ran, which with several runs in flight can mark a run that did not cause it. The interrupt word does not say which job caused it. |
| Long NN jobs and the 500 ms hang check | Until R2, the GC core's hang check can end an NN job that runs longer than 500 ms while making progress (15.3); the run fails as `Hang` and the adapter computes it on the CPU. The board's jobs end at once, so this is untested. |
| NN v6 and GPU cores at registration | The NPU database has no entry without NN cores, so a GPU core is refused as "not in the NPU database" (`NotAnNpu` is kept for such an entry). An NN v6 core is refused too; both go to the GC unit. |
| Flop reset in the registration | No devicetree property selects the vendor flop reset, so the registered instance starts with it off; `VivVipDeviceConfig::vendor_flop_reset` turns it on for a direct user of the device. |

## Integration requests

The unit builds and passes its tests and `scripts/driver-unit-check.sh` without any of them.

### R1: an NPU initialisation hook in the GC core
- File: `src/Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcGpu.hpp/.cpp` (the hardware initialisation of 7.3 that runs after
  power-up, every reset or recovery, and every resume).
- Change: a hook a wave 2 unit can set (for example `void set_init_hook(void (*hook)(void* context, driver::IRegisterSpace&), void*
  context)`) called at the end of that initialisation, after `HI_INTR_ENBL` is written, or the three NPU extras of 7.3 built in for
  cores with NN cores: register 0x090 bit 6 by the 7.3 rule (`VivVipChip::reorder_fix_bit_without_axi_sram` /
  `reorder_fix_bit_with_axi_sram` give the value), `PM_MODULE_CONTROLS` bit 22, and the pulse-eater writes of 7.3. The unit would run
  the vendor flop reset (16.3, `VivVipDevice::flop_reset`) from the same hook.
- Why: `VivGcGpu` has no way for another unit to add writes to its initialisation sequence.
- Without it: the NPU init extras of 7.3 are not written (Linux does not write them either and runs these chips); the flop reset
  runs before this unit's next job instead of inside the reset (Open gaps). VivVipFlopResetTest and VivVipDeviceTest cover the unit's
  side.

### R2: extend the hang check while the NN or TP engine is busy
- File: `src/Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcGpu.cpp` (the 500 ms hang check of 15.3).
- Change: count `HI_IDLE_STATE` bit 17 (NN) or bit 18 (TP) clear as progress and extend the timeout, as 15.3 recommends.
- Why: a large convolution can run longer than the GPU hang limit while making progress, and no FE-visible counter is known to move.
- Without it: such a job is reset as a hang and the adapter computes it on the CPU (VivVipDeviceTest covers the hang path).

### R3: restart the FE at the aligned address after a sync-point END
- File: `src/Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcGpu.cpp` (the sync-point restart of 10.2 item 4).
- Change: an option to restart the FE at exactly `FE_DMA_ADDRESS` (the `END` + 8, the following `WAIT`) instead of that address + 2.
- Why: the document recommends the aligned address; which one the FE accepts is a hardware test (19, "FE restart address after
  `END`").
- Without it: the Linux behaviour, which works on the chips Linux supports. The unit itself issues no sync points.

### R4: list the unit in the kernel images
- File: `src/Hardware/Driver/Units.list`.
- Change: add `VivVip` after `VivGc` (the unit registers `vivante,gc` at priority 1 and gives GPU cores back to the GC unit).
- Why: the unit reaches the AArch64 and RISC-V kernel images only from there.
- Without it: the unit is built and tested on the host only (VivVipRegistrationTest runs it next to the GC unit through `DriverHost`).

## How to check

```
scripts/driver-unit-check.sh src/Hardware/NeuralProcessingUnit/Vivante/VipNpu --clean
scripts/driver-unit-check.sh src/Hardware/NeuralProcessingUnit/Vivante/VipNpu --test VivVipDescriptorTest
```

Tests: VivVipChipsTest, VivVipDescriptorTest, VivVipStreamTest, VivVipQuantTest, VivVipLutTest, VivVipCoefficientsTest, VivVipTilingTest,
VivVipLoweringTest, VivVipTpTest, VivVipCompileTest, VivVipFlopResetTest, VivVipDeviceTest, VivVipRegistrationTest (single-threaded,
`tests/KernelStubs.cpp`) and VivVipRegistrationThreadTest (`tests/HostThreads.cpp`: the watchdog thread and four threads using the unit at
once). The threaded test was also run under TSan, clean (in `build/hosttmp/VivVip/tsan`, with the test's sources from
`scripts/driver_units.py test-command VivVipRegistrationThreadTest` and `g++ -std=c++20 -O1 -g -fsanitize=thread -I src ... -pthread`).
The NN and TP core models, the board, the stream executor and the coefficient decoders validate the unit against the document's reading
of the hardware, not against hardware.

On a board, look first at the driver's status line, `running: C7 NN v7, 8 NN cores, 4 TP cores, MMUv2 secure, interrupts` (the
database entry, NN version and core counts it took). A refusal names the step: `not in the NPU database` (identity not in table 1:
compare `CHIP_MODEL`, `CHIP_REV`, `CHIP_PRODUCT_ID`, `CHIP_ECO_ID`, `CHIP_CUSTOMER_ID` with `VipNpu.Chips.md`), `NN v6 not supported`,
`GC core did not start: ...` or `power-up failed (...)`. After the first inferences, `VivVipNpu::hardware_runs()`, `failed_jobs()`,
`last_failure()` (status, MMU fault codes and the owner of the faulting buffer, AXI status) and `last_refusal()` say whether the
NN and TP jobs ran in hardware and why not; `VivVipDevice::statistics()` counts runs, faults, hangs and timeouts.
