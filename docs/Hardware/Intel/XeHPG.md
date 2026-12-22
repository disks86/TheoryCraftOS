# Intel Xe-HPG and Xe-LPG graphics (DG2 / Arc Alchemist, ATS-M, Meteor Lake, Arrow Lake)

This document describes the graphics hardware of Intel graphics version 12.55 to 12.74 in enough detail to write a driver for it:
identification, bus resources, register access, initialization, memory management with local memory and flat CCS, command submission,
the compute engines, the ray tracing data structures, interrupts, power management, workarounds and firmware. Tables that are too long
for the main text are in companion files:

- [XeHPG.Registers.md](XeHPG.Registers.md): every register offset and bit field of the family.
- [XeHPG.Commands.md](XeHPG.Commands.md): MI, blitter, pipe-control and compute commands, bit by bit.
- [XeHPG.Commands3D.md](XeHPG.Commands3D.md): the 3D pipeline state commands.
- [XeHPG.CommandsVideo.md](XeHPG.CommandsVideo.md): the video engine commands.
- [XeHPG.Structures.md](XeHPG.Structures.md): indirect state structures, command-streamer-visible registers and enumerations.
- [XeHPG.Workarounds.md](XeHPG.Workarounds.md): the complete workaround tables with their conditions.

Parts that this family shares with older or newer Intel graphics are described once in the sibling documents and only the differences
are given here: [Gen12XeLP.md](Gen12XeLP.md) (Tiger Lake to Alder Lake, the direct predecessor), [Xe2Xe3.md](Xe2Xe3.md) (the
successors), [MemoryAndSubmission.md](MemoryAndSubmission.md) (GGTT, PPGTT, execlists, context images in general),
[GuCHuC.md](GuCHuC.md) (the GuC, HuC and GSC firmware interfaces), [DisplaySkylakeAndLater.md](DisplaySkylakeAndLater.md) (the display
engine), [ExecutionUnitIsa.md](ExecutionUnitIsa.md) (the shader instruction set), [Gen11IceLake.md](Gen11IceLake.md) and
[Gen9Skylake.md](Gen9Skylake.md) (older 3D pipeline state that is unchanged).

## 1. Scope and identification

### 1.1 Chips covered

| Platform | Marketing names | Graphics IP | Media IP | Type | Display |
|---|---|---|---|---|---|
| DG2-G10 | Arc A770, A750, A580, A770M, A730M, A550M | 12.55 (Xe_HPG) | 12.55 (Xe_HPM) | discrete, PCIe | yes |
| DG2-G11 | Arc A380, A310, A370M, A350M, Arc Pro A30M/A40/A50 | 12.55 | 12.55 | discrete | yes |
| DG2-G12 | Arc A570M, A530M, Arc Pro A60/A60M | 12.55 | 12.55 | discrete | yes |
| ATS-M150 | Data Center GPU Flex 170 (DG2-G10 silicon) | 12.55 | 12.55 | discrete, server | none |
| ATS-M75 | Data Center GPU Flex 140 (DG2-G11 silicon) | 12.55 | 12.55 | discrete, server | none |
| Meteor Lake | Core Ultra series 1 (U, H) | 12.70 or 12.71 (Xe_LPG) | 13.00 (Xe_LPM+) | integrated | yes |
| Arrow Lake | Core Ultra series 2 (U, H, S, HX) | 12.71 or 12.74 (Xe_LPG / Xe_LPG+) | 13.00 | integrated | yes |

All of them use vendor ID `0x8086` and PCI class `0x03` (display controller). The "graphics version" used throughout this document
is `major * 100 + release` (1255, 1270, 1271, 1274) for the render side and likewise for the media side (1255, 1300).

Architecture changes against version 12.0/12.1 ([Gen12XeLP.md](Gen12XeLP.md)), each described below:

- Dedicated compute command streamers (CCS0 to CCS3) next to the render command streamer; the old media-pipeline commands
  (`MEDIA_VFE_STATE`, `GPGPU_WALKER` and so on) are replaced by `CFE_STATE` and `COMPUTE_WALKER`.
- Hardware ray tracing (BVH traversal, bindless thread dispatch) and mesh/task shading.
- Local memory (device memory behind BAR 2) on the discrete parts, with a 64 KiB page requirement.
- Flat CCS on DG2/ATS-M: compression control data at a fixed 1/256 ratio in a reserved part of local memory, with no translation
  table. Meteor Lake and Arrow Lake keep a translation table ("aux map"), but with 1 MiB granularity.
- Tile4 and Tile64 surface tilings replace Y, Yf and Ys tiling.
- Many GT registers became multicast/replicated (MCR) and need explicit steering.
- Meteor Lake and later split the device into a primary GT (render, copy, compute) and a standalone media GT (video engines, GSC
  engine, its own GuC, its own forcewake and reset) whose GT registers sit at an offset of `0x380000`.
- A hardware identification register (GMD_ID) from version 12.70 on.

### 1.2 PCI device IDs

Sources: `include/drm/intel/pciids.h` (Linux), `include/pci_ids/iris_pci_ids.h` (Mesa).

| Device ID | Platform | Name |
|---|---|---|
| `0x5690` | DG2-G10 | Arc A770M |
| `0x5691` | DG2-G10 | Arc A730M |
| `0x5692` | DG2-G10 | Arc A550M |
| `0x56A0` | DG2-G10 | Arc A770 |
| `0x56A1` | DG2-G10 | Arc A750 |
| `0x56A2` | DG2-G10 | Arc A580 |
| `0x56BE` | DG2-G10 | Arc A750E |
| `0x56BF` | DG2-G10 | Arc A580E |
| `0x5693` | DG2-G11 | Arc A370M |
| `0x5694` | DG2-G11 | Arc A350M |
| `0x5695` | DG2-G11 | (unnamed) |
| `0x56A5` | DG2-G11 | Arc A380 |
| `0x56A6` | DG2-G11 | Arc A310 |
| `0x56B0` | DG2-G11 | Arc Pro A30M |
| `0x56B1` | DG2-G11 | Arc Pro A40 / A50 |
| `0x56BA` | DG2-G11 | Arc A380E |
| `0x56BB` | DG2-G11 | Arc A310E |
| `0x56BC` | DG2-G11 | Arc A370E |
| `0x56BD` | DG2-G11 | Arc A350E |
| `0x5696` | DG2-G12 | Arc A570M |
| `0x5697` | DG2-G12 | Arc A530M |
| `0x56A3` | DG2-G12 | (unnamed) |
| `0x56A4` | DG2-G12 | (unnamed) |
| `0x56B2` | DG2-G12 | Arc Pro A60M |
| `0x56B3` | DG2-G12 | Arc Pro A60 |
| `0x56C0` | ATS-M150 | Data Center GPU Flex 170 |
| `0x56C2` | ATS-M150 | Data Center GPU Flex 170V |
| `0x56C1` | ATS-M75 | Data Center GPU Flex 140 |
| `0x7D40` | Meteor Lake U | integrated |
| `0x7D45` | Meteor Lake U | integrated |
| `0x7D55` | Meteor Lake H | Arc graphics |
| `0x7D60` | Meteor Lake | integrated |
| `0x7DD5` | Meteor Lake H | integrated |
| `0x7D41` | Arrow Lake U | integrated |
| `0x7D51` | Arrow Lake H | integrated |
| `0x7DD1` | Arrow Lake H | integrated |
| `0x7D67` | Arrow Lake S | integrated |
| `0xB640` | Arrow Lake S | integrated |

Mesa groups `0x7D40`, `0x7D45`, `0x7D60` as "MTL-U", `0x7D55`, `0x7DD5` as "MTL-H", `0x7D41`, `0x7D67`, `0xB640` as "ARL-U" and
`0x7D51`, `0x7DD1` as "ARL-H"; the workaround tables use these group names.

### 1.3 Revision and stepping

DG2 and ATS-M have no GMD_ID register. The stepping comes from the PCI revision ID (`drivers/gpu/drm/xe/xe_step.c`,
`drivers/gpu/drm/i915/intel_step.c`):

| Subplatform | Revision ID to stepping |
|---|---|
| G10 | 0 = A0, 1 = A1, 4 = B0, 8 = C0 |
| G11 | 0 = A0, 4 = B0, 5 = B1 |
| G12 | 0 = A0, 1 = A1 |

A revision that is not in the table takes the stepping of the next higher listed revision; one above the last entry is treated as a
future stepping (all workarounds that end at a listed stepping are off).

Meteor Lake and Arrow Lake identify the IP with the GMD_ID register at offset `0xd8c` (primary GT) and `0x380d8c` (media GT), readable
without forcewake:

| Bits | Field |
|---|---|
| 31:22 | Architecture (12 for Xe_LPG, 13 for Xe_LPM+) |
| 21:14 | Release (70, 71, 74 / 0) |
| 13:6 | Sub-IP flags (reserved) |
| 5:0 | Revision |

Version = architecture * 100 + release. The stepping follows from the revision field: major stepping = revision / 4 (0 = A, 1 = B,
...), minor = revision mod 4, so 0 = A0, 1 = A1, 4 = B0, 8 = C0.

### 1.4 Feature summary

| Feature | DG2 / ATS-M | Meteor Lake / Arrow Lake |
|---|---|---|
| Engines, primary GT | RCS0, BCS0, CCS0-3 (i915 exposes only CCS0, see 10.6) | RCS0, BCS0, CCS0 |
| Engines, media | VCS0-7, VECS0-3 possible; fuses select (DG2 ships VCS0, VCS2, VECS0, VECS1) | media GT: VCS0, VCS2, VECS0, GSCCS0 |
| Local memory | yes (BAR 2) | no; stolen memory reached through BAR 2 |
| Compression control | flat CCS | aux-map CCS, 1 MiB granularity |
| LLC shared with CPU | no | no |
| PPGTT | 48 bit, 4 level | 48 bit, 4 level |
| DMA address width | 46 bits | 46 bits |
| GTT page sizes | 4K, 64K, 2M, 1G (local memory needs 64K minimum) | 4K, 64K, 2M, 1G |
| PAT entries usable | 4 (index 0-3) | 5 (index 0-4) |
| MOCS entries | 63 (LNCF only) | 16 (global and LNCF) |
| GuC | required for submission in practice; one GuC | one GuC per GT (two) |
| HuC authentication | by GSC (through MEI/HECI on DG2) | by GSC through the GSC engine |
| GSC firmware loaded by driver | no (on flash) | yes, on the media GT |
| TLB invalidation | per-engine registers (MCR) or GuC | GuC (registers also present) |
| SR-IOV | ATS-M only | no (in these drivers) |
| Ray tracing, mesh shading | yes | yes |
| 64-bit float in shaders | no | through the math pipe |
| Threads per EU / EUs per DSS | 8 / 16 | 8 / 16 |

Limits used by Mesa (`src/intel/dev/intel_device_info.c`): maximum threads VS 546, HS 336, DS 546, GS 336, 64 pixel-shader threads per
pixel-shader dispatcher, 112 compute threads per dual subslice (DSS); URB size 768 KiB (used only when hwconfig gives none), minimum
URB entries VS 64, DS 34, GS 2; maximum URB entries VS 3832, HS 1548, DS 3576, GS 1548, task 1548, mesh 1548. Command-streamer prefetch
past the end of a batch: 1024 bytes on DG2; on Meteor Lake/Arrow Lake 2048 bytes for render, 1024 for compute, 512 for the others
(a batch buffer must be followed by that much mapped memory). The real slice/DSS/EU topology is read from fuses (section 7.5) and
from the hwconfig table (section 8.4).

## 2. Sources

Linux kernel (`drivers/gpu/drm/`, commit 21eda3ea, 7.4-rc7):

- `xe/xe_pci.c`, `xe/xe_step.c`, `include/drm/intel/pciids.h`: device tables, descriptors, steppings.
- `xe/regs/xe_regs.h`, `xe_gt_regs.h`, `xe_engine_regs.h`, `xe_irq_regs.h`, `xe_gtt_defs.h`, `xe_lrc_layout.h`, `xe_guc_regs.h`,
  `xe_gsc_regs.h`, `xe_mchbar_regs.h`, `xe_oa_regs.h`, `xe_pxp_regs.h`: registers and layouts (source of
  [XeHPG.Registers.md](XeHPG.Registers.md)).
- `xe/xe_mmio.c`, `xe/xe_force_wake.c`, `xe/xe_gt_mcr.c`: register access, forcewake, MCR steering.
- `xe/xe_vram.c`, `xe/xe_ttm_stolen_mgr.c`, `xe/xe_ggtt.c`, `xe/xe_pt.c`, `xe/xe_vm.c`, `xe/xe_pat.c`, `xe/xe_mocs.c`,
  `xe/xe_migrate.c`, `xe/xe_ttm_vram_mgr.c`, `xe/instructions/xe_gpu_commands.h`: memory regions, page tables, PAT, MOCS,
  local-memory allocation, flat-CCS copy.
- `xe/xe_gt.c`, `xe/xe_hw_engine.c`, `xe/xe_gt_topology.c`, `xe/xe_gt_ccs_mode.c`, `xe/xe_gt_clock.c`, `xe/xe_gt_idle.c`,
  `xe/xe_guc_rc.c`, `xe/xe_device.c`, `xe/xe_pcode.c`, `xe/xe_pcode_api.h`: initialization, engines, topology, power.
- `xe/xe_lrc.c`, `xe/xe_ring_ops.c`, `xe/xe_execlist.c`: context image, ring command sequences, execlist port.
- `xe/xe_irq.c`, `xe/xe_hw_error.c`, `xe/regs/xe_hw_error_regs.h`: interrupts and hardware-error reporting.
- `xe/xe_pm.c`, `xe/xe_guc_pc.c`: suspend/resume order, residency counters.
- `xe/xe_wa.c`, `xe/xe_wa_oob.rules`, `xe/xe_device_wa_oob.rules`, `xe/xe_tuning.c`, `xe/xe_reg_whitelist.c`: workarounds and tunings.
- `xe/xe_uc_fw.c`, `xe/xe_wopcm.c`, `i915/gt/uc/intel_uc_fw.c`: firmware names and WOPCM.
- `i915/i915_pci.c`, `i915/gt/intel_workarounds.c`, `i915/gt/intel_lrc.c`, `i915/gt/gen8_engine_cs.c`, `i915/gt/intel_reset.c`,
  `i915/gt/intel_tlb.c`, `i915/gt/intel_engine_cs.c`, `i915/gt/intel_migrate.c`, `i915/gt/gen8_ppgtt.c`, `i915/gt/intel_gtt.h`,
  `i915/gt/intel_region_lmem.c`, `i915/gt/intel_ggtt.c`, `i915/gt/intel_gt_regs.h`, `i915/gt/intel_engine_regs.h`: the i915 view
  of the same hardware (i915 is the default Linux driver for all of these chips; xe binds only when forced).
- `include/uapi/drm/xe_drm.h`, `include/uapi/drm/i915_drm.h`: user interfaces.

Mesa (`src/intel/`, commit 3a97c266, 27.0.0-devel):

- `genxml/gen125.xml`, `genxml/gen125_rt.xml` (and the files they import): command and structure layouts (source of the command and
  structure companions).
- `dev/intel_device_info.c`, `dev/intel_hwconfig.c`, `dev/intel_hwconfig_types.h`, `dev/mesa_defs.json`: device limits, hwconfig
  keys, user-space workaround list.
- `isl/isl.c`, `isl/isl_surface_state.c`, `isl/isl_format.c`: Tile4/Tile64, surface state rules.
- `common/intel_aux_map.c`: aux translation table of Meteor Lake.
- `vulkan/genX_init_state.c`, `genX_cmd_buffer.c`, `genX_cmd_compute.c`, `genX_cmd_draw.c`, `genX_gfx_state.c`, `genX_shader.c`,
  `anv_allocator.c`, `anv_blorp.c`: how the state is programmed.
- `vulkan/bvh/anv_bvh_defines.h`, `vulkan/bvh/encode.h`, `vulkan/bvh/encode.comp`, `compiler/brw/brw_rt.h`: ray tracing structures.
- `compiler/brw/brw_nir_rt_builder.h`, `brw_nir_rt.h`, `brw_nir_lower_shader_calls.c`, `brw_lower_logical_sends.cpp`, `brw_eu.h`,
  `brw_thread_payload.cpp`, `vulkan/genX_cmd_compute.c`, `vulkan/genX_acceleration_structure.c`: ray and hit records, stack
  addressing, trace-ray and bindless-dispatch messages.
- `genxml/xe2.xml`: only to cross-check the `3DSTATE_BTD` buffer size codes.
- `vulkan/anv_genX.h` (`anv_get_btd_dispatch_timeout_counter`), `vulkan/anv_physical_device.c`, `vulkan/anv_drirc_gen.py`: the
  `3DSTATE_BTD` dispatch timeout encoding; `compiler/brw/brw_nir_rt_builder.h`: MemHit field comment.
- `vulkan/genX_cmd_video.c`, `genX_cmd_video_enc.c`: the Vulkan video path (compared in
  [XeHPG.VideoProgramming.md](XeHPG.VideoProgramming.md) section 10); `compiler/brw/brw_lower_logical_sends.cpp`,
  `brw_from_nir.cpp`, `brw_to_binary.cpp`, `brw_workaround.cpp`, `gallium/drivers/iris/iris_state.c`: compiler and driver
  workaround use sites.

Linux, additional files used for sections 4.2, 8.3, 13.2-13.4, 14, 15:

- `xe/xe_guc.c`, `xe/xe_guc_fwif.h`, `xe/abi/guc_klvs_abi.h`, `xe/xe_guc_ads.c`, `xe/abi/guc_actions_slpc_abi.h`: GuC flags, KLVs,
  SLPC.
- `xe/xe_oa.c`, `xe/regs/xe_oa_regs.h`: observation architecture.
- `xe/xe_pxp.c`, `xe/xe_pxp_submit.c`, `xe/regs/xe_pxp_regs.h`, `xe/abi/gsc_pxp_commands_abi.h`, `i915/pxp/intel_pxp.c`: protected
  content.
- `xe/xe_sriov.c`, `xe/xe_lmtt.c`, `xe/xe_lmtt_2l.c`, `xe/xe_ggtt.c`, `xe/xe_pci_sriov.c`, `xe/regs/xe_bars.h`: SR-IOV.
- `xe/xe_hwmon.c`, `i915/i915_hwmon.c`: hardware monitoring. `xe/xe_i2c.c`, `xe/xe_irq.c`, `xe/xe_device.h`: interrupts, MSI-X.
- `i915/i915_driver.c`, `i915/gem/i915_gem_pm.c`, `i915/gt/intel_llc.c`, `i915/gt/intel_gt_irq.c`,
  `i915/display/intel_display_device.c`: i915 suspend order, min-frequency table, GuC interrupts, display versions.

Other repositories (each fact taken from them names its file where it is used):

- igt-gpu-tools (freedesktop.org, commit fdd72b2): `lib/intel_blt.c`, `include/intel_gpu_commands.h`: full layouts of `XY_CTRL_SURF_COPY_BLT`
  and `XY_FAST_COPY_BLT` (9.7).
- mesa-amber (commit 027ccc8): `src/mesa/drivers/dri/i965/brw_defines.h`: fast-copy tiling and colour-depth codes, cross-check.
- Intel compute runtime (intel/compute-runtime, commit ac13f10):
  `shared/source/generated/xe_hpg_core/hw_cmds_generated_xe_hpg_core.inl`: `3DSTATE_BTD` for version 12.55 (11.5).
- Intel Graphics Compiler (intel/intel-graphics-compiler, commit c196c98): `IGC/AdaptorCommon/RayTracing/RTStackFormat.h`,
  `IGC/BiFModule/Languages/OpenCL/Raytracing/IBiF_intel_rt_struct_defs.h`: ray tracing memory structures and trace controls (11.5);
  `IGC/BiFModule/Languages/OpenCL/Raytracing/IBiF_intel_rt_production.cl`: use of the "instance" trace control (11.5).
- Intel media driver (intel/media-driver, commit b8a5644): video aux-table registers (9.9) and everything in
  [XeHPG.VideoProgramming.md](XeHPG.VideoProgramming.md) and [XeHPG.CommandsVebox.md](XeHPG.CommandsVebox.md).

## 3. Hardware overview

### 3.1 Blocks

- **GT (graphics technology) core.** Slices of dual subslices (DSS). A DSS holds up to 16 execution units (EUs, 8 threads each), a
  sampler, a data port (the "LSC", load/store cache, on this family), and a ray tracing unit. Fixed-function 3D pipeline (vertex fetch,
  VS, HS, TE, DS, GS, stream out, clip, setup, tile-based immediate-mode rasterizer "TBIMR", pixel pipeline) plus mesh/task dispatch.
  L3 cache made of banks; the node configuration is fused.
- **Command streamers (engines).** Each has a ring buffer, a logical ring context (LRC), an execlist submission port and a block of
  per-engine registers at a fixed MMIO base. Render (RCS), copy/blitter (BCS), compute (CCS0-3), video decode (VCS), video enhancement
  (VECS) and, on the media GT of Meteor Lake, the GSC command streamer (GSCCS), which carries messages to the security controller.
- **GAM (graphics address manager).** Walks the GGTT and the per-process page tables, holds the TLBs, PAT and MOCS tables, and the
  flat-CCS base.
- **GuC, HuC, GSC.** Microcontrollers: GuC schedules contexts and controls power (RC6, frequency), HuC assists video codecs, GSC is the
  security controller (firmware authentication, content protection). See [GuCHuC.md](GuCHuC.md).
- **Local memory (discrete parts).** Dedicated GDDR memory, visible to the CPU through BAR 2. Its top holds, in this order towards the
  end: the flat-CCS store, the GGTT backing store (GSM), stolen memory (DSM) and firmware-reserved space (WOPCM).
- **SoC / "GU" glue.** Reset, function-level reset and tile configuration registers at `0x101000` and `0x108000`.
- **Display engine.** Separate IP block (not on ATS-M); see section 12.

### 3.2 Data flow

User space builds batch buffers and state in buffer objects, binds them into a per-process address space (PPGTT), and asks the kernel
to run a batch on an engine with a context. The kernel driver writes a short command sequence into the context's ring
(section 10.4), and either hands the context to the GuC (normal) or writes the context descriptor to the engine's execlist port
(section 10.3). The engine restores the context image, runs the ring, which chains into the batch, and raises a user interrupt when the
kernel's sequence number has been written to memory.

### 3.3 Two GTs on Meteor Lake and Arrow Lake

The primary GT and the media GT are separate reset, power and firmware domains inside one PCI function:

| | Primary GT | Media GT |
|---|---|---|
| GT register offset | 0 | `0x380000` for registers below `0x40000` |
| Engines | RCS0, BCS0, CCS0 | VCS0, VCS2, VECS0, GSCCS0 |
| GuC | own instance | own instance |
| Forcewake domains | GT, RENDER | GT, VDBOX0, VDBOX2, VEBOX0, GSC |
| GMD_ID | `0xd8c` | `0x380d8c` |
| MCR registers | many (table in 6.3) | only the OA "OADDRM" ranges; the rest are plain registers |

They share the GGTT, the interrupt registers, stolen memory and the PCI BARs. DG2 has a single GT that contains the media engines.

## 4. Bus resources

### 4.1 PCI BARs

| BAR | Name | Contents |
|---|---|---|
| 0 (64-bit) | GTTMMADR | 16 MiB or more. Bytes 0 to 4 MiB: registers. 4 to 8 MiB: reserved. From 8 MiB: the GGTT page-table entries (8 MiB of 64-bit PTEs for a 4 GiB GGTT). On Meteor Lake the media GT register window is at `0x380000` inside the register part. |
| 2 (64-bit, prefetchable) | LMEMBAR | DG2/ATS-M: local memory (may be smaller than the memory, "small BAR"). Meteor Lake/Arrow Lake: window whose first 8 MiB is unused and where stolen memory starts at offset 8 MiB. |
| VF BAR 2 (ATS-M SR-IOV) | VF LMEM | local memory of a virtual function (the kernel names this resource index 9) |

Map BAR 0 uncached for registers and write-combined or uncached for the GGTT part; map BAR 2 write-combined.

No I/O ports are needed. Legacy VGA resources exist only where a display engine exists.

### 4.2 Interrupt

One interrupt vector through MSI. All sources are funnelled through the registers at `0x190000` (section 14).

How the drivers choose: i915 enables MSI (`pci_enable_msi`, `i915_driver.c`) and never MSI-X. xe asks the PCI core for the MSI-X
vector count; if the function has no MSI-X capability (PCI capability ID `0x11`) it allocates one MSI vector, otherwise it
allocates all MSI-X vectors and then delivers engine interrupts as memory-based interrupts (a status page in memory written by
the hardware, available from graphics version 12.50) instead of through the registers of section 14 (`xe_irq.c`
`xe_irq_msix_init` and `xe_irq_install`, `xe_device.h` `xe_device_uses_memirq`). Nothing in either kernel says whether DG2, ATS-M
or Meteor Lake expose MSI-X on the physical function, so a driver must read the capability list and support both paths, or use MSI
only (which works on every part of the family). Settling it on hardware is listed in section 19.

### 4.3 Power wells and clocks at the bus level

- The device must be in D0 with memory decoding and bus mastering enabled before any register access.
- Registers in the GT are behind forcewake domains (section 6.2); reading them with the domain asleep returns zero or stale data.
- The discrete parts run their own boot firmware; the driver must wait for it before using the device (section 7.1, steps 3 and 4).

### 4.4 DMA

DMA addresses are limited to 46 bits. Local memory is addressed in page-table entries by its offset inside the device's local memory
(a "device address", flagged by a bit in the PTE), not by a CPU physical address. With an IOMMU the system-memory addresses in PTEs are
IOVAs.

## 5. Register reference

The complete list is in [XeHPG.Registers.md](XeHPG.Registers.md). This section gives the map and the registers every driver needs;
the registers of a particular procedure are repeated next to that procedure.

Register kinds:

- **Plain**: read and write 32 bits at BAR 0 + offset.
- **Masked**: bits 31:16 are a per-bit write enable for bits 15:0. To set bit n write `(1 << (n + 16)) | (1 << n)`, to clear it write
  `1 << (n + 16)`. To set a field, put the field mask in the upper half and the value in the lower half.
