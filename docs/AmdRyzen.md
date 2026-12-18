# AMD Ryzen platforms

Every Ryzen, Ryzen Threadripper and Ryzen AI processor from Zen to Zen 6 is identified, and the blocks its SoC carries (integrated graphics, display,
video engine, NPU) are known by version. What runs on that hardware differs per block; the table at the end says what is driven and what is only
identified.

## Where things are

| Piece | Files |
| --- | --- |
| SoC catalogue (CPU model -> die, core, GC/DCN/VCN versions, iGPU IDs, NPU) | `src/Hardware/Platform/AMD/AmdRyzenPlatform.{hpp,cpp}` |
| CPU generation classes (Zen ... Zen 6) | `src/Hardware/CentralProcessingUnit/AMD/` (`AmdGenerations.cpp`, `AmdZen*Cpu.hpp`) |
| Integrated GPU IDs | `src/Hardware/GraphicsProcessingUnit/AMD/AmdGpuGenerations.cpp` |
| VCN versions (firmware file, codec lists, unified queue) | `src/Hardware/VideoCodec/AMD/AmdVcnGenerations.{hpp,cpp}` |
| Video engine device | `src/Hardware/VideoCodec/AMD/AmdVcnVideoEngine.hpp` |
| NPU (XDNA / XDNA 2) | `src/Hardware/NeuralProcessingUnit/AMD/` |
| Tests | `tests/AmdRyzenPlatformTest.cpp`, `tests/AmdGenerationTest.cpp`, `tests/VideoCodecTest.cpp` (`test_amd_*`), `tests/AmdXdnaHwTest.cpp` |

At boot, an AMD Zen machine gets a `Platform` line in the log after the NPU line, built by `amd_ryzen_identify_machine` (CPU model, then the
integrated GPU and NPU found on the PCI bus) and `amd_ryzen_describe`, for example:

```
Platform  Strix Point (Ryzen AI 300 (HX 370, 365)), Zen 5; Radeon 880M/890M (RDNA 3.5), GC 11.5.0, DCN 3.5.0, VCN 4.0.5 (vcn_4_0_5.bin); XDNA 2 NPU rev 16
```

## The catalogue

Family/model ranges follow the Linux kernel (`arch/x86/kernel/cpu/amd.c` for the Zen class of each model, `drivers/hwmon/k10temp.c` for which die a
model is). Block versions are what amdgpu finds in each ASIC's IP discovery table; the machine's own table (read by `AmdMediaEngineHw`) always wins,
and the catalogue is what to expect before it is read. GPU IDs come from `amdgpu_drv.c` and the PCI ID repository, NPU IDs from
`drivers/accel/amdxdna/amdxdna_pci_drv.c`.

