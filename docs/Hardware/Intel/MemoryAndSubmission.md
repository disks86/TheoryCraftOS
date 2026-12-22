# Intel GPU memory management and command submission

How every generation of Intel integrated and discrete graphics maps memory for the GPU (global GTT, per-process GTT, stolen memory,
fences) and how work reaches the engines (ring buffers, execlists, logical ring contexts), together with the power wells that guard the
registers (forcewake), render-standby and frequency control (RC6, RPS), engine and device reset, and the two Linux user interfaces
(i915 and xe) that real programs are written against.

## 1. Scope and identification

This document is the shared subsystem reference for the Intel vendor folder. It covers one topic across all generations; what each
generation's engines draw with is in the per-generation documents ([Gen3.md](Gen3.md), [Gen4Gen5.md](Gen4Gen5.md),
[Gen6SandyBridge.md](Gen6SandyBridge.md), [Gen7IvyBridgeHaswell.md](Gen7IvyBridgeHaswell.md), [Gen8Broadwell.md](Gen8Broadwell.md),
[Gen9Skylake.md](Gen9Skylake.md), [Gen11IceLake.md](Gen11IceLake.md), [Gen12XeLP.md](Gen12XeLP.md), [XeHPG.md](XeHPG.md),
[Xe2Xe3.md](Xe2Xe3.md)). Submission through the GuC firmware is in [GuCHuC.md](GuCHuC.md); this document describes the hardware
underneath it (contexts, descriptors, rings) and the direct, firmware-free submission paths.

The device is always PCI vendor `0x8086`, class `0x03`, at `00:02.0` for integrated parts. The generation decides which of the
mechanisms below exist:

| Generation ("gen") | Platforms | GGTT entry | Per-process tables | Submission | Forcewake | RC6 / RPS |
|---|---|---|---|---|---|---|
| 2 | i830, i845G, i85x, i865G | 32-bit, 32-bit addresses | none | ring buffer | none | none |
| 3 | i915G/GM, i945G/GM, G33, Q33/Q35, Pineview | 32-bit (36-bit addresses on G33/Pineview) | none | ring buffer | none | none |
| 4 | i965G/GM, G45/GM45 (G4x) | 32-bit, 36-bit addresses | none | ring buffer | none | none |
| 5 | Ironlake | 32-bit, 36-bit addresses | none | ring buffer (2 rings) | none | RC6 + software RPS |
| 6 | Sandy Bridge | 32-bit, 40-bit addresses | aliasing, 2 levels, 2 GiB | ring buffer (3 rings) | 1 domain | RC6, RC6p, RC6pp; RPS |
| 7 | Ivy Bridge, Valleyview (Bay Trail) | 32-bit, 40-bit addresses | aliasing, 2 levels, 2 GiB | ring buffer (3 rings) | 1 (2 on VLV) | as gen 6 (VLV: Punit) |
| 7.5 | Haswell | 32-bit, 39-bit addresses | aliasing, 2 levels, 2 GiB | ring buffer (4 rings) | 1 domain | RC6; RPS |
| 8 | Broadwell, Cherryview (Braswell) | 64-bit | full, 4 levels 48-bit (CHV: 3 levels 32-bit) | execlists (ELSP) | 1 (2 on CHV) | RC6; RPS |
| 9 | Skylake, Broxton, Kaby Lake, Geminilake, Coffee Lake, Comet Lake | 64-bit | full, 4 levels, 48-bit | execlists (ELSP) or GuC | 3 domains | RC6; RPS |
| 11 | Ice Lake, Elkhart Lake, Jasper Lake | 64-bit | full, 4 levels, 48-bit (EHL/JSL 36-bit) | execlists (ELSQ) or GuC | per engine | RC6; RPS |
| 12 | Tiger Lake, Rocket Lake, DG1, Alder Lake, Raptor Lake (Xe_LP) | 64-bit | full, 4 levels, 48-bit (DG1 47-bit) | execlists (ELSQ) or GuC | per engine | RC6; RPS |
| 12.55 | DG2 / Alchemist, ATS-M (Xe_HPG) | 64-bit, local-memory bit | full, 4 levels, 48-bit, 64K pages | GuC (execlists exist) | per engine | GuC |
| 12.70 to 12.74 | Meteor Lake, Arrow Lake (Xe_LPG + Xe_LPM+ media GT) | 64-bit, PAT bits | full, 4 levels, 48-bit | GuC (execlists exist) | per engine, per GT | GuC |
| 20, 30, 35 | Lunar Lake, Battlemage, Panther Lake and later (Xe2, Xe3) | 64-bit, PAT bits | full, 5 levels | GuC (execlists exist) | per engine, per GT | GuC |

"Aliasing" means one set of per-process tables shared by every context, mirroring the global table, so that only the privilege
separation differs. "Full" means each context has its own address space.

The graphics generation of Meteor Lake and later is read from the hardware: `GMD_ID` at `0xd8c` (graphics) and `0x380d8c` (media):
architecture in bits 31:22, release in bits 21:14, revision in bits 5:0. Earlier devices are identified by PCI device ID only (the ID
lists are in the per-generation documents).

## 2. Sources

Linux kernel 7.4-rc7 (commit 21eda3ea) and Mesa 27.0.0-devel (commit 3a97c266).

| Path | What it gave |
|---|---|
| `drivers/char/agp/intel-gtt.c`, `drivers/char/agp/intel-agp.h` | Gen 2 to 5 GTT: BARs, `PGETBL_CTL`, entry formats, GMCH control word, chipset flush |
| `arch/x86/kernel/early-quirks.c`, `include/drm/intel/i915_drm.h` | Stolen memory base and size decoding for every generation |
| `drivers/gpu/drm/i915/gt/intel_ggtt.c`, `intel_gtt.c`, `intel_gtt.h` | Gen 6+ GGTT probing, entry formats, invalidation, private PAT, GTT workarounds |
| `drivers/gpu/drm/i915/gt/gen6_ppgtt.c`, `gen8_ppgtt.c` | Per-process table formats and how they are loaded |
| `drivers/gpu/drm/i915/gem/i915_gem_stolen.c` | Stolen reserved area, DG1/DG2/MTL stolen in local memory |
| `drivers/gpu/drm/i915/gt/intel_ggtt_fencing.c`, `gem/i915_gem_tiling.c` | Fence registers, tiling limits, bit-6 swizzling |
| `drivers/gpu/drm/i915/gt/intel_ring_submission.c`, `gen2_engine_cs.c`, `gen6_engine_cs.c` | Legacy ring bring-up, `MI_SET_CONTEXT` sequence |
| `drivers/gpu/drm/i915/gt/intel_execlists_submission.c`, `gen8_engine_cs.c`, `intel_engine_cs.c` | Execlists: ELSP/ELSQ, CSB, request framing, engine bases, context sizes |
| `drivers/gpu/drm/i915/gt/intel_lrc.c`, `intel_lrc.h`, `intel_lrc_reg.h` | Logical ring context image, descriptor, indirect-context batches |
| `drivers/gpu/drm/i915/gt/intel_engine_regs.h`, `intel_gt_regs.h`, `intel_gpu_commands.h`, `i915_reg.h` | Register and command definitions |
| `drivers/gpu/drm/i915/intel_uncore.c` | Forcewake domains, request/ack protocol, range and shadow tables, GT FIFO |
| `drivers/gpu/drm/i915/gt/intel_gt_mcr.c`, `intel_workarounds.c` (steering setup only), `drivers/gpu/drm/xe/xe_gt_mcr.c`, `xe_gt_topology.c` | Multicast register steering: selectors, tables, target choice |
| `drivers/gpu/drm/i915/gt/intel_gt_irq.c`, `include/drm/intel/intel_gmd_interrupt_regs.h` | Engine interrupt enables, masks and the gen 11 identity handshake |
| `drivers/gpu/drm/i915/gt/intel_llc.c`, `include/drm/intel/vlv_iosf_sb_regs.h`, `drivers/gpu/drm/i915/display/vlv_clock.c` | Ring frequency table, Valleyview/Cherryview Punit frequency registers and reference clock |
| `drivers/gpu/drm/i915/gem/i915_gem_execbuffer.c`, `drivers/gpu/drm/i915/i915_cmd_parser.c` | Execbuffer argument rules and error codes, command parser applicability |
| `drivers/gpu/drm/xe/xe_exec.c`, `xe_bo.c`, `xe_exec_queue.c` (the ioctl entry points) | xe argument rules and error codes |
| `drivers/gpu/drm/i915/gt/intel_rc6.c`, `intel_rps.c`, `intel_gt_clock_utils.c`, `intel_pcode.c` | RC6 and RPS programming, GT clock, pcode mailbox |
| `drivers/gpu/drm/i915/gt/intel_reset.c`, `intel_tlb.c` | Reset sequences per generation, TLB invalidation registers |
| `drivers/gpu/drm/xe/xe_ggtt.c`, `xe_pt.c`, `xe_vm.c`, `xe_pat.c`, `xe_ttm_stolen_mgr.c` | Xe_LP to Xe3: GGTT, page tables, PAT tables, stolen |
| `drivers/gpu/drm/xe/xe_lrc.c`, `xe_execlist.c`, `xe_ring_ops.c`, `xe_hw_engine.c` | Xe_LP to Xe3: context image, submission, job framing |
| `drivers/gpu/drm/xe/xe_force_wake.c`, `xe_gt_idle.c`, `xe_gt.c`, `xe_guc_tlb_inval.c` | Xe_LP to Xe3: forcewake, RC6, reset, TLB invalidation |
| `drivers/gpu/drm/xe/regs/*.h`, `drivers/gpu/drm/xe/instructions/*.h` | Register and command definitions (xe names) |
| `include/uapi/drm/i915_drm.h`, `include/uapi/drm/xe_drm.h` | The two user interfaces |
| Mesa `src/intel/dev/i915/intel_device_info.c`, `src/intel/vulkan/i915/anv_device.c`, `src/gallium/drivers/iris/iris_screen.c`, and a symbol census of `src/intel`, `src/gallium/drivers/{iris,crocus,i915}` | Which ioctls, parameters and flags the user-mode drivers use and which they refuse to run without (17.3) |
| `drivers/gpu/drm/i915/gem/i915_gem_context.c`, `i915_gem_create.c`, `i915_gem_mman.c`, `i915_gem_domain.c`, `i915_gem_tiling.c`, `i915_gem_userptr.c`, `i915_gem_wait.c`, `i915_gem_busy.c`, `i915_gem.c`, `i915_query.c`, `i915_getparam.c`, `i915_user_extensions.c`, `i915_cmd_parser.c` (tables) | Per-ioctl semantics and error codes (IoctlSemantics companion), command-parser tables (CommandParser companion) |
| `drivers/gpu/drm/xe/xe_sync.c`, `xe_wait_user_fence.c`, `xe_query.c`, `xe_vm_madvise.c`, `xe_vm.c` (bind ioctl), `xe_exec_queue.c` (property setters), `xe_gt_sriov_vf.c`, `xe_memirq.c`, `Kconfig.profile` | xe semantics (IoctlSemantics companion), SR-IOV VF GGTT range and memory-based interrupts (9.2) |
| `drivers/gpu/drm/i915/gt/selftest_lrc.c` (`live_lrc_fixed`, `live_lrc_layout`) | Confirmation of the context-image slot indices of 10.4.2 against hardware-saved images |
| Mesa `src/intel/dev/intel_device_info.c` (Xe_LP subslice counts), `src/intel/vulkan_hasvk/anv_device.c`, `src/gallium/drivers/crocus/crocus_screen.c`, `crocus_bufmgr.c`, `src/gallium/winsys/i915/drm/*.c`, `src/intel/tools/aub_write.c`, `src/intel/genxml/gen75.xml`; Mesa-amber `src/intel/genxml/gen6.xml`; libdrm `intel/intel_bufmgr_gem.c`, `intel/intel_decode.c`; igt-gpu-tools `include/intel_gpu_commands.h` | Start-up needs of crocus, hasvk, i915g (IoctlSemantics companion); DSS steering for Xe_LP (6.7); `MI_SEMAPHORE_MBOX` fields (10.2.1); ELSQ use (10.3.3) |
| Linux 3.10 `drivers/gpu/drm/i915/intel_ringbuffer.c` and `intel_pm.c`; Linux 4.0 and 4.14 `intel_uncore.c` (fetched as raw files from the `torvalds/linux` GitHub mirror, tags v3.10, v4.0, v4.14) | Gen 6/7 semaphore signal and wait sequences (10.2.1); the earlier unmasked Sandy Bridge forcewake writes (6.2); no gen 2 reset in those versions either (15.3) |
| Intel, "Lakefield Graphics PRM Vol 8: Command Stream Programming", IHD-OS-LKF-Vol 8-4.21 (Intel public document 682647) | CSB in the status page, switch-type/reason inference, proxy submission bit, golden-context method (10.3.3, 10.3.4) |
| Intel, Lakefield PRM Vol 2c "Command Reference: Registers" part 1 (IHD-OS-LKF-Vol 2c-5.21): "Context Status Buffer Interrupt Mask Register", "Execlist Control Register", "Execlist Status", "Execlist Submission Queue Contents"; Vol 2d "Command Reference: Structures" (IHD-OS-LKF-Vol 2d-5.21): "Context Status" | `CSB_INTERRUPT_MASK`, `EXECLIST_CONTROL`, gen 11 `EXECLIST_STATUS`, eight-element submission queue, gen 11 status-dword fields (10.3.3, 10.3.4) |
| Intel, DG1 PRM Vol 2d "Command Reference: Structures" (IHD-OS-DG1-Vol 2d-2.21): "Context Status", "Hardware Status Page Layout" | Gen 12 CSB entry including the wait-detail encoding and VF-number fields; status-page CSB location (10.3.4) |
| Intel, Sandy Bridge PRM Vol 1 Part 3 (IHD-OS-V1 Pt3-05 11): "MI_SEMAPHORE_MBOX", `RVSYNC`/`RBSYNC`, `SEMA_REG`; Vol 1 Part 1 (MMIO map) | Semaphore comparison rule, register-select values and dword 2 on Sandy Bridge (10.2.1); `0x6070` range reserved on gen 6 (15.3) |
| `drivers/gpu/drm/i915/gvt/execlist.h` | Gen 8 to 10 `EXECLIST_STATUS` fields (10.3.4) |
| Mesa `src/gallium/drivers/iris/iris_batch.c`, `iris_batch.h`, `iris_bufmgr.c`, `xe/iris_kmd_backend.c` | iris batch chaining and buffer cache (IoctlSemantics 3.1) |
| Mesa `src/intel/vulkan/anv_batch_chain.c`, `i915/anv_batch_chain.c`, `xe/anv_batch_chain.c`, `genX_cmd_buffer.c`, `genX_cmd_draw_generated_*.h`; `src/gallium/drivers/iris/iris_fence.c`, `iris_fine_fence.c`, `i915/` and `xe/iris_kmd_backend.c`; `src/vulkan/runtime/vk_drm_syncobj.c`, `vk_queue.c`; `src/vulkan/wsi/wsi_common.c`, `wsi_common_drm.c`; `src/gallium/frontends/dri/dri_drawable.c`; Linux `drivers/gpu/drm/drm_syncobj.c`, `drivers/dma-buf/dma-buf.c`, `include/uapi/drm/drm.h`, `include/uapi/linux/dma-buf.h`, `sync_file.h`; igt-gpu-tools `tests/syncobj_*.c` | anv batch chaining and submission, the DRM sync-object and dma-buf sync-file interfaces, the per-frame fence pattern of iris and anv (MesaSubmission companion) |

Companion files, generated by scripts from the headers above:

- [MemoryAndSubmission.Registers.md](MemoryAndSubmission.Registers.md): the registers and fields of the headers listed there (the two
  large i915 headers restricted to the registers this document uses). A few registers this document names come from other headers and
  are given only here, with their offset and fields: `GEN12_GUC_TLB_INV_CR` and `GEN8_GTCR` (`uc/intel_guc_reg.h`),
  `GEN12_OA_TLB_INV_CR` (`i915_perf_oa_regs.h`), `HSW_GTT_CACHE_EN`, `HECI_H_GS1`/`HECI_H_CSR`, `GEN9_RP_STATE_LIMITS`,
  `GEN11_GT_VEBOX_VDBOX_DISABLE`, `HSW_PAVP_FUSE1`, `MTL_GSCPSMI_BASEADDR_LSB/MSB` and the `IFPADDR` bridge registers.
- [MemoryAndSubmission.ContextLayout.md](MemoryAndSubmission.ContextLayout.md): the logical ring context register state, dword by dword,
  for each generation and engine class.
- [MemoryAndSubmission.Forcewake.md](MemoryAndSubmission.Forcewake.md): which register ranges need which power well, per platform.
- [MemoryAndSubmission.Steering.md](MemoryAndSubmission.Steering.md): which register ranges are replicated per hardware unit, per
  platform, and how reads are steered.
- [MemoryAndSubmission.Commands.md](MemoryAndSubmission.Commands.md): the MI commands used for submission.
- [MemoryAndSubmission.UapiI915.md](MemoryAndSubmission.UapiI915.md) and [MemoryAndSubmission.UapiXe.md](MemoryAndSubmission.UapiXe.md):
  ioctl numbers, structure layouts with byte offsets, and constants.
- [MemoryAndSubmission.CommandParser.md](MemoryAndSubmission.CommandParser.md): the i915 command parser's command tables, default
  length masks and register whitelists for gen 7 and the gen 9 blitter (generated from `i915_cmd_parser.c` and the register headers).

Written by hand:

- [MemoryAndSubmission.IoctlSemantics.md](MemoryAndSubmission.IoctlSemantics.md): what each i915 and xe ioctl does with its
  arguments, in order, with every error code; what the older Mesa drivers need at start-up.
- [MemoryAndSubmission.MesaSubmission.md](MemoryAndSubmission.MesaSubmission.md): how anv builds, chains and submits its batch buffers
  (i915 and xe), the DRM sync-object and dma-buf sync-file ioctls with their rules and error codes, and the fence and sync-object
  pattern iris and anv follow from frame to frame.

## 3. Hardware overview

```
 CPU -- BAR 0 (GTTMMADR): registers | GTT entries (GSM)       stolen memory (DSM, taken from RAM by firmware)
     -- BAR 2 (GMADR):    aperture = CPU window onto the GGTT (gen 2 to 12 integrated)
                          or local memory (DG1, DG2, Battlemage; Meteor Lake: stolen memory)

 graphics virtual address --> GGTT  (one table, kernel owned)        --> page of RAM / stolen / local memory
                          --> PPGTT (per context, gen 6 and later)   --> page of RAM / local memory

 engine (command streamer):  RING_START/HEAD/TAIL/CTL --> ring buffer in GGTT --> MI_BATCH_BUFFER_START --> batch in PPGTT
 execlists (gen 8+):         ELSP/ELSQ <-- context descriptor --> context image in GGTT (holds the ring registers)
```

- The **global GTT (GGTT)** is a flat array of entries, one per 4 KiB page of graphics address space. Its storage (the "GSM", graphics
  stolen memory for the GTT) is reserved by firmware and is written through the upper half of BAR 0. The kernel-owned objects live
  there: ring buffers, context images, hardware status pages, GuC firmware, display framebuffers.
- The **aperture** is a CPU-visible window: a CPU access to offset X of BAR 2 reaches the page that GGTT entry X/4096 points to,
  detiled through a fence register if one covers the address. Discrete and Meteor Lake and later parts have no aperture.
- The **per-process GTT (PPGTT)** is a multi-level page table walked by the hardware, selected per context. User batches run in it.
- **Stolen memory (DSM)** is RAM that firmware removed from the memory map. The display framebuffer set up by firmware lives there, and
  a driver may allocate from it (frame-buffer compression needs it, as it wants physically contiguous memory below 4 GiB).
- An **engine** has a command streamer with its own register block at a per-engine base. All engines share the register layout.
- **Forcewake**: from gen 6 on, most of the GT register space sits in power wells that turn off by themselves (RC6). A register access
  must hold the well awake.

## 4. Bus resources

### 4.1 BARs

| Generation | BAR 0 | BAR 1 | BAR 2 | BAR 3 | BAR 4 |
|---|---|---|---|---|---|
| 2 (i8xx) | GMADR (aperture) | MMIO, 512 KiB; GTT at MMIO + `0x10000` | I/O | | |
| 3 (915, 945, G33, Pineview) | MMIO | I/O | GMADR | GTT (separate BAR) | |
| 4 (965) | GTTMMADR: MMIO, GTT at + 512 KiB | | GMADR | | I/O |
| 4.5, 5 (G4x, Ironlake) | GTTMMADR: MMIO, GTT at + 2 MiB | | GMADR | | I/O |
| 6, 7 | GTTMMADR 4 MiB: MMIO in the low 2 MiB, GTT in the high 2 MiB | | GMADR (64 to 512 MiB) | | I/O |
| 8 to 12 integrated | GTTMMADR 16 MiB: MMIO in the low 8 MiB, GTT in the high 8 MiB | | GMADR | | I/O |
| DG1, DG2, Battlemage | GTTMMADR 16 MiB, same split | | local memory (LMEMBAR) | | |
| Meteor Lake and later integrated | GTTMMADR 16 MiB, same split | | 256 MiB: GSM at 0 (8 MiB), stolen memory from 8 MiB | | |

All memory BARs are 64-bit from gen 4 on. The GTT half of BAR 0 may be mapped write-combining on gen 3 to 10, with these exceptions:
Ironlake with VT-d active, Broxton and Geminilake, and gen 11 and later must use an uncached mapping, because those devices drop GTT
writes that arrive wider than 64 bits (a write-combining buffer flushes as larger bursts).

DMA address width: 32 bits on gen 2 and 915/945, 36 bits on G33/Pineview/gen 4/gen 5, 40 bits on gen 6 and 7 (39 on Haswell entries),
39 to 46 bits on gen 8 and later (the entry format has room for bits 45:12 on Meteor Lake, 51:12 in the xe-era format).

### 4.2 Bridge and device configuration registers

Gen 2 to 5 keep the memory configuration in the host bridge (`00:00.0`); gen 6 and later mirror it in the graphics device itself.

| Register | Where | Meaning |
|---|---|---|
| `GMCH_CTRL` | bridge config `0x52`, 16 bits (gen 2 to 5) | Bit 2 (gen 2: enable the integrated device; must be set and read back). Stolen size field `GMS`, GTT size field `GGMS`; see 9.1 |
| `SNB_GMCH_CTRL` | device and bridge config `0x50`, 16 bits (gen 6 and later) | `GMS` and `GGMS`; see 9.1 |
| `BSM` | device config `0x5c`, 32 bits (gen 3 to 10) | Base of stolen memory, bits 31:20 |
| `BSM` (64-bit) | device config `0xc0`/`0xc4` (gen 11 and later) | Base of stolen memory, bits 63:20 |
| `I915_GDRST` | device config `0xc0`, 8 bits (gen 3, 4) | Reset control; see 15.3 |
| `IFPADDR` | bridge config `0x60` (915/945, 32 bits) or `0x70`/`0x74` (G33, gen 4, gen 5; 64 bits) | Chipset write-buffer flush page; bit 0 = enabled; see 6.6 |
| `SMRAM_MISCC` | bridge config `0x70` (i810/i815 only) | Bit 16 selects a 32 MiB instead of a 64 MiB aperture |
| `GGC` | MMIO `0x108040` (Meteor Lake and later) | Mirror of the GMCH control word, used because the config copy is not reliable there |
| `DSMBASE` | MMIO `0x1080c0`, 64 bits (gen 11 and later, discrete) | Stolen base, bits 63:20 |
| `GSMBASE` | MMIO `0x108100`, 64 bits | GSM base, bits 63:20 |

### 4.3 Engine register bases

Every engine register in this document is written `base + offset`. The bases:

| Engine | Gen 2, 3 | Gen 4, 5 | Gen 6 to 10 | Gen 11 and later |
|---|---|---|---|---|
| Render (RCS0) | `0x2000` | `0x2000` | `0x2000` | `0x2000` |
| Video decode (VCS0, "BSD") | - | `0x4000` (G4x, Ironlake) | `0x12000` | `0x1c0000` |
| VCS1 | | | `0x1c000` (gen 8, 9 GT3/GT4) | `0x1c4000` |
| VCS2, VCS3 | | | | `0x1d0000`, `0x1d4000` |
| VCS4 to VCS7 (Xe_HP) | | | | `0x1e0000`, `0x1e4000`, `0x1f0000`, `0x1f4000` |
| Blitter / copy (BCS0) | - | - | `0x22000` | `0x22000` |
| BCS1 to BCS8 (Xe_HPC) | | | | `0x3e0000` + `0x2000` x (n - 1) |
| Video enhance (VECS0) | - | - | `0x1a000` (Haswell and later) | `0x1c8000` |
| VECS1 | | | | `0x1d8000` |
| VECS2, VECS3 (Xe_HP) | | | | `0x1e8000`, `0x1f8000` |
| Compute (CCS0 to CCS3, 12.55 and later) | | | | `0x1a000`, `0x1c000`, `0x1e000`, `0x26000` |
| GSC (media GT, Meteor Lake and later) | | | | `0x11a000` |

On Meteor Lake and later the media engines belong to a second "GT" whose whole register block is offset by `0x380000`: a media engine
register at `base + offset` is reached at `0x380000 + base + offset`, and so are that GT's forcewake, RC6 and reset registers.

Which engines exist is fused: gen 11 and later report it in `GEN11_GT_VEBOX_VDBOX_DISABLE` (`0x9140`), bits 7:0 for VCS0 to VCS7 and bits
19:16 for VECS0 to VECS3. Before 12.55 a set bit means the engine is disabled; from 12.55 on a set
bit means it is present. Compute engines follow the compute slice mask.
The per-generation documents hold the details.

## 5. Register reference

The complete register lists are in [MemoryAndSubmission.Registers.md](MemoryAndSubmission.Registers.md). The registers a driver cannot
do without are described here; all are 32 bits wide and read/write unless noted. "Masked" means bits 31:16 are a write-enable mask
for bits 15:0: to set bit n write `(1 << n) | (1 << (n + 16))`, to clear it write `1 << (n + 16)`. A masked register never needs a
read-modify-write.