- **MCR** (multicast/replicated): one offset, several hardware instances; see 6.3.
- **Write-1-to-clear** status bits where noted.

### 5.1 Register map

| Range | Contents |
|---|---|
| `0x00b00-0x00fff` | forcewake acknowledge, MCR selectors (`0xfd0-0xfe0`), GMD_ID (`0xd8c`) |
| `0x02000-0x02fff` | render engine (RCS0) block |
| `0x04000-0x04aff` | GAM: global MOCS (`0x4000`), aux-table invalidate, PAT (`0x47fc-0x4848`), flat-CCS base (`0x4910`) |
| `0x05200-0x08fff` | fixed-function and slice chicken registers, mostly MCR |
| `0x09000-0x097ff` | fuses (`0x9114-0x9144`), GDRST (`0x941c`), clock gating |
| `0x0a000-0x0afff` | RC6, RPS, forcewake requests, power gating |
| `0x0b000-0x0b3ff` | LNCF MOCS (`0xb020`), L3 configuration (MCR) |
| `0x0c000-0x0cfff` | GuC (`0xc000`), GAM fault and TLB registers (`0xce00-0xcfff`) |
| `0x0d000-0x0dfff` | timestamps, RPM config (`0xd00`), slice registers |
| `0x0e000-0x0e8ff` | row/sampler/data-port chicken registers (MCR) |
| `0x14800` | RCU_MODE, CCS_MODE (compute engine control) |
| `0x1a000`, `0x1c000`, `0x1e000`, `0x26000` | compute engines CCS0 to CCS3 |
| `0x22000` | copy engine BCS0 |
| `0x101000-0x1083ff` | GU control (FLR, local-memory init), tile configuration, stolen memory bases |
| `0x11a000` | GSC engine (Meteor Lake; the HECI registers of the GSC are at `0x116000`) |
| `0x138000-0x138fff` | pcode mailbox, frequency capability |
| `0x190000-0x1901ff` | interrupt registers |
| `0x1c0000-0x1fffff` | video engines |
| `0x380000-0x3bffff` | Meteor Lake/Arrow Lake media GT copy of `0x0-0x3ffff` |

### 5.2 Engine register blocks

MMIO base of each engine:

| Engine | Base | Engine | Base |
|---|---|---|---|
| RCS0 | `0x02000` | VCS0 | `0x1c0000` |
| BCS0 | `0x22000` | VCS1 | `0x1c4000` |
| CCS0 | `0x1a000` | VCS2 | `0x1d0000` |
| CCS1 | `0x1c000` | VCS3 | `0x1d4000` |
| CCS2 | `0x1e000` | VCS4 | `0x1e0000` |
| CCS3 | `0x26000` | VCS5 | `0x1e4000` |
| GSCCS0 | `0x11a000` | VCS6 | `0x1f0000` |
| VECS0 | `0x1c8000` | VCS7 | `0x1f4000` |
| VECS1 | `0x1d8000` | VECS2 | `0x1e8000` |
| VECS3 | `0x1f8000` | | |

Registers inside a block (offset from the base; all 32 bit):

| Offset | Name | Use |
|---|---|---|
| `0x30` | RING_TAIL | bits 20:3: tail offset in the ring |
| `0x34` | RING_HEAD | bits 20:2: head offset |
| `0x38` / `0x48` | RING_START / upper half | GGTT address of the ring |
| `0x3c` | RING_CTL | bits 20:12: ring size minus one page; bit 0: ring valid |
| `0x50` | RING_PSMI_CTL (masked) | bit 0 idle message disable, bit 7 wait-for-event power-down disable, bit 12 RC semaphore idle message disable |
| `0x54` | RING_PWRCTX_MAXCNT | bits 19:0: idle wait time |
| `0x68`, `0x6c` | RING_IPEHR, RING_INSTDONE | error state |
| `0x74` / `0x5c` | RING_ACTHD / upper half | address being executed |
| `0x80` | RING_HWS_PGA | GGTT address of the engine's 4 KiB hardware status page |
| `0x8c` | ENGINE_ID | bits 9:4 instance, bits 2:0 class (read by the context workaround batch) |
| `0x98` | RING_HWSTAM | status-page write mask; write `0xffffffff` |
| `0x9c` | RING_MI_MODE (masked) | bit 8 stop ring, bit 9 ring idle (bit positions from i915) |
| `0xa8` | RING_IMR | interrupt mask of the engine (legacy path; see 14) |
| `0xb0`, `0xb4`, `0xb8` | RING_EIR, RING_EMR, RING_ESR | error identity, mask, status |
| `0xc0` | INSTPM (masked) | bit 13 semaphore poll enable |
| `0xc4` | RING_CMD_CCTL (masked) | bits 13:8 MOCS index forced for command-buffer writes, bits 6:1 for reads |
| `0xcc` | CS_MMIO_GROUP_INSTANCE_SELECT | bit 30 selective read addressing, bits 29:23 group, bits 22:16 instance: steering used by MI_LOAD_REGISTER_REG reads of MCR registers inside a batch |
| `0xd0` | RING_RESET_CTL (masked) | bit 0 request reset, bit 1 ready to reset, bit 2 catastrophic error |
| `0xd8` | CS_DEBUG_MODE2 (masked) | bit 6 instruction/state cache invalidate |
| `0xe0` | FF_SLICE_CS_CHICKEN1 (masked) | bit 14 per-context preemption control |
| `0xec` | CS_DEBUG_MODE1 (masked) | bit 1 FF DOP clock gate disable, bit 0 replay mode granularity |
| `0x140` / `0x168` | RING_BBADDR / upper half | batch address being executed |
| `0x1d0` | ECOSKPD (masked) | copy engine: bits 12:11 blitter scheduling mode (1 = round robin) |
| `0x204` | BLIT_CCTL | copy engine: bits 14:9 destination MOCS, bits 6:1 source MOCS |
| `0x234`, `0x238` | RING_EXECLIST_STATUS low, high | current execlist status; low bit 7 = busy (xe treats it as "port still active") |
| `0x240` | RING_CURRENT_LRCA | context being run |
| `0x244` | RING_CONTEXT_CONTROL (masked) | bit 0 engine context restore inhibit, bit 3 inhibit synchronous context switch, bit 4 indirect ring state enable, bit 7 run alone, bit 8 OA context enable, bit 10 PXP enable |
| `0x29c` | GFX_MODE (masked) | bit 3 disable legacy (ring) mode: must be set; bit 13 MSI-X (later families) |
| `0x358`, `0x35c` | RING_TIMESTAMP low, high | engine timestamp |
| `0x3a8`, `0x3ac` | RING_CTX_TIMESTAMP low, high | run time of the current context in timestamp ticks (the high half exists on later families) |
| `0x4d0 + 4*i`, i = 0..11 | RING_FORCE_TO_NONPRIV | whitelist slots: bits 25:2 register offset / 4, bits 29:28 access (0 read-write, 1 read only, 2 write only, 3 invalid), bit 30 deny, bits 1:0 range (0 = 1 register, 1 = 4, 2 = 16, 3 = 64) |
| `0x510`, `0x514` | RING_EXECLIST_SQ_CONTENTS low, high | execlist submit queue element 0 (context descriptor) |
| `0x550` | RING_EXECLIST_CONTROL | bit 0: load the submit queue |
| `0x580` | CS_CHICKEN1 (masked) | bit 0 3D object-level preemption disable (inoperative, see Wa_14015141709), bits 2:1 GPGPU preemption level: 0 mid-thread, 1 thread group, 2 command |
| `0x600 + 8*n`, n = 0..15 | CS_GPR(n) low, `+4` high | general purpose registers for MI_MATH |
| `0x3f08-0x3f1c` | VDBOX_CGCTL3Fxx | video decode clock gating |

(In the generated register list the two `CMD_CCTL_*_OVERRIDE` field rows appear under `CS_MMIO_GROUP_INSTANCE_SELECT` because of the
order of the source header; they belong to `RING_CMD_CCTL`.)

### 5.3 Global registers used by the procedures below

| Offset | Name | Fields |
|---|---|---|
| `0x0d8c` | GMD_ID | 1.3 |
| `0x0fd0` | STEER_SEMAPHORE | Meteor Lake: bit 0 reads 1 when the MCR lock was acquired by this read; write 1 to release. DG2: implicit-steering selector for the range `0xb00-0xbff` and others (6.3) |
| `0x0fd4` | MTL_MCR_SELECTOR | bits 12:8 group, bits 3:0 instance, bit 31 multicast |
| `0x0fd8` | SF_MCR_SELECTOR | DG2 implicit steering of the SF ranges |
| `0x0fdc` | MCR_SELECTOR | DG2: bit 31 multicast, bits 30:27 slice (group), bits 26:24 subslice (instance) |
| `0x0fe0` | GAM_MCR_SELECTOR | DG2 implicit steering of the GAM ranges |
| `0x4910` | XEHP_FLAT_CCS_BASE_ADDR (MCR) | bits 31:8: flat-CCS base in 64 KiB units |
| `0x9114` | XEHP_FUSE4 | bits 6:4 L3 exclusion field ("GT_L3_EXC") on Meteor Lake/Arrow Lake (other bits belong to later families) |
| `0x9118` | MIRROR_FUSE3 | bits 3:0 MEML3_EN (enabled L3 nodes / memory slices) |
| `0x9134` | XELP_EU_ENABLE | 12.5+: bits 7:0, each bit enables a pair of EUs in every DSS |
| `0x913c` | geometry DSS enable | one bit per DSS |
| `0x9140` | GT_VEBOX_VDBOX_DISABLE | on this family the bits are enables: 7:0 VCS0-7, 19:16 VECS0-3 |
| `0x9144` | compute DSS enable | one bit per DSS |
| `0x941c` | GDRST | reset domains, 15.4 |
| `0xa188` | FORCEWAKE_GT | 6.2 |
| `0x14800` | RCU_MODE (masked) | bit 0 CCS enable, bit 1 fixed-slice CCS mode |
| `0x14804` | CCS_MODE | 3 bits per compute slice: engine index that owns the slice, 7 = unassigned |
| `0x10100c` | GU_CNTL_PROTECTED | bit 31 driver-initiated FLR disabled |
| `0x101010` | GU_CNTL | bit 7 LMEM_INIT (local memory trained and ready), bit 31 DRIVERFLR (write 1 to start a driver FLR) |
| `0x101018` | GU_DEBUG | bit 31 DRIVERFLR_STATUS (write 1 to clear) |
| `0x101800` | XEHP_MTCFG_ADDR | bits 15:8 tile count minus one (always 0 on this family) |
| `0x108040` | GGC | bits 15:8 GMS (stolen size code), bits 7:6 GGMS (GGTT size code, 3 = 8 MiB) |
| `0x1080c0` | DSMBASE (64 bit) | bits 63:20 base of stolen memory |
| `0x108100` | GSMBASE (64 bit) | base of the GGTT backing store |
| `0x1082c0` | STOLEN_RESERVED (64 bit) | bits 9:7 WOPCM size code |
| `0x1083a0 + 4*i` | SG_TILE_ADDR_RANGE(i) | bits 17:8 tile size in GiB, bits 7:1 tile offset in GiB |
| `0x138124` | PCODE_MAILBOX | 15.5 |
| `0x190008` and up | interrupts | section 14 |

## 6. Access patterns

### 6.1 Plain MMIO

32-bit little-endian reads and writes at BAR 0 + offset. For the media GT of Meteor Lake/Arrow Lake add `0x380000` when the offset is
below `0x40000`. 64-bit registers are read as two halves; for counters that can carry, read high, low, high and retry until both high
reads agree.

### 6.2 Forcewake

Each domain has a request register and an acknowledge register. Both use the masked format; the driver uses bit 0 ("kernel" requester).

| Domain | Request | Acknowledge | Engines / registers behind it |
|---|---|---|---|
| GT | `0xa188` | DG2: `0x130044`; Meteor Lake: `0xdfc` | GAM, MOCS, GuC, GDRST, BCS0 |
| RENDER | `0xa278` | `0xd84` | RCS0, CCS0-3, 3D and compute state registers |
| VDBOX n (n = 0..7) | `0xa540 + 4n` | `0xd50 + 4n` | VCSn |
| VEBOX n (n = 0..3) | `0xa560 + 4n` | `0xd70 + 4n` | VECSn |
| GSC | `0xa618` | `0xdf8` | GSCCS0 (Meteor Lake media GT) |

On Meteor Lake the media GT's domains use the same offsets plus `0x380000` (GT, VDBOX0, VDBOX2, VEBOX0, GSC); the primary GT has GT and
RENDER only.

To wake a domain:

1. Write `0x00010001` (mask bit 16, value bit 0) to the request register.
2. Poll the acknowledge register until bit 0 is 1; allow 50 ms.

To release: write `0x00010000` and poll until acknowledge bit 0 is 0. Keep a reference count per domain; wake before the first access
and release after the last. Before the first use after boot or reset, write `0xffff0000` (all requester bits cleared) to every request
register so that stale requests are dropped (the value is the one i915 uses; xe only clears its own bit).

### 6.3 Multicast/replicated (MCR) registers

An MCR register exists once per hardware unit (per slice, per DSS, per L3 bank...). A write normally goes to all instances
(multicast). A read returns one instance, chosen by a steering selector; an instance that is fused off or powered down ("terminated")
reads as zero, so the driver must steer reads to a live instance.

**Register ranges and their replication type, DG2 / ATS-M** (`xe_gt_mcr.c`):

| Type | Ranges |
|---|---|
| L3BANK | `0x8c80-0x8cff`, `0xb100-0xb3ff` |
| MSLICE | `0xdd00-0xddff`, `0xe900-0xffff` |
| LNCF | `0xb000-0xb0ff`, `0xd880-0xd8ff` |
| DSS | `0x5200-0x52ff`, `0x5400-0x7fff`, `0x8140-0x815f`, `0x8d00-0x8dff`, `0x94d0-0x955f`, `0x9680-0x96ff`, `0xd800-0xd87f`, `0xdc00-0xdcff`, `0xde80-0xe8ff`, `0x17000-0x17fff`, `0x24a00-0x24a7f` |
| implicit (steered by `0xfd0`, `0xfd8`, `0xfe0`, never terminated) | `0xb00-0xbff`, `0x1000-0x1fff`, `0x4000-0x4aff`, `0x8700-0x87ff`, `0xc800-0xcfff`, `0xf000-0xffff` |

**Primary GT of Meteor Lake / Arrow Lake:**

| Type | Ranges |
|---|---|
| INSTANCE0 (always group 0, instance 0) | `0xb00-0xbff`, `0x1000-0x1fff`, `0x4000-0x48ff`, `0x8700-0x87ff`, `0xb000-0xb0ff`, `0xc800-0xcfff`, `0xd880-0xd8ff`, `0xdd00-0xddff` |
| L3BANK | `0xb100-0xb3ff` |
| DSS | `0x5200-0x52ff`, `0x5500-0x7fff`, `0x8140-0x815f`, `0x94d0-0x955f`, `0x9680-0x96ff`, `0xd800-0xd87f`, `0xdc00-0xdcff`, `0xde80-0xe8ff` |

**Media GT of Meteor Lake / Arrow Lake:** only OADDRM `0x393200-0x39323f` and `0x393400-0x3934ff`.

**Choosing the steering target (a live instance)**, computed once at initialization:

- DSS: let `dss` be the lowest set bit of (geometry DSS mask OR compute DSS mask) (fuses `0x913c`, `0x9144`), and `per_group` the
  number of DSS per slice = hwconfig key 70 (max subslices) / key 1 (max slices), or 4 when the table is not available. Group =
  `dss / per_group`, instance = `dss % per_group`.
- DG2 L3BANK: `n` = index of the lowest set bit of MEML3_EN; `bank = n * 8`; group = `(bank >> 2) & 7`, instance = `bank & 3`.
- DG2 MSLICE: group = index of the lowest set bit of MEML3_EN, instance 0.
- DG2 LNCF: group = (that index) * 2, instance 0.
- Meteor Lake L3BANK: group = index of the lowest set bit of MEML3_EN; instance = 0 if bit 0 of the L3 exclusion fuse field
  (`0x9114` bits 6:4) is set, else 2.
- Meteor Lake media OADDRM: group 0 if VCS0 or VECS0 exists, else 1; instance 0.
- DG2 implicit ranges: at initialization write slice 0, subslice 2 (value `0x02000000`: the subslice field of the selector layout)
  to `0xfd0` and to `0xfd8`.

**Selector register:** DG2 uses `0xfdc` with group in bits 30:27 and instance in bits 26:24; Meteor Lake/Arrow Lake use `0xfd4` (plus
`0x380000` on the media GT) with group in bits 12:8 and instance in bits 3:0. Bit 31 is the multicast bit on both.

**Procedures** (serialize all of them with one lock per GT, and hold the GT forcewake):

- Meteor Lake and later only, around every procedure: acquire the hardware steering semaphore by reading `0xfd0` until bit 0 reads 1
  (the read that returns 1 has taken it; wait up to 10 ms), and release it afterwards by writing 1.
- *Read of one instance*: write group and instance to the selector, with the multicast bit left set as the Linux driver does (the
  bit is ignored for reads); read the register; no restore is needed.
- *Write to one instance* (rare): write group and instance with multicast clear; write the register; write the selector back to
  multicast (`0x80000000`).
- *Multicast write*: make sure the selector has the multicast bit set (it is the resting state), then write the register.
- *Read-modify-write of all instances*: read one live instance, modify, multicast write.

Inside a batch buffer, a read of an MCR register by `MI_LOAD_REGISTER_REG` is steered by the engine's
`CS_MMIO_GROUP_INSTANCE_SELECT` register (`base + 0xcc`): load it with bit 30 set and group/instance in bits 29:23 / 22:16 first, and
load it with 0 afterwards.

### 6.4 Waits and timing

| Wait | Limit |
|---|---|
| forcewake acknowledge | 50 ms |
| MCR semaphore | 10 ms |
| full GT reset (GDRST bit 0 clears) | 5 ms in xe; i915 allows 2 ms per try and, below version 12.70, writes the request twice, then waits 50 us |
| engine "ready to reset" | 700 us |
| TLB invalidation register | busy-poll for 100 us, then sleeping polls up to 4 ms in total |
| interrupt identity valid bit | about 100 us |
| driver FLR | 3 s for each of three phases |
| pcode init complete (discrete) | 3 minutes |
| pcode mailbox | caller-chosen, typically 1 ms to 150 ms |

## 7. Initialization

### 7.1 Device bring-up order

1. Enable the PCI device (memory space, bus master), set the DMA mask to 46 bits, map BAR 0.
2. Identify the platform from the device ID and, on Meteor Lake/Arrow Lake, read GMD_ID of both GTs to get versions and steppings;
   on DG2 use the revision ID table.
3. Discrete parts: unless GU_CNTL_PROTECTED bit 31 says driver FLR is disabled, do a driver-initiated function-level reset (15.4) so
   the device starts from a known state. This erases local memory.
4. Discrete parts: wait for the boot firmware. Send pcode command `0x7e` (DGFX_PCODE_STATUS) with parameter 0 (get init status) through
   the mailbox (15.5) repeatedly until bit 0 of the returned data is 1 (complete); allow 3 minutes. Then check GU_CNTL bit 7
   (LMEM_INIT): if it is 0, local memory was not initialized and the device cannot be used.
5. Read the tile count (`0x101800`); it is one tile on this family.
6. Probe memory: local memory and flat-CCS base (9.1), stolen memory (9.2), GGTT size (9.3).
7. For each GT (primary, then media): initialize forcewake bookkeeping; drop stale forcewake requests; take all domains.
8. Per GT: compute the MCR steering targets (6.3) and program the DG2 implicit-steering defaults.
9. Per GT: program the PAT table (9.5).
10. Initialize the GGTT: point every entry at a scratch page or clear it, then enable it (9.3).
11. Per GT: read fuses and build the engine list (7.5).
12. Per GT: apply GT workarounds and tunings (section 16) with the save/restore list recorded for reapplying after reset.
13. Per GT: read the reference clock (7.4); program MOCS tables (9.6).
14. Per engine: program the engine defaults (7.6), the per-engine workarounds and the register whitelist.
15. Load firmware: GuC (and HuC, GSC) per GT, [GuCHuC.md](GuCHuC.md). The hwconfig table becomes available once the GuC runs.
16. Enable CCS (7.7) and, if more than one compute engine is exposed, program the CCS mode.
17. Program interrupts (section 14).
18. Create the kernel's own contexts; record the default context image of each engine class (10.2).
19. Enable power management: RC6 and frequency control through the GuC (15.1, 15.2), power gating (15.3).
20. Register the display, if present (section 12).

After a GT reset, steps 8, 9, 12 to 17 are repeated for that GT (the recorded register lists are replayed), then the GuC is reloaded.

### 7.2 Register save/restore lists

Workarounds are kept as three lists of (register, clear mask, set mask, read-back mask), because they are lost at different times:

- **GT list**: lost on full GT reset; written by MMIO.
- **Engine list**: lost on engine reset (render-domain registers are shared by RCS and all CCS: put them on the first render or compute
  engine only); written by MMIO and also given to the GuC as its save/restore list, so that the GuC restores them after an engine
  reset or RC6 exit.
- **Context (LRC) list**: registers that are part of the context image; written once through a batch into the default context image
  (10.2) and thereby inherited by every context.

Applying an entry: for a masked register write `(clear | set) << 16 | set`; otherwise read (steered if MCR), clear, set, write
(multicast if MCR). Verify by reading back, except where a table says the register cannot be read back.

### 7.3 GT workarounds first

Apply the GT list before anything touches the engines, since some entries (clock gating, TLB behaviour) affect correctness of the
engine start. The lists are in section 16 and [XeHPG.Workarounds.md](XeHPG.Workarounds.md).

### 7.4 Reference clock and timestamp base

Read RPM_CONFIG0 (`0xd00`):

| Bits | Field |
|---|---|
| 5:3 | crystal clock frequency: 0 = 24 MHz, 1 = 19.2 MHz, 2 = 38.4 MHz, 3 = 25 MHz |
| 2:1 | CTC shift parameter |

Timestamp (command streamer, context timestamp, OA) frequency = crystal frequency >> (3 - CTC shift). The nominal tick is
83.333 ns at 24 MHz, 52.083 ns at 19.2 and 38.4 MHz, 80 ns at 25 MHz before the shift is applied. (Field positions are those of the
Linux header; see RPM_CONFIG0 in the register list.)

### 7.5 Fuses and topology

1. Video engines: read `0x9140`. VCSn exists if bit n is 1 (n = 0..7); VECSn if bit 16 + n is 1. Remove the others from the platform's
   engine mask. On the media GT of Meteor Lake the register is at `0x389140`.
2. DSS masks: geometry DSS from `0x913c`, compute DSS from `0x9144` (one bit per DSS, up to 32).
3. EUs per DSS: `0x9134` bits 7:0; each bit stands for two EUs, so EU count per DSS = 2 * popcount, and the EU mask is each bit
   doubled.
4. L3 banks: DG2: every set bit i of MEML3_EN (`0x9118` bits 3:0) enables banks 8i to 8i+7. Meteor Lake/Arrow Lake: build a per-node
   pattern in which every set bit j of the L3 exclusion field (`0x9114` bits 6:4) sets bits 2j and 2j+1; then for every set bit i of
   MEML3_EN place that pattern at bit 4i of the bank mask.
5. Compute engines: when the platform has more than one CCS, split the 32 DSS positions into four quadrants of 8; CCSn exists only if
   the combined geometry-or-compute DSS mask has a bit in quadrant n.
6. GSCCS exists only on the media GT of Meteor Lake/Arrow Lake and is used only when the GSC firmware is loaded.

### 7.6 Engine defaults

For every engine, with its forcewake domain held:

1. `RING_HWSTAM` (`base + 0x98`) = `0xffffffff`.
2. `RING_HWS_PGA` (`base + 0x80`) = GGTT address of a 4 KiB status page owned by the engine.
3. `GFX_MODE` (`base + 0x29c`) = masked set of bit 3 (disable legacy ring mode, i.e. execlist/GuC mode).
4. `RING_CMD_CCTL` (`base + 0xc4`) = masked write of both override fields (bits 13:8 and 6:1) with the platform's "uncached" MOCS
   index: 1 on DG2, 9 on Meteor Lake/Arrow Lake (9.6). This makes the command streamer's own memory accesses uncached.
5. Copy engines: `BLIT_CCTL` (`base + 0x204`) destination and source MOCS fields = the same index. This register is part of the
   context image, so it goes on the context list.
6. Meteor Lake GSCCS (it must not keep the media GT awake): clear bit 0 of `RING_PSMI_CTL` (masked write of bit 0 = 0) and set
   `RING_PWRCTX_MAXCNT` idle wait time to `0xa`.
7. Apply the engine and context workaround lists for that engine class.

Scheduling defaults used by Linux (policy, not hardware): job timeout 5 s, timeslice 1 ms, preemption timeout 640 ms, at
least 600 ms for the GSC engine.

### 7.7 Enabling the compute engines

The compute command streamers are disabled out of reset. On the first render or compute engine of the GT, from version 12.55:

- `RCU_MODE` (`0x14800`) = masked set of bit 0 (CCS enable). Put this on the engine list so it survives resets.

See 10.6 for the slice assignment (CCS mode).

## 8. Firmware

The loading protocols, the firmware image formats (CSS header, RSA signature), the GuC command transport and the GSC/HECI messages
are in [GuCHuC.md](GuCHuC.md). This section lists what is specific to the family.

### 8.1 Firmware files

Names are relative to the Linux firmware directory (`xe_uc_fw.c`, `i915/gt/uc/intel_uc_fw.c`). Both Linux drivers use the same files.

| Platform | GuC | HuC | GSC |
|---|---|---|---|
| DG2, ATS-M | `i915/dg2_guc_70.bin` (interface 70.x; xe wants 70.53.0 or newer) | `i915/dg2_huc_gsc.bin` (i915; the xe table has no DG2 HuC entry) | none loaded: the GSC firmware is on the card's flash |
| Meteor Lake, Arrow Lake | `i915/mtl_guc_70.bin` (70.53.0 or newer) | `i915/mtl_huc_gsc.bin` | `i915/mtl_gsc_1.bin` (GSC release 102.x, compatibility version 1.0) |

