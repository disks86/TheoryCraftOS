# Intel Gen6 Sandy Bridge (HD Graphics 2000/3000): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge` (manifest `Driver.unit`, name `IntelGen6`, namespace
`hardware::intel_gen6`) is the wave 2 family unit for the Sandy Bridge graphics core. It is written from
[docs/Hardware/Intel/Gen6SandyBridge.md](../../Intel/Gen6SandyBridge.md) and its companions (Commands, State, Formats, GoldenState,
Video, Blitter, ContextImage). It builds on the wave 1 unit MemoryAndSubmission (`IntelMem`: forcewake, register access, the GT FIFO,
the pcode mailbox, stolen memory, GGTT, aliasing PPGTT, fences, ring-buffer engines, interrupts, RC6, RPS, reset and the GT bring-up
order, `IntelMemGt`) and DisplayLegacy (the display, `needs:` in the manifest), and will use ExecutionUnitIsa (the EU kernels) where
the checklist reaches them.
It is built for the x86-64 image only (`arch: x86_64`: Sandy Bridge is an integrated part of Intel Core processors of 2011).
**It has never run on hardware**, and no QEMU machine has a Sandy Bridge GPU: everything is checked against register and command
models written from the document.

State: implementation pass 6 of 6. Pass 1 wrote this checklist, the generated tables (A1), identification and probe sizes (A2 to A4),
the GT set-up sequences of section 7.3 (B1, B3 to B8) and the command encoders of the submission path (D1 to D6). Pass 2 added the
tiling and surface layout of 9.5 to 9.8 (C2, C4, C5), the engine start and stop of 7.4 and 10.7 (D7, D8), the power-controller
commands of 5.7 (B2), and checked IntelMem's RC6 programming and ring-frequency table against 15.1 and 15.3 (F1, F3). Pass 3 added the
interrupt banks and the fast routine of 14 (E1), error capture and clearing (E2), the full GT reset of 15.5 steps 1 to 9 (F4 except the
replay of step 10), the RPS algorithm of 15.2 (F2), and the composed GT `IntelGen6Gt` over `IntelMemGt` with the GGTT and aliasing PPGTT
wired in (C1, C3), suspend and resume of the GT (F6 without runtime power management) and the default context's image allocation (D11,
whose golden batch is still to come). Pass 4 added the request path `IntelGen6Requests` (D9): breadcrumbs, fences, waits, software
ordering between engines and busy tracking; hardware semaphores (D10); the golden state batch, the default and kernel contexts and
context copies (D11); the context image layout and its reader (D12); request replay after a reset (F4 step 10); heartbeat hang detection
with the release of a lost semaphore wait (F5); idling into the kernel context before suspend and runtime park/unpark (F6). They are
checked against a command-streamer model (`tests/FakeIntelGen6Streamer.hpp`) that executes the rings. Pass 5 added the OA unit of
15.8 (F7), the blitter commands with every rule of the Blitter companion and the Y-tiling select (H1, H2), the i915 facts of section 17
(K2), and the registration and driver instance (K1): PCI matches, start/stop/suspend/resume, BAR sizing, MSI or polling, the firmware
plane kept, the heartbeat thread and `probe()`. Pass 6 added the command and state encoders of the 3D pipeline (G1 to G9): the
render batch and its state buffer, STATE_BASE_ADDRESS with its bracketing and the batch set-up, every draw-state item of 11.4 with the
guard band, URB allocation with the GS-off flush, vertex input with the format fix-ups, depth/stencil/HiZ with the HiZ operations and
their tracking, stream output, surface and sampler state, queries, and rectangle draws with the W-tile and MSAA transforms. The
review after pass 6 added the media pipeline of the render engine (I1: the Video companion's section 4). Round 2, pass 1 added the
MFX video commands and the MPEG-2, AVC and VC-1 decode batches of the Video companion's section 3 (I2: `IntelGen6Mfx`,
`IntelGen6Decode`) and the display through DisplayLegacy (J1: `IntelGen6Display`, created by the instance, on the shared interrupt).
The `IGraphicsDevice` backend that drives the 3D encoders (G10), AVC encode (I3) and the `IVideoCodecDevice` over the decoders (I4) are
not done yet (see the open gaps). `scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge` passes:
29 sources compiled with the kernel flags, 0 warnings, 26 tests passed under ASan and UBSan (TSan: see the open gaps).

## Checklist

Derived from section 18 of the document and from every other section, in bring-up order. `[x]` done and tested, `[ ]` remaining,
`[gap]` recorded under "Open gaps" with its cause. Section numbers are those of the hardware document.

### A. Tables and identification (1, 4, 5, companions)

- [x] A1 `generate_tables.py`: `IntelGen6Registers.hpp` (every register row of section 5 and the registers sections 9.6, 10.6, 13.3,
      14.1, 15.8 name in their text, 153 in all, with read-only / forcewake / masked / 64-bit flags), `IntelGen6CommandTables.hpp` (all 95
      instructions of the Commands companion: header, length, bias, engines, every field and named value), `IntelGen6StateTables.hpp`
      (8 enumerations, 19 structures, 13 genxml registers), `IntelGen6FormatTables.hpp` (169 surface formats with their capabilities).
      The script checks counts, header/length agreement and field overlaps.
- [x] A2 PCI IDs of section 1 (7 devices, desktop/mobile/server, GT1/GT2), per-tier limits (EUs, threads per EU from the PRM, VS/GS/WM
      thread maxima, URB size and entry limits), the 3D pipeline limits, engine set, timestamp rate, DMA width (`IntelGen6Device`).
- [x] A3 Probe sizes (7.1 step 3, 18 item 1): GMCH control GGMS/GMS and BSM through `intel_mem::decode_gtt_size`/`decode_stolen_size`,
      the aperture plausibility check (power of two, at least a page, at most the address space), stolen memory with a base below
      4 GiB. Every GMCH word is tried. The reserved top of stolen memory (GEN6_STOLEN_RESERVED) is left to `intel_mem::probe_stolen`,
      which reads it when C1 wires stolen memory into the device.
- [x] A4 The pre-production blitter quirk (16: revision below 8 must not use the blitter).

### B. Register access and GT set-up (6, 7.1, 7.3, 9.6)

- [x] B1 Forcewake, the GT FIFO and register access through `IntelMemUncore` for `Platform::SandyBridge` on the unit's own GT model:
      the set-up holds the render well once for all of 7.3 (one wake, request 0x00010001), stops with NoWake when the acknowledge never
      comes or the FIFO never drains, and Dead on all-ones reads; two threads running the set-up at once.
- [x] B2 Pcode mailbox commands of 5.7 through `IntelMemPcode` (`IntelGen6Pcode`): RC6 voltage IDs read and write with their byte
      layout, the 450 mV rule (raise to 41, other bytes kept), the minimum-frequency entry write and read, the overclocking word;
      voltage ID arithmetic; every completion code (0, 1, 2, 3, 0xFF, unknown), busy before the command (nothing written), the 500 us +
      20 ms read and 250 us + timeout write waits, a dead device, four threads sharing the mailbox.
- [x] B3 Clock gating, 7.3 step 1 (UCGCTL1 OR-ed, UCGCTL2 written whole), MCH_SSKPD WM0 check.
- [x] B4 Render workarounds, 7.3 step 2 (MI_MODE bits 14 and 6, GFX_MODE bit 13, 3D_CHICKEN bit 10, 3D_CHICKEN3 bits 5 and 1, GT_MODE
      0x02800200, CACHE_MODE_0 bit 5 cleared), in the document's order.
