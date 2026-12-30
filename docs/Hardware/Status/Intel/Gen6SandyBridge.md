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

State: round 4, implementation pass 1. Pass 1 wrote this checklist, the generated tables (A1), identification and probe sizes (A2 to A4),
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
Round 2, pass 2 added the video engine path and the decode sessions (I4a): `IntelGen6VideoEngine` (GPU buffers bound through
`IntelGen6Gt`, unprivileged batches on the video ring through `IntelGen6Requests`, hang recovery, detach at stop), the H.264 and MPEG-2
sessions over the I2 batch builders with the CPU parsers (`IntelGen6VideoDecode`), Y-tiled NV12 readback with the swizzle, and the
`IVideoCodecDevice` (`IntelGen6VideoCodec`) that `IntelGen6Instance::video_codec()` returns while running. Round 3, pass 2 added the
VC-1 session over the CPU decoder's offload and VC-1 in the codec device (I4b: `IntelGen6Vc1Decode`). Round 3, pass 3 added the PAK half of AVC
encoding (I3a: the encode commands, CPU-built intra records, the PAK batches, the status registers, rate control and the bitstream
headers). Round 3, pass 4 added the AVC encode session (I3b: `IntelGen6EncodeSession`, H.264 in the codec device's encoders), checked
end to end against a PAK model that writes a real CAVLC bitstream (`tests/FakeIntelGen6Pak.hpp`), whose output the CPU decoder
decodes. Round 3, pass 5 added the `graphics::IGraphicsDevice` backend over the 3D encoders (G10a: `IntelGen6GraphicsDevice`, its
render-engine path `IntelGen6RenderEngine` and the shader link `IntelGen6Shaders` over the ExecutionUnitIsa back end), checked by the
batches it writes. Round 3, pass 6 had the instance hand the device out (`graphics_device()`, the render engine attached at start and
detached at stop) and tested the render-engine path against the GT and streamer models, the streamer now walking the device's batches
by the 11.9 rules and copying the pixels of present's XY_SRC_COPY_BLT (G10b). Round 4, pass 1 added the pixel check of the device
(G10c): a model of the 3D pipeline (`tests/FakeIntelGen6Pipeline.hpp`) runs every render batch through vertex fetch, the device's
SIMD4x2 vertex and SIMD8 pixel kernels on the ExecutionUnitIsa EU model, setup, the rasteriser, a sampler that reads the bound surface
and sampler state, the output merger and depth, and IntelGen6PixelTest compares the pixels with a reference computed from the API's
rules. The same pass made present work on the pre-production parts without the blitter (section 16): a rectangle draw with a copy
kernel on the render ring. The review after it found the 3D device's remaining features (G10e) still open. Round 4, pass 2 added
to the 3D device instancing, every vertex format, the occlusion, statistics and timestamp queries and several colour targets
(G10e, first part). Round 4, pass 3 added the stencil test with the separate W-tiled stencil buffer, sampled depth images after a
depth resolve and copy_image through the 3D pipeline (G10e, second part). Round 4, pass 4 (wave 2 pass 3) added 2D array, cube and
3D textures (kFeatureTextureKinds) and X-tiled colour images with the CPU-side swizzle of 9.6 (G10e, third part). Round 4, pass 5
(wave 2 pass 4) added 4x multisampling (kFeatureMultisample): interleaved colour and depth/stencil attachments, per-sample coverage,
depth and stencil, alpha to coverage and resolve_image through the 3D pipeline; the pipeline model gained per-sample rasterisation,
depth, stencil and render-target writes. Round 4, pass 6 (wave 2 pass 5) added sample copies (kFeature2SampleCopies: copy_samples of
colour, depth and stencil planes through the 3D pipeline, the stencil through 11.11's Y-tiled view of W-tiled memory), depth resolves
and every resolve mode (kFeatureDepthResolve, kFeatureResolveModes); the pipeline model
gained 4x depth resolves, HiZ resolves that read the depth back from memory, unblended R32_FLOAT and R8_UNORM targets and the swizzle of
W-tiled stencil. Wave 2 pass 6 added stream output of the vertex stage (kFeatureStreamOutput): the driver's stream-output geometry
kernel of 11.8 (`IntelGen6SolKernel`, assembled by the unit with IntelEuAssembler), the device's SO bindings, fill counts, overflow and
queries, and a geometry stage in the pipeline model that runs the kernel on a GS thread model (`tests/FakeIntelGen6Gs.hpp`).
Depth comparisons and stencil-plane reads (the rest of kFeature2DepthTextures) stay open: they need integration request R4 in the
shared shader back end; geometry shaders need R5.
`scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge` passes: 40 sources compiled with the kernel
flags, 0 warnings, 33 tests passed under ASan and UBSan (TSan: see the open gaps).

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
- [x] G10a `graphics::IGraphicsDevice` backend with the EuIsa shader back end (`IntelGen6GraphicsDevice`, `IntelGen6Shaders`,
      `IntelGen6RenderEngine`): TGSI vertex and fragment modules compiled by the ExecutionUnitIsa back end (SIMD4x2 vertex, SIMD8
      pixel kernels) and linked (`link_gen6_kernels`: URB read length and entry size, the SF inputs matched by semantic, constants
      before the URB data, scratch sizes); each pipeline's own copy of its kernels in GPU memory (instruction base 0, so a kernel
      pointer is its address); linear B8G8R8A8/R8G8B8A8 colour images with mip levels, Y-tiled D32 depth images with their HiZ buffer
      and tracking; vertex and index buffers; replay of the recorded commands into render batches with every 11.4 item per draw in
      order (staged, so a draw that does not fit is built again in a fresh batch, the state buffer rolled back), colour clears as
      rectangle draws with a clear kernel, depth clears and resolves as HiZ operations, the render-target flush and texture invalidate
      at the end of a pass, blend, depth test, cull, scissor, viewport, textures with samplers, point/line/triangle lists, indexed
      draws with a base vertex; present by XY_SRC_COPY_BLT on the blitter ring (on pre-production parts a rectangle draw instead: G10d). The device
      reaches the GPU through `IIntelGen6RenderEngine`; its implementation `IntelGen6RenderEngine` (memory bound through `IntelGen6Gt`
      at the same GGTT and PPGTT address for the PIPE_CONTROL erratum, LLC cached; unprivileged batches in its own render context
      through `IntelGen6Requests`; recovery of a timed-out batch) is written and compiles, its test is G10b. Checked by
      IntelGen6GraphicsDeviceTest against an engine model that keeps every batch: the set-up, STATE_BASE_ADDRESS, the 11.4 order, the
      kernel, buffer, surface, binding-table and constant addresses, the clear values, overflow into several batches with no draw lost
      or repeated, present's copy, and every refusal and engine failure.
- [x] G10b The 3D device handed out and its engine path tested: `IntelGen6Instance` attaches an `IntelGen6RenderEngine` (made once, like
      the video engine) to every GT it starts and creates a new `IntelGen6GraphicsDevice` over it, initialized; `graphics_device()`
      returns it while running (null otherwise, and null with the reason in `graphics_status()` when the attach or the initialize
      failed: the GT, the video engine and the display run without it) and points its present() at the display's scan-out buffer, the
      visible part of the current mode (linear XRGB8888, section 12), or at nothing without a display. stop() destroys the device first
      (its buffers unbound while the engine is attached), then detaches the engine (calls under way waited for, its render context
      destroyed), before the video engine, the display, the request path and the GT. IntelGen6InstanceTest (test_render,
      test_render_preproduction, test_render_refused) runs the engine over the real GT and request path on the streamer model: buffers
      rounded to pages and bound in the GGTT at the address the PPGTT aliases; unprivileged batches on the render ring in the device's
      own context (a switch into an image that is neither the default nor the kernel context) and on the blitter ring; every refusal
      (the video engine, empty, odd and oversized lengths, an empty buffer, 0 and 4 GiB allocations, a second attach); a render hang
      recovered by a reset with the next batch back in the device's context; the pre-production blitter refused (section 16); a device
      whose limits are refused leaves the reason and the rest running; stop and a second start (a new generation, old buffers refused,
      a new working device). The device's own batches (a colour clear and a draw) run on the model, which walks them to
      MI_BATCH_BUFFER_END and checks every PIPE_CONTROL by 11.9; present runs XY_SRC_COPY_BLT on the blitter ring and the model copies
      the pixels, compared one by one with what was written into the image.
- [x] G10c Pixel check of the 3D device's draws (IntelGen6PixelTest over `tests/FakeIntelGen6Pipeline.hpp`). The model walks each
      render batch like the command streamer, keeps the state of every 11.4 item and runs each 3DPRIMITIVE: vertex fetch (11.6: pitch,
      the inclusive end address with zeros past it, component controls, formats read from the format table's names, the index buffer
      and the base vertex); the VS kernel two vertices a thread (ExecutionUnitIsa 11.12.8: r0, the push constants from r1, the URB data
      at the dispatch GRF start in pairs of slots) on `tests/FakeIntelEuShaderMachine.hpp`, the VUE taken from its URB writes; trivial
      clip accept and reject, the divide, the SF viewport, the drawing rectangle; lists, strips, fans, RECTLIST (11.10), points and
      lines; culling by front winding; SF's attribute swizzle with its constant overrides, flat inputs from the provoking vertex; the
      top-left rule at pixel centres, the scissor and drawing rectangles; the SIMD8 pixel kernel per pair of subspans with the payload of
      11.12.5 (r0 back-facing, r1 subspans and the dispatched pixel mask, the barycentrics of each enabled mode, source depth and W,
      the push constants at the WM GRF start and then the setup data), helper pixels for derivatives; a sampler of its own over the
      bound SURFACE_STATE and SAMPLER_STATE (linear, X and Y tiling, the 9.8 mip layout, filters, wrap modes, the subspan LOD); the
      render target write through the binding table, BLEND_STATE, COLOR_CALC_STATE and the 8-bit unorm targets; depth (early unless
      the kernel kills or computes depth) with the HiZ depth clear's value. Anything else (stencil, MSAA, GS, clipping against the
      planes, stipples, logic ops, SIMD16 kernels) fails the run instead of drawing. The test checks clears of both byte orders, an
      interpolated triangle with W = 1 and a perspective one, the front face in every cull mode (it fails if the winding bit is
      inverted), scissor and viewport, depth (Less, Greater, write off; the logical depth values), source-over and constant-colour
      blending with a write mask, push constants in both stages, nearest sampling of B8G8R8A8 and R8G8B8A8 textures, an indexed draw
      with a base vertex and a flat input, points and lines, 256 draws over several batches, and present through the 3D pipeline.
