# PowerVR Rogue GPU (Imagination): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue` (manifest `Driver.unit`, name `PvrRogue`, built for AArch64 and
RISC-V, the two architectures of the SoCs with a Rogue core) is written from
[docs/Hardware/Imagination/PowerVrRogue.md](../../Imagination/PowerVrRogue.md) and its companions. **It has never run on hardware.** It is
registered as `pvr-rogue` (`register: hardware::pvr_rogue::register_pvr_rogue`, kind `Gpu`) for the devicetree compatibles
`thead,th1520-gpu`, `img,img-rogue` and `img,img-axe`. Upward it offers `probe()` (identification) and, on Rogue cores, `shader_backend()`
(the USC compiler) and, on RISC-V and the host, `graphics_device()` (`PvrRogueGraphicsDevice`, contract 4.3: render passes that clear or keep
their colour contents, with unblended draws with up to 16 perspective-correct or flat varyings and up to 16 sampled 2D RGBA8 textures into RGBA8 targets and a depth target, multisampled or not, with resolves and image copies; see
the checklist for what it refuses and why). The
user-mode half of section 11 below it is written and tested: the control streams,
the PPP state block, the render-target sizing, the PDS instruction encoder with its programs, the USC instruction-group encoder, the USC shader
backend for ALU programs (TGSI to USC, `PvrRogueShaderBackend`), the end-of-tile USC program, the kernel-stream writer and the register state of a render pass (geometry and
fragment command streams, PBE words; `PvrRogueRenderState`); conditional execution (IF / UIF / ELSE / ENDIF) and texture sampling (TEX / TXB / TXL
through SMP) and the fragment position are translated too; KILL and the face input are open gaps (facts missing from the document). The device instance brings the core up, keeps
its firmware running, powers it down when idle and recovers it. User VM contexts, client CCBs, contexts with their timelines, the kernel
streams, free lists (answered on the FWCCB by the device), HWRT data sets, job submission (fences, job commands, updates, KICK and the
combined kick), the device's object list (hard-reset steps 4 and 8, CLEANUP retried from the housekeeping, jobs holding the core powered)
and the DEV_QUERY equivalents exist and are tested (checklist below). What exists: the generated register map and firmware-interface layouts, identification,
the firmware file and device information, the loaders and boot data of all three firmware processors, the image objects with their saved
copies, the GPU MMU, the firmware heap and the kernel VM context, the start and stop sequences, the init structures, the kernel and firmware
CCBs, the MMU flush with its recovery, the interrupt sources with the deferred work, the bus resources, runtime PM with the POW handshakes,
system suspend and resume, the watchdog, soft and hard reset and the lost device, and the firmware services Linux leaves unused
(`PowerVrRogue.FirmwareServices.md`: on-demand partial-render buffers, SLC flush, register-configuration lists, time correlation, the core clock
change, the multicore registers), each tested against register, memory, firmware and board models written from the same document. On AArch64 and RISC-V the kernel has no firmware source yet (no file system), so `start()` fails
there with `no firmware: powervr/rogue_<B.V.N.C>_v1.fw` after reading the BVNC, and leaves the core powered off.
For Volcanic cores (`PowerVrRogue.Volcanic.md`) the generated register map and core tables, identification, the firmware file names, the register
copies, RGXStart and RGXStop, the MMU page-size ranges and the interrupt and safety-event handling exist (`PvrRogueVolcanic`) and are tested
against a register model, and so are the DDK firmware interface layouts (`PvrRogueVolcanicFwif.hpp`) and the DDK firmware file
(`PvrRogueVolcanicFirmware`: header and compatibility checks, layout table, sub-heap placement, loading, RISC-V boot data), the init structures,
the KCCB protocol and the firmware runtime (`PvrRogueVolcanicFwInit`, `PvrRogueVolcanicFwProtocol`, `PvrRogueVolcanicFwRuntime`), and the device path
(`PvrRogueVolcanicDevice`, `PvrRogueVolcanicFwImage`): the registration hands a core whose CORE_ID is in the Volcanic tables to it, which loads the
firmware file, boots it, checks the compatibility block, serves interrupts and the FWCCB, powers the core down when idle and recovers it. A Volcanic
instance offers `probe()` only: the per-job command payloads of Volcanic are not public, so there is no submission path.

## Checklist

In bring-up order, from section 18 of the document and the sections it points to. `[x]` done and tested on the host, `[ ]` open,
`[gap]` cannot be done here (cause given).

### Identification and resources (sections 1, 4, 5)

- [x] Register map generated from `PowerVrRogue.Registers.md` (393 registers, 76 loose constants, 64-bit fields) by
      `generate_registers.py` into `PvrRogueRegisters.hpp`.
- [x] BVNC: packing, PBVNC read at 0x20, the older CORE_REVISION / CORE_ID form; the supported list (33.15.11.3, 36.52.104.182,
      36.53.104.796); firmware file name `powervr/rogue_B.V.N.C_v1.fw`.
- [x] Device-tree match (`thead,th1520-gpu`, `img,img-rogue`, `img,img-axe`: the three strings the Linux driver matches; every SoC node of
      section 1 lists one of them after its SoC and core-model strings), register window 0 (at least 64 KiB), interrupt 0, clocks `core` /
      `sys` / `mem`, the reset line with the 1 us hold, power domains (none, one as named, a..e in order; more than five or wrong names
      refused) (`PvrRoguePower`); probe refuses a BVNC outside the supported list unless `experimental` is set (`PvrRogueDevice::start`).
- [x] Registration (`PvrRogueRegistration.cpp`: `DriverDescription`, the factory, `IDriverInstance` with start / stop / suspend / resume)
      and the status strings (`running: BVNC 36.53.104.796, RISC-V firmware 1.1, interrupts`, `no firmware: <file>`, `unsupported core:
      BVNC ...`, `no power: ... (<step>: <status>)`, `bad firmware: <file>: <rule>`, `device lost`, ...).

### Firmware file and device information (section 8)

- [x] File header in the last 4 KiB: info version 3, header length 48, at most 8 layout entries of 24 bytes, BVNC match,
      OPEN_SOURCE flag, major version 1; device-information size inside the file.
- [x] Layout table: types and ids checked, allocation size not zero and not wrapping, entry inside its object, object sizes per
      type, firmware address to object offset (`locate`).
- [x] Device-information block: four counts, BRN / ERN / feature masks, values per valued feature; unknown bits counted;
      missing values refused; output kept on failure.
- [x] The 71 features, 12 BRNs and 8 ERNs; firmware-processor choice (META, then MIPS, then RISC-V); CDM user-mode queue,
      FBCDC ZLS setup; the quirks and enhancements reported to user space (must-have first).
- [x] Runtime information of section 17 (common store partition and allocation sizes, max coefficients, CDM local memory,
      free-list minimum / maximum pages), negative results refused.

### Firmware images and boot data (section 8)

- [x] ELF32 loader (MIPS, RISC-V): PT_LOAD segments copied through the layout, zeroed up to `p_memsz`.
- [x] META LDR stream: LOADMEM (level-2 blocks), ZEROMEM (coremem data skipped), CONFIG (WRITE only), comments, START_THREADS
      ignored, LOADCORE / LOADMMREG refused, chain length bounded.
- [x] META boot-configuration list at code + 512: JTAG thread, segment 1, CONFIG writes, cache setup, terminators, coremem pair.
- [x] RISC-V boot data (0x28 bytes at the private-data entry).
- [x] MIPS boot data (stack, register base, four page-table pages, log2 page size, page count) and the MIPS firmware page table.
- [x] Image objects (`PvrRogueFwImage`, probe step 9): code at heap offset 0, the MIPS data object at `base_addr & (heap_size - 1)` of
      MIPS_PRIVATE_DATA, the coremem objects; contents built in saved copies, copied in, copied in again at a hard reset; the start
      configuration from them (RISC-V code / data GPU addresses, MIPS boot code / boot data / exception code physical addresses).

### Memory (sections 6, 9)

- [x] GPU MMU entries (PC 32-bit, PD and PT 64-bit), address space with map / unmap / translate, the MMUCACHE flags each change
      needs, every map failure (range, already mapped, memory running out) leaving nothing behind.
- [x] Heap table (GENERAL .. TRANSFER_FRAG) and heap lookup.
- [x] Firmware heap layout per processor (32 MiB META / RISC-V, 16 MiB MIPS with 1 MiB reserved, config area at the top 192 KiB),
      firmware addresses (cached / uncached per processor), GPU address of a heap offset.
- [x] Firmware heap allocator (`PvrRogueFirmwareHeap`: a `RangeAllocator` over the general part, fixed placements for the code
      object, the MIPS data object and the config area) and the kernel VM context mapping the firmware objects (MIPS: the MIPS page
      table); every firmware page PM/META protected, uncached objects with SLC bypass; MMUCACHE flags per change (full flush on MIPS).
- [x] User VM contexts (`PvrRogueVmContext`, `PvrRogueBuffer`): page tables, the firmware memory context, BO flags and their PTE bits
      (SLC bypass, PM/META protect, user-mappable), `VM_MAP` / `VM_UNMAP` validation against the heaps (RGNHDR only on BRN63142), the
      MMUCACHE flush through `IMmuFlusher` (the device), BO references held until the flush, a failed flush reported as `Lost`.

### Start and stop (sections 6, 7)

- [x] META slave port (read, write, core-register write with at most 1000 DREADY reads).
- [x] Start sequence for META, MIPS and RISC-V: soft-reset steps with fence reads, SYS_BUS_SECURE, SOFT_RESET2, PBE2 mask, SLC
      control, remap regions / MIPS wrapper and remaps (BRN63553), garten, AXI, catalogue bases, META slave boot.
- [x] DDK additions where the device information says they apply: SLC bypass for an 8 KiB SLC, safety events on ECC RAM cores,
      SLC_STATUS2 with four banks (switchable).
- [x] Stop sequence steps 1 to 7 with every poll's timeout and the LAYOUT_MARS / XT_TOP / XE memory variants.
- [x] Firmware interface header generated from `PowerVrRogue.FirmwareInterface.md` by `generate_fwif.py` (113 structures, 659
      members, `PvrRogueFwif.hpp`); the command, flag and init values of the prose in `PvrRogueFwProtocol.hpp`.
- [x] Init structures (`PvrRogueFwInit`): connection control, OSINIT and SYSINIT at config area + 0 / 64 / 128 KiB, SYSDATA, OSDATA,
      runtime config, power sync, HWR info, MMU sync, GPU utilisation, trace control and its two buffers, fault page; the hard-reset
      re-initialisation that keeps the trace objects.
- [x] KCCB (128 x 88 bytes, return slots, publication order, busy after 1 s and 10 tries), FWCCB (32 x 88 bytes) drain with the
      magic check; wait for `firmware_started` (5 s) (`PvrRogueFwRuntime`).

### Interrupts (section 14)

- [x] Firmware interrupt pending / clear (META `MSLVIRQSTATUS` = 0xFFFFFFFB, MIPS wrapper, RISC-V `IRQ_OS0` with read-back), safety
      events (bounded loop), the fast routine (`PvrRogueFwRuntime::on_interrupt`), the clear before the line is requested, the poll
      hook every wait calls (no line, no thread).
- [x] Deferred work (`driver::DeferredWork`, FWCCB drain: REQUEST_GPU_RESTART, CONTEXT_RESET_NOTIFICATION counted, the rest counted) and
      the line attach after the boot and the clear; detached whenever the core is unpowered or being reset; polled when `attach()` fails.
- [x] MMU cache flush command (`flush_mmu`: flags, sync word, 1 s), nothing sent before the firmware runs.
- [x] A failed flush leads to a hard reset and a second flush, whose failure loses the device (`PvrRogueDevice::flush_mmu`).

### Submission (section 10)

- [x] Client CCBs (`PvrRogueCccb`: 32 KiB ring, 40-byte headers, PADDING at the wrap, free space, half-ring job limit, nothing written
      on NoSpace), contexts (`PvrRogueContext`: render, compute, transfer; common contexts per DM, priorities, save areas, static state),
      the kernel streams (`PvrRogueStream`, tables generated by `generate_streams.py` from `PowerVrRogue.KernelStreams.md`: main and
      extension parts, valid masks, uAPI quirks, must-have masks).
- [x] Per-queue timelines and fences (`driver::FenceTimeline`, 32-bit firmware view, completion by signed difference; pending fences
      failed when a context is released).
- [x] Free lists (`PvrRogueFreeList`): validation, fill from the top, ready pages, firmware object, grow (FWCCB FREELIST_GROW answered
      by the device through `PvrRogueFreeListRegistry`), reconstruction (FREELISTS_RECONSTRUCTION, HWRT data reset), CLEANUP with the
      FWCCB drained between the two tries; HWRT data sets (`PvrRogueHwrtSet`): tiles, macrotiles, TE / ISP / PPP values, sample
      positions, TE_AA per ISP_SAMPLES_PER_PIXEL, the render-target arrays, the local list minimum, CLEANUP HWRTDATA.
- [x] Job submission (`PvrRogueJob`, `submit_jobs`): type against context, uAPI flags mapped to firmware flags (a table per type;
      PARTIAL_RENDER selects FRAG_PR), HWRT data set and index for geometry and fragment only, the command built from the stream with
      frame_num 0, the flags and hwrt_data_fw_addr; geometry/fragment pairing (same context, same RT data) with the fragment's wait on the
      geometry job, `partial_render_geom_frag_fence` = (geometry timeline, seqno - 1) and one COMBINED_GEOM_FRAG_KICK (no cleanup control
      for a paired FRAG_PR); FENCE_PR with the unsignalled dependencies on other queues (64 UFOs per command); the job command with both
      job references; the timeline UPDATE; a barrier; KICK with the common context, write offset, wrap mask and the HWRT data's
      cleanup_state. All jobs are checked and built, the queues locked in address order and the room for every job (padding included)
      checked before anything is written; a KICK the KCCB does not take takes its job back. Tested against the firmware model, which now
      runs the kicked client CCBs (fences wait, jobs recorded, updates written, the completion interrupt raised) (PvrRogueJobTest).
- [x] Cleanup commands with busy retry on destruction (`PvrRogueObjects`, through `PvrRogueDevice::destroy_*`): a destroyed context, HWRT
      set or free list waits until no job and no other object holds it, then the housekeeping sends CLEANUP; CLEANUP_BUSY (or a full
      KCCB) leaves it for the next run; a free list is cleaned while still in the registry (a pending grow is answered between its two
      tries) and only after every HWRT set holding it is gone; an unpowered core is powered for a CLEANUP that can go
      (PvrRogueDeviceTest, PvrRogueDeviceThreadTest).
- [x] Jobs through the device (`PvrRogueDevice::submit`): the core powered, the device's job IDs, each job's context, HWRT set and the
      contexts it waits on held until its sequence number signals (read on every firmware interrupt by the deferred work, and by the
      housekeeping); no autosuspend while a job is in flight.

### Power and recovery (section 15)

- [x] `POW` force-idle and off with the power-sync handshake and the DDK's `pow_state` checks (FORCED_IDLE refusals retried for 1 s,
      HOST_TIMEOUT after an unanswered power sync, OFF refused answered with CANCEL_FORCED_IDLE); runtime suspend after 50 ms when
      `pow_state` is IDLE and the KCCB empty; power-on with the boot wait and the watchdog; system suspend and resume.
- [x] Watchdog every 500 ms (stall count 2 makes a hard reset; HEALTH_CHECK when nothing waits, the DDK's rule); soft reset (on
      REQUEST_GPU_RESTART; a failed step becomes a hard reset); hard reset steps 1 to 9: completions read one last time after the stop,
      step 4 writes the free lists, every context (CCCBs empty, timelines at the last issued number) and HWRT set again, step 8 restarts
      the queues (contexts with jobs pending faulted, each pending fence failed); device lost (line off, power off, every fence failed,
      every later request fails).

### Upper interface (sections 11, 17)

- [x] Device queries (`PvrRogueQuery`): GPU_INFO (packed BVNC, phantoms), RUNTIME_INFO / QUIRKS / ENHANCEMENTS (from the device
      information), HEAP_INFO (RGNHDR sized only on BRN63142, the CPU page size) and STATIC_DATA_AREAS as `drm_pvr_obj_array` elements with
      the stride rules (PvrRogueQueryTest); the `IGpuProbe` offered through `probe()` (core model and BVNC as its name, no own memory, no
      sensor) (PvrRogueDeviceTest, registry path).
- [x] The shader-compiler interface (`shader_backend()`, contract 4.4): the instance of a started Rogue core offers its `PvrRogueShaderBackend`
      (name, stages, a program compiled through it); a Volcanic instance offers none, its USC instruction set not being in the document
      (PvrRogueDeviceTest and PvrRogueVolcanicDeviceTest, registry path).
