# Apple AGX GPU (G13, G14): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/Apple/Agx` (manifest `Driver.unit`, name `Agx`, built into the AArch64 kernel only)
is written from [docs/Hardware/Apple/Agx.md](../../Apple/Agx.md) and its companions `Agx.Firmware.md`, `Agx.Structures.md`,
`Agx.Opcodes.md` and `Agx.Formats.md`. It is in bring-up (the checklist below says what exists). It is registered
(`register: hardware::agx::register_agx`, description `agx`, kind Gpu, every compatible of 1.1 in both spellings): on an AArch64 kernel
each `apple,agx-*` node gets an `AgxInstance`, whose `start()` runs the firmware bring-up and attaches the render node. **Nothing in it
has run on hardware**; the parts that exist are complete against register models and device models written from the document.

## Checklist

Bring-up order. `[x]` done and tested, `[ ]` remaining, `[gap]` recorded under Open gaps with its cause.

### A. Identification and resources (Agx.md 1, 4, 5.2, 8.1, 8.3)

- [x] A1 Chip table (1.1): SoC, generation, variant, compatibles (mainline `apple,agx-g13g` family and the Asahi `apple,agx-t8103`
  family), dies, cluster and core maxima, product name, chip class (G13G/G13X/G14G/G14X) and "needs G13X coherency".
- [x] A2 Per-chip configuration (Agx.Firmware.md 11): every scalar item, the array items (float items as IEEE bit patterns), the
  I/O-mapping table, generated from the companion by `generate_tables.py` into `AgxChipConfig.hpp`.
- [x] A3 Identification registers (1.2, 5.2): ID_VERSION decode, revision codes, variant codes (P/G/S/C/D), cluster count (G13/G14
  and G14X), cores and GPs per cluster, core masks cut per cluster (ENODEV and EIO cases), check against the chip maxima and the
  compatible's generation and variant; the firmware revision enumeration (A0 = 1 ... C1 = 6, G14X B1 reported as B0).
- [x] A4 Firmware version selection (8.1): from the three version cells (reading them from the device tree is A6), the 12.3.1 and
  13.6.1 aliases, the five accepted layout combinations, everything else refused; the non-offset differences of the 8.1 table
  (device-control and statistics message sizes, device-control tags per version, RunWorkQueue padding, I/O-mapping entry counts,
  pending-stamp info field layout). The InitData version words belong to D2.
- [x] A5 Fault register decode (5.2): FAULT_INFO fields, G14X FAULT_ADDR, every fault unit code and name per generation.
- [x] A6 Device-tree binding (4.1, 4.2): `asc` and `sgx` ranges with their minimum sizes, the mailbox through `mboxes` (enabled, a
  window of at least 0x840 bytes), its four interrupts by name (by the binding's order when unnamed; a missing one is absent and the
  unit polls), the six memory regions by `memory-region-names` (each once, minimum sizes, `pagetables` 16 KiB aligned, m1n1's
  `debug,<name>-size`), `apple,firmware-compat` then `apple,firmware-abi`, the power domain through `IResourceControl`
  (`power_on(device, "")`; Unsupported leaves it as the bootloader did), DMA mask from `uat_oas`. Regions are resolved from the
  devicetree (`AgxFdtRegionResolver`), since reserved-memory nodes are not bus devices (see Integration requests R1).

### B. Coprocessor and mailbox (5.1, 6.1, 6.2, 14.1)

- [x] B1 ASC control block: CPU_CONTROL.RUN set by read-modify-write (5.1).
- [x] B2 asc-mailbox-v4 send: FULL poll every 100 us, 500 ms timeout, write barrier, SEND0 then SEND1 (6.1).
- [x] B3 asc-mailbox-v4 receive: drain while not EMPTY, RECV0 then RECV1, endpoint in bits 7..0, read barrier (6.1).
- [x] B4 RTKit message encodings (6.2): every management type, buffer requests (normal and OS-log layouts), syslog INIT/LOG,
  power states.
- [x] B5 RTKit boot handshake (7.2 step 13): HELLO and version negotiation (11..12, refusal), EPMAP with replies, START_EP of every
  discovered system endpoint, IOP and AP power ON with 1000 ms waits, refusal of a wrong acknowledged state.
- [x] B6 RTKit system endpoints: buffer requests (allocate, or refuse a nonzero IOVA the unit cannot map), syslog entries and their
  echo, I/O-report echo, crash-log buffer then crash, OS-log buffer; messages to application endpoints only while running.
- [x] B7 RTKit shutdown sequence of 15.3 (application endpoints stopped, AP QUIESCED, IOP QUIESCED) for `stop()`.
- [x] B8 Mailbox interrupts: `recv-not-empty` through `IInterruptLines`; the fast routine empties the FIFO (the v4 mailbox has no
  acknowledge register and the line is level-triggered) into a lock-free 1024-entry ring and signals `DeferredWork`; polling when
  `attach()` is refused, no line is named, or an attached line never fires (10 ms watchdog in the wait loops); pumping when no
  thread can start. `send-empty` is not attached: a full send FIFO is polled every 100 us (the other way 6.1 allows; see Decisions).

### C. GPU MMU (9.1)

- [x] C1 UAT entry formats (9.1.1): table and page entries, attribute indices, AP/UXN/PXN permission table, the named protections.
- [x] C2 UAT page tables: three levels of 2048 x 8-byte entries, 16 KiB pages, an externally given root (the firmware's upper table
  lives in the `pagetables` region), map/unmap/translate, tables allocated as 16 KiB device memory, rollback on allocation failure.
- [x] C3 TLB invalidation operands (9.1.4): vmalle1os, aside1os, vae1os and rvae1os with the scale/units encoding, the range split
  advancing its start address (the document's fix of the Asahi quirk); kernel implementation with the AArch64 instructions.
- [x] C4 Handoff structure (9.1.3): initialisation, the 1000 ms wait for magic_fw, the Dekker lock, cur_slot, flush slots.
- [x] C5 TTB slots (9.1.2): context 0 install, user context bind/unbind (G14X TTB1), refusal to rebind the running context.
- [x] C6 Firmware-cached unmap flush (9.1.4): firmware-visible cached pages remapped uncached (permissions kept) and invalidated, slot
  64 for the firmware context or the user context's slot only while cur_slot is that context and its TTB0 still the VM's (under the
  handoff lock), per-slot mutex, slot state 0 then address/size/state 1, the FwCtl message {address, 0, slot, pages, 2}, the FWCTL
  doorbell on endpoint 0x21, the read-pointer wait, state 2 required then 0; ranges of 0x10000 pages or more split; a failed flush keeps
  the range mapped uncached. Wired into `AgxFirmwareSpace::unmap` and `AgxVm::unmap` (`set_cache_flush`); the bring-up (D5) attaches it.
- [x] C7 Kernel address space (9.1.5): the five kernel heaps (private, GPU read-only, shared, shared read-only, GPU) with 0x80-byte
  granularity, alignment up to 16 KiB and chunk growth; deferred frees of the cached heaps with the 16 MiB / 2048-object flush limits;
  the RTKit and timestamp windows, MMIO windows with guard pages, the buffer-manager control page mapped in both halves; the upper
  root in the `pagetables` region cleared from entry 2, TLBI before the context 0 install.
- [x] C8 User VMs (9.1.6, 17.3): window 0x4000..0x7f_ffff_8000, reserved zero page at 0x7f_ffff_8000, per-VM kernel heaps in the
  kernel range (GPU-shared lower, firmware-private upper), every VM_BIND rule (EINVAL cases, kernel-range overlap, READ/WRITE
  protections, SINGLE_PAGE, unbind), replacement of existing mappings, rollback, ASID invalidation while bound, destroy refused
  while bound.

### D. Firmware data and channels (8, 10.9)

- [x] D1 Firmware structure layouts per combination generated from Agx.Firmware.md 1 to 10 by `generate_layouts.py` into
  `AgxFirmwareLayouts.hpp` (85 structures, 1496 fields: offset, extent, element width and count per combination; every condition checked
  against the presence columns, no overlaps, sizes of nested structures per combination). `AgxFwView` writes them with sticky failure
  (absent field, index past the array, value too wide, misaligned atomic, memory too small).
- [x] D2 InitData tree with the values of Agx.Firmware.md 12 (generated by `generate_initvalues.py` into `AgxInitValues.hpp`: 11
  tables, 333 rows, 112 quantities) and the derivations of 8.4 and 8.5 in soft-float (`AgxFloat.hpp`); the power properties of 15.2
  read from the devicetree with their defaults and every EINVAL case (`AgxPower.hpp/.cpp`); the HwDataShared2 curves of the G14 chips,
  T81xx data, power zones, leakage coefficients, CS/AFR states, the objects of 8.4 in their heaps, rings and channel states, the firmware
  log payload, the buffer-manager control page, rollback on any failure.
- [x] D3 Channels: ring states (channel and FwCtl layouts), send with zero fill, `dsb sy` and release store, full-ring wait, consume
  wait (10 ms busy, 5 ms, 1000 ms), receive drain with corrupt-index detection; the endpoint 0x20/0x21 message encodings.
- [x] D4 I/O windows (7.2 step 10) and the SRAM mapping: every non-empty slot of the chip's table, per-die copies 0x20_0000_0000 apart
  and `count` copies `stride` apart in one window with a guard page, device attribute, read-only unless writable, recorded in HwDataB's
  `io_mappings`; SRAM into `sgx_sram_ptr` from 13.0b4.
- [x] D5 Firmware bring-up (7.2 steps 2 and 4 to 16, `AgxGpu::start`): resources, ASC window, UAT regions, handoff, firmware address
  space, identity, event stamps, InitData, channels, the Initialize device-control message, the RTKit boot (polled), the GPU endpoints,
  INIT on 0x20, the doorbell setup, then the interrupt path and the cache flush; each failure is named and undoes what was done.
  Device-control encoders for every tag and both DestroyContext layouts, `device_control()` (send, DEVCTRL, 1000 ms consume wait,
  serialized), the calibration comparison, `stop()` (RTKit shutdown, then a teardown that clears the firmware tables before freeing).
- [x] D6 RX doorbell dispatch in the order of 10.9 (firmware log sub-rings, kernel trace, statistics, event), the event message decoder
  (Fault, Flag, Timeout, GrowTVB, ChannelError), the firmware log, kernel trace and statistics decoders with truncation and bit-flip
  cases; see Open gaps for what came from the reference.

### E. Work submission (10.10 to 10.16)

- [x] E1 Event stamps: 128 slots, values in 0x100 steps with signed comparison (wrap-safe), slot reuse (preferred slot, else the
  least recently released), owner checks, the flagged-slot decode of event messages.
- [x] E2 Work queues (`AgxWorkQueue.hpp/.cpp`): the shared GpuContextData, NotifierList, Notifier and Threshold (`AgxQueueContext`);
  per work queue the 0x500-entry ring, RingState, 0x2c18-byte buffer, QueueInfo with its priority record; user to firmware priority;
  reserve (slot, ring room, the 127-value limit) and submit (ring, cpu_wptr release, RunWorkQueue with is_new, the pipe doorbell);
  the event router completing by Flag masks and stamps, cpu_freeptr, slot release, failing a slot up to a value and failing all.
- [x] E3 Microsequences (10.11): `AgxMicrosequenceBuilder` (op headers, sizes per combination from the generated layouts, the 0x400 limit,
  restart offsets), a bounded walker that ends at RetireStamp and refuses unknown or truncated ops, user attachments (decode, limits,
  cache-line rounding), JobMeta, EncoderParams, timestamp pointers, event info, the G14X 128-entry register list (`AgxJob.hpp`).
- [x] E4 Tiler heap (10.13) (`AgxTilerHeap.hpp/.cpp`): Info, BlockControl, Counter and Stats, the page and block lists, 128 KiB blocks
  aligned to 32 KiB, the limits (6579 / 2193 blocks), growth from the statistics and to a render's minimum (Info only while no render is in
  flight), the 127 buffer-manager slots (previous slot preferred, Busy when all are held), InitBuffer when the slot or the block count
  changed, GrowTVB growth by 10 blocks for the slot's heap (`AgxBufferManager::grow`), the TPC buffer and its retirement, the per-render
  scene buffers for one and several clusters and G14X. Receiving GrowTVB from the event ring and sending GrowTVBAck is E8.
