# Intel Gen8 graphics (Broadwell, Cherryview): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell` (manifest `Driver.unit`, name `IntelGen8`, namespace
`hardware::intel_gen8`) is the wave 2 family unit for the eighth generation of Intel integrated graphics: Broadwell (BDW GT1, GT2, GT3
and the reserved IDs) and the Cherry Trail / Braswell SoCs (Cherryview, CHV). It is built for the x86-64 image only (`arch: x86_64`:
these GPUs exist only inside x86 processors). It is written from [docs/Hardware/Intel/Gen8Broadwell.md](../../Intel/Gen8Broadwell.md)
and its companions, on top of the wave 1 unit `Intel/MemoryAndSubmission` (`hardware::intel_mem`: forcewake, uncore, GGTT, PPGTT, PAT,
execlists, context images, interrupts, RC6, RPS, reset, the GT bring-up order) and the wave 1 unit `Intel/DisplayLegacy`
(`hardware::intel_display_legacy`: the IOSF sideband, later the display), which it includes and links (`needs`). **It has never
run on hardware**, and no QEMU machine has a Broadwell or Cherryview GPU: everything is checked against register and command models
written from the document.

Implementation passes 1 to 6 of at most 6, then a second series of passes after an independent review (its pass 1 is recorded at
the end of this paragraph). The checklist below is the plan, in bring-up order; ticked items are implemented in full and
covered by host tests. Pass 1 did the generated tables (A1), identification (A2, A3), the GT hardware setup of section 7 step 7 with
the global workarounds (D1), the render-context workarounds (D3), the engine table (F1), the indirect-context workaround batch (F5),
the request framing of 10.8 (F6), and the state helpers: PIPE_CONTROL rule checker (G1), L3 configuration (G2) and URB allocation
(G3). Pass 2 did the bus resources' stolen-memory rows (B1), the access patterns (C1 forcewake checked against the document's own
tables, C2 pcode 0x1a, C3 the Cherryview sideband over DisplayLegacy's, C4 the aperture exclusion), memory (E1 PPGTT per platform, E2
PAT and TLB, E3 surface alignment, offsets and MOCS) and submission (F2 execlist enable with the engine IMR, F3 context IDs,
descriptors and force-restore rules). Pass 3 did the context images (F4), the interrupts (J1 bank setup, J2 the handler order with the
fast routine and the deferred half) and power (K1 RC6, K2 and K3 RPS on both platforms). Pass 4 did the per-engine scheduler (F8), the
per-context initialisation (G4), the draw-time facts (G5), compute dispatch (G6), the blitter (I1) and VEBOX (I4). Pass 5 did hang
detection and reset with recovery (K4: `IntelGen8Recovery`, with the scheduler's `recover()`) and the PCI function helpers the
instance's bring-up (B2) will use (`IntelGen8Pci`: configuration space, BAR sizing, command register, MSI). Pass 6 did the GT as a
whole and the driver: `IntelGen8Gt` runs section 7 through `IntelMemGt` with the unit's hooks (D2), records the default images of 10.6
with the 16.1 load chained into the golden state and checks the 16.1 read-back (F7), and `IntelGen8Instance` with
`IntelGen8Registration.cpp` does the PCI bring-up (B2), the probe and the driver instance (M1) and the registration (M2; the manifest
now has its `register` line). These are tested on a GPU model (`tests/FakeIntelGen8Gpu.hpp`) that runs what the driver submits. The
review after pass 6 added the i915 device facts (L1: `IntelGen8I915`, `IntelGen8Gt::i915_facts`), the register half of the video
status registers (I5: `IntelGen8VideoStatus`) and the GVT-g guest helpers (L3: `IntelGen8Vgpu`: detection, range checks, balloons,
notifications), each with its host test. Review series, pass 1: the GVT-g bring-up policy (L3: detection in `IntelGen8Gt::initialize`, forcewake
through `IntelGen8GuestBar`, no stolen memory or RC6, the GGTT balloons, every PPGTT and context announced) and the OA unit (L2:
`IntelGen8Oa`, the metric sets generated into `IntelGen8OaMetrics.hpp`, the session in `IntelGen8Gt::open_oa/read_oa/close_oa`), and
the first half of I2 (`IntelGen8Mfx`: 13.1's common picture commands and scratch sizes, MPEG-2 decode). The unit check passes (32
sources, 0 warnings, 24 host tests under ASan/UBSan). Remaining, in dependency order: I2's AVC (with the phantom slice), VC-1, JPEG
and VP8 builders; I3; the codec half of I5; H1; G7.

## Checklist

Section numbers are those of the hardware document. An item is ticked only when the document's behaviour for it is implemented in
full and covered by a host test (exact register or command sequences, every timeout, failure paths).

### A. Identification and generated tables (1, 5, companions)

- [x] A1 `generate_tables.py`: `IntelGen8Registers.hpp` (every per-engine and GT register offset and named bit of the Registers
      companion), `IntelGen8CommandTables.hpp` (DW0 and length of every command of the Commands, MediaCommands and VideoCommands
      indexes), `IntelGen8GoldenState.hpp` (the 944-dword golden render-state batch rebuilt from the GoldenState companion, with its
      four relocation offsets).
- [x] A2 Device table (1.1, 1.2, 1.3): every Broadwell and Cherryview device ID with GT level, form factor, slices x subslices x EUs,
      the second video engine, the marketing name, the engine list, the feature row of 1.3 (PPGTT, LLC, forcewake, frequency control,
      Mesa platform id) and the state limits table (L3 banks, thread and URB-entry limits), and the `IntelMemDevice` it maps to.
- [x] A3 Topology (5.9): Broadwell slice/subslice/EU fuse decode over GEN8_FUSE2 and the three EU_DISABLE registers, Cherryview
      CHV_FUSE_GT, power-gating abilities, eDRAM capability, R_PWR_CLK_STATE encoding, the compute-thread limit per subslice (1.3,
      both the mainline and the topology policy), the per-stage thread-count field values (11.5).

### B. Bus resources (4)

- [x] B1 GMCH control and stolen memory for both platforms (4.1) through `IntelMemStolen`: tests of the Gen8 rows (GGMS, GMS
      including the Cherryview three-range code, BDSM, GEN6_STOLEN_RESERVED decoded both ways). `gen8_probe_stolen`,
      `gen8_ggtt_config`, `gen8_vga_disabled` (`IntelGen8Memory`).
- [x] B2 PCI bring-up in the instance: memory decoding and bus mastering, BAR0 (registers + GGTT half), BAR2 aperture size, the
      MSI vector from `allocate_message_line()`, the VGA-disable bit. `IntelGen8Pci` (configuration space as a register space, BAR
      sizing with decoding off, memory and bus master on and given back, MSI with the x86 message address), tested by IntelGen8PciTest;
      `IntelGen8Instance::start()` (00:02.0 only, identity from the configuration space, BARs sized before decoding is turned on, BAR 0
      split into its 8 MiB register and GGTT windows through `driver_register_space`, the DMA claimed before the first address, MSI
      with a fallback to polling, everything given back by `stop()` and by every failed start), tested by IntelGen8InstanceTest.

### C. Access patterns (6)

C1 to C4 are in `IntelGen8Access` (`gen8_start_register_access`, `IntelGen8Sideband`, `IntelGen8Aperture`) and `IntelGen8Power`
(`gen8_rps_config`), tested by IntelGen8AccessTest.

- [x] C1 Forcewake and register access for both platforms through `IntelMemForcewake` / `IntelMemUncore`, checked against the
      document's own tables (the Broadwell single domain below 0x40000 with the thread-status wait, the Cherryview range table of 6.2
      and the shadowed registers), on the unit's GT model.