### 5.1 Engine registers (offsets from the engine base)

| Offset | Name | Fields |
|---|---|---|
| `0x30` | `RING_TAIL` | Bits 20:3: offset of the first unwritten byte. Writing it starts execution (ring-buffer mode) |
| `0x34` | `RING_HEAD` | Bits 20:2: offset the engine has parsed up to; bits 31:21: wrap count. Read-only while running |
| `0x38` | `RING_START` | GGTT address of the ring buffer, page aligned |
| `0x3c` | `RING_CTL` | Bits 20:12: ring size in bytes minus 4096 (so size in pages minus 1); bit 0: valid; bit 11: engine is in `MI_WAIT_FOR_EVENT` (write 1 to kick it out); bit 10: waiting on a semaphore; bits 2:1: automatic head report (0 = off) |
| `0x40`, `0x44`, `0x48` | `RING_SYNC_0..2` | Gen 6, 7 inter-engine semaphore mailboxes (`0x48` is `RING_START` bits 63:32 on Xe2) |
| `0x50` | `RING_PSMI_CTL` | Masked. Bit 0: sleep message disable (idle message disable); bit 12: RC semaphore idle message disable |
| `0x54` | `RING_MAX_IDLE` / `RING_PWRCTX_MAXCNT` | Bits 19:0: idle wait before the engine reports itself idle to RC6 |
| `0x5c`, `0x74` | `RING_ACTHD_UDW`, `RING_ACTHD` | Address of the command being executed (ring or batch), read-only |
| `0x64`, `0x68` | `RING_IPEIR`, `RING_IPEHR` | Error identity; header of the command being parsed |
| `0x6c` | `RING_INSTDONE` | Per-unit idle bits, read-only, for hang diagnosis |
| `0x78` | `RING_DMA_FADD` | Fetch address, read-only |
| `0x80` | `RING_HWS_PGA` | Hardware status page address (gen 7: fixed addresses `0x4080` render, `0x4180` video, `0x4280` blitter, `0x4380` video enhance; gen 6 video and blitter: `base + 0x2080`) |
| `0x94` | `RING_NOPID` | Identifier of the last `MI_NOOP` that carried one |
| `0x98` | `RING_HWSTAM` | Mask of interrupt sources that also write the status page; write `0xffffffff` |
| `0x9c` | `RING_MI_MODE` | Masked. Bit 8: stop ring; bit 9: ring idle (read-only); bit 14: asynchronous flip performance mode disable |
| `0xa8` | `RING_IMR` | Engine interrupt mask (1 = masked) |
| `0xb0`, `0xb4`, `0xb8` | `RING_EIR`, `RING_EMR`, `RING_ESR` | Error identity (write 1 to clear), error mask, error status. Bit 0: instruction error |
| `0xc0` | `RING_INSTPM` | Masked. Bit 9: TLB invalidate; bit 5: sync flush (self-clearing) |
| `0xd0` | `RING_RESET_CTL` | Masked. Bit 0: request reset; bit 1: ready for reset (read-only); bit 2: catastrophic error |
| `0x110`, `0x140`, `0x168` | `RING_BBSTATE`, `RING_BBADDR`, `RING_BBADDR_UDW` | Batch buffer state and current batch address. `BBSTATE` bit 5 = batch runs in PPGTT |
| `0x180` | `RING_CCID` | Current context ID (legacy: GGTT address of the context image with flag bits) |
| `0x1c0` | `RING_BB_PER_CTX_PTR` | Per-context workaround batch: GGTT address, bit 0 valid, bit 2 force (the i915 driver sets both) |
| `0x1c4`, `0x1c8` | `RING_INDIRECT_CTX`, `RING_INDIRECT_CTX_OFFSET` | Indirect context batch: address with size in cache lines in bits 5:0; offset into the restore, bits 15:6 |
| `0x220`, `0x228` | `RING_PP_DIR_DCLV`, `RING_PP_DIR_BASE` | Gen 6, 7 page directory: valid mask and base |
| `0x230` | `RING_ELSP` | Execlist submit port (gen 8 to 10), write-only; four writes make one submission |
| `0x234`, `0x238` | `RING_EXECLIST_STATUS` low, high | Low: bit 2 queue full, bit 3 / 4 element 1 / 0 valid, bits 15:14 active status, bit 17 / 18 element 1 / 0 active. High: current context ID |
| `0x244` | `RING_CONTEXT_CONTROL` | Masked. Bit 0: engine context restore inhibit; bit 1: resource streamer (gen 8 to 10); bit 2: save inhibit; bit 3: inhibit synchronous context switch; bit 4: indirect ring state (Xe2); bit 7: run alone; bit 8: OA; bit 10: PXP |
| `0x270` + 8n, `0x274` + 8n | `RING_PDP n` low, high | Page directory pointers 0 to 3 (PDP0 holds the PML4 or PML5 address in 4- and 5-level mode) |
| `0x29c` | `RING_MODE` (`GFX_MODE`) | Masked. Bit 15: execlist enable (gen 8 to 10); bit 13: explicit TLB invalidation; bit 9: PPGTT enable (gen 6, 7); bit 7: 48-bit addressing; bit 3: disable legacy mode (gen 11 and later, replaces bit 15); bit 10: batch prefetch disable (gen 12); bit 13 on Xe: MSI-X interrupt enable |
| `0x358`, `0x3a8` | `RING_TIMESTAMP`, `RING_CTX_TIMESTAMP` | Free-running and per-context run time counters in command-streamer clock ticks (15.5) |
| `0x370` + 8i, `0x374` + 8i | `RING_CONTEXT_STATUS_BUF` | Context status buffer, 6 entries (gen 8 to 10) |
| `0x3c0` + 8i, `0x3c4` + 8i | same, gen 11 and later | 12 entries |
| `0x3a0` | `RING_CONTEXT_STATUS_PTR` | Masked with an 8-bit style mask in bits 31:16. Bits 3:0 (2:0 before gen 11): write pointer; bits 11:8 (10:8): read pointer |
| `0x3b8` | `RING_PREDICATE_RESULT` | Bit 0: predicate result used by `MI_SET_PREDICATE` and predicated commands |
| `0x4d0` + 4i | `RING_FORCE_TO_NONPRIV` | 12 slots; a register named here becomes accessible from unprivileged batches. Bits 25:2: register offset; bit 30: deny; bits 29:28 (Coffee Lake, gen 11 and later): access 0 = read/write, 1 = read, 2 = write; bits 1:0: range of 1, 4, 16 or 64 registers |
| `0x510`, `0x514` | `RING_EXECLIST_SQ_CONTENTS` port 0 low, high | Execlist submit queue (gen 11 and later); port n at + 8n |
| `0x550` | `RING_EXECLIST_CONTROL` | Bit 0: load the submit queue |
| `0x600` + 8n | `RING_CS_GPR n` | 16 general-purpose 64-bit registers for `MI_MATH` |

### 5.2 Device registers used by this document

| Offset | Name | Use |
|---|---|---|
| `0x2020` | `PGTBL_CTL` (gen 2 to 5) | Bit 0: GTT enable; bits 31:12: GTT base (bits 7:4 = address bits 35:32 on gen 4); bits 3:1: size on 965 (0 = 512 KiB, 1 = 256 KiB, 2 = 128 KiB, 3 = 1 MiB, 4 = 2 MiB, 5 = 1.5 MiB) |
| `0x2024` | `PGTBL_ER` | GTT error status, for diagnosis |
| `0x20c4` | `PGTBL_CTL2` (965) | Bit 0: per-process GTT enable; must be cleared |
| `0x2170` | `GFX_FLSH_CNTL` (gen 3 to 5) | Write 0 to flush the GTT TLBs |
| `0x101008` | `GFX_FLSH_CNTL_GEN6` | Write bit 0 = 1 to flush the GGTT TLBs |
| `0x2000` + 4i, `0x3000` + 4(i-8) | `FENCE_REG` (gen 2, 3) | Fence registers 0 to 7 and 8 to 15 |
| `0x3000` + 8i | `FENCE_REG_965` (gen 4, 5) | 64-bit fence registers |
| `0x100000` + 8i | `FENCE_REG_GEN6` (gen 6 and later) | 64-bit fence registers |
| `0x4090` | `GAM_ECOCHK` | PPGTT cache control (gen 6, 7) |
| `0x14090` | `GAC_ECO_BITS` | PPGTT cache control (gen 6, 7) |
| `0x24000` | `GAB_CTL` | Bit 8: continue after page fault |
| `0x40e0`, `0x40e4` | `GEN8_PRIVATE_PAT` low, high | Eight 8-bit PAT entries (gen 8, 9) |
| `0x40e0` + 4i | `GEN10_PAT_INDEX` | One PAT entry per register (gen 11) |
| `0x4800` + 4i | `GEN12_PAT_INDEX` | PAT entries 0 to 7 (gen 12 and later); entries 8 and up at `0x4848` + 4(i - 8) |
| `0x4260` to `0x4274` | `GEN8_RTCR`, `M1TCR`, `M2TCR`, `BTCR`, `VTCR`, `GTCR` | TLB control: render, video 0, video 1, blitter, video enhance, and GuC (`0x4274`) |
| `0xced8` to `0xcee8`, `0xcf04` | `GEN12_*_TLB_INV_CR` | TLB invalidation: `0xced8` render, `0xcedc` video decode, `0xcee0` video enhance, `0xcee4` blitter, `0xcee8` GuC, `0xcf04` compute (GSC on the media GT) |
| `0x941c` | `GDRST` | Reset domains; see 15.3 |
| `0xa008` to `0xa0c0` | RPS and RC6 registers | See 15.1 and 15.2 |
| `0xa180` | `ECOBUS` | Bit 5: multi-threaded forcewake available (Ivy Bridge probe) |
| `0xa188`, `0xa18c`, `0xa270`, `0xa278`, `0xa540`.., `0xa560`.., `0xa618` | forcewake requests | See 6.2 |
| `0x120000`, `0x120008` | `GTFIFODBG`, `GTFIFOCTL` | GT write FIFO (gen 6, 7); see 6.4 |
| `0x13805c` | `GEN6_GT_THREAD_STATUS` | Bits 2:0: GT thread busy; wait for 0 after forcewake on gen 6 to 8 |
| `0x138124`, `0x138128`, `0x13812c` | `GEN6_PCODE_MAILBOX`, `DATA0`, `DATA1` | Pcode mailbox; see 6.5 |
| `0x1082c0` | `GEN6_STOLEN_RESERVED` | Reserved part of stolen memory; see 9.1 |
| `0x21a0`, `0x21a8` | `CXT_SIZE`, `GEN7_CXT_SIZE` | Legacy context image size; see 10.2 |

## 6. Access patterns

### 6.1 Ordinary registers

Registers are little-endian 32-bit MMIO. 64-bit quantities are two registers, low dword at the lower address; read them high, low,
high and retry if the high half changed. After a write that must take effect before the next step, read the same register back (a
"posting read"); the sequences below say where this is required.

Register ranges outside the tables in [MemoryAndSubmission.Forcewake.md](MemoryAndSubmission.Forcewake.md) (display, the forcewake
registers themselves, the pcode mailbox, the interrupt registers at `0x44000` and `0x190000`) need no forcewake.

### 6.2 Forcewake

Each power well ("domain") has a request register and an acknowledge register. Requests are masked registers; several requesters share
one register by owning one bit each: bit 0 is the kernel's bit, bit 1 was given to user-mode drivers, bit 15 is a fallback bit used
only in the retry procedure. The i915 driver drives every request register, Sandy Bridge's original `FORCEWAKE` (`0xa18c`) included,
with the same masked writes (`0x00010001` to set, `0x00010000` to clear); it only writes a plain 0 to `0xa18c` in the Ivy Bridge
probe below. Older mainline drivers did the opposite: Linux 3.10 (`intel_pm.c`, `__gen6_gt_force_wake_get/put/reset`) wrote a plain 1
to `0xa18c` to request, a plain 0 to release and to reset, and used masked writes only for `FORCEWAKE_MT`; before requesting it waited
for bit 0 of `0x130090` to clear, then for it to set, with a posting read of `ECOBUS` (`0xa180`) after each write. Both forms set and
clear bit 0 whatever the register does with bits 31:16, so either sequence works; current mainline is the masked form. No source says
whether the Sandy Bridge register decodes the mask half (the Sandy Bridge PRM volumes on x.org do not describe `0xa18c` at all); a
driver does not need to know, since both sequences above set and clear bit 0 either way (section 19).

| Platform | Domain | Request | Acknowledge |
|---|---|---|---|
| Sandy Bridge | render (covers everything) | `0xa18c` (bit 0, not masked) | `0x130090` |
| Ivy Bridge | render | `0xa188` (`FORCEWAKE_MT`) | `0x130040` |
| Haswell, Broadwell | render | `0xa188` | `0x130044` |
| Valleyview, Cherryview | render | `0x1300b0` | `0x1300b4` |
| | media | `0x1300b8` | `0x1300bc` |
| Gen 9 | GT (formerly blitter) | `0xa188` | `0x130044` |
| | render | `0xa278` | `0xd84` |
| | media | `0xa270` | `0xd88` |
| Gen 11 and later | GT | `0xa188` | `0x130044` (Meteor Lake and later: `0xdfc`) |
| | render | `0xa278` | `0xd84` |
| | video decode n (0 to 7) | `0xa540` + 4n | `0xd50` + 4n |
| | video enhance n (0 to 3) | `0xa560` + 4n | `0xd70` + 4n |
| | GSC (media GT) | `0xa618` | `0xdf8` |

On Meteor Lake and later every one of these exists once per GT; the media GT's copies are at the same offsets plus `0x380000`, and the
media GT has no render domain.

Ivy Bridge probe: write 0 to `0xa18c`, read `ECOBUS` (`0xa180`) as a posting read, then wake through `0xa188`/`0x130040` and read
`ECOBUS`. If bit 5 (`FORCEWAKE_MT_ENABLE`) is clear, the firmware did not enable the multi-threaded scheme: fall back to the Sandy
Bridge pair `0xa18c`/`0x130090`.

To wake a domain:

1. Wait until the acknowledge register's kernel bit (bit 0) reads 0, up to 50 ms. (A previous release may still be in flight.)
2. Write the request register with `0x00010001` (set bit 0).
3. Wait until the acknowledge bit reads 1, up to 50 ms.
4. Gen 9 and later, if step 3 (or step 1) timed out: run the fallback. Repeat up to 10 times, with pass = 1, 2, ...: wait for the
   fallback acknowledge bit (bit 15) to clear (50 ms); write `0x80008000`; wait 10 us x pass; wait for acknowledge bit 15 to set
   (50 ms); note whether the kernel acknowledge bit has reached the wanted value (set for step 3, clear for step 1); write
   `0x80000000` to clear the fallback bit; stop when it has. Then wait once more, 50 ms, for the kernel acknowledge bit.
5. Sandy Bridge, Ivy Bridge, Haswell, Broadwell only: wait until `GEN6_GT_THREAD_STATUS` (`0x13805c`) bits 2:0 read 0, up to 5 ms.

To release: write `0x00010000` (clear bit 0). The xe driver then waits for the acknowledge bit to clear (50 ms); the i915 driver does
not wait on release but waits in step 1 of the next wake. An acknowledge register that reads `0xffffffff` means MMIO itself is not
working (device removed or in reset).

Reference-count the domains and keep a domain awake for about 1 ms after the last user, since waking is slow. At driver start and
before suspend, clear every request register with a masked write of all the bits the driver may own: `0xffff0000` (gen 6 to 11),
`0xefff0000` on gen 12 and later (bit 12 of the request registers is not a forcewake bit there). Sandy Bridge's `0xa18c` is cleared by
writing 0.

Which domain a register needs is a property of its offset; the full tables per platform are in the Forcewake companion. In short:
gen 6 to 8, everything below `0x40000` needs the render domain; from gen 9 the render engine and its 3D pipeline registers need render,
each media engine's block needs its own domain, and the blitter, GTT control, RPS/RC6 and GuC registers need the GT domain.

Writes to the "shadowed" registers listed at the end of the Forcewake companion (ring tails, the frequency request, the ELSP and
execlist-control registers, the GuC doorbell-style registers) are latched by always-on logic, so a tail write on the submission fast
path needs no forcewake from gen 8 on. Reads always need it.

### 6.3 Ironlake dummy write

Ironlake has RC6 but no forcewake. Before every register access, write 0 to `RING_MI_MODE` of the render engine (`0x209c`); it is a
masked register, so the write changes nothing but wakes the chip.

### 6.4 GT write FIFO (gen 6, 7 and Valleyview)

Register writes on gen 6 and 7 go through a FIFO between the always-on domain and the GT. Before a write to any register that needs
forcewake, read `GTFIFOCTL` (`0x120008`) bits 6:0 (free entries) and, if it is at or below 20 (the reserved headroom), poll until it
rises above 20, for up to 10 ms. Errors are latched in `GTFIFODBG` (`0x120000`), which is write-1-to-clear; clear it at start. On
Cherryview, set bit 12 (stall instead of dropping when the FIFO policy blocks) and bit 11 (stall during RC6) of `GTFIFOCTL` at start.

### 6.5 Pcode mailbox

The power-management firmware ("pcode") takes commands through three registers, available from gen 6:

1. Check that `GEN6_PCODE_MAILBOX` (`0x138124`) bit 31 (busy) is clear; if set, the mailbox is in use.
2. Write the 32-bit argument to `GEN6_PCODE_DATA0` (`0x138128`) and the second argument (or 0) to `GEN6_PCODE_DATA1` (`0x13812c`).
3. Write `0x80000000 | command` to the mailbox.
4. Poll until bit 31 clears: for a read, busy-poll for up to 500 us and then sleep-poll for up to 20 ms; for a write, busy-poll for up
   to 250 us and then for the time the command is allowed (1 ms unless the command's user says otherwise).
   The command word is bits 7:0 of the mailbox; some commands take sub-parameters in bits 15:8 (parameter 1) and 23:16
   (parameter 2).
5. For a read, the result is in `DATA0` (and `DATA1`). Bits 7:0 of the mailbox hold an error code: 0 = success; gen 6 only: `0xff`
   unimplemented command; gen 7 and later:
   `0x1` illegal command, `0x2` timed out, `0x3` illegal data, `0x4` illegal subcommand, `0x6` locked, `0x10` minimum frequency table
   GT ratio out of range, `0x11` rejected; gen 6: `0x1` illegal command, `0x2` minimum frequency table GT ratio out of range, `0x3`
   timed out.

Commands used here: `0x4`/`0x5` write/read RC6 voltage IDs, `0x8`/`0x9` write/read the minimum-frequency table, `0xc` read overclock
parameters, `0x1a` (Haswell and later) dynamic duty cycle control. The full list is in the Registers companion.

### 6.6 Chipset flush (gen 2 to 5)

Before the GPU reads memory the CPU has just written through a write-combining or cached mapping, the chipset's write buffers must be
flushed:

- Gen 2: flush the CPU caches, then set bit 31 of `I830_HIC` (MMIO `0x70`) and poll until it clears (1 s limit, 50 us steps).
- Gen 3 to 5: the bridge register `IFPADDR` names a "flush page". If bit 0 is clear, allocate one page of unused bus address space and
  write its address with bit 0 set (915/945: 32-bit register at `0x60`; G33 and gen 4/5: 64-bit at `0x70`, high half at `0x74`). To
  flush, write any value (1) to the first dword of that page through an uncached mapping.
- Gen 6 and later need no chipset flush.

### 6.7 Multicast (steered) registers

From gen 8 on, some GT registers exist once per hardware unit (slice, subslice/DSS, L3 bank, memory slice, node, media slice). All
instances share one MMIO offset; a selector register decides which instance an access reaches. The Registers companion marks such
registers "(MCR)", and [MemoryAndSubmission.Steering.md](MemoryAndSubmission.Steering.md) lists, per platform, which offset ranges are
replicated per which unit and how to choose an instance that exists. An instance that is fused off or powered down ("terminated")
reads as 0 and ignores writes, so reads must be steered to a live instance; writes normally go to all instances.

Selector registers (all in the always-on part of the GT, at `GT base + offset`):

| Offset | Name | Used on | Fields |
|---|---|---|---|
| `0xfdc` | `GEN8_MCR_SELECTOR` | gen 8 to DG2 | Gen 8 to 10: bits 27:26 slice, bits 25:24 subslice. Gen 11 to 12.55: bit 31 multicast, bits 30:27 group (slice), bits 26:24 instance (subslice) |
| `0xfd0` | `MCFG_MCR_SELECTOR` | DG2 | same layout as `0xfdc`; steers the MCFG/SQIDI ranges (`0x8700` to `0x87ff`) |
| `0xfd8` | `SF_MCR_SELECTOR` | DG2 | same layout; steers the SF/SQIDI ranges (`0xb00` to `0xbff`, `0x1000` to `0x1fff`) |
| `0xfe0` | `GAM_MCR_SELECTOR` | DG2 | same layout; steers the GAM ranges (`0x4000` to `0x4aff`, `0xc800` to `0xcfff`, `0xf000` to `0xffff`) |
| `0xfd4` | `MTL_MCR_SELECTOR` | 12.70 and later | bit 31 multicast, bits 11:8 group (bits 12:8 in the xe definition), bits 3:0 instance |
| `0xfd0` | `MTL_STEER_SEMAPHORE` | 12.70 and later | bit 0: hardware lock shared with firmware. A read that returns 1 has acquired the lock (stated in the comment of the xe driver's `mcr_lock`); a read returning 0 means another agent holds it. Write 1 to release. On DG2 the same offset is `MCFG_MCR_SELECTOR` (the xe driver names it `STEER_SEMAPHORE` there too and writes the steering value to it) |

Default steering, programmed once at start and again after every reset (the i915 driver keeps it in its GT workaround list so that it
is re-applied automatically):

- Gen 11 to 12.10: `GEN8_MCR_SELECTOR` group 0, instance = the lowest subslice that is not fused off (after forcewake only the minimum
  configuration is powered, so a higher subslice may read as garbage). If that instance number is also an enabled L3 bank, L3 bank
  reads need no explicit steering.
- DG2: `GEN8_MCR_SELECTOR` group = a geometry slice that has a DSS (choose one that also names a present memory slice and LNCF where
  possible; then those ranges need no explicit steering either), instance = first DSS in that slice modulo 4. `MCFG_MCR_SELECTOR` and
  `SF_MCR_SELECTOR`: group 0, instance 2 (DG2-G11 has SQIDI instances only at 2 and 3; 2 works on every variant).
  `GAM_MCR_SELECTOR`: group 1, instance 0.
- 12.70 and later: there is no default; `MTL_MCR_SELECTOR` is left with only the multicast bit set, and every read of a replicated
  register is steered explicitly.

Number of DSS per steering group (N in the companion): Ponte Vecchio 8, other 12.50 and later 4, earlier 6. The xe driver prefers the
value from the GuC hardware-configuration table when the firmware provides it: maximum subslices (attribute 70) divided by maximum
slices (attribute 1), rounded up. The i915 driver divides by 4 from 12.55 on and by 8 (`GEN_MAX_SS_PER_HSW_SLICE`) before. For Xe_LP
the two drivers' values (6 and 8) give the same result: every Xe_LP part has one slice with at most 6 DSS (Tiger Lake GT2, Alder Lake
GT2, Raptor Lake-P and DG1 have 6; Rocket Lake, Alder Lake GT1 and Tiger Lake GT1 have 2; the GT0.5 parts 1, per Mesa
`intel_device_info.c`), so every DSS number is below 6 and steers to group 0, instance = DSS number, either way.

Access procedure:

1. Take the software lock. On 12.70 and later also take the hardware lock: poll `MTL_STEER_SEMAPHORE` until it reads 1 (the xe driver
   waits up to 10 us, the i915 driver up to 100 ms and holds the GT forcewake domain across the whole sequence, Wa_22018931422). If the
   poll times out, some firmware agent failed to release it; carry on, there is no recovery.
2. Steered read: before 12.70, read the selector, replace its group and instance fields with the target (leave the multicast bit as it
   is, so reads stay in multicast mode; Wa_22013088509 requires that on some parts), write it, read the register, write the old
   selector value back. On 12.70 and later write `MTL_MCR_SELECTOR` = bit 31 | group << 8 | instance, then read the register.
3. Write to one instance (unicast): before 12.70, as step 2 but also clear the multicast bit while the write is done, then restore the
   old selector (the xe driver does not read the selector back: it writes group and instance, with bit 31 for a read, and after a
   write leaves the selector at bit 31 alone). On 12.70 and later write the selector without bit 31, write the register, then write the
   selector back to bit 31
   alone.
4. Write to all instances (multicast): before 12.70 the default selector state already is multicast; just write the register. On
   12.70 and later first write `MTL_MCR_SELECTOR` = bit 31.
5. Release: 12.70 and later write 1 to `MTL_STEER_SEMAPHORE`; drop the software lock.

At start and on resume write 1 to `MTL_STEER_SEMAPHORE` once, in case firmware left it held. Forcewake for a steered access is the
union of what the target register and the selector need. For this document's purposes: the PAT registers (9.5), the TLB invalidation
registers on 12.55 and later (9.6) and `XEHP_TILE0_ADDR_RANGE` are multicast registers and are written in multicast mode.

## 7. Initialization

The order below brings the memory and submission side of the device from reset to "a batch can run". Display, GuC/HuC loading, and
the per-generation workaround lists slot in where noted and are described in their own documents.

1. Enable PCI memory decoding and bus mastering. Map BAR 0 (registers uncached; the GTT half as section 4.1 says).
2. Identify the generation (PCI ID; `GMD_ID` on Meteor Lake and later).
3. Gen 6 and later: reset the forcewake state (6.2), clear `GTFIFODBG`, run the Ivy Bridge `ECOBUS` probe, and take all forcewake
   domains for the rest of initialization.
4. Read the memory configuration (9.1): stolen base and size, GTT size, aperture size, reserved stolen area.
5. Set up the GGTT (9.2): on gen 2 to 5 run the enable sequence; on every generation fill all entries with the scratch page (or with
   zero where 9.2 says scratch is not used), preserving the entries the firmware framebuffer occupies if the firmware image is to stay
   visible. Flush (9.6).
6. Gen 8 and later: program the private PAT (9.5) and the GTT workarounds (16).
7. Gen 6 and 7: enable the aliasing PPGTT (9.3.1).
8. Reset the GPU (15.3) so that every engine starts from a known state, unless the firmware framebuffer must survive on a platform
   where reset disturbs display (gen 2 to 4; skip the reset there).
9. Load GuC and HuC firmware where used ([GuCHuC.md](GuCHuC.md)). The GGTT below the GuC WOPCM size and above `0xfee00000` must not
   hold objects the GuC touches (9.2).
10. For each engine: allocate and map the hardware status page, and program the engine for ring-buffer mode (10.1) or execlist mode
    (10.3).
11. Apply the per-generation GT, engine and context workarounds (per-generation documents).
12. Create the default ("golden") context image for each engine class (10.4.4).
13. Enable interrupts (14), then RC6 (15.1) and RPS (15.2). Release forcewake.

On resume from suspend, steps 3, 5 (rewrite every GGTT entry from the driver's shadow copy: the GTT contents are lost), 6 to 11 and 13
are repeated; context images stay valid in memory.

## 8. Firmware

Nothing in this document needs firmware when the engines are driven directly through ring buffers or execlists. The GuC (scheduling
on gen 9 and later, mandatory from DG2 on in practice), HuC and GSC firmware are covered in [GuCHuC.md](GuCHuC.md). Two things here
depend on the GuC being present:

- The GGTT range below the GuC's WOPCM (write-once protected content memory) size is not addressable by the GuC, and
  `0xfee00000` to `0xffffffff` is reserved for it. The WOPCM size is in `STOLEN_RESERVED` bits 9:7 on the xe-era parts (values 0 to 3:
  1, 2, 4, 8 MiB; values 5 and 6: 16 and 32 MiB); the i915 driver computes it from the firmware sizes instead.
- When the GuC owns scheduling it also owns RPS (SLPC) and RC6 control, and TLB invalidation is requested through it.

## 9. Memory management

### 9.1 Stolen memory and GTT size

#### Sizes from the GMCH control word

| Generation | Stolen size field (`GMS`) | GTT size field (`GGMS`) |
|---|---|---|
| i830, i845G | bits 6:4: 1 = none (local memory), 2 = 512 KiB, 3 = 1 MiB, 4 = 8 MiB | GTT entries = aperture size / 4 KiB; aperture 64 MiB if bit 0 is set, else 128 MiB |
| i85x, i865, 915, 945 | bits 7:4: 1 = 1 MiB, 2 = 4, 3 = 8, 4 = 16, 5 = 32, 6 = 48, 7 = 64 MiB | entries = aperture size / 4 KiB (aperture = BAR 2 length on gen 3) |
| G33, Pineview, 965, G4x, Ironlake | as above plus 8 = 128, 9 = 256, 0xa = 96, 0xb = 160, 0xc = 224, 0xd = 352 MiB | G33/Pineview bits 9:8: 1 = 1 MiB, 2 = 2 MiB of GTT. 965: `PGTBL_CTL` bits 3:1. G4x/Ironlake bits 11:8: 1 = 1 MiB, 3 = 2 MiB, 9 = 1 MiB (VT-d), 0xa = 1.5 MiB (VT-d), 0xb = 2 MiB (VT-d) |
| Gen 6, 7 (config `0x50`) | bits 7:3, x 32 MiB | bits 9:8: GTT size in MiB (1 or 2) |
| Gen 8 (Broadwell) | bits 15:8, x 32 MiB | bits 7:6: 0 = none, else 1 MiB << value (2, 4, 8 MiB) |
| Cherryview | bits 7:3: below 0x11: x 32 MiB; 0x11 to 0x16: (value - 0x11) x 4 MiB + 8 MiB; 0x17 and up: (value - 0x17) x 4 MiB + 36 MiB | bits 9:8: 1 MiB << value |
| Gen 9 and later | bits 15:8: below 0xf0: x 32 MiB; 0xf0 and up: (value - 0xf0) x 4 MiB + 4 MiB | bits 7:6 as gen 8 |
| Meteor Lake and later (`GGC` MMIO `0x108040`) | bits 15:8: 0 to 4: x 32 MiB; 0xf0 to 0xfe: (value - 0xf0 + 1) x 4 MiB | bits 7:6 must read 3 (8 MiB) |
| 12.50 and later, xe | | fixed 8 MiB (4 GiB GGTT) |

The number of GGTT entries is GTT size / 4 on gen 2 to 7 (32-bit entries) and GTT size / 8 on gen 8 and later; the GGTT address space
is entries x 4 KiB, capped at 4 GiB. Typical: 2 MiB of 32-bit entries = 2 GiB (gen 6, 7); 8 MiB of 64-bit entries = 4 GiB.

On 965 the firmware value of `PGTBL_CTL` bits 3:1 gives the size. On G4x and Ironlake the driver rewrites `PGTBL_CTL` bits 3:1 to
match the GMCH field (after clearing bit 0 of `PGTBL_CTL2`): 1 MiB for values 1 and 9, 1.5 MiB for 0xa, 2 MiB for 3 and 0xb.

#### Stolen base

| Platform | Base of stolen memory |
|---|---|
| i830 | top of low memory - TSEG - stolen size. Top = `DRB3` (bridge config `0x63`, 8 bits) x 32 MiB; TSEG from `ESMRAMC` (config `0x91`): bit 1 set = 1 MiB, else 512 KiB (when TSEG is enabled, bit 0) |
| i845G | as i830 with `ESMRAMC` at `0x9e`: bit 0 = TSEG enable, bits 2:1: 2 = 512 KiB, 3 = 1 MiB |
| i85x | `DRB3` is at `00:00.1` config `0x43`; TSEG is 1 MiB when `ESMRAMC` (config `0x61`) bit 0 is set |
| i865 | `TOUD` (bridge config `0xc4`, 16 bits) x 64 KiB + TSEG size |
| Gen 3 to 10 | graphics device config `0x5c` (`BSM`), bits 31:20 |
| Gen 11 and later integrated | graphics device config `0xc0` (low, bits 31:20) and `0xc4` (high) |
| DG1, DG2 | `DSMBASE` (`0x1080c0`) bits 63:20, an offset into local memory; stolen runs from there to the end of local memory |
| Meteor Lake and later | stolen starts 8 MiB into BAR 2, right after the GSM; it is accessed through BAR 2 only |

Stolen memory is not usable when the device is assigned to a virtual machine, or with VT-d active before gen 8. On gen 2 to 4 (except
G33, Pineview and G4x) the GTT itself may lie inside stolen memory: read its address from `PGTBL_CTL` and exclude that range.

Local memory size on DG2 comes from `XEHP_TILE0_ADDR_RANGE` (multicast register `0x4900`): bits 15:8 = size in GiB; on DG1 it is the
length of BAR 2.

#### Reserved area at the top of stolen memory

The top of stolen memory holds firmware data (the RC6 context, GuC WOPCM) and must not be allocated.

| Platform | Register | Decoding |
|---|---|---|
| GM45 / G4x | `CTG_STOLEN_RESERVED` (MMIO `0x10034`), `ELK_STOLEN_RESERVED` (`0x10048`) | bit 0 enable; base = (value & `0xfff0`) << 16; reserved to the top of stolen |
| Gen 6 | `GEN6_STOLEN_RESERVED` (`0x1082c0`) | bit 0 enable; base bits 31:20; size bits 5:4: 0 = 1 MiB, 1 = 512 KiB, 2 = 256 KiB, 3 = 128 KiB |
| Gen 7 | same | base bits 31:18; size bit 5: 0 = 1 MiB, 1 = 256 KiB. Valleyview: size 1 MiB, base = top - size |
| Broadwell, Skylake-class | same | base bits 31:20; size = top of stolen - base |
| Cherryview, Broxton, Geminilake | same | size bits 8:7: 1, 2, 4, 8 MiB; base bits 31:20 |
| Gen 11 and later | same, 64 bits | size bits 8:7: 1, 2, 4, 8 MiB; base bits 63:20 (Meteor Lake: base = top - size) |

If the enable bit is clear, or the base is zero, nothing is reserved. On the Meteor Lake media GT, if the GSC's PSMI buffer address
(`MTL_GSCPSMI_BASEADDR`, media GT `0x880c`/`0x8810`, low 6 bits masked off) lies inside stolen memory, everything from that address up
is reserved as well.

Meteor Lake erratum (Wa_22018444074): when `MTL_PCODE_STOLEN_ACCESS` (`0x138914`) reads 1, the GSM and stolen memory are reached
directly at the physical address in `GSMBASE` (`0x108100`, bits 63:20; stolen follows 8 MiB later) instead of through BAR 2.

### 9.2 Global GTT

#### Entry formats

| Generation | Width | Format |
|---|---|---|
| i810/i815 | 32 | bit 0 valid; bit 1 = page is in dedicated local memory; bits 31:12 address |
| i830 to 945 | 32 | bit 0 valid; bits 2:1 = 3 for system memory with cached access (so OR `0x7` for a normal cached page, `0x1` for uncached); bits 31:12 address |
| G33, Pineview, 965, G4x, Ironlake | 32 | as above; bits 7:4 = physical address bits 35:32 |
| Sandy Bridge | 32 | bit 0 valid; bits 2:1 cache: 1 = uncached, 2 = LLC; bits 11:4 = address bits 39:32; bits 31:12 = address bits 31:12 |
| Ivy Bridge | 32 | as Sandy Bridge; cache value 3 = LLC + L3 (use for all cached pages) |
| Valleyview | 32 | bit 0 valid; bit 1 writable; bit 2 snooped (set for every cached page); address as Sandy Bridge |
| Haswell | 32 | bit 0 valid; bits 10:4 = address bits 38:32; cache control is a 4-bit value with its low three bits in bits 3:1 and its top bit in bit 11: 0 = uncached, `0x2` = write-back in LLC (age 3), `0x3` = LLC age 0, `0x8` = write-back in eLLC + LLC (age 3), `0xb` = same age 0, `0x7` = write-through eLLC + LLC age 3, `0x6` = same age 0 |
| Gen 8 to 12 | 64 | bit 0 present; bits 45:12 address (as many as the platform decodes). No cache bits: caching is per PAT default |
| DG1, DG2 | 64 | bit 0 present; bit 1 = page is in device local memory; address is then an offset into local memory |
| Meteor Lake and later | 64 | bit 0 present; bit 1 local memory (discrete); bits 11:2 = virtual function number under SR-IOV; bit 52 = PAT index bit 0, bit 53 = PAT index bit 1; bits 51:12 address |

Haswell use: `0x2` for ordinary cached pages on parts without eDRAM; with eDRAM (Iris Pro) `0x8` for cached pages and `0x7` for
display (write-through) pages. To read an address back from a gen 6/7 entry: `((entry & 0xff0) << 28) | (entry & 0xfffff000)`.

Entries are written through the GTT half of BAR 0 (gen 6 and later: entry i at `GTT base + i x entry size`), 64-bit entries as a
single 64-bit write.

#### Gen 2 to 5 enable sequence

1. Gen 2: set bit 2 (`GMCH enable`) in bridge config `0x52` and read it back; if it does not stick the device is unusable.
2. Gen 3 and later: write 0 to `GFX_FLSH_CNTL` (`0x2170`).
3. Read `PGTBL_CTL` (`0x2020`). On i8xx, 915/945 and 965 set bit 0 (enable) and write it back, then read back and verify bit 0. On
   G33, Pineview, G4x and Ironlake the firmware owns the enable bit: leave the value alone.
4. Gen 3 and later: write 0 to `GFX_FLSH_CNTL` again.
5. Fill every entry with the scratch page.

The GTT address in `PGTBL_CTL` bits 31:12 (plus bits 7:4 for address bits 35:32 on gen 4) is firmware-assigned; on gen 2 the GTT lives
at MMIO BAR + `0x10000`, on gen 3 in BAR 3, on 965 at BAR 0 + 512 KiB, on G4x/Ironlake at BAR 0 + 2 MiB.

#### Layout rules

- Keep one scratch page and point every unused entry at it, so that stray accesses (prefetch past the end of a buffer) hit valid
  memory. The i915 driver fills the whole GGTT with scratch once at initialisation; when an object is unbound it rewrites its entries
  to scratch only on gen 6/7 without full PPGTT, and on gen 8 and later leaves the old entries in place (the range is no longer
  handed out to the GPU). Under the xe driver unused GGTT entries may be left 0 (not present) unless a scratch page was requested.
- The last entry stays on scratch as a guard (the display engine prefetches past the end of a framebuffer).
- Where the GGTT has cache-colour bits per entry and the hardware prefetches across pages (Sandy Bridge without full PPGTT), leave one
  guard page between neighbouring objects of different cache level.
- Reserve two pages (preferably at address 0) for error capture and for the CPU to read objects one page at a time.
- With a GuC: nothing the GuC must read may sit below the WOPCM size or at/above `0xfee00000`.
- The aperture can only reach the first "aperture size" bytes of the GGTT: objects the CPU maps through BAR 2, and every fenced
  object, must be placed below that limit ("mappable").

#### Updating

After changing entries, invalidate the TLBs (9.6). On Broxton with VT-d and on Cherryview, GTT writes must not overlap in time with
CPU access through the aperture: serialise them (stop other CPUs or take a global lock) and do a posting read of `0x101008` after each
batch of writes.

A blitter engine can also update the GGTT from the command stream with `MI_UPDATE_GTT` (opcode `0x23`): header with length = 2 x n,
then a dword with the entry index << 12, then n 64-bit entries. At most 511 entries per command (512 hangs the engine). The i915
driver does this (Wa_13010847436, Wa_14019519902) when the media IP is version 13.0 (Meteor Lake) and stolen memory is not accessed
directly, once its bind context is ready; before that, and when the GPU is hung, it writes from the CPU. The xe driver handles a
different erratum (Wa_22019338487) on the parts that have it: after every 1100 CPU writes to the GGTT, write 0 to `GMD_ID` (`0xd8c`)
of the primary GT (discrete parts), or after every 63 writes to `GMD_ID` of the media GT (integrated parts); the dummy write makes
the bus unit wait for the earlier GTT writes.

Under SR-IOV (xe, `xe_gt_sriov_vf.c`, `xe_memirq.c`) a virtual function owns only a slice of the GGTT. It asks the GuC for its
configuration with `VF2GUC_QUERY_SINGLE_KLV`: GGTT start (key `0x0001`) and size (`0x0002`), local-memory size (`0x0003`, discrete),
number of contexts (`0x0004`) and doorbells (`0x0006`); a size or count of 0 means "not provisioned" and is fatal. Every GGTT object
of the VF (rings, context images, status pages, the GuC CT buffers) must be placed inside `[start, start + size)`, and the VF leaves
GT-wide setup to the physical function (the xe driver, for instance, skips the default steering programming of 6.7 on a VF). Engines of a VF report interrupts through
memory instead of registers: one 4 KiB page, uncached, shared by all engines (with MSI-X, where every engine reports as instance 0,
the layout is repeated in one page per engine instance number, page n serving instance n of every class, and only page 0 holds the
enable mask), with the status-report area at offset `0` (16 bytes per
unit, one byte per bit of the unit's 16-bit interrupt vector, set to `0xff` when that interrupt fires; one unit slot per bit of the
`GT_INTR_DWx` registers, 1 KiB in all), the source-report area at `0x400` (one byte per bit of the
`GT_INTR_DWx` registers) and the enable mask at `0x440`, which the context image loads into `RING_IMR` (10.4.2). The handshake,
provisioning, relay and the rest of the memory-interrupt protocol are in [GuCHuC.SrIov.md](GuCHuC.SrIov.md).

### 9.3 Per-process GTT

#### 9.3.1 Gen 6 and 7: two-level, 32-bit entries

One page directory of 512 entries maps 2 GiB; each entry points to a page table of 1024 32-bit entries, each mapping 4 KiB.

- Page-table entries use exactly the GGTT entry format of the same platform (9.2).
- The page directory entries are not stored in ordinary memory: they are written into 512 consecutive GGTT entries (through the GTT
  mapping), in the format `address bits | ((address >> 28) & 0xff0) | 1`, pointing at the page-table pages. Place those 512 entries
  at a GGTT offset aligned to 64 KiB (16 entries x 4 KiB).
- The value loaded into `RING_PP_DIR_BASE` is the byte offset of the first of those GGTT entries within the GTT, shifted left by 10:
  `(first GGTT entry index x 4) << 10`.

Enable, once:

1. Sandy Bridge: set bits 13 and 9:8 (= 3) in `GAC_ECO_BITS` (`0x14090`); set bit 8 in `GAB_CTL` (`0x24000`); set bit 10 and bits 4:3
   (= 3) in `GAM_ECOCHK` (`0x4090`); masked-set bit 9 (PPGTT enable) in the render engine's `GFX_MODE` (`0x2520`).
2. Gen 7: set bits 9:8 (= 3) in `GAC_ECO_BITS`. Haswell: in `GAM_ECOCHK` set bits 4:3 (= 3). Ivy Bridge and Valleyview: in
   `GAM_ECOCHK` set bit 3 and clear bit 4. Then for every engine masked-set bit 9 in `RING_MODE` (`base + 0x29c`).
3. For every engine: write `0xffffffff` to `RING_PP_DIR_DCLV` (`base + 0x220`), then the directory value to `RING_PP_DIR_BASE`
   (`base + 0x228`).

After changing page directory entries, read the last one back and invalidate the GGTT TLB (9.6). A context switch reloads the
directory from the command stream (10.2).

#### 9.3.2 Gen 8 and later: three, four or five levels, 64-bit entries

Standard x86-style radix tree with 512 entries per 4 KiB table and 9 address bits per level: PT (level 0, 4 KiB per entry), PD (2 MiB),
PDP (1 GiB), PML4 (512 GiB), PML5.

| Mode | Used on | Root |
|---|---|---|
| 3 levels, 32-bit address space | Cherryview; gen 8 and 9 contexts created with a 32-bit space | Four PDP entries loaded into `RING_PDP0..3` from the context image |
| 4 levels, 48-bit | Broadwell to Meteor Lake (36-bit on Elkhart/Jasper Lake, 47-bit on DG1: the usable size is smaller, the tree is the same) | PML4 address in `PDP0`; context descriptor addressing mode 3 |
| 5 levels | Lunar Lake, Battlemage, Panther Lake and later, Ponte Vecchio (48 usable bits on the client parts, 57 on Ponte Vecchio) | PML5 address in `PDP0` |

Entry bits:

| Bit | Leaf entry (PTE, or PDE/PDPE with the page-size bit) | Directory entry |
|---|---|---|
| 0 | present | present |
| 1 | writable (read-only mappings work on gen 8 to 10 only; always set it on gen 11 and 12) | writable (always set) |
| 3 | gen 8 to 11: PWT. Gen 12 and later: PAT index bit 0 | PAT index bit 0 (xe: for the table page itself) |
| 4 | gen 8 to 11: PCD. Gen 12 and later: PAT index bit 1 | PAT index bit 1 |
| 6 | | PDE only, 12.55 and later: this page table is a compact 64 KiB table (32 entries) |
| 7 | level 0: PAT index bit 2 (gen 8 to 11: the x86 PAT bit). Level 1: 2 MiB page. Level 2: 1 GiB page | |
| 8 | level 0, 12.55 and later: 64 KiB hint (PS64) | |
| 9 | xe "null" page: reads return 0, writes are dropped (sparse binding) | |
| 10 | access-counter enable (USM-capable parts) | |
| 11 | page is in device local memory (discrete) | PDE, gen 8 to 12: this table uses 64 KiB pages (IPS) |
| 12 | level 1 and 2 huge-page entries: PAT index bit 2 | |
| 51:12 | physical address (or local-memory offset) | address of the next table |
| 61 | Xe2 and later: PAT index bit 4 | |
| 62 | Meteor Lake and later: PAT index bit 3 | |

Gen 8 to 11 select the PAT entry with the three x86 bits (PAT bit 7, PCD bit 4, PWT bit 3 forming the index bit 2, 1, 0): uncached =
PWT + PCD (index 3), cached leaf = bit 7 (index 4), display write-through on eLLC parts = PCD (index 2), directory entries = index 0.

Page sizes:

- **2 MiB**: a level-1 entry with bit 7, pointing at 2 MiB of contiguous, 2 MiB-aligned memory. **1 GiB**: level 2 with bit 7 (xe).
- **64 KiB before 12.55**: fill all 512 entries of the page table normally, and set bit 11 (IPS) in the PDE only when every 64 KiB
  block of that 2 MiB range is backed by contiguous, 64 KiB-aligned memory (or is scratch of a VM whose scratch is 64 KiB). The
  hardware then reads only every 16th entry.
- **64 KiB on 12.55 and later** (local memory on DG2 requires 64 KiB granularity): either set bit 8 (PS64) in all 16 consecutive
  level-0 entries of a 64 KiB-aligned, contiguous block, or use a compact page table: set bit 6 in the PDE and store only 32 entries,
  one per 64 KiB (index = (address >> 16) & 31).

Scratch: each level has a scratch table whose entries point at the scratch table one level down, ending in a scratch page (a null
entry with bit 9 on xe), so that an unmapped lookup is harmless. A VM may instead leave unmapped entries 0 and take faults (xe
fault-mode VMs).

The page tables themselves are ordinary pages (local memory on discrete parts); no register write is needed to change them, only TLB
invalidation when a present entry is removed or changed (9.6).

### 9.4 Fences and tiling

A fence register makes a range of the aperture present a tiled surface to the CPU as if it were linear (and, on gen 2 and 3, is
required for the GPU to render to or blit from a tiled surface). X tiling: tiles 512 bytes wide (128 on gen 2) and 8 rows high. Y
tiling: tiles 128 bytes wide and 32 rows high, except on 915G/915GM, whose Y tiles are 512 bytes wide. The stride of a tiled surface
must be a non-zero multiple of the tile width.

Placement of a fenced object in the GGTT: on gen 2 and 3 the fence region is a power of two of at least 512 KiB (gen 2) or 1 MiB
(gen 3) that covers the object, and the object is aligned to that region size; on gen 4 and later alignment is 4 KiB and the fenced
size is the object size rounded up to stride x tile height (8 rows for X, 32 for Y).

Number of fence registers: 8 on gen 2 and 915; 16 on 945, G33, Pineview, gen 4, 5, 6, Valleyview and Cherryview; 32 on Ivy Bridge,
Haswell and gen 8 and later. Parts without an aperture have none.

Gen 2 and 3 (32-bit register at `0x2000 + 4i` for i < 8, `0x3000 + 4(i - 8)` for i >= 8):

| Bits | Field |
|---|---|
| 27:20 (gen 3), 26:19 (gen 2) | start address in the aperture; must be aligned to the fence size |
| 12 | 1 = Y tiling |
| 11:8 | log2(size / 1 MiB) on gen 3, log2(size / 512 KiB) on gen 2 |
| 6:4 | log2(stride / tile width): tile width 512 for X (and for Y on 915G/GM), 128 for Y elsewhere and for gen 2 |
| 0 | valid |

Constraints: size a power of two, at least 1 MiB (gen 3) or 512 KiB (gen 2); stride a power of two of at most 8192 bytes; maximum
pitch field 4 on 915-class, 6 on gen 2.

Gen 4 and later (64-bit register at `0x3000 + 8i` on gen 4/5, `0x100000 + 8i` on gen 6 and later):

| Bits | Field |
|---|---|
| 63:44 | address of the last page of the fenced range (start + size - 4096), bits 31:12 of the address in bits 63:44 |
| 43:32 | gen 6 and later: stride / 128 - 1 |
| 31:12 | start address |
| 11:2 | gen 4, 5: stride / 128 - 1 |
| 1 | 1 = Y tiling |
| 0 | valid |

The range must be page aligned and cover whole tile rows: size rounded up to a multiple of stride x tile height. Maximum pitch field:
`0x400` on gen 4 to 6, `0x800` on gen 7 and later.

Write order for a 64-bit fence: write 0 to the low dword and do a posting read; write the high dword; write the low dword; posting
read. To clear a fence write 0 to the low dword first. Before changing or removing a fence, make sure the GPU is idle on that surface
(gen 2, 3) and remove every CPU mapping of the old range.

Bit-6 swizzling: on some dual-channel memory configurations the chipset swaps address bit 6 within tiled pages according to other
bits of the page address, so a CPU that writes tiled data through an ordinary (non-fenced) mapping must apply the same swap (exchange
the two 64-byte halves of each 128-byte span when the XOR of the named address bits is 1). "9/10" below means bits 9 and 10 for X
tiling and bit 9 for Y tiling.

| Platform | Rule |
|---|---|
| Gen 8 and later, Valleyview, gen 2 | none |
| Gen 6, 7 | If the firmware's choice is to be kept: 9/10 when `DISP_ARB_CTL` (`0x45000`) bit 13 is set, else none. Otherwise: 9/10 when the DIMM size fields of `MAD_DIMM_C0` (`0x145004`) and `MAD_DIMM_C1` (`0x145008`) are equal (both channels populated alike), else none; the driver then sets bit 13 of `DISP_ARB_CTL` and the per-engine tile swizzle bits to match (per-generation documents) |
| Ironlake | always 9/10 |
| G45, 965G, G33 (desktop) | 9/10 when the 16-bit registers `C0DRB3` (`0x10206`) and `C1DRB3` (`0x10606`) are equal, else unknown |
| Other gen 3 and 4 (mobile, 915, 945) | From `DCC` (`0x10200`) bits 1:0: 0 (single channel) or 1 (dual asymmetric): none. 2 (dual interleaved): if bit 10 (channel XOR disable) is set: 9/10; else if bit 9 is clear: 9/10/11 for X and 9/11 for Y; else 9/10/17 and 9/17. On gen 4, if `DCC2` (`0x10204`) bit 20 is clear the mode is unknown. A `DCC` reading of `0xffffffff` means the MCHBAR mirror is not readable: unknown |

"Unknown" (and the modes involving bit 17, which depends on the physical page) means the driver cannot swizzle in software: it must
keep tiled objects' pages pinned in place and treat the data as unswizzled.

### 9.5 Private PAT

Gen 8 and later give graphics page-table entries their own PAT, programmed once at start (and after every reset or resume).

Gen 8 to 12 entry format (8 bits): bits 1:0 memory type (0 = uncached, 1 = write-combining, 2 = write-through, 3 = write-back); bits
3:2 target cache (0 = eLLC only, overriding the LLC; 1 = LLC; 2 or 3 = LLC and eLLC; the tables below use 2 where they say LLC/eLLC); bits
5:4 age (0 to 3); bit 6
(Cherryview, Broxton, Geminilake): snoop.

| Platform | Registers | Entries 0 to 7 |
|---|---|---|
| Broadwell | `0x40e0` (entries 0 to 3, one byte each), `0x40e4` (4 to 7) | WB + LLC; WC + LLC/eLLC; WT + LLC/eLLC; UC; WB + LLC/eLLC age 0; age 1; age 2; age 3 |
| Skylake-class gen 9 | same | as Broadwell, except entry 2 = WB + eLLC override (WT is not used for display there) |
| Cherryview, Broxton, Geminilake | same | 0: snoop; 1 to 3: 0; 4 to 7: snoop (only the snoop bit matters) |
| Ice Lake (gen 11) | `0x40e0 + 4i`, one entry per register | same values as gen 9 |
| Gen 12 (Xe_LP), DG2 | `0x4800 + 4i` (multicast on DG2) | 0 = WB, 1 = WC, 2 = WT, 3 = UC, 4 to 7 = WB |
| Meteor Lake (both GTs) | `0x4800 + 4i` (multicast on the primary GT) | 0 = WB, 1 = WT, 2 = UC, 3 = WB + 1-way coherent, 4 = WB + 2-way coherent |

Meteor Lake entry format: bits 3:2 L4 policy (0 = WB, 1 = WT, 3 = UC); bits 1:0 coherency (0 = none, 2 = 1-way, 3 = 2-way with the
CPU cache). Entry values: 0 = `0x0`, 1 = `0x4`, 2 = `0xc`, 3 = `0x2`, 4 = `0x3`.

Which index a driver uses for its three cache levels (uncached, cached, display write-through): gen 8 to 11: 3, 0 or 4 (see 9.3.2), 2;
gen 12 and DG2: 3, 0, 2; Meteor Lake: 2, 3, 1.

Xe2 and later entry format (registers `0x4800 + 4i` for i < 8, `0x4848 + 4(i - 8)` above; multicast on the primary GT):

| Bits | Field |
|---|---|
| 10 | no promote (do not promote to a larger cache-line state) |
| 9 | compression enabled (surfaces with compressed data, flat CCS) |
| 7:6 | L3 class of service (0 to 3) |
| 5:4 | L3 policy: 0 = WB, 1 = XD (write-back, transient display data), 3 = UC |
| 3:2 | L4 policy: 0 = WB, 1 = WT, 3 = UC |
| 1:0 | coherency: 0 = none, 2 = 1-way, 3 = 2-way |

Xe2 table (no-promote, compression, L3 class, L3 policy, L4 policy, coherency):

| Index | Value | Index | Value | Index | Value | Index | Value |
|---|---|---|---|---|---|---|---|
| 0 | 0,0,0,0,3,0 | 8 | 0,0,0,3,0,0 | 16 (Xe3 only) | 0,1,0,0,3,2 | 24 | 0,0,2,0,3,0 |
| 1 | 0,0,0,0,3,2 | 9 | 0,1,0,0,3,0 | 20 | 0,0,1,0,3,0 | 25 | 0,1,2,0,3,0 |
| 2 | 0,0,0,0,3,3 | 10 | 0,1,0,3,0,0 | 21 | 0,1,1,0,3,0 | 26 | 0,0,2,0,3,2 |
| 3 | 0,0,0,3,3,0 | 11 | 1,1,0,1,3,0 | 22 | 0,0,1,0,3,2 | 27 | 0,0,2,0,3,3 |
| 4 | 0,0,0,3,0,2 | 12 | 0,1,0,3,3,0 | 23 | 0,0,1,0,3,3 | 28 | 0,0,3,0,3,0 |
| 5 | 0,0,0,3,3,2 | 13 | 0,0,0,0,0,0 | | | 29 | 0,1,3,0,3,0 |
| 6 | 1,0,0,1,3,0 | 14 | 0,1,0,0,0,0 | | | 30 | 0,0,3,0,3,2 |
| 7 | 0,0,0,3,0,3 | 15 | 1,1,0,1,1,0 | | | 31 | 0,0,3,0,3,3 |

Indices 17 to 19 are unused on Xe2 and Xe3 (Xe3p adds 18 = 1,0,0,2,3,0 and 19 = 1,0,0,2,3,2). On graphics version 20.01 only the
first 28 entries are programmed. Two more registers use the same format: `PAT_ATS` (`0x47fc`, for address-translation-service
requests) = 0,0,0,0,3,3 and, on discrete Xe2 parts, `PAT_PTA` (`0x4820`, for page-table accesses) = 0,0,0,0,3,0. Indices the xe driver
uses: uncached 3, cached 2, display write-through 15, uncached with compression 12, cached with compression 16 (where it exists).

The xe driver's tables for the older parts: Xe_LP and DG2: 0 = WB, 1 = WC, 2 = WT, 3 = UC (four entries; uncached 3, WT 2, WB 0).
Ponte Vecchio: 0 = UC, 1 = WC, 2 = WT, 3 = WB, 4/5 = WT/WB in class of service 1 (bits 3:2 = 1), 6/7 in class 2.

### 9.6 TLB invalidation

| What changed | Generation | Action |
|---|---|---|
| GGTT entries | 3 to 5 | write 0 to `GFX_FLSH_CNTL` (`0x2170`), then do the chipset flush (6.6) before the GPU uses the pages |
| GGTT entries | 6, 7 | write 1 to `GFX_FLSH_CNTL_GEN6` (`0x101008`), posting read |
| GGTT entries | 8 and later | the hardware picks up changes when the GTT mapping is uncached; with a write-combining GTT mapping write 1 to `0x101008` to force the flush |
| GGTT entries, GuC running | 9 and later | also tell the GuC: write bit 0 to `GEN8_GTCR` (`0x4274`) on gen 9 to 11, or to `GEN12_GUC_TLB_INV_CR` (`0xcee8`) on gen 12, or send the GuC TLB invalidation action where it is supported |
| engine's command-streamer TLB | 6, 7 | masked-set bits 9 and 5 in `RING_INSTPM`, wait for bit 5 to clear (2 ms); only with the engine idle |
| PPGTT entries removed or changed | 6, 7 | reload `PP_DIR_BASE` on the next context switch (10.2) |
| PPGTT entries removed or changed | 8 to 11 | for each awake engine write the engine's bit to its TLB control register: render `0x4260` bit 0; video decode 0 `0x4264` bit 0; video decode 1 `0x4268` bit 0; blitter `0x426c` bit 0; video enhance n `0x4270` bit n. Wait for the bit to clear |
| PPGTT entries removed or changed | 12, 12.10 | render `0xced8`, video decode `0xcedc`, video enhance `0xcee0`, blitter `0xcee4`, compute `0xcf04`: write bit (engine instance); the video, video-enhance and compute registers are masked (write `bit | bit << 16`). Also write 1 to `GEN12_OA_TLB_INV_CR` (`0xceec`) on Tiger Lake, DG1, Rocket Lake, Alder Lake |
| PPGTT entries removed or changed | 12.55 to 12.74 | same registers as multicast registers; on the Meteor Lake media GT (plain registers): `0xcedc`, `0xcee0` and GSC `0xcf04` bit 1, all three masked |
| PPGTT entries, GuC submission | 12.55 and later | GuC TLB invalidation action (full, or by address range and ASID on parts with ASIDs); see [GuCHuC.md](GuCHuC.md) |

Wait for completion by polling the same register until the written bit reads 0: busy-poll 100 us, then up to 4 ms. Engines that are
powered down need no invalidation (their TLBs are lost with the well). Hold all forcewake domains while doing this.

From the command stream, a TLB invalidation is requested with the TLB-invalidate bit of `PIPE_CONTROL` (render, compute) or bit 18 of
`MI_FLUSH_DW` (other engines), which the execlist and xe paths emit before a batch when the address space has changed since the
context last ran.

## 10. Command submission

Commands are 32-bit little-endian dwords. The MI commands that control the streamer are listed in
[MemoryAndSubmission.Commands.md](MemoryAndSubmission.Commands.md); the header is `opcode << 23 | flags and length`, with the length
field (when present) holding the total dword count minus 2. `MI_NOOP` is 0. All addresses written into a ring are GGTT addresses unless
a command's PPGTT bit says otherwise.

### 10.1 Ring-buffer mode (gen 2 to 7; also how every engine starts)

A ring is a GGTT-mapped buffer of 4 KiB to 2 MiB (a multiple of 4 KiB; the i915 driver uses 16 KiB on gen 2 to 7). The engine executes
from `HEAD` to `TAIL` and stops when they are
equal. Software appends commands at `TAIL`, padded to a multiple of 8 bytes (two dwords; pad with `MI_NOOP`), and then writes the new
offset to `RING_TAIL`. `TAIL` wraps to 0 at the ring size; never let it catch up with `HEAD` from behind: keep at least one cache line
(64 bytes) free, and compute free space as `(HEAD - TAIL - 64) mod size`. A command may not straddle the wrap: fill the remainder
with `MI_NOOP` and continue at offset 0. On i830 and i845G the last two cache lines (128 bytes) of the ring must not be used at all: wrap
that much earlier.

Bring-up of one engine:

1. Stop it: masked-set bit 8 (`STOP_RING`) in `RING_MI_MODE` and wait for bit 9 (`MODE_IDLE`) to read 1 (1 ms; not available on
   gen 2, where the ring is simply assumed idle after reset). Then write `HEAD` to `TAIL`, 0 to `RING_CTL`, 0 to `RING_HEAD` and 0 to
   `RING_TAIL`; check that `HEAD` bits 20:2 read 0.
2. Status page. Parts with a physical status page (all of gen 2, 915G/GM, 945G/GM, 965G/GM; not G33, Pineview, G45/GM45 or anything
   later): write the page's bus address to `HWS_PGA` (`0x2080`), with
   address bits 35:32 in bits 7:4 on gen 4 and later. All others: write the page's GGTT address to the engine's status-page register
   (section 5.1 gives the per-generation location). Write `0xffffffff` to `RING_HWSTAM`.
3. Gen 6 and 7: flush the streamer's TLB: masked-set bits 9 and 5 in `RING_INSTPM` and wait up to 2 ms for bit 5 to clear.
4. Write the ring's GGTT address to `RING_START`.
5. Gen 6 and 7: load the page directory (9.3.1 step 3).
6. Write the starting offset to `RING_HEAD` and read it back; some chips need the write repeated until it sticks (retry for up to
   50 ms). Write the same value to `RING_TAIL`.
7. Write `(size - 4096) | 1` to `RING_CTL`. Wait up to 5 ms for bit 0 to read 1 with `RING_START` reading back the address written.
8. Gen 3 and later: masked-clear `STOP_RING`.
9. Write the real tail to `RING_TAIL` to start anything already queued.

Gen 6 video-decode engine (`0x12000`) tail writes need a wake-up handshake: masked-set bit 0 of `RING_PSMI_CTL` (sleep message
disable); write 0 to the 64-bit `GEN6_BSD_RNCID` (`0x12198`); wait for bit 3 of `RING_PSMI_CTL` (sleep indicator) to clear, up to
1 ms; write `RING_TAIL` and read it back; masked-clear bit 0 of `RING_PSMI_CTL`.

A request in ring-buffer mode is: optional context switch (10.2), a flush/invalidate, `MI_BATCH_BUFFER_START` to the user batch, a
flush, a store of the request's sequence number to the status page (`MI_STORE_DWORD_INDEX`, opcode `0x21`: index in dword 1 is the byte
offset in the status page, value in dword 2), and `MI_USER_INTERRUPT` (opcode `0x02`).

`MI_BATCH_BUFFER_START` (opcode `0x31`) by generation:

| Generation | Header dword | Address | Non-secure (user) batch |
|---|---|---|---|
| 2, 3 | `(0x31 << 23) \| (2 << 6)` (bits 7:6 = 2: address is a GTT address) | dword 1 | OR 1 into the address dword (bit 0) |
| 4, 5 | `(0x31 << 23) \| (2 << 6)` | dword 1 | header bit 8 |
| 6, 7 | `0x31 << 23` | dword 1 | header bit 8 |
| 7.5 (Haswell) | `0x31 << 23` | dword 1 | header bits 8 (run in the PPGTT) and 13 (non-secure); a privileged batch sets neither and runs from the GGTT |
| 8 and later | `(0x31 << 23) \| 1` | dwords 1 (low), 2 (high) | header bit 8 (run in the PPGTT, unprivileged); bit 22 marks a second-level batch |

On i830 and i845G a batch cannot be executed in place reliably: the i915 driver copies it with a blit into a fixed scratch area and
runs it from there (see [Gen3.md](Gen3.md) and the gen 2 notes there). A batch ends with `MI_BATCH_BUFFER_END` (`0x0a << 23`); pad the
batch to an even number of dwords.

Flushes: gen 2 to 5 use `MI_FLUSH` (opcode `0x04`; flag bits in the Commands companion); gen 6 and later use `PIPE_CONTROL` on the render
engine
and `MI_FLUSH_DW` (opcode `0x26`) on the others. The exact per-generation flush recipes (including the Sandy Bridge requirement for a
stalling `PIPE_CONTROL` with a post-sync write before any other flush) belong to the per-generation documents.

### 10.2 Legacy hardware contexts (`MI_SET_CONTEXT`, gen 4 to 7, render engine only)

The render engine can save and restore its state to a context image in the GGTT. Image size:

| Generation | Size |
|---|---|
| 4, 5 | (`CXT_SIZE` (`0x21a0`) + 1) x 64 bytes, rounded up to 4 KiB |
| 6 | `CXT_SIZE` fields: bits 23:18 ring, 11:6 extended, 5:0 pipeline (also 29:24 power, 17:12 render); size = (ring + extended + pipeline) x 64 bytes, rounded up to 4 KiB |
| 7 (Ivy Bridge, Valleyview) | `GEN7_CXT_SIZE` (`0x21a8`): bits 15:9 extended, 5:0 vertex-fetch state (also 31:25 power, 24:22 ring, 21:16 render, 8:6 GT1); size = (extended + VF state) x 64 bytes, rounded up to 4 KiB |
| 7.5 (Haswell) | fixed: 17 pages (68 KiB) |

Gen 2 and 3 have no hardware contexts.

The switch sequence emitted into the ring before a request whose context differs from the engine's current one:

1. A flush of the render state (per-generation recipe).
2. With an aliasing PPGTT that must be reloaded: `MI_LOAD_REGISTER_IMM` of `RING_PP_DIR_DCLV` = `0xffffffff`;
   `MI_LOAD_REGISTER_IMM` of `RING_PP_DIR_BASE` = directory value; `MI_STORE_REGISTER_MEM` of `RING_PP_DIR_BASE` to a scratch
   GGTT address (this forces the load to complete); `MI_LOAD_REGISTER_IMM` of `RING_INSTPM` = masked-set bit 9 (TLB invalidate).
   Then an invalidating flush.
3. Gen 7: `MI_ARB_ON_OFF` (opcode `0x08`) with bit 0 = 0 (disable arbitration). Haswell additionally: `MI_LOAD_REGISTER_IMM` writing
   masked-set bit 0 of `RING_PSMI_CTL` on every other engine. Gen 5: `MI_SUSPEND_FLUSH` (opcode `0x0b`) with bit 0 = 1.
4. `MI_NOOP`, then `MI_SET_CONTEXT` (opcode `0x18`, 2 dwords): dword 1 = GGTT address of the image (page aligned) with flag bits:
   bit 8 = address is in the GGTT (must be 1), bit 3 = save extended state, bit 2 = restore extended state, bit 1 = force restore,
   bit 0 = restore inhibit (do not load the image: used the first time a context runs, so that it starts from the current state).
   On Haswell bits 3 and 2 enable saving and restoring the resource-streamer state instead. Then `MI_NOOP`.
5. Gen 7: Haswell: `MI_LOAD_REGISTER_IMM` masked-clearing bit 0 of `RING_PSMI_CTL` on the other engines, then
   `MI_STORE_REGISTER_MEM` of the last such register to scratch (to make the writes land before arbitration is re-enabled). Then
   `MI_ARB_ON_OFF` with bit 0 = 1. Gen 5: `MI_SUSPEND_FLUSH` with bit 0 = 0.

To force the hardware to reload a context it believes is current (after its image was changed), first switch to another image with
restore inhibit, then back. A new context image should be initialised from a "golden" image captured after running the state setup
batch once (the image contents are otherwise opaque).

#### 10.2.1 Inter-engine semaphores (gen 6 and 7, ring-buffer mode)

Current mainline no longer uses these; a driver may order work between engines with CPU waits instead. The mechanism, from Linux
3.10 (`intel_ringbuffer.c`: `update_mboxes`, `gen6_add_request`, `gen6_ring_sync`, `intel_ring_init_seqno`), current
`intel_engine_regs.h` and igt `intel_gpu_commands.h`, with field names from Mesa's `gen75.xml` and Mesa-amber's `gen6.xml`:

Each engine has three mailbox registers in its own MMIO block, `RING_SYNC_0/1/2` at `base + 0x40`, `0x44`, `0x48`. Each one is written
by one other engine:

| Waiter | `RING_SYNC_0` written by | `RING_SYNC_1` written by | `RING_SYNC_2` written by |
|---|---|---|---|
| render (`0x2000`) | video (`RVSYNC`, `0x2040`) | blitter (`RBSYNC`, `0x2044`) | video enhance (`RVESYNC`, `0x2048`) |
| video (`0x12000`) | blitter (`VBSYNC`, `0x12040`) | render (`VRSYNC`, `0x12044`) | video enhance (`VVESYNC`, `0x12048`) |
| blitter (`0x22000`) | render (`BRSYNC`, `0x22040`) | video (`BVSYNC`, `0x22044`) | video enhance (`BVESYNC`, `0x22048`) |
| video enhance (`0x1a000`) | blitter (`VEBSYNC`, `0x1a040`) | render (`VERSYNC`, `0x1a044`) | video (`VEVSYNC`, `0x1a048`) |

`MI_SEMAPHORE_MBOX` (opcode `0x16`, 3 dwords, length field 1): header bit 22 global GTT, bit 21 update semaphore, bit 20 compare
semaphore, bit 18 compare against a mailbox register, bits 17:16 register select, bits 13:8 general register select (Haswell,
used when the select is 3); dword 1 the semaphore data; dword 2 an address (0 in register mode). The register select names which
other engine the waiter waits for:

| Waiter | Select 0 | Select 1 | Select 2 |
|---|---|---|---|
| render | video (`RVSYNC`) | video enhance (`RVESYNC`) | blitter (`RBSYNC`) |
| video | blitter (`VBSYNC`) | video enhance (`VVESYNC`) | render (`VRSYNC`) |
| blitter | render (`BRSYNC`) | video enhance (`BVESYNC`) | video (`BVSYNC`) |
| video enhance | blitter (`VEBSYNC`) | video (`VEVSYNC`) | render (`VERSYNC`) |

Select 3 is "invalid" in the i915 headers and "use general register select" in Mesa's Haswell description and in the Sandy Bridge
PRM (Vol 1 Part 3, `MI_SEMAPHORE_MBOX`), which on Sandy Bridge (render engine) lists select 0 = `RVSYNC`, 1 reserved (no video
enhance engine), 2 = `RBSYNC`, and names 32 general semaphore registers `SEMA_REG` at `0x2680` to `0x26fc` for select 3. Note that the
select values do not follow the `RING_SYNC_n` numbering.

The Sandy Bridge PRM describes dword 2 differently from what Linux 3.10 emits: in register mode (bit 18) it calls bits 31:2 the MMIO
address of the register to compare, whereas Linux writes 0 there and relies on the select field; Linux's form is the one known to
work. The PRM also states the comparison: execution continues when the compared value is greater than the data dword (strictly), in
agreement with Linux 3.10. In memory mode (bit 18 clear) dword 2 is a graphics address (PPGTT, or GGTT with bit 22 from a privileged
batch or the ring), and bit 21 with bit 20 updates the memory only if the comparison passed.

Use (Linux 3.10):

1. Signal: at the end of each request, before storing its sequence number to the status page, the signalling engine emits, for each
   other engine, `MI_LOAD_REGISTER_IMM(1)`, the address of that engine's mailbox for it, and the request's sequence number.
2. Wait: the waiting engine emits `MI_SEMAPHORE_MBOX` with compare (bit 20) and register (bit 18) set and the select for the
   signaller, then the sequence number to wait for minus 1, then 0, then `MI_NOOP`. The hardware resumes when the mailbox value is
   strictly greater than the data dword (hence the minus 1; the Sandy Bridge PRM states the same rule). When the sequence numbers have wrapped since, the driver emits four
   `MI_NOOP` instead and waits on the CPU.
3. When the sequence number is reset (start, resume, wrap), write 0 to the engine's `RING_SYNC_0` and `RING_SYNC_1`. (Linux 3.10
   had no video-enhance engine in this scheme and does not touch `RING_SYNC_2`; clearing it too is the obvious extension.)

