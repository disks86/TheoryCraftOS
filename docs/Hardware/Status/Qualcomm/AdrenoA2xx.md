# Adreno A2xx: state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx` (manifest `Driver.unit`, name `AdrenoA2xx`, registered as `adreno-a2xx`,
namespace `hardware::adreno_a2xx`) drives the first Adreno generation (A200, A201, A203, A205, A220, A225) from
[docs/Hardware/Qualcomm/AdrenoA2xx.md](../../Qualcomm/AdrenoA2xx.md) and its companions. It builds on the wave 1 unit
`AdrenoCommandStream` (PM4 framing, the ring, the upload ports, `CP_ME_INIT`), which it links through `needs:`, and is therefore in the
AArch64 kernel image only (`arch: aarch64`). It offers `probe()` (identification) and `shader_backend()` (the TGSI to ir2 compiler)
upward, and `graphics_device()` (the 3D device on the GMEM renderer) in every image whose interface header can be built (not AArch64:
integration request R1). **Nothing in it has run on hardware or in
QEMU**: it is complete only against host tests on the shared register model and the unit's own GPU model (`tests/FakeAdrenoA2xxGpu.hpp`),
which is a reading of the same document. Every A2xx SoC is a 32-bit ARMv7 part (i.MX51/53, MSM7x27/7x30/8x60/8960, QSD8x50), so the
AArch64 image can never meet this GPU on a real machine (Open gaps).

This is the state after wave 2 pass 1 (the seventh implementation pass): context save and restore (M2, ContextSwitch companion sections
2-9) and the pixel-shader POSITION/FACE inputs (L4) are done, so the whole checklist is done or recorded under Open gaps. Pass 6: A20x
hardware binning (M1) is done and used by the 3D device. Pass 5: the 3D device (J4) puts the rendering parts together, so the whole required checklist is done. Up to pass 4: the
kernel side (identification, firmware, MMU with per-process tables and the in-ring switch, init, interrupts, submission, hang recovery with
the register dump, runtime idle, suspend/resume, registration with the housekeeping thread) is done and tested, and so is every rendering part below the device: surface and GMEM layout, the bin plan, the packet builders, the restore
sequence, counter queries, the ir2 instruction set, the format tables and fetch constants, the internal programs and helper buffer, all three
clears, the GMEM tile streams (per-tile state, mem2gmem, gmem2mem) and the sysmem path, the per-draw state and draws, and the TGSI to ir2
shader backend.

## Checklist

In bring-up order. `[x]` done and tested, `[ ]` remaining, `[gap]` recorded under Open gaps with its cause.

### A. Tables and identification (1, 5, companions)
- [x] A1 Generator `generate_registers.py`: every register and field of the AXXX and A2XX domains, the texture fetch constant fields, every
      enumeration, and the per-chip dump ranges of the Registers companion into `AdrenoA2xxRegisters.hpp`.
- [x] A2 Generator for the PerfCounters companion (groups, select/LO/HI registers, countables) into `AdrenoA2xxPerfCounters.hpp`.
- [x] A3 Chip catalogue (1): A200, A201, A203, A205, A220, A225 with GMEM, instruction store, pixel start, firmware names, A20x/A22x/A225
      flags; the chip ID from `qcom,adreno-XYZ.W` / `amd,imageon-200.N`, `qcom,adreno-%08x`, `qcom,chipid`; the KGSL numbering.
- [x] A4 Chip ID read from the GPU (`RBBM_PERIPHID1/2`, `RBBM_PATCH_RELEASE`) with the per-SoC corrections (MSM8x60, QSD8x50, MSM8625,
      MSM8960 v3) and the A225 patch-5 firmware. (`start()` cannot yet tell the SoC: see Open gaps and Integration requests.)