Arrow Lake has no rows of its own: both Linux drivers treat Arrow Lake as the Meteor Lake platform (its device IDs point at the
Meteor Lake descriptor; i915 only adds sub-platform flags for the workaround conditions), so it loads the `mtl_*` files.

The "huc_gsc" images have a GSC-style manifest header and are authenticated by the GSC, not by the GuC: on DG2 through the MEI/HECI
interface of the card's GSC (a child device, "has_heci_gscfi" in the kernel's description), on Meteor Lake through messages sent on
the GSC command streamer of the media GT. On Meteor Lake the HuC image also supports a first, GuC-based authentication for the
"clear media" use; the full authentication by the GSC is needed for protected content.

### 8.2 WOPCM

The top of stolen (or local) memory reserved for firmware ("WOPCM") is not usable by the driver. The GuC part of it is declared to
the hardware before the GuC is loaded (registers `DMA_GUC_WOPCM_OFFSET` `0xc340` and `GUC_WOPCM_SIZE` `0xc050`, write-once; see
[GuCHuC.md](GuCHuC.md)). Sizes the drivers assume for that layout: 4 MiB on DG2/ATS-M and on Meteor Lake/Arrow Lake. Inside it, 36 KiB
are reserved for the hardware context, 16 KiB below the GuC image for the GuC itself, and 8 KiB for the GuC stack.

The GGTT range below the WOPCM size is not addressable by the GuC, and the top above `0xfee00000` is reserved, so objects shared
with the GuC (context images, status pages, firmware, logs) must have GGTT addresses in [WOPCM size, `0xfee00000`). The simplest rule
is to allocate no GGTT address outside that range at all.

### 8.3 GuC specifics of this family

Flags and parameters the Linux drivers pass because of hardware bugs. The workaround flags go in the GuC boot parameter word
`GUC_CTL_WA` (parameter index 1 of the 14 boot parameter dwords); key-value workarounds go in the ADS workaround KLV list
(the format of both is in [GuCHuC.md](GuCHuC.md) and [GuCHuC.Abi.md](GuCHuC.Abi.md)).

| Workaround | Platforms | Delivered as | Effect |
|---|---|---|---|
| 22011391025 | DG2 | `GUC_CTL_WA` bit 11 (DUAL_QUEUE) | GuC uses a dual-queue for same-context submissions |
| 14014475959 | DG2 (and Meteor Lake A-steppings in i915) | `GUC_CTL_WA` bit 17 (HOLD_CCS_SWITCHOUT) | GuC holds a compute context at switch-out; the kernel appends the busy-wait sequence of 10.5 |
| 22012727170, 22012727685 | DG2-G11 | `GUC_CTL_WA` bit 15 (CONTEXT_ISOLATION) | GuC enforces context isolation |
| 22011802037 | versions below 12.70 | `GUC_CTL_WA` bit 14 (PRE_PARSER) | GuC inserts the pre-parser disable around its own sequences |
| 14018913170 | DG2, 12.70-12.74, media 13.00 | `GUC_CTL_WA` bit 22 (ENABLE_TSC_CHECK_ON_RC6) | GuC checks the TSC on RC6 exit |
| 16021333562 | graphics 12.00-12.74, media 13.00 | ADS KLV key `0x9002` (BLOCK_INTERRUPTS_WHEN_MGSR_BLOCKED), no data | GuC blocks interrupts while a media-slice reset is blocked |
| 16026508708 | graphics 12.00-30.05, media 13.00-30.02, GuC 70.44 or later | ADS KLV key `0x900b` (RESET_BB_STACK_PTR_ON_VF_SWITCH), no data | GuC resets the batch-buffer stack pointer when it switches between virtual functions |
| 22016122933 | media 13.00 | driver side only | buffers shared with the media GuC must be mapped uncached on the CPU side and use the uncached PAT |
| 14015076503 | media 13.00 | driver side only | before a media GT reset, tell the GSC through its HECI register to prepare (ER_PREP), and wait; skip if GSC is idle |

Other `GUC_CTL_WA` bits are not set on this family: bit 18 POLLCS (Wa_22012773006) is limited to graphics 12.00-12.50, bit 21
RCS_REGS_IN_CCS_REGS_LIST to Ponte Vecchio, bit 25 SAVE_RESTORE_MCFG_REG_AT_MC6 to media 20.00. The other KLV workaround keys
(`0x9004`, `0x9005`, `0x9007`-`0x900a`, `0x900c`, `0x900e`-`0x9011`) belong to later families (Source: `xe/xe_guc.c`
`guc_ctl_wa_flags`, `xe/xe_guc_fwif.h`, `xe/abi/guc_klvs_abi.h`, `xe/xe_guc_ads.c`, `xe/xe_wa_oob.rules`).

Power control: SLPC requests use H2G action `0x3003` and GuC RC is set up with action `0x3004` (parameter 1 hands RC6 control to
the firmware). The SLPC parameter identifiers and the shared-data page are in [GuCHuC.Abi.md](GuCHuC.Abi.md) sections 5-6;
section 15.2 below lists the ones the drivers use on this family.

### 8.4 The hwconfig table

After the GuC runs, the driver can fetch a table of hardware attributes from it (GuC action "get hwconfig"; see
[GuCHuC.md](GuCHuC.md)). User space receives the same blob unchanged. Format: a sequence of items, each

| Offset | Size | Content |
|---|---|---|
| 0 | 4 | key |
| 4 | 4 | length n in 32-bit words |
| 8 | 4n | values |

until the end of the blob (total length is a multiple of 4). Keys that matter for a driver (`intel_hwconfig_types.h`): 1 max slices,
2 max dual subslices, 3 max EUs per DSS, 4 pixel pipes, 8 L3 way size in bytes, 9 L3 ways per sector, 13 local-memory page sizes
supported, 15 threads per EU, 16 VS threads, 17 GS threads, 18 HS threads, 19 DS threads, 21 PS threads, 23 to 27 number of render,
compute, video-decode, video-enhance and copy engines, 29/30 min/max VS URB entries, 33/34 HS, 35/36 GS, 37/38 DS, 46 ray tracing
stacks per DSS, 60 bindless surface offset bit count, 62 context image size in MiB, 63 geometry pipes per slice, 64 L3 bank size in
KiB, 65 SLM size per DSS, 68 URB size per slice in KiB, 69 URB size per L3 bank in KiB, 70 max subslices, 71 max EUs per subslice.
Mesa ignores one known mismatch on Meteor Lake/Arrow Lake (the table reports 336 GS threads; Wa_18040209780).

## 9. Memory management

The general GGTT/PPGTT machinery is in [MemoryAndSubmission.md](MemoryAndSubmission.md). This section gives the layouts and rules of
this family.

### 9.1 Local memory (DG2, ATS-M)

Probing (`xe_vram.c`, `i915/gt/intel_region_lmem.c`):

1. Check GU_CNTL (`0x101010`) bit 7; fail if clear.
2. Tile 0 range: read SG_TILE_ADDR_RANGE(0) (`0x1083a0`): size = bits 17:8 GiB, offset = bits 7:1 GiB (0 on single-tile parts).
3. Flat-CCS base: read XEHP_FLAT_CCS_BASE_ADDR (`0x4910`, MCR, GT forcewake): `ccs_base = bits 31:8 * 64 KiB`, an offset into local
   memory.
4. Usable local memory = [0, `ccs_base`). Everything above belongs to the device: the flat-CCS store from `ccs_base` up to the GGTT
   store at GSMBASE (`0x108100`), then stolen memory from DSMBASE.
5. CPU-visible part = min(BAR 2 length, usable size). With a small BAR only the low part can be mapped; buffers that need CPU access
   must be placed there, the rest is reachable only by the GPU (copy through the blitter to reach it).

Rules for local memory:

- Page-table entries that point to local memory carry the device-memory bit and hold the offset inside local memory (9.4).
- Local memory must be mapped with pages of at least 64 KiB in the PPGTT: either real 64 KiB entries in a "compact" page table, or 16
  consecutive 4 KiB entries with the 64K hint; 2 MiB and 1 GiB entries are fine. A buffer in local memory therefore needs a size and
  a GPU virtual address aligned to 64 KiB (the kernel reports this minimum alignment to user space).
- Clear or overwrite a buffer and its CCS before giving it to another client (9.7).

Allocation policy of the Linux drivers, as a model (`xe_ttm_vram_mgr.c`): a buddy allocator over [0, usable size) with a 4 KiB
minimum block; a buffer may ask for a larger minimum block (its page alignment) and its size must be a multiple of that; requests
may be contiguous, top-down or restricted to a range. The allocator keeps a separate count of free CPU-visible space
(blocks below the BAR 2 length): a request restricted to the visible range fails early when that count is too small, and a
buffer that must be CPU-mappable is allocated from the visible range only. Buffers without that need are best placed top-down
so the visible part stays free. Pages that fail are retired by allocating the 4 KiB range that holds them and never freeing it.

### 9.2 Stolen memory and WOPCM

DG2/ATS-M (stolen memory is the top of local memory):

1. `stolen_base = (DSMBASE & bits 63:20) - tile offset`.
2. `wopcm` = decode of STOLEN_RESERVED (`0x1082c0`) bits 9:7: codes 0 to 3 mean 1, 2, 4, 8 MiB; codes 5 and 6 mean 16 and 32 MiB.
3. `stolen_size = local memory physical size - stolen_base - wopcm`, rounded down to 1 MiB. It is CPU accessible only if it lies
   inside BAR 2.

Meteor Lake/Arrow Lake (stolen memory is system RAM set aside by firmware, reached through BAR 2):

1. GGC (`0x108040`) bits 7:6 must be 3 (8 MiB of GGTT).
2. Stolen memory starts at BAR 2 + 8 MiB.
3. Size from GGC bits 15:8 (GMS): 0 to 4 mean GMS * 32 MiB; `0xf0` to `0xfe` mean (GMS - `0xf0` + 1) * 4 MiB.
4. Subtract the WOPCM size (same decode as above).
5. Wa_14019821291 (media 13.00): read GSCPSMI_BASE (`0x880c` on the media GT, 64 bit, low 6 bits ignored); if it lies inside the
   stolen range, the stolen range ends there.
6. GPU page-table entries that map stolen memory on these parts do not use the physical address: they hold the offset from the
   start of BAR 2's stolen window as seen by the GPU, i.e. 8 MiB + offset into stolen memory, with the device-memory bit set (bit 1
   in a GGTT entry, bit 11 in a PPGTT entry), the same form as a local-memory mapping on DG2 (xe `xe_ttm_stolen_mgr.c`,
   `xe_bo_is_stolen_devmem`).

Stolen memory is used for the firmware framebuffer and for display features (FBC); nothing in the GT requires it.

### 9.3 GGTT

- One global table of 64-bit entries in the second half of BAR 0, starting at BAR 0 + 8 MiB; entry i maps GGTT address `i * 4096`.
  8 MiB of entries give a 4 GiB GGTT. Both GTs of Meteor Lake share it.
- Entry format:

| Bits | Field |
|---|---|
| 0 | present |
| 1 | device (local) memory: the address is a local-memory offset |
| 11:2 | VF identifier (SR-IOV; 0 otherwise) |
| 45:12 | address bits 45:12 |
| 52 | PAT index bit 0 (Meteor Lake/Arrow Lake) |
| 53 | PAT index bit 1 (Meteor Lake/Arrow Lake) |

- On DG2 a GGTT mapping of local memory must also respect the 64 KiB rule: map such buffers at 64 KiB-aligned GGTT addresses in
  multiples of 64 KiB.
- Allowed address range: [WOPCM size, `0xfee00000`) (8.2).
- After changing entries that were valid, invalidate the cached GGTT translations. With the GuC running, send it the "TLB
  invalidation, GuC/GGTT" request for each GT. Before the GuC is up (or while it is being reset), write 1 to bit 0 of `GUC_TLB_INV_CR`
  (`0xcee8`, per GT), which drops the GuC's own cached GGTT entries. The older `GFX_FLSH_CNTL` flush (`0x101008` bit 0) is not
  used on this family: i915 writes it only on parts whose GGTT is mapped write-combined (before version 11), and the GGTT entries
  here are written through an uncached mapping, one 64-bit write per entry (wider burst writes to the GGTT range are dropped by
  the hardware; `i915/gt/intel_ggtt.c`).

### 9.4 Per-process page tables (PPGTT)

48-bit virtual addresses, 4 levels (PML4, PDP, PD, PT), 512 entries of 8 bytes per level, 4 KiB tables. The root pointer goes into
the context image (PDP0 low/high, 10.1). Entry format:

