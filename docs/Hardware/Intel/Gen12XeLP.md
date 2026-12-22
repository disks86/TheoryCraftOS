# Intel Gen12 Xe-LP (Tiger Lake, Rocket Lake, DG1, Alder Lake, Raptor Lake)

The first generation of the "Xe" graphics architecture: graphics IP version 12.0 (12.10 on DG1). Compared with Gen11 it adds the
auxiliary translation table that locates compression control surfaces (CCS), compression for depth, stencil, multisample and media
surfaces, dual-subslices, a global MOCS table, the 12-entry Gen12 context-status format, and a changed logical-ring context layout.
This document covers what is specific to this generation. Mechanisms it shares with other generations are described in the shared
documents of this folder and only summarised here:

- [MemoryAndSubmission.md](MemoryAndSubmission.md): GGTT/PPGTT, execlists, context images, forcewake in general.
- [GuCHuC.md](GuCHuC.md): GuC and HuC firmware loading and the GuC protocols.
- [DisplaySkylakeAndLater.md](DisplaySkylakeAndLater.md): the display engine (planes, pipes, DDI, PLLs, DMC firmware).
- [ExecutionUnitIsa.md](ExecutionUnitIsa.md): the EU instruction set shaders are compiled to.
- [Gen11IceLake.md](Gen11IceLake.md) (the predecessor), [XeHPG.md](XeHPG.md) (the successor, 12.5x), [Xe2Xe3.md](Xe2Xe3.md).

Companion files, generated from the machine-readable sources and the Tiger Lake PRM:

- [Gen12XeLP.Commands.md](Gen12XeLP.Commands.md): every render, blitter and MI command packet, field by field.
- [Gen12XeLP.MediaCommands.md](Gen12XeLP.MediaCommands.md): the video engine command packets.
- [Gen12XeLP.Structures.md](Gen12XeLP.Structures.md): state structures (RENDER_SURFACE_STATE and so on) and enumerations.
- [Gen12XeLP.Registers.md](Gen12XeLP.Registers.md): registers with field layouts, and the GT and per-engine register lists.
- [Gen12XeLP.ContextImage.md](Gen12XeLP.ContextImage.md): the full logical context image of every engine, from the PRM.
- [Gen12XeLP.Privilege.md](Gen12XeLP.Privilege.md): registers reachable from unprivileged batches, and privileged commands.

## 1. Scope and identification

### 1.1 Chips covered

All devices are PCI vendor `0x8086`, class display. The device ID selects the platform and the GT size; the PCI revision ID selects
the stepping.

| Platform | GT | Device IDs |
|---|---|---|
| Tiger Lake (TGL) | GT1 | 9A60 9A68 9A70 |
| Tiger Lake (TGL) | GT2 | 9A40 9A49 9A59 9A78 9AC0 9AC9 9AD9 9AF8 |
| Rocket Lake (RKL) | GT1 (4C8C: GT0.5) | 4C80 4C8A 4C8B 4C8C 4C90 4C9A |
| DG1 (discrete; 4907 is the server variant SG1) | GT2 | 4905 4906 4907 4908 4909 |
| Alder Lake S (ADL-S) | GT1 (468B: GT0.5) | 4680 4682 4688 468A 468B 4690 4692 4693 |
| Alder Lake P (ADL-P) | GT2 | 46A0 46A1 46A2 46A3 46A6 46A8 46AA 462A 4626 4628 46B0 46B1 46B2 46B3 46C0 46C1 46C2 46C3 |
| Alder Lake N (ADL-N) | GT1 (46D2: GT0.5) | 46D0 46D1 46D2 46D3 46D4 |
| Raptor Lake S (RPL-S) | GT1 | A780 A781 A782 A783 A788 A789 A78A A78B |
| Raptor Lake U (RPL-U) | GT2 | A721 A7A1 A7A9 A7AC A7AD |
| Raptor Lake P (RPL-P) | GT2 | A720 A7A0 A7A8 A7AA A7AB |

The GT column is Mesa's classification (`src/intel/dev/intel_device_info.c`, `include/pci_ids/iris_pci_ids.h`). The Rocket Lake ID
4C80 is in the kernel's ID list (`include/drm/intel/pciids.h`) and igt's (`lib/pciids.h`) but absent from Mesa's. Intel's media
driver gives it the GT1 description, the same as 4C8A and 4C8B (4 L3 banks; 4C8C gets the GT0.5 one) (intel-media-driver
`media_driver/linux/gen12/ddi/media_sysinfo_g12.cpp`), so it is GT1.
The Tiger Lake GT2 IDs are the low-power "UY" package, which has its own stepping table. Raptor Lake S is driven exactly like Alder
Lake S, and Raptor Lake U/P and Alder Lake N like Alder Lake P, except where a workaround names them.

### 1.2 Revision to stepping

| Platform | PCI revision → stepping |
|---|---|
| TGL UY (GT2 IDs) | 0 → A0, 1 → B0, 2 → B1, 3 → C0 |
| TGL other | 0 → A0, 1 → B0 |
| RKL | 0 → A0, 1 → B0, 4 → C0 |
| DG1 | 0 → A0, 1 → B0 |
| ADL-S | 0, 1 → A0, 4 → B0, 8 → C0, 0xC → D0 |
| ADL-P | 0 → A0, 4 → B0, 8 → C0, 0xC → C0 |
| ADL-N | 0 → A0 |
| RPL-S | 4 → D0, 0xC → D0 |
| RPL-P | 4 → C0 |

A revision that is not in the table takes the stepping of the next higher listed revision (`i915/intel_step.c`). There is no
chip-ID register for the graphics IP on these parts (the GMD_ID register at `0xd8c` starts with Meteor Lake); the IP version is
implied by the device ID: 12.0, or 12.10 for DG1.

### 1.3 Feature summary

| Property | TGL | RKL | DG1 | ADL-S / RPL-S | ADL-P / ADL-N / RPL-U / RPL-P |
|---|---|---|---|---|---|
| Graphics IP | 12.0 | 12.0 | 12.10 | 12.0 | 12.0 |
| Engines | RCS0 BCS0 VCS0 VCS2 VECS0 | RCS0 BCS0 VCS0 VECS0 | RCS0 BCS0 VCS0 VCS2 VECS0 | same as TGL | same as TGL |
| PPGTT address bits | 48 | 48 | 47 (Wa_16011227922) | 48 | 48 |
| LLC shared with the CPU | yes | yes | no (snooped) | yes | yes |
| Memory | system | system | local (LMEM) + system | system | system |
| MOCS table (section 9.5) | TGL | TGL | DG1 | Gen12 | Gen12 |
| L3 configuration (section 11.2) | list | list | full-way only | list | list |
| URB size | 512 KiB | 512 KiB | 768 KiB | 512 KiB | 512 KiB |

Common to all: DMA mask 39 bits; page sizes 4 KiB, 64 KiB and 2 MiB; four PAT entries used by software (section 9.2); execlist
submission through the submit queue (ELSQ); GuC/HuC available; the GGTT is not coherent without an explicit flush. Protected content
(PXP, section 13.3) exists on the integrated parts only: the kernel's discrete feature set clears it for DG1 and gives DG1 a graphics
security controller interface instead (section 13.4) (`i915/i915_pci.c`). The engine list is the set that can exist; fuses remove
engines (section 7.2).

Geometry, from Mesa's device table: one slice; up to 6 dual-subslices (DSS) of 16 EUs each (GT2), 2 DSS (GT1, and Raptor Lake S), or
1 DSS (GT0.5); L3 banks 8 (GT2) or 4 (GT1, GT0.5). Thread limits: VS 546, HS 336, DS 546, GS 336, PS 64 per pixel-shader dispatch
unit, CS 112 per DSS. URB entry limits: minimum VS 64, DS 34, GS 16; maximum VS 3576, HS 1548, DS 3576, GS 1548 (GS 1536 where
Wa_18012660806 applies).

## 2. Sources

Linux (`drivers/gpu/drm/`):

- `include/drm/intel/pciids.h`, `i915/i915_pci.c`, `i915/intel_device_info.c`, `i915/intel_step.c`: IDs, feature flags, steppings.
- `i915/gt/intel_gt_regs.h`, `i915/gt/intel_engine_regs.h`, `i915/i915_reg.h`, `include/drm/intel/intel_gmd_interrupt_regs.h`,
  `include/drm/intel/intel_pcode_regs.h`: registers.
- `i915/intel_uncore.c`: forcewake domains, the Gen12 forcewake range table, shadowed registers.
- `i915/gt/intel_gt_mcr.c`: multicast/steered registers.
- `i915/gt/intel_workarounds.c`: GT, engine and context workarounds, whitelist.
- `i915/gt/intel_lrc.c`, `intel_lrc_reg.h`, `intel_lrc.h`: context image layout, indirect-context batch.
- `i915/gt/intel_execlists_submission.c`: ELSQ submission, context status buffer.
- `i915/gt/gen8_engine_cs.c`, `intel_gpu_commands.h`: flush, invalidation, breadcrumb sequences; aux-table invalidation.
- `i915/gt/intel_reset.c`, `intel_engine_cs.c`: resets, SFC locking, engine stop, TLB invalidation registers, fuses.
- `i915/gt/intel_mocs.c`: MOCS tables. `i915/gt/intel_gtt.c`, `gen8_ppgtt.c`, `intel_ggtt.c`: PAT, PTE formats, GGTT.
- `i915/gt/intel_region_lmem.c`, `i915/gem/i915_gem_stolen.c`: DG1 local memory.
- `i915/gt/intel_sseu.c`, `intel_rc6.c`, `intel_rps.c`, `intel_gt_clock_utils.c`, `intel_gt_irq.c`, `i915/i915_irq.c`,
  `i915/intel_pcode.c`, `i915/gt/intel_tlb.c`.
- `i915/gt/uc/intel_uc_fw.c`, `xe/xe_uc_fw.c`: firmware file names.
- `xe/xe_pci.c`, `xe/xe_wa.c`, `xe/xe_wa_oob.rules`, `xe/xe_tuning.c`, `xe/xe_reg_whitelist.c`: the same hardware as seen by the xe
  driver (which supports these platforms only behind a force-probe option).
- `include/uapi/drm/drm_fourcc.h`: framebuffer modifiers.

Mesa (`src/`):

- `intel/genxml/gen120.xml` and the files it imports: command, structure and register layouts (the companion files).
- `intel/common/intel_aux_map.c`, `intel_aux_map.h`: aux-table format and maintenance.
- `intel/isl/isl.c`, `isl_gfx12.c`, `isl_surface_state.c`, `isl_emit_depth_stencil.c`, `isl_drm.c`, `isl_format_layout.csv`: surface
  layout, CCS rules, MOCS choice, aux-table format codes.
- `intel/dev/intel_device_info.c`, `intel/dev/mesa_defs.json`: device limits, workaround applicability.
- `intel/common/intel_l3_config.c`, `intel_urb_config.c`: L3 and URB configuration.
- `intel/blorp/blorp_genX_exec_brw.h`, `blorp_clear.c`: fast clear and resolve operations.
- `gallium/drivers/iris/iris_state.c`, `iris_resource.c`, `iris_resolve.c`, `iris_bufmgr.h`: context setup, flushes, aux-table use.
- `intel/common/intel_pixel_hash.h`: pixel-pipe hash tables. `intel/vulkan/genX_init_state.c`: per-queue aux-table base loading.

Also used from Linux: `i915/gt/intel_gt_pm.c`, `i915/gt/intel_gt.c` (suspend, resume and hardware re-initialisation order) and
`i915/gem/i915_gem_pm.c` (DG1 local-memory backup over suspend); `i915/gt/intel_llc.c` and `include/drm/intel/mchbar_regs.h` (RPS
limits, ring frequency table); `i915/i915_perf.c`, `i915/i915_perf_oa_regs.h` (observation unit); `i915/pxp/` (protected content);
`i915/gt/intel_gsc.c`, `drivers/misc/mei/hw-me-regs.h`, `drivers/misc/mei/hw-me.c`, `drivers/misc/mei/gsc-me.c` (DG1 security
controller); `xe/regs/xe_engine_regs.h` (watchdog counter names), `xe/regs/xe_regs.h` and `xe/regs/xe_gtt_defs.h` (SR-IOV);
`i915/intel_gvt.c` (GVT-g platforms).

Intel documents (each fact taken from these names the document where it is used):

- *Intel Iris Xe and UHD Graphics Open Source Programmer's Reference Manual for the 2020-2021 11th Generation Intel Core
  processors based on the "Tiger Lake" platform*, December 2021, revision 1.0 (document set IHD-OS-TGL-*-12.21), volumes 5 "Memory
  Data Formats", 8 "Command Stream Programming", 9 "Render Engine" and 14 "Workarounds". Cited as "TGL PRM Vol n". Volume 2 (the
  command and register reference) was not available in this work: its parts exceed the size the retrieval tool accepts.
- intel-media-driver (`github.com/intel/media-driver`), the Gen12 parts: `media_driver/agnostic/gen12/hw/mhw_mmio_g12.h`
  (per-engine register offsets), `mhw_mi_g12_X.h`, `mhw_mi_g12_X.cpp` and `mhw_mi_hwcmd_g12_X.h` (MMIO remap rules, watchdog),
  `media_driver/agnostic/gen12/codec/hal/codechal_mmc_g12.cpp` and `mhw_vebox_g12_X.cpp` (aux-table base loading),
  `codechal_decode_avc_g12.cpp`, `codechal_decode_hevc_g12.cpp` (power-well requests),
  `media_common/agnostic/common/hw/mhw_mi.h` (watchdog thresholds),
  `media_driver/linux/gen12/ddi/media_sysinfo_g12.cpp` (device descriptions).
- igt-gpu-tools `lib/pciids.h` (device IDs).

Also used from Mesa: `intel/vulkan/anv_image.c` (atomics and compression), `intel/perf/` (OA report layout),
`intel/compiler/brw/brw_workaround.cpp` (Wa_1407528679).

## 3. Hardware overview

```
 CPU / PCH --- PCI function 00:02.0 (integrated) or a discrete card (DG1)
                  |
        +---------+-------------------------------------------------------------+
        | GT: uncore (forcewake, fuses, RC6/RPS, interrupts, GAM = memory iface) |
        |                                                                       |
        |  render CS (RCS0) -> fixed functions -> 1 slice of dual-subslices      |
        |                      (EUs, samplers, data ports) -> L3 cache banks     |
        |  blitter CS (BCS0)                                                     |
        |  video decode boxes VCS0 [, VCS2]  (MFX, HCP, VDENC, HuC, AVP pipes)   |
        |  video enhance box VECS0           (VEBOX)                             |
        |  scaler/format converter SFC, shared between a VCS pair and a VECS     |
        |  GuC microcontroller (optional submission), HuC (authenticated media)  |
        +-----------------------------------------------------------------------+
        | Display engine (separate power wells; see DisplaySkylakeAndLater.md)   |
        +-----------------------------------------------------------------------+
```

- Each command streamer (CS) executes a ring of commands belonging to a logical context and has its own register block at an MMIO
  base (section 4.2). Contexts are scheduled through execlists (two ports) or by the GuC.
- All engines address memory through per-context PPGTTs (4-level, 48 bits) or the global GTT. Memory accesses go through the GAM,
  which also owns the **aux table**: a 3-level translation from the address of a compressed main surface to the address of its CCS.
  Each engine has its own aux-TLB invalidation register and, except the blitter, its own aux-table base pointer (section 5.1).
- A dual-subslice is two Gen11-style subslices sharing a sampler; fuses and software treat the DSS as the unit.
- Compression: the render engine compresses colour (CCS_E, optionally with MCS for multisampling), depth (HiZ together with CCS; CCS without
  HiZ is not available on 12.0) and stencil (CCS); the media engines compress with a different CCS encoding ("media compression"). The
  display engine can scan out render- and media-compressed surfaces. All of them find the CCS through the aux table, except the
  display engine, which is told the CCS plane explicitly.

## 4. Bus resources

### 4.1 PCI

| Resource | Use |
|---|---|
| BAR 0 (64-bit, memory) | GTTMMADR: 16 MiB. Lower half is MMIO registers, upper half (offset 8 MiB) is the global GTT (8-byte entries). |
| BAR 2 (64-bit, prefetchable) | Integrated: GMADR, the CPU-visible aperture onto the GGTT. DG1: LMEM, the card's local memory. |
| Config `0x50` (16 bit) | GMCH control. Bits 7:6 = GGMS: GGTT size is `(1 << GGMS)` MiB of entries when non-zero (1 → 2 MiB → 1 GiB of address space … 3 → 8 MiB → 4 GiB). Bits 15:8 = GMS (stolen size code). |
| Config `0xC0`/`0xC4` | Base of data stolen memory (64-bit, 1 MiB aligned) on integrated parts. |
| Interrupt | One MSI vector. |

The driver maps only the register part of BAR 0: 2 MiB on integrated parts, 4 MiB on DG1. The GGTT half is mapped write-combined.

On DG1 the stolen-memory and GTT-backing locations are read from MMIO: `0x108100` (GSM base, 64-bit) and the data-stolen base
register `0x1080c0` (DSM base, 64-bit), both masked with bits 63:20. Local memory spans BAR 2 from
offset 0 up to the GSM base; its first 1 MiB is reserved (legacy VGA memory) and must not be allocated. Stolen memory on DG1 is the
part of LMEM from the DSM base to the end of the BAR, rounded down to 1 MiB.

### 4.2 MMIO map

| Range | Block |
|---|---|
| `0x00000–0x01fff` | Always-on GT registers: forcewake acks (`0xd50…0xd84`), RPM_CONFIG (`0xd00`), MCR selector (`0xfdc`) |
| `0x02000` | Render command streamer (RCS0) |
| `0x04000–0x048ff` | GAM: global MOCS (`0x4000`), aux-table bases and invalidation (`0x4200…`), PAT (`0x4800`) |
| `0x05200–0x07fff` | Render fixed-function and chicken registers |
| `0x08000–0x0afff` | GT power management: idle messages, fuses (`0x9118…0x9140`), reset (`0x941c`), clock gating, RC6/RPS (`0xa000…`) |
| `0x0b000–0x0b3ff` | L3: arbitration, LNCF MOCS (`0xb020`), L3 bank registers (`0xb100…`, steered) |
| `0x0c000–0x0cfff` | GAM faults and TLB invalidation (`0xceb8…0xcf68`) |
| `0x0de80–0x0e8ff` | Per-(dual-)subslice registers (sampler, row chicken; steered) |
| `0x22000` | Blitter command streamer (BCS0) |
| `0x40000–0x7ffff` | Display engine |
| `0x101008` | GGTT flush control |
| `0x130044` | GT forcewake ack |
| `0x138124–0x13812c` | PCODE mailbox |
| `0x1381b4` | RPSTAT1 (current frequency) |
| `0x190000–0x1900ff` | Interrupt hierarchy |
| `0x1c0000`, `0x1c4000`, `0x1d0000`, `0x1d4000` | Video decode boxes VCS0…VCS3 (physical instances; Xe-LP exposes instances 0 and 2) |
| `0x1c8000`, `0x1d8000` | Video enhancement boxes VECS0, VECS1 |
| `0x1cc000…` | SFC status |

## 5. Register reference

The full lists are in [Gen12XeLP.Registers.md](Gen12XeLP.Registers.md). This section explains the registers that the sequences in
this document use. All are 32-bit unless stated. "Masked" means bits 31:16 are write enables for bits 15:0: to set bit n write
`(1 << (n + 16)) | (1 << n)`, to clear it write `1 << (n + 16)`; a masked multi-bit field is written with all its mask bits set.

### 5.1 Aux table (GAM)

| Offset | Name | Description |
|---|---|---|
| `0x4200` (64-bit: `0x4200` low, `0x4204` high) | GFX_AUX_TABLE_BASE_ADDR | Render engine: graphics virtual address of the level-3 aux table. Must be 32 KiB aligned. Saved and restored with the context. |
| `0x4208` | GFX_CCS_AUX_INV | Render: write bit 0 = 1 to invalidate the aux TLB; hardware clears it when done. |
| `0x4210`/`0x4214`, `0x4218` | VD0 base (low/high), VD0 invalidate | Video decode box 0. |
| `0x4220`/`0x4224`, `0x4228` | VD1 base, VD1 invalidate | Video decode box 1 (not exposed on Xe-LP). |
| `0x4230`/`0x4234`, `0x4238` | VE0 base, VE0 invalidate | Video enhancement box 0. |
| `0x4248` | BCS invalidate | Blitter. There is no blitter aux-table base on 12.0 (below). |
| `0x4290`/`0x4294`, `0x4298` | VD2 base, VD2 invalidate | Video decode box 2. |
| `0x42a0`/`0x42a4`, `0x42a8` | VD3 base, VD3 invalidate | Video decode box 3 (not exposed on Xe-LP). |
| `0x42b0`/`0x42b4`, `0x42b8` | VE1 base, VE1 invalidate | Video enhancement box 1 (not exposed on Xe-LP). |
| `0x42c0`/`0x42c4`, `0x42c8` | COMPCS0 base, invalidate | Compute engine; listed by the PRM but no Xe-LP part has one. |
| `0x43f4` | AUX_ERR_DBG | Aux-table error debug (read to diagnose a bad table). |