- [x] C2 Pcode mailbox command 0x1a (RPe) through `IntelMemPcode` (6.4).
- [x] C3 Cherryview IOSF sideband (6.5) for the Punit and CCK: an `IIntelMemSideband` over the DisplayLegacy unit's sideband or the
      unit's own implementation of 6.5 (doorbell, busy waits, lock).
- [x] C4 Cherryview GGTT update exclusion (9.2): the aperture-exclusion policy around GGTT writes.

### D. Initialization (7)

- [x] D1 GT hardware setup (7 step 7.1 to 7.5, 16.2): eDRAM IDI hash, the Broadwell and Cherryview clock gating and global
      workarounds, the L3SQCREG1 procedure with MISCCPCTL (restored on every path); L3 LRA, GTT cache enable and the private PAT through
      the memory-and-submission unit (`apply_gtt_part`). Cherryview GTFIFOCTL bits 12/11 are set by `IntelMemUncore::start()` (7 step 2);
      D2 checks that the instance calls it.
- [x] D2 The bring-up order of section 7 through `IntelMemGt` with the unit's hooks (`IIntelMemGtHooks`): engines, workarounds,
      golden contexts; suspend and resume (15.3); every step failing with everything undone. `IntelGen8Gt` (`IntelGen8Gt.hpp/.cpp`):
      topology, GT setup, interrupt banks, status pages, the indirect-context batch, execlists (`start_engines`); the ESR check of step 9
      with an engine reset (`apply_workarounds`); default images, kernel contexts and the 16.1 read-back (`create_golden_contexts`);
      RC6 and RPS after IntelMemGt (steps 11, 12); suspend (idle, a switch to every kernel context, RPS and RC6 off, IntelMemGt's
      suspend) and resume (IntelMemGt's resume, every context marked for a forced restore, RC6 and RPS again). Tested by IntelGen8GtTest:
      the order of the steps in the register log, a default context that never completes (500 ms, then everything undone), a dead
      device, memory running out at every allocation with nothing left behind, suspend and resume with a forced restore afterwards.
- [x] D3 Render-context workarounds (16.1): the register list per platform and GT, emitted as barrier, one LRI, MI_NOOP, barrier;
      the read-back check list.

### E. Memory (9)

E1 and E2 are `IntelGen8Memory` (`IntelGen8AddressSpace`, `gen8_pat`, `gen8_pat_index`, `gen8_invalidate_tlbs`, `gen8_canonical`), E3 is
`IntelGen8Surface`; tested by IntelGen8MemoryTest.

- [x] E1 PPGTT per platform through `IntelMemPpgtt`: Broadwell 4 levels with the PML4 up front, Cherryview 3 levels with all four
      directories allocated at creation, scratch at every level, read-only PTEs, the PAT bits of 9.3, clflush of table pages.
- [x] E2 Private PAT values (9.4) and TLB invalidation (9.5) for the Gen8 engines (RTCR, M1TCR, M2TCR, BTCR, VTCR) through
      `IntelMemTlb`, tested on the unit's model.
- [x] E3 Surface layout facts (9.6): alignment table, CCS alignment, X/Y offset conditions; MOCS encodings (9.7).

### F. Submission (10)

F2 and F3 are `IntelGen8Contexts` (`gen8_enable_execlists`, `gen8_engine_imr`, `IntelGen8ContextIdPool`, `gen8_context_descriptor`,
`gen8_force_restore`), tested by IntelGen8ContextsTest.

- [x] F1 Engine table (5.1): bases, GDRST bits, interrupt bank and shift, Cherryview forcewake domain, the TLB control register, per
      device (VCS1 only on GT3).
- [x] F2 Execlist enable (10.2) per engine through `IntelMemExeclistEngine`, the exact Gen8 write order checked on the model.
- [x] F3 Context IDs (10.3): the 63-tag pool per engine (`(tag + 1) << 5`), descriptors (mode 3 Broadwell, mode 1 Cherryview,
      coherency, privileged), the force-restore rules.
- [x] F4 Context images (10.5): RCS and non-RCS layouts checked against the document's tables, the value rules (CONTEXT_CONTROL,
      RING_CTL, PDPs, INDIRECT_CTX, INDIRECT_CTX_OFFSET 0x5c0, the MI_MODE and BB_OFFSET slots of an image copied from the default).
      `IntelGen8ContextImage` over `IntelMemLogicalContext`, tested by IntelGen8ContextImageTest.
- [x] F5 Indirect-context workaround batch (10.7): arbitration off, the Broadwell L3 coherent-line flush, the SLM clear, arbitration
      on, padding; the INDIRECT_CTX value.
- [x] F6 Request framing (10.8): the Cherryview PDP reload, the invalidate and flush variants per engine class, the initial
      breadcrumb, the batch start, the final breadcrumb, the busy-wait, the two padding dwords, size accounting.
- [x] F7 Default image recording (7 step 10, 10.6): the kernel context's first request (workaround LRI, golden batch), the switch
      to a second context, the capture. Four GGTT batch pages: an empty batch, the 16.1 read-back (MI_STORE_REGISTER_MEM per register),
      the 16.1 load chained (first-level MI_BATCH_BUFFER_START) into the golden state, the golden state copied with its four relocations
      (carry into the high dword) and the extra MI_BATCH_BUFFER_END. Per engine context A runs the load (render) or the empty batch,
      context B switches it out, the engine drains, A's register state is captured; the kernel context is then built from the default
      image and its first request stores the 16.1 registers, checked with `IntelGen8ContextWorkarounds::verify`. IntelGen8GtTest checks
      the batches run, the relocated copy, the registers in the default image and in the read-back, on both platforms and GT3.