| SoC | Family/models | Core | Graphics (PCI) | GC | DCN | VCN | NPU |
| --- | --- | --- | --- | --- | --- | --- | --- |
| Summit Ridge | 17h 00-07 | Zen | - | | | | |
| Pinnacle Ridge | 17h 08 | Zen+ | - | | | | |
| Raven Ridge | 17h 10-17 | Zen | Vega (15DD) | 9.1.0 | 1.0.0 | 1.0.0 | |
| Picasso | 17h 18 | Zen+ | Vega (15D8) | 9.1.0 | 1.0.0 | 1.0.0 | |
| Dali / Pollock | 17h 20-2F | Zen | Vega, Raven2 (15D8) | 9.2.2 | 1.0.1 | 1.0.1 | |
| Castle Peak | 17h 30-3F | Zen 2 | - | | | | |
| Cyan Skillfish (4700S kit) | 17h 40-4F | Zen 2 | fused off | | | | |
| Renoir | 17h 60-67 | Zen 2 | Vega (1636) | 9.3.0 | 2.1.0 | 2.2.0 | |
| Lucienne | 17h 68-6F | Zen 2 | Vega (164C) | 9.3.0 | 2.1.0 | 2.2.0 | |
| Matisse | 17h 70-7F | Zen 2 | - | | | | |
| Van Gogh (Steam Deck) | 17h 90-91 | Zen 2 | RDNA 2 (163F, 1435) | 10.3.1 | 3.0.1 | 3.0.2 | |
| Mendocino | 17h A0-AF | Zen 2 | RDNA 2 (1506) | 10.3.7 | 3.1.6 | 3.1.2 | |
| Chagall | 19h 08-0F | Zen 3 | - | | | | |
| Storm Peak | 19h 18-1F | Zen 4 | - | | | | |
| Vermeer | 19h 20-2F | Zen 3 | - | | | | |
| Rembrandt | 19h 40-4F | Zen 3 | RDNA 2 (1681) | 10.3.3 | 3.1.2 | 3.1.1 | |
| Cezanne / Barcelo | 19h 50-5F | Zen 3 | Vega (1638, 15E7) | 9.3.0 | 2.1.0 | 2.2.0 | |
| Raphael / Dragon Range | 19h 60-6F | Zen 4 | RDNA 2 (164E) | 10.3.6 | 3.1.5 | 3.1.2 | |
| Phoenix | 19h 70-7F | Zen 4 | RDNA 3 (15BF, 15C8) | 11.0.1 | 3.1.4 | 4.0.2 | XDNA (1502) |
| Hawk Point | 19h 70-7F | Zen 4 | RDNA 3 (1900, 1901) | 11.0.1 | 3.1.4 | 4.0.2 | XDNA (1502) |
| Turin / Shimada Peak | 1Ah 00-1F | Zen 5 | - | | | | |
| Strix Point | 1Ah 20-2F | Zen 5 | RDNA 3.5 (150E) | 11.5.0 | 3.5.0 | 4.0.5 | XDNA 2 (17F0 rev 10) |
| Granite Ridge / Fire Range | 1Ah 40-4F | Zen 5 | RDNA 2 (13C0) | 10.3.6 | 3.1.5 | 3.1.2 | |
| Krackan Point | 1Ah 60-6F | Zen 5 | RDNA 3.5 (1114, 1902) | 11.5.2 | 3.5.1 | 4.0.5 | XDNA 2 (17F0 rev 20) |
| Strix Halo | 1Ah 70-77 | Zen 5 | RDNA 3.5 (1586) | 11.5.1 | 3.5.1 | 4.0.6 x2 | XDNA 2 (17F0 rev 11) |
| Zen 6 | 1Ah 50-5F, 80-AF | Zen 6 | (not known yet) | | | | |

Phoenix and Hawk Point share their CPU models; the integrated GPU's PCI ID tells them apart (`amd_ryzen_identify(family, model, gpu_id)`). 15D8 is both
Picasso and Raven2; the CPU model tells them apart. Phoenix2 / Hawk Point 2 parts have no NPU, which the boot line reports as "not on the bus".
Less certain entries (checked against no hardware here): the DCN of Rembrandt-R and Krackan, the GC of Krackan2, and which Zen 6 models are client parts.

## Video engines

`amd_vcn_info(version)` gives, per VCN IP version, the ip block generation, the firmware file amdgpu loads, whether a JPEG block comes with it, whether
decode and encode share one queue (VCN 4 and 5), and amdgpu's own codec lists with their size limits (`soc15.c`, `nv.c`, `soc21.c`, `soc24.c`). Notable:
VCN 3.1.x (Rembrandt, Mendocino, Raphael, Granite Ridge) drops MPEG-2, MPEG-4 Part 2 and VC-1; VCN 4 adds AV1 encode; Navi 24's VCN 3.0.33 has no
encoder.

`AmdVcnVideoEngine` uses it: the codecs it reports are the version's lists (from the IP discovery table when read, else from the catalogue), and
`load_firmware` now reads and checks the file of every VCN generation, not only VCN 1 (`renoir_vcn.bin`, `green_sardine_vcn.bin`, `vangogh_vcn.bin`,
`yellow_carp_vcn.bin`, `vcn_3_1_2.bin`, `vcn_4_0_2.bin`, `vcn_4_0_5.bin`, `vcn_4_0_6.bin`). Only VCN 1.0 has a start sequence and decode sessions; the
others say "no start sequence for this VCN generation yet" and their sessions run on the CPU. The VCN 2-4 firmware files are in `firmware/` (see `firmware/README.md`), and `VideoCodecTest` checks that every Ryzen APU finds and validates its own.