While an engine is stopped in such a wait, bit 10 of its `RING_CTL` (`RING_WAIT_SEMAPHORE`, "gen6+" in `intel_engine_regs.h`) reads 1.

### 10.3 Execlists (gen 8 and later)

In execlist mode the ring registers are not written by software at all. Software submits up to two **contexts** to an engine; each
context's image carries its own ring registers and page-table pointers, and the hardware loads them, runs the context's ring until
its tail, and switches to the next. This is the hardware interface the GuC uses too; with GuC submission the driver builds the same
context images and descriptors and hands them to the firmware instead of to the ports.

#### 10.3.1 Engine setup

1. Write `0xffffffff` to `RING_HWSTAM`.
2. Select execlist mode: gen 8 to 10: masked-set bit 15 in `RING_MODE`. Gen 11 and later: masked-set bit 3 (disable legacy mode).
3. Masked-clear bit 8 (`STOP_RING`) in `RING_MI_MODE`.
4. Write the GGTT address of the engine's global status page to `RING_HWS_PGA` (`base + 0x80`); posting read.
5. Errors: write `0xffffffff` to `RING_EMR`, then `0xffffffff` to `RING_EIR` to clear it; `RING_ESR` should read 0; then write
   `~1` to `RING_EMR` so that only the instruction error (bit 0) raises the engine's error interrupt.
6. Reset the context status buffer pointers (10.3.4).

The xe driver's equivalent (Xe_LP and later): `RING_HWSTAM` = `0xffffffff`; masked-set bit 3 of `RING_MODE`; write `RING_HWS_PGA`; on
12.55 and later masked-set bit 0 (compute engines enable) of `RCU_MODE` (`0x14800`); with MSI-X interrupts
masked-set bit 13 of `RING_MODE`.

#### 10.3.2 Context descriptor

A 64-bit value identifying a context to the hardware:

| Bits | Field |
|---|---|
| 0 | valid |
| 1 | force page-directory restore |
| 2 | force restore (reload the whole context even if it is the one currently loaded) |
| 4:3 | addressing mode: 0 = advanced without access/dirty bits, 1 = legacy 32-bit (3-level tables), 2 = advanced with access/dirty bits, 3 = legacy 64-bit (4- and 5-level tables). Use 3, or 1 for 3-level |
| 5 | gen 8 only: L3/LLC coherency |
| 8 | privileged access: the context may use the PPGTT (always set for contexts with their own address space) |
| 10:9 | gen 12 and later: priority (0 = low, 1 = normal, 2 = high) |
| 31:12 | GGTT address of the context object (its first page, the per-process status page) |
| 63:32 | software context ID and engine identity, by generation, below |

Upper half:

| Generation | Layout |
|---|---|
| 8 to 10 | bits 52:32: 21-bit software context ID, reported back in status events |
| 11, 12 (before 12.50) | bits 47:37: 11-bit software context ID (maximum 2047; `0x7ff` means "idle" in status events on gen 12); bits 53:48: engine instance; bits 63:61: engine class |
| 12.50 and later | bits 54:39: 16-bit software context ID (`0xffff` = invalid/idle); bits 63:58: software counter. No engine class or instance |

Engine classes: 0 render, 1 video decode, 2 video enhance, 3 copy/blitter, 4 other (GSC), 5 compute.

The software context ID need only be unique among the contexts currently submitted to one engine; a driver may use a small tag pool.

#### 10.3.3 Submitting

Before submitting, write the context's new ring tail into the `RING_TAIL` slot of its image (10.4), so that the hardware sees it when
it loads or lite-restores the context. If the tail did not advance in the forward direction (the ring wrapped behind the hardware's
head, or the context was reset), also set the force-restore bit in the descriptor for this submission.

Gen 8 to 10: four writes to `RING_ELSP` (`base + 0x230`), which shifts them in: element 1 high dword, element 1 low dword, element 0
high dword, element 0 low dword. Element 0 runs first. An unused element is written as 0. The last write triggers the load.

