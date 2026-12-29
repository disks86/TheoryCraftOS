# Intel Gen4, G4X and Ironlake graphics (965G to Arrandale): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5` (manifest `Driver.unit`, name `IntelGen4`, namespace
`hardware::intel_gen4`) is the wave 2 family unit for the render and video command streamers of the 946GZ/G35/Q965/G965, GM965/GME965,
G45/G43/G41/Q45/B43/Eaglelake, GM45 and Ironlake (Clarkdale, Arrandale). It is written from
[docs/Hardware/Intel/Gen4Gen5.md](../../Intel/Gen4Gen5.md) and its companions (Gen4Gen5.Commands.md, .Context.md, .Formats.md,
.Media.md), on top of the wave 1 units MemoryAndSubmission (`hardware::intel_mem`: platform, uncore with the Ironlake wake write, stolen
memory, GGTT, fences, swizzle detection, chipset flush, rings, interrupts, reset, the GT life cycle), DisplayLegacy (the display engine,
x86_64 only, hence `arch: x86_64`) and ExecutionUnitIsa (the EU kernels). It registers as `intel-gen4` for the 15 device IDs of the table
(`register: hardware::intel_gen4::register_intel_gen4`); a bound instance brings the GT up and runs batches on the render and video rings,
and offers the identification and sensor view `IGpuProbe` through `probe()` (N4); the display (H1), 3D (G13) and video (I1c)
interfaces are not offered yet. **It has never run on hardware**; everything is checked against register models written from
the document.

State: wave 2 second round, implementation pass 1, ended with items open (see the checklist and "Remaining work"). This pass worked
the reviewer's defects: the 3D side of G12 (the setup, decomposition and clip kernels assembled with the EU unit's builder and run on an
EU model in the tests, the VS and pixel kernels through the EU unit's shader back end with the state glue and the VS-to-pixel link) and
the DRPS roll-back of MEMMODECTL/MEMINTREN when enable fails after step 7. The unit now needs ExecutionUnitIsa (`needs:` in
`Driver.unit`). Before that: implementation pass 6 of at most 6 and an independent review. The review added `IntelGen4Probe` (N4), switched the energy monitor off again when its initialisation fails after the enable, and ran
every threaded test under TSan. Pass 6 added the kernel
side of the media companion (`IntelGen4Media`, generated `IntelGen4MediaTables.hpp`): the media pipeline state and objects, the
3D-to-media sequence of 2.2 with quirk 48's CACHE_MODE_1 toggle and loader vertex state, MPEG-2 VLD (refused on the 965G, quirk 49),
the six AVC BSD commands with the phantom slice, the 4.6 buffer sizes and the 4.8 command-buffer end. Pass 5 added the Ironlake power management of 15.3 and 15.4
(DRPS on mobile parts, the energy monitor on every Ironlake) started by the core after the interrupts and undone before suspend, the
PCU-event mask in the interrupt object, and section 16 as a generated table with predicates (quirk 23's idle wait in `unmap`, quirk 34's
nearest filtering in `fit_sampler_to_format`). Pass 2 added interrupts, reset, submission, surface layout and
the BLT commands. Pass 4 added the 3D state of section 11 that the kernel side builds: STATE_BASE_ADDRESS and the batch prologue, the
draw-state block (pointers, binding tables, URB, CURBE), vertex fetch and primitives, the VS/GS/CLIP/SF/WM/CC unit states and viewports,
surfaces, binding tables, samplers, border colours, the depth buffer, the flush tracker of 11.15 and the queries of 11.16. Pass 3 added the memory side (stolen memory, the reserved hole, the firmware's GTT entries, swizzle, the Ironlake
DISP_ARB_CTL bit, snooped entries, the state buffer of 9.5), the PCI configuration space adapter, the GPU core that runs 7.1 on
`IntelMemGt` with resume (7.6) and recovery (10.6), the device instance and the registration, and the whole-board model.

## Checklist

Section numbers are those of the hardware document. An item is ticked only when the document's behaviour for it is implemented in full
and covered by a host test (exact register sequences, every timeout, all-ones devices, failure paths). Items are in bring-up order (the
order of section 7 and of the implementation checklist of section 18, whose item numbers are given as "18.n").

### A. Tables and identification (1, 5, companions)

- [x] A1 `generate_tables.py`: `IntelGen4DeviceTable.hpp` from the PCI table of section 1 (15 IDs, host bridges, group, mobile).
- [x] A2 `IntelGen4Commands.hpp` from Gen4Gen5.Commands.md: 8 enumerations, 16 structures, 33 commands, every field per generation
      (gen 4, 4.5, 5), header and length checked against the summary table by the generator.
- [x] A3 `IntelGen4Formats.hpp` from Gen4Gen5.Formats.md (169 surface formats with the per-generation capability columns).
- [x] A4 `IntelGen4Registers.hpp`: the registers of sections 4, 5 and 15 (prose tables, hand-written).
- [x] A5 Feature table of section 1 per group (video ring, EUs, threads, URB size, PLN, status page addressing, reset disturbs
      display, DRPS on Ironlake mobile only); `GenIndex`; the `intel_mem::IntelMemDevice` for MemoryAndSubmission (18.1).
- [x] A6 `IntelGen4Pack.hpp`: field packer over the generated tables (absent fields accept only 0, width and alignment checks, 64-bit
      fields), `unpack` for tests and validators.

### B. Bus resources (4)

- [x] B1 BAR 0 layout per group (965: 512 KiB registers, GTT at +512 KiB, 1 MiB; G4X/ILK: 2 MiB, GTT at +2 MiB, 4 MiB) and the probed
      size check.
- [x] B2 Aperture size from MSAC bits 2:1 (value 2 illegal).
- [x] B3 Interrupt kind: MSI on Ironlake only, INTx before (section 4, Interrupt).
- [x] B4 Host-bridge confirmation against the table (18.1).
- [x] B5 BAR 0 sized (decoding off during the probe, BAR and command put back) and mapped, the aperture from MSAC (BAR 2's size when
      MSAC holds the illegal value), GMCH_CTRL/BSM through `IntelMemStolen`, every driver buffer below 4 GiB (inside the 36-bit limit)
      (`IntelGen4Instance`, `IntelGen4PciConfigSpace`, `probe_memory_bar`). BAR 2 is sized, not mapped: see E4.

### C. Access patterns (6)

- [x] C1 `IntelGen4Mmio`: the Ironlake wake write before every access, including the 8- and 16-bit ones the library's uncore lacks
      (18.7); masked set/clear without read-modify-write; posting reads; the 64-bit counter read.

### D. Initialization (7)

- [x] D1 The order of 7.1 on `IntelMemGt` with this unit's `IIntelMemGtHooks` (`IntelGen4Core`): the flush page, the GTT, swizzle
      detection and the kept PGTBL_CTL, interrupt reset, clock gating and DISP_ARB_CTL, the sanitising reset (G4X/ILK always; 965 only
      with a display side that saves the display), rings and status pages, workarounds, interrupts. Every step's failure leaves nothing
      enabled or allocated (tested at every allocation). The chipset flush page is set up before the GTT, because the fill needs it.
- [x] D2 GTT (7.2) through MemoryAndSubmission: scratch page, fill, enable, PGTBL_CTL2 cleared on G4X/ILK, the firmware's entries into
      stolen memory kept (`find_firmware_mappings`), GGTT 0 and 1 included (the library reserves them: written back after the fill);
      what the library lacks is in the open gaps.
