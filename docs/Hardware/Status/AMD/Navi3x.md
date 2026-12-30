# AMD Navi 3x and the GFX11 / GFX11.5 / GFX11.7 APUs: state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/AMD/Navi3x` (manifest `Driver.unit`, name `AmdNavi3x`, namespace
`hardware::amd_navi3x`, built for every architecture, registered as `amd-navi3x` through `register_amd_navi3x`; not yet in
`Units.list` (R1); it offers `probe()`, and with `InstanceOptions::bring_up` (`BringUpMode::kWhenPossible` by default: wherever it is
safe, see N1b-2) the bring-up of 7.1 without display and video: COMMON, GMC, IH, the PSP with every firmware image, the SMU with the swsmu start, GC with its kernel rings, SDMA, and the MES
scheduler) is written from
[docs/Hardware/AMD/Navi3x.md](../../AMD/Navi3x.md) and its companions (`Navi3x.Registers.md`, `.KernelRegisters.md`, `.Commands.md`,
`.MesApi.md`, `.GoldenRegisters.md`, `.Swizzle.md`, `.PciIds.md`). It builds on the wave-1 units AmdgpuCore (`hardware::amd_core`:
identification, discovery, generic rings, PM4/SDMA encoders, MES frames, IH, NBIO, bring-up sequencer, reset ladder) and FirmwarePspSmu
(`hardware::amd_fw`: common/gfx/mes/rlc headers, the GC 11 auto-load TOC); this unit adds what is specific to GC 11. **It has never
run on hardware or in QEMU: every part is complete only against the host register models of its tests. The unit is incomplete:
display (H1) and video (H2) are not built yet, and the end-to-end bring-up model (N2) waits on R10; command submission through the kernel queues (M3) is built on the device side (`AmdNavi3xCs`, the
`IAmdCsDevice` AmdCore's CS ioctls run on), and the render-node file that serves it to processes is part of R14; the `IGraphicsDevice` (G8) is built and tested over the kernel gfx
ring, and handing it to the 3D stack is an integration request (R16); user queues (M2) are built on the device side, and the render-node file that gives each process its queue manager is an
integration request (R14) (see the checklist).**

Wave 2 implementation pass 6 added the firmware scan-out reservation of 9.2 step 4 and turned the bring-up on by default (N1b-2), and
the `amdgpu_user_queue` = 2 mode of 16.5. `AmdNavi3xScanout` identifies the display engine from the discovery table's DCE entry through
the DisplayCore unit (now in `needs`), places DisplayCore's register table with the entry's segment bases, reads D1VGA_CONTROL (the
9 MiB VGA allocation of AmdgpuCore.md 9.2 step 4 when VGA mode is on; a DCN without the register, 3.5 and later, has no VGA block) or
the HUBP0 viewport height x the HUBPREQ0 pitch x 4, and takes AmdCore's `stolen_vram` reservation (two parts, none on a VF or with less
than 8 MiB left). The instance measures it in every start (`facts().scanout`) and keeps the larger of it and `reserved_vram_bytes` from
VRAM offset 0 (`facts().reserved_vram`, `BringUpConfig::reserved_bytes`). `InstanceOptions::bring_up` is now a `BringUpMode`: `kOff`,
`kWhenPossible` (the default: the bring-up runs where it is safe, i.e. with a measured scan-out or the option, a CPU byte view of VRAM and
a firmware source, and the GPU is left probe-only with the reason in `status()` otherwise; a bring-up that starts and fails still fails
`start()`), `kRequired` (every reason is a start failure). `InstanceOptions::queue_mode` (a `QueueMode`, replacing `user_queues`) gives
mode 2: `BringUpConfig::kernel_queues_disabled` reaches the GC block (one gfx ring, no compute ring) and the MES block (SET_HW_RESOURCES
gives the MES every VMID but 0 on both hubs, 9.1), the instance builds the user queues and not the kernel-queue command submission of
step 14, and INFO's HW_IP_INFO offers no kernel ring (`submission_rings`). Host tests: AmdNavi3xScanoutTest (new: every DCN of the
family, VGA, HUBP, refusals, random and bit-flipped registers, a dead device), new cases in AmdNavi3xInstanceTest
(`test_scanout_reservation`, the modes), AmdNavi3xMesBlockTest (`test_kernel_queues_disabled`), AmdNavi3xBringUpTest
(`test_kernel_queues_disabled`), AmdNavi3xInfoTest (`submission_rings`). AmdNavi3xCsTest, the threaded test of pass 5, passes under
ThreadSanitizer (below).

The review after pass 6 found that the bring-up, now on by default, copied bytes through the VRAM window's uncached device mapping on
every architecture, which R9 says is correct on x86-64 only (Arm Device memory faults on unaligned accesses). The default mode now
also needs `InstanceOptions::vram_view_byte_access` (`kVramViewByteAccessSafe`, true on x86-64 only): elsewhere the GPU stays
probe-only with "VRAM window mapped uncached" until R9 gives a write-combined mapping (new case in AmdNavi3xInstanceTest).

Wave 2 implementation pass 5 added command submission through the kernel queues of 17.3 (M3): `AmdNavi3xJobRing`, AmdCore's
`ISchedulerRing` over one kernel ring, which turns a CS job of AmdCore's job store into the GC 11 frame of 10.5 (gfx / compute) or 10.7
(SDMA) on the ring's own fence timeline (`AmdNavi3xKernelRings::submit_frame`, shared with the kernel's own jobs, so the ring's hang
detection covers CS jobs too), with the VM switch of 9.5 through `AmdCoreVmidManager` on GFXHUB's VMIDs 1 to 7 (one invalidation
engine per ring), the GDS switch of 11.4, CONTEXT_CONTROL on a context switch, FRAME_CONTROL following each IB's TMZ state, PRE_ENB and
the compute VALID bit, ACQUIRE_MEM for EMIT_MEM_SYNC, the 64-bit user fence and a fence-only frame with EINVAL for what cannot be
carried; and `AmdNavi3xCs`, the `amd_core::IAmdCsDevice`: one `AmdCoreScheduler` per kernel ring, the ring table by IP type and
priority (the high-priority gfx pipe 1 and compute ring 0 of 10.3), the job store and VMID manager, and the recovery's view of the
schedulers (`IRecoverySchedulers`: a hung CS job's VMID has its waves killed by soft recovery, the job is marked guilty with ETIME or
ENODATA and its context blamed, the innocent jobs are emitted again after a queue or full reset, cancelled after lost VRAM and killed
with ENODEV when the device is lost; `AmdNavi3xKernelRings::resubmit` leaves CS jobs to their scheduler and closes the timeline with
one fence). The instance builds it as step 14 and runs its schedulers from `service_interrupts()`. `GfxJob` gained the CS-only
fields (`job_words()` bounds the frame). Host test AmdNavi3xCsTest (five kernel rings on CP and SDMA engine models: every frame
packet, VMID reuse and switch, every refusal, a stopped and a stalled ring, the shared timeline and `resubmit`, the recovery at the
queue reset, the full reset with lost VRAM and the lost device, four pushing threads), new case `test_cs_fields` in AmdNavi3xSubmitTest.

Wave 2 implementation pass 4 added the 3D device of G8 (`AmdNavi3xGraphicsDevice`, a `graphics::IGraphicsDevice`): GPU memory in
GTT chunks of 4 MiB with first-fit blocks and dedicated buffers above 2 MiB (`AmdNavi3xGdRingQueue` over `AmdNavi3xGdKernelGtt` and
`AmdNavi3xGdKernelRing`, one IB a submit as a kernel job on the gfx ring of G8a); the GFX11 draw state of 11.1 to 11.5, 11.9 and 11.14
(`AmdNavi3xGdState`: the NGG passthrough primitive shader in the GS slot for both shader ABIs of the GcnIsa unit, the 11.4 subgroup
sizing, the 11.2 late allocation, the pixel stage and its links, rasteriser, depth-stencil, blend with the RB+ (SX) registers,
viewport with quantisation, screen offset and guard band in soft-float, the draw packets); and the device itself: colour images
B8G8R8A8 / R8G8B8A8 in LINEAR with a 256-byte pitch, D32Float depth in 64KB_Z_X with an optional stencil plane, shaders through
`AmdIsaShaderBackend` (the RDNA 3 compiler on x86-64 for GFX11 / GFX11.5, the unit's compiler elsewhere and for GFX11.7), pipelines
as register lists, the attribute ring, clears drawn by the device's own shaders, the V# / T# / S# table, the end-of-pass barrier
(RELEASE_MEM with the GL2 write-back, WAIT_REG_MEM) and `present()` through the screen. `AmdNavi3xState::emit_register_writes` now
writes user-config registers past 0x31000 itself (I-UCONFIG under Open gaps). The generator `generate_render_registers.py` gained the
pipeline registers and enums the device writes.

Wave 2 third round pass 3 added the GC 11 user queues of 17.2 (M2): the user-queue MQDs of 10.3 / 10.7 from AmdCore's
`UserqMqdProperties` (`AmdNavi3xUserq`: gfx with RB_NON_PRIV, the register shadow, the CSA and the fence slot; compute without
PRIV_STATE / KMD_QUEUE, inactive, with its EOP buffer; SDMA with its CSA, the fence in f32_dbg0/1 and the IB_CNTL of instance 0; the
priorities and TMZ), and the device side every process's `amd_core::AmdCoreUserqManager` shares (`AmdNavi3xUserqDevice`: a GTT page
pool for MQDs and context pages, the 2 MiB seq64 area at the reserved VA, `AmdCoreUserqDevice`, the `IUserqMes` that goes to the MES
block's current MES and waits through a recovery, the device half of `IUserqPlatform`). User-queue end-of-pipe and SDMA fence
interrupts reach it from `AmdNavi3xInterrupts`; its watchdog and a failed removal take the full reset of 15.4
(`RecoveryTrigger::kUserQueueHang`). The instance builds it with `InstanceOptions::user_queues` (the `amdgpu_user_queue` = 1 setting).

Wave 2 review round pass 1 (after the wave 2 sixth round) added the kernel ring schedulers (`AmdNavi3xKernelRings`: one fence timeline
per kernel gfx / compute / SDMA ring, kernel jobs of up to four IBs written under the ring's lock, the slot wait, and the recovery side:
stop, hung / guilty by the job time-out of AmdgpuCore.md 10.6, fault marks, force completion, restart) and the interrupt side
(`AmdNavi3xInterrupts`: the 14.4 router with every kernel timeline bound, the sink that marks a faulting kernel ring, reads and re-arms
the hub on a VM fault and raises a fatal flag on RAS; the IH polled or, on x86-64, an MSI to the boot core with a work thread). The
instance builds both after the bring-up and after resume, and takes them down before stop and suspend.

Wave 2 review round pass 2 added the recovery of 15.4 (K7 / N1b-2i): `AmdNavi3xRecovery`, the `amd_core::IRecoveryPlatform` that walks
AmdCore's ladder (soft recovery by SQ_CMD wave kill, per-queue reset, IP soft reset, full reset by the chip's method) over the kernel
rings, and `AmdNavi3xRecoveryEngines`, its hardware side over a running bring-up: the GC block's per-queue reset (MMIO path, pipe
fallback, the other queues of a reset pipe preempted and mapped again through the KIQ, `AmdNavi3xGcBlock::reset_ring`), the GFX soft
reset with the CP restarted from 7.3 step 14 and the MES RESUME (`soft_reset`, `AmdNavi3xGcInit::restart_from`), the SDMA queue reset and
engine soft reset with the queue started again (`AmdNavi3xSdmaBlock::reset_queue` / `soft_reset`), the SMU's PrepareMp1ForReset and
reset, the POST, the GART table for the reset magic and an IB-test page. The kernel rings keep every unfinished job's IBs, so the
innocent jobs of a reset ring are written again (`resubmit`) and the guilty one is failed (`mark_failed`); the IB test of AmdgpuCore.md
10.10 runs on every ring after a full reset (`test_ib`). The instance builds the recovery with the kernel rings (step 12 of its header)
and runs it from `service_interrupts()`: a fatal error asks for the full reset, a hung or faulted ring for the ladder.

Pass 1 laid down the base: the generated GC / hub / OSSSYS / NBIO / HDP / LSDMA register headers, the golden and IMU RLC RAM tables and
the context-register extents (all from `generate_registers.py`), the chip table with every per-chip fact of sections 1, 3, 4.1 and 15,
the firmware names and the IMU / SDMA header parsers of section 8, GC register access with banked selects, and the register-only parts
of GC init (GB_ADDR_CONFIG, fixed configuration values, unit masks, TCC harvest, the constants step).

Pass 2 added the firmware load paths that do not go through the PSP: the RLC v2.0-v2.4 header, the IMU load / setup / start, the IMU RLC
RAM table with its run-time values, the backdoor auto-load buffer (TOC copy and load mask) and its start, the boot-load wait, the
instruction / data cache setup for RS64 and F32, the RS64 start and run controls, the direct register loads of CP, MES, RLC and SDMA,
the golden registers per GC version, and the PCI match table with product names (generated by `generate_pci_ids.py`).

Pass 3 added the NBIO layer of 4.3 / 7.7 / 7.11 / 7.11.4 / 7.11.5 (register sets per model, the PCIe and PCIe-port indirect pairs, SMN
and DIDT access, the soc21 common init with NBIO straps, FB enable, HDP remap, doorbell and self-ring apertures, PCIe ASPM on 4.3, the
S2A and GDC0 doorbell routing of CP, SDMA, IH, VCN and VPE, the HDP flush by register, by remapped BAR page and by PM4 / SDMA packet,
the reset-before-init check, the kernel ring doorbell slots), the RLC (clear-state buffer built from the generated context tables, its
publication and submission on gfx rings 0 and 1, safe mode with time-out, GUI idle interrupt, RLC stop / start / reset, SRM, the RLC
resume per load method) and the queue descriptors (gfx and compute MQDs, field indices generated from Navi3x.MesApi.md by
`generate_mqd.py`; the direct HQD programming; the MES pipe enable / disable / direct load, scheduler byte and version word).

Pass 4 added the VM hubs of section 9 (hub register tables per GFXHUB / MMHUB version generated by `generate_hubs.py`, VRAM location
and MC placement, hub enable and disable, fault interrupts, the TLB flush by register with the invalidation semaphore and by ring
packets, fault decode), SDMA 6 (the kernel queue start, stop, idle, ring test, preemption, queue reset, engine soft reset and the SDMA
MQD of 10.7 and 15.4), the kernel-queue job packets and the ring and IB tests of 10.5 / 10.6, and the timestamps of 15.6.

Pass 5 added the kernel queue topology and the MES scheduler start of 10.2 (SET_HW_RESOURCES and _1 with the GC 11 values, status and
context-array queries) and the kernel queue mapping through the MES or the KIQ of 10.4 (with unmap and gfx preemption); the interrupts of
section 14 (the OSSSYS 6.0 / 6.1 IH layouts for AmdCore IH, the ring plan per chip and load type, the NBIO interrupt control and IH
doorbell range, disable and resume, IH clock and SRAM gating, the client / source router with the EOP path to the kernel fence timelines,
the CP / SDMA interrupt enables); and the GFX clock and power gating and the GC resets of 15.3 / 15.4 (per-queue MMIO resets, pipe resets,
the GFX soft reset, the CP index mutex).

Pass 6 added the rendering side of section 11: the GFX11 swizzle modes, block extents and XOR address equations of Navi3x.Swizzle.md
(tables generated by `generate_swizzle.py`, every equation checked to be a bijection over its block), the DCC key and HTILE equations,
CB_COLORn_FDCC_CONTROL, the DCC image-store rules and the DRM format modifiers (list, encode, decode, import check) of 11.3; and in
`AmdNavi3xState` the image, buffer, attribute-ring and sampler-border descriptors and the colour / depth target registers of 11.4, the
GDS switch of a VMID, the attribute / tessellation / scratch rings of 11.5, RELEASE_MEM / ACQUIRE_MEM / PWS / occlusion set-up of 11.6,
the compute and graphics preambles of 11.7 (register lists merged into SET_*_REG runs), and the 16.3 rules a driver applies (export
conflict override, DRAW_OPAQUE on 11.5, no PERFCOUNTER_STOP on GFX11). Render registers come from `generate_render_registers.py`.

Wave 2 pass 1 (rework) added the GC init of 7.3 as one ordered step list with undo, suspend and resume, and its GC block for AmdCore's
bring-up sequencer (`AmdNavi3xGcInit`, the register work of every step in `AmdNavi3xGcSteps`), the bus resources of section 4
(`AmdNavi3xBars`: BAR probe, Resizable BAR growth, visible VRAM, the APU carve-out), and the driver instance with its registration
(`AmdNavi3xInstance`, `AmdNavi3xRegistration.cpp`).

Wave 2 pass 3 added what the device reports to user space (17.1) in `AmdNavi3xInfo`: the `amdgpu_user_queue` modes of 16.5 and the
user-queue engine mask, the queue work areas (gfx shadow / CSA / compute EOP / SDMA CSA) for DEV_INFO and UQ_FW_AREAS, the cache
geometry of the discovery `gc_info` table, the MALL size, and the GC 11 fields of AmdCore's `AmdInfoDeviceState`; the 16.4 shadow
binding (`emit_shadow_binding`, off by default for kernel queues); the 16.5 rule that disabled kernel queues leave one gfx ring; and TSan
runs of AmdNavi3xGcInitTest and AmdNavi3xInstanceTest.