| Bit | Leaf entry (PTE, or PDE/PDPE with page-size bit) | Non-leaf entry |
|---|---|---|
| 0 | present | present |
| 1 | writable | writable |
| 3 | PAT index bit 0 | PAT index bit 0 |
| 4 | PAT index bit 1 | PAT index bit 1 |
| 6 | - | in a PD entry: the page table below is a compact 64K table |
| 7 | 4K PTE: PAT index bit 2. PDE/PDPE: page size (2 MiB / 1 GiB leaf) | 0 |
| 8 | 4K PTE: 64K hint ("PS64") | - |
| 9 | null page: reads return zero, writes are dropped, no backing memory | - |
| 11 | device (local) memory | device (local) memory (page tables themselves may live in local memory) |
| 12 | PDE/PDPE leaf: PAT index bit 2 | - |
| 51:12 | address (page aligned for the entry's size) | address of the next table |
| 62 | PAT index bit 3 (Meteor Lake/Arrow Lake; index 4 is the highest used, so this bit is 0 in practice) | - |

64 KiB pages, two encodings:

- *Compact page table*: the PD entry has bit 6 set and points to a page table that is interpreted as 32 entries, each mapping
  64 KiB; entry index = (4 KiB index within the 2 MiB range) / 16. The table still occupies 4 KiB. All of the 2 MiB range must use
  64 KiB pages. i915 uses this when a whole 2 MiB range is covered by a local-memory object.
- *Hinted 4 KiB entries*: a normal page table in which 16 consecutive entries (aligned to 16) point to consecutive 4 KiB pieces of
  one 64 KiB page and all have bit 8 set. Usable for parts of a 2 MiB range.

After removing or changing a valid mapping, invalidate the TLBs before the memory is reused: either through the GuC ("TLB
invalidation, full" or range-based with an address space ID) or with the registers of 9.8. Adding a mapping where none was valid
needs no invalidation.

### 9.5 PAT

The PAT index in a PTE selects an entry of a small table of caching attributes. Program the table at initialization.

Register offsets: entry i is at `0x4800 + 4*i` for i < 8 and at `0x4848 + 4*(i - 8)` above; two further entries exist at `0x47fc`
("ATS", used for address translation services) and `0x4820` ("PTA", used for page-table accesses) on later families only.

DG2/ATS-M (MCR registers, multicast write). Bits 1:0 = memory type: 0 uncached, 1 write-combining, 2 write-through, 3 write-back.

| Index | Value | Meaning |
|---|---|---|
| 0 | 3 | write-back |
| 1 | 1 | write-combining |
| 2 | 2 | write-through |
| 3 | 0 | uncached |

Use index 0 for normal buffers, 1 for scanout and write-combined mappings, 3 for uncached. (Mesa: "cached coherent" = 0,
scanout/write-combining = 1.)

Meteor Lake/Arrow Lake (plain registers on the primary GT, at `+0x380000` and MCR-multicast on the media GT). Bits 3:2 = L4 cache
policy: 0 write-back, 1 write-through, 3 uncached. Bits 1:0 = coherency with the CPU: 0 none, 2 one-way coherent, 3 two-way coherent.

| Index | Value | Meaning |
|---|---|---|
| 0 | `0x0` | L4 write-back, not coherent |
| 1 | `0x4` | L4 write-through (display) |
| 2 | `0xc` | L4 uncached |
| 3 | `0x2` | L4 write-back, one-way coherent |
| 4 | `0x3` | L4 write-back, two-way coherent |

Use index 3 or 4 for buffers the CPU reads through a cached mapping (Mesa uses 3), 1 for scanout and write-combined buffers, 2 for
uncached, 0 otherwise.

### 9.6 MOCS

A 6-bit MOCS index in surface state and commands selects caching behaviour per access. Two tables are programmed:

- **Global MOCS**: `0x4000 + 4*i` (control value per index). Not present on DG2 (and other discrete parts).
- **LNCF / L3 control**: `0xb020 + 4*j` (MCR), each register holds two 16-bit entries (index 2j in bits 15:0, 2j+1 in bits 31:16).

L3 control entry bits: 0 = ESC (unused), 3:1 = SCC, 5:4 = cacheability (0 = direct, 1 = uncached, 3 = write-back), 6 = "go to global"
(GLBGO), 7 = lookup (LKUP).

DG2/ATS-M: 63 indices, L3 table only:

| Index | L3 control | Use |
|---|---|---|
| 0 | uncached + LKUP (`0x90`) | reserved / error catch |
| 1 | uncached + GLBGO + LKUP (`0xd0`) | uncached (the index for RING_CMD_CCTL and BLIT_CCTL) |
| 2 | uncached + GLBGO (`0x50`) | uncached, no lookup |
| 3 | write-back + LKUP (`0xb0`) | L3 cached: the normal choice |
| others | same as index 3 | |

Meteor Lake/Arrow Lake: 16 indices, both tables. Global control value bits: 3:2 = L4 policy (0 write-back, 1 write-through,
3 uncached), 8 = "ignore PAT" (use this entry's L4 policy instead of the PTE's PAT).

| Index | Global control | L3 control |
|---|---|---|
| 0 | 0 | write-back + LKUP |
| 1 | ignore PAT | write-back + LKUP |
| 2 | ignore PAT | uncached + LKUP |
| 3 | ignore PAT, L4 uncached | uncached + LKUP |
| 4 | ignore PAT | uncached + GLBGO + LKUP |
| 5 | ignore PAT, L4 uncached | uncached + GLBGO + LKUP |
| 6 | ignore PAT | uncached |
| 7 | ignore PAT, L4 uncached | uncached |
| 8 | ignore PAT | uncached + GLBGO |
| 9 | ignore PAT, L4 uncached | uncached + GLBGO (the uncached index) |
| 14 | ignore PAT, L4 write-through | write-back + LKUP (display) |
| 15 | ignore PAT | uncached + GLBGO |
| 10-13 | same as index 1 | |

Write the tables on both GTs (the media GT has its own copy at `+0x380000`, plain registers there). The value placed in a command or
surface-state MOCS field is `index << 1` (bit 0 is the protected-content/encryption bit).

### 9.7 Flat CCS (DG2, ATS-M)

Every 64 KiB page of local memory has 256 bytes of compression control state in the flat-CCS store; the ratio is 1/256, fixed, and the
hardware finds the CCS of a page from the page's physical address alone. There is no translation table and nothing to allocate.
Consequences:

- Compression (render and media) is requested per surface in the surface state; nothing else is needed for the hardware to find the
  control data. See 11.6 for the surface-state fields.
- The CPU cannot address the CCS store. Only the `XY_CTRL_SURF_COPY_BLT` command on the copy engine can read and write it.
- The CCS belongs to the physical pages: when the kernel moves a buffer (eviction to system memory, migration back, suspend), it
  must carry the CCS along, and when it hands pages to a new owner it must clear it.
- System-memory pages have no CCS; compression is only possible for buffers in local memory.

`XY_CTRL_SURF_COPY_BLT`, 5 dwords:

| Dword | Bits | Field |
|---|---|---|
| 0 | 31:29 | 2 (client: 2D) |
| 0 | 28:22 | opcode `0x48` |
| 0 | 21 | source access: 0 = indirect (the address is that of a main surface; access its CCS), 1 = direct (the address holds CCS bytes) |
| 0 | 20 | destination access, same encoding |
| 0 | 19:18 | reserved, 0 |
| 0 | 17:8 | size - 1, in CCS blocks of 256 bytes (one block per 64 KiB of main surface); at most 1024 blocks per command |
| 0 | 7:0 | length field = 3 |
| 1 | 31:0 | source address low |
| 2 | 24:0 | source address high (25 bits; a 48-bit address uses 15:0) |
| 2 | 25 | source protected (PXP) access |
| 2 | 31:26 | source MOCS index (the kernel uses the uncached index of 9.6) |
| 3 | 31:0 | destination address low |
| 4 | 24:0 | destination address high |
| 4 | 25 | destination protected (PXP) access |
| 4 | 31:26 | destination MOCS index |

Header value without the variable fields: `0x52000003` (= `2 << 29 | 0x48 << 22 | 3`). One command covers at most 1024 * 256 bytes of
CCS = 64 MiB of main surface. The addresses are GPU virtual addresses; an "indirect" address must map local memory. The MOCS
fields are given as xe writes them (index in bits 31:26); i915 describes them as 7-bit fields at bits 31:25 and writes
`index << 1`, which lands in the same bits. The full field list above, including the 25-bit address-high fields and the PXP bits,
is from igt-gpu-tools `lib/intel_blt.c` (`struct gen12_ctrl_surf_copy_data`), which also splits large copies into chunks of
at most 1024 blocks. The successor family moves the size to bits 18:9 and the PXP and MOCS fields (Xe2 layout in the same file);
do not mix the two layouts.

Operations (all on the copy engine, in the kernel's own address space):

- **Save** (local memory to system memory): source indirect = the buffer, destination direct = system pages holding
  `ceil(size / 256)` bytes.
- **Restore**: source direct = saved bytes, destination indirect = the buffer's new pages.
- **Copy** local to local: both indirect.
- **Clear**: i915 copies from a zero-filled source; the xe driver clears the main surface with a fill blit and the CCS by a
  control-surface copy from freshly cleared memory.

Bracket the command with flushes: `MI_FLUSH_DW` with the CCS bit (bit 16) and the LLC bit (bit 9) before and after it in i915; the
xe driver emits one `MI_FLUSH_DW` with the CCS bit after a copy whose destination is indirect. Both drivers work in chunks of at
most 8 MiB of main surface per request, so that one non-preemptible copy stays near 1 ms; the xe driver does not split below
1 MiB on these parts (the amount of main surface whose CCS fills one 4 KiB page).

The kernel's copy context needs both ends of a copy mapped in its own address space. The xe driver keeps, in that address space,
a small window of page-table slots that it rewrites from inside each copy batch (`MI_STORE_DATA_IMM` of up to 510 page-table entries per
command, ahead of the blit that uses them, followed by a TLB-invalidating flush) for system-memory pages, and a permanent identity
mapping of all local memory built from 1 GiB entries starting at virtual address 256 GiB (with 2 MiB and 4 KiB entries for the
unaligned ends), so local-memory pages need no per-copy mapping at all.

Main-surface copy and clear used with it:

- `XY_FAST_COPY_BLT` (opcode `0x42`, header `0x50800008` for 10 dwords). The kernel copies raw pages as a 32 bpp linear surface of
  width = pitch / 4 pixels. Full field list (igt-gpu-tools `lib/intel_blt.c`, `struct gen12_fast_copy_data` and
  `emit_blt_fast_copy`; the tiling and depth codes agree with mesa-amber `src/mesa/drivers/dri/i965/brw_defines.h`, the fast-copy
  `XY_FAST_SRC_TILED_*`, `XY_FAST_DST_TILED_*` and `BR13_*` definitions):

  | Dword | Bits | Field |
  |---|---|---|
  | 0 | 31:29 | client 2 |
  | 0 | 28:22 | opcode `0x42` |
  | 0 | 21:20 | source tiling: 0 linear, 1 X-major, 2 Y-major / Tile4 / Yf, 3 Tile64 |
  | 0 | 19:15 | reserved |
  | 0 | 14:13 | destination tiling, same codes |
  | 0 | 12:8 | reserved |
  | 0 | 7:0 | length 8 |
  | 1 | 31 | source "new Y tile" type: 1 when the source is Tile4 (or Yf), 0 for legacy Y |
  | 1 | 30 | destination "new Y tile" type, same meaning |
  | 1 | 29 | source memory: 0 local, 1 system |
  | 1 | 28 | destination memory: 0 local, 1 system |
  | 1 | 27 | reserved |
  | 1 | 26:24 | colour depth: 0 = 8 bpp, 1 = 16, 3 = 32, 4 = 64, 5 = 128 (96 bpp has no code) |
  | 1 | 23:16 | reserved |
  | 1 | 15:0 | destination pitch: bytes for a linear surface, dwords (bytes / 4) for a tiled one |
  | 2 | 31:16, 15:0 | destination y1, x1 (signed 16-bit) |
  | 3 | 31:16, 15:0 | destination y2, x2 (exclusive) |
  | 4, 5 | | destination address low, high |
  | 6 | 31:16, 15:0 | source y1, x1 |
  | 7 | 15:0 | source pitch (same units as the destination pitch); 31:16 reserved |
  | 8, 9 | | source address low, high |

  This command has no MOCS field on this family (the Xe2 layout adds 4-bit MOCS indexes at dword 1 and 7 bits 23:20).
- `XY_FAST_COLOR_BLT` (opcode `0x44`, 16 dwords on this family, header `0x5100000e`): dword 0 bits 21:19 colour depth (2 = 32 bpp);
  dword 1 = MOCS and pitch. genxml has a 7-bit Destination MOCS at bits 27:21 whose bit 21 is the encryption bit; the xe driver
  writes the 6-bit MOCS *index* into bits 27:22, i915 writes `index << 1` into bits 27:21 - the same bits either way. Bits 17:0 are
  pitch - 1; dword 2 = (y1 << 16) | x1; dword 3 = (y2 << 16) | x2; dwords 4, 5 = address; dword 6 bit 31 =
  memory type (0 = local,
  1 = system); dwords 7 to 10 = fill colour; the remaining dwords describe the surface for tiled targets and are zero for linear.

The exact bit positions of all blitter commands are in [XeHPG.Commands.md](XeHPG.Commands.md) (`XY_BLOCK_COPY_BLT`,
`XY_FAST_COLOR_BLT`); `XY_CTRL_SURF_COPY_BLT` and `XY_FAST_COPY_BLT` are not in genxml and are given here from the kernel and
igt-gpu-tools.

`MI_FLUSH_DW` fields used around these copies (igt-gpu-tools `include/intel_gpu_commands.h`, matching the kernel's
`instructions/xe_mi_commands.h`): opcode `0x26` in bits 28:23, bit 8 notify, bit 9 flush LLC, bits 15:14 post-sync operation
(0 none, 1 store immediate data; the drivers use no other value), bits 5:0 length (2 for one data dword, 3 for a qword), bit 2 the
address is a GGTT address, bit 16 flush CCS, bit 18 invalidate TLB, bit 21 store-index (address is an
offset in the per-process hardware status page), bit 22 protected-memory enable (PXP, 13.2).

### 9.8 TLB invalidation by register

When the GuC is not available (or in i915 on DG2, which does not use GuC-based invalidation), write the per-class invalidation
register and wait for the bit to clear:

| Class | Register (MCR on the primary GT) | Bit | Write format |
|---|---|---|---|
| render | `0xced8` | instance | plain |
| video decode | `0xcedc` | instance | masked |
| video enhance | `0xcee0` | instance | masked |
| copy | `0xcee4` | instance | plain |
| compute | `0xcf04` | instance | masked |
| GSC (media GT of Meteor Lake) | `0x38cf04` (plain register) | bit 1 | masked |

On the media GT of Meteor Lake the video registers are plain registers at `+0x380000`. Procedure: hold all forcewake domains; for each
engine that is awake write `1 << bit` (masked form: `(1 << (bit + 16)) | (1 << bit)`), multicast for MCR registers; then poll each
register (steered read) until the bit is 0: the xe driver busy-polls for the first 100 us and then polls with sleeps, giving up
after 4 ms in total.

DG2 workaround 18018781329 (and 14018575942 on Meteor Lake) forces every TLB lookup to miss the fast TLB (16.1); do not remove it to
gain speed.

### 9.9 The aux translation table (Meteor Lake, Arrow Lake)

These parts have no flat CCS. A compressed surface's CCS is a separate allocation, and the hardware finds it through a three-level
table that maps main-surface GPU addresses to CCS addresses. The scheme is that of [Gen12XeLP.md](Gen12XeLP.md) with a different
last level (`src/intel/common/intel_aux_map.c`):

| | Version 12.0/12.1 | Version 12.70-12.74 |
|---|---|---|
| Main-surface granularity | 64 KiB | 1 MiB |
| Level 3 and level 2 | 4096 entries each, 32 KiB tables, indexed by address bits 47:36 and 35:24 | same |
| Level 1 table | 256 entries (address bits 23:16), table size 8 KiB | 16 entries (address bits 23:20), table size 2 KiB |
| CCS per main granule | 256 bytes | 4 KiB (1/256) |

Entries are 64 bit: bit 0 valid; an L3 entry holds the address of a 32 KiB L2 table (bits 47:15), an L2 entry the address of an L1
table aligned to the L1 table size (8 KiB on version 12.0, 2 KiB here); the base of the L3 table is 32 KiB aligned. An L1 entry holds
the CCS address aligned to the CCS granule (256 bytes on version 12.0, 4 KiB here) and, on version 12.0 only, format bits 63:52 that this
family ignores
(the compression format comes from the surface state; write 0). A compressed surface must therefore be placed at a GPU address
aligned to 1 MiB.

The table base goes into a per-engine register pair that is part of the context image, written by `MI_LOAD_REGISTER_IMM` from the
context initialization batch (low 32 bits, then high at `+4`): render `GFX_AUX_TABLE_BASE_ADDR` `0x4200`, compute
`COMPCS0_AUX_TABLE_BASE_ADDR` `0x42c0`, copy `0x4240` (offsets as in genxml; see
[XeHPG.Structures.md](XeHPG.Structures.md), section Registers), and for the video engines (from intel-media-driver
`media_softlet/agnostic/common/hw/mhw_mi_impl.h` and `media_softlet/agnostic/Xe_M_plus/Xe_LPM_plus/hw/mhw_mmio_xe_lpm_plus.h`,
which name and use them; genxml, Mesa and the kernels do not):

| Engine | Base low | Base high | Invalidate |
|---|---|---|---|
| render | `0x4200` | `0x4204` | `0x4208` |
| video decode 0 | `0x4210` | `0x4214` | `0x4218` |
| video decode 1 | `0x4220` | `0x4224` | `0x4228` |
| video decode 2 | `0x4290` | `0x4294` | `0x4298` |
| video decode 3 | `0x42a0` | `0x42a4` | `0x42a8` |
| video enhance 0 | `0x4230` | `0x4234` | `0x4238` |
| video enhance 1 | `0x42b0` | `0x42b4` | `0x42b8` |
| compute 0 | `0x42c0` | `0x42c4` | `0x42c8` |
| copy | `0x4240` | `0x4244` | `0x4248` (kernels; the media driver does not list it) |

On Meteor Lake the media driver loads base pairs with `MI_LOAD_REGISTER_IMM` (low then high) at the start of each command
buffer: a render-side buffer loads both the render and the compute 0 pairs, a video buffer loads both the video decode 0 and the
video decode 2 pairs (`media_softlet/agnostic/Xe_M_plus/Xe_LPM_plus_base/codec/hal/shared/codec_mem_compression_xe_lpm_plus_base_next.cpp`,
`LoadAuxTableMmio`), and the VEBOX path loads the video enhance 0 pair (`mhw_vebox_xe_lpm_plus_base_next_impl.h`).

After changing table entries, the engine's cached copies must be invalidated before the next use: load 1 into the engine's
invalidation register with `MI_LOAD_REGISTER_IMM` (render `0x4208`, video decode 0 `0x4218`, video decode 2 `0x4298`, video
enhance 0 `0x4238`, copy `0x4248`, compute 0 `0x42c8`; bit 0 is the invalidate bit) and wait with `MI_SEMAPHORE_WAIT` in
register-poll mode until it reads 0 (10.4). i915 does this in every request on platforms with aux-map CCS. The xe driver emits
the same sequence only for versions before 12.70 and states that it does not support aux CCS on Meteor Lake (`has_aux_ccs()` in
`xe_ring_ops.c`), so under xe compression through the aux table is not used on this family; a new driver that wants it must do
the invalidation itself.

## 10. Command submission

### 10.1 Logical ring context (LRC) image

Per context and engine the kernel allocates, in GGTT-mapped memory: the ring (a power-of-two number of pages), one page of per-process
hardware status page (PPHWSP), the register state and engine state (context image proper), and one or two extra pages for
workaround batches.

Context image sizes used (page 0 = PPHWSP, the register state starts at page 1):

| Class | Size including PPHWSP |
|---|---|
| render | 14 pages (56 KiB) |
| compute | 14 pages |
| copy, video decode, video enhance, GSC | 2 pages |

(hwconfig key 62 gives the real context size; the values above are what Linux allocates.)

The register state page is a sequence of `MI_LOAD_REGISTER_IMM` commands (with bit 19 "register offset is relative to the engine
base" and bit 12 "force posted") whose (offset, value) pairs the hardware reloads on context restore. Layout in dwords (dword d is at
byte 4*d of the register state page):

| Dword | Content |
|---|---|
| 0 | MI_NOOP |
| 1 | LRI header, 13 registers (copy engine) or 15 (others) |
| 2, 3 | RING_CONTEXT_CONTROL (`0x244`), value |
| 4, 5 | RING_HEAD (`0x34`) |
| 6, 7 | RING_TAIL (`0x30`) |
| 8, 9 | RING_START (`0x38`) |
| 0xa, 0xb | RING_CTL (`0x3c`) |
| 0xc, 0xd | BBADDR upper (`0x168`) |
| 0xe, 0xf | BBADDR (`0x140`) |
| 0x10, 0x11 | BB state (`0x110`) |
| 0x12, 0x13 | per-context workaround batch pointer (`0x1c0`) |
| 0x14, 0x15 | indirect context pointer (`0x1c4`) |
| 0x16, 0x17 | indirect context offset (`0x1c8`) |
| 0x18, 0x19 | `0x180` |
| 0x1a, 0x1b | `0x2b4` |
| 0x1c-0x1f | `0x120`, `0x124` (not on the copy engine, which has 4 MI_NOOPs worth of padding instead; see below) |
| 0x20 | MI_NOOP |
| 0x21 | LRI header, 9 registers |
| 0x22, 0x23 | context timestamp (`0x3a8`) |
| 0x24-0x33 | PDP3 high/low, PDP2, PDP1, PDP0 (`0x28c`, `0x288`, `0x284`, `0x280`, `0x27c`, `0x278`, `0x274`, `0x270`); PDP0 high value is dword 0x31, PDP0 low value is dword 0x33 |
| render only, after that | LRI of 3: `0x1b0`, `0x5a8`, `0x5ac` (DG2) or, after 2 NOOPs, LRI of 2: `0x5a8`, `0x5ac` (Meteor Lake); then 6 NOOPs and an LRI of 1: `0x0c8` |
| end | MI_BATCH_BUFFER_END with bit 0 set |

On the copy engine the first LRI has 13 registers (no `0x120`/`0x124`) followed by 5 NOOPs so that the second LRI is at the same
place. The xe layout header also records that the value of CS_CHICKEN1 is at dword `0x12f` of the render image. The register-state
part is 96 dwords on this family; engine state (3D pipeline state, EU state) follows and is opaque.

The two kernels disagree on which list two engine classes get (i915 `gt/intel_lrc.c` `reg_offsets()` and the tables `dg2_xcs_offsets`,
`gen12_xcs_offsets`, `dg2_rcs_offsets`, `mtl_rcs_offsets`; xe `xe_lrc.c` `reg_offsets()` and its tables of the same names):

| Engine class | i915 | xe |
|---|---|---|
| render | DG2 or Meteor Lake render list (as above) | same |
| compute | render list: i915 marks compute engines as having render register state (`I915_ENGINE_HAS_RCS_REG_STATE`, `intel_engine_cs.c`), so the image starts like the render image including the trailing LRIs of `0x1b0`/`0x5a8`/`0x5ac` and `0x0c8` | the 15-register DG2 non-render list, no render tail |
| copy | the 15-register DG2 list (`0x120`, `0x124` included) | the 13-register gen12 list with 5 NOOPs |
| video decode, video enhance | 15-register DG2 list | 15-register DG2 list |

Only the software-written defaults differ: the hardware saves the real layout when it switches the context out, and both drivers then
reuse that saved image as the default (10.2). Linux reads back nothing from those positions except RING_* registers, PDPs and the
timestamp, which sit at the same dwords in every list, so both choices work. A new driver should follow xe for the copy engine (it
writes fewer registers that may not exist) and either for compute; the hardware experiment that settles it is listed in section 19.

Image sizes: xe allocates the PPHWSP plus 13 pages for render and compute and plus 1 page for the other classes, and (on later
families only) one more page for the indirect ring state (`xe_lrc.c`, `xe_gt_lrc_hang_replay_size`). i915 allocates 14 pages
(`GEN11_LR_CONTEXT_RENDER_SIZE`, including the PPHWSP) for render and compute on version 12 and 2 pages for the others
(`intel_engine_cs.c`, `intel_engine_context_size`). The two agree. The hardware's own minimum is reported by hwconfig key 62
(8.4); neither kernel reads it.

Initial values for a new context:

| Register | Value |
|---|---|
| RING_CONTEXT_CONTROL | masked: set bit 3 (inhibit synchronous context switch) and bit 0 (restore inhibit: the engine state part is not valid yet); for a context cloned from the recorded default image, bit 0 is clear |
| RING_START | GGTT address of the ring |
| RING_HEAD, RING_TAIL | 0 (equal) |
| RING_CTL | (ring size - 4096) | 1 |
| PDP0 low/high | physical (DMA) address of the PML4 table (4-level mode uses only PDP0) |
| per-context workaround batch pointer | GGTT address of the batch page | 1 (valid), or 0 |
| indirect context pointer | GGTT address | size in 64-byte cache lines, or 0 |
| indirect context offset | `0xd << 6` (the default offset on this family) when an indirect context batch is used |
| context timestamp | 0 |

Context descriptor (64 bit) given to the hardware or the GuC:

| Bits | Field |
|---|---|
| 0 | valid |
| 4:3 | addressing mode: 3 = legacy 64-bit (4-level PPGTT) |
| 8 | privilege (set for contexts with a PPGTT; lets them use it) |
| 31:12 | GGTT address of the context image (PPHWSP page) |
| 54:39 | software context ID, 16 bits (execlist mode on version 12.50 and later; engine class/instance fields of older versions are not used) |

### 10.2 Recording the default context image

The engine-state part of a context image cannot be constructed by software. For each engine class:

1. Create a kernel context with restore-inhibit set.
2. Run a batch on it that loads the context workaround list (7.2): one `MI_LOAD_REGISTER_IMM` for all masked or full-value
   registers; for a register that needs read-modify-write: optionally steer (`CS_MMIO_GROUP_INSTANCE_SELECT`), copy the register to
   CS_GPR0 with `MI_LOAD_REGISTER_REG`, load the clear mask into GPR1 and the set mask into GPR2, compute
   `(GPR0 & ~GPR1) | GPR2` with `MI_MATH`, copy GPR0 back to the register; finally zero the three GPRs (and the steering register).
3. In the same batch, for the render class on versions 12.55 and 12.70 to 20.04 (Wa_14019789679): emit the headers of all 3D state
   commands that are saved per context ("SVG state"), with zero bodies, so that the image holds a complete set. The list of commands
   and lengths is in [XeHPG.Workarounds.md](XeHPG.Workarounds.md).
4. Run a second, empty batch on another context of the same engine so that the first context is switched out and saved.
5. Copy the first context's image (from the PPHWSP on) as the template for every later context of that class.

### 10.3 Execlist submission port (without GuC)

Normal operation submits through the GuC ([GuCHuC.md](GuCHuC.md)). The direct port is useful before the GuC is loaded and for
bring-up. One context at a time (as the xe driver does):

1. Write the new tail into the context image (RING_TAIL value, dword 7) and make sure the write has reached memory.
2. Write the engine's `RING_HWS_PGA` (once is enough) and read it back.
3. Write the descriptor's low half to `base + 0x510` and high half to `base + 0x514`.
4. Write 1 to `base + 0x550` (load).
5. The engine raises a context-switch interrupt (bit 8) when the port becomes idle or switches; read `base + 0x234`/`0x238` for
   status. Bit 7 of the low half set means the engine is still executing.

To idle the engine, submit a kernel context whose ring holds two MI_NOOPs, with software context ID 0. Use a fresh software context
ID (1 to 65535) each time a different context is submitted. The context status buffer in the hardware status page is described in
[MemoryAndSubmission.md](MemoryAndSubmission.md).

### 10.4 Ring command sequences

What the kernel writes into the ring for one job. Addresses "in the PPHWSP" are GGTT addresses of the context's status page; the
kernel keeps the completed sequence number at offset 0 and the started sequence number at offset 8 of its driver-defined area, and
uses offset `0xd0` (dword `0x34`) as a scratch target for post-sync writes.

Render and compute engines:

1. `MI_ARB_CHECK` with pre-parser disable (`0x02800101`: opcode 5, bit 8 = pre-fetch disable value, bit 0 = its write enable).
2. `PIPE_CONTROL` (6 dwords) invalidate: dword 1 = command cache invalidate (bit 29), instruction cache invalidate (bit 11), texture
   cache invalidate (bit 10), VF cache invalidate (bit 4), constant cache invalidate (bit 3), state cache invalidate (bit 2), post-sync
   write immediate (bits 15:14 = 1), store data index (bit 21), CS stall (bit 20), and TLB invalidate (bit 18) when the address space
   changed; dword 0 bit 10 = L3 read-only cache invalidate. Address = PPHWSP scratch. On a compute engine leave out the 3D-only bits
   (VF cache invalidate).
3. On aux-map platforms (9.9): `MI_LOAD_REGISTER_IMM` of 1 to the engine's aux invalidation register (with bit 17, "MMIO remap", so
   that the offset is translated to the right engine instance), then `MI_SEMAPHORE_WAIT` in register-poll mode comparing that register
   with 0 (wait until equal).
4. `MI_ARB_CHECK` with pre-parser enable (`0x02800100`).
5. `MI_STORE_DATA_IMM` (GGTT): started sequence number.
6. `MI_BATCH_BUFFER_START` (3 dwords; bit 8 = use the PPGTT) with the batch address.
7. `MI_ARB_ON_OFF` disable.
8. Wa_14016712196 (DG2, 12.70-12.74): an extra `PIPE_CONTROL` with only depth cache flush (bit 0) set.
9. `PIPE_CONTROL` flush: dword 0 bit 9 = HDC pipeline flush; dword 1 = tile cache flush (bit 28), render target cache flush (bit 12),
   depth cache flush (bit 0), DC flush (bit 5), flush enable (bit 7), CS stall (bit 20). On a compute engine leave out render target
   flush, depth flush and tile cache flush. i915 also sets "flush L3" (bit 27) below version 12.70.
10. Optional user fence: `MI_STORE_DATA_IMM` of a 64-bit value to a PPGTT address.
11. `PIPE_CONTROL` post-sync write of the completed sequence number to the PPHWSP: dword 1 = write immediate, GGTT (bit 24), flush
    enable, CS stall.
12. `MI_USER_INTERRUPT`.
13. `MI_ARB_ON_OFF` enable.
14. `MI_ARB_CHECK` (a preemption point).

Copy and video engines use `MI_FLUSH_DW` where the render engine uses `PIPE_CONTROL`: before the batch, `MI_FLUSH_DW` with store-dword
(bits 15:14 = 1), TLB invalidate (bit 18) when needed, and address = PPHWSP scratch with bit 2 set (GGTT); after the batch,
`MI_FLUSH_DW` writing the sequence number, then `MI_USER_INTERRUPT`. Video decode engines add the "flush VD pipeline" style bits of
older families only where a workaround asks for them.

### 10.5 Workaround batches run at context restore

The hardware can run two small batches during each context restore: the *indirect context* batch (in the middle of the restore, at the
offset given in the image) and the *per-context* batch (at the end). Contents on this family:

Indirect context batch, render class (i915):

1. Restore the context timestamp: `MI_LOAD_REGISTER_MEM` of the saved CTX_TIMESTAMP from the image into CS_GPR0, then
   `MI_LOAD_REGISTER_REG` from GPR0 to RING_CTX_TIMESTAMP twice, because the first write can be lost. i915 does this on every
   version-12 render and non-render engine. The xe driver's form of the same workaround (Wa_16010904313: three copies, the first two
   with the asynchronous-mode bit) is limited to versions 12.00 to 12.10 in `xe_wa_oob.rules`, so xe does not run it on this family.
2. Reload RING_CMD_CCTL from the image through CS_GPR0 (the register is restored too early by the hardware), then restore GPR0.
3. DG2-G11 (Wa_16013000631): `PIPE_CONTROL` with instruction cache invalidate.
4. Aux-table invalidation (aux-map platforms only).
5. DG2, and graphics 12.70 or 12.71 steppings A0 to before B0 (Wa_16014892111, i915): `MI_LOAD_REGISTER_IMM` of
   DRAW_WATERMARK (`0x26c0`), bits 9:0 = `0x3ff`. On later Meteor Lake steppings and Arrow Lake the same value goes on the
   context list instead.

Indirect context batch, other classes: steps 1 and 2 (timestamp, GPR restore), step 3 on compute engines of DG2-G11, step 4.

Per-context batch:

- Copy engine, versions 12.55 to 12.71 (Wa_16018031267, Wa_16018063123): the copy engine's ECOSKPD (`base + 0x1d0`) is set to
  round-robin blitter scheduling (masked field bits 12:11 = 1), and a dummy `XY_FAST_COLOR_BLT` is run at the end of each restore:
  16 dwords `0x5100000e`, `(index << 22) | 0x3f` with the index of the uncached MOCS entry (9.6, 9.7), `0`, `0x00040001`,
  address of a reserved scratch page in the context's address space (low, high), seven zeros, `0x20004004`, `0x00000010`, `0`.
  Mesa does the equivalent in user space before
  `MI_FLUSH_DW` on the copy engine.
- All engines (xe): store ENGINE_ID to the PPHWSP and mark the context timestamp as "active" so that run time can be sampled.

DG2 compute contexts under GuC submission (Wa_14014475959, Wa_14019159160, Wa_16019325821): after `MI_ARB_ON_OFF` enable at the end
of each job, append `MI_ATOMIC` (inline data, GGTT, CS stall, operation "move") writing 1 to offset `0x540` of the context's PPHWSP,
then `MI_SEMAPHORE_WAIT` (GGTT, poll, "equal") waiting for that location to become 0. The GuC clears it when it has finished the
switch-out processing.

### 10.6 Compute engines and CCS mode

- RCS and all CCS share the EUs, the render forcewake domain and one reset domain: an engine reset of any of them resets all of
  them, and the GuC will ask the kernel to treat the others as victims.
- The hardware splits the DSS into four "compute slices" (quadrants of the DSS mask). `CCS_MODE` (`0x14804`) assigns each compute
  slice to one CCS engine; the default is dynamic balancing, which several hardware bugs (Wa_14019159160 and others) make unusable on
  DG2.
- Fixed mode: set `RCU_MODE` bit 1 (masked) together with bit 0, then write `CCS_MODE`: start from `0xfff` (every 3-bit slice field =
  7 = unassigned); for each compute slice that exists (its quadrant has DSS), store the index of the CCS engine that gets it.
  With one engine exposed, all slices get engine index of the first CCS. With n engines exposed (n must divide the slice count),
  hand the slices out round-robin so every engine gets slices/n of them.
- Changing the mode requires an idle GT and a GT reset. i915 exposes only the first CCS engine on DG2 and assigns all slices to it;
  xe exposes one by default and lets the administrator choose 1, 2 or 4.
- A compute context needs `PIPELINE_SELECT` with the GPGPU pipeline, `STATE_COMPUTE_MODE`, `CFE_STATE` and `STATE_BASE_ADDRESS`
  before the first `COMPUTE_WALKER` (11.3). The render engine also accepts compute commands.

## 11. Rendering and compute state

Every command and structure is listed bit by bit in [XeHPG.Commands.md](XeHPG.Commands.md),
[XeHPG.Commands3D.md](XeHPG.Commands3D.md) and [XeHPG.Structures.md](XeHPG.Structures.md). The 3D pipeline itself (vertex fetch to
pixel output) works as on version 12.0, see [Gen12XeLP.md](Gen12XeLP.md), [Gen11IceLake.md](Gen11IceLake.md) and
[Gen9Skylake.md](Gen9Skylake.md); shader binaries are described in [ExecutionUnitIsa.md](ExecutionUnitIsa.md). This section covers
what is new or different.

### 11.1 Differences from version 12.0 at a glance

| Area | Version 12.5 and later |
|---|---|
| Removed commands | `MEDIA_VFE_STATE`, `MEDIA_CURBE_LOAD`, `MEDIA_INTERFACE_DESCRIPTOR_LOAD`, `GPGPU_WALKER`, `MEDIA_OBJECT*`, `MEDIA_STATE_FLUSH`, `3DSTATE_PUSH_CONSTANT_ALLOC_PS` semantics changed (see below), registers `GT_MODE`, `3D_CHICKEN3` |
| New commands | `CFE_STATE`, `COMPUTE_WALKER`, `STATE_COMPUTE_MODE` additions, `3DSTATE_BTD`, `3DSTATE_MESH_*`, `3DSTATE_TASK_*`, `3DMESH_1D`, `3DMESH_3D`, `3DSTATE_SBE_MESH`, `3DSTATE_CLIP_MESH`, `3DSTATE_URB_ALLOC_*` (replace `3DSTATE_URB_*`), `3DSTATE_TBIMR_TILE_PASS_INFO`, `3DSTATE_CPSIZE_CONTROL_BUFFER`, `3DSTATE_PRIMITIVE_REPLICATION`, `3DSTATE_VFG`, `3DPRIMITIVE_EXTENDED`, `EXECUTE_INDIRECT_DRAW`, `EXECUTE_INDIRECT_DISPATCH`, `XY_BLOCK_COPY_BLT`, `XY_FAST_COLOR_BLT`, `3DSTATE_3D_MODE` additions |
| Tiling | Tile4 and Tile64 only (plus linear and X for display); the surface-state tile mode field encodes 0 linear, 1 Tile64, 2 X, 3 Tile4 (see the `TileMode` field in the structures companion) |
| Texture formats | ASTC and FXT1 are not supported by the hardware any more |
| Scratch space | per-thread scratch is a surface (`SURFTYPE_SCRATCH`, value 6... see enumerations) referenced from `CFE_STATE` / `3DSTATE_*` by a surface-state offset, instead of a scratch base pointer |
| Data port | the LSC ("load/store cache"), with an L1 cache; `L1CacheControl` fields in `STATE_BASE_ADDRESS` and surface state |
| Aux surfaces | allowed: MCS, CCS_E, media compression, HiZ+CCS (with write-through), MCS+CCS, stencil CCS, and depth "ZCS"; no CCS_D and no HiZ without CCS |
| Rasterizer | tile-based immediate mode rendering (TBIMR) |
| Push constants | a null push-constant command sequence is needed with TBIMR (11.7) |

### 11.2 Context initialization batch (what user space programs first)

Mesa's Vulkan driver runs one batch per queue when a device is created; the same state must be set up by any driver before its first
draw or dispatch, because the kernel's default context holds only zeros and workaround values.

Render engine, in this order:

1. `PIPELINE_SELECT` 3D (with the mask bits set; on this family the command also carries the "media sampler DOP clock gate" and
   "systolic mode" fields).
2. `3DSTATE_AA_LINE_PARAMETERS` (zeros), `3DSTATE_DRAWING_RECTANGLE` (min 0,0; max 65535,65535; origin 0,0), `3DSTATE_WM_CHROMAKEY`
   (zeros), `3DSTATE_RASTER` with API mode DX10.1, `3DSTATE_MULTISAMPLE`, `3DSTATE_WM_HZ_OP` (zeros), sample patterns
   (`3DSTATE_SAMPLE_PATTERN`).
3. Registers by `MI_LOAD_REGISTER_IMM` (masked registers: mask bits set for the bits written):
   - `CS_CHICKEN1` (`0x2580`): replay mode = mid-command-buffer preemption (bit 0 = 0 with its mask) and GPGPU preemption level =
     thread group.
   - `FF_MODE2` (`0x6604`): GS timer (bits 31:24) 224, HS timer (bits 15:8) 224, TDS timer (bits 23:16) 4, VS timer (bits 7:0) 0.
   - `CHICKEN_RASTER_1` (`0x6204`): AA line quality fix (with mask).
   - `CHICKEN_RASTER_2` (`0x6208`), version 12.5x/12.7x: TBIMR batch size override, TBIMR open batch enable, TBIMR fast clip (each with
     its mask bit).
   - `COMMON_SLICE_CHICKEN3` (`0x7304`): state cache performance fix disabled (with mask), when border colours are shared between
     state heaps.
   - `L3SQCREG5` (`0xb158`): partial-write merge timer initial value `0x7f`, compressible, coherent and cross-tile partial-write merge
     enabled.
   - On Meteor Lake/Arrow Lake: the aux table base (9.9).
4. `PIPE_CONTROL` with CS stall and render target cache flush, then `STATE_BASE_ADDRESS` (11.4).
5. `3DSTATE_BTD` if ray tracing is used (11.5).
6. `3DSTATE_BINDING_TABLE_POINTERS_*` for all five stages (zero), to give them defined values.
7. An empty `3DSTATE_CPSIZE_CONTROL_BUFFER` (null coarse-pixel control surface).
8. `STATE_COMPUTE_MODE`: pixel async compute thread limit disabled, Z-pass async compute thread limit "max 60" (each with its 3-bit
   mask = 7); on Meteor Lake/Arrow Lake also Z async throttle = "defer to pixel async compute thread limit" (mask 3).
9. `3DSTATE_MESH_CONTROL` and `3DSTATE_TASK_CONTROL` (zeros: mesh and task disabled).
10. `CFE_STATE` with maximum number of threads = compute threads per DSS (112) * number of DSS.
11. `3DSTATE_3D_MODE`: write the bits needed with their masks (Arrow Lake H: RCC RHWO optimization disable, Wa_14024015672).
12. `MI_BATCH_BUFFER_END`.

Compute engine: `PIPELINE_SELECT` GPGPU; aux table base for the compute engine on Meteor Lake/Arrow Lake; on DG2 the workaround
`PIPE_CONTROL` (CS stall, untyped data-port cache flush, HDC pipeline flush; Wa_14015782607) and on ATS-M a `PIPE_CONTROL` that
invalidates state, constant, texture and instruction caches as well; `STATE_COMPUTE_MODE` as above; the `L3SQCREG5` write,
`PIPE_CONTROL`, `STATE_BASE_ADDRESS`, `3DSTATE_BTD`, `CS_CHICKEN1` as for render; `CFE_STATE`.

Copy and video engines need only the aux table base on aux-map platforms.

### 11.3 Compute: CFE_STATE and COMPUTE_WALKER

`CFE_STATE` ("compute front end", 6 dwords) replaces `MEDIA_VFE_STATE`: it sets the maximum number of threads, the scratch surface
(a surface-state offset, bits 31:10 of dword 1, relative to the surface state base) and a few dispatch controls.

`COMPUTE_WALKER` (39 dwords) carries everything about one dispatch inline; there is no separately loaded interface descriptor or
CURBE. Fields a driver fills (names as in the commands companion):

| Field | Value |
|---|---|
| Indirect Parameter Enable | 1 for an indirect dispatch: the group counts are then taken from the registers `GPGPU_DISPATCHDIMX/Y/Z` (`0x2500`, `0x2504`, `0x2508`), which the batch loads from memory with `MI_LOAD_REGISTER_MEM` first |
| Predicate Enable | honour `MI_PREDICATE` |
| Systolic Mode Enable | 1 if the kernel uses the dot-product accumulate (DPAS) instructions (DG2, Arrow Lake H) |
| SIMD Size, Message SIMD | 0 = SIMD8, 1 = SIMD16, 2 = SIMD32 (dispatch width / 16) |
| Generate Local ID, Emit Local | 3-bit mask of X, Y, Z when the hardware generates local invocation IDs in r1..; walk order and tile layout select the ID layout |
| Local X/Y/Z Maximum | local group size - 1 |
| Thread Group ID Starting X/Y/Z | base group |
| Thread Group ID X/Y/Z Dimension | number of groups (end, exclusive) |
| Execution Mask | which SIMD channels run in the last thread of a group: if `group_size mod simd` = r is non-zero, `(1 << r) - 1`, else all ones for the SIMD width (`0xffffffff >> (32 - simd)`) |
| Emit Inline Parameter | 1 to deliver the 8 inline dwords in the thread payload |
| Inline Data (8 dwords) | free for the driver; Mesa passes the push-constant address and group counts |
| Indirect Data Start Address / Length | cross-thread constant data, offset from the indirect-object base (general state on later families), 64-byte aligned |
| Post Sync | optional write of a timestamp or immediate after completion (destination address, MOCS, operation) |
| Interface Descriptor (embedded `INTERFACE_DESCRIPTOR_DATA`, 8 dwords) | Kernel Start Pointer (offset from the instruction base), Sampler State Pointer and count, Binding Table Pointer and entry count (at most 31), Number of Threads in GPGPU Thread Group = ceil(group size / SIMD width), Shared Local Memory Size (encoding below), Preferred SLM Allocation Size, Number Of Barriers (0 or 1 means barriers used), thread preemption disable |

Shared local memory size encoding: 0 = none, 1 = 1 KiB, 2 = 2 KiB, 3 = 4 KiB, 4 = 8 KiB, 5 = 16 KiB, 6 = 32 KiB, 7 = 64 KiB (round
the requirement up to a power of two, at least 1 KiB; code = log2(size in KiB) + 1). `Preferred SLM Allocation Size` is a separate
hint: 8 = 0, 9 = 16 KiB, 10 = 32 KiB, 11 = 64 KiB, 12 = 96 KiB, 13 = 128 KiB, 14 = 192 KiB, 15 = 256 KiB per DSS.

Thread payload, preemption: Mesa selects thread-group preemption (CS_CHICKEN1) and does not enable mid-thread preemption.

Around dispatches: when switching a context between 3D and GPGPU work, emit `PIPE_CONTROL` flushes and then `PIPELINE_SELECT`
(DG2: with state cache invalidate first, Wa_16013063087). After `STATE_BASE_ADDRESS` changes emit `PIPE_CONTROL` with texture, constant
and state cache invalidate (plus instruction cache invalidate on DG2-G11, Wa_16013000631).

### 11.4 STATE_BASE_ADDRESS

22 dwords on this family. In addition to the older bases (general state, surface state, dynamic state, indirect object,
instruction, bindless surface state, bindless sampler state, each with a modify-enable bit, a MOCS and where applicable a size in
4 KiB pages) it has the `L1 Cache Control` field (dword 3 bits 25:23: 0 = WBP, 1 = uncached, 2 = write-back, 3 = write-through,
4 = write-streaming; Mesa uses write-back) and the stateless data-port MOCS. Notes:

- The binding table pool (`3DSTATE_BINDING_TABLE_POOL_ALLOC`) must be programmed on this family; binding table pointers are
  offsets from the binding table pool base, and the surface-state offsets inside a binding table are relative to the surface state
  base. Mesa points the pool at the surface-state heap.
- Bindless surface state size is in entries of 64 bytes minus one.
- The kernel sets "indirect state base address override" in SAMPLER_MODE so that sampler border-colour pointers are relative to the
  dynamic state base even when bindless samplers are used.
- All addresses are 48-bit canonical GPU virtual addresses.

### 11.5 Ray tracing

The ray tracing hardware has three parts: a traversal unit per DSS that walks acceleration structures (BVHs) and intersects boxes and
triangles, *bindless thread dispatch* (BTD), which starts shader threads from a table of shader records instead of a pipeline
stage, and a set of memory structures that the driver lays out. This section covers the structures a driver allocates and
programs, the acceleration structure format, and the memory records and messages that shaders exchange with the traversal
hardware; the instruction encoding itself is in [ExecutionUnitIsa.md](ExecutionUnitIsa.md).

**3DSTATE_BTD** (6 dwords, render and compute engines), once per context:

| Field | Value |
|---|---|
| Header (dword 0) | command type 3, subtype 0, opcode 1 (non-pipelined), sub-opcode 6, length 4 |
| Dispatch Timeout Counter (dword 1 bits 1:0) and its extension (bits 6:5) | how long the bindless thread dispatcher waits to fill a SIMD dispatch before it sends a partial wave. The extension is the high two bits and the counter the low two bits of a 4-bit value v; the wait is (v + 1) * 128 clocks, so 0 = 128 clocks up to 15 = 2048 clocks. Mesa's default (drirc option `anv_rt_dispatch_timeout`, 128) gives 0; the compute runtime writes 0 |
| AMFS mode (dword 1 bits 4:3) | 0 normal, 1 touch, 2 backfill, 3 fallback; everyone uses 0 |
| Per DSS Memory Backed Buffer Size (dword 2 bits 2:0) | size code of the per-DSS BTD FIFO: 0 = 2 KiB, 1 = 4 KiB, 2 = 8 KiB, 3 = 16 KiB, 4 = 32 KiB, 5 = 64 KiB, 6 = 128 KiB; Mesa and the compute runtime use 6 |
| Memory Backed Buffer Base Pointer (bits 63:10 of dwords 2-3) | address of the BTD FIFO buffer, 1 KiB aligned: the per-DSS size times the DSS ID bound (highest possible DSS number + 1) |
| Scratch Space Buffer (dword 4 bits 31:10) | surface-state offset of the scratch surface for bindless threads, in 64-byte units (the value is offset >> 6, so the offset is 64-byte aligned) |
| dword 5 | reserved |

The size codes, the AMFS mode names and the alignments are those of the version 12.55 command definition in the Intel compute
runtime (intel/compute-runtime `shared/source/generated/xe_hpg_core/hw_cmds_generated_xe_hpg_core.inl`, `3DSTATE_BTD`); they
agree with Mesa's `genxml/xe2.xml` for the successor family. The dispatch-timeout encoding is from Mesa
(`vulkan/anv_genX.h`, `anv_get_btd_dispatch_timeout_counter`, which converts a clock count to the 4-bit value with
v = ceil(clamp(clocks, 128, 2048) / 128) - 1; the accepted drirc values are checked in `anv_physical_device.c`). The successor
family changes the field to 3 bits at 2:0 with a different scale (64, 128, 192, 256, 512, 1024, 2048, 4096 clocks, `genxml/xe2.xml`);
do not mix the two.

**BINDLESS_SHADER_RECORD** (8 bytes): bits 2:0 offset to local arguments (in 8-byte units, counted from the start of this
record), bit 3 push-constant enable (when set, the hardware pushes 8 dwords taken from the local arguments into the thread's
registers), bit 4 dispatch mode (0 = SIMD16, 1 = SIMD8), bit 5 reserved, bits 31:6 kernel start pointer (offset from the
instruction base, 64-byte aligned); dword 1 unused (intel-graphics-compiler `IGC/AdaptorCommon/RayTracing/RTStackFormat.h`,
`KSP`/bindless shader record definitions; Mesa leaves bit 3 clear).

**Shader binding table handles** (32 bytes each, what the application copies into its shader binding tables):

| Handle | Bytes 0-7 | Bytes 8-15 | Rest |
|---|---|---|---|
| general (raygen, miss, callable) | shader record | 0 | 0 |
| triangle hit group | closest-hit record | any-hit record | 0 |
| procedural hit group | closest-hit record | intersection record | 0 |

**RT_DISPATCH_GLOBALS** (80 bytes, 64-byte aligned; Mesa aligns to 256), one per trace call, read by the hardware and by shaders:

| Dword | Field |
|---|---|
| 0-1 | Mem Base Address: start of the hardware ray stacks (see scratch layout) |
| 2-3 | Call Stack Handler: a shader record run when a shader returns with an empty stack (a trivial "return" shader) |
| 4 | Async RT Stack Size, in 64-byte units |
| 5 (bits 15:0) | Num DSS RT Stacks: stack IDs per DSS |
| 6 (bits 2:0) | Max BVH Levels: 2 (top level + bottom level) |
| 7 (bit 0) | Flags: 1 = depth test is less-or-equal |
| 8-9 | Hit Group Table: bits 47:0 base address, bits 63:48 (dword 9 bits 31:16) stride |
| 10-11 | Miss Group Table: same layout |
| 12 | SW Stack Size, in 64-byte units |
| 13, 14, 15 | Launch Width, Height, Depth |
| 16-17 | Callable Group Table: same layout as hit group table |
| 18-19 | Resume Shader Table: address of an array of shader records for resume shaders |

**Scratch memory layout** for ray tracing pipelines (`brw_rt.h`): with `N = number of DSS IDs * stack IDs per DSS`:

| Region | Start | Size |
|---|---|---|
| hot zones | 0 | 16 bytes * N (software: current stack offset and the 3-D launch ID of each stack) |
| hardware ray stacks | 16 * N (the Mem Base Address) | N * stride, stride = 320 bytes rounded to 64: hit info 2 * 32, ray 2 * 64 (one per BVH level), traversal stack 2 * 32, then 2 * 32 bytes of hit attribute data |
| software stacks | after that | N * software stack size (rounded to 64; if it is a power of two larger than 64, add 64) |

Stack IDs per DSS: 2048 for ray queries in Mesa; hwconfig key 46 gives the hardware's number of RT stacks per DSS. i915's
tuning sets `RT_CTRL` (`0xe530`, MCR) bits 6:5 = 2 (512 stack IDs, "STACKID_CTRL_512") on DG2 and on 12.70-12.74; the xe driver
leaves the field at its reset value on this family (its RT_CTRL entries are for version 20 and later).

Ray queries (inline tracing from any shader stage) use a separate buffer: the hardware computes offsets downwards from Mem Base
Address, so the globals point at the end of the buffer; stack size = 256 bytes (2 * 32 hit + 2 * (64 + 32) per level) / 64 units;
buffer size = scratch IDs * 32 (max SIMD) * 256 bytes.

**Tracing**: a `COMPUTE_WALKER` on the render or compute engine runs a small "raygen trampoline" compute kernel whose 8 inline dwords
hold: the address of RT_DISPATCH_GLOBALS (8 bytes), the address of the raygen shader record (8 bytes), a flag for indirect launches,
and log2 of the local group size in X, Y, Z. The trampoline computes each launch ID, writes the hot zone, and spawns the raygen shader
through BTD. The local group shape is chosen per launch: start from x = 8 and y = 64 (x = 256, y = 1 for a launch of height 1) and
halve them until the group fits the thread limits of the trampoline kernel; the walker's group counts are the launch size divided by
that shape, rounded up.

**Acceleration structure (BVH) format** consumed by the traversal hardware (`vulkan/bvh/anv_bvh_defines.h`, `encode.comp`). All nodes
are 64 bytes (an instance leaf is two blocks); child links are offsets in 64-byte blocks.

Header (256 bytes, driver-defined except that the root node must be at byte offset 256 of the structure): bounding box (6 floats),
copy dispatch size (3 dwords), compacted size, serialization size, size, instance count, self pointer (all 64 bit), a 64-bit-RT flag,
offset of the instance-leaf pointer array, root flags, padding.

Internal node (64 bytes, up to 6 children):

| Byte | Field |
|---|---|
| 0-11 | `lower[3]`: float origin of the quantization grid |
| 12-15 | child block offset: signed offset from this node to its first child, in 64-byte blocks |
| 16 | node type of the children: 0 = internal/mixed, 1 = instance, 3 = procedural, 4 = quad |
| 17 | padding |
| 18, 19, 20 | `exp_x`, `exp_y`, `exp_z`: signed exponents; the grid cell is 2^(exp - 8) |
| 21 | node mask (ray mask filter, `0xff`) |
| 22-27 | per child, one byte: bits 1:0 block increment (size of this child in blocks: 1, or 2 for an instance leaf), bits 5:2 "start primitive" when all children are leaves of the node's type, or the child's type when the node type is mixed (0 internal, 1 instance, 3 procedural, 4 quad, 7 = invalid/unused slot), bits 7:6 zero |
| 28-33, 34-39 | `lower_x[6]`, `upper_x[6]`: quantized bounds, 8 bit |
| 40-45, 46-51 | `lower_y[6]`, `upper_y[6]` |
| 52-57, 58-63 | `lower_z[6]`, `upper_z[6]` |

Quantization: `q_lower = clamp(floor((bound_min - lower) * 2^(8 - exp)), 0, 255)`, `q_upper = clamp(ceil((bound_max - lower) *
2^(8 - exp)), 0, 255)`, with `exp` chosen per axis so that the node extent fits in 8 bits (from `frexp` of the extent). An unused child
slot has lower_x = 0x80 and upper_x = 0 (lower greater than upper marks it invalid). Children of one node are consecutive in memory,
at `this + 64 * child_block_offset`, each advanced by its block increment.

Primitive leaf descriptor (first 8 bytes of quad and procedural leaves):

| Dword | Bits | Field |
|---|---|---|
| 0 | 23:0 | shader index (hit group index of the geometry) |
| 0 | 31:24 | geometry ray mask (`0xff`) |
| 1 | 23:0 | geometry index |
| 1 | 27:24 | leaf sub-type (0 for both quad and procedural leaves) |
| 1 | 28 | reserved |
| 1 | 29 | disable opacity culling (Mesa leaves it 0) |
| 1 | 30 | geometry is opaque |
| 1 | 31 | reserved |

Mesa writes the shader index equal to the geometry index.

Quad leaf (64 bytes): descriptor; `prim_index0` (dword 2): primitive index of the first triangle; dword 3: bits 15:0 delta from that
to the second triangle's primitive index, bits 17:16, 19:18, 21:20 the vertex indices j0, j1, j2 of the second triangle within the
four vertices, bit 22 "last quad in leaf", bits 31:23 reserved; then four vertices of three floats each (bytes 16
to 63: the three vertices of the first triangle, then the extra vertex of the second). A single triangle is stored with delta 0,
the second triangle's indices all 0 and the fourth vertex unused.

A leaf may consist of several consecutive 64-byte quad blocks: the traversal unit intersects each block in turn and stops after
the one whose "last" bit is set, so every block of a leaf except the final one has the bit clear. The parent's per-child block
increment (2 bits: 1 to 3 blocks) gives the size of the leaf, and the MemHit field "index of the hit primitive inside the leaf"
(dword 3 bits 23:20) identifies the hit triangle within the leaf list (IGC `RTStackFormat.h`: the `QuadLeaf` "last" bit marks the last triangle of a leaf list,
and the internal-node child data carries the block increment). Mesa always writes one quad per leaf with "last" set.

Procedural leaf (64 bytes): descriptor; dword 2 is not read by the hardware: bits 3:0 number of primitives stored, and a "last" bit
per primitive counted down from bit 31 (Mesa stores one primitive per leaf: value `0x80000001`); then up to 13 primitive indices
(dwords 3 to 15). The traversal hardware hands a procedural leaf to the intersection shader, which reads the primitive index.

Instance leaf (128 bytes):

| Bytes | Field |
|---|---|
| 0-3 | bits 23:0 shader index (unused: 0), bits 31:24 instance mask |
| 4-7 | bits 23:0 instance contribution to the hit group index, bits 28:24 zero, bit 29 disable opacity culling, bit 30 opaque (Mesa sets it when the instance is forced opaque), bit 31 zero |
| 8-15 | bits 47:0 address of the root node of the bottom-level BVH (its header address + 256), bits 55:48 instance flags (`0x01` triangle cull disable, `0x02` front face counter-clockwise, `0x04` force opaque, `0x08` force non-opaque; Mesa also defines `0x40` "all AABB"), bits 63:56 zero. Mesa adds "force opaque" itself when neither force flag is given and the bottom-level structure holds only opaque geometry |
| 16-51 | world-to-object matrix columns vx, vy, vz (9 floats) |
| 52-63 | object-to-world translation p (3 floats) |
| 64-71 | address of the bottom-level BVH (its header) |
| 72-75 | instance ID (application's custom index) |
| 76-79 | instance index |
| 80-115 | object-to-world matrix columns vx, vy, vz |
| 116-127 | world-to-object translation p |

The layouts above are those Mesa writes for hardware of version 12.5 to 20. Memory order inside a structure: the 256-byte header,
then the root node at offset 256 followed by internal nodes and leaves interleaved, then (top-level structures only) an array of
64-bit pointers to all instance leaves, then driver-private maps used for updates and copies.

**Run-time structures shared between shaders and the traversal hardware** (`compiler/brw/brw_nir_rt_builder.h`, `brw_rt.h`). The
hardware finds everything from RT_DISPATCH_GLOBALS, the DSS number and a stack ID; software must use the same formulas.

*DSS ID*: slice number * 4 + dual-subslice number, taken from the EU state register `sr0` (bits 13:11 slice, bits 10:9 dual
subslice on this family, i.e. `(sr0 >> 9) & 0x1f`). *Asynchronous stack ID*: `DSS ID * Num DSS RT Stacks + stack ID`, where the stack
ID is the per-DSS ID the hardware hands to a bindless thread (in the thread payload, below).

*Asynchronous (pipeline) ray stack*, one per stack ID:

`stackBase = Mem Base Address + (DSS ID * Num DSS RT Stacks + stack ID) * Async RT Stack Size * 64`

| Offset | Size | Content |
|---|---|---|
| 0 | 32 | MemHit, committed hit |
| 32 | 32 | MemHit, potential (uncommitted) hit |
| 64 | 64 | MemRay for BVH level 0 (world / top level) |
| 128 | 64 | MemRay for BVH level 1 (object / bottom level) |
| 192 | 64 | two traversal stacks of 32 bytes (one per BVH level), written by the hardware |
| 256 | 32 | software: hit attributes of the committed hit (Mesa's convention) |
| 288 | 32 | software: hit attributes of the potential hit |

Traversal stack (32 bytes, `MemTravStack` in IGC `RTStackFormat.h`); software never writes it except by asking for a fresh
traversal (trace control "initial" or "instance", below), but a driver that saves and restores ray state (for example to migrate a
stack) must keep it intact:

| Bytes | Bits | Field |
|---|---|---|
| 0-7 | 4:0 | current depth in the restart trail |
| 0-7 | 33:5 | restart trail, low 29 bits |
| 0-7 | 62:34 | restart trail, middle 29 bits |
| 0-7 | 63 | last-child flag of short-stack entry 0 |
| 8-11 | 28:0 | restart trail, high 29 bits |
| 8-11 | 31:29 | last-child flags of short-stack entries 1, 2, 3 |
| 12-27 | 4 dwords | short stack, 4 entries: bits 30:0 signed offset of the node relative to the BVH root, in 64-byte blocks; bit 31 "last child" |
| 28-31 | 4 bytes | node info per short-stack entry: bits 2:0 node type, bit 3 "parent" (a culled entry where one parent node stands in for several children), bits 7:4 current primitive inside the leaf |

IGC carries two overlapping definitions of the first 12 bytes (three restart-index dwords, or the bit fields above); both describe
the same 96 bits. The restart trail is how the hardware resumes traversal after a shader returns with "continue" or "commit".

*Synchronous (ray query) stack*, 256 bytes, same internal order (two MemHit, two MemRay, two traversal stacks), addressed downwards:

`syncBase = Mem Base Address - (DSS ID * Num DSS RT Stacks + SyncStackID + 1) * 256`

`SyncStackID` is 11 bits: bits 3:0 the SIMD lane, bits 6:4 the EU thread number (`sr0` bits 2:0), bits 8:7 `sr0` bits 5:4, bit 9
`sr0` bit 8, bit 10 `sr0` bit 7 (the four EU-number bits of this family's state register). A SIMD32 shader uses a second
RT_DISPATCH_GLOBALS, placed 128 bytes after the first, for lanes 16 to 31; Mesa points the two at the two halves of the ray query
buffer (each Mem Base Address at the end of its half).

*Hot zone* (software, 16 bytes per asynchronous stack ID, placed just below Mem Base Address): address = `Mem Base Address -
16 * (DSS ID bound * Num DSS RT Stacks) + 16 * asynchronous stack ID`; dword 0 = current software stack offset in bytes, dwords 1
to 3 = the launch ID. *Software stack* of a stack ID: `Mem Base Address + (DSS ID bound * Num DSS RT Stacks) * Async RT Stack Size
* 64 + asynchronous stack ID * SW Stack Size * 64`; the first 16 bytes of every frame hold the address of the resume shader record
(offset 0) and the call-data (payload) pointer (offset 8).

MemRay (64 bytes), written by the shader before a trace:

| Byte | Field |
|---|---|
| 0-11 | origin x, y, z (float) |
| 12-23 | direction x, y, z (float) |
| 24, 28 | t near, t far (float) |
| 32-37 | root node address, 48 bits (acceleration structure address + 256) |
| 38-39 | ray flags, 16 bits: `0x1` force opaque, `0x2` force non-opaque, `0x4` terminate on first hit, `0x8` skip closest-hit shader, `0x10` cull back-facing triangles, `0x20` cull front-facing triangles, `0x40` cull opaque, `0x80` cull non-opaque, `0x100` skip triangles, `0x200` skip procedural |
| 40-45 | hit group shader record base address, 48 bits (hit group table base + SBT offset * stride) |
| 46-47 | hit group shader record stride in bytes |
| 48-53 | miss shader record address, 48 bits |
| 54-55 | bits 11:8: shader index multiplier (the SBT stride argument of the trace call), other bits zero |
| 56-61 | instance leaf address, 48 bits (software writes 0 in the level-0 ray; shaders read the object-space ray and the instance leaf address from the level-1 record after a hit inside an instance) |
| 62-63 | ray mask in the low 8 bits |

A ray query stores only bytes 0 to 39 and 56 to 63.

MemHit (32 bytes), written by the hardware:

| Dword | Bits | Field |
|---|---|---|
| 0 | 31:0 | t: hit distance (float) |
| 1, 2 | 31:0 | u, v: barycentric coordinates (float). For a procedural hit Mesa's intersection lowering keeps the hit kind in dword 1 |
| 3 | 15:0 | primitive index delta (add to the leaf's first primitive index for the second triangle of a quad) |
| 3 | 16 | valid: there is a hit |
| 3 | 19:17 | leaf type (node type of the leaf: 3 procedural, 4 quad) |
| 3 | 23:20 | index of the hit primitive inside the leaf |
| 3 | 26:24 | BVH level of the hit |
| 3 | 27 | front face (also carries the opaque flag into an intersection shader) |
| 3 | 28 | done: synchronous traversal has finished |
| 3 | 31:29 | unused |
| 4-5 | 41:0 | primitive leaf address / 64 |
| 4-5 | 63:42 | low 22 bits of the hit group record pointer of the hit (Mesa masks these bits off and does not use them) |
| 6-7 | 41:0 | instance leaf address / 64 |
| 6-7 | 63:42 | high 22 bits of the hit group record pointer |

The two 22-bit halves hold the pointer to the hit group shader record of the hit triangle or procedural. IGC
(`RTStackFormat.h`, `MemHit<Xe>`) describes both halves as counted in 16-byte units, which makes the address
((high << 22) | low) * 16; the field comment in Mesa (`compiler/brw/brw_nir_rt_builder.h`, quoting the same hardware
specification) gives 16-byte units for the low half but 32-byte units for the high half. The two disagree and neither driver
or compiler reads the field (Mesa computes the record address itself from the shader binding table), so a driver does not
need it; how the hardware derives the value is not stated by either source. Do not rely on it.

To turn a leaf field into an address: multiply the 64-bit pair by 64, keep the low 48 bits and sign-extend from bit 47. Committing a
potential hit from software (any-hit or intersection shader accepting): copy the 32 bytes at offset 32 to offset 0 with the valid
bit set. A ray query is initialized by writing 0 to dword 3 of both MemHit records, and software marks it finished by setting bit 28
of dword 3 of the potential hit.

**Shader messages** (the instruction encoding of `send` is in [ExecutionUnitIsa.md](ExecutionUnitIsa.md)). Both have no header;
descriptor bit 8 is the SIMD mode (0 = SIMD8, 1 = SIMD16) and bits 17:14 the message type.

| Message | Shared function | Type | First payload | Second payload |
|---|---|---|---|---|
| trace ray | 8 (ray trace accelerator) | 0 | one register: dwords 0-1 = address of RT_DISPATCH_GLOBALS, dword 4 = 1 for a synchronous (ray query) trace | one dword per lane: bits 2:0 BVH level, bits 10:8 control (0 initial, 1 instance, 2 commit, 3 continue), bits 26:16 stack ID (asynchronous only; at most 2047) |
| bindless spawn | 7 (bindless thread dispatch) | 1 | two registers: dwords 0-1 of the first = global argument address (the RT_DISPATCH_GLOBALS address the new thread receives); the second = stack IDs, one 16-bit word per lane | one 64-bit shader record address per lane (the address of a BINDLESS_SHADER_RECORD) |
| bindless retire | 7 | 1 | as spawn, but dword 0 of the first register = 1 (release the stack ID) | zeros |

Trace-ray control values (IGC `RTStackFormat.h`, `TraceRayCtrl`; the payload dword has bits 2:0 BVH level, 10:8 control and a
12-bit stack ID field at bits 27:16, of which Mesa uses 11 bits):

| Value | Name | What the hardware loads before it traverses |
|---|---|---|
| 0 | initial | initializes the committed hit and the traversal state (a new ray from the top) |
| 1 | instance | loads the committed hit, initializes the traversal state: a fresh traversal that keeps the closest hit found so far. Used for software-driven instancing in ray queries: software writes a new MemRay (origin, direction, t range, mask, flags, root node = the bottom-level structure's address + 128) into the ray record of the next BVH level (current level + 1), then sends the trace with control 1 and that level in bits 2:0, and traversal starts from that record's root (IGC `IGC/BiFModule/Languages/OpenCL/Raytracing/IBiF_intel_rt_production.cl`, `intel_ray_query_forward_ray`). Mesa does not use it |
| 2 | commit | loads the potential hit and the traversal state: the potential hit is accepted and traversal resumes where it stopped |
| 3 | continue | loads the committed hit and the traversal state: the potential hit is rejected and traversal resumes |
| 5 | none | illegal |

An asynchronous trace ends the calling thread: the hardware later spawns the any-hit, intersection, closest-hit or miss shader
through BTD with the same stack ID, using the hit group and miss records stored in the ray. Before either message the shader must
make its writes to the stacks visible (a memory fence on the data port).

**Bindless thread payload**: r0 = thread header (dword 3 bits 3:0 = shader type for hit shaders: 0 any-hit, 1 closest-hit, 2 miss,
3 intersection); r1 = stack IDs, one 16-bit word per lane; r2 = inline data: dwords 0-1 the global argument pointer, dwords 2-3 the
local argument pointer (the application's shader-record data that follows the handle in the shader binding table entry). The
hardware computes it as the address of the BINDLESS_SHADER_RECORD it dispatched from plus 8 times its "offset to local arguments"
field (IGC `RTStackFormat.h`). Since the handles are 32 bytes and the local data starts right after the handle, Mesa
(`vulkan/genX_shader.c`) writes offset 4 (32 bytes) into the general and closest-hit records, which sit at byte 0 of the handle,
and offset 3 (24 bytes) into the any-hit and intersection records, which sit at byte 8; both resolve to handle + 32. End of a
shader: a raygen shader sends "retire", which frees
the stack ID; a callable, miss or closest-hit shader loads the resume record address from its stack frame and spawns it; an
any-hit shader commits the hit and sends a trace ray with control "commit" (or "continue" to reject it); an intersection shader
does the same after writing the potential hit. The Call Stack Handler of RT_DISPATCH_GLOBALS is a shader that does nothing but
the return sequence. On this family the hardware skips a missing (null) any-hit shader by itself and goes on to the closest-hit
shader; bit 10 of `RT_CTRL` (`0xe530`) turns that check off, and the Linux driver sets it only from version 20 on.

Mesa places its push constants 128 bytes after RT_DISPATCH_GLOBALS in the same allocation, and uses the Resume Shader Table field of
the ray-query globals to carry the address of its shadow ray-query buffer (the hardware does not use that field for synchronous
traces).

### 11.6 Surfaces: Tile4, Tile64, compression

**Tile4**: 4 KiB tiles, 128 bytes wide by 32 rows. Byte offset of (u, v) inside a tile (u = byte column 0..127, v = row 0..31), from
bit 11 down to bit 0:

`v4 v3 u6 v2 u5 u4 v1 v0 u3 u2 u1 u0`

**Tile64**: 64 KiB tiles. Offset bits 15..0 inside a tile, by format size (u = byte column, v = row, s = sample index, r = depth
slice):

| Surface | Bit 15 ... bit 0 |
|---|---|
| 2D, 128 and 64 bpp | `v5 u9 u8 u7 v4 v3 u6 v2 u5 u4 v1 v0 u3 u2 u1 u0` |
| 2D, 32 and 16 bpp | `v6 v5 u8 u7 v4 v3 u6 v2 u5 u4 v1 v0 u3 u2 u1 u0` |
| 2D, 8 bpp | `v7 v6 v5 u7 v4 v3 u6 v2 u5 u4 v1 v0 u3 u2 u1 u0` |
| 2D, 128/64 bpp, 2x MSAA | `v5 u8 u7 u6 v4 v3 u5 v2 s0 u4 v1 v0 u3 u2 u1 u0` |
| 2D, 32/16 bpp, 2x MSAA | `v6 v5 u7 u6 v4 v3 u5 v2 s0 u4 v1 v0 u3 u2 u1 u0` |
| 2D, 8 bpp, 2x MSAA | `v7 v6 v5 u6 v4 v3 u5 v2 s0 u4 v1 v0 u3 u2 u1 u0` |
| 2D, 128/64 bpp, 4x/8x/16x MSAA | `v4 u8 u7 u6 v3 v2 u5 s1 s0 u4 v1 v0 u3 u2 u1 u0` |
| 2D, 32/16 bpp, 4x/8x/16x MSAA | `v5 v4 u7 u6 v3 v2 u5 s1 s0 u4 v1 v0 u3 u2 u1 u0` |
| 2D, 8 bpp, 4x/8x/16x MSAA | `v6 v5 v4 u6 v3 v2 u5 s1 s0 u4 v1 v0 u3 u2 u1 u0` |
| 3D, 128 and 64 bpp | `r3 r2 v3 u7 u6 u5 r1 v2 r0 u4 v1 v0 u3 u2 u1 u0` |
| 3D, 32 bpp | `r3 r2 v4 u6 v3 u5 r1 v2 r0 u4 v1 v0 u3 u2 u1 u0` |
| 3D, 16 bpp | `r4 r3 r2 v4 v3 u5 r1 v2 r0 u4 v1 v0 u3 u2 u1 u0` |
| 3D, 8 bpp | `r4 r3 r2 u5 v4 v3 r1 v2 r0 u4 v1 v0 u3 u2 u1 u0` |

For 8x and 16x MSAA only two sample bits are inside the tile; the remaining samples are in further tiles. Depth and stencil with
MSAA use the interleaved layout and the 1x table. Tile64 is the tiling that supports mip tails and is required for sparse/tiled
resources.

**Tile64 mip tail.** From level `Mip Tail Start LOD` (a `RENDER_SURFACE_STATE` field) on, all remaining mip levels of a
single-sampled 2D or 3D surface are packed into one 64 KiB tile, which takes the place of level `start` in the normal mip layout
of each array slice; level `start + n` sits in slot n at a fixed offset from the tile's origin. The offsets below are in surface elements
(pixels, or blocks of a block-compressed format), by bits per
element (`src/intel/isl/isl.c`). 1D surfaces (always linear) and multisampled surfaces have no mip tail.

2D surfaces, (x, y):

| Slot | 128 bpp | 64 bpp | 32 bpp | 16 bpp | 8 bpp |
|---|---|---|---|---|---|
| 0 | (32, 0) | (64, 0) | (64, 0) | (128, 0) | (128, 0) |
| 1 | (0, 32) | (0, 32) | (0, 64) | (0, 64) | (0, 128) |
| 2 | (16, 0) | (32, 0) | (32, 0) | (64, 0) | (64, 0) |
| 3 | (0, 16) | (0, 16) | (0, 32) | (0, 32) | (0, 64) |
| 4 | (8, 0) | (16, 0) | (16, 0) | (32, 0) | (32, 0) |
| 5 | (4, 8) | (8, 8) | (8, 16) | (16, 16) | (16, 32) |
| 6 | (0, 12) | (0, 12) | (0, 24) | (0, 24) | (0, 48) |
| 7 | (0, 8) | (0, 8) | (0, 16) | (0, 16) | (0, 32) |
| 8 | (4, 4) | (8, 4) | (8, 8) | (16, 8) | (16, 16) |
| 9 | (4, 0) | (8, 0) | (8, 0) | (16, 0) | (16, 0) |
| 10 | (0, 4) | (0, 4) | (0, 8) | (0, 8) | (0, 16) |
| 11 | (0, 0) | (0, 0) | (0, 0) | (0, 0) | (0, 0) |
| 12 | (1, 0) | (2, 0) | (0, 4) | (0, 4) | (0, 4) |
| 13 | (2, 0) | (4, 0) | (4, 0) | (8, 0) | (0, 8) |
| 14 | (3, 0) | (6, 0) | (4, 4) | (8, 4) | (0, 12) |

3D surfaces, (x, y, z):

| Slot | 128 bpp | 64 bpp | 32 bpp | 16 bpp | 8 bpp |
|---|---|---|---|---|---|
| 0 | (8, 0, 0) | (16, 0, 0) | (16, 0, 0) | (16, 0, 0) | (32, 0, 0) |
| 1 | (0, 8, 0) | (0, 8, 0) | (0, 16, 0) | (0, 16, 0) | (0, 16, 0) |
| 2 | (0, 0, 8) | (0, 0, 8) | (0, 0, 8) | (0, 0, 16) | (0, 0, 16) |
| 3 | (4, 0, 0) | (8, 0, 0) | (8, 0, 0) | (8, 0, 0) | (16, 0, 0) |
| 4 | (0, 4, 0) | (0, 4, 0) | (0, 8, 0) | (0, 8, 0) | (0, 8, 0) |
| 5 | (2, 0, 4) | (4, 0, 4) | (4, 0, 4) | (0, 4, 8) | (0, 4, 8) |
| 6 | (1, 0, 4) | (2, 0, 4) | (0, 4, 4) | (0, 0, 12) | (0, 0, 12) |
| 7 | (0, 0, 4) | (0, 0, 4) | (0, 0, 4) | (0, 0, 8) | (0, 0, 8) |
| 8 | (3, 0, 0) | (6, 0, 0) | (4, 4, 0) | (0, 4, 4) | (0, 4, 4) |
| 9 | (2, 0, 0) | (4, 0, 0) | (4, 0, 0) | (0, 4, 0) | (0, 4, 0) |
| 10 | (1, 0, 0) | (2, 0, 0) | (0, 4, 0) | (0, 0, 4) | (0, 0, 4) |
| 11 | (0, 0, 0) | (0, 0, 0) | (0, 0, 0) | (0, 0, 0) | (0, 0, 0) |
| 12 | (0, 0, 1) | (0, 0, 1) | (0, 0, 1) | (0, 0, 1) | (0, 0, 1) |
| 13 | (0, 0, 2) | (0, 0, 2) | (0, 0, 2) | (0, 0, 2) | (0, 0, 2) |
| 14 | (0, 0, 3) | (0, 0, 3) | (0, 0, 3) | (0, 0, 3) | (0, 0, 3) |

Choosing the start level, as Mesa does: write 15 (no mip tail) for planar and other YUV formats, for surfaces that software
must de-tile, and for compressible surfaces used by several engines in parallel where Wa_22015614752 applies. Otherwise at most 15
levels may go into the tail, and at most 11 when a 2D surface can be compressed (lossless compression must not be used with slots
above 11); the start level is the first level, not lower than `levels - that maximum`, whose size in elements fits in the area of slot 0:
tile width minus the slot-0 x offset, by tile height
(and depth) minus the slot-0 y (and z) offset. If no level fits, there is no mip tail and the field is set to the level count.


Tile width and height in pixels follow from the table: width = 2^(number of u bits) / bytes per pixel, height = 2^(number of v bits).

**Surface state rules of this family** (`RENDER_SURFACE_STATE`, see the structures companion):

- Tile Mode: Tile4 for ordinary surfaces (also for the null surface), Tile64 where needed.
- Horizontal alignment field: the encoded values are 16, 32, 64, 128 (in surface elements) instead of 4, 8, 16; buffers use 128.
  Vertical alignment 4, 8, 16.
- `L1 Cache Control`: write-back; Mesa optionally uses write-through for storage images.
- Compression: set the aux mode (CCS_E, MCS, MCS+CCS ...) and the `Compression Format` field. With flat CCS there is no aux surface
  address for CCS: the aux address field is only used for MCS and HiZ. For media-compressed surfaces set `Memory Compression Enable`
  and `Decompress In L3`, and take the compression format from the media table (luma and chroma planes differ in the top bit).
- Depth: `3DSTATE_DEPTH_BUFFER` has a `Compression Mode`/`Control Surface Enable` and depth can be sampled while compressed ("ZCS");
  HiZ requires write-through mode when the depth buffer is also sampled.
- A scratch surface has surface type "scratch", raw format, pitch (per-thread size) a multiple of 64 bytes up to 256 KiB, pitch
  field = size - 1.
- Clear colour: stored in a 64-byte clear-colour buffer referenced by address from the surface state (as on version 12.0).

**Alignment rules for buffers** (Mesa):

- Local memory: 64 KiB (9.1).
- Tile64 images and any image when Wa_22015614752 applies and more than one engine is used: 64 KiB.
- Compressed surfaces on aux-map platforms: 1 MiB (9.9).
- The copy engine mishandles the compression pairing of depth/stencil surfaces (Wa_22019225126, and DG2 by observation): copy
  compressed depth, stencil and HiZ surfaces with the render engine.

### 11.7 Mesh shading, TBIMR and other 3D notes

- Mesh pipeline: `3DSTATE_MESH_CONTROL`, `3DSTATE_MESH_SHADER`, `3DSTATE_MESH_SHADER_DATA`, `3DSTATE_TASK_*` equivalents,
  `3DSTATE_URB_ALLOC_MESH/TASK`, `3DSTATE_SBE_MESH`, `3DSTATE_CLIP_MESH`; draws use `3DMESH_1D` / `3DMESH_3D` instead of
  `3DPRIMITIVE`. The geometry stages (VS to GS) must be disabled while mesh is enabled and vice versa.
- URB: `3DSTATE_URB_ALLOC_VS/HS/DS/GS/MESH/TASK` give a start offset and number of entries with a slice-0 and slice-N part; total URB
  space per slice comes from hwconfig key 68.
- TBIMR needs the tile pass information (`3DSTATE_TBIMR_TILE_PASS_INFO`: tile rectangle size, vertical and horizontal tile count,
  TBIMR batch size) for every render target size. When no push constants are bound for the pixel stage, a null
  `3DSTATE_CONSTANT_ALL`/`3DSTATE_CONSTANT_PS` must still be sent (Mesa flag "needs null push constant TBIMR workaround" for all of
  this family).
- `3DSTATE_VFG`: vertex-fetch/geometry distribution across slices: distribution mode (round-robin "strict" when tessellation is
  used, "free" otherwise), granularity (instance level when a workaround requires it, else batch level), list cut index.
- `3DSTATE_TE`: tessellation distribution mode (off, RR free, RR strict), tessellation factor format and the "TE small patch
  threshold" fields exist on this family; see the workarounds for when distribution must be off.
- Coarse pixel shading (variable rate): `3DSTATE_CPS_POINTERS` and a coarse-pixel control buffer
  (`3DSTATE_CPSIZE_CONTROL_BUFFER`, 8 bpp surface, one byte per 8x8 pixels).
- Indirect draws can be unrolled by the hardware (`EXECUTE_INDIRECT_DRAW`) on Arrow Lake H and on version 20 and later; the other parts
  must load
  the `3DPRIM_*` registers (`0x2430` and up) with `MI_LOAD_REGISTER_MEM`.

## 12. Display

The display engine is a separate IP block with its own version numbering; it is described in
[DisplaySkylakeAndLater.md](DisplaySkylakeAndLater.md) (and [DisplayLegacy.md](DisplayLegacy.md) for the common concepts). Family facts
relevant to the GT driver:

- ATS-M has no display engine: no planes, no VGA, no stolen framebuffer.
- DG2 has the Xe_HPD display, display version 13 (the Xe_LPD feature set: `i915/display/intel_display_device.c`,
  `xe_hpd_display`). Four pipes A-D and transcoders A-D; ports A, B, C, D (the Xe_LPD "D" port) and TC1; CD clock squashing; DMC
  firmware; DSC; HDCP; FBC on pipe A only; display buffer of 4096 blocks in 4 slices; degamma LUT 129 entries, gamma LUT 1024
  entries. The display has its own stepping, taken from the PCI revision ID: DG2-G10 revisions 0 and 1 = A0, 4 = B0, 8 = C0;
  DG2-G11 revision 0 = B0, 4 and 5 = C0; DG2-G12 revisions 0 and 1 = C0.
- Meteor Lake and Arrow Lake identify the display by its own GMD_ID register at `0x510a0`: bits 31:22 architecture, 21:14
  release, 5:0 stepping; a value of 0 means there is no display. Version 14.0 is Xe_LPD+ (`xe_lpdp_display`): pipes A-D, ports A,
  B and TC1-TC4, CD clock crawling and squashing, FBC on pipes A and B. (14.1 belongs to the successor discrete family.)
- Scanout buffers must be linear, X-tiled or Tile4 (Tile4 replaces Y tiling for display); on DG2 scanout buffers in local memory are
  mapped in the GGTT (64 KiB rule, 9.3) and the display reads them through the GGTT.
- Scanout of compressed surfaces: DG2 supports render-compressed (and clear-colour) Tile4 framebuffers with flat CCS and
  media-compressed Tile4 framebuffers; Meteor Lake supports render-compressed Tile4 with the CCS as a second plane. The framebuffer
  modifier values are in the display document.
- Use the display PAT/MOCS entries for scanout buffers: PAT index 1 on both platform groups; MOCS index 14 on Meteor Lake.
- Display interrupts arrive through bit 16 of the master interrupt register (section 14).

## 13. Video and other engines

- **VCS (video decode, "VDBOX")**: MFX (AVC, MPEG-2, VC-1, JPEG, VP8), HCP (HEVC, VP9), AVP (AV1 decode; AV1 encode on DG2/ATS-M and
  later), VDENC (low-power encode), HuC streams. Commands in [XeHPG.CommandsVideo.md](XeHPG.CommandsVideo.md). Even-numbered VCS
  instances carry the full feature set; on DG2 VCS0 and VCS2 exist. SFC (scaler/format converter) is attached to even VCS instances
  and to VECS.
- **VECS (video enhancement, "VEBOX")**: de-noise, de-interlace, colour processing, SFC.
- Each VCS/VECS instance has its own forcewake domain, reset domain bit and power gate (15.3). Contexts for them are 2 pages; they use
  `MI_FLUSH_DW` in place of `PIPE_CONTROL`.
- Media engines of version 12.55 sit in the same GT as render. Xe_LPM+ (13.00) is the standalone media GT (3.3).
- **Engine reset with SFC**: before resetting a VCS or VECS engine that may be using the SFC, force-lock the SFC and include its reset
  bit if it was in use: VCS: set bit 0 of `base + 0x88c`, wait for bit 1 of `base + 0x890` (lock acknowledged), check bit 0 of
  `base + 0x890` (or of `base + 0x2914` for the HCP path) for "in use"; VECS: set bit 0 of `base + 0x201c`, wait for bit 0 of
  `base + 0x2018`, check bit 0 of `base + 0x2014`. After the reset clear the lock bit. SFC reset bits in GDRST: bit 17 + (VCS instance
  / 2) or 17 + VECS instance.
- **GSCCS (Meteor Lake/Arrow Lake media GT)**: a command streamer whose batches carry HECI messages to the GSC firmware
  (`GSC_HECI_CMD_PKT`), used for HuC authentication, content protection and firmware version queries; see [GuCHuC.md](GuCHuC.md).
- **Observation (OA) units**: one OA unit on the render side (OAG) and, on the media GT of Meteor Lake, OAM units per media slice.
  Registers in the companion under `xe_oa_regs.h`; programming in 13.3. The OA timestamp frequency is the reference clock of 7.4;
  where Wa_18013179988 or Wa_14015568240 applies (see the out-of-band list in the workaround companion) it is
  `reference clock << (3 - CTC shift)`.

### 13.1 Codec programming

The per-codec command sequences (decode and encode for AVC, HEVC, VP9, AV1, JPEG, MPEG-2, VP8, VEBOX/SFC), the sizes of the
internal row-store and temporal buffers and the status registers are in [XeHPG.VideoProgramming.md](XeHPG.VideoProgramming.md);
the commands themselves are in [XeHPG.CommandsVideo.md](XeHPG.CommandsVideo.md).
VEBOX command and state layouts are in [XeHPG.CommandsVebox.md](XeHPG.CommandsVebox.md).

### 13.2 Protected content (PXP)

Which parts: full PXP (encrypted sessions, protected buffers, protected display) is supported by the drivers on Meteor Lake and
Arrow Lake only (`has_pxp` in xe `xe_pci.c` for `mtl_desc`; i915 sets it for integrated parts of version 12 and clears it for discrete
ones in `i915_pci.c`). On DG2 the only protected-content use is the path the GSC firmware needs to authenticate the HuC (i915
`pxp/intel_pxp.c`: the tee channel alone, no sessions); see [GuCHuC.md](GuCHuC.md).

Hardware pieces (all on the media GT, plain registers):

| Offset | Register | Fields |
|---|---|---|
| `0x3860f0` | KCR_INIT (masked) | bit 14: allow the display engine to write through the protected path; the driver sets it at init and clears it at teardown |
| `0x386260` | KCR_SIP | session-in-play: bit n = session n is active |
| `0x3860f8` | KCR_GLOBAL_TERMINATE | write 1: clear all keys and protected state in hardware |
| `0x190040` | CRYPTO_RSVD_INTR_ENABLE | bits 31:16 enable for the KCR events below |
| `0x1900f0` | CRYPTO_RSVD_INTR_MASK | bits 31:16 mask |

KCR interrupt events (16-bit field, identity class 4 "other", instance 4): bit 1 PXP state terminated (hardware tore down the
sessions, e.g. after a power event), bit 2 application terminated at firmware request, bit 3 PXP state reset complete. The xe
driver enables bits 1-3 (`(0xe) << 16` into both registers' upper halves, the complement into the mask) when PXP is in use.

Commands used on a video decode engine to start or stop a session (xe `xe_pxp_submit.c`):

1. `MFX_WAIT` with bit 9 (PXP sync) and bit 8 (MFX sync) set, followed by a zero dword: stall until earlier PXP and media work
   completes.
2. `MI_FLUSH_DW` with the immediate-data length (protected mode off), three zero dwords.
3. `MI_SET_APPID` (MI opcode `0x0e`) with the session ID in bits 6:0, then a zero dword: select the session.
4. `MFX_WAIT` with PXP and MFX sync again.
5. `MI_FLUSH_DW` with bit 22 (protected memory enable), post-sync store dword (bit 14), store-index (bit 21) and the
   immediate-data length; address = PPHWSP offset `0x100` (dword `0x40`, a scratch slot) with bit 2 (GGTT) set; two zero dwords.
6. `MFX_WAIT` with PXP and MFX sync once more (end of the session-selection part).
7. For termination: `CRYPTO_KEY_EXCHANGE` (video pipe, subtype 2, opcode 6, sub-opcode 9) followed by a zero dword; then
   `MFX_WAIT` with PXP and MFX sync; then `MI_BATCH_BUFFER_END`.

Session start goes through the GSC firmware, not through commands: send a GSC HECI message (address `HECI_MEADDRESS_PXP` = 17) of
API version 4.3 with command `0x36` (INIT_SESSION). The header is four dwords: API version (`major << 16 | minor`), command ID,
stream ID (bit 0 valid, bit 1 application type: 0 for the display-capable "hardware DRM" session, bits 17:2 the session ID) and the
payload length excluding the header. The INIT_SESSION payload is protection mode (2 = arbitrary-session mode), sub-session ID, init
flags and 12 reserved dwords; the reply is the header with a status plus 8 reserved dwords. Then poll KCR_SIP until the session's
bit is set (xe waits 250 ms). The kernel's default session is ID 15. Other commands: `0x07` INVALIDATE_STREAM_KEY (header plus three
reserved dwords) after a termination, `0x3f` NEW_HUC_AUTH (64-bit HuC address and size) for HuC authentication on Meteor Lake.
Status codes: 0 success, `0x1002` API version error, `0x100e` not ready, `0x101a`/`0x101f`/`0x1037` platform-configuration
errors (the key fuse is not provisioned: PXP is unusable on this machine), `0x4013` operation not permitted. Messages are at most
64 KiB (`xe/abi/gsc_pxp_commands_abi.h`).

Termination (on a "terminated" interrupt, at suspend, or on request): submit the session-selection and `CRYPTO_KEY_EXCHANGE`
sequence above for the session, wait until KCR_SIP shows it inactive, write 1 to KCR_GLOBAL_TERMINATE, then send
INVALIDATE_STREAM_KEY to the GSC. Every buffer encrypted with the old key is now unreadable: xe tracks a key instance number,
increments it on every termination and rejects jobs that use buffers or queues created under an older instance. Prerequisites
before the first session: the GSC firmware is loaded and its proxy is initialized, and the HuC is authenticated through the GSC
(`xe_pxp.c`, `pxp_prerequisites_done`). Hold GT forcewake around the register accesses.

### 13.3 Observation architecture (OA)

Units: OAG (render and compute, on the primary GT); OAR (per-render-context counters saved in the context image), OAC (the same
for compute contexts); on Meteor Lake and Arrow Lake three OAM units on the media GT, at media-GT offsets `0x13000` (SAG),
`0x14000` (SCMI 0) and `0x14800` (SCMI 1), each with the same register set at these offsets from its base: control `0x194`, debug
`0x198`, status `0x19c`, head `0x1a0`, tail `0x1a4`, buffer `0x1a8`, context control `0x1bc`, MMIO trigger `0x1d0` (add
`0x380000` to reach the media GT). OAM control has the counter select in bits 3:1 and enable in bit 0.

OAG registers (full list in [XeHPG.Registers.md](XeHPG.Registers.md)):

| Offset | Register | Fields |
|---|---|---|
| `0xdb00` | OAHEADPTR | bits 31:6 head, a GGTT address |
| `0xdb04` | OATAILPTR | bits 31:6 tail |
| `0xdb08` | OABUFFER | bits 31:6 GGTT address of the buffer; bits 5:3 size code; bit 0 memory select (1 = GGTT) |
| `0xdaf4` | OACONTROL | bits 18:16 compute engine select (OAC instance), bits 4:2 counter select (report format), bit 9 "report B/C", bit 8 counter size, bit 0 enable |
| `0xdaf8` | OA_DEBUG (masked) | bit 14 disable MMIO trigger, bit 12 buffer size select (multiply the size code's size by 8), bit 6 include clock ratio, bit 5 disable clock-ratio reports, bit 1 disable context-switch reports |
| `0xdafc` | OASTATUS | bit 6 MMIO trigger queue full, bit 2 counter overflow, bit 1 buffer overflow, bit 0 report lost |
| `0xdb1c` | MMIOTRIGGER | write to request a report |
| `0x2b28` | OAGLBCTXCTRL | bits 7:2 timer period exponent (periodic report every 2^(exp+1) timestamp ticks), bit 1 timer enable, bit 0 counter resume |
| `0x2960` | OAR_OACONTROL | bits 3:1 counter select, bit 0 enable (context image register) |
| `0x15114` | OAC_OACONTROL | the same for compute contexts |
| engine base + `0x360` | OACTXCONTROL | bit 0 counter resume (context image register) |
| `0x8718` | SQCNT1 | bit 30 PMON enable, bit 29 bytes-per-clock reporting (version 12.55 and later) |
| `0xd04` | RPM_CONFIG1 | bit 9 NOA enable |
| `0xceec` | OA_TLB_INV_CR | write 1, wait for 0: invalidate the OA unit's TLB after disabling (versions up to 12.70) |

Report formats on this family (counter select value, report size; xe `xe_oa.c` `oa_formats` and `xe_oa_init_supported_formats`):

| Format | Unit | Counter select | Size | Header |
|---|---|---|---|---|
| A24u40_A14u32_B8_C8 | OAG | 5 | 256 bytes | 32-bit report ID and timestamp |
| A32u40_A4u32_B8_C8 | OAR | 5 | 256 bytes | 32-bit |
| A24u64_B8_C8 | OAC | 1 | 320 bytes | 64-bit |
| A22u32_R2u32_B8_C8 | OAC | 2 | 192 bytes | 64-bit |
| MPEC8u64_B8_C8 | OAM (Meteor Lake) | 1 | 192 bytes | 64-bit |
| MPEC8u32_B8_C8 | OAM (Meteor Lake) | 2 | 128 bytes | 64-bit |

The first dword (or qword) of each report is the report ID and the second the timestamp; the hardware writes a report's header
last, so software zeroes the buffer and treats a report with ID and timestamp both 0 as not yet landed.

Enabling a stream (xe `xe_oa.c`):

1. Allocate the buffer in GGTT-mapped memory, a power of two from 128 KiB to 128 MiB, aligned to its size.
2. If Wa_1508761755 applies, set "stall DOP gating disable" in ROW_CHICKEN and "DOP gating disable" in ROW_CHICKEN2 (MCR,
   masked) because EU signals misbehave with EU clock gating.
3. Write OA_DEBUG (masked): set "include clock ratio" and "disable clock-ratio reports"; disable context-switch reports unless
   reports are wanted; set buffer-size select if the buffer is larger than 16 MiB; clear "disable MMIO trigger" if reports are wanted.
4. Write OAGLBCTXCTRL = counter resume, plus timer enable and the period exponent for periodic sampling.
5. Set SQCNT1 bits 30 and 29.
6. For per-context counters, write into the target context image with `MI_LOAD_REGISTER_IMM`: OACTXCONTROL = counter resume,
   OAR_OACONTROL (render) or OAC_OACONTROL (compute) = counter select of the format | enable, and RING_CONTEXT_CONTROL (masked)
   bit 8 "OA context enable" (compute also bit 7 "run alone"). For compute, first write the CCS select (bits 18:16) into OAG
   OACONTROL.
7. Load the metric set (the NOA multiplexer and counter configuration registers, a list supplied by user space) with
   `MI_LOAD_REGISTER_IMM`, then wait 500 us more for the NOA programming to settle.
8. Initialize the buffer, under the buffer lock: OASTATUS = 0; OAHEADPTR = buffer address; OABUFFER = address | size code |
   bit 0, with size code = log2(size) - 17 for up to 16 MiB, or log2(size) - 20 with the OA_DEBUG size select for larger buffers;
   then OATAILPTR = buffer address. OABUFFER must be written after the head and before the tail, or the overflow bit does not work.
   Zero the buffer.
9. Read-modify-write OACONTROL: counter select of the format, CCS select, report B/C and counter size of the format, enable.

Reading: poll OATAILPTR (xe every 5 ms by default), walk back from the tail over reports whose header is still zero, copy the
complete reports between head and tail (wrapping at the buffer end), zero their ID and timestamp, and write the new head to
OAHEADPTR. Before each read, clear OASTATUS bits 6, 2, 1 and 0 by a read-modify-write that writes them as 0 (leave the other bits
alone); if any was set, report it to the consumer instead of data.

Disabling: clear the used OACONTROL bits and wait up to 50 ms for the enable bit to read 0; then (versions up to 12.70) write 1
to OA_TLB_INV_CR and wait for 0. Undo the debug, SQCNT1 and context settings, clear RPM_CONFIG1 bit 9 (NOA enable) and restore
the DOP gating chicken bits.

### 13.4 SR-IOV

Which parts: of this family only ATS-M (the data-centre DG2 variant) is an SR-IOV physical function in the drivers (`has_sriov` in xe
`xe_pci.c` for `ats_m_desc`; i915 has no SR-IOV). DG2 consumer parts and Meteor Lake/Arrow Lake are not; if such a function
advertises SR-IOV, xe sets the total VF count to 0.

Pieces the physical-function driver programs:

- **Detecting a VF**: a function is a virtual function if bit 0 of `VF_CAP_REG` (`0x1901f8`) reads 1.
- **VF local memory BAR**: BAR 9 in the SR-IOV capability (the VF BAR 2); xe resizes it to fit the number of VFs.
- **GGTT partitioning**: each GGTT entry carries the owning VF in bits 11:2 (0 = the PF); entries the PF hands to a VF are
  written with that VF number and the present bit (bit 0).
- **Local memory translation table (LMTT)**: maps each VF's local-memory addresses to physical local memory. Version 12.55 uses
  the two-level layout (multi-level is version 12.60 and later only): a root directory of 64 entries of 4 bytes (index = VF number,
  entry 0 for the PF is unused), each entry bit 0 valid and bits 22:4 (for a 35-bit, 32 GiB space; 24:4 for a 37-bit space) the
  address of a page table in 64 KiB units; page table entries of 4 bytes, one per 2 MiB of VF memory (16384 entries for 32 GiB),
  bit 0 valid and bits 18:5 (35-bit; 20:5 for 37-bit) the physical address in 2 MiB units. The hardware's local-memory host and
  guest address widths are both 37 bits (the structure description in `xe_lmtt_2l.c`), so the hardware layout is the 37-bit one
  and nothing selects a width: the 35-bit variant Linux builds by default (unless `CONFIG_DRM_XE_LMTT_2L_128GB` is set) is the same
  layout with the top two bits of each pointer left zero and page tables of 16384 instead of 65536 entries, which is only valid while
  every VF's local memory and every physical page it maps stay below 32 GiB. The directory lives in local memory, 64 KiB aligned. Enable it with
  `LMEM_CFG` (`0xcf58`) = bit 31 (enable) | directory address / 64 KiB in bits 30:0 (xe `xe_lmtt.c`, `xe_lmtt_2l.c`).
- **Resource provisioning**: GGTT ranges, contexts, doorbells and local memory per VF are given to the GuC through the PF-only
  relay and KLV messages in [GuCHuC.Abi.md](GuCHuC.Abi.md); the GuC enforces them and schedules the VFs. The VF driver talks to the
  PF only through the GuC.
- **Registers a VF may access** are marked in [XeHPG.Registers.md](XeHPG.Registers.md) (`VF` option); everything else reads as zero
  or is dropped for a VF.

## 14. Interrupts

Registers (all at fixed offsets, not GT-relative):

| Offset | Name | Use |
|---|---|---|
| `0x190008` | DG1_MSTR_TILE_INTR | bit 31 master enable; bit t = tile t has something pending (write 1 to clear) |
| `0x190010` | GFX_MSTR_IRQ | bit 31 master enable (integrated path); bit 29 GU_MISC; bits 28/27/26 hardware error fatal/non-fatal/correctable (14.3); bit 16 display; bit 1 GT DW1; bit 0 GT DW0 |
| `0x190018`, `0x19001c` | GT_INTR_DW0, GT_INTR_DW1 | one bit per source, write 1 to clear |
| `0x190030` | RENDER_COPY_INTR_ENABLE | bits 31:16 render engine events, 15:0 copy engine events |
| `0x190034` | VCS_VECS_INTR_ENABLE | bits 31:16 video decode, 15:0 video enhance |
| `0x190038` | GUC_SG_INTR_ENABLE | bits 31:16 GuC events (primary GuC) |
| `0x190040` | CRYPTO_RSVD_INTR_ENABLE | bits 31:16 key/crypto (PXP) |
| `0x190044` | GUNIT_GSC_INTR_ENABLE | bits 15:0 GSC |
| `0x190048` | CCS_RSVD_INTR_ENABLE | bits 31:16 compute engines |
| `0x190060`, `0x190064` | INTR_IDENTITY_REG(0/1) | bit 31 valid; bits 25:20 instance; 18:16 class; 15:0 event bits |
| `0x190070`, `0x190074` | IIR_REG_SELECTOR(0/1) | write a single GT_INTR_DW bit to latch its identity |
| `0x190090` | RCS0_RSVD_INTR_MASK | bits 31:16 RCS0 |
| `0x1900a0` | BCS_RSVD_INTR_MASK | bits 31:16 BCS0 |
| `0x1900a8`, `0x1900ac`, `0x1900b0`, `0x1900b4` | VCS0_VCS1 .. VCS6_VCS7 masks | bits 31:16 even instance, 15:0 odd |
| `0x1900d0`, `0x1900d4` | VECS0_VECS1, VECS2_VECS3 masks | likewise |
| `0x1900e4` | HECI2_RSVD_INTR_MASK | bits 31:16 GSC HECI2 |
| `0x1900e8` | GUC_SG_INTR_MASK | bits 31:16 primary GuC, bits 15:0 media GuC of Meteor Lake/Arrow Lake |
| `0x1900f0` | CRYPTO_RSVD_INTR_MASK | bits 31:16 KCR |
| `0x1900f4` | GUNIT_GSC_INTR_MASK | bits 15:0 GSC engine |
| `0x190100`, `0x190104` | CCS0_CCS1, CCS2_CCS3 masks | bits 31:16 even instance, 15:0 odd |
| `0x444e0` + 4/8/12 | PCU IMR/IIR/IER | power controller events |
| `0x444f0` + 4/8/12 | GU_MISC IMR/IIR/IER | bit 27: GSE (ASLE/opregion) |

GT_INTR_DW bit assignment: DW0: bit 0 RCS0, bits 4 to 7 CCS0 to CCS3, bit 15 BCS0, bit 24 media GuC, bit 25 GuC, bit 31 GSC/other;
DW1: bits 0 to 7 VCS0 to VCS7, bits 31 down to 28 VECS0 to VECS3 (VECSn = bit 31 - n).

Identity classes: 0 render, 1 video decode, 2 video enhance, 3 copy, 4 other, 5 compute. Class "other" instances: 0 GuC, 3 GSC HECI2,
4 KCR (PXP), 6 GSC engine, 16 media GuC.

Engine event bits (16-bit field): bit 0 user interrupt (`MI_USER_INTERRUPT`), bit 3 command-streamer error, bit 4 flush complete
bit 8 context switch, bit 11 semaphore wait. With GuC submission the xe driver enables bits 0 and 4; with direct execlists bits 0,
3, 8 and 11.

### 14.1 Enabling

1. Reset state: write 0 to all enable registers and `0xffffffff` to all mask registers; clear pending bits by the handler procedure.
2. Enable: write the wanted event bits into both halves of the enable registers (`0x190030`, `0x190034`, `0x190048`), and the
   complement into the mask registers of the engines that exist (a 0 bit in a mask register lets the event through).
3. GuC: enable through `0x190038`/`0x1900e8` as described in [GuCHuC.md](GuCHuC.md) (event bit 15 = GuC to host). The enable
   register has one 16-bit field (bits 31:16) shared by both GuCs: write the event bits there for either. The mask register is
   split: the primary GuC owns bits 31:16 and the media GuC bits 15:0, so unmask with a read-modify-write that leaves the other
   GuC's half alone (xe `xe_guc.c` `guc_enable_irq`, i915 `gt/intel_gt_irq.c`; the two agree). The media GuC's events arrive as
   GT_INTR_DW0 bit 24, identity class 4 instance 16.
4. GU_MISC: unmask and enable bit 27 if the ACPI opregion is used.
5. Master: discrete parts and Meteor Lake use the tile master: write bit 31 to `0x190008`. (i915 uses `0x190010` bit 31 on integrated
   parts and `0x190008` on discrete ones; xe uses the tile master path for every platform of version 12.10 and later.)

### 14.2 Handler

1. Write 0 to the master register in use (`0x190008`) to disable; read it; if no tile bit is set, re-enable and return "not ours".
2. Write the tile bits back to clear them. Read `0x190010` (master control). If it reads `0xffffffff` the device is not reachable
   (for example PCIe downstream-port containment after an error): treat the interrupt as handled and stop. Otherwise write it back
   to clear.
3. For bank b in {0, 1} whose bit (bit b of master control) is set: read GT_INTR_DW(b). For each set bit n:
   a. write `1 << n` to IIR_REG_SELECTOR(b);
   b. read INTR_IDENTITY_REG(b) until bit 31 is set (poll for up to about 100 us);
   c. write the value back to INTR_IDENTITY_REG(b) to clear it;
   d. dispatch by class and instance with the 16 event bits.
   Then write the DW value back to GT_INTR_DW(b).
4. Discrete parts: for each of master control bits 26 to 28 that is set, handle the hardware error of 14.3.
5. If master control bit 29 is set: read GU_MISC IIR, write it back, handle GSE.
6. If bit 16 is set: run the display interrupt handler.
7. Write bit 31 to the master register to re-enable.

All of steps 3a to 3c must run under one lock; the selector and identity registers are shared.

Other GFX_MSTR_IRQ bits: bit 13 (SoC host-to-device memory interrupt), bit 12 (the on-card I2C controller) and bit 11 (system
controller) exist in the xe register file (`regs/xe_irq_regs.h`) but are only used for the successor discrete family and later
(`has_i2c` is set for Battlemage and later only, `xe_pci.c`; `xe_i2c.c`, `xe_mert.c`, `xe_sysctrl.c`). DG2 and ATS-M have no
such I2C controller in the drivers, so leave these bits alone on this family. The PXP (KCR) interrupt is covered in 13.2.

### 14.3 Hardware error reporting (DG2, ATS-M)

On the discrete parts the graphics unit reports RAS errors through three bits of GFX_MSTR_IRQ: bit 26 correctable, bit 27
non-fatal, bit 28 fatal (bit 26 + severity, severity 0 = correctable, 1 = non-fatal, 2 = fatal). Each severity has a device error
source register:

| Offset | Register | Severity |
|---|---|---|
| `0x10017c` | DEV_ERR_STAT correctable | 0 |
| `0x100178` | DEV_ERR_STAT non-fatal | 1 |
| `0x100174` | DEV_ERR_STAT fatal | 2 |

Source bits: 0 = GT, 16 = SoC, 17 = CSC (the card's firmware controller). Handling, under the interrupt lock: read the register for
the severity; if it is 0, log that the source register was blank; if bit 17 is set, the CSC firmware has failed and the device
cannot be used until its firmware is reflashed (xe enters its "survivability" mode); otherwise log each set source (a correctable
error as a warning, the others as errors) and pass GT and SoC errors to their detailed handlers. Then write the value read back to
the register to clear it. Errors latched before the driver loaded are collected the same way at probe: read GFX_MSTR_IRQ, handle
bits 26 to 28, write GFX_MSTR_IRQ back. The detailed per-unit GT and SoC error registers used by xe (`xe_hw_error_regs.h`) are
defined for later discrete parts (Battlemage, Ponte Vecchio) and `xe_hw_error.c` reads them only on those; i915 has no hardware
error handling at all. Which of them exist on DG2 is not known from any source (section 19): on DG2 log the source bits and clear
them, nothing more.
Integrated parts (Meteor Lake, Arrow Lake) do not use these bits.

## 15. Power, clocks, thermal, reset

### 15.1 RC6

With the GuC running, hand RC6 control to it (host-to-GuC action "setup PC GuC-RC" with mode "firmware control") and leave the RC
registers alone. Without GuC power control (or to disable): take GT forcewake, then

- enable: write `0x3b9aca` to RC_IDLE_HYSTERSIS (`0xa0ac`), then RC_CONTROL (`0xa090`) = HW enable (bit 31) | timeout mode
  (bit 28) | RC6 enable (bit 18);
- disable: RC_CONTROL = 0 and RC_STATE (`0xa094`) = 0.

RC6 residency counter: `GT_GFX_RC6` (`0x138108`), in units of 1.28 us. The media GT of Meteor Lake/Arrow Lake has its own media-C6
counter `MTL_MEDIA_MC6` (`0x138048`, same unit; it lies outside the low range that the media GT reaches at `+0x380000`, so it
is read at the plain offset). Both are 32-bit and wrap after about 5500 s: accumulate differences in software. Whether the GT is
in RC6 now: on Meteor Lake bits 12:9 of `MTL_MIRROR_TARGET_WP1` (`0xc60`): 0 = C0, 3 = C6; on DG2 `GT_CORE_STATUS`
(`0x138060`) bits 2:0 with the same codes.

### 15.2 Frequency (RPS / SLPC)

Frequency is managed by the GuC's SLPC ([GuCHuC.md](GuCHuC.md)); the driver only reads limits and passes requests
(`xe_guc_pc.c`).

| Platform | Register | Fields | Unit |
|---|---|---|---|
| DG2, ATS-M | `RP_STATE_CAP` `0x145998` | bits 7:0 RP0 (maximum), 15:8 RP1, 23:16 RPn (minimum) | 50 MHz |
| DG2, ATS-M | `FREQ_INFO_REC` `0x145ef0` | bits 15:8 RPe (efficient), bits 31:16 RPa (achievable now) | 50 MHz |
| DG2, ATS-M | `GT_PERF_STATUS` `0x1381b4` | bits 19:11 current frequency | 50/3 MHz |
| Meteor Lake, Arrow Lake | `MTL_RP_STATE_CAP` `0x138000` (primary GT), `MTL_MEDIAP_STATE_CAP` `0x138020` (media GT) | bits 8:0 RP0, bits 24:16 RPn | 50/3 MHz |
| Meteor Lake, Arrow Lake | `MTL_GT_RPE_FREQUENCY` `0x13800c`, `MTL_MPE_FREQUENCY` `0x13802c` | bits 8:0 RPe | 50/3 MHz |
| Meteor Lake, Arrow Lake | `MTL_GT_RPA_FREQUENCY` `0x138008`, `MTL_MPA_FREQUENCY` `0x138028` | bits 8:0 RPa | 50/3 MHz |
| Meteor Lake, Arrow Lake | `MTL_MIRROR_TARGET_WP1` `0xc60` (per GT) | bits 8:0 current frequency | 50/3 MHz |

The current frequency reads 0 while the GT is in RC6. The `0x138xxx` registers of Meteor Lake are not GT-relative: read them at
the same offset for both GTs.

SLPC start-up on each GT (xe `xe_guc_pc.c` `xe_guc_pc_start`; message formats in [GuCHuC.Abi.md](GuCHuC.Abi.md) sections 5-6):

1. Hold GT forcewake. Zero the SLPC shared-data page (one page, GGTT-mapped) and write its size into the header.
2. Send the SLPC request action `0x3003` with event RESET (0) and two arguments: the shared-data GGTT address and 0.
3. Poll the global state in the shared data until it is RUNNING (3): xe waits 5 ms, then up to 1 s more before giving up (other
   states: 0 not running, 1 initializing, 2 resetting, 4 shutting down, 5 error).
4. Set the frequency bounds with event PARAMETER_SET (6) and two arguments (parameter ID, value): parameter 6 global minimum GT
   frequency and 7 global maximum, both in MHz; before setting a minimum below RPe also set parameter 28 (ignore efficient
   frequency) to 1, otherwise SLPC raises the minimum to RPe.
5. Set parameter 26 (strategies) to bit 0 "compute-optimized" and parameter 27 (power profile) to 0 base or 1 power saving.
   Parameters 4/5 (enable/disable DCC) and 29 (IBC version) are only changed on later families.
6. RC6 is set up separately with action `0x3004`, parameter 1 (firmware control); 15.1.

The pcode min-frequency table (15.5) is not written on this family.

### 15.3 Power gating

Register `POWERGATE_ENABLE` (`0xa210`): bit 0 render, bit 1 media, bit 3 + 2n HCP of VCS n, bit 4 + 2n MFX/VDENC of VCS n. Enable
render gating on the primary GT and media gating plus the per-VCS bits for existing video engines on the GT that has them. When the
GuC does not manage power, first write 25 (in 1.28 us units) to `MEDIA_POWERGATE_IDLE_HYSTERESIS` (`0xa0c4`) and
`RENDER_POWERGATE_IDLE_HYSTERESIS` (`0xa0c8`). Status: `POWERGATE_DOMAIN_STATUS` (`0xa2a0`): bit 1 render awake, bit 0 media slice 0
awake, bits 2 to 4 media slices 1 to 3, bit 8 GSC awake. Media slice 0 holds VCS0, VCS1, VECS0; slice 1 holds VCS2, VCS3, VECS1.

Clock-gating overrides needed for correctness are in the workaround tables.

### 15.4 Reset

**Engine reset** (normally done by the GuC on request; direct procedure):

1. Stop the engine: set bit 8 of RING_MI_MODE (masked) and wait for bit 9 (idle), up to 1 ms (i915 behaviour, see
   [MemoryAndSubmission.md](MemoryAndSubmission.md)).
2. Request: write masked bit 0 to RING_RESET_CTL (`base + 0xd0`); wait for bit 1 (ready), up to 700 us. If bit 2 (catastrophic error)
   was set, write masked bit 2 instead and wait for it to clear.
3. Lock the SFC if applicable (section 13).
4. Write the engine's domain bit to GDRST (`0x941c`) and wait until it reads 0.
5. Clear the request: masked clear of bit 0 in RING_RESET_CTL.

GDRST bits: 0 full GT; 1 render (RCS and all CCS share it); 2 copy; 3 GuC; 5 + n VCSn (n = 0..7); 13 + n VECSn (n = 0..3); 17 + n
SFCn; 21 GSC. Wait 2 ms for the bits to clear; on versions below 12.70 i915 writes the request and waits a second time
(the first reset may be dropped), then delays 50 us.

**Full GT reset**: (Wa_22011100796, DG2: first reset every engine domain individually, ignoring errors); media GT of Meteor Lake:
perform the GSC preparation of Wa_14015076503; write bit 0 to GDRST; wait up to 5 ms for it to clear; then redo the per-GT
initialization (7.1). The two GTs of Meteor Lake are reset independently, each through its own GDRST (`0x941c` and `0x38941c`).

**Driver-initiated function-level reset** (discrete and integrated, resets everything including display and local memory):

1. If GU_CNTL_PROTECTED (`0x10100c`) bit 31 is set, FLR is disabled by firmware: skip.
2. Wait up to 3 s for GU_CNTL (`0x101010`) bit 31 to be 0 (a previous FLR may be running).
3. Write 1 to GU_DEBUG (`0x101018`) bit 31 to clear old status.
4. Set GU_CNTL bit 31.
5. Wait up to 3 s for GU_CNTL bit 31 to clear.
6. Wait up to 3 s for GU_DEBUG bit 31 to become 1 (FLR done).
7. Write 1 to GU_DEBUG bit 31 to clear it.

Do this at driver load before touching anything and at unload.

### 15.5 Pcode mailbox

Registers: `PCODE_MAILBOX` `0x138124` (bit 31 busy/run, bits 23:16 parameter 2, bits 15:8 parameter 1, bits 7:0 command),
`PCODE_DATA0` `0x138128`, `PCODE_DATA1` `0x13812c`.

1. If bit 31 of the mailbox is set, the previous command is still running: fail or wait.
2. Write DATA0 (and DATA1, or 0).
3. Write the mailbox with bit 31 set and the command and parameters.
4. Poll until bit 31 clears (1 ms for most commands; some callers allow 150 ms or retry for seconds).
5. Read DATA0/DATA1 for results; the low 8 bits of the mailbox are the status: 0 success, 1 illegal command, 2 timeout, 3 illegal
   data, 4 illegal subcommand, 6 locked, `0x10` GT ratio out of range, `0x11` rejected.

Commands used on this family: `0x7e` DGFX status (parameter 0 = init status; data bit 0 = complete, bit 31 = PCIe link downgraded),
`0x7c` power setup (subcommand 4 read / 5 write the I1 current limit, 10.6 fixed point in bits 15:0; bit 31 of the data selects
watts instead of amperes).

The min-frequency table (commands `0x8` write, `0x9` read) ties the ring (LLC) frequency to the GT frequency. Both kernels write it
only on parts with an LLC shared with the CPU: for each GT ratio from RPn to RP0 (in 50 MHz units) write DATA0 = `ratio << 16 |
ratio` with command `0x8` (xe `xe_pcode.c` `xe_pcode_init_min_freq_table`; i915 `gt/intel_llc.c`). DG2, ATS-M, Meteor Lake and
Arrow Lake have no such LLC (`has_llc` is false in both kernels), so the table is never written on this family.

### 15.6 Thermal and energy

Hardware monitoring on DG2 and ATS-M (xe `xe_hwmon.c`, registers in `regs/xe_mchbar_regs.h`; i915 `i915_hwmon.c` uses the same
registers). The registers are the MCHBAR mirror at `0x140000` in BAR 0; none is required for operation. Meteor Lake and Arrow
Lake expose no GPU hardware-monitoring registers in either driver (the package belongs to the CPU).

| Offset | Register | Fields |
|---|---|---|
| `0x145930` (64-bit) | PACKAGE_POWER_SKU | bits 14:0 TDP, 30:16 minimum power, 46:32 maximum power (power units), 54:48 maximum time window |
| `0x145938` | PACKAGE_POWER_SKU_UNIT | bits 3:0 power unit, 12:8 energy unit, 19:16 time unit: each is a shift, the unit is 1 / 2^value (watts, joules, seconds) |
| `0x14593c` | PACKAGE_ENERGY_STATUS | 32-bit running energy counter in energy units; it wraps, so accumulate differences |
| `0x145978` | PACKAGE_TEMPERATURE | bits 7:0 package temperature in degrees Celsius |
| `0x1459a0` | PACKAGE_RAPL_LIMIT | bits 14:0 power limit 1 (power units), bit 15 enable, bits 23:17 time window: X = bits 23:22, Y = bits 21:17, window = (1 + X/4) * 2^Y time units |
| `0x1381b4` | GT_PERF_STATUS | bits 19:11 current frequency (15.2); bits 10:0 GT voltage in units of 2.5 mV |
| `0x1382c0` | VRAM_TEMPERATURE | bits 7:0 local-memory temperature in degrees Celsius (xe reads it on DG2 too; the register name in xe is that of the successor family) |

Conversions: power in microwatts = value * 1 000 000 >> power unit; energy in microjoules = value * 1 000 000 >> energy unit;
the time window in milliseconds = ((4 | X) << Y) * 1000 >> (time unit + 2). When writing a power limit, write the 15-bit value and
the enable bit together with a read-modify-write of bits 15:0 (leave the time window alone unless it is being changed). Neither
driver reads a fan speed on this family (the fan registers in xe are for later discrete parts).

### 15.7 Suspend and resume

Order used by the xe driver (`xe_pm.c`) for system suspend (S3/s2idle), and for runtime suspend when D3cold is allowed:

1. Stop protected-content sessions; stop display.
2. Evict every buffer in local memory to system memory (DG2/ATS-M: local memory loses its contents in D3cold). Pinned kernel
   buffers needed to restart the GT (context images, GuC buffers, page tables) are saved too and restored first on resume.
3. Per GT: sanitize (stop submission), take all forcewake domains, suspend the GuC/HuC (tell the GuC to stop, as in
   [GuCHuC.md](GuCHuC.md) 15.3), disable power gating.
4. Disable interrupts (14.1 step 1).

Runtime suspend without D3cold (D3hot) skips step 2 and suspends each GT with the GuC kept loaded. xe allows D3cold on a discrete
card only while less than 300 MiB of local memory is in use (a tunable threshold), because everything in use must be copied out.

Resume (system, or runtime from D3cold):

1. Wait for pcode to report initialization complete (15.5, `0x7e`).
2. Re-apply the device-level workaround (DG2: 22010954014, see 16.1); keep RC6 disabled until the GuC is back.
3. Restore the pinned kernel buffers to local memory; re-enable interrupts.
4. Restart each GT as after a full reset: program PAT (9.5), MCR implicit defaults (6.3), the saved GT workaround registers, WOPCM
   (8.2), each engine's hardware status page address (`RING_HWS_PGA`), reload GuC/HuC firmware (8), MOCS (9.6), engine workaround
   registers, CCS mode (10.6), start the GuC, restore frequency limits.
5. Restore the remaining (user) buffers; restart display and protected content.

Runtime resume from D3hot only re-enables interrupts and resumes the GTs whose firmware stayed loaded.

i915 (the default Linux driver for this family) splits the same work across the kernel's suspend phases (`i915_driver.c`
`i915_drm_prepare`, `i915_drm_suspend`, `i915_drm_suspend_late`, `i915_drm_resume_early`, `i915_drm_resume`;
`gem/i915_gem_pm.c` `i915_gem_backup_suspend`):

| Phase | i915 | xe equivalent |
|---|---|---|
| prepare | stop protected content; evict unpinned local-memory buffers with the GPU; quiesce the GT; evict again including pinned buffers not needed for restart, still with the GPU; then copy the rest with the CPU | steps 1-2 (xe evicts in one pass after stopping display) |
| suspend | display off; interrupts off; GGTT state saved; display firmware (DMC) suspended | display off, step 4 |
| suspend late | protected content suspended; GT suspend late (GuC/HuC stopped, power gating and RC6 off); uncore (forcewake) suspended; display late suspend | step 3 |
| resume early | per GT early resume (forcewake and register access back) | resume step 1-2 |
| resume | wait for pcode; sanitize the GPU (full GT reset); GGTT restore; PAT; display firmware; interrupts on; GEM resume (restart GT, GuC, restore buffers); clock-gating setup; display resume | resume steps 1-5 |

Differences that matter to firmware: i915 evicts local memory before the GT is idle as well as after (two GPU passes), xe only
after display stops; i915 resets the GPU ("sanitize") on resume before restoring the GGTT, xe restarts each GT through the reset
path. Both wait for pcode before anything else on resume and both stop the GuC before power-off; neither documents a firmware
requirement beyond that, so either order works with the same firmware.

## 16. Quirks and workarounds

The complete tables (register, bits, condition) are in [XeHPG.Workarounds.md](XeHPG.Workarounds.md). A driver for this family is
not correct without them: several fix hangs and corruption that appear in ordinary use. This section explains the ones that shape
driver design.

### 16.1 Kernel side

| Topic | Platforms | What to do |
|---|---|---|
| TLB | DG2 (18018781329), 12.70-12.74 (14018575942), media 13.00 | Force fast-TLB misses with the `*_MOD_CTRL` bits; DG2 also needs the invalidation mode bits of `XEHP_GAMCNTRL_CTRL` (1509235366) |
| Compute slices | DG2 (14019159160, 16019325821, 14014475959) | Fixed CCS mode instead of dynamic balancing (10.6); hold compute contexts at switch-out (10.5) |
| Reset | DG2 (22011100796) | Reset each engine before a full GT reset (15.4) |
| Reset | pre-12.70 | The first reset request can be lost: issue it twice (15.4) |
| Media GT reset | media 13.00 (14015076503) | Prepare the GSC first (8.3) |
| Copy engine hang | 12.55-12.71 (16018031267, 16018063123) | Round-robin blitter arbitration plus a dummy fill blit at each context restore (10.5) |
| Depth flush | DG2, 12.70-12.74 (14016712196) | Extra depth-flush `PIPE_CONTROL` before the end-of-job flush (10.4) |
| Default context | 12.55, 12.70 and later (14019789679) | Emit all 3D state headers when recording the default image (10.2) |
| Draw watermark | DG2, 12.70/12.71 steppings A0 to before B0 (16014892111) | Load `DRAW_WATERMARK` = `0x3ff` from the indirect context batch; later steppings: context register list |
| Instruction cache | DG2-G11 (16013000631) | `PIPE_CONTROL` instruction cache invalidate at context restore |
| Context isolation | DG2-G11 (22012727170, 22012727685) | GuC flag |
| Scratch page | DG2-G10, G12 (22014953428) | Every address space gets a scratch page behind unmapped addresses |
| Stolen memory | media 13.00 (14019821291) | Clip at GSCPSMI_BASE (9.2) |
| Media GuC memory | media 13.00 (22016122933) | Uncached mappings for buffers shared with the media GuC |
| Object preemption | DG2, early Meteor Lake (14015141709) | `CS_CHICKEN1` bit 0 has no effect; do not advertise object-level preemption control |
| Small BAR | DG2/ATS-M | BAR 2 may be 256 MiB: track which part of local memory the CPU can map (9.1) |
| Local memory mapping | DG2/ATS-M | 64 KiB pages and alignment everywhere, including the GGTT (9.1, 9.3) |
| Timestamp restore | version 12 context restore (i915; xe only on 12.00-12.10) | Reload the context timestamp through CS_GPR0 and write it twice from the indirect context batch (10.5) |
| Clock gating | DG2 (22010954014, device level) | Set `SGSI_SIDECLK_DIS` in `XEHP_CLOCK_GATE_DIS` per tile at probe and on every resume (15.5) |

Arrow Lake (12.74) needs none of the stepping-limited Meteor Lake entries; it takes the "12.70-12.74" rows.

### 16.2 User-space side

The Mesa table in the companion lists every workaround with the action taken. The ones with the widest effect:

- Flushes: extra `PIPE_CONTROL`s around depth/stencil state changes (14014097488, 14016712196, 18019816803), stream output
  (16011411144), short point/line draws (22014412737), every third primitive (16014538804), pipeline selection (16013063087), base
  address changes on DG2-G11 (16013000631), and the compute-engine flush set (14015782607).
- Tessellation and geometry distribution limits (14015055625, 22012699309, 14019166699, 14014851047).
- Blending with MSAA (14018912822).
- Mesh/task state reset (16014390852).
- Surface placement: 64 KiB alignment across engines (22015614752); compressed depth/stencil copies on the render engine
  (22019225126).
- Copy engine dummy blit (16018063123).
- hwconfig: ignore the GS thread count on Meteor Lake/Arrow Lake (18040209780).

## 17. Kernel-to-user interface

A driver stack needs a way to tell its user-space half what the hardware is. The Linux interfaces are the model; they also define
what Mesa expects if it is to be run unchanged. Full structure layouts are in the kernel headers `include/uapi/drm/i915_drm.h` and
`include/uapi/drm/xe_drm.h`.

### 17.1 Information user space needs

| Item | Source in hardware | i915 | xe |
|---|---|---|---|
| PCI device ID, revision | PCI config | `I915_PARAM_CHIPSET_ID`, `I915_PARAM_REVISION` | config query key 0 (revision in bits 31:16... see header; device ID in the low 16 bits) |
| Graphics version/stepping | GMD_ID (Meteor Lake on) or tables | derived by Mesa from the device ID | GT list query (`ip_ver_major/minor/rev`) |
| Engines | fuses (7.5) | query 2 (engine info): class, instance, capabilities | query 0 (engines): class, instance, gt_id |
| Memory regions | 9.1 | query 4: class (0 system, 1 device), instance, probed size, unallocated size, CPU-visible size | query 1: class, instance, min page size, total, used, CPU-visible size |
| Minimum alignment | 9.1 | implied: 64 KiB for device memory | config key 2 |
| VA bits | 48 | `I915_CONTEXT_PARAM_GTT_SIZE` | config key 3 |
| Topology | DSS and EU fuses (7.5) | query 1 (slice/subslice/EU masks), query 6 (geometry subslices) | query 5: masks of type 1 geometry DSS, 2 compute DSS, 3 L3 banks, 4 EUs per DSS, 5 SIMD16 EUs per DSS |
| hwconfig blob | GuC (8.4) | query 5 | query 4 |
| Timestamp frequency | RPM_CONFIG0 (7.4) | `I915_PARAM_CS_TIMESTAMP_FREQUENCY` | GT list query (`reference_clock`) |
| GuC/HuC versions | firmware | query 7 (GuC submission version), `I915_PARAM_HUC_STATUS` | query 7 |
| PAT indices | 9.5 | fixed per platform in Mesa; `I915_GEM_CREATE_EXT_SET_PAT` (extension 2) | per-bind `pat_index` in VM_BIND |
| Flat CCS / VRAM flags | 9.1, 9.7 | `I915_PARAM_HAS_FLAT_CCS`... derived from device info in Mesa | config key 1 flags (bit 0: has VRAM) |

### 17.2 Objects and operations

| Operation | i915 | xe |
|---|---|---|
| Create buffer | `GEM_CREATE_EXT` with extension 0 (memory regions: ordered list of class/instance placements), extension 1 (protected content); flag `NEEDS_CPU_ACCESS` forces placement in the CPU-visible part of device memory (with system memory as fallback in the list) | `GEM_CREATE` (ioctl 1): size, placement mask of region instances, flags (defer backing, scanout, needs visible VRAM), CPU caching (1 write-back, 2 write-combine) |
| Map | `GEM_MMAP_OFFSET` (fixed mode on discrete: the kernel picks WC for device memory, WB for system) | `GEM_MMAP_OFFSET` (ioctl 2) |
| Address space | `GEM_VM_CREATE`; binding by soft-pinned addresses in the execbuffer object list | `VM_CREATE` (3), `VM_BIND` (5): map, unmap, map userptr, unmap all, prefetch; null/sparse bindings; asynchronous with sync objects |
| Context / queue | `GEM_CONTEXT_CREATE_EXT` with engine map, VM, priority, persistence, protected content | `EXEC_QUEUE_CREATE` (6): VM, engine class/instance list (width and placements for parallel/virtual engines), priority and timeslice properties |
| Submit | `GEM_EXECBUFFER2`: batch object, engine index, fences | `EXEC` (9): queue, batch address(es), sync array (sync objects, timeline points, user fences) |
| Wait | sync objects, `GEM_WAIT` | sync objects, `WAIT_USER_FENCE` (10) |
| Reset status | `GET_RESET_STATS` | `EXEC_QUEUE_GET_PROPERTY` (8): ban status |
| Purgeable | `GEM_MADVISE` | `MADVISE` (12) |
| Observation | perf (OA) stream open | `OBSERVATION` (11): OA and EU stall streams |

xe ioctl numbers (added to the DRM driver-private base): 0 device query, 1 GEM create, 2 mmap offset, 3 VM create, 4 VM destroy,
5 VM bind, 6 exec queue create, 7 exec queue destroy, 8 exec queue get property, 9 exec, 10 wait user fence, 11 observation,
12 madvise. xe engine classes: 0 render, 1 copy, 2 video decode, 3 video enhance, 4 compute, 5 VM-bind (software). i915 engine classes:
0 render, 1 copy, 2 video, 3 video enhance, 4 compute.

Which Linux driver binds: i915 officially supports DG2, ATS-M and Meteor Lake/Arrow Lake; the xe driver supports them only when
forced with its `force_probe` parameter.

### 17.3 What the kernel half must guarantee to user space

- New buffers read as zero, and their flat CCS is cleared (9.7).
- Buffers in device memory can be evicted to system memory and back transparently, including their CCS.
- The default context state is the recorded image with the context workarounds (10.2); user batches may change only non-privileged
  registers plus the whitelisted ones (7.2).
- Batches run with the pre-parser enabled and arbitration on; the kernel's own flushes surround them (10.4).
- Per-engine MOCS and PAT tables are as in 9.5 and 9.6: Mesa hard-codes the indices.
- On aux-map platforms user space owns the aux table and its base register (9.9).

## 18. Implementation checklist

Bring-up order with a test for each step.

1. **PCI and BARs**: match the device ID (section 1); map BAR 0 (16 MiB) and BAR 2. Test: read GMD_ID `0xd8c` on Meteor Lake (expect
   architecture 12, release 70/71/74) and `0x380d8c` (13.00).
2. **Driver FLR** (15.4), then on discrete parts wait for pcode initialization (`0x7e`, 15.5). Test: status bit 0 set within 3 minutes.
3. **Forcewake** (section 6): wake the GT domain, read back the ack. Test: a register in the GT range reads non-zero/non-`0xffffffff`
   only while the wake is held.
4. **MCR steering tables** (section 6). Test: steered reads of the DSS fuse registers return the same value for every valid instance.
5. **Fuses and topology** (7.5): engine mask, DSS masks, EU count, L3 banks.
6. **Memory probing**: local memory size, flat-CCS base, stolen memory (9.1, 9.2). Test: sizes add up to the card's memory;
   write and read back a page through BAR 2.
7. **GGTT** (9.3): clear all entries to a scratch page; map a test page, read it through the GGTT aperture-less path (bind and use
   as a ring later).
8. **PAT, MOCS** (9.5, 9.6). Test: read the registers back (steered).
9. **GT workarounds and tunings** (7.3). Test: read back and compare every entry that is verifiable.
10. **Interrupts** (section 14). Test: `MI_USER_INTERRUPT` arrives from step 12.
11. **Context image** (10.1) and **execlist port** (10.3) for a kernel context on each engine.
12. **First batch**: `MI_STORE_DATA_IMM` to a GGTT page, `MI_USER_INTERRUPT`, `MI_BATCH_BUFFER_END`. Test: the value appears and the
    interrupt arrives, on every engine.
13. **Default context recording** (10.2) with context workarounds. Test: a new context reads the workaround values back through
    `MI_STORE_REGISTER_MEM`.
14. **PPGTT** (9.4): 4 KiB system pages first, then 64 KiB local-memory pages, then 2 MiB. Test: blit between two mappings and
    compare.
15. **Copy engine services**: clear, copy, CCS save/restore/clear (9.7). Test: fill compressed data by rendering or write CCS bytes
    directly, read them back with a control-surface copy.
16. **GuC**: WOPCM, load, hwconfig, submission, power control ([GuCHuC.md](GuCHuC.md)). Test: hwconfig blob parses; jobs complete
    through GuC submission.
17. **Engine and GT reset** (15.4) with a deliberately hanging batch (`MI_BATCH_BUFFER_START` to itself).
18. **CCS mode** (10.6) and a `COMPUTE_WALKER` test kernel (11.3).
19. **3D**: initialization batch (11.2), a triangle to a Tile4 target, then compression (11.6), MSAA, mesh, ray tracing (11.5).
20. **Media GT on Meteor Lake**: repeat steps 3, 8, 9, 11, 12, 16, 17 for the second GT with its own forcewake, GuC and reset.
21. **HuC / GSC** authentication, video decode.
22. **Power**: RC6 through GuC, power gating, runtime suspend (D3hot; local memory content must be saved or kept by firmware on
    D3cold).
23. **Display**: see [DisplaySkylakeAndLater.md](DisplaySkylakeAndLater.md).
24. **Video**: per codec as in [XeHPG.VideoProgramming.md](XeHPG.VideoProgramming.md), VEBOX with
    [XeHPG.CommandsVebox.md](XeHPG.CommandsVebox.md). Test: decode a conformance stream and compare the frame CRC registers with
    a software decoder.
25. **Optional units**: PXP on Meteor Lake (13.2; test: the session's bit is set in KCR_SIP), OA (13.3; test: periodic reports with
    increasing timestamps), SR-IOV on ATS-M (13.4), hardware monitoring on DG2 (15.6; test: the energy counter grows under load).

## 19. Open gaps

Sources searched for every entry: Linux (xe and i915), Mesa (current and mesa-amber), igt-gpu-tools, the Intel media driver, the
Intel compute runtime, the Intel Graphics Compiler, and the firmware containers in linux-firmware (headers only). No entry below is
a fact a driver cannot do without; each is either a hardware detail a driver does not need or a documented behaviour that only a
run on the hardware can confirm.

### Not needed by a driver

- **DG2 per-unit hardware error registers** (14.3). Only the three device error source registers are known for DG2; xe's per-unit
  GT and SoC error registers are read only on Battlemage and Ponte Vecchio (`xe/xe_hw_error.c`), and i915 has no hardware error
  handling. Both Linux drivers run DG2 by logging and clearing the source bits, which is what 14.3 describes, so a driver does not
  need the per-unit layout. To learn it anyway: on a DG2 card, read the later family's GT and SoC error registers
  (`xe/regs/xe_hw_error_regs.h`), note which are implemented (writable, not `0xffffffff`), and whether they latch when a device
  error source bit is set.
- **MemHit hit-group record pointer units** (11.5). IGC gives 16-byte units for both 22-bit halves, Mesa's field comment 32-byte
  units for the high half. Neither Mesa nor IGC reads the field; a driver computes the shader record address itself.
- **HuC error mask `0xfffe`** ([XeHPG.VideoProgramming.md](XeHPG.VideoProgramming.md) 4). Defined by the media driver but read
  nowhere; the conversion-failed bit and the firmware-loaded bit, which are used, are documented.

### Needs a hardware test

The behaviour below is documented by a source, or two sources disagree; only hardware can confirm which is right. None of this
document was tested on hardware: everything comes from reading the sources listed in section 2.

- **MSI-X capability** (4.2). xe uses MSI-X and memory-based interrupts when the function has an MSI-X capability; i915 always
  uses MSI. Whether DG2, ATS-M, Meteor Lake or Arrow Lake have one is not in any source. Test: read the PCI capability list of
  the GPU function and look for capability ID `0x11`; if present, check that engine interrupts arrive through the memory-based
  interrupt page.
- **Context image lists for copy and compute engines** (10.1). xe writes the 13-register list for the copy engine and the
  15-register non-render list for compute; i915 writes the 15-register list for copy and the render list for compute. Test:
  let the hardware save a context of each engine and dump dwords `0x01`-`0x21` and the tail of the register-state page; the saved
  LRI headers show the real lists. Also compare the hardware-saved size against hwconfig key 62 to check the allocation sizes.
- **i915 versus xe choices**: TLB invalidation by register versus through the GuC on DG2 (9.8), the number of compute engines
  exposed and CCS mode (10.6), and which stepping-limited workarounds Arrow Lake receives (16.1, workaround companion). Both
  behaviours are documented; test each on the hardware (invalidation latency and correctness under a page-table stress test,
  compute throughput per CCS mode, a workaround-register dump on an Arrow Lake part).
- **Multi-quad BVH leaves** (11.5). IGC defines the "last" bit of a quad leaf as the end of a leaf list; Mesa always writes one
  quad per leaf. Test: build a leaf of two and three quad blocks with the block increment set accordingly and check that every
  triangle is hit.
- **Video sequences** ([XeHPG.VideoProgramming.md](XeHPG.VideoProgramming.md)). Taken from the media driver and cross-checked against
  Mesa's Vulkan video; never run on this family by this project. Test: decode the conformance streams of each codec and compare
  the output CRC registers with a software decoder.
- **OA, PXP and SR-IOV** (13.2-13.4). Documented from the xe driver only (i915 does the same for OA and PXP); test with a periodic
  OA stream on DG2, a PXP session on Meteor Lake, and a virtual function on ATS-M.
- **VEBOX IECP state layout** ([XeHPG.CommandsVebox.md](XeHPG.CommandsVebox.md)). The DG2 media-driver header's comments give a
  115-dword block, its structures (which the driver fills) a 133-dword block; the Meteor Lake header agrees with 133. Test: run a
  VEBOX colour-processing job with a recognisable TCC setting at each of the two offsets and see which one takes effect.
- **VP8 decode error count** ([XeHPG.VideoProgramming.md](XeHPG.VideoProgramming.md) 1). The media driver reads MFX_MB_COUNT bits
  15:0 for AVC, MPEG-2 and JPEG but bits 31:18 for VP8. Test: decode a corrupted VP8 stream and read the register.
- **35-bit LMTT tables on ATS-M** (13.4). Linux's default build writes the 37-bit hardware layout with smaller page tables; test
  that a VF whose memory lies wholly below 32 GiB works with them, and that a 37-bit table reaches memory above 32 GiB.
- **Trace-ray control "instance"** (11.5). Only IGC's OpenCL ray-query library uses it; test a two-level ray query that forwards a
  transformed ray to a bottom-level structure and check that hits of both levels are kept.

Conventions rather than gaps: the software stack frame layout and the hot zone of ray tracing (11.5) are Mesa's conventions, not
hardware requirements; only their placement relative to the hardware stacks matters.
