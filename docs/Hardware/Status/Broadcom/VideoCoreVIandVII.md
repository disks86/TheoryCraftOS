# Broadcom VideoCore VI and VII 3D (V3D 3.3, 4.1, 4.2, 7.1): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII` (manifest `Driver.unit`, name `Vc6V3d`, namespace
`hardware::vc6_v3d`, built for the AArch64 kernel) is written from [docs/Hardware/Broadcom/VideoCoreVIandVII.md](../../Broadcom/VideoCoreVIandVII.md)
and its companions (Packets, Qpu, Tables). It is **complete against its models (every checklist item done or an open gap; item 38 added in wave 2, pass 1)**: the register tables, identification, the
MMU and address space, the non-job register sequences (invariant state, interrupt masks, caches, SMS, bridge, GMP, GCA), the PM-block
power domain, the V3D clock through the VideoCore mailbox, the image layouts and per-job sizes, shared (scanout) images, the tile and
compute configuration, the device (`Vc6V3dDevice`: buffers, interrupts, bin/render/TFU/CSD/cache-clean queues with fences, the binner's
overflow memory, hang recovery, runtime suspend and resume, performance monitors, and the CPU jobs of 17.4), the generated packet tables
with their checked encoder and validator, the binning and rendering control-list builders, the shader state and attribute records with the
VPM/VCM rules, the TFU configuration, the kernel-to-user interface of section 17 as an in-kernel API (`Vc6V3dUapi`: every ioctl, the
extensions, syncobjs, GEM handles and implicit synchronisation), the registration (`register_vc6_v3d`), and the QPU instruction set of 4.2
and 7.1 (encoder, decoder, validator) with a TGSI shader compiler behind `gpu::IShaderBackend` are written and tested against register, job,
mailbox and QPU models. A started 4.2 or 7.1 instance offers the shader compiler through `shader_backend()` and a
`graphics::IGraphicsDevice` (`Vc6V3dGraphicsDevice`, item 38) through `graphics_device()` in host builds; the AArch64 kernel image has no
3D interface it can compile (R4), and the render node does not yet pick the device (R5). The uAPI waits for a DRM front end (R2). **It has never run on hardware**; everything is
validated against host models that are a second reading of the same document.

## Implementation checklist

In bring-up order. Each item is one sitting: implemented to the document, with register-model and failure-path tests, in `Driver.unit`.
`[x]` done, `[ ]` remaining, `[gap]` recorded under Open gaps with its cause.

### Registers and identification (sections 1, 4, 5)

- [x] 1. Generated register header `Vc6V3dRegisters.hpp` from the tables of section 5 (hub, TFU, MMU, GCA, bridge, SMS, core control and
  interrupt bits, CLE, PTB, performance counters, GMP, CSD, error registers), the PTE format of 9.2 and the AXI client table of 14.3, by
  `generate_registers.py`; versioned offsets as `{before 7.1, 7.1}` pairs.
- [x] 2. Generated counter-source tables `Vc6V3dCounters.hpp` from the Tables companion (87 sources on 4.2, 93 on 7.1).
- [x] 3. The compatible table (BCM7268 3.3, BCM7278 4.1, BCM2711 4.2, BCM2712 7.1) and the node parse of 7.1 steps 1-2: `hub`/`core0` always,
  `sms` from 7.1, `gca` below 4.1, `bridge` on 3.3/4.1 only without `resets`; window sizes; one or two interrupts; reset/clock/power-domain
  references (`Vc6V3dChip`).
- [x] 4. Identification decode of HUB_IDENT1-3 and core IDENT0-2 and the probe checks (version against the compatible, core against hub,
  MMU present, at least one core, a block that does not answer).
- [x] 5. The revision-dependent rules of section 1 as flags (CSD CFG4 batch count, max0, sat/nsat, draw index, GFXH-1461 fixed, default
  attributes) and the 4.2/7.1 capability table (render targets, framebuffer size, clipper granularity, CLE read-ahead, MMUC CLEAR bit,
  counter-source count, CSD/perfmon from 4.1, GCA below 4.1, SMS on 7.1).

### Power, clock, reset (sections 4, 8, 15)

- [x] 6. PM block V3D sub-domain on/off (15.1) as an `IResourceControl` used when the platform lends none: password writes, the clock pulse,
  V3DRSTN (0x10c on BCM2711, 0x304 on BCM2712), the ASB master/slave bridges with BRDG_ID check (BCM2711), undo on every failure; the
  BCM2712 GRAFX parent switch (inrush steps, POWOK, ISPOW, memory repair, ISFUNC), skipped when POWUP is already set; the PM reset as
  off-then-on; counted enables (`Vc6V3dPower`).
- [x] 7. The V3D clock (firmware clock 5) through the VideoCore mailbox (`VideoCoreFirmware::set_clock_enabled`, rate queries), as the
  `IVc6V3dClock` of item 6 (`Vc6V3dFirmwareClock`, one lock per call); the mailbox node and the clock id found from the tree by the
  registration, the mailbox port and DMA message buffer reused from the Vc4Display unit (`needs:`); see integration request R1.
- [x] 8. SMS power-on, reset and power-off of 7.1 (15.2) with the 100 ms polls (`Vc6V3dControl`).
- [x] 9. Bridge reset of 3.3/4.1 without a reset controller (15.4 step 5) with GFXH-1383; unknown bridge revision refused.
- [x] 10. GMP AXI idling (15.3 step 4) in the version's window (core below 7.1, hub on 7.1, avoiding Linux's latent mistake of section 16)
  and its release; GCA safe shutdown (15.3 step 5).
- [x] 11. Runtime suspend (15.3: stop/capture the global perfmon, mask and clear interrupts, clean caches, GMP stop, GCA, SMS off with rollback,
  clock off, domain off) after 50 ms idle, and resume (domain, clock, SMS on and reset, invariant state, MMU, interrupts, perfmon), driven by
  the device (`Vc6V3dDevice::poll`, `suspend`, `resume`); the `IDriverInstance` hook-up is part of item 40.
- [x] 12. GPU reset (15.4): log ERR_STAT, mask interrupts, GCA idle, SMS reset, reset controller or bridge, then invariant state, MMU,
  interrupts, global perfmon.

### Memory (sections 7.1, 7.3, 9)

- [x] 13. PTE format of 9.2 on `PageTableBuilder` (one level, 1M 32-bit entries), entries cleaned to memory after every write.
- [x] 14. Address space: 4 KiB scratch page and 4 MiB table below the 36-bit limit, GPU addresses from page 1 to 1048575, placement for big
  and super pages (only where GPU and physical addresses are both aligned), physical limit from MMU_DEBUG_INFO, rollback on table
  allocation failure (`Vc6V3dAddressSpace`).
- [x] 15. MMU bring-up (7.3), cache and TLB flush with 100 ms limits (9.3), MMU_DEBUG_INFO widths, fault take-over with the client tables of
  14.3 and the MMU_CTL write-back (`Vc6V3dMmu`).
- [x] 16. Buffer objects (9.4): DMA memory, mapped at creation, zero-filled, sizes in CPU pages, the flush after every change and none while
  powered down (the resume reloads and flushes), addresses kept for the buffer's lifetime.
- [x] 17. Image layouts of 9.5 (utiles, UB-linear, UIF with and without XOR, the height padding rule, the mip chain and its alignment, cube
  and array strides) and the per-job buffer sizes of 9.6 (tile allocation, tile state, overflow blocks) (`Vc6V3dLayout`).

