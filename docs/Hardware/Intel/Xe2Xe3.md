# Intel Xe2 and Xe3 (Lunar Lake, Battlemage, Panther Lake and later)

This document describes the Intel graphics IP generations that follow Xe-HPG: **Xe2** (graphics version 20), **Xe3** (version 30) and
**Xe3P** (version 35), with the media IP that ships beside them. It is written for someone implementing a driver from nothing. It
covers what is new or different in these generations in full, and links to the sibling documents for the parts that are unchanged
since Gen12 and Xe-HPG:

- [XeHPG.md](XeHPG.md): DG2 and Meteor Lake, the direct predecessor. The 3D pipeline, the compute walker, ray tracing, mesh shading
  and the blitter are inherited from there.
- [Gen12XeLP.md](Gen12XeLP.md): the Gen12 base that Xe-HPG extends.
- [MemoryAndSubmission.md](MemoryAndSubmission.md): the GGTT and PPGTT, logical ring contexts and execlists, forcewake, as shared by
  all Gen8+ devices.
- [GuCHuC.md](GuCHuC.md): the GuC, HuC and GSC firmware: containers, upload, the command transport, scheduling and power control.
- [DisplaySkylakeAndLater.md](DisplaySkylakeAndLater.md): the display engine (planes, pipes, PLLs, PHYs, link training).
- [ExecutionUnitIsa.md](ExecutionUnitIsa.md): the EU instruction set that shaders are compiled to.

Companion files, generated from the machine-readable sources:

- [Xe2Xe3.Registers.md](Xe2Xe3.Registers.md): every MMIO register and field the kernel driver names.
- [Xe2Xe3.Commands.md](Xe2Xe3.Commands.md): every command packet, with all fields.
- [Xe2Xe3.Structures.md](Xe2Xe3.Structures.md): state structures, batch-programmed registers, enumerations, ray-tracing structures.
- [Xe2Xe3.Workarounds.md](Xe2Xe3.Workarounds.md): the register workarounds, tunings and whitelists with their conditions.
- [Xe2Xe3.VideoCommands.md](Xe2Xe3.VideoCommands.md): the VVCP and AQM command layouts, the media command changes against Xe-HPG,
  the VVC and AV1 buffer and row-store tables.
- [Xe2Xe3.OaCounters.md](Xe2Xe3.OaCounters.md): every performance-counter metric set of Lunar Lake, Battlemage and Panther Lake, with
  the counters and their equations.
- [Xe2Xe3.OaConfigs.md](Xe2Xe3.OaConfigs.md): the register programming of those metric sets.
- [Xe2Xe3.OaIgt.md](Xe2Xe3.OaIgt.md): the metric sets igt-gpu-tools has and Mesa lacks (Crescent Island including the MERT unit,
  five more Lunar Lake and Battlemage sets), and igt's changes to the shared sets.

Hand-written companion: [Xe2Xe3.VideoProgramming.md](Xe2Xe3.VideoProgramming.md), the video codec sequences that are new in this
family (13.1).

Numbers are hexadecimal when prefixed `0x`. Bit ranges are written `high:low`. "Masked register" means the upper 16 bits are
write-enable bits for the lower 16.

## 1. Scope and identification

### 1.1 Platforms

| Platform | Code | Kind | Graphics IP | Media IP | Display IP |
|---|---|---|---|---|---|
| Lunar Lake | LNL | integrated | 20.04 (Xe2-LPG) | 20.00 (Xe2-LPM) | 20.00 |
| Battlemage | BMG | discrete, local memory | 20.01, 20.02 (Xe2-HPG) | 13.01 (Xe2-HPM) | 14.01 |
| Panther Lake | PTL | integrated | 30.00, 30.01 (Xe3-LPG) | 30.00 (Xe3-LPM) | 30.00 |
| Wildcat Lake | WCL | integrated (handled as Panther Lake) | 30.03 | 30.02 | 30.02 |
| Nova Lake S/U/H/HX/UL | NVL-S | integrated | 30.04, 30.05 (which SKU has which: unknown) | 35.00 (Xe3P-LPM) | 35.00 |
| Nova Lake P | NVL-P | integrated | 35.10 (Xe3P-LPG) | 35.00 | 35.00 |
| Crescent Island | CRI | discrete, local memory, no display | 35.11 (Xe3P-XPC) | 35.03 (Xe3P-HPM) | none |

The platform a PCI device ID belongs to is fixed (next table). The IP versions are **not** taken from a table per platform: they are
read from the hardware (1.3). The driver's tables only say which IP versions exist and what each is called, so the version columns
above are inferred from the IP names (LPG and LPM are the integrated variants, HPG and HPM the discrete ones), from the order the
versions were added, and, for Wildcat Lake and Nova Lake, from these sources outside the xe driver:

- Wildcat Lake: the patch series that added it to xe (intel-xe list, June 2025) consists of "Add support for graphics IP version
  30.03" and "...media IP version 30.02" (both under the Xe3 heading) followed by the Wildcat Lake platform patch; i915's display
  table maps display IP 30.02 to the Wildcat Lake display description (`i915/display/intel_display_device.c`).
- Nova Lake S: igt-gpu-tools `lib/intel_device_info.c` gives it graphics version 30 and display version 35. With 30.00/30.01
  belonging to Panther Lake and 30.03 to Wildcat Lake, 30.04 and 30.05 are the remaining Xe3 graphics versions known to xe
  (`xe_pci.c`). Mesa splits the Nova Lake S device IDs into two configurations (`include/pci_ids/iris_pci_ids.h`,
  `intel_device_info.c`): 0xD740 (S) and 0xD743, 0xD745 (HX) without ray tracing, 0xD741 (U) and 0xD742 (H) with it, which fits two
  graphics IP versions; which configuration reports 30.04 and which 30.05 is not stated in any source read (Open gaps). 0xD74A and
  0xD74B are in the kernel's list only.
- Nova Lake media: intel-media-driver `media_softlet/linux/xe3p_lpm/ddi/media_sysinfo_nvl.cpp` registers the Nova Lake S device IDs
  as an Xe3 render / Xe3P media part and the Nova Lake P IDs as Xe3P / Xe3P; 35.00 is the only Xe3P-LPM media version in xe.
  The media driver also registers 0xD744 as Nova Lake S, an ID that neither the kernel (`pciids.h`) nor Mesa lists; the kernel
  does not bind it, so the media driver's entry has no effect on a mainline system.
- Nova Lake display: 35.00 is the only display version 35 in i915's table, and igt gives display version 35 for both Nova Lake parts.

Always decide by the value read from the device.

### 1.2 PCI IDs

Vendor 0x8086. Integrated devices and Battlemage are matched as PCI class "VGA display controller"; Crescent Island is matched on
its device IDs alone, whatever its class.

| Platform | Device IDs |
|---|---|
| Lunar Lake | 0x6420, 0x64A0, 0x64B0 |
| Battlemage G21 (subplatform) | 0xE202, 0xE209, 0xE20B (Arc B580), 0xE20C (Arc B570), 0xE20D, 0xE210, 0xE211 (Arc Pro B60), 0xE212 (Arc Pro B50), 0xE216 |
| Battlemage, other (G31) | 0xE220, 0xE221, 0xE222, 0xE223 |
| Panther Lake | 0xB080 to 0xB087, 0xB08F, 0xB090, 0xB0A0, 0xB0A1, 0xB0B0 |
| Wildcat Lake | 0xFD80, 0xFD81 |
| Nova Lake S | 0xD740, 0xD741, 0xD742, 0xD743, 0xD745, 0xD74A, 0xD74B |
| Nova Lake P | 0xD750 to 0xD757, 0xD75F |
| Crescent Island | 0x674C, 0x674D, 0x674E, 0x674F, 0x6750 |

Mesa additionally lists 0xE215 as Battlemage, which the kernel list does not have, and does not list 0xB0A1, 0xD74A, 0xD74B or any
Crescent Island ID. Mesa treats 0xD740, 0xD743 and 0xD745 (Nova Lake S, HX) and Wildcat Lake as having no ray tracing.

Crescent Island and Nova Lake P are bound by the Linux driver only when the user forces it (they are still under development there).

### 1.3 The GMD_ID register

Each GT has an identification register `GMD_ID` at offset 0xD8C (the media GT's copy is at 0x380D8C). It can be read before
forcewake is taken.

| Bits | Field | Meaning |
|---|---|---|
| 31:22 | architecture | 20, 30 or 35 for graphics; 13, 20, 30 or 35 for media |
| 21:14 | release | minor number of the IP |
| 13:6 | sub-IP flags | not used by the driver |
| 5:0 | revision | stepping: 0 = A0, 1 = A1, 2 = A2, 3 = A3, 4 = B0, 5 = B1, ... (four per letter) |

The IP version is written `architecture.release`, and the driver compares it as `architecture * 100 + release` (20.04 is 2004).
A value of zero or a version not in the table below means the device is not supported. Nova Lake P derives its *platform* stepping
from the PCI revision ID in the same way (A0 + revision); the IP steppings always come from `GMD_ID`.

| Graphics version | Name | Features beyond the Xe2 base |
|---|---|---|
| 20.01, 20.02 | Xe2-HPG | |
| 20.04 | Xe2-LPG | |
| 30.00, 30.01, 30.03, 30.04, 30.05 | Xe3-LPG | same feature set as Xe2 in the kernel driver |
| 35.10 | Xe3P-LPG | indirect ring state, uncorrectable-error reporting, multi-queue execution on copy and compute engines |
| 35.11 | Xe3P-XPC | as 35.10, but no render engine, no access counters, eight copy engines |

| Media version | Name |
|---|---|
| 13.01 | Xe2-HPM |
| 20.00 | Xe2-LPM |
| 30.00, 30.02 | Xe3-LPM |
| 35.00 | Xe3P-LPM |
| 35.03 | Xe3P-HPM (adds uncorrectable-error reporting) |

The display block has its own ID register at 0x510A0 with the same architecture and release fields; see
[DisplaySkylakeAndLater.md](DisplaySkylakeAndLater.md).

### 1.4 What the Xe2 base provides

All graphics versions from 20.00 on have: unified shared memory with recoverable page faults (USM), address-space IDs in the context,
the atomic-enable PTE bit, range-based TLB invalidation, access counters (not 35.11), a 64-bit context timestamp, flat CCS with
compression controlled per page through the PAT, and the engine set `rcs0`, `bcs0`, `bcs8`, `ccs0` to `ccs3`. The fuses decide which
of those exist on a given part (7.4). Media versions from 13.01 on provide `vcs0` to `vcs7`, `vecs0` to `vecs3` and `gsccs0`.

### 1.5 Per-platform properties

| Property | LNL | BMG | PTL, WCL | NVL-S | NVL-P | CRI |
|---|---|---|---|---|---|---|
| Local memory (VRAM), discrete | no | yes | no | no | no | yes |
| DMA address width (bits) | 46 | 46 | 46 | 46 | 46 | 52 |
| GPU virtual address width (bits) | 48 | 48 | 48 | 48 | 48 | 57 |
| Page-table levels | 5 (top level partly used) | 5 | 5 | 5 | 5 | 5 |
| Display engine | yes | yes | yes | yes | yes | no |
| Flat CCS | yes | yes | yes | yes | yes | no |
| GTs per tile | 2 | 2 | 2 | 2 | 2 | 2 |
| Scratch page needed for fault-mode VMs | yes | yes | yes | no | no | no |
| SR-IOV | no | yes | yes | yes | yes | yes |
| Protected content (PXP) | yes | no | yes | yes | no | no |
| Pcode mailbox power limits, thermal info | no | yes | no | no | no | yes |
| Fan-control and voltage-regulator late-bound firmware | no | yes | no | no | no | no |
| On-card flash (NVM) through GSC, CSC HECI | no | yes | no | no | no | NVM only |
| I2C controller in the device (microcontroller link) | no | yes | no | no | no | yes |
| SoC remapper (telemetry, system controller index) | no | telemetry | no | no | no | both |
| System controller mailbox, RAS error counters, MERT | no | no | no | no | no | yes |
| Hardware-assisted page reclaim, cached page tables | no | no | no | no | yes | no |
| PME wake from D3 handled by the driver | no | no | no | yes | yes | no |
| Pre-production hardware detection | no | yes | yes | yes | yes | yes |

Every platform allows a parallel (multi-context) submission on the video decode and video enhancement classes.

### 1.6 Mesa's view of the same devices

| Property | Xe2 (LNL, BMG) | Xe3 (PTL, WCL, NVL-S/U/H) | Xe3P (NVL-P) |
|---|---|---|---|
| `ver` / `verx10` | 20 / 200 | 30 / 300 | 35 / 350 |
| GRF registers per thread (EU register file) | 64 | 64, or variable with VRT (11.6) | as Xe3 |
| Threads per EU | 8 | 8 | 8 |
| EUs per subslice (placeholder; real value from hwconfig) | 16 | 16 | 16 |
| Maximum compute threads per DSS (placeholder) | 112 | 112 | 112 |
| Compute work-group thread limit | max compute threads | min(max compute threads, 32) | as Xe3 |
| Command prefetch distance to keep clear at the end of a batch: render / compute / other engines (bytes) | 4096 / 1024 / 512 | same | same |
| Largest shared local memory per thread group | 160 KiB preferred (128 KiB with workaround 16018610683) | 128 KiB, preferred 192 KiB | from hwconfig, per subslice |
| 64-bit float and integer in the EU | yes | yes | yes |
| Native 32x32 integer multiply, 64-bit semaphore token | no | no | yes |
| Auxiliary translation table (aux map) | no (flat CCS) | no | no |
| Ray tracing | yes | yes except WCL and NVL-S/HX | yes |
| Mesh shading, coarse pixel shading | yes | yes | yes |

Stepping from PCI revision as used by the shader compiler: LNL and BMG 0 = A0, 1 = A1, 4 = B0; PTL 0 = A0, 4 = B0; NVL-P 0 = A0; any
other revision is treated as a release stepping.

## 2. Sources

Linux, `drivers/gpu/drm/xe/`:

- Identification and platform data: `xe_pci.c`, `xe_pci_types.h`, `xe_step.c`, `include/drm/intel/pciids.h`.
- Registers: `regs/*.h`, `xe_pcode_api.h`.
- Register access and steering: `xe_mmio.c`, `xe_force_wake.c`, `xe_gt_mcr.c`, `xe_reg_sr.c`, `xe_rtp.c`.
- Bring-up: `xe_device.c`, `xe_tile.c`, `xe_gt.c`, `xe_gt_clock.c`, `xe_gt_topology.c`, `xe_hw_engine.c`, `xe_gt_ccs_mode.c`,
  `xe_gt_idle.c`, `xe_uc.c`, `xe_uc_fw.c`, `xe_guc.c`, `xe_guc_ads.c`, `xe_guc_pc.c`, `xe_guc_rc.c`, `xe_gsc.c`, `xe_pcode.c`.
- Memory: `xe_vram.c`, `xe_ttm_stolen_mgr.c`, `xe_ggtt.c`, `xe_pt.c`, `xe_pat.c`, `xe_mocs.c`, `xe_tlb_inval.c`,
  `xe_guc_tlb_inval.c`, `xe_migrate.c`, `xe_device.c` (cache flushes).
- Submission: `xe_lrc.c`, `xe_lrc.h`, `xe_ring_ops.c`, `xe_exec_queue.c`, `instructions/*.h`.
- Interrupts, power, reset: `xe_irq.c`, `xe_memirq.c`, `xe_pm.c`, `xe_gt.c`, `xe_device.c`.
- Late binding: `xe_late_bind_fw.c`, `xe_late_bind_fw_types.h`, `include/drm/intel/intel_lb_mei_interface.h`, `abi/uc_fw_abi.h`.
- Workarounds: `xe_wa.c`, `xe_wa_oob.rules`, `xe_device_wa_oob.rules`, `xe_tuning.c`, `xe_reg_whitelist.c`.
- Interface: `include/uapi/drm/xe_drm.h`.
- Display identification: `drivers/gpu/drm/i915/display/intel_display_device.c`, `intel_display_regs.h`.
- Survivability, flash, I2C: `xe_survivability_mode.c`, `xe_survivability_mode_types.h`, `xe_nvm.c`, `xe_i2c.c`, `xe_i2c.h`,
  `regs/xe_i2c_regs.h`, `xe_amc.c`, `xe_hw_error.c`, `xe_ras.c`; `drivers/mtd/devices/mtd_intel_dg.c`; late-binding transport:
  `drivers/misc/mei/mei_lb.c`, `mkhi.h`.
- Performance counters (13.2, 13.3): `xe_oa.c`, `xe_oa_types.h`, `regs/xe_oa_regs.h`, `xe_eu_stall.c`, `regs/xe_eu_stall_regs.h`,
  `xe_wa_oob.rules`, `xe_device_wa_oob.rules`.
- Hardware errors and RAS (14.5, 14.7): `xe_hw_error.c`, `regs/xe_hw_error_regs.h`, `regs/xe_gsc_regs.h`, `xe_drm_ras.c`, `xe_ras.c`,
  `xe_ras_types.h`, `xe_pci_error.c`, `xe_ttm_vram_mgr.c`, `xe_guc.c`, `xe_guc_ct.c`, `xe_guc_submit.c`, `abi/guc_actions_abi.h`,
  `abi/guc_klvs_abi.h`, `xe_soc_remapper.c`, `regs/xe_soc_remapper_regs.h`, `xe_vsec.c`, `regs/xe_pmt.h`, `xe_hwmon.c`,
  `xe_debugfs.c`, `xe_device.c`, `xe_device_sysfs.c`, `xe_mmio.c`, `regs/xe_regs.h`, `xe_mert.c`, `regs/xe_mert_regs.h`,
  `regs/xe_irq_regs.h`; outside the driver: `drivers/gpu/drm/drm_ras.c`, `include/uapi/drm/drm_ras.h`,
  `Documentation/netlink/specs/drm_ras.yaml`, `include/linux/intel_vsec.h`, `Documentation/ABI/testing/sysfs-driver-intel-xe-gpu`.
- i915, for the context-image offsets of 10.3: `drivers/gpu/drm/i915/gt/intel_lrc_reg.h`, `intel_lrc.c`, `intel_context_sseu.c`.
- Linux v6.10 `drivers/gpu/drm/xe/xe_gt_pagefault.c` and `xe_guc_fwif.h`, for the access-counter descriptor of 9.4.3 (removed
  from later kernels).

Mesa:

- Command and state descriptions: `src/intel/genxml/xe2.xml`, `xe2_rt.xml`, `xe3.xml`, `xe3_rt.xml`, `xe3p.xml`, and the older
  files they import (`gen125.xml` down to `gen40.xml`); `src/intel/genxml/intel_genxml.py` for the import rules.
- Device data: `src/intel/dev/intel_device_info.c`, `src/intel/dev/mesa_defs.json`, `include/pci_ids/iris_pci_ids.h`.
- Surface layout: `src/intel/isl/isl_gfx20.c`, `isl.c`, `isl_surface_state.c`, `isl_format.c`.
- State emission: `src/intel/vulkan/genX_init_state.c`, `genX_cmd_buffer.c`, `genX_cmd_compute.c`, `genX_cmd_draw.c`,
  `genX_query.c`; `src/gallium/drivers/iris`.
- Kernel interface use: `src/intel/vulkan/xe/anv_kmd_backend.c`, `src/intel/common/xe/`, `src/intel/dev/xe/`.
- Workaround actions: the files listed per identifier in [Xe2Xe3.Workarounds.md](Xe2Xe3.Workarounds.md); register blocks:
  `src/intel/common/intel_common.c`; compressed scanout: `src/intel/isl/isl_drm.c`, `src/gallium/drivers/iris/iris_resource.c`.
- Performance counters: `src/intel/perf/oa-lnl.xml`, `oa-bmg.xml`, `oa-ptl.xml` (the metric sets), `intel_perf.c`, `intel_perf.h`
  (report layout), `src/intel/perf/xe/intel_perf.c` (configuration upload, EU stall records), `src/intel/tools/intel_monitor_eustall.c`,
  `intel_monitor.c` and `src/intel/vulkan/anv_shader.c` (EU stall instruction-pointer unit and base).
- Video (13.1): `src/intel/vulkan/genX_cmd_video.c`, `genX_cmd_video_enc.c`.

Other sources, each named again beside the facts taken from it:

- igt-gpu-tools: `lib/intel_device_info.c` (platform versions), `lib/intel_blt.c` (`XY_FAST_COPY_BLT` fields),
  `tests/intel/xe_oa.c`, `lib/xe/xe_oa.c`, `lib/xe/oa-configs/oa-metricset-codegen.py` (media and MERT OA report offsets,
  13.2.2), `lib/xe/oa-configs/oa-cri.xml`, `oa-lnl.xml`, `oa-bmg.xml` (metric sets Mesa lacks, in
  [Xe2Xe3.OaIgt.md](Xe2Xe3.OaIgt.md)), commit fdd72b2.
- intel-media-driver: `media_softlet/linux/xe3p_lpm/ddi/media_sysinfo_nvl.cpp` (Nova Lake media); for 13.1 the codec, hardware
  interface and register files under `media_softlet/agnostic/Xe2_M_plus/`, `Xe3_M_plus/`, `Xe3P_M_plus/`, `common/`, listed with
  their facts in [Xe2Xe3.VideoProgramming.md](Xe2Xe3.VideoProgramming.md).
- The intel-xe mailing-list series "Add WildCat Lake support" (lists.freedesktop.org intel-xe archive, June 2025, revisions 1 to
  6; patch "drm/xe/xe3: Add support for graphics IP version 30.03"), and the xe commits it became, for the Wildcat Lake IP versions.
- intel-media-driver also registers 0xD744 for Nova Lake S (1.1); mainline does not.

## 3. Hardware overview

A device is one or more **tiles**; every platform here has one. A tile holds two **GTs**:

- The **primary GT** (GT 0): the 3D/compute core. It contains the render command streamer (RCS), the copy engines (BCS), the compute
  command streamers (CCS), the execution units grouped into Xe-cores (called dual subslices, DSS, in register names), the L3 cache
  (called L2 in some Xe2 names), the global GTT and the primary GuC.
- The **media GT** (GT 1): the video decode boxes (VCS), video enhancement boxes (VECS), the GSC command streamer (GSCCS, which talks
  to the graphics security controller), and its own GuC, HuC, forcewake domains, reset, clock and steering. Its registers are the
  same as the primary GT's but displaced by 0x380000.

Shared between them: the interrupt tree, the GGTT (owned by the tile), the pcode mailbox, the SoC/G-unit registers, local memory
(on discrete parts) and the display engine.

### 3.1 Engines

| Engine | Class | Instance | MMIO base | GT | Forcewake domain |
|---|---|---|---|---|---|
| rcs0 | render | 0 | 0x2000 | primary | render |
| bcs0 | copy | 0 | 0x22000 | primary | GT |
| bcs1 to bcs8 | copy | 1 to 8 | 0x3E0000, 0x3E2000, 0x3E4000, 0x3E6000, 0x3E8000, 0x3EA000, 0x3EC000, 0x3EE000 | primary | GT |
| ccs0 to ccs3 | compute | 0 to 3 | 0x1A000, 0x1C000, 0x1E000, 0x26000 | primary | render |
| vcs0 to vcs7 | video decode | 0 to 7 | 0x1C0000, 0x1C4000, 0x1D0000, 0x1D4000, 0x1E0000, 0x1E4000, 0x1F0000, 0x1F4000 | media | media VDBOX n |
| vecs0 to vecs3 | video enhancement | 0 to 3 | 0x1C8000, 0x1D8000, 0x1E8000, 0x1F8000 | media | media VEBOX n |
| gsccs0 | other | 6 | 0x11A000 | media | GSC |

Media engine bases are given without the 0x380000 displacement; add it when accessing them. Class numbers differ by context:

| Class | Hardware (interrupt identity, context descriptor) | GuC | User interface (`xe_drm.h`) |
|---|---|---|---|
| render | 0 | 0 | 0 |
| video decode | 1 | 1 | 2 |
| video enhancement | 2 | 2 | 3 |
| copy | 3 | 3 | 1 |
| other (GuC, GSC, crypto) | 4 | 5 | not exposed |
| compute | 5 | 4 | 4 |

Xe2 and Xe3 graphics expose `bcs0` and `bcs8` only as candidates; which copy engines exist beyond `bcs0` is not fused on these
versions (7.4). When page faults are in use, the last copy engine is reserved for the driver's own page-table and migration jobs.

### 3.2 Xe-cores, nodes and caches

Execution units are grouped into Xe-cores. A fuse mask says which Xe-cores exist; separate masks cover the geometry pipeline and the
compute pipeline (on these parts they are normally equal). Xe-cores are grouped for register steering (6.3). The L3 cache is built
from banks, four per **node**; the node enable mask and the per-node bank mask are fuses. Xe2 adds a transient display cache (TDF)
on discrete parts and a page-granular compression state held in the flat CCS, selected per page through the PAT.

### 3.3 Firmware processors

Each GT's GuC schedules that GT's engines and is the only supported submission path; the media GT's HuC authenticates media
firmware; the GSC (reached through the GSCCS engine and through an MEI/HECI interface) loads HuC with full authentication, runs
protected content sessions and, on Battlemage, owns the on-card flash. See [GuCHuC.md](GuCHuC.md).

## 4. Bus resources

| Resource | Use |
|---|---|
| BAR 0 (64-bit, memory), "GTTMMADR" | 16 MiB per tile. Bytes 0 to 4 MiB: registers. Bytes 8 MiB to 16 MiB: the GGTT page-table entries (8 bytes each, so 1,048,576 entries, 4 GiB of GGTT address space). |
| BAR 2 (64-bit, prefetchable), "LMEMBAR" | Discrete: the CPU aperture onto local memory. Integrated: the aperture onto stolen memory; the stolen region starts 8 MiB into it. |
| SR-IOV VF BAR 2 (capability BAR index 2, resource 9) | Local memory of virtual functions |
| Interrupt | MSI by default; MSI-X where the platform provides it (then each engine gets a vector programmed through its context, 14.4) |

Register sub-ranges inside the 4 MiB window:

| Range | Content |
|---|---|
| 0x000000 to 0x03FFFF | Primary GT core registers (GT, GAM, fuses, forcewake, GuC at 0xC000) and RCS/BCS0/CCS engine blocks |
| 0x040000 to 0x0FFFFF | Display engine |
| 0x100000 to 0x13FFFF | SoC, G-unit (0x101000), host bridge mirrors (0x108000), error status (0x100160), pcode mailbox (0x138124), MCHBAR mirror (0x140000) |
| 0x190000 to 0x1901FF | Interrupt tree |
| 0x280000 | SoC base (PMT telemetry and related) |
| 0x380000 to 0x3BFFFF | Media GT core registers (same layout as 0x000000 to 0x03FFFF) |
| 0x3C0000 to 0x3DFFFF and 0x51A000 | Media engines (0x1C0000 + 0x380000 ..., GSCCS at 0x11A000 + 0x380000) |
| 0x3E0000 to 0x3EFFFF | Extra copy engines |

Virtual functions see a reduced register set: registers the companion file marks `VF` are accessible directly, at the same offsets,
and VF-specific registers are replicated per function with a stride of 0x400 on graphics versions above 12.00.

Clocks, resets and regulators are not exposed as separate bus resources; power is managed through PCI power states, forcewake and
the pcode mailbox (section 15).

## 5. Register reference

The complete list is in [Xe2Xe3.Registers.md](Xe2Xe3.Registers.md); the registers that a batch buffer programs are in
[Xe2Xe3.Structures.md](Xe2Xe3.Structures.md). The registers a minimal driver must touch are introduced in the sections that use
them. This table is the index of those that are new in, or changed by, Xe2 and later; all are 32 bits wide and read-write unless
noted.

| Register | Offset | Type | Purpose |
|---|---|---|---|
| `GMD_ID` | 0xD8C | read-only | IP version and stepping (1.3). Writing 0 to it is used as a harmless dummy write by workaround 22019338487 |
| `STEER_SEMAPHORE` | 0xFD0 | read/write | Hardware lock for the steering register (6.3) |
| `MTL_MCR_SELECTOR` | 0xFD4 | read/write | Steering: bit 31 multicast, bits 12:8 group, bits 3:0 instance |
| `RPM_CONFIG0` | 0xD00 | read-only | Crystal frequency and timestamp shift (7.3) |
| `XE2_GAMREQSTRM_CTRL` | 0x4194 | MCR | bit 15 enable one-way coherency for compressed pages; bit 6 disable clock gating of the control bus |
| `XE2_GAMWALK_CTRL` | 0x47E4 | MCR on the primary GT, plain on the media GT | bit 14 enable one-way coherency for compressed pages in the page walker |
| `GAMSTLB_CTRL` | 0x477C | MCR | second-level TLB control (bank hash mode, workaround bits) |
| PAT entries | 0x4800 + 4n for n = 0 to 7, 0x4848 + 4(n - 8) for n = 8 to 31 | MCR on the primary GT, plain on the media GT | Page attribute table (9.5) |
| `PAT_ATS` | 0x47FC | as PAT | PAT entry used for address-translation-service requests |
| `PAT_PTA` | 0x4820 | as PAT | PAT entry used for page-table accesses |
| `PAT_TR_PTA` (Xe3P) | 0x48CC | as PAT | PAT entry for the page-table walks of the tiled-resources translation table (TR-TT; `BLT_TRTT_*` and the per-engine TR-TT registers) |
| Global MOCS | 0x4000 + 4n, n = 0 to 15 | MCR on the primary GT | Memory object control table (9.6) |
| `XE2_FLAT_CCS_BASE_RANGE_LOWER` / `_UPPER` | 0x8800 / 0x8804 | MCR, read-only | Flat CCS location; bit 0 of the lower register = flat CCS enabled |
| `MIRROR_FUSE3` | 0x9118 | read-only | bits 31:16 node enable mask; bits 7:4 L3 bank mask per node |
| `MIRROR_L3BANK_ENABLE` | 0x9130 | read-only | L3 bank enable mask (Xe3 and later) |
| `XEHP_FUSE4` | 0x9114 | read-only | bit 20 mid-thread preemption disabled; bits 19:16 compute engine enable mask |
| `XELP_EU_ENABLE` | 0x9134 | read-only | bits 7:0 EU enable mask within an Xe-core |
| `XELP_GT_GEOMETRY_DSS_ENABLE`, `XE2_GT_GEOMETRY_DSS_1`, `XE2_GT_GEOMETRY_DSS_2`, `XE3P_XPC_GT_GEOMETRY_DSS_3` | 0x913C, 0x9150, 0x9154, 0x915C | read-only | Geometry Xe-core mask, 32 bits each, low word first |
| `XEHP_GT_COMPUTE_DSS_ENABLE`, `XEHPC_GT_COMPUTE_DSS_ENABLE_EXT`, `XE2_GT_COMPUTE_DSS_2`, `XE3P_XPC_GT_COMPUTE_DSS_3` | 0x9144, 0x9148, 0x914C, 0x9160 | read-only | Compute Xe-core mask |
| `GT_VEBOX_VDBOX_DISABLE` | 0x9140 | read-only | bits 7:0 VCS present mask, bits 19:16 VECS present mask (a set bit means present, despite the name) |
| `SERVICE_COPY_ENABLE` | 0x9170 | read-only | bits 7:0 presence of bcs1 to bcs8 (used on version 35 and later only) |
| `GDRST` | 0x941C | read/write, self-clearing | bit 0 full GT reset, bit 3 GuC reset |
| `XE2_GLOBAL_INVAL` | 0xB404 | read/write | write 1 to flush the L2; bit 0 clears when done |
| `XE2_TDF_CTRL` | 0xB418 | read/write | bit 0 request a transient-display-cache flush; clears when done |
| `XEHPC_L3CLOS_MASK(i)` | 0xB194 + 8i | MCR | Cache ways available to class of service i |
| `L2COMPUTESIDECTRL` | 0xB1C0 | MCR | bits 2:1 compute-side control (workaround 14026539277) |
| `PVC_GUC_TLB_INV_DESC0` / `DESC1` | 0xCF7C / 0xCF80 | write | Direct full TLB invalidation when the GuC transport is down (9.4) |
| `RCU_MODE` | 0x14800 | masked | bit 0 enable the compute engines; bit 1 fixed slice mode |
| `CCS_MODE` | 0x14804 | read/write | 3 bits per compute slice: which compute engine owns it |
| `GU_CNTL_PROTECTED` | 0x10100C | read-only | bit 31 function-level reset through the driver is disabled |
| `GU_CNTL` | 0x101010 | read/write | bit 7 local memory initialised; bit 31 trigger driver FLR |
| `GU_DEBUG` | 0x101018 | write 1 to clear | bit 31 driver FLR done |
| `SG_TILE_ADDR_RANGE(t)` | 0x1083A0 + 4t | read-only | bits 17:8 tile memory size in GiB, bits 7:1 tile memory offset in GiB |
| `GSMBASE` | 0x108100 | read-only, 64-bit | Start of the GTT stolen memory; the end of usable local memory when there is no flat CCS |
| `DSMBASE` | 0x1080C0 | read-only, 64-bit | bits 63:20 base of data stolen memory |
| `GGC` | 0x108040 | read-only | bits 15:8 stolen-memory size code, bits 7:6 GTT size code |
| `STOLEN_RESERVED` | 0x1082C0 | read-only | bits 9:7 size code of the WOPCM at the top (end) of stolen memory |
| `PCODE_MAILBOX`, `PCODE_DATA0`, `PCODE_DATA1` | 0x138124, 0x138128, 0x13812C | read/write | Power-controller mailbox (6.5) |
| `VF_CAP_REG` | 0x1901F8 | read/write | Dummy register: a read or a write of 0 serialises earlier writes through the bridge |
| Interrupt tree | 0x190008 to 0x190110 | | Section 14 |

Per-engine registers are at the engine base plus: `RING_TAIL` 0x30, `RING_HEAD` 0x34, `RING_START` 0x38, `RING_CTL` 0x3C,
`RING_START_UDW` 0x48, `RING_PWRCTX_MAXCNT` 0x54, `RING_ACTHD` 0x74, `RING_HWS_PGA` 0x80, `RING_NOPID` 0x94, `RING_HWSTAM` 0x98,
`RING_MI_MODE` 0x9C, `RING_IMR` 0xA8, `RING_EIR` 0xB0, `RING_EMR` 0xB4, `RING_ESR` 0xB8, `RING_CMD_CCTL` 0xC4 (masked),
`CS_MMIO_GROUP_INSTANCE_SELECT` 0xCC, `CSFE_CHICKEN1` 0xD4 (masked), `INDIRECT_RING_STATE` 0x108, `BB_STATE` 0x110, `BB_ADDR` 0x140,
`BB_ADDR_UDW` 0x168, `CCID` 0x180, `BB_PER_CTX_PTR` 0x1C0, `INDIRECT_CTX` 0x1C4, `INDIRECT_CTX_OFFSET` 0x1C8,
`EXECLIST_STATUS` 0x234 (low) and 0x238 (high), `RING_IDLEDLY` 0x23C, `RING_CONTEXT_CONTROL` 0x244 (masked), page-directory
pointers `PTBP_LDW` 0x270 and `PTBP_UDW` 0x274, `CS_CTX_ASID` 0x278, `CS_CTX_SYS_PASID` 0x27C, `CS_ACC_CTR_THOLD` 0x280,
`GFX_MODE` 0x29C (masked), `SEMAPHORE_TOKEN` 0x2B4, `RING_TIMESTAMP` 0x358, `RING_CTX_TIMESTAMP` 0x3A8 and its upper half 0x3AC,
`RING_FORCE_TO_NONPRIV(i)` 0x4D0 + 4i. The companion file has their fields.

## 6. Access patterns

### 6.1 Plain access

Registers are little-endian 32-bit words in BAR 0. A register of the media GT whose documented offset is below 0x40000 is accessed
at offset + 0x380000; everything else (engine blocks, SoC registers, the interrupt tree) is accessed at its documented offset from
either GT.

A 64-bit register is read as two halves: read the upper half, then the lower half and the upper half again, and repeat (at most 5
times) until the two readings of the upper half agree; Linux only warns if they never do and uses the last pair.

A poll ("wait until `(reg & mask) == value`") is done with a back-off: wait 10 microseconds, re-read, double the wait (capped at
100 ms per step and at the remaining time), with the total bounded by the timeout stated for each use; an atomic variant
busy-waits instead of sleeping. After the timeout the register is read one last time before the wait is declared failed.

**Workaround 15015404425** (Lunar Lake, and Panther Lake while the media stepping is below B0): before *every* register read, write
0 four times to the dummy register at 0x130030.

### 6.2 Forcewake

A power well must be held awake while its registers are accessed, otherwise reads return garbage and writes are lost. Each domain
has a request register (masked: upper 16 bits enable writing the lower 16) and an acknowledge register.

| Domain | Request register | Acknowledge register | Covers |
|---|---|---|---|
| GT | 0xA188 | 0xDFC | GT core registers, GAM, GuC, copy engines |
| Render | 0xA278 | 0xD84 | RCS and CCS engine blocks, 3D/compute chicken registers |
| Media VDBOX n (n = 0 to 7) | 0xA540 + 4n | 0xD50 + 4n | vcs n |
| Media VEBOX n (n = 0 to 3) | 0xA560 + 4n | 0xD70 + 4n | vecs n |
| GSC | 0xA618 | 0xDF8 | gsccs0 |

The media GT's domains use the same offsets plus 0x380000 (its "GT" domain, VDBOX, VEBOX and GSC wells); the primary GT has the GT
and render domains. The driver uses bit 0 of each register as its own request bit.

To wake a domain: write `0x00010001` (enable bit 0, set bit 0) to the request register, then poll the acknowledge register until bit
0 is 1, for at most 50 ms. To release: write `0x00010000`, then poll until bit 0 is 0, same timeout. An acknowledge register that
reads `0xFFFFFFFF` means the device has dropped off the bus. Requests are reference counted per domain.

Forcewake is not needed for `GMD_ID`, the fuse mirrors read during early probe are read under the GT domain, and the interrupt
tree, pcode mailbox and G-unit registers need none.

### 6.3 Multicast and replicated registers (MCR steering)

Some registers exist once per hardware unit (per Xe-core, per L3 bank, per node, ...). A write normally reaches every instance
(multicast). A read returns one instance, selected by the steering register `MTL_MCR_SELECTOR` (0xFD4; the media GT's is at
0x380FD4): bit 31 = multicast, bits 12:8 = group, bits 3:0 = instance. If the steered instance is powered down or fused off the
read returns 0, so reads must be steered to an instance known to exist.

Protocol (per GT, under a driver lock, with the GT forcewake domain held):

1. Take the hardware semaphore: poll `STEER_SEMAPHORE` (0xFD0) until bit 0 reads 1, for at most 10 microseconds. Reading it as 1
   takes it. Proceed even if this times out (the firmware is then assumed dead).
2. **Steered read**: write the steering register with the group and instance for the register's range and bit 31 **set** (reads
   ignore multicast), then read the register.
