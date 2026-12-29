# Intel Gen4, G4X and Ironlake graphics (965G to Arrandale): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5` (manifest `Driver.unit`, name `IntelGen4`, namespace
`hardware::intel_gen4`) is the wave 2 family unit for the render and video command streamers of the 946GZ/G35/Q965/G965, GM965/GME965,
G45/G43/G41/Q45/B43/Eaglelake, GM45 and Ironlake (Clarkdale, Arrandale). It is written from
[docs/Hardware/Intel/Gen4Gen5.md](../../Intel/Gen4Gen5.md) and its companions (Gen4Gen5.Commands.md, .Context.md, .Formats.md,
.Media.md), on top of the wave 1 units MemoryAndSubmission (`hardware::intel_mem`: platform, uncore with the Ironlake wake write, stolen
memory, GGTT, fences, swizzle detection, chipset flush, rings, interrupts, reset, the GT life cycle), DisplayLegacy (the display engine,
x86_64 only, hence `arch: x86_64`) and ExecutionUnitIsa (the EU kernels). It registers as `intel-gen4` for the 15 device IDs of the table
(`register: hardware::intel_gen4::register_intel_gen4`); a bound instance brings the GT up and runs batches on the render and video rings,
and offers the identification and sensor view `IGpuProbe` through `probe()` (N4). The 3D interface `IntelGen4GraphicsDevice`
(`graphics::IGraphicsDevice`, G13) is written and tested on the board model but not yet handed out by the instance (no render node asks
for it; the integrator wires it). The video interface `IntelGen4VideoCodecDevice` (`IVideoCodecDevice`, I1c: MPEG-2 decode on the
media pipeline in VLD mode) is handed out through `video_codec()`; the display interface (H1) is not offered yet. The i915 kernel-to-user interface (M1: GEM, the GGTT bindings, contexts, execbuffer, sync objects on
this device) is written and tested on the board model, but no DRM node reaches it yet (R8). **It has never run on hardware**; everything is checked against register models written from
the document.