### Invariant state and interrupts (sections 7.2, 7.4, 14)

- [x] 18. Invariant state (7.2): MISCCFG.OVRTMUOUT below 4.1, L2TFLSTA/L2TFLEND.
- [x] 19. Interrupt sources and masks (7.4, 14.2) for both blocks per version; masking everything.
- [x] 20. The fast interrupt routine (14.3): core then hub on BCM2711's shared line, separate lines elsewhere; OUTOMEM to the deferred work,
  FLDONE/FRDONE/CSDDONE/TFUC completions, MMU faults recorded and acknowledged, GMPV logged; polling when no line can be attached.

### Caches and submission (section 10)

- [x] 21. Cache invalidation before jobs and the L2T clean with GFXH-1897, serialized by one lock (10.5).
- [x] 22. Bin job start (10.2): BPOS = 0, invalidate, perfmon, CT0QMA/QMS, CT0QTS | ENABLE, CT0QBA, CT0QEA; render job start (CT1QBA,
  CT1QEA); CLE read-ahead room checked.
- [x] 23. Binner out of memory (10.3): 256 KiB blocks mapped and flushed, BPOA then BPOS, kept until the render job ends, the early-OOM race.
- [x] 24. TFU job start (10.4) for v < 71 and 7.1 (IOC, COEF1-3 rule, ICFG last with IOC bit) and its completion (TFUC).
- [x] 25. CSD job start (10.6): zero workgroup counts complete at once, invalidate, CFG1-6, CFG7 = 0 on 7.1, CFG0 last; completion and the
  cache clean that always follows.
- [x] 26. Queues (10.1): one job in flight per queue, render after its bin job, fences per job (`FenceTimeline`), the CACHE_CLEAN and CPU
  queues, the perfmon serialisation rule, completion through `DeferredWork` and `poll()`.
- [x] 27. Hang detection (10.7): 500 ms timer, progress by CTnCA/CTnRA (CL) and CURRENT_CFG4 (CSD), none for TFU; reset, guilty job failed,
  the others resubmitted; reset counters (whole and per client); a failed reset marks the device lost and fails every job.

### Performance counters (sections 5.10, 15.5, 17.4)

- [x] 28. Perfmon programming (source selects 7 or 8 bits, enable/clear/overflow, 64-bit software totals read at the end of every job),
  per-job and global monitors, create/destroy/get values/get counter/set global with the error rules of 17.4, `measure_clock`.

### CPU jobs and the user interface (section 17)

- [x] 29. CPU jobs (17.4): indirect CSD (counts patched into the following CSD job and the uniform words, CFG4 by version), timestamp
  query, reset/copy timestamp query, reset/copy performance query. (`Vc6V3dDevice::submit_cpu`, `CpuJobKind`: the CPU queue runs first in
  each scheduling pass, on the CPU, without powering the GPU; an indirect dispatch queues CPU job, CSD job and cache clean, the CSD job
  failing with the CPU job; counts above 65535 fail the job with `JobError::BadCpuJob`.)
- [x] 30. The kernel-to-user interface of section 17 as an in-kernel API with the documented validation and error codes (parameters,
  CREATE_BO/MMAP_BO/WAIT_BO/GET_BO_OFFSET, SUBMIT_CL/TFU/CSD/CPU with extensions and multisync), so that a DRM front end can be put on it
  (integration request R2). (`Vc6V3dUapi`: the structures of 17.2 with `static_assert`ed sizes and offsets; `Vc6V3dDrm::open` gives a
  `Vc6V3dFile` per open; `ioctl(nr, bytes, user)` zero-extends and truncates the argument as DRM does and refuses SUBMIT_* for an
  unauthenticated client (-EACCES); user pointers go through `IVc6V3dUserMemory` (-EFAULT). GEM: shared `Vc6V3dBufferObject`s with a
  reservation of the last fence per queue, lowest-free handles, GEM_CLOSE, PRIME import/export, `mmap_lookup` for MMAP_BO offsets. Syncobjs:
  binary, per file, create/destroy/reset/signal/wait/state/replace. Every job with implicit dependencies waits for its buffers' fences and every
  buffer takes the submission's last fence; multisync in-syncs apply to the job of `wait_stage` only; CPU-job lists longer than 32 queries are
  split into several device jobs in order; GET_PARAM 0-6 read live with the device powered up; CONTEXT_RESET_COUNTER counts the file's jobs that
  failed with Hang. Device additions: `read_live_register`, `Vc6V3dCpuQuery::signaled`, `Vc6V3dCpuSubmit::continuation`, monitor id 0 in a
  performance query = skipped, `perfmon_values(..., copied)`. Tests: Vc6V3dUapiTest, Vc6V3dUapiThreadTest.)

### Rendering and compute state (section 11, Packets and Qpu companions)

- [x] 31. Generated packet and structure header from the Packets companion (4.2 and 7.1 layouts, enumerations), with a checked encoder
  (`generate_packets.py` -> `Vc6V3dPackets.hpp`: 118 layouts, 635 fields, 53 enumerations; `Vc6V3dPacketCodec`: encoder with range, alignment,
  enumeration, fixed-field and 7.1 tile-ratio checks, decoder and control-list validator, `Writer`).
- [x] 32. Tile size and tile buffer rules of 11.2 (4.2 table; 7.1 choice, render-target base and stride, clear-colour splits; 4.2 Part3
  padded height), tiles per frame, supertile configuration with the 256 limits.
- [x] 33. BCL builder of 11.3 (prefix, per-draw state, epilogue with SWVC5-718) and RCL builder of 11.4 (with the GFXH-1742 dummy tiles,
  GFXH-1461, GFXH-1689, GFXH-1918 rules, the generic tile list). (`Vc6V3dControlLists`: `BinningListBuilder` with state caching, viewport,
  varyings, transform feedback with GFXH-1559, draws, epilogue; `build_rendering_list` with per-layer tile lists, raster supertile order
  within the scissor, double buffer. The codec now validates the output-data specs that trail Transform Feedback Specs.)
- [x] 34. Shader state records and attribute records (11.5), VPM segment sizes and VCM cache size with GFXH-1744 (11.6), GFXH-930/1602.
  (`Vc6V3dShaderState`: `vpm_config`, `apply_attribute_workaround`, `fill_default_attributes`, `encode_shader_state` for 4.2, 7.1 and the 7.1
  Draw Index record, with the geometry-shader prefix.)
- [x] 35. CSD dispatch configuration of 11.7 (supergroups, CFG3, CFG4 by revision, CFG5 flags).
- [x] 36. TFU configuration of 11.8 (ICFG/IOA/IOC fields for 4.2 and 7.1, OPAD and STRIDE, NUMMM/DIMTW, plain-copy types, sand input,
  the 64-byte read-ahead; constant-colour fill only with SUPPORTS_TFU_CCOL). The job itself (item 24) takes the register words as given.
  (`Vc6V3dTfu`: `tfu_registers`; constant colour refused, see Open gaps.)