3. **Multicast write**: write the register (the steering register is left at its default, multicast set).
4. **Write to one instance**: write the steering register with group, instance and bit 31 **clear**; write the register; then
   write the steering register with only bit 31 set, restoring multicast.
5. Release the semaphore by writing 1 to `STEER_SEMAPHORE`.

At initialisation, set bit 31 of the steering register once (multicast is the resting state).

Which offsets are replicated, and by what unit (ranges are inclusive, primary-GT offsets):

| Graphics version | Unit | Register ranges |
|---|---|---|
| 20.xx, 30.xx | Xe-core (DSS) | 0x5200 to 0x52FF, 0x5500 to 0x7FFF, 0x8140 to 0x815F, 0x94D0 to 0x955F, 0x9680 to 0x96FF, 0xD800 to 0xD87F, 0xDC00 to 0xDCFF, 0xDE00 to 0xE8FF, 0xE980 to 0xE9FF, 0x13000 to 0x133FF |
| 20.xx, 30.xx | SQIDI/PSMI | 0x0B00 to 0x0BFF, 0x1000 to 0x1FFF |
| 20.xx, 30.xx | instance 0 only | 0x4000 to 0x4AFF, 0x8700 to 0x887F, 0xC800 to 0xCFFF, 0xDD00 to 0xDDFF, 0xE900 to 0xE97F, 0xF000 to 0xFFFF, 0x13400 to 0x135FF |
| 20.xx, 30.xx, 35.11 | L3 bank | 0xB100 to 0xB3FF |
| 20.xx, 30.xx, 35.11 | node | 0xB000 to 0xB0FF, 0xD880 to 0xD8FF |
| 35.10 | Xe-core (DSS) | same ranges as 20.xx |
| 35.10 | instance 0 only | 0x4000 to 0x4AFF, 0x8700 to 0x887F, 0xB000 to 0xB3FF, 0xB500 to 0xB6FF, 0xC800 to 0xCFFF, 0xD880 to 0xD8FF, 0xDD00 to 0xDD7F, 0xF000 to 0xFFFF, 0x13400 to 0x135FF |
| 35.11 | Xe-core | 0x8140 to 0x817F, 0x9480 to 0x955F, 0xD800 to 0xD87F, 0xDC00 to 0xE9FF, 0x13000 to 0x135FF |
| 35.11 | GAM1 (group 1, instance 0) | 0x4000 to 0x4AFF, 0xF100 to 0xFFFF |
| 35.11 | instance 0 only | 0xB500 to 0xB6FF, 0xC800 to 0xCFFF, 0xF000 to 0xF0FF |

Media GT (offsets include the 0x380000 displacement):

| Media version | Unit | Register ranges |
|---|---|---|
| 13.01 and later | GPMXMT | 0x388160 to 0x38817F, 0x389480 to 0x3894CF |
| 13.01, 20.00 | instance 0 only | 0x384000 to 0x3847DF, 0x384900 to 0x384AFF, 0x389560 to 0x3895FF, 0x38B600 to 0x38B8FF, 0x38C800 to 0x38D07F, 0x38F000 to 0x38F0FF, 0x393C00 to 0x393C7F |
| 30.00 and later | instance 0 only | 0x384000 to 0x3841FF, 0x384400 to 0x3847DF, 0x384900 to 0x384AFF, 0x389560 to 0x3895FF, 0x38B600 to 0x38B8FF, 0x38C800 to 0x38D07F, 0x38D0D0 to 0x38F0FF, 0x393C00 to 0x393C7F |

A replicated register outside every listed range is steered to group 0, instance 0.

How to pick the group and instance for reads (computed once after the fuses are read):

| Unit | Group | Instance |
|---|---|---|
| Xe-core (DSS) | d / n | d mod n, where d is the lowest-numbered Xe-core present in either the geometry or the compute mask and n is the number of Xe-cores per steering group |
| L3 bank | b / 4 | b mod 4, where b is the lowest enabled L3 bank |
| node | k >> 1 | k & 1, where k = b / 4 |
| SQIDI/PSMI | s >> 1 | s & 1, where s is the lowest set bit of the node enable mask (`MIRROR_FUSE3` bits 31:16) |
| GPMXMT (media) | 0 if vcs0 or vecs0 exists (from media 35.00: or vcs1, vecs1), otherwise 1 | 0 |
| instance 0 only | 0 | 0 |
| GAM1 | 1 | 0 |

The number of Xe-cores per steering group, n, is ceil(maximum subslices / maximum slices). Both come from the GuC hardware
configuration table (attribute 70 is the maximum subslice count, attribute 1 the maximum slice count); if either is missing, n = 4.

A command streamer can also read one instance: `CS_MMIO_GROUP_INSTANCE_SELECT` (engine base + 0xCC) with bit 30 set, group in bits
29:23 and instance in bits 22:16 steers the register reads of `MI_LOAD_REGISTER_REG` and `MI_STORE_REGISTER_MEM` executed by that
engine; write 0 to it afterwards.

### 6.4 Saved register lists

Workarounds and tunings are collected at start-up into three lists per GT, engine and engine class, each entry being (register,
bits to clear, bits to set, optional read-back mask): a GT list and an engine list applied by MMIO, and a context list that is
baked into the default context image (10.4). The MMIO lists must be re-applied after every GT reset and resume from a power state
that loses register contents. For a masked register an entry is applied as a single write of `(mask << 16) | value`; for a normal
register as read-modify-write (through the steering protocol if it is replicated). Per-engine whitelist entries are written to
that engine's `RING_FORCE_TO_NONPRIV(i)` slots: the value is the register offset with the access mode in bits 29:28 (0 read-write,
1 read-only) and optional range bits; unused slots are filled with the offset of `RING_NOPID`.

### 6.5 The pcode mailbox

The power controller is reached through three registers: `PCODE_MAILBOX` 0x138124, `PCODE_DATA0` 0x138128, `PCODE_DATA1` 0x13812C.

| `PCODE_MAILBOX` bits | Meaning |
|---|---|
| 31 | busy / run. Set by the driver to start a command, cleared by pcode when done |
| 23:16 | parameter 2 |
| 15:8 | parameter 1 (sub-command) |
| 7:0 | command on write; error code on completion |

Sequence (serialised by a lock):

1. Read `PCODE_MAILBOX`; if bit 31 is set the mailbox is busy: fail.
2. Write `PCODE_DATA0` with the first data word and `PCODE_DATA1` with the second (0 if unused).
3. Write `PCODE_MAILBOX` with bit 31 set and the command, parameter 1 and parameter 2.
4. Poll `PCODE_MAILBOX` until bit 31 is 0. The default timeout is 10 ms; a caller may pass a longer one. A "request and wait
   for a reply value" loop instead repeats the whole command (each with a 1 ms timeout), sleeping 10 microseconds after the
   first try and doubling the pause each time, until no error is reported and `PCODE_DATA0 & mask` equals the expected reply,
   for a base time of at most 3 ms. If that runs out, Linux repeats the loop once more busy-waiting with preemption disabled for
   up to 50 ms, because pcode may answer only after a queued request.
5. For a read command, read `PCODE_DATA0` (and `PCODE_DATA1`).
6. Read the error code from bits 7:0 of `PCODE_MAILBOX`: 0 success, 1 illegal command, 2 timed out, 3 illegal data, 4 illegal
   sub-command, 6 locked, 0x10 GT frequency ratio out of range, 0x11 rejected.

Commands used:

| Command | Parameters | Purpose |
|---|---|---|
| 0x7E "discrete status" | request word 0 | On discrete parts, the first thing done after mapping BAR 0: repeat the command until `PCODE_DATA0` bit 0 reads 1 ("initialisation complete"), for up to 180 seconds. Failure puts the driver in survivability mode (15.6) |
| 0x08 write / 0x09 read "min frequency table" | data = table entry | Fills the ring-frequency table for each GT frequency step between the minimum and maximum |
| 0x7C "power setup" | sub-commands for power limits (Battlemage, Crescent Island) | Read and write the package power limits used by the hardware monitor |
| 0x25 "thermal info" | sub-commands | Read thermal limits and sensor values (Battlemage, Crescent Island) |
| 0x7D "fan speed" | sub-command per fan | Read fan tachometers (Battlemage) |
| 0x5C "late binding" | sub-commands | Query the version and state of the late-bound firmware (Battlemage) |
| 0x6E "frequency configuration" | sub-commands | Query frequency-related capabilities |

The sub-command numbers and data layouts of these are in the `xe_pcode_api.h` section of
[Xe2Xe3.Registers.md](Xe2Xe3.Registers.md). Related registers: `PCODE_SCRATCH(n)` at 0x138320 + 4n (status words pcode publishes,
used by survivability mode), and on Battlemage `BMG_PCIE_CAP` 0x138340, bits 1:0 = PCIe link downgrade capability (2 = capable).

## 7. Initialization

Each numbered step must succeed before the next unless it says otherwise. "GT" steps are done for the primary GT and then the
media GT.

### 7.1 Device bring-up order

1. Enable the PCI device and bus mastering. Match the device ID (1.2) to get the platform properties (1.5).
2. Record the device-level workarounds that apply (16.1).
3. Map the first 16 MiB of BAR 0.
4. If SR-IOV is supported, decide whether this is a physical or virtual function. (The rest of this list is for a physical function.)
5. Discrete parts: wait for the power controller (6.5, command 0x7E, up to 180 s). If that fails, or the pcode scratch registers
   report a boot failure, enter survivability mode (15.6) and stop.
6. Discrete parts: check that `GU_CNTL` (0x101010) bit 7, "local memory initialised", is set; if not the firmware has not trained
   memory and the device is unusable.
7. Read `GMD_ID` of the primary GT and of the media GT and look up the IP versions (1.3). Derive the feature set (1.4).
8. Probe the display IP (its own `GMD_ID`), then set up runtime power management.
9. Select the PAT table for the graphics version (9.5).
10. Set the DMA mask to the platform's width (46 or 52 bits).
11. For each GT, early initialisation:
    1. Collect the GT workaround and tuning lists (16).
    2. Initialise the forcewake domains; take the GT domain.
    3. Initialise TLB invalidation sequence tracking, the MOCS table selection (9.6), and the GuC/HuC/GSC firmware selection (8).
    4. Initialise steering: write the multicast bit to the steering register (6.3).
    5. Program the PAT (9.5).
    6. Release forcewake.
12. If workaround 16029380221 applies (media 35.00), do not use the cached page-table memory type even where the platform has it.
13. Initialise the GGTT (9.2): compute its size, point every entry at the scratch page.
14. Register the function-level reset to run at driver removal (15.5).
15. Probe flat CCS: on Xe2 and later it is enabled when `XE2_FLAT_CCS_BASE_RANGE_LOWER` (0x8800, steered read) has bit 0 set. If
    the platform claims flat CCS but the bit is clear, treat the device as having none (the firmware disabled it).
16. Probe local memory (9.1) and stolen memory (9.1), create the memory managers.
17. Initialise the SoC remapper, system controller and error reporting where the platform has them.
18. Display early initialisation (no interrupts yet).
19. Reset and install interrupts (14.2).
20. For each GT, full initialisation (7.2).
21. Optional memory test, page-fault handling, core dump support, NVM, the GSC HECI interfaces, late-binding firmware, performance
    counters, display, PXP, hardware monitor, I2C.
22. Detect pre-production hardware where the platform asks for it: `FUSE2` (0x9120) bit 2 is set on production hardware. A clear
    bit is only reported (workarounds for pre-production steppings are not kept); the device still runs.

### 7.2 GT initialisation

With the GT forcewake domain held:

1. Initialise the GuC, HuC and GSC objects enough to know their firmware sizes and the WOPCM layout ([GuCHuC.md](GuCHuC.md)).
2. Read the topology fuses (7.4).
3. Compute the steering targets (6.3).
4. Workaround 16023588340 (graphics 20.01, not for a virtual function): on the primary GT set bit 6 (`CG_DIS_CNTLBUS`) in
   `XE2_GAMREQSTRM_CTRL` (0x4194, replicated; read any instance, write multicast); then, on every GT where the workaround
   matches, write 0xF (multicast) to `XEHPC_L3CLOS_MASK(3)` (0xB194 + 24 = 0xB1AC). This reserves L2 ways for the host and is what
   makes the L2 flush of 9.7 available. At unload, system suspend and runtime suspend the driver clears `CG_DIS_CNTLBUS` again on
   the primary GT (the class-of-service mask is left alone).
5. Graphics version 30 and later with flat CCS (not on a VF): enable one-way coherency for compressed pages. On each GT, read
   `XE2_GAMREQSTRM_CTRL` (0x4194, replicated) from any instance, set bit 15 and write it multicast. Then on the primary GT do the
   same with bit 14 of `XE2_GAMWALK_CTRL` (0x47E4, replicated); on the media GT set bit 14 of its `XE2_GAMWALK_CTRL` at 0x3847E4
   with a plain read-modify-write.
6. Primary GT: finish GGTT initialisation (allocate the address-space manager; 9.2).
7. Enable the engine interrupts (14.3).
8. Create the engines that the fuses allow (7.4), including their forcewake domain assignment (3.1).
9. Primary GT, version 20 and later: read `XEHP_FUSE4` (0x9114); bit 20 set means mid-thread preemption is fused off, in which case
   the default context of render and compute engines selects thread-group preemption (10.4).
10. Workaround 14026539277 (Nova Lake P steppings A0 up to, not including, B0), primary GT: write field bits 2:1 of
    `L2COMPUTESIDECTRL` (0xB1C0, replicated) to 0.

Then, holding **all** forcewake domains of the GT:

11. Apply the GT workaround and tuning list (16) by MMIO.
12. Read the clock configuration (7.3).
13. Program the MOCS table (9.6).
14. For every engine: apply its engine workaround list; allocate a 4 KiB hardware status page in the GGTT and write its GGTT
    address to `RING_HWS_PGA` (base + 0x80); program the engine defaults (7.5).
15. Load and start the firmware: WOPCM registers, GuC upload, GuC parameters and data structures, HuC, communication channel, power
    control ([GuCHuC.md](GuCHuC.md)). The GuC must not be started before the MOCS and PAT are programmed.
16. If page faults are used: create a pool for the driver's own batch buffers (1 MiB on discrete, 512 KiB on integrated).
17. Create the migration context (9.8).
18. Program the compute-engine slice assignment (7.6).
19. Record the default context image of each engine class (10.4).
20. Enable power gating (15.2) and GuC power control (15.1).

After a GT reset or a resume that lost state, the order is: PAT, step 4, step 5, the GT register list, WOPCM, the status page
address of every engine, firmware upload, MOCS, the engine register lists and defaults, the compute slice assignment, then start
the firmware.

### 7.3 Clocks

Read `RPM_CONFIG0` (0xD00) on each GT:

| Bits 5:3 | Crystal frequency | Bits 2:1 | Meaning |
|---|---|---|---|
| 0 | 24 MHz | shift s | The command-streamer timestamp counter runs at `frequency >> (3 - s)` |
| 1 | 19.2 MHz | | |
| 2 | 38.4 MHz | | |
| 3 | 25 MHz | | |

The resulting value is the GT's reference clock in Hz: it converts context timestamps (`RING_CTX_TIMESTAMP`, 10.3) and engine idle
delays to time, and is reported to user space. A second per-crystal constant, the "timestamp base", is 83.333 ns for 24 MHz,
52.083 ns for 19.2 and 38.4 MHz and 80 ns for 25 MHz; Linux uses it only to convert `RING_IDLEDLY` (7.5), whose unit is 8 timestamp
bases. Any other crystal code is invalid: the driver then has no reference clock and skips the idle-delay adjustment.

### 7.4 Topology and engine fuses

All of these are read with the GT forcewake domain held.

**Xe-core masks.** Concatenate, low word first:

| Version | Geometry mask registers | Compute mask registers |
|---|---|---|
| 20.xx, 30.xx, 35.10 | 0x913C, 0x9150, 0x9154 | 0x9144, 0x9148, 0x914C |
| 35.11 | 0x913C, 0x9150, 0x9154, 0x915C | 0x9144, 0x9148, 0x914C, 0x9160 |

The media GT has no Xe-cores. A set bit n means Xe-core n exists.

**EU mask.** `XELP_EU_ENABLE` (0x9134) bits 7:0. From version 20 on, each bit is one (SIMD16) EU and the mask applies to every
Xe-core; earlier generations counted a pair of EUs per bit.

**L3 banks.**

| Version | How to build the bank mask |
|---|---|
| 20.xx | For each set bit k of the node enable mask (`MIRROR_FUSE3` 0x9118 bits 31:16), place the 4-bit mask `MIRROR_FUSE3` bits 7:4 at bank positions 4k to 4k + 3 |
| 30.xx | For each set bit k of the node enable mask, place the full 32-bit value of `MIRROR_L3BANK_ENABLE` (0x9130) at bank positions 32k to 32k + 31 |
| 35.xx | The mask is `MIRROR_L3BANK_ENABLE` (0x9130) as read |

The media GT of version 30 and later reports no L3 banks.

**Engines.**

| Engines | Rule |
|---|---|
| vcs0 to vcs7 | present when bit n of `GT_VEBOX_VDBOX_DISABLE` (0x389140 on the media GT) bits 7:0 is set |
| vecs0 to vecs3 | present when bit n of bits 19:16 of the same register is set |
| ccs0 to ccs3 | present when bit n of `XEHP_FUSE4` (0x9114) bits 19:16 is set |
| bcs1 to bcs8 | version 35 and later only: present when bit n - 1 of `SERVICE_COPY_ENABLE` (0x9170) bits 7:0 is set. On 20.xx and 30.xx the copy engines in the version's engine list (bcs0, bcs8) are assumed present |
| rcs0 | present whenever the version's engine list has it (not 35.11) |
| gsccs0 | removed when no GSC firmware is available; then also write 0 to `GUNIT_GSC_INTR_ENABLE` (0x190044) and `0xFFFFFFFF` to `GUNIT_GSC_INTR_MASK` (0x1900F4) |

The Xe2 copy commands of 10.7 (`MEM_COPY`, `MEM_SET`) are usable whenever the graphics version is 20 or later. Linux uses
`MEM_COPY` for every kernel copy on version 20 and later; it uses `MEM_SET` for clears when the IP's engine list (not the fuses)
names any of bcs1 to bcs8, which is true for every graphics IP of this document because the Xe2 engine list includes bcs8. A fused-off
bcs8 does not matter: its presence in the IP descriptor is what signals the capability.

### 7.5 Engine defaults

Programmed by MMIO for each engine after reset (offsets from the engine base):

| Register | Value |
|---|---|
| `RING_CMD_CCTL` 0xC4 (masked) | write-override MOCS index (bits 13:8) = the "uncached" MOCS index; read-override MOCS index (bits 6:1) = the uncached index, except compute engines on discrete parts of version 20 and later, which use the "write-back" index (9.6) |
| `RING_HWSTAM` 0x98 | `0xFFFFFFFF` (no interrupt writes the status page) |
| `GFX_MODE` 0x29C (masked) | set bit 3 (disable legacy ring mode: execlist/GuC submission); also set bit 13 when MSI-X is in use |
| `CSFE_CHICKEN1` 0xD4 (masked) | version 20.01 and later: set bit 7 (command streamer gives priority to memory reads) |
| `RCU_MODE` 0x14800 (masked, global) | once, through the first render or compute engine: set bit 0 (enable compute engines) |

Engine timing defaults: job time-out 5 s; timeslice 1 ms; preemption time-out 640 ms (the GSC engine is given at least 600 ms).

**Idle delay adjustment** (workarounds 16023105232 and 14025941587, per engine, after the GuC has reported its own values): the
engine's `RING_PWRCTX_MAXCNT` (base + 0x54, bits 19:0, units of 640 ns) is the time before the power context is saved, and
`RING_IDLEDLY` (base + 0x23C, bits 20:0, units of 8 timestamp bases, 7.3; bit 31 inhibits a context switch until preempted)
is the idle delay. For 14025941587 the idle delay is raised to at least 5000 ns. For 16023105232, bit 31 is cleared and the idle
delay is reduced so that it is strictly below the max-count time, when it is not already.

### 7.6 Compute engine slice assignment

The compute slices (four, "cslices") are distributed over the enabled compute engines through `CCS_MODE` (0x14804): three bits per
cslice (cslice n at bits 3n + 2:3n) name the compute engine instance that owns it; a value of 7 leaves it unassigned. Start from
0xFFF, then walk the cslices that exist (one per fused compute engine) and assign them to the first k compute engines in turn
(engine 0, 1, ..., k - 1, engine 0, ...), where k must divide the cslice count. The default is k = 1: every cslice belongs to the
lowest-numbered compute engine and only that engine is exposed to users. Before version 35, also set bit 1 (fixed slice
mode) of `RCU_MODE` (masked) whenever this assignment is used. The register must be rewritten after every GT reset.

## 8. Firmware

The firmware architecture, container formats, upload protocol, the GuC command transport and the GuC interfaces for scheduling and
power are described in [GuCHuC.md](GuCHuC.md). This section lists what is specific to these platforms.

### 8.1 Files

| Platform | GuC | Minimum GuC version | HuC | GSC | GSC minimum |
|---|---|---|---|---|---|
| Lunar Lake | `xe/lnl_guc_70.bin` | 70.53.0 | `xe/lnl_huc.bin` | `xe/lnl_gsc_1.bin` | 104.1.0 |
| Battlemage | `xe/bmg_guc_70.bin` | 70.54.0 | `xe/bmg_huc.bin` | none (the on-card CSC firmware is not loaded by the driver) | |
| Panther Lake, Wildcat Lake | `xe/ptl_guc_70.bin` | 70.54.0 | `xe/ptl_huc.bin` | `xe/ptl_gsc_1.bin` | 105.1.0 |
| Nova Lake S | `xe/nvl_guc_70.bin` | 70.71.0 | none listed | `xe/nvl_gsc_1.bin` | 108.1.0 |
| Nova Lake P, Crescent Island | none listed in this kernel version | | | | |

The same GuC image is loaded into the primary and the media GuC. HuC and GSC firmware belong to the media GT. HuC images on these
platforms use the GSC-style container and are authenticated through the GSC.

### 8.2 Workaround flags passed to the GuC

The GuC implements several hardware workarounds itself and must be told which apply, as key-length-value entries in its
initialisation data (the "ADS"; format in [GuCHuC.md](GuCHuC.md)). Each entry is the key, a length in dwords, then that many data
dwords.

| Key | Enable when | Data |
|---|---|---|
| 0x9004 mask PSMI interrupts across C6 | workaround 14020001231 (graphics 20.01 to 20.04 or media 20.00 to 30.02, and only when PSMI capture is enabled) | none |
| 0x9005 poll the page-fault queue shadow tail | 18024947630 (graphics 20.01, 20.04; media 20.00) | none |
| 0x9007 disable mid-thread preemption during asynchronous compute | 16022287689 (graphics 20.01, 20.04) | none |
| 0x9008 write-to-clear a register at late power-context restore | 13011645652 (graphics 20.04 to 30.05) | one dword: 0xC40 |
| 0x9009 back-to-back render engine reset | 14022293748 or 22019794406 (graphics 20.01 to 30.05) | none |
| 0x900A wake power domains for outbound MMIO | 14022866841 (graphics 30.00 or media 30.00, steppings A0 up to B0) | none |
| 0x900B reset the batch-buffer stack pointer on a VF switch | 16026508708 (graphics 12.00 to 30.05 or media 13.00 to 30.02), GuC 70.44 or later | none |
| 0x900C restore an unsaved media control register | 16026007364 (media 30.00), GuC 70.47 or later | two dwords: 0x0, 0xF |
| 0x900E clear the indirect ring state of an idle engine at context registration | 14025515070 (16.2), GuC 70.53 or later | none |
| 0x900F remap ranged TLB invalidation | 22022079272 (media 35.03, graphics 35.10, 35.11), GuC 70.62 or later | none |
| 0x9010 ignore the 64-bit semaphore token on MMIO read | 16029897822 (media 35.00, graphics 35.10) except on Nova Lake S, GuC 70.69 or later | none |
| 0x9011 ignore a multi-queue context-complete that arrives with a preemption | 16030224309 (graphics 35.10), GuC 70.73 or later | none |

The same buffer also carries one feature key (not a workaround): 0x5001 "disable multi-queue", data one dword = 1, sent only for
the primary GT, only with GuC 70.66 or later, and only when the administrator has turned multi-queue off (Linux enables it by
default). With older GuC versions the same request is bit 24 of the `GUC_CTL_FEATURE` boot parameter (parameter index 2).

Also: workaround 16023683509 (media 20.00, or media 30.00 steppings A0 up to B0, with PSMI capture enabled) sets the GuC
workaround-control flag "save and restore the MCFG register at MC6" in the GuC boot parameters.

### 8.3 GuC reset on these platforms

Before resetting a running GuC with workaround 14025883347 (media 13.01 to 35.00, graphics 20.04 to 30.05):

1. Read `GUC_STATUS`; if the GuC is already held in reset, skip the rest.
2. Read the boot hash check register; if the firmware image was never validated ("ukernel valid" clear), skip the rest.
3. Set the "idle flow disable" bit in `GUC_MAX_IDLE_COUNT`.
4. Poll `GUC_STATUS` until the firmware state field reads "ready", up to 100 ms.
5. Poll `GUC_SRAM_STATUS` until its "handling" field is 0, up to 5 ms. A time-out in step 4 or 5 is only logged.

Then write bit 3 (`GRDOM_GUC`) to `GDRST` (0x941C) and poll for it to clear, up to 5 ms. Register offsets and fields are in the
`xe_guc_regs.h` section of [Xe2Xe3.Registers.md](Xe2Xe3.Registers.md).

### 8.4 GSC firmware load

Workaround 14018094691 (graphics 20.01, 20.02, 20.04): hold **all** forcewake domains of the primary GT, not only the GSC domain,
while the GSC firmware is uploaded and started.

### 8.5 Late-bound firmware (Battlemage)

Battlemage cards carry a fan controller whose configuration table is delivered after boot ("late binding") through the CSC over
the MEI interface, not through MMIO. This kernel version loads one blob type, the fan-control table (MEI payload type 1; type 3,
"Ocode", is defined by the interface but not loaded). The pcode capability word (command 0x5C, sub-command 0) also reports
voltage-regulator parameters (bit 3 supported, bit 19 provisioned; fan table: bit 0 supported, bit 16 provisioned), which the driver
only reads.

