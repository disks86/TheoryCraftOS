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
the first half of I2 (`IntelGen8Mfx`: 13.1's common picture commands and scratch sizes, MPEG-2 decode). Review series, pass 2: the
rest of I2 (`IntelGen8MfxAvc`: AVC decode with the phantom slice; `IntelGen8MfxCodecs`: VC-1, JPEG, VP8) and I3 (`IntelGen8MfxPak`:
the AVC PAK picture batch, FQM, PAK_INSERT and MFC_AVC_PAK_OBJECT, the slice batch). The reviewer's L2 and L3 defects were found
already done in the code (`IntelGen8Gt::initialize` calls `gen8_detect_vgpu` and balloons the GGTT; `open_oa` drives `IntelGen8Oa`).
Review series, pass 3: the display (H1: `IntelGen8Display` over DisplayLegacy's display device, the firmware framebuffer range of 7
step 3, the master register handed between the display and the GT, the instance's order through `IIntelGen8DisplayPart`). The unit
check passes (36 sources, 0 warnings, 28 host tests under ASan/UBSan). Review series, pass 4: the first part of I5's codec half: the
video device (`IntelGen8VideoDevice`: an `IVideoCodecDevice` over `IntelGen8Gt::submit`, offered by the instance through
`video_codec()` via the registration's video factory, sessions on VCS0 or a GT3's VCS1, suspend, resume and shutdown with live
sessions) and its MPEG-2 decode session (`IntelGen8Mpeg2Decoder`: the CPU decoder's headers and reference order, Y-tiled NV12
surfaces per pool slot in the GGTT, the 13.3 picture batch with the 13.5 decode status store, the read-back), tested end to end on the
GPU model with a media model that checks every command against a CPU decoder of the same stream (IntelGen8VideoTest). The unit
check passes (38 sources, 0 warnings, 29 host tests under ASan/UBSan). Review series, pass 5: the H.264 decode session of I5
(`IntelGen8AvcDecoder` over H264StreamParser and `h264::Dpb`, frames, fields, MBAFF, the phantom slice, frame_num gaps, avcC),
tested end to end against the CPU decoder's reference lists and output order (IntelGen8AvcTest); the device announces MPEG-2 and
H.264 decode. The unit check passes (39 sources, 0 warnings, 30 host tests under ASan/UBSan). Review series, pass 6: the VC-1 decode
session of I5 (`IntelGen8Vc1Decoder` over the CPU decoder's offload interface: the picture state from the headers, intensity
compensation, bit planes in the engine's layout, direct-MV buffers per slot, the units with the emulation-prevention bytes of their
headers counted, skipped pictures copied), tested end to end against the CPU decoder (IntelGen8Vc1Test); the device announces MPEG-2,
H.264 and VC-1 decode. The unit check passes (40 sources, 0 warnings, 31 host tests under ASan/UBSan). Wave 2 series, pass 1: the
JPEG (MJPEG) decode session of I5 (`IntelGen8JpegDecoder`: its own marker parser deciding per file whether the engine takes it, the
three-plane surface, the Huffman tables, quantisers and scans; files the engine cannot take, and pictures that fail on it, decoded by
JpegDecoder; IntelGen8JpegTest) and the VP8 decode session (`IntelGen8Vp8Decoder`: its own RFC 6386 frame-header parser with the
state VP8 carries between frames, four reference surfaces, the coefficient probability buffer and the segmentation map, the BSD
object's boolean-decoder hand-over; IntelGen8Vp8Test); the VP8 tables are generated (`IntelGen8Vp8Tables.hpp`, from the repository's
VP8 decoder) and the device announces MPEG-2, H.264, VC-1, JPEG and VP8 decode. The unit check passes (42 sources, 0 warnings, 33
host tests under ASan/UBSan). Wave 2 series, pass 2: the H.264 encode session of I5, which completes I5 (`IntelGen8AvcEncoder` over the I3
builders, with the motion search and mode decision the VME kernels would make done on the CPU in `IntelGen8AvcEncodeDecide`;
IntelGen8AvcEncodeTest); the device announces H.264 encode. The unit check passes (44 sources, 0 warnings, 34 host tests under
ASan/UBSan). Wave 2 series, pass 3: the lower half of G7. The packet layouts of the Commands and Structures companions and the
surface formats of the Formats companion are generated (`IntelGen8Packets.hpp`, 167 layouts with 1744 fields; `IntelGen8Formats.hpp`,
207 formats) and packed through `Gen8Pack` (IntelGen8PackTest); the frame encoder (`IntelGen8FrameEncoder`, `gen8_link_stages`)
turns render passes of draws with EuIsa kernels into a privileged GGTT batch with its surface and dynamic state heaps, tested end
to end by running the batch on a 3D pipeline model that executes the kernels on the EU model (`tests/FakeIntelGen8Render.hpp`,
IntelGen8FrameTest: interpolation, push constants in both stages, Y-tiled depth, culling, scissor and viewport, blending, write
masks, textures, indexed and instanced draws, the fields 11.4 and 11.5 fix, every refusal). The GPU model passes render-engine batch
commands to such a model (assumption 10). The unit check passes (46 sources, 0 warnings, 36 host tests under ASan/UBSan).
Wave 2 series, pass 4: the device half of G7, which completes G7. `IntelGen8GraphicsDevice` (`graphics::IGraphicsDevice`, contract
4.3) keeps buffers and images in GGTT memory, compiles TGSI through `IntelEuShaderBackend` into a 2 MB kernel heap (fragment kernels
for several targets compiled again per pipeline), records with `graphics::CommandRecorder` and replays each render pass into one
`IntelGen8FrameEncoder` frame with the clears as a first draw, runs it on its own render context through `IntelGen8Gt::submit` and
waits, and presents through the display part. The instance makes it after the GT (`set_graphics_factory`, registered with
`gen8_make_graphics`) and offers it through `graphics_device()`. IntelGen8GraphicsDeviceTest runs it end to end on the GPU model with
the 3D pipeline model behind the `render` hook (clears, interpolation, culling, depth across passes, scissor, blending, two targets,
instancing with step rates 1 and 0, indices, push constants, textures with three address modes, sRGB, every refusal, a hang, suspend,
three threads, presenting, out of memory at every allocation); IntelGen8InstanceTest checks the offer. The unit check passes (47
sources, 0 warnings, 37 host tests under ASan/UBSan). No checklist item is left; the open gaps say what is not offered. The
independent review after pass 4 found that destroying a shader module released its kernel's heap range while pipelines made from it
still ran that kernel (a later module could be placed over it, and the pipeline kept a pointer to the erased module); a module now
counts the pipelines that use it, `destroy_shader_module` only marks a used module dead (refused for new pipelines), and the last
pipeline frees it (IntelGen8GraphicsDeviceTest `test_module_lifetime`). IntelGen8GraphicsDeviceTest was also run under TSan.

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
- [x] G7 `graphics::IGraphicsDevice` (section 4.3 of the contract) on the EuIsa shader backend.
      Wave 2 pass 3: the generated packet and format tables with `Gen8Pack`; the frame encoder (every 3D state packet of a draw from
      the kernels' metadata, the URB split per pass, depth, the end-of-pipe sync) and the stage link; the 3D pipeline model and
      IntelGen8FrameTest. Wave 2 pass 4: `IntelGen8GraphicsDevice` (GGTT buffers and images, `create_shader_module` through
      `IntelEuShaderBackend`, pipelines with their kernels in an instruction heap and their scratch space, `graphics::CommandRecorder`
      command buffers replayed into one frame per render pass, clears as draws, submit through `IntelGen8Gt::submit` on the device's
      render context and a wait, a hung frame dropping the context, present through the display part), the instance's
      `graphics_device()`, IntelGen8GraphicsDeviceTest on the GPU model with the `render` hook. DeviceInfo announces
      kFeatureBlendState, kFeatureInstancing, kFeatureMultipleTargets, kFeatureIndependentBlend, kFeatureSrgbFormats and
      kFeatureAddressModes (each tested); the rest is refused with Unsupported (open gaps). Shader modules may be destroyed before
      the pipelines made from them (counted per module, freed with the last pipeline).

### H. Display (12)

- [x] H1 Display is the DisplayLegacy unit's (Haswell-style DDI on Broadwell, Valleyview-style on Cherryview): the instance hands
      the display interrupts (DE banks, VLV_IIR) to it and offers its `display()`. `IntelGen8Display.hpp/.cpp` (IntelGen8DisplayTest, on
      DisplayLegacy's machine model with a fake GT link): identification (Broadwell or Cherryview only) and the Broadwell PCH
      (`detect_pch`, NoPch without one), the scan-out buffer (section 12: `scanout_allowed` = display/write-through level, linear or X,
      pitch a multiple of 64; one contiguous 3840x2160 buffer bound mappable at the plane's alignment below 4 GiB, write-combined CPU
      view), the GT's `IGtInterrupts` given to the device, whose 14.4 handler owns GEN8_MASTER_IRQ; `gen8_read_firmware_scanout`
      (7 step 3: every lit primary plane of both platforms, DSPOFFSET on Broadwell, DSPLINOFF/DSPTILEOFF on Cherryview, whole X tiles,
      the address-space bound, all-ones and zero-stride planes skipped). The master register is handed over by
      `IntelGen8Gt::set_standalone_interrupts` / `IntelGen8Interrupts::hand_over_master` (to the display: written 0 until its install;
      back to the GT: the display banks reset, the enable set; IntelGen8InterruptsTest checks both sequences on both platforms).
      `IntelGen8Instance` takes an `IIntelGen8DisplayPart` factory (the registration passes `gen8_make_display`): the firmware range read
      before the GT's step 3 and kept (an owner's range wins), the GT up display-owned, the display after the GT and the line, the fast
      routine through the display's handler, suspend before the GT's and resume after it, a display that fails to start, suspend or
      resume given up with the GT standalone ("running (no display)"), the display stopped before the GT; IntelGen8InstanceTest checks
      that order with a fake part on the GPU model.

### I. Other engines (13)

- [x] I1 Blitter (13.7): every XY_ command of the table with its Gen8 length, BR13, the SNA layouts, BCS_SWCTRL for Y-tiling.
- [x] I2 MFX decode (13.1 to 13.3): the common picture commands, the scratch-buffer sizes per codec, MPEG-2, AVC (with the phantom
      slice), VC-1, JPEG and VP8 command builders. `IntelGen8Mfx.hpp/.cpp` (IntelGen8MfxTest): `gen8_mfx_scratch` (13.1's table
      for all five codecs, 4 KiB rounding, the VC-1 128-macroblock direct-MV width and second field buffer), MI_FLUSH_DW with and
      without the video cache invalidate, MFX_PIPE_MODE_SELECT, MFX_SURFACE_STATE, MFX_PIPE_BUF_ADDR_STATE, MFX_IND_OBJ_BASE_ADDR_STATE,
      MFX_BSP_BUF_BASE_ADDR_STATE, MFX_QM_STATE, MPEG-2 (pic state, matrices, BSD, `gen8_mfx_mpeg2_picture`).
      `IntelGen8MfxAvc.hpp/.cpp` (IntelGen8MfxAvcTest): MFX_AVC_IMG_STATE (frame, field, MBAFF, the encode dwords), the four MFX_QM
      lists, MFD_AVC_PICID_STATE, MFX_AVC_DIRECTMODE_STATE, MFX_AVC_REF_IDX_STATE, MFX_AVC_WEIGHTOFFSET_STATE, MFX_AVC_SLICE_STATE
      (positions for frame, field and MBAFF pictures, the next slice and the picture end), MFD_AVC_BSD_OBJECT (CAVLC/CABAC offsets),
      the phantom slice, and `gen8_mfx_avc_picture` (13.2's order, the output by the deblocking filter, empty slots filled, every
      refusal before the first dword). `IntelGen8MfxCodecs.hpp/.cpp` (IntelGen8MfxCodecsTest): VC-1 (MFD_VC1_LONG_PIC_STATE,
      MFX_VC1_PRED_PIPE_STATE, MFX_VC1_DIRECTMODE_STATE, MFD_VC1_BSD_OBJECT, the macroblock-layer bit offset parser with emulation
      prevention bytes, the bitplane packing, `gen8_mfx_vc1_picture`), JPEG (MFX_JPEG_PIC_STATE, MFX_JPEG_HUFF_TABLE_STATE, the QM
      tables, MFD_JPEG_BSD_OBJECT, `gen8_mfx_jpeg_picture`), VP8 (MFX_VP8_PIC_STATE with every dword, MFD_VP8_BSD_OBJECT and its
      partitions, `gen8_mfx_vp8_picture`). The tests check every command dword by dword, the parser with truncations and every bit
      flipped, and each whole picture against a full writer.
- [x] I3 AVC encode (13.4): the PAK picture sequence and MFC_AVC_PAK_OBJECT. `IntelGen8MfxPak.hpp/.cpp` (IntelGen8MfxPakTest):
      the FQM reciprocals (transposed, saturated, a zero entry refused) and MFX_FQM_STATE, MFX_PAK_INSERT_OBJECT (bit count of the
      last dword, every flag), MFC_AVC_PAK_OBJECT (intra, 8 and 32 vectors, the bits the PAK owns refused in the VME type), the vector
      expansion per partition shape, the second-level MI_BATCH_BUFFER_START, `gen8_mfc_avc_picture` (13.4's order: flush, encode pipe,
      surface, indirect objects, buffers, BSP, IMG with the encode dwords, QM, FQM, direct mode, reference lists, the slice batch, flush,
      the AVC encode status registers stored) and `gen8_mfc_avc_slices` (per slice: slice state with the encode dwords, headers,
      macroblocks in raster order with the last flagged, tail; MI_BATCH_BUFFER_END; slices must cover the picture exactly).
- [x] I4 VEBOX (13.6): VEBOX_STATE, VEBOX_SURFACE_STATE, VEB_DI_IECP, the state tables and the statistics layout.
- [x] I5 Video status registers (13.5) read by MI_STORE_REGISTER_MEM; `IVideoCodecDevice`. Done so far:
      - the register half: `IntelGen8VideoStatus` (every offset of the table on VCS0 and VCS1, the decode / AVC encode / VP8 encode
        sets stored by MI_STORE_REGISTER_MEM to consecutive dwords, the stored block read back, CS_GPR n of VCS0, VCS1 and VECS),
        tested by IntelGen8VideoStatusTest (dword-exact streams, every offset, truncated blocks, refusals);
      - the device: `IntelGen8VideoDevice` (`IntelGen8Video.hpp/.cpp`, the instance's part through `IntelGen8VideoPart.hpp` and
        `gen8_make_video`): announces only the codecs whose sessions exist (now MPEG-2, H.264, VC-1, JPEG and VP8 decode and H.264
        encode, 255 x 256 macroblocks), refuses every other codec, a codec configuration, a size beyond the engine and every
        encoder but H.264; one context per session on the video engine with
        fewer sessions (VCS1 on GT3, 13); each picture one privileged GGTT batch (9.1) holding its engine's lock (13.1 rule 2), closed
        by the 13.5 decode set and waited for (1 s); suspend (a picture in progress ends, new ones refused) and resume around the GT's
        15.3, shutdown with live sessions (their contexts and buffers released while the GT is there; a session that outlives the
        device finds the engine gone), the order checked by IntelGen8InstanceTest with a fake part and with the real device;
      - MPEG-2 decode: `IntelGen8Mpeg2Decoder` (the CPU decoder's offload: headers, pool slots and output order from it; a Y-tiled NV12
        surface per slot; the slices uploaded with their start codes; MFD_MPEG2_BSD_OBJECT positions and macroblock counts; the four
        reference slots; `gen8_mfx_mpeg2_picture`; MFD_ERROR_STATUS counted; the field's own lines read back; MPEG-1 and non-4:2:0
        left to the CPU; a reference never decoded on the engine, a refused command or a hang leaves the picture grey). Tested by
        IntelGen8VideoTest on the GPU model with a media model that checks every command of every picture against a CPU decoder of
        the same stream and writes that decoder's picture into the tiled surface: frame, field (top and bottom first) and odd-size
        streams on Broadwell and Cherryview, a reset, GT3's second engine, an error report, a hung picture with the engine reset
        when its session goes, memory running out at every allocation (nothing leaked), MPEG-1 on the CPU, suspend and resume,
        shutdown with a live session, two sessions decoding on two threads while a third makes and drops sessions.
      - H.264 decode: `IntelGen8AvcDecoder` (H264StreamParser for the syntax, `h264::Dpb` for order counts, marking, reference lists
        and output order; per DPB slot a Y-tiled NV12 surface (monochrome format with grey chroma for 4:0:0) and a W x H x 128
        direct-MV buffer; the row stores of 13.1's table; the access unit uploaded whole, each slice by its NAL unit's offset, size and
        first-macroblock bit offset without emulation bytes; up to 16 frame stores with direct-MV buffers, both order counts and the
        DPB slot as picture ID, the current frame among them for a second field; every RefPicList0/1 entry translated (long-term,
        frame or field parity, slot); explicit weight tables with the 7.4.3.2 defaults; the effective scaling lists; frame, field and
        MBAFF pictures, the phantom slice; gaps in frame_num filled with copies of the previous reference as the CPU decoder does;
        `gen8_mfx_avc_picture` with the 13.5 decode set; MFD_ERROR_STATUS counted; a picture size change drains the old pictures first;
        avcC records). The device now announces MPEG-2 and H.264 decode, 256 x 256 macroblocks (MPEG-2 255 wide). Tested by
        IntelGen8AvcTest on the GPU model with a media model that checks every command of every picture (pipe mode and output choice,
        surface format, buffers mapped, scaling lists, every slice's state, reference lists resolved through the frame stores to order
        counts and compared with the CPU decoder's lists slice by slice, the reference surfaces holding their slots' pictures, the
        NAL units in the bitstream buffer, weight tables, last-slice flags) and paints each picture with a signature of its order
        counts: 19 streams (CAVLC, CABAC, B pyramids, scaling matrices, long-term references, POC types 1 and 2, frame_num gaps, field
        pictures, MMCO on fields, PAFF, MBAFF, PAFF+MBAFF, monochrome, PCM, weighted prediction) on Broadwell and Cherryview, an
        avcC record with length-prefixed packets, a lost first slice (the phantom slice), a size change, GT3's second engine, an error
        report, a hang, memory running out at every allocation, suspend, shutdown with a live session, two threads.
      - VC-1 decode: `IntelGen8Vc1Decoder` (the CPU decoder's offload: sequence, entry-point and picture headers, pool slots and output
        order from it; `gen8_vc1_picture_from_headers` maps the headers into MFD_VC1_LONG_PIC_STATE (picture type, PQUANT, HALFQP,
        PQUANTIZER, the rounding control, MVRANGE, the motion-vector mode under intensity compensation, overlap smoothing per profile and
        CONDOVER, every DQUANT/DQPROFILE configuration and edge mask, the raw-coded bit-plane flags, the MV, CBP, DC and AC tables, the
        picture- and macroblock-level transform types, BFRACTION's scale factor); `gen8_vc1_pred_from_offload` the forward reference's
        intensity compensation into MFX_VC1_PRED_PIPE_STATE; `gen8_vc1_va_bitplane` and `gen8_vc1_pack_bitplane` the bit planes into
        the engine's nibbles (13.3 rule 2); a Y-tiled NV12 surface and a 128 x H x 64 direct-MV buffer per pool slot, written by P
        pictures and read by the B pictures whose backward reference is one (the valid flag otherwise clear); the three row stores;
        the units without start codes, each by its first row and its first macroblock with the emulation-prevention bytes of the
        header counted (13.3 rule 4); post-deblocking output with the loop filter; a skipped picture is a copy of its reference's
        surface; MFD_ERROR_STATUS counted). Interlaced and range-reduced sequences are decoded on the CPU (see the gaps). Tested by
        IntelGen8Vc1Test: the helpers on made-up headers (every mapping and refusal), the test's own emulation-prevention walk against
        the unit's, and 13 Simple, Main and Advanced profile streams (I, P, B, BI, skipped pictures, bit planes, intensity
        compensation, quantiser variations, the loop filter, odd sizes, range mapping) on Broadwell and Cherryview through a media model
        that checks every command against a CPU decoder of the same stream (pipe mode and output, surface, picture state fields, bit
        planes nibble by nibble, intensity compensation, direct-MV buffers, the references' contents byte for byte, each unit's rows,
        end and first macroblock), interlaced and range-reduced streams left to the CPU, refusals, an error report, a hang, memory
        running out at every allocation (nothing leaked), suspend and resume.
      - JPEG decode, `IntelGen8JpegDecoder.hpp/.cpp`: `gen8_jpeg_parse` reads the markers itself (DHT, DQT, SOF0/SOF1, SOS, DRI,
        APPn; the entropy-coded segment of each scan up to its terminating marker) and gives a verdict: Engine for baseline 8-bit
        files of one or three components in a sampling layout of the input-format table (4:0:0, 4:2:0, 4:2:2 horizontal and vertical,
        4:4:4, 4:1:1 and the 4-luma layouts), Huffman tables the engine's fields hold (DC up to 12 codes and values, AC up to 162),
        one luma and one chroma table per frame, 8-bit quantisers; Cpu for the rest (progressive, lossless, arithmetic coding, 12-bit,
        16-bit quantisers, two or four components, other sampling, Cb and Cr on different tables, a table changed between scans, DNL,
        larger than 4096); Invalid for damaged files. The engine picture: the whole file uploaded, a Y-tiled surface with three planes
        (monochrome for grey), MFX_JPEG_PIC_STATE with the format and the size in blocks, both Huffman tables (T.81 K.3 when the file
        has none), a QM_STATE per component in raster order, a BSD object per scan (interleaved or one component, the MCU count, the
        restart interval), the 13.5 decode set; the planes are read back and converted to I420 (chroma averaged over each 2x2 square
        for 4:2:0 output). Files the engine cannot take and pictures that fail on it (memory, a hang, suspended) are decoded by
        JpegDecoder; MFD_ERROR_STATUS is counted. Tested by IntelGen8JpegTest: the parser against the test's own reading of files
        written by libjpeg (tests/data/IntelGen8, `make_jpeg_fixtures.py`) and by a synthetic writer (every layout, odd sizes, three
        scans, restart markers, K.3 tables, selectors 2 and 3, SOF1), the CPU verdicts, every truncation and bit flip; the layout and
        conversion against a reference; the session on Broadwell and Cherryview through a media model that checks every command and
        each scan's data, then writes known planes the session must return exactly; CPU files; a hang; an error report; memory running
        out at every allocation (nothing leaked); suspend; GT3's VCS1.
      - VP8 decode, `IntelGen8Vp8Decoder.hpp/.cpp` (tables in the generated `IntelGen8Vp8Tables.hpp`): `gen8_vp8_parse` reads the
        uncompressed chunk and the first partition's frame header (RFC 6386 9 and 19.2) with a boolean decoder of its own against the
        state carried between frames (`Gen8Vp8Stream`: size and scaling, segment values and tree probabilities, loop-filter deltas,
        token, mode and motion vector probabilities; a key frame resets them, a frame that does not refresh the probabilities leaves
        those before it); `gen8_vp8_picture_from_header` gives MFX_VP8_PIC_STATE (per segment filter level and the dequantisation
        factors of 14.1: Y2 DC x 2, Y2 AC x 155/100 at least 8, UV DC at most 132; stream-in when segmentation keeps the map, stream-out
        when it codes one; version 1 to 3 bilinear, 3 full-pixel chroma) and `gen8_vp8_partitions_from_header` the BSD object
        (partition 0 from the byte holding the decoder's next bit, the bits of that byte already taken, its window and range; the token
        partitions where the frame's size table puts them). The session keeps four Y-tiled NV12 surfaces (last, golden, altref, and a
        free one for the new frame), the coefficient probability buffer, the segmentation map (cleared by a key frame that codes no
        map) and the row stores; it moves the references as Vp8Decoder does (copy to altref, then to golden, then the refreshes) and
        reads shown frames back cropped. A frame that fails on the engine gives no picture and the frames predicting from it fail until
        the next key frame; a frame larger than 256 x 256 macroblocks or one that cannot be read is refused and the stream waits for a
        key frame; an empty packet repeats the last picture. Tested by IntelGen8Vp8Test: the parser on frames written by the test's
        own boolean encoder (every field of key and inter frames, persistence, refresh and restore, one to eight partitions), with known
        bits after the header that a decoder started from the reported hand-over state must read back; every frame of the 19 VP8 files
        of tests/data (hidden frames, segmentation, partitions, all versions, a size change) against their own partition tables; every
        truncation and bit flip; the session on Broadwell and Cherryview through a media model that checks every command (order,
        output, surface, the picture state with dequantisation factors computed in the test, the coefficient probabilities in their
        buffer, the segmentation map, the partitions) and that each reference holds the frame the test's own bookkeeping of 9.7 and 9.8
        expects, then writes a pattern per frame that every shown frame must return; an empty packet, Full, reset, refusals, a hang,
        an error report, memory running out at every allocation (nothing leaked), suspend and resume, GT3's VCS1.
      - H.264 encode: `IntelGen8AvcEncoder` (`IntelGen8AvcEncoder.hpp/.cpp`) and its decisions (`IntelGen8AvcEncodeDecide.hpp/.cpp`).
        A Constrained Baseline stream (CAVLC, one slice, one reference, POC type 2, frame_num modulo 256, SPS and PPS before every
        IDR picture, cropping for sizes that are not whole macroblocks) from I420, NV12 or BGRA input (converted to limited-range
        NV12, Y-tiled into the source surface, ID 4). The decisions the VME kernels would make are made on the CPU from the source
        and the previous reconstruction read back: per macroblock the four Intra16x16 modes and the four chroma modes (8.3.3, 8.3.4,
        with the neighbours' availability) and a 16x16 motion search (MotionEstimator), chosen by SAD plus lambda times the bits of
        the vector or of the intra mode; the PAK gets one MFC_AVC_PAK_OBJECT per macroblock (Intra16x16 with the modes and
        availability, or P_L0_16x16 with the vectors written in the VME layout and expanded for the PAK) and makes the residual,
        the reconstruction and the stream itself. Each picture is `gen8_mfc_avc_picture` with the slice batch of
        `gen8_mfc_avc_slices` (slice state with the rate-control dwords, the parameter sets inserted as they are, the slice header
        with emulation prevention after its first 5 bytes, the macroblocks, the tail), closed by the 13.5 AVC encode set; the packet
        is MFC_BITSTREAM_BYTECOUNT_FRAME bytes of the coded buffer. Rate control is constant QP from the quality (VideoRateControl,
        CQP): a picture whose count exceeds the coded buffer is coded again at a higher QP with the non-first-pass bit (up to the
        retry limit), and one that never fits is refused. Two reconstruction surfaces alternate as current and reference. A picture
        that fails (hang, refusal, suspend, one that never fits) gives no packet and makes the next picture an IDR picture. Tested by
        IntelGen8AvcEncodeTest: the decisions on pictures made for each mode (vertical, horizontal, flat and planar pictures, where
        only one mode is exact), the neighbours, the lambda, vectors of pictures shifted by known amounts, intra against an unrelated
        reference, the PAK records, every refusal (planes truncated by one byte, pitches, sizes, QP, positions); the session on
        Broadwell and Cherryview through a media model that checks every command of every pass (13.4's order, the source surface
        byte for byte, the reconstruction and reference surfaces, the IMG and slice encode fields, flat QM and FQM, the reference
        list, every macroblock's position, QP, last flag, modes, availability and vectors) and writes the stream as the PAK does
        (inserts, emulation prevention, a marker byte per macroblock, the tail) with its byte count; every packet parsed by
        H264StreamParser (NAL types, parameter sets, every slice header field, the markers at the slice data's first bit), keyframe
        spacing, frame_num, idr_pic_id, the P pictures' vectors equal to the shifts; BGRA and NV12 at an odd size, keyframe
        intervals 0 and 1, the re-PAK and a picture that never fits, a hang, memory running out at every allocation (nothing
        leaked), suspend and resume, shutdown with a live session, GT3's VCS1, Full, wrong input, the device's refusals.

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
| 13.5 video status registers | `IntelGen8VideoStatus.hpp/.cpp` | IntelGen8VideoStatusTest | complete (register half) |
| 13, 13.1, 13.5 video device (`IVideoCodecDevice`), 13.3 MPEG-2 decode session, 13.2 H.264 decode session (`IntelGen8AvcDecoder.hpp/.cpp`, IntelGen8AvcTest) | `IntelGen8VideoPart.hpp`, `IntelGen8Video.hpp/.cpp`, `IntelGen8Mpeg2Decoder.hpp/.cpp`, the media hook of `tests/FakeIntelGen8Gpu.hpp` | IntelGen8VideoTest (media model against a CPU decoder: frame and field streams, both platforms, GT3's VCS1, error report, hang, every allocation failing, MPEG-1, suspend, shutdown with live sessions, threads), IntelGen8InstanceTest (order around the GT, the real device) | MPEG-2, H.264, progressive VC-1, JPEG and VP8 decode complete against the models (VC-1: `IntelGen8Vc1Decoder.hpp/.cpp`, IntelGen8Vc1Test; JPEG: `IntelGen8JpegDecoder.hpp/.cpp`, IntelGen8JpegTest; VP8: `IntelGen8Vp8Decoder.hpp/.cpp`, IntelGen8Vp8Test); H.264 encode complete against the model (`IntelGen8AvcEncoder.hpp/.cpp`, `IntelGen8AvcEncodeDecide.hpp/.cpp`, IntelGen8AvcEncodeTest) |
| 17.2 GVT-g guest | `IntelGen8Vgpu.hpp/.cpp`, `IntelGen8Gt` (policy) | IntelGen8VgpuTest (threads, TSan), IntelGen8GtTest | complete against the GPU model |
| 13.1, 13.3 MFX common commands, scratch sizes, MPEG-2 decode | `IntelGen8Mfx.hpp/.cpp` | IntelGen8MfxTest (dword-exact commands, every slot of the buffer commands, a frame and a field picture, refusals that write nothing, a full writer) | complete |
| 13.2 AVC decode, phantom slice | `IntelGen8MfxAvc.hpp/.cpp` | IntelGen8MfxAvcTest (every command dword by dword, frame / field / MBAFF positions, the phantom slice, the whole picture's order and slot filling, refusals, a full writer) | complete; used by the H.264 decode session (`IntelGen8AvcDecoder`) |
| 13.3 VC-1, JPEG, VP8 decode | `IntelGen8MfxCodecs.hpp/.cpp` | IntelGen8MfxCodecsTest (every command, the VC-1 header parser with truncations and bit flips, bitplanes, whole pictures, refusals) | complete as builders; used by `IntelGen8Vc1Decoder`, `IntelGen8JpegDecoder` and `IntelGen8Vp8Decoder` |
| 13.4 AVC encode (PAK) | `IntelGen8MfxPak.hpp/.cpp` | IntelGen8MfxPakTest (FQM, PAK_INSERT, PAK object, vector expansion, picture and slice batches, refusals, a full writer) | complete; used by the H.264 encode session of I5 (JPEG and VP8 encode have no session: see the gaps) |
| 17.1 OA, OaMetrics companion | `IntelGen8Oa.hpp/.cpp`, `IntelGen8OaMetrics.hpp` (generated), `IntelGen8Gt::open_oa/read_oa/close_oa` | IntelGen8OaTest, IntelGen8GtTest | complete against the register and GPU models |
| 4, 14, 15.3 driver instance, 1 registration | `IntelGen8Instance.hpp/.cpp`, `IntelGen8Registration.cpp` | IntelGen8InstanceTest (every PCI match, factory refusals, start and stop on Broadwell and Cherryview with the command register given back, MSI and the three polling cases, an interrupt through the MSI line, the probe, suspend and resume including a power cut and a device gone at resume, eight start failures each leaving the function as found, the heartbeat thread resetting a hung engine) | complete against the GPU model |
| 7 step 3 firmware framebuffer, 12 display, 14.4 master register hand-over | `IntelGen8DisplayPart.hpp`, `IntelGen8Display.hpp/.cpp`, `IntelGen8Interrupts::hand_over_master`, `IntelGen8Gt::set_standalone_interrupts` | IntelGen8DisplayTest (DisplayLegacy's machine model: firmware planes on both platforms, the scan-out rule and bind, bring-up, the 14.4 handler through the GT's half, suspend and resume, stop, every refusal), IntelGen8InterruptsTest, IntelGen8InstanceTest (a fake part: order, interrupts, every display failure) | complete against the models; R2 open |
| Commands and Structures companions (packet layouts), Formats companion | `IntelGen8Packets.hpp`, `IntelGen8Formats.hpp` (generated by `generate_tables.py`), `IntelGen8Pack.hpp/.cpp` | IntelGen8PackTest (positions typed from the companions, every field kind, array elements, refusals that write nothing) | complete |
| 11 a frame of 3D work (G7, lower half) | `IntelGen8Frame.hpp/.cpp` | IntelGen8FrameTest (EuIsa kernels for Broadwell and Cherryview run by `tests/FakeIntelGen8Render.hpp`: pixels and depth against values computed from the geometry; batch fields; refusals) | complete; used by the 3D device |
| 11, contract 4.3 the 3D device (G7, upper half) | `IntelGen8GraphicsPart.hpp`, `IntelGen8GraphicsDevice.hpp/.cpp`, `IntelGen8Instance::graphics_device` | IntelGen8GraphicsDeviceTest (the device on the GPU model with the 3D pipeline model behind the `render` hook: pixels read back through the device for clears, colours, depth, blending, two targets, instancing, indices, push constants, textures, sRGB; every refusal; a hang; suspend; three threads; present; out of memory at every allocation leaving nothing), IntelGen8InstanceTest (the offer through start, suspend, resume and stop) | complete against the models; reaches the system only through the RenderNode branch of contract 4.3 (integrator's) |
| 3D pipeline model for the frame and device tests | `tests/FakeIntelGen8Render.hpp` (its coverage and what fails the run listed at its top; InstanceID counted from 0 without the start instance, an assumption) | IntelGen8FrameTest | |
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
| 3D device: what is not offered | Refused with Unsupported and its DeviceInfo bit left clear: lines and points, mipmapped, layered, cube, volume and multisampled images, sampled depth images and stencil, render targets other than B8G8R8A8/R8G8B8A8 (UNORM and sRGB) and D32 depth, vertex formats other than 32-bit float/int and Unorm8x4, null vertex buffers (kFeature3NullVertexBuffers), dual-source blending and logic ops, depth bias, fill modes, clip distances, alpha to coverage, geometry and tessellation stages, compute, storage buffers and images, stream output, queries, copy and resolve commands, texture views, comparison samplers, anisotropy and sampler reductions. Only viewport and scissor 0 are used (without kFeature2Viewports no shader selects another). Each is more frame-encoder and device work (section 11) that wave 2 did not get to; none needs anything outside the unit. |
| 3D device: one frame per pass, CPU waits | Each render pass is its own frame, submitted and waited for inside `submit` (the frame memory is reused; the encoder puts no cache flush between passes). Correct, but the CPU waits for the GPU at every pass; a ring of frames with fences would overlap them. |
| 3D device: OpenGL derivative direction | `ShaderModuleDesc::tgsi_gl` sets only the provoking vertex (last vertex for OpenGL modules); the back end gives DDY in Direct3D's direction (y down) for every module. A GL program that uses DDY gets its sign flipped. Needs a back-end option (EuIsa unit): integration request R5. |
| 3D device: back-end allocation failures | The TGSI parser of the EuIsa back end (`gcn::parse_tgsi`, AMD/Gcn/TgsiParse.cpp) reports a failed allocation as a parse error, so `create_shader_module` says ShaderRefused for it, not OutOfMemory. Integration request R6. |
| 3D device on hardware and through the system | Tested only on the GPU model and the 3D pipeline model (`tests/FakeIntelGen8Render.hpp`, whose assumptions are listed at its top); the kernel's `RenderNode` does not yet look at `GpuNode::unit->graphics_device()` (contract 4.3, "Not wired"), so no program reaches this device until the integrator adds that branch. |
| Display: one sideband for GT and display (Cherryview) | 6.5's doorbell is shared by the GT's Punit/CCK accesses and the display's DPIO/Punit accesses. `IntelDisplayLegacyDisplayDevice` builds its own `Sideband` (no way to pass one in), and `IntelGen8Gt` uses its own when `Gen8GtPlatform::sideband` is null, so on Cherryview two locks guard one doorbell: an exchange of one can be overwritten by the other's. Integration request R2. |
| Display: scan-out size | One contiguous 3840x2160 XRGB buffer (33 MB) is bound at start (DisplayLegacy asks the host for one buffer for every mode); a 4096-wide HDMI mode or a desktop wider than that across several pipes is refused by the device (NoScanout). |
| Display: firmware range kept after takeover | 7 step 3 keeps the firmware's framebuffer range; once the display shows its own buffer the range stays reserved in the GGTT (IntelMemGgtt has no way to turn a reservation back into free space), a few MB of GGTT address space. |
| Display after a full GT reset | DisplayLegacy 14.1 says a GT reset leaves the G4x-and-later display as it was; the instance does not call the display after K4's recovery. |
| Display on hardware | Tested on DisplayLegacy's machine model (a Broadwell ULT with a DisplayPort monitor on DDI B; a Cherryview without a monitor) and with a fake part in the instance; never on a Broadwell or Cherryview. |
| H.264 encode: the CPU stands in for the VME | The document gives no VME kernels (they are GPU programs shipped with the media drivers), so the motion search and mode decision run on the CPU (Intra16x16 and P_L0_16x16 only: no Intra4x4/8x8, no sub-partitions, no B pictures, no CABAC; `b_frames` is ignored). The stream is valid Constrained Baseline; it is larger than one a VME kernel would give for detailed pictures. |
| H.264 encode: PAK object fields | 13.4 names MFC_AVC_PAK_OBJECT's dwords without the meaning of the VME-type dword (3) and the mode dwords (7 to 9). The layout used (DW3: MbType in bits 12:8, intra bit 13, CbpDc 19:17, MV format 22:20; Intra16x16 MbType 1 + mode; luma modes as nibbles in DW7 and DW8; DW9 the chroma mode with availability flags left 0x60, top 0x10, top-right 0x08, top-left 0x04; inter MbType 1 for P_L0_16x16) was taken from the vaapi driver's encoder in the reference tree as facts, not copied. Whether the inter MbType numbering is the PAK's (B_L0_16x16 numbering or P numbering) is the least certain of these; the model only checks what the unit writes. |
| H.264 encode: IMG, slice and tail values | The IMG encode dwords' conformance limits (InterMbMaxSz 0xBB8, IntraMbMaxSz 0xEE8), DW10 0x8C000000, DW11 0x00010000, the slice state's rate-control defaults (stable tolerance 4, QP modifiers 6, grow and shrink 6 and 4, correction {1,1,3,3,5,5}) and the 40-bit zero tail insert with skip 2 are vaapi's values; the document gives the fields but not what to write. |
| H.264 encode: overflow detection | A picture too large for the coded buffer is recognised by MFC_BITSTREAM_BYTECOUNT_FRAME exceeding the buffer; the PAK's own overflow status bits (MFC_IMAGE_STATUS_CONTROL, PRM Volume 8) are stored but not read, as 13.5 does not give their layout. |
| JPEG and VP8 encode | The PAK's JPEG and VP8 encode modes are not in 13.4 (it gives only the AVC sequence) and the VP8 encode status registers of 13.5 have no command sequence to go with them; the device does not announce either. Implementable only from a fuller PRM. |
| VC-1 interlaced sequences on the engine | A sequence with INTERLACE set is decoded on the CPU: `vc1::Core` (src/Hardware/VideoCodec/Software/Vc1Syntax.cpp, not this unit's) reads an interlaced picture's header for an offload only as far as UVSAMP and hands over none of its bit planes, so MFD_VC1_LONG_PIC_STATE's field fields (FCM, second field, reference polarity and count, distances, 4MV switch, the 2MV/4MV block-pattern and macroblock-mode tables, FIELDTX and FORWARDMB planes, the second direct-MV buffer of 13.3 rule 3) cannot be filled, and a sequence cannot move between CPU and engine in the middle. Needs the CPU decoder to describe interlaced pictures fully to an offload (integration request R3). |
| VC-1 skipped pictures | 13.3 rule 2 says vaapi decodes a skipped picture on the engine with every bit-plane nibble 2; the session copies the reference's surface instead (the result is the same: a skipped picture repeats its reference), so the engine is not given a unit with no macroblock data. The builder's `skipped` path stays tested by IntelGen8MfxCodecsTest. |
| VC-1 multi-slice progressive pictures | The session handles any number of units per picture (each slice by its first row and first macroblock, the model checks them), but the test data has slices only in interlaced streams, which go to the CPU; a progressive Advanced profile stream with slices has not been run through the model. |
| H.264 session: scaling list order | 13.2 does not say zig-zag or raster. The session sends the effective lists in raster order (`ParameterSets::effective_scaling`), the order VA-API's H.264 matrix buffer carries (FFmpeg and GStreamer convert to raster for it) and the order the Gen9 path of this OS sends; not checked on hardware. |
| H.264 session: picture IDs and frame stores | 13.2 says DW1 = 0 enables picture-ID remapping and gives one 16-bit ID per slot, not what the IDs are. The session numbers each reference by its DPB slot (stable while the picture is in the buffer, so a co-located picture's references keep their IDs) and fills the frame stores with the pictures marked for reference in slot order, the current frame added for a second field. |
| H.264 session: direct-MV buffer of field pictures | The document gives one W x H x 128 buffer per picture; the session gives both fields of a frame the same buffer. Whether the engine needs a separate bottom-field buffer when direct_8x8_inference is 0 is not in the document (open: the reference driver keeps a second one in that case). |
| H.264 session: non-existing frames | 8.2.5.2 leaves their samples open; the session copies the previous reference's surface and direct-MV buffer (as the CPU decoder copies samples and motion), or writes grey samples and a zeroed direct-MV buffer when there is none. What the engine makes of a zeroed direct-MV buffer is not in the document. |
| H.264 session: FMO and 4:2:2 | 13.2's commands carry no slice group map and MFX_AVC_IMG_STATE takes chroma_format_idc 0 or 1: a picture with several slice groups is refused by the session (grey, counted) and 4:2:2 / 4:4:4 streams are refused when configured (the parser takes neither). |
| Video picture timeout | 13.1 gives no time limit for a picture; a session waits 1 s (`Gen8VideoEngineSession::kPictureTimeoutUs`) and then leaves the picture grey; the request is left to the GT's hang check (15.4), which resets the engine and cancels the context's requests. |
| MFD_ERROR_STATUS | 13.5 names the register "decode error flags" without its bits (PRM Volume 8); the session counts a picture whose stored value is not 0 as an error report (statistics().errors) and keeps the picture the engine concealed. |
| MPEG-2 limits of the session | MFD_MPEG2_BSD_OBJECT counts at most 255 macroblocks (13.3) and an MPEG-2 slice stays in one row, so the device takes pictures up to 255 macroblocks wide (4080 pixels) and 256 high; MPEG-1 sequences (slices may span rows) and chroma formats other than 4:2:0 are decoded by the CPU decoder. |
| Video during suspend | 15.3 does not say what happens to codec work; a picture in progress finishes before the GT suspends, and pictures handed to the session while suspended are refused (left grey; a new sequence goes to the CPU). |
| AVC phantom slice fields | 13.2 asks for a phantom slice after a picture that does not reach its end but does not give its type or QP; the unit writes slice state dwords 1 to 4 as 0 (a P slice at QP 0 with no references) and the first slice position in dword 5, and a BSD object of zeros. |
| AVC weighted prediction indicator | 13.2 does not list the indicator of MFX_AVC_SLICE_STATE dword 3 bits 31:30; the unit leaves it 0 and carries the weights in MFX_AVC_WEIGHTOFFSET_STATE. |
| AVC scaling lists and empty slots | The lists are written in the order the caller gives (13.2 does not say zig-zag or raster); empty reference slots get the first used reference (or the output), empty direct-MV slots the current picture's buffer, so no slot points at unmapped memory. |
| AVC MBAFF positions | 13.2 gives positions in macroblocks; for MBAFF the unit takes row = (first / width) x 2 and column = first % width, and the last slice's next row as height / (1 + field), as the vaapi driver does (fact taken from the reference, not the document). |
| VC-1 output, field rows and bitplanes | The document does not say which output a VC-1 picture uses, the height of a field-interlaced picture, or the nibble order of the bitplane buffer; the unit follows the vaapi driver: post-deblocking output when the loop filter is on and the picture is not skipped, the field's macroblock rows, and an even macroblock in the low nibble of each destination byte. |
| VP8 output and reference slots | 13.3 does not say when VP8 uses the post-deblocking output; the unit uses it unless every used segment's filter level is 0. The last, golden and alternate references go to slots 0, 1 and 2. |
| JPEG input formats and sizes in blocks | 13.3 gives MFX_JPEG_PIC_STATE's input chroma format and the size in blocks without their values. The unit takes vaapi's: 0 4:0:0, 1 4:2:0, 2 4:2:2 horizontal (2 luma blocks), 3 4:4:4, 4 4:1:1, 5 4:2:2 vertical (2 luma blocks), 6 4:2:2 horizontal (4 luma blocks), 7 4:2:2 vertical (4 luma blocks); the width and height in blocks as ceil(size / 8) for 4:0:0, 4:4:4 and the vertical 2-block layout, ceil(width / 32) x 4 for 4:1:1, ceil(size / 16) x 2 otherwise. Other samplings go to the CPU. |
| JPEG surface and table IDs | The document does not give the three-plane surface's alignment or how scan components map to the two Huffman table IDs. The unit uses a 128-byte pitch and 32-row plane offsets (Y tiles), the chroma planes after the luma, table ID 0 for component 0 and 1 for components 1 and 2 (a file whose Cb and Cr use different tables goes to the CPU), and passes the entropy-coded data raw. |
| JPEG output and failures | The engine's planes are converted to full-range I420 (JFIF); 4:2:2, 4:4:4 and 4:1:1 chroma is brought to 4:2:0 by averaging the samples over each 2 x 2 square of the picture (the unit's choice). A picture that fails on the engine is decoded by JpegDecoder instead (each JPEG stands alone), so the caller still gets it; that is counted in `pictures_failed()`, not as an error. |
| VP8 dequantisation values | 13.3 says MFX_VP8_PIC_STATE carries "the quantiser indices per segment", but the fields are named QuantizerValue and 9 bits wide. The unit writes the dequantisation factors (RFC 6386 14.1, as vaapi and the CPU decoder compute them: Y2 DC x 2, Y2 AC x 155 / 100 with a minimum of 8, UV DC at most 132). |
| VP8 boolean decoder hand-over | 13.3 names the BSD object's partition-0 count, range and value without saying how they relate to the offset. The unit takes vaapi's reading: the offset is the byte holding the decoder's next bit, the count (and the first-macroblock bit offset, DW1 bits 2:0) the bits of that byte already taken (0 to 7), the value the decoder's 8-bit window; every size is one more than the bytes (vaapi and the Intel Media Driver). The Intel Media Driver gives the count as 8 where this unit gives 0 with the next byte; which the engine expects is unchecked (no hardware). |
| VP8 coefficient probabilities and segmentation map | The document names the coefficient probability buffer and the segmentation map without their layouts. The unit writes the probabilities as the 1056 bytes of RFC 6386 13.4's [type][band][context][token] order (vaapi's probability buffer), and sizes the map by 13.1's scratch table; it clears the map on a key frame that codes none, since every macroblock is then in segment 0 (as in the CPU decoder). |
| VP8 failures | A frame that fails on the engine (memory, a hang, the device suspended) gives no picture; the frames that predict from it fail too until the next key frame (the stream cannot be handed to the CPU decoder in the middle). |
| JPEG quantisation order and input | The QM tables are written in raster order from the stream's zig-zag order (vaapi); the scan data is passed raw (the indirect object is the entropy-coded segment). |
| AVC encode FQM | 13.4 names MFX_FQM_STATE without the values; the unit writes 65536 / qm at the transposed position (vaapi), saturating 65536 to 0xffff, and refuses a zero entry. |
| AVC encode slice batch start | The picture batch chains the slice batch with MI_BATCH_BUFFER_START bits 8 (PPGTT) and 22 (second level, from the Commands companion), so the picture batch continues with the flush and the status store after MI_BATCH_BUFFER_END; vaapi sets bit 8 only. |
| AVC encode: frames only, fixed CBP | 13.4 gives the PAK sequence for frame pictures only; field and MBAFF encode are refused. MFC_AVC_PAK_OBJECT dword 5 (coded block patterns) is 0x000f000f and dword 11 is 0, as the vaapi driver writes them, since the document gives no values. The motion vectors are expanded from 4x4 blocks 0, 4, 8 and 12 per partition shape (vaapi). |
| MPEG-2 next-slice position of the last slice | 13.3 gives DW4 as "next slice's row and column" without the last slice's value; the unit gives the picture end (the row after the last macroblock row of the picture or field, column 0), as 13.2 says for AVC. Field pictures count rows of the field ((height + 1) / 2 macroblock rows). |
| MPEG-2 references in the buffer state | 13.3 does not say which of the 16 reference slots MPEG-2 reads. The session fills slots 0 and 1 for the top-field selects (a P picture: its forward reference; a B picture: forward, backward) and, when the picture may predict by field (frame_pred_frame_dct 0), slots 2 and 3 for the bottom-field selects; a P second field puts its own frame (whose first field is decoded) first in the pair of that field's parity. This is the arrangement of the tree's Gen9.5 MPEG-2 session (`src/Hardware/VideoCodec/Intel/IntelMpeg2Session.cpp`, written after vaapi's gen8_mfd.c), not the document's. `gen8_mfx_mpeg2_picture` repeats the last given slot into every empty one, so no slot points at an unmapped address. |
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
| Firmware framebuffer's GGTT range | 7 step 3 keeps the firmware's scan-out range: the display part reads it from the primary planes before the GT starts (`gen8_read_firmware_scanout`). The planes are read at DisplayLegacy's addresses with no power well requested: a pipe B/C plane behind Broadwell's power well 2 or a Cherryview pipe whose well the firmware turned off reads 0 and counts as dark (correct when the firmware lit it, since its well is then on). Several lit planes are kept as one range from the lowest start to the highest end. Without a display part (no factory) the range is whatever `gt_options()` says. |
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

### R2: a shared IOSF sideband for the DisplayLegacy display device
- File: src/Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDisplayDevice.hpp/.cpp (`DisplayDeviceConfig`,
  the `sideband_` member)
- Change: an optional `Sideband* sideband` in `DisplayDeviceConfig`; when set, the device's `DisplayIo` uses it instead of its own
  `sideband_`.
- Why: docs/Hardware/Intel/Gen8Broadwell.md 6.5 ("Accesses must be serialised with a lock"): the Cherryview GT (Punit frequency, CCK
  clocks) and the display (DPIO, display power wells) use one doorbell; two `Sideband` objects mean two locks. With it the instance
  makes one `Sideband`, passes it to `Gen8GtPlatform::sideband` and to the display.
- Without it: Cherryview GT and display sideband exchanges are serialised only by the hardware busy bit; a frequency change during a
  DPIO access can lose one of the two. Broadwell has no sideband and is not affected.

### R3: interlaced VC-1 pictures described to an offload
- File: src/Hardware/VideoCodec/Software/Vc1Syntax.cpp and Vc1Core.hpp (`Core::finish_picture`, `OffloadPicture`, the header reading for
  an offloaded interlaced picture)
- Change: when an offload accepts an interlaced sequence, read each interlaced picture's (and each field's) header in full as for the
  CPU path, and give the offload the second field's header, the FIELDTX, FORWARDMB and other interlaced bit planes, and both fields'
  intensity compensation.
- Why: docs/Hardware/Intel/Gen8Broadwell.md 13.3 (VC-1 field pictures, the second direct-MV buffer) and MFD_VC1_LONG_PIC_STATE's
  interlaced fields need what the header says; the engine parses only the macroblock layer.
- Without it: interlaced VC-1 sequences are decoded by the CPU decoder (correct pictures, no engine offload).

### R4: the RenderNode branch for a unit's 3D device (contract 4.3)
- File: src/Graphics/RenderNodeAccel.cpp / src/Graphics/RenderNode.hpp (`graphics::RenderNode::build_accelerated`)
- Change: the branch docs/Hardware/DriverArchitecture.md 4.3 describes: when a `GpuNode`'s `unit` offers `graphics_device()`, use that
  device (wrapped as the other accelerated devices are).
- Why: `IntelGen8Instance::graphics_device()` returns the unit's `IntelGen8GraphicsDevice` while the GT runs; nothing else reaches it.
- Without it: the unit's 3D device works in its host tests only; programs on a Broadwell or Cherryview machine render through the
  software device.

### R5: an OpenGL derivative direction for the EuIsa shader back end
- File: src/Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp (`gpu::ShaderOptions`) and
  src/Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuShaderBackend.cpp (the DDY lowering)
- Change: a field `bool gl_derivatives = false;` in `gpu::ShaderOptions`; when it is set, `IntelEuShaderBackend` negates the result of
  TGSI DDY (and DDY_FINE / DDY_COARSE), so the y derivative is taken in OpenGL's window direction (y up).
- Why: `ShaderModuleDesc::tgsi_gl` modules expect GL's direction; the unit can only pass the option to the back end
  (`IntelGen8GraphicsDevice::compile`), it cannot change the generated code.
- Without it: GL fragment programs that use DDY get the opposite sign; everything else is unaffected. IntelGen8GraphicsDeviceTest
  does not use DDY.

### R6: allocation failures of the TGSI parser reported as such
- File: src/Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.cpp / TgsiParse.hpp (`gcn::parse_tgsi`) and
  src/Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuShaderBackend.cpp (where it maps the parser's result to `gpu::ShaderError`)
- Change: the parser reports a failed allocation with a distinct result (for example an `out_of_memory` flag in its error), and the
  EuIsa back end returns `gpu::ShaderError::OutOfMemory` for it instead of a parse error.
- Why: `IntelGen8GraphicsDevice::create_shader_module` maps `ShaderError::OutOfMemory` to `Gen8GdFailure::OutOfMemory`; today the
  parser's allocation failure arrives as a parse error and the device says ShaderRefused.
- Without it: an out-of-memory during shader parsing is reported as a refused shader; nothing is leaked (IntelGen8GraphicsDeviceTest
  `test_out_of_memory` fails every allocation and checks that nothing is left).

## How to check

```bash
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell --clean
```

compiles the unit with the x86-64 kernel flags and runs its host tests under ASan and UBSan (last run, wave 2 series pass 4:
`compile x86_64: ok (47 sources, 0 warnings)`, thirty-seven tests passed). One test by name:

```bash
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell --test IntelGen8IdentityTest
```

Tests: IntelGen8TablesTest, IntelGen8IdentityTest, IntelGen8GtSetupTest, IntelGen8RequestsTest, IntelGen8RenderStateTest,
IntelGen8MemoryTest, IntelGen8AccessTest (threads: the aperture exclusion), IntelGen8ContextsTest (threads: the tag pool),
IntelGen8ContextImageTest, IntelGen8InterruptsTest (threads: the fast routine against the deferred half), IntelGen8PowerTest,
IntelGen8DrawTest, IntelGen8BlitterTest, IntelGen8SchedulerTest (threads: submitters against a GPU thread), IntelGen8VeboxTest,
IntelGen8ResetTest, IntelGen8PciTest, IntelGen8GtTest, IntelGen8InstanceTest, IntelGen8I915Test, IntelGen8VgpuTest (threads: three
announcers on one PVINFO page), IntelGen8VideoStatusTest, IntelGen8OaTest, IntelGen8MfxTest, IntelGen8MfxAvcTest, IntelGen8MfxCodecsTest,
IntelGen8MfxPakTest, IntelGen8DisplayTest, IntelGen8VideoTest (threads: two decoding sessions and a third making and dropping
sessions), IntelGen8AvcTest, IntelGen8Vc1Test, IntelGen8JpegTest, IntelGen8Vp8Test, IntelGen8AvcEncodeTest, IntelGen8PackTest, IntelGen8FrameTest
(EuIsa kernels on the 3D pipeline model; it lists the EuIsa sources with `TgsiParse.cpp` and `SoftFloat.cpp`), IntelGen8GraphicsDeviceTest
(the 3D device on the GPU model and the 3D pipeline model; threads: three submitters on one device; about four minutes under ASan). The four
threaded tests were also built with `-fsanitize=thread` by hand (the test-command sources from `scripts/driver_units.py`) and pass
without a report; IntelGen8VgpuTest was built the same way (test, `IntelGen8Vgpu.cpp`, `tests/HostThreads.cpp`) and passes without a
report. IntelGen8GraphicsDeviceTest was built the same way with `-fsanitize=thread` (review after pass 4) and passes without a report. The test lines name the memory-and-submission sources and `IntelDisplayLegacySideband.cpp` explicitly instead of
`@needs`, because the DisplayLegacy unit's display device needs shared sources (EDID, DPCD, FramebufferGpu) that no host test links. Every `@unit` test line also names `src/Hardware/Bus/Pci/PciMsi.cpp`, which `IntelGen8Pci.cpp` links against (the kernel image already has it).