- [x] F8 The per-engine scheduler: ring space with the 64-byte gap, the lite-restore rule (never an unchanged tail), the CSB
      events through `IntelMemExeclistEngine::process_csb`, completion by sequence number, fences.

### G. Rendering and compute state (11)

- [x] G1 PIPE_CONTROL builder and rule checker (11.4 rules 1 to 11, the GPGPU rule 7), the PIPELINE_SELECT and STATE_BASE_ADDRESS
      flush sequences, the end-of-pipe sync, the 36-bit timestamp difference.
- [x] G2 L3 configuration (11.3): the eight validated rows, L3CNTLREG encode, the way size per GT, URB size, the four-step change
      sequence.
- [x] G3 URB allocation (11.3): push-constant chunks, the minimums and maximums per platform, the VS tessellation minimum, the
      granularity, proportional division, the 3DSTATE_URB_xS values.
- [x] G4 Per-context user initialisation (11.2): PIPELINE_SELECT, L3, STATE_BASE_ADDRESS, INSTPM, drawing rectangle, sample pattern
      (positions encoded 0.4), the zeroed packets, push-constant allocation; the compute variant with the empty
      3DSTATE_CC_STATE_POINTERS (16.3).
- [x] G5 Draw-time facts (11.5): scratch size encoding (11.6), the VF cache key tracker, depth/stencil/HiZ pitches, the HiZ
      operation sequence, PS invocation count / 4, the depth PMA fix condition and its change sequence (16.3), limits.
- [x] G6 Compute dispatch (11.6): MEDIA_VFE_STATE, CURBE, interface descriptor, GPGPU_WALKER, MEDIA_STATE_FLUSH, indirect dispatch.
- [ ] G7 `graphics::IGraphicsDevice` (section 4.3 of the contract) on the EuIsa shader backend.

### H. Display (12)

- [ ] H1 Display is the DisplayLegacy unit's (Haswell-style DDI on Broadwell, Valleyview-style on Cherryview): the instance hands
      the display interrupts (DE banks, VLV_IIR) to it and offers its `display()`.

### I. Other engines (13)