1. Ask pcode for the number of fans (command 0x7D, sub-command 4). If the command fails or the count is 0, skip late binding.
2. Request the file `xe/fan_control_8086_<device>_<subvendor>_<subdevice>.bin`, the three IDs being the PCI device ID, subsystem
   vendor ID and subsystem device ID as four lower-case hexadecimal digits each. A missing file is not an error.
3. Reject a file larger than 4 KiB. Parse it only to obtain the version: it is a CSC flash partition table (header marker
   0x54504624, "$FPT") whose entry named `LTES` gives the offset of a code partition directory (the GSC "$CPD" container of
   [GuCHuC.md](GuCHuC.md)); the directory entry named `LTES.man` is a GSC manifest header whose firmware-version field is the
   blob's version. Every offset and count is checked against the file size.
4. When the MEI late-binding component is bound (waited for up to 20 s at load), push the whole file as the payload with its type
   and flags (bit 0 = persistent; the driver clears it). The reply status is 0 for success; other codes: identity (4ID) mismatch,
   arbitration failure, general error, invalid parameters, invalid signature, invalid payload, time-out, buffer too small. If the
   MEI client is busy, retry up to 30 times at 200 ms intervals.
5. Wait for an outstanding push before suspending, and push again after a resume from D3cold.

#### 8.5.1 MEI message framing

The push goes to one of two MEI (HECI) clients of the CSC, chosen by the client's UUID (`drivers/misc/mei/mei_lb.c`,
`drivers/misc/mei/mkhi.h`). All fields are little-endian; the payload follows the header without padding. Send and receive each time
out after 3 s. Every send is followed by exactly one reply before the next send.

**Version 1**, client UUID `e2c2afa2-3817-4d19-9d95-06b16b588a5d` (the MKHI client, protocol version 1). One message carries the
whole payload; a request larger than the client's maximum message size (MTU) is refused by the host side.

| Request offset | Size | Field |
|---|---|---|
| 0 | 1 | MKHI group: 0x30 (graphics) |
| 1 | 1 | MKHI command: 0x12 |
| 2 | 1 | reserved, 0 |
| 3 | 1 | MKHI result, 0 in a request |
| 4 | 4 | payload type (1 fan control, 3 Ocode) |
| 8 | 4 | flags (bit 0 persistent) |
| 12 | 8 | reserved, 0 |
| 20 | 4 | payload size in bytes |
| 24 | n | payload |

The 20-byte reply has the same 4-byte MKHI header with command 0x92 (request command with bit 7 set), then type (4 bytes, offset
4), 8 reserved bytes (offset 8) and a 4-byte status (offset 16; the codes of step 4). Check in this order: at least 4 bytes
received, group 0x30, command 0x92, MKHI result 0 (a non-zero result may come with only the header), then the full 20 bytes; the
status is the answer.

**Version 2**, client UUID `4ed87243-3980-4d8e-b1f9-6fb7c0148c4d` (any protocol version). The payload is split into chunks that fit
the MTU together with the 28-byte header:

| Request offset | Size | Field |
|---|---|---|
| 0 | 4 | command: 1 |
| 4 | 1 | transport flags: 0 in a request (bit 0 marks a reply) |
| 5 | 3 | reserved, 0 |
| 8 | 4 | payload type |
| 12 | 4 | flags: bit 0 persistent, bit 1 first chunk, bit 2 last chunk (a payload that fits in one chunk has both) |
| 16 | 4 | reserved, 0 |
| 20 | 4 | total payload size |
| 24 | 4 | this chunk's size |
| 28 | n | chunk data |

The 24-byte reply: command (4 bytes, must be 1), transport flags (bit 0 must be set), 3 reserved bytes, status (4 bytes; non-zero
ends the transfer, and may come with only these first 12 bytes), type (4 bytes), 8 reserved bytes. After a successful reply, send
the next chunk; the transfer is done after the reply to the chunk marked last. Status values are those of step 4, extended in this
version with: 10 invalid flash partition table, 11 signed-payload verification error, 12 invalid code partition directory, 13
firmware version mismatch, 14 invalid manifest, 15 invalid hash, 16 binding-type mismatch, 17 security-version check failed, 18
destination mailbox failure, 19 missing loading patch, 20 invalid command, 21 invalid transport header; values with bit 31 set are
internal errors (`include/drm/intel/intel_lb_mei_interface.h`). An MTU of 0 means a link reset disconnected the client.

Before each push the host enables the MEI client and disables it afterwards.

## 9. Memory management

The page-table walk, the GGTT and PPGTT concepts and the general buffer placement rules are in
[MemoryAndSubmission.md](MemoryAndSubmission.md). What follows is the complete Xe2/Xe3 encoding, since it differs in several bits.

### 9.1 Memory regions

**Local memory (discrete).** For tile t read `SG_TILE_ADDR_RANGE(t)` (0x1083A0 + 4t): the tile's memory starts at `bits 7:1` GiB
and is `bits 17:8` GiB long. The part usable by the driver ends where the flat CCS begins:

- With flat CCS (Battlemage): read `XE2_FLAT_CCS_BASE_RANGE_LOWER` and `_UPPER` (0x8800, 0x8804; steered). The CCS base address is
  `((upper & 0xFF) << 32 | (lower & 0xFFFFFFC0)) * popcount(node enable mask)`, rounded down to 4 KiB (the node enable mask is
  `MIRROR_FUSE3` bits 31:16). Usable size = CCS base - tile offset.
  The CCS area must lie below the GTT stolen base: CCS base + tile size / 512 must not exceed `GSMBASE` (0x108100, 64-bit). The
  Linux driver only asserts this (debug builds); a new driver should treat a violation as a firmware error.
- Without flat CCS (Crescent Island): usable size = `GSMBASE` (0x108100, 64-bit) - tile offset.

The CPU reaches local memory through BAR 2, which may be smaller than the memory ("small BAR"); only the part under the BAR is CPU
visible, and buffers that must be mapped by the CPU have to be placed there.

**Flat CCS.** One byte of compression control state covers 512 bytes of main memory, so the CCS of a buffer is size/512 bytes,
held by the hardware in a reserved area (at the top of local memory on discrete, in memory reserved by the firmware on integrated).
The driver cannot address it directly; it is read and written with `XY_CTRL_SURF_COPY_BLT` (10.7) for save, restore and clearing.

**Stolen memory.**

- WOPCM size, both cases: `STOLEN_RESERVED` (0x1082C0, read as 64 bits) bits 9:7: codes 0 to 3 mean 1, 2, 4, 8 MiB; codes 5 and
  6 mean 16 and 32 MiB (1 << (code - 1) MiB); any other code is invalid (the driver then gives up on stolen memory). The WOPCM
  occupies the **top** of the data stolen memory (DSM), so it is subtracted from the end, not the start.
- Discrete: stolen base (relative to the tile) = (`DSMBASE` (0x1080C0, 64-bit) & bits 63:20) - tile offset; it must not exceed
  the tile size. Stolen size = tile size - stolen base - WOPCM size, rounded down to 1 MiB (a few KiB of platform-reserved memory
  may sit at the very end of local memory, below the DSM granularity). The CPU can reach it through BAR 2 at the tile's BAR offset
  + stolen base only if stolen base + size fits inside BAR 2; otherwise stolen memory is GPU-only.
- Integrated (graphics 12.70 and later, so all of these): `GGC` (0x108040) bits 7:6 must be 3 (an 8 MiB GTT); bits 15:8 give the
  size: 0 to 4 mean code x 32 MiB, 0xF0 to 0xFE mean (code - 0xEF) x 4 MiB, anything else means no stolen memory. The first 8 MiB
  above `GSMBASE` hold the GTT, so the DSM starts at offset 8 MiB: the CPU reaches it at BAR 2 start + 8 MiB, and GGTT entries that
  point into it carry the offset from `GSMBASE` with the "DM" (device memory) bit set rather than a CPU address. Usable size = the
  GGC size - WOPCM size. Workaround 14019821291 (media 13.00 to 20.00): the firmware may have placed the GSC's PSMI buffer just below
  the WOPCM; read `GSCPSMI_BASE` (0x880C on the media GT, 64 bits, clear bits 5:0) and, if it falls inside [BAR 2 start + 8 MiB,
  that + size), truncate the stolen area at it. Finally 8 MiB + size must fit in BAR 2, or the driver does not use stolen memory.

Integrated stolen memory is used for the display's compressed framebuffer and similar; the driver does not need it for rendering.

### 9.2 Global GTT

The GGTT maps the low 4 GiB of GPU address space for kernel-owned objects: context images, rings, status pages, the GuC's data,
display framebuffers. Entries are 64-bit and live at BAR 0 + 8 MiB + 8 x (address >> 12).

| Bits | Field |
|---|---|
| 0 | present |
| 1 | device memory: the page is in local memory or stolen memory rather than system memory |
| 11:2 | owning VF number (SR-IOV); 0 for the physical function |
| 51:12 | page address (physical address for system memory; offset in the device's memory space for local memory) |
| 52 | PAT index bit 0 |
| 53 | PAT index bit 1 |

Only PAT indices 0 to 3 can be expressed. Rules:

- Usable range: from the WOPCM size (the GuC cannot use addresses below it) up to 0xFEE00000 (the GuC reserves everything above).
- Every unused entry points at a scratch page with the write-back PAT index, never left non-present.
- After changing entries, invalidate: read `VF_CAP_REG` (0x1901F8) to force the writes through the bridge, then ask each GT's GuC
  for a TLB invalidation of the GuC's own TLB (9.4). When the GuC transport is not running, do it by MMIO instead: write bit 6
  (`INVALIDATE`) to `PVC_GUC_TLB_INV_DESC1` (0xCF80), then bit 0 (`VALID`) to `PVC_GUC_TLB_INV_DESC0` (0xCF7C).
- Workaround 22019338487 (media 20.00; graphics 20.01; media 30.00 steppings A0 up to B0; not on a VF): GGTT entry writes can be
  lost while the GT is busy. After every 1100 entry writes on the primary GT (63 on the media GT), write 0 to `GMD_ID` (0xD8C) of
  that GT as a flush. While this workaround is active the GuC frequency is also capped during the bulk restore of GGTT contents
  (15.1).

### 9.3 Per-process page tables

A VM has a 48-bit address space (57 bits on Crescent Island) translated by tables of 512 eight-byte entries: level 0 maps 4 KiB
pages, level 1 covers 2 MiB, level 2 1 GiB, level 3 512 GiB, level 4 256 TiB. All of these platforms use five levels of tables
(the root is a level-4 table) even where only 48 address bits are valid. The root table's address is placed in the context image
(10.3).

Leaf entry (level 0, or a huge entry at level 1 or 2):

| Bit | Meaning |
|---|---|
| 0 | present |
| 1 | writable |
| 3 | PAT index bit 0 |
| 4 | PAT index bit 1 |
| 7 | at level 0: PAT index bit 2. At level 1 or 2: this is a 2 MiB or 1 GiB page |
| 8 | level 0: the page belongs to a 64 KiB group (hint for 64 KiB TLB entries) |
| 9 | null page: reads return zero, writes are dropped, no backing memory |
| 10 | atomic enable: atomic operations on this page do not fault (used with page-fault mode) |
| 11 | device memory (local memory); for a level-1 table entry instead: the table below uses 64 KiB pages |
| 12 | huge entries only: PAT index bit 2 |
| 51:12 | address (bits above the huge-page offset for huge entries) |
| 61 | PAT index bit 4 (Xe2 and later) |
| 62 | PAT index bit 3 |

Table (non-leaf) entries use bits 0, 1 and the address, plus PAT index bits 0 and 1 only: the write-back index when the table
itself is in cached system memory, the uncached index otherwise. Bit 6 of a level-1 entry marks a compact table of 32 entries of 64
KiB each (64 KiB pages in local memory must be laid out that way: aligned 64 KiB chunks covering a whole 2 MiB range).

Unmapped ranges: with a scratch page enabled, levels 0 to 2 use a null entry (bit 9, with the huge bit at levels 1 and 2) and
higher levels point at scratch tables full of such entries. Without scratch, entries are zero and any access faults.

### 9.4 TLB invalidation

All invalidation goes through the GuC of each GT (action `TLB_INVALIDATION`, with a sequence number that the GuC echoes in a "done"
message; see [GuCHuC.md](GuCHuC.md)). The request words are: action code, sequence number, operation word, then operands.

The operation word is `type | mode << 8 | flush-cache << 31`, with type 0 = full, 1 = page selective, 2 = page selective by
context, 3 = GuC's own TLB; mode 0 = heavy, 1 = lite. Action codes: `TLB_INVALIDATION` 0x7000, `TLB_INVALIDATION_ALL` 0x7002,
`PAGE_RECLAMATION` 0x7003 (its completion is `PAGE_RECLAMATION_DONE` 0x7004). The sequence number space is 20 bits; the value
0x100000 means "no sequence number" (the driver does not wait for a done message carrying it).

- **GuC TLB** (after GGTT changes): action 0x7000, operation = type 3, heavy mode, flush-cache set. If the GuC transport is not
  running yet (and the device is not wedged and is not a VF), write the two `PVC_GUC_TLB_INV_DESC` registers directly (9.2).
- **Full**: operation = type 0, heavy mode, flush-cache set (action 0x7000; the driver's invalidate-everything request uses action
  0x7002 with the same operation word).
- **Range within one address space**: action 0x7000, operation = type 1 (page selective), heavy mode; operands: address-space ID,
  start address low, start address high, `log2(length) - 12`. The flush-cache bit is set only when the request carries a real
  sequence number and no page-reclaim list is attached. The range must be a power-of-two length aligned to that length: start from
  max(length, 4 KiB) rounded up to a power of two, align the start down to it, and double the length until the aligned block covers
  the original end. If the result is 2 MiB or more, raise it to at least 16 MiB (and re-align). A full invalidation (type 0) is sent
  instead when the device has no range invalidation or the length is larger than the largest power of two an unsigned long holds.
- **Page reclamation (Nova Lake P, hardware-assisted)**: when unbinding produced a page-reclaim list, the range invalidation is
  sent with the "no sequence number" value and with the flush-cache bit clear, and is followed by action 0x7003 with the real
  sequence number and the 64-bit GPU address of the list (low dword, high dword). The list and how it is built are in 9.4.1.
- **Context-based invalidation** (type 2): the driver has the code, but no platform descriptor in Linux 7.4-rc7 enables it. When
  used, the driver sends a full invalidation once the address space has 8 or more exec queues on that GT; otherwise it sends one
  type-2 request per exec queue with the queue's GuC context ID as the first operand, where only the last request carries the real
  sequence number (and the reclaim list) and the others carry the "no sequence number" value. With no exec queue at all it sends a
  GuC-TLB invalidation in its place to keep fence ordering (or nothing, if no invalidation is in flight).

The invalidation is complete when the "done" message with that sequence number arrives; the driver waits for it before freeing or
reusing the pages, with a time-out derived from the transport's queue depth.

#### 9.4.1 Page-reclaim list (Nova Lake P)

The flush-cache bit of a range invalidation makes the primary GT also flush what the cache the driver calls the PPC holds for the
invalidated range (the media GT has no PPC; the sources do not expand the abbreviation). The GuC interface header
(`abi/guc_actions_abi.h`, beside the flush-cache bit) describes the bit as flushing "PPC or SMRO" caches together with the TLB
invalidation; SMRO is not expanded either and appears nowhere else in the driver. On Nova Lake P (`has_page_reclaim_hw_assist`)
the driver can instead name the physical pages that are being unmapped, so that only those are flushed. The list:

- One 4 KiB buffer, at most 512 entries of 64 bits. The last used entry is followed by an all-zero entry (the terminator), so at
  most 511 pages fit; the buffer handed to the GuC is (entries + 1) x 8 bytes, at most 4 KiB.
- Entry: bit 0 valid (1); bits 6:1 size code; bits 11:7 reserved (0); bits 51:12 physical address of the page divided by 4096
  (bits 31:12 hold the low 20 bits of the 4 KiB page number, bits 51:32 the high 20 bits); bits 63:52 reserved (0).
- Size code: the page is 2^(12 + code) bytes. Only three values are used: 0 = 4 KiB page (a level-0 entry), 4 = 64 KiB page (a level-0
  entry with the 64 KiB bit, or an entry of a compact 64 KiB page table), 9 = 2 MiB page (a level-1 entry with the page-size bit).
  The hardware supports only these three sizes; a 1 GiB page cannot be listed.
- The physical address is taken from the PTE masked to the page size (bits 51:21 for 2 MiB, 51:16 for 64 KiB, 51:12 for 4 KiB) and
  then expressed in 4 KiB units whatever the size.
- The list lives in a 1 MiB pool of 4 KiB slots that the tile keeps for this purpose; a slot is freed when the invalidation fence
  signals.

Building it while unbinding (the page-table walk of 9.3):

1. Allocate an empty list for the unbind operation (only on the primary GT; the media GT has no PPC, so its invalidation needs no
   list and no flush).
2. Skip a mapping entirely (no entries, no effect on the list) when it is a null (sparse) mapping, or when its PAT index has the
   transient-display L3 policy (XD, 1): the hardware already flushes transient-display lines at its own synchronisation points.
3. For each leaf entry in the range being removed, add one entry: 4 KiB pages one by one; when a level-0 entry has the 64 KiB bit,
   add one 64 KiB entry and skip the next 15 PTEs; for a compact 64 KiB page table that is being dropped whole, read its 32 entries
   and add a 64 KiB entry for each.
4. Abandon the list (mark it invalid and fall back to the normal flush-cache invalidation) when: a PTE read back is 0 (not yet
   written), the list would exceed 511 entries, an entry is at a level that is not 4 KiB, 64 KiB or 2 MiB, the walk skips a
   lower-level table it would have had to descend into, or a non-leaf table with live entries is removed or fully covered by the
   range (its pages would not be listed).
5. If the list is valid, send the range invalidation without a sequence number and without flush-cache, then `PAGE_RECLAMATION` with
   the sequence number and the list address; completion arrives as `PAGE_RECLAMATION_DONE` (0x7004) and is handled exactly like a
   TLB-invalidation "done" message. If the list buffer cannot be allocated, send the normal invalidation with flush-cache instead.

Sources: `xe_page_reclaim.h`, `xe_page_reclaim.c`, `xe_pt.c` (unbind walk), `xe_tlb_inval_job.c`, `xe_guc_tlb_inval.c`,
`xe_tile.c` (pool).

#### 9.4.2 Cached page tables

Page-table memory is normally mapped write-combined by the CPU on these platforms, because the page walker of Xe-LPG and later
reads page tables without snooping the CPU caches. Nova Lake P (graphics 35.10) walks page tables coherently, so its page tables
may be written through ordinary write-back CPU mappings (`has_cached_pt`). Exception: when workaround 16029380221 applies (media
35.00) the affected GT still reads page tables non-coherently, and the driver turns the feature off for the whole device (all page
tables written uncached/write-combined). Sources: `xe_bo.c` (CPU caching choice for page-table buffers), `xe_device.c`,
`xe_pci.c`.

#### 9.4.3 Access counters

On every graphics version except 35.11 the hardware can count accesses to regions of a fault-mode address space and notify the
GuC, which forwards each notification to the driver as `ACCESS_COUNTER_NOTIFY` (0x6004) through the access-counter queue of the
GuC's unified-memory queues ([GuCHuC.md](GuCHuC.md)). Linux 7.4-rc7 sets up the queue only and does not consume notifications.
Linux 6.8 to 6.10 had a consumer (`xe_gt_pagefault.c`, removed later), from which the descriptor is decoded as follows (4 dwords):

| Dword | Bits | Field |
|---|---|---|
| 0 | 0 | type: 0 = trigger (threshold reached), 1 = notify |
| 0 | 31:1 | sub-granularity vector, bits 30:0 |
| 1 | 0 | sub-granularity vector, bit 31 |
| 1 | 8:3 | engine instance |
| 1 | 11:9 | engine class |
| 1 | 31:12 | address-space ID |
| 2 | 5:0 | virtual function |
| 2 | 10:8 | granularity: 0 = 128 KiB, 1 = 2 MiB, 2 = 16 MiB, 3 = 64 MiB region (values 4 to 7 undefined; that driver treated them as size 0) |
| 2 | 31:17 | region base address bits 31:17 |
| 3 | 31:0 | region base address bits 63:32 |

Each region is split into 32 sub-regions of region size / 32 (4 KiB, 64 KiB, 512 KiB or 2 MiB); a set bit in the vector names a
sub-region that was counted. That driver handled only the trigger type: it found the VM by address-space ID, took the first set
sub-region (region base + index of the lowest set vector bit x sub-region size), looked up the mapping covering that address,
and, if it was backed by a buffer object, ran the page-fault service path in atomic mode: on a discrete part that migrates the
object to the local memory of the tile that reported it; on an integrated part it only revalidates the object. It did not rebind
page tables. Mappings without a buffer object (userptr, null) were ignored, and a zero vector was not guarded against.

The per-context threshold register `CS_ACC_CTR_THOLD` (engine base + 0x280, context image dwords 0x2A/0x2B, 10.3) was never
written by any mainline driver; its field layout is an open gap (19).

Source for the descriptor and the granularity table: Linux v6.10, `drivers/gpu/drm/xe/xe_gt_pagefault.c` and `xe_guc_fwif.h`
(read from the tagged release; not in the 7.4-rc7 tree).

### 9.5 Page attribute table (PAT)

The PAT has 32 entries. A PAT index is attached to every page mapping (9.2, 9.3) and selects caching, coherency and compression for
accesses through that mapping. Entry layout:

| Bits | Field | Values |
|---|---|---|
| 10 | no promote | 1 = keep the line out of promotion to the display-transient cache class (used for the scanout entries) |
| 9 | compression enable | 1 = pages mapped with this entry are stored compressed (flat CCS) |
| 7:6 | L3 class of service | 0 to 3 |
| 5:4 | L3 policy | 0 = write-back, 1 = transient display (XD), 2 = transient application (XA; Xe3P), 3 = uncached |
| 3:2 | L4 policy | 0 = write-back, 1 = write-through, 3 = uncached |
| 1:0 | coherency with the CPU cache | 0 = none, 2 = one-way, 3 = two-way |

Register addresses: entry n is at 0x4800 + 4n for n < 8 and at 0x4848 + 4(n - 8) for n = 8 to 31; `PAT_ATS` is 0x47FC, `PAT_PTA`
0x4820, `PAT_TR_PTA` 0x48CC. On the primary GT they are replicated registers (multicast write); on the media GT they are plain
registers at + 0x380000. Program every entry, then the special entries, on every GT, at start-up and after each reset.

Values for graphics versions 20.xx and 30.xx (entries not listed are reserved and written as 0):

| Index | No promote | Compress | CLOS | L3 policy | L4 policy | Coherency | Typical use |
|---|---|---|---|---|---|---|---|
| 0 | 0 | 0 | 0 | 0 | 3 | 0 | write-combined CPU mappings (Mesa) |
| 1 | 0 | 0 | 0 | 0 | 3 | 2 | cached, one-way coherent (Mesa's default for CPU-cached buffers) |
| 2 | 0 | 0 | 0 | 0 | 3 | 3 | kernel write-back: two-way coherent |
| 3 | 0 | 0 | 0 | 3 | 3 | 0 | kernel uncached |
| 4 | 0 | 0 | 0 | 3 | 0 | 2 | |
| 5 | 0 | 0 | 0 | 3 | 3 | 2 | |
| 6 | 1 | 0 | 0 | 1 | 3 | 0 | scanout (display transient) |
| 7 | 0 | 0 | 0 | 3 | 0 | 3 | |
| 8 | 0 | 0 | 0 | 3 | 0 | 0 | |
| 9 | 0 | 1 | 0 | 0 | 3 | 0 | compressed |
| 10 | 0 | 1 | 0 | 3 | 0 | 0 | compressed, L3 uncached (do not use on Battlemage, 16.3) |
| 11 | 1 | 1 | 0 | 1 | 3 | 0 | compressed scanout |
| 12 | 0 | 1 | 0 | 3 | 3 | 0 | kernel "uncached with compression" (do not use on Battlemage from user space) |
| 13 | 0 | 0 | 0 | 0 | 0 | 0 | |
| 14 | 0 | 1 | 0 | 0 | 0 | 0 | |
| 15 | 1 | 1 | 0 | 1 | 1 | 0 | kernel write-through |
| 16 (30.xx and 35.10 only) | 0 | 1 | 0 | 0 | 3 | 2 | compressed, one-way coherent: kernel "write-back with compression" |
| 18 (35.10 only) | 1 | 0 | 0 | 2 | 3 | 0 | transient application data |
| 19 (35.10 only) | 1 | 0 | 0 | 2 | 3 | 2 | transient application data, one-way coherent |
| 20, 21, 22, 23 | 0 | 0, 1, 0, 0 | 1 | 0 | 3 | 0, 0, 2, 3 | class of service 1 |
| 24, 25, 26, 27 | 0 | 0, 1, 0, 0 | 2 | 0 | 3 | 0, 0, 2, 3 | class of service 2 |
| 28, 29, 30, 31 | 0 | 0, 1, 0, 0 | 3 | 0 | 3 | 0, 0, 2, 3 | class of service 3 |

Graphics 20.01 has only 28 entries: indices 28 to 31 (class of service 3) are neither programmed nor accepted.

Special entries, versions 20.xx and 30.xx: `PAT_ATS` = L4 uncached, two-way coherent (value 0x0F); `PAT_PTA` is written on
discrete parts only = L4 uncached, no coherency (0x0C). Version 35.10 (integrated): the primary GT's `PAT_PTA` is two-way coherent
with L4 write-back (0x03), the media GT's is one-way coherent with L4 write-back (0x02), and `PAT_TR_PTA` is 0 on both.
`PAT_TR_PTA` is the attribute used when the hardware walks the tiled-resources translation table (TR-TT, the sparse-resource
table whose base, null and invalid-tile values are in the `*_TRTT_*` registers of the Structures file). The expansion of the name
comes from the description of the driver's `pat_primary_tr_pta` and `pat_media_tr_pta` fields (`xe_device_types.h`).

Version 35.11 (Crescent Island) has no compression bit and its own table:

| Index | CLOS | L3 policy | L4 policy | Coherency |
|---|---|---|---|---|
| 0, 1, 2 | 0 | 0 | 0 | 0, 2, 3 |
| 3, 4 | 0 | 3 | 3 | 0, 2 |
| 5, 6, 7 | 0 | 3 | 0 | 0, 2, 3 |
| 8, 9, 10 | 0 | 0 | 3 | 0, 2, 3 |
| 23, 24, 25 | 1 | 0 | 0 | 0, 2, 3 |
| 26, 27, 28 | 2 | 0 | 0 | 0, 2, 3 |
| 29, 30, 31 | 3 | 0 | 0 | 0, 2, 3 |

with `PAT_ATS` two-way coherent and `PAT_PTA` 0. On this platform the fields keep their Xe2 bit positions, but the field named "L3
policy" controls the L2 cache and the one named "L4 policy" controls the L3 cache.

The indices the kernel driver itself uses:

| Purpose | 20.xx | 30.xx | 35.10 | 35.11 |
|---|---|---|---|---|
| uncached | 3 | 3 | 3 | 3 |
| write-through | 15 | 15 | 15 | 3 |
| write-back | 2 | 2 | 2 | 2 |
| uncached with compression | 12 | 12 | 12 | n/a |
| write-back with compression | n/a | 16 | 16 | n/a |

User space supplies a PAT index with every bind (17). Mesa's choices: cached CPU-coherent buffers index 1 (19 on Xe3P), scanout 6,
write-combined 0 (18 on Xe3P), compressed 9, compressed scanout 11. Rules the kernel enforces: a coherency of "none" is refused
for buffers the CPU maps cached (it would leak stale cache contents); a compressed index is refused on devices without flat CCS
and for buffers created with the no-compression flag.

### 9.6 MOCS

The memory object control state table has 16 entries of interest; surface state and commands refer to an entry by index, which is
written into their MOCS field shifted left by one (bit 0 of the field is the protected-content bit). Table registers: 0x4000 + 4n
on each GT (replicated on the primary GT; the media GT's copy at 0x384000 + 4n). Entry layout on Xe2 and later:

| Bits | Field |
|---|---|
| 8 | ignore PAT: 1 = this entry overrides the page's PAT policy; 0 = defer to the PAT |
| 7:6 | L3 class of service |
| 5:4 | L3 policy: 0 write-back, 1 transient display, 3 uncached |
| 3:2 | L4 policy: 0 write-back, 1 write-through, 3 uncached |

| Index | Lunar Lake, Battlemage, Panther Lake, Nova Lake | Crescent Island |
|---|---|---|
| 0 | L3 write-back, L4 uncached, defer to PAT (0x00C) | same |
| 1 | ignore PAT, L3 write-back, L4 uncached (0x10C) | L3 uncached, L4 uncached (0x03C) |
| 2 | ignore PAT, L3 uncached, L4 write-back (0x130) | L3 write-back, L4 uncached (0x00C) |
| 3 | ignore PAT, L3 uncached, L4 uncached (0x13C) | L3 uncached, L4 write-back (0x030) |
| 4 | ignore PAT, L3 write-back, L4 write-back (0x100) | L3 write-back, L4 write-back (0x000) |
| 5 to 15 | copy of entry 4 | copy of entry 4 |

Driver-internal indices: "uncached" = 3 and "write-back" = 4 (Crescent Island: 1 and 4). There is no separate L3 control table
(the `LNCFCMOCS` registers of older generations) on version 20 and later.

Mesa's choice per usage on graphics version 20 and later (`isl_device_setup_mocs` and `isl_mocs` in `src/intel/isl/isl.c`; the
Vulkan driver's `anv_mocs` and the Gallium driver's `iris_mocs` both call `isl_mocs`): **index 1 for every usage**: internal
surfaces and buffers, external (shared, scanout) buffers, blitter source and destination, vertex, index, constant, storage, render
target, texture, stream-out and command-streamer state. The field value written is therefore 2 (index 1 shifted left by one), or 3
when the surface is protected (PXP): bit 0 is set for protected usage. Mesa sets no "uncached" MOCS value on Xe2 (the field stays
0, and the Meteor Lake stream-out case that uses it does not apply), and gives the blitter index 1 too. Its comment there ties
the blitter choice to workaround 14018443005, which forbids L3-uncached MOCS or PAT for compressible memory that an application
may recycle (sparse backing memory, Vulkan heaps), and marks a move to an uncached index as future work. Mesa's comment describes index 1 as "L3 and L4 write-back"; the table the kernel actually programs (above, `xe_mocs.c`)
makes index 1 "ignore PAT, L3 write-back, L4 uncached". The hardware follows the kernel's table, so on these platforms every Mesa
access is L3-cached and L4-uncached, overriding the PAT's cache policy (compression still comes from the PAT, which MOCS does not
control).

### 9.7 Cache flushes the driver must issue

| Situation | Action |
|---|---|
| Discrete: after CPU writes to local memory that the GPU must see (before submitting) | write 0 to `VF_CAP_REG` (0x1901F8): a serialising write |
| Discrete, versions 20.xx and 30.xx: before a framebuffer in the transient display cache is read by the display, and at suspend | "TD flush": with the primary GT's GT forcewake held, write bit 0 to `XE2_TDF_CTRL` (0xB418) and poll until it clears, up to 300 microseconds |
| Same, when workaround 16023588340 applies (graphics 20.01) | instead the L2 flush: with GT forcewake held, write 1 to `XE2_GLOBAL_INVAL` (0xB404) and poll bit 0 clear for up to 1 ms (busy-wait, under a lock shared by all L2 flushes) |
| Workaround 16023588340 only: after the CPU writes display page tables (DPT) or a display state buffer (DSB) | the same L2 flush (it is a no-op without the workaround) |
| Version 35 and later | no TD flush: the hardware flushes transient entries at the normal end-of-submission sync points |
| Integrated version 20 (Lunar Lake) | no TD flush: render and compute jobs flush the whole L3 at their end (10.6), and the copy engine bypasses it |

Around the TD flush only (not the L2 flush), when workaround 22019338487 applies and the GT's RP0 exceeds 2600 MHz, the GuC's
maximum frequency is first lowered to 2600 MHz, the driver waits for the actual frequency to drop to it, and the limit is restored
afterwards (15.1).

### 9.8 Kernel copies and clears

The driver needs the GPU to clear new buffers, to move buffers between system and local memory, and to save and restore their CCS.
It keeps a private VM and a context on a copy engine for this:

- Page tables for the private VM are preallocated; 48 page-table pages are reserved for mapping the source and destination of a
  job, and on discrete parts all of local memory is identity-mapped at 256 GiB with 1 GiB (or 2 MiB) entries so that local memory
  needs no per-job mapping.
- A job moves at most 8 MiB; when CCS must be copied too the chunk is limited to what one CCS copy command can cover (4 MiB).
- The job's batch first rewrites the private page-table entries for the chunk with `MI_STORE_DATA_IMM` (at most 0x1FE entry
  qwords per command), is followed by a TLB-invalidating flush, then runs the copy or clear commands of 10.7.
