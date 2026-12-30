# Intel Xe2 and Xe3 (Lunar Lake, Battlemage, Panther Lake, Wildcat Lake, Nova Lake, Crescent Island): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3` (manifest `Driver.unit`, name `IntelXe2`, namespace `hardware::intel_xe2`) is
the wave 2 family unit for Intel graphics IP 20, 30 and 35 with their media IP. It is written from
[docs/Hardware/Intel/Xe2Xe3.md](../../Intel/Xe2Xe3.md) and its companions, and is built on the wave 1 units MemoryAndSubmission
(`IntelMem`: forcewake wells, `GMD_ID` decode), GuCHuC (`IntelUc`), DisplaySkylakeAndLater and ExecutionUnitIsa; XeHPG (same wave) is
read as a document only. It is built for the x86-64 and AArch64 images (`arch: x86_64 aarch64`: the integrated parts are x86 only,
Battlemage and Crescent Island cards also sit in Arm machines). It registers as `intel-xe2` (`register:` line of `Driver.unit`,
`IntelXe2Registration.cpp`); it is not in `Units.list` yet (integrator). **It has never run on hardware**, and no QEMU machine has an Intel GPU:
everything is checked against register models written from the document.

State: after wave 2 implementation pass 6 of the third series and its independent review (see the last two paragraphs before the
checklist). The paragraphs below follow the passes in order. Pass 1 wrote the checklist below and did A1 to A6, B1, B2, B5, C3, C4, C6 and E1, E2 (the
generated register header, identification, register access, forcewake, the pcode mailbox, clocks, topology fuses with the steering
targets, the compute slice assignment, local and stolen memory). Pass 2 did B3, B4, E3, E9, E10, F1 and F7 (MCR steering, saved
register lists and whitelist slots, the GGTT, PAT, MOCS, the generated packet tables of the Commands companion with the MI,
`MI_MATH`, `PIPE_CONTROL` and copy-engine encoders). Pass 3 did C5, C7, E4, E6, E7, E8, E11 and J1 to J3 (engine defaults and the
idle-delay workarounds, the workaround-tied GT steps, the per-process page tables with their own walker, the page-reclaim list and
pool, cached page tables, the access-counter decode, the TD and L2 flushes, the interrupt reset, enables and handler), plus the
predicates of the device and GT workarounds of 16.1 and 16.2 that those sections use (part of L2). Pass 4 did L1, F2, F3, F5 and F6
(the generated workaround, tuning and whitelist tables evaluated into the lists, the context buffer layout, the image skeletons and
creation values of every class, the indirect ring state page, the descriptor, the ring prologue, the sequence buffer, every per-job ring
form with the migration job and the fake watchdog) and the batches of F4 (the workaround batch, the default-image job with its
read-modify-writes and the 3D state of 14019789679). Pass 5 did D1 to D5 (the UcPlatform of each GT for the wave 1 GuC/HuC/GSC
library, the files and minimum versions of 8.1, the GuC workaround KLVs and the multi-queue switch of 8.2 checked row by row against
IntelUc, the GuC reset of 8.3 through IntelUc's loader on a per-GT register view, the GSC-load wells of 8.4, Battlemage late binding),
J4 (hardware errors), K2 (RC6 and power gating), K5 (the driver's FLR), K8 (the on-card flash) and the full GT reset of 15.4 step 3.
Pass 6 did K6 (survivability mode at boot and at run time), K9 (the I2C controller and the AMC alert) and the device side of K1
(capabilities, the ring-frequency table, the platform rules as values; the SLPC limits themselves wait for D6). The unit check passes
(29 sources, 0 warnings on both architectures, 21 tests).

Independent review after pass 6: the unit check (`--clean`) passes; over 60 register offsets, fields and constants of 6.5, 9.2, 14.1,
15.1, 15.2, 15.5, 15.6, 15.9 and the Registers companion were compared with the code and agree; the survivability and I2C threaded
tests also pass under `-fsanitize=thread` (built by hand in `build/hosttmp/xe2-tsan`). One change: an I2C interrupt whose SMBus status
reads 0 now re-enables INTx too (15.9: "anything else re-enables INTx"), where it had left INTx disabled. The unit is not complete:
the unticked items below are implementable from the document and still missing. K7 also needs the reply layouts of pcode commands
0x25, 0x7C and 0x7D, which the document does not give (gap "Thermal and monitoring").

Rework after the review, pass 1: C1, C2, D6 and E5 are done. `IntelXe2Device` runs 7.1 steps 1 to 22 with an undo for every step
(survivability at step 5, `GU_CNTL` bit 7, identification, GGTT with its scratch page, flat CCS and memory probes, the GTs, `FUSE2`
bit 2); `IntelXe2Gt` runs 7.1 step 11 and 7.2 steps 1 to 20 for one GT, the restart sequence after a reset or resume, and owns the
GT's `UcGuc` as its `IUcGucOwner` (ADS engines and register lists, golden sizes, the GuC's hardware configuration for the steering
targets, the GT reset of 15.4 steps 1 to 4 and step 5's reload, event routing, a worker for the GuC's reset, log and GSC requests,
wedging); `IntelXe2Tlb` sends the requests of 9.4 through each GT's GuC with tickets and waits, and is the GGTT's GuC-TLB path;
`IntelXe2UcGgtt` and `IntelXe2UcForcewake` give the GuC library its memory and wells. The jobs the GT needs from submission (golden
images, the migration context, re-registration) go through `IXe2GtClient`, which the submission backend (F9) will implement. The unit
check passes (33 sources, 0 warnings on both architectures, 25 tests).

Rework after the review, pass 2: E12, G2, G3 and G4 are done. `IntelXe2Migrate` builds the private migration VM of 9.8 (local memory
identity-mapped at 256 GiB, 48 reserved level-0 tables that `IntelXe2PageTable::reserve_tables` pins, the tables mapped into the VM
themselves, a zeroed CCS source) and the two batches of one migration job (window entries in `MI_STORE_DATA_IMM` of at most 0x1FE
qwords, then `MEM_COPY`, `MEM_SET` and the CCS save, restore and clear of 10.7); the test runs the update batch through a command-streamer
model over the walker model. `IntelXe2Surface` lays surfaces out as 11.1 does (tiling and alignment tables, the Tile4 and Tile64
swizzles and the mip-tail table generated by `generate_surface_tables.py`, the mip-tail start rules, placement, QPitch, the
surface-state fields, the multisample layouts, HiZ and MCS); `IntelXe2RenderState` has `RESOURCE_BARRIER` with Mesa's rules and
workaround 18037648410, the URB limits, the prefetch padding and the VRT register blocks. The unit check passes (36 sources, 0
warnings on both architectures, 28 tests).

Rework after the review, pass 3: K1 is done. `IntelXe2GtFrequency` is the frequency control of one GT over the GuC's SLPC (through
`IXe2Slpc`, implemented over IntelUc's `UcSlpc` by `IntelXe2UcSlpc`): after every GuC load (init, reset, resume) it reads the
capabilities, sends the ring-frequency table on the primary GT, checks the start-up rules of 15.1 on SLPC's limits (maximum and minimum
at most RP0, the 1200 MHz floor) and puts back the user's limits; `set_limits` with the range, floor and order rules; the GGTT-restore
caps of workaround 22019338487 per GT; and the TD-flush cap of 9.7 as `IXe2FrequencyCap`, with the wait for the actual frequency. The
limits in force are computed from the user's limits and the active caps, so caps nest and a change during a cap is applied when it
ends. `IntelXe2Gt` starts it after each GuC load and stops it whenever the GuC stops; the device passes its pcode mailbox to the GTs.
The defect list the reviewer left (build/hosttmp/wave2c-defects.json) still named C1, C2, D6, E5 and E12, which rework passes 1 and 2
had already done; the unit check confirms them. The unit check passes (37 sources, 0 warnings on both architectures, 29 tests).

Rework after the review, pass 4: G1 is done, with the context-start parts of G5 and the Mesa workaround table (part of L2).
`IntelXe2ContextStart` writes the state of 11.2 per engine class and generation from the generated packet layouts (whole or nothing),
`STATE_SYSTEM_MEM_FENCE_ADDRESS` and `MI_MEM_FENCE`; `generate_mesa_workarounds.py` turns the companion's Mesa table into
`IntelXe2MesaWorkaroundTables.hpp`, read with Mesa's stepping of 1.6. The unit check passes (39 sources, 0 warnings on both
architectures, 30 tests).

Implementation pass 3 of the second series: J6, J7 and F8 are done. `IntelXe2Soc` has the SoC remapper (both fields of
`SG_REMAP_INDEX1` by read-modify-write under one lock, per platform), Battlemage PMT telemetry (the two capability headers, the GUID
decode, the index and window offset of every record and capability, the read under the PMT lock that is refused while runtime
suspended, the power unit's counters), the Crescent Island device UID with its text form, and the MERT errors and the shared LMTT
invalidation (finished by the interrupt, 250 ms). `IntelXe2Memirq` puts the memory-based interrupt pages of 14.6 on IntelUc's
`UcMemirq`: page counts, every engine's source with and without MSI-X, the context-image pointers (written by `IntelXe2Context`), the
enable mask, the GuC slots and their registration, and the handler. F8's family parts (descriptor priority, queue timestamp, queue
drain, the read-only whitelist, the GuC key) were already written and tested with F3, F6 and L1; registering a group and syncing its
queue list are IntelUc's `UcSubmission` actions, sent by F9's backend. The unit check passes (41 sources, 0 warnings on both
architectures, 32 tests).

Implementation pass 6 of the second series: J5 is done. `IntelXe2Ras` publishes the RAS counters of 14.5.5 through both backends
(the driver's own counters on a tree-reporting part, the system controller's on Crescent Island) with the drm-ras attribute layouts,
the threshold-crossed events and gpu_health, and carries out the Crescent Island path of 14.5.6 (recovery policy, upstream-port AER,
the PCIe error handlers, page offlining). `WedgeRecovery` gained the cold-reset and no-recovery forms. The unit check passes (43
sources, 0 warnings on both architectures, 34 tests).

Wave 2 implementation pass 1: the GuC submission backend (`IntelXe2Submission`, the core of F9) and F4 are done. Exec queues are
contexts in GGTT memory registered with each GT's GuC through IntelUc's `UcSubmission` at their first job, with the descriptor of the
status page, the image from the class's golden image (or the skeleton), the workaround batch, the sequence buffer and the first ring
content with the start-of-context state of 11.2 (G1 is now emitted into contexts). Jobs are written into the ring in the forms of 10.6,
the tail into the image, and SCHED_CONTEXT sent; completion is read from the sequence buffer on the user interrupt or by polling. The
backend implements `IXe2GtClient`: golden images per class during the GuC's first load (default-image job, switch-out by a second
context, copy into the ADS), the migration queue on the first copy engine, the driver's 5 s job timeout and the GuC's reset and CAT
notifications (ban, preempting disable, failed jobs, deregistration, memory released at its completion), kill, GT reset with
resubmission from the oldest unfinished job, wedging. `IntelXe2Vram`, the device-memory allocator, is the `IXe2VramReserver` of page
offlining. The unit check passes (45 sources, 0 warnings on both architectures, 36 tests).

Wave 2 implementation pass 2: K4 and M2 are done, and most of M1. `IntelXe2Stack` joins the device with the submission backend: it is
the GTs' `IXe2GtClient` and builds the backend at a GT's first call (the primary GT's golden recording inside probe()), telling it
each GT's fused engines, indirect ring state and preemption mode as that GT comes up (`IntelXe2Submission::set_gt_config`); it is the
backend's `IXe2SubmissionHost` (CT channel, GuC interface version, WOPCM floor, workaround target) and turns `request_gt_reset` into
`IntelXe2Gt::request_reset` on the GT's worker (K4); it builds each GT's migration VM before its create_migration (9.8), routes engine
interrupts to the backend, and tells a lost power state from the GGTT (`state_lost`). `IntelXe2Instance` and
`IntelXe2Registration.cpp` are the PCI side of 7.1 steps 1 to 3 (the 1.2 matches, BAR sizing, decoding and bus mastering, BAR 0
through `driver_register_space`, one MSI vector on x86-64) with `probe()`. IntelXe2StackTest runs the whole bring-up with the real
backend recording the golden images of all five classes through the engine model, jobs on both GTs, a requested GT reset, suspend and
resume, a lost power state, and context-memory exhaustion at every seventh allocation; IntelXe2InstanceTest drives the registry and
host with a PCI model. The device now calls `IXe2GtClient::release_memory` after its GTs are down and before it drops the GGTT and
its own `IntelXe2UcGgtt`, so the backend's context memory is given back while that memory manager still exists. The unit check passes
(48 sources, 0 warnings on both architectures, 38 tests).

Wave 2 implementation pass 3: the backend has multi-queue groups and parallel queues, so only `IIntelMemXeBackend` is left of F9.
A parallel queue (`Xe2QueueDesc::width` 2 to 10, video decode and enhancement only, 1.5) is a parent and width - 1 children on the
next logical instances, each with its own context buffer and ring, registered once with REGISTER_CONTEXT_MULTI_LRC; each job is one
work item in the parent's work queue (IntelUc's `UcWorkQueue`) with every ring tail, and the contexts meet at the semaphores of the
parent's parallel scratch area (`emit_parallel_job`, IntelXe2Jobs.hpp; the protocol is the unit's own, see the gaps). A multi-queue
group (Xe3P copy and compute, 10.8) is a primary, registered with REGISTER_CONTEXT_MULTI_QUEUE and its context group page, and up to
63 secondaries that join it by `Xe2QueueDesc::group_primary` (same GT, class, placement and VM): each secondary's entry (descriptor
with its priority in bits 10:9) is written into the page and synced with MULTI_QUEUE_CONTEXT_CGP_SYNC before its first scheduling,
which names the primary; removing a secondary clears its entry and syncs; a secondary's job timeout, a CGP error or a failed sync
bans the whole group (`Xe2BanCause::GroupGone` for the members); a GT reset registers the primary again and syncs every entry.
`set_group_priority` changes a position's priority. The engine model runs work items, groups and blocking `MI_SEMAPHORE_WAIT`s.
The unit check passes (48 sources, 0 warnings on both architectures, 38 tests).

Wave 2 implementation pass 4: `IntelXe2XeBackend` is IntelMem's `IIntelMemXeBackend` over `IntelXe2Submission`, `IntelXe2PageTable`
and `IntelXe2Vram` (IntelXe2XeBackend.hpp/.cpp). Objects live in system memory (zeroed DMA chunks of up to 2 MiB, mapped with 2 MiB
pages where aligned) or in local memory (power-of-two `IntelXe2Vram` blocks cleared by the GPU: clear jobs of the migration queue
built in the new batch slots of `IntelXe2Migrate`, the clear a dependency of every bind of the object); placement tries local memory
first, then system memory; a full region gives back purgeable unmapped objects; deferred backing takes memory at the first map or
prefetch. VMs own an `IntelXe2PageTable` (scratch or faulting empty entries) and an ASID; fault mode is refused. Binds check
everything that can fail (objects, memory, userptr pins through `IXe2UserProcesses`) before touching the page tables, keep per-VM
records, cut records on unmaps (a cut 2 MiB page: the record is unmapped whole and its outer parts mapped again), invalidate the
TLB range through `IXe2VmTlb` (`Xe2GucVmTlb` over `IntelXe2Tlb`) before the removed memory may go, and undo a failed job from a
snapshot of the records it reached (the VM is banned only if putting them back fails). Exec queues map onto `Xe2QueueDesc`; jobs and
binds run in order per queue lane, wait for their fences, defer when the ring is full, and an unmap waits for the exec jobs submitted
before it (not in long-running mode, where the queue has no job timeout either: `Xe2QueueDesc::long_running`). Request fences are
signalled from the new `IXe2JobListener` of `IntelXe2Submission`; user fences of binds and of `user_fence_after` are written into the
process, those of exec jobs by the GPU; madvise's `invalidate_range` zaps whole records, which are mapped again at the next exec;
`repin_userptrs` pins changed ranges again. IntelXe2XeBackendTest checks it against the GuC and engine models, the page walker and a
process model, through `IntelMemXeFile`'s ioctls too, with memory failing at every allocation of a cutting bind and four threads.
The unit check passes (49 sources, 0 warnings on both architectures, 39 tests).

Wave 2 implementation pass 5: G5 is done. `generate_structures.py` turns the Structures companion into `IntelXe2StructureTables.hpp`
(59 Xe2 structures and 19 enumerations, the 4 + 2 of Xe3 and 6 + 2 of Xe3P that differ, the Xe2 and Xe3 ray-tracing structures).
`IntelXe2Xe3State` writes the state of 11.3 and 11.4 from the packet and structure tables, whole or nothing: `3DSTATE_COARSE_PIXEL`,
the five `_2` state pointers, `3DSTATE_URB_MEMORY`, `MI_SEMAPHORE_WAIT_64`, `COMPUTE_WALKER_2` and `EXECUTE_INDIRECT_DISPATCH_2` with
`COMPUTE_WALKER_BODY_2`, `INTERFACE_DESCRIPTOR_DATA_2` and `POSTSYNC_DATA_2`, the shared-local-memory, preferred-size, barrier and
dispatch-size encodings of each generation, `3DSTATE_PUSH_CONSTANT_ALLOC_*`, `SAMPLER_STATE` per generation and
`SAMPLER_STATE_EXTENDED`, `BLEND_STATE_ENTRY` per generation, `RT_DISPATCH_GLOBALS` in both layouts, `3DSTATE_3D_MODE` (masked fields
and the Xe3P KSP1 bit), `3DSTATE_TBIMR_TILE_PASS_INFO` (Xe3P poly triggers) and the dispatch changes of the redefined shader states
(mesh/task SIMD8 gone on Xe3, VS SIMD32 on Xe3P); `IntelXe2RenderState` gained the Xe3P register count of `3DSTATE_PS`'s second
kernel (`ShaderState::PsKsp1`). IntelXe2Xe3StateTest checks hand-computed dwords, every short buffer and every refusal. The unit check
passes (50 sources, 0 warnings on both architectures, 40 tests).