- [x] D3 Ring bring-up of 7.3 (`IntelGen4Engine::start`): clear with HEAD = TAIL first, physical status page with bits 35:32 on the 965,
      GGTT page read back on G4X/ILK, HWSTAM 0xFFFFFFFD on the render ring only, HEAD retried 50 ms, HEAD == TAIL check, CTL valid 5 ms,
      MI_MODE run, the real tail last; the 20 ms reset-path clear retry; stop (MODE_IDLE 1 ms busy then 100 ms, empty ring tolerated).
      Diagnosis with CTL/HEAD/TAIL/START on failure.
- [x] D4 Clock gating of 7.4 per group (render side; DEUC as a 16-bit access).
- [x] D5 Register workarounds of 7.5 in the table's order; MI_MODE bit 6 read back except on the 965G.
- [x] D6 Ironlake DISP_ARB_CTL tile-surface swizzle bit (9.4): bit 13 (`program_swizzle_bit`), at init, after every reset and on
      resume. The position is taken from the sibling documents (open gaps).
- [x] D7 Suspend and resume (7.6): requests drained (1 s per ring, refused otherwise), interrupts and rings stopped; on resume the kept
      PGTBL_CTL between two GFX_FLSH_CNTL writes first (the 965 enable bit checked), the error clearing, then the GT's resume (GTT
      rewrite, fences, the engines step with interrupt reset, clock gating, swizzle bit, rings, workarounds, interrupts). No golden
      context: the unit does not use logical contexts (10.5).

### E. Memory (9)

- [x] E1 Stolen exclusions, the 965 GTT in stolen memory, the G4X reserved hole through `IntelMemStolen`; the Ironlake hole added by
      the unit (`apply_ironlake_stolen_hole`, the library has none); every case of 5.6 decoded (`decode_stolen_reserved`).
- [x] E2 Tiling rules of 9.2 (`IntelGen4Surface`: pitch per tiling, depth Y only, scan-out not Y, 128-bit targets not Y, fence pitch
      128 B to 128 KiB, the reference's choice per use).
- [x] E2b Snooped ("system cached") GTT entries on G4X/ILK only (9.1, `gtt_cache_level`): the 965 always gets uncached entries, since
      the library would set the snoop type on it too; the G4X/ILK status pages are snooped.
- [x] E3 Mipmap and array layout of 9.3 (`IntelGen4Surface`: 2D layout, QPitch, 3D layout, cube maps per generation, limits, pitch and
      size per tiling, texel offsets in X and Y tiles).
- [ ] E4 Bit-6 swizzle: done (`detect_swizzle` with the 16-bit DRB reads of 9.4, every DCC row, DCC2 bit 20; `swizzle_offset`,
      `swizzle_needs_pinning`). Fences: pinned, released and restored through the library (`IntelGen4Core::fences()`). Open: CPU
      access to tiled buffers through the aperture needs BAR 2 mapped write-combining, which the driver services cannot do
      (integration request R6).
- [x] E5 Driver-side buffers of 9.5: status pages (physical on the 965, the line invalidated before each read since HWS_PGA is not
      snooped there), the GGTT scratch page, the PIPE_CONTROL scratch page, rings; `IntelGen4StateBuffer` with the 9.5 alignment per
      state kind and the command/state buffer sizes. No default context image (contexts are not used, 10.5).

### F. Submission (10)

- [x] F1 MI_FLUSH per generation (bit 5 only on G4X/ILK; see open gaps for the companion conflict) and PIPE_CONTROL with every rule of
      10.2 (post-sync alignment and GGTT bit, depth stall vs write flush, counts vs write flush, Ironlake depth-cache inhibit and
      pixel-scoreboard stall).
- [x] F2 The request of 10.4: invalidating flush (MI_FLUSH, PIPE_CONTROL, 12 MI_FLUSH, PIPE_CONTROL, MI_FLUSH), batch start
      0x18800180/0x18800080, breadcrumb (16 or 8 dummy stores, 8 real ones, user interrupt), qword padding; video ring form.
- [x] F3 Logical context switch of 10.5 (save extended, restore extended or inhibit, the forced restore through the default image, the
      Ironlake suspend-flush brackets).
- [x] F4 Ring space and wrap through `IntelMemRing` honouring 10.3 (`IntelGen4Submission`: software HEAD from retired requests, HEAD
      register read only when that is not enough, 64 outstanding requests, sequence numbers that skip 0).
- [x] F5 Completion: status page dword 0x40 (atomic reads, wrap-safe compare); waiting of 14.3 (compare, unmask, compare, sleep in
      100 us steps, the pump for polling), failed requests reported.
- [x] F6 Hang handling helpers of 10.6: RING_WAIT release, the register capture before reset.
- [x] F7 Hang check on ACTHD (stalled ACTHD and sequence between two checks; RING_WAIT released instead) and recovery: reset
      (`IntelGen4Reset`), then `IntelGen4Submission::recover` (HEAD past the guilty request, its number written and remembered as failed,
      the context tag returned for invalidation, the ring restarted with the reset-path clear). The device's call order (reset, recover
      per ring, 7.5, DISP_ARB_CTL, interrupts) is `IntelGen4Core::recover`. On a full reset the oldest request of an innocent ring is
      abandoned too (the reset takes every ring).

### G. Rendering state (11)

- [x] G1 STATE_BASE_ADDRESS and the pointers of 11.1; the batch prologue of 11.2 (PIPELINE_SELECT, SBA, invariant state)
      (`IntelGen4Pipeline`: every modify enable, the bounds, the Ironlake instruction base, the draw-state block with the Ironlake MI_FLUSH
      before 3DSTATE_PIPELINED_POINTERS, validated before anything is written).
- [x] G2 URB allocation of 11.3: three tiers (chip preferred, table preferred, minimum), fences, URB_FENCE 64-byte erratum padding (in
      batch dwords, margin `> 12`), CS_URB_STATE.
- [x] G3 CURBE of 11.4: layout (WM, clip planes with the six fixed planes, VS at least one unit), contents, CONSTANT_BUFFER valid/empty,
      the 965 source-depth workaround (GLOBAL_DEPTH_OFFSET_CLAMP 0).
- [x] G4 Vertex fetch (11.5, `IntelGen4VertexFetch`): vertex buffers (end = last valid byte on Ironlake, Max Index before; see open
      gaps), elements (component fill, the no-attribute element, VertexID/InstanceID, the edge flag last), fetch-format choice with the
      CPU fix-ups, index buffer, 3DPRIMITIVE, and the primitive plan for quads, quad strips, polygons and line loops (GS or converted).
- [x] G5 VS state (11.6, `IntelGen4UnitState`) with the Ironlake rules and the 965 negative-W erratum flag (the kernel side is G12).
- [x] G6 GS state (11.7), clip state with guard band and user-clip flags (11.8), SF state and viewport (11.9): thread and entry rules,
      line-width rules, provoking vertices, scissor.
- [x] G7 WM state and pixel kernels (11.10: one width on 965/G4X, the Ironlake slot table), colour calculator (stencil write enable,
      dual-source rule, logic ops on UNORM only, alpha test) and CC viewport (11.11); the small state commands (stipples, drawing
      rectangle, constant colour, global depth offset clamp).
