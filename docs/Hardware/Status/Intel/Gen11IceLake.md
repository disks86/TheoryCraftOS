# Intel Gen11 graphics (Ice Lake, Elkhart Lake, Jasper Lake): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake` (manifest `Driver.unit`, name `IntelIcl`, namespace
`hardware::intel_icl`) is the wave 2 family unit for the Gen11 integrated GPU, written from
[docs/Hardware/Intel/Gen11IceLake.md](../../Intel/Gen11IceLake.md) and its companions. It is built on the wave 1 units
MemoryAndSubmission (`hardware::intel_mem`: forcewake, steering, GGTT, PPGTT, PAT, execlists, context images, interrupts, RC6/RPS, reset,
the GT bring-up order), DisplaySkylakeAndLater (`hardware::intel_display_skl`, display version 11), GuCHuC (`hardware::intel_uc`) and
ExecutionUnitIsa (`hardware::intel_eu`); it adds what is particular to Gen11: identification, fuses and topology, the Gen11 workaround,
whitelist and MOCS tables, the Gen11 values of every sequence, the user-space facing rules, and the registration of the PCI devices.
It is built for the x86-64 image only (`arch: x86_64`: the parts are integrated in x86 processors). **It has never run on hardware**:
QEMU has no Intel GPU model and everything is checked on the host against register models written from the document.

State: after the six implementation passes of wave 2, an independent review, review pass 1 (display) and continuation pass 2
(GuC/HuC, the shader backend; see the paragraph after the next one). The first review fixed `IntelIclInstance::fail()`,
which destroyed the GT before detaching the interrupt line and so detached with a null context (the line stayed attached with a
dangling context when a start failed after the MSI attach); IntelIclInstanceTest now covers that path. The checklist below is the plan in bring-up order; ticked items are implemented and tested.
Done so far: identification, the generated register header, fuses and topology, default steering, the R_PWR_CLK_STATE values,
the PAT check, the workaround/whitelist/MOCS tables with their verification, the pixel-pipe hashing and the L3/URB rules (pass 1);
bus resources and stolen memory, the 39-bit DMA rule, GGTT, PPGTT, TLB invalidation and the GTT workarounds, forcewake with the
fused-off wells left out, the PCODE commands, the clocks, the interrupt tree and its handler, RC6, RPS and the ring frequency table
(pass 2); the engine enable sequence, context images, descriptors and software IDs, ELSQ submission, CSB processing, the request
emitter, the default image and context repair, preemption with its timeout, the unit's scheduler with fences and the heartbeat, the
engine reset with the SFC interlock and the full GT reset (pass 3); the PCI function (BAR sizing, decoding, MSI with polling as the
fallback), the whole GT bring-up of 7.1 from fuses to the default images (`IntelIclGt` over `IntelMemGt`), the sanitising reset, the
firmware framebuffer's GGTT range, kernel requests on every engine, the interrupt-driven thread half, suspend/resume, the full GT reset
with its re-initialisation, the driver instance with `probe()`, and the registration (pass 4); the generated access-type table with
the check of every register write, the generated command, structure, video-command and blitter tables, the blitter encoders and copy
and fill planner, the 11.4 context initialisation batch, the 11.5 draw rules, the 11.7 compute limits and the i915 device facts with
the SSEU parameter (pass 5); the video engines (engine list, SFC rule and lock status, relative MMIO, status registers and their
decoders, the frame prolog/epilog, the per-codec command order checker, every HCP scratch size, the row-store cache and the
scalable-decode rules) and the OA unit (metric-set checks and batches, the context image slots, a whole stream on the register model)
(pass 6). Not done when the passes ran out: timeslicing (rest of I8), firmware (L), display (M) and
`graphics_device()`/`shader_backend()` (R3); these are remaining work, not gaps. K4 is an open gap (below).

Wave 2 review pass 1 (after the review's defect list): the display is wired (items M and L2). `IntelIclDisplay` is the
`IIntelDisplaySklHost` of the display unit: the scan-out (a 256 KiB aligned, mappable GGTT range bound to a DMA buffer, drawn through
the aperture, write-combined where the mapper allows), FBC's stolen memory (a range allocator over the usable stolen pages), the GT
side of the shared master interrupt (`IGtInterrupts` hands the GT bits back to `IntelIclGt`), the interrupt routine carried by the GT's
message line (the GT's thread half calls the display's routine and service), service requests; it builds the device configuration
(identify, the PCH from the ISA bridge, the OpRegion at ASLS, the VBT from it, DMC firmware) and the instance starts it after the GT,
offers `display()`/`panel()`, suspends it before the GT and resumes it after.

Continuation pass 2: the GuC and HuC (L1) through the GuCHuC unit (`IntelIclUc`, `IntelIclUcGgtt`, `IntelIclUcForcewake`): not loaded
unless `IclGtOptions::uc.load` asks for it (the reference's Gen11 default); then loaded after GT step 13 with the Gen11 values (the
platform, the GGTT floor, the engine list with the register lists the GuC restores, the golden contexts from the default images),
interrupts routed from the GT's tree, suspend/resume, reload after a full GT reset, the GuC's reset requests turned into the GT's full
reset, HUC_STATUS for the i915 facts; a GuC that is missing or does not boot leaves the GT on execlists with nothing kept. And the
instance's `shader_backend()` (half of R3): the ExecutionUnitIsa unit's EU compiler for the device's platform and stepping. Still not
done: timeslicing (rest of I8) and `graphics_device()` (rest of R3). K4 is an open gap.

Implementation pass 1 after the second review: the unit compiled again (`IntelIclGt.cpp` used `intel_mem::err` without including
`IntelMemUapi.hpp`); the review's display, GuC/HuC and DMC defects were already done by review pass 1 and continuation pass 2 (items M,
L1, L2 above); timeslicing and priorities (rest of I8) are done. Remaining: `graphics_device()` (rest of R3). K4 is an open gap.

Implementation pass 2 after the second review: the first layer of `graphics_device()` (R3): the Gen11 3D state encoders
(`IntelIcl3d.hpp/.cpp`, IntelIcl3dTest) over the generated tables: the URB plan of 11.2 and its packets (push-constant allocation, VS
entries, the disabled stages at the first valid chunk), 3DSTATE_VS, the disabled HS/TE/DS/GS/STREAMOUT, SBE and SBE_SWIZ (constant
interpolation, inputs without a VS output read 0000), PS, PS_EXTRA and WM, CLIP, SF and RASTER, SF_CLIP/CC viewports with the guard
band, scissors (clamped, empty as min > max), BLEND_STATE, COLOR_CALC_STATE and the PS_BLEND/pointer packets, the depth buffer
(D32Float Y-tiled or the null surface) with HiZ/stencil/clear params and WM_DEPTH_STENCIL, RENDER_SURFACE_STATE and binding table
entries, the constant packets with the binding table pointers through Wa_1604061319, SAMPLER_STATE and border colours, vertex
buffers, vertex elements with VF_INSTANCING, VF_SGVS, the index buffer, VF_TOPOLOGY and 3DPRIMITIVE, and the "set once" packets; each
checks its input and writes all or nothing. The surface format numbers are generated from the Gen9 format table
(`generate_formats.py`, `IntelIclFormats.hpp`, 241 formats with sampling/filtering/render/blend/vertex capabilities). Remaining: the
device itself (`IntelIclGraphicsDevice` over these encoders, a host interface for job memory in the PPGTT and runs on the render
engine, the clear program, the instance's `graphics_device()`, and a device test against a model of the command stream). K4 is an
open gap.

Implementation pass 3 after the second review: `graphics_device()` (rest of R3). `IntelIclGraphicsDevice` (graphics::IGraphicsDevice)
runs on the render engine's kernel context: `IntelIclGt::ppgtt()` gives the address space every kernel context shares; the device maps
its job memory (surface state, dynamic state and the batch) and an instruction heap at fixed addresses and its resources from a page
range allocator (`IclGdAddressRange`) above 8 GiB, each job a user batch on RCS0 (caches and TLB invalidated before it, flushed after
it) that is waited for. Buffers; linear B8G8R8A8/R8G8B8A8 colour images with a full mip chain in the Gen9 11.2 layout (read and written
by level); Y-tiled D32Float depth targets; TGSI vertex and fragment modules compiled by the EU backend into the heap (64-byte aligned,
with its prefetch padding), a fragment program compiled again for a pipeline with another target count; pipelines with vertex
elements, the VertexID/InstanceID element, the SBE map from the vertex outputs' VUE slots, raster, depth, per-target blending and scratch
space; the CommandRecorder replay (passes of up to 8 colour targets and a depth target, the clear as a covering triangle with the clear
program, pipelines, vertex and index buffers, push constants, textures with their samplers and border colours, viewports, scissors,
topology, draws and indexed draws with instancing), each job opening with `emit_context_init` and every draw writing its full state;
present through `display()`. What the device does not offer is refused, never ignored (see the open gaps). The instance creates it
after the compiler and offers it while the GT runs; IntelIclGraphicsDeviceTest drives it on the adapter model and reads the batch back
as a command stream (the initialisation, the clear and the draw, the addresses resolved through the PPGTT to the resources, the end), with
the failure paths. K4 is an open gap; nothing else is left.

## Checklist

Section numbers are those of the hardware document. An item is ticked only when the document's behaviour for it is implemented in full
and covered by a host test (exact register values and order, every timeout, all-ones devices, failure paths).

### A. Identification and bus resources (1, 4)

- [x] A1 PCI device table: the 15 Ice Lake, 6 Elkhart Lake and 5 Jasper Lake IDs with platform, GT level, design topology, L3 banks,
      port F, and the media driver's L3 size and EU limit; lookup by ID; the `PciMatch` list for the registry (vendor 0x8086, class
      0x03 any subclass).
