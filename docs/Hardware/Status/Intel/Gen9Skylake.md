# Intel Gen9 and Gen9.5 graphics (Skylake family): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake` (manifest `Driver.unit`, name `IntelSkl`, namespace `hardware::intel_skl`)
is the wave 2 family unit for the render, media and compute half of Skylake, Broxton/Apollo Lake, Kaby Lake, Gemini Lake, Coffee Lake
(with Whiskey Lake and Amber Lake) and Comet Lake. It is written from [docs/Hardware/Intel/Gen9Skylake.md](../../Intel/Gen9Skylake.md)
and its companions, on top of the wave 1 units MemoryAndSubmission (`hardware::intel_mem`: forcewake, GGTT, PPGTT, PAT, execlists,
context images, interrupts, RC6, RPS, reset, the uAPI), DisplaySkylakeAndLater, ExecutionUnitIsa and GuCHuC. It registers `intel-skl` (`register_intel_skl`: the 97 IDs of 1.1, display
class) and offers `probe()`, the i915 device facts, the display (`display()`, `panel()`: K1), MPEG-2 and progressive VC-1 decoding on the
video engines (`video_codec()`: the first part of K2) and the EU shader compiler (`shader_backend()`: half of J11); no rendering
interface yet (`graphics_device()`, J11), and the other codecs, encoding and the video-enhancement
engine are still open (K2). **It has never run on
hardware**; everything is checked against register models written from the document.

Pass 1 did the generated tables (A1), identification, steppings and features (A2 to A4), the gap list against the existing driver
(A5), the topology (D1 to D3, E12), the MOCS tables (E6), every workaround list of section 16 with read-back (E4, E5, the engine part of
E7), the context workaround batch (E8) and the indirect-context batch (E9). Implementation pass 2 of at most 6 added the BAR 0 split
and the configuration-space decodes (B1), the Gen9 forcewake table, shadow list and sequences (C1), steered reads of one instance (C2),
the two pcode commands and the ring frequency table (C3), the fault registers (C4), the timestamp clock (D4), the GGTT, private PAT
and page-walker writes (E1 to E3), the engine start sequence in execlist mode (E7) and the Gen9 context images (E11). Pass 3 generated
every command packet and state structure of the Commands and Structures companions with a command-stream walker (J8), and built on
them the golden render state and `MEDIA_POOL_STATE` batches (E10); it added the 4-level address space with 64 KiB pages and the caching
rules (F1, F2), the Gen9 context descriptor with the ELSP and status-buffer protocol checked on the GT model (G1), the request framing
with the Gen9 flush recipes, breadcrumb, busy-wait and WaIdleLiteRestore (G2), and the preemption, time-slice and heartbeat policy (G3).
Pass 4 added the GT interrupts with the message line, the fast routine, the thread half and polling (H1), RC6 with the LP firmware check
and residency (I1), RPS with the governor, waitboost and the ring table (I2), and engine and full GT reset with the context fix-ups (I3).
Pass 5 did the rendering and compute state of section 11: the L3 partition tables with the closest-row choice and the URB allocation
(J1), the surface layout with every tiling, the mip arrangement, QPitch, the pitch rules and the Yf/Ys swizzles and mip tails (J2,
generated `IntelSklTileTables.hpp`), the HiZ, MCS and CCS surfaces with their encodings, rectangles and clear-colour sequences (J3),
the render context setup and sample positions (J4), PIPELINE_SELECT, object-level preemption and pixel hashing (J5), the draw-time
rules: VF cache tracking, the `PIPE_CONTROL` rule emitter, the PMA fix and the GT4 query fix (J6), the GPGPU dispatch with the
interface descriptor (J7), and the 241 surface formats generated from the Formats companion (J9, `IntelSklFormats.hpp`).
Pass 6 (the last implementation pass) added the PCI side of the device (B2: configuration space, BAR sizing, command word, 39-bit
reach, the MSI adapter), the whole GT bring-up of 7.1 through `IntelMemGt` with the unit's hooks, the golden render context run on the
render engine and its image kept (E13), suspend and resume (I4), the i915 facts of 17 with the EU masks (M2), and the device instance
with its probe and registration (M1, M3), tested end to end through `DriverHost` on a board model (`tests/FakeIntelSklBoard.hpp`).
Wave 2 pass 1 (the reviewer's defects) generated the 25 blitter commands of the Blitter companion with the blit emitter (J10:
`IntelSklBlitter.hpp`, `IntelSklBlit`), and the OA unit: the 182 metric sets and 747 counters of the OaConfigs and OaCounters
companions (`IntelSklOaTables.hpp`) with the configuration batches, context values, report layout, accumulator, the counter equations
(an integer IEEE double for the float ones) and the stream of 15.7 (I5: `IntelSklOa`). Wave 2 pass 2 replaced the refusal of a GVT-g
vGPU with guest mode (I6: `IntelSklVgpu`): the PVINFO page, the capability and range rules, the GGTT ballooning, the guest's own forcewake
handshake, the range-restricted GTT window, the PPGTT notifications, the fence count and the scheduler capabilities. Wave 2 pass 3 added
the GuC and HuC of section 8 and 15.9 through the GuCHuC unit (I7: `IntelSklUc`): the file table, the GuC's GGTT memory and forcewake
adapters, the engine save/restore lists and golden images for its ADS, up to three upload attempts, the reload after suspend and after a
full GT reset, the GuC's interrupt in bank 2 bits 31:16, and the HuC status in the i915 facts; the GuC is optional (off by default) and
the manifest's architectures became those of GuCHuC (x86_64, aarch64). Wave 2 pass 4 added the display of section 12 through the
DisplaySkylakeAndLater unit (K1: `IntelSklDisplay`): identification at display version 9 (10 on Gemini Lake), the PCH from the ISA
bridge, the OpRegion and VBT, the DMC file, the scan-out in the GGTT and the aperture, FBC's stolen memory, and the shared master
register through a display link in `IntelSklInterrupts` (display groups taken only while linked, the display's routine run from the GT's
thread half and the GT bits it reads handed back, the link kept across suspend, resume and GT resets); the display unit is built for
x86_64 only, so the manifest is `arch: x86_64`. Wave 2 pass 5 (implementation pass 3) added client submission on the running GT (G5: `IntelSklClient`), the layer that J11
and K2 both run their batches through; J11 and K2 themselves are still open. Wave 2 pass 6 (implementation pass 4) started K2 with the
video device and its first codec: `IntelSklVideoDevice` (`video_codec()`) and `IntelSklMpeg2Decoder` on client contexts of VCS0 and VCS1.
Implementation pass 5 added VC-1 decode (`IntelSklVc1Decoder`) for progressive Simple, Main and Advanced profile sequences.
Implementation pass 6 added the shader half of J11: `shader_backend()` is the ExecutionUnitIsa unit's EU compiler for the device
(`IntelSklShaders`); `graphics_device()` is still open.

## Checklist

Section numbers are those of the hardware document. An item is ticked only when the document's behaviour for it is implemented in full
and covered by a host test (exact register sequences, every timeout, all-ones devices, failure paths). Items are in bring-up order.

### A. Identification and tables (1, 2, companions)

- [x] A1 `generate_tables.py`: `IntelSklDeviceTable.hpp` (the 97 IDs of 1.1 with platform, GT size, label and name, sorted),
      `IntelSklRegisters.hpp` (Part A of the Registers companion with Gen9 evidence: 229 registers, 204 fields, the steered list;
      Part B: the 55 genxml registers with every field).
- [x] A2 Device identification (1.1): ID to platform (as `intel_mem::Platform`), GT size, big core or LP, the resolutions of the
      reference trees' differences (GT1.5 for 0x1913/0x1915/0x1917, GT4 0x192A, Whiskey/Amber/Comet Lake mapping).
- [x] A3 Stepping from the PCI revision (1.2) with the "next higher listed" and "newer than every listed" rules.
- [x] A4 Feature summary (1.3): engines per GT, LLC, coherent GGTT, CS timestamp reference, ASTC HDR, 39-bit DMA, the second VEBox.
- [x] A5 Gap list against the existing driver (section "Gap list against the existing driver" below).

### B. Bus resources (4)

- [x] B1 BAR 0 split at 8 MiB (registers / GGTT entries), configuration word 0x50 (GGTT size, stolen size codes), 0x5C stolen base:
      through `IntelMemStolen`; a Gen9 test of the decodes of section 4.
- [x] B2 PCI command register (memory decoding, bus mastering), 39-bit DMA, MSI vector (4 steps 1 and 5) in the device instance.
      (`IntelSklPci`: configuration space as a register space, BAR sizing, command word with read-back and restore, `IntelSklMsi`.)

### C. Access patterns (5, 6)

- [x] C1 Forcewake (6.1) through `IntelMemForcewake`/`IntelMemUncore` (Gen9 range and shadow tables): a test of the Gen9 rows of the
      range table and of the shadowed registers against the document's table.
- [x] C2 Steering (6.3): MCR selector to the first enabled slice/subslice (part of E5), steered reads of one instance under a lock.
- [x] C3 Pcode (6.4) commands 0x08 and 0x1A through `IntelMemPcode`.
- [x] C4 Fault registers (5.2): decode of RING_FAULT and FAULT_TLB_DATA0/1, the read-modify-write clear with the posting read.

### D. Topology (3)

- [x] D1 Fuse decode (3.2): slice mask, subslice mask, EUs per subslice, totals, the 7-EU subslices per slice, the four capabilities,
      pooled EU and the minimum pool size.
- [x] D2 Static limits per GT (3.3): threads, L3 banks, URB entry limits, the compute thread count for `MEDIA_VFE_STATE`.
- [x] D3 Engine list from the GT size and the FUSE2 VDBox/VEBox pair field (1.3).
- [x] D4 Timestamp clock (15.5) through `IntelMemClock`: a test of the Gen9 values (12 MHz, 19.2 MHz, divide logic).

### E. Initialization (7, 9, 16)

