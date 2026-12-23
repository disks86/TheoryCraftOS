# Vivante GC series GPUs: state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/Vivante/GCSeries` (manifest `Driver.unit`, namespace `hardware::viv_gc`, prefix `VivGc`)
is written from [docs/Hardware/Vivante/GCSeries.md](../../Vivante/GCSeries.md) and its companions (`GCSeries.Registers.md`,
`GCSeries.Registers2D.md`, `GCSeries.Features.md`, `GCSeries.Formats.md`, `GCSeries.Isa.md`). It is a wave 1 unit although it is a
device family, because the Vivante VIP NPU unit (wave 2) is built on its command stream, MMU and events. **It has never run on hardware
or in an emulator** (QEMU has no Vivante model); everything is validated against host register and device models written from the
document. This file is in progress (latest: pass 2 of the second workflow, which did K17; the numbering restarted twice, so earlier passes counted differently). The checklist below is the plan; ticked items are implemented
and tested.

## Checklist

Derived from section 18 (Implementation checklist) and every other section of the document, in bring-up order. `[x]` = implemented to
the document's behaviour and covered by a host test; `[ ]` = remaining; `[gap]` = recorded under Open gaps with its cause.

### A. Tables (generated from the companions)
- [x] A1. Register/state header generated from `GCSeries.Registers.md` (every register, array, field, enum value and constant) by
  `generate_registers.py` -> `VivGcRegisters.hpp`.
- [x] A2. Feature header generated from `GCSeries.Features.md` (model names, the 14 feature words bit by bit: chipFeatures and minor 0..12, common constants, the
  9-entry kernel hardware database) -> `VivGcFeatures.hpp`.
- [x] A3. 2D state header generated from `GCSeries.Registers2D.md` -> `VivGc2dRegisters.hpp`.
- [x] A4. Format table generated from `GCSeries.Formats.md` -> `VivGcFormats.hpp`.
- [x] A5. ISA tables generated from `GCSeries.Isa.md` (enumerations, sub-fields, formats, opcode table) -> `VivGcIsaTables.hpp`.
- [x] A6. Mesa vendor database (identity, limits, flags) generated from `GCSeries.Features.md` -> part of `VivGcFeatures.hpp`.

### B. Identification and limits (sections 1, 7 "Limits", 16)
- [x] B1. Identification algorithm: GC500 by FAMILY, model/rev/customer/product/eco reads, GC600 r0x19 skip, the four identity fixes,
  model 0 -> no GPU.
- [x] B2. Kernel hardware database lookup (exact or ~0 match), ids restored.
- [x] B3. Feature fixups: GC700 FAST_CLEAR, GC500/GC300 PIPE_2D, old cores without minor words, MORE_MINOR_FEATURES.
- [x] B4. Specs decode and defaults (stream_count, register_max, thread_count, vertex cache, shader cores, pixel pipes, vertex output
  buffer, buffer size, instruction count, num constants, varyings) and the varyings - 1 list.
- [x] B5. Idle mask, HALTI level, MMU generation, security mode, PPU flop reset need, BLT engine, NN-core experimental flag.
- [x] B6. Derived 3D limits (VS outputs, varyings, texture/RT size, vertex elements, samplers, 512-instruction fix, uniform limits).
- [x] B7. Vendor database lookup (FormalRelease exact match, then rev & 0xFFF0) and NO_ASTC (needs A6).

### C. Power-up, reset, initialisation (sections 4, 6, 7, 15)
- [x] C1. Clock/reset order through `IResourceControl` (reg, bus, core, shader; reset with 1 us waits) and the reverse, rollback.
- [x] C2. Register access rules: GC300 rev < 0x2000 PM block at +0x100, posted PM writes read back, FE status double read.
- [x] C3. Soft reset loop (steps 1-11, 1 s limit, secure variant via MMUv2_AHB_CONTROL, MMUv2 enable check).
- [x] C4. Clock setting: FSCALE (internal divider, `VivGcHardware::set_internal_clock`) and SoC clocks (`VivGcPower::set_scaled_rates`),
  fe_waitcycles. Choosing between them per DYNAMIC_FREQUENCY_SCALING is part of H2.
- [x] C5. Hardware initialisation (GC320 MC_DEBUG_MEMORY, module clock gating rules, AXI config, GC2000 bus config, secure NONSEC_ACCESS,
  pulse eater, HI_INTR_ENBL).
- [x] C6. Linear window: memory_base choice and the MC1.0 FAST_CLEAR rule.

### D. Command stream (section 10)
- [x] D1. Encoders for every FE command (LOAD_STATE incl. FIXP, END, NOP, DRAW_2D, DRAW_PRIMITIVES, DRAW_INDEXED_PRIMITIVES, WAIT, LINK,
  STALL, CALL, RETURN, DRAW_INSTANCED, CHIP_SELECT, WAIT_FENCE, DRAW_INDIRECT, COMPUTE_INDIRECT, SNAP_PAGES, MCFE opcode 0x16), SEM+STALL,
  bounds-checked writer.