## What is driven, and what is only identified

| Block | State |
| --- | --- |
| CPU | Zen ... Zen 6 classes from the Linux family/model table (CPU identity only; no per-generation tuning). |
| Integrated graphics | Identified; boot display through UEFI GOP. Native display surface swap only on Raven (DCN 1.0, `AmdDcn1`). On graphics 11.5.1 (Strix Halo) the graphics engine is brought up through the PSP and boots on the real machine (see below), where the MES schedules its kernel queues and its rings and a compute shader dispatch run; no 3D submission and no driver interface for programs yet. |
| Video engine | Identified with codec lists for every Ryzen APU. VCN 1.0 (Raven, Picasso, Dali) runs decode sessions once its self-test passes on the machine (tested in simulation only); VCN 2-4: firmware read and checked only, decode and encode run on the CPU. |
| NPU | See `src/Hardware/NeuralProcessingUnit/AMD/` and the section below. On XDNA 2, 8-bit matrix products run on it with `TCOS_AMD_NPU` ([AmdNpu.md](AmdNpu.md)); this runs on the real Strix Halo (2026-12-17). Otherwise the CPU computes. |

## Graphics 11.5 bring-up (Strix Halo)

`src/Hardware/GraphicsProcessingUnit/AMD/Soc21/` brings up the graphics engine of graphics 11.5.1 the way amdgpu does with PSP loading, and
`SystemVideoCodecs::start_amd_gfx11` runs it at boot (`kStartAmdGraphics` in `main.cpp`). On the Framework Desktop (Ryzen AI Max+ 395) every
step completes in about 0.6 s, and the RLC reports boot complete with the command processor idle.