- [x] B5 Context workarounds, 7.3 step 3: by MMIO, and as MI_LOAD_REGISTER_IMM for a new context's first batch (with the MI_NOOP that
      must precede a register load, 10.4).
- [x] B6 Bit-6 swizzling, 7.3 step 4 and 9.6: the decision (firmware's DISP_ARB_CTL or the MAD_DIMM comparison), the three enables, and
      the CPU-side address transform for modes 9 and 9/10.
- [x] B7 Per-process GTT enables, 7.3 step 5 (GAC_ECO_BITS, GAB_CTL, GAM_ECOCHK read-modify-write, GFX_MODE bit 9).
- [x] B8 Read-back of every register the set-up wrote (18 item 7): `verify()` names each that does not hold its bits (tested with
      registers that do not latch).

### C. Memory (9)

- [x] C1 GGTT through `IntelMemGgtt` (Sandy Bridge entry format, scratch page, last-page guard, GFX_FLSH_CNTL), wired into the device
      by `IntelGen6Gt` (stolen memory from the configuration space, the firmware framebuffer range kept, every entry on the scratch page,
      rings in the aperture and uncached, status pages and the PIPE_CONTROL page LLC); the shadow rewritten on resume.
- [x] C2 Fences through `IntelMemFences`: 16 registers at 0x100000 + 8 n, the bit layout of 9.5, the update order (low 0, read back,
      high, low, read back), clearing (7.2 step 5), restore after resume, the 0x400-unit pitch limit; `fence_region()` turns an X/Y
      surface layout into the region to fence.
- [x] C3 Aliasing PPGTT through `IntelMemAliasingPpgtt`, the directory reload rules of 9.2 and the PPGTT erratum (GGTT binding of MI and
      PIPE_CONTROL targets): `IntelGen6Gt::bind()` maps every object at the same address in the GGTT and the PPGTT, and
      `consume_directory_reload()` tells each engine's next request to reload PP_DIR_BASE after a change, a reset or a resume.
- [x] C4 Tiling (`IntelGen6Layout`): X, Y, W byte-in-tile formulas (checked against a second reading of the 9.7 prose and as
      bijections), tile addresses for every mode, the W-tile pitch rule, the CPU-side swizzle per tiling, pitch validation, no wrap.
- [x] C5 Surface layout (9.8): the alignment table, the gen4 2D layout (1D, 2D, cube) with QPitch and its MSAA +4 rule, compressed
      formats, the gen4 3D layout, the gen6 stencil/HiZ layout, 4x interleave, row pitch (tile, element, 64-byte scanout), size, image
      positions, hardware addresses (tile offset and intra-tile remainder) and CPU element offsets; every rejection of section 1 and 9.8.

### D. Submission (10)

- [x] D1 PIPE_CONTROL encoder (4- and 5-dword forms) with every rule of 11.9 checked (post-sync GGTT, depth stall alone, CS stall
      companion, TLB invalidate needs post-sync and CS stall, no flush with invalidate, depth count needs depth stall), and the
      two-command preamble.
- [x] D2 The flush and invalidate recipes per engine (10.3 table).
- [x] D3 Request tails: render (PIPE_CONTROL triple, user interrupt), video and blitter (MI_FLUSH_DW store index, user interrupt), the
      PRM's identification MI_NOOP after the last video/blitter flush.
- [x] D4 MI_BATCH_BUFFER_START with the privilege/PPGTT bit, the batch rules of 10.3 (alignment, quadword padding, MI_BATCH_BUFFER_END,
      forbidden register ranges of MI_LOAD_REGISTER_IMM and MI_STORE_REGISTER_MEM).
- [x] D5 Address-space switch from the ring (10.4).
- [x] D6 MI_SET_CONTEXT switch with its flag rules (10.5).
- [x] D7 Engine start for RCS, VCS, BCS (7.4, `IntelGen6Engines::start`): all 14 steps in order with the HWSTAM values and the
      base + 0x2080 status-page registers, the logged-only conditions (not idle, sync flush timeout), the fatal ones (HEAD not 0, HEAD not
      taking its value in 50 ms, HEAD != TAIL, no valid bit in 5 ms, with CTL/HEAD/TAIL/START reported and the ring disabled); the video
      tail wake sequence of 10.3 through `IntelMemRingEngine::write_tail`; RING_CTL bits 10/11 read and released (15.6).
- [x] D8 Engine stop (10.7): stop bit, 1 ms spin then polling to 100 ms, HEAD == TAIL accepted, registers cleared with the 20 ms retry
      of 15.5 step 2; three threads driving the three engines.
- [x] D9 Request tracking (`IntelGen6Requests`): one `FenceTimeline` per engine, the sequence number stored by the request tail into
      status-page dword 0x40 (10.2) and retired in order, waits that open the user interrupt (14.2) and add an RPS boost, then sleep on
      the timeline (interrupt line) or poll through `IIntelGen6Poll`; the exact ring dwords of a request (context switch, directory
      reload, semaphore waits, invalidate, batch start, tail, signals); a full ring holds requests (bounded by `max_pending`, then Busy);
      cross-engine ordering in software (10.6 recommended design: a request is held until its dependencies completed); object busy
      tracking (`IntelGen6Activity`, 18 item 15: a reader follows the last write, a writer every engine's last access); threads.
- [x] D10 Hardware semaphores (`IntelGen6Semaphores`, not `IntelMemSemaphores`: see the structural decisions): the mailbox and select
      table of 10.6, MI_SEMAPHORE_MBOX with compare register and data = seq - 1 (strictly greater, unsigned), the signal as MI_NOOP +
      MI_LOAD_REGISTER_IMM to every other engine in use, the mailboxes cleared at start, reset and resume; numbers restart at 1 before
      they could wrap (engines idled, mailboxes and the RVSYNC/RBSYNC dwords of every image cleared).
- [x] D11 Render contexts: CXT_SIZE (`context_image_bytes`), the golden state buffer built from the GoldenState companion (generated
      table, five relocations), run as a privileged batch in the default image with restore inhibit, saved by the switch to the kernel
      context; new contexts copy the saved default image (restore flags 0x10C, inhibit 0x109 only for the never-saved images); an image
      stays bound until a later switch completed (10.5); destroying the current context switches to the kernel context first; every
      allocation failure of start() undone.
- [x] D12 Context image layout: `IntelGen6ContextImageTables.hpp` generated from the ContextImage companion (82 register/state ranges,
      21 pipelined-state ranges, the video context and the per-process status page, with their save/restore flags); the reader
      `IntelGen6ContextImage` (dwords, ranges, the statistics counters, pipelined state on page 2, the status page on page 10, the
      semaphore mailboxes). See the open gaps on the page positions and the 64-bit counter order.

### E. Interrupts (14)

- [x] E1 Bank reset, enable order, two-level engine masking, the handler's acknowledge-then-dispatch (`IntelGen6Interrupts`, not
      `IntelMemInterrupts`: see the structural decisions): DE/GT/PM banks reset with read-backs and the double IIR clear, GTIMR all-ones
      and GTIER bits 0, 12, 22 (14.3), RING_IMR per engine, waiters opening GTIMR and RING_IMR in the order of 14.2, the fast routine
      with the master bit off, GT and PM acknowledge, the display bank handed to an attached handler, PM frequency events masked until
      the thread has reacted; a stuck IIR reported; four threads.
- [x] E2 Error capture on command-streamer errors (`capture_errors`: EIR, EMR, ESR, ERROR_GEN6, PGTBL_ER, INSTDONE, CCID, and per engine
      IPEIR/IPEHR, INSTDONE, ACTHD, HEAD/TAIL/CTL/START, BBADDR/BBSTATE, the fault register decoded) and clearing (15.5 step 7).

### F. Power, reset (15)

- [x] F1 RC6 (15.1) through `IntelMemRc6`: every register value of steps 1 to 15 checked in order, the voltage check through the
      mailbox, parked (`rc6_park`) and unparked (`rc6_unpark`, 0x88040000), disable, residency in 1.28 us units (see the open gap on a
      failed voltage read).
- [x] F2 RPS (15.2) in `IntelGen6Rps` (not `IntelMemRps`, whose generic band logic differs from 15.2): the 1.28 us unit conversion,
      the three power modes and their transition rules, PMINTRMSK with bit 2 never masked, the capabilities with overclocking through
      the mailbox, the enable sequence, up/down steps with doubling, the down timeout to RP1 / minimum, boosting, the interactive
      override, user limits, park / unpark, disable, RPSTAT1; threads.
- [x] F3 Ring frequency table (15.3) through `IntelMemRps::program_ring_frequencies`: every entry from the maximum (or the overclocked
      maximum) down to the minimum, the 800 MHz floor below 750 MHz, the 90 MHz steps and rounding, no ring byte; a failing entry stops it.
- [x] F4 Full GT reset (15.5) with the stop, GDRST twice, the 50 us settle, error state clearing, and request replay: steps 1 to 9
      (`IntelGen6Reset`: engines stopped, three attempts of the raw GDRST write twice with 2 ms polls and the 50 us settle, forcewake
      reset and uncore restart, error clearing with stuck bits masked in EMR; `IntelGen6Gt::recover`: interrupts, RPS, RC6 off first,
      fences, 7.3, engines, interrupts, RPS, RC6 again; a wedged GPU stays off and fails every fence); step 10 in
      `IntelGen6Requests::recover`: the error state captured, the oldest unfinished request of each hung engine failed, the context that
      was current reset to the default image, the rest replayed in order (see the structural decision on replay).
- [x] F5 Hang detection (15.6): `heartbeat()` puts a request on every busy engine; an engine whose breadcrumb did not move for
      `heartbeat_periods` calls is hung, unless it waits on a semaphore: one whose signaller already completed is released with RING_CTL
      bit 10 (no reset), one still waiting on unfinished work is left alone.
- [x] F6 Suspend and resume (15.7), runtime power management: `IntelGen6Gt::suspend`/`resume` (RPS, RC6, interrupts off, engines
      stopped, the wells released; on resume forcewake, the GGTT from its shadow, fences, the reset, 7.3, the engines, interrupts, RPS,
      RC6; context loss and directory reload reported); `IntelGen6Requests::suspend` waits for every engine and switches the render
      engine to the kernel context first (step 1), resume restarts the rings and reloads the next context; runtime: the GT is parked
      (RPS park, RC6 parked control) when the last request retired and unparked before the next tail write.
- [x] F7 OA performance counters (15.8, `IntelGen6Oa`): enable in the document's order with forcewake held (RC6 off by RC_STATE and
      RC_CONTROL saved and restored, EU clock gating off, OACONTROL off, the report and start triggers, the custom event counters, then
      OASTATUS2, OABUFFER, OASTATUS1 and OACONTROL with its read-back); every failure restores what was changed; disable, moving the
      buffer, status and clearing it, consuming reports, the 128-byte report layout (`decode_oa_report` through `ByteReader`: the
      A-counter dword order, truncated, oversized and bit-flipped input), wrapping deltas, MI_REPORT_PERF_COUNT; the GT does not park RC6
      while OA counts (`IntelGen6Gt::set_oa_active`).