- [x] E5 Render commands (10.14), tiling geometry; G14X register arrays (10.16) (`AgxRender.hpp/.cpp`, `AgxTiling.hpp/.cpp`): the 240-byte
  user command (decode, the validation of 10.14), the derived values (tile and utile configuration, ISP control, background values,
  tiling control, `frg_tilecfg`), RunVertex and RunFragment with their JobParameters (G13 and G14 variants, the cluster pointers only on
  G13), TilingParameters, the 57- and 67-entry G14X register lists, the vertex and fragment microsequences (Start, Timestamp, WaitForIdle
  or WaitForIdle2, Finalize with its restart offset, RetireStamp), ScenePointers, user timestamps and attachments, the internal Barrier
  (fragment waits for vertex) and the InitBuffer as ring entries ahead of their command (`AgxQueuedCommand::prefix`), the per-heap
  kernel buffer (`AgxTilerHeap::kernel_buffer_gpu`).
- [x] E6 Compute commands (10.15) (`AgxCompute.hpp/.cpp`): the 64-byte user command (decode, validation), RunCompute with its job parameters,
  the G14X register list, the preempt buffer, JobTimestamps, the microsequence (StartCompute, Timestamp, WaitForIdle or WaitForIdle2,
  FinalizeCompute, RetireStamp), submitted through a work queue.
- [x] E7 Barriers between work queues; submit splitting rules (10.2) (`AgxSubmit.hpp/.cpp`): the SUBMIT command-buffer parser with every
  check of 17.4 (and the per-command checks of 10.14/10.15), attachment scope, flush_stamps on the last command of each kind, barrier
  resolution against the subqueues' previous and in-submit events, the user Barrier (uuid 0xffff_bbbb, type 1) as a prefix ring entry,
  and the splitting rules (renumbering, 0xFFFF to 0 in the last chunk, in-syncs first, out-syncs last).
- [x] E8 Completion through the event ring; fences (`AgxRecovery.hpp/.cpp`, `AgxSubmit.hpp/.cpp`): `AgxEventHandler` takes Flag (complete by
  stamps), GrowTVB (`AgxBufferManager::grow`, then GrowTVBAck with FwStatus `halt_count`, also after a failed growth); `AgxSubmitTracker` is
  the submit's fence (2 completions per render, 1 per compute, the first error wins, abandon for commands never queued, stale cookies
  ignored). Who calls the handler from `IAgxGpuListener::event` is the device layer (G6).

### F. Errors, recovery, power (14, 15)

- [x] F1 Fault and timeout handling (`AgxEventHandler`): the fault registers (EIO with bit 0, ENODATA without), the Globals
  `pending_stamps` walk with both info encodings (commands at or below the wait value failed, the entry cleared; on a timeout the culprit
  gets ETIMEDOUT or EIO and every other slot ECANCELED), FwStatus `halted` polled without sleeping for 100 ms, then `halted` = 0 and
  `resume` = 1 with full barriers; TimedOut and no writes when it never halted.