| Step | File | Notes |
| --- | --- | --- |
| Video memory window | `AmdCarveOut` | 192 MiB of the 512 MiB carve-out (FB_LOCATION, FB_OFFSET), clear of the GOP framebuffer and of the last 64 MiB. **Mapped uncached and flushed from the caches**: UEFI maps the carve-out write-back, and with that mapping the PSP never saw the ring. At boot, the window's last page is compared with BAR 0. |
| Memory hub | `AmdVmHub` (`kAmdMmhub33`) | `mmhub_v3_3_gart_enable`: a 512 MiB GART at the top of the 48-bit space, the system aperture, the TLBs, the L2 cache, context 0 and contexts 1-15, the stand-alone walker, then a TLB flush. The firmware had already set the aperture itself. |
| PSP | `AmdPsp13` | KM ring (C2PMSG_64/69/70/71/67), LOAD_TOC from `psp_14_0_1_toc.bin`, SETUP_TMR (the PSP asks for 140 MiB, 1 MiB aligned), LOAD_IP_FW, AUTOLOAD_RLC. The command header's `buf_size`/`buf_version` stay zero, as in amdgpu. C2PMSG_81 is a sign of life (a moving counter), not a version. |
| Firmware | `AmdGfx11Firmware` | 17 images cut from the linux-firmware files in `firmware/`: SDMA, PFP, ME, MEC (without its jump table), MES and MES KIQ, IMU, the RLC lists, IRAM/DRAM, RLC_P and RLC_G. On 11.5.1 the CP firmware is F32, not RS64. |
| SMU | `AmdGfx11Device` | EnableGfxImu (0x16, argument 1) on the SMU 14.0.0 mailbox (MP1 C2PMSG_66/82/90). The RLC does not boot without it. |
| RLC boot | `AmdGfx11Device` | Waits for RLC_RLCS_BOOTLOAD_STATUS bit 31 and CP_STAT 0. |
| Graphics hub | `AmdVmHub` (`kAmdGfxhub115`) | `gfxhub_v11_5_0_gart_enable` with the memory hub's GART table: the same registers and fields at other offsets, so one class with a register table serves both hubs. No walker, no semaphore on the flush, retry-fault interrupt on. Both hubs flush with type 1: the memory hub on the Framework Desktop did not acknowledge amdgpu's type 0. Reading an invalidation engine's semaphore register takes the semaphore, so nothing reads it for a log. |
| Clear state | `AmdGfx11Rings`, `AmdGfx11ClearState.hpp` | The 934 context-register defaults of amdgpu's `clearstate_gfx11.h` (generated, licence kept) as a 960-dword buffer for the RLC (RLC_CSIB, save/restore machine on). |
| Constants | `AmdGfx11Rings` | `gfx_v11_0_init_golden_registers` and `gfx_v11_0_constants_init` without its reads: GRBM_CNTL.READ_TIMEOUT, DB_RING_CONTROL, SH_MEM for all 16 VMIDs, no GDS/GWS/OA for VMIDs 1-15. |
| MES | `AmdGfx11Rings` (`AmdGfx11Mes.cpp`) | The micro engine scheduler, as amdgpu runs graphics 11 (`mes_v11_0_hw_init` with the MES owning the KIQ): both MES pipes reset, started at the address their firmware headers give (`uc_start_addr`, 0xFFFFFFFF_F0005000 for both images on 11.5.1) and unhalted (`mes_v11_0_enable`); the RLC told that the KIQ is the MES's pipe 1 (RLC_CP_SCHEDULERS 0xE8); the KIQ's MQD (`mes_v11_0_mqd_init`) loaded through its HQD registers (doorbell 0xC * 2) and its ring test; the scheduler queue on pipe 0 (doorbell 0xB * 2) mapped by the KIQ's MAP_QUEUES (ME 2, engine 5); then the scheduler's 64-dword API frames, each followed by QUERY_SCHEDULER_STATUS, whose fence says it is done: SET_HW_RESOURCES (the VMID, HQD and SDMA masks, the GC, MMHUB and OSSSYS register bases, flags 0x447), SET_HW_RESOURCES_1 (firmware 0x52 on), QUERY_SCHEDULER_STATUS; SET_RESOURCES on the KIQ for every queue (`amdgpu_gfx_mes_enable_kcq`). The gfx and compute queues are then mapped by ADD_QUEUE with `map_legacy_kq`. The frame layouts were checked by compiling Linux's `mes_v11_api_def.h`. **On the Framework Desktop: up in 732 us at the first try (firmware 0x92 on the scheduler, 0x75 on the KIQ), every frame through the doorbell, status 1; it maps both gfx queues and the compute queue, and the compute queue now moves by its doorbell.** Firmware below 0x47 (no `map_legacy_kq`) is not driven. If any step fails, the queues and the MES are stopped and the MEC's KIQ below is used instead, and the device reports step MES after the other tests. At shutdown the queues are removed by REMOVE_QUEUE (`unmap_legacy_queue`; `remove_queue_after_reset` for compute from firmware 0x60), the scheduler queue is dequeued and the MES pipes halted (`mes_v11_0_kiq_hw_fini`); that path has run only in the host test, since a live run ends by cutting the power. |
| KIQ | `AmdGfx11Rings` | The fallback when the MES does not come up. `gfx_v11_0_cp_resume` as amdgpu runs it by default (`async_gfx_ring=1`), with the KIQ on the MEC (the path amdgpu takes when the MES does not own the KIQ): the doorbell ranges, the MEC and the ME and PFP unhalted before any queue exists, the RLC told which queue is the KIQ (MEC 1, pipe 3, queue 0: what the firmware already had in RLC_CP_SCHEDULERS), its MQD written and loaded into the HQD registers (`gfx_v11_0_kiq_init_register`), SET_RESOURCES, then the KIQ's ring test (WRITE_DATA to SCRATCH_REG0). **Passes on the Framework Desktop in 42 us, through the doorbell** (doorbell 0, BAR 2). Without a doorbell the MEC's write-pointer polling, then the HQD register, are tried. |
| gfx rings 0 and 1 | `AmdGfx11Rings` | `gfx_v11_0_cp_async_gfx_ring_resume`: an MQD for each gfx pipe (`gfx_v11_0_gfx_mqd_init`: kernel queue, doorbells 0x8B * 2 and 0x8C * 2), MAP_QUEUES for both through the KIQ and a KIQ ring test (with the MES: ADD_QUEUE), then `gfx_v11_0_cp_gfx_start`: the clear state through ring 0, CLEAR_STATE through ring 1, and the ring test (SET_UCONFIG_REG writes 0xDEADBEEF to SCRATCH_REG0). **Passes on the Framework Desktop in 47 us, through the doorbell**; both queues active, ring 1's CLEAR_STATE consumed. Programming CP_RB0/CP_RB1 directly (`async_gfx_ring=0`) did not work on this machine: the PFP waited forever on a register read (CP_STALLED_STAT2.PFP_RCIU_READ_PENDING) with the register or the doorbell, and a pipe reset, GFXOFF disallowed or the RLC's gating off changed nothing. At shutdown both queues are unmapped through the KIQ (UNMAP_QUEUES), then the ME, PFP and MEC are halted. |
| Compute ring | `AmdGfx11Rings` | One compute queue (MEC 1, pipe 0, queue 0, doorbell 3 * 2, 8 KiB): its MQD as `gfx_v11_0_compute_mqd_init` writes it, mapped by the MES (ADD_QUEUE), or without it loaded through the queue's HQD registers the way the KIQ is (`gfx_v11_0_kiq_init_register`). Then the ring test (SET_UCONFIG_REG), the IB test (`gfx_v11_0_ring_test_ib`: WRITE_DATA to memory inside an indirect buffer, after ACQUIRE_MEM's cache sync and before a RELEASE_MEM fence), and a compute shader: 4 workgroups of 64 wave32 threads, each storing `g * 0x9E3779B1 ^ seed` at its global index (12 instructions assembled with llvm-mc 19 for gfx1151, checked by disassembly), which the CPU compares value by value. **On the Framework Desktop: ring test 49 us (doorbell), IB 70 us, dispatch 117 us with all 256 values right.** The KIQ's MAP_QUEUES for a compute queue is not used: on this machine the MEC's KIQ stopped for good at that packet (identical to amdgpu's, with amdgpu's MQD) whether it came before or after the gfx mapping, with any of the three ways to start the ring and with an 8 KiB ring; amdgpu never sends it on graphics 11, where the MES maps compute queues. Through the MES the same queue runs the same tests (ring 49 us by the doorbell, IB 51 us, dispatch 108 us). At shutdown the queue is removed by the MES, or dequeued through CP_HQD_DEQUEUE_REQUEST. |
| User queues | `AmdGpuVm`, `AmdGfx11Rings` (`AmdGfx11Mes.cpp`, `AmdGfx11UserQueueTest.cpp`) | Queues of processes scheduled by the MES, as amdgpu's user queues map them (`mes_userq_map`). Each process has its own GPU address space (`AmdGpuVm`, after `amdgpu_vm`): 4-level tables (9 bits a level, 4 KiB pages) built from a pool of carve-out pages (`AmdCarvePagePool`), PTEs as `gmc_v11_0` makes them (VALID, READABLE, WRITEABLE, EXECUTABLE, MTYPE), refusing overlaps and rolling back a map that runs out of tables. A compute queue of the process is described by an MQD without the kernel's PRIV_STATE/KMD_QUEUE bits whose addresses are process addresses, and given to the MES by ADD_QUEUE (flags 0): the PASID, the root PDE, the address range, the quanta, a process and a gang context page, the priority, the VM context control, and the write pointer by its GPU address (MES API 2 and up). The MES picks a VMID (8 to 15) and writes the page table into it. A process's TLB entries are flushed the way amdgpu does with the MES running (its KIQ is marked not ready, so the KIQ's INVALIDATE_TLBS is never sent; this machine's MES KIQ never finished one): each VMID whose GCVM_CONTEXTn_PAGE_TABLE_BASE_ADDR holds the process's root is flushed on both hubs by invalidation engine 17, flush type 2. REMOVE_QUEUE ends a queue; a queue that hung (its wave halted) cannot be preempted, so it is first reset by the MES's RESET frame with `reset_queue_only` (amdgpu's `mes_userq_reset`). The self-test: two processes with the same addresses (one at each table level) backed by different pages, each queue's ring test, a dispatch on both at once, a page swapped under the same address with a TLB flush, a store to an address the process never mapped, then the faulted process reset and removed and the other one dispatching again. **Passes on the Framework Desktop: both ring tests (36 us each, in VMIDs 8 and 9), both processes dispatching at once in 220 us with every value in its own page, the TLB flush (VMID 8, 45 us) and the dispatch after it reaching only the new page, the fault recorded with the right VMID, address and direction, the faulted queue reset in 97 us and removed in 52 us, the other process's dispatch after it right in 44 us, and the engine idle afterwards.** Found there: the CP reaches a queue's ring, IB and EOP buffer as instructions, so those pages need EXECUTABLE (without it: PERMISSION_FAULTS 0x8 at the first fetch, and at the first RELEASE_MEM); a faulting store halts its wave (no trap handler), so that queue never reaches its fence, and REMOVE_QUEUE on it without the reset never finishes. |
| SDMA 0 ring | `AmdGfx11Rings` | `sdma_v6_0_gfx_resume_instance` for queue 0 (16 KiB, write pointer in bytes, polled copy in memory), then the ring test (a WRITE_LINEAR packet stores 0xDEADBEEF in memory). **Passes on the Framework Desktop in 10 us** with the write pointer in its register. If that does not move it, the doorbell (0x100 * 2) is tried. SDMA is tried even when the gfx ring failed. |
| 3D draws | `AmdGfx11Rings` (`AmdGfx11RenderDraw.cpp`, `AmdGfx11Draw.cpp`), `rdna3::compile_tgsi` | The graphics pipeline as graphics 11 has it: NGG only (primitive shader in passthrough mode, wave32), the vertex shader's parameters written to the attribute ring by buffer stores and read by `lds_param_load` / `v_interp_p10_f32` / `v_interp_p2_f32`, linear RGBA8 colour targets (the pitch in MIP0_WIDTH). The boot's own test draws one triangle from hand-assembled shaders (`AmdGfx11DrawTest.cpp`) and checks every pixel; `AmdGfx11Rings::draw` then takes any `Gfx11DrawRequest` (compiled TGSI shaders, up to 8 targets, 16 textures and samplers, one blend state, viewport, scissor, culling) and is the base of the Direct3D adapter (docs/Direct3DKernelMode.md, "The GPUs"). **On the Framework Desktop: the triangle in 35 ms with 0 wrong pixels, the render node's tests and the Direct3D self-test pass, and 22 Direct3D conformance scenes draw what the CPU renderer draws, none differing; it is then the default Direct3D adapter and presents to the screen. Since the CPU fallback (`Gfx11HybridDevice`) all 145 scenes pass, the engine drawing 44 of their draws and the CPU renderer the rest. Images live in the carve-out (`AmdImageHeap`, write-back for the CPU, lines written back and dropped around each draw): a draw into 1920 x 1080 takes 551 us there against 259 ms when its target is copied.** Found there: an NGG wave starts with EXEC empty but for lane 0, so the shader sets it first (`s_mov_b32 exec_lo, -1`, as ACO does); graphics 11.5 needs ACO's export-priority and VALU-forwarding workarounds (`s_setprio`, `s_waitcnt_depctr` after every SALU write to EXEC); both of a target's SX_BLEND_OPT_CONTROL bits mean blend bypass; an 8-bit target must get FP16 colour exports (RB+), or the CB blends the alpha with the colour's factors (found with a probe of four blend states). Host checks: `Gfx11DrawStreamTest` (layout, descriptors, every register of the stream), `Rdna3CompilerTest` (the compiled shaders on a wave32 emulator, `Rdna3Emu`, against a TGSI interpreter, with partly covered quads and NGG wave shapes), `Rdna3IsaTest` (the encoder against llvm-mc). |

