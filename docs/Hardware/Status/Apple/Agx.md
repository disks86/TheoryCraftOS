# Apple AGX GPU (G13, G14): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/Apple/Agx` (manifest `Driver.unit`, name `Agx`, built into the AArch64 kernel only)
is written from [docs/Hardware/Apple/Agx.md](../../Apple/Agx.md) and its companions `Agx.Firmware.md`, `Agx.Structures.md`,
`Agx.Opcodes.md` and `Agx.Formats.md`. It is in bring-up: implementation pass 6 of 6 is done (the checklist below says what exists).
It is not registered yet (no `register` line in the manifest): the kernel side is built bottom-up and the instance is added once the
firmware bring-up stands on its own. **Nothing in it has run on hardware**; the parts that exist are complete against register models
and device models written from the document.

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
- [ ] F5 Suspend/resume (15.3): see Open gaps (no restart sequence is known).

### G. User interface and upper layers (11, 17)

- [ ] G1 `drm_asahi` structures and validation (17.1 to 17.4), parameters (17.2). Done: the SUBMIT command buffer and its validation
  (E7). Open: the ioctl structures, the other ioctls, the parameters, the submit path calling `before_kernel_allocation()`.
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
- [ ] G4 Tilebuffer layout (11.3: packing, spilling, sample size, tile size, the USC Shared record) and ZLS control (11.7: control
  words, buffers, strides, clear values) are done (`AgxTilebuffer.hpp/.cpp`). Open: the background and end-of-tile programs, which are
  shader code and need the G5 encoder.
- [ ] G5 Shader instruction encoder from Agx.Opcodes.md and the `IShaderBackend` (11.9).
- [ ] G6 `graphics::IGraphicsDevice` over the above.
- [ ] G7 Registration (`AgxRegistration.cpp`), `IDriverInstance`, `probe()`.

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
| 11.3 tilebuffer, 11.7 ZLS | `AgxTilebuffer.hpp/.cpp` | AgxImageTest | layout, spilling, tile sizes and ZLS words complete; background and end-of-tile programs open (G5) |

## Never run on hardware

No Apple machine and no QEMU model of the AGX coprocessor exist here, and this host has no `qemu-system-aarch64`. Everything is checked
against register models and a model of the RTKit coprocessor written from the document. The unit is not yet reachable from any kernel
(it has no registration function).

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
| Background and end-of-tile programs (11.3) | They are USC programs; the unit has the USC word blocks for them (with the no-spill rule) but no instruction encoder yet (G5). |
| Facts derived where the documents are silent (G2 to G4) | Swizzles and border bit widths come from the API format and channel names; the PBE swizzle is the inverse of the format swizzle (a padding channel reads R); compressed levels use 16-aligned sizes halved rounding up; the tile of a power-of-two tail level is clamped to its smaller side; the ZLS stride of a single layer that is not a page multiple is one page; uniform ranges may not cross the 256-register bank of Uniform High; overlapping structure fields are ORed as Mesa does (the descriptors range-check the stride fields so they never reach bits 126/127). None was seen on hardware. |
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

- **R1 Reserved-memory nodes as references.** The six regions are `reserved-memory` children without a `compatible`, so the platform
  bus does not list them and `IPlatformBus::by_phandle` cannot find them. The unit reads them from the devicetree through
  `AgxFdtRegionResolver(FdtReader)`, which the registration (G7) can only use if the platform hands the unit the tree. Wanted: either a
  `PlatformReferenceKind::MemoryRegion` on `PlatformDevice` (base, size, status, name from `memory-region-names`) filled by
  `FdtPlatformBus`, or access to the `FdtReader` through `DriverServices`. The power properties of 15.2 (D2) also need the tree: the OPP tables are
  children of nodes reached through phandles (`operating-points-v2`, `apple,cs-opp`, `apple,afr-opp`), which `PlatformDevice` does not
  carry, so `agx_read_power_config` takes an `FdtReader`; the `FdtReader` route serves both. Until then `AgxBusRegionResolver` works only on platforms
  that list the regions as devices.
- **R2 (optional) Masking a line.** `IInterruptLines::mask(number)` / `unmask(number)` would let the unit enable `send-empty` only while
  a sender waits (6.1) instead of polling, and keep `recv-not-empty` masked while the ring is full instead of re-entering the routine.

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
AgxSubmitTest (four threads on the submit fence), AgxRecoveryTest, AgxControlStreamTest, AgxImageTest (both also built by hand with
ASan and UBSan into `build/hosttmp/Agx/asan`, clean). AgxWorkQueueTest and AgxCacheFlushTest also pass under
ThreadSanitizer (built by hand into `build/hosttmp`).
Last result (wave 2, pass 1):

```
compile aarch64: ok (30 sources, 0 warnings)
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
driver-unit-check: Agx passed
```