- [x] I1 Blitter (13.7): every XY_ command of the table with its Gen8 length, BR13, the SNA layouts, BCS_SWCTRL for Y-tiling.
- [ ] I2 MFX decode (13.1 to 13.3): the common picture commands, the scratch-buffer sizes per codec, MPEG-2, AVC (with the phantom
      slice), VC-1, JPEG and VP8 command builders. Done (`IntelGen8Mfx.hpp/.cpp`, IntelGen8MfxTest): `gen8_mfx_scratch` (13.1's table
      for all five codecs, 4 KiB rounding, the VC-1 128-macroblock direct-MV width and second field buffer), MI_FLUSH_DW with and
      without the video cache invalidate, MFX_PIPE_MODE_SELECT (long format, VLD, exactly one output), MFX_SURFACE_STATE (NV12,
      monochrome, JPEG planes, Y-tiled), MFX_PIPE_BUF_ADDR_STATE, MFX_IND_OBJ_BASE_ADDR_STATE, MFX_BSP_BUF_BASE_ADDR_STATE, MFX_QM_STATE;
      MPEG-2: MFX_MPEG2_PIC_STATE, the zig-zag to raster matrices, MFD_MPEG2_BSD_OBJECT, and `gen8_mfx_mpeg2_picture` (the whole picture
      in 13.1's order, frame and field pictures with the halved positions, every refusal before the first dword). Not done: AVC
      (MFX_QM per list, MFD_AVC_PICID_STATE, MFX_AVC_IMG_STATE, the slice commands, the phantom slice), VC-1, JPEG, VP8.
- [ ] I3 AVC encode (13.4): the PAK picture sequence and MFC_AVC_PAK_OBJECT.
- [x] I4 VEBOX (13.6): VEBOX_STATE, VEBOX_SURFACE_STATE, VEB_DI_IECP, the state tables and the statistics layout.
- [ ] I5 Video status registers (13.5) read by MI_STORE_REGISTER_MEM; `IVideoCodecDevice`. The register half is done:
      `IntelGen8VideoStatus` (every offset of the table on VCS0 and VCS1, the decode / AVC encode / VP8 encode sets stored by
      MI_STORE_REGISTER_MEM to consecutive dwords, the stored block read back, CS_GPR n of VCS0, VCS1 and VECS), tested by
      IntelGen8VideoStatusTest (dword-exact streams, every offset, truncated blocks, refusals). `IVideoCodecDevice` needs I2 and I3.

### J. Interrupts (14)

J1 and J2 are `IntelGen8Interrupts` (an `intel_display_legacy::IGtInterrupts`, so DisplayLegacy's handler calls it when the display is
there; standalone otherwise), tested by IntelGen8InterruptsTest. The unit does not use `IntelMemInterrupts` (see the gaps).

- [x] J1 Bank setup (14.3) with the Gen8 values and the per-engine IMR waiter policy (user interrupt unmasked while a waiter exists).
- [x] J2 Handler order (14.4) for Broadwell and Cherryview (VLV_IER/VLV_IIR), the fast routine and the deferred half, polling.

### K. Power, reset (15)

K1 is `IntelGen8Rc6` (residency through `IntelMemRc6`'s counters), K2 and K3 `IntelGen8Rps` (the band logic through
`IntelMemRpsGovernor`), tested by IntelGen8PowerTest.

- [x] K1 RC6 (15.1): the Broadwell manual mode with the RC6_CTX_INFO check, Cherryview with PCBR and the counter control, residency.
- [x] K2 RPS Broadwell (15.2): limits, pcode RPe, power-mode table, governor, PMINTRMSK.
- [x] K3 RPS Cherryview (15.2): CCK reference clock, conversions, Punit limits by EU count, enable, requests.
- [x] K4 Hang detection and reset with recovery (15.4): stop, handshake, GDRST twice, fault decode, guilty context handling.
      `IntelGen8Recovery` (`IntelGen8Reset.hpp/.cpp`): the hang check per engine (deadline restarted when the engine becomes busy or a
      request retires, then `IntelMemHangCheck` on ACTHD/INSTDONE), steps 1 to 8 of 15.4 (MI_MODE STOP_RING with the 1 ms busy and
      100 ms waits and the HEAD/TAIL fallback, the engine reset through `IntelMemReset` with escalation to a full reset on a timeout,
      RING_FAULT decode and clear, EIR cleared), GT setup and the GGTT rewritten after a full reset, execlists re-enabled with the
      engine IMR, and `IntelGen8Scheduler::recover()` (the guilty context's requests failed and its ring and image reset, innocent
      contexts replayed with a forced restore).

### L. User interface and extras (17)

- [x] L1 `I915DeviceFacts` for the Gen8 parts (17): topology, engines, LLC, timestamp frequency. `make_gen8_i915_facts`
      (`IntelGen8I915.hpp/.cpp`) over the memory-and-submission unit's `make_i915_facts`: the fused masks with the fuse registers'
      maximums, the engines the GT brought up in the uabi order (VCS1's logical instance counted from the present video engines), LLC
      per platform, write-through with eDRAM, the 12.5 MHz CS and OA timestamps, system memory and stolen memory (kernel-private);
      `IntelGen8Gt::i915_facts` fills it from the running GT. Tested by IntelGen8I915Test (through `i915_getparam_value`: Broadwell
      GT2, GT3 with eDRAM and VCS1, Cherryview, fused-off subslices and EUs, every refusal) and IntelGen8GtTest (the facts of a running
      GT on Broadwell GT1, GT2 and Cherryview, NotReady after stop).
- [x] L2 OA unit (17.1) and the OaMetrics companion. `generate_tables.py` writes `IntelGen8OaMetrics.hpp` (38 sets: NOA groups with
      their slice / subslice condition and priority, OA and FLEX writes, 1440 counters with their RPN equations and conditions; the
      totals checked against the companion's summary, every OA / FLEX address against 17.1). `IntelGen8Oa`: the four report formats,
      decode of every counter (A0 to A31 with the high bytes of format 5, A32 to A35, B, C), differences modulo 2^40 / 2^32, the timer
      period and OACTXCONTROL, set lookup by symbol or GUID, the writes of a set for the GT's masks in priority order, the LRI batch, the
      context-image slots of 10.5; `IntelGen8OaUnit`: step 5's buffer initialisation in its order, OACONTROL, reading (the tail stepped
      back over unwritten reports, consumed reports zeroed, the head written, overflow restarts the buffer, a lost report acknowledged
      with the wrap bits), disabling (OACONTROL 0 with the 50 ms wait, NOA enable cleared). `IntelGen8Gt::open_oa` (forcewake held, RC6
      off, the buffer aligned to its size, the render engine drained, every render context image written with a forced restore, new
      render contexts written too, the kernel context's LRI batch with the context registers and the set, the settle delay, the buffer
      started), `read_oa`, `close_oa` (stop, contexts cleared, NOA off, RC6 and forcewake back; also from `stop()`; `suspend()` refuses
      while a session is open). Tested by IntelGen8OaTest (the companion's totals and examples, masks and priorities, LRI chunks, slots,
      every bit of a report flipped, truncated reports, wraps, the MMIO sequences and every failure) and IntelGen8GtTest (a session on
      Broadwell and Cherryview with the batch, the images, a report read through the GT, the close, refusals, nothing left allocated).
- [x] L3 GVT-g guest (17.2). `IntelGen8Vgpu` (`gen8_detect_vgpu`, `gen8_vgpu_check_ranges`, `gen8_vgpu_balloons`,
      `IntelGen8VgpuNotifier`, tested by IntelGen8VgpuTest with threads and TSan) and the bring-up policy in `IntelGen8Gt`: detection
      before step 2 (rule 1's refusals fail the start with `Gen8GtFailure::Guest`); `IntelGen8GuestBar` under forcewake, the uncore and
      pcode, so no forcewake request reaches the device and the acknowledges and GT_THREAD_STATUS answer at once (rule 4); stolen memory
      not used; RC6 never enabled; the balloons reserved in the `load_firmware` hook, before the first GGTT allocation, around the GGTT's
      own fixed reservations (rule 3; bad shares fail the start); the kernel PPGTT, `create_address_space()` and every context (the
      default-image pair, kernel contexts, `create_context`) announced, and their destroy messages sent before the memory goes (rule 6).
      Rule 2 holds by construction (only 4 KiB pages are ever mapped); rule 7 (display_ready) is offered through `vgpu_notifier()` for the
      display (H1). IntelGen8GtTest: guests on Broadwell and Cherryview (no forcewake write, balloons, every object inside the shares,
      the message sequence with the roots written first, user VM and context announcements, stop), the refusals, bad shares with nothing
      left allocated, bare metal untouched.

### M. Upper interfaces and registration

- [x] M1 `IGpuProbe` (identification, VRAM = stolen, no sensor) and the `IDriverInstance` (`IntelGen8Instance`: start, stop,
      suspend, resume, the fast interrupt routine over `IntelGen8Interrupts::handle`, the deferred work, a heartbeat thread for 15.4's
      hang detection). IntelGen8InstanceTest.
- [x] M2 `IntelGen8Registration.cpp`: the PCI patterns of every ID, the factory, start/stop/suspend/resume. 28 matches (vendor
      0x8086, class 0x03) checked one by one against `gen8_device_at`, neighbours refused; the factory's refusals; `register:` line.

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| companions (Registers, Commands, MediaCommands, VideoCommands, GoldenState, OaMetrics) | `generate_tables.py`, `IntelGen8Registers.hpp`, `IntelGen8CommandTables.hpp`, `IntelGen8GoldenState.hpp`, `IntelGen8OaMetrics.hpp` (generated) | IntelGen8TablesTest, IntelGen8OaTest | complete |
| 5, 10, 11, 16 registers and values outside the companion | `IntelGen8Hw.hpp` (hand-kept, cross-checked against the generated tables) | IntelGen8TablesTest | complete for the items ticked |
| 1.1 to 1.3 identification, limits; 5.1 engine table | `IntelGen8Identity.hpp/.cpp` | IntelGen8IdentityTest | complete |
| 5.9 fuses, topology; 11.5 / 11.6 thread counts | `IntelGen8Topology.hpp/.cpp` | IntelGen8IdentityTest (decode, reads through the uncore, dead GT, well that never wakes) | complete against the register model |
| 7 step 7, 16.2 GT setup and global workarounds | `IntelGen8GtSetup.hpp/.cpp` | IntelGen8GtSetupTest | complete against the register model |
| 10.7 indirect-context batch, 10.8 request framing, 16.1 render-context workarounds | `IntelGen8Requests.hpp/.cpp` | IntelGen8RequestsTest (dword-exact streams) | complete |
| 11.4 PIPE_CONTROL; 11.3 L3 and URB; 11.2 push-constant split | `IntelGen8PipeControl.hpp/.cpp`, `IntelGen8L3Urb.hpp/.cpp` | IntelGen8RenderStateTest | complete |
| 4.1 stolen memory, GGTT size; 9.1 to 9.5 address spaces, GGTT configuration, PPGTT, PAT, TLB | `IntelGen8Memory.hpp/.cpp` | IntelGen8MemoryTest (every GMS / GGMS row, reserved block both ways, dead device, VM; PTE bits per cache level; all allocation failures) | complete against the register model and DmaArena, except the scratch PTE (R1) |
| 9.6, 9.7 surface alignment, tiling, X/Y offset, MOCS | `IntelGen8Surface.hpp/.cpp` | IntelGen8MemoryTest | complete |
| 6.2 register access start, 6.4 pcode RPe, 6.5 sideband, 9.2 aperture exclusion | `IntelGen8Access.hpp/.cpp`, `IntelGen8Power.hpp/.cpp` | IntelGen8AccessTest (threads) | complete against the register model |
| 10.2 execlist enable, 10.3 context IDs, descriptors, force restore | `IntelGen8Contexts.hpp/.cpp` | IntelGen8ContextsTest (threads) | complete against the register model |
| 10.5 logical ring context image | `IntelGen8ContextImage.hpp/.cpp` | IntelGen8ContextImageTest (every dword of both layouts typed from 10.5, fresh and default-based, moved MI_MODE / BB_OFFSET, bad parameters) | complete |
| 14.3, 14.4 interrupts | `IntelGen8Interrupts.hpp/.cpp` | IntelGen8InterruptsTest (exact setup sequences for GT2, GT3, Cherryview, standalone and under the display; both handler orders; errors, semaphores, PM; threads: fast routine against the deferred half, also under TSan) | complete against the register model |
| 15.1 RC6, 15.2 RPS | `IntelGen8Rc6.hpp/.cpp`, `IntelGen8Rps.hpp/.cpp` | IntelGen8PowerTest (pcode and sideband models; every failure) | complete against the register model |
| 10.3, 10.4, 10.9 per-engine scheduler | `IntelGen8Scheduler.hpp/.cpp` | IntelGen8SchedulerTest (ELSP order and descriptors, the tail written before ELSP, lite restore, no submission while pending, CSB-driven tag release and retirement, wrap-safe fences, full ring and request table, refusals, a well that never wakes, engine reset; threads: two submitters against a GPU thread, also under TSan) | complete against the register model |
| 11.2 per-context initialisation, 16.3 compute variant | `IntelGen8ContextSetup.hpp/.cpp` | IntelGen8DrawTest (dword-exact render and compute sequences, STATE_BASE_ADDRESS, sample pattern, push constants) | complete |
| 11.5 draw-time facts, 16.3 PMA fix | `IntelGen8Draw.hpp/.cpp` | IntelGen8DrawTest (scratch, vertex and index buffers, VF cache tracker, primitives direct / indirect / predicated, depth and stencil, HiZ ops, PS invocations, PMA tracker, bad arguments) | complete |
| 11.6 compute dispatch | `IntelGen8Compute.hpp/.cpp` | IntelGen8DrawTest (shape, VFE, CURBE, IDL, walker, indirect dispatch, flush) | complete |
| 13.7 blitter | `IntelGen8Blitter.hpp/.cpp` | IntelGen8BlitterTest (every XY_ command's header and length, BR13, pitches, immediates, BCS_SWCTRL around Y tiling) | complete |
| 13.6 VEBOX | `IntelGen8Vebox.hpp/.cpp` | IntelGen8VeboxTest (VEBOX_STATE, both surface states, VEB_DI_IECP, the frame sequence, table placement, IECP offsets, statistics layout, session history, refusals) | complete |
| 15.4 hang detection, reset, recovery | `IntelGen8Reset.hpp/.cpp`, `IntelGen8Scheduler::recover()`, `IntelGen8Interrupts::restore_engine_imr()` | IntelGen8ResetTest (fault decode; stop with and without idle, HEAD/TAIL fallback; engine reset of the guilty context in exact register order with its fences failed and the other context force-restored; full reset with GDRST written twice, GT setup rewritten, innocent context replayed; escalation; stuck GDRST, no rebuild, bad arguments, dead GT; hang detection Idle / Progressing / Hung) | complete against the register model |
| 4.1, 4.2 PCI function | `IntelGen8Pci.hpp/.cpp`, `tests/FakeIntelGen8Pci.hpp` | IntelGen8PciTest (config access widths and the W1C status half, BAR sizing of 32- and 64-bit BARs with decoding off, refusals, command bits, MSI address and data, MSI refusals) | complete |
| 7 bring-up, 10.6 default images, 15.3 suspend and resume; GGTT-backed objects and contexts | `IntelGen8Gt.hpp/.cpp`, `IntelGen8Objects.hpp/.cpp` (`Gen8GgttBuffer`, `IntelGen8Context`) | IntelGen8GtTest (bring-up order on Broadwell GT1, GT2, GT3 and Cherryview; the recorded images and the 16.1 read-back; submission on every engine; an ESR error at enable; a hung default context; a dead device; every allocation failing; suspend and resume with a forced restore; hang detection and recovery with the context rebuilt from the default image; refusals) | complete against the GPU model |
| 17 i915 device facts | `IntelGen8I915.hpp/.cpp`, `IntelGen8Gt::i915_facts` | IntelGen8I915Test, IntelGen8GtTest | complete |
| 13.5 video status registers | `IntelGen8VideoStatus.hpp/.cpp` | IntelGen8VideoStatusTest | register half complete; no codec device |
| 17.2 GVT-g guest | `IntelGen8Vgpu.hpp/.cpp`, `IntelGen8Gt` (policy) | IntelGen8VgpuTest (threads, TSan), IntelGen8GtTest | complete against the GPU model |
| 13.1, 13.3 MFX common commands, scratch sizes, MPEG-2 decode | `IntelGen8Mfx.hpp/.cpp` | IntelGen8MfxTest (dword-exact commands, every slot of the buffer commands, a frame and a field picture, refusals that write nothing, a full writer) | complete for these commands; AVC, VC-1, JPEG, VP8 not written |
| 17.1 OA, OaMetrics companion | `IntelGen8Oa.hpp/.cpp`, `IntelGen8OaMetrics.hpp` (generated), `IntelGen8Gt::open_oa/read_oa/close_oa` | IntelGen8OaTest, IntelGen8GtTest | complete against the register and GPU models |
| 4, 14, 15.3 driver instance, 1 registration | `IntelGen8Instance.hpp/.cpp`, `IntelGen8Registration.cpp` | IntelGen8InstanceTest (every PCI match, factory refusals, start and stop on Broadwell and Cherryview with the command register given back, MSI and the three polling cases, an interrupt through the MSI line, the probe, suspend and resume including a power cut and a device gone at resume, eight start failures each leaving the function as found, the heartbeat thread resetting a hung engine) | complete against the GPU model |
| GPU model for the whole-GT tests | `tests/FakeIntelGen8Gpu.hpp` (GGTT window, a synchronous command streamer per engine run from ELSP, CSB and interrupt banks, reset, pcode, sideband; its assumptions listed at its top) | IntelGen8GtTest, IntelGen8InstanceTest | |
| GT register model for the tests | `tests/FakeIntelGen8Gt.hpp` (forcewake wells that follow their request, GT FIFO, thread status) | used by every register-level test; IntelGen8AccessTest adds a pcode mailbox and an IOSF sideband model on top | |

## Never run on hardware

Nothing here has been tried on a Broadwell or Cherryview machine. No QEMU machine models these GPUs. The unit registers its driver
(`register_intel_gen8`); a kernel image reaches it through `DriverHost::bind_pci` once the unit is listed in `Units.list` (not this
unit's file). The default-image recording, the 16.1 read-back and every whole-GT path have only run on `tests/FakeIntelGen8Gpu.hpp`,
whose assumptions (synchronous execution, where the hardware saves LRI'd registers, what an inhibited restore loads) are guesses.

## Open gaps

| Gap | Cause |
|---|---|
| G7 `IGraphicsDevice` on the EuIsa backend | Not reached in the six passes: it needs the state builders of passes 1 to 4 (done) joined to the EuIsa shader backend and the contract's 4.3 interface over `IntelGen8Gt::submit`. |
| H1 the display | Not reached: the instance runs the interrupts standalone (`Gen8GtOptions::standalone_interrupts`, the DE banks masked) and offers no `display()`. Handing the master register to DisplayLegacy (`IGtInterrupts`, already implemented by `IntelGen8Interrupts`) and constructing its display object belong to the next pass. |
| I2 (AVC, VC-1, JPEG, VP8), I3 MFX encode, `IVideoCodecDevice` (I5) | Not reached yet: the common commands and MPEG-2 are written; the other codecs' builders, the PAK sequence and the codec device that uses them remain. Implementable from the document: no hardware or outside change is needed. |
| MPEG-2 next-slice position of the last slice | 13.3 gives DW4 as "next slice's row and column" without the last slice's value; the unit gives the picture end (the row after the last macroblock row of the picture or field, column 0), as 13.2 says for AVC. Field pictures count rows of the field ((height + 1) / 2 macroblock rows). |
| MPEG-2 references in the buffer state | 13.3 does not say which of the 16 reference slots MPEG-2 reads; the unit puts the forward reference in slot 0 and the backward one in slot 1, and repeats the last one given in the remaining slots so that no slot points at an unmapped address. |
| OA mux settle delay | 17.1 step 4 asks for "a delay so the mux settles" without a length (i915 builds a wait batch from the timestamp register). The unit waits `IntelGen8Gt::kOaMuxSettleUs` (1 ms) on the CPU after the kernel batch that loads the set has completed. |
| OA and the running context | 17.1 step 3 writes the values into every render context image "and into the running context". The unit drains the render engine first (so no user context is on the hardware), writes every image, forces each to restore in full on its next submission, and loads the running (kernel) context by MI_LOAD_REGISTER_IMM in the same batch as the set. |
| OA metric equations | The counters' RPN equations (OaMetrics) are carried as text with their conditions for user space (Mesa evaluates them); the kernel side programs the sets and returns raw reports, as i915 does. |
| OA across a reset or suspend | 17.1 does not say what a reset does to the OA registers; the unit does not re-program a session after a full reset, and `suspend()` refuses (Busy) while a session is open. |
| OA buffer half-full interrupt | Bit 28 of GT bank 3 is not used (as Linux): the reader polls `read_oa`. |
| GVT-g: context announcements | 17.2 gives the descriptor registers of messages 6 and 7 but not which descriptor; the unit announces the lower dword (the image's GGTT address, valid bit, addressing mode, privilege) with an upper dword of 0, because Gen8 context IDs are given per submission (10.3). |
| GVT-g: RPS | 17.2 lists stolen memory, RC6 and forcewake as what a guest leaves alone; RPS is not named, so a guest still runs 15.2 through the host's trapped registers. |
| Video status sets | 13.5 lists the registers without saying which a picture of each kind reads; the unit groups them as decode (MFD_ERROR_STATUS, CRC, MB count), AVC encode (the MFC registers) and VP8 encode (the VP8 registers). The field layouts are PRM Volume 8's and not in the document: values are given raw. CS_GPR is taken as 16 registers (n < 16); the document gives only the formula. |
| i915 topology maximums | Section 17 says the masks come from the fuses; the unit reports the fuse registers' widths as the maximums (Broadwell 3 x 3 x 8, Cherryview 1 x 2 x 8) rather than the GT level's largest configuration of 1.1, so a fuse value the GT level does not explain is still reported as read. |
| i915 video capabilities | The document gives Gen8 video engines no HEVC or SFC capability bit; the unit reports 0 for both on VCS0, VCS1 and VECS. |
| Kernel contexts' timeline | 10.8 puts the kernel context's sequence number in the engine status page; the unit gives every context, the kernel contexts included, its own timeline page (seqno at byte 0x100), so the initial breadcrumb (which `IntelGen8Scheduler::submit` always emits) applies to all of them and the status page holds only the CSB and the busy-wait word. |
| Default-context timeout | Section 7 says "a few hundred milliseconds" for the default context's first request; the unit waits 500 ms (`Gen8GtOptions::default_context_timeout_us`) for each request and for the engine to drain, then fails the bring-up (Timeout) and undoes it. |
| ESR check at the workaround hook | Gen8 has no GT or engine workarounds besides 16.2 (applied in `start_engines` with step 7) and 16.1 (in the first context); `IntelMemGt`'s `apply_workarounds` hook therefore runs step 9's failure check instead: engines whose RING_ESR was not 0 are reset through `IntelMemReset::reset_engines` and enabled again, and an error that survives fails the bring-up (Invalid). |
| Context registry | The GT keeps the contexts it created (for the reset rebuild and for resume's forced restore) in a `List` under a `kernel::Mutex`: the `Concurrent*` containers need an `ICentralProcessingUnit`, which a unit does not get from `DriverServices`. Service, the heartbeat's reset and the RC6/RPS busy transitions are serialised by a second mutex. |
| Destroying a busy context | The scheduler keeps a pointer to a context with requests or a tag; `destroy_context` drains the engine (500 ms), resets it if it does not drain, and only then frees the memory. |
| RC6 and RPS that cannot run | A Broadwell RC6 that finds its power context lost (`NotReady`) and an RPS without usable frequency limits (`NotReady`/`Invalid`) are left off and the GT runs at the hardware's default; a GT that stops answering during either fails the bring-up. |
| Firmware framebuffer's GGTT range | 7 step 3 keeps the firmware's scan-out range; finding it needs the display registers (DisplayLegacy, H1). The instance passes the range from `gt_options()` (empty unless the owner sets it), so the firmware console's GGTT entries are rewritten to scratch at start when no display object supplies the range. |
| Display temperature and VRAM in the probe | Gen8 has no memory of its own: `vram_bytes()` is the usable stolen size. The document gives the GT no temperature sensor: -1. |
| Reset: stop wait | 15.4 step 1 waits 100 ms for MODE_IDLE; `IntelMemReset`'s own stop waits 10 ms. `IntelGen8Recovery` runs step 1 itself (1 ms busy, then 100 ms) before calling it, so the shorter wait only ever sees an engine already stopped or given up on. |
| Reset: hang timeout | The document gives no hang timeout; the unit declares an engine hung after 2.5 s without progress (ACTHD/INSTDONE unchanged and no request retired). |
| Reset: order of steps 7 and 8 | The GGTT and GT setup are rewritten (step 8) before the engines are re-enabled (step 7), so that the first context restore after a full reset reads valid translations. |
| Reset: the guilty context | 15.4 allows skipping the hung request or cancelling the context's queued work; the unit cancels every request of the guilty context (their fences fail), writes the last cancelled seqno to its timeline, rebuilds the image (`IGen8ContextRebuild`) and resets its ring to the tail. Recovery refuses (NotReady, nothing touched) when a guilty context exists and no rebuild is given. |
| Reset: power and interrupts after a full reset | 15.4 does not list RC6, RPS or the GT interrupt banks among the state to restore; the unit re-enables only the per-engine IMR and leaves RC6/RPS as they were. A full reset that clears them would be found on hardware only. |
| PCI: legacy INTx | 4.2 allows INTx; INTx is not routed to units on x86-64 here, so without MSI the instance will poll (contract: every unit can poll). |
| Scratch PTE of the PPGTT | 9.3 makes the scratch page's PTE read-only; `IntelMemPpgtt` writes it writable (uncached PAT). A stray GPU write then lands in the scratch page instead of being dropped: harmless for isolation (the page is private to the address space) but not the document's form. Integration request R1. |
| Intermediate PPGTT entries for uncached mappings | 9.3's table lists "bits 3 and 4" for the intermediate entries of an uncached mapping; `IntelMemPpgtt` writes every directory entry with PAT 0 (as Linux does in practice: `gen8_pde_encode` is called with the cached level). The walker's own accesses are then cached; the leaf PTE alone decides the data's caching. |
| PPGTT tables emptied by unmap | 9.3 says an emptied table "may be freed"; `PageTableBuilder` keeps it until the address space is destroyed. |
| Execlist enable order | 10.2 lists the CSB pointer reset (step 5) before the error registers (step 6); `IntelMemExeclistEngine::start()` writes EMR/EIR/ESR first and resets the CSB pointers last. Neither step depends on the other; the test checks the document's values and the order of steps 1 to 4 and 6 to 7. |
| `IntelMemInterrupts`, `IntelMemRc6` (enable), `IntelMemRps` not used | Their Gen8 paths differ from 14.3, 15.1 and 15.2: no posting reads or master read-back, no PCU bank reset, no Cherryview VLV order, the semaphore bit not unmasked; no RC_SLEEP or counter control on Cherryview and the busy value written as the enable value on Broadwell; intervals rounded down (13000 us gives 10156 units, the document 10157), the interrupt limits always written with the minimum, a fixed PMINTRMSK, truncated Cherryview conversions, an extra pcode 0x0c read. The unit has its own `IntelGen8Interrupts`, `IntelGen8Rc6`, `IntelGen8Rps` written from the document and reuses only the RC6 residency counters and the RPS band governor. |
| Error and semaphore registers in the deferred half | 14.4 reads EIR and EXECLIST_STATUS_HI "in the handler"; the fast routine takes no forcewake, so the unit masks the engine's error (or semaphore) bit in its bank there and does the register work in the deferred half, then unmasks it. EIR is written back with its low 16 bits. |
| PCH (south display) interrupts in standalone mode | Bit 23 of the master is the PCH's; the SDE banks are not in the document, so standalone Broadwell leaves it masked. With the display, DisplayLegacy services it. |
| RPS request order and hysteresis | 15.2 lists frequency, power mode, interrupt limits and PMINTRMSK without fixing the order and gives no hysteresis for the power-mode bands; the unit writes them in that order and takes the band from `IntelMemRpsGovernor::band_of`. Disable writes RP_CONTROL 0 and masks every PM event. |
| Cherryview frequency divider while the GPLL changes | 15.2 reads bits 4:0 of the CCK clock register; the unit uses them even while a change is in progress (no bit for it in the document). |
| Cherryview RC6 counter read | 15.1 says to retry the 40-bit counter read "once"; `IntelMemRc6`'s Cherryview residency read retries up to three times (equal answer for a stable counter). |
| RC6 enable on Broadwell | 15.1's manual mode: RC6 is entered only on idle, so `enable()` leaves RC_CONTROL 0 (state Busy) until the first `gt_idle()`. |
| BB_OFFSET and MI_MODE slots in a default image | 10.5 gives their register dwords (0x58, 0xc4) in the hardware-saved part; when the default image does not hold the register address there, `IntelGen8ContextImage` searches page 1 for it, and writes nothing when it is absent (the image is then used as captured). |
| MOCS 0 on Cherryview | 9.7 gives "uncached" as 0x00 on Cherryview, while the Structures companion marks some MOCS fields "must be non-zero". `gen8_mocs` returns the document's value; a user of the uncached value on Cherryview must check the field it fills. |
| CPU latency request around Punit accesses | 6.5: Linux keeps the CPU package out of deep idle states during a Punit exchange. The DisplayLegacy `Sideband` takes an optional `ICStateGuard`; no platform object implements one yet, so the instance will pass none (the exchange is then only serialised by the doorbell lock). |
| CCS alignment | 9.6 gives "256 / block width, 128 / block height (in CCS elements)" without naming the block; `gen8_ccs_alignment` takes the caller's block. |
| Context status buffer write pointer dword (0x1e PRM, 0x1f Linux) | The document leaves it to a hardware test (section 19 item 1). The unit follows Linux (dword 0x1f) through `IntelMemExeclistEngine`, which can fall back to CONTEXT_STATUS_PTR. |
| EXECLIST_STATUS fields other than bits 15:14 and the context ID | Taken from the GVT-g model (section 19 item 2); the unit uses only bits 15:14 and the high dword. |
| GGTT across a full reset | Section 19 item 3: the unit rewrites the GGTT after a full reset (K4, `IntelGen8Recovery`), so it does not depend on it. |
| PIPE_CONTROL rule 6, "pure stall" | The document forbids depth stall with a render target flush "for a pure stall" without defining it. The checker reads it as: depth stall + render target flush with no post-sync op and no depth or DC flush. 16.3's PMA-fix closing barrier (depth stall, depth flush, RT flush) passes. |
| URB division (11.3 rule 4) | The document says "in proportion to what each stage could use up to its maximum entry count" and gives no tie-break. The unit divides the spare chunks by each stage's (maximum - minimum) chunks, rounds down, and hands the rounding remainder out in stage order. An enabled stage whose minimum is 0 (Broadwell HS) gets at least one entry (rounded to the granularity). |
| Depth, stencil and HiZ sizes | 11.5 gives the pitch rules but not the encoding of Width, Height and Depth in 3DSTATE_DEPTH_BUFFER; the unit writes each minus 1 (the Structures companion's usual form, as Linux does). Surface QPitch is written as the caller's raw field value. |
| CURBE size | 11.6 does not say how the CURBE length is built; the unit reads it as per-thread data x threads + cross-thread data, in 32-byte registers, rounded up to an even count. SLM sizes are rounded up to the next power of two of the encoding. |
| VF cache tracker | 11.5 gives the key (address, size); a slot never bound before counts as changed, so the first draw after a bind always invalidates. |
| PS invocation count | 11.5's divide by 4 is applied on Broadwell only, as the document states it; Cherryview reads the counter as it is. |
| D16 partial depth clears | 11.5 gives the 8x4 alignment for D16 HiZ clears; the unit requires every edge of the rectangle aligned (refuses the rest) rather than splitting it. |
| Indirect draw records | 11.5 names the 3DPRIM registers but not the record layouts; the unit reads the GL / Vulkan layouts (count, instances, first, base instance, and for indexed draws first index, base vertex) and writes BASE_VERTEX 0 by LRI for non-indexed draws. |
| Blitter commands without fields | 13.7's table gives the opcode and the Gen8 length of every XY_ command but the fields of only the common ones; the others are emitted through `emit_raw` with the caller's body (checked length, flag bits 21:8). BCS_SWCTRL is reset at the end of a Y-tiled batch after an MI_FLUSH_DW. |
| Scheduler policy | Gen8 has no preemption in the document: a running context is only resubmitted as a lite restore when it has new work (never with an unchanged tail). A tag is released when its context is neither in flight nor pending; the ring HEAD is moved to the tail of the last retired request. A submission whose ELSP write fails (dead device, a well that never wakes) stays queued without a tag and goes out at the next `kick()` or interrupt. |
| VEBOX state table contents | 13.6 gives the four tables' sizes and the IECP part sizes, not values to program: their contents are the caller's (the VideoCommands companion has the layouts). The statistics block count is not given for Cherryview: the unit sizes it as Broadwell's (two blocks), which is never too small. On a first frame the previous input is set to the current input (the hardware ignores it with first frame set). The surface control bits of every VEB_DI_IECP address are the caller's MOCS value. |
| Cherryview compute threads | Section 19 item 5: the unit uses 42 per subslice (mainline); the topology policy (EUs per subslice x 7) is offered as an option and not the default. |

## Integration requests

### R1: read-only scratch PTE in the Gen8 PPGTT
- File: src/Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPpgtt.cpp (IntelMemPpgtt::initialize, the `below` value of
  the scratch page)
- Change: on graphics versions 8.00 to 10.x, pass `read_only = true` to `leaf_bits(0, ...)` for the scratch page's PTE (bit 1 clear), as
  docs/Hardware/Intel/Gen8Broadwell.md 9.3 ("one scratch data page (its PTE made read-only)").
- Why: a stray GPU write to an unmapped address should be dropped, not stored in the scratch page.
- Without it: everything works; unmapped writes land in the per-address-space scratch page. IntelGen8MemoryTest checks the mapped PTEs
  only.

## How to check

```bash
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell --clean
```

compiles the unit with the x86-64 kernel flags and runs its host tests under ASan and UBSan (last run: `compile x86_64: ok (32
sources, 0 warnings)`, twenty-four tests passed). One test by name:

```bash
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell --test IntelGen8IdentityTest
```

Tests: IntelGen8TablesTest, IntelGen8IdentityTest, IntelGen8GtSetupTest, IntelGen8RequestsTest, IntelGen8RenderStateTest,
IntelGen8MemoryTest, IntelGen8AccessTest (threads: the aperture exclusion), IntelGen8ContextsTest (threads: the tag pool),
IntelGen8ContextImageTest, IntelGen8InterruptsTest (threads: the fast routine against the deferred half), IntelGen8PowerTest,
IntelGen8DrawTest, IntelGen8BlitterTest, IntelGen8SchedulerTest (threads: submitters against a GPU thread), IntelGen8VeboxTest,
IntelGen8ResetTest, IntelGen8PciTest, IntelGen8GtTest, IntelGen8InstanceTest, IntelGen8I915Test, IntelGen8VgpuTest (threads: three
announcers on one PVINFO page), IntelGen8VideoStatusTest, IntelGen8OaTest, IntelGen8MfxTest. The four
threaded tests were also built with `-fsanitize=thread` by hand (the test-command sources from `scripts/driver_units.py`) and pass
without a report; IntelGen8VgpuTest was built the same way (test, `IntelGen8Vgpu.cpp`, `tests/HostThreads.cpp`) and passes without a
report. The test lines name the memory-and-submission sources and `IntelDisplayLegacySideband.cpp` explicitly instead of
`@needs`, because the DisplayLegacy unit's display device needs shared sources (EDID, DPCD, FramebufferGpu) that no host test links. Every `@unit` test line also names `src/Hardware/Bus/Pci/PciMsi.cpp`, which `IntelGen8Pci.cpp` links against (the kernel image already has it).