State: wave 2 third round, implementation pass 6, ended with items open (see the checklist and "Remaining work"). This pass did I1c:
`IntelGen4Mpeg2Decoder` (an `IVideoDecoder` session: the software MPEG-2 decoder parses headers and orders pictures, and each picture's
slices go to the GPU through its offload hook as one batch: the 3D-to-media sequence, VFE and VLD state, the 24 kernels, a binding table
of the destination and reference frames, one MEDIA_OBJECT per slice, read back after the batch) and `IntelGen4VideoCodecDevice`
(`IVideoCodecDevice`, the instance's `video_codec()`), with `tests/FakeIntelGen4Vld.hpp`, a VLD model that parses the slices into
thread payloads by Media 3.1 and runs the kernels on the media thread model, and `IntelGen4Mpeg2DecoderTest` (14 streams on G45,
Ironlake and the 965GM against the CPU decoder; hang, shutdown under a session, refusals, truncation and bit flips). Pass 5 wrote the
MPEG-2 VLD-mode macroblock kernels (G12d: `IntelGen4Mpeg2Kernels`, inverse quantisation, IDCT, prediction and the media block writes,
`IntelGen4Mpeg2KernelTest` on a media thread model against a reference decoder); the AVC and IS-mode kernels are open gaps for want of
their payloads in the document (R9). Pass 4 added
lines and points to the 3D device (`kFeatureLines`: a program per primitive class, the topology picking it, one-pixel aliased lines and
points; the pipeline model rasterises lines and points, `test_lines_points`). Pass 3 did G13:
`IntelGen4GraphicsDevice` (`graphics::IGraphicsDevice` over `IntelGen4Core` and the draw builder): buffers and images in GGTT-mapped
DMA memory, shader modules from TGSI, pipelines with a program cache shared between pipelines of the same shader pair and depth state,
command-buffer replay into batches that spill into new batches when the batch or state heap fills, clears drawn as rectangles (the BLT
cannot write Y-tiled depth), the render-cache flushes of 11.15 between a target and its sampling, present through XY_SRC_COPY_BLT, and a
hung batch recovered. `IntelGen4GraphicsDeviceTest` runs every batch the device submits through the 3D pipeline model, reached through
the GTT the driver wrote (the board's `on_batch` hook and `ggtt_page`). Pass 2 did G12e:
the draw assembly (`IntelGen4Draw`: program images with the setup and clip kernels, per-draw state in a heap, the draw commands) with a
3D pipeline model that runs every kernel (`IntelGen4DrawTest`). Pass 1 did M1:
the i915 uAPI layers of MemoryAndSubmission on this device (`IntelGen4I915*`, `IntelGen4I915Test`), with the core's GGTT user range,
user bindings, tagged submission and the per-ring hang record they need. Before that, wave 2 second round pass 1 worked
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
- [x] G12 EU kernels through ExecutionUnitIsa (VS, pixel, SF setup, clip, GS decomposition, the media kernels) (18.16); the AVC and
      IS-mode media kernels are open gaps whose cause is the document (see G12d):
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
      - [x] G12d the media kernels (wave 2 third round pass 5, `IntelGen4Mpeg2Kernels`): the MPEG-2 VLD-mode macroblock kernels of
            Media 3.1/3.2 for every selector of frame pictures (16, 8..15 with field DCT) and field pictures (8), built per
            `Mpeg2KernelKey` (picture, prediction, motion, DCT type) for the 965GM, G4X and Ironlake (the 965G has no VLD mode:
            `Unsupported`). Each kernel dequantises the coded blocks (13818-2 7.4.2: intra DC by intra_dc_precision, the weighted
            formula with the sign term and truncation toward zero, saturation, mismatch control unless R1.2 bit 12 disables it, the
            quantiser scale of both q_scale_type tables from the picture's constants), runs a single-precision separable IDCT with even/odd
            butterflies (round to nearest, saturate to [-256, 255]), predicts by frame, field (frame pictures), field or 16x8 (field
            pictures) prediction in either or both directions with half-sample interpolation, chroma vectors halved toward zero, the
            reference field from motion_vertical_field_select and, in the second field of a P picture, the opposite-parity field from
            the current frame; adds the residual in frame or field DCT order, saturates, writes Y/Cb/Cr with media block writes (field
            rows of the picture's parity in field pictures) and ends with the root thread's thread-spawner message. Dual prime is the
            VFE's bidirectional field prediction (the forward reference bound in the backward slots of P pictures). Constants:
            `build_mpeg2_constants` (both matrices in raster order, the scale table). `IntelGen4Mpeg2KernelTest` runs all 24 kernels on
            the three EU generations on a media thread model (`tests/FakeIntelGen4MediaThread.hpp`: media block read/write with field
            access and edge replication, the thread spawner end) against a 13818-2 reference decoder (double-precision IDCT by the
            definition): 330 macroblocks with random levels, matrices, scales, vectors (all four half-sample cases), field selects,
            skipped blocks and saturation, exact except where the reference lies within 1e-3 of a rounding boundary; intra DC exactness
            per precision with and without mismatch control, the non-intra rounding of negative levels, the selector table, the
            constants, every refusal and memory running out at every allocation. Mutations of the rounding, the chroma vector halving,
            the mismatch toggle, the division bias and the current-frame field choice each fail the test.
            AVC-IT/AVC-MC and IS-mode kernels: open gaps (the document does not give their thread payloads, R9).
      - [x] G12e the kernels and shaders put together in a draw (`IntelGen4Draw`, wave 2 third round pass 2): `build_program` links a
            VS and a pixel kernel, builds the setup and clip kernels for the link and lays the four out in one image (64-byte kernel
            starts, the prefetch padding); `IntelGen4DrawBuilder` places per draw, in a caller's state heap (`GpuHeap`), the null
            surface, render target, textures with border colours and samplers, binding table, CURBE (pixel, then VS constants), VS/CLIP/
            SF/WM/CC unit states with their viewports and per-thread scratch, partitions the URB for the program, and emits the draw
            state block, drawing rectangle, depth buffer, constant colour, vertex buffers and elements, index buffer and 3DPRIMITIVE.
            A refused draw (every check, the heap or the batch full at every size) gives its heap space back and leaves the batch as it
            was. `IntelGen4DrawTest` runs the batches on a 3D pipeline model (`tests/FakeIntelGen4Render.hpp`) that executes every
            kernel on the EU models, on 965G, G45 and Ironlake: perspective-correct smooth triangles, flat shading with the provoking
            vertex through an index buffer, depth test and write into a Y-tiled D32 buffer, blending, strips and fans with the
            top-left rule, a triangle through the clip kernel, every refusal and memory running out at every allocation. The program
            cache (one program per shader pair) is the device's, G13.
- [x] G13 The upper graphics interface (`IGraphicsDevice` or equivalent) for the user-mode side (18.15).
            `IntelGen4GraphicsDevice.hpp/.cpp`: `info()` offers only what is complete (blend state, the address modes; one colour
            target of B8G8R8A8 or R8G8B8A8, a D32 Y-tiled depth buffer, 8 vertex buffers, 16 textures, 7 varyings, 128 bytes of push
            constants, triangle lists, and with `kFeatureLines` line and point lists); everything else the interface can ask for is refused with `Unsupported` (open gaps). Buffers and
            images live in Below-4G DMA memory mapped into the GGTT, cleaned before each submit and invalidated before CPU reads (the
            GTT entries are uncached). Pipelines compile the TGSI of their modules (`compile_gen4_shader`) and share programs through a
            cache keyed by module identity (modules get unique ids, so a new module at a freed address is not taken for an old one) and
            depth state; each pipeline has the plain and the depth-test variant. `submit()` replays the recorded commands: passes with
            colour and depth clears (a rectangle drawn with depth ALWAYS), pipelines, vertex and index buffers (alignment and bounds
            checked), push constants, textures with samplers (`fit_sampler_to_format`, border colours), viewport, scissor, draws and
            indexed draws with a base vertex; a draw the batch or the heap cannot take ends the batch and goes into a fresh one. Each
            batch is waited for (2 s), a hang is recovered (10.6). `present()` blits into the surface `set_present_surface` named.
            `IntelGen4GraphicsDeviceTest` on 965G, G45 and Ironlake: colour and depth clears, smooth triangles compared with
            barycentric references, constants, flat shading with both provoking vertices, indexed draws, depth test and write, blending,
            scissor and viewport, 64 draws spilling across small batches, the program cache, the binding table and sampler dwords of
            textures, the render-cache flush between a pass and the next sampling it, SF/CC/surface state of raster options, the present
            blit's dwords, a hung batch, and every refusal.
            Lines and points (wave 2 pass 4): every pipeline gets a program per primitive class (`DrawClass` triangles, lines, points:
            the setup and clip kernels are built for one) for each depth variant, all shared through the program cache whose key now
            includes the class; `set_primitive_topology` picks the class and 3DPRIMITIVE topology (LINELIST, POINTLIST), an incomplete
            last primitive is dropped, lines and points are never culled (11.9), drawn one pixel wide (line width field 2 in u3.1, no
            antialiasing, last pixel off; point width 1 from the state). Adjacency lists and patches stay `Unsupported`.
            `test_lines_points` on 965G, G45 and Ironlake: x- and y-major lines with smooth colours compared with the setup kernel's line
            gradient, flat colours from the first and the last vertex, a line clipped at the far plane by the clip kernel, a culling
            pipeline's lines, one-pixel points, a depth-tested and depth-written line, indexed lines with a base vertex, an incomplete
            last line, the SF state of a line draw; the program-cache counts per class and the adjacency/patch refusals.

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
- [x] I1c MPEG-2 decode through `IVideoCodecDevice` on G4X, Ironlake and the 965GM (`IntelGen4Mpeg2Decoder`,
      `IntelGen4VideoCodecDevice`, pass 6): the software decoder parses headers and orders pictures, each picture's slices go to the GPU
      as one media batch (the 2.2 switch, VFE and VLD state, the 24 kernels of G12d, a binding table of destination and references,
      one MEDIA_OBJECT per slice), hangs recovered, declined sequences decoded on the CPU (open gaps). Tested in
      `IntelGen4Mpeg2DecoderTest` with the VLD model `tests/FakeIntelGen4Vld.hpp`.
- [ ] I1d H.264 decode (G4X/Ironlake) and MPEG-2 on the 965G (IS mode): the AVC-IT/MC and IS-mode thread payloads are not in the
      document (R9).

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

- [x] M1 The i915 uAPI layers of MemoryAndSubmission wired to this device, with the Gen4 restrictions (17):
      - `IntelGen4I915.hpp/.cpp`: the device facts for GETPARAM/QUERY (render engine, the video engine on G4X/ILK when its ring started,
        no context images, no PPGTT, no LLC, secure batches, GPU reset, one system memory region, CS_TIMESTAMP_FREQUENCY: 965 FSB/4 (0
        without the FSB, see "965 timestamp rate"), G4X 1e9/1024 Hz, Ironlake 1 MHz) and the GEM configuration (snooping on G4X/ILK
        only (9.1), CPU caching through the PAT, no aperture mappings (R6), the detected swizzle).
      - `IntelGen4Core` additions: the GGTT user range (the largest free run less a 16 MiB kernel reserve, at least 1 MiB; NoSpace
        otherwise), `bind_user`/`unbind_user` inside it (snooped entries where 9.1 allows; quirk 23's idle wait before removal, a timeout
        counted and the entries removed anyway since the pages are about to be freed), `submit_tagged` (the batch with the request tag),
        `abandoned` (a request a recovery failed), `ring_space`, `chipset_flush`, and `last_recovery()` (which rings were hung and each
        ring's recovery result).
      - `IntelGen4I915Memory.hpp/.cpp`: `IIntelMemI915GemBackend` (shmem objects in DMA blocks of up to 2 MiB below 4 GiB, halving to 4 KiB
        when larger ones are not to be had; kept pages keep their contents, discarded ones are freed; reads and writes across blocks;
        clflush by cleaning the blocks; aperture size and availability from the GGTT and the user range; `access_ok` on the x86-64 user
        half), `IIntelMemI915BindBackend` (global bindings in the GGTT user range only; local ones and other address spaces EINVAL; a cache
        level change rewrites the entries), `IIntelMemI915VmBackend` (no PPGTT: VM_CREATE ENODEV). Refused with the reference's errno:
        userptr (no MMU notifiers), imported objects and CPU mappings without the integration's mapper (ENODEV, R8), read-only entries,
        fence registers through this path (EINVAL).
      - `IntelGen4I915Scheduler.hpp/.cpp`: `IIntelMemI915Submission` on the two rings: in-order requests per engine on a fence timeline,
        awaits (a fence of the same ring already on it, or a submit fence once its request is on any ring, counts as met), the
        payload check (exactly MI_BATCH_BUFFER_START from the GTT, 8-byte aligned, secure or not), skipped requests failing in order,
        ring space less what waits in the queue, completion and retirement through `pump`, the hang check every 1.5 s while requests
        are on a ring, guilty and victim contexts reported to the owning file, a failed recovery wedging the device (EIO), and a
        polling fence waiter (no interrupts, R3/R4).
      - `IntelGen4I915Device.hpp/.cpp`: the device (facts, GEM, bindings over the user range, state, scheduler, waiter, sync objects;
        destroyed before the core stops, giving the range back) and `IntelGen4I915File` (contexts with the default one, GEM handles,
        sync objects, execbuffer; the file is the reset sink of its requests). CONTEXT_CREATE is ENODEV as in i915 without logical
        contexts (10.5).
      - Tested in `IntelGen4I915Test` on the board model (965G, GM45, G45, Ironlake): facts and GETPARAM, GET_APERTURE, the user range
        and its GTT entries, storage (across blocks, keep and discard, every refusal, memory running out part way), bindings and
        SET_CACHING on 965 and G4X, execbuffer end to end (the batch start the command streamer ran, its address through the GTT,
        GEM_WAIT, the video ring), the scheduler alone (awaits, in-order skipped requests, payload and engine checks, ring space, a
        wedged device), a hang with GET_RESET_STATS afterwards, four threads submitting on both rings, the device's own failures. Also
        run by hand under TSan in `build/hosttmp/g4i-tsan/`: no reports.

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
| 11 draw with kernels | `IntelGen4Draw.hpp/.cpp` (`build_program`, `IntelGen4DrawBuilder`, `GpuHeap`) | `IntelGen4DrawTest` (on the pipeline model `tests/FakeIntelGen4Render.hpp`) | complete for triangles, lines and points programs without user clip planes or system-generated values (open gaps) |
| Upper graphics interface (18.15) | `IntelGen4GraphicsDevice.hpp/.cpp` | `IntelGen4GraphicsDeviceTest` (on the board model with the 3D pipeline model behind the render ring) | complete for what `info()` offers (open gaps list what it does not); not handed out by the instance yet |
| Media 3.1, 3.2 MPEG-2 macroblock kernels | `IntelGen4Mpeg2Kernels.hpp/.cpp` | `IntelGen4Mpeg2KernelTest` (on `tests/FakeIntelGen4MediaThread.hpp`) | complete for VLD mode against a 13818-2 reference; AVC-IT/MC and IS mode open (R9) |
| Media companion 1 to 4.8 | `generate_tables.py` -> `IntelGen4MediaTables.hpp`, `IntelGen4Media.hpp/.cpp` | `IntelGen4MediaTest` | complete (hand-worked dwords, BSD errors against the register model) |
| Upper video interface (I1c) | `IntelGen4Mpeg2Decoder.hpp/.cpp` (`IntelGen4Mpeg2Decoder`, `IntelGen4VideoCodecDevice`), `IntelGen4Instance` (`video_codec()`) | `IntelGen4Mpeg2DecoderTest` (on the board model with the VLD model `tests/FakeIntelGen4Vld.hpp` behind the render ring) | complete for MPEG-2 Main profile 4:2:0 (frame and field pictures, dual prime) on G4X and Ironlake, progressive sequences on the 965GM; MPEG-1, H.264 and the 965G stay on the CPU (open gaps) |
| 12 | - | - | not written (H1) |
| 17 i915 interface | `IntelGen4I915.hpp/.cpp`, `IntelGen4I915Memory.hpp/.cpp`, `IntelGen4I915Scheduler.hpp/.cpp`, `IntelGen4I915Device.hpp/.cpp`, the user range in `IntelGen4Core` | `IntelGen4I915Test` (threads) | complete against the board model; no DRM node, sync files or CPU mappings yet (R8) |
| Device instance, registration | `IntelGen4Instance.hpp/.cpp` | `IntelGen4RegistrationTest` (through `DriverHost`) | complete against the board model |
| Upper interface: probe (4.1 of the contract) | `IntelGen4Instance.hpp/.cpp` (`IntelGen4Probe`) | `IntelGen4RegistrationTest` | complete against the board model; the display interface is not offered (H1); the 3D device exists but the instance does not hand it out (integration) |
| EU model | `tests/FakeIntelGen4Eu.hpp`: a fixed-function thread on the EU unit's shader machine (`tests/FakeIntelEuShaderMachine.hpp`, written by that unit's agent from ExecutionUnitIsa.md) with the URB write and FF_SYNC rules of 11.11.4 and 11.12.10 (FFTID, NoMask, handle ownership, complete before EOT, at most 14 rows, Ironlake FF_SYNC before the first write), JMPI, and the address register and register-indirect operands the shared machine lacks | the kernel tests | the URB side is written by this unit's agent |
| Models | `tests/FakeIntelGen4Rig.hpp` (BAR 0 with masked registers and the ring idle bit), `tests/FakeIntelGen4Gpu.hpp` (a command streamer that runs the ring from HEAD to TAIL, written from 10.1 to 10.4 with its assumptions listed, recording the batch starts it meets), `tests/FakeIntelGen4Board.hpp` (the whole machine: configuration spaces, BARs, flush page, resets, streamers on TAIL, an `on_batch` hook at each MI_BATCH_BUFFER_START and `ggtt_page` to read GPU memory through the GTT), `tests/FakeIntelGen4Render.hpp` (the 3D pipeline model, reading memory flat or through a page function) | all | the models are written from the document by the same agent as the driver |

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
| GGTT user range | Section 17 does not say how the GGTT is split between the kernel and user objects. The unit keeps the kernel's own allocations (rings, status pages, the flush and scratch pages, state buffers) where they are and gives user objects the largest free run less a 16 MiB reserve for later kernel allocations. On the board model that run lies above the 128 MiB aperture (the GGTT allocator keeps the mappable part apart), so no user object is CPU-mappable through the aperture, which R6 forbids anyway. |
| Quirk 23 on unbind | When the rings do not idle within 1 s before a user unbind, the unit counts it (`user_unbind_timeouts`) and removes the entries anyway: the object's pages are freed next, and a GTT still pointing at them would be worse. The kernel's own `unmap` keeps the entries instead (Timeout). |
| Hang check period | The scheduler checks ACTHD every 1.5 s while requests are on a ring (i915's hangcheck period), two still samples meaning a hang, so a hang is found after 1.5 to 3 s. |
| Guilty context | The guilty request is the one whose sequence the hung ring had not passed; requests on a ring that was not hung, and requests behind the guilty one, are victims (GET_RESET_STATS `batch_pending`). |
| Draw path limits | `IntelGen4DrawBuilder` drives no GS (lists, strips and fans of triangles, lines and points only: quads, quad strips, polygons and line loops need the decomposition kernel in the draw; the 3D device draws triangle, line and point lists only, so it needs none), no user clip planes (the clip kernel takes them, the draw passes none), one colour target, no stencil state of its own beyond CC_STATE's fields, and refuses a vertex kernel that reads a system-generated value (vertex or instance ID, `Unsupported`): the VF element for it is not placed. |
| Setup read length | WM_STATE's setup URB read length is the pixel kernel's input count times two (the pixel kernel's `kSetupInputs`), following the document's "number of varying slots * 2", not SF's attribute rows. |
| Draw test model | `tests/FakeIntelGen4Render.hpp` was written by the unit's author from section 11: the transpose layout of the setup kernel's URB writes (two rows per slot, Cx, Cy, 0, C0 per component), vertices reaching setup in assembly order, and state read through the generated field tables are its assumptions; it rasterises triangles (top-left rule), aliased lines and square points by rules of its own (see "Line and point rules"), does not model stencil, alpha test, logic ops or tiled colour targets, and textures can only be checked through the shared sampler fake (which answers with the message parameters), so no texture draw is compared with pixels. |
| SF front winding | 11.9 does not say from which side the hardware's CCW is seen. Read from the reference user-mode driver: counter-clockwise as seen on the target with row 0 at the top, so the device sets FRONTWINDING = CCW for `FrontFace::CounterClockwise` in the interface's +Y-down clip space. The pipeline model does not cull, so only the SF_STATE encoding is tested. Fact taken from the reference, not verified. |
| Line and point rules | Section 11.9 gives the SF fields but not which pixels a non-antialiased line or a point covers. The pipeline model takes the parallelogram form: along the major axis from the first vertex (inclusive) to the second (exclusive, last pixel off), across it the pixel centres within [-w/2, w/2) of the line; points cover the pixel centres in [x - w/2, x + w/2) x [y - w/2, y + w/2). With w = 1 this is the interface's "the pixel a point's position falls in". Exact-half cases (a line passing through a pixel edge) are a guess; not verified on hardware. |
| 3D device: line and point features | Lines are aliased and one pixel wide, points one pixel: `kFeature2LineModes` (smooth and quadrilateral lines: 11.9's AA lines need the end-cap and distance-mode settings checked against a model of the hardware's coverage) and `kFeature3PointSize` (sized points and sprite coordinates: TGSI here has no point-size output or point-coordinate input) are not offered. |
| 3D device: features not offered | `IntelGen4GraphicsDevice` refuses (`Unsupported`, the feature bit clear): instancing (the VF instance step and the instance-ID element are not placed by the draw builder), stencil (the D32 depth buffer has no stencil and CC_STATE's stencil fields are not driven), MSAA (the hardware has none), occlusion and timestamp queries in command buffers (11.16 is built, the recording is not wired), more than one colour target, dual-source blending, user clip planes, geometry, tessellation and compute stages, vertex formats that need a kernel fix-up (Rgb10A2, 3-component 8/16-bit) and min/max sampler reduction. |
| 3D device clears | Clears are drawn (a full-target rectangle with the clear colour as a constant and depth ALWAYS) because the BLT cannot write Y-tiled depth and the scissor must apply; a clear is one more draw per pass. |
| 3D device synchronisation | `submit()` waits for its batch (up to 2 s) before returning, so resources are never in use by the GPU when the caller touches them; there are no fences between submits yet (one batch in flight). |
| MPEG-2 VLD payload details | Media 3.1 gives the fields but not: the coded-block-pattern bit order (taken as 13818-2's, R1.2 bit 11 = Y0), which field-select bit belongs to which vector (bit 28 + i for vector R1.(4 + i)), whether uncoded blocks take coefficient registers (taken as packed: only coded blocks, in block order), whether the coefficients are dequantised (taken as levels: the payload carries the quantiser fields, so the kernel dequantises), the units of a field vector in a frame picture (taken as field rows, the final 13818-2 vectors, not differences), and what the VFE does with VLD_STATE's redefined top_field_first bit (the kernel picks the current-frame field itself from R1.0 bit 27, R1.2's picture type and parity). Interpretations, not verified on hardware. |
| MPEG-2 dual prime | Media 3.1 says the VFE turns dual prime into bidirectional field prediction; both vector pairs refer to the forward reference frame, so the driver binds the forward reference at the backward entries (6..8) for P pictures. Which derived vector lands in which slot is not documented (the VLD model's choice is listed under "VLD model"). Interpretation. |
| MPEG-2 on the 965GM with field DCT | VLD_STATE's selectors 8..15 are reserved on the 965GM (erratum, `build_vld_state` refuses them); no source says how that part selects a field-DCT kernel. The decode session refuses interlaced sequences there (`accepts()`), so the software decoder decodes them on the CPU; progressive sequences (no field DCT, no field pictures) go to the GPU. |
| MPEG-2 session: what stays on the CPU | The session's `accepts()` declines MPEG-1 sequences (the VLD has no MPEG-1 mode in Media 3.1), chroma formats other than 4:2:0 (the kernels write 4:2:0), pictures wider than 128 macroblocks (MEDIA_OBJECT's 7-bit horizontal position) and, on the 965GM, interlaced sequences; on the 965G the instance offers no MPEG-2 decoder at all (quirk 49, IS mode needs R9). The software decoder decodes declined sequences itself, so the output is the same; the session counts them (`sequences_refused`). |
| MPEG-2 session: field-picture slice positions | Media 3.1 does not say whether MEDIA_OBJECT's vertical position of a slice in a field picture is in frame or field macroblock rows. The session gives the field row (as 13818-2's slice_vertical_position counts them); the binding table holds whole frames and the kernels step two lines. Interpretation, not verified. |
| MPEG-2 session: a failed picture | A batch that hangs or fails is recovered by the core (10.6); the picture is left grey (128) and counted (`pictures_failed`, the session statistics' `errors`), later pictures predict from it. The software decoder's own error concealment does not run for it. A session whose device has shut down counts its pictures as failed (`NoEngine`) the same way. |
| VLD model | `tests/FakeIntelGen4Vld.hpp` was written by the unit's author from Media 3.1 and 13818-2: the payload layout above, dual prime as bidirectional field prediction (in frame pictures each field's forward vector reads its own parity and the backward one the derived vector; in field pictures forward is the derived vector of the other parity, backward the coded one), skipped B macroblocks with PMV[0], and a truncated slice ending at the macroblock it cannot finish are its assumptions. It does not model the VFE's error reporting or its timing. |
| MPEG-2 IDCT accuracy | Single precision, even/odd butterflies, floor(x + 0.5). Compared with the double-precision definition on the tested blocks (exact except within 1e-3 of a half); the IEEE 1180 statistics over its 10000-block sets were not run. |
| MPEG-2 media reads | Every reference read starts at x & ~3 with width 20 (luma) or 12 (chroma), the Gen4 data port's alignment rule, also on G4X/Ironlake where the PRM allows byte alignment; reads leave by the sampler cache. A root thread ends with SFID 7 descriptor 0 (dereference the URB entry, ExecutionUnitIsa.md 11.10.2). The media thread model is written by the unit's author from ExecutionUnitIsa.Media.md. |
| AVC-IT, AVC-MC, VC1-IT and IS-mode kernels | Media 2.9 states that the per-macroblock inline/indirect layouts and thread payloads of AVC-IT, AVC-MC and VC1-IT (Ironlake PRM Vol. 2 Part 2, 1.7.3.1 to 1.7.3.6 and 1.8.1.4 to 1.8.1.7) are not transcribed, and 3.3 gives IS mode's inline data but not the payload the VFE builds from it. No kernel can be written against an undocumented register layout; R9 asks for the document. Without it, H.264 decode (and MPEG-2 on the 965G, which has IS mode only) is not offered. |
| Remaining checklist items | H1: not written (remaining work with causes under "Remaining work"); E4's aperture mapping waits for R6; H.264 decode waits for R9. |

## Remaining work

| Item | Why it is not done |
|---|---|
| E4 aperture CPU access | Needs a write-combining BAR mapping (R6). |
| 3D device: instancing | Needs the instance step and an instance-ID element in the draw builder's vertex elements (`kFeatureInstancing`). |
| 3D device: wiring | The instance does not hand `IntelGen4GraphicsDevice` out; the render node that asks for it is the integrator's. |
| H1 display | DisplayLegacy's `IntelDisplayLegacyDisplayDevice` owns IIR/IMR/IER (965/G4X) and DEIMR/DEIER (Ironlake) and hands GT bits to an `IGtInterrupts`, while this unit's `IntelGen4Interrupts` owns the same registers (user bits masked until a waiter, DEIMR bit 25 for DRPS): two writers of one register. One side needs a mode that leaves the shared registers to the other (R7). Its scanout also expects an uncached or write-combining CPU view; the unit's DMA memory is cacheable and the display device does not clean caches before present (R6/R7). |
| I1c H.264 decode | MPEG-2 is done; H.264 (G4X/Ironlake) and MPEG-2 on the 965G need the AVC-IT/MC and IS-mode kernels, whose payloads are not in the document (R9). |
| M1 reach from user mode | Written and tested; the DRM node, sync files, CPU mappings of objects, userptr and PRIME are the integration's (R8). |
| Kernel-side unmap timeout (review) | `IntelGen4Core::unmap` keeps the GGTT entries and returns Timeout when quirk 23's idle wait runs out, but `IntelGen4Mpeg2Decoder::release` and `IntelGen4GraphicsDevice`'s release free the DMA pages anyway, so the entries would point at freed memory. Latent only: quirk 23 needs `vtd_active`, which is false until R5. Fix: keep the pages (or point the entries at scratch as `unbind_user` does) when unmap fails. |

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

### R8: the DRM side of the i915 interface
- File: the DRM layer of the kernel (the ioctl dispatch of /dev/dri/card*), src/Hardware/Driver/DriverRegistry.hpp (`DriverServices`)
- Change: (a) create an `IntelGen4I915Device` for a bound instance after `IntelGen4Instance::start` (core `instance->core()`) and destroy
  it before stop or suspend; open an `IntelGen4I915File` per DRM file and route DRM_IOCTL_I915_* to it (GETPARAM/QUERY to the device,
  GEM_* to `objects()`, CONTEXT_* and GET_RESET_STATS to `contexts()`, SYNCOBJ_* to `syncobjs()`, EXECBUFFER2(_WR) to `execbuffer()`);
  (b) an `IIntelMemSyncFiles` on the kernel's file table; (c) an `IIntelGen4UserMapper` that maps a list of bus pages into the calling
  process (cached or write-combining) for GEM_MMAP/MMAP_OFFSET; (d) call `IntelGen4I915Device::service()` about every millisecond from
  a kernel thread while requests are outstanding (completions are polled, R3/R4); (e) pin user pages with MMU notifiers for userptr and
  dma-buf import/export for PRIME, then `has_mmu_notifier`/`init_object` can take them.
- Why: section 17's ioctls are reached through a DRM file; the unit has no file table, no user address spaces and no threads.
- Without it: no user-mode driver can use the device; the kernel side is tested on the board model only. GEM_MMAP is ENODEV, userptr
  ENODEV (no MMU notifiers), PRIME import ENODEV.

### R9: the AVC-IT/AVC-MC and IS-mode thread payloads in the Media companion
- File: docs/Hardware/Intel/Gen4Gen5.Media.md (sections 2.9 and 3.3)
- Change: transcribe the per-macroblock inline and indirect data of AVC-IT, AVC-MC and VC1-IT mode and the thread payloads the VFE
  builds from them (Ironlake PRM Vol. 2 Part 2, 1.7.3.1 to 1.7.3.6 and 1.8.1.4 to 1.8.1.7), and the IS-mode thread payload (where the
  inline dwords and the inverse-scanned coefficients land in the GRF).
- Why: the media kernels read those registers; the document says they are not transcribed (2.9).
- Without it: no AVC-IT/MC kernels (no H.264 decode on G4X/Ironlake) and no IS-mode kernel (no MPEG-2 decode on the 965G).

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
`IntelGen4Mpeg2KernelTest` (the 24 MPEG-2 macroblock kernels on three EU generations against a 13818-2 reference decoder),
`IntelGen4Mpeg2DecoderTest` (the decode session and the video device on the board model with the VLD model: 14 streams on G45, Ironlake
and the 965GM compared with the CPU decoder, MPEG-1 and refused sequences, a hung batch, shutdown under a live session, truncated and
bit-flipped streams),
`IntelGen4I915Test` (the i915 interface on the board model, threads), `IntelGen4FfKernelTest` (setup kernels for every class, interpolation mode, slot count and attribute map, and decomposition kernels for
every kind, run on the EU model of `tests/FakeIntelGen4Eu.hpp` and compared with float references; memory running out at every
allocation), `IntelGen4ClipKernelTest` (triangles, lines and points against the fixed and up to eight user planes, Direct3D depth, flat
slots, untrusted outcodes, compared with a reference clipper), `IntelGen4ShaderTest` (TGSI through the back end, the VS_STATE/WM_STATE
fields, the link), `IntelGen4DrawTest` (draws on the pipeline model on three generations, every refusal, the heap and the batch full,
memory running out at every allocation).
The threaded ones were also run under `-fsanitize=thread` (see "Open gaps", TSan).

Last check (wave 2 third round, pass 6):

```
compile x86_64: ok (33 sources, 0 warnings)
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
test IntelGen4I915Test: passed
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
test IntelGen4Mpeg2KernelTest: passed
test IntelGen4ShaderTest: passed
test IntelGen4DrawTest: passed
test IntelGen4GraphicsDeviceTest: passed
test IntelGen4Mpeg2DecoderTest: passed
driver-unit-check: IntelGen4 passed
```

On real hardware look first at the instance's `status()` text and at the reset report (attempts, stuck errors).
