# Intel Gen2 and Gen3 graphics (i830 to Pineview): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/Intel/Gen3` (manifest `Driver.unit`, name `IntelGen3`, registered as `intel-gen3` by
`hardware::intel_gen3::register_intel_gen3`, namespace `hardware::intel_gen3`, `arch: x86_64`) drives the render engine of the i830M,
845G, 852GM/855GM/854, 865G, 915G/GM/E7221, 945G/GM/GME, G33/Q35/Q33 and Pineview. It is written from
[docs/Hardware/Intel/Gen3.md](../../Intel/Gen3.md) and its companions (Gen3.Commands.md, Gen3.Gen2Commands.md, Gen3.Gen2Render.md,
Gen3.MpegMC.md), on top of the wave 1 units MemoryAndSubmission (`hardware::intel_mem`: the platform enumeration, the command writer and
the ring bookkeeping) and DisplayLegacy (the display engine, which shares IIR/IMR/IER on these chips; reached only through the
`IIntelGen3Display*` hooks). It is in no kernel image yet (not in `Units.list`: integration request R1). It binds the PCI functions of
section 1, brings the engine up (section 7 in full, with a self-test request), submits requests, recovers from hangs and suspends and
resumes, and encodes the whole Gen3 3D pipeline of section 11 (state packets, textures, fragment programs, the software vertex pipeline,
the state emitter with its flushes) with the TGSI fragment program compiler of 11.10, the Gen2 fixed-function 3D engine of
Gen3.Gen2Render.md (buffers, state, texture maps, the four blend stages with the OpenGL texture environment, the textured copy and the
fill) and the MPEG-2 motion compensation client of Gen3.MpegMC.md; upward it offers that compiler as
`shader_backend()` (`IntelGen3ShaderBackend`, DriverArchitecture.md 4.4) and the kernel-to-user interface of section 17
(`IntelGen3Gem`, reached as `IntelGen3Instance::gem()`: the GEM objects and the i915 services a Gen3 user-mode driver uses, for a DRM
file layer to map the ioctls onto, R7), and on Gen3 chips the 3D device `graphics_device()` (`IntelGen3GraphicsDevice`, K2b,
DriverArchitecture.md 4.3) on those GEM objects. **It has never run on hardware**; everything is checked against the device models of
`tests/FakeIntelGen3Board.hpp`, `tests/FakeIntelGen3Ring.hpp` and `tests/FakeIntelGen3Render.hpp` (which executes 3D batches), written
from the document.

State: implementation pass 6 of at most 6 done. Pass 1: tables, bus resources, memory, GTT, tiling, fences, swizzle, engine bring-up
items. Pass 2: the full initialization sequence with its allocations and the GGTT address space (D4, D9), the device instance with BAR
mapping, the DMA limit and polling (B4, K1), the registration (K3), the blitter (E1), ring flips and scan-line waits (I1), clocks (J1),
suspend and resume (J2), and the chipset flush before every TAIL write. Pass 3: the 3D address rules (C10) and the Gen3 3D pipeline
F1 to F8 and F10 to F12 (packets, textures and their layouts, the fragment program assembler with every rule of 11.10, the software
vertex pipeline, the state emitter). Pass 4: the TGSI fragment program compiler (F9) and its shader backend, offered by the instance.
Pass 5: Gen2 3D (G1 to G6) and MPEG-2 motion compensation (H1 to H3). Pass 6: section 17 (K2a: `IntelGen3Gem`, with the bit-17 fix-up of
9.5 applied when pages come back) and flat coordinate sets, the window position and the facing in the vertex pipeline. Wave 2, pass 1:
the graphics device (K2b) with the 3D batch model `tests/FakeIntelGen3Render.hpp` and `IntelGen3GraphicsDeviceTest`.

## Checklist

Section numbers are those of the hardware document. An item is ticked only when the document's behaviour for it is implemented in full
and covered by a host test (exact register sequences, every timeout, all-ones devices, failure paths). Items are in bring-up order (the
order of section 7 and of the implementation checklist of section 18, whose item numbers are given as "18.n").

### A. Tables and identification (1, 5, 16, companions)

- [x] A1 `generate_tables.py`: `IntelGen3Commands.hpp` from Gen3.Commands.md (parts `mesa`, `mi`, `ring`: 718 constants) and
      `IntelGen3Gen2Commands.hpp` from Gen3.Gen2Commands.md (parts `uxa`, `amber`, `sna`, `xvmc`: 823 constants). Parameterised rows
      (value "-") and the four named-only rows are left out; the row counts (808, 905) are asserted.
- [x] A2 `IntelGen3Registers.hpp`: the registers of sections 4 and 5 (prose tables), checked against the generated ring table.
- [x] A3 Device table of section 1 (16 IDs), chip class, generation, mobile flag, the `intel_mem::Platform` of each, host-bridge
      confirmation (18.1).
- [x] A4 Per-chip facts: fence count, Y tile width, status page addressing, DMA width, GDRST form, 945 class, MPEG, PGTBL enable bit,
      FBC page-table error quirk, GGTT coherency, the quirks of section 16 as predicates, unused rings of 5.3.

### B. Bus resources (4)

- [x] B1 Configuration-space access as a register space over `IPciBus` (8/16/32/64-bit), memory BAR sizing (decode off, all-ones,
      restore), since `IPciBus` reports no BAR size.
- [x] B2 BAR layout per generation (4.1): MMADR/GMADR/GTTADR indices, the Gen2 GTT inside MMADR at 0x10000, 512 KiB of Gen3 registers.
- [x] B3 MCHBAR window (4.4 steps 1 to 4): DEVEN on 915G/GM, bit 0 of 0x44 elsewhere, keep a firmware-reserved address, allocate 16 KiB
      otherwise, undo on unload.
- [x] B4 The BARs mapped through `driver_register_space` (Gen2: 64 KiB of registers plus the 128 KiB table; Gen3: 512 KiB MMADR, the
      whole GTTADR, the aperture size from GMADR), memory decoding and bus mastering on, `claim_device_dma` before the first address,
      the DMA limit of 7 step 2 (every allocation below 4 GiB on 32-bit chips, anywhere with the 36-bit entry check on G33/Pineview).
      Interrupts are polled (open gap "INTx").

### C. Memory (9)

- [x] C1 Stolen memory size (4.2, every row of both encodings), base (9.1, every chip row, TSEG of i830/845G/865G/85x), i830/845G local
      memory, the GTT-inside-stolen exclusion, no stolen memory under VT-d (18.2).
- [x] C2 GTT entry counts (9.2): Gen2 from GMCH_CTRL bit 0, 915/945 from GMADR, G33/Pineview total from PGTBL_CTL bits 3:1.
- [x] C3 GTT entry formats (9.2: Gen2/915/945 and G33/Pineview with address bits 35:32), cacheable and uncached types, scratch page.
- [x] C4 GTT enable (7 step 6): Gen2 GMCH_CTRL bit 2 with read-back, GFX_FLSH_CNTL around the PGTBL_CTL write, the saved PGTBL_CTL
      value, bit 0 set and checked on Gen2/915/945, written clear and unchecked on G33/Pineview.