- [x] F2 Channel error: the slot failed up to the value with EIO, then RecoverChannel {pipe type, the owning queue's QueueInfo, value} on
  device control (the owner looked up before the failing releases the slot); NotFound when no queue owns the slot.
- [x] F3 Firmware crash: `crashed()` fails every pending command with NoDevice (ENODEV) and `refused()` is true from then on; every later
  event is answered NoDevice. (`AgxGpu` already refuses device control and sends after a crash.)
- [x] F4 Lazy DestroyContext and the object-cache flush: `AgxGpu::retire_context` lists a GpuContextData (up to 64; more is destroyed at
  once), `before_kernel_allocation()` sends DestroyContext with the bytes the firmware left, frees each only once taken, then flushes
  the object cache when 2048 private objects were freed. (Calling it before each kernel allocation is the job of the SUBMIT ioctl path, G1/G6.)
- [gap] F5 Suspend/resume (15.3): see Open gaps (no source gives the sequence that restarts the GPU firmware after an RTKit sleep;
  `suspend()` returns a failure until it is proven on hardware).

### G. User interface and upper layers (11, 17)

- [x] G1 `drm_asahi` structures and validation (17.1 to 17.5), parameters (17.2): every ioctl number and argument block with its exact
  size, pads, flags, alignment, VM window and overflow checks (`AgxUapi.hpp/.cpp`); GET_PARAMS (the 592-byte params_global from the
  identity, SOFT_FAULTS when the fault control is the default 0xb, written as the prefix the size asks for), GET_TIME (24 MHz ticks to
  ns), VM_CREATE/VM_DESTROY, VM_BIND (bind, single-page, unbind; elements of any stride, a longer element's tail must be zero),
  GEM_CREATE (writeback, VM-private), GEM_MMAP_OFFSET and the mmap lookup, GEM_BIND_OBJECT (timestamp objects in the firmware's
  timestamp window), QUEUE_CREATE/QUEUE_DESTROY (user context, three work queues, tiler heap, lazy DestroyContext), SUBMIT (command
  buffer and syncs read from user memory, in-syncs waited for, render and compute commands built and queued fragment-then-vertex, user
  barriers, timestamps, KICKFW and `pending_submissions`, `before_kernel_allocation()`, fences signalled from the event handler, out-syncs
  attached); binary and timeline syncobjs of the file (`AgxSync.hpp/.cpp`); GEM and timestamp objects (`AgxObjects.hpp/.cpp`); per-file
  VMs, the 63 user contexts with LRU stealing, queues and submit work (`AgxQueue.hpp/.cpp`); the device and file (`AgxDevice.hpp/.cpp`,
  `AgxFile::ioctl`). The device is the GPU's `IAgxGpuListener`: event messages go to `AgxEventHandler` and a crash fails every fence
  with ENODEV and refuses further VM, queue and submit ioctls.
- [x] G2 Control-stream encoders (10.3 to 10.6, 11.1, 11.2): every structure of Agx.Structures.md (84 structures, 37 enumerations, the
  minus/shr/groups/log2/lod encodings, fixed fields checked on unpack) generated by `generate_structures.py` into `AgxStructures.hpp`;
  `AgxStreamWriter` (VDM and CDM: 64 KiB chunks linked at the 0x800-byte reserve, barriers per chip class, PPP state, VDM state updates,
  direct and indirect draws, launches with the G14X word, calls and returns, terminate with the end-address convention) and the
  `agx_walk_stream` reader with a call stack and a block budget (`AgxControlStream.hpp/.cpp`); PPP records (writer and exact-size reader,
  Mesa's initial record), USC word blocks in Mesa's order with every limit, coefficient binding tables, line width, region clips, merge
  upper bound, sample positions (`AgxStateRecords.hpp/.cpp`).
- [x] G3 Image layouts (9.3: linear, twiddled, GPU tiled with padding tiles and power-of-two tail levels, page-aligned layers, element
  offsets), lossless compression (9.4: metadata size and placement per level, entry offsets, modes, the fast clear of a tile), sparse
  tables (9.5), texture / PBE / sampler / border descriptors (11.4) including buffer views and the null descriptors, and the format
  tables of Agx.Formats.md (211 sampled formats, 48 channel codes, 12 render formats) generated into `AgxFormatTable.hpp`
  (`AgxImage.hpp/.cpp`, `AgxDescriptors.hpp/.cpp`).
- [x] G4 Tilebuffer layout (11.3: packing, spilling, sample size, tile size, the USC Shared record) and ZLS control (11.7: control
  words, buffers, strides, clear values) (`AgxTilebuffer.hpp/.cpp`); the background and end-of-tile programs (`AgxTileProgram.hpp/.cpp`):
  the background program clears targets from their clear-colour uniforms (u4 + 8i, four 32-bit words, every sample at once) and loads
  targets with `smpi` at the pixel (texture state register i, sampler 0 = `agx_txf_sampler()`, level 0; 16-bit coordinates for one
  sample, 32-bit x, y and sample index for 2 and 4 samples with one fetch pass and one-bit sample masks per sample, a `wait` before the
  `st_tile`s), loads of spilled targets skipped; the end-of-tile program stores each non-spilled target with one `imgwblk` through the PBE
  descriptor in texture state register i (the tilebuffer offset in its own 32-bit register, implicit coordinates, 2D or 2D MS, f16 as
  i16); their USC word blocks (clear-colour uniforms, textures, sampler, the tilebuffer's Shared record, Shader with Unk 2 = 3, Registers
  without spilling, No preshader) and the render command's Counts word and address field (bit 2). Layered passes and the partial
  programs are G5c, as is the clear of a spilled target (`AgxSpilledTarget.hpp`).
- [x] G5a Shader instruction encoder from Agx.Opcodes.md (`AgxOpcodeTable.hpp` generated by `generate_opcodes.py`: all 136
  instructions with match/mask and fields, 42 operand encodings with every case, 19 enumerations with their listed values and defaults;
  `AgxShaderEncoder.hpp/.cpp`): instructions built in the long form from Match with the Mask's bits fixed, operands encoded with the
  first case of their encoding that holds the kind, size, count and value (shifted and signed items, the size32/size64 modifiers,
  hints, abs/neg and the other modifiers), named fields range-checked (enumerations against their listed values), every bit written
  twice or against a fixed bit refused as a conflict (alias operand values, atomic's op against its source count, a 32-bit ldimm16
  destination), short or long form chosen as the document's packing rule says (long when any bit of the extra bytes is set, with the
  length bit, bit 47 for the memory instructions); a decoder (the most specific matching instruction, operand cases from their
  fixed bits) for tests and disassembly; `AgxProgramWriter` (sticky errors, direct jumps bound later with offsets relative to the
  jump, the stop plus eight traps program end).
- [x] G5b The `IShaderBackend` (11.9) over G5a (`AgxShaderBackend.hpp/.cpp`): vertex and fragment programs from the parser's TGSI.
  Calling conventions of 11.9: attribute a component c read from r(8 + 4a + c), vertex id r5, instance id r6; every vertex output slot
  stored with `st_var` in the order of 11.5 (position 0..3, the other outputs four slots each in TGSI order, point size last, unwritten
  components 0, `last` on the final store); fragment inputs interpolated at entry (smooth: `iterproj` through the W coefficient; flat:
  `ldcf` and its constant term; POSITION: the thread position + 0.5, Z from coefficient 1, W from 0; FACE from `Backfacing`); colours
  left in r(4 + 4i), depth in r2, the surviving samples in r1l (KILL, KILL_IF), COLOR[0] copied to every target with
  FS_COLOR0_WRITES_ALL_CBUFS. Constants in uniform registers after the convention block (6n + 5 halves for vertex programs, 16 for
  fragment programs), immediates loaded with `ldimm`. Every TGSI opcode the parser has: float arithmetic with abs/neg/saturate
  (saturate applied as a separate saturating add where the last instruction cannot carry it), DIV, LRP, MIN/MAX with the NaN-aware
  conditions, FRC/FLR/CEIL/TRUNC/ROUND, SSG, CMP, the set and mask comparisons, RCP/RSQ/SQRT/EX2/LG2/POW, SIN/COS (Mesa's reduction),
  DP2/3/4, XPD, the integer ops with TGSI's integer modifiers, UMUL_HI through a 64-bit product, shifts by the low five bits,
  conversions with their rounding, UCMP; IF/UIF/ELSE/ENDIF with the nesting counter (r0l set to 0 at entry when the program branches);
  TEX/TXB/TXL with `smpf` (1D, 2D, 3D, cube; the bias or level narrowed to fp16; `wait` before use). Destinations that are also
  sources go through scratch; linear-scan allocation over the instruction order (exact without loops), refused with TooLarge when the
  live values do not fit. Metadata: linkage, attributes and samplers used, colours, constants, and the target words named in the
  header (general halves, uniform halves, constant base, attribute count, vertex output slots, point size slot, coefficient registers,
  Z read, sample mask, colour registers, texture and sampler states, input components, system values, depth). Also the fragment
  epilog `agx_fragment_epilog` (sample_mask / zs_emit with the wait-pixel masks, st_tile per bound target at its tilebuffer offset and
  render format, write masks packed) and the varying linkage `agx_link_varyings` (W and Z bindings, user varyings matched by
  semantic, flat from the provoking vertex). Tested by running the programs on a model of the instructions (AgxShaderBackendTest).
- [x] G5c What the pipeline adds around the main programs (needed by G6): the vertex prolog (`AgxVertexProlog.hpp/.cpp`,
  `agx_vertex_prolog`: every attribute fetched with one load from base + element x stride in 64 bits, the element the vertex id, or
  instance / divisor + base instance (an exact multiply-high division for every 32-bit divisor, divisor 0 the base instance), clamped to
  the convention's clamp; float 16/32, unorm, snorm (clamped to -1), uscaled, sscaled, uint and sint of 8, 16 and 32 bits with 1 to 4
  components and the packed 10:10:10:2 formats, converted in the ALU from raw i8/i16/i32 loads with shifts; missing components 0, 0,
  0, 1; at most 8 loads before a wait; refusals for unknown formats, misaligned strides and more than 16 attributes); blending in the
  fragment epilog (every GL/Vulkan factor but the dual-source ones, the five operations, separate colour and alpha, the blend constants
  from u4..u10, clamping of source and constants for unorm and snorm targets, none for float, integer targets never blended, no
  destination alpha read as 1, the destination read back with `ld_tile`); a partial write mask on RGB10A2/RG11B10F/RGB9E5 as a
  read-modify-write instead of a refusal; read-modify-write targets with 2 or 4 samples handled one sample at a time; flat inputs on
  triangle fans with the first provoking vertex (`agx_provoking_vertex`); integer render formats below 32 bits: every integer channel
  narrower than 32 bits clamped to its unsigned or signed range before `st_tile` (`AgxEpilogTarget::integer_signed`/`channel_bits`,
  RGB10A2UI's 10/10/10/2 included; an I8/I16 render format without integer numbers or with channels it cannot hold is refused);
  array textures in the backend (1D, 2D and cube arrays: the layer rounded to nearest even, negative and NaN to 0, clamped to the
  view's layer count - 1 from a 32-bit uniform per sampler after the constants, target words `kAgxTargetLayerCountBase` and
  `kAgxTargetArraySamplers`; TXB/TXL on cube arrays need TXB2/TXL2, which the parser lacks: Unsupported); layered background and
  end-of-tile programs (the layer from `threadgroup_in_grid_z`, 2D array and 2D MS array dimensions, the layer as the third coordinate or
  in its high half beside the sample index, in the low or high half of `imgwblk`'s coordinate); the partial background and partial
  end-of-tile programs of 11.3/18 item 6 (`agx_partial_background_program`, `agx_partial_end_of_tile_program`: every present target
  loaded and stored, spilled ones left in memory); the helper program and scratch of 10.7 (`AgxHelper.hpp/.cpp`: the helper loop on
  doorbell 32 with `helper_op`/`helper_arg_l`, op 0 with the subgroup limit, failure count, maximum, per-size counter and the four `map`s,
  op 1 LIFO with `unmap` into the list, underflow refused, ops 4 and 5 refused with 49, op 15 the exit fence and stop, any other op the
  store to 0xdead0000 | (op << 8), the fence and stop; the scratch plan and writer: header of the subgroup count and 128 records of 88
  bytes at core id cluster x next_pow2(cores) + core, block lists, block words with the log4 flags, blocks aligned to their size, the
  smallest block size serving the stage with at most four blocks; `agx_spill_size_bucket` = 1 + ceil(log2(ceil(dwords / 8))) capped at
  15; the command's helper fields). Spilled render targets (`AgxSpilledTarget.hpp/.cpp`): the
  heap entry of a target (`agx_spilled_target_descriptors`: the texture descriptor at 48i and the PBE at 48i + 24, the PBE of a
  multisampled image a linear buffer image of samples 16384 wide with the software words aligned width, log2 samples, tile width and
  height, layer stride; compressed, layered, mipmapped-view, sparse, 3D and unplanned images refused); the fragment epilog writes each
  spilled target with `imgw` through the heap at u0 at every covered sample (input coverage less discards; one sample: the program's
  mask) of a pixel inside the image (width and height read from the texture descriptor in memory, the pixel skipped outside), the
  sample index of a multisampled image computed in the shader from the software words exactly as the image layout places it, and
  reads it back with a bindless `smpi` (2D or 2D MS, the texel-fetch sampler the key names) for blending and for any partial write
  mask (imgw has none); the background program's clear of a spilled target writes the clear colour to every sample of each pixel
  inside the image, its USC block loading u0..u3 from the heap pointer; the epilog reports the targets written to memory (tag write
  disable must stay clear). The multisampled PBE no longer writes the level offset over the aligned width (they share bits 128..154).
- [x] G6 `graphics::IGraphicsDevice` over the above, in parts G6a to G6e. Done before the split: `IAgxGpuListener::event` reaches `AgxEventHandler` through `AgxDevice` (G1).
  The fixed-function state of a draw (`AgxPipelineState.hpp/.cpp`, with `agx_fragment_facts` in `AgxShaderLink.cpp`): the linked
  fragment program's facts from its epilog key (tilebuffer stores and reads, memory writes, discards and depth as sample-mask writes;
  the pass type, tag write disable and early Z that follow, as Mesa's linker derives them); from the unit's float-free raster state
  (`AgxRasterPipeline`, fp32 values as bits; `AgxPipelineDesc.hpp` translates a `graphics::GraphicsPipelineDesc` and `Viewport` into
  it where IGraphicsDevice.hpp compiles, see R5) and the draw, Fragment control (scissoring always on, depth bias for biased triangles, stencil and two-sided stencil, no triangle
  merging for lines and points) and control 2 (the program's pass type, tag write disable with rasterizer discard, no merging for a
  program writing memory), both Face words (depth function or always without a depth test, depth-write disable, stencil references,
  line width from the line mode, polygon mode), Face 2 as the second set of disables with the object type (point sprites by the
  coordinate origin) and conservative depth, both Stencil words (Mesa's neutral record when disabled), the Depth bias / scissor
  indices, Cull (culling, depth clip or clamp, front face, rasterizer discard, and the provoking vertex as `agx_provoking_vertex + 1`,
  the vertex `agx_link_varyings` reads flat inputs from), Cull 2 (clamp W, primitive ID) and the occlusion counter index; the
  per-viewport Viewport, Region clip and Scissor records (the viewport either way round, widened to pixels, cut by the API scissor and
  the render area, the depth range kept when depth is clamped) and the Depth bias record with DBIAS_IS_INT; alpha-antialiased lines,
  alpha to coverage, conservative rasterization, forced sample counts and different front and back fill modes refused with the unit's
  new `Status::Unsupported` (EOPNOTSUPP).
- [x] G6a The render node's client (`AgxClient.hpp/.cpp`, float-free, in the kernel image): what Mesa's user-space driver does on open
  (Agx.md 9.2): GET_PARAMS (refused below generation 13), Mesa's address plan (`agx_address_plan`: zero page at 4 GiB, scratch page, the
  printf buffer at 2^36, the 4 GiB USC heap at the next 4 GiB boundary above it, the kernel range of max(kmin, 32 GiB) at the top of the
  window, the general heap at the next power of two above the USC heap; every window that cannot hold them refused), VM_CREATE, the
  zero page (read-only) and the scratch page as VM-private objects, QUEUE_CREATE with usc_exec_base, a binary sync object; buffers in
  either heap (a range of the heap with an unmapped guard page after it, GEM_CREATE, the mmap offset, zero fill, VM_BIND; undone in
  full on any failure; the USC heap's first page is never handed out, since offset 0 means "no program"), page-wise CPU writes and
  reads (`agx_gem_write/read/fill`, Range past the end), release (the range is reused only after the unbind succeeded), SUBMIT with
  one out-sync and a wait with a timeout (after a timeout the sync object is replaced, so a late signal cannot complete the next
  wait), close and reopen. AgxClientTest against the firmware model for all four combinations, OOM at every allocation of open and
  allocate, a crash, nothing left after detach. With it the VM (G1) now keeps a GEM object only while a range maps it (it kept every
  object it ever bound until VM destroy): split unbinds, an object bound twice, a VM-private object freed on its last unmap
  (AgxDeviceTest).
- [x] G6b One render pass (`AgxPass.hpp/.cpp`, float-free, in the kernel image): `AgxArena`, the GPU memory of a submit (chunks of
  client buffers written through CPU copies and flushed before the submit, kept across `reset()`); `AgxPassEncoder` builds, from targets
  and draws already resolved to addresses and bit patterns, the tilebuffer layout, the ZLS state, the spilled-target heap (and u0..u3
  of every fragment program's uniforms pointing at it), the VDM stream (the pass-start barrier, Mesa's initial PPP record, per draw a
  VDM state update binding the vertex USC block with its output count, provoking vertex and restart index, one PPP record with the
  pipeline's words, Viewport, Region clip, the depth bias and scissor indices and the fragment shader words naming the fragment USC
  block and coefficient table, then the Index list; Stream terminate), USC blocks (uniforms in records of 64 halves, textures, samplers,
  Shared, Shader, Registers, Fragment properties), the scissor and depth bias arrays (a record only when it changed), the four tile
  programs (`agx_background_program` and the others, their code, clear colours, descriptors, txf sampler and USC blocks) and the
  240-byte render command with its header (`agx_encode_render_command`, the inverse of the kernel's decoder), checked with
  `agx_validate_render_command` before it is appended. AgxPassTest: the arena; a pass with two targets (clear and load), a depth image
  and three draws decoded by the kernel's parser and decoder, the stream walked block by block with every PPP record and USC block
  parsed back, the arrays, the clear colours, and the submit completed by the firmware model; a pass spilling a 4x target (the heap's
  descriptor pair, the fragment and background uniforms); every refusal and the sticky failure; OOM at every allocation with no
  buffer left behind; all four combinations.
- [x] G6c The pipeline linker (`AgxLinker.hpp/.cpp`, `AgxCodeHeap.hpp/.cpp`, float-free, in the kernel image): `AgxCodeHeap`, long-lived
  code in the USC heap (128-byte aligned programs with a cleared 128-byte tail in 256 KiB chunks sub-allocated with a RangeAllocator, a
  program larger than a chunk in its own, freed ranges reused, foreign frees refused); `agx_link_vertex` (the vertex prolog for the
  pipeline's formats in front of the vertex program, every attribute the program reads must have a format, the registers merged, the
  stage layout: convention 6n + 5, constants, layer counts, states); `agx_link_fragment` (the program followed by the epilog for the
  pass's targets, the facts of the linked program, the read-back sampler state after the program's own when it writes a spilled target,
  TooLarge without a free one); `agx_epilog_target` (render format, API components, numbers from the format's type, integer channel
  widths in API order through the swizzle, non-renderable and compressed formats Unsupported); `agx_varying_state` (the coefficient
  binding table of `agx_link_varyings` as fragment word 2 reads it, Output select, Varying counts, Output size, the VDM flat-shading
  vertex, for each provoking vertex); `agx_vertex_uniforms`/`agx_fragment_uniforms` (the two conventions at their halves: attribute
  bases and clamps, base vertex and instance, the 16-bit draw id, blend constants, root table, CONST rows with missing rows read 0, each
  array sampler's layer count; missing attributes or layer counts, a layer count of 0, a draw id above 16 bits refused);
  `AgxGraphicsPipeline` (the linked vertex program uploaded, the fragment program kept, varyings for the three provoking vertices, a cache
  of up to 64 fragment variants keyed by the pass's formats and sample count, `agx_pass_formats(setup)`); `agx_resolve_draw` (the draw's
  `AgxPassDraw`: codes, register counts, uniforms, descriptors with the read-back sampler added, coefficient table, `agx_pipeline_ppp`
  with the varying words; too few descriptors, a foreign variant refused). The pass checks a draw's variant layout against its own
  tilebuffer and binds vertex textures and samplers too. AgxLinkerTest.
- [x] G6d The helper and scratch per stage and the occlusion counters (`AgxScratch.hpp/.cpp`, `AgxPass.cpp`): `AgxHelperRuntime` (the helper
  program in the code heap once, one scratch memory per stage planned from the client's clusters, cores and core masks, aligned to its
  blocks inside the buffer, header and block lists written through the pages with the new `agx_scratch_write_lists`, a stage that needs
  more replaced and the old memory retired until release, `fields()` the command's helper fields, `core_state()` the counters read back);
  the pass takes each draw's scratch dwords per stage (the Registers records' Spill size), refuses scratch without a helper, prepares the
  largest per stage at finish and sets `vertex_helper`/`fragment_helper` and VERTEX_SCRATCH; `AgxOcclusionPool` (zeroed 64-bit counters,
  reset of a range, read back, Range outside) and the pass's `occlusion_counters`/`occlusion_count` (8-byte aligned, ISP_OCLQRY_BASE, a
  draw with a visibility test refused without counters or with an index past them). AgxLinkerTest.
- [x] G6e The `graphics::IGraphicsDevice` itself (`AgxGraphicsDevice.hpp/.cpp`, host only until R5: on AArch64 the file is empty, as
  AdrenoA6xx's is). Buffers are VM-private objects with a CPU copy (map is the copy; unmap, unmap_range and write put it into the object;
  read_back reads it back; a failed write marks the buffer stale and a draw reading it is refused). Images: 2D B8G8R8A8Unorm and
  R8G8B8A8Unorm colour images, GPU-tiled, with mip levels (CPU pixels level by level through `agx_element_offset` at the API's size of the
  level, the plan's padding zeroed), D32Float depth (Z32_FLOAT) with a separate S8 stencil image; multisampling, layers, other kinds,
  storage and the other formats refused. Shader modules: TGSI through AgxShaderBackend (the text kept, a fragment program compiled again
  for a pipeline of several targets); sampler constants, GL conventions, ordered views and point sizes refused. Pipelines: the attribute
  formats the prolog reads (Float, 8/16/32-bit integer and normalised, Half, 10:10:10:2; BGRA, BGRX and 11:11:10 refused), the raster state
  of `agx_raster_pipeline`, blend states per target (source-over, custom, the blend constant; dual source refused), vertex-stage textures and
  fragment units beyond texture_count refused, every unoffered feature refused. submit(): bindings outside passes carry into the next
  pass; each pass is one render command (targets cleared or loaded, depth and stencil cleared or loaded and stored) and one SUBMIT waited
  for; per draw the pipeline's variant for the pass's formats, attributes with their clamps from the bound buffers, the units' texture
  descriptors and samplers (address modes, borders, separate filters, LOD clamps; a LOD bias Unsupported), push constants to both stages,
  the viewport (the whole pass without one), the scissor, triangles, lines or points, direct and indexed draws (alignment and range
  checked); queries, compute, resolves, copies, views, patches refused with `AgxGdFailure::Unsupported`. present() to a display.
  AgxGraphicsDeviceTest against the firmware model for all four combinations, OOM at every allocation of a whole frame.
- [x] G7 Registration (`AgxRegistration.hpp/.cpp`, `AgxInstance.hpp/.cpp`, `AgxCpu.hpp/.cpp`): `register_agx` (16 compatibles, both
  spellings of every chip, checked against the chip table), a factory that refuses missing services (allocator, time, platform bus, the
  CPU's TLB and counter) and anything but a platform device; `AgxInstance::start()`: the firmware's devicetree from the UEFI
  configuration table and this node in it (one node with the bus device's name and compatible, else refused), the binding with the
  devicetree region resolver (R1 is met this way: the unit opens the published tree itself, as other units do), the power properties,
  the `ps_gfx` domain, the `asc` window covering the mailbox at +0x8000 (refused when the mailbox lies elsewhere) and the `sgx` window
  through `driver_register_space`, the six regions where the bootloader placed them (one-to-one, DmaMemory's convention; the register
  mapper refuses RAM), the calibration blobs cut to `debug,*-size` (no comparison without it), `AgxGpu::start` with the `AgxDevice` as
  listener, `attach()`; each failed step named in `status()` with everything undone; `stop()` (detach, the RTKit stop sequence, the domain
  off), `suspend()` refused (F5), `resume()`, `probe()` (product name, no VRAM, no temperature: the document describes no reading), a
  crashed firmware in `status()`. The AArch64 `IAgxCounter` reads CNTPCT_EL0 after an `isb`; `AgxCpuTlb` is the TLB.

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| 1.1 chips, Agx.Firmware.md 11 per-chip configuration | `AgxChipConfig.hpp` (generated by `generate_tables.py`), `AgxChip.hpp/.cpp` | AgxChipTest | complete |
| 1.2 identification, 5.2 registers, 8.1 firmware versions | `AgxIdentity.hpp/.cpp`, `AgxRegisters.hpp` | AgxIdentityTest | complete against the register model |
| 5.1 ASC control, 6.1 mailbox | `AgxMailbox.hpp/.cpp` | AgxMailboxTest | complete against the register model (interrupt path: B8) |
| 6.2 RTKit, 7.2 step 13, 15.3 shutdown | `AgxRtkit.hpp/.cpp` | AgxRtkitTest | complete against the coprocessor model `tests/FakeAgxAsc.hpp` |
| 9.1.1 to 9.1.4 UAT | `AgxUat.hpp/.cpp` | AgxUatTest | complete |
| 9.1.4 firmware cache flush | `AgxCacheFlush.hpp/.cpp` | AgxCacheFlushTest | complete against a firmware model serving the FwCtl ring |
| Agx.Firmware.md 1 to 10 layouts | `AgxFirmwareLayouts.hpp` (generated by `generate_layouts.py`), `AgxFirmwareStruct.hpp` | AgxLayoutTest | complete; offsets checked against values typed from the tables |
| 15.2 power properties, 8.5 derived values | `AgxPower.hpp/.cpp`, `AgxFloat.hpp` | AgxInitDataTest | complete against real devicetree blobs; missing and truncated properties |
| 8.4, Agx.Firmware.md 12 InitData, 7.2 steps 8 to 10 | `AgxInitValues.hpp` (generated by `generate_initvalues.py`), `AgxInitData.hpp/.cpp` | AgxInitDataTest | complete for every accepted chip and layout; OOM at every allocation |
| 4.1, 4.2 binding, 7.2 steps 1 and 3 | `AgxBinding.hpp/.cpp` | AgxBindingTest | complete (hand-built bus and real devicetree blobs, truncation and bit flips) |
| 6.1 and 14.1 mailbox interrupts | `AgxMailbox.hpp/.cpp` (`AgxMailboxInterrupts`) | AgxMailboxTest, AgxMailboxPumpTest | complete against the register model and `FakeInterruptLines` |
| 9.1.5 kernel address space, 9.1.6 and 17.3 VMs | `AgxHeap.hpp/.cpp`, `AgxFirmwareSpace.hpp/.cpp`, `AgxVm.hpp/.cpp` | AgxMemoryTest | complete against an independent table walker; OOM at every allocation |
| 10.9 channels, 10.12 event stamps, 6.3 endpoint messages | `AgxChannel.hpp/.cpp`, `AgxEvent.hpp/.cpp` | AgxChannelTest | complete against ring models and a firmware thread |
| 7.2 bring-up, 10.9 RX dispatch, device control, firmware messages | `AgxGpu.hpp/.cpp`, `AgxMessages.hpp/.cpp` | AgxGpuTest | complete against the firmware model `tests/FakeAgxFirmware.hpp` (four chip and version pairs, OOM at every allocation) |
| 10.10 work queues, 10.12 completion, 14.2/14.3 failing | `AgxWorkQueue.hpp/.cpp` | AgxWorkQueueTest | complete against typed offsets and a firmware thread |
| 17.1 to 17.4 uapi blocks, 17.2 params | `AgxUapi.hpp/.cpp` | AgxUapiTest | complete: every ioctl number and size, every decoder refusal, bind-op strides, bit flips, encoders, params at the 17.2 offsets |
| DRM syncobjs, fences | `AgxSync.hpp/.cpp` | AgxUapiTest | complete for the file's own objects: binary and timeline, four waiting threads, concurrent create/destroy, the object limit |
| 17.3 to 17.5 ioctls, SUBMIT path, user contexts | `AgxObjects.hpp/.cpp`, `AgxQueue.hpp/.cpp`, `AgxDevice.hpp/.cpp` | AgxDeviceTest | complete against the firmware model for all four combinations: every ioctl and its errors, VM page tables, TTB binding, render and compute submits completing through stamps and a Flag, in- and out-syncs, a failed in-fence, crash, context stealing, file close with work in flight, two submitting threads, nothing left after detach |
| 10.11 microsequences, job metadata, attachments, G14X register lists | `AgxMicrosequence.hpp/.cpp`, `AgxJob.hpp/.cpp` | AgxMicrosequenceTest | complete; sizes typed from the tables for five combinations, truncation and bit flips |
| 10.15 compute commands | `AgxCompute.hpp/.cpp` | AgxComputeTest | complete against typed offsets for five combinations, OOM at every allocation, a real work queue |
| 10.14 tiling geometry | `AgxTiling.hpp/.cpp` | AgxTilerHeapTest | complete (values worked by hand, every validation case) |
| 10.13 tiler heap, buffer manager, scene buffers | `AgxTilerHeap.hpp/.cpp` | AgxTilerHeapTest | complete against typed offsets; limits, slots, OOM, GrowTVB against a render thread |
| 10.14, 10.16 render commands | `AgxRender.hpp/.cpp` | AgxRenderTest | complete against typed offsets for five combinations (one and several clusters, with and without timestamps and attachments), every G14X register entry, OOM at every allocation, real vertex and fragment work queues |
| 10.2, 17.4 submits, barriers, splitting, fences | `AgxSubmit.hpp/.cpp` | AgxSubmitTest | complete: every refusal, truncation and bit flips, splitting worked by hand, four threads on the fence |
| 10.9 events, 14.2 to 14.4 recovery | `AgxRecovery.hpp/.cpp` | AgxRecoveryTest | complete against real work queues and a tiler heap, five layouts, halt during the poll and never |
| Agx.Structures.md, 10.3 to 10.6 control streams | `AgxStructures.hpp` (generated by `generate_structures.py`), `AgxPack.hpp`, `AgxControlStream.hpp/.cpp` | AgxControlStreamTest | complete: encodings at their limits, every structure round-tripped, exact stream words typed from the bit tables, chunk links, OOM, calls, every truncation and bit flip of VDM and CDM streams |
| 11.1 PPP, 11.2 USC, 11.5 coefficient bindings, 11.6 values | `AgxStateRecords.hpp/.cpp` | AgxControlStreamTest | complete: full and initial PPP records word by word, every truncation and bit flip, USC blocks byte by byte, order and limit refusals |
| 9.3 to 9.5 layouts, compression, sparse; Agx.Formats.md | `AgxFormatTable.hpp` (generated), `AgxImage.hpp/.cpp` | AgxImageTest | complete: layouts worked by hand (mip chains with padding, tails, twiddled, MSAA, block-compressed, 3D, cube), metadata, fast clear, sparse tables |
| 11.4 descriptors | `AgxDescriptors.hpp/.cpp` | AgxImageTest | complete: texture, PBE, buffer, null, sampler and border bits checked against the bit tables |
| 11.3 tilebuffer, 11.7 ZLS | `AgxTilebuffer.hpp/.cpp` | AgxImageTest | layout, spilling, tile sizes and ZLS words complete |
| 11.9 code generation, 11.3 fragment epilog, 11.5 varying linkage | `AgxShaderBackend.hpp/.cpp`, `AgxShaderLink.cpp` | AgxShaderBackendTest | complete for the parser's TGSI: programs run on an instruction model (one thread: halves, uniforms, r0l with Mesa's if/else/pop rule, st_var, iter/ldcf, smpf, the tile and sample instructions) and compared with the host's results for every opcode, the conventions and target words, nested control flow both ways, the epilog's stores and refusals, blending (every factor pair and operation for unorm, snorm and float targets with and without destination alpha against a host blend, integer targets, four samples, read-modify-write masks, refusals, OOM), the linkage, integer targets clamped (8/16-bit, signed and unsigned, 10:10:10:2, masked channels, 32-bit left alone), array textures (1D, 2D, cube arrays: rounding, negative, NaN, the clamp against the layer-count uniform), every compile refusal, OOM at every allocation, 400 mutated programs |
| 11.9 vertex prolog | `AgxVertexProlog.hpp/.cpp` | AgxVertexPrologTest | complete for the VDM convention: every format against a host conversion on an instruction model with memory (unkind where the documents are silent: garbage above loaded bytes, sign-extended 16-bit sources, poisoned registers until the wait, at most 8 loads), uniforms for several attribute counts, divisors including edge values and 2400 random pairs against the host division, the clamp, addresses across 4 GiB, 16 attributes, a prolog in front of a compiled vertex program, every refusal, OOM at every allocation |
| 11.3 background and end-of-tile programs, their USC blocks | `AgxTileProgram.hpp/.cpp` | AgxTileProgramTest, AgxSpilledTargetTest | complete: programs run on an instruction model (uniforms, special registers, per-sample texel fetches, waits, st_tile and imgwblk records) for clears, loads with 1, 2 and 4 samples, spilled targets, stores, layered passes with a layer above 16 bits (1 and 4 samples, both programs), the partial programs; one imgwblk compared byte by byte with the bit table; USC blocks walked record by record and Counts words unpacked; every refusal; OOM at every allocation |
| 11.3 step 2, 11.4, 11.9 spilled render targets | `AgxSpilledTarget.hpp/.cpp` (with `AgxShaderLink.cpp`, `AgxTileProgram.cpp`) | AgxSpilledTargetTest | complete: the descriptor pair decoded field by field for 1 and 4 samples and every refusal; the epilog and the background clear run on an instruction model with a heap in memory (device loads, bindless smpi and imgw, the nesting counter): pixels inside and outside the image, discards with one sample, coverage with four, the sample index of every write compared with `agx_element_offset` for four formats, GPU-tiled and twiddled, across tile edges and past the 16384-wide row, blending and a partial write mask read back per sample, a missing or out-of-range texel-fetch sampler, the background USC block with its heap record, OOM at every allocation |
| 11.1, 11.6 fixed-function state of a draw (G6) | `AgxPipelineState.hpp/.cpp`, `AgxPipelineDesc.hpp` (host only until R5), `agx_fragment_facts` in `AgxShaderLink.cpp` | AgxPipelineStateTest | complete: facts from epilog keys (opaque, blending with and without destination reads, discards, depth, masked and read-modify-write partial masks, nothing written, spilled targets, every refused key); every PPP word field against the rules for the default pipeline, eight depth functions, one- and two-sided stencil with every operation, lines in three widths, wireframe and point fill, point sprite origins, depth bias in both forms and only on triangles, culling, depth clamp, the provoking vertex for all four combinations against `agx_provoking_vertex`, rasterizer discard, visibility modes and the index limits, then written with `agx_ppp_write` and read back; viewport, bounds (fractional, flipped, outside the area, scissored, disjoint, NaN), scissor, region clip and depth bias records (float, 16- and 24-bit unorm); every refusal |
| 11.2, 11.5, 11.9 conventions: the pipeline linker (G6c); 10.7, 11.1 helper, scratch and occlusion counters per pass (G6d) | `AgxLinker.hpp/.cpp`, `AgxCodeHeap.hpp/.cpp`, `AgxScratch.hpp/.cpp`, `AgxPass.cpp` | AgxLinkerTest | complete: linked code byte for byte against the prolog, program and epilog built alone, stage layouts, the epilog's view of unorm, snorm, float, unsigned and signed integer (swizzled 10:10:10:2) and refused formats, varying state against `agx_link_varyings` and `agx_write_cf_bindings` for the three provoking vertices (point size, fragment Z), uniforms at their halves with every refusal; against the firmware model for all four combinations: the code heap (alignment, cleared tail, reuse, large programs, foreign frees, OOM), pipelines (variant cache and limit, code read back, refusals, OOM at every allocation), a resolved draw encoded and walked block by block and submitted, a variant of other formats refused by the pass, a spilling variant's read-back sampler, the helper runtime (header read back, growth and retirement, helper fields, VERTEX_SCRATCH, Spill size, OOM at every allocation), the occlusion pool and ISP_OCLQRY_BASE with refused indices |
| 9.2 the render node's client (G6a) | `AgxClient.hpp/.cpp`, `tests/FakeAgxRig.hpp` | AgxClientTest | complete against the firmware model for all four combinations: Mesa's address plan worked by hand and every refused window, the parameter decoder, page-wise CPU access, open (VM, pages, queue), buffers in both heaps with guard pages, release and reuse, heap exhaustion, submits completed by a firmware thread, an invalid and an empty command buffer, a timeout and a late completion, reopen, OOM at every allocation, a crash |
| 10.3 to 10.5, 11.1 to 11.7, 17.4 one render pass (G6b) | `AgxPass.hpp/.cpp` | AgxPassTest | complete for what it is given: the arena, a pass decoded by the kernel's parser and walked block by block (stream, PPP records, USC blocks, arrays, tile programs, render command), a spilled target, every refusal, OOM at every allocation, submitted to the firmware model; its programs come from the linker (G6c, AgxLinkerTest) |
| 10.7 helper program, scratch | `AgxHelper.hpp/.cpp` | AgxHelperTest | complete: the scratch plan and its header, records and block words worked by hand (five cores of two clusters, the block size rule at its edges); the helper run on a one-thread model with the hardware's side of the protocol (doorbells, special registers, four stack slots) against memory the unit wrote: allocations to the limit and refused, LIFO frees and underflow, ops 4/5, counters per bucket and a bucket past 15, op 15, the fault store of eight unknown ops, other cores untouched; every refusal; truncated record reads; OOM at every allocation |
| 11.9 instruction encodings (Agx.Opcodes.md) | `AgxOpcodeTable.hpp` (generated by `generate_opcodes.py`), `AgxShaderEncoder.hpp/.cpp` | AgxShaderEncoderTest | encoder complete: instructions packed by hand from the tables (short and long forms, operand cases, modifiers), every refusal, the decoder on every instruction's match pattern, 20000 random streams, the program writer with jumps and out of memory |
| 18, contract 4.3 the 3D device (G6e) | `AgxGraphicsDevice.hpp/.cpp` (host only until R5) | AgxGraphicsDeviceTest | complete for what it offers (DeviceInfo): buffers (CPU copy, ranges, write, read back, refused usages), images (every level's pixels through the GPU-tiled layout in both byte orders, depth with stencil, every refused description), modules and pipelines (every refusal and the accepted variants), a frame of a clear, a textured draw and an indexed draw submitted and completed, its stream walked (VDM state, PPP record, index lists with address, count and bias), the fragment block's texture descriptor compared with the image's, the render command's size, depth and stencil attachments and clears, bindings carried into a second pass with loads and a scissor, four targets, every submit failure, present(), OOM at every allocation of a frame with nothing left; all four combinations |
| Registration, the driver instance, 7.2 from the devicetree | `AgxRegistration.hpp/.cpp`, `AgxInstance.hpp/.cpp`, `AgxCpu.hpp/.cpp` | AgxRegistrationTest | complete through the registry: a devicetree blob published in a UEFI configuration table and read by `FdtPlatformBus`, regions at test-buffer addresses, the coprocessor and firmware models lent as the windows; two boards (T8103 13.5 with calibration blobs, T8112 without), interrupts attached or refused, every failing step (no tree, a tree not the bus's, a region not prepared, an unsupported firmware, a missing power property, a misplaced mailbox, the power domain, each window, the identity, the handoff) leaving nothing, a retry after a failure, stop, suspend refused, a crash |

## Never run on hardware

No Apple machine and no QEMU model of the AGX coprocessor exist here, and this host has no `qemu-system-aarch64`. Everything is checked
against register models and a model of the RTKit coprocessor written from the document. The unit is registered but has never been
started by a kernel. The ioctl layer is checked only against the firmware model and a process-memory model; no Mesa
client has submitted through it.

## Open gaps

| Gap | Cause |
|---|---|
| Suspend and resume of the GPU coprocessor (15.3) | No source restarts the GPU firmware after an RTKit sleep or a crash (Agx.md 19, "needs a hardware test"). The unit implements the documented stop sequence for `stop()` and will answer `suspend()` with failure until a restart is proven on hardware. |
| A buffer request with a nonzero IOVA (6.2) | The coprocessor names memory it already uses; the unit has no description of that memory, so it refuses such a request as the document tells a driver without a way to map it to do. |
| Range TLB invalidation above 32 units of the largest scale | The Asahi driver does not advance the start address (9.1.4); the unit advances it, which no implementation that ran on hardware does. |
| Facts taken from the Asahi driver where Agx.md is silent (D2) | Each float power property is one cell holding IEEE single-precision bits, and the type of each property; the numeric `gpu_core_id` codes (G13G 11, G13S 12, G13C 13, G14G 15, G14S 16, G14C 17, G14D 18); HwDataB `unk_arr_0` starts with 0..15; HwDataA `sram_k` is set per state; Globals `power_zones` hold {target, target_off, filter_tc}; the chip's `global_tab` goes into Globals `unk_118ec` with `unk_118e8` = 1; the curve `t3_coefs` are indexed by performance state. None of these was seen on hardware. |
| A curve chip with more performance states than `t3_coefs` | The tables have no value for them; the unit refuses the configuration (Invalid) instead of inventing one. |
| Size field of a flush slot (9.1.4) | The document says "size"; the unit writes bytes (the FwCtl message carries the page count). To confirm on hardware. |
| Values the document marks unverified or unknown | Used as written (`unk_*` fields, per-chip tables copied without interpretation). |
| Chunk size of the kernel heaps (9.1.5) | The document gives the granularity (0x80) but no chunk size for the kernel ranges; the unit grows them by 256 KiB (and the per-VM heaps by 512 KiB and 64 KiB). |
| Protections of the RTKit and timestamp windows (9.1.5) | Not given; both are mapped firmware-shared read/write. |
| Initial values of the firmware event stamps (10.12) | Not given; the unit zeroes them (the shared stamps start at `slot << 24` as documented). |
| How a platform numbers the mailbox's interrupts | The interrupt numbers come from the AIC through the bus; if an attached line never fires, the unit detaches it after 10 ms and polls, so this is correct either way but slower. Needs a hardware run. |
| Firmware log levels and sub-ring placement (D6) | Taken from the Asahi driver: levels 0 debug to 5 critical; the six sub-rings' states 0x30 apart and their rings 0x100 entries of 0x38 bytes apart. An entry with an index of 0x100 or more, an unknown type or text without a terminator is skipped. |
| Statistics messages other than the power value (D6) | Only tag 0's u64 at 0x1c has an offset in the document; the others are decoded as tag and raw bytes. |
| Facts taken from the Asahi driver for E5, E7, F1 to F3 | The document leaves these open: RunFragment JobParameters3 `zls_ctrl` (reload) is the user's `zls_ctrl`; every tiler heap has a 0x40-byte shared "kernel buffer" whose address goes into RunVertex/RunFragment; the scene's `buffer` pointer is the heap's Info, `layermeta` the heap metadata + 0x200, and the clustering pointers are those of the scene when the chip has several clusters (0 otherwise), whatever NO_VERTEX_CLUSTERING says; `tiling_control` is written on every generation but G14 (and as a G14X register); the stats pointers are RuntimePointers' vertex and fragment `stats`; RunVertex/RunFragment `vm_slot`, the vertex/fragment JobParameters1 `utile_config` and fragment `aux_fb_info` (JobParameters1 and 3) are written though the tables omit them; the Barrier and InitBuffer live in the GPU read-only heap; an attachment command with a barrier other than 0xFFFF is refused (17.4 does not list it; 10.2 says "must"); a user barrier waits for the earlier command's completion value and is a ring entry of the vertex (render) or compute work queue ahead of the command; RecoverChannel's pipe type is the one the ChannelError message names. None was seen on hardware. |
| What a firmware that never halts after a fault needs (14.2) | The document says the driver cannot recover and leaves the GPU as it is; the handler returns TimedOut, fails the pending work as for a halt, and writes nothing. Needs a hardware run to know whether a later halt is still possible. |
| Facts taken from the Asahi driver for E3, E4, E6 | The document leaves these open: `event_seq` of JobMeta and RunCompute is the number of commands submitted before on that work queue; a microsequence restart offset is the target offset minus the current length (negative); an attachment's `cache_lines` is (size + 127) >> 7, `unk_e` 1, the count size / 24, flags and padding must be zero; RunCompute `vm_slot` and the Start/FinalizeCompute stats pointer (RuntimePointers `stats_comp`) are written though the tables omit them; `event_generation` is the queue id; the compute JobMeta UUID is 0; bytes of a user command past the known structure are ignored; the per-VM heaps align to 32 KiB (tiler blocks need it: the page number is the address >> 15); layer counts of 0 or above 2048 are refused; the auto-grow target is also capped at the nomemless block count; JobParameters2 is written on all combinations, though the value table lists it from 13.0b4. None was seen on hardware. |
| When the firmware is told the tiler heap's size (E4) | The document says the firmware reads Info only while idle; the unit sends InitBuffer whenever the slot changed or the block count changed since the last render was prepared (after a growth while busy too), and brings Info up to date when the first render after idle takes its slot. To confirm on hardware. |
| Field layout of the QueueInfo priority record (E2) | 10.10 gives six values per priority and 0x1c bytes; the unit writes them as u32, u32, u64, u32, u32, u32 (the only split that fills 0x1c with the 64-bit masks). |
| Tessellate blocks of the VDM stream (10.4) | The document marks their words unverified and no driver emits them; the writer has no tessellate call and the walker refuses the block (Invalid). |
| Index list words for "Unk 1" and "Unk 2" (bits 25 and 27) | Their lengths are not documented; the walker refuses a header with either bit. |
| Custom border colours of ASTC, PVRTC and 4:2:2 formats (11.4) | The document gives no rule for their stored order and widths; `agx_border` refuses them (Invalid). |
| Facts chosen for the vertex prolog and blending (G5c) | The documents give the calling convention but not these: the vertex id r5 already includes the base vertex, instance ids start at 0 and the base instance is added after the divisor (GL and Vulkan semantics, as Mesa lowers them); a clamp is the last element that may be read and a larger element reads it (robust access without a fault); a load of format i8 or i16 puts each component into the low bits of its own 16-bit register (the prolog then extends with shifts, so whatever lies above does not matter), i32 one component per 32-bit register; the load's address is a 64-bit register with an immediate index of 0 (so the index unit, which the document leaves open, is never used); a 32-bit integer multiply with a 64-bit destination gives the full product of the zero-extended sources; a float add with a 16-bit register source reads it as fp16 (the half-float attributes); normalised values are a product with the rounded reciprocal (within 2 ulp of the quotient, exact at 0 and 1); `ld_tile` converts from the render format into 32-bit registers as `st_tile` converts back, names no wait group, so both groups are waited for; per-sample tilebuffer access takes a one-bit sample mask in the samples operand. None was seen on hardware. |
| Dual-source blending | The fragment programs of this backend have one colour per render target (TGSI's second colour output of one target is not compiled), so the epilog has no SRC1 factors; a pipeline that needs them must not pick this backend. |
| Facts taken from Mesa for spilled render targets (G5c) | The document says spilled targets are reached "through image operations" and that u0 holds their heap, not how: per target a texture descriptor (index 2i) and a PBE (2i + 1) of 24 bytes, the bindless texture operand holding the byte offset; the shader reads the image size from the texture descriptor and skips pixels outside (Mesa notes that writes past the edge fault without it); multisampled images are written as a linear buffer image of samples at the index of Mesa's `libagx_texel_address` (it matches this unit's `agx_element_offset`); `intl` puts its first source in the even bits; image writes and loads without a coherency hint; the coverage of an epilog write is the input sample mask less the program's discards, so a sample the depth or stencil test rejects is still written (Mesa has the same behaviour); a cleared spilled target is written by the background program. The unit computes the sample count from the tilebuffer layout instead of reading the software word (the two are the same image). None was seen on hardware. |
| Facts taken from Mesa for the fixed-function state (G6) | Agx.md gives the word layouts but not these choices, taken from Mesa's GL and Vulkan drivers: the fragment program's pass type is translucent when it reads the tilebuffer and punch-through when it writes the sample mask (a depth write counts, zs_emit being the same mechanism), and a program that touches neither the tilebuffer, memory nor the sample mask has tag write disable and is opaque; a program writing memory disables triangle merging; one-sided stencil puts the front state in both Stencil words and a disabled test is compare always, masks 0xFF, keep; the API's front face goes into Cull as given (Vulkan's framebuffer convention, y down, which is this interface's "as seen on screen"); the Viewport record is Vulkan's (translate x + w/2, scale w/2, z translate min, scale max - min); the Scissor record keeps [0, 1] unless depth is clamped, then the viewport's range; the depth bias constant on a unorm image is divided by 2^bits with DBIAS_IS_INT (Mesa's Vulkan driver's exact factor; the GL driver doubles the constant instead), on a float image it is passed as is; the quadrilateral wide line is 1.4 pixels (22 sixteenths). None was seen on hardware. |
| Choices for one render pass (G6b) | Agx.md leaves these open; they follow Mesa's drivers: a pass starts with the USC-cache barrier and the initial PPP record and has no barrier between draws (every draw has USC blocks and records of its own); PROCESS_EMPTY_TILES is set when a target is cleared or depth or stencil is present, so untouched tiles still get the clear; uniforms go in records of at most 64 halves; samplers are counted in compact groups of four (at most 16); the arena's chunks are 256 KiB, copied whole into their objects before the submit. None was seen on hardware. |
| Facts taken from Mesa for G5b | The document leaves these open: sine is sinr then sinc and their product on 4 * fract(x / (2 pi)) (+ 1/4 for the cosine); asr takes the value and the shift in its first two sources (the third 0); a float add with a 16-bit destination rounds to fp16, used for the texture bias/level, which `smpf` reads as fp16 (lod cases 9 and 8 for bias and level); a flat input's `ldcf` gives three values of which the third is the constant term; IF keeps threads where the condition holds, ELSE is `else_fcmp 0, 0, eq`, ENDIF `pop_exec 1`, r0l is zeroed at entry (Mesa's begin_cf); the iterator destination's count is the channel count & 3; frag coord x/y are the 16-bit thread position in the grid; `wait_pix` 0x1 before the depth/sample tests and 0xC before st_tile; a discard kills its samples with `sample_mask killed, 0` before `zs_emit` so each sample is tested once; W and Z coefficients are bound linear; st_tile takes the tilebuffer offset in bytes and 32-bit register values for float and normalised formats. Shift counts are masked to five bits in code since the hardware's handling of larger counts is not documented. The meaning of the minifloat immediates is not documented, so the backend never uses them (0 lives in a register). None was seen on hardware. |
| Facts taken from Mesa for 10.7 (helper) | The document gives the protocol, not the instructions: a doorbell is `jmp_if_skipping_doorbell` with offset 6 followed by `doorbell` (Mesa emits the pair as one 6-byte word); the helper-exit fence is `memory_barrier`, `unknown_barrier_1`, `memory_barrier_2`, `unknown_barrier_2`, `memory_barrier_3`; `map`/`unmap` name the stack slot in `v` with `target` 0 and take or give the block word in their register operand; the special registers are read as 32-bit values. The unit's own choices: the bucket argument is masked to 0..15 (a hardware value past the record cannot write into the next core's record); the block size is the smallest that serves the stage's dwords with at most four blocks; loads and stores of the helper are incoherent and use index 0 (the index unit is not documented); the helper is one thread. None was seen on hardware. |
| Facts taken from Mesa for layered passes and array textures (G5c) | The layer of a background or end-of-tile program is `threadgroup_in_grid_z`; a 2D MS array coordinate carries the sample index in the low and the layer in the high 16 bits of its third register; `imgwblk` with implicit coordinates takes the layer in the low half of its coordinate register (2D array) or the high half with 0 in the low half (2D MS array); an array lookup's layer is a 16-bit integer in the last coordinate register; the layer count of a view comes from a uniform the pipeline writes (the unit's convention; Mesa reads it with a size query). None was seen on hardware. |
| Choices for the pipeline linker (G6c, G6d) | The backend stores vertex outputs in TGSI order, not grouped smooth/flat/linear as Mesa's linker groups them, so Varying counts names every user slot smooth (each coefficient binding's shade model still says flat or perspective); whether the hardware treats a flat binding of a slot counted smooth differently is not documented. Output select's varyings bit is set when the vertex program writes any user slot (Agx.md: Mesa ORs the vertex and fragment bits). The read-back sampler of spilled targets takes the sampler state after the program's own. The VDM flat-shading vertex is the provoking vertex index (0, 1 or 2). The helper's scratch has 128 subgroups per core by default (never refuses an allocation; Mesa sizes it from occupancy); the backend's programs never spill (TooLarge instead), so scratch is exercised only by draws that ask for it. Scratch memory replaced by a larger plan stays allocated until the runtime is released, since an unsubmitted command buffer may name it. None was seen on hardware. |
| Facts taken from Mesa for G4 | The document says what the background and end-of-tile programs do but not their instructions: a texel fetch at level 0 is `smpi` with lod_type auto_lod and an immediate 0 LOD through a texel-fetch sampler; pixel coordinates are the 16-bit thread position in the grid, widened with the sample index to three 32-bit values for 2D MS; a multisampled background program loops over the samples itself (Mesa's monolithic MSAA lowering) and needs no pixel wait; `imgwblk` takes the tilebuffer byte offset in a 32-bit register (its exreg16 operand), a zero coordinate when the coordinates are implicit, the uvs operand as immediate 0, the texture state register as an immediate, and the i16 format where the target is f16 (Mesa marks this as not understood); Mesa's gallium driver writes Unk 2 = 0 in the Shader record of these programs where the document says 3 (the unit follows the document). The texture/PBE register and clear-uniform placement is the unit's own convention (documented in `AgxTileProgram.hpp`). None was seen on hardware. |
| Encoder rules where Agx.Opcodes.md is silent (G5a) | A 64-bit source of the `add` encoding sets both size32 and size64, as the destination encoding dalu64 sets bits 1..2 = 11 for 64 bits; a case with no size property or modifier holds 16-bit elements (uniform_src: count 4 of 16 bits, not one 64-bit value); bits an operand encoding stores past its field's width must be zero (exreg32 stores 8 bits in a 7-bit field); the meaning of the iterator destination's `count` modifier is not given, so the caller passes it raw (Mesa writes the channel count & 3). The short form of a 4/6-byte instruction cannot hold fsrc2's bits 32..39, so such instructions are long whenever they are set: Mesa's packer does the same (length bit when any bit beyond the short form is set). |
| Facts derived where the documents are silent (G2 to G4) | Swizzles and border bit widths come from the API format and channel names; the PBE swizzle is the inverse of the format swizzle (a padding channel reads R); compressed levels use 16-aligned sizes halved rounding up; the tile of a power-of-two tail level is clamped to its smaller side; the ZLS stride of a single layer that is not a page multiple is one page; uniform ranges may not cross the 256-register bank of Uniform High; overlapping structure fields are ORed as Mesa does (the descriptors range-check the stride fields so they never reach bits 126/127). None was seen on hardware. |
| Facts taken from the Asahi driver for G1 | The document leaves these open: VM ids and the other handles start at 1 per file; queue ids are device-wide; a GEM object stays alive while a VM maps it (until its last mapping is unbound or the VM is destroyed); the mmap fake offset is handle << 40; GET_PARAMS with size 0 writes nothing; `vm_kernel_range` is the upper 1/4 of the user window as 17.3 requires and bind ops into it are refused; in-syncs are waited for synchronously inside SUBMIT and a failed dependency fails the submit with ECANCELED; a vertex submit failing after the fragment half was queued is left to the firmware's timeout recovery; queue teardown reaps the destroyed context at once; detach waits 2 s for work in flight, then fails it with ENODEV. None was seen on hardware or with Mesa. |
| LOD bias of a sampler (3D device) | The hardware applies the bias in the shader (Agx.md 11.4: the sampler has no bias field), and the backend's programs take none from the sampler; a sampler with a nonzero `lod_bias` fails the submit with Unsupported instead of sampling at the wrong level. A shader variant per bias would lift it. |
| Choices of the 3D device (G6e) | One SUBMIT per render pass, waited for; base vertex is the first vertex of a direct draw and the vertex offset of an indexed one (Vulkan's BaseVertex); a per-instance attribute's step rate 0 is the prolog's divisor 0; the clamp of an attribute is the last whole element inside its buffer from the bound offset; every texture view is the whole 2D image (layer count 1); comparisons of samplers are never made (the backend compiles no comparison lookups). None was seen on hardware. |
| GET_TIME on hardware | The registration hands `AgxDevice` a CNTPCT_EL0 counter (AgxCpu.cpp), taken to tick at 24 MHz as 17.2 says; CNTFRQ_EL0 is not read. Tested on the host with a fake counter only. |
| The bootloader's regions in the kernel's address space | The unit reaches `handoff`, `ttbs`, `pagetables` and the calibration blobs one to one (DmaMemory.hpp), which holds where the AArch64 kernel maps all RAM with normal cacheable attributes; whether the kernel's map covers memory the UEFI memory map lists as reserved has not been seen on an Apple machine. |
| The address field of an RTKit buffer reply (6.2) | The reply has 44 bits for the IOVA (36 bits of IOVA / 4096 for the OS log), while the firmware's RTKit buffer range is in the upper half (0xffff_ffae_...). The document does not say how the coprocessor extends the field; the unit sends the low bits of the firmware address and the coprocessor model resolves them the same way. To confirm on hardware. |

## Decisions

- The UAT tables are written by `AgxUatTables`, not `PageTableBuilder`: the firmware's upper first-level table lives in the reserved
  `pagetables` region and its first entries were set up by Apple's boot firmware, so the walker takes an attached root it does not own.
- The UAT walker is treated as coherent with the CPU caches: the sequence of 9.1.4 (store, full barrier, TLBI, `dsb sy`) has no cache
  maintenance, so tables are plain memory written with single 64-bit stores.
- `map()` checks the whole range before writing anything (Busy, nothing changed) and takes out what it mapped on OutOfMemory.
- The Dekker lock of the handoff is bounded at 1000 ms (TimedOut, the lock released); the document has no timeout, but a firmware that
  never releases its side would otherwise hang the kernel.
- Identity: a G14X generation code on a single-cluster chip (or a G14 code on a T602x), and a die count outside 1..`num_dies`, are
  taken as a compatible that disagrees with the hardware (EIO), like the other cross-checks of 1.2.
- RTKit: a second buffer request that is larger than the buffer already given is refused (counted, no reply); one that fits is
  answered with the same buffer. Syslog entries the buffer cannot hold, and indices past the INIT count, are acknowledged unread.
- `AgxRtkit` is not thread-safe: the device's dispatcher (the `AgxMailboxInterrupts` thread half) serializes it; `AgxMailbox::send`
  holds its own mutex.
- Mailbox interrupts: the v4 mailbox has no enable or acknowledge register, and `IInterruptLines` cannot mask a line, so a level
  `recv-not-empty` can only be lowered by emptying the FIFO inside the routine. It is drained there into a lock-free single-producer
  ring (head and tail on separate cache lines; a second caller standing in for the routine backs off on a flag). While the unit is
  interrupt-driven only the routine reads the FIFO. A full ring leaves messages in the FIFO; the line stays asserted and the routine
  runs again once the dispatcher made room (counted in `ring_full_events()`).
- `send-empty` is never attached: enabling it "only while a sender waits" needs masking at the interrupt controller (R2). Senders poll
  FULL every 100 us with the 500 ms timeout, which 6.1 allows.
- A full channel ring makes `send()` wait in 8 ms steps for at most 1000 ms (TimedOut); the document only says the sender waits.
- Event values are compared as `int32(a - b) >> 8`, which is wrap-safe for the 24-bit sequence above the slot byte.
- A VM_BIND over an already mapped range replaces it; on failure the whole range is left unmapped (the previous mapping is gone either
  way; 17.3 does not say what a failed bind leaves behind).
- The upper root in `pagetables` keeps Apple's first two entries (16 bytes) and is cleared from 0x10 on, at initialisation and at
  shutdown.
- RuntimePointers `fwlog_buf` points at the firmware log payload buffer allocated in 8.4 (12.8 shows None; 8.4 lists the buffer and
  nothing else references it).
- The channel state structures live in the Shared heap, the pipe and device-control rings in the Private heap, the other rings in the
  Shared heap (8.4 names the rings' heaps, not the states').
- A power time constant or divisor of zero, a base state above the maximum state, a maximum power of zero and more than 16 states are
  refused (Invalid); the derivations would divide by zero or overflow the HwDataB arrays.
- Globals `fault_control` defaults to 0xb (the value 12.6 gives); `AgxInitInputs::fault_control` overrides it.
- A firmware cache flush waits up to 1000 ms for the slot to leave state 1 after the ring was consumed (m1n1's order; the document only
  checks for 2), and anything but 2 is Io. The unmap is then refused and the pages stay mapped uncached: memory the firmware may still
  write back is never returned to the allocator. The flush runs under the address space's lock, so other maps wait for it.
- The firmware heaps map through the address space's lock (`LockedMapper`), so heap growth and direct maps never interleave their
  table writes.

- The RTKit boot handshake (7.2 step 13) is polled; the interrupt path starts after the GPU endpoints (step 14), so no interrupt can
  race the handshake.
- Listeners are called under the RTKit lock for syslog lines and the crash report, so they must only record.
- `AgxTxChannel::wait_consumed` asks whether the read index has passed the target (modulo the ring), not whether it equals it: with several
  senders the firmware can move past a target in one step. AgxChannelTest has a wrap case for it.
- Device control is serialized with its consume wait, so a timeout belongs to the message that caused it.
- The calibration comparison logs the first byte where the built HwDataA/B differ from the firmware's copy.
- Work-queue lock order: event router, then work queue. The completion sink runs under both and must only record. A submit whose pipe
  send or doorbell fails returns the error and leaves the commands queued (a later RunWorkQueue names them; an error or crash fails them).
- Tiler heap lock order: buffer manager, then heap. `AgxBufferManager::grow` (GrowTVB) runs under the manager's lock so the heap cannot
  be destroyed meanwhile; `destroy()` refuses (Busy) while renders are in flight. A growth allocates every block before publishing any,
  so a failure adds none. A replaced TPC buffer is kept until the heap is idle (renders in flight may still use it).
- The per-VM heaps accept alignments up to 32 KiB (`AgxHeap::kMaxAlignment`); a chunk is placed on that alignment, leaving a hole.
- A render's Barrier (fragment waits for the vertex pass) and InitBuffer, and the user barriers of a submit, are ring entries that share the
  event value of the command after them (`AgxQueuedCommand::prefix`, up to 4): they are not reported to the completion sink, and the
  command's completion frees their ring entries. `reserve()` takes the ring-entry count beside the command count.
- The submit fence holds 256 submits in flight (Busy beyond); its cookie carries a generation so a late completion of a reused entry is
  ignored. The listener is called with the router and queue locks held (it must only record), outside the fence's own lock.
- The halt poll of 14.2 spins on the clock for 100 ms without sleeping, as the document says; it runs on the dispatcher thread only.
- A ChannelError copies the owning queue's QueueInfo address out under the routing lock (`AgxEventRouter::queue_info_of`) before failing
  the slot, so RecoverChannel never reads a work queue that was released meanwhile.
- Status gains Canceled (ECANCELED) and NoData (ENODATA) for the 14.4 codes "killed" and "unknown".
- Control streams are written into 64 KiB chunks from `IAgxStreamMemory`; each chunk is cleared before use (the VDM reads ahead past a
  terminate). A writer's first failure sticks: every later call returns it, so a caller checks once at `terminate()`.
- The stream walker (`agx_walk_stream`) is the unit's own check of a stream before submission and its tool in tests: it follows links
  with a return stack of 16, stops after a block budget (a stream may jump to itself), and refuses anything the document does not
  define.
- A zero-size dispatch is refused, and a workgroup must have 1 to 1024 threads.
- Retired GpuContextData waits in a fixed array of 64 (no allocation on the destroy path); one reaper at a time, each context stays
  listed until the firmware took its DestroyContext.

## Integration requests

- **R1 Reserved-memory nodes as references** (no longer blocking: the registration opens the UEFI-published tree itself). The six regions are `reserved-memory` children without a `compatible`, so the platform
  bus does not list them and `IPlatformBus::by_phandle` cannot find them. The unit reads them from the devicetree through
  `AgxFdtRegionResolver(FdtReader)`, which the registration (G7) can only use if the platform hands the unit the tree. Wanted: either a
  `PlatformReferenceKind::MemoryRegion` on `PlatformDevice` (base, size, status, name from `memory-region-names`) filled by
  `FdtPlatformBus`, or access to the `FdtReader` through `DriverServices`. The power properties of 15.2 (D2) also need the tree: the OPP tables are
  children of nodes reached through phandles (`operating-points-v2`, `apple,cs-opp`, `apple,afr-opp`), which `PlatformDevice` does not
  carry, so `agx_read_power_config` takes an `FdtReader`; the `FdtReader` route serves both. Until then `AgxBusRegionResolver` works only on platforms
  that list the regions as devices.
- **R4 Apple AIC interrupt specifiers.** `FdtReader::decode_interrupt` reads every three-cell specifier as an Arm GIC's (type 0 = SPI,
  number + 32), so the AIC's `<0 578 4>` (AIC_IRQ, number 578, level high) becomes line 610, and on T600x/T602x the AIC2's four cells
  (die, type, number, flags) are not decoded at all. Wanted: decoding by the interrupt controller's compatible (`apple,aic`: cells type,
  number, flags with type 0 = IRQ and 1 = FIQ; `apple,aic2`: die, type, number, flags), and an interrupt-line provider for the AIC. Until
  then the unit attaches the wrong number; its 10 ms watchdog detaches a line that never fires and polls (B8), so the GPU still works,
  only slower. `AgxRegistrationTest` pins today's decoding (line 610).
- **R2 (optional) Masking a line.** `IInterruptLines::mask(number)` / `unmask(number)` would let the unit enable `send-empty` only while
  a sender waits (6.1) instead of polling, and keep `recv-not-empty` masked while the ring is full instead of re-entering the routine.

- **R3 DRM file layer.** `AgxFile::ioctl(number, argument, IAgxUserMemory&)` takes the copied-in argument block and a view of the caller's
  memory; the render node needs a DRM file object that owns one `AgxFile` per open, copies arguments in and out by the ioctl's size,
  implements `IAgxUserMemory` over the process's address space, routes `mmap` of an offset through `AgxFile::mmap_lookup` (16 KiB
  pages of `AgxGemObject`, writeback or write-combined by `writeback()`), and closes GEM handles. The generic DRM ioctls are not the
  unit's: SYNCOBJ_CREATE/DESTROY/WAIT/TIMELINE_WAIT/TRANSFER/SIGNAL/QUERY and sync-file import/export should call
  `AgxFile::sync_objects()`; PRIME export/import should check `AgxFile::export_check()` and share `AgxGemObject` pages.
- **R5 IGraphicsDevice.hpp on AArch64.** `src/Graphics/Graphics3D/IGraphicsDevice.hpp` declares virtual functions with `float` and
  `Vec4` parameters and returns (`begin_feedback(float)`, `sample_volume(uint32_t, float, float, float)`, ...), which GCC refuses
  under the AArch64 kernel's `-mgeneral-regs-only` ("requires 'float' type support, but ABI 'aapcs' does not support it") as soon as
  the header is included. This unit builds only for AArch64, so its `graphics::IGraphicsDevice` (G6) cannot be in the kernel image.
  Wanted: the interface buildable there (floats carried as bit patterns at the virtual boundary, or the float-taking texture-sampling
  callbacks moved to a header the kernel does not include), or a decision that AArch64 GPU drivers offer their device only through a
  float-free adapter. The unit's fixed-function state (`AgxPipelineState`) is already float-free and kernel-built; only the translation
  from the interface's structures (`AgxPipelineDesc.hpp`) and the device itself (`AgxGraphicsDevice.hpp/.cpp`, G6e) are host-only:
  once the header compiles there, `AgxInstance` can create an `AgxGraphicsDevice` over an `AgxClient` of its render node and offer it.

## How to check

```bash
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Apple/Agx --clean
```

One test by name: `scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Apple/Agx --test AgxRtkitTest`. Tests: AgxChipTest,
AgxIdentityTest, AgxMailboxTest (four sending threads, three raising cores against the interrupt path), AgxMailboxPumpTest (no threads:
`tests/KernelStubs.cpp`), AgxRtkitTest (with `tests/FakeAgxAsc.hpp`), AgxUatTest (the Dekker lock against a firmware thread),
AgxMemoryTest (four allocating threads), AgxChannelTest (four senders and a firmware thread, eight slot threads), AgxBindingTest.
AgxLayoutTest, AgxCacheFlushTest (a firmware model serving the FwCtl ring; firmware space and VM unmaps; four flushing threads against
a firmware thread), AgxInitDataTest (power configuration from devicetree blobs, the InitData tree for six chip and layout pairs, OOM at
every allocation), AgxGpuTest (bring-up against `tests/FakeAgxFirmware.hpp` for T8103 12.3 and 13.5, T8112 13.5, T6022 13.5; dispatch,
decoders, device control, lazy DestroyContext, crash, every named failure, OOM at every allocation), AgxWorkQueueTest (typed offsets,
limits, wrap, errors, OOM, four submitters against a firmware thread), AgxMicrosequenceTest (no threads), AgxComputeTest, AgxTilerHeapTest
(tiling geometry, typed Info/Scene/InitBuffer offsets, slots, limits, OOM, GrowTVB on one thread against renders on another), AgxRenderTest,
AgxSubmitTest (four threads on the submit fence), AgxRecoveryTest, AgxControlStreamTest, AgxImageTest, AgxUapiTest (four threads on fences and sync objects), AgxDeviceTest (two submitting processes against the completing firmware) (these four also built by hand with
ASan and UBSan into `build/hosttmp/Agx/asan` and `build/hosttmp/agxdev`, clean). AgxWorkQueueTest and AgxCacheFlushTest also pass under
ThreadSanitizer (built by hand into `build/hosttmp`). AgxShaderEncoderTest, AgxShaderBackendTest (the TGSI programs on an instruction model;
`AGX_DEBUG=1` prints why a program was refused), AgxTileProgramTest, AgxVertexPrologTest, AgxHelperTest (the helper on a model of the
hardware's side of 10.7), AgxSpilledTargetTest (the spilled-target epilog and clear on a model with a heap in memory),
AgxPipelineStateTest (both also built by hand with ASan and UBSan into `build/hosttmp/agxdev`, clean), AgxClientTest and AgxPassTest
(the client and a pass against the firmware model, `tests/FakeAgxRig.hpp` with a completing firmware thread), AgxLinkerTest (the linker,
code heap, helper runtime and occlusion pool, against the firmware model), AgxGraphicsDeviceTest (the 3D device against the firmware model).
Last result (wave 2, pass 5):

```
compile aarch64: ok (52 sources, 0 warnings)
test AgxChipTest: passed
test AgxIdentityTest: passed
test AgxMailboxTest: passed
test AgxRtkitTest: passed
test AgxUatTest: passed
test AgxMemoryTest: passed
test AgxChannelTest: passed
test AgxMailboxPumpTest: passed
test AgxBindingTest: passed
test AgxLayoutTest: passed
test AgxCacheFlushTest: passed
test AgxInitDataTest: passed
test AgxGpuTest: passed
test AgxWorkQueueTest: passed
test AgxMicrosequenceTest: passed
test AgxComputeTest: passed
test AgxTilerHeapTest: passed
test AgxRenderTest: passed
test AgxSubmitTest: passed
test AgxRecoveryTest: passed
test AgxControlStreamTest: passed
test AgxImageTest: passed
test AgxUapiTest: passed
test AgxDeviceTest: passed
test AgxRegistrationTest: passed
test AgxShaderEncoderTest: passed
test AgxShaderBackendTest: passed
test AgxTileProgramTest: passed
test AgxVertexPrologTest: passed
test AgxHelperTest: passed
test AgxSpilledTargetTest: passed
test AgxPipelineStateTest: passed
test AgxClientTest: passed
test AgxPassTest: passed
test AgxLinkerTest: passed
test AgxGraphicsDeviceTest: passed
driver-unit-check: Agx passed
```