Sources: the invalidate offsets for render, VD0, VE0, BCS, VD2 and COMPCS0 are in the kernel header (`intel_gt_regs.h`); every base
and invalidate offset of the video and compute engines is in Intel's media driver (`mhw_mmio_g12.h`) and in TGL PRM Vol 8 (the
per-engine "user mode non-privileged registers" tables, which list each engine's own base/invalidate triple as writable from user
batches). The bases therefore follow the "invalidate minus 8" pattern for every engine that has one.

**The blitter has no aux-table base on 12.0.** TGL PRM Vol 8 lists no aux register among the blitter's non-privileged registers,
and the blitter's context image has MI_NOOPs where the video engines save their aux base (see
[Gen12XeLP.ContextImage.md](Gen12XeLP.ContextImage.md), section 2). `0x4240`/`0x4244` as a blitter base appears only in the Xe-HPG
description (`gen125.xml`) and in the media driver's files for later media IP (`mhw_mmio_xe2_lpm_base.h`). The kernel still writes the
blitter invalidate register `0x4248` and sets the CCS-flush bit of MI_FLUSH_DW on the copy engine (`gen8_engine_cs.c`), so the
blitter does use the aux TLB: which table it walks is not documented (section 19). Mesa: on 12.0 its Vulkan driver loads `0x4210`
(the VD0 register) from both its video and its copy queues; from the copy queue the PRM's allow list makes that load a no-op in an
unprivileged batch (section 16.4), so it only takes effect if the kernel runs the batch privileged. iris loads nothing on the
blitter. For render work both load `0x4200`; for compute work iris loads `0x42c0` (COMPCS0) only when the kernel exposes a compute
engine (never on 12.0, so it falls back to `0x4200`), while the Vulkan driver's compute-queue setup loads `0x42c0` on every Gen12 part.

What the media driver loads (`codechal_mmc_g12.cpp`, `mhw_vebox_g12_X.cpp`): on a render context the render and COMPCS0 bases; on
a video-enhancement context the VE0 base; on a video-decode context both the VD0 and the VD2 bases with absolute offsets, so the
context works whichever box the kernel places it on.

Tiled-resource translation (TR-TT) registers, one block of six per engine (each block: `+0x0` TRTT_CR control, `+0x4` VA range,
`+0x8`/`+0xc` level-3 table base low/high, `+0x10` null-tile value, `+0x14` invalidate), all writable from user batches on their own
engine (TGL PRM Vol 8, the per-engine non-privileged register tables; the media driver's `mhw_mmio_g12.h` confirms only the
render block, as its remap range `0x4400`-`0x441f`):

| Engine | Block |
|---|---|
| Render | `0x4400`-`0x4414` |
| VD0 | `0x4420`-`0x4434` |
| VD1 | `0x4440`-`0x4454` |
| VE0 | `0x4460`-`0x4474` |
| Blitter | `0x4480`-`0x4494` |
| VD2 | `0x4520`-`0x4534` |
| VD3 | `0x4540`-`0x4554` |
| VE1 | `0x4560`-`0x4574` |
| COMPCS0 | `0x4580`-`0x4594` |

### 5.2 Per-engine registers (offset from the engine base)

| Offset | Name | Fields |
|---|---|---|
| `0x030` | RING_TAIL | Tail offset in the ring (context-saved). |
| `0x034` | RING_HEAD | Head offset. |
| `0x038` | RING_START | GGTT address of the ring buffer. |
| `0x03c` | RING_CTL | `(ring size - 4096)` in bits 20:12, bit 0 = valid. |
| `0x050` | RING_PSMI_CTL (masked) | bit 7 wait-for-event power-down disable, bit 12 RC semaphore idle message disable. |
| `0x064`, `0x068` | IPEIR, IPEHR | Error identity and the header of the faulting instruction. |
| `0x06c` | INSTDONE | Per-unit done bits (layout in the companion). |
| `0x074`, `0x05c` | ACTHD low, high | Address being executed. |
| `0x080` | HWS_PGA | GGTT address of the hardware status page (4 KiB aligned). |
| `0x084` | CMD_BUF_CCTL | Cache control of the command buffer (context-saved on the render engine). |
| `0x094` | NOPID | Used as the "unused slot" value of the whitelist. |
| `0x098` | HWSTAM | Status-page write mask; set to all ones. |
| `0x09c` | MI_MODE (masked) | bit 8 STOP_RING, bit 9 MODE_IDLE (read-only), bit 12 nested batch buffer enable. |
| `0x0a8` | IMR | Per-engine interrupt mask (legacy; Gen11+ uses the registers in section 14). |
| `0x0b0`, `0x0b4`, `0x0b8` | EIR, EMR, ESR | Error identity, mask, status. Bit 0 = instruction error. |
| `0x0c0` | INSTPM (masked) | Instruction parser mode. |
| `0x0c4` | CMD_CCTL (masked field) | MOCS index used for command-streamer reads: bits 6:0 = `index << 1`; for writes: bits 13:7 = `index << 1`. |
| `0x0c8` | R_PWR_CLK_STATE | Requested slice/subslice/EU power state of the context. |
| `0x0d0` | RESET_CTL (masked) | bit 0 request reset, bit 1 ready to reset (read), bit 2 catastrophic error. |
| `0x110` | BBSTATE | Batch buffer state. |
| `0x140`, `0x168` | BBADDR low, high | Current batch address. |
| `0x158` | BB_OFFSET | Offset applied to batch-relative operations. |
| `0x180` | CCID | Current context ID. |
| `0x1c0` | BB_PER_CTX_PTR | GGTT address of the per-context batch; bit 0 valid, bit 2 force. |
| `0x1c4` | INDIRECT_CTX | GGTT address of the indirect-context batch, with its size in 64-byte lines in the low bits. |
| `0x1c8` | INDIRECT_CTX_OFFSET | Offset in the context image at which the indirect batch runs, in bits 15:6. Gen12 default value `0x0d`. |
| `0x204` | BLIT_CCTL (plain read-modify-write, not masked; context-saved) | Blitter only: destination MOCS in bits 14:8, source MOCS in bits 6:0 (each `index << 1`). |
| `0x234`, `0x238` | EXECLIST_STATUS low, high | Currently executing context. |
| `0x244` | CONTEXT_CONTROL (masked) | bit 0 engine-context restore inhibit, bit 2 save inhibit, bit 3 inhibit synchronous context switch, bit 7 run alone, bit 8 OA report enable. |
| `0x270 + 8n`, `0x274 + 8n` | PDPn low, high (n = 0…3) | Page-directory pointers; PDP0 holds the PML4 address in 4-level mode. |
| `0x29c` | RING_MODE (masked) | bit 3 disable legacy (ring) mode = execlists on; bit 10 pre-parser/prefetch disable; bit 15 run-list enable (older generations). |
| `0x358` | TIMESTAMP | Free-running engine timestamp. |
| `0x370 + 8i` (i = 0…5), `0x3c0 + 8(i - 6)` (i = 6…11) | CSB entry i | MMIO copy of the context status buffer (64-bit entries). |
| `0x3a0` | CONTEXT_STATUS_PTR (masked) | Read pointer bits 11:8, write pointer bits 3:0 (both 4 bits wide on Gen11+). |
| `0x3a8` | CTX_TIMESTAMP | Run time of the context, context-saved. |
| `0x4d0 + 4i` (i = 0…11) | FORCE_TO_NONPRIV | Whitelist slots (section 16.4). |
| `0x510 + 8n`, `0x514 + 8n` | EXECLIST_SQ_CONTENTS port n low, high (n = 0, 1) | Submit queue. |
| `0x550` | EXECLIST_CONTROL | bit 0 = load the submit queue. |
| `0x600 + 8n` | CS_GPR n (64-bit, n = 0…15) | General-purpose registers for MI_MATH and load/store. |
| `0x88c`, `0x890` | VCS_SFC_FORCED_LOCK, VCS_SFC_LOCK_STATUS | Video decode: bit 0 force lock; status bit 0 = SFC in use, bit 1 = lock acknowledged. |
| `0x2014`, `0x2018`, `0x201c` | VECS_SFC_USAGE, _LOCK_ACK, _FORCED_LOCK | Video enhancement: each uses bit 0. |
| `0x2914` | HCP_SFC_LOCK_STATUS | Video decode: bit 0 = HCP pipe is using the SFC. |
| `0x3f10` | VDBOX_CGCTL3F10 | Video decode clock gating; bit 22 = IECP unit clock gate disable. |

### 5.3 GT registers used in this document

| Offset | Name | Fields |
|---|---|---|
| `0xd00` | RPM_CONFIG0 | bits 5:3 crystal frequency: 0 = 24 MHz, 1 = 19.2 MHz, 2 = 38.4 MHz, 3 = 25 MHz; bits 2:1 timestamp shift parameter. |
| `0xfdc` | MCR_SELECTOR | bit 31 multicast, bits 30:27 slice, bits 26:24 subslice (section 6.3). |
| `0x20d8` | CS_DEBUG_MODE2 (masked) | bit 6 instruction-state cache invalidate. |
| `0x20e0` | FF_SLICE_CS_CHICKEN1 (masked) | bit 14 per-context preemption control. |
| `0x20ec` | CS_DEBUG_MODE1 (masked) | bit 1 fixed-function DOP clock gate disable. |
| `0x2580` | CS_CHICKEN1 (masked) | bit 0 3D object-level preemption (replay mode); bits 2:1 GPGPU preemption level: 0 mid-thread, 1 thread-group, 2 command. |
| `0x4000 + 4i` (i = 0…63) | GLOBAL_MOCS | Global MOCS control values (section 9.5). |
| `0x4800 + 4i` (i = 0…7) | PAT_INDEX | Private PAT entries (section 9.2). |
| `0x5584` | WM_CHICKEN2 | bit 5 wait-on-depth-stall-done disable. |
| `0x6604` | FF_MODE2 | bits 31:24 GS timer, bits 23:16 tessellation DS timer, lower bytes HS and VS timers (layout in the companion). |
| `0x7010` | COMMON_SLICE_CHICKEN1 (masked) | bit 14 RCC RHWO optimisation disable (mask bit 30); bit 9 HiZ plane optimisation disable (mask bit 25). Both from `gen120.xml`; bit 10 is the Gen7 position of the RHWO bit and is not used on Gen12. |
| `0x7018` | HIZ_CHICKEN (masked) | bit 13 HiZ depth-test LE/GE optimisation disable; bit 14 (DG1) HiZ read-suppression optimisation disable. |
| `0x7300` | COMMON_SLICE_CHICKEN4 (masked) | bit 6 disable TDC load-balancing calculation. |
| `0x7304` | COMMON_SLICE_CHICKEN3 (masked) | bit 9 disable CPS-aware colour pipe; bit 11 blend embargo fix disable in RCC; bit 12 (DG1) float-point blend strict mode. |
| `0x9118` | MIRROR_FUSE3 | bits 3:0: L3 bank disable bits (inverted to get the present banks). |
| `0x9134` | EU_DISABLE | bits 7:0: one bit per pair of EUs, 1 = disabled. |
| `0x9138` | GT_SLICE_ENABLE | bits 7:0 slice enable; reads 1 on every Xe-LP part. |
| `0x913c` | GT_GEOMETRY_DSS_ENABLE | One bit per dual-subslice, 1 = present. |
| `0x9140` | GT_VEBOX_VDBOX_DISABLE | bits 7:0 video-decode-box disable, bits 19:16 video-enhancement-box disable (1 = fused off). |
| `0x941c` | GDRST | Reset domains (section 15.4). |
| `0x9424` | MISCCPCTL | bit 0 DOP clock gate enable, bit 1 render DOP clock gate enable. |
| `0x94e4` | UNSLICE_UNIT_LEVEL_CLKGATE2 | bit 19 VS unit clock-gate disable (DG1 workaround). |
| `0x9528` | SUBSLICE_UNIT_LEVEL_CLKGATE2 (steered) | bit 9 CPSS unit clock-gate disable (DG1 workaround). |
| `0x9550` | DFR_RATIO_EN_AND_CHICKEN (steered) | bit 9 DFR disable. |
| `0xa008` | RPNSWREQ | Requested frequency: bits 31:23 = ratio in units of 16.67 MHz. |
| `0xa024` | RP_CONTROL | bit 7 enable, bits 10:9 media mode (2 = hardware normal), bit 8 media-is-graphics, bits 5:3 up mode (2 = busy average), bits 2:0 down mode (2 = idle average). |
| `0xa090` | RC_CONTROL | bit 31 hardware enable, evaluation-interval mode field starting at bit 27 (value 1 = timeout mode), bit 18 RC6 enable. |
| `0xa188` | FORCEWAKE_GT (masked) | GT domain request. |
| `0xa210` | PG_ENABLE | bit 0 render power gate, bit 1 media, bit 2 media sampler, bit `3 + 2n` HCP of video box n, bit `4 + 2n` MFX of video box n. |
| `0xa26c` | CTC_MODE | bit 0: 0 = timestamps derive from the crystal clock, 1 = from the divide logic. |
| `0xa278` | FORCEWAKE_RENDER (masked) | Render domain request. |
| `0xa2a0` | PWRGT_DOMAIN_STATUS | bit 0 media awake, bit 1 render awake. |
| `0xa540 + 4n`, `0xa560 + 4n` | FORCEWAKE_MEDIA_VDBOX n, _VEBOX n (masked) | Video box domain requests. |
| `0xb004` | GARBCNTL | bit 7 bus hash control exclusion. |
| `0xb020 + 4i` (i = 0…31) | LNCFCMOCS | L3 control values, two 16-bit entries per register. |
| `0xceb8`, `0xcebc` | FAULT_TLB_DATA0, 1 | Faulting address: DATA0 = address bits 43:12 (as bits 31:0), DATA1 bits 3:0 = address bits 47:44, DATA1 bit 4 = fault was in the GGTT. |
| `0xcec4` | RING_FAULT_REG | bit 0 valid, bits 2:1 fault type, bits 10:3 source ID, bits 16:12 engine ID. Write the register with bit 0 cleared to re-arm. |
| `0xced8`, `0xcedc`, `0xcee0`, `0xcee4` | GFX, VD, VE, BLT TLB_INV_CR | TLB invalidation request per engine class (section 9.6). |
| `0xcf68` | GAM_DONE | GAM idle status. |
| `0xd50 + 4n`, `0xd70 + 4n`, `0xd84`, `0x130044` | Forcewake acks: VDBOX n, VEBOX n, render, GT | bit 0 = kernel request acknowledged, bit 15 = fallback acknowledged. |
| `0xe18c` | SAMPLER_MODE (masked, steered) | bit 0 indirect-state base-address override; bit 5 headerless messages for preemptable contexts; bit 15 small-PL enable. |
| `0xe48c` | ROW_CHICKEN4 (masked, steered) | bit 9 TDL push disable. |
| `0xe4f4` | ROW_CHICKEN2 (masked, steered) | bit 14 disable early read; bit 8 push-constant dereference hold disable; bit 15 disable read suppression. |
| `0x101008` | GFX_FLSH_CNTL | Write bit 0 = 1 after changing GGTT entries. |
| `0x138124`, `0x138128`, `0x13812c` | PCODE_MAILBOX, DATA0, DATA1 | Mailbox: bit 31 = busy/run, bits 7:0 command (and error code on completion). |
| `0x1381b4` | RPSTAT1 | bits 19:11 current actual frequency ratio, bits 10:0 voltage. |

## 6. Access patterns

### 6.1 Forcewake

Registers outside the always-on ranges read as garbage and ignore writes unless their power domain is awake. Xe-LP has these domains:

| Domain | Request (masked) | Ack |
|---|---|---|
| GT | `0xa188` | `0x130044` |
| Render | `0xa278` | `0xd84` |
| Video decode box n | `0xa540 + 4n` | `0xd50 + 4n` |
| Video enhancement box n | `0xa560 + 4n` | `0xd70 + 4n` |

Only the domains of engines that exist after fuse decoding are used. To wake a domain:

1. Wait until ack bit 0 is clear (up to 50 ms).
2. Write `0x00010001` to the request register (set kernel bit 0 through its mask bit).
3. Wait until ack bit 0 is set (up to 50 ms).
4. If either wait times out, use the fallback handshake, up to 10 passes: wait for ack bit 15 to clear; write `0x80008000` (set
   bit 15); delay `10 µs × pass`; wait for ack bit 15 to be set; check whether ack bit 0 now has the wanted value; write
   `0x80000000` (clear bit 15); stop when it has.

To release, write `0x00010000`. Several domains may be requested first and their acks awaited afterwards. At start-up and after a
reset clear all request bits by writing `0xefff0000` to each request register (bit 12 is left alone on Gen12), without waiting for
acks. Bit 1 of the request registers is reserved for user-space-initiated wakes.

Which domain a register needs (Gen12 table; an offset not listed needs none):

| Range | Domain | Range | Domain |
|---|---|---|---|
| `0x2000–0x26ff` | render | `0xb400–0xcfff` | GT |
| `0x2700–0x27ff` | GT | `0xd800–0xd8ff` | render |
| `0x2800–0x2aff` | render | `0xd900–0xdbff` | GT |
| `0x2b00–0x2fff` | GT | `0xdc00–0xefff` | render |
| `0x3000–0x3fff` | render | `0xf000–0x147ff` | GT |
| `0x4000–0x51ff` | GT | `0x14800–0x1ffff` | render |
| `0x5200–0x7fff` | render | `0x20000–0x20fff` | VDBOX0 |
| `0x8000–0x813f` | GT | `0x21000–0x21fff` | VDBOX2 |
| `0x8140–0x815f` | render | `0x22000–0x23fff` | GT |
| `0x8200–0x82ff` | GT | `0x24180–0x249ff` | GT |
| `0x8300–0x84ff` | render | `0x24a00–0x251ff` | render |
| `0x8500–0x94cf` | GT | `0x25200–0x255ff` | GT |
| `0x94d0–0x955f` | render | `0x25600–0x2567f`, `0x25a00–0x25a7f` | VDBOX0 |
| `0x9800–0xafff` | GT | `0x25680–0x259ff`, `0x25a80–0x2ffff` | VDBOX2 |
| `0xb000–0xb3ff` | render | `0x30000–0x3ffff` | GT |
| `0x1c0000–0x1c3fff`, `0x1cc000–0x1cffff` | VDBOX0 | `0x1c8000–0x1cbfff` | VEBOX0 |
| `0x1d0000–0x1d3fff` | VDBOX2 | `0x40000–0x1bffff` (display and others) | none |

Note that the blitter engine block (`0x22000`) is in the GT domain, not the render domain.

Shadowed registers can be **written** without forcewake (the write is latched and applied when the domain wakes): for every engine
base, `base + 0x30` (ring tail) and `base + 0x510…0x550` (submit queue and its control); also `0xa008–0xa00c`, `0xa188`, `0xa278`,
`0xa540–0xa56c`, `0xc4c8`, `0xc4d4`, `0xc600`. Submission therefore needs no forcewake.

### 6.2 Masked registers and workaround application

A workaround is a (register, bits to clear, bits to set, bits to verify) tuple. GT and engine workarounds are applied by MMIO
read-modify-write under forcewake, after every reset and resume, and verified by reading back. Context workarounds live in the
context image: they are emitted as one MI_LOAD_REGISTER_IMM into the first batch of a new context (between two flushes) and become
part of the saved state. Section 16 lists them.

### 6.3 Multicast and steered registers (MCR)

Some register ranges are replicated per dual-subslice or per L3 bank: `0x8150–0x815f`, `0x9520–0x955f`, `0xb100–0xb3ff`,
`0xde80–0xe8ff`, `0x24a00–0x24a7f`. A write goes to all replicas; a read returns the replica selected by `MCR_SELECTOR` (`0xfdc`).
A read from a replica that is fused off returns 0, so the selector must point at a present one:

1. Once at initialisation (as a GT workaround, so it is re-applied after reset): set slice = 0 and subslice = index of the lowest
   set bit of `GT_GEOMETRY_DSS_ENABLE` in `MCR_SELECTOR` (bits 30:27 and 26:24). After this, plain reads of per-DSS registers are
   valid.
2. L3 bank registers (`0xb100–0xb3ff`) are steered by the same subslice field. Compute the present banks as
   `~MIRROR_FUSE3 & 0xf`. If the bank with the same index as the default subslice is present, nothing more is needed. Otherwise each
   read of an L3 bank register must be steered explicitly: save `MCR_SELECTOR`, write it with the subslice field = index of the
   lowest present bank (slice field 0), read the register, restore the selector.
3. To write a single replica (rare), clear bit 31 (multicast) and set the slice/subslice fields for the duration of the write, then
   restore.

The selector and the access must not be interleaved with another steered access; serialise them with a lock.

### 6.4 PCODE mailbox

Used for frequency tables and, on DG1, to wait for firmware initialisation.

The mailbox register is outside every forcewake domain. Its command word holds the command in bits 7:0, parameter 1 in bits 15:8
and parameter 2 in bits 23:16.