- [x] D2. MMUv1 user-stream validator (allowed opcodes, address-carrying states need relocations, overrun), truncation and bit-flip tests.
- [x] D3. Command-buffer area: 512 KiB below 4 GiB, 4 KiB granules, power-of-two runs aligned to their size, wait for space (10 s, with
  the owner's pump), ALIGN(size, 8) + 8 copy size (`VivGcCommandArea`).

### E. MMU (section 9)
- [x] E1. Bad page (0xDEAD55AA) (`VivGcBadPage`).
- [x] E2. MMUv1 page table (512 Ki entries, empty = bad page), restore writes, linear-window bypass rule, TLB flush in stream.
- [x] E3. MMUv2 MTLB/STLB on PageTableBuilder (4K mode entries, EXCEPTION empty entries, writeable bit, 40-bit physical bits).
- [x] E4. MMUv2 non-secure bootstrap restore (stream per pipe, FE start, idle wait 100 ms, MMUv2_CONTROL).
- [x] E5. MMUv2 secure restore with PTA (PTA entries, safe addresses, PTA_CONFIG bootstrap, SEC_CONTROL).
- [x] E6. MMUv2 flush and context switch in the stream (PTA load, CONFIGURATION | FLUSH, SEM+STALL); per-context address space with
  softpin range from 4 MiB and the kernel's area below 4 MiB.

### F. Ring and submission (section 10)
- [x] F1. Ring setup: optional PPU flop reset, WAIT/LINK, FE start (secure variant).
- [x] F2. PPU flop reset program (GC8000 r6205): buffers and the stream of section 7.
- [x] F3. Submission: prologue (MMU flush, pipe switch), return block (2D/3D/BLT), WAIT patching order with barriers.
- [x] F4. Sync points and FE restart at FE_DMA_ADDRESS + 2.
- [x] F5. Stopping the ring (final flush block or END) and idle wait.
- [x] F6. Galcore variants as options: 64K_L2_CACHE idle loop, extra event states, SNAP_PAGES, BLT-sourced events (with the
  MULTI_CLUSTER mask). CHIP_SELECT is encoded (D1) but not emitted: see Open gaps (one ring per core, no shared command buffer).

### G. Interrupts, events, fences, recovery (sections 14, 15)
- [x] G1. Interrupt word: read-clears HI_INTR_ACKNOWLEDGE (and HI_BLT_INTR with the async BLT FE), event bits, MMU exception decode
  (normal and secure), AXI error (`read_interrupt`, `decode_mmu_fault`, `decode_axi_error`). The routine around it (attach, deferred
  work) belongs to G2/L1.
- [x] G2. 30 events, fences per core (`FenceTimeline`), out-of-order completion, deferred work and polling.
- [x] G3. At most 4 jobs in flight; 500 ms hang check with progress detection (fence, FE_DMA_ADDRESS, current primitive).
- [x] G4. Recovery: register dump list, reset, retire events as failed, re-init, resubmit.
- [x] G5. Devcoredump-format dump writer (ETNA objects).

### H. Power management (section 15)
- [x] H1. Runtime suspend (busy check, stop FE, idle wait, gate clocks) and resume (clocks, divider, init, MMU restore on next job).
- [x] H2. Thermal throttle (freq_scale 0..6): FSCALE or SoC clocks, WAIT scaling.
- [x] H3. Performance counters: domains and signals, per-pipe sums, sync-point sampling with clock gating off and on.

### I. Optional front ends (section 10, vendor)
- [x] I1. 64-bit fence out (3D, BLT) and WAIT_FENCE: encoders, `VivGcFence64`, the ring's commit stamp option
  (`VivGcRingOptions::commit_stamp_address`, GL or BLT form) and a submission's fence wait in the prologue (`VivGcSubmission::fence_wait`),
  both refused without FENCE_64BIT; the FE model writes and waits on the fences.
- [x] I2. Asynchronous BLT FE (`VivGcAsyncBltFe`): FE_DESC_AVAIL, interrupt enable 0x0D8, descriptor queueing with the barrier, the wait for
  a free descriptor, BLT-sourced events and fences, the refresh after HI_BLT_INTR. `VivGcGpu` sets it up after every hardware
  initialisation on ASYNC_BLT cores and reads HI_BLT_INTR in its interrupt routine; no submission goes through it (Open gaps).
- [x] I3. Multi-channel FE (`VivGcMcfe`): rings per channel (standard and priority), programming before and after the MMU, read/write
  pointers, the full-ring wait, the idle rule, opcode 0x16 streams. `VivGcGpu` refuses MCFE cores (`StartStatus::NoWaitLinkFe`, Open gaps).
- [x] I4a. GC355 FE20 host side (`VivGcFe20Writer`, `VivGcVgCore`): every FE20 command, VG21 and older event values, the VG reset sequence,
  the FE20 start (0x500/0x504), the MMUv1 table registers and GL_FLUSH_MMU 0x1F.
- [x] I4b. Driving a GC355 core from `VivGcGpu`: identification accepts PIPE_VG with FE20; start with the VG reset sequence and no kernel
  ring; the MMUv1 table registers and linear window restored with the first job and after every power-up or recovery; END-mode
  submissions (one block per job: GL_FLUSH_MMU 0x1F, the user's stream, the pixel-engine event in the VG21 or FROM_PE form, END raising
  `kVgStopEvent` = 29), one job on FE20 at a time with the next started from the stop interrupt (0x500/0x504), the user-stream check
  (`check_fe20_stream`), the hang check, the VG reset in recovery with the dump and the resubmission, runtime and system PM (FE idle
  required), throttling, stop() with FE20 busy; ETNA_PIPE_VG (exec state 2) through `VivGcDevice` (VivGcVgTest, VivGcUapiTest).

### J. Kernel interface (section 17)
- [x] J1. GET_PARAM values, GEM flags, submit validation rules (sizes, flags, exec_state, softpin, relocations, PMRs), WAIT and CPU_PREP
  semantics as an in-kernel interface (`VivGcDevice`), GEM_USERPTR over pinned pages (scattered page lists mapped through the MMU),
  PM_QUERY_DOM / PM_QUERY_SIG. FENCE_FD_IN / FENCE_FD_OUT are refused (Open gaps); the render node is integration request R2.

### K. 3D, 2D and compute programming (sections 11, 13)
- [x] K1. Context initialisation stream per HALTI level.
- [x] K2. State-change flush rules.
- [x] K3. Vertex fetch (legacy, NFE, HALTI5 attributes), indices, vertex reuse, draw command choice, vertex/instance id.
- [x] K4. Shader loading per core class (HALTI5 icache, icache, unified states, split memories), steering, uniforms.
- [x] K5. Linking, inputs/outputs, varyings, HALTI5 output buffering formulas, pre-HALTI5 load balancing.
- [x] K6. Viewport, scissor, rasterizer states.
- [x] K7. PE and render targets (formats, per-pipe addresses, extra RTs, depth, logic op), MSAA tables.
- [x] K8. Tile status: sizing, clear patterns, mode and compression choice, TS states.
- [x] K9. RS engine (`VivGcResolve`): copy/tile/untile/downsample with the source's TS, clear (S8, 16, 32, 64BPP_CLEAR), fast clear (TS
  fill), in-place resolve; single-address, RS_NEW_BASEADDR and per-pipe paths, dual-pipe window split, split layouts, SINGLE_BUFFER bracket.
- [x] K10. BLT engine (`VivGcResolve`): prepare flush, clear (with TS: fast clear) and its finishing stall/flush, copy with the format
  conversion rules, in-place resolve, GEN_MIPMAPS (13 levels).
- [x] K11. Image layouts (`VivGcLayout`): padding per tiling and core, linear/tiled/super-tiled/split texel addresses, the mip chain
  (64-byte aligned levels, layers, 3D depth, emulated 128-bit planes, MSAA scale, 4 GiB limit), the tiling choice, HALIGN codes, modifiers
  (encode, decode, selection order with TS and compression bits).
- [x] K12. Samplers (`VivGcSampler`): TE (12 slots), NTE (32 slots, HALTI1-4) and HALTI5 descriptors (256-byte layout, descriptor slot
  states, invalidation), sampler bases, the 5.5 and 8.8 log2 and fixed-point conversions without the FPU.
- [gap] K13. General compute dispatch (CL_* states for any grid). The one dispatch any source shows, the PPU flop reset, is implemented
  (F2, `VivGcFlopReset`); a general one is an open gap: no source gives the encoding of the dispatch values (see Open gaps).
- [x] K14a. Shader ISA encoder and decoder (`VivGcIsa`): every form of the opcode table driven by the generated format tables (OPC,
  OPCODE_BIT6, extended sub-opcodes, fixed patterns, every field with its width, fields a format lacks refused), operand helpers
  (destination, sources, the four immediate kinds), strict decoding (first matching form, no stray bits).
- [x] K14b. TGSI backend (`VivGcShaderBackend`, `IShaderBackend`) over K14a: instruction selection for every TGSI operation of the
  shared parser (float ALU, comparisons, transcendentals, IF/ELSE/UIF, KILL/KILL_IF, TEX/TXB/TXL, the HALTI2 integer set), lowerings for
  cores without SIGN/FLOOR/CEIL, SQRT/SIN/COS or integer modifiers, the fast transcendentals, 20-bit immediates (HALTI2+) or literal
  uniform rows, the one-uniform limit, linear-scan register allocation within `register_max` with the inputs where the hardware puts
  them, the z fix, the instruction / uniform / attribute / output / varying / sampler limits of the identity, linkage metadata and
  `link_shader_interfaces` into `VivGcShader`'s link interfaces; `shader_backend()` on the instance.
- [x] K15. YUV tiler (`VivGcResolve`): NV12 to YUYV through the RS or the BLT, with the prepare step.
- [x] K16. 2D engine (`VivGc2d`): capabilities from the feature words, the DE_FORMAT table, the clear of section 13 (state by state,
  runs of 256 rectangles, the zero writes after each DRAW_2D, the PE2D flush), pattern fills (solid, 8x8 monochrome, memory),
  BIT_BLT / BIT_BLT_REVERSED (overlap rule) / STRETCH_BLT (15.16 factors) with ROP and pattern, alpha blending (PE 1.0 and 2.0 fields),
  colour keys, rotation and mirroring, YUV (packed, YV12, NV12, NV16) and monochrome sources, dithering, the INDEX8 palette, filter-kernel
  packing; every rectangle and plane checked against its surface.
- [gap] K16b. Filter blits (HOR/VER/ONE_PASS_FILTER_BLT), multi-source blits and the LINE command: see Open gaps (the sequences are in no
  source).
- [x] K17. `graphics::IGraphicsDevice` over the above (`VivGcGraphicsDevice`): buffers and images in the core's address space (CPU
  views of tiled and split images through the layout's texel addresses), shader modules through `VivGcShaderBackend`, pipelines linked
  with `link_shader_interfaces` (code in states or in memory as `choose_shader_placement` says), command buffers recorded by
  `graphics::CommandRecorder` and run as 3D jobs on the kernel ring (clears through the RS or the BLT, per-draw state deltas, samplers or
  HALTI5 descriptors, passes cut into several jobs, the MMUv1 stream check), `DeviceInfo` (triangles, lines, points, blend state; one
  colour target, one vertex buffer, eight texture units, 128 bytes of push constants), `present()` to a display set by the integrator
  (R6), and `graphics_device()` from `VivGcRegistration.cpp`. Built for RISC-V and the host; on AArch64 the file is empty until R4. What
  it does not offer is refused with `GdFailure::Unsupported` and listed in Open gaps.