Gen 11 and later: write element n's low dword to `base + 0x510 + 8n` and high dword to `base + 0x514 + 8n` for n = 0, 1 (the i915 driver
uses two elements, the xe driver's own execlist path one), then write 1 to `RING_EXECLIST_CONTROL`
(`base + 0x550`). The submission queue (`EXECLIST_SQ_CONTENTS`, `base + 0x510` to `0x54f`) holds eight elements, element n at
dwords 2n (low) and 2n + 1 (high), per the LKF PRM (Vol 2c, "Execlist Submission Queue Contents"); writing bit 0 (Load) of
`EXECLIST_CONTROL` copies the submission queue into the execution queue and starts at element 0, preempting whatever runs. The
drivers use at most two elements (Mesa's AUB writer, `aub_write.c`, loads element 0 only); the eight-element depth is documented but
was never exercised by a driver read.

`EXECLIST_CONTROL` (`base + 0x550`, write-only; LKF PRM Vol 2c, "Execlist Control Register"): bit 0 Load (as above; several loads
during one preemption leave only the newest queue); bit 1 Preempt to Idle (the hardware copies the execution queue back into the
submission queue, preempts at the next preemption point, saves the context, drops the pending elements and goes idle; a Load must
follow to resume); bit 2 Use HW Element Pointer (only on the Load after a preempt-to-idle: resume at the element that was
preempted instead of element 0; on any other Load the behaviour is undefined, out of reset it starts at the first valid element).
Mainline i915 writes only bit 0 (`EL_CTRL_LOAD`); it does not use preempt-to-idle.

`EXECLIST_STATUS` on gen 11 (`base + 0x234`, 64 bits, read-only; LKF PRM Vol 2c): bit 0 execution queue invalid (nothing to run, no
load pending; default 1), bit 1 two loads pending (a third load before this clears overwrites the second, which the hardware never
sees), bit 2 preempt-to-idle pending, bits 3 and 4 execution queue valid, bit 7 a context is active, bits 11:8 the active element's
position in the execution queue, bits 26:12 the last context-switch reason (the status dword's low bits), bit 27 arbitration enabled
(`MI_ARB_ON_OFF`), bit 30 load pending, bits 63:32 the running context's ID. The gen 8 to 10 layout is at the end of 10.3.4.

The LKF PRM (Vol 8, Command Stream Programming, "Context Descriptor Format") adds two facts about the descriptor's upper half that
the drivers do not use: bit 52 (bit 20 of the upper half) marks a "proxy submission", in which software context ID bits 19:0 carry
LRCA bits 31:20 instead of an index into a context pool; and the hardware uses the engine ID, software context ID and counter
together to route semaphore and page-fault wake-ups to the right context. Mainline i915 and xe leave bit 52 at 0.

Rules:

- Do not submit while a previous submission has not been acknowledged by a status event (10.3.4), except that the submission may be
  rewritten with the same first context and a new tail ("lite restore": the hardware just re-samples the tail).
- The same context must not appear in both elements.
- The context image and ring must stay pinned in the GGTT from submission until the status event that shows the context was switched
  out.

#### 10.3.4 Context status buffer (CSB)

The engine appends an event for every context switch to a small circular buffer, readable in two places: the MMIO registers
`base + 0x370 + 8i` (6 entries, gen 8 to 10) or `base + 0x3c0 + 8i` (12 entries, gen 11 and later), and the engine's global status
page: entries start at dword `0x10` of the page, and the hardware's write pointer is mirrored at dword `0x1f` (gen 8 to 10) or `0x2f`
(gen 11 and later). Prefer the status page; it needs no forcewake.

The LKF PRM (Vol 8, "Context Status Buffer in Global Hardware Status Page") describes the status-page copy differently: 12 qword
entries starting at dword `0x28`, and a "last written status offset" qword at dword `0x47` whose low 4 bits give the index of the
entry just written (bits 7:4 reserved, zero). Mainline i915 (`intel_engine.h`, `I915_HWS_CSB_BUF0_INDEX` and `ICL_HWS_CSB_WRITE_INDEX`) uses dword
`0x10` and `0x2f` on gen 11 and later and works on that hardware; follow mainline and treat the PRM offsets as a documentation
discrepancy. The DG1 PRM (gen 12; Vol 2d, "Hardware Status Page Layout") agrees with mainline: 24 context-status dwords at dwords
16 to 39 (`0x10` to `0x27`), dwords 40 to 46 reserved, "Last Written Status Offset" at dword 47 (`0x2f`), general purpose from dword
48. The LKF text's "28h" and "47h" are therefore most likely a hex/decimal mix-up (47 decimal is `0x2f`); either way mainline's
offsets work on gen 11 hardware. The LKF PRM also states that the context ID in an idle-to-active event is undefined (there is no
previous context), while its structure volume (Vol 2d, "Context Status") says the engine fills in the engine class (bits 31:29 of
the high dword) and instance (bits 21:16) in that event.

`CSB_INTERRUPT_MASK` (`base + 0x218`, 32 bits; LKF PRM Vol 2c, "Context Status Buffer Interrupt Mask Register"): a set bit
suppresses both the status-buffer entry and the context-switch interrupt for that reason: bit 0 idle to active, bit 1 ring done
(context complete), bit 2 unsuccessful semaphore wait, bit 3 unsuccessful display wait for event, bit 4 preemption, bit 5 lite
restore, bit 6 preempt to idle, bit 7 active to idle; bits 31:8 reserved. Default 0 (everything reported). Privileged, global to
all contexts, saved and restored by the hardware across power states; program it only through MMIO while the engine is idle. The
drivers never write it; leave it 0, since the submission logic of this section depends on every event.

Which switch types can accompany which reasons (LKF PRM, "Inference of Context Status"): context complete and the four waits (sync
flip, vblank, scanline, semaphore) can each be reported with the preempted, element-switch or active-to-idle type, never with
idle-to-active. Preempt-to-idle (a submission with no valid element) is reported as idle-to-active when the engine was idle, and as
preempted plus active-to-idle (both bits set) when it was running; never as an element switch.

Reset the pointers at engine start and after reset: write `RING_CONTEXT_STATUS_PTR` = `0xffff0000 | (n - 1) << 8 | (n - 1)` where n
is the number of entries (so read and write pointers both point at the last entry), set the software read pointer to n - 1,
overwrite the status-page copy of the write pointer with n - 1, fill the status-page CSB entries with all ones (so an entry the
hardware has not written is recognisable) and flush them from the CPU cache, then write `RING_CONTEXT_STATUS_PTR` once more.

On a context-switch interrupt (14): read the write pointer; process entries from read pointer + 1 (mod n) up to and including the
write pointer; remember the new read pointer. (The `RING_CONTEXT_STATUS_PTR` read pointer does not have to be updated by software.)
An entry may be read before the hardware has finished writing it; a value of all ones is such a torn read: re-read for up to 10 us,
then fall back to reading the entry from MMIO.

Entry format, gen 8 to 11 (two dwords: status, context ID = the descriptor's upper half):

| Status bit | Meaning |
|---|---|
| 0 | idle to active: the engine left idle and started the first element |
| 1 | preempted: a new submission replaced a running one |
| 2 | element switch: element 0 finished, element 1 started |
| 3 | active to idle: all submitted contexts are done |
| 4 | context complete |
| 15 | lite restore: the preemption was a tail update of the same context |

Gen 11 adds, per the LKF PRM (Vol 2d, "Context Status"; mainline does not decode them): bit 5 wait on sync flip, 6 wait on vblank,
7 wait on semaphore, 8 wait on scanline, 11 semaphore wait mode (0 signal, 1 poll), bits 14:12 and 19:16 and 24:20 the display plane
or pipe of a display wait (three encodings of the same information, 24:20 being the unified one: 0 to 3 pipe A to D for vblank and
scanline waits, plane 1 to 32 otherwise), bit 28 the position (POSH) pipe also finished, bit 29 the switch was caused by a
preempt-to-idle.

A pending submission is in effect ("promoted") when an event has bit 0 or bit 1 set. Any other event means the running element
finished: advance to the next element of the current submission.

Entry format, gen 12 (before 12.50):

| Dword | Bits | Meaning |
|---|---|---|
| low | 0 | the engine switched to a newly submitted queue |
| low | 2 | semaphore wait mode (0 signal, 1 poll); meaningful only when the switch detail is 4 |
| low | 5:3 | engine class |
| low | 11:6 | engine instance |
| low | 14:12 | virtual-function number bits 2:0 of the context switched to (DG1 PRM; mainline does not decode it) |
| low | 25:15 | software ID of the context switched to (`0x7ff` = none, engine idle) |
| low | 31:26 | software counter of the context switched to |
| high | 3:0 | switch detail: 0 context complete, 1 wait on sync flip, 2 wait on vblank, 3 wait on scanline, 4 wait on semaphore, 5 preempted (not while in a semaphore or event wait); 6 to 15 reserved |
| high | 11:5 | wait detail, for switch details 1 to 4: the display plane ID for a sync-flip wait, the display pipe ID for a vblank or scanline wait, the wait-token number for a semaphore wait (DG1 PRM, Vol 2d, "Context Status") |
| high | 14:12 | virtual-function number bits 2:0 of the context switched away from (DG1 PRM; mainline does not decode it) |
| high | 25:15 | software ID of the context switched away from (`0x7ff` = none) |
| high | 31:26 | software counter of the context switched away from |

Bit 1 of the low dword and bit 4 of the high dword are reserved.

Entry format, 12.50 and later:

| Dword | Bits | Meaning |
|---|---|---|
| low | 3:0 | switch detail (values as for gen 12) |
| low | 9:4 | engine instance |
| low | 25:10 | software ID of the context switched to |
| low | 31:26 | software counter of the context switched to |
| high | 0 | semaphore wait mode |
| high | 1 | the engine switched to a newly submitted queue |
| high | 9:2 | wait detail (no 12.50 PRM was read; the gen 12 meaning above is the natural reading, unconfirmed) |
| high | 25:10 | software ID of the context switched away from |
| high | 31:26 | software counter of the context switched away from |

The i915 driver treats a dword as "no context" when bits 31:10, read as one field, equal `0xffff`. For both gen 12 formats the
pending submission is promoted when the new-queue flag is set or when the "away" ID is none (the engine was idle); otherwise the event
completes the running element, and the switch detail is then expected to be 0 (the driver always waits on semaphores by polling).

`RING_EXECLIST_STATUS` (`base + 0x234`, 64 bits) shows the live state for diagnosis. Gen 8 to 10 layout (as emulated by the i915
GVT-g code, `gvt/execlist.h`): bit 0 current execlist pointer, bit 1 execlist write pointer, bit 2 queue full, bits 4 / 3 execlist 0
/ 1 valid, bits 13:5 last context-switch reason, bits 15:14 current active element status, bit 16 arbitration enabled, bits 18 / 17
execlist 0 / 1 active, high dword the running context's ID. ("Execlist" here is one of the two pending submissions the ELSP holds,
not an element.) The gen 11 layout is in 10.3.3.

#### 10.3.5 Request framing in the context's ring

What the i915 execlist path writes into a context's ring for one user batch (gen 8 to 12):

1. Start breadcrumb: `MI_STORE_DWORD_IMM` (opcode `0x20`, 4 dwords, bit 22 = GGTT): address of the context's sequence-number slot in
   its status page, 0, sequence number - 1. Then `MI_NOOP`, `MI_ARB_CHECK` (opcode `0x05`, a point where preemption may happen).
2. Flush and invalidate before the batch (`PIPE_CONTROL` on render/compute, `MI_FLUSH_DW` elsewhere), with TLB invalidation.
3. `MI_ARB_ON_OFF` with bit 0 = 1 (arbitration on); `MI_BATCH_BUFFER_START` (3 dwords, bit 8 set for a user batch); `MI_ARB_ON_OFF`
   with bit 0 = 0; `MI_NOOP`. Arbitration is on only while the user batch runs, so a preemption never lands in the driver's own
   commands.
4. End breadcrumb: on render/compute a flushing `PIPE_CONTROL`, then a `PIPE_CONTROL` with a 64-bit post-sync write of the sequence
   number to the status page slot (GGTT, CS stall); on other engines `MI_FLUSH_DW` with a post-sync store of the sequence number.
5. `MI_USER_INTERRUPT`; `MI_ARB_ON_OFF` with bit 0 = 1.
6. Preemption busy-wait (when the scheduler preempts): `MI_ARB_CHECK`; `MI_SEMAPHORE_WAIT` (opcode `0x1c`) with bit 22 (GGTT), bit 15
   (poll) and compare mode "equal" in bits 14:12 (= 4, "semaphore data equals inline data"): inline data 0, address = dword `0x32` of
   the engine's global status page, upper address 0, then one `MI_NOOP` (gen 8 to 11) or a fifth dword of 0 (gen 12, where the command
   has a token dword). The engine spins here while that status-page dword is non-zero.
7. `MI_ARB_CHECK`, `MI_NOOP` to pad to an even dword count.

To preempt with this scheme: write 1 to status-page dword `0x32`, submit the new contexts (the hardware preempts at the busy-wait or
at an arbitration point inside the user batch), wait for the status event, then write 0.

Fixed dword slots in the per-process and global status pages used by the i915 driver: `0x32` preempt flag, `0x34` scratch (per
process page), `0x40` sequence number, `0x42` migrate, `0x46` GGTT bind, `0x60` PXP, `0x62` GSC, `0x80` scratch. Only `0x10` to `0x2f`
(the CSB mirror) are defined by hardware; the rest is software convention. The xe driver's per-process page uses byte offsets 0
(sequence number), 8 (start sequence number), 512 (job timestamp), 1024 (engine ID), and 2048 (parallel-submission handshake, or
the ultra-low-latency area, the two being exclusive), also by convention (`xe_lrc.c`). A new implementation may choose other slots;
these are listed so that error dumps and tools written for those drivers can be read.

On 12.55 and later the i915 path replaces step 3 by a variant that first loads `RING_PREDICATE_RESULT` (`base + 0x3b8`) from a
per-context workaround page with `MI_LOAD_REGISTER_MEM` and chains through a tiny predicate-disable batch, so that a batch preempted
while predication was active resumes correctly.

What the xe driver writes for one job (Xe_LP and later; the same framing is used with GuC submission):

1. `MI_STORE_REGISTER_MEM` (opcode `0x24`, bit 22 = GGTT, bit 19 = register offset is relative to the engine base): store
   `RING_CTX_TIMESTAMP` (`0x3a8`) to the job-timestamp slot of the context's status page (byte offset 512).
2. Render and compute engines: with auxiliary-table compression (pre-flat-CCS parts) a render cache flush first; then, bracketed by
   `MI_ARB_CHECK` with the pre-parser-disable bit set and cleared (bit 8 = disable mask, bit 0 = disable value), an invalidating
   `PIPE_CONTROL`: flags command-cache, instruction-cache, texture-cache, VF-cache, constant-cache and state-cache invalidate, QW
   write with store-data-index, CS stall, plus TLB invalidate when the address space changed; the dummy write goes to byte offset
   `0xd0` (dword `0x34`) of the status page. Other engines: only when a TLB flush is needed, an
   `MI_FLUSH_DW` with bit 18 between the same pre-parser brackets.
3. `MI_STORE_DATA_IMM` (opcode `0x20`, bit 22 GGTT, one dword of data): the job's sequence number to the "start" slot (byte offset 8
   of the status page). (On non-render engines with a TLB flush, the `MI_FLUSH_DW` of step 2 does this store itself.)
4. `MI_BATCH_BUFFER_START` (3 dwords, bit 8 = PPGTT for user jobs); `MI_ARB_ON_OFF` with arbitration disabled.
5. Render/compute: render cache flush `PIPE_CONTROL`. If the job has a user fence: store the 64-bit fence value at the user's PPGTT
   address (`MI_STORE_DATA_IMM` without the GGTT bit, 2 data dwords).
6. Sequence number to the "done" slot (byte offset 0): `PIPE_CONTROL` with QW write, GGTT, flush enable and CS stall on render and
   compute; `MI_FLUSH_DW` with a post-sync dword store on the others.
7. `MI_USER_INTERRUPT`; `MI_ARB_ON_OFF` with arbitration enabled; `MI_ARB_CHECK`.

The context's ring starts with a single `MI_ARB_ON_OFF` (enable) written at creation.

### 10.4 Logical ring context image

A context object in the GGTT consists of:

| Part | Size | Content |
|---|---|---|
| Per-process hardware status page (PPHWSP) | 4 KiB | Written by the hardware on context save (CSB/timestamp reporting); otherwise free for software slots |
| Register state | starts at 4 KiB | The `MI_LOAD_REGISTER_IMM` lists that the hardware executes to restore the context, laid out as in [MemoryAndSubmission.ContextLayout.md](MemoryAndSubmission.ContextLayout.md) |
| Engine state | rest of the image | Engine-specific state saved by the hardware (pipeline state, etc.); opaque |
| (xe, Xe2+) indirect ring state | 4 KiB | Ring registers moved out of the main register state; see below |
| (optional) indirect-context batch, workaround batch | 4 KiB each | Driver-owned pages referenced from the register state |

The ring buffer is a separate GGTT object (the xe driver places it in the same allocation, in front of the status page).

#### 10.4.1 Image size

Total size including the status page:

| Generation | Render engine | Other engines |
|---|---|---|
| 8 | 20 pages | 2 pages |
| 9, 10 | 22 pages | 2 pages |
| 11, 12 and later (i915) | 14 pages | 2 pages |
| xe driver, versions before 20 | 14 pages render and compute (13 + status page) | 2 pages |
| xe driver, 20 to 35.0x (Xe2, Xe3) | 4 pages render, 3 pages compute | 2 pages |
| xe driver, 35.10 and later | 8 pages render, 6 pages compute | 2 pages |

The i915 driver adds a page on gen 12 and later for the indirect-context batch, and another for a per-context workaround page; the
xe driver adds 4 KiB for the indirect ring state on Xe2 and later and 4 KiB each for the workaround and indirect-context batches.
The hardware never needs more than the sizes in the table; too small an image makes the context save overwrite the next GGTT page.

#### 10.4.2 Register state

The fixed slots (dword index in the register-state page; the value is at the index shown, its register offset one dword before):

| Index | Register | Initial value |
|---|---|---|
| `0x03` | `RING_CONTEXT_CONTROL` | See below |
| `0x05` | `RING_HEAD` | 0 (offset to resume at) |
| `0x07` | `RING_TAIL` | 0; updated before every submission |
| `0x09` | `RING_START` | GGTT address of the context's ring |
| `0x0b` | `RING_CTL` | `(ring size - 4096) | 1` |
| `0x0d`, `0x0f` | `RING_BBADDR` high, low | 0 |
| `0x11` | `RING_BBSTATE` | 0 (bit 5 is set by hardware while in a PPGTT batch) |
| `0x13` (gen 12 and later), `0x19` (gen 8 to 11) | `RING_BB_PER_CTX_PTR` | 0, or workaround batch address with bit 2 (force) and bit 0 (valid) |
| + 2 | `RING_INDIRECT_CTX` | 0, or address with size in 64-byte units in bits 5:0 |
| + 4 | `RING_INDIRECT_CTX_OFFSET` | default offset << 6: `0x17` gen 8, `0x26` gen 9 and 10, `0x1a` gen 11, `0x0d` gen 12 and later (`intel_lrc.c` `lrc_ring_indirect_offset_default`; `intel_lrc_reg.h` also defines `0x19` for gen 10, which no code uses) |
| `0x23` | `RING_CTX_TIMESTAMP` | 0 |
| `0x25`, `0x27` | `PDP3` high, low | 3-level: fourth page directory. Otherwise 0 |
| `0x29`, `0x2b` | `PDP2` high, low | |
| `0x2d`, `0x2f` | `PDP1` high, low | |
| `0x31`, `0x33` | `PDP0` high, low | 3-level: first page directory; 4/5-level: address of the top-level table |
| `0x43` | `R_PWR_CLK_STATE` (`base + 0xc8`, render) | slice/subslice/EU power configuration (per-generation documents); 0 = default |

Other per-generation slots (dword index of the value):

| Slot | 12.55 and later | Gen 12 | Gen 9 to 11 | Gen 8 |
|---|---|---|---|---|
| `RING_MI_MODE` | `0x71` (every engine) | `0x61` (every engine) | `0x55` (every engine) | `0x59` (render only; the driver knows no slot on other engines) |
| `RING_BB_OFFSET` | `0x81` | `0x71` | `0x65` | `0xc5` (render only) |
| `CS_GPR0` (first of 16 pairs) | `0x85` | `0x75` | `0x69` | `0xd9` (render only) |
| `RING_CMD_BUF_CCTL` | `0xc7` (every engine; a dummy slot outside render) | `0xb7` (render only) | `0xab` (render, gen 11 only) | none |
| `RING_BB_PER_CTX_PTR` (first table) | `0x13` | `0x13` | `0x19` (every engine) | `0x19` (render only; the driver knows no slot in gen 8 copy, video and video-enhance images) |

Each index is the i915 driver's offset (`lrc_ring_mi_mode()`, `lrc_ring_bb_offset()`, `lrc_ring_gpr0()`, `lrc_ring_cmd_buf_cctl()`,
`lrc_ring_wa_bb_per_ctx()` in `intel_lrc.c`, which name the register-offset dword) plus one for the value. The mainline selftest
`live_lrc_fixed` (`selftest_lrc.c`) checks every one of these offsets against the default image that the hardware itself saved for
each engine, by finding the register's address at the named dword, so the values are confirmed against hardware-produced images on the
platforms that selftest runs on. On 12.55 and later the driver-written tables end at dword `0x44`, so these slots lie in the part of
the image that the hardware fills on the first save. A compute engine uses the render engine's image size and layout.

Xe2 and later additions (xe driver): `0x25` `RING_CTX_TIMESTAMP` high dword (parts with 64-bit timestamps); `0x27`
`INDIRECT_RING_STATE` (`base + 0x108`): GGTT address of the indirect ring state page; `0x2b` access-counter threshold
(`CS_ACC_CTR_THOLD`, `base + 0x280`); `0x2d` system PASID (`base + 0x27c`); `0x2f` ASID of the address space (`CS_CTX_ASID`,
`base + 0x278`; written on parts with ASIDs, for page-fault reporting and ranged TLB invalidation). These three reuse the register
offsets that hold `PDP2` and `PDP1` on older parts: with 4- and 5-level tables only `PDP0` (`base + 0x274`/`0x270`, called the
page-table base pointer on Xe2) is a table pointer. `0xd1`/`0xd3` queue
timestamp; `0x12f` `CS_CHICKEN1` (render: preemption granularity). With memory-based interrupts (SR-IOV virtual functions, MSI-X):
dwords `0x50` to `0x5b` hold an `MI_LOAD_REGISTER_MEM` of `RING_IMR` from the interrupt-enable page and an
`MI_LOAD_REGISTER_IMM` of the status-report and source-report pointers and the interrupt vector (`RING_INT_STATUS_RPT_PTR`,
`RING_INT_SRC_RPT_PTR`, `CS_INT_VEC` in the xe engine register table).

`RING_CONTEXT_CONTROL` initial value (masked): set bit 3 (inhibit synchronous context switch) always. Bit 0 (restore inhibit): set for
a context whose engine state is not valid yet (a fresh image that was not copied from a golden image), so the first load does not
restore garbage; clear (with its mask bit) otherwise. Gen 8 to 10 also clear bit 2 (save inhibit) and bit 1 (resource streamer) with
their mask bits. Bit 7 (run alone) for protected-content contexts on 12.70 and later; bit 10 for PXP; bit 4 on Xe2 and later when the
indirect ring state is used.

`RING_MI_MODE` slot: `0x01000000` (masked-clear of `STOP_RING`), so that a context saved while the engine was being stopped restarts.

The register state must end where the tables end, with `MI_BATCH_BUFFER_END` (bit 0 set on gen 11 and later); the dwords the tables
skip stay 0 (`MI_NOOP`).

#### 10.4.3 Indirect ring state (Xe2 and later)

When bit 4 of `RING_CONTEXT_CONTROL` is set, the ring registers are read from a separate 4 KiB page whose GGTT address is in the
`INDIRECT_RING_STATE` slot. Its layout is the last table of the ContextLayout companion: value dwords `0x03` head, `0x05` tail, `0x07`
start (low), `0x09` start (high), `0x0b` control. The main register state's ring slots are then unused. Update the tail in this page
before submission.

#### 10.4.4 Golden context and first use

Engine state cannot be constructed by hand. For each engine class, once at start: build an image with the register state above and
restore inhibit set; submit a request on it that contains the render state initialisation batch (render engine; per-generation
documents) or nothing; after it completes and the context has been switched out (submit another context or wait for idle), copy the
image (everything after the status page) aside as the default. New contexts start as a copy of the default with the ring, page-table
and control slots rewritten and restore inhibit clear.

#### 10.4.5 Indirect-context and per-context workaround batches

The hardware can run two small driver-supplied batches during a context restore: the indirect-context batch, started when the restore
reaches the offset in `RING_INDIRECT_CTX_OFFSET` (before the engine state is restored; always use the default offset), and the
per-context batch (`RING_BB_PER_CTX_PTR`), run at the end of the restore. Both are in the GGTT, end with `MI_BATCH_BUFFER_END`, and
the indirect one is padded with `MI_NOOP` to a multiple of 64 bytes, its length in 64-byte units going into bits 5:0 of the pointer.

Gen 12 uses the indirect batch for something every driver needs: the saved `RING_CTX_TIMESTAMP` is not restored correctly by the
hardware, so the batch reloads it. Sequence (i915): `MI_LOAD_REGISTER_MEM` of the saved timestamp value from the context image (GGTT
address of register-state dword `0x23`) into `CS_GPR0`; `MI_LOAD_REGISTER_REG` `CS_GPR0` to `RING_CTX_TIMESTAMP`, issued twice;
on the render engine `MI_LOAD_REGISTER_MEM` restoring `RING_CMD_BUF_CCTL` from the image; finally `MI_LOAD_REGISTER_MEM` restoring
`CS_GPR0` itself from the image. All with the "register offset relative to engine base" bit (bit 19) set. The xe driver does the same
in its per-context batch and additionally uses these batches for auxiliary-table invalidation and platform workarounds.
The gen 8 and 9 uses of these batches are pure workarounds (per-generation documents).

### 10.5 Scheduling notes

- Timeslicing without the GuC: set a software timer when more than one context of equal priority is runnable and preempt by
  resubmitting with the other context first. The hardware has no timeslice of its own in execlist mode.
- A context that must not be preempted mid-batch is simply run with arbitration off; user batches can also toggle arbitration with
  `MI_ARB_ON_OFF`, and long-running compute kernels are preempted at thread-group or mid-thread granularity per `CS_CHICKEN1`.