1. Fail with "busy" if `PCODE_MAILBOX` bit 31 is set.
2. Write DATA0 and DATA1 (0 when unused), then write `0x80000000 | command word` to `PCODE_MAILBOX`.
3. Poll until bit 31 clears (fast poll up to 500 µs for reads and 250 µs for writes, then a sleeping poll: 20 ms for reads, a
   caller-chosen time for writes). On completion bits 7:0 hold a status: 0 success, 1 illegal command, 2 timeout, 3 illegal data,
   4 illegal sub-command, 6 locked, 0x10 minimum-frequency table ratio out of range, 0x11 rejected. Read results from DATA0/DATA1.

A "request until acknowledged" transaction (used for the DG1 status query) repeats a read with DATA0 = request until
`DATA0 & reply_mask == reply` or a non-zero status comes back, polling every 10 µs up to the caller's time limit.

DG1 start-up: wait for bit 31 to be clear (polling up to 10 s), then repeat command `0x7e` (status) with DATA0 = 0 until the
returned DATA0 has bit 0 set (initialisation complete), within the same limit. If either step fails, log a notice and do both again
with a 180 s limit; if that also fails, defer the probe.

### 6.5 Engine command-streamer register access from batches

MI_LOAD_REGISTER_IMM, MI_LOAD_REGISTER_MEM, MI_STORE_REGISTER_MEM and MI_LOAD_REGISTER_REG take absolute MMIO offsets. Two header
bits change that (intel-media-driver `mhw_mi_hwcmd_g12_X.h`, which carries the hardware description of these commands):

- **Bit 19, add CS MMIO start offset** (Gen11+). The register address is an offset from the executing engine's MMIO base: bits 22:2
  of the address are a dword offset added to the base. While the hardware restores a context image only bits 11:2 are used, so
  offsets in an image must be below `0x1000`. Example: address `0x2000` with bit 19 set, executed on the render engine (base
  `0x2000`), writes `0x4000`.