- [x] The graphics-device interface, first part (`graphics_device()`, `PvrRogueGraphicsDevice`, contract 4.3; RISC-V and host only, since
      `IGraphicsDevice.hpp` has float members the AArch64 kernel cannot compile, as for the Mali CSF unit; the registration makes it on first use and
      drops it before the device stops) (PvrRogueGraphicsDeviceTest, 4 test groups at the time; 6 now):
      - set-up: a user VM context, the render context (STATIC_RENDER_CONTEXT stream with every value 0, see the open gaps), a free list
        (256 pages growing by 256 to 4096, PM-protected), the end-of-tile pixel_event PDS code (8 emit words) written once into the EOT static data
        area (PDS heap offset 128, checked to fit its 128 bytes), the EMITPIX programs for 1..4 targets in the USC heap, a 1 MiB general and a
        256 KiB PDS arena for the submits; nothing is placed below 64 KiB of a heap (the static data areas); GPU addresses come from one
        `RangeAllocator` per heap it maps into (GENERAL 4096 live mappings, PDS_CODE_DATA / USC_CODE / RGNHDR 1024 each), so the ranges of
        destroyed buffers, images, pipelines and HWRT memory are used again (reviewer pass: they were handed out by a bump pointer that never
        went back, so a program creating and destroying objects ran the heap out; test: more create / destroy rounds than mapping records,
        each at the first address, and a freed hole filled again); teardown destroys the firmware
        objects, polls until their CLEANUPs are answered, unmaps everything and destroys the VM context (live object count back to 0);
      - objects: buffers (vertex, index, GPU-only) as buffer objects in the GENERAL heap with a CPU copy that unmap / unmap_range / write copy into
        the 64 KiB pieces and read_back refreshes; B8G8R8A8Unorm and R8G8B8A8Unorm colour targets and D32Float depth targets (linear, one level,
        layer and sample, the depth image sized in whole ISP tiles) with read_pixels / write_pixels; TGSI vertex and fragment modules (compiled
        once to check them); pipelines (both programs compiled, the fragment one with `compile_for_targets` and U8888 targets, the code mapped in
        the USC heap; Float4 attributes from up to eight vertex buffers with strides, offsets, per-instance step rates; culling and winding by
        Mesa's table; depth test LessEqual and write; depth clip; a discarding program as PASSTYPE punch-through);
      - recording and submit: per draw a PPP state block (ISPCTL with the scissor enable, front ISPA with object type, pass type, depth compare
        and write, DBSC with the scissor index into the pass's scissor table, the pixel program's linked kick at STATE_PDS_SHADERBASE, its
        uniform upload at TEXUNICODEBASE / UNIFORMDATABASE with the sizes, one viewport, WCLAMP, OUTPUT_SEL vtxsize, the three VARYING words (0 without varyings: the varyings item below),
        PPP_CTRL), a PDS state update for the vertex program's shared registers (a DOUTD of the uniform words), the VDM state (vertex PDS
        program, output size, unified-store size, CAM size and instances per task from Mesa's table and the core's VDM_CAM_SIZE), the index
        list (16- and 32-bit indices, instances; the first vertex, base vertex and first instance folded into the attribute addresses); per pass
        the STREAM_TERMINATE, the FRAG stream (PBE words of each target, the ZLS of the depth target with load or clear, the background object
        = the clear program, the end-of-tile data with each target's PBE state words), the GEOM stream, and the pair submitted through
        `PvrRogueDevice::submit` (each pass after the previous pass's fragment job; the HWRT data set made for the pass size, made again for
        another size once the earlier jobs are done); submit_finish waits for the fragment fence while polling the device. The test decodes the
        VDM blocks, runs the vertex PDS program, the uniform uploads, the background upload and kick and the end-of-tile program in the PDS model
        and compares the PBE words, for one target and two.
- [x] The graphics-device interface, second part (wave 2 pass 1; PvrRogueGraphicsDeviceTest test_state / test_queries, PvrRogueShaderBackendTest
      test_vertex_formats):
      - every vertex format (kFeatureVertexFormats): `PvrRogueShaderBackend::compile_vertex` takes each input's `UscVertexFormat` and converts
        what the vertex PDS program fetched in a prologue (fields cut with AND / shifts, sign-extended with LSL + ASR; normalised values as the
        correctly rounded quotient c / (2^n - 1), computed as q = c * r then q + (c - q * d) * r, which a host search found exact for every 8-, 10-,
        16-bit and 2-bit value, snorm clamped at -1; half, 11- and 10-bit floats rebuilt bit for bit, denormals by a U2F times 2^(-14 - m), so no
        denormal operand is ever needed; integer formats as their integer bits); the missing components are literals (0, 0, 1 or the integer 1); the
        device fetches the format's whole dwords (`usc_vertex_format_dwords`) and checks the buffer bounds with the format's bytes; the host test
        compares all 53 formats over edge and random patterns, every 8-bit and a sweep of 16-bit values bit for bit with a host decoder, plus the
        refusals and bit flips of a converting program;
      - lines and points (kFeatureLines: VDM LINE_LIST / POINT_LIST, ISPA objtype LINE and SPRITE_01UV, pointlinewidth one pixel), fill modes
        (kFeature2RasterizerState Wireframe as LINE_FILLED_TRIANGLE, kFeature3PolygonModes Point as POINT_FILLED_TRIANGLE); every vertex program
        carries a point size of 1.0 in the UVS in place of its own PSIZE (points are one pixel without kFeature3PointSize), named by OUTPUT_SEL
        psprite_size_pres, as Mesa gives every vertex program one;
      - a fragment program writing its depth drawn with PASSTYPE DEPTH_FEEDBACK;
      - the stencil test (DeviceLimits::stencil): D32Float images with a stencil plane (one byte a pixel of the tile-aligned extent after the
        depth plane, ISP_STENCIL_LOAD_STORE_BASE, sls_stride, cleared to RenderPassBegin::clear_stencil_value or loaded, FRAG flag
        STENCIL_BUFFER), ISPA sref and ISPB (compare, the three operations, compare and write masks) for the front and the separate back state;
        one face's state when they agree, when one side is culled (back culled: the front state; front culled: the back state), and for lines
        and points (front faces); otherwise two-sided (ISPCTL two_sided, both ISPA and ISPB words, bpres), the hardware's front state being that
        of clockwise triangles (Mesa swaps them for a counter-clockwise front face);
      - depth bias (kFeature2RasterizerState DepthBias with the float unit): a per-pass table of {constant, slope, clamp} binary32 entries at
        ISP_DBIAS_BASE (entry 0 zero, a new entry when a draw's differs from the last), STATE_ISPDBSC dbindex, ISPCTL dbenable for filled and
        wireframe triangles only (lines and points are not biased); a normalised unit (`unorm_bits`) is refused (glPolygonOffset's state,
        DeviceLimits::depth_bias, is done in wave 2 pass 2, below): the device's images are float, and the hardware's integer unit (ISP_CTL dbias_is_int) goes with
        integer ZLS formats;
      - occlusion queries (kFeatureOcclusionQueries): any number open, nested or overlapping, begun inside or outside passes; each run of draws
        of a pass with the same set of open queries gets a visibility register (ISPCTL vistest, visreg), the pass's counters (u32 each, zeroed,
        16-byte aligned) in the VIS_TEST heap at ISP_OCLQRY_BASE, FRAG flag GET_VIS_RESULTS; when the fragment job is done the counters are read
        and each query's result is the sum of the registers it was open for (a query that saw no draw: 0); other query kinds, a slot begun twice
        and a query never ended are refused. The test plays the ISP's counts into the VIS_TEST memory between submit_start and submit_finish.
- [x] The graphics-device interface, vertex attributes at any byte address (wave 2 pass 2; PvrRogueGraphicsDeviceTest
      `test_unaligned_attributes` and `test_refusals`, PvrRoguePdsTest): attribute offsets, strides (below 65536) and vertex-buffer bind offsets
      need not be multiples of 4. The vertex PDS program's DDMAD takes the element's byte address (`pds_build_vertex` no longer refuses an
      unaligned base) and fetches the format's whole dwords from it; the vertex program's conversion already cuts off the bytes past the
      format (the backend's format test feeds random bits there). Every buffer's mapping has `kGdFetchSlack` = 3 bytes past its end (zero), so
      the fetch of the last element of a page-sized buffer at an unaligned address reads mapped memory; the bounds check of plain draws still
      uses the buffer's own size. The PDS model reads dwords at any byte address (two dwords combined little-endian; a missing one is a memory
      fault). Tests: a Float3 at byte 1 and a Unorm8x2 at byte 13 of 15-byte elements bound at offset 1, the last element ending at the 4096-byte
      buffer's last byte, each of three vertices run in the model and compared byte for byte, one element further refused (BadDraw); PDS
      programs with addresses whose low bits are 1, 2 and 3 and strides 6, 3 and 10, per vertex and per instance with a divisor, against a
      byte-tagged memory; a fetch straddling into unmapped model memory faults. See the open gap "Graphics device: vertex fetch at byte addresses".
- [x] The graphics-device interface, glPolygonOffset's depth bias (DeviceLimits::depth_bias, wave 2 pass 2; PvrRogueGraphicsDeviceTest
      `test_state`, `test_refusals`): `GraphicsPipelineDesc::depth_bias_units` / `depth_bias_slope` / `depth_bias_modes` (bit 0 filled, 1 as
      lines, 2 as points). When the pipeline's fill mode is one the modes name and units or slope is not 0, its triangles get the table entry
      {units, slope, 0} (the smallest step of a D32Float image is the hardware's float unit 2^(e - 23), the unit the DepthBias path already
      uses; clamp 0 = no limit, as glPolygonOffset has none), dbenable, the entry's STATE_ISPDBSC dbindex; filled, line-filled and (for the
      point mode only) point-filled triangles; line and point primitives never. A DepthBias that is enabled takes precedence (as the Venus device
      does). Refused (StateRefused): mode bits past 2, a units or slope that is infinite or NaN. Tests: each mode against each fill mode and
      primitive kind, the table words, units and slope 0, the precedence, the refusals.
