# Intel Gen7 / Gen7.5 (Ivy Bridge, Bay Trail, Haswell): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell` (manifest `Driver.unit`, name `IntelGen7`, namespace
`hardware::intel_gen7`) is the wave 2 family unit for the integrated graphics of Ivy Bridge, Bay Trail (Valleyview) and Haswell. It is
built for the x86-64 kernel only (`arch: x86_64`: these GPUs exist only inside Intel x86 processors). It is written from
[docs/Hardware/Intel/Gen7IvyBridgeHaswell.md](../../Intel/Gen7IvyBridgeHaswell.md) and its companions, on top of the wave 1 units
MemoryAndSubmission (`hardware::intel_mem`: forcewake, GGTT, aliasing PPGTT, ring engines, interrupts, RC6, RPS, reset, the command
parser and the i915 interface), DisplayLegacy (`hardware::intel_display_legacy`: the display engine and the IOSF sideband) and
ExecutionUnitIsa (`hardware::intel_eu`: the shader encoder). Gen6SandyBridge is a "(doc)" dependency: nothing is taken from its folder.
**It has never run on hardware**, and no QEMU machine has one of these GPUs: everything is checked against register models written from
the document.

The checklist below is the plan, in bring-up order; ticked items are implemented and tested. Passes 1 and 2 did B1, A1 to A3, C1 to C5,
D1 to D3, E1, E3 to E5, F1 to F3, F5, F6, F10 and G1. Pass 3 added G2 and G3 (PIPELINE_SELECT with the Ivy Bridge / Bay Trail dummy
primitive, STATE_BASE_ADDRESS with its end-of-pipe syncs, the context start-up state: `IntelGen7State`), G4 (the L3 configuration choice,
register values and programming sequence: `IntelGen7L3`), G5 (the URB and push-constant allocation: `IntelGen7Urb`) and J3 (L3 parity:
procedure, remap tables, reload after reset, Haswell injection: `IntelGen7Parity`). Pass 4 added J1 and J2 (the interrupt tree:
`IntelGen7Interrupts`), J4 (error capture: `IntelGen7ErrorState`), K1 (stop ring and GDRST reset with the recovery order:
`IntelGen7Reset`), F9 (completion: `IntelGen7Completion`), F7 (the residual-clear batch: `IntelGen7ResidualClear`) and F4 (request
construction: `IntelGen7Requests`). Pass 5 added K6 (Bay Trail CCK clocks: `IntelGen7Clocks`), K4 (RPS for the three chips:
`IntelGen7Rps`), K3 (RC6 on the wave 1 programming with park / unpark and the residency sum: `IntelGen7Rc6`), D6 (power-up order and
undo: `IntelGen7Power`), K8 (software counters: `IntelGen7Pmu`), M1 (i915 facts: `IntelGen7I915`) and K5 (Bay Trail S0ix with the
generated save list: `IntelGen7S0ix`). Pass 6 added I1 (the blitter commands, BCS_SWCTRL and the overlapping-copy order:
`IntelGen7Blitter`), G9 (surface layout: `IntelGen7Surface`), G10 (compute dispatch with the indirect predicate: `IntelGen7Compute`) and G11 (occlusion, timestamp, pipeline
statistics and stream-output queries: `IntelGen7Query`), generated the blitter opcode table and the statistics registers into
`IntelGen7DocTables.hpp`, and corrected `compute_threads()` to count the subslices of every slice (Haswell GT3: 280, not 140). The unit
has no registration function yet (it is added with N1); its check passes.

Review after pass 6: the check passes clean (31 sources, 0 warnings, 30 tests). About 90 constants and sequence steps were compared
with the document: the blitter DW0 flags, BR13, BCS_SWCTRL and the XY layouts of section 13; the statistics, SO and MI_PREDICATE
registers and MI_STORE_REGISTER_MEM; the MEDIA_VFE_STATE scratch encodings; the L3 register fields and credit defaults; the GGTT
entry formats; the interrupt registers and bits of section 14; GDRST bits and the stop-ring steps; the 13 standard sample positions;
the alignment table. No differences were found. `IntelGen7Unclaimed::read_and_clear` gained `[[nodiscard]]`. The unit is not
complete: B2, B3, D4, D5, E2, F8, G6 to G8, G12, G13, H1, I2 to I4, K2, K7 and N1 below are still open. They are implementable,
not gaps with an outside cause.

Wave 2 review, implementation pass 1 (the reviewer's open items, in dependency order): B2 and B3 (the MediaCommands, Video and
PerfCounters companions generated into `IntelGen7MediaLayouts.hpp`, `IntelGen7VideoTables.hpp` and `IntelGen7OaMetrics.hpp`;
IntelGen7TablesTest), E2 (the unit's own aliasing and per-process PPGTTs with the scratch table: `IntelGen7Ppgtt`), F8 (batch
selection, scanning with the shadow and trampoline, SECURE / SOL reset / 256 KiB rules, the parser tables cross-checked:
`IntelGen7BatchScan`), D4 (the GT hooks and the Gen7 ring bring-up: `IntelGen7Gt`) and D5 (the default render context:
`IntelGen7DefaultContext`). Still open: G6 to G8, G12, G13, H1, I2 to I4, K2, K7 and N1.

Wave 2 review, implementation pass 2: K2 (hang detection, blame, banning and the hang report with its memory copies:
`IntelGen7Hang`), G7 (depth, stencil and HiZ binding and the three HiZ operations: `IntelGen7Depth`) and G8 (fast colour clear, MCS
and resolve: `IntelGen7FastClear`), both drawn through the shared rectangle draw `IntelGen7RectDraw`, which also covers part of G6
(constant slots per generation, the GS enable change on Ivy Bridge GT2, the VS-state workaround, the SF depth format, the vertex
buffer padding). Still open: G6 (the rest), G12, G13, H1, I2 to I4, K7 and N1.

Wave 2 review, implementation pass 3: K7 (the Haswell OA unit: configuration lists checked against the i915 ranges and run as
MI_LOAD_REGISTER_IMM on the render ring, the 16 MiB stream with its clock gates, pointers, stable-tail reading, overflow restart,
sticky report-lost bit and 50 ms disable, the A45_B8_C8 accumulation and the equation evaluator over all six generated sets:
`IntelGen7Oa`, IntelGen7OaTest) and the rest of G6 (primitive restart per generation, vertex buffers, the Ivy Bridge / Bay Trail
vertex fix-ups, the GS reorder bit, the sampler and border-colour rules, texture swizzle, the PS side-effect bits, stream-output
offsets and SO_DECL_LIST, indirect draws with draw-count predication, the end of a batch: `IntelGen7Draw`, IntelGen7DrawTest).
Still open: G12, G13, H1, I2 to I4 and N1.

Wave 2 review, implementation pass 4: N1 (the device that assembles the GT from every part: `IntelGen7Device`; the driver instance
with BAR sizing and mapping, the command register, DMA ownership, the CPU frequency from CPUID, MSI or polling, the deferred work and
the 5 ms periodic thread: `IntelGen7Instance`; the PCI matches of section 1 and the factory: `IntelGen7Registration`, so the manifest
now names `register_intel_gen7`). IntelGen7DeviceTest runs the whole instance on a board model (`tests/FakeIntelGen7Board.hpp`: the
configuration space, BAR 0 with forcewake, pcode or the IOSF mailbox, the GGTT window, and a command streamer per engine that executes
the rings): start on Ivy Bridge, Bay Trail and Haswell, a request on every engine, parking, suspend / resume, MSI, a hung batch found
and reset by the heartbeat, every allocation of start() failing in turn with nothing left behind. Still open: G12, G13, H1, I2 to I4
(`display()`, `graphics_device()` and `video_codec()` return null until they exist).

Wave 2 implementation pass 3 (of 6): G12 (the per-stage state, pointer, constant and dynamic-state encoders over the generated
layouts: `IntelGen7StageState`, IntelGen7StageStateTest). Still open: G13, H1, I2 to I4.

Wave 2 implementation pass 4 (of 6): I4 (the Haswell VEBOX commands, state tables and per-stream frame sequence: `IntelGen7Vebox`,
IntelGen7VeboxTest with the VEBOX model). The check passes clean (46 sources, 0 warnings). Still open: G13, H1, I2 and I3.

Wave 2 implementation pass 5 (of 6): the batch half of I2 (`IntelGen7Mfx`, IntelGen7MfxTest): the command form of each chip and
stepping (Haswell before B0 with the short buffer-address forms), the scratch sizes of section 2 for all four codecs, the common MFX
commands in both forms, and the complete decode batches of AVC (Video companion section 3, phantom head and tail, rule 8), MPEG-2
(section 4: reference slots, field-row workaround, the slice-length rule of each chip) and JPEG (section 6 with the workaround
picture), each validated whole before anything is written. I2 stays open: VC-1's batch (its picture-state derivation is not in the
document, Video companion section 10), the stream parsers / DPB / session layer behind `IVideoDecoder`, the submission on the BSD
ring and `video_codec()` are not written yet. The check passes clean (47 sources, 0 warnings). Still open: G13, H1, I2 (the rest)
and I3.

Wave 2 implementation pass 6 (of 6): H1 (the display through DisplayLegacy: `IntelGen7Display`, IntelGen7DisplayTest on
DisplayLegacy's machine model; the interrupt tree handed between the GT and the display: `IntelGen7Interrupts::give_tree_to_display` /
`take_tree_back`, `IntelGen7Device::attach_display` / `detach_display` / `release_display_tree` / `allocate_scanout`, with tests in
IntelGen7InterruptsTest and IntelGen7DeviceTest; `IntelGen7Instance::display()`). The check passes clean (48 sources, 0 warnings, 45
tests). Still open: G13, I2 (the rest) and I3, which were not reached in the six passes (no outside cause).