### L. Registration and upper interfaces
- [x] L1. `VivGcRegistration.cpp`: `vivante,gc` devicetree match, factory, instance (start/stop/suspend/resume, status texts).
- [x] L2. `IGpuProbe` offered (identification); `shader_backend()` (K14b) and `graphics_device()` (K17, not on AArch64: R4) on cores
  with a 3D pipe.
- [x] L3. Board harness test through `DriverHost` (device model of HI/PM/MC/MMU/FE executing the ring).

### Not applicable
- Section 8 Firmware: none (no microcode). Section 12 Display: none (no display controller).

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| 5 registers (companion `GCSeries.Registers.md`) | `VivGcRegisters.hpp` (generated by `generate_registers.py`) | VivGcIdentifyTest (uses it) | complete |
| feature words, models, kernel database, Mesa feature set and vendor database (companion `GCSeries.Features.md`) | `VivGcFeatures.hpp` (generated by `generate_registers.py`) | VivGcIdentifyTest, VivGcTablesTest | complete |
| 2D states (companion `GCSeries.Registers2D.md`) | `VivGc2dRegisters.hpp` (generated) | VivGcTablesTest | complete (tables; the engine is `VivGc2d`, K16) |
| formats (companion `GCSeries.Formats.md`) | `VivGcFormats.hpp` (generated) | VivGcTablesTest | complete (tables only) |
| ISA tables (companion `GCSeries.Isa.md`) | `VivGcIsaTables.hpp` (generated) | VivGcTablesTest | complete (tables; the encoder and decoder are `VivGcIsa`, K14a) |
| 1 identification, 7 limits, 16 identity quirks, vendor database lookup and the 3D view | `VivGcIdentify.hpp/.cpp` | VivGcIdentifyTest, VivGcTablesTest | complete against the register model |
| 4 clocks and reset, 6 access patterns, 7 power-up, reset, clock, initialisation, linear window | `VivGcPower.hpp/.cpp`, `VivGcHardware.hpp/.cpp` | VivGcHardwareTest | complete against the register model |
| 10 command encodings, MMUv1 validation | `VivGcCommands.hpp/.cpp` | VivGcCommandsTest | complete |
| 9 command-buffer area | `VivGcCommandArea.hpp/.cpp` | VivGcCommandAreaTest | complete |
| 9 bad page, MMUv1 table and linear window, MMUv2 MTLB/STLB, contexts (kernel range, softpin), PTA, restores, flush blocks | `VivGcMmu.hpp/.cpp` | VivGcMmuTest | complete against the register model and the FE model (bootstrap streams executed); mixing softpin and kernel-chosen addresses in one context is refused (Open gaps) |
| 7 PPU flop reset, 10 ring, WAIT/LINK, submission, sync points, stop, galcore options | `VivGcRing.hpp/.cpp` | VivGcRingTest | complete against the FE model |
| 14 interrupt word, MMU fault and AXI error decode | `VivGcInterrupt.hpp/.cpp` | VivGcInterruptTest | complete against the register model |
| 14 devcoredump format and register list | `VivGcDump.hpp/.cpp` | VivGcGpuTest (parses the dump back) | complete |
| 13 GC355 VG cores driven through FE20 (END-mode jobs, stop interrupt, VG reset, stream check) | `VivGcGpu.hpp/.cpp`, `check_fe20_stream` in `VivGcFrontEnds` | VivGcVgTest (the board's FE20 model runs the jobs; stream check with truncations and every single-bit flip), VivGcGpuThreadTest (VG runs with four submitting threads, with and without the interrupt line; also clean under TSan), VivGcUapiTest (exec state VG) | complete against the FE20 model; never run on a GC355 |
| 14, 15 the device: start/stop, submission, 30 events, 4 jobs in flight, fences, hang check, recovery, MMU fault recovery, runtime and system PM, thermal throttle | `VivGcGpu.hpp/.cpp` | VivGcGpuTest (pumped), VivGcGpuThreadTest (threads; also clean under TSan) | complete against the board model |
| 10 fence out and WAIT_FENCE, asynchronous BLT FE, multi-channel FE; 13 GC355 FE20 encoding, VG reset, start and MMU | `VivGcFrontEnds.hpp/.cpp`, ring options in `VivGcRing` | VivGcFrontEndsTest (FE model executes the fences, the BLT buffers and the MCFE buffers; register model for every register sequence; every refusal) | complete as components; the core uses only the interrupt part of the async BLT FE (Open gaps) |
| 11 image layouts and modifiers | `VivGcLayout.hpp/.cpp` | VivGcLayoutTest (the document's tile numbering and 0x1C00 example, bijection over tiles and super-tiles, every single-bit flip of each modifier; layout caps from the 3D view on cores in the vendor database, as the PE uses) | complete |
| integer single-precision arithmetic for state values (the kernels have no FPU code: AArch64 `-mgeneral-regs-only`, RV64 without F) | `VivGcFloat.hpp` | VivGc3dTest (edge cases, 200000 random operations against the host FPU, round to nearest even) | complete for add, sub, mul, power-of-two scale, integer conversion, 16.16 fixed point, compare |
| 11 context initialisation per HALTI level, state-change flushes and stalls, flush for resolve, RA/BLT stall, vertex streams (legacy, multi-stream, NFE with divisors), vertex elements (legacy runs, HALTI5 generic attributes), index buffers, vertex reuse, draw command choice (instanced, indexed, plain), vertex/instance id, viewport, scissor and clipping, rasterizer (cull, fill, line width, point size, depth bias), caps from the identity | `VivGc3d.hpp/.cpp` | VivGc3dTest (streams executed by the FE model: exact states, stall/semaphore pairing, every refusal) | complete |
| 11 shader placement per core class (separate, unified states, icache states, icache memory, HALTI5), code loading with steering, uniforms (pre-HALTI1, HALTI1-4, HALTI5), prefetch, HALTI5 USC budget and output buffering, pre-HALTI5 load balancing, linking (VS inputs/outputs, varyings, PS inputs/outputs, MSAA input, saturate, RT count) | `VivGcShader.hpp/.cpp` | VivGcShaderTest (every placement row, chunked loads of 1200 words, the formulas worked by hand, both link layouts, refusals) | complete (the shader compiler that produces the code is K14b) |
| 11 pixel engine: colour target 0, per-pipe and single addresses, render targets 1-7 (4- and 8-target states), the no-colour form, RGBA16 integer substitution, depth, stencil, alpha test, blending (legacy and HALTI5 per target), PE_LOGIC_OP fields, dither, MSAA tables | `VivGcPixel.hpp/.cpp` | VivGcPixelTest (exact states through the FE model, every refusal) | complete |
| 11 tile status: entry size and granule, size, clear pattern, which images get TS, mode and compression choice, TS_MEM_CONFIG / TS_COLOR / TS_DEPTH / TS_RT states, AUTO_DISABLE counts, PE_MEM_CONFIG | `VivGcTileStatus.hpp/.cpp` | VivGcTileStatusTest (sizes worked by hand, every core class, every refusal) | complete (the fast clear itself is K9/K10) |
| 11 resolve engine (copy, tile, untile, downsample, clear, TS fill, in-place; per-pipe addresses and window split, split layouts, SINGLE_BUFFER), BLT engine (clear and fast clear, finish flushes, copy with format conversion, in-place, GEN_MIPMAPS), 13 YUV tiler (RS and BLT forms) | `VivGcResolve.hpp/.cpp` | VivGcResolveTest (streams executed by the FE model, then by the copy-engine model `tests/FakeVivGcCopyEngines.hpp`, which tiles, untiles, clears and fills a memory array; texel positions checked with the document's layout formulas; every refusal; a full writer; 4000 random RS requests never pass a bad window) | complete against the copy-engine model |
| 11 textures: sampler state and texture views, TE and NTE slot states (LOD range, bias, anisotropy, wraps and filters, NPOT clamp, depth compare, targets including 1D and arrays, sRGB, integer filtering, ASTC, linear addressing, sampler TS), HALTI5 256-byte descriptors (sizes with MSAA, levels, border colours) and their slot states, VS/PS sampler bases | `VivGcSampler.hpp/.cpp` | VivGcSamplerTest (log2 and fixed-point against the host FPU over 70000 values; fields worked by hand; slot and descriptor states through the FE model; every refusal; 20000 random views and core features) | complete against the register model |
| 13 2D engine: caps, DE_FORMAT table, clear, pattern fills, bit / reversed / stretch blits, ROP, blending, colour keys, rotation, mirroring, YUV and monochrome sources, dithering, palette, filter-kernel packing | `VivGc2d.hpp/.cpp` | VivGc2dTest (the clear state by state against section 13; pixels through the 2D model `tests/FakeVivGc2d.hpp` for clears, byte masks, clips, fills, copies, overlapping copies in four directions, stretches, ROP3, colour keys; state words of the rest; every refusal; the MMUv1 validator over a stream; a full writer; 400 random blits that must not touch memory outside the destination) | complete for what the sources describe (K16b is an open gap) |
| 11 shader instruction set: encoder and decoder over the generated tables, operands, immediates | `VivGcIsa.hpp/.cpp` | VivGcIsaTest (instructions worked by hand from the bit positions, the flop-reset shader, every form with random fields encoded and decoded back, every single-bit flip of every encoding, truncated and oversized views, every refusal, the immediate kinds) | complete (the compiler over it is K14b) |
| 2D engine model (section 13) | `tests/FakeVivGc2d.hpp` | VivGc2dTest | written from the document's state map and the clear's image check; assumptions listed at its top |
| FE device model (section 10) | `tests/FakeVivGcFe.hpp` | VivGcMmuTest, VivGcRingTest, VivGcGpuTest | written from the document's command table; assumptions listed at its top. Reads memory with acquire loads like a device |
| 15 performance counters: domains, signals, PM_QUERY lists, per-pipe sums, cycle counters of GC880/GC2000/GC2100, request checks, PRE/POST sampling at the sync points with module clock gating off and on | `VivGcPerf.hpp/.cpp` (used by `VivGcGpu` at the ring's sync points) | VivGcPerfTest (exact register writes; every single-bit flip of a valid request), VivGcUapiTest (requests through a submission) | complete against the register model |
| 17 kernel-to-user interface: GET_PARAM, GEM_NEW/INFO/close, GEM_USERPTR, CPU_PREP/FINI, GEM_SUBMIT with every check, relocations, softpin, PMRs, implicit synchronisation between cores, WAIT_FENCE, GEM_WAIT, PM_QUERY_DOM/SIG, the errno values | `VivGcUapi.hpp/.cpp` (`VivGcDevice`, one per open file of a future render node), scattered page lists in `VivGcMmu` (`map_list`, `map_list_at`) | VivGcUapiTest (pumped; allocation failure at every index), VivGcUapiThreadTest (threads, two cores; also clean under TSan), VivGcMmuTest (page lists) | complete as an in-kernel interface; FENCE_FD_IN/OUT refused (Open gaps); no render node yet (R2) |
| 11 shader compiler: TGSI to the GC ISA (selection, lowerings, immediates and literal rows, one-uniform limit, register allocation, limits of the identity, linkage metadata, the link interfaces of `VivGcShader`) | `VivGcShaderBackend.hpp/.cpp` | VivGcShaderBackendTest (programs for five core classes run on the shader-thread model `tests/FakeVivGcShaderCore.hpp` and compared with the host's arithmetic: 54 float programs, 36 integer programs, control flow, fragment inputs and kills, textures and sampler numbering, vertex/instance id, z fix, register pressure, literal packing, the one-uniform limit, a vertex/fragment pair linked into `emit_shader_link` and run; every instruction decoded strictly; every refusal; allocation failure at every index; every truncation and 13 character changes at every position; six threads compiling at once, also clean under TSan) | complete against the shader model; the ISA facts the document leaves open are in Open gaps |
| shader-thread model (section 11 instruction set) | `tests/FakeVivGcShaderCore.hpp` | VivGcShaderBackendTest | written from the document's bit positions (it does not use `VivGcIsa`); assumptions listed at its top |
| 11 the 3D device: `graphics::IGraphicsDevice` over the state programming (buffers, tiled images and their CPU views, shader modules, pipelines, command buffers into ring jobs, clears, draws, samplers and descriptors, job splitting, MMUv1 stream check, DeviceInfo, present) | `VivGcGraphicsDevice.hpp/.cpp` (empty on AArch64: R4) | VivGcGraphicsDeviceTest (GC2000 MMUv1 RS/TE, GC3000 r5514 MMUv2 with an instruction cache, GC7000 r6214 HALTI5 BLT/descriptors; every job executed by the FE model with no violation; render target, depth, vertex and index stream, shader code, uniforms with the push constants, sampler LOD addresses or descriptor contents, clear values and engines checked against the resources' GPU addresses; code in memory for a 600-instruction shader; a 2000-draw pass cut into several jobs; the CPU's view of tiled images at the layout's texel address; every refusal: images, modules, pipelines, draws outside a pass or past their buffers, unbound textures, a target sampled in its own pass, instancing, unsupported commands, mismatched pass sizes, a hung job) | complete against the board model (the pixels a draw produces are not modelled: the FE model runs the states, not the rasteriser) |
| registration: `vivante,gc` devicetree nodes, one instance per core, pipe numbers 0..3 in bind order, watchdog thread (hang check, autosuspend), start/stop/suspend/resume with status texts, `IGpuProbe`, `shader_backend()` and `graphics_device()` (cores with a 3D pipe) | `VivGcRegistration.cpp` | VivGcRegistrationTest (KernelStubs: no thread) and VivGcRegistrationThreadTest (HostThreads; also clean under TSan), through `DriverHost` on a platform bus with the board model; start() failing at every step; a program compiled through the instance's backend; a buffer made through the instance's 3D device | complete against the board model |
| board model (HI, PM, MC, MMU enables, FE stepping on every driver wait, FE20 of VG cores, interrupt line, SoC clocks) | `tests/FakeVivGcBoard.hpp` | VivGcGpuTest, VivGcGpuThreadTest, VivGcVgTest, VivGcUapiTest | assumptions listed at its top |

## Never run on hardware

Nothing here has been tried on an i.MX6/i.MX8 or any other board with a GC core, and QEMU has no Vivante model. The unit is built for
the AArch64 and RISC-V kernels (devicetree `vivante,gc`).

## Open gaps

| Gap | Cause |
|---|---|
| The 3D device's depth range: the viewport goes to the core in gallium's half-z form (scale_z = max - min, translate_z = min) | Section 11 does not say whether the PE takes z in -1..1 or 0..1 on cores without the vertex shader's z fix; the device relies on the conversion Mesa's etnaviv relies on (the core's own on most cores, the backend's z fix on vs_needs_z_div cores). Needs a hardware test |
| The 3D device's front face: Vulkan counter-clockwise (judged with y down) is given as gallium front_ccw = false | No source states how PA_CONFIG's cull mode reads the winding relative to the viewport's y flip; this is the reading of the sign of the device's y scale (negative). Needs a hardware test |
| The 3D device clears a D32Float target (stored as S8_UINT_Z24_UNORM) with depth in bits 31:8 and stencil 0 in bits 7:0 | The format table names the depth format but no source in the document shows the RS / BLT clear value layout for it; this is the layout of the Z24S8 format the PE writes. Needs a hardware test |
| The 3D device offers only kFeatureLines and kFeatureBlendState: one colour target, one vertex buffer (no per-instance attributes), no instancing, stencil, multisampling, mip levels, arrays, cube maps, storage images, sampled depth, queries, compute, copies or resolves through the interface; a target that is also sampled on a two-pipe core without SINGLE_BUFFER is refused | Each is refused (`GdFailure::Unsupported`, or a null object) rather than half-done. The state code for most of them exists (K1-K16); the interface side (more targets, MSAA resolves through the RS/BLT, TS fast clears, mipmaps through GEN_MIPMAPS, instanced draws) is the next work on this device. A split render target cannot be sampled (the sampler does not read split layouts) and needs an RS/BLT copy into a texture, which is not written yet |
| The 3D device's draws are checked as states only | The board model executes the job's command stream and checks it, but no model rasterises: the pixels a draw would produce are never compared. The state values are checked against the resources' addresses and the push constants |
| Facts of the shader instruction set that the document leaves open, taken from Mesa's etnaviv compiler (`etnaviv_compiler_nir_emit.c`, `etnaviv_compiler_nir.c`, `etnaviv_asm.c`): SELECT.cond gives src1 when (src0 cond src1) holds, else src2 (so MIN is SELECT.GT a, b, a and MAX SELECT.LT); CMP.cond gives src2 when the condition holds, else 0 (masks with src2 = -1); SET.cond gives 1.0 or 0.0; the scalar instructions (RCP, RSQ, EXP, LOG, SQRT, SIN, COS, IMULLO0, IMULHI0) read one component and are given a broadcast swizzle; EXP and LOG are base 2; SIN/COS take the angle in units of pi/2 on SQRT_TRIG cores, and in units of pi with RMODE 1 and a result split over .x and .y (multiplied) with the fast transcendentals, LOG the same split; TEXLDB/TEXLDL take the bias / LOD in the coordinate's .w; the fragment position arrives in t0 and varying n in t(n + 1); the front-facing flag is internal register i0, non-zero for front faces (turned into TGSI's +1 / -1 with SELECT.NZ at every use); BRANCH.NOT with type u32 is taken on zero, BRANCH_BINARY.EQ against 0.0 for TGSI IF; TEXKILL.LZ kills on a negative component; F2I's type is the result's and I2F's the source's, F2I truncates; LSHIFT/RSHIFT take the value in src0 and the count in src2, RSHIFT s32 is arithmetic; integer instructions only on HALTI2 and later; uniforms are UNIFORM_0 with the row in the 9-bit register field; vertex samplers start at 8 (TE) or 16 (NTE) unless the samplers are unified or the core is HALTI5; the HALTI5 vertex / instance id are .x / .y of the register after the attributes | Read from the reference to fill holes in the document; never checked on a core. The shader model of the test makes the same assumptions (listed at its top), so the test checks the compiler against them, not against a core |
| The vertex shader of the cores that need the z fix (`vs_needs_z_div`: model below 0x1000 except GC880) ends with z = (z + w) / 2 | Section 16 says the shader "divides z by w" on those cores; this form (the GL [-w, w] depth range mapped onto [0, w]) is the open driver's, which the wording does not pin down |
| SIN/COS on cores without SQRT_TRIG are a parabola with one refinement step (error below 0.0025 over a period, checked against the host's sinf/cosf); FLOOR, CEIL, SIGN, TRUNC and ROUND without SIGN_FLOOR_CEIL come from FRC and SELECT; SQRT without SQRT_TRIG is RCP(RSQ(x)); DIV is RCP then MUL per component; integer negation and absolute value of a register are NOT + 1 and IABS into a scratch register | Lowerings of this unit (no hardware fact needed); the precision of the hardware's own RCP/RSQ/EXP/LOG/FRC is not documented, so these inherit it |
| Shift counts are masked with 31 before LSHIFT/RSHIFT | The document does not say what the shifter does with a count above 31; TGSI defines the count modulo 32 |
| A fragment shader that writes depth (`ShaderOptions::write_depth` or a POSITION output), other fragment outputs than COLOR, the vertex or instance id before HALTI5, integer instructions before HALTI2, and compute or the other stages are refused (`Unsupported` / `BadArgument`) | No source gives the state that takes a shader's depth or the id delivery before HALTI5; the cores before HALTI2 have no integer ALU; general compute is K13 |
| The texture target declared with SVIEW does not change the texture instruction | The sampler state gives the dimensionality (section 11 "Textures"); the open driver's TEXLD likewise carries none. A 1D or cube coordinate is passed as written |
| Register allocation is one linear scan over the program in order, an interval from the first to the last appearance of a value; a register freed at an instruction is reused only from the next one | IF/ELSE without loops makes the interval exact enough; the conservative reuse can cost a register in a program that is at the `register_max` limit |
| Without an instruction cache (and before HALTI5) a program longer than `instruction_count` is refused; with one, only `ShaderOptions::max_code_bytes` limits it | Section 11 "Shader placement": the instruction memory holds `instruction_count` instructions for both stages; which split the link chooses is `VivGcShader`'s, which refuses a pair that does not fit |
| Facts of the RS and BLT that section 11 leaves open, taken from Mesa's etnaviv driver (`etnaviv_rs.c`, `etnaviv_blt.c`): the order of the states; on dual-pipe cores every pipe's address is the image base except pipe 1 of a split layout, and the pipe's part of the window comes from RS_PIPE_OFFSET; dual-pipe mode needs more than one pipe and no SINGLE_BUFFER; RS_SINGLE_BUFFER is written only on SINGLE_BUFFER cores or with DOWNSAMPLE_ONE_SAMPLE; a 32-bit or smaller RS clear takes FILL_VALUE(0); the BLT stride is the pixel-row stride (no x 4); an uncompressed BLT image carries COMPRESSION_FORMAT 0xF (NONE); the 2-bit SWIZ fields of the BLT image config words take the low bits of the swizzle | Read from the reference to fill holes in the document; never checked on a core |
| The BLT copy and mipmap paths set 64BPP_FORMAT in the image config words of 8-byte images | Section 11 lists 64BPP_FORMAT (8-byte texels) among the config fields of both images; Mesa sets it on the destination only for clears and on the source only for copies. This unit follows the document; to check on a BLT core |
| A copy into a TS-enabled destination is refused, and the generated mip levels have no valid TS | Section 11: no source shows whether the BLT keeps a destination TS coherent (an open gap of the document) |
| The RS clear of a level whose padded width is not a multiple of 16 is refused | The linear fallback of section 11 still needs a window width that is a multiple of 16; Mesa aborts there too. Such levels exist only for sampler-only tiled images on cores without TEXTURE_HALIGN, which are not rendered to |
| The YUV tiler is offered for NV12 only (source format code 1) and writes the V plane states as given | Section 13: the only format the open driver uses; the other codes are undocumented |
| Facts of the samplers that section 11 leaves open, taken from Mesa's etnaviv driver (`etnaviv_texture_state.c`, `etnaviv_texture_desc.c`): ROUND_UV when neither filter is NEAREST; the LOD range shifted to the view's first level and clamped to its last, with MAX at least 1 (5.5) or 4 (8.8) when min and mag differ; a depth compare forcing NEAREST before HALTI2; NPOT textures forced to CLAMP_TO_EDGE without mipmaps on cores without NON_POWER_OF_TWO; legacy 1D sampled as 2D repeating in T; 1D arrays with the layers in SIZE.HEIGHT and 2D arrays as TYPE 3D; ASTC0's unknown fields 0xC; descriptor CONFIG2 0x30000, SAMP_CTRL0.UNK21, SAMP_CTRL1.UNK1, INVALIDATE.UNK29; the depth border colour as packed 0x01000000 with the quantised depth in red; a LINEAR mip filter on depth/stencil views becoming NEAREST; VS_SAMPLER_BASE 0x20 on split cores | Read from the reference to fill holes in the document; never checked on a core |
| Packed YUV textures (YUYV, UYVY) are sampled only from tiled images; a linear YUV image is refused (`BadLayout`) | Section 13: linear YUV goes through the YUV tiler first ("YUV formats never" sampled linear) |
| Sampler tile status is offered on slots 0-7 only and for level 0 views | The document lists eight TS_SAMPLER states; the TS covers the base level only |
| Facts of the 3D programming that section 11 leaves open, taken from Mesa's etnaviv driver (`reference/mesa/src/gallium/drivers/etnaviv`): scissor margins 0x1119 (right) / 0x1111 (bottom) and clip margins 0xFFFF; PA_LINE_WIDTH and PA_POINT_SIZE hold half the value; wide-line widths only with WIDE_LINE; SE_DEPTH_BIAS = units x 2 x the minimum resolvable depth (0x37800080 for 16 bits, 0x33800001 for 24); START_PC/END_PC only without unified instruction memory; PA_SHADER_ATTRIBUTES 0x200 for colour varyings and 0x2F1 for others; the RA_CONTROL and PA_ATTRIBUTE_ELEMENT_COUNT values; SH_SPECIALS' unknown bits 0x7F7F0000 and its point-size / point-coordinate fields; the point-coordinate varying taking an output slot with register 0; load-balancing A/B clamped at 255; the extra-target TS states at their own index (TS_RT_*(1..7), index 0 unused); PE_MEM_CONFIG written on HALTI3 and later only; TS_MEM_CONFIG.STENCIL_ENABLE only for D24S8 compression | Read from the reference to fill holes in the document; never checked on a core |
| VS_OUTPUT_COUNT counts the point-size output; code and uniform LOAD_STATEs are split at 1020 words; the uniform limit is checked against `num_constants` for VS and PS together on unified cores; flat varyings need the caller to set the rasterizer's flat shading | Readings of this unit where the document is silent (LOAD_STATE's count field is 10 bits) |
| A blend state that differs between render targets and a write mask on targets 1-7 are refused before HALTI5 | Those cores have one blend state and one write mask (target 0's) for all targets; the document gives no per-target states before HALTI5. The alpha test (PE_ALPHA_OP) applies to every target there |
| An image created with a layout modifier that carries no TS gets no tile status | A reading of section 11's "a modifier with TS fixes the mode": a modifier without TS describes a plain layout another process or device reads |
| The Mesa feature CORE_GPU on the kernel-word path (no vendor database entry) is set when PIPE_3D or PIPE_2D is present | The document defines CORE_GPU/CORE_NPU only for vendor entries (NN core count). A decision of this unit; on vendor entries the document's rule (COMPUTE_ONLY clears it) is followed |
| The vendor database's non-formal match compares `revision & 0xFFF0` on both sides | Section 1 states the mask for the chip's revision only; entries in the table all have a zero low nibble, so the result is the same, and masking both sides keeps a future entry with a low nibble reachable |
| A job's stream is limited to half the command area (256 KiB) | The area is shared with the ring and the other jobs in flight; the document gives no limit. Larger streams return `SubmitStatus::BadStream` |
| The hang check keeps a snapshot from the previous check (like Linux), so a hang is declared at the second check without progress: between 500 ms and 1 s after the core stopped | Section 14's rule; recorded because the latency is up to two periods |
| The hang check and runtime autosuspend run from a watchdog thread of the instance (`poll()` every 100 ms) and from the driver's own calls; where no thread can be started (KernelStubs builds) only from the calls | The shared driver layer has no timer service a unit can arm. Without the thread an instance with no callers keeps a hung job until the next call |
| A job's fence is created after its block is on the ring | FenceTimeline creates fences in order; the job's number is taken as `last_created() + 1` under the device mutex before the ring write, so the order is the same. A failed ring write leaves no fence |
| The interrupt routine reads registers only while the device's `powered_` flag says so; a resume or suspend between the test and the read is possible | The flag is an atomic set before the clocks are cut and after they are on; with the clocks off the read returns all-ones on most buses, which the routine treats as "not ours". No lock can be taken in the routine |
| The MMUv1 table is dumped whole (2 MiB) | Linux dumps the whole table as well; the dump is taken once per hang |
| The SH signals named "VTX/PXL_BRANCH_INST_COUNTER, VTX/PXL_TEXLD_INST_COUNTER" are expanded into four signals (VTX_BRANCH, VTX_TEXLD, PXL_BRANCH, PXL_TEXLD) in the order of their selector values, all per pipe | The document's table abbreviates them; the selector values come from the Registers companion |
| After the POST samples module clock gating is set again on every core | Section 15 follows Linux, whose initialisation sets it everywhere; galcore leaves it clear on GC7000 r6202, and a driver following galcore there must not set it. This unit follows Linux (section 7) in both places, so the two agree |
| GEM_SUBMIT with FENCE_FD_IN or FENCE_FD_OUT is refused with EINVAL | They need sync_file objects tied to this core's fences; the render node (R2) owns file descriptors, and `VivGcDevice` would need an in-fence wait and an out-fence handle. Mesa's etnaviv uses them only when a fence fd is asked for (EGL_ANDROID_native_fence_sync); ordinary rendering does not |
| `VivGcDevice` timeouts are absolute deadlines in microseconds of the driver's time source, fences are 64-bit, and GEM_INFO gives the kernel's view instead of an mmap offset | It is an in-kernel interface; the render node (R2) converts CLOCK_MONOTONIC timespecs, extends 32-bit fences and makes the mmap offsets |
| A GEM_USERPTR buffer is mapped writeable for the GPU only with ETNA_USERPTR_WRITE (MMUv2; MMUv1 entries have no write bit); its pages are pinned by the caller, who is told once when they are no longer needed (`IVivGcUserPages::release`) | The document says only "pinned and mapped like a buffer object"; a read-only pin must not be written by the device. Pinning user memory belongs to the process layer (R2) |
| A buffer stays mapped on a core once a submission named it, also when that submission then failed | As the reference: a mapping belongs to the buffer and the core's context until the buffer is freed |
| A submission's implicit synchronisation with other cores waits with the device's mutex held (at most `kSubmitWaitUs` per fence) | So that a buffer the submission names cannot be freed meanwhile; other calls on the same open file wait that long at most |
| Specs fields REGISTER_MAX, THREAD_COUNT, VERTEX_OUTPUT_BUFFER_SIZE are decoded as `1 << field` whenever the specs registers were read, even when the field is 0 (giving 1); the model defaults apply only when the specs were not read | The document's "1 << field; if 0 ..." is ambiguous; this follows the reading that the defaults belong to cores without specs registers. To revisit against a real core |
| A model register reading all-ones is taken as "no GPU" like model 0 | A decision of this unit: an unclocked or unpowered core reads all-ones on most buses; the document names only 0 |
| A context's user range is either softpin or kernel-chosen: mixing them returns `MapStatus::ModeConflict` | Linux allows both in one context. `RangeAllocator` (shared) can take a fixed range out only with `reserve()`, which cannot be released, so kernel-chosen addresses cannot avoid softpinned ranges that come and go. Mesa uses softpin exclusively on MMUv2 when the kernel offers it, so real user space does not mix. Integration request R1 removes the restriction |
| The MMUv2 command area is mapped at GPU address 0x00100000 in every context | The document only says "below 4 MiB"; any address up to 4 MiB - 512 KiB works. A choice of this unit |
| PS_NEWRANGE_HIGH of the flop reset is written at state 0x1090 (`kPsHalti5RangeHigh` in the generated header), PS_NEWRANGE_LOW at 0x087C | Section 7 names 0x1090 as PS_NEWRANGE_HIGH of the Linux database, while the main database calls 0x0880 PS_NEWRANGE_HIGH; the document's explicit offset was followed |
| The pipe-switch prologue writes GL_FLUSH_CACHE = 0 when no pipe has been selected since the reset | Section 10 gives the flush only "when leaving" 2D or 3D; after a reset nothing is left. A decision of this unit, harmless on the hardware (an empty flush) |
| MMUv2_SEC_STATUS is decoded as four 4-bit codes | The generated register header (from the database) has 2-bit EXCEPTION fields there; section 14 says galcore decodes it with the same 4-bit fields as MMUv2_STATUS, and the unit follows the text |
| Kernel-secure restore uses the one bad page as both the secure and the non-secure safe page | Section 9: galcore's TA fills both high fields from one page; the normal-world kernel (Linux, galcore "secure in normal world") has no separate secure page |
| CHIP_SELECT is never emitted | It serves galcore's combined multi-core mode, where several cores fetch one shared command buffer. This unit runs one ring per core (the Linux model), so no stream is shared and the command is not needed; its encoder exists (D1) |
| The ring's "memory barrier" between the two words of the WAIT -> LINK patch is a compiler fence plus `dma_clean` of the word | `dma_clean` ends in the architecture's full barrier (`dsb sy` on AArch64, `fence rw, rw` on RISC-V), which orders the address word before the header as section 10 requires; never measured on hardware |
| The sync-point restart follows Linux (FE_DMA_ADDRESS + 2) | Section 19 "Needs a hardware test": galcore restarts at FE_DMA_ADDRESS itself. The FE model assumes the FE ignores address bits 2:0 and that FE_DMA_ADDRESS holds the address after the END |
| A VG stream on a GC355 is checked for its commands only (STATE, no END or jumps, no GL_EVENT or GL_FLUSH_MMU on pipe 0); state values that carry addresses cannot be checked for relocations as on MMUv1 3D cores | Section 19: the VG pipe's states are in no source, so the unit does not know which of them hold addresses. Through the MMUv1 linear window such a stream can name physical memory; the GC355 has no MMUv2 to confine it. Relocations are still written in (`VivGcDevice`) |
| A GC355 job's completion is its pixel-engine event (VG21 SOURCE 0x07, older cores FROM_PE); the END raises interrupt 29 (`kVgStopEvent`), which only frees FE20 for the next job, and is never a job's event on these cores | Section 13 gives END's interrupt "raised when the FE stops" and the event sources, but not which of them a kernel should take as "done"; the FE stopping does not mean the pipe has drained. The choice of id 29 is this unit's |
| The "tessellation buffer overflow" interrupt galcore reserves on VG cores is not handled | Section 13 names it but gives neither its id nor what the kernel does with it. Any bit that is not a job's event or the stop id is counted as spurious |
| Every GC355 job starts with GL_FLUSH_MMU = 0x1F, needed or not | FE20 starts only at 64-byte aligned addresses and has no NOP, so a flush slot cannot be skipped by starting later in the block; the value that would flush nothing is not documented. Costs one TLB flush per job |
| A GC355 that reports MMUv2 is refused (`StartStatus::Unsupported`) | Section 13 knows the VG core with the MMUv1 table registers only; no source shows the VG FE with MMUv2 |
| VG jobs on cores without FE20 (PIPE_VG through the 3D FE, which Linux accepts) are refused with BadPipe | The document gives no GL_PIPE_SELECT value or flush for the VG pipe on the 3D FE. No core in the kernel database has PIPE_VG without FE20 |
| The hang check of a GC355 takes FE_DMA_ADDRESS as progress as well as the fence | Section 13 does not say whether FE20 updates FE_DMA_ADDRESS; if it does not, the check falls back to the fence alone (a VG job running longer than two check periods would then be declared hung). To check on a GC355 |
| Cores with the multi-channel FE are refused at start (`StartStatus::NoWaitLinkFe`) and the asynchronous BLT FE takes no submissions in `VivGcGpu` | The driver learns of MCFE and ASYNC_BLT only from chipMinorFeatures10, which comes from the kernel hardware database alone (the registers report minor words 0..5), and none of the nine entries of `GCSeries.Features.md` has either bit, so no core this driver can identify has them. `VivGcMcfe` and `VivGcAsyncBltFe` are complete and tested; an MCFE core would also need the MMUv2 bootstrap and the sync points rebuilt without WAIT/LINK. The Linux UAPI has no exec state for the async BLT FE; its first in-kernel user would be the BLT operations (K10) |
| The commit stamp is off unless `VivGcRingOptions::commit_stamp_address` is set; `VivGcGpu` completes jobs by events | Galcore writes the stamp after every buffer; the Linux model (events, section 14) does not need it. The option exists for the async BLT FE synchronisation of section 10 step 4 |
| The FE20 FETCH/CALL/RESTART count is taken as a number of 64-bit commands; the STATE count as the number of values | Section 13 gives the field widths only. Every FE20 command is 8 bytes, so counting 8-byte commands is the reading that makes FETCH comparable to the 3D LINK prefetch. To check on a GC355 |
| The MCFE channel count is the caller's (at most 64, the size of the 0x2400 register block); binding channels to engines is the caller's too | Section 10: "the others are bound to engines by the database"; the binding is not in the document |
| HI_BLT_INTR events are 0..30 (`VivGcAsyncBltFe::kMaxEvent`) | Section 14 gives bits 30:0 as events; the 3D ring keeps to 0..29 |
| Tiled padding with MSAA is x = 16 x msaa_x with RS alignment, else 4 (not scaled), and y = 4 x msaa_y | The table's "16 x msaa_x (RS alignment) or 4 by 4 x msaa_y" read literally; the image size itself is scaled by the sample layout (2x1 or 2x2) |
| An emulated 128-bit format's second plane follows the first inside each level (level size = two planes) | Section 11 "the second half after the first, per level"; the format companion's "second at half the level size" is the same place |
| Modifiers with DEC400 compression bits are only chosen when the caller allows compression; this unit's callers never do | DEC400 is an open gap of the document (section 19) |
| A general compute dispatch (K13) is not offered; only the flop reset's fixed dispatch is | Section 11 names the CL states but no source gives their encoding: Mesa's etnaviv has no compute dispatch and Linux writes only the flop reset's constant block (CL_WORKGROUP_COUNT 0xF, 5, 0xFFFFFFFF; SIZE 0, 0, 0x3FF; GLOBAL_SCALE 0, 4, 1 for a 64 x 6 byte image), which does not determine a rule (counts and sizes look like n - 1 with an unused dimension at -1, but GLOBAL_SCALE 0, 4, 1 fits no reading). The pre-HALTI5 packed CL_GLOBAL / CL_WORKGROUP forms have no user in any source. It also needs the compiler (K14b) |
| Filter blits, multi-source blits and the LINE command of the 2D engine are not offered (K16b); the filter-kernel packing is | Section 13 and its open gap: what starts a filter blit (a DRAW_2D or the DE_VR_CONFIG.START write), which of DE_FILTER_KERNEL and the separate horizontal / vertical tables each pass reads, which DE_BLOCK4 / DE_BLOCK8 index each single-source state corresponds to, and what DRAW_2D's rectangle words mean for LINE are in no source the document cites (no driver in the reference trees writes DE_VR_* or the block arrays) |
| 2D operations other than the clear are built from the state map, not from a tested sequence | Section 13: only the clear was ever run by an open driver (libdrm's test). The blits, fills, blending, keys, rotation, YUV and dithering write the states the database documents, in the clear's order; they need a hardware test |
| 2D readings of this unit: fields prefixed PE10_ are the PE 1.0 (no 2DPE20) forms, so PE 1.0 cores get PE10_SOURCE_FORMAT as well as SOURCE_FORMAT, global alpha in DE_ALPHA_CONTROL and the premultiply flags in DE_ALPHA_MODES, while DE_GLOBAL_*, DE_COLOR_MULTIPLY_MODES, DE_PE_TRANSPARENCY, DE_PE_CONTROL (beyond its zero), the colour-key range states, DE_ROT_ANGLE (beyond ROT0 / ROT90) and DE_INDEX_COLOR_TABLE32 need 2DPE20; the source colour key's low value goes in DE_SRC_COLOR_BG (so it cannot be combined with a monochrome source); a monochrome source with a transparent background sets MONO_TRANSPARENCY = BACKGROUND and DE_PE_TRANSPARENCY.SOURCE = MASK; A8 destinations need 2D_A8_TARGET, tiled surfaces 2D_TILING, dithering 2D_DITHER, DE_ROT_ANGLE mirrors 2D_MIRROR_EXTENSION, INDEX8 brushes are refused with 2D_NO_INDEX8_BRUSH | The database names the fields and the features but not their pairing; these are the readings of the names, and each refuses rather than writes when the feature is missing |
| The 2D clear value is written unconverted to the three clear states; a blit draws one rectangle (one source origin) per DRAW_2D; BIT_BLT_REVERSED is chosen for overlapping rectangles of one buffer whose destination starts lower or further right; a stretch within one buffer is refused | Section 13 shows the clear with an A8R8G8B8 colour only and does not say whether the DE converts it for other formats, nor how several rectangles of one DRAW_2D pick their source |
| Filter coefficients are packed as 16-bit two's complement | Section 13 says "a sign bit plus 1.14 fixed point", which does not say whether the rest is a magnitude; needs a hardware test |
| The ISA decoder refuses dp2x8 (opcode 0x45) and the vendor encodings of img_load / img_store | The opcode table (Mesa's isaspec) has no dp2x8, and the vendor-compiled flop-reset shader sets bits 10:6 and 31:27 of its img_load / img_store where the table's load and store formats have fixed zeros; their meaning is in no source. The rest of those instructions decodes as the table says (VivGcIsaTest) |
| The ISA decoder is strict: bits outside every range of the matching format must be zero, and the first matching form of an opcode wins (set before set_no_src, tg4 before tg4pcf) | So that a decoded instruction encodes back to the same word; forms that share an opcode are told apart only by their fixed patterns |
| The document's own open gaps (section 19): SUPER_TILED_NEW layout, indirect parameter layouts, DEC400, VG pipe states, trusted firmware interface | No public source describes them; the unit leaves those features off |

## Integration requests

### R1: RangeAllocator::allocate_at, an allocation at a fixed address that release() gives back
- File: src/Utility/RangeAllocator.hpp (class RangeAllocator)
- Change: add `[[nodiscard]] bool allocate_at(uint64_t start, uint64_t bytes)`: the checks and the carve of `reserve()`, followed by
  `insert_used(Range{start, bytes})` (false, nothing changed, when the range is not entirely free or the used table is full), so that
  `release(start)` returns it to the free list like an `allocate()` result.
- Why: MMUv2 softpin (GCSeries.md section 17, ETNA_SUBMIT_SOFTPIN) maps buffers at addresses user space chooses, in the same range from
  which the kernel picks addresses for buffers submitted without softpin. Without a releasable fixed allocation the two cannot share one
  context.
- Without it: `VivGcAddressSpace` keeps each context's user range in one mode (softpin or kernel-chosen) and returns
  `MapStatus::ModeConflict` for the other; overlaps between softpinned buffers are still caught by the page tables (`AlreadyMapped`).
  VivGcMmuTest covers both modes and the refusal.

### R2: an etnaviv render node for Linux programs over `VivGcDevice`
- File: src/Process/LinuxRenderNode.hpp/.cpp (and src/Process/ProcessFiles.cpp, where the render node's files are made)
- Change: when `hardware::viv_gc::viv_gc_core(0)` is non-null (a GC core started), offer `/dev/dri/renderD<n>` with DRM driver name
  "etnaviv" (DRM_IOCTL_VERSION) and, per open file, one `hardware::viv_gc::VivGcDevice(allocator, time)` (default core source). Map the
  ioctls DRM_COMMAND_BASE + 0x00 .. 0x0B (GCSeries.md section 17) onto `get_param`, `gem_new`, `gem_info` (+ an mmap offset for the
  returned view), `gem_cpu_prep`/`gem_cpu_fini`, `gem_submit` (copy bos/relocs/pmrs/stream in; low 32 bits of the fence out),
  `wait_fence`/`gem_wait` (CLOCK_MONOTONIC timespec to an absolute microsecond deadline; extend the 32-bit fence with the core's
  `last_fence()`), `gem_userptr` (pin the pages with the process address space, pass their bus addresses and an `IVivGcUserPages` that
  unpins), `pm_query_domain`/`pm_query_signal`; return `-uapi_errno(error)`. SET_PARAM (0x01) answers -EINVAL. The /sys entries of a
  platform device (`/sys/devices/platform/<node>/drm/renderD<n>`, `subsystem -> bus/platform`, `uevent` with `OF_COMPATIBLE_0=vivante,gc`)
  so that libdrm's drmGetDevices2 finds it.
- Why: Mesa's etnaviv driver (and the VIP NPU's user space) reach the GPU only through this node.
- Without it: the interface is complete and tested in the kernel (VivGcUapiTest, VivGcUapiThreadTest) but no Linux program can open it.

### R3: the TGSI parser in the RISC-V kernel image
- File: cmake/riscv64.cmake (the kernel's source list)
- Change: add `src/Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.cpp` and `src/Emulation/SoftFloat.cpp`, as cmake/aarch64.cmake
  lines 80-81 have them.
- Why: `VivGcShaderBackend::compile` parses TGSI text with the shared parser (`gpu::shader_parsed_source`), and the unit is built for
  RISC-V.
- Without it: the unit compiles for RISC-V (the unit check) but the RISC-V kernel image would not link with the unit's sources in it.

### R4: `IGraphicsDevice.hpp` usable by AArch64 kernel code
- File: src/Graphics/Graphics3D/IGraphicsDevice.hpp (or the AArch64 compile flags of the files that implement it)
- Change: either give the interface's float parameters and fields (sampler LODs, viewport, depth bias, clear values) a form that does not
  need the FP registers in the AAPCS ABI (IEEE bit patterns in `uint32_t`, as the units' state code carries them), or build the files
  that implement `IGraphicsDevice` without `-mgeneral-regs-only` in a context where the kernel saves the FP registers.
- Why: with the AArch64 kernel flags clang refuses the header ("'min_lod' requires 'float' type support, but ABI 'aapcs' does not
  support it"); the GC cores are mostly in AArch64 SoCs (i.MX6/8). K17 needs it.
- Without it: the device (K17) can be built for RISC-V and the host only; on AArch64 `graphics_device()` stays null.

### R5: the TGSI parser's out-of-memory report for immediates
- File: src/Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.cpp (`parse_tgsi`, the `IMM[` branch)
- Change: report a failed `out->immediates.push_back(imm)` as "out of memory", as the instruction list does, instead of "malformed IMM".
- Why: a backend tells an allocation failure from a bad program by that text (`ShaderError::OutOfMemory` versus `Parse`).
- Without it: `VivGcShaderBackend` maps "out of memory" to `OutOfMemory`, but a failed immediate allocation reaches the caller as a
  parse error; VivGcShaderBackendTest accepts `Parse` for allocation failures during parsing only.

### R6: the display a Vivante 3D device presents to
- File: the integrator's display wiring (the SoC's display-controller unit, e.g. the i.MX DCSS / LCDIF / DPU units, or `SystemGraphics`)
- Change: after the display controller of the same SoC has started, call `VivGcGraphicsDevice::set_display(display)` with its
  `hardware::IGraphicsProcessingUnit` (reach the device through the instance's `graphics_device()` and a `static_cast` to
  `hardware::viv_gc::VivGcGraphicsDevice`, which is the only implementation this unit returns), and clear it before that display stops.
- Why: the GC cores have no display controller (section 12); present() copies the image to the display that scans out.
- Without it: `present()` returns false (no display), which VivGcGraphicsDeviceTest covers; rendering into images and reading them back
  works.

## How to check

Latest result (2026-12-23, independent review after pass 2 of the second workflow: `--clean` run, 628 register offsets of the Registers
companion compared with the generated header, `VivGcGraphicsDevice::initialize()` now unmaps the dummy target when the descriptor pool
cannot be allocated): `driver-unit-check: VivGc passed`: aarch64 and riscv64 compile 25 sources with 0 warnings; VivGcIdentifyTest,
VivGcHardwareTest, VivGcCommandsTest, VivGcCommandAreaTest, VivGcMmuTest, VivGcRingTest, VivGcFrontEndsTest, VivGcLayoutTest, VivGcInterruptTest, VivGcTablesTest,
VivGcPerfTest, VivGc3dTest, VivGcShaderTest, VivGcPixelTest, VivGcTileStatusTest, VivGcResolveTest, VivGcSamplerTest, VivGc2dTest, VivGcIsaTest, VivGcShaderBackendTest, VivGcGpuTest, VivGcVgTest, VivGcGpuThreadTest, VivGcUapiTest,
VivGcUapiThreadTest, VivGcRegistrationTest, VivGcRegistrationThreadTest and VivGcGraphicsDeviceTest pass under ASan/UBSan. The threaded tests are VivGcGpuThreadTest (four submitting threads, a thread polling
and changing the throttle step, deferred work in its own thread, with and without the interrupt line, on a 3D core and on a GC355 VG core
whose FE20 jobs run one at a time), VivGcUapiThreadTest (four threads
on two cores through one `VivGcDevice`, a shared buffer, closes while busy, a polling and querying thread) and
VivGcRegistrationThreadTest (deferred work and the watchdog thread), and VivGcShaderBackendTest (six threads compiling with one backend); each was also built with `-fsanitize=thread` and ran clean three
times (VivGcGpuThreadTest in pass 3 and again with its VG runs in the review after pass 6, VivGcUapiThreadTest again in that review, VivGcRegistrationThreadTest in pass 4 and again with the shader backend in pass 1 of the second workflow, VivGcShaderBackendTest then too), with this command (the test's file and name substituted):

```
U=src/Hardware/GraphicsProcessingUnit/Vivante/GCSeries
g++ -std=c++20 -O1 -g -fsanitize=thread -Wno-tsan -pthread -I src -I tests tests/VivGcGpuThreadTest.cpp tests/HostThreads.cpp \
  $(sed -n "s|^source: |$U/|p" $U/Driver.unit) src/Hardware/Driver/{Fdt,FdtPlatformBus,PageTableBuilder,DriverRegistry}.cpp \
  src/Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.cpp src/Emulation/SoftFloat.cpp -o build/hosttmp/VivGc/tsan/VivGcGpuThreadTest
```

The generated headers are rebuilt with `python3 -I src/Hardware/GraphicsProcessingUnit/Vivante/GCSeries/generate_registers.py`.

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Vivante/GCSeries --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Vivante/GCSeries --test VivGcIdentifyTest
```