- Engine busyness per context is `RING_CTX_TIMESTAMP` (saved in the image at `0x23`), in command-streamer clock ticks (15.5).
- Virtual engines (one queue load-balanced over several identical engines) and parallel submission are software constructs over the
  mechanisms above, or GuC features ([GuCHuC.md](GuCHuC.md)).

## 11. Rendering and compute state

Not part of this document. What goes inside a batch is in the per-generation documents and in
[ExecutionUnitIsa.md](ExecutionUnitIsa.md). The only state this document owns is the context image (10.4) and the address space.

## 14. Interrupts

Only the engine interrupts that submission needs are described here; the interrupt tree as a whole (display, hotplug, master
enable) is in the per-generation and display documents.

Per-engine event bits (the same 16-bit layout is used inside every engine's field from gen 8 on, and in `RING_IMR`):

| Bit | Event |
|---|---|
| 0 | `MI_USER_INTERRUPT` executed |
| 3 | command-streamer error (`RING_EIR` non-zero) |
| 8 | context switch: a CSB entry was written (execlists) |
| 11 | engine is waiting on a semaphore (`MI_SEMAPHORE_WAIT`) |

| Generation | Registers | Engine fields |
|---|---|---|
| 2 to 4 | `IER` `0x20a0`, `IIR` `0x20a4`, `IMR` `0x20a8` (16 bits wide on gen 2) | bit 1 render user interrupt; bit 25 video user interrupt (G4x); the other bits are in the per-generation documents |
| 5 | `GTIMR` `0x44014`, `GTIIR` `0x44018`, `GTIER` `0x4401c` | bit 0 render user; bit 5 video user |
| 6, 7 | same, plus `GEN6_PMIMR` `0x44024`, `PMIIR` `0x44028`, `PMIER` `0x4402c` | bit 0 render user; bit 12 video user; bit 22 blitter user; bit 3 render CS error; video enhance user = bit 10 of the PM registers (Haswell). RPS events are bits 6, 5, 4, 2, 1 of the PM registers |
| 8 to 10 | `GEN8_GT_IMR(n)` `0x44304 + 0x10 n`, `IIR` `0x44308 + 0x10 n`, `IER` `0x4430c + 0x10 n`, for n = 0 to 3 | n = 0: render in bits 15:0, blitter in bits 31:16. n = 1: video 0 in bits 15:0, video 1 in bits 31:16. n = 2: RPS and GuC. n = 3: video enhance in bits 15:0. Master register `0x44200`: bits 0, 1, 2, 3, 6 = render, blitter, video 0, video 1, video enhance pending; bit 31 master enable |
| 11 and later | see below | |

Gen 11 and later use a selector scheme:

- Enables, one 16-bit field per engine class: `GEN11_RENDER_COPY_INTR_ENABLE` (`0x190030`: render in bits 31:16, copy in bits 15:0),
  `GEN11_VCS_VECS_INTR_ENABLE` (`0x190034`: video decode in bits 31:16, video enhance in bits 15:0), `GEN12_CCS_RSVD_INTR_ENABLE`
  (`0x190048`: compute in bits 31:16), `GEN11_GUNIT_CSME_INTR_ENABLE` (`0x190044`) for the GSC engine; the GuC, power-management and
  crypto enables are `0x190038`, `0x19003c` and `0x190040`. Write the wanted
  event bits into each field: bit 0 always; bits 3, 8 and 11 as well when the driver submits through execlists itself (with GuC
  submission the firmware consumes context switches).
- Masks (1 = masked), one 16-bit field per engine instance; write the complement of the enabled events:

  | Register | Bits 31:16 | Bits 15:0 |
  |---|---|---|
  | `0x190090` | render 0 | reserved |
  | `0x1900a0` | copy 0 | reserved |
  | `0x1900a8` | video decode 0 | video decode 1 |
  | `0x1900ac` | video decode 2 | video decode 3 |
  | `0x1900b0`, `0x1900b4` (12.00 and later) | video decode 4, 6 | video decode 5, 7 |
  | `0x1900d0` | video enhance 0 | video enhance 1 |
  | `0x1900d4` (12.00 and later) | video enhance 2 | video enhance 3 |
  | `0x190100`, `0x190104` | compute 0, 2 | compute 1, 3 |
  | `0x190110`, `0x190114`, `0x190118`, `0x19011c` (Xe_HPC) | copy 1, 3, 5, 7 | copy 2, 4, 6, 8 |
  | `0x1900e4` | HECI 2 | reserved |
  | `0x1900e8` | GuC (Meteor Lake and later: GuC in bits 31:16, media GuC in bits 15:0) | scatter-gather |
  | `0x1900ec` | power management (RPS events) | |
  | `0x1900f0` | crypto (PXP) | |
  | `0x1900f4` | Gunit / CSME, GSC engine | |

  Start by writing 0 to the enable registers and `0xffffffff` to every mask register, then program both.
- Pending: master `GEN11_GFX_MSTR_IRQ` (`0x190010`) bit 0 / bit 1 = something pending in `GEN11_GT_INTR_DW0` (`0x190018`) / `DW1`
  (`0x19001c`); bit 31 is the master enable. DW0: bit 0 render, bits 4 to 7 compute 0 to 3, bits 14 down to 8 copy 1 to 7 and bit 23
  copy 8 (Xe_HPC), bit 15 copy 0, bit 16 power management, bit 19 crypto (KCR), bit 20 WD/performance, bit 24 media GuC (Meteor
  Lake), bit 25 GuC, bit 28 Gunit, bit 30 HECI 2, bit 31 CSME/GSC. DW1: bit n = video decode n, bit 31 - n = video enhance n.
- Read the DW register once; for each set bit b: write `1 << b` to the selector `GEN11_IIR_REG_SELECTOR` (`0x190070 + 4n`); poll the
  identity register `GEN11_INTR_IDENTITY_REG` (`0x190060 + 4n`) until bit 31 (valid) is set, for about 100 us (the reference notes
  that the specification gives no figure); the value holds the engine class in bits 18:16, the instance in bits 25:20 and the event
  bits in bits 15:0; write the value back (bit 31 set) to the identity register to clear it. After every set bit has been serviced,
  acknowledge by writing the DW value that was read back to the DW register: a DW bit cannot be cleared before its selector and
  identity register have been serviced. (When recovering a single stuck bit, the i915 driver writes just `1 << b`.)
- For class 4 ("other"), the identity instance names the source: 0 GuC, 1 power management, 3 HECI 2 (GSC), 4 crypto (KCR), 6 GSC
  engine, 16 media GuC, 17 media power management (the last two on the Meteor Lake media GT).

On every generation the engine's own `RING_IMR` (`base + 0xa8`) also gates the events (1 = masked): in execlist mode unmask bit 8
(context switch) and bit 3 (error) permanently and bit 0 (user interrupt) while someone waits for a request. `RING_HWSTAM` stays
`0xffffffff`.

Virtual functions and MSI-X configurations of Xe2 and later report engine interrupts through memory pages named in the context image
instead (10.4.2); that scheme is described in [Xe2Xe3.md](Xe2Xe3.md).

## 15. Power, clocks, thermal, reset

### 15.1 RC6 (render standby)

RC6 powers the GT wells down when all engines are idle; the hardware (or the GuC) does it by itself once enabled, and forcewake
(6.2) is what wakes it. All registers below need the GT forcewake domain (gen 6 to 8: render). Always start by writing 0 to
`GEN6_RC_CONTROL` (`0xa090`).

`GEN6_RC_CONTROL` bits: 31 hardware control enable; 28 timeout mode; 27 evaluation-interval mode; 24 (Valleyview) reset contexts in
parallel; 22 RC7; 20 RC1e; 18 RC6 enable; 17 RC6p (deep) enable; 16 RC6pp (deepest) enable.

| Register | Offset | SNB / IVB / HSW | BDW | Gen 9 | Gen 11, 12 (no GuC power control) | VLV | CHV |
|---|---|---|---|---|---|---|---|
| `RC1_WAKE_RATE_LIMIT` | `0xa098` | `1000 << 16` | | | | | |
| `RC6_WAKE_RATE_LIMIT` | `0xa09c` | `40 << 16 | 30` | `40 << 16` | `108 << 16` (Skylake), `54 << 16` (others) | `54 << 16 | 85` | `0x00280000` | `40 << 16` |
| `RC6pp_WAKE_RATE_LIMIT` / gen 10+ media wake rate limit | `0xa0a0` | 30 | | | 150 | | |
| `RC_EVALUATION_INTERVAL` | `0xa0a8` | 125000 | 125000 | 125000 | 125000 | 125000 | 125000 |
| `RC_IDLE_HYSTERSIS` | `0xa0ac` | 25 | 25 | 25 | 25 | 25 | 25 |
| `RING_MAX_IDLE` (each engine, `base + 0x54`) | | 10 | 10 | 10 | 10 | 10 | 10 |
| `RC_SLEEP` | `0xa0b0` | 0 | 0 | 0 | 0 | | |
| `RC1e_THRESHOLD` | `0xa0b4` | 1000 | | | | | |
| `RC6_THRESHOLD` | `0xa0b8` | 50000 | 625 | 37500 | 50000 | `0x557` | `0x186` |
| `RC6p_THRESHOLD` | `0xa0bc` | 150000 | | | | | |
| `RC6pp_THRESHOLD` | `0xa0c0` | 64000 | | | | | |
| media, render power-gate idle hysteresis | `0xa0c4`, `0xa0c8` | | | 250, 250 | 60, 60 | | |
| `GEN6_RC_CONTROL` | `0xa090` | bits 31, 27, 18 (+ 17 on Ivy Bridge) | bits 31, 28, 18 | bits 31, 27, 18 | bits 31, 27, 18 | bits 28, 24 | bit 28 |
| `GEN9_PG_ENABLE` | `0xa210` | | | bits 0 (render), 1 (media) | bits 0, 1, 2 (media sampler), and per video engine n bits 3 + 2n (HCP) and 4 + 2n (MFX); not the per-engine bits on DG1 | | |

Thresholds and intervals are in units of 1.28 us (gen 6 to 8 GT clock: 16 ticks of 12.5 MHz), so 625 is 800 us, 25 is 32 us and
`0x186` is 500 us. The reference's comment beside the 125000 evaluation interval gives "12500 x 1280 ns" (16 ms), which does not
match the value written (125000 units = 160 ms); use the value. An empty cell means
the register is not written on that platform. With a GuC present on gen 9 and later also write `0xa` to the GuC's maximum idle count
register (see [GuCHuC.md](GuCHuC.md)). When the GuC controls RC6 (gen 12 with GuC submission and everything later), write only
`GEN6_RC_CONTROL` = bit 18 and let the firmware set the rest; the xe driver, when it handles RC6 itself (GuC power control skipped),
writes `RC_IDLE_HYSTERSIS` = `0x3b9aca` and `RC_CONTROL` = bits 31, 28, 18, and sets `GEN9_PG_ENABLE` as in the gen 11/12 column
(media sampler bit only for media versions 11.00 to 12.54; power-gate hysteresis 25 when it owns them).

Platform conditions:

- Sandy Bridge: read the RC6 voltage IDs with pcode command `0x5`; each byte is (millivolts - 245) / 5 for RC6, RC6p, RC6pp from the
  low byte up; if the RC6 voltage is below 450 mV, write the value back with the RC6 byte raised to 450 mV using command `0x4`.
- Valleyview and Cherryview need a power context area in stolen memory, named by `VLV_PCBR` (display base `0x180000 + 0x2120`, address
  in bits 31:12): 24 KiB on Valleyview, 32 KiB on Cherryview (placed at the top of stolen memory). Valleyview also masked-enables
  bits 15, 5, 4, 1, 0 of `VLV_COUNTER_CONTROL` (`0x138104`) to run its residency counters.
- Broxton and Geminilake: enable RC6 only if firmware has set it up: `RC6_LOCATION` (`0xd40`) bit 0 clear means the RC6 context is in
  stolen memory, and then `RC6_CTX_BASE` (`0xd48`, bits 31:4) must lie inside the reserved part of stolen memory; the idle wait
  (`RING_MAX_IDLE`, bits 19:0) of the render, both video, and video-enhance engines must be above 1; the push-bus registers
  (`0xa248`, `0xa250`, `0xa25c`) and `GEN6_GFXPAUSE` (`0xa000`) and `GEN8_MISC_CTRL0` (`0xa180`) must be non-zero.
- Ironlake RC6 is a different mechanism (render standby through `RSTDBYCTL` `0x111b8` and a power context saved with
  `MI_SET_CONTEXT`); it is described in [Gen4Gen5.md](Gen4Gen5.md).

Manual control: while the driver knows the GT is busy it may write `GEN6_RC_CONTROL` = bit 18 only (RC6 allowed, no hardware timers)
and force a state through `GEN6_RC_STATE` (`0xa094`) bits 18:16: 4 = RC6, 5 = RC6p, 6 = RC6pp, 0 = let the hardware decide. To disable
RC6: write 0 to `GEN6_RC_CONTROL`, `GEN6_RC_STATE` and (gen 9 and later) `GEN9_PG_ENABLE`.

Residency counters, free running, 32 bits: `0x138108` RC6, `0x13810c` RC6p, `0x138110` RC6pp; `0x138104` is the "RC6 locked" status
on non-Valleyview parts; the Meteor Lake media GT reports media C6 at `0x138048`. One count is 1.28 us, except on Broxton and
Geminilake where it is 833.33 ns (multiply by 10000 / 12 to get nanoseconds). Handle the 32-bit wrap in software by sampling often
enough.

Valleyview and Cherryview: `0x138108` is the render RC6 counter and `0x13810c` the media RC6 counter. They are 40 bits wide, in
units of the CZ clock period (nanoseconds = count x 1000000 / CZ clock in kHz), and are read through a 32-bit window chosen by bit 15
of `VLV_COUNTER_CONTROL` (`0x138104`, masked): set bit 15 and read the upper 32 bits; clear it and read the lower 32 bits; set it
again and re-read the upper part; repeat (at most twice) if the upper part changed; value = lower | upper << 8. Leave bit 15 set.
`0x138118` and `0x13811c` are the matching render and media C0 (busy) counters, used for frequency control (15.2).

### 15.2 RPS (GT frequency)

Frequencies are expressed as ratios: one unit is 50 MHz on gen 6 to 8, 50/3 MHz (16.67 MHz) on gen 9 and later; Valleyview and
Cherryview use Punit codes through the sideband instead ([DisplayLegacy.md](DisplayLegacy.md) describes the sideband). With a GuC that
runs SLPC the firmware owns everything in this section.

Limits, read once:

| Platform | Register | Fields |
|---|---|---|
| Gen 6 to 8, Skylake-class gen 9, gen 11, 12 | `GEN6_RP_STATE_CAP` (`0x145998`) | bits 7:0 RP0 (maximum non-overclocked), 15:8 RP1 (efficient), 23:16 RPn (minimum) |
| Broxton, Geminilake | `BXT_RP_STATE_CAP` (`0x138170`) | bits 23:16 RP0, 15:8 RP1, 7:0 RPn |
| Meteor Lake and later, primary GT | `MTL_RP_STATE_CAP` (`0x138000`) | bits 8:0 RP0, bits 24:16 RPn; efficient frequency from `MTL_GT_RPE_FREQUENCY` (`0x13800c`) bits 8:0. Already in 16.67 MHz units |
| Meteor Lake and later, media GT | `MTL_MEDIAP_STATE_CAP` (`0x138020`) | same fields; efficient frequency from `MTL_MPE_FREQUENCY` (`0x13802c`) bits 8:0 |
| Valleyview, Cherryview | Punit and fuse registers over the sideband | see "Valleyview and Cherryview" below |

On Skylake-class gen 9 and on gen 11 and 12 (before 12.70) the capability values are in 50 MHz units: multiply by 3 to get ratios.
Gen 10 and later take RP1 from `GEN10_FREQ_INFO_REC` (`0x145ef0`) bits 15:8 instead. Haswell, Broadwell, Skylake-class gen 9 and
gen 11 and later: the efficient frequency is refined by pcode command `0x1a` (result bits 15:8, multiplied by 3 where the
capabilities are; clamp it between minimum and maximum). Overclocking: pcode command `0xc`; if bit 31 of the result is set, the low
byte is the real maximum. `GEN9_RP_STATE_LIMITS` is at `0x138148` and the reasons for a clamped frequency at
`GT0_PERF_LIMIT_REASONS` (`0x1381a8`; media GT on Meteor Lake `0x138030`): bit 0 PROCHOT, bit 1 thermal, bit 5 RATL, bit 6 VR thermal
alert, bit 7 VR TDC, bit 8 power limit 4, bit 10 power limit 1, bit 11 power limit 2, with sticky copies in bits 31:16.

Converting a ratio to MHz: gen 9 and later ratio x 50 / 3; gen 6 to 8 ratio x 50.

Requesting a frequency: write `GEN6_RPNSWREQ` (`0xa008`): ratio << 25 on Sandy/Ivy Bridge (bits 24:19 are an offset field, written
0; bit 15 selects the turbo policy, 0 = aggressive), ratio << 24 on Haswell and Broadwell, ratio << 23 on gen 9 and later. The register is
shadowed (no forcewake needed for the write). The achieved frequency is read from
`GEN6_RPSTAT1` (`0xa01c`): bits 14:8 (Sandy/Ivy Bridge), 13:7 (Haswell, Broadwell), 31:23 (gen 9 to 11); gen 12: `0x1381b4` bits
19:11; Meteor Lake: `MTL_MIRROR_TARGET_WP1` (`0xc60`) bits 8:0.

Hardware-assisted up/down detection (gen 6 to 11): the hardware measures busy time over evaluation intervals and raises interrupts.

1. Sandy Bridge to Haswell: `GEN6_RP_DOWN_TIMEOUT` (`0xa010`) = 50000; `GEN6_RP_IDLE_HYSTERSIS` (`0xa070`) = 10. Broadwell:
   `GEN6_RC_VIDEO_FREQ` (`0xa00c`) = RP1 << 24; hysteresis 10. Gen 9: `GEN6_RC_VIDEO_FREQ` = RP1 << 23; hysteresis 10.
2. Thresholds, for an up interval `EIu` and a down interval of 32000 us: `GEN6_RP_UP_EI` (`0xa068`) = ticks(EIu);
   `GEN6_RP_UP_THRESHOLD` (`0xa02c`) = ticks(EIu x up% / 100); `GEN6_RP_DOWN_EI` (`0xa06c`) = ticks(32000);
   `GEN6_RP_DOWN_THRESHOLD` (`0xa030`) = ticks(32000 x down% / 100). EIu is 16000 us while near the minimum frequency ("low power"),
   13000 us in between, 10000 us near the maximum; up% defaults to 95 and down% to 85. ticks(us) converts microseconds to units of
   16 GT clock periods (15.5); on Sandy Bridge round the result up to a multiple of 25.
3. `GEN6_RP_CONTROL` (`0xa024`) = bit 7 (enable) | bit 8 (media is graphics) | `2 << 9` (hardware normal mode) | `2 << 3` (up: busy
   average) | `2` (down: idle average), plus bit 11 (media turbo) on gen 6 to 9.
4. `GEN6_RP_INTERRUPT_LIMITS` (`0xa014`): gen 9 and later: maximum ratio << 23, plus minimum ratio << 14 when currently at the
   minimum; older: maximum << 24 | minimum << 16. This suppresses interrupts beyond the limits.
5. `GEN6_PMINTRMSK` (`0xa168`) = complement of the wanted events, where events are bit 6 down timeout, bit 5 up threshold, bit 4 down
   threshold, bit 2 up interval expired, bit 1 down interval expired. Wanted: bits 5, 4, 6 (gen 6 to 7.5), bits 5, 4 (gen 8 and
   later). Some bits must always be written 0 (unmasked) in `GEN6_PMINTRMSK`, whatever the wanted events: bit 2 (up interval
   expired) on gen 6 and 7 (Sandy Bridge, Ivy Bridge and Haswell can hard hang on a looping batch while it is masked; Valleyview and
   Cherryview may), bit 31 (disable redirect to GuC) on gen 8 to 10, and bit 9 (ARAT expired) when the GuC does submission. Unmask
   the same events in the PM interrupt registers (14).

On each interrupt: up threshold: step = (previous step > 0) ? 2 x previous : 1 (start at 2 on Cherryview, whose codes must be even),
new ratio = current + step, no step when already at the maximum soft limit; down threshold: step = (previous step < 0) ? 2 x
previous : -1 (-2 on Cherryview), no step when already at the minimum soft limit; down timeout: go to the efficient ratio if above
it, else to the minimum soft limit if above that, and reset the step to 0. Clamp to the user limits, write the request, and
reprogram steps 2 and 4 when the ratio crosses between the low, middle and high bands. When the GT idles, drop to the idle ratio
(minimum, or efficient on parts where leaving RC6 at too low a frequency is costly); when a waiter is blocked on a request, jump to the boost ratio (maximum).

Gen 12 without SLPC has no usable RPS interrupts: emulate with a timer that samples engine busy time against the same thresholds and
doubles its period while nothing changes.

#### Ring frequency table (parts with a shared last-level cache, not discrete)

The ring bus that carries the GPU's memory traffic follows the CPU frequency, so pcode is told, for every GT ratio, how fast the
ring must run. After RPS limits are known, for each GT ratio g from the maximum down to the minimum (stop if maximum <= minimum)
issue pcode write command `0x8` (6.5) with data = `ia << 8 | ring << 16 | g`, where g is in 50 MHz units on every generation (on
gen 9 and later divide the ratio by 3 first):

| Platform | `ring` (units of 100 MHz) | `ia` (units of 100 MHz) |
|---|---|---|
| Gen 9 and later | g | 0 |
| Broadwell | max(m, g) | 0 |
| Haswell | max(m, g x 5 / 4) | 0 (the CPU governor decides) |
| Sandy Bridge, Ivy Bridge | 0 (no separate ring clock) | if g < 15: 8; else round((CPU maximum MHz - (maximum GT ratio - g) x 90) / 100) |

m is the memory bandwidth floor: `DCLK` (MCHBAR mirror, `0x145e04`) bits 3:0 is the DDR frequency in units of 266.67 MHz; m = that
value x 8 / 3. "CPU maximum MHz" is the maximum frequency of CPU 0 as the operating system knows it (the measured TSC frequency if
unknown).

#### Valleyview and Cherryview

These parts have the gen 6 RPS registers, but the frequency itself is requested from the Punit through the IOSF sideband
([DisplayLegacy.md](DisplayLegacy.md) describes the sideband transport; unit addresses and the register list are in
[DisplayLegacy.Sideband.md](DisplayLegacy.Sideband.md)). Frequencies are 8-bit Punit codes.

| Quantity | Valleyview | Cherryview |
|---|---|---|
| Maximum (RP0) | NC unit register `0x1c` bits 10:3, clamped to `0xea` | Punit `0x136`: bits 31:24 for 8 EUs in total, bits 23:16 for 12, bits 15:8 for 16 or anything else |
| Efficient (RPe) | NC unit `0x30` bits 31:27 as the low 5 bits, NC unit `0x34` bits 2:0 as bits 7:5 | Punit `0xdf` bits 15:8 |
| Guaranteed (RP1) | NC unit `0x1c` bits 18:11 | Punit `0x136` bits 7:0 |
| Minimum (RPn) | Punit `0xd3` bits 7:0, but never below `0xc0` | Punit `0x137` bits 15:8 |
| Code to MHz | (code - `0xb7`) x G / 1000 | code x G / 4000 |
| MHz to code | round(1000 x MHz / G) + `0xb7` | round(2000 x MHz / G) x 2 (codes are always even) |
| Request | write the code to Punit `0xd4` | same |
| Status | Punit `0xd8`: bits 15:8 current code, bit 4 GPLL enabled (must be 1), bit 0 change in progress | same |
| Bias | Punit `0x04` = bit 0 (override) \| bit 1 (SoC TDP) \| `6 << 2` (CPU 12.5 %, SoC 87.5 %) | Punit `0x04` = bit 0 \| bit 1 \| `3 << 2` (50 % / 50 %) |

G is the GPLL reference clock in kHz, derived through the clock control unit (CCK, sideband): HPLL VCO = 800, 1600, 2000 or 2400 MHz
for CCK register `0x8` bits 1:0 = 0 to 3; a CCK clock = 2 x reference / (divider + 1) with the divider in bits 4:0 of its control
register (bits 12:8 show the divider in effect; they differ while a change is in progress); CZ clock = CCK `0x62` from the HPLL VCO;
G = CCK `0x67` from the CZ clock.

Enable sequence (both): `GEN6_RP_DOWN_TIMEOUT` = 1000000; `GEN6_RP_UP_THRESHOLD` = 59400; `GEN6_RP_DOWN_THRESHOLD` = 245000;
`GEN6_RP_UP_EI` = 66000; `GEN6_RP_DOWN_EI` = 350000; `GEN6_RP_IDLE_HYSTERSIS` = 10; `GEN6_RP_CONTROL` = enable, media-is-graphics,
hardware normal mode, up busy-average, and on Valleyview media turbo (bit 11) with down mode "idle continuous" (1 in bits 2:0), on
Cherryview down idle-average (2); then the bias write; then request the minimum code.

Events: Cherryview uses up threshold, down threshold and down timeout as gen 6 does. Valleyview's thresholds are not usable
(WaGsvRC0ResidencyMethod): unmask only "up interval expired" (bit 2), and on each one read the C0 counters `0x138118` (render) and
`0x13811c` (media) and the time; with dt = elapsed microseconds x CZ clock in kHz and c0 = max(render delta, media delta) x 25600000:
if c0 > dt x up% treat it as an up-threshold event, else if c0 < dt x down% as a down-threshold event. The power-band reprogramming of
step 2 above is skipped on Valleyview (the registers keep the values of the enable sequence).

Ironlake's frequency control (DRPS through `MEMSWCTL` and the energy monitor) is a different mechanism and is described in
[Gen4Gen5.md](Gen4Gen5.md).

### 15.3 Reset

A reset stops the engines and returns their registers to defaults; GGTT entries, fences and page tables survive on gen 6 and later
(the GGTT contents are in memory), but everything in section 7 from step 6 on must be re-applied, and every context except the one
that was running keeps its saved image. Take all forcewake domains for the duration.

| Generation | Sequence |
|---|---|
| 2 | None in any driver read: the i915 driver has no reset function for i830/i845/i85x/i865 and reports GPU reset as unsupported there (also in Linux 4.0 and 4.14, `intel_uncore.c`: the selection falls through to "no reset"). `i915_reg.h` defines two unused registers: `DEBUG_RESET_I830` (`0x6070`; bit 7 full, bit 8 render, bit 9 display) and `D_STATE` (`0x6104`; bit 6 `DSTATE_GFX_RESET_I830`). Their behaviour is not documented anywhere read (the Sandy Bridge PRM marks `0x6070` reserved on its own generation); a driver can do as mainline does and report reset as unsupported on gen 2. See section 19 |
| 3 (915, 945) and 965G/GM | Config byte `0xc0`: write 1 (reset enable, full domain); wait 50 us; wait until bit 1 (status) is set, up to 50 ms; write 0; wait 50 us; wait until bit 1 clears, up to 50 ms |
| G33, Pineview | Config byte `0xc0`: write 1; wait until bit 0 reads 0, up to 50 ms |
| G4x | Set bit 4 in `VDECCLK_GATE_D` (`0x620c`) and read it back. Config byte `0xc0`: write `(3 << 2) | 1` (media), wait for bit 0 to clear (50 ms); write `(1 << 2) | 1` (render), wait; write 0. Restore `VDECCLK_GATE_D` |
| Ironlake | `ILK_GDSR` (`0x12ca4`): write `(1 << 1) | 1` (render), wait until bit 0 clears (5 ms); write `(3 << 1) | 1` (media), wait; write 0 |
| 6 and later | `GDRST` (`0x941c`), below |

`GDRST` domain bits. Write the wanted bits; the hardware clears each when that domain's reset is done. Poll until all written bits
read 0: 2 ms in the i915 driver (and it issues the request and wait twice before 12.70), 5 ms in the xe driver. Then wait 50 us.

| Bit | Gen 6 to 10 | Gen 11 and later |
|---|---|---|
| 0 | full (everything including display-independent GT state) | full |
| 1 | render | render (also all compute engines) |
| 2 | video decode 0 | copy 0 |
| 3 | blitter | GuC |
| 4 | video enhance | |
| 5 | GuC (gen 9) | video decode 0; decode n at bit 5 + n up to bit 12 |
| 7 | video decode 1 (gen 8, 9) | |
| 13 to 16 | | video enhance 0 to 3 |
| 17 to 20 | | scaler-format-converter (SFC) 0 to 3 |
| 21 | | GSC |
| 24 to 31 | | copy 1 to 8 (Xe_HPC) |

Gen 8 and later, before resetting an engine's domain (single-engine or full), ask each engine to get ready:

1. Read `RING_RESET_CTL` (`base + 0xd0`). If bit 2 (catastrophic error) is set: masked-write bit 2 and wait for it to clear; such an
   engine needs no readiness handshake.
2. Otherwise, if bit 1 (ready) is not already set: masked-set bit 0 (request) and wait up to 700 us for bit 1.
3. After the `GDRST` write completes, masked-clear bit 0.

If an engine does not become ready on the first attempt, the reset is skipped and reported as timed out (single-engine and full
alike). A full reset is tried up to three times, and on the second and third attempts the driver resets even engines that did not
become ready (risking context corruption rather than leaving the GPU wedged); a single-engine reset is tried once. On DG2
(Wa_22011100796) a full reset is preceded by resetting every engine domain individually, ignoring errors.

Gen 11 and later, video engines share scaler/format-converter (SFC) units, and an SFC that is locked to an engine being reset
must be reset with it. Which decode engines can reach an SFC: SFC n must be present (12.55 and later: bit 24 + n of `HSW_PAVP_FUSE1`,
`0x911c`;
earlier: always); gen 11: decode engines whose logical index (position among the present
ones) is even; gen 12 and later: even-numbered physical instances, and an odd-numbered one only when the even instance before it is
fused off. For each engine in the reset:

1. Video decode engine with SFC access: usage is `base + 0x890` bit 0; forced lock `base + 0x88c` bit 0; acknowledge `base + 0x890`
   bit 1; SFC reset bit `17 + instance / 2`. Video enhance engine: usage `base + 0x2014` bit 0; forced lock `base + 0x201c` bit 0;
   acknowledge `base + 0x2018` bit 0; SFC reset bit `17 + instance`. Other engines: nothing to do.
2. If the usage bit is clear: on gen 12 decode engines only (Wa_14010733141), also look at the HCP half of the decoder: if
   `base + 0x2914` bit 0 is set, the SFC is in use through the paired video enhance engine (instance / 2): continue with that
   engine's lock registers ("locking to the other engine"). Otherwise the SFC is not involved: stop.
3. Set the forced-lock bit and wait up to 1 ms for the acknowledge bit.
4. Read the usage bit again. When locking for the engine itself: if it is now clear, the SFC was released meanwhile: leave it alone.
   When locking to the other engine: if it is still set, leave the SFC alone. Otherwise (and only if the acknowledge arrived; a
   missing acknowledge fails the reset) add the SFC reset bit to the `GDRST` value.
5. After the reset, clear the forced-lock bit of every engine whose lock was set.

Before any reset on gen 8 and later, stop each engine's streamer: masked-set `STOP_RING`, wait for `MODE_IDLE` (1 ms busy, then a
slower wait), and on affected gen 11/12 parts (Wa_22011802037) also masked-set bit 10 of `RING_MODE` (prefetch disable) and wait until
no forcewake message is pending for the engine: `MSG_IDLE_*` register (`0x8000` render, others in the Registers companion):
pending = (value & (value >> 16) & bits 13:9) non-zero.

