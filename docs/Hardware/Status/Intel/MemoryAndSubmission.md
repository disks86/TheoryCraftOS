# Intel GPU memory management and command submission: state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission` (manifest `Driver.unit`, name `IntelMem`, namespace
`hardware::intel_mem`) is a wave 1 **library unit**: it has no registration function and offers no upper interface by itself. The
Intel family units of wave 2 (Gen3 to Xe2Xe3) include it for identification, forcewake, the pcode mailbox, stolen memory and the GGTT,
page tables, fences, PAT, TLB invalidation, ring-buffer and execlist submission, context images, engine interrupts, RC6/RPS and reset,
and register their own PCI devices. It is built for every kernel image (`arch: all`; discrete Intel cards sit on PCI on any
architecture). It is written from [docs/Hardware/Intel/MemoryAndSubmission.md](../../Intel/MemoryAndSubmission.md) and its companions.
**It has never run on hardware**, and no QEMU machine has an Intel GPU: everything is checked against register models written from the
document.

Implementation pass 11 (the sixth pass of the current six-pass run). The checklist below is the plan, in bring-up order; ticked items are implemented and tested.
After pass 1: A1 to A3, B1 and C1 to C6 were done (identification, the generated tables, forcewake, register access, the GT FIFO,
Ironlake's dummy write and the pcode mailbox). Pass 2 added C7, C8 and D1 to D14: the chipset flush, multicast steering with the
generated steering tables, stolen memory, the GGTT (entries, enable, manager, `MI_UPDATE_GTT`), the aliasing and full PPGTT, fences,
swizzle detection, the PAT tables and TLB invalidation. Pass 3 added B2 and E1 to E14: the Commands and CommandParser companion tables
(generated), every MI command encoder the submission paths use in each generation's form, the ring writer, ring-buffer engine bring-up,
ring-mode requests, legacy `MI_SET_CONTEXT` contexts, gen 6/7 semaphores, execlist setup (i915 and xe), context descriptors, ELSP and the
gen 11 submit queue, the context status buffer in its three formats, context images from the generated layouts with the Xe2 indirect
ring state page, the golden image, restore-time batches with the gen 12 timestamp restore, the i915 and xe request framing,
preemption, preempt-to-idle, timeslicing and the preemption granularity. Pass 4 added F1 to F3, G1 to G7 and H1: engine and PM
interrupts for every generation (the gen 11+ selector/identity handshake, class 4 sources, the media GT), the `RING_IMR` policy and
waiter counting, RC6 for every column of 15.1 with residency counters, RPS (limits, encodings, thresholds, the step governor, the gen 12
timer emulation, Valleyview/Cherryview through a sideband interface), the ring frequency table, the command-streamer clock, reset for
every row of 15.3, hang detection and the GTT quirks. Pass 5 added J1 and J2 (`IntelMemGt`: the initialization order of section 7 over
the unit's parts with the family unit's steps as hooks, undone at every failing step, suspend and resume) and the i915 command parser of
17.1 (`IntelMemCommandParser`, the parser part of I4). Pass 6 added I1 and I3: the i915 and xe uAPI structures, ioctl numbers and
constants generated from the UapiI915 and UapiXe companions (`IntelMemUapiI915.hpp`, `IntelMemUapiXe.hpp`, every size and offset
checked), the user-memory interface and the extension-chain walker (`IntelMemUapi.hpp`), `GETPARAM` with every parameter, `QUERY` with
every item, `REG_READ` (`IntelMemI915Info`), and the VM and context ioctls with every context parameter, the engine map and its
extensions, SSEU and `GET_RESET_STATS` (`IntelMemI915Context`). Pass 7 added I2: the fence model the GEM, sync-object and xe paths share
(`IntelMemDmaFence`: request, standalone and array fences, with a waiter interface and the kernel's waiter) and the i915 GEM objects
(`IntelMemI915Gem`, `IntelMemI915GemFile`): `GEM_CREATE`/`CREATE_EXT` with all three extensions, `GEM_MMAP`, `MMAP_GTT`, `MMAP_OFFSET`
with the fake-offset space and its per-file allowance, `PREAD`/`PWRITE`, `SET_DOMAIN` with the CPU/GTT/WC domain machine,
`SET_TILING`/`GET_TILING`, `SET_CACHING`/`GET_CACHING`, `MADVISE` with purging and the shrinker, `USERPTR`, `BUSY`, `WAIT`,
`GET_APERTURE`, and the handle calls the DRM core forwards. They are library code behind the DRM layer of R1. Pass 8 added I6: the
DRM sync objects, sync files and dma-buf sync-file ioctls of the MesaSubmission companion (section 3), generated structures and request
codes (`IntelMemUapiSync.hpp`), timeline chain nodes in `IntelMemDmaFence` (contexts, lookups, unlinking of signalled nodes, merging,
a reaper that frees long chains without recursion), and `IntelMemSyncObj` (every ioctl's rules, waits with wait-for-submit and
wait-for-available, eventfds, `SYNC_IOC_MERGE`, dma-buf export/import over `IIntelMemReservation`). Pass 9 added the execbuffer front
end of I4 (`IntelMemI915Execbuffer`: 17.1 steps 1 to 5 and 7 with the fence array, timeline fences, input and output sync files,
engine selection, relocations and offsets written back, and the signals at the end), the GEM calls the submission path needs
(`prepare_for_gpu`, `move_to_active`, kernel reads and writes, an object observer) and the parser's jump rewrite into the shadow. Pass 10 finished I4: placement (17.1 step 6) with an address-space manager per VM
and for the GGTT (`IntelMemI915Bind`: every misplacement rule, soft-pinning, eviction of idle bindings oldest first, `ENOSPC`, the
aperture, Sandy Bridge's guard pages, gen 3 fence layouts and registers, the GGTT's aliasing tables, objects freed while bound, the
shrinker dropping idle bindings before it purges), the command parser's shadow (step 8: a kernel-owned object, bound privileged in the
GGTT on gen 7 or read-only in the VM on the gen 9 blitter), and submission (step 9 and IoctlSemantics 1.15: the ring throttle, one
request per batch on the family unit's scheduler with the context's parameters, input, submit and timeline fences, implicit
synchronisation, the gen 7 SOL reset, the batch or shadow start and the trampoline, requests skipped for a closed context, the bindings
and objects marked active), with `IntelMemI915Execbuffer::execute` running the whole ioctl. Pass 11 added I5, the xe interface: `DEVICE_QUERY` with all eleven
queries (`IntelMemXeQuery`: the two-call size rule, engine cycles read under forcewake with the CPU clock around it), and
`IntelMemXeDevice`/`IntelMemXeFile` for `GEM_CREATE` (with the PXP extension), `GEM_MMAP_OFFSET` (and the PCI barrier page),
`VM_CREATE`/`VM_DESTROY`, the exec-queue calls (placements, every property, multi-queue groups, ban reasons), `WAIT_USER_FENCE`,
`VM_BIND` (the mapping list of each VM, split and merged per operation, applied as one job and undone on failure), `EXEC` and
`MADVISE`, over `IIntelMemXeBackend` (the family unit's page tables and GuC scheduler). The unit check passes.

## Checklist

Section numbers are those of the hardware document. An item is ticked only when the document's behaviour for it is implemented in
full and covered by a host test (exact register sequences, every timeout, all-ones devices, failure paths).

### A. Identification (1, 4)

- [x] A1 Platform table: every platform of section 1 with its graphics version, GGTT entry format, entry size, per-process table kind,
      submission mode, forcewake scheme, fence count, aperture, DMA address width, GTT mapping type (4.1), physical or GGTT status page
      (10.1); `IntelMemPlatform.hpp`.
- [x] A2 `GMD_ID` decode (graphics `0xd8c`, media `0x380d8c`): architecture, release, revision; version x 100.
- [x] A3 Engine register bases for every engine class and instance and generation (4.3), the media GT offset (`0x380000`), engine
      fuses (`GEN11_GT_VEBOX_VDBOX_DISABLE`, polarity change at 12.55).
- [ ] A4 PCI device ID lists per platform. The lists are in the per-generation documents (section 1 says so): the wave 2 family units
      own them and pass the platform in. Not this unit's; listed here so that it is not forgotten.

### B. Generated tables (2, companions)

- [x] B1 `generate_tables.py`: `IntelMemRegisters.hpp` (offsets of the i915-named engine, GT, device and pcode registers),
      `IntelMemForcewakeTables.hpp` (the 9 range tables and 6 shadow tables), `IntelMemContextLayouts.hpp` (the 20 register-state
      layouts), `IntelMemSteeringTables.hpp` (the 10 steering tables of the Steering companion, 137 ranges), `IntelMemPatTables.hpp`
      (the Xe2/Xe3/Xe3p PAT table, `PAT_ATS`, `PAT_PTA`), each checked for order and consistency by the script.
- [x] B2 Commands companion constants and the CommandParser companion tables (needed by E1 and I-items).

### C. Access patterns (6)

- [x] C1 Forcewake domains per platform (request and acknowledge registers of 6.2 for Sandy Bridge, Ivy Bridge, Haswell/Broadwell,
      Valleyview/Cherryview, gen 9, gen 11 and later, Meteor Lake GT acknowledge, the media GT copies), reference counts, the wake
      protocol (wait for clear, request, wait for set), the gen 9 fallback procedure, the gen 6 to 8 thread-status wait, release, the
      all-ones (MMIO dead) check, the 1 ms hold after the last user.
- [x] C2 Forcewake reset-time clear (`0xffff0000`, `0xefff0000` from gen 12, Sandy Bridge `0`), the Ivy Bridge `ECOBUS` probe with
      the fall-back to the Sandy Bridge pair.
- [x] C3 Register access with automatic forcewake: per-platform range lookup from the generated tables, shadowed writes, the
      `0x40000`/`0x116000` lookup bounds, the media GT (`0x380000` for offsets below `0x40000`), 64-bit reads high/low/high.
- [x] C4 Ironlake dummy write before every access (6.3).
- [x] C5 GT write FIFO on gen 6, 7 and Valleyview (free-entry wait, `GTFIFODBG` clear at start), Cherryview stall bits (6.4).
- [x] C6 Pcode mailbox: busy check, data registers, command and parameters, the read and write wait schedules, the gen 6 and gen 7+
      error decodes (6.5).
- [x] C7 Chipset flush: gen 2 `I830_HIC`, gen 3 to 5 `IFPADDR` flush page set-up and flush (6.6). The caller passes the bridge's
      configuration space, a free bus page for `IFPADDR` and later an uncached mapping of that page (`IntelMemChipsetFlush::attach`);
      see Integration requests.
- [x] C8 Multicast steering (6.7): selectors per generation, default steering, steered read, unicast and multicast write, the 12.70+
      hardware semaphore with GT forcewake held, steering tables of the Steering companion, DSS-per-group N.

### D. Memory (9)

- [x] D1 GMCH control word decode for every row of 9.1 (stolen size, GTT size), the Meteor Lake `GGC` form, 12.50+ fixed GTT; number
      of GGTT entries and GGTT address space.
- [x] D2 Stolen base per platform (i830, i845G, i85x, i865, gen 3 to 10 `BSM`, gen 11+ 64-bit `BSM`, DG1/DG2 `DSMBASE`, Meteor Lake
      BAR 2 + 8 MiB), and the gen 2 to 4 GTT-inside-stolen exclusion.
- [x] D3 Reserved area at the top of stolen memory per platform; the Meteor Lake media GT PSMI buffer; Wa_22018444074 direct access.
- [x] D4 GuC WOPCM size from `STOLEN_RESERVED` bits 9:7 (8).
- [x] D5 GGTT entry encoders and decoders for every row of 9.2 (i810 to Meteor Lake, Haswell cache values, gen 6/7 address readback).
- [x] D6 Gen 2 to 5 GTT enable sequence; 965 and G4x/Ironlake `PGTBL_CTL` size handling; GTT location per generation.
- [x] D7 GGTT manager: allocator, scratch fill, last-entry guard, two reserved pages, GuC exclusions, mappable limit, cache-colour guard
      pages (Sandy Bridge), shadow copy and rewrite on resume, Wa_22019338487 periodic `GMD_ID` write, Broxton/Cherryview posting
      reads, SR-IOV VF slice.
- [x] D8 `MI_UPDATE_GTT` emission with the 511-entry limit.
- [x] D9 Gen 6/7 aliasing PPGTT: directory entries in the GGTT (64 KiB aligned), `PP_DIR_BASE` value, enable sequences for Sandy Bridge,
      Ivy Bridge/Valleyview and Haswell.
- [x] D10 Gen 8+ PPGTT: 3, 4 and 5 levels, entry bits per generation, PAT bits per level, scratch at every level, 2 MiB and 1 GiB
      leaves, 64 KiB through IPS (before 12.55) and PS64 or compact tables (12.55+), null pages (xe).
- [x] D11 Fences: register formats gen 2/3 and gen 4+, write order, tiling and placement validation, counts, LRU stealing.
- [x] D12 Bit-6 swizzle detection for every row of 9.4.
- [x] D13 Private PAT tables: Broadwell, Skylake-class, Cherryview/Broxton/Geminilake, Ice Lake, gen 12/DG2, Meteor Lake, Xe2/Xe3 (with
      `PAT_ATS`, `PAT_PTA`, 20.01 limit), Ponte Vecchio; cache-level to index choice.
- [x] D14 TLB invalidation for every row of 9.6, with the poll schedule and forcewake.

### E. Submission (10)

- [x] E1 MI command encoders and a ring writer (free space, 8-byte tail padding, wrap with `MI_NOOP`, the i830/i845G 128-byte rule).
- [x] E2 Ring-buffer engine bring-up (10.1 steps 1 to 9), physical or GGTT status page, the gen 6 video-decode tail handshake.
- [x] E3 `MI_BATCH_BUFFER_START` per generation; ring-mode request framing (flush, batch, sequence-number store, user interrupt).
- [x] E4 Legacy context sizes (`CXT_SIZE`, `GEN7_CXT_SIZE`, Haswell fixed) and the `MI_SET_CONTEXT` switch sequence with PPGTT
      reload, Haswell PSMI and gen 5 suspend flush (10.2).
- [x] E5 Gen 6/7 inter-engine semaphores (10.2.1): mailbox map, signal and wait emission, reset.
- [x] E6 Execlist engine setup, i915 and xe variants (10.3.1).
- [x] E7 Context descriptors per generation (10.3.2).
- [x] E8 ELSP (gen 8 to 10) and ELSQ/`EXECLIST_CONTROL` (gen 11+) submission with lite restore and force restore rules (10.3.3).
- [x] E9 CSB pointer reset and processing in the three entry formats, torn-read handling, `EXECLIST_STATUS` decode (10.3.4).
- [x] E10 Context images from the generated layouts: sizes (10.4.1), register state with context control and `MI_MODE` slot,
      ring and PDP slots, Xe2 indirect ring state (10.4.2, 10.4.3).
- [x] E11 Golden context capture and new contexts from it (10.4.4).
- [x] E12 Indirect-context and per-context batches; gen 12 timestamp restore (10.4.5).
- [x] E13 Request framing in the context ring, i915 (10.3.5 steps 1 to 7) and xe; preemption busy-wait; completion by sequence number.
- [x] E14 Timeslicing and preemption without the GuC (10.5).

### F. Interrupts (14)

- [x] F1 Gen 2 to 4, gen 5, gen 6/7 (with PM registers) and gen 8 to 10 engine interrupt bits and registers.
- [x] F2 Gen 11+ enables, masks, master and DW registers, the selector/identity handshake, class 4 sources.
- [x] F3 `RING_IMR` policy for execlist and ring mode.

### G. Power, clocks, reset (15)

- [x] G1 RC6 programming for every column of 15.1, disable, manual control, residency counters (BXT units, VLV/CHV 40-bit window).
- [x] G2 RPS: capabilities per platform, units, request and status encodings, thresholds and intervals, control, limits,
      `PMINTRMSK`, the step algorithm, the gen 12 timer emulation.
- [x] G3 Ring frequency table through pcode.
- [x] G4 Valleyview/Cherryview Punit frequencies through `IIntelMemSideband` (the IOSF sideband itself belongs to DisplayLegacy.md: see
      Integration requests).
- [x] G5 Reset for every row of 15.3: config-byte resets, G4x, Ironlake, `GDRST`, engine readiness, retries, DG2 pre-reset, SFC locks,
      stop with Wa_22011802037, Meteor Lake GSC handshake; gen 2 reports unsupported. Re-programming after reset uses the existing
      primitives (engine start, CSB reset, `reset_ring`, golden image) and is sequenced by the GT object of J1.
- [x] G6 Hang detection (15.4).
- [x] G7 Command-streamer clock per generation (15.5), including the Ice Lake context timestamp.

### H. Quirks (16)

- [x] H1 The memory and submission quirks of section 16 not already part of an item above (L3 LRA, `GAMW` 64 KiB enable,
      `HSW_GTT_CACHE_EN`).

### I. User interface (17)

- [x] I1 i915 `GETPARAM` and `QUERY` with the values a platform has (pass 6: `IntelMemI915Info`, every parameter 1 to 59, every query
      item, `REG_READ`, the extension walker, the generated i915/xe uAPI headers; the family unit fills `I915DeviceFacts`).
- [x] I2 i915 GEM objects: create, create-ext, mmap offsets, set-domain, tiling, caching, madvise, userptr, busy, wait, aperture
      (pass 7: `IntelMemI915Gem` / `IntelMemI915GemFile` over `IIntelMemI915GemBackend`, every rule of IoctlSemantics 1.3 to 1.11 in
      the reference's order, plus `PREAD`/`PWRITE` (1.8), `GEM_MMAP` (1.4), `GEM_CLOSE` and handles for flink/PRIME, PRIME-imported
      objects, the userptr invalidation hook, `mmap()` lookup of fake offsets for the DRM layer; `IntelMemDmaFence` for the fences).
      The page-fault side of a mapping (what happens when the process touches a GTT/WC/WB/FIXED mapping) belongs to R1, see there.
- [x] I3 i915 VMs and contexts with every parameter (pass 6: `IntelMemI915Context`: `GEM_VM_CREATE`/`DESTROY`, `GEM_CONTEXT_CREATE(_EXT)`
      with the `SETPARAM` chain, `DESTROY`, `GETPARAM`/`SETPARAM` of every parameter on proto and real contexts, the engine map with
      load balance, bond and parallel submit, gen 11 SSEU, `GET_RESET_STATS`). What the parameters do at execution is I4's.
- [x] I4 i915 execbuffer: argument checks in order with their error codes, relocations and soft-pinning, placement, command parser.
      Pass 5: the command parser (`IntelMemCommandParser`). Pass 9 (`IntelMemI915Execbuffer::prepare`/`relocate`/`finish`): steps 1
      to 5 and 7 of 17.1 with every error code, offsets written back, IoctlSemantics 1.15 steps 7 and 8. Pass 10: step 6 (`place`, on
      `IntelMemI915AddressSpace`/`IntelMemI915Bindings`: a binding stays unless smaller than pad-to-size, misaligned, pinned elsewhere,
      a relocated unpinned batch below 256 KiB, above 4 GiB without the 48-bit flag, outside the aperture or the gen 3 fence layout;
      otherwise rebound at the soft-pinned address or first fit, evicting idle bindings oldest first, `ENOSPC`; a second pass with the
      call's own idle bindings dropped, soft-pinned objects first; `NEEDS_GTT`, secure batches and Sandy Bridge's instruction-domain
      relocations add the GGTT entries; a misplaced binding the GPU still uses is waited for); step 8 (`parse`: the shadow object
      from `IntelMemI915Gem::make_internal`, bound where it runs, the parser's checked copy written into it); step 9 (`submit`: the ring
      throttle with `EWOULDBLOCK`/`EINTR`, one request per batch through `IIntelMemI915Submission` with `I915RequestParams` (priority,
      bannable, recoverable, persistence, error capture, protected content, low latency) and the slot's engines and SSEU (physical,
      virtual, parallel with an array fence), the single-timeline context's last request, the bit 16 and bit 20 fences, the fence
      array and timeline waits, implicit synchronisation (writers for readers, everything for writers, dirty cache lines cancelling
      async), reserve-then-activate so nothing fails after the requests are built, the gen 7 SOL reset, the shadow privileged and its
      trampoline unprivileged, a secure batch privileged, the chipset flush, requests skipped (and `ENOENT`) for a context closed
      meanwhile, signals made and the output sync file installed only on success); `execute` for the whole ioctl. Tests: placement
      (`IntelMemI915BindTest`, also under TSan) and the execbuffer test's placement, parser, submission, fault-at-every-access and
      bit-flip cases. What reaches user space is R1's (the DRM dispatch, the `_WR` copy-back); what runs the requests is the family
      unit's scheduler.
- [x] I5 xe device query, GEM create, mmap offset, VM create/destroy, VM bind, exec queues, exec, user fences, madvise. Pass 11:
      `IntelMemXeQuery` (UapiXe and IoctlSemantics 2.1: engines, memory regions with used sizes for perfmon callers, config, GTs,
      topology, engine cycles, hwconfig, uC firmware versions, OA units, PXP status, EU stall; every size, pad and fault rule),
      `IntelMemXe`/`IntelMemXeSubmit` (2.2 to 2.6: GEM rules and caching against placement, the PXP set-property extension, fake offsets
      and the PCI barrier, VM flag rules with scratch pages and fault mode, exec-queue placement with logical contiguity, VM-bind queues,
      priority, timeslice, PXP, hang replay, state-cache fix, multi-queue groups of up to 64, `GET_PROPERTY` ban reasons, `SET_PROPERTY`
      group priority, user-fence waits with every operator and timeout form, an interrupted wait, a queue reset; `VM_BIND` with every
      operation and flag rule, the per-object rules (range, offset, 64 KiB VRAM pages, coherency against CPU caching, compression,
      imported buffers, PXP keys, private objects), syncs in and out, user fences, the no-op path; `EXEC` with parallel queues, the
      in-flight limit, bans, long-running VMs, the syncs-only path, userptr repin, waits for pending binds, bookkeeping fences in shared
      objects; `MADVISE` atomic, PAT, preferred location and purgeable state with splitting; `VM_QUERY_MEM_RANGE_ATTRS` and `VM_GET_PROPERTY` with the
      fault log the family unit's page-fault handler fills, added in the review pass). Tested by `IntelMemXeQueryTest` and
      `IntelMemXeTest` (faults at every access, bit flips of bind operations, threads; both also under TSan). The ioctl dispatch and the
      CPU-side mappings are R1's; page tables, GuC queues and the jobs are the family unit's (`IIntelMemXeBackend`).
- [x] I6 DRM sync objects and dma-buf sync files (MesaSubmission companion) (pass 8: `IntelMemSyncObj` / `IntelMemSyncObjects` /
      `IntelMemSyncObjFile` over `IIntelMemSyncFiles`: `SYNCOBJ_CREATE` to `SYNCOBJ_EVENTFD` with every rule of 3.3 in the reference's
      order, binary and timeline use on `IntelMemDmaFence` chain nodes, `find_fence`/`add_point`/`replace_fence` for the submission
      paths; `SYNC_IOC_MERGE`; `DMA_BUF_IOCTL_EXPORT_SYNC_FILE`/`IMPORT_SYNC_FILE` over `IIntelMemReservation`, which i915 objects
      provide through `IntelMemI915Reservation`).

### J. Bring-up and life cycle (7, 15)

- [x] J1 The initialization order of section 7 as one GT object, failing cleanly at each step (`IntelMemGt`; steps 9 to 12, whose
      content is in other documents or needs the family unit's engine memory, are `IIntelMemGtHooks` calls at their place).
- [x] J2 Suspend and resume (7, 18 item 15): forcewake reset, GGTT rewrite from the shadow, PAT, fences, aliasing PPGTT, reset,
      engines, workarounds, RC6/RPS; golden contexts not repeated.

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| 1 identification, 4.1 BARs, 4.3 engine bases | `IntelMemPlatform.hpp/.cpp` | IntelMemPlatformTest | complete |
| companion tables | `generate_tables.py`, `IntelMemRegisters.hpp`, `IntelMemForcewakeTables.hpp`, `IntelMemContextLayouts.hpp` | IntelMemPlatformTest (table checks) | generated |
| 6.2 to 6.4 forcewake, Ironlake dummy write, GT FIFO | `IntelMemForcewake.hpp/.cpp`, `IntelMemUncore.hpp/.cpp` | IntelMemForcewakeTest | complete against the register model |
| 6.5 pcode mailbox | `IntelMemPcode.hpp/.cpp` | IntelMemPcodeTest | complete against the register model |
| register model of a GT (forcewake wells, thread status, ECOBUS, GT FIFO, pcode) | `tests/FakeIntelMemGt.hpp` | (used by all tests) | assumptions listed in its header |
| GTT window storage, a GT with every well of its platform | `tests/FakeIntelMemRig.hpp` | (used by the tests below) | assumptions listed in its header |
| status codes | `IntelMemStatus.hpp` | | |
| 8, 9.1 stolen memory, GTT size, WOPCM | `IntelMemStolen.hpp/.cpp` | IntelMemStolenTest | complete against the register model |
| 9.2 GGTT entries, enable, location, `MI_UPDATE_GTT` | `IntelMemGgttEntry.hpp/.cpp` | IntelMemGgttTest | complete |
| 9.2 GGTT manager | `IntelMemGgtt.hpp/.cpp` | IntelMemGgttTest (with a threaded case) | complete against the model |
| 9.3 aliasing PPGTT (gen 6/7), full PPGTT (gen 8+) | `IntelMemPpgtt.hpp/.cpp` (on `driver::PageTableBuilder`) | IntelMemPpgttTest | complete against the model; every allocation failure walked |
| 9.4 fences, bit-6 swizzle | `IntelMemFence.hpp/.cpp` | IntelMemFencePatTest (with a threaded case) | complete |
| 9.5 PAT | `IntelMemPat.hpp/.cpp` | IntelMemFencePatTest | complete |
| 6.6 chipset flush, 9.6 TLB invalidation | `IntelMemTlb.hpp/.cpp` | IntelMemGgttTest, IntelMemFencePatTest | complete |
| 6.7 multicast steering | `IntelMemMcr.hpp/.cpp` | IntelMemFencePatTest (with a threaded case) | complete for the documented platforms |
| Commands and CommandParser companions | `generate_tables.py`, `IntelMemCommandTables.hpp` (459 constants), `IntelMemCommandParserTables.hpp` (8 command tables, 89 rows; 4 register whitelists) | IntelMemCommandsTest | generated; the parser that uses the tables is I4 |
| 10.1, 10.2, 10.3.5 MI command encoders, command writer | `IntelMemCommands.hpp/.cpp` | IntelMemCommandsTest | complete for every command the submission paths emit |
| 10.1 ring buffer, engine bring-up, tail writes; 10.2 legacy contexts; 10.2.1 semaphores | `IntelMemRing.hpp/.cpp`, `IntelMemWellHold.hpp` | IntelMemCommandsTest, IntelMemEngineTest | complete against the register model |
| 10.3.1 to 10.3.4 execlists, 10.5 timeslicing | `IntelMemExeclist.hpp/.cpp` | IntelMemEngineTest (with a threaded case) | complete against the register model |
| 10.3.5, 10.4 context images, golden image, restore-time batches, request framing, 10.5 preemption granularity | `IntelMemContext.hpp/.cpp` | IntelMemContextTest | complete; see the open gaps for 12.55+ i915 framing |
| 14 interrupts, `RING_IMR` policy, waiters | `IntelMemInterrupts.hpp/.cpp` | IntelMemInterruptsTest (with a threaded case) | complete against the register model |
| 15.5 command-streamer clock | `IntelMemClock.hpp/.cpp` | IntelMemPowerTest | complete |
| 15.1 RC6, residency | `IntelMemRc6.hpp/.cpp` | IntelMemPowerTest | complete against the register model |
| 15.2 RPS, ring frequencies, VLV/CHV Punit | `IntelMemRps.hpp/.cpp` | IntelMemPowerTest (with a threaded case) | complete against the register model; VLV/CHV through a fake sideband |
| 15.3 reset, 15.4 hang detection | `IntelMemReset.hpp/.cpp` | IntelMemResetTest (with a threaded case) | complete against the register model |
| 16 quirks (GTT workarounds, L3 bank fuse, policy predicates) | `IntelMemQuirks.hpp/.cpp` | IntelMemResetTest | complete; the other quirks are in the files its header lists |
| 17.1 command parser | `IntelMemCommandParser.hpp/.cpp` (on the generated `IntelMemCommandParserTables.hpp`) | IntelMemCommandParserTest (every truncated prefix, every bit flip, threads; also run under TSan) | complete |
| 7 bring-up, 7 and 18 item 15 suspend and resume | `IntelMemGt.hpp/.cpp` | IntelMemGtTest (Ivy Bridge, Skylake, 965, Meteor Lake identity; every step failing, every allocation index, threads; also run under TSan) | complete against the register models; steps 9 to 12 through the family unit's hooks |
| 17 uAPI structures, ioctl numbers, constants | `generate_tables.py`, `IntelMemUapiI915.hpp`, `IntelMemUapiXe.hpp` (generated), `IntelMemUapi.hpp` (errno values, user memory, extension walker) | IntelMemI915InfoTest, IntelMemXeQueryTest, IntelMemXeTest | generated |
| 17.1 `GETPARAM`, `QUERY`, `REG_READ` | `IntelMemI915Info.hpp/.cpp` | IntelMemI915InfoTest (fault at every access, bit flips of the item array, threads) | complete; the values come from the family unit |
| 17.1 VMs and contexts (IoctlSemantics 1.12) | `IntelMemI915Context.hpp/.cpp` | IntelMemI915ContextTest (every parameter and error, fault at every access, bit flips of an engine extension, threads) | complete; applied at execution by I4 |
| user memory model | `tests/FakeIntelMemUser.hpp` | (used by the two tests above) | sparse mappings, read-only pages, fault after n accesses |
| 17 fences (dma_fence model) | `IntelMemDmaFence.hpp/.cpp` (on `driver::FenceTimeline`) | IntelMemI915GemTest (kinds, arrays, the kernel waiter with real threads) | complete for I2; sync objects (I6) and xe (I5) build on it |
| 17.1 GEM objects (IoctlSemantics 1.3 to 1.11) | `IntelMemI915Gem.hpp/.cpp` | IntelMemI915GemTest (every ioctl's rules in order, faults in user memory, bit flips of the create extensions, the GEM_WAIT clock arithmetic, mmap allowance, purging, threads; also run under TSan) | complete; storage, cache flushes and user mappings through the backend (R1) |
| GEM backend and waiter models | `tests/FakeIntelMemGem.hpp` | (used by IntelMemI915GemTest) | storage per object, call log, failure injection; a clock that moves only when waited on |
| MesaSubmission 3.2, 3.4 structures and request codes | `generate_tables.py`, `IntelMemUapiSync.hpp` (generated: 12 structures, 15 ioctls, every size and offset checked, request codes checked against `_IOWR`) | IntelMemSyncObjTest | generated |
| MesaSubmission 3.1 timeline chains, merging | `IntelMemDmaFence.hpp/.cpp` (`Kind::Chain`, `chain_find`, `chain_walk`, `merge`, `IntelMemFenceReaper`) | IntelMemSyncObjTest (contexts, out-of-order points, collected points, a 200000-node chain and a fork released without recursion) | complete |
| MesaSubmission 3.2 to 3.4 sync objects, sync files, dma-buf sync files | `IntelMemSyncObj.hpp/.cpp` | IntelMemSyncObjTest (every ioctl's rules and errors, waits any/all/poll/absolute/interrupted, wait-for-submit and -available, eventfds, merge, export/import, faults at every access, real-time threads; also run under TSan) | complete; descriptors through `IIntelMemSyncFiles` (R1) |
| descriptor table and eventfd model | `tests/FakeIntelMemSync.hpp` | (used by IntelMemSyncObjTest) | lowest free number from 3, reserve/install, eventfd counters, armed watches polled by the test |
| 17.1 execbuffer (IoctlSemantics 1.15) | `IntelMemI915Execbuffer.hpp/.cpp` (`prepare`, `place`, `relocate`, `parse`, `submit`, `finish`, `execute`), `IntelMemI915File::select_engines`/`snapshot`, GEM `prepare_for_gpu`/`move_to_active`/`read_kernel`/`write_kernel`/`make_internal` | IntelMemI915ExecbufferTest (every check and its order, secure per generation, fence array and timeline extension, sync files in and out, engines legacy/map/virtual/parallel, every object rule, placement and its second pass, relocations on gen 6, 7 and 9, the gen 7 and gen 9 shadows, submission with every fence kind, implicit synchronisation, throttling, closed contexts, failures at each scheduler call and at every allocation, a fault at every user access, bit flips of the arguments and objects through the whole ioctl) | complete; the scheduler is the family unit's (`IIntelMemI915Submission`) |
| 17.1 step 6 address spaces, 9.2 layout rules, 9.4 fenced placement | `IntelMemI915Bind.hpp/.cpp` | IntelMemI915BindTest (first fit, every misplacement rule, soft-pin over idle/busy/pinned neighbours, eviction order, waiting for and interrupting a misplaced busy binding, GGTT aliasing tables, guard pages, aperture, gen 3 fences, backend and allocation failures, objects freed while bound, the shrinker, VMs destroyed, threads; also run under TSan) | complete; page tables and fence registers through `IIntelMemI915BindBackend` (family unit) |
| page-table and scheduler models | `tests/FakeIntelMemBind.hpp`, `tests/FakeIntelMemSubmit.hpp` | (used by the two tests above) | entries per page and table, fence pins; requests with their awaits, dwords, skip state, ring space |
| 17.2 xe `DEVICE_QUERY` (UapiXe, IoctlSemantics 2.1) | `IntelMemXeQuery.hpp/.cpp` | IntelMemXeQueryTest (every query, the size call, pads, perfmon-only used sizes, engine cycles against a GT model with forcewake and failed wells, faults at every access, bit flips, threads; also under TSan) | complete; the facts come from the family unit (`XeDeviceFacts`) |
| 17.2 xe GEM, VMs, exec queues, user fences (2.2 to 2.4) | `IntelMemXe.hpp/.cpp` | IntelMemXeTest | complete; storage, address spaces and GuC queues through `IIntelMemXeBackend` |
| 17.2 xe `VM_BIND`, `EXEC`, `MADVISE` (2.5, 2.6), `VM_QUERY_MEM_RANGE_ATTRS`, `VM_GET_PROPERTY` and the fault log | `IntelMemXeSubmit.cpp`, `IntelMemXe.hpp/.cpp` (`IntelMemXeFaultLog`) | IntelMemXeTest (every argument and object rule, mapping lists after each kind of operation, undo, syncs, parallel and long-running submission, madvise splitting and purging, the two queries' sizes, contents and rules with bit flips and a reporter thread, faults at every access, bit flips, threads; also under TSan) | complete; jobs through `IIntelMemXeBackend` |
| xe backend and waiter models | `tests/FakeIntelMemXe.hpp` | (used by IntelMemXeTest) | call log of objects, VMs, queues, bind and exec jobs, queue status, failure injection; a clock that moves only when waited on |

## Never run on hardware

Nothing in this unit has run on an Intel GPU. QEMU has no Intel GPU model; the register models in the tests are written from the
document. The unit is a library: no kernel image calls it until a wave 2 family unit that includes it is listed in `Units.list`.

## Open gaps

| Gap | Cause |
|---|---|
| Media GT register addressing | Section 4.3 says a media-GT register is reached at `0x380000 + base + offset`, while the Forcewake companion's media-GT table lists the media engines at `0x1c0000` and the GT registers at `0x380000` and up. The unit follows the companion (the reference driver adds `0x380000` only to offsets below `0x40000`, `IS_GSI_REG`): `IntelMemUncore` adds the GT offset to offsets below `0x40000` and leaves engine offsets as they are. To be confirmed on a Meteor Lake. |
| DMA address width on gen 8 and later | The document gives a range ("39 to 46 bits"). The platform table uses 39 bits for integrated gen 8 to 12.10, 46 for discrete parts and 12.70 and later; to be confirmed per platform. |
| Ivy Bridge probe release | The document's probe wakes through `FORCEWAKE_MT` and reads `ECOBUS`; it does not say whether the probe's wake is released. The unit releases it (masked clear) before going on, so the reset-time state holds. |
| Forcewake release does not wait | The document allows either (i915 waits in step 1 of the next wake, xe waits on release). The unit follows i915. |
| GT FIFO timeout | The document gives the 10 ms wait but not what to do after it. The unit performs the write anyway (as the reference does) and reports the write as not confirmed (`IntelMemUncore::write32` returns false, counted in `fifo_timeouts()`). |
| PCI device IDs | In the per-generation documents; the family units pass the platform in. |
| Platforms with power wells but no range table | The Forcewake companion has tables up to Meteor Lake / Arrow Lake. XeHP SDV, Ponte Vecchio, Lunar Lake, Battlemage, Panther Lake and later have none: `IntelMemUncore` wakes every well the GT has for any looked-up register (correct, only slower). Needs a table in the companion. |
| Forcewake wells of Xe2 and later | Section 6.2 lists the request/acknowledge pairs up to Meteor Lake; the unit uses the Meteor Lake pairs for every later platform. |
| i865 TSEG size | 9.1 gives the i865 top of memory (`TOUD`) and says TSEG is subtracted but not how its size is read on i865. The unit uses the 845G `ESMRAMC` decode (config `0x9e`); to be checked on an i865. |
| Reserved area outside stolen memory | The document does not say what to do when `STOLEN_RESERVED` points outside stolen memory. The unit then treats stolen memory as unusable (`stolen_usable = false`), as the reference does. |
| Discrete reserved base | DG1/DG2: the unit reads the reserved base in the same (local-memory offset) space as `DSMBASE`. |
| Haswell, Sandy Bridge, Ivy Bridge display pages without eDRAM | The document gives write-through only for eDRAM parts; without eDRAM a display page is encoded uncached. |
| Xe2+ GGTT write-through | The GGTT entry has two PAT bits; the Xe2 write-through index 15 does not fit, so the unit uses index 3 (uncached) for display pages in the GGTT. |
| 1 GiB PPGTT leaves | Used from gen 12 only (the document lists them for Xe; i915 gen 8 to 11 never maps them). |
| Directory-entry PAT index | 0 everywhere, 3 on Ponte Vecchio (the xe driver's choice; the document gives "index 0" for i915). |
| Null PPGTT entries | Written present + writable + bit 9, the xe form; i915 has no null pages. |
| `PAT_ATS` / `PAT_PTA` | Programmed on the primary GT only (`PAT_PTA` only on discrete parts); the document does not say whether the media GT has them. |
| Xe_HP SDV (12.50) | No PAT table, no steering table, no PPGTT TLB-invalidation registers in the document: `IntelMemPat::program` returns Unsupported, steering uses no table, `invalidate_ppgtt` returns Unsupported. |
| Gen 11 second and third video engines' TLB registers | 9.6 lists `0x4264`/`0x4268` for VCS0/1 only; VCS2/3 return BadArgument. |
| Xe2 and later PPGTT TLB invalidation | Done by the GuC on those parts (9.6); `invalidate_ppgtt` returns Unsupported. |
| Compact 64 KiB page tables (12.55+) | The unit uses PS64 entries (the document's other option) and never builds compact tables. |
| `GAMW` 64 KiB enable before 12.55 | Written by `IntelMemQuirks::apply_gtt_workarounds` on gen 8 to 10 when 64 KiB pages are used; gen 11 to 12.50 set IPS in the entries only (the document names the `GAMW` bits for gen 8 to 10). |
| CPU cache write-back for the gen 2 chipset flush | The unit cleans the written range (`dma_clean`) and asks the bridge to flush; a whole-cache write-back (`wbinvd`) has no shared helper. |
| 12.70+ MCR read and the selector | The document's sequence leaves the selector at the read's target after a read; the unit writes only what the document says (the next access sets it again). |
| Steering ranges that overlap | DG2's companion lists MSLICE `0xe900-0xffff` and the implicit GAM range `0xf000-0xffff`; the generated table keeps the companion's order and the first match wins. |
| Default steering on Xe_HP SDV and Ponte Vecchio | The document gives none; the unit leaves the selector as the firmware left it. |
| i915 and xe MCR differences | Where they differ (GT forcewake around 12.70 accesses, Wa_22018931422) the unit follows the document's text: GT forcewake is held with the semaphore. |
| Failed wake in the middle of a multi-well request | The document does not say. The unit wakes wells in bit order; when one fails, the references this call took are dropped again (those wells then sleep after the 1 ms hold) and the error is returned. |
| A wake whose step 1 times out before gen 9 | The document does not say it is fatal; the unit continues with the request (i915 only logs it). |
| Ring stop: idle wait | 10.1 step 1 waits up to 1 ms for `MI_MODE` idle but does not say what a timeout means. The unit goes on (`last_idle_timeout()` says so); the check that HEAD reads 0 after the ring is emptied decides (Timeout otherwise). Step 1 writes TAIL = the old HEAD (bits 20:2) before clearing. |
| Consumed CSB entries | The document sets the CSB to all-ones at reset only. The unit writes all-ones back into each entry it consumed, so a later torn read of that slot is recognised (the i915 approach); the xe setup resets the CSB as i915 does. |
| Gen 12 CSB completion | The gen 12 entries carry no "complete" bit. The unit reports a switch-away with detail 0 as completed and any other detail as a (counted) wait event; requests are retired by sequence number in any case. |
| `MI_SEMAPHORE_MBOX` general registers | The select value 3 (general register) is accepted on Sandy Bridge and Haswell only, where the document lists it. |
| Flush recipes | The flush and invalidate commands before and after a batch differ per generation and are in the per-generation documents: the ring and request emitters take them from the caller, with the document's generic `PIPE_CONTROL`/`MI_FLUSH_DW` when none is given. |
| Register offsets in commands | Batch commands use engine-relative offsets (bit 19) from gen 11 where the document says so; the register-state LRIs carry absolute offsets (engine base + offset) as the ContextLayout companion lists them, with bit 19 set from gen 11 as the hardware writes them. |
| 12.50 (Xe_HP SDV) image tables | The ContextLayout companion has an Xe_HP render table but no 12.50 table for the other engines; the unit uses the gen 12 table for them. To be confirmed on an Xe_HP SDV (no such part available). |
| `RCU_MODE` on xe | Written (compute engine enable, masked) for every 12.55+ engine started in the xe flavour; the register is per GT, the write is idempotent. |
| i915 request framing on 12.55 and later | The document says i915 replaces step 3 by a variant that loads `RING_PREDICATE_RESULT` and chains through "a tiny predicate-disable batch", without giving that batch's commands or the workaround page layout. `emit_i915_request` returns Unsupported there; the xe framing (`emit_xe_job`) covers those parts. Needs the batch spelled out in the document. |
| Xe2 image slots not set at creation | The access-counter threshold (`0x2b`), system PASID (`0x2d`), queue timestamp (`0xd1`/`0xd3`) and the memory-based interrupt block (`0x50` to `0x5b`) are not written: the document names the slots but not the values a context should start with, and memory-based interrupts are F-items. ASID (`0x2f`) and CS_CHICKEN1 (`0x12f`) are. |
| Preemption granularity generations | The document names `CS_CHICKEN1` bits 2:1 but not from which generation; the unit emits it from gen 9 (render and compute) and writes the image slot on Xe2 in the xe flavour. |
| Timeslice length | 10.5 asks for a software timer but gives no length; `IntelMemTimeslicer` takes it from the caller (the scheduler). |
| `RING_IMR` in ring-buffer mode | 14 gives the execlist policy; in ring mode the unit unmasks only the user interrupt (bit 0) while someone waits and masks everything otherwise. `RING_IMR` and `HWSTAM` are written from gen 6 (the gen 2 to 5 engines have the device-wide registers only). |
| Gen 2 to 4 user-interrupt bits | Left unmasked in the shared `IMR` and enabled through `IER` per waiter (the document does not say which of the two to toggle). |
| Gen 8 to 10 bank 2 and master bits | Bank 2 (PM) is read when PM events are enabled; the master's GT bits are taken as 6:0. Engine enables follow the gen 11 rule (enable = the events, mask = not wanted). |
| Gen 11+ PM and GSC enable fields | PM enable in bits 31:16 of its register, the GSC in bits 31:16 of its pair, the HECI2 mask written from 12.00; the media GT's PM (instance 17) reported apart (`media_pm_events`). |
| Ice Lake context timestamp | 15.5 gives the fixed 13.75 MHz for Ice Lake; the unit applies it to every gen 11 platform (Elkhart Lake, Jasper Lake), which share the engine. |
| Broxton RC6 location | The reserved-range check of the RC6 context base is made whether or not `RC6_LOCATION` bit 0 is set. |
| Sandy Bridge RC6 voltage check | When the pcode VID read fails or is too low, RC6 is left off (the document says only that the BIOS value must be checked). |
| xe RC6 | The xe column (no RC6 when the GuC controls power) is reported as `XeOwn` and programs RC6 the gen 11 way otherwise. |
| RPS band boundaries | 15.2 gives the thresholds of the low, mid and high bands but not where one ends; the unit uses "at or below RPe" (low) and "at or above the soft maximum" (high). |
| RPS overclock and RPe sources | Pcode `0x1a` (RPe) is asked on Haswell, Broadwell and the scaled gen 9 parts, pcode `0xc` (overclock) before 12.70 except Broxton / Geminilake; failures are counted (`pcode_failures()`) and the capability values kept. Meteor Lake RP1 is used as RPe. |
| Gen 11 RPS step 1 | Written in the gen 9 form (the document gives no gen 11 variant). |
| VLV/CHV interrupt limits | `GEN6_RP_INTERRUPT_LIMITS` is not written on Valleyview/Cherryview (they use the Punit window); RPS disable writes `RP_CONTROL` 0, a sequence the document does not spell out. |
| Gen 12 RPS enable | Only the idle request: the frequency is decided by the timer emulation (`timer_sample`), whose period doubles while idle up to 32 ms (the cap is the unit's). |
| Ring frequency table platforms | Written on the shared-LLC platforms (Sandy Bridge, Ivy Bridge, Haswell, Broadwell, Skylake, Kaby Lake, Coffee Lake, Comet Lake, Ice Lake, Tiger Lake, Rocket Lake, Alder Lake, Raptor Lake). |
| Valleyview C0 residency | The formula of 15.2 is taken literally (residency in CZ clock units over elapsed time); the Punit change-in-progress bit is not polled after a request. |
| Cherryview CCK clock | A divider in effect that differs from the one requested reports Busy. |
| Reset: i915 / xe GDRST wait | i915 form (2 ms, twice before 12.70) unless `ResetConfig::xe_flavour` (5 ms once). |
| Reset: catastrophic error | An engine showing the catastrophic-error bit is cleared by writing it and gets no readiness request; if the bit stays set it counts as not ready. |
| Reset: stop timeouts | A streamer that does not report idle after `STOP_RING` (1 ms busy + 10 ms slow wait, the slow length is the unit's) is counted and the reset goes on. Wa_22011802037's message wait is 500 us (the document gives none) and a timeout is counted. |
| Reset: compute engines | Gen 11 and later compute engines share the render domain (bit 1); `MSG_IDLE` has no compute entry, so the message wait skips them. |
| Reset: SFC locks on the full reset | Taken for engine resets only; a full reset (bit 0) resets the SFCs with everything else. At most 16 locks per reset. |
| Reset: gen 2 | No documented reset registers: `reset_full` returns Unsupported. |
| Reset: Meteor Lake GSC | The handshake sleeps 200 ms (blocking the caller, as the document asks); `reset_full(true)` resets every domain but the GSC's when the caller knows the GSC is idle. |
| Hang detection thresholds | 15.4 gives the signals (ACTHD, INSTDONE, completions) but not the periods; `IntelMemHangCheck` takes the deadline and the heartbeat interval from the caller. Gen 2 / 3 read `ACTHD` at `base + 0xc8` (Registers companion), later parts at `base + 0x74` (+ `0x5c` from gen 8). |
| L3 LRA platforms | Written on Broadwell and the gen 9 to 11 big cores (`0x67f1427f`) and Cherryview / Broxton / Geminilake (`0x5ff101ff`); the document lists no value for gen 12. |
| Meteor Lake A-stepping fuse | Wa_14016747170 applies to 12.70/12.71 A steppings, which the caller identifies (`a_stepping`). |
| Parser: `MI_BATCH_BUFFER_END` | Recognised only as the exact dword `0x05000000` (it is in none of the companion's tables); a header with other bits in the MI_BATCH_BUFFER_END opcode goes through the default length mask. |
| Parser: gen 7 stops at the first disallowed command | The trampoline fallback is decided at the first command that is not allowed; what follows is not parsed (it runs unprivileged, where the hardware drops what it would drop anyway). A batch that is malformed only after that point is therefore not EINVAL. |
| Parser: gen 9 jumps | Measured from the address the caller gives as the batch's own address (`batch_address`); the jump ends the parse (the target was already checked), so no `MI_BATCH_BUFFER_END` is needed after it. A gen 9 `MI_BATCH_BUFFER_START` that fails its field check (not the 3-dword PPGTT form) is EINVAL, as 17.1 says, not the EACCES of the companion's generic rule. With the shadow's address given (`parse_batch(..., shadow_address)`) an allowed jump is rewritten in the shadow to the same offset from that address, so that execution stays in the checked copy. |
| Parser: Ivy Bridge `MI_LOAD_REGISTER_REG` | Not in any Ivy Bridge table, so the companion's rule accepts it with the default length mask, unchecked (only Haswell lists it). The unit follows the companion. |
| Parser: gen 7 trampoline above 4 GiB | A user batch the gen 7 `MI_BATCH_BUFFER_START` cannot reach is refused (EINVAL); 17.1 does not say, and the aliasing PPGTT is 2 GiB anyway. |
| GT: aliasing PPGTT and GGTT on failure | Neither has an "off" in the document: a failed bring-up leaves their contents (harmless without engines) and the next `initialize()` writes them again. Everything that is enabled (interrupts, RC6, RPS, engines, firmware, forcewake) is undone. |
| GT: optional parts | RC6 that reports Unsupported or NotReady (Broxton / Geminilake without the firmware's set-up), RPS that reports Unsupported, the PAT of Xe_HP SDV (no table) and the gen 2 reset (none documented) are left off and the GT runs; `rc6_enabled()`, `rps_enabled()`, `reset_done()` say so. |
| GT: identity before 12.70 | Step 2 reads nothing before 12.70: the family unit matched the PCI ID and passes the device in. From 12.70 GMD_ID (graphics and media) must name the device's versions, else Invalid (Dead for all-ones). |
| Topology query layout | IoctlSemantics gives the fields but not the byte layout; taken from the reference: one byte of slice mask, subslice stride `ceil(max_subslices / 8)` with bit `s * stride * 8 + ss`, EU stride `ceil(max_eus / 8)` with the masks little-endian at `(s * max_subslices + ss) * eu_stride`. |
| Query item length | A negative `length` compares as unsigned (so it counts as large enough); the length is written back only when it changed; the GuC submission version item returns 0, not its size (the reference's behaviour). |
| Perf-config query | OA is not covered by the document: subtypes 1 to 3 return ENODEV (no OA), others EINVAL. |
| `MMAP_GTT_COHERENT` | The per-platform list is from the reference: false on i830, 845G, 85x, 865, 915G, Valleyview, Cherryview, Broxton and Geminilake, true for the rest of gen 3 to before gen 11. |
| OA timestamp frequency | Wa_18013179988 (DG2, ATS-M and 12.70 to 12.74: the CS frequency shifted by `3 - RPM_CONFIG0[2:1]`) is from the reference; the family unit passes the register value in. |
| Scheduler capabilities | Execlists without the GuC: ENABLED, PRIORITY, SEMAPHORES and BUSY_STATS, PREEMPTION above gen 8; ring mode 0 (the reference's values). With the GuC the family unit sets them. |
| `REG_READ` wake failure | The document does not say: EIO when the forcewake request fails. |
| Facts the family unit fills | `I915DeviceFacts` (topology, engines and their logical instances, regions, HuC/PXP status, GuC version, hwconfig blob, CS and OA frequencies) is filled by the wave 2 family units from their own firmware and fuse reads; this unit gives defaults per platform (`make_i915_facts`). |
| Context ioctls: check order | IoctlSemantics 1.12 gives the rules; their order (which error wins when several apply) is taken from the reference: e.g. load balance ENODEV without execlists, then index EINVAL, slot taken EEXIST, then flags; parallel submit without the GuC refuses `num_siblings != 1` before any other check; bonds ENODEV on gen 12+ except Tiger Lake, Rocket Lake and Alder Lake. |
| Bonds on Alder Lake P | The reference allows bonds on Alder Lake S only; `IntelMemDevice` does not tell S from P, so they are accepted on every Alder Lake. Bonds are checked and ignored (as in the reference). |
| Engine-map virtual engines | The distinct-siblings and one-class checks of a balanced slot are made when the proto-context becomes real (the reference makes them when it builds the virtual engine), so `SETPARAM(ENGINES)` succeeds and the first lookup (`GETPARAM`, `GET_RESET_STATS`, execbuffer) returns EINVAL. |
| Protected content | Needs a PXP session run by the GSC firmware, which the document does not cover: `PROTECTED_CONTENT` = 1 returns ENODEV (what the reference returns without PXP). |
| `CONTEXT_IMAGE` | The hang-replay debugging parameter, compiled out of the reference by default: EINVAL, as there. |
| Context and VM ids | Lowest free id from 1, proto and real contexts sharing one space; the reference uses the same xarray allocation. A wedged device and a banned client return EIO from `CONTEXT_CREATE`; the ban score itself is the reset path's (I4). |
| GEM: facts the document leaves open | Taken from the reference and recorded here: `GEM_CREATE_EXT` checks its flags, then the extension chain, then `NEEDS_CPU_ACCESS`, then the size (the companion lists the size first); the memory-regions extension tests pad, count and the seven-entry limit together (the reference's region-id count: system, four local, two stolen), then each region (EFAULT, unknown or private EINVAL, duplicate EINVAL), and only then "given twice"; E2BIG is the storage's own limit (a shmem file's `MAX_LFS_FILESIZE`, a TTM buffer's `INT_MAX` pages), not the region size. Taking the pages of an object that is not WILLNEED fails with EFAULT (so a purged object cannot be read, written or moved to a domain). Every object of a discrete part brings its own (FIXED-only) mmap offset, system memory included, because the reference manages all of them with TTM. Userptr objects are never mappable; imported ones only through the GTT. `MADVISE(DONTNEED)` of an object without pages truncates it and so reports `retained` 0 (proxies are not truncated). `GEM_WAIT`: an idle poll returns 0, a busy one ETIME; after a timed-out positive wait, less than one scheduler tick left counts as none (ETIME), more gives EAGAIN. Default cache levels: shmem LLC where the part has LLC, else uncached; userptr LLC (snooped); a discrete object LLC when its first placement is system memory. `SET_CACHING` waits for every user before changing the level and marks the cache dirty. |
| GEM: the swizzle quirk | 9.4 says pages must stay pinned for "unknown" and the bit-17 modes; IoctlSemantics 1.10 turns a tiling request with an unknown swizzle into linear. The unit pins a tiled WILLNEED object's pages while any mode is unknown, 9/17 or 9/10/17 (the reference instead replaces "unknown" by "none" at detection; the document's rule is followed), and reports `phys_swizzle_mode` unknown on such parts. |
| GEM: what is not modelled | The RPS wait-boost the reference gives waiting clients (not in the document); the frontbuffer tracking calls of the display (the display units' business; `set_framebuffer` only blocks tiling changes). |
| Sync objects: facts the document leaves open | Taken from the reference and recorded here: `first_signaled` stays `~0` in a wait-for-all that found nothing done at its first look (it is the first entry done at that look otherwise); `HANDLE_TO_FD` and `FD_TO_HANDLE` accept the timeline flag alone (an opaque fd, point 0); the sync-file and eventfd `fd` fields are signed in the C headers (the companion gives no sign, so the generated structure has `uint32_t`; the handlers read them as `int32_t`); a timeline wait's `timeout_nsec` is signed as `WAIT`'s is. |
| Waiting for any of several fences | The fences have no completion callbacks (request fences are `driver::FenceTimeline` points), so a wait for any of several sleeps a scheduler tick at a time on the first pending one and looks at all of them in between: an entry other than the first is seen up to one tick late. A wait for one, or for all, sleeps on each fence for the whole time left. |
| Deadline hint | `WAIT_DEADLINE` is accepted and has no effect: these fences take no deadline (Linux ignores it for fences without the hook too). |
| Eventfd signalling | Without wait-for-available the eventfd must be incremented when the fence signals; the unit hands the fence to the DRM layer's `IIntelMemEventfdWatch::arm`, whose kernel side waits for it (R1). |
| `SYNC_IOC_FILE_INFO` | Not in the document (3.4 lists only `SYNC_IOC_MERGE`); not implemented. Needs the companion to give `sync_file_info` and `sync_fence_info`. |
| Execbuffer: facts the document leaves open | Taken from the reference and recorded here: `buffer_count` above `INT_MAX` is `EINVAL`; flag bits above 21 (including the upper word) are `EINVAL`; the exec-object array is read before the secure bit is looked at (`EFAULT` before `EPERM`); `NEEDS_GTT` is an invalid object flag for a context with a full PPGTT; a relocation's `delta` is signed; a relocation whose `presumed_offset` is already right is skipped before its offset is checked; a relocation with a write domain marks its target written; the user's `presumed_offset` is updated after each relocation that wrote; with relocations looked up by handle and a handle listed twice the later entry wins; a timeline entry with neither flag is kept, one for a collected point is dropped; the timeline count limit is that of 32-byte fence records; with only one video engine the BSD sub-selector is ignored; the gen 7 SOL reset is checked when the plan is complete (after the object checks) rather than when the ring is written. |
| Execbuffer: deviations | The legacy BSD default gives each file a video engine in turn across files (the reference picks one at random). The video sub-selector names the uAPI instance (the reference's `_VCS(n)` names the hardware engine, which differs only on parts with fused-off video engines). The exec-object and fence arrays grow while they are read, so a count beyond the user's mapping fails `EFAULT` at the first unreadable entry instead of first trying to allocate for all of it. A context's address space cannot already be destroyed (the context holds it), so that `ENOENT` of step 4 cannot happen. |
| Execbuffer placement: facts the document leaves open | Taken from the reference and recorded here: a soft-pinned address that is not aligned to the object's `alignment`, runs past the address space's end, or (without the 48-bit flag) past 4 GiB is `EINVAL`; a soft-pinned range below the part of the GGTT given to user objects is `ENOSPC`; a binding that must move is rebound with only the tables the call asks for (the GGTT entries of an earlier `NEEDS_GTT` go with the old binding); a binding the GPU still uses that must move is waited for (the reference's unbind waits) and an interrupted wait is `ERESTARTSYS`; no free fence register is `EDEADLK`; the second placement pass orders soft-pinned objects, then those needing a fence, then relocated batches, then the rest. The document's rule that a soft-pin over an object in use fails with `ENOSPC` is kept: the reference's last pass would instead wait for the whole VM to idle. |
| Execbuffer submission: choices | Every request of a parallel context waits for the call's input fences (the reference composes them into the first request's fence array). The shadow is a new kernel object per call (the reference keeps a pool). The ring throttle asks the scheduler for the ring's space and its oldest request, waits for that one, and gives up waiting when the scheduler returns the same, already signalled request again. The SSEU of an engine-map slot reaches the scheduler in `I915ExecEngines` (copied by `select_engines`, tested in I3); its effect on the render context image is the scheduler's. |
| xe: facts the document leaves open | Taken from the reference and recorded here: the PCI barrier page's fake offset (`0x50 << 12`); the coherency of the Xe_LP, DG2, Meteor Lake and Ponte Vecchio PAT entries used by the bind rules; the revision in `QUERY_CONFIG` is shifted to bit 16 whole (the document gives bits 19:16); the maximum queue priority reported is 2 for a `CAP_SYS_NICE` caller and 1 otherwise; nine instances per engine class at most; a parallel queue's placements must be logically contiguous per slot; a prefetch to region `0xffffffff` (the mapping's preferred one) is accepted; binding a VM-private object into another VM is `EINVAL`; the used sizes of memory regions are shown only to perfmon callers. |
| xe: VM_QUERY_MEM_RANGE_ATTRS and VM_GET_PROPERTY rules | UapiXe gives the structures and 17.2 the purpose only; the rules are from the reference and recorded here: a size call has `num_mem_ranges` 0, no array and entry size 0 and gets the number of mappings overlapping `[start, start + range)` and the entry size; a fill call needs an array and the 64-byte entry size, reports whole mappings (not clipped) in address order, `ENOSPC` with nothing written when they do not fit, `EINVAL` for an unknown VM. The unit also refuses non-zero `extensions`/`reserved` (17.2's rule; the reference does not look) and a range that wraps, and writes entries one at a time (so no `ENOBUFS`). `VM_GET_PROPERTY`: `EINVAL` for `extensions`, `pad`, `reserved`, an unknown property; `ENOENT` for an unknown VM; size 0 gets the log's size in bytes; a fill smaller than the log is allowed, larger or not a multiple of 48 is `EINVAL`; addresses are sign-extended from bit `va_bits - 1`. The fault log keeps the first 50 faults (the reference's limit) and is emptied when the VM is destroyed; the family unit's page-fault handler fills it (`IIntelMemXeBackend::attach_fault_log`, `IntelMemXeFaultLog::add`) and skips faults of kernel-reserved engines. |
| xe: what is not implemented | `OBSERVATION` (the OA and EU-stall streams) is not handled and stays `EINVAL` from the DRM layer's table: the document gives only its structures and enumerations, OA is not covered by it (as for the i915 perf-config query), and the streams need the family unit's perf layer. `MADVISE`'s per-object atomic placement check (atomic access to a system-only object on a discrete part) is not in the document and not done. A positive `devmem_fd` is accepted as is: the DRM layer resolves it (R1). The hang-replay property keeps the user address; the image's size is the GuC's business. |
| GT: suspend with a dead device | The disables are tried anyway (best effort) and the forcewake state cleared; the status returned is the failed wake. |

### Against the existing Intel code (`src/Hardware/GraphicsProcessingUnit/Intel*`, not edited by this unit)

| Existing part | What it lacks that this unit has (or will have) |
|---|---|
| `IntelForcewake` | Gen 9 only, no fallback procedure, no hold, no domains per platform, no Sandy Bridge / Ivy Bridge probe / Haswell / Valleyview / gen 11+ / media GT, no all-ones check, no range tables or shadowed registers. This unit's `IntelMemForcewake` + `IntelMemUncore` cover all of them; the family units should move over. |
| `IntelGtt` | Gen 8+ GGTT entries and a 32-bit PPGTT only; PAT programmers for gen 9 to Xe2. The pre-gen 8 entry formats, stolen memory, the GGTT manager rules, aliasing PPGTT, 5-level and 64 KiB pages, fences, swizzle and TLB invalidation are items D1 to D14 here (done in pass 2); the family units should move over. |
| `IntelExeclist` | ELSP/ELSQ writes and CSB reads without the torn-read handling, the three entry formats or the lite/force restore rules: `IntelMemExeclistEngine` has them (E6 to E9, done in pass 3); the family units should move over. |
| `IntelLrc` | Register-state images for the video engines only; `IntelMemLogicalContext` builds them from the generated layouts (20 tables, i915 and xe) for every engine and generation, with the golden image and restore batches (E10 to E12, done in pass 3). |

## Integration requests

### R2: Reserve one page of unused PCI bus address space for the gen 3 to 5 chipset flush page
- File: the PCI bus layer (the code that assigns BARs and owns the host bridge windows; no shared allocator for it exists in the tree).
- Change: a call that reserves one page-aligned 4 KiB range of bus address space outside RAM and outside every BAR, returns its bus
  address and an uncached kernel mapping of it, and keeps it reserved until released (for example
  `bool reserve_bus_page(uint64_t* bus_address, driver::IRegisterSpace** mapping)` plus `release_bus_page(uint64_t)`).
- Why: 6.6 says that when `IFPADDR` bit 0 is clear the driver must pick an unused bus page, write it with bit 0 set and flush by writing
  through an uncached mapping of it. `IntelMemChipsetFlush::setup` takes that page from its caller and `attach` takes the mapping.
- Without it: `setup` keeps the firmware's `IFPADDR` when bit 0 is set (the usual case), and a family unit can pass a page it reserved
  itself; with neither, gen 3 to 5 have no chipset flush. IntelMemGgttTest covers `setup`/`attach`/`flush` against the bridge model.

### R3: A Valleyview/Cherryview IOSF sideband adapter for `IIntelMemSideband`
- File: `src/Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/` (the DisplayLegacy unit, which owns the sideband of
  DisplayLegacy.md 6.2), or the Gen7IvyBridgeHaswell / Gen8Broadwell family unit for Valleyview and Cherryview.
- Change: a class implementing `hardware::intel_mem::IIntelMemSideband` (`IntelMemRps.hpp`: `read(Unit, reg, value*)` and
  `write(Unit, reg, value)` for the Punit, NC and CCK ports) over that unit's sideband transport, passed in `RpsConfig`.
- Why: RPS and the residency counters of Valleyview/Cherryview (15.2) read and write the Punit and CCK; this unit has no sideband
  transport of its own and must not copy the other unit's.
- Without it: RPS on Valleyview/Cherryview returns NotReady (no sideband given); every other platform is unaffected.
  IntelMemPowerTest covers the Valleyview/Cherryview paths against a fake sideband.

What a family unit passes in and is therefore not a request outside: the GPU's PCI configuration space for the gen 3 / 4 / G4x reset
(`ResetConfig::device_config`, byte `0xc0`).

### R1: A DRM device layer for the i915 and xe interfaces (items I1 to I6)
- File: a new DRM core outside the unit (for example `src/Process/Drm/`), with the `/dev/dri/card*` and `renderD*` nodes in the Linux
  personality.
- Change: per-open-file state (GEM handle tables, contexts, VMs), the generic DRM ioctls (`VERSION`, `GEM_CLOSE`, `GEM_FLINK`/`OPEN`,
  PRIME import/export, `SYNCOBJ_*`), fake-offset `mmap()` of objects, dma-buf sync-file import/export, and a dispatch of the driver
  ioctls (`0x40` and up) to a per-driver table that this unit's i915/xe handlers fill.
- Why: section 17 is a kernel-to-user interface; the unit can implement the argument checks, object rules and submission behind the
  ioctls, but the file descriptors, user-memory copies and `mmap()` belong to the process and DRM layers, which do not exist in the tree
  (`src/Process/VirtGpuDevice.h` is the only DRM-shaped code).
- Without it: the GT runs and accepts kernel-built work; no user-mode Intel driver (Mesa iris, anv, crocus) can reach it. The command
  parser (`IntelMemCommandParser`) is ready for the execbuffer path; `i915_getparam`, `i915_query`, `i915_reg_read` (`IntelMemI915Info`)
  and `IntelMemI915File` (VMs and contexts, one per open file) are the handlers the DRM layer's dispatch calls, with the user's memory
  behind `IIntelMemUserMemory` and the caller's capabilities in `IntelMemCaller`. GEM objects: one `IntelMemI915Gem` per device and
  one `IntelMemI915GemFile` per open file; the DRM layer implements `IIntelMemI915GemBackend` (shmem-like page storage, local memory,
  pinning user pages, clflush, `map_shmem` for `GEM_MMAP`, access_ok/probe for userptr, the MMU notifier that calls
  `invalidate_userptr`), forwards `GEM_CLOSE`/flink/PRIME to `close`/`add_handle`/`make_imported`, and resolves the fake offsets of its
  `mmap()` with `IntelMemI915GemFile::mmap_lookup`. Sync objects: one `IntelMemSyncObjects` per device and one `IntelMemSyncObjFile`
  per open file for the `SYNCOBJ_*` ioctls; the DRM layer implements `IIntelMemSyncFiles` (reserving and installing close-on-exec
  descriptors for sync files and opaque sync-object files, looking them up, and `eventfd_watch`, whose `arm` must increment the eventfd
  once when the fence signals: a kernel worker waiting on it with `IntelMemKernelFenceWaiter`), dispatches `SYNC_IOC_MERGE` on sync-file
  descriptors to `IntelMemSyncObjects::sync_merge` and the dma-buf sync-file ioctls to `dma_buf_export_sync_file`/`import_sync_file`
  with the buffer's reservation (`IntelMemI915Reservation` for an i915 object), and reports `DRM_CAP_SYNCOBJ` and
  `DRM_CAP_SYNCOBJ_TIMELINE` as 1. The page-fault handler of those mappings is the DRM layer's too: WB/WC/UC/FIXED map
  the object's pages (`IntelMemI915Gem::pin_pages`) with that caching; a GTT fault binds the object into the mappable part of the GGTT
  (`IntelMemGgtt`) with a fence register for a tiled object (`IntelMemFences::pin`, revoking the mapping in `IRevoke`) and maps the
  aperture page. `GEM_EXECBUFFER2` and `_WR` go to one `IntelMemI915Execbuffer` per open file (over that file's context, GEM and
  sync-object tables, and the device's `IntelMemI915Bindings`): the DRM layer calls `execute` (which writes the offsets back whether or
  not the call succeeded) with the file's `O_NONBLOCK`, and only `_WR` copies the argument structure back (the output descriptor in
  `rsvd2`); `ERESTARTSYS` from a wait becomes `EINTR` or a restart as the DRM core does.
- What the Intel family unit (wave 2) connects, not an integration request outside: one `IntelMemI915Bindings` per device, set as the
  GEM device's observer (`IntelMemI915Gem::set_observer`) before any object is made; its `IIntelMemI915BindBackend` writes the
  PPGTT (`IntelMemPpgtt::map`/`unmap`) or GGTT/aliasing-PPGTT entries (`IntelMemGgtt::bind`, `IntelMemAliasingPpgtt::map`) of an
  object's pages and pins fence registers (`IntelMemFences`); `set_ggtt` gets the range of the GGTT reserved for user objects
  (`IntelMemGgtt::reserve`); the scheduler implements `IIntelMemI915Submission` over the ring, execlist or GuC paths (the payload goes
  between its breadcrumbs), holding each request's `I915RequestResources` until it retires.
- xe (I5): the DRM layer dispatches the xe ioctls to `xe_device_query` (with the file's caller and the GT's uncore) and to one
  `IntelMemXeFile` per open file over the device's `IntelMemXeDevice` and that file's `IntelMemSyncObjFile`; it maps fake offsets with
  `IntelMemXeFile::mmap_lookup` (the PCI barrier page, `kXePciBarrierOffset`, maps the device's flush page uncached), imports dma-bufs
  with `IntelMemXeDevice::make_imported`, and implements the user-pointer MMU notifier that calls `IIntelMemXeBackend::invalidate_range`
  through the backend. The family unit implements `IIntelMemXeBackend` (objects, page tables, GuC exec queues and jobs, the page-fault handler that adds
  to each VM's `IntelMemXeFaultLog`) and signals
  `IntelMemXeDevice::user_fence_events()` after each user-fence write.

(The `loongarch64` compile prints the toolchain's "triple-implied ABI conflicts with provided target-abi 'lp64s'"
warning twice per source; it comes from the shared flags in `cmake/loongarch64.cmake` and appears for every unit, not from this code.)

## How to check

```bash
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission --clean
```

compiles the unit with the kernel flags of every architecture whose compiler is installed and runs its host tests under ASan and UBSan.
One test by name: `scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission --test IntelMemForcewakeTest`.

Tests: IntelMemPlatformTest, IntelMemForcewakeTest, IntelMemPcodeTest, IntelMemStolenTest, IntelMemGgttTest, IntelMemPpgttTest,
IntelMemFencePatTest, IntelMemCommandsTest, IntelMemEngineTest, IntelMemContextTest, IntelMemInterruptsTest, IntelMemPowerTest,
IntelMemResetTest, IntelMemCommandParserTest, IntelMemGtTest, IntelMemI915InfoTest, IntelMemI915ContextTest, IntelMemI915GemTest,
IntelMemSyncObjTest, IntelMemI915ExecbufferTest, IntelMemI915BindTest, IntelMemXeQueryTest, IntelMemXeTest. IntelMemCommandParserTest,
IntelMemGtTest, IntelMemI915GemTest, IntelMemSyncObjTest, IntelMemI915BindTest, IntelMemXeQueryTest and IntelMemXeTest were also built with
`-fsanitize=thread` (by hand, into `build/hosttmp/IntelMemTsan/`) and passed; the review pass built every other threaded test the same
way (IntelMemForcewakeTest, IntelMemPcodeTest, IntelMemStolenTest, IntelMemGgttTest, IntelMemPpgttTest, IntelMemFencePatTest,
IntelMemCommandsTest, IntelMemEngineTest, IntelMemContextTest, IntelMemInterruptsTest, IntelMemPowerTest, IntelMemResetTest,
IntelMemI915InfoTest, IntelMemI915ContextTest, IntelMemI915ExecbufferTest, into `build/hosttmp/IntelMemTsan2/`) and all passed with no
report (GCC's `-Wtsan` note on the GEM domain fences is a compiler limitation, not a race). On hardware, look first at `IntelMemGt::failed_step()` /
`failed_status()` (`gt_step_name`, `mem_status_name`).

Last result (review pass after pass 11, which added `VM_QUERY_MEM_RANGE_ATTRS`, `VM_GET_PROPERTY` and the xe fault log; IntelMemXeTest
also passed again under TSan):

```
compile x86_64: ok (34 sources, 0 warnings)
compile aarch64: ok (34 sources, 0 warnings)
compile riscv64: ok (34 sources, 0 warnings)
compile loongarch64: ok (34 sources, 68 warnings)   (the toolchain lp64s warning, see Integration requests)
test IntelMemPlatformTest .. IntelMemI915BindTest (21 tests): passed
test IntelMemXeQueryTest: passed
test IntelMemXeTest: passed
driver-unit-check: IntelMem passed
```