- A copy is one `MEM_COPY` (version 20 and later; `XY_FAST_COPY_BLT` only on older parts). A clear of main memory is one `MEM_SET`
  in matrix mode (7 dwords: DW0 0x56C00000 | bit 17 | 5; DW1 pitch - 1; DW2 rows - 1; DW3 pitch - 1; DW4 and DW5 the destination
  address; DW6 the uncached MOCS index in bits 6:3 with fill byte 0). Linux selects this whenever the IP's engine list includes one
  of bcs1 to bcs8 (7.4), which covers every platform here; `XY_FAST_COLOR_BLT` is the path for older parts. A CCS clear is a CCS
  copy from a zeroed source or, with the indirect access type, a write of zeros.

## 10. Command submission

The execlist concepts (logical ring contexts, the context descriptor, rings, the per-process status page) and the GuC submission
protocol are in [MemoryAndSubmission.md](MemoryAndSubmission.md) and [GuCHuC.md](GuCHuC.md). On these platforms all submission goes
through the GuC: the driver builds context images and rings, registers each context with the GuC, and tells the GuC when a ring's
tail has moved. This section gives the exact layouts and the per-job command sequences for Xe2 and later.

### 10.1 Command stream encoding

Every command is one or more 32-bit dwords; bits 31:29 of the first dword select the command type:

| Type | Family | Opcode fields |
|---|---|---|
| 0 | MI (memory interface) | bits 28:23 opcode |
| 2 | 2D/blitter | bits 28:22 opcode |
| 3 | 3D, media, compute ("GFXPIPE") | bits 28:27 sub-type, 26:24 opcode, 23:16 sub-opcode |
| 5 | Xe2 resource barrier | bits 28:26 opcode |

The length field (bits 7:0 for most) holds the total dword count minus 2. All packets are listed in
[Xe2Xe3.Commands.md](Xe2Xe3.Commands.md). The MI commands a kernel driver emits, with the flag bits it uses:

| Command | DW0 | Flags and operands |
|---|---|---|
| `MI_NOOP` | 0x00000000 | |
| `MI_USER_INTERRUPT` | 0x01000000 | raises the engine's user interrupt |
| `MI_ARB_CHECK` | 0x02800000 | arbitration point. With bit 8 set, bit 0 sets (1) or clears (0) "pre-parser disable" |
| `MI_ARB_ON_OFF` | 0x04000000 | bit 0: 1 = enable preemption points, 0 = disable |
| `MI_BATCH_BUFFER_END` | 0x05000000 | |
| `MI_SET_APPID` | 0x07000000 | bits 6:0 protected-session id |
| `MI_MATH(n)` | 0x0D000000, length n - 1 | n ALU dwords follow |
| `MI_SEMAPHORE_WAIT` | 0x0E000003 | bit 22 address is in the GGTT, bit 16 poll a register, bit 15 polling mode, bits 14:12 compare op; dwords: data, address low, address high, token (bits 9:2) |
| `MI_FORCE_WAKEUP` | 0x0E800000 | |
| `MI_STORE_DATA_IMM` | 0x10000000, length in bits 9:0 | bit 22 GGTT, bit 21 the data are qwords; dwords: address low, address high, data... |
| `MI_LOAD_REGISTER_IMM` | 0x11000000, length 2n - 1 | bit 19 offsets are relative to the engine's MMIO base, bit 17 remap legacy offsets, bit 12 force posted; n pairs (offset, value) |
| `MI_STORE_REGISTER_MEM` | 0x12000002 | bit 22 GGTT, bit 19 add the engine base; dwords: register, address low, address high |
| `MI_FLUSH_DW` | 0x13000000, length in bits 5:0 | bit 22 protected memory enable, bit 21 store index, bit 18 invalidate TLB, bit 16 flush CCS, bit 14 post-sync store; address dword bit 2 = GGTT; dwords: address low, address high, data (, data high) |
| `MI_LOAD_REGISTER_MEM` | 0x14800002 | bit 22 GGTT, bit 21 asynchronous; register, address low, high |
| `MI_LOAD_REGISTER_REG` | 0x15000001 | bit 19 destination relative to engine base, bit 18 source relative; source, destination |
| `MI_COPY_MEM_MEM` | 0x17000003 | bit 22 source in GGTT, bit 21 destination in GGTT; destination low, high, source low, high |
| `MI_BATCH_BUFFER_START` | 0x18800001 | bit 8: the address is in the context's own address space (clear = GGTT); address low, high |

`MI_MATH` ALU dword: bits 31:20 opcode, 19:10 operand 1, 9:0 operand 2. Opcodes: NOOP 0x000, LOAD 0x080, LOADINV 0x480, LOAD0
0x081, LOAD1 0x481, ADD 0x100, SUB 0x101, AND 0x102, OR 0x103, XOR 0x104, SHL 0x105, SHR 0x106, SAR 0x107, STORE 0x180, STOREINV
0x580, plus LOADIND 0x082, STOREIND 0x181, FENCE_RD 0x001 and FENCE_WR 0x002. Operands: general registers R0 to R15 = 0x00 to
0x0F, SRCA 0x20, SRCB 0x21, ACCU 0x31, ZF 0x32, CF 0x33. General register n is a 64-bit register at engine base + 0x600 + 8n.

`PIPE_CONTROL` (render and compute engines; 6 dwords, DW0 = 0x7A000004):

| Dword | Bits | Meaning |
|---|---|---|
| 0 | 9 | HDC pipeline flush |
| 0 | 10 | invalidate the read-only L3 cache |
| 0 | 11 | flush the untyped data-port cache |
| 0 | 12 | queue drain mode (multi-queue, Xe3P): replaces the command-streamer stall |
| 0 | 13 | flush CCS |
| 1 | 0 | depth cache flush |
| 1 | 1 | stall at pixel scoreboard |
| 1 | 2, 3, 4 | invalidate state cache, constant cache, vertex-fetch cache |
| 1 | 5 | force device coherency (on Xe2 this replaces the older "DC flush": it flushes data and tile caches to memory) |
| 1 | 7 | flush enable |
| 1 | 9 | indirect state pointers disable |
| 1 | 10, 11 | invalidate texture cache, instruction cache |
| 1 | 12 | render target cache flush |
| 1 | 13 | depth stall |
| 1 | 15:14 | post-sync operation: 0 none, 1 write immediate, 2 write depth count, 3 write timestamp |
| 1 | 17 | PSD sync |
| 1 | 18 | TLB invalidate |
| 1 | 20 | command streamer stall |
| 1 | 21 | store data index: the address is an offset into the per-process status page |
| 1 | 22 | protected memory enable |
| 1 | 24 | the post-sync address is in the GGTT |
| 1 | 28 | tile cache flush |
| 1 | 29 | command cache invalidate |
| 2, 3 | | post-sync address |
| 4, 5 | | immediate data |

### 10.2 Memory layout of a context

A context (the kernel calls it an LRC) is one buffer mapped in the GGTT, laid out as:

| Part | Size | Content |
|---|---|---|
| Ring | 16 KiB (a power of two) | The ring buffer commands are written into |
| Per-process status page | 4 KiB | Driver-defined fields (below); the hardware also writes status here |
| Context image | see below | Register state: the engine restores from and saves to it |
| Indirect ring state | 4 KiB, only when the feature is enabled (Xe3P) | Ring registers kept outside the main image (10.5) |
| Indirect context batch | 4 KiB, at the end of the buffer, optional | Commands run in the middle of a context restore |
| Workaround batch | 4 KiB, last page | Commands run at the end of every context restore (10.4) |

Context image sizes (after the status page): render 3 pages on 20.xx and 30.xx, 7 pages from 35.10; compute 2 pages, 5 pages from
35.10; all other classes 1 page. These are fixed constants, not read from the hardware.

Driver-defined offsets inside the per-process status page: job start timestamp at byte 512, engine id at byte 1024, parallel
submission scratch at byte 2048, and the scratch qword used as the dummy post-sync target of invalidation flushes at byte 0xD0. A
separate 4 KiB buffer per context holds the last completed sequence number (qword at offset 0) and the last started sequence
number (offset 8).

### 10.3 Context image