Meteor Lake media GT with GSC (Wa_14015076503): before a full reset, set bit 0 of `HECI_H_GS1` (`0x117c4c`), then in `HECI_H_CSR`
(`0x117004`) set bit 2 (interrupt generate) and clear bit 4 (reset), and sleep 200 ms; after the reset clear bit 0 of `HECI_H_GS1`.
If the GSC engine is idle, a full reset may instead leave the GSC bit out.

After the reset: reprogram each engine (10.1 or 10.3.1), reset the CSB pointers, rewrite the ring registers in the image of the
context that was running (head = start of the request to resume, or past the guilty request; tail; `RING_CTL`; clear `STOP_RING` in
the image's `RING_MI_MODE` slot; restore the guilty context's engine state from the default image if it is to be discarded), and
resubmit.

### 15.4 Hang detection

There is no hardware watchdog in the paths described here: a driver detects a hang by a request not completing within its deadline
(heartbeat requests on idle-looking engines make this work for long batches), confirms with `RING_ACTHD` and `RING_INSTDONE` not
advancing, then resets the engine (gen 8 and later) or the device.

### 15.5 Command-streamer clock

`RING_TIMESTAMP`, `RING_CTX_TIMESTAMP` and the RPS intervals count in GT clock ticks:

| Generation | Clock |
|---|---|
| 4 (965G/GM) | FSB frequency / 4 (the documentation says one tick per 16 host clocks; the reference found by test that there is no divide by 16) |
| G4x | 1 tick = 1024 ns |
| Ironlake | 1 MHz |
| 6 to 8 | 12.5 MHz (80 ns per tick) |
| 9, 10 | `CTC_MODE` (`0xa26c`) bit 0 = 1 (divide logic): frequency = (`GEN9_TIMESTAMP_OVERRIDE` (`0x44074`) bits 9:0 + 1) MHz + 1 MHz / (bits 15:12 + 1). Bit 0 = 0 (crystal): 24 MHz (19.2 MHz on Broxton/Geminilake), shifted right by 3 - `CTC_MODE` bits 2:1 |
| 11 and later | `CTC_MODE` bit 0 = 1: as gen 9. Else crystal from `RPM_CONFIG0` (`0xd00`) bits 5:3 (0 = 24 MHz, 1 = 19.2 MHz, 2 = 38.4 MHz, 3 = 25 MHz), shifted right by 3 - `RPM_CONFIG0` bits 2:1 |

Ice Lake (gen 11) is an exception for `RING_CTX_TIMESTAMP` only: it counts at a fixed 13.75 MHz whatever the table says.

The RPS interval registers count in units of 16 ticks... on gen 6 to 8 that is 1.28 us per unit, which is where the classic "1.28 us"
figure comes from.

## 16. Quirks and workarounds

Only those that concern memory and submission; each generation's long workaround list is in its own document.

| Platform | Erratum or rule | What to do |
|---|---|---|
| i830, i845G | CS reads past the tail at the end of the ring | Leave the last 128 bytes of the ring unused |
| Gen 2 to 5 | Chipset write buffers | Flush before the GPU reads CPU-written pages (6.6) |
| Ironlake with VT-d (mobile) | IOMMU unmapping races with the GPU | Idle the GPU before unmapping pages; map the GTT uncached |
| Ironlake | RC6 wake | Dummy write before every register access (6.3) |
| Gen 6, 7 | Register writes dropped when the GT FIFO overflows | Wait for FIFO space (6.4) |
| Sandy Bridge | Video ring tail write lost while the ring sleeps | Wake handshake (10.1) |
| Sandy Bridge without full PPGTT | Prefetch across GGTT pages of different cache level | Guard page between objects of different cache level |
| Ivy Bridge | Multi-threaded forcewake may be disabled by firmware | `ECOBUS` probe (6.2) |
| Gen 6 to 8 | Forcewake acknowledged before the GT thread is ready | Wait for `GEN6_GT_THREAD_STATUS` (6.2) |
| Haswell | Context switch while other engines send sleep messages | Disable sleep messages on the other engines around `MI_SET_CONTEXT` (10.2) |
| Broadwell, Skylake-class gen 9 to 11 | L3 lower-region allocation | `GEN8_L3_LRA_1_GPGPU` (`0x4dd4`) = `0x67f1427f` |
| Cherryview, Broxton, Geminilake | same register | `0x4dd4` = `0x5ff101ff` |
| Gen 8 to 10 with 64 KiB pages | 64 KiB page support must be switched on | Set bits 3:0 (`0xf`) in `GEN8_GAMW_ECO_DEV_RW_IA` (`0x4080`) |
| Gen 8 to 11 | GTT cache corrupts with 2 MiB pages | `HSW_GTT_CACHE_EN` (`0x4024`) = 0 when 2 MiB pages are used, else `0xf0007fff` |
| Broxton with VT-d, Cherryview | GTT writes race with aperture access | Serialise and posting-read (9.2) |
| Broxton, Geminilake, gen 11 and later | GTT writes wider than 64 bits are dropped | Uncached GTT mapping |
| Gen 9 and later | Forcewake acknowledge lost | Fallback bit procedure (6.2) |
| Gen 12 and later | Bit 12 of forcewake requests is not a forcewake bit | Reset value `0xefff0000` (6.2) |
| Gen 11 and later | Unused GGTT pages | GGTT read-only mappings are not supported; PPGTT read-only works on gen 8 to 10 only |
| Gen 12 | `RING_CTX_TIMESTAMP` not restored | Indirect-context batch (10.4.5) |
| Gen 11, 12 (Wa_22011802037) | Engine reset while a forcewake message is pending | Prefetch disable and wait before reset (15.3) |
| DG2 | Full reset unreliable with engines running | Reset every engine domain first (15.3) |
| Meteor Lake (Wa_22018444074) | Stolen memory unreachable through BAR 2 | Direct access when `0x138914` reads 1 (9.1) |
| Meteor Lake rev 0 | Stolen memory | Not offered to user allocations |
| Meteor Lake media GT (Wa_14015076503) | Reset while GSC is in a firmware flow | HECI handshake (15.3) |
| Meteor Lake media GT (Wa_14019821291) | GSC PSMI buffer inside stolen memory | Reserve it (9.1) |
| `MI_UPDATE_GTT` | 512 entries in one command hangs the engine | At most 511 |
| Parts with Wa_22019338487 | GGTT write path | Periodic write of 0 to `GMD_ID` (9.2) |
| Gen 11 and later (Wa_22013088509 on Ponte Vecchio) | Steered reads must stay in multicast mode | Keep bit 31 of the selector set for reads (6.7) |
| 12.70 and later (Wa_22018931422) | Steering registers touched while platform sleep states change | Hold GT forcewake across lock, steer and unlock (6.7) |
| Meteor Lake A steppings (12.70, 12.71 before B0; Wa_14016747170) | L3 bank fuse in the wrong place | Read the enabled L3 banks from `MTL_GT_ACTIVITY_FACTOR` (`0x138010`) bits 5:3 instead of `XEHP_FUSE4` bits 6:4 |
| DG2-G11 | SQIDI instances exist only at 2 and 3 | Steer `MCFG` and `SF` selectors to instance 2 (6.7) |
| Valleyview | RPS thresholds unusable (WaGsvRC0ResidencyMethod) | Software up/down decision from the C0 counters (15.2) |
| Valleyview | Punit rejects frequency codes below `0xc0` | Clamp the minimum (15.2) |
| Gen 12 decode engines (Wa_14010733141) | SFC held through the HCP half of the decoder | Lock through the paired video enhance engine before reset (15.3) |
| Gen 9 blitter | Unsafe commands from user batches | Mandatory command parser (17.1) |
| Sandy Bridge | MI and `PIPE_CONTROL` writes from unprivileged batches go through the GGTT | Bind relocation targets written by the command stream into the GGTT too (17.1) |
| Ice Lake | `RING_CTX_TIMESTAMP` clock | Fixed 13.75 MHz (15.5) |

## 17. Kernel-to-user interface

Two Linux interfaces exist. Programs built for gen 2 to Meteor Lake use i915; programs for Lunar Lake and later use xe; Tiger Lake to
Meteor Lake hardware can be driven through either (Mesa chooses by the name the kernel driver reports). An operating system that
wants to run existing user-mode drivers unchanged must implement these ioctls exactly. The numbers, structure layouts with byte
offsets, and every constant are in [MemoryAndSubmission.UapiI915.md](MemoryAndSubmission.UapiI915.md) and
[MemoryAndSubmission.UapiXe.md](MemoryAndSubmission.UapiXe.md); this section explains the model. Both are DRM drivers: the generic DRM
ioctls (version, PRIME handle import/export, sync objects, GEM close and flink) come from the DRM core and are not repeated here.
`DRM_IOCTL_VERSION` returns the driver name `"i915"` or `"xe"`.

### 17.1 i915

Objects are **GEM buffer objects** named by 32-bit per-file handles. The essential calls:

| Ioctl | Purpose |
|---|---|
| `GETPARAM` (`0x46`) | Read one integer capability; the list is in the companion. The ones user drivers depend on: `CHIPSET_ID` (4, PCI device ID), `REVISION` (32), `HAS_ALIASING_PPGTT` (18: 0 none, 1 aliasing, 2 full), `HAS_EXEC_SOFTPIN` (37), `HAS_EXEC_NO_RELOC` (25), `HAS_EXEC_ASYNC` (43), `HAS_EXEC_FENCE` (44), `HAS_EXEC_FENCE_ARRAY` (49), `HAS_EXEC_TIMELINE_FENCES` (55), `HAS_CONTEXT_ISOLATION` (50), `HAS_SCHEDULER` (41, capability bits), `MMAP_GTT_VERSION` (40), `HAS_WAIT_TIMEOUT` (19), `HAS_LLC` (17), `CS_TIMESTAMP_FREQUENCY` (51), `HAS_USERPTR_PROBE` (56), `HUC_STATUS` (42), `PXP_STATUS` (58), `NUM_FENCES_AVAIL` (6), `CMD_PARSER_VERSION` (28) |
| `GEM_CREATE` (`0x5b`), `GEM_CREATE_EXT` (`0x7c`) | Allocate an object of a size (rounded up to pages); returns a handle. The extended form takes a chain of extensions: memory regions to allow (system, device-local), protected content, PAT index (Meteor Lake) |
| `GEM_MMAP_OFFSET` (the `GEM_MMAP_GTT` number `0x64` with a larger structure), `GEM_MMAP` (`0x5e`, not on discrete) | Get a fake offset to `mmap()` the object through the DRM file: types GTT (through the aperture, tiling-aware), WC, WB, UC, FIXED (discrete: the kernel picks) |
| `GEM_PREAD`, `GEM_PWRITE` (`0x5c`, `0x5d`) | Copy data in or out without mapping |
| `GEM_SET_DOMAIN` (`0x5f`) | Declare CPU or GTT access: waits for GPU use to finish and flushes caches as needed |
| `GEM_SET_TILING`, `GEM_GET_TILING` (`0x61`, `0x62`) | Record X/Y tiling and stride for fenced access (9.4); reports the swizzle mode |
| `GEM_SET_CACHING`, `GEM_GET_CACHING` (`0x6f`, `0x70`) | Choose the object's cache level: none, cached (LLC), display (write-through) |
| `GEM_MADVISE` (`0x66`) | Mark an object's pages discardable; reports whether they were retained |
| `GEM_USERPTR` (`0x73`) | Wrap anonymous user memory as an object |
| `GEM_BUSY` (`0x57`), `GEM_WAIT` (`0x6c`) | Poll or wait for the GPU to finish with an object |
| `GEM_GET_APERTURE` (`0x63`) | Total and available GGTT size |
| `GEM_VM_CREATE`, `GEM_VM_DESTROY` (`0x7a`, `0x7b`) | Create a PPGTT address space that several contexts can share |
| `GEM_CONTEXT_CREATE_EXT` (`0x6d`), `GEM_CONTEXT_DESTROY` (`0x6e`) | Create a context: a set of per-engine logical contexts plus an address space. Extensions set parameters at creation |
| `GEM_CONTEXT_GETPARAM`, `SETPARAM` (`0x74`, `0x75`) | Context parameters: VM (9), engine map (`0xa`), priority (6, -1023 to 1023; raising above 0 is privileged), recoverable (8), bannable (5), persistence (`0xb`), GTT size (3, read-only), SSEU (7), protected content (`0xd`), low-latency hint (`0xe`), no-error-capture (4). No-zeromap (2), ban period (1) and ring size (`0xc`) are defined but the current kernel rejects them with `EINVAL` |
| `GEM_EXECBUFFER2` (`0x69`, and the `_WR` variant with the same number that also copies results back) | Submit a batch; below |
| `GET_RESET_STATS` (`0x72`) | Per-context count of resets it caused or was a victim of |
| `QUERY` (`0x79`) | Variable-length queries: engine list with capabilities, memory regions, topology (slice/subslice/EU masks), hardware config blob, GuC submission version, performance configurations |
| `REG_READ` (`0x71`) | Read a whitelisted register (only the render timestamp `0x2358`) |
| `PERF_OPEN`, `PERF_ADD_CONFIG`, `PERF_REMOVE_CONFIG` | Observation architecture streams (not covered here) |

The argument rules, error codes and side effects of every ioctl in this table other than execbuffer are in
[MemoryAndSubmission.IoctlSemantics.md](MemoryAndSubmission.IoctlSemantics.md), section 1, which also gives what execbuffer does after
the checks below (fence array, request construction, ring throttling).

Execbuffer (`struct drm_i915_gem_execbuffer2`, 64 bytes):

- `buffers_ptr`, `buffer_count`: an array of `drm_i915_gem_exec_object2` (56 bytes each), one per object the batch touches, the batch
  itself last (or first with `I915_EXEC_BATCH_FIRST`). Each entry: handle; `offset` (the GPU virtual address); `flags`;
  `relocation_count` and `relocs_ptr`; `alignment`; `rsvd1` (pad-to-size) and `rsvd2`.
- Two addressing models. **Relocations** (gen 2 to gen 11 and Tiger Lake; any relocation entry is rejected with `EINVAL` on every
  other gen 12 and later part): the kernel places each object, and for each
  `drm_i915_gem_relocation_entry` (32 bytes: target handle, delta, offset within this object, presumed offset, read/write domains)
  writes target address + delta into the object at the given offset: 32 bits before gen 8, 64 bits from gen 8, in canonical
  (sign-extended from bit 47) form. `presumed_offset` lets the kernel skip the write when the guess was right
  (`I915_EXEC_NO_RELOC` promises all guesses are current). **Soft-pinning** (`EXEC_OBJECT_PINNED`, required on gen 12 and later): user
  space manages the address space itself and states each object's address in `offset`; the kernel binds it there or fails with
  `ENOSPC` if another object overlaps (evicting idle ones).
- Object flags: bit 0 needs a fence (gen 2, 3 tiled rendering); bit 1 needs a GGTT mapping (gen 6 secure dispatch); bit 2 the batch
  writes the object (for implicit synchronisation); bit 3 the object may be placed above 4 GiB (without it the kernel keeps it below);
  bit 4 pinned at `offset`; bit 5 pad to size; bit 6 skip implicit synchronisation; bit 7 capture the object in error state.
- `batch_start_offset`, `batch_len` (0 = to the end of the object; must be 8-byte aligned).
- `flags` bits 5:0 select the engine: with a context engine map, the index into the map; otherwise 0 default (render), 1 render,
  2 video (bits 14:13: 0 = the kernel picks one of the two decode engines per file, 1 = first, 2 = second; non-zero only with engine
  value 2), 3 blitter, 4 video enhance. Other bits: 7:6 constants addressing mode and 15 resource streamer (both historical: the
  current kernel rejects any of them with `EINVAL`); 8 gen 7 transform-feedback reset; 9 secure batch (runs privileged from the GGTT:
  `ENODEV` on gen 11 and later, `EPERM` on gen 6 to 10 and for anyone but a DRM-master with `CAP_SYS_ADMIN` on gen 2 to 5); 10 pinned
  batch; 11 no relocations needed; 12 handles are indices into the object array (LUT); 16 input
  sync-file fence in the low half of `rsvd2`; 17 return an output sync-file fd in the high half of `rsvd2` (needs the `_WR` ioctl);
  18 batch first; 19 `cliprects_ptr`/`num_cliprects` are an array of sync-object fences (`drm_i915_gem_exec_fence`: handle, flags
  bit 0 wait, bit 1 signal); 20 submit fence; 21 `cliprects_ptr` is an extension chain (timeline fences).
- `rsvd1` low 32 bits: context ID (0 = the file's default context).
- `DR1`, `DR4`, cliprects: legacy, must be 0 unless bit 19 or 21 gives them their new meaning.

Processing order and the errors each step returns (from `i915_gem_execbuffer.c`):

1. `buffer_count` must be at least 1 and small enough for the array sizes not to overflow: else `EINVAL`. Unknown flag bits, bits
   7:6 or bit 15: `EINVAL`. `num_cliprects` or `cliprects_ptr` non-zero without bit 19 or 21: `EINVAL`. `DR4` equal to `0xffffffff`
   is silently treated as 0 (an old X driver sent it); any other non-zero `DR1`/`DR4`: `EINVAL`. `batch_start_offset` or `batch_len`
   not a multiple of 8: `EINVAL`. The object array unreadable: `EFAULT`.
2. Secure bit: as above. Extension chain (bit 21) and fence array (bit 19): bad pointer `EFAULT`; unknown fence flag `EINVAL`;
   unknown sync object `ENOENT`; a sync object without a fence that is to be waited on `EINVAL`; a timeline point that does not exist
   and is only waited on returns the lookup error; waiting on and signalling the same non-zero timeline point `EINVAL`. A timeline
   point that has already been signalled and collected is skipped.
3. Bits 16 and 20 together: `EINVAL`; the fd in the low half of `rsvd2` not a sync file: `EINVAL`.
4. Context lookup (`rsvd1` low half): unknown `ENOENT`. Engine: outside the context's map `EINVAL`; legacy selector out of range, or
   video sub-selector bits set with another engine, `EINVAL`. A parallel context needs `buffer_count` >= its width and
   `batch_start_offset` = `batch_len` = 0, else `EINVAL`. Device permanently failed after a reset ("wedged"): `EIO`. The context's
   address space already destroyed: `ENOENT`.
5. Per object: unknown handle `ENOENT`; relocations on a part that has none `EINVAL`; unknown object flag `EINVAL`; relocations into
   a read-only object `EFAULT`; `alignment` not a power of two `EINVAL`; with the pinned flag, an `offset` that is not page aligned
   or not in canonical form (bits 63:48 equal to bit 47) `EINVAL`; with pad-to-size, a size that is not page aligned `EINVAL`
   (without the flag the field is ignored). The batch object carrying the write flag, a batch range (`batch_start_offset`,
   `batch_len`) that does not fit in the object, or a batch length of 0: `EINVAL`.
6. Placement. An object already bound in the context's address space stays where it is unless: its mapping is smaller than
   pad-to-size; it violates `alignment`; it is pinned to another `offset`; it is a batch that has relocations and is not pinned, and
   it lies below 256 KiB (such batches are kept above that address because some drivers use negative relocation deltas); it
   lacks the 48-bit flag and its end rounded up to a page exceeds 4 GiB; or it needs an aperture mapping it does not have. Otherwise
   it is rebound, evicting idle objects if needed: no room `ENOSPC`.
7. Relocations (when not skipped by bit 11): target handle not in this call `ENOENT`; more than one write-domain bit, or domain
   bits outside the GPU domains, `EINVAL`; offset beyond object size - 4 (or - 8 on gen 8 and later) or not a multiple of 4 `EINVAL`.
   The value written is target address + delta, low dword then (gen 8 and later) high dword. If the kernel had to copy the
   relocation array (the fast path faulted), every `presumed_offset` in the user's array is overwritten with -1 so that the next
   call revalidates. A relocation into an object cancels that object's bit 6 (asynchronous) for this call. On Sandy Bridge a
   relocation with the instruction write domain also binds the target into the GGTT.
8. Command parser where it applies (below): a malformed batch `EINVAL`; a parallel context `EINVAL`.
9. Requests are created and queued. With bit 17 the new sync-file fd is stored in the high half of `rsvd2` (the low half is
   preserved). On return, for every object whose address the kernel changed, `offset` in the user's array is updated (canonical
   form), whether or not the call succeeded.