### G. 3D pipeline (11)

- [x] G1 Batch model and STATE_BASE_ADDRESS bracketing (11.1 to 11.3) (`IntelGen6Render`): `Packet` (a command or state structure
      assembled from the generated fields, refusing a value that does not fit, a misaligned offset or a field written twice; a spoiled
      packet emits nothing), `StateBuffer` (at most 64 KiB, zero-filled allocations with the alignments of 11.1, mark/rollback),
      `RenderBatch` (16 bytes kept for MI_BATCH_BUFFER_END and the qword pad), STATE_BASE_ADDRESS with every modify bit and the dynamic
      upper bound, the end-of-pipe sync and invalidates around it (11.3), the batch set-up of 11.2, and `DrawDirty` (stale items, all
      stale at a batch start and after a 3D blit, the pointer items after a base-address change).
- [x] G2 Draw state order (11.4), guard band computation, viewport arrays (`IntelGen6Draw`): the viewport matrix (OpenGL and Direct3D
      depth ranges, the y flip), the guard band of steps 1 to 5 with its odd-size erratum, CC/SF/CLIP viewport arrays, scissors (inclusive,
      empty, off), BLEND_STATE with the per-draw bits in every entry, COLOR_CALC_STATE, DEPTH_STENCIL_STATE, the pointer commands,
      3DSTATE_MULTISAMPLE with the standard 4x positions and SAMPLE_MASK, 3DSTATE_CLIP, the constant commands, 3DSTATE_VS with its
      PIPE_CONTROL, 3DSTATE_GS (off, user, driver stream output), 3DSTATE_SF with the read-length erratum and the attribute table,
      3DSTATE_WM with the kernel slots of every width combination, kills-pixel and the never-zero thread count, scratch space, the
      drawing rectangle, VF statistics, polygon and line stipple.
- [x] G3 URB allocation and the GS-off flush workaround (11.5): `compute_urb` (halves with a GS, at most 256, multiples of 4, at least 24
      VS entries) and `UrbState`, which emits 3DSTATE_URB only when the allocation changes and adds the end-of-pipe sync and invalidates
      when the GS goes from on to off; a failed emit keeps the old allocation.
- [x] G4 Vertex buffers, elements, index buffer, 3DPRIMITIVE and the format fix-ups (11.6) (`IntelGen6Vertex`): inclusive end
      addresses, null buffers, the constant element when there are no attributes, vertex and instance ID, the edge flag last, the fetch
      plan of every format the fetcher cannot convert (the 10-10-10-2 variants through R10G10B10A2_UINT, 3-component integers with w
      forced to 1), 3DSTATE_INDEX_BUFFER and 3DPRIMITIVE with every topology (adjacency only with a GS).
- [x] G5 Depth, stencil, HiZ (11.7) (`IntelGen6Depth`, `IntelGen6Blit3d`): the four commands always together after the preamble and the
      depth stall / flush / stall triple, the null depth buffer, stencil-only bindings, the stencil and HiZ addresses moved to the level,
      the clear value per format, the fast-clear rule, `HizTracker` (per level and layer, which resolve an access needs), and the three
      HiZ operations as rectangle draws with their flushes, WM bit and DEPTH_STENCIL_STATE.
- [x] G6 Stream output through SVBI (11.8): the buffer surfaces sized so that a vertex that does not fit is rejected, the four
      3DSTATE_GS_SVB_INDEX, the maximum index and `SoState`, the software vertex count across batches (clamped, never wrapping).