### B. Resources and power (1, 4, 15)
- [gap] B1 Platform node: register range `kgsl_3d0_reg_memory` (or the only one), interrupt `kgsl_3d0_irq`, clocks `core`/`core_clk` and
      `mem_iface_clk`; enable every listed clock, set the frequency on `core` (else `core_clk`), 200 MHz without an OPP table; power-down in
      reverse order and rollback on failure. Done and tested except the OPP table: the rate is always 200 MHz (Linux's default without one);
      reading `operating-points-v2` needs child-node access the platform bus does not offer (Open gaps, Integration requests).

### C. Firmware (8)
- [x] C1 PM4 and PFP lookup (`qcom/<name>` then `<name>`, the first location that works is remembered), image rules (PM4 4 mod 12 bytes,
      whole dwords, no empty images), protected-mode support from PM4 word 1, versions, the A225 IOMMU sync-lock version test; truncation
      and bit-flip tests.

### D. Memory (9)
- [x] D1 MH MMU page table (65520 entries, 262080 + 32 bytes, contiguous, zeroed, TRAN_ERROR area), entry format, map and unmap of 4 KiB
      pages, `MH_MMU_INVALIDATE` = 3 after every change, a VA allocator over 0x01000000-0x10feffff, `MH_MMU_PAGE_FAULT` decoding.
- [x] D2 Per-process tables and the in-ring page-table switch with protection off (9), the A20x VGT workaround draw pair, the A20x TLB flush
      per submission (KGSL). `create_space()` builds a table with the ring, memptrs and a zeroed helper page at the shared addresses
      (`map_at`); `submit(..., space)` switches when the job's table is not the CP's; `release_space()` waits for the space's last job and
      switches back by MMIO if the CP still points at it.
- [x] D3 GMEM: `RB_EDRAM_INFO` value (`edram_info_value`), the surface placement alignment (16 KiB, 32 KiB with the A20x fast clear) and
      the colour/depth bases of a tile (`gmem_tile_layout`).
- [x] D4 Surface layout: pitch and row rules per level, level sizes and offsets, resolve pitch, the Xenos tiled address (2D and 3D).

### E. Initialization (7)
- [x] E1 Hardware init steps 1-20 exact, with the A20x, A22x, A225 and MSM8960 variants and the 30 ms reset hold.
- [x] E2 CP start steps 21-31: ring (32 KiB, `CP_RB_CNTL` 0x0800020c), memptrs, ME and PFP upload, `CP_QUEUE_THRESHOLDS`, ME start,
      `CP_ME_INIT` (18 dwords, A225 store split, protection), `CP_SET_PROTECTED_MODE`, WPTR, idle wait.
- [x] E3 Idle wait (6): RPTR == WPTR then `RBBM_STATUS.GUI_ACTIVE` = 0, 1000 ms each.

### F. Interrupts (14)
- [x] F1 Fast routine: `MASTER_INT_SIGNAL`, MH (AXI error with the 44/45 debug reads, page fault), CP (re-read up to 10 times, fatal causes
      mask the interrupt), RBBM (RDERR decoding), acknowledgement of known bits only.
- [x] F2 Thread half: fence processing through `DeferredWork`, polling when no line could be attached, pumping without threads.

### G. Submission and recovery (6, 10, 15)
- [x] G1 Linux ring sequence per job (IB_PFD + type-2 per buffer, context-restore and IB-target rules, `CP_SCRATCH_REG2`, `CP_WAIT_FOR_IDLE`,
      `CACHE_FLUSH_TS` to memptrs + 4, `CP_INTERRUPT`), fences on a `FenceTimeline`, in-flight limit.
- [x] G2 Hang check every 250 ms: fence progress, IB1/IB2 base and size samples, 3 retries.
- [x] G3 Recovery: log scratch registers, `RBBM_SOFT_RESET` 1 / read / 0, power cycle, full init, the hanging job failed, the later jobs
      resubmitted. (No clock cycle between reset and init, as KGSL: see the decisions under Parts.)

### H. Power management (15)
- [x] H1 Runtime idle: power down after 66 ms without work (queue empty, RPTR at the committed WPTR, GPU idle), ME halted, interrupts
      masked, clocks off through `IGpuPower`; full init on the next submit, fences continuing. Polled every 10 ms by the housekeeping thread,
      which also runs the hang check.
- [x] H2 `suspend()` / `resume()` of the instance.

### I. Debug state (15)
- [x] I1 Hang dump: the per-chip register ranges, `CP_STATE_DEBUG` 0-0x14, the ME status window, the RBBM debug-bus selectors, the
      instruction store through 0x5000 only when hung; taken at every recovery before the soft reset (`copy_last_snapshot`). The SQ
      debug registers (0x0d05, 0x0dae-0x0dc1, SQ_DEBUG_MISC_0/1) on every chip and their second copy at + 0x1000 on A22x (with the RB
      second bank) are read as values (review after wave 2 pass 1); the SQ thread state behind them is not (Open gaps).

### J. Registration and upper interfaces (4, 17)
- [x] J1 `AdrenoA2xxRegistration.cpp`: compatibles, factory, `IDriverInstance` with status texts; `start()` undoes everything on failure.
- [x] J2 `IGpuProbe` (name; no memory of its own, `vram_bytes()` 0, since GMEM is an on-chip tile buffer reported through J3; no sensors).
- [x] J3 The MSM parameters (GPU_ID, CHIP_ID, GMEM_SIZE, GMEM_BASE 0x100000, MAX_FREQ).
- [x] J4 `graphics::IGraphicsDevice` on the GMEM renderer (`AdrenoA2xxGraphicsDevice`, pass 5): buffers and images in the MH MMU window,
      shader modules through the backend with each stage's share of the instruction store, pipelines with their fetches patched for the
      vertex layout and every state the device offers, command buffers recorded by `graphics::CommandRecorder` and run at `submit()` as
      GMEM frames (clears, draws, restore, resolve, tiles), frames and jobs split when their IBs fill, `present()` through the display.
      Built in every image but AArch64 (integration request R1); the registration offers it after the GPU starts.

### K. Rendering state (7, 11, 16)
- [x] K1 Packet builders: `CP_SET_CONSTANT` types 0-4, `CP_LOAD_CONSTANT_CONTEXT`, `CP_IM_LOAD_IMMEDIATE`, `CP_SET_SHADER_BASES`, the A20x and
      A22x draw initiators and index-size encoding.
- [x] K2 The per-context restore sequence (A20x and A22x).
- [x] K3 Texture and vertex fetch constants; the format tables (texture, vertex, render target, depth): `AdrenoA2xxFormats` (every row of
      the document's tables, SIGN / NUM_FORMAT / EXP_ADJUST per channel type, the 6-dword texture constant for 1D, 2D, cube and 3D with
      every field limit, the 2-dword vertex constant, Mesa's stream slots).
- [x] K4 GMEM tiling: bin size search, serpentine order, per-tile state, restore (mem2gmem) and resolve (gmem2mem) streams, sysmem path.
      `plan_bins` / `tile` (pass 2); `AdrenoA2xxTiling` (pass 4): the colour and depth surfaces of a frame, the frame state (RB_SURFACE_INFO,
      RB_COLOR_INFO, RB_DEPTH_INFO, the bin IDs), each tile's begin, restore (doc 11 step 2: the blit program with per-tile texture
      coordinates, depth first, A20x and A22x forms), draw setup (window offset, the helper scissor through CP_MEM_WRITE, RB_COPY_DEST_OFFSET,
      the A20x PS C64 tile offset), resolve (step 4, both forms) and the whole tile with the draw and resolve IBs; the sysmem setup.
- [x] K5 Clears: A22x, A20x, and the A20x fast clear (`AdrenoA2xxClear`: the common clear state, the A22x CLEAR_COLOR / RB_COPY_CONTROL /
      RB_DEPTH_CLEAR / LRZ / reuse sequence and its restore, the A20x PS C0 / Z offset / stencil reference form with the post-draw idle, the
      fast clear's pass plan for every buffer combination, its MSAA line surface, values, and the reload of the tile state).
- [x] K6 Draws: A20x DMA workaround and post-draw idle, A22x sequence and `UNKNOWN_2010`, count splitting. `AdrenoA2xxDraw` (pass 4): the
      register encoders of the depth/stencil, alpha test, blend, raster, viewport and scissor state, the per-draw state sequence (36 writes in
      the document's order, the viewport constants C65/C66), vertex buffers from slot 20, texture and shader constants, and the draw itself
      for both generations (VGT_INDX_OFFSET per chunk, A22x bounds, CP_DRAW_INDX and UNKNOWN_2010, the A20x DMA workaround and post-draw
      idle), split by `DrawSplitter`.
- [x] K7 Performance-counter queries (`CP_REG_TO_MEM` with ACCUMULATE).

### L. Shader instruction set (Isa companion)
- [x] L1 Generator for the ISA tables (`generate_isa.py` -> `AdrenoA2xxIsaTables.hpp`: the seven layouts checked to cover their bits
      exactly, 16 CF, 31 vector, 51 scalar and 10 fetch opcodes, the fetch enumerations); CF, ALU, texture and vertex fetch encoders and
      decoders (Xenos-wide addresses, every reserved bit checked), the whole-program decoder and encoder, the `ProgramBuilder` assembler
      (Mesa's EXEC grouping and wait bits, ALLOCs, NOP padding, exec addresses, the vertex fetch hints, slot limits); every truncated
      prefix and every single-bit flip of a program (an accepted flip encodes back to the same bits).
- [x] L2 `IShaderBackend`: TGSI to ir2 for vertex and pixel shaders (`AdrenoA2xxCompiler`, pass 4): every float operation of the parsed
      form, IF / ELSE / ENDIF through the predicate, KILL / KILL_IF, TEX / TXB / TXL in 1D, 2D, 3D and cube, vertex fetches with patch slots,
      fixed linkage locations, the constant rows with the reserved rows skipped, the target words. The integer and mask operations, UIF,
      array textures and reads of gl_FragCoord.z / .w are refused with `Unsupported` (Open gaps); POSITION and FACE inputs are L4.
- [x] L3 Vertex fetch patching when the vertex layout changes (`isa::patch_vertex_fetch` with `vertex_attribute_fetch`: format, sign,
      number format, exponent adjust, destination swizzle, stride, offset and stream slot rewritten in a compiled program, the rest kept).

### M. Optional parts (11, ContextSwitch companion)
- [x] M1 A20x hardware binning (`AdrenoA2xxBinning`, `compile_tgsi_binning`, the device): pipes of up to 6 x 6 tiles (more than 2 tiles, at
      most 8 pipes), tile codes, the binning variant of every vertex shader (position only, `wincoord` and `C64.x + R2.x`, 8 ALLOC MEMORY / EXEC
      pairs of eA with bit 61 and absolute C1 / C(3 + i), and eM0 with C(67 + 2i) / C(68 + 2i); the CF program ended after the pipes in use),
      the stream constants (header 0x0c) and window-to-bin mappings (0x18c) exactly as the document gives them, VS C64 per draw, the binning
      IB with `VGT_VERTEX_REUSE_BLOCK_CNTL` 0 / 2 around it, per tile the bin ID and `CP_SET_BIN_BASE_OFFSET`, `CP_DRAW_INDX_BIN` after the DMA
      workaround, and the in-place rewrite into NOP + `CP_DRAW_INDX` when a frame does not bin after all (binning IB full). Indexed, point and
      split draws are drawn without bin data in a binned frame (Open gaps).
- [x] M2 Context save and restore (`AdrenoA2xxContextSwitch`, `AdrenoA2xxGpu::create_context` / `submit(..., context)`): the per-context
      state buffer (companion 2: register image at +0x2000, ALU constants at 0, fetch constants and the shader shadow after the command
      area of 0x3000 with shadow writes or 0x9000 without, an instruction-store image of 6144 or 18432 bytes per stage, 8 KiB aligned);
      the switched register ranges of A20x, A220 and A225 (3); the register save with `CP_LOAD_CONSTANT_CONTEXT` shadowing or, without it, a
      `CP_REG_TO_MEM` per dword after `CP_WAIT_FOR_IDLE`-style idles, and the separately handled registers (SQ_GPR_MANAGEMENT, TP0_CHICKEN,
      the 29 VSC registers on A22x, the 8 boolean and 56 loop dwords) copied into the restore buffer's value dwords (4, 5); the register
      restore with the initial values (6); the shader save with `CP_IM_STORE`, the `CP_SET_SHADER_BASES` fixup and the shader restore with
      `CP_IM_LOAD` (7); the GMEM save and restore with the unit's own copy programs, the quad in fetch slot 11, the COLORX table and the
      shadow surface sized from GMEM (8); the ring sequences with the context-id write to memptrs, the 0x2eadbeef marker, protected-mode
      toggles, the A20x/A220 `CP_SET_SHADER_BASES` re-send, the A225 empty draw after 50 switches without a GMEM save and the A20x bin base
      offset (9). The current context is saved before runtime idle and suspend. Preamble contexts are neither saved nor restored.
- [x] L4 Pixel-shader POSITION and FACE inputs (main document 11, "Shaders and program state"): `SQ_PROGRAM_CNTL.PARAM_GEN`,
      `SQ_CONTEXT_MISC.PARAM_GEN_POS` = the number of interpolated inputs (at most 15, else `TooLarge`) and `SC_OUTPUT_SCREEN_XY`; the
      prologue makes gl_FragCoord.xy = |R(n).xy| + 0.5 (+ PS C64, the tile origin, on A20x) and FACE = +1 / -1 from the sign of R(n).x
      through `RECIP_IEEE` (so that a negative zero gives -inf, back-facing, at window x = 0). Duplicate or indexed inputs are refused, and so
      are reads of gl_FragCoord.z / .w (Open gaps).

## Parts

| File | What it is | Checklist |
|---|---|---|
| `generate_registers.py` | Reads the Registers and PerfCounters companions and writes the two generated headers (asserts the counts: 371 registers, 39 enumerations, the 100/102/109 dump ranges, 13 counter groups). Run `python3 -I generate_registers.py` in the unit folder after a companion changes. | A1, A2 |
| `AdrenoA2xxRegisters.hpp` (generated) | `reg::k<Name>` dword offsets, `reg::k<Name>_<Field>` as `driver::RegisterField`, `vsc_pipe_*(i)`, texture fetch constant fields `kSqTex<d>_<Field>`, `reg::e::<enum>::k<Value>`, `kDumpA200/A220/A225`, `kRegisterNames`. | A1 |
| `AdrenoA2xxPerfCounters.hpp` (generated) | `perf::kGroups`: per group the select/LO/HI registers and every countable. | A2 |
| `AdrenoA2xxChip.hpp/.cpp` | The six chips, both chip-ID numberings, the compatible and `qcom,chipid` parsers, the KGSL register read with the per-SoC corrections, the A225 patch-5 image, `shader_bases_word`, `edram_info_value`, the MSM parameters. | A3, A4, D3 (part), J3 |
| `AdrenoA2xxFirmware.hpp/.cpp` | PM4/PFP lookup (`qcom/<name>`, then `<name>`, the PFP tried first where the PM4 was found), the size rules, versions, protected-mode support, the A225 sync-lock test. | C1 |
| `AdrenoA2xxMmu.hpp/.cpp` | The flat MH MMU table below 4 GiB with its TRAN_ERROR area, entries, map/unmap that change nothing on failure, `MH_MMU_CONFIG`, page-fault decoding, and a locked address space with a VA allocator that invalidates the TLB after every change. | D1 |
| `AdrenoA2xxGpu.hpp/.cpp` | Init steps 1-31 in the document's order with the chip and SoC variants, the idle wait, the Linux submission sequence (three buffer kinds, scratch 2, WFI, CACHE_FLUSH_TS, CP_INTERRUPT), fences widened from 32 bits onto a `FenceTimeline`, the interrupt routine (MH with the AXI debug reads, CP with the 10 re-reads and fatal masking, RBBM RDERR), the 250 ms hang check (fence, IB1/IB2 samples, 3 retries), recovery (scratch log, soft reset 1/read/0, full init, the hanging job failed, the later ones resubmitted), suspend/resume. | E1-E3, F1, F2, G1-G3, H2 |
| `AdrenoA2xxRegistration.hpp/.cpp` | `register_adreno_a2xx`: matching, the chip from the node or the GPU, clocks, firmware, init, interrupt line or polling with `DeferredWork`, the probe, the shader backend, the 3D device (not on AArch64), undo on every failure, suspend/resume with the clocks. | B1, J1, J2, J4 |
| `AdrenoA2xxLayout.hpp/.cpp` | Linear surface layout per level (pitch, rows, slice, offsets, the PITCH and resolve-pitch fields, the size limits), the Xenos tiled address (2D, 3D) and tiled sizes, GMEM alignment and tile bases, the bin plan and the serpentine tile order. | D3, D4, K4 (part) |
| `AdrenoA2xxPackets.hpp/.cpp` | `CP_SET_CONSTANT` in the five spaces, `CP_LOAD_CONSTANT_CONTEXT`, `CP_IM_LOAD(_IMMEDIATE)`, `CP_SET_SHADER_BASES`, `CP_SET_DRAW_INIT_FLAGS`, the A22x and A20x initiators and draw packets, `CP_DRAW_INDX_BIN`, the A20x DMA workaround, draw splitting, the 16-step restore sequence, counter queries. Refusals are recorded on the writer (`BadArgument`) and append nothing. | K1, K2, K6 (part), K7 |
| `generate_isa.py` | Reads the Isa companion and writes `AdrenoA2xxIsaTables.hpp` (asserts that each layout covers its 48 or 96 bits once, and the opcode and enumeration counts). Run `python3 -I generate_isa.py` after the companion changes. | L1 |
| `AdrenoA2xxIsaTables.hpp` (generated) | `isa::<layout>::k<Field>` bit positions, `kCf*`, `kVec*` (with operand counts), `kSca*`, `kFetch*` opcodes and name tables, the address-mode, buffer and filter enumerations. | L1 |
| `AdrenoA2xxIsa.hpp/.cpp` | CF/ALU/fetch encoders and decoders, swizzle helpers, `decode_program` / `encode_program`, `ProgramBuilder`, `highest_register`, `patch_vertex_fetch`. | L1, L3 |
| `AdrenoA2xxFormats.hpp/.cpp` | `fetch_format`, `packed_fetch_format`, `render_target_format`, `color_format_swizzle`, `depth_format`, `texture_constant`, `vertex_constant`, `vertex_attribute_fetch`. | K3, L3 |
| `AdrenoA2xxContextSwitch.hpp/.cpp` | The state-buffer layout, the switched register ranges per chip, the GMEM shadow size and COLORX tables, the four GMEM copy programs, `build_context_commands` (every IB of companion sections 4-8 written into the command area, with the cross-references that patch the restore buffer), `emit_context_save` / `emit_context_restore` (section 9 with the workarounds). Refusals: `BadArgument`, `TooLarge` (command area), `OutOfMemory`. | M2 |
| `AdrenoA2xxInternal.hpp/.cpp` | Integer float helpers (`float_bits_of_ratio`, `unit_float_times`), the 72-byte helper buffer, the four internal programs, `emit_program` (IM_LOAD_IMMEDIATE of both stages, SQ_PROGRAM_CNTL, SQ_CONTEXT_MISC, SQ_INTERPOLATOR_CNTL), the slot-26 helper vertex constants. | K4 (part), K5 |
| `AdrenoA2xxClear.hpp/.cpp` | The A22x, A20x and A20x fast clears. | K5 |
| `AdrenoA2xxSnapshot.hpp/.cpp` | The hang dump in KGSL's order: register ranges, the indexed debug windows, the debug-bus selectors with `RBBM_PM_OVERRIDE2` forced and restored, the instruction store when hung; reads beyond the register window are skipped and mark it incomplete. | I1 |
| `AdrenoA2xxTiling.hpp/.cpp` | `color_surface`, `depth_surface`, `GmemFrame`, `emit_gmem_frame_state`, `emit_tile_begin`, `emit_mem2gmem`, `emit_tile_draw_setup`, `emit_gmem2mem`, `emit_tile` (with `TileStreams`), `emit_sysmem_setup`. | K4 |
| `AdrenoA2xxBinning.hpp/.cpp` | A20x binning: `plan_pipes`, `tile_pipe`, `tile_bin_code`, `bin_stream_bytes`, `bin_stream_constant`, `bin_pipe_constants` (one exact ratio each, no FPU), `emit_bin_frame_constants`, `emit_bin_vertex_offset`, `bin_program_cntl`, `bin_mode_control`, `emit_bin_pass`, `emit_bin_tile`, `draw_bins`, `emit_bin_draw`, `rewrite_bin_draw`. The compiler's binning variant and `patch_binning_pipes` are in `AdrenoA2xxCompiler`; the device (`GdLimits::binning`, `bin_ib_dwords`, `bin_vertices`) and `TileStreams::bin_stream_address` use them. | M1 |
| `AdrenoA2xxDraw.hpp/.cpp` | `DrawState` and its encoders (`depth_control`, `stencil_ref_mask`, `color_control`, `blend_control`, `mode_control`, `vtx_cntl` ...), `emit_draw_state`, `emit_vertex_buffers`, `emit_texture_constants`, `emit_shader_constants`, `DrawCall`, `emit_draw`. | K6 |
| `AdrenoA2xxCompiler.hpp/.cpp` | `AdrenoA2xxShaderBackend` (`gpu::IShaderBackend`, "Adreno A2xx ir2"), `compile_tgsi`, `link_location`, `constant_row`, the `kTarget*` metadata words. Parses with the shared `gcn::parse_tgsi` (in the AArch64 kernel through `cmake/aarch64.cmake`; the tests link `TgsiParse.cpp` and `SoftFloat.cpp`). | L2 |
| `AdrenoA2xxGraphicsDevice.hpp/.cpp` | The 3D device (`graphics::IGraphicsDevice`): buffer, image (B8G8R8A8 / R8G8B8A8 kept as B8G8R8A8 with mip levels, D32Float kept as D24S8 with an optional stencil plane), shader module, pipeline and command-buffer objects in `Hive`s; `submit()` turns a recording into frames (plan, clears, per-draw programs / state / constants / textures / vertex stream / draw into the draw IB, the resolve IB, a main IB per job with the restore sequence, frame state and every tile) and waits for each job; `GdLimits`, `GdFailure`. Empty on AArch64. | J4 |
| `tests/FakeAdrenoA2xxStream.hpp` | A PM4 stream parser for the tiling and draw tests: type-0 writes, type-3 packets with their payload, matching against expected sequences. | tests |
| `tests/FakeAdrenoA2xxShader.hpp` | A model of the shader core that runs one thread of a decoded program (sources with swizzle/abs/negate, every vector and scalar operation the compiler emits, masks, clamps, exports, the predicate, KILL, vertex and texture fetches), so compiled programs are checked against host arithmetic. | tests |
| `tests/FakeAdrenoA2xxGpu.hpp` | The GPU model: upload ports, halt, soft reset, the MMU walk, a CP that runs the ring on WPTR (type 0/2/3, ME_INIT, protected mode, IB_PFD walk, CACHE_FLUSH_TS through the MMU, CP_INTERRUPT), computed `MASTER_INT_SIGNAL`, injectable hangs, page faults, stalls and a busy GPU; protected mode drops type-0 writes below 0x200 and raises
the CP protection fault; `CP_DRAW_INDX_BIN` reads its index buffer through the MMU. | tests |

Decisions taken where the sources differ (all from the document; none needs hardware to decide, but each is a hardware test listed under Never run):

- Init follows mainline's order and values (section 7), with KGSL's values where the document says to: `RBBM_CNTL` 0xffff on A20x (16), the
  MSM8960 clock overrides (step 14). `MH_ARBITER_CONFIG` is mainline's 0x07c8e590. The reset value is always 0xffffffff at init (KGSL's 1 on A22x
  after the first reset is not used); recovery writes 1, reads it back, writes 0, then runs the full init.
- Submission is the Linux sequence (section 10), not KGSL's (no start-of-pipe timestamp, no A20x extra CACHE_FLUSH).
- The device-tree numbering wins when the node gives an ID; A201 is only 0x02000001; other patch levels of rev 200 are A200 (Mesa's any-patch entry).
- Recovery does not cycle the clocks between the soft reset and the init (the GPU object has no handle on them); KGSL recovers the same way.
- `MH_AXI_ERROR`, `MH_DEBUG_CTRL` and `MH_DEBUG_DATA` are not in the Registers companion's database; their offsets come from the section 5 table and
  are defined by hand in `AdrenoA2xxGpu.hpp`.
- Pass 2, where the document leaves a detail open and the reference trees were consulted (facts only):
  - `CP_STATE_DEBUG` is read for indices 0-0x13 (count 0x14, KGSL); the ME status window is `CP_ME_CNTL` index 64, 44 reads of `CP_ME_STATUS`;
    the RB, PC, GRAS and MIU debug windows are read on A22x only and `PA_SU` 0-0x1a on A20x only, as KGSL does; `RBBM_PM_OVERRIDE2` is set to
    0xff during the debug-bus reads and restored after.
  - The in-ring switch (and the A20x per-submission flush) leaves out `CP_SET_PROTECTED_MODE` when the PM4 image has no protected-mode support,
    since those packets do not exist in that microcode.
  - `plan_bins` rounds the area origin down to 32 and widens the area by the same amount (Mesa); the (nx - 1, ny + 1) tweak is taken only when
    the wider bin still fits 512 pixels.
  - The linear layout follows Mesa (each slice 4 KiB aligned, levels packed one after another holding all layers), not the Xenos 3D layout.
  - Counter samples use `CP_REG_TO_MEM` with the register count field 0 (one dword) and bit 31 set, Mesa's A2xx form; the shared writer's
    `reg_to_mem` requires a count of at least 1, so the packet is built directly.
  - The loop constant space is 56 dwords (32 loop constants and the 24 dwords KGSL restores with them, ContextSwitch companion).
- Pass 3:
  - ISA field widths follow the Xenos reading where the Isa companion gives one (12-bit EXEC address, 13-bit LOOP/JMP/CALL address,
    `is_predicate_clean`, `is_repeat`, `is_predicated_break`, the vertex fetch's prefetch count / index rounding / mini fetch); ALLOC `size`
    keeps Mesa's 4 bits. NOP and MARK_VS_FETCH_DONE must carry nothing but the opcode; RETURN uses the JMP/CALL layout. Vector opcode 30,
    scalar opcodes 41 and 51-62, TEX_RESERVED_4, aniso/arbitrary filter value 6, vertex fetch sub-slot 3 and undefined surface formats are refused.
  - The builder sets the wait bit on the first slot of an EXEC whose kind differs from the previous EXEC's (not on the program's first slot,
    and not after an ALLOC that does not change the kind).
  - 16.16 fixed-point data gets NUM_FORMAT INT (the integer scaled by 2^-16); the document says INT for "non-normalized integer data".
  - A cube's texture constant DEPTH is 6, not 6 - 1 (the document says "6 for a cube"; Mesa's fd2_texture.c confirms the literal value). 2D
    textures carry no layers: Mesa has no A2xx 2D arrays and the document gives no layer field, so 2D depth must be 1.
  - The texture constant's LOD bias is written only with mip filtering (as the document says Mesa does).
  - BGR-ordered formats (B5G6R5, B5G5R5A1, B4G4R4A4, B8G8R8A8, and B2G3R3, which Mesa marks untested) are sampled with SWIZ (Z, Y, X, W):
    the hardware's X is taken to be the format's lowest channel, which the document implies but does not state.
  - The internal programs are assembled from the document's rules (it names them but does not list their instructions): position from fetch
    slot 26.0 (32_32_32_FLOAT, XYZ1), the blit's texture coordinate from 26.1 (32_32_FLOAT, XY01), moves as MAXv a, a; a vertex shader always
    allocates and writes parameter 0 (the solid one exports its position there), since an ALLOC must precede the EXEC holding exports.
    `SQ_PROGRAM_CNTL` = VS/PS_REGS (0x80 for none) | VS_RESOURCE | PS_RESOURCE | VS_EXPORT_COUNT | PS_EXPORT_MODE 2; `SQ_CONTEXT_MISC` =
    centres only | PARAM_GEN_POS.
  - The A22x clear writes RB_COPY_CONTROL and RB_DEPTH_CLEAR only when depth or stencil is cleared, in the document's order. RB_DEPTH_CLEAR is
    the exact floor of depth x scale (`unit_float_times`); for 24/8 that equals Mesa's double product, for 16-bit (x 0xffffffff, 56 bits) the
    double product could round differently very close below an integer.
  - The fast clear's one-pass case (colour and depth of one size cleared together) writes the colour half from GMEM 0 and the depth half at the
    tile's real depth base (the document gives no bases for it; the line count of half the pass never reaches that base, shown in the test).
    PS C0 takes byte i of the value as component i. Its passes always enable depth, stencil and all colour channels (both halves are written).

- Pass 4:
  - The depth buffer is restored and resolved through a colour view with 8-bit channels of the same size (COLORX_8_8_8_8 / FMT_8_8_8_8 for
    D24S8, COLORX_8_8 / FMT_8_8 for D16), so the bits are copied exactly; the document gives the steps but not the formats used for depth.
  - The restore also writes VGT_INDX_OFFSET = 0 and RB_COLOR_MASK = 0xF, and the resolve PA_CL_VTE_CNTL in its normal form, so neither depends
    on the state a previous draw left; the document's step lists do not name them. The restore's texture constant clamps nothing (WRAP);
    the resolve's window scissor is the frame size. RB_COPY_DEST_INFO carries no SWAP (as the document's step 4).
  - The sysmem path renders colour only (the document gives no depth form for it) and writes the bin IDs 0 and, on A20x, PS C64 = 0.
  - Polygon offset: the front, back and para enables map directly onto PA_SU_SC_MODE_CNTL; the units are written unscaled. The blend constant
    is written as bytes (as the restore sequence's 0, 0, 0, 0xff). An immediate index source is refused: indices are given as a buffer.
  - Compiler: a fixed location per semantic (COLOR 0-1, GENERIC 0-13 -> 2-15) instead of per-pipeline linking, so both stages agree
    without seeing each other; a vertex shader without parameter outputs exports its position as parameter 0 (an ALLOC must precede it).
    ROUND is to nearest even through FLOOR / FRAC / CNDE; DIV is a per-component RECIP_IEEE then MULv; constants with `|x|` are moved to a
    register first (only registers have the abs bit). IF nesting keeps one mask register per level (parent x cond, ELSE parent - mask) and
    PRED_SETNEs of the innermost mask predicates the block; fetches inside a block are predicated too. ShaderOptions::color_targets above 1 and
    write_depth change nothing (A2xx has one render target and the shader always writes depth when it declares it); the program always ends
    (standalone).

- Pass 5 (the 3D device):
  - Conventions are Vulkan's. The viewport is written as scale (w/2, h/2, max - min) and offset (x + w/2, y + h/2, min) with
    PA_CL_CLIP_CNTL.DX_CLIP_SPACE_DEF (z clipped to 0..w) and no y flip, since the window's y grows downward as the interface's does; the
    front face is PA_SU_SC_MODE_CNTL.FACE = 1 for a clockwise front, judged as the window is seen. The document states neither for these
    conventions (Never run).
  - Every image is linear (section 9's layout, 32-pixel pitch). R8G8B8A8 is kept as B8G8R8A8: the CPU sees 0xAARRGGBB either way and the
    sampler reads it with the BGR swizzle, so one GMEM colour format serves both. D32Float is drawn as D24S8 (the only 32-bit depth format)
    and cannot be sampled or read by the CPU (`limits.sampled_depth` false).
  - The instruction store is split as `SQ_INST_STORE_MANAGMENT` 0x180 of the restore sequence gives it: 384 vertex instructions, the rest
    for the pixel shader; each module is compiled with `max_code_bytes` for its share, and both programs load at 0 of their part.
  - Every vertex attribute comes from the one vertex buffer (stream slot 20.0) with the pipeline's stride (at most 255 bytes, the fetch's
    8 bits). Float, half, 8/16-bit normalised and BGRA8 / BGRX8 attributes are fetched (BGRA8 with the destination swizzle Z, Y, X, W);
    integer and packed 10/10/10/2 and 11/11/10 attributes are refused (no integer ALU path; the document gives no vertex form of the
    packed words).
  - A pixel shader with flat inputs is refused: no source says how `SQ_INTERPOLATOR_CNTL.PARAM_SHADE` picks flat shading per parameter, so
    the register is written 0xffffffff as Mesa writes it, and only perspective inputs are taken (Open gaps).
  - A base vertex (`vertex_offset` of an indexed draw) moves the vertex fetch constant's address by `vertex_offset x stride` (VGT_INDX_OFFSET
    stays 0 for indexed draws, section 11); one that moves it outside the buffer is refused with `Unsupported`. Instancing (more than one
    instance, or a first instance) is refused: the vertex shader has no instance number.
  - Every draw IB starts with the pass's clears (A22x, A20x, or the A20x fast clear when `fast_clear_usable` says so, the frame planned with
    the 32 KiB depth alignment the fast clear needs) and its first draw, and the first after a clear, emits programs, state, both stages'
    constant rows (push constants for CONST, literals, the reserved rows 64-66 left alone) and the texture constants again, since the
    restore, the clears and the resolve load programs and state of their own; later draws emit only what changed, and each draw its vertex
    stream.
  - A target that the pass does not clear is restored at every tile (the colour unless `clear_color`; the depth unless the depth is cleared
    and the stencil too, or the image has no stencil plane, whose bits are cleared with the depth). A depth-only pass draws its colour half
    into a dummy 4 KiB surface that is neither restored nor stored. A pass that neither clears nor draws runs nothing.
  - A draw IB that would pass `GdLimits::draw_ib_dwords` (64 Ki dwords) ends the frame: the frame runs, and the pass goes on in a new frame
    that restores every target. A main IB that would pass `main_ib_dwords`, or a job whose tiles' restore coordinates fill their area, runs
    as a job of its own; the next job starts with the restore sequence and the frame state again. `submit()` waits for each job (10 s).
  - The clear colour is converted with round-to-nearest (softfloat, no FPU in the kernel); the fast clear's 32-bit value is the colour as
    the B8G8R8A8 memory holds it (B in the low byte), since the resolve copies GMEM bytes unchanged. Blend constants are written as
    unorm8 bytes (pass 4's choice).
  - Sampler state: nearest / linear filters, the mip filter with the level range from `min_lod` / `max_lod` and the bias in 1/32;
    ClampToBorder (the border colours of `sq_tex_border_color` are not given), anisotropy, comparison and reductions are refused with
    `TextureRefused`.

## Never run on hardware

Wave 2 pass 1 adds: every context switch (the shadowing, the register reads, `CP_IM_STORE` / `CP_IM_LOAD`, the GMEM copies and the switch
workarounds; only the GPU model's reading of the companion has run them) and the param input of the pixel shader (only the shader-core model).

Pass 6 adds: the whole A20x binning path: the binning variant's exports and the R2.x it reads (the hardware's preload, which the unit keeps by
starting the inputs at R3), the stream constants, the bin codes, `CP_DRAW_INDX_BIN` skipping primitives, and the rewrite. Only the shader-core
model and the GPU model (which logs the packets and walks the IBs, but neither exports memory nor culls) have run it.

Pass 5 adds: the whole 3D device: a frame of clears, draws, restore and resolve on a real GMEM, the viewport and front-face conventions above,
the fast-clear value order, the base-vertex shift, the instruction-store split, and every state combination a real program sets.

Pass 4 adds: the tile streams (restore and resolve through colour views of depth, the window offset and helper scissor), the sysmem path, the
per-draw state, and every compiled shader (only the model in `tests/FakeAdrenoA2xxShader.hpp`, a reading of the Isa companion, has run them).

Pass 3 adds: every ISA encoding (the document marks the Xenos-only opcodes as untested on A2xx), the internal programs, the fast clear's
MSAA line trick and both other clears, the texture constant layout and the BGR swizzles.

No A2xx board is available and QEMU has no A2xx model. Everything is checked against the document through host tests on the shared register
model and the unit's GPU model, which is a reading of the same document: a misreading would be in both. Each of these is a hardware test:
the init order and values on A200/A201 (i.MX53/i.MX51) and A220/A225, CP_ME_INIT completing with the linux-firmware images, the MMU walk and
fault reporting, the CP_INT_STATUS re-read, the hang check against a real hang, recovery, suspend/resume, runtime idle, the in-ring table switch
and the A20x VGT workaround, the dump windows, the restore sequence, the layout and tiled-address formulas (the document marks the tiled
address as Xenos-derived and untested on A2xx) and the bin plan.

## Open gaps

| Gap | Cause |
|---|---|
| A20x binning: indexed draws, point draws and draws over 32766 vertices are drawn without bin data in a binned frame | The document says the binning shader reads the vertex's index from R2.x but not whether, for an indexed draw, that is the fetched index or the vertex's ordinal in the draw (a fetched index can pass the draw's slice of the stream); a split draw would need a stream offset per chunk the document does not describe. Point draws never use bin data (document). The frame still bins its other draws, which the document allows. |
| A20x binning: the meaning of the exported byte, of the stream constant's Y and Z, and of bit 61 on the eA export | Not decoded by any source (document, Open gaps); the unit uses Mesa's values as the document says to. The mapping's z and w (0.5, 0) are written unscaled: the document's "all multiplied by 256/255" is read as applying to the offsets and scales (x, y). Hardware tests. |
| A22x binning is not used | The A22x visibility-stream format and programming sequence are not described in any source (document, Open gaps); A22x renders without binning as Mesa does. |
| The per-SoC corrections of the KGSL chip-ID read are not applied at start | The node does not tell which machine it is on (`PlatformDevice` has no machine compatible), so `start()` passes `Soc::Unknown`; MSM8x60, QSD8x50, MSM8625 and MSM8960 v3 would read wrong IDs when their node gives none. Integration request R2. The corrections themselves are implemented and tested (`kgsl_chip_id`). |
| The OPP table is not read; the core clock is always 200 MHz | `IPlatformBus` offers a device's own properties and phandle lookup of devices only, not the child nodes of `operating-points-v2` (`opp-hz`). Integration request R3. |
| The SQ per-thread state is not in the dump (the SQ debug registers and their + 0x1000 copy are) | The document gives the SQ debug registers' addresses but no field layout and no selector values for SQ_DEBUG_TB_STATUS_SEL, so the dump holds their current values only. Which chips have the + 0x1000 copy is not said; the unit reads it on A22x, where it reads the RB copy. |
| Integer and mask TGSI operations, UIF and array textures are refused (`ShaderError::Unsupported`) | The A2xx ALUs compute in float only, with no integer data path (Isa companion), and the texture unit has no array textures. The device falls back to the CPU renderer for such shaders, as the backend contract says. |
| Pixel-shader reads of gl_FragCoord.z and .w are refused (`ShaderError::Unsupported`) | The document describes only x, y and the facing sign in the param register (main document 11); it says nothing of where depth or 1/w reach the pixel shader. Shaders that read only .xy (or FACE) compile. |
| gl_FragCoord on A22x has no tile origin added; FACE at window x = 0 relies on a signed zero | The quirk table lists the missing tile offset for A20x only, so A22x adds none (C64 is not written there). FACE uses `RECIP_IEEE` of R(n).x so that -0 gives -inf; the document says the sign of x carries the facing but not that the hardware writes -0 at x = 0. Both are hardware tests. |
| Context switch: facts the document leaves open, taken from KGSL (msm-3.4 `adreno_a2xx.c`) | (1) The shadow-enable bit of `CP_LOAD_CONSTANT_CONTEXT` is in the second payload dword with the type and start (the ContextSwitch companion), not in the first (the Commands companion's table); for the register form it is ORed into the first range's CP register word. (2) `CP_REG_TO_MEM` is written as [register, address] with the count field 0, which the CP treats as one dword. The texture coordinates of the GMEM restore sit in fetch slot 11 sub-slot 1 (the document gives only the quad's slot 11 sub-slot 2); the copy programs are the unit's own and only their `SQ_PROGRAM_CNTL` values are the document's. Shadowing on the linux-firmware microcode, the GMEM copies and every switch workaround are hardware tests. |
| Context switch: state written since the last save is lost on hang recovery | Recovery resets the GPU and re-runs init; the context's buffers still hold its last saved state, which is restored on its next job (KGSL behaves the same). |
| Flat-shaded pixel-shader inputs are refused (the pipeline is not created) | The document and its companions do not say how `SQ_INTERPOLATOR_CNTL.PARAM_SHADE` (or any other field) selects flat interpolation per parameter; writing a guess would shade wrongly without a sign. |
| Instancing, integer vertex attributes, multisampling, more than one colour target, ClampToBorder, storage, queries, compute, copies and resolves are not offered by the 3D device (`DeviceInfo` says so; a recording that uses them fails with `Unsupported` or is refused at creation) | The A2xx has no instance number in the vertex shader and no integer ALU path (Isa companion), one render target, and the document gives no MSAA resolve, border colour table, query or copy form for the device to use; a program that needs them takes the CPU renderer. |
| `graphics_device()` is not offered in the AArch64 image, the only image this unit is built into | `src/Graphics/Graphics3D/IGraphicsDevice.hpp` uses `float` members, which the AArch64 kernel (`-mgeneral-regs-only`) cannot compile; the device source is empty there (`ADRENO_A2XX_GRAPHICS_DEVICE`), as VivGc's is. Integration request R1. |
| The unit is built for the AArch64 image only, and no A2xx SoC is AArch64 | `AdrenoCommandStream`, which this unit needs, is `arch: aarch64`; the SoCs with an A2xx (i.MX51/53, MSM7x27, MSM7x30, MSM8x60, MSM8960, QSD8x50) are 32-bit ARMv7, for which this OS has no kernel image. |

## Integration requests

### R1: an `IGraphicsDevice` interface the AArch64 kernel can compile
- File: `src/Graphics/Graphics3D/IGraphicsDevice.hpp` (and the headers it includes); then the render-node wiring for the driver's device.
- Change: carry the interface's `float` members as IEEE bit patterns (`uint32_t`), or build the kernel's graphics interface with the
  floating-point registers enabled; then wrap the device `AdrenoA2xxDriver::graphics_device()` (`AdrenoA2xxRegistration.cpp`) returns in a `ScheduledDevice`, as for the other GPU units.
  Define `ADRENO_A2XX_GRAPHICS_DEVICE` for the AArch64 image (the guard in `AdrenoA2xxGraphicsDevice.cpp` and the registration) once the header compiles there.
- Why: the AArch64 kernel is built with `-mgeneral-regs-only`, so `AdrenoA2xxGraphicsDevice` (and VivGc's device, its R4) is empty there,
  the only image this unit is in.
- Without it: identification, firmware, MMU, init, interrupts, submission, recovery, power and the shader backend work in the kernel; the
  3D device is built and tested on the host only (`AdrenoA2xxGraphicsDeviceTest`, `AdrenoA2xxBinningTest`).

### R2: the machine's compatible string on the platform bus
- File: `src/Hardware/Driver/PlatformDevice.hpp` (`IPlatformBus`).
- Change: add `[[nodiscard]] virtual bool machine_compatible(uint32_t index, StringView* out) const = 0;` returning the root node's
  `compatible` entries (most specific first), implemented by the device-tree bus.
- Why: the unit picks `Soc` from it for the KGSL chip-ID corrections (MSM8x60, QSD8x50, MSM8625, MSM8960 v3) and the MSM8960 clock
  overrides (init step 14).
- Without it: `start()` passes `Soc::Unknown`, so those SoCs read their ID uncorrected when their node gives no chip ID; the corrections
  themselves are tested in `AdrenoA2xxChipTest` (`kgsl_chip_id`), the overrides in `AdrenoA2xxGpuTest`.

### R3: child nodes of a phandle target (the OPP table)
- File: `src/Hardware/Driver/PlatformDevice.hpp` (`IPlatformBus`).
- Change: a lookup that returns a non-device node by phandle and enumerates its child nodes and their properties, for example
  `[[nodiscard]] virtual bool child_property(uint32_t phandle, uint32_t child, StringView name, ConstByteView* out) const = 0;`.
- Why: `operating-points-v2` tables are not devices; the unit reads `opp-hz` of each child and runs at the highest rate.
- Without it: the core clock is set to 200 MHz (the document's default without a table); `AdrenoA2xxRegistrationTest` covers the clock path.

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx --clean
```

One test alone: `tests/run_host_tests.sh AdrenoA2xxMmuTest` (once the manifests are wired in). Threaded tests: `AdrenoA2xxMmuTest` (four
threads mapping and unmapping) and `AdrenoA2xxRegistrationTest` (the housekeeping thread and the deferred work on real threads). The review
after pass 6 also built `AdrenoA2xxMmuTest`, `AdrenoA2xxRegistrationTest` and `AdrenoA2xxGraphicsDeviceTest` with `-fsanitize=thread`
(in `build/hosttmp/`): all pass with no report. On real hardware look first at the registration's status text (chip, firmware, init
result) and at `interrupt_counts()` after the first job.

Wave 2 pass 1 tests: `AdrenoA2xxContextSwitchTest` (the layout per chip and shadow mode, the range tables against the companion, the GMEM
shadow sizes and the COLORX table, the copy programs decoded with their fetch slots and register counts, every command buffer word by word for
A200, A220 and A225 with and without shadow writes and GMEM, with every cross-reference into the restore buffers; every refusal and memory
failure at each allocation; the ring sequences with each flag and the A225 50-switch draw; on the GPU model with its context model, two
contexts per chip and mode that get back their registers, ALU, fetch, boolean and loop constants, SQ_GPR_MANAGEMENT, TP0_CHICKEN, VSC,
instruction store and GMEM after switches, a context-less job, runtime idle and suspend; the A20x/A220 and A225 workarounds on the ring;
preamble contexts, per-process spaces, `BadContext`, `BadSpace`, `NotReady` and memory failure in `create_context`; no leak). Two mutations
of the save and restore (no loop-constant copy, no shader restore) were checked to fail it. `AdrenoA2xxCompilerTest` `test_param_input` and
`AdrenoA2xxGraphicsDeviceTest` `test_param_input` (L4: gl_FragCoord on A20x and A22x, front and back, FACE at +-0, the param register after
13 inputs, `TooLarge`, z / w refused, the program bits and C64 on the device).

Pass 6 tests: `AdrenoA2xxBinningTest` (pipes and tile codes for many grids and the 8-pipe limit, stream sizes and constants and every
refusal, the mappings against the document's formula in double precision and the eighth each tile column lands in, the frame constant packets
and their refusals, C64, SQ_PROGRAM_CNTL and FACE_KILL, the binning pass, per-tile state, which draws bin, the bin draw with its workaround
and position, the rewrite of both forms and every refusal; the binning variant's CF layout, its eA / eM0 instructions, its exports on the
shader-core model for each pipe count 1-8 after `patch_binning_pipes`, the patch's refusals, the compile's refusals (pixel shader, rows past
63, no position) and memory failure at each allocation); `AdrenoA2xxGraphicsDeviceTest` `test_binning` (a 640x480 A200 pass binned: the
binning pass before the tiles, the constants, C64 per draw, every tile draw with bin data at its offset, each tile's code and pipe stream; a
one-tile frame, binning off, a binning IB too small (rewritten draws), streams too small for the second draw, a vertex shader without a
binning variant, A220, and 40 draws over several binned frames); `AdrenoA2xxTilingTest` (the tile's bin state between the draw setup and
the draw IB, refused on A22x and misaligned).

Pass 5 tests: `AdrenoA2xxGraphicsDeviceTest` (on the GPU model, whose CP runs the jobs and their IBs: device information, buffers seen through
the MMU, every image refusal, pixels through mip levels at their linear offsets, shader modules and their messages, every pipeline refusal
and the vertex formats taken; a cleared pass on A220 and A200 at 64x32 and 640x480 with the draw IB and the resolve IB called once per tile,
no restore, the viewport, the vertex stream, the push constants and SQ_PROGRAM_CNTL; the restore of a pass that does not clear; a pass that
does nothing; the base vertex and the index buffer of an indexed draw and their refusals; blend, cull, stencil, scissor and viewport states;
a texture's constant, an unbound unit, ClampToBorder and a target bound as a texture; a depth-only pass; 3000 draws in several frames; 64
tiles of 2048x2048; small `GdLimits` splitting jobs by texture-coordinate area and by main IB and frames by draw IB, and a draw too big for
any; every `GdFailure` of `submit()`; a CP that stops; memory failing at each allocation of `initialize()` and of resources; `present()`;
no leak).

Pass 4 tests: `AdrenoA2xxTilingTest` (surfaces and every refusal, frame state, tile begin, the restore texture coordinates against the host
FPU, mem2gmem and gmem2mem in exact order for A22x and A20x, draw setup, a whole tile with its IBs, every tile on every chip covering the
area, memory failure, sysmem), `AdrenoA2xxDrawTest` (each encoder by hand, the float doubling against the FPU, the 36-write state order,
resources, A22x and A20x draws, splitting with index address advance, refusals, memory failure), `AdrenoA2xxCompilerTest` (every
operation and ROUND against host arithmetic on the shader model, nested IF / ELSE, KILL and KILL_IF, every texture dimension with TXB / TXL and
cube faces, vertex fetches and patching one, linkage and exports of both stages, constant rows around the reserved rows, every limit and
refusal, the backend interface, 3000 mutated and truncated programs, memory failure at every allocation).

Pass 3 tests: `AdrenoA2xxIsaTest` (tables, every encoder by hand, every refusal, the builder, the program decoder with every truncated
prefix and every bit flip, memory failure at every allocation, patching), `AdrenoA2xxFormatsTest` (every table row, the texture constant
of each dimension dword by dword and every limit, the vertex constant, attribute fetches patched into a program), `AdrenoA2xxClearTest`
(the float helpers against the host FPU, the helper buffer, the internal programs decoded back and built with memory failing at every
allocation, the program state, the A22x and A20x clears register by register, the fast clear's passes and packets, refusals).

Host tests (each also alone with `tests/run_host_tests.sh <Name>` once the manifests are wired in): `AdrenoA2xxChipTest` (catalogue, IDs, parsers,
generated tables), `AdrenoA2xxFirmwareTest` (lookup, rules, every truncation and bit flips), `AdrenoA2xxMmuTest` (table, address space, four
threads), `AdrenoA2xxGpuTest` (init order per chip, failures, submission, interrupts, hang recovery, suspend/resume), `AdrenoA2xxRegistrationTest`
(matching, start/stop, clocks, polling, chip from registers, every refusal; real threads), `AdrenoA2xxLayoutTest` (hand-worked pitches, rows and
offsets, refusals, tiled addresses and their one-to-one map, GMEM bases, bin plans, tile order), `AdrenoA2xxPacketsTest` (every packet dword
by hand, refusals, splitting, the restore sequence for A20x and A22x, memory failure, counter queries), `AdrenoA2xxSnapshotTest` (sections,
order, the override restore, short windows, memory failure at every allocation), `AdrenoA2xxGpuPowerTest` (runtime idle, power-on and init
failures, poll hang check, the table switch on A22x, A20x and legacy microcode, release, refusals, create_space memory failure, the dump at
recovery).