Semantics a reimplementation must keep: the ioctl returns as soon as the request is queued; ordering between requests is by fences
and, unless bit 6 of the object flags is set, by implicit per-object read/write tracking (a request waits for earlier writers of
everything it touches, and for earlier readers of what it writes); `EDEADLK`, `EAGAIN` and `EINTR` mean "call again" and user space
loops on them.

Command parser (`CMD_PARSER_VERSION` parameter: 10 where a parser is active, 0 otherwise). It exists on gen 7 (Ivy Bridge,
Valleyview, Haswell: all engines) and on the gen 9 blitter engine only. The batch is copied to a kernel-owned shadow, each command
is looked up in a per-engine table (length, and for register-accessing commands a whitelist of registers and allowed bit values), and
only the shadow is executed:

- Which commands are "unknown": a command in none of the engine's tables is still accepted when its client field (bits 31:29) is one
  the engine knows, with its length taken from that client's default length mask; only a command of an unknown client is unknown.
- Gen 7: the parser runs only when `batch_len` is non-zero; a batch submitted with `batch_len` 0 runs unparsed and unprivileged. The
  gen 9 blitter parses every batch. A parallel context fails with `EINVAL`, and a PPGTT shadow needs an address space that can map
  read-only (`EINVAL` otherwise).
- Gen 7: the shadow runs privileged from the GGTT, which is what gives user space access to the whitelisted registers. An unknown
  command, a length running past the batch, or no `MI_BATCH_BUFFER_END` fails with `EINVAL`. The shadow is executed twice: the
  ring starts it privileged at offset 0, then starts it again unprivileged at the 8-byte trampoline the parser places at shadow +
  length, which normally holds `MI_BATCH_BUFFER_END`. A command that is known but not allowed does not fail the call: the parser
  overwrites the first dword of the shadow with `MI_BATCH_BUFFER_END` (so the privileged pass does nothing) and writes into the
  trampoline an `MI_BATCH_BUFFER_START` of the user's own batch, so it runs as an ordinary unprivileged batch and the hardware drops
  what it would have dropped anyway.
- Gen 9 blitter: the parser is mandatory (a hardware erratum makes some blitter commands unsafe); the shadow is mapped read-only in
  the PPGTT and runs unprivileged; a disallowed command fails the call with `EACCES`; `MI_BATCH_BUFFER_START` must be 3 dwords long
  and may only jump inside the same batch, to itself or to a command boundary the parser has already passed (`EINVAL` otherwise).
  On gen 7 any `MI_BATCH_BUFFER_START` inside a batch counts as a disallowed command.

The command tables (value, mask, length, action and field checks for every command, per engine and generation), the default length
masks and the four register whitelists are in [MemoryAndSubmission.CommandParser.md](MemoryAndSubmission.CommandParser.md), generated
from `i915_cmd_parser.c` with every macro evaluated. In gen 7 trampoline mode the non-secure chained `MI_BATCH_BUFFER_START` uses
header bit 8 (`MI_BATCH_NON_SECURE_I965`), or on Haswell bit 13 (`MI_BATCH_NON_SECURE_HSW`). A kernel that does not need to give gen 7 user space privileged register access can report version 0 and run every
batch unprivileged; Mesa's gen 7 drivers then fall back to the features that need no whitelisted registers.

The engine map (`I915_CONTEXT_PARAM_ENGINES`) is an array of (class, instance) pairs with optional extensions for load balancing (a
virtual engine over several instances), bonding, and parallel submission (N batches submitted together to N engines). Engine classes
in the interface: 0 render, 1 copy, 2 video, 3 video enhance, 4 compute; instance numbers as in 4.3.

Memory regions (discrete and Meteor Lake): `DRM_I915_QUERY_MEMORY_REGIONS` returns (class, instance) pairs, class 0 system memory,
class 1 device-local memory, with probed and unallocated sizes, and the CPU-visible part of local memory.

sysfs and debugfs files (frequency limits under the card's `gt/` directory, RC6 residency, error state) are part of what tools expect
but not of what Mesa needs.

### 17.2 xe

The xe interface drops everything implicit. There are no relocations, no implicit synchronisation, no tiling, no aperture maps, no
domains, and the kernel never chooses addresses.

| Ioctl | Purpose |
|---|---|
| `DEVICE_QUERY` (`0x40`) | Two-call pattern (size 0 returns the needed size): engines (0), memory regions (1), config (2), GT list (3), hardware config blob (4), GT topology (5), engine cycles (6), uC firmware versions (7), OA units, PXP status (9), EU stall |
| `GEM_CREATE` (`0x41`) | Size, `placement` (bit mask of memory-region instances from the query), `cpu_caching` (1 = WB, 2 = WC; WC is required for local memory and scanout), flags: bit 0 defer backing, bit 1 scanout, bit 2 needs CPU-visible local memory, bit 3 no compression. `vm_id` non-zero makes the object private to one VM (cheaper: shares the VM's reservation, cannot be exported) |
| `GEM_MMAP_OFFSET` (`0x42`) | Fake offset for `mmap()`; flag bit 0 asks for the special "PCI barrier" page instead of an object |
| `VM_CREATE` (`0x43`), `VM_DESTROY` (`0x44`) | Address space. Flags: bit 0 scratch page (unmapped addresses read as zero instead of faulting), bit 1 long-running mode (no dma-fences: for compute), bit 2 fault mode (page-fault driven binding; needs bit 1), bit 3 no overcommit |
| `VM_BIND` (`0x45`) | Change mappings; below |
| `EXEC_QUEUE_CREATE` (`0x46`), `DESTROY` (`0x47`), `GET_PROPERTY` (`0x48`), `SET_PROPERTY` (`0x4e`) | An exec queue is the unit of submission: one VM, one or more logical contexts on engines of one class. `width` > 1 means parallel submission (N batches per exec); `num_placements` > 1 means the scheduler may place it on any of the listed instances. Flag bit 0: low-latency hint. Properties through extensions: priority (0), timeslice in us (1), PXP type (2: 0 none, 1 HWDRM), hang-replay state (3), multi-queue group (4; bit 63 of the value creates the group) and its priority (5), disable the state-cache performance fix (6). Get-property 0 = ban status (bit 0 GPU hang, bit 1 page offline) |
| `EXEC` (`0x49`) | Submit; below |
| `WAIT_USER_FENCE` (`0x4a`) | Sleep until a 64-bit value in user memory satisfies a comparison (EQ, NEQ, GT, GTE, LT, LTE under a mask) or a timeout (relative ns, or absolute with flag bit 0) |
| `OBSERVATION` (`0x4b`) | OA and EU-stall streams |
| `MADVISE` (`0x4c`), `VM_QUERY_MEM_RANGE_ATTRS` (`0x4d`), `VM_GET_PROPERTY` (`0x4f`) | Per-range attributes (preferred placement, atomic access, PAT, purgeable state) and fault reports for fault-mode VMs |

Query results a user driver relies on: config values `REV_AND_DEVICE_ID` (0: device ID in bits 15:0, revision in bits 19:16), `FLAGS`
(1: bit 0 has local memory, bit 1 low-latency hint supported, bit 2 CPU-address mirroring, bit 3 the no-compression create flag is
supported, bit 4 the "disable state-cache performance fix" queue property is supported, bit 5 purgeable-memory advice is supported),
`MIN_ALIGNMENT` (2: 4 KiB, or 64 KiB on DG2-class local memory), `VA_BITS` (3), `MAX_EXEC_QUEUE_PRIORITY` (4). Memory regions:
class 0 = system memory, class 1 = local memory (VRAM), with `instance` used as the bit number in `placement`, total and used size,
CPU-visible size. GT list: per GT its type (0 main, 1 media), tile, ID, reference clock (the command-streamer timestamp frequency), and the
masks of memory regions near and far from it. Engines: class (0 render, 1 copy, 2 video decode, 3 video enhance, 4 compute; 5 is the
pseudo-class for VM-bind queues), instance, GT ID.

`VM_BIND` takes one operation inline or an array (`num_binds` > 1, `vector_of_binds` pointer). Each `drm_xe_vm_bind_op` (80 bytes):
`obj` handle and `obj_offset` (or `userptr` address, or a CPU-mirror offset), `range`, `addr`, `op` (0 map, 1 unmap, 2 map user
pointer, 3 unmap everything of an object, 4 prefetch), `flags` (bit 0 read-only, bit 1 immediate (bind now rather than on fault, in
fault-mode VMs), bit 2 null (sparse: reads zero, writes dropped, no object), bit 3 dumpable (include in a device coredump), bit 4
check PXP, bit 5 CPU address mirror (shared virtual memory range), bit 6 reset memory advice automatically when the CPU range is
unmapped (only with bit 5 on a map), bit 7 decompress while binding (map only; discrete Xe2 and later with flat CCS, and a PAT index
without compression, else `EOPNOTSUPP`/`EINVAL`)), `pat_index` (the PAT entry to put in the page-table entries:
section 9.5; the caching mode it implies must be compatible with the object's CPU caching), `prefetch_mem_region_instance`. Address and
range must respect the minimum alignment. The operation is asynchronous when the ioctl is given sync entries: an array of `drm_xe_sync`
(type 0 sync object, 1 timeline sync object with a point, 2 user fence: an address and value the kernel writes when done; flag bit 0 =
signal rather than wait). An `exec_queue_id` of a VM-bind-class queue orders binds; 0 uses the VM's default queue.

`EXEC` (`struct drm_xe_exec`, 56 bytes): `exec_queue_id`; `num_syncs` and `syncs` pointer (same `drm_xe_sync` entries: in-fences to
wait for, out-fences to signal); `address` = the batch's GPU virtual address (for parallel queues, a pointer to an array of `width`
addresses); `num_batch_buffer` = 1 (or `width`; 0 with only syncs just chains fences). The batch must already be bound in the queue's
VM; nothing is validated or patched. All synchronisation is explicit through the syncs. In long-running VMs only user fences are
allowed as out-syncs.

Argument rules and errors (from the ioctl entry points; every pad, reserved and unused `extensions` field must be 0 or the call
fails with `EINVAL`):

- `GEM_CREATE`: `placement` must be non-zero and a subset of the region mask; `handle` must be 0 on entry; `size` non-zero and page
  aligned; unknown flags; `cpu_caching` other than 1 or 2; local-memory placement with caching other than WC; scanout with WB;
  "needs CPU-visible" without a local-memory placement: all `EINVAL`. The no-compression flag before Xe2: `EOPNOTSUPP`. Unknown
  `vm_id`: `ENOENT`.
- `VM_CREATE`: unknown flags; fault mode on a part without page-fault support; fault mode without long-running mode; scratch page
  together with fault mode on a device that does not need scratch pages there; no-overcommit without fault mode: `EINVAL`. On parts
  with Wa_22014953428 the kernel turns the scratch-page flag on by itself.
- `VM_BIND`: `num_syncs` above 1024; `pat_index` beyond the table, or naming a reserved entry (one with coherency field 0 on parts
  that have the field); `op` above 4; unknown flags; an object or object offset together with the null or mirror flags; null, mirror
  or decompress on anything but a map; a map with neither object nor null/mirror; unmap-all without an object or with an address or
  range; a user-pointer map or an unmap with an object; a user-pointer map with a PAT entry that has no CPU coherency or that enables
  compression; a prefetch with an object, or a prefetch region on a non-prefetch; `addr`, `range` or `obj_offset` not page aligned;
  zero `range` except for unmap-all: `EINVAL`. The bind array unreadable: `EFAULT`; too large to allocate: `ENOBUFS` (so that user
  space can split it), a single bind `ENOMEM`.
- `EXEC_QUEUE_CREATE`: unknown flags; `width` x `num_placements` zero or above the per-class instance limit; an unknown GT; a
  VM-bind-class queue with width or placements other than 1 or instance other than 0; placements that do not form a valid set of
  engines of one class: `EINVAL`. Width above 1 on a class without parallel support: `EOPNOTSUPP`. Unknown, closed or banned VM:
  `ENOENT`.
- `EXEC`: `num_syncs` above 1024; a VM-bind-class queue; `num_batch_buffer` non-zero and different from the queue's width; more than
  one user fence among the syncs: `EINVAL`. Unknown queue: `ENOENT`. Queue banned or reset: `ECANCELED` (the driver must recreate
  it). Too many jobs of this queue still in flight (the kernel's per-queue limit): `EAGAIN`. Sync array unreadable: `EFAULT`.
  What follows sync parsing (exec-mode switching, userptr re-pinning, validation and re-binding, dependencies, the retry on
  `EAGAIN`) is in [MemoryAndSubmission.IoctlSemantics.md](MemoryAndSubmission.IoctlSemantics.md) section 2.1, together with the sync
  entry rules, `WAIT_USER_FENCE`, `DEVICE_QUERY`, the exec-queue property setters, `MADVISE` and the `VM_BIND` execution path.

### 17.3 What Mesa uses

Counted from the Mesa tree (`src/intel`, `src/gallium/drivers/iris`, `crocus`, `i915`); an operating system that wants these drivers
unchanged needs at least this much of each interface.

i915, required at start-up (the driver refuses to load otherwise):

| Driver | Requirement |
|---|---|
| All | `GETPARAM` `CHIPSET_ID`, `REVISION`; `GEM_CONTEXT_GETPARAM` `GTT_SIZE` on context 0; `QUERY` topology (or the `SLICE_MASK`, `SUBSLICE_MASK`, `EU_TOTAL` parameters on old kernels), engine info, memory regions (discrete), hardware-config blob (12.55 and later) |
| Vulkan (anv, gen 9 and later) | Parameters must be non-zero: `HAS_WAIT_TIMEOUT`, `HAS_EXECBUF2`, `HAS_EXEC_SOFTPIN`, `HAS_EXEC_FENCE_ARRAY`, `HAS_EXEC_ASYNC`, `HAS_EXEC_CAPTURE`, `HAS_EXEC_TIMELINE_FENCES`; `MMAP_VERSION` >= 1 on parts without local memory |
| iris (gen 8 and later) | `HAS_EXEC_NO_RELOC`, `HAS_EXEC_HANDLE_LUT`, `HAS_EXEC_BATCH_FIRST`, `HAS_EXEC_FENCE_ARRAY`, `HAS_CONTEXT_ISOLATION` |
| crocus, hasvk, i915g | See [MemoryAndSubmission.IoctlSemantics.md](MemoryAndSubmission.IoctlSemantics.md) section 3 |

Ioctls in use: `GETPARAM`, `QUERY`, `REG_READ`, `GEM_CREATE`, `GEM_CREATE_EXT`, `GEM_MMAP` (legacy, integrated only),
`GEM_MMAP_OFFSET`, `GEM_MMAP_GTT` (old drivers), `GEM_SET_DOMAIN`, `GEM_SET_TILING`, `GEM_GET_TILING`, `GEM_SET_CACHING`,
`GEM_MADVISE`, `GEM_USERPTR`, `GEM_BUSY`, `GEM_WAIT`, `GEM_THROTTLE` (old drivers), `GEM_GET_APERTURE`, `GEM_VM_CREATE`,
`GEM_VM_DESTROY`, `GEM_CONTEXT_CREATE`, `GEM_CONTEXT_CREATE_EXT`, `GEM_CONTEXT_DESTROY`, `GEM_CONTEXT_GETPARAM`,
`GEM_CONTEXT_SETPARAM`, `GEM_EXECBUFFER2`, `GEM_EXECBUFFER2_WR`, `GET_RESET_STATS`, `PERF_OPEN`, `PERF_ADD_CONFIG`,
`PERF_REMOVE_CONFIG`. Mesa never uses `GEM_PREAD`/`GEM_PWRITE` in current drivers.

Execbuffer flags in use: `HANDLE_LUT`, `NO_RELOC`, `BATCH_FIRST`, `FENCE_ARRAY`, `FENCE_OUT`, `USE_EXTENSIONS` (timeline fences),
the engine selectors, and `GEN7_SOL_RESET` (crocus). Object flags in use: `WRITE`, `PINNED`, `SUPPORTS_48B_ADDRESS`, `ASYNC`,
`CAPTURE`, `NEEDS_GTT` (crocus, Sandy Bridge). Context parameters in use: `RECOVERABLE`, `PRIORITY`, `VM`, `ENGINES`, `GTT_SIZE`,
`PROTECTED_CONTENT`, `SSEU`, `PERSISTENCE`, `RINGSIZE` (only forwarded by the virtio-gpu native-context path, and rejected by the
current kernel), `NO_ERROR_CAPTURE`, `LOW_LATENCY`, `CONTEXT_IMAGE` (error-replay tooling).
Map types in use: WC, WB, FIXED, UC. Feature probes Mesa performs by calling rather than by parameter: `GEM_GET_TILING` (to detect
whether tiling ioctls exist; they do not on discrete parts), `GEM_USERPTR`, and bit-6 swizzle from `GEM_GET_TILING` before gen 8.
`MMAP_GTT_VERSION` >= 4 means `GEM_MMAP_OFFSET` exists, >= 5 that partial maps do. `GEM_SET_CACHING` is used only before DG2 and
without local memory.

xe: `DEVICE_QUERY` (config, engines, memory regions, GT list, hardware config, GT topology, engine cycles, uC firmware version, OA
units, PXP status, EU stall), `GEM_CREATE` (flags scanout, needs-visible-VRAM, no-compression; the PXP-type extension),
`GEM_MMAP_OFFSET`, `VM_CREATE` (always with the scratch-page flag; long-running mode for one debug path), `VM_DESTROY`, `VM_BIND`
(operations map, unmap, map-user-pointer, unmap-all; flags read-only, null, dumpable, check-PXP), `VM_GET_PROPERTY`,
`EXEC_QUEUE_CREATE` (properties priority, PXP type, hang-replay state, disable-state-cache-fix; the low-latency flag),
`EXEC_QUEUE_DESTROY`, `EXEC_QUEUE_GET_PROPERTY` (ban), `EXEC`, `MADVISE`, `OBSERVATION`. Synchronisation uses sync objects and
timeline sync objects with the signal flag; Mesa does not use `WAIT_USER_FENCE` or user-fence syncs.

Both interfaces also need the generic DRM sync-object ioctls (`SYNCOBJ_CREATE` to `SYNCOBJ_QUERY`, with wait-for-submit and
wait-for-available) and the dma-buf sync-file import/export ioctls. What anv and iris send at run time (anv's batch chaining, the object
lists and fence arrays they build, and the per-frame pattern of fences, sync objects and sync files) and the rules and error codes of
those generic ioctls are in [MemoryAndSubmission.MesaSubmission.md](MemoryAndSubmission.MesaSubmission.md).

## 18. Implementation checklist

1. Map BAR 0; classify the device (generation table in section 1); pick entry formats and submission mode from it.
2. Forcewake: implement domains with reference counts, the wake/release protocol with the gen 9 fallback, the per-platform range
   lookup, and the reset-time clear. Verify by reading `RING_HEAD` of every engine with and without it (must not read `0xffffffff`).
3. Decode stolen memory and GTT size; map the GSM; build the GGTT allocator with scratch, guard page, GuC exclusions and the
   mappable limit; keep a shadow of every entry for resume. Verify by mapping a page, writing through the aperture (where one exists)
   and reading it back from the page.
4. Gen 2 to 5: GTT enable sequence and chipset flush. Gen 8 and later: PAT table.
5. Fences (aperture platforms): allocation with least-recently-used stealing, the write order, and tiling validation.
6. PPGTT for the generation: gen 6/7 aliasing directory in the GGTT; gen 8 and later radix tables with scratch levels, 2 MiB and
   64 KiB mappings where required (64 KiB is mandatory for local memory on DG2), and the right PAT bits per level.
7. GPU reset for the generation, including the engine readiness handshake and the SFC rule.
8. Engine bring-up: status page, ring-buffer mode (gen 2 to 7) or execlist mode (gen 8 and later).
9. Gen 4 to 7: `MI_SET_CONTEXT` switching with the PPGTT reload. Gen 8 and later: context images from the layout tables, the golden
   context capture, descriptors, port submission, CSB processing, and (gen 12) the timestamp-restoring indirect batch.
10. Request framing with start and end breadcrumbs and the user interrupt; interrupt handling for user interrupts and context
    switches; request completion by comparing the status-page sequence number.
11. TLB invalidation on unbind, per generation.
12. Preemption and timeslicing (optional without the GuC), hang detection and per-engine reset with context repair.
13. RC6 and RPS, or the GuC equivalents. Verify RC6 by watching the residency counters advance while idle, and that forcewake still
    works afterwards.
14. The user interface: GEM objects, mmap offsets, VMs, contexts or exec queues, execbuffer with soft-pinning (and relocations for
    gen 2 to 11 user drivers) or VM-bind and exec, sync objects and fences, the queries and parameters listed in section 17. Add the
    generic sync-object ioctls and the dma-buf sync-file ioctls ([MemoryAndSubmission.MesaSubmission.md](MemoryAndSubmission.MesaSubmission.md)
    section 3, with its section 6 as the list of what anv and iris depend on). Verify with igt-gpu-tools `syncobj_*` and by comparing
    the per-frame ioctl trace of `vkcube` and `glxgears` with that companion's sections 4.5 and 5.3.
15. Suspend and resume: rewrite GGTT, PAT, fences, engine setup, RC6/RPS; context images persist.

## 19. Open gaps

No sequence in this document has been run on hardware; everything is from the reference drivers and the published documents.

### No public source

- Xe3p and later (graphics 35.x): only the places where the xe sources read for this document mention them (context image sizes,
  PAT tables, steering tables) are covered. No public PRM for Xe3p was found. To settle from the driver: read every
  `GRAPHICS_VER(xe) >= 35` branch in `drivers/gpu/drm/xe` and the Xe3p entries of `xe_pci.c`.
- Gen 2 reset (15.3): no driver ever reset i830/i845/i85x/i865 (current mainline, Linux 4.0, 4.14; Mesa-amber i915 and
  xf86-video-intel have nothing either; xf86-video-intel's `i810_reg.h` only names `D_STATE`), and no published document describes
  `DEBUG_RESET_I830` (`0x6070`, bits 7 full, 8 render, 9 display) or `D_STATE` bit 6 (`0x6104`). A driver can do what mainline does
  and report reset as unsupported on gen 2. Experiment if wanted: on an 830/845/855/865, hang the ring (a batch that jumps to
  itself), set bit 8 of `0x6070`, wait, clear it, and check whether `RING_HEAD` (`0x2034`) returns to 0 and the ring accepts new
  work; repeat with bit 7 and with `D_STATE` bit 6.

### Not needed by a driver

- Sandy Bridge `FORCEWAKE` mask half (6.2): whether `0xa18c` decodes bits 31:16 is in no source, but both the masked writes of
  current mainline and the plain writes of Linux 3.10 set and clear bit 0 either way, so a driver need not know.
- `MTL_STEER_SEMAPHORE` (6.7): whether a second read by the agent that already holds the lock returns 0 or 1 is not stated. The
  procedure of 6.7 never reads it while holding it.
- CSB wait detail on 12.50 and later (10.3.4, high dword bits 9:2): the gen 12 meaning is documented (DG1 PRM) and assumed to carry
  over; no driver decodes the field, and the submission logic does not depend on it.
- Gen 9 to 11 command-streamer prefetch across `MI_BATCH_BUFFER_START`
  ([MemoryAndSubmission.MesaSubmission.md](MemoryAndSubmission.MesaSubmission.md) 1.1): anv relies on the prefetch not following a
  jump into commands the GPU has just written, and says so only in a code comment; the Skylake and Kaby Lake PRMs (volumes 2a, 6 and
  7) say nothing about command prefetch across a batch jump. Only user-mode code that writes commands with the GPU depends on it; the
  kernel starts the first batch object and never patches one, so a kernel driver does not need the answer. Experiment if wanted: on a
  gen 9 part, have a batch store a new `MI_STORE_DATA_IMM` over a placeholder a few commands after a BBS that targets it, and check
  which value lands.

### Needs a hardware test

- Execlist submission queue depth (10.3.3): the LKF PRM documents eight elements; the drivers never use more than two. Experiment on
  gen 11 or later: load 3 to 8 distinct contexts, each writing its index to memory, and check that they run in order with one
  element-switch event each.

### Covered by other documents

- GuC-mediated paths (submission, SLPC, GuC RC6, TLB invalidation actions): [GuCHuC.md](GuCHuC.md); SR-IOV provisioning, relay and
  memory-based interrupt protocol: [GuCHuC.SrIov.md](GuCHuC.SrIov.md).
- MOCS tables (`intel_mocs.c`) are in the per-generation documents; Ironlake DRPS and render standby are in [Gen4Gen5.md](Gen4Gen5.md).

### Settled since the previous revision

- anv batch chaining and the per-frame fence and sync-object pattern of iris and anv (previously "not attempted"): now in
  [MemoryAndSubmission.MesaSubmission.md](MemoryAndSubmission.MesaSubmission.md), from `anv_batch_chain.c` and its i915 and xe
  backends, `iris_fence.c` and the iris backends, the Vulkan runtime and window-system code, and the kernel's `drm_syncobj.c` and
  `dma-buf.c`; every fact there was re-checked against those files (the one open point it leaves is listed under "Not needed by a
  driver" above).
- CSB location in the global status page: the DG1 PRM agrees with mainline (`0x10`, write index at `0x2f`); the LKF figures are
  explained in 10.3.4.
- `CSB_INTERRUPT_MASK` offset and bits (10.3.4), the gen 12 CSB wait-detail encoding (10.3.4), the `EXECLIST_CONTROL` and gen 11
  `EXECLIST_STATUS` layouts (10.3.3): LKF and DG1 PRMs.
- Gen 6/7 `MI_SEMAPHORE_MBOX` strict greater-than comparison (10.2.1): stated in the Sandy Bridge PRM.

Caveat of a generated companion: in [MemoryAndSubmission.Registers.md](MemoryAndSubmission.Registers.md) the sections from
`intel_gt_regs.h`, `i915_reg.h`, `intel-agp.h`, `intel_gtt.h` and `intel_lrc_reg.h` are topical subsets of those headers (every other
section has one row per definition), and a field row is attached to the nearest register above it in header order, which is not
always the register the field belongs to. Where this document states a field, this document governs.