Wave 2 pass 4 added the GC init host of 7.3 steps 8 and 14.5 to 14.7 (`AmdNavi3xGcHost`, the `IGcInitHost` of D10): the MES KIQ start
(7.5 steps 1 to 4: the MES pipes enabled or direct-loaded, the KIQ pipe's own queue built as a MES-pipe MQD from the AmdCore KIQ ring and
programmed into its HQD, the KIQ entry of `RLC_CP_SCHEDULERS`) and its stop, the legacy KIQ on ME 1 and its dequeue, the kernel ring MQDs
built from AmdCore rings (base, size, write-back slots, 4.1 doorbells, 10.3 priorities) and mapped with SET_RESOURCES / MAP_QUEUES on the
KIQ, the register ring test of the KIQ and every kernel ring, the unmap in reverse order, and the SMU firmware hand-off of step 8. The whole
GC init of 7.3 now runs end to end on the register model with real KIQ / ring CP models (AmdNavi3xGcHostTest).

Wave 2 fourth round pass 4 added the MES block of 7.1 step 10 (`AmdNavi3xMesBlock`, last in the `AmdNavi3xBringUp` list): the scheduler
pipe's ring, MQD, EOP, context, query-fence, resource and event-log memory in GTT; the pipe enabled by the block itself with the legacy
KIQ (the GC step enables both pipes with the MES KIQ, and is now handed the event log for it); the scheduler queue mapped and unmapped
with the KIQ's MAP_QUEUES / UNMAP_QUEUES on engine select 5 (`unmap_mes_scheduler_queue_kiq` is new in `AmdNavi3xQueues`); the version
word read; SET_HW_RESOURCES / _1 and QUERY_MES_STATUS (and the context array sizes) with discovery's segment bases; suspend, resume
(new ring and timeline, the context page zeroed again) and teardown. AmdNavi3xMesBlockTest runs GMC, GC and MES through `AmdCoreBringUp`
with the CP models on the KIQ and AmdgpuCore's MES model on the scheduler doorbell, the latter loading the queue from the MQD at each map.

Wave 2 third round pass 3 added the GC and SDMA blocks of 7.1 steps 7 and 8 (`AmdNavi3xGcBlock`, `AmdNavi3xSdmaBlock`) to the bring-up
list: the kernel queue memory (KIQ ring, gfx / compute rings, MQD pages, EOP buffers) in one GTT buffer, the clear-state buffer of 11.2 in
VRAM, the GFXHUB with the GART flushes of the GMC block, the whole 7.3 list with the PSP load, the CSB sent on gfx ring 0 (and
CLEAR_STATE on ring 1) after the kernel queues are mapped, and every SDMA instance's kernel queue started, routed in NBIO and ring
tested; each failure is undone and the rings give their write-back slots back at hardware fini.

Wave 2 second round pass 1 added the first half of the device bring-up of 7.1 (`AmdNavi3xBringUp`, the `amd_core::IBringUpPlatform`):
the firmware files of a PSP-loaded part read and parsed in one set (`AmdNavi3xFirmwareSet`), the firmware unit's device over this unit's
memory, NBIO pair and HDP flush (`AmdNavi3xFwDevice`, with kernel VRAM buffers in `AmdNavi3xMemory`), the PSP block over
`amd_fw::AmdFwPsp` / `AmdFwPspLoader` with the SMU image after the GC plan (`AmdNavi3xPspBlock`), the write-back page, IB pools,
firmware buffer and reset magic of the platform, the reset-before-init check of 7.2 step 6 in `start()` (now an `Optional`), and the
instance's CPU byte view of the VRAM window.