Wave 2 implementation pass 6: L2 is done (every 16.1 and 16.2 identifier checked against where its section carries it out), and
more of M1. `IntelXe2Services` (IntelXe2Services.hpp/.cpp) is the SoC-level part of 7.1 steps 17 and 21 on top of a probed device:
the remapper, PMT, device UID and MERT, the flash, the I2C controller (interrupt reset, the master with the clock counts the firmware
left, the interrupt enable; no counts or no DesignWare controller leave the bus off) and one worker that runs the runtime-survivability
request of a CSC error, the MERT wedge and the AMC alert (until now `IntelXe2Survivability::process_pending` was never called). The
stack makes it after probe(), routes GFX_MSTR_IRQ bits 12 and 13 to it, suspends it after the GTs and resumes it before them (15.3),
and makes the local-memory allocator of a running discrete part. `nvm_options` reads only the platform now, so the flash can be offered
in boot survivability with FDO mode. The PCI command bits moved to IntelXe2Platform.hpp (they were defined twice). The unit check
passes (51 sources, 0 warnings on both architectures, 41 tests).

Independent review after wave 2 pass 6: the unit check (`--clean`) passes. More than 60 register offsets, fields, constants and
sequence steps of 6.2, 6.5, 9.2, 9.7, 14.1 to 14.4, 14.5.2, 15.1, 15.2, 15.4 and 15.5 were compared with the code and agree. No file
outside the unit's folder, its `IntelXe2` tests and fakes, and this status file has been changed. Every threaded test of the unit was
built with `-fsanitize=thread` (by hand, in `build/hosttmp/xe2-tsan/review`). Two races were found and fixed:
`IntelXe2Submission` read a GT's `Optional<UcSubmission>` and its `stopped` flag without `mutex_` from the worker (`process()`,
`poll()`), the GuC event paths and the kick path, while `ensure_submission` emplaced it under `mutex_`. An object whose `init` failed
could be seen in the short time before it was reset. Those paths now test an atomic `ready` flag, set only after a successful `init`,
and `stopped` is read and written atomically. `FakeIntelXe2Engine` now reads and writes aligned dwords atomically, as the driver's
`UcSharedDwords` does. After the fixes all 41 tests pass under ThreadSanitizer, including IntelXe2XeBackendTest and
IntelXe2SubmissionTest, which had not been run under it before. The unit is still not complete: G6, H1, I1 to I3, K3, K7, M1 and M3 to
M5 are unticked, and the document describes them. One correction to the gap "Thermal and monitoring": the Registers companion does
give the layout of power-setup sub-commands 4 and 5 (`POWER_SETUP_I1_WATTS` bit 31, `POWER_SETUP_I1_SHIFT` 6, data bits 15:0). It does
not say what the value means, and it gives no layouts for the package and PSYS power limits (sub-commands 6 to 9), the thermal reads
(0x25) or the fused P0/Pn of 0x6E.

Wave 2 implementation pass 1 (third series), on the review's defect list: M4's `shader_backend()` (new `IntelXe2ShaderBackend`, the
EuIsa backend made from the identity once the stack runs), K3's resume after a power loss (GGTT entry copies and their restore, the
pcode wait, C6 taken back, then the GT restart), suspend-time eviction of local memory and runtime suspend in the stack, and F9's
memory moves between regions (prefetch, eviction under pressure, suspend eviction and restore, with the flat-CCS save, restore and
clear). Still open from the list: G6, H1/M3, I1 to I3, the rest of M1, M5, K7, N1's models for those, F9's decompression, hang
replay and fault mode, and K3's host hook and CPU mapping revocation (request R10).

Wave 2 implementation pass 2 (third series): I3 is done. `IntelXe2Oa` (IntelXe2Oa.hpp/.cpp) has the OA units of each part (OAG and,
on Crescent Island, MERT OA on the primary GT; OAM SAG, SCMI 0 and on discrete parts SCMI 1 on the media GT, numbered across the
device) with their register blocks and the engines 13.2.1 attaches to each, the eleven report formats with their user-interface
values and control encodings, the buffer size field (OA_DEBUG bit 12 above 16 MiB), the overrun-mode ring of OAG sampling streams,
the period, the configuration whitelist of 13.2.5 with workaround 14026779378, the configuration batch (LRIs of at most 126 registers),
the report header and counter layouts of 13.2.2, and streams: open (steps 1 to 9, every well of the GT held, everything undone on
failure), enable and disable (the 50 ms wait for bit 0), reconfigure, the reading algorithm (partial and unlanded reports, wrapping
reports of a 192-byte format, id and timestamp or whole-report clearing, the head write, OASTATUS bits cleared and gathered), close;
the OAR and OAC context counters of 13.2.4 on the stream's queue; MERT OA with 14026746987 and 14026633728
(`oa_buffer_in_local_memory`). Batches run through `IXe2OaBatchRunner` (implementing it over `IntelXe2Submission` and offering the
streams through the observation ioctl is M5). `generate_oa_configs.py` turns the OaConfigs and OaIgt companions into
`IntelXe2OaConfigTables.hpp` (50 metric sets, 5901 writes); IntelXe2OaTest checks that every one passes the whitelist on its platform.
IntelXe2OaTest also runs under ThreadSanitizer (built by hand in `build/hosttmp/xe2-tsan/oa`). The unit check passes (53 sources, 0
warnings on both architectures, 43 tests).

Wave 2 implementation pass 3 (third series): G6's device. `IntelXe2RenderQueue` (IntelXe2RenderQueue.hpp/.cpp) is the 3D device's
memory and batches over the xe backend as a kernel client (no process side): a VM with the scratch page, a render exec queue on the
primary GT, system-memory objects bound with the write-back PAT index at 64 KiB / 2 MiB aligned addresses from 4 GiB, the CPU's view
of them through the new `IntelXe2XeBackend::kernel_chunks` (the DMA chunks of a kernel object in system memory, refused for local,
purgeable or multi-placement objects), and batches: the commands and MI_BATCH_BUFFER_END copied into a batch object with the 4096
bytes of prefetch padding (11.6) mapped behind it, submitted, and waited for by polling; a banned or dropped queue is replaced before
the next batch, and a job that does not end in the queue's time is killed. `IntelXe2GraphicsDevice` (IntelXe2GraphicsDevice.hpp/.cpp)
is the `IGraphicsDevice` over it with the EU shader back end: buffers, Tile4 colour (B8G8R8A8 / R8G8B8A8) and D32 images through
`IntelXe2Surface`, TGSI modules (SIMD16 vertex kernels, SIMD16 or SIMD32 pixel kernels), pipelines linked by semantic, command
buffers replayed into batches (the start-of-batch state: the flushes, STATE_BASE_ADDRESS, the binding table pool, the push-constant and
URB splits, the disabled stages; per draw the surfaces, samplers, viewport, scissor, blend and constants in the heap and every
packet, with the Xe3 register blocks), clears as a RECTLIST draw, a draw that does not fit starting the next batch. The packet writer
of IntelXe2Xe3State is now the shared `Xe2Packer` (IntelXe2Packer.hpp). Tested in IntelXe2RenderQueueTest and
IntelXe2GraphicsDeviceTest against the new 3D pipeline model `tests/FakeIntelXe2Render3d.hpp` behind the real queue, backend and
submission (`tests/FakeIntelXe2XeRig.hpp`). What G6 still lacks: the instance offering `graphics_device()`, which needs the kernel's
xe backend (with `Xe2GucVmTlb`, the stack's migration VM and local memory, set as the stack's local-memory client) created in
`IntelXe2Instance::start` and torn down in `release`; and on AArch64 the device is not built at all (request R11).

Wave 2 implementation pass 4 (third series): G6 and M4 are done (on AArch64 the 3D device waits for request R11, the only open part).
`IntelXe2Stack` now makes the kernel's xe backend once the device runs (`make_xe_backend`: `IntelXe2XeBackend` over the submission
backend, `Xe2GucVmTlb` over the device's `IntelXe2Tlb`, the local-memory allocator and the primary GT's migration VM, which now gets
`Xe2StackOptions::migrate_batch_slots` batch slots for the backend's clear and move jobs), sets it as the local-memory client of 15.3
unless the owner set another, starts its worker (or polls it from `poll()`), and destroys it in `drop_backend`, which the device calls
with the GTs down, before the submission backend. On a small-BAR part (9.1) local memory is split at the BAR into a CPU-visible
allocator for objects that need visible memory and one for the rest (`visible_vram()`). The backend's destructor now kills the exec
queues still alive in the submission backend, so no context outlives the page tables it frees. `IntelXe2Graphics`
(IntelXe2Graphics.hpp/.cpp, x86-64) makes the render queue and `IntelXe2GraphicsDevice` together over a backend (the write-back PAT
index of the version, none for a part without a render engine or compiler) and gives them back together; `IntelXe2Instance` attaches
it at the end of `start()`, offers it as `graphics_device()`, keeps it across suspend and resume (system-memory objects, contexts
registered again by the submission backend) and detaches it first in `release()`; `graphics_status()` says why there is none.
IntelXe2StackTest checks the backend's creation, the client, the batch slots, a render queue's batches before and after a power loss,
the option that leaves it out, a client set before start, and nothing left after every failed start; IntelXe2GraphicsDeviceTest checks
`IntelXe2Graphics` (a triangle drawn through it twice with every allocation given back, the Crescent Island refusal, memory failing at
every allocation of `attach`). The unit check passes (56 sources, 0 warnings on both architectures, 45 tests).

Wave 2 implementation pass 5 (third series): the graphics side of H1 and EU stall sampling in the stack (part of M1).
`IntelXe2Scanout` (IntelXe2Scanout.hpp/.cpp) carries out 12 and 12.1: the DRM modifiers of the family and the display unit's modifier
for each (linear, X below display version 30, Tile4, Intel modifier 16 on integrated parts from display 20, 17 on discrete parts from
display 14; none on Crescent Island), the twelve RGB formats a compressed plane takes, the framebuffer rules (GGTT below 4 GiB, no
Tile64 or HiZ, whole tiles, the compressed pitch of four Tile4 tiles, 16 KiB alignment for a compressed plane, Battlemage's local
memory in contiguous 64 KiB units with a size that is a multiple of 64 KiB, a render PAT index whose compression matches the
modifier), the scanout PAT indices 6 and 11, the plane state handed to the display unit (`intel_display_skl::PlaneState`, flat CCS:
no aux surface, no clear colour), the 9.7 flush before a flip of a framebuffer rendered through the transient display policy, and
the console framebuffer placement with the Lunar Lake display variant of 22019338487. IntelXe2ScanoutTest checks every rule and
refusal, bit flips of the description, the flush against the register model on both Battlemage forms and Lunar Lake, and hands the
plane state to the display unit's own check_plane and plane_regs (PLANE_CTL Tile4 with render decompression). Three points where
the display unit disagrees with 12.1 are printed by the test and are request R12. The display device itself still cannot be built:
the display unit is x86-64 only and this unit also builds for AArch64 (R12). `IntelXe2Stack` now makes `IntelXe2EuStall` on the
primary GT of a running part with Xe-cores (`eu_stall()`), closes an open stream at every suspend and runtime suspend (counted) and
drops it before the device's removal; IntelXe2StackTest opens a stream on its eight-Xe-core Lunar Lake, sees it closed by the
suspend, opens it again and sees the power-loss suspend close it. The unit check passes (57 sources, 0 warnings on both
architectures, 46 tests).

Wave 2 implementation pass 6 (third series): the first coherent part of M5. `IntelXe2XeFacts` (IntelXe2XeFacts.hpp/.cpp) fills
IntelMem's `XeDeviceFacts` and `XeDeviceConfig` from what the unit found (17): the config query (device ID, revision, local memory,
4 KiB alignment, the VA width of 1.5, the low-latency, no-compression, state-cache and purgeable flags the backend carries out; no
CPU-address mirror), the engines of both GTs (fused, compute engines only as CCS mode exposes them, gsccs0 never; numbered per class
and GT the way IntelXe2Submission numbers logical instances), system memory and a discrete part's usable local memory with its
CPU-visible part, the GT list (reference clocks, IP versions and steppings from GMD_ID), the topology masks (geometry and compute
Xe-cores, the L3 banks of 7.4 per version, SIMD16 EUs), the GuC's hwconfig table and submission version, OA units with their attached
engines, capabilities and timestamp frequency, and EU stall (the last two only when the observation ioctl is offered); PXP and HuC
answer ENODEV. The configuration: no fault-mode VMs, decompression only with flat CCS left on, multi-queue on the IPs that have it and
only with GuC submission, parallel queues on the video classes, the 1 ms timeslice. `IntelXe2Stack::xe_facts_inputs` gathers the inputs
from a running device. `IntelXe2Submission::create_kernel_queue` makes a kernel-priority queue that runs GGTT batches, and
`IntelXe2OaRunner` (IntelXe2OaRunner.hpp/.cpp) is `IXe2OaBatchRunner` over it: one kernel queue per engine on exactly that engine, the
batch in a GGTT block that grows in 4 KiB steps, the 15.4 job timeout, a banned queue replaced, the block of a failed batch retired
until release; a batch for a user exec queue is refused (13.2.4 needs it on that context, from its VM). Tested in IntelXe2XeFactsTest
(Lunar Lake, Battlemage with a small BAR, Panther Lake's 32-bank nodes, Crescent Island, CCS mode, every refusal, 400 random fuse sets
read back through IntelMem's real DEVICE_QUERY) and IntelXe2StackTest (the facts of the running rig, then IntelMem's GEM_CREATE,
VM_CREATE, VM_BIND, EXEC_QUEUE_CREATE and EXEC over the stack's xe backend with them, the batch reaching vcs1's GT; the runner's LRI
batches carried out by the engine models on rcs0 and vcs1, a batch longer than a page, four threads sharing it, the refusals, and an
IntelXe2Oa OAG stream opened and closed on the stack with its configuration run through the runner). The unit check passes (59
sources, 0 warnings on both architectures, 47 tests). Still open: I1/I2 (video), H1/M3 (R12), the rest of M5, F9, K3 (R10) and M1, N1's
models for those; K7 is an open gap of the document.

Independent review after implementation pass 6 (third series): the unit check (`--clean`) passes (59 sources, 0 warnings on both
architectures, 47 tests), and IntelXe2StackTest, with the OA runner's four threads, also passes under `-fsanitize=thread`
(`build/hosttmp/xe2-tsan/review7`). Over 60 offsets, fields and constants of 6.1 to 6.5, 7.3 to 7.6, 9.2, 14.1 to 14.4 and the
Registers companion were compared with the code and agree. Changes: `[[nodiscard]]` on `serialize_local_memory_writes`, both
`start_worker`s, `apply_compressed_one_way_coherency`, `Xe2ReclaimPool::allocate` and `IntelXe2Vram::find_free` (the two test calls
that ignored `start_worker` now check it); `static_assert`s for the IntelMem fact arrays `IntelXe2XeFacts` fills by index; the
integration requests rewritten in the contract's File/Change/Why/Without it form; the gap "Thermal and monitoring" now names the
MMIO sensor registers of the Registers companion and why they are not read; the test and generator lists of "How to check" are
complete. Not complete: I1 and I2 (video engines, HuC, media power wells, the 13.1 codec sequences, `video_codec()`) are
implementable from the document and its Video companions and not started; the rest of M5 (the observation ioctl, user-queue OA
batches), F9 (bind-time decompression, hang replay, fault mode), M1's Memirq/Ras/PciRecovery wiring and N1's models for those remain;
H1/M3 wait for R12, K3's host hook for R10.

## Checklist

In bring-up order. Section numbers are those of Xe2Xe3.md. An item is ticked only when the document's behaviour is implemented in full,
covered by a host test (exact register sequences, every timeout, all-ones devices, failure paths, truncation and bit flips for parsers)
and listed in `Driver.unit`.

### A. Identification (1, 3.1, 4, 5)

- [x] A1 `generate_registers.py`: `IntelXe2Registers.hpp` from Xe2Xe3.Registers.md (every plain, engine-relative and indexed register
      with its fields and named values, the constants; complex macro forms reported and skipped).
- [x] A2 Platforms and PCI IDs (1.2): every device ID with its platform and subplatform (Battlemage G21), the class rule (VGA class,
      Crescent Island by ID alone), the IDs bound only when forced (Crescent Island, Nova Lake P), Mesa's extra 0xE215 refused.
- [x] A3 Per-platform properties (1.5) and Mesa's view (1.6: `verx10`, ray tracing per device ID, prefetch padding, shared-local-memory
      limits, compute work-group thread limit, shader-compiler stepping from the PCI revision).