- [x] G7 Surface states, binding tables, samplers, border colours (`IntelGen6Surface`): texture, render-target (cubes as 2D arrays, the
      4x height quirk), level-as-2D, buffer and null surfaces, binding tables and the pixel shader's binding layout, SAMPLER_STATE (filters,
      anisotropy, wraps, cube and 1D rules, bias, LOD range, base level, shadow function, rounding) and SAMPLER_BORDER_COLOR_STATE in all
      six representations with the swizzle per base format.
- [x] G8 Queries (11.10): the depth count and timestamp PIPE_CONTROLs, the eleven statistics counters by MI_STORE_REGISTER_MEM after a
      stall, and the result arithmetic (wrapping deltas, the 36-bit timestamp at 80 ns).
- [x] G9 Clears and blits through the 3D pipeline (11.11) (`IntelGen6Blit3d`): `emit_rect_draw` (vertex data in the state buffer, every
      state item in order, VS/GS/clip off, all or nothing), the W-tile/Y-tile and 4x sample transforms (checked as bijections over whole
      tiles) and the stencil view size. The pixel shader kernels of clears and blits are the ExecutionUnitIsa unit's (passed as offsets).
- [ ] G10 `graphics::IGraphicsDevice` backend with the EuIsa shader back end (not done, see the open gaps).

### H. Blitter (13.3, Blitter companion)

- [x] H1 Every blitter command and its rules (`IntelGen6Blitter`, `IntelGen6BlitterTables.hpp` generated from the companion's 26
      commands and 10 fixed patterns): `emit_blt` encodes every field from the table and checks every rule of companion section 3
      (pitch alignment and range per tiling, depth and write-enable bits, coordinates, setup state, immediate payload sizes, unused options
      zero); `IntelGen6BltBatch` builds fills and copies: chunks of at most 16384 pixels, rebasing by whole tiles, wide elements scaled,
      overlapping copies in the order the move needs, a temporary surface when a self-copy cannot be ordered, the zero clip after a
      self-copy.
- [x] H2 Y tiling through BCS_SWCTRL (0x22200, masked select bits) with MI_FLUSH_DW before the load, and the end-of-batch restore to
      0 followed by MI_FLUSH_DW (with the post-sync write when asked).

### I. Media and video (13.1, 13.2, Video companion)