Every write and read pointer is polled: there is no interrupt handler (IH 6.1) yet. At shutdown the SDMA queue is turned off and the CP and SDMA
are halted before the PSP's ring is taken down. The boot log shows the CP's and the MEC's state as amdgpu's hang dump reads them; when a
ring test fails, the bring-up is stopped (the graphics engine is left to the firmware).

`tests/AmdSoc21Test.cpp` runs this against a model of the PSP, SMU, both hubs, the MES (its pipes' start addresses and versions, its KIQ,
the scheduler queue and every API frame's fields), the MEC with its KIQ (HQD registers banked by queue, MAP_QUEUES read from the MQD), the
fallback from a dead or silent MES or old MES firmware to the MEC's KIQ, user queues (the MES's VMIDs, a 4-level walk per VMID with a TLB that only a flush of that VMID empties, permission bits, fault records, a faulting queue that halts, the ADD_QUEUE and REMOVE_QUEUE fields and the user MQD), the gfx queues, a compute queue that runs indirect buffers and checks the dispatched shader against its assembled bytes, and SDMA, which parse every packet put in the rings, and engines that move only on a doorbell. The test checks the image cuts against the real files, with truncations and bit flips.
Not done yet: gfx and SDMA user queues, a driver interface that lets programs own an address space, map memory and their doorbell page and submit work (the user queues are only the kernel's self-test so far), a trap handler (so a faulting wave is reported to its program instead of halting), the fault interrupt (faults are only polled), finding hung queues (MES hang detection) and the MMIO reset fallback, NBIO's CSDMA doorbell range, interrupts, power gating (GFXOFF stays off: the driver never sends AllowGfxOff), the shader constants of `gfx_v11_0_constants_init`
(SH_MEM, GDS), DCN, depth and stencil for 3D (tiled depth surfaces: graphics 10 and later have no linear ones), draws that stay on the GPU instead of
uploading and reading back their targets each time, and 3D or compute work submitted by programs through their own queues. Only graphics 11.5.1's microcode is shipped; 11.5.0 (Strix Point) and 11.5.2 (Krackan) are refused.

## NPU

Written from the Linux `drivers/accel/amdxdna` driver (register offsets, message layouts, sequences); tested against a simulated NPU
(`tests/AmdXdnaHwTest.cpp`) and on the real Strix Halo NPU (npu5) through `scripts/hil-run.py`. There, a 4096x4096 by 64-vector 8-bit product
takes 1.5 ms (1.4 TOPS), against 87 ms on the CPU, with the same sums. The firmware leaves PCI memory decoding off, and the driver turns it on. The linux-firmware NPU images are in `firmware/amdnpu/<id>_<rev>/` (`npu.sbin`, `npu_7.sbin`) and
pass the PSP load path in the test. The boot loads them from the boot volume, or from `/Linux/lib/firmware/amdnpu` if there are any. linux-firmware has none for the AIE4 parts.

| File | What it does |
| --- | --- |
| `AmdXdnaHw` | `amd_xdna_identify(device, revision)`: 1502/00 npu1 (XDNA), 17F0/10, /11, /20 npu4/5/6 (XDNA 2), 17F2 and 1B0B (PF), 17F3 and 1B0C (VF) rev 10 npu3 (AIE4). Per-model layout (BARs, PSP/SMU registers, mailbox bases, firmware names, DPM tables). Read-only `probe()`, SMU power/clock/DPM commands, PSP firmware load (64 KiB aligned DMA copy) and start/stop. |
| `AmdXdnaMailbox` | The management ring protocol (16-byte headers, tombstone wrap, 8 slots, matching by id), polled. Everything the device writes is bounds-checked; a corrupt ring breaks the channel and nothing outside the rings is read. |
| `AmdXdnaMessages` | Management messages: suspend/resume, PASID, runtime config, firmware/AIE/tile/protocol queries, device revision, time quota, create/destroy context, map host buffer. |
| `AmdXdnaDevice` | The bring-up of `aie2_hw_start` (SMU, PSP, alive word, channel, protocol check, runtime config, DPM, queries) with unwinding on failure, and stop. AIE4 comes up only as far as the channel (its message set is not ported). |
| `AmdXdnaNpu` / `SystemNeuralProcessingUnit` | The boot line names the model by (device, revision); `probe_registers` reads the AMD NPU's status read-only; `start_amd_device` brings it up with a firmware image and puts `AmdXdnaAccelerator` in its place (`TCOS_AMD_NPU`). |
| `AmdXdnaExecutor`, `AmdXdnaAccelerator`, `Compiler/` | A context on the whole array, matrix products on it, and the compiler for its programs: [AmdNpu.md](AmdNpu.md). XDNA 2 only. |

Not done: interrupts/MSI-X, IOMMU/PASID setup beyond PASID 0, error-event buffers, sharing the array between contexts (the column resolver), AIE4
messages, and programs for the first XDNA: there the CPU computes.