- **Bit 17, MMIO remap enable.** The address is looked up, before any other use, in a remap table of the executing engine's
  class, which maps the instance-0 address of a per-instance register to the copy belonging to the instance that runs the command.
  There is one table for render and compute together (so a render-engine address also reaches the compute engine's copy), one for
  video decode and one for video enhancement; the description names no table for the blitter, which has a single instance. Software can therefore write instance-0 addresses
  (VD0's `0x4210` aux base, for example) into a batch or context without knowing which instance will run it. The kernel sets it on
  the aux-invalidation write (`gen8_engine_cs.c`, section 10.5); the context image's aux section uses it on every engine
  (header `0x1102100F`, [Gen12XeLP.ContextImage.md](Gen12XeLP.ContextImage.md)).
- MI_LOAD_REGISTER_REG has separate bits for its two addresses: bit 16 remap and bit 18 add-offset for the source, bit 17 remap
  and bit 19 add-offset for the destination.

The table contents themselves are not published. The media driver sets the remap bit only on a render or compute context, and
only for addresses in these ranges, which shows what the render/compute table covers: `0x2000`-`0x27ff` (render command streamer),
`0x4200`-`0x420f` (render aux table), `0x4400`-`0x441f` (render TR-TT), and the compute front ends `0x1a000`-`0x1a7ff`,
`0x1c000`-`0x1c7ff`, `0x1e000`-`0x1e7ff`, `0x26000`-`0x267ff` (`mhw_mi_g12_X.h`, `mhw_mmio_g12.h`). On video engines it uses
absolute addresses of each instance (both VD0 and VD2 aux bases), not remapping.

Bit 12 of an LRI header forces a posted write. From an unprivileged batch only the registers the hardware allows (section 16.4)
can be written; a load to any other register is turned into a no-op.

## 7. Initialization

### 7.1 Order

The order below is the dependency order; registers and values are given in the sections referred to. Hold forcewake on all domains
from step 4 to the end.

1. **Map** the register half of BAR 0. Read the device ID and revision; derive platform and stepping (section 1).
2. **DG1 only:** wait for PCODE initialisation (section 6.4). Probe LMEM (section 4.1).
3. **Forcewake reset:** clear every request register (section 6.1). Then wake all domains.
4. **Fuses** (section 7.2): engines present, dual-subslices, EUs, L3 banks.
5. **Reset** the GT once if the previous owner (firmware, another driver) left engines running: full reset through GDRST (section
   15.4), after disabling RC6 and interrupts.
6. **Interrupts:** mask and disable everything (section 14.2).
7. **GGTT:** read its size from config `0x50`, map it, point every entry at a scratch page, write `GFX_FLSH_CNTL` (section 9.1).
8. **PAT:** program the eight `PAT_INDEX` registers (section 9.2).
9. **Steering:** program `MCR_SELECTOR` (section 6.3). This is the first entry of the GT workaround list.
10. **GT workarounds** (section 16.1), then **global MOCS** and **L3 MOCS** tables (section 9.5).
11. **Firmware:** load HuC and GuC if they are to be used (section 8). With GuC submission the per-engine execlist steps below are
    replaced by the GuC's; everything else is unchanged.
12. **Per engine** (section 7.3): status page, execlist mode, error masks, engine workarounds, whitelist.
13. **Interrupts on** (section 14.2).
14. **Default context image:** for each engine class, create a context with restore inhibited, apply the context workarounds, run an
    empty request so the hardware saves its power-on state, and keep a copy of the saved register state and engine state as the
    template for every later context (section 10.2).
15. **Power management:** RC6 and RPS (section 15).

After a GPU reset, a resume from suspend, or RC6 context loss, repeat steps 8 to 13 (PAT, steering, workarounds, MOCS, engines,
interrupts).

### 7.2 Fuse decoding

- **Slices:** `GT_SLICE_ENABLE` bits 7:0 must read 1 (one slice).
- **Dual-subslices:** `GT_GEOMETRY_DSS_ENABLE` (`0x913c`), one bit per DSS, up to 6.
- **EUs:** `EU_DISABLE` (`0x9134`) bits 7:0, inverted; each bit stands for a pair of EUs, so bit k enables EUs 2k and 2k+1 of every
  present DSS. EUs per DSS = 2 × popcount; 16 on an unfused part.
- **L3 banks:** `~MIRROR_FUSE3 (0x9118) & 0xf`; each set bit is a pair of banks (4 bits, up to 8 banks). The kernel uses this mask
  for steering, not for counting; Mesa takes the bank count (8 on GT2, 4 on GT1 and GT0.5) from its device table.
- **Video engines:** read `GT_VEBOX_VDBOX_DISABLE` (`0x9140`). Video decode box i exists if bit i of bits 7:0 is clear; video
  enhancement box j exists if bit `16 + j` is clear. Remove the engines whose box is fused off.
- **SFC:** on Gen12 an even-numbered video decode box always has SFC access; an odd-numbered one has it only if the preceding even
  box is fused off. A video enhancement box always has it. SFC instance of decode box i is `i / 2`, of enhancement box j is `j`.

Power-gating granularity on these parts is the slice only; subslice and EU counts cannot be changed through `R_PWR_CLK_STATE`.

### 7.3 Engine bring-up (execlist mode)

For each present engine, with `base` its MMIO base:

1. Program the engine's MOCS-related workaround `CMD_CCTL` (section 16.2). `BLIT_CCTL` on the blitter is context state and is set
   through the context workarounds (section 16.3).
2. `HWSTAM (base + 0x98) = 0xffffffff`.
3. `RING_MODE (base + 0x29c) = 0x00080008` (masked-set bit 3: leave legacy ring mode, i.e. enable execlists).
4. `MI_MODE (base + 0x9c) = 0x01000000` (masked-clear STOP_RING).
5. `HWS_PGA (base + 0x80)` = GGTT address of a zeroed 4 KiB status page; read it back to post the write.
6. Reset the context-status pointers: `CONTEXT_STATUS_PTR (base + 0x3a0) = 0xffff0b0b` (read = write = 11, the last entry), set the
   driver's read index to 11, and fill the 12 status entries in the status page with all ones.
7. Errors: `EMR (base + 0xb4) = 0xffffffff`, `EIR (base + 0xb0) = 0xffffffff` (clear), check `ESR (base + 0xb8)` reads 0 (if not,
   the engine needs a reset), then `EMR = 0xfffffffe` (unmask the instruction-error bit only).
8. Apply the engine workaround list and write the whitelist slots (sections 16.2, 16.4).
9. Unmask the engine's interrupts (section 14.2).

## 8. Firmware

GuC and HuC are optional on these platforms. The i915 driver's defaults: Tiger Lake and Rocket Lake use neither (execlist
submission); Alder Lake S loads the GuC only to authenticate the HuC and keeps execlists; DG1, Alder Lake P/N and all Raptor Lake
variants use GuC submission and load the HuC. The xe driver always uses GuC submission. Container format, authentication, loading and the
GuC protocols are in
[GuCHuC.md](GuCHuC.md). File names under the firmware directory:

| Platform | GuC | HuC |
|---|---|---|
| Tiger Lake, Rocket Lake | i915: `i915/tgl_guc_70.1.1.bin`; xe: `i915/tgl_guc_70.bin` (70.44.1 or newer) | i915: `i915/tgl_huc_7.9.3.bin`; xe: `i915/tgl_huc.bin` |
| DG1 | `i915/dg1_guc_70.bin` (70.5.1 or newer for i915, 70.44.1 for xe) | `i915/dg1_huc.bin` (both drivers) |
| Alder Lake S, Raptor Lake S, Alder Lake N | i915: `i915/tgl_guc_70.bin` (70.12.1 or newer), then `i915/tgl_guc_70.1.1.bin`, then `i915/tgl_guc_69.0.3.bin`; xe: `i915/tgl_guc_70.bin` (70.44.1 or newer) | i915: `i915/tgl_huc.bin`, then `i915/tgl_huc_7.9.3.bin`; xe: `i915/tgl_huc.bin` |
| Alder Lake P, Raptor Lake P/U | i915: `i915/adlp_guc_70.bin` (70.12.1 or newer), then `i915/adlp_guc_70.1.1.bin`, then `i915/adlp_guc_69.0.3.bin`; xe: `i915/adlp_guc_70.bin` (70.44.1 or newer) | as Alder Lake S |

The xe driver gives Alder Lake N its own table entry, which names the same `tgl` image as Alder Lake S. In i915, Raptor Lake S and
P/U are sub-platforms of Alder Lake S and P and take their entries.

Alder Lake N deliberately uses the Alder Lake S image: the two Alder Lake images differ only in support for the hardware-configuration
table, which Alder Lake N does not have. Where several names are listed they are tried in that order. The display engine's DMC
firmware is covered in [DisplaySkylakeAndLater.md](DisplaySkylakeAndLater.md).

GuC-related workaround flags on these platforms (xe driver): poll the command streamer instead of relying on semaphore interrupts
(Wa_22012773006); add the `LNCFCMOCS` registers to the GuC's save/restore list for the render engine (Wa_1607983814).

## 9. Memory management

### 9.1 Global GTT

One 64-bit entry per 4 KiB page, in the upper half of BAR 0.

| Bits | Field |
|---|---|
| 0 | Present |
| 1 | Local memory (DG1: the page is in LMEM and the address is an LMEM offset) |
| 45:12 | Page address |

No cache or PAT bits exist in a Gen12 GGTT entry. After writing entries, write `GFX_FLSH_CNTL (0x101008) = 1`; because the GGTT is
mapped write-combined this uncached write also flushes the pending entry writes. Unused entries point at a scratch page. The GGTT is
used for context images, ring buffers, status pages, the GuC, and display framebuffers.

### 9.2 Private PAT

| Index | `0x4800 + 4i` value | Meaning |
|---|---|---|
| 0 | 3 | Write-back |
| 1 | 1 | Write-combining |
| 2 | 2 | Write-through |
| 3 | 0 | Uncached |
| 4–7 | 3 | Write-back (unused by software) |

Xe-LP PAT entries have no LLC-target or age fields. Software maps "uncached" to index 3, "cached" (with or without L3) to index 0 and
"write-through/display" to index 2; Mesa uses index 0 for ordinary buffers and index 1 for scan-out and write-combined mappings.

### 9.3 Per-process GTT

Four levels (PML4, PDP, PD, PT), 9 bits each, 48-bit addresses; the context image holds the PML4 address in PDP0. DG1 is restricted
to 47 bits by Wa_16011227922. Entries are 64 bits:

| Bits | PTE field |
|---|---|
| 0 | Present |
| 1 | Writable (clear for read-only mappings) |
| 3 | PAT index bit 0 |
| 4 | PAT index bit 1 |
| 7 | PAT index bit 2 |
| 11 | Local memory (DG1) |
| 47:12 | Page address |

Directory entries (PML4E, PDPE, PDE) carry present + writable and the address of the next level; the kernel leaves their cache bits
zero (write-back) and sets bits 3 and 4 only for an uncached scratch mapping. In a PDE, bit 7 marks a 2 MiB page and bit 6 marks a
page table whose entries are used in 64 KiB units (every 16th PTE is consulted). Bit 11 has a meaning only in a PTE (local memory).
Unused entries point at per-level scratch pages. There is no per-page TLB invalidation from the CPU side for PPGTT; see section 9.6.

### 9.4 The aux table (CCS translation)

On Gen12 a compressed surface has no pointer to its CCS in the surface state. Instead, whenever an engine touches a page of a
surface whose state says it is compressed, the hardware looks the main-surface address up in the aux table of the executing context
and finds the CCS address and the format information there. The table belongs to the address space, is built by the driver in
ordinary graphics memory, and must stay mapped in every batch that can touch a compressed surface.

**Geometry.** The CCS of a surface is 1/256 the size of the main surface: each 64 KiB of main surface corresponds to 256 bytes of
CCS. The main-surface pitch maps to a CCS
pitch 8 times smaller (512 bytes of main pitch to 64 bytes of CCS pitch).

| Level | Indexed by main address bits | Entries | Table size and alignment | Entry points to |
|---|---|---|---|---|
| L3 | 47:36 | 4096 | 32 KiB, 32 KiB aligned | L2 table |
| L2 | 35:24 | 4096 | 32 KiB, 32 KiB aligned | L1 table |
| L1 | 23:16 | 256 | 8 KiB (only 2 KiB used), 8 KiB aligned | 256 bytes of CCS for one 64 KiB main page |

All entries are 64 bits.

| Entry | Bits | Field |
|---|---|---|
| L3 | 0 | Valid |
| L3 | 47:15 | Address of the L2 table |
| L2 | 0 | Valid |
| L2 | 47:13 | Address of the L1 table |
| L1 | 0 | Valid |
| L1 | 47:8 | Address of the CCS data for this 64 KiB main page (256-byte aligned) |
| L1 | 53:52 | Tile mode of the main surface: 0 = Ys, 1 = Y |
| L1 | 56:54 | Bits-per-pixel code (below) |
| L1 | 57 | Luma/chroma: 0 for plane 0, 1 for a chroma plane (plane index above 0) |
| L1 | 63:58 | Format code (below) |

Bits-per-pixel code: for non-YUV formats by bits per block: 16 → 0, 8 → 4, 32 → 5, 64 → 6, 128 → 7. For YUV formats: packed 4:2:2
(YCRCB normal and swap-Y) and 8-bit planar 4:2:0 → 3, 12-bit planar → 2, 10-bit planar → 1, 16-bit planar → 0.

Format code (bits 63:58), by surface format:

| Code | Formats |
|---|---|
| `0x0a` | R8_UNORM, R8G8_UNORM, A8_UNORM; R8G8B8A8, B8G8R8A8 and B8G8R8X8 UNORM and UNORM_SRGB; the 16-bit packed formats B5G6R5, B5G5R5A1, B5G5R5X1, B4G4R4A4 (UNORM and UNORM_SRGB), A1B5G5R5_UNORM and A4B4G4R4_UNORM |
| `0x10` | R16_FLOAT, R16G16_FLOAT, R16G16B16A16_FLOAT, R16G16B16X16_FLOAT |
| `0x11` | R32_FLOAT, R32G32_FLOAT, R32G32B32A32_FLOAT, R32G32B32X32_FLOAT |
| `0x12` | R32_SINT, R32G32_SINT, R32G32B32A32_SINT |
| `0x13` | R32_UINT, R32G32_UINT, R32G32B32A32_UINT, R24_UNORM_X8_TYPELESS |
| `0x14` | R16_UNORM, R16G16_UNORM, R16G16B16A16_UNORM |
| `0x15` | R16_SNORM, R16G16_SNORM, R16G16B16A16_SNORM |
| `0x16` | R16_SINT, R16G16_SINT, R16G16B16A16_SINT |
| `0x17` | R16_UINT, R16G16_UINT, R16G16B16A16_UINT |
| `0x18` | R10G10B10A2_UNORM (and sRGB), B10G10R10A2_UNORM (and sRGB) |
| `0x19` | R10G10B10_FLOAT_A2_UNORM |
| `0x1a` | R10G10B10A2_UINT |
| `0x1b` | R8_SNORM, R8G8_SNORM, R8G8B8A8_SNORM |
| `0x1c` | R8_SINT, R8G8_SINT, R8G8B8A8_SINT |
| `0x1d` | R8_UINT, R8G8_UINT, R8G8B8A8_UINT |
| `0x1e` | R11G11B10_FLOAT |
| `0x0f` | Planar 4:2:0, 8 bit (NV12) |
| `0x07` | Planar 4:2:0, 10 bit (P010) |
| `0x08` | Planar 4:2:0, 12 and 16 bit (P012, P016) |
| `0x03` | YCRCB normal (YUY2) |
| `0x0b` | YCRCB swap-Y (UYVY) |

Any other format cannot be mapped (and so cannot be compressed).

**Maintaining the table.**

1. Allocate the L3 table (zeroed) when the address space is created. Allocate L2 and L1 tables on demand from pinned memory that
   has fixed graphics addresses; Mesa carves all tables out of 1 MiB buffers and adds every such buffer to every batch.
2. To map a surface: the main-surface address and size must be 64 KiB aligned, and the CCS address 256-byte aligned (in practice the
   CCS allocation is 4 KiB aligned). For each 64 KiB step `i`: walk L3 → L2 → L1 (creating and validating missing tables), and
   write the L1 entry `(ccs_address + 256 × i) | format bits | 1`.
3. Several surfaces or views can share a 64 KiB main page only with identical L1 content; keep a reference count per L1 entry.
   Writing a different value into a valid entry is refused (the two surfaces need different aux data). If a mapping fails part-way,
   undo the 64 KiB steps already mapped (decrement their counts as in step 4).
4. To unmap: when an entry's count reaches zero (or at once, with the count reset, when a whole virtual range is released), clear
   only the valid bit (bit 0) and leave bits 63:1 as they were. L2/L1 tables are never freed while the address space lives.
5. Keep a table generation number and increment it only when stale translations could be cached: when a new mapping is written
   into an invalid entry whose bits 63:1 are non-zero and differ from the new value (the entry was used before for other data),
   or when an unmapped entry's remaining bits 63:1 happen to be all zero (it can no longer be told apart from a never-used entry).
   A plain unmap and a remap with identical content need no invalidation, and neither does the first mapping of a never-used
   entry. Each engine context that uses the table compares the number before its next batch and, if it changed, invalidates the
   engine's aux TLB (below).

**Giving the table to the hardware.** Per context and engine, load the 64-bit L3 address into the engine's aux-table base register
with a 2-register MI_LOAD_REGISTER_IMM (`0x4200` = low 32 bits, `0x4204` = high 32 bits on the render engine). It is context state,
so once per context is enough. The address must be 32 KiB aligned.

**Invalidating the aux TLB** (from inside a batch, render engine):

1. Emit an end-of-pipe synchronisation PIPE_CONTROL with: DC (data cache) flush, L3 fabric flush (bit 27 of dword 1), CS stall,
   render-target cache flush, depth cache flush (and depth stall, Wa_1409600907).
2. `MI_LOAD_REGISTER_IMM`: register `0x4208`, value 1.
3. Wait for the hardware to clear it: `MI_SEMAPHORE_WAIT` in register-poll mode on `0x4208`, comparing "equal to 0" (HSD 22012751911):
   five dwords `0x0e000003 | (1 << 16) | (1 << 15) | (4 << 12)` (token form, register poll, poll mode, compare equal), semaphore
   data 0, register offset, 0, 0.

The kernel performs steps 2 and 3 itself for every engine that has an invalidation register: on every flush that invalidates caches
before a user batch, and in the indirect-context batch on every context restore (section 10.6), using the engine's own register
(`0x4208` render, `0x4218`/`0x4298` video decode, `0x4238` video enhancement, `0x4248` blitter) and, on the blitter, with the CCS
flush bit (bit 16) set in the preceding MI_FLUSH_DW. A user-mode driver must still do it when it changes the table in the middle of
a context's life, as described in step 5 above. For a compute batch on the render engine the preceding flush is DC flush + L3
fabric flush + CS stall.

**Placement rules** (as used by Mesa): a buffer that may hold a compressed surface is aligned to 64 KiB. Inside it: main surface, then
the HiZ or MCS surface if any (at its own alignment), then the CCS at a 4 KiB boundary with size `main size / 256`, then the
clear-colour block (64 bytes; 4 KiB aligned when shared through a modifier). For a multisampled surface with both MCS and CCS the aux
table is still keyed on the main-surface address and points at the CCS; the MCS is passed in the surface state (section 11.4).

### 9.5 MOCS

A 7-bit field in surface state, buffer state and many commands holds `(index << 1) | protected-bit`. The index selects one of 64
entries. Two tables implement an entry: the **global MOCS** register `0x4000 + 4·index` (LLC/eLLC control, applies to all engines)
and the **L3 control** value, a 16-bit field in `LNCFCMOCS[index / 2]` (`0xb020 + 4·(index / 2)`; even index in bits 15:0, odd index
in bits 31:16).

Global control value fields: bits 1:0 cacheability (0 use page-table/PAT, 1 uncached, 2 write-through, 3 write-back); bits 3:2
target cache (0 page table, 1 LLC, 2 LLC+eLLC, 3 alternate); bits 5:4 LRU age management (LRUM); bit 6 AOM; bit 7 RSC; bits 10:8
skip-caching control (SCC); bits 13:11 PFM; bit 14 SCF (bypass LLC, "self-snoop off"); bits 16:15 class of service; bits 18:17 SSE.
L3 control value fields: bit 0 ESC (enable skip caching), bits 3:1 SCC, bits 5:4 cacheability (0 direct, 1 uncached, 3 write-back),
bit 6 global GO, bit 7 lookup.

Abbreviations in the tables: `WB` = cacheability 3 with target LLC and LRUM 3, i.e. control value `0x37`; `UC` = cacheability 1 with
target LLC, i.e. `0x05`; L3 `WB` = `0x30`, L3 `UC` = `0x10`.

Table for Tiger Lake and Rocket Lake ("TGL"), and for Alder Lake / Raptor Lake ("Gen12"); they differ only in entries 0 and 1:

| Index | Global control | L3 control | Use |
|---|---|---|---|
| 0 | TGL: as index 1. Gen12: as index 2 | same | Unused indices take this value (see below) |
| 1 | TGL: `0x00` (use page table), L3 `0x10`. Gen12: as index 2 | | "PTE" entry on TGL |
| 2 | `0x37` | `0x30` | L3 + LLC (the default for driver-internal buffers) |
| 3 | `0x05` | `0x10` | Uncached |
| 4 | `0x05` | `0x30` | L3 only |
| 5 | `0x37` | `0x10` | LLC only |
| 6 | `0x17` (LRUM 1) | `0x10` | LLC, age 0 |
| 7 | `0x17` | `0x30` | L3 + LLC, age 0 |
| 8 | `0x27` (LRUM 2) | `0x10` | LLC, age unchanged |
| 9 | `0x27` | `0x30` | L3 + LLC, age unchanged |
| 10 | `0x77` (AOM bit set) | `0x10` | LLC, no AOM |
| 11 | `0x77` | `0x30` | L3 + LLC, no AOM |
| 12 | `0x57` | `0x10` | LLC, no AOM, age 0 |
| 13 | `0x57` | `0x30` | L3 + LLC, no AOM, age 0 |
| 14 | `0x67` | `0x10` | LLC, no AOM, age unchanged |
| 15 | `0x67` | `0x30` | L3 + LLC, no AOM, age unchanged |
| 16 | `0x4005` (SCF) | `0x10` | Bypass LLC, uncached |
| 17 | `0x4005` | `0x30` | Bypass LLC, L3 |
| 18 | `0x60037` (SSE 3) | `0x30` | Self-snoop, L3 + LLC |
| 19 | `0x737` (SCC 7) | `0x30` | Skip caching, L3 + LLC 12.5% |
| 20 | `0x337` (SCC 3) | `0x30` | Skip caching 25% |
| 21 | `0x137` (SCC 1) | `0x30` | Skip caching 50% |
| 22 | `0x3b7` (RSC, SCC 3) | `0x30` | Skip caching 75% |
| 23 | `0x7b7` (RSC, SCC 7) | `0x30` | Skip caching 87.5% |
| 48 | `0x37` | `0x30` | Implicit L1 for the data port: HDC L1 + L3 + LLC |
| 49 | `0x05` | `0x30` | HDC L1 + L3 |
| 50 | `0x37` | `0x10` | HDC L1 + LLC |
| 51 | `0x05` | `0x10` | HDC L1 |
| 60 | `0x37` | `0x10` | Hardware special case: CCS |
| 61 | `0x05` | `0x30` | Hardware special case: displayable |
| 62, 63 | `0x37` | `0x10` | Reserved by hardware; programmed, never used |

Indices not listed are programmed with the value of the "unused" index: index 1 on TGL/RKL, index 2 on ADL/RPL.

Table for DG1 (no LLC, so every global control value is 0; only the L3 value matters):

| Index | L3 control | Use |
|---|---|---|
| 1 | `0x10` | Uncached |
| 5 | `0x30` | L3 write-back (also the value for unused indices) |
| 6 | `0x33` | L3, skip caching 50% (ESC, SCC 1) |
| 7 | `0x37` | L3 25% (SCC 3) |
| 8 | `0x3f` | L3 12.5% (SCC 7) |
| 48 | `0x30` | HDC L1 + L3 |
| 49 | `0x10` | HDC L1 |
| 60–63 | `0x10` | Reserved by hardware |

Programming: write all 64 global registers and all 32 `LNCFCMOCS` registers during GT initialisation and after every reset. The
"uncached" index (3; on DG1: 1) is also what the kernel programs into `CMD_CCTL` and `BLIT_CCTL`.

Indices user-mode drivers use (Mesa): on TGL/RKL/ADL/RPL internal buffers 2, displayable/shared buffers 61, uncached and blitter
source/destination 3, and index 48 for render targets, textures and constant buffers (but index 2 for staging and storage buffers);
on DG1 internal and displayable 5, uncached and blitter 1. Bit 0 of the 7-bit field marks protected content.

### 9.6 TLB invalidation

When pages are unmapped from an address space that an engine may still have cached translations for, each awake engine's TLB is
invalidated through MMIO, with the engine's forcewake domain held:

| Engine class | Register | Request value for instance n |
|---|---|---|
| Render | `0xced8` | `1 << n` |
| Video decode | `0xcedc` | masked: `(1 << (n + 16)) \| (1 << n)` |
| Video enhancement | `0xcee0` | masked: `(1 << (n + 16)) \| (1 << n)` |
| Blitter | `0xcee4` | `1 << n` |

The kernel holds all forcewake domains, writes the request for every awake engine, then (Wa_2207587034, Tiger Lake, Rocket Lake,
DG1 and the Alder/Raptor Lake parts) also writes 1 to the OA unit's TLB invalidation register `0xceec`, and only then waits. Poll
each engine's register until bit n reads 0 (busy-poll 100 µs, then sleep-poll up to 4 ms). A batch can also invalidate its own
engine's TLB: PIPE_CONTROL bit 18 on the render engine, MI_FLUSH_DW bit 18 elsewhere (section 10.5).

### 9.7 Surface layout rules new in Gen12

- CCS is supported only on Y-tiled (and Ys) main surfaces; never on linear, X or Yf tiling. A CCS-capable surface is 64 KiB aligned.
- A surface that will be scanned out with CCS needs a main pitch that is a multiple of 512 bytes (so that the CCS pitch is a
  multiple of 64).
- 3D surfaces with Ys tiling and 64 bits per pixel or more cannot have CCS. 3D surfaces cannot be fast-cleared or resolved in place
  on 12.0.
- Depth CCS requires HiZ. Depth with HiZ + CCS cannot be multisampled when write-through is used (sampling limitation). Stencil can
  have CCS, but not multisampled stencil.
- YUV and planar formats can have CCS (media compression); each plane has its own CCS and its own aux-table entries with the chroma
  bit set for planes above 0.
- Image alignment (from Mesa's layout code): depth buffers align to 8×4 pixels, except 16-bit depth: 8×8 for 1, 4 and 16 samples,
  16×4 for 2 and 8 samples.
  Stencil aligns to 16×8. Ys/Yf-tiled colour surfaces align to the tile dimensions. Everything else follows the Gen9 rules (see
  [Gen9Skylake.md](Gen9Skylake.md)).
- The mip tail of a 3D Ys/Yf surface that can have CCS must be limited (Wa_1207137018, as on Gen9).
- Framebuffer modifiers that expose these layouts (all: main plane Y-tiled, CCS plane linear, one 64-byte CCS line covers 4×1
  Y tiles of the main surface, i.e. 4 CCS bits per pair of main-surface cache lines; main pitch a multiple of 4 tile widths, 512
  bytes):
  - `I915_FORMAT_MOD_Y_TILED_GEN12_RC_CCS` (Intel modifier 6): render compression; plane 0 main, plane 1 CCS.
  - `I915_FORMAT_MOD_Y_TILED_GEN12_MC_CCS` (7): media compression; for two-plane YUV (NV12, P0xx) planes 0 and 1 are Y and UV
    and planes 2 and 3 their CCS planes.
  - `I915_FORMAT_MOD_Y_TILED_GEN12_RC_CCS_CC` (8): as 6, plus plane 2 holding the 32-byte clear-colour block (pitch 64-byte
    aligned): 16 bytes raw clear colour (R, G, B, A as 32-bit values), then the 64-bit converted colour (low dword, high dword)
    that the display engine reads, then 64 bits of 3D-only flags that the display ignores.
  With these modifiers the CCS plane pitch is the main pitch divided by 8 and the planes live in one buffer at explicit offsets.

## 10. Command submission

The general model (rings, logical contexts, execlists, GuC) is in [MemoryAndSubmission.md](MemoryAndSubmission.md). This section
gives the Gen12 formats and sequences.

### 10.1 Command encodings used below

| Command | Dword 0 | Notes |
|---|---|---|
| MI_NOOP | `0x00000000` | |
| MI_USER_INTERRUPT | `0x01000000` | |
| MI_ARB_CHECK | `0x02800000` | Gen12: bit 8 = pre-parser-disable mask, bit 0 = pre-parser disable value. |
| MI_ARB_ON_OFF | `0x04000000` | bit 0: 1 = arbitration on. |
| MI_BATCH_BUFFER_END | `0x05000000` | |
| MI_SEMAPHORE_WAIT | `0x0e000002` (4 dwords), `0x0e000003` (5 dwords, with token) | bit 22 address is GGTT, bit 16 poll a register instead of memory, bit 15 poll mode (else signal mode), bits 14:12 compare: 0 >, 1 ≥, 2 <, 3 ≤, 4 =, 5 ≠ (semaphore data compared against the polled value). |
| MI_STORE_DWORD_IMM | `0x10000002` | bit 22 GGTT; address low, high, value. |
| MI_LOAD_REGISTER_IMM (n registers) | `0x11000000 \| (2n - 1)` | bit 19 engine-relative offsets, bit 17 MMIO remap, bit 12 force posted. |
| MI_FLUSH_DW | `0x13000002` on Gen8+ (4 dwords) | bit 21 store to status-page index, bits 15:14 post-sync op (1 = store dword), bit 18 TLB invalidate, bit 16 CCS flush (blitter), bit 7 invalidate BSD cache (video decode). |
| MI_LOAD_REGISTER_MEM | `0x14800002` | bit 22 GGTT, bit 19 engine-relative register. |
| MI_LOAD_REGISTER_REG | `0x15000001` | bit 19 destination engine-relative, bit 18 source engine-relative. |
| MI_BATCH_BUFFER_START | `0x18800001` | bit 8: PPGTT (non-privileged) batch; address low, high. |
| PIPE_CONTROL | `0x7a000004` (6 dwords) | Flags in dword 1 below; dword 0 bit 9 = HDC pipeline flush (Gen12). |

PIPE_CONTROL dword 1 flag bits: 0 depth cache flush, 1 stall at pixel scoreboard, 2 state cache invalidate, 3 constant cache
invalidate, 4 VF cache invalidate, 5 DC flush, 7 pipe-control flush enable, 10 texture cache invalidate, 11 instruction cache
invalidate, 12 render-target cache flush, 13 depth stall, 15:14 post-sync operation (1 = write immediate qword, 2 = write depth
count, 3 = write timestamp), 18 TLB invalidate, 20 CS stall, 21 store-data-index (address is an offset into the status page), 24
address is GGTT, 27 L3 fabric flush, 28 tile cache flush, 29 command cache invalidate. Dwords 2 and 3 are the address, 4 and 5 the
immediate data. The complete layouts are in [Gen12XeLP.Commands.md](Gen12XeLP.Commands.md).

### 10.2 Logical ring context image

A context image is a GGTT-mapped object of whole pages:

| Pages | Content |
|---|---|
| 0 | Per-process hardware status page (PPHWSP). Dword `0x34` (byte `0xd0`) is used as a scratch target for flushes. |
| 1… | Register state (starting at byte 4096), followed by the engine's internal state as saved by hardware. |
| after the state | Gen12: one page for the indirect-context batch (the kernel also reserves one for a per-context batch). |

State size excluding the extra pages: 14 pages for the render engine, 2 pages for every other engine.

The register state is a sequence of MI_LOAD_REGISTER_IMM commands that the hardware executes on restore and rewrites on save. The
driver fills in the offsets (so the image is self-describing) and the initial values. All LRI headers have bit 19 set (offsets
relative to the engine base).

### Register state, non-render engines (blitter, video decode, video enhancement)

| Dword | Content | Detail |
|---|---|---|
| 0x00 | MI_NOOP | padding |
| 0x01 | MI_LOAD_REGISTER_IMM header | 0x11081019 (13 registers, force posted) |
| 0x02 / 0x03 | register offset / value | base + 0x244 RING_CONTEXT_CONTROL |
| 0x04 / 0x05 | register offset / value | base + 0x034 RING_HEAD |
| 0x06 / 0x07 | register offset / value | base + 0x030 RING_TAIL |
| 0x08 / 0x09 | register offset / value | base + 0x038 RING_START |
| 0x0a / 0x0b | register offset / value | base + 0x03c RING_CTL |
| 0x0c / 0x0d | register offset / value | base + 0x168 RING_BBADDR_UDW |
| 0x0e / 0x0f | register offset / value | base + 0x140 RING_BBADDR |
| 0x10 / 0x11 | register offset / value | base + 0x110 RING_BBSTATE |
| 0x12 / 0x13 | register offset / value | base + 0x1c0 RING_BB_PER_CTX_PTR |
| 0x14 / 0x15 | register offset / value | base + 0x1c4 RING_INDIRECT_CTX |
| 0x16 / 0x17 | register offset / value | base + 0x1c8 RING_INDIRECT_CTX_OFFSET |
| 0x18 / 0x19 | register offset / value | base + 0x180 RING_CCID |
| 0x1a / 0x1b | register offset / value | base + 0x2b4 SEMAPHORE_TOKEN |
| 0x1c-0x20 | MI_NOOP | padding |
| 0x21 | MI_LOAD_REGISTER_IMM header | 0x11081011 (9 registers, force posted) |
| 0x22 / 0x23 | register offset / value | base + 0x3a8 RING_CTX_TIMESTAMP |
| 0x24 / 0x25 | register offset / value | base + 0x28c PDP3 UDW |
| 0x26 / 0x27 | register offset / value | base + 0x288 PDP3 LDW |
| 0x28 / 0x29 | register offset / value | base + 0x284 PDP2 UDW |
| 0x2a / 0x2b | register offset / value | base + 0x280 PDP2 LDW |
| 0x2c / 0x2d | register offset / value | base + 0x27c PDP1 UDW |
| 0x2e / 0x2f | register offset / value | base + 0x278 PDP1 LDW |
| 0x30 / 0x31 | register offset / value | base + 0x274 PDP0 UDW |
| 0x32 / 0x33 | register offset / value | base + 0x270 PDP0 LDW |
| 0x34 | MI_BATCH_BUFFER_END | 0x05000001 in the default image |

### Register state, render engine

| Dword | Content | Detail |
|---|---|---|
| 0x00 | MI_NOOP | padding |
| 0x01 | MI_LOAD_REGISTER_IMM header | 0x11081019 (13 registers, force posted) |
| 0x02 / 0x03 | register offset / value | base + 0x244 RING_CONTEXT_CONTROL |
| 0x04 / 0x05 | register offset / value | base + 0x034 RING_HEAD |
| 0x06 / 0x07 | register offset / value | base + 0x030 RING_TAIL |
| 0x08 / 0x09 | register offset / value | base + 0x038 RING_START |
| 0x0a / 0x0b | register offset / value | base + 0x03c RING_CTL |
| 0x0c / 0x0d | register offset / value | base + 0x168 RING_BBADDR_UDW |
| 0x0e / 0x0f | register offset / value | base + 0x140 RING_BBADDR |
| 0x10 / 0x11 | register offset / value | base + 0x110 RING_BBSTATE |
| 0x12 / 0x13 | register offset / value | base + 0x1c0 RING_BB_PER_CTX_PTR |
| 0x14 / 0x15 | register offset / value | base + 0x1c4 RING_INDIRECT_CTX |
| 0x16 / 0x17 | register offset / value | base + 0x1c8 RING_INDIRECT_CTX_OFFSET |
| 0x18 / 0x19 | register offset / value | base + 0x180 RING_CCID |
| 0x1a / 0x1b | register offset / value | base + 0x2b4 SEMAPHORE_TOKEN |
| 0x1c-0x20 | MI_NOOP | padding |
| 0x21 | MI_LOAD_REGISTER_IMM header | 0x11081011 (9 registers, force posted) |
| 0x22 / 0x23 | register offset / value | base + 0x3a8 RING_CTX_TIMESTAMP |
| 0x24 / 0x25 | register offset / value | base + 0x28c PDP3 UDW |
| 0x26 / 0x27 | register offset / value | base + 0x288 PDP3 LDW |
| 0x28 / 0x29 | register offset / value | base + 0x284 PDP2 UDW |
| 0x2a / 0x2b | register offset / value | base + 0x280 PDP2 LDW |
| 0x2c / 0x2d | register offset / value | base + 0x27c PDP1 UDW |
| 0x2e / 0x2f | register offset / value | base + 0x278 PDP1 LDW |
| 0x30 / 0x31 | register offset / value | base + 0x274 PDP0 UDW |
| 0x32 / 0x33 | register offset / value | base + 0x270 PDP0 LDW |
| 0x34 | MI_LOAD_REGISTER_IMM header | 0x11081005 (3 registers, force posted) |
| 0x35 / 0x36 | register offset / value | base + 0x1b0 POSH_LRCA |
| 0x37 / 0x38 | register offset / value | base + 0x5a8 CONTEXT_SCHEDULING_ATTRIBUTES |
| 0x39 / 0x3a | register offset / value | base + 0x5ac PREEMPTION_STATUS (read-only) |
| 0x3b-0x40 | MI_NOOP | padding |
| 0x41 | MI_LOAD_REGISTER_IMM header | 0x11080001 (1 registers) |
| 0x42 / 0x43 | register offset / value | base + 0x0c8 RING_R_PWR_CLK_STATE |
| 0x44-0x50 | MI_NOOP | padding |
| 0x51 | MI_LOAD_REGISTER_IMM header | 0x11081065 (51 registers, force posted) |
| 0x52 / 0x53 | register offset / value | base + 0x588 BB_STACK_WRITE_PORT |
| 0x54 / 0x55 | register offset / value | base + 0x588 BB_STACK_WRITE_PORT |
| 0x56 / 0x57 | register offset / value | base + 0x588 BB_STACK_WRITE_PORT |
| 0x58 / 0x59 | register offset / value | base + 0x588 BB_STACK_WRITE_PORT |
| 0x5a / 0x5b | register offset / value | base + 0x588 BB_STACK_WRITE_PORT |
| 0x5c / 0x5d | register offset / value | base + 0x588 BB_STACK_WRITE_PORT |
| 0x5e / 0x5f | register offset / value | base + 0x028 RING_EXCC |
| 0x60 / 0x61 | register offset / value | base + 0x09c RING_MI_MODE |
| 0x62 / 0x63 | register offset / value | base + 0x0c0 RING_INSTPM |
| 0x64 / 0x65 | register offset / value | base + 0x178 PR_CTR_CTL (watchdog control, section 13.2) |
| 0x66 / 0x67 | register offset / value | base + 0x17c PR_CTR_THRSH (watchdog threshold) |
| 0x68 / 0x69 | register offset / value | base + 0x358 RING_TIMESTAMP |
| 0x6a / 0x6b | register offset / value | base + 0x170 BB_START_ADDR_UDW |
| 0x6c / 0x6d | register offset / value | base + 0x150 BB_START_ADDR |
| 0x6e / 0x6f | register offset / value | base + 0x154 BB_ADD_DIFF |
| 0x70 / 0x71 | register offset / value | base + 0x158 RING_BB_OFFSET |
| 0x72 / 0x73 | register offset / value | base + 0x41c MI_PREDICATE_RESULT_1 |
| 0x74 / 0x75 | register offset / value | base + 0x600 CS_GPR0 low |
| 0x76 / 0x77 | register offset / value | base + 0x604 CS_GPR0 high |
| 0x78 / 0x79 | register offset / value | base + 0x608 CS_GPR1 low |
| 0x7a / 0x7b | register offset / value | base + 0x60c CS_GPR1 high |
| 0x7c / 0x7d | register offset / value | base + 0x610 CS_GPR2 low |
| 0x7e / 0x7f | register offset / value | base + 0x614 CS_GPR2 high |
| 0x80 / 0x81 | register offset / value | base + 0x618 CS_GPR3 low |
| 0x82 / 0x83 | register offset / value | base + 0x61c CS_GPR3 high |
| 0x84 / 0x85 | register offset / value | base + 0x620 CS_GPR4 low |
| 0x86 / 0x87 | register offset / value | base + 0x624 CS_GPR4 high |
| 0x88 / 0x89 | register offset / value | base + 0x628 CS_GPR5 low |
| 0x8a / 0x8b | register offset / value | base + 0x62c CS_GPR5 high |
| 0x8c / 0x8d | register offset / value | base + 0x630 CS_GPR6 low |
| 0x8e / 0x8f | register offset / value | base + 0x634 CS_GPR6 high |
| 0x90 / 0x91 | register offset / value | base + 0x638 CS_GPR7 low |
| 0x92 / 0x93 | register offset / value | base + 0x63c CS_GPR7 high |
| 0x94 / 0x95 | register offset / value | base + 0x640 CS_GPR8 low |
| 0x96 / 0x97 | register offset / value | base + 0x644 CS_GPR8 high |
| 0x98 / 0x99 | register offset / value | base + 0x648 CS_GPR9 low |
| 0x9a / 0x9b | register offset / value | base + 0x64c CS_GPR9 high |
| 0x9c / 0x9d | register offset / value | base + 0x650 CS_GPR10 low |
| 0x9e / 0x9f | register offset / value | base + 0x654 CS_GPR10 high |
| 0xa0 / 0xa1 | register offset / value | base + 0x658 CS_GPR11 low |
| 0xa2 / 0xa3 | register offset / value | base + 0x65c CS_GPR11 high |
| 0xa4 / 0xa5 | register offset / value | base + 0x660 CS_GPR12 low |
| 0xa6 / 0xa7 | register offset / value | base + 0x664 CS_GPR12 high |
| 0xa8 / 0xa9 | register offset / value | base + 0x668 CS_GPR13 low |
| 0xaa / 0xab | register offset / value | base + 0x66c CS_GPR13 high |
| 0xac / 0xad | register offset / value | base + 0x670 CS_GPR14 low |
| 0xae / 0xaf | register offset / value | base + 0x674 CS_GPR14 high |
| 0xb0 / 0xb1 | register offset / value | base + 0x678 CS_GPR15 low |
| 0xb2 / 0xb3 | register offset / value | base + 0x67c CS_GPR15 high |
| 0xb4 / 0xb5 | register offset / value | base + 0x068 RING_IPEHR |
| 0xb6 / 0xb7 | register offset / value | base + 0x084 RING_CMD_BUF_CCTL |
| 0xb8 | MI_NOOP | padding |
| 0xb9 | MI_BATCH_BUFFER_END | 0x05000001 in the default image |

The names of the slots the kernel lists only by offset come from TGL PRM Vol 8 ("CSFE Execlist Context") and Vol 9 ("Register
State Context"); the xe driver uses the same names for `0x178`/`0x17c` (`xe/regs/xe_engine_regs.h`). A driver only needs to write
the offsets so the image is valid. The dwords between the end of this list and the end of the image are state the hardware owns;
their full layout, as the PRM gives it, is in [Gen12XeLP.ContextImage.md](Gen12XeLP.ContextImage.md): the render image to its
end (dword `0x812`, MI_BATCH_BUFFER_END, followed by 127 MI_NOOPs), and the other engines' image to dword `0xcf`, including the
blitter's two extra registers and each engine's aux-table and tiled-resource section. Where the PRM and the kernel disagree
(a missing CONTEXT_CONTROL row, the bit-19 setting of some LRI headers, LRI headers that announce more registers than the table
names) the companion notes it.

Initial values a driver writes (everything else starts as zero or as the recorded default image):

| Dword | Register | Initial value |
|---|---|---|
| `0x03` | CONTEXT_CONTROL | Masked-set bit 3 (inhibit synchronous context switch) and masked-clear bit 0: `0x00090008`. For the very first image of an engine, before a default state has been recorded, masked-set bit 0 as well (restore inhibit) so the hardware does not load garbage: `0x00090009`. |
| `0x05`, `0x07` | RING_HEAD, RING_TAIL | Current ring offsets (0 for a new context). |
| `0x09` | RING_START | GGTT address of the ring buffer. |
| `0x0b` | RING_CTL | `(ring size - 4096) \| 1`. |
| `0x13` | BB_PER_CTX_PTR | 0, or address of a per-context batch `\| 1` (`\| 4` to force). |
| `0x15` | INDIRECT_CTX | GGTT address of the indirect-context batch `\|` its length in 64-byte units. |
| `0x17` | INDIRECT_CTX_OFFSET | `0x0d << 6`. |
| `0x23` | CTX_TIMESTAMP | 0. |
| `0x25…0x33` | PDP3…PDP0 high/low | PDP0 = physical address of the PML4 (high dword at `0x31`, low at `0x33`); others 0. |
| `0x43` (render) | R_PWR_CLK_STATE | 0 (no slice restriction). |
| `0x61` (render) | MI_MODE | Masked-clear STOP_RING: `0x01000000`. |
| `0x71` (render) | BB_OFFSET | 0. |

**Context descriptor** (64 bits, what is submitted):

| Bits | Field |
|---|---|
| 0 | Valid |
| 1 | Force page-directory restore |
| 2 | Force restore |
| 4:3 | Addressing mode: 3 = 4-level 48-bit PPGTT (1 = legacy 32-bit) |
| 8 | Privileged access |
| 10:9 | Priority (render engine): 0 low, 1 normal, 2 high |
| 31:12 | Context image GGTT address (LRCA), page number |
| 47:37 | Software context ID (11 bits). `0x7ff` means "idle/none" in status reports, so usable IDs are 0…`0x7fe`. |
| 53:48 | Engine instance |
| 63:61 | Engine class: 0 render, 1 video decode, 2 video enhancement, 3 copy |

The software context ID must be unique among the contexts currently submitted to an engine; the kernel assigns small per-engine tags.

### 10.3 Submitting (ELSQ)

Gen11+ replaces the write-four-times ELSP port with a submit queue:

1. Update the ring tail in each context image (`RING_TAIL` slot) and write any commands into the rings first.
2. For port 1, then port 0: write the low dword of the descriptor to `base + 0x510 + 8·port`, then the high dword to
   `base + 0x514 + 8·port`. Write 0 to an unused port; always write both ports.
3. Write 1 to `EXECLIST_CONTROL (base + 0x550)`: the hardware loads both ports and switches to port 0.

No forcewake is needed (shadowed registers). Do not load a new queue before the previous load has been acknowledged by a status
event, except to preempt.

### 10.4 Context status buffer (CSB)

The hardware reports context switches in a 12-entry ring of 64-bit entries, written both to the engine's status page (qword index
`0x08`, i.e. dword `0x10` onward; the write pointer is mirrored in dword `0x2f` of the status page) and to MMIO (section 5.2). An
interrupt (bit 8, context switch) is raised per event.

Gen12 entry format:

| Dword | Bits | Field |
|---|---|---|
| low | 0 | Switched to a new queue (the submitted ELSQ became active) |
| low | 2 | Wait mode of a semaphore wait |
| low | 5:3 | Engine class |
| low | 11:6 | Engine instance |
| low | 25:15 | Software context ID switched **to** (`0x7ff` = none, engine idle) |
| low | 31:26 | Software counter of that context |
| high | 3:0 | Switch detail: 0 context complete, 1 wait on sync flip, 2 wait on vblank, 3 wait on scanline, 4 wait on semaphore, 5 preempted |
| high | 11:5 | Wait detail |
| high | 25:15 | Software context ID switched **away from** (`0x7ff` = none) |
| high | 31:26 | Software counter of that context |

Processing:

1. Read the write pointer from the status page; if it equals the driver's read index, there is nothing to do.
2. For each entry from read index + 1 (wrapping at 12) up to the write pointer: read the 64-bit entry, then overwrite it with all
   ones. If the value read is still all ones, the hardware has advanced the pointer before the data became visible (Tiger Lake,
   HSDES 22011248461 and 22011327657): poll the entry for up to 10 µs and, failing that, read it from the MMIO copy.
3. Interpret: if the "away" ID is `0x7ff` or bit 0 of the low dword is set, the event is a **promotion**: the queue last submitted
   is now running (and anything that was running before it has been preempted or had finished). Otherwise it is a **completion** of
   the context in port 0; the context in port 1, if any, moves up.
4. Store the new read index. Writing the read pointer back to `CONTEXT_STATUS_PTR` is not required when reading from the status
   page.

### 10.5 Flushes, invalidations and request framing emitted by the kernel

A user-mode driver sees these as things the kernel does around its batch; a kernel driver must emit them.

**Before a user batch on the render engine (invalidate):**

0. On every Xe-LP part (all of them use the aux table), first the flush PIPE_CONTROL described under "After a render batch" below,
   but without the L3 fabric flush (that bit is set only when the caller asked for a flush). It writes to the per-process status
   page scratch dword (`0x34`, byte `0xd0`) and makes the compressed data visible before the aux TLB is dropped.
1. `MI_ARB_CHECK | (1 << 8) | 1` (disable the pre-parser: Gen12's parser reads ahead across MI_BATCH_BUFFER_START, so commands that
   change what later commands mean must not be pre-parsed).
2. PIPE_CONTROL with: command cache invalidate, TLB invalidate, instruction, texture, VF, constant and state cache invalidate,
   store-data-index + qword write (to status-page offset `0xd0`), CS stall.
3. Aux-TLB invalidation (section 9.4 steps 2 and 3, with LRI header bit 17 set).
4. `MI_ARB_CHECK | (1 << 8) | 0` (re-enable the pre-parser).

**After a render batch (flush):** PIPE_CONTROL with HDC pipeline flush in dword 0 and: L3 fabric flush, tile cache flush,
render-target cache flush, depth cache flush, depth stall (Wa_1409600907), DC flush, flush enable, store-data-index + qword write,
CS stall.

**Other engines:** `MI_FLUSH_DW` (`0x13000002`, 4 dwords) with store-dword to the per-process status page scratch dword (bits 21
and 14; address `0xd0`, data 0), plus TLB invalidate (bit 18) when invalidating, plus bit 7 on video decode, plus bit 16 (CCS flush)
on the blitter when invalidating; followed by the engine's aux-TLB invalidation (on engines that have an invalidation register);
the whole sequence is wrapped in pre-parser disable/enable only when invalidating.

**Starting the batch:** `MI_ARB_ON_OFF | 1`; `MI_BATCH_BUFFER_START | (1 << 8)`, address low, address high; `MI_ARB_ON_OFF | 0`;
`MI_NOOP`. Arbitration (preemption) is therefore possible only inside the user batch and at explicit arbitration points.

**Request start marker:** `MI_STORE_DWORD_IMM | GGTT`, status-page address of the sequence-number slot, 0, `seqno - 1`; `MI_NOOP`;
`MI_ARB_CHECK`.

**Request end marker (render):** a PIPE_CONTROL (HDC pipeline flush; CS stall, TLB invalidate, tile cache flush, RT cache flush,
depth cache flush, DC flush, flush enable, L3 fabric flush, depth stall); a PIPE_CONTROL writing the sequence number as a qword to
the GGTT status page (flush enable + CS stall); `MI_USER_INTERRUPT`; `MI_ARB_ON_OFF | 1`; then, only with execlist submission
on an engine that uses semaphores, the preemption busy-wait: `MI_ARB_CHECK` (moves the engine from idle to active so the wait can be
preempted) followed by `MI_SEMAPHORE_WAIT` (token form, GGTT, poll mode, compare equal; data 0; address of a "preempt" dword in the
status page, dword `0x32`; 0; 0), which holds the engine while the driver has set that dword non-zero; finally `MI_ARB_CHECK`;
`MI_NOOP`. Other engines use
`MI_FLUSH_DW` and an `MI_STORE_DWORD_IMM` of the sequence number in place of the two PIPE_CONTROLs.

Status-page dwords the kernel uses: `0x32` preempt flag, `0x40` sequence number, `0x80` onward scratch; CSB entries from `0x10`,
CSB write pointer at `0x2f`.

### 10.6 Indirect-context batch (runs during every context restore)

`INDIRECT_CTX` points at a small batch in the page after the context image; with offset `0x0d` it executes at the point in the
restore where the listed fixes are legal. Contents on Gen12, render engine (each address is a GGTT address into the context's own
image, register offsets are engine-relative):

1. Timestamp fix (Wa_16010904313): `MI_LOAD_REGISTER_MEM` (GGTT, engine-relative) GPR0 ← saved `CTX_TIMESTAMP` value (image dword
   `0x23`); then `MI_LOAD_REGISTER_REG` GPR0 → `CTX_TIMESTAMP (base + 0x3a8)`, emitted twice.
2. `MI_LOAD_REGISTER_MEM` GPR0 ← saved `CMD_BUF_CCTL` value (image dword `0xb7`); `MI_LOAD_REGISTER_REG` GPR0 →
   `CMD_BUF_CCTL (base + 0x84)`.
3. Restore the scratch register: `MI_LOAD_REGISTER_MEM` GPR0 ← saved GPR0 value (image dword `0x75`).
4. Aux-TLB invalidation for this engine (section 9.4).
5. Wa_18022495364: `MI_LOAD_REGISTER_IMM` `0x20d8` = `0x00400040` (masked-set instruction/state cache invalidate).
6. Pad with `MI_NOOP` to a multiple of 64 bytes.

Other engines emit steps 1, 3, 4 and 6. The kernel uses the same image dwords on every Gen12 engine class: `0x23` for the timestamp
and `0x74`/`0x75` for GPR0 (the GPR registers lie in the part of the image the hardware saves itself, so they are not listed in the
non-render register-offset table of section 10.2, but the kernel reads them at the same position for all classes). `MI_MODE` is at
`0x60`/`0x61` and `BB_OFFSET` at `0x70`/`0x71` for every class as well; `CMD_BUF_CCTL` (`0xb6`/`0xb7`) exists in the render image
only.

### 10.7 Scheduling parameters used by the kernel

Heartbeat every 2500 ms; preemption timeout 640 ms, but 7500 ms on the render engine because Gen12 has no mid-thread preemption of
compute kernels; engine stop timeout 100 ms; timeslice 1 ms; semaphore busy-wait 8 µs before sleeping.

## 11. Rendering and compute state

Packet and structure layouts are in the companions. This section gives what a Gen12 context must program and what differs from
Gen11 ([Gen11IceLake.md](Gen11IceLake.md)).

### 11.1 Context start-up sequence (render engine)

As emitted by Mesa at the start of a new render context:

1. Flush, then `PIPELINE_SELECT` = 3D. On Gen12 the flush is one PIPE_CONTROL with CS stall + HDC pipeline flush + untyped
   data-port cache flush (when switching to GPGPU from a render batch: + render-target and depth cache flush instead). In
   PIPELINE_SELECT set the mask bits to `0x13` and "media sampler DOP clock gate enable" = 1.
2. `L3ALLOC` (section 11.2).
3. `STATE_BASE_ADDRESS`, preceded by an end-of-pipe sync with render-target, depth and data cache flushes and followed by one with
   texture, constant and state cache invalidation. All base addresses and sizes are set with their modify-enable bits; sizes
   `0xfffff` pages; every MOCS field = the internal MOCS. Mesa's layout: instruction base 0, surface-state base 4 GiB (1 GiB zone),
   dynamic-state base 8 GiB (the border-colour pool, 256 KiB, sits at the start of it), general state base 0.
4. `GT_MODE (0x7008)`: binding-table alignment = 1 (the "18:8" pointer format; bit 10 with mask bit 26), which changes the
   alignment and reach of the binding-table pointers in `3DSTATE_BINDING_TABLE_POINTERS_*`.
5. `CS_DEBUG_MODE2`: CONSTANT_BUFFER address-offset disable = 1 (masked), so constant-buffer addresses are absolute.
6. `FF_MODE2 (0x6604)`: GS timer 224, HS timer 224, TDS timer 4, VS timer 0 (Wa_16011163337 and related; the kernel also writes
   GS timer 224 and TDS timer 4 as a context workaround and this register cannot be read back reliably).
7. `COMMON_SLICE_CHICKEN1`: RCC RHWO optimisation disable = 1 (Wa_1508744258; it is re-enabled only around CCS resolves).
8. `HIZ_CHICKEN`: HiZ depth-test LE/GE optimisation disable = 1 (Wa_1806527549).
9. Pixel hashing (section 11.3).
10. `3DSTATE_DRAWING_RECTANGLE` with maximum 65535 × 65535, `3DSTATE_SAMPLE_PATTERN` with the standard 1×, 2×, 4× and 8× positions,
    zeroed `3DSTATE_AA_LINE_PARAMETERS`, `3DSTATE_WM_CHROMAKEY`, `3DSTATE_WM_HZ_OP`, `3DSTATE_POLY_STIPPLE_OFFSET`.
11. Push-constant allocation (`3DSTATE_PUSH_CONSTANT_ALLOC_*`).
12. Aux-table base (section 9.4).

A compute context does steps 1 (GPGPU), 2, 3, the common chicken writes, and 12.

### 11.2 L3 configuration and URB

`L3ALLOC` (register `0xb134`, layout in the companion) replaces Gen11's L3CNTLREG. Either set "L3 full way allocation enable" (the
whole L3 is one pool; the only mode on DG1) or program the URB / read-only / data-cache / all allocations in ways. Validated
configurations for TGL, RKL, ADL and RPL (in ways; way size is 4 KiB × number of L3 banks): URB 32, ALL 88 (default); or URB 16,
ALL 104. With a validated configuration Mesa writes the four allocation fields (URB, RO, DC, ALL) and leaves full-way allocation
clear; it sets full-way allocation (and no other field) only when there is no configuration list, i.e. on DG1. The URB size available
to `3DSTATE_URB_*` is the URB way count × way size (for example 32 ways × 4 KiB × 8 banks = 1 MiB on a TGL GT2 with the default
configuration); with full-way allocation it is the device's fixed URB size (DG1: 768 KiB). URB space is handed out in 8 KiB chunks,
push constants first, then VS, HS, DS, GS; a stage's start is at least chunk 4 when push constants are used. Entry-count limits per
stage: VS minimum 64, maximum 3576; HS maximum 1548; DS minimum 34, maximum 3576; GS minimum 16, maximum 1548 (and at most 1536
because of Wa_18012660806).

URB allocation uses `3DSTATE_URB_ALLOC_VS/HS/DS/GS` on Gen12 (start address, entry count and entry size per stage; the slice-0 and
slice-N fields get the same values). `3DSTATE_SF` has a new "deref block size" field: per-poly when a geometry shader is present;
with tessellation, 32 when the DS has at least 324 URB entries, else per-poly; otherwise 32 when the VS has at least 192 entries,
else per-poly.

### 11.3 Pixel-pipe hashing

Xe-LP has up to three pixel pipes, each fed by the dual-subslices assigned to it. When fusing leaves the pipes unbalanced, the
rasteriser must be given a hash table that distributes 16-pixel-wide blocks in proportion. Count the pipes that have 0, 1 and 2
DSS. If all three have 2, or two pipes have none, nothing is needed. Otherwise emit `3DSTATE_SUBSLICE_HASH_TABLE` (header
`0x791f000c`, 14 dwords) with slice-hash control = table 0, an 8×16 two-way table and an 8×16 three-way table weighted by the DSS
counts of the populated pipes, then `3DSTATE_3D_MODE` (header `0x791e0000`) with "subslice hashing table enable" (masked).

The DSS count of pipe p is the number of set bits among DSS-mask bits `2p` and `2p + 1` (each pipe owns two consecutive DSS bits of
the fuse mask of section 7.2). Each table is 8 rows × 16 columns of pipe indices (0, 1 or 2), stored row-major (entry `j + 16 × i`
for row i, column j). It is generated from a period P and a special index S: with `k = (i + j) mod P`, the entry is 2 if `k == S`,
otherwise `k & 1`. With S equal to P the table only holds 0 and 1 (two ways, 0 taking ceil(P/2)/P of the entries); with an even S
below P, pipe 2 gets 1/P of the entries, pipe 1 floor(P/2)/P and pipe 0 the rest. The indices are logical: the hardware maps them to
the physical pipes in order of decreasing EU count, so the table never needs to know which physical pipe is the small one.

| DSS per pipe (sorted) | Two-way table (P, S) | Three-way table (P, S) |
|---|---|---|
| 2, 2, 0 | (2, 2) | (2, 2) |
| 2, 1, 0 | (3, 3) | (3, 3) |
| 2, 2, 1 | not written (left zero) | (5, 4) |

Any other combination (for example two pipes with one DSS) is not a legal fusing on these parts.

### 11.4 Surface state and compression

`RENDER_SURFACE_STATE` on Gen12 (16 dwords; layout in [Gen12XeLP.Structures.md](Gen12XeLP.Structures.md)):

| Field | Programming |
|---|---|
| Auxiliary Surface Mode (dword 6, bits 2:0) | 0 none; 5 CCS_E for every CCS-compressed surface (colour CCS, single-sample or MCS-only multisample, HiZ+CCS depth when sampled, stencil CCS); 4 MCS_LCE for multisample with MCS **and** CCS. Media-compressed surfaces use 0. |
| Auxiliary Surface Base Address, Pitch, QPitch | Only for MCS (modes with a multisample control surface). The CCS is never given here: it comes from the aux table. |
| Memory Compression Enable (dword 7, bit 30) | 1 for a media-compressed surface. |
| Depth Stencil Resource (dword 2, bit 31) | 1 when sampling a compressed depth or stencil surface. |
| Decompress In L3 (dword 4, bit 31) | 1 when the view format's channel layout differs from the format the surface was compressed with (the sampler's own decompressor cannot reinterpret; the L3 one can). |
| Clear Value Address Enable (dword 10, bit 10), Clear Value Address (dwords 12–13) | Mandatory on Gen12 for any surface that can be fast-cleared: the clear colour is read from memory, not from the surface state. |