- [x] I1 Media pipeline command sequence (Video 4) (`IntelGen6Media`): MEDIA_VFE_STATE with every field of the 4.2 table (scratch base
  and the linear 1 to 12 KiB per-thread size, stack size, threads against the tier's EUs x threads per EU, URB entries, the URB budget
  entry size x entries + CURBE + 32 within the tier's URB, the scoreboard with its eight signed deltas), MEDIA_CURBE_LOAD,
  MEDIA_INTERFACE_DESCRIPTOR_LOAD (1 to 31 descriptors), INTERFACE_DESCRIPTOR_DATA (sampler count in groups of four), descriptor arrays
  in the state buffer (all or nothing), MEDIA_OBJECT (inline and indirect data, scoreboard position), MEDIA_STATE_FLUSH, and
  `MediaPipeline`, the 4.1 order: MI_FLUSH, PIPELINE_SELECT media once per context, STATE_BASE_ADDRESS first, VFE and descriptors
  before objects, no state after objects without a fence, after MEDIA_STATE_FLUSH a VFE change of the scoreboard fields only, the
  CURBE again after a VFE load. Exact dwords, every refusal and every short writer in IntelGen6MediaTest. The 18 item 27 test (a kernel
  that writes its thread position) needs an EU kernel and hardware.
- [x] I2 MPEG-2, AVC and VC-1 decode batches (Video 3) (`IntelGen6Mfx`, `IntelGen6Decode`). The MFX commands with the production
  lengths (see the open gaps): MFX_PIPE_MODE_SELECT (decode: one output, no stream-out; encode AVC only), MFX_SURFACE_STATE (NV12,
  Y-major tiled, the chroma row), MFX_PIPE_BUF_ADDR_STATE, MFX_BSP_BUF_BASE_ADDR_STATE, MFX_IND_OBJ_BASE_ADDR_STATE for decode and
  encode, the scratch sizes of the 3.2 table, the 16-entry frame-store table of 3.3 (slots kept for surfaces still referenced, free
  slots lowest first); AVC IMG, QM (4x4 only or with 8x8), DIRECTMODE, REF_IDX (unused 0xFF entries, the no-slot form), WEIGHTOFFSET,
  SLICE_STATE (the next slice's position, implicit weights, the last slice), MFD_AVC_BSD_OBJECT (the first-bit encoding), the phantom
  slices before a first slice that does not start at macroblock 0 and after the last; MPEG-2 PIC_STATE (field pictures, top-field-first),
  QM (zig-zag in, raster out), BSD objects with the macroblock count from the next slice and the field-position fix; VC-1 PIC_STATE
  (the overlap smoothing rules, the backward reference distance, skipped pictures), PRED_PIPE, DIRECTMODE, the bitplane packing and
  BSD objects. The three batch builders put the commands in the 3.1 order with the row stores each codec needs (post-deblocking for
  AVC/VC-1 when the loop filter is on, pre-deblocking for MPEG-2), all or nothing. Exact dwords, every refusal and every short writer
  in IntelGen6DecodeTest.
- [ ] I3 AVC encode: VME on the render engine, PAK on the video ring (Video 5).
- [ ] I4 `IVideoCodecDevice` over the decoders.

### J. Display (12)

- [x] J1 Display through DisplayLegacy (`IntelGen6Display`, created by `IntelGen6Instance::start` after the GT and the request
      tracker): the chip from DisplayLegacy's `identify()` and the PCH from the ISA bridge (`detect_pch`); DisplayLegacy's display
      device with this unit as its host; the scan-out buffer allocated once for the largest picture (2560 x 1600 by default) and bound
      in the GGTT at the uncached level, mappable, at the primary plane's alignment (256 KiB with an IOMMU in use), linear, with a
      pitch of a multiple of 64 bytes (`scanout_allowed()`, section 12), below 4 GiB, its CPU view made write-combining through
      `IRegisterMapper::combine_writes()`; the shared interrupt of 14.4: the GT fast routine calls the display's handler at step 3
      with the master off (`IIntelGen6DisplayInterrupt::display_interrupt` now reports whether the display bank had an event, so the
      line is claimed for a display-only interrupt), the handler asks for the thread half (hotplug re-detection in the deferred work);
      DEIER's master bit turned on again after every path where DisplayLegacy writes DEIER = 0 (failed bring-up, stop, suspend);
      suspend before the GT's 15.7 and resume after it; `display()` returns the device. A board without a PCH or a monitor leaves
      the GT running with status "running (no display)". IntelGen6DisplayTest on DisplayLegacy's machine model (a mobile Sandy Bridge
      with Cougar Point and an HDMI monitor), IntelGen6InstanceTest, IntelGen6InterruptsTest.

### K. Upper interfaces and registration (17, contract 3.14, 4)

- [x] K1 `IntelGen6Registration.cpp`, `IntelGen6Instance`, `IntelGen6Pci`: the seven PCI matches (class 0x03), the factory's refusals,
      start (identification from configuration space at 00:02.0, memory decoding, bus mastering and INTx disable, DMA claimed, BAR 0 and
      BAR 2 sized as section 4 asks, BAR 0 split into registers and GTT, a lit firmware plane's GGTT range and swizzle kept, the CPU's
      maximum frequency for the ring table, the GT, one MSI vector or polling, the deferred work, the request tracker and the heartbeat
      thread), stop putting the function back, suspend and resume through the request tracker (the command register set again after a
      power cut, MSI attached again), `probe()` (identity, stolen memory as VRAM, no sensor), the i915 facts of the running GT; every
      start failure undone. `register: hardware::intel_gen6::register_intel_gen6` is in the manifest.
- [x] K2 The i915 facts of section 17 (`IntelGen6I915`): every GETPARAM row of the table (fences, scheduler, command parser, CS
      timestamp 12.5 MHz, OA timestamp, engines render/video/copy, a system region and the kernel-private stolen region), HAS_BLT 0 on
      the pre-production revisions, HAS_ALIASING_PPGTT from the option; refused inputs.

## Parts

| Section of the document | File | Host test | State |
|-------------------------|------|-----------|-------|
| 5, companions (tables) | `generate_tables.py`, `IntelGen6Registers.hpp`, `IntelGen6CommandTables.hpp`, `IntelGen6StateTables.hpp`, `IntelGen6FormatTables.hpp` | IntelGen6TablesTest | complete |
| 1, 4, 7.1 identification and probe sizes, 16 blitter revision | `IntelGen6Device.hpp/.cpp` | IntelGen6DeviceTest | complete |
| 6.1, 6.2 access through IntelMem | (IntelMem) | IntelGen6SetupTest | complete against the GT model |
| 7.3 steps 1 to 5, 9.6, 18 item 7 | `IntelGen6Setup.hpp/.cpp` | IntelGen6SetupTest | complete against the GT model |
| 10.3 to 10.5, 11.9 | `IntelGen6Commands.hpp/.cpp` | IntelGen6CommandsTest | complete: exact dwords of every sequence, every rule, every short writer |
| 9.5, 9.7, 9.8 tiling, layout, fences | `IntelGen6Layout.hpp/.cpp` (with `IntelMemFences`) | IntelGen6LayoutTest | complete (hand-worked layouts; GT model for the fence registers) |
| 7.4, 10.3 tail, 10.7, 15.5 step 2, 15.6 wait bits | `IntelGen6Engine.hpp/.cpp` | IntelGen6EngineTest | complete against `tests/FakeIntelGen6Engines.hpp` |
| 5.7, 6.6, 15.1, 15.3 | `IntelGen6Power.hpp/.cpp` (with `IntelMemPcode`, `IntelMemRc6`, `IntelMemRps`) | IntelGen6PowerTest | complete against `tests/FakeIntelGen6Pcode.hpp` |
| 14 interrupts | `IntelGen6Interrupts.hpp/.cpp` | IntelGen6InterruptsTest | complete against `tests/FakeIntelGen6Irq.hpp` |
| 5.2, 15.5 steps 2 to 7, error capture | `IntelGen6Reset.hpp/.cpp` | IntelGen6ResetTest | complete against the GT, engine and GDRST models |
| 15.2 RPS | `IntelGen6Rps.hpp/.cpp` | IntelGen6RpsTest | complete against the GT, interrupt and mailbox models |
| 7, 9.1, 9.2, 10.5 (allocation), 15.5 steps 1, 8, 9, 15.7, park | `IntelGen6Gt.hpp/.cpp` (over `IntelMemGt`) | IntelGen6GtTest | complete against the GT models |
| GoldenState and ContextImage companions | `generate_tables.py`, `IntelGen6GoldenState.hpp`, `IntelGen6ContextImageTables.hpp` | IntelGen6ContextTest | complete (the generator checks offsets, relocations and that the ranges tile the image) |
| 10.5, D11, D12 golden buffer, image layout | `IntelGen6Context.hpp/.cpp` | IntelGen6ContextTest | complete |
| 10.6 semaphores | `IntelGen6Semaphores.hpp/.cpp` | IntelGen6ContextTest, IntelGen6RequestsTest | complete against the streamer model |
| 10.1, 10.2, 10.5, 10.6, 14.2, 15.5 step 10, 15.6, 15.7 step 1, 18 items 9, 11, 14, 15, 22 | `IntelGen6Requests.hpp/.cpp` | IntelGen6RequestsTest | complete against `tests/FakeIntelGen6Streamer.hpp` |
| 15.8 OA | `IntelGen6Oa.hpp/.cpp` | IntelGen6OaTest | complete against the GT model |
| 13.3, Blitter companion | `generate_tables.py`, `IntelGen6BlitterTables.hpp`, `IntelGen6Blitter.hpp/.cpp` | IntelGen6BlitterTest | complete: exact dwords of all 26 commands, every rule |
| 17 i915 facts | `IntelGen6I915.hpp/.cpp` | IntelGen6I915Test | complete |
| 11.1 to 11.3, 11.5, 11.10 | `IntelGen6Render.hpp/.cpp` | IntelGen6RenderTest | complete: exact dwords, every rule, every short writer |
| 11.4 draw state | `IntelGen6Draw.hpp/.cpp` | IntelGen6DrawTest | complete: exact dwords, every rule, every short writer |
| 11.4, 11.11 surfaces, samplers, border colours | `IntelGen6Surface.hpp/.cpp` | IntelGen6SurfaceTest | complete |
| 11.6, 11.8 vertex input, draws, stream output | `IntelGen6Vertex.hpp/.cpp` | IntelGen6VertexTest | complete |
| 11.7 depth, stencil, HiZ | `IntelGen6Depth.hpp/.cpp` | IntelGen6DepthTest | complete |
| 11.7 HiZ operations, 11.11 rectangle draws and transforms | `IntelGen6Blit3d.hpp/.cpp` | IntelGen6Blit3dTest | complete (no pixel shader kernels: ExecutionUnitIsa) |
| Video companion 3 (MFX commands, scratch sizes, frame stores, MPEG-2/AVC/VC-1 decode batches) | `IntelGen6Mfx.hpp/.cpp`, `IntelGen6Decode.hpp/.cpp` | IntelGen6DecodeTest | complete: exact dwords, every rule, every short writer |
| 12, 14.4 step 3 display | `IntelGen6Display.hpp/.cpp` (over DisplayLegacy's display device) | IntelGen6DisplayTest, IntelGen6InstanceTest | complete against DisplayLegacy's machine model |
| Video companion 4, 13.2 media pipeline | `IntelGen6Media.hpp/.cpp` | IntelGen6MediaTest | complete: exact dwords, every rule, every short writer (no kernels: ExecutionUnitIsa) |
| 1, 4, 7.1, 7.2 step 2, 14 (line), 15.6 (timer), 15.7; contract 3.14 | `IntelGen6Pci.hpp/.cpp`, `IntelGen6Instance.hpp/.cpp`, `IntelGen6Registration.cpp` | IntelGen6InstanceTest | complete against `tests/FakeIntelGen6Pci.hpp` and the GT models |
| everything else | | | see the checklist |

Structural decisions:

- The unit does not re-implement what `IntelMem` already does for Sandy Bridge where it matches the document (forcewake, FIFO, stolen
  memory, GGTT, PPGTT, fences, RC6, the ring-frequency table, the bring-up order): `IntelGen6Gt` builds those parts and hands its own
  steps to `IntelMemGt` through `IIntelMemGtHooks`. IntelMemGt runs its steps 3 to 7, then the hooks: `start_engines` resets the
  interrupt banks (7.1 step 5), runs the GT reset (7.1 step 6; IntelMemGt's own reset part is not given), clears the fences, runs 7.3
  and starts the rings (7.3 wants its workarounds before the engines, IntelMemGt calls the workaround hook after them);
  `apply_workarounds` reads 7.3 back (18 item 7) and enables interrupts, RPS and the ring table; RC6 is IntelMemGt's last step.
- Interrupts, reset and RPS are this unit's, not IntelMem's: `IntelMemInterrupts` enables GTIER with the render error bit and
  GTIMR = ~bits without read-backs (14.3: GTIMR all-ones, GTIER bits 0, 12, 22), and its `reset()` writes RING_HWSTAM = all-ones on
  every engine, which would undo RCS's 0xFFFFFFFE of 7.4 if called after the engines start; `IntelMemReset` makes one GDRST attempt
  through the FIFO-waited write without stopping the engines or clearing the error state (15.5: raw write, three attempts, steps 6 and
  7); `IntelMemRps` uses generic band logic rather than the 15.2 rules.
- The engine start is written here (`IntelGen6Engines`), not taken from `intel_mem::IntelMemRingEngine::start`, which follows the
  MemoryAndSubmission document's 10.1: it stops the ring and waits for idle first, writes HWSTAM = 0xFFFFFFFF on every engine (5.1 asks
  0xFFFFFFFE on RCS so that the user interrupt reaches the status page), fails on a sync-flush timeout that 7.4 only logs, and clears
  the ring with TAIL = HEAD where 7.4 writes HEAD = TAIL. The video tail wake sequence is IntelMem's, which matches 10.3.
- The request tails, flush recipes and context switches are written here, not taken from `intel_mem::emit_ring_request`: that helper
  stores the sequence number with MI_STORE_DATA_INDEX, which section 10.3 forbids on the video engine and replaces by PIPE_CONTROL on
  the render engine.
- Semaphores are written here, not taken from `IntelMemSemaphores`: its signal has no MI_NOOP before MI_LOAD_REGISTER_IMM (10.4 asks
  one before every register load from a ring) and its mailbox reset also writes base + 0x48, which 10.6 does not name as a mailbox.
  The rings themselves are `IntelMemRing` (10.1 free space and MI_NOOP wrap fill match).
- Replay after a reset (15.5 step 10): instead of setting RING_HEAD past the guilty request, the unfinished requests are written again
  into the restarted, empty rings with new sequence numbers, and their context and directory switches are generated again. CCID is 0
  after the reset, so the old ring contents would switch from a context the hardware no longer has; writing them again keeps one path
  for every request and keeps the fences in order (a replayed request signals its original fence).
- The page directory is reloaded after every MI_SET_CONTEXT when the per-process GTT is on, because the context restore loads the
  directory registers from the image (ContextImage companion, "PPGTT on" ranges).
- The instance reads the firmware's primary planes itself (DSPCNTR, DSPSTRIDE, DSPSURF, DSPLINOFF/DSPTILEOFF, PIPESRC of pipes A and B,
  offsets from DisplayLegacy's register table) only to keep the lit framebuffer's GGTT range and the firmware swizzle (7.2 step 2,
  9.6); the display itself stays DisplayLegacy's (J1).
- The display is reached through `IIntelGen6DisplayGt` (bind, unbind, attach, master), implemented over `IntelGen6Gt` by
  `IntelGen6DisplayGtLink`, so that IntelGen6DisplayTest runs the display half on DisplayLegacy's machine model without a GT. The
  device's own `DisplayDeviceConfig::gt` stays null: the GT bank is the GT fast routine's, and DisplayLegacy's ILK handler runs nested
  inside it (it reads DEIER with the master already off and writes that value back, so the GT routine's final write restores it).
- A display that cannot start is not a start failure of the instance: the GT, the requests and the i915 facts work without it.
- The unit's tests that do not use the instance link with `-ffunction-sections -fdata-sections -Wl,--gc-sections` and the
  MemoryAndSubmission sources named one by one instead of `@needs`: `@unit` puts `IntelGen6Display.cpp` in every test, and without
  the section garbage collection each of them would have to compile DisplayLegacy's 58 sources and their dependencies too. Those
  tests also build with `-fno-sanitize=vptr`: UBSan's vptr check data names the display device's typeinfo, and ASan registers that
  data as a global, which keeps it (and the undefined reference) through the garbage collection; ASan and the other UBSan checks
  stay on. The instance and display tests use `@needs` (DisplayLegacy included) with DisplayLegacy's test dependencies and the full
  sanitizer set.
- The heartbeat of 15.6 runs in a thread of the instance (`RequestsConfig::heartbeat_us`, sliced into 10 ms delays so that stop() is
  prompt); with `heartbeat_us = 0` no thread is started and the owner calls `heartbeat()`. Without a thread (early boot) hangs are found
  only by waits that time out.
- The 3D pipeline is a set of encoders over a caller-owned batch, state buffer and `DrawDirty`/`UrbState`/`SoState` (one thread builds a
  context's batches, so none of them locks). Every emitter checks all its input first and writes nothing on failure; multi-command
  operations (the bracketed base address, the URB flush, the depth buffers, rectangle draws, HiZ operations) are assembled whole or
  check the room first.
- A rectangle draw emits every state item, not only the stale ones, and leaves all of them stale (11.11): blits and clears are rare
  enough that tracking which items a blit preserved is not worth the risk of a stale pointer.
- A depth buffer is always bound with its HiZ buffer (11.7 wants HiZ and separate stencil enabled together, and the unit enables both
  bits whenever a depth or stencil buffer is bound); a stencil-only binding gives the depth buffer the stencil's size with a zero
  address and pitch and D32_FLOAT.
- The CPU's maximum frequency (15.3) comes from CPUID leaf 0x16 where the processor has it (Sandy Bridge does not), else from the
  frequency in the brand string ("@ 3.40GHz"), which is the base frequency, as Linux falls back to the TSC rate.
- The render engine never runs a client batch in the default image: the default image holds the golden state and is only copied. The
  kernel context (a copy) is where the engine is left for suspend, destroy and idle.

## Never run on hardware

Nothing of this unit has run on a Sandy Bridge machine: the project has none, and no QEMU machine emulates an Intel GPU. The register
sequences are checked against `tests/FakeIntelGen6Gt.hpp`, a register model written from sections 5 and 6 (masked registers, the
forcewake acknowledge, the GT FIFO), the engines against `tests/FakeIntelGen6Engines.hpp` (ring registers as 5.1 describes them), the
rings, contexts and semaphores against `tests/FakeIntelGen6Streamer.hpp` (a command streamer executing MI_NOOP, MI_USER_INTERRUPT,
MI_FLUSH_DW, MI_LOAD_REGISTER_IMM, MI_STORE_REGISTER_MEM, MI_SEMAPHORE_MBOX, MI_SET_CONTEXT with a saved model state,
MI_BATCH_BUFFER_START and PIPE_CONTROL as 10.1 to 10.6 and 11.9 describe them, and reporting every rule a ring breaks), the
mailbox commands against `tests/FakeIntelGen6Pcode.hpp` (5.7), the interrupt banks against `tests/FakeIntelGen6Irq.hpp` (14), the layouts against values worked out by hand from 9.8, and the command encoders against the exact dwords that sections 10.3 to 10.5 and 11.9 spell out. The PCI side is checked against `tests/FakeIntelGen6Pci.hpp` (BARs that size, an MSI capability). The x86-64 kernel does not reach the unit yet: it is not in `Units.list` (request R2).

## Open gaps

| Gap | Cause |
|-----|-------|
| Forcewake reset value | Section 6.1 and 7.1 step 4 write FORCEWAKE = 0xFFFF0000 at start, after reset and on resume; `IntelMemForcewake::reset()` writes 0 for Sandy Bridge (MemoryAndSubmission.md). Bit 0 is the only request bit on this part and both values clear it, so the unit keeps IntelMem's write; recorded because the two documents differ. |
| Threads per EU | Section 1 and section 19 item 8: the PRM gives 4 (GT1) and 5 (GT2), Mesa 6 (unconfirmed). The unit sizes per-thread resources from the PRM numbers, as the document says; only a hardware run settles it. |
| Video status-page register | Section 5.1 and 19 item 3: the unit will write 0x14080 as Linux does (through `IntelMemRingEngine::status_page_register`, which agrees); the PRM names 0x4180. Needs a hardware test. |
| RPSTAT1 layout | Section 19 item 1: bits 14:8 are used (Linux); Mesa gives 14:7. Needs a hardware test. |
| Per-context page directories | Section 9.2 and 19 item 5: the unit will use the aliasing PPGTT only, as the document recommends; separate directories need a hardware experiment. |
| VME message, MFD_IT_OBJECT, interlaced VC-1 | Section 19 "No public source": not described. The intra-only (IT) decode path is not written, and `emit_mfx_vc1_pic_state` refuses interlaced VC-1 pictures (Unsupported). |
| HiZ tile geometry | The 9.7 table gives HiZ tiles as 128 x 32 bytes, while 9.8 counts a tile as 16 x 16 elements of 16 bytes (128 x 64 samples) and gives the pitch formula `align(W, 128) / 8 * 16`. The unit follows 9.8 (a tile is 256 bytes of pitch and 16 element rows, so level starts have no intra-tile remainder, as 9.8 says); only hardware or a reference HiZ dump settles it. |
| MSAA QPitch +4 rule | 9.8 adds 4 rows "when the surface is multisampled and its height modulo 4 is 1". The physical height of a 4x surface is always even, so the unit applies the rule to the logical height. |
| Formats the layout refuses | Formats whose bits per block are not whole bytes (MONO8 1 bit, the palette formats) and vertex-only formats (R8G8B8_*, R64G64B64_FLOAT, whose 196 bits in the Formats companion look like a typo for 192) are refused as surfaces; 96-bit formats are linear only (a tile row would not hold whole elements). |
| Cube arrays, 3D depth | No cube arrays (layers must be 1 for a cube) and 3D surfaces are colour only: the document does not list either for this generation. |
| RC6 when the voltage read fails | 15.1 step 14 checks the RC6 voltage "if it succeeds" and goes on otherwise; `IntelMemRc6::enable` leaves RC6 off when the mailbox read fails (request R1). It also runs step 14 before step 2, which changes nothing the hardware sees before step 15. |
| EIR clearing | 15.5 step 7 says "write 0" to EIR, while 5.2 lists it as write-one-to-clear: the unit writes 0, then writes back the latched value, and masks in EMR what stays set (also clearing GEN2_IIR bit 15). |
| Render RING_EIR | RCS's base + 0xB0 / 0xB8 are the global EIR / ESR (0x20B0 / 0x20B8): the capture reports the same value twice for the render engine. |
| PM event masking | The fast routine masks the frequency events in PMIMR until the thread has reacted (15.2); an event that arrives between the thread's unmask and its next read costs one extra interrupt, nothing is lost. |
| Overclock ratio | A mailbox overclock ratio above 127 does not fit RPNSWREQ's 7 bits and is ignored (counted in `ignored_overclock`). |
| Error interrupts | GTIER's error bits (3, 15, 25) are off by default as in 14.3; `InterruptOptions::error_interrupts` turns them on. |
| A wedged reset | When GDRST never clears after three attempts `recover()` returns Timeout with `wedged`: engines, interrupts and power management stay off; the GT must be stopped and initialized again (no further recovery is described). |
| TSan | `scripts/driver-unit-check.sh` has no switch for `-fsanitize=thread`. Every test is built by hand with the check script's flags and `-fsanitize=thread` in place of ASan/UBSan, into `build/hosttmp/IntelGen6/tsan` (`build/hosttmp/IntelGen6/tsan.sh`): the 13 tests of pass 4 in pass 4, the 4 of pass 5 and the 6 of pass 6 in pass 6; all passed with no report. The script is not part of the repository. |
| OA clock gating bit | 15.8 asks EU clock gating off while OA counts; the document names UCGCTL1 but not the bit. The unit sets bit 16 (the EU unit's gating disable as 7.3 step 1 lists the UCGCTL1 bits); a hardware run settles it. |
| OA context filter | OACONTROL's context filter uses the context's GGTT address (bits 31:12); whether MMIO 0x2000 bit 16 must also be set for the filter is not clear from 15.8 and is not written. |
| OABUFFER bit 2 | The document gives bit 2 of OABUFFER as a "report trigger edge" select without saying which value is level; the unit passes the caller's choice through. |
| OA report dword 2 | The meaning of report dword 2 is not given; `decode_oa_report` keeps it raw. MI_REPORT_PERF_COUNT addresses are required 64-byte aligned and below 4 GiB (assumed from the report size). |
| Blitter: negative tiled pitch, address bits | Negative pitches are accepted only for linear surfaces (the companion describes them for linear blits); the 29-bit address limit of the companion is not checked beyond the 32-bit GGTT. Commands that depend on XY_SETUP_BLT get bits 21:20 of the setup's depth; a flush is placed between the two copies through a temporary surface. |
| i915: 40-bit DMA zone | The facts report system memory without a DMA-width zone; GETPARAM has no row for it. |
| Pre-production blitter | HAS_BLT is 0 on revisions below 8 (section 16), even though BCS exists. |
| Firmware framebuffer reuse | The display gets a new scan-out buffer; the firmware's lit range is only preserved in the GGTT (7.2 step 2). DisplayLegacy's fastboot keeps the firmware's pipe timing and moves the plane to the new buffer, so the picture flips to black once at start instead of keeping the boot screen. Reusing the stolen-memory range needs a CPU mapping of stolen memory through the aperture, which the unit does not have. |
| Write-back scan-out view | Where `IRegisterMapper::combine_writes()` refuses (or no mapper is given), the CPU view of the scan-out stays write-back, and the display (which reads it uncached, without snooping) sees CPU writes only once they leave the caches. `write_combining()` reports it. |
| OpRegion ASLE | `DisplayDeviceConfig::asle` stays false: the unit does not map the OpRegion, so the firmware's backlight requests (GSE) are not unmasked. |
| Scan-out buffer after stop | `stop()` leaves the planes lit (DisplayLegacy's shutdown keeps the picture for the next boot's firmware console); the buffer stays bound until the display object is destroyed, which the instance does right after the GT stops. |
| G10 `IGraphicsDevice` backend | Not done in the six passes: the pass budget went to the encoders G1 to G9, which the backend needs first. It also needs the EuIsa shader back end (the ExecutionUnitIsa unit's compiler from the device's shader IR to Gen6 kernels, its pixel shader kernels for clears and blits) and a binding of `graphics::IGraphicsDevice` resources to GGTT/PPGTT memory through `IntelGen6Gt`. Until then the unit offers no 3D device; the encoders are tested on their own. |
| I3, I4 video | Not done yet: AVC encode (VME on the render engine, PAK on the video ring, the status registers of 5.5 and the rate control of 5.6) and the `IVideoCodecDevice` over the decode batches of I2 (bitstream parsing into the I2 job structures, GPU buffers bound through `IntelGen6Gt`, submission on the video ring through `IntelGen6Requests`, NV12 readback from the Y-tiled surface). The VME message is not described by any public source (section 19). |
| MFX command lengths | The generated command table (from Mesa's genxml) gives lengths that disagree with the production driver for four MFX commands: MFX_AVC_SLICE_STATE 11 dwords (table 10), MFX_AVC_WEIGHTOFFSET_STATE 98 (table 50), MFX_MPEG2_PIC_STATE 4 (table 3), MFX_VC1_PRED_PIPE_STATE 7 (table 4); and its MFX_SURFACE_STATE header has pipeline 0 (0x60020004) where the command is 0x70010004. The unit uses the production values; IntelGen6DecodeTest checks the headers against the table where the two agree. |
| Decode facts from the reference driver | The Video companion leaves these open; they were resolved from intel-vaapi-driver (gen6_mfd.c, i965_decoder_utils.c) and need a hardware run: MFD_AVC_BSD_OBJECT dword 1 is the slice data size minus the slice data offset; MBAFF slice positions shift y left by one and keep the macroblock number unshifted; the VC-1 bitplane packs the even macroblock in the low nibble; the VC-1 overlap smoothing conditions; the MFX_AVC_IMG_STATE layout (checked against the document, which agrees). |
| Phantom slice height | The document gives the phantom slice after the last slice at the picture height in macroblocks (the field's height for a field picture); the reference driver uses the frame height and `first_mb << mbaff` for the first phantom's next position. The unit follows the document (`avc_mb_position`). |
| Media URB budget per tier | Video 4.2 gives 1024 registers (32 KiB) and mentions the PRM's 2048 for a 64 KiB URB on GT2; the unit checks against the tier's URB size of section 1 (1024 on GT1, 2048 on GT2). |
| Media flush and indirect data | The 4.1 flush is MI_FLUSH (the document allows it or a PIPE_CONTROL; MI_FLUSH is also what a full VFE change needs). MEDIA_OBJECT's indirect data offset and length are not checked for alignment or against the indirect object bound: the document gives no rule. |
| 4x sample positions | 11.4 asks for "the standard 4x positions" without the values; the unit writes (0.375, 0.125), (0.875, 0.375), (0.125, 0.625), (0.625, 0.875) in 1/16 units with the pixel location at the centre, the Direct3D standard pattern that Mesa uses for this generation. A hardware run settles it. |
| Border colour swizzles | Which channels of SAMPLER_BORDER_COLOR_STATE the sampler reads for alpha, luminance, intensity and depth formats is not in the document; the unit replicates red for luminance, intensity and depth (the sampler reads the depth border from alpha), zeroes rgb for alpha formats and forces alpha 1 for RGB and luminance, as Mesa does. snorm8 is the snorm16 value shifted right by 8. |
| VUE layout without a vertex shader | With the VS disabled (rectangle draws) the unit assumes the fetched elements become the VUE as is: slot 0 the header (four zeros), slot 1 the position, then the attributes; the SF reads attributes from slot 2. Rectangle vertices are given in the order (x1, y1), (x0, y1), (x0, y0). |
| Shadow function direction | SAMPLER_STATE's shadow function is written as the API comparison; whether the hardware compares reference against texel or texel against reference is not stated, so a reversed comparison would need the caller to swap LESS/GREATER. |
| Fields not named | Fields that 11.4 does not mention are 0 (for example CLIP's viewport XY clip test and SF's viewport transform with clipping off); the HiZ clear and HiZ resolve write depth function 0 with the test off. |
| Anisotropic filters | Anisotropy (2 to 16, the ratio (n - 2) / 2 clamped to 7) applies to each of the min and mag filters that is linear; a nearest filter stays nearest. |
| SO GS thread count | The driver's stream-output GS uses the tier's maximum GS threads - 1, as for a user GS. |
| Semaphore signal by MI_LOAD_REGISTER_IMM | Section 19: whether a mailbox written by MI_LOAD_REGISTER_IMM from another ring wakes a waiting engine is not confirmed by a public source; the unit follows 10.6 and the streamer model assumes it does. Semaphores are off by default (`RequestsConfig::semaphores`), as 10.6 recommends software ordering. |
| Context image page positions | The ContextImage companion lists the parts of the 11-page image in order but gives no page numbers; the reader assumes page 0 register/state, 1 probe list, 2 to 5 pipelined state, 6 to 9 ring, 10 the per-process status page. |
| Pipelined state without the PPGTT | The companion gives its layout only for the 11-page image; `pipelined()` and `status_page()` return Unsupported for a one-page image. |
| 64-bit statistics in the image | The order of the two dwords of a 64-bit counter (IA_VERTICES_COUNT and the others) is not given; the reader takes the low dword first, as the registers are laid out. |
| Init dwords of a new image | The ContextImage companion marks dwords that software must initialise but gives no values; new images are copies of the saved default image, whose dwords the hardware wrote, so the values are never needed. |
| Innocent context at a hang | 15.5 resets the context that was current at the hang to the default image, even when the guilty request was on another engine; the unit does so (the context loses its state, its remaining requests still run). |

## Integration requests

### R1: Sandy Bridge RC6 goes on when the voltage read fails
- File: src/Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRc6.cpp (IntelMemRc6::enable)
- Change: on `Platform::SandyBridge`, when `sandybridge_voltage()` returns a status other than Ok because the mailbox read (command 0x05)
  failed, continue with `write_column()` instead of returning; keep returning the failure when the read succeeded and the write of
  command 0x04 failed.
- Why: Gen6SandyBridge.md 15.1 step 14 applies the 450 mV correction only "if it succeeds"; a busy or silent mailbox does not keep RC6 off.
- Without it: RC6 stays off on a machine whose mailbox does not answer (safe, more power). IntelGen6PowerTest's `test_rc6` documents the
  current behaviour and must be changed with the request.

### R2: put the unit in the image
- File: src/Hardware/Driver/Units.list
- Change: add `src/Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge` (x86-64).
- Why: `register_intel_gen6` is in the manifest, but the generated `register_all_units()` only calls units listed there.
- Without it: the unit builds and passes its host tests but no Sandy Bridge machine binds it (the firmware framebuffer stays in use).

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge --test IntelGen6CommandsTest
python3 -I src/Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/generate_tables.py     # regenerate the tables
```

Tests: IntelGen6TablesTest, IntelGen6DeviceTest, IntelGen6SetupTest (real threads), IntelGen6CommandsTest, IntelGen6LayoutTest,
IntelGen6EngineTest (real threads), IntelGen6PowerTest (real threads), IntelGen6InterruptsTest, IntelGen6ResetTest, IntelGen6RpsTest,
IntelGen6GtTest, IntelGen6ContextTest, IntelGen6RequestsTest (with the command-streamer model and real threads), IntelGen6BlitterTest,
IntelGen6OaTest, IntelGen6I915Test, IntelGen6InstanceTest (real threads: the deferred work and the heartbeat), IntelGen6RenderTest,
IntelGen6DrawTest, IntelGen6SurfaceTest, IntelGen6VertexTest, IntelGen6DepthTest, IntelGen6Blit3dTest, IntelGen6MediaTest,
IntelGen6DecodeTest, IntelGen6DisplayTest (DisplayLegacy's machine model). TSan: see the open gaps.