- [x] G8 Surfaces and binding tables (11.12, `IntelGen4SurfaceState`: format capability per generation and use, cube faces, null and
      buffer surfaces, the image view of a level with intra-tile offsets and the 965's refusal), samplers (every rule of 11.13) and the
      border colour in each representation.
- [x] G9 Depth and stencil (11.14): 3DSTATE_DEPTH_BUFFER per generation, the null depth buffer, Y tiling enforced (HiZ and separate
      stencil left off on Ironlake, as the document permits).
- [x] G10 Flush rules (11.15, `RenderFlushTracker`: render-cache flush before sampling, MI_FLUSH between 3D and BLT), queries (11.16:
      VF/WM statistics enables, occlusion snapshots, timestamps with the mainline rate per chip).
- [x] G11 BLT commands (11.17, `IntelGen4Blt`): XY_COLOR_BLT and XY_SRC_COPY_BLT from the generated tables, pitch in dwords when
      tiled, byte mask for 32 bpp, large pixels as units, 16384 chunks from tile-aligned bases, the alpha fix-up, every refusal.
- [ ] G12 EU kernels through ExecutionUnitIsa (VS, pixel, SF setup, clip, GS decomposition) (18.16). Partly done (wave 2, pass 1):
      - [x] G12a fixed-function kernels assembled with the EU unit's builder (`IntelGen4FfKernels`, `IntelGen4KernelCode.hpp`): the
            setup kernel of 11.9 (z and 1/w copy, perspective premultiply, the math-unit inverse, triangle, line, point and sprite plane
            equations, flat slots from the provoking vertex in r1.1, one kernel for every class with the topology dispatch, an attribute
            map from VUE slots to the pixel kernel's input order with a staging copy) and the decomposition kernel of 11.7 (quads, quad
            strips, flat polygons, line loops; both provoking-vertex conventions; Ironlake FF_SYNC with the primitive count).
      - [x] G12b the clip kernel of 11.8 (`IntelGen4ClipKernel`): plane mask from the outcodes (user planes from bit 6, every fixed
            plane on the 965's negative 1/W flag and on BAD), Sutherland-Hodgman over index lists read and written through a0,
            linear interpolation of every VUE row, the header and NDC of new vertices, flat-shading copy, fan / line strip / point output
            with allocate-and-complete writes, the empty end, Ironlake FF_SYNC once.
      - [x] G12c VS and pixel kernels through the EU unit's shader back end (`IntelGen4Shaders`: `compile_gen4_shader`, the VS_STATE and
            WM_STATE fields from the metadata, one width per state on 965/G4X, the scratch size, `link_setup` matching VS outputs to
            pixel inputs by semantic into the setup kernel's attribute map).
      - [ ] G12d the media kernels (MPEG-2 VLD/IS with IDCT and motion compensation, AVC-IT/MC): not written yet (I1c waits for them).
      - [ ] G12e the fixed-function kernels and shaders put together in a draw (program cache, state and kernel pointers): part of G13.
- [ ] G13 The upper graphics interface (`IGraphicsDevice` or equivalent) for the user-mode side (18.15).

### H. Display (12)

- [ ] H1 Display through DisplayLegacy (the engine object, modesetting, the display clock gating of 7.4).

### I. Video and other engines (13, Media companion; optional, 18.22)

- [x] I1a Video ring start on G4X/ILK (D3 covers the registers), MI_FLUSH + MI_NOOP flush (D3, F2).
- [x] I1b Media pipeline commands and state (`IntelGen4Media`, Media companion 1 to 4.8): the feature map per group, the URB split
      (fence and CS fence, max threads), VFE_STATE, VFE_STATE_EX with the Ironlake H.264 scoreboard, interface descriptors,
      MEDIA_STATE_POINTERS, MEDIA_OBJECT (generic and IS mode, the IS inline layout and coefficients), MEDIA_OBJECT_EX (scoreboard
      fields on Ironlake only), the 2.2 sequence (MI_FLUSH, the empty 3D URB before Ironlake through an empty SF_STATE, quirk 48's
      CACHE_MODE_1 0x10000000/0x10001000 around PIPELINE_SELECT, the padded URB_FENCE, STATE_BASE_ADDRESS, MEDIA_STATE_POINTERS,
      CS_URB_STATE, STATE_SIP, the 965 loader vertex state, CONSTANT_BUFFER), state changes and the return to 3D; VLD_STATE (the
      965GM erratum on dword 3, no VLD on the 965G: quirk 49) and MEDIA_OBJECT VLD slices; the BSD error registers (read, clear,
      all-ones); AVC_BSD_IND_OBJ_BASE_ADDR, IMG_STATE, QM_STATE, SLICE_STATE (weight 128 through the Ironlake bitmasks), BUF_BASE_STATE,
      AVC_BSD_OBJECT and the phantom slice; the 4.6 buffer sizes, the 4.8 command-buffer end and jump. Every refusal leaves the batch
      untouched (`IntelGen4MediaTest`).
- [ ] I1c Decode through `IVideoCodecDevice`: needs the media EU kernels (VLD/IS kernels, AVC-IT/MC kernels), which wait for G12.

### J. Interrupts (14)

- [x] J1 965/G4X (`IntelGen4Interrupts`): reset and enable of 14.1 (EMR ~0x12 / ~0x3A), user bits masked until a waiter exists,
      the handler with the EIR write-back, the stuck-error toggle through EMR, PGTBL_ER, display bits handed over before the acknowledge.
      Own object instead of the library's (see open gaps).
- [x] J2 Ironlake: GT and DE registers of 14.2, GTIER bits 0 and 5, the PCU event on mobile only, DEIER bit 31 last and cleared while
      the handler runs. (MSI programming itself is the device instance's, N2.)

### K. Power, reset (15)

- [x] K1 Reset of 15.1 (`IntelGen4Reset` over `IntelMemReset`): rings stopped and interrupts masked first, the 965 display saved and
      restored through `IIntelGen4DisplayReset`, three attempts, the G4X VCP gate cleared and read back, the error clearing with stuck
      bits masked in EMR and the master-error identity acknowledged.
- [x] K2 Render standby (15.2): left off; Ironlake state read for diagnosis.
- [x] K3 Ironlake mobile DRPS (15.3, `IntelGen4Drps`): enable steps 1 to 12 in order (PMMISC and TSC1 enables, the 100 ms intervals,
      the 90/80 % thresholds, MEMIHYST, MEMMODECTL's fields, MEMINTREN, VIDSTART from PXVFREQ(fstart) with its posting read, software
      mode, the 10 ms MEMSWCTL wait logged and continued, 1 ms, the start point `fmax + fmin - fstart`, the energy samples, DE bit 25
      unmasked); the set-point handshake (busy: give up and retry later); the PCU event (MEMINTRSTS written back and bit 4 again, the four
      averages, one level up or down within the software limits, kept only when accepted); disable (DE bit 25 masked, MEMSWCTL kept,
      MEMINTREN bit 4 cleared, MEMINTRSTS bit 4, the slowest point, 1 ms, the kept value with the start bit, 1 ms). The core enables it
      after the GT is up, disables it in `stop_engines` (before suspend and stop) and enables it again from step 1 on resume; the
      interrupt routine only notes the PCU event and `pump()`/`service_power()` run the step in thread context. Invalid MEMMODECTL
      fields leave DRPS off and the GPU running (`power_status()`). A failure from step 7 on (a dead register, a refused set point, the
      DE interrupt mask of step 12) writes MEMMODECTL and MEMINTREN back to the values found before enable, so software mode is not left
      programmed with DRPS off (wave 2 review).
- [x] K4 Ironlake energy monitor (15.4, `IntelGen4Energy`): initialisation steps 1 to 8 (the weights of each frequency point packed four
      per dword, points 14 and 15 zero, the fixed EG values, ECR enabled, the fuse factor), the model coefficients from CSIPLL0 and
      DDRMPLL1 (16-bit reads, the kHz and rounding rules), chipset power with the 10 ms rule, graphics dynamic and static power, the MCH
      temperature, graphics power; counters below their previous value re-baseline (section 19: width unknown).

### L. Quirks (16)

- [x] L1 Every quirk of section 16 as a predicate (`IntelGen4QuirkTable.hpp` generated from the table, `IntelGen4Quirks.hpp`) and in
      the path it affects, each with a test (18.21); the map is in "Quirks" below. The media-pipeline quirks 48 and 49 have their
      predicates; their paths are in `IntelGen4Media` (I1b).

### M. Kernel-to-user interface (17)

- [ ] M1 The i915 uAPI layers of MemoryAndSubmission wired to this device (context, execbuffer, GEM), with the Gen4 restrictions.

### N. Device instance and registration

- [x] N1 `tests/FakeIntelGen4Board.hpp`: BAR 0, the bridge's and the device's configuration spaces behind a fake `IPciBus` (BAR sizing,
      GMCH_CTRL, BSM, MSAC, IFPADDR, the reset byte), the flush page, device memory, a command streamer per ring that runs when TAIL is
      written and finds its ring and status page through the GTT the driver wrote; assumptions listed in the file.
- [x] N2 `IntelGen4Instance`: probe by PCI ID, host bridge confirmed, BAR 0 sized and mapped, MSAC, memory decoding and bus mastering
      with INTx off (polled, see R3/R4), DMA claimed, `IntelGen4Core` started; stop gives the command register and the DMA claim back;
      suspend/resume through the core with the command register rewritten first.
- [x] N3 `DriverDescription` (`intel-gen4`, class 0x03, the 15 IDs) and the `register` line in `Driver.unit`; tested through
      `DriverHost`.
- [x] N4 `IntelGen4Probe` (`probe()`, DriverArchitecture.md 4.1): the table name, the instance's status, stolen memory (the usable part
      below the reserved hole) as `vram_bytes`, the Ironlake MCH temperature of 15.4 in millidegrees (-1 on 965/G4X, before the energy
      monitor is up, or when TSFS does not answer). Tested on six devices in `IntelGen4RegistrationTest`.

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| 1, 5, companions (tables) | `generate_tables.py`, `IntelGen4DeviceTable.hpp`, `IntelGen4Commands.hpp`, `IntelGen4Formats.hpp`, `IntelGen4Registers.hpp`, `IntelGen4Pack.hpp` | `IntelGen4DeviceTest`, `IntelGen4MiTest` | complete |
| 1, 4 identification and bus resources | `IntelGen4Device.hpp/.cpp`, `IntelGen4PciConfig.hpp/.cpp` | `IntelGen4DeviceTest`, `IntelGen4MemoryTest` | complete against the register model |
| 5.6, 7.2, 7.6, 9.1, 9.4, 9.5 memory | `IntelGen4Memory.hpp/.cpp` | `IntelGen4MemoryTest` | complete against the register model; aperture CPU mapping open (E4) |
| 7.1, 7.6, 10.6 the GPU core | `IntelGen4Core.hpp/.cpp` | `IntelGen4CoreTest` (threads) | complete against the board model |
| 6 access patterns | `IntelGen4Mmio.hpp` | `IntelGen4SetupTest` | complete against the register model |
| 7.3 ring bring-up, 10.6 capture | `IntelGen4Engine.hpp/.cpp` | `IntelGen4EngineTest` | complete against the register model |
| 7.4, 7.5, 15.2 | `IntelGen4Setup.hpp/.cpp` | `IntelGen4SetupTest` | complete against the register model |
| 9.2, 9.3 tiling and layout | `IntelGen4Surface.hpp/.cpp` | `IntelGen4SurfaceTest` | complete (hand-worked values) |
| 10.2, 10.4, 10.5 commands, request, contexts | `IntelGen4Mi.hpp/.cpp` | `IntelGen4MiTest` | complete |
| 10.3, 10.4, 10.6, 14.3 submission | `IntelGen4Submission.hpp/.cpp` | `IntelGen4SubmissionTest` | complete against the register and command-streamer models |
| 11.3, 11.4 URB and CURBE | `IntelGen4Urb.hpp/.cpp` | `IntelGen4UrbTest` | complete |
| 11.17 BLT | `IntelGen4Blt.hpp/.cpp` | `IntelGen4SurfaceTest` | complete |
| 14 interrupts | `IntelGen4Interrupts.hpp/.cpp` | `IntelGen4InterruptsTest` | complete against the register model; display bits through `IIntelGen4DisplayInterrupts` |
| 15.1 reset | `IntelGen4Reset.hpp/.cpp` | `IntelGen4ResetTest` | complete against the register model and a model of config byte 0xC0 |
| 11 fixed-point, half floats, kernel pointers | `IntelGen4StateCommon.hpp/.cpp` | `IntelGen4PipelineTest` | complete |
| 11.1, 11.2, 11.15, 11.16 bases, prologue, draw state, flushes, queries | `IntelGen4Pipeline.hpp/.cpp` | `IntelGen4PipelineTest` | complete (hand-worked dwords) |
| 11.5 vertex fetch, primitives | `IntelGen4VertexFetch.hpp/.cpp` | `IntelGen4VertexFetchTest` | complete (hand-worked dwords) |
| 11.6 to 11.11 unit states, viewports | `IntelGen4UnitState.hpp/.cpp` | `IntelGen4UnitStateTest` | complete (hand-worked dwords) |
| 11.12 to 11.14 surfaces, samplers, depth | `IntelGen4SurfaceState.hpp/.cpp` | `IntelGen4SurfaceStateTest` | complete (hand-worked dwords) |
| 15.3 DRPS | `IntelGen4Drps.hpp/.cpp` (with `IntelGen4Interrupts::set_pcu_event`, `IntelGen4Core::service_power`) | `IntelGen4PowerTest` (threads), `IntelGen4CoreTest`, `IntelGen4InterruptsTest` | complete against the register model |
| 15.4 energy monitor | `IntelGen4Energy.hpp/.cpp` | `IntelGen4PowerTest` | complete (hand-worked numbers) |
| 16 quirks | `generate_tables.py` -> `IntelGen4QuirkTable.hpp`, `IntelGen4Quirks.hpp`, the paths listed under "Quirks" | `IntelGen4QuirksTest` and the tests listed there | complete |
| 11.7, 11.8, 11.9 fixed-function kernels | `IntelGen4FfKernels.hpp/.cpp` (setup, GS), `IntelGen4ClipKernel.hpp/.cpp`, `IntelGen4KernelCode.hpp` | `IntelGen4FfKernelTest`, `IntelGen4ClipKernelTest` (run on `tests/FakeIntelGen4Eu.hpp`) | complete against the EU model: plane equations and clipped vertices compared with float references on 965G, G45, Ironlake |
| 11.6, 11.10 VS and pixel kernels | `IntelGen4Shaders.hpp/.cpp` (the EU unit's `IntelEuShaderBackend`) | `IntelGen4ShaderTest` | glue complete; the kernels are the EU unit's |
| 11 draw with kernels, upper interface | - | - | not written (G12d, G12e, G13) |
| Media companion 1 to 4.8 | `generate_tables.py` -> `IntelGen4MediaTables.hpp`, `IntelGen4Media.hpp/.cpp` | `IntelGen4MediaTest` | complete (hand-worked dwords, BSD errors against the register model); decode needs G12's kernels |
| 12, 17 | - | - | not written (H1, M1) |
| Device instance, registration | `IntelGen4Instance.hpp/.cpp` | `IntelGen4RegistrationTest` (through `DriverHost`) | complete against the board model |
| Upper interface: probe (4.1 of the contract) | `IntelGen4Instance.hpp/.cpp` (`IntelGen4Probe`) | `IntelGen4RegistrationTest` | complete against the board model; display, 3D and video interfaces not offered (H1, G13, I1c) |
| EU model | `tests/FakeIntelGen4Eu.hpp`: a fixed-function thread on the EU unit's shader machine (`tests/FakeIntelEuShaderMachine.hpp`, written by that unit's agent from ExecutionUnitIsa.md) with the URB write and FF_SYNC rules of 11.11.4 and 11.12.10 (FFTID, NoMask, handle ownership, complete before EOT, at most 14 rows, Ironlake FF_SYNC before the first write), JMPI, and the address register and register-indirect operands the shared machine lacks | the kernel tests | the URB side is written by this unit's agent |
| Models | `tests/FakeIntelGen4Rig.hpp` (BAR 0 with masked registers and the ring idle bit), `tests/FakeIntelGen4Gpu.hpp` (a command streamer that runs the ring from HEAD to TAIL, written from 10.1 to 10.4 with its assumptions listed), `tests/FakeIntelGen4Board.hpp` (the whole machine: configuration spaces, BARs, flush page, resets, streamers on TAIL) | all | the models are written from the document by the same agent as the driver |

Structural decisions: the unit has its own interrupt object and its own ring bring-up instead of the library's generic ones, because
14.1/14.2 and 7.3 differ from them (open gaps); the library's software ring (`IntelMemRing`) and reset handshakes (`IntelMemReset`) are
reused. Recovery is split: `IntelGen4Reset` does the device side of 15.1, `IntelGen4Submission::recover` the ring side of 10.6.

## Quirks

Section 16 by number: where each is carried out, and the test that checks it. Every row's predicate is also checked against a hand-written
matrix of all 15 devices with and without VT-d in `IntelGen4QuirksTest`.

| # | Code | Test |
|---|---|---|
| 1-4 | `apply_workarounds` (`IntelGen4Setup`), 7.5 table order; MI_MODE bit 6 not read back on the 965G | `IntelGen4SetupTest` |
| 5 | ECOSKPD in `apply_workarounds`; the CURBE re-emitted per batch (`IntelGen4Urb`, no contexts) | `IntelGen4SetupTest`, `IntelGen4UrbTest` |
| 6-9 | `apply_clock_gating` per group | `IntelGen4SetupTest` |
| 10 | MI_ARB_STATE trickle-feed disable in `apply_clock_gating` (965G, 965GM) | `IntelGen4SetupTest` |
| 11 | `IntelGen4Mmio` wake write before every access, all widths | `IntelGen4SetupTest`, `IntelGen4PowerTest` |
| 12 | physical HWS_PGA with bits 35:32 in 7:4 (`IntelGen4Engine::start`, `Features::physical_status_page`) | `IntelGen4EngineTest`, `IntelGen4CoreTest` |
| 13 | breadcrumbs with MI_STORE_DWORD_INDEX only (`IntelGen4Mi`) | `IntelGen4MiTest` |
| 14 | 20 ms reset-path HEAD clear retry (`IntelGen4Engine`) | `IntelGen4EngineTest` |
| 15 | 50 ms HEAD retry at ring start (`IntelGen4Engine`) | `IntelGen4EngineTest` |
| 16, 17 | the request of 10.4 (`IntelGen4Mi`) | `IntelGen4MiTest`, `IntelGen4SubmissionTest` |
| 18 | MI_SUSPEND_FLUSH brackets (`IntelGen4Mi`) | `IntelGen4MiTest` |
| 19, 20 | `IntelGen4Reset` (VCP gate on G4X, the display saved on the 965) | `IntelGen4ResetTest` |
| 21 | INTx before Ironlake (`uses_msi`, `IntelGen4Instance`) | `IntelGen4DeviceTest`, `IntelGen4RegistrationTest`, `IntelGen4QuirksTest` |
| 22 | the GTT window is always the uncached BAR 0 mapping; `gtt_write_combining_allowed` | `IntelGen4QuirksTest` |
| 23 | `IntelGen4Core::unmap` waits for idle | `IntelGen4CoreTest` (`test_unmap_waits_for_idle`) |
| 24, 25, 26 | URB_FENCE padding, VS CURBE unit, the 965 source-depth workaround (`IntelGen4Urb`) | `IntelGen4UrbTest`, `IntelGen4PipelineTest` |
| 27 | MI_FLUSH before 3DSTATE_PIPELINED_POINTERS (`IntelGen4Pipeline`) | `IntelGen4PipelineTest` |
| 28-31 | VS, CLIP, SF and CC rules (`IntelGen4UnitState`) | `IntelGen4UnitStateTest` |
| 32, 33 | tiling rules (`IntelGen4Surface`, `emit_depth_buffer`) | `IntelGen4SurfaceTest`, `IntelGen4SurfaceStateTest` |
| 34 | `fit_sampler_to_format` (nearest for formats the generation cannot filter) | `IntelGen4SurfaceStateTest` |
| 35 | 3D-style cube layout (`IntelGen4Surface`) | `IntelGen4SurfaceTest` |
| 36 | `swizzle_needs_pinning` | `IntelGen4MemoryTest` |
| 37 | `IntelGen4Blt` | `IntelGen4SurfaceTest` |
| 38 | the primitive plan (`IntelGen4VertexFetch`) | `IntelGen4VertexFetchTest` |
| 39, 40, 45 | `pipe_control` rules (`IntelGen4Mi`) | `IntelGen4MiTest` |
| 41 | the negative-W flag (`IntelGen4UnitState`) | `IntelGen4UnitStateTest` |
| 42 | `program_swizzle_bit` at init, after reset, on resume | `IntelGen4MemoryTest`, `IntelGen4CoreTest` |
| 43, 44 | stolen exclusions (`IntelGen4Memory`, the library) | `IntelGen4MemoryTest`, `IntelGen4CoreTest` |
| 46, 47 | HiZ and separate stencil never enabled (`emit_depth_buffer`) | `IntelGen4SurfaceStateTest` |
| 48 | `emit_media_pipeline`: CACHE_MODE_1 bit 12 set before and cleared after PIPELINE_SELECT media, and the media loader's vertex buffer and elements, on 965G and 965GM | `IntelGen4MediaTest`, `IntelGen4QuirksTest` |
| 49 | `media_mode_supported(I965G, Vld)` false: VFE_STATE in VLD mode, VLD_STATE and VLD slices refused (Unsupported) on the 965G | `IntelGen4MediaTest`, `IntelGen4QuirksTest` |

## Never run on hardware

Everything: no Gen4/G4X/Ironlake machine and no QEMU model of these GPUs is available. In particular: the 50 ms HEAD retry and the 20 ms
reset-path clear on a real G45; the URB_FENCE padding (section 19 lists the hardware test); MI_MODE bit 6 on a 965G; the Ironlake wake
write before narrow accesses; the RING_WAIT release of 10.6 (no reference driver exercises it); the stuck-error toggle through EMR; the
three reset attempts; QPitch for compressed arrays; all of DRPS (the start point, the MEMSWCTL handshake, the TSC1 access width) and
every energy estimate.

The unit is x86-64 only (`arch: x86_64`, DisplayLegacy is x86-64 only). It is not listed in `src/Hardware/Driver/Units.list`, so no
kernel image contains it yet; once listed, the x86-64 kernel's `DriverHost` binds it to the graphics function at 00:02.0 through the
registry, and `GpuPool::bind_unit_driver` takes its `probe()` (it offers no `display()`).

## Open gaps

| Gap | Cause |
|---|---|
| MI_FLUSH bit 5 on G4X | The Commands companion lists "Indirect State Pointers Disable" for generation 5 only; 10.4 uses 0x02000022 on G4X. The unit follows 10.4 (bit 5 on G4X and Ironlake, refused on the 965). Needs a hardware check or the G45 PRM. |
| DISP_ARB_CTL tile-surface swizzle bit (D6) | 9.4 points to DisplayLegacy.md, which does not give the bit position. The unit sets bit 13, the position Gen6SandyBridge.md and DisplaySkylakeAndLater.Registers.md give for DISP_TILE_SURFACE_SWIZZLING in the same register; decided by inference, not verified for Ironlake (R1 still asks the document to say it). |
| Library: undefined GTT size codes | `decode_gtt_size` refuses a size code the table does not list (Invalid), where the document says to leave PGTBL_CTL alone and assume 512 KiB. The start then fails at "configuration". |
| Library: desktop DRB reads | The library compares C0DRB3/C1DRB3 with 32-bit reads; 9.4 reads them as 16-bit registers. The unit uses its own `detect_swizzle` with 16-bit reads. |
| Library: G4X reserved hole | `probe_stolen` takes the hole when bit 0 is set, without the "address 2 nonzero" condition of 5.6. Not changed (library file); the unit's `decode_stolen_reserved` follows 5.6 and is used for Ironlake. |
| Library: no Ironlake hole | `probe_stolen` has no Ironlake reserved hole; the unit applies it (`apply_ironlake_stolen_hole`, stolen memory unusable when the hole lies outside). |
| Library: GTT enable on resume | The library's legacy GTT enable re-reads PGTBL_CTL instead of writing the kept value; the unit writes it first (7.6 step 1), so the library's read finds it. |
| Library: snoop bits on the 965 | `ggtt_encode` sets the snooped type for `CacheLevel::Cached` on the 965 too, which has no snooping; the unit never asks for it there. |
| Library: GGTT pages 0 and 1 | `IntelMemGgtt` reserves the first two pages and refuses a preserve range that covers them; the firmware framebuffer usually starts at GGTT 0. The unit hands the library the range from page 2 and writes the first entries back itself after the fill (then the TLB flush). After a resume the library's restore writes scratch there again; the boot framebuffer is the display unit's by then. |
| PCI configuration narrow writes | `IPciBus` has 32-bit cycles only; the adapter does byte and word writes as dword read-modify-write with the status half written as zeros (write-one-to-clear). GDRST (0xC0) writes therefore also rewrite 0xC1 to 0xC3 with what they held. |
| Free bus page for IFPADDR | If the firmware left IFPADDR off, the unit needs a free bus address to put the flush page at; the services have no allocator for one (R2), so the start fails at "chipset flush page". |
| Interrupt delivery | 965/G4X INTx is not delivered to units on x86-64, and Ironlake MSI needs the message address (R3, R4); the unit polls in its waits and switches INTx assertion off. |
| VT-d state | `vtd_active` is passed as false: the services do not say whether the IOMMU translates for the function (R5). It only changes library workaround choices for these chips. |
| Aperture CPU access | BAR 2 is sized but not mapped: write-combining mappings are not offered by the services (R6). Tiled CPU access through fences (E4) waits for it. |
| Ring bring-up versus `IntelMemRingEngine::start` | The library's sequence writes HWSTAM all-ones on every ring, polls START with CTL and does not set HEAD = TAIL first; 7.3 differs, so the unit has `IntelGen4Engine`. Recorded so the two are not merged by mistake. |
| Interrupts versus `IntelMemInterrupts` | The library's I9xx scheme keeps the user interrupt unmasked from enable() on and has no EMR, master-error or display handling; its Ironlake scheme leaves DEIER to the family unit. 14.1/14.2 need all of it, so the unit has `IntelGen4Interrupts` and does not use the library's object on these chips. |
| EIR clearing in 15.1 | 15.1 says "EIR = 0", 5.3 says EIR is write-one-to-clear. The unit writes back the value it read (which clears per 5.3) and treats what stays set as stuck. |
| 15.1 stuck errors on Ironlake | 15.1 acknowledges with "IIR = bit 15"; Ironlake has no 0x20A4 IIR. The unit writes GTIIR bit 3 (the GT master error of 5.4). Decided, not verified. |
| G4X VDECCLK_GATE_D after reset | The library restores the value it found; 15.1 step 5 wants bit 4 clear and a posting read. The unit clears bit 4 if still set and reads the register back after the library returns. |
| Hang-check interval | 10.6 gives no interval: `check_hang()` is periodic at the caller's rate; a ring is hung when ACTHD and the sequence did not move between two checks. |
| QPitch for compressed arrays | 9.3 says `h(0) + h(1) + 11 * 2` and "11 times the vertical alignment"; for compressed formats the alignment is a block. The unit uses 22 rows rounded up to the block height, as the formula reads. |
| URB tiers | 11.3 step 1 "the preferred (larger) counts for the chip", step 2 "the table's preferred counts": read as the chip's VS/SF counts, then the base column (VS 32, SF 8), then the minimum. |
| Models written by the driver's author | `FakeIntelGen4Gpu.hpp` and the rig were written by the same agent as the driver code, not independently (section 7.2). |
| TSan | The check script has no TSan mode. The threaded tests (`IntelGen4CoreTest`, `IntelGen4PowerTest`, `IntelGen4InterruptsTest`, `IntelGen4SubmissionTest`, `IntelGen4RegistrationTest`) were built by hand with `-fsanitize=thread` in `build/hosttmp/gen4tsan/` during the review: all pass, no reports. |
| Probe memory size | An integrated GPU has no memory of its own; `vram_bytes` reports the usable stolen memory (5.6, 7.2), which is what the firmware set aside for it. |
| VERTEX_BUFFER_STATE dword 2 before Ironlake | The Commands companion gives "Max Index" there on 965/G4X, not an end address; 11.5 only says "end = last valid byte". The reference user-mode driver writes an end address only on Ironlake; the unit writes Max Index 0 on 965/G4X (read from the reference, not verified). |
| Shadow comparison sense | 11.13 does not say in which order the sampler compares. The reference's comment says the hardware returns 0 when "texel OP ref", so the unit swaps and negates the API function (`prefilter_operation`). Fact taken from the reference, not verified. |
| Edge-flag element | The companion's VERTEX_ELEMENT_STATE has no edge-flag enable bit on these generations; the unit puts the edge flag in the last element (stored to the VUE like any other). |
| Negative-W clip test | The companion lists the CLIP_STATE negative-W bit for G4X and Ironlake; 11.8 describes it as a G4X fix. The unit sets it on G4X only. |
| Clip mode 5 | 11.8 names kernel clip (5); the companion's enumeration lists 0 to 4. The unit accepts 5. |
| Independent alpha in surfaces | 11.12 mentions an independent-alpha bit; RENDER_SURFACE_STATE in the companion has none. The colour calculator's independent-alpha enable is used instead. |
| Line loops | 11.5 lists line loops among the GS-only primitives; the unit sends them to the GS only with flat shading (for the provoking vertex of the closing line) and otherwise draws the hardware's LINELOOP topology. Interpretation, not verified. |
| 3-component 8/16-bit integer formats | Fetched as the 4-component form (11.5's CPU fix-up), so the fetch reads one component past the last vertex; the caller must pad the buffer by one element. |
| Line stipple inverse repeat | 11.9 gives 1/repeat in u1.13 without a rounding rule; the unit truncates (8192 / repeat). |
| Non-smooth line width | Rounded, minimum 1 (the document gives the 1.5 minimum for smooth lines only). |
| Ironlake WM slots | Slot n is programmed in Kernel Start Pointer n (pointers 1 and 2 at dwords 8 and 9); pointer 3 is unused. Read from the companion's layout. |
| 965 timestamp rate | Mainline counts at FSB / 4; the FSB comes from the MCHBAR CLKCFG register, which the services do not expose. `timestamp_delta_ns` takes the FSB as an argument and reports Unsupported without it. |
| Depth image not at a tile boundary | On every generation the unit refuses (Unsupported) a depth level/slice whose image does not start on a tile; the caller renders through a temporary. The coordinate-offset fields of Ironlake are left 0. |
| WM "uses source W" | 11.10 mentions it; the companion has no such field in WM_STATE. Not set. |
| TSC1 access width | 15.3 step 2 says "16-bit read-modify-write" of TSC1, an 8-bit register at the odd offset 0x11001 (a misaligned 16-bit cycle). The unit sets bit 0 with an 8-bit read-modify-write: the same bit, no write to 0x11002. Not verified on hardware. |
| DEIMR bit 25 before DRPS | 14.2 lists DE bit 25 in the enable step on mobile parts; 15.3 step 12 unmasks it when DRPS starts and the disable masks it. The unit sets DEIER bit 25 at enable and keeps it masked in DEIMR until DRPS unmasks it (the choice survives a reset and a resume's enable). |
| DRPS start point refused | 15.3 says nothing about a busy MEMSWCTL at step 10. The unit keeps going and takes the current level from MEMSTAT bits 7:3 (clamped to the range); a later event moves it. |
| DRPS range check | The unit refuses (Invalid, nothing past step 5 written) a MEMMODECTL whose fmax field is above its fmin field or whose fstart lies outside them; the document assumes a valid range. |
| DRPS limits | The software limits survive disable and enable while they fit the range MEMMODECTL gives; otherwise the whole range again. |
| Energy monitor on Ironlake desktop | 15.4 does not say mobile only and its static-power formula has a desktop branch: the unit runs the monitor on every Ironlake and DRPS on mobile parts only. |
| PXVFREQ pre divider 0 | 15.4's frequency `divider * 133333 / (pre << post)` divides by 0 for a pre divider of 0; the unit gives such a point 0 kHz (weight 0). |
| Unknown CSIPLL0 / DDRMPLL1 codes | A code the 15.4 lists do not contain gives bus or memory frequency 0: c_m 0 and no coefficient row (m = c = 0), as a missing match does in the document. |
| Static power below 0 | The formula's `corr` is negative for a small voltage code; the reference computes it unsigned. The unit reports 0 mW. |
| Static power point | 15.4 says "the VID of the current frequency point"; the unit reads the point from MEMSTAT bits 7:3 (also right when DRPS is off, on desktop parts). |
| Energy counter wrap | Section 19: the width is unknown. A chipset total or GFXEC below the previous sample is taken as the new baseline and the previous estimate returned. |
| Quirk 23 needs R5 | The unit waits for every ring to idle before removing GGTT entries on Ironlake mobile with VT-d (1 s, then Timeout with the entries kept). The device instance passes `vtd_active = false` until the driver layer says whether the IOMMU translates (R5), so the wait is tested through the core only. |
| Quirk 48 stepping | "965G B/C": the PCI revision does not tell steppings apart (section 1), so the predicate covers every 965G; the toggle is harmless elsewhere. Its path is `emit_media_pipeline`. |
| Media 2.2 step 1.5 | The companion gives two forms of emptying the 3D URB before Ironlake; the unit uses the PRM's (3DSTATE_PIPELINED_POINTERS with an empty SF_STATE from `build_empty_sf_state`, then a URB_FENCE with empty VS/GS/CLIP/SF sections), so the caller passes the 3D unit pointers of its batch. Interpretation, not verified. |
| Media CACHE_MODE_1 values | Quirk 48 is carried out with the companion's values 0x10000000 before and 0x10001000 after PIPELINE_SELECT (bit 12 with its mask bit 28). The order as the companion gives it; not verified on hardware. |
| Media loader vertex state | 965G/965GM: one vertex buffer of pitch 0x20 and two elements of format 0x002 at offsets 0 and 16, read from the companion's description; the offsets are an interpretation. |
| Media CS fence | The URB_FENCE CS fence is the URB size (CS entries after the VFE section); the companion does not name the value. |
| AVC SLICE_STATE layout | The unit writes the lists at fixed positions (refs L0 2-9, L1 10-17, weights L0 18-65, L1 66-113), ends the command after the last present list and fills earlier absent lists with non-existing references and zero weights; the companion's "not for I slices" is left to the caller. Interpretation. |
| AVC weight 128 on G4X | Ironlake takes weight 128 through the AVC_BSD_OBJECT bitmasks; the companion gives no remapping for G4X, so the unit refuses it there (Unsupported). |
| AVC encryption | AVC_BSD_OBJECT's encrypted mode and AES counter are not offered: there is no protected memory path. The fields stay 0. |
| Field pictures | The vertical position halving for field pictures (MPEG-2 and AVC) is the caller's; the commands take the positions as given. |
| GRF register blocks | The companion's interface descriptor text contradicts itself on the block count; the unit takes 8..128 registers in steps of 8 (field = registers / 8 - 1). |
| Setup kernel attribute order | The pixel kernel's input k is setup slot 2 + k; the vertex kernel's outputs are in its own order. The setup kernel gathers the slots through a staging copy (one per vertex) when the orders differ; an input no output writes is undefined in the APIs and reads the first varying (or zero when the VUE has none). |
| No noperspective varyings | The TGSI the EU back end reads has no LINEAR qualifier (it is parsed and dropped), so every non-flat input is perspective-correct in the setup kernel and the pixel kernel alike. The clip kernel interpolates in clip space, which is right for those; a screen-linear varying would need its own interpolation there. |
| Sprite coordinates | The setup kernel has the sprite slots (scaled by 1/w for the pixel kernel's perspective division), but TGSI here has no point-coordinate semantic, so `link_setup` never asks for them; the caller sets `SfInterpolation::SpriteCoord` itself. |
| Decomposition output | The GS kernel emits TRILIST triangles (two per quad, one per flat polygon triangle) and LINESTRIP for line loops, not POLYGON: the setup kernel then sees ordinary triangles. Quad-strip vertices are taken in the order 0 1 3 2 as the hardware delivers a strip object (11.7); not verified. |
| Edge flags | Neither the GS nor the clip kernel handles edge flags or unfilled polygons (11.8's unfilled decomposition, polygon offset selection): the caller must draw unfilled polygons another way. |
| Clip outcodes not trusted | On the 965's negative 1/W flag and on BAD (bit 13) the clip kernel clips against all six fixed planes instead of recomputing the outcodes (11.8): the same result, a little more work. |
| Line gradients | The setup kernel's line plane is the gradient along the line, `a10 * (dx0, dy0) / (dx0^2 + dy0^2)`; 11.9 does not spell the line formula out. |
| SF sampler count | VS/WM sampler count fields are left 0 (prefetch hint only), as the document says the reference does. |
| Remaining checklist items | G12 (media kernels), G13, H1, I1c, M1: not written (remaining work with causes under "Remaining work"); E4's aperture mapping waits for R6. |

## Remaining work

| Item | Why it is not done |
|---|---|
| E4 aperture CPU access | Needs a write-combining BAR mapping (R6). |
| G12 media kernels | The VLD/IS (MPEG-2) and AVC-IT/MC kernels of the Media companion: not written yet (wave 2 pass 1 did the 3D kernels). |
| G13 upper interface | `IntelGen4GraphicsDevice` (DriverArchitecture.md 4.3) putting the kernels, the unit states and the submission together: not written yet; the kernels it needs exist now. |
| H1 display | DisplayLegacy's `IntelDisplayLegacyDisplayDevice` owns IIR/IMR/IER (965/G4X) and DEIMR/DEIER (Ironlake) and hands GT bits to an `IGtInterrupts`, while this unit's `IntelGen4Interrupts` owns the same registers (user bits masked until a waiter, DEIMR bit 25 for DRPS): two writers of one register. One side needs a mode that leaves the shared registers to the other (R7). Its scanout also expects an uncached or write-combining CPU view; the unit's DMA memory is cacheable and the display device does not clean caches before present (R6/R7). |
| I1c decode | Needs the media kernels of G12 (G12d). |
| M1 i915 uAPI | The GEM, bind, VM and submission backends of MemoryAndSubmission's i915 layers (`IIntelMemI915GemBackend`, `IIntelMemI915BindBackend`, `IIntelMemI915VmBackend`, `IIntelMemI915Submission`) for this device: not written yet. |

## Integration requests

### R1: the bit position of DISP_ARB_CTL's tile-surface swizzling bit
- File: docs/Hardware/Intel/Gen4Gen5.md 9.4 (or docs/Hardware/Intel/DisplayLegacy.md, DISP_ARB_CTL 0x45000)
- Change: name the bit that enables tile-surface swizzling on Ironlake.
- Why: 9.4 asks to set it at init and after every reset and resume; no Ironlake document of this tree gives its position.
- Without it: the unit sets bit 13, as the Sandy Bridge and Skylake documents name it; if Ironlake differs, tiled surfaces may be
  swizzled differently by the display than by the render engine.

### R2: a free bus page for the chipset flush page
- File: src/Hardware/Driver/DriverRegistry.hpp (`DriverServices`)
- Change: a service that hands out an unused, page-aligned bus address below 4 GiB (from the PCI resource map).
- Why: section 6 puts the flush page in IFPADDR when the firmware did not; `IntelGen4CoreConfig::free_bus_page` takes it.
- Without it: machines whose firmware leaves IFPADDR off fail to start ("start failed: no chipset flush page").

### R3: INTx delivery to units on x86-64
- File: src/Hardware/Driver/KernelInterruptLines.cpp
- Change: legacy PCI INTx lines (level, shared) offered through `IInterruptLines`.
- Why: 965 and G4X have only INTx (section 4).
- Without it: completions are polled (100 us steps in `wait`), interrupts never fire.

### R4: MSI message address for units
- File: src/Hardware/Driver/InterruptLines.hpp (and the PCI MSI helper)
- Change: give a unit the message address and data for a vector it allocated (the APIC destination is not known to the unit).
- Why: Ironlake uses MSI (section 4).
- Without it: Ironlake is polled like the older chips.

### R5: whether the IOMMU translates for a function
- File: src/Hardware/Iommu/DmaOwnership.hpp
- Change: a query "is DMA remapping active for this function".
- Why: `IntelMemDevice::vtd_active` selects library workarounds.
- Without it: passed as false.

### R6: write-combining mapping of a BAR
- File: src/Hardware/Driver/DriverRegistry.hpp (`IRegisterMapper` or a new mapper)
- Change: map a prefetchable BAR write-combining, for the CPU's view of the aperture.
- Why: CPU access to buffers through the aperture, with fences for tiled ones (5.2, E4).
- Without it: the unit does not touch the aperture from the CPU; the GPU side is unaffected.

### R7: shared interrupt registers with DisplayLegacy
- File: src/Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDisplayDevice.hpp (and its interrupt object)
- Change: a configuration in which the display device does not program IIR/IMR/IER or DEIMR/DEIER itself but takes its display bits
  from the GT driver (this unit's `IIntelGen4DisplayInterrupts` hands them over before the acknowledge), and a hook to clean the CPU
  caches of a scanout range before present when the scanout memory is cacheable.
- Why: H1 binds the display through DisplayLegacy; today both drivers would write the same interrupt registers.
- Without it: no display through this unit; the firmware framebuffer stays as it is.

The unit is not listed in `src/Hardware/Driver/Units.list` yet, so no kernel image contains it.

## How to check

```
python3 -I src/Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/generate_tables.py
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5 --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5 --test IntelGen4SubmissionTest
```

Tests: `IntelGen4DeviceTest`, `IntelGen4SetupTest`, `IntelGen4EngineTest`, `IntelGen4MiTest`, `IntelGen4UrbTest`, `IntelGen4InterruptsTest`
(threads), `IntelGen4ResetTest`, `IntelGen4SubmissionTest` (threads), `IntelGen4SurfaceTest` (single-threaded, `KernelStubs.cpp`),
`IntelGen4MemoryTest`, `IntelGen4CoreTest` (bring-up on six devices, submission, hang recovery, suspend/resume, every start failure,
memory running out at every allocation, three threads), `IntelGen4RegistrationTest` (through `DriverHost`), `IntelGen4PipelineTest`,
`IntelGen4VertexFetchTest`, `IntelGen4UnitStateTest`, `IntelGen4SurfaceStateTest` (3D state dwords per generation and every refusal),
`IntelGen4PowerTest` (DRPS and the energy monitor, threads), `IntelGen4QuirksTest` (section 16 against all devices),
`IntelGen4MediaTest` (the media companion's commands per generation, quirks 48 and 49, every refusal, BSD errors on the register model),
`IntelGen4FfKernelTest` (setup kernels for every class, interpolation mode, slot count and attribute map, and decomposition kernels for
every kind, run on the EU model of `tests/FakeIntelGen4Eu.hpp` and compared with float references; memory running out at every
allocation), `IntelGen4ClipKernelTest` (triangles, lines and points against the fixed and up to eight user planes, Direct3D depth, flat
slots, untrusted outcodes, compared with a reference clipper), `IntelGen4ShaderTest` (TGSI through the back end, the VS_STATE/WM_STATE
fields, the link).
The threaded ones were also run under `-fsanitize=thread` (see "Open gaps", TSan).

Last check (wave 2 second round, pass 1):

```
compile x86_64: ok (25 sources, 0 warnings)
test IntelGen4DeviceTest: passed
test IntelGen4SetupTest: passed
test IntelGen4EngineTest: passed
test IntelGen4MiTest: passed
test IntelGen4UrbTest: passed
test IntelGen4InterruptsTest: passed
test IntelGen4ResetTest: passed
test IntelGen4SubmissionTest: passed
test IntelGen4SurfaceTest: passed
test IntelGen4MemoryTest: passed
test IntelGen4CoreTest: passed
test IntelGen4RegistrationTest: passed
test IntelGen4PipelineTest: passed
test IntelGen4VertexFetchTest: passed
test IntelGen4UnitStateTest: passed
test IntelGen4SurfaceStateTest: passed
test IntelGen4PowerTest: passed
test IntelGen4QuirksTest: passed
test IntelGen4MediaTest: passed
test IntelGen4FfKernelTest: passed
test IntelGen4ClipKernelTest: passed
test IntelGen4ShaderTest: passed
driver-unit-check: IntelGen4 passed
```

On real hardware look first at the instance's `status()` text and at the reset report (attempts, stuck errors).
