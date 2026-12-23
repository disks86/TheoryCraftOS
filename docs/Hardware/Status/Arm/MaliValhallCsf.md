# Arm Mali Valhall CSF (Mali-G710 to G2, arch v10 to v15): state of the driver unit

Unit folder `src/Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/`, manifest `Driver.unit` (name `MaliCsf`), namespace
`hardware::mali_csf`, for the AArch64 kernel image (`arch: aarch64`; these GPUs are only SoC platform devices). Written from
[MaliValhallCsf.md](../../Arm/MaliValhallCsf.md) and its companions (Commands, Descriptors). **Nothing of it has run on hardware or in
QEMU** (QEMU has no Mali machine): every part is validated against register models written from the hardware document. The unit is
not complete (state after implementation pass 6 and review pass 7): the checklist below says what is done; I3 and I4 (the `graphics::IGraphicsDevice`
backend) remain. It registers itself (`register` line, I1), and reaches the AArch64 kernel once it is listed (R3).

## Checklist

Bring-up order. `[x]` done and tested, `[ ]` not yet, `[gap]` recorded as an open gap with its cause (see Open gaps). Section
numbers are those of MaliValhallCsf.md.

### A. Identification and tables
- [x] A1 Register offsets, widths and access of every register table of section 5 (GPU_CONTROL, the kbase-only registers, MCU_CONTROL,
  PWR_CONTROL, JOB/MMU IRQ, AS registers, LATEST_FLUSH/doorbells, the v15 DISCOVER block), the bit tables (GPU IRQ, GPU_CMD, PWR_IRQ,
  PWR_STATUS, AS_TRANSCFG, AS_MEMATTR), the exception codes (5.7), and the firmware interface layouts (8.5, 8.6, 10.2: GLB, CSG, CS
  input/output offsets and req/ack bits, ring pointer page) generated from the document by `generate_registers.py` ->
  `MaliCsfRegisters.hpp`.
- [x] A2 CS instruction encodings (Commands companion): every opcode of every version and every instruction field of every version range,
  generated into `MaliCsfCommands.hpp` with constexpr lookups (`cs_opcode`, `cs_field`).
- [x] A3 GPU_ID decode (1, 5.1): 32-bit fields, the v15 GPU_WIDE_ID rule ([31:28] = 0xF then a 64-bit read), kbase `arch_id` and
  `product_id`, GPU_ID 0 = not responding (unit decision: all-ones, a block without power, too).
- [x] A4 Chip naming (1): the panthor table with the core-count and RAY_INTERSECTION rules (Immortalis rows first), kbase codenames, Mesa
  per-model tile-buffer sizes and rates (G310 variants), firmware file name `arm/mali/arch<major>.<minor>/mali_csffw.bin`, the
  supported range 10..14 and the power-operation family (GPU_CONTROL for 10..13, PWR_CONTROL for 14).
- [x] A5 Feature registers (7.1 step 4): CSF_ID, REVIDR, CORE_FEATURES (not on v10.8), L2/TILER/MEM/MMU/THREAD features, THREAD_MAX_*,
  COHERENCY_FEATURES, TEXTURE_FEATURES[0..3], AS_PRESENT, GPU_FEATURES (v11+), PRFCNT_FEATURES (11.x.7+), the PRESENT masks from
  GPU_CONTROL (v10..v13) or PWR_CONTROL (v14), the `shader-present` override, decoded fields (VA/PA bits, L2 line size, slice count,
  counter block size), the doorbell count rule (5.6).