- [x] E1 GGTT (9.1) through `IntelMemGgtt`: scratch, big-core flush, LP without flush, the GuC top, the firmware framebuffer kept.
- [x] E2 Private PAT (9.3) through `IntelMemPat`: a test of the big-core and LP values.
- [x] E3 GTT walker workarounds (9.2, 0x4080, 0x4024, 0x4DD4) through `IntelMemQuirks`: a test of the Gen9 values.
- [x] E4 Clock gating writes (16.5) with read-back verification.
- [x] E5 GT workarounds (16.1) with read-back verification, MCR selector included.
- [x] E6 MOCS control tables of every engine and the L3 table (9.4), big core and LP.
- [x] E7 Engine start in execlist mode (7.2) through `IntelMemExeclist`, the ESR check, then the engine workarounds (16.3) and the
      whitelist (16.4, with the Coffee Lake flags and the NOPID fill) with read-back; refused for an engine the GT size lacks.
- [x] E8 Context workaround list (16.2) as one `MI_LOAD_REGISTER_IMM` between flushes, IZ hashing from the topology.
- [x] E9 Indirect-context batch (10.4), pooled EU variant included.
- [x] E10 Golden render state batch (7.4) and the `MEDIA_POOL_STATE` batch.
- [x] E11 Context images (7.3) through `IntelMemContext`: Gen9 slot values (context control, `INDIRECT_CTX`, offset 0x26,
      `R_PWR_CLK_STATE`), 22 and 2 pages.