- [x] 37. QPU instruction set of 4.2 and 7.1 from the Qpu companion behind `gpu::IShaderBackend` (the existing `V3dQpu`/`V3dTgsiCompiler`
  cover part of 4.2: gap list item 41). (`generate_qpu.py` -> `Vc6V3dQpuTables.hpp`: the add and mul opcode/selector tables of both versions
  (107 add and 22 mul operations, modifier ranges folded in), operand counts, the 32 signal values of each version, the 48 small immediates.
  `Vc6V3dQpu`: `encode`/`decode` of ALU and branch instructions for 4.2 (accumulators, operand muxes, magic addresses, SFU by magic write)
  and 7.1 (four raddr fields, small immediates on any operand, SFU as add ops); the cond field with every flag/condition combination; the
  unpack/pack modifiers folded into opcodes and selectors, fmin/fmax and fadd/faddnf told apart by operand order; every encoding checked by
  decoding it again; `validate` for restrictions 1-12 of the companion and reserved magic addresses. `Vc6V3dShaderCompiler`:
  `Vc6V3dShaderBackend` ("V3D 4.2 QPU", "V3D 7.1 QPU") compiles TGSI vertex shaders (with their coordinate shader in the same code) and
  fragment shaders: every TGSI operation of the parsed dialect (float, integer, mask, SFU, trigonometry, dot and cross products, TEX/TXB/TXL
  on 1D/2D/3D/cube/arrays), IF/UIF/ELSE/ENDIF nested to 32 as per-lane predication, saturation and write masks, KILL/KILL_IF through
  setmsf, the VPM input and output layout of 11.6, smooth and flat varyings, fragment position and face, explicit depth, eight render targets
  (float16, float32 or integer), FS_COLOR0_WRITES_ALL_CBUFS; register allocation over the 64-entry file by live ranges; every program run
  through `validate` before it is returned; the metadata target words of `qpu_target` and the Target uniforms of `Vc6V3dUniform` for the
  shader records of item 34. Tests: Vc6V3dQpuTest, Vc6V3dShaderCompilerTest against the QPU model `tests/FakeVc6V3dQpu.hpp`.)