- [x] A4 IP versions (1.3): `GMD_ID` of both GTs decoded, the graphics and media version tables with names and features (indirect ring
      state, uncorrectable-error reporting, multi-queue, no render engine, no access counters, eight copy engines), steppings, the Nova
      Lake P platform stepping from the PCI revision, the display `GMD_ID` at 0x510A0, the Xe2 base features (1.4).
- [x] A5 Engines (3.1): the engine table (class, instance, MMIO base, GT, forcewake domain), the class numbers for hardware, GuC and the
      user interface, the IP's engine list per version (bcs0 and bcs8 only before 35, no rcs0 on 35.11).
- [x] A6 The `IntelMemDevice` for the wave 1 units (platform, versions, revision).

### B. Register access (6)

- [x] B1 Plain access (6.1): the media GT displacement, the 64-bit read rule (upper, lower, upper; at most 5 tries), the back-off poll
      (10 us doubling, capped at 100 ms and at the time left, one last read), the atomic poll, workaround 15015404425 (four dummy writes of
      0 to 0x130030 before every read on Lunar Lake and on Panther Lake below media B0).
- [x] B2 Forcewake (6.2) through `IntelMemForcewake`: the Xe2 request/acknowledge pairs of both GTs, wake with the 50 ms timeout,
      release, reference counts, all-ones means dead; the domain of each engine.
- [x] B3 Steering (6.3): range tables for 20.xx/30.xx, 35.10, 35.11 and the media GT checked against `IntelMemMcr`'s tables (or own
      tables where they differ), the semaphore protocol (10 us, proceed on timeout), steered read, multicast and unicast write, the
      multicast resting state; `CS_MMIO_GROUP_INSTANCE_SELECT` encoding. (The steering *targets* are done in C4.)
- [x] B4 Saved register lists (6.4): GT, engine and context lists of (register, clear, set, read-back mask), applied as masked writes or
      read-modify-write through steering, re-applied after reset and resume; whitelist slots of `RING_FORCE_TO_NONPRIV(i)` (access mode in
      bits 29:28, range bits, unused slots = `RING_NOPID`).
- [x] B5 Pcode mailbox (6.5): busy check, data words, command word, 10 ms default wait, the error codes, the request-and-wait loop (1 ms
      tries, 10 us doubling pause, 3 ms base, the 50 ms busy-wait retry), the discrete ready wait (0x7E, 180 s), `PCODE_SCRATCH(0)`
      decode (boot status, breadcrumb version, FDO mode, history/overflow/auxiliary flags; 15.6), `BMG_PCIE_CAP`.

### C. Initialization (7)