Wave 2 fifth round pass 5 added the video BIOS and the instance's reset side (`AmdNavi3xVbios`, `AmdNavi3xResetHost`, `AmdNavi3xPost`):
the image fetched through the AtomBios unit in the amdgpu order of AtomBios.md 7.1.1 from the sources the driver services can reach (the
VRAM copy, the PCI expansion ROM BAR, the SMUIO ROM port of 5.2 / 7.1.2), the VRAM copy of an un-posted discrete GPU dropped (7.4 rule 6),
the BIOS scratch base and the smc_dpm_info board table taken from it and handed to the bring-up; the `IResetHost` of the instance (the
BIOS_SCRATCH_3 engine-hung flag, PCI save / restore and bus mastering through AmdgpuCore's `AmdCorePciFunction`, the PSP bootloader wait of
FirmwarePspSmu.md 6.2 with each MP0 version's registers and retries); and the POST of AmdgpuCore.md 7.5 through the AtomBios interpreter
(ASIC_Init v2.1 after the 7.2 step 6 reset, inside the bring-up through the new `IAsicPost`, and before the bring-up when BIOS_SCRATCH_7
says the boot firmware did not post the GPU). A chip whose PSP bootloader already ran is now reset, POSTed and brought up through the
instance instead of refused.

## The existing Strix Halo driver: what it lacks

An earlier driver for one chip of this family lives outside this unit: `src/Hardware/GraphicsProcessingUnit/AMD/Soc21/*`
(`AmdGfx11Device`, `AmdGfx11Rings`, `AmdGfx11Draw`, `AmdGfx11ClearState`, `AmdGfx11Firmware`, `AmdGfx11Mes`, `AmdPsp13`, `AmdGpuVm`,
`AmdVmHub`, `AmdImageHeap`, `AmdCarveOut`, `AmdSoc21Probe`), `AMD/Rdna3/*` (ISA, compiler, emulator), `src/Graphics/Graphics3D/Gfx11`
and the AMD VCN code under `VideoCodec`. It is left untouched; this unit is the general GC 11 driver that is to replace its hardware
layer. Measured against Navi3x.md, the existing code:

- covers GC 11.5.1 (Strix Halo) only, with the PSP loading firmware: no Navi 31/32/33 (discrete, 11.0.x), Phoenix, Strix Point, Krackan,
  GC 11.5.3/11.5.4/11.5.6 or 11.7.x paths, no chip table, no external-revision or Mesa-identity rules (1.1);
- uses its own `IVcnRegisters` / `IClock` / `MmioRegion` instead of `driver::IRegisterSpace` / `driver::ITimeSource`, so it has no
  register-model host tests; registers are typed by hand (`AmdSoc21Probe.cpp`), not generated from the companion;
- sets up no interrupts (14): rings are polled; no IH ring, no CP EOP / privileged-instruction / bad-opcode interrupts, no VM fault
  handler (9.6);
- has no IMU load, no RLC backdoor auto-load and no direct register load (8.3 to 8.8), so no path for a part whose PSP does not load GC
  firmware;
- applies no golden registers per chip (16.1), no IMU RLC RAM table (8.5), no CG/PG flags (15.3), no RLC safe mode (15.2);
- has no reset (15.4: per-queue, soft, mode 1 / mode 2 by MP1) and no recovery;
- has no NBIO programming per version (15.1: S2A routing, CP doorbell ranges), no ASPM (15.5), no HDP remap (7.2);
- has no unit masks from the disable registers (7.6), no TCC harvest, no GB_ADDR_CONFIG decode used by user space;
- has no SDMA 6 direct load or SDMA queue reset (10.7), no LSDMA (13.2), no register shadowing (16.4);
- has the parts that do work on Strix Halo (PSP 13 firmware load, auto-load TOC, GFXHUB enable, KIQ, gfx/compute rings, the MES user
  queue path, the clear-state buffer, draw and dispatch tests, VM page tables, the RDNA 3 compiler) — these are the behaviour that the
  new unit must reach and then exceed before the registration moves.

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| KernelRegisters.md (955 registers + 4 supplemented), GoldenRegisters.md (golden lists, IMU RLC RAM tables), 11.2 context extents and defaults | `AmdNavi3xRegisters.hpp`, `AmdNavi3xTables.hpp` (generated by `generate_registers.py`) | AmdNavi3xChipTest | complete against the host models |
| 1.1 chips, 1.2 blocks and DCN, 3 queue topology, 4.1 doorbells, 15.1 NBIO models and straps, 15.3 CG/PG flags, 15.4 reset method | `AmdNavi3xChip.hpp/.cpp` | AmdNavi3xChipTest | complete against the host models |
| 8.1 file names, 8.2 RS64/F32 and MES version, 8.3 IMU v1.0 header, 10.7 SDMA v2.0 header | `AmdNavi3xFirmware.hpp/.cpp` | AmdNavi3xFirmwareTest | complete against the host models |
| 5/6 GC access and banked selects, 7.3 steps 4 and 9, 7.6 masks, 16.2 TCC harvest read, 16.1 golden registers | `AmdNavi3xGc.hpp/.cpp` | AmdNavi3xGcTest | complete against the host models |
| 8.3 IMU, 8.4 auto-load, 8.5 RLC RAM, 7.3 step 3 boot-load wait, 8.6 caches, 8.7 RS64 start, 8.8 direct load, 10.7 step 1 SDMA load | `AmdNavi3xFirmwareLoad.hpp/.cpp` (RLC v2 parser in `AmdNavi3xFirmware`) | AmdNavi3xFirmwareLoadTest, AmdNavi3xFirmwareTest | complete against the host models |
| Navi3x.PciIds.md device ids, product names by revision, registry patterns | `AmdNavi3xPciIds.hpp` (generated by `generate_pci_ids.py`), `AmdNavi3xPci.hpp/.cpp` | AmdNavi3xPciTest | complete against the host models |
| 5 indirect pairs, 7.2 common init, 7.3 step 14 and 15.1 doorbell routing, HDP flush, 15.5 ASPM, 15.3 NBIO clock gating, 4.1 kernel ring doorbells | `AmdNavi3xNbio.hpp/.cpp` | AmdNavi3xNbioTest (fake: `FakeAmdNavi3xNbio.hpp`) | complete against the host models, except the NBIO 7.11.4 / 7.11.5 registers (Open gaps) |
| 7.4 RLC resume, 11.2 clear-state buffer, 15.2 safe mode | `AmdNavi3xRlc.hpp/.cpp` | AmdNavi3xRlcTest | complete against the host models |
| 10.3 gfx and compute MQDs, 7.5 MES pipes and the direct HQD start | `AmdNavi3xMqd.hpp/.cpp`, `AmdNavi3xMqdLayout.hpp` (generated by `generate_mqd.py`) | AmdNavi3xMqdTest | complete against the host models; the SDMA MQD is in `AmdNavi3xSdma` |
| 9.2 VRAM location and MC placement, 9.3 / 9.4 hub enable, 9.5 TLB flush (register and ring paths), 9.6 faults | `AmdNavi3xHub.hpp/.cpp`, `AmdNavi3xHubTables.hpp` (generated by `generate_hubs.py`) | AmdNavi3xHubTest (threads) | complete against the host models, except GFXHUB 11.5.0 and MMHUB 3.4 (Open gaps) |
| 10.7 SDMA 6 start / stop / idle / ring test / preemption / SDMA MQD, 15.4 SDMA queue reset and engine soft reset | `AmdNavi3xSdma.hpp/.cpp` | AmdNavi3xSdmaTest (fake: `FakeAmdNavi3xSdma.hpp`) | complete against the host models |
| 10.5 kernel job packets, ACQUIRE_MEM, 10.6 ring tests and IB test | `AmdNavi3xSubmit.hpp/.cpp` | AmdNavi3xSubmitTest (fake: `FakeAmdNavi3xCp.hpp`) | complete against the host models |
| 15.6 timestamps, reference clock, user-readable registers | `AmdNavi3xClock.hpp/.cpp` | AmdNavi3xClockTest | complete against the host models |
| 3 kernel queue topology, 10.2 MES SET_HW_RESOURCES / _1 and scheduler start, 10.4 kernel queue map / unmap through MES or KIQ | `AmdNavi3xQueues.hpp/.cpp` | AmdNavi3xQueuesTest (fakes: `FakeAmdNavi3xCp.hpp`, AmdCore's `FakeAmdCoreMes.hpp`) | complete against the host models |
| 14.3 IH rings per OSSSYS version, NBIO interrupt control, 14.6 disable, IH CG / SRAM gating | `AmdNavi3xIh.hpp/.cpp` | AmdNavi3xIhTest | complete against the host models; OSSSYS 6.4 and NBIO 7.11.4 / 7.11.5 refused `[gap]` |
| 14.4 client / source table and router, 14.5 CP / SDMA interrupt enables, EOP to the fence timelines | `AmdNavi3xIrq.hpp/.cpp` | AmdNavi3xIhTest | complete against the host models |
| 10.5 / 10.7 kernel jobs on the kernel rings with their fence timelines (AmdgpuCore.md 10.6), the job time-out, hang / fault marks, force completion and restart for 15.4, the unfinished jobs written again after a reset with the guilty one failed, the IB test of AmdgpuCore.md 10.10 | `AmdNavi3xKernelRings.hpp/.cpp` | AmdNavi3xKernelRingsTest (CP models of `FakeAmdNavi3xCp.hpp`, a local SDMA 6 model with INDIRECT / FENCE / TRAP, four threads submitting on one ring) | complete against the host models |
| 15.4 recovery: AmdCore's ladder over the kernel rings (soft recovery, per-queue reset, IP soft reset, full reset with the blocks' suspend / resume, IB tests, VRAM lost), the hardware side over a running bring-up (GC / SDMA queue and soft resets, MES RESUME, SMU reset, POST) | `AmdNavi3xRecovery.hpp/.cpp`, `AmdNavi3xGcBlock` (`reset_ring`, `soft_reset`), `AmdNavi3xGcHost` (`reset_ring`, `forget_after_reset`), `AmdNavi3xGcInit` (`restart_from`), `AmdNavi3xSdmaBlock` (`reset_queue`, `soft_reset`) | AmdNavi3xRecoveryTest (threads: engine models on three kernel rings, a scripted hardware side, AmdCore's sequencer over recording blocks), AmdNavi3xGcBlockTest (`test_recovery`), AmdNavi3xGcHostTest (`test_reset_ring`) | complete against the host models; `AmdNavi3xRecoveryEngines` over a whole bring-up waits on N2 (R10) |
| 14.4 / 14.5 the interrupt side of a running device: the router with the kernel timelines bound, the sink (kernel ring faults, VM faults with the hub's status, RAS), IH polling and the x86-64 MSI line with its work thread | `AmdNavi3xInterrupts.hpp/.cpp` | AmdNavi3xInterruptsTest (entries through a real OSSSYS 6.0 IH ring, a fake interrupt controller, four threads polling) | complete against the host models; the line outside x86-64 is polled `[gap]` |
| 15.3 GFX clock and power gating, 15.1 HDP 6 / ATHUB 3 / MMHUB 3 clock gating, 15.4 per-queue MMIO resets, pipe resets, GFX soft reset, CP index mutex | `AmdNavi3xPower.hpp/.cpp` | AmdNavi3xPowerTest | complete against the host models; PERF clock `[gap]`; NBIO (BIF) clock gating open (K3) |
| 11.3 and Swizzle.md swizzle modes, equations, DCC / HTILE equations, FDCC control, DCC store rules, modifiers | `AmdNavi3xSurface.hpp/.cpp`, `AmdNavi3xSwizzleTables.hpp` (generated by `generate_swizzle.py`) | AmdNavi3xSurfaceTest | complete against the document; mip-tail and level layout `[gap]` |
| 11.4 descriptors and targets, GDS switch, 11.5 rings, 11.6 sync packets, 11.7 preamble, 16.3 rules | `AmdNavi3xState.hpp/.cpp`, `AmdNavi3xRenderRegisters.hpp` (generated by `generate_render_registers.py`) | AmdNavi3xStateTest | complete against the host models |
| 13.2 LSDMA 6.0 PIO copy and constant fill (split into 32 MiB pieces, status poll, error bits), memory power gating | `AmdNavi3xLsdma.hpp/.cpp` | AmdNavi3xLsdmaTest (threads) | complete against the host models; error-bit handling `[gap]` |
| 7.1 step 4 / 8.1 / 8.2 GC 11 PSP image list (RS64 or F32 CP, MES, RLC v2.x, IMU, SDMA TH0 / TH1), firmware buffer, loader options | `AmdNavi3xPspLoad.hpp/.cpp` | AmdNavi3xPspLoadTest (end to end through `amd_fw::AmdFwPspLoader` and FirmwarePspSmu's PSP model) | complete against the host models |
| 7.3 GC init as one ordered step list (plan per load type, undo on failure, suspend / resume), the GC block of AmdCore's sequencer (7.1 step 7) | `AmdNavi3xGcInit.hpp/.cpp`, `AmdNavi3xGcSteps.hpp/.cpp` | AmdNavi3xGcInitTest (threads; PSP / RS64 end to end on the GC register model) | complete against the host models; the KIQ, queue mapping, ring tests and SMU firmware steps are the host's (`IGcInitHost`, N1b) |
| 7.3 steps 8 and 14.5 to 14.7: the KIQ (MES KIQ pipe or legacy KIQ), kernel queue MQDs and mapping through the KIQ, ring tests, SMU firmware hand-off | `AmdNavi3xGcHost.hpp/.cpp` | AmdNavi3xGcHostTest (CP models of `FakeAmdNavi3xCp.hpp` on the KIQ and on each kernel ring; the 7.3 init end to end with this host, its failure at the ring tests undone, suspend / resume) | complete against the host models; the legacy KIQ's pipe / queue is the caller's (Open gaps) |
| 4 BARs, Resizable BAR, visible VRAM, APU carve-out (A7) | `AmdNavi3xBars.hpp/.cpp` | AmdNavi3xInstanceTest | complete against the host models (AmdgpuCore's `FakeAmdCorePci`) |
| 18 step 1: the driver instance (identification, BARs, discovery, facts, the 7.2 step 6 check, the VRAM byte view, the optional bring-up) and the registration with the PCI patterns of A6 (N1a) | `AmdNavi3xInstance.hpp/.cpp`, `AmdNavi3xRegistration.cpp` | AmdNavi3xInstanceTest (through DriverRegistry / DriverHost; board: `FakeAmdNavi3xBoard.hpp`) | complete against the host models as a probe, with the VBIOS, reset host and POST built in `start()`; with the bring-up the blocks' late init, the INFO answers (`info()`) attached after start and resume and detached before stop and suspend, and the VRAM-lost counter; the kernel rings and the interrupt side built after the bring-up and resume, taken down before stop and suspend; the bring-up runs by default where it is safe (`BringUpMode::kWhenPossible`, N1b-2), never yet with every block on one model (N2) |
| 17.1 the render node's INFO answers: `amd_core::IAmdInfoDevice` (DEV_INFO, HW_IP_INFO / COUNT, FW_VERSION of every GC 11 firmware, MEMORY / VRAM_GTT / VRAM_USAGE, GDS, READ_MMR_REG with the 15.6 allow list, SE / SH select and GFXOFF held, TIMESTAMP, SENSOR on the discrete SMU 13.0.0 / 13.0.7 / 13.0.10 metrics, VBIOS / VBIOS INFO, VRAM_LOST_COUNTER), detach / attach safe against concurrent queries; the facts built from discovery, GC init, the SMU and the video BIOS, and the live host over the bring-up | `AmdNavi3xInfoDevice.hpp/.cpp`, `AmdNavi3xInfoHost.hpp/.cpp` | AmdNavi3xInfoDeviceTest (through AmdCore's `amd_info_ioctl`; the GC register model; made-up firmware headers, PSP containers, pptable and ImageBuilder VBIOS; every refusal; 4 query threads while the main thread detaches and attaches 300 times) | complete against the host models; APU sensors, CRTC / VIDEO_CAPS / RAS, PCIe gen and facts looked up (Open gaps) |
| 17.1 DEV_INFO GC 11 fields, UQ_FW_AREAS work areas, 16.5 queue modes and `userq_ip_mask`, 7.6 gc_info cache geometry and MALL size, 16.3 report (L2) | `AmdNavi3xInfo.hpp/.cpp` | AmdNavi3xInfoTest (DEV_INFO byte layout through AmdCore's `build_device_info`; truncation and bit flips of the discovery binary) | complete against the host models; the DEV_INFO answer of the device instance is N1b |
| 16.4 register shadowing: SET_Q_PREEMPTION_MODE under COND_EXEC, off by default on kernel queues | `AmdNavi3xSubmit.hpp/.cpp` | AmdNavi3xSubmitTest | complete against the host models |
| 15.4 reset method choice, mode 1 (SMU, debug mailbox, PSP fallback), mode 2 with recovery, BACO, PrepareMp1ForReset | `AmdNavi3xReset.hpp/.cpp`, `AmdNavi3xResetPsp.cpp` | AmdNavi3xResetTest (threads), AmdNavi3xResetPspTest | complete against the host models; the recovery ladder platform is N1 |
| 8.1 / 8.2 and FirmwarePspSmu 7.2 step 3, 8.1 to 8.5: every file of a PSP-loaded part (CP, RLC, IMU, MES, MES KIQ, SDMA, `_sos` / `_toc`, `_ta`, SMU) read and parsed | `AmdNavi3xFirmwareSet.hpp/.cpp` | AmdNavi3xFirmwareSetTest (made-up files of `FakeAmdNavi3xFirmware.hpp`; truncation at every length, bit flips in every header byte, out of memory) | complete against the host models; the APU `_toc` layout is a guess (Open gaps) |
| FirmwarePspSmu.md 4: `IAmdFwDevice` over this unit (segment bases from discovery, SMN through the NBIO pair, HDP flush, GTT / VRAM buffers); 9.1 kernel VRAM buffers | `AmdNavi3xFwDevice.hpp/.cpp`, `AmdNavi3xMemory` | AmdNavi3xFwDeviceTest (threads) | complete against the host models |
| 7.1 step 4: the PSP block (AmdFwPsp init, image plan plus the SMU image, firmware buffer, the 7.2 load, suspend / resume) | `AmdNavi3xPspBlock.hpp/.cpp` | AmdNavi3xPspBlockTest (FirmwarePspSmu's GPU and PSP models) | complete against the host models; no TA is started (Open gaps) |
| 7.1 step 5, 15.4, FirmwarePspSmu.md 7.3 / 14.2 / 15.6 / 15.9 / 15.10: the SMU (combined power-play table, board table overlay, swsmu start, PCIe levels, DPM tables, thermal range, BACO, APU power-up, suspend / resume / unload, mode-1 / BACO / mode-2 reset, GFXOFF, MP1 events) and its sequencer block | `AmdNavi3xSmu.hpp/.cpp`, `AmdNavi3xSmuBlock.hpp/.cpp` | AmdNavi3xSmuTest (FirmwarePspSmu's PMFW model; parser truncation and bit flips, allocation failure at every index) | complete against the host models; facts looked up and WBRF refused (Open gaps) |
| 7.1 steps 1 to 5, 7, 8, 10 and 7.2 step 6: the bring-up of COMMON, GMC, IH, PSP, SMU, GC, SDMA and MES through `AmdCoreBringUp` with the device-wide platform steps, and the mode-1 reset of a dirty chip through the SMU | `AmdNavi3xBringUp.hpp/.cpp` | AmdNavi3xBringUpTest (one register model built from a discovery table; every failure undone, allocation failure at every index; the reset with a host and the POST after it, still dirty, no POST, refused, not driven; a table without SDMA refused) | partial: a successful PSP load and so the SMU / GC / SDMA / MES stages are not modelled end to end through this class (N2; AmdNavi3xGcBlockTest runs GMC, GC and SDMA, AmdNavi3xMesBlockTest GMC, GC and MES through `AmdCoreBringUp`) |
| 7.1 step 7, 7.3, 11.2: the GC block (kernel queue topology and memory, CSB in VRAM, GFXHUB, the 7.3 plan for the PSP load over `AmdNavi3xGcHost`, rings built at hardware init, suspend / resume with the CSB rewritten, clock / power gating) | `AmdNavi3xGcBlock.hpp/.cpp` | AmdNavi3xGcBlockTest (GMC, GC and SDMA through `AmdCoreBringUp` on register models with CP and SDMA engine models; MES or legacy KIQ, one ring, hung ring, every refusal, allocation failure at every index) | complete against the host models; PSP load only, assumed submission size and legacy KIQ slot (Open gaps) |
| 7.1 step 10, 7.5 (scheduler pipe 0), 10.2, 10.4: the MES block (scheduler ring, MQD, EOP, context / fence / resource / event-log pages, pipe enable with the legacy KIQ, MAP_QUEUES / UNMAP_QUEUES of the scheduler queue on the KIQ, version word, SET_HW_RESOURCES / _1, QUERY_MES_STATUS, context array sizes, suspend / resume / teardown) | `AmdNavi3xMesBlock.hpp/.cpp` | AmdNavi3xMesBlockTest (GMC, GC and MES through `AmdCoreBringUp`; CP models on the KIQ, AmdgpuCore's `FakeAmdCoreMes.hpp` on the scheduler doorbell; MES or legacy KIQ, old firmware, firmware contexts, event log, commands from four threads, failing / hung MES, stalled KIQ, no write-back slot, full GTT, every refusal, allocation failure at every index; TSan clean) | complete against the host models; the aggregated-doorbell page and the event-log size are this unit's choice (Open gaps) |
| Section 4 "Option ROM / video BIOS", AtomBios.md 5.1, 5.2, 7.1, 7.4: the image (VRAM copy, PCI expansion ROM BAR, SMUIO ROM port) in the amdgpu order, the un-posted VRAM copy dropped, the BIOS scratch base, smc_dpm_info | `AmdNavi3xVbios.hpp/.cpp` | AmdNavi3xVbiosTest (ImageBuilder images of the AtomBios unit; ROM BAR sizing and restore, the ROM port with REGS_ROM_OFFSET_CTRL, truncation at every length, bit flips, every refusal, allocation failure at every index), AmdNavi3xInstanceTest | complete against the host models; ATRM / VFCT / SPM / platform ROM not reachable (Open gaps, R11) |
| 15.4 "Mode 1" host side, FirmwarePspSmu.md 6.1 / 6.2: engine-hung flag, PCI save / restore, bus mastering, PSP bootloader wait per MP0 version | `AmdNavi3xResetHost.hpp/.cpp` | AmdNavi3xVbiosTest (MP0 13.0.0 / 13.0.4 / 15.0.0, time-out after 10 basic waits, unknown MP0, missing base), AmdNavi3xInstanceTest | complete against the host models |
| AmdgpuCore.md 7.4 / 7.5, AtomBios.md 6.1, 7.6: the POST (interpreter host over AmdCoreMmio and the PCI bus, ASIC_Init v2.1 after a reset and when not posted), `IAsicPost` of the bring-up | `AmdNavi3xPost.hpp/.cpp` | AmdNavi3xVbiosTest (ASIC_Init run on the register model, the hung flag cleared, a 1.x / missing ASIC_Init, bootloader time-out, configuration writes that keep the status bits, allocation failure at every index), AmdNavi3xBringUpTest (POST after the reset, refused without one) | complete against the host models |
| 17.2, 10.3, 10.7: user-queue MQDs (gfx, compute, SDMA) from `UserqMqdProperties`, their sizes, the shadow info, the HQD priorities | `AmdNavi3xUserq.hpp/.cpp` | AmdNavi3xUserqTest (every field of 10.3 / 10.7, every refusal with nothing written) | complete against the host models; the priority mapping is the unit's (Open gaps) |
| 9.2 step 4, AmdgpuCore.md 9.2 step 4, 12: the firmware scan-out (the DCN from the DCE entry through DisplayCore, D1VGA_CONTROL, HUBP0 viewport x HUBPREQ0 pitch) and the reservation from VRAM offset 0; the instance's bring-up modes | `AmdNavi3xScanout.hpp/.cpp`, `AmdNavi3xInstance` (`measure_scanout`, `bring_up_blocker`, `BringUpMode`) | AmdNavi3xScanoutTest (DCN 3.2.0 / 3.2.1 / 3.1.4 / 3.5, the table's bases, VGA, HUBP, no display, unknown and non-DCN engines, unknown segment bases, larger than VRAM, VF, 8 MiB left, 2000 random and bit-flipped register sets, a dead device; strict register model: nothing else read, nothing written), AmdNavi3xInstanceTest (`test_scanout_reservation`, the probe-only reasons) | complete against the host models; never read on a chip |
| 17.2, 14.4, 15.4, AmdgpuCore.md 10.11: the device side of user queues (GTT page pool, seq64 area, `AmdCoreUserqDevice`, ADD_QUEUE / REMOVE_QUEUE to the current MES held off during a recovery, the end-of-pipe / SDMA fence interrupts, the watchdog and the reset request, the device half of `IUserqPlatform`), its instance wiring | `AmdNavi3xUserqDevice.hpp/.cpp`, `AmdNavi3xInterrupts` (`set_user_queues`), `AmdNavi3xInstance` (step 13) | AmdNavi3xUserqTest (the pool over the real kernel memory with four threads; AmdCore's `AmdCoreUserqManager` end to end over AmdgpuCore's MES model: CREATE, the MQD in the pool, ADD_QUEUE, USERQ_SIGNAL and the end-of-pipe interrupt, the watchdog, FREE, no MES, a free waiting through a recovery, a hung MES), AmdNavi3xInterruptsTest (`test_user_queues`) | complete against the host models; the render-node file (R14) and the restore after a full reset (R15) are integration requests; the instance's step 13 runs only with a whole bring-up (N2) |
| 7.1 step 8, 10.7: the SDMA block (the kernel queue of every instance, NBIO doorbell route, ring tests, suspend / resume) | `AmdNavi3xSdmaBlock.hpp/.cpp` | AmdNavi3xGcBlockTest (`test_sdma`: a hung instance undone, one instance, refusals, stages out of order) | complete against the host models; SDMA trap interrupts are routed by the GC block's 7.3 step 16, their IRQ handlers are not bound (Open gaps) |
| 11.1 to 11.4, 11.9, 11.14 (Navi1x.md GFX10.3 model with the Navi3x.Registers.md layouts): the NGG primitive shader for both GcnIsa ABIs, subgroup sizing, late allocation, pixel stage, rasteriser, depth-stencil, blend with RB+, viewport / guard band / scissor in soft-float, draw packets | `AmdNavi3xGdState.hpp/.cpp` | AmdNavi3xGdStateTest | complete against the host models (formulas checked in host floats) |
| 9.1 / 10.5 (G8): GPU memory for the 3D device in GTT chunks and dedicated buffers, an IB as a kernel job on the gfx ring | `AmdNavi3xGdQueue.hpp/.cpp` | AmdNavi3xGraphicsDeviceTest (fake GTT and job ring; `AmdNavi3xKernelRings` on `FakeAmdNavi3xCp`) | complete against the host models |
| 17.3, 10.5, 10.7, 9.5, 11.4, 15.4: command submission through the kernel queues (`IAmdCsDevice`: a scheduler and job ring per kernel ring, the CS frames on the rings' fence timelines, VMIDs of GFXHUB, the ring table by priority, the recovery's scheduler hooks), the instance's step 14 | `AmdNavi3xJobRing.hpp/.cpp`, `AmdNavi3xCs.hpp/.cpp`, `AmdNavi3xSubmit` (`job_words`, the CS fields of `GfxJob`), `AmdNavi3xKernelRings` (`submit_frame`, `resubmit`), `AmdNavi3xRecovery` (`IRecoverySchedulers`) | AmdNavi3xCsTest, AmdNavi3xSubmitTest (`test_cs_fields`) | complete against the host models; the render-node file is R14; PASID mapping, SPM VMID, secure compute IBs and kernel-queue gfx shadowing are not carried (Open gaps); step 14 runs only with a whole bring-up (N2) |
| G8: the `graphics::IGraphicsDevice` (resources, shaders through `AmdIsaShaderBackend`, pipelines, command buffers, submit with clears, descriptors and the end-of-pass barrier, present) | `AmdNavi3xGraphicsDevice.hpp/.cpp` | AmdNavi3xGraphicsDeviceTest (PM4 reader over a fake queue; end to end over the kernel gfx ring) | complete against the host models; never run on a chip; not handed to the 3D stack (R16); not on AArch64 |

## Checklist

Bring-up order (section 18), small items. `[x]` done and tested against the host models, `[ ]` open, `[gap]` recorded under Open gaps.

### A. Identification and bus (1, 3, 4)

- [x] A1 Generated register headers per GC header (11.0.0, 11.0.3, 11.5.0), hubs, OSSSYS 6.0/6.1, NBIO 4.3/7.7/7.11, HDP 6, LSDMA 6;
  golden lists; IMU RLC RAM tables; context extents (`generate_registers.py`).
- [x] A2 Chip table: GC version → chip, level, APU, family, display family, LLVM/KFD target, register header, VGPRs, MALL, queue
  topology, CG/PG flags.
- [x] A3 External revision per chip (Strix Point rule), Mesa identity ranges with Hawk Point.
- [x] A4 Strap location per NBIO model, STRAP0 decode.
- [x] A5 Block models: DCN per display family and external revision (GC 11.5.4 as family 154), NBIO model, indirect pair, S2A use,
  IH doorbell range size.
- [x] A6 PCI match table and product names (Navi3x.PciIds.md, generated), matching through AmdCore identify.
- [x] A7 BARs: register, doorbell and VRAM BAR mapping (`probe_gpu_bars`, the standard probe with decoding off), resizable BAR
  (`grow_aperture` over AmdCore's `resize_frame_buffer_bar`, re-probed), visible VRAM size (`vram_window`), the APU carve-out
  (`GCMC_VM_FB_OFFSET << 24` through the MMHUB, BAR 0 when passed through).
- [x] A8 Doorbell map constants of 4.1, slot / byte / CP range values.

### B. Register access (5, 6)

- [x] B1 GC access through the per-chip header, out-of-BAR refusal, GRBM_GFX_CNTL / GRBM_GFX_INDEX selects restored.
- [x] B2 Indirect register pairs per NBIO model (PCIE index/data, RSMU), DIDT and SMC indirect access (SMC through the PCIe pair: no SMC_IND
  pair on GC 11, Open gaps).
- [x] B3 HDP flush and invalidate (doorbell write and register paths; HDP 6 needs no invalidate).
- [x] B4 Doorbell write rules (64-bit doorbells, write order after the ring write pointer), through `kernel_ring_config` and AmdCore rings.

### C. Firmware (8)

- [x] C1 File names per engine and board (rlc_1, kicker, mes_2 then mes, TOC on Navi 31 only, SDMA 6), signing variant suffix, IMU
  optional on APUs with PSP load.
- [x] C2 Header parsers: IMU v1.0, SDMA v2.0 (both threads, direct-load lengths), RS64-or-F32 choice, MES version word at 0x160.
- [x] C3 RLC v2.0-v2.4 header parts (IRAM/DRAM, RLCP/RLCV, tap delays) for the backdoor path.
- [x] C4 IMU load (IRAM/DRAM through the IMU registers) and start, wait for GFX power-up (8.3).
- [x] C5 IMU RLC RAM table programming with runtime values (AGP, FB location) (8.5).
- [x] C6 RLC backdoor auto-load: TOC copy through amd_fw autoload, BOOTLOAD_ADDR, wait (8.4).
- [x] C7 Instruction-cache setup after auto-load for PFP/ME/MEC/MES (8.6).
- [x] C8 RS64 start: pipe reset, program counters, unhalt (8.7).
- [x] C9 Direct register load of CP and SDMA firmware (8.8, 10.7 step 1).
- [x] C10 PSP load through FirmwarePspSmu: the GC 11 ucode list and order (TOC, IMU, RLC, CP, MES, SDMA). `plan_psp_images` names the
  parts (RS64 instruction images and the data image once per pipe stack; F32 PFP / ME without the jump table, MEC code and MEC jump table;
  MES and MES KIQ code and data; RLC_G, restore lists, IRAM / DRAM, RLCP / RLCV, tap delays; IMU unless an APU without the file; SDMA TH0 /
  TH1), places them 4 KiB aligned, `fill_psp_buffer` copies them and writes the `amd_fw::PspUcode` list; the loader sends them in
  microcode-ID order with AUTOLOAD_RLC after RLC_G (tested end to end on MP0 13.0.0). The TOC and the TAs come from the `_sos` / `_ta`
  containers the device bring-up (N1) loads.

### D. GC init (7)

- [x] D1 Common soc21 init (7.2): NBIO straps, FB enable, HDP remap, doorbell aperture, ASPM hand-off.
- [x] D2 Boot-load wait (RLC_RLCS_BOOTLOAD_STATUS) with time-out.
- [x] D3 GB_ADDR_CONFIG decode and the fixed configuration values (7.3 step 4).
- [x] D4 RB / SA / WGP masks and CU bitmap (7.6), TCC harvest read, TA_CNTL2 truncate mode.
- [x] D5 Constants (7.3 step 9): GRBM read time-out, DB_RING_CONTROL, SH_MEM per VMID, compute VMIDs with trap enable, GDS/GWS/OA
  clear.
- [x] D6 Golden registers per chip (16.1) through the generated tables.
- [x] D7 S2A and CP doorbell ranges per NBIO model (7.3 step 14, 15.1); NBIO 7.11.4 / 7.11.5 partly `[gap]`.
- [x] D8 RLC resume with the clear-state buffer (7.4, 11.2).
- [x] D9 MES pipe init and start (7.5 steps 1 to 4 and 6; the KIQ MAP_QUEUES of step 3 is F3, step 5 is F1).
- [x] D10 GC init sequence as one ordered step list with undo, suspend and resume, wired into the AmdCore bring-up sequencer
  (`plan_gc_init`, `AmdNavi3xGcInit`, `AmdNavi3xGfxBlock` as the kGc `IAmdBlock`, `AmdNavi3xGcSteps`). The backdoor path's RLC RAM
  table and boot-load wait run inside its auto-load step (`start_backdoor_autoload`). Tested: failure at every step with the exact
  undo order, suspend / resume through `AmdCoreBringUp`, the PSP / RS64 register sequence end to end and late failures undone.

### E. Memory management (9)

- [x] E1 VRAM location from MMHUB FB location, MC address of VRAM and the AGP aperture (9.2).
- [x] E2 MMHUB enable per version (9.3) and GFXHUB enable per GC header (9.4); GFXHUB 11.5.0 and MMHUB 3.4.x `[gap]`.
- [x] E3 VMID page-table switch and TLB flush (9.5): register path with the semaphore, firmware path through a caller's
  `IHubFirmwareFlush` (MES or KIQ write-wait), PM4 and SDMA ring paths; the PASID lookup step `[gap]`.
- [x] E4 Fault decode (status, client names per hub, IH vector) and re-arm (9.6) per hub; the IH dispatch to it is J1/J2.

### F. Command submission (10)

- [x] F1 MES SET_HW_RESOURCES / _1 with the GC 11 values (10.2), status and context-array queries (`start_mes_scheduler`).
- [x] F2 Queue descriptors (MQDs) for gfx, compute, SDMA (10.3, 10.7).
- [x] F3 Mapping kernel queues through MES or KIQ (10.4), with unmap and gfx preemption, and the MES scheduler queue on the KIQ.
- [x] F4 Kernel IB wrapper packets (10.5) and the ring and IB tests (10.6).
- [x] F5 SDMA 6 rings, queue reset and test (10.7).

### G. Rendering and compute state (11)

- [x] G1 Clear-state sequence on gfx ring 0 (11.2), and CLEAR_STATE on ring 1.
- [x] G2 GFX11 swizzle modes and address equations (11.3, Swizzle.md).
- [x] G3 DCC and HTILE rules, modifiers (11.3).
- [x] G4 Descriptors and render-target registers (11.4).
- [x] G5 Attribute, tessellation and scratch rings (11.5).
- [x] G6 RELEASE_MEM / ACQUIRE_MEM and PWS barriers (11.6).
- [x] G7 State preamble (11.7).
- [x] G8a (wave 2 review round pass 1) The kernel ring schedulers G8 sits on (`AmdNavi3xKernelRings`) and the IH router binding of the
  EOP / SDMA trap interrupts to their fence timelines (14.5, `AmdNavi3xInterrupts`), built by the instance after the bring-up.
- [x] G8 (wave 2 implementation pass 4) The `IGraphicsDevice` the 3D stack uses (`AmdNavi3xGraphicsDevice`): its resources, shaders
  through the GcnIsa unit's GFX11 backend (both register ABIs), pipelines, command buffers and submit over the gfx kernel ring of G8a
  (`AmdNavi3xGdRingQueue`), the GFX11 draw state (`AmdNavi3xGdState`) and `present()`. Tests: `AmdNavi3xGdStateTest`,
  `AmdNavi3xGraphicsDeviceTest` (over a fake queue with a PM4 reader, over a fake GTT and job ring, and end to end over
  `AmdNavi3xKernelRings` on the fake CP). The features it does not offer are refused, not faked (G-FEATURES under Open gaps); handing the
  device to the 3D stack is integration request R16. Not on AArch64 (the interface carries floats, G-ARCH).

### H. Display, video, other engines (12, 13)

- [ ] H1 DCN through the DisplayCore unit (the DCN model from A5).
- [ ] H2 VCN / JPEG / VPE through VideoCodecs (13.1).
- [x] H3 LSDMA (13.2): PIO copy and constant fill, memory power gating on 6.0.0 / 6.0.2; error-bit handling `[gap]`.

### J. Interrupts (14)

- [x] J1 IH ring programming per OSSSYS version (14.3) through AmdCore IH: 6.0 and 6.1; 6.4 `[gap]`.
- [x] J2 Client and source table (14.4); the BIF RAS (ATHUB) source `[gap]`.
- [x] J3 CP interrupt enable (14.5), SDMA trap enable, the user gfx queue doorbell lookup.
- [x] J4 Disable (14.6) and resume.
- [x] J5 EOP fence path to the fence timeline (kernel CP and SDMA rings bound to their `AmdCoreFences`; user queues and MES to the sink).

### K. Power, clocks, reset (15)

- [x] K1 NBIO doorbell routing writes (15.1).
- [x] K2 RLC safe mode enter/exit (15.2).
- [x] K3 GFX clock gating per flag (15.3; the IH CG is in `AmdNavi3xIh`); PERF clock `[gap]`. HDP 6, ATHUB 3 and MMHUB (MC) 3 clock
  gating of 15.1 (`set_hdp_clock_gating`, `set_athub_clock_gating`, `set_mmhub_clock_gating`). VCN / JPEG flags belong to VideoCodecs.
- [x] K3b NBIO (BIF MGCG / LS) clock gating of 15.3 "Common blocks": `CPM_CONTROL` gate enables and `PCIE_CNTL2.SLV_MEM_LS_EN`
  (`AmdNavi3xNbio::set_clock_gating`, NBIO 4.3 / 7.7 / 7.11.0-7.11.3; 7.11.4 `[gap]`, 7.11.5 has none).
- [x] K4 GFX power gating per flag (15.3) with RLC_PG_DELAY_3 on the APUs; VCN / JPEG / ATHUB / MMHUB PG belong to their units.
- [x] K5 Per-queue reset, MMIO path: gfx (CP_VMID_RESET under the CP index mutex), compute, SDMA, and the gfx / compute pipe resets.
  The MES RESET frame is AmdCore's `AmdCoreMes`; the remapping of the other kernel queues after a pipe reset uses F3.
- [x] K6 Soft reset: the GFX soft reset (steps 1 to 9, the busy / idle interrupts of step 1 in `CP_INT_CNTL` as 15.4 says, not the
  ring 0 copy that 14.5 gives clock gating: corrected in the review after wave 2 sixth round pass 6; step 10 is the CP restart of D9 and
  the MES RESUME) and the SDMA engine soft reset.
- [x] K7 Mode 1 / mode 2 / BACO through the SMU by MP1 version (15.4): `choose_reset_method` (with the forced option), `AmdNavi3xReset`
  (mode 1 through Mode1Reset or the debug mailbox, the PSP when the SMU has no mode-1 path; mode 2 with GfxDriverResetRecovery where the
  PMFW has it; BACO; PrepareMp1ForReset). The `amd_core::IRecoveryPlatform` that ladders per-queue reset (K5), soft reset (K6) and these
  resets is `AmdNavi3xRecovery` (N1b-2i, wave 2 review round pass 2).
- [x] K8 PCIe ASPM on NBIO 4.3 (15.5).
- [x] K9 GPU clock counter and timestamps (15.6); the SMUIO segment base comes from IP discovery.

### L. Quirks (16)

- [x] L1 TCP harvest rule (16.2): on GFX11 the step writes nothing (the document's rule), so the unit has no TCP harvest step; the active
  TCP set follows the WGP masks of D4. Whether the RLC fills `GCRD_SA*_TARGETS_DISABLE` on harvested chips is the section 19 hardware
  test (Open gaps); it changes nothing the driver writes.
- [x] L2 What user space needs for the 16.3 workarounds: Mesa picks them from the family and external revision, so DEV_INFO reports the
  identity, the VGPR count (gc_num_gprs, or the chip's physical count when the table gives none) and the discovery cache sizes unchanged
  (the Navi 33 TCP / GL1 override is Mesa's own) (`fill_device_state`, AmdNavi3xInfoTest). The driver-side state rules (export
  conflict, DRAW_OPAQUE, PERFCOUNTER_STOP) are in `AmdNavi3xState`.
- [x] L3 Register shadowing for kernel gfx queues (16.4): off by default (`kKernelGfxShadowingDefault`); the binding a kernel gfx queue
  runs when it is on: SET_Q_PREEMPTION_MODE (shadow, GDS backup, CSA, IB VMID, init flag) inside a COND_EXEC, with the alignment / VMID
  refusals (`emit_shadow_binding`); the MQD's shadow address is F2's.
- [x] L4 Kernel notes (16.5): one gfx ring with RS64, TMZ or disabled kernel queues (`QueueTopologyOptions::kernel_queues_disabled`);
  IMU mission mode on APUs / debug mode on discrete chips (C4, `imu_setup`); the `amdgpu_user_queue` modes (`queue_mode_from_setting`);
  kernel queues mapped through MES frames once the MES runs (`kernel_queue_map_path`); SR-IOV oversubscription timer 50 and the MES info
  context at the resource page + 4 KiB (F1, AmdNavi3xQueuesTest).

### M. Kernel-to-user interface (17)

- [x] M1 Device information (17.1): the GC 11 fields of `AmdInfoDeviceState` (identity with the external revision, family, SE / SA /
  backend / CU layout and bitmap, 8 hardware contexts, wave size, VGPRs, TCC count and harvest, tile-steering override 0, truncate-coord,
  TCP / SQC / GL1C / GL2C caches from `gc_info` v1.2-v1.5, MALL with the Strix Halo doubling, `userq_ip_mask`), the gfx shadow / CSA /
  EOP and SDMA CSA answers of `IAmdInfoDevice::gfx_shadow` / `sdma_csa` (`AmdNavi3xInfo`). `enabled_rb_pipes_mask_hi` needs R6 (every
  GC 11 part has at most 24 backends, so the high word is 0; a wider mask is refused). The instance answering INFO with them is N1b.
- [x] M2 (wave 2 third round pass 3) User queues (17.2) through AmdCore userq: the GC 11 MQDs of 10.3 / 10.7 for user queues
  (`AmdNavi3xUserq`), the device side (`AmdNavi3xUserqDevice`: GTT page pool, seq64 area, `AmdCoreUserqDevice`, the MES side held off
  during a recovery, the device half of `IUserqPlatform`), the user-queue interrupts of 14.4 routed to it, its watchdog and failed
  removals taking the full reset, `InstanceOptions::user_queues`. Host test AmdNavi3xUserqTest (AmdCore's manager end to end). Open,
  with their causes: the render-node file that gives each process its manager over the process VM, the GEM doorbell buffer and the
  write-pointer page (R14: a shared per-open-file object outside this unit; INFO keeps reporting no user-queue slots until then), and
  the re-adding of every queue after a full reset (`restore_user_queues`, R15: `AmdCoreUserqManager` has no way to take its queues as
  lost without REMOVE_QUEUE to a MES that no longer knows them). Since wave 2 implementation pass 6 the instance offers every
  `amdgpu_user_queue` mode (`InstanceOptions::queue_mode`): mode 2 gives the GC block one gfx ring and no compute ring, the MES every
  VMID but 0 (9.1), builds no kernel-queue command submission and offers no kernel ring in HW_IP_INFO (AmdNavi3xMesBlockTest,
  AmdNavi3xBringUpTest, AmdNavi3xInfoTest `test_kernel_queues_disabled` / `submission_rings`).
- [x] M3 (wave 2 implementation pass 5) Kernel queues exposed (17.3): `AmdNavi3xCs` (`amd_core::IAmdCsDevice`) with one
  `AmdCoreScheduler` and one `AmdNavi3xJobRing` per kernel ring, the CS frames of 10.5 / 10.7 on the kernel rings' timelines, the VM
  switch through GFXHUB's VMID manager, the GDS switch, user fences, the ring table by IP type and priority, the recovery hooks
  (guilty job, blame, re-emission, cancel, kill), the instance's step 14. Host tests AmdNavi3xCsTest and AmdNavi3xSubmitTest
  (`test_cs_fields`). Open, with their causes (Open gaps): the per-process file that runs AmdCore's CS ioctls over it (part of R14),
  the PASID mapping and SPM VMID updates (no register index in the hardware document), secure compute IBs (refused with EINVAL), kernel
  gfx shadowing (the shadow chunk is not used: no shadow buffer on kernel queues), F32 DE metadata only with a CSA.

### N. Plumbing

- [x] N1a Driver instance (`IDriverInstance` + `IGpuProbe`, `make_as`) and registration with the PCI match of A6: function check,
  decode / bus master on (and off again on stop or a failed start), BARs, discovery, GC 11 check, NBIO model, STRAP0, external
  revision, DCN model, product name, VRAM size and window; suspend / resume of the configuration space; every start() failure and
  allocation failure at every index tested.
- [x] N1b-1 The KIQ / queue / ring-test host of `IGcInitHost` (`AmdNavi3xGcHost`, 7.3 steps 8 and 14.5 to 14.7, 7.5 steps 1 to 4):
  MES KIQ and legacy KIQ start / stop, kernel MQDs from the AmdCore rings, SET_RESOURCES / MAP_QUEUES on the KIQ, ring tests with every
  ring tested and the first failure reported, unmap in reverse order, every refusal and failure path (AmdNavi3xGcHostTest).
- [x] N1b-2a (wave 2 pass 5) The kernel GPU memory and the first two blocks of 7.1 (`AmdNavi3xMemory`, `AmdNavi3xSocBlocks`,
  AmdNavi3xSocBlocksTest): the GART table (1 MiB for the 512 MiB default) and the scratch page in VRAM at the first 64 KiB boundary after
  the pre-OS reservation, written through the CPU's view of VRAM; the dummy page; GTT buffers bound with the 9.1 kernel flags, released,
  rewritten after a lost VRAM, with the VMID 0 flush of the MMHUB (and the GFXHUB once GC is up) after each change; the COMMON block
  (7.2 steps 1 to 4 at hardware init, step 5 at late init, NBIO and HDP clock gating, apertures off at fini / suspend) and the GMC block
  (9.2 VRAM location and MC windows, AmdCore geometry, the 9.3 MMHUB enable, fault interrupts at late init, rebind on resume, MMHUB / ATHUB
  clock gating), both run through `AmdCoreBringUp` (init, late init, suspend, resume, fini) with a failure at each stage and allocation
  failure tested, and 8 threads allocating and releasing at once (ASan / UBSan and TSan clean). The placement of the table is this unit's
  choice: the document says only "in video memory", and Linux puts it wherever its VRAM manager places a pinned buffer.
- [x] N1b-2b (wave 2 pass 6) The IH block of 7.1 step 3 (`AmdNavi3xIhBlock`, AmdNavi3xIhBlockTest): ring 0 (and ring 1 on the discrete
  parts) in kernel GTT memory at software init, with the two pointer-copy words after the ring in bus-address mode; the AmdCoreIhRing
  objects built at hardware init over that memory with their write-pointer slots in the platform's write-back page (`IIhWritebackSource`,
  which exists once GMC's hardware init has run); 14.3 with AmdNavi3xMemory's dummy page, GART addresses with PSP loading and bus
  addresses otherwise; IH_CLK_CTRL clock gating; SRAM power gating on (14.3) and off (`disable_sram_power_gating`, see Open gaps);
  suspend (14.6), resume, hardware fini (rings and write-back slots released, `AmdNavi3xIh::release`) and software fini (memory
  released). Run through `AmdCoreBringUp` after COMMON and GMC on NBIO 4.3 / OSSSYS 6.0 (Navi 31) and NBIO 7.11 / OSSSYS 6.1 (Strix
  Point), an entry dispatched through the ring, and each failure: an OSSSYS without a layout, no write-back page, a full one, room for
  ring 0 only, failing bus mastering, full GTT memory, stages out of order, allocation failure at every index.
- [x] N1b-2c (wave 2 second round pass 1) The PSP step and the device platform (review items N1b-2 (a) PSP part, (d), (e), (f) and the
  nit): `AmdNavi3xFirmwareSet` (every file of a PSP-loaded part read and parsed, the MES name fallback, the optional IMU / MES KIQ / TA /
  TOC files, the APU `_toc`), `AmdNavi3xFwDevice` (the firmware unit's device: discovery segment bases, SMN through the NBIO pair with a
  failure count, HDP flush, GTT buffers and kernel VRAM buffers with the VRAM-or-GTT policy of Open gaps), `AmdNavi3xPspBlock` (AmdFwPsp
  init, the GC image plan plus the SMU image in one GTT firmware buffer, the 7.2 load, suspend, resume, teardown), `AmdNavi3xBringUp` (the
  `IBringUpPlatform`: the block objects built from the discovery table, the write-back page, the three IB pools, the firmware buffer, the
  PMFW check of step 5, the reset magic, the 7.2 step 6 check with `needs_reset_before_init` now returning `Optional<bool>`), and in the
  instance the 7.2 step 6 check on discrete parts, the CPU byte view of the VRAM window and the `bring_up` option (off by default: Open
  gaps). Host tests: AmdNavi3xFirmwareSetTest, AmdNavi3xFwDeviceTest (threads), AmdNavi3xPspBlockTest, AmdNavi3xBringUpTest, and new cases
  in AmdNavi3xNbioTest and AmdNavi3xInstanceTest.
- [x] N1b-2d (wave 2 second round pass 2) The SMU step of 7.1 step 5 and the reset of 7.2 step 6 (review item N1b-2 (a)):
  `AmdNavi3xSmu` over FirmwarePspSmu's swsmu start (`AmdFwSwsmuStart` with this unit's `ISwsmuStartHooks`): the MP1 versions of GC 11
  (13.0.0 / 13.0.4 / 13.0.7 / 13.0.10 / 13.0.11, 14.0.x, 15.0.x), the PMFW check, the driver and tool tables, on the discrete chips the
  combined power-play table read from the PMFW (`parse_powerplay`, the VBIOS board table overlay `apply_board_table`, the PCIe levels
  of the SkuTable capped to the slot), the THM thermal range and interrupts, the MP1 interrupt, BACO from the platform caps, the DPM
  tables of every enabled clock, the APU power-up (GFX IMU, VCN / JPEG per instance and harvest, UMSCH, MALL), suspend (15.10, the
  tables kept), resume, unload (PrepareMp1ForUnload), the resets of 15.4 (mode 1 by the debug mailbox or Mode1Reset, BACO, mode 2) over
  `AmdNavi3xReset`, GFXOFF and the MP1 events; `AmdNavi3xSmuBlock` (the sequencer's kSmu block); in `AmdNavi3xBringUp` the block in
  the list after the PSP, its configuration from discovery (MP1, THM, VCN instances and harvest) and the caller (board table, slot
  PCIe limit, BIOS_SCRATCH_0, display), and the 7.2 step 6 reset of a dirty chip through the SMU with the caller's `IResetHost`
  (`reset_host`), checked again after it (kNeedsReset still dirty, kResetFailed). Host tests: AmdNavi3xSmuTest (new) and new cases in
  AmdNavi3xBringUpTest.
- [x] N1b-2e (wave 2 third round pass 3) The GC block of D10 with `AmdNavi3xGcHost` (`AmdNavi3xGcBlock`: ring / MQD / EOP memory from
  `AmdNavi3xMemory`, `hub_config()`, the CSB of 11.2 in VRAM and on gfx ring start, the GFXHUB joining the GART flushes) and the SDMA
  block (`AmdNavi3xSdmaBlock`), both in the `AmdNavi3xBringUp` list after the SMU (AmdNavi3xGcBlockTest, new cases in
  AmdNavi3xGcHostTest, AmdNavi3xSubmitTest and AmdNavi3xBringUpTest).
- [x] N1b-2f (wave 2 fourth round pass 4) The MES block of 7.1 step 10 (`AmdNavi3xMesBlock`, review item N1b-2 MES part): the scheduler
  pipe's queue (ME 3, pipe 0, queue 0, doorbell 0x00B) as a MES-pipe MQD mapped through the GC block's KIQ (MAP_QUEUES ME 2, engine 5)
  and unmapped at suspend and teardown, the pipe enabled here with the legacy KIQ (and halted again), the version word, SET_HW_RESOURCES
  with the GC block's topology and discovery's bases, SET_HW_RESOURCES_1 from firmware 0x52, QUERY_MES_STATUS, the context array sizes
  with firmware-kept contexts, the event log on either KIQ, in the `AmdNavi3xBringUp` list after SDMA (AmdNavi3xMesBlockTest, updated
  AmdNavi3xBringUpTest).
- [x] N1b-2g (wave 2 fifth round pass 5) The VBIOS, the reset host and the POST: `AmdNavi3xVbios` (AtomBios.md 7.1.1 amdgpu order over
  the VRAM copy, the PCI expansion ROM BAR and the SMUIO ROM port; the VRAM copy of an un-posted discrete chip dropped; atomfirmware
  required; the BIOS scratch base and the smc_dpm_info table), `AmdNavi3xResetHost` (the instance's `IResetHost`: BIOS_SCRATCH_3 bit 29,
  PCI save / restore and bus mastering, the 6.2 bootloader wait per MP0), `AmdNavi3xPost` (`IAsicPost`: ASIC_Init v2.1 after the 7.2 step 6
  reset in the bring-up, and before the bring-up when BIOS_SCRATCH_7 says the GPU is not posted), all built in `start()` and passed to
  `AmdNavi3xBringUp` (`reset_host`, `post`, `bios_scratch0_dword`, `smc_dpm_info`). New `BringUpError::kPostFailed`. Host tests:
  AmdNavi3xVbiosTest (new), new cases in AmdNavi3xBringUpTest and AmdNavi3xInstanceTest.
- [x] N1b-2h (wave 2 sixth round pass 6) The INFO answers of the device (`AmdNavi3xInfoDevice`, `AmdNavi3xInfoHost`): the
  `amd_core::IAmdInfoDevice` of AmdCore's `amd_info_ioctl` over a facts snapshot (`build_info_facts`: `fill_device_state` with GC init's
  units and harvest and discovery's gc_info and cache table, `fill_common_state` with the video BIOS's core reference clock, boot clocks
  and vram_info / integratedsysteminfo memory type and width, the SMU's DPM range, VA / PFN / fragment, GDS; the discovery IP versions
  and instances; FW_VERSION of ME / PFP / MEC / RLC and its lists / RLCP / RLCV / IMU / MES / MES KIQ / SDMA / sOS / TOC / TA / SMC;
  the pstate clocks from the pptable) and a live host (golden TSC, tested rings, kernel memory use from `AmdNavi3xMemory::vram_bytes_held`
  and the GART, GFXOFF and the 1 ms metrics cache of `AmdNavi3xSmu::read_metrics`, MES KIQ version word). READ_MMR_REG through the 15.6
  allow list with GRBM_GFX_INDEX select and GFXOFF held; SENSOR on the discrete SMU 13.0.0 / 13.0.7 / 13.0.10. `runtime_resume` holds a
  reference that `detach` waits for, so a multi-call answer never mixes two states. In the instance: the blocks' late init (with the
  reset magic) after init, the INFO answers attached after start and resume, detached before stop, suspend and release, and the
  VRAM-lost counter from the reset magic at resume. Host tests: AmdNavi3xInfoDeviceTest (new, threads), a new case in
  AmdNavi3xInstanceTest.
- [x] N1b-2i (wave 2 review round pass 2) The recovery ladder platform of K7: `AmdNavi3xRecovery` (an `amd_core::IRecoveryPlatform`
  over `AmdCoreRecovery`, `AmdCoreBringUp` and the bring-up's `amd_core::ResetMagic`) and `AmdNavi3xRecoveryEngines` (the GC block's
  `reset_ring` / `soft_reset`, the SDMA block's `reset_queue` / `soft_reset`, the SMU reset, the POST). The kernel rings keep each
  unfinished job's IBs (`resubmit`, `mark_failed`, `failed`) and run the IB test (`test_ib`). The instance builds it with the kernel rings
  (`recovery()`, `recover_if_needed()`, run by `service_interrupts()`), with the method of `choose_reset_method` and the new
  `InstanceOptions::reset_method`. Host tests: AmdNavi3xRecoveryTest (new, threads), `test_recovery` in AmdNavi3xGcBlockTest,
  `test_reset_ring` in AmdNavi3xGcHostTest, `test_resubmit` in AmdNavi3xKernelRingsTest.
- [x] N1b-2 (wave 2 implementation pass 6) The rest of the bring-up in `start()`: the firmware scan-out of 9.2 step 4 measured through
  DisplayCore's DCN registers in every start (`AmdNavi3xScanout`, `facts().scanout`) and kept from VRAM offset 0 with
  `reserved_vram_bytes` (`facts().reserved_vram`), and the bring-up on by default (`BringUpMode::kWhenPossible`: it runs where it is
  safe, the GPU is left probe-only with the reason otherwise; `kRequired` makes every reason a failure; `kOff`). Host tests:
  AmdNavi3xScanoutTest (new), AmdNavi3xInstanceTest (`test_scanout_reservation`, the registry start now probe-only for the lent
  window's missing CPU view). A start with the whole bring-up running is N2.
- [ ] N2 (partly: `AmdNavi3xGcInitTest` runs the PSP / RS64 GC init end to end on the register model; since wave 2 pass 4
  `AmdNavi3xGcHostTest` runs it with the real host, the KIQ and every kernel ring on CP models) A model of the whole GC bring-up
  for an end-to-end host test, and a multi-threaded test of the GC lock users. In wave 2 fourth round pass 4 the newer bring-up tests
(GcBlock, BringUp, Smu, PspBlock, FwDevice, FirmwareSet, GcHost, SocBlocks, IhBlock and the new MesBlock, which sends MES frames from
four threads) were built with g++ `-fsanitize=thread` and run under `setarch -R` (output in `build/hosttmp/navi3x-tsan-p4/`): no
ThreadSanitizer report. The ten threaded tests (Firmware, Nbio, Hub, Sdma, Submit,
  Clock, Queues, Ih, and since wave 2 pass 3 GcInit and Instance) pass under g++ `-fsanitize=thread` with no report. Since wave 2 second
  round pass 1 AmdNavi3xBringUpTest runs COMMON, GMC and IH on one register model built from a discovery table, up to a PSP that does not
  answer, with every failure undone; a PSP load that succeeds needs a PSP model over this unit's memory (FirmwarePspSmu's `FakeAmdFwPsp`
  reads buffers through its own fake GPU only: R10). The end-to-end model of a start with the whole bring-up running (PSP, SMU, GC,
  SDMA and MES on one model, then steps 10 to 14 of the instance) waits on that PSP model (R10). Wave 2 implementation pass 6 built
  CsTest, MesBlockTest, InstanceTest, ScanoutTest, BringUpTest, UserqTest and RecoveryTest the same way (`build/hosttmp/navi3x-tsan-p6/run.sh`):
  no ThreadSanitizer report.

## Never run on hardware

Nothing of this unit has run on a GPU. Everything is checked against register models built from the document. The items of
Navi3x.md section 19 "Needs a hardware test" all apply.

## Open gaps

| Gap | Cause |
|---|---|
| CS: PASID mapping and SPM VMID (wave 2 implementation pass 5) | `AmdNavi3xJobRing` reports neither ability to `AmdCoreVmidManager`: the hardware document gives no index for the IH PASID lookup register of a VMID nor for the RLC_SPM_MC_CNTL VMID field on GC 11, so a CS job's PASID is not written into the IH table (faults of CS jobs are reported without their PASID) and SPM_VMID (perf counters) is not switched. Needs the register facts. |
| CS: secure compute IBs (wave 2 implementation pass 5) | A compute ring has no FRAME_CONTROL; the TMZ state of a compute IB would go through the IB's own bit, which Navi3x.md 10.5 does not describe. A CS job with a secure compute IB finishes with EINVAL (a fence-only frame) and nothing of it runs. |
| CS: kernel-queue gfx shadowing (wave 2 implementation pass 5) | The CP_GFX_SHADOW chunk's shadow / CSA / GDS addresses are taken, but only the CSA is used (F32 DE metadata); the shadow-enable SET_Q_PREEMPTION_MODE of 10.5 needs a shadow buffer registered with the kernel queue's MQD, which the kernel gfx queue does not have. DE metadata is skipped without a CSA. |
| CS: the writeback-only fence flag (wave 2 implementation pass 5) | AmdCore's `fence_writeback_only` (the user fence without its interrupt) maps to no extra bit on GC 11: the user fence's RELEASE_MEM never raises an interrupt, so the flag has no effect. |
| G-FACTS: values of the 3D device the GC 11 documents leave open | Taken from other documents and recorded here rather than guessed: the sampler codes SQ_TEX_CLAMP (0 wrap, 1 mirror, 2 clamp to last texel, 3 mirror once to last texel, 6 clamp to border), SQ_TEX_XY_FILTER (0 point, 1 bilinear) and SQ_TEX_BORDER_COLOR (0 transparent black, 1 opaque black, 2 opaque white), SQ_RSRC_IMG_2D = 9 and SQ_SEL_* (0, 1, X..W = 4..7) from `Vega.Registers.md` / the Southern and Sea Islands documents (the Navi3x companions give the fields, not the codes); RSRC1 FLOAT_MODE 0xC0 (GcnShaderIsa.md MODE bits: f32 denormals flushed, f16/f64 kept) and RSRC3_GS CU_EN 0xFFFF / WAVE_LIMIT 0x3F, RSRC4_GS CU_EN 1, VGT_GS_MAX_VERT_OUT 1 from the existing Strix Halo driver (`Soc21/AmdGfx11Draw.cpp`, which runs on the Framework Desktop); late allocation from the GFX10 NGG rule of Navi1x.md 11.2 with the 1024 parameter-cache lines of Navi3x.md 11.7. The existing driver sizes subgroups 128 / 128 with PRIM_GRP_SIZE 252; this unit follows Navi1x.md 11.4 (256 / 256, PRIM_GRP_SIZE = the primitives), never checked on a chip. The RB+ (SX) registers have no GFX11 rule in the documents (Navi1x.md says they stay 0 on GFX10.1): target 0 is declared 8_8_8_8 with the 8-bit epsilon, SX_MRT0_BLEND_OPT BLEND_DISABLED without blending and the SX optimisation turned off with blending, which is always correct but may cost bandwidth. VGT_PRIMITIVE_TYPE is written with a plain SET_UCONFIG_REG (Navi3x.Commands.md gives SET_UCONFIG_REG_INDEX index 1 as reserved on GFX11). |
| G-FEATURES: what the 3D device refuses | Not offered, and refused at creation or submit rather than drawn some other way: depth bias and the other kFeature2RasterizerState state, multisampling, more than one colour target, mipmaps, arrays, cube and 3D textures, texture views, anisotropy, comparison samplers, custom border colours, formats other than B8G8R8A8 / R8G8B8A8 Unorm and D32Float (with stencil), instancing (a draw of several instances draws one: no kFeatureInstancing in DeviceInfo), per-instance attributes, separate back-face stencil, wide lines and sized points, queries, compute, streamout, geometry and tessellation shaders, HTILE and DCC compression. These are further work on the same state and descriptor code, not hardware limits. |
| G-ARCH: no 3D device on AArch64 | `graphics::IGraphicsDevice` carries floats in its structures and the AArch64 kernel is built without floating point: `AmdNavi3xGraphicsDevice` is compiled out there (`AMD_NAVI3X_GRAPHICS_DEVICE`). `AmdNavi3xGdState` and `AmdNavi3xGdQueue` build on every architecture (floats as bit patterns through `emulation::softfloat`). |
| I-UCONFIG: the shared packet table's user-config range | AmdgpuCore's `pm4::register_range(kUconfig)` ends at 0xC400 (AmdgpuCore.Packets.md), but the GC 11 user-config space is 0x30000-0x3FFFF (Navi3x.Registers.md) and the attribute ring's `SPI_GS_THROTTLE_CNTL1` is at 0x31110. `AmdNavi3xState::emit_register_writes` writes user-config packets itself with REG_OFFSET up to 0x3FFF; AmdgpuCore's table should be widened (integration request R16 lists it). |
| Registers named but not indexed by the companion | `GRBM_CNTL` and `DB_RING_CONTROL` (used by 7.3 step 9) and `CC_GC_SHADER_RATE_CONFIG` and `CC_GC_EDC_CONFIG` (entries 36 and 37 of the 11.0.3 IMU RLC RAM table) have no index in Navi3x.KernelRegisters.md. `generate_registers.py` supplements them (segment 0: 0x0DA0, 0x13BB, 0x10BC, 0x1E38, the same in the 11.0.0, 11.0.3 and 11.5.0 headers), taken from the Linux register headers; the companion should list them. |
| SR-IOV virtual functions | `AmdNavi3xCommonBlock::sw_init` refuses a VF (`BlockStatus::kVirtualFunction`) before any write: a VF's COMMON block registers the host mailbox interrupts (the soc21 xgpu mailbox), which neither Navi3x.md nor this unit describes. Running as a VF needs that mailbox documented and built. |
| Golden list conflict | Navi3x.md 16.1 says the driver applies `gc_11_0_1` and then `gc_11_0` on GC 11.0.1 / 11.0.4 and `gc_11_0` on every chip; Navi3x.GoldenRegisters.md says `gc_11_0` applies to "every other" GC. `apply_golden` follows 16.1 (the main document); the companion needs to be settled. Nothing is written under SR-IOV. |
| Facts of the load paths the document leaves open | Looked up in the Linux driver, recorded here, not transcribed. (1) The RLC LX6 core is started after its IRAM / DRAM load by `RLC_LX6_CNTL` PDEBUG_ENABLE = 1, BRESET = 0; RLCP is followed by `RLC_GPM_THREAD_ENABLE.THREAD1_ENABLE` and RLCV by `RLC_GPU_IOV_F32_CNTL.ENABLE` (`direct_load_rlc`, RLC v2.3+). (2) The Linux driver writes `RLC_LX6_IRAM_ADDR` with the version after the DRAM load; the unit writes `RLC_LX6_DRAM_ADDR`, the pattern of 8.8 (address 0, data, address = version on the same pair). Needs the hardware test. (3) The RLX6 IRAM / DRAM images (RLC v2.2+) are copied into the auto-load buffer too, not only RLC_G (8.4 names RLC_G only). (4) The Linux driver truncates an image larger than its TOC entry and leaves the RS64_PFP / RS64_ME bits out of the load mask; the unit refuses an image larger than its entry (BadImage) and sets the bit of every entry it copies, as 8.4 says. (5) The auto-load buffer size is the largest of the sum of the entries and the end of the last one (amd_fw `buffer_bytes`); Linux uses the end of entry MAX-1. The unit's size is never smaller. (6) RLC v2 header offsets are taken from the start of the file and an RLC v2.5+ header is refused (BadVersion): the document lists minors 0 to 4 only. (7) `run_gfx(stop)` on RS64 sets the halts and the pipe disables but leaves the pipe resets cleared (8.7 "set to stop" read as the halt and disable bits; a reset is pulsed only by `start_rs64`). |
| PCI table | 0x1902 (Krackan 2) has no GC version in any source (table value 0); 0x1900 / 0x1901 carry the "expected" versions of the companion (`gc_expected`). The GC version for programming comes from IP discovery; the table only names the product. |
| IMU optional | AmdCore's `imu_image_optional` makes the IMU file optional on GC 11.7 only; Navi3x.md 8.1 and 8.3 make it optional on every APU when the PSP loads firmware (with 66304 bytes assumed). This unit follows Navi3x.md (`imu_file_optional`). |
| NBIO 7.11.4 / 7.11.5 registers | The companion gives their S2A registers only; the remaining NBIF 6.3.1 / NBIO 7.11.5 indices (doorbell ranges, interrupt control) are not listed. D7 and K1 need them. |
| NBIO facts taken from the Linux headers | (the companion should list them): the NBIO 4.3 doorbell aperture enable register `RCC_DEV0_EPF0_RCC_DOORBELL_APER_EN` (segment 2, 0x00C0, bit 0) and the `LC_RX_L0S_STANDBY_EN` bit (16) of `PCIE_LC_RXRECOVER_RXSTANDBY_CNTL`, used by 7.2 and 15.5; supplemented in `generate_registers.py`. |
| NBIO 7.11.4 / 7.11.5 parts refused | Their PCIe index/data pair, doorbell aperture, HDP remap, HDP flush and EPF2_STRAP2 indices are not in the document, so `common_init`, `remap_hdp`, `hdp_flush` and `register_init` return `kAbsent` on them; 7.11.4 has no AWID for the VPE S2A entry (5), and the S2A registers of NBIO 7.11.5 are not given. D7 / K1 for these two models need the indices. |
| GDC0 routing pair | AmdCore's `AmdCoreNbio` writes the GDC0 doorbell ranges of NBIO 7.7 / 7.11 through the PCIe pair; Navi3x.md 15.1 says the PCIe-port (RSMU) pair. This unit follows Navi3x.md with its own NBIO class; AmdCore should be checked against it. |
| No SMC_IND pair on GC 11 | SMN reads and writes go through the PCIe index/data pair (with the high index where the model has one). |
| NBIO 7.7 FB enable and interrupt control | The companion lists `BIF_BX1_BIF_FB_EN` and the BX1 interrupt control for 7.7, while the main text says BX0; the unit uses the companion's registers. |
| IH SRAM power gating off | Navi3x.md 14.3 gives only the enable sequence. `disable_sram_power_gating` (the IH block's `set_power_gating(false)`, which AmdCore's suspend calls) clears the two `MEM_POWER_CTRL_EN` bits, the first step of that sequence, and leaves the deep-sleep selection, so the memories stay powered until it is enabled again. The document should say what the driver writes to turn it off. |
| RLC stop: no serdes wait | Navi3x.md 7.4 says to wait for the serdes to be idle after `RLC_CNTL` = 0, but the serdes status registers are not in the companion; the Linux GFX11 `rlc_stop` also only writes `RLC_CNTL` (looked up). `rlc_stop` writes only `RLC_CNTL`. |
| A7 BAR sizing | `driver::IPciBus` has no BAR-size query: `probe_memory_bar` sizes a BAR by the standard all-ones probe with memory decoding off; the resize is AmdCore's `AmdCorePciFunction`. The rebar option defaults to on. |
| Bring-up by default (N1b-2, wave 2 implementation pass 6) | `InstanceOptions::bring_up` defaults to `BringUpMode::kWhenPossible` (the hardware-on-by-default rule): `AmdNavi3xBringUp` (COMMON, GMC, IH, PSP, SMU, GC, SDMA, MES) runs in `start()` when the firmware scan-out was measured (or `reserved_vram_bytes` is set), the VRAM window's mapping takes byte access (x86-64 only until R9: `vram_view_byte_access`), the VRAM window has a CPU byte view and a firmware source exists; otherwise `status()` says "probe only: bring-up not safe here: <reason>". Nothing drives the display yet (H1): the boot frame buffer keeps scanning out of the reserved VRAM, and user space reaches the device only once R14 / R16 exist. A Navi 3x whose display engine the scan-out code cannot read (a DCN DisplayCore does not list, a missing register) stays probe-only rather than risk the frame buffer. A chip whose PSP bootloader already ran (7.2 step 6) is reported in `facts()` and `status()`; with the option the instance passes its `AmdNavi3xResetHost` and `AmdNavi3xPost`, so `AmdNavi3xBringUp` resets it through the SMU, POSTs it and goes on (since wave 2 fifth round pass 5). |
| VBIOS sources (wave 2 fifth round pass 5) | AtomBios.md 7.1.1 names ACPI ATRM and VFCT, SPM (located through SRAT) and the platform ROM besides the VRAM copy, the ROM BAR and the ROM port. `driver::DriverServices` offers no ACPI method call, no ACPI table lookup and no SRAT, and the boot services' PCI option ROM image is gone after ExitBootServices, so `AmdNavi3xVbios` answers "absent" for those sources and the order moves on. On an APU (VFCT first, no ROM port) this leaves the VRAM copy (the carve-out, which BAR 0 maps) and the ROM BAR. Integration request R11. The disabled-ROM sequence of 7.1.3 is amdgpu's for SI / CIK / VI only. |
| VBIOS posted test before the image (wave 2 fifth round pass 5) | 7.1.1 step 4 takes the VRAM copy only when the GPU does not need posting, but the test of 7.4 rule 6 reads BIOS_SCRATCH_7 at the scratch base that only the image's firmware_info gives. `AmdNavi3xVbios` takes the VRAM copy first, reads BIOS_SCRATCH_7 at its scratch base, and on a discrete chip drops it and tries the later sources when the bit is clear. An image that validates but whose scratch base is wrong would be trusted; needs the hardware test. |
| ASIC_Init on GC 11 (wave 2 fifth round pass 5) | AmdgpuCore.md 7.5 says GC 11.0.0 and later wait for the PSP bootloader and then run the atomfirmware ASIC_Init with the boot clocks. `AmdNavi3xPost` runs it through the AtomBios interpreter with no PLL or MC space (amdgpu has neither on any chip); what a real Navi 3x ASIC_Init table touches has not been seen (no image was run): needs the hardware test. |
| Combined power-play table (wave 2 second round pass 2) | FirmwarePspSmu.md 7.3 step 6 says the pptable comes from the SMU firmware file or the VBIOS powerplayinfo. For SMU 13.0.0 / 13.0.7 (Navi 31 / 32 / 33) neither holds it: looked up in the Linux driver (recorded, not transcribed), the driver reads `TABLE_COMBO_PPTABLE` (table 1, 0x4000 bytes) from the PMFW with TransferTableSmu2Dram, and the header layout (`smu_13_0_0_powerplay_table`: structure size u16 at 0, format revision at 2 (15), table revision at 4, the offset of the PPTable_t at 6, platform caps at 18 (HARDWAREDC 0x4, BACO 0x8, MACO 0x10), software shutdown temperature at 29) is not in the companion; the PPTable_t is copied out and, unless SCPM, the VBIOS `smc_dpm_info` (after its 4-byte ATOM header) is laid over its `BoardTable`. `AmdNavi3xSmu` does this; the document should describe the combined table. SCPM is not detected (the unit always uploads). |
| SMU facts of the APU power-up (wave 2 second round pass 2) | FirmwarePspSmu.md 7.3 step 7 names the power-up messages but not their arguments or which instances: looked up (recorded, not transcribed): VCN per non-harvested instance with the instance in bits 16 and up (PowerUpVcn0 / PowerUpVcn1 on MP1 14, PowerUpVcn elsewhere), JPEG one PowerUpJpeg 0 on MP1 13, PowerUpJpeg0 and (14.0.1 only) PowerUpJpeg1 on MP1 14, PowerUpJpeg per instance on MP1 15; PowerUpUmsch 0 on MP1 14 / 15; on 14.0.1 MALLPowerController 1 then MALLPowerState 0. The APU DPM tables (from the DPMCLOCKS table) are not built: `dpm_table` is empty on the APUs; their thermal range is not documented, so no THM interrupt is armed on an APU. |
| WBRF refused | The WIFIBAND table (`WifiBandEntryTable_t`) of SMU 13.0.0 / 13.0.7 is not in FirmwarePspSmu.TablesSmu13.md, so `SmuConfig::wbrf` (EnableUCLKShadow and the band exclusion of 7.3) is refused (kConfig); the driver table is sized without it (the combined table, 0x4000 bytes, is the largest documented table). |
| Mode 2 and PCI reset on the discrete chips | The 13.0.0 / 13.0.7 message maps have no GfxDeviceDriverReset, so `AmdNavi3xSmu::reset` answers kNotSupported for mode 2 there, and refuses a PCI reset (not a method of 15.4); BACO needs BIOS_SCRATCH_0 (`bios_scratch0_dword`). |
| APU `_toc` layout | FirmwarePspSmu.md 7.2 step 3 and 8.1 name the `_toc` file of the v13 APUs but not its layout. `AmdNavi3xFirmwareSet` takes it as a PSP container when it parses as one with a TOC image, otherwise the payload of its common header as the TOC. Needs a real APU firmware file. |
| VRAM placement of the PSP buffers | FirmwarePspSmu.md 4 lets the device choose for `Placement::VramOrGtt`: `AmdNavi3xFwDevice` puts such buffers in VRAM on the discrete chips and in GTT on the APUs (their VRAM is a carve-out of system memory), falling back to GTT when VRAM is full. Kernel VRAM buffers come from the CPU-visible VRAM after the scratch page (at most 32 at once); the PSP's firmware reservation of 7.2 step 6 (top of usable VRAM) is reported by the loader but not yet kept out of that range, which only matters when the CPU sees all of VRAM. |
| No TA started; no memory training | The PSP block loads no trusted application of 7.2 step 14 (`tas` = 0): RAS is off in this unit, and HDCP, DTM, RAP and secure display serve the display unit (H1). The memory training of step 1 is not asked for (`memory_training` off): Navi3x.md does not describe the training reservation. |
| Firmware buffer in GTT | The firmware buffer of AmdgpuCore.md 7.3 step 3 is one GTT buffer: the GC plan (4 KiB placements of AmdNavi3xPspLoad) followed by the SMU image rounded up to 4 KiB. The document does not say where it lives; GTT keeps it out of the VRAM range the boot firmware may still use. |
| GFXHUB 11.5.0 (GC 11.5.x / 11.7.x) | Navi3x.KernelRegisters.md's 11.5.0 section lists only 18 of the 46 hub registers the enable and flush use (its sources do not include `gfxhub_v11_5_0.c`). `generate_hubs.py` marks the rest absent, so `enable`, `flush_cpu` and `emit_vm_flush` refuse with `kAbsent` on those chips. The generated `at(Gc1150)` of `AmdNavi3xRegisters.hpp` falls back to 11.0.0 indices for GCVM registers the 11.5.0 section does not list; the hub code does not use it. The companion needs the 11.5.0 GCVM indices. |
| MMHUB 3.4.x | has no registers in the companion: `mmhub_table` returns null and the hub is refused. MMHUB 3.3.x's SAW registers are listed but no step of 9.3 uses them. No MMHUB lists `FB_LOCATION_TOP`, so `read_vram_location` reads base only and the size comes from the caller. |
| PASID lookup table (9.5 step 5) | `IH_VMID_0_LUT` / `IH_VMID_0_LUT_MM` have no index in the companion, so the ring flush does not write the VMID-to-PASID entry and a flush by PASID without the KIQ / MES is not possible. |
| Scanout reservation (9.2 step 4, wave 2 implementation pass 6) | The registers come from DisplayCore's tables (`AmdNavi3xScanout`). Read in the document's way: D1VGA_CONTROL is instance 1 of DisplayCore's `D{n}VGA_CONTROL`; a DCN without it (3.5 and later in DisplayCore's tables) is taken as having no VGA block, so VGA mode off (DisplayCore.md 7.2 step 2 also only touches the instances a version has); the HUBP / HUBPREQ instance 0 is the first pipe; the reservation's 9 MiB minimum (Vega 10, Raven, Renoir, Apple boards) applies to no GC 11 part; a size larger than VRAM is refused as not a programmed scan-out (`kImpossible`), which leaves the GPU probe-only. Never read on a chip: whether the firmware's GOP frame buffer always starts at VRAM offset 0 on Navi 3x and the APUs is a hardware test (19). |
| MES HQD masks with kernel queues off (16.5 mode 2, wave 2 implementation pass 6) | Navi3x.md 10.2 gives `gfx_hqd_mask` "the same formula" as compute: all queues of a pipe except `ceil(kernel_rings / pipes)`. With one kernel gfx ring the unit keeps queue 0 of gfx pipe 0 and gives pipe 1 no mask (the topology has one gfx pipe, as with RS64 or TMZ), and every compute queue goes to the MES. Whether the MES wants gfx pipe 1 as well in mode 2 is not in the document. |
| Conditional execution scope (10.5) | The `COND_EXEC` guard covers the VM switch to the last IB and not the fence and the frame end, so a skipped job still signals its fence (the document does not say where the skip ends). |
| GDS_COMPUTE_MAX_WAVE_ID (10.5 step 5) | The document names `SET_CONFIG_REG`, but the register (dword 0x3348) is outside the config range of 10.3; it is written with `WRITE_DATA` to the register. |
| DE-meta GDS address (10.5) | The GDS backup area is the page-aligned tail of the CSA (Navi1x.md); a tail that is not page aligned would round up past the CSA, so `csa_gds_backup_address` refuses it. |
| GOLDEN_TSC order (15.6) | "segment 1 indices 0x30 / 0x31" is read as UPPER = 0x30, LOWER = 0x31 (the order the sentence names them in); the SMUIO segment base comes from IP discovery. Needs the hardware test. |
| Kernel compute ring spread (pass 5) | Navi3x.md gives the HQD-mask formula but not which pipe and queue each kernel compute ring takes; `kernel_queue_topology` spreads ring i to pipe i % pipes, queue i / pipes (the Linux rule, looked up). Gfx ring i takes pipe i queue 0, the second ring the high-priority one. |
| MES VMID masks | The unit keeps VMIDs 0 to 7 for the kernel (`kKernelVmidMask` 0x00FF) and gives the MES 0xFF00 on both hubs, read from 10.2 "VMIDs 1 to 15 that are not reserved" together with the kernel's VMID use of 9.5; to be confirmed against the hardware test. `gfx_hqd_mask` is 0 on the APUs (one queue per pipe, kept by the kernel), per the document's formula. |
| OSSSYS 6.4 | (GC 11.7) has no IH registers in the companion: `ih_layout` returns null and `AmdNavi3xIh` refuses with kUnsupported. **NBIO 7.11.4 / 7.11.5** have no interrupt control indices: IH init is refused on them too. |
| AmdCore IH and Navi3x.md 14.3 differ | (looked up in AmdCore, not changed): AmdCore pulses `WPTR_OVERFLOW_CLEAR` on every OSSSYS version (14.3: 6.0 only), sets `WPTR_WRITEBACK_ENABLE` on ring 1 whose `IH_RB_CNTL_RING1` has no such field, passes size 2 to the IH doorbell range callback (the unit uses the NBIO model's size, 8 for S2A), and its disable does not zero the ring pointers (the unit zeroes them, 14.6). See R4. |
| BIF RAS source | 14.4 names a BIF / ATHUB RAS interrupt without its source id; no handler is registered for it. |
| RLC_PERFMON_CLK_CNTL | (15.3 step 4) has no index in the companion: the performance-counter clock gating is not written, and `GfxClockGatingReport::perf_clock_skipped` says so. |
| LSDMA error bits (13.2) | Navi3x.md names the `LSDMA_PIO_STATUS` error fields (bits 8 to 11 and 15 to 18) but not what the driver does with them. The unit polls for the done bits and then reports kFault when any error bit is set; whether the reference treats them so is not stated. Needs the hardware test. |
| GC 11 reset messages | No Navi 3x PMFW message map has `GfxDriverResetRecovery` or `PrepareMp1ForReset` (FirmwarePspSmu.SmuMessages.md): `mode2` skips the recovery wait where the back end lacks it, and `prepare` answers kNotSupported there. The PSP's MODE1_RST is v3.1 / v11 / v12 only, so on Navi 3x (MP0 13) mode 1 always goes through the SMU. The PSP bootloader wait after mode 1 is the host's (`IResetHost::wait_psp_bootloader`): `AmdFwPsp::wait_bootloader_ready` is private (R5). |
| Surface facts the document leaves open (pass 6) | The mip-tail placement and the per-level layout (offsets, pitches) are not in the document: `LevelLayout` is supplied by the caller. The DCC meta-block dimensions are not given (the caller supplies the block index and size); the HTILE address is the in-block offset only. The `PACKERS` field of GB_ADDR_CONFIG is read as log2(packers). The 64KB_D (non-XOR) modifier carries tile version 1 (the Navi1x rule); 3D 64KB_D_X takes the `64K_D3_X` thick table (from the table's name). The image `TYPE` / CB `RESOURCE_TYPE` enumerations are not in the companion (RESOURCE_TYPE taken as 0/1/2 = 1D/2D/3D). |
| State facts looked up in the reference (pass 6, recorded, not transcribed) | CB_COLOR_INFO blend bypass also covers COLOR_X24_8_32_FLOAT, and round mode is cleared only for 8_24 / 24_8; the SE0..3 compute CU masks are the companion's COMPUTE_DESTINATION_EN_SE0..3 (Mesa: STATIC_THREAD_MGMT), the masks of absent SEs are written 0; COMPUTE_PGM_HI and SPI_SHADER_PGM_HI_ES / _LS take address32_hi >> 8; RSRC3_PS / RSRC3_HS CU_EN 0xFFFF, WAVE_LIMIT 0x3F; a TC-compatible HTILE sets the stencil ITERATE_FLUSH only when stencil HTILE is on; radeonsi writes CB ATTRIB3 MIP0_DEPTH as the last layer index while Navi3x.md says "number of layers" (the unit takes the layer count - 1, the same value); EVENT_WRITE instance_enable is [26:11] in Commands.md but 11.6 says 21 bits (the unit fills 21 bits of the RB mask in dword 2 and the rest in dword 3); the SQ_NON_EVENT of DRAW_OPAQUE is an EVENT_WRITE with one body dword. The INT_CTXID of RELEASE_MEM is limited to 28 bits on PFP / ME. |
| Work-area alignments | Navi3x.md 17.1 gives the compute EOP size (2048) and the SDMA CSA size (32) but not their alignments; 256 and 4 were looked up in the Linux driver (pass 6) and are what `gfx_shadow_info` / `sdma_csa_info` report. |
| MALL size rule | Navi3x.md 7.6 and AmdgpuCore.md only say "per memory channel". Looked up in the Linux discovery code (recorded, not transcribed): v1 adds per UMC twice the size where its `m_s_present` bit is set, half where `m_half_use` is set, else the size; v2 multiplies by the UMC count. `mall_size` follows it; the units are the table's. |
| DEV_INFO shadow "required" | AmdCore asks `gfx_shadow(true)` for DEV_INFO "only while CP GFX shadowing is on"; Navi3x.md 17.1 lists the shadow sizes in GC 11's DEV_INFO and 16.4 says user gfx queues always carry them, so the unit answers both calls with the sizes even though kernel-queue shadowing is off. |
| DEV_INFO always-on CUs | `cu_ao_mask` / `cu_ao_bitmap` are not described for GC 11 in Navi3x.md; `fill_device_state` leaves them as the caller set them (0). |
| GCRD / UTCL1 harvest targets (16.2) | Whether the RLC fills `GCRD_SA0/1_TARGETS_DISABLE` and `UTCL1_UTCL0_INVREQ_DISABLE` on harvested chips is the section 19 hardware test; the driver writes nothing either way. |
| Legacy KIQ HQD | Navi3x.md 7.3 step 14.5 says "program the legacy KIQ on compute ME 1" without the pipe and queue. `GcHostKiq::legacy_pipe` / `legacy_queue` are the caller's; `AmdNavi3xGcHost` refuses a slot the chip lacks or that a kernel compute ring uses. The MES KIQ (the default, `mes_kiq`) is fully given by 7.5. |
| Kernel ring sizes (wave 2 third round pass 3) | AmdgpuCore.md 10.1 sizes a ring from the IP's max_dw_per_submission, which Navi3x.md does not give for GC 11 or SDMA 6. `AmdNavi3xGcBlock` and `AmdNavi3xSdmaBlock` take 1024 (`kMaxDwordsPerSubmission`): KIQ 1 MiB, gfx / compute / SDMA rings 8 KiB. Needs the value from the hardware document. |
| Legacy KIQ slot chosen by the GC block | With the legacy KIQ (`mes_kiq` off or firmware without the MES KIQ) the GC block takes the last queue of the last ME 1 pipe, a slot the kernel compute rings (filled from queue 0) never use; the document names none (see Legacy KIQ HQD). |
| RS64 start address 0 | A firmware header with start address 0 is taken as FirmwarePspSmu.md 8.3's default 0x3000 for the RS64 PFP / ME / MEC program counters. |
| GC block load modes | `AmdNavi3xGcBlock` offers the PSP load only (`GcBlockConfig::load` other than kPsp is refused with kBadConfig): the RLC-backdoor and direct loads of 7.3 run in AmdNavi3xGcInitTest but the device never selects them (FirmwarePspSmu.md: PSP load on every GC 11 part). |
| MES aggregated-doorbell page (wave 2 fourth round pass 4) | Navi3x.md 10.2 says "MES doorbell page start + 2 x level" without placing the page. `AmdNavi3xMesBlock` takes the 4 KiB page at 32-bit slot 0x800 (BAR byte 0x2000), past the kernel assignment of 4.1 (the last index 0x190 is slot 0x320); the reference driver puts it in the page after its kernel doorbell range (`db_start_dw_offset`); that this is slot 0x800 on GC 11 was not confirmed. The block refuses a page outside the doorbell BAR. Needs the hardware test. |
| MES event-log size and firmware contexts | Navi3x.md 7.5 step 2.1 and 10.2 give no event-log size: `MesBlockConfig::event_log_bytes` is the caller's (0, off, by default; `BringUpConfig::mes_event_log_bytes`). 10.2 sets `use_rs64mem_for_proc_gang_ctx` "when the firmware keeps process and gang contexts" without saying how the driver knows: `MesBlockConfig::firmware_contexts` is off by default and the bring-up does not set it. |
| Kernel ring fences and interrupts | Closed in wave 2 review round pass 1: `AmdNavi3xKernelRings` gives every kernel ring its fence timeline and `AmdNavi3xInterrupts` binds them into the router (G8a). The scheduler entities of user contexts (several submitters with priorities on one ring, AmdgpuCore.md 10.6 entities) are not built: the kernel rings take jobs in submission order under the ring's lock. |
| IH line outside x86-64 | `AmdNavi3xInstance` sends the IH's message as an MSI only on x86-64 (0xFEE00000 \| APIC id << 12, as Navi4x). On AArch64, RISC-V and LoongArch the message address belongs to the interrupt controller (GICv3 ITS, IMSIC, AVEC), which `IInterruptLines` does not describe, so the owner polls `service_interrupts()` and the fence waits poll their slots. Needs a message-address service in the shared driver layer. |
| Soft recovery on GC 11 (wave 2 review round pass 2) | AmdgpuCore.md 15.2 gives the wave kill for GC 9 (SQ_CMD CMD 3 "kill", MODE 1 broadcast, CHECK_VMID 1, the VM id, inside RLC safe mode); Navi3x.md 15.4 does not repeat it for GC 11. `AmdNavi3xRecoveryEngines::kill_waves` writes the GC 11 `SQ_CMD` (segment 0, 0x111B, fields of Navi3x.KernelRegisters.md) the same way, on the assumption (not checked against any source) that the GC 11 SQ takes the same command. Kernel jobs run with VM id 0, so the kill is for VM id 0. Needs the fact in Navi3x.md. |
| MQD after a per-queue reset (wave 2 review round pass 2) | 15.4 says the MQD is restored and the queue remapped. `AmdNavi3xGcHost::reprogram_ring` builds the MQD again from the ring (the same fields the bring-up wrote, read and write pointers 0) instead of copying a saved MQD back: the kernel rings start again from word 0 after `ring.init()`, so the saved pointers would be wrong. The fence slot must keep its address (checked). |
| Jobs after lost VRAM (wave 2 review round pass 2) | After a full reset that lost VRAM, the unfinished kernel jobs fail (`force_completion`) instead of being written again: their IBs and buffers lived in memory that is gone. Without lost VRAM the innocent jobs are written again; the guilty one always fails. |
| User-queue HQD priorities (wave 2 third round pass 3) | Navi3x.md 10.3 says the user queues' pipe and queue priorities come "from the queue's priority" and names the values (pipe priority 1 normal, 2 high; queue priority 15 and gfx PRIORITY_LEVEL 1 for the maximum) without the mapping from the four user levels. `userq_hqd_priority` takes low: pipe 0; normal-low and normal-high: pipe 1, queue 0; high: pipe 2, queue 15, gfx high. The MES gang priority (10.2) is AmdCore's mapping. Needs the fact in the document. |
| User queues after a full reset (wave 2 third round pass 3) | `AmdNavi3xRecovery::restore_user_queues` adds nothing back: after the reset the MES knows no user queue, and `AmdCoreUserqManager` can only re-add queues it took off with REMOVE_QUEUE (`suspend` / `resume`). Integration request R15. Until then a full reset leaves the user queues off the hardware: their fences time out and the watchdog asks for another reset. |
| SDMA user queues and TMZ (wave 2 third round pass 3) | `v11_sdma_mqd` has no TMZ field: protected SDMA work is marked per packet (the COPY TMZ bit, 10.7). A SECURE SDMA queue (which AmdCore allows only with TMZ on) gets the same descriptor. |
| User-queue GTT (wave 2 third round pass 3) | The kernel memory hands out at most 64 buffers, so the user queues' MQDs and context pages come from `AmdNavi3xUserqPool`: up to 20 chunks of 64 pages (1280 pages: 512 gangs with an MQD page each and 128 process contexts), page runs within a chunk. A device with more queues than that answers ENOMEM. |
| No coredump sink (wave 2 review round pass 2) | AmdgpuCore.md 15.4 step 2 takes a device coredump before a full reset. `driver::DriverServices` has nowhere to put one, so `skip_coredump()` answers true. |
| No RAS to restore; user queues not restored (wave 2 review round pass 2) | `resume_ras()` of the ladder does nothing: the RAS block is not built (no TA is started, see below). `restore_user_queues()` adds nothing back although M2 is built: R15 (see User queues after a full reset). |
| Job time-out check is owner-driven (wave 2 review round pass 2) | The recovery runs when the owner calls `service_interrupts()` (or `recover_if_needed()`): the instance starts no watchdog thread of its own. With the x86-64 MSI line the IH is processed by the work thread, but the job time-out is still found only by that call. A timer service in `driver::DriverServices` would let the instance arm one. |
| Guilty job failure kept by the unit (wave 2 review round pass 2) | `AmdCoreFences` signals a sequence as finished or force-fails every unfinished one; it cannot fail one sequence while the later ones finish. `AmdNavi3xKernelRings` keeps a list of the last 128 failed sequences per ring (`mark_failed`) and `wait()` answers `kFailed` for them; the timeline itself shows them as finished. Integration request R13. |
| Kernel ring job time-out | `AmdNavi3xKernelRings::hung()` takes the 2000 ms of AmdgpuCore.md 10.6 (`kDefaultJobTimeoutMs`) unless the owner passes another value; Navi3x.md gives no GC 11 value. |
| KIQ ring re-initialised by the host | `AmdCoreRing::init()` gives back its write-back slots and takes the lowest free ones again; the KIQ's `AmdCoreFences` keeps the fence slot it was built on. `AmdNavi3xGcHost::start_kiq` refuses (kRing) when the re-init moved that slot (R7). |
| loongarch64 compile warnings | The warnings of the loongarch64 compile (two per source) are the clang driver's "triple-implied ABI conflicts with provided target-abi 'lp64s'", from the flags `scripts/driver-unit-check.sh` takes from `build-loongarch64` (`cmake/loongarch64.cmake` passes `-mabi=lp64s` with the `loongarch64-unknown-elf` triple). None is in this unit's code: x86_64, aarch64 and riscv64 compile with 0 warnings. Contract 8.6 (no warnings) therefore cannot hold for loongarch64 until R8 is applied. |
| Hardware tests | Every item of Navi3x.md section 19 "Needs a hardware test" applies; nothing of this unit has run on a GPU. |
| NBIO 7.11.0 to 7.11.3 clock-gating fields | The companion lists `BIF_BIF256_CI256_RC3X4_USB4_CPM_CONTROL` / `_PCIE_CNTL2` without fields; `set_clock_gating` uses the NBIO 4.3 / 7.7 bit positions (15.3 names the same fields). Needs the hardware test. |
| NBIO 7.11.4 clock gating | No `CPM_CONTROL` / `PCIE_CNTL2` index for NBIF 6.3.1 / 4.10 in the companion: `set_clock_gating` returns kAbsent. |
| HDP_CLK_CNTL on HDP 6.1.0 | The companion lists HDP 6.0.0 only; the 6.1.0 index 0xD5 is taken from 15.1. ATHUB 3.0.1 / 3.3.0 / 3.4.2 `ATHUB_MISC_CNTL` indices (0xD7, 0xD8) likewise come from 15.1, not the companion. |
| INFO facts looked up (wave 2 sixth round pass 6) | Navi3x.md 17.1 and AmdgpuCore.md leave these open; looked up in the Linux driver (recorded, not transcribed). SENSOR on SMU 13.0.0 / 13.0.7: GFX_SCLK is the post-deep-sleep average gfx clock while AverageGfxActivity is at most 15 %, the pre-deep-sleep one otherwise (MHz, x100 by AmdCore); GFX_MCLK is CurrClock[UCLK]; GPU_LOAD AverageGfxActivity; GPU_AVG_POWER AverageSocketPower; VDDGFX AvgVoltage[GFX]; GPU_INPUT_POWER, VDDNB and GPU_TEMP are not read by the SMU there (EOPNOTSUPP), which the INFO ioctl answers as EINVAL. The pstate clocks: gfx peak = the pptable's GameClockAc when non-zero and below the gfx DPM maximum, else that maximum; gfx standard = BaseClockAc by the same rule; UCLK standard and peak = the UCLK DPM maximum; min = the DPM minima. FW_VERSION: MEC2 is 0 on GC 11; IMU and SMC report feature 0 (SMC = GetSmuVersion); sOS reports the header ucode version with the sOS descriptor version as feature; TOC and TA report the descriptor version as both; MES / MES_KIQ report the raw CP_MES_GP3_LO word, the KIQ's read with pipe 1 of ME 3 selected. GDS: GWS 64 and OA 16 entries (the 4 KiB GDS is the document's). READ_MMR_REG answers GB_ADDR_CONFIG from GC init's cached value. |
| INFO answers not given (wave 2 sixth round pass 6) | The APU sensors (SMU 13.0.4 / 13.0.11, 14.0.x, 15.0.x metrics) are not answered (EINVAL as with DPM off): their SmuMetrics_t semantics are not in the document. CRTC_FROM_ID, VIDEO_CAPS and the RAS queries answer as a device without display, video and RAS (H1 / H2, RAS off). DEV_INFO's PCIe generation and width masks are 0: this unit has no link-capability query (the slot cap of the SMU's PCIe levels is the caller's). User queues are reported off (`userq_ip_mask` 0) until the render-node file of R14 exists, although the device side (M2) is built. |
| MMHUB 3.0.2 / 3.4.x `MM_ATC_L2_MISC_CG` | Not in the companion. Navi 33 (3.0.2) has no MC clock-gating flag, so nothing is lost there; 3.4.x (GC 11.7) is refused with kBadConfig. |

## Integration requests

### R1: register the unit in the unit list
- File: `src/Hardware/Driver/Units.list`
- Change: add the line `src/Hardware/GraphicsProcessingUnit/AMD/Navi3x` after the AmdgpuCore and FirmwarePspSmu lines.
- Why: the kernel build does not compile the unit until it is listed; the manifest now names `register_amd_navi3x`.
- Without it: nothing of the unit is in a kernel image; every part is checked by its host tests only. Once listed, a Navi 3x adapter
  that no other driver took gets an `amd-navi3x` instance (identification, VRAM size, and since wave 2 implementation pass 6 the
  bring-up wherever it is safe: N1b-2); the existing Soc21 Strix Halo driver keeps the GPU it drives, since the pool offers the units
  only adapters left without a driver.

### R2: AmdCore `imu_image_optional` against Navi3x.md 8.1
- File: `src/Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreFirmware.cpp` (`imu_image_optional`)
- Change: return true for every GC 11 APU (11.0.1, 11.0.4, 11.5.x, 11.7.x) when the PSP loads firmware, not for GC 11.7 only; or have
  its callers use `amd_navi3x::imu_file_optional`.
- Why: Navi3x.md 8.1 and 8.3 make the IMU file optional on every APU with PSP load.
- Without it: this unit uses its own `imu_file_optional` (AmdNavi3xFirmwareTest); only AmdCore's own callers differ.

### R3: AmdCore GDC0 doorbell routing pair
- File: `src/Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreNbio.cpp` (GDC0 doorbell range writes of NBIO 7.7 / 7.11)
- Change: write the `GDC0_BIF_*_DOORBELL_RANGE` registers through the PCIe-port (RSMU) index/data pair instead of the PCIe pair.
- Why: Navi3x.md 15.1 says the PCIe-port pair.
- Without it: this unit routes through its own `AmdNavi3xNbio` (AmdNavi3xNbioTest `test_routing_gdc`); AmdCore's path is unused here.

### R4: AmdCore IH against Navi3x.md 14.3
- File: `src/Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIh.cpp`
- Change: pulse `WPTR_OVERFLOW_CLEAR` on OSSSYS 6.0 only; do not set `WPTR_WRITEBACK_ENABLE` on ring 1; take the IH doorbell range
  size from the caller (the NBIO model's size, `amd_navi3x::ih_doorbell_range_size`); zero `RB_RPTR` / `RB_WPTR` on disable (14.6).
- Why: the differences listed under Open gaps.
- Without it: `AmdNavi3xIh` zeroes the pointers itself and passes the right range size; the overflow pulse on 6.1 and the ring 1 bit
  remain (AmdNavi3xIhTest).

### R5: FirmwarePspSmu `kMode1WaitUs` defined twice
- File: `src/Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwPsp.hpp` and `AmdFwSmuPower.hpp`
- Change: rename one of the two `amd_fw::kMode1WaitUs` constants (for example `kPspMode1WaitUs`), and make `AmdFwPsp::wait_bootloader_ready`
  public.
- Why: both headers define the constant in the same namespace, so no translation unit can include both; a family unit that uses the SMU
  and the PSP for one reset must split its code.
- Without it: the PSP call of the mode-1 reset lives in `AmdNavi3xResetPsp.cpp` and `AmdNavi3xReset.hpp` only names the two classes;
  the PSP path is tested apart (AmdNavi3xResetPspTest). The bootloader wait goes through `IResetHost`.

### R6: AmdCore discovery and DEV_INFO fields for GC 11
- Files: `src/Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscovery.hpp/.cpp` (`GcInfo`, `parse_gc`) and `AmdCoreInfo.hpp/.cpp`
  (`AmdInfoDeviceState`, `build_device_info`).
- Change: keep the gc_info v1.2-v1.5 cache fields (`gc_tcp_l1_size`, `gc_num_sqc_per_wgp`, `gc_l1_instruction_cache_size_per_sqc`,
  `gc_l1_data_cache_size_per_sqc`, `gc_gl1c_per_sa`, `gc_gl1c_size_per_instance`, `gc_gl2c_per_gpu`) in `GcInfo`; add a 64-bit backend
  mask (or `backend_enable_mask_hi`) to `AmdInfoDeviceState` and write `enabled_rb_pipes_mask_hi` in `build_device_info`.
- Why: Navi3x.md 17.1 lists these DEV_INFO fields for GC 11.
- Without it: `amd_navi3x::read_gc_cache_info` reads the cache fields from the binary itself (AmdNavi3xInfoTest); the high RB word stays
  0, which is right for every GC 11 part (at most 24 backends), and `fill_device_state` refuses a wider mask.

### R7: AmdCore ring re-init keeps its write-back slots
- File: `src/Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRing.cpp` (`AmdCoreRing::init`)
- Change: when the ring already holds its write-back slots, keep them (zero the pointers, rewrite the conditional-execute word) instead of
  releasing and allocating again.
- Why: a ring's fence timeline (`AmdCoreFences`, the KIQ's) and the MQDs hold the slot addresses; a resume re-initialises the ring.
- Without it: `AmdNavi3xGcHost` checks that the KIQ's fence slot did not move and refuses the start otherwise (AmdNavi3xGcHostTest); with
  the bitmap's lowest-first allocation the slots come back the same unless another ring freed a lower slot in between.

### R8: loongarch64 kernel flags warn on every source
- File: `cmake/toolchain-loongarch64-uefi.cmake` (`set(TRIPLE loongarch64-unknown-elf)`, line 24); the flags `-march=loongarch64 -mabi=lp64s -mfpu=none` of `cmake/loongarch64.cmake` stay
- Change: `set(TRIPLE loongarch64-unknown-none-gnusf)` (the soft-float environment, which implies lp64s) instead of `loongarch64-unknown-elf`, keeping `-mabi=lp64s -mfpu=none`. Checked in this review on the installed clang with a test file: no warning, and the object's ELF header is the same (`Flags: 0x41, SOFT-FLOAT, OBJ-v1`) as with the current triple. The kernel link of the loongarch64 image should be rebuilt once to confirm.
- Why: contract 8.6 asks for no warnings; the warning comes from the build flags and appears for every unit built for loongarch64 (`arch: all`).
- Without it: the loongarch64 objects compile and the check passes, with two warnings per source that are not from the unit's code.

### R9: a write-combined mapping for VRAM windows
- File: `src/Hardware/Driver/DriverRegistry.hpp` (`IRegisterMapper`) and its kernel implementation
- Change: a way to map a prefetchable BAR as write-combined (x86 PAT WC, Arm Normal non-cacheable, RISC-V PMA / Svpbmt NC) instead of
  the uncached device mapping that `map_registers` gives.
- Why: `AmdNavi3xInstance::vram_cpu()` hands the bring-up a byte view of the mapped VRAM window; byte copies to an uncached mapping are
  slow on x86-64 and unaligned accesses to Arm Device memory fault.
- Without it: the bring-up uses the uncached mapping, which takes byte copies on x86-64 only. Elsewhere
  `InstanceOptions::vram_view_byte_access` (`kVramViewByteAccessSafe`) is false, so the default `kWhenPossible` leaves the GPU
  probe-only ("VRAM window mapped uncached") and `kRequired` fails (AmdNavi3xInstanceTest `test_scanout_reservation`, review after pass 6).

### R11: ACPI access for the video BIOS sources
- File: `src/Hardware/Driver/DriverRegistry.hpp` (`DriverServices`) and its kernel implementation
- Change: a way for a PCI unit to read an ACPI table by signature (VFCT; SRAT for SPM) and to call a method of the device's ACPI node with
  integer arguments returning a buffer (ATRM), as AtomBios.md 7.1.1 needs; the AtomBios unit already parses both (`find_vfct_image`,
  `read_atrm`).
- Why: on APUs the system BIOS hands the VBIOS over through VFCT first; some discrete boards carry it in ATRM only.
- Without it: `AmdNavi3xVbios` reads the VRAM copy, the ROM BAR and the ROM port only (AmdNavi3xVbiosTest); a board whose image is only in
  VFCT or ATRM runs without one (no board table overlay, no engine-hung flag, no POST after a reset: such a reset is refused).

### R10: FirmwarePspSmu PSP model over another device's memory
- File: `tests/FakeAmdFwPsp.hpp`
- Change: take a buffer resolver (`std::function<ByteView(uint64_t gpu_address, uint64_t bytes)>`) and a register model instead of a
  `FakeAmdFwGpu`, defaulting to the fake GPU's.
- Why: a family unit's bring-up hands the PSP buffers from its own memory (GART / VRAM addresses), which the model cannot read today.
- Without it: AmdNavi3xBringUpTest stops at a PSP that does not answer; the PSP block itself is tested end to end over the fake GPU
  (AmdNavi3xPspBlockTest).
### R12: message-signalled interrupt addresses outside x86-64
- File: `src/Hardware/Driver/InterruptLines.hpp` (and the kernel's `KernelInterruptLines`)
- Change: let `allocate_message_line()` return the message address and data for the platform's interrupt controller (GICv3 ITS
  doorbell, RISC-V IMSIC page, LoongArch AVEC), not only the x86 vector.
- Why: `AmdNavi3xInstance` (like Navi4x) can program the IH's MSI only with the x86 address form.
- Without it: on AArch64, RISC-V and LoongArch the IH is polled (`service_interrupts()`); the kernel ring waits still finish by polling
  their fence slots.

### R13: AmdCore per-sequence failure on a fence timeline
- File: `src/Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreFences.hpp/.cpp`
- Change: `fail(uint64_t sequence)`: mark one unfinished sequence failed, so that its waiters see the failure when the fence passes it.
- Why: the recovery of 15.4 fails the guilty job and lets the innocent jobs after it finish.
- Without it: `AmdNavi3xKernelRings` keeps its own failed list (the last 128 per ring) and `wait()` reports it; a waiter on the
  `driver::FenceTimeline` itself sees the guilty job as finished.

### R14: a render-node file for the GC 11 user queues and command submission

- Command submission (M3): the same per-open-file object builds an `amd_core::AmdCoreCsFile` over `AmdNavi3xInstance::cs()` (the
  `IAmdCsDevice`) with the process VM's `ICsVm` and the BO list, and dispatches DRM_AMDGPU_CS / CTX / WAIT_CS / WAIT_FENCES /
  FENCE_TO_HANDLE through it.
- Change: a per-open-file object (as Navi4x's R9 asks for its unit) that builds, per process, amd_core's `AmdCoreUserqManager` over
  `AmdNavi3xUserqDevice::core()` / `mes()` with a class derived from `AmdNavi3xUserqPlatform` adding the process half of
  `IUserqPlatform` (the process VM's `IUserqAddressSpace`, user copies, the GEM DOORBELL buffer pin, the write-pointer page's GART
  binding, `read_wptr`), maps the seq64 area into the process VM (`AmdCoreSeq64::map_into`), dispatches DRM_AMDGPU_USERQ /
  USERQ_SIGNAL / USERQ_WAIT through `AmdCoreUserqSync`, and suspends / resumes its managers around the device's suspend. INFO's
  `userq_slots` / `queue_mode` follow once it exists (`AmdNavi3xInfoHost` reports kernel queues only until then).
- Why: the GEM objects, the process VM and the file live in the shared render-node layer, not in a unit.
- Unit side: `AmdNavi3xInstance::user_queues()` (with `InstanceOptions::queue_mode` 1 or 2), `AmdNavi3xUserqPlatform`, and for M3
  `AmdNavi3xInstance::cs()`.

### R15: AmdCore user queues lost in a reset

- Change: an `AmdCoreUserqManager` call that marks every added queue as off the hardware without REMOVE_QUEUE (the MES that knew them
  is gone after a full reset of 15.4), so that `resume()` adds them again with their kept ADD_QUEUE requests; and after lost VRAM
  fails their fences (ECANCELED) instead. A device-wide list of managers on `AmdCoreUserqDevice` for the recovery to walk.
- Why: `restore_user_queues` (AmdgpuCore.md 15.4 step 8) cannot be written without it; see Open gaps.
- Unit side: `AmdNavi3xRecovery::restore_user_queues` and the instance's `recover_if_needed`, which already holds the MES side off for
  the whole recovery.

### R16: hand the GC 11 3D device to the 3D stack, and widen AmdCore's user-config range

`AmdNavi3xGraphicsDevice` needs an owner outside the unit: once the instance's bring-up has the gfx kernel ring (G8a), the kernel's 3D
stack (`ScheduledDevice` over an `IGraphicsDevice`, contract 4.3) should construct `AmdNavi3xGdKernelGtt` over the instance's
`AmdNavi3xMemory`, `AmdNavi3xGdKernelRing` over `AmdNavi3xKernelRings` (`gfx_ring()`), `AmdNavi3xGdRingQueue`, and the device with a
`GdChip` filled from the GC bring-up (shader engines, `max_render_backends`, the fewest good CUs of an active shader array, the GL2 size
from gc_info, the kernel's PA_SC_TILE_STEERING_OVERRIDE), give it the screen for `present()`, and offer it where the 3D stack picks its
device. The unit cannot do this itself: the 3D stack's device selection lives outside the unit folder. Separately, AmdgpuCore's
`pm4::register_range(RegisterSpace::kUconfig)` should end at 0x10000 for GC 10 and later (Navi1x.md 5, Navi3x.Registers.md), so that
`set_registers()` can write the whole user-config space (I-UCONFIG).

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/Navi3x --clean
```

Run one test with `scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/Navi3x --test AmdNavi3xNbioTest`. Thirty-two tests are linked with `-pthread` in `Driver.unit` (Firmware, Nbio, Hub, Sdma, Submit, Clock, Queues, Ih, Lsdma, PspLoad, Reset, ResetPsp, GcInit, GcHost, Instance, SocBlocks, IhBlock, PspBlock, FwDevice, FirmwareSet, BringUp, Smu, GcBlock, MesBlock, Vbios, InfoDevice, KernelRings, Interrupts, Recovery, Userq, Cs, Scanout). The review after wave 2 pass 6 built the first seventeen with g++ `-fsanitize=thread` (clang's TSan runtime is not installed here; sources and flags from `scripts/driver_units.py test-command`, output in `build/hosttmp/navi3x-tsan-review/`, run under `setarch -R`), and wave 2 fourth round pass 4 the newer ones (`build/hosttmp/navi3x-tsan-p4/`): every one passes with no ThreadSanitizer report. Wave 2 review round pass 1 built the two new threaded tests (KernelRings, Interrupts) the same way (`build/hosttmp/navi3x-tsan-rr1/`): no report. Wave 2 third round pass 3 built Userq, Interrupts, Recovery and
KernelRings the same way (`build/hosttmp/navi3x-tsan-p3r/run.sh`): Recovery reported a race in the test's CP model (`FakeAmdNavi3xCp`
wrote fence and read-pointer slots with plain stores while the driver reads them atomically), fixed in the model; then no report. On hardware, once R1 is applied, look for the boot-log line of the instance: `identified NAVI31 (memory, interrupts, firmware, GC, SDMA, MES and kernel rings up; ...)`, or `identified NAVI31 (probe only: bring-up not safe here: <reason>)` (with `[PSP bootloader already ran: reset needed before init]` when 7.2 step 6 says so) or the failing step (`not a GC 11 part`, `BARs: too small`, ...).

Last result (review after wave 2 implementation pass 6; the whole check with `--clean` after the last source change):

```
compile x86_64: ok (57 sources, 0 warnings)
compile aarch64: ok (57 sources, 0 warnings)
compile riscv64: ok (57 sources, 0 warnings)
compile loongarch64: ok (57 sources, 114 warnings)   (toolchain ABI-flag warnings, R8)
test AmdNavi3x*Test: 44 of 44 passed
driver-unit-check: AmdNavi3x passed
```