- [x] A6 Coherency choice (7.1 step 7): `dma-coherent` needs ACE-Lite (else refuse), protocol 0 or 31; ACE never.
- [x] A7 Devicetree resources (4, 7.1, `MaliCsfPlatform`): the four compatibles of section 1 (SoC recognised, MT8196's ASN-hash quirk),
  the one MMIO window and its doorbell count, the `job`/`mmu`/`gpu` interrupts by name (unnamed: the binding's order), the `core` clock
  (required; one unnamed clock is it), `stacks`, `coregroup`, supplies `mali` and `sram`, every power domain (several must be named),
  `dma-coherent`, the nvmem `shader-present` cell (required on MT8196; read through a `ShaderPresentReader`, refused when listed but
  unreadable). `MaliCsfResources`: domains, `mali`, `sram` on attach (kept while the device exists), clocks `core`, `stacks`, `coregroup`
  on and off in reverse (15.2), detach in reverse; a failure at every step undone (tested for Failed, Timeout and NotFound at each);
  `Unsupported` and a missing resource control taken as "left as the firmware set it" (`assumed()`), never switched off.

### B. GPU control (v10..v13 and common)
- [x] B1 64-bit registers as LO-then-HI pairs; live counters (CYCLE_COUNT, TIMESTAMP) read HI, LO, HI until stable (6).
- [x] B2 Soft reset (7.2): clear RESET_COMPLETED, GPU_CMD 0x101, wait 100 ms with the RAWSTAT re-check, clear.
- [x] B3 L2 power on (7.3): COHERENCY_ENABLE, the ASN hash (refused below arch 11, as panthor logs and skips), PWRTRANS wait (20 ms),
  L2_PWRON = L2_PRESENT, kbase's ready condition (PWRTRANS 0 and READY == PRESENT).
- [x] B4 L2 power off (7.6): PWRTRANS wait, L2_PWROFF = L2_PRESENT, wait for PWRTRANS and READY 0.
- [x] B5 Host cache flush (15.5): one at a time, clear bit 17, GPU_CMD 4 | modes << 8, 100 ms wait with the RAWSTAT re-check;
  FLUSH_PA_RANGE on v12+ (ARG0/ARG1, bit 20). Completions handed over by the interrupt thread (`note_interrupt_bits`) are not lost; a
  RAWSTAT that reads all-ones is "not responding", not a completion.
- [x] B6 GPU fault decode (GPU_FAULTSTATUS/ADDRESS, 5.1) and the exception-code names (5.7).
- [x] B7 Erratum TITANHW_2922 (16): MCU_CONTROL = 0 only after the L2 is off on tTUx r0p1+, tTIx r0p0, tKRx r0p0
  (`erratum_titanhw_2922`, `MaliCsfMcu::halt_and_power_off`; both orders checked as register write orders). The power operations of
  both families go through `MaliCsfPowerOps` (v14 without its PWR block: Unsupported). Unit decision: "tTUx r0p1 and later" is every
  revision from r0p1 on.

### C. v14 PWR_CONTROL
- [x] C1 Soft reset (7.4): ALLOW_SOFT_RESET required, clear RESET_COMPLETED, PWR_COMMAND 0x31, 500 ms wait with the re-check.
- [x] C2 Domain transition (7.5): PWRTRANS wait (2 s), early stop, PWR_CMDARG (skipped for mask 0), PWR_COMMAND with the RTU subdomain for
  SHADER when RAY_TRAVERSAL, READY poll.
- [x] C3 L2 power on with SHADER then TILER delegation, SHADER retracted again when TILER fails (7.5).
- [x] C4 Power off (7.6): TILER then SHADER force-off (RETRACT_PENDING busy-poll 2 ms, retract, power down the READY mask), then the L2;
  any failure keeps the L2 on.
- [x] C5 PWR IRQ bits (0..5, 30, 31 and 6, 7 until a hardware test settles it), the INSPECT command.

### D. MMU (9)
- [x] D1 LPAE stage-1 format for `PageTableBuilder` (9.1): 4 levels of 512 entries, 4 KiB pages, 2 MiB blocks, attributes per mapping
  (read-only, no-exec, cached/uncached), AF and nG always, entries cleaned to memory.
- [x] D2 MAIR to MEMATTR (9.1): 0x4C4C4C4C_8C4C8F4C non-coherent, 0x4C4C4C4C_9C4C9F4C coherent.
- [x] D3 TRANSCFG (9.4): AARCH64_4K, INA_BITS = 55 - VA bits, PTW_MEMATTR WB, PTW_RA, PTW_SH outer when coherent; UNMAPPED = 1.
- [x] D4 AS command handshake (9.4): AS_STATUS poll before and after (10 us, 100 ms); a timeout reports "MMU stuck" for a full reset.
- [x] D5 AS enable / disable sequences (9.4) as exact register orders, the cache flush after the disable UPDATE.
- [x] D6 Lock region (9.4): width rule with the 32 KiB minimum, widening over a held lock; map/unmap on an active AS: LOCK, write
  entries, flush 0x3304, UNLOCK; inactive AS: entries only.
- [x] D7 VM and VA layout (9.3): MCU VM 4 GiB with the auto-VA range 0x04000000..0x08000000; user VM user/kernel split, kernel auto-VA
  alignment (2 MiB at >= 2 MiB); `RangeAllocator`. A fixed VA inside the auto-VA range (the firmware sections) is reserved there for the
  VM's life (unit decision). Several threads mapping into one active VM are tested.
- [x] D8 MMU fault decode and handling (9.5): bits [15:0] only, lowest AS first, clear per AS, VM marked faulty and AS disabled; an
  AS0 fault is a firmware bug (16) and requests a reset.
- [x] D9 AS assignment with the LRU of idle VMs (9.2), forgotten after reset/resume (`MaliCsfAsPool`): the VM's own AS, the lowest
  free present AS above 0, else the least recently released idle VM's (disable, then enable); resident ASes never taken; Busy when all
  are resident. Tested with sparse AS_PRESENT, a stuck MMU and eight threads on seven ASes.
- [x] D10 Erratum GPU2019_3901 (16) for TODX, TGRX, TVAX, TTUX: the flush of a page-table update becomes GPU_CMD 0x3004 (LSC),
  SHADER_PWRTRANS idle (50 ms), AS FLUSH_PT (no UNLOCK); exact sequence, the timeout (counted, the flush goes on) and a stuck FLUSH_PT
  (reset requested) tested. Unit decision: after the 50 ms the flush goes on (the document bounds the wait and says no more).

### E. Firmware image (8.1..8.3)
- [x] E1 Container header (8.2): magic, major 0 with any minor, `size` <= file size; v1.0 (major 1) recognised and refused.
- [x] E2 Entry walk: 4-byte alignment, size multiple of 4, no run past `size`, unknown optional entries skipped, unknown non-optional
  ones an error.
- [x] E3 IFACE entries: every flag rule, address and range checks, empty sections skipped, PROT sections kept in the table and flagged
  (the loader, E5, skips them), the shared interface section at 0x04000000 required, kbase's execution address read when there is room.
  Unit decision: two non-empty sections overlapping in the MCU VA space are refused (their mappings could not both exist).
- [x] E4 The other entries: BUILD_INFO (malformed ones ignored), CONFIG (with the initial value from the section data), TRACE_BUFFER,
  TIMELINE_METADATA, FUNC_CALL_LIST, PAGE_FAULT_CNT, CORE_DUMP (version kept; the 0.1 check belongs to F9), type 5 and FUTF_TEST skipped.
  Unit decision: a malformed CONFIG / TRACE_BUFFER / TIMELINE / FUNC_CALL_LIST / PAGE_FAULT_CNT / CORE_DUMP body is ignored (counted), as
  panthor ignores these entries altogether. Truncation and every-bit-flip host tests; the six linux-firmware images of this host
  (arch10.8 to arch13.8) parse with the section table of 8.2.
- [x] E5 Loading into the MCU VM (8.3, `MaliCsfFirmwareLoader`): one buffer per section, mapping attributes from the flags, data copy,
  zero fill, cache clean, host view of SHARED sections, word access with cache maintenance, overrides (CONFIG, trace-buffer
  variables) kept over reloads; reload on a slow reset from the kept file data. An allocation failure at every index, truncated and
  bit-flipped images tested with nothing leaked; PROT sections skipped (gap: protected memory).

### F. MCU and the global interface (8.4..8.7)
- [x] F1 Boot (8.4 steps 1..4, `MaliCsfMcu::boot`): AS0, JOB_IRQ all, MCU_CONTROL AUTO, JOB IRQ bit 31 (or handed over by the
  interrupt routine) and MCU_STATUS ENABLED within 1 s; FATAL ends the wait; on any failure the MCU is stopped and AS0 disabled again.
  Tested against `tests/FakeMaliCsfMcu.hpp`, a firmware model that reaches its memory only through AS0's page tables.
- [x] F2 Shared-section layout (8.5, `parse_interface`): `version` non-zero, every block (and its whole size) inside the section and
  word aligned, group_num 3..31, stream_num 8..32, all CSG and CS control blocks alike; every rule broken once, bit flips.
- [x] F3 Global initialisation (8.4 step 6): core_en_mask, the timer encoding (system or cycle rate, clamp, unknown), progress timer,
  ack_irq_mask with STATE on 4.1+, IDLE_EN and COUNTER_EN, the three CFG toggles, doorbell 0 (`doorbell_count` checked), ack wait.
  Unit decisions: ack_irq_mask also has FATAL (kbase), and boot waits for the init acks (panthor leaves them to the first PING).
- [x] F4 Request/ack toggle protocol and the 100 ms ack wait (6): toggle, configuration, acknowledgement, pending bits, the wait with
  its late re-check and the all-ones "not responding" result; the interface window over memory with cache maintenance.
- [x] F5 Watchdog PING every 12 s (8.4 step 8): a missed ack disarms the watchdog and returns Timeout for the full reset (H3).
- [x] F6 Halt, stop, fast and slow restart (8.7) on interfaces with the HALT bit and with the STATE field; a failed fast restart
  falls back to the slow one; a stop that times out is counted.
- [x] F7 Global FATAL / halt_status handling (8.6, `check_fatal`): MCU_STATUS FATAL, the GLB ack FATAL level, halt_status, fatal_info.
- [x] F8 CONFIG writes (min/max checked) with FWCFG_UPDATE or "needs restart", kept over reloads; trace buffers such as `fwlog`: data
  pages and one line each in shared extract and insert pages, the description in the firmware's variables, the enable bitmap, reads
  that wrap, a bad firmware offset refused; an allocation failure at every index tested with nothing leaked.
- [x] F9 Core dump request (8.2 CORE_DUMP, GLB debug_req DEBUG_RUN with RUN_MODE 1): version 0.1 only, the save area's valid bit.

### G. Submission and scheduling (10)
- [x] G1 Kernel ring sequence per job (10.8) from the generated encodings, with and without profiling, padded to 64 bytes, equal word
  for word to the document's literal encodings on v10..v14; the submit checks; the ring copy with wrap and the room rule; the sync
  object layouts.
- [x] G2 CS slot programming (10.4, `MaliCsfCsgSlots::bind`): the pointer page's host extract copy, insert-not-below-extract, ring
  base/size, the two pointer-page halves, config (priority, doorbell n + 1), ack_irq_mask, the START / IDLE_SYNC_WAIT / IDLE_EMPTY
  configuration, the queues with work; the 10.3 counts (`csg_slot_count`, `user_as_count`, `queue_doorbell`).
- [x] G3 CSG batches (10.5): bind (core masks, endpoint_req or endpoint_req2 by interface version, config, suspend buffers,
  ack_irq_mask, CSG doorbell toggles), `run` (req words, GLB doorbell toggles, doorbell 0 once, the acks in one 100 ms budget, priority
  read-back, STATE to slot state, CS STOP on active-to-suspended/terminated, STATUS_UPDATE), `suspend` (TERMINATE for slots that time
  out, lost slots taken as terminated, the one flush callback, a failed flush making the suspended groups terminated), `terminate`,
  `set_priority`, `kick`; the suspended-queue state (`CsWait`: idle, sync wait with pointer, 32/64-bit reference and condition,
  `sync_wait_satisfied`); the failed-job sync write (`fail_sync_object`, status ~0, seqno = last issued). Which jobs to fail with which
  error and the group flags (timed out, innocent) belong to G5.
- [x] G4 JOB IRQ events (10.7, `MaliCsfCsgSlots::handle_job_irq`): GLB IDLE acknowledged; per CSG (lowest first) cs_irq_ack =
  cs_irq_req, SYNC_UPDATE / IDLE / PROGRESS_TIMER_EVENT acknowledged, CS FATAL / FAULT read and acknowledged, TILER_OOM and PROTM_PENDING
  reported unacknowledged, CS doorbells for FAULT and TILER_OOM, the GLB doorbell bit and doorbell 0; every event handed to an
  `IMaliCsfEventSink` (the scheduler, G5, does the tick, the reset, the failed jobs). Events of free slots and of CSGs that do not exist
  are acknowledged and counted, not reported. Reading and clearing JOB_IRQ itself is H1.
- [x] G5 Scheduler (10.6, `MaliCsfScheduler`): groups (checks, 512 at most, user VMs through the host's AS pool) and queues (ring and
  pointer page in the group's VM, the sync object); submit (the 10.8 sequence copied into the ring, insert in the pointer page, the CS
  doorbell when resident, the early-tick rule: a tick at once for REALTIME, a free slot or an idle resident group, else in 10 ms); the
  per-priority run and idle lists; the tick (STATUS_UPDATE read-back, early tick, REALTIME first, rotation of the residents and the run
  list, the user-AS limit, idle fill, phase 1 / phase 2 batches through `MaliCsfCsgSlots`, distinct CSG priorities 15..0, the idle report);
  SYNC_UPDATE completion (`sync_reached`, the fences of a FenceTimeline); sync-wait re-evaluation (GT / LE / GE); the 5 s job timeout per
  queue (paused while not resident); FATAL / FAULT / PROGRESS_TIMER / PROTM / MMU faults ending the group with EINVAL / ETIMEDOUT /
  ECANCELED, the timed-out / fatal / innocent flags; tiler OOM through the host; `suspend_all` / `resume_all` for 15.2 and 15.4.
  Several threads tested (also under TSan).
- [x] G6 Tiler heaps (10.10, `MaliCsfHeapPool`, `handle_tiler_oom`): the chunk-header encoding, the context pool (128 contexts of
  align(32, L2 line), mapped in the VM), heap_address to heap id, create (every check, chunks linked front-first, the context zeroed) and
  destroy, the OOM work (counters from the CS output, the consistency rule, in-flight and max_chunks refusals, out of memory as "no
  chunk", the answer in heap_start/heap_end with the acknowledgement and doorbells, errors left unacknowledged for the fatal path, the
  chunk freed again when the group was evicted). Allocation failure at every index tested. A chunk whose unmap finds the MMU stuck is kept
  (stale) until the pool's shutdown, also when its map failed after the tables were written (`MaliCsfHeapTest` on an active AS).
- [gap] G7 Protected mode (10.11): PROTM_PENDING is reported to the scheduler and never acknowledged (tested), PROT firmware sections are
  skipped; entering protected mode needs a protected-memory allocator this OS does not have (Open gaps).
- [x] G8 Performance counters (10.12, `MaliCsfCounters`): the sizes (block size, hardware / firmware / metadata bytes, the three
  firmware-block rules, memory-system blocks per L2 slice, shader slots up to the highest present core, neural blocks), the offsets, the
  block header and counter reads (truncation-checked); the sample ring mapped in the MCU VM; enable (perfcnt_as, base, extract, the seven
  bitmaps, csg_select, config with the counter set, the four ack_irq_mask bits, PRFCNT_ENABLE as a level), sample (PRFCNT_SAMPLE toggle),
  reading the ready samples and moving extract, a broken insert refused, THRESHOLD / OVERFLOW acknowledged and counted, disable, a
  request that is never answered withdrawn; allocation failure at every index.

### H. Interrupts, power and recovery (14, 15)
- [x] H1 Fast routines for the `job`, `mmu` and `gpu` lines (with PWR on v14, sharing the `gpu` line), deferred work, polling when
  `attach()` is refused (`MaliCsfIrqLine`, `MaliCsfInterrupts`): STATUS 0 or all-ones / suspended is "not mine", MASK = 0 and the work
  signalled; the work loops on RAWSTAT & enabled, CLEAR first (MMU: after its handler), at most 32 rounds, MASK restored; suspend / resume
  of a line (MASK 0, CLEAR then MASK = enabled). The handlers the device passes (job events to the scheduler, MMU faults, GPU / PWR bits)
  are wired in I1. Several threads tested (also under TSan).
- [x] H2 Runtime suspend and resume (15.2) after 50 ms idle; `suspend()` / `resume()` (`MaliCsfDevice`): scheduler suspend_all, the JOB
  line masked, halt and MCU stop, the MMU line and interrupt masked with every active AS disabled, the GPU line masked, L2 off (or a soft
  reset after a failed halt), the PWR line (v14), clocks off. Resume: clocks on, PWR / GPU lines, L2 on, the ASes forgotten, the MMU line,
  the fast restart (slow after a failed suspend or a deferred reset, which soft-resets first), resident groups resumed. `wake()` from
  `submit()`; `service()` suspends after kAutosuspendUs of scheduler idleness. Tested with a group running a job across the suspend.
- [x] H3 Hang detection (15.3) and full reset (15.4): the 12 s PING from `service()` (a missed ack, an MMU command that never finished, a
  firmware FATAL seen on JOB bit 31, an AS0 fault all request the reset); the reset of 15.4 (groups suspended as innocent, no halt, MCU
  stopped, MMU masked, soft reset + L2, ASes forgotten, slow restart, slots forgotten, groups resumed); a reset asked for while suspended
  deferred to a slow resume; the memory of groups destroyed while the MMU was stuck kept until the reset's soft reset (`stale_group_count`,
  tested); a reset or resume that fails leaves the device `Unusable` (powered down, every group terminated through
  `MaliCsfScheduler::abandon_all`, every later call answers Lost).
- [x] H4 DVFS (15.1, `MaliCsfDvfs`) through `set_operating_point`: the simple on-demand rule (45 % up, 5 % down differential, 50 ms
  windows, busy time from the scheduler's idle report), the OPP table checks, a failed change keeping the old point, suspend / resume of
  the window. The table itself must come from the devicetree (integration request R2).

### I. Upper interfaces and registration
- [x] I1 `MaliCsfRegistration.cpp`: the compatibles of section 1, the factory, the instance and its status texts (`running: <GPU>, <n>
  cores, <firmware>, interrupts|polled[, ...]`, `no firmware: arm/mali/archX.Y/mali_csffw.bin`, `<step>: <status>`, suspend / resume texts);
  the device object `MaliCsfDevice` wires the interrupt handlers (JOB: global events, firmware fatal, counter events on bit 31, then the
  scheduler; MMU: faults, AS0 → reset, user faults → scheduler tick; GPU: fault registers, protected faults; PWR: command errors), runs the
  start of 7.1 (with the soft reset panthor leaves out), the teardown of 7.6, a service thread when the kernel can spawn one, VMs, heaps and
  groups (17's GROUP_CREATE checks; rings in the user VM, pointer pages and suspend buffers in the MCU VM). DVFS stays off until R2.
  `register` line in `Driver.unit`; listing in `Units.list` is integration request R3.
- [x] I2 Probe (`IGpuProbe`): name (`gpu_name`), status, memory (0: system memory), temperature (-1: no sensor in the document).
- [ ] I3 Compute (11, checklist 10): RUN_COMPUTE through `graphics::IGraphicsDevice` with the MaliIsa backend. Not started. What it needs:
  a `MaliCsfGraphicsDevice` in the unit folder; buffers and images as BOs in a kernel-owned user VM; `create_shader_module` through the
  MaliIsa Valhall backend (`hardware::mali_isa`, its `ShaderBinary` target words); the SPD, TSD, resource-table and buffer descriptors of
  the Descriptors companion; a command stream with the COMPUTE SRs of the Commands companion (r0..r39 on v10, FAU = `va | count << 56`) and
  RUN_COMPUTE (task increment and axis), submitted through `MaliCsfDevice::submit` and waited for on the queue's fence. Since
  `IGraphicsDevice` makes graphics pipelines and render passes mandatory, I3 and I4 have to land together.
- [ ] I4 Draws (11): IDVS, tiler context, fragment. Not started: RUN_IDVS / RUN_IDVS2 with the IDVS SRs, the tiler context (32 words) with
  Mesa's hierarchy-mask rule of 11, the tiler heap of G6 (`MaliCsfDevice::create_heap`), the FBD / RTD / ZSD descriptors and
  RUN_FRAGMENT (r40..r46 on v10..v13; RUN_FRAGMENT2 with FBD-loaded SRs on v14), blend descriptors, the vertex and fragment shaders of
  the MaliIsa backend, `present` through a display that this GPU does not have (sections 12 and 13: a scan-out unit of the SoC).
  The board's firmware model (`tests/FakeMaliCsfCsgFirmware.hpp`) does not execute command streams, so both items can be checked on the host
  only by decoding the streams and descriptors they build.
- [x] I5 The panthor user interface, driver version 1.9 (17; `MaliCsfPanthor.hpp/.cpp`, `MaliCsfPanthorFile` per open file):
  `panthor::ioctl_plan` (DRM's argument copies: the caller's size and direction against DRM_IOWR, the kernel buffer the largest of them,
  DRM core numbers and ENOTTY / EINVAL), `ioctl_user` (copy in, the call, copy out) and `ioctl`; all 17 ioctls: DEV_QUERY (the five
  types with pointer 0 = size, the minimum and the zero-filled excess; GPU_INFO from GPU_ID and the feature registers with
  `selected_coherency`; CSIF_INFO from the firmware's interface; TIMESTAMP_INFO with every flag, the default flags, the CPU clocks,
  cycle count, offset, frequency and duration, the GPU woken first; GROUP_PRIORITIES by privilege; MMU_INFO 4 KiB | 2 MiB), VM_CREATE
  (32 per file, `user_va_range` returned as the kernel range's start, 9.3), VM_DESTROY (every mapping taken out; the device VM lives on
  while a group of it exists), VM_BIND (MAP / UNMAP / SYNC_ONLY, READONLY / NOEXEC / UNCACHED, MAP_SPARSE over one 2 MiB dummy object,
  a map over existing mappings replacing them, partial unmaps splitting mappings, a piece that cuts a 2 MiB block re-mapped, ASYNC with
  wait / signal syncs and a bind fence, a failed asynchronous bind making the VM unusable), VM_GET_STATE, BO_CREATE (page rounding,
  NO_MMAP, WB_MMAP, exclusive VM), BO_MMAP_OFFSET, GROUP_CREATE / DESTROY / GET_STATE (priority permission, queue structures, the checks of
  `MaliCsfDevice::create_group`), GROUP_SUBMIT (every check of a queue_submit, wait syncs resolved before anything is queued, a wait on
  an earlier job's signal of the same submit, a full ring waited out, signals on every queued job, `latest_flush` passed to the ring),
  TILER_HEAP_CREATE / DESTROY, BO_SET_LABEL (strndup_user's rules), SET_USER_MMIO_OFFSET, BO_SYNC (all checked first, cache lines
  rounded), BO_QUERY_INFO; the obj_array stride rules (shorter EINVAL, longer with zero excess, else E2BIG); GEM_CLOSE (`close_bo`);
  mmap() (`mmap_target`: a range of one BO, write-back when coherent or WB_MMAP; the user MMIO page, one page, read-only). The 15.2 steps 1
  and 7: `MaliCsfDevice::user_mmio_page` (the LATEST_FLUSH page while active, a dummy page reading 1 while suspended) and
  `IMaliCsfUserMmioListener` (told before the suspend, after the resume, when the device ends). Tested in `MaliCsfPanthorTest` against the
  board (with threads that complete jobs and signal fences while an ioctl waits), and an allocation failure at each of 40 steps of a
  file's life leaves nothing allocated. Serving it on `/dev/dri/renderD*` is integration request R4.

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| 5, 8.5, 8.6, 10.2 tables | `generate_registers.py`, `MaliCsfRegisters.hpp` | `MaliCsfGpuTest` (spot values) | complete |
| Commands companion | `generate_registers.py`, `MaliCsfCommands.hpp` | `MaliCsfRingTest` | complete |
| 1, 5.1, 7.1 (identification) | `MaliCsfGpuId.hpp/.cpp` | `MaliCsfGpuIdTest` | complete |
| 6, 7.2, 7.3, 7.6, 15.5 | `MaliCsfGpuControl.hpp/.cpp` | `MaliCsfGpuTest` | complete against the register model |
| 5.3, 7.4..7.6 (v14) | `MaliCsfPwr.hpp/.cpp` | `MaliCsfPwrTest` | complete against the register model |
| 9 | `MaliCsfMmu.hpp/.cpp` | `MaliCsfMmuTest`, `MaliCsfAsPoolTest` | complete against the register model (GPU2019_3901 included) |
| 9.2 | `MaliCsfAsPool.hpp/.cpp` | `MaliCsfAsPoolTest` | complete (with several threads) |
| 7.6, 15.2, 16 (power family, errata) | `MaliCsfPowerOps.hpp/.cpp` | `MaliCsfAsPoolTest`, `MaliCsfMcuTest` | complete |
| 8.1, 8.2 | `MaliCsfFirmware.hpp/.cpp` | `MaliCsfFirmwareTest` | parser complete (also checked on the host's linux-firmware images) |
| 8.3 | `MaliCsfLoader.hpp/.cpp` | `MaliCsfLoaderTest` | complete against synthetic images (`tests/FakeMaliCsfFirmwareImage.hpp`) |
| 6, 8.4, 8.5 (interface) | `MaliCsfInterface.hpp/.cpp` | `MaliCsfLoaderTest` | complete |
| 8.2, 8.4..8.7, 15.2 (MCU) | `MaliCsfMcu.hpp/.cpp` | `MaliCsfMcuTest` | complete against the firmware model |
| 10.8 | `MaliCsfRing.hpp/.cpp` | `MaliCsfRingTest` | complete |
| 1, 4, 7.1, 15.2 (devicetree, resources) | `MaliCsfPlatform.hpp/.cpp` | `MaliCsfPlatformTest` | complete against `FakePlatformBus` / `FakeResourceControl` (the nvmem cell needs a reader: gap) |
| 10.2..10.5, 10.7 (CSG and CS slots, events) | `MaliCsfCsg.hpp/.cpp` | `MaliCsfCsgTest` | complete against the CSG firmware model (`tests/FakeMaliCsfCsgFirmware.hpp`) |
| 10.10 (tiler heaps, OOM) | `MaliCsfHeap.hpp/.cpp` | `MaliCsfHeapTest` | complete against DmaArena memory and the CSG firmware model |
| 10.6, 10.7, 10.8 (scheduler, submission, completion) | `MaliCsfScheduler.hpp/.cpp` | `MaliCsfSchedulerTest` | complete against the CSG firmware model (several threads) |
| 14 (interrupt lines, deferred work, polling) | `MaliCsfInterrupts.hpp/.cpp` | `MaliCsfInterruptsTest` | complete against a register model and `FakeInterruptLines` (several threads) |
| 10.12 (performance counters) | `MaliCsfCounters.hpp/.cpp` | `MaliCsfCountersTest` | complete against a counter firmware model in the test |
| 15.1 (DVFS) | `MaliCsfDvfs.hpp/.cpp` | `MaliCsfDvfsTest` | complete against `FakeResourceControl` (the OPP table is passed in: R2) |
| 7.1, 7.6, 14, 15.2..15.4, 17 (device object) | `MaliCsfDevice.hpp/.cpp` | `MaliCsfDeviceTest` | complete against the board (`tests/FakeMaliCsfBoard.hpp`: register, MCU and CSG firmware models together) |
| 1 (registration, probe) | `MaliCsfRegistration.cpp` | `MaliCsfRegistrationTest` | complete through `DriverHost` on the board |
| 17, 15.2 steps 1 and 7 (panthor user interface) | `MaliCsfPanthor.hpp/.cpp` | `MaliCsfPanthorTest` | complete against the board and a fake DRM core (`IPanthorHost`); not served on a render node yet (R4) |
| 11 (rendering and compute state) | none | none | not started (I3, I4) |

## Never run on hardware

No Mali CSF board is available and QEMU has no Mali machine. Everything above has only seen register models written from the
document (`tests/FakeMaliCsfGpu.hpp`) and firmware models written from it (`tests/FakeMaliCsfMcu.hpp` for boot and the global interface,
`tests/FakeMaliCsfCsgFirmware.hpp` for the CSG and CS slots); the real
firmware has never booted under this code. The AArch64 kernel reaches the unit only once it is listed in `Units.list` and registers
itself (I1 done; the listing is integration request R3).

## Open gaps

| Gap | Cause |
|---|---|
| v15 (arch 15): register offsets inside the moved GPU_CONTROL block, doorbells, LATEST_FLUSH, firmware container v1.0 | The document (19) has only the unmerged RFC's DISCOVER block; the unit decodes the v15 GPU ID and refuses the part as unsupported, and refuses v1.0 images |
| PWR_OVERRIDE0/1, OUTA_BITS, DOORBELL_FEATURES layouts | No source (19); the unit never writes them (OUTA_BITS 0) |
| PWR_IRQ COMMAND_NOT_ALLOWED / COMMAND_INVALID at 30/31 or 6/7 | Needs a hardware test (19); the unit unmasks and clears both pairs |
| L2 power-up wait condition, all of L2_PRESENT powered | Needs a hardware test (19); the unit follows kbase (wait for READY == PRESENT, power all of PRESENT) |
| arch14.8 image (container v0.4) | Not installed on this host; only a synthetic v0.4 header is tested (the document says it uses the v0.3 layouts) |
| progress_timer value | The document's formula `(5 * 500 * 1024 * 1024) >> 10` is 2560000, but the text beside it says 1280000; the unit writes the formula's value, which is also what panthor's source computes |
| Interface memory coherence without an uncached host mapping | `MaliCsfInterfaceWindow` drops / cleans the CPU's line around each word; that is only safe while the firmware's and the host's words of one block do not share a cache line (they do not in the input/output split of 8.5, but no source guarantees it). `MaliCsfDeviceConfig::interface_window` takes an uncached mapping of the section; the registration passes none, since `DriverServices` offers no uncached mapping of DMA memory |
| System timer rate | Read from CNTFRQ_EL0 (`system_counter_hz`); a platform whose GPU timestamp runs from another clock would need the devicetree's rate (A7) |
| Firmware boot on hardware | Every MCU sequence is checked only against the firmware model; its assumptions (control blocks rewritten at every boot, doorbells ignored while halted) are listed at the top of `tests/FakeMaliCsfMcu.hpp` |
| Protected mode (10.11) | Needs a platform protected-memory allocator, which this OS has not; PROT sections are skipped and PROTM_PENDING is reported to the scheduler and never acknowledged, so a stream that needs protected mode stays blocked until its job timeout (G5) |
| nvmem `shader-present` cell | The OS has no nvmem service (integration request R1). A node that lists the cell (MT8196 requires it) is refused (`ShaderPresentUnreadable`) rather than run with SHADER_PRESENT, which could power fused-off cores. The cell is taken as 1..8 bytes little-endian (unit decision) |
| Unnamed interrupts, unnamed clock, several power domains | Unit decisions: unnamed interrupts in the binding's order job, mmu, gpu; one unnamed clock is `core`; several power domains must all be named (else refused) |
| One 100 ms budget per CSG batch | Unit decision: the document gives 100 ms per ack wait; the acks of one batch share it, so a batch of 16 slots cannot wait 1.6 s |
| Sync-wait condition outside LE / GT / GE | Unit decision: counted as satisfied (the queue is made runnable; the firmware evaluates the wait itself once resident) |
| OOM counter rule | The document calls `vt_end >= vt_start` inconsistent; the unit follows it literally (an OOM happens while a vertex/tiler pass runs, so vt_start > vt_end then) |
| Scheduler phase 1 | Unit decision: the TERMINATE, the SUSPEND (with its TERMINATE fallbacks and the one cache flush) and the ENDPOINT_CONFIG requests of a tick go out as up to three batches, so a slot freed by a suspend can be reused in the same tick |
| Failed-job error | Unit decision: a job whose sync object carries a non-zero status, or whose ring position lies at the CS's FAULT extract, fails with EINVAL; jobs cut short by a group's end fail with ETIMEDOUT (timed out) or ECANCELED (others) |
| Job timeout while not resident | Unit decision: the 5 s timer pauses while a group has no slot and restarts at its next bind, so a non-resident group is never terminated for time it could not run |
| Bind failures | Unit decision: a bind refused with InvalidArgument terminates the group (its description cannot run); other failures (timeouts) leave it on the run list for the next tick |
| Interrupt work rounds | Unit decision: the work handles at most 32 rounds of RAWSTAT per wake-up, then restores MASK and returns (the still-raised bits fire the line again, or the next poll finds them), so a stuck source cannot hold the worker |
| Counter ring VA | The document places the sample ring at MCU VA 0x1_0000_0000, outside the 4 GiB MCU VM of 9.3; the unit maps it in the MCU auto-VA range (perfcnt_base takes any VA), read-write, no-exec, uncached |
| Counter firmware behaviour | The counter firmware model in `MaliCsfCountersTest` assumes PRFCNT_ENABLE / SAMPLE are looked at on doorbell 0 and that insert counts whole samples from 0 at each enable; the real firmware's timing is unknown |
| DVFS operating points | The shared layer cannot read the devicetree's `operating-points-v2` table (its nodes are not platform devices; R2), so the device takes the table from its caller; without one DVFS answers Unsupported and the clock stays as the firmware set it |
| User LATEST_FLUSH mapping (15.2 steps 1, 7) | Unit decision: the mapper is told (`IMaliCsfUserMmioListener::unmap_user_mmio`) under the device's power lock before the suspend, after the resume and when the device ends; faults ask `user_mmio_page()`. A full reset (15.4) keeps the page. The page needs an MMIO window of at least 0x11000 bytes (else Unsupported) |
| panthor facts not in the document | Taken from panthor's uAPI header and driver (facts only): DEV_QUERY's pointer-0 size answer and size rules; TIMESTAMP_INFO's default flags and their checks; the sync_op checks; EACCES for a priority above MEDIUM; EPERM / ENOENT of BO_MMAP_OFFSET; EBUSY for a full VM or group table; MAP_SPARSE's rules (NOEXEC, no BO, one dummy object mapped cyclically); SYNC_ONLY's rules; an unusable VM refusing MAP; a wait naming an earlier job's signal of the same submit; obj_array's E2BIG. The minimum size of each DEV_QUERY structure is taken as the whole structure of 17 (unit decision: panthor's own minimums are not in the document) |
| Dependencies waited for in the ioctl | Unit decision: there is no job queue in front of the scheduler, so GROUP_SUBMIT and an asynchronous VM_BIND wait for their wait syncs in the ioctl (up to 5 s per job, then ETIMEDOUT; the jobs queued before stay, with their signals). Linux returns at once and runs the job later. A dependency fence that failed counts as signalled. A wait whose point only a later job of the same submit signals takes the syncobj's current fence |
| Asynchronous VM_BIND | Unit decision: it runs in the ioctl; its signal syncs get an already-signalled fence (failed when the bind failed, which makes the VM unusable and the call still returns 0, as panthor's queue would) |
| Submit to a group that can no longer run | Unit decision: ECANCELED (the scheduler's Lost) |
| Tiler heap handles, BO mmap offsets | Unit decisions: a heap handle is (VM id << 16) \| heap id; BO mmap offsets are per file, from 4 GiB, below the 32-bit user MMIO offset, never reused; an mmap must lie inside one BO; a writable or larger-than-a-page user MMIO mapping is EINVAL |
| Splitting a mapping that holds a 2 MiB block | A partial unmap that cuts a block unmaps the whole mapping and maps the rest again; between the two the GPU would fault on the rest (panthor does both inside one AS lock). If mapping the rest fails, the VM is made unusable (VM_GET_STATE says so) and the call returns the error |
| Imported and exported BOs (PRIME, dma-buf) | Not offered: there is no dma-buf layer in the OS for this unit to import from or export to (R4); BO_QUERY_INFO never reports IMPORTED. An unmap whose TLB flush timed out (MmuStuck) keeps the BO until the file closes |
| Protected-mode suspend buffer | Groups get no `protm_suspend_buf` (protected mode is a gap, above) |
| Memory behind a stuck MMU (9.4) | Unit decision: an unmap whose LOCK fails still takes the entries out (the reset this asks for enables the AS again from the tables), and an unmap that answers MmuStuck leaves the memory allocated, because the GPU's TLB may still reach it: a group's buffers are kept as a stale group until the soft reset of the next full reset (15.4) or the teardown (live + stale groups stay within 512), tiler-heap chunks and the pool until the heap pool's shutdown, the counter ring until the counters object goes. `map_auto` hands out a VA only when the tables were written, and every caller unmaps it again on failure. Not covered: a trace buffer whose setup fails at boot while the MMU is stuck is freed (the MCU VM is then reset with the device) |
| Unit decisions of the device | The JOB line is masked right after the scheduler's suspend_all (before the halt); a resume after a failed suspend or a deferred reset soft-resets before powering the L2 and boots slowly; the 15.4 reset never hard-resets; lock order power → GLB → scheduler → VM heaps → AS pool → VM → MMU |
| CSG firmware model | `tests/FakeMaliCsfCsgFirmware.hpp` assumes CSG requests are looked at only on the GLB doorbell bit and CS requests only on the CSG doorbell bit or a start/resume (its header lists the assumptions); the real firmware's timing is unknown |

## Integration requests

### R1: an nvmem cell reader for platform devices
- File: src/Hardware/Driver/DriverRegistry.hpp (DriverServices) and a new src/Hardware/Driver/Nvmem.hpp
- Change: an interface `INvmemCells { [[nodiscard]] virtual bool read_cell(const PlatformDevice& device, StringView cell_name, ByteView out,
  uint32_t* bytes) = 0; }` (devicetree `nvmem-cells` / `nvmem-cell-names`: the provider node's `reg`, the cell node's `reg` offset and size,
  optional `bits`), offered as `DriverServices::nvmem` (null where there is none), implemented for the SoCs' efuse/OTP blocks.
- Why: the `shader-present` cell (sections 1, 4, 16) replaces SHADER_PRESENT on parts with fused-off cores; MT8196 requires it.
- Without it: `describe_platform()` refuses a node that lists the cell (`ShaderPresentUnreadable`); RK3588 (no such cell) is unaffected. The
  unit's side is tested through `ShaderPresentReader` in `MaliCsfPlatformTest`; once the service exists the registration (I1) passes a reader
  that forwards to it.

### R2: the OPP table of a platform device
- File: src/Hardware/Driver/PlatformDevice.hpp (IPlatformBus) or src/Hardware/Driver/ResourceControl.hpp
- Change: a call that lists a device's operating points from `operating-points-v2` (each `opp-hz`, `opp-microvolt`, `opp-supported-hw`
  filtered), for example `[[nodiscard]] virtual uint32_t operating_points(const PlatformDevice& device, ArrayView<OperatingPointEntry> out)`,
  next to `set_operating_point`, which already takes a point of that table.
- Why: DVFS (15.1) picks among the table's points; `IPlatformBus::property` only reads the GPU node itself, and the table lives in other
  nodes reached through a phandle that no device describes.
- Without it: `MaliCsfDvfs::set_table` must be fed by the caller; the registration (I1) leaves DVFS off (Unsupported, the firmware's
  clock) until the service exists.

### R3: list the unit for the AArch64 kernel
- File: the units list (`Units.list`) read by the kernel build
- Change: add `src/Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf` so its `register` line (`hardware::mali_csf::register_mali_csf`) is called.
- Why: the registration exists and passes its host tests; the kernel only calls registered units that are listed.
- Without it: the unit is built and tested on the host only.

### R4: a panthor render node
- File: src/Process/LinuxRenderNode.cpp (and its header), plus the DRM core pieces it lacks
- Change: for a `MaliCsf` instance, a `/dev/dri/renderD*` node named `panthor` (DRM_IOCTL_VERSION 1.9.0) whose open makes a
  `hardware::mali_csf::MaliCsfPanthorFile` (`PanthorFileConfig`: the instance's `MaliCsfDevice`, `privileged` from CAP_SYS_NICE or DRM
  master, `compat32` for 32-bit processes) with an `IPanthorHost` that copies from and to the caller's memory and owns the file's DRM
  syncobjs (binary and timeline, holding `PanthorFence` = a `FenceTimeline` and a value); driver ioctls go to `ioctl_user`, GEM_CLOSE to
  `close_bo`, mmap() to `mmap_target` (map `physical` uncached device memory, write-back or non-cacheable as it says), and the node
  registers an `IMaliCsfUserMmioListener` with `MaliCsfDevice::set_user_mmio_listener` that zaps the user MMIO mappings. The render node
  also needs a way from the `IDriverInstance` to its `MaliCsfDevice` (the instance class is private to `MaliCsfRegistration.cpp`; an
  accessor on `IDriverInstance` or `DriverHost` for a unit's device object, which the unit would then implement). PRIME import and export
  need a dma-buf layer.
- Why: panthor's user space (Mesa's panfrost / panvk) talks to the GPU only through this interface (17).
- Without it: the interface is complete and tested on the host, but no process can reach it.

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf --test MaliCsfMmuTest
```

Tests: `MaliCsfGpuIdTest`, `MaliCsfGpuTest`, `MaliCsfPwrTest`, `MaliCsfMmuTest` (with several threads), `MaliCsfFirmwareTest`,
`MaliCsfRingTest`, `MaliCsfAsPoolTest` (with several threads), `MaliCsfLoaderTest`, `MaliCsfMcuTest`, `MaliCsfPlatformTest`,
`MaliCsfCsgTest`, `MaliCsfHeapTest`, `MaliCsfSchedulerTest` (with several threads), `MaliCsfInterruptsTest` (with several threads),
`MaliCsfCountersTest`, `MaliCsfDvfsTest` (with several threads), `MaliCsfDeviceTest` (with a service thread), `MaliCsfRegistrationTest`,
`MaliCsfPanthorTest` (with threads that finish jobs while an ioctl waits).
The board is `tests/FakeMaliCsfBoard.hpp`. The register model is `tests/FakeMaliCsfGpu.hpp`, the firmware models `tests/FakeMaliCsfMcu.hpp` and
`tests/FakeMaliCsfCsgFirmware.hpp`, the synthetic image `tests/FakeMaliCsfFirmwareImage.hpp` (their assumptions are listed at their tops).

Last check (review pass 7):

```
compile aarch64: ok (21 sources, 0 warnings)
test MaliCsfGpuIdTest: passed
test MaliCsfGpuTest: passed
test MaliCsfPwrTest: passed
test MaliCsfMmuTest: passed
test MaliCsfFirmwareTest: passed
test MaliCsfRingTest: passed
test MaliCsfAsPoolTest: passed
test MaliCsfLoaderTest: passed
test MaliCsfMcuTest: passed
test MaliCsfPlatformTest: passed
test MaliCsfCsgTest: passed
test MaliCsfHeapTest: passed
test MaliCsfSchedulerTest: passed
test MaliCsfInterruptsTest: passed
test MaliCsfCountersTest: passed
test MaliCsfDvfsTest: passed
test MaliCsfDeviceTest: passed
test MaliCsfRegistrationTest: passed
test MaliCsfPanthorTest: passed
driver-unit-check: MaliCsf passed
```