- [x] The graphics-device interface, multisampling, resolves and image copies (wave 2 pass 3; PvrRogueGraphicsDeviceTest `test_multisample`,
      `test_refusals`, `test_tables`; PvrRogueRenderStateTest `test_pbe_words`): kFeatureMultisample with DeviceInfo::sample_counts = 1, 2, 4 and,
      where the core's `max_multisample` (a new column of `PvrRogueUserQuirks.hpp`, generated from `PowerVrRogue.DeviceInfo.md`'s Features
      table) is 8, 8 samples. A multisampled pass makes its HWRT data set for its count (TE_AA, ISP_SAMPLES_PER_PIXEL doubling, PPP_MULTISAMPLECTL
      of the count's position set; made again when the count changes), writes ISP_AA (2X / 4X / 8X), runs its pixel programs per sample (DOUTU
      sample_rate FULL for the draws' kicks and the background clear; the end-of-tile program per pixel), sets PPP_CTRL prim_msaa (a primitive
      covering each pixel by its centre) for lines, points and the triangles of a pipeline without `multisample`, and sets PBE REG_WORD0
      `downscale` on every colour target: the PBE writes the average of each pixel's samples at the end of the tile into the image, whose memory is
      one pixel per pixel. `resolve_image` (ResolveMode::Average, colour) copies that memory into a single-sample image of the same format and
      size; `copy_image` copies a region between two colour images of one sample in the same format (`IImage::copies_from`), both by the CPU in
      their place among the commands, after waiting for the jobs before them (the transfer queue's TQ_3D job layout is not in the document). A
      multisampled depth (and stencil) image is cleared by its pass and never stored or loaded (store and load enables 0; its ZLS layout of several
      samples a pixel is not in the document). Refused: sample counts the core does not take or that are not powers of two (Unsupported), the
      centre sample pattern, sampled multisampled images, `read_pixels` / `write_pixels` of a multisampled image, passes mixing sample counts
      (BadPass), a pass that loads a multisampled depth or stencil plane (Unsupported), alpha to coverage (Unsupported: the program would write a
      coverage mask through ATST, whose state word is not in the document, as for KILL), depth resolves (kFeatureDepthResolve), the Min / Max /
      Sample0 modes (kFeatureResolveModes), layers (kFeature3MultisampleArrays), resolves and copies inside a pass (BadPass), and (BadCopy) images of
      another device, a single-sample source or a multisampled destination of a resolve, another size or format, the same image, levels or layers
      other than 0, regions outside either image. Tests: the info bits, the HWRT layout against `hwrt_layout` for 4 samples, ISP_AA, the PBE word's
      bit 56, the ZLS enables, prim_msaa for triangles with and without `multisample`, lines and points, the DOUTU sample rate of the kick and the
      background program run in the PDS model, the same pass at one sample (none of it), the resolve copying the averages the test plays into the
      multisampled image's memory, copies of regions (and an empty one) checked pixel by pixel, a resolve and a copy between two passes of one
      submit, and every refusal above; another core's counts against its table row. See the open gaps "Graphics device: multisampling" and
      "Graphics device: copies on the CPU".
- [x] The graphics-device interface, varyings (wave 2 pass 4; PvrRogueGraphicsDeviceTest `test_varyings`, PvrRoguePdsTest
      `test_coefficient_loading`, PvrRogueShaderBackendTest's flat-output block): DeviceLimits::varyings 16 (kGdVaryings, vec4 each) and
      kFeature3ProvokingVertexLast. A pipeline compiles its fragment program first and gives the inputs it reads flat (CONSTANT) to
      `compile_vertex`, which lays those outputs out after the interpolated ones (target word kFlatSlots); each fragment input is linked by TGSI
      semantic and index to the vertex output that writes it (none: StateRefused). Per draw the device builds a coefficient-loading PDS program
      (`pds_build_coefficient_loading`: one DOUTI per iteration, the 64-bit DOUT_FIELDS_DOUTI_SRC words in constants, ISSUE on the last, HALT)
      placed in the PDS heap, data first and code after its whole 16-byte units, and names it in STATE_PDS_VARYINGBASE with SIZEINFO1
      pds_varyingsize / usc_varyingsize; OUTPUT_SEL rhw_pres when any input is perspective-correct (then a W iteration into coefficient set 0,
      1D, Gouraud); STATE_VARYING0 f32_linear / f32_flat counts. An input is a 4D iteration from TSP offset 2 * (rhw + 4 * slot) into set
      1 + 4 * input (the backend's coefficient contract): Gouraud with perspective, or flat from the first vertex (FLAT_VERTEX0) and, with
      `provoking_last` or a `tgsi_gl` module, the last (FLAT_VERTEX2 for triangles, FLAT_VERTEX1 for lines, FLAT_VERTEX0 for points). Refused
      (Unsupported): any ShaderModuleDesc::interpolation word other than 0 (no perspective, centroid, sample: kFeature3InterpolationModes is not
      offered: the dialect's LINEAR is read as perspective-correct, as the declaration's default), more than 16 varyings. Tests: the DOUTI words by
      hand and through both DOUT forms in the PDS model, 32 iterations, the refusals of each field; in the device test the whole path in the
      models (a new TSP model, tests/FakePvrRogueTsp.hpp, turns the iterations and three vertices into plane coefficients): the vertex program
      run per vertex in the USC model, the draw's coefficient program in the PDS model, the fragment program at three points inside a triangle
      whose vertices have different w, compared with the host's perspective-correct value plus the flat value of the provoking vertex (first,
      then last), a perspective bit cleared giving another colour, lines and points with provoking_last, flat-only inputs without W, a pipeline
      without varyings (no VARYINGBASE, sizes 0), and the refusals. See the open gap "Graphics device: varyings".
- [x] The graphics-device interface, textures (wave 2 pass 5; PvrRogueGraphicsDeviceTest `test_texture_state`, `test_textures`,
      `test_refusals`; PvrRogueShaderBackendTest `test_texture_stride`, `test_texture_layout`): DeviceLimits::texture_units 16
      (`kGdTextureUnits`). Images with kImageSampled (alone or with kImageColorAttachment), R8G8B8A8Unorm or B8G8R8A8Unorm, one level, one
      layer, one sample. Every colour image now keeps its rows `kGdRowAlignPixels` = 2 pixels apart (`stride_pixels`): the PBE's line stride
      counts 2-pixel units, so a target of odd width had its rows written at another stride than read_pixels, copies and resolves read
      them (fixed with it: those, write_pixels and the PBE words use the stride; GdPassRecord::stride_pixels). `gd_texture_state` makes the
      eight words the backend's state block takes (usc_uniform order): IMAGE_WORD0 with TEXTYPE STRIDE, U8U8U8U8, the format's swizzle (B8G8R8A8:
      2, 1, 0, 3), width and height minus one; STRIDE_IMAGE_WORD1 with the stride minus one, num_mip_levels 1, texaddr; SAMPLER_WORD0 with
      POINT / LINEAR for both filters, mipfilter for a linear mip filter, REPEAT / CLAMP_TO_EDGE in u and v (CLAMP_TO_EDGE in w), min_lod /
      max_lod in 4.6 clamped to 0 .. 959, lod_bias as DADJUST 4095 + 256 * bias clamped to 0 .. 8191 (NaN: 0 and no bias); SAMPLER_WORD1 0.
      bind_texture (and bind_texture_view of the whole image as 2D) makes the words once; each draw checks that units 0 .. texture_count - 1
      are bound and none is a target of its pass (BadDraw), and its uniform block (the fragment program's shared registers, uploaded by the
      existing DOUTD program) carries them in the `ShaderUniform::Kind::Target` entries. Pipelines: the fragment program's SAMPs must lie below
      texture_count (StateRefused) and be declared 2D (the backend's new target word `kTextureTargets2D`; other kinds Unsupported); a vertex
      program that samples is Unsupported (the interface's units are the fragment stage's). Refused: mip levels (Unsupported: a linear image of
      several levels has no layout in the document, and Mesa keeps those twiddled), multisampled, depth and storage images as textures,
      MirrorRepeat / MirrorOnce / ClampToBorder (kFeatureAddressModes: the border-colour table's layout is not in the document), anisotropy
      (kFeature2SamplerState), separate filters, min / max reductions, unnormalised coordinates, views of other levels or layers. The TPU model
      (`tests/FakePvrRogueUsc.hpp`) reads TEXTYPE STRIDE (rows `stride` + 1 texels apart, one level; mip levels and short rows refused) and
      a second memory region. Tests: the words of `gd_texture_state` field by field, with every clamp and refusal; a 5x3 RGBA image with
      rows of six pixels in GPU memory, read and written back; the whole draw path in the models (vertex program, coefficient program, TSP,
      fragment program with the shared registers read from the draw's uniform block in GPU memory and the TPU reading the image memory the
      device wrote) at four points for nearest / linear and repeat / clamp, compared with the host's lookup (nearest bit for bit, linear within
      one unit); two units (RGBA nearest clamped, BGRA linear repeating) averaged; an odd-width image drawn by one pass and sampled by the next
      (PBE stride 6, its words in the second draw), sampling a target of the pass refused; unbound units, null images, unsampled images, a
      border sampler and a view of level 1 refused. See the open gaps "Texture memory layouts" and "Graphics device: textures".
- [x] The graphics-device interface, the fragment position and passes that keep their colour contents (wave 2 pass 6; PvrRogueShaderBackendTest
      `test_fragment_position` and the refusals, PvrRogueGraphicsDeviceTest `test_varyings` (position block), `test_load_contents`, `test_refusals`):
      - the backend translates a fragment program's IN[POSITION] (at most one; a second is a parse error): x and y moved from the special
        registers x_p (97) / y_p (100) in the prologue, z FITR'd (1D, without perspective) from a coefficient set after the varyings' (the new target
        word `kCoefficientZ` = 1 + 4 * slots), w FITR'd from the W set 0 (`kCoefficientW` = 0 then, even without a perspective varying); z and w only
        when a source swizzle names them; `kCoefficients` covers the sets read. The USC model reads x_p / y_p as the position it iterates at;
      - the device links them: OUTPUT_SEL rhw_pres when W is read, tsp_unclamped_z_pres when z is, the TSP vertex W first, then z, then the UVS
        from dword 4 (each varying's offset moved by the dwords before it), a W iteration {set 0, offset 0} and a z iteration {kCoefficientZ,
        offset 2 with W / 0 without}, both 1D Gouraud; the TSP model gained the unclamped z. Tests: the DOUTI words, OUTPUT_SEL, usc_varyingsize,
        and the fragment program at three points of a triangle with different w against the host's x, y, screen-linear z and 1 / w plus a
        perspective varying; x / y alone (no iteration, no WDF), w alone, z alone, bit flips and a cut program;
      - RenderPassBegin::clear_color false: the background object is a load program (one per target count, compiled on first use) that samples
        each colour target's own memory as a STRIDE texture (the words of `gd_texture_state`, nearest, clamped to the edge, LOD 0) at
        ((floor(x) + 0.5) / width, (floor(y) + 0.5) / height): the floor gives the pixel's texel whether x_p holds the pixel's centre (Mesa's
        reading) or its corner. Its shared registers (1 / width and 1 / height by the integer float division, the texture words, the literals) are a
        uniform block in the general arena DMAed by a DOUTD upload program named in PDS_BGRND0 / 1 / 3, the kick per pixel (per sample on a
        multisampled pass). The same program is every pass's partial-render resume (PDS_PR_BGRND words, empty before: a partial render would have
        kicked address 0). Refused (Unsupported): a multisampled pass that keeps its contents (its memory holds each pixel's average, not the
        samples). Tests: the record (background = resume program), the program's code in the USC heap, the upload run in the PDS model and every word
        of the block checked, the kick's DOUTU (USC offset, sample rate), the load program run in the USC model per pixel of a 13 x 5 R8G8B8A8 target
        (row stride 14) and a B8G8R8A8 one against what write_pixels put there, at the centre and the corner of each pixel (all 130 pixels each); a
        clearing pass's resume still loading; one target; a multisampled pass refused, its resume kicked per sample.
- [gap] Blending (kFeatureBlendState): how a fragment program reads the destination colour in the tile buffer is not in the
      document (UscSemantics names the `tiled_ld_comp*` / `tiled_st_comp*` special registers and the pixel output banks without saying what a read of
      them returns or when it is valid; there is no fixed-function blender in section 11). Refused (Unsupported, feature bit clear).
- [gap] Sized points (kFeature3PointSize, gl_PointCoord): the DOUTI `pointsprite` iteration's UV source and register layout are not in the
      document, and the shared TGSI dialect has no point-coordinate input (no `PCOORD` semantic in `gcn::TgsiSemantic`). Points are one pixel.
- [gap] Interpolation modes (kFeature3InterpolationModes: ShaderModuleDesc::interpolation words for no perspective and centroid): the FITR
      `iter_mode` field (pixel / sample / centroid) and the DOUTI perspective bit are in the document, but the interface does not say which input of a
      TGSI module entry i of `interpolation` names (no other TGSI device implements the words: Virgl, Venus and VirtioGpu refuse them too); the
      TGSI declarations' CONSTANT (flat) and PERSPECTIVE / LINEAR (perspective-correct) are honoured. Integration request R5.
- [gap] KILL / KILL_IF and alpha to coverage: both go through ATST, whose S2 state word is not laid out in the document (open gaps table).
- [gap] The face input (TGSI FACE): the document names face_orient / back_face (special register 44) without the value it holds.
- [gap] present(): scan-out is the SoC's display controller (TI DSS, T-Head DPU), not the GPU; section 11 has no display path. present()
      fails with `GdFailure::Unsupported`; the display units take the image through the display interface.
- [gap] The other optional features, each refused with its feature bit clear and recorded with its cause in the open gaps table: MirrorRepeat /
      MirrorOnce / ClampToBorder ("Texture memory layouts" row: the border-colour table layout), mipmapped and depth textures (twiddle order),
      more than four colour targets ("Render state: 8 output registers"), geometry and tessellation ("VDM tessellation and geometry state"),
      timestamp and statistics queries (below), compute (below), transform feedback (the xfb PDS programs, below).
- [gap] Compute (kFeatureCompute: create_compute_pipeline, kBufferStorage buffers, dispatch). The shared TGSI dialect every backend is handed
      (`AMD/Gcn/TgsiParse.hpp`, contract 4.4) has VERT and FRAG programs only: no COMP header, no BUFFER / MEMORY declarations, no LOAD / STORE /
      ATOM and no THREAD_ID / BLOCK_ID system values, so no compute program can reach the shader backend (integration request R4). The layers
      below are in place: compute contexts with their STATIC_COMPUTE_CONTEXT stream, the COMPUTE kernel stream, CDM KERNEL0..11 blocks, the
      compute PDS program, compute jobs through `PvrRogueDevice::submit`. Facts the document also lacks for the USC side: the packing of the
      LID_XYZ word the CDM preloads, and which LD / ST source holds the 64-bit address (Mesa would have to be consulted, as for the other
      readings).
- [gap] Timestamp queries (kFeatureTimestampQueries): the firmware's PRE_TIMESTAMP / POST_TIMESTAMP client-CCB commands (209, 217) are named
      in section 10 without their payload, and the uAPI of section 17 gives user space no way to ask for them (Linux builds those commands itself
      and never for user space; Mesa's Rogue driver reports `timestampValidBits` 0). A host-clock reading when the fence is seen would not be the
      time the GPU passed the query, so none is made.
- [gap] Statistics queries (kFeatureStatisticsQueries: vertices, primitives, shader invocations, predicates other than occlusion): the
      counters would come from HWPerf, whose per-event payloads and counter-block IDs the document does not describe (FirmwareServices section 7);
      `OcclusionPredicate` could be derived from the occlusion counters but belongs to the same feature bit, which then claims the others too.
- [x] User-mode side, kernel command streams (`PvrRogueStreamWriter`, the inverse of `process_stream`): values set by their firmware-structure
      member, the entries present on the core in table order at their natural alignment, `main_stream_len` at the end of the main entries, the
      extension headers of the uAPI quirk bits the core sends (BRN49927's TPU), a member with a main and an extension entry (FRAG
      isp_oclqry_stride), FRAG refused on BRN47217 cores (must-have bit outside the valid mask), u32 range, arrays in parts (PvrRogueStreamWriterTest:
      every stream kind on five cores written and read back through `process_stream` byte for byte, GEOM by hand, refusals, every allocation
      failing in turn).
- [x] User-mode side, render-pass register state (`PvrRogueRenderState`, section 11 "Geometry job registers" and "Fragment job registers"):
      the GEOM stream (VDM_CTRL_STREAM_BASE, TPU_BORDER_COLOUR_TABLE_VDM, PPP_CTRL wclampen and fixed_point_format, TE_PSG completeonterminate /
      region_stride / forcenewstate on BRN52942, VDM_CONTEXT_RESUME_TASK0_SIZE as a PDS_STATE0 usc_common_size, view_idx, TPU
      tag_cem_4k_face_packing on BRN49927); the FRAG stream (scissor, depth-bias and occlusion bases, ISP_ZLSCTL with the ZLS formats, extents in
      ISP tiles minus one, load / store and forced load / store, ZLOAD and STENCIL_LOAD bases, the PBE register words of up to eight linear colour
      targets, TPU_BORDER_COLOUR_TABLE_PDM, the background and partial-render background words BGRND0 / BGRND1 / BGRND3, the eight clear registers,
      USC_PIXEL_OUTPUT_CTRL width, ISP_BGOBJDEPTH in the depth format, ISP_BGOBJVALS, ISP_AA by sample count, ISP_CTL sample_pos /
      process_empty_tiles / dbias_is_int / skip_init_hdrs, EVENT_PIXEL_PDS_INFO / _DATA, view_idx, the ZLS / SLS strides, TPU on BRN49927); the PBE
      state words of the end-of-tile program; the user-mode quirk table `PvrRogueUserQuirks.hpp` generated by `generate_user_quirks.py` from
      `PowerVrRogue.DeviceInfo.md` (16 cores, 18 BRNs, 6 ERNs) (PvrRogueRenderStateTest: both streams read back through `process_stream` and
      compared with words worked out by hand, the PBE words, the quirk table, 30 refusals, every allocation failing in turn). Readings the
      document leaves open are in the open gaps ("Render state").
- [x] User-mode side, control-stream word layouts: `PvrRogueCsb.hpp` generated by `generate_csb.py` from every section of
      `PowerVrRogue.ControlStream.md` (vdm, cdm, ppp, pds, ipf, lls, texstate, pbestate, cr, kmd_stream: 184 word groups, 917 fields; split
      addresses such as the PBE address_low / address_high and the YUV plane-2 address as low and high parts), packed through `PvrRogueCsbPack.hpp`
      (width, MAX_SIZE, units, defaults, address alignment, the 40-bit range, the low / high halves of split addresses, fields across two
      dwords) (PvrRogueControlStreamTest, the texstate, pbestate, cr and kmd_stream fields by hand).
- [x] User-mode side, VDM control stream (`PvrRogueControlStream`): PPP_STATE0/1, PDS_STATE0..2, VDM_STATE0..5 (the words of the set
      presence bits only), INDEX_LIST0..9 (indexed, instanced with the count minus one, offset, start, indirect, split, patches,
      degenerate culling only on cores that have it), STREAM_LINK with and without return, STREAM_RETURN, STREAM_TERMINATE; the writer
      over a chain of GPU buffers (link to a new buffer when a block does not fit, the link plus the 64-byte guard reserved at every
      buffer's end and never written past, a failed allocation leaves the stream as it was) (PvrRogueControlStreamTest).
- [x] User-mode side, CDM control stream: KERNEL0..11 (direct with workgroup counts minus one, indirect, global offsets, workgroup sizes
      minus one, 32 instances as 0), its link and terminate, through the same writer (PvrRogueControlStreamTest, a random stream walked
      back through its links).
- [x] User-mode side, PPP state block (`PvrRoguePppState`): STATE_HEADER with every pres_* bit, the 18 groups in the document's order,
      view_port_count as count minus one, the 31-dword limit, ISPCTL requires the front ISPA; viewport transform words (a0, m0, a1, m1,
      a2, m2) and Mesa's WCLAMP, computed with integer binary32 arithmetic (`PvrRogueFloat`: add, sub, half, div, ratio, integer, one
      rounding to nearest even, denormals, infinities, NaNs) checked bit for bit against the host's float arithmetic (PvrRoguePppStateTest).
- [x] User-mode side, render-target sizing (`PvrRogueRenderTarget`): samples per axis, macrotiles, virtual heap table and render-target
      caches (BRN48545), tail-pointer cache with its stride, MMU list, macrotile array, region headers (stride and per-layer size), the
      CREATE_HWRT_DATASET `rgn_header_size`, and the six ISP merge values (ERN42307, not on ROGUEXE cores with 16-pixel tiles) bit for bit
      against float (PvrRogueRenderTargetTest).
- [x] User-mode side, PDS instruction set: `PvrRoguePdsIsa.hpp` generated by `generate_pds.py` from `PowerVrRogue.PdsIsa.md` (the seven
      operand classes, 31 enumerations, the packing table as 29 instruction forms: `dout` as the two-source form and the three-source DOUT_EXT
      form, `cmp` as register and immediate forms); `PvrRoguePds` encodes every form (ADD32/64, MAD, SFTLP32/64, CMP/CMPI, BRA, LIMM, IDIV,
      LD, ST, IDF, AA, POL, STM, STMP, STMC, WDF, LOCK, RELEASE, HALT, NOP, DDMAD, DOUT) with each operand checked against its class (bank,
      range, 64-bit operands on even registers) and each value against its field, nothing written on failure; the DOUTU, DOUTW, DOUTD and
      DDMAD source words (PvrRoguePdsTest: words by hand from the packing table, refusals, random ADD32/ADD64 operands run in the model).
- [x] User-mode side, PDS programs (`PvrRoguePdsBuilder`, `PdsProgram`): the data segment laid out by the builder (64-bit constants on even
      CONST registers, 32-bit ones filling the gaps), temporaries, the code-word limit, data and temp sizes in the 16-byte units of the
      state words, named slots of the data segment patched per use (`pds_patch`); kick_usc, pixel_event (the PBE words as DOUTW of 64-bit
      words to the common store, DOUTU with END, HALT), pixel_event_eor, compute (workgroup IDs from PTEMP WGID_X/Y/Z with an optional
      base workgroup added through ADD32, local IDs, workgroup counts), vertex (per attribute a DDMAD of base + index * stride, the index
      being the vertex index, the instance index, the instance index through IDIV by the divisor, or 0; strides by LIMM shared between
      attributes; vertex and instance index written out), the data-upload programs texture/uniform and descriptor (DOUTD DMA and DOUTW
      words, optional kick) and set_view_index; the last data write carries the last-issue flag. Each program is run in a PDS model
      (`tests/FakePvrRoguePds.hpp`, bit positions typed from the document) on both DOUT forms (PvrRoguePdsTest).
- [gap] PDS programs draw_indirect, pass-through (pt), fence and transform feedback (xfb_*): section 11 names them and gives no shape; they
      need facts the document does not state (the CDM fence PTEMP, what DOUTC does, what the IF0/IF1 predicates hold when a program starts,
      the stream-out buffer layout STM writes). Indirect draws and dispatches go through INDEX_LIST7/8 and CDM KERNEL6/7 instead, which
      are implemented; transform feedback is not offered.
- [gap] Bitwise-group and UMADD64 data paths: the document gives the bitwise phases' units and the field encodings but not which
      source feeds which unit, where a bitwise group's W0 comes from, which ASR variant is a plain arithmetic shift, or which feed-through
      gets UMADD64's high word. Taken from Mesa's pco mapping (pco_map.py, consulted, not copied) and used by the backend: phase 0 with
      every unit bypassed gives FT2 = S2; phase 1 without mska / mskb gives FT4 = FT2 op S3; phase 2 gives FT5 = FT4 shifted by S4; W0
      is FT5 with phase 2, else FT4 (bitwise groups carry no ISS); ASR_TWB is the arithmetic right shift (Mesa's ishr); UMADD64 computes
      S0 x S1 + (IS0 << 32 | S2) with the low word in FT0 and the high word in FTE. Not stated anywhere: the result of a shift count
      above 31 (the backend masks the count, as TGSI requires) and the meaning of ASR_PWB / MTB / FTB. To be confirmed on hardware.
- [x] User-mode side, USC instruction encoding: `PvrRogueUscIsa.hpp` generated by `generate_usc.py` from `PowerVrRogue.UscIsa.md` (75
      enumerated types, the eight bit sets with 294 fields as pieces and 102 variants with their fixed and free fields; the generator checks
      piece widths, that every field lies inside its variant and that free fields do not overlap); `usc_pack` / `usc_unpack` with the
      field-type encodings (1..4, 16 as 0, offsets >> 1, multiples of 4 >> 2) (PvrRogueUscTest: bytes by hand, every free field of every
      usable variant round-tripped with random values).
- [x] User-mode side, USC instruction groups (`usc_assemble`): header variant (main-brief when the group has no end, atom, repeat or
      negated/ignore-pe condition, else main; bitwise; control), oporg / opcnt from the phases present, the length in 16-bit units with 16 as
      0, `da` (header + phases after phase 1 for main groups, all phases for bitwise, header + control bytes or 0 for control), the reverse
      phase order, lower and upper sources, ISS, destinations, the odd-length 0xFF, the alignment padding of the last group (program end)
      and of the penultimate group (last group start), refusals for groups the header cannot describe (PvrRogueUscTest).
- [x] User-mode side, USC code generation (`PvrRogueShaderBackend`, an `IShaderBackend`, contract 4.4): done except for two gaps whose facts the document does not give (KILL, the fragment position / face inputs; open gaps table). Done and tested
      (PvrRogueShaderBackendTest: the code is decoded from its bytes and run on the USC instance model `tests/FakePvrRogueUsc.hpp`, results
      compared with the TGSI operation computed on the host; bit flips and cut programs fed to the model; an allocation failure at every
      point): vertex and fragment stages; MOV ADD SUB MUL MAD DIV LRP MAX MIN ABS NEG FRC FLR CEIL TRUNC ROUND (to nearest even) SSG RCP RSQ
      SQRT EX2 LG2 POW SIN COS DP2 DP3 DP4 XPD CMP SEQ SNE SGE SLT SGT SLE, the mask comparisons FSEQ FSNE FSLT FSGE USEQ USNE USLT USGE ISLT
      ISGE, UADD UMUL UMAD INEG IMAX IMIN UMAX UMIN, F2I F2U I2F U2F, UCMP; UMUL_HI (UMADD64, high word through FTE); AND OR XOR NOT
      SHL USHR ISHR in bitwise groups (pass S2 to FT2, logical FT4 = FT2 op S3, second shift FT5 = FT4 by S4, the count masked to five
      bits first; the model refuses counts above 31 and every bitwise form the backend does not emit; bit flips of a bitwise program);
      source negate / absolute value, swizzles, write masks, `_SAT`,
      destinations that are also sources; CONST / IMM / literals in the shared registers (`ShaderBinary::uniforms`, never through S1, S4
      or S5, whose bank fields cannot name the shared bank); vertex inputs in VI, outputs through UVSW (position, varying slots, point
      size; the last write is WRITE_EMIT_ENDTASK with the end flag, UVSW EMIT_ENDTASK when nothing is written); fragment varyings through
      FITR (flat) / FITRP (perspective, W set 0) and WDF; colours to the pixel output registers as F32 (COLOR0 to every target with
      FS_COLOR0_WRITES_ALL_CBUFS), NOP with the end flag when nothing is written; `standalone = false`; `max_code_bytes`; metadata and the
      target words named in `PvrRogueShaderBackend.hpp`; IF / UIF / ELSE / ENDIF predicated on the execution-mask count (UscSemantics
      section 9): a test with pwen writes P0 = (x == 0) (F32 for IF, so -0.0 does not enter and NaN does; U32 for UIF, integer negate kept
      integer), CNDST on !P0, CNDEF always, CNDEND, adjust 1, S0 = W0 = the mask temporary (one more temporary, set to 0 in the prologue), cc
      ignorepe on the CND groups and e1_zx on all others; nesting to 64 levels, misplaced ELSE / ENDIF, a second ELSE and open blocks refused
      as parse errors (the model gained Pe, P0, the four cc values and CND st / ef / sm / end; PvrRogueShaderBackendTest: if/else on the edge
      values, UIF, three-deep nesting for all eight conditions, skipped-group and CND counts, a fragment colour chosen per pixel, bit flips of
      a program with blocks). TEX / TXB / TXL (pass 7 of the reviewer's list): one SMP backend group (`smp_brief`, `smp_exta` with a LOD,
      `smp_extabc` for arrays) with S0 / S2 the image and sampler state (four shared registers each, a block of eight per sampled SAMP after
      the IMM rows, published as `ShaderUniform::Kind::Target` entries `usc_uniform::texture_word(sampler, word)`, target words
      `kTextureStateBase` / `kTextureCount`, `samplers_used`), S1 the coordinates in consecutive temporaries (the layer after them for
      arrays), S3 the LOD with PPLOD (TXB bias, TXL level, 0 for TEX in a vertex program), S4 four result temporaries on DRC0, then WDF and the
      moves (write mask, `_SAT`, a destination that is also the source); SMP1D / 2D / 3D by the declared target (3D for cube maps); FCNORM;
      TXB / TXL on a cube-map array refused (the dialect puts the LOD and the layer both in .w), a SAMP past its declaration a parse error. The
      USC model gained a TPU (`tests/FakePvrRogueUsc.hpp`: the TEXSTATE words decoded, the model's linear layout, U8888 / U8 / F32 / F32x4,
      point and linear filters, nearest and linear mip selection, the sampler's dadjust / minlod / maxlod, REPEAT / FLIP / CLAMP_TO_EDGE, cube
      face selection, array layers) (PvrRogueShaderBackendTest `test_texture_*`: 2D with mip levels by TXL, bias by TXB and the derived LOD,
      bilinear, swizzles, address modes, 1D, 3D, cube, 1D / 2D / cube arrays, inside IF, two samplers with literals after their blocks, bit
      flips, a cut program, an allocation failure at every point). **Gaps** (each returns `ShaderError::Unsupported` naming it):
      KILL / KILL_IF (ATST's state
      word S2 is not laid out in the document), the fragment position and face inputs (the document names the special registers x_p / y_p,
      tile_x_pix and face_orient / back_face but not the values they hold).
      Done in pass 5 (second round): packed colour formats. `compile_for_targets(source, options, formats, out)` takes one
      `UscColourFormat` per colour target (F32x4: four F32 registers; U8888: one register, red in bits 7:0 to alpha in 31:24, for a PBE
      target with SOURCE_FORMAT 8_PER_CHANNEL and norm); `compile()` is the same with F32x4 everywhere (the code is byte for byte the same as
      before). The targets take consecutive pixel output registers in order, at most eight in all (TooLarge past that); the target words
      `kPixelOutputFormat` (bit t: target t is U8888), `kPixelOutputBases` (14; bits 4t+3:4t the first register of target t) and
      `kPixelOutputs` (the registers written). Each U8888 channel is clamped with FMAX 0 / FMIN 1 (NaN to 0), FMAD x * 255 + 0.5, PCK U32
      (truncation), shifted and ORed into the word (see the reading below); fewer formats than targets or an unknown format value is
      BadArgument; a vertex program ignores the formats (PvrRogueShaderBackendTest `test_packed_targets`: 0, 1, 0.5, 0.25, negative, above 1,
      NaN, +-infinity, -0, mixed U8888 / F32x4 / U8888 targets with their bases, COLOR0 to four U8888 targets, the F32 code unchanged, the
      refusals, bit flips, a cut program, an allocation failure at every point).
- [reading] U8888 packing: the document lists PCK U8888 with `.SCALE` but not its rounding, its clamping of NaN or how one PCK fills a whole
      word from four channels without repeat groups; the backend uses the arithmetic the document does define (FMAX, FMIN, FMAD, PCK U32
      truncation, LSL, OR), which gives the D3D / GL unorm8 conversion round(clamp(x, 0, 1) * 255) with NaN as 0. Seven to eight groups per
      channel where PCK .SCALE might take one; a later pass can switch once the PCK semantics are known.
      Done in pass 6: the fragment depth output. OUT[POSITION].z is fed back by a main group W0 = IS4 = FTE = IS0 = S0 with the backend
      `vistest_depthf` (UscSemantics section 10), issued before the colour moves and carrying the end flag when no colour follows (no NOP
      then); `writes_depth`, the target word `kDepthFeedback` (11) = 1 so that the device draws with PASSTYPE DEPTH_FEEDBACK and the ISP
      vistest bit, the output's location kNoLocation; a second POSITION output is a parse error, other non-colour outputs Unsupported. The
      model runs DEPTHF (W0 recorded, a second DEPTHF per instance refused) (PvrRogueShaderBackendTest `test_depth_output`: the value per
      pixel against the host, depth alone, not standalone, no depth, bit flips and a cut program).
- [gap] DEPTHF, facts the document does not state: the format of W0 (taken as the F32 depth TGSI writes, no conversion or clamp in the
      shader) and whether the ISP clamps it to the viewport depth range. To be confirmed on hardware.
- Integration request (shared header `src/Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp`): a per-colour-target format in
  `gpu::ShaderOptions` (for example `uint8_t color_format[8]` in the backends' own numbering), so that a caller going through the generic
  `IShaderBackend::compile()` can ask for packed targets. The unit's own graphics device does not need it (it calls
  `PvrRogueShaderBackend::compile_for_targets`); through `compile()` the backend writes four F32 values per target and publishes
  `kPixelOutputFormat` = 0.
- [gap] Conditional execution, facts the document does not state, taken as the only reading consistent with section 9's rules and to be
      confirmed on hardware: an instance starts with Pe = 1; the mask count may live in any temporary (the section calls it "a register
      value"); cc e1_zx means "run when Pe is set" and ex_zx "run whatever Pe holds" (the names `ignorepe` and the brief header's one-bit
      cc). Blocks are not branched over when no instance enters them: that needs BR with `.ALLINST` / `.ANYINST`, which the reference
      names without defining, so a block costs its groups in every instance (correct results, no skip).
- [x] Volcanic register map: `PvrRogueVolcanicRegisters.hpp` (namespace `vreg`) generated by `generate_volcanic_registers.py` from
      `PowerVrRogue.VolcanicRegisters.md` (658 rows: every register and every per-feature copy as its own offset, masks, fields, values, address
      shifts, repeat counts; a name given twice must agree) (PvrRogueVolcanicTest, offsets typed by hand from the document).
- [x] Volcanic identification (Volcanic sections 1, 4, 16): `PvrRogueVolcanicCores.hpp` generated by `generate_volcanic_cores.py` from
      `PowerVrRogue.VolcanicCores.md` (69 boolean features in the DDK's bit order, 46 valued ones, 20 configurations, 22 cores with their BRNs and
      ERNs; the generator cross-checks the core table's columns against the configuration lists); `PvrRogueVolcanicInfo::lookup` by B.N.C with V
      wildcarded, quirks by full BVNC; `identify_volcanic` from the 64-bit CORE_ID (0 refused, unknown configurations refused) with the register
      window each core needs (64 KiB, 1 MiB for HSV > 1, 2 MiB with 16 OS IDs) (PvrRogueVolcanicTest: every core's columns typed from the table).
- [x] Volcanic firmware file names (section 8): `rgx.fw.B.V.N.C`, `rgx.fw.B.Vp.N.C`, `rgx.fw`, with `.signed` and `.vz` (PvrRogueVolcanicTest).
- [x] Volcanic register copies (section 5): MMU_CBASE_MAPPING(_CONTEXT), FWCORE_ADDR_REMAP_CONFIG, FWCORE_DMI_DMCONTROL, MMU_PAGE_SIZE_RANGE and the
      META slave port, chosen by HSV, NUM_OSIDS and MRUA (`volcanic_register_copies`; every family checked against the document's table); the slave
      port through those copies with AUTOINCR clear, on HSV 1 MRUA cores the run-time path's registers (section 6).
- [x] Volcanic RGXStart (section 7, steps 1 to 20): SYS_BUS_SECURE, lockstep enable, the Mercer / Swift (64- or 32-bit) / Texas and Jones reset
      steps with a fence read after each, the ECC RAM initialisation (clocks on through the valid masks and META TXCLKCTRL, the kick without GARTEN,
      SLC_CHEST and FBCDC as the features say, the status poll, clocks back to auto), the multicore event reduce and FAULT_FW enable, page-table
      parity, META master or slave boot, the RISC-V vectors and boot windows (regions 3 and 10 over the 32 MiB firmware heap), MTS_GARTEN, the four
      page-size ranges on MMU 4 (section 9: 0x6FFFFDC000, 0, 0, 0x3FFFF80000 on a 4 KiB host), ACE_CTRL 0x78FF2, the kernel catalogue (and context
      7 when the build uses it), the wrapper release, DMCONTROL and FWCORE_BOOT; refusals before any write; a failed RAM init or slave port puts
      every unit back in reset (PvrRogueVolcanicTest: five core families written out by hand).
- [x] Volcanic RGXStop (section 7): OS 0's interrupt acknowledged, the JONES_IDLE masks (ray tracing, BRN74812), SLC_IDLE bits 11:0, DM_ASSOC
      (thread 1 on META), SLC_STATUS1/2 traffic, the second idle pass, TxVECINT_BHALT and the processor poll; each poll's timeout tested.
- [x] Volcanic interrupts and safety events (section 14): IRQ_OSn_EVENT_STATUS / CLEAR per OS bank, the host safety mask (watchdog bit 19 or 18 by
      PIPEDM, FAULT_FW), the FAULT_FW_STATUS walk (uncorrected / corrected twins, the last one found wins, MMU_PT_PARITY_STATUS copied to CLEAR),
      the watchdog rule, the clears (PvrRogueVolcanicTest: 15 decode cases).
- [x] Volcanic firmware interface (`VolcanicFirmwareInterface.md`): `PvrRogueVolcanicFwif.hpp` (namespace `vfwif`) generated by
      `generate_volcanic_fwif.py`: the 113 structures in 132 layouts (the DDK default build, the one-firmware-thread layouts of RISC-V cores, the
      open-source-firmware build), 808 members as {offset, bytes} by DDK member path, 191 enumerators and 563 numeric constants under the DDK's
      names; the generator checks members against their structure, unique names, and enumerators against constants of the same name
      (PvrRogueVolcanicFirmwareTest: SYSINIT, OSINIT, SYSDATA, OSDATA, KCCB/FWCCB commands, CCB control, command numbers, heap constants).
- [x] Volcanic firmware file (section 8): `PvrRogueVolcanicFirmwareFile::open` with the DDK's checks: more than 4 KiB, info version 0 refused and
      1 refused (no DDK version to compare), a newer header read as version 3 with a warning, build options compared both ways except DEBUG,
      WORKLOAD_ESTIMATION and PDVFS, the driver count on a virtualisation host, the DDK version pair (the open-source pair for an open-source
      build), the build number (warning, fatal when strict), the full BVNC; the layout table with the DDK numbering (18 IDs, six types with
      read-only data), the header's stride (a longer one warned about), entries of size 0 skipped, at most eight non-empty entries kept;
      objects per type and the address lookup; `volcanic_place_objects` in the sub-heaps (code 512 KiB, private data 192 KiB at +512 KiB,
      read-only data 128 KiB at +704 KiB, main, config with SYSINIT at +128 KiB); `load_volcanic_image` (RISC-V ELF; META LDR and the
      boot-configuration list over META_PRIVATE_DATA, the Rogue loaders now shared through `FirmwareImageTarget`);
      `write_volcanic_riscv_boot_data` in the 32-byte and 40-byte shapes (PvrRogueVolcanicFirmwareTest: 104 checks, truncation and bit flips).
- [x] Volcanic firmware runtime (sections 8, 9, 14, 15): `PvrRogueVolcanicFwInit` writes the DDK-layout init structures from `vfwif` (SYSINIT
      with the heap bases, the fault page, the clocks and marker 1; OSINIT with the CCBs, HWR info, OSDATA, GPU utilisation and the compatibility
      blocks at layout version 3; SYSDATA / OSDATA / trace buffer in the one- or two-thread layout by firmware thread count; RUNTIME_CFG with the
      SPU and RAC unit states; the register-configuration lists); the Volcanic firmware heap (RISC-V regions 4 / 12, Volcanic page-table entries
      without the SLC-bypass bit, AXCACHE, PT_PARITY on MH_PARITY cores). `PvrRogueVolcanicFwProtocol` builds every KCCB command with the DDK
      numbers in 112-byte commands (kick, combined kick with at most three cleanups, MMUCACHE without the TLB flags, cleanup, force update,
      notify write offset, cancel work, disable ZS store, POW off / force idle / NUM_UNITS_CHANGE / APM latency, ZS backing, free-list grow and
      reconstruction (at most 12), SLC flush, REGCONFIG, core clock, log type, OS state) and decodes every FWCCB command. `PvrRogueVolcanicFwRuntime`:
      the boot wait with the boot stage (SCRATCH14) kept on a timeout, the compatibility check, the 1024-slot KCCB with return slots, the guest
      MTS_SCHEDULE banks, the MMU flush, the power-sync handshake, the SPU-mask change only when OFF (stored) or FORCED_IDLE (sent), the interrupt
      counts per firmware thread, the safety events, the FWCCB drain (PvrRogueVolcanicFwRuntimeTest, against `tests/FakePvrRogueVolcanicFw.hpp`).
- [x] Volcanic device path (sections 3, 7, 8, 14, 15): `PvrRogueDevice::start` reads CORE_ID and returns `VolcanicCore` for a B.N.C of the
      Volcanic tables; the registration then starts a `PvrRogueVolcanicDevice` with the same resources (status `running: Volcanic BVNC <B.V.N.C>,
      RISC-V|META firmware DDK <major>.<minor>, interrupts|polled`, failures naming the step, `boot stage` included; probe `PowerVR BXM-8-256 (...)` /
      `PowerVR Volcanic (...)`). The device: identification with the register-window check, the firmware file under `rgx.fw.B.V.N.C`,
      `rgx.fw.B.Vp.N.C`, `rgx.fw` (the first name in the failure text), the Volcanic firmware heap with the three private sub-heaps (code at +0,
      data at +512 KiB, read-only data at +704 KiB) reserved so interface objects land at +0xD0000 and above, `PvrRogueVolcanicFwImage` (the five
      objects at their sub-heap addresses, the loaded image saved for a hard reset, META boot-configuration list, RISC-V 32-byte boot data), the init
      structures, RGXStart, the 5 s boot wait with the boot stage kept, the compatibility block (DDK version, BVNC, build options, not updated:
      `Incompatible`), the multicore domain and the SLC size (section 3), the interrupt with deferred work on a changed interrupt count, safety
      events (reason recorded), FWCCB (restart request: soft reset; context reset and page fault counted), autosuspend after 50 ms through POW
      forced idle and off (refusals retried for 1 s, then cancelled; a power-sync timeout sends HOST_TIMEOUT), acquire / release, suspend / resume,
      the SPU mask (stored while off, NUM_UNITS_CHANGE between a forced idle and its cancellation while on), the 500 ms watchdog (HEALTH_CHECK when
      idle, two stalled periods: hard reset), soft reset (POW, RGXStop, HWR_FW_FAULT and HWR_RESTART_REQUESTED cleared, RGXStart), hard reset
      (objects initialised again, image restored), the MMU flush with one retry after a hard reset, and the lost device (PvrRogueVolcanicDeviceTest
      on `tests/FakePvrRogueVolcanicBoard.hpp`: three core families, every allocation failing in turn, the registry path).

### Firmware services (`PowerVrRogue.FirmwareServices.md`)

- [x] The KCCB commands of the services, byte by byte from the generated layouts (`PvrRogueFwProtocol`): ZSBUFFER_BACKING_UPDATE /
      UNBACKING_UPDATE, SLCFLUSHINVAL (context or range), REGCONFIG (ADD, CLEAR, ENABLE, DISABLE), CORECLKSPEEDCHANGE (PvrRogueFwServicesTest).
- [x] Section 2, on-demand partial-render buffers (`PvrRogueZsBuffer`, `PvrRogueZsBufferRegistry`, `PvrRogueDevice::create_zs_buffer`): the
      `rogue_fwif_prbuffer` object (buffer_id, on_demand, state BACKED / UNBACKED, flags 0); an on-demand range must be page-aligned and unmapped, a
      resident one inside one mapping of the user's; FWCCB ZSBUFFER_BACKING / UNBACKING recorded by the deferred work (bounded queue) and answered
      by the housekeeping (pages of the creation's BO flags mapped or unmapped with their MMU flush, outside the buffer's lock so that a flush
      ending in a hard reset can write the object again), the `*_UPDATE` reply with done = whether it worked, an unknown ID unanswered and counted;
      `pr_buffer_fw_addr[0..1]` in geometry and fragment commands, the fragment KICK's cleanup controls (the buffers', then the HWRT data's; at
      most 3); a buffer of another VM context or on a compute job refused; jobs holding their buffers; hard reset step 4 writes the objects again;
      destruction by CLEANUP type 3 retried while busy, then the pages unbacked and freed; a lost device frees them without CLEANUP
      (PvrRogueFwServicesTest).
- [x] Section 3, SLCFLUSHINVAL of a data-master context (its queue's common context) or a range, waited for 1 s, POLL_FAILURE answered as
      Faulted; the core powered for it (`flush_slc_context`, `flush_slc_range`).
- [x] Section 4, register-configuration lists: the `rogue_fwif_reg_cfg` object allocated with the init structures and named in
      `sysinit.reg_cfg_fw_addr`; the DDK's rules checked before anything is sent (only while disabled, 512 records, non-decreasing type, a type
      below ALL); the host's copy replayed (ADD..., ENABLE) after a hard reset has zeroed the object; an ADD the firmware does not answer clears both
      sides (`PvrRogueRegConfigLists`, `reg_config_add` / `_clear` / `_enable`).
- [x] Section 5, time correlation: TIMER read wrap-safe (bit 63 against bit 31, read again), K = 256 x 10^6 x 2^20 / kHz, an entry at index
      (seq + 1) % 256, a release barrier, then the count; written after every firmware boot (start, power-up, soft and hard reset) and every
      second while powered.
- [x] Section 5, core clock change in the DDK's order (`set_core_clock`): FORCED_IDLE, the closing entry, the SoC clock (`clock_set_rate core`),
      `runtime_cfg.core_clock_speed` (and the value a hard reset writes), the new entry, CORECLKSPEEDCHANGE with the power-sync handshake,
      CANCEL_FORCED_IDLE; an unpowered core gets the clock and runtime_cfg only; refusals by the SoC, by the firmware and a missing power-sync
      answer each tested.
- [x] Section 6, multicore registers on GPU_MULTICORE_SUPPORT cores at start: MULTICORE_SYSTEM GPU_COUNT, each bank's MULTICORE_GPU ID and
      capabilities at `i << XPU_MAX_REGBANKS_ADDR_WIDTH`, banks outside the register window marked unreadable, a count of 0 or above 8 reported
      as an error with one core (`read_multicore`, `PvrRogueDevice::multicore()`).
- [gap] Section 7, HWPerf: the document gives the packet header only ("the per-event payloads and the counter-block IDs are not described
  here") and says it is untested with the open-source firmware; `sysinit.hw_perf_filter` stays 0.
- [gap] Section 8, virtualisation: "the DDK's virtualisation set-up (firmware heaps per OS, the host/guest split) is outside this document";
  the unit runs as OS 0, as Linux does.
- [gap] PDVFS and the FWCCB CORE_CLK_RATE_CHANGE it would send: compiled out of the open-source firmware build (section 1); the command is
  counted with the other unhandled FWCCB commands.

### Hardware (section 19, "Needs a hardware test")

- [gap] Every item of the document's hardware-test list: no Rogue core is reachable from this environment (no QEMU machine models one,
  and the hardware-in-the-loop machine is an x86 Framework Desktop). The unit is validated against the register, firmware and board
  models only (see "Never run on hardware").

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| 5 registers | `PvrRogueRegisters.hpp` (generated by `generate_registers.py`) | all | complete |
| 1 identification, 8 device information, 17 runtime information | `PvrRogueDeviceInfo.hpp/.cpp` | PvrRogueDeviceInfoTest | complete |
| 8 file layout, ELF, LDR, boot-configuration list, RISC-V and MIPS boot data | `PvrRogueFirmware.hpp/.cpp` | PvrRogueFirmwareTest | complete |
| 6 firmware addresses, 9 MMU, heaps, firmware memory, MIPS page table | `PvrRogueMmu.hpp/.cpp` | PvrRogueMmuTest | complete for 4 KiB pages |
| 6 META slave port, 7 start and stop | `PvrRogueStartStop.hpp/.cpp` | PvrRogueStartStopTest | complete against the register model |
| FirmwareInterface companion | `PvrRogueFwif.hpp` (generated by `generate_fwif.py`) | PvrRogueFirmwareMemoryTest (sizes the prose states) | complete |
| 6, 9 firmware heap, firmware objects, kernel VM context | `PvrRogueFirmwareMemory.hpp/.cpp` | PvrRogueFirmwareMemoryTest | complete |
| 8 init structures, KCCB / FWCCB objects | `PvrRogueFwInit.hpp/.cpp`, `PvrRogueFwProtocol.hpp/.cpp` | PvrRogueFwRuntimeTest | complete against the firmware model |
| 6 KCCB protocol, 8 FWCCB, 9 MMU flush, 14 interrupts | `PvrRogueFwRuntime.hpp/.cpp`, `PvrRogueInterrupts.hpp/.cpp` | PvrRogueFwRuntimeTest, PvrRogueFwRuntimeThreadTest | complete against the firmware model (the hard reset after a failed flush is in `PvrRogueDevice`) |
| 7 probe step 9, 8 "Loading the image" | `PvrRogueFwImage.hpp/.cpp` | PvrRogueDeviceTest | complete against the board model |
| 4 bus resources | `PvrRoguePower.hpp/.cpp` | PvrRoguePowerTest, PvrRogueDeviceTest | complete against FakeResourceControl |
| 7 probe, 9 flush recovery, 14 deferred work, 15 power, watchdog, recovery | `PvrRogueDevice.hpp/.cpp` | PvrRogueDeviceTest, PvrRogueDeviceThreadTest | complete against the board model |
| 9 user VM contexts, 17 VM_MAP / VM_UNMAP | `PvrRogueVmContext.hpp/.cpp`, `PvrRogueStatus.hpp` | PvrRogueVmContextTest | complete for 4 KiB pages |
| KernelStreams companion, 10 stream processing | `PvrRogueStreams.hpp` (generated by `generate_streams.py`), `PvrRogueStream.hpp/.cpp` | PvrRogueStreamTest | complete |
| 10 client CCBs, contexts, save areas, timelines | `PvrRogueCccb.hpp/.cpp`, `PvrRogueContext.hpp/.cpp` | PvrRogueContextTest | complete against the firmware model |
| 10 free lists, HWRT data sets; 11 FWCCB free-list commands | `PvrRogueFreeList.hpp/.cpp`, `PvrRogueHwrt.hpp/.cpp`, `PvrRogueFreeListRegistry.hpp/.cpp` | PvrRogueFreeListTest, PvrRogueDeviceTest | complete against the firmware model |
| registration | `PvrRogueRegistration.cpp` | PvrRogueDeviceTest (through `DriverHost`) | complete |
| 10 submitting one job, 17 job flags and pairing | `PvrRogueJob.hpp/.cpp` | PvrRogueJobTest | complete against the firmware model |
| 10 destruction rules, 15 hard-reset steps 4 and 8, jobs in flight | `PvrRogueObjects.hpp/.cpp`, `PvrRogueDevice` (create / destroy / submit) | PvrRogueDeviceTest, PvrRogueDeviceThreadTest | complete against the board model |
| 9 heaps and static data areas, 17 DEV_QUERY, contract 4.1 probe | `PvrRogueQuery.hpp/.cpp` | PvrRogueQueryTest, PvrRogueDeviceTest | complete |
| upper interface (section 4 of the contract) | `PvrRogueQuery.hpp` (probe), `PvrRogueRegistration.cpp` (shader backend, graphics device) | PvrRogueDeviceTest, PvrRogueVolcanicDeviceTest | `probe()` and `shader_backend()` done; `graphics_device()` in part (RISC-V and host) |
| 11 render passes through contract 4.3 | `PvrRogueGraphicsDevice.hpp/.cpp`, `usc_build_end_of_tile` in `PvrRogueShaderBackend` | PvrRogueGraphicsDeviceTest | first part: clearing passes (multisampled or not), unblended draws with varyings and 2D textures, resolves and image copies (checklist) |
| ControlStream companion (every section) | `PvrRogueCsb.hpp` (generated by `generate_csb.py`), `PvrRogueCsbPack.hpp` | PvrRogueControlStreamTest | complete |
| KernelStreams written by the user-mode side | `PvrRogueStreamWriter.hpp/.cpp` | PvrRogueStreamWriterTest | complete |
| 11 geometry and fragment job registers, PBE words; DeviceInfo companion (user-mode quirks) | `PvrRogueRenderState.hpp/.cpp`, `PvrRogueUserQuirks.hpp` (generated by `generate_user_quirks.py`) | PvrRogueRenderStateTest | complete for linear single-sample targets (open readings in the gaps) |
| 11 VDM and CDM control streams | `PvrRogueControlStream.hpp/.cpp` | PvrRogueControlStreamTest | complete (tessellation, geometry shaders and CDM event objects refused: no word layout) |
| 11 PPP state block, viewport transform | `PvrRoguePppState.hpp/.cpp`, `PvrRogueFloat.hpp/.cpp` | PvrRoguePppStateTest | complete |
| 11 render target data | `PvrRogueRenderTarget.hpp/.cpp` | PvrRogueRenderTargetTest | complete |
| PdsIsa companion | `PvrRoguePdsIsa.hpp` (generated by `generate_pds.py`) | PvrRoguePdsTest | complete |
| 11 PDS programs | `PvrRoguePds.hpp/.cpp` | PvrRoguePdsTest | complete for kick_usc, pixel_event(_eor), compute, vertex, data upload, set_view_index (the rest are gaps) |
| UscIsa companion, 11 USC instruction groups | `PvrRogueUscIsa.hpp` (generated by `generate_usc.py`), `PvrRogueUsc.hpp/.cpp` | PvrRogueUscTest | complete |
| 11 USC code generation (IShaderBackend) | `PvrRogueShaderBackend.hpp/.cpp` | PvrRogueShaderBackendTest (with the USC model `tests/FakePvrRogueUsc.hpp`) | ALU, conversions, bitwise operations, IF / UIF / ELSE / ENDIF, vertex and fragment I/O, depth output, TEX / TXB / TXL, packed U8888 colour targets done; KILL, fragment position / face inputs are gaps |
| VolcanicRegisters companion | `PvrRogueVolcanicRegisters.hpp` (generated by `generate_volcanic_registers.py`) | PvrRogueVolcanicTest | complete |
| VolcanicCores companion | `PvrRogueVolcanicCores.hpp` (generated by `generate_volcanic_cores.py`) | PvrRogueVolcanicTest | complete |
| Volcanic sections 1, 4 to 7, 9 (ranges), 14 | `PvrRogueVolcanic.hpp/.cpp` | PvrRogueVolcanicTest | complete against the register model |
| VolcanicFirmwareInterface companion | `PvrRogueVolcanicFwif.hpp` (generated by `generate_volcanic_fwif.py`) | PvrRogueVolcanicFirmwareTest | complete |
| Volcanic section 8 (file, heap, loading, boot data) | `PvrRogueVolcanicFirmware.hpp/.cpp` | PvrRogueVolcanicFirmwareTest | complete against built files |
| Volcanic sections 8 (init structures), 9 (firmware heap), 14 (interrupt counts), 15 (POW, SPU masks) | `PvrRogueVolcanicFwInit.hpp/.cpp`, `PvrRogueVolcanicFwProtocol.hpp/.cpp`, `PvrRogueVolcanicFwRuntime.hpp/.cpp`, `PvrRogueMmu` / `PvrRogueFirmwareMemory` (volcanic heap) | PvrRogueVolcanicFwRuntimeTest | complete against the firmware model |
| Volcanic device path, registration (sections 3, 7, 8, 14, 15) | `PvrRogueVolcanicDevice.hpp/.cpp`, `PvrRogueVolcanicFwImage.hpp/.cpp`, `PvrRogueFirmwareMemory` (Volcanic sub-heaps), `PvrRogueRegistration`, `PvrRogueDevice` (`VolcanicCore`) | PvrRogueVolcanicDeviceTest | complete against the board model (no submission: payloads not public) |
| FirmwareServices companion: commands, TIMER, time correlation, multicore, register-configuration rules | `PvrRogueFwProtocol.hpp/.cpp`, `PvrRogueFwServices.hpp/.cpp` | PvrRogueFwServicesTest | complete (HWPerf, virtualisation: gaps) |
| FirmwareServices section 2, partial-render buffers | `PvrRogueZsBuffer.hpp/.cpp`, `PvrRogueJob`, `PvrRogueObjects`, `PvrRogueDevice` | PvrRogueFwServicesTest | complete against the firmware model |
| FirmwareServices sections 3 to 6 through the device | `PvrRogueDevice` (`flush_slc_*`, `reg_config_*`, `set_core_clock`, `multicore()`), `PvrRoguePower::set_core_clock_rate`, `PvrRogueFwInit` (reg_cfg) | PvrRogueFwServicesTest | complete against the board model |
| PDS model (runs programs against a data segment and GPU memory) | `tests/FakePvrRoguePds.hpp` | (PvrRoguePdsTest) | - |
| command streams written as user space writes them (for the tests) | `tests/FakePvrRogueStreamBuilder.hpp` | (PvrRogueJobTest, the device tests) | - |
| firmware files built for the tests | `tests/FakePvrRogueFirmware.hpp` | (used by the tests above) | - |
| the board (register bank, firmware model tied to the start sequence, devicetree node, resources, interrupt line) | `tests/FakePvrRogueBoard.hpp` | (used by the device tests) | - |
| firmware model (memory through the page tables, KCCB execution, FWCCB, interrupt and safety registers) | `tests/FakePvrRogueFwProcessor.hpp`, `tests/FakePvrRogueFwBench.hpp` | (used by the runtime tests) | - |
| Volcanic board model (strict register bank of three core families, firmware released by RGXStart, power cut on the core clock, multicore and SLC registers, firmware file) | `tests/FakePvrRogueVolcanicBoard.hpp` | (PvrRogueVolcanicDeviceTest) | - |
| Volcanic firmware model (Volcanic page-table walk with parity, init checks, 112-byte KCCB, POW, FWCCB) | `tests/FakePvrRogueVolcanicFw.hpp` | (PvrRogueVolcanicFwRuntimeTest) | - |

## Never run on hardware

Nothing of this unit has run on a Rogue core. The document's own list ("Needs a hardware test", section 19) applies in full; for the
parts written so far, items 1 (the three cores boot), 2 (64-bit writes), 4 (RISC-V reset addresses), 5 (META slave boot) and 9 (META
and older cores) are the ones that matter. The board model (`tests/FakePvrRogueBoard.hpp`) and the firmware model validate the driver
against the document, not against hardware: the firmware model boots when the start sequence releases it and answers POW requests at
once. No QEMU machine has a Rogue core. The AArch64 and RISC-V kernels reach the unit through `arch::driver_units_bringup` once the
integrator lists it in `Units.list`; there is no firmware source on those images yet, so the instance stops at `no firmware`.

## Open gaps

Each row: what is not done, assumed or decided, and why (cause and what the unit does instead).

| Gap | Cause |
|---|---|
| Render state: PBE line stride | The document gives REG_WORD0 linestride with UNIT_SIZE=2 (PBE_WORD0_MRT0: ALIGNMENT=2) but not whether it counts from 0. Mesa (consulted, not copied) writes (stride - 1) / 2; the unit does the same. |
| Render state: ZLS extents | ISP_ZLSCTL zlsextent_x_z / _y_z: the document gives the bits only. Taken from Mesa (consulted): the number of ISP tiles (TILE_SIZE_X / _Y, 16 when absent) across the depth target's extent, minus one; forcezload / forcezstore follow the load and store enables. Twiddled depth (loadtwiddled / storetwiddled) and the stencil extents (_s) are not used: depth is linear. |
| Render state: background words | The FRAG stream carries three PDS_BGRND words; the document names four registers (BGRND0..3). Taken from Mesa (consulted): BGRND0 (pixel program, upload code), BGRND1 (upload data), BGRND3_SIZEINFO (usc_sharedsize, pds_texturestatesize, pds_tempsize of at least one unit); BGRND2 (uniform data) is not carried. |
| Render state: values the document does not give | Left 0, to be confirmed on hardware: ISP_CTL pipe_enable / valid_id / upass_start, USC_PIXEL_OUTPUT_CTRL partition_mask / enable_4th_partition, PBE REG_WORD2 (sw_bytemask, surface_y_size), ISP_OCLQRY_BASE without queries (Mesa writes its "invalid" address, whose value the document does not give), FB_CDC_ZLS (no depth compression is used), and the feature-dependent FRAG members isp_xtp_pipe_enable, pixel_phantom, isp_oclqry_stride, isp_zls_pixels, rgx_cr_blackpearl_fix and execute_count (multicore). skip_init_hdrs is cleared on BRN72168 / BRN72463 cores whatever the tile-row count, as the document names the condition without its counts (initialising the headers is the safe side). |
| Render state: 8 output registers | A colour target reading pixel-output registers 4..7 needs PBE STATE_WORD1 source_pos_offset_128, present only on cores with 8_OUTPUT_REGISTERS, a feature neither the device information nor DeviceInfo.md carries: `pbe_state_words` refuses such targets. |
| Single 64-bit register writes. | The unit writes 64-bit registers (SOFT_RESET, BIF_CAT_BASE0, the remap registers) with one 64-bit access, as Linux does on a 64-bit host; the DDK writes two halves (hardware test item 2). |
| RISC-V reset addresses. | `FWCORE_RESET_ADDR`, `FWCORE_WRAPPER_NMI_ADDR` and `FWCORE_DMI_DMCONTROL` are not written, as in Linux (hardware test item 4). |
| MIPS on a 32-bit bus | is refused (`BadConfig`), as in Linux; the DDK's trampoline for it is not implemented (no core of the supported list needs it). |
| RASCAL + dust mask | of the second soft-reset step: built from the SOFT_RESET field names (RASCAL_CORE bit 31 and DUST_A..H), not from a value the document states. |
| MIPS reserved 1 MiB | of the 16 MiB heap is placed below the config area at the top of the heap (the document gives the size, not the place). |
| requires_fb_cdc_zls_setup | needs FBCDC_ALGORITHM present and below 3, or FB_CDC_V4 (the document's condition, read with "present"). |
| LDR CONFIG data | must be a whole number of 12-byte entries; anything else is refused as a malformed image. |
| Layout ids from 15 up | are refused: section 8 lists ids 0..14. |
| DDK-only quirks | (BRN42321, BRN60084, BRN61450, BRN68186) are not in the firmware file's device information, so the unit cannot see them; a table generated from `PowerVrRogue.DdkCores.md` would be needed, and those cores are not in the supported list. |
| GPU-utilisation idle state | `last_word` = 0: the document says "idle state" without its value; 0 is Linux's `PVR_FWIF_GPU_UTIL_STATE_IDLE` (`pvr_rogue_fwif_common.h`), looked up there as a fact. |
| Trace buffer host pointer | `tracebuf[i].trace_buffer` (a host pointer field) is left 0; only `trace_buffer_fw_addr` is set. |
| SYSDATA DISABLE_DM_OVERLAP | is set when `SLC_SIZE_IN_KILOBYTES` is below 4, an absent feature counting as 0. |
| coremem data store | only its `fw_addr` is written (as section 8 says); `dev_addr` stays 0. |
| KCCB return-slot reuse | a waiter that is slower than 128 later commands could see its slot zeroed by a later sender and time out; the document gives no sequence number to tell them apart. |
| Interrupt routine bounds | the firmware interrupt is acknowledged at most 8 times and the safety loop runs at most 16 passes per call of the routine, so that a device answering all-ones (a status read with bits outside the valid mask is ignored) cannot hold the core. |
| ThreadSanitizer | PvrRogueFwRuntimeThreadTest built with `-fsanitize=thread` passes and reports 3 races, all on memory shared with the (modelled) firmware: the return-slot word, an FWCCB slot copy and the model's own write. They are plain loads and stores ordered by the protocol's barriers, as the document prescribes; TSan does not model `atomic_thread_fence` (it warns so). |
| Experimental cores and `gpuid` | Linux's module parameters `exp_hw_support` and `gpuid` have no counterpart in this OS (no driver parameters); `PvrRogueDeviceConfig::experimental` exists and is tested (a META core), but the registration always passes false, so only the three supported BVNCs start. The `gpuid` override is not implemented. |
| TH1520 power sequencer | Linux drives `thead,th1520-gpu` through a power-sequencer provider (`gpu-power`); this OS has none, so the unit switches the node's own clocks (`core`, `mem`, `sys`), its one power domain and its reset through `IResourceControl`, as for the manual binding. Whether the TH1520 sequencer does more than that is not in the document. |
| No resource control on these SoCs yet | no Support unit provides clocks and power domains for the TI, T-Head or SpacemiT SoCs. Without `services.resources` the unit takes the core as powered by the firmware (status `power left to the firmware`) and reads the `core` rate from the clock provider's `clock-frequency` (a fixed clock); a rate it cannot find fails the start (`core clock rate unknown`). Runtime PM then still stops the firmware with POW but cannot cut the power. |
| Reset asserted at configure | the reset line is asserted once before the first power-on, so that the first deassert follows the 32-cycle hold with the clocks running (the firmware may have left it released). The document gives the order, not this first assert. |
| `firmware_started` cleared before every start | the objects keep their contents across a power cycle, so the host zeroes the flag before each start to make the 5 s wait meaningful; the document says only that the firmware sets it. |
| Image objects uncached | the code, data and coremem objects are mapped device-uncached with PM/META protect, like every other object; section 6 states the cache attribute for interface objects only. |
| MIPS data object placement with `alloc_offset` | the data object is placed so that the MIPS_PRIVATE_DATA entry (which lies `alloc_offset` bytes into it) sits at `base_addr & (heap_size - 1)`; with `alloc_offset` 0 this is the document's rule as written. |
| Runtime suspend sends the forced OFF | both runtime and system suspend send FORCED_IDLE then OFF with `forced` = 1 (section 15's main sequence, which Linux follows). The DDK's active-PM variant (`forced` = 0 without the idle request) is not used. |
| Interrupt counters before stop | the DDK waits until "the firmware's interrupt counters show no interrupt still in flight"; the document does not say against what `osdata.interrupt_count` is compared, so this wait is not done (Linux does not do it either). |
| Hard reset when the stop times out | the document says any failed step of a hard reset loses the device, so a stop sequence that times out on a hung core (an idle poll never satisfied) declares the device lost instead of cutting the power regardless. |
| HEALTH_CHECK not waited for | the watchdog sends it and looks at `kccb_cmds_executed` on its next run, as Linux does. |
| ByteBuffer keeps its storage | until destroyed: the firmware file and the saved image copies are therefore held through `UniquePointer<ByteBuffer>` so that they are really freed (a `ByteBuffer::release()` would be simpler; not requested). |
| ThreadSanitizer, device | PvrRogueDeviceThreadTest built with `-fsanitize=thread` passes and reports 2 races, both on FWCCB memory shared between the firmware model (main thread) and the drain on the deferred-work thread: plain loads and stores ordered by the protocol's fences, which TSan does not model. |
| Only 4 KiB GPU pages | are mapped (the CPU page size of every port); 16 KiB .. 2 MiB page sizes of the PD entry are encoded but not used. |
| Stream extension headers | (looked up in Linux `pvr_stream.c`): bytes after the last extension header are ignored and the same header type may appear twice; the document does not say either. |
| VM_UNMAP | needs the exact range of one mapping (else NotFound), as Linux; **VM_MAP over a mapped range** is refused (`Exists`) where Linux replaces the old mapping. |
| Fragment save area | the firmware-interface table types it `u32[]` while the prose says 64-bit; 8 bytes per pipe (the larger reading) are allocated. |
| HWRT state HWR = 9 and HAS_LAST_GEOM = bit 2 | are not in the document's tables; the values are Linux's `pvr_rogue_fwif.h`. |
| Free-list validation order and the BO checks | (PM_FW_PROTECT required, user-mappable refused, the BO holding max_pages * 4 bytes) follow Linux `pvr_free_list.c`; the document gives the rules, not the order or the error for each. |
| Free-list growth past max_pages | is not described: a grow request when the list is full adds nothing and replies delta 0. |
| FREELIST_GROW for an unknown ID | gets no reply (there is no firmware address to put in it); it is counted in `free_list_failures`. The reconstruction reply lists only the IDs that named a list. |
| High priority needs privilege | this OS has no CAP_SYS_NICE; the caller of `PvrRogueContext::create` passes `privileged`. |
| HWRT sizes outside the register fields | (TE_SCREEN, TE_MTILE, ISP_MTILE_SIZE, PPP_SCREEN) are refused as Invalid; the document gives the arithmetic, not the limits. |
| ISP_SAMPLES_PER_PIXEL | other than 1, 2 or 4 and SIMPLE_PARAMETER_FORMAT_VERSION other than 2 are refused. |
| A failed dependency counts as satisfied | a job waiting on a fence that failed (its job abandoned at a reset) is not refused; the failed queue's timeline was set past it at the restart (section 15 step 8, "so other queues waiting on it do not hang"). Linux would propagate the error through its dma_fence; this OS has no such object here. |
| Dependencies on the job's own queue | add no UFO (the queue runs in order); dependencies on a number the queue never issued are refused (Invalid). A dependency on a job of the same submission can be expressed only through the geometry/fragment pairing. |
| Pairing needs the same RT data index | as well as the same HWRT data set: the document says "the same context and HWRT data". |
| Partial submission | Invalid, Faulted, NoSpace and NoMemory are found before anything is written; a KICK the kernel CCB does not take (full for 1 s: Busy; the firmware not running: Lost) takes that job back (CCCB offset and sequence number) and returns how many jobs before it went. The document does not describe a KCCB failure during submission. |
| Faulted contexts | answer `GpuStatus::Faulted` (EIO) to every later submission; the document says only that "their later submissions fail". |
| Only the last 32 failed fences | are remembered by `driver::FenceTimeline`; after a reset with more jobs pending, the older ones answer Done to a later wait (the shared layer's limit, contract 3.12). Each pending fence is now failed one by one (before this pass only the last one was, and the earlier ones answered Done). |
| No job timeout on the host | `max_deadline_ms` (30 s) is given to the firmware; a hung job is caught by the watchdog's stall count (hard reset), not by a per-job timer (Linux has its scheduler's timeout; the document gives no host-side job timeout). |
| System suspend with jobs in flight | sends FORCED_IDLE and OFF as for an idle core; the firmware keeps the client CCBs in memory and the jobs go on after resume. The document does not say whether suspend should wait for the queues to drain. |
| A CLEANUP that times out | is tried again on every housekeeping run, as a busy one is; the object's memory stays allocated until the firmware answers, a hard reset (which rewrites it and leaves it for the next try) or the device is lost (then it is freed without CLEANUP). |
| Objects alive at stop() | their firmware memory goes with the heap; an owner still holding one holds an empty object (`ready()` false). VM contexts are not on the device's list (their owner destroys them). |
| HEAP_INFO flags | are 0 (the document defines no flag); a HEAP_INFO / STATIC_DATA_AREAS request whose count is smaller than the device's is refused (Invalid): the document gives the stride rules, not the count rule. |
| Probe sensors | no temperature (`-1`): section 15 leaves thermal control to the SoC. |
| Facts of the user-mode side that the document leaves open | , taken from Mesa (`src/imagination/vulkan`, read only to settle them): the reserved end of a control-stream buffer is the STREAM_LINK (2 dwords) plus `GUARD_SIZE_DEFAULT` bytes; the CDM workgroup counts, workgroup sizes and the VDM instance count are stored minus one, and 32 instances per task as 0; the CDM words follow in the order KERNEL0..2, then 3..5 or (indirect) 6..7, then 8, then 9..11 with global offsets; `view_port_count` holds the count minus one; `tiles_per_mtile` = mtile_x1 * samples in x; region headers are counted over `mtiles * tiles_per_mtile` (the document's "tiles_x"); the tail-pointer stride is in 4 KiB pages and 0 for one layer; the region-header stride times the layers is the per-RT-data size; the `rgn_header_size` passed to CREATE_HWRT_DATASET is the per-macrotile region size (a header count with the simple format, else dwords); the ISP merge scale factor is 16.0f. |
| INDEX_LIST start_present | is taken to cover INDEX_LIST5 (start index) and INDEX_LIST6 (start instance), from the word order; Mesa never sets it, so neither source confirms it. Index addresses must be aligned to the index size, and a patch list needs a patch count (rules of the API, not stated by the document). |
| VDM tessellation and geometry state | (`ds_present`, `gs_present`, `hs_present` and their words) and **CDM event objects** have no word layout in the document: the encoders return `Unsupported`. |
| VDM_DEGENERATE_CULLING | is not in the firmware's device-information block (a Mesa core-table feature), so the caller says whether the core has it; likewise **ERN42307** for the ISP merge values. |
| The simple internal parameter format at a version other than 2 | (macrotiles 1 per axis in the document) is refused: section 10 says the version must be 2 and no listed core has another. |
| PDS DOUT packing | `PowerVrRogue.PdsIsa.md` lists two layouts in one `dout` row. Settled from Mesa's `pdsc_isa_pack.h` (read only for this fact): the three-source layout is the form of cores with the DOUT_EXT feature, the two-source layout (which the DOUT field table also gives) that of the others. Both are generated; `PdsTarget::dout_ext` chooses. DOUT_EXT is not in the firmware's device information, so the caller says (false for the cores of the supported list, an assumption: no core table in the document lists the feature). The document should say this. |
| DOUTU temporaries | `PowerVrRogue.ControlStream.md` gives the `temps` field of DOUTU_SRC0 `UNIT_SIZE=2`, `PdsIsa.md` ALIGNSIZE 4; blocks of four registers are used (Mesa's `pvr_pds_setup_doutu` confirms, read for this fact only). |
| DOUTD SLC mode | `ControlStream.md` puts DOUTD_SRC0 `slcmode` at 61:60 (only with SLC_MCU_CACHE_CONTROLS), `PdsIsa.md` at 63:62; the unit leaves it 0 (bypass) so the two readings agree, and `doffset` 0. |
| PDS semantics the document leaves open | DOUTW's `bsize` read as which half of the 64-bit source goes to register `ao` (lower, upper) or both to `ao`, `ao + 1`; DOUTD and DDMAD `wordsize` ONE with `bsize` = dwords; the last-issue flag on the last data write of a program; END taken as ending the program; the vertex and instance index (PTEMP 0, 1) and the CCS values (WGID_X 0, WGID_Y 1, LID_XYZ 2, WGID_Z 3) read as 64-bit pairs; the program's data segment is the CONST bank loaded from the data address. The PDS model in the tests encodes the same reading, so only hardware can confirm it. |
| PDS programs not written | draw_indirect, pass-through (pt), fence and xfb_*: see the checklist (facts missing from the document). |
| USC smp_extb | `UscIsa.md` gives the backend variant `smp_extb` 3 bytes but fields in byte 3; the generator marks it unusable (`usc_pack` returns Unusable); smp_brief, smp_exta, smp_extab and smp_extabc cover the sampler forms. |
| USC alignment of a full penultimate group | when the penultimate group is already 32 bytes and the last group would not start aligned, there is no room for the padding: `usc_assemble` refuses (Invalid); the caller splits the group. The document does not say what to do. |
| USC code generation (section 11, `UscSemantics`) | `PvrRogueShaderBackend` (an `IShaderBackend`, contract 4.4) compiles ALU, bitwise, conditional and I/O programs (checklist), texture sampling (TEX / TXB / TXL) and the fragment position; KILL / KILL_IF and the face input return `ShaderError::Unsupported`; packed U8888 colour targets are done through `compile_for_targets`. KILL needs the ATST S2 word layout and FACE the value of face_orient, which the document does not give. |
| Fragment position: x_p / y_p and the TSP's z | The document lists the special registers x_p (97), y_p (100), x_s, y_s without their values. Taken from Mesa (consulted, not copied): gl_FragCoord.xy are read from x_p / y_p as binary32 window coordinates (Mesa selects x_s / y_s only for sample-rate shading, which this device does not offer as a feature: its multisampled programs run per sample but read the pixel's centre); z is the TSP's unclamped depth (OUTPUT_SEL tsp_unclamped_z_pres) placed after W in the TSP vertex and iterated 1D without perspective; w is the iterated 1 / w (rhw). Whether x_p holds the centre (x + 0.5) or the corner is not settled: Mesa's input-attachment lowering truncates it, which both give; the device's load program floors it so that both readings load the right texel, while a program reading IN[POSITION].xy sees whichever the hardware holds. The USC and TSP models are written to the same reading: to be confirmed on hardware. |
| Load program and partial renders | The background program that keeps the colour contents samples each target's memory through the TPU while the PBE of the same fragment job writes that memory at the end of each tile: each tile reads only its own pixels before its end-of-tile writes them, as Mesa's load op does; the document says nothing about the order. The same program resumes a partial render; the depth and stencil of a pass that neither loads nor stores them are not kept across a partial render (ISP_ZLSCTL forcezload / forcezstore follow the pass's own enables: the document does not say what a partial render does with them, and Mesa's handling was not read). |
| SMP facts the document leaves open | `UscSemantics.md` gives SMP's operand slots and modifiers but not: whether the layer of an array lookup follows the coordinates as a float (taken so: `.INTEGER` is a separate modifier), whether a cube lookup is SMP3D (taken so: three coordinates), whether PPLOD is needed for a LOD that differs per instance (set whenever a LOD is supplied), the channel order of the result registers (taken as R, G, B, A after the image's swizzle) and `smp_w` (left 0). The TEXSTATE size fields are taken as stored minus one (`MAX_SIZE` 16383 for a 14-bit field); the TPU model reads the same. To be confirmed on hardware. |
| Texture memory layouts | The document names the twiddled layouts (MEMLAYOUT) but does not define the twiddle order; the TPU model stores TEXTYPE 1D / 2D / 3D / CUBE texels linearly (the shader-backend tests' own layout). The graphics device uses the STRIDE texture type (linear rows) for its sampled images, with Mesa's reading (consulted, not copied) of what the document leaves open: STRIDE_IMAGE_WORD1 `stride` counts texels minus one (Mesa: the row's width in pixels minus one), num_mip_levels 1 for an image of one level, width and height minus one as for the other types. Mesa gives linear images one level (mipmapped ones are twiddled), so a linear image of several levels has no known layout: mipmapped textures are refused. To be confirmed on hardware. |
| Graphics device: textures | Readings this unit takes where the document is silent: rows of every colour image are 2 pixels apart (the PBE linestride's UNIT_SIZE; Mesa aligns linear images to its pbe_stride_align, 2 pixels unless the core has pbe_stride_align_1pixel), so the TPU's stride and the PBE's agree and an image drawn into can be sampled; the TPU needs no cache invalidation between a fragment job that wrote an image and a later one that samples it (the document names no TPU cache operation, and the device's passes are already ordered after each other's fragment jobs); SAMPLER_WORD0's maxlod and minlod in the 4.6 format the CLAMP enumeration gives (INTEGER_BITS 4, FRACTIONAL_BITS 6) and DADJUST's 5.8 around ZERO_UINT (both rounded to nearest); the SamplerDesc comparison is not encoded (cmp_mode 0), since the backend compiles no comparison lookup and the device's images are colour images. The TPU model is written from the same readings, so the tests cannot catch a wrong one: to be confirmed on hardware. |
| Graphics device: VDM context store / resume | The STATIC_RENDER_CONTEXT stream carries the VDM context store and resume task words (23 words); the document does not give the PDS programs they name. The device writes the stream with every value 0, so a geometry job that the firmware context-switches out cannot be resumed (the firmware's behaviour then is not stated). |
| Graphics device: varyings | Implemented with Mesa's reading (`src/imagination`, consulted for these facts only, not copied) where the document gives the DOUTI fields without their meaning: DOUTI `dest` counts coefficient sets of four registers (A, B, C and one unused); `f32_offset` counts 16-bit units of the TSP vertex; the TSP vertex is W (1 / w, OUTPUT_SEL rhw_pres) first, then the unclamped z (tsp_unclamped_z_pres, when the fragment program reads POSITION.z), and then the vertex program's UVS from dword 4 on, so varying slot k starts at TSP dword rhw + z + 4k; W is iterated {dest 0, offset 0, 1D, Gouraud} and FITRP divides by it; a perspective iteration stores the value times 1 / w; the provoking vertex of a flat iteration is FLAT_VERTEX0 (first) or FLAT_VERTEX2 (last of a triangle; Mesa uses VERTEX1 for fans, the device reads VERTEX1 as the last of a line); the coefficient program's data is at STATE_PDS_VARYINGBASE with its code after the 16-byte-aligned data, pds_varyingsize the data size and usc_varyingsize the coefficient registers in units of 16; STATE_VARYING0 counts the f32 values smooth (f32_linear, perspective-correct ones included), flat and npc, and the vertex outputs are laid out smooth then flat (npc unused: no interpolation modes). The ISSUE bit on the last DOUTI and the HALT end are as for the other DOUT programs. The TSP model in the host tests is built on the same reading, so these tests cannot catch a wrong reading; to be confirmed on hardware (hardware-test list). |
| Size units of the TA state and CR registers | The document says every `*_UNIT_SIZE` counts bytes. Mesa (consulted while reading the varyings) programs STATE_PDS_SIZEINFO1/2 (pds_uniformsize, pds_texturestatesize, pds_varyingsize, usc_varyingsize, pds_tempsize, usc_sharedsize) and the CR words PDS_BGRND3_SIZEINFO and EVENT_PIXEL_PDS_INFO in dwords (its sizes are register counts), while it uses bytes for the VDMCTRL and CDMCTRL sizes. The unit follows Mesa: those fields are written with `csb::set_register_bytes` (unit_size * 4 bytes), the control-stream sizes with `set_bytes`. The earlier code had them four times too large. To be confirmed on hardware. |
| Graphics device: depth bias table | The document gives ISP_DBIAS_BASE and STATE_ISPDBSC dbindex, not the entry layout. Taken from Mesa (consulted): 12-byte entries {constant factor, slope factor, clamp} as binary32, the constant used unchanged for a float depth buffer (the hardware scales it by 2^(e - 23)), ISPCTL dbenable for triangles only. Whether dbenable also biases LINE_FILLED_TRIANGLE (wireframe) is this unit's reading (the interface asks for it; Mesa has no polygon mode). To be confirmed on hardware. |
| Graphics device: stencil | Taken from Mesa (consulted): the ISPB word with stencil off (KEEP, KEEP, KEEP, ALWAYS) is the hardware default, so ISPB is sent only when it differs; with two-sided state the hardware's front words are those of clockwise triangles; sref in ISPA, the reference compared as (reference & mask) op (stored & mask). The memory layout the ZLS stores the stencil plane in (one byte a pixel, tile order or linear) is not in the document: the device allocates one byte a pixel of the tile-aligned extent after the depth plane and never reads it on the CPU (no depth copies are offered). |
| Graphics device: occlusion queries | Taken from Mesa (consulted): ISPCTL vistest / visreg per draw, ISP_OCLQRY_BASE in the VIS_TEST heap, the counters u32 per visibility register, FRAG get_vis_results. Whether the ISP adds into the counters or overwrites them is not stated: the device zeroes each pass's counters and gives each pass its own, so both readings give the same sums, except for a render the firmware splits into partial renders (the second fragment job of an overwriting ISP would lose the first's counts). On a multi-core core each core has its own copy at ISP_OCLQRY_STRIDE (Mesa sums them; Mesa leaves the stride unwritten for one core); the device writes no stride and reads core 0's only. |
| Graphics device: points and lines | Taken from Mesa (consulted): a point list drawn as OBJTYPE SPRITE_01UV, ISPA pointlinewidth as the width in 4.4 fixed point minus one (15 for one pixel), every vertex program given a PSIZE (Mesa adds 1.0 when the program writes none) with OUTPUT_SEL psprite_size_pres. Whether the hardware reads the UVS point size or pointlinewidth for SPRITE_01UV is not stated; the device sets both to one pixel. |
| Graphics device: vertex fetch at byte addresses | (Replaces the earlier "vertex fetch alignment" refusal.) `PowerVrRogue.ControlStream.md` gives DOUTD_SRC0 `sbase` as "address >> 0" (where DOUTU's `exe_off` is "address >> 2") and `PowerVrRogue.PdsIsa.md` gives DDMAD_FIELDS_ADDRESS / SRCADD_ADDRESS 39:0 with no ALIGNSHIFT, so the DMA address is a byte address. Mesa's Vulkan driver (consulted for this fact only) adds the attribute's byte offset to the buffer address unaligned. Read so: a DDMAD of `bsize` dwords delivers the 4 * `bsize` bytes from its address, little-endian, into consecutive registers. Not stated: that reading of an unaligned DMA, and whether such a fetch costs more; to be confirmed on hardware (hardware-test list). The fetch reads up to 3 bytes past an attribute, so every buffer is mapped 3 bytes longer than its size. |
| Graphics device: depth bias of point-filled triangles | glPolygonOffset's GL_POLYGON_OFFSET_POINT moves triangles drawn as points, so the device sets ISPCTL dbenable for OBJTYPE POINT_FILLED_TRIANGLE with that mode (and LINE_FILLED_TRIANGLE with the line mode). The document does not say that the ISP biases those object types (Mesa, consulted, enables the bias for OBJTYPE TRIANGLE only, having no polygon modes to serve). To be confirmed on hardware. |
| Graphics device: multisampling | Taken from Mesa (consulted, not copied) where the document gives the fields only: PBE REG_WORD0 `downscale` makes the PBE write the average of each pixel's samples (Mesa's PBE resolve, `pvr_setup_pbe_state` with down_scale for more than one sample), at the image's own linear address and stride; the pixel programs of a multisampled render run with DOUTU sample_rate FULL (Mesa: the draws' and the load-op kicks), the end-of-tile program per instance; PPP_CTRL `prim_msaa` is set for a primitive that covers pixels by their centres (Mesa sets it only for Bresenham lines, Vulkan's non-multisampled lines), so the device sets it for lines, points and a pipeline without `multisample`. Whether `prim_msaa` means exactly that, and whether a per-sample run of a program without varyings writes each sample the same colour (it reads only uniforms), are to be confirmed on hardware. A multisampled depth image is never stored: the ZLS layout of several samples a pixel (and whether ZLS_SUBTILE matters) is not in the document; a render the firmware splits into partial renders would need it (partial renders are not offered anyway). |
| Graphics device: copies on the CPU | `resolve_image` and `copy_image` are carried out by the CPU in their place among the commands: the encoder waits for the fragment job of the last pass submitted (the queue runs in order) and copies the linear pixels between the buffer objects (invalidated before the read, cleaned after the write), then goes on with the next commands. A transfer job (TQ_3D, section 11: "user space builds region headers and tile lists itself") would keep the copy on the GPU, but its region-header and tile-list layouts are not in the document. Correct order is kept (what was drawn before is copied, what is drawn after goes over the copy), at the cost of a wait inside `submit_start()` for each resolve or copy that follows a pass. |
| Graphics device: blending | How a fragment program reads the destination colour (the tile buffer) is not in the document: blending is refused (checklist). |
| Graphics device: facts taken from Mesa | Consulted, not copied, where the document is silent: STATE_PDS_SHADERBASE and PDS_BGRND0 shader_addr name a linked pixel program (data segment at the address, code CODE_OFFSET = 32 bytes after it); the fragment uniform upload goes at TEXUNICODEBASE with its data at UNIFORMDATABASE and pds_uniformsize / pds_tempsize, pds_tri_merge_disable set; the end-of-tile code lives in the EOT static area and the FRAG job carries only its data; EMITPIX reads PBE STATE_WORD0 in S0 and STATE_WORD1 in S2 (no ISS), the last one with FREEP and END; the CAM size table and instances per task (`vertex_cam_size`; UVS_VTX_ENTRIES is not in the device information, so Mesa's default of 144 is assumed); OUTPUT_SEL vtxsize = the vertex outputs (with the point size); PPP_CTRL wclampen, drawclippededges, clip mode front/rear with depth clip; the cull mode table; a discarding program as punch-through; the scissor words as x, x + width. The VDM block order per draw (PPP, PDS state, VDM state, index list) and TE_PSG region_stride rounded up to 4 KiB for one layer are this unit's readings. All to be confirmed on hardware. |
| Volcanic firmware and device | Everything of the Volcanic document up to the device path is done against models (checklist). No Volcanic firmware image is published (the document's section 19), so nothing has booted a real one; the board model validates the driver against the document only. |
| Volcanic job submission | Not offered (no `graphics_device()` for a Volcanic core): the document says the per-job command payloads (geometry, fragment, compute, transfer command structures and their client CCB layout) are not public, so a Volcanic instance identifies, boots and keeps its firmware alive but runs no work. |
| Volcanic detection power cycle | The Rogue device powers the core up to read CORE_ID and powers it down again before the Volcanic device starts it a second time (one extra power cycle at start, costing a few milliseconds); the shared reading would need the two device classes merged. |
| Volcanic SOC clock | `PvrRogueVolcanicDeviceConfig::soc_clock_hz` is 0 from the registration: the document names the SOC clock in SYSINIT but no devicetree property or clock name for it. The value 0 is written; whether the firmware needs it for its timers is not stated (hardware test). |
| Volcanic safety events | Their reason (watchdog, ECC corrected / uncorrected, lockstep) is recorded and counted; the document says the firmware recovers from them by itself, so the host resets nothing. |
| Volcanic multicore | The domain read (section 3) is informational: the unit drives the primary core only, as the document's host side does; a GPU_COUNT of 0 or above 8 is reported as one core. |
| Volcanic firmware file decisions | an info-version-1 header is refused (it carries no DDK version, so the structure layouts cannot be shown to match); the driver's own build is described as the DDK default build of 26.1 with only RGX set (`VolcanicDriverBuild`), since the layouts come from that build; the RISC-V boot data's reserved word and the 40-byte shape's two unused words are left as the image has them. |
| Volcanic quirks of an unlisted revision | the DDK tables key configurations by B.N.C and quirks by core file; for a V the tables do not list, the unit takes the union of the quirks of the rows with the same B.N.C (only 35.x.1632.23 rows differ, by BRN71157, which has no host action). |
| Volcanic slave boot without the fabric coherency test | step 18 says to run the DDK's fabric coherency test before starting thread 0; the document does not describe the test, so `meta_slave_boot` starts the thread directly and the caller decides when slave boot is wanted. Master boot is the default. |
| Volcanic start step 15 | the cache-snooping set-up is platform dependent and has no GPU register in the document; nothing is written. |
| Volcanic META slave port on HSV 1 MRUA cores | the address goes to MSLVCTRL0 (0x3080), as the DDK's run-time path and section 6's advice; the start/stop path's MSLVCTRL1 use is taken as a slip (hardware test). |
| Volcanic ECC RAM init order | the step "release the META from reset" is read as SOFT_RESET = 0 (the wrapper bit cleared), and SOFT_RESET = GARTEN afterwards, as step 5 of the RAM initialisation says. The multicore event reduce and FAULT_FW enable are taken as part of the `ECC_RAMS` step 9 (section 1 ties the FW fault events to ECC_RAMS). |
| Volcanic FWCORE_DMI_DMCONTROL copy | the `GVNO_EQ16` copy (0x1F93C0) is used for HSV >= 4 with 16 OS IDs, the `HOST_SECURITY_GEQ4` copy with 8; the document's table names the copy by HSV. |
| Firmware services beyond Linux (`PowerVrRogue.FirmwareServices.md`) | Implemented as the document describes them, but the document says none has been tried against the linux-firmware images (hardware-test item 7). Where the unit now differs from Linux by default: `sysinit.reg_cfg_fw_addr` names an (empty, disabled) register-configuration object instead of 0, and time-correlation entries are written. Partial-render buffers, SLC flushes, register lists and clock changes happen only when asked for. HWPerf (`hw_perf_filter` 0) and virtualisation (OS 0) stay off: see the checklist. |
| Partial-render buffer objects uncached | The document calls `rogue_fwif_prbuffer` "firmware-cached"; like every other object of this unit it is mapped device-uncached (see "Image objects uncached"), so the host's writes need no firmware cache flush. |
| Resident partial-render buffers | A buffer that is not on demand must lie inside one existing mapping of the user's VM context; the document says only "0: always backed". Its BO flags must be 0 (the user's mapping has its own). |
| ZS requests for a buffer in that state already | A BACKING request for a backed buffer and an UNBACKING request for an unbacked one are answered done = 1 without a change; the document does not say. A request for a resident buffer is answered done = 0 (nothing to back). |
| Time correlation: one host clock, a 1 s period | The driver has one clock (`ITimeSource`, microseconds): `os_timestamp` and `os_mono_timestamp` both carry it in ns. The document says "periodically" without a period; 1 s is used. |
| Register lists after a soft reset | A soft reset does not zero the objects, so nothing is replayed; whether the firmware keeps the lists' enable state across its restart is not in the document. A hard reset zeroes them and the host sends every record and ENABLE again (the replay's failure is counted, not acted on). |
| Clock change force idle | step 1 is "optionally" in the document; the unit always forces a powered core idle first. A clock change that fails after the SoC switched (no power-sync answer) leaves the new rate in place and returns PowerTimeout. |
| Multicore window | the core's register window comes from the devicetree (`reg`); banks past its end are reported unreadable rather than mapped separately. The capability bits are reported (`multicore()`); the document says user space chooses the cores per job, and no DEV_QUERY for them exists in section 17, so none is offered. |
| LOGTYPE_UPDATE | `make_log_type_command()` builds it, but nothing sends it: the trace log type is fixed at init (no debug interface in this OS to change it at run time). |
| USC group compositions | UscSemantics.md gives what each phase computes but not which source slots, ISS selectors and feed-throughs an operation's group uses, nor the special-constant values. They were read from Mesa's `pco_map.py` / `pco_internal.h` (consulted, not copied): FADD / FMUL / FMAD / MBYP / UNPCK / MADD32 read S0..S2 into FT0 with W0 = IS4 = FT0; RCP / RSQ / LOG / EXP write W0 themselves; MIN / MAX bypass S0 / S3 into FT0 / FT1, test IS1 = FT0 against IS2 = FT1 (phase-2 end set) and MOVC takes FT0 or IS4 = FT1; a select tests IS1 = FTE = IS0 = S1; a comparison sets FT2 with PCK `zero` and MOVC takes FTE or FT2; CEIL compares x with floor(x) + -0; PCK reads IS3 = FTE = IS0 = S2; UVSW writes W0 = IS4 = FTE = IS0 = S0; FITR reads the coefficients at S0, W at S2, the destination register at S3; every main group carries an ISS byte; SC0 = 0, SC1 = 1, SC64 = 1.0f, SC141 = -0.0f, SC143 = 0xFFFFFFFF. A Rogue core would confirm them; the instance model is written to the same reading. |
| USC precision | Rounding of FADD / FMAD (fused or not), the precision of RCP / RSQ / LOG / EXP, and NaN in tests are NDA material (UscSemantics header). The model computes them in host single precision; SIN / COS are a degree-15 polynomial after reduction to one turn (error below 2e-6 for small angles). |
| USC register contract | The coefficient layout (W at set 0, varying slot j component c at set 1 + 4j + c), the UVS layout (position, slots, point size) and the vertex-input layout (IN[i] at VI 4i) are the backend's choice, published in the target words; the graphics device programs the vertex PDS program to match (IN[i] at VI 4i); the PPP varying words and the coefficient program follow it (open gap "Graphics device: varyings"). |
| Volcanic RISC-V firmware addresses | Volcanic section 8 says the RISC-V heap differs from Rogue's but gives no region numbers; the DDK's `rgxfwutils.c` (consulted, not copied) puts uncached objects at `offset + (4 << 28)` and cached ones at `offset + (12 << 28)`, which the unit uses. Every interface object is uncached. |
| Volcanic SYSINIT remap descriptors | `sPrivDataRemap`, the code and data remap arrays are left 0: the DDK's kernel driver never writes them (only prints them), the firmware fills them. |
| Volcanic page-table parity | MH_PARITY (72.2.408.4039 only): the document names PT_PARITY but not its rule; the DDK's `_SetupPTE` sets bit 63 to the parity of (virtual ^ physical) of the page, which the unit writes for every firmware page. Firmware pages use AXCACHE 0 (the document gives no value). |
| Volcanic RAC count | The ray-acceleration cluster count is not in the document: the DDK's `rgxbvnc.c` gives RAY_TRACING_ARCH > 1 ? (RT_RAC_PER_SPU ? NUM_SPU : 1) : 0. NUM_UNITS_CHANGE carries the RAC mask only on POWER_ISLAND_VERSION >= 3 (else 0), and RUNTIME_CFG starts with the available units ANDed with the core's (the DDK's init). |
| Volcanic HWPerf, BVNC feature flags | OSINIT's HWPerf fields and SYSINIT `sBvncKmFeatureFlags` are left 0 (HWPerf off, as on Rogue; the firmware reads the feature flags only on a debug build). |
| Volcanic POW answer | The firmware model answers each POW request at once and the power-sync word with 1; on hardware the answer comes after the firmware's own transition. |
| Hardware-test list (section 19) | No Rogue core is reachable here: no QEMU machine models one and the hardware-in-the-loop machine is an x86 Framework Desktop. Every item stays untested. |

## Integration requests

### R1: a per-level entry width in `driver::PageTableBuilder`
- File: src/Hardware/Driver/PageTableBuilder.hpp (`PageTableShape`, `PageTableBuilder`)
- Change: replace `uint8_t entry_bytes` by `uint8_t entry_bytes[kMaxLevels]` (one width per level, 4 or 8), and make
  `table_bytes(level)` and the entry loads and stores of `PageTableBuilder` use `entry_bytes[level]`.
- Why: the Rogue MMU has 32-bit page-catalogue entries and 64-bit directory and table entries (section 9); the shared builder has one
  width for every level.
- Without it: the unit keeps its own walker, `PvrRogueAddressSpace` (PvrRogueMmuTest, PvrRogueVmContextTest); nothing is missing.

### R2: a 64-bit `driver::RegisterField`
- File: src/Hardware/Driver/RegisterSpace.hpp (`RegisterField`)
- Change: add `struct RegisterField64 { uint8_t shift; uint8_t bits; constexpr uint64_t mask() const; constexpr uint64_t
  place(uint64_t) const; constexpr uint64_t take(uint64_t) const; }` (mask defined for `bits` up to 64 and `shift` up to 63).
- Why: `RegisterField::mask()` is 32-bit and undefined for shifts of 32 and more; many Rogue registers are 64-bit with fields above bit
  31 (`SOFT_RESET`, `MIPS_WRAPPER_CONFIG`, `FWCORE_ADDR_REMAP_CONFIG`, `AXI_ACE_LITE_CONFIGURATION`).
- Without it: `generate_registers.py` emits the unit's own `reg::Field` with 64-bit masks; nothing is missing.

### R3: TgsiParse in the RISC-V kernel
- File: cmake/riscv64.cmake (the kernel source list)
- Change: add `src/Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.cpp` and `src/Emulation/SoftFloat.cpp` (if not already listed), as
  `cmake/aarch64.cmake` does.
- Why: `PvrRogueShaderBackend::compile` parses TGSI text through `gpu::shader_parsed_source` (contract 4.4); the unit is built for RISC-V
  (TH1520, SpacemiT) and the RISC-V kernel does not compile the parser, so the link would miss `gcn::parse_tgsi`.
- Without it: the unit's sources compile for RISC-V (the check compiles objects only); a RISC-V kernel that links the unit needs it.

### R4: compute programs in the shared TGSI dialect
- File: src/Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.hpp / .cpp (`gcn::TgsiShader`, `gcn::parse_tgsi`)
- Change: accept a `COMP` header (with `PROPERTY CS_FIXED_BLOCK_WIDTH / HEIGHT / DEPTH`), `DCL BUFFER[n]` (and `DCL MEMORY[n], SHARED` for a later
  group-shared stage), the system values `DCL SV[n], THREAD_ID` / `BLOCK_ID` / `GRID_SIZE` / `BLOCK_SIZE`, and the instructions `LOAD dst, BUFFER[n],
  offset`, `STORE BUFFER[n], offset, value` and the `ATOM*` family, recording a `compute` flag, the block size, the buffers declared and a new
  `TgsiFile::Buffer` / `TgsiFile::SystemValue` in `TgsiSrc` / `TgsiDst`; `ShaderBackendStage::Compute` sources then reach every backend.
- Why: `ShaderModuleDesc::tgsi` is the only program text a GPU device gets (contract 4.4); the parser knows VERT and FRAG only, so no backend
  can compile a compute program (the Rogue unit has the CDM stream, compute contexts and the compute PDS program waiting for it).
- Without it: the unit offers no kFeatureCompute (checklist gap "Compute"); nothing else is missing.

### R5: which input an interpolation word of a TGSI module names
- File: src/Graphics/Graphics3D/IGraphicsDevice.hpp (`ShaderModuleDesc::interpolation`, `kFeature3InterpolationModes`)
- Change: say for TGSI modules which fragment input entry i describes (for example: the input declared `GENERIC[i]`, or the i-th `IN` register
  that is neither POSITION nor FACE), as the software device's FragmentContext defines it for its own varyings.
- Why: the Rogue backend can iterate an input without perspective (DOUTI perspective 0, FITR without W) or at the centroid (FITR `iter_mode`
  centroid), but cannot tell which TGSI input a word belongs to.
- Without it: kFeature3InterpolationModes stays clear and non-zero words are refused (Unsupported); nothing else is missing.

## How to check

```
python3 -I src/Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/generate_registers.py
python3 -I src/Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/generate_fwif.py
python3 -I src/Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/generate_streams.py
python3 -I src/Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/generate_csb.py
python3 -I src/Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/generate_pds.py
python3 -I src/Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/generate_usc.py
python3 -I src/Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/generate_volcanic_registers.py
python3 -I src/Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/generate_volcanic_cores.py
python3 -I src/Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/generate_volcanic_fwif.py
python3 -I src/Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/generate_user_quirks.py
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue --clean
```

The first regenerates `PvrRogueRegisters.hpp` (it must not change; `generate_fwif.py` likewise regenerates `PvrRogueFwif.hpp`); the
`generate_streams.py` regenerates `PvrRogueStreams.hpp`, `generate_csb.py` `PvrRogueCsb.hpp`, `generate_pds.py` `PvrRoguePdsIsa.hpp`,
`generate_usc.py` `PvrRogueUscIsa.hpp`, `generate_user_quirks.py` `PvrRogueUserQuirks.hpp`); the last compiles the unit for AArch64 and
RISC-V with no warnings (42 sources; the graphics device is empty on AArch64) and runs PvrRogueDeviceInfoTest, PvrRogueFirmwareTest, PvrRogueMmuTest, PvrRogueStartStopTest, PvrRogueFirmwareMemoryTest,
PvrRogueFwRuntimeTest, PvrRogueDeviceTest, PvrRogueVmContextTest, PvrRogueStreamTest, PvrRogueContextTest, PvrRogueFreeListTest,
PvrRogueJobTest, PvrRogueQueryTest, PvrRogueControlStreamTest, PvrRoguePppStateTest, PvrRogueRenderTargetTest, PvrRoguePdsTest,
PvrRogueUscTest, PvrRogueFwServicesTest, PvrRogueVolcanicTest, PvrRogueShaderBackendTest, PvrRogueVolcanicFirmwareTest,
PvrRogueVolcanicFwRuntimeTest, PvrRogueVolcanicDeviceTest, PvrRogueStreamWriterTest, PvrRogueRenderStateTest and PvrRogueGraphicsDeviceTest (no
threads: `KernelStubs.cpp` and `Sync.cpp`), PvrRoguePowerTest, and PvrRogueFwRuntimeThreadTest and PvrRogueDeviceThreadTest (real threads, both
also run under `-fsanitize=thread`, see the open gaps) with ASan and UBSan.
One test: `scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue --test PvrRogueDeviceTest`.

Reviewer run (2026-12-30, after wave 2 pass 6): `--clean`: `compile aarch64: ok (42 sources, 0 warnings)`, `compile riscv64: ok (42 sources, 0
warnings)`, all thirty tests passed; the generators reproduce every generated header byte for byte, and the 376 register rows of
`PowerVrRogue.Registers.md` match `PvrRogueRegisters.hpp` in offset and width (script). `[[nodiscard]]` added to
`PvrRogueFreeListRegistry::on_grow` / `on_reconstruct` and `PvrRogueObjects::move_to_dead` (every caller already checked them); the check passed again.

Earlier run (2026-12-30, wave 2 pass 6: the fragment position, passes that keep their colour contents, the partial-render resume): `compile
aarch64: ok (42 sources, 0 warnings)`, `compile riscv64: ok (42 sources, 0 warnings)`, all thirty tests passed (PvrRogueShaderBackendTest 1145
checks with `test_fragment_position`, PvrRogueGraphicsDeviceTest all passed with its new `test_load_contents` group and the position block of
`test_varyings`). No generated header changed.

Earlier run (2026-12-30, wave 2 pass 4: varyings, register size units): `compile aarch64: ok (42 sources, 0 warnings)`, `compile riscv64: ok (42
sources, 0 warnings)`, all thirty tests passed (PvrRoguePdsTest with `test_coefficient_loading`, PvrRogueShaderBackendTest 1105 checks,
PvrRogueRenderStateTest 133 checks with the register size units, PvrRogueGraphicsDeviceTest all passed with its new `test_varyings` group).

Earlier run (2026-12-30, wave 2 pass 3: multisampling, resolves, image copies): `compile aarch64: ok (42 sources, 0 warnings)`, `compile riscv64: ok
(42 sources, 0 warnings)`, all thirty tests passed (PvrRogueRenderStateTest 130 checks, PvrRogueGraphicsDeviceTest all passed with its new
`test_multisample` group). `generate_user_quirks.py` was run again for the new `max_multisample` column; the other generated headers are unchanged.

Earlier run (2026-12-30, wave 2 pass 1: vertex formats, lines and points, fill modes, depth feedback, stencil, depth bias, occlusion queries):
`compile aarch64: ok (42 sources, 0 warnings)`, `compile riscv64: ok (42 sources, 0 warnings)`, all thirty tests passed
(PvrRogueShaderBackendTest 1077 checks, PvrRogueGraphicsDeviceTest all passed with its two new groups).

Previous run (2026-12-29, reviewer pass after pass 6): `--clean`: `compile aarch64: ok (42 sources, 0 warnings)`, `compile riscv64: ok (42 sources,
0 warnings)`, all thirty tests passed; after the address-range fix PvrRogueGraphicsDeviceTest passed again on its own. The generators were run
again and reproduce every generated header byte for byte; the 376 register offsets of `PowerVrRogue.Registers.md` whose names map directly were
compared with `PvrRogueRegisters.hpp` by script (no difference). PvrRogueDeviceThreadTest under `-fsanitize=thread` (two threads submitting jobs that wait on each other), last
run in the previous pass (this pass added no threaded code): passes, the same 2 reports on FWCCB memory shared with the firmware model, none in
the unit's code.

On real hardware look first at the boot-log line of the instance: `running: BVNC <B.V.N.C>, <processor> firmware <major>.<minor>,
interrupts|polled`, or the failure text naming the step (`no power: ... (clock_enable core: ...)`, `firmware did not boot`, ...).