- [x] A2 Revisions and steppings (Ice Lake 7 = D0, below pre-production; Elkhart/Jasper 0 = A0, 1 = B0) and the per-platform facts of
      the "differences" table (engines, PPGTT width, maximum subslices, ports, PLLs, maximum CD clock, repacking, Wa_1607087056
      steppings, GuC/HuC/DMC firmware names).
- [x] A3 BAR layout (BAR 0 16 MiB: MMIO in the lower 8 MiB, GGTT entries in the upper 8 MiB; BAR 2 aperture), GMCH control and BDSM
      through `IntelMemStolen`; the 39-bit DMA limit checked on every address handed to the GPU.
- [x] A4 MSI: one message line from `allocate_message_line()`, programmed through the PCI capability (`IntelIclMsi`, x86 address
      0xFEE00000 with the boot core's 8-bit destination), attached as an edge; polling when no lines, no message line, no MSI
      capability, no addressable core or a refused attach. BAR sizing (`pci_memory_bar_size`, decoding off meanwhile, the BAR restored),
      memory decoding and bus mastering, the command register restored on stop or a failed start, the DMA claim.

### B. Generated tables (companions)

- [x] B1 `generate_registers.py`: `IntelIclRegisters.hpp` from Gen11IceLake.Registers.md (every register with a fixed offset, the
      per-engine offsets, the parameterised registers of the form `base + n * stride`, plain bit and bit-range fields and hex values,
      the genxml register fields), plus a table of offset, MCR and forcewake domain checked against the forcewake range table of 6.1.
- [x] B2 RegisterAccess companion: `generate_register_access.py` writes `IntelIclRegisterAccess.hpp` (2822 offsets of the 1066 PRM
      rows, engine-relative ones expanded for RCS, BCS, VCS0, VCS2, VECS0; masked, read-only, write-only, lock, double-buffered and
      write-clear flags, read-only bits, reset values of the bits with a printed default). IntelIclRegisterAccessTest checks every MMIO
      write of a full bring-up with requests on every engine (Ice Lake and Elkhart Lake), the three workaround lists (masked row = masked
      register, no read-only register or bits) and the 11.4 register values: no write to a read-only register, a masked register always
      written with enable bits and no value bit without its enable.
- [x] B3 `generate_commands.py` writes `IntelIclCommands.hpp` from the Commands (143), VideoCommands (87), Structures (53, 12
      enumerations) and Blitter (25 XY_* commands) companions: headers, length bias, fixed lengths, engines, every field as
      dword/bit/width, enum values, groups, the nonzero MOCS fields; the headers are checked against the opcode fields while generating.
      `IntelIclCommandField.hpp` puts and gets fields bounds-checked; IntelIclCommandsTest compares document facts, intel_mem's encoders
      and the tables, with truncation and bit-flip cases.

### C. Access patterns (6)

- [x] C1 Forcewake on Gen11 through `IntelMemForcewake`/`IntelMemUncore` with the wells of fused-off engines left out (6.1 last rule);
      reset at load and resume; the lost-acknowledge fallback exercised.
- [x] C2 Default MCR steering value (6.2 rule 1: slice 0, lowest enabled subslice) and the L3-bank steering condition (rule 3).
- [x] C3 PCODE commands of 6.4 through `IntelMemPcode`, including "request until acknowledged" for command 0x07.

### D. Fuses and topology (7.3)

- [x] D1 Engines from `GT_VEBOX_VDBOX_DISABLE` (Ice Lake VCS0, VCS2, VECS0; Elkhart/Jasper VCS0, VECS0), the SFC rule (even logical
      VDBOX index), engine bases and classes.
- [x] D2 Slice, subslice, EU and L3-bank masks (bits limited per platform), EU totals, pixel-pipe subslice counts, thread counts, L3 way
      size and URB size.
- [x] D3 `R_PWR_CLK_STATE` request values (15.4, the two-slices-of-four rule).
- [x] D4 Context image sizes (render 14 pages, other engines 2 pages).

### E. Clocks (7.2)

- [x] E1 Timestamp frequency from CTC_MODE / RPM_CONFIG0 / TIMESTAMP_OVERRIDE through `IntelMemClock`; CTX_TIMESTAMP period; measured
      once at start (18 item 10) and both values reported.

### F. Interrupts (14)

- [x] F1 Interrupt tree reset and enable with the Gen11 values (14.2) through `IntelMemInterrupts`; GU_MISC, PCU and display quadruples.
- [x] F2 The handler (14.3): fast routine, selector/identity decode, deferred dispatch per engine class and instance; polling mode.

### G. Memory (9)

- [x] G1 GGTT probe and clear with the firmware framebuffer kept (`IntelMemGgtt`), plain 64-bit stores, posting read.
- [x] G2 Private PAT (9.2) values checked against `IntelMemPat`'s Ice Lake table.
- [x] G3 PPGTT 4-level with the 36-bit limit on Elkhart/Jasper Lake; PAT index choice per cache level; no read-only entries.
- [x] G4 TLB invalidation registers per engine (9.3) and the GTT workarounds (`GTT_CACHE_EN` = 0, `L3_LRA_1_GPGPU`).

### H. Workarounds, whitelist, MOCS (16, 10.7, 9.4)

- [x] H1 GT workaround list (16.1) with the per-platform and per-stepping rows; applied with forcewake, verified by read-back with
      steering where needed.
- [x] H2 Render engine workaround list (16.2); other engines have none.
- [x] H3 Context workaround list (16.3) as an LRI block between two flushes; Elkhart/Jasper only rows; write-only rows not verified.
- [x] H4 Whitelist slots (10.7) per engine, unused slots on NOPID; slot encoding.
- [x] H5 MOCS control tables of every present engine and the L3 control table (9.4), unlisted indices as index 1.
- [x] H6 Verification (`(read ^ expected) & mask == 0`) of the GT, engine, whitelist, MOCS and L3 tables and of a saved context's
      values, with the failing registers reported (`WaReport`); calling it again after a reset belongs to J1/J2.

### I. Engines and submission (7.4, 10)

- [x] I1 Engine enable sequence (7.4) through `IntelMemExeclist` with the Gen11 values (MOCS first, skipped after a reset; CSB pointer
  read between the two writes; the render list and whitelist after; ESR read and returned).
- [x] I2 Context images (10.2) through `IntelMemContext` with the initial values of the table; CTX_TIMESTAMP zero; render size checked
      against CXT_SIZE.
- [x] I3 Context descriptors (10.3), software context IDs (11 bits, non-zero, unique per engine).
- [x] I4 ELSQ submission (10.4) with its rules (both elements written, no resubmission with an equal tail, wait for acknowledge).
- [x] I5 CSB processing (10.5) from the status page, pointer reset written twice.
- [x] I6 Request construction (10.6): batch start with arbitration, render and non-render breadcrumbs, flush and invalidate recipes.
- [x] I7 Default (golden) render image capture with restore inhibited, then the context workarounds in the first request.
- [x] I8 Preemption and timeslicing (10.8), preempt timeout leading to engine reset. `IntelIclEngine::preempt` (busy-wait flag in the
  status page, cleared on the acknowledge), the timeout and the reset it leads to (`IntelIclScheduler::check_hang`); and (implementation
  pass 1 after the second review) the policy in `IntelIclScheduler`: contexts carry a priority (`IntelIclContext::set_priority`) and their
  own fence timeline (`IntelIclContext::timeline()`, so requests of different contexts finish out of order); a waiting context of a
  higher priority preempts the running one at once; contexts of the running one's priority share the engine by a slice
  (`IclSchedulerConfig::timeslice_us`, intel_mem's `IntelMemTimeslicer`), round robin by the time each last reached element 0; a
  preempted or displaced context returns with force restore. IntelIclSchedulerTest covers priority preemption, a three-context round
  robin, a lone context that never gets a slice, and timeslicing off.
- [x] I9 The scheduler of the unit: requests per engine, a fence timeline per context, completion through the interrupt and polling
  (`service()` is what the interrupt's deferred work calls; `IntelIclGt` wires it to `IntelIclInterrupts`, pass 4).

### J. Reset and hangs (15.5, 10.8)

- [x] J1 Engine reset with the Gen11 SFC interlock (VDBOX with SFC access, VEBOX) and the twice-checked GDRST.
- [x] J2 Full GT reset and the re-initialisation after it: `IntelIclGt::reset_and_reinitialize` (the reset, every outstanding fence
  failed, each kernel context repaired from its default image, then PAT, GTT workarounds, GT workarounds, each engine's MOCS and 7.4
  start, L3 MOCS, interrupts, RC6 and RPS again); reached from `wait()` when an engine reset does not complete, or from an engine error
  whose recovery fails; a reset that fails stops the GT. `IntelIclScheduler::recover` resets an engine at once on its error interrupt.
- [x] J3 Hang detection by heartbeat, guilty context repair and resubmission.

### K. Power (15)

- [x] K1 RC6 with the Gen11 values (15.1), residency check, park mode.
- [x] K2 RPS: limits from RP_STATE_CAP / FREQ_INFO_REC, the evaluation-interval table converted with the measured timestamp frequency,
      control, limits, PMINTRMSK policy, the step algorithm.
- [x] K3 Ring frequency table through PCODE command 0x08.
- [ ] K4 Package temperature and power from the MCHBAR mirror (15.6) for the probe interface. **Open gap**: the document gives the
      register (0x145978) but not the layout of its temperature field; until it is known the probe reports the temperature as
      unavailable instead of a guessed value (see Open gaps).

### L. Firmware (8)

- [x] L1 GuC/HuC (`IntelIclUc`, continuation pass 2): not loaded by default (the reference's choice; `IclGtOptions::uc.load`); when
      wanted, `i915/icl_guc_70.1.1.bin` / `ehl_guc_70.1.1.bin` and the HuC 9.0.0 files through the GuCHuC unit (`intel_uc::UcGuc`) with
      the Gen11 registers (scratch 0x190240, doorbell 0x1901F0, interrupt enable 0x190038 / unmask 0x1900E8, HuC status 0xC1DC bit 0,
      GDRST bit 3), the GuC's GGTT memory above its 8 MiB floor (`IntelIclUcGgtt`, the GGTT reserved with the WOPCM size when the GuC
      is wanted), the engine list with each engine's register list (render rows of 16.2 with masked and steered flags, the 12 whitelist
      slots), golden contexts from the GT's default images, the GuC's interrupt bits from the Gen11 tree (class 4), suspend/resume,
      reload after a full GT reset, the GuC's reset requests carried out as the GT's full reset in the next `wait()`, HUC_STATUS for
      the i915 facts (`IntelIclGt::huc_status`). Missing files or a GuC that does not boot: the GT runs on execlists and keeps nothing
      of the attempt (IntelIclUcTest on the GuCHuC unit's GuC model; IntelIclGtTest test_uc on the board).
- [x] L2 DMC firmware (`i915/icl_dmc_ver1_09.bin`) read through the driver services' `IFirmwareSource` (`IntelIclDisplay::load_dmc`,
      not when DFSM fuses the DMC off) and handed to the display unit, which loads it and allows DC5/DC6 only with it; a missing file
      leaves the display running without DC states (IntelIclDisplayTest test_dmc, test_start).

### M. Display (12)

The display engine of version 11 is the display unit's (`hardware::intel_display_skl`, `needs:` DisplaySkylakeAndLater): M1 to M8 are
its sequences with the Gen11 values, implemented and tested there (tests/IntelDisplaySkl*Test.cpp); this unit supplies the host side
and the configuration (`IntelIclDisplay`), and IntelIclDisplayTest runs the whole start on the Ice Lake display model joined to the GT
board (one BAR 0, one master interrupt, the PCODE mailbox, the aperture, the OpRegion, the ISA bridge).

- [x] M1 Display core initialisation and shutdown (12.2) through `IntelDisplaySklDisplayDevice` for display version 11 (identify with
      the DFSM fuses, the PCH from the ISA bridge at class 06/01, the OpRegion and VBT); `stop()` unlinks from the GT, shuts the device
      down and frees the scan-out.
- [x] M2 Combo PHYs (12.3), including the Elkhart/Jasper port D selection and PHY C (display unit, from `DisplayInfo`).
- [x] M3 Power wells (12.5) (display unit).
- [x] M4 CD clock (12.4) with the PCODE handshake (display unit; the PCODE mailbox is shared with the GT: Readings of pass 2 (6)).
- [x] M5 Combo PLLs and their routing (12.6), Elkhart Lake B0 workaround (display unit).
- [x] M6 DDI on ports A/B with voltage swing tables; the firmware framebuffer taken over (display unit; the HDMI monitor on port B lit
      on the unit's scan-out in IntelIclDisplayTest).
- [x] M7 Hotplug (12.8): the display bit of GFX_MSTR_IRQ reaches the display's routine through the GT's thread half
      (`IntelIclGt::set_display`, `IIclDisplayLink`), the GT bits read on the way are deferred back to the GT, `request_service()`
      wakes the same thread half (IntelIclDisplayTest test_interrupts).
- [x] M8 Type-C ports and MG PHY/PLL (12.7) (display unit).
- [x] M9 The display upper interface: `display()` is the device's `FramebufferGpu` (with `IMonitorSource`), `panel()` its
      `IPanelOutput` when an eDP/DSI panel is driven; a display that does not start leaves the GT running and says why in `status()`.

### N. User-space facing rules (11, 17)

- [x] N1 Render context initialisation batch (11.4): `emit_context_init` (PIPELINE_SELECT, the L3 configuration between CS-stall flushes,
      the end-of-pipe sync, STATE_BASE_ADDRESS with every MOCS and size, the invalidate, the register LRI in the document's order,
      pixel-hash pointers and 3D_MODE for asymmetric pipes, the sample pattern, CPS / VF_SGVS_2 / POLY_STIPPLE_OFFSET, the drawing
      rectangle, the binding table pool with its CS stall); built whole before anything is written, every refusal leaves the writer as it
      was. Compute contexts get the GPGPU part only.
- [x] N2 Gen11 draw rules (11.5) as emitter helpers (`IntelIclDrawRules`): Wa_1604061319 constants before binding table pointers,
      Wa_1306463417 HS before a tessellated primitive, Wa_1606682166 sampler count, the render-target rebind flush, the CS stall after
      SO_DECL_LIST / LINE_STIPPLE, Wa_18022508906 stream-out ForceOn, Wa_14014097488 depth/stencil change in HiZ, the PIPE_CONTROL rules
      (bit 19 refused, TLB invalidate with CS stall, a lonely CS stall with stall at scoreboard), scissor alignment, Wa_1207137018,
      CCS_E not for R11G11B10_FLOAT.
- [x] N3 Pixel-pipe hashing (11.3): the 16 x 16 table, its SLICE_HASH_TABLE packing, 3DSTATE_SLICE_TABLE_STATE_POINTERS and
      3DSTATE_3D_MODE.
- [x] N4 L3 configuration value and URB size (11.2), push-constant URB start rule.
- [x] N5 Compute pipeline limits (11.7): scratch size encoding and buffer size, threads per group (56), MEDIA_VFE_STATE with the thread
      count rule, interface descriptor thread check, GPGPU_WALKER with execution masks and MEDIA_STATE_FLUSH, indirect dispatch loads.
- [x] N6 i915 device facts for GETPARAM and QUERY (17): `make_icl_i915_facts` fills `intel_mem::I915DeviceFacts` (ID, revision, the
      measured timestamp clock, topology, engines in uabi order with HEVC/SFC capabilities, regions); the SSEU parameter as an
      R_PWR_CLK_STATE value (`rpcs_for_sseu`, after intel_mem's gen 11 validation), the default and the OA configuration (`oa_sseu`).

### O. Blitter (11.8, Blitter companion)

- [x] O1 XY_SRC_COPY_BLT, XY_COLOR_BLT, XY_FAST_COPY_BLT, XY_SRC_COPY_CHROMA_BLT, XY_SETUP_BLT, XY_SETUP_MONO_PATTERN_SL_BLT,
      XY_SETUP_CLIP_BLT, XY_TEXT_BLT, XY_TEXT_IMMEDIATE_BLT, XY_FULL_MONO_PATTERN_BLT and XY_MONO_PAT_FIXED_BLT encoders with their
      rules (`IntelIclBlitter`); the other XY_* commands of the companion through the generic header builder (their layouts are not
      in the companion: open gap).
- [x] O2 BCS_SWCTRL for Tile-Y (between MI_FLUSH_DWs), the MI_FLUSH_DW discipline, Wa_1209644611, Tile-X through XY_SRC_COPY_BLT, the
      fast-copy rules of 5.6, 16384-row chunks with rebased addresses, overlap handling, fills through XY_COLOR_BLT.

### P. Video engines (13, Video companion)

- [x] P1 VCS/VECS engine list and SFC ownership; relative MMIO; status registers (`IntelIclVideo`, pass 6): `video_engines()` (VDBOXes
      in physical order, SFC on the VDBOX with SFC access and the VEBOX, VEBOX slices 2 on Ice Lake with 4 or more subslices, scalable
      decode with two VDBOXes), `check_sfc_user()`, `read_sfc_owner()` from VCS base + 0x890 / VECS base + 0x2014 (two claims are
      Invalid); `video_mmio()`/`video_absolute()` and `IntelIclVideoMmio` (LRI, SRM, LRM, LRR with the CS MMIO bits 19 / 18, an LRI
      split by relativity and at 126 registers, all-or-nothing); the 40 status registers of companion 2 with the set each operation
      stores, the MFX and HCP image status control decoders, HUC_STATUS / HUC_STATUS2; the frame prolog and epilog of companion 3
      (started tag, VD_PIPELINE_FLUSH, MI_FLUSH_DW with the video pipeline cache invalidate, the status registers through relative SRMs,
      done tag, batch end) and MFX_WAIT. The media watchdog and the CS engine ID decoding are open gaps (below).
- [x] P2 Per-codec command order and scratch buffer sizes (Video companion) (`IntelIclVideo`, pass 6): `check_video_order()` walks a
      batch and checks HEVC (with the scalable HCP_TILE_CODING and a second-level slice batch), VP9, AVC long and short format (the
      slice address on every slice but the last), MPEG-2, JPEG, VC-1 (long or short picture state), VP8 and the HuC short-to-long batch
      (descriptor 1, DMEM at 0x2000) against companion 3, and the closing VD_PIPELINE_FLUSH / MI_FLUSH_DW; truncation and bit-flip cases
      in the test. `hevc_scratch_sizes()` (every buffer of 5.1 with the three `k` tables, 8 to 12 bits, 4:2:0/4:2:2/4:4:4, LCU 16/32/64,
      the collocated MV buffer and the CABAC stream-out buffer), `vp9_scratch_sizes()` (5.2), the row-store placement of 5.3 with the
      per-cache support flags, `hcp_pipe_mode_bits()` and `use_scalable_decode()` (6). The codec layer (`VideoCodec/Intel`) does not use
      them yet: integration request R9.

### Q. Observability (17)

- [x] Q1 OA unit registers, NOA enable, context image slots (`IntelIclOa`, pass 6): report sizes, the OABUFFER value (128 KiB to
      16 MiB, aligned to its size, GGTT below 4 GiB), OACTXCONTROL; the registers a metric set may write (NOA_WRITE, PERF_CNT and
      Gen11's 0x91C8-0x91DC; the B-counter ranges; the seven flex-EU selects) and its LRI batches in the order mux, B, flex;
      `write_context_slots()` at register dwords 0x124 and 0x78E + 2n (values at +1), refused when a slot does not hold its register
      address; the running-context LRI; `IntelIclOa`: RPM_CONFIG1 bit 9 on, the buffer initialisation order, OACTXID and OACONTROL,
      reading between head and tail (unlanded reports left for later, consumed ones cleared, OAHEAD advanced, wrap-around), the
      lost-report OASTATUS rewrite and the overflow re-initialisation, the disable with its 50 ms wait and NOA off. The PERF_OPEN ioctl
      itself is intel_mem's (integration request R10).

### R. Upper interfaces and life cycle

- [x] R1 `IDriverInstance` (`IntelIclInstance`) with `start()` running the GT bring-up (`IntelIclGt`: 7.1 steps 2 to 13, `IntelMemGt`
      with the unit's hooks for steps 9 to 12), failing cleanly at each step: every allocation failure, a dead device, a wedged well,
      an unlisted crystal, no GGTT, a plane beyond the GGTT, CXT_SIZE 0, a first request that never ends, a GDRST that never clears;
      each leaves nothing allocated, the interrupt line detached, MSI off and the command register as it was.
- [x] R2 `probe()` (`IGpuProbe`: name, status, stolen memory as `vram_bytes`; the temperature unavailable, -1, see K4).
- [x] R3 `graphics_device()` and `shader_backend()` through ExecutionUnitIsa. Done (continuation pass 2): `shader_backend()` is the
      ExecutionUnitIsa unit's `IntelEuShaderBackend` for the device (Gen11; Ice Lake, or Elkhart Lake for Elkhart and Jasper Lake; the
      stepping for its workarounds), offered while the GT runs (IntelIclInstanceTest compiles a fragment and a vertex program through
      it). Done (implementation pass 2 after the second review): the 3D state encoders `IntelIcl3d` and the format table
      `IntelIclFormats` (IntelIcl3dTest). Done (implementation pass 3 after the second review): `graphics_device()` itself, an
      `IntelIclGraphicsDevice` (graphics::IGraphicsDevice) built on them: job memory (commands, dynamic state, surface state below 64 KiB) mapped in the GT's PPGTT (an accessor on
      `IntelIclGt`), batches run as user batches on the render engine's kernel context and waited for, each job opening with
      `emit_context_init`, buffers, linear colour images with mips and Y-tiled D32 depth, TGSI modules compiled by the EU backend
      into an instruction heap, the CommandRecorder replay (passes, clears as a draw, pipelines, push constants, textures, viewports,
      scissors, draws), present through `display()`, and a device test against a model of the command stream
      (IntelIclGraphicsDeviceTest). What it refuses is listed under the open gaps ("3D device limits").
- [x] R4 `suspend()` (outstanding work drained for up to 500 ms, interrupts off, RC6/RPS off, engines stopped, forcewake released) /
      `resume()` (GGTT from the shadow, PAT, workarounds, engines, kernel contexts reloaded, interrupts, RC6, RPS) / `stop()`.
- [x] R5 Registration (`register_intel_icl`, `intel-icl`, `DriverKind::Gpu`, the PCI matches of A1; `register:` line of the manifest)
      and a registry test through `DriverHost`.

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| 1 identification, revisions, family differences | `IntelIclDevice.hpp/.cpp` | IntelIclDeviceTest | complete |
| Registers companion | `generate_registers.py`, `IntelIclRegisters.hpp` (generated) | IntelIclDeviceTest (table checks) | generated |
| 7.3 fuses, engines, topology; 15.4 R_PWR_CLK_STATE; 6.2 default steering; 11.2 L3 and URB; 11.3 pixel hashing | `IntelIclTopology.hpp/.cpp` | IntelIclTopologyTest | complete against the register model |
| 16.1 to 16.3 workarounds, 10.7 whitelist, 9.4 MOCS, 10.6 render flush/invalidate recipes | `IntelIclWorkarounds.hpp/.cpp` | IntelIclWorkaroundsTest | complete against the register model |
| 9.2 private PAT | `kPrivatePat` in `IntelIclDevice.hpp`, programmed by `intel_mem::IntelMemPat` | IntelIclDeviceTest (test_pat) | checked |
| 4 bus resources, 9.1 GGTT, 9.3 PPGTT/TLB, GTT workarounds | `IntelIclMemory.hpp/.cpp` | IntelIclMemoryTest | complete against the register and GTT models |
| 6.4 PCODE commands, Type-C cold, request until acknowledged | `IntelIclPcode.hpp/.cpp` | IntelIclPowerTest (test_pcode) | complete against the mailbox model |
| 14 interrupt tree, handler, GU_MISC/PCU, polling | `IntelIclInterrupts.hpp/.cpp` | IntelIclInterruptsTest | complete against the register model |
| 6.1 forcewake bring-up, 7.2 clocks, 15.1 RC6, 15.2 RPS, ring frequencies | `IntelIclPower.hpp/.cpp` | IntelIclPowerTest | complete against the register model |
| 7.4 engine enable, 10.2 context images, 10.3 descriptors and IDs, 10.4 ELSQ, 10.5 CSB, 10.6 requests, golden image, 10.8 preemption | `IntelIclEngine.hpp/.cpp` | IntelIclEngineTest | complete against the register and engine models |
| 15.5 engine reset with the SFC interlock, full GT reset | `IntelIclReset.hpp/.cpp` | IntelIclResetTest | complete against the register and engine models |
| the unit's scheduler: fences, ELSQ feeding, heartbeat (10.8) and recovery (15.5 step 6) | `IntelIclScheduler.hpp/.cpp` | IntelIclSchedulerTest (with threads) | complete against the engine model; no timeslicing |
| 4 PCI function: BAR sizing, decoding, MSI | `IntelIclPci.hpp/.cpp` | IntelIclInstanceTest (test_pci_helpers) | complete against the PCI model |
| 7.1 bring-up, 5 sanitising reset, firmware framebuffer, kernel requests, interrupts' thread half, suspend/resume, 15.5 re-initialisation | `IntelIclGt.hpp/.cpp` | IntelIclGtTest (with threads) | complete against the board model |
| 12 display host: scan-out, FBC stolen memory, shared interrupt, OpRegion/VBT, PCH, DMC | `IntelIclDisplay.hpp/.cpp` | IntelIclDisplayTest | complete against the joined GT and display models |
| 11 3D state (URB, VS, SBE, PS, raster, viewports, blend, depth, surfaces, samplers, vertex fetch, draws); Gen9 formats | `IntelIcl3d.hpp/.cpp`, `generate_formats.py`, `IntelIclFormats.hpp` (generated) | IntelIcl3dTest | every encoder checked against the tables; no device on it yet |
| 3.14 instance, 4.1 probe, registration, the shader backend | `IntelIclInstance.hpp/.cpp`, `IntelIclRegistration.cpp` | IntelIclInstanceTest | complete against the board model; no `graphics_device()` |
| Commands, VideoCommands, Structures, Blitter companions | `generate_commands.py`, `IntelIclCommands.hpp` (generated), `IntelIclCommandField.hpp` | IntelIclCommandsTest | generated, checked against intel_mem |
| RegisterAccess companion, 18 item 16 | `generate_register_access.py`, `IntelIclRegisterAccess.hpp` (generated) | IntelIclRegisterAccessTest | every write of the bring-up checked |
| 11.8 blitter, Blitter companion | `IntelIclBlitter.hpp/.cpp` | IntelIclBlitterTest | complete for the commands the companion lays out |
| 11.4 context initialisation, 11.5 draw rules, PIPE_CONTROL rules, 11.7 compute | `IntelIclRenderState.hpp/.cpp` | IntelIclRenderStateTest | complete |
| 17 GETPARAM/QUERY facts, SSEU | `IntelIclI915.hpp/.cpp` | IntelIclI915Test | complete; the ioctl file is intel_mem's |
| 13 and Video companion: engines, SFC, relative MMIO, status registers, frame epilog, command order, scratch sizes, row store, scalable decode | `IntelIclVideo.hpp/.cpp` | IntelIclVideoTest | complete against the register model and hand-computed sizes |
| 17 OA unit | `IntelIclOa.hpp/.cpp` | IntelIclOaTest | complete against the register model |
| 8 GuC and HuC: platform, GGTT memory, forcewake, engine and register lists, golden contexts, events, reset, suspend/resume, HUC_STATUS | `IntelIclUc.hpp/.cpp` | IntelIclUcTest, IntelIclGtTest (test_uc) | complete against the GuCHuC unit's GuC model; the GT runs without it when it fails |
| board model | `tests/FakeIntelIclBoard.hpp` (PCI function, GTT window, a command streamer that runs the rings, the interrupt tree) | Gt, Instance tests | - |
| engine model | `tests/FakeIntelIclEngine.hpp` (MI_MODE, RESET_CTL, GDRST, SFC lock, ELSQ loads, CSB entries) | Engine, Reset, Scheduler tests | - |
| adapter with display | `tests/FakeIntelIclDisplayBoard.hpp` (BAR 0 split between the GT and display models, the merged master interrupt, the aperture mapper, OpRegion at ASLS, the PCH ISA bridge, DMC images) | Display test | - |
| test model | `tests/FakeIntelIclGt.hpp` (masked and multicast registers, fuses, steered reads, on `FakeIntelMemRig`) | all | - |

## Never run on hardware

Nothing in this unit has run on an Ice Lake, Elkhart Lake or Jasper Lake. No QEMU machine has an Intel GPU. The unit reaches the
kernel only once it is listed in `Units.list` (integrator).

## Open gaps

| Gap | Cause |
|---|---|
| Existing Gen11 video path | `Intel/IntelVcsDriver` with `Generation::Gen11` and `IntelLrc::lrc_init_gen11_xcs` already drive VCS0 of Ice Lake with the 32-bit legacy (three-level) address mode; the document uses 4-level PPGTT. The unit does not change those files; its own submission path (items I) uses `intel_mem` with 4-level tables. |
| Device 0x8A70 | No source gives its GT level or topology (document 19); the unit treats it as Ice Lake with an unknown GT level and takes the topology from the fuses. |
| Readings of the document (interpretations) | (1) L3 banks = 2 x the enabled pairs of `~MIRROR_FUSE3 & 0xF` (7.3). (2) An `R_PWR_CLK_STATE` request of n subslices up to min(4, enabled/2) is written as slice count 1 with subslice request n; above it, only even n, as slice count 2 without a subslice request (15.4). (3) The PS_INVOCATION_COUNT whitelist slot (0x2348, range 4) is not 16-byte aligned although 10.7 says a range must be aligned to its size; the table's entry wins and slot encoding does not check range alignment. (4) The PPHWSP scratch dword of the 10.6 flushes is taken as byte 0xD0 (dword 0x34); the document names it without an offset. (5) intel_mem's Gen11 steering table covers fewer multicast ranges than 6.2 (0x8150, 0x9520-0x955F, 0xDE80-0xE8FF, 0xB100-0xB3FF); with the default steering programmed first (16.1 row 1) plain reads of the other ranges reach a live instance (rule 2), which the tests rely on. The unit sets `SteerTopology::dss_per_group = 8` so subslices 6 and 7 stay slice 0. |
| K4 temperature | 15.6 names the MCHBAR mirror register 0x145978 but not the bit layout of the package temperature; the probe (R2) reports it as unavailable rather than decode a guess. Needs the layout from a datasheet or a run on hardware. |
| Readings of pass 2 | (1) VCS2 is invalidated through the second media TLB register (0x4268), or through 0x4264 when VCS0 is fused off: the unit renumbers the present video engines by position before calling `IntelMemTlb`, whose table maps video instances 0 and 1. (2) GTT_CACHE_EN = 0 is obtained by passing "uses 2 MiB pages" to `IntelMemQuirks::apply_gtt_workarounds` (it writes 0xF0007FFF otherwise). (3) The RING_IMR user interrupt is kept unmasked for good through `IntelMemInterrupts::add_waiter` (14.2 says leave IMR at its reset value; intel_mem writes it). (4) The display interrupt quadruples belong to the display unit; this unit only writes DISPLAY_INT_CTL (0x44200) = 0 at reset and reports the display bit of the master. (5) "Request until acknowledged" uses `IntelMemPcode::read`, whose busy poll has a 20 ms slow phase in place of the document's 500 us poll without one; the overall 3 ms / 50 ms phases of 6.4 are the unit's. (6) `IntelMemPcode` and the display unit's `IntelDisplaySklPcode` keep separate mailbox locks, so a GT and a display PCODE transaction could interleave. (7) GUC_MAX_IDLE_COUNT (0xC3E4) = 10 is written before intel_mem's RC6 sequence, with RC_CONTROL = 0 first. (8) intel_mem's PG_ENABLE adds HCP/MFX gating bits for each video engine, which 15.1 step 8 does not use on Gen11 (0x7 only); the unit hands intel_mem no video engines and writes their RING_MAX_IDLE itself before the sequence, with RC6 off. (9) PMINTRMSK: intel_mem unmasks both threshold events; 15.2 step 5 unmasks up only below the maximum and down only above the minimum, so the unit rewrites PMINTRMSK after each change, masks everything when idle and restores the policy on `busy()`. (10) A reserved range (STOLEN_RESERVED) outside stolen memory makes stolen memory unusable (intel_mem's choice) instead of failing the probe. |
| Readings of pass 3 | (1) The CSB pointer reset of 10.5 (0xFFFF0B0B, a read, 0xFFFF0B0B again): `IntelMemExeclistEngine::start` writes it twice with no read, so the unit reads CONTEXT_STATUS_PTR and writes it a third time after it (an all-ones read is a dead GT). (2) The sequence number of each context lives at PPHWSP dword 0x40 (byte 0x100 of the image), the preempt flag at dword 0x32 of the engine's status page; the document fixes neither offset. (3) The CXT_SIZE check: 2 pages + lines x 64 bytes must fit in the 14-page render image; 0 lines is taken as an unprogrammed part (Invalid). (4) The unit has its own 15.5 engine reset (`IntelIclReset`) because `IntelMemReset` locks the SFC before the readiness handshake, fails the engine reset on a readiness timeout (15.5 goes on) and adds a 10 ms stop wait. (5) The full reset writes GDRST bit 0 once and waits for it to clear, without the second write and settle time of the engine reset (15.5 says that rule is for engine bits). (6) The default-image request is the context workaround block and the breadcrumb, with no batch. (7) The request is the unit's own emitter (not `emit_i915_request`, whose start breadcrumb 10.6 does not have); MI_FLUSH_DW is emitted in its 4-dword form (length 2). (8) A hung request's context restarts at the next request's head; the hang verdict comes from `IntelMemHangCheck` (ACTHD and INSTDONE unchanged over two checks past the deadline). |
| Readings of pass 4 | (1) 7.1 step 5 "engines left running by the firmware" is read as RING_CTL (base + 0x3C) bit 0 set on any present engine; only then the full GT reset runs (`sanitized()`). (2) The unit runs 7.1 steps 5, 6 and 13 itself and gives `IntelMemGt` no reset, interrupt, RC6 or RPS parts: its order (reset after PAT) would lose the PAT and its values are not Gen11's. (3) The firmware framebuffer is the span of the enabled primary planes of pipes A to C (PLANE_SURF, PLANE_STRIDE, PLANE_SIZE, PLANE_CTL tiling); for a tiling the document gives no unit for, or a 90/270 rotation, the plane's size is bounded by 512-byte units and 32-row tiles (an over-estimate keeps more GGTT, never less). (4) A workaround that does not read back is reported (`workaround_report()`), not fatal, as in the reference. (5) RC6 or RPS that the part reports unsupported are left off and the GT runs; a dead GT fails the start. (6) The re-initialisation after a full reset writes the interrupt enables, RC6 and RPS again (15.5 does not say whether the reset keeps them). (7) An engine is stopped (`IntelIclEngine::stop`) with 15.5 step 1 (MI_MODE STOP_RING, idle within 1 ms). (8) Each engine's first kernel request (the default-image request) carries the context workarounds on the render engine only. (9) The MSI message goes to the boot core (`kernel::core_hardware_id(0)`). |
| Readings of pass 5 | (1) Tile-X copies always go through XY_SRC_COPY_BLT (5.6 leaves fast copy with Tile-X open). (2) XY_FAST_COPY_BLT with 64 or 128 bpp only when one side is Tile64; fast-copy pitch limited to 32767 bytes (the field) and Yf/Ys pitch only checked to be a multiple of 64. (3) BCS_SWCTRL is reprogrammed before every tiled blit, between two MI_FLUSH_DWs, not tracked across batches; BLIT_CCTL is not written (fast-copy MOCS from the command). (4) Overlapping copies through different base addresses are refused (the hardware copies forward). (5) MEDIA_VFE_STATE maximum threads is programmed as subslices x 64 - 1 (the field is "number minus one" by its 11.7 description). (6) Bindless surface/sampler sizes are passed as raw field values. (7) Sample positions come from the caller (11.4 says "the standard pattern" without values). (8) The R11G11B10_FLOAT format number (0x0D3) is from Gen8Broadwell.Formats.md. (9) Wa_1805992985 belongs to the shader backend (R3). (10) Engine instances in the i915 facts: video by physical index (VCS0 then VCS2), all with a context image; HEVC on every VDBOX, SFC on the VDBOX with SFC access and on the VEBOX (13). (11) The register-access table keeps the stricter reading where the PRM repeats an offset under two names; a register the open PRM does not describe is not judged. |
| Readings of pass 6 | (1) OACTXCONTROL "at dword 0x124" and the flex-EU selects "at dword 0x78E" are taken as the register dwords of the register-state page with the values at +1, as in the Gen8/Gen9 documents; a slot is written only when it holds its register address (absolute, or relative to 0x2000 for OACTXCONTROL), so an unsaved image is refused. (2) The mux registers allowed are NOA_WRITE (0x9888), PERF_CNT (0x91B8-0x91C7) and 0x91C8-0x91DC: 17 says "besides the Gen7/8 ranges" without giving them, and these are the mux registers the Gen9 metric sets write (GDT_CHICKEN_BITS 0x9840, which those sets also write, is refused: Gen11 enables NOA through RPM_CONFIG1 bit 9). (3) OA reading stops at the first report whose ID and timestamp are zero (the documents step back from the tail; the remaining reports wait for the next pass either way). (4) Scalable decode thresholds are compared by area (3840 x 1440 for 4:2:2/4:4:4, 5120 x 2160 for 4:2:0); 3996 x 1716 is listed by the companion without saying for what and is not used. (5) VEBOX slices: 2 on Ice Lake with at least 4 enabled subslices. (6) HUC_STATUS2 errors are bits 15:1 without bit 6 (which the companion names "image loaded" inside the same range). (7) HEVC scratch sizes refuse monochrome (not an HEVC format of the platform, companion 1). (8) The VP9 HCP_TILE_CODING of a scalable back end is accepted after HCP_VP9_PIC_STATE (companion 3.2 does not place it). (9) An MFX frame may close with VD_PIPELINE_FLUSH before its MI_FLUSH_DW; an HCP or HuC frame must. |
| Media watchdog | Companion 2: the driver "writes the threshold and starts it around each frame"; RegisterAccess gives PR_CTR_CTL (engine + 0x178) with a reset value but not the start and stop values. The epilog has no watchdog; needs the control encoding. |
| CS engine ID | 0x1C008C is in the status register table and stored on request, but no source gives its bit layout (which VDBOX a balanced context ran on), so it is not decoded. |
| HuC guard and VD flush for HuC | Companion 3.1 step 8 ends the HEVC batch with MI_CONDITIONAL_BATCH_BUFFER_END on HUC_STATUS bit 15, but the Gen11 documents do not give the compare semantics of mask mode (where the mask lives, which direction ends the batch), so no encoder is offered; VD_PIPELINE_FLUSH has no "HuC done" bit in the VideoCommands layout, so the caller passes the flags (`kVdFlush*`). |
| HCP_TILE_CODING / HCP_RDOQ_STATE | The VideoCommands companion gives both the header 0x73950000; the order checker knows HCP_TILE_CODING by it (RDOQ is not part of any decode sequence). Needs the companion corrected. |
| OA_DEBUG | Gen9 15.7 says Linux sets OA_DEBUG bits 5 and 6; section 17 of this document does not mention OA_DEBUG on Gen11, so the stream does not write it. |
| XY_* commands without a layout | XY_PAT_BLT, XY_MONO_PAT_BLT, XY_MONO_SRC_COPY_BLT, XY_FULL_BLT, XY_FULL_MONO_SRC_BLT, XY_FULL_MONO_PATTERN_MONO_SRC_BLT, the immediate pattern forms, XY_PAT_CHROMA_BLT(_IMMEDIATE), XY_PIXEL_BLT and XY_SCANLINES_BLT: the Blitter companion gives their opcodes but not their dword layouts. Only the header builder (`xy_command`) covers them; needs the layouts in the companion. |
| PRM rows with elided instances | RegisterAccess.md lists some replicated registers with "..." (for example the 180 FORCE_TO_NONPRIV-like instances at 0x24D0); only the listed offsets are in the generated table (flag `kPartial`). |
| Full GT reset from the interrupt thread | An engine error whose engine reset fails is only flagged by the interrupt thread (it must not take the GT lock it would join on); the full reset runs in the next `wait()`. A GT with nobody waiting stays with that engine stopped until then. |
| VGA plane | The display unit's VGA disable (12.16.9 there) needs legacy port I/O (0x3C4/0x3C5 sequencer, `VgaAccess::io`); the driver services offer no port-I/O register space, so `io` is null and the display unit skips the port part (only the host bridge's and the GPU's decode bits are handled). Integration request R11. |
| Readings of review pass 1 (display) | (1) The scan-out is a DMA buffer bound into a mappable GGTT range (256 KiB aligned, uncached PTEs) and the CPU draws through the aperture window at BAR 2 + the GGTT address (`IRegisterMapper::map_registers`, write-combining asked with `combine_writes`, uncached if refused): the kernel mapper does not remap RAM, and the plane reads memory behind the CPU's caches. The zero fill is cleaned to memory first. Default size 64 MiB (`IclDisplayOptions::scanout_bytes`). (2) The display's interrupt routine runs in the GT's thread half, not in the fast routine: the GT owns the single MSI line; with the display attached the GT's interrupt code leaves DISPLAY_INT_CTL and GU_MISC to the display (`IntelIclInterrupts::set_display_owned`). (3) Lock order: the GT's service mutex, then the display device's; the link is cut in `stop()` before the device shuts down. (4) The OpRegion is checked for a headless SKU before any display register is read. (5) A VBT that does not validate is not handed on (the device then uses the defaults of 8.6.6). (6) The DMC is read once at start; S0ix (`IclDisplayOptions::s0ix`) is off unless set, as the platform does not say whether it is wanted. (7) The virtual-machine flag for the PCH detection comes from CPUID leaf 1 ECX bit 31 unless the option sets it. (8) Without a message interrupt the display's events are carried by the GT's poll (`IntelIclInstance::poll()`). |
| Readings of continuation pass 2 (GuC/HuC) | (1) The GuC is loaded after GT step 13, not at step 9 as 7.1 lists it: its golden contexts are the default images of step 12. (2) Each engine class's golden context is the default image, with a register state of 2 pages (the size 10.2 gives the per-process and ring pages). (3) The GGTT floor is the GuCHuC unit's rule (8 MiB on Gen11: the locked WOPCM size); the GuC's objects get system memory (integrated) and stolen memory is refused. (4) SLPC is off (15.2: the host runs RPS) and the GSC does not exist on Gen11. (5) A reset the GuC asks for, or a load step that needs one, is carried out as the GT's full reset in the next `wait()` (which reloads the GuC after it), never from the CT receive path. (6) The GuC log is drained into a counter only (no log sink in the driver services). (7) HUC_STATUS: -EOPNOTSUPP when the GuC is not wanted (supported but disabled, as the reference reports a disabled HuC), -ENOPKG without the file, -EIO when the GuC that would authenticate it did not boot, 1 once authenticated. (8) Elkhart and Jasper Lake EUs are compiled as Elkhart Lake (the ISA unit has no Jasper Lake platform; both are the same Gen11 LP EU). |
| Readings of the 3D encoders (R3, pass 2) | (1) The surface format numbers and capabilities are Gen9Skylake.Formats.md's (the Gen11 document has no table of its own). (2) Push constants: VS 0..16 KiB, PS 16..32 KiB; HS, DS and GS get a size of 0 (11.2 only says the first 4 chunks are push constants). (3) VS URB entries: what fits in the chunks after the push constants, capped at 2384, a multiple of 8 below 9 rows; refused below 64. (4) The guard band is the drawing area of -16384..16384 pixels in NDC; viewport extents are clamped to 0..16383. (5) The table's 3DSTATE_PS_BLEND has no HasWriteableRT or AlphaToCoverage fields, so they are not written. (6) Samplers use LOD pre-clamp OpenGL mode and the DX10/OGL border colour mode; LOD bias S4.8, LOD bounds U4.8 (0..14). (7) The VS and PS sampler count fields are 0 (Wa_1606682166: no sampler prefetch). |
| Readings of the scheduling (I8) | (1) 10.8 gives no slice length; the default is 1 ms, the length Gen12XeLP.md gives (the i915 default); 0 turns timeslicing off. (2) The slice is checked when the scheduler is serviced (interrupt thread half, polling, the heartbeat); `slice_deadline_us()` tells a caller with a timer when the next check is due, but the driver services have no timer the GT arms for it, so with interrupts and nobody waiting a slice can last until the next interrupt. (3) A preempting submission holds only waiting contexts: the preempted context is not put into element 1 of the same load, because the hardware saves its register state (RING_TAIL included) when it switches out and would overwrite a tail written beforehand; it is resubmitted later with force restore. (4) With timeslicing on, element 1 only gets a context of a lower priority than element 0's (a context in element 1 cannot be timesliced in); with it off, any waiting context. (5) Priorities are the caller's (no user-space priority interface exists in the unit yet); a context's priority is changed only while it has nothing queued. |
| Readings of the 3D device (R3, pass 3) | (1) 3DSTATE_VS "dispatch GRF start for URB data" is the kernel's first constant register: the hardware delivers the pushed constants first and the URB data after them, so the device requires the EU backend's input start to be its constant start plus its constant registers (and SIMD8), and refuses a kernel laid out otherwise. The PS start register is the constant start too. (2) Scratch space for the 3D stages: 11.1 sizes scratch only for GPGPU (64 thread IDs per subslice); the device gives the 3D stages the same, and at least 512 threads' worth, per-thread sizes rounded up to a power of two from 1 KiB. (3) A change of the depth test inside a pass is preceded by a PIPE_CONTROL with depth stall and depth cache flush (11.5 names the flush for the depth buffer change; the test state is treated alike). (4) Sample positions are Direct3D's standard patterns (11.4 says "the standard pattern" without values). (5) A clear is a draw: one triangle covering the targets at the clear depth with a fragment program writing a pushed colour to every target, colour writes masked when only depth is cleared, depth compare Always (the document gives no fast-clear path for these surfaces without auxiliary buffers). (6) Clip space is the interface's: +Y down, z 0..1. (7) The device's job memory and heap are at fixed PPGTT addresses (4 GiB and 5 GiB), so one device per GT; a second is refused (address space busy). |
| 3D device limits | Refused rather than emulated: multisampling and alpha to coverage, stencil, geometry and tessellation stages, stream output, clip and cull distances, depth bias, logic ops, non-solid fill, wide or smooth lines, point sprites and program point size (PSIZE is not written), storage writes, dual-source blending, conservative rasterisation, texture arrays, cube and 3D textures, texture views of fewer levels or another base level (RENDER_SURFACE_STATE's minimum LOD is not in the generated table), unnormalised and min/max-reduction samplers, vertex-program textures, more than one viewport or scissor, queries. Depth images are Y-tiled and opaque: the document does not give the Y-tile byte layout, so they are not readable (`read_depth_subresource` fails) and cannot be sampled. Images are B8G8R8A8/R8G8B8A8 UNORM 2D and D32Float only. None of this has run on hardware. |
| Everything | The document's sequences are those of the reference drivers; none has been run on Gen11 by this project (document 19, hardware test 9). |

## Integration requests

### R1: Gen11 VCS2 in the TLB invalidation table
- File: src/Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemTlb.cpp (`IntelMemTlb::ppgtt_register`)
- Change: for gen 11, map video instance 0 to 0x4264 and video instance 2 (VCS2) to 0x4268 (9.3), instead of mapping instances 0 and 1.
- Why: Ice Lake's second VDBOX is physical instance 2; callers should not have to renumber.
- Without it: the unit renumbers the present video engines by position before calling `IntelMemTlb` (IntelIclMemoryTest covers both
  fusings).

### R2: PCODE "request until acknowledged" timing and a shared mailbox lock
- File: src/Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPcode.hpp (`IntelMemPcode`)
- Change: add `[[nodiscard]] PcodeStatus read_fast(uint32_t command, uint32_t* data0, uint32_t* data1, uint64_t busy_us)` with only the
  busy poll of 6.4 (500 us, no 20 ms slow phase), and let a client pass in an external lock so that `IntelDisplaySklPcode` and
  `IntelMemPcode` serialise on one mailbox lock.
- Why: 6.4 "request until acknowledged" has no slow phase; GT and display PCODE transactions must not interleave (one mailbox).
- Without it: each try may take up to the 20 ms slow phase; the two clients keep separate locks (IntelIclPowerTest test_pcode).

### R3: Gen11 RC6 values in intel_mem
- File: src/Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRc6.cpp (Gen11 column)
- Change: write GUC_MAX_IDLE_COUNT (0xC3E4) = 10 in step 4 and PG_ENABLE (0xA210) = 0x7 without the per-VDBOX HCP/MFX gating bits on gen 11.
- Why: 15.1 steps 4 and 8.
- Without it: the unit writes 0xC3E4 and the video RING_MAX_IDLE itself before the sequence and hands intel_mem no video engines
  (IntelIclPowerTest).

### R4: Gen11 PMINTRMSK policy
- File: src/Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRps.cpp
- Change: on gen 11 unmask the up-threshold event only below the maximum and the down-threshold event only above the minimum (15.2 step 5).
- Why: intel_mem unmasks both events always.
- Without it: the unit rewrites PMINTRMSK after every intel_mem change (IntelIclPowerTest).

### R5: Gen11 CSB pointer reset
- File: src/Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemExeclist.cpp (`IntelMemExeclistEngine::start`, `reset_csb`)
- Change: on gen 11 write CONTEXT_STATUS_PTR = 0xFFFF0B0B, read it back, write it again (10.5).
- Why: Ice Lake may ignore the first write.
- Without it: the unit adds the read and a third write after intel_mem's two (IntelIclEngineTest).

### R6: Gen11 engine-reset order in IntelMemReset
- File: src/Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemReset.cpp
- Change: for gen 11, request readiness before taking the SFC lock, treat a readiness timeout as logged (not fatal), drop the extra 10 ms
  stop wait (15.5 steps 1 to 4).
- Why: so that the unit could use the shared reset instead of `IntelIclReset`.
- Without it: the unit uses its own `IntelIclReset` (IntelIclResetTest).

### R7: Link the unit into the kernel image
- File: src/Hardware/Driver/Units.list
- Change: add the line `src/Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake` so that the image builds the unit and calls
  `hardware::intel_icl::register_intel_icl` (the manifest's `register:` line).
- Why: the unit is not in any kernel image yet.
- Without it: the Gen11 IDs stay with whatever claims them today (`Intel/IntelGen9Setup` Gen11 paths); IntelIclInstanceTest covers
  registration through `DriverHost`.

### R8: An addressable core 0 in the host test stubs
- File: tests/HostThreads.cpp and tests/KernelStubs.cpp (`kernel::core_hardware_id`)
- Change: return 0 for core 0 (keep ~0 for other cores) or add a setter for tests.
- Why: with ~0 an instance bound through `DriverHost` always polls on the host, so only a directly built instance
  (`IntelIclInstance::set_message_destination`) tests MSI.
- Without it: the instance test sets the destination itself; the DriverHost path is tested with polling only.

### R9: The Gen11 codec layer uses the unit's video rules
- File: src/Hardware/VideoCodec/Intel (IntelMfxCommands.hpp `hevc_buffer_bytes` and the HEVC/VP9 sessions)
- Change: for Gen11 take the scratch sizes from `hardware::intel_icl::hevc_scratch_sizes` / `vp9_scratch_sizes` (10-bit, 4:2:2, 4:4:4,
  CABAC stream-out), the row-store placement, `IntelIclVideoMmio` (relative MMIO), the frame epilog and status sets, and run
  `check_video_order()` in the codec tests; `use_scalable_decode()` and `hcp_pipe_mode_bits()` once a balanced VDBOX context exists.
- Why: `hevc_buffer_bytes` does not cover 10-bit, 4:2:2/4:4:4 or the CABAC stream-out buffer.
- Without it: the rules exist and are tested in IntelIclVideoTest but no codec uses them.

### R10: i915 PERF_OPEN on Gen11
- File: src/Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission (the i915 PERF_OPEN / PERF_ADD_CONFIG ioctl handlers)
- Change: on gen 11 check configurations with `intel_icl::check_metric_set()`, write the context values with `write_context_slots()` /
  `emit_context_values()`, force `oa_sseu()` on every context and run the stream through `intel_icl::IntelIclOa`.
- Why: the ioctl file is intel_mem's.
- Without it: the OA unit is complete and tested on the register model (IntelIclOaTest) but user space cannot open a stream.

### R11: A port-I/O register space for the VGA plane
- File: src/Hardware/Driver/DriverServices.hpp (and the kernel's DriverServices setup)
- Change: offer an `IRegisterSpace` over legacy x86 I/O ports (at least 0x3C2-0x3CF) to drivers, for example `DriverServices::io_ports`.
- Why: the display unit's VGA disable (`VgaAccess::io`) writes the VGA sequencer through port I/O; a unit cannot reach the ports.
- Without it: `IntelIclDisplay` passes a null `io`; the VGA plane is disabled through VGA_CONTROL and the decode bits only.

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake --test IntelIclTopologyTest
```

Tests (all under ASan and UBSan): IntelIclDeviceTest, IntelIclTopologyTest, IntelIclWorkaroundsTest, IntelIclMemoryTest,
IntelIclInterruptsTest, IntelIclPowerTest, IntelIclEngineTest, IntelIclResetTest, IntelIclSchedulerTest (threads), IntelIclGtTest
(threads: the interrupt thread half and waiters), IntelIclInstanceTest, IntelIclCommandsTest, IntelIclBlitterTest,
IntelIclRenderStateTest, IntelIclI915Test, IntelIclRegisterAccessTest, IntelIclVideoTest, IntelIclDisplayTest (the display on the
joined GT and display models; with the display unit's sources, as IntelIclInstanceTest), IntelIclOaTest, IntelIclUcTest (the GuC and
HuC on the GuCHuC unit's GuC model, `tests/FakeIntelUcGuc.hpp`). Tests that do not reach the
display list the GT sources and intel_mem's by name in `Driver.unit`, so they do not compile the display unit. IntelIclSchedulerTest,
IntelIclGtTest, IntelIclInstanceTest and IntelIclEngineTest were also built with `-fsanitize=thread` (same sources as the manifest's
`test:` lines, output in build/hosttmp/IntelIclTsan/) and ran clean in the review.

Last run (wave 2 review pass 1, after the display wiring):

```
compile x86_64: ok (20 sources, 0 warnings)
test IntelIclDeviceTest: passed
test IntelIclTopologyTest: passed
test IntelIclWorkaroundsTest: passed
test IntelIclMemoryTest: passed
test IntelIclInterruptsTest: passed
test IntelIclPowerTest: passed
test IntelIclEngineTest: passed
test IntelIclResetTest: passed
test IntelIclSchedulerTest: passed
test IntelIclGtTest: passed
test IntelIclInstanceTest: passed
test IntelIclCommandsTest: passed
test IntelIclBlitterTest: passed
test IntelIclRenderStateTest: passed
test IntelIclI915Test: passed
test IntelIclRegisterAccessTest: passed
test IntelIclVideoTest: passed
test IntelIclDisplayTest: passed
test IntelIclOaTest: passed
driver-unit-check: IntelIcl passed
```

The generated headers are rewritten by the three scripts named in `Driver.unit` (run from the repository root).

On real hardware look first at the instance status (`probe()->status()`): "running", "running (polling: no message interrupt)" (either followed by "; no GuC: firmware missing" or "; no GuC: failed" when the GuC was wanted and the GT runs without it, then by
"; no display: <why>" when the display did not come up: `display_step_name`), or
"start failed: <step>" naming the 7.1 step that failed (`gt_failure_text`), and at `IntelIclGt::workaround_report()` for workarounds
that did not read back.