- [x] G10d Present without the blitter (section 16, revisions below 8): `present()` draws a rectangle on the render ring with a copy
      kernel (TGSI `TEX` of the interpolated coordinate, a nearest clamped sampler at level 0): the image as texture 8 of the binding
      table (11.4: render targets, then textures), the present surface as render target 0 (B8G8R8A8, linear or X-tiled at the display's
      own pitch), the coordinate the pixel position over the image size so that each pixel centre samples its own texel, then a
      render-target flush with a CS stall. `set_present_surface` refuses, on such parts, a surface the 3D pipeline cannot write (a
      linear pitch that is not a multiple of 64 bytes or an address not 64-byte aligned; an X-tiled pitch not a multiple of 512 or an
      address not page aligned). The copy kernel is compiled and placed by `initialize()`. Checked by its batch
      (IntelGen6GraphicsDeviceTest) and by its pixels into linear and X-tiled surfaces larger than the image (IntelGen6PixelTest).
- [ ] G10e The rest of the 3D device that the hardware can serve and the encoders of G5 to G8 already build (section 18 items 17 to
      21). Done in round 4, pass 2 (wave 2 pass 1), each checked by its batches (IntelGen6GraphicsDeviceTest) and its pixels
      (IntelGen6PixelTest over the pipeline model):
      - [x] Instancing (11.6): per-instance attributes from VERTEX_BUFFER_STATE entries 8 to 23 (one per distinct slot and step
            rate, INSTANCEDATA with the step rate, step 0 as 0xFFFFFFFF: constant), the start instance applied by rebasing those
            buffers (`first_instance / step` elements) with 3DPRIMITIVE's StartInstanceLocation 0, the instance ID from STORE_IID
            (first instance 0) or from a device-written R32G32_UINT buffer of (0, first + n) pairs at entry 32 (the interface's ID
            counts from first_instance; see the open gap "Instance ID and the start instance"). `kFeatureInstancing`.
      - [x] Every vertex format of the interface (`kFeatureVertexFormats`): the 3-component 8- and 16-bit integer formats by the
            fetcher's R8G8B8/R16G16B16 forms through `EmulatedVertexFormat`, BGRX8 as B8G8R8A8 with W forced to 1_FP
            (`VertexElement::w_one`); no shader fix-up is needed for any of them (the 10-10-10-2 SNORM/SCALED forms are not API
            formats). Vertex buffers carry 16 zeroed bytes of slack so a fetch of the widest element at a buffer's last vertex stays
            inside the allocation.
      - [x] Occlusion, timestamp and statistics queries (11.10, G8; `kFeatureOcclusionQueries`, `kFeatureStatisticsQueries`,
            `kFeatureTimestampQueries`): every `QueryKind` - occlusion and the predicate by PIPE_CONTROL depth-count writes with a
            depth stall, IA vertices/primitives, VS/PS invocations, the pipeline statistics (IA, VS, GS, clipper, PS: the eight
            counters of 11.10; HS/DS/CS 0: no such stages) by MI_STORE_REGISTER_MEM pairs of the 64-bit counters after a CS and
            scoreboard stall, SO primitives written/needed (stream 0: SO_NUM_PRIMS_WRITTEN, SO_PRIM_STORAGE_NEEDED), timestamps by
            PIPE_CONTROL timestamp writes (36 bits at 80 ns, extended in software across the wrap), the frequency (1 GHz: values
            are in ns) and disjoint (0). Nested and overlapping queries, the most-recent-open end, slot misuse (`GdFailure::BadQuery`).
            The device's own clears and HiZ operations inside an open query are bracketed by counter snapshots and subtracted,
            even across batches (the exclusion records are read after each batch).
      - [x] More than one colour target (`kFeatureMultipleTargets`, `kFeatureIndependentBlend`, up to 8): render target t at
            binding table entry t, one BLEND_STATE entry per target (independent, or each as target 0), every target cleared, the
            fragment kernel compiled again for the pipeline's target count (the message header the back end adds for several
            targets); a pass with fewer images than the pipeline writes, or an image past `color_target_count`, is refused.
      Done in round 4, pass 3 (wave 2 pass 2):
      - [x] Stencil test with the separate W-tiled stencil buffer (3DSTATE_STENCIL_BUFFER, 11.7; `DeviceLimits::stencil`): a D32Float
            image made with `ImageDesc::stencil` gets an R8 buffer in the gen6 stencil/HiZ layout, W-tiled (9.7, 9.8), zero-filled, bound
            with the depth and HiZ buffers (separate stencil and HiZ enable together, the doubled pitch minus one); the pipeline's
            `StencilState` into DEPTH_STENCIL_STATE (function, the three operations through a table to 3D_Stencil_Operation, masks; one
            state for both faces: double-sided off, as `separate_back_stencil` is kFeature2RasterizerState's, not offered) and its
            reference into COLOR_CALC_STATE; the buffer written only when an operation can change it and the write mask is not 0; the
            pass's stencil clear as a rectangle with the pixel shader off, ALWAYS / REPLACE under a full mask with the value as the
            reference (W-tiled memory cannot be a render target, 11.11), uncounted by queries; a stencil draw into a pass whose depth image
            has no stencil plane is refused (BadDraw), a stencil plane on a colour image too. The pipeline model reads and writes the
            stencil bytes in memory by its own W formula, tests before depth at the early or late point (a discarded fragment changes
            nothing, a kept one that fails takes its fail or depth-fail operation), the back-face set when double-sided. IntelGen6PixelTest:
            every comparison as a mask, every operation at the ends of its range (clamps, wraps, invert), the compare and write masks,
            depth-fail operations, back faces, discard, the clear value, passes without the clear; IntelGen6GraphicsDeviceTest: the exact
            fields of 3DSTATE_STENCIL_BUFFER, DEPTH_STENCIL_STATE and COLOR_CALC_STATE, the clear rectangle, the allocation failure.
      - [x] Sampling a depth image after a HiZ resolve (`DeviceLimits::sampled_depth`): a D32Float image with kImageDepthAttachment |
            kImageSampled bound as R32_FLOAT (red the depth, then 0, 0, 1); before the first draw that samples it, when HizTracker says the
            depth buffer is behind HiZ (a fast clear or rendering with HiZ), the depth resolve of 11.7 runs on that image followed by a
            texture-cache invalidate, and the tracker marks it resolved (no second resolve while nothing drew into it). The pipeline model
            writes the depth buffer's Y-tiled memory only at a depth resolve, so a missing resolve reads stale memory (checked by
            mutation: the test fails without the resolve). The stencil plane of a sampled depth image is refused (`SamplerDesc::stencil`:
            Unsupported, W-tiled memory cannot be sampled, 11.11), and so are comparisons: the rest of `kFeature2DepthTextures` is the
            open item below.
      - [x] Copies (`copy_image`): through the 3D pipeline as 11.11 prescribes for Sandy Bridge (not the blitter): per copy a rectangle
            over the destination area of the destination level (bound as render target 0 at its LOD) with the copy kernel sampling the
            source level (a one-level view at its minimum LOD, nearest, clamped) texel for texel, then the render-target flush after the
            preamble and a texture invalidate, so that later copies and draws read it; uncounted by queries. `copies_from()`: two colour
            images of this device of the same format (both linear, one sample). Refused: inside a pass (BadPass), the same image, another
            format, a depth image, a level or a region outside either level, a layer other than 0 (BadDraw). IntelGen6PixelTest copies
            between levels of both formats, to the right edge, from a pass target its pass cleared, and checks every texel of both
            destination levels; IntelGen6GraphicsDeviceTest the surfaces, the LODs and the flushes. present() on the pre-production parts
            uses the same copy.
      Still open (each refused with `GdFailure::Unsupported` or a null object: the open gap "3D device: what is not offered"):
      Done in round 4, pass 6 (wave 2 pass 5):
      - [x] `copy_samples` (kFeature2SampleCopies, 11.11): every sample of a region into another image of the same format, sample
            count (1 or 4) and kind (2D), outside a pass, both rectangles inside their images, a depth image's depth and, when both
            images have one, its stencil plane. Each plane is copied by rectangle draws over its memory bound as a single-sampled
            render target, in pieces of at most 4096 x 4096 view elements from tile corners, each a unit the queries do not count:
            colour through the X-tiled view of the interleaved samples (the image's format), depth through its Y-tiled memory as
            R32_FLOAT, the stencil plane through the Y-tiled R8_UNORM view of W-tiled memory of 11.11 (twice as wide, half as tall:
            `stencil_view_to_w` / `w_to_stencil_view`). Two kernels (TGSI, compiled and placed by `initialize()`; integer operations of
            the back end) map the target position back to its pixel and sample (the 11.11 decode, or the identity for one sample),
            kill the positions outside the region, shift the pixel and encode the same sample of the source pixel, which is sampled
            nearest at its texel centre from a texture view of the source rectangle. Depth: depth resolves of both images first (the
            source to be read, the destination for the pixels the copy leaves), a render-target and depth-cache flush with a texture
            invalidate before, a render-target flush after, then a HiZ resolve of the destination (its memory was written without HiZ;
            HizTracker marked so). Refused: inside a pass (BadPass); the same image, another format, sample count or kind, a region past
            either image, a negative origin (BadDraw); an empty region is no work. IntelGen6PixelTest (`test_copy_samples`,
            `test_copy_samples_wide`, `test_copy_samples_refused`): every sample of the destination against the source's sample of the
            shifted pixel or the clear value, in both byte orders, with and without the swizzle, regions at odd and even offsets and at
            the images' edges, 4x and one sample, depth with and without a stencil plane (depth as the depth test sees it after the HiZ
            resolve, stencil bytes in memory), a 3000-pixel-wide copy over several pieces, every refusal; checked by mutation (without
            the HiZ resolve, or with one bit of the stencil view's formula wrong, the test fails). IntelGen6LayoutTest checks that the
            stencil view reaches the byte of the stencil pixel it stands for (with the swizzle too) and that the two formulas invert.
            IntelGen6GraphicsDeviceTest: the feature bit, the kernels, every allocation of `initialize()` failing in turn.
      - [x] Depth resolves and resolve modes (`kFeatureDepthResolve`, `kFeatureResolveModes`, 19 item 19): `resolve_image` in every
            `ResolveMode` - the average, the per-channel minimum and maximum, sample 0 - of colour images and of depth images. The
            resolve kernel computes all four combinations of a pixel's samples and weighs them by a constant row (one weight 1, the others
            0, so the chosen one comes out exactly). Depth: a depth resolve of the source first (its memory holds the true depth, 11.7),
            the render-target and depth-cache flush with a texture invalidate, the source's Y-tiled memory read as R32_FLOAT and the
            destination's memory written as an R32_FLOAT target, the stencil plane's sample 0 when both images have one (the plane copy
            of copy_samples with a 4x source and a single-sampled destination), then the render-target flush and a HiZ resolve of the
            destination. Refused (BadDraw): a mode past Max, a colour source into a depth image or the reverse, everything refused before.
            IntelGen6PixelTest (`test_resolve_modes`, `test_depth_resolve`, `test_multisample_images`): every channel of every pixel in
            each mode and byte order against the combination of the source's samples read from memory (the average within one step of
            rounding, the others exact), the depth of every pixel in each mode as the depth test sees it after the HiZ resolve, the
            stencil's sample 0, a 3000-pixel-wide depth resolve, a destination without a stencil plane; checked by mutation (min and max
            swapped, or the HiZ resolve left out, fails it).
      Done in round 4, pass 5 (wave 2 pass 4):
      - [x] 4x multisampling (`kFeatureMultisample`, `DeviceInfo::sample_counts` bits 1 and 4; 9.8: 4x is the only count). Images:
            B8G8R8A8 or R8G8B8A8 colour attachments and D32 depth attachments (with or without the stencil plane) of 4 samples, 2D,
            one level, usage exactly the attachment bit (never sampled, presented, read or written by pixels: those calls fail); the
            colour X-tiled, the depth Y-tiled with its HiZ buffer, the stencil W-tiled, all laid out 2W x 2H (9.8) and interleaved as
            11.11 gives it (sample S of pixel (X, Y) at X' = ((X & ~1) << 1) | ((S & 1) << 1) | (X & 1), Y' = ((Y & ~1) << 1) | (S & 2) |
            (Y & 1); `interleaved_sample` now follows that formula, see the open gap "4x interleave"). A pass refuses attachments of
            different counts (BadPass). Draws: 3DSTATE_MULTISAMPLE with the pass's count, the standard positions and the centre pixel
            location, 3DSTATE_SAMPLE_MASK all samples; triangles of a `multisample` pipeline ON_PATTERN in SF and WM, everything else
            (lines, points, triangles without `multisample`, the clears) OFF_PIXEL, all or nothing by the centre as the interface asks;
            the kernel once per pixel (PERPIXEL); `alpha_to_coverage` with `multisample` on a 4x pass (BLEND_STATE's bit, the WM kill bit
            so the late test sees the reduced coverage), ignored otherwise as the interface says. The render-target surface's
            NumberOfMultisamples and its height quirk, the depth buffer at the logical size. `resolve_image` (ResolveMode::Average only;
            other modes, depth sources, a different format or size, a single-sampled source, inside a pass: BadDraw or BadPass): a
            rectangle draw into the destination with a resolve kernel (TGSI, compiled and placed by `initialize()`) that reads the four
            samples of each pixel from the source's single-sampled X-tiled view by the interleave formula (FLR of the pixel position) and
            averages them, in pieces of at most 8192 x 8192 view samples whose view starts at a tile boundary, then the render-cache flush
            and texture invalidate. The pipeline model checks 3DSTATE_MULTISAMPLE (count, location, positions), SAMPLE_MASK, the SF/WM
            raster and dispatch modes against the count, refuses ON_PATTERN lines and points and per-sample dispatch, rasterises per sample
            with the top-left rule at the programmed positions, tests depth and stencil and writes the render target per sample at the
            interleaved addresses, and counts PS_DEPTH_COUNT per sample. IntelGen6PixelTest: the images and their refusals, the exact
            resolve of a clear in both byte orders, coverage at the sample positions against a reference (partly covered pixels give the
            average), the centre rule without `multisample`, lines on a 4x pass, depth and stencil per sample (each sample's value read
            back), alpha to coverage (0, 1, 2 and 4 kept samples, off without `multisample`, nothing on a single-sampled pass), the
            occlusion query's sample count, a 6000-pixel-wide resolve in two pieces; IntelGen6LayoutTest the interleave as a bijection.
      Done in round 4, pass 4 (wave 2 pass 3):
      - [x] Cube, 3D and array textures (`kFeatureTextureKinds`): `ImageDesc::kind` Texture2DArray (1 to 256 layers), TextureCube (six
            square faces, +X, -X, +Y, -Y, +Z, -Z as layers 0 to 5) and Texture3D (1 to 2048 slices, at most 2048 x 2048, section 1),
            B8G8R8A8 or R8G8B8A8, sampled only and of one level (layered targets and mipmapped layers are kFeature2LayeredTargets and
            kFeature2MipmappedLayers, not offered); arrays and cubes in the gen4 2D layout with the layers QPitch apart, volumes in the
            gen4 3D layout (9.8); `layer_count()`, `write_layer_pixels` / `read_layer_pixels`. The fragment module's texture targets
            from its TGSI (`DCL SVIEW`: 2D, 3D, 2D_ARRAY, CUBE; 1D, 1D_ARRAY and CUBE_ARRAY refused at creation) kept by the pipeline, an
            image of another kind on a unit refused at the draw (TextureRefused); the surface state's type (2D with the layer count,
            3D with the slice count, CUBE with its six face enables); SAMPLER_STATE with the D3 or Cube target: a volume's r clamped
            (CLAMP, never CLAMP_BORDER, 11.4), a cube CLAMP on all three axes (no filtering across faces, as the interface asks: not
            the seamless CUBE mode), an array's layer rounded and clamped by the sampler; `bind_texture_view` of the whole image of its
            own kind, anything else Unsupported; `copies_from` false for layered images (the CPU copies them). The pipeline model
            samples arrays (the layer from r, rounded and clamped, plus the minimum array element), cubes (the face of the longest axis
            and the cube-map table, all six face enables required, CLAMP required) and volumes (slices filtered like the other axes)
            from memory by its own reading of 9.8. IntelGen6PixelTest (`test_texture_kinds`): each kind in both byte orders, nearest and
            linear, against a reference from the interface's rules (layers by rounding and clamping, slices at their centres, between
            them and clamped, every face, directions that change face along a band, coordinates past the edges); IntelGen6GraphicsDeviceTest
            (`test_texture_kinds_batch`): the surface and sampler fields, the layer access and its refusals, every image the kinds do not
            take, the kind mismatch both ways, the refused targets, the views, a layered image as a pass target.
      - [x] Tiled colour images: every colour image (2D with its levels, arrays, cubes, volumes) is X-tiled (9.7), the CPU reading and
            writing its pixels through `element_offset` with the 9.6 swizzle that the GT set up (`IIntelGen6RenderEngine::swizzling()`,
            read from the set-up report at attach); present() copies it with XY_SRC_COPY_BLT's tiled-source bit and the pitch in dwords.
            X rather than Y: the blitter reads X with its tiled bit alone, while a Y source needs BCS_SWCTRL, a register load that is
            replaced by MI_NOOP in an unprivileged batch when the per-process GTT is off (10.3); X is listed for colour render targets
            and textures (9.7). Checked by IntelGen6GraphicsDeviceTest (`test_tiled_images`: the memory word of every pixel, with and
            without the swizzle, across tile rows and levels, every write path; present's tiled bit, its pitch, no BCS_SWCTRL load), by
            IntelGen6PixelTest (textures, kinds, copies and render targets drawn and read with the swizzle on and off: the model's GPU
            side applies it as the memory controller does) and by IntelGen6InstanceTest (present on the streamer model, which now copies
            X-tiled operands with the swizzle ARB_MODE says).
      - [x] Stream output of the vertex stage (`kFeatureStreamOutput`; section 18 item 20, 11.8), wave 2 pass 6. The driver's
            stream-output GS kernel (`IntelGen6SolKernel.hpp/.cpp`, written with IntelEuAssembler from 11.8 steps 1 to 5 and the
            message formats of ExecutionUnitIsa.md 11.11.4 and 11.12.10): the room check of index 0 plus the vertex count against the
            maximum index in the SVBI payload, the destination indices with the two TRISTRIP_REVERSE orders, one streamed vertex
            buffer write (render cache, message type 13) per vertex and entry with the components moved to the front of the header
            (the position's y negated, an output the shader does not write as zeros), the commit on the last write and the move that
            waits for it, then FF_SYNC and the URB writes of the vertices with the start/end flags (polygon edge gating, vertices of
            any length in parts of up to 14 registers). One kernel per primitive size (points, lines, triangles) at pipeline creation.
            The device (IntelGen6GraphicsDevice): kBufferStreamOutput buffers, bind_stream_output with offsets, kStreamOutputAppend
            and ends, the declaration checks of the interface, the GS binding table of one buffer surface per entry (3DSTATE_GS in
            its stream-output form with GS statistics off, the URB split with the GS, four 3DSTATE_GS_SVB_INDEX), each draw started
            at the buffers' unwritten parts so that what it writes is known when it is built (the fill counts kept in software,
            11.8), the close of every used buffer at the first primitive that does not fit, rasterized_stream -1 by the clipper's
            REJECT_ALL, a render cache flush and a VF invalidate after the draw, `IBuffer::stream_output_filled` at a rebind and at
            the end of a submit. Checked by IntelGen6SolKernelTest (the kernel on the GS thread model: every record, the room edge,
            both reversed orders, points, lines, pass-through, 40-slot vertices, polygons, the surface bounds check, 64 entries,
            every refused request) and IntelGen6StreamOutputTest (the device over the pipeline model, whose geometry stage runs the
            kernels: records against the interface's rules, two buffers, padding untouched, append, ends, overflow and closing,
            instances, an unbound buffer, rebinding, the SO queries, rasterized_stream -1, captured vertices drawn again, every
            refusal).
      - [ ] Geometry shaders (`kFeatureGeometryShaders`; section 18 item 20). The encoders are done (G5 3DSTATE_GS in its user form),
            but a pipeline's geometry module needs the Gen6 geometry stage in the shared ExecutionUnitIsa back end (integration
            request R5: `IntelEuShaderBackend` compiles Vertex and Fragment only). The feature bit is clear and
            `create_graphics_pipeline` refuses such pipelines (null, with a message).
      - [ ] The rest of `kFeature2DepthTextures`: comparison lookups (SamplerDesc::compare) and the stencil plane. Comparisons need the
            sample_c message from the ExecutionUnitIsa back end for TGSI SHADOW targets (integration request R4); the stencil plane needs a
            retiling copy (11.11: the W-tiled plane read through the W-to-Y view) into an R8_UINT texture and an integer texel load (ld),
            also R4.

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
- [x] I3a AVC encode, the PAK half (Video 5.2 to 5.6) (`IntelGen6Encode`, `IntelGen6EncodeSyntax`,
      `IntelGen6VideoStatusTables.hpp` generated from the 5.5 table): the buffer sizes and the coded-buffer layout (4 KiB header holding
      the status block, the bitstream from 4 KiB, the bound rounded down); MFX_AVC_IMG_STATE for encoding with every field of the 5.2
      table, the flat MFX_AVC_QM_STATE (58 dwords) and MFC_AVC_FQM_STATE (113 dwords of 0x10001000), MFX_AVC_DIRECTMODE_STATE with the
      order counts index / 2, MFX_AVC_SLICE_STATE for encoding (the decode fields, the next-slice position, every rate-control field of
      dwords 6, 8 and 9, the PAK-BSE offset), MFC_AVC_INSERT_OBJECT (bytes in bitstream order, valid bits of the last dword, emulation
      skip count, last header, end of slice; up to 4095 data dwords) and the two slice tails, MFC_AVC_PAK_OBJECT for intra and inter
      records; the first-level PAK batch in the 5.2 order with the chained second-level slice batch (5.4), which ends with
      MI_FLUSH_DW, the eleven status registers by MI_STORE_REGISTER_MEM (GGTT, 9.2 erratum), a zero dword and MI_BATCH_BUFFER_END;
      the status block decoded; the 5.6 re-encode decision (CQP once; CBR and VBR on a leaky-bucket HRD: a picture larger than the
      buffer holds raises the QP, a CBR picture too small to keep the rate lowers it, by the hardware's suggested change or 6 steps per
      doubling, giving up at the QP limits or after the attempts); the bitstream headers the driver inserts (SPS: Constrained Baseline
      for CAVLC or Main for CABAC, the level from table A-1, POC type 2, cropping, VUI timing; PPS; the I-slice header of an IDR or
      reference I picture with the CABAC alignment ones; emulation prevention for out-of-band use). Motion search: the VME message is
      not public (section 6), so the macroblock records are built on the CPU (`avc_intra_decide`: Intra16x16, the mode of least SAD
      over the source picture among those the neighbours allow, with the availability bits of the VME kernel; chroma DC as the PAK
      object forces it). The record layout and the PAK object's use of it are reference-driver facts (see the open gaps). Tested in
      IntelGen6EncodeTest: exact dwords of every command and batch, every refusal and short writer, the predictions against 8.3.3
      written out separately, pictures whose best mode is known, the status block with truncation and every single-bit flip, the rate
      control's cases, and the headers parsed back by the repository's H.264 stream parser (profile, level, size, cropping, POC
      type, entropy mode, slice position, QP, deblocking offsets, frame numbers, where slice_data() starts).