- [x] C5 GTT insert and clear, read-back of the last entry, chipset flush (Gen2: cache flush, HIC bit 31, 50 us / 1 s; Gen3: the flush
      page of 7 step 7, set up on bridge 0x60 or 0x70/0x74), aperture write ordering on "GGTT not coherent" chips (18.3). The flush also
      runs before every RING_TAIL write (the engine's `set_chipset_flush`).
- [x] C6 Firmware framebuffer pages kept (7 steps 4 and 5): the device finds the entries the firmware populated (valid, pointing into
      stolen memory) before it touches the table, keeps them, and never hands their GGTT range out.
- [x] C7 Tiling geometry (9.3): tile sizes per generation, pitch and size rules, fence region sizes and alignment.
- [x] C8 Fence registers (5.1 both layouts, write then read back) and fence management (9.4: allocation, stealing, LRU) (18.9).
- [x] C9 Swizzle detection (9.5, DCC through the MCHBAR mirror, G33 C0DRB3/C1DRB3, the reported and physical codes) and the bit-17
      fix-up primitives, applied by `IntelGen3Gem` (K2a) when a tiled object's pages are given back and acquired again, and in pread/pwrite.
- [x] C10 Address requirements (9.6): the status page (physical below 4 GiB, or GGTT), the ring (GGTT, page aligned), batches (engine
      checks, kernel batch in the mappable part), blit surfaces (E1), the GTT entries (32/36 bits), and for 3D: dword-aligned GGTT
      addresses that fit their fields (buffer info 31:2 for colour and depth, MS2 28:2 for textures: below 512 MiB, S0 27:2 for vertex
      buffers: below 256 MiB), each buffer's rows inside its bound size (`address_fits`, `check_render_buffer`, `map_words`, `s0_word`).

### D. Engine bring-up (5.3, 5.4, 7, 10.2, 10.3, 14, 15, 16)

- [x] D1 Interrupt disable and clear (7 step 10, 14.1), error state clear (7 step 11).
- [x] D2 Idle the unused rings (7 step 12) (18.5).
- [x] D3 Clock gating and arbiter setup (15.1, every chip row) (18.5).
- [x] D4 Status page (7 step 14, 9.6): a DMA page below 4 GiB addressed physically on Gen2/915/945, a page bound in the GGTT on
      G33/Pineview, zeroed, HWS_PGA programmed by the ring start.
- [x] D5 Ring start (10.2 steps 1 to 6 with the 50 ms HEAD and 5 ms VALID waits), stop (MI_MODE stop and the idle poll), the i830
      128-byte rule (18.6).
- [x] D6 Interrupt install and handler (14.1, 14.2): EMR/IMR/IER sequences, page-table error masked on FBC chips, the user interrupt
      unmasked only while a waiter exists, software IMR copy, EIR handling and the stuck-bit EMR dance (18.4).
- [x] D7 Requests (10.3): pre-batch flush, batch start (with the 865G single-page rule), the breadcrumb (16 + 8 stores, user interrupt),
      completion by sequence number, ring wrap, ring-full waiting (18.7).
- [x] D8 i830/845G TLB workaround and its 256 KiB scratch area (16) (18.11).
- [x] D9 Initialization (7 steps 3 to 17) as one sequence (`IntelGen3Device::initialize`), every failing step undone; the first request
      is a self-test batch that must complete within 1 s. The resume subset (steps 6 and 9 to 16 with every GTT entry and every fence in
      use rewritten) is `resume()`.
- [x] D10 Hang detection (14.3) and reset (15.2: both GDRST forms), with GTT, fence and display restore (18.10). The device runs the
      hang check from its wait loops, recovers at once after an instruction error, and reports the abandoned request as failed.

### E. Blitter (10.4)

- [x] E1 `COLOR_BLT`, `SRC_COPY_BLT`, `XY_COLOR_BLT`, `XY_SRC_COPY_BLT` with BR13 (pitch, ROP, depth), the write-alpha/RGB bits at
      32 bpp, the colour width per depth, tiled surfaces only with a fence and the tiled pitch rules (18.8), and no write outside the
      given surface. The `XY_SETUP` forms are an open gap (the document gives no layout).

### F. Gen3 3D pipeline (11)

- [x] F1 Invariant state (11.3) in the order of 11.2 step 2, and load indirect with every block, the memory select and the length rule
      of the emitting drivers (the MPEG client's two packets reproduced) (`IntelGen3State3d`).
- [x] F2 Buffer info (colour, depth, the MPEG auxiliary and intra buffers, fence and tiling bits), destination buffer variables (every
      field; classic early depth only on the 945 class), the drawing rectangle, and placing an image inside a larger buffer with the
      address moved by whole tile rows past row 2047 (18.12, 18.18).
- [x] F3 Load state immediate 1 with any subset of S0 to S7; S0 to S6 from the vertex format, raster and pixel state with the value
      conversions of 11.5 (line and point widths, flat shading, cull winding, two-sided stencil face swap).
- [x] F4 Modes 4, independent alpha blend, constant blend colour, back-face stencil ops and masks (and two-sided off), stipple with the
      32 x 32 reduction, scissor enable and rectangle, depth offset scale (with S7), fog colour and fog mode, modes 5, default values
      (18.17).
- [x] F5 Vertex format (11.7: component order, sizes, S1/S2/S4) and the software vertex pipeline (`IntelGen3Vertex`): transform,
      clipping against w > 0, the viewport intersected with the target and 0 to 2048, near and far (Sutherland-Hodgman for triangles,
      Liang-Barsky for lines), the viewport transform (y up or down, depth -1..1 or 0..1), packing with W = 1/w, ARGB words and half
      floats; indirect sequential draws cut into chunks with S0 re-based (18.14).
- [x] F6 Map state (11.8): MS2 to MS4 for every format the document defines fully, the maximum LOD rule, all cube faces enabled, the
      layout bit 0 (`IntelGen3Texture`). Formats left out are open gaps (palette, MONO8, bump/signed, FXT1).
- [x] F7 Sampler state (11.9): every conversion (anisotropy, LOD bias, minimum/maximum LOD with the view's levels, map index, shadow
      compare with the 4x4 flat filter and the inverted functions, cube clamp, 1D, rectangle, sRGB, 4:2:2).
- [x] F8 Fragment program encoding (11.10, `IntelGen3Program`): arithmetic, texture and declaration words, constants and program packets,
      and as assembly rules the limits (64/32/27/4), one distinct CONST, declarations once with the allowed masks, phase accounting,
      U temporaries within a phase, plain texture coordinates, register files, constants set before use, OC/OD number 0, the output
      swizzle MOV (18.13).
- [x] F9 Fragment program compiler (18.16, `IntelGen3Compiler`): TGSI (the parsed form of `AMD/Gcn/TgsiParse.hpp`) to the program of
      11.10 through `IShaderBackend` (DriverArchitecture.md 4.4). Every float instruction of the dialect, with the lowering recipes of
      11.10 (abs, ceil, dot2, lerp, pow, the comparisons, sign, CMP, KILL and KILL_IF) and the rest from documented opcodes (DIV, SQRT,
      ROUND, XPD, SIN and COS by range reduction and a polynomial); IF/ELSE/ENDIF by if-conversion (nested, KILL inside branches);
      literals packed into constant registers (0, 1 and -1 as channel selects), uniforms as whole registers with
      `fill_fragment_constants`, the one-CONST rule; the input mapping of 11.10 (T0 to T7, T8, T9 with W = 1, fog in T10.W, face as X);
      texture coordinates copied into R; live intervals and linear scan onto 16 R and 3 U; phases; the depth output into OD.W; the
      output swizzles. Refusals are listed in the gaps.
- [x] F10 Primitives (11.11: inline, indirect sequential, indirect indexed with the fixed and the variable form, vertex counts per
      type) and clears (11.12: the clear rectangle sequence with all six parameter dwords, the two-sequence rule for mixed bit depths,
      the stencil bit for 32-bit depth, native colour and depth packing) (18.12, 18.13).
- [x] F11 Texture memory layout (11.13): 915 2D, volume and cube; 945 2D, volume, cube and compressed cube; the special 2D layouts and
      the tiling choice. A sweep of every format, kind and size checks that no two images overlap (18.15). Open: see the gaps.
- [x] F12 Emission order and required flushes (11.2) in `IntelGen3StateEmitter` (each group sent only when its words change, MI_FLUSH
      with map invalidate before buffer changes, the pipeline flush before origin moves and early-depth toggles, the rectangle after
      every static change, nothing written for a refused state or a full batch), the render-target rules of 11.4 (alpha-only and
      alpha-less blend factors, the RGBA permutation), render to texture through `place_image` (18.18).

### G. Gen2 3D (Gen3.Gen2Render.md)

- [x] G1 Buffer info (colour and depth, the i830 8-dword alignment with MI_NOOP padding), destination variables, the drawing rectangle
      change with its flush (`IntelGen3Gen2Render.*`, namespace `gen2`). Tested with a diffuse rectangle list drawn by the model (Gen2
      has no clear-parameters packet: see the gaps).
- [x] G2 Invariant state in the order of section 6 (items 1 to 9), blend stage 0 passing diffuse, inline rectangle lists.
- [x] G3 Texture maps through load state immediate 2 (TMnS0 to TMnS4), coordinate set bindings, map coordinate sets, cube and stream
      packets, the disabled coordinate transform; the textured copy of section 7 drawn by `tests/FakeIntelGen3Gen2Pipe.hpp` and compared
      with a byte copy (what the blitter writes) on i830, 845G, 855GM and 865G.
- [x] G4 The texture formats of section 5 (XRGB as ARGB with alpha forced to one on chips other than the 865G, the 4:2:2 colourspace
      conversion), the LOD fields per chip (4.2 with pre-clamp on 855GM/865G, a whole level on i830/845G, minimum and bias), cube maps
      (at most 11 levels), mip maps in the 915 layout (`texture_layout_gen2`), base levels.
- [x] G5 The four blend stages with every operation and argument modifier of the compact and the full forms, stage and global
      factors, and the OpenGL texture environment (`texenv_stage`), run on the blend stage model against the formulas of the extension
      for 3000 random combinations.
- [x] G6 Depth, stencil (with the independent faces), alpha test, blend (and independent alpha blend), logic op, fog (mode and colour),
      specular, dither, scissor, stipple, points and lines (Modes1 to Modes5, Enables1/2, raster rules, antialiasing, S3/S8 of load
      state immediate 1), the vertex format (VFT0/VFT1) and the per-draw state order (`emit_draw_state`).

### H. MPEG-2 motion compensation (13, Gen3.MpegMC.md)

- [x] H1 Surfaces and state (`IntelGen3Mpeg.*`): the 4:2:0 layout of section 3 (945 class only, at most 720 x 576), the correction
      buffer, the one-time sampler, program and constant blocks of 4.1 with the retain bits, the static and map blocks of 4.2 for frame,
      top-field and bottom-field pictures, the two load indirects.
- [x] H2 Macroblock commands: MPEG destination variables (5.1), SET_ORIGIN, MACROBLOCK_IPICTURE and MACROBLOCK (5.2, 5.3) with the
      vector counts and the halving of 5.3 and the client's rules of 4.3; every refusal with nothing written.
- [x] H3 I, P and B pictures (the map choice of 4.2), the call sequence of 4.3 with the correction copy, the 512 KiB limit, raster order
      from the origin. The comparison with a software decoder is an open gap: the engine's program choice and macroblock stepping are
      undocumented (Gen3.MpegMC.md 7), so no model can stand in for the hardware.

### I. Display interplay (10.1, 12)

- [x] I1 `MI_DISPLAY_FLIP` (Gen2 4-dword and Gen3 3-dword forms, plane in bits 21:20, base inside the mappable GGTT) behind
      `MI_WAIT_FOR_EVENT` on the plane's flip-done bit and `MI_NOOP`; scan-line waits (`MI_LOAD_SCAN_LINES_INCL` twice, pipe B bit 20,
      the wait on the pipe's scan-line-window bit, field lines on interlaced modes, a window that reaches the bottom ending 2 lines
      early) (18.21). The flip-pending IIR bits are the display unit's (R4).

### J. Power (15.3, 15.4)

- [x] J1 GCFGC read for the render side (15.3): render clock of 915 and 945, Pineview display core clock, low-frequency bit.
- [x] J2 Suspend (drain with a 500 ms limit, stop, mask) and resume (PCI command, then 7 resume subset) (18.19).

### K. Upper interface (17, DriverArchitecture.md)

- [x] K1 Device instance (`IntelGen3Instance`): start, stop, suspend, resume, status texts per failing step.
- [x] K2a The kernel-to-user interface of section 17 (`IntelGen3Gem`): GETPARAM (every number of the uAPI list, ENODEV for the retired and
      absent ones, EINVAL for unknown), GET_APERTURE, CREATE, CLOSE, MMAP, PREAD/PWRITE, SET_DOMAIN, SW_FINISH, SET/GET_TILING (the
      stride rules of 9.3, unknown swizzle turned linear, reported and physical codes of 1.10), EXECBUFFER2 (the argument checks in the
      order of MemoryAndSubmission.md 17 with their errno values, placement with fence size and alignment, the mappable batch, relocations
      by handle or LUT with presumed offsets, fences taken and pinned until the request retires, the CPU-domain flush, implicit read/write
      tracking), BUSY, WAIT, THROTTLE (20 ms), MADVISE (purged sticky, DONTNEED without pages purged at once); the low 256 KiB of the GGTT
      kept free; LRU eviction of idle unpinned bindings; the shrinker (purge, then save to memory with bit 17 of each page recorded, and
      the 64-byte halves swapped where bit 17 changed on the way back); fence stealing through `revoke_fence`; created by the instance
      at start, everything given back at stop. The flat coordinate sets of the compiler are made flat by the vertex pipeline
      (`VertexSetup::flat`, provoking first or last), which also fills the window position and facing sets (POSITION and FACE inputs).
- [x] K2b The graphics device (`IntelGen3GraphicsDevice`, `graphics::IGraphicsDevice` of DriverArchitecture.md 4.3) on top of K2a,
      offered as `graphics_device()` on Gen3 chips (created after GEM at start, destroyed before it at stop; null on Gen2, whose blend
      stages cannot run the programs the interface hands over). Buffers and images are GEM objects pinned in the mappable GGTT for their
      life, so batches carry final addresses and need no relocations; images are linear: B8G8R8A8 (ARGB8888) and R8G8B8A8 (ABGR8888)
      colour in the 2D layouts of 11.13 with mip levels for sampled images (pixels written and read with pwrite/pread per row,
      `generate_mipmaps` by the box filter), D32Float as 24-bit fixed depth with the 8-bit stencil plane (format 2 of 11.4). Fragment
      modules are TGSI compiled by `compile_fragment` twice (B8G8R8A8 order and the RGBA output swizzle of 11.10); vertex modules are
      native vertex functions run on the CPU, whose clip-space output goes through `SoftwareVertexPipeline` (clipping, viewport, packing)
      into inline triangle, line and point lists. Pipelines map GENERIC[n] onto varying n (POSITION and FACE from the vertex pipeline; a
      COLOR or FOG input, a varying past `varying_count`, dual-source blending, several targets, non-float attributes are refused), the
      blend state onto S6 and the independent alpha packet (with the constant colour), depth and stencil onto S5/S6 and modes 4, culling
      onto the S4 winding from the front face. submit() replays the recorded commands into 4 KiB batches (10.3): the state emitter's
      packets with their flushes, the clear rectangle of 11.12 at the start of a pass, draws cut at whole primitives where a batch fills,
      each batch ended with MI_BATCH_BUFFER_END and run through GEM's execbuffer with every object it uses (targets with the write flag)
      and waited for. Push constants (512 bytes, CONST[0..31]) fill the program's uniform channels per draw. Present copies a B8G8R8A8
      image into the surface given by `set_present_surface` with XY_SRC_COPY_BLT (R9). DeviceInfo: `kFeatureBlendState`,
      `kFeatureLines`, `kFeatureAddressModes`, stencil, the constant blend colour, 16 texture units, 8 varyings, one target and vertex
      buffer, `max_image_dimension` 2048; integer, instancing, multisampling and every features2-4 bit clear. Checked by
      `IntelGen3GraphicsDeviceTest` on 945G, 915G and G33 through the batch model.
- [x] K3 Registration (`IntelGen3Registration.cpp`, the 16 PCI matches of section 1, class 0x03) and the `register` line.

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| Companion tables (Gen3.Commands.md, Gen3.Gen2Commands.md) | `generate_tables.py`, `IntelGen3Commands.hpp`, `IntelGen3Gen2Commands.hpp` | `IntelGen3ChipTest` | complete |
| 4, 5 registers | `IntelGen3Registers.hpp` | (static_asserts), every test | complete |
| 1, 4.1, 5.3, 16 identification and per-chip facts | `IntelGen3Chip.*` | `IntelGen3ChipTest` | complete |
| 4 configuration space, BAR sizing | `IntelGen3Pci.*` | `IntelGen3ChipTest` | complete |
| 4.2, 4.4, 9.1, 9.2 stolen memory, GTT sizes, MCHBAR | `IntelGen3Memory.*` | `IntelGen3MemoryTest` | complete |
| 7 steps 5 to 7, 9.2 GTT, scratch page, chipset flush, the copy for resume | `IntelGen3Gtt.*` | `IntelGen3GttTest`, `IntelGen3DeviceTest` | complete |
| 7 steps 9 to 13, 15.1 | `IntelGen3Setup.*` | `IntelGen3SetupTest` | complete |
| 14.1, 14.2 interrupts | `IntelGen3Interrupts.*` | `IntelGen3SetupTest` | complete; delivery polled (INTx gap) |
| 10.2, 10.3, 16 ring, requests, TLB workaround | `IntelGen3Engine.*` | `IntelGen3EngineTest`, `IntelGen3DeviceTest` | complete against the streamer model |
| 5.1, 9.3 to 9.5 tiling, fences, swizzle | `IntelGen3Tiling.*` | `IntelGen3TilingTest`, `IntelGen3GemTest` | complete; the bit-17 fix-up is applied by `IntelGen3Gem` |
| 14.3, 15.2 hang check, error capture, reset | `IntelGen3Reset.*` | `IntelGen3ResetTest`, `IntelGen3DeviceTest` | complete against the models |
| 10.4 blitter | `IntelGen3Blit.*` | `IntelGen3BlitTest`, `IntelGen3DeviceTest` | complete; XY_SETUP forms a gap |
| 10.1, 12 flips and scan-line waits | `IntelGen3Flip.*` | `IntelGen3BlitTest` | complete (encoders) |
| 15.3 clocks | `IntelGen3Clocks.*` | `IntelGen3BlitTest` | complete as far as the table goes |
| 7, 9.6, 15.4 bring-up sequence, GGTT space, submission, recovery, suspend/resume | `IntelGen3Device.*` | `IntelGen3DeviceTest`, `IntelGen3DevicePumpTest` | complete against the board model |
| Device instance (DriverArchitecture.md 3.14) | `IntelGen3Instance.*` | `IntelGen3DeviceTest`, `IntelGen3GemTest`, `IntelGen3GraphicsDeviceTest` | complete; offers `shader_backend()`, `gem()` and, on Gen3, `graphics_device()` |
| Registration | `IntelGen3Registration.cpp` | `IntelGen3DeviceTest` | complete; not in `Units.list` (R1) |
| 9.6, 11.1 to 11.7, 11.11, 11.12 3D packets | `IntelGen3State3d.*` | `IntelGen3Render3dTest` | complete |
| 11.8, 11.9, 11.13 textures | `IntelGen3Texture.*` | `IntelGen3TextureTest` | complete; formats and layouts the document leaves open are gaps |
| 11.10 fragment programs | `IntelGen3Program.*` | `IntelGen3Render3dTest` | complete |
| 11.10, 18.16 TGSI compiler, shader backend | `IntelGen3Compiler.*` | `IntelGen3CompilerTest`, `IntelGen3DeviceTest` | complete against the program model; refusals in the gaps |
| 11.2, 11.4 state emission, flushes, target rules | `IntelGen3Render.*` | `IntelGen3Render3dTest`, `IntelGen3VertexTest` | complete |
| 11.7, 11.11 vertex pipeline, indirect draws, flat sets, window position, facing | `IntelGen3Vertex.*` | `IntelGen3VertexTest` | complete |
| 17 kernel-to-user interface, 9.5 bit-17 fix-up, 9.4 fence use | `IntelGen3Gem.*` | `IntelGen3GemTest` | complete (gaps: GTT and WC mappings, soft pinning, sync files, capture) |
| 17 graphics device (DriverArchitecture.md 4.3) | `IntelGen3GraphicsDevice.*` | `IntelGen3GraphicsDeviceTest` | complete against the batch model; gaps listed (no consumer yet: R9) |
| Gen3.Gen2Render.md Gen2 3D | `IntelGen3Gen2Render.*`, `texture_layout_gen2` in `IntelGen3Texture.*` | `IntelGen3Gen2RenderTest` | complete against the blend stage model; gaps listed |
| Gen3.MpegMC.md MPEG-2 motion compensation | `IntelGen3Mpeg.*` | `IntelGen3MpegTest` | complete as a command encoder; the engine's behaviour is a gap |
| Device models | `tests/FakeIntelGen3Pci.hpp`, `tests/FakeIntelGen3Ring.hpp`, `tests/FakeIntelGen3Board.hpp`, `tests/FakeIntelGen3Fragment.hpp` (the fragment program decoder and executor), `tests/FakeIntelGen3Render.hpp` (the render engine executing 3D batches through the GTT: state packets, inline primitives, clears, depth, stencil, blending, texture reads, XY_SRC_COPY_BLT), `tests/FakeIntelGen3Gen2Pipe.hpp` (Gen2 packet decoder, rectangle lists, nearest sampling, blend stages) | (used by the tests above) | written from the document; assumptions at the top of each file |

Structural decisions:

- The ring bookkeeping is `intel_mem::IntelMemRing` (MemoryAndSubmission), whose rules are those of 10.2. The ring start, the request
  layout, the interrupt setup and the GTT enable are this unit's own: MemoryAndSubmission's versions differ from Gen3.md (R5).
- `IntelGen3Device` owns one engine. `submit_mutex_` serializes the ring, the engine, recovery and the GGTT allocators; `poll_mutex_` the
  interrupt work; wait() holds neither while it sleeps. The software IMR copy is protected by a `kernel::Mutex` inside
  `IntelGen3Interrupts` (thread context only).
- Step 7 (the flush page) runs before step 5, because the entry writes of step 5 already end in the chipset flush, which on Gen3 writes
  the flush page.
- The GGTT has two first-fit allocators: the mappable part (page 0 and the firmware's framebuffer reserved) and, on G33/Pineview, the
  part above the aperture, used first for buffers that need no CPU mapping.

## Never run on hardware

Nothing of this unit has run on a Gen2 or Gen3 machine: no such machine is attached, and QEMU emulates no Intel GPU of this age. Every
item is checked against the register and streamer models, which validate the driver against the document, not against hardware. The
unit is in no kernel image yet; once listed (R1) the x86-64 kernel reaches it through `GpuPool::set_unit_drivers` / `DriverHost::bind_pci`
for an Intel display function at 0:2.0 that the pool's own table does not drive. The AArch64, RISC-V and LoongArch images never get it
(`arch: x86_64`: these chips exist only in x86 machines).

## Open gaps

| Gap | Cause |
|---|---|
| Interrupt delivery (INTx) | 4.1: no chip here may use MSI; the x86-64 driver layer offers only message lines (DriverArchitecture.md 3.11). The instance polls from the wait loops and switches the function's INTx assertion off (PCI command bit 10, a PCI 2.3 fact the document does not state; a chip that hard-wires the bit to 0 ignores it). R2. |
| Poll intervals | The document gives the timeouts of 10.2 but no poll interval: 10 us (1 ms in the second stop phase); 100 us in the wait loops. |
| Hang timeout | 14.3 gives no value: 2 s of no movement of the completed sequence number, ACTHD and RING_HEAD. The self-test request of 7 step 17 must complete within 1 s; suspend drains for at most 500 ms. |
| Swizzle without the MCHBAR window | When the firmware left the window off and has no address for it, there is no bus space to make one (R3): the swizzle is reported unknown (9.5: tiled objects' pages stay pinned). DCC addressing mode 3 is not listed in 9.5: unknown. |
| Flush page | When the firmware left IFPADDR off on a Gen3 chip, the start fails ("no chipset flush page"): making one needs free bus address space (R3). |
| Gen2 chipset flush | 9.2 says "wbinvd on every CPU"; the unit writes back the written lines with clflush, which reaches every cache of the coherence domain for those lines. A flush with no range (after GTT entry writes, which go through MMIO) flushes no CPU lines. |
| Gen2 hang | 15.2: Gen2 has no reset; the ring is restarted past the guilty request "hoping the streamer resumes" (tested with the model only). |
| XY_SETUP_BLT / XY_SETUP_CLIP_BLT | Gen3.Gen2Commands.md names the opcodes; no source in the document gives their layout, so clipping (BR13 bit 30) is never set and the setup forms are not emitted. |
| G33 and Gen2 render clocks | 15.3 has render clock tables for 915 and 945 only, and a display core table for Pineview only: other values are reported as 0 (unknown). |
| Stolen memory use | Stolen memory is found and reported; only the firmware's framebuffer in it is kept. New buffers come from system RAM (allocating from stolen memory needs a reservation of the range in the kernel's memory map, which the unit has no service for). |
| Shutdown | The GTT stays enabled after stop() so that the display keeps scanning out the firmware's framebuffer; the entries the unit used point at its scratch page, which is freed with the device (the render engine is stopped and the ring registers cleared first). |
| Section 19 unknowns | IPEIR is captured raw, Gen2 PGTBL_ER is decoded both ways and never cleared (no source says how), the MCHBAR window is always enabled before the mirror is read. |
| Models | `FakeIntelGen3Ring` follows `MI_BATCH_BUFFER_START` without executing the batch (it records it); the board assumes the firmware's state listed at the top of `FakeIntelGen3Board.hpp`. The Gen3 3D packets and layouts are checked word by word against the document, the fragment programs by the executor of `FakeIntelGen3Fragment.hpp`; the Gen2 pipe model is described below. Performance is unmeasured. |
| Texture formats left out | 11.8 / section 19: the palette formats (A4P4, P4A4, the 4-bit indexed class: no source says how a Gen3 map selects a palette or what the entries hold), MONO8 (meaningful only with the undocumented 6x5 filter), the bump and signed formats (88DVDU, bump 655, QWVU, AXVU, LXVU, XLVU, AWVU2101010, VU1616: how the program consumes them is not described), and FXT1 (11.13 counts its blocks as 4 x 4; an FXT1 block covers 8 x 4 texels). Absent from `TextureFormat`. |
| Sampler kernels, chroma key, de-interlacer | 11.9 / section 19: the 4x4 kernels 1 and 2 and the 6x5 mono filter have undocumented coefficients (refused; the 4x4 flat filter is used only for shadow compares, as documented), the chroma key fields and SS3 bit 0 are never set. |
| Layouts 11.13 does not settle | Compressed volume textures on the 915 (the rule is given for rows of pixels), 915-class compressed cube maps with levels below one block per face step (the step table would stack them on the level before), and 945 compressed volumes whose block rows halve below the level's own size (100 rows: 25 blocks, then 12 for a level of 13): `texture_layout` returns Unsupported. The 945 volume rule is applied in blocks. |
| MS4 bit 8, MS2 bit 31 | Always 0 (section 19: the "right" layout and "untrusted surface" are named only). |
| Primitives and targets | DIB and zone-init primitives (section 19) are refused; clears use the clear rectangle. 4:2:2 colour buffers are refused (the channel select field is not described); the MPEG unit (H) renders its planes as 8-bit targets. Per-vertex depth offset (S4 bits 9 and 3) is never set: 11.7 does not place it in the vertex. |
| Fog constants | `emit_fog_mode` takes C1, C2 and the density as unsigned fixed point only (section 19: their sign is not documented). |
| Half-float coordinate order | 11.5 gives the 2 x 16-bit and 4 x 16-bit coordinate formats but not the order of the halves: the first component goes in the low half (little-endian memory order). |
| Cull winding convention | 11.5 says the hardware culls by winding in y-down window coordinates and the stencil sets must be swapped "when the API's front face is counter-clockwise"; `cull_mode_for` and `stencil_faces_for` take the winding as seen on the target with row 0 at the top. Needs a hardware test (one culled triangle of each winding). |
| Window coordinate limit | The vertex pipeline keeps vertices inside the viewport intersected with 0 to 2048 (2048 itself included, as a full 2048-pixel target needs; mesa-amber only falls back past it). |
| Compiler: integer operations | The TGSI integer and bit instructions (FSLT and the other mask comparisons, UADD to U2F, AND/OR/XOR/NOT, shifts, UCMP, UIF) are ShaderError::Unsupported: the Gen3 ALU has only floating-point opcodes (11.10), so 32-bit integers and masks cannot be represented. The device must leave integer features clear (K2b). |
| Compiler: TXL, arrays | TXL is Unsupported: the sampler takes a LOD bias (TEXLDB), there is no explicit-level opcode. Array texture targets are Unsupported (no array textures on Gen3). |
| Compiler: one colour output | More than one colour output, COLOR[n > 0] outputs, or ShaderOptions::color_targets above 1: Unsupported (one colour buffer, 11.4). Inputs INSTANCEID, VERTEXID and PSIZE: Unsupported (not interpolated). More than 8 coordinate-set inputs: TooLarge. |
| Compiler: precision | SIN/COS: range reduction by FRC and a degree-9 odd polynomial (error below 4e-6 in single precision; the hardware's own float precision is not documented and may be lower). ROUND is FLR(x + 0.5) (halfway cases round up, as GLSL allows). RSQ and LG2 take the absolute value (the opcodes do, 11.10). |
| Compiler: TEXKILL channels | 11.10 says TEXKILL tests "the first 3 (or 4, per raster rules)" channels. KILL_IF puts min(Z, W) into Z, so the result is right under either reading; the program model runs every test both ways. |
| Compiler: U temporaries | Texture coordinates are never U registers (11.10: the copy may cross a phase boundary); a value goes into U only if no texture instruction lies between its definition and its last use. This costs an extra phase for KILL and computed coordinates, as the document's rule says. |
| Compiler: flat inputs | `ShaderLink::flat` / `FragmentInput::flat` are reported; Gen3 has flat shading for the colours and fog only (S4), so flat coordinate sets are made flat by the software vertex pipeline (`VertexSetup::flat`: the provoking vertex's value on every vertex of the primitive, before clipping). |
| Compiler: undefined reads | A TGSI temporary read before it is written reads whatever its R register holds (TGSI leaves it undefined); the reference interpreter in the test starts temporaries at 0, so the tests never read unwritten channels. |
| Gen2: no clear packet | Gen3.Gen2Render.md describes no clear-parameters packet or clear primitive for Gen2, so `gen2::emit_fill` draws a diffuse rectangle list (colour only). |
| Gen2: S2, S3 and Modes5 fields | Section 10 of the companion: the S2 coordinate count is written in the 3 bits at bit 12 (drivers write 0 to 2); S3 point and line widths use the Gen3 conversions of 11.5; the fixed line and point width fields of Modes5 are not written (no source gives their position beyond the enable). The TMnS2 base mip level field (shift 1) is always 0, so a base level above 0 is expressed by pointing TMnS0 at that level's image. |
| Gen2: blend words | The compact (immediate 2) form has no argument 3/0 select and no counter-stage select (section 10): stages that need BLEND or sources outside one, factor, diffuse, specular and the texels use the full 0x7d8x form. BLEND_AND_ADD and the three MODULATE_AND_ADD operations are refused (no formula). The kill pipe takes ARG2 only. |
| Gen2: DOT3_RGBA | Follows Mesa's mapping (DOT4 with a 0x80808080 global factor; the alpha channels enter the sum) and is refused (Unsupported) when a colour operand reads a texel whose alpha is forced to one, because DOT4 then reads the forced alpha. |
| Gen2: base level with cube mip maps | A cube map with base level above 0 and mip filtering is BadArgument: the hardware lays the faces out from the base size, which the tree of the full size does not match. 2D mip maps with a base level work (the 915 layout stacks the levels). |
| Gen2: formats left out | The 4:1:1, indexed (palette), bump, DIB and FXT1 Gen2 formats are Unsupported: section 5 names them without the layout the sampler expects. The matrix form of the vertex transform packet is not emitted (only the disabled form, as every driver). |
| Gen2: model | `FakeIntelGen3Gen2Pipe` draws only XY rectangle lists with nearest sampling and the blend stages; depth, stencil, blending and fog are decoded but not rendered (the tests check those packets word by word). It is written from the document, not from hardware. |
| MPEG: engine behaviour | Gen3.MpegMC.md 7: how the engine picks among the four retained programs, how it steps after SET_ORIGIN (raster order is required by `emit_mpeg_picture`), skipped macroblocks, top-field-first 0, abort-on-error values, the mismatch-control bit and subsampling other than 1:1. The unit sends what the client sends; the output was never compared with a software decoder (that needs a 945 machine). |
| MPEG: slice decoding | Decode mode 1, SLICE and QM_PALETTE_LOAD are not offered: no client drives them and the slice data's input format is not described. The 5-vector (H.263) macroblock form is not emitted. Intra macroblocks must carry all six blocks (MPEG-2 4:2:0); MPEG-1 D pictures are not offered. |
| GEM: GTT and WC mappings | `mmap_gtt` (GEM_MMAP_GTT, MMAP_OFFSET of type GTT) and MMAP with the WC flag return ENODEV, the answer of 1.4 for a part without that mapping: the driver layer maps BARs only as uncached register spaces and its DMA memory has one caching type, so there is no way to give a process a write-combined view of the aperture or of the pages. CPU access is through cached MMAP and PREAD/PWRITE (with the bit-17 correction). Needs a driver-layer service for user mappings of aperture pages (R8). MMAP_GTT_VERSION still reads 5, as on Linux, where the version is reported whether or not a mapping succeeds. |
| GEM: soft pinning | EXEC_OBJECT_PINNED is refused (EINVAL) and HAS_EXEC_SOFTPIN reads 0: `RangeAllocator` (src/Utility) reserves a fixed range only permanently, so a caller-chosen address could never be given back (R6). |
| GEM: sync files, sync objects, capture | The FENCE_IN/OUT/ARRAY/SUBMIT and USE_EXTENSIONS execbuffer flags are EINVAL and their GETPARAMs 0: the kernel has no sync-file or DRM syncobj objects to pass fences through. EXEC_OBJECT_CAPTURE is EINVAL (HAS_EXEC_CAPTURE 0): the error capture of 15.2 records registers, not objects. |
| GEM: unknown swizzle wording | 9.5 says tiled objects' pages "stay pinned" when the swizzle is unknown; IoctlSemantics 1.10 says SET_TILING turns such a request into linear. The unit follows 1.10 (no tiled object ever exists then), so no page needs to stay pinned. |
| GEM: pages | Object pages are one physically contiguous `DmaBuffer` (the driver layer allocates no scatter lists), so a large object can fail with ENOMEM while memory is fragmented although enough pages are free; the shrinker runs once before that answer. |
| Graphics device: image size | `max_image_dimension()` is 2048 where the interface asks devices for 4096: drawing coordinates, the drawing rectangle and MS3 widths and heights stop at 2048 on Gen3 (11.4, 11.7, 11.8). Larger images are refused. |
| Graphics device: vertex stage on the CPU | Gen3 has no vertex hardware (11.7). Vertex modules must be native vertex functions (`ShaderModuleDesc::vertex_function`); a TGSI vertex shader is refused because the kernel has no CPU interpreter for TGSI. |
| Graphics device: features left clear | Integer formats and integer shader operations (the fragment ALU has floating-point opcodes only), instancing, several colour targets, multisampling, compute, geometry and tessellation, queries, copies and resolves, layered and mipmapped targets, depth textures, min/max sampler reductions, texel coordinates, anisotropy: their feature bits stay clear and the commands are refused (GdFailure::Unsupported, TextureRefused). |
| Graphics device: linear images only | Images are never tiled, so no fence register is spent on them and the CPU reads pixels through pread; the reference tiles render targets (Y) for speed (11.13), and the early depth test of 11.4 needs a tiled depth buffer, so it stays off. |
| Graphics device: synchronous submit | submit() waits for each batch before writing the next into the same batch object (one 4 KiB object): no overlap of CPU recording and GPU execution. |
| Graphics device: batch model limits | `FakeIntelGen3Render.hpp` samples level 0 of a map only (it has no derivatives for the level of detail), takes linear 32-bit maps and targets only, and does not apply the alpha test, logic ops, fog, stipple or dithering (the device never enables them). Mip selection on hardware is unchecked. |

## Integration requests

### R1: List the unit in Units.list
- File: `src/Hardware/Driver/Units.list`
- Change: add the line `src/Hardware/GraphicsProcessingUnit/Intel/Gen3` after `src/Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission`
  (the manifest `needs` that unit; `scripts/driver-unit-integrate.sh src/Hardware/GraphicsProcessingUnit/Intel/Gen3 --apply`).
- Why: the unit reaches the x86-64 image and `register_all_units()` only through the list.
- Without it: nothing of the unit is built into a kernel; `scripts/driver-unit-check.sh` covers it.

### R2: INTx lines on x86-64
- File: `src/Hardware/Driver/InterruptLines.hpp`, `src/Hardware/Driver/KernelInterruptLines.cpp`
- Change: a way to attach a routine to the legacy PCI interrupt of a function (level triggered, shared), for example
  `bool attach_pci_intx(PciAddress function, bool (*routine)(void*), void* context, const char* name)` routing the function's interrupt
  pin through the IOAPIC.
- Why: 4.1 forbids MSI on all these chips. With a line the instance would clear PCI command bit 10 and attach `IntelGen3Device::poll()`
  as the fast routine.
- Without it: interrupts are polled from the wait loops (`IntelGen3DevicePumpTest` and `IntelGen3DeviceTest` run that way).

### R3: Free bus address space
- File: a driver service beside `DriverServices` (`src/Hardware/Driver/DriverRegistry.hpp`), implemented over the kernel's PCI resource
  knowledge.
- Change: an implementation of `IIntelGen3BusSpace` (`IntelGen3Memory.hpp`: `allocate(bytes, alignment, limit, &address)`,
  `release`, `reserved_by_firmware`) or an equivalent shared interface the unit can adapt to; passed as `DeviceParts::bus_space`.
- Why: 4.4 step 2 (MCHBAR window) and 9.2 (the Gen3 flush page) need unused bus address space when the firmware assigned none.
- Without it: the unit uses the firmware's addresses; without a flush page a Gen3 start fails cleanly; without an MCHBAR address the
  swizzle is unknown. Covered by `IntelGen3GttTest`, `IntelGen3MemoryTest` (with a fake space) and `IntelGen3DeviceTest`.

### R4: DisplayLegacy shares IIR/IMR/IER
- File: `src/Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyInterrupts.*` (the DisplayLegacy unit)
- Change: on Gen2/Gen3 the display unit implements `IIntelGen3DisplayInterrupts` (`mask_and_clear`, `always_unmasked`, `acknowledge`,
  `handle`) and `IIntelGen3DisplayReset` (`save`, `restore` around GDRST) and leaves IMR/IER/IIR writes to
  `IntelGen3Interrupts::update_display_mask()`; the two are wired through `DeviceParts::display_interrupts` / `display_reset`.
- Why: 14.1 step 4 needs the user interrupt masked unless a waiter exists and one software copy of IMR; DisplayLegacy keeps the user
  interrupt always unmasked and writes IMR itself. 15.2: a Gen3 reset clears the display.
- Without it: the unit runs the render side alone (the display hooks are null) and leaves the display as the firmware set it.

### R5: MemoryAndSubmission divergences from Gen3.md
- File: `src/Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/` (for its owner to check against its own document)
- Change: `decode_gtt_size` takes the G33/Pineview GTT size from GMCH_CTRL bits 9:8 where Gen3.md 5.2 uses PGTBL_CTL bits 3:1;
  `gtt_enable_legacy` rewrites the current PGTBL_CTL instead of the value saved at the first probe (7 step 6.3; matters after a reset
  that clears it) and does not write it on G33/Pineview; `tile_height` gives 8/32 rows for every chip where Gen2 uses 16 and 915 Y
  uses 8 (9.3); the I9xx interrupt scheme keeps the user interrupt unmasked always (14.1 step 4); `emit_ring_request` does not have the
  12/16/8 store pattern of 10.3.
- Why: the two units would program the same chips differently.
- Without it: this unit does not use those functions; nothing breaks.

### R6: Releasable fixed ranges in RangeAllocator
- File: `src/Utility/RangeAllocator.hpp`
- Change: `bool allocate_at(uint64_t address, uint64_t bytes)` that takes a caller-chosen free range so that `release(address)` gives it
  back (today `reserve()` takes a range for good).
- Why: EXEC_OBJECT_PINNED (soft pinning, MemoryAndSubmission.md 17) places an object at the address user mode chose and must free it when
  the object moves or closes.
- Without it: soft pinning is refused and HAS_EXEC_SOFTPIN reads 0 (open gap); user-mode drivers use relocations.

### R7: A DRM file for Gen2/Gen3
- File: the Linux personality's DRM device files (`/dev/dri/card*`, `renderD*`)
- Change: map the i915 ioctls GETPARAM, GEM_GET_APERTURE, GEM_CREATE, GEM_CLOSE (DRM), GEM_MMAP, GEM_PREAD, GEM_PWRITE, GEM_SET_DOMAIN,
  GEM_SW_FINISH, GEM_SET_TILING, GEM_GET_TILING, GEM_EXECBUFFER2, GEM_BUSY, GEM_WAIT, GEM_THROTTLE, GEM_MADVISE onto `IntelGen3Gem`
  (one per open file for the handles; `GemExecParams::privileged` for a DRM master with CAP_SYS_ADMIN), copying the user structures in
  and out; the return values are already negative errno values.
- Why: section 17 is what a Gen3 user-mode driver (mesa-amber i915, the xf86 intel driver) calls.
- Without it: the interface is reachable from the kernel only (`IntelGen3Instance::gem()`).

### R8: User mappings of aperture pages
- File: `src/Hardware/Driver/` (a mapping service beside `IRegisterSpaceSource`)
- Change: map a range of a prefetchable BAR (the aperture) into a process write-combined, with a way to revoke it (zap) when the
  object is unbound or its fence is stolen.
- Why: GEM_MMAP_GTT and MMAP with WC (1.4, 9.4: fence stealing must remove CPU mappings).
- Without it: those return ENODEV (open gap).

### R9: A consumer for the Gen3 graphics device and its scanout
- File: `src/Graphics/Graphics3D/RenderNode*` / `src/Hardware/GraphicsProcessingUnit/GpuPool*` (DriverArchitecture.md 4.3, the
  "Upper layers not wired from `GpuNode::unit`" row), and the display unit that owns the Gen3 planes.
- Change: take `GpuNode::unit->graphics_device()` for a bound Gen3 adapter, and give the device the scanout surface through
  `IntelGen3GraphicsDevice::set_present_surface` (GGTT address, pitch, size and tiling of the plane's framebuffer, 32 bpp) whenever the
  display mode changes.
- Why: nothing consumes `graphics_device()` yet, and the unit does not own the display planes of section 12.
- Without it: the device draws (tested through the batch model), but present() returns false and no program reaches it.

## How to check

    scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/Gen3 --clean
    scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/Gen3 --test IntelGen3DeviceTest     # one test
    python3 -I src/Hardware/GraphicsProcessingUnit/Intel/Gen3/generate_tables.py                              # regenerates the command headers

Last run (wave 2, review after pass 1): `--clean`: compile x86_64: ok (25 sources, 0 warnings); all eighteen tests passed. The review added the allocation-failure walk to `IntelGen3GraphicsDeviceTest` and ran `IntelGen3DeviceTest`, `IntelGen3GemTest` and `IntelGen3SetupTest` under `-fsanitize=thread`: clean (the only output is GCC's -Wtsan note that TSan does not model `atomic_thread_fence`, used by the engine's barrier before RING_TAIL writes). The review after pass 6 made a relocation that has to be patched wait until no outstanding request still reads the holding object (before, the dword could change under a running batch); `IntelGen3GemTest` checks it with a hung request, which the call waits out through the hang recovery.

Tests: `IntelGen3ChipTest` (device table, features, configuration space, BAR sizing, generated tables), `IntelGen3MemoryTest` (every
stolen-size row, every base row, local memory, TSEG, GTT exclusion, MCHBAR), `IntelGen3GttTest` (entry formats, enable sequences,
bind/clear, both chipset flushes with their timeout, ordering), `IntelGen3SetupTest` (setup sequences, interrupt sequences, waiters from
eight threads, handler order), `IntelGen3EngineTest` (start with each timeout, request layout dword by dword, ring wrap, ring full,
sequence wrap, the i830 workaround, stop), `IntelGen3TilingTest`, `IntelGen3ResetTest` (GDRST forms and timeouts, hang check, decodes, a
full recovery), `IntelGen3BlitTest` (every blit, flip and scan-line encoding dword by dword, every refusal, nothing written on failure,
the clock tables), `IntelGen3DeviceTest` (registration and matches; start through `DriverHost` on all 16 device IDs with the write order
of section 7, the kept framebuffer, the self-test request run by the streamer through the GTT; blits through the ring; four threads
submitting and waiting; suspend and resume with the table, fences and PGTBL_CTL lost; hang recovery on 945 and G33, the Gen2 ring
restart, recovery at once after an instruction error; start() failing at every allocation on 945G, i830 and G33 and at each step, with
nothing left allocated and the PCI command register restored), `IntelGen3DevicePumpTest` (the same without threads, `KernelStubs.cpp`), `IntelGen3Render3dTest` (every 3D packet dword by dword with
its refusals and nothing written on failure, the MPEG client's load indirect packets, image placement past row 2047, the fragment
program encodings including the document's minimal program and every assembly rule, the state emitter's order, flushes, unchanged
groups, clears and full batches, the target rules), `IntelGen3TextureTest` (the layouts worked out by hand for each kind on 915 and
945, a sweep of about 18000 layouts checking that no images overlap or leave the buffer, map and sampler words with every conversion),
`IntelGen3VertexTest` (half floats against every finite half, the viewport transform and packing dword by dword, clipping checked by
area and bounds for 2000 random triangles, geometry behind the eye, oversized viewports, lines, points, indirect chunks with S0
re-basing), `IntelGen3CompilerTest` (the document's minimal program and a texture program word by word; every accepted TGSI
instruction, IF/ELSE nesting, KILL and KILL_IF in branches, literals, uniforms, inputs, depth and the output swizzles compiled, run on
the program model `tests/FakeIntelGen3Fragment.hpp` and compared with a TGSI interpreter over 400 random pixels, with TEXKILL testing
three and four channels; every limit and refusal; the backend's code, uniforms and metadata; memory running out at every allocation;
every prefix and about 3500 single-character changes of a program; six threads compiling at once), `IntelGen3GemTest` (on 945G with
no swizzle and with 9_10_11, Pineview with bit-17 swizzling, i830 and G33, through the started instance: every GETPARAM class, every
service's argument rules and errno values, relocations through the streamer model by handle and LUT with presumed offsets, every
execbuffer refusal, a relocation into a batch still read by a hung request waiting for the recovery, a fenced tiled object at its fence size and alignment with the fence written and given up when it turns linear, a
hung request (ETIME, busy bits, time left written back) and its completion, purging, the shrinker with the in-memory bit-17 layout
checked page by page before and after the pages come back at other addresses, pin and the aperture count, ENOMEM, and objects left
open given back at stop); `IntelGen3VertexTest` also covers flat sets (first and last provoking vertex, through clipping and for lines),
the window position and the facing sets. `IntelGen3GraphicsDeviceTest` (945G, 915G and G33 through the started instance, every batch
executed by `tests/FakeIntelGen3Render.hpp`, which reports any word it does not take: the device information; buffers and images with
their refusals, pixels of both channel orders checked in memory, write_rect, mip levels and generate_mipmaps; module and pipeline
refusals; triangles in B8G8R8A8 and R8G8B8A8 targets; varyings interpolated with w 1 and 2; push constants with 16- and 32-bit indices
and indices past their buffers; depth with three compare functions; stencil replace then equal, with colour writes masked off; source
over destination blending, separate alpha with the constant colour and a write mask; culling by both front faces; scissors inside,
partly outside and outside the target; textures in both orders with nearest and linear filters and the repeat, mirror, clamp to edge
and clamp to border modes; KILL_IF; lines and points; a 32-triangle draw through 1 KiB batches giving the picture of one 4 KiB batch;
each submit() failure; present() through the blitter; memory running out at every allocation index (heap and device memory) while a fresh device is made, given its resources, modules, pipeline and command buffer and runs a clear and a draw, with the arena's heap, device and GEM object counts back to their start after each attempt and the right picture once nothing fails; the device gone at stop; no device on i830).
The tests with threads (`IntelGen3SetupTest`, `IntelGen3DeviceTest`, `IntelGen3CompilerTest`) run with `tests/HostThreads.cpp`; `IntelGen3DeviceTest`, `IntelGen3SetupTest` and
`IntelGen3CompilerTest` were built with `-fsanitize=thread` again in the review after pass 6 and ran clean.

On real hardware, look first at the boot-log line of the instance: `running (polled: no INTx line)`, or `start failed: <step>` naming the
step of section 7 that failed (`no chipset flush page` is the expected one on a Gen3 machine whose firmware left IFPADDR off).