The image is a sequence of `MI_LOAD_REGISTER_IMM` commands whose value slots are the saved registers. Dword positions (0 is the
first dword of the image; every register offset is relative to the engine's MMIO base):

| Dword | Content |
|---|---|
| 0x00 | `MI_NOOP` |
| 0x01 | `MI_LOAD_REGISTER_IMM`, 15 registers, force posted, engine-relative |
| 0x02, 0x03 | 0x244 `RING_CONTEXT_CONTROL`, value |
| 0x04, 0x05 | 0x034 `RING_HEAD` |
| 0x06, 0x07 | 0x030 `RING_TAIL` |
| 0x08, 0x09 | 0x038 `RING_START` (GGTT address of the ring) |
| 0x0A, 0x0B | 0x03C `RING_CTL` |
| 0x0C to 0x11 | 0x168 `BB_ADDR_UDW`, 0x140 `BB_ADDR`, 0x110 `BB_STATE` |
| 0x12, 0x13 | 0x1C0 `BB_PER_CTX_PTR` (workaround batch) |
| 0x14, 0x15 | 0x1C4 `INDIRECT_CTX` |
| 0x16, 0x17 | 0x1C8 `INDIRECT_CTX_OFFSET` |
| 0x18 to 0x1F | 0x180 `CCID`, 0x2B4 `SEMAPHORE_TOKEN`, 0x120 and 0x124 (second-level batch state, low and high) |
| 0x20 | `MI_NOOP` |
| 0x21 | `MI_LOAD_REGISTER_IMM`, 9 registers, force posted, engine-relative |
| 0x22, 0x23 | 0x3A8 `RING_CTX_TIMESTAMP` |
| 0x24, 0x25 | 0x3AC `RING_CTX_TIMESTAMP` upper half |
| 0x26, 0x27 | 0x108 `INDIRECT_RING_STATE` (GGTT address of the indirect ring state page) |
| 0x28, 0x29 | 0x284 (unused) |
| 0x2A, 0x2B | 0x280 `CS_ACC_CTR_THOLD` (access-counter threshold) |
| 0x2C, 0x2D | 0x27C `CS_CTX_SYS_PASID` |
| 0x2E, 0x2F | 0x278 `CS_CTX_ASID` (address-space ID used for page faults and selective TLB invalidation) |
| 0x30, 0x31 | 0x274 page-table base, upper 32 bits |
| 0x32, 0x33 | 0x270 page-table base, lower 32 bits |

Render engines continue: two `MI_NOOP` at 0x34, `MI_LOAD_REGISTER_IMM` of 2 registers at 0x36 (0x5A8 context scheduling attributes,
0x5AC preemption status), six `MI_NOOP`, then at 0x41 `MI_LOAD_REGISTER_IMM` of 1 register (not posted): 0x0C8 `R_PWR_CLK_STATE`,
value at 0x43. The position is confirmed three ways: counting the encoding (0x36 + 1 + 2 x 2 = 0x3B, plus six no-ops = 0x41);
the i915 driver, whose Meteor Lake render layout is identical up to this point, writes the slice/EU power configuration at context
dword 0x43 for every Gen8+ render context (`i915/gt/intel_lrc_reg.h` `CTX_R_PWR_CLK_STATE`, used by `intel_lrc.c` and
`intel_context_sseu.c`); and the copy-engine table of the Xe driver places its own following load at 0x41 after the same 0x34
start. The 0x47/0x48 in the comments of the Xe driver's render table are a comment error: they are six dwords too high (the no-ops start at 0x3B, not 0x41).
Copy engines continue: thirteen
`MI_NOOP`, then at 0x41 `MI_LOAD_REGISTER_IMM` of 2 registers: 0x200 `BCS_SWCTRL`, 0x204 `BLIT_CCTL`. The driver-built part ends
with `MI_BATCH_BUFFER_END` with bit 0 set; the rest of the image is engine state the hardware saves there (pipeline state for render
and compute).

Further fixed positions used by the driver: with memory-based interrupts or MSI-X (14.4), 0x50 to 0x52 is an
`MI_LOAD_REGISTER_MEM` of `RING_IMR` from an interrupt-enable page, and 0x55 to 0x5B an `MI_LOAD_REGISTER_IMM` of the interrupt
status report pointer (0x57), source report pointer (0x59) and `CS_INT_VEC` (0x5B); on multi-queue contexts the queue timestamp is
at 0xD1 and 0xD3; on render and compute engines the saved `CS_CHICKEN1` value is at dword 0x12F.

Values the driver writes when creating a context:

| Slot | Value |
|---|---|
| `RING_CONTEXT_CONTROL` | masked write: set bit 3 (inhibit synchronous context switch) and bit 0 (restore inhibit; the first run must not restore engine state from an image that has none); add bit 4 with indirect ring state, bit 7 for a run-alone context, bit 10 for a protected (PXP) context |
| `RING_START` | GGTT address of the ring (with indirect ring state the ring registers go in that page instead, 10.5: start = ring address, start upper half = 0, head = tail = the ring's current tail, control as below) |
| `RING_HEAD`, `RING_TAIL` | 0 (the tail is updated before each submission) |
| `RING_CTL` | `(ring size - 4096)` in the length field, bit 0 (valid) set |
| page-table base | the address of the VM's root table, encoded as a table entry (9.3), when the context has a VM |
| `CS_CTX_ASID` | the VM's address-space ID, when page faults are supported |
| `CS_ACC_CTR_THOLD` | access-counter configuration, when used |
| `RING_CTX_TIMESTAMP` | 0 (64-bit; the engine accumulates run time in timestamp-counter ticks) |
| `BB_PER_CTX_PTR` | GGTT address of the workaround batch, bit 0 set (valid) |
| `INDIRECT_CTX` | when an indirect context batch exists: its GGTT address in the upper bits, its length in units of 64 bytes (16 dwords) in the low bits; the batch is padded with `MI_NOOP` to a multiple of 16 dwords. `INDIRECT_CTX_OFFSET` is not written on version 20 and later (before version 20 the driver wrote 0xD into its bits 15:6) |
| sequence-number buffer | both the completed (offset 0) and started (offset 8) numbers = the context's next sequence number - 1 |
| `CS_CHICKEN1` slot | render and compute, when mid-thread preemption is fused off (7.2 step 9): preemption level = thread group |

The context descriptor given to the GuC (the 64-bit value whose low part is the context's GGTT address) has: bit 0 valid, bits 4:3
addressing mode = 3 (64-bit legacy page tables), bit 8 privilege access (set when the context has its own VM), and for multi-queue
contexts bits 10:9 priority (0 low, 1 normal, 2 high). Engine class and instance are not encoded in it on these platforms.

The first content of every new ring is `MI_ARB_ON_OFF` with enable. When user space created the exec queue with the "disable
state cache performance fix" property (advertised by the configuration query flag bit 4), the ring then gets `MI_LOAD_REGISTER_IMM`
of one register: `COMMON_SLICE_CHICKEN3` (0x7304, masked) = enable bit 13 (`DISABLE_STATE_CACHE_PERF_FIX`).

### 10.4 Workaround batch and default image

**Workaround batch** (run after each restore, pointed to by `BB_PER_CTX_PTR`), on these platforms:

1. `MI_STORE_REGISTER_MEM` (GGTT, add engine base) of the engine-id register (base + 0x8C) to the status page at byte 1024.
2. `MI_STORE_DATA_IMM` (GGTT) writing 1 to the context's timestamp slot in the image and 0 to its upper half, which marks the
   context as running for the driver's busyness accounting.
3. `MI_BATCH_BUFFER_END`.

A virtual function leaves out steps 1 and 2 (the busyness accounting is done by the host), so its workaround batch is only the
end command. The timestamp-restore and state-cache-invalidation parts of this batch used on older platforms are not needed on version 20 and
later. An **indirect context batch** is used only for optional debug injection on these platforms (the auxiliary-table
invalidation that needed it does not exist with flat CCS).

**Default image.** The context list of workarounds and tunings (16) must be part of every context's initial image. To obtain it,
for each engine class once at start-up:

1. Create a context from a zeroed image with the `MI_LOAD_REGISTER_IMM` skeleton above.
2. Submit a job to it that programs the context-saved registers:
   - registers that are fully overwritten, or masked registers: a single `MI_LOAD_REGISTER_IMM`;
   - registers that need read-modify-write: for each one, (if replicated: `MI_LOAD_REGISTER_IMM` of
     `CS_MMIO_GROUP_INSTANCE_SELECT` = bit 30 + group + instance), `MI_LOAD_REGISTER_REG` register to general register 0,
     `MI_LOAD_REGISTER_IMM` general register 1 = bits to clear and general register 2 = bits to set, then `MI_MATH` with 8
     operations: LOAD SRCA R0; LOADINV SRCB R1; AND; STORE R0 ACCU; LOAD SRCA R0; LOAD SRCB R2; OR; STORE R0 ACCU; then
     `MI_LOAD_REGISTER_REG` general register 0 back to the register. Finish by zeroing general registers 0 to 2 and the select
     register.
3. Submit an empty job to a second context of the same class, forcing the first to be switched out and saved.
4. Copy the first context's saved image: it is the golden image every later context of that class starts from (with restore
   inhibit cleared).

Workaround 14019789679 (graphics up to 20.04) additionally requires the default render image to contain explicit instances of the
non-register state commands, so that a context restore never replays undefined state: one of each of the 3D state packets in the
list `xe_lrc.c` keeps (constant buffers, vertex elements, shaders, URB allocation, stream-out, clip, raster, viewport and scissor
pointers, multisample, tessellation, mesh, depth and stencil buffers, blend, sampler and binding-table pointers ...), each emitted
with its length field and zero payload, with `3DSTATE_DRAWING_RECTANGLE_FAST` in place of the legacy drawing rectangle on version
20 and later.

### 10.5 Indirect ring state (Xe3P)

With `RING_CONTEXT_CONTROL` bit 4 set, the ring registers live in a separate page whose GGTT address is in the
`INDIRECT_RING_STATE` slot. Layout of that page: dword 0 `MI_NOOP`; dword 1 `MI_LOAD_REGISTER_IMM` of 5 registers: 0x034 head,
0x030 tail, 0x038 start, 0x048 start upper half, 0x03C control (values at dwords 0x03, 0x05, 0x07, 0x09, 0x0B); five `MI_NOOP`;
`MI_LOAD_REGISTER_IMM` of 9 registers: 0x168, 0x140, 0x110 (batch address high, low, state) and six copies of 0x588; twelve
`MI_NOOP`. It is disabled when workaround 14025515070 applies and the GuC submission interface is older than 1.26.

### 10.6 What the driver puts in the ring for each job

The GuC is told the new tail; the engine then executes these commands from the ring. "Sequence address" is the GGTT address of
the context's sequence-number buffer.

**Render and compute engines:**

1. `MI_STORE_REGISTER_MEM` (GGTT, engine-relative) of `RING_CTX_TIMESTAMP` (0x3A8; for a multi-queue context
   `RING_QUEUE_TIMESTAMP`, base + 0x4C0) to the status page at byte 512. A virtual function stores the same register a second
   time into the context-timestamp slot of the image, so that the context timestamp is never below the job timestamp.
2. `MI_ARB_CHECK` with pre-parser disable = 1.
3. `PIPE_CONTROL` (6 dwords) that invalidates: DW1 = command cache invalidate, instruction, texture, vertex-fetch, constant and
   state cache invalidate, post-sync "write immediate", store data index, command-streamer stall, plus TLB invalidate when the
   VM's mappings changed since the context last ran; DW0 bit 10 (read-only L3 invalidate) together with the vertex-fetch
   invalidate. Address = 0xD0 (offset in the status page), data 0. For a multi-queue context use DW0 bit 12 (queue drain) instead
   of the stall. On a compute engine drop the 3D-engine flags; on a GT without a render engine drop the 3D-architecture flags
   (both sets below).
4. `MI_ARB_CHECK` with pre-parser disable = 0.
5. `MI_STORE_DATA_IMM` (GGTT, one dword): started sequence number (sequence address + 8) = this job's number.
6. `MI_BATCH_BUFFER_START` with bit 8 set (the batch is in the context's VM), address of the user batch.
7. `MI_ARB_ON_OFF` disable.
8. `PIPE_CONTROL` that flushes: DW0 = HDC pipeline flush (bit 9) and, on version 20 and later, untyped data-port flush (bit 11);
   DW1 = tile cache flush, render target cache flush, depth cache flush, force device coherency (DC flush), flush enable, and
   command-streamer stall, or DW0 bit 12 (queue drain) instead of the stall for a multi-queue context. Compute engines drop the
   3D-engine flags and a GT without a render engine drops the 3D-architecture flags, as in step 3.
9. If the job has a user fence: `MI_STORE_DATA_IMM` (per-process address, one qword) writing the fence value to the fence address.
10. `PIPE_CONTROL` with post-sync "write immediate", GGTT address bit and command-streamer stall (queue drain for a multi-queue
    context): writes the job's sequence number to the sequence address. Flush enable (DW1 bit 7) is added only when the GT has a
    render engine.
11. `MI_USER_INTERRUPT`, `MI_ARB_ON_OFF` enable, `MI_ARB_CHECK`.

Flag sets used above (all `PIPE_CONTROL` DW1 bits): the **3D-engine flags** are render target cache flush (12), depth cache flush
(0), tile cache flush (28), depth stall (13), stall at scoreboard (1), PSD sync (17), AMFS flush (25), vertex-fetch cache invalidate
(4) and global snapshot count reset (19). The **3D-architecture flags** are those plus indirect state disable (9), flush enable (7),
texture cache invalidate (10) and DC flush (5). Other DW1 bits used by the driver: 29 command cache invalidate, 24 GGTT address,
23 LRI post-sync, 21 store data index, 20 command-streamer stall, 18 TLB invalidate, 14 post-sync write immediate (qword), 11
instruction cache invalidate, 3 constant cache invalidate, 2 state cache invalidate.

When the driver must force an engine reset of a hung context (`ring_ops_force_reset`), every job form above is preceded by a
"fake watchdog": `MI_LOAD_REGISTER_IMM` of the engine's `PR_CTR_THRSH(0)` = 2 and `PR_CTR_CTRL(0)` = start, an
`MI_SEMAPHORE_WAIT` (GGTT, poll, "equal") for the value 0xDEAD at the context's own GGTT address, which never matches, and a
`MI_LOAD_REGISTER_IMM` stopping the counter; the counter interrupt makes the GuC reset the engine.

**Video decode and video enhancement engines:** timestamp copy as step 1; pre-parser disable (always); if a TLB invalidation is
needed, `MI_FLUSH_DW` with invalidate TLB and post-sync store (GGTT) writing the started sequence number; pre-parser enable;
otherwise (no TLB invalidation) `MI_STORE_DATA_IMM` of the started sequence number; `MI_BATCH_BUFFER_START` (bit 8);
`MI_ARB_ON_OFF` disable; if there is a user fence, `MI_FLUSH_DW` followed by the fence `MI_STORE_DATA_IMM`; `MI_FLUSH_DW` with
post-sync store, immediate dword, GGTT address bit: writes the sequence number; `MI_USER_INTERRUPT`, `MI_ARB_ON_OFF` enable,
`MI_ARB_CHECK`.

**Copy engines and the GSC engine:** the same form as the video engines, except that the pre-parser is disabled and re-enabled
only around the TLB-invalidating `MI_FLUSH_DW`, when one is needed.

**Kernel migration jobs** (9.8) run two batches from one ring submission: the page-table update batch, then a TLB-invalidating
flush, then the copy batch, with the first batch started from the GGTT.

The completed and started sequence numbers let the driver decide, without a context-status interrupt, whether a job has started
or finished; the GuC reports scheduling events separately.

### 10.7 Copy-engine commands used by the driver

All are type 2 (blitter) commands, issued on a copy engine. "MOCS index" fields take the table index (9.6), normally the
uncached one.

**`XY_FAST_COLOR_BLT`** (clear), DW0 = 0x51000000 | bits 21:19 colour depth (2 = 32 bits) | (length - 2), 16 dwords:

| Dword | Content |
|---|---|
| 1 | bits 27:24 MOCS index (Xe2 and later); bits 17:0 pitch in bytes minus 1; bits 31:30 tiling (0 = linear) |
| 2 | top-left: 0 |
| 3 | bottom-right: height << 16 \| width in pixels (for a byte clear: (size / pitch) << 16 \| pitch / 4) |
| 4, 5 | destination address |
| 6 | bit 31 memory type: 0 = local memory, 1 = system memory |
| 7 to 10 | fill colour (four 32-bit channels); 0 for a clear to zero |
| 11 to 15 | 0 (surface format and layout fields; all zero selects a linear surface) |

**`XY_FAST_COPY_BLT`**, DW0 = 0x50800000 | bits 21:20 source tiling | bits 14:13 destination tiling | 8, 10 dwords. The tiling
fields select the layout: 0 = linear, 1 = X-major, 2 = Y-major family (Tile4 on Xe-HPG and later), 3 = Tile64. DW1 = bit 31
source Y-type | bit 30 destination Y-type | bits 26:24 colour depth (0 = 8, 1 = 16, 3 = 32, 4 = 64 bits) | bits 23:20 MOCS index
(Xe2 and later) | bit 17 protected (PXP) access (Xe2 and later) | destination pitch in bits 15:0; DW2 = destination top-left
(y << 16 | x); DW3 = destination bottom-right; DW4, DW5 destination address; DW6 = source top-left; DW7 = source pitch | MOCS
index in bits 23:20; DW8, DW9 source address. Before Xe2, DW1 bit 29 and bit 28 give the source and destination memory type
(1 = system memory); on Xe2 those bits are reserved.

The Y-type bits do not choose a tiling. They qualify a Y-major tiling field: 0 = legacy Tile-Y, 1 = the newer Y layout (Tile4 on
Xe-HPG and later, which have no legacy Tile-Y). On Xe2 (graphics 20 and later) both bits must be 1 whatever the tiling, and
leaving them 0 is undefined: igt-gpu-tools `lib/intel_blt.c` (`emit_blt_fast_copy`) sets both to 1 for every tiling from 20.00
on, and decodes them as "0 legacy, 1 Tile4" in its dump. For 12.50 to 12.7x igt sets each bit only when that side is Tile4 or
Yf-major, so it does not treat the rule as applying before Xe2; the Linux xe driver (`xe_migrate.c`) sets both bits from 12.50
on for its linear byte copy, which igt's per-side rule would leave 0. The kernel's raw byte copy leaves both DW0 tiling fields 0
(linear) and sets both Y-type bits: the copy is linear, and the bits only carry the value required on Xe2 for a field that has no
effect on a linear surface.

**`MEM_COPY`** (version 20 and later), DW0 = 0x56800000 | mode | type | 8, 10 dwords:

| Dword | Content |
|---|---|
| 0 | bit 19 page-copy mode: units of 256 bytes instead of bytes; bit 17 matrix copy (2D) instead of linear |
| 1 | width - 1: bytes per row (matrix), total bytes (linear), or number of 256-byte blocks (page-copy mode) |
| 2 | height - 1 (ignored for linear and page-copy) |
| 3 | source pitch - 1 |
| 4 | destination pitch - 1 |
| 5, 6 | source address |
| 7, 8 | destination address |
| 9 | bits 31:28 source MOCS index, bits 6:3 destination MOCS index |

Use page-copy mode when the size and the low 32 bits of both addresses are multiples of 256; otherwise a matrix copy when the pitch
is more than 1, otherwise a linear byte copy.

**`MEM_SET`**, DW0 = 0x56C00000 | bit 17 (matrix) | 5, 7 dwords: DW1 = width - 1 (pitch - 1); DW2 = height - 1; DW3 = pitch - 1;
DW4, DW5 destination address; DW6 = bits 31:24 fill byte, bits 6:3 MOCS index.

**`XY_CTRL_SURF_COPY_BLT`** (flat CCS access), DW0 = 0x52000003 | bit 21 source access type | bit 20 destination access type |
bits 18:9 size, 5 dwords. An access type of 1 means "direct": the address is the CCS data itself in ordinary memory; 0 means
"indirect": the address is that of the main surface and the hardware locates its CCS. On Xe2 and later the size field is the
number of 4 KiB pages of main surface covered, minus 1 (so one command covers at most 4 MiB of main surface, 8 KiB of CCS).
DW1 = source address low; DW2 = source address high | bits 31:28 MOCS index; DW3 = destination address low; DW4 = destination
high | MOCS index. Saving a buffer's CCS is
"indirect source, direct destination"; restoring is the reverse; clearing writes a zeroed direct source to an indirect
destination.

### 10.8 Multi-queue (Xe3P)

On 35.10 and 35.11 the copy and compute classes support multi-queue groups: several contexts created as one group share an engine
and are scheduled by the GuC with one of three priorities each (descriptor bits 10:9). Their jobs read `RING_QUEUE_TIMESTAMP` in
place of the context timestamp, the invalidating `PIPE_CONTROL` uses queue drain mode, and the register is whitelisted read-only
for user batches. The GuC actions for registering a group and synchronising its queue list are in
[GuCHuC.md](GuCHuC.md), section 10.8.

## 11. Rendering and compute state

The 3D pipeline, compute walker, ray tracing, mesh shading and their state are those of Xe-HPG; read [XeHPG.md](XeHPG.md) first.
This section lists what changes, generation by generation. Field-level detail for every packet is in
[Xe2Xe3.Commands.md](Xe2Xe3.Commands.md) and [Xe2Xe3.Structures.md](Xe2Xe3.Structures.md); the EU instruction set is in
[ExecutionUnitIsa.md](ExecutionUnitIsa.md).

### 11.1 Changes in Xe2 (version 20)

**Pipeline select is gone as a mode switch.** The render engine no longer has to be switched between 3D and GPGPU with flushes
around the switch: `PIPELINE_SELECT` still exists (DW0 0x69040000) but drivers do not emit it for mode changes on version 20 and
later, and the flushes that used to surround it are dropped. Compute and 3D commands can be interleaved.

**Memory fences.** `STATE_SYSTEM_MEM_FENCE_ADDRESS` (DW0 0x61090001, 3 dwords: a page-aligned address) must be emitted once per
context on every engine class before work is submitted; it points at one page of driver-allocated memory that the hardware uses to
order its own accesses to system memory. `MI_MEM_FENCE` (DW0 0x04800000 | type; 0 release, 1 acquire, 3 "MI write") waits for
earlier memory writes by MI commands to land; emit it with type 3 before a command that reads back data just written by MI
commands (query results, for example).

**Resource barrier.** `RESOURCE_BARRIER` (DW0 0xAC000003, 5 dwords; render and compute engines) is a lighter replacement for most
`PIPE_CONTROL` flushes and stalls. Its 4-dword body (`RESOURCE_BARRIER_BODY`, after DW0):

| Body dword | Bits | Field |
|---|---|---|
| 0 | 11:0 | wait stage (stage bit set, below) |
| 0 | 23:12 | signal stage (stage bit set) |
| 0 | 31:30 | barrier type: 0 immediate, 1 signal, 2 wait, 3 UAV |
| 1 | 21 | L1 data-port cache invalidate |
| 1 | 22, 23 | depth cache, colour cache flush |
| 1 | 24 | L1 data-port UAV flush |
| 1 | 25, 26, 27 | read-only cache invalidates: texture, state, vertex fetch |
| 1 | 28 | AMFS |
| 1 | 29 | constant cache invalidate |
| 2 and 3 | 63:3 | barrier-ID address (8-byte aligned), used by signal/wait pairs |

Stage bits: 0 none, 1 top, 2 colour, 4 GPGPU, 16 geometry, 32 raster, 64 depth, 128 pixel (genxml also names the combinations 6 and
20). Mesa never sets the UAV barrier type or the AMFS bit, and no public source says what either does; see the note below and the
open gap in 19. The stage named as signal must finish its outstanding work, the listed caches are
flushed, and the wait stage does not start until then. Guidance from Mesa's use:

- Use it only when no post-sync write is needed and when none of these is wanted: tile cache flush, data cache flush (device
  coherency), a full command-streamer stall, an L3 fabric flush. Those still need `PIPE_CONTROL`.
- A signal stage of "none" or "top" is not useful; fall back to `PIPE_CONTROL`.
- If no wait stage applies, use "top".
- When both geometry and colour are signalled, drop geometry (colour is later); when GPGPU and pixel are both signalled, replace
  pixel by colour.
- Workaround 18037648410: when the vertex-fetch cache must be invalidated and the only signal stage is GPGPU, add geometry.

What is known about AMFS, from the places the name appears (none of them expands the abbreviation): it is a unit of the render
pipeline that has its own memory traffic and caches. `3DSTATE_BTD` (ray-tracing bindless thread dispatch) has an "AMFS mode" field
(0 normal, 1 touch, 2 backfill, 3 fallback) beside the memory-backed buffer and scratch space it programs; the page-fault source
IDs 0x5A and 0x5B name AMFS accesses to that memory-backed buffer (indirect state) and to its scratch space (Mesa
`common/xe/intel_srcids.h`, `intel_pagefault.c`); `3DSTATE_3D_MODE` on Xe2 and later gives AMFS its own MOCS index (DW2 bits 6:0,
masked by bits 22:16); the Battlemage and Lunar Lake OA metric sets count AMFS reads, writes, atomics and hits in the device cache,
AMFS cache hits and misses, AMFS stalls at the colour-pipe inputs and "evaluate" shading requests processed by AMFS
(`src/intel/perf/oa-bmg.xml`, `oa-lnl.xml`); the `SC_INSTDONE` status register (0x7100) has an "AMFS done" bit (27); and
`PIPE_CONTROL` DW1 bit 25 is "AMFS flush enable", which the kernel sets in its end-of-job render flush (10.6). The `RESOURCE_BARRIER`
AMFS bit sits among the cache flush and invalidate bits, so a driver that replaces an end-of-pass `PIPE_CONTROL` that set bit 25
should set it; Mesa never does so, because it keeps `PIPE_CONTROL` for those cases.

**`PIPE_CONTROL`.** The "DC flush" bit is renamed "force device coherency" and now also covers the tile cache; a CCS flush bit
(DW0 bit 13) is added. The post-sync and stall rules of Xe-HPG still apply.

**Drawing rectangle.** `3DSTATE_DRAWING_RECTANGLE_FAST` (DW0 0x78000002, sub-type 3, opcode 0, sub-opcode 0) replaces
`3DSTATE_DRAWING_RECTANGLE`: same payload (clip rectangle min and max, origin), with a 2-bit core-mode select.

**Indirect draws and dispatches in hardware.** Two of these packets are inherited unchanged from Xe-HPG (gen125):
`EXECUTE_INDIRECT_DRAW` (DW0 0x7C000004, 6 dwords; argument format draw, indexed draw, mesh 3D, mesh 1D; maximum count; optional
count buffer; argument buffer address; MOCS index), which lets the hardware walk an array of indirect draw arguments, and
`3DPRIMITIVE_EXTENDED` (DW0 0x7B000808, 10 dwords), which carries the extended parameters (draw id and similar) inline. New in
Xe2: `STATE_BYTE_STRIDE` (DW0 0x60050000, 2 dwords: enable bit 8 of DW0, stride in bits 31:2 of DW1; Mesa writes the byte stride
shifted right by 2 into the field, so DW1 holds the byte stride with its low two bits zero) sets the distance between argument
records; without it the stride is the natural size of the argument format. `EXECUTE_INDIRECT_DISPATCH` (DW0 0x7C01002B) exists on
Xe-HPG with 44 dwords and is redefined on Xe2 with 45 dwords; it does the same for compute, carrying a full compute-walker body.

**Surface state.** `RENDER_SURFACE_STATE` no longer has a clear-colour address or inline clear value: fast-clear colours are not
resolved by the sampler from the surface state. The auxiliary-mode field only distinguishes "none" and MCS (multisample control
surface); CCS needs no auxiliary surface address because the hardware finds CCS data itself (flat CCS, enabled per page by the
PAT). The compression-format field is a hint used when compressing (render target and storage views), not needed for decompressing.
A new bit routes sampler reads through the load/store cache ("sampler route to LSC"), valid for 2D non-array views of supported
formats.

**Depth and stencil.** `3DSTATE_DEPTH_BUFFER` and `3DSTATE_STENCIL_BUFFER` are redefined (8 dwords each) with compression enable
and tiling fields for the unified compression format; HiZ is still a separate auxiliary surface, and depth compression needs no
separate CCS address. `3DSTATE_WM_HZ_OP` gains fields for the new fast-clear handling.

**Tiling.** Supported layouts are linear, X (2D only, legacy display), Tile4 (4 KiB tiles) and a new Tile64 variant for Xe2 (64
KiB tiles with a different sample and address swizzle from DG2's Tile64). Rules:

| Surface | Allowed tiling |
|---|---|
| Depth, stencil | Tile4 or Tile64 (3D depth: Tile4 only) |
| Multisampled colour | Tile64 only |
| MCS | Tile4 |
| Display scanout | not Tile64 |
| 1D | linear or Tile4 |
| YUV formats, 2D/3D-compatible volumes, formats whose bits per block are a multiple of 3 | not Tile64 |
| Coarse-pixel control buffer | Tile4 or Tile64 |
| Video decode surfaces | Tile4 |

Image alignment (in surface elements; horizontal, vertical):

| Surface | Alignment |
|---|---|
| Tile64 | the tile's logical extent (so every miplevel starts on a tile boundary) |
| Depth | 8 x 4 (16-bit depth: 8 x 8) |
| Stencil, coarse-pixel control buffer | 16 x 8 |
| Formats whose block size is not a power of two (24-bit, 48-bit, 96-bit) | linear: 128 x 4; tiled: 16 x 4 |
| Linear, other formats | (128 bytes worth of elements) x 4 |
| Tile4, other formats | (64 bytes worth for formats of 64 bits or more, else 32 bytes worth) x 4; the vertical alignment is raised to 8 when the surface can be compressed (not a block-compressed format, not 3D), as required by workaround 22018390030 and by Xe3P |

**Tile address computation.** A tiled surface is an array of tiles in row-major order, each tile a contiguous block of memory:
4 KiB for Tile4, 64 KiB for Tile64. Inside a tile the byte offset is formed by interleaving bits of the coordinates. In the
tables below `u` is the horizontal offset in bytes inside the tile (x in elements times bytes per element), `v` the row, `r` the
depth slice and `s` the sample index; the list gives the source of each offset bit from the most significant bit down to bit 0.
The tile's extent in each direction follows from the number of bits of that coordinate used (for example ten `u` bits and six `v`
bits: 1024 bytes by 64 rows).

| Layout | Offset bits, most significant first |
|---|---|
| Tile4 (12 bits) | v4 v3 u6 v2 u5 u4 v1 v0 u3 u2 u1 u0 |
| Tile64 2D, 1 sample or interleaved samples, 128 and 64 bpp | v5 u9 u8 u7 v4 v3 u6 v2 u5 u4 v1 v0 u3 u2 u1 u0 |
| same, 32 and 16 bpp | v6 v5 u8 u7 v4 v3 u6 v2 u5 u4 v1 v0 u3 u2 u1 u0 |
| same, 8 bpp | v7 v6 v5 u7 v4 v3 u6 v2 u5 u4 v1 v0 u3 u2 u1 u0 |
| Tile64 2D, 2 samples, 128 bpp | v4 u9 u8 u7 v3 v2 u6 s0 u5 u4 v1 v0 u3 u2 u1 u0 |
| 2 samples, 64 bpp | v5 u8 u7 u6 v4 v3 u5 v2 s0 u4 v1 v0 u3 u2 u1 u0 |
| 2 samples, 32 and 16 bpp | v6 v5 v4 u7 v3 v2 u6 s0 u5 u4 v1 v0 u3 u2 u1 u0 |
| 2 samples, 8 bpp | v7 v6 v5 v4 v3 v2 u6 s0 u5 u4 v1 v0 u3 u2 u1 u0 |
| 4 samples, 128 and 64 bpp | v4 u8 u7 u6 v3 v2 s1 s0 u5 u4 v1 v0 u3 u2 u1 u0 |
| 4 samples, 32 and 16 bpp | v5 v4 u7 u6 v3 v2 s1 s0 u5 u4 v1 v0 u3 u2 u1 u0 |
| 4 samples, 8 bpp | v6 v5 v4 u6 v3 v2 s1 s0 u5 u4 v1 v0 u3 u2 u1 u0 |
| 8 samples, 128, 64 and 32 bpp | v4 v3 u7 u6 v2 u5 s2 s1 s0 u4 v1 v0 u3 u2 u1 u0 |
| 8 samples, 16 and 8 bpp | v5 v4 v3 u6 v2 u5 s2 s1 s0 u4 v1 v0 u3 u2 u1 u0 |
| 16 samples, 128 bpp | v3 u7 u6 u5 v2 u4 s3 s2 s1 s0 v1 v0 u3 u2 u1 u0 |
| 16 samples, 64, 32 and 16 bpp | v4 v3 u6 u5 v2 u4 s3 s2 s1 s0 v1 v0 u3 u2 u1 u0 |
| 16 samples, 8 bpp | v5 v4 v3 u5 v2 u4 s3 s2 s1 s0 v1 v0 u3 u2 u1 u0 |
| Tile64 3D, 128 and 64 bpp | r3 r2 v3 u7 u6 v2 r1 r0 u5 u4 v1 v0 u3 u2 u1 u0 |
| Tile64 3D, 32 bpp | r3 r2 v4 u6 v3 v2 r1 r0 u5 u4 v1 v0 u3 u2 u1 u0 |
| Tile64 3D, 16 and 8 bpp | r4 r3 r2 v4 v3 v2 r1 r0 u5 u4 v1 v0 u3 u2 u1 u0 |

The single-sample 2D rows are the same as on DG2; the multisample and 3D rows are specific to Xe2 and later. Whatever the
interleaving, a tile occupies `u`-extent bytes by (tile size / `u`-extent) rows of the surface's pitch-by-height footprint.

**Mip tails (Tile64).** Small miplevels of a single-sampled Tile64 surface are packed into one tile; multisampled surfaces have
no mip tail, and neither have 1D surfaces (which cannot be Tile64). At most 15 levels go in the tail. Level k of the tail is
placed at this offset inside the tail's tile, in elements (x, y) for 2D and (x, y, z) for 3D, by bits per element:

| Tail level | 2D: 128 | 64 | 32 | 16 | 8 | 3D: 128 | 64 | 32 | 16 | 8 |
|---|---|---|---|---|---|---|---|---|---|---|
| 0 | 32, 0 | 64, 0 | 64, 0 | 128, 0 | 128, 0 | 8, 0, 0 | 16, 0, 0 | 16, 0, 0 | 16, 0, 0 | 32, 0, 0 |
| 1 | 0, 32 | 0, 32 | 0, 64 | 0, 64 | 0, 128 | 0, 8, 0 | 0, 8, 0 | 0, 16, 0 | 0, 16, 0 | 0, 16, 0 |
| 2 | 16, 0 | 32, 0 | 32, 0 | 64, 0 | 64, 0 | 0, 0, 8 | 0, 0, 8 | 0, 0, 8 | 0, 0, 16 | 0, 0, 16 |
| 3 | 0, 16 | 0, 16 | 0, 32 | 0, 32 | 0, 64 | 4, 0, 0 | 8, 0, 0 | 8, 0, 0 | 8, 0, 0 | 16, 0, 0 |
| 4 | 8, 0 | 16, 0 | 16, 0 | 32, 0 | 32, 0 | 0, 4, 0 | 0, 4, 0 | 0, 8, 0 | 0, 8, 0 | 0, 8, 0 |
| 5 | 4, 8 | 8, 8 | 8, 16 | 16, 16 | 16, 32 | 2, 0, 4 | 4, 0, 4 | 4, 0, 4 | 0, 4, 8 | 0, 4, 8 |
| 6 | 0, 12 | 0, 12 | 0, 24 | 0, 24 | 0, 48 | 1, 0, 4 | 2, 0, 4 | 0, 4, 4 | 0, 0, 12 | 0, 0, 12 |
| 7 | 0, 8 | 0, 8 | 0, 16 | 0, 16 | 0, 32 | 0, 0, 4 | 0, 0, 4 | 0, 0, 4 | 0, 0, 8 | 0, 0, 8 |
| 8 | 4, 4 | 8, 4 | 8, 8 | 16, 8 | 16, 16 | 3, 0, 0 | 6, 0, 0 | 4, 4, 0 | 0, 4, 4 | 0, 4, 4 |
| 9 | 4, 0 | 8, 0 | 8, 0 | 16, 0 | 16, 0 | 2, 0, 0 | 4, 0, 0 | 4, 0, 0 | 0, 4, 0 | 0, 4, 0 |
| 10 | 0, 4 | 0, 4 | 0, 8 | 0, 8 | 0, 16 | 1, 0, 0 | 2, 0, 0 | 0, 4, 0 | 0, 0, 4 | 0, 0, 4 |
| 11 | 0, 0 | 0, 0 | 0, 0 | 0, 0 | 0, 0 | 0, 0, 0 | 0, 0, 0 | 0, 0, 0 | 0, 0, 0 | 0, 0, 0 |
| 12 | 1, 0 | 2, 0 | 0, 4 | 0, 4 | 0, 4 | 0, 0, 1 | 0, 0, 1 | 0, 0, 1 | 0, 0, 1 | 0, 0, 1 |
| 13 | 2, 0 | 4, 0 | 4, 0 | 8, 0 | 0, 8 | 0, 0, 2 | 0, 0, 2 | 0, 0, 2 | 0, 0, 2 | 0, 0, 2 |
| 14 | 3, 0 | 6, 0 | 4, 4 | 8, 4 | 0, 12 | 0, 0, 3 | 0, 0, 3 | 0, 0, 3 | 0, 0, 3 | 0, 0, 3 |

The first tail level is written into the surface state's mip-tail start LOD field (`RENDER_SURFACE_STATE` DW5 bits 11:8; the depth,
stencil and HiZ buffer commands have their own copy in DW6 bits 29:26), so that the sampler applies the same table. 15 means "no
mip tail".

**Choosing the mip-tail start level** (Mesa `isl_choose_miptail_start_level`; any value the hardware accepts is legal, this is the
rule Mesa uses and the one other drivers must match to share images):

1. No tail (start = number of levels, or 15 in the surface state) when the tiling is not Tile64 (linear, X, Tile4, HiZ have none),
   when the surface is multisampled (Xe2 does not support tails on multisampled surfaces), for planar YUV formats (start 15), for
   surfaces that software will detile, and when workaround 22015614752 applies to a compressible Tile64 surface used by several
   engines in parallel (start 15). Mesa's workaround table (`dev/mesa_defs.json`) lists 22015614752 only for DG2, Arc A-series
   server parts, Meteor Lake and Arrow Lake, so on the platforms of this document it never applies.
2. The table size limits the tail: at most 15 levels for 2D, and as many as the 3D table has rows for 3D.
3. For 2D compressible surfaces (any format that supports lossless compression) and for 2D 128-bit formats, at most 11 tail levels
   (compression must not be used with tail slots above 11).
4. The first possible start is max(0, levels - maximum tail levels), raised to the minimum start the caller asks for.
5. From there, take the first level whose size in elements fits inside the space of tail slot 0: (tile width - slot-0 x offset) by
   (tile height - slot-0 y offset) by (tile depth - slot-0 z offset), using the slot-0 offsets of the table above and the Tile64
   logical extent in elements. If no level fits, there is no tail.

**Miplevel and slice placement** (the 2D layout, used for 2D, cube, 3D and tiled 1D surfaces on Gen9 and later). Each array slice
(or each 3D depth slice when the surface is Tile4/linear) holds the full mip chain laid out in two dimensions, with every level's
width and height rounded up to the image alignment:

- Level 0 at (0, 0); level 1 directly below level 0, at x = 0; level 2 to the right of level 1 (x = aligned width of level 1, same
  y as level 1); each later level directly below the previous one, at the same x as level 2.
- Levels at or after the tail start are not placed separately: they sit in the tail tile at the start level's position, at the
  table offsets.
- Slice width = max(aligned width of level 0, aligned width of level 1 + aligned width of level 2); slice height = max(aligned height
  of level 0 + aligned height of level 1, aligned height of level 0 + heights of levels 2 to the last placed level). With one level
  and a tail start above 0, the slice is just level 0.
- Tile64 (a standard tiling): array slices and 3D depth slices are not stacked by rows. The array index selects whole slices of
  `array pitch` bytes, and the 3D depth coordinate enters the tile swizzle (`r` bits) like x and y.

**Array pitch (QPitch).** From Gen8 on the pitch is programmable and Mesa always uses the compact form:

1. Rows per slice = slice height rounded up to the vertical image alignment (or the caller's explicit pitch, which must be a
   multiple of the tile-aligned row pitch).
2. Convert to element rows (divide by the format's block height).
3. For 3D surfaces that are tiled, round up to the tile height in elements, so that every depth slice starts on a tile row.
4. For depth surfaces that can be compressed, round up to a multiple of 8 rows.
5. The surface-state QPitch field (`RENDER_SURFACE_STATE` DW1 bits 14:0; DW7 bits 14:0 of the depth, stencil and HiZ commands) holds
   this pitch in element rows divided by 4. For a 3D stencil buffer (W-tiled, not used with Tile64) the field holds half of it.
6. The surface's total height is pitch x number of slices (array layers, x samples for the array MSAA layout, or depth for a 3D
   Tile4 surface).

Alignment fields in the surface state on Xe-HPG and later: horizontal (DW0 bits 15:14) is in **bytes**, 0 = 16, 1 = 32, 2 = 64,
3 = 128, except for formats whose block is a multiple of three bytes, where it is in elements; vertical (DW0 bits 17:16) is in rows,
1 = 4, 2 = 8, 3 = 16. Tile64 surfaces and surfaces with one level, one slice and depth 1 are programmed as 128 bytes by 4 rows
whatever their real alignment.

**Multisample layouts.** Colour render targets use the array layout (MSS): each sample is a separate slice, except that with
Tile64 the sample index enters the tile swizzle (the multisample rows of the Tile64 table above). Depth, stencil and HiZ use the
interleaved layout (IMS): the surface is allocated at the sample grid size, width x 2 and height x 1 for 2 samples, 2 x 2 for 4,
4 x 2 for 8 and 4 x 4 for 16, and the single-sample Tile64 swizzle is used.

**HiZ surface sizing.** A HiZ surface is built for every depth surface that is not a stencil, not sparse and not opted out:

- Same dimension type, logical width, height, depth, level count and array length as the depth surface; one sample even when the
  depth surface is multisampled (HiZ covers pixels, not samples).
- Format: 128 bits per block, one block covering 8 x 8 depth pixels on Xe-HPG and later (8 x 4 before).
- Alignment: 16 x 16 depth pixels, which is 2 x 2 HiZ blocks.
- Tiling: the HiZ tiling, whose tile is 16 x 16 blocks in 128 bytes x 32 rows (4 KiB). In `3DSTATE_HIER_DEPTH_BUFFER` the tiled-mode
  field is programmed as Tile4 on Xe-HPG and later (it was "none" on Gen12.0).
- The command takes the HiZ row pitch minus 1 and the QPitch (array pitch in rows divided by 4) of the HiZ surface.
- The pitch must fit the width of the command's pitch field.

**MCS surface sizing** (only for array-layout, multisampled colour surfaces; 2D, one level):

| Samples | MCS bits per pixel |
|---|---|
| 2 | 8 |
| 4 | 8 |
| 8 | 32 |
| 16 | 64 |

The MCS is a single-sampled 2D surface with the main surface's logical width, its height rounded up to the main surface's vertical
alignment, the same array length, Tile4 tiling, and an alignment of (1024 / MCS bits per pixel) x 4 elements, that is 128 bytes
wide by 4 rows.

Sources: Mesa `src/intel/isl/isl.c` (`isl_choose_miptail_start_level`, `tiling_max_mip_tail`, `isl_calc_phys_slice0_extent_sa_gfx4_2d`,
`isl_calc_array_pitch_el_rows_gfx4_2d`, `get_image_offset_sa_gfx4_2d`, `isl_choose_image_alignment_el`, `isl_surf_get_hiz_surf`,
`isl_surf_get_mcs_surf`, `isl_get_interleaved_msaa_px_size_sa`, the HiZ tile in `isl_tiling_get_info`), `isl_gfx8.c` (multisample
layout), `isl_genX_helpers.h` (alignment and QPitch encoding), `isl_surface_state.c`, `isl_emit_depth_stencil.c`,
`isl_format_layout.csv`, and `genxml/xe2.xml`.

**MOCS and PAT.** Caching is chosen per page by the PAT (9.5); surface and buffer MOCS fields carry index 1 for every usage in
Mesa (9.6 gives the per-usage rule and what index 1 means).

**Compute.** `STATE_COMPUTE_MODE` grows to 3 dwords with a second mask word; Mesa sets "UAV coherency mode" to "flush data-port L1"
on every queue, and on compute queues programs the asynchronous compute thread limits (pixel async limit disabled, Z-pass limit 60,
Z throttle "defer"). `CFE_STATE` gains a stack-ID control (2048, 1024, 512 or 256 ray-tracing stack IDs) and keeps the maximum
thread count = compute threads per Xe-core x number of Xe-cores. `COMPUTE_WALKER` is 40 dwords with the Xe2 body
(`COMPUTE_WALKER_BODY`, `INTERFACE_DESCRIPTOR_DATA`, `POSTSYNC_DATA` in the Structures file).

**Ray tracing.** `3DSTATE_BTD` holds the dispatch timeout as a single 3-bit field (64 to 4096 clocks) and the per-Xe-core
memory-backed buffer size (code 6 = 128 KiB per Xe-core). The ray-tracing memory structures are identical to Xe-HPG.

**Video.** The AV1 decode packets (`AVP_PIC_STATE`, `AVP_PIPE_MODE_SELECT`, `AVP_PIPE_BUF_ADDR_STATE`, `AVP_TILE_CODING`,
`AVP_FILM_GRAIN_STATE`) are redefined for Xe2; the other codec packets are inherited (section 13).

**Other redefined packets** (compare field by field with Xe-HPG in the Commands file): `3DSTATE_3D_MODE`, `3DSTATE_CLIP`,
`3DSTATE_CPSIZE_CONTROL_BUFFER`, `3DSTATE_GS`, `3DSTATE_HS`, `3DSTATE_VS`, `3DSTATE_TE`, `3DSTATE_PS`, `3DSTATE_PS_EXTRA`,
`3DSTATE_RASTER`, `3DSTATE_SBE`, `3DSTATE_SF`, `3DSTATE_MESH_CONTROL`, `MI_SEMAPHORE_WAIT` (5 dwords, 8-bit wait token),
`XY_BLOCK_COPY_BLT` (22 dwords), `XY_FAST_COLOR_BLT`.

### 11.2 Start-of-context state on Xe2 (as Mesa programs it)

A driver should emit this once per context before the first draw or dispatch. Registers are written with `MI_LOAD_REGISTER_IMM`;
masked registers include their mask bits.

Render engine:

1. `3DSTATE_AA_LINE_PARAMETERS` (zero), `3DSTATE_DRAWING_RECTANGLE_FAST` (0, 0 to 65535, 65535; origin 0), `3DSTATE_WM_CHROMAKEY`
   (zero), `3DSTATE_RASTER` with API mode DX10.1, `3DSTATE_MULTISAMPLE` and `3DSTATE_WM_HZ_OP` (zero), the standard sample
   pattern.
2. `CS_CHICKEN1`: nothing beyond the compute-preemption field below (the replay-mode field of earlier generations is not written).
   On Battlemage G31 additionally set "MSAA fast clear enabled" in `CACHE_MODE_0`.
3. `CHICKEN_RASTER_1`: set "AA line quality fix".
4. Zeroed binding-table pointers for the five 3D stages.
5. `CS_DEBUG_MODE2`: set "constant buffer address offset disable" (constant-buffer addresses are then absolute).
6. `STATE_BASE_ADDRESS` after a `PIPE_CONTROL` (stall + render target cache flush), with all MOCS fields = the internal index and
   L1 cache control = write-back; then, if ray tracing is used, `3DSTATE_BTD`; then `CS_CHICKEN1` with media/GPGPU preemption
   control = thread-group preemption (mask 3); then `STATE_SYSTEM_MEM_FENCE_ADDRESS`.
7. Coarse pixel state pointers (`3DSTATE_CPS_POINTERS`), the coarse-pixel control buffer packets (null buffer).
8. `STATE_COMPUTE_MODE` with both masks 0xFFFF and UAV coherency = flush data-port L1; zeroed `3DSTATE_MESH_CONTROL` and
   `3DSTATE_TASK_CONTROL`; `CFE_STATE` with the maximum thread count.
9. `3DSTATE_3D_MODE`: set "DX10/OGL border mode for YCrCb"; set "enable out-of-order reads in RCPB" where workaround 14019857787
   applies; "RCC RHWO optimisation disable" where workaround 14024015672 applies.

Compute engine: `STATE_COMPUTE_MODE` as described, step 6, `CFE_STATE`. Copy and video engines: `STATE_SYSTEM_MEM_FENCE_ADDRESS`
only.

### 11.3 Changes in Xe3 (version 30)

- **Variable register thread (VRT).** An EU thread's register file is no longer a fixed 64-register block: `STATE_COMPUTE_MODE` has
  an "enable variable register size allocation" bit (with its mask bit), and each shader's state (`3DSTATE_VS`, `_HS`, `_DS`,
  `_GS`, `_PS`, `3DSTATE_TASK_SHADER`, `3DSTATE_MESH_SHADER`, the interface descriptor of a compute shader) carries the number of
  register blocks that shader needs. Fewer registers per thread lets more threads run at once.
- **Compute work-group limits** depend on SIMD width and register usage; Mesa limits a work group to 32 hardware threads.
- **Coarse pixel shading** is programmed inline with `3DSTATE_COARSE_PIXEL` (DW0 0x78890000, 2 dwords: size X and Y, two combiner
  opcodes, and a bit that disables the per-primitive pointer path); the `3DSTATE_CPS_POINTERS` indirection is no longer needed.
- **Ray tracing**: `3DSTATE_BTD` gains a "64-bit mode for RT memory structures" bit, which Mesa always sets; the dispatch-globals
  and memory structures change accordingly (`xe3_rt` structures in the Structures file: hit and miss group tables given as full
  64-bit addresses with strides, a call-stack handler given as a shader handle rather than a bindless shader record).
  `CFE_STATE` gains "dynamic stack ID control".
- **Sampler state**: `SAMPLER_STATE` and `BLEND_STATE_ENTRY` are redefined (see the Structures file).
- **Registers**: `CHICKEN_RASTER_2` gains a "disable any-MCTR response fix" bit that Mesa clears explicitly at context start.
- **Shared local memory**: Mesa uses a maximum of 128 KiB per thread group and a preferred-size limit of 192 KiB; the interface
  descriptor's size field uses the `SLM_ALLOCATION_SIZE_2` encoding.
- **Compression**: one-way-coherent compressed pages (PAT index 16) become available, after the driver enables them (7.2 step 5).

### 11.4 Changes in Xe3P (version 35)

- **64-bit state pointers ("efficient 64-bit" mode).** The indirect state pointers that used to be 32-bit offsets from a base
  address have `_2` variants taking full 64-bit addresses: `3DSTATE_VIEWPORT_STATE_POINTERS_CC_2`,
  `3DSTATE_VIEWPORT_STATE_POINTERS_SF_CLIP_2`, `3DSTATE_SCISSOR_STATE_POINTERS_2`, `3DSTATE_CC_STATE_POINTERS_2`,
  `3DSTATE_BLEND_STATE_POINTERS_2` (3 dwords each). `STATE_BASE_ADDRESS` has a "base address disable" bit; when it is set the base
  addresses are not used, binding tables are not used (surfaces are reached through 64-bit handles) and samplers use
  `SAMPLER_STATE_EXTENDED`.
- **Compute**: `COMPUTE_WALKER_2` (DW0 0x7220003E, 64 dwords) and `EXECUTE_INDIRECT_DISPATCH_2` (69 dwords) with
  `COMPUTE_WALKER_BODY_2`, `INTERFACE_DESCRIPTOR_DATA_2` and `POSTSYNC_DATA_2`.
- **URB in memory**: `3DSTATE_URB_MEMORY` (DW0 0x79010003, 5 dwords) places the vertex URB in ordinary memory: enable bit, a "not
  in stolen memory" bit, the size per slice in units of 256 KiB minus 1, the starting address and a MOCS index.
- **Push constants**: `3DSTATE_PUSH_CONSTANT_ALLOC_VS/HS/DS/GS/PS` are redefined.
- **Semaphores**: `MI_SEMAPHORE_WAIT_64` (DW0 0x1D810005, 7 dwords) compares 64-bit data and carries a 64-bit wait token.
- **EU**: native 32x32 to 64-bit integer multiply; mid-thread preemption of ray-tracing dispatch is turned off by Mesa
  (`3DSTATE_BTD` bit cleared).
- `3DSTATE_3D_MODE`, `3DSTATE_PS`, `3DSTATE_VS`, `3DSTATE_MESH_SHADER`, `3DSTATE_TASK_SHADER`, `3DSTATE_TBIMR_TILE_PASS_INFO` are
  redefined.

### 11.5 URB limits

| Stage | Xe2 minimum / maximum entries | Xe3 maximum | Xe3P minimum / maximum |
|---|---|---|---|
| Vertex | 64 / 4800 | 5888 | 128 / 5888 |
| Tessellation control (hull) | 0 / 1548 | 1548 | 2 / 1548 |
| Tessellation evaluation (domain) | 50 / 4480 | 4480 | 128 / 4480 |
| Geometry | 2 / 1952 | 1952 | 4 / 1952 |
| Task | 0 / 1548 | 1548 | 2 / 1548 |
| Mesh | 1 / 1952 | 1952 | 4 / 1952 |

Xe3 minimums equal Xe2's. The total URB size comes from the hardware configuration table; Mesa's offline defaults are 768 KiB
(Xe2) and 600 KiB (Xe3, Xe3P, one slice). Thread-count limits used for the fixed-function stages: vertex 546, hull 336, domain
546, geometry 336; pixel shader dispatch is limited per pixel-shader dispatcher (64).

### 11.6 Shader compilation targets

The EU instruction encoding for Xe2 widens register numbers to address the larger register file and changes several instruction
formats; Xe3 adds variable register allocation, Xe3P new instructions. See [ExecutionUnitIsa.md](ExecutionUnitIsa.md). The
command-streamer pre-fetch means a batch must not place a command that changes addressing closer than 4096 bytes (render), 1024
bytes (compute) or 512 bytes (other engines) to the end of mapped memory: keep that much padding after the last command.

**Variable register allocation (VRT), Xe3 and later.** Each shader stage tells the hardware how many GRF registers a thread of the
kernel needs, in blocks of 32 registers; fewer registers let more threads share an EU. The field is "Registers Per Thread" in
`INTERFACE_DESCRIPTOR_DATA` (DW2 bits 30:26), `3DSTATE_VS`, `3DSTATE_DS` and `3DSTATE_PS` (DW3 bits 5:0), `3DSTATE_GS` (DW7 bits
31:26), `3DSTATE_HS` (DW1 bits 9:4), and `3DSTATE_MESH_SHADER` and `3DSTATE_TASK_SHADER` (DW3 bits 25:20) (genxml `xe3.xml`).

- Encoding: value = registers / 32 - 1. Allowed register counts on Xe3: 32, 64, 96, 128, 160, 192 and 256 (values 0 to 5 and 7);
  224 (value 6) is not supported. Before Xe3 the only count is 128 (value 3), which is also what Mesa uses when VRT is turned off
  by debug option (`intel/common/intel_common.c` `intel_register_blocks`, `intel_register_blocks_bits`).
- Choice: round the number of registers the compiled kernel uses up to a multiple of 32 and take the smallest allowed count at
  least that large; if none is (more than 256 used), take the largest. A kernel compiled with 256 registers per thread must be
  dispatched with value 7.
- Mesa's performance model assumes threads per EU = 32 / max(3, value + 1): 10 threads up to 96 registers, 8 at 128, 6 at 160, 5 at
  192, 4 at 256 (`brw_analysis_performance.cpp`). That is Mesa's estimate, not a documented hardware rule.
- The thread-payload layouts (which registers hold the dispatch mask, coordinates, barycentrics, push constants), including the
  Xe2 and later forms, are in [ExecutionUnitIsa.md](ExecutionUnitIsa.md), section 11.12 (source: Mesa
  `intel/compiler/brw/brw_thread_payload.cpp`).

## 12. Display

The display engine is driven by the same kernel driver but is a separate IP block with its own version (1.1): Battlemage has the
Xe2-HPD display (14.01), Lunar Lake the Xe2-LPD display (20.00), Panther Lake 30.00, Wildcat Lake 30.02, and version 35.00 uses the
same description as 20.00 and 30.00 in the display driver. Everything about planes, pipes, transcoders, PHYs, PLLs, link training
and hot plug is in [DisplaySkylakeAndLater.md](DisplaySkylakeAndLater.md). Points where the graphics core and display meet:

- Scanout buffers must be mapped in the GGTT, must not use Tile64, and should use the scanout PAT index (6, or 11 when
  compressed) for user mappings in a VM.
- **Compressed scanout (12.1).**
- On discrete parts a transient-display flush (9.7) is needed before the display reads a framebuffer that was rendered through a
  transient cache policy.
- The display interrupt is bit 16 of `GFX_MSTR_IRQ` (14).
- Lunar Lake display workaround 22019338487 (display variant, condition: platform Lunar Lake, any stepping): the boot
  console framebuffer that the driver allocates for itself must not be placed in stolen memory, even when stolen memory is large
  enough; it is allocated in system memory (write-combined) and mapped through the GGTT instead (`xe/display/xe_display_bo.c`,
  stolen-memory preference for the console framebuffer; `xe_device_wa_oob.rules`). This is the only action the display variant
  takes; the GGTT-write part of the workaround (dummy `GMD_ID` writes, frequency caps) belongs to the GT variant of 9.2 and 15.1.
- Crescent Island has no display.

### 12.1 Compressed scanout

The display engine of every platform here except Crescent Island reads flat-CCS compressed framebuffers and decompresses them
itself. There is no auxiliary surface: the compression state lives in the flat CCS (9.1) of the pages, and the plane only has to
be told to expect it.

| Item | Integrated (LNL, PTL, WCL, NVL) | Discrete (BMG) |
|---|---|---|
| Framebuffer modifier | `I915_FORMAT_MOD_4_TILED_LNL_CCS` (Intel modifier 16) | `I915_FORMAT_MOD_4_TILED_BMG_CCS` (Intel modifier 17) |
| Display versions accepted | 20 and later, integrated only | 14 and later, discrete only |
| Planes in the framebuffer | one per colour plane (no CCS plane, no clear-colour plane) | same |
| Plane control | Tile4 tiling with render decompression enabled; no media decompression, no clear colour | same |
| Memory | any; mapped with a compressed PAT index (11 for scanout) | must be physically contiguous in 64 KiB units in local memory, size a multiple of 64 KiB |
| Mesa placement of an imported buffer | uncached, compressed, scanout heap in system memory | compressed scanout heap in local memory |

Formats the plane accepts with these modifiers: XRGB8888, XBGR8888, ARGB8888, ABGR8888, XRGB2101010, XBGR2101010, ARGB2101010,
ABGR2101010 and the four 16-bit float RGB formats. YUV formats (NV12, P010, P012, P016, packed 4:2:2, XYUV) are not accepted
compressed, because there is no media-compression modifier on Xe2 and later; neither are RGB565, C8 or the 12/16-bit YUV
formats. Mesa additionally offers a modifier only when the render-target format supports lossless colour compression (CCS_E) in
its format table (`isl_format.c`).

Further rules for compressed planes (same as for earlier CCS planes): stride alignment is at least four Tile4 tiles wide (16 KiB
surface alignment when the plane would otherwise need less); asynchronous flips are allowed with both modifiers (unlike the
clear-colour modifiers of Xe-HPG). Discrete scanout of anything rendered with a transient-display policy needs the TD flush of 9.7
before the flip.

Sources: `include/uapi/drm/drm_fourcc.h` (modifiers 16 and 17), `i915/display/intel_fb.c` (modifier table and platform
filters), `i915/display/skl_universal_plane.c` (plane control bits, format filter `tgl_plane_format_mod_supported`, surface
alignment, async-flip list), Mesa `src/intel/isl/isl_drm.c` and `src/gallium/drivers/iris/iris_resource.c`,
`iris_bufmgr.c`.

## 13. Video and other engines

- **Video decode (VCS)**: up to eight engines on the media GT; each instance is a power well of its own. HEVC, AVC, VP9, AV1 and
  the encode (VDEnc, PAK) pipelines use the `MFX_*`, `HCP_*`, `VDENC_*`, `HUC_*`, `VD_*` and `AVP_*` packets, which are inherited
  from Xe-HPG ([XeHPG.md](XeHPG.md), `XeHPG.CommandsVideo.md`) except for the AV1 packets redefined in Xe2 (11.1). Decode surfaces
  are Tile4.
- **Video enhancement (VECS)**: up to four engines; `VEBOX_*` packets, inherited.
- **HuC**: runs on a VCS engine's command stream (`HUC_*` packets) after being loaded and authenticated ([GuCHuC.md](GuCHuC.md)).
- **Copy (BCS)**: section 10.7; the full blitter (`XY_BLOCK_COPY_BLT`, colour-fill and copy with format awareness) is inherited
  from Xe-HPG with the Xe2 MOCS-index fields.
- **Compute (CCS)**: executes the compute subset of the type-3 commands (`STATE_BASE_ADDRESS`, `CFE_STATE`, `COMPUTE_WALKER`,
  `STATE_COMPUTE_MODE`, `PIPE_CONTROL` without the 3D-only bits, `RESOURCE_BARRIER`, ray-tracing dispatch). Shares the EUs with the
  render engine; the slice assignment is in 7.6.
- **GSC (GSCCS)**: accepts only the GSC HECI command packets used to exchange messages with the security controller (firmware
  load, HuC authentication, PXP sessions); described in [GuCHuC.md](GuCHuC.md).
- **Parallel submission**: a video decode or enhancement job may span several engines of one class (one context per engine, started
  together).
- **Media power wells**: besides forcewake, each VCS n has two power-gate enable bits (HCP and MFX/VDEnc; 15.2).

### 13.1 Video codec programming

The command order per codec, the internal buffers and the status registers of Xe-HPG / Xe-LPM+
([XeHPG.VideoProgramming.md](XeHPG.VideoProgramming.md)) still apply. What is new in this family is in
[Xe2Xe3.VideoProgramming.md](Xe2Xe3.VideoProgramming.md), with the generated command layouts and buffer tables in
[Xe2Xe3.VideoCommands.md](Xe2Xe3.VideoCommands.md):

- **VVC (H.266) decode** on a new fixed-function pipe, VVCP (media opcode 15), on Lunar Lake, Panther Lake, Nova Lake and Crescent
  Island (not Battlemage, not Wildcat Lake). Long-format decode is driven entirely by the driver; short-format decode first runs a
  HuC kernel that writes the slice commands.
- **AQM (VDAQM)**, a quality-metrics block that computes per-plane squared-error sums of the reconstructed picture during HEVC, AV1
  and AVC VDENC encode (all parts, Battlemage included), and from Xe3 on luma and chroma histograms during decode.
- **AV1**: hardware film grain (also on Meteor Lake in Intel's driver; from version 20 in Mesa), Profile 1 (4:4:4) decode from Xe3
  with its own buffer and row-store tables, and 4:2:2 tables in the Xe3P code.
- **`VD_PIPELINE_FLUSH`** DW1 gains "done" and "flush" bits for VDAQM (bits 7 and 22) and VVCP (bits 8 and 23).

### 13.2 Performance counters (OA)

The observation architecture (OA) samples hardware counters into a ring buffer in memory, periodically and on triggers, and can
also keep per-context counters. Everything here is from Linux `xe_oa.c`, `xe_oa_types.h` and `regs/xe_oa_regs.h` unless another
source is named; the user interface (observation ioctl 0x0B, the OA unit query 8, the stream properties) is in
[MemoryAndSubmission.UapiXe.md](MemoryAndSubmission.UapiXe.md). The metric sets themselves, generated from Mesa's
`src/intel/perf/oa-lnl.xml`, `oa-bmg.xml` and `oa-ptl.xml`, are in [Xe2Xe3.OaCounters.md](Xe2Xe3.OaCounters.md) (counters and their
equations) and [Xe2Xe3.OaConfigs.md](Xe2Xe3.OaConfigs.md) (register programming). Mesa has no metric files for Xe3P or Crescent
Island; igt-gpu-tools has one for Crescent Island (including the only MERT set) and newer Lunar Lake and Battlemage files with five
more sets each, generated into [Xe2Xe3.OaIgt.md](Xe2Xe3.OaIgt.md).

#### 13.2.1 Units

| Unit | Where | Unit index | Engines attached | Report formats accepted |
|---|---|---|---|---|
| OAG | primary GT | 0 | render, compute | the PEC formats (and the older OAG/OAR/OAC types, which Xe2 does not register) |
| MERT OA | primary GT of a part with a MERT (Crescent Island) | 1 | none | OAM, OAM_MPEC; with workaround 14026746987 only `MPEC8u32_B8_C8` |
| OAM_SAG | media GT | 0 | none (the GSC engine is never attached; streams can still be opened) | OAM, OAM_MPEC |
| OAM SCMI 0 | media GT | 1 | integrated parts: every video decode and enhancement engine | OAM, OAM_MPEC |
| OAM SCMI 1 | media GT of a discrete part | 2 | discrete parts: see below | OAM, OAM_MPEC |

On a discrete part the video engines are split between SCMI 0 and SCMI 1: a video enhancement engine on a media version below 35
goes to unit (instance & 1) + 1; every other video engine goes to unit ((instance / 2) & 1) + 1. Unit indices are local to a GT;
the kernel numbers all units of the device consecutively. A fused-off engine can leave a unit with no engines; it still works.

Register blocks. OAG uses fixed offsets; each OAM unit has one block at a base (SAG `0x13000`, SCMI 0 `0x14000`, SCMI 1 `0x14800`,
plus the media GT displacement `0x380000`, so `0x393000`, `0x394000`, `0x394800`); MERT OA has its own fixed block:

| Register | OAG | OAM (base +) | MERT OA |
|---|---|---|---|
| Control (`OACONTROL`) | `0xDAF4` | `0x194` | `0x1453A0` |
| Debug (`OA_DEBUG`, masked) | `0xDAF8` | `0x198` | `0x1453A4` |
| Status (`OASTATUS`) | `0xDAFC` | `0x19C` | `0x1453A8` |
| Head pointer | `0xDB00` | `0x1A0` | `0x1453AC` |
| Tail pointer | `0xDB04` | `0x1A4` | `0x1453B0` |
| Buffer (`OABUFFER`) | `0xDB08` | `0x1A8` | `0x1453B4` |
| Context control (`OAGLBCTXCTRL`) | `0x2B28` | `0x1BC` | `0x1453C8` |
| MMIO trigger | `0xDB1C` | `0x1D0` | `0x1453CC` |

Fields:

| Register | Bits | Meaning |
|---|---|---|
| `OACONTROL` (OAG) | 27:22 | PES disaggregation enable; the kernel sets all six bits for OAG streams on version 20 and later |
| | 18:16 | compute engine select: the instance of the compute engine whose context counters are wanted (0 for render) |
| | 9 | report the B and C counters (format flag) |
| | 8 | counter size (format flag: 1 = 64-bit counters) |
| | 4:2 | counter select (format code) |
| | 0 | counter enable |
| `OACONTROL` (OAM, MERT) | 3:1 | counter select; bits 9, 8 and 0 as for OAG |
| `OA_DEBUG` | 14 | disable the MMIO trigger |
| | 13 | start-trigger scope control |
| | 12 | buffer size select: the size field of `OABUFFER` counts in units 8 times larger |
| | 8, 7 | disable the count qualifier of start trigger 2, 1 |
| | 6 | include the clock ratio in reports |
| | 5 | disable clock-ratio reports |
| | 1 | disable context-switch reports |
| `OASTATUS` | 6 | MMIO trigger queue full |
| | 2 | counter overflow |
| | 1 | buffer overflow |
| | 0 | report lost |
| Head, tail pointer | 31:6 | GGTT address of the next report to read (head) and of the end of written data (tail) |
| `OABUFFER` | 31:6 | GGTT address of the buffer |
| | 5:3 | size: log2(bytes) - 17 (128 KiB = 0 ... 16 MiB = 7); with `OA_DEBUG` bit 12, log2(bytes) - 20 (32 MiB = 5 ... 128 MiB = 7) |
| | 0 | memory select: 1 = GGTT (0 = per-process GTT) |
| Context control | 7:2 | timer period exponent e: one report every 2^(e+1) timestamp ticks |
| | 1 | timer (periodic sampling) enable |
| | 0 | counter resume |

Other registers the kernel touches: `SQCNT1` (`0x8718`) bit 30 performance-monitor enable and bit 29 "OA bytes per clock" reporting
(both set while a stream is open, on every part here); `OAM_COMPRESSION_T3_CONTROL` (`0x1C2E00`, media GT) bit 4 latency measurement
enable, set for OAM and OAM_SAG streams on version 30 and later and never cleared by the kernel; `RPM_CONFIG1` (`0xD04`) bit 9 NOA
enable, cleared when a stream closes on GT versions below 35; `SYS_MEM_LAT_MEASURE` (`0x145194`) bit 31, which a configuration may
not set on Crescent Island (workaround 14026779378). The per-context OA registers are `OAR_OACONTROL` (`0x2960`: bits 3:1 counter
select, 0 enable), `OAC_OACONTROL` (`0x15114`, same fields), and `OACTXCONTROL` at engine base + `0x360` (bit 0 counter resume).
The older `OA_TLB_INV_CR` (`0xCEEC`) invalidation after disabling is not used from version 20 on.

#### 13.2.2 Report formats

| Format | Counter select | Size (bytes) | Type | Counter size bit | B/C bit |
|---|---|---|---|---|---|
| `MPEC8u64_B8_C8` | 1 | 192 | OAM_MPEC | 0 | 0 |
| `MPEC8u32_B8_C8` | 2 | 128 | OAM_MPEC | 0 | 0 |
| `PEC64u64` | 1 | 576 | PEC | 1 | 0 |
| `PEC64u64_B8_C8` | 1 | 640 | PEC | 1 | 1 |
| `PEC64u32` | 1 | 320 | PEC | 0 | 0 |
| `PEC32u64_G1` | 5 | 320 | PEC | 1 | 0 |
| `PEC32u32_G1` | 5 | 192 | PEC | 0 | 0 |
| `PEC32u64_G2` | 6 | 320 | PEC | 1 | 0 |
| `PEC32u32_G2` | 6 | 192 | PEC | 0 | 0 |
| `PEC36u64_G1_32_G2_4` | 3 | 320 | PEC | 1 | 0 |
| `PEC36u64_G1_4_G2_32` | 4 | 320 | PEC | 1 | 0 |

These are all the formats the kernel registers for version 20 and later; every one has the 64-bit report header. The control value
is (counter select shifted to the unit's counter-select field) | (B/C bit << 9) | (counter size bit << 8). Mesa uses only
`PEC64u64` (its "576B_PEC64LL") for the render and compute sets, and its two media sets name the 128-byte `MPEC8u32_B8_C8` layout
("128B_MPEC8_NOA16").

Report layout with the 64-bit header (Mesa `src/intel/perf/intel_perf.c`, `intel_perf.h`):

| Bytes | Content |
|---|---|
| 0-3 | report id; bits 25:19 the reason the report was written (bit 25, reason bit 6, = written because of an MMIO trigger) |
| 8-15 | timestamp (64 bits), in ticks of the GT reference clock (7.3) |
| 16-19 | context id (`0xFFFFFFFF` = none) |
| 24-31 | GPU clock count (64 bits) |
| 32-543 | `PEC64u64`: counters 0 to 63, 64 bits each, counter n at byte 32 + 8n |
| 544-575 | not used by Mesa or igt (see 19.4) |

For the 128-byte media format, igt-gpu-tools places eight 32-bit media counters at byte 32, eight 32-bit B counters at byte 64 and
eight 32-bit C counters at byte 96; for the 192-byte format, eight 64-bit counters at byte 32, B (32-bit) at 96 and C (32-bit) at
128. Both reports start with the same 32-byte header (timestamp at byte 8, clock count at byte 24). The offsets are in igt's Meteor
Lake test table (`tests/intel/xe_oa.c`) and in its report accumulator (`lib/xe/xe_oa.c`), which its metric code generator
(`lib/xe/oa-configs/oa-metricset-codegen.py`) applies unchanged to Lunar Lake, Battlemage, Panther Lake and Crescent Island; igt's
Lunar Lake test table itself gives no offsets. igt also decodes the MERT unit's `128B_MERT_PEC8` reports with the 128-byte layout.
No Xe2 report has been checked on hardware (19.5). Mesa's `A n READ` in the media sets refers to media counter n.

The timestamp frequency is the reference clock of the GT on every part here (the shifted variant is a workaround of 12.55 to 12.60
only). A periodic exponent e (0 to 31) gives a period of 2^(e+1) / frequency seconds.

#### 13.2.3 Opening and running a stream

1. Choose the unit, the format (it must be one the unit accepts, 13.2.1), the buffer size (a power of two from 128 KiB to 128 MiB,
   default 16 MiB) and the metric configuration. Hold runtime power and all forcewake domains for the life of the stream, so the
   GT does not enter RC6.
2. Allocate the buffer in system memory, mapped in the GGTT (on Crescent Island the MERT OA buffer goes in local memory instead,
   workaround 14026633728). With sampling on an OAG unit, Xe2 and later fill the buffer only up to the largest multiple of the report
   size ("overrun mode": no report is split at the end), so the usable ring size is size - (size mod report size).
3. Write `OA_DEBUG` (masked): set bits 5 and 6, and on version 20 and later bits 13, 8 and 7 (needed for the PEC counters to count);
   clear bit 1 if reports are wanted, else set it; set bit 12 if the buffer is larger than 16 MiB, else clear it; clear bit 14 if
   reports are wanted, else set it.
4. Write the context control register: bit 0, plus bit 1 and the exponent in 7:2 for periodic sampling.
5. Set bits 30 and 29 of `SQCNT1`. For an OAM or OAM_SAG stream on version 30 and later, set bit 4 of `0x1C2E00`.
6. If the stream is bound to a render or compute context, program that context's counters (13.2.4).
7. Write the metric configuration: one batch of `MI_LOAD_REGISTER_IMM` commands (at most 126 registers each) with every register of
   the configuration in order, run on the stream's context if it has one, else on a kernel context of the unit's engine; wait for
   it to finish (or signal the caller's sync objects when it does).
8. Initialise the buffer: write 0 to `OASTATUS`; write the buffer's GGTT address to the head pointer; write `OABUFFER` (address,
   size field, bit 0); then write the same address to the tail pointer (the buffer register must be written after the head and
   before the tail for the overflow bit to work). Zero the whole buffer: the reader relies on the report id and timestamp being 0
   in reports not yet written.
9. Enable: read-modify-write the control register's used bits (all the fields of the table above) with the format value, the compute
   engine select, bit 0, and for OAG on version 20 and later bits 27:22.
10. Poll (Linux every 5 ms) or wait for the requested number of reports.

Reading:

1. Read the tail pointer and subtract the buffer address. A value outside the ring means the device stopped or was reset.
2. The tail advances in 64-byte steps, not in reports: subtract (tail - last known tail) mod report size, which is a report still
   being written.
3. Walk back from there one report at a time while the report's id and timestamp are both 0: those reports have not landed in
   memory yet. What remains between head and this tail is complete.
4. Copy each report out. After each one, clear its report id and timestamp (if the ring size is a multiple of the report size), or
   zero the whole report, wrapping at the end of the ring (otherwise).
5. Write the new head (buffer address + offset, bits 31:6) to the head pointer.
6. Read `OASTATUS`, clear only bits 6, 2, 1 and 0 (read-modify-write), and report them to the user.

Closing: clear the used bits of the control register and wait up to 50 ms for bit 0 to read 0; set `OA_DEBUG` bit 14 again; turn the
context counters off (13.2.4); on GT versions below 35 clear `RPM_CONFIG1` bit 9; clear `SQCNT1` bits 30 and 29. At driver load the
kernel writes 0 to the control register of every unit and sets `OA_DEBUG` bit 14.

#### 13.2.4 Per-context counters (OAR and OAC)

For a stream bound to a context, the kernel submits on that context a batch of `MI_LOAD_REGISTER_IMM` that sets, for a render
context: `OACTXCONTROL` = 1, `OAR_OACONTROL` = format value with bit 0, and `RING_CONTEXT_CONTROL` (engine base + `0x244`,
masked) bit 8 "OAC context enable"; for a compute context: first `OACONTROL` of OAG = the compute engine select alone (which lets the
context program `OAC_OACONTROL`), then `OACTXCONTROL` = 1, `OAC_OACONTROL` = format value with bit 0, and `RING_CONTEXT_CONTROL` bits
8 and 7 ("run alone"). Disabling writes the same registers with the enable bits cleared. Video contexts have no per-context
counters.

#### 13.2.5 Which registers a configuration may write

The kernel rejects a configuration with a register outside these ranges (version 20 and later):

| Range | Registers |
|---|---|
| `0xE458`, `0xE558`, `0xE658`, `0xE758`, `0xE45C`, `0xE55C`, `0xE65C` | EU flexible counter selectors (`EU_PERF_CNTL0` to `6`) |
| `0x5194` | system memory latency measurement, 3D |
| `0x8704` | local memory latency measurement |
| `0xB01C` | LNCF miscellaneous configuration 0 |
| `0xB1BC` | L3 bank latency measurement |
| `0xD0E0`-`0xD0F4` | VISA control |
| `0xE18C` | sampler mode |
| `0xE590` | TDL/LSC latency measurement |
| `0x13000`-`0x137FC` | PES (performance event select): 512 dwords, named from `PES_0_PESL0` to `PES_63_UPPER_PESL3` (64 selectors, four groups PESL0 to PESL3, a lower and an upper dword each; the order inside the range is not given, 19.4) |
| `0x145194` | system memory latency measurement (SoC); bit 31 refused on Crescent Island |
| `0x145340`-`0x14537C` | MERT PES 0 to 7 |
| `0x393200`-`0x39323C`, `0x394200`-`0x39423C`, `0x394A00`-`0x394A3C` | MPES 0 to 7 of OAM SAG, SCMI 0, SCMI 1 (lower and upper dword) |
| `0x2B2C`, `0xD900`-`0xD97C`, `0xDC00`-`0xDC48`, `0xDD00`-`0xDD48` | OAG start and report triggers, counter event controls, OAA (inherited ranges) |
| `0x393000`-`0x39307C` | OAM start and report triggers, counter event controls (inherited ranges) |

#### 13.2.6 MERT OA (Crescent Island)

Crescent Island has a second unit on the primary GT, MERT OA (unit type 3 in the interface), for the memory and fabric side; its
registers are in the third column of 13.2.1 and its event selectors are the MERT PES range above. Three device workarounds apply:
14026633728 (its buffer is placed in local memory), 14026746987 (only the 128-byte `MPEC8u32_B8_C8` format), 14026779378 (no
configuration may set `SYS_MEM_LAT_MEASURE` bit 31). The only public metric set for it is igt's `MertExtSet`
([Xe2Xe3.OaIgt.md](Xe2Xe3.OaIgt.md) 1.8): MERT PES 0-3 = `0x6400`-`0x6403` (upper dwords 0), counting host-to-device-memory and
system-memory reads and writes as media counters 0-3 of a 128-byte report.

### 13.3 EU stall sampling

Each Xe-core can record, at a fixed interval, the instruction pointer of its threads together with why they were stalled
(Linux `xe_eu_stall.c`, `regs/xe_eu_stall_regs.h`; record layouts also in Mesa `src/intel/perf/xe/intel_perf.c`). Supported on every
part of this family except in a virtual function. All registers are replicated per Xe-core (steered, 5.3); write them with
multicast and read them per Xe-core:

| Register | Offset | Fields |
|---|---|---|
| `EUSTALL_BASE` | `0xE520` | 31:6 GGTT address of the buffer (all Xe-cores' areas, back to back); 5:3 per-Xe-core size in units of 256 KiB; 1 sampling enable |
| `EUSTALL_BASE_UPPER` | `0xE524` | upper address bits (0: GGTT addresses are 32-bit) |
| `EUSTALL_REPORT` (masked) | `0xE528` | 15:2 write pointer in 64-byte lines, with one extra wrap bit; 1 overflow (data dropped) |
| `EUSTALL_REPORT1` (masked) | `0xE52C` | 15:2 read pointer, same encoding |
| `EUSTALL_CTRL` (masked) | `0xE53C` | 9:3 MOCS index (the uncached index x 2); 2:0 sampling rate multiplier m: one sample every 251 x m cycles (m = 1 to 7) |

Each Xe-core has its own area of 512 KiB (Linux's fixed size) at Xe-core number x 512 KiB; the buffer covers Xe-cores 0 to the
highest enabled one, and the areas of fused-off Xe-cores stay unused. The
pointers count 64-byte lines over twice the area size, so read and write pointer equal means empty and differ only in the wrap bit
means full.

Record (64 bytes on every part; the fields move on Xe3P):

| Field | Xe2, Xe3 bits | Xe3P bits |
|---|---|---|
| Instruction pointer | 28:0 | 60:0 |
| Stall counts, 8 bits each: thread dependency (TDR), other, control, pipe stall, send, distance/accumulator, scoreboard (SBID), sync, instruction fetch, active | 29 to 108, in that order | 61 to 140, in that order |
| Execution unit id | 111:109 | 143:141 |
| End flag | 112 | 144 |

Each count is the number of samples in which at least one thread waited for that reason; "active" counts samples with no thread
waiting.

Sequence:

1. Hold runtime power and render forcewake. On graphics 35.11 (workaround 14027054324): write 1 << 5 (enable request) to the
   software scratch register 0 (`0x4F000`) and poll until its bits 6:5 are both set (acknowledge), up to 10 ms.
2. For each Xe-core: read `EUSTALL_REPORT`. If bit 1 is set from a previous session, clear it: on version 20 and later by a masked
   write of 0 to bit 1 (PVC wrote 1). Copy the write pointer into `EUSTALL_REPORT1` (masked), so the area starts empty.
3. Write `EUSTALL_CTRL` = MOCS and rate; `EUSTALL_BASE_UPPER` = 0; `EUSTALL_BASE` = address | size code (2 for 512 KiB) | bit 1.
4. Poll (Linux every 5 ms): per Xe-core read the write pointer, note bit 1 (dropped data), and add up the bytes available. If
   `EUSTALL_BASE` reads 0, a GT or engine reset cleared the unit and the stream must be restarted.
5. To read: copy from the read offset up to the write offset (handling the wrap), advance the read pointer, write it to
   `EUSTALL_REPORT1`, and clear a pending overflow bit as in step 2.
6. To stop: write 0 to `EUSTALL_BASE`; on 35.11 write 1 << 6 (disable request) to scratch register 0 and poll bits 6:5 for 0.

The sampling rates are reported to user space as cycle counts (251, 502, ... 1757). The instruction pointer is in units of 8 bytes,
counted from the Instruction Base Address of `STATE_BASE_ADDRESS`: Mesa's `intel_monitor` tool (`src/intel/tools/intel_monitor_eustall.c`)
shifts the field left by 3 and matches the result against the byte offsets that `INTEL_DEBUG=shaders-lineno` prints for each
shader, which anv computes from the start of its shader heap, the address it programs as the Instruction Base Address
(`src/intel/vulkan/anv_shader.c`, `genX_cmd_buffer.c`). Neither Linux nor a document states it; only Mesa's tool relies on it (19.5).

## 14. Interrupts

### 14.1 Registers

| Register | Offset | Content |
|---|---|---|
| `DG1_MSTR_TILE_INTR` | 0x190008 | bit 31 master enable; bit t = tile t has a pending interrupt |
| `GFX_MSTR_IRQ` | 0x190010 | per tile: bit 31 master enable; bit 29 G-unit miscellaneous; bits 28:26 hardware error (correctable, non-fatal, fatal); bit 16 display; bit 13 SoC host-to-device memory interrupt; bit 12 I2C; bit 11 system controller; bit 10 CSC HECI interface 1 (Battlemage; interface n is bit 9 + n); bit 1, bit 0 GT interrupt words 1 and 0 pending |
| `GT_INTR_DW(n)` | 0x190018 + 4n | pending engine bits. Word 0: bit 0 rcs0, bits 7:4 ccs0 to ccs3, bit 15 bcs0 (bcs n is bit 15 - n for n up to 7), bit 23 bcs8, bit 24 media GuC, bit 25 GuC, bit 31 GSC. Word 1: bit n vcs n, bit 31 - n vecs n |
| `RENDER_COPY_INTR_ENABLE` | 0x190030 | bits 31:16 render engine interrupt enables, bits 15:0 copy engine enables |
| `VCS_VECS_INTR_ENABLE` | 0x190034 | bits 31:16 video decode, bits 15:0 video enhancement |
| `GUC_SG_INTR_ENABLE` | 0x190038 | bits 31:16 GuC, bits 15:0 media GuC (scatter-gather field on older parts) |
| `GPM_WGBOXPERF_INTR_ENABLE` | 0x19003C | power management and performance |
| `CRYPTO_RSVD_INTR_ENABLE` | 0x190040 | bits 31:16 content-protection (KCR) |
| `GUNIT_GSC_INTR_ENABLE` | 0x190044 | GSC |
| `CCS_RSVD_INTR_ENABLE` | 0x190048 | bits 31:16 compute engines |
| `INTR_IDENTITY_REG(n)` | 0x190060 + 4n | bit 31 valid; bits 25:20 instance; bits 18:16 class; bits 15:0 interrupt bits |
| `IIR_REG_SELECTOR(n)` | 0x190070 + 4n | write one bit of `GT_INTR_DW(n)` to select which source the identity register reports |
| `RCS0_RSVD_INTR_MASK` | 0x190090 | bits 31:16 rcs0 mask (1 = masked) |
| `BCS_RSVD_INTR_MASK` | 0x1900A0 | bits 31:16 bcs0 |
| `VCS0_VCS1_INTR_MASK`, `VCS2_VCS3`, `VCS4_VCS5`, `VCS6_VCS7` | 0x1900A8, 0x1900AC, 0x1900B0, 0x1900B4 | bits 31:16 the even engine, bits 15:0 the odd one |
| `VECS0_VECS1_INTR_MASK`, `VECS2_VECS3` | 0x1900D0, 0x1900D4 | same pairing |
| `HECI2_RSVD_INTR_MASK` | 0x1900E4 | GSC HECI2 |
| `GUC_SG_INTR_MASK` | 0x1900E8 | bits 31:16 GuC, bits 15:0 media GuC |
| `GPM_WGBOXPERF_INTR_MASK` | 0x1900EC | |
| `CRYPTO_RSVD_INTR_MASK` | 0x1900F0 | |
| `GUNIT_GSC_INTR_MASK` | 0x1900F4 | |
| `CCS0_CCS1_INTR_MASK`, `CCS2_CCS3` | 0x190100, 0x190104 | pairs as for VCS |
| `XEHPC_BCS1_BCS2_INTR_MASK`, `BCS3_BCS4`, `BCS5_BCS6`, `BCS7_BCS8` | 0x190110, 0x190114, 0x190118, 0x19011C | pairs |
| PCU interrupt block | 0x444E0 | same layout as the block below; only ever masked and disabled by the driver |
| G-unit miscellaneous block | 0x444F0 | mask at +4, identity (write 1 to clear) at +8, enable at +0xC; bit 27 = GSE (ACPI opregion event) |

Per-engine interrupt bits (the 16-bit fields above and the identity register's low word): bit 0 user interrupt
(`MI_USER_INTERRUPT`), bit 2 compute walker, bit 3 command-streamer error, bit 4 flush complete, bit 8 context switch, bit 11
semaphore wait. GuC: bit 15 = GuC-to-host message. GSC: bit 5 = "ER complete". KCR: bit 1 session terminated, bit 2 application
terminated on firmware request, bit 3 session reset complete.

### 14.2 Reset and install

1. Write 0 to `DG1_MSTR_TILE_INTR` (master off; if it then reads non-zero, write that value back). Then write 0 to every enable
   register of 14.1
   (`RENDER_COPY`, `VCS_VECS`, `CCS_RSVD`, `GPM_WGBOXPERF`, `GUC_SG`) and `0xFFFFFFFF` to every mask register whose engines
   exist (Linux always writes the rcs0, bcs0, VCS0_VCS1, VCS2_VCS3 and VECS0_VECS1 masks). The GSC and content-protection
   registers (`GUNIT_GSC_INTR_ENABLE` = 0, `GUNIT_GSC_INTR_MASK`, `HECI2_RSVD_INTR_MASK`, `CRYPTO_RSVD_INTR_ENABLE` = 0,
   `CRYPTO_RSVD_INTR_MASK` = all ones) are reset only when the media GT has a GSC ("other" class) engine.
2. Mask and disable the PCU and G-unit miscellaneous blocks: mask = all ones, read it back, enable = 0, then write all ones to
   the identity register twice, reading it after each write.
3. Write `0xFFFFFFFF` to `GFX_MSTR_IRQ` to acknowledge anything pending.
4. Register the handler with the OS.
5. Post-install: unmask and enable bit 27 (GSE) in the G-unit miscellaneous block; enable the display interrupts; write bit 31 to
   `DG1_MSTR_TILE_INTR`.

### 14.3 Enabling engine interrupts

With GuC submission the only engine interrupts needed are bit 0 (user interrupt) and bit 4 (flush complete); on 35.11 without MSI-X
also bit 2 (compute walker) for render and compute engines. Call that set E.

Primary GT:

- `RENDER_COPY_INTR_ENABLE` = E << 16 | E.
- If compute engines exist: `CCS_RSVD_INTR_ENABLE` = E << 16.
- `RCS0_RSVD_INTR_MASK` = ~(E << 16); `BCS_RSVD_INTR_MASK` = ~(E << 16).
- For each existing pair of extra copy engines and of compute engines: the pair's mask register = ~(E << 16 | E).

Media GT:

- `VCS_VECS_INTR_ENABLE` = E << 16 | E.
- For each existing pair of video decode and video enhancement engines: the pair's mask register = ~(E << 16 | E).
- If the GSC engine exists: let G = E | bit 5 ("ER complete") and H = bit 14 (the HECI interface-1 interrupt; interface n is bit
  15 - n). Write `GUNIT_GSC_INTR_ENABLE` = G | H, `GUNIT_GSC_INTR_MASK` = ~G, `HECI2_RSVD_INTR_MASK` = ~(H << 16).
  (The older discrete parts DG1 and DG2, whose GSC is reached through a HECI interface "GSCFI" instead of an engine, write
  G = H only to the first two registers; none of the Xe2/Xe3 platforms has that. Battlemage's CSC HECI interrupt is not routed
  through these registers at all: it arrives as `GFX_MSTR_IRQ` bit 10, see 14.4.)
- If protected content is supported: `CRYPTO_RSVD_INTR_ENABLE` = K << 16 and `CRYPTO_RSVD_INTR_MASK` = ~(K << 16), with K = KCR
  bits 1, 2 and 3.

GuC interrupts: `GUC_SG_INTR_ENABLE` = bit 15 in the upper half (bit 31), and clear the GT's own field in `GUC_SG_INTR_MASK`: the
primary GuC's bit 15 in the upper half, the media GuC's bit 15 in the lower half (the register is shared, so read-modify-write).

### 14.4 Handling

1. Write 0 to `DG1_MSTR_TILE_INTR` (disables the master). Read it; if 0, nothing is pending: write bit 31 back and return.
   Write the value read back to it to acknowledge.
2. For each tile bit set: read `GFX_MSTR_IRQ`. A value of `0xFFFFFFFF` means the device is gone (ignore). Write the value back to
   acknowledge.
3. For each GT interrupt word n whose bit is set in the tile's value: read `GT_INTR_DW(n)`. For every set bit b: write `1 << b` to
   `IIR_REG_SELECTOR(n)`; poll `INTR_IDENTITY_REG(n)` until bit 31 is set (about 100 microseconds at most); write the value back to
   the identity register to acknowledge; keep it. Then write the `GT_INTR_DW(n)` value back to clear it.
4. Dispatch each identity: class (bits 18:16) and instance (bits 25:20) select the engine; class 4 "other" selects by instance:
   0 = GuC of the primary GT, 16 = GuC of the media GT, 3 = GSC HECI2 (the GSC proxy, media GT), 4 = KCR, 6 = the GSC engine
   (class 4 instance 6 is an ordinary engine of the media GT, so it is dispatched like any engine; only DG1/DG2 reuse this
   instance for their HECI GSCFI interrupt). The class/instance pair picks the media GT for video, video-enhancement, media-GuC,
   GSC and HECI2 sources and the primary GT otherwise. The low 16 bits say what happened. A user interrupt means "re-check the
   sequence numbers of this engine's contexts"; a GuC-to-host interrupt means "read the GuC's message buffer".
5. Then handle the hardware errors (bits 28:26) of this tile. On tile 0 only, in this order: the CSC HECI interrupt (Battlemage,
   `GFX_MSTR_IRQ` bit 10, forwarded to the HECI/MEI driver), the display, I2C, the system controller, MERT, and G-unit
   miscellaneous (read its identity register, write it back).
6. Write bit 31 to `DG1_MSTR_TILE_INTR` to re-enable.

**MSI-X and memory-based interrupts.** With MSI-X (and always for virtual functions) the engine interrupt state is not in the
registers above: each context image carries commands that point the engine at an interrupt-enable byte array, a status report
page and a source report page, and at an MSI-X vector (`CS_INT_VEC` = vector << 16 | vector), see 10.3; `GFX_MODE` bit 13 turns
this on. The handler for a vector then scans the source page (one byte per engine and for the GuC) and the status bytes; the
layout is in 14.6.

### 14.5 Hardware error reporting

Hardware errors reach the driver in one of two ways. On discrete parts without a system controller (Battlemage, and the earlier
Ponte Vecchio whose trees are given here because the registers are shared) they raise `GFX_MSTR_IRQ` bits and are read from a tree
of status registers in the SG unit (`xe_hw_error.c`, `regs/xe_hw_error_regs.h`). On Crescent Island they are collected by the
system controller and fetched through its mailbox (14.5.6); a hardware-error interrupt there is a routing fault, which the driver
only logs. Integrated parts (Lunar Lake, Panther Lake, Wildcat Lake, Nova Lake) take no part: the driver ignores these interrupts
on them. Virtual functions do not handle hardware errors.

#### 14.5.1 Severity and the top-level register

| Severity | `GFX_MSTR_IRQ` bit | `DEV_ERR_STAT` | Counter node it feeds (14.5.5) |
|---|---|---|---|
| correctable | 26 | `0x10017C` | correctable |
| non-fatal | 27 | `0x100178` | uncorrectable |
| fatal | 28 | `0x100174` | uncorrectable |

`DEV_ERR_STAT` bits: 0 GT error (component "core compute"), 16 SoC error (component "SoC internal"), 17 CSC error. Other bits are
not named by any source.

For each severity whose master bit is set (the interrupt handler, 14.4, calls this with the master value it read):

1. Read `DEV_ERR_STAT` of that severity. If it is 0, log "register blank" and stop (nothing to clear).
2. If bit 17 (CSC) is set, run 14.5.2 and go to step 5 without looking at the other bits: the device cannot be recovered without a
   firmware flash.
3. For bit 0 run the GT tree (14.5.3); for bit 16 the SoC tree (14.5.4). Both count into the RAS counters.
4. Other set bits, and bits 0 and 16 on a part without RAS counters (Battlemage), are not examined further; step 5 clears them.
5. Write the value read back to `DEV_ERR_STAT` (write 1 to clear).

All of this runs under the interrupt lock.

#### 14.5.2 CSC errors (Battlemage)

The CSC (the GSC of the card, HECI 1 at `0x373000`) reports its own failures:

| Register | Offset | Content |
|---|---|---|
| `HEC_UNCORR_ERR_STATUS` | HECI base + `0x118` (`0x373118`) | bit 6 = an error reported by the firmware; other bits not named |
| `HEC_UNCORR_FW_ERR_DW0` | HECI base + `0x124` (`0x373124`) | firmware error bits: 0 fatal, 1 CSE disabled, 2 flash descriptor corruption, 3 data corruption |

1. Read `HEC_UNCORR_ERR_STATUS`. If it is 0, log and stop.
2. If bit 6 is set, read `HEC_UNCORR_FW_ERR_DW0`; for each of its bits 0-3 that is set, log it and schedule the change to runtime
   survivability mode (the survivability section of 15, which reads the boot-status words and wedges the device).
3. Write the status value back to clear it.

#### 14.5.3 GT error tree (Ponte Vecchio layout)

The Linux driver walks this tree only on Ponte Vecchio; on Battlemage the GT bit of `DEV_ERR_STAT` is only cleared and the
registers below are not read. Whether Battlemage implements them at the same offsets is not stated by any source (19.5).

| Register | Correctable | Non-fatal | Fatal |
|---|---|---|---|
| `ERR_STAT_GT` | `0x100160` | `0x100164` | `0x100168` |
| `ERR_STAT_GT_VECTOR` n | `0x1002A0` + 4n (n = 0-3) | not read | `0x100260` + 4n (n = 0-7) |

Named `ERR_STAT_GT` bits: correctable: 15 EU register file, 14 EU instruction cache, 13 shared local memory, 1 GuC; fatal: 15 EU
register file, 13 shared local memory, 6 GuC, 3 FPU.

Vector meaning (one bit per unit instance; the count of set bits is the number of errors):

| Vector | Unit |
|---|---|
| 0, 1 | Xe-core (subslice) |
| 2, 3 | L3 bank |
| 4, 5 | not named |
| 6 | TLB |
| 7 | L3 fabric |

Sequence:

1. Non-fatal: add 1 to the core-compute counter of the uncorrectable node and stop; no register is read.
2. For each vector of the severity: read it; skip it if 0; add its number of set bits to the core-compute counter.
3. On a non-zero vector 0 or 1, unless an earlier read already returned a non-zero value: read `ERR_STAT_GT` of the severity, add 1 for every set bit that is one of the named
   bits of that severity, and write the value back if non-zero.
4. Write each non-zero vector back to clear it.

#### 14.5.4 SoC error tree (Ponte Vecchio layout)

The SoC has two integrated error handlers (IEH): the master at `0x282000` and the slave at `0x283000` (both in the SoC block at
`0x280000`). Each has, at its base:

| Register | Offset | Content |
|---|---|---|
| Global error status, correctable | + `0x200` | per-source bits (below) |
| Global error status, non-fatal | + `0x210` | |
| Global error status, fatal | + `0x220` | |
| `GSYSEVTCTL` | + `0x264` | system-event enable, one bit per severity (0 correctable, 1 non-fatal, 2 fatal) |
| Local uncorrectable status (`LERRUNCSTS`) | + `0x280` | used for non-fatal and fatal |
| Local correctable status (`LERRCORSTS`) | + `0x294` | |

Global status bits of the master: 0 = its local status has errors, 1 = the slave IEH has errors, 2-9 HBM stack 0 channels 0-7,
10-17 HBM stack 1 channels 0-7; the rest not named. Slave: 0 = its local status has errors, 1-8 HBM stack 2 channels 0-7, 9-16
HBM stack 3 channels 0-7, 18 "ANR MDFI"; the rest not named.

Local fatal bits, master: 0 malformed IOSF PCIe AER, 1 malformed IOSF PCIe ERR, 2 unsupported-request response, 3 SERR from the SPI
controller, 4 base-die MDFI tile-to-tile, 6 base-die MDFI tile-to-chip, 8 CSC PSF command parity, 9 CSC PSF unexpected completion,
10 CSC PSF unsupported request, 11 PCIe PSF command parity, 12 PCIe PSF unexpected completion, 13 PCIe PSF unsupported request,
20 malformed MCA packet (HBM or power unit). Local non-fatal bits, master: 4, 6, 8, 9 as above and 10 PCIe PSF command parity
(the meaning of bit 10 differs from the fatal register). Local fatal bits, slave: 0 malformed PCIe AER, 1 malformed PCIe ERR, 2
unsupported request in the IEH, 3 from SERR sources, 20 malformed MCA packet.

Sequence for severity s:

1. Mask the severity: write the complement of bit s to `GSYSEVTCTL` of the master and of the slave.
2. Correctable: write `0xFFFFFFFF` to the master's and slave's global and local correctable status registers (no counting) and go
   to step 6.
3. Read the master's global status. If bit 1 is set, handle the slave: read its global status; if its bit 0 is set, read its local
   uncorrectable status, count each named bit (fatal only), and write it back; then count each named global bit and write the
   global status back.
4. If the master's bit 0 is set, read its local status, count each named bit of the matching (fatal or non-fatal) table, and write
   it back.
5. Count each named bit of the master's global status and write it back.
6. Unmask: write 7 to both `GSYSEVTCTL` registers.

"Count" adds 1 to the SoC-internal counter of the severity's node; bits without a name are ignored.

At driver load, before it resets and installs the interrupt handler (discrete parts only, not in a virtual function), the driver reads
`GFX_MSTR_IRQ` of each tile, runs the steps above for the errors latched before the driver started, and writes the master value
back.

#### 14.5.5 RAS counters for user space (DRM RAS netlink)

Ponte Vecchio and Crescent Island (not Battlemage, not a virtual function) publish error counters through the generic DRM RAS
netlink family (Linux `drivers/gpu/drm/drm_ras.c`, `Documentation/netlink/specs/drm_ras.yaml`, `include/uapi/drm/drm_ras.h`;
the Xe names in `include/uapi/drm/xe_drm.h`).

Generic netlink family `drm-ras`, multicast group `error-report`:

| Command | Number | Use | Needs admin |
|---|---|---|---|
| list-nodes | 1 | dump: one reply per node | yes |
| get-error-counter | 2 | do (one counter by node id and error id) or dump (every counter of a node) | yes |
| clear-error-counter | 3 | do | yes |
| error-event | 4 | sent to the multicast group | (event) |
| get-error-threshold | 5 | do | yes |
| set-error-threshold | 6 | do | yes |

Attributes. Node: 1 node-id (u32), 2 device-name (string), 3 node-name (string), 4 node-type (u32; 1 = error counter). Counter: 1
node-id, 2 error-id (u32), 3 error-name (string), 4 error-value (u32), 5 error-threshold (u32). Event: 1 device-name, 2 node-id,
3 node-name, 4 error-id, 5 error-name, 6 error-value.

Xe registers two nodes per device, named after the PCI address (`dddd:bb:ss.f`):

| Node id | Node name | Errors (error id: name) |
|---|---|---|
| 0 | `correctable-errors` | 1 `core-compute`, 2 `soc-internal`, 3 `device-memory`, 4 `pcie`, 5 `fabric` |
| 1 | `uncorrectable-errors` | the same five |

On Ponte Vecchio the counters are the driver's own (14.5.3, 14.5.4) and clearing sets them to 0. On Crescent Island every query,
clear and threshold operation becomes a system-controller command (get counter 0x03, clear counter 0x04, get threshold 0x05, set
threshold 0x06, payloads in [GuCHuC.GscServices.md](GuCHuC.GscServices.md) 4.4) with the severity and component translated:

| Netlink | Controller |
|---|---|
| severity 0 correctable | 1 |
| severity 1 uncorrectable | 2 |
| component 1 core compute | 2 |
| component 2 SoC internal | 6 |
| component 3 device memory | 1 |
| component 4 PCIe | 4 |
| component 5 fabric | 5 |

Thresholds exist only for the correctable node. Controller statuses map to errors: 1 invalid argument, 2 not supported, 3 timed
out, 4 I/O error, 5 no space, other values a protocol error. A reply of the wrong length is an I/O error.

When the controller raises "counter threshold crossed" (event type 1 of "get pending event", GscServices 4.3), the driver takes the
list of up to 16 error classes, drops those whose severity is not 1-3 or component not 1-6, and for the first class of each
component reads the counter again and sends one `error-event` with the translated ids and the value.

#### 14.5.6 Crescent Island: the system-controller path

1. At the end of probe, and again when the PCIe error handler (below) reaches the "MMIO enabled" step, the driver asks the
   controller for the pending SoC errors ("get SoC error" 0x01) and applies the recovery policy of
   [GuCHuC.GscServices.md](GuCHuC.GscServices.md) 4.4: global uncorrectable core-compute errors need a reset; a CSC firmware error
   turns on runtime survivability and disconnects the device; an IEH power-unit error wedges the device until a cold reset and
   disconnects it; poison and data-parity memory errors are logged and count as recovered; double-bit ECC and anything else need a
   reset.
2. The engines report a local uncorrectable error (an error confined to one context) to the GuC; with GuC submission version
   1.18.0 or later and the GT flag "uncorrectable error reporting" (Xe3P LPG, Xe3P XPC, Xe3P HPM media), the driver opts in with
   KLV `0x4004` (no value), and the GuC then sends G2H `0x6005` with one dword, the GuC id of the context (`0xFFFFFFFF` = unknown,
   only logged). The driver treats it as an engine reset of that context. This step is not limited to Crescent Island: it applies
   to every GT with those IP versions. On Crescent Island the driver logs it only at debug level, because the hardware cannot tell
   a GT translation fault from a real RAS error there.
3. Upstream-port AER: the card's PCIe switch upstream port is two bridges above the GPU function. If it has an AER capability, the
   driver clears a pending "uncorrectable internal error" (bit 22) in its uncorrectable status, makes that error non-fatal in the
   severity register, unmasks it in the mask register, and saves the port's state, so internal errors arrive as non-fatal AER
   events that reach the handler below.
4. PCIe error handlers (`xe_pci_error.c`; registered on every part, used here through AER):

   | Step | Action |
   |---|---|
   | error detected | permanent failure, boot survivability or an already wedged device: disconnect. Normal state: "can recover". Frozen: prepare for reset (mark wedged, declare every GT wedged, disable the PCI device) and ask for a reset |
   | MMIO enabled | run step 1. If the wedge mode is "on any hang, no reset", wedge with no recovery and disconnect. Otherwise recovered → recovered, reset → prepare for reset and ask for a reset, disconnect → disconnect |
   | slot reset | restore the PCI state, enable the device, remove and probe the driver again, and leave the new instance marked wedged until resume |
   | resume | clear the wedged mark |

5. `gpu_health` (sysfs, read and write): reading sends "get health" 0x0B and prints `ok`, `warning` or `critical`; writing one of
   those words sends "set health" 0x0C. Only on parts with a system controller.
6. Device-memory page offlining: a corrupted VRAM address (page aligned) is reserved in the VRAM allocator so it is never handed out
   again; an address in the stolen GSM area cannot be reserved and asks for a secondary bus reset; an address outside VRAM is
   ignored. A configfs switch per device (`disable_vram_page_offline`, read on Crescent Island only) turns this off. In the Linux
   driver only a debugfs fault-injection file calls it; the RAS path logs double-bit ECC addresses and resets instead (19.3).

### 14.6 Memory-based interrupt pages

Used with MSI-X and by virtual functions. The driver allocates, per tile, uncached system memory mapped in the GGTT: one 4 KiB
page without MSI-X, or one page per engine instance number (highest instance + 1 pages) with MSI-X. Each page holds three areas:

| Offset in the page | Area | Content |
|---|---|---|
| 0x000 to 0x3FF | interrupt status report | 64 slots of 16 bytes. Slot s belongs to interrupt source s; byte b of a slot is 0xFF when bit b of that source's 16-bit interrupt vector (14.1) has fired. Must be 4 KiB aligned |
| 0x400 to 0x43F | interrupt source report | 64 bytes; byte s is 0xFF when source s has something pending. Must be 64-byte aligned |
| 0x440 | interrupt enable mask (page 0 only) | one dword loaded into the engine's `RING_IMR`: bit 0 (user interrupt) while interrupts are enabled, 0 while they are disabled |

The source number s is the bit position of the unit in the GT interrupt words: bit n of `GT_INTR_DW(0)` is source n and bit n of
`GT_INTR_DW(1)` is source 32 + n (rcs0 = 0, ccs n = 4 + n, bcs n = 15 - n, bcs8 = 23, media GuC = 24, GuC = 25, vcs n = 32 + n,
vecs n = 63 - n). With MSI-X every engine reports as instance 0 of its class (so the source is that of rcs0, bcs0, ccs0, vcs0 or
vecs0), and engines are told apart by giving instance i the pointers of page i; engines of different classes with the same
instance number share a page.

Programming, in each context image (10.3):

- dwords 0x50 to 0x52: `MI_LOAD_REGISTER_MEM` (GGTT, engine-relative) of `RING_IMR` (base + 0xA8) from the enable-mask address;
- dword 0x55: `MI_LOAD_REGISTER_IMM` (engine-relative, force posted) of 2 registers, or 3 with MSI-X: `RING_INT_STATUS_RPT_PTR`
  (base + 0xAC) = GGTT address of the status area of the engine's page, `RING_INT_SRC_RPT_PTR` (base + 0xA4) = GGTT address of
  the source area, and with MSI-X `CS_INT_VEC` (base + 0x1B8) = vector << 16 | vector.

The GuC is given its two addresses through its self-configuration key-value interface ([GuCHuC.md](GuCHuC.md)): key 0x0901 =
address of its byte in the source area of page 0 (0x400 + 25, or 0x400 + 24 for the media GuC), key 0x0900 = address of its
status slot (16 x 25 or 16 x 24), each a 64-bit value.

MSI-X vectors: vector 0 is the GuC-to-host interrupt of every GuC, vector 1 is the default vector for engine contexts, and the
remaining vectors may be assigned to individual exec queues.

Handling a vector: for each engine, read its source byte; if non-zero write 0 to it and treat the engine's user interrupt as
fired (the status byte for bit 0 need not be consulted, since the user interrupt is the only one enabled). For each GuC do the
same with its source byte, handle a GuC-to-host event, and additionally test the status byte of its software interrupt 0 and
clear it after handling. A byte value other than 0x00 or 0xFF is unexpected.

### 14.7 SoC remapper, PMT telemetry, device UID and MERT errors

**SoC remapper.** Two windows in the SoC block (`0x280000`) are redirected to SoC agents by `SG_REMAP_INDEX1` (`0x280008`): bits
31:24 select the agent seen through the telemetry window, bits 23:16 the agent seen through the system-controller window. Each
field is changed by read-modify-write under one lock, because the two users share the register. Battlemage has only the telemetry
field; Crescent Island has both (feature table in 1.4). The system controller uses index 3 and writes 0 when the driver unloads
([GuCHuC.GscServices.md](GuCHuC.GscServices.md) 4.1). No Linux code uses the telemetry field on Crescent Island (19.3).

**Battlemage PMT telemetry** (`xe_vsec.c`, `regs/xe_pmt.h`; read by the Intel PMT class driver through `intel_vsec`, which the xe
driver feeds with two capability headers instead of a PCI VSEC capability):

| Header | Revision | Length | Entries | Entry size (dwords) | BAR | Discovery offset |
|---|---|---|---|---|---|---|
| telemetry (VSEC id 2) | 1 | `0x10` | 2 | 4 | 0 | `0x35B000` |
| crash log (VSEC id 4) | 1 | `0x10` | 2 | 6 | 0 | `0x35B060` |

The power unit's telemetry GUID is the dword at `0x35B004`. A GUID decodes as: bits 3:0 iteration, 7:4 segment, 11:8 SoC SKU,
27:12 device (must be `0xE2F8` on Battlemage, which is not a PCI id), 29:28 capability (0 crash log, 1 telemetry, 2 watcher), 31:30
record (0 power unit, 1 OOBMSM 0, 2 OOBMSM 1). The data window is at `0x360000`; the remapper index and the offset in the window
follow from the GUID:

| Record and capability | Remapper index | Offset in the window |
|---|---|---|
| power unit, telemetry | 0 | `0x200` |
| power unit, watcher | 0 | `0x14A0` |
| OOBMSM 0, watcher | 1 | `0x18D8` |
| OOBMSM 0, telemetry | 1 | 0 |
| OOBMSM 1, telemetry | 1 | `0x1000` |
| OOBMSM 1, watcher | 1 | 0 |
| power unit, crash log | 2 | 0 |
| any other record, crash log | 4 | 0 |

To read: take the PMT lock; refuse if the device is runtime suspended (no data); write the index into bits 31:24 of `0x280008`;
copy from `0x360000` + offset + the caller's offset. Offsets in the power unit's telemetry record used by the driver: `0x30` energy
(bits 31:0 package, 63:32 card; the hwmon energy inputs), `0xA0` power unit firmware version, `0x4B0` G7 residency, `0x4D0` ModS
residency, `0x530` G2, `0x538` G6, `0x540` G8, `0x548` G10, `0x570` PCIe link L0, `0x578` L1, `0x580` L1.2 residency (64-bit
counters, unit not given).

**Device UID** (Crescent Island, not a virtual function): `CRI_DEVICE_UID` at `0x102008` is a 64-bit identifier of the SoC. Read it
once at probe as two dwords (low at `0x102008`, high at `0x10200C`): read high, then low and high again, and repeat (at most 5
times) until the high dword is the same twice. Linux shows it in the admin-only sysfs file `device_uid` as `0x` and 16 hex digits.

**MERT errors and LMTT invalidation** (Crescent Island, `xe_mert.c`, `regs/xe_mert_regs.h`). The MERT is the unit that translates
virtual-function accesses to local memory (its LMTT setup, `MERT_LMEM_CFG` `0x1448B0`, is in [GuCHuC.SrIov.md](GuCHuC.SrIov.md)).
It interrupts through `GFX_MSTR_IRQ` bit 13 of the root tile.

| Register | Offset | Fields |
|---|---|---|
| `MERT_TLB_CT_INTR_ERR_ID_PORT` | `0x145190` | 16:9 VF number; 5:0 error code: 0 none, 1 access to an unmapped GGTT entry, 5 LMTT fault, others not named |
| `MERT_TLB_INV_DESC_A` | `0x14CF7C` | bit 0: write 1 to start an LMTT invalidation; reads 1 until it is done |

Interrupt (bit 13):

1. Read the error register. If non-zero, write 0. Code 0: nothing. Code 5: log at debug level (a VF touched memory it does not
   own). Code 1 or any other: wedge the device with "rebind and bus reset" as the recovery.
2. If an invalidation is outstanding and bit 0 of `MERT_TLB_INV_DESC_A` reads 0, mark it finished and wake the waiters.

Invalidation (after the LMTT changes): if none is outstanding, mark one outstanding and write 1 to `MERT_TLB_INV_DESC_A`; then wait
up to 250 ms for the interrupt to finish it (time-out error otherwise). Several callers share one outstanding invalidation.

## 15. Power, clocks, thermal, reset

### 15.1 Frequency

Frequency is managed by the GuC ("SLPC", see [GuCHuC.md](GuCHuC.md)): the driver sets minimum and maximum limits and hints, and
the GuC requests operating points from pcode. Frequencies in registers are ratios in units of 50/3 MHz: MHz = round(ratio x 50 /
3).

| Value | Primary GT | Media GT |
|---|---|---|
| RP0 (maximum) and RPn (minimum) capability | `MTL_RP_STATE_CAP` 0x138000: bits 8:0 RP0, bits 24:16 RPn | `MTL_MEDIAP_STATE_CAP` 0x138020, same fields |
| RPe (efficient frequency) | 0x13800C bits 8:0 | 0x13802C bits 8:0 |
| RPa (achievable frequency) | 0x138008 bits 8:0 | 0x138028 bits 8:0 |
| Actual frequency | `MTL_MIRROR_TARGET_WP1` 0xC60 bits 8:0 (the GT's own copy; bits 12:9 are the C-state) | 0x380C60 |

Start-up: read the capabilities; send the ring-frequency table to pcode for each ratio between RPn/50 and RP0/50 (6.5, commands
0x08/0x09); start SLPC; clamp its limits so that maximum <= RP0 and minimum <= RP0. Platform rules:

- Battlemage and Crescent Island primary GT, and any GT with device workaround 14022085890 (Battlemage G21): raise the minimum
  frequency to at least 1200 MHz.
- With workaround 22019338487 active, during the restore of GGTT contents cap the frequencies: minimum = min(RPe, cap), maximum =
  min(RP0, cap), with cap = 800 MHz on the media GT and 2133 MHz on the primary GT; restore the previous limits afterwards.
- Flush cap of 9.7: 2600 MHz around the TD flush only, when workaround 22019338487 applies and RP0 is above 2600 MHz.

### 15.2 Idle states and power gating

**RC6.** Normally the GuC controls render C6: send the GuC action "set up power-conservation RC" (0x3004) with mode 1 (firmware
control) after the GuC is running. To take control back (before reset, suspend or unload): send it with mode 0, then write 0 to
`RC_CONTROL` (0xA090) and 0 to `RC_STATE` (0xA094) with the GT forcewake held. If the GuC's power control is not used, enable C6
by hand: write 0x3B9ACA to the RC idle hysteresis register (0xA0AC) and bits 31, 28 and 18 to `RC_CONTROL`.

The current state is `GT_CORE_STATUS` (0x138060) bits 2:0: 0 = C0, 3 = C6. Residency counters: `GT_GFX_RC6` (0x138108) for the
primary GT and `MTL_MEDIA_MC6` (0x138048) for the media GT, in units of 1.28 microseconds.

**Power gating.** After the firmware is up, write `POWERGATE_ENABLE` (0xA210 on each GT):

| Bit | Enable when |
|---|---|
| 0 render power gate | primary GT |
| 1 media power gate | the GT has any video engine |
| 3 + 2n HCP power gate of vcs n, 4 + 2n MFX/VDEnc power gate of vcs n | vcs n exists |

Workaround 14020316580 (media 13.01): leave the HCP and MFX/VDEnc bits of vcs0 and vcs2 clear. When GuC power control is not
used, first write 25 (units of 1.28 microseconds) to the media and render idle-hysteresis registers (0xA0C4, 0xA0C8). Write 0 to
`POWERGATE_ENABLE` before a GT reset or suspend. `POWERGATE_DOMAIN_STATUS` (0xA2A0) shows which wells are awake (bit 1 render,
bits 0, 2, 3, 4 media slices 0 to 3, bit 8 GSC).

### 15.3 Suspend and resume

System suspend:

1. Stop protected-content sessions; wait for any late-binding firmware push to finish.
2. Tell each GT to prepare (stop accepting new work, quiesce the scheduler).
3. Suspend the display.
4. Evict every buffer from local memory to system memory (discrete), including pinned kernel buffers such as context images and
   the GGTT contents.
5. For each GT: under full forcewake, stop the GuC (which disables GuC-controlled RC6), disable power gating; do the TD/L2 flush
   of 9.7 on discrete parts.
6. Disable interrupts; late display suspend; suspend the I2C controller.

Resume:

1. Discrete: wait for pcode to be ready again (6.5, with the 180 s limit).
2. Re-apply tile-level workarounds; write 0 to `RC_CONTROL` and `RC_STATE` on each GT (C6 off until the GuC is back).
3. Early display resume; restore the kernel's pinned buffers (page tables, GGTT entries, context images) from their copies.
4. Resume I2C and the system controller; re-install interrupts.
5. For each GT: the restart sequence of 7.2 (as after a reset), then restart the scheduler.
6. Resume the display; restore the remaining buffers; restart protected content; push the late-binding firmware again.

Runtime suspend follows the same shape. If the device may enter D3cold (the platform supports it and the amount of local memory
in use is below a configurable threshold), everything is evicted and the full suspend path is used, and the resume path includes
steps 1 to 3; otherwise a lighter path keeps memory contents and only stops the GuC and interrupts. Mappings of local memory in
user processes are revoked on runtime suspend and re-faulted afterwards.

### 15.4 GT reset and hang recovery

Hangs are detected by the GuC (engine reset on a context that does not preempt within its preemption time-out, reported to the
driver, which bans the context) and by the driver's job time-out (5 s by default). A per-engine reset is performed by the GuC. A
full GT reset is the fallback:

1. Stop the scheduler and the GuC communication; mark outstanding TLB invalidations done.
2. Under full forcewake: disable power gating and GuC RC6.
3. Write bit 0 (`GRDOM_FULL`) to `GDRST` (0x941C); poll until it clears, 5 ms time-out.
4. Run the restart sequence (7.2, last paragraph).
5. Resubmit or cancel the jobs that were pending; banned contexts' jobs complete with an error.

If a reset fails, the device is declared wedged: all submissions fail until the driver is reloaded or the device is recovered by a
bus reset.

### 15.5 Function-level reset through the driver

Used at driver unload (and optionally at load) to return the device to its power-on state:

1. Skip if `GU_CNTL_PROTECTED` (0x10100C) bit 31 is set (the firmware forbids it).
2. Poll `GU_CNTL` (0x101010) until bit 31 is clear, up to 3 s (a previous reset may still be running).
3. Write bit 31 to `GU_DEBUG` (0x101018) to clear the completion status.
4. Set bit 31 of `GU_CNTL` (read-modify-write): this triggers the reset.
5. Poll `GU_CNTL` until bit 31 clears, up to 3 s.
6. Poll `GU_DEBUG` until bit 31 is set, up to 3 s.
7. Write bit 31 to `GU_DEBUG` to clear it.

### 15.6 Survivability mode (discrete)

If pcode never reports ready, or reports a boot failure in its scratch registers, the driver does not bring up the GTs. It
exposes only what is needed to recover the card: the MEI interface to the CSC for re-flashing firmware, the hardware monitor, and
the status words read from `PCODE_SCRATCH(n)` (0x138320 + 4n). Field meanings are in the Registers file. Battlemage and later
discrete parts only; never on a virtual function (`xe_survivability_mode.c`, `xe_pcode_api.h`).

**Entering at boot.** After the early wait for pcode (whether it succeeded or timed out), and before the GTs are probed, read
`PCODE_SCRATCH(0)` (the "capability info" word). Bits 3:1 are the boot status: 4 is a critical failure, 7 a non-critical failure,
any other value is no failure. The mode is entered when the status is 4 or 7, or when the administrator forces it; a pcode time-out
with any other status fails the probe without entering the mode. Bits 31:29 give the breadcrumb version. With a version below 2 a
critical failure cannot be recovered by the driver: log the words and fail the probe. From version 2 both failures enter the mode,
and bit 4 (FDO mode) says pcode has enabled the SPI flash-descriptor override, which makes the flash writable directly (15.8)
without the CSC.

**The other words.** Bit 11 of word 0 says word 1 holds a postcode history: eight 8-bit postcodes, each a boot failure event, the
newest in the low byte (pcode shifts the older ones left); bit 10 says word 2 holds the overflow of that history. Bit 9 says words
3 to 7 hold auxiliary data for the failure. Bits 17:15 and 14:12 (auxiliary and overflow word offsets) and bits 31:29 of an
auxiliary word (history offset) are defined but not used by the driver; their meaning is not given by any source read. What the
postcodes and auxiliary values mean is not public.

**What runs in the mode.** Only these: the CSC HECI interface (so the MEI firmware-update client can re-flash), the SoC remapper and
the telemetry region (`xe_vsec.c`), the NVM interface when FDO mode is set, and the I2C controller (15.9) without its interrupt.
No GT, GuC, display or memory manager is started.

**Runtime survivability.** A CSC fatal error reported later through the hardware-error interrupt (14.5, `xe_hw_error.c`), or a CSC
firmware error in a Crescent Island RAS report (`xe_ras.c`; pcode sets FDO mode for it), makes the driver read the same words, mark the device wedged with "vendor-specific recovery", and report that a firmware
flash is required. If pcode set FDO mode, the only recovery is writing the flash through 15.8.

**Leaving the mode** needs a re-flash and a new device probe (a function-level or bus reset); the driver does not leave it by itself.

### 15.7 Thermal and monitoring

Battlemage and Crescent Island report power limits, energy, temperatures (package, memory controller, VRAM and, on Crescent
Island, more sensors with a "sentinel" value for an absent sensor) and fan speeds through the pcode mailbox commands of 6.5.
Thermal throttling is done by the firmware; the driver only reads.

### 15.8 On-card flash (NVM), Battlemage and Crescent Island

The SPI flash is reached through a G-unit window in BAR 0, owned by the SGunit (`xe_nvm.c`, `drivers/mtd/devices/mtd_intel_dg.c`).
Two windows: the access window at 0x102040 (0x80 bytes) and a one-register debug window at 0x101018.

| Window offset | Register | Use |
|---|---|---|
| 0x00 | trigger | read or write the data at the address last written to 0x40 (32-bit or 64-bit access) |
| 0x10 | valid signature | in region 0, reads 0x0FF0A55A on a valid flash |
| 0x40 | address | byte address inside the selected region |
| 0x44 | region ID | the flash region the next accesses go to |
| 0x48 | erase | bits 15:0 erase size (0x10 = 4 KiB, 0x80 = 32 KiB, 0x100 = 64 KiB), bits 31:24 region ID; written after the address |
| 0x70 | access error | bits 2:0 non-zero after a failed access; write the value back to clear |
| 0x74 | address error | |
| debug 0x00 | erase status | bit 23 erase done (write back to clear) |

Region IDs the driver exposes: 0 descriptor, 2 GSC firmware, 5 system controller, 9 padding, 11 option ROM, 12 DAM.

Procedure:

1. Clear the access-error register, select region 0, check the valid signature.
2. Read the flash map: in region 0, read offset 0x18 (FLMAP1); bits 7:0 times 16 are the master-section base; the word at that
   base + 0x0C is the access map of this master. Bits 19:8 are read permission and bits 31:20 write permission for regions 0 to 11,
   bits 3:0 read and 7:4 write for regions 12 to 15.
3. For each region n, the word at offset 0x40 + 4n of region 0 gives base (bits 15:0) and limit (bits 31:16), both in 4 KiB units;
   the region covers `base << 12` to `(limit << 12) | 0xFFF`. A base not below the limit means the region is absent.
4. Read and write in 32-bit or 64-bit units; handle unaligned heads and tails with a 32-bit read-modify-write. An access that is not
   8-byte aligned and crosses a 1 KiB boundary fails on the hardware: do one 32-bit access first to reach 8-byte alignment.
   Check the access-error register after every access.
5. Erase in 4 KiB blocks: write the address, then the erase register with (region << 24) | 0x10. Where erase is non-posted (Battlemage
   and Crescent Island when bit 13 of 0x10100C is clear), poll debug bit 23 every 10 ms for up to 3000 tries and clear it; in every
   case wait 50 ms between erases.
6. Write protection: regions without write permission stay read-only unless the override is set. The override is on when a jumper
   enabled it, read on Battlemage as bit 3 of `HECI_FWSTS2` of HECI2 (0x374000 + 0xC48) being 0, and on Crescent Island as FDO mode
   (bit 4 of `PCODE_SCRATCH(0)`).

### 15.9 I2C controller and the add-in management controller

Battlemage and Crescent Island contain a DesignWare I2C/SMBus controller behind the SoC block (`xe_i2c.c`, `regs/xe_i2c_regs.h`,
`xe_amc.c`). It is present when the byte at `SOC_BASE + 0x164` (SOC_BASE = 0x280000) reads 0xDE; that dword and the next (0x168)
form an endpoint record: byte 0 cookie 0xDE, byte 1 capabilities (bit 0: interrupt wired), then three 16-bit client addresses
(index 1 is the add-in management controller, AMC).

- Registers: the controller's standard DesignWare registers at `SOC_BASE + 0xF7400`; its PCI-style config space at
  `SOC_BASE + 0xF6000` (command register at +0x04, power-management control at +0x84); a bridge at `SOC_BASE + 0xD9000` whose
  register +0x200 bit 1 enables its interrupt. The PCI layer does not know this function: set D0 and, after D3cold, memory and
  bus-master enable in that config space yourself; set D3hot on suspend.
- The controller must be disabled before writing its control, target-address or slave-address registers and enabled again after.
  The SMBus alert interrupt must never be masked. Clock: fast-mode plus (1 MHz).
- Interrupt: `GFX_MSTR_IRQ` bit 12. On an interrupt read the SMBus interrupt status, write it back to clear; an alert goes to the
  AMC handler, anything else re-enables INTx. Not used in survivability mode.
- AMC alert: send a 15-byte request to the AMC client address: command 0x0F, length 13, address 0x8F, version 1, destination 12,
  source 8, flags 0xC8, then message type 0x7E, vendor 0x8086 big-endian, command 1 (get alert reason), 4 reserved bytes. Wait 20 ms,
  read 13 bytes: the same 7-byte header and 4-byte message, an error byte and the reason. Reasons 1 firmware download, 2 thermal
  trip, 3 out-of-band request, 4 out-of-band reset, 5 catastrophic error: each one wedges the device (recovery by rebind or bus
  reset). Re-enable INTx afterwards.

## 16. Quirks and workarounds

The register-level workarounds, tunings and whitelists are tabulated with their exact conditions in
[Xe2Xe3.Workarounds.md](Xe2Xe3.Workarounds.md). A driver must implement that table: without it the hardware runs but is not
reliable. This section lists the workarounds that change a sequence or a firmware parameter and so cannot be expressed as a
register write.

### 16.1 Device-level

| Identifier | Applies to | Effect |
|---|---|---|
| 15015404425 | Lunar Lake; Panther Lake with media stepping below B0 | Four dummy writes of 0 to register 0x130030 before every register read (6.1) |
| 22019338487 (display variant) | Lunar Lake | Display-side handling of the same GGTT update problem (see the display document) |
| 14022085890 | Battlemage G21 | Minimum GT frequency of 1200 MHz on every GT (15.1) |
| 14026539277 | Nova Lake P, platform steppings A0 up to, not including, B0 | `L2COMPUTESIDECTRL` field bits 2:1 = 0 (7.2 step 10) |
| 14026633728 | Crescent Island | The MERT performance-counter buffer is allocated in the root tile's local memory instead of system memory (13.2.3) |
| 14026746987 | Crescent Island | Restricts the MERT performance-counter report format to the 8-counter MPEC format |
| 14026779378 | Crescent Island | Refuses user counter configurations that set the "system memory latency measure" enable bit |

### 16.2 GT-level, sequence or firmware

| Identifier | Applies when | Effect |
|---|---|---|
| 14018094691 | graphics 20.01, 20.02, 20.04 | Hold all primary-GT forcewake domains while loading GSC firmware (8.4) |
| 22019338487 | media 20.00; graphics 20.01 (not VF); media 30.00 steppings A0 up to B0 (not VF) | Dummy write to `GMD_ID` every 1100 (primary) or 63 (media) GGTT entry writes (9.2); frequency caps during GGTT restore (15.1) and around cache flushes (9.7) |
| 16023588340 | graphics 20.01 (not VF) | Reserve L2 ways for the host (7.2 step 4) and use the global L2 invalidation in place of the TD flush (9.7) |
| 14019789679 | graphics 12.55, 12.70 to 20.04 | Explicit non-register state in the default render context (10.4) |
| 16023105232 | graphics 20.01 to 30.05; media 13.01 to 30.02 | Idle-delay adjustment (7.5), plus the register entry in the Workarounds file |
| 14025941587 | graphics 20.01 to 35.11, media 13.01 to 35.03 (not VF) | Minimum idle delay of 5000 ns (7.5) |
| 14025883347 | media 13.01 to 35.00; graphics 20.04 to 30.05 | Quiesce the GuC before resetting it (8.3) |
| 14025515070 | graphics 20.04; media 13.01 to 30.00, 30.02; graphics 30.00, 30.01, 30.03 to 30.05; media 35.00; graphics 35.10 steppings A0 up to B0 | GuC flag 0x900E; indirect ring state unusable with a GuC submission interface below 1.26 |
| 14020316580 | media 13.01 | No power gating of vcs0 and vcs2 sub-wells (15.2) |
| 16029380221 | media 35.00 | Do not use cached page-table memory |
| 14027054324 | graphics 35.11 | EU stall sampling must be enabled and disabled through a firmware handshake: write the request code to software scratch register 0 (0x4F000), poll its acknowledge field |
| 14019821291 | media 13.00 to 20.00 | Keep stolen-memory users below the GSC PSMI buffer (9.1) |
| 14020001231, 16023683509, 18024947630, 16022287689, 13011645652, 14022293748, 22019794406, 14022866841, 16026508708, 16026007364, 22022079272, 16029897822, 16030224309 | see 8.2 | GuC workaround flags |

### 16.3 User-space (Mesa) workarounds worth knowing

- 18038669374 (Battlemage): never use a PAT or MOCS setting that combines compression with an uncached L3 policy (PAT indices 10
  and 12).
- 16018610683 (Lunar Lake): preferred shared-local-memory size limited to 128 KiB.
- 22018390030: vertical alignment of 8 for compressible Tile4 surfaces (11.1).
- 14019857787, 14024015672: `3DSTATE_3D_MODE` bits (11.2).
- 18037648410: resource-barrier stage adjustment (11.1).
- 14023061436 and Xe3P: disable mid-thread preemption of bindless-thread dispatch in `3DSTATE_BTD`.

The complete list of the workaround identifiers Mesa knows for Lunar Lake, Battlemage, Panther Lake, Wildcat Lake and Nova Lake,
with the steppings each applies to and the Mesa files that test it, is the last table of
[Xe2Xe3.Workarounds.md](Xe2Xe3.Workarounds.md). The section after it, "What each Mesa workaround does", gives the action of each
identifier that Mesa implements.

## 17. Kernel-to-user interface

The Linux `xe` driver's interface (`include/uapi/drm/xe_drm.h`), for reference. All structures start with or contain a 64-bit
`extensions` pointer to a chain of `{u64 next, u32 name, u32 pad}` headers, and end with reserved qwords that must be zero.

| Number (DRM command base +) | Name | Direction | Purpose |
|---|---|---|---|
| 0x00 | device query | read/write | Size-then-data query, see below |
| 0x01 | GEM create | read/write | Allocate a buffer |
| 0x02 | GEM mmap offset | read/write | Get the fake offset to mmap a buffer (flag bit 0: instead return the offset of a 4 KiB "PCI barrier" page whose write serialises CPU writes, as `VF_CAP_REG` does) |
| 0x03 / 0x04 | VM create / destroy | | Address spaces |
| 0x05 | VM bind | write | Map, unmap, prefetch ranges |
| 0x06 / 0x07 | exec queue create / destroy | | Contexts |
| 0x08 | exec queue get property | read/write | Property 0: ban status |
| 0x09 | exec | write | Submit batch buffers |
| 0x0A | wait user fence | read/write | Wait on a memory value |
| 0x0B | observation | write | Performance counters (OA) and EU stall sampling streams |
| 0x0C | madvise | write | Per-range attributes for mirrored address spaces and purgeable state |
| 0x0D | VM query memory range attributes | read/write | |
| 0x0E | exec queue set property | write | |
| 0x0F | VM get property | read/write | Property 0: recorded page faults |

**Device query** (`{u64 extensions; u32 query; u32 size; u64 data}`): call with size 0 to learn the size, then with a buffer.

| Query | Returns |
|---|---|
| 0 engines | count, then per engine `{u16 class; u16 instance; u16 gt_id; u16 pad}` plus 3 reserved qwords |
| 1 memory regions | count, then per region: class (0 system, 1 VRAM), instance, minimum page size, total size, used, CPU-visible size, CPU-visible used |
| 2 config | array of qwords: [0] device ID in bits 15:0 and revision in bits 23:16; [1] flags: bit 0 has VRAM, bit 1 low-latency hint supported, bit 2 CPU address mirroring, bit 3 no-compression hint, bit 4 "disable state cache perf fix" property, bit 5 purgeable buffers; [2] minimum alignment; [3] virtual address bits; [4] highest exec-queue priority the caller may use |
| 3 GT list | per GT: type (0 main, 1 media), tile, GT id, reference clock in Hz, bit masks of near and far memory regions, IP version major, minor, revision |
| 4 hwconfig | the GuC hardware configuration table, raw |
| 5 GT topology | a sequence of `{u16 gt_id; u16 type; u32 num_bytes; u8 mask[]}`: type 1 geometry Xe-core mask, 2 compute Xe-core mask, 3 L3 bank mask, 4 EU mask per Xe-core (pre-Xe2 meaning), 5 SIMD16 EU mask per Xe-core (Xe2 and later) |
| 6 engine cycles | for one engine: timestamp counter value with matching CPU time, counter width |
| 7 firmware version | GuC submission interface or HuC version |
| 8 OA units | performance-counter units and the engines attached to each |
| 9 PXP status | readiness of protected content, supported session types |
| 10 EU stall | capabilities, record size, per-Xe-core buffer size, sampling rates |

**GEM create**: `{extensions; u64 size; u32 placement; u32 flags; u32 vm_id; u32 handle; u16 cpu_caching; ...}`. Placement is a
bit mask of memory-region instances; flags: bit 0 defer backing, bit 1 scanout, bit 2 needs CPU-visible VRAM, bit 3 no
compression; `cpu_caching`: 1 write-back, 2 write-combined (required for VRAM placement and scanout). A non-zero `vm_id` makes the
buffer private to that VM. Extension property 0 sets a PXP session type.

**VM create** flags: bit 0 scratch page, bit 1 long-running mode, bit 2 fault mode (requires long-running; page faults are
serviced by the kernel), bit 3 no overcommit.

**VM bind**: `{extensions; u32 vm_id; u32 exec_queue_id; u32 pad; u32 num_binds; one bind op or pointer to an array; u32 pad2; u32
num_syncs; u64 syncs}`. Each operation: `{extensions; u32 obj; u16 pat_index; u16 pad; u64 obj_offset or userptr or mirror
offset; u64 range; u64 addr; u32 op; u32 flags; u32 prefetch_mem_region_instance; ...}`. Operations: 0 map, 1 unmap, 2 map user
pointer, 3 unmap all mappings of an object, 4 prefetch. Flags: bit 0 read-only, bit 1 immediate (fault mode: bind now), bit 2 null
(sparse) mapping, bit 3 include in error dumps, bit 4 check PXP key validity, bit 5 CPU address mirror (the range mirrors the
process's own address space, populated on fault), bit 6 madvise auto-reset, bit 7 decompress. The PAT index must be valid for
the device and consistent with the buffer's CPU caching (9.5).

**Exec queue create**: `{extensions; u16 width; u16 num_placements; u32 vm_id; u32 flags; u32 exec_queue_id; u64 instances}`:
`instances` points to width x num_placements engine descriptors; width above 1 is a parallel submission, several placements
let the GuC load-balance. Class 5 (VM bind) creates a queue for ordering bind operations rather than a hardware context. Flag bit
0: low-latency hint. Extension properties: 0 priority, 1 timeslice (microseconds), 2 PXP type, 3 hang-replay state, 4 multi-queue
group (bit 63 of the value creates a group, otherwise the value is the id of the group's first queue), 5 multi-queue priority, 6
disable the state-cache performance fix.

**Exec**: `{extensions; u32 exec_queue_id; u32 num_syncs; u64 syncs; u64 address; u16 num_batch_buffer; ...}`. `address` is the
batch's GPU address (or a pointer to an array of addresses for a parallel queue). There is no buffer list: everything must already
be bound in the VM. At most 1024 syncs. A sync is `{extensions; u32 type; u32 flags; handle or user address; u64
timeline_value}`: type 0 sync object, 1 timeline sync object, 2 user fence (the kernel or the hardware writes `timeline_value` to
the address when done); flag bit 0 = signal (otherwise wait).

**Wait user fence**: `{extensions; u64 addr; u16 op; u16 flags; u32 pad; u64 value; u64 mask; s64 timeout; u32 exec_queue_id}`:
waits until `(*addr & mask) op value` holds; ops 0 to 5 are equal, not equal, greater, greater or equal, less, less or equal; flag
bit 0 makes the timeout absolute.

Mesa's usage on these platforms: one VM per device with scratch page; buffers created with the placement mask of the wanted
regions, the scanout, visible-VRAM and no-compression flags as needed, and write-combined caching for anything in VRAM or
scanned out; every bind passes the PAT index of 9.5; synchronisation through timeline sync objects; binds go through a dedicated
VM-bind queue.

## 18. Implementation checklist

1. **Identify.** Match the PCI ID, map BAR 0, read both `GMD_ID` registers. Test: the versions decode to a row of 1.3.
2. **Register access.** Implement plain access, the Lunar Lake/Panther Lake dummy-write rule, forcewake with reference counts and
   the 50 ms acknowledge time-out. Test: fuse registers read plausible non-zero masks only while the GT domain is held.
3. **Pcode.** On discrete, wait for the ready status. Test: the mailbox returns error 0.
4. **Steering.** Build the range tables for the version, compute targets from the fuses, implement steered read, multicast and
   single-instance write with the semaphore. Test: a replicated register reads back what a multicast write stored.
5. **Memory probing.** Local memory size and usable range, flat CCS presence, stolen memory. Test: usable size + CCS size roughly
   equals the tile size.
6. **GGTT.** Scratch-fill, insert, the invalidation fallback by MMIO. Test: a page inserted in the GGTT is the one the status-page
   register points at after 7.2 step 14.
7. **PAT and MOCS.** Program both tables on both GTs. Test: read back (steered) and compare.
8. **Workaround lists.** Apply the GT list; keep the lists for re-application.
9. **Firmware.** WOPCM, GuC upload and start on both GTs with the workaround flags of 8.2, HuC, GSC
   ([GuCHuC.md](GuCHuC.md)). Test: the GuC status register reports "ready", the communication channel answers a version query.
10. **Interrupts.** Reset, install, enable GuC and engine interrupts. Test: a GuC-to-host message arrives by interrupt.
11. **Topology and engines.** Read fuses, create engines, write status-page addresses and engine defaults, program `CCS_MODE`.
12. **Page tables and VMs.** Five-level tables with the entry format of 9.3, scratch handling, the per-GT TLB invalidation through
    the GuC with range normalisation. Test: unmap a page and confirm a later access faults or reads the scratch page.
13. **Contexts.** Build the image of 10.3, the workaround batch, register the context with the GuC. Record the default image per
    class (10.4). Test: a batch containing only `MI_BATCH_BUFFER_END` completes: the sequence number appears and the user
    interrupt fires.
14. **Copy engine jobs.** Clear and copy with the commands of 10.7; CCS save and restore. Test: clear a buffer, read it back
    through a CPU mapping; on discrete, move a buffer to local memory and back.
15. **Render and compute.** Emit the start-of-context state of 11.2, then a compute walker with a trivial kernel, then a triangle.
    Test: memory written by the compute kernel; a rendered image read back.
16. **Power.** Hand RC6 to the GuC, enable power gating, set frequency limits. Test: `GT_CORE_STATUS` shows C6 when idle and the
    RC6 counter advances; a job still runs afterwards.
17. **Reset.** Full GT reset and the restart sequence; verify that all register lists, PAT, MOCS, `CCS_MODE` and status-page
    addresses are restored. Test: inject a hanging batch (an infinite loop of `MI_BATCH_BUFFER_START`), confirm the context is
    banned and others continue.
18. **Suspend and resume**, including eviction on discrete and the pcode wait on resume.
19. **Display** per [DisplaySkylakeAndLater.md](DisplaySkylakeAndLater.md), then the TD flush rule for discrete scanout.
20. **Media**: video engines, HuC authentication, per-engine power wells; then the codec sequences of 13.1. Test: decode a VVC
    stream in long format on Lunar Lake and compare the output with a software decoder; encode HEVC with AQM enabled and check that
    the squared-error sums match ones computed on the CPU from the reconstructed picture.
21. **Performance counters.** Open an OAG stream with `PEC64u64` and a periodic exponent (13.2.3) without a metric set. Test: reports
    arrive at the expected period, their timestamps increase by 2^(e+1), and the GPU clock dword advances; then load the
    `RenderBasic` set (or `TestOa` on Panther Lake) of [Xe2Xe3.OaConfigs.md](Xe2Xe3.OaConfigs.md) and check its counters against
    the equations of [Xe2Xe3.OaCounters.md](Xe2Xe3.OaCounters.md). Repeat on a media unit with `MPEC8u32_B8_C8` and the Panther
    Lake `MediaSet1`.
22. **EU stall sampling** (13.3). Test: run a compute kernel with a long dependency chain; the records show its instruction pointers
    and non-zero "TDR" or "SBID" counts; with no work running the write pointers do not move.
23. **Hardware errors** (14.5). On Battlemage, scan `GFX_MSTR_IRQ` and `DEV_ERR_STAT` at load and log what was latched; on Crescent
    Island, fetch pending errors from the system controller at load and register the RAS counters. Test: `DEV_ERR_STAT` of every
    severity reads 0 after the scan; on Crescent Island, get-counter returns status 0 for each component.

## 19. Open gaps

Each remaining gap is listed once, under its class.

### 19.1 Covered by another document (out of scope here)

- The GuC, HuC and GSC protocols (firmware containers, upload, the command transport, context registration, scheduling policies,
  SLPC parameters, multi-queue group actions, the page-fault messages, the hardware configuration table format): see
  [GuCHuC.md](GuCHuC.md).
- SR-IOV: VF detection and bootstrap, PF provisioning and its configuration KLVs, the PF/VF relay, and the local-memory
  translation table (LMTT): see [GuCHuC.SrIov.md](GuCHuC.SrIov.md).
- Protected content (PXP: the KCR registers, the default session, the GSC commands) and the Crescent Island system-controller
  mailbox: see [GuCHuC.GscServices.md](GuCHuC.GscServices.md).
- The display engine: see [DisplaySkylakeAndLater.md](DisplaySkylakeAndLater.md); the Xe2-specific scanout of compressed surfaces
  is in 12.1.
- The EU instruction set, and the thread payload layouts per stage including Xe2 and later (64-byte registers, the Xe2 fragment
  payload and packed setup data, the compute and mesh payloads): see [ExecutionUnitIsa.md](ExecutionUnitIsa.md), section 11.12.

### 19.2 Not attempted (public, in the named source, not transcribed)

- Mesa's Gallium driver (`iris`) was only checked to share the common state layout with the Vulkan driver, and for the workaround
  actions of [Xe2Xe3.Workarounds.md](Xe2Xe3.Workarounds.md).
- **The VVC short-format (S2L) HuC parameter block** (VideoProgramming 2.4): its layout is the C structures `HucVvcS2lPicBss`,
  `VvcS2lBss` and `VvcS2lExtraBss` of intel-media-driver `decode_vvc_s2l_packet.h` (about 400 lines of packed bit fields), not
  transcribed here; the HuC kernel that reads it is distributed only as a binary, so no field has a meaning beyond its name. A driver
  can decode VVC without it through the long format (2.3).

### 19.3 No public source

- **Which platform uses context-based TLB invalidation** (9.4). The driver code exists (Linux 7.4-rc7), but no device descriptor
  sets `has_ctx_tlb_inval`, and no later public patch enabling it was found. A driver does not need it: page-selective
  invalidation by address-space ID (type 1) works on every platform here. On hardware, a GuC that rejects the context-based
  action on a given part shows that it is not that part.
- **`CS_ACC_CTR_THOLD` field layout** (9.4.3). The register is named, but no source gives its fields: Linux (current and v6.10,
  where access counters were consumed), Mesa, intel-media-driver, igt-gpu-tools. No mainline driver ever wrote it; a driver that
  does not use access counters leaves it at its reset value. Experiment: on a discrete part, write all-ones and read back to find
  the implemented bits, then vary the low field with a known access pattern and count the GuC access-counter notifications.
- **The `RESOURCE_BARRIER` "UAV" barrier type and the AMFS bit** (11.1). No source uses or explains either; Mesa sets neither, and
  intel-media-driver names AMFS only as a `PIPE_CONTROL` flush bit. A driver can avoid both by keeping `PIPE_CONTROL` for the cases
  that would need them, as Mesa does. Experiment: compare a barrier with and without the bit around a UAV write-then-read in a pixel
  shader and look for changed ordering or hangs.
- **VVCP and AQM status registers, the dword layouts of `AQM_HIST_STATE`, `AQM_HIST_BUFF_ADDR_STATE`, `AQM_HIST_FLUSH`, and the
  meaning of `AQM_PIC_STATE` DW2-11** ([Xe2Xe3.VideoProgramming.md](Xe2Xe3.VideoProgramming.md) 3.4, 4, 7). intel-media-driver
  compiles these only in its internal build and declares the histogram commands without fields; Mesa has no VVC or AQM code; Linux
  names no media status registers. A driver can decode VVC and encode with AQM without them (the public driver does); the
  histograms cannot be used. Experiment: none without Intel's definitions, beyond reading the VDBOX register space after a VVC
  decode error.
- **Telemetry on Crescent Island** (14.7). The device sets the remapper's telemetry flag, but no Linux code registers a PMT
  telemetry region for it and no other source describes one. Experiment: read the discovery area at 0x35B000 on a Crescent Island
  card and check whether it holds PMT headers.
- **Device-memory page offlining after a double-bit ECC error** (14.5.6). Linux logs the failing address and resets; its page
  reservation function is only called from a debugfs file. Whether the system controller or the firmware retires the page on its
  own is not stated.
- **`DEV_ERR_STAT` bits other than 0, 16 and 17, the unnamed `ERR_STAT_GT` bits and vectors 4 and 5** (14.5.1, 14.5.3). Linux names
  no others; no other public source describes the SG unit's error registers.

### 19.4 Hardware internals a driver does not need

- **Which Nova Lake S configuration reports graphics 30.04 and which 30.05** (1.1). Searched: xe and i915 (versions only, no
  platform link), Mesa (platform only, by PCI ID), igt (major version only), intel-media-driver (no graphics release number), the
  intel-xe series adding the versions, press reports of the patches. A driver does not need the mapping: it reads `GMD_ID` (1.3)
  and treats both versions alike (same Xe3-LPG description in xe). To settle it, read `GMD_ID` (0xD8C) on a 0xD740/0xD743/0xD745
  part and on a 0xD741/0xD742 part.
- **Meaning of the survivability postcodes and auxiliary words** (15.6), and of the auxiliary/overflow offset fields of
  `PCODE_SCRATCH(0)`. Linux names the fields but only logs the words; recovery (re-flash through the CSC or, in FDO mode, through
  15.8) does not depend on them.
- **The expansion of "PPC" and "SMRO"** (9.4.1). The sources use the abbreviations only; the driver needs only the flush-cache bit
  and the page-reclaim list, both fully described.
- **The last 32 bytes of the 576-byte `PEC64u64` report** (13.2.2, bytes 544-575). Mesa and igt (`lib/xe/xe_oa.c`) read the header and
  the 64 counters only; Linux only copies whole reports; no metric file refers to them. A driver that copies whole reports and
  decodes the header and counters does not need them. Experiment: on Lunar Lake, take reports with a known configuration and
  compare those bytes across reports and reasons.
- **Order of the PES registers inside 0x13000-0x137FC** (13.2.5). The names (`PES_n_PESLg` and `PES_n_UPPER_PESLg`) and the range
  are in Linux, the values in Mesa's metric files, but no source gives the address of a named selector or what a lower and upper
  dword select. A driver only replays Mesa's address and value pairs, so it does not need it. Experiment: program one selector at
  a time with a known event and see which counter of the report moves.
- **The unit of the row-store cache addresses** (VideoProgramming 2.6 and 5) is not stated by intel-media-driver or Mesa for any
  generation here. A driver does not need it: placing every row-store buffer in memory is always valid, and the public driver
  programs the cache with the fixed address values given there. Experiment: enable the cache for one buffer at a time with doubled
  addresses and look for corruption.

### 19.5 Needs a hardware test (a source documents the behaviour, but it has never been run)

- The page-reclaim list of Nova Lake P (9.4.1): entry layout, the 511-entry limit and the abort rules come from the driver only.
- The `R_PWR_CLK_STATE` position in the render context image (10.3, dword 0x41, value at 0x43): derived from the encoding and i915's
  offset table; one Xe comment says 0x47. Read the default context image of a Lunar Lake render engine and find the load.
- The Wildcat Lake versions 30.03 / 30.02 / 30.02 (1.1): from the patch series, not from a device.
- `XY_FAST_COPY_BLT` Y-type bits (10.7): set on every copy from 20.00 on per igt; the kernel also sets them from 12.50 on for its
  linear copy, which igt would leave 0 on 12.50 to 12.7x.
- Compressed scanout (12.1), including Battlemage's 64 KiB contiguity rule and the Lunar Lake boot-framebuffer rule.
- The Mesa workaround actions (Workarounds companion): taken from Mesa source, not from Intel's descriptions.
- The NVM (15.8) and I2C/AMC (15.9) procedures: Battlemage only, and destructive if wrong; test reads before any erase.
- The late-binding MEI framing (8.5.1): from the Linux mei client only.
- The variable register allocation threads-per-EU figures (11.6) are Mesa's model only.
- The media and MERT OA report layouts (13.2.2): the counter positions of the 128- and 192-byte formats come from igt (its Meteor
  Lake test table and the report accumulator its generator applies to Lunar Lake and later); no driver has been checked against a
  report on these parts. Take a report from OAM SCMI 0 with the Panther Lake `MediaSet1` and check that its counters sit at bytes
  32, 64 and 96.
- The EU stall instruction-pointer unit (8 bytes) and base (Instruction Base Address), 13.3: Mesa's `intel_monitor` tool assumes
  them, no driver or document states them. Run a kernel with a long-latency instruction at a known offset and check that the
  sampled value is that offset from the instruction base divided by 8.
- The OA and EU stall programming (13.2, 13.3) and the MERT unit with its three workarounds (13.2.6, 14.7): from Linux only.
- The GT and SoC error trees (14.5.3, 14.5.4) are driven by Linux on Ponte Vecchio only; whether Battlemage implements the same
  registers is not stated. Read them on a Battlemage card (they should read 0) before relying on them.
- The Crescent Island RAS path (14.5.5, 14.5.6), the device UID and the Battlemage telemetry offsets (14.7): from Linux only.
- The VVC, AQM and AV1 4:4:4 sequences ([Xe2Xe3.VideoProgramming.md](Xe2Xe3.VideoProgramming.md)): from intel-media-driver source
  only; the AV1 4:2:2 tables exist only in Xe3P code that no feature switch enables.

Nothing in this document has been checked against real hardware.