The clear-colour block (`CLEAR_COLOR` structure) holds the raw clear colour followed by the hardware's converted form. On Gen12 a
fast-clear operation makes the hardware convert the raw colour and write the converted value into the block (so the block must be
writable and the raw value written before the clear).

Compression modes and how they are selected:

| Usage | Main surface | Aux data | Where enabled |
|---|---|---|---|
| CCS_E (colour) | Y-tiled colour | CCS via aux table | Surface state mode 5; render target writes compress automatically |
| CCS_E with fast-clear values written through (FCV) | same | same | Same encoding; used on TGL up to stepping C0 and DG1 (Wa_1607794140) |
| MCS | multisampled colour | MCS surface in surface state | Mode 5 with a multisample surface |
| MCS + CCS | multisampled colour | MCS in surface state, CCS via aux table | Mode 4 |
| HiZ + CCS (write-through or not) | depth | HiZ via 3DSTATE_HIER_DEPTH_BUFFER, CCS via aux table | `3DSTATE_DEPTH_BUFFER` "control surface enable" and "depth buffer compression enable"; `3DSTATE_HIER_DEPTH_BUFFER` "write-through enable" makes the depth data itself valid for sampling (single-sample only) |
| Stencil CCS | stencil | CCS via aux table | `3DSTATE_STENCIL_BUFFER` "control surface enable" and "stencil compression enable" |
| Media compression (MC) | NV12/P010/YUY2… | CCS via aux table, media encoding | Written by the video engines; samplers read it with Memory Compression Enable |