- [x] 38. `graphics::IGraphicsDevice` over the device, offered through `graphics_device()` (`Vc6V3dGraphicsDevice.hpp/.cpp`, written
  from the unit's own parts, not from `Graphics/Graphics3D/V3d`). DeviceInfo "Broadcom V3D 4.2"/"7.1", accelerated, features BlendState,
  Instancing, Lines, MultipleTargets, IndependentBlend, AddressModes and the blend constant; limits 16 attributes, 16 varyings, 16 texture
  units, 8 vertex buffers, 4 colour targets. Buffers over `Vc6V3dDevice` buffer objects (vertex and index usage); images B8G8R8A8/R8G8B8A8
  (colour, present, sampled, with mip levels) and D32Float (depth attachment) laid out by `layout_image` (present images with a UIF level 0),
  pixels read and written per level at the addresses `block_offset` gives; mip generation in place on the TFU (11.8) where HUB_IDENT1
  announces it (`Unsupported` otherwise). Shader modules are TGSI compiled by `Vc6V3dShaderBackend` into one code buffer (vertex with its
  coordinate shader, then fragment), with one varying layout from the vertex outputs for both stages. Command buffers are
  `CommandRecorder` recordings: each pass becomes binning lists (`BinningListBuilder`: Cfg Bits, clip window = scissor within viewport and
  target, point size, line width, blend config/enables/constant, colour write masks, viewport, flat-shade flags, the shader state record from
  `encode_shader_state` with its attribute records and uniform streams, texture and sampler state for every TMU unit the fragment shader
  uses) and a rendering list (`build_rendering_list`: clears, loads of targets not cleared, stores of every target and depth, early Z when
  every depth-tested draw compares one way), submitted as one bin+render job with a cache clean and waited for; a pass that fills the
  arena is split into parts, the later ones loading what the earlier stored. Everything outside these features (stencil, depth bias, fill
  modes, multisampling, logic ops, other vertex formats, storage, compute, queries, copies, resolves, texture views, several viewports) is
  refused (`create_*` null, `submit` false with `GdFailure::Unsupported`), never accepted and ignored. Test: Vc6V3dGraphicsDeviceTest.

### Display, registration, existing code

- [x] 39. Display (section 12): none in V3D; shared images use UIF level 0 with the Broadcom UIF modifier for the Vc4Display unit
  (`Vc6V3dScanout`: `shared_image`, `describe_shared`: modifier, level-0 offset and stride, padded height in UIF blocks).
- [x] 40. Registration (`Vc6V3dRegistration.cpp`): the four compatibles, the factory, the instance (status texts, start failing at every step
  with everything undone, `IDriverInstance::suspend()`/`resume()` onto `Vc6V3dDevice::suspend`/`resume`), the unit's own PM power when
  `services.resources` is null (`Vc6V3dRegistration.cpp`, `register: hardware::vc6_v3d::register_vc6_v3d`); `shader_backend()` gives the
  `Vc6V3dShaderBackend` of the identified core (IDENT0-2 core version 42 or 71) while started, null on 3.3 and 4.1 (item 42).
- [x] 41. Gap list against the existing V3D 4.2 driver (`Broadcom/V3d*`, `Graphics/Graphics3D/V3d`), below.
- [gap] 42. V3D 3.3 and 4.1 control lists and QPU encodings (section 19: not in the document's sources).

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| 5 registers, 9.2 PTE, 14.3 AXI clients; Tables companion | `Vc6V3dRegisters.hpp`, `Vc6V3dCounters.hpp` (generated by `generate_registers.py`) | Vc6V3dChipTest | complete |
| 1 identification and revisions, 4 bus resources, 7.1 steps 1-2 and 7-9 | `Vc6V3dChip.hpp/.cpp` | Vc6V3dChipTest | complete against the register model |
| 7.3 MMU bring-up, 9.1-9.3 page table, address space and flush, 14.3 faults | `Vc6V3dMmu.hpp/.cpp` | Vc6V3dMmuTest | complete against the register model; buffer objects not yet |
| 7.2 invariant state, 7.4/14.2 interrupt masks, 10.5 caches, 15.2 SMS, 15.3 GMP/GCA, 15.4 bridge | `Vc6V3dControl.hpp/.cpp` | Vc6V3dControlTest (threads) | complete against the register model |
| 15.1 PM block power domain and reset, BCM2712 GRAFX switch | `Vc6V3dPower.hpp/.cpp` | Vc6V3dPowerTest | complete against the PM model; the firmware clock is item 7 |
| 9.5 image layouts, 9.6 per-job sizes | `Vc6V3dLayout.hpp/.cpp` | Vc6V3dLayoutTest | complete; golden values worked by hand from the document |
| 11.2 tile sizes, supertiles, 7.1 render targets, clear colours; 11.7 CSD configuration | `Vc6V3dTiles.hpp/.cpp` | Vc6V3dLayoutTest | complete; see the gaps on the 7.1 base unit and the supertile order |
| 9.4 buffers, 10.1-10.7 jobs, 14.3 interrupts, 15.3 suspend/resume, 15.4 reset, 5.10/15.5/17.4 perfmon, 17.4 CPU jobs | `Vc6V3dDevice.hpp/.cpp` | Vc6V3dDeviceTest, Vc6V3dDeviceThreadTest, Vc6V3dCpuJobTest | complete against the job model |
| 11.3 binning list, 11.4 rendering list and generic tile list | `Vc6V3dControlLists.hpp/.cpp` | Vc6V3dControlListTest | complete for 4.2 and 7.1 (see Open gaps) |
| 11.5 shader state and attribute records, 11.6 VPM/VCM | `Vc6V3dShaderState.hpp/.cpp` | Vc6V3dShaderStateTest | complete for 4.2 and 7.1; tessellation records not written (Open gaps) |
| Packets companion; 11.1 encoding rules | `generate_packets.py`, `Vc6V3dPackets.hpp` (generated), `Vc6V3dPacketCodec.hpp/.cpp` | Vc6V3dPacketTest | complete for 4.2 and 7.1 (3.3/4.1: item 42) |
| 11.8 TFU configuration | `Vc6V3dTfu.hpp/.cpp` | Vc6V3dTfuTest | complete except constant colour (Open gaps) |
| 12 shared images | `Vc6V3dScanout.hpp/.cpp` | Vc6V3dScanoutTest | complete |
| 8 the V3D clock through the firmware | `Vc6V3dFirmwareClock.hpp/.cpp` | Vc6V3dRegistrationTest | complete against the mailbox model |
| 17 kernel-to-user interface (ioctls, extensions, GEM handles, syncobjs, implicit synchronisation) | `Vc6V3dUapi.hpp/.cpp` | Vc6V3dUapiTest, Vc6V3dUapiThreadTest (threads) | complete against the job model; no DRM front end yet (R2) |
| Qpu companion: opcode, signal and small-immediate tables | `generate_qpu.py`, `Vc6V3dQpuTables.hpp` (generated) | Vc6V3dQpuTest | complete for 4.2 and 7.1 |
| Qpu companion: instruction encoding, cond field, branches, restrictions 1-12 | `Vc6V3dQpu.hpp/.cpp` | Vc6V3dQpuTest | complete for 4.2 and 7.1 (3.3/4.1: item 42); umul24_rtop0 not encodable (Open gaps) |
| Qpu companion and 11.5/11.6 as the shader side sees them: TGSI to QPU code | `Vc6V3dShaderCompiler.hpp/.cpp` | Vc6V3dShaderCompilerTest | complete for vertex (with coordinate) and fragment programs; no compute, geometry or tessellation stage (Open gaps) |
| 1 compatibles, 4 resources, 7.1 start, 15.3 system sleep; upper interfaces `shader_backend()`, `graphics_device()` | `Vc6V3dRegistration.cpp` | Vc6V3dRegistrationTest | complete (`graphics_device()` in host builds only: R4; the uAPI needs R2) |
| 11.3-11.6, 11.8 and 9.5 as `graphics::IGraphicsDevice` (item 38) | `Vc6V3dGraphicsDevice.hpp/.cpp` | Vc6V3dGraphicsDeviceTest | complete for the features it announces against the job and QPU models (see Open gaps) |
| the register, job, mailbox and QPU models | `tests/FakeVc6V3dHardware.hpp`, `tests/FakeVc6V3dPm.hpp`, `tests/FakeVc6V3dGpu.hpp`, `tests/FakeVc6V3dMailbox.hpp`, `tests/FakeVc6V3dQpu.hpp` | all of the above | - |

## Gap list against the existing V3D 4.2 driver

The row in `docs/Hardware/DriverArchitecture.md` marks `Broadcom/V3d*` as an existing driver for V3D 4.2. What it has and what it lacks
against the document (it stays where it is; changes it would need are integration requests, and the unit does not include it where the
document says otherwise):

| Existing file | What it does | Gaps against the document |
|---|---|---|
| `V3dRegisters.hpp` | Hand-written 4.x offsets | No 7.1 offsets (TFU 0x7xx, CSD 0x930.., GMP in the hub), no SMS/GCA/bridge; PTE page-number mask 27:0 where 9.2 gives 23:0 with 27:24 zero; the unit uses its own generated header |
| `V3dGpu.hpp/.cpp` | Identify, init, polled bin/render on `MmioRegion` | 4.x only; no TFU, CSD, interrupts, OOM through interrupts, hang detection, reset, suspend/resume, SMS; not on `IRegisterSpace`, so not testable with the shared models; enables "the L2 cache", which section 5.7 says supported parts do not have |
| `V3dPageTable.hpp/.cpp` | Flat PTE array | 28-bit frame mask (9.2: 24 bits, 36-bit limit); no big/super pages; replaced in the unit by `Vc6V3dAddressSpace` on `PageTableBuilder` |
| `V3dGpuMemory.hpp/.cpp` | Memory through the VideoCore 0xC0000000 alias with the MMU off | The document's V3D always translates through its MMU (section 9); not usable by the unit |
| `V3dControlList`, `V3dPackets.inc` | Packet builder from a generated table | Generated from Mesa directly (`scripts/gen_v3d_packets.py`), 4.2 only; the unit generates 4.2 and 7.1 from the Packets companion (item 31) |
| `V3dQpu`, `V3dShaders`, `V3dTgsiCompiler` | 4.2 QPU encoder of 14 add and 2 mul operations, the built-in coloured-vertex programs, and a TGSI subset compiler | 4.2 only (no 7.1 encoding: no accumulators, add-ALU SFU, four raddr fields); no decoder or validator of the companion's restrictions (the builder places nops by hand); no integer, comparison, SFU beyond recip, texture or discard operations; IF not nested and only on a temporary; one fragment input (GENERIC[0], smooth) and one colour output; no flat varyings, no point size, no explicit depth, no multiple render targets; not behind `gpu::IShaderBackend`. The unit's `Vc6V3dQpu` and `Vc6V3dShaderCompiler` (item 37) cover these for 4.2 and 7.1 |
| `V3dFrame` | One frame's BCL prefix/epilogue and RCL for 4.2, raster load/store of one 32-bit colour target and a float depth | 4.2 only; tile size fixed at 64 x 64 (one 32-bpp target, no MSAA) where 11.2 chooses it from the targets, bpp and samples; no supertile configuration within the 256 limits, no GFXH-1742 dummy tiles, no GFXH-1461/1689/1918 rules, no UIF/UB-linear targets, no multiple render targets or layers; the unit's `Vc6V3dTiles`/`Vc6V3dControlLists` (items 32-33) cover these for 4.2 and 7.1 |
| `V3dDraw` | Per-draw state packets, shader state record and attribute records for 4.2 | 4.2 only; all varyings smooth; no VPM segment sizing or VCM cache size (GFXH-1744), no GFXH-930 attribute workaround beyond the defaults block, no geometry-shader prefix, no 7.1 records or Draw Index record; the unit's `Vc6V3dShaderState` and `BinningListBuilder` (items 33-34) cover these |
| `V3dRenderer` | Lays out one frame's lists and memory in a block and runs bin then render, polling | Polled on `V3dGpu` (no fences, interrupts, overflow memory through OUTOMEM, hang recovery); one frame at a time; the unit's `Vc6V3dDevice` queues (items 22-27) replace it |
| `V3dSelfTest` | A clear-and-triangle check on real hardware through the built-in QPU programs | Not a driver part: a boot check for 4.2 on the existing stack; the unit's equivalent is Vc6V3dGraphicsDeviceTest's triangle pass (on the models; nothing has run on hardware) |
| `Graphics/Graphics3D/V3d` | `V3dGraphicsDevice`: `IGraphicsDevice` on the existing 4.2 stack (one render pass per frame, polled) | 4.2 only, on `V3dGpu` and the VideoCore memory alias (no MMU, no fences, no interrupts); triangle lists only; fixed vertex layout (float3 + float4); the built-in shaders or `V3dTgsiCompiler`'s subset; B8G8R8A8/R8G8B8A8 colour and an optional D32Float depth of the same size only; 64 x 64 tiles; viewport inside the image. Not reusable by the unit as it stands: the unit's `Vc6V3dGraphicsDevice` (item 38) is built on `Vc6V3dDevice`, `Vc6V3dControlLists`, `Vc6V3dShaderState` and `Vc6V3dShaderBackend` instead, for 4.2 and 7.1 |

## Never run on hardware

Nothing has been tried on a Raspberry Pi 4 or 5 or a set-top-box chip. There is no QEMU machine with V3D and no `qemu-system-aarch64` on
this host. The unit registers itself (`register:` line) but is not in `Units.list` yet, so no kernel image reaches it.

## Open gaps

| Gap | Cause |
|---|---|
| V3D 3.3 and 4.1 control-list and QPU encodings | Not in the document (section 19: removed from Mesa in 2024); the kernel side (registers, reset, interrupts) is implemented for them |
| VPM size unit | Section 19: Linux says 1 KiB, Mesa 8 KiB; the unit follows Mesa (`vpm_bytes()`), unverified on hardware |
| GMP protection table | Section 19: format not documented; the GMP is left in its reset state, only STOP_REQ is used |
| UIFCFG layout and whether 0x004 is UIFCFG on 7.1 | Section 19 |
| Counter descriptions for PERFMON_GET_COUNTER | The Tables companion gives category and name only; the description strings Linux returns are not in the document |
| ASB identity check window | The document says the ASB block's identity register at 0x20 "must read 0x62726467 before it is used", but the V3D bridge registers are in the 0x20-byte `rpivid_asb` window; the unit reads BRDG_ID from the `asb` window (0x24 bytes), and skips the check when the PM node has no `asb` window |
| GRAFX parent on BCM2712 | Section 15.1: whether PM 0x10c controls the BCM2712 GRAFX island is unverified; the unit runs the switch as Linux does, and switches the parent off again only if it switched it on |
| Model independence | `tests/FakeVc6V3dHardware.hpp`, `tests/FakeVc6V3dPm.hpp` and `tests/FakeVc6V3dGpu.hpp` were written by the same agent as the driver, from the document's tables (their numbers are typed from the document, not taken from the generated header); a model written by another reader is still to do |
| Level-1 page rule, 3D slice step, UIF pad input (9.5) | The document leaves open which sizes they use; Mesa's `v3d_resource.c` was consulted for these three facts only (no code taken): the level-1 4 KiB rule uses the aligned and padded width and height and rounds the slice total; in a 3D image each level steps by its own slice size; the pad rule takes the height after alignment to UIF blocks. Unverified on hardware |
| 7.1 render-target base (11.2) | The document gives base += th * stride / 8 without a unit; the unit follows the formula as written |
| Supertile growth order (11.2) | The document states the limits (256 supertiles, each dimension under 256) but not the order in which the supertile grows; the unit grows the width first, then alternates |
| Supergroup shared-memory limit (11.7) | No value in the document; `choose_workgroups_per_supergroup` takes it from the caller |
| Job failure propagation (10.1) | The document does not say which dependencies carry failure; the unit propagates only through its own links (bin to render, a job to the cache clean after it); user waits order without failing |
| Perfmon barrier (10.1) | Built from dependencies: a job with its own monitor waits for the last fence of every queue, later jobs wait for it; the global monitor is captured at every job end and keeps counting |
| Overflow block lifetime (10.3) | Kept until the render queue passes the bin job's render fence; OUTOMEM is handled before FLDONE in one service pass; a refused block leaves the binner waiting until the hang check resets it |
| Hang progress (10.7) | Compared against the values read at the job's start and rearmed on change; the TFU has no progress register and is reset after 500 ms |
| Reset without a reset line or bridge | A 4.2 or 7.1 node without `resets` cannot be reset; a hang there marks the device lost (`failed_step` "no reset") |
| `measure_clock` holds the device lock for its one second | 15.5 needs the counters undisturbed; jobs queue meanwhile |
| TFU constant-colour fill (11.8) | The document names the CCOL registers and SUPPORTS_TFU_CCOL but gives no offsets or bit layout; `tfu_registers` returns `Unsupported` for a constant-colour input on 7.1 (and `BadInput` on 4.2, which has none), and the capability is not offered |
| TFU 4.2 sand stride (11.8) | The document gives the IIS stride rule for 7.1 sand input only; the unit applies the same rule (multiple of 8, at most 0x7fff, 1 KiB address) to the 4.2 sand-128/256 formats |
| TFU 4.2 IOA address alignment | IOA carries the output format in bits 5:3 and DIMTW in bit 0; the unit requires a 64-byte aligned output address so that these bits are free (inferred, not stated) |
| f187 rounding (Packets) | The document says the field holds the top 16 bits of a float32; the encoder truncates (no rounding) |
| Strict validation (Packets) | `check_layout`/`check_control_list` reject non-zero bits outside every field and enumeration values the document does not list; the hardware's behaviour for those is not documented, so the validator is stricter than the GPU may be |
| Mailbox shared with Vc4Display (R1) | The unit opens the `brcm,bcm2835-mbox` registers for its own `VcMailbox`, as Vc4Display does; the two do not share a lock, so a clock change during a display mailbox call can interleave transactions. Runtime suspend switches the clock after 50 ms idle, which makes this likely under load. The fix is integration request R1; until then a lent `services.resources` avoids it |
| BCM2711 firmware clock in host tests | The BCM2711 message buffer must lie in the low 1 GiB for the firmware; the host arena cannot provide that, so the BCM2711 tests run without a mailbox node (the clock left to the firmware); the mailbox clock path is run on BCM2712 only |
| HVS reading UIF XOR | Section 12 names the UIF modifier for level 0 but not whether the HVS reads a level 0 that step 4 lays out as UIF XOR (padded height a multiple of 32 block rows); `SharedImage::tiling` says which it is, and the display side must decide |
| Set InstanceID placement (Packets, 11.4) | The Packets companion marks Set InstanceID as a binning-list packet; 11.4 puts it in the generic tile list. The builder emits it there and the validator accepts it in either list |
| 7.1 depth-only render target 0 (11.4) | The document asks for render target 0 configured as "invalid" when only depth is rendered, but the invalid type/clamp value (32) does not fit the 5-bit field; the builder writes type k8 with a 32-bpp stride as the placeholder. Unverified on hardware |
| Viewport Offset fine/coarse split (11.3) | The document gives the fields but not when to use the coarse part; the builder uses it only for a negative centre or one at or above 2^22 fine units |
| Index Buffer Setup offset unit, attribute vector size 4 (11.3, 11.5) | The offset is taken in bytes (unit not documented); a 4-component attribute is stored as 0 in the 2-bit size field (inferred) |
| 4.2 VPM input size (11.6) | Read literally as input size 1 with separate segments when the stage is not shared; unverified |
| Geometry shader VPM sizing and tessellation records (11.5, 11.6) | The document gives no sizing formula for the geometry stage and no order for the tessellation records: the caller supplies the Geometry Shader Params, and tessellation is not offered |
| Partial depth/stencil clear (11.4) | A clear of one aspect while the other is loaded drops the early clear on every version (GFXH-1461 gives no tile sequence beyond that); depth-buffer-disable is set when there is no depth/stencil target; Part3 "Raster Row Stride or Image Height" is left 0; the primitive-counts operation is the caller's |
| CPU jobs (17.4) | The time of a timestamp query is the kernel time source in ns (microsecond resolution); a performance query whose monitor was destroyed after submission is skipped; buffers are named by pointer and must outlive the job (the uAPI layer holds references until the submission's fence); a reset of a running monitor reads its registers, so the device is powered at that point |
| uAPI facts taken from the Linux driver (17) | Section 17 leaves these open; `drivers/gpu/drm/v3d/v3d_submit.c`, `v3d_bo.c`, `v3d_drv.c` and `v3d_perfmon.c` were consulted for them (no code taken): a plain unknown `out_sync` is -ENOENT (a multisync out-sync -EINVAL); an in-sync syncobj that holds no fence is -EINVAL (drm_syncobj_find_fence); the `point` of `drm_v3d_sem` is ignored; an unknown query syncobj is -ENOENT; a SUBMIT_TFU/CSD/CPU `flags` with EXTENSION set accepts other bits; the global-monitor check (-EAGAIN) comes before the lookup (-ENOENT); the multisync in-syncs of a CL go to the bin job only if there is one; the CPU job's buffer counts and its bounds rules (`v3d_cpu_job_bounds_check`); the indirect CSD's inner submission uses its plain `in_sync` and needs at least one buffer, and its `perfmon_id` is not attached; WAIT_BO with an unknown handle is -EINVAL and writes the remaining time back whatever the result; GET_COUNTER with no counters is -EOPNOTSUPP; monitor ids in performance queries are not checked at submission and an unknown one is skipped |
| uAPI differences from Linux | SUPPORTS_TFU reports HUB_IDENT1.WITH_TFU (Linux always 1; a TFU submission on a part without a TFU fails); a submission that finds a device queue full (kQueueDepth jobs) or the device in system sleep is retried every millisecond for up to 30 s, holding the file (Linux queues without limit); monitor ids are the device's, unique across files (Linux numbers per file); a performance query with more than kMaxQueryPerfmons (4) monitors per query is -EINVAL, and a copy with `ncounters` 0 is -EINVAL (the device's limits); a copy query's availability is taken from its syncobj when the job is submitted, not when it runs (the same result while the CPU queue runs in order, but a syncobj replaced by a later GPU submission before the copy runs is not seen); timestamp and reset syncobjs are set at submission, not when the CPU job runs; a CREATE_BO of size 0 is -EINVAL; the device refuses control lists, tile memory or tile state that are not mapped (-EINVAL) where Linux lets the MMU fault; no sync-file or dma-buf fd handling (the front end's, R2); the TFU constant colour of Mesa's newer header (17.2) is not offered |
| uAPI not tested | WAIT_BO's -EAGAIN (a wait ending early with time left) cannot happen with the device's exact waits; no Mesa run, since no DRM front end exists (R2) |
| QPU facts taken from Mesa (Qpu companion) | The companion leaves these open; Mesa's `broadcom/compiler` (`nir_to_vir.c`, `v3d_nir_lower_io.c`, `qpu_instr.h`) was consulted for them only (no code taken): the flags that fcmp pushes (N: a < b, Z: a == b, C: a <= b), the C flag of sub (unsigned borrow) and of min (signed a > b); the operand order of stvpmv (index, value); the SFU functions (exp and log base 2, sin of pi * x for x in [-0.5, 0.5]); the VPM order of the system values (instance ID, then vertex ID, then the attributes); a smooth varying as ldvary * W + C, a flat one as C; revf 0 front, 1 back; the fragment payload registers (4.2: W rf0, centroid W rf1, Z rf2; 7.1: W rf3); the float16 TLB specifier with the half-swap bit (the default 0xff for render target 0); the screen-coordinate rounding of 11.6 (4.2 floor then ftoiz, 7.1 ftoin). The QPU model `tests/FakeVc6V3dQpu.hpp` follows the same reading, so these are unverified on hardware |
| umul24_rtop0, 7.1 vfsub/vfcmp modifiers, ldvpm _out on 7.1 (Qpu companion) | umul24_rtop0 shares opcode 3 with umul24 and the companion gives no field that selects it: `encode` refuses it (BadOp) and `decode` gives umul24. The 7.1 vfsub (112-119) and vfcmp (208-215) rows list opcode ranges without saying what the offset selects: they are encoded with the offset given raw (`AddAlu::raw`) and no modifiers; vfadd/vfmin/vfmax take the A operand's float16 unpack as the offset, as the 4.2 vfmin rows (176-180) do (inferred). 7.1 lists only the `_in` variants of ldvpmv/ldvpmd/ldvpmg: the `_out` ones are refused on 7.1 |
| Shader compiler scope | Programs run single-threaded (4-way-threadable bits clear) with predication in place of branches: correct but slower than Mesa's threaded code for TMU-heavy shaders; latencies are taken conservatively (ALU +1, signal loads +2, SFU +2, ldvary C +3) where the companion gives no exact numbers. Compute, geometry and tessellation programs are not compiled (`supports()` is false), since the TGSI dialect of `TgsiParse` has no such stages; TXB/TXL on a cube array is `Unsupported` (TGSI puts the layer and the LOD both in .w). The coordinate shader is the vertex program again with the coordinate outputs; it is not pruned of work the coordinates do not need |
| 3D device: Clockwise Primitives polarity | The Packets companion names the Cfg Bits field without saying which winding (in which y direction) it means; the device sets it when the pipeline's front face is `Clockwise` as seen on screen. Unverified on hardware: a wrong polarity swaps front and back culling |
| 3D device: Colour Write Masks polarity | The companion gives a 32-bit Mask with no meaning per bit; the device writes 4 bits per render target (bit 0 red) with a set bit disabling the channel (the reading of Mesa's `color_wmasks` users, no code taken). Unverified on hardware |
| 3D device: load/store Height field | The companion does not say whether Height in Load/Store Tile Buffer General is the image height or the padded one; the device gives the image height and the padded height in UIF blocks (or the raster stride) in Height in UB or Stride |
| 3D device: depth clipping on 4.2 | 4.2 has no Z Clipping Mode; it clips at the Clipper Z min/max the viewport packet sets. A pipeline with `depth_clip = false` is refused on 4.2 and on 7.1 uses Z Clipping Mode None with Z Clamp |
| 3D device: mip levels below the base | The TMU is given level 0's address and the image's Max Level; that it finds the smaller levels below it (9.5) is the document's layout rule, unverified on hardware |
| 3D device: four colour targets on 7.1 | 7.1's tile buffer has eight render targets, but Load Tile Buffer General names render targets 0-3 only, so a pass that must load a target beyond RT3 (a later part, or no clear) cannot be built; `limits.color_targets` is 4 on both versions |
| 3D device: line rasterization | Lines use the default Line Rasterization (diamond exit) and width 1.0; `LineMode::Aliased` is the only mode offered |
| 3D device: no AArch64 build | `graphics::IGraphicsDevice` and the structures it takes carry `float` members, and the AArch64 kernel is built with `-mgeneral-regs-only`; `Vc6V3dGraphicsDevice` is compiled only where floats are allowed (`VC6_V3D_GRAPHICS_DEVICE`, host builds), so the kernel image offers no `graphics_device()` until R4 |
| SMS mode, lock, SVP fields; MMU ADDR_CAP, SHOOT_DOWN, BYPASS, EXCEPTION bits; CT1QCFG MCDIS/ETSFLUSH; TFU SU/CRC; interrupt bits SPILLUSE, TRFB, PCTR, QPU, TFUF, MSO | Section 19: meanings unverified; generated as constants, never written |

## Integration requests

### R1: a shared VideoCore mailbox service
- File: `src/Hardware/Driver/DriverRegistry.hpp` (`DriverServices`), or a Support unit for `raspberrypi,firmware-clocks`
- Change: a `hardware::VcMailbox*` (or an `IResourceControl` for the firmware clocks) lent to units, serialized by one lock
- Why: the V3D clock is firmware clock 5 (sections 6, 8). Today the Vc4Display unit opens the `brcm,bcm2835-mbox` registers by itself; a
  second unit doing the same would interleave mailbox transactions.
- Without it: the unit builds its own mailbox the way Vc4Display does (item 7, done; see Open gaps); with `services.resources` lent, the clock goes
  through it instead.

### R2: a DRM-style front end for the V3D uAPI
- File: wherever the OS exposes GPU devices to user mode (none exists for render nodes)
- Change: route the ioctls of section 17.1 to the unit's in-kernel API (item 30)
- Why: section 17: Mesa's `v3d` and `v3dv` run unchanged against that interface.
- What exists (item 30): `Vc6V3dDrm` (one per started device, `kDriverName` "v3d") and `Vc6V3dFile::ioctl(nr, argument, user)` for the
  ioctls 0x00-0x0d; the front end supplies `IVc6V3dUserMemory` for the calling process, maps MMAP_BO offsets with `mmap_lookup`, and maps the
  DRM core's GEM_CLOSE, PRIME and SYNCOBJ_* ioctls onto `close_handle`, `lookup`/`import_buffer` and `syncobj_*`. Files and exported buffers
  must be gone before `Vc6V3dDevice::stop`.
- Without it: the unit's API is reached by host tests and by an in-kernel renderer only.

### R3: put the unit in the AArch64 kernel image
- File: `src/Hardware/Driver/Units.list`
- Change: add the line `src/Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII` after `src/Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display`
  (the unit `needs:` it), with `scripts/driver-unit-integrate.sh src/Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII --apply`
- Why: the manifest's sources and `register_vc6_v3d` reach a kernel only through that list; `TgsiParse.cpp` and `SoftFloat.cpp`, which the
  shader compiler uses, are already in `cmake/aarch64.cmake`
- Without it: no kernel image contains the unit; every part is covered by the host tests of the manifest.

### R4: a 3D device interface the AArch64 kernel can compile
- File: `src/Graphics/Graphics3D/IGraphicsDevice.hpp` (and the AArch64 flags in `cmake/aarch64.cmake`)
- Change: either allow floating point in the 3D layer of the AArch64 kernel (save the FP/SIMD registers on kernel entry for the threads that
  use it, as x86 does), or give the interface's float members (viewport, depth values, blend constants, LOD bias, clear colours) a fixed-point
  or bit-pattern form there
- Why: `Vc6V3dGraphicsDevice` needs the interface; today it is built only when `__aarch64__` is not defined, so the Raspberry Pi kernel image
  has the device and compiler but no `graphics_device()`
- Without it: the 3D device runs in host builds and tests only; the unit still builds and passes its check

### R5: let the render node use a unit's 3D device
- File: `src/Graphics/RenderNode` (`build_accelerated`)
- Change: a branch that takes `GpuNode::unit->graphics_device()` when a driver unit offers one, before the in-tree backends
- Why: driver units offer their `graphics::IGraphicsDevice` through `IDriverInstance::graphics_device()` (contract 4.3, 8.3); nothing in the
  render node asks for it yet
- Without it: the V3D 3D device is reached only by the unit's tests

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII --test Vc6V3dMmuTest
python3 -I src/Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/generate_registers.py   # after a change to the document's tables
python3 -I src/Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/generate_packets.py     # after a change to the Packets companion
python3 -I src/Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/generate_qpu.py         # after a change to the Qpu companion
```

| Test | What it proves against the models |
|---|---|
| Vc6V3dChipTest | Generated constants against values read off the document; compatibles and node parsing for all four chips; identification decode, checks and revision rules |
| Vc6V3dMmuTest | PTE format, the address space (page 0, placement, big and super pages, physical limit, every allocation failure), the exact bring-up and flush writes, both timeouts, a dead hub, fault decoding for 4.2 and 7.1 |
| Vc6V3dControlTest (threads) | Invariant state per version, exact interrupt-mask writes, cache invalidate and clean with GFXH-1897 (counted by the model) and every timeout, four threads interleaving, SMS sequences and timeouts, bridge reset per revision, GMP window per version, GCA |
| Vc6V3dPowerTest | The BCM2711 and BCM2712 domain sequences in exact order, the firmware-powered parent, every PM and ASB poll running out with the undo, the bridge identity, counting, reset as off-then-on, the clock's counting |
| Vc6V3dLayoutTest | Utile sizes, every tiling choice, hand-worked mip chains (the 9x9 chain, the level-1 page rule on 128x656), cube and 3D strides, the one-to-one address map over every level, tile allocation sizes and overflow, 4.2 and 7.1 tile sizes, supertiles at the limits, 7.1 render-target placement, clear-colour splits, CSD configurations and their errors |
| Vc6V3dDeviceTest | Start on all four chips and every start failure undone (bad config, power domain, clock, the firmware clock taken as running, SMS, identity, MMU, allocation failure at every index); buffers (zero-filled, flush after change, none while off); the exact bin/render, TFU (4.2 with and without USECOEF, 7.1) and CSD (CFG7 = 0 on 7.1, zero workgroups) start writes; submission errors (mapping with the CLE read-ahead, fences, queue full, stop failing queued jobs); overflow memory (BPOA then BPOS, kept until the render job, late OOM, refused block); hangs on all four chips with the other job resubmitted, progress that is not a hang, a failed reset losing the device; autosuspend after 50 ms, resume by the next job, the 7.1 SMS refusal with rollback, system sleep; polling without lines, the shared BCM2711 line, the MMU fault record; perfmon rules of 17.4, counter descriptions, measure_clock. The model checks MMU programming, cache invalidation, register completeness and no access while powered off |
| Vc6V3dPacketTest | Table facts against the companion; golden bytes worked by hand (Store Tile Buffer General, 7.1 Tile Binning Mode, 4.2 Rendering Mode Common, point size, f187 depth offset, branch); every encode error; a random round trip of every layout on both versions; a sample rendering list with every truncated prefix and every single-bit flip (flips outside all fields rejected, accepted flips re-check); sub-id, version and list rules; the Writer's short buffer |
| Vc6V3dTfuTest | Hand-worked register words for 4.2 and 7.1 (raster, LT to UIF XOR, UIF to UB-linear, 8- and 10-bit sand, mip counts, coefficients), every refusal, checked against `layout_image` |
| Vc6V3dScanoutTest | The UIF modifier value; 1080p and 256x256 (no-XOR and XOR), small and mipmapped shared images, raster; every refusal |
| Vc6V3dRegistrationTest | The registry entry and compatible matching; the firmware clock against the mailbox model (tags, refusal, unknown clock, a clock that stays on, silence with the 1 s timeout, rate bounds); BCM2712 with its own PM block and the mailbox clock through `DriverHost` (start, status text, system suspend/resume, stop with every line detached); the mailbox silent, refusing, or without clock 5 (start undone); no mailbox or clock provider; BCM2711 with a lent resource control and with its own PM block and ASB bridges; `shader_backend()` named "V3D 7.1 QPU" / "V3D 4.2 QPU" and `graphics_device()` offered when started, both null on 3.3; 3.3 and 4.1 left to the board; missing PM node, windows, time source, core window, wrong silicon; allocation failure at every index on 7.1 and 4.2 with nothing left allocated or powered |
| Vc6V3dShaderStateTest | Hand-worked VPM configurations for 4.2 and 7.1 (shared and separate, GFXH-1744 VCM clamp), the GFXH-930/1602 dummy attribute, default attributes, golden bytes of the 4.2 and 7.1 GL records, the Draw Index record and an attribute record, the geometry prefix, every refusal and every short buffer |
| Vc6V3dControlListTest | The float helpers against the host's float over 200,000 values; golden bytes of the 4.2 and 7.1 binning prefix; state caching and keyed state; viewport rules (negative centre, 7.1 no-guardband switching); varyings; transform-feedback specs and GFXH-1559; the epilogue; the 4.2 and 7.1 rendering list walked packet by packet (dummy tiles, layers, scissor, double buffer, depth rules, GFXH-1461/1918, Part3 pad); every refusal and every short buffer |
| Vc6V3dUapiTest | The ioctl entry (zero-extension, truncation, authentication), every GET_PARAM, buffers and handles, WAIT_BO, SUBMIT_CL/TFU/CSD/CPU with implicit waits, multisync, CPU-job extensions, syncobjs, perfmon ownership, reset counters, a full queue; every single-bit flip and every truncation of valid GET_PARAM, CREATE_BO, GET_BO_OFFSET, MMAP_BO, WAIT_BO, SUBMIT_CL, SUBMIT_TFU and SUBMIT_CSD arguments and of a multisync extension in user memory (each returns 0 or an errno, the valid argument still works afterwards) on 4.2 and 7.1 |
| Vc6V3dCpuJobTest | Indirect CSD on 4.2, 7.1 before and from revision 6 (CFG0-2, CFG4 minus one or not, the uniform words, a zero count without hardware access, a count above 65535 failing the CSD job, the order behind a CSD job); timestamp query, reset and copy (64/32-bit, partial, availability, the GPU left off); performance query copy (element m*32+j, partial, availability) and reset; every refusal; 3.3 without CSD |
| Vc6V3dQpuTest | Golden words worked by hand (4.2 and 7.1 nops, thrsw, fadd with registers and with a small immediate, a branch); every cond-field value unpacked and packed back, the combinations that cannot be encoded; every signal value of both versions and the reserved ones; a sweep of every add and mul opcode/selector pair (decode, encode, decode, compare) reaching every operation of both tables; the modifier encodings (fmul pack/unpack, the 4.2 one-operand float alias opcodes, 7.1 selectors, 4.2 mul fmov, fmin/fmax and faddnf by operand order, stvpm by waddr); every refusal; each validator rule broken by a small program; 200,000 random words and bit flips of valid ones: whatever decodes encodes back to an equivalent instruction |
| Vc6V3dShaderCompilerTest | On the QPU model (its own bit-field decoding; latencies, uniform stream, VPM, varyings, TMU and TLB modelled): 56 float and 27 integer TGSI programs per version compared lane by lane with the host's arithmetic, each with its coordinate shader; nested IF/ELSE and UIF predication; the VPM layout with point size, instance and vertex IDs and sorted varyings; fragment programs with smooth and flat varyings, position and face, explicit depth, float16 and float32 render targets, FS_COLOR0_WRITES_ALL_CBUFS, KILL_IF and KILL inside UIF (sample mask), five texture lookups (P0/P1/P2 words, tmut/tmur/tmui/tmub, tmus/tmuscm); the metadata words; every refusal (revision, stage, parse error with its line, no position, cube-array TXB, unbalanced IF, code limit, register pressure) and an allocation failure at every step; the model's own checks (an SFU read too early, uniforms running out, no thread end) |
| Vc6V3dGraphicsDeviceTest | On 4.2 and 7.1: DeviceInfo, features and limits; no device before the core starts or with a compiler of another version; buffers (alignment, map, partial clean, read back, refused usage); images in both colour formats checked word by word at the `block_offset` addresses, write_rect bounds, every mip level written and read, depth images without pixel access, eleven refused descriptions; modules (bad TGSI, wrong stage, no text) and pipelines (refused formats, duplicate locations, slots, target counts, stencil, depth bias, fill mode, multisampling, logic ops, stream output, dual-source blend, two blend constants, a geometry stage, swapped stages, 4.2 without depth clip, a varying the vertex shader does not write, allocation failure); a triangle pass: the bin and render jobs started at the lists the device built, both lists and the generic tile list checked packet by packet by the codec, Cfg Bits, clip window and draw fields, the RGBA8 clear word, the store address, format, RB swap and UIF height, no load; the shader and attribute records decoded and the vertex and fragment shaders run on the QPU model with the device's uniform streams (screen coordinates, Z, 1/W, varyings, TLB colour); passes without draws, with and without clears; indexed and instanced draws (index buffer setup, base vertex, instance count, a per-instance attribute moved to first_instance with its divisor and maximum index); depth, cull, front face, custom blend, write masks, blend constant, viewport and scissor in the binning list; a textured draw (texture and sampler state found through the TMU uniforms, the sampled value plus a pushed constant at the TLB); TFU mip generation; a pass split into parts that load what earlier parts stored; present through a display; failure paths (no recording, a foreign recording, draws outside passes, nested and unterminated passes, mismatched targets, no pipeline, no vertex buffer, buffer offsets past the end, index ranges, missing index buffer, unsupported topology and commands, a target sampled in its own pass, an unbound unit, a hung render job then recovery, destroyed objects, allocation failure) |
| Vc6V3dDeviceThreadTest | Four submitting threads (bin/render, cache cleans, a TFU job waiting on a bin fence, a monitor), a buffer thread and a statistics/poll thread against the interrupt work and housekeeping threads, on 4.2 and 7.1 |

Vc6V3dControlTest, Vc6V3dDeviceThreadTest and Vc6V3dUapiThreadTest were also built with `-fsanitize=thread` (outside the check, with the
flags of `tests/run_host_tests.sh` minus ASan/UBSan, into `build/hosttmp/Vc6V3d/tsan`, run under `setarch -R`) and passed with no report
(review pass).

Last run of the unit check (wave 2, review pass, `--clean`; the uAPI bit-flip and truncation case added in that pass):

```
compile aarch64: ok (18 sources, 0 warnings)
test Vc6V3dChipTest: passed
test Vc6V3dMmuTest: passed
test Vc6V3dControlTest: passed
test Vc6V3dPowerTest: passed
test Vc6V3dLayoutTest: passed
test Vc6V3dDeviceTest: passed
test Vc6V3dDeviceThreadTest: passed
test Vc6V3dPacketTest: passed
test Vc6V3dTfuTest: passed
test Vc6V3dRegistrationTest: passed
test Vc6V3dScanoutTest: passed
test Vc6V3dShaderStateTest: passed
test Vc6V3dControlListTest: passed
test Vc6V3dCpuJobTest: passed
test Vc6V3dUapiTest: passed
test Vc6V3dUapiThreadTest: passed
test Vc6V3dQpuTest: passed
test Vc6V3dShaderCompilerTest: passed
test Vc6V3dGraphicsDeviceTest: passed
driver-unit-check: Vc6V3d passed
```