- [x] I3b AVC encode session (Video 1, 5.2 to 5.6) (`IntelGen6EncodeSession`: `IntelGen6AvcEncoder`, an `IVideoEncoder`;
      `IntelGen6VideoCodec::create_encoder` / `create_avc_encoder`, H.264 in `encode_codecs`). Per picture: conversion to I420, the
      source written padded (last column and row repeated) into a Y-tiled NV12 surface with the 9.6 swizzle; the intra records of I3a
      into the VME output buffer; the slice batch (slices of whole rows; SPS and PPS before the first slice of an IDR picture; the slice
      header; the PAK objects; the tail; the status reads into the coded buffer's header); the PAK batch on the video ring through
      `IIntelGen6VideoEngine`; the status block read back; the 5.6 loop (CQP once, CBR/VBR re-encoded at the rate control's QP, the
      hardware's QP suggestion as the step); the coded bytes, which start with a start code, as one Annex B access unit. Buffers: the
      source and reconstructed surfaces, the row stores, macroblock status and stream-out (16 bytes per macroblock), the current
      picture's direct-mode buffer (64-byte aligned halves), the VME output, a coded buffer of 400 bytes per macroblock (A.3.1's
      MaxMbBits) plus the header and 64 KiB, the two batches. Stream: IDR every `keyframe_interval` pictures, I pictures (nal_ref_idc 3,
      frame_num counting modulo 16) between, idr_pic_id counting; a refused picture makes the next one IDR. `last_failure()` names the
      step that failed. Every picture is intra: P pictures need vectors in the inter record's motion-vector half, which is not
      described (open gaps). IntelGen6EncodeSessionTest against `tests/FakeIntelGen6Pak.hpp` (a PAK model: the 5.2 order and every
      address checked, the insert objects with emulation prevention, each PAK object coded as Intra16x16 CAVLC with the record's mode
      and the object's QP from the source surface and the model's own reconstruction, the tails, the status registers): decoded by the
      CPU H.264 decoder, the pictures equal the model's reconstruction exactly (filter off, QP 4 to 51, 3 slices, IDR and I pictures)
      and are close to the source (PSNR); cropping of 50 x 34; frame numbers and IDR ids over 21 pictures; re-encodes against the
      model's real sizes and with a QP suggestion; the commands of a CABAC stream (headers only: the model has no CABAC coder); BGRA
      input; every failure (each allocation, heap failures, a hang, a failed request, empty, oversized and start-code-less output, a
      batch never run, wrong frames, an unusable or stale engine, bad options and configurations); two sessions on two threads; no
      leaks.
- [x] I4a The video engine path and the H.264 and MPEG-2 sessions (`IntelGen6VideoEngine`, `IntelGen6VideoDecode`,
      `IntelGen6VideoCodec`). The engine: buffers in the low 4 GiB bound contiguous and cached (LLC) in the GGTT and the aliasing
      PPGTT, unprivileged batches on the video ring, a batch that does not finish recovered through `recover()` of the video engine
      and reported as Timeout, `detach()` at stop that waits for the calls under way, and a generation that changes with every start
      so that a session from before a stop refuses work. The buffers of a stream (Video 3.2 row stores and bit plane, a surface and
      direct-mode buffer per slot, slice data with each piece at its own page and 64 zero bytes behind, a growing batch), Y-tiled
      read and write with the CPU-side swizzle of 9.6, NV12 to I420 readback for frames and fields, mid-grey for a picture that could
      not be decoded. H.264: `H264StreamParser` and `h264::Dpb` (the CPU decoder's own parsing, order counts, marking, reference lists
      and output order), the 3.3 frame stores from the DPB slots, direct-mode buffers and order counts, scaling lists, weights, each
      slice's NAL unit at a page start with the first macroblock's bit offset, frame-num gaps filled with grey frames, field pairs in
      one surface, avcC configuration, I420 or any output format through `convert_frame`. MPEG-2: the CPU decoder's syntax with the
      engine as its `mpeg2::IOffload` (sequences that are not MPEG-1 and are 4:2:0 up to 2048 x 2048 go to the engine; their buffers
      are allocated at the sequence header so that a sequence without memory stays on the CPU decoder), references by the rule of
      the open gap below, matrices in zig-zag order. The device: H.264 and MPEG-2 (and, since I4b, VC-1) decode up to 2048 x 2048, no encoder, created by
      the instance after the request path starts and taken away at stop. Tested in IntelGen6VideoTest against an MFX engine model
      (`tests/FakeIntelGen6Mfx.hpp`, every address checked against the live buffers): 18 H.264 streams (CAVLC, CABAC, B frames,
      scaling matrices, long-term references, fields, MMCO, MBAFF, PAFF, monochrome, PCM, frame-num gaps, pyramids, POC types 1 and
      2) compared slice by slice with the CPU decoder (slice types, current and reference order counts, long-term flags), the slice
      bytes the engine reads equal to the stream's NAL units, the pictures handed out the ones painted for them in the CPU decoder's
      output order; 8 MPEG-2 streams (frames and fields) with the CPU decoder's output order and the anchor references; allocation
      failures at every allocation, hung and refused batches, the engine going away, a new generation, truncated and bit-flipped
      streams. IntelGen6InstanceTest runs the device of a started instance on the real request path and the streamer model (which
      now walks MFX commands with their 12-bit length): batches, a hang and its recovery, an H.264 and an MPEG-2 stream, stop and
      start.
- [x] I4b The VC-1 session (`IntelGen6Vc1Decode`, `IntelGen6Vc1Decoder`) and VC-1 in the codec device. The CPU decoder's syntax with
      the engine as its `vc1::IOffload` (as for MPEG-2): sequences that are progressive, Simple, Main or Advanced profile, without
      MULTIRES or X8 intra and up to 2048 x 2048 go to the engine, their buffers allocated at the sequence header (a sequence without
      memory stays on the CPU decoder; interlaced, range-reduced and the other sequences are decoded by the CPU decoder whole). Per
      picture (Video 3.6, `vc1_engine_picture`): the picture type (a skipped picture as a P picture whose bit plane marks every
      macroblock skipped), CONDOVER as its syntax code, PQUANT, the uniform quantizer and half step, the alternate PQUANT configuration
      and edge mask from DQUANT/DQUANTFRM/DQPROFILE/the edges/DQBILEVEL (the 8.1.1.7 edge numbering), implicit quantizer, overlap, loop
      filter, sync marker, REFDIST, the unified MV mode and the interpolation (from MVMODE2 under intensity compensation), fast UV MC,
      extended MV range, the raw flags and the presence of exactly the planes the picture codes, the VLC tables, the transform type
      (8x8 at macroblock level without VSTRANSFORM), BFRACTION, the backward reference's direct-mode flag, rounding, intensity
      compensation of the forward reference, range-reduction frame. The bit planes into the 4-bit-per-macroblock buffer
      (`vc1_bitplane_values`, `vc1_pack_bitplane`); the forward reference in the even frame stores and the backward one in the odd
      ones; a P (or skipped) picture writes its slot's direct-mode buffer, a B picture reads its backward reference's when that was a
      P picture; the frame unit and the slice units after their start codes into the slice-data buffer with the first macroblock's
      bit offset converted to the stored bytes (`vc1_escaped_bit_offset`, the CPU decoder's own escape rule), rows checked in order
      (`vc1_unit_payloads`, `vc1_unit_slices`); the picture read back into the CPU decoder's frame, grey on failure. The codec device
      announces and creates VC-1 sessions (with the Simple/Main sequence header as configuration). Tested in IntelGen6VideoTest: 31
      real streams (19 on the engine: Simple, Main and Advanced profile, intra, P, B, skipped pictures, mixed MV, odd sizes, the loop
      filter, non-uniform and explicit quantizers; 12 on the CPU decoder: interlaced frame and field pictures, range reduction), the
      engine path compared with the CPU decoder picture by picture (engine picture type, references, the bit-plane buffer against the
      CPU decoder's planes, direct-mode buffers written and read, the slice bytes the engine reads and their first macroblock), the
      output order and the pictures painted for them; single pictures for every mapping above; a frame unit and two slices with
      emulation-prevention bytes through the batch builder; hung and refused batches, the engine going away, memory running out at
      every allocation, truncated and bit-flipped streams. IntelGen6InstanceTest decodes an Advanced profile stream through a started
      instance's device on the request path and the streamer model.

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
| 11.8 the driver's stream-output geometry kernel | `IntelGen6SolKernel.hpp/.cpp` | IntelGen6SolKernelTest (with `tests/FakeIntelGen6Gs.hpp`), IntelGen6StreamOutputTest | complete against the GS thread model; the device's stream output against the pipeline model |
| 11 (the 3D device), 11.4 per draw, 11.7 HiZ use, stencil and the depth resolve before sampling, 11.9 flushes, 11.11 copies, 13.3 present, 16 (present without the blitter) | `IntelGen6GraphicsDevice.hpp/.cpp`, `IntelGen6Shaders.hpp/.cpp`, `IntelGen6RenderEngine.hpp/.cpp`, `IntelGen6Instance.hpp/.cpp` | IntelGen6GraphicsDeviceTest, IntelGen6PixelTest, IntelGen6InstanceTest | the device and the link checked by their batches, their draws, stencil, sampled depth, copies and both present paths by their pixels (the 3D pipeline model, which keeps the stencil bytes in W-tiled memory and writes depth memory only at a resolve), the engine path and the hand-out over the GT and streamer models |
| Video companion 3 (MFX commands, scratch sizes, frame stores, MPEG-2/AVC/VC-1 decode batches) | `IntelGen6Mfx.hpp/.cpp`, `IntelGen6Decode.hpp/.cpp` | IntelGen6DecodeTest | complete: exact dwords, every rule, every short writer |
| Video companion 3.6 VC-1 session, VC-1 in the codec device | `IntelGen6Vc1Decode.hpp/.cpp` | IntelGen6VideoTest, IntelGen6InstanceTest | complete against the MFX engine model and the CPU decoder (progressive pictures; see the open gaps) |
| Video companion 5 (AVC encode: PAK commands, records, batches, status, rate control, headers) | `generate_tables.py`, `IntelGen6VideoStatusTables.hpp`, `IntelGen6Encode.hpp/.cpp`, `IntelGen6EncodeSyntax.hpp/.cpp` | IntelGen6EncodeTest | the PAK half complete: exact dwords, every rule, every short writer |
| Video companion 1, 5 (the AVC encode session, `IVideoEncoder`) | `IntelGen6EncodeSession.hpp/.cpp`, `IntelGen6VideoCodec.hpp/.cpp` | IntelGen6EncodeSessionTest (with `tests/FakeIntelGen6Pak.hpp`), IntelGen6VideoTest | intra pictures (IDR and I), CAVLC checked end to end against the CPU decoder; CABAC by its commands; no P/B pictures (open gaps) |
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
  stay on. The instance and display tests use `@needs` (DisplayLegacy and ExecutionUnitIsa included) with DisplayLegacy's test
  dependencies, the TGSI parser and SoftFloat that ExecutionUnitIsa's back end needs, and the full sanitizer set.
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
- The 3D device keeps one command buffer and one state buffer (64 KiB each by default, `GdLimits`) and reuses them for each batch:
  `submit()` waits for each batch it runs, so a buffer is never written while the engine reads it. Every draw, clear and pass end is
  built in a staging writer first and copied into the batch only whole; when either buffer is full the batch runs and the unit is built
  again in a fresh one (the URB and every state item are emitted again there). The state is emitted in full for every draw: the
  dirty tracking of G1 is kept for the URB only. Everything a submit does after a failure is dropped; batches already run stay done.
- Images are linear (colour) so that the CPU reads and writes them without the swizzle and the blitter copies them as they are; depth
  images are Y-tiled as 9.7 requires and never read by the CPU (depth textures are not offered).
- The render engine never runs a client batch in the default image: the default image holds the golden state and is only copied. The
  kernel context (a copy) is where the engine is left for suspend, destroy and idle.

## Never run on hardware

Nothing of this unit has run on a Sandy Bridge machine: the project has none, and no QEMU machine emulates an Intel GPU. The register
sequences are checked against `tests/FakeIntelGen6Gt.hpp`, a register model written from sections 5 and 6 (masked registers, the
forcewake acknowledge, the GT FIFO), the engines against `tests/FakeIntelGen6Engines.hpp` (ring registers as 5.1 describes them), the
rings, contexts and semaphores against `tests/FakeIntelGen6Streamer.hpp` (a command streamer executing MI_NOOP, MI_USER_INTERRUPT,
MI_FLUSH_DW, MI_LOAD_REGISTER_IMM, MI_STORE_REGISTER_MEM, MI_SEMAPHORE_MBOX, MI_SET_CONTEXT with a saved model state,
MI_BATCH_BUFFER_START and PIPE_CONTROL as 10.1 to 10.6 and 11.9 describe them, walking 3D batches by their lengths with the 11.9
PIPE_CONTROL rules, copying the pixels of a linear or X-tiled XY_SRC_COPY_BLT on the blitter ring (with the swizzle ARB_MODE selects), and reporting every rule a ring breaks), the
mailbox commands against `tests/FakeIntelGen6Pcode.hpp` (5.7), the interrupt banks against `tests/FakeIntelGen6Irq.hpp` (14), the layouts against values worked out by hand from 9.8, and the command encoders against the exact dwords that sections 10.3 to 10.5 and 11.9 spell out. The PCI side is checked against `tests/FakeIntelGen6Pci.hpp` (BARs that size, an MSI capability). The decode sessions are checked against `tests/FakeIntelGen6Mfx.hpp`, a model of the MFX engine that walks the batches and paints the pictures; no picture has been decoded by a real engine. The x86-64 kernel does not reach the unit yet: it is not in `Units.list` (request R2).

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
| TSan | `scripts/driver-unit-check.sh` has no switch for `-fsanitize=thread`. Every test is built by hand with the check script's flags and `-fsanitize=thread` in place of ASan/UBSan, into `build/hosttmp/IntelGen6/tsan` (`build/hosttmp/IntelGen6/tsan.sh`): the 13 tests of pass 4 in pass 4, the 4 of pass 5 and the 6 of pass 6 in pass 6; all passed with no report. The review after round 4, pass 1 ran IntelGen6InstanceTest (now with the render engine and the 3D device), IntelGen6RequestsTest, IntelGen6EncodeSessionTest and IntelGen6SetupTest again under TSan: no report. The review after wave 2 pass 6 ran IntelGen6InstanceTest (with the stream-output device) under TSan again: no report. The script is not part of the repository; a TSan switch in the check script would make this reproducible. |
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
| MFX command lengths | The generated command table (from Mesa's genxml) gives lengths that disagree with the production driver for four MFX commands: MFX_AVC_SLICE_STATE 11 dwords (table 10), MFX_AVC_WEIGHTOFFSET_STATE 98 (table 50), MFX_MPEG2_PIC_STATE 4 (table 3), MFX_VC1_PRED_PIPE_STATE 7 (table 4); and its MFX_SURFACE_STATE header has pipeline 0 (0x60020004) where the command is 0x70010004. The unit uses the production values; IntelGen6DecodeTest checks the headers against the table where the two agree. |
| Decode facts from the reference driver | The Video companion leaves these open; they were resolved from intel-vaapi-driver (gen6_mfd.c, i965_decoder_utils.c) and need a hardware run: MFD_AVC_BSD_OBJECT dword 1 is the slice data size minus the slice data offset; MBAFF slice positions shift y left by one and keep the macroblock number unshifted; the VC-1 bitplane packs the even macroblock in the low nibble; the VC-1 overlap smoothing conditions; the MFX_AVC_IMG_STATE layout (checked against the document, which agrees). |
| VC-1 facts from the reference driver | The Video companion leaves these open; they were resolved from intel-vaapi-driver (gen6_mfd.c) and need a hardware run: Advanced profile I pictures are programmed as BI pictures; the forward reference goes in the even frame-store slots and the backward one in the odd ones (unused slots 0); dword 2 bits 11:10 are the alternate PQUANT configuration (0 none, 1 edges, 2 per macroblock, 3 bi-level), not DQPROFILE itself, and DQUANT = 2 means all four edges; the bit-plane nibble holds the VA-API bit assignment (I/BI: bit 1 ACPRED, bit 2 OVERFLAGS; P: bit 1 SKIPMB, bit 2 MVTYPEMB; B: bit 0 DIRECTMB, bit 1 SKIPMB). |
| VC-1 skipped pictures | The CPU decoder does not report where a skipped picture's header ends, so the engine is given its frame unit with the first macroblock at the end of the data (no macroblock layer is read for a picture whose every macroblock is skipped by the bit plane, 3.6). A hardware run settles that the engine reads nothing there. |
| VC-1 sequences on the CPU | Interlaced sequences (the engine's interlaced programming is not described, section 19), MULTIRES (the engine has no resampling state), X8 intra and the Complex profile stay on the CPU decoder, as do range-reduced and (when the CPU decoder sees them at the sequence) range-mapped sequences by the CPU decoder's own rule; range mapping that starts at a later entry point is applied by the CPU decoder to the engine's pictures at output. |
| VC-1 slices with real data | No progressive test stream has slice units or an emulation-prevention byte before a first macroblock; slices and the escaped offsets are tested with made-up units only (IntelGen6VideoTest `test_vc1_slices`). |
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
| MPEG-2 reference slots | The Video companion does not say which reference goes in which of the four MFX_PIPE_BUF_ADDR_STATE reference slots for MPEG-2. The unit uses the order of the repository's Skylake session (forward then backward; the current frame for the second field of a P field pair; a field picture's bottom pair when frame_pred_frame_dct is off); a hardware run settles it. |
| AVC scaling list order | MFX_AVC_QM_STATE is given the lists in raster order (as the H.264 parser's `effective_scaling` gives them, and as VA-API passes them to this engine); the document does not state the order. |
| Monochrome H.264 | The engine is told chroma_format_idc 0; the chroma planes handed out are mid-grey, written by the CPU, as the standard's output of a monochrome picture is. |
| MPEG-1 | MPEG-1 sequences stay on the CPU decoder: the Video companion describes MPEG-2 decode only. |
| AVC encode: macroblock records | The VME message is not public (section 6), so the records are built on the CPU. Their layout is taken from intel-vaapi-driver (the intra kernel writes back VME dwords 0, 4, 5, 6; `gen6_mfc.c` copies them into the PAK object) and the VME output description of the Intel C-for-Media compiler headers (Gen7.5): dword 0 bits 5:4 intra mode, bit 13 intra; dword 1 bits 3:0 the Intra16x16 mode; dword 3 bits 6:2 availability (A/E 0x60, B 0x10, C 0x08, D 0x04, as the kernel sets them), bits 1:0 chroma mode, which the PAK object clears (chroma DC). Only Intra16x16 records are made. A hardware run settles that the Gen6 PAK reads them so. |
| AVC encode: insert-object valid bits | 5.3 gives bits 13:8 as the number of valid bits in the last data dword; the unit writes 32 for a full last dword, where the reference driver writes `length & 0x1f` (0). A hardware run settles which the PAK expects. |
| AVC encode: suggested QP change | MFC_IMAGE_STATUS_CONTROL bits 23:16 give "the QP change the hardware suggests"; its sign convention is not stated, so the rate control uses its magnitude and takes the direction from the HRD model. |
| AVC encode: minimum frame size unit | MFX_AVC_IMG_STATE dword 4 bits 31:16 take the driver's 400 without a stated unit; the unit passes the value through. |
| AVC encode: HRD model | 5.6 names the driver's HRD model without its rules; the unit uses the C.1 leaky bucket (buffer filling at the bitrate, each picture removed at its interval, a half-full start) and steers the next picture's QP by one step when the buffer is below a quarter or (CBR) above three quarters. |
| AVC encode: P and B pictures | The VME output's inter record is 160 bytes per macroblock, 128 of them motion vectors (5.1), but their layout is not described anywhere public (section 6: the VME message format is not in any published PRM volume). The PAK cannot be given CPU-made vectors, so the session codes every picture intra (IDR and I pictures); a stream at a given quality is larger than one with P pictures would be. |
| AVC encode: slice output offset | MFX_AVC_SLICE_STATE dword 7 is "the byte offset of this slice's output in the PAK-BSE buffer"; the reference driver (gen6_mfc.c) names the same offset for every slice of a picture, so the PAK appends the slices. The session writes 0 for every slice and takes the frame byte count (MFC_BITSTREAM_BYTECOUNT_FRAME) as the size of the whole access unit, headers included. A hardware run settles both. |
| AVC encode: stream-out buffer | Stream-out is on (5.2) but its size is not given; the reference driver points it at the macroblock status buffer (16 bytes per macroblock). The session gives it a buffer of its own of that size. |
| AVC encode: the tail object | 5.3 gives the tail's dwords but not what the PAK does with them; the model (and the session's reading of the coded bytes) assume the PAK writes rbsp_slice_trailing_bits at the end of the slice data and then the tail's zero bytes, which Annex B allows between NAL units. A hardware run settles it. |
| AVC encode: PAK model limits | The PAK model of the tests codes CAVLC only (CABAC streams are checked by their commands and headers) and does not run the in-loop filter (its reconstruction is compared with decoded pictures with the filter off; with the filter on, decoded pictures are compared with the source). |
| 3D device: VS URB entry size | The vertex stage's URB entry is sized from the larger of the fetched elements and the VUE slots the kernel writes (`entry_units`), since 11.5 sizes the entry from the VUE alone while the VS reads its inputs from the same entry. A hardware run settles whether the smaller size would do. |
| 3D device: front face | SF's front winding is set from the API's front face as seen on the render target with row 0 at the top (Direct3D viewport mode, 11.4); the 11.4 text does not say which winding the counter-clockwise bit means after the viewport's y flip. The pipeline model gives the bit that meaning (FRONTWINDING_CCW: counter-clockwise in window coordinates, y down), the one the reference Vulkan driver relies on (Mesa anv writes 1 for VK_FRONT_FACE_COUNTER_CLOCKWISE, Vulkan's orientation being taken in framebuffer coordinates with y down); IntelGen6PixelTest checks the device against it in every cull mode. The meaning itself comes from the reference driver, not the document; a hardware run confirms it. |
| 3D device: what is not offered | Target-independent rasterisation (`forced_samples`), centre sample patterns (`ImageDesc::centre_samples`); layered render targets and mipmapped arrays, cubes and volumes (kFeature2LayeredTargets, kFeature2MipmappedLayers); depth comparisons and stencil-plane reads; separate back-face stencil (kFeature2RasterizerState); geometry, tessellation and compute stages and storage buffers. Each is refused at creation or at submit (`GdFailure::Unsupported`) rather than drawn wrongly; the device's `DeviceInfo` offers none of their feature bits. None of them is a hardware limit. Depth comparisons and stencil-plane reads, and geometry shaders, are G10e's open sub-items (waiting for integration requests R4 and R5); layered targets, mipmapped layered images, separate back-face stencil, target-independent rasterisation, centre sample patterns, tessellation, compute and storage buffers are features of the interface beyond section 18's items 17 to 21 and are not in this checklist. Instancing, every vertex format, the queries and several colour targets are offered since round 4, pass 2; stencil, sampled depth images and copy_image since round 4, pass 3; 2D array, cube and 3D textures and tiled colour images since round 4, pass 4; 4x multisampling with resolve_image since round 4, pass 5. copy_samples, depth resolves and every resolve mode since round 4, pass 6. Stream output of the vertex stage since wave 2 pass 6. |
| Stream output: what the hardware counts | 11.8 says SO_NUM_PRIMS_WRITTEN and SO_PRIM_STORAGE_NEEDED advance with "SO statistics enable" in 3DSTATE_GS, but not on what event when the GS is the driver's kernel, which writes no primitive count of its own (a programmable GS reports one in its final URB write). The unit assumes the GS unit counts one primitive needed per thread with the SVBI payload and one written when index 0 plus the post-increment value is within the maximum index (the kernel's own room test); the reference driver also reads SO_NUM_PRIMS_WRITTEN for its queries on this generation without the kernel writing it. The pipeline model counts that way. The device's fill counts do not depend on it (they are computed in software), only the SO queries do. A hardware run settles it. |
| Stream output: facts the document leaves open | FF_SYNC's header DW0 is left as r0's DW0 (11.8 step 5 gives only DW1, the primitive count); the commit's response register is read by a MOV to wait for it (ExecutionUnitIsa.md 11.12.10); the GS dispatch GRF start is 2 for the driver's kernel (r1 the SVBI payload). The kernel writes one record of `count` components per entry from the front of the message header, the buffer surface's format (R32 to R32G32B32A32_FLOAT) deciding how many are written; the document says "the four components" (step 4), which with a narrower surface format is the same write. A single draw needs at most 2^26 records per buffer (a buffer surface has at most 2^27 entries); a draw that would write more while its buffers have room is refused (`GdFailure::Unsupported`) instead of being cut short. The fill counts are kept per submit: a submit that fails part way leaves `stream_output_filled` at the last rebind. Never run on hardware. |
| W tiling and the swizzle | 9.6 gives the bit-6 swizzle modes of X (9/10) and Y (9) tiling and does not name W. The unit takes W-tiled stencil to be swizzled like Y (bit 6 ^= bit 9 of the offset in the object), which is what the reference driver's CPU mapping of a W-tiled stencil buffer applies on swizzled machines (Mesa i965 `brw_offset_S8`); it makes 11.11's Y-tiled view of a stencil buffer reach the same bytes as the stencil unit, which copy_samples relies on. `cpu_offset` (and so `element_offset`) and the pipeline model follow it; the device's CPU never reads stencil memory (it is zero-filled at creation). A machine with swizzling on (symmetric dual-channel memory) and a stencil copy checked against a CPU read settles it. |
| 4x interleave | 9.8 describes each pixel's four samples as one 2 x 2 block (sample s at (2x + (s & 1), 2y + (s >> 1))); 11.11's formula, taken from the reference driver's blit code, interleaves the samples of a 2 x 2 block of pixels across a 4 x 4 block (X' = ((X & ~1) << 1) \| ((S & 1) << 1) \| (X & 1), the same for Y with S & 2). The two disagree; the unit follows 11.11 as the description of the hardware's layout and the device's resolve kernel and the pipeline model both use it. Only a resolve on the hardware of a draw with a known per-sample pattern settles it; if 9.8 is right, `interleaved_sample` and the resolve kernel's address arithmetic change (the kernel would then read one 2 x 2 block per pixel). |
| Alpha to coverage pattern | The document does not say which samples the hardware keeps for an alpha. The pipeline model keeps the first round(alpha * 4) samples, the interface's rule (as the software device does); the hardware may use another order or truncate. The resolved colour of a wholly covered pixel is the same either way when the count matches; a hardware run settles the count (the interface notes a real GPU that truncated 0.7 of 4 to 2). Dithering is never turned on. |
| OFF_PIXEL on a 4x target | 11.4 does not say what depth and coverage an OFF_PIXEL primitive gives the samples of a multisampled target. The unit and the model take every sample covered by the centre at the centre's depth, as the interface defines a draw without `multisample`. A hardware run settles it. |
| 4x depth buffer size | 3DSTATE_DEPTH_BUFFER is programmed with the logical width and height of a 4x depth buffer (the hardware applies the interleave, as for render targets); the document does not state it for depth, and it is the reference driver's choice. The HiZ and stencil buffers are laid out 2W x 2H. A hardware run settles it. |
| Texture kinds: facts the document leaves open | 9.8 calls a cube "a 6-layer array" without the order of its faces; the unit stores them +X, -X, +Y, -Y, +Z, -Z (the interface's order, the order Mesa's layer index uses). Which face a direction picks and where on the face it lands (the cube-map table, and which axis wins a tie) is not in the document; the pipeline model uses the OpenGL/Direct3D table with ties going to x, then y, and the tests keep away from ties. That the sampler rounds a 2D array's layer coordinate to the nearest and clamps it to the layers is not stated either (Mesa's i965 does nothing in the shader for it on this generation, which implies the hardware does it). The document puts no restriction on the tiling of 3D surfaces, so volumes are X-tiled like the other colour images. A hardware run settles all four. |
| Instance ID and the start instance | The document does not say whether the fetcher's STORE_IID value and the INSTANCEDATA element index include 3DPRIMITIVE's StartInstanceLocation. The device therefore never programs it (0) and applies a start instance itself: per-instance buffers are rebased by `first_instance / step_rate` elements and, when the shader reads the instance ID with a start instance other than 0, the ID comes from a buffer the device writes. Checked only on the pipeline model, whose fetch follows the same reading; on hardware the ID buffer path is correct either way. |
| Query timestamps | The timestamp is read by PIPE_CONTROL's post-sync write (36 bits, 80 ns per tick as 11.10 gives) and extended to 64 bits in software across wraps between reads; a query of more than one wrap (about 91 minutes) between two reads cannot be told apart. TimestampDisjoint is always 0: the document says nothing of what stops or resets the counter (RC6 entry is not said to). Unverified on hardware. |
| Query exclusions | The device's own clears and HiZ operations inside an open query are bracketed by counter snapshots in a ring of 64 records per batch and subtracted from the query's result; the model counts them as hardware would. A batch that would hold more records is flushed first. |
| 3D pipeline model: what it settles | The pixel model (`tests/FakeIntelGen6Pipeline.hpp`) is written from the same document as the unit, so a misreading shared by both would pass. Its line rule (a one-pixel parallelogram along the major axis, no last pixel) and point rule (a square of the point width) are only exercised where the coordinates put every pixel centre clearly inside or outside, and clipping against the planes is not modelled (a draw that needs it fails the model). A hardware run settles the rest. |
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