- [x] C1 Device bring-up order (7.1 steps 1 to 22) as an orchestrator with an undo for each step; discrete pcode wait and survivability
      decision (step 5), `GU_CNTL` bit 7 (step 6), pre-production detection (`FUSE2` bit 2, step 22). (`IntelXe2Device`; enabling the
      PCI function, mapping the BARs and installing the interrupt line are M1's, the display probe of step 8 H1's, the memory managers
      of step 16 F9's, the SoC remapper and system controller of step 17 J5/J7's, the optional parts of step 21 M1's: see the gaps.)
- [x] C2 GT initialisation (7.2 steps 1 to 20) and the restart sequence after a reset or a resume that lost state. (`IntelXe2Gt`;
      steps 17 and 19 call the submission backend through `IXe2GtClient`; step 16 does not apply without page faults.)
- [x] C3 Clocks (7.3): `RPM_CONFIG0` crystal and shift, the reference clock in Hz, the timestamp base per crystal (integer units),
      invalid codes.
- [x] C4 Topology (7.4): Xe-core masks per version (three or four words), EU mask, L3 bank mask per version (20, 30, 35; none on the
      media GT of 30+), engines from the fuses (vcs, vecs, ccs, bcs1 to bcs8 from 35, rcs0, gsccs0), and the steering targets of 6.3
      (Xe-core, L3 bank, node, SQIDI/PSMI, GPMXMT, instance 0, GAM1) with n from the GuC table or 4.
- [x] C5 Engine defaults (7.5): `RING_CMD_CCTL` MOCS overrides, `RING_HWSTAM`, `GFX_MODE` (bit 3, bit 13 with MSI-X), `CSFE_CHICKEN1`
      from 20.01, `RCU_MODE` once; timing defaults; the idle-delay adjustment of workarounds 16023105232 and 14025941587.
- [x] C6 Compute slice assignment (7.6): `CCS_MODE` from the fused compute engines and k, the divisibility rule, `RCU_MODE` fixed slice
      mode before 35.
- [x] C7 The GT steps tied to workarounds (7.2 steps 4, 5, 9, 10): 16023588340 (`CG_DIS_CNTLBUS`, `XEHPC_L3CLOS_MASK(3)`, cleared at
      unload and suspend), one-way coherency for compressed pages (30+ with flat CCS), `XEHP_FUSE4` bit 20 (thread-group preemption),
      14026539277 (`L2COMPUTESIDECTRL`). (`XEHP_FUSE4` bit 20 is decoded by C4's topology; the steps run from C2's sequence.)

### D. Firmware (8)

- [x] D1 Firmware files and minimum versions per platform (8.1), the same GuC image on both GTs, HuC and GSC on the media GT.
      (`uc_platform()` fills IntelUc's UcPlatform per GT; `firmware_files()`, `check_guc_release()`; the test checks IntelUc's
      candidates for every platform and GT against the table.)
- [x] D2 The GuC workaround KLVs of 8.2 and the multi-queue feature key, from the IP versions and the GuC version (against `IntelUc`'s
      KLV builder; the predicates are this unit's), workaround 16023683509. (The 8.2 table is written out in the test and compared
      with IntelUc's list for every graphics and media IP, four steppings each, nine GuC releases, PSMI and multi-queue on and off, both
      GTs: over 10000 combinations, no difference; the boot-parameter forms of 16023683509 and of multi-queue below 70.66 likewise.)
- [x] D3 GuC reset with workaround 14025883347 (8.3): quiesce, then `GDRST` bit 3 with the 5 ms poll. (IntelUc's `UcLoader::reset_guc`
      on `IntelXe2GtRegisters`, the per-GT view; tested on both GTs of every platform against the GuC model: order, skips, both
      logged-only time-outs, the `GDRST` time-out, a dead device.)
- [x] D4 GSC firmware load with all primary-GT wells held (workaround 14018094691, 8.4). (`IntelXe2GscLoadHold`.)
- [x] D5 Battlemage late binding (8.5): fan count from pcode (0x7D/4), the file name, the 4 KiB limit, the `$FPT`/`$CPD`/manifest version
      parse (through `IntelUcLateBind` where it already parses), the MEI framing v1/v2 (8.5.1) behind `IUcLateBindMei`.
      (`IntelXe2LateBind`: the pcode adapter, the capability word, the suspend wait and the D3cold re-push. The MEI client itself is
      integration request R1.)
- [x] D6 One `UcGuc` per GT with this unit's `IUcGucOwner` (engine discovery, golden sizes, the ADS register lists, GT reset, context
      re-registration, event routing). (`IntelXe2Gt`; re-registration and submission events are handed to `IXe2GtClient`, the GSC load
      waits for `attach_gsc()` from the GSC engine's owner.)

### E. Memory (9)

- [x] E1 Local memory (9.1): `SG_TILE_ADDR_RANGE(t)`, the flat-CCS base from `XE2_FLAT_CCS_BASE_RANGE_LOWER/UPPER` times the node count,
      rounded to 4 KiB, the `GSMBASE` check (a violation is a firmware error here), the usable size without flat CCS, small BAR.
- [x] E2 Stolen memory (9.1): WOPCM size codes, discrete DSM (`DSMBASE`, tile size, 1 MiB rounding, BAR 2 reach), integrated (`GGC` GTT
      code 3 and size codes, DSM at 8 MiB, usable size, workaround 14019821291 with `GSCPSMI_BASE`, BAR 2 fit).
- [x] E3 GGTT (9.2): entry encoding (present, device memory, VF, address, PAT bits 52/53, PAT 0 to 3 only), BAR 0 + 8 MiB, usable range
      WOPCM to 0xFEE00000, scratch fill with write-back PAT, invalidation (`VF_CAP_REG`, then GuC TLB or `PVC_GUC_TLB_INV_DESC1/0`),
      workaround 22019338487 (dummy `GMD_ID` write every 1100 / 63 entries).
- [x] E4 Per-process page tables (9.3): the leaf and table entry formats, five levels, huge pages, 64 KiB groups and compact tables,
      null entries and scratch tables. (Built on the unit's own walker, not a `PageTableBuilder` format: see the open gaps.)
- [x] E5 TLB invalidation requests (9.4): the operation word, the GuC-TLB, full and range forms, range normalisation (power of two,
      alignment, the 16 MiB rule), the "no sequence number" value, context-based invalidation rules. (`IntelXe2Tlb` over IntelUc's
      `UcTlbInvalidator` on each GT's CT channel, with the page-reclaim pair of 9.4.1; it is the GGTT's `IXe2GucTlb`.)
- [x] E6 Page-reclaim list (9.4.1, Nova Lake P): entry encoding, the 511 limit, the abandon rules, the 1 MiB pool. (Sending the list
      with `PAGE_RECLAMATION` is a GuC action and goes with E5/F9.)
- [x] E7 Cached page tables (9.4.2) and workaround 16029380221.
- [x] E8 Access-counter descriptor decode (9.4.3).
- [x] E9 PAT (9.5): the tables for 20.xx/30.xx (28 entries on 20.01), 35.10, 35.11, the special entries per GT and part, programming on
      both GTs, the driver's indices, the user PAT index rules.
- [x] E10 MOCS (9.6): the table per platform, the driver's uncached and write-back indices, programming on both GTs.
- [x] E11 Cache flushes (9.7): `VF_CAP_REG` serialising write, TD flush (300 us), L2 flush with workaround 16023588340 (1 ms, shared
      lock), the frequency cap around the TD flush.
- [x] E12 Kernel copies and clears (9.8): the migration VM (identity map at 256 GiB, 48 reserved table pages), 8 MiB / 4 MiB chunks,
      the PTE update batch, the copy and clear command choice. (`IntelXe2Migrate`; the batches go into a ring through
      `emit_migration_job` of F6. Submitting them, and choosing the PAT indices per buffer, is F9's.)

### F. Submission (10)

- [x] F1 Command encoders (10.1): the MI commands with their flags, `MI_MATH` ALU words, `PIPE_CONTROL` with every bit.
- [x] F2 Context memory layout (10.2): ring, per-process status page offsets, image sizes per class and version, indirect ring state,
      indirect context and workaround batch pages; the sequence-number buffer.
- [x] F3 Context image (10.3): the `MI_LOAD_REGISTER_IMM` skeletons of every class, the values at creation, the memory-interrupt and
      queue-timestamp positions, the context descriptor, the first ring content (and the state-cache-fix property).
- [x] F4 Workaround batch and default image (10.4), with the RMW job of `MI_MATH` and workaround 14019789679. (Both batches in
      `IntelXe2Context`/`IntelXe2Jobs`; `IntelXe2Submission::record_golden_contexts` runs the default-image job on each class's first
      engine during the GuC's first load, switches it out with an empty job on a second context, copies the saved status page and
      image into the ADS's golden slot of the class (`golden_written`) and keeps it: later contexts of the class start from it.
      IntelXe2SubmissionTest checks the ADS bytes, the switch-out marker of the engine model and the reuse.)
- [x] F5 Indirect ring state page (10.5) and when it may be used.
- [x] F6 Per-job ring contents (10.6) for render/compute, video, copy/GSC, migration jobs, the fake watchdog.
- [x] F7 Copy-engine commands (10.7): `XY_FAST_COLOR_BLT`, `XY_FAST_COPY_BLT` (Y-type bits), `MEM_COPY` mode choice, `MEM_SET`,
      `XY_CTRL_SURF_COPY_BLT`.
- [x] F8 Multi-queue (10.8). (Descriptor bits 10:9 in `context_descriptor`, `RING_QUEUE_TIMESTAMP` in the job and the image, queue
      drain mode in the job's `PIPE_CONTROL`s, the read-only whitelist entry, the GuC's multi-queue key of D2; tested in
      IntelXe2ContextTest and IntelXe2WorkaroundsTest. Group registration and the queue-list sync of GuCHuC.md 10.8 are IntelUc's
      `UcSubmission` calls, made by the F9 backend.)
- [ ] F9 GuC submission backend over `IntelUc` (context registration, tail updates, sequence numbers, user interrupts, bans), and the
      `IIntelMemXeBackend` of `IntelMem` (objects, VMs, exec queues, jobs). Wave 2 pass 1: the submission backend is written and
      tested (`IntelXe2Submission`: registration, policies, tail updates, sequence numbers, user interrupts and polling, job timeout,
      bans, kill, GT reset and resubmission, wedging, golden images, the migration queue, the start-of-context state in each ring), and
      the device-memory allocator (`IntelXe2Vram`, also the `IXe2VramReserver` of J5's page offlining). Wave 2 pass 3: multi-queue
      groups (registration with the group page, entry syncs, removal, group priorities, group bans, reset) and parallel queues
      (REGISTER_CONTEXT_MULTI_LRC, work items, the semaphore meeting points, reset) are in the backend, tested in
      IntelXe2SubmissionTest. Wave 2 pass 4: `IIntelMemXeBackend` over it (`IntelXe2XeBackend`, see the state above; tested in
      IntelXe2XeBackendTest). Wave 2 implementation pass 1 (third series): moving backed memory between regions (9.8) is done: a
      PREFETCH to the other region and eviction of idle objects (system memory allowed) when a local-only object does not fit copy
      the object chunk by chunk on the migration queue (with flat CCS the CCS is saved to system memory on the way out and restored,
      or cleared when nothing was saved, on the way in), point every VM's mappings at the new memory with a TLB invalidation, and
      only then free the old memory (kept in a stale record when the invalidation fails). A move waits for the exec jobs of the VMs
      that map the object and is refused (`-EBUSY`) when they do not finish or a stale record exists. Tested in IntelXe2XeBackendTest
      (`test_moves` with and without flat CCS, `test_move_failures`). Still to come: bind-time decompression (`-EOPNOTSUPP`), the hang-replay queue property
      (`-EOPNOTSUPP`), page-fault mode VMs (`-EINVAL`, needs the GuC page-fault handler), and the backend's creation by the
      registration (M1/M4: `IXe2UserProcesses` needs request R7).

### G. Rendering and compute (11)

- [x] G1 Start-of-context state (11.2) per engine class, `STATE_SYSTEM_MEM_FENCE_ADDRESS`, `MI_MEM_FENCE`. (`IntelXe2ContextStart`:
      the nine render steps, the compute engine's state, the fence page alone on copy, video and other engines, with the Mesa
      workarounds 14019857787 and 14024015672 read from the generated Mesa table (`generate_mesa_workarounds.py`,
      `IntelXe2MesaWorkarounds`) and the Battlemage G31 `CACHE_MODE_0` rule. Emitting it into each context is F9's; see the gaps
      "Standard sample pattern" and "Compute-engine PIPE_CONTROL".)
- [x] G2 Surface layout (11.1): tiling rules, Tile4 and Tile64 swizzles, mip tails and the start-level rule, miplevel placement, QPitch,
      alignment fields, multisample layouts, HiZ and MCS sizing. (`IntelXe2Surface`, tables generated by `generate_surface_tables.py`;
      X tiling is refused with `NoAlignment`, see the gaps.)
- [x] G3 `RESOURCE_BARRIER` encoding and Mesa's selection rules (workaround 18037648410). (`IntelXe2RenderState`)
- [x] G4 VRT register blocks (11.6), URB limits (11.5), prefetch padding. (`IntelXe2RenderState`; the field positions are checked
      against the generated xe3 packets.)
- [x] G5 Xe3 and Xe3P state differences (11.3, 11.4). Rework pass 4: the context-start parts with G1 (`CHICKEN_RASTER_2`
      cleared, `3DSTATE_BTD` 64-bit RT structures and the Xe3P mid-thread preemption bit, `STATE_COMPUTE_MODE` VRT enable, `CFE_STATE`
      dynamic stack IDs, `STATE_BASE_ADDRESS` base-address disable). Wave 2 pass 5: the rest in `IntelXe2Xe3State` over the generated
      `IntelXe2StructureTables.hpp` (`generate_structures.py`): `3DSTATE_COARSE_PIXEL`, the `_2` state pointers, `3DSTATE_URB_MEMORY`,
      `MI_SEMAPHORE_WAIT_64`, `COMPUTE_WALKER_2`/`EXECUTE_INDIRECT_DISPATCH_2` with their body, descriptor and post-sync structures and
      the SLM, barrier and dispatch-size encodings, the Xe3P push-constant packets, `SAMPLER_STATE` (and `SAMPLER_STATE_EXTENDED`) and
      `BLEND_STATE_ENTRY` per generation, `RT_DISPATCH_GLOBALS` in both layouts, `3DSTATE_3D_MODE` and `3DSTATE_TBIMR_TILE_PASS_INFO`,
      the shader-state differences (VRT fields of G4, `3DSTATE_PS` KSP1 registers, mesh/task SIMD8, VS SIMD32). Tested in
      IntelXe2Xe3StateTest and IntelXe2RenderStateTest. See the gaps "Xe3 SLM encoding" and "Xe3/Xe3P state: choices".
- [x] G6 `graphics_device()`: an `IGraphicsDevice` over the engines with the ExecutionUnitIsa backend. Wave 2 pass 3 (third series):
      the device is done and tested (`IntelXe2RenderQueue`, `IntelXe2GraphicsDevice`; IntelXe2RenderQueueTest,
      IntelXe2GraphicsDeviceTest: triangles on Lunar Lake and Panther Lake, gradients at SIMD16 and SIMD32, depth, culling, blending,
      push constants, 16- and 32-bit indices with a base vertex, the scissor, textures and samplers, refusals, a hung batch with the
      queue replaced, a command buffer over several batches, memory running out at every allocation). Wave 2 pass 4 (third series):
      the stack makes the kernel xe backend, `IntelXe2Graphics` the queue and the device over it, and the instance offers it through
      `graphics_device()` (tested in IntelXe2StackTest and IntelXe2GraphicsDeviceTest). On AArch64 there is none: the kernel there is
      built without floating-point registers, which `IGraphicsDevice` needs (request R11, gap "3D device on AArch64"). See
      the gaps "3D device: values not in the document" and "3D device: choices".

### H. Display (12)

- [ ] H1 The display engine through DisplaySkylakeAndLater; compressed scanout rules (12.1); the TD flush before a discrete flip; the
      Lunar Lake console-framebuffer rule. Wave 2 implementation pass 5 (third series): the compressed scanout rules, the PAT indices,
      the TD flush before a flip and the console-framebuffer rule are done (`IntelXe2Scanout`, IntelXe2ScanoutTest, with the display
      unit's own plane code in the test). Still open: the display device (`IntelDisplaySklDisplayDevice` over this unit's
      `IIntelDisplaySklHost`, the display interrupt of `GFX_MSTR_IRQ` bit 16): the display unit is built for x86-64 only, so it cannot
      be a `needs:` of this x86-64 and AArch64 unit (contract section 5), request R12.

### I. Video and other engines (13)

- [ ] I1 Video decode and enhancement engines, HuC, parallel submission, media power wells (13).
- [ ] I2 Video codec sequences of 13.1 (VVC long format, AQM, AV1 film grain and 4:4:4) and `video_codec()`.
- [x] I3 OA units, formats, stream open/read/close, per-context counters, configuration whitelist (13.2). (`IntelXe2Oa`, tables from
      `generate_oa_configs.py`; tested in IntelXe2OaTest against the register model with a runner that carries out the LRI batches.
      The runner over the submission backend is `IntelXe2OaRunner` (M5, pass 6); the observation ioctl is M5; see the gaps "OA: engineless units", "OA: newer Linux
      close" and "OA: other PEC layouts".)
- [x] I4 EU stall sampling (13.3). Pass 5 (implementation pass 5): `IntelXe2EuStall` with both record layouts (Xe2/Xe3, Xe3P),
      rates as multipliers and cycle counts, the per-Xe-core 512 KiB areas with wrap-bit pointers, open/poll/read/close (steps 1 to 6:
      render and GT wells held for the stream, stale overflow cleared by a masked write of 0, read pointers at the write pointers, the
      configuration by multicast, reset detection from `EUSTALL_BASE` reading 0), the 35.11 handshake of 14027054324 and its timeouts.
      The fake's replicated registers gained masked semantics for it. Wiring the stream to the xe user interface is M5.

### J. Interrupts (14)

- [x] J1 Reset and install (14.2). (Registering the handler with the OS is M1's, the display interrupts H1's.)
- [x] J2 Engine and GuC interrupt enables (14.3).
- [x] J3 The handler (14.4): master, tile, GT words, the selector/identity handshake, dispatch by class and instance. (The sources of
      step 5 are handed to the sink: hardware errors J4, MERT J7, display H1.)
- [x] J4 Hardware errors (14.5.1 to 14.5.4): `DEV_ERR_STAT`, the CSC errors, the GT and SoC trees, the scan at load.
      (`IntelXe2HwError`; the runtime-survivability work a CSC error asks for goes to `IXe2HwErrorSink`, carried out by K6.)
- [x] J5 RAS counters and the Crescent Island system-controller path (14.5.5, 14.5.6). Implementation pass 6: `IntelXe2Ras` with the
      two nodes and five error ids, the Driver backend over `IntelXe2HwError`'s counters (clear sets 0, no thresholds) and the
      Controller backend over IntelUc's `UcSysctrl` (translated severity and component, statuses 1 to 5 and other values as errors, a
      short reply as an I/O error, thresholds on the correctable node only), the drm-ras request parser and reply/event encoders, the
      threshold-crossed events and the controller interrupt, gpu_health; `ras_recover` (step 1 with the survivability and cold-reset
      wedges), the Crescent Island log level of step 2 (the opt-in and the ban are IntelUc's with `IntelXe2Gt`'s per-GT flag), the
      upstream-port AER set-up (step 3), `IntelXe2PciRecovery` (step 4), page offlining (step 6). Wiring the netlink family and the
      sysfs file is request R3 and M1.
- [x] J6 Memory-based interrupt pages (14.6) with `IntelUcMemirq`. (`IntelXe2Memirq`; allocating it at bring-up with MSI-X, calling
      `register_guc` after each GuC load and `handle` from the MSI-X vectors are M1's and C2's wiring, see the gaps.)
- [x] J7 SoC remapper, Battlemage PMT telemetry, device UID, MERT errors and LMTT invalidation (14.7). (`IntelXe2Soc`; feeding the
      PMT headers to a PMT class driver and showing the UID are M1's; the system controller's use of index 3 is J5's.)

### K. Power, reset (15)

- [x] K1 Frequency (15.1): capabilities, the ring-frequency table, SLPC limits, the 1200 MHz minimum, the 22019338487 caps. Pass 6:
      `IntelXe2Frequency` (capabilities, actual frequency, ring table, the rules as values). Rework pass 3: `IntelXe2GtFrequency`
      applies them on SLPC after every GuC load, with the user's limits, the GGTT-restore caps and the TD-flush cap of 9.7. (Running
      the GGTT restore itself is K3's: it calls `begin_ggtt_restore`/`end_ggtt_restore`.)
- [x] K2 RC6 and power gating (15.2). (`IntelXe2Power`: GuC RC6 through `IXe2GucRc`, the take-back, the manual enable, C-state and
      residency, `POWERGATE_ENABLE` per GT with 14020316580, its status. When each runs is C2's and K3's.)
- [ ] K3 Suspend and resume (15.3), runtime suspend. Rework pass 1: the GT and device parts of system suspend and resume without a
      power loss (GuC stopped and reloaded, power gating, `CG_DIS_CNTLBUS`, the restart sequence, interrupts). Wave 2 implementation
      pass 1 (third series): resume after a power loss. The GGTT keeps a copy of the entries of every allocated and reserved range
      (`Xe2GgttConfig::shadow_allocator`, given by the device); `IntelXe2Device::resume(true)` waits for pcode on discrete parts (step
      1), checks local memory, writes the GGTT again from the copies and invalidates it by MMIO (step 3), takes C6 back on each GT
      (`RC_CONTROL`/`RC_STATE` = 0, step 2) and restarts the GTs (step 5). Suspend step 4 and resume step 6: the stack moves every
      local-memory buffer of its `IXe2LocalMemoryClient` (the xe backend implements it) to system memory before a discrete suspend
      (a failure refuses the suspend; the instance reports "running (suspend refused ...)"), and back after the resume. Runtime
      suspend: `IntelXe2Stack::runtime_suspend()` takes D3cold when `d3cold_allowed` and the local memory in use is below
      `d3cold_vram_threshold_bytes` (and could all be evicted), the light path otherwise. Tested in IntelXe2GgttTest (`test_restore`,
      every allocation failure), IntelXe2DeviceTest, IntelXe2StackTest (the GGTT lost entry by entry, restored and work running again;
      the light path) and IntelXe2XeBackendTest. Still to come: a host runtime-PM call (IDriverInstance has none: request R10),
      revoking user CPU mappings of a moved object (R10), and a discrete stack test of the refused suspend (the stack test rig is a
      Lunar Lake).
- [x] K4 GT reset and hang recovery (15.4), wedging. Pass 5: step 3 (`gt_full_reset`, `GDRST` bit 0, 5 ms). Rework pass 1: steps 1
      to 5 through `IntelXe2Gt` (`reset()`, and the GuC's reset requests on the GT's worker) and wedging of a GT whose reset fails.
      Still to come: engine hang detection and the per-context reset of the GuC backend (F9). Wave 2 pass 1: the backend's half is
      written (`IntelXe2Submission`: the 5 s job timeout, CONTEXT_RESET_NOTIFICATION and CAT errors ban the queue, the preempting
      disable, failed jobs and deregistration; `stop_scheduling`/`guc_restarted` resubmit from the oldest unfinished job and drop the
      banned queues; `wedged` fails everything). Wave 2 pass 2: `IntelXe2Stack::request_gt_reset` asks `IntelXe2Gt::request_reset`,
      which runs `reset()` on the GT's worker (any context: an atomic and a signal); IntelXe2StackTest resets the primary GT that way
      with live queues, sees the contexts registered again and a job complete after it.
- [x] K5 Function-level reset through the driver (15.5). (`function_level_reset`, against the FLR model.)
- [x] K6 Survivability mode (15.6). (`IntelXe2Survivability`: the boot check of 7.1 step 5 with the decision of 15.6, what may run
      in each state, the change to runtime survivability from a CSC error (`IXe2HwErrorSink`) or a Crescent Island RAS report, the
      wedge with vendor-specific recovery. The RAS report itself is J5's.)
- [ ] K7 Thermal and monitoring through pcode (15.7).
      Open gap, not a remaining task: 15.7 and 6.5 name the pcode commands but give no reply layouts (gap "Thermal and monitoring");
      nothing can be read from them without guessing bit positions. Needs those layouts added to the document.
- [x] K8 On-card flash (15.8). (`IntelXe2Nvm` against `tests/FakeIntelXe2Nvm.hpp`; handing the regions to a storage interface is M1's.)
- [x] K9 I2C controller and the AMC alert (15.9). (`IntelXe2I2c`: endpoint record, config-space power, interrupt reset and enable,
      the handler, the register rules for the shared `DesignWareI2c`, the AMC request and reply with the wedge. Registering the bus
      and the controller with the OS is M1's; the bus speed is gap R2.)

### L. Workarounds (16)

- [x] L1 Generated workaround, tuning and whitelist tables from Xe2Xe3.Workarounds.md with their conditions, evaluated per GT and engine
      into the lists of B4.
- [x] L2 Device-level workarounds (16.1) and the sequence workarounds of 16.2 not covered by their sections. Pass 3: the predicates
      (`IntelXe2Quirks`: device workarounds 15015404425, 22019338487 display, 14022085890, 14026539277, the Crescent Island MERT ones;
      GT workarounds of both GTs by graphics or media version and stepping) and the sequences of C5, C7, E7, E11. Rework pass 4: the
      Mesa (user-space) table of the Workarounds companion is generated and evaluated per platform and stepping
      (`IntelXe2MesaWorkarounds`), used by G1. Wave 2 pass 6: checked row by row that every identifier of 16.1 and 16.2 is carried out
      where its section puts it: 15015404425 (B1, `IntelXe2Mmio`), 14022085890 (K1), 14026539277 (C7), 14018094691 (D4), 22019338487
      (E3, K1, E11), 16023588340 (C7, E11), 14019789679 (F4), 16023105232 and 14025941587 (C5), 14025883347 (D3), 14025515070 (D2 and
      F5), 14020316580 (K2), 16029380221 (E7), 14027054324 (I4), 14019821291 (E2), the GuC flags of 8.2 (D2). The three that act on the
      MERT performance counters (14026633728, 14026746987, 14026779378) have their predicates here and act inside I3's MERT OA stream;
      the display variant of 22019338487 acts inside the display unit (H1). Neither has a sequence of its own outside those items.

### M. Upper interfaces and registration

- [ ] M1 `IntelXe2Registration.cpp`: the PCI matches of A2, the factory, the instance (start, stop, suspend, resume, status).
      Wave 2 pass 2: done for the registration (one match per 1.2 row, Crescent Island by ID alone; the factory refuses missing
      services, Mesa's 0xE215, other classes and the forced-only parts, R5), the instance (`IntelXe2Instance`: 7.1 steps 1 to 3, BAR
      sizing with decoding off, the stack, MSI on x86-64 or polled, status texts, everything given back on failure, suspend/resume
      with the power-loss check and the re-probe of 15.3) and the submission backend with the migration VMs (`IntelXe2Stack`).
      Wave 2 pass 6: `IntelXe2Services` (7.1 steps 17 and 21) joins the SoC remapper, Battlemage PMT telemetry, the Crescent Island
      UID and MERT, the flash and the I2C controller with its DesignWare master to the stack, in survivability mode as 15.6 allows;
      the stack routes the MERT and I2C sources to it, and its worker carries out the thread halves that nothing ran before (a CSC
      error's runtime survivability, the MERT wedge, the AMC alert), held back across suspend; the stack makes `IntelXe2Vram` over
      the probed local memory of a running discrete part (tested in IntelXe2ServicesTest, IntelXe2StackTest, IntelXe2InstanceTest).
      Wave 2 implementation pass 5 (third series): `IntelXe2EuStall` in the stack (`eu_stall()`, closed at suspend, tested in
      IntelXe2StackTest). Still to come: `IntelXe2Memirq` (MSI-X), `IntelXe2Ras` with the system controller (bit 11 is still counted:
      no `UcSysctrl` is made yet) and `IntelXe2PciRecovery` in the stack, the GSC proxy, KCR, CSC HECI and display sources, and
      handing the flash, the I2C bus and the PMT headers to the OS (no storage, I2C-bus or PMT class interface for them in the
      shared layer: integration request R9).
- [x] M2 `probe()` (`IGpuProbe`): name, VRAM, temperature. (`IntelXe2Probe`: the product name per platform, usable local memory on
      discrete parts and stolen memory on integrated ones, 0 in survivability mode; the temperature is -1 because the pcode replies
      that carry it are not in the document: gap "Thermal and monitoring", K7.)
- [ ] M3 `display()` / `panel()` through the display unit. Blocked with H1's display device on request R12 (the display unit is
      x86-64 only); the framebuffer hand-over it will use is `IntelXe2Scanout` (H1).
- [x] M4 `shader_backend()` (ExecutionUnitIsa) and `graphics_device()` (G6). Wave 2 implementation pass 1 (third series):
      `shader_backend()` is done: `IntelXe2ShaderCompiler` makes an `IntelEuShaderBackend` from the identity (EuIsa platform,
      stepping, device traits with the native 32x32 multiply of the Mesa view) once the stack runs; none in survivability mode, for a
      part without a render engine (Crescent Island) or a generation EuIsa does not know. Tested in IntelXe2ShaderBackendTest (ten
      parts, a vertex and a fragment program compiled for each, the refusals) and IntelXe2InstanceTest. `graphics_device()`: G6, done
      in wave 2 pass 4 (third series) through `IntelXe2Graphics` (x86-64; AArch64 is request R11).
- [ ] M5 The xe user interface (17) through `IntelMem`'s `IntelMemXeDevice` with this unit's backend.
      Wave 2 implementation pass 6 (third series): the device facts and configuration (`IntelXe2XeFacts`, from a running stack
      through `IntelXe2Stack::xe_facts_inputs`), IntelMem's ioctls checked end to end over the stack's backend with them, and
      `IntelXe2OaRunner` (`IXe2OaBatchRunner` over the submission backend's new kernel queues) for streams not bound to a queue.
      Still to come: making the `IntelMemXeDevice` in the instance and handing it to the DRM layer (that needs the kernel's process
      side and sync objects: request R7), the observation ioctl (OA and EU stall streams behind 0x0B, with the OA buffer in GGTT
      memory), and batches on user queues for the per-context counters of 13.2.4 (the runner refuses them: they must run on the
      user's context from its VM).

### N. Device models

- [ ] N1 `tests/FakeIntelXe2Device.hpp`: a BAR 0 model of both GTs written from the document, with an assumptions block. Started in
      pass 1 (forcewake wells with immediate, delayed and missing acknowledges, `GMD_ID`, the pcode mailbox); still to come with their
      items: interrupts, GuC status, GDRST. Pass 2 added the steering semaphore and selector with replicated registers read per
      group/instance (protocol errors counted), and the GGTT as 8-byte registers. Pass 3 added the interrupt registers (GT words,
      selector/identity handshake with delayed and never-valid identities, master and tile words) and the separate page-table walker
      `tests/FakeIntelXe2PageWalker.hpp` (9.3, with its own assumptions block). Pass 5 added the GuC status, boot hash, idle-flow and
      `GDRST` model of each GT (8.3) and the FLR registers (15.5), and the separate flash model `tests/FakeIntelXe2Nvm.hpp` (15.8).
      Implementation pass 5 made replicated registers optionally masked (for the EU stall pointers, 13.3) and counts their writes.
      Wave 2 pass 2 added `tests/FakeIntelXe2Pci.hpp` (the function's configuration space: command register, 64-bit BARs that
      size as 6.2.5.1 says, no capabilities, writes recorded, BAR writes with decoding on counted as violations).

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| Registers companion | `generate_registers.py`, `IntelXe2Registers.hpp` | IntelXe2PlatformTest (spot checks of generated values) | complete |
| 1.1 to 1.6, 3.1 identification, engines | `IntelXe2Platform.hpp/.cpp` | IntelXe2PlatformTest | complete |
| 6.1 plain access, 15015404425 | `IntelXe2Mmio.hpp/.cpp` | IntelXe2MmioTest (threads) | complete against the register model |
| 6.2 forcewake | `IntelXe2Forcewake.hpp/.cpp` over `IntelMemForcewake` | IntelXe2MmioTest | complete against the register model |
| 6.5 pcode, 15.6 scratch decode | `IntelXe2Pcode.hpp/.cpp` | IntelXe2PcodeTest (threads) | complete against a pcode model |
| 7.3 clocks, 7.4 topology, 6.3 steering targets, 7.6 compute slices | `IntelXe2Topology.hpp/.cpp` | IntelXe2TopologyTest | complete |
| 9.1 local and stolen memory | `IntelXe2Memory.hpp/.cpp` | IntelXe2MemoryTest | complete against the register model |
| 6.3 steering protocol and range tables | `IntelXe2Steering.hpp/.cpp` (tables of `IntelMemSteeringTables.hpp`, checked against 6.3) | IntelXe2SteeringTest (threads) | complete against the register model |
| 6.4 saved register lists, `RING_FORCE_TO_NONPRIV` | `IntelXe2RegisterList.hpp/.cpp` | IntelXe2SteeringTest | complete; the lists' contents come with L1 |
| 9.5 PAT, 9.6 MOCS | `generate_cache_tables.py`, `IntelXe2CacheTables.hpp`, `IntelXe2Cache.hpp/.cpp` | IntelXe2CacheTest | complete against the register model |
| 9.2 GGTT; the entry copies for 15.3 | `IntelXe2Ggtt.hpp/.cpp` | IntelXe2GgttTest (threads; restore, every allocation failure) | complete against the register model |
| M4 shader backend | `IntelXe2ShaderBackend.hpp/.cpp` | IntelXe2ShaderBackendTest (ten parts, compiled programs, refusals) | complete |
| G6 render queue (memory and batches over the xe backend) | `IntelXe2RenderQueue.hpp/.cpp`, `IntelXe2XeBackend::kernel_chunks` | IntelXe2RenderQueueTest | complete against the rig |
| G6 3D device | `IntelXe2GraphicsDevice.hpp/.cpp`, `IntelXe2Packer.hpp` | IntelXe2GraphicsDeviceTest (the 3D model) | complete against the model; not offered by the instance yet |
| Commands companion | `generate_commands.py`, `IntelXe2CommandTables.hpp` (283 Xe2, 11 Xe3, 21 Xe3P packets) | IntelXe2CommandsTest (cross-checks against 10.1) | complete |
| 10.1 MI, `MI_MATH`, `PIPE_CONTROL`; 10.7 copy commands | `IntelXe2Commands.hpp/.cpp` | IntelXe2CommandsTest | complete |
| 16.1, 16.2 predicates | `IntelXe2Quirks.hpp/.cpp` | IntelXe2GtSetupTest | predicates complete; sequences with their sections |
| 7.5 engine defaults, timeouts, idle delay | `IntelXe2EngineSetup.hpp/.cpp` | IntelXe2GtSetupTest | complete against the register model |
| 7.2 steps 4, 5, 10 and the undo | `IntelXe2GtSteps.hpp/.cpp` | IntelXe2GtSetupTest | complete against the steering model |
| 9.7 flushes | `IntelXe2Flush.hpp/.cpp` | IntelXe2GtSetupTest (threads) | complete against the register model |
| 9.3 page tables, 9.4.2 | `IntelXe2PageTable.hpp/.cpp` | IntelXe2PageTableTest (walker model, every allocation failure) | complete |
| 9.4.1 reclaim list and pool | `IntelXe2PageReclaim.hpp/.cpp` | IntelXe2PageTableTest (threads) | complete; the GuC action with E5/F9 |
| 9.4.3 access counters | `IntelXe2AccessCounter.hpp/.cpp` | IntelXe2PageTableTest (truncation, every bit flip) | complete |
| 14.1 to 14.4 interrupts | `IntelXe2Interrupts.hpp/.cpp` | IntelXe2InterruptsTest (threads) | complete against the interrupt model |
| Workarounds companion, 16 | `generate_workarounds.py`, `IntelXe2WorkaroundTables.hpp` (81 rules), `IntelXe2Workarounds.hpp/.cpp` | IntelXe2WorkaroundsTest (threads, applied against the steering model) | complete; device-level sequences with their sections (L2) |
| 10.2, 10.3, 10.5 contexts; 10.4 workaround batch | `IntelXe2Context.hpp/.cpp` | IntelXe2ContextTest | complete |
| 10.6 job forms; 10.4 default-image job | `IntelXe2Jobs.hpp/.cpp` | IntelXe2ContextTest (steering model for replicated reads) | complete; submitting them is F9 |
| 10, 15.3, 15.4 GuC submission backend; 10.4 golden images | `IntelXe2Submission.hpp/.cpp` over IntelUc's `UcSubmission` | IntelXe2SubmissionTest (the GuC CT model with `FakeIntelXe2Engine.hpp`, a GuC scheduler and command-streamer model: registration dwords, image ring fields, first ring content, every class on both GTs, user fences, ring wrap and NoSpace, job timeout, reset notification and CAT error, kill, GT reset and resubmission, wedging, golden images in the ADS, the migration queue, failure paths with GGTT exhaustion, four threads with the worker; parallel queues: the registration, the exact work item, the meeting points, the children's exact ring content, work-queue wrap, a hung child, GT reset with stale meeting points, refusals and GGTT exhaustion at each allocation; multi-queue groups on Nova Lake P: registration and group page, entry syncs, removal and reuse of a position, priorities, refused policies, a hung secondary banning the group, the CGP error, GT reset resync, an unanswered sync; four threads over a group and a parallel queue) | queues of every kind complete; `IIntelMemXeBackend` to come |
| 14.5.6 step 6 and 9.1: device-memory allocator | `IntelXe2Vram.hpp/.cpp` | IntelXe2VramTest (alignment, splitting and merging, a size that is not a power of two, refused frees, reserved pages and `ras_offline_page` over it, every bookkeeping allocation failure, a random workload against a page map, threads) | complete |
| 8.1 to 8.5 firmware | `IntelXe2Firmware.hpp/.cpp`, `IntelXe2GtRegisters` in `IntelXe2Mmio.hpp` | IntelXe2FirmwareTest (threads) | complete; one `UcGuc` per GT is D6 |
| 14.5.1 to 14.5.4 hardware errors | `IntelXe2HwError.hpp/.cpp` | IntelXe2HwErrorTest (threads) | complete against the register model |
| 15.2 RC6 and power gating, 15.4 step 3, 15.5 FLR | `IntelXe2Power.hpp/.cpp` | IntelXe2PowerTest | complete against the register model |
| 15.8 on-card flash | `IntelXe2Nvm.hpp/.cpp` | IntelXe2NvmTest (threads, bit flips of the descriptor) | complete against the flash model |
| 15.6 survivability | `IntelXe2Survivability.hpp/.cpp` | IntelXe2SurvivabilityTest (threads) | complete against the pcode model |
| 7.1 steps 17 and 21: the SoC-level services joined to the device | `IntelXe2Services.hpp/.cpp` | IntelXe2ServicesTest (threads) | complete against the register models; OS registration R9 |
| 15.9 I2C and AMC | `IntelXe2I2c.hpp/.cpp` (over `Bus/I2c/DesignWareI2c`) | IntelXe2I2cTest (threads, truncation and bit flips of the reply, a DesignWare model) | complete against the register model; bus speed R2 |
| 15.1 frequency (device side) | `IntelXe2Frequency.hpp/.cpp` | IntelXe2FrequencyTest | complete |
| 15.1 SLPC limits and caps, 9.7 flush cap | `IntelXe2GtFrequency.hpp/.cpp` | IntelXe2GtFrequencyTest (threads, SLPC model), IntelXe2GtTest (real UcSlpc over the CT model: parameters 6 and 7, limits kept over a reset and a resume) | complete |
| 9.4 TLB invalidation through the GuC | `IntelXe2Tlb.hpp/.cpp` | IntelXe2TlbTest (threads, CT model) | complete against the CT model |
| The GuC library's memory and wells | `IntelXe2Uc.hpp/.cpp` | IntelXe2UcTest (threads, every allocation failure) | complete against the register model |
| 7.1 step 11, 7.2, 15.3/15.4 per GT, the GuC owner | `IntelXe2Gt.hpp/.cpp` | IntelXe2GtTest (GuC, CT and device models joined) | complete; jobs through `IXe2GtClient` (F9) |
| 7.1 device bring-up | `IntelXe2Device.hpp/.cpp` | IntelXe2DeviceTest (both GTs with two GuC models) | complete; see gaps for steps 1, 8, 16, 17, 21 |
| 9.8 kernel copies and clears; reserved tables of 9.3 | `IntelXe2Migrate.hpp/.cpp`, `IntelXe2PageTable::reserve_tables` | IntelXe2MigrateTest (walker model, a command-streamer model running the update batch, every allocation failure, every batch size too small) | complete; submission is F9 |
| 11.1 surface layout | `generate_surface_tables.py`, `IntelXe2SurfaceTables.hpp`, `IntelXe2Surface.hpp/.cpp` | IntelXe2SurfaceTest (every swizzle a permutation, table cells, bit flips of the description) | complete; X tiling and deep 3D Tile64 see gaps |
| 11.1 `RESOURCE_BARRIER`, 11.5 URB, 11.6 prefetch and VRT | `IntelXe2RenderState.hpp/.cpp` | IntelXe2RenderStateTest (fields against the generated packets) | complete |
| 11.2 start-of-context state, 11.1 memory fences | `IntelXe2ContextStart.hpp/.cpp` | IntelXe2ContextStartTest (whole sequences per class and generation, every refusal, every short buffer) | complete; emitted into contexts by F9 |
| Workarounds companion, Mesa table | `generate_mesa_workarounds.py`, `IntelXe2MesaWorkaroundTables.hpp` (60 identifiers), `IntelXe2MesaWorkarounds.hpp/.cpp` | IntelXe2ContextStartTest | complete |
| 14.7 SoC remapper, PMT, device UID, MERT | `IntelXe2Soc.hpp/.cpp` | IntelXe2SocTest (threads: two fields at once, six invalidating threads against an interrupt thread; every GUID bit flip, every MERT code) | complete against the register model |
| 14.6 memory-based interrupts | `IntelXe2Memirq.hpp/.cpp` over IntelUc's `UcMemirq` | IntelXe2MemirqTest (host-memory GGTT, the context image written by `IntelXe2Context`, four handling threads, allocation failure) | complete against the page model |
| 13.3 EU stall sampling | `IntelXe2EuStall.hpp/.cpp` | IntelXe2EuStallTest (every bit flip and every truncated length of both layouts, the steering model per Xe-core with masked registers, wrap and full areas, overflow, reset, handshake timeouts, two readers against a producer thread) | complete against the register model; the user-space stream is M5 |
| 14.5.5 RAS counters, 14.5.6 Crescent Island path | `IntelXe2Ras.hpp/.cpp` over `IntelXe2HwError` and IntelUc's `UcSysctrl` | IntelXe2RasTest (every truncated prefix and bit flip of a request, exact attribute bytes and every short buffer, both backends, every controller status, short replies, a silent controller, events, the recovery policy with survivability, AER, the PCIe handlers, page offlining; six threads on one controller, readers and a clearer against a counting thread) | complete against the mailbox model; the netlink family and sysfs file are R3 |
| 7.1 with the backend; K4's GT-reset request; 15.3 power-loss check | `IntelXe2Stack.hpp/.cpp` | IntelXe2StackTest (device and both GuC models with the engine model: golden images of five classes recorded by the real backend, the migration queue, jobs on both GTs, a requested GT reset, suspend/resume, a lost GGTT, context memory failing at every seventh allocation) | complete for the backend and the VMs; the other parts are M1 |
| 3.14 registration, 4.1 probe, 7.1 steps 1 to 3 | `IntelXe2Instance.hpp/.cpp`, `IntelXe2Registration.cpp` | IntelXe2InstanceTest (registry and host, `tests/FakeIntelXe2Pci.hpp`: every 1.2 ID, refusals, BAR sizing, a dead device, survivability, missing BAR 0) | complete; MSI not reachable on the host (see gaps) |
| 11.3, 11.4 Xe3/Xe3P state; Structures companion | `generate_structures.py`, `IntelXe2StructureTables.hpp`, `IntelXe2Xe3State.hpp/.cpp` | IntelXe2Xe3StateTest (hand-computed dwords of every packet and structure, every short buffer, every refusal; the generated tables against companion rows) | complete |
| 17.2 xe backend: objects, VMs, binds, queues, jobs, fences | `IntelXe2XeBackend.hpp/.cpp`, batch slots in `IntelXe2Migrate`, `IXe2JobListener` and long-running queues in `IntelXe2Submission` | IntelXe2XeBackendTest (GuC and engine models, page walker, process and TLB models; every refusal, local-memory clears from the batch slots, purging, a cutting unmap, the unmap barrier, user fences, userptr repinning, madvise zaps, memory failing at every allocation of a bind, the path through `IntelMemXeFile`, four threads with the worker) | complete except decompression, hang replay and fault mode (F9) |
| 13.2 OA units, streams, OAR/OAC, whitelist, MERT OA; OaConfigs and OaIgt companions | `IntelXe2Oa.hpp/.cpp`, `generate_oa_configs.py`, `IntelXe2OaConfigTables.hpp` | IntelXe2OaTest (threads; every format's bit flips, header bit flips and truncation, every whitelist edge, all 50 metric sets, wrap, unlanded and partial reports, every failure path) | complete against the register model; the runner over submission is `IntelXe2OaRunner`, the ioctl is M5 |
| 12, 12.1 scanout rules, flip flush, console placement | `IntelXe2Scanout.hpp/.cpp` (the display unit's `PlaneState`, header only) | IntelXe2ScanoutTest (threads; the display unit's check_plane and plane_regs, the flush against the register model, bit flips) | complete for the graphics side; the display device is R12 |
| 13.3 EU stall in the stack | `IntelXe2Stack` (`eu_stall()`) | IntelXe2StackTest | complete |
| 17 device facts and configuration | `IntelXe2XeFacts.hpp/.cpp`, `IntelXe2Stack::xe_facts_inputs` | IntelXe2XeFactsTest (four platforms, CCS mode, refusals, random fuses through DEVICE_QUERY), IntelXe2StackTest (IntelMem's ioctls over the stack's backend) | complete; the DRM hand-over is R7 |
| 13.2.3 step 7 batches on the GPU | `IntelXe2OaRunner.hpp/.cpp`, `IntelXe2Submission::create_kernel_queue` | IntelXe2StackTest (engine models carry out the LRIs; an OAG stream through it) | complete for kernel contexts; user-queue batches are M5 |
| everything else | | | not started (checklist) |

## Never run on hardware

Nothing of this unit has run on an Intel GPU, and no QEMU machine models one. Every part is checked against register models written
from the document. No kernel image reaches the unit yet: it has its registration line, but it is not in `Units.list`.

## Open gaps

| Gap | Cause |
|---|---|
| xe topology mask sizes | 17 names the masks but not their lengths. The unit reports 4 bytes per Xe-core fuse word (12, or 16 on 35.11), 4 bytes of SIMD16 EU mask, and the L3 mask as 7.4 lays the banks out: 8 bytes on 20.xx (four banks for each of 16 nodes), 4 on 35.xx, and on 30.xx 4 bytes per node up to the highest fused one; a 30.xx part with a node above 7 (more than 32 bytes) is refused (`NoSpace`) rather than cut, since IntelMem's `XeTopologyMask` holds 32 bytes. The media GT reports zero Xe-core and EU masks and no L3 mask. |
| xe facts: choices | The document does not say whether local memory needs 64 KiB pages on Battlemage or Crescent Island; the unit reports 4 KiB (its page tables map local memory with 4 KiB entries, 9.3, and `IntelXe2Vram` allocates in 4 KiB pages). OA capabilities are base, buffer size, OAM and the GT id (IntelXe2Oa has no sync objects or wait-for-N-reports). The rule for imported dma-bufs (`l2_flush_opt`) is not in 9.5 for these parts: left off. |
| OA: engineless units | 13.2.3 step 7 runs the configuration "on a kernel context of the unit's engine", but the SAG and MERT units have no engines (13.2.1). The unit takes the first engine attached to the unit, else the first engine of the same GT that has a unit, which is what Linux `xe_oa_assign_hwe` does (read in the reference tree to settle the point, not copied). |
| OA: newer Linux close | The document says bit 4 of `OAM_COMPRESSION_T3_CONTROL` is never cleared; the Linux tree in `reference/` (newer than the document) clears it at close and also toggles `ROW_CHICKEN2` DOP gating around OAG streams. The unit follows the document. Which GT version 13.2's "version 30" and "GT versions below 35" mean is read as: the device's graphics version for the latency bit (as Linux's `GRAPHICS_VER`), the stream's own GT version for `RPM_CONFIG1`. |
| OA: other PEC layouts | 13.2.2 gives counter offsets only for `PEC64u64` and the two media formats. `oa_report_counter` refuses the other eight PEC formats (the header still decodes); user space reads them raw. |
| OA: compute select at disable | 13.2.4 says disabling "writes the same registers with the enable bits cleared"; the engine select written to OAG's control register by MMIO before a compute context's batch is written again before the disabling batch (the select is not an enable bit), after the control register was cleared. |
| Parallel meeting protocol | 10.2 and GuCHuC.md 10.4 give the parallel scratch area's go dword (+128) and the children's join cache lines (+192 + 64 (i - 1)) and who writes them, not the commands. The unit's protocol (IntelXe2Jobs.hpp): each child writes the job's number into its join dword and waits for go; the parent waits for every join, writes go, runs its batch, then waits for each child's done dword (byte 8 of its line, written by the child's post-sync `MI_FLUSH_DW` after its batch) before its fence, sequence number and interrupt. Start and end use separate dwords because a finished child may already announce the next job before the parent has seen it finish. Registration clears the area; the backend then sets every point to the number before the oldest pending job, so a job run again after a reset meets afresh. How Linux encodes it was not looked up. |
| Parallel placement | The document says the children run on "the next" engines; the unit puts child i on logical instance k + i of the parent's instance k and accepts a parent mask only where every child's instance exists (no mask: every instance that fits). Rings are at most 16 KiB (the work item's 11-bit qword tails). |
| Removed group positions | GuCHuC.md 10.8 does not say when the GuC stops reading a position that a sync removed. A removed secondary's context memory is kept, parked in the primary (at most 64), until the group itself is deregistered. |
| Group bans | A secondary cannot be preempted or reset alone (only the primary has a GuC id), so its job timeout bans the whole group; NOTIFY_MULTI_QUEUE_CGP_CONTEXT_ERROR names only the primary and bans the whole group too. |
| Primary priority after registration | IntelUc's `group_update` refuses position 0, so the primary's own group priority can only be set before its first job (`set_group_priority` returns BadArgument after). Changing it later would need a group-page rewrite of position 0 in GuCHuC; not asked for yet. |
| Migration VM layout | 9.8 fixes the identity map (256 GiB) and the 48 reserved tables but not where the rest sits. The unit maps the reserved tables themselves at 1 GiB (so the update batch writes them through the VM with `MI_STORE_DATA_IMM`, the batch itself running from the GGTT), a zeroed 8 KiB CCS source at 1 GiB + 1 MiB, and the window the tables map at 2 GiB, split into source (20 tables), destination (20) and CCS data (8). Where Linux keeps them was not looked up. |
| Migration identity map pages | 9.8 says "1 GiB (or 2 MiB) entries" without the rule; the unit maps with the largest pages that fit (1 GiB, then 2 MiB, then smaller for a size that is not 2 MiB aligned). The tables live in system memory (`DmaBuffer`), not in local memory. |
| CCS clear | 9.8 allows "a CCS copy from a zeroed source or, with the indirect access type, a write of zeros"; the unit always copies from its zeroed direct source to the indirect destination (the form 10.7 gives). |
| Linear row pitch | 11.1 gives no row-pitch alignment for linear surfaces beyond the image alignment (128 bytes across); the unit uses that. |
| X tiling layout | 11.1 allows X tiling for 2D (legacy display) but gives neither its tile nor its alignment; `tile_extent` and `image_alignment` refuse it (`NoAlignment`) rather than use undocumented values. |
| 3D Tile64 deeper than one tile | 11.1 says the depth coordinate enters the swizzle; it does not say how depth beyond one tile's r extent is laid out. The unit treats each tile-deep group of depth slices as an array slice of `array pitch` rows (QPitch rounded up to the tile height, as step 3 asks for tiled 3D surfaces). |
| Barrier stage rule order | 11.1 lists "drop geometry when colour is signalled" before "replace pixel by colour when GPGPU is signalled"; the unit applies them in that order, so geometry survives a signal of GPGPU, pixel and geometry. Mesa's order was not looked up. |
| EU stall read format and areas | 13.3 gives the record layout but not how records of several Xe-cores reach user space; `IntelXe2EuStall::read` copies whole records in Xe-core order with no per-record Xe-core tag (the record has none either). The area size is Linux's fixed 512 KiB, the only one 13.3 names. A pointer distance above one area (impossible from the hardware) is treated as lost data and the area resynchronised to the write pointer. The instruction-pointer base (Instruction Base Address, units of 8 bytes) is Mesa's tool's reading only (13.3, 19.5). |
| Nova Lake S: which device IDs report graphics 30.04 and which 30.05 | Not stated by any source (document 19.4); the unit reads `GMD_ID` and treats both alike, as the document says. |
| Forcewake protocol | `IntelMemForcewake` (wave 1) waits for the acknowledge to read clear before it requests, and tries the gen 9 fallback bit on a timeout; Xe2Xe3.md 6.2 only requests and polls. The extra steps do not change a successful wake (the acknowledge is clear while the well is not requested) and only run when the wake would otherwise have failed; the unit uses the shared class rather than a second protocol. |
| Atomic poll | 6.1 says the atomic variant "busy-waits instead of sleeping". The unit uses the same back-off through `ITimeSource::delay_us`, which spins below 50 us in the kernel; a longer step may sleep there. Callers in interrupt context poll with steps of at most 10 us (`poll_atomic` caps each step at 10 us). |
| Timestamp base | 7.3 gives 83.333, 52.083 and 80 ns. The kernel has no floating point on AArch64: the unit stores them in picoseconds (83333, 52083, 80000) and converts with integers. |
| 3D device: values not in the document | The Xe2 document has no surface-format companion: the format numbers (B8G8R8A8_UNORM 0x0C0, R8G8B8A8_UNORM 0x0C7, R32..._FLOAT 0x000/0x040/0x085/0x0D8) are those of Gen9Skylake.Formats.md, the same field on every later generation. The read length of `3DSTATE_CONSTANT_ALL_DATA` is taken in 32-byte units (the Gen12 layout the tables carry), so a 64-byte register is two. The URB split puts the vertex entries after 32 KiB of push constants in 8 KiB chunks (16 KiB to the vertex stage, none to tessellation and geometry; on Xe2 and Xe3, which have no `3DSTATE_PUSH_CONSTANT_ALLOC_PS`, the pixel stage is assumed to take the rest), the shape of Gen12XeLP.md 11.2; the URB size is the hardware configuration's when the instance passes it, else `urb_default_kib` (768 / 600 KiB). VUE and SBE read lengths count pairs of 16-byte slots. The binding table pointer is an offset from the pool base and its entries offsets from the surface-state base. None of this is checked on hardware. |
| 3D device on AArch64 | `IGraphicsDevice` and the command recorder use `float`, and the AArch64 kernel is built with `-mgeneral-regs-only` (shared build configuration, not this unit's): `IntelXe2GraphicsDevice` and `IntelXe2Graphics` compile to nothing there and `graphics_device()` returns null (`graphics_status()` NotReady). Request R11. |
| Small BAR split | 9.1 says only the part under BAR 2 is CPU-visible. The stack gives that part its own allocator (objects with `NEEDS_VISIBLE_VRAM` go there) and the rest to the main one, so ordinary objects never take visible memory; Linux's TTM manager lets them use either with a preference. The page offlining of 14.5.6 step 6 reserves pages in the main allocator only. |
| 3D device: choices | Nothing is compressed (on Xe2 compression comes from the PAT index of the pages; the queue maps with the uncompressed write-back index 4). A kernel that spills is refused: scratch is a `SURFTYPE_SCRATCH` surface from Xe-HPG on, whose layout the document does not give. Buffers, images and the heap are system memory, also on discrete parts (no local-memory placement for the 3D device yet). One colour target, one vertex buffer, float vertex formats, triangle lists, LEQUAL depth, source-over blending: no feature bits. present() is refused (H1). The model of the tests (`tests/FakeIntelXe2Render3d.hpp`) lists its own assumptions at its top: they are those above plus the Tile4 order of 11.1 and the Xe2 payloads of ExecutionUnitIsa.md 11.12.1 and 11.12.6. |
| Pcode reply-loop busy retry | 6.5 says Linux retries the request-and-wait loop for 50 ms "busy-waiting with preemption disabled"; the unit runs the second loop through `ITimeSource` with 10 us steps (no preemption control exists for a unit). |
| `GSMBASE` check | Linux only asserts that the flat-CCS area lies below `GSMBASE`; the document says a new driver should treat a violation as a firmware error, which the unit does (`probe_local_memory` returns `FirmwareError`). |
| Workaround 15015404425 on Wildcat Lake | 6.1 names Lunar Lake and Panther Lake; 1.1 says Wildcat Lake is handled as Panther Lake, so the unit applies the dummy writes to Wildcat Lake below media B0 too (harmless writes to a dummy register). Whether Linux's platform check includes it is not stated. |
| Discrete ready wait pause | 6.5 gives the 180 s bound for command 0x7E but not the pause between tries; the unit uses the request loop's pause (10 us doubling), capped at the 100 ms poll step of 6.1. |
| Postcode history | 15.6 says word 1 holds "eight 8-bit postcodes", which a 32-bit word cannot; the unit decodes four from word 1 (newest in the low byte) and keeps the overflow word (2) raw. |
| Steered reads in the memory probe | `probe_local_memory` reads the flat-CCS range (0x8800, an instance-0 register of 6.3) through `IXe2SteeredRead`, implemented by `IntelXe2Steering` since pass 2. |
| Steering resting state | 6.3 asks for the multicast selector value at rest; the unit writes it at `init` under the semaphore (the semaphore is taken for every selector change, including the first). |
| MOCS on the media GT | `0x384000` lies in a media instance-0 range of 6.3, so the media table is written through the steering object like the primary one (a multicast write). |
| PAT 35.10 ATS entry | 9.5 lists the ATS value for 20/30 and 35.11 only; 35.10 is taken to use the 20/30 value 0x0F. |
| User PAT indices | 9.5 does not say whether an index below the table size that the table does not list may be bound; the unit checks every index below the count (`OutOfRange` above it) with the coherency and compression rules of 9.5, so an unlisted entry is judged by the value programmed into it. |
| Workaround 22019338487 on two GTs | When both the graphics and the media condition hold the unit counts against the primary GT's 1100 (one counter per GGTT, the stricter media value is used only when the media GT alone is affected). No listed part has both. |
| Saved list fast path | An entry whose clear mask is all ones is written without a read (nothing of the old value survives); verification still reads it back. |
| Whitelist merging | Two requests for one register merge to read/write access when their access modes differ, keep the larger range, and conflict when one denies and the other allows. |
| GGTT reservations | `reserve` takes a range for the life of the GGTT (`RangeAllocator::reserve` cannot be undone); GGTT contents after a resume that lost them are rewritten by K3, and the frequency caps of workaround 22019338487 during that restore are K1. |
| Per-process page tables (E4) | 9.3 requires the compact 32-entry tables for 64 KiB local-memory pages; `PageTableBuilder` (shared) has one table size per level, so the unit has its own table code (`IntelXe2PageTable`), with tables in a `Hive` of 4 KiB DMA buffers. |
| Compact table choice | 9.3 does not say when a compact table is used rather than 64 KiB groups in a normal table. Resolved from the Linux tree (fact only): a compact table only when the mapping covers the whole 2 MiB range with 64 KiB-aligned local memory; otherwise groups (bit 8) where the aligned 64 KiB block lies wholly inside the mapping. |
| Table-entry bit 11 | Not used on Xe2 table entries (resolved from the Linux tree); the unit never sets it. |
| Null scratch entries | Present, writable, null bit, the write-back PAT index (`null_pat_index`). Linux also sets the device-memory bit on discrete parts; the document does not, so the unit does not. Not tried on hardware. |
| 64 KiB local memory | 9.3 is ambiguous whether local memory must be mapped in 64 KiB units on every part; the unit makes it an option (`require_64k_device`, default off). |
| Reclaim abandon rules | The rules for tables that are skipped or covered whole do not arise: the unit's unmap descends into every table and lists every page (a 1 GiB page abandons the list as unsupported, 512 pages as full). |
| Access-counter region base | 9.4.3 does not state the alignment of the region base; it is not checked. |
| Idle-delay workaround order | 7.5 gives 14025941587 (minimum 5 us) and 16023105232 (below the maximum count); when both apply the unit applies 14025941587 first and 16023105232 wins (resolved from the Linux tree, fact only). |
| TD-flush frequency cap | 9.7 caps the frequency at 2600 MHz around the TD flush under 22019338487 (graphics); that condition holds only on 20.01, where the L2 flush of 16023588340 replaces the TD flush, so no listed part reaches the cap. It is implemented and tested through `IXe2FrequencyCap`; a failure to cap is counted and the flush goes ahead. |
| Interrupt handler concurrency | 14.4 does not say how polling and the interrupt routine share the handler; the selector/identity handshake must not interleave, so one handler runs at a time and a second caller returns at once (the running one handles what is pending). |
| Identity poll | 14.4 says about 100 us at most; the unit polls on `now_us` (never sleeping, interrupt context) and also stops after 4096 reads, so a stopped clock cannot hang it. A source whose identity never becomes valid is counted and dropped; the GT word is still cleared. |
| TLB invalidation requests (E5) | `IntelUc` (GuCHuC, wave 1) already builds the operation word and normalises ranges as 9.4 does; `IntelXe2Tlb` uses it rather than a second copy. |
| TLB done time-out | 9.4 derives the wait for a done message from the transport's queue depth without a value; `IntelXe2Tlb` waits 1 s by default (`kTlbDoneTimeoutUs`, the caller may choose). A GGTT invalidation whose GuC path times out does not fall back to MMIO (the request may still be in flight). |
| GuC blocks in device memory | IntelUc asks for some blocks in `DeviceLocal` memory; `IntelXe2UcGgtt` gives system memory for them on every part until the local-memory manager of F9 exists (correct, but slower for the GuC on discrete parts). `Stolen` blocks come from `IXe2StolenMemory` when one is given. |
| Golden image sizes | 10.2 gives the image size per class; the ADS needs the size with the per-process status page and the register-state size. The unit gives the status page, the image pages (`context_image_pages`) and the indirect ring state page where used, and 4096 bytes of register state (the status page's reading of GuCHuC.md 10.4). Not tried on hardware. |
| ADS engine base | The ADS gets each engine's base as 3.1 lists it (without the media GT displacement): the GuC addresses its own GT's registers. |
| Restart order | 7.2's last paragraph puts MOCS, the engine lists and the compute slices between the upload and the start of the firmware. IntelUc uploads and starts in one call, so the unit programs them before the upload (still before the start, which is what the rule protects). |
| L2FLUSH_OPT, PXP | GuCHuC.md leaves the ADS's `L2FLUSH_OPT` and PXP control to the family; Xe2Xe3.md does not name them, so both are off. |
| Order of 7.2 step 1 | The GuC object is made after the fuses are read (step 2): its `UcPlatform` needs the number of compute engines. Nothing reads the WOPCM layout earlier. |
| Device bring-up: steps the unit does not run | Step 1's PCI enable and bus mastering, step 3's BAR mapping and step 19's handler installation are the registration's (M1, not written); step 8's display probe is the display unit's (H1: only the version expected for the platform is recorded); step 16 probes the regions but the memory managers are the backend's (F9); step 17's error scan is the device's and its SoC remapper, telemetry, UID and MERT are `IntelXe2Services`' (made by the stack after probe(); the system controller is still J5's, not made); step 21's NVM and I2C are `IntelXe2Services`', late binding, OA and display their items'. The GGTT is set up before the GTs' early init (step 13 before 11): it needs nothing from them. |
| Stolen memory errors | A stolen-memory probe that fails (invalid WOPCM code, base out of range, does not fit BAR 2) leaves the device without stolen memory, as 9.1 allows; an invalid WOPCM code still fails the GGTT step, since the GuC's floor is unknown then. |
| Resume after D3cold | The GGTT is written again from its copies (K3). The frequency caps of workaround 22019338487 are not applied around that restore: it runs before SLPC is started again (step 5), with the GT clocks at their reset values. The 300 MiB default of `d3cold_vram_threshold_bytes` is Linux's (`xe_pm` VRAM threshold), not the document's: the document does not give a value. The light runtime path is the system-suspend path without eviction (the GuC stopped, interrupts off, power gating as at suspend); whether more can stay on is not said. |
| EuIsa platforms | EuIsa has no Nova Lake S or P platform: Nova Lake S is mapped to `NovaLakeU` (same graphics IP 30.04/30.05) and Nova Lake P (Xe3P, 35.10) to `Unknown` with Xe3P traits from the generation. Crescent Island (35.11) has no render engine: no shader backend. |
| Survivability and removal | The FLR of 7.1 step 14 runs only for a device that was brought up, not in survivability mode (the device waits for a firmware flash) nor after a failed probe. |
| Workaround rule reading | `generate_workarounds.py` reads the seven tables of the companion (stopping at the user-space part) and resolves each bit name through the Registers companion: the register's own field first, else a unique definition anywhere; it fails on anything it cannot read rather than guessing. A graphics IP condition matches only on the primary GT, a media IP condition only on the media GT, "device whose media IP is" on either; steppings are [from, until). Workarounds are added before tunings. |
| Workaround facts taken from the Linux tree (facts only, no code) | The companion leaves these open: the OA trigger whitelist entries are deny entries and the MERT group's third entry is its tail pointer; the discontiguous Xe-core rule (a group of Xe-cores with a hole below its highest present one); "first render or compute engine" is the lowest-numbered of rcs0 and ccs* present. |
| Context control at creation | 10.3 gives restore inhibit for a fresh image. For a context created from the golden image the unit writes the bit's mask with value 0 (restore the saved state); this is the unit's reading, not a stated value. |
| Context image facts taken from the Linux tree (facts only) | Each skeleton slot holds the register as engine base plus offset (with the engine-relative bit set as 10.3 says); the memory-interrupt `MI_LOAD_REGISTER_MEM` uses three dwords (0x50 to 0x52), and its report-pointer load names two registers, three with MSI-X (`CS_INT_VEC`); indirect ring state is used on the primary GT only; ring sizes from 4 KiB to 2 MiB (powers of two). |
| Workaround 14019789679 packet list | 10.4 names the 3D state to emit but not the packets. The list (50 packets, the order the context saves them) and the vertex-element count (34 elements, 69 dwords) are facts from the Linux tree; the lengths are the Commands companion's. The companion gives `3DSTATE_HS` 8 dwords where Linux emits 9; the unit uses the companion's 8 (not tried on hardware). |
| Migration update batch | 10.6 says the page-table update batch of a migration job starts from the GGTT; Linux starts both batches with the PPGTT bit set. The unit follows the document (`update_batch_ppgtt` false by default, settable). |
| Wildcat Lake in IntelUc | 1.1 says Wildcat Lake is handled as Panther Lake and 8.1 gives it the Panther Lake files; IntelUc's own table lists no file for its `WildcatLake` id. The unit passes Wildcat Lake to IntelUc as `PantherLake`, which gives it the files of 8.1 (and IntelUc's Panther Lake SLPC duty-cycle steps, which Xe2Xe3.md does not mention). |
| GuC minimum version | 8.1 calls 70.53.0 etc. the minimum; IntelUc accepts an older minor of the same major as "below recommended". `check_guc_release()` refuses it (`BelowMinimum`); the owner of D6 applies it to the release IntelUc read. |
| Media sub-IP flags | 1.3 says the `GMD_ID` sub-IP flags are not used by the driver; GuCHuC.md 7.1 step 6.2 uses them on a media GT of version 35 for the page-fault queues. `uc_platform()` passes them from the media `GMD_ID` (`Xe2UcOptions::media_gmd_id`). |
| Late binding: MEI client | The CSC's MEI late-binding client (`IUcLateBindMei`) does not exist in the OS (integration request R1); until it does `IntelXe2LateBind::push` is never given one and the fan table is not sent. |
| Late binding after a failure | IntelUc ends pushing for the boot after any failure; a resume from D3cold then reports NotLoaded rather than retrying (8.5 does not say whether to retry). |
| Hardware errors: SG trees | 14.5.3 and 14.5.4 are walked on a part with RAS counters reporting through the SG unit; no platform of this unit is one (Battlemage only clears, Crescent Island uses the system controller), so the trees run only in the test (mode `Trees`). Whether Battlemage implements the registers is 19.5's open question. |
| Hardware errors at load | 14.5.4 says the scan at load runs on discrete parts; the unit runs it for Battlemage (the SG path) and not for Crescent Island, whose errors come through the system controller (J5). |
| Media power gate | 15.2 enables the media power gate when "the GT has any video engine"; the unit counts vcs and vecs engines as video engines (a media GT with only vecs gets the bit). |
| Media C-state | 15.2 names `GT_CORE_STATUS` (0x138060) for the C-state; the media GT's state is read from its copy of `MTL_MIRROR_TARGET_WP1` (0x380C60 bits 12:9, 15.1) with the same encoding (0 C0, 3 C6). |
| Erase-done bit | 15.8 says "write back to clear" for debug bit 23; the register (0x101018, `GU_DEBUG`) also holds the FLR completion bit, so the unit writes bit 23 alone. |
| Flash region of one block | 15.8: "a base not below the limit means the region is absent", so a region of a single 4 KiB block (base equal to limit) reads as absent. Followed as written. |
| Flash write semantics | The flash model stores written values; NOR program semantics (bits only cleared) are not modelled, so the tests do not show that a write needs an erase first. |
| Survivability on a dead device | 15.6 enters the mode on boot status 4 or 7; an all-ones `PCODE_SCRATCH(0)` decodes as status 7. The unit fails the probe instead when the ready wait reports a dead mailbox (all-ones), and reads no scratch word. |
| Survivability: I2C interrupt | 15.6 starts the I2C controller without its interrupt in boot survivability; for runtime survivability it says nothing, and the unit leaves the running interrupt on. |
| Survivability: virtual function | 7.1 says steps 5 on are for a physical function; the unit neither waits for pcode nor enters the mode on a VF (15.6: "never on a virtual function"). |
| I2C bus speed (request R2) | 15.9 asks for fast-mode plus (1 MHz). The shared `DesignWareI2c` takes 100 or 400 kHz only and computes its clock counts from the controller's input clock, which no source gives for this controller. Until R2, `IntelXe2Services` runs the bus in fast mode (400 kHz) with the counts the firmware left in the registers, passed as explicit `Config` counts (the host test drives `DesignWareI2c` at 400 kHz over `IntelXe2I2cRegisters`). Not tried on hardware. |
| I2C register facts from the Linux tree (facts only) | 15.9 says "standard DesignWare registers": the slave-address register (0x08), the SMBus interrupt status, mask and clear registers (0xC8, 0xCC, 0xD4) and the alert bit (10) are the DesignWare databook's offsets as Linux's `designware_i2c.h` names them; the disable wait (100 polls of 25 us, then the write goes ahead) is Linux's. |
| AMC reply checks | 15.9 says the reply carries "the same 7-byte header"; like Linux the unit checks only that the header's length byte is not 0 and that the 4-byte message matches the request, then the error byte. A reason other than 1 to 5 is logged as unknown and does not wedge. The alert work runs from a thread (it waits 20 ms); INTx stays disabled until it ends. |
| Ring-frequency table | 15.1 says to send the table at start-up. Linux sends it only on parts with an LLC, which no platform of this unit is (`has_llc` is not set for any of them), so on Linux pcode never receives it here. The unit follows the document; its result is reported, and an error is not fatal (Linux only warns). Data word f << 16 | f for each 50 MHz step (the ring ratio equals the GT ratio, a fact from the Linux tree). Not tried on hardware. |
| Thermal and monitoring (K7) | 15.7 and 6.5 name the pcode commands (0x25 thermal info with sub-commands 0 to 2, 0x7C power setup, 0x7D fan speed) and the Registers companion their sub-command numbers, but neither gives the reply layouts (which bits of `PCODE_DATA0/1` hold which sensor, the power units, the CRI sentinel value). The one exception is the I1 limit of power-setup sub-commands 4 and 5 (bit 31 watts, shift 6, data bits 15:0), whose meaning is not given either. The `xe_pcode_regs.h` section of the Registers companion also lists sensor registers read by MMIO (`BMG_PACKAGE_TEMPERATURE` 0x138434, `BMG_VRAM_TEMPERATURE` 0x1382C0 and `BMG_VRAM_TEMPERATURE_N(n)` 0x138260 + 4n, `BMG_FAN_1/2/3_SPEED` 0x138140/0x138170/0x1381A0, `CRI_PACKAGE_ENERGY_STATUS` 0x138120, `CRI_PLATFORM_ENERGY_STATUS` 0x138458, the `PVC_GT0_*` energy and SKU registers), but gives no field or unit for the package temperature (the 7:0 `TEMP_MASK` is listed only for the MCHBAR `PCU_CR_PACKAGE_TEMPERATURE`), no scale for the VRAM field (bits 30:8, sign bit 31), no conversion from the fan registers to revolutions (pulses per revolution, sampling interval) and does not say which `*_POWER_SKU_UNIT` register gives Battlemage's energy unit; 15.7 itself names only the mailbox. Not implemented (`probe()` reports -1 for the temperature); needs those layouts added to the document. |
| Frequency drop wait | 9.7 says to wait for the actual frequency to drop to the cap but gives no bound; `IntelXe2GtFrequency::cap_max` waits 100 ms in 10 us steps, the bound GuCHuC.md gives for the same wait (`kSlpcL2FlushWaitUs`). On a time-out the cap is taken back and the flush runs uncapped (counted by `IntelXe2Flush`). |
| User limits and the floor | 15.1 says to raise the minimum to at least 1200 MHz; it does not say what to do with a user request below it. `set_limits` refuses it (`OutOfRange`) rather than silently raising it. A change made during a cap is kept and reported `Deferred`. |
| SLPC limits at start | UcSlpc reads SLPC's soft limits from the task state; a GuC that reports none (0) is taken to run at its capabilities, so the start-up rules put RPn and RP0 in force (the floor where it applies). |
| Ring table in the GT test | The GT test's register router has no pcode model, so it runs the GT without a mailbox; the table itself is checked in IntelXe2FrequencyTest and through `IntelXe2GtFrequency` in IntelXe2GtFrequencyTest. |
| Standard sample pattern | 11.2 step 1 asks for "the standard sample pattern" without listing it. The unit uses the positions of docs/Hardware/Intel/Gen9Skylake.md 11.4 (the Direct3D standard pattern) in 0.4 fixed point. |
| Compute-engine PIPE_CONTROL | 11.2 gives step 6's `PIPE_CONTROL` as "stall + render target cache flush" and applies step 6 to the compute engine too. A compute engine has no render target cache, so its `PIPE_CONTROL` carries the CS stall alone; the render engine's carries both. |
| Context start: values the document leaves open | `STATE_BASE_ADDRESS` bases and sizes, `3DSTATE_BTD`'s buffer, timeout and ray-query limit, `CFE_STATE`'s thread count and stack-ID control, and whether Xe3 enables VRT or dynamic stack IDs at context start are parameters of `ContextStartParams` (the caller, F9 and the user interface, chooses them). The null `3DSTATE_CPSIZE_CONTROL_BUFFER` sets only SURFTYPE_NULL. `3DSTATE_CPS_POINTERS` is emitted on Xe3 and Xe3P too (it is not redefined there); whether Mesa replaces it with `3DSTATE_COARSE_PIXEL` at context start is not stated. |
| PMT window size | 14.7 gives the data window's base (0x360000) but not its size. A read may reach up to 0x373000, the next block the document names (the CSC HECI); the largest offset the table uses (0x18D8 plus a record) is far inside. |
| PMT counter widths | 14.7 calls the residencies 64-bit counters and gives the energy word's two 32-bit halves; the firmware version at 0xA0 has no stated width and is read as 64 bits like the rest (`read_counter`), the caller may read fewer bytes with `read`. |
| PMT and runtime suspend | The unit has no runtime power management yet (K3): the owner reports the state with `set_runtime_suspended`, under the PMT lock, so a read in flight finishes first. Not even the GUID register is read while suspended. |
| Crescent Island telemetry | The remapper's telemetry field exists on Crescent Island, but no source describes a PMT region there (19.3), so `IntelXe2Pmt` is Battlemage-only. |
| MERT wait | 14.7 gives the 250 ms bound but not how to wait; `invalidate_lmtt` polls the generation the interrupt finishes in 10 us steps doubling to 1 ms (thread context). A caller that finds one outstanding joins it, as 14.7 says, even though that one was started before its own LMTT change (Linux does the same). After a time-out the invalidation stays outstanding until the interrupt finishes it. |
| MERT error on a dead device | An all-ones error register is counted as a dead read: no write and no wedge (a vanished device is the owner's to detect). |
| Services: I2C clock counts | 15.9 gives no input clock for the controller, so the services never compute counts: the four counts the firmware left in the DesignWare count registers are written back as they are, with the SDA hold register; a count of 0, above 16 bits, or a dead read leaves the bus off (`Xe2I2cBusState::NoCounts`; an alert is then still cleared and INTx re-enabled after a failed request). Not tried on hardware. |
| Services: what runs in survivability mode | The remapper and telemetry, the I2C controller (without its interrupt in boot survivability) and, with FDO mode, the flash, as `IntelXe2Survivability::allowed` says; the device UID is read in either state (it is the SoC's); MERT only with the memory managers (it translates VF accesses, and no VF runs in the mode). The UID read when the high dword never repeats is not offered (`DeviceUidStatus::Inconsistent`). |
| Services: a suspend during an alert | An AMC alert taken just before a suspend is not asked about while the controller is in D3hot; it stays pending and the worker asks after the resume (15.3 and 15.9 say nothing about the overlap). |
| MERT wedge | 14.7 says to wedge "rebind and bus reset" for code 1 and unnamed codes; `IXe2WedgeSink` is thread context, so the interrupt records it and `process_pending()` declares it, once. |
| Memirq for the GSC engine | 14.6's source list has no GSC engine. The unit gives it its 14.1 bit (31, word 0) with and without MSI-X and, with MSI-X, page 6 (its instance), so its page is counted in the page total. Not tried on hardware. |
| Memirq and the PF's GuC | 14.6 gives the GuC its two addresses whenever the pages are used; IntelUc's `uc_guc_uses_memirq` says only a VF's GuC reports through memory (a PF with MSI-X keeps the GuC on vector 0's registers). The unit follows Xe2Xe3.md: `register_guc` gives both GuCs their slots and `handle` reports their bytes; the owner (C2) decides whether to call `register_guc`. |
| Memirq GGTT addresses | The context image and the report registers take 32-bit addresses; `context_setup` refuses pages above 4 GiB (the GGTT's usable range ends at 0xFEE00000, so this does not happen). |
| RAS error ids and lookups | 14.5.5 does not say which errno an unknown node or error id gives. The unit answers an unknown node with ENOENT and an error id outside 1 to 5 with EINVAL; every command checks the administrator first (EPERM). Mailbox failures without a status field map to ETIMEDOUT (no answer), EIO (unmapped window, a controller result byte, a short reply) and EPROTO (a malformed reply); a reply longer than the command's is cut by IntelUc's mailbox layer and accepted. |
| RAS netlink validation | Requests are parsed strictly, as generic netlink validates a new family: an attribute type the requests do not carry, a u32 of another size, or bytes after the last record reject the request (EINVAL). Strings in replies carry their terminating zero. Driver counters wider than 32 bits saturate at 0xFFFFFFFF in the u32 value attribute. |
| RAS threshold events | 14.5.5 sends one event for "the first class of each component". A first class whose severity is informational or whose component is the reserved value 3 has no netlink node or error id: no event is sent for that component, and later classes of the same component are not used in its place (counted as dropped). |
| PCIe error handling | 14.5.6 step 4's "MMIO enabled" step runs the recovery policy before it looks at the wedge mode, so in the mode "on any hang, no reset" a policy wedge or survivability change still happens, then the device is wedged with no recovery and disconnected. A failed PCI enable or re-probe in "slot reset" disconnects. |
| Submission: choices the document leaves open | A ring keeps 256 bytes free behind the oldest unfinished job; a queue's default policies are a 1 ms time slice and a 640 ms preemption timeout (the xe defaults; 10.5 gives no values); a virtual-engine queue (several logical instances) takes the memory-interrupt slots and the start-of-context engine base of its first engine; kill fails the queue's unfinished jobs once the GuC has disabled it; after a GT reset every unfinished job of a queue that was not banned runs again from the oldest one (15.4 step 5 says "resubmit or cancel"); a queue that cannot be registered again is torn down with the cause `Lost`. |
| Submission: a ban during a pending disable | IntelUc's `UcSubmission` clears a context's pending-disable state when a reset notification bans it, so the disable's completion that follows is not matched and the context still reads enabled. The backend sends the disable once more (with the 1 us preemption timeout); if that is lost too, `UcSubmission`'s 5 s mode-change limit asks for a GT reset. See request R4. |
| Device-memory allocator | The document fixes what is managed (9.1) and that an offlined page never returns (14.5.6); the binary buddy scheme, the 1 GiB largest block and the refusal to offline an allocated page (`ReserveFailed`) are this driver's. |
| Page offlining | 14.5.6 step 6 names the stolen GSM area; the unit treats every address of the tile above the usable memory (CCS area, DSM, GSM) as not reservable (secondary bus reset), rounds the address down to its 4 KiB page, and offlines nothing the allocator refuses. Only the decision is the driver's here: the VRAM allocator's reservation is `IXe2VramReserver`, implemented by `IntelXe2Vram`. |
| Polled operation | Without a message interrupt (no interrupt lines, no message line, or not x86-64: the AArch64 message address comes from the interrupt controller, which the services do not give) the instance runs the device polled: completions and GuC messages advance only in the backend's waits and `IntelXe2Stack::poll()`, which nothing calls periodically (no timer service in the shared layer; request R6). The host tests always take this path: `core_hardware_id` of the test kernel has no APIC id, so the MSI branch is compiled but never run. |
| Forced probe | Crescent Island and Nova Lake P are matched by the registry but refused by the factory, as Linux binds them only when forced (1.2); the services carry no force list (request R5). |
| Power loss detection | 15.3 says the GGTT is lost with D3cold but not how a driver learns that it happened; `IntelXe2Stack::state_lost` reads GGTT entry 0, which the unit always fills (scratch or a mapping, present bit set), and treats non-present or all-ones as lost. |
| Probe memory on integrated parts | `IGpuProbe::vram_bytes` reports stolen memory on Lunar Lake, Panther Lake, Wildcat Lake and Nova Lake (they have no VRAM); 0 in survivability mode, where local memory is not probed. |
| xe backend: choices and limits | Local memory is taken in power-of-two blocks (the buddy allocator's); a clear is up to 8 MiB per job (4 MiB with flat CCS) through 16 batch slots at most, a slot reused when its job has finished. Mapping a 2 MiB page and then unmapping part of it unmaps the whole record for a moment before its outer parts are mapped again: a GPU access to those parts in between faults (or reads scratch). A failed TLB invalidation keeps the removed memory until the VM is destroyed. madvise's new PAT index does not reach the backend (`invalidate_range` carries no attributes), so a zapped record is mapped again with its old PAT index (request R8). Userptr pins are taken from the calling process through `IXe2UserProcesses`, which nothing in the kernel implements yet (request R7). Long-running VMs neither wait for exec jobs before unmapping nor time their jobs out (as xe: such work is preempted by fences outside the driver). |
| Xe3 SLM encoding | 11.3 says Xe3's interface descriptor uses the `SLM_ALLOCATION_SIZE_2` encoding, but the Structures companion gives Xe3's `INTERFACE_DESCRIPTOR_DATA` the 5-bit Xe2 encoding and defines `SLM_ALLOCATION_SIZE_2` (6 bits) in xe3p only; Mesa's xe3.xml agrees with the companion (fact checked in the reference tree, no code taken). `slm_size_encoding` uses the Xe2 encoding on Xe3 and the `_2` encoding on Xe3P. The 6-bit SLM field of Xe3P's `3DSTATE_MESH_SHADER`/`_TASK_SHADER` is typed `uint` in the companion with no encoding, so the unit does not fill it. |
| Xe3/Xe3P state: choices | The document gives no alignment for `MI_SEMAPHORE_WAIT_64`'s address beyond its field (4 bytes); the unit asks 8 bytes for a 64-bit compare of memory. Post-sync destinations are asked to be aligned to what they write (8 for a timestamp, a qword or a qword atomic, else 4); the field itself has no alignment. `3DSTATE_URB_MEMORY`'s address has no stated alignment and is taken as given; a disabled packet must carry no other values. `MOCS` fields typed "nonzero" are refused at 0 where the structure writes. Push-constant sizes and offsets are raw field values (the companion gives no unit). Xe3P's `3DSTATE_3D_MODE` "enable register per thread for KSP1" bit has no mask field in the companion and is written without one. A packet absent from the Xe3P table is the Xe3 one (`3DSTATE_COARSE_PIXEL` on Xe3P). |
| Console framebuffer elsewhere | 12 gives only the Lunar Lake rule (never stolen memory) and Linux's preference for stolen memory. When stolen memory is too small the unit puts the console framebuffer in system memory (write-combined, through the GGTT) on integrated parts and in local memory on discrete ones; a framebuffer of 0 bytes is not placed in stolen memory. |
| Render PAT index of a framebuffer | 12.1 says a compressed framebuffer is mapped with a compressed PAT index. `check_scanout` also refuses the reverse (a compressed render PAT index under an uncompressed modifier, whose data the display would show raw) when the caller gives the index; an unknown index (`kNoPatIndex`) is not checked, and `flush_before_flip` then flushes. |
| Formats and layouts not checked by the scanout rules | `check_scanout` checks the single-plane layouts; semi-planar (NV12, P01x) and indexed (C8) framebuffers are refused there (`BadFormat`): no compressed form exists for them (12.1) and their plane layout is the display unit's. The display unit's check_plane still applies to every plane state (sizes, limits, position). |
| EU stall at suspend | 13.3 and 15.3 do not say what happens to an open stream across a suspend; the stack closes it (the unit's registers do not survive D3cold, and the stream holds the render and GT wells), so the reader sees NotOpen and opens it again. |
| Physical function only | The unit drives the physical function; the "not on a VF" conditions of the workarounds are always true here. |

## Integration requests

### R12: DisplaySkylakeAndLater for AArch64, and three 12.1 rules in its plane code
- File: src/Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/Driver.unit (`arch:` line);
  src/Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlane.cpp (check_plane, async_flip_allowed,
  surface_alignment)
- Change: (1) `arch: x86_64 aarch64` in the display unit's manifest (Battlemage cards sit in Arm machines), so that this unit can list
  it under `needs:` and build `IntelDisplaySklDisplayDevice` over an `IIntelDisplaySklHost` from `IntelXe2Instance` (BAR 0, the GGTT,
  the display interrupt of `GFX_MSTR_IRQ` bit 16, the stolen memory); or a statement that the display stays x86-64 only, in which case
  this unit builds it on x86-64 only (the shape Gen12XeLP's request R11 asks about too). (2) For `Tile4LnlCcs` and `Tile4BmgCcs`:
  check_plane also accepts the 2:10:10:10 and 16-bit float RGB formats (it accepts only 8:8:8:8); async_flip_allowed allows
  asynchronous flips with both; surface_alignment gives 16 KiB for a compressed plane on display 20 and later (it gives 4 KiB).
- Why: H1 and M3 (`display()` / `panel()`) and `IntelXe2Scanout`'s hand-over need the display device, and 12.1 states those rules.
- Without it: `IntelXe2Scanout` checks and fills the plane state with the 12.1 rules (16 KiB alignment included), tested in
  IntelXe2ScanoutTest (which prints a note for each rule the display unit differs on); the instance offers no display.

### R11: floating point for the 3D device on AArch64
- File: src/Graphics/Graphics3D/IGraphicsDevice.hpp (and the command recorder it uses), or the AArch64 kernel's compile flags for
  IntelXe2GraphicsDevice.cpp and IntelXe2Graphics.cpp
- Change: either an interface without `float`, or a build of those two files with floating-point registers and a kernel context that
  saves them around the calls.
- Why: the AArch64 kernel is built with `-mgeneral-regs-only` and `IGraphicsDevice` takes `float` values (G6 on AArch64).
- Without it: on AArch64 IntelXe2GraphicsDevice.hpp/.cpp and IntelXe2Graphics.hpp/.cpp compile to nothing (`INTEL_XE2_3D_DEVICE` is
  not defined) and the instance offers no `graphics_device()` there; on x86-64 it does (IntelXe2GraphicsDeviceTest, IntelXe2StackTest).

### R10: runtime power management and CPU mapping revocation for the xe interface
- File: src/Hardware/Driver/DriverRegistry.hpp (`IDriverInstance`); src/Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemXe.hpp
  (`IIntelMemXeBackend`, `IntelMemXeDevice`'s mmap fault path)
- Change: a runtime-suspend and runtime-resume call on `IDriverInstance` (or a host hook) that calls `IntelXe2Stack::runtime_suspend()`
  / `runtime_resume()` when the device is idle and cuts the power only after `Xe2RuntimePath::D3cold`; and on `IIntelMemXeBackend` a
  "pages of an object changed" callback plus a way for the mmap fault path to ask the backend for an object's current pages.
- Why: 15.3 runtime suspend, and user CPU mappings of an object the backend moved between regions (prefetch, eviction, suspend) must be
  revoked so that the next access faults in the new pages.
- Without it: the runtime-suspend paths are written and tested (IntelXe2StackTest, the light path and D3cold choice), but nothing calls
  them; a CPU mapping of a moved object is not kept up to date (the backend is not created by the registration yet, R7, so nothing
  maps one today).

### R9: OS interfaces for the flash, the I2C bus and PMT telemetry
- File: new shared interfaces next to src/Hardware/Driver/DriverRegistry.hpp (`DriverServices`)
- Change: a storage or MTD-style interface to register the flash regions (`IntelXe2Nvm` read/write/erase per region, 4 KiB erase
  blocks), an I2C-bus registry to offer `IntelXe2Services::i2c_bus()` with the endpoint's client addresses to client drivers, and a PMT
  class (telemetry and crash-log capability headers fed by `pmt_capability_headers()`, reads through `IntelXe2Pmt::read`).
- Why: 7.1 step 21 (NVM, I2C) and 14.7 (PMT) hand these parts to the OS; M1.
- Without it: the parts are probed, powered and handled (interrupts, the AMC alert, suspend), reachable through
  `IntelXe2Stack::services()` and tested in IntelXe2ServicesTest, IntelXe2NvmTest, IntelXe2I2cTest and IntelXe2SocTest, but nothing
  outside the driver uses them.

### R8: MemoryAndSubmission, pass madvise's attributes to `invalidate_range`
- File: src/Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemXe.hpp (`IIntelMemXeBackend::invalidate_range`)
- Change: give `invalidate_range` the new attributes of the range (PAT index, preferred location, atomic mode), or add a separate
  `set_range_attributes` call.
- Why: the rebind at the next exec must use the PAT index madvise set, and a preferred location must be able to move the memory
  (`IntelXe2XeBackend::invalidate_range`, gap "xe backend: choices and limits").
- Without it: the range is zapped and rebound with the PAT index of its bind (IntelXe2XeBackendTest, madvise zaps).

### R7: the kernel's `IXe2UserProcesses`
- File: a new source in the process layer (src/Process/) implementing `hardware::intel_xe2::IXe2UserProcesses`
  (src/Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2XeBackend.hpp), and the instance's hand-over of an `IntelMemXeDevice` to
  the DRM layer
- Change: a reference to the calling process, an 8-byte write into its address space from a worker thread, pinning and unpinning the
  bus addresses of a user range (pages kept resident), and a counter that changes whenever the process's mappings of pinned ranges
  change.
- Why: `IntelXe2XeBackend` needs them for userptr binds and for the user fences of binds and of `user_fence_after`; M5 cannot make the
  `IntelMemXeDevice` for user space without them.
- Without it: the backend is created only by the tests, where a process model stands in (IntelXe2XeBackendTest, IntelXe2StackTest).

### R6: a periodic poll (or a timer) for devices without interrupts, and the message address on AArch64
- File: src/Hardware/Driver/InterruptLines.hpp (`DeferredWork`, `IInterruptLines::MessageLine`)
- Change: either a timed `DeferredWork` (a period after which the routine runs although nobody signalled it), so the instance can call
  `IntelXe2Stack::poll()` every few milliseconds, or `MessageLine` carrying the message address for the platform's MSI controller (the
  GIC ITS doorbell on AArch64), so the instance can program MSI there as it does on x86-64.
- Why: `IntelXe2Instance` running polled (gap "Polled operation").
- Without it: on AArch64, and wherever no message line is handed out, completions advance only while somebody waits
  (on the host the instance tests run without a message line, so their completions advance the same way).

### R5: a force-probe list in the driver services
- File: src/Hardware/Driver/DriverRegistry.hpp (`DriverServices`)
- Change: a way for the administrator to name PCI IDs that units may bind although they are marked as forced-only (Linux's
  `force_probe` parameter), for example `bool forced(uint16_t vendor, uint16_t device)`.
- Why: the factory in `IntelXe2Registration.cpp` binds Crescent Island and Nova Lake P only when forced (1.2).
- Without it: those parts are refused (`match_pci(..., force = false)`; IntelXe2InstanceTest checks the refusal).

### R4: GuCHuC, keep a disable's completion after a ban
- File: src/Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcSubmission.cpp (`UcSubmission::ban_locked`)
- Change: keep `kUcCtxPendingDisable` through a ban, or clear `kUcCtxEnabled` on a disable completion of a banned context.
- Why: a SCHED_CONTEXT_MODE_DONE with state 0 that arrives after a CONTEXT_RESET_NOTIFICATION for the same context leaves
  `kUcCtxEnabled` set and `deregister()` refuses the context.
- Without it: the Xe2 backend sends the disable again (gap "Submission: a ban during a pending disable"; IntelXe2SubmissionTest covers the ban and
  its teardown).

### R3: the DRM RAS generic-netlink family and the gpu_health file
- File: src/Process/LinuxNetlinkMessages.cpp; the PCI layer's AER and error-recovery callbacks
- Change: a generic-netlink family `drm-ras` with the multicast group `error-report`, with the administrator check, that hands each
  do-request's attribute stream to `IntelXe2Ras::execute`, builds the dumps from `node()` / `dump_counters()` with `drm_ras_put_node` /
  `drm_ras_put_counter`, and multicasts what `IXe2RasEventSink::error_event` receives (`drm_ras_put_event`); a device attribute file
  `gpu_health` over `health_read` / `health_write` on parts with a system controller; AER and error-recovery callbacks that drive
  `IntelXe2PciRecovery` and reach the switch upstream port's configuration space for `ras_configure_upstream_aer`.
- Why: 14.5.5 and 14.5.6 step 5 report RAS counters and events to user space.
- Without it: the counters, events and recovery policy are complete and tested (IntelXe2RasTest), but nothing outside the driver can
  query them.

### R1: an MEI client for the Battlemage CSC late-binding interface
- File: a new implementation of `hardware::intel_uc::IUcLateBindMei`
  (src/Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcLateBind.hpp; GuCHuC's own request R11)
- Change: the client over the CSC's HECI 1 at BAR 0 + 0x373000: `bound()`, the two clients by UUID (MKHI
  `e2c2afa2-3817-4d19-9d95-06b16b588a5d`, late binding `4ed87243-3980-4d8e-b1f9-6fb7c0148c4d`), their MTU, send and receive with the
  3 s time-outs.
- Why: `IntelXe2LateBind::push` / `resume` (8.5 step 4, 8.5.1).
- Without it: the fan table is loaded and checked but never pushed (IntelXe2FirmwareTest); nothing else depends on it.

### R2: fast-mode plus in the shared DesignWare I2C master
- File: src/Hardware/Bus/I2c/DesignWareI2c.hpp (`DesignWareI2c::Config`)
- Change: `bus_hz = 1000000` (fast-mode plus: the fast-speed field with the fast-mode-plus counts), and a way to keep the clock counts
  the firmware programmed when the input clock is not known.
- Why: `IntelXe2I2c`, 15.9 "Clock: fast-mode plus (1 MHz)".
- Without it: the bus runs in fast mode (400 kHz) with the counts read from the controller (open gap "I2C bus speed";
  IntelXe2I2cTest).

The unit now also links GuCHuC (`needs:` in `Driver.unit`); that is a manifest dependency, not a request.

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3 --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3 --test IntelXe2PlatformTest
python3 -I src/Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/generate_registers.py    # regenerate IntelXe2Registers.hpp
```

Regenerate the tables with `generate_registers.py`, `generate_cache_tables.py`, `generate_commands.py`, `generate_workarounds.py`,
`generate_surface_tables.py`, `generate_mesa_workarounds.py`, `generate_structures.py` and `generate_oa_configs.py` (all run with
`python3 -I` from any folder).

Tests: IntelXe2PlatformTest, IntelXe2MmioTest (threads), IntelXe2PcodeTest (threads), IntelXe2TopologyTest, IntelXe2MemoryTest,
IntelXe2SteeringTest (threads), IntelXe2CacheTest, IntelXe2GgttTest (threads), IntelXe2CommandsTest, IntelXe2GtSetupTest (threads),
IntelXe2PageTableTest (threads), IntelXe2InterruptsTest (threads), IntelXe2WorkaroundsTest (threads), IntelXe2ContextTest,
IntelXe2FirmwareTest (threads), IntelXe2HwErrorTest (threads), IntelXe2PowerTest, IntelXe2NvmTest (threads),
IntelXe2SurvivabilityTest (threads), IntelXe2ServicesTest (the worker thread and four interrupt threads; also passes under `-fsanitize=thread`, built by hand in `build/hosttmp/xe2-tsan`), IntelXe2XeBackendTest (threads), IntelXe2I2cTest (threads), IntelXe2FrequencyTest, IntelXe2GtFrequencyTest (threads), IntelXe2TlbTest (threads), IntelXe2UcTest
(threads), IntelXe2GtTest (a worker thread), IntelXe2DeviceTest, IntelXe2MigrateTest, IntelXe2RenderStateTest, IntelXe2SurfaceTest,
IntelXe2ContextStartTest, IntelXe2Xe3StateTest, IntelXe2SocTest (threads), IntelXe2MemirqTest (threads), IntelXe2EuStallTest, IntelXe2SubmissionTest (threads
and the completion worker), IntelXe2VramTest (threads), IntelXe2StackTest (the GTs' worker threads), IntelXe2InstanceTest,
IntelXe2ShaderBackendTest, IntelXe2ScanoutTest (threads; links the display unit's plane code), IntelXe2RenderQueueTest (the submission's threads), IntelXe2GraphicsDeviceTest (the submission's threads), IntelXe2RasTest (threads; also
passes under `-fsanitize=thread`, built by hand in `build/hosttmp/xe2-tsan`), IntelXe2OaTest (threads; also under
`-fsanitize=thread`), IntelXe2XeFactsTest (random fuse sets through IntelMem's DEVICE_QUERY). IntelXe2StackTest (with the OA runner's
four threads) also passes under `-fsanitize=thread` (review pass 7, `build/hosttmp/xe2-tsan/review7`). The GT and device tests join `FakeIntelXe2Device` with GuCHuC's
`FakeIntelUcGuc` and `FakeIntelUcCtGuc` through a routing register space in the test (`GMD_ID` read-only there). The device models are
`tests/FakeIntelXe2Device.hpp`, `tests/FakeIntelXe2PageWalker.hpp`, `tests/FakeIntelXe2Nvm.hpp`, `tests/FakeIntelXe2Engine.hpp`, `tests/FakeIntelXe2Pci.hpp` and
`tests/FakeIntelXe2Render3d.hpp` (the 3D pipeline, behind the rig of `tests/FakeIntelXe2XeRig.hpp`) (their assumptions are listed at
their tops).