The data port (image load/store, untyped access) honours compression on Gen12, unlike earlier generations.

**CCS encoding** (TGL PRM Vol 5, "CCS Surface Encodings"). Each 4-bit CCS code describes 128 bytes of render (3D) data, that is
two 64-byte cache lines CL1 (upper) and CL0 (lower). The media engines compress 256-byte blocks (four lines CL3…CL0) and store the
same 4-bit code twice, once for each 128-byte half. Per line the table gives the two 32-byte halves: un uncompressed, cp compressed
data, clr at the clear value (nothing stored; the reader substitutes the clear colour), x unused. "Not used" means the PRM lists
the code but says the encoder does not produce it.

| Code | 3D name | 3D CL1 / CL0 | 3D meaning | Media name | Media CL3 / CL2 / CL1 / CL0 |
|---|---|---|---|---|---|
| 0 | 3D_1to1 | un un / un un | uncompressed | Media_1to1 | all un |
| 1 | 3D_4to1_Mono | x x / x cp | 128 B in 32 B | Media_4to1_Mono | - / - / x x / x cp |
| 2 | 3D_4to3_UCU | un un / x cp | upper uncompressed, lower compressed | Media_4to3_UCU (not used) | - / - / un un / x cp |
| 3 | 3D_2to1_CCL | un un / clr clr | upper uncompressed, lower clear | Media_8to6_UCU (not used) | un un / un un / x x / cp cp |
| 4 | 3D_FDV0 | x x / x x | whole 128 B reads as zero | Media_8to1_Mono | x x / x x / x x / x cp (256 B in 32 B) |
| 5 | 3D_Null_Tile | x x / x x | tile is null | Media_8to2_Mono | x x / x x / x x / cp cp (256 B in 64 B) |
| 6 | 3D_4to2_Mono | x x / cp cp | 128 B in 64 B | Media_4to2_Mono | - / - / x x / cp cp |
| 7 | (not used) | x x / x x | - | Media_8to6_UCL (not used) | x x / cp cp / un un / un un |
| 8 | 3D_4to3_UCL | x cp / un un | lower uncompressed, upper compressed | Media_4to3_UCL (not used) | - / - / x cp / un un |
| 9 | 3D_4to3_Mono (not used) | x cp / cp cp | 128 B in 96 B | Media_4to3_Mono (not used) | - / - / x cp / cp cp |
| A | 3D_4to2_Individual | x cp / x cp | each 64 B compressed to 32 B on its own | Media_4to2_Individual (not used) | - / - / x cp / x cp |
| B | 3D_4to1_CCL | x cp / clr clr | upper compressed, lower clear | Media_8to3_Mono | x x / x x / x cp / cp cp (256 B in 96 B) |
| C | 3D_2to1_CCU | clr clr / un un | upper clear, lower uncompressed | Media_8to4_Mono | x x / x x / cp cp / cp cp (256 B in 128 B) |
| D | 3D_ML | x x / cp cp | machine-learning specific | Media_8to5_Mono | x x / x cp / cp cp / cp cp (256 B in 160 B) |
| E | 3D_4to1_CCU | clr clr / x cp | upper clear, lower compressed | Media_8to6_Mono | x x / cp cp / cp cp / cp cp (256 B in 192 B) |
| F | 3D_ClearClear | clr clr / clr clr | both lines at the clear value | Media_8to7_Mono (not used) | x cp / cp cp / cp cp / cp cp (256 B in 224 B) |

**Media-compressed surface allocation** (TGL PRM Vol 5, "Media Memory Compression"): a surface the media engines may compress
is allocated one tile wider than its normal pitch ("pitch + 1"; for example 17 tiles instead of 16 for a 1920-wide NV12 surface),
because the extra tile at the right edge holds compression control information. The surface width itself is unchanged. With
4 KiB pages the widest compressible surface is 4K pixels for 8-bit RGBA (2×2K for stereo); with 64 KiB pages, 16K (2×8K).
Whether this still applies to Gen12's aux-table media compression is **(unverified)**: the page sits next to the CCS table that
the PRM says covers parts before unified compression, and the Gen12 media-compression framebuffer modifier in the kernel
(`drm_fourcc.h`) and Mesa's isl describe no such padding (section 19).

Code 0 means uncompressed, so a CCS filled with zeros describes a surface whose main data is valid as it stands. The layout of the
compressed bytes inside a block (the compression algorithm) is not published, and the table does not say how the FCV variant of
CCS_E (Wa_1607794140) differs at the code level (section 19).

Fast clear and resolve are draw operations with special pixel-shader state, as on Gen9: `3DSTATE_PS` "render target fast clear
enable" for a clear, and "render target resolve type" = full or partial for resolves; depth and HiZ operations use
`3DSTATE_WM_HZ_OP`. Gen12 specifics:

- 3D (volumetric) surfaces support neither fast clear nor in-place resolve on 12.0.
- A fast clear may be issued through the normal clear path when the aux usage is CCS_E or FCV_CCS_E, without blending and with all
  channels written.
- Surfaces up to 256×256 with at most 32 bits per pixel are cleared slowly instead (Wa_18020603990).
- Multisampled surfaces with 8 or 16 bits per pixel must be resolved before being sampled if they were fast-cleared
  (Wa_14013111325): do not sample them with a clear colour present.
- After programming depth/stencil buffer state emit a PIPE_CONTROL with a post-sync immediate write to a scratch address
  (Wa_1408224581, Wa_14014097488). With a single-sampled D16 depth buffer, disable HiZ planes (Wa_1808121037).
- `3DSTATE_DEPTH_BUFFER`/`3DSTATE_STENCIL_BUFFER` are full buffer descriptions on Gen12: the stencil packet carries surface type,
  tiling, mip-tail LOD, width, height, depth, LOD and minimum array element, and a null stencil buffer must mirror the depth
  buffer's dimensions.

### 11.5 Other Gen12 changes to pipeline state

- `3DSTATE_CONSTANT_ALL` (header `0x786d0000`) programs push-constant buffers for several stages at once (shader-update mask, buffer
  mask, shared MOCS), followed by one `3DSTATE_CONSTANT_ALL_DATA` entry per buffer; the per-stage `3DSTATE_CONSTANT_*` packets
  remain. Program constants before binding-table pointers when any binding table is dirty (Wa_1604061319).
- New packets: `3DSTATE_DEPTH_BOUNDS` (header `0x78710002`, depth-bounds test), `3DSTATE_PRIMITIVE_REPLICATION` (`0x786c0004`,
  multiview replication), and one stream-out buffer packet per buffer, `3DSTATE_SO_BUFFER_INDEX_0…3` (`0x78600006`…`0x78630006`).
  `3DSTATE_VF_SGVS_2` (from Gen11) must be emitted with the vertex-element state.
- Vertex buffers have an "L3 bypass disable" bit that should be set.
- `3DSTATE_3D_MODE` (header `0x791e0000`) carries masked mode bits that were chicken registers before.
- Compute dispatch still uses `MEDIA_VFE_STATE`, `MEDIA_INTERFACE_DESCRIPTOR_LOAD` and `GPGPU_WALKER` on 12.0 (`COMPUTE_WALKER`
  starts with 12.5).
- Preemption: object-level 3D preemption is controlled by `CS_CHICKEN1` bit 0 (replay mode), toggled by the user-mode driver
  around draws that are not safe to replay; the kernel fixes GPGPU preemption at thread-group level. Around stream-out draws
  disable preemption during 3DPRIMITIVE through `CS_CHICKEN1` (Wa_16013994831).
- Protected content sessions are entered and left with a PIPE_CONTROL (protected memory disable/enable + CS stall + RT cache flush)
  around `MI_SET_APPID`.
- When tessellation is active, re-emit the hull-shader state for every draw (Wa_16011107343).
- PIPE_CONTROL rules: a depth-cache flush must carry depth stall (Wa_1409600907); use HDC pipeline flush where a constant-cache
  invalidate would have been used, and add state-cache invalidate when an L3 invalidate is wanted (Wa_14010840176); in a compute
  pipeline a PIPE_CONTROL with a post-sync write must be preceded by one with CS stall (Wa_1607156449, Alder/Raptor Lake).
- Shader-compiler rules (see [ExecutionUnitIsa.md](ExecutionUnitIsa.md)): clear the accumulator before end-of-thread if it was used
  (Wa_14010017096); the end-of-thread send must use an `@1` software-scoreboard dependency (Wa_14013672992); a destination
  accumulator with offset 0 needs horizontal stride 1 (Wa_14014617373); the first instruction of a kernel must have a non-zero
  execution mask (Wa_14015360517); image array sizes of 1D/2D arrays are clamped in the shader (Wa_1806565034).

## 12. Display