Wave 2, second round, implementation pass 1 (of 6): G13 (the 3D device: `IntelGen7Frame`, the batch of one render pass built from the
unit's encoders around kernels of the ExecutionUnitIsa back end, and `IntelGen7GraphicsDevice`, `graphics::IGraphicsDevice` on the
device's own PPGTT, context image and privileged start-up batch; `IntelGen7Instance::graphics_device()`; IntelGen7GraphicsDeviceTest).
The manifest now needs the EuIsa unit. The check passes clean (50 sources, 0 warnings, 46 tests). Still open: I2 (the rest) and
I3, not reached in this pass (no outside cause).

Wave 2, second round, implementation pass 2 (of 6): the session layer of I2 for MPEG-2. `IntelGen7VideoEngine` (the sessions' own
PPGTT and address allocator, page-aligned buffers mapped there, the picture batch submitted as a non-privileged PPGTT batch on the video
ring and waited for, the Y-tiled NV12 layout of rules 4 to 6 with the CPU's detile / tile walk and the bit-6 swizzle of section 9),
`IntelGen7Mpeg2Decoder` (`IVideoDecoder` over the CPU decoder's `mpeg2::IOffload`: per picture the slices into the bitstream buffer,
`build_mpeg2_decode()`, the run on the BSD ring, the field or frame read back into the CPU decoder's picture; sequences the engine
cannot take go to the CPU) and `IntelGen7VideoDevice` (`IVideoCodecDevice`; `IntelGen7Instance::video_codec()`, suspended and resumed
with the 3D device, stopped before the GT; a session may outlive it). IntelGen7VideoTest runs 14 conformance streams (frames, fields of
both parities, matrices, odd sizes) through the instance on Ivy Bridge, Bay Trail and both Haswell command forms, and swizzled, against
an MFX stand-in on the board model (`FakeIntelGen7Board::on_batch`), plus a hung batch, suspension, a session outliving the instance
and every allocation failing in turn. Still open: I2 (VC-1, AVC and JPEG sessions, the VEBOX wiring) and I3, not reached in this pass
(no outside cause).

Wave 2, second round, implementation pass 3 (of 6): the AVC session of I2. `IntelGen7AvcDecoder` (`IVideoDecoder`, H.264): the CPU
decoder's stream parser (`H264StreamParser`) and decoded picture buffer (`h264::Dpb`) over the unit's own surfaces; per DPB slot an NV12
surface and the direct MV buffers of section 2 (Ivy Bridge / Bay Trail: a top and a bottom buffer, the bottom one used for a field-coded
picture or without direct_8x8_inference; Haswell: one), frame-store slots that stay with a reference while it is one (step 2), the
"non-existing" frames of a gap in frame_num (the previous reference's samples, as the CPU decoder), field pictures, MBAFF, long-term
references, explicit weights, the scaling lists in force; `IntelGen7VideoDevice` now serves H.264. IntelGen7AvcTest runs 20 conformance
streams (CAVLC, CABAC, B pyramids, matrices, long-term, MMCO, PAFF, MBAFF, PAFF+MBAFF, monochrome, PCM, constrained intra, POC types 1
and 2) on Ivy Bridge, Bay Trail and both Haswell forms, two swizzled and two with gaps in frame_num, against an MFX stand-in that checks
every command against its own parse and decodes through the CPU decoder the DXVA way (surfaces as keys, frame stores as references) with
the reference lists compared entry for entry: the frames come out identical to the CPU decoder's. Still open: I2 (VC-1 batch and session,
JPEG session, the VEBOX wiring) and I3, not reached in this pass (no outside cause).

Wave 2, second round, implementation pass 4 (of 6): the JPEG session of I2. `gen7_parse_jpeg` (`IntelGen7JpegParse`: the markers of a
Motion JPEG packet, Annex K.3 tables when there is no DHT, the engine's two Huffman slots and per-component QM tables, the scan's bytes,
every refusal named) and `IntelGen7JpegDecoder` (`IVideoDecoder`, Motion JPEG: the file into the bitstream buffer, the workaround
picture and the JPEG picture from `build_jpeg_decode()` into a planar Y-tiled surface (`gen7_jpeg_layout`), the planes read back and
converted to the session's format; the CPU decoder for the files the engine is not given and for pictures whose batch failed);
`IntelGen7VideoDevice` now serves Motion JPEG. IntelGen7JpegTest (14 pictures written by `tests/data/IntelGen7/make_jpeg.py`: 4:2:0,
odd sizes, 4:2:2 with two and four luma blocks, 4:1:1, grey, restart markers, optimized tables, no DHT, 640 x 352, and 4:4:4, 4:2:2
vertical and progressive for the CPU) on Ivy Bridge, Bay Trail and both Haswell forms, two swizzled, against an MFX stand-in that
decodes the scan itself from the batch's commands: the session's pictures equal the stand-in's planes exactly and the CPU decoder's
within 1 in luma. The VEBOX wiring is recorded as an open gap (no upper interface takes processing requests: R15). Still open: I2
(VC-1 batch and session) and I3, not reached in this pass (no outside cause).

Wave 2, second round, implementation pass 5 (of 6): VC-1, the last part of I2. `IntelGen7Mfx` builds MFD_VC1_LONG_PIC_STATE,
VC1_PRED_PIPE_STATE, VC1_DIRECTMODE_STATE (3 dwords, 7 on Haswell B0+) and MFD_VC1_BSD_OBJECT, the per-surface records of step 4
(field picture types, frame coding mode, up to two intensity compensations per field, recorded on the field a picture reads), the
bit plane buffer of step 2, the reference slots of step 3 and the batch of section 5 (`build_vc1_decode`, validated whole first);
`vc1_engine_unit()` gives the engine each unit from its first macroblock's byte on. `IntelGen7Vc1Decoder` (`IVideoDecoder`, VC-1)
over the CPU decoder's offload interface (`vc1::IOffload`): Simple, Main and Advanced progressive sequences on the engine, the picture
state derived from the headers (`gen7_vc1_picture()`), the CPU decoder's bit planes repacked, a B picture reading the direct vectors
its backward P picture wrote, intensity compensation from the surface records; skipped pictures copy their reference's surface;
interlaced and range-reduced sequences stay on the CPU (outside cause: R16). `IntelGen7VideoDevice` now serves VC-1. IntelGen7Vc1Test:
19 streams on Ivy Bridge and Haswell B0+, four on Bay Trail and Haswell before B0, two swizzled, against an MFX stand-in written from
the companions (every command field, the bit plane nibbles, the references by their contents, the compensation, the direct MV
buffers, each unit read as the engine reads it): the frames come out identical to the CPU decoder's; five streams on the CPU; the
derivation on made-up headers; a hung batch, suspension, the instance stopping under an open session, every allocation failing in
turn. A fuzz test of the unit bytes showed the companion's header-count rule failing where a run of zeros crosses the first macroblock
byte (recorded as a gap; the unit re-escapes from that byte instead). I2 is done. The check passes clean (57 sources, 0 warnings,
50 tests). Still open: I3, not reached in this pass (no
outside cause).

Wave 2, second round, implementation pass 6 (of 6): the packing (PAK) half of I3. `IntelGen7Mfc` builds the two AVC encode batches of
Video companion section 7 steps 2 and 3 with the command values of the Gen6 encoder the Gen7 code shares (Gen6SandyBridge.Video.md
sections 5.2 to 5.4): PIPE_MODE_SELECT for encode, PIPE_BUF_ADDR_STATE with the reconstructed picture, source, stream-out and
macroblock status buffers in both forms, IND_OBJ_BASE_ADDR_STATE with the MV object and the PAK-BSE range in both forms, AVC_IMG_STATE
in its encode form, the flat QM and FQM states, AVC_DIRECTMODE_STATE, AVC_REF_IDX_STATE and the jump into the slice batch; per slice
AVC_SLICE_STATE with the insertion flags, the packed headers as MFC_AVC_INSERT_OBJECT, one MFC_AVC_PAK_OBJECT per macroblock (11 / 12
dwords), the step 4 tail with the end marker; the intra / inter choice; the coded size by end-marker search with overflow; MPEG-2's
MFC_MPEG2_SLICEGROUP_STATE. `IntelGen7AvcHeaders` writes the packed SPS, PPS and slice header (unescaped, as the engine takes them) and
the emulation prevention the engine applies. IntelGen7MfcTest checks every dword at the companion's bit positions on all three forms,
every rejection, NoSpace at every smaller room of either writer with nothing written, 3000 randomly broken jobs, the coded size on 500
escaped random streams, and the headers read back by the CPU decoder's `H264StreamParser` (every field and the slice data's bit
position, five profiles and sizes, every truncation refused). The check passes clean (59 sources, 0 warnings, 51 tests). Still open:
I3's motion estimation on the render engine and the encoder session behind `create_encoder()`, not reached in the six passes (no
outside cause), and MPEG-2's PAK object, whose inline layout is not in the document (open gap).

Wave 2, third round, implementation pass 1 (of 6): I3 step 1, motion estimation on the render engine (`IntelGen7Vme`). Two kernels
written with the ExecutionUnitIsa encoder (an intra kernel and an inter kernel; on Ivy Bridge and Bay Trail the Gen7 intra and mixed
VME messages with the QP look-up index of Media 3.1 in the descriptor, on Haswell IME on the VME and SIC on the CRE with the cost table
and search path from the CURBE), each reading the neighbour pixels of Media 3.5 with media block reads (the top row, the left column, on
Haswell the chroma neighbours) and writing its 16- or 160-byte record with media block writes. `build_vme_batch` fills the state block
(binding table: the source and references as VME surfaces, the record buffer, the source as a media surface; two interface
descriptors; the CURBE; the VME state of 8 x 32 dwords on Gen7), the second-level batch of W x H MEDIA_OBJECTs of 64 bytes with the
per-macroblock inline data plus the end entry, and the first-level batch (PIPELINE_SELECT media, STATE_BASE_ADDRESS, MEDIA_VFE_STATE
with 60 threads and 16 URB entries of 59 rows, MEDIA_CURBE_LOAD, MEDIA_INTERFACE_DESCRIPTOR_LOAD, the jump), validated whole before
a dword is written. `vme_macroblock` turns a record into an `AvcPakMacroblock` (the intra modes, or the inter mode with the record's
32 vectors, choosing by `avc_pak_choose_intra`). IntelGen7VmeTest checks the constants at the document's positions, every dword of the
batch, the descriptors, binding table and surface states on all three chips, then decodes the kernels from their binary and runs
them per MEDIA_OBJECT on a media-pipeline and VME model of its own (tests/FakeIntelGen7Eu.hpp, written from the Media and Vme
companions), which checks each message against the pictures; I and P pictures, Y-tiled with and without the bit-6 swizzle, odd sizes,
slices; the vectors found against a shifted reference; every refusal, NoSpace with nothing written. Then the encoder session,
`IntelGen7AvcEncoder` behind `IntelGen7VideoDevice::create_encoder()` (VME on the render ring in a render context of the session's
own, PAK on the video ring, step 5's re-encode), with IntelGen7AvcEncodeTest decoding its packets with the CPU decoder. I3 is done
for AVC; MPEG-2 encode stays an open gap (no document lays out its PAK object). The check passes clean (61 sources, 0 warnings,
53 tests).

## Checklist

Section numbers are those of the hardware document. An item is ticked only when the document's behaviour for it is implemented in full
and covered by a host test (exact register or command sequences, every timeout, all-ones devices, failure paths).

### B. Generated tables (companions)

- [x] B1 `generate_tables.py`: `IntelGen7Registers.hpp` (the 209 register offsets of the Registers companion part 1 and the 71 rows of
      the command parser tables of part 2), `IntelGen7Layouts.hpp` (every enumeration, structure, command and register of the Commands
      companion, 1910 fields, per generation), `IntelGen7GoldenState.hpp` (the 240-dword golden batch with its four relocations, the two
      208-dword clear kernels), `IntelGen7Formats.hpp` (the Formats companion), `IntelGen7DocTables.hpp` (the main document's PCI IDs,
      execution resources, residual-clear parameters, L3 configurations, URB limits, the 65-register Bay Trail S0ix save list, the 17
      blitter commands of section 13 and the 12 pipeline-statistics registers of section 5). Each table is checked by the script (counts,
      order, the Haswell ID rule, the golden batch's stated length and relocations).
- [x] B2 MediaCommands companion (MFX layouts) and the generated part of the Video companion (VEBOX state), for I2 to I4.
      Done: `IntelGen7MediaLayouts.hpp` (53 commands and inline structures, 845 fields; namespaces `media::gen7` / `media::gen75`, the
      definitions both share in `media::common`; fields wider than 255 bits as dword groups), `IntelGen7VideoTables.hpp` (the three
      VEBOX command headers, the 14 surface formats, the DN/DI fields and defaults, the IECP block offsets with the ACE, TCC and AOI
      values, the STD/STE fields and defaults, the four STE curves). The script checks the counts, that every default dword is covered
      by its fields, and the block offsets. IntelGen7TablesTest rebuilds default dwords from their fields by hand.
- [x] B3 PerfCounters companion (the six Haswell OA metric sets), for K7.
      Done: `IntelGen7OaMetrics.hpp` (per set the NOA and OA register programming and the counters with their RPN equations, units,
      semantics, maxima and availability); IntelGen7TablesTest. The companion's prose says SamplerBalance names its clock counter
      `GpuClocks`; its table says `GpuCoreClocks` (the table is generated).

### A. Identification and resources (1, 3, 4)

- [x] A1 PCI match: every device ID of section 1 (Haswell's SDV and CRW sets by the low-nibble rule, Mesa's two extra Bay Trail IDs),
      family, tier and package (ULT, ULX by low nibble 0xe, SDV, CRW), the Quanta 0x016a / 0x152d:0x8990 board without display outputs
      matched before the table; class 0x0300 or 0x0380, vendor 0x8086, bus 0 device 2 function 0 (`IntelGen7Platform`).
- [x] A2 Per-chip facts: the feature summary of section 1 (engines, LLC, GGTT coherence, RC6 states, L3 parity slices), execution
      resources (3), the timestamp frequency, fence count (9), push-constant space, URB limits, residual-clear parameters, L3 squash
      credit defaults, the `intel_mem::IntelMemDevice` and engine set for the wave 1 unit, the DMA address width (39 bits on Haswell,
      section 9 decision).
- [x] A3 Bus resources (4): BAR 0 and BAR 2 mapping through the bind context, GMCH control and BSM through `IntelMemStolen`, the
      reserved part of stolen memory for each chip (bit 5 size on Ivy Bridge / Haswell, the last 1 MiB on Bay Trail), eDRAM detection
      from `HSW_EDRAM_CAP`. Test: sizes against a model of the configuration space.
      Done: `IntelGen7PciConfig`, `size_bar`, `decode_gmch`, `probe_resources` (`IntelGen7Resources`). The mapping of the sized BARs through the bind context is N1's `start()`.

### C. Access patterns (6)

- [x] C1 Forcewake, GT FIFO and masked writes through `IntelMemUncore` for the three chips (the Ivy Bridge MT probe is the wave 1
      unit's); the "RING_TAIL reads back only with forcewake" and thread-status tests of checklist item 2 against the GT model.
      Done: IntelGen7ForcewakeTest (wave 1 forcewake and uncore over the serialized BAR; differences R4, R5).
- [x] C2 Unclaimed-register detection: Haswell `FPGA_DBG` bit 31, Bay Trail `CLAIM_ER` (clear at start, check after a burst, count)
      (`IntelGen7Unclaimed`).
- [x] C3 Pcode mailbox commands of section 6 (0x08, 0x09, 0x0c, 0x1a) and their Gen7 completion codes through `IntelMemPcode`.
      Done: `IntelGen7Pcode` (commands, Gen7 codes, the section 15 ring / IA table with its rounding); IntelGen7PcodeTest.
- [x] C4 Bay Trail IOSF sideband: `IIntelMemSideband` over `intel_display_legacy::Sideband` (Punit, NC, CCK), with the C-state guard
      the transport takes (`IntelGen7Sideband`).
- [x] C5 The Gen7 concurrent-MMIO quirk (16, 15): every register read of the unit, the sampler's included, under one lock.
      Done: `IntelGen7SerializedBar` (one lock for every access; `try_` forms for the interrupt routine, which defers its work when the lock is held).

### D. Initialization (7)

- [x] D1 Clock gating and platform chicken bits (7 step 6) for each chip, the `MCH_SSKPD` check, GT hardware setup (7 step 7: eDRAM
      `HSW_IDICR`, `HSW_MI_PREDICATE_RESULT_2`, bit-6 swizzle enable), the GT workarounds of section 16 (`IntelGen7Workarounds`).
- [x] D2 PPGTT enable (7 step 8) through `IntelMemAliasingPpgtt`: check its `GAC_ECO_BITS` / `GAM_ECOCHK` values against section 7 and
      the Haswell entry form (0x7f0) against section 9; write integration requests for any difference.
      Done: checked in IntelGen7MemoryTest; differences R2, R3.
- [x] D3 Engine workarounds (16, render engine MMIO) and the context workarounds as one `MI_LOAD_REGISTER_IMM` (16).
- [x] D4 `IIntelMemGtHooks` for Gen7 over `IntelMemGt`: engines (status page and ring of the four engines through
      `IntelMemRingEngine`), workarounds, the default render context (D5); the order of section 7 and its undo.
      Done: `IntelGen7Gt` (`IntelGen7GtHooks`: start_engines = steps 6, 7, 8 with the PPGTT made once and kept over suspend, then
      step 9's ring bring-up of each engine; apply_workarounds = the engine workarounds, plus step 10 on resume; create_golden_contexts
      = steps 10 and 11 through `IIntelGen7GtStages`; stop_engines in reverse order; each hook undoes its own part on failure;
      `reinit_gt` / `restart_engine` for the reset hooks of K1). The rings are this unit's `IntelGen7Rings` (the 11 steps of section 10
      exactly), not `IntelMemRingEngine`, whose Gen7 path differs (R10). IntelGen7GtTest (every engine of every chip, the dropped HEAD
      write, timeouts, an access failing at every point, suspend / resume).
- [x] D5 Default render context (7 step 11): image size (`GEN7_CXT_SIZE` or 17 pages), recording with the context workarounds and the
      golden batch (relocated), the switch away that saves it, the kept copy every context starts from.
      Done: `IntelGen7DefaultContext` (size, `write_golden_batch`, the recording, the kept copy, `fill_new_image`; GGTT objects and the
      render ring through interfaces the registration provides); IntelGen7DefaultContextTest.
- [x] D6 Power-up (7 step 12): RC6 and RPS through the wave 1 unit with the Gen7 values, the ring/IA frequency table.
      Done: `IntelGen7Power` (Bay Trail clocks first, RC6, RPS limits and enable, the ring / IA table from DCLK, the RPS events to the
      interrupt code; RC6 switched off again when RPS fails; park / unpark in their orders; power_down); IntelGen7PowerTest. RPS is the
      unit's own `IntelGen7Rps` (R9), RC6 the wave 1 programming.

### E. Memory (9)

- [x] E1 GGTT entries for the three chips (wave 1 encoders checked against section 9), scratch fill, the Bay Trail flush.
      Done: `IntelGen7Memory` (`encode_pte`, `decode_pte`, scratch entries); wave 1 compared, difference R1.
- [x] E2 Aliasing PPGTT and per-process PPGTTs (one directory of 512 GGTT slots each), the scratch table.
      Done: `IntelGen7Ppgtt` (the 2 GiB space on `driver::PageTableBuilder`, directory in 512 GGTT slots from a 64 KiB-aligned GGTT
      allocation through `IntelGen7GgttDirectorySlots`, only changed PDEs written (read back and flushed by `IntelMemGgtt::bind_raw`),
      PTEs from `encode_pte` with `ppgtt = true` (Haswell eDRAM below 8, Bay Trail read-only bit), the shared scratch page and table
      (`IntelGen7PpgttScratch`, read-only on Bay Trail), a generation counter for address-space switches; the enable values of 7 step 8
      and the per-engine directory load). Replaces wave 1's `IntelMemAliasingPpgtt` on Gen7 (R2, R3). IntelGen7PpgttTest (the
      hardware's walk from the slots, the real GGTT, every allocation failure, six threads).
- [x] E3 Fence registers (wave 1) with the Gen7 counts and pitch rules; rewritten after reset and resume.
      Done: wave 1 `IntelMemFences` checked in IntelGen7MemoryTest (count 16, 0x100000 + 8n, pitch limit, write order, restore).
- [x] E4 MOCS values per chip (section 9) for the state the unit emits.
      Done: `mocs()` in `IntelGen7Memory`.
- [x] E5 Stolen-memory allocator honouring the reserved range; the Bay Trail 24 KiB power context.
      Done: `IntelGen7Stolen` (reserved range never handed out, firmware ranges, VLV_PCBR) with IntelGen7StolenTest (8 threads).

### F. Submission (10)

- [x] F1 Flush and invalidate: the render `PIPE_CONTROL` flush, the stall-then-invalidate pair and the combined form, `MI_FLUSH_DW`
      on the other engines (video invalidate bit 7) (`IntelGen7Commands`).
- [x] F2 Breadcrumbs: render (`PIPE_CONTROL` to status page + 0x100, user interrupt), others (`MI_FLUSH_DW` store, the 32 repeated
      stores, the final flush, user interrupt).
- [x] F3 `MI_BATCH_BUFFER_START` per chip (privileged, PPGTT and non-secure; Haswell's bits 8 and 13), batch end and padding.
- [x] F4 Request construction on the ring (`IntelMemRing`): invalidate, address-space switch, render context switch, SOL reset,
      batch start(s) (with the parser's shadow and trampoline), flush, breadcrumb; completion by status-page sequence number.
      Done: `IntelGen7Requests` (staged, one ring reservation, the residual clear before the switch, payload span and its blanking for
      hang recovery); IntelGen7RequestsTest. Which batch addresses are started (the parser's shadow and trampoline) is F8's choice;
      completion is F9.
- [x] F5 Address-space switch from the ring (directory reload, the serializing `MI_STORE_REGISTER_MEM`, TLB invalidate).
- [x] F6 Render context switch: arbitration off, Haswell PSMI bracket, optional forced reload, `MI_SET_CONTEXT` with save/restore or
      restore-inhibit, the serializing store, arbitration on, the L3 remap loads.
- [x] F7 Residual-clear batch (10): layout, surface state, binding table, interface descriptor, the command stream with the clear
      kernel of the chip, run after switching to the kernel context.
      Done: `IntelGen7ResidualClear` (`residual_clear_layout`, `build_residual_clear`), the ring side in `IntelGen7Requests`;
      IntelGen7ResidualClearTest (all six chips, the stream walked command by command).
- [x] F8 Batch scanning: the wave 1 parser for the Gen7 engines (cross-checked with the generated part 2 tables), the parser version,
      the shadow and trampoline submission; I915_EXEC_SECURE and SOL-reset rules; relocated batches at or above 256 KiB.
      Done: `IntelGen7BatchScan` (`plan_batch`, `scan_batch`, `emit_batch`, `parser_table_mismatches`: all 71 rows agree both ways);
      the Haswell trampoline is rewritten to bit 13 alone (R11). The parser version (10) is wave 1's `command_parser_version`, reported
      by M1. IntelGen7BatchScanTest (4000 bit-flipped and truncated batches per chip).
- [x] F9 Per-engine completion: fence timeline, waiters through the user interrupt, polling without interrupts.
      Done: `IntelGen7Completion` (64-bit `driver::FenceTimeline` per engine widened from the 32-bit status-page seqno, waits in slices
      with the user interrupt unmasked only while waiting, the re-read after unmasking, lost-interrupt recovery, polling fallback);
      IntelGen7CompletionTest (threads, TSan clean).
- [x] F10 The Gen7 SOL reset (`MI_LOAD_REGISTER_IMM` of the four `GEN7_SO_WRITE_OFFSET` registers, then `MI_NOOP`).

### G. Rendering and compute state (11)

- [x] G1 The `PIPE_CONTROL` rule function of section 11 (every row of its table; the Ivy Bridge / Bay Trail fourth-command CS stall;
      the stall before a TLB invalidate) (`IntelGen7PipeControl`).
- [x] G2 Context start-up state, `PIPELINE_SELECT` rules (flush, invalidate, the Ivy Bridge / Bay Trail dummy primitive).
      Done: `IntelGen7StateEmitter::pipeline_select` / `context_startup` (the seven steps, compute-only form); IntelGen7StateTest.
- [x] G3 `STATE_BASE_ADDRESS` with its end-of-pipe syncs and the pointer re-emission rules.
      Done: `IntelGen7StateEmitter::state_base_address` raises `dirty::kBindingTables` / `kDynamicPointers` for the encoders (G12).
- [x] G4 L3 configuration: the weight-vector choice over the generated tables, `L3SQCREG1` / `L3CNTLREG2` / `L3CNTLREG3` values, the
      Haswell atomics registers, the programming sequence.
      Done: `IntelGen7L3` (exact integer choice, checked against a floating-point reference over 9000 weight vectors); IntelGen7L3Test.
- [x] G5 URB and push-constant allocation (the algorithm of section 11 with the per-chip limits), with the Ivy Bridge PIPE_CONTROLs.
      Done: `IntelGen7Urb` (steps 1 to 8, the default push split, the VS-state workaround for G6/G12); IntelGen7UrbTest.
- [x] G6 Draw-time rules (constants slots, primitive restart, vertex padding, vertex fix-ups, GS enable change, SF depth format,
      samplers, texture swizzle, PS without render targets, stream output, indirect draws, end of batch).
      Done: `IntelGen7RectDraw` (`encode_constants`: Ivy Bridge slots from 0, Haswell from the highest, the 64-unit sum; the GT2 CS stall
      on a GS enable change; the VS-state workaround; the SF depth format, D16 without a depth buffer), tested in IntelGen7DepthTest, and
      `IntelGen7Draw` (`emit_index_buffer`: the Ivy Bridge / Bay Trail cut-index bit for the all-ones index only, software restart
      reported otherwise, Haswell 3DSTATE_VF with any cut index; `emit_vertex_buffers` with the inclusive end and
      `vertex_buffer_allocation` with Ivy Bridge's 2 bytes; `vertex_fetch` / `encode_vertex_element`: the 2_10_10_10 formats as
      R10G10B10A2_UINT with the conversion and B/R swap the shader applies, three-component 8/16-bit integers as four components with
      STORE_1_INT; `gs_reorder_bit`; `encode_sampler`: 1D T wrap, cube CUBE or CLAMP on all three before Haswell, CLAMP for integer cubes,
      the border colour alignment; `encode_border_color`: 4-dword float form, Haswell's 20-dword form with the per-channel-size integer
      layout, missing channels 0 and alpha 1; `apply_texture_swizzle`; `wm_side_effect_bits`: PSEXEC / PREPS and Haswell PS UAV only;
      `emit_so_offsets_load/save/set`, `emit_so_decl_list` interleaved with hole padding; `emit_indirect_draw` (the 3DPRIM registers by
      MI_LOAD_REGISTER_MEM, the indirect bit) and `emit_draw_count_predicate` (MI_PREDICATE equality chain, no MI_MATH before Haswell);
      `emit_end_of_batch` with Haswell's CC_STATE_POINTERS workaround). IntelGen7DrawTest (field positions from the Commands companion,
      the predication run on an MI_PREDICATE model for counts 0 to 6 and 2^32 - 1, every emitter all-or-nothing at every room size).
- [x] G7 Depth, stencil and HiZ binding, the three HiZ operations.
      Done: `IntelGen7Depth` (the HiZ layout, the clear value in the buffer's format, the binding group with its three PIPE_CONTROLs and
      Haswell's stencil enable, null buffers, the depth clear / depth resolve / HiZ resolve states and rectangles, the operations as
      rectangle draws with the closing depth flush, `IntelGen7HizState` saying which resolve a use needs) and `IntelGen7RectDraw`;
      IntelGen7DepthTest (every field from the Commands companion's bit positions, the clear value against a double reference over
      400000 values, all-or-nothing writes at every writer size, both generations).
- [x] G8 Fast colour clear and MCS (single and multisampled), resolve, MCS initial values.
      Done: `IntelGen7FastClear` (the single-sampled block table on X and Y tiles with Haswell's doubled alignment, the multisampled MCS
      at 1 and 4 bytes per pixel, the refusals, RENDER_SURFACE_STATE DW6 and the DW7 clear colour bits, the clear and resolve
      rectangles, the blend state, the fast clear and resolve as rectangle draws with the closing render-target flush,
      `IntelGen7FastClearState`); IntelGen7FastClearTest.
- [x] G9 Surface layout (alignment, QPitch, multisample layouts, sample positions, tiling and size limits).
      Done: `IntelGen7Surface` (`plan_surface`: the alignment table and its RENDER_SURFACE_STATE fields, the valign-2-only formats, the
      2D mip chain, ARYSPC_LOD0 / ARYSPC_FULL, 3D levels in rows of 2^l slices, cubes, compressed blocks, interleaved and array
      multisampling with the forcing rules and the MCS size, the tiling rules, stencil W allocated as Y with the doubled pitch, the
      field limits and 4 GiB; `sample_positions` / `sample_position_words` for 3DSTATE_MULTISAMPLE); IntelGen7SurfaceTest (layouts
      worked out by hand, every rejection, a sweep checking that levels and slices never overlap).
- [x] G10 Compute dispatch (`MEDIA_VFE_STATE`, scratch field per chip, interface descriptors, indirect dispatch).
      Done: `IntelGen7Compute` (`plan_compute`: threads per group, right execution mask, CURBE with Haswell's cross-thread block, the
      scratch field of each chip, SLM; `encode_interface_descriptor` per generation; `emit_compute`: CS stall, MEDIA_VFE_STATE,
      MEDIA_CURBE_LOAD, MEDIA_INTERFACE_DESCRIPTOR_LOAD, the indirect loads and MI_PREDICATE sequence, GPGPU_WALKER);
      IntelGen7ComputeTest (the predicate run on a command-streamer model for every zero / non-zero count combination).
- [x] G11 Queries: pipeline statistics, stream-output counters, timestamps.
      Done: `IntelGen7Query` (occlusion by depth count, timestamp and elapsed time with the 32-bit wrap, the 12 statistics registers,
      SO primitives written / needed and overflow, an availability dword; the room for a whole sequence checked on a copy of the
      PIPE_CONTROL counter); IntelGen7QueryTest (slots written by a render-engine model, both generations).
- [x] G12 State and command encoders over the generated layouts.
      Done: `IntelGen7StageState` (3DSTATE_VS, _HS, _TE, _DS, _GS, _PS with the generation differences of the Commands companion:
      the thread-count widths, Haswell's moved HS exception bit and 13-bit semaphore, the GS control data format moving to DW6, the
      Haswell-only UAV, priority, PS sample mask, SF line stipple, RT-independent rasterization and PS UAV-only fields refused with
      Unsupported elsewhere; the chip thread limits of section 1; sampler count and 3D scratch encodings; the GS reorder bit always set;
      at least one PS dispatch mode; 3DSTATE_STREAMOUT and _SO_BUFFER; 3DSTATE_CLIP, _SF with its depth format, _SBE with the attribute
      overrides, _WM with at most one HiZ operation, Haswell's _RAST_MULTISAMPLE; the per-stage binding table, sampler and constant
      commands and the six state pointers with their alignments and must-be-one bits; SF_CLIP_VIEWPORT, CC_VIEWPORT, SCISSOR_RECT,
      BLEND_STATE entries with the blend-factor enumeration checked, DEPTH_STENCIL_STATE, COLOR_CALC_STATE; 3DSTATE_LINE_STIPPLE with
      its inverse repeat count, _POLY_STIPPLE_PATTERN, _CHROMA_KEY, _MONOFILTER_SIZE, _VF_STATISTICS; `emit_pipeline_pointers`
      re-emits what `IntelGen7StateEmitter`'s dirty bits ask for after STATE_BASE_ADDRESS or a push-constant allocation and cleans
      them, all or nothing). Every encoder fills a whole
      command or nothing (the output is zero on failure); IntelGen7StageStateTest checks the bit positions written from the companion's
      tables on all six chip configurations, every rejection, and a randomized sweep of 4000 VS programs.
- [x] G13 `graphics::IGraphicsDevice` backend with the shader compiler of the ExecutionUnitIsa unit.
      Done: `IntelGen7FrameEncoder` (`IntelGen7Frame`) writes one render pass into a 1 MiB frame buffer (512 KiB batch, 64 KiB surface
      state below the binding-table limit, 448 KiB dynamic state): PIPELINE_SELECT with the Ivy Bridge / Bay Trail dummy primitive,
      STATE_BASE_ADDRESS between its syncs, the URB of section 11's algorithm for the pass's largest vertex entry over the L3
      configuration's URB partition, the push-constant split with its CS stall; the depth binding (a null depth buffer without one);
      the clear as one rectangle draw with the device's constant-colour kernel (colour writes masked off, depth ALWAYS with writes on
      as asked); each draw with its whole state (the Ivy Bridge PIPE_CONTROLs before 3DSTATE_CONSTANT_VS and 3DSTATE_VS, VS with the
      kernel's GRF start and URB read length, HS / TE / DS / GS / SO off, CLIP in D3D mode with the viewport tests, SF with the
      depth format, culling and winding, SBE with one override per fragment input naming the vertex output of the same semantic
      (constant 0 when the vertex shader does not write it, flat inputs constant-interpolated), WM with the kernel's barycentric
      modes, source depth / W, kill and computed depth, PS 16-pixel dispatch from kernel pointer 0 with its GRF start, the absolute
      3DSTATE_CONSTANT_VS / PS ranges in each chip's slots, binding table (entry 0 the target or a null surface, 1 to 7 null, 8 + i
      texture i, Haswell's identity channel selects), samplers with their border colours, MULTISAMPLE 1x, SAMPLE_MASK, the six state
      pointers, DRAWING_RECTANGLE, VERTEX_BUFFERS (slot 0; one more per per-instance step rate; a pitch-0 buffer at the first instance
      for step rate 0; a null buffer when nothing is read), VERTEX_ELEMENTS in the vertex shader's element order with (0, 0, 0, 1) for
      inputs without an attribute and the SGV element's vertex / instance ID, INDEX_BUFFER, 3DPRIMITIVE); the end: a render-target and
      depth flush with CS stall, then the end of a render batch of section 11 (Haswell's COLOR_CALC_STATE workaround included), an
      even number of dwords. A negative viewport height flips the picture. Every step writes all of its commands and states or none.
      `IntelGen7GraphicsDevice`: an IntelGen7Ppgtt of its own (directory slots in the GGTT, a scratch table, addresses from 64 KiB),
      every buffer and image DMA memory mapped there Shared and read / written by the CPU in place; TGSI modules compiled by
      `intel_eu::IntelEuShaderBackend` (Gen7 or Gen7.5 traits, SIMD16 fragment kernels) into a 1 MiB kernel heap with the prefetch
      padding; pipelines checked against the kernels (`frame_check_kernels`: dispatch widths, the payload layout the frame relies
      on, 16 setup inputs, two texture units); a render context image of its own made from the golden image, and a privileged
      start-up batch made once (STATE_SIP, the L3 configuration of the default weights, INSTPM bit 6 on Ivy Bridge / Bay Trail, the
      push-constant split); `submit()` replays the CommandRecorder recording pass by pass, each pass as the start-up batch (GGTT,
      secure) then the frame batch (PPGTT, non-secure) through that context, waited for (`kGdWaitUs`); `present()` copies to the
      instance's display (B8G8R8A8 as it is, R8G8B8A8 with red and blue exchanged). Offered: triangle lists, indexed (16 / 32 bits),
      instanced (kFeatureInstancing), one B8G8R8A8 / R8G8B8A8 target, a D32Float Y-tiled depth target, LEQUAL depth test and write,
      culling, scissors, source-over blending, Float1 to Float4 attributes from slot 0, two 2D textures (one level) with every
      address mode and border colour (kFeatureAddressModes), 128 bytes of push constants, 16 varyings. Refused with a named failure
      (`Gen7GdFailure`, `last_submit_failure()` the line): lines and points, other formats, mipmaps, multisampling, stencil, several
      targets, queries, compute, geometry / tessellation stages, programs that spill (no scratch space is given to the 3D stages),
      other vertex formats; the calls of features not offered that the interface says a device ignores (depth bounds, sample
      positions, view instancing, shading rate) are ignored. The instance makes it after the GT and the display (`set_graphics()`,
      `graphics_error()`), suspends it first and resumes it last (the context image is reloaded with restore inhibit after a resume),
      and destroys it before the GT. IntelGen7GraphicsDeviceTest checks the encoder's commands field by field at the companion's bit
      positions on all three chips with kernels from the back end, the all-or-nothing writes until the batch is full, the device end
      to end on the board model (both batches started, the frame decoded from its memory, the PPGTT translations, the pixel round
      trips) with every refusal, suspend and resume through the instance, and every allocation of `initialize()` and of the create
      calls failing in turn with nothing left behind.

### H. Display (12)

- [x] H1 The display engine of the DisplayLegacy unit for these chips (`display()`), scan-out cache levels (9), the Quanta board's
      missing display.
      Done: `IntelGen7Display` (DisplayLegacy's device for the chip: identify() checked against the chip's platform, detect_pch() for
      Ivy Bridge and Haswell, the unit's serialized BAR as its register space; the scan-out buffer from
      `IntelGen7Device::allocate_scanout`: mappable GGTT, the primary plane's alignment (the IOMMU's when one translates), the
      chip's scan-out level of sections 9 and 12 (uncached; write-through in eDRAM and LLC on Haswell eDRAM parts), linear with a
      64-byte pitch, the zeroed pages cleaned, the CPU view write-combining through the mapper; refusals: the Quanta board
      (NoOutputs), an ID DisplayLegacy does not list (NotIdentified: Mesa's 0x0155 and 0x0157), no PCH, Bay Trail without a shared
      IOSF transport (SharedSideband, see the open gaps), a failed or misaligned allocation, no monitor, the GT refusing the
      attachment). The interrupt tree: after DisplayLegacy installed its interrupts the GT gives it the master enable and the display
      sets (`give_tree_to_display`, a stopped handler pass finished first); its handler (section 14's order, calling
      `gt_interrupt()` at the GT step) runs in the GT's thread half, never in the interrupt routine (DisplayLegacy waits for the
      serialized BAR, which the routine must not: C5), and the routine claims the device's own MSI vector without a register access;
      every path where DisplayLegacy writes DEIER = 0 (a failed bring-up, stop, suspend) gives the tree back (`take_tree_back`: the
      display sets cleared, the master on). `reset()` / `enable()` touch the master and the display sets only while the GT owns
      the tree, so a full GT reset (which does not reset the display, section 15) leaves the display's interrupts alone.
      `IntelGen7Instance`: the display started after the GT and its line (`set_display()`, `display_options()`), `display()`
      returns DisplayLegacy's device, its service after a display event, suspended before the GT and resumed after it, told after a
      full GT reset (the hang tracker's count), stopped before the GT; statuses "running (no display)" / "running (polling, no
      display)" when it was wanted and did not start (`display_error()`). Tests: IntelGen7DisplayTest (the scan-out rule on every
      chip, Ivy Bridge with Panther Point and HDMI, Haswell with Lynx Point and DisplayPort with and without eDRAM, the handler's
      register order and the GT step, suspend / resume / reset / stop, every refusal; a mutation dropping the tree restore is
      caught), IntelGen7InterruptsTest `test_tree_hand_over` (exact writes on Ivy Bridge with a PCH and on Bay Trail, a stopped pass
      finished on hand-over, Dead), IntelGen7DeviceTest `test_display_tree` (the claim without access, the handler from the thread
      half, the GT step alone while detached, Busy, the restore after a failed bring-up).

### I. Other engines (13)

- [x] I1 Blitter: the XY commands, BR13, the rules of section 13 (pitch and alignment limits, 16384-pixel splits, `BCS_SWCTRL` for Y
      tiling with the flush before it, the same-object `XY_SETUP_CLIP_BLT`, the closing flush).
      Done: `IntelGen7Blitter` (XY_COLOR_BLT, XY_SRC_COPY_BLT, XY_SETUP_BLT, XY_SETUP_CLIP_BLT, XY_TEXT_IMMEDIATE_BLT, the 4-dword
      MI_FLUSH_DW; `IntelGen7BlitBatch` fills and copies of any size with each piece's address moved to the piece, 8- and 16-byte
      pixels as 32-bit pixels, overlapping copies cut and ordered); IntelGen7BlitterTest (linear, X and Y tiling x 1, 2, 4, 8, 16
      bytes per pixel run on the blitter model `tests/FakeIntelGen7Blitter.hpp` and compared with a CPU copy; a mutation that drops
      the overlap cut is caught).
- [x] I2 Video decode on the BSD engine (MPEG-2, AVC with phantom slices, VC-1, JPEG with the Ivy Bridge workaround).
      Done so far (pass 5): `IntelGen7Mfx` builds every command and the whole picture batch for AVC, MPEG-2 and JPEG on all
      three command forms (`mfx_form`: Ivy Bridge / Bay Trail, Haswell revision below 2, Haswell B0+), with the section 2 scratch
      sizes of all four codecs (`mfx_scratch_sizes`). AVC: AVC_IMG_STATE (16 / 17 dwords), AVC_DIRECTMODE_STATE in the 69-dword
      form (top and bottom buffer per slot, the top one twice without a bottom) and the 71-dword form, AVC_REF_IDX_STATE entries
      (long term, frame, slot, bottom field, the not-in-DPB entry), AVC_WEIGHTOFFSET_STATE for the lists the slice type and the
      weighting mode need, AVC_SLICE_STATE (SP as P, SI as I, MBAFF doubled rows, the last slice's row H or H / 2, the counts
      forced to 0 when no reference is bound), MFD_AVC_BSD_OBJECT (CABAC byte rounding, fix-prev-MB-skipped), the phantom head and
      tail, the deblocking output choice, the QM states (4x4 always, 8x8 with transform_8x8_mode, flat by default). MPEG-2:
      MPEG2_PIC_STATE with Haswell's concealment-disable bit, the reference slots (P twice, B forward / backward, the bottom-field
      pair without frame_pred_frame_dct, the second field of a P pair), the frame-row detection and halving, Ivy Bridge's stop at
      the next start code against Haswell's whole remaining size, MFD_MPEG2_BSD_OBJECT in both inline layouts, the zigzag-to-raster
      matrices. JPEG: the workaround AVC picture before every JPEG picture, JPEG_PIC_STATE with the block counts of step 4,
      JPEG_HUFF_TABLE_STATE (53 dwords), the per-component QM states, MFD_JPEG_BSD_OBJECT per scan. IntelGen7MfxTest (every
      command's dwords, every rejection, the batches walked command by command for every form, slice type and output choice,
      NoSpace at every smaller room with nothing written, 5000 randomly broken jobs).
      Done in the second round, pass 2: the session layer and MPEG-2. `IntelGen7VideoEngine`: one PPGTT for all sessions (its
      directory in GGTT slots, nothing below 64 KiB), page-aligned DMA buffers mapped LLC-cached / snooped (Gen7Usage::Shared), the
      picture's batch submitted as one non-privileged PPGTT batch on the video ring (rule 1) and waited for (2 s; a hang is reset by
      the GT's heartbeat and the picture reported failed), suspend() waiting for a picture in progress; the NV12 layout of rules 4 to
      6 (pitch in 128-byte tiles, the CbCr plane at the next tile row) and the CPU's detile / tile walk, with the bit-6 swizzle when
      the memory controller swizzles. `IntelGen7Mpeg2Decoder` (`IVideoDecoder`): the CPU decoder (`Mpeg2Decoder`) reads the headers
      and keeps the references and the display order; each picture comes through `mpeg2::IOffload`: the slices with their start
      codes into the bitstream buffer (64 zero bytes after them), the slice positions and macroblock bit offsets from the CPU
      parser, both matrices in force sent every picture, the batch of section 4 from `build_mpeg2_decode()`, the run, the field's
      lines (or the frame) read back into the CPU decoder's picture, whose pool slot is the surface later pictures predict from; a
      reference the engine never decoded refuses the picture (grey, counted). A sequence the engine cannot take (MPEG-1, not 4:2:0,
      beyond 4096, or beyond the 7-bit Ivy Bridge / Bay Trail and 8-bit Haswell position and count fields) or a suspended engine
      is decoded on the CPU, whole sequences at a time. `IntelGen7VideoDevice` (`IVideoCodecDevice`): info() lists the codecs that
      have a session (MPEG-2, accelerated), create_decoder() refuses the others, sizes past 4096 and codec configurations,
      create_encoder() serves H.264 since I3; sessions share the engine (SharedPointer) and may outlive the device.
      `IntelGen7Instance::video_codec()` (set_video(), video_error()). IntelGen7VideoTest: the tile walk and swizzle values, layout
      refusals, the round trip; the device's info and refusals on all chips; 14 streams through the instance on Ivy Bridge, Bay
      Trail, Haswell before B0 and B0+ (short and long forms), two of them swizzled, against the MFX stand-in that checks every
      command field against the CPU decoder's own description and paints the CPU decoder's pictures: the frames come out
      identical; a hung batch, suspension (the CPU takes the sequence), the instance stopping under an open session, every
      allocation of a session's first picture and of the device failing in turn.
      Done in the second round, pass 3: the AVC session. `IntelGen7AvcDecoder` (`IVideoDecoder`): `H264StreamParser` reads the
      syntax (Annex B, or length-prefixed after an avcC record), `h264::Dpb` decides order counts, marking, the reference lists of
      every slice (8.2.4), the frame_num gaps (8.2.5.2) and the display order, as in the CPU decoder. The packet goes into the
      bitstream buffer as it is (64 zero bytes behind it); each slice object names its NAL unit and the macroblock data's bit
      offset on the stored bytes. Per DPB slot: the NV12 surface and the direct MV buffers of section 2, kept while the slot holds
      pictures of the sequence's size; frame-store slots 0 to 15 assigned when a picture first is a reference and kept until it
      stops being one (step 2; the current frame takes one for the second field of a pair, which predicts from the first); the
      reference addresses and AVC_DIRECTMODE_STATE (buffers and order counts per slot, the bottom buffer of a field-coded surface
      or a sequence without direct_8x8_inference) from those slots; AVC_REF_IDX_STATE entries from the DPB's lists (frames for frame
      and MBAFF pictures, fields with their parity for field pictures, the long-term bit of the frame or of the field named, 0x80 for
      a list entry without a picture); AVC_WEIGHTOFFSET_STATE from the explicit weights (the inferred ones for entries without
      their own); QM states from the scaling lists in force after the fall-back rules (raster order). A first field leaves the
      other field's lines mid-grey; a picture that fails (hung batch, suspended or stopped engine, a batch that could not be built,
      no memory) is mid-grey and counted and keeps its DPB place; nothing goes to the CPU in the middle of a stream. "Non-existing"
      frames get the slot's buffers with the previous reference's samples and zero direct MVs. Pictures are given out cropped,
      converted to the session's format, with the VUI's range and matrix. Sequences beyond 4096 x 4080 (255 macroblock rows,
      the slice state's row field) or not 4:2:0 / monochrome are refused at the first picture.
      `IntelGen7VideoDevice`: info() lists MPEG-2 and H.264 (both accelerated), create_decoder() makes the H.264 session (an
      avcC record is read by prepare(); a bad one refuses the session). IntelGen7AvcTest: 20 streams (`tests/data/h264_*.h264`:
      CAVLC, CABAC, B frames, the DXVA pyramid, scaling matrices, long-term references, MMCO with fields, PAFF, MBAFF CAVLC and
      CABAC, PAFF with MBAFF, monochrome, PCM, constrained intra, POC types 1 and 2) on Ivy Bridge, Bay Trail, Haswell before B0
      and B0+, two of them swizzled, two with gaps in frame_num, against an MFX stand-in written from the companions that checks
      the flush, PIPE_MODE_SELECT and the step 1 output choice, SURFACE_STATE, every buffer (mapped, section 2 sizes), the QM
      states, AVC_IMG_STATE's flags, and per slice the direct mode state, the lists present, the weights, AVC_SLICE_STATE and
      MFD_AVC_BSD_OBJECT against its own parse of the slice bytes; it decodes through `H264Decoder::decode_external()` with the
      surfaces as keys and the frame stores as references (frame numbers and long-term indices tracked from the slice headers and
      MMCO 3 / 5 / 6, non-existing frames inferred from the gap), compares the CPU decoder's reference lists with AVC_REF_IDX_STATE
      entry for entry (order count, parity, long-term bit), and paints the field or frame into the surface: the session's frames
      are identical to the CPU decoder's own. Also: frame-store slots kept across pictures, a hung batch (grey, counted, the
      heartbeat's reset, the stream again), a suspended engine (every picture grey and counted, the frame count kept), the instance
      stopping under an open session, every allocation of the first three pictures failing in turn with nothing left behind,
      truncated and bit-flipped access units and a bad avcC record. A mutation that drops the long-term bit or the bottom order
      count is caught.
      Done in the second round, pass 4: the JPEG session. `gen7_parse_jpeg()` (`IntelGen7JpegParse`) walks one file's markers
      without reading outside it or allocating: SOF0 with 8-bit samples, DQT (8-bit tables; 16-bit ones refused, zero entries
      malformed), DHT (code spaces checked, DC values at most 11), DRI, one SOS (sequential: Ss 0, Se 63, Ah = Al = 0; baseline
      table IDs 0 and 1), the entropy-coded bytes up to the next marker that is not a stuffed zero or RSTn, fill bytes, TEM, APPn
      and COM skipped, EOI required; the tables of Annex K.3 until a DHT replaces them. The engine is given 4:0:0 and three
      components in one interleaved scan sampled 4:2:0, 4:2:2 horizontal with two or four luma blocks, or 4:1:1, the chroma
      components alike; the luma pair becomes Huffman slot 0 and the chroma pair (Cr's tables equal to Cb's) slot 1 (section 1:
      "0 luma, 1 chroma"), DC codes of at most 12 bits and 12 values, at most 162 AC values (step 5); each component's table is
      QM type 0 to 2. Everything else is `Unsupported` with a named `Gen7JpegRefusal` (not baseline, precision, 16-bit tables,
      two or four components, sampling, size past 4096, DNL, scans, table slots). `gen7_jpeg_layout()`: three Y-tiled planes at
      whole tile rows with the luma pitch (PLANAR_420_8 / PLANAR_422_8 / PLANAR_411_8, interleave off, DW4 / DW5 the Cb and Cr
      rows: rule 5), each covering both the MCU grid and JPEG_PIC_STATE's frame in blocks (step 4 rounds 4:2:2 and 4:1:1 heights
      past the grid); MONOCHROME with one plane. `IntelGen7JpegDecoder`: the file into the bitstream buffer as it is (64 zero
      bytes behind), the workaround picture's buffers made once (the 16x16 NV12 surface, the slice buffer with the fixed 14
      bytes, the 8 KiB intra, 11520-byte BSD/MPC and 7680-byte MPR row stores), the batch of section 6 (the workaround on all three
      chips: the Haswell code carries it too), one MFD_JPEG_BSD_OBJECT with the MCU count, component mask and restart interval;
      the run on the video ring; the planes read back cropped and converted to I420 (the chroma of each 2x2 luma pixels the
      rounded mean of the chroma samples covering them, edge pixels repeated; neutral chroma for 4:0:0), then to the session's
      format, full range. A file the engine is not given, a suspended or stopped engine, and a picture whose batch failed (a hang,
      no memory) are decoded by the CPU decoder (`JpegDecoder`): each picture stands alone, so it is the same picture; counted in
      `cpu_pictures()` / `pictures_failed()`. A file neither decodes is Invalid. IntelGen7JpegTest: every test picture classified
      with its tables, grid and scan; spliced files for every refusal and every malformed segment; every truncation of every
      picture (never Ok) and 3000 bit flips (whatever parses is consistent); the layouts by hand; the device on every chip; the 14
      pictures on Ivy Bridge, Bay Trail, Haswell before B0 and B0+, two swizzled, against an MFX stand-in written from the
      companions that checks the flushes, the workaround picture (its pipe mode, 16x16 NV12 surface, row stores, the slice bytes
      and object), the JPEG pipe mode, the planar surface, PIC_STATE against the file, one QM_STATE per component in raster order,
      the Huffman slots, the scan object, then decodes the scan itself from the commands (its own Huffman decoder over the two
      slots, the raster tables, restart markers, a float IDCT) and tiles the planes in: the session's pictures equal the
      stand-in's planes converted, exactly, and the CPU decoder's within 1 in luma (IEEE 1180's peak) and a chroma mean below 1
      (the CPU's chroma filter differs); libjpeg's luma (`jpeg411.y`) for 4:1:1, which the CPU decoder refuses. Also the BGRA
      session against the I420 one converted, a damaged file (Invalid, counted), reset(), a hung batch (the CPU's picture,
      counted; the heartbeat's reset; then the engine again), a suspended engine (the CPU, not counted as failed), the instance
      stopping under an open session, every allocation of the first picture failing in turn with nothing left behind. A
      mutation that gives the chroma components the luma tables is caught.
      Done in the second round, pass 5: VC-1. `IntelGen7Mfx`: MFD_VC1_LONG_PIC_STATE from a `Vc1Picture` (width and rows - 1,
      the rows halved for a field picture, the bit plane pitch ceil(W / 2) - 1, a skipped picture written as P; every field width
      checked, a skipped picture refused with the loop filter, raw bits or no bit plane), VC1_PRED_PIPE_STATE, VC1_DIRECTMODE_STATE
      (write and read buffers; 3 dwords on Ivy Bridge, Bay Trail and Haswell before B0, 7 on B0+), MFD_VC1_BSD_OBJECT (rule 5:
      length and start past the header bytes, the start row and the next unit's row, H for the last); step 4's surface records
      (`vc1_begin_surface`: each field's picture type and the frame coding mode, a second field keeping its first field's record;
      `vc1_record_compensation`: a frame picture's one scale and shift for both fields of its forward reference, a field picture's
      per compensated parity on the field it reads, the forward frame's or, for the second field's opposite parity, its own first
      field, with one reference field only the field REFFIELD names; at most two per field; `vc1_pred_pipe`: single / double flags,
      values and replication from the forward and backward records, the bottom field's only for interlaced pictures); the bit plane
      buffer (`vc1_pack_bitplane`: FIELDTX / DIRECTMB, ACPRED / SKIPMB, OVERFLAGS / MVTYPEMB / FORWARDMB in bits 0 to 2, every
      macroblock 2 for a skipped picture); the reference slots (forward 0 and 2, backward 1 and 3 or the forward again, 4 to 15
      repeating, a second field's own surface at its first field's slot); `build_vc1_decode()` (flush, PIPE_MODE_SELECT standard 1
      with the post-deblocking output with the loop filter, else the pre-deblocking one, SURFACE_STATE, PIPE_BUF_ADDR_STATE,
      BSP_BUF_BASE_ADDR_STATE with the bit plane buffer, the three VC-1 states, IND_OBJ_BASE_ADDR_STATE, one object per unit;
      everything validated before a dword is written). `vc1_engine_unit()`: the unit from its first macroblock's byte on, the
      emulation-prevention bytes written afresh from there (the stored bytes unless a run of zeros crosses into that byte; see the
      gap). `IntelGen7Vc1Decoder`: the CPU decoder (`Vc1Decoder`) reads the sequence, entry point and picture headers and the bit
      planes, keeps the references and the display order; each picture comes through `vc1::IOffload`: per pool slot the NV12
      surface and the direct MV buffer (8192 bytes per row, written by P pictures, read by the B pictures whose backward reference
      it is, DMV valid only then) and the surface record; the scratch buffers of section 2; the picture state from
      `gen7_vc1_picture()` (MV mode and interpolation, the B scale, VOPDQUANT's configuration and edge mask, overlap smoothing,
      CONDOVER, the transform type, the AC sets, raw flags; see the gaps for the facts the document leaves out); the run; the
      frame read back into the CPU decoder's picture. Simple, Main and Advanced progressive sequences up to 4096 x 4096 are taken;
      interlaced sequences go to the CPU decoder (R16), range-reduced ones the CPU decoder keeps itself, range mapping it applies
      to the engine's reconstruction. A skipped picture's surface is a copy of its reference's (R16). A failed picture is grey and
      counted; a reference the engine never decoded refuses the picture. `IntelGen7VideoDevice`: VC-1 listed and served (Simple /
      Main take the 4-byte STRUCT_C with the container's size; a sequence header the CPU decoder refuses refuses the session).
      IntelGen7MfxTest: every VC-1 field at its bit, every rejection, NoSpace at every smaller room with nothing written, the
      batch walked for every picture type and form, the second-field slots, 3000 randomly broken jobs, the unit bytes by hand and
      6000 truncated and bit-flipped units read back as the engine reads them, the step 4 records for every field case.
      IntelGen7Vc1Test: the derivation on made-up headers; 19 streams (`tests/data/vc1_*`: Simple, Main and Advanced, B pictures,
      skipped pictures, bit planes, intensity compensation, quantizer changes, the loop filter, odd sizes, range mapping) on Ivy
      Bridge and Haswell B0+, four on Bay Trail and Haswell before B0, two swizzled, against an MFX stand-in written from the
      companions that checks every command field against its own reading of the CPU decoder's headers, the bit plane nibbles, the
      references by their surfaces' contents, the compensation, the direct MV buffers and each unit read as the engine reads it,
      and paints the CPU decoder's pictures: the frames are identical to the CPU decoder's own; five interlaced and range-reduced
      streams decoded on the CPU with no batch; a hung batch (grey, counted, the heartbeat's reset, the stream again), a suspended
      engine (the CPU takes the sequence), the instance stopping under an open session, every allocation of the first three
      pictures failing in turn with nothing left behind, a bad sequence header.
- [x] I3 Video encode (VME on the render engine, PAK on BSD).
      Done (second round, pass 6): the PAK half for AVC (`IntelGen7Mfc`, `IntelGen7AvcHeaders`, IntelGen7MfcTest): every encode
      command and both batches of steps 2 and 3, validated whole before a dword is written; the packed SPS / PPS / slice headers
      (Baseline, Main, High; frame cropping; P and B slices with the reference-count override; IDR and sliding-window marking;
      CABAC init; deblocking control) read back by the CPU parser; the coded size of step 4 (the first five zero bytes, or
      00 00 00 00 B0 for MPEG-2; Overflow without the marker); MFC_MPEG2_SLICEGROUP_STATE.
      Done (third round, pass 1): step 1 (`IntelGen7Vme`, IntelGen7VmeTest): the intra and inter VME kernels written with the
      ExecutionUnitIsa encoder (Gen7 intra / mixed messages; Haswell IME + SIC), the media batch (PIPELINE_SELECT media,
      MEDIA_VFE_STATE with 60 threads and 16 URB entries of 59 rows, CURBE, two interface descriptors, the VME state of 8 x 32
      dwords), the second level of W x H + 1 MEDIA_OBJECT entries of 64 bytes, the 16- / 160-byte records and their conversion into
      `AvcPakMacroblock`; run on a media-pipeline and VME model, not on hardware.
      Done (third round, pass 1): the session (`IntelGen7AvcEncoder`, IntelGen7AvcEncodeTest): `IntelGen7VideoDevice::create_encoder()`
      serves H.264 (info().encode_codecs); each picture converted to limited-range 4:2:0, padded to whole macroblocks and tiled into
      the NV12 source; the VME batch on the render ring in the session's own render context (`IntelGen7VideoEngine::
      create_render_context()` / `run_render()`: an image from the golden image, the privileged start-up batch with the media L3
      split, the context released at the engine's shutdown so a session outliving the device holds nothing of the GT); the PAK
      batches on the video ring with the packed SPS / PPS / slice header; two reconstructed pictures (current and reference) with
      their direct MV buffers; the section 7 scratch sizes; the coded size by the end marker; step 5's re-encode at QP + 6 with
      non_first_pass while the coded picture overflows its buffer, refused past QP 51. Main profile CAVLC, IDR and P pictures, one
      slice, CQP from the quality. The test: every chip and form, Y-tiled with and without the swizzle, the packets decoded by the
      CPU decoder identical to the engine's reconstructions (an MFC stand-in coding with the CPU's H264PictureEncoder from the
      surfaces and the PAK objects' vectors) and above 32 dB against the source, the VME vectors equal to the motion, Bgra8888 input
      with cropping, the step 5 passes, the refusals, hung VME and PAK batches, a suspended engine, a session outliving its device,
      every device and heap allocation failing in turn with nothing left behind.
      Open gap (real cause, not reached work): MPEG-2 encode stops at MFC_MPEG2_SLICEGROUP_STATE, because no document lays out
      MFC_MPEG2_PAK_OBJECT's inline dwords or MPEG2_PIC_STATE's encode values (open gap "MPEG-2 encode PAK object"); B pictures are not
      coded (EncoderConfig::b_frames is ignored, which the interface allows; the VME kernels search list 0 only).
- [x] I4 VEBOX on Haswell (CSC, denoise, deinterlace).
      Done: `IntelGen7Vebox` (VEB_STATE, VEB_SURFACE_STATE and VEB_DNDI_IECP_STATE with every field checked; the DN/DI table from
      the generated defaults with MCDI enable, progressive DN and the field-order bit; the IECP table cleared, then STD/STE with the
      curve of the skin-tone factor, ACE, TCC, ProcAmp in its fixed-point units, CSC and AOI; the CSC choice: RGB to YUV, YUV to RGB,
      the identity for another format change or a pass with no filter); `IntelGen7VeboxStream` (one frame per batch: MI_FLUSH_DW
      without the video-cache bit, the four commands, MI_BATCH_BUFFER_END; the STMM pair swapping every new frame; first frame and
      second field for bob, motion-adaptive and motion-compensated deinterlacing; the output slot: denoised-only to the DN slot,
      both frames to the previous slot on the first field and the current slot on the second, else current; Unsupported off
      Haswell; nothing written and the stream unchanged on any failure). IntelGen7VeboxTest: exact dwords and every rejection, the
      DN/DI fields reassembling the generated defaults, the IECP blocks at their byte offsets, a full deinterlacing sequence for both
      advanced modes, NoSpace at every batch size; section 19's test runs NV12 and YUY2 to RGBA on the VEBOX model
      `tests/FakeIntelGen7Vebox.hpp` and matches the BT.601 formula within 1. The VEBOX is not reachable from an upper interface:
      `IVideoCodecDevice` has decoders and encoders only, and video processing (`video_process()`, VideoProcess.hpp) is a CPU
      function with no device behind it. Recorded as an open gap with integration request R15.

### J. Interrupts (14)

- [x] J1 Ivy Bridge / Haswell and Bay Trail interrupt reset, masks, the master enable and the handler order (DEIER, SDEIER on Ivy
      Bridge with a PCH, GTIIR, DEIIR, PMIIR; Bay Trail's master and VLV_IER), the VEBOX bits in the PM set.
      Done: `IntelGen7Interrupts` as DisplayLegacy's `IGtInterrupts` (GTIIR, PMIIR at its handler's GT step) and standalone (the whole
      tree and handler, for the Quanta board); try-only accesses in the interrupt routine with the thread half resuming a stopped pass
      at the same access; RPS events masked in PMIMR until the RPS work ran; `run_parity` serializes the parity procedure with GTIMR.
      IntelGen7InterruptsTest (every stop point, threads, TSan clean). Differences from wave 1: R6; from DisplayLegacy: R8.
- [x] J2 Per-engine user-interrupt waiters (`RING_IMR` written and read back before GTIMR / PMIMR).
      Done: `IntelGen7Interrupts::add_waiter` / `remove_waiter` (render keeps the parity bits unmasked in RING_IMR; VEBOX through
      PMIMR bit 10; the counts survive `reset()` and are applied by `enable()`).
- [x] J3 L3 parity: interrupt procedure (DOP clock gating, `L3CDERRST1` decode and clear), the remap table format and policy, loading on
      context switch and after reset, Haswell injection.
      Done: `IntelGen7Parity` (`handle_l3_parity`, table rules and parser, `IntelGen7L3Remap` generations feeding `switch_context`,
      MMIO `restore` after reset, `inject_l3_parity`); IntelGen7ParityTest (threads, TSan clean). The caller in the interrupt tree is J1.
- [x] J4 Error state capture (the register list of section 14, the fault registers read by address).
      Done: `IntelGen7ErrorState` (`capture_error_state`, `clear_error_registers` with stuck EIR bits masked in EMR, `Gen7ErrorLog`
      keeping the first capture until cleared); IntelGen7ErrorStateTest. The memory copies of a hang report (batch, ring, context
      image) belong to K2.

### K. Power, clocks, reset (15)

- [x] K1 Reset through `GEN6_GDRST` (full and per engine) with the repeated no-op reset, and the re-initialization after it.
      Done: `IntelGen7Reset` (section 10 stop-ring procedure, the 20 ms retry, GDRST bits 0 to 4 written twice with the 2 ms polls and
      the 50 us settle, `recover_full` / `recover_engines` running the `IIntelGen7ResetHooks` in the order of section 15 steps 4 and 5);
      IntelGen7ResetTest (threads, TSan clean). The hooks are implemented by the parts of D4, D6 and N1. Difference from wave 1: R7.
- [x] K2 Hang detection: heartbeat, declaring a hang, engine then full reset, blame and blanking of the guilty request, replay, banning.
      Done: `IntelGen7Hang` (heartbeat only while busy, the RING_WAIT kick, a missed heartbeat that cannot be submitted, the guilty
      request found from the breadcrumbs, the hang report with the registers, the cleared error registers and the batch, ring and
      context image copies capped at 4 MiB, the heads restarted after the guilty request, its payload blanked, engine reset then full
      reset, the device marked lost with every fence failed when both fail, the ban rules per context and client);
      IntelGen7HangTest (allocation failure at every index, 8 threads on the lock-free missed-tick path, TSan clean by a hand build).
- [x] K3 RC6 (Ivy Bridge / Haswell values, Bay Trail with its power context and counters) through `IntelMemRc6`.
      Done: `IntelGen7Rc6` (wave 1 columns checked register by register against section 15; park = RC_CONTROL bit 18 and RC_STATE 5
      (Ivy Bridge, RC6p) or 4 (Haswell), unpark = the final control value; Bay Trail power context and CZ clock; residency summed over
      RC6 / RC6p / RC6pp, or Bay Trail's 40-bit render counter, across wraps and suspend, monotonic); IntelGen7PowerTest.
- [x] K4 RPS (Ivy Bridge / Haswell, the power modes and the event algorithm; Bay Trail through the Punit) through `IntelMemRps`.
      Done: `IntelGen7Rps` and `IntelGen7RpsGovernor` (limits with the Haswell pcode RPe and the overclocking limit, the request's four
      steps, the three power modes with the hysteresis of section 15, PMINTRMSK per frequency with bit 2 never masked, park / unpark,
      interactive, boost, soft limits; Bay Trail fuses, Punit request and status, code conversions, the C0 decision); IntelGen7RpsTest
      (threads, TSan clean). Not through `IntelMemRps`: R9.
- [x] K5 Bay Trail S0ix: the wake-control handshake, the GFX clock force and the register save/restore list.
      Done: `IntelGen7S0ix` (the 65 registers generated from the main document's table into `IntelGen7DocTables.hpp`; suspend steps 1
      to 5 with their timeouts and undo; resume with the masked and live-bit rules, the run-time clock gating); IntelGen7S0ixTest.
- [x] K6 Bay Trail clocks from the CCK (HPLL VCO, CZ, GPLL reference).
      Done: `IntelGen7Clocks` (VCO table, the divider formula rounded, Busy while a divider change is in progress); IntelGen7RpsTest.
- [x] K7 Haswell OA unit with the metric sets.
      Done: `IntelGen7Oa` (`oa_check_config` against the NOA and trigger ranges, `oa_emit_config` as MI_LOAD_REGISTER_IMM, all or
      nothing; `IntelGen7Oa::enable` steps 1 to 5 with every failure undone, `read` steps 6 and 7: the tail trusted after 100 us
      unchanged, reports with a zero first dword skipped, headers zeroed, the head written back, the wrap at 16 MiB, the overflow
      restart, report lost reported once per enable; `disable` step 8 with the 50 ms wait; `oa_accumulate` modulo 2^32 per counter;
      `oa_evaluate` / `oa_counter_value` for the equation language with counter references, availability and maxima;
      `oa_variables` from section 3); IntelGen7OaTest (every access and the ring failing in turn, the time-out, all 313 counters of the
      six sets evaluated, RenderBasic's GpuTime over 12.5 M ticks = 10^9 ns, truncated and bit-flipped equations).
- [x] K8 Software counters (engine busy, wait, sema; frequencies; RC6 residency).
      Done: `IntelGen7Pmu` (one sample per timer tick through the serialized BAR, actual / requested frequency, awake time, interrupt
      count, RC6 from `IntelGen7Rc6`, the perf identifiers); IntelGen7PmuTest (threads, TSan clean). The 5 ms timer that calls
      `sample()` belongs to the device instance (N1).

### M. Kernel-to-user interface (17)

- [x] M1 `I915DeviceFacts` for the three chips (parameters of section 17), the parser version, the resource streamer refused.
      Done: `gen7_i915_facts` (topology of section 3, engines, 12.5 MHz timestamps, regions, context isolation once D5's context
      exists) and `gen7_frequency_facts` (the sysfs MHz values) in `IntelGen7I915`; IntelGen7I915Test answers every parameter of
      section 17 through the wave 1 GETPARAM for all six chips. The parser version is the wave 1 parser's (10, at least the 5 Mesa
      needs); which batches it scans is F8.

### N. Life cycle

- [x] N1 `IntelGen7Registration.cpp`: the PCI descriptions, the factory, the `IDriverInstance` with `probe()`, `display()`,
      `graphics_device()`, `video_codec()`; `start()` failing at each step with everything undone; `suspend()` / `resume()` (18 item 20).
      Done: `IntelGen7Device` (section 7 order through the wave 1 `IntelMemGt` with the unit's hooks: unclaimed clear, sanitize
      reset, GGTT, fences, rings, workarounds, interrupts, default context, stolen and power context, RC6 / RPS / ring table power-up,
      the software counters; GGTT objects, submission with address-space and context switches, the residual clear between user
      contexts, L3 remap loads, completion, retire, heartbeats and hang recovery hooks, parking after 10 ms idle, suspend / resume with
      the switch to the default context and Bay Trail S0ix; every failure undoes what was done and names the step);
      `IntelGen7Instance` (identification with the Quanta board, BAR 0 / BAR 2 sizing with decoding off, the register and GGTT halves
      mapped, memory + master + INTx disable, `claim_device_dma`, one MSI vector or polling, deferred work, the periodic thread;
      `probe()` reports the stolen memory; `display()` is H1's; `graphics_device()` is G13's 3D device and `video_codec()` I2's video
      device, each null while the instance is not running or its device failed to start);
      `IntelGen7Registration` (one match per section 1 ID, class 0x03); IntelGen7DeviceTest.

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| companions and the main document's tables | `generate_tables.py`, `IntelGen7Registers.hpp`, `IntelGen7Layouts.hpp`, `IntelGen7GoldenState.hpp`, `IntelGen7Formats.hpp`, `IntelGen7DocTables.hpp` | IntelGen7PlatformTest (table checks) | generated |
| 1 identification, 3 resources, 11 per-chip limits | `IntelGen7Platform.hpp/.cpp` | IntelGen7PlatformTest | complete |
| 7 steps 6 and 7, 16 workarounds | `IntelGen7Workarounds.hpp/.cpp` | IntelGen7WorkaroundsTest | complete against the register model |
| 10 flushes, breadcrumbs, batch starts, address-space and context switches, SOL reset | `IntelGen7Commands.hpp/.cpp` | IntelGen7CommandsTest | complete for the sequences; request assembly is F4 |
| 11 PIPE_CONTROL rules | `IntelGen7PipeControl.hpp/.cpp` | IntelGen7PipeControlTest (every combination of request bits) | complete |
| 11 L3 cache configuration | `IntelGen7L3.hpp/.cpp` | IntelGen7L3Test | complete |
| 11 URB and push-constant allocation | `IntelGen7Urb.hpp/.cpp` | IntelGen7UrbTest | complete |
| 11 PIPELINE_SELECT, STATE_BASE_ADDRESS, context start-up state | `IntelGen7State.hpp/.cpp` | IntelGen7StateTest | complete; `emit_pipeline_pointers` (G12) clears its re-emission flags |
| 11 per-stage state (checklist step 18), state pointers, dynamic state structures | `IntelGen7StageState.hpp/.cpp` | IntelGen7StageStateTest | complete against the companion's layouts; the PS kernel-slot choice is the compiler's (G13) |
| 14 L3 parity | `IntelGen7Parity.hpp/.cpp` | IntelGen7ParityTest (threads, TSan clean) | complete against the register model; called from the interrupt tree of J1 |
| 6 unclaimed registers, Bay Trail sideband | `IntelGen7Access.hpp/.cpp`, `IntelGen7Mmio.hpp` | IntelGen7AccessTest (with real threads) | complete |
| 4 bus resources, stolen layout, eDRAM | `IntelGen7Resources.hpp/.cpp`, `tests/FakeIntelGen7Pci.hpp` | IntelGen7ResourcesTest | complete; BAR mapping in N1 |
| 15/16 concurrent-MMIO quirk | `IntelGen7Serialized.hpp/.cpp` | IntelGen7SerializedTest (threads, TSan clean) | complete |
| 9 PTE / PDE / MOCS, fences, aliasing PPGTT enable | `IntelGen7Memory.hpp/.cpp` | IntelGen7MemoryTest | complete |
| 9 aliasing and per-process PPGTTs, scratch table | `IntelGen7Ppgtt.hpp/.cpp` | IntelGen7PpgttTest (threads) | complete against the GGTT model |
| 10 batch scanning, SECURE, SOL reset, batch placement | `IntelGen7BatchScan.hpp/.cpp` | IntelGen7BatchScanTest | complete |
| 7 steps 6 to 11, 10 ring bring-up | `IntelGen7Gt.hpp/.cpp` | IntelGen7GtTest | complete against the register model |
| 7 step 11, 10 context image | `IntelGen7DefaultContext.hpp/.cpp` | IntelGen7DefaultContextTest | complete; the GGTT objects and the ring come from N1 |
| MediaCommands, Video, PerfCounters companions | `IntelGen7MediaLayouts.hpp`, `IntelGen7VideoTables.hpp`, `IntelGen7OaMetrics.hpp` | IntelGen7TablesTest | generated |
| 6 forcewake and GT FIFO | wave 1 `IntelMemForcewake` / `IntelMemUncore` | IntelGen7ForcewakeTest | checked; R4, R5 |
| 6 pcode, 15 ring / IA table | `IntelGen7Pcode.hpp/.cpp` | IntelGen7PcodeTest | complete |
| 4 / 9 / 15 stolen allocator, power context | `IntelGen7Stolen.hpp/.cpp` | IntelGen7StolenTest (threads, TSan clean) | complete |
| 14 interrupt tree, waiters | `IntelGen7Interrupts.hpp/.cpp` | IntelGen7InterruptsTest (threads, TSan clean) | complete against the register model; R6, R8 |
| 14 error state | `IntelGen7ErrorState.hpp/.cpp` | IntelGen7ErrorStateTest (threads) | complete (registers); the memory copies are K2 |
| 10 stop ring, 15 reset and recovery order | `IntelGen7Reset.hpp/.cpp` | IntelGen7ResetTest (threads, TSan clean) | complete; R7 |
| 10 / 14 completion | `IntelGen7Completion.hpp/.cpp` | IntelGen7CompletionTest (threads, TSan clean) | complete |
| 10 residual clear | `IntelGen7ResidualClear.hpp/.cpp` | IntelGen7ResidualClearTest | complete |
| 10 request construction | `IntelGen7Requests.hpp/.cpp` | IntelGen7RequestsTest | complete; batch choice is F8 |
| 15 Bay Trail clocks, RPS | `IntelGen7Clocks.hpp/.cpp`, `IntelGen7Rps.hpp/.cpp` | IntelGen7RpsTest (threads, TSan clean) | complete against the register model; R9 |
| 15 RC6, 7 step 12 power-up | `IntelGen7Rc6.hpp/.cpp`, `IntelGen7Power.hpp/.cpp` | IntelGen7PowerTest | complete against the register model |
| 15 software counters | `IntelGen7Pmu.hpp/.cpp` | IntelGen7PmuTest (threads, TSan clean) | complete; the timer is N1 |
| 15 Bay Trail S0ix | `IntelGen7S0ix.hpp/.cpp`, the save list in `IntelGen7DocTables.hpp` | IntelGen7S0ixTest | complete against the register model |
| 17 i915 parameters | `IntelGen7I915.hpp/.cpp` | IntelGen7I915Test | complete; ioctls answered by the wave 1 unit |
| 13 blitter | `IntelGen7Blitter.hpp/.cpp`, `tests/FakeIntelGen7Blitter.hpp` | IntelGen7BlitterTest | complete against the blitter model |
| 13 MFX decode batches (Video companion 1 to 4, 6) | `IntelGen7Mfx.hpp/.cpp` | IntelGen7MfxTest | AVC, MPEG-2, VC-1 and JPEG batches complete against the companions |
| 13 the video engine's address space, buffers, submission, NV12 tiling (Video companion 1, 2) | `IntelGen7VideoEngine.hpp/.cpp` | IntelGen7VideoTest | complete against the board model and the MFX stand-in |
| 13 AVC decode session (Video companion 2, 3) | `IntelGen7AvcDecoder.hpp/.cpp` | IntelGen7AvcTest | complete against the MFX stand-in (20 streams, every chip and form) |
| 13 MPEG-2 decode session (Video companion 4), the video device (`IVideoCodecDevice`) | `IntelGen7Mpeg2Decoder.hpp/.cpp`, `IntelGen7VideoDevice.hpp/.cpp` | IntelGen7VideoTest | MPEG-2 complete against the MFX stand-in; the device serves MPEG-2, H.264, VC-1 and Motion JPEG decode and H.264 encode |
| 13 VC-1 decode session (Video companion 2, 5) | `IntelGen7Vc1Decoder.hpp/.cpp` | IntelGen7Vc1Test | complete for progressive sequences against the MFX stand-in (19 streams, every chip and form); interlaced sequences on the CPU (R16) |
| 13 JPEG file reader and Motion JPEG session (Video companion 6) | `IntelGen7JpegParse.hpp/.cpp`, `IntelGen7JpegDecoder.hpp/.cpp`, `tests/data/IntelGen7/make_jpeg.py` | IntelGen7JpegTest | complete against the MFX stand-in (14 pictures, every chip and form); the samplings and scans of the open gaps go to the CPU |
| 13 AVC encode packing (Video companion 7 steps 2 to 4) and the packed headers | `IntelGen7Mfc.hpp/.cpp`, `IntelGen7AvcHeaders.hpp/.cpp`, `IntelGen7MfxCommand.hpp` (the command builder shared with `IntelGen7Mfx`) | IntelGen7MfcTest | the PAK batches, headers and coded size complete |
| 13 AVC motion estimation on the render engine (Video companion 7 step 1) | `IntelGen7Vme.hpp/.cpp` | IntelGen7VmeTest | the kernels, the media batch and the record conversion complete |
| 13 AVC encode session (Video companion 7 steps 1 to 5), the render contexts of the video sessions | `IntelGen7AvcEncoder.hpp/.cpp`, `IntelGen7VideoEngine.hpp/.cpp` (`create_render_context`, `run_render`) | IntelGen7AvcEncodeTest | Main profile CAVLC I and P pictures, CQP with step 5's overflow re-encode; no B pictures, no MPEG-2 encode (open gap) |
| 13 VEBOX (Video companion 8, 9) | `IntelGen7Vebox.hpp/.cpp`, `tests/FakeIntelGen7Vebox.hpp` | IntelGen7VeboxTest | complete against the VEBOX model (CSC pass executed; DN/DI output never computed: the filters' arithmetic is not in any source) |
| 11 surface layout | `IntelGen7Surface.hpp/.cpp` | IntelGen7SurfaceTest | complete for the layouts of section 11 |
| 11 compute dispatch | `IntelGen7Compute.hpp/.cpp` | IntelGen7ComputeTest | complete for GPGPU_WALKER dispatch |
| 11 queries | `IntelGen7Query.hpp/.cpp` | IntelGen7QueryTest | complete |
| 11 rectangle draw (the HiZ and colour operations), part of the draw-time rules | `IntelGen7RectDraw.hpp/.cpp` | IntelGen7DepthTest, IntelGen7FastClearTest | complete for the operations |
| 11 depth, stencil and HiZ | `IntelGen7Depth.hpp/.cpp` | IntelGen7DepthTest | complete |
| 11 fast colour clear and MCS | `IntelGen7FastClear.hpp/.cpp` | IntelGen7FastClearTest | complete |
| 15 OA unit, PerfCounters equations | `IntelGen7Oa.hpp/.cpp` | IntelGen7OaTest | complete against the register model |
| 11 draw-time rules | `IntelGen7Draw.hpp/.cpp` | IntelGen7DrawTest | complete for the rules of section 11 |
| 15 hang detection and recovery | `IntelGen7Hang.hpp/.cpp` | IntelGen7HangTest (threads, TSan clean) | complete; the timer that calls `tick()` is N1 |
| the command stream splitter of the tests | `tests/FakeIntelGen7CommandStream.hpp` | (used by the tests) | header lengths from the Commands companion |
| the GT register model | `tests/FakeIntelGen7Gt.hpp` | (used by the tests) | assumptions listed in its header |
| the Bay Trail sideband model | `tests/FakeIntelGen7Sideband.hpp` | (used by the tests) | plain storage per unit and register |
| 7 the whole bring-up, 10 submission, 15 parking and hang recovery, 18 item 20 | `IntelGen7Device.hpp/.cpp` | IntelGen7DeviceTest | complete against the board model |
| 1 / 4 / 14 the driver instance and registration | `IntelGen7Instance.hpp/.cpp`, `IntelGen7Registration.cpp` | IntelGen7DeviceTest, IntelGen7GraphicsDeviceTest, IntelGen7VideoTest | complete; `video_codec()` serves the sessions that exist (I2) |
| 11 the batch of a render pass (checklist step 18) | `IntelGen7Frame.hpp/.cpp` | IntelGen7GraphicsDeviceTest | complete for the state the 3D device offers |
| 11 the 3D device (`graphics::IGraphicsDevice`) | `IntelGen7GraphicsDevice.hpp/.cpp` | IntelGen7GraphicsDeviceTest | complete for the features in `info()`; never drawn a pixel (the board model does not run batches) |
| 9 / 12 / 14 the display through DisplayLegacy, the interrupt tree's owner | `IntelGen7Display.hpp/.cpp` (and the tree hand-over in `IntelGen7Interrupts`, `IntelGen7Device`) | IntelGen7DisplayTest, IntelGen7InterruptsTest, IntelGen7DeviceTest | complete for Ivy Bridge and Haswell against DisplayLegacy's machine model; Bay Trail refused until R12 |
| the board model | `tests/FakeIntelGen7Board.hpp` | (used by IntelGen7DeviceTest, IntelGen7VideoTest: `on_batch` hands batch starts to an engine stand-in) | assumptions listed in its header |

## Never run on hardware

Nothing of this unit has run on an Ivy Bridge, Bay Trail or Haswell machine, and QEMU emulates none of them. The tests compare the
unit's register writes and command dwords with the document; the register model is a second reading of the same document. The x86-64
kernel will reach the unit through `GpuPool::bind_native_drivers()` / `DriverHost::bind_pci` once the integrator lists the unit (the
registration `register_intel_gen7` exists since pass 4). IntelGen7DeviceTest runs the whole instance against a board model that is a
third reading of the document, not against a GPU. The 3D device's batches are checked command by command, but the board model does not
execute them: no triangle drawn by this unit has ever been looked at, and the kernels of the ExecutionUnitIsa back end have only run on
that unit's own EU model.

## Open gaps

| Gap | Cause |
|---|---|
| 3D-stage scratch encoding | Section 11 gives the Per-Thread Scratch Space encoding of MEDIA_VFE_STATE only. For the 3D stages the unit uses log2(bytes) - 10 (1 KiB to 2 MiB) on both generations, the value Mesa's crocus driver programs (`ffs(total_scratch) - 11`, read in the reference tree to settle the fact). Unverified on hardware. |
| 3DSTATE_SO_BUFFER end address | The companion gives the field, not whether the end is inclusive. The unit writes the exclusive end rounded up to a dword (base + size), as crocus does for Gen7 (reference tree). Unverified on hardware. |
| PS kernel slots | Which of the three kernel start pointers of 3DSTATE_PS the hardware uses for each combination of the 8/16/32-pixel dispatch enables is not in the document; `encode_ps` takes the three pointers and their GRF starts as given, and the choice is left to the shader compiler (G13). |
| Units of the URB read fields, GS output vertex size, semaphore handles | The companion types them as plain integers without units; the encoders take the hardware's values and check only the field widths. |
| HiZ operation vertex header | Section 11 says the rectangle draw sends a VUE header and the position but not the header's element layout; the unit sends four zeros (`STORE_0`) as the header element and the position with W stored as 1.0. Unverified on hardware. |
| SBE for the HiZ and colour operations | The document gives no SBE values for a draw without attributes; the unit reads one row from offset 1 with no attributes. |
| Cube depth buffers | Section 11 does not say how a cube depth buffer is bound; the unit binds it as a 2D array of its faces (depth = 6 x cubes). |
| Single-sampled MCS initial value | The document gives "all ones" only for the multisampled MCS; a fast-clear MCS is filled with zero (no block clear), so the colour data is read as it is until the first fast clear. |
| Flushes after HiZ and colour operations | The document does not name the flushes after the operation; the unit adds a depth-cache flush with depth and CS stalls after a HiZ operation, and a render-target flush with a CS stall after a fast clear or resolve. |
| Client ban threshold | Section 15 bans contexts (not recoverable, or the third hang within 120 s) and counts bans per client, but gives no number of bans after which a client is refused; the unit counts (`Gen7ClientHangState::bans`) and leaves the refusal to the caller. |
| Unorm depth clear rounding | The conversion of the clear depth to D16 / D24 is not spelled out; the unit rounds to nearest (half up), clamps to [0, 1] and turns NaN into 0. |
| Non-render breadcrumb length | Section 10 gives the first `MI_FLUSH_DW` of the breadcrumb without the trailing `MI_NOOP` that its command table mentions for `MI_FLUSH_DW`; with it the breadcrumb would be 105 dwords, without it 104. The unit follows the breadcrumb's own text (no `MI_NOOP` after the first flush; 104 dwords, even). Unverified on hardware. |
| `HSW_IDICR` field width | Section 5 names bits 21:16 the IDI hash mask, section 7 step 7 says "set bits 19:16 (0xf << 16) by read-modify-write". The unit ORs 0xf << 16 in (bits 21:20 keep their value), as step 7 says. |
| `GEN7_HALF_SLICE_CHICKEN1` on Bay Trail | Section 16 writes "masked-enable (8 << 12) \| bit 3": the unit writes that value with its mask (bits 15 and 3 set, bits 14:12 untouched), literally. Whether bits 14:12 should be cleared (a masked field) is not said. |
| Order of the clock-gating and GT workarounds against the PPGTT enable | Section 7 runs steps 6 and 7 before the PPGTT enable (step 8); the wave 1 `IntelMemGt` enables the aliasing PPGTT before its engine hook. The unit applies steps 6 and 7 at the start of its engine hook, before any engine starts. The only register both touch is `GAM_ECOCHK`, written by read-modify-write in both, so the result is the same. |
| Haswell `min_ring` rounding | Section 15 rounds `dclk x 8 / 3`; wave 1 `IntelMemRps` truncates it. `IntelGen7Pcode::ring_frequency_entry` rounds and is the one the unit uses for the table (D6 will hand its values to the RPS code, or program the table itself). |
| Pcode codes 4, 6, 0x11 | Wave 1 decodes them (later generations); section 6 lists only 0, 1, 2, 3, 0x10. `IntelGen7Pcode` maps them to `UnknownError`. |
| Stolen allocator size | 64 allocation records (`RangeAllocator<64>`); stolen memory holds few objects (boot framebuffer, compressed-framebuffer buffer, power context), so more is NoSpace. |
| L3 choice ties and exclusions | Section 11 gives the distance rule and three exclusions (SLM, URB, DC without ALL); the unit applies exactly those, compares the normalized sums exactly (integer weights in tenths, cross-multiplied), and keeps the first configuration on a tie. Whether a configuration with SLM ways should also be excluded when the workload needs none is not said; the distance already penalizes it. |
| L3 "has a partition" | Section 11's convert-to-uncached rule ("whose partition, or the RO partition that contains it, has zero ways") is read as: DC is present when DC or ALL has ways; IS, C and T when their own, RO or ALL has ways. The Haswell atomics rule uses the same DC test. No Gen7 configuration has ALL ways, so the ALL part never matters in the tables. |
| `HSW_SCRATCH1` in the L3 sequence | Written as the whole dword (bit 27 only) by `MI_LOAD_REGISTER_IMM`, as section 11 step 5 gives one bit's value for a plain register; the parity-injection fields of the same register are 0 then. `inject_l3_parity` instead keeps bit 27 by read-modify-write. |
| Dummy primitive | Section 11 says "a dummy 3DPRIMITIVE (point list, vertex count 0)" and gives no instance count; the unit writes instance count 1 (one instance of no vertices). Unverified on hardware. |
| URB rounding and offsets | Step 5's `round()` is taken as halves rounded up (`(2 w r + t) / 2t`); step 7's "a stage with no entries is given the first offset" is the push-constant end (`push_chunks`). |
| Push-constant ranges | The document gives the space, the granularity and the simple split; the unit also refuses overlapping stage ranges (an allocation the hardware would give two stages the same memory with). |
| L3 remap tables | The format is IGT's (section 14). The unit refuses reserved bits and the same row twice in one dword, accepts a valid second row without a first, and replaces a stale row number that has no valid bit. A report naming a row above 2047 or a bank above 3 cannot arise from `GEN7_L3CDERRST1` (its fields are 11 and 2 bits wide). The table and the reported rows were never seen on hardware. |
| L3 parity and GTIMR | `handle_l3_parity` masks and unmasks the parity bits in GTIMR by read-modify-write; the interrupt tree (J1) serializes it with every other GTIMR write: `IntelGen7Interrupts::run_parity` holds its mutex around the procedure. |
| Interrupt routine and the serialized BAR | The Gen7 MMIO quirk puts one lock around every BAR access (C5), which a thread on the routine's own core may hold. The routine uses only `try_` accesses; when one fails it stops and the thread half finishes the same pass with waiting accesses (so a master enable switched off is always switched on again). Whether the hardware raises a new edge for IIR bits left pending while the master was on (DisplayLegacy mode, routine stopped before GTIIR) is not said; the thread half reads them either way, at the latest at its next run. |
| RING_IMR at enable | Section 14 step 4 gives RING_IMR only for waiters; `enable()` also writes every engine's no-waiter value (render: parity bits unmasked) so that parity reports reach GTIIR before any waiter exists and so that the waiter state survives a reset (RING_IMR is an engine register that a reset clears). |
| Error bits | GTIER enables only the user and parity bits (section 14 step 2), so the command-streamer error bits never interrupt; when they are latched together with other events they are reported (`kEventError`). |
| Recovery after a reset | Section 15 step 4 lists steps 6 to 9 and 12, fences and the context reload; the unit also writes the L3 remap tables by MMIO (section 14: "again after each reset") and the interrupt masks (RING_IMR is lost). Order: GT, engines, fences, L3 remap, interrupts, power-up, context reload. |
| Stop retry | Section 15 step 1 "retry with a 20 ms wait if it does not idle": the first stop uses only the 1 ms busy poll; a ring that did not idle or whose HEAD offset is not 0 is stopped again with 20 ms (the hang path may pass 100 ms, `kHangStopUs`). A ring that still does not stop is reported and the reset goes on. |
| Residual clear surface base | Section 10 puts the surface state base at the interface descriptor's offset while the binding table entry and the descriptor's binding table pointer are relative to `state_start`. The unit writes exactly that (the reference driver's code does the same). Unverified on hardware. |
| Missed user interrupts | A wait with interrupts reads the status page again every 10 ms (`kInterruptSliceUs`); without interrupts every 100 us. |
| EIR clearing | Section 14: EIR written back; the bits still set are added to EMR. The unit does not write EIR again after masking (the section does not say to). |
| RPS disable | Section 15 gives no disable sequence. `IntelGen7Rps::disable` writes GEN6_RP_CONTROL = 0 and GEN6_PMINTRMSK = 0xfffffffb (bit 2 kept unmasked, as everywhere on Gen7). |
| RPS power mode at enable | "Program a power mode" names none: enable() programs the mode the choice rule gives for RPe starting from Low (Low unless RPe is a soft limit). |
| RPS park and unpark | Park writes only GEN6_RPNSWREQ (the idle frequency) and the parked PMINTRMSK; the mode and the interrupt limits are left. The frequency before the park is kept and requested again by unpark() with its normal mask (the section does not say what unpark requests). Events arriving while parked are dropped; requests and boosts while parked are applied at unpark. |
| RPS events in one interrupt | One decision per interrupt in the order the section lists: up threshold, else down timeout, else down threshold. The doubling step saturates at 256 (frequencies are 8-bit), which only matters when requests keep failing. |
| RPS interactive release | Leaving interactive mode re-runs the mode choice at the current frequency; with the hysteresis (leaving High needs f below the current frequency) the mode stays High until the frequency falls. Literal reading. |
| RPS limits | A Haswell pcode failure leaves RPe = RP1 and an overclocking-read failure the maximum at RP0 (counted in `pcode_failures()`); an overclocking limit below RPn is ignored. Ivy Bridge RPe is RP1 (the section gives RPe only for Haswell). |
| Bay Trail PMINTRMSK | The Bay Trail enable list does not write GEN6_PMINTRMSK; the unit writes 0xfffffffb at enable and park (only bit 2, the one event used, unmasked) so that the rule "bit 2 never masked" holds whatever the firmware left. |
| CCK divider change in progress | Section 15 says bits 12:8 differing from 4:0 means a change is in progress, and gives no wait. `IntelGen7Power` reads the clocks again after 100 us, at most 10 times, then fails the power-up with Busy. |
| Ring / IA table failure | Not fatal: the table only sets the LLC frequency floor. Its result is kept in `ring_table_status()`. Ivy Bridge needs the CPU's maximum frequency (the IA column): without it (`Gen7PowerConfig::cpu_max_mhz` 0) the table is not sent (IllegalData). N1 must pass the CPU's frequency. |
| Bay Trail RC6 order | Section 15 writes VLV_PCBR first (step 1), then GEN6_RC_CONTROL = 0; the wave 1 code writes RC_CONTROL = 0 first and VLV_PCBR after the thresholds, before the counter control and the final RC_CONTROL. RC6 is off in between either way. |
| RC6 residency on Bay Trail | Section 15's software counters sum RC6, RC6p and RC6pp; on Bay Trail 0x13810c is the media RC6 counter, not RC6p, so the unit reports the render RC6 counter alone there. Counters restart after S0ix / suspend: `suspend()` takes a last sample and the next one only takes a new base. |
| Software counter units | Engine and awake counters in ns, frequencies as MHz x seconds (the accumulated MHz x period), RC6 in ns. The section gives the identifiers' layout and that the other counters follow the engine range in its order (actual, requested, interrupts, RC6, awake: 0x100000 to 0x100004); the units are the unit's choice. |
| OA timestamp frequency | Reported (12.5 MHz) on Haswell only, the one chip with an OA unit; 0 on Ivy Bridge and Bay Trail. |
| OA equation operand order | The PerfCounters companion's text writes `n G READ`, its equations `G n READ` (`A 18 READ`, `GPU_TIME 0 READ`); the evaluator follows the equations (the group, then the index). `PERFCNT n` (LLC accesses and hits) is filled by the caller from MI_REPORT_PERF_COUNT in query mode; its counters are unavailable in a periodic stream. |
| OA configuration commands | The document does not limit an MI_LOAD_REGISTER_IMM; the unit writes at most 64 registers per command (the length field allows 128) and pads the list to an even dword count. |
| OA stream details | The buffer is a `Shared` GGTT object (LLC-coherent on Haswell). A tail inside a report waits for the rest; a caller buffer too small for the next report leaves it for the next read. A disable whose OACONTROL bit 0 does not clear in 50 ms keeps the stream open and the buffer allocated (the unit may still write it); the destructor does the same. Evaluation uses doubles (the unit is x86-64 only). |
| Index buffer end address | Section 11 says the vertex-buffer end address is inclusive; the unit writes 3DSTATE_INDEX_BUFFER's end the same way (start + bytes - 1). |
| Vertex fix-ups on Bay Trail | The Formats companion lists the 2_10_10_10 scaled / normalized / integer and the three-component 8/16-bit integer formats as vertex inputs on Bay Trail; section 11 names Ivy Bridge and Bay Trail for the fix-ups. The unit fixes them up on Bay Trail too (always correct, possibly slower). The fetched fourth component of a three-component integer format is replaced by STORE_1_INT. |
| Stream-output padding | A stream with fewer declarations is padded with hole entries whose component mask is 0 (skips nothing). At most 128 declarations per stream (the hardware's limit is not in the document; the field is 8 bits). |
| Indirect draw record | The document gives the 3DPRIM registers, not the record's layout: the offsets are the caller's, with the GL / Vulkan layouts as defaults; a non-indexed draw loads base vertex 0 by MI_LOAD_REGISTER_IMM. |
| End-of-batch flush on Haswell | "A flush" is read as a PIPE_CONTROL with render target flush, depth cache flush and CS stall. The PIPE_CONTROL rule function adds stall at scoreboard to the indirect-state-pointers disable (a CS stall without a flush). |
| Sampler fields | Base mip level is u4.1: whole levels 0 to 15 are written doubled. LOD preclamp is set (OpenGL) and the border colour mode is DX10/OGL. Haswell cube maps keep each coordinate's mode (the restriction is "before Haswell"); the cube surface control mode is left "programmed". Filter rounding is enabled for the coordinates when that filter is not nearest. |
| i915 topology | Gen7 has no EU fuse registers in the document: the facts spread the chip's EUs of section 3 evenly over its subslices (Haswell GT3: 2 slices x 2 subslices x 10). |
| S0ix register path | Every S0ix access goes through the IIntelGen7Mmio the caller gives; the driver passes the raw BAR (the GTLC registers are outside the wells and the GFX clock is forced on while the list is read and written). The release of the clock force writes back the read value without bit 2, so the status bit 3 is written too (it is read-only status). |
| S0ix failures | A suspend whose clock or allow-wake acknowledge times out is undone (wake allowed, clock force released) and fails; a resume that fails keeps the saved state for another try. The wells timeout and missing context bits of step 1 are only noted (`notes()`), as the section says. Section 15 does not say what to do when the allow-wake acknowledge does not come at resume: the registers are restored, the force released, Timeout returned. |
| Blitter commands without a layout | Section 13 gives the DW layouts of XY_COLOR_BLT, XY_SRC_COPY_BLT, XY_SETUP_BLT and XY_TEXT_IMMEDIATE_BLT (and XY_SETUP_CLIP_BLT's form); the unit encodes those. The mono-pattern, mono-source, pattern, pixel and scanline commands and the non-XY COLOR_BLT / SRC_COPY_BLT are in the opcode table (generated) but the document refers to Gen4Gen5.Commands.md for their fields and no consumer of the unit needs them; they are not encoded. |
| Blitter coordinates | The document says 16 bits; the unit keeps every coordinate at or below 0x7fff (the sources treat them as signed). The batch moves each piece's address to the piece (linear: to its first pixel; tiled: to its tile, keeping 4 KiB alignment), so a piece's coordinates stay below 16384 + one tile. |
| Overlapping blits | The document gives only the dummy XY_SETUP_CLIP_BLT (rule 5), not the direction the blitter walks one command in. The unit never lets a command overlap its own source: an overlapping copy inside one object is cut into strips no taller than the vertical move (or no wider than a horizontal move) and the strips run from the far end. Copies inside one object through two different layouts are refused (BadArgument) when their memory meets. |
| XY_TEXT_IMMEDIATE_BLT data | At most 254 inline dwords (an 8-bit length field, as in Gen4Gen5.Commands.md); the data must cover the rectangle (one bit per pixel, rows padded to a dword unless byte packed). |
| Wide-pixel fills | 8- and 16-byte pixels are copied as 32-bit pixels (section 13); a fill cannot carry their colour in one dword: Unsupported. |
| QPitch | Section 11 says the compact spacing ("the aligned height of the layer's chain") is used when the surface has one level or is not depth/stencil. That cannot be programmed: RENDER_SURFACE_STATE offers only ARYSPC_FULL (h0 + h1 + 12 x valign) and ARYSPC_LOD0 (level 0 only), and 3DSTATE_DEPTH_BUFFER has no spacing field. The unit follows the hardware fields, as mesa-amber's isl (`isl_choose_array_pitch_span`) does: LOD0 when there is one slice or a single-level colour surface; FULL for multi-level colour arrays and for every depth or stencil array (one level included). The document's sentence should be corrected. |
| Surface layout choices | Linear rows are padded to a cache line (64 bytes; the document gives no linear pitch alignment). A 1D surface defaults to linear, others to Y (display and valign-2-only render targets to X). The "8x higher than 4194304 / 4x higher than 8388608 rows" rule is read as the rows of the array layout (aligned height x layers x samples). A stencil surface's W pitch (64-byte multiple) is doubled for the hardware and its rows rounded to 64 (the same bytes as the Y allocation the section describes). 3D levels are aligned like 2D ones. Whether R32G32B32 surfaces may be tiled is not said; the unit allows it. |
| Compute facts from the reference | Not in the document, taken from mesa-amber (`brw_compiler.h` `encode_slm_size`, crocus `crocus_state.c`): the Gen7 shared-local-memory field is a power of two of at least 4 KiB in 4 KiB units (up to 64 KiB = 16); MEDIA_VFE_STATE number of URB entries and URB entry size 0 in GPGPU mode; CURBE allocation rounded to an even number of GRFs; MEDIA_CURBE_LOAD length rounded to 64 bytes. No MEDIA_STATE_FLUSH is written after the walker (the document names none). |
| Compute group size | A group is limited to the compute threads of one subslice (section 3) and to 64 threads by GPGPU_WALKER's 6-bit thread width counter; the right execution mask is the channels of the last thread. The MI_PREDICATE semantics (LOADINV loads the inverted comparison; SET / AND combine) are read from the field names of the Commands companion. |
| Haswell PS invocations | Not in the document: Haswell counts each pixel shader invocation four times (mesa-amber `crocus_query.c`, WaDividePSInvocationCountBy4); the query result is divided by 4 there. |
| Query snapshots | The document gives the registers, not when to read them: counters are stored after a CS stall with stall at scoreboard, occlusion with a depth stall, timestamps after a CS stall (as crocus does). The timestamp counter is 32 bits (section 5): timestamps are the low half, elapsed time wraps modulo 2^32 (about 343 s). |
| Sanitize reset position | Section 7 step 4 resets the GT before the GGTT is set up; the wave 1 `IntelMemGt` has no hook between its steps, so the unit's full reset (`IntelGen7Reset::reset_full`, rings stopped first) runs in the firmware hook, after the GGTT and the fences are written. The GGTT and fence registers are not touched by GDRST on Gen7, so the state is the same. |
| Fence numbers on NoSpace | A request refused with NoSpace after its fence number was taken leaves that number unused; the next breadcrumb signals past it, so a waiter on it never waits. |
| TAIL write without a wake | A request whose TAIL write found the GT asleep (NoWake) is reported to the caller but stays in the ring; it runs at the next TAIL write or is failed by the hang check. |
| Awake time | The software counter "awake" counts the time the device is not parked (section 15 gives the counter, not what awake means on Gen7). |
| Heartbeat on render | A render heartbeat runs in the kernel's default context, so a user context is switched out (and saved) by it; the next request switches back. |
| MSI | One 32-bit MSI vector to the APIC ID of core 0 (8-bit destination: an APIC ID above 255 or a vector above 255 falls back to polling); message lines cannot be returned, so the instance keeps its line for resume and restarts. Without the capability or a free line the periodic thread polls the interrupt registers every 5 ms. |
| CPU frequency | The ring/IA table's IA column uses CPUID leaf 0x16 (maximum, else base frequency), else the brand string's "@ x.xxGHz"; a hypervisor bit marks the device virtualized (no stolen memory). Neither is in the document. |
| VEBOX YUV-to-RGB matrix | The Video companion's YUV-to-RGB values (the VA driver's) put -0.813 on Cb and -0.392 on Cr in the G row and 1.569 on Cr in the R row, which is not BT.601 (G = Y - 0.392 Cb - 0.813 Cr, R = Y + 1.596 Cr) and contradicts section 19's test. The unit programs BT.601 with the columns in Y, Cb, Cr order (the order the R and B rows of the source imply). Unverified on hardware. |
| VEBOX gamut and vertex tables, statistics layout | Video companion section 10: the gamut compression / expansion tables and the vertex table are never filled by the only source, so their layouts are unknown; the gamut enables are never set, and the pages are still passed (as the source does). The statistics output is written by the engine to a caller surface whose layout is unknown; the unit does not read it. |
| VEBOX frame-store rules | The companion gives the output select and the second-field slot rule; three facts were settled in the reference tree (intel-vaapi-driver `gen75_vpp_vebox.c`): denoise alone without IECP writes to the denoised-output slot; the first-frame bit is never set without deinterlacing; for motion-adaptive / compensated deinterlacing the second field is a first frame when the first field ran without a reference. Slots that do not receive the caller's surface point at the stream's scratch surfaces. The NV12 Cr offset (DW5) is written 0, as the MFX surface rule 5 does. |
| VEBOX AOI block | Section 9 gives the AOI block's contents but not when it applies; the unit writes it whenever any IECP block is enabled. |
| MFX command lengths | Mesa's description files give AVC_IMG_STATE 14 dwords, AVC_SLICE_STATE 10, QM_STATE 34, MPEG2_PIC_STATE 2 and JPEG_HUFF_TABLE_STATE 831, while their own field placement needs more (AVC_IMG_STATE fields reach DW15 on Gen7 and DW16 on Gen7.5) or less. The unit uses the lengths of the Video companion (11, 18, 13, 53) and, for AVC_IMG_STATE, which the companion does not size, 16 and 17 dwords: the field extent, and the values the VA driver emits (intel-vaapi-driver `gen7_mfd.c` / `gen75_mfd.c`, read in the reference tree to settle the fact). |
| AVC_IMG_STATE values | Section 3 does not give them. From the reference tree (same files): DW1 = W x H - 1, DW2 = (H - 1) << 16 \| (W - 1) in frame macroblocks, DW3 the chroma QP offsets (5-bit two's complement), weighted prediction and bipred idc, image structure (0 frame, 1 top, 3 bottom); DW4 chroma format, CABAC in bit 7 (Mesa names it "Entropy Coding Sync Enable"), non-reference, constrained intra, direct 8x8, transform 8x8, frame_mbs_only, MBAFF, field; the rest 0. The companion should carry these values. |
| MPEG2_PIC_STATE values | Section 4 gives the length and Haswell's DW3 bit 31; the rest follows the field names of the MediaCommands companion, with DW3 the frame size in macroblocks minus 1 and DW2 the picture coding type, as the reference tree's `gen7_mfd.c` writes them. |
| Haswell long AVC_DIRECTMODE_STATE | Section 3 describes only the 69-dword form. The 71-dword layout (MediaCommands companion) holds one 64-bit buffer per frame store (the Haswell buffer, W x H x 128 bytes, covers both fields), DW33 their attribute, the current picture's buffer in DW34-35, DW36 its attribute, the 34 order counts from DW37. The unit fills it so; the bottom buffers are not used on Haswell. |
| JPEG workaround details | Section 6 step 2 gives the commands but not the 14 slice bytes; they are taken from the reference tree (`gen7_jpeg_wa_clip`: 65 b8 40 32 13 fd 06 6c fc 0a 50 71 5c 00) and should be added to the companion. The workaround is an AVC picture, so it also gets the two flat 4x4 QM states section 3 step 4 always requires (the reference emits them too); its bitstream object carries bit 7 like every AVC slice of section 3 (the reference leaves it clear; one intra macroblock has no previous skipped macroblock either way). It runs before every JPEG picture on all three chips (the companion: "the Haswell file carries the same workaround"). |
| JPEG block counts | Step 4's per-sampling rule is applied to the width and the height alike (4:1:1 counts 4 x ceil(size / 32) rows too), as the reference tree's `gen7_mfd_jpeg_pic_state` does; the step is ambiguous on it. |
| MFX position field widths against 4096 x 4096 | Rule 6 says the driver accepts pictures up to 4096 x 4096, but AVC_SLICE_STATE's next-slice row field is 8 bits (the last slice's next row is the picture's row count, at most 255: 4080 lines), the phantom tail's macroblock number 15 bits, and Ivy Bridge's MPEG-2 macroblock count and positions 7 bits (127 macroblocks: 2032 pixels per row; Haswell 8 bits). The unit refuses what does not fit (BadArgument) rather than truncate. Unverified on hardware. |
| AVC phantom tail flags | Section 3 step 7 gives the tail phantom's position, number and next position, not its last-slice flags; the unit writes the doc's values (DW6 0) and keeps the last real slice marked last. When a tail is missing is the caller's to say (`AvcDecodeJob::tail_missing`): the batch builder does not count macroblocks. |
| MFX memory-object control | The address dwords' cacheability (Gen7) and MOCS (Haswell attribute dwords) are left 0, the page table entry's caching, as the source writes them. |
| PIPE_CONTROL rule conflicts | Section 11's rules can contradict each other for some requests (a CS stall with only a depth stall is fine; a CS stall with nothing gets stall-at-scoreboard, which must not meet a depth stall or a render-target flush). The rule function splits a request into the commands the rules allow, in a fixed order (flushes first, then stalls, then the post-sync write), and rejects what no split can satisfy (global snapshot count reset; store-data-index without a post-sync operation). |
| Bit-6 swizzle of the CPU's tile walk | Section 9 says a driver that reads tiled pages directly must apply the same swap as the memory controller, not which one. The video engine's detile / tile walk takes bit 6 xor bit 9 of the offset for Y tiling (the 4 KiB-aligned buffers make it the physical address's), the rule Linux names I915_BIT_6_SWIZZLE_9 for Y tiles (not from the document). Unverified on a swizzling machine. |
| VME surface state (advanced form) | The Media companion names the VME's surfaces but not the 8-dword advanced SURFACE_STATE they take (the media pipeline's "surface state 2"). The unit writes DW0 the base, DW1 width - 1 in bits 17:4 and height - 1 in 31:18, DW2 the tile walk (bit 0), tiled (bit 1), pitch - 1 in bits 20:3, MOCS in 25:22, interleaved chroma (bit 27) and the format (bits 31:28, 4 for planar 4:2:0), DW3 the Cb row in bits 14:0, the rest 0: the layout of intel-vaapi-driver's `gen7_surface_state2` (i965_structs.h, read in the reference tree to settle the fact). The companion should carry it. Unverified on hardware. |
| Gen7 VME cost tables and search path | The Vme companion gives the message fields, not the values a driver puts in them. The unit uses the Gen6 encoder's VME state values of Gen6SandyBridge.Video.md (0x4A mode and MV costs, 0x21110100 / 0x61514131) for every QP band and on Haswell's cost table, and a search path of its own: a square spiral of 56 unit steps (8 x 8 positions) from the window's centre. The VA driver's per-QP tables were not consulted. Encoding quality is unmeasured against hardware. |
| VME records into PAK objects | Which bits of the VME response's DW0 the PAK object's inter-mode dword takes (sub-shape and sub-prediction modes, bytes 25-26 of UNIOutput) is not in either companion; the unit passes DW0 as the PAK object's mode dword and bytes 1-2 of DW6 as its sub-modes. Unverified on hardware. |
| VME reference window | The 48 x 40 window's origin is the unit's choice: (-16, -12) from the macroblock, moved so the window stays inside the picture where the picture is large enough. The vectors therefore reach at most 16 pixels sideways and 12 up or down. |
| Encoder rate control | EncoderConfig has a quality and no bit rate, so the session codes at a fixed QP from the quality (as the Gen9+ VDEnc session of the tree does). Step 5's "the coded size violates the HRD model" is applied to the one limit the session has: the coded buffer (the raw picture plus 64 KiB). A picture that overflows it is coded again at QP + 6 with AVC_IMG_STATE's non-first-pass bit until it fits or QP 51 still does not (the picture is then refused). The VME results are reused for the further passes. |
| Encoder level and output delay | The SPS carries no VUI, so a decoder sizes its picture buffer from the level (`avc_encoder_level`: the lowest level of Table A-1 whose MaxFS takes the picture) and may hold pictures back before output; the session itself holds nothing back. Writing `max_dec_frame_buffering` needs a VUI writer in `IntelGen7AvcHeaders`. |
| MPEG-2 quantiser matrices | Section 4 step 3 sends the two QM states "when the stream loads matrices"; the engine keeps nothing between batches, so the session sends the matrices in force (loaded or default) with every picture. Equivalent for a stream that loads them; unverified whether the engine has defaults of its own. |
| AVC tail phantom in a session | Section 3 step 7 adds a phantom slice when the slices stop before the end of the picture. Where a slice ends is only known once its macroblocks are decoded, which neither the stream parser nor the engine's long-format interface tells the driver, so the session never asks for the tail phantom (`AvcDecodeJob::tail_missing` false); a picture missing its last slices is decoded as far as its slices go. The head phantom (first slice not at macroblock 0) is emitted. |
| Direct MVs of "non-existing" frames | The document does not say what the engine expects in the direct MV buffer of a frame inferred for a gap in frame_num; the session zeroes it (the CPU decoder reads such a frame as intra, 8.2.5.2 leaves the motion open). Unverified on hardware. |
| JPEG 4:4:4 on the engine | JPEG_PIC_STATE has an input format for 4:4:4, but the MediaCommands companion's SURFACE_STATE formats have no planar 4:4:4 surface (only PLANAR_420_8, PLANAR_411_8 and PLANAR_422_8) and the Video companion does not say which surface the driver uses for it. 4:4:4 files are decoded on the CPU (`Gen7JpegRefusal::Sampling`). |
| JPEG 4:2:2 vertical on the engine | The inputs "4:2:2 vertical with 2 / 4 Y blocks" (Y 1x2, or Y 2x2 with the chroma 2x1) have full-width, half-height chroma planes, which none of the planar surface formats describes, and the Video companion does not settle their plane layout. Decoded on the CPU. |
| JPEG files of several scans | The Video companion gives one MFD_JPEG_BSD_OBJECT per scan with the scan's position in MCUs, but not how the engine walks a non-interleaved scan of a picture that is not a whole number of MCUs (its blocks per row are counted from the component's own size, which JPEG_PIC_STATE does not carry), nor whether Huffman tables may be loaded again between scans. Files with more than one scan (baseline non-interleaved) are decoded on the CPU (`Gen7JpegRefusal::Scans`). |
| JPEG surface size | The Video companion does not say which size the driver gives SURFACE_STATE for a JPEG output; the session gives the plane size that covers both the MCU grid and JPEG_PIC_STATE's frame in blocks (step 4 rounds some heights past the grid), so no block the engine might write falls outside the surface. Unverified on hardware. |
| VEBOX processing requests (I4 wiring) | No upper interface takes video-processing requests from a device: `IVideoCodecDevice` (src/Hardware/VideoCodec, shared) has decoders and encoders only, and `video_process()` runs on the CPU. `IntelGen7VeboxStream` is complete and tested against the VEBOX model; reaching it needs a processing entry point in the shared interface (R15). |
| VC-1 picture-state derivation | Video companion section 10 leaves out how MFD_VC1_LONG_PIC_STATE's fields follow from the syntax. Resolved from the reference VA driver (intel-vaapi-driver gen7_mfd.c, read to settle the facts, not copied): sizes and the bit plane pitch minus 1; "MV Mode" (DW2 11:8) = 8 for half-pel bilinear plus FASTUVMC for P and B pictures; the unified MV mode 1MV 1, half-pel 2, half-pel bilinear 3, mixed 0 (MVMODE2 under intensity compensation); CONDOVER none / all / select as 0 / 2 / 3; the B scale as 256 x BFRACTION (the numerator times 256 / denominator rounded, the CPU decoder's table); implicit quantizer = QUANTIZER 0; VOPDQUANT: DQUANT 2 configuration 1 mask 0xF, DQUANT 1 without DQUANTFRM none, all macroblocks 2 or (DQBILEVEL) 3, four edges 0xF, double edge 0x9 for edge 3 else 0x3 << edge, single edge 1 << edge; overlap smoothing as 8.5 (Advanced: P at PQUANT 9 and above, I / BI then or with CONDOVER; Simple / Main: not B, PQUANT 9 and above); the luma AC set TRANSACFRM2 for intra pictures, TRANSACFRM otherwise; without VSTRANSFORM (and for intra pictures) one 8x8 transform for the picture; DMV valid when the backward reference is a coded P picture. Unverified on hardware. |
| VC-1 macroblock layer position | Section 5 step 5 counts the header bytes after removing emulation-prevention bytes and starts the engine on the stored unit past them. When a run of zeros crosses into the first macroblock byte (the header ends inside 00 00 03, or the layer begins 00 03 after a header ending in 00) the engine, counting zeros from its start, would take a prevention byte for data or data for one; the reference driver's fix (clearing the 03 and starting on it) still fails for 00 00 03 00 03 0x (found by IntelGen7MfxTest's fuzz case). The unit writes each unit from the first macroblock byte on, escaped afresh with a zero count that starts there (`vc1_engine_unit`), which is the stored bytes in every other case. Unverified on hardware. |
| VC-1 interlaced sequences on the engine | The builders take field and frame-interlaced pictures (field rows, second-field slots, per-field compensation records), but the CPU decoder's offload interface gives an offloaded interlaced picture only the header as far as UVSAMP and no bit planes (`vc1::PictureHeader` comment, src/Hardware/VideoCodec/Software, shared), while the long-format picture state needs every field of the picture layer: such sequences are refused in `accepts()` and decoded on the CPU, whole sequences at a time (R16). |
| VC-1 skipped pictures | Section 5 decodes a skipped picture on the engine with every macroblock marked skipped. The CPU decoder copies the frame itself and gives no position for the (empty) macroblock layer of a skipped picture (`unit_info` is not filled for it), so the session copies the reference's surface into the picture's instead of running a batch (R16). B pictures after it read no direct vectors from it. |
| VC-1 range reduction on the engine | The CPU decoder never offloads range-reduced sequences (Main profile RANGERED: "no engine's handling of them has been checked against a reference"); the picture state has the fields and `vc1_pic_state` writes them, but no session picture uses them. |
| MPEG-2 encode PAK object | The MediaCommands companion gives MFC_MPEG2_PAK_OBJECT as eight opaque inline dwords, and the Video companion section 7 says only "MFC_MPEG2_PAK_OBJECT per macroblock"; neither Gen6SandyBridge.Video.md nor any other document of the tree lays them out, nor MPEG2_PIC_STATE's encode values. MFC_MPEG2_SLICEGROUP_STATE and the MPEG-2 end marker are built; an MPEG-2 encoder is not offered. |
| AVC encode: values taken from the Gen6 encoder | The Video companion names the commands of steps 2 and 3 without their values; the unit takes them from Gen6SandyBridge.Video.md section 5 where the Gen7 layout has the same field at the same place (PIPE_MODE_SELECT stream-out, the AVC_IMG_STATE limits and bit-rate words, AVC_SLICE_STATE's insertion and rate-control bits, the insert-object flags, the PAK object's dwords). Two Gen6 facts do not carry over and are not used: AVC_IMG_STATE DW3 bit 12 (set by the Gen6 driver) is weighted prediction in the Gen7 layout and stays clear; DW5 bit 16 ("frame-size rate control") is the Gen7 non-first-pass bit and is set only on a re-encode. The tails set both the last-header and end-of-slice bits; the Gen6 text gives the tail's dword count and valid bits only. Insert payloads hold the stream bytes in memory order. |
| AVC encode: Haswell long-form PAK-BSE bound | The companion's Gen7.5 IND_OBJ_BASE_ADDR_STATE lists the PAK-BSE address (DW21) but no upper bound; every other object of that form has its bound three dwords after its address, so the bound is written in DW24. |
| AVC encode: macroblock target and maximum size | PAK object DW10 holds a maximum and a target size per macroblock; no source gives the driver's values. They are inputs of `AvcPakMacroblock` (0 by default) for the session to choose. |
| MPEG-1 on the MFX engine | The Video companion describes MPEG-2 only (the VA driver offers no MPEG-1 profile): MPEG-1 sequences are decoded on the CPU. |
| Bay Trail display | Refused (`Gen7DisplayError::SharedSideband`) until DisplayLegacy shares the unit's IOSF transport (R12): the two transports would interleave doorbell transactions while RPS runs. Not a hardware limit; the Valleyview path of DisplayLegacy itself is tested in its own unit. |
| Haswell scan-out level without eDRAM | Sections 9 and 12 name the scan-out level for Ivy Bridge, Bay Trail (uncached) and Haswell eDRAM parts (write-through, 0x7) only; Haswell without eDRAM uses uncached (0x0), the rule of the other chips. Unverified on hardware. |
| 3D front-face winding | The document does not say in which coordinate system 3DSTATE_SF / CLIP's front winding is counted. The device maps the interface's counter-clockwise "as seen on screen" (+Y down) to the CCW setting directly, as Vulkan drivers do for the same convention. Unverified on hardware. |
| 3D context state across submissions | Whether the L3 configuration and INSTPM survive in the context image is not said; the device runs its privileged start-up batch before every pass, so nothing depends on it. |
| PS kernel slot with 16-pixel dispatch only | The 3D device and the rectangle draws enable only the 16-pixel dispatch and put the kernel in kernel start pointer 0 (the document does not give the slot rule; see "PS kernel slots"). Unverified on hardware. |
| Display events during the display's bring-up | The GT owns the tree until DisplayLegacy's `initialize()` returns: a display event in that window is acknowledged by the GT's handler (section 14 step 3, no display to hand it to) and lost to DisplayLegacy, whose bring-up detects the connectors itself. |

## Integration requests

The unit compiles and passes its tests without any of these; each is a change to the wave 1 MemoryAndSubmission unit (`hardware::intel_mem`),
pinned by a test so the fix shows up as a test to update.

| # | Where | Request | Pinned by |
|---|---|---|---|
| R1 | `IntelMemGgtt` / `ggtt_encode` | Ivy Bridge `CacheLevel::Cached` gives cache value 3 (L3 + LLC); section 9 wants LLC only (2) for shared objects. Add a level for it (or make Cached 2 on Ivy Bridge). The unit encodes its own entries with `IntelGen7Memory::encode_pte` meanwhile. | IntelGen7MemoryTest `wave1 compare` |
| R2 | `IntelMemAliasingPpgtt` | The scratch page table must be read-only on Bay Trail (section 9: PPGTT entries carry bit 1 writable there). | IntelGen7MemoryTest aliasing case, BYT |
| R3 | `IntelMemAliasingPpgtt` | On Haswell with eDRAM the leaf entries use cache value 0x8; section 9 says PPGTT entries must stay below 8 (use 0x2). | IntelGen7MemoryTest aliasing case, 0x0d22 |
| R4 | `IntelMemForcewake::sleep` | After the release write, read a register outside the well (section 6) so the write is posted before the next wake. | IntelGen7ForcewakeTest `test_haswell` access sequence |
| R6 | `IntelMemInterrupts` (SandyBridge scheme on gen 7) | Against section 14: GTIMR is all-ones but the parity bits and an engine's user bit is unmasked only while it has a waiter (wave 1 unmasks all user bits at `enable()`); GTIER needs the parity bits; RING_IMR must be read back before GTIMR/PMIMR change and the render RING_IMR keeps the parity bits unmasked; PMIMR bit 10 only while VEBOX waiters exist; the IIR clear has a read between its two writes; parity bits are not reported. The unit uses `IntelGen7Interrupts` instead. | not pinned (the unit does not use it on Gen7) |
| R7 | `IntelMemReset` gen 7 | `reset_full` writes GDRST without stopping the rings first (section 15 step 1, section 10 "Stopping a ring"); `reset_engines` returns Unsupported before gen 8 although Gen7 has GDRST bits 1 to 4. The unit uses `IntelGen7Reset`. | not pinned (the unit does not use it on Gen7) |
| R8 | DisplayLegacy `DisplayInterrupts` (Vlv and Ivb layouts) | (a) Bay Trail: section 14 reads GTIIR, GEN6_PMIIR and VLV_IIR first and returns without a write when all are 0; `handle_vlv` toggles the master unconditionally. (b) `handle()` uses waiting register accesses; on Gen7 the BAR is the serialized one (C5) whose lock a thread on the same core may hold, so the unit runs the display's handler in its thread half (H1). Try-forms (or a non-blocking `DisplayIo`) would let it run in the interrupt routine, with less latency for vblank events. (c) SDEIER is saved and restored on Haswell too (section 14 names Ivy Bridge with a PCH); harmless. | not pinned |
| R9 | `IntelMemRps` on gen 7 | Against section 15: (a) the power band is chosen from the frequency alone (`band_of`: RPe and the soft maximum), without the Gen7 hysteresis (Low to Between when f > RPe + 1 and f > cur; Between to Low when f <= RPe and f < cur, to High when f >= RP0 and f > cur; High to Between when f < (RP1 + RP0) / 2 and f < cur; then forced Low at the minimum, High at the maximum, High while interactive); (b) GEN6_PMINTRMSK is a fixed value instead of ~(wanted events for f) with bit 2 clear; (c) GEN6_RP_INTERRUPT_LIMITS always carries min << 16 (section 15: only when f <= min); (d) enable requests the idle frequency, section 15 the efficient one; (e) no park / unpark that keeps the frequency to come back to. The unit uses `IntelGen7Rps`. | not pinned (the unit does not use it on Gen7) |
| R10 | `IntelMemRingEngine::start` on gen 7 | Against section 10 "Ring bring-up": the status page register is not read back (step 2), the TLB flush runs whether or not the ring is idle (step 4), RING_PP_DIR_DCLV / PP_DIR_BASE / RING_MODE_GEN7 bit 9 are not loaded (step 6), and HEAD is not written again until it reads back (step 7, Haswell). The unit uses `IntelGen7Rings`. | not pinned (the unit does not use it on Gen7) |
| R11 | `IntelMemCommandParser` gen 7 trampoline | On Haswell the trampoline's chained `MI_BATCH_BUFFER_START` must carry bit 13 alone (section 10 step 3; MemoryAndSubmission.md 17.1 says the same); `parse_batch` writes the ring's form (bits 8 and 13). `scan_batch` rewrites that dword. | IntelGen7BatchScanTest (the bit 8 check after the rewrite) |
| R12 | DisplayLegacy `DisplayDeviceConfig` | Take the family unit's `Sideband` (one transport, one set of locks) instead of making its own in `IntelDisplayLegacyDisplayDevice`. On Bay Trail the GT's RPS work talks to the Punit and the CCK through the unit's transport at run time while the display talks to the DPIO, the Punit and the CCK through its own: two transports on one IOSF doorbell interleave transactions. Haswell's pcode mailbox is shared the same way (IPS, D_COMP), but the GT uses it only during its bring-up and resume, before the display's. Until then `IntelGen7Display` refuses Bay Trail (`SharedSideband`; `Gen7DisplayConfig::shared_sideband` is the switch for when it lands). | IntelGen7DisplayTest refusals (SharedSideband) |
| R13 | DisplayLegacy `identify()` | Mesa's two extra Bay Trail IDs 0x0155 and 0x0157 (section 1) are not in the table, so their display is NotIdentified. | IntelGen7DisplayTest refusals, IntelGen7DeviceTest `test_start` (Bay Trail board 0x0155) |
| R14 | `SystemVideoCodecs` / `DriverHost` (contract 4.6) | `IntelGen7Instance::video_codec()` is a pointer the instance owns; `SystemVideoCodecs::add_device` takes ownership. The integrator chooses the adapter or a non-owning add (as for every unit). | IntelGen7VideoTest `test_device` |
| R15 | `IVideoCodecDevice` / `VideoProcess.hpp` (src/Hardware/VideoCodec) | Add a video-processing session to the device interface (for example `create_processor(const VpOutput&, ...)` returning an `IVideoProcessor` with `process(output, streams)` taking the `VpStream` / `VpOutput` descriptions of `video_process()`, and a capability mask of the operations it does in hardware: colour conversion, ProcAmp, denoise, deinterlace with its modes and field order), so a GPU's VEBOX can take D3D11 / VA-style processing requests and the system can fall back to `video_process()` for the rest. The unit would answer it with `IntelGen7VeboxStream` on Haswell (CSC, ProcAmp, denoise, bob / motion-adaptive / motion-compensated deinterlacing, NV12 and YUY2 in, the surface formats of the Video companion section 8 out). | IntelGen7VeboxTest (the stream is complete; nothing calls it) |
| R16 | `vc1::Core` / `vc1::OffloadPicture` (src/Hardware/VideoCodec/Software/Vc1Core.hpp, Vc1Syntax.cpp) | (a) For an offloaded interlaced picture, parse the whole picture layer (every field of `PictureHeader` below RNDCTRL, both fields' headers of a field pair) and describe its bit planes (FIELDTX, FORWARDMB, the field pictures' planes) as for progressive pictures, instead of stopping at UVSAMP; the unit's builders already take field and frame-interlaced pictures. (b) Give a skipped picture's frame unit and the bit position after its header in `unit_info`, so the engine can decode it (section 5) rather than the session copying the reference surface. | IntelGen7Vc1Test `test_on_cpu` (interlaced streams with no batch), the skipped-picture count in `compare_stream` |
| R5 | `IntelMemForcewake` Ivy Bridge legacy mode | `FORCEWAKE` 0xa18c is not a masked register: write 1 and 0 (section 6), not 0x00010001 / 0x00010000. Bit 0 is the same, so the effect matches; upper bits are reserved. | IntelGen7ForcewakeTest `test_ivybridge_legacy` |

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell --test IntelGen7CommandsTest
python3 -I src/Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/generate_tables.py      # regenerate the headers
```

Tests: IntelGen7PlatformTest, IntelGen7WorkaroundsTest, IntelGen7CommandsTest, IntelGen7PipeControlTest, IntelGen7AccessTest (with
real threads), IntelGen7ResourcesTest, IntelGen7SerializedTest (threads), IntelGen7MemoryTest, IntelGen7ForcewakeTest,
IntelGen7PcodeTest, IntelGen7StolenTest (threads), IntelGen7L3Test, IntelGen7UrbTest, IntelGen7StateTest, IntelGen7ParityTest
(threads), IntelGen7InterruptsTest (threads), IntelGen7ResetTest (threads), IntelGen7ErrorStateTest (threads), IntelGen7CompletionTest
(threads), IntelGen7ResidualClearTest, IntelGen7RequestsTest, IntelGen7RpsTest (threads), IntelGen7PowerTest, IntelGen7PmuTest
(threads), IntelGen7I915Test, IntelGen7S0ixTest, IntelGen7BlitterTest, IntelGen7VeboxTest, IntelGen7MfxTest, IntelGen7ComputeTest, IntelGen7QueryTest, IntelGen7SurfaceTest,
IntelGen7PpgttTest (threads), IntelGen7BatchScanTest, IntelGen7TablesTest, IntelGen7GtTest, IntelGen7DefaultContextTest,
IntelGen7HangTest (threads), IntelGen7DepthTest, IntelGen7FastClearTest, IntelGen7OaTest, IntelGen7DrawTest, IntelGen7DeviceTest
(threads: the deferred work and the periodic thread), IntelGen7StageStateTest, IntelGen7DisplayTest, IntelGen7GraphicsDeviceTest (the
encoder, the 3D device on the board model), IntelGen7VideoTest (the MPEG-2 sessions on the board model with the MFX stand-in; reads the
conformance streams `tests/data/mpeg2_*.m2v`), IntelGen7AvcTest (the H.264 sessions on the board model with the AVC stand-in; reads
`tests/data/h264_*.h264`), IntelGen7Vc1Test (the VC-1 sessions, `tests/data/vc1_*`), IntelGen7JpegTest (the JPEG reader and the
Motion JPEG session), IntelGen7MfcTest (the AVC PAK batches and packed headers), IntelGen7VmeTest (the VME kernels and media batch
on the media-pipeline and VME model of `tests/FakeIntelGen7Eu.hpp`), IntelGen7AvcEncodeTest (the H.264 encoder session on the board
model: the VME model on the render ring, an MFC stand-in coding with the CPU's H264PictureEncoder on the video ring, the packets decoded
by the CPU decoder). The threaded tests (Access, Serialized, Stolen, Parity,
Interrupts, Reset, ErrorState, Completion, Rps, Pmu, Hang) were also built by hand with `-fsanitize=thread` under
`build/hosttmp/IntelGen7` (TMPDIR there): no reports.

Last check output (wave 2, third round, independent review after pass 1; `--clean`, 61 sources, 0 warnings; IntelGen7InterruptsTest
and IntelGen7CompletionTest rebuilt with `-fsanitize=thread` under `build/hosttmp/IntelGen7/tsan`: no reports):

```
compile x86_64: ok (61 sources, 0 warnings)
test IntelGen7PlatformTest: passed
... (49 more tests: passed)
test IntelGen7Vc1Test: passed
test IntelGen7VmeTest: passed
test IntelGen7AvcEncodeTest: passed
driver-unit-check: IntelGen7 passed
```