### R3: the 3D device reaches the render node
- File: src/Graphics/RenderNodeAccel.cpp (`RenderNode::build_accelerated`)
- Change: the branch of DriverArchitecture.md 4.3 that takes `GpuNode::unit->graphics_device()` when the node's unit offers one (this
  unit's `IntelGen6Instance::graphics_device()`, valid from start() to stop()).
- Why: the instance hands the device out (G10b), but nothing above the driver host asks for it.
- Without it: the 3D device is reached only by the host tests; Sandy Bridge renders with the software device.

### R4: depth comparisons and integer texel loads in the Gen6 shader back end
- File: src/Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuShaderBackend.cpp (`Compiler::emit_texture`, the pixel-shader path)
- Change: TGSI SHADOW1D/SHADOW2D/SHADOWCUBE targets compiled to the sample_c message (the reference in the parameter after the
  coordinates, the comparison from SAMPLER_STATE's shadow function), and TXF to the ld message (integer texel coordinates and LOD), for
  Gen6 SIMD8 kernels; the metadata saying which sampler units compare.
- Why: `kFeature2DepthTextures` asks for comparison lookups (SamplerDesc::compare) and reads of a depth image's stencil plane, which on
  Sandy Bridge is W-tiled and must be retiled into an R8_UINT texture and loaded as integers (Gen6SandyBridge.md 11.11).
- Without it: the device offers `DeviceLimits::sampled_depth` (the depth plane, red) and refuses comparisons (TextureRefused) and the
  stencil plane (Unsupported); kFeature2DepthTextures stays clear.

### R5: the Gen6 geometry stage in the shader back end
- File: src/Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuShaderBackend.cpp (the stage dispatch of the compiler)
- Change: compile `ShaderBackendStage::Geometry` TGSI for Gen6: the GS thread payload and URB reads of the input vertices, EMIT and
  ENDPRIM as URB writes of the output VUEs with the primitive-start and primitive-end flags, the SVB write message for stream output,
  and the metadata (output vertex count, topology, URB entry size) the unit's 3DSTATE_GS encoder (G5) takes.
- Why: Gen6SandyBridge.md 11.8 and section 18 item 20 (geometry shaders and stream output through SVBI); kFeatureGeometryShaders needs
  a GS kernel compiled from the pipeline's geometry module.
- Without it: the 3D device refuses pipelines with a geometry module (create_graphics_pipeline returns null) and does not offer
  kFeatureGeometryShaders. (Stream output of the vertex stage does not need it: the unit's own kernel, G10e.)

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge --test IntelGen6CommandsTest
python3 -I src/Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/generate_tables.py     # regenerate the tables
```

Tests: IntelGen6TablesTest, IntelGen6DeviceTest, IntelGen6SetupTest (real threads), IntelGen6CommandsTest, IntelGen6LayoutTest,
IntelGen6EngineTest (real threads), IntelGen6PowerTest (real threads), IntelGen6InterruptsTest, IntelGen6ResetTest, IntelGen6RpsTest,
IntelGen6GtTest, IntelGen6ContextTest, IntelGen6RequestsTest (with the command-streamer model and real threads), IntelGen6BlitterTest,
IntelGen6OaTest, IntelGen6I915Test, IntelGen6InstanceTest (real threads: the deferred work and the heartbeat; the video and render
engines and the 3D device on the streamer model), IntelGen6RenderTest,
IntelGen6DrawTest, IntelGen6SurfaceTest, IntelGen6VertexTest, IntelGen6DepthTest, IntelGen6Blit3dTest, IntelGen6MediaTest,
IntelGen6GraphicsDeviceTest (the batches of the 3D device, an engine model), IntelGen6PixelTest (the 3D device's pixels on the 3D pipeline model),
IntelGen6SolKernelTest (the stream-output kernel on the GS thread model), IntelGen6StreamOutputTest (the device's stream output on the 3D pipeline model), IntelGen6DecodeTest, IntelGen6EncodeTest, IntelGen6EncodeSessionTest (the PAK model, against the CPU H.264 decoder; real threads), IntelGen6VideoTest (the MFX engine model, against the CPU decoders: H.264, MPEG-2, VC-1), IntelGen6DisplayTest (DisplayLegacy's
machine model). TSan: see the open gaps.