- [x] E12 `R_PWR_CLK_STATE` value from the capabilities (15.4).
- [x] E13 The GT bring-up of 7.1 through `IntelMemGt` with this unit's `IIntelMemGtHooks`; failing cleanly at every step.
      (`IntelSklGt`; IntelSklInstanceTest: the order of 7.1, the golden run, the GGTT with the firmware framebuffer, failure at the
      forcewake, the golden batch, an engine's ESR, memory at every one of the 52 allocations, a dead or foreign function.)

### F. Memory (9)

- [x] F1 PPGTT 4-level with scratch at every level and 64 KiB pages (9.2) through `IntelMemPpgtt`.
- [x] F2 Caching rules (9.5): LP CPU-cache flushes, MOCS index choice for user objects.

### G. Submission (10)

- [x] G1 Context descriptor (10.1), ELSP and status events (10.2, 10.3) through `IntelMemExeclist`; Gen9 interpretation test.
- [x] G2 Request framing (10.5) with the Gen9 flush recipes (null `PIPE_CONTROL` first, Kaby Lake before C0 extras, `MI_FLUSH_DW` with
      bit 7 on video), the breadcrumb and the WaIdleLiteRestore tail.
- [x] G3 Preemption and time slicing (10.6): 1 ms slice, 640 ms preempt timeout, heartbeat.
- [x] G4 Blitter command parser (10.7) through `IntelMemCommandParser` (`IntelSklCommandParser`: the blitter only, the shared Gen9
      blitter tables, MI_UPDATE_GTT refused as 10.7 says; IntelSklCommandParserTest). Nothing submits user batches yet (J11).
- [x] G5 Client submission on the running GT (7.3, 7.4, 10.1, 10.2, 10.5, 10.6, 14 step 6, 15.6): `IntelSklClientBuffer` (zeroed pages
      below 39 bits, bound in the GGTT and mapped at the same address in the kernel address space, so one address serves ring
      commands and PPGTT batches) and `IntelSklClientContext` (an image of its own, 22 pages from the golden image on the render
      engine with the context workaround list in its first request, 2 pages fresh elsewhere, a 16 KiB ring; software IDs from 64, the
      kernel contexts having 1 to 5). `submit()` writes the 10.5 request (steps 3 to 7) around a PPGTT batch, waits until the engine
      has nothing in flight or pending (10.6: never preempts), wraps the ring with MI_NOOPs, holds forcewake for the ELSP write (10.2
      step 2); `wait()` compares the breadcrumb at byte 0x100 of the per-process status page and processes the status buffer itself
      without interrupts (never while a life-cycle operation has the lanes closed). Per-engine lanes in `IntelSklGt` (a lock and a
      reset generation on a line of their own) are closed by suspend, reset and stop; a request on an engine that is reset is lost
      (`Invalid`, also after later completions) and the next submission rewinds the ring (HEAD = TAIL, forced restore). Buffers of
      an earlier run (`epoch()`) free only their memory. IntelSklClientTest on the board model with the ring model of
      `tests/FakeIntelSklRing.hpp`: the GGTT and PPGTT mapping, the video request with bit 7, the batch's own store landing, the
      descriptor, 800 requests wrapping the ring, the render prologue only once and the PIPE_CONTROL breadcrumb, restore inhibit set
      on a fresh image and clear on a golden one, a hung request timing out and blocking a second context, the GT reset losing it
      and the rewind with the forced restore, suspend/resume, a missing engine, a stop under a stuck request, allocation failure at
      every index, three threads on one engine with the message interrupt.

### H. Interrupts (14)

- [x] H1 Interrupt setup and handler (14) through `IntelMemInterrupts`; MSI with `allocate_message_line()`, polling without it.
      (The MSI capability is programmed through `IIntelSklMessageTarget`; its `PciMsi` adapter comes with the device instance, M3.)

### I. Power, reset, counters, virtualization, firmware (8, 15)

- [x] I1 RC6 (15.2) with the LP firmware checks; render/media power gating off on Skylake GT3/GT4.
- [x] I2 RPS (15.3): limits, enable, power modes, governor, waitboost; ring frequency table on big core.
- [x] I3 Engine reset and full GT reset (15.6), context fix-up, hang detection. (Detection is the heartbeat and preemption-timeout
      policy of G3 and the error interrupt's instruction-error bit of H1; choosing engine or GT reset on a verdict is the device
      instance's, M3, and bringing the GT up again after a full reset is E13's.)
- [x] I4 Suspend and resume (7.5). (`IntelSklGt::suspend/resume`, and the full reset's re-initialisation: `reset_gt`.)
- [x] I5 OA unit (15.7) with the OaConfigs and OaCounters companions (generated: `IntelSklOaTables.hpp`; `IntelSklOa`, IntelSklOaTest).
      (The stream's RC6, context-image and render-batch steps go through `IIntelSklOaHost`; no perf uAPI calls it yet, Open gaps.)
- [x] I6 GVT-g guest mode (15.8): the PVINFO page (`read_vgpu_info`), rule 2 (full PPGTT and status-buffer emulation required, 64 KiB
      pages only with bit 4), rule 3 (the ranges checked against the aperture and the GGTT, the four balloon spans reserved in the GGTT
      before the first object, and the GTT window passing only the vGPU's entries), rule 4 (NUM_FENCES_AVAIL from the page), rule 5 (no
      forcewake request reaches the host: `IntelSklVgpuWells` answers the handshake; no RC6; no preemption or semaphores in the scheduler
      capabilities, `IntelSklGt::policy()` for the layers above), and the notifications (code 4 with the PML4 in PDP0 when the kernel
      address space is made, code 5 when it goes; codes 2, 3, 6, 7 and the display-ready word in `IntelSklVgpuChannel`).
      (IntelSklVgpuTest, IntelSklInstanceTest `test_gvt_guest`, the guest's allocation failures, IntelSklAddressSpaceTest.)
- [x] I7 GuC and HuC on Gen9 (8, 15.9): WOPCM partition, shim and PM values, three upload attempts, through the GuCHuC unit.
      (`IntelSklUc`: `UcPlatform` of the identity (graphics and media 9.0, the 1.2 stepping), the files of 8 (Coffee Lake the kbl files,
      Comet Lake its own from revision 5), `IUcGucOwner`, `IntelSklUcGgtt` (DMA memory below 2^39 bound at or above the WOPCM and below
      0xFEE00000) and `IntelSklUcForcewake`; the GuCHuC unit writes the shim (0x8607), GT_PM_CONFIG (0x13816C, LP 0x138140), MISCCPCTL
      bit 4, ARAT 0x1FF and the WOPCM partition (24 KiB LP reserve, HuC agent bit, locked registers kept); this unit makes up to three
      upload attempts (GuCHuC's own load does not retry) with the GuC reset again before each, on start, resume and after a GT reset.
      The engine lists: 16.3's engine workarounds (masked flag, steering of slice 0 / subslice 0 on steered registers) and the 12
      FORCE_TO_NONPRIV slots; golden images per class from the GT (render: the golden image of 7.1 step 10 after a zero status page).
      `IntelSklInterrupts::set_guc_events` takes bank 2 from the shared code while the GuC runs (RPS events in bits 15:0, GUC2HOST in
      31:16); `IntelSklGt` loads it after bring-up when `options.uc.load` is set, runs the GuC's reset requests and log reads in a
      worker under a life-cycle mutex, and reports I915_PARAM_HUC_STATUS from the GuC unit (-EOPNOTSUPP when not wanted).
      IntelSklUcTest against the GuCHuC unit's Gen9 GuC model; IntelSklInterruptsTest `test_guc_bank`; IntelSklInstanceTest
      `test_guc_without_files`; IntelSklI915Test.)

### J. Rendering and compute state (11)

- [x] J1 L3 configurations and URB size (11.1); the URB allocation algorithm.
- [x] J2 Surface layout (11.2): alignments, mip arrangement, QPitch, pitch rules, Yf/Ys offsets and mip tails.
- [x] J3 Auxiliary surfaces (11.3): MCS and CCS encodings, fast-clear and resolve rectangles, clear-colour rules.
- [x] J4 Render context setup (11.4), sample positions.
- [x] J5 Pipeline select, preemption granularity, pixel hashing (11.5).
- [x] J6 Draw-time rules (11.6): VF cache tracking, `PIPE_CONTROL` rules, PMA fix, GT4 query fix. (The push-constant commit is
      `emit_binding_table_pointers`, which the state emitter of J11 issues after each `3DSTATE_CONSTANT_xS`; GPU-generated indirect
      draws call `emit_vf_invalidate` before them.)
- [x] J7 Compute (11.7).
- [x] J8 Command and structure packets (Commands, Structures companions; generated), with the command-stream walker.
- [x] J9 Surface formats (Formats companion; generated).
- [x] J10 Blitter commands (Blitter companion; generated `IntelSklBlitter.hpp`, the walker finds them; `IntelSklBlit` emits fills,
      copies, fast copies and the immediate forms; IntelSklBlitTest).
- [ ] J11 `graphics_device()` backend and the shader backend through ExecutionUnitIsa.
      Done (implementation pass 6): the shader backend. `shader_backend()` of the instance, while the GT runs, is the EuIsa unit's
      `IntelEuShaderBackend` (manifest `needs: .../Intel/EuIsa`) for the traits `eu_device_traits()` (`IntelSklShaders`) makes from the
      identity: Gen9 for all six platforms; Broxton and Gemini Lake named, so the EU unit applies 11.6 (no 32x32 multiply in one
      instruction, the 64-bit operand restrictions); the big-core parts the Gen9 defaults (the EU unit has no platform of their own); the
      stepping of 1.2 in the EU unit's encoding (`eu_stepping`, ascending with this unit's order; None and Future are production parts).
      This unit encodes no instruction. IntelSklShaderTest: every stepping, the traits of every device ID of 1.1, the instance on SKL, KBL
      and APL boards (nothing before start or after stop; vertex, textured fragment and integer-multiply programs give exactly the EU
      unit's kernels with the same traits, generation word Gen9, SIMD8; APL's multiply kernel longer than the big core's; the refusals:
      no program, a parse error with its line, a compute stage, a program of the other stage), and through `DriverHost`.
      Remaining: `graphics_device()` (an `IntelSklGraphicsDevice` on `graphics::IGraphicsDevice`: buffers and images in the PPGTT of a
      client context, pipelines from J4 to J6 and J9 with the kernels above, command buffers as render batches on RCS0 through
      `IntelSklClientContext`, the blitter of J10 for copies, compute through J7), with a render model in the tests to verify it.

### K. Display (12), video (13)

- [x] K1 Display through the DisplaySkylakeAndLater unit (`display()`), the GT side of 12. (`IntelSklDisplay`, the host of the display
      unit's `IntelDisplaySklDisplayDevice`: OpRegion at ASLS with the headless check before the engine is touched, `identify()` with the
      platform's version (9, or 10 on Gemini Lake) required, `detect_pch()` from the ISA bridges, the VBT from the OpRegion's raw VBT or
      mailbox 4 validated, the DMC file of `dmc_file()`; a vGPU gets no display (15.8: the host's). The scan-out: DMA memory below
      2^39, cleaned once, bound in the mappable GGTT at a 256 KiB alignment, the CPU drawing through the aperture (write-combined
      where the mapper can); linear XRGB8888, so no CCS resolve is ever needed (12); its entries go back to scratch before the memory is
      freed. FBC gets stolen memory after its first 4 KiB and below the reserved area (`IntelSklGt::stolen_allocatable_range`). The master
      register is shared (12, 14): `IntelSklInterrupts::set_display()` links the display; its fast routine then also takes display group
      bits (16-18, 20, 22, 23), the thread half services the GT banks (step 3), runs the display's routine with the master still off
      (step 4; it enables the master itself, step 5, or this class does when no routine ran), then the display's thread half (also on a
      `request_display_service()` alone); GT bits that routine reads come back through `defer()`. The link is kept across uninstall and
      install, so suspend, resume and a GT reset (12: "does not disturb the display") leave it; `set_display(nullptr)` waits for a call in
      progress. The instance starts the display after the GT, suspends it before and resumes it after; a display that does not come up
      leaves the GT running ("no display" in `status()`, `display_step()` and the stopped `display_unit()` say why). FBC_LLC_READ_CTRL is
      in the 16.5 list already (E4). IntelSklDisplayTest on `tests/FakeIntelSklDisplayBoard.hpp`; IntelSklInterruptsTest
      `test_display_link`, also run under TSan.)
- [ ] K2 Video and enhancement engines (13, Media companion): engine bring-up, flushes, `video_codec()`.
      Done (implementation pass 4): the device and MPEG-2 decode. `IntelSklVideoDevice` (`IntelSklVideo`, offered by the instance's
      `video_codec()` while the GT runs; shut down before the GT stops, refusing pictures while suspended): the engine bring-up is E7's,
      the flushes G2's (bit 7 on video); here one client context per session on VCS0 or VCS1 (13: the second VDBox of GT3/GT4, the one
      with fewer sessions takes a new one), a job framed as Media 2 says (MI_FLUSH_DW with the video bit first and last), the decode
      status registers of Media 5 (MFX_ERROR_FLAG, MFX_FRAME_CRC, MFX_MB_COUNT, 0xA000 higher on VCS1) stored by MI_STORE_REGISTER_MEM
      and read back, a picture that times out left alone until the GT's recovery ends it (later pictures refused without touching its
      memory), a lost one greyed. `IntelSklMpeg2Decoder` (`IntelSklMpeg2`): the CPU decoder's offload interface, the 2.2 sequence through
      the existing `VideoCodec/Intel/IntelMfxCommands` builders, Y-tiled NV12 surfaces per picture of the pool, field pictures, the MOCS
      index of the page table (9.4), MFX_ERROR_FLAG counted. info() announced MPEG-2 decode only (pass 4). IntelSklVideoTest on the board model
      with the video streamer of `tests/FakeIntelSklMedia.hpp` and a media model (command order, addresses, picture state, matrices, every
      slice's bytes and place, the references, against a separate CPU decoder; nine streams, frame and field pictures, SKL, KBL, CFL and
      APL), two VDBoxes on SKL GT3, the error flag, a hang and the GT reset, suspend and resume, stop under a live session, allocation
      failure at each of the first 20 device allocations, and damaged streams (a bit flipped in every picture unit and the last one cut
      in half, 12 runs on a frame and an interlaced stream, against the CPU decoder given the same bytes; added by the reviewer).
      Done (implementation pass 5): VC-1 decode, progressive pictures. `IntelSklVc1Decoder` (`IntelSklVc1`): the CPU decoder's offload
      interface; the 2.2 sequence (MFD_VC1_LONG_PIC_STATE from the headers, MFX_VC1_PRED_PIPE_STATE with the forward reference's
      intensity compensation, MFX_VC1_DIRECTMODE_STATE: each P picture's direct motion vectors in its surface's buffer, read by a B picture
      whose backward anchor was a P picture) through the existing builders; the post-deblocking output when the sequence has the loop
      filter on; the bit planes packed a nibble per macroblock (`vc1_pack_bitplanes`); the frame and slice units one behind the other with
      each object starting at its first macroblock, for Advanced profile in the stored bytes past the emulation prevention bytes
      (`vc1_stored_bit_offset`, with the case where the start falls inside a prevention pattern); skipped pictures as a copy of the newer
      anchor's surface, no batch. Interlaced sequences, range reduction and anything beyond 255 x 256 macroblocks stay on the CPU, whole
      sequences at a time. info() announces MPEG-2 and VC-1 decode. IntelSklVc1Test: the helpers, 36 streams (26 progressive ones on the
      engine across SKL, KBL, CFL and APL, with slices from `tests/data/IntelSkl/make_vc1_slices.py`, bit planes, intensity compensation,
      direct motion vectors, the loop filter, skipped pictures, range mapping applied by the CPU decoder; 10 interlaced or range-reduced
      ones left to the CPU) against a media model and a separate CPU decoder, VCS1, the error flag, a hang and the GT reset, suspend and
      resume, stop under a live session, allocation failure at each of the first 24 allocations, bit-flipped and truncated streams.
      Remaining: interlaced VC-1 (field and frame interlace pictures: the field forms of MFD_VC1_LONG_PIC_STATE, the reference field
      polarity and distances, MFD_VC1_BSD_OBJECT per field); H.264, JPEG and VP8 decode on MFX; HEVC and VP9 decode on HCP (VCS0 only, 13); the encoders (VME/VDEnc with
      HuC, Media 3 and 4); the VEBOX engine (Media 6) and SFC (Media 7).

### M. Upper interface and registration (17)

- [x] M1 `IGpuProbe` (`probe()`). Temperature -1: 15.1 says the GT has no thermal sensor interface.
- [x] M2 The i915 device facts of section 17 for `IntelMemI915Info` (`IntelSklI915`, IntelSklI915Test).
- [x] M3 `IntelSklRegistration.cpp`: the PCI match from the device table, the instance, start/stop/suspend/resume.

## Gap list against the existing driver

The tree had a Gen9.5 path before the units (`Intel/IntelGen9Setup`, `IntelExeclist`, `IntelLrc`, `IntelGtt`, `IntelForcewake`,
`IntelRenderBatch`, `IntelRenderCommands`, `IntelVcsDriver`, `IntelGpu`; `Graphics/Graphics3D/IntelGen9`). The unit leaves those files as
they are and includes nothing of them yet; what each lacks against the document:

| Existing file | What it has | Gaps against Gen9Skylake.md |
|---|---|---|
| `IntelGen9Setup` | Kaby Lake and Coffee Lake MOCS, GT and context workarounds written by MMIO | No Skylake, Broxton, Gemini Lake or Comet Lake; no stepping table (only "before C0"); no MCR selector; no engine workarounds (16.3) or whitelist (16.4) or clock gating (16.5); context workarounds written by MMIO instead of into the golden context; no read-back verification; no IZ hashing; no LP MOCS values. Replaced in this unit by `IntelSklWorkarounds` and `IntelSklMocs`. |
| `IntelForcewake` | The three Gen9 wells, a bounded read loop | No fallback acknowledge, no reference counting with the delayed release, no range table: `IntelMemForcewake`/`IntelMemUncore` cover it. |
| `IntelGtt`, `IntelExeclist`, `IntelLrc` | 48-bit PPGTT, ELSP, a register state page | Covered by the MemoryAndSubmission unit (scratch at every level, CSB processing, lite restore rules); the Gen9 slot values (7.3) and the indirect-context batch (10.4) are this unit's. |
| `IntelGpu`, `IntelGpuGenerations` | Identification by ID range, one context | Device IDs by range, not the table of 1.1; no Skylake, Broxton or Gemini Lake; no GT size. Replaced by `IntelSklPlatform`. |
| `IntelRenderBatch`, `IntelRenderCommands`, `Graphics3D/IntelGen9` | Hand-written state and a built-in EU program | Opcodes and field positions typed by hand for the packets that code uses; the unit generates every packet of the Commands and Structures companions instead (J8) and builds its own batches on them (golden state, E10). The state emission itself is to be compared with J1 to J7 and J9 to J11 when those items are taken. |

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| companion tables (1.1, Registers) | `generate_tables.py`, `IntelSklDeviceTable.hpp`, `IntelSklRegisters.hpp` | IntelSklPlatformTest (table checks) | generated |
| 1.1 to 1.3 identification, steppings, features | `IntelSklPlatform.hpp/.cpp` | IntelSklPlatformTest | complete |
| 3.2, 3.3, 1.3 engines, 15.4 `R_PWR_CLK_STATE` | `IntelSklTopology.hpp/.cpp` | IntelSklTopologyTest | complete against the register model |
| 9.4 MOCS | `IntelSklMocs.hpp/.cpp` | IntelSklWorkaroundsTest | complete against the register model |
| 16.1, 16.3, 16.4, 16.5 workarounds | `IntelSklWorkarounds.hpp/.cpp` | IntelSklWorkaroundsTest | complete against the register model |
| 16.2 context workarounds, 10.4 indirect-context batch | `IntelSklContextBatches.hpp/.cpp` | IntelSklContextBatchesTest | complete (golden values worked out from the document) |
| 4 BAR 0 split, GMCH word, stolen; 9.1 GGTT; 9.2 walker writes; 9.3 PAT | `IntelSklMemory.hpp/.cpp` (on `IntelMemStolen`, `IntelMemGgtt`, `IntelMemTlb`, `IntelMemPat`, `IntelMemQuirks`) | IntelSklMemoryTest | complete against the register model |
| 5.2 fault registers, 6.3 steering | `IntelSklDiagnostics.hpp/.cpp` (on `IntelMemMcr`) | IntelSklGtAccessTest (threads; also run under TSan) | complete against the register model |
| 6.1 forcewake table, shadow list, sequences | `IntelMemForcewake`, `IntelMemUncore` (Gen9 rows), no unit code needed | IntelSklGtAccessTest (the document's table typed in the test) | complete against the register model |
| 6.4 pcode commands, 15.3 ring frequency table and units, 15.5 timestamp clock | `IntelSklFrequency.hpp/.cpp` (on `IntelMemPcode`, `IntelMemClock`) | IntelSklGtAccessTest | complete against the register model |
| 7.2 engine start, 7.3 context images | `IntelSklEngines.hpp/.cpp` (on `IntelMemExeclistEngine`, `IntelMemLogicalContext`) | IntelSklEnginesTest | complete against the register model |
| Commands, Structures companions (J8) | `generate_tables.py`, `IntelSklPackets.hpp` (228 commands and `MEDIA_POOL_STATE`), `IntelSklStructures.hpp` (46 structures, 12 enumerations), `IntelSklPacket.hpp/.cpp` (field access, `begin_packet`, the command walker) | IntelSklPacketTest (tables, fields, walker with every truncated prefix and every bit flip) | generated; complete |
| 7.4 golden render state, `MEDIA_POOL_STATE` batch | `IntelSklGoldenState.hpp/.cpp` | IntelSklPacketTest (every command of 7.4 in order, the values the section gives, the pool batch, every too-small buffer) | complete except `3DSTATE_DX9_CONSTANT_BUFFER_POOL_ALLOC` (Open gaps) |
| 9.2 address space, 9.3 to 9.5 caching rules | `IntelSklAddressSpace.hpp/.cpp` (on `IntelMemPpgtt`) | IntelSklAddressSpaceTest (entry bits, 64 KiB hint, scratch, refused sizes, allocation failure at every index) | complete against the PPGTT in DMA memory; 2 MiB / 1 GiB refused (Open gaps) |
| 10.1 to 10.3 descriptor, ELSP, status buffer | `IntelSklSubmission.hpp/.cpp` (on `IntelMemExeclistEngine`) | IntelSklSubmissionTest (GT model; the test writes the status buffer as the hardware) | complete against the register model |
| 10.5 request framing | `IntelSklRequest.hpp/.cpp` (on `IntelMemCommands`) | IntelSklRequestTest (hand-encoded dwords for every engine, Kaby Lake B0, marker, prologue, busy-wait, refusals, every too-small writer) | complete |
| 10.7 blitter command parser | `IntelSklCommandParser.hpp/.cpp` (on `IntelMemCommandParser`) | IntelSklCommandParserTest (the list of 10.7 on six platforms, a 2D blit, the register list with the 32 GPR halves, MI_UPDATE_GTT, jumps inside/outside and the shadow rewrite, the GGTT jump form, no end, every truncated prefix, every bit flip, a too-small shadow, an unknown client, four threads; also run under TSan) | complete |
| 10.6 preemption, time slice, heartbeat | `IntelSklScheduling.hpp/.cpp` (with `IntelMemTimeslicer`) | IntelSklSchedulingTest | complete (policy; acting on it is the device instance's, M3) |
| 14 interrupts | `IntelSklInterrupts.hpp/.cpp` (on `IntelMemInterrupts`; `IIntelSklMessageTarget`, `IIntelSklInterruptListener`) | IntelSklInterruptsTest (setup writes for GT3 and GT2, message line, handler, EIR, waiters, PM bank, five polling cases, dead device, two raising threads; also run under TSan) | complete against the register model |
| 15.2 RC6, 5.2 residency | `IntelSklRc6.hpp/.cpp` | IntelSklPowerTest (exact writes for six big-core parts, park/unpark/disable, every LP check condition, residency units and wrap) | complete against the register model |
| 15.3 RPS | `IntelSklRps.hpp/.cpp` (with `IntelMemRpsGovernor`) | IntelSklPowerTest (limits big core and LP, pcode refinement and failure, power-mode values at 12 and 19.2 MHz, enable writes, governor trace, waitboost, park, soft limits, ring table) | complete against the register model |
| 15.6 reset, step 6 context fix-up | `IntelSklReset.hpp/.cpp` (on `IntelMemReset`, `IntelMemLogicalContext`) | IntelSklResetTest (writes of every engine's reset, stop timeout, not ready, catastrophic error, ready already, GDRST stuck, full reset with the skipped attempt, restart, replay and guilty fix-ups on Gen9 images) | complete against the register model |
| 11.1 L3 configurations, URB, push constants | `IntelSklL3Urb.hpp/.cpp` | IntelSklL3UrbTest (both tables, the closest-row choice, the L3CNTLREG write with and without the idle flush, URB sizes for GT2, GT3, GT4 and Broxton 2x6, two allocations worked by hand, every refusal, the push-constant packets) | complete |
| Formats companion (J9) | `generate_tables.py`, `IntelSklFormats.hpp` (241 formats), `IntelSklFormat.hpp/.cpp` (lookup, capabilities with the LP ASTC rule, classes) | IntelSklSurfaceTest | generated; complete |
| 11.2 surface layout | `generate_tables.py`, `IntelSklTileTables.hpp` (Ys/Yf swizzles, mip-tail offsets), `IntelSklSurface.hpp/.cpp` | IntelSklSurfaceTest (tile shapes from the swizzles, alignments, 2D mips, arrays, cube, 3D, 1D, compressed, the pitch rules, multisampling, stencil, limits, Yf/Ys tails and offsets) | complete except W-tile and interleaved-sample addressing (Open gaps) |
| 11.3 auxiliary surfaces, ASTC void-extent fix | `IntelSklAux.hpp/.cpp` | IntelSklSurfaceTest (HiZ, MCS, CCS sizes, MCS encode/decode with bit flips, rectangles, clear-colour and depth-clear sequences, HiZ ops, the ASTC fix) | complete |
| 11.4 to 11.7 render and compute state | `IntelSklRenderState.hpp/.cpp`, `IntelSklPacketBuilder.hpp` (shared with the golden state) | IntelSklRenderStateTest (the context setup in order with every value, Gemini Lake and Vulkan variants, sample pattern dwords by hand, the three PIPELINE_SELECT sequences, preemption and hashing trackers, VF cache tracker, every `PIPE_CONTROL` rule, the PMA fix, interface descriptor and dispatch, every too-small writer) | complete |
| Blitter companion (J10), 10.7 blit rules | `generate_tables.py`, `IntelSklBlitter.hpp` (25 commands), `IntelSklBlit.hpp/.cpp` (`XY_COLOR_BLT`, `XY_SRC_COPY_BLT` with `BCS_SWCTRL` around Y tiling, `XY_FAST_COPY_BLT` with its flush rules, chunking, overlap order, immediate forms, resolve), `find_command` searches the 2D table | IntelSklBlitTest (opcodes and fields of all 25, hand-encoded fills and copies, negative pitches, Y-tiling sequences, chunk order, every refusal, every too-small writer, walker with every truncated prefix and bit flip) | generated; complete (Open gaps) |
| 15.7 OA unit, OaConfigs and OaCounters companions (I5) | `generate_tables.py`, `IntelSklOaTables.hpp` (182 metric sets, 747 counters, 5378 register writes), `IntelSklOa.hpp/.cpp` | IntelSklOaTest (table integrity, platform of 15 parts, conditions, the ComputeExtended writes typed from the companion, LRI chunks of 126, context values in a real render image, `MI_REPORT_PERF_COUNT`, report layout with every truncation and bit flip, 40/32-bit wraps, 200 000 double operations bit-exact against the host, RenderBasic equations by hand, every counter variant on every platform, the stream's register sequence, refusals, every host failure undone, the 50 ms stop timeout, reads with wrap, loss, overflow restart and bad tails) | complete against the register model (Open gaps) |
| 7.3, 10.2, 10.5, 10.6, 15.6 client submission (G5) | `IntelSklClient.hpp/.cpp`; the lanes, `epoch()` and `drain_csb` of `IntelSklGt` | IntelSklClientTest (board model and `tests/FakeIntelSklRing.hpp`; three threads with the message interrupt) | complete against the board model |
| 4 PCI function, MSI | `IntelSklPci.hpp/.cpp` (on `PciMsi`) | IntelSklInstanceTest (board model) | complete against the board model |
| 7.1 bring-up, 7.5 suspend/resume and reset re-initialisation | `IntelSklGt.hpp/.cpp` (on `IntelMemGt` with `IIntelMemGtHooks`) | IntelSklInstanceTest | complete against the board model |
| 17 i915 device facts | `IntelSklI915.hpp/.cpp` (on `IntelMemI915Info`), `eu_mask` in `IntelSklTopology` | IntelSklI915Test (GT2 with an EU off, GT3 with a media pair fused off, Broxton pooled EUs, Gemini Lake, refusals) | complete |
| 8, 15.9 GuC and HuC | `IntelSklUc.hpp/.cpp` (on the GuCHuC unit's `UcGuc`); `IntelSklInterrupts::set_guc_events`; the GuC paths of `IntelSklGt`, `IntelSklInstance`, `IntelSklI915` | IntelSklUcTest (the whole load on SKL GT2 with every value of 8 checked against the document, the WOPCM partition computed from 8 steps 2 and 3, LP parts, the file table for every platform, one to three attempts and the cap, locked registers and a locked bad layout, engine lists and golden images, events, crash, reset and reload, suspend and resume, every failure, allocation failure at every index); IntelSklInterruptsTest `test_guc_bank`; IntelSklInstanceTest `test_guc_without_files`; IntelSklI915Test | complete against the GuCHuC unit's GuC model (Open gaps) |
| 12 display (GT side), 14 shared master | `IntelSklDisplay.hpp/.cpp` (on the DisplaySkylakeAndLater unit); the display link of `IntelSklInterrupts`; `set_display`, `defer_interrupts`, `request_display_service`, `stolen_allocatable_range` of `IntelSklGt`; the display paths of `IntelSklInstance` | IntelSklDisplayTest (HDMI monitor lit at 1920x1080 with and without MSI, version 9 and the SPT PCH, OpRegion mailbox 4 VBT, the scan-out's alignment, aperture window, write-combining and GGTT entries, drawing seen in memory, a hot-plug and a GT event together, deferred GT bits, a service request alone, not ours without the link, suspend/resume with the plane restored, a GT reset that writes no display register, the DMC file, Broxton (9) and Gemini Lake (10) identified, no monitor, headless, aperture refused, no mapper, a scan-out larger than the aperture, write-combining refused, switched off, no OpRegion, a broken VBT, allocation failure at every index); IntelSklInterruptsTest `test_display_link` (routine with the master off, routine that did not run, defer, request alone, link across reinstall, set_display(nullptr) waiting; TSan clean) | complete against the board model |
| 15.8 GVT-g guest mode | `IntelSklVgpu.hpp/.cpp`; guest paths in `IntelSklGt`, `IntelSklInstance`, `IntelSklAddressSpace` | IntelSklVgpuTest (every PVINFO field, major 0, all-ones, a short space, all 64 bit flips of the magic, both capability refusals, every range refusal and the edges, the spans by hand, the ballooning of a real `IntelMemGgtt` behind the window with every allocation inside until full, a span taken before the ballooning, fences, policy, facts, the well handshake with the device's wells refusing, the notifications in exact order, four threads notifying at once); IntelSklInstanceTest (a guest start and stop with and without huge pages, suspend/resume, three refusals, allocation failure at every index) | complete against the board model (Open gaps) |
| device instance, probe, registration | `IntelSklInstance.hpp/.cpp`, `IntelSklRegistration.cpp` | IntelSklInstanceTest (registry match, factory refusals, cold start through `DriverHost`, MSI, suspend/resume, GT reset, nine failure cases, allocation failure at every index, Broxton) | complete against the board model |
| 4.4 shader compiler (J11, half) | `IntelSklShaders.hpp/.cpp` (traits for the EuIsa back end); `IntelSklInstance::shader_backend()` | IntelSklShaderTest | complete; `graphics_device()` open |
| board model | `tests/FakeIntelSklBoard.hpp` (configuration space with BARs and MSI, a command streamer per engine answering ELSP through the status buffer, an executor hook, clocks, frequency caps, pcode) | (used by IntelSklInstanceTest) | assumptions listed in its header |
| ring model | `tests/FakeIntelSklRing.hpp` (executes a submitted context's ring from HEAD to TAIL: stores, flush and PIPE_CONTROL post-syncs, the batch's stores; saves HEAD) | (used by IntelSklClientTest) | assumptions listed in its header |
| 13, Media 2, 2.2, 5 video device, MPEG-2 decode | `IntelSklVideo.hpp/.cpp` (device, shared state, sessions on client contexts, the status stores), `IntelSklMpeg2.hpp/.cpp` (on `VideoCodec/Intel/IntelMfxCommands`, `IntelTiling` and the CPU decoder's offload interface) | IntelSklVideoTest (with `tests/FakeIntelSklMedia.hpp`, the video command streamer: MI stores, MI_STORE_REGISTER_MEM from a register map, MFX commands to a media model) | MPEG-2 decode complete against the model; the rest of K2 open |
| 13, Media 2.2 VC-1 decode | `IntelSklVc1.hpp/.cpp` (on the same builders and the VC-1 CPU decoder's offload interface); `tests/data/IntelSkl/make_vc1_slices.py` and its two streams | IntelSklVc1Test (a VC-1 media model on `tests/FakeIntelSklMedia.hpp`) | progressive VC-1 complete against the model; interlaced VC-1 open (K2) |
| display board model | `tests/FakeIntelSklDisplayBoard.hpp` (the GT board and the display unit's display model behind one BAR 0, the shared master with the display levels, Skylake DPLL lock, the aperture mapper, the OpRegion, the SPT ISA bridge, DMC images) | (used by IntelSklDisplayTest) | assumptions listed in its header |
| GT register model | `tests/FakeIntelSklGt.hpp` (wells, masked registers, fuses, steered registers per instance, the pcode firmware, 64-bit GGTT entries, the interrupt tree, the reset handshakes) | (used by the tests) | assumptions listed in its header |

## Never run on hardware

Nothing in this unit has run on a Gen9 GPU, and no QEMU machine has one. The register model in the tests is written from the
document. The unit registers `intel-skl`, but whether a kernel image includes it is up to `Units.list` (not this unit's file).

## Open gaps

| Gap | Cause |
|---|---|
| Flush around the context workaround list | 16.2 says "a flush" before and after the `MI_LOAD_REGISTER_IMM` without naming the bits. The unit uses a `PIPE_CONTROL` with CS stall, render target flush, depth cache flush and DC flush on both sides (the render engine's flush of 10.5 step 5 without the TLB invalidate). |
| L3SQCREG4 scratch dword of the indirect-context batch | 10.4 step 2 saves L3SQCREG4 "to a scratch dword" without placing it; the unit takes the GGTT address from the caller (the device instance puts it in the indirect-context page after the batch). |
| Stepping of Kaby Lake revision 0x5 | 1.2 maps 0x5 to C0 although 0x4 is F0; the unit follows the table (0x5 = C0), so a revision 0x5 part gets the "before F0" workarounds. |
| MCR selector write | 16.1 lists it among the GT workarounds; the unit writes it there (read-modify-write of bits 27:24) and `IntelMemMcr` sets the same value. |
| Limits of Skylake GT1.5 | 3.3 has a GT1.5 row for Kaby Lake only; 1.1 resolves 0x1913/0x1915/0x1917 to GT1.5, so the unit gives those Skylake IDs the GT1.5 row (6 EUs per subslice, 42 compute threads, 4 L3 banks) rather than the GT1 row. |
| loongarch64 compile warnings | (Until wave 2 pass 3, when loongarch64 was still compiled, R5.) The warnings of the loongarch64 stage are the cross toolchain's own note ("triple-implied ABI conflicts with provided target-abi 'lp64s'"), two per source, printed for every unit; the unit's code adds none (x86_64, aarch64 and riscv64: 0 warnings). |
| ESR after the error clear (7.2 step 5) | The document says "check that ESR reads zero" without saying what follows. The unit fails the engine start (`Invalid`, step `ErrorStatus`, the value in `last_esr()`) rather than run an engine that reports an error it cannot clear. |
| Force-posted bit of the one-register header at context dword 0x41 | Gen9Skylake.md 7.3 names the header without the bit; the shared `MemoryAndSubmission.ContextLayout.md` has it force-posted for the video, blitter and video-enhance engines and not for the render engine. The image is built by `IntelMemLogicalContext` from the companion, so the unit follows the companion; the test checks that form. |
| RING_FAULT engine-ID width | 5.2 gives bits 16:12; the genxml `FAULT_REG` in the Registers companion gives 3 bits at 12 and still names bit 11 GTTSEL. The unit decodes bits 16:12 and takes the GGTT flag from FAULT_TLB_DATA1 bit 4, as 5.2 says. |
| Ring frequency table step | 15.3 says "for each GPU frequency from maximum down to minimum" with `gpu` in 50 MHz units; the unit steps in 50 MHz units (one command per value of `gpu`), so a 16.667 MHz limit is rounded down to its 50 MHz value. |
| Pcode 0x1A argument | 6.4 gives no request data for the read; the unit sends DATA0 = 0 and DATA1 = 0. |
| Broxton with VT-d | 6.5 and 9.1: entry writes stop the other CPUs and end with a posting read. `IntelMemGgtt` serialises against its aperture lock and makes the posting read; whether the device instance sees VT-d active (`IntelMemDevice::vtd_active`) is decided when the instance exists (M3). Not covered by this unit's tests (the memory-and-submission unit's are). |
| MFX command lengths against the Commands companion | The MPEG-2 job uses the existing `IntelMfxCommands` builders (the row's reuse). Two differ from the companion's genxml rows: `MFX_PIPE_BUF_ADDR_STATE` is sent in its 61-dword form (the companion lists 65 dwords for Gen9; the length field tells the engine which form it gets), and `MFX_MPEG2_PIC_STATE` as 13 dwords with the frame size minus one in dword 3 (the companion says "length 2 dwords" while listing fields up to dword 10, and names the size fields without the minus one). Media 2.2 gives only the order. Neither has run on hardware. |
| MPEG-2 row store and picture timeout | Media 2.2 gives no BSD/MPC row-store size for MPEG-2; the unit uses the AVC size of Media 2.1 (width in macroblocks x 128 bytes), which is larger than what the reference drivers allocate. 13 gives no time limit for a picture; the unit waits 1 s (`SklVideoSession::kPictureTimeoutUs`). |
| VC-1 commands against the Commands companion | The VC-1 job uses the existing builders. `MFD_VC1_LONG_PIC_STATE` goes out with the picture size and the bit plane pitch minus one (the companion names "Picture Width In MBs", "Picture Height In MBs" and "Bitplane Buffer Pitch" without saying whether they are minus one) and the picture type as I 0, P 1, B 2, BI 3 (the companion gives no values); `MFD_VC1_BSD_OBJECT` puts the start in its data offset and dword 4 bits 2:0 and leaves "Emulation Prevention Byte Present" (bit 4) and the "First MB Byte Offset" (bits 31:16) at 0, the engine removing prevention bytes from where it starts. Neither form has run on hardware. |
| VC-1 scratch sizes | The Media companion gives row-store and direct-MV sizes for H.264 only (2.1). The unit takes the larger of those and the reference driver's VC-1 sizes: intra row store wmb x 64, deblocking row store wmb x 448, BSD/MPC row store wmb x 128, direct motion vectors max(wmb, 64) x hmb x 128 bytes per P picture's surface (`vc1_buffer_bytes`). No MPR row store is given. |
| MFX_ERROR_FLAG bits | Media 5 names the register ("MFX decode error flags") without its bits; the unit counts a picture with any bit set as an error in the statistics and keeps the engine's (concealed) picture. |
| Media engine fuse on GT1/GT2/LP | 1.3 gives the FUSE2 bits 19:18 meaning (which VDBox/VEBox pairs are on) for the two-pair parts only; on single-pair parts the unit ignores the field. A field value of 3 (neither pair) is reported as invalid. |

| Length field of three bias-only commands | The Commands companion gives `3DSTATE_SO_DECL_LIST`, `3DSTATE_SAMPLER_PALETTE_LOAD0` and `HCP_PAK_OBJECT` as "bias 2" without a DWord Length row. The generator takes the widths from the genxml the companion was generated from (9, 8 and 12 bits; `LENGTH_OVERRIDE` in `generate_tables.py`). The companion should list them. |
| One opcode, two engines | `0x70000000` is `MEDIA_VFE_STATE` on the render engine and `MFX_PIPE_MODE_SELECT` on the video engines (likewise the other pipeline-2 opcodes). The table keeps both; the walker picks by engine, and the generator refuses a shared header unless the engines are disjoint. |
| `3DSTATE_DX9_CONSTANT_BUFFER_POOL_ALLOC` (7.4 step 4) | No companion (and no genxml generation) encodes it, so its opcode is unknown here. The golden batch leaves it out; the other two pool allocations of the step are emitted disabled. Needs the opcode from the PRM to add. |
| Golden batch details 7.4 leaves open | "Flushing everything" is taken as CS stall + render target + depth + DC flush; the empty `3DSTATE_SO_DECL_LIST` carries one zeroed entry (5 dwords); the palette loads carry one zero entry each; the 34 vertex elements are valid, read buffer 0 and store (0, 0, 0, 1.0); MOCS fields are 0 (uncached); the indirect-object and bindless bases are 0 with modify-enable set, sizes one page except bindless (0); every state pointer except the CC viewport shares one zeroed 128-byte block. The section says the exact values are unimportant if each command is legal; none of this was run on hardware. |
| Order of the Kaby Lake pre-C0 flushes (10.5 step 3) | "A PIPE_CONTROL with only DC flush before it and one with only CS stall after it" around the invalidation: the unit writes DC flush, the null PIPE_CONTROL, the invalidation, CS stall, so the null one stays directly before the VF invalidation. |
| Busy-wait length (10.5 step 6) | The section calls the `MI_SEMAPHORE_WAIT` 5 dwords; the Commands companion gives 4 on Gen9 (the 5-dword form with the token is Gen12). The unit emits 4 dwords then the `MI_NOOP` (5 with it). |
| Store-data-index PIPE_CONTROL address type | 10.5 step 3 does not say whether the qword store-data-index write sets the GGTT bit; the unit sets it, as 10.4 step 3 says for the same write. |
| Heartbeat priority steps (10.6) | "Submitted every 2.5 s at rising priority" does not give the steps. The unit escalates Normal, High, Max, and declares the context hung after one more interval at Max without completion. The 640 ms preemption timeout and 1 ms slice are as given. |
| 2 MiB and 1 GiB pages (9.2) | Documented in the PRM but never run by a driver on Gen9, and incompatible with the GTT cache the unit enables (0x4024 = 0xF0007FFF, E3). `IntelSklAddressSpace` refuses them (`Unsupported`); enabling them needs the hardware test of section 19 and writing 0 to 0x4024 first. |
| RC6 next to the shared `IntelMemRc6` | The shared Gen9 column differs from 15.2 (no 0xC3E4 write, power gating on for Skylake GT3/GT4, the LP check reads VCS1's PWRCTX_MAXCNT instead of the blitter's, does not test RC6_LOCATION bit 0 or the 4 KiB bound). The unit programs RC6 with its own `IntelSklRc6` (the GT bring-up, E13, is to pass no RC6 part to `IntelMemGt` and enable it after); R1 asks to align the shared code. |
| RC6 context bound (15.2) | "base + 4096 below its end" is read as base + 4096 strictly below the exclusive end of the reserved range, so a context in the last page of the range is refused. |
| RC6 enable order | 15.2 starts with the wake-rate limit; the unit writes nothing before it (no RC_CONTROL = 0 first, unlike the shared code). A failed write leaves PG_ENABLE and RC_CONTROL 0. |
| RPS initial frequency (15.3 step 4) | "Request an initial frequency" does not say which: the unit requests the minimum soft limit (the GT is idle at bring-up) in the low-power mode. |
| RPS thresholds | "95 % of the up interval" is taken as 95 % of the interval register value (rounded down), not of the microseconds. |
| RPS down timeout | Step 3 enables the up and down threshold events only, as written; the governor still handles a down-timeout event (to RPe, then the minimum) should the device instance enable it. |
| RPS frequency after idle | "Raise to at least the efficient frequency when work is submitted after idle" is `submitted_after_idle()`: the device instance calls it; nothing in the unit knows when work arrives yet (M3). |
| Interrupt bank 2 with the GuC | While the GuC runs, bank 2 is this unit's, not the shared `IntelMemInterrupts`' (whose PM-event code writes and clears the whole bank): its PM events are set to none and `IntelSklInterrupts` writes IER/IMR with both halves and reads and clears IIR(2) once in the thread half. Given back when the GuC stops. |
| GuC load is optional | `IntelSklGtOptions::uc.load` is off by default: 15.9 says the GuC is needed on Gen9 only to authenticate the HuC, and nothing in the unit uses the HuC yet (K2). With it on and no `DriverServices::firmware` (no file system yet) the GT runs on execlists and reports Missing / -ENOPKG. Never for a GVT-g guest. |
| GuC retry condition | 8 says "try up to 3 times"; the unit retries a failure of the upload or boot itself (a hardware error at the minimal or full boot) and not one that a new attempt cannot change (a missing or wrong file, an allocation failure, a WOPCM layout that breaks the Gen9 rule, the golden images). |
| GuC golden images of the other classes | 7.1 runs only the render kernel context; the copy, video and video-enhancement images given to the ADS are their kernel context images as built (never run), the size of the image without the guard page. |
| GuC save/restore lists | The engine lists are the engine workarounds of 16.3 and the 12 FORCE_TO_NONPRIV slots per engine (what a full GT reset must bring back); the context workarounds live in the images and are not listed. |
| GuC load at the GT level never run against a GuC | The board model of IntelSklInstanceTest has no GuC; the GT path is checked there with no firmware source only. The load itself is checked in IntelSklUcTest against the GuCHuC unit's GuC model, not through `IntelSklGt`. |
| Architectures | The manifest's `arch` line is `x86_64`: the DisplaySkylakeAndLater unit (a `needs:` since K1) is built for x86_64 only, and a unit's architectures must lie within those of every unit it needs. Gen9 GPUs exist only beside x86 CPUs, so nothing is lost on hardware; aarch64, riscv64 and loongarch64 are no longer compiled. |
| Legacy VGA I/O of the display | The display unit's VGA plane disable (its 12.16.9) wants the legacy I/O ports; a unit has no I/O-port service, so `VgaAccess::io` is null and only CPU_VGACNTRL is written (the display unit's `NoLegacyIo` path). |
| Scan-out cache attribute | 12 says scan-out buffers "must be uncached from the GPU's point of view (section 9.3)"; a Gen9 GGTT entry has no cache bits (9.3: "accesses through the GGTT always use entry 0"), so the unit binds with `CacheLevel::Uncached` (which `IntelMemGgtt` encodes as no bits) and keeps the CPU's writes out of its caches by drawing through the aperture only and cleaning the buffer once after allocation. |
| Broxton and Gemini Lake pictures | The board model has a Skylake-class display (DPLLs, DDI buffers, SPT GMBUS); the Broxton/Gemini Lake port PLLs and DPIO PHYs are not modelled, so for those parts the test checks the identification (versions 9 and 10, no PCH) but not a lit picture. |
| Master between the fast routine and the thread half | The fast routine leaves the master disabled until the thread half has cleared the banks (14: "nothing is lost because IIR is sticky"); with a slow thread that delays the next interrupt, not an event. |
| EIR unreadable after an error event | Reported to the listener as a hang (EIR all-ones), so the engine is reset rather than left in an unknown state. |
| Engine stop before a reset | 15.6 step 1 waits up to the 100 ms stop timeout; the shared `IntelMemReset` waits 10 ms. The unit stops the engines itself first with the document's timeouts, then calls `IntelMemReset`, which writes STOP_RING again and finds the engine idle (an engine that never idles costs 1 + 100 + 1 + 10 ms). R2 asks for the timeout to be configurable. |
| Engine reset attempts | The "skip on the first attempt, try again" rule of 15.6 step 2 is applied to the full GT reset (three attempts); an engine reset is one attempt and answers Timeout when an engine is not ready, so the caller escalates to the full reset. |
| Guilty context fix-up | The register state is rebuilt with `IntelMemLogicalContext::create_from_golden`, which clears the whole image; the unit keeps the per-process status page through a caller-provided scratch page and writes it back (cleaned to memory). If `create_from_golden` refuses, the context object has been re-prepared with the given setup (the same one) and the image is unchanged. |
| ASTC HDR formats on LP parts | 1.3 says LP parts support ASTC HDR, but the Formats companion has no surface format values for the HDR forms, so `format_caps` cannot offer them. |
| Closest L3 row | 11.1 asks for "the closest row" without a metric. The unit uses the L1 distance of the shares normalised to 2^16, takes only rows with an SLM partition when SLM is wanted (only rows without one otherwise), and breaks ties towards the lower row. |
| URB size on multi-slice parts | 11.1 gives the URB in KiB of the L3 partition; the unit divides it by the design slices (each slice has its own URB), capped at 1008 KiB before the division. |
| Push-constant split | 11.1 gives the 32 KiB total and the 2 KiB units but no split between stages; the caller chooses it (`PushConstantAlloc`). |
| Interleaved sample grid | 11.2 says interleaved (depth and stencil) multisampled surfaces scale the logical size, without the grid; the unit uses 2x1, 2x2, 4x2 and 4x4 for 2, 4, 8 and 16 samples. |
| HiZ size | The unit sizes HiZ from the depth surface's logical size (8x4 blocks of 128 bits, one sample). |
| Mip-tail start | 11.2 gives the tail slots but not which LOD the tail starts at; the unit takes the smallest LOD whose remaining levels fit the tile in the slots without overlap. `kNoMipTail` (15) is written when there is none. |
| Yf/Ys for 1D and 3D, W tiling, interleaved addressing | 11.2 gives the 2D swizzles only; 1D and 3D standard tiling are refused (Unsupported). The W-tile byte layout and the interleaved sample addressing are not in the document, so `element_offset` answers Unsupported for them (the layout and size are still computed). |
| CCS main surfaces | CCS is offered only for Y-tiled main surfaces (11.3 gives the CCS block for Y tiling only). |
| Linear padding and base alignment | 11.2 gives no padding for linear surfaces; the unit pads by 64 bytes (the sampler's over-fetch) and aligns linear bases to 64 bytes. |
| QPitch and aux pitch units | The document gives the values in rows and bytes; the field units of `RENDER_SURFACE_STATE` (QPitch in rows divided by 4 in the packet, aux pitch in tiles minus 1) are the state emitter's (J11). |
| Depth clear value update | 11.3 says to write the new clear value "with the command streamer"; the unit uses `MI_STORE_DATA_IMM` (one dword) and then the same state-cache invalidation as the colour update. |
| Height of the last array slice | The total height counts QPitch for each slice but the last, then the last slice's real extent, not a full QPitch. |
| ASTC void-extent denormals | 11.3 says to flush FP16 denormals in the void-extent colour; the unit keeps the sign bit of a flushed component. |
| Sample positions | The table of 11.4 is in prose; the unit types its 31 pairs by hand (`IntelSklRenderState.cpp`), checked in the test against the fractions of the document. |
| GT4 query fix | The unit uses fix 1 of 11.6 (CS stall on every timestamp and depth-count `PIPE_CONTROL` through `emit_pipe_control_checked`). |
| Firmware framebuffer over the GGTT's own pages | `IntelMemGgtt` keeps GGTT pages 0 and 1 for itself and refuses a preserved range over them, but the firmware's framebuffer normally starts at GGTT 0 (7 step 5 says to keep its entries). The unit keeps the entries from page 2 up; the first 8 KiB of the image scan the scratch page until the display unit takes the plane over. R3 asks the shared code to keep a preserved range that overlaps its reserved pages. |
| Firmware framebuffer size | Found from the enabled primary planes of pipes A to C (PLANE_CTL enable, PLANE_STRIDE in 64/512/128-byte units for linear/X/Y, PLANE_SIZE height, PLANE_SURF) as DisplaySkylakeAndLater.md gives them; Gen9Skylake.md does not say how to find it. Overlays and cursors are not kept. |
| Fuses read before `IntelMemGt` | The unit's own steps 2 to 4 (reset, topology, timestamp clock, stolen memory) run with every well held before `IntelMemGt::initialize`, because the GGTT configuration and the engine list need them; `IntelMemGt` then resets forcewake again (harmless). |
| RC6, interrupts, RPS after `IntelMemGt` | The unit passes `IntelMemGt` only the uncore and GGTT parts and enables RC6, the interrupt master and RPS itself after step 10, in the order of 7.1 steps 11 and 12 (an LP RC6 firmware-check failure leaves RC6 off and the GT running; tested on Broxton). |
| Golden run wait | 7.1 step 10 says to run the batch and wait without a bound; the unit polls the status buffer (and takes the interrupt when one is delivered) for `context_timeout_us` = 100 ms, then fails the start with the engine stopped. |
| Kernel contexts on resume | 7.5 says to reload the kernel contexts; the unit submits every engine's kernel context with force restore, the render engine's first, and waits for each to switch out. At cold start only the render context is run (the others are loaded on first use). |
| 39-bit DMA | The allocator interface has no address mask, so each device buffer's bus address is checked against 2^39 after allocation and refused (out of memory) beyond it. |
| MSI address | `IntelSklMsi` builds the x86 form (0xFEE00000 with an 8-bit APIC id); on aarch64, riscv64 and loongarch64 the platform's message address is not known to this unit, so the GT polls there (start reports "running (polling: no message interrupt)"). |
| HuC status in the i915 facts | The GuC unit's value (1 authenticated, -ENOPKG missing, -EIO failed, ...) when the GuC is wanted; -EOPNOTSUPP (i915's "HuC disabled") when it is not. Refreshed on resume. |
| HEVC and SFC capabilities | Taken from the Media companion: VCS0 has HEVC and SFC, VECS0 SFC; VCS1 neither. |
| GVT-g guest mode never run under a host (I6) | Checked only against the board model with a PVINFO page typed from 15.8; no GVT-g host was available (it needs a Gen9 GPU on the host). The guest still applies and reads back the workaround lists, programs RPS and writes the ring frequency table through pcode, as 15.8 does not forbid them; whether a GVT-g host's emulation reads every workaround back is untested. |
| GVT-g ranges | 15.8 says the ranges "must lie inside the aperture and the non-mappable part"; the unit also requires both to be non-empty and page aligned (the GGTT maps 4 KiB pages; the unit's objects go in the non-mappable range). A host that gives a vGPU no aperture is refused ("start failed: GVT-g GGTT ranges"). |
| GVT-g GGTT entry writes | `IntelMemGgtt::initialize` and `restore` write every entry; the unit gives it a GTT window (`IntelSklVgpuGtt`) that passes only the vGPU's entries and drops the rest (reads there return 0), so the host never sees a write it would reject. The ballooned spans are reserved through `IntelMemGgtt::reserve` (four of its eight reservations); the first two pages and the last entry, which `IntelMemGgtt` keeps itself, are left out of the spans. |
| GVT-g fences | Rule 4 takes the count from the page; the unit never reports more than the device's 32 fences (`vgpu_fence_count`). No fence user exists in the unit yet: the count reaches user space through NUM_FENCES_AVAIL. |
| GVT-g forcewake | Rule 5: the shared `IntelMemForcewake` has no "no wells" mode for a vGPU, so the unit gives it `IntelSklVgpuWells`, a register space that keeps the three request registers and answers their acknowledge registers (bits 0 and 15) itself; every other access goes to BAR 0. |
| GVT-g firmware framebuffer, display ready | A guest keeps no firmware framebuffer (its planes are the host's virtual display), and does not write the display-ready word (0x804) because it does not take the display over (K1); `IntelSklVgpuChannel::set_display_ready` is there for the display hookup. Codes 6 and 7 (execlist contexts) are implemented but not sent: 15.8 does not say when a guest sends them, and the host shadows contexts through the status-buffer emulation it must offer (rule 2). |
| GVT-g preemption, time slicing, semaphores | Rule 5 is carried by the scheduler capabilities in the i915 facts (no PREEMPTION, no SEMAPHORES) and by `IntelSklGt::policy()`; nothing in the unit preempts, slices or emits a semaphore wait on its own yet (the request emitter's busy-wait is the caller's choice, J11). |
| GVT-g PVINFO version field | The major and minor versions are two 16-bit fields in one dword; the unit reads the dword (low half major, high half minor), the access width every GVT-g register handler takes. |
| MI_UPDATE_GTT on the blitter (10.7) | 10.7 lists it as rejected; the shared CommandParser companion (and the reference it was taken from) lets it through, since the hardware drops it in a non-secure batch. The unit follows 10.7 and refuses it (EACCES) after the shared parse. R4 asks the companion to match. |
| Video TIMESTAMP on the blitter whitelist (10.7) | 10.7 allows "the 64-bit TIMESTAMP of RCS, VCS0 and BCS"; the shared whitelist has it at the legacy BSD base (0x4358/0x435C), not at VCS0's 0x12358 (3.1). The unit keeps the shared (stricter) list: an SRM/LRM of 0x12358 from a blitter batch is refused. R4. |
| Client breadcrumb slot and address space (G5) | The document fixes only byte 0xD0 of the per-process status page (the workaround scratch); the unit puts the client breadcrumb at byte 0x100 of the same page, which no section gives a meaning to. Every client context shares the GT's kernel address space (the kernel's own clients: video sessions, the 3D device); per-process address spaces come with the i915/xe uAPI path. A lost request is reported conservatively: one that completes between the reset's announcement and the reset itself counts as lost, and lost ranges of successive resets merge. |
| J11, K2 | Not done yet: the graphics backend (`graphics_device()` returns null; `shader_backend()` is offered since implementation pass 6), and of the video engines everything but MPEG-2 and progressive VC-1 decode (`video_codec()` announces those two alone, so no caller is offered a codec the device does not run). These are implementable parts still missing, not hardware-bound gaps. |
| OA stream consumer | `IntelSklOaStream` needs an `IIntelSklOaHost` (RC6 off and on, context values into every image, a render batch). No layer offers the i915 perf ioctls yet (`IntelMemUapiI915.hpp` has only the structures), so the device instance does not create a stream; the unit's part is complete and tested on the GT model. |
| OA `PERFCNT` counters | 68 counter variants of the OaCounters companion read `PERFCNT 0/1 READ`, a source the companion's token table does not define. They evaluate to `Unsupported` (the rest, 5980 variants, evaluate). |
| OA small report formats | 15.7 gives the counter positions of format 5 only ("the 64- and 128-byte formats keep the first four dwords and the listed counter groups"); reports of formats 0, 2 and 7 are parsed for their header only, and the accumulator refuses them. |
| OA `$SubsliceMask` packing | The companion calls it "the fused-on mask of section 3.2"; the unit packs four bits per slice, slice 0 lowest (the big-core subslice count; LP parts have one slice). |
| OA float arithmetic | Float equations are evaluated in an integer IEEE double (round to nearest even after every operation); results that would be subnormal become 0 and division by zero gives 0 (the companion's rule). Checked bit-exact against the host's doubles on normal values. |
| OA_DEBUG and GDT_CHICKEN_BITS at stop | 15.7 step 6 says "restore GDT_CHICKEN_BITS"; the unit writes back the value it read before the configuration batch (0x80 is set by the batch). OA_DEBUG bits 5 and 6 are cleared again at stop. |
| Blitter companion rows | `XY_SETUP_CLIP_BLT` lists fewer rows than its length; the missing dwords stay 0. The companion's spelling "Pattern Vectical Seed" is kept in the field name. Single-bit value rows after a field are read as that field's values. |
| Fast copy on early steppings | 10.7's "64-byte linear pitch before SKL C0 / BXT B0" cannot apply: the stepping table of 1.2 starts Skylake at G0 and Broxton at C0. The rule is in the code for completeness. |
| Fast copy at 8 and 16 bpp | Read strictly: those depths need Ys on both sides when tiled; the start-pixel alignment rule is applied to linear surfaces only; the tiled-resource alignment fields are left 0. |
| Overlapping blits | Overlap is handled (reverse chunk order) only for copies within one base and pitch; overlapping copies with different bases or pitch signs are refused. Chunking keeps every coordinate at most 32767 instead of moving the base address. |
| LP flush rule (9.5) | The unit reads 9.3's LP PAT (snoop bit in entries 0 and 4 to 7) as "objects through PAT 4 are snooped": only the uncached kinds (PAT 3) need the CPU flush before the GPU reads, unless the CPU maps them write-combined. |

## Integration requests

### R1: align `IntelMemRc6`'s Gen9 column with Gen9Skylake.md 15.2
- File: src/Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRc6.cpp (`write_column`, `pg_enable_value`, `broxton_setup_valid`)
- Change: in the Gen9 column write 0xC3E4 = 0xA after the per-engine PWRCTX_MAXCNT writes; make `pg_enable_value()` return 0 for
  Skylake GT3 and GT4 (the device needs the GT size: add `bool no_power_gating` to `Rc6Config`, set by the family unit); in
  `broxton_setup_valid()` read PWRCTX_MAXCNT of 0x2000, 0x12000, 0x22000, 0x1A000 (render, VCS0, blitter, VECS; Broxton and Gemini Lake
  have no VCS1 at 0x1C000), require RC6_LOCATION bit 0, and require base + 4096 below the end of the reserved range.
- Why: as written, RC6 never enables on Broxton / Gemini Lake (VCS1's register reads 0) and power gating would hang Skylake GT3/GT4.
- Without it: nothing in this unit uses `IntelMemRc6` (it has `IntelSklRc6`, tested in IntelSklPowerTest); any other user of the shared
  class on Gen9 gets the differences above.

### R2: a configurable stop timeout in `IntelMemReset`
- File: src/Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemReset.hpp (`ResetConfig`), IntelMemReset.cpp (`stop_engines`)
- Change: add `uint64_t stop_timeout_us = kStopSlowUs;` to `ResetConfig` and use it in place of `kStopSlowUs` in `stop_engines()`.
- Why: Gen9Skylake.md 15.6 step 1 waits up to 100 ms for MODE_IDLE; the shared code waits 10 ms.
- Without it: `IntelSklReset` stops the engines itself first (100 ms) and the shared code's stop then finds them idle; covered by
  IntelSklResetTest (`test_engine_reset`, the never-idle case).

### R3: keep a preserved range that overlaps `IntelMemGgtt`'s reserved low pages
- File: src/Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgtt.cpp (`initialize`, the fixed reservations)
- Change: when `preserve_start`/`preserve_bytes` overlap the two low pages, reserve the union instead of refusing (`reserve_span` of
  the preserved range first, then the low pages only where they are not already reserved), and keep the preserved entries unchanged.
- Why: the firmware framebuffer of a Gen9 machine starts at GGTT 0; Gen9Skylake.md 7 step 5 keeps its entries.
- Without it: `IntelSklGt` trims the preserved range to start at page 2 (Open gaps); the top 8 KiB of the boot image show scratch.

### R4: the Gen9 blitter tables of the command parser against Gen9Skylake.md 10.7
- File: docs/Hardware/Intel/MemoryAndSubmission.CommandParser.md (Gen 9 blitter command table and whitelist) and the generated
  src/Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommandParserTables.hpp
- Change: decide with the owner of the MemoryAndSubmission document whether `MI_UPDATE_GTT` on the Gen9 blitter is rejected (10.7)
  or allowed (the companion), and whether the video TIMESTAMP rows should be at VCS0 (0x12358/0x1235C) rather than 0x4358/0x435C; then
  make the two documents and the table agree.
- Why: the two documents differ on both points.
- Without it: `IntelSklCommandParser` refuses MI_UPDATE_GTT itself and keeps the shared register list (IntelSklCommandParserTest).

### R5: the GuCHuC unit on riscv64 and loongarch64 (withdrawn, wave 2 pass 4)

No longer needed by this unit: since K1 it needs the DisplaySkylakeAndLater unit, which is built for x86_64 only, so the manifest is
`arch: x86_64` whatever GuCHuC is built for. Kept below for the record.

- File: src/Hardware/GraphicsProcessingUnit/Intel/GuCHuC/Driver.unit (`arch:` line), and whatever its sources need to compile there
- Change: add riscv64 and loongarch64 to its architectures (its code is register and memory work with no x86 or ARM specifics in the
  parts this unit uses).
- Why: a unit's architectures must be within those of every unit it needs, so taking GuCHuC for I7 narrowed this unit from `all` to
  `x86_64 aarch64`.
- Without it: (was) this unit compiled for x86_64 and aarch64 only.

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake --test IntelSklPlatformTest
```

Tests: `IntelSklPlatformTest`, `IntelSklTopologyTest`, `IntelSklWorkaroundsTest`, `IntelSklContextBatchesTest`, `IntelSklGtAccessTest`,
`IntelSklMemoryTest`, `IntelSklEnginesTest`, `IntelSklPacketTest`, `IntelSklRequestTest`, `IntelSklSubmissionTest`, `IntelSklSchedulingTest`,
`IntelSklAddressSpaceTest`, `IntelSklCommandParserTest`, `IntelSklInterruptsTest`, `IntelSklPowerTest`, `IntelSklResetTest`, `IntelSklL3UrbTest`, `IntelSklSurfaceTest`,
`IntelSklRenderStateTest`, `IntelSklI915Test`, `IntelSklInstanceTest`, `IntelSklBlitTest`, `IntelSklOaTest`, `IntelSklVgpuTest`, `IntelSklUcTest`, `IntelSklDisplayTest`,
`IntelSklClientTest`, `IntelSklVideoTest`, `IntelSklVc1Test`, `IntelSklShaderTest`. `IntelSklPlatformTest`, `IntelSklPacketTest`, `IntelSklRequestTest`, `IntelSklCommandParserTest`, `IntelSklSurfaceTest` and `IntelSklBlitTest` link `tests/KernelStubs.cpp`, the others `tests/HostThreads.cpp`; `IntelSklGtAccessTest` runs four threads
through the steering lock and was also built and run with `-fsanitize=thread` (clean, pass 2); `IntelSklInterruptsTest` runs the thread
half in `DeferredWork`'s thread with interrupts raised from two threads, and was also built and run with `-fsanitize=thread` (clean,
pass 4: `g++ -std=c++20 -O1 -g -fsanitize=thread -I src -I tests` with the sources of its `test:` line; again in wave 2 pass 4 with
`test_display_link`, and `IntelSklDisplayTest` the same way: both clean).

Last check (reviewer after implementation pass 6, 2026-12-29, `--clean`; IntelSklVideoTest run again alone after its damaged-stream
cases were added, passed):

```
compile x86_64: ok (40 sources, 0 warnings)
test IntelSklPlatformTest: passed
test IntelSklTopologyTest: passed
test IntelSklWorkaroundsTest: passed
test IntelSklContextBatchesTest: passed
test IntelSklGtAccessTest: passed
test IntelSklMemoryTest: passed
test IntelSklEnginesTest: passed
test IntelSklPacketTest: passed
test IntelSklRequestTest: passed
test IntelSklCommandParserTest: passed
test IntelSklSubmissionTest: passed
test IntelSklSchedulingTest: passed
test IntelSklAddressSpaceTest: passed
test IntelSklInterruptsTest: passed
test IntelSklPowerTest: passed
test IntelSklResetTest: passed
test IntelSklL3UrbTest: passed
test IntelSklSurfaceTest: passed
test IntelSklRenderStateTest: passed
test IntelSklI915Test: passed
test IntelSklInstanceTest: passed
test IntelSklBlitTest: passed
test IntelSklOaTest: passed
test IntelSklVgpuTest: passed
test IntelSklUcTest: passed
test IntelSklDisplayTest: passed
test IntelSklClientTest: passed
test IntelSklVideoTest: passed
test IntelSklVc1Test: passed
test IntelSklShaderTest: passed
driver-unit-check: IntelSkl passed
```

Regenerate the tables with `python3 -I src/Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/generate_tables.py` (writes the eight
generated headers, `IntelSklDeviceTable.hpp`, `IntelSklRegisters.hpp`, `IntelSklPackets.hpp`, `IntelSklStructures.hpp`,
`IntelSklFormats.hpp`, `IntelSklTileTables.hpp`, `IntelSklBlitter.hpp` and `IntelSklOaTables.hpp`, into the unit
folder from the hardware document and its companions).