The display engine of these platforms (Gen12 display, with Alder Lake P's "XE_LPD" variant) is described in
[DisplaySkylakeAndLater.md](DisplaySkylakeAndLater.md). What ties it to this document: a framebuffer using one of the Gen12 CCS
modifiers (section 9.7) is scanned out compressed; the display engine is given the CCS plane (and the clear-colour plane) as
separate plane parameters and does not use the aux table. Scan-out buffers use MOCS 61 and PAT index 2 or 1 on integrated parts.

## 13. Video and other engines

### 13.1 Engines

- **Blitter (BCS0):** accepts the legacy XY blit packets and, new in Gen12, `XY_BLOCK_COPY_BLT` (header `0x5040000a`, 12 dwords)
  and `XY_FAST_COLOR_BLT`. On 12.0 the block copy takes linear and Y-tiled surfaces only. MOCS for blits comes from `BLIT_CCTL`
  (`0x22204`) unless the packet has its own fields. The blitter has an aux-TLB invalidation register (`0x4248`) but no aux-table
  base register of its own (section 5.1).
- **Video decode boxes (VCS0, VCS2):** MFX (AVC, MPEG-2, VC-1, JPEG, VP8), HCP (HEVC, VP9), AVP (AV1 decode; a dummy AV1 tile decode
  is needed before real tiles on TGL/RKL/DG1/ADL, Wa_1508208842), VDENC (low-power encode) and HUC pipes. Packets are in
  [Gen12XeLP.MediaCommands.md](Gen12XeLP.MediaCommands.md). Rocket Lake has a single box.
- **Video enhancement box (VECS0):** VEBOX (deinterlace, denoise, colour processing) packets, also in the media companion.
- **SFC (scaler and format converter):** shared hardware attached to a decode-box pair and an enhancement box; it is locked
  implicitly by whichever engine uses it, which matters for resets (section 15.4).
- Video-box power: each box has separate HCP and MFX power gates (section 15.2); `MI_FORCE_WAKEUP` in a batch requests them, and
  the last request is saved in the context image (dword `0xb6`, [Gen12XeLP.ContextImage.md](Gen12XeLP.ContextImage.md)). Intel's
  media driver issues it at the start of every decode batch: MFX well on for AVC, MPEG-2, VC-1, JPEG and VP8, HEVC well on for
  HEVC and VP9 (`codechal_decode_avc_g12.cpp`, `codechal_decode_hevc_g12.cpp`).
- Media surfaces written with compression use the media CCS encoding (section 9.4) and aux-table entries with the planar/YUV
  format codes.

### 13.2 Per-context watchdog counter

Every engine has a counter pair saved in its context image (render dwords `0x64`-`0x67`, the same dwords on the other engines):
`PR_CTR_CTL` at engine base + `0x178` and `PR_CTR_THRSH` at base + `0x17c` (names from TGL PRM Vol 8 and `xe/regs/xe_engine_regs.h`;
both are in the PRM's list of registers a user batch may write, section 16.4). Intel's media driver uses them as a hang watchdog
(`mhw_mi_g12_X.cpp`, `media_common/agnostic/common/hw/mhw_mi.h`):

1. At the start of a batch write `PR_CTR_CTL` = 1 (stop), so a counter left running by a batch that hung is reset.
2. Write `PR_CTR_THRSH` = threshold in timestamp counts. The driver assumes 19 200 counts per millisecond (a 19.2 MHz timestamp).
   Its Gen12 code picks the threshold from the frame size: decode 10 ms below 3840×2160 pixels, 20 ms from 3840×2160, 60 ms from
   7680×4320; encode 50 ms below 1920×1080, 100 ms from 1920×1080, 500 ms from 3840×2160, 2000 ms from 7680×4320. (The shared
   header also defines an 80 ms AV1 value and larger "plus" values; the Gen12 code does not use them.)
3. Write `PR_CTR_CTL` = 0 (start).
4. At the end of the batch write `PR_CTR_CTL` = 1.

Register addresses the media driver uses (`mhw_mmio_g12.h`): render `0x2178`/`0x217c`, VCS0 `0x1c0178`/`0x1c017c`, VECS
`0x1c8178`/`0x1c817c`, and for its contexts on the second decode box `0x1c4178`/`0x1c417c`. That last pair is engine base
`0x1c4000` (VCS1), which no Xe-LP part has: the second box on Tiger Lake, DG1 and Alder Lake is VCS2 at base `0x1d0000`, so its
pair is `0x1d0178`/`0x1d017c` (engine base + `0x178`/`0x17c`, as the PRM and `xe_engine_regs.h` define them). A driver should use
the running engine's own base; the media driver's VCS1 constant points at an engine these parts do not have. In `PR_CTR_CTL` bit 31 selects what is counted and bits 30:0 hold the
operation (0 start, 1 stop) (`xe_engine_regs.h`). What the hardware does when the count passes the threshold (which interrupt, and
whether the engine is reset) is not in any source read (section 19); neither i915 nor xe enables the watchdog.

### 13.3 Protected content (PXP), integrated parts only

Source: `i915/pxp/`. PXP lets the video engines decode into encrypted (protected) memory that only the display can read. The key
control unit (KCR) registers are at base `0x32000`:

| Offset | Name | Use |
|---|---|---|
| `0x320f0` | KCR_INIT | Masked. Bit 14: allow the display and the ME to write protected memory. Set when PXP is started. |
| `0x320f8` | KCR_GLOBAL_TERMINATE | Write 1 to terminate all sessions (after the per-session termination below). |
| `0x32260` | KCR_SIP | Session-in-play bitmask: bit n set when session n is live. |

Sessions are created by the CSME firmware through the MEI "PXP" component (the kernel talks to it over the MEI bus as a TEE).
Message header (all 32-bit): API version (`major << 16 | minor`, 4.2 here), command id, status (reply) or stream id (request:
bit 0 session valid, bit 1 application type, bits 17:2 session id), payload length. Commands: `0x1e` initialise session (payload:
protection mode, 2 = heavy, and the session id), `0x7` invalidate stream key (3 reserved dwords; reply 1). Status codes: 0 success,
`0x1002` API version not supported, `0x100e` firmware not ready, `0x101a`/`0x101f` platform configuration (KF1) not verified or
bad, `0x4013` operation not permitted.

Start: set KCR_INIT bit 14; ask the firmware to create the arbitration session (id `0xf`, the default session user space uses);
wait up to 250 ms for bit 15 of KCR_SIP.

Termination of a session (a batch on a video-decode context of the kernel's own):

| Step | Command | Encoding |
|---|---|---|
| 1 | MFX_WAIT with PXP and MFX sync | `0x68000300` |
| 2 | MI_FLUSH_DW (protected mode off), address 0, data 0 | `0x13000001`, 0, 0 |
| 3 | MI_SET_APPID with the session id in the low bits | `0x07000000 \| id` |
| 4 | MFX_WAIT | as step 1 |
| 5 | MI_FLUSH_DW with protected-memory enable (bit 22), store-index (bit 21) and store-dword post-sync; address = hardware status page dword `0x60` with the GGTT bit (bit 2) | `0x13604001`, `0x184`, 0 |
| 6 | MFX_WAIT | as step 1 |
| 7 | CRYPTO_KEY_EXCHANGE, then a zero dword (terminate the selected session inline) | `0x76090000`, 0 |
| 8 | MFX_WAIT, then a zero dword | as step 1, 0 |

Then wait up to 250 ms for the session's KCR_SIP bit to clear, write 1 to KCR_GLOBAL_TERMINATE, and send "invalidate stream key"
for the session to the firmware.

Interrupts: enable register `0x190040` and mask `0x1900f0` ("crypto" bank), events in bits 31:16: bit 1 PXP state terminated
(the hardware lost the keys, for example across a power transition), bit 2 application terminated at the firmware's request,
bit 3 state-reset complete. They arrive as class "other", instance 4 (KCR). On the first two the kernel marks PXP inactive at
once, invalidates every object and context that used protected content, and runs the termination sequence; bit 3 completes it.

### 13.4 DG1 graphics security controller (GSC)

DG1 has no PXP; instead its security controller exposes host-embedded controller interfaces (HECI, the MEI protocol) inside BAR 0
(sources: `i915/gt/intel_gsc.c`, `i915/i915_reg.h`, `drivers/misc/mei/hw-me-regs.h`, `drivers/misc/mei/gsc-me.c`):

| Interface | Base in BAR 0 | Use |
|---|---|---|
| HECI1 | `0x258000` | Defined by the kernel, not driven on DG1 ("not yet implemented"). |
| HECI2 | `0x259000`, length `0xffc` | Firmware interface ("mei-gscfi"); the kernel creates an auxiliary device for the MEI driver. |

Registers inside an interface (offsets from its base), the standard MEI host interface:

| Offset | Name | Use |
|---|---|---|
| `0x000` | H_CB_WW | Host circular-buffer write window: the host writes message dwords here. |
| `0x004` | H_CSR | Host control/status: bit 0 interrupt enable, bit 1 interrupt status (write 1 to clear), bit 2 interrupt generate (tell the firmware), bit 3 ready, bit 4 reset; bits 15:8 read pointer, 23:16 write pointer, 31:24 buffer depth in dwords. Bit 5/6: D0i3 interrupt enable/status. |
| `0x008` | ME_CB_RW | Firmware circular-buffer read window. |
| `0x00c` | ME_CSR_HA | Firmware control/status, host read-only: same layout as H_CSR (bit 3 firmware ready). |
| `0x010` | H_HPG_CSR | Host power gating. |
| `0x030` | ME_TRC | Firmware trace status. |
| `0x800` | H_D0I3C | D0i3 control. |
| `0xc40`, `0xc48`, `0xc60`, `0xc64`, `0xc68`, `0xc6c` | FWSTS1-6 | Firmware status words (the PCI-config status registers of a normal MEI device, at `0xc00` + their config offset). |

Interrupts: enable `0x190044`, mask `0x1900f4` ("GUnit/CSME" bank); interface n reports in bit 15 - n (HECI1 bit 15, HECI2
bit 14); class "other", instance 6. The message protocol above the circular buffer (bus messages, client enumeration) is the
generic MEI host bus protocol, which the kernel's separate MEI driver speaks over the auxiliary device; the graphics driver
itself only creates that device and forwards the interrupt, so it needs no more than this section. The firmware services carried
over a GSC HECI are in [GuCHuC.GscServices.md](GuCHuC.GscServices.md).

### 13.5 Observation architecture (OA performance counters)

Sources: `i915/i915_perf.c`, `i915/i915_perf_oa_regs.h`, `gt/intel_gt_regs.h`; Mesa `src/intel/perf/`. Gen12 splits the unit into
a global part (OAG), which samples all contexts into a buffer, and a per-render-context part (OAR), whose counters live in the
render context image (192 dwords at dword `0x518`).

| Offset | Name | Fields |
|---|---|---|
| `0xdaf4` | OAG_OACONTROL | bit 0 enable; bits from 2: report format (5 = A32u40_A4u32_B8_C8, 256-byte reports). |
| `0xdaf8` | OAG_OA_DEBUG | Masked. bit 1 no context-switch reports, bit 2 no "GO 1→0" reports, bit 5 no clock-ratio reports, bit 6 include the clock ratio in reports. |
| `0xdafc` | OAG_OASTATUS | bit 0 report lost, bit 1 buffer overflow, bit 2 counter overflow. Write 0 to clear. |
| `0xdb00` | OAG_OAHEADPTR | Read position (GGTT address; bits 31:6). |
| `0xdb04` | OAG_OATAILPTR | Write position (bits 31:6, mask `0xffffffc0`). |
| `0xdb08` | OAG_OABUFFER | bit 0 = 1 GGTT (0 PPGTT); bits 5:3 size: 0 = 128 KiB … 7 = 16 MiB; bits 31:6 base address. |
| `0x2b28` | OAG_OAGLBCTXCTRL | bit 0 counter resume, bit 1 timer enable, bits from 2: timer period exponent. |
| `0x2960` | OAR_OACONTROL | bit 0 enable, bits from 1: format. Context-saved (dword `0x5b0`). |
| `0x2968` | OAR_OASTATUS | OAR status. |
| `0x2360` | OACTXCONTROL (engine base + `0x360`) | Context-saved (render dword `0x140`). |
| `0xceec` | OA_TLB_INV_CR | Write 1 to invalidate the OA TLB; hardware clears it. |
| `0x8718` | SQCNT1 | bit 30: performance-monitor enable. |
| `0xd04` | RPM_CONFIG1 | bit 9: NOA (signal routing) enable. |

The timer period is 2^(exponent + 1) timestamp ticks. CONTEXT_CONTROL bit 8 (masked) enables the OAR counters of a context.

Enable sequence (global sampling):

1. Allocate a 16 MiB buffer, map it in the GGTT at a 16 MiB-aligned address, and clear it.
2. Write OAG_OASTATUS = 0, OAG_OAHEADPTR = base, then OAG_OABUFFER = base | size 7 | GGTT, then OAG_OATAILPTR = base. The buffer
   register must be written after the head and before the tail.
3. OAG_OA_DEBUG: masked-set bits 5 and 6; masked-clear bit 1 when reports are wanted in the buffer, masked-set it otherwise.
4. OAG_OAGLBCTXCTRL = counter resume | timer enable | period exponent << 2, or 0 for no periodic reports.
5. Set SQCNT1 bit 30. For a single-context stream set OAR_OACONTROL (format << 1 | 1) and CONTEXT_CONTROL bit 8 in that
   context's image.
6. Load the metric set's configuration registers (below; they include RPM_CONFIG1 and so the NOA enable) with
   MI_LOAD_REGISTER_IMM from a batch on the render engine, followed by a short wait for the NOA network to settle.
7. Program the buffer as in step 2 and write OAG_OACONTROL = format << 2 | 1.

Disable: OAG_OACONTROL = 0, wait up to 50 ms for bit 0 to read 0, write 1 to OA_TLB_INV_CR and wait up to 50 ms for it to clear;
when the stream closes, clear the context's OAR enable, RPM_CONFIG1 bit 9 and SQCNT1 bit 30.

Registers a metric set may program (the kernel accepts nothing else from user space): multiplexer `0xd00`-`0xd04`, NOA configuration
`0xd0c`-`0xd2c`, `0x9840` (GDT chicken bits), NOA write `0x9884`-`0x9888`, `0x20cc`; boolean counters `0x2b2c`, start triggers
`0xd900`-`0xd91c`, report triggers `0xd920`-`0xd93c`, counter event controls `0xd940`-`0xd97c`, `0xdc00`-`0xdc3c`, `0xdc40`,
`0xdc44`; flexible EU counter configuration `0xe458`, `0xe558`, `0xe658`, `0xe758`, `0xe45c`, `0xe55c`, `0xe65c`. The metric sets
themselves (which values select which signals) are Intel's per-platform tables in Mesa (`src/intel/perf/oa-tgl.xml` and siblings).

Report layout, format 5 (64 dwords): dword 0 report id (bits 25:19 reason: 1 timer, 8 context switch, 0x20 clock-ratio change;
bit 16 context id valid), dword 1 timestamp, dword 2 context id, dword 3 GPU clock ticks, dwords 4-35 the low 32 bits of the
40-bit A counters 0-31 (the high bytes are packed in dwords 40-47), dwords 36-39 A counters 32-35, dwords 48-55 B counters,
dwords 56-63 C counters. The registers that hold the same counters can be read by user batches (section 16.4: `0x2700`, `0x2b00`,
`0xd900` blocks and the OAR block at `0x2800`).

### 13.6 Virtualisation

- GVT-g (mediated pass-through in i915) supports Broadwell through Comet Lake only (`i915/intel_gvt.c`); no Gen12 part.
- SR-IOV: the xe driver marks Tiger Lake and Alder Lake S, P and N as SR-IOV capable (not Rocket Lake or DG1) (`xe/xe_pci.c`). It
  requires GuC submission. A virtual function sees `VF_CAP_REG (0x1901f8)` bit 0 = 1. GGTT entries carry the owning function's id
  in bits 11:2 (`xe/regs/xe_gtt_defs.h`), so the physical function's driver can give each function its own GGTT range. The
  provisioning protocol between the physical function and the GuC (VF bootstrap, relay, provisioning KLVs, and on 12.0 the
  `VIRTUAL_CTRL_REG` guest-GTT-update bit and the registers a VF may read) is in [GuCHuC.SrIov.md](GuCHuC.SrIov.md). That file's
  platform list includes Rocket Lake; `xe/xe_pci.c` in the Linux tree used here does not set `has_sriov` for Rocket Lake, so
  this document follows `xe_pci.c`.

## 14. Interrupts

### 14.1 Registers

| Offset | Name | Use |
|---|---|---|
| `0x190008` | DG1 master tile interrupt | DG1 only: bit 31 master enable, bit 0 = tile 0 pending. |
| `0x190010` | GFX_MSTR_IRQ | bit 31 master enable; bit 30 PCU; bit 29 GU misc; bit 16 display; bit 1, bit 0 = GT bank 1, bank 0 pending. |
| `0x190018`, `0x19001c` | GT_INTR_DW0, DW1 | One pending bit per source (table below). Write 1 to clear. |
| `0x190030` | RENDER_COPY_INTR_ENABLE | bits 31:16 render engine events, bits 15:0 blitter events. |
| `0x190034` | VCS_VECS_INTR_ENABLE | bits 31:16 video decode events, bits 15:0 video enhancement events. |
| `0x190038` | GUC_SG_INTR_ENABLE | bits 31:16 GuC events. |
| `0x19003c` | GPM_WGBOXPERF_INTR_ENABLE | Power-management (RPS) events. |
| `0x190040`, `0x190044` | CRYPTO_RSVD, GUNIT_CSME enables | PXP and CSME/GSC events. |
| `0x190060`, `0x190064` | INTR_IDENTITY_REG0, 1 | bit 31 data valid; bits 25:20 engine instance; bits 18:16 engine class; bits 15:0 event bits. |
| `0x190070`, `0x190074` | IIR_REG_SELECTOR0, 1 | Write one bit to select which source the identity register shows. |
| `0x190090` | RCS0_RSVD_INTR_MASK | bits 31:16 render engine 0 event mask. |
| `0x1900a0` | BCS_RSVD_INTR_MASK | bits 31:16 blitter. |
| `0x1900a8` | VCS0_VCS1_INTR_MASK | bits 31:16 VCS0, bits 15:0 VCS1. |
| `0x1900ac` | VCS2_VCS3_INTR_MASK | bits 31:16 VCS2, bits 15:0 VCS3. |
| `0x1900d0` | VECS0_VECS1_INTR_MASK | bits 31:16 VECS0, bits 15:0 VECS1. |
| `0x1900e8`, `0x1900ec`, `0x1900f0`, `0x1900f4` | GUC_SG, GPM_WGBOXPERF, CRYPTO_RSVD, GUNIT_CSME masks | |
| `0x444f0…0x444fc` | GU_MISC ISR, IMR, IIR, IER | bit 27 = GSE (ASLE/OpRegion event). |

Pending-bit positions in `GT_INTR_DW0`: 0 render engine; 15 blitter; 16 GT power management; 19 KCR (PXP); 25 GuC; 28 G-unit; 31
CSME. In `GT_INTR_DW1`: bit n = video decode box n; bit `31 - n` = video enhancement box n. Engine class in the identity register:
0 render, 1 video decode, 2 video enhancement, 3 copy, 4 "other" (instance 0 GuC, 1 GT power management, 4 KCR, 6 GSC).

Engine event bits (in enables, masks and identity): bit 0 user interrupt (MI_USER_INTERRUPT), bit 3 command-streamer error, bit 8
context switch (CSB event), bit 11 semaphore wait. GuC event: bit 15 GuC-to-host.

### 14.2 Sequences

**Disable everything (reset state):** write 0 to `0x190010` (and to `0x190008` on DG1); write 0 to the enable registers `0x190030`,
`0x190034`, `0x19003c`, `0x190038`, `0x190040`; write `0xffffffff` to all mask registers.

**Enable (execlist submission):** events = user interrupt + CS error + context switch + semaphore wait = `0x0909`.
`0x190030 = 0x09090909`, `0x190034 = 0x09090909`; `0x190090 = 0x1900a0 = ~(0x0909 << 16)`; `0x1900a8 = 0x1900ac = 0x1900d0 =
~0x09090909`. Leave power-management events masked until RPS is enabled. With the GuC: `0x190038 = 0x80000000` and
`0x1900e8 = ~0x80000000`. With GuC submission only the user interrupt (bit 0) is enabled for engines. Then set up GU misc (unmask
and enable bit 27) and write `0x80000000` to `0x190010` (DG1: to `0x190008`), followed by a read to post it.

**Handler:**

1. Integrated: write 0 to `0x190010` (master disable), then read it: the value is the set of pending top-level sources. If 0, write
   `0x80000000` back and return "not ours". DG1: do the same with `0x190008`; if bit 0 (tile 0) is set, read `0x190010` and write the
   value back to acknowledge it.
2. For bank b in {0, 1} whose bit is set: read `GT_INTR_DW(b)`. For each set bit: write that bit to `IIR_REG_SELECTOR(b)`; poll
   `INTR_IDENTITY_REG(b)` until bit 31 is set (up to about 100 µs); write `0x80000000` to the identity register to acknowledge;
   dispatch on class, instance and event bits (context-switch → process the CSB; user interrupt → wake waiters; error → reset
   handling). After all bits, write the value read back to `GT_INTR_DW(b)` to clear it.
3. If bit 16: run the display interrupt handler. If bit 29: read and write back `GU_MISC_IIR`.
4. Write `0x80000000` to the master register again.

## 15. Power, clocks, thermal, reset

### 15.1 Clock and timestamp frequency

Engine timestamps (`TIMESTAMP`, `CTX_TIMESTAMP`, and the units of the RPS/RC6 interval registers) tick at a frequency found as
follows. Read `CTC_MODE (0xa26c)`. If bit 0 is 1 (divide logic): read the display timestamp-override register `0x44074`; frequency
= `((bits 9:0) + 1) × 1 MHz + 1 MHz / ((bits 15:12) + 1)`. Otherwise read `RPM_CONFIG0 (0xd00)`: take the crystal frequency from
bits 5:3 (24, 19.2, 38.4 or 25 MHz) and shift it right by `3 - (bits 2:1)`.

### 15.2 RC6 and power gating

With forcewake held, and unless the GuC manages RC6:

1. RC6 wake rate limit `0xa09c` = `54 << 16 | 85`; media wake rate limit `0xa0a0` = 150; RC evaluation interval `0xa0a8` =
   125000; RC idle hysteresis `0xa0ac` = 25; for every engine, max idle count `base + 0x54` = 10; GuC max idle count `0xc3e4` =
   10; RC sleep `0xa0b0` = 0; RC6 threshold `0xa0b8` = 50000. Time values are in units of 1.28 µs.
2. Media power-gate idle hysteresis `0xa0c4` = 60 and render power-gate idle hysteresis `0xa0c8` = 60 (units of 1.28 µs; the
   hardware documentation suggests 25, the kernel uses a value above its interrupt-to-resubmit latency).
3. `RC_CONTROL (0xa090)` = hardware enable (bit 31) + RC6 enable (bit 18) + evaluation mode 1 (timeout). When the GuC controls RC6,
   set only bit 18.
4. `PG_ENABLE (0xa210)` = render (bit 0) + media (bit 1) + media sampler (bit 2), plus, on everything except DG1, for each present
   video decode box n: HCP gate (bit `3 + 2n`) and MFX gate (bit `4 + 2n`).

To disable: write 0 to `PG_ENABLE` and `RC_CONTROL`.

### 15.3 Frequency (RPS)

Frequencies are expressed as ratios in units of 50/3 MHz (16.67 MHz): MHz = ratio × 50 / 3. Request a frequency by writing
`ratio << 23` to `RPNSWREQ (0xa008)`; read the current one from `RPSTAT1 (0x1381b4)` bits 19:11. With the GuC, SLPC replaces
everything below ([GuCHuC.md](GuCHuC.md)). Source for this section: `gt/intel_rps.c`, `gt/intel_llc.c`, `gt/intel_gt_clock_utils.c`,
`include/drm/intel/mchbar_regs.h`, `include/drm/intel/intel_pcode_regs.h`.

**Limits.** The MCHBAR registers are mirrored into GT MMIO at `0x140000`:

| Offset | Name | Use |
|---|---|---|
| `0x145998` | RP_STATE_CAP | bits 7:0 RP0 (maximum), bits 15:8 RP1 (not used on Gen10+), bits 23:16 RPn (minimum). Units of 50 MHz. |
| `0x145994` | RP_STATE_LIMITS | Current hardware limits (read for diagnostics). |
| `0x145ef0` | FREQ_INFO_REC | bits 15:8 RPe/RP1, the efficient frequency, in 50 MHz units. |
| `0x145948` | GT_PERF_STATUS | Current frequency (diagnostics). |
| `0x145e04` | DCLK | bits 3:0 memory clock in units of 266.67 MHz (used for the ring table). |

Multiply each 50 MHz value by 3 to get a ratio in 16.67 MHz units. The kernel then sets: hardware minimum = RPn, hardware
maximum = RP0, RP1 = FREQ_INFO_REC's value. The efficient frequency starts as RP1 and is replaced, if the PCODE read succeeds, by
PCODE command `0x1a` (dynamic duty-cycle control, a read): DATA0 bits 15:8 × 3, clamped to [minimum, maximum]. The software
limits start at the hardware limits, the boost frequency at the maximum, the idle frequency at the minimum.

**Ring (LLC) frequency table**, integrated parts only (not DG1, which has no shared LLC): for each GPU ratio g in 50 MHz units from
the maximum down to the minimum, PCODE command `0x8` (write minimum-frequency table) with DATA0 = `g | ring << 16 | ia << 8`, where
on Gen9 and later ring = g and ia = 0 (the CPU frequency is left to the CPU's own governor). Command `0x9` reads the table back.

**Autonomous up/down events.** Program once (Gen9+): idle hysteresis `0xa070` = 10, then set the minimum frequency. On each change
of power mode the kernel writes:

| Register | Value |
|---|---|
| `0xa068` RP_UP_EI | up interval |
| `0xa02c` RP_UP_THRESHOLD | up interval × up threshold (95 %) |
| `0xa06c` RP_DOWN_EI | down interval |
| `0xa030` RP_DOWN_THRESHOLD | down interval × down threshold (85 %) |
| `0xa024` RP_CONTROL | enable (bit 7) + hardware normal media mode (`2 << 9`) + media-is-graphics (bit 8) + up busy-average (`2 << 3`) + down idle-average (2); no media turbo bit on Gen10+ |

The interval and threshold registers count in units of 16 timestamp ticks: value = ceil(time_ns × timestamp_Hz / 10^9 / 16)
(timestamp frequency, section 15.1). The kernel's intervals are 16000/32000 (low power), 13000/32000 (between) and 10000/32000
(high power) up/down, converted as microseconds (time_ns = value × 1000; the kernel notes that the hardware's own unit is
1.28 µs), and the threshold time is interval × percentage × 10 ns.

Power-mode transitions on each new ratio v: low → between when v > efficient + 1 and rising; between → low when v ≤ efficient and
falling; between → high when v ≥ RP0 and rising; high → between when v < (RP1 + RP0) / 2 and falling. At the minimum software limit
the mode is low, at the maximum it is high; an interactive client forces high.

After each frequency change:

1. `RP_INTERRUPT_LIMITS (0xa014)` = maximum software limit `<< 23`, plus minimum software limit `<< 14` only when v is at or below
   the minimum (setting the lower limit earlier loses a down event right after RC6 exit).
2. `PMINTRMSK (0xa168)`: unmask up-interval-expired (bit 2) and up-threshold (bit 5) only below the maximum, and up-interval-expired,
   down-threshold (bit 4) and down-timeout (bit 6) only above the minimum; keep bit 9 (ARAT expired) unmasked when the GuC submits.
   Bit 1 is down-interval-expired.

Interrupt handling (events arrive as GT power-management interrupts, class "other", instance 1, unmasked in `0x1900ec`/`0x19003c`):
on up-threshold the step doubles (starting at +1) unless already at the maximum; on down-timeout go to the efficient frequency, or
to the minimum if already at or below it; on down-threshold the step doubles downwards (starting at -1) unless at the minimum. Add
the step, clamp to the software limits, and request the result. A client boost request jumps straight to the boost frequency.

### 15.4 Reset

`GDRST (0x941c)` bits: 0 full GT, 1 render, 2 blitter, 3 GuC, 5…12 video decode boxes 0…7, 13…16 video enhancement boxes 0…3,
17…20 SFC 0…3. Writing a bit starts that domain's reset; the hardware clears it when finished.

**Stopping an engine** (before a reset, with forcewake):

1. Set the "preempt" dword in its status page so a context at an arbitration point parks there.
2. `MI_MODE (base + 0x9c)` masked-set STOP_RING: `0x01000100`. Because of Wa_22011802037 also masked-set bit 10 of `RING_MODE
   (base + 0x29c)` (stop the pre-parser/prefetch): `0x04000400`.
3. Wait for `MI_MODE` bit 9 (idle): spin up to 1 ms, then up to 100 ms. On timeout, proceed anyway if head equals tail.
4. Wait for any `MI_FORCE_WAKEUP` in flight (Wa_22011802037): read the engine's idle-message register (`0x8000` render, `0x8004`
   VCS0, `0x800c` blitter, `0x8010` VECS0, `0x80c0` VCS2); pending domains = `(value & (value >> 16) & 0x3e00) >> 9`; if non-zero, wait 1
   µs, then
   wait up to 5 ms for the matching bits of `PWRGT_DOMAIN_STATUS (0xa2a0)` to be set, then wait 1 µs.

**Engine reset:**

1. `RESET_CTL (base + 0xd0)` masked-set bit 0 (`0x00010001`); wait up to 700 µs for bit 1 (ready). If bit 2 (catastrophic error)
   is set instead, write `0x00040004` and wait for it to clear.
2. Build the GDRST mask: the engine's bit, plus SFC handling:
   - Video decode box with SFC access: if `base + 0x890` bit 0 (SFC in use by this box) is set, set `base + 0x88c` bit 0 (forced
     lock) and wait up to 1 ms for `base + 0x890` bit 1 (ack); if acknowledged and still in use, add SFC bit `17 + instance / 2`.
   - Wa_14010733141: if the box's MFX is not using the SFC but its HCP is (`base + 0x2914` bit 0), force-lock the paired video
     enhancement box (instance `i / 2`) instead and include the SFC reset if that box holds it.
   - Video enhancement box: if `base + 0x2014` bit 0 (usage) is set, set `base + 0x201c` bit 0, wait up to 1 ms for
     `base + 0x2018` bit 0, and add SFC bit `17 + instance`.
3. Write the mask to GDRST; busy-poll up to 2 ms for the bits to clear. On IP below 12.70 (all of these parts) do the write-and-poll
   twice (the second only if the first succeeded). Then wait 50 µs. An engine reset is attempted once; a failure escalates to a
   full reset.
4. Clear the forced-lock bits; write `RESET_CTL` masked-clear bit 0 (`0x00010000`).
5. Re-initialise the engine (section 7.3) and resubmit. The context that was running when the engine hung gets its image rebuilt
   from the default state (ring head moved past the guilty request).

**Full reset:** stop all engines, perform step 1 for every engine, write GDRST bit 0 and wait for it as in step 3. If that fails,
retry the whole reset up to 3 times in all. If the reset after a hang still fails, the kernel retries it again up to 3 times with
sleeps of 10, 20 and 30 ms before each attempt. Then redo initialisation from PAT onward (section 7). The display engine is not
affected.

Faults: on a GPU page fault `RING_FAULT_REG (0xcec4)` bit 0 is set and the address is in `0xceb8`/`0xcebc` (section 5.3). Clear by
writing the register with bit 0 cleared, and clear `EIR` of the engine.

### 15.5 Suspend and resume

The order the i915 driver uses; all of it runs with every forcewake domain held.

**Suspend:**

1. Stop accepting new work and wait up to 0.5 s for every engine to go idle. If they do not, declare the GPU wedged (fail all
   outstanding requests) and continue.
2. Suspend the GuC if it is in use.
3. Unless the system enters suspend-to-idle (where the GT keeps its state), disable RPS and RC6 (section 15.2 and 15.3, in reverse).
4. Sanitise: put every engine into reset-prepare (section 15.4, "Engine reset" step 1), reset all engines with GDRST (skipped only
   on parts whose GPU reset also resets the display, which none of these are), reset the GuC, end the reset on every engine, and
   return RPS to its idle state.

**Resume** (also after runtime suspend that powered the GT down):

1. Sanitise as in suspend step 4, this time always resetting the engines.
2. Disable RC6 explicitly before touching anything else: take RC6 control back from the GuC, then write `PG_ENABLE = 0`,
   `RC_CONTROL = 0` and `RC_STATE (0xa094) = 0`.
3. Restore the GGTT from the driver's record of its mappings (its entries live in memory that does not survive S3), then redo
   section 7 from step 8: workarounds (applied and verified), PPGTT setup, GuC/HuC load, MOCS tables.
4. Enable RPS, then for every engine redo the engine bring-up of section 7.3 (the kernel context's saved state is lost, so the next
   switch must restore from the default image), then enable RC6 and resume the GuC.

The aux table, being ordinary graphics memory in each address space, survives as long as the memory holding it does (system memory
on integrated parts; on DG1 local memory contents are lost over S3 and the driver must have evicted or saved them before suspend).

## 16. Quirks and workarounds

Numbers are Intel workaround IDs. "All" means every platform in this document.

### 16.1 GT workarounds (MMIO, re-applied after reset)

| ID | Platforms | Action |
|---|---|---|
| (steering) | All | `MCR_SELECTOR`: slice 0, lowest present DSS (section 6.3). |
| 14011060649 | All | For every present even-numbered video decode box: set bit 22 (IECP unit clock-gate disable) in `base + 0x3f10`. |
| 14011059788 | All | Set DFR disable in `0x9550` (steered). |
| 14015795083 | All | Clear bit 1 (render DOP clock gate enable) of `MISCCPCTL (0x9424)`. Firmware may have locked the register; do not verify. |
| 1409420604 | DG1 | Set CPSS unit clock-gate disable in `0x9528` (steered). |
| 1408615072 | DG1 | Set VS unit clock-gate disable in `0x94e4`. |

### 16.2 Engine workarounds (MMIO, per engine, re-applied after reset)

| ID | Engine | Platforms | Action |
|---|---|---|---|
| (MOCS) | every engine | All | `CMD_CCTL (base + 0xc4)`: masked write of read MOCS (bits 6:0) and write MOCS (bits 13:7) = uncached index `<< 1`. |
| tuning | render | All | Clear bit 7 of `GARBCNTL (0xb004)`. |
| tuning | render | All | `SAMPLER_MODE (0xe18c)`: masked-set indirect-state base-address override. |
| 1406941453 | render | All | `SAMPLER_MODE`: masked-set small-PL enable. |
| (none) | render | All | `CS_DEBUG_MODE1 (0x20ec)`: masked-set bit 1 (FF DOP clock-gate disable). |
| 1606931601 | render | All | `ROW_CHICKEN2 (0xe4f4)`: masked-set disable early read. |
| (none) | render | All | `FF_THREAD_MODE (0x20a0)`: set bit 19 (tessellation DOP gate disable). |
| 1409804808 | render | TGL, RKL, ADL, RPL | `ROW_CHICKEN2`: masked-set push-constant dereference hold disable. |
| 14010229206 | render | TGL, RKL, ADL, RPL | `ROW_CHICKEN4 (0xe48c)`: masked-set TDL push disable. |
| 1607297627 | render | TGL, RKL, ADL-P family | `RING_PSMI_CTL (0x2050)`: masked-set bits 7 and 12. |
| (preemption) | render | All | `FF_SLICE_CS_CHICKEN1 (0x20e0)`: masked-set bit 14 (per-context preemption control). |

### 16.3 Context workarounds (render context image)

These are emitted as `MI_LOAD_REGISTER_IMM` once per engine, in the request that records that engine's default context image
(section 10.2); every new context starts as a copy of that image, so the values live in the context image rather than being MMIO
writes. One entry applies to the blitter's contexts rather than the render one:

| ID | Platforms | Action |
|---|---|---|
| (MOCS) | All | Blitter contexts: `BLIT_CCTL (base + 0x204)`, read-modify-write (not masked), source (bits 6:0) and destination (bits 14:8) MOCS = uncached index `<< 1`. Blits that do not name a MOCS use these. |
| 1409142259 and related | All | `COMMON_SLICE_CHICKEN3 (0x7304)`: masked-set bit 9. |
| (GPGPU preemption) | All | `CS_CHICKEN1 (0x2580)`: GPGPU preemption level field = 1 (thread group), masked. |
| 16011163337, 1604555607, 1608008084 | All | `FF_MODE2 (0x6604)`: TDS timer = 4, GS timer = 224 (plain write; cannot be verified by read-back). |
| 1806527549 | TGL, RKL, ADL, RPL | `HIZ_CHICKEN (0x7018)`: masked-set bit 13. |
| 1606376872 | TGL, RKL, ADL, RPL | `COMMON_SLICE_CHICKEN4 (0x7300)`: masked-set bit 6. |
| (fast-clear performance) | All | `WM_CHICKEN2 (0x5584)`: set bit 5. |
| 1409044764 | DG1 | `COMMON_SLICE_CHICKEN3`: masked-clear bit 12. |
| 22010493298 | DG1 | `HIZ_CHICKEN`: masked-set bit 14. |
| 18022495364 | All | In the indirect-context batch: `CS_DEBUG_MODE2 (0x20d8)` masked-set bit 6 (section 10.6). |
| 16010904313 | All | Context timestamp fix-up in the indirect-context batch (section 10.6). |
| 1409600907 | All | Depth stall with every depth-cache flush. |

### 16.4 Register whitelist

`FORCE_TO_NONPRIV` slot i (`base + 0x4d0 + 4i`, 12 slots) allows unprivileged batches to access one register range. Slot value =
register offset, combined with: bits 29:28 access (0 read/write, 1 read-only, 2 write-only); bits 1:0 range (0 = 1 register, 1 = 4,
2 = 16, 3 = 64 registers starting at the offset); bit 30 deny. Unused slots are written with the engine's `NOPID` offset
(`base + 0x94`).

| Engine | Register | Access |
|---|---|---|
| Render | `0x2348` PS_INVOCATION_COUNT (range of 4 registers) | read-only |
| Render | `0x7010` COMMON_SLICE_CHICKEN1 | read/write |
| Render | `0x7018` HIZ_CHICKEN | read/write |
| Render | `0x7304` COMMON_SLICE_CHICKEN3 | read/write |
| Other engines | `base + 0x3a8` CTX_TIMESTAMP | read-only |

On top of these slots the hardware has a fixed allow list per engine (TGL PRM Vol 8), generated into
[Gen12XeLP.Privilege.md](Gen12XeLP.Privilege.md) with the read-only list and the behaviour of privileged commands in an
unprivileged batch. In short: every engine may write its own GPRs, `NOPID`, `INSTPM`, predicate results, the watchdog pair
`PR_CTR_CTL`/`PR_CTR_THRSH` and its own aux-table and TR-TT registers; the render engine additionally the pipeline-statistics and
stream-output counters, the 3DPRIM and dispatch-dimension registers, `MI_PREDICATE_*`, `BB_OFFSET`, the OAR context registers,
`CACHE_MODE_0/1`, `GT_MODE`, `PSS_MODE`, `Z_DISCARD_EN`, `COMMON_SLICE_CHICKEN2`, `CMD_BUFF_CTL`, `VSR_PUSH_CONSTANT_BASE` and the L3
registers `LSQCREG1/4/5/6`, `L3ALLOCREG`, `L3TCCNTLREG`; the blitter `BCS_SWCTRL` and `BLIT_CCTL`; the video engines the MFX block
(512 dwords at base + `0x800`), the HEVC block and the VDENC block. All engines may read the OA counters, OA status and pointers,
the RC6 residency counters and the RPS status registers.

Checked against what Mesa writes from unprivileged batches: `L3ALLOC` (`0xb134`), `GT_MODE` (`0x7008`), the render and compute
aux-table bases and the CS GPRs are in the hardware list. `FF_MODE2` (`0x6604`), `CS_CHICKEN1` (`0x2580`) and `CS_DEBUG_MODE2`
(`0x20d8`) are in neither the hardware list nor the kernel's FORCE_TO_NONPRIV slots, so by the PRM those loads become no-ops; the
VD0 aux base `0x4210` that Mesa's Vulkan driver loads from its copy queue is not in the blitter's list either (section 5.1).
Whether these writes really are dropped is a hardware test (section 19).

### 16.5 Other platform quirks

- **Tiger Lake CSB race** (HSDES 22011248461, 22011327657): section 10.4 step 2.
- **Wa_22011802037** (all 12.0/12.10): stop the pre-parser and wait for forced wake-ups before a reset (section 15.4).
- **Wa_14010733141**: SFC lock through the paired video enhancement box (section 15.4).
- **Wa_16011227922** (DG1): 47-bit PPGTT.
- **Wa_1607794140** (TGL up to C0, DG1): use the FCV variant of CCS_E.
- **Wa_1508744258**: RHWO optimisation off except during resolves.
- **Wa_1207137018**: mip-tail restriction for compressed 3D Ys/Yf surfaces.
- **Wa_18012660806**: GS URB entries limited to 1536.
- **DG1:** PCODE must report initialisation complete before the GT is touched; first 1 MiB of LMEM reserved; no video-box power
  gating bits in `PG_ENABLE`; no LLC; display MOCS is the ordinary L3 entry.
- **Alder Lake N** must load the Alder Lake S GuC image.
- **Wa_1407528679** (all Xe-LP): EU fusion can run a thread pair's block with every channel off, so NoMask instructions with side
  effects need an "any channel live" predicate and NoMask dependencies need their own NoMask SYNC. A compiler rule, described in
  [ExecutionUnitIsa.md](ExecutionUnitIsa.md) (its workaround table).
- **Atomics on compressed surfaces** (12.0): memory atomics on CCS-compressed data are not supported and give undefined results;
  the surface must be resolved first. Mesa's Vulkan driver therefore disables compression on storage images that may be viewed as
  R32 integer (`intel/vulkan/anv_image.c`, quoting Intel's specification page 44930). The related ID 1406337848 ("atomics are slow
  on compressed surfaces") is applied by Mesa only on 12.5.
- Applicability by stepping and the remaining Mesa-side IDs (those with no code path of their own on these platforms) are listed in
  `src/intel/dev/mesa_defs.json`; three of them have no code anywhere (section 19).

## 17. Kernel-to-user interface

The i915 ioctl set (GEM create/mmap, `EXECBUFFER2`, context create/setparam, VM create, `GETPARAM`, `QUERY`, wait/busy, sync-file
fences) is common to all generations and described in [MemoryAndSubmission.md](MemoryAndSubmission.md). Gen12-relevant points:

- User mode owns address assignment (soft-pinned 48-bit addresses, 47 on DG1), must keep the aux-table buffers in every
  execbuffer object list, and must align CCS-capable buffers to 64 KiB.
- DG1: buffers are created in a chosen memory region (local or system) through the create-with-extensions ioctl and the memory
  regions query; mappings of local memory are write-combined.
- The topology query reports one slice, dual-subslices as "subslices", and EUs per DSS from the fuses of section 7.2.
- The MOCS indices of section 9.5 are ABI: the Tiger Lake table is frozen for that reason.
- Framebuffer modifiers 6, 7 and 8 of the Intel vendor space (section 9.7) are the way compressed buffers cross process and
  display boundaries.
- The xe driver exposes the same hardware (behind a force-probe option) with its own ioctl set, always using GuC submission.

## 18. Implementation checklist

1. Probe: match the device ID, map BAR 0, decode the stepping. DG1: PCODE wait. *Test:* read fuses with forcewake; DSS mask and
   engine list look plausible.
2. Forcewake with the fallback handshake and the range table. *Test:* `RING_MODE` of each engine reads back after a masked write.
3. GGTT, scratch page, PAT. *Test:* write and read back an entry; map a page and read it through the aperture (integrated).
4. Interrupt hierarchy with the identity-register protocol. *Test:* MI_USER_INTERRUPT from a kernel batch arrives with the right
   class and instance.
5. Steering, GT workarounds, MOCS tables. *Test:* read back and verify every workaround except the unverifiable ones.
6. Context image builder from the layout tables; record the default image. *Test:* an empty request completes; the saved image has
   sane LRI headers at the listed dwords.
7. ELSQ submission and CSB processing, including the all-ones race check. *Test:* two contexts in two ports, preemption,
   completion order.
8. Request framing: flushes, aux invalidation, breadcrumbs, the indirect-context batch. *Test:* on a blitter or video engine a user
   batch that reads `CTX_TIMESTAMP` (whitelisted there; not on the render engine) works; a write to a non-whitelisted register is
   dropped.
9. PPGTT with 4 KiB pages, then 64 KiB and 2 MiB. *Test:* batch in PPGTT writes a known value through MI_STORE_DWORD_IMM.
10. Engine and full reset with SFC locking; hang detection. *Test:* an infinite-loop batch is recovered.
11. RC6 and power gating, then RPS. *Test:* forcewake acks drop when idle; frequency follows load.
12. Render context start-up state, STATE_BASE_ADDRESS, a first triangle without compression.
13. Aux table: build, load the base, invalidate; CCS_E render targets, then fast clear and resolve, then HiZ+CCS, stencil CCS, MCS.
    *Test:* render compressed, sample compressed, resolve and compare with an uncompressed render.
14. Display of a CCS-modifier framebuffer; media engines; GuC/HuC if wanted.
15. Privilege: run user batches from PPGTT (unprivileged) and keep kernel batches in the GGTT. *Test:* a user batch's LRI to a
    register in [Gen12XeLP.Privilege.md](Gen12XeLP.Privilege.md) section 2 reads back; one to a register outside it (for example
    `FF_MODE2`) leaves the old value and sets the privilege-violation bit in the engine's error identity register.
16. RPS limits and the ring table from section 15.3. *Test:* RP0, RP1 and RPn read from `0x145998`/`0x145ef0` are ordered
    RP0 ≥ RP1 ≥ RPn; requesting RP0 under load shows RP0 in RPSTAT1.
17. Observation counters (section 13.5). *Test:* a periodic stream at exponent e produces reports whose timestamps differ by
    2^(e+1) ticks; the GPU-clock field advances.
18. Protected content (integrated only, section 13.3) and, on DG1, the HECI2 interface (section 13.4). *Test:* KCR_SIP bit 15 sets
    after session creation and clears after the termination batch; on DG1 HECI2's ME_CSR_HA reports ready after a host reset.

## 19. Open gaps

- Display engine, GuC/HuC protocols, EU instruction set and the generic memory/submission model are in the shared documents, not
  here ([DisplaySkylakeAndLater.md](DisplaySkylakeAndLater.md), [GuCHuC.md](GuCHuC.md), [ExecutionUnitIsa.md](ExecutionUnitIsa.md),
  [MemoryAndSubmission.md](MemoryAndSubmission.md)). SR-IOV provisioning is in [GuCHuC.SrIov.md](GuCHuC.SrIov.md) (section 13.6).

### Needs a hardware test

Facts a source documents (or leaves open) that only a run on a real Xe-LP machine can settle. Nothing in this document has been
checked on hardware.

- **Which aux table the blitter walks.** On 12.0 the blitter has an aux-TLB invalidation register (`0x4248`) but no aux-table base
  in the PRM's register lists or its context image (section 5.1). Searched: Linux, Mesa, intel-media-driver, igt, compute-runtime,
  TGL PRM Vol 8. Test: with the render aux base pointing at a valid table and nothing else loaded, blit a CCS-compressed surface
  with XY_BLOCK_COPY_BLT and compare with a resolved copy.
- **Watchdog expiry.** What happens when `PR_CTR_THRSH` is reached (interrupt bit, engine reset or both) is not in Linux, Mesa,
  intel-media-driver or TGL PRM Vol 8 (section 13.2); no driver enables the watchdog, so a driver can leave it off. Test: a
  looping batch with a 1 ms threshold, watching GT_INTR_DW0/DW1 and the engine's error identity register.
- **PRM inconsistencies in the non-render context image**: the blitter-only registers are written as `0x02200`/`0x02204`, the aux
  section's position is given two ways, and whether the saved MI_FORCE_WAKEUP is re-issued on restore is not stated
  ([Gen12XeLP.ContextImage.md](Gen12XeLP.ContextImage.md), section 2 notes 2, 3 and 5). The kernel writes none of these dwords.
  Test: read a saved blitter and video context image.
- **"Pitch + 1" for media compression** (section 11.4): whether Gen12's aux-table media compression still needs the extra tile.
  Test: decode into a media-compressed surface without the padding and check the output and the neighbouring memory.
- Mesa's unprivileged writes to `FF_MODE2` (`0x6604`), `CS_CHICKEN1` (`0x2580`) and `CS_DEBUG_MODE2` (`0x20d8`) are dropped,
  since they are in neither the PRM's allow list nor the kernel's FORCE_TO_NONPRIV slots (section 16.4). Test: write each from a
  PPGTT batch and read it back with MI_STORE_REGISTER_MEM from a privileged batch.
- Mesa's Vulkan copy queue's load of `0x4210` is a no-op on the blitter (section 5.1). Same method.
- The context image layouts of [Gen12XeLP.ContextImage.md](Gen12XeLP.ContextImage.md) beyond the dwords the kernel writes.
  Test: dump a saved image and walk its LRI headers.
- The MMIO remap behaviour (section 6.5): an LRI with bit 17 set to `0x4210` from a context running on VCS2 writes `0x4290`.
- The RPS register values and the ring-table PCODE command (section 15.3), the OA enable sequence and report layout (section
  13.5), the PXP termination batch (section 13.3) and the DG1 HECI2 interface (section 13.4) are taken from the kernel and Intel's
  media driver, and have not been run here.

### Not needed by a driver

- **Unnamed render context slots.** Four MI_LOAD_REGISTER_IMM groups of the render image announce more registers than the PRM's
  table names (dwords `0x0d1`, `0x43a`, `0x78d`, `0x7b9`; [Gen12XeLP.ContextImage.md](Gen12XeLP.ContextImage.md), note 3). They are
  saved and restored by the hardware; a driver writes only the slots the kernel lists (section 10.2).
- **CCS codes for the FCV variant and the compressed-data format.** TGL PRM Vol 5 gives the 4-bit CCS codes (section 11.4) but not
  how the "fast-clear values written through" variant of CCS_E (Wa_1607794140) differs at the code level, nor the compression
  algorithm. Searched: Mesa (isl, blorp, iris, anv), Linux, TGL PRM Vol 5 and 14. A driver selects the mode and lets the hardware
  write and read the CCS; it never interprets the codes beyond "all zero = uncompressed".
- **DG1 HECI message protocol.** Section 13.4 gives the interface registers. The MEI bus protocol above them is spoken by the
  separate MEI driver, not by the graphics driver; the GSC services are in [GuCHuC.GscServices.md](GuCHuC.GscServices.md).

### No public source

- **`Gen12XeLP.Registers.md` parts 2 and 3** are filtered by name only and still contain some registers and fields of other
  generations; field semantics there are names from the kernel header, not descriptions. The authoritative list is TGL PRM Volume 2c
  (register reference). It is published, but no copy could be retrieved in this work (the TGL parts exceed the retrieval size
  limit and the DG1 copy on x.org/freedesktop.org answered 403), so in practice no readable source was available. The same volume
  gives the bit position of GFX_MODE's "Privilege Check Disable" ([Gen12XeLP.Privilege.md](Gen12XeLP.Privilege.md), section 3); a
  driver keeps the checks enabled and does not need that bit.
- **Workaround IDs without any code.** `mesa_defs.json` lists 14010755945, 1409392000 and 14018126777 for these platforms, but no
  code path for them (or for their per-platform sibling IDs) exists in Mesa, Linux, intel-media-driver or igt, and TGL PRM Vol 14
  does not list them. What they require is unknown; only Intel's internal database describes them.
