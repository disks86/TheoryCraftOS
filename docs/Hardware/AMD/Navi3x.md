# AMD Navi 3x and GFX11 / GFX11.5 APUs (RDNA 3)

Hardware reference for the AMD graphics cores numbered GC 11.0.x (GFX11: Navi 31, Navi 32, Navi 33, Phoenix, Phoenix 2, Hawk Point),
GC 11.5.x (GFX11.5: Strix Point, Strix Halo, Krackan Point and later APUs) and GC 11.7.x (GFX11.7), and for the system blocks that sit
around them on the same die: the micro engine scheduler (MES 11), the RLC and IMU power controllers, the SDMA 6 copy engine, the
interrupt handler (OSSSYS 6), the two address-translation hubs (GFXHUB 3 and MMHUB 3) and the bus interface (NBIO 4.3 / 7.7 / 7.11).

Long tables are in companion files:

| File | Contents |
|---|---|
| [Navi3x.Registers.md](Navi3x.Registers.md) | Render-state registers (config, SH, context, user-config), resource descriptor words, GFX11 vs GFX11.5 differences, enumerations |
| [Navi3x.KernelRegisters.md](Navi3x.KernelRegisters.md) | Registers a kernel driver programs: GC (CP, RLC, IMU, GFXHUB, SDMA), MMHUB, ATHUB, OSSSYS, NBIO, HDP, LSDMA, with fields |
| [Navi3x.Commands.md](Navi3x.Commands.md) | PM4 type-3 opcodes and the word and field layout of every packet (PFP, ME and MEC views) |
| [Navi3x.MesApi.md](Navi3x.MesApi.md) | MES command frames byte by byte, and the gfx, compute and SDMA queue descriptors (MQD) dword by dword |
| [Navi3x.GoldenRegisters.md](Navi3x.GoldenRegisters.md) | Golden register settings, the IMU RLC RAM tables, and the default context state |
| [Navi3x.Swizzle.md](Navi3x.Swizzle.md) | Surface swizzle equations of every GFX11 swizzle mode, and the DCC and HTILE metadata equations |
| [Navi3x.PciIds.md](Navi3x.PciIds.md) | PCI device IDs, chip per device, product name per PCI revision (generated from libdrm and pci.ids) |

## 1. Scope and identification

### 1.1 Chips covered

The graphics core version (GC major.minor.revision) comes from the IP discovery table in the device's own firmware image (see
[AmdgpuCore.md](AmdgpuCore.md)); it selects everything in this document. There is no table of PCI device IDs in the kernel driver for
these chips: it binds to any device with vendor 0x1002 and a display class code, reads the discovery table, and goes by the versions
found there.

| GC version | Chip (Mesa name) | Products | Level | Kind | Kernel family id | LLVM processor |
|---|---|---|---|---|---|---|
| 11.0.0 | Navi 31 | Radeon RX 7900 series | GFX11 | discrete | 145 (GC_11_0_0) | gfx1100 |
| 11.0.3 | Navi 32 | Radeon RX 7800, 7700 | GFX11 | discrete | 145 | gfx1101 |
| 11.0.2 | Navi 33 | Radeon RX 7600, 7700S (mobile) | GFX11 | discrete | 145 | gfx1102 |
| 11.0.1 | Phoenix (Phoenix 1) | Ryzen 7040, 8040, Z1 Extreme | GFX11 | APU | 148 (GC_11_0_1) | gfx1103 |
| 11.0.4 | Phoenix 2 | Ryzen Z1, some Ryzen 8040 | GFX11 | APU | 148 | gfx1103 |
| 11.0.1 / 11.0.4 | Hawk Point 1 / Hawk Point 2 | Ryzen 8040 refresh; treated as Phoenix / Phoenix 2 | GFX11 | APU | 148 | gfx1103 |
| 11.5.0 | Strix Point (Strix 1) | Ryzen AI 360 to 375 | GFX11.5 | APU | 150 (GC_11_5_0) | gfx1150 |
| 11.5.1 | Strix Halo | Ryzen AI Max | GFX11.5 | APU | 150 | gfx1151 |
| 11.5.2 | Krackan Point (Krackan 1) | Ryzen AI 330 to 350 | GFX11.5 | APU | 150 | gfx1152 |
| 11.5.3 | "GFX1153" (no product name in the sources) | | GFX11.5 | APU | 150 | gfx1153 |
| 11.5.6 | "GFX1156" (no product name in the sources) | | GFX11.5 | APU | 150 | gfx1153 (Mesa); the kernel's KFD reports target 11.5.4 (gfx1154) |
| 11.5.4 | no name in the sources | | GFX11.5 | APU | 150 (display code: 154) | gfx1154 (KFD target version 110504); Mesa has no range for it and compiles for gfx1150, see below |
| 11.7.0 | "GFX1170" | | GFX11.7 | APU | 154 (GC_11_5_4) | gfx1170 |
| 11.7.1 | "GFX1171" | | GFX11.7 | APU | 154 | gfx1171 |

**LLVM targets.** LLVM's processor table (AMDGPUUsage, "Processors") lists gfx1100 to gfx1103, gfx1150 to gfx1154, gfx1170 and
gfx1171, all members of `gfx11-generic`. The kernel's compute driver (`amdkfd/kfd_device.c`) reports the target version 110504
(gfx1154) for both GC 11.5.4 and 11.5.6, while Mesa maps GFX1156 (11.5.6) to gfx1153; GC 11.0.3 is reported as 110001 (gfx1101), the
other GFX11 parts as their own revision, and 11.0.1 / 11.0.4 both as 110003 (gfx1103).

**Hawk Point.** Mesa's chip identification (`ac_gpu_info.c`) folds Hawk Point 1 into the Phoenix chip and Hawk Point 2 into Phoenix 2
(same GC 11.0.1 / 11.0.4 programming). The revision ranges Mesa keeps for them (below) are never produced by the mainline kernel:
the external revision is the 4-bit silicon revision plus an offset (below), so GC 11.0.1 yields 0x01 to 0x10 (Phoenix 1 range) and
GC 11.0.4 yields 0x80 to 0x8F (Phoenix 2 range). A driver therefore never needs to tell Hawk Point from Phoenix. The PCI ID list
file `pci.ids` (2025.06.09) names device 0x1900 "Phoenix3" and 0x1901 "Phoenix4"; the online PCI ID Repository (pci-ids.ucw.cz, read
2026-12-21) has since renamed them "HawkPoint1" and "HawkPoint2". libdrm's product list gives 0x1900 the Radeon 780M / 760M names of
Phoenix 1 and 0x1901 the Radeon 740M name of Phoenix 2, so Hawk Point 1 = 0x1900 is expected to report GC 11.0.1 and Hawk Point 2 =
0x1901 GC 11.0.4 (no source states the GC revision; see "Needs a hardware test" in section 19).

User space tells chips of one family apart by the **external revision**, which the kernel computes as `silicon revision + offset`.
The silicon revision is **not** the PCI configuration-space revision: it is the 4-bit field `STRAP_ATI_REV_ID_DEV0_F0` (bits 27:24)
of the NBIO strap register `RCC_DEV0_EPF0_STRAP0`, read through the NBIO block (`get_rev_id`), so it is 0 to 15. Its name and
index depend on the NBIO version: NBIO 4.3 `RCC_STRAP0_...` segment 2 index 0x16; NBIO 7.7 `RCC_STRAP0_...` segment 2 index 0x15;
NBIO 7.11.0 to 7.11.3 `RCC_STRAP1_...` segment 2 index 0x15; NBIO 7.11.4 (NBIF 4.10 numbering) `RCC_STRAP0_...` segment 2 index
0x21; NBIO 7.11.5 `RCC_STRAP1_...` segment 2 index 0x21 (`nbio_v4_3.c`, `nbio_v7_7.c`, `nbio_v7_11.c`, `nbif_v6_3_1.c`,
`nbio_v7_11_5.c`). The
PCI revision (0xC8 for an RX 7900 XTX, for example) only names the board product ([Navi3x.PciIds.md](Navi3x.PciIds.md)).

| GC version | Offset added to the silicon revision | Mesa range for the chip (external revision) |
|---|---|---|
| 11.0.0 | 0x01 | Navi 31: 0x01 to 0x0F |
| 11.0.2 | 0x10 | Navi 33: 0x10 to 0x1F |
| 11.0.3 | 0x20 | Navi 32: 0x20 to 0xFE |
| 11.0.1 | 0x01 | Phoenix 1: 0x01 to 0x7F; Hawk Point 1: 0xC0 to 0xEF |
| 11.0.4 | 0x80 | Phoenix 2: 0x80 to 0xBF; Hawk Point 2: 0xF0 to 0xFE |
| 11.5.0 | 0x01 when the silicon revision is 0, otherwise 0x10 | Strix 1: 0x01 to 0x3F |
| 11.5.1 | 0xC1 | Strix Halo: 0xC0 to 0xCF |
| 11.5.2 | 0x40 | Krackan 1: 0x40 to 0x4F |
| 11.5.3 | 0x50 | GFX1153: 0x50 to 0xBF |
| 11.5.6 | 0xD0 | GFX1156: 0xD0 to 0xFE |
| 11.5.4 | 0x01 | no range of its own: 0x01 to 0x10 falls in the Strix 1 range, so Mesa identifies it as Strix 1 (gfx1150); the display code instead forces family 154 for it (section 1.2) |
| 11.7.0 | 0x0F | GFX1170: 0x01 to 0x3F |
| 11.7.1 | 0x40 | GFX1171: 0x40 to 0x7F |

PCI device IDs are not in the Mesa or Linux trees (the kernel keys only the "kicker" firmware on device 0x744B revision 0x00). The
IDs of the products, with the chip each belongs to and the product name per PCI revision, are in [Navi3x.PciIds.md](Navi3x.PciIds.md),
generated from libdrm's `data/amdgpu.ids` and the `pci.ids` list: Navi 31 0x7448 to 0x745E, Navi 32 0x7460 to 0x747E, Navi 33
0x7480 to 0x7499, Phoenix 0x15BF, Phoenix 2 0x15C8, Hawk Point 0x1900 / 0x1901, Strix Point 0x150E, Strix Halo 0x1586, Krackan
0x1114, and three IDs that only the online PCI ID Repository (pci-ids.ucw.cz, read 2026-12-21) names: 0x7449 (Navi 31, Radeon Pro
W7800 48GB), 0x744B (Navi 31, Radeon Pro W7900D) and 0x1902 ("Krackan2", Radeon 820M / 840M; no source gives its GC version). The
kernel agrees that 0x744B is a GC 11.0.0 part: the "kicker" firmware it loads for 0x744B revision 0x00 exists for GFX11 only as
`gc_11_0_0_rlc_kicker.bin` / `gc_11_0_0_imu_kicker.bin` and `psp_13_0_0_*_kicker.bin` (`gfx_v11_0.c`, `imu_v11_0.c`, `psp_v13_0.c`).
Match on vendor and class and read the discovery table; use the IDs only for product names.

### 1.2 Blocks on the die and the driver component for each

The version of every block is read from IP discovery. The table gives the versions that select each programming model.

| Block | Versions | Notes | Reference |
|---|---|---|---|
| Common / SoC glue ("soc21") | follows GC 11.x | reset, clocks, doorbell layout | this document |
| GC (graphics and compute core, CP, RLC) | 11.0.0 to 11.7.1 | | this document |
| IMU (integrated power management unit inside GC) | with GC 11.x | starts the RLC and powers GFX | sections 7 and 8 |
| MES (micro engine scheduler) | 11.0.x | queue scheduling firmware inside GC, ME id 3 | section 10 |
| GFXHUB (GC virtual memory) | 3.0 (11.0.0/1/2/4), 3.0.3 (11.0.3), 11.5.0 (11.5.x, 11.7.x) | same programming, different register indices | section 9 |
| MMHUB (multimedia hub VM) | 3.0.0, 3.0.1, 3.0.2, 3.3.x, 3.4.x | | section 9 |
| ATHUB | 3.0.x | clock gating only | section 15 |
| SDMA (system DMA) | 6.0.0 to 6.1.4, 6.4.0 | two instances on discrete chips, one on APUs | sections 10 and 13 |
| LSDMA | 6.0.0 to 6.0.3 | register-driven copy and fill engine | section 13 |
| OSSSYS / IH (interrupt handler) | 6.0.x; 6.1.x and 6.4.0 | | section 14 |
| NBIO (bus interface) | 4.3.x discrete; 7.7.x Phoenix; 7.11.0 to 7.11.5 GFX11.5 / 11.7 (three register models, section 15.1) | | sections 4, 7 and 15 |
| HDP (host data path) | 6.0.0, 6.0.1, 6.1.0, 6.1.1, 6.4.0 | | sections 6 and 15 |
| PSP / MP0 | 13.0.x, 14.0.x | secure processor, firmware loader | [FirmwarePspSmu.md](FirmwarePspSmu.md) |
| SMU / MP1 | 13.0.x, 14.0.x (15.0.x on the newest APUs) | power management firmware | [FirmwarePspSmu.md](FirmwarePspSmu.md) |
| DCN (display) | 3.2 (11.0.0, 11.0.3), 3.2.1 (11.0.2), 3.1.4 (11.0.1, 11.0.4), 3.5 (11.5.0, 11.5.2), 3.5.1 (11.5.1), 3.6 (11.5.3), 4.2.1 "4.2B" (11.5.6), 4.2 (11.5.4, 11.7.x) | the display core picks its programming model from the kernel family and the external revision, not from the discovery version: family 145 -> 3.2, or 3.2.1 for external revision 0x10 to 0x1F; family 148 -> 3.1.4; family 150 -> 3.5, 3.5.1 for 0xC0 to 0xCF, 3.6 for 0x50 to 0xBF, 4.2B for 0xD0 to 0xDF; family 154 -> 4.2. GC 11.5.4 is reported to the display core as family 154 although its kernel family is 150 (`amdgpu_dm.c`, `dc_resource.c`, `dal_asic_id.h`). The discovery DCN version still selects the DMCUB firmware | [DisplayCore.md](DisplayCore.md) |
| VCN / JPEG | 4.0.0, 4.0.2, 4.0.4 (model "4.0"); 4.0.5, 4.0.6 (model "4.0.5"); 5.3.0 (VCN 5.0.0 programming with JPEG 5.3.0) | the code does not tie 5.3.0 to a GC revision. Kernel commit history (GitHub mirror of the mainline tree, commit dates): JPEG 5.3.0 support was committed on 2026-01-05, together with GC 11.5.4 and NBIO 7.11.4; commit ea3fdd1e ("Disable JDPG on VCN5_3", 2026-07-08) removed JPEG DPG from the power-gating flags of GC 11.7.0 and 11.7.1 only, so GC 11.7.x carries VCN 5.3.0 (11.5.4 keeps JPEG DPG; whether it also has 5.3.0 is open, section 19). A driver selects by the VCN version from discovery | [VideoCodecs.md](VideoCodecs.md) |
| VPE, UMSCH, ISP | APUs only | video processing, multimedia scheduler, camera | [VideoCodecs.md](VideoCodecs.md) |
| UMC | 8.10.0, 8.11.0 | memory controller ECC on discrete chips | [AmdgpuCore.md](AmdgpuCore.md) |

Generation before: [Navi2x.md](Navi2x.md) (GFX10.3), [Navi1x.md](Navi1x.md) (GFX10.1). Generation after: [Navi4x.md](Navi4x.md) (GFX12).
What GFX11 shares with them (the PM4 packet format, the type of shader ISA, the page-table entry format) is described there and in
[AmdgpuCore.md](AmdgpuCore.md) and [GcnShaderIsa.md](GcnShaderIsa.md); this document gives the GFX11 values and everything that is new.

### 1.3 What is new compared with GFX10.3

- A scheduler firmware (MES) owns the hardware queues. The driver no longer maps queues with the KIQ on the compute micro engine; it
  sends 64-dword command frames to the MES, and the "KIQ" is the second MES pipe.
- The CP micro engines (PFP, ME, MEC) can run a new RISC-V based firmware format ("RS64") with separate instruction and data images,
  next to the old "F32" single-image format. The MES is always RS64.
- An IMU micro controller inside GC brings up power and clocks and starts the RLC; firmware can be loaded by the PSP or through an
  "RLC backdoor auto-load" path that needs no PSP.
- There is no constant engine, no CMASK and FMASK allocation path, and no legacy (non-NGG) vertex and geometry shader stages: all
  geometry goes through NGG primitive shaders, and vertex attributes go through an **attribute ring** in memory. GDS is still there
  (4 KiB, 64 GWS entries, 16 OA counters) and the kernel still programs its per-VMID windows (sections 7.3 and 11.4).
- Render state can be written with packed register-pair packets (`SET_CONTEXT_REG_PAIRS_PACKED`, `SET_SH_REG_PAIRS_PACKED`).
- A new 256 KiB swizzle block size for surfaces; GFX11.5 adds 256-byte DCC blocks.
- User-mode queues: user space owns the ring buffer, write pointer and doorbell, and the MES schedules them.

## 2. Sources

Linux kernel (commit 21eda3ea, 7.4-rc7), under `drivers/gpu/drm/amd/`:

| File | Used for |
|---|---|
| `amdgpu/soc21.c` | SoC glue: reset method, clock reference, doorbell layout, clock and power gating flags, external revision |
| `amdgpu/amdgpu_discovery.c` | Which block version selects which programming model; families; instance counts |
| `amdgpu/gfx_v11_0.c`, `gfx_v11_0_3.c`, `gfx_v11_0.h` | GC bring-up, firmware load, CP rings, queue descriptors, RLC, clock and power gating, PM4 emission, resets |
| `amdgpu/imu_v11_0.c`, `imu_v11_0_3.c`, `amdgpu_imu.h` | IMU firmware load and start, RLC RAM tables |
| `amdgpu/mes_v11_0.c`, `amdgpu_mes.c`, `amdgpu_mes.h`, `mes_userqueue.c`, `include/mes_v11_api_def.h` | MES bring-up and command set, user queues |
| `amdgpu/gmc_v11_0.c`, `gfxhub_v3_0.c`, `gfxhub_v3_0_3.c`, `gfxhub_v11_5_0.c`, `mmhub_v3_0.c`, `mmhub_v3_0_1.c`, `mmhub_v3_0_2.c`, `mmhub_v3_3.c`, `athub_v3_0.c` | Memory layout, page tables, TLB flush, fault handling |
| `amdgpu/sdma_v6_0.c`, `sdma_v6_0_0_pkt_open.h` | SDMA engine and packets |
| `amdgpu/ih_v6_0.c`, `ih_v6_1.c`, `amdgpu_ih.c`, `include/soc15_ih_clientid.h`, `include/ivsrcid/gfx/irqsrcs_gfx_11_0_0.h` | Interrupt ring, vector format, client and source ids |
| `amdgpu/nbio_v4_3.c`, `nbio_v7_7.c`, `nbio_v7_11.c` | Doorbell routing, HDP remap, bus clock gating, ASPM |
| `amdgpu/hdp_v6_0.c`, `lsdma_v6_0.c` | HDP flush and gating, LSDMA copy and fill |
| `amdgpu/amdgpu_ucode.h`, `amdgpu_ucode.c` | Firmware file headers |
| `amdgpu/clearstate_gfx11.h` | Default context register state |
| `amdgpu/nvd.h`, `soc15d.h` | PM4 opcodes and KIQ packet fields |
| `include/v11_structs.h` | Queue descriptor (MQD) layouts |
| `include/asic_reg/gc/gc_11_0_0_*.h`, `gc_11_0_3_*.h`, `gc_11_5_0_*.h`, `mmhub/mmhub_3_*`, `oss/osssys_6_*`, `nbio/nbio_4_3_0_*`, `nbio_7_7_0_*`, `nbio_7_11_0_*`, `hdp/hdp_6_0_0_*`, `lsdma/lsdma_6_0_0_*`, `athub/athub_3_0_0_*` | Register indices, fields, reset defaults |
| `amdgpu/amdgpu_doorbell.h` | Doorbell assignment |

Mesa (commit 3a97c266, 27.0.0-devel), under `src/amd/`:

| File | Used for |
|---|---|
| `registers/gfx11.json`, `gfx115.json`, `gfx11-rsrc.json` | Render-state register database (the Registers companion) |
| `packets/cp_pm4_table_data_gfx11.json`, `common/pm4_it_opcodes_gfx11.h` | PM4 packet database (the Commands companion) |
| `common/amd_family.h`, `amd_family.c`, `addrlib/src/amdgpu_asic_addr.h` | Chip names, revision ranges, levels |
| `common/ac_gpu_info.c` | Per-chip limits, feature flags, bug flags, ring sizes |
| `common/ac_cmdbuf.c`, `ac_cmdbuf_cp.c` | Preamble state, attribute ring programming |
| `common/ac_surface.c`, `include/drm-uapi/drm_fourcc.h` | Swizzle modes, DCC settings, format modifiers |

Further Linux files read for the gap pass (same commit): `amdkfd/kfd_device.c` (compute target versions), `display/amdgpu_dm/amdgpu_dm.c`,
`display/dc/core/dc_resource.c`, `display/include/dal_asic_id.h` (display family and DCN selection), `amdgpu/imu_v12_0.c` (RLC RAM
steering encoding of the next generation), `amdgpu/gfx_v10_0.c` (TCP harvest on GFX10), `amdgpu/nbio_v6_3_2.c`, `amdgpu/nbif_v7_10.c`
(other users of the S2A doorbell entries), `amdgpu/amdgpu_ucode.c` (kicker device list), `amdgpu/psp_v13_0.c` and the kicker
firmware names in `gfx_v11_0.c` / `imu_v11_0.c`, `display/amdgpu_dm/amdgpu_dm_dmub.c` (DCN 4.2.1 = DMUB "4.2B"), the NBIO 7.7 / 7.11 /
7.11.5 and NBIF 6.3.1 / 7.10 register headers.

Sources outside Mesa and Linux (they may disagree with mainline; where they are used the text says so):

| Source | Used for |
|---|---|
| libdrm (`gitlab.freedesktop.org/mesa/drm`, commit 92e145ce, 2026-11-03), `data/amdgpu.ids` | Product names per PCI device and revision ([Navi3x.PciIds.md](Navi3x.PciIds.md)) |
| PCI ID Repository, `pci.ids` version 2025.06.09 | Chip names per PCI device id (Navi 31/32/33, Phoenix1 to Phoenix4, Strix, Strix Halo, Krackan) |
| LLVM, "User Guide for AMDGPU Backend" (`llvm.org/docs/AMDGPUUsage.html`), processor table | gfx1154 and the `gfx11-generic` membership |
| PCI ID Repository online database (`pci-ids.ucw.cz`, entries 1002:1900, 1901, 1902, 7449, 744B, read 2026-12-21) | Newer chip names than the 2025.06.09 file: HawkPoint1/2, Krackan2, and Navi 31 for 0x7449 / 0x744B |
| Linux commit history (GitHub mirror `torvalds/linux`) of `amdgpu/soc21.c`, `amdgpu/nbio_v7_11_5.c`, `amdgpu/jpeg_v5_3_0.c`, and commit ea3fdd1e ("Disable JDPG on VCN5_3") | Which NBIO and VCN versions were added together with which GC version (commit dates) |

## 3. Hardware overview

```
        PCIe / internal bus
              |
            NBIO  ---- doorbell BAR routing, HDP remap, config strap registers
              |
   +----------+-----------------------------------------------+
   |          |                 |             |               |
  HDP      OSSSYS/IH          MMHUB         GC             DCN / VCN / ...
 (host     (interrupt       (VM for        +-- GFXHUB (VM for GC and SDMA)
  access    ring)            VCN, DCN,     +-- CP: PFP, ME (gfx), MEC (compute), MES (scheduler + KIQ)
  to FB)                     LSDMA...)     +-- RLC (power sequencing, save/restore, safe mode)
                                           +-- IMU (power-up controller, starts RLC)
                                           +-- SDMA0, SDMA1 (copy engines, each with queues)
                                           +-- shader engines (SE) x shader arrays (SA) x WGPs, GE, PA, SC, DB, CB, caches
```

- **Micro engines.** Inside GC the command processor has four engine classes, selected in registers by a "ME id": 0 = gfx (PFP and ME
  firmware, one or two pipes), 1 = compute (MEC firmware, four pipes), 2 is unused here, 3 = MES (two pipes: pipe 0 the scheduler,
  pipe 1 the KIQ).
- **Queues.** Each pipe has hardware queue descriptors (HQD). A queue is a ring buffer in GPU virtual memory plus a doorbell; its
  whole register state is kept in a memory image, the MQD, which the firmware loads into the HQD registers when it maps the queue.

  | Chips | gfx (ME 0) | compute (ME 1) | MES (ME 3) |
  |---|---|---|---|
  | Navi 31, 32, 33 | 1 or 2 pipes x 2 queues (1 pipe with RS64 firmware or TMZ on) | 4 pipes x 4 queues | 2 pipes x 1 queue |
  | APUs (11.0.1, 11.0.4, 11.5.x, 11.7.x) | 1 pipe x 1 queue | 4 pipes x 8 queues | 2 pipes x 1 queue |

  The kernel driver creates 2 gfx rings on the discrete chips only when both pipes exist (otherwise 1), and up to 8 compute rings.
- **Address spaces.** 16 VMIDs per hub. VMID 0 is the kernel's (GART and system aperture); VMIDs 1 to 15 are per-process page tables.
  GC and SDMA translate through GFXHUB, everything else through MMHUB. Virtual addresses are 48 bits.
- **Shader hardware.** Up to 4 shader engines per the register layout, at most 2 shader arrays per engine; the counts and the
  per-array work-group-processor (WGP) masks come from the `gc_info` table of IP discovery and from harvest registers (section 7.6).
  Navi 31, Navi 32 and Strix Halo have 768 physical wave64 VGPRs per SIMD, the others 512.
- **Caches.** TCP (per-WGP L0), GL1, GL2 and, on Navi 31/32 and Strix Halo, a memory-attached last-level cache (MALL, "L3").
  Sizes come from the device info query; Navi 33 firmware reports no MALL, so user space assumes TCP 32 KiB and GL1 256 KiB for it.

## 4. Bus resources

PCI function 0 of the GPU. BAR layout (same as every SOC15-and-later amdgpu device; see [AmdgpuCore.md](AmdgpuCore.md)):

| BAR | Type | Use |
|---|---|---|
| 0 (and 1) | 64-bit prefetchable memory | Framebuffer aperture: CPU window onto video memory. Resizable on discrete chips; the driver tries to grow it to cover all VRAM |
| 2 (and 3) | 64-bit prefetchable memory | Doorbell aperture: one 32-bit slot per doorbell index; 64-bit doorbells take two slots |
| 4 | I/O ports | Legacy VGA I/O, unused |
| 5 | 32-bit memory | Register aperture (MMIO): 32-bit registers, addressed by dword index x 4 |

- **APUs.** Video memory is carved out of system RAM by firmware. When the device is not passed through to a guest the driver does
  not use BAR 0 for it but the physical address `GCMC_VM_FB_OFFSET << 24` (read through MMHUB), length = VRAM size.
- **VRAM size.** `RCC_DEV0_EPF0_RCC_CONFIG_MEMSIZE` (NBIO 4.3) or `RCC_DEV0_EPF0_0_RCC_CONFIG_MEMSIZE` (NBIO 7.7, 7.11) holds the
  size in MiB.
- **Interrupts.** One MSI (or MSI-X) vector; all sources are multiplexed through the IH ring (section 14). Bus mastering must be on.
- **DMA.** The device takes 44-bit bus addresses (set a 44-bit DMA mask). GPU physical ("MC") addresses are 48 bits; page-table
  entries carry bits 47:12 of the physical address.
- **Option ROM / video BIOS.** Read as for other amdgpu devices (ACPI VFCT on APUs, ROM BAR or the SMUIO ROM registers on discrete
  chips; `REGS_ROM_OFFSET_CTRL.ROM_OFFSET` in NBIO 4.3 gives the offset of the image in the flash). See [AtomBios.md](AtomBios.md).
- **Silicon revision** (4 bits, the base of the external revision of 1.1; not the PCI configuration-space revision) is read from
  `RCC_DEV0_EPF0_STRAP0.STRAP_ATI_REV_ID_DEV0_F0` [27:24] (register name and index per NBIO version in 1.1).
  The same register holds the device id [15:0] and the major [19:16] and minor [23:20] revision straps.

### 4.1 Doorbell assignment

Doorbell indices are in units of 64 bits; the 32-bit slot offset used in registers and in the BAR is `index << 1` (byte offset in the
BAR `index * 8`). GFX11 uses this assignment:

| Index (64-bit) | Owner |
|---|---|
| 0x000 | KIQ of the compute engine (legacy, unused when the MES KIQ is on) |
| 0x001, 0x002 | HIQ, DIQ (unused) |
| 0x003 to 0x00A | Compute rings 0 to 7 (kernel queues) |
| 0x00B | MES scheduler ring (pipe 0) |
| 0x00C | MES KIQ ring (pipe 1) |
| 0x00D to 0x08A | User compute queues |
| 0x08B, 0x08C | Gfx rings 0, 1 (kernel queues) |
| 0x08D to 0x0FF | User gfx queues |
| 0x100 | SDMA engine 0 (10 indices per engine: 0x100 to 0x109) |
| 0x10A | SDMA engine 1 |
| 0x178 | IH ring 0 read pointer; 0x179 IH ring 1; 0x17A IH retry CAM |
| 0x188 to 0x18F | VCN instances (pairs) |
| 0x190 | VPE; also the last assigned index |

The range of indices below 0x100 belongs to the CP ("first non-CP" is 0x100). The SDMA doorbell range is 20 slots per engine.
User queues get their doorbells from a separate doorbell page that the kernel allocates per process (section 17).

## 5. Register reference

All registers are 32 bits, little-endian, in BAR 5 at byte address `4 x (segment base + index)`. The segment bases of each block come
from IP discovery; for GC they are 0x1260 (segment 0) and 0xA000 (segment 1) on every chip here, which gives the byte addresses used
by PM4 packets and listed in the companions. The full lists are in [Navi3x.KernelRegisters.md](Navi3x.KernelRegisters.md) (driver
side, with fields) and [Navi3x.Registers.md](Navi3x.Registers.md) (render state). Three GC register headers exist: 11.0.0 (used for
11.0.0/1/2/4), 11.0.3 (Navi 32) and 11.5.0 (GFX11.5 and 11.7); they differ mostly in the indices of the GFXHUB (GCVM and GCMC)
registers, which is why the companion lists those per header. **Always take a GCVM/GCMC index from the table of the chip in hand.**

The registers a driver must understand, by group:

| Group | Registers | Purpose |
|---|---|---|
| Engine select | `GRBM_GFX_CNTL` (seg 1, 0x0900; byte 0x2A400): `PIPEID` [1:0], `MEID` [3:2], `VMID` [7:4], `QUEUEID` [10:8] | Banks the per-pipe, per-queue and per-VMID registers (all `CP_HQD_*`, `CP_MQD_*`, `CP_GFX_HQD_*`, `CP_*_PRGRM_CNTR_START`, `CP_MES_GP*`, `SH_MEM_*`). Hold a lock around select, access, and select back to 0 |
| Shader engine select | `GRBM_GFX_INDEX` (byte 0x30800): `INSTANCE_INDEX` [7:0] ([6:0] on GFX11.5), `SA_INDEX` [15:8], `SE_INDEX` [23:16], `SA_BROADCAST_WRITES` [29], `INSTANCE_BROADCAST_WRITES` [30], `SE_BROADCAST_WRITES` [31] | Banks the per-SE / per-SA registers; reset to 0xE0000000 (all broadcast) after use |
| Status | `GRBM_STATUS`, `GRBM_STATUS2`, `GRBM_STATUS_SE0..3`, `CP_STAT`, `CP_STALLED_STAT1..3`, `CP_CPF_BUSY_STAT`, `CP_CPF_STALLED_STAT1`, `CP_CPF_STATUS`, `CP_CPC_BUSY_STAT`, `CP_CPC_STALLED_STAT1`, `CP_CPC_STATUS`, `SDMA0/1_STATUS_REG`, `GB_ADDR_CONFIG` | Read-only state; this is also the set the kernel lets user space read |
| Reset | `GRBM_SOFT_RESET`, `CP_SOFT_RESET_CNTL`, `CP_VMID_RESET`, `CP_VMID_RESET_STATUS`, `SPI_COMPUTE_QUEUE_RESET`, `CP_GFX_INDEX_MUTEX` | Section 15.4 |
| CP firmware | `CP_ME_CNTL`, `CP_MEC_RS64_CNTL`, `CP_MES_CNTL`, `CP_PFP/ME/MEC/MES_*_IC_BASE_*`, `*_IC_OP_CNTL`, `*_DC_BASE*`, `*_DC_OP_CNTL`, `CP_*_PRGRM_CNTR_START(_HI)`, `CP_PFP/ME_UCODE_ADDR/DATA`, `CP_HYP_*_UCODE_ADDR/DATA` | Section 8 |
| Gfx queue | `CP_RB0_*` (legacy ring 0 registers), `CP_GFX_HQD_*`, `CP_GFX_MQD_*`, `CP_RB_DOORBELL_CONTROL`, `CP_RB_DOORBELL_RANGE_LOWER/UPPER` | Section 10 |
| Compute / MES queue | `CP_HQD_*`, `CP_MQD_*`, `CP_MEC_DOORBELL_RANGE_LOWER/UPPER`, `RLC_CP_SCHEDULERS` | Section 10 |
| Interrupt enables | `CP_INT_CNTL`, `CP_INT_CNTL_RING0/1`, `CP_ME1_PIPE0..3_INT_CNTL` | Section 14 |
| RLC | `RLC_CNTL`, `RLC_SAFE_MODE`, `RLC_SRM_CNTL`, `RLC_CSIB_ADDR_LO/HI`, `RLC_CSIB_LENGTH`, `RLC_CGTT_MGCG_OVERRIDE`, `RLC_CGCG_CGLS_CTRL`, `RLC_CGCG_CGLS_CTRL_3D`, `RLC_PG_CNTL`, `RLC_PG_DELAY_3`, `RLC_RLCS_BOOTLOAD_STATUS`, `RLC_GPM_*`, `RLC_RLCS_FED_STATUS_0..1`, `GOLDEN_TSC_COUNT_LOWER/UPPER` | Sections 7, 8, 15 |
| IMU | `GFX_IMU_I_RAM_ADDR/DATA`, `GFX_IMU_D_RAM_ADDR/DATA`, `GFX_IMU_CORE_CTRL`, `GFX_IMU_GFX_RESET_CTRL`, `GFX_IMU_C2PMSG_*`, `GFX_IMU_SCRATCH_*`, `GFX_IMU_RLC_RAM_INDEX/ADDR_HIGH/ADDR_LOW/DATA`, `GFX_IMU_RLC_BOOTLOADER_ADDR_HI/LO/SIZE` | Section 8 |
| GFXHUB | `GCMC_VM_*`, `GCVM_CONTEXT0..15_*`, `GCVM_L2_*`, `GCVM_INVALIDATE_ENG0..17_*` | Section 9 |
| MMHUB | `MMMC_VM_*`, `MMVM_CONTEXT0..15_*`, `MMVM_L2_*`, `MMVM_INVALIDATE_ENG0..17_*`, `MM_ATC_L2_MISC_CG` | Section 9 |
| SDMA | `SDMA0_*` (instance 1 = same index + 0x600, except the "HYP_DEC" window 0x5880 to 0x589A of segment 1, where instance n is at + 0x20 x n) | Sections 10.7, 13 |
| IH | `IH_RB_*`, `IH_DOORBELL_RPTR*`, `IH_CNTL2`, `IH_CHICKEN`, `IH_STORM_CLIENT_LIST_CNTL`, `IH_INT_FLOOD_CNTL`, `IH_MSI_STORM_CTRL`, `IH_RING1_CLIENT_CFG_*`, `IH_RETRY_INT_CAM_CNTL`, `IH_VMID_0_LUT..`, `IH_VMID_0_LUT_MM..`, `IH_CLK_CTRL` | Section 14 |
| NBIO | `BIF_BX*_REMAP_HDP_*`, `S2A_DOORBELL_ENTRY_n_CTRL` or `GDC0_BIF_*_DOORBELL_RANGE`, `RCC_DEV0_EPF0*_RCC_DOORBELL_APER_EN`, `BIF_BX_PF*_DOORBELL_SELFRING_GPA_APER_*`, `BIF_BX*_INTERRUPT_CNTL(2)`, `BIF_BX_PF*_GPU_HDP_FLUSH_REQ/DONE`, `BIF_BX_PF*_RSMU_INDEX/DATA`, `CPM_CONTROL`, `PCIE_CNTL2` | Sections 6, 7, 15 |
| Render state | context (0x28000 to 0x2FFFF), SH (0xB000 to 0xBFFF), user-config (0x30000 to 0x3FFFF) | Section 11 |

Reset defaults the queue descriptors are built from (GC 11.0.0 header): `CP_GFX_MQD_CONTROL` 0x00000100, `CP_GFX_HQD_QUANTUM`
0x00000A01, `CP_GFX_HQD_CNTL` 0x00A00000, `CP_GFX_HQD_VMID` 0, `CP_GFX_HQD_RPTR` 0, `CP_RB_DOORBELL_CONTROL` 0, `CP_HQD_EOP_CONTROL`
0x00000006, `CP_MQD_CONTROL` 0x00000100, `CP_HQD_PQ_CONTROL` 0x00308509, `CP_HQD_PQ_DOORBELL_CONTROL` 0, `CP_HQD_PQ_RPTR` 0,
`CP_HQD_PERSISTENT_STATE` 0x0BE05501, `CP_HQD_IB_CONTROL` 0x00300000; `GCVM_L2_CNTL3` 0x80120007 (11.0.0 header; the 11.0.3 and
11.5.0 code uses 0x80100007), `GCVM_L2_CNTL4` 0x000000C1, `GCVM_L2_CNTL5` 0x00003FE0, and the same three values (0x80100007,
0xC1, 0x3FE0) for the MMVM registers; `CP_HQD_IQ_TIMER` 0, `CP_HQD_QUANTUM` 0.

Registers that are not in the 11.0.0 header and are used at fixed indices: `CGTT_WD_CLK_CTRL` (seg 1, 0x5086),
`RLC_RLCS_BOOTLOAD_STATUS` of the APUs (seg 1, 0x4E7E, instead of 0x4E82), `PC_CONFIG_CNTL_1` (seg 1, 0x194D),
`GOLDEN_TSC_COUNT_UPPER` / `LOWER` on chips with SMU 15.0.0 (seg 1, 0x0030 / 0x0031), `HDP_CLK_CNTL` of HDP 6.1.0 (seg 0, 0x00D5).

## 6. Access patterns

- **Direct MMIO.** Read or write the 32-bit word at `BAR5 + 4 x dword index`. Indices beyond the mapped length of BAR 5 (and the
  SMN space) go through an index/data pair in NBIO: write the byte address to the index register, read it back, then read or write
  the data register, all under one lock. The pair depends on the NBIO version: 4.3 `BIF_BX_PF0_RSMU_INDEX` / `_DATA`; 7.7
  `BIF_BX0_PCIE_INDEX2` / `_DATA2`; 7.11.0 to 7.11.3 `BIF_BX1_PCIE_INDEX2` / `_DATA2`; 7.11.4 `BIF_BX0_PCIE_INDEX` / `_DATA`; 7.11.5
  `BIF_BX_PF1_RSMU_INDEX` / `_DATA`. On 7.7 and 7.11 the RSMU pair (`BIF_BX_PF0_RSMU_*`, `BIF_BX_PF1_RSMU_*` on 7.11) is the separate
  "PCIe port" indirect space used for the `GDC0_BIF_*_DOORBELL_RANGE` registers.
- **Banked registers.** Write `GRBM_GFX_CNTL` with (ME, pipe, queue, VMID), access, then write 0 back. `GRBM_GFX_INDEX` likewise for
  SE/SA/instance.
- **DIDT** registers: write the register number to `DIDT_IND_INDEX`, access `DIDT_IND_DATA`.
- **SMC, PCIE port, UVD context** indirect spaces are as in [AmdgpuCore.md](AmdgpuCore.md).
- **Register access while GFX may be powered down.** GC registers must not be touched while the RLC has GFX power-gated ("GFXOFF").
  Either hold GFXOFF disabled (an SMU message, see [FirmwarePspSmu.md](FirmwarePspSmu.md)) or, for clock-gating-sensitive registers,
  enter RLC safe mode first (section 15.2).
- **Register writes through a queue.** Once the MES or a KIQ is up, a register can be written or polled by the firmware in order
  with other work: MES `MISC` frames (`WRITE_REG`, `READ_REG`, `WAIT_REG_MEM`), or `WRITE_DATA` / `WAIT_REG_MEM` packets on a ring.
  TLB invalidation uses this (section 9.5).
- **HDP flush.** CPU writes to video memory through BAR 0 pass through the HDP write cache. Before the GPU reads such data, flush it:
  write any value (the driver writes 0) to the remapped `HDP_MEM_FLUSH_CNTL` register, or emit the flush on a ring: a
  `WAIT_REG_MEM` with operation "write, wait, write" on `GPU_HDP_FLUSH_REQ` / `GPU_HDP_FLUSH_DONE` with the ring's bit as reference
  and mask and a poll interval of 0x20 (gfx rings use bit `CP0 << pipe`, compute rings `CP2 << pipe`, SDMA `SDMA0 << instance`; the
  gfx and compute assignment comes from code shared with older chips, see [AmdgpuCore.md](AmdgpuCore.md)).
  The HDP flush and register-flush controls are remapped into a hole of the register BAR at init (section 7.2) so that user space
  can map one page containing them: `HDP_MEM_FLUSH_CNTL` at remap offset + 0 and `HDP_REG_FLUSH_CNTL` at + 4 (the remap base is
  byte offset 0x7F000 of BAR 5, the last 4 KiB page below 0x80000).
- **Doorbells.** A queue's write pointer is published by writing it to the queue's doorbell slot in BAR 2: 64-bit write for gfx,
  compute, MES and SDMA rings (the value is the write pointer in dwords, for SDMA in bytes: `wptr << 2`), 32-bit write for the IH
  read pointer. The same value must first be stored in the queue's write-pointer shadow in memory (the "wptr poll address"), because
  the firmware reads it from there.
- **Polling.** The standard poll is a 1 microsecond step up to the driver-wide register timeout ("usec timeout" below; its value is
  given in [AmdgpuCore.md](AmdgpuCore.md)); under emulation timeouts are much longer.

## 7. Initialization

"Load type" below is how firmware reaches the engines: **PSP** (the secure processor loads every image; the normal case),
**RLC backdoor auto-load** (the driver places all images in one buffer and the IMU and RLC load them; needs no PSP) or **direct** (the
driver writes each image through registers; development hardware only).

### 7.1 Order of block bring-up

1. Common (soc21): section 7.2.
2. GMC: memory layout, GART table, MMHUB page tables (section 9). GFXHUB registers are programmed later, from the GC step, because GC
   may be powered down until its firmware runs.
3. IH: interrupt rings (section 14).
4. PSP: load the firmware images (PSP load type), see [FirmwarePspSmu.md](FirmwarePspSmu.md).
5. SMU: power management firmware; on discrete chips it must be up before GC firmware is started.
6. Display (DCN).
7. GC: section 7.3.
8. SDMA: section 10.7.
9. VCN, JPEG, VPE, UMSCH where present.
10. MES: sections 7.5 and 10.2. With the MES KIQ enabled, the KIQ pipe of the MES is brought up early, inside the GC step (7.3 step
    15), and the scheduler pipe in the MES step.
11. Late steps: enable the self-ring doorbell aperture (7.2 step 5), clock and power gating (section 15).

### 7.2 Common (soc21) hardware init

1. Program ASPM (discrete chips; skipped when ASPM is off or unsupported). On NBIO 4.3: in `PCIE_LC_CNTL` clear `LC_L1_INACTIVITY`
   and `LC_L0S_INACTIVITY` and set `LC_PMI_TO_L1_DIS`; then the LTR setup: `RCC_EP_DEV0_0_EP_PCIE_TX_LTR_CNTL` = 0x35EB with
   `LTR_PRIV_MSG_DIS_IN_PM_NON_D0` and `LTR_PRIV_RST_LTR_IN_DL_DOWN` cleared, clear `RCC_BIF_STRAP2.STRAP_LTR_IN_ASPML1_DIS`, set or
   clear `BIF_CFG_DEV0_EPF0_DEVICE_CNTL2.LTR_EN` to match the bridge. The full NBIO 4.3 ASPM sequence (used only when the PCIe IP
   is 7.4.0 or 7.6.0) is in section 15.5.
2. NBIO register init. NBIO 4.3.0, 7.11.4 and 7.11.5: clear `RCC_DEV0_EPF2_STRAP2.STRAP_NO_SOFT_RESET_DEV0_F2` (nothing else).
   NBIO 7.7 and 7.11.0 to 7.11.3: in `BIF0_PCIE_MST_CTRL_3` (7.7) or `BIF_BIF256_CI256_RC3X4_USB4_PCIE_MST_CTRL_3` (7.11) set
   `CI_SWUS_MAX_READ_REQUEST_SIZE_MODE` = 1 and `CI_SWUS_MAX_READ_REQUEST_SIZE_PRIV` = 1; on NBIO 7.7.0 and 7.11.0 to 7.11.3 also
   clear bit 23 of `RCC_DEV0_EPF5_STRAP4` (7.7.1 does not). The driver does
   not write `BIF_BX0_BIF_FB_EN` (`BIF_BX1_BIF_FB_EN` on NBIO 7.11 / 7.11.5) at init: the firmware leaves `FB_READ_EN` [0] and
   `FB_WRITE_EN` [1] set. The one exception: on APUs with SMU 15.0.0 the SMU clears the register when it is told to prepare for
   unload (`PrepareMp1ForUnload`, at suspend or driver unload outside s0ix), so the driver sets both bits again right after that
   message.
3. Remap the HDP flush registers into the user-mappable hole: `BIF_BX0_REMAP_HDP_MEM_FLUSH_CNTL` = remap base + 0,
   `BIF_BX0_REMAP_HDP_REG_FLUSH_CNTL` = remap base + 4, where the remap base is byte offset 0x7F000.
4. Enable the doorbell aperture: set `RCC_DEV0_EPF0_RCC_DOORBELL_APER_EN.BIF_DOORBELL_APER_EN` (`RCC_DEV0_EPF0_0_...` on NBIO 7.x).
5. Late: enable the self-ring doorbell aperture so that the GPU itself can ring doorbells: write the doorbell BAR's bus address to
   `BIF_BX_PF0_DOORBELL_SELFRING_GPA_APER_BASE_LOW` / `_HIGH`, then `..._GPA_APER_CNTL` with `DOORBELL_SELFRING_GPA_APER_EN` = 1,
   `..._MODE` = 1, `..._SIZE` = 0 (`BIF_BX_PF1_...` on NBIO 7.11).
6. Whether a reset is needed before init (discrete chips only): if `MP0_SMN_C2PMSG_81` reads non-zero, the PSP boot loader has run
   and left the chip in a state that needs a full reset first. On resume from S3, read it twice 100 ms apart and reset if it changed.

### 7.3 GC hardware init

1. **RLC backdoor auto-load only:** write the IMU RLC RAM table (section 8.5), then build the auto-load buffer and start the IMU
   (section 8.4).
2. **Direct load only** (and only when power management is on): load the IMU firmware through registers, set up and start the IMU
   (section 8.3), then set `GPA_OVERRIDE` in `CPC_PSP_DEBUG` and `CPG_PSP_DEBUG` so the CP takes GPU virtual addresses.
3. **PSP and backdoor auto-load:** wait until `CP_STAT` reads 0 and `RLC_RLCS_BOOTLOAD_STATUS.BOOTLOAD_COMPLETE` (bit 31) is 1,
   polling every microsecond up to the usec timeout. APUs (11.0.1, 11.0.4, 11.5.x, 11.7.x) have this register at segment 1 index
   0x4E7E, the discrete chips at 0x4E82. For backdoor auto-load then point each CP engine's instruction cache at its image inside
   the auto-load buffer (section 8.6).
4. GC is now powered. Read `GB_ADDR_CONFIG` and decode: `NUM_PIPES` -> pipes = 1 << value; `NUM_PKRS` -> packers = 1 << value;
   `MAX_COMPRESSED_FRAGS` -> 1 << value; `NUM_RB_PER_SE` -> 1 << value; `NUM_SHADER_ENGINES` -> 1 << value; `PIPE_INTERLEAVE_SIZE` ->
   1 << (8 + value) bytes. Fixed configuration values: 8 hardware contexts, `sc_prim_fifo_size_frontend` 0x20,
   `sc_prim_fifo_size_backend` 0x100, `sc_hiz_tile_fifo_size` 0 (discrete) or 0x80 (APU), `sc_earlyz_tile_fifo_size` 0x4C0 (discrete)
   or 0x300 (APU).
5. **PSP load with RS64 CP firmware:** set the program counters and pulse the resets (section 8.7).
6. Enable the GFXHUB (section 9.4), including fault defaults.
7. Apply the golden register settings (section 16.1).
8. Direct load, or backdoor auto-load with power management on: load the SMU firmware now.
9. Constants:
   1. `GRBM_CNTL.READ_TIMEOUT` = 0xFF.
   2. Compute the render-backend, shader-array and WGP masks (section 7.6).
   3. Read `TA_CNTL2.TRUNCATE_COORD_MODE` and keep it (user space asks for it).
   4. `DB_RING_CONTROL.COUNTER_CONTROL` = 0 when there are two gfx pipes, 1 when there is one.
   5. For every VMID 0 to 15: select it in `GRBM_GFX_CNTL`, write `SH_MEM_CONFIG` = `ADDRESS_MODE` 64-bit | `ALIGNMENT_MODE`
      unaligned | `INITIAL_INST_PREFETCH` 3; for VMIDs other than 0 write `SH_MEM_BASES` with `PRIVATE_BASE` = 0x1000 and
      `SHARED_BASE` = 0x2000 (the top 16 bits of the private aperture 0x1000000000000000 and the shared aperture
      0x2000000000000000, each 4 GiB long). Select VMID 0 again.
   6. For the compute (KFD) VMIDs (8 to 15): select each, write `SH_MEM_CONFIG` as above and `SH_MEM_BASES` = `SHARED_BASE` [31:16]
      = 1, `PRIVATE_BASE` [15:0] = 2 (0x00010002), and set `SPI_GDBG_PER_VMID_CNTL.TRAP_EN` = 1. Select VMID 0 again.
   7. Zero the per-VMID GDS registers for VMIDs 1 to 15: `GDS_VMID0_BASE` + 2 x vmid, `GDS_VMID0_SIZE` + 2 x vmid,
      `GDS_GWS_VMID0` + vmid, `GDS_OA_VMID0` + vmid (dword register indices). VMID 0 keeps its access for firmware save/restore.
   8. Read the L2 channel (TCC) harvest: mask = `CGTS_TCC_DISABLE` | `CGTS_USER_TCC_DISABLE`, then `TCC_DISABLE` field | (`HI_TCC_DISABLE`
      field << 16). `PA_SC_TILE_STEERING_OVERRIDE` is 0 on every chip.
10. Not PSP: choose the CP firmware architecture (F32 or RS64) in the hardware to match the files (section 8.7).
11. `S2A_DOORBELL_ENTRY_0_CTRL` = 0x30000007 and `S2A_DOORBELL_ENTRY_3_CTRL` = 0x3000000D (NBIO 4.3 only): route the CP doorbells.
12. RLC resume (section 7.4).
13. TCP harvest: the reference driver does nothing here on GFX11 (section 16.2).
14. CP resume:
    1. Discrete chips: disable the GUI-idle interrupt (`CP_INT_CNTL_RING0`: `CNTX_BUSY_INT_ENABLE`, `CNTX_EMPTY_INT_ENABLE`,
       `CMP_BUSY_INT_ENABLE`, `GFX_IDLE_INT_ENABLE` = 0).
    2. Direct load: load PFP, ME and MEC firmware through registers (section 8.8).
    3. Program the CP doorbell ranges: `CP_RB_DOORBELL_RANGE_LOWER` = (gfx ring 0 doorbell index x 2) << 2,
       `CP_RB_DOORBELL_RANGE_UPPER` = (last gfx user-queue doorbell index x 2) << 2, i.e. 0x08B and 0x0FF;
       `CP_MEC_DOORBELL_RANGE_LOWER` = (KIQ doorbell index x 2) << 2, `CP_MEC_DOORBELL_RANGE_UPPER` = (last compute user-queue
       doorbell index x 2) << 2, i.e. 0x000 and 0x08A.
    4. Un-halt the compute and gfx engines (F32: clear `CP_ME_CNTL.PFP_HALT` and `ME_HALT`, and `CP_MEC_CNTL` halt bits; RS64: see
       section 8.7).
    5. Bring up the KIQ: with the MES KIQ, start MES pipe 1 (section 7.5); otherwise program the legacy KIQ on compute ME 1.
    6. Map the kernel compute queues and the kernel gfx queues (section 10.3).
    7. Test each ring (section 10.6).
15. If the IMU firmware version is not yet known, read it from `GFX_IMU_SCRATCH_0`.
16. Enable the privileged-register, privileged-instruction and bad-opcode interrupts, and the end-of-pipe interrupts used by user
    queues (section 14).

### 7.4 RLC resume

- **PSP load:** the RLC is already running. Publish the clear-state buffer: `RLC_CSIB_ADDR_HI` = address >> 32, `RLC_CSIB_ADDR_LO` =
  address & 0xFFFFFFFC, `RLC_CSIB_LENGTH` = size in bytes (contents: section 11.2). Then enable the save/restore machine:
  `RLC_SRM_CNTL` |= `SRM_ENABLE` | `AUTO_INCR_ADDR`.
- **Other load types:**
  1. Stop the RLC: `RLC_CNTL.RLC_ENABLE_F32` = 0; disable the GUI-idle interrupt; wait for the RLC serdes to go idle.
  2. `RLC_CGCG_CGLS_CTRL` = 0 (coarse clock gating off). `RLC_PG_CNTL` = 0 (power gating off).
  3. Direct load: write the RLC images through registers (section 8.8).
  4. Publish the clear-state buffer as above.
  5. Start: (if GFXOFF is not wanted, turn off the SMU handshake in `RLC_PG_CNTL`); `RLC_CNTL.RLC_ENABLE_F32` = 1; wait 50
     microseconds.
- An RLC reset is `GRBM_SOFT_RESET.SOFT_RESET_RLC` = 1, wait 50 microseconds, = 0, wait 50 microseconds.

### 7.5 MES hardware init

For each MES pipe (KIQ pipe 1 first when the MES KIQ is used, scheduler pipe 0 in the MES step):

1. Direct load only: halt (step "disable" below), load the instruction and data images (section 8.8), then enable.
2. **Enable:**
   1. Optional event log: `CP_MES_MSCRATCH_LO/HI` = address of the log buffer + log buffer size.
   2. `CP_MES_CNTL`: read, set `MES_PIPE0_RESET` (bit 16) and, with the KIQ, `MES_PIPE1_RESET` (bit 17), write.
   3. For each pipe in use: select (ME 3, pipe) in `GRBM_GFX_CNTL`; `CP_MES_PRGRM_CNTR_START` = low 32 bits of (start address >> 2),
      `CP_MES_PRGRM_CNTR_START_HI` = high 32 bits. The start address is `mes_uc_start_addr_hi:lo` of that pipe's firmware header.
      Select 0.
   4. `CP_MES_CNTL` = `MES_PIPE0_ACTIVE` (bit 26) | (`MES_PIPE1_ACTIVE` (bit 27) with the KIQ); this also clears the resets.
   5. Wait 500 microseconds (100 ms under emulation).
   **Disable:** `CP_MES_CNTL`: clear both `ACTIVE` bits, set `MES_INVALIDATE_ICACHE` (bit 4), both `RESET` bits and `MES_HALT`
   (bit 30).
3. Start the pipe's own queue. Each MES pipe has one compute-style queue (ME 3, pipe p, queue 0) with a small ring (the kernel
   asks for a ring size of 1024 with alignment mask 1, so frames are never padded), an EOP buffer of 2048 bytes and a 64-bit
   doorbell (0x00B for pipe 0, 0x00C for pipe 1). Build its MQD (a `v11_compute_mqd`, section 10.3 with these differences:
   `cp_hqd_pq_control` also sets `NO_UPDATE_RPTR`; `RPTR_BLOCK_SIZE` [13:8] ends up 0: the reference driver passes the pre-shifted
   value 0x9 << 8 to its field macro, which shifts again and masks, so the field is written as 0 (the kernel compute queues use 9);
   `cp_hqd_active` = 1; `cp_hqd_ib_control`, `cp_hqd_iq_timer`, `cp_hqd_quantum` = their reset defaults), then:
   - The KIQ pipe, or the scheduler pipe when no KIQ exists yet: program the HQD registers directly. Select (ME 3, pipe, queue 0);
     `CP_HQD_VMID.VMID` = 0; clear `CP_HQD_PQ_DOORBELL_CONTROL.DOORBELL_EN`; `CP_MQD_BASE_ADDR` / `_HI` from the MQD;
     `CP_MQD_CONTROL` = 0; `CP_HQD_PQ_BASE` / `_HI`; `CP_HQD_PQ_RPTR_REPORT_ADDR` / `_HI`; `CP_HQD_PQ_CONTROL`;
     `CP_HQD_PQ_WPTR_POLL_ADDR` / `_HI`; `CP_HQD_PQ_DOORBELL_CONTROL`; `CP_HQD_PERSISTENT_STATE`; `CP_HQD_ACTIVE` = 1; select 0.
   - The scheduler pipe when the KIQ is up: map it with a KIQ `MAP_QUEUES` packet (ME 2, engine select 5; section 10.4).
4. KIQ pipe only: set `RLC_CP_SCHEDULERS.scheduler1` (bits 15:8) to `(me << 5) | (pipe << 3) | queue` with bit 7 set (the "enable"
   bit of the byte), i.e. the byte 0x80 | (3 << 5) | (1 << 3) | 0. (The legacy compute KIQ uses `scheduler0`, bits 7:0, the same way.)
5. Scheduler pipe: send `SET_HW_RESOURCES`, then `SET_HW_RESOURCES_1` if the firmware is new enough, then `QUERY_MES_STATUS`
   (section 10.2). After that, map the kernel queues through the MES (section 10.3) when they were not mapped by the KIQ.
6. Read back the version: with (ME 3, pipe) selected, `CP_MES_GP3_LO` holds the version word: bits 11:0 firmware version, bits 23:12
   API version, bits 31:24 feature version.

### 7.6 Render backend, shader array and WGP masks

- **Render backends.** Read `CC_RB_BACKEND_DISABLE` and `GC_USER_RB_BACKEND_DISABLE`; the disabled mask is the OR of their
  `BACKEND_DISABLE` fields. The full mask has `max_backends_per_se x max_shader_engines` bits; active = full AND NOT disabled. Store
  the active mask and its population count.
- **Shader arrays.** Read `CC_GC_SA_UNIT_DISABLE` and `GC_USER_SA_UNIT_DISABLE` (`SA_DISABLE` fields), OR them; the active
  shader-array mask is the complement within `max_sh_per_se x max_shader_engines` bits. A shader engine whose arrays are all disabled
  has no render backends: clear its backends from the active backend mask (2 backends per shader array).
- **WGPs.** Read `CC_GC_SHADER_ARRAY_CONFIG` and `GC_USER_SHADER_ARRAY_CONFIG` with each (SE, SA) selected through
  `GRBM_GFX_INDEX`; the disabled-WGP mask is the OR of their `DISABLE_WGPS` fields (the field layout is in the companion); a WGP
  holds 2 compute units. The CU bitmap reported to user space is indexed `[se % 4][(se / 4) * 2 + sa]`.
- **TCC / caches.** Cache sizes, the number of GL2 blocks and the MALL size come from the IP discovery `gc_info` table; Strix Halo
  (11.5.1) doubles the reported MALL size.

## 8. Firmware

### 8.1 Files

All in the `amdgpu/` firmware directory. `<gc>` is `gc_<major>_<minor>_<revision>` of the GC version, `<sdma>` likewise for SDMA.

| File | Engine | Notes |
|---|---|---|
| `<gc>_pfp.bin`, `<gc>_me.bin`, `<gc>_mec.bin` | CP gfx front end, gfx micro engine, compute micro engine | RS64 format when the PFP file's header version is 2.0, else F32 (1.0) |
| `<gc>_rlc.bin` | RLC | Navi 31 with PCI revision 0xCE (device 0x744C, the RX 7900 GRE per libdrm `amdgpu.ids`) uses `gc_11_0_0_rlc_1.bin`; "kicker" boards use `gc_11_0_0_rlc_kicker.bin` |
| `<gc>_imu.bin` | IMU | `gc_11_0_0_imu_kicker.bin` on kicker boards. Optional on APUs with PSP load: there the IMU image is part of the system firmware |
| `<gc>_mes_2.bin` | MES scheduler pipe | falls back to `<gc>_mes.bin` if absent |
| `<gc>_mes1.bin` | MES KIQ pipe | |
| `gc_11_0_0_toc.bin` | table of contents for RLC backdoor auto-load | Navi 31 only in the firmware list |
| `<sdma>.bin` | SDMA | e.g. `sdma_6_0_0.bin`; one image for all instances |
| GC 11.7.x and SDMA 6.1.4 | | also `_l` and `_p` suffixed variants of each file; selection rule below the table |
| PSP, SMU, DMCUB, VCN, VPE files | | see [FirmwarePspSmu.md](FirmwarePspSmu.md), [DisplayCore.md](DisplayCore.md), [VideoCodecs.md](VideoCodecs.md) |

**Firmware variant suffix (`_l`, `_p`).** On parts whose PSP is MP0 15.0.0 or 15.0.9 (the GC 11.7 APUs; not on an SR-IOV
virtual function, and only with PSP firmware loading) the driver reads `MPASP_SMN_C2PMSG_63` (MP0 segment 0, dword index 0x007F)
once, after the IP register bases are known and before any firmware is requested:

| `C2PMSG_63` | Meaning | File name used |
|---|---|---|
| 0xFFFFFFFF | register not readable | default names (no suffix) |
| bit 6 = 0, bit 28 = 0 | default signing, production part | default names |
| bit 6 = 1, bit 28 = 0 | alternative signing | `<name>_l.bin` |
| bit 6 = 0, bit 28 = 1 | preproduction part | `<name>_p.bin` |
| both set | unknown combination | no firmware is loaded: every request fails (`-EINVAL`) |

The suffix replaces the `.bin` ending of every firmware file the driver requests on that device (GC, RLC, IMU, MES, SDMA and the
other IP blocks alike), so all images of one device come from the same signing variant. Source: `psp_v15_0.c`, `amdgpu_psp.c`
(`amdgpu_psp_init_fw_variant`), `amdgpu_ucode.c` (`amdgpu_ucode_request`).

### 8.2 File formats

Every file starts with the common header (little-endian):

| Offset | Size | Field |
|---|---|---|
| 0x00 | 4 | size_bytes: whole file |
| 0x04 | 4 | header_size_bytes |
| 0x08 | 2 | header_version_major |
| 0x0A | 2 | header_version_minor |
| 0x0C | 2 | ip_version_major |
| 0x0E | 2 | ip_version_minor |
| 0x10 | 4 | ucode_version |
| 0x14 | 4 | ucode_size_bytes |
| 0x18 | 4 | ucode_array_offset_bytes: payload offset from the start of the file |
| 0x1C | 4 | crc32 of the payload |

Extensions, each a list of 32-bit fields following the common header at offset 0x20:

| Header | Fields after the common header, in order |
|---|---|
| gfx v1.0 (F32 PFP/ME/MEC) | ucode_feature_version, jt_offset, jt_size (in dwords; the jump table is inside the image) |
| gfx v2.0 (RS64 PFP/ME/MEC) | ucode_feature_version, ucode_size_bytes, ucode_offset_bytes, data_size_bytes, data_offset_bytes, ucode_start_addr_lo, ucode_start_addr_hi |
| mes v1.0 | mes_ucode_version, mes_ucode_size_bytes, mes_ucode_offset_bytes, mes_ucode_data_version, mes_ucode_data_size_bytes, mes_ucode_data_offset_bytes, mes_uc_start_addr_lo, mes_uc_start_addr_hi, mes_data_start_addr_lo, mes_data_start_addr_hi |
| imu v1.0 | imu_iram_ucode_size_bytes, imu_iram_ucode_offset_bytes, imu_dram_ucode_size_bytes, imu_dram_ucode_offset_bytes |
| sdma v2.0 | ucode_feature_version, ctx_ucode_size_bytes, ctx_jt_offset, ctx_jt_size, ctl_ucode_offset, ctl_ucode_size_bytes, ctl_jt_offset, ctl_jt_size |
| rlc v2.0 / v2.1 | as on earlier chips ([Navi1x.md](Navi1x.md)): save/restore lists and the three save-restore list images |
| rlc v2.2 (adds to v2.1) | rlc_iram_ucode_size_bytes, rlc_iram_ucode_offset_bytes, rlc_dram_ucode_size_bytes, rlc_dram_ucode_offset_bytes |
| rlc v2.3 (adds to v2.2) | rlcp_ucode_version, rlcp_ucode_feature_version, rlcp_ucode_size_bytes, rlcp_ucode_offset_bytes, rlcv_ucode_version, rlcv_ucode_feature_version, rlcv_ucode_size_bytes, rlcv_ucode_offset_bytes |
| rlc v2.4 (adds to v2.3) | global_tap_delays size, offset; se0_tap_delays size, offset; se1 size, offset; se2 size, offset; se3 size, offset |

The kernel takes the MES firmware version number from the 32-bit word at byte offset 0x100 + 24 x 4 = 0x160 of the file (the
header area is treated as 256 bytes long), masked with 0xFFF; the authoritative value is `CP_MES_GP3_LO` at run time. The SDMA
firmware version is `ucode_version` of the common header.

### 8.3 IMU

- **Load through registers** (direct load, and backdoor auto-load): `GFX_IMU_I_RAM_ADDR` = 0; write the IRAM image (payload start,
  `imu_iram_ucode_size_bytes / 4` dwords) one dword at a time to `GFX_IMU_I_RAM_DATA`; `GFX_IMU_I_RAM_ADDR` = IMU firmware version.
  Then `GFX_IMU_D_RAM_ADDR` = 0; write the DRAM image (it follows the IRAM image in the file) to `GFX_IMU_D_RAM_DATA`;
  `GFX_IMU_D_RAM_ADDR` = IMU firmware version.
- **Set up:** `GFX_IMU_C2PMSG_ACCESS_CTRL0` = 0x00FFFFFF, `GFX_IMU_C2PMSG_ACCESS_CTRL1` = 0x0000FFFF. In debug mode only:
  `GFX_IMU_C2PMSG_16` |= 1 and `GFX_IMU_SCRATCH_10` |= 0x10007 (turns off four IMU features: RTAVFS, SMS repair, DFLL BTC, ClkB).
- **Start:** clear bit 0 (`CRESET`) of `GFX_IMU_CORE_CTRL`. On APUs then send the SMU message that lets the IMU power GFX up (see
  [FirmwarePspSmu.md](FirmwarePspSmu.md)). Poll `GFX_IMU_GFX_RESET_CTRL` every microsecond until its low five bits read 0x1F
  (`HARD_RESETB`, `EA_RESETB`, `UTCL2_RESETB`, `SDMA_RESETB`, `GRBM_RESETB` all released); time out after the usec timeout.
- With PSP load on APUs the IMU image comes from system firmware; a fixed size of 66304 bytes is assumed for IRAM and DRAM when the
  file is absent.

### 8.4 RLC backdoor auto-load

1. Allocate one buffer in video memory, 64 KiB aligned. Its size is the sum of the sizes of all table-of-contents entries, or, if
   that is smaller than the last entry's offset, the last entry's offset plus its size.
2. Parse the TOC image: a list of entries, each (firmware id, offset in dwords, size in dwords); convert offset and size to bytes
   (x 4). The ids used ("SOC21 firmware ids") name: RLC_G_UCODE, RLC_TOC, RLCG_SCRATCH, RLC_SRM_ARAM, RLC_P_UCODE, RLC_V_UCODE,
   RLX6_UCODE, RLX6_UCODE_CORE1, RLX6_DRAM_BOOT, RLX6_DRAM_BOOT_CORE1, SDMA_UCODE_TH0, SDMA_UCODE_TH1, CP_PFP, CP_ME, CP_MEC,
   RS64_MES_P0, RS64_MES_P1 and their stacks, RS64_ME, RS64_ME_P0_STACK, RS64_ME_P1_STACK, RS64_PFP, RS64_PFP_P0_STACK,
   RS64_PFP_P1_STACK, RS64_MEC, RS64_MEC_P0_STACK to
   P3_STACK, and the save/restore scratch areas. Numeric ids: 1 RLC_G_UCODE, 2 RLC_TOC, 3 RLCG_SCRATCH, 4 RLC_SRM_ARAM,
   5 RLC_P_UCODE, 6 RLC_V_UCODE, 7 RLX6_UCODE, 8 RLX6_UCODE_CORE1, 9 RLX6_DRAM_BOOT, 10 RLX6_DRAM_BOOT_CORE1, 11 SDMA_UCODE_TH0,
   12 SDMA_UCODE_TH1, 13 CP_PFP, 14 CP_ME, 15 CP_MEC, 16 RS64_MES_P0, 17 RS64_MES_P1, 18 RS64_PFP, 19 RS64_ME, 20 RS64_MEC,
   21 RS64_MES_P0_STACK, 22 RS64_MES_P1_STACK, 23 RS64_PFP_P0_STACK, 24 RS64_PFP_P1_STACK, 25 RS64_ME_P0_STACK, 26 RS64_ME_P1_STACK,
   27 to 30 RS64_MEC_P0..P3_STACK, 31 RLC_SRM_DRAM_SR, 32 RLCG_SCRATCH_SR, 33 RLCP_SCRATCH_SR, 34 RLCV_SCRATCH_SR, 35 RLX6_DRAM_SR,
   36 RLX6_DRAM_SR_CORE1; 37 is the count.
3. Copy each image to its offset: SDMA (context thread to TH0, control thread to TH1), PFP/ME/MEC (F32: whole image; RS64:
   instruction image to the engine's entry and the data image once per pipe stack entry), MES (instruction and data for both pipes),
   the RLC G image, and the TOC itself. Record the copied ids in a two-word bitmap. Zero-fill the remainder of each entry.
4. `GFX_IMU_RLC_BOOTLOADER_ADDR_HI` / `_LO` = GPU address of the RLC_G entry; `GFX_IMU_RLC_BOOTLOADER_SIZE` = its size.
5. Load, set up and start the IMU (section 8.3); set `GPA_OVERRIDE` in `CPC_PSP_DEBUG` and `CPG_PSP_DEBUG`.
6. Wait for completion (7.3 step 3).

### 8.5 IMU RLC RAM table

Before the IMU starts (backdoor auto-load, discrete chips only: 11.0.0, 11.0.2, 11.0.3), the driver hands the IMU a list of register
writes that the RLC replays whenever GFX is powered up:

1. `GFX_IMU_RLC_RAM_INDEX` = 0x2.
2. For each table entry: `GFX_IMU_RLC_RAM_ADDR_HIGH` = 0; `GFX_IMU_RLC_RAM_ADDR_LOW` = (segment base + register index) OR the entry's
   address flags; `GFX_IMU_RLC_RAM_DATA` = value.
3. Terminator: `ADDR_HIGH` = 0, `ADDR_LOW` = 0, `DATA` = 0.
4. Set `GFX_IMU_RLC_RAM_INDEX.RAM_VALID` (bit 31).

The three tables, and the four entries whose values are computed at run time (frame buffer location and AGP window), are in
[Navi3x.GoldenRegisters.md](Navi3x.GoldenRegisters.md) (67 entries for 11.0.0, 65 for 11.0.2, 74 for 11.0.3). The address flags
are 0xE0000000 for almost every entry; on 11.0.0 and 11.0.2 the last four entries (SDMA self-load control, CPC/CPG `PSP_DEBUG`) use
0 (on 11.0.3 they also use 0xE0000000).

**What the address flags are.** The upper bits of the address word steer the replayed write to shader-engine instances, like
`GRBM_GFX_INDEX` does for an MMIO write:

- 0xE0000000 is exactly the three broadcast bits of GFX11 `GRBM_GFX_INDEX`: `SA_BROADCAST_WRITES` [29], `INSTANCE_BROADCAST_WRITES`
  [30], `SE_BROADCAST_WRITES` [31] (its index fields are `INSTANCE_INDEX` [7:0], `SA_INDEX` [15:8], `SE_INDEX` [23:16]). An entry with
  0xE0000000 is written to every SE, SA and instance; an entry with 0 carries no broadcast and goes to SE 0 / SA 0 / instance 0, which
  for the non-instanced registers it is used with (SDMA self-load control, `CPC_PSP_DEBUG`, `CPG_PSP_DEBUG`) is the only copy.
- The GFX12 IMU code of the same driver (`imu_v12_0.c`) makes this explicit for the next generation, with a different bit layout:
  a `GRBM_GFX_INDEX` entry in the table is not written but turns into steering bits for the following entries, SE broadcast [18],
  SA broadcast [19], instance broadcast [20], SE index from bit 21, SA index from bit 25, instance index [4:0] in `ADDR_LOW` and
  instance index bits 5 and up in `ADDR_HIGH`, with 0x001C0000 (all three broadcasts) as the default. GFX12 tables use 0x1C0000
  where GFX11 tables use 0xE0000000.

The GFX11 reading (that the GFX11 RLC RAM uses the `GRBM_GFX_INDEX` bit positions) is derived from these two facts; no source states
it, and it is listed under "Needs a hardware test" in section 19. A driver that copies the tables as given is correct either way.

### 8.6 Instruction caches after auto-load (CP engines)

After the boot-load wait of 7.3 step 3, with backdoor auto-load only, the CP engines are pointed at their images inside the auto-load
buffer in the order ME, PFP, MEC. `addr` = GPU address of the engine's instruction entry (RS64_ME, RS64_PFP, RS64_MEC or CP_ME,
CP_PFP, CP_MEC), `addr2` = its pipe 0 stack entry (RS64_ME_P0_STACK, RS64_PFP_P0_STACK, RS64_MEC_P0_STACK). Every poll below steps
1 microsecond and gives up after 50 ms (a fixed 50000 tries, not the usec timeout); a timeout fails the bring-up. Bit positions are
the same in the ME, PFP and CPC (MEC) variants: `*_IC_OP_CNTL` `INVALIDATE_CACHE` [0], `INVALIDATE_CACHE_COMPLETE` [1],
`PRIME_ICACHE` [4], `ICACHE_PRIMED` [5]; `*_IC_BASE_CNTL` `VMID` [3:0], `ADDRESS_CLAMP` [4], `EXE_DISABLE` [23], `CACHE_POLICY`
[25:24]; `CP_GFX_RS64_DC_OP_CNTL` / `CP_MEC_DC_OP_CNTL` `INVALIDATE_DCACHE` [0], `INVALIDATE_DCACHE_COMPLETE` [1].

**RS64 ME** (the PFP is identical with `CP_PFP_IC_*`, `CP_PFP_PRGRM_CNTR_START*`, `PFP_PIPEn_RESET` and `CP_GFX_RS64_DC_BASE0_*`):

1. `CP_ME_IC_BASE_LO` = low 32 bits of addr, `CP_ME_IC_BASE_HI` = high 32 bits. `CP_ME_IC_BASE_CNTL`: `VMID` = 0, `CACHE_POLICY` = 0,
   `EXE_DISABLE` = 0 (read-modify-write). Writing any IC base register starts an instruction-cache invalidation.
2. Poll `CP_ME_IC_OP_CNTL.INVALIDATE_CACHE_COMPLETE` until 1.
3. Set `CP_ME_IC_OP_CNTL.PRIME_ICACHE`; poll `ICACHE_PRIMED` until 1.
4. For each gfx pipe: select (ME 0, pipe); `CP_ME_PRGRM_CNTR_START` = (start_hi << 30) | (start_lo >> 2), `_HI` = start_hi >> 2
   (section 8.7); set that pipe's `ME_PIPEn_RESET` in `CP_ME_CNTL`, write, clear it, write; `CP_GFX_RS64_DC_BASE1_LO/HI` = addr2.
   Select 0.
5. `CP_GFX_RS64_DC_BASE_CNTL`: `VMID` = 0, `CACHE_POLICY` = 0. Set `CP_GFX_RS64_DC_OP_CNTL.INVALIDATE_DCACHE`; poll
   `INVALIDATE_DCACHE_COMPLETE` until 1. The data cache is not primed (the register has `PRIME_DCACHE` [4] and `DCACHE_PRIMED` [5],
   but the reference driver does not use them).

**RS64 MEC:**

1. `CP_CPC_IC_BASE_CNTL`: `VMID` = 0, `EXE_DISABLE` = 0, `CACHE_POLICY` = 0. `CP_MEC_DC_BASE_CNTL`: `VMID` = 0, `CACHE_POLICY` = 0.
2. For each of the 4 compute pipes: select (ME 1, pipe); `CP_MEC_MDBASE_LO/HI` = addr2; `CP_MEC_RS64_PRGRM_CNTR_START` =
   (start_lo >> 2) | (start_hi << 30), `_HI` = start_hi >> 2; `CP_CPC_IC_BASE_LO/HI` = addr. Select 0.
3. Set `CP_MEC_DC_OP_CNTL.INVALIDATE_DCACHE`; poll `INVALIDATE_DCACHE_COMPLETE`.
4. Set `CP_CPC_IC_OP_CNTL.INVALIDATE_CACHE`; poll `INVALIDATE_CACHE_COMPLETE`. (No priming, and no pipe reset here: the MEC pipes
   are released later by 8.7 / 7.3 step 14.)

**F32 ME, PFP, MEC** (`CP_ME_IC_*`, `CP_PFP_IC_*`, `CP_CPC_IC_*`):

1. Set `INVALIDATE_CACHE` in the `*_IC_OP_CNTL` register; poll `INVALIDATE_CACHE_COMPLETE` until 1.
2. `*_IC_BASE_CNTL`: `VMID` = 0, `CACHE_POLICY` = 0, `EXE_DISABLE` = 0, `ADDRESS_CLAMP` = 1.
3. `*_IC_BASE_LO` = low 32 bits of addr & 0xFFFFF000 (the image must be 4 KiB aligned), `*_IC_BASE_HI` = high 32 bits.

The same F32 sequence is used for a direct load (8.8).

### 8.7 Starting RS64 CP firmware

Hardware selection of the firmware architecture (load types other than PSP), done only when the files are RS64: set
`CP_GFX_CNTL.ENGINE_SEL` = 1 and `CP_MEC_ISA_CNTL.ISA_MODE` = 1 (both reset to the F32 setting); under emulation wait 100 ms.

Program counters and reset pulse (PSP load with RS64, and after a direct load):

1. For pipe 0 and 1: select (ME 0, pipe); `CP_PFP_PRGRM_CNTR_START` = (start_hi << 30) | (start_lo >> 2);
   `CP_PFP_PRGRM_CNTR_START_HI` = start_hi >> 2, with start_hi:lo from the PFP file header. Select 0.
2. `CP_ME_CNTL`: set `PFP_PIPE0_RESET` and `PFP_PIPE1_RESET`, write; clear both, write.
3. Same for the ME with `CP_ME_PRGRM_CNTR_START(_HI)` and `ME_PIPE0_RESET` / `ME_PIPE1_RESET`.
4. For compute pipes 0 to 3: select (ME 1, pipe); `CP_MEC_RS64_PRGRM_CNTR_START` and `_HI` from the MEC header the same way. Select
   0. `CP_MEC_RS64_CNTL`: set `MEC_PIPE0..3_RESET`, write; clear them, write.

Running and halting RS64 engines: gfx: `CP_ME_CNTL` with `PFP_PIPEn_RESET`/`ME_PIPEn_RESET` cleared and `PFP_PIPEn_DISABLE`,
`ME_PIPEn_DISABLE`, `PFP_HALT`, `ME_HALT` cleared to run, set to stop. Compute: `CP_MEC_RS64_CNTL` with `MEC_PIPEn_RESET` cleared,
`MEC_PIPEn_ACTIVE` set and `MEC_HALT` cleared to run; the opposite to stop. After un-halting the gfx engine wait 50 microseconds.

### 8.8 Direct register load

Direct load is a development path; the essentials:

- **RS64 PFP / ME / MEC / MES:** allocate two buffers per engine, 64 KiB aligned, in video memory: instruction image and data
  image; copy the images; invalidate, set bases and prime as in section 8.6. For the MES: `CP_MES_IC_BASE_LO/HI` = instruction
  buffer, `CP_MES_MIBOUND_LO` = 0x1FFFFF, `CP_MES_MDBASE_LO/HI` = data buffer, `CP_MES_MDBOUND_LO` = 0x7FFFF (the data region is
  0x80000 bytes), with (ME 3, pipe) selected; then `CP_MES_IC_OP_CNTL`: `PRIME_ICACHE` = 0, `INVALIDATE_CACHE` = 1, write; then
  `PRIME_ICACHE` = 1, write.
- **F32 PFP / ME / MEC:** copy the whole image (`ucode_size_bytes` from the payload offset) into a page-aligned buffer in system
  (GTT) memory; point the instruction cache at it with the F32 sequence of 8.6; then `CP_HYP_PFP_UCODE_ADDR` = 0, write the
  `jt_size` jump-table dwords (taken from dword `jt_offset` of the image) to `CP_HYP_PFP_UCODE_DATA`, and `CP_HYP_PFP_UCODE_ADDR` =
  firmware version (the ME uses `CP_HYP_ME_UCODE_ADDR/DATA` the same way; the MEC jump table goes through `CP_MEC_ME1_UCODE_ADDR`
  / `_DATA`).
- **RLC:** `RLC_GPM_UCODE_ADDR` = 0x2000 (the load start address), write the image dwords to `RLC_GPM_UCODE_DATA`, then
  `RLC_GPM_UCODE_ADDR` = RLC firmware version. Header v2.2 and later: also the IRAM and DRAM images through `RLC_LX6_IRAM_ADDR/DATA`
  and `RLC_LX6_DRAM_ADDR/DATA`, then enable the LX6 core (`RLC_LX6_CNTL`); v2.3: the RLCP and RLCV images through
  `RLC_PACE_UCODE_ADDR/DATA` and `RLC_GPU_IOV_UCODE_ADDR/DATA`.
- **SDMA:** section 10.7.

## 9. Memory management

The page-table entry format, the multi-level table walk and the VMID allocator are shared with the other amdgpu chips and are
described in [AmdgpuCore.md](AmdgpuCore.md). This section gives the GFX11 parameters and register sequences. "GC hub" registers are
`GCMC_VM_*` / `GCVM_*`; the MMHUB has the same registers named `MMMC_VM_*` / `MMVM_*` and is programmed the same way unless noted.

### 9.1 Parameters

| Item | Value |
|---|---|
| GPU physical ("MC") address width | 48 bits (mask 0x0000FFFFFFFFFFFF) |
| Physical address bits in a PTE | 0x0000FFFFFFFFF000 |
| Bus (DMA) address width | 44 bits |
| GPU virtual address width | 48 bits; 4 table levels (root level index 3), 512 entries (9 bits) per level, 4 KiB pages |
| Default GART size | 512 MiB, placed high in the MC space; table = 8 bytes per 4 KiB page, in video memory |
| GART PTE flags | valid, system, readable, writeable as usual, plus memory type UC (uncached) in the `MTYPE` field at bits 50:48, plus executable |
| VMIDs | 16 per hub; VMID 0 kernel. The kernel gives VMIDs 1 to 7 to its own contexts and 8 to 15 to compute (KFD) when kernel queues are on; all of 1 to 15 are shared with the MES otherwise |
| Private aperture | 0x1000000000000000, 4 GiB |
| Shared aperture | 0x2000000000000000, 4 GiB |
| Retry faults | "no retry" is the default on these chips for translate-further setups (flag set: `AMDGPU_VM_NORETRY_FLAGS_TF`) |
| VM hubs in use | GFXHUB 0 and MMHUB 0 |

### 9.2 Locating video memory

1. VRAM size in MiB from the NBIO memsize register (section 4).
2. Frame buffer base in MC space: `MMMC_VM_FB_LOCATION_BASE.FB_BASE` << 24 (read through the MMHUB; the video BIOS or system
   firmware programmed it). `MMMC_VM_FB_OFFSET` << 24 is the physical address of the start of VRAM (used on APUs and for the
   "VRAM base offset" added when converting an MC address inside VRAM to a physical address for page tables).
3. Place the GART at the top of the MC space; on GC below 11.5.0 an optional "AGP" window can map system memory linearly.
4. Size of the firmware's own scanout buffer, to keep it reserved until the driver takes over the display: if
   `D1VGA_CONTROL.D1VGA_MODE_ENABLE` is set, the VGA allocation size (see [AmdgpuCore.md](AmdgpuCore.md)); otherwise
   `HUBP0_DCSURF_PRI_VIEWPORT_DIMENSION.PRI_VIEWPORT_HEIGHT x HUBPREQ0_DCSURF_SURFACE_PITCH.PITCH x 4` bytes.

### 9.3 MMHUB enable (in the GMC step)

Same sequence as 9.4 on the `MM*` registers, with these differences: no `CP_DEBUG` write; the L2_CNTL3 base value is 0x80100007;
under SR-IOV the hub's "contexts disable" register is written 0. After the sequence, flush the HDP and invalidate VMID 0 (9.5).

### 9.4 GFXHUB enable (in the GC step, once GC is powered)

1. (SR-IOV guest only, GFXHUB 3.0: `GCMC_VM_FB_LOCATION_BASE` = VRAM start >> 24, `GCMC_VM_FB_LOCATION_TOP` = VRAM end >> 24.)
2. GART aperture (context 0): `GCVM_CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32` / `_HI32` = GART table address as a page-directory value
   (physical address | valid flags, see [AmdgpuCore.md](AmdgpuCore.md)); `GCVM_CONTEXT0_PAGE_TABLE_START_ADDR_LO32` = GART start >>
   12, `_HI32` = GART start >> 44; `GCVM_CONTEXT0_PAGE_TABLE_END_ADDR_LO32` = GART end >> 12, `_HI32` = GART end >> 44.
3. System aperture: `GCMC_VM_AGP_BASE` = 0; `GCMC_VM_AGP_BOT` = AGP start >> 24; `GCMC_VM_AGP_TOP` = AGP end >> 24 (when no AGP
   window is used, start > end, which disables it: bottom 0x00FFFFFF, top 0 in units of 16 MiB);
   `GCMC_VM_SYSTEM_APERTURE_LOW_ADDR` = min(FB start, AGP start) >> 18; `GCMC_VM_SYSTEM_APERTURE_HIGH_ADDR` = max(FB end, AGP end) >>
   18; `GCMC_VM_SYSTEM_APERTURE_DEFAULT_ADDR_LSB` = physical address of a scratch page inside VRAM >> 12, `_MSB` = the same >> 44;
   `GCVM_L2_PROTECTION_FAULT_DEFAULT_ADDR_LO32` = bus address of a dummy system page >> 12, `_HI32` = >> 44;
   `GCVM_L2_PROTECTION_FAULT_CNTL2`: set `ACTIVE_PAGE_MIGRATION_PTE_READ_RETRY` and `ENABLE_RETRY_FAULT_INTERRUPT`.
   (GFXHUB 3.0.3 and 11.5.0 skip this whole step under SR-IOV.)
4. L1 TLB: `GCMC_VM_MX_L1_TLB_CNTL`: `ENABLE_L1_TLB` = 1, `SYSTEM_ACCESS_MODE` = 3, `ENABLE_ADVANCED_DRIVER_MODEL` = 1,
   `SYSTEM_APERTURE_UNMAPPED_ACCESS` = 0, `ECO_BITS` = 0, `MTYPE` = UC (3).
5. L2 cache (not under SR-IOV): `GCVM_L2_CNTL`: `ENABLE_L2_CACHE` = 1, `ENABLE_L2_FRAGMENT_PROCESSING` = 0,
   `ENABLE_DEFAULT_PAGE_OUT_TO_SYSTEM_MEMORY` = 1, `L2_PDE0_CACHE_TAG_GENERATION_MODE` = 0, `PDE_FAULT_CLASSIFICATION` = 0,
   `CONTEXT1_IDENTITY_ACCESS_MODE` = 1, `IDENTITY_MODE_FRAGMENT_SIZE` = 0. `GCVM_L2_CNTL2`: set `INVALIDATE_ALL_L1_TLBS` and
   `INVALIDATE_L2_CACHE`. `GCVM_L2_CNTL3` = base value (0x80120007 for GFXHUB 3.0, 0x80100007 for 3.0.3 and 11.5.0) with
   `BANK_SELECT` = 9 and `L2_CACHE_BIGK_FRAGMENT_SIZE` = 6 (or 12 and 9 when "translate further" is in use). `GCVM_L2_CNTL4` =
   0x000000C1 with `VMC_TAP_PDE_REQUEST_PHYSICAL` = 0 and `VMC_TAP_PTE_REQUEST_PHYSICAL` = 0. `GCVM_L2_CNTL5` = 0x00003FE0 with
   `L2_CACHE_SMALLK_FRAGMENT_SIZE` = 0.
6. Enable context 0: `GCVM_CONTEXT0_CNTL`: `ENABLE_CONTEXT` = 1, `PAGE_TABLE_DEPTH` = 0, `RETRY_PERMISSION_OR_INVALID_PAGE_FAULT` = 0.
7. Disable the identity aperture (not under SR-IOV): `GCVM_L2_CONTEXT1_IDENTITY_APERTURE_LOW_ADDR_LO32` = 0xFFFFFFFF, `_HI32` =
   0x0000000F; `..._HIGH_ADDR_LO32` = 0, `_HI32` = 0; `GCVM_L2_CONTEXT_IDENTITY_PHYSICAL_OFFSET_LO32` = 0, `_HI32` = 0.
8. Contexts 1 to 15 (i = 0 to 14; register = context 1 register + i x stride, where the stride of the `_CNTL` registers is
   `GCVM_CONTEXT1_CNTL - GCVM_CONTEXT0_CNTL` = 1 and of the address registers `CONTEXT1_..._LO32 - CONTEXT0_..._LO32` = 2):
   `GCVM_CONTEXT1_CNTL`: `ENABLE_CONTEXT` = 1, `PAGE_TABLE_DEPTH` = number of levels below the root (3), the seven
   `*_PROTECTION_FAULT_ENABLE_DEFAULT` bits (RANGE, DUMMY_PAGE, PDE0, VALID, READ, WRITE, EXECUTE) = 1, `PAGE_TABLE_BLOCK_SIZE` =
   block size - 9 (0), `RETRY_PERMISSION_OR_INVALID_PAGE_FAULT` = 1 unless "no retry" is selected.
   `GCVM_CONTEXT1_PAGE_TABLE_START_ADDR_LO32` / `_HI32` = 0; `GCVM_CONTEXT1_PAGE_TABLE_END_ADDR_LO32` / `_HI32` = (highest page frame
   number of the address space - 1) low and high words. Remember the `_CNTL` value: the MES needs it (`vm_context_cntl` of ADD_QUEUE).
9. Invalidation engines: for i = 0 to 17, `GCVM_INVALIDATE_ENG0_ADDR_RANGE_LO32` + i x stride = 0xFFFFFFFF, `_HI32` + i x stride =
   0x1F (stride = `ENG1_ADDR_RANGE_LO32 - ENG0_ADDR_RANGE_LO32`).
10. Fault behaviour: `CP_DEBUG.CPG_UTCL1_ERROR_HALT_DISABLE` = 1 (the CP must not halt on a page fault). Then (not under SR-IOV)
    `GCVM_L2_PROTECTION_FAULT_CNTL`: the eleven `*_PROTECTION_FAULT_ENABLE_DEFAULT` bits (RANGE, PDE0, PDE1, PDE2,
    TRANSLATE_FURTHER, NACK, DUMMY_PAGE, VALID, READ, WRITE, EXECUTE) = v, and `CRASH_ON_NO_RETRY_FAULT` = `CRASH_ON_RETRY_FAULT` =
    not v, where v = 1 normally (0 when the "stop on every fault" debug option is chosen).
11. Flush the HDP, then invalidate VMID 0 on the hub.

Disable: write 0 to `GCVM_CONTEXT0_CNTL` + i x stride for i = 0 to 15; clear `ENABLE_L1_TLB` and `ENABLE_ADVANCED_DRIVER_MODEL` in
`GCMC_VM_MX_L1_TLB_CNTL`; clear `GCVM_L2_CNTL.ENABLE_L2_CACHE`; `GCVM_L2_CNTL3` = 0.

Fault interrupts are enabled per context by setting, in each `GCVM_CONTEXTn_CNTL`, the seven `*_PROTECTION_FAULT_ENABLE_INTERRUPT`
bits (RANGE, DUMMY_PAGE, PDE0, VALID, READ, WRITE, EXECUTE), for all 16 contexts of the hub.

### 9.5 Switching a VMID's page table and flushing the TLB

Page-directory base of VMID n: `GCVM_CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32` + 2n and `_HI32` + 2n.

Invalidation request word (`GCVM_INVALIDATE_ENGn_REQ`): `PER_VMID_INVALIDATE_REQ` [15:0] = 1 << vmid; `FLUSH_TYPE` [18:16] = type
(0 = legacy, flush everything of the VMID); `INVALIDATE_L2_PTES` [19], `INVALIDATE_L2_PDE0` [20], `INVALIDATE_L2_PDE1` [21],
`INVALIDATE_L2_PDE2` [22], `INVALIDATE_L1_PTES` [23] all 1; `CLEAR_PROTECTION_FAULT_STATUS_ADDR` [24] = 0.

There are 18 invalidation engines per hub (registers `ENG0` + n x stride for `_SEM`, `_REQ`, `_ACK`). The kernel reserves engine 17
for itself and gives each ring its own engine. Only the MMHUB uses the semaphore (and not under SR-IOV).

**From the CPU:**
1. Skip if the hub is GFXHUB and GC is powered down.
2. Flush the HDP.
3. If the MES ring or a KIQ is running: ask the firmware to do "write `REQ` = request, wait until `ACK` & (1 << vmid) == (1 << vmid)"
   (MES `MISC` / `WAIT_REG_MEM` with operation `WR_WAIT_WR_REG`, or the KIQ's `WAIT_REG_MEM` packet) and return.
4. Otherwise, under a lock: (MMHUB) poll `SEM` of engine 17 until bit 0 reads 1 (acquired), 1 microsecond steps up to the usec
   timeout; write the request to `REQ`; poll `ACK` until bit `vmid` is set; (MMHUB) write 0 to `SEM`.
5. MMHUB only, not SR-IOV, when the hub has the register: set bit 25 of `MMVM_L2_BANK_SELECT_RESERVED_CID2` and read it back (a
   workaround that re-arms the hub after an invalidation).

**On a ring** (before a job that runs in VMID n with page directory `pd`):
1. (MMHUB) wait for register `SEM` of the ring's engine: (value & 1) == 1.
2. Write `pd` low and high words to the VMID's base-address registers.
3. Write `REQ` = request word (flush type 0) and wait for `ACK` & (1 << n) == (1 << n).
4. (MMHUB) write `SEM` = 0.
5. Write the process's PASID to the interrupt handler's lookup table so that fault interrupts carry it: register `IH_VMID_0_LUT` + n
   (GFXHUB) or `IH_VMID_0_LUT_MM` + n (MMHUB).

On a gfx or compute ring these are `WRITE_DATA` and `WAIT_REG_MEM` packets; on SDMA see 10.7.

A flush by PASID (all VMIDs currently bound to a process) uses the KIQ `INVALIDATE_TLBS` packet (opcode 0x98, one body dword:
`DST_SEL` [3:0] = 1, `ALL_HUB` [4], `PASID` [20:5], `FLUSH_TYPE` [31:29]) or, without a KIQ, looks up each VMID whose
`IH_VMID_n_LUT` entry equals the PASID and flushes it as above.

### 9.6 Page faults

A fault raises interrupt source 0 of client UTCL2 / GFX (0x0A; GFXHUB) or client VMC (0x12; MMHUB). In the interrupt vector
(section 14.2): faulting address = (`src_data[0]` << 12) | ((`src_data[1]` & 0xF) << 44); `src_data[1]` bit 7 (0x80) = retry
fault, bit 5 (0x20) = write fault; for retry faults `src_data[2]` & 0x3FF is the index in the retry CAM (discrete chips only: the
retry CAM is set up in section 14.3). Handling: read `GCVM_L2_PROTECTION_FAULT_STATUS` (on GFXHUB read it twice and use the second
value), then write 1 to bit 0 of `GCVM_L2_PROTECTION_FAULT_CNTL` (`CLEAR_PROTECTION_FAULT_STATUS_ADDR`) to re-arm. Status fields:
`MORE_FAULTS`, `WALKER_ERROR`, `PERMISSION_FAULTS`, `MAPPING_ERROR`, `CID` (client id), `RW` (1 = write).

GFXHUB client ids: 0 CB/DB, 2 GE1, 3 GE2, 4 CPF, 5 CPC, 6 CPG, 7 RLC, 8 TCP, 9 SQC (instructions), 10 SQC (data), 11 SQG,
13 SDMA0, 14 SDMA1, 15 GCR, 16 SDMA2, 17 SDMA3. MMHUB 3.0.0 client ids (read / write differ slightly): 0 VMC, 4 DCEDMC, 5 DCEVGA,
6 MP0, 7 MP1, 8 MPIO, 16 HDP, 17 LSDMA, 18 JPEG, 19 VCNU0, 20 VCN0 (write; read uses 52), 21 VSCH, 22 VCNU1, 23 VCN1, and for
writes also 2 DBGUNBIO, 3 DCEDWB, 10 to 13 DBGU0..3, 14 XDP, 15 OSSSYS.

## 10. Command submission

### 10.1 Model

- Work reaches the GPU as PM4 packets in **indirect buffers** (IBs) that are referenced from a **queue** (a ring buffer). The packet
  format (type-3 header: bits 31:30 = 3, bits 29:16 = count - 1 of body dwords, bits 15:8 = opcode, bit 1 = shader type compute,
  bit 0 = predicate) is unchanged from earlier chips; the GFX11 opcode list and every packet's layout are in
  [Navi3x.Commands.md](Navi3x.Commands.md). A type-3 NOP with the count field 0x3FFF (`0xFFFF1000`) is a single-dword filler.
- **Kernel queues** ("legacy queues") are created by the kernel and mapped once at init: gfx rings on ME 0, compute rings on ME 1,
  SDMA queue 0 of each SDMA instance. The kernel wraps user IBs with its own packets (10.5).
- **User queues** are created per process on request; user space writes packets and rings the doorbell itself, and the MES
  schedules them among the hardware queues (section 17).
- The **MES scheduler ring** (ME 3 pipe 0) takes management commands. The **KIQ** (ME 3 pipe 1 when the MES KIQ is on) takes PM4
  packets: it maps the MES scheduler queue itself, and serves register writes, TLB flushes and queue resets.

### 10.2 MES command frames

Frame layouts: [Navi3x.MesApi.md](Navi3x.MesApi.md). Submission of one command:

1. Take the MES ring lock. Allocate two write-back slots (32-bit words in a GPU-visible page): one for the command's completion
   ("status") and one for the ring fence; clear the status slot.
2. Fill the frame: header (type 1, opcode, dwsize 64), the command fields, and in `api_status`: `api_completion_fence_addr` = GPU
   address of the status slot, `api_completion_fence_value` = 1.
3. Write the 64 dwords to the ring.
4. Write a second frame: `QUERY_MES_STATUS` (opcode 11) whose `api_status` points at the ring's fence slot with the next sequence
   number as the value. This guarantees a fence write even if the first command fails.
5. Store the write pointer in the ring's write-pointer shadow and write it to the doorbell (64-bit).
6. Wait for the fence slot to reach the sequence number: timeout 2.1 s (x 100 under emulation; 15 x 600 x 1000 microseconds under
   SR-IOV). Then check the status slot: 0 means the command failed. Commands `ADD_QUEUE`, `REMOVE_QUEUE`, `SUSPEND`, `RESET` etc. are
   logged by name on failure. A timeout is a GPU hang.

Version gates (firmware version = bits 11:0 of the scheduler version word): `SET_HW_RESOURCES_1` needs >= 0x52; mapping kernel
queues through the MES ("legacy queue map") >= 0x47; `remove_queue_after_reset` >= 0x60; `CHANGE_CONFIG` >= 0x63;
`NOTIFY_WORK_ON_UNMAPPED_QUEUE` >= 0x70. API version (bits 23:12) >= 2: ADD_QUEUE takes the write pointer's **MC (GART) address**
in `wptr_addr` instead of the process virtual address.

**SET_HW_RESOURCES** (opcode 0), sent once after the scheduler pipe starts:

| Field | Value |
|---|---|
| `vmid_mask_mmhub`, `vmid_mask_gfxhub` | bit mask of the VMIDs the MES may hand out on each hub (kernel default: VMIDs 1 to 15 not reserved by the kernel, as a mask) |
| `gds_size` | GDS size in bytes: 0x1000 (the kernel's GFX11 configuration) |
| `paging_vmid` | 0 |
| `g_sch_ctx_gpu_mc_ptr` | GPU address of a zeroed 4 KiB "scheduler context" page |
| `query_status_fence_gpu_mc_ptr` | GPU address of a 4 KiB page for query-status fences |
| `compute_hqd_mask[8]` | per compute pipe: mask of HQDs the MES may use = all queues of the pipe except those the kernel keeps: `((1 << queues_per_pipe) - 1) AND NOT ((1 << ceil(kernel_rings / pipes)) - 1)`; unused pipes 0 |
| `gfx_hqd_mask[2]` | same formula for the gfx pipes |
| `sdma_hqd_mask[2]` | 0xFC for each SDMA instance (queues 2 to 7; 0 and 1 are the kernel's) |
| `aggregated_doorbells[5]` | one doorbell slot per priority level: MES doorbell page start + 2 x level |
| `gc_base[8]`, `mmhub_base[8]`, `osssys_base[8]` | the register segment bases of GC, MMHUB and OSSSYS from IP discovery (first 5 segments filled) |
| `disable_reset` | 1 |
| `disable_mes_log` | 1 unless the event log is enabled |
| `use_different_vmid_compute` | 1 |
| `enable_reg_active_poll` | 1 |
| `enable_level_process_quantum_check` | 1 |
| `oversubscription_timer` | 50, written only under SR-IOV (0 otherwise) |
| `use_rs64mem_for_proc_gang_ctx` | 1 when the firmware keeps process and gang contexts in its own memory (array indices in ADD_QUEUE) |
| `enable_mes_event_int_logging`, `event_intr_history_gpu_mc_ptr` | 1 and the GPU address of the event-log buffer, only when the MES log is enabled |
| `limit_single_process` | 1 when the driver enforces process isolation |

**SET_HW_RESOURCES_1** (opcode 19, firmware >= 0x52), sent right after SET_HW_RESOURCES: `enable_mes_info_ctx` = 1;
`cleaner_shader_fence_mc_addr` = GPU address of a "resource" page the kernel allocates (a fence word the firmware writes after
running the cleaner shader); under SR-IOV also `mes_info_ctx_mc_addr` = that page + 4 KiB and `mes_info_ctx_size` = the
firmware-defined MES-info size. Field positions: [Navi3x.MesApi.md](Navi3x.MesApi.md).

**QUERY_SCHEDULER_STATUS** (opcode 11) with sub-opcode `GET_CTX_ARRAY_SIZE` writes the firmware's process-context and
gang-context array sizes to a buffer; the driver uses it to size the array indices of ADD_QUEUE.

After the scheduler pipe (and, with the MES KIQ, pipe 1) is up the kernel stops writing to its own KIQ ring and sends all queue
management (including mapping its kernel queues) through MES frames.

**ADD_QUEUE** (opcode 2) for a user queue: `process_id` = PASID; `page_table_base_addr` = page-directory value of the process;
`process_va_start` = 0; `process_va_end` = highest page frame - 1 (in pages); `process_quantum` = 100000; `gang_quantum` = 10000;
`process_context_addr`, `gang_context_addr` = GPU addresses of zeroed 4 KiB pages (one per process, one per queue);
`inprocess_gang_priority` = NORMAL; `gang_global_priority_level` from the queue's priority; `doorbell_offset` = the queue's doorbell
slot; `mqd_addr` = GPU address of the MQD; `wptr_addr` (see the API version note); `queue_type`; `vm_context_cntl` = the
`GCVM_CONTEXT1_CNTL` value of 9.4 step 8; `gds_size` = ring size in dwords (the field is reused for it); `paging` = 0;
flags `trap_en`, `skip_process_ctx_clear`, `is_kfd_process`, `is_aql_queue`, `exclusively_scheduled` as needed (0 for ordinary user
queues). Firmware that keeps process and gang contexts in its own memory takes `process_context_array_index` /
`gang_context_array_index` (0 to 127 and 0 to 511) as well.

**ADD_QUEUE for a kernel queue** ("map legacy queue"): only `pipe_id`, `queue_id`, `doorbell_offset`, `mqd_addr`, `wptr_addr`,
`queue_type` and `map_legacy_kq` = 1.

**REMOVE_QUEUE** (opcode 3): user queue: `doorbell_offset`, `gang_context_addr` (and array index), `queue_type`,
`remove_queue_after_reset` where supported. Kernel queue: `doorbell_offset`, `gang_context_addr` = 0, `pipe_id`, `queue_id`, and
either `unmap_legacy_queue` = 1 with `queue_type` (plus `remove_queue_after_reset` = 1 when unmapping after a reset), or, to preempt
a gfx kernel queue without unmapping it, `preempt_legacy_gfx_queue` = 1 with `tf_addr` = GPU address of the ring's trailing-fence
word and `tf_data` = the fence value the firmware must write when the queue is preempted.

**RESET** (opcode 8): user or kernel compute/SDMA queue: `reset_queue_only` = 1, `doorbell_offset`, `queue_type`. Kernel gfx queue:
`reset_legacy_gfx` = 1 with `pipe_id_lp`, `queue_id_lp`, `mqd_mc_addr_lp`, `doorbell_offset_lp`, `wptr_addr_lp`, `vmid_id_lp`.

**SUSPEND** (6) / **RESUME** (7): `suspend_all_gangs` / `resume_all_gangs`, or one gang by `gang_context_addr`, with
`suspend_fence_addr` / `suspend_fence_value` and `doorbell_offset`.

**MISC** (14): register access and the other sub-opcodes listed in the companion.

### 10.3 Queue descriptors

Layouts: [Navi3x.MesApi.md](Navi3x.MesApi.md). Allocate each MQD in GPU-visible memory, zero it, fill it as below, then map the
queue (10.4). Addresses are GPU virtual addresses in VMID 0 for kernel queues, in the process's address space for user queues.

**Gfx queue (`v11_gfx_mqd`, 512 dwords):**

| Field | Value |
|---|---|
| `cp_gfx_hqd_wptr`, `_hi` | 0 |
| `cp_mqd_base_addr`, `_hi` | MQD address & 0xFFFFFFFC, high word |
| `cp_gfx_mqd_control` | 0x00000100 with `VMID` = 0, `PRIV_STATE` = 1, `CACHE_POLICY` = 0 |
| `cp_gfx_hqd_vmid` | 0 |
| `cp_gfx_hqd_queue_priority` | reset default 0 with `PRIORITY_LEVEL` = 1 (high) only when the queue's priority is the maximum (15), else 0 (low). The kernel gives maximum priority only to its high-priority gfx ring: pipe 1 queue 0, when two gfx pipes are in use |
| `cp_gfx_hqd_quantum` | 0x00000A01 with `QUANTUM_EN` = 1 |
| `cp_gfx_hqd_base`, `_hi` | ring buffer address >> 8, and the high word of that |
| `cp_gfx_hqd_rptr_addr`, `_hi` | read-pointer report address & 0xFFFFFFFC, high word & 0xFFFF |
| `cp_rb_wptr_poll_addr_lo`, `_hi` | write-pointer shadow address & 0xFFFFFFFC, high word & 0xFFFF |
| `cp_gfx_hqd_cntl` | 0x00A00000 with `RB_BUFSZ` = log2(ring bytes / 4) - 1, `RB_BLKSZ` = `RB_BUFSZ` - 2, `KMD_QUEUE` = 1 for a kernel queue, `RB_NON_PRIV` = 1 for a user queue, `TMZ_MATCH` = 1 for a protected-content queue |
| `cp_rb_doorbell_control` | `DOORBELL_OFFSET` = doorbell slot, `DOORBELL_EN` = 1 |
| `cp_gfx_hqd_rptr` | 0 |
| `cp_gfx_hqd_active` | 1 |
| `shadow_base_lo/hi` | register shadow buffer address (user queues, and kernel queues with shadowing); else 0 |
| `gds_bkup_base_lo/hi` | GDS backup address (0 unless used) |
| `fw_work_area_base_lo/hi` | context save area (CSA) address |
| `fence_address_lo/hi` | address the firmware writes fence sequence numbers to (user queues) |

**Compute queue (`v11_compute_mqd`, 512 dwords):**

| Field | Value |
|---|---|
| `header` | 0xC0310800 |
| `compute_pipelinestat_enable` | 1 |
| `compute_static_thread_mgmt_se0..se3` | 0xFFFFFFFF each (or the CU mask; SE 4 to 7 fields exist as `..._se4..se7`) |
| `compute_misc_reserved` | 7 |
| `cp_hqd_eop_base_addr_lo/hi` | EOP buffer address >> 8, high word of that |
| `cp_hqd_eop_control` | 0x00000006 with `EOP_SIZE` = log2(2048 / 4) - 1 = 8 |
| `cp_hqd_pq_doorbell_control` | `DOORBELL_OFFSET` = doorbell slot, `DOORBELL_EN` = 1, `DOORBELL_SOURCE` = 0, `DOORBELL_HIT` = 0 |
| `cp_hqd_dequeue_request`, `cp_hqd_pq_rptr`, `cp_hqd_pq_wptr_lo/hi` | 0 |
| `cp_mqd_base_addr_lo/hi` | MQD address & 0xFFFFFFFC, high word |
| `cp_mqd_control` | 0x00000100 with `VMID` = 0 |
| `cp_hqd_pq_base_lo/hi` | ring buffer address >> 8, high word of that |
| `cp_hqd_pq_control` | 0x00308509 with `QUEUE_SIZE` = log2(ring bytes / 4) - 1, `RPTR_BLOCK_SIZE` = log2(4096 / 4) - 1 = 9, `UNORD_DISPATCH` = 1, `TUNNEL_DISPATCH` = 0 (1 only for a high-priority queue that may tunnel), kernel queue: `PRIV_STATE` = 1 and `KMD_QUEUE` = 1, protected queue: `TMZ` = 1 |
| `cp_hqd_pq_rptr_report_addr_lo/hi` | report address & 0xFFFFFFFC, high word & 0xFFFF |
| `cp_hqd_pq_wptr_poll_addr_lo/hi` | write-pointer shadow address & 0xFFFFFFF8, high word & 0xFFFF |
| `cp_hqd_vmid` | 0 |
| `cp_hqd_persistent_state` | 0x0BE05501 with `PRELOAD_SIZE` = 0x55 |
| `cp_hqd_ib_control` | 0x00300000 with `MIN_IB_AVAIL_SIZE` = 3 |
| `cp_hqd_pipe_priority`, `cp_hqd_queue_priority` | kernel rings: 0 and 0, except the high-priority compute ring (compute ring 0 when the kernel has more than one compute ring), which gets pipe priority 2 (high; 1 is normal) and queue priority 15 and also sets `TUNNEL_DISPATCH` in `cp_hqd_pq_control`. User queues: from the queue's priority |
| `cp_hqd_quantum` | `QUANTUM_EN` = 1, `QUANTUM_SCALE` = 1, `QUANTUM_DURATION` = 1 |
| `cp_hqd_active` | 1 if the queue is to be active at once (kernel queue mapped by register writes), else 0 |
| `fence_address_lo/hi` | fence write address (user queues) |

**SDMA queue (`v11_sdma_mqd`, 128 dwords):** section 10.7.

Buffer sizes the firmware expects (also reported to user space): gfx register shadow 73728 bytes, alignment 256; gfx CSA 484 bytes,
alignment 256; compute EOP buffer 2048 bytes, alignment 256; SDMA CSA 32 bytes, alignment 4.

### 10.4 Mapping kernel queues

Either through the MES (ADD_QUEUE with `map_legacy_kq`, 10.2) or with PM4 packets on the KIQ ring:

| Packet | Body dwords |
|---|---|
| `SET_RESOURCES` (0xA0), 7 body dwords | [0] `VMID_MASK` [15:0] = 0, `UNMAP_LATENCY` [23:16] = 0xA, `QUEUE_TYPE` [31:29] = 0 (KIQ); [1][2] queue mask low, high (bit = pipe x queues-per-pipe + queue for each compute ring the kernel maps); [3][4] cleaner-shader address >> 8, low and high (0 if none); [5] OAC mask 0; [6] GDS heap base and size 0 |
| `MAP_QUEUES` (0xA2), 6 body dwords | [0] `QUEUE_SEL` [5:4] = 0, `VMID` [11:8] = 0, `QUEUE` [15:13], `PIPE` [17:16], `ME` [20:18], `QUEUE_TYPE` [23:21] = 0, `ALLOC_FORMAT` [25:24] = 0, `ENGINE_SEL` [28:26], `NUM_QUEUES` [31:29] = 1; [1] `DOORBELL_OFFSET` << 2; [2][3] MQD address low, high; [4][5] write-pointer shadow address low, high |
| `UNMAP_QUEUES` (0xA3), 5 body dwords | [0] `ACTION` [1:0] (0 preempt, 1 reset, 2 disable process queues, 3 preempt without unmap), `QUEUE_SEL` [5:4] = 0, `ENGINE_SEL` [28:26], `NUM_QUEUES` [31:29] = 1; [1] `DOORBELL_OFFSET0` << 2; for "preempt without unmap": [2][3] trailing-fence address low, high, [4] the 32-bit fence value to write there; otherwise [2..4] 0 |
| `QUERY_STATUS` (0xA4), 6 body dwords | [0] `CONTEXT_ID` [27:0] = 0, `INTERRUPT_SEL` [29:28] = 0, `COMMAND` [31:30] = 2; [1] `PASID` or `DOORBELL_OFFSET` << 2, `ENG_SEL` [27:25]; [2][3] address low, high; [4][5] 64-bit value to write there |

`ME` and `ENGINE_SEL` in `MAP_QUEUES` / `UNMAP_QUEUES`: compute queue: ME 1, engine select 0; gfx queue: ME 0, engine select 4; the
MES scheduler queue: ME 2, engine select 5. (The count field of each header is the number of body dwords minus one: 6, 5, 4 and 5.)
When the MES is enabled and no KIQ ring is running, an unmap is sent to the MES as a REMOVE_QUEUE frame instead (10.2).

Kernel gfx rings may instead be started by writing the `CP_GFX_HQD_*` registers directly from the MQD image with (ME 0, pipe,
queue) selected (base, read-pointer address, write-pointer poll address, control, doorbell control, then `CP_GFX_HQD_ACTIVE` = 1),
which is what the driver does when neither MES mapping nor "async gfx ring" mode is used. In the legacy single-ring mode the gfx
ring is programmed through `CP_RB0_CNTL` (`RB_BUFSZ` = log2(ring bytes / 8), `RB_BLKSZ` = `RB_BUFSZ` - 2), `CP_RB0_WPTR` = 0,
`CP_RB0_RPTR_ADDR` / `_HI`, `CP_RB_WPTR_POLL_ADDR_LO/HI`, `CP_RB0_BASE` = address >> 8, `CP_RB0_BASE_HI`, `CP_RB_DOORBELL_CONTROL`.

### 10.5 Packets the kernel wraps around a user IB (kernel queues)

In ring order for one job on a gfx ring:

1. Optional conditional-execution guard (`COND_EXEC`, 0x22) so that a preempted or cancelled job's packets are skipped.
2. VM switch and TLB flush when the VMID or page directory changes (9.5), then a pipeline sync: `WAIT_REG_MEM` (0x3C) polling the
   previous fence address for the previous sequence number (memory space, function "equal", mask 0xFFFFFFFF, poll interval 4).
3. `CONTEXT_CONTROL` (0x28), 2 body dwords: [0] 0x80000000 (load enable) and, when the job switches context, also 0x00008001
   (load global config and global user-config), 0x01000000 (load compute SH registers) and 0x00010002 (load per-context state and gfx
   SH registers), i.e. 0x81018003; [1] 0.
4. `FRAME_CONTROL` (0x90), 1 body dword: command in bits 31:28 (0 = begin, 1 = end) | bit 0 `TMZ` for a protected-content frame.
   Emitted as "begin" before the IBs and "end" after the fence.
5. The IB: `INDIRECT_BUFFER` (0x3F), 3 body dwords: [0] IB address low (a multiple of 4), [1] address high, [2] control = length in
   dwords [19:0] | `VMID` << 24. Gfx rings add `PRE_ENB` (bit 21) when the IB may be preempted and `PRE_RESUME` (bit 30) when it is
   resumed after a preemption; compute rings add `VALID` (bit 23). With F32 firmware and a non-zero VMID a "DE meta" `WRITE_DATA`
   precedes a gfx IB (the draw-engine metadata block in the CSA, as on GFX10: [Navi1x.md](Navi1x.md)); RS64 firmware does not need it.
   A compute IB that asks for it is preceded by `SET_CONFIG_REG` of `GDS_COMPUTE_MAX_WAVE_ID`.
6. Fence: `RELEASE_MEM` (0x49), 7 body dwords: [0] event type `CACHE_FLUSH_AND_INV_TS_EVENT` in bits 5:0 | event index 5 in bits
   11:8 | `GCR_GLM_WB` (bit 12) | `GCR_GLM_INV` (13) | `GCR_GL2_WB` (21) | `GCR_SEQ` (22) | cache policy 3 in bits 26:25;
   [1] `DATA_SEL` in bits 31:29 (1 = write the low 32 bits, 2 = write 64 bits) | `INT_SEL` in bits 25:24 (0 = none, 2 = raise the
   end-of-pipe interrupt after the write); [2][3] fence address low, high (multiple of 4, or of 8 for 64-bit data); [4][5] sequence
   number low, high; [6] 0.
7. Padding with NOPs to the ring alignment: the gfx and compute rings use an alignment mask of 0xFF (submissions end on a multiple
   of 256 dwords).

Other packets the kernel emits:

- Register write: `WRITE_DATA` (0x37), 4 body dwords: [0] `ENGINE_SEL` << 30 | `DST_SEL` 0 (register) << 8 | `WR_CONFIRM` (bit 20)
  when confirmation is wanted; [1] register dword index; [2] 0; [3] value. Memory write: `DST_SEL` 5, address low and high in [1][2].
- Poll: `WAIT_REG_MEM` (0x3C), 6 body dwords: [0] function [2:0] = 3 (equal) | `MEM_SPACE` [5:4] (0 register, 1 memory) |
  `OPERATION` [7:6] (0 wait, 1 write-wait-write) | `ENGINE` [9:8] (0 ME, 1 PFP); [1] address low or register index; [2] address high
  or second register; [3] reference; [4] mask; [5] poll interval (4 for the pipeline sync, 0x20 for most register waits).
- `COND_EXEC` (0x22), 4 body dwords: condition address low, high, 0, count of following dwords to skip when the 32-bit word at the
  address is 0 (patched in afterwards).
- Cache synchronisation after another engine wrote memory: `ACQUIRE_MEM` (0x58) with a GCR control word (bit positions: `GLI_INV`
  [1:0], `GL1_RANGE` [3:2], `GLM_WB` 4, `GLM_INV` 5, `GLK_WB` 6, `GLK_INV` 7, `GLV_INV` 8, `GL1_INV` 9, `GL2_US` 10, `GL2_RANGE`
  [12:11], `GL2_DISCARD` 13, `GL2_INV` 14, `GL2_WB` 15, `SEQ` [17:16], `RANGE_IS_PA` 18). The kernel's packet is 7 body dwords:
  [0] 0 (`COHER_CNTL`), [1] 0xFFFFFFFF (size), [2] 0x00FFFFFF (size high), [3] 0, [4] 0 (base), [5] 0x0000000A (poll interval),
  [6] GCR control with `GL2_INV`, `GL2_WB`, `GLM_INV`, `GLM_WB`, `GL1_INV`, `GLV_INV`, `GLK_INV` and `GLI_INV` = 1 (all), i.e.
  0x0000C3B1. Field layout: [Navi3x.Commands.md](Navi3x.Commands.md).
- Binding the shadow buffers of a kernel gfx queue (only when kernel-queue register shadowing is on, section 16.4):
  `SET_Q_PREEMPTION_MODE` (0xF0), 8 body dwords: shadow address low, high; GDS backup address low, high; CSA address low, high;
  IB VMID (bits 3:0; 0 when no shadow address); flags (bit 0 = initialise the shadow memory). It is wrapped in a `COND_EXEC` so
  that a repeated identical binding can be skipped.

### 10.6 Ring test

- Gfx / compute: write 0xCAFEDEAD to `SCRATCH_REG0` from the CPU; submit `SET_UCONFIG_REG` (0x79) with register offset
  (`SCRATCH_REG0` dword index - 0xC000) and value 0xDEADBEEF; poll the register every microsecond up to the usec timeout for
  0xDEADBEEF. (For a queue without register access rights, write the value to a write-back memory slot with `WRITE_DATA` instead.)
- IB test: an IB containing a `WRITE_DATA` to a memory slot preset to 0xCAFEDEAD, writing 0xDEADBEEF; wait for the fence.
- SDMA: 10.7.

### 10.7 SDMA 6

Two instances on discrete chips, one on the APUs (the instance count comes from IP discovery). Each instance has 8 queues; queue 0
is the kernel's ("GFX queue"), queue 1 the page queue, the rest belong to the MES. Registers of queue q: `SDMA0_QUEUE0_*` +
q x (`SDMA0_QUEUE1_RB_CNTL - SDMA0_QUEUE0_RB_CNTL`). Ring pointers are in **bytes** (dword count << 2) and are 64 bits wide.

**Start (per instance i, not SR-IOV):**

1. Direct load only: halt (`SDMA0_F32_CNTL.HALT` = 1), then `SDMA0_BROADCAST_UCODE_ADDR` = 0 and write the context-thread image
   (`(ctx_jt_offset + ctx_jt_size) / 4` dwords, starting at the payload offset of the common header) to
   `SDMA0_BROADCAST_UCODE_DATA`; `SDMA0_BROADCAST_UCODE_ADDR` = 0x8000 and write the control-thread image (from
   `ctl_ucode_offset`, `ctl_jt_offset + ctl_jt_size` dwords). The broadcast registers load all instances at once.
2. Un-halt: `SDMA0_F32_CNTL.HALT` = 0. Enable the context-empty interrupt: `SDMA0_CNTL.CTXEMPTY_INT_ENABLE` = 1.
3. `SDMA0_SEM_WAIT_FAIL_TIMER_CNTL` = 0.
4. `SDMA0_QUEUE0_RB_CNTL`: `RB_SIZE` [5:1] = log2(ring bytes / 4), `RB_PRIV` [23] = 1; write.
5. `SDMA0_QUEUE0_RB_RPTR`, `_HI`, `RB_WPTR`, `_HI` = 0 (or all four = current write pointer << 2 when restoring after a reset).
6. `SDMA0_QUEUE0_RB_WPTR_POLL_ADDR_LO/HI` = write-pointer shadow address; `SDMA0_QUEUE0_RB_RPTR_ADDR_HI` = report address high,
   `_LO` = low & 0xFFFFFFFC. In the control word set `RPTR_WRITEBACK_ENABLE` [12] = 1, `WPTR_POLL_ENABLE` [8] = 0,
   `F32_WPTR_POLL_ENABLE` [11] = 1 (written with step 10).
7. `SDMA0_QUEUE0_RB_BASE` = ring address >> 8; `SDMA0_QUEUE0_RB_BASE_HI` = ring address >> 40.
8. `SDMA0_QUEUE0_MINOR_PTR_UPDATE` = 1; `RB_WPTR` / `_HI` = write pointer << 2; `SDMA0_QUEUE0_DOORBELL`: `ENABLE` [28] = 1;
   `SDMA0_QUEUE0_DOORBELL_OFFSET`: `OFFSET` [27:2] = doorbell slot; for instance 0 also route the SDMA doorbells in NBIO (15.1);
   `SDMA0_QUEUE0_MINOR_PTR_UPDATE` = 0.
9. `SDMA0_WATCHDOG_CNTL.QUEUE_HANG_COUNT` = max(usec timeout / 100000, 1). `SDMA0_UTCL1_CNTL`: `RESP_MODE` = 3, `REDO_DELAY` = 9.
   `SDMA0_UTCL1_PAGE`: keep bits 0xFF0FFF, set the L2 read policy (bits 13:12) and write policy (bits 15:14) to "default" (0) and
   set `LLC_NOALLOC`.
10. `SDMA0_F32_CNTL`: `HALT` = 0, `TH1_RESET` = 0. `SDMA0_QUEUE0_RB_CNTL.RB_ENABLE` [0] = 1 (write the control word);
    `SDMA0_QUEUE0_IB_CNTL.IB_ENABLE` = 1.
11. Ring test: a `WRITE` packet storing 0xDEADBEEF to a slot preset to 0xCAFEDEAD; poll up to the usec timeout.

Stop: clear `RB_ENABLE` and `IB_ENABLE` of queue 0; set `HALT`. Idle check: `SDMA0_STATUS_REG.IDLE` of both instances.

**SDMA MQD** (for MES-mapped queues): `sdmax_rlcx_rb_cntl` = log2(ring bytes / 4) << 1 | `RPTR_WRITEBACK_ENABLE` (bit 12) |
4 << 16 (`RPTR_WRITEBACK_TIMER`) | `F32_WPTR_POLL_ENABLE` (bit 11); `sdmax_rlcx_rb_base` / `_hi` = ring address >> 8 low and high;
`sdmax_rlcx_rb_wptr_poll_addr_lo/hi`; `sdmax_rlcx_rb_rptr_addr_lo/hi`; `sdmax_rlcx_ib_cntl` = current value of `SDMA0_QUEUE0_IB_CNTL`
of instance 0 (whatever instance the queue is for); `sdmax_rlcx_doorbell_offset` = slot << 2 (field `OFFSET` [27:2]);
`sdmax_rlcx_doorbell` = `ENABLE` (bit 28); `sdmax_rlcx_skip_cntl`, `_context_status`, `_doorbell_log` = 0;
`sdmax_rlcx_rb_aql_cntl` = 0x00004000 and `sdmax_rlcx_dummy_reg` = 0x0000000F (the reset defaults of `SDMA0_QUEUE0_RB_AQL_CNTL` and
`SDMA0_QUEUE0_DUMMY_REG` in the GC 11.0.0 header); `sdmax_rlcx_csa_addr_lo/hi` = CSA address; `sdmax_rlcx_f32_dbg0/1` = fence
address low / high.

**Packets.** Header dword: opcode [7:0], sub-opcode [15:8], packet-specific bits above. Opcodes: 0 NOP, 1 COPY, 2 WRITE,
4 INDIRECT, 5 FENCE, 6 TRAP, 7 SEM, 8 POLL_REGMEM, 9 COND_EXE, 10 ATOMIC, 11 CONST_FILL, 12 PTEPDE, 13 TIMESTAMP, 14 SRBM_WRITE,
15 PRE_EXE, 16 GPUVM_INV, 17 GCR_REQ, 32 DUMMY_TRAP. Copy sub-opcodes: 0 linear, 1 tiled, 3 SOA, 4 linear sub-window, 5 tiled
sub-window, 6 tiled-to-tiled sub-window, 7 dirty page, 8 linear physical, 36 linear sub-window large; +16 gives the "BC" variants.
Write: 0 linear, 1 tiled. PTEPDE: 0 generate, 1 copy, 2 read-modify-write, 3 copy backwards. POLL_REGMEM: 1 register write memory,
2 dirty-bit write memory, 3 memory verify, 4 VM invalidation. Timestamp: 0 set, 1 get, 2 get global.

| Packet | Dwords |
|---|---|
| NOP | header; `COUNT` [29:16] = number of following dwords to skip (burst NOP) |
| Linear copy | header (COPY, linear; `TMZ` bit 18 for protected content), byte count - 1, 0, source low, source high, destination low, destination high. At most 0x40000000 bytes per packet |
| Constant fill | header (CONST_FILL), destination low, high, 32-bit fill value, byte count - 1. At most 0x40000000 bytes |
| Linear write | header (WRITE, linear), destination low, high, dword count - 1, then the data |
| PTE/PDE generate | header (PTEPDE), destination low, high, flags (mask) low, high, first value low, high, increment low, 0 (increment high), count - 1 |
| Indirect buffer | header (INDIRECT; `VMID` [19:16]), IB address low & 0xFFFFFFE0, high, length in dwords, CSA address low, high. The header must sit so that the packet ends on an 8-dword boundary: pad with NOPs until (write pointer mod 8) == 2 |
| Fence | header (FENCE; `MTYPE` [18:16] = 3), address low (multiple of 4), high, 32-bit value. A 64-bit sequence number takes two fence packets (address and address + 4) |
| Trap | header (TRAP), interrupt context (0): raises the SDMA trap interrupt |
| Poll register | header (POLL_REGMEM; `FUNC` [30:28] = 3 "equal"; `MEM_POLL` [31] = 0; `HDP_FLUSH` [26] for the HDP flush form), register byte address, 0 (or second register byte address for HDP flush: done register first, request register second), reference, mask, `INTERVAL` [15:0] \| `RETRY_COUNT` [27:16] (0xFFF retries; interval 10) |
| Poll memory | as above with `MEM_POLL` = 1: address low & 0xFFFFFFFC, high, reference, mask, retry 0xFFF and interval 4 |
| Register write | header (SRBM_WRITE; `BYTE_EN` [31:28] = 0xF), register dword index, value |
| VM invalidation | header (POLL_REGMEM, sub-opcode 4; `GFX_ENG_ID` [20:16] = the ring's invalidation engine, `MM_ENG_ID` [28:24] = 0x1F), request word (9.5), 0xFFFFFFFF, `INVALIDATEACK` (1 << vmid) [15:0] \| `ADDRESSRANGEHI` 0x1F << 16 |
| Conditional execute | header (COND_EXE), condition address low, high, 1 (reference), count of dwords to skip if the word at the address is 0 |
| Cache flush (GCR) | header (GCR_REQ, sub-opcode 0); dword 1: base VA [31:7] in bits 31:7 (0); dword 2: base VA [47:32] in bits 15:0, GCR control [15:0] in bits 31:16; dword 3: GCR control [18:16] in bits 2:0, limit VA [31:7] in bits 31:7; dword 4: limit VA [47:32] in bits 15:0, VMID in bits 27:24. GCR control bits (19 bits): `GLI_INV` [1:0], `GL1_RANGE` [3:2], `GLM_WB` 4, `GLM_INV` 5, `GLK_WB` 6, `GLK_INV` 7, `GLV_INV` 8, `GL1_INV` 9, `GL2_US` 10, `GL2_RANGE` [12:11], `GL2_DISCARD` 13, `GL2_INV` 14, `GL2_WB` 15, `SEQ` [17:16]. The kernel uses `GL2_INV` \| `GL2_WB` \| `GLM_INV` \| `GL1_INV` \| `GLV_INV` \| `GLK_INV` \| `GLI_INV` = 1, i.e. 0xC3A1, with base and limit 0 and VMID 0 |

IBs are padded to a multiple of 8 dwords with NOPs; the ring alignment mask is 0xF. Preemption of the kernel queue: emit a fence
with a "trail" sequence number, write `SDMA0_QUEUE0_PREEMPT` = 1, poll the trail fence, write 0.

## 11. Rendering and compute state

The PM4 packets are in [Navi3x.Commands.md](Navi3x.Commands.md), the render-state registers with their fields in
[Navi3x.Registers.md](Navi3x.Registers.md), and the shader instruction set in [GcnShaderIsa.md](GcnShaderIsa.md). The pipeline model
(NGG only, the shader-stage registers, draw packets, GCR cache control) is that of GFX10.3 with the differences below; the GFX10
baseline is described in [Navi1x.md](Navi1x.md) sections 11.1 to 11.10.

Register spaces in PM4 `SET_*_REG` packets are dword offsets from these bases: config 0x2000 (byte 0x8000), SH 0x2C00 (byte 0xB000),
context 0xA000 (byte 0x28000), user-config 0xC000 (byte 0x30000).

### 11.1 What changed in GFX11

- **No legacy geometry.** Only NGG: the vertex, tessellation-evaluation and geometry shaders run as primitive shaders
  (`SPI_SHADER_PGM_*_GS`, `SPI_SHADER_PGM_*_HS`); there are no `*_VS`, `*_ES`, `*_LS` program registers and no `VGT_GS_*` ring setup.
- **Attribute ring.** NGG shaders export vertex attributes to memory (the attribute ring) instead of the parameter cache; pixel
  shaders read them from there (section 11.5).
- **Register pairs.** `SET_CONTEXT_REG_PAIRS` (0xB8) and `SET_SH_REG_PAIRS` (0xBA) write (offset, value) pairs;
  `SET_CONTEXT_REG_PAIRS_PACKED` (0xB9), `SET_SH_REG_PAIRS_PACKED` (0xBB) and `SET_SH_REG_PAIRS_PACKED_N` (0xBD) write several
  unrelated registers in one packet: body dword 0 `reg_writes_count` [15:0] = number of registers, then for every two registers one
  dword with both offsets (first in bits 15:0, second in 31:16, each relative to its space base) followed by the two values. The
  count is padded to an even number by repeating the first register (Mesa's convention for an odd count). Mesa uses the packed context
  form only on discrete GFX11 chips and the packed SH form only when register shadowing is on (a Mesa policy).
- **Pixel wait sync (PWS)**: a new way to wait for earlier work without draining the whole pipeline (section 11.6).
- **No `CLEAR_STATE` use by user space.** Mesa initialises every register it depends on in its preamble (section 11.7) and does not
  rely on `CLEAR_STATE`; the kernel still runs the clear-state sequence once per gfx queue (section 11.2).
- **No FMASK and no CMASK.** MSAA colour surfaces are uncompressed except through DCC; fast clears of MSAA surfaces use DCC.
- **DCC is always "constant-encode"-capable** and can be written by shaders (image stores) and by SDMA when the DCC parameters
  match the rules of section 11.3.
- **GFX11.5**: 256-byte maximum compressed DCC block for image stores, point-sample acceleration on some chips (Strix Point, Strix
  Halo, Krackan, GFX11.7), `DRAW_OPAQUE` hang workaround (section 16.3), "resource level" bit in descriptors on GFX1156 only.

### 11.2 Clear-state buffer (CSB)

The clear-state buffer holds the default value of every context register and is used by `CLEAR_STATE` and by the RLC when it
restores state after power gating (`RLC_CSIB_*`, section 7.4). The register list (934 context registers in extents of consecutive
registers, the same for every GFX11 chip) is in [Navi3x.GoldenRegisters.md](Navi3x.GoldenRegisters.md). Layout, in dwords:

| Dwords | Content |
|---|---|
| 2 | `PREAMBLE_CNTL` (0x4A) header, body 0x20000000 (`PREAMBLE_BEGIN_CLEAR_STATE`, value 2 in bits 31:28) |
| 3 | `CONTEXT_CONTROL` (0x28) header, 0x80000000, 0x80000000 |
| 2 + n per extent | `SET_CONTEXT_REG` header with count n, register offset (first register index - 0xA000), n default values |
| 3 | `SET_CONTEXT_REG` header, offset of `PA_SC_TILE_STEERING_OVERRIDE` - 0xA000, value 0 (the chip's steering override) |
| 2 | `PREAMBLE_CNTL` header, body 0x30000000 (`PREAMBLE_END_CLEAR_STATE`) |
| 2 | `CLEAR_STATE` (0x12) header, 0 |

Size = 2 + 3 + sum over extents of (2 + n) + 3 + 2 + 2 dwords. The RLC copy lives in a VRAM buffer whose GPU address and byte
length go to `RLC_CSIB_ADDR_LO/HI` and `RLC_CSIB_LENGTH`.

When the kernel gfx queues start, the kernel writes the registers `CP_MAX_CONTEXT` = 7 (eight hardware contexts - 1) and
`CP_DEVICE_ID` = 1 through MMIO, then submits the CSB contents above on gfx ring 0. The second gfx ring (pipe 1), if used, gets only
`CLEAR_STATE` 0.

### 11.3 Surfaces, DCC and HTILE

Swizzle modes (5-bit `SW_MODE` field in image descriptors, `CB_COLORn_ATTRIB3.COLOR_SW_MODE`, `DB_Z_INFO.SW_MODE`):

| Value | Mode | Block | Valid for (GFX11) |
|---|---|---|---|
| 0 | LINEAR | - | 1D, 2D, 3D |
| 2 | 256B_D | 256 B | 2D |
| 5 | 4KB_S | 4 KiB | 3D (thick) |
| 6 | 4KB_D | 4 KiB | 2D |
| 9 | 64KB_S | 64 KiB | 3D (thick) |
| 10 | 64KB_D | 64 KiB | 2D |
| 17 | 64KB_S_T | 64 KiB, PRT XOR | 3D (thick) |
| 18 | 64KB_D_T | 64 KiB, PRT XOR | 2D |
| 21 | 4KB_S_X | 4 KiB, pipe XOR | 3D (thick) |
| 22 | 4KB_D_X | 4 KiB, pipe XOR | 2D |
| 24 | 64KB_Z_X | 64 KiB, pipe/bank XOR | 1D, 2D, 3D (thin); depth/stencil |
| 25 | 64KB_S_X | 64 KiB, pipe/bank XOR | 3D (thick) |
| 26 | 64KB_D_X | 64 KiB, pipe/bank XOR | 2D, 3D |
| 27 | 64KB_R_X | 64 KiB, pipe/bank XOR | 1D, 2D, 3D (thin); render targets; DCC |
| 28 | 256KB_Z_X | 256 KiB | 2D, 3D (thin); depth/stencil |
| 29 | 256KB_S_X | 256 KiB | 3D (thick) |
| 30 | 256KB_D_X | 256 KiB | 2D |
| 31 | 256KB_R_X | 256 KiB | 2D, 3D (thin); render targets; DCC |

Values 1, 3, 4, 7, 8, 11, 16, 19, 20 and 23 (the GFX9/10 S, R and Z variants without XOR) are not valid on GFX11. Partially resident
(PRT) 2D and 3D surfaces may use only 4 KiB and 64 KiB modes without `_X`. The in-block address equations of every mode, per
pipe/packer configuration and element size, and the DCC and HTILE metadata equations, are in [Navi3x.Swizzle.md](Navi3x.Swizzle.md).

Block dimensions in elements. Thin (2D) blocks: with `n = log2(block bytes) - log2(bytes per element) - log2(samples)`,
`width = 1 << ((n + w) / 2)` and `height = 1 << (n - (n + w) / 2)`, where `w` = 1 when log2(samples) is even or log2(block bytes) is
odd, else 0. Thick (3D `_S`) blocks: start from the 1 KiB base block 16x8x8, 8x8x8, 8x8x4, 8x4x4, 4x4x4 (for 1, 2, 4, 8, 16 bytes per
element); with `k = log2(block bytes) - 10`, `a = k / 3`, `r = k % 3`: width << a, height << (a + r / 2), depth << (a + (r != 0)).
The maximum base alignment of a surface is 256 KiB.

Surface placement rules a driver must follow:

- The base address of a swizzled surface is aligned to its block size; the low bits of the base address above bit 8 carry the
  per-surface pipe/bank XOR value ("tile swizzle"), which is ORed into descriptor word 0 and `CB_COLORn_BASE`.
- A linear surface used as a render target or image may have a custom pitch (1D and non-array 2D only) that is a multiple of
  256 bytes; it is stored in `MIP0_WIDTH` of `CB_COLORn_ATTRIB2` and in the descriptor's `DEPTH` field (pitch - 1) with
  `PITCH_MSB` = (pitch - 1) >> 13.
- Video (VCN 4) can read and write LINEAR and any `_S`/`_D`/`_R` 2D mode but not DCC-compressed surfaces.

**DCC.** One byte of DCC key per 256-byte block of colour data, stored in a separate metadata surface addressed by the DCC equations.
The DCC metadata is either "pipe-aligned" (`DCC_PIPE_ALIGNED` = 1, used for rendering) or not (required for anything that reads it
outside the 3D engine, such as the display: the "retile" copy). DCC needs the `_R_X` modes (64KB_R_X or 256KB_R_X).
`CB_COLORn_FDCC_CONTROL` (`CB_DCC_CONTROL`) fields set by Mesa: `MAX_UNCOMPRESSED_BLOCK_SIZE` = 256 B, `MAX_COMPRESSED_BLOCK_SIZE` =
the surface's value, `MIN_COMPRESSED_BLOCK_SIZE` = 32 B on discrete chips and Strix Halo, 64 B on the other APUs (the DRAM request
size), `INDEPENDENT_64B_BLOCKS`, `INDEPENDENT_128B_BLOCKS`, `DISABLE_CONSTANT_ENCODE_REG` = 1 and `FDCC_ENABLE` = 1 when DCC is on;
from Phoenix 2 on also `ENABLE_MAX_COMP_FRAG_OVERRIDE` = 1 and `MAX_COMP_FRAGS` = 1 for 4 or more samples (else 0). There is no
`DCC_ENABLE` bit in `CB_COLORn_INFO` on GFX11: DCC is on when `FDCC_ENABLE` is set and `CB_COLORn_DCC_BASE` points to the metadata.

DCC settings that shaders and SDMA can write compressed ("DCC image stores"):

| Chips | `INDEPENDENT_64B_BLOCKS` | `INDEPENDENT_128B_BLOCKS` | `MAX_COMPRESSED_BLOCK_SIZE` |
|---|---|---|---|
| all GFX11 | 0 | 1 | 128 B |
| all GFX11 (the GFX10.3 64-byte form) | 1 | 1 | 64 B |
| GFX11.5, GFX11.7 | 0 | 1 | 256 B |

**Format modifiers** (DRM sharing of tiled buffers): vendor AMD, `TILE_VERSION` [7:0] = 4 (GFX11), `TILE` [12:8] = swizzle mode,
`DCC` [13], `DCC_RETILE` [14], `DCC_PIPE_ALIGN` [15], `DCC_INDEPENDENT_64B` [16], `DCC_INDEPENDENT_128B` [17],
`DCC_MAX_COMPRESSED_BLOCK` [19:18] (0 = 64 B, 1 = 128 B, 2 = 256 B), `PIPE_XOR_BITS` [23:21], `PACKERS` [29:27]. Modifiers Mesa
offers, best first, for each of the 64KB_R_X and 256KB_R_X modes (256KB first when there are more than 16 pipes; 256KB_R_X is not
offered on APUs because the display cannot scan it out): GFX11.5 only: DCC 256 B pipe-aligned; DCC 128 B pipe-aligned (not
displayable); DCC 128 B with retile; DCC 64 B independent with retile (required by the display for 4K and larger); no DCC. Then
4KB_D_X, a plain 64KB_D without XOR bits (compatible with every GFX11 chip), and LINEAR. `PIPE_XOR_BITS` = min(log2(pipes),
log2(block bytes) - 8). Modifiers allowed for import on GFX11: without DCC modes 6, 10, 18, 22, 26, 27, 30, 31 (mask 0xCC440440); with
DCC modes 27 and 31 only (mask 0x88000000), and only for single-plane formats.

**HTILE** (depth metadata, 4 bytes per 8x8 pixels) is always pipe-aligned (`DB_HTILE_SURFACE.PIPE_ALIGNED` = 1, `FULL_CACHE` = 1)
and is addressed by the HTILE equations. Depth and stencil surfaces set `ITERATE_256` = 1 in `DB_Z_INFO` and `DB_STENCIL_INFO`.
The texture unit can read HTILE-compressed depth directly ("TC-compatible HTILE"); for multisampled depth this needs `ITERATE_256`
in the descriptor as well.

### 11.4 Descriptors and render-target registers

Image descriptor (8 dwords; field positions in [Navi3x.Registers.md](Navi3x.Registers.md), "Resource descriptor words"):

| Dword | Content written by Mesa |
|---|---|
| 0 | address >> 8 (bits 39:8), ORed with the tile swizzle |
| 1 | `BASE_ADDRESS_HI` = address >> 40; `MAX_MIP` = levels - 1 (log2(samples) for MSAA); `FORMAT` (GFX11 image format); `WIDTH_LO` = (width - 1) & 3 |
| 2 | `WIDTH_HI` = (width - 1) >> 2; `HEIGHT` = height - 1 |
| 3 | `DST_SEL_X/Y/Z/W`; `BASE_LEVEL` (0 for MSAA); `LAST_LEVEL` (log2(samples) for MSAA); `BC_SWIZZLE`; `TYPE`; `SW_MODE` |
| 4 | `DEPTH` = last accessible layer (or pitch - 1 for a custom-pitch linear 2D view, with `PITCH_MSB`); `BASE_ARRAY` = first layer |
| 5 | `ARRAY_PITCH` = 1 for a 3D image bound as a storage image of one level ("UAV3D", 0 otherwise); `PERF_MOD` = 4; `MIN_LOD_LO` = low 5 bits of the minimum LOD (4.8 fixed point, clamped to 0..15) |
| 6 | `MIN_LOD_HI` = minimum LOD >> 5; with DCC: `MAX_UNCOMPRESSED_BLOCK_SIZE` = 1 (256 B), `MAX_COMPRESSED_BLOCK_SIZE`, `ALPHA_IS_ON_MSB`; with DCC or TC-compatible HTILE: `COMPRESSION_EN` = 1, `META_PIPE_ALIGNED`, `WRITE_COMPRESS_ENABLE` (DCC image stores), `ITERATE_256` (MSAA HTILE), `META_DATA_ADDRESS_LO` = metadata address >> 8 (low 8 bits) |
| 7 | metadata address >> 16 |

The DCC metadata address in the descriptor is ORed with `tile_swizzle << 8`, masked to the metadata alignment. A 32-bit float
format used for a depth view takes the `32_FLOAT_CLAMP` variant.

Buffer descriptor (4 dwords): [0] address bits 31:0; [1] `BASE_ADDRESS_HI` [15:0], `STRIDE` [29:16], `SWIZZLE_ENABLE` [31:30];
[2] `NUM_RECORDS`; [3] `DST_SEL_*`, `FORMAT` [17:12], `INDEX_STRIDE` [22:21], `ADD_TID_ENABLE` [23], `OOB_SELECT` [29:28], `TYPE` = 0.
Out-of-bounds rules on GFX11 by `OOB_SELECT`: 0 = (index >= `NUM_RECORDS`) or (offset + payload > `STRIDE`); 1 = index >=
`NUM_RECORDS`; 2 = `NUM_RECORDS` == 0; 3 = with swizzling and a non-zero stride, (index >= `NUM_RECORDS`) or (offset + payload >
`STRIDE`), otherwise offset + payload > `NUM_RECORDS` ("raw" buffers). The attribute-ring descriptor used by NGG shaders is a buffer
descriptor with format 32_32_32_32_FLOAT, swizzle XYZW, `OOB_SELECT` 0 (structured with offset), `SWIZZLE_ENABLE` = 3 (16-byte
elements), `INDEX_STRIDE` = 2 (32 elements). The two Mesa drivers fill the rest differently (`ac_descriptors.c`,
`si_nir_lower_abi.c`, `radv_queue.c`): radeonsi builds it inside the shader with the per-wave attribute address (a shader argument)
as base, `NUM_RECORDS` = 0xFFFFFFFF and `STRIDE` = 16 x (parameter exports per vertex, at least 1, + primitive parameter exports);
RADV puts a descriptor in its ring table with the ring's base address, `NUM_RECORDS` = the ring's total size in bytes and
`STRIDE` = 0.

Sampler (4 dwords): fields in the companion; on GFX11 the border-colour pointer is `BORDER_COLOR_PTR` [29:18] of word 3.

Colour target n (registers of target 0 given; target n adds 0x3C x n bytes for 0x28C60..0x28C94, 4 x n for `BASE_EXT`, `DCC_BASE_EXT`,
`ATTRIB2` and `ATTRIB3`):

| Register | Content |
|---|---|
| `CB_COLOR0_BASE` (0x28C60), `CB_COLOR0_BASE_EXT` (0x28E40) | (address >> 8) ORed with the tile swizzle; address >> 40 |
| `CB_COLOR0_VIEW` (0x28C6C) | `SLICE_START`, `SLICE_MAX`, `MIP_LEVEL` |
| `CB_COLOR0_INFO` (0x28C70) | `FORMAT` [4:0], `NUMBER_TYPE`, `COMP_SWAP`, `BLEND_CLAMP` (unorm/snorm/srgb), `BLEND_BYPASS` (integer and 8_24 formats), `SIMPLE_FLOAT` = 1, `ROUND_MODE` (= 1 unless unorm/snorm/srgb or 8_24) |
| `CB_COLOR0_ATTRIB` (0x28C74) | `NUM_FRAGMENTS` = log2(storage samples), `FORCE_DST_ALPHA_1` |
| `CB_COLOR0_FDCC_CONTROL` (0x28C78) | DCC controls (section 11.3) |
| `CB_COLOR0_DCC_BASE` (0x28C94), `CB_COLOR0_DCC_BASE_EXT` (0x28EA0) | (DCC address >> 8) ORed with the tile swizzle masked to the metadata alignment; address >> 40 |
| `CB_COLOR0_ATTRIB2` (0x28EC0) | `MIP0_HEIGHT` = height - 1, `MIP0_WIDTH` = width - 1 (or pitch - 1 for a custom-pitch linear target), `MAX_MIP` = levels - 1 |
| `CB_COLOR0_ATTRIB3` (0x28EE0) | `MIP0_DEPTH` = number of layers, `COLOR_SW_MODE`, `RESOURCE_TYPE`, `DCC_PIPE_ALIGNED` |

Depth/stencil: `DB_Z_INFO` (0x28040) `FORMAT`, `NUM_SAMPLES` (log2), `SW_MODE`, `MAXMIP`, `ITERATE_256` = 1, with HTILE
`TILE_SURFACE_ENABLE` and `ALLOW_EXPCLEAR`, `DECOMPRESS_ON_N_ZPLANES`, `ITERATE_FLUSH` = 1 for TC-compatible HTILE; `DB_STENCIL_INFO`
(0x28044) `FORMAT`, `SW_MODE`, `ITERATE_256`, `TILE_STENCIL_DISABLE`; `DB_DEPTH_VIEW` (0x28008) slices and `MIPID`; `DB_DEPTH_SIZE_XY`
(0x2801C) width - 1, height - 1; `DB_Z_READ_BASE` / `WRITE_BASE` and `DB_STENCIL_READ_BASE` / `WRITE_BASE` = address >> 8 with
`_HI` registers (0x28068 to 0x28074) = address >> 40; `DB_HTILE_DATA_BASE` (0x28014) / `_HI` (0x28078) = HTILE address >> 8 / >> 40.

GDS per VMID (kernel, on a VM switch of a kernel gfx or compute queue): write `GDS_VMID0_BASE` + 2 x vmid = GDS base,
`GDS_VMID0_SIZE` + 2 x vmid = GDS size, `GDS_GWS_VMID0` + vmid = (size << `SIZE` shift) | base, `GDS_OA_VMID0` + vmid =
`(1 << (oa_size + oa_base)) - (1 << oa_base)`. The compute "max wave id" for ordered GDS operations is `total_cu x 32 - 1`.

### 11.5 Rings the user-space driver sets up

All in user-config space, written once per context (or after a queue reset):

1. **Attribute ring** (all GFX11, required for any draw): one `SET_UCONFIG_REG` sequence of 4 registers from
   `SPI_GS_THROTTLE_CNTL1` (0x31110): `SPI_GS_THROTTLE_CNTL1` = 0x12355123, `SPI_GS_THROTTLE_CNTL2` = 0x0001544D,
   `SPI_ATTRIBUTE_RING_BASE` = address >> 16, `SPI_ATTRIBUTE_RING_SIZE` = `MEM_SIZE` [7:0] = (bytes per SE >> 16) - 1 | `BIG_PAGE`
   [16] (1 on discrete chips) | `L1_POLICY` [18:17] = 1. The ring is one buffer of `bytes per SE x number of SEs`, 64 KiB aligned,
   at most 16 MiB in total, and its address bits 63:32 must equal the 32-bit address space high bits used for shader descriptors.
   Size per SE chosen by Mesa: 1400 KiB on chips with an Infinity Cache (MALL), otherwise (single-SE APUs) 768 KiB if L2 is at
   least 2 MiB, else half the L2 size; rounded up to 64 KiB.
2. **Tessellation rings**: one buffer = off-chip ring (TCS outputs) followed by the tess-factor ring. `VGT_TF_RING_SIZE` (0x30938)
   `SIZE` = tess-factor ring bytes / 4 / number of SEs (the value is **per SE** on GFX11); `VGT_HS_OFFCHIP_PARAM` (0x3093C)
   `OFFCHIP_BUFFERING` [9:0] = workgroups per SE - 1 (**per SE**), `OFFCHIP_GRANULARITY` [11:10] = 0 (8K dwords per workgroup);
   `VGT_TF_MEMORY_BASE` (0x30940) = tess-factor ring address >> 8; `VGT_TF_MEMORY_BASE_HI` (0x30984) = address >> 40. Mesa's sizes:
   workgroups per SE = min(4 x CUs per SA x SAs per SE, 256); off-chip ring = workgroups x 8192 x 4 bytes; tess-factor ring =
   1024 bytes x 3 x CUs per SA x SAs per SE x SEs.
3. **Scratch**: context registers `SPI_TMPRING_SIZE` (0x286E8: `WAVES` [11:0], `WAVESIZE` [26:12] in units of 256 bytes) followed by
   two registers holding the scratch address >> 8 and >> 40 (written as one sequence of 3). Compute uses `COMPUTE_TMPRING_SIZE` and
   `COMPUTE_DISPATCH_SCRATCH_BASE_LO/HI` the same way.

### 11.6 Synchronisation and cache control

Release (end-of-pipe or end-of-shader signalling): `RELEASE_MEM` (0x49) with `event_index` 5 for end-of-pipe timestamps
(`BOTTOM_OF_PIPE_TS`, `CACHE_FLUSH_AND_INV_TS_EVENT`) or 6 for `PS_DONE` / `CS_DONE`; GCR cache actions go in bits 24:12 of body
dword 0 (`GLM_WB` 12, `GLM_INV` 13, `GLV_INV` 14, `GL1_INV` 15, `GL2_US` 16, `GL2_RANGE` [18:17], `GL2_DISCARD` 19, `GL2_INV` 20,
`GL2_WB` 21, `SEQ` [23:22], `GLK_WB` 24; the kernel's and Mesa's fences use `GLM_WB`, `GLM_INV`, `GL2_WB` and `SEQ` = 1 with
cache policy 3). `DATA_SEL`, `INT_SEL` and `DST_SEL` as in 10.5; `mes_action_id` and `add_doorbell_offset` exist for user
queues (an interrupt carrying the queue's doorbell offset, section 14.4).

Acquire (cache invalidation before use): `ACQUIRE_MEM` (0x58), 7 body dwords: [0] `ENGINE_SEL` (bit 31: 1 = ME, 0 = PFP),
[1] size 0xFFFFFFFF, [2] size high 0x00FFFFFF (the MEC layout has an 8-bit size-high field and no engine select), [3][4] base 0,
[5] poll interval 0xA, [6] GCR control (bit list in 10.5).

**Pixel wait sync (PWS)** waits for an earlier event at a chosen pipeline stage instead of stalling the whole front end:

1. Signal: `RELEASE_MEM` with `pws_enable` (bit 31 of body dword 0) = 1, the event (`BOTTOM_OF_PIPE_TS`, `PS_DONE` or `CS_DONE`) and
   any GCR write-back actions in body dword 0; all other body dwords 0 (no memory write).
2. Wait: `ACQUIRE_MEM` with body dword 0 = `PWS_STAGE_SEL` [13:11] (0 pre-depth, 1 pre-shader, 2 pre-colour, 3 pre-pixel-shader,
   4 CP PFP, 5 CP ME) | `PWS_COUNTER_SEL` [15:14] (0 timestamp, 1 PS done, 2 CS done) | `PWS_ENA2` [17] = 1 | `PWS_COUNT` [23:18]
   = number of earlier PWS events to skip (0 = the most recent); dword 1 = 0xFFFFFFFF, dword 2 = 0x01FFFFFF, dwords 3 and 4 = 0,
   dword 5 = `PWS_ENA` [31] = 1, dword 6 = GCR invalidation actions.
3. A wait at "CP ME" or "CP PFP" replaces the old `WAIT_REG_MEM` on a fence; the pre-shader/pre-pixel stages let the front end keep
   going.

Other GFX11 rules from Mesa: the attribute ring (11.5) must be set before the first draw; Mesa configures the occlusion counters once in the
preamble with an `EVENT_WRITE` (0x46) of 3 body dwords: [0] event type `PIXEL_PIPE_STAT_CONTROL` with `EVENT_INDEX` 1; [1] `COUNTER_ID`
in bits 8:3 (0), `STRIDE` in bits 10:9 (0 = 32, 1 = 64, 2 = 128, 3 = 256 bits per render backend; Mesa uses 2), and the render-backend
enable mask shifted left by 11 (its low 21 bits land in bits 31:11); [2] the same mask shifted right by 21 (its high bits). The mask
has one bit per render backend of the chip (`max_render_backends` bits set). Source: `ac_cmdbuf.c`, `sid.h`.

### 11.7 State preamble (from Mesa)

Values a GFX11 graphics context starts from (the rest is left at the clear-state defaults of 11.2). Compute preamble:
`COMPUTE_PGM_HI` = shader address bits 47:40; `COMPUTE_STATIC_THREAD_MGMT_SE0` to `_SE7` = 0xFFFFFFFF (all CUs) for the existing
SEs; `COMPUTE_USER_ACCUM_0..3` = 0; `COMPUTE_DISPATCH_INTERLEAVE` (0 = default, or 64, 128, 256, 512 threads);
`COMPUTE_DISPATCH_TUNNEL` = 0; `TA_CS_BC_BASE_ADDR` / `_HI` = border-colour table address >> 8 / >> 40. There is no
`CP_COHER_START_DELAY` on GFX11.

Graphics preamble values that differ from GFX10.3: `SPI_SHADER_PGM_RSRC3_PS` with `LDS_GROUP_SIZE` = 1 and wave limit 0x3F;
`SPI_SHADER_REQ_CTRL_PS` `SOFT_GROUPING_EN` = 1, number of requests - 1 = 3; `PA_SC_SCREEN_SCISSOR_TL` = 0;
`PA_SC_GENERIC_SCISSOR_TL` with `WINDOW_OFFSET_DISABLE`; scissors' bottom-right 16384 x 16384; `PA_SC_TILE_STEERING_OVERRIDE` from the
kernel's value; `SX_PS_DOWNCONVERT_CONTROL` = 0xFF; `VGT_HOS_MAX_TESS_LEVEL` = 64.0, `VGT_HOS_MIN_TESS_LEVEL` = 0;
`VGT_ESGS_RING_ITEMSIZE` = 1; `VGT_TESS_DISTRIBUTION` accumulators 128 / 128 / 128, donut split 24, trapezoid split 6;
`PA_SC_BINNER_CNTL_1` `MAX_ALLOC_COUNT` = the chip's primitive-batch-binning allocation count (16 on GFX11, written without
subtracting 1) and `MAX_PRIM_PER_BATCH` = 1023; `PA_SC_BINNER_CNTL_2` ping-pong 0; `PA_SC_NGG_MODE_CNTL.MAX_DEALLOCS_IN_WAVE` = 16;
`GE_MIN_VTX_INDX` = 0, `GE_INDX_OFFSET` = 0, `GE_MAX_VTX_INDX` = 0xFFFFFFFF; `GE_MULTI_PRIM_IB_RESET_EN` "disable for auto index";
the two render-backend L2 policy registers below.

GL2 policies of the render backends (fields from `gfx11.json`; write policy 0 `LRU_WR`, 1 `STREAM`, 2 `NOA_WR`, 3 `BYPASS`; read
policy 0 `LRU_RD`, 1 `STREAM_RD`, 2 `NOA` no-allocate):

| Register | Fields | Mesa value (radeonsi defaults) |
|---|---|---|
| `DB_RMI_L2_CACHE_CONTROL` (0x2807C) | `Z_WR_POLICY` [1:0], `S_WR_POLICY` [3:2], `HTILE_WR_POLICY` [5:4], `ZPCPSD_WR_POLICY` [7:6] (occlusion results), `Z_RD_POLICY` [17:16], `S_RD_POLICY` [19:18], `HTILE_RD_POLICY` [21:20], `Z_BIG_PAGE` 24, `S_BIG_PAGE` 25, `Z_NOALLOC` 26, `S_NOALLOC` 27, `HTILE_NOALLOC` 28, `ZPCPSD_NOALLOC` 29 | Depth caching in GL2 on (the default): Z, S and HTILE write and read LRU (0), `ZPCPSD_WR_POLICY` = STREAM: 0x00000040. With depth caching off: Z, S, HTILE write STREAM and read NOA: 0x002A0055 |
| `CB_RMI_GL2_CACHE_CONTROL` (0x28410) | `DCC_WR_POLICY` [1:0], `COLOR_WR_POLICY` [3:2], `DCC_RD_POLICY` [21:20], `COLOR_RD_POLICY` [23:22], `DCC_L3_BYPASS` 26, `COLOR_L3_BYPASS` 27, `COLOR_BIG_PAGE` 31 | Colour caching in GL2 off (the default): colour write STREAM, read NOA; DCC write and read LRU on chips with at most 4 render backends (0x00800004), else DCC write STREAM and read NOA (0x00A00005). With colour caching on: all LRU, 0 |

RADV and radeonsi share this preamble (`ac_cmdbuf.c`). radeonsi turns depth caching on and colour caching off by default (driver
options); RADV leaves both off, so it writes 0x002A0055 to `DB_RMI_L2_CACHE_CONTROL`. The values are a driver policy, not a hardware
requirement. Mesa sets the parameter-cache line count to 1024. The full GFX11 default context register list is in
[Navi3x.GoldenRegisters.md](Navi3x.GoldenRegisters.md).

## 12. Display

The display controller (DCN 3.1.4 and later on these chips, version from IP discovery) is described in
[DisplayCore.md](DisplayCore.md). Points specific to GFX11 surfaces:

- Scanout surfaces use LINEAR, 64KB_D (no XOR), 4KB_D_X, 64KB_R_X or (discrete chips only) 256KB_R_X, as advertised by the format
  modifiers of section 11.3. 256 KiB modes are not displayable on APUs.
- Displayable DCC must be non-pipe-aligned: the 3D engine renders with pipe-aligned DCC and a "retile" compute pass copies the keys
  into the displayable layout (`DCC_RETILE` modifier). Mesa does this when the chip has at least 4 CUs.
- 4K and larger scanout with DCC needs `INDEPENDENT_64B_BLOCKS` = 1, `INDEPENDENT_128B_BLOCKS` = 1, maximum compressed block 64 B.

## 13. Video and other engines

### 13.1 VCN, JPEG, VPE

VCN 4.0.x (Navi 3x, Phoenix) and 4.0.5 / 4.0.6 (Phoenix 2, GFX11.5) with JPEG of the same version; VPE (video processing engine)
6.1 on GFX11.5 APUs; UMSCH and ISP on some APUs. All are in [VideoCodecs.md](VideoCodecs.md). Their doorbells are routed by NBIO
(section 15.1) and their power is controlled by the SMU ([FirmwarePspSmu.md](FirmwarePspSmu.md)).

### 13.2 LSDMA

LSDMA 6.0.x is a small register-driven copy and fill engine (no ring) used by the kernel for page migration and clears. Registers
(LSDMA segment 0, dword indices):

| Register | Index | Content |
|---|---|---|
| `LSDMA_PIO_STATUS` | 0x0032 | `PIO_FIFO_EMPTY` [28], `PIO_IDLE` [31] |
| `LSDMA_PIO_SRC_ADDR_LO` / `_HI` | 0x0069 / 0x006A | source address (bus address of system memory or GPU address of VRAM) |
| `LSDMA_PIO_DST_ADDR_LO` / `_HI` | 0x006B / 0x006C | destination address |
| `LSDMA_PIO_COMMAND` | 0x006D | `BYTE_COUNT` [25:0], `SRC_LOCATION` [26], `DST_LOCATION` [27], `SRC_ADDR_INC` [28], `DST_ADDR_INC` [29], `OVERLAP_DISABLE` [30], `CONSTANT_FILL` [31]; writing it starts the operation |
| `LSDMA_PIO_CONSTFILL_DATA` | 0x006E | fill pattern (32 bits) |
| `LSDMA_PIO_CONTROL` | 0x006F | written 0 before each command |
| `LSDMA_MEM_POWER_CTRL` | 0x0071 | `MEM_POWER_CTRL_EN` [0] |

Copy: write source and destination addresses, `PIO_CONTROL` = 0, then `PIO_COMMAND` = byte count with all location, increment,
overlap and fill bits 0. Fill: write the pattern to `PIO_CONSTFILL_DATA`, the destination, `PIO_CONTROL` = 0, then `PIO_COMMAND` =
byte count | `CONSTANT_FILL`. After each command poll `PIO_STATUS` until both `PIO_IDLE` and `PIO_FIFO_EMPTY` are 1 (1 microsecond
steps up to the usec timeout). The kernel splits requests into pieces of at most 32 MiB (0x2000000 bytes). Memory power gating
(LSDMA 6.0.0 and 6.0.2): clear `MEM_POWER_CTRL_EN`, then write it with the wanted state.

### 13.3 SDMA as a copy engine

The SDMA packets (copy, fill, PTE update, timestamp, fence, trap) and the kernel's ring setup are in section 10.7. Interrupt
handling is in section 14.4. SDMA 6 shares the DCC codec with the 3D engine: compressed writes need the DCC settings of 11.3.

## 14. Interrupts

### 14.1 Model

All interrupt sources of the chip go through the IH (OSSSYS 6.0 on 11.0.x, 6.1 on GFX11.5, 6.4 on the newest parts), which writes
32-byte vectors into ring buffers in memory and raises one MSI/MSI-X. Three rings exist: ring 0 (all sources), ring 1 (discrete
chips only: page-fault storms are redirected there) and a software "soft ring" in the driver (16 KiB, for faults re-queued by the
driver itself). Ring 0 and ring 1 are 256 KiB each.

### 14.2 Interrupt vector format (32 bytes)

| Dword | Bits | Content |
|---|---|---|
| 0 | 7:0 | client id (table in 14.4) |
| 0 | 15:8 | source id |
| 0 | 23:16 | ring id (meaning depends on the source) |
| 0 | 27:24 | VMID |
| 0 | 31 | VMID source (0 = GFXHUB, 1 = MMHUB) |
| 1 | 31:0 | timestamp bits 31:0 |
| 2 | 15:0 | timestamp bits 47:32 |
| 2 | 31 | timestamp source |
| 3 | 15:0 | PASID |
| 3 | 23:16 | node id |
| 4..7 | | `src_data[0..3]` (source-specific payload) |

After processing, the read pointer advances by 32 bytes and wraps at the ring size.

### 14.3 IH programming

Register fields are in [Navi3x.KernelRegisters.md](Navi3x.KernelRegisters.md) (OSSSYS block). Sequence:

1. Disable all rings (14.6) before changing anything.
2. NBIO side (`ih_control`): `BIF_BX0_INTERRUPT_CNTL2` (`BIF_BX1_...` on NBIO 7.11) = dummy-page bus address >> 8 (the page the IH
   reads when it must fetch from an invalid address); in `BIF_BX0_INTERRUPT_CNTL` set `IH_DUMMY_RD_OVERRIDE` = 0 and
   `IH_REQ_NONSNOOP_EN` = 0 (snooped writes).
3. Ring addressing: with PSP firmware loading the rings are placed at GPU (MC) addresses, because only the PSP boot loader may
   enable bus addressing; with direct or backdoor auto-load the rings use bus addresses and the driver sets
   `IH_CHICKEN.MC_SPACE_GPA_ENABLE` = 1 itself. The soft ring is driver memory only.
4. For ring 0 and (discrete) ring 1:
   1. `IH_RB_BASE` = ring address >> 8; `IH_RB_BASE_HI` = (address >> 40) & 0xFF (`IH_RB_BASE_RING1` / `_HI_RING1` for ring 1).
   2. `IH_RB_CNTL` (`_RING1`): `MC_SPACE` = 2 for a bus address, 4 for a GPU (MC) address, `WPTR_OVERFLOW_CLEAR` = 1,
      `WPTR_OVERFLOW_ENABLE` = 1 (ring 0; 0 on ring 1), `RB_SIZE` = log2(ring bytes / 4), `WPTR_WRITEBACK_ENABLE` = 1, `MC_SNOOP` = 1,
      `MC_RO` = 0, `MC_VMID` = 0; ring 0 also `RPTR_REARM` = 1 when MSI is on; ring 1 also `RB_FULL_DRAIN_ENABLE` = 1.
   3. Ring 0 only: `IH_RB_WPTR_ADDR_LO` = write-back slot address, `IH_RB_WPTR_ADDR_HI` = (address >> 32) & 0xFFFF.
   4. `IH_RB_WPTR` = 0, `IH_RB_RPTR` = 0 (ring 1: `_RING1`).
   5. `IH_DOORBELL_RPTR` (`_RING1`): `OFFSET` = 32-bit doorbell slot (index << 1: ring 0 index 0x178, ring 1 0x179), `ENABLE` = 1.
5. NBIO IH doorbell range: NBIO 4.3: `S2A_DOORBELL_ENTRY_1_CTRL` = `PORT1_ENABLE` (bit 0) = 1, `AWID` [5:1] = 0, `RANGE_OFFSET`
   [16:7] = IH doorbell slot, `RANGE_SIZE` [24:17] = 8, `AWADDR_31_28` [31:28] = 0. NBIO 7.7 / 7.11.0 to 7.11.3:
   `GDC0_BIF_IH_DOORBELL_RANGE` `OFFSET` = slot, `SIZE` = 2 (0 to disable). NBIO 7.11.4: as NBIO 4.3 (size 8); NBIO 7.11.5: entry 1
   with `RANGE_SIZE` 2 (15.1).
6. `IH_STORM_CLIENT_LIST_CNTL.CLIENT18_IS_STORM_CLIENT` = 1 (client 0x12, VMC); `IH_INT_FLOOD_CNTL.FLOOD_CNTL_ENABLE` = 1;
   `IH_MSI_STORM_CTRL.DELAY` = 3.
7. Discrete chips: route GFX UTCL2 page faults to ring 1: `IH_RING1_CLIENT_CFG_INDEX` = 0, then `IH_RING1_CLIENT_CFG_DATA` =
   `CLIENT_ID` 0x0A, `SOURCE_ID` 0, `SOURCE_ID_MATCH_ENABLE` = 1. Enable the retry CAM: `IH_DOORBELL_RETRY_CAM` = `OFFSET` (slot of
   index 0x17A), `ENABLE` = 1; `IH_RETRY_INT_CAM_CNTL` = `ENABLE` 1, `CAM_SIZE` 0xF.
8. Enable the rings: on OSSSYS 6.0 pulse `WPTR_OVERFLOW_CLEAR` 0, 1, 0 on each ring first; then set `RB_ENABLE` = 1 in each
   `IH_RB_CNTL*` and `ENABLE_INTR` = 1 on ring 0 only.
9. `IH_CNTL2`: `SELF_IV_FORCE_WPTR_UPDATE_TIMEOUT` = 8, `ENABLE` (self-interrupt) = 1; `IH_RB_CNTL_RING1.RB_USED_INT_THRESHOLD` = 0.

Reading: the write pointer is taken from the write-back slot (ring 0) or the register. If its `RB_OVERFLOW` bit is set, re-read
`IH_RB_WPTR`, continue from `(wptr + 32) & mask` (the oldest surviving vector) and pulse `IH_RB_CNTL.WPTR_OVERFLOW_CLEAR`. After
processing, write the new read pointer through the ring's doorbell (32-bit write) or, without a doorbell, to `IH_RB_RPTR`.

Clock gating: `IH_CLK_CTRL` fields `DBUS_MUX_CLK_SOFT_OVERRIDE`, `OSSSYS_SHARE_CLK_SOFT_OVERRIDE`, `LIMIT_SMN_CLK_SOFT_OVERRIDE`,
`DYN_CLK_SOFT_OVERRIDE`, `REG_CLK_SOFT_OVERRIDE` = 0 to allow gating, 1 to force clocks on. SRAM power gating: in
`IH_MEM_POWER_CTRL` clear `MEM_POWER_CTRL_EN`, set the deep-sleep enables of the ring buffer and retry-CAM memories (light-sleep and
shut-down enables 0), then set `MEM_POWER_CTRL_EN` again.

### 14.4 Clients and sources

Client ids (SOC21):

| Id | Client | Id | Client |
|---|---|---|---|
| 0x00 | IH (self) | 0x11 | VPE1 |
| 0x02 | ATHUB | 0x12 | VMC (MMHUB) |
| 0x03 | BIF | 0x14 | GRBM_CP |
| 0x04 | DCN | 0x16 | ROM_SMUIO |
| 0x05 | ISP | 0x17 | DF |
| 0x06 | MP3 | 0x18 | VPE |
| 0x07 | RLC | 0x19 | PWR |
| 0x0A | GFX (UTCL2, SDMA) | 0x1A | LSDMA |
| 0x0B | IMU | 0x1B | UTCL2 |
| 0x0E | VCN1 | 0x1E | MP0 (PSP) |
| 0x0F | THM (thermal) | 0x1F | MP1 (SMU) |
| 0x10 | VCN | | |

GC 11 source ids (client GFX 0x0A unless noted; the CP sources are raised under client GRBM_CP 0x14):

| Id | Source | Id | Source |
|---|---|---|---|
| 0 | UTCL2 page fault | 128 | RLC GC "FED" (fatal error) |
| 1 | UTCL2 poison | 177 | CP generic |
| 10 | memory access monitor | 180 | PM4 packet with a reserved bit set |
| 48 | SDMA atomic return done | 181 | CP end-of-pipe (EOP) |
| 49 | SDMA trap | 183 | bad opcode |
| 50 | SDMA SRBM write | 184 | privileged register |
| 51 | SDMA context empty | 185 | privileged instruction |
| 52 | SDMA preempt | 186 | `WAIT_MEM_SEM` fault |
| 53 | SDMA IB preempt | 187 | context empty |
| 54 | SDMA doorbell invalid | 188 | context busy |
| 55 | SDMA queue hang | 192 | ME `WAIT_REG_MEM` poll timeout |
| 56 | SDMA atomic timeout | 193 | signal incomplete |
| 57 | SDMA poll timeout | 194 | preemption acknowledge |
| 58 | SDMA page timeout | 195 | general protection fault |
| 59 | SDMA null page | 196 | GDS allocation error |
| 60 | SDMA page fault | 197 | ECC |
| 61 | SDMA VM hole | 199 | compute query status |
| 62 | SDMA ECC | 200 | VM doorbell |
| 63 | SDMA frozen | 201 | FUE |
| 64 | SDMA SRAM ECC | 202 | RLC streaming performance monitor |
| 65 | SDMA semaphore incomplete timeout | 232 | GRBM read timeout |
| 66 | SDMA semaphore wait-fail timeout | 233 | GUI idle |
| 67 | SDMA fence (user queues) | 239 | SQ (shader) interrupt |

Handlers the driver registers: VMC/0 and GFX/0 page faults (section 9.6); IH/0 self-interrupt (used to process the soft ring);
GRBM_CP/181 EOP; GRBM_CP/183, 184, 185 bad opcode, privileged register, privileged instruction; GFX/49 SDMA trap; GFX/67 SDMA fence;
GFX/128 RLC fatal error (RAS); DF/0 ECC; BIF "RAS ATHUB error event" (through `BIF_BX0_BIF_DOORBELL_INT_CNTL`:
`RAS_ATHUB_ERR_EVENT_INTERRUPT_DISABLE`, `_STATUS`, `_CLEAR`).

**CP end-of-pipe (181).** `ring_id` bits [1:0] = pipe, [3:2] = ME (0 gfx, 1 and 2 compute, 3 MES), [6:4] = queue. ME 3 means a
message from the MES firmware: the type is in bits 31:26 of `src_data[0]` (7 = debug message). For ME 0 to 2 the fence of the
kernel queue with that (ME, pipe, queue) is processed; when none matches, `src_data[0]` holds the doorbell offset of the user queue
that signalled (`RELEASE_MEM` with `INT_SEL` and the queue's doorbell offset as context id), and the driver wakes that queue's
fence waiters.

**SDMA trap (49).** `ring_id` bits [3:0] = queue (0 = the kernel ring), bits [7:4] = SDMA instance. **SDMA fence (67).**
`src_data[0]` = the user queue's `SDMA0_QUEUE0_DOORBELL_OFFSET` value; doorbell = value >> 2.

**Privileged-register fault on a user gfx queue.** To find which queue it was, select (ME 0, pipe, queue) from `ring_id` with
`GRBM_GFX_CNTL` and read `CP_RB_DOORBELL_CONTROL`: its offset is the queue's doorbell.

### 14.5 Enabling CP interrupts

| Interrupt | Register | Fields |
|---|---|---|
| EOP of gfx pipe 0 / 1 | `CP_INT_CNTL_RING0` / `CP_INT_CNTL_RING1` | `TIME_STAMP_INT_ENABLE`, `GENERIC0_INT_ENABLE` |
| EOP of compute ME 1 pipe n | `CP_ME1_PIPEn_INT_CNTL` (n = 0 to 3) | `TIME_STAMP_INT_ENABLE`, `GENERIC0_INT_ENABLE` |
| Privileged register, bad opcode | `CP_INT_CNTL_RING0/1` and `CP_ME1_PIPEn_INT_CNTL` | `PRIV_REG_INT_ENABLE`, `OPCODE_ERROR_INT_ENABLE` |
| Privileged instruction | `CP_INT_CNTL_RING0/1` only | `PRIV_INSTR_INT_ENABLE` |
| GUI idle / busy (clock gating) | `CP_INT_CNTL_RING0` | `CNTX_BUSY_INT_ENABLE`, `CNTX_EMPTY_INT_ENABLE`, `CMP_BUSY_INT_ENABLE`, `GFX_IDLE_INT_ENABLE` |
| SDMA trap | `SDMAn_CNTL` | `TRAP_ENABLE` [0] |
| MES debug messages | `CPC_INT_CNTL` (GC seg 0, 0x1E54) with ME 3, pipe 0 selected in `GRBM_GFX_CNTL` | `TIME_STAMP_INT_ENABLE` [26]: the MES delivers its debug-extension messages as an EOP interrupt from ME 3 (14.4). The log buffer itself is set up with a MES `MISC` frame (`SETUP_MES_DBGEXT` sub-opcode, log buffer address and options) |
| KIQ "driver 0" interrupt (legacy compute KIQ) | `CPC_INT_CNTL` and `CP_ME1_PIPEn_INT_CNTL` of the KIQ's pipe | `GENERIC2_INT_ENABLE` [29] |

### 14.6 Disabling

Clear `ENABLE_INTR` and `RB_ENABLE` of each ring, wait 1 ms, then write 0 to the read and write pointers (and the write-back slot).
Disable the doorbell routing in NBIO last.

## 15. Power, clocks, thermal, reset

Clock and voltage control, fan and thermal limits, and the GFXOFF state are owned by the SMU firmware (MP1 13.0.x on Navi 3x and
Phoenix, 14.0.x on GFX11.5); its message protocol and tables are in [FirmwarePspSmu.md](FirmwarePspSmu.md). This section covers the
parts the graphics driver programs directly.

### 15.1 NBIO doorbell routing and setup

Every doorbell write lands in NBIO, which forwards it to the owning block by range:

| Range | NBIO 4.3 (discrete) | NBIO 7.7 / 7.11 (APU) |
|---|---|---|
| CP (gfx, compute, MES) | `S2A_DOORBELL_ENTRY_0_CTRL` = 0x30000007, `S2A_DOORBELL_ENTRY_3_CTRL` = 0x3000000D (GC step 11 in 7.3) | NBIO 7.7 and 7.11.0 to 7.11.3: nothing to write. These NBIO versions use the older `GDC0_BIF_<client>_DOORBELL_RANGE` routing model, whose register set has range registers for SDMA engines, CSDMA, IH, VCN, RLC and (7.11) VPE but **no CP range register at all** (NBIO 7.7 and 7.11 register headers); the CP is the target of every doorbell no range claims, as on every GFX9 and GFX10 part, where no driver ever programs a CP range. NBIO 7.11.4 and 7.11.5: the same two S2A values as NBIO 4.3 (see below) |
| SDMA | instance 0 only: `S2A_DOORBELL_ENTRY_2_CTRL` = `PORT2_ENABLE` 1, `AWID` 0xE, `RANGE_OFFSET` = first SDMA slot, `RANGE_SIZE` = 20 x number of SDMA instances, `AWADDR_31_28` 3 | `GDC0_BIF_CSDMA_DOORBELL_RANGE` `OFFSET`, `SIZE` (written through the PCIe port register space) |
| IH | `S2A_DOORBELL_ENTRY_1_CTRL` (14.3 step 5) | `GDC0_BIF_IH_DOORBELL_RANGE` |
| VCN | `S2A_DOORBELL_ENTRY_4_CTRL` / `_5_CTRL`: `AWID` 4 / 7, `RANGE_SIZE` 8, `AWADDR_31_28` 4 / 7 | (see [VideoCodecs.md](VideoCodecs.md)) |

**NBIO programming models on GFX11.5 / GFX11.7 APUs.** The NBIO version from IP discovery picks one of three register sets:

| NBIO | Model | Doorbell routing | Other differences |
|---|---|---|---|
| 7.11.0 to 7.11.3 | "NBIO 7.11" (like 7.7) | `GDC0_BIF_CSDMA_DOORBELL_RANGE`, `GDC0_BIF_IH_DOORBELL_RANGE` (`OFFSET`, `SIZE`; IH size 2), `GDC0_BIF_VCN0/1_DOORBELL_RANGE` (size 8), `GDC0_BIF_VPE(1)_DOORBELL_RANGE`; no CP write | `BIF_BX1_*` / `BIF_BX_PF1_*` register names; clears bit 23 of `RCC_DEV0_EPF5_STRAP4` at init |
| 7.11.4 | the "NBIF 6.3.1" model with NBIF 4.10 register indices | `GDC_S2A0_S2A_DOORBELL_ENTRY_0..5_CTRL` at NBIO segment 3, dword indices 0x4F0AEB, 0x4F0AED, 0x4F0AEF, 0x4F0AF1, 0x4F0AF3, 0x4F0AF5 (each followed by a `_CTRL1` register); CP entries 0 and 3 = 0x30000007 / 0x3000000D; SDMA entry 2 (enable, AWID 0xE, size 20 x instances, address nibble 3); IH entry 1 (enable, AWID 0, size 8); VCN entry 4 only (AWID 4, size 8, address nibble 4); VPE entry 5 | PCIe indirect pair is `BIF_BX0_PCIE_INDEX/DATA`; revision id from `RCC_STRAP0_RCC_DEV0_EPF0_STRAP0` at index 0x21 (NBIF 4.10); init only clears `RCC_DEV0_EPF2_STRAP2.STRAP_NO_SOFT_RESET_DEV0_F2` |
| 7.11.5 | "NBIO 7.11.5" | `GDC_S2A0_S2A_DOORBELL_ENTRY_n_CTRL` of its own header: CP entries 0 / 3 = 0x30000007 / 0x3000000D; SDMA entry 2 (enable, AWID 0xE, size, address nibble 3); IH entry 1 (enable, AWID 0, **size 2**, nibble 0); VPE entry 5 (enable, AWID 0xF, nibble 0xF) | `BIF_BX1_*`, `BIF_BX_PF1_*` (HDP flush, RSMU index/data, self-ring aperture uses `BIF_BX_PF0_*`); `RCC_STRAP1_RCC_DEV0_EPF0_STRAP0` for the revision; init only clears `STRAP_NO_SOFT_RESET_DEV0_F2`; no NBIO clock gating |

Which GC revision carries which NBIO version is not stated in the code (both come from IP discovery, and a driver must go by the
NBIO version, not the GC version). The kernel's commit history (GitHub mirror of the mainline tree, commit dates) pairs them:
NBIO 7.11.2 support was committed with GC 11.5.3 (2025-02-13), NBIO 7.11.4 with GC 11.5.4 (2026-01-05); NBIO 7.11.5 (2026-08-25)
came after both GC 11.5.6 (2026-06-03) and GC 11.7.0 / 11.7.1 (2026-07-01), so the history does not say which of them it belongs
to. The code agrees with the first two pairings: 7.11.4 is the only NBIF-model version in the soc21 (GFX11) clock-gating list, and
GC 11.5.4 is the only GFX11.5 part whose display code takes the newer path. Expected pairing therefore: 7.11.2 with GC 11.5.3,
7.11.4 with GC 11.5.4, 7.11.5 with GC 11.5.6 or 11.7.x. Sources: `nbio_v7_11.c`, `nbif_v6_3_1.c`, `nbio_v7_11_5.c`,
`amdgpu_discovery.c`, `soc21.c`, the commit logs of `soc21.c` and `nbio_v7_11_5.c`.

`S2A_DOORBELL_ENTRY_n_CTRL` fields: `PORTn_ENABLE` [0], `AWID` [5:1], `FENCE_ENABLE` [6], `RANGE_OFFSET` [16:7], `RANGE_SIZE` [24:17],
`64BIT_SUPPORT_DIS` [25], `NEED_DEDUCT_RANGE_OFFSET` [26], `DROP_EN` [27] (not in the NBIO 4.3 header; present in NBIF 6.3.1,
NBIF 7.10, NBIO 6.3.2 and 7.11.5), `AWADDR_31_28` [31:28]. Decoding the two fixed CP values: 0x30000007 = enable, AWID 3,
offset 0, size 0, address nibble 3; 0x3000000D = enable, AWID 6, offset 0, size 0, address nibble 3. Every driver generation that
has S2A routing writes the same constants for the CP and never a non-zero CP size: NBIO 4.3, NBIF 6.3.1 / NBIO 7.11.4 and NBIO 7.11.5
write 0x30000007 to entry 0 and 0x3000000D to entry 3; NBIF 7.10 writes the same two values to entries 0 and 1 (its IH is on
entry 3); NBIO 6.3.2 writes only entry 0 and adds `_CTRL1` = 3. The SDMA, IH, VCN and VPE entries always get a real offset and size.
NBIO 6.3.2's `_CTRL1` = 3
(`TARGET_PORT_TYPE` [1:0] = 3; `_CTRL1` also has `TARGET_DIEID` [3:2], `TARGET_PORT_ID` [5:4], `OVERRIDE_POISON_DATA` [6],
`4K_PAGE_DECODE_DISABLE` [7]). The pattern indicates that the CP entries are not range matches but the catch-all routes of the two CP ports (AWID 3
and AWID 6) for doorbells outside every sized range (the CP owns indices 0x000 to 0x0FF, 4.1); no source states the hardware rule
for size 0, so a driver writes the two constants exactly (section 19).

Other NBIO duties: the HDP flush ("host data path" write-back of CPU writes before the GPU reads them) uses `BIF_BX_PF_GPU_HDP_FLUSH_REQ`
and `_DONE` with one bit per client: CP0 to CP9, SDMA0, SDMA1 (bit numbers in [AmdgpuCore.md](AmdgpuCore.md)); the register hole
that user space maps for HDP flushes is at byte 0x80000 - page size (only without SR-IOV and with 4 KiB pages; otherwise the offset
of `BIF_BX_DEV0_EPF0_VF0_HDP_MEM_COHERENCY_FLUSH_CNTL`). The VRAM size in MiB is readable from NBIO (`get_memsize`); after a reset it
reads 0xFFFFFFFF until the chip is back.

HDP 6 clock gating (when the chip has HDP LS, DS or SD flags): force `HDP_CLK_CNTL.RC_MEM_CLK_SOFT_OVERRIDE` (bit 27) = 1 (register
0xD8, or 0xD5 on HDP 6.1.0); clear all of `HDP_MEM_POWER_CTRL` (0xD4) `ATOMIC_MEM_POWER_CTRL_EN` [0], `_LS_EN` [1], `_DS_EN` [2],
`_SD_EN` [3], `RC_MEM_POWER_CTRL_EN` [16], `RC_MEM_POWER_LS_EN` [17], `_DS_EN` [18], `_SD_EN` [19]; when enabling set exactly one
mode (SD preferred, then LS, then DS) for both ATOMIC and RC plus both `_CTRL_EN` bits; finally clear the clock override.

ATHUB 3 clock gating: `ATHUB_MISC_CNTL` (index 0x75; 0xD7 on ATHUB 3.0.1, 0xD8 on 3.3.0 and 3.4.2) `CG_ENABLE` [6] (MGCG),
`CG_MEM_LS_ENABLE` [7] (LS). MMHUB 3 clock gating: `MM_ATC_L2_MISC_CG` (0x6CD) `ENABLE` [18] and `MEM_LS_ENABLE` [19].

### 15.2 RLC safe mode

Registers that the RLC also writes (clock and power gating controls) may only be changed while the RLC is in "safe mode":

1. Enter: write `RLC_SAFE_MODE` (segment 1, 0x0980) = `CMD` [0] = 1 | `MESSAGE` [4:1] = 1, i.e. 0x3.
2. Poll `RLC_SAFE_MODE` every microsecond until `CMD` reads 0 (usec timeout).
3. Make the changes.
4. Exit: write `RLC_SAFE_MODE` = `CMD` 1 with `MESSAGE` 0 (0x1). The driver does not wait for the exit.

### 15.3 GFX clock and power gating

Clock-gating and power-gating support flags per chip (the driver enables only these; `soc21.c`). Abbreviations: CGCG/CGLS coarse
grain clock gating / light sleep, 3D = the `_3D` variants, MGCG medium grain, FGCG fine grain, RFGCG repeater fine grain, PERF
performance-counter clock, MC = MMHUB, LS/DS/SD = light sleep / deep sleep / shut down of memories.

| GC | Clock gating | Power gating |
|---|---|---|
| 11.0.0 (Navi 31) | GFX CGCG, CGLS, MGCG, RFGCG, FGCG, PERF; VCN MGCG, JPEG MGCG; ATHUB MGCG, LS; MC MGCG, LS; IH CG; HDP SD (3D CGCG/CGLS deliberately left off) | VCN, VCN DPG, JPEG, ATHUB, MMHUB |
| 11.0.2 (Navi 33) | as 11.0.0 without MC MGCG/LS | VCN, VCN DPG, JPEG, ATHUB, MMHUB |
| 11.0.3 (Navi 32) | GFX CGCG, CGLS, RFGCG, MGCG; VCN MGCG, JPEG MGCG; HDP SD; ATHUB MGCG, LS | VCN, VCN DPG, JPEG |
| 11.0.1, 11.0.4 (Phoenix 1 / 2) | GFX CGCG, CGLS, MGCG, FGCG, RFGCG, PERF; MC MGCG, LS; HDP MGCG, LS; ATHUB MGCG, LS; IH CG; BIF MGCG, LS; VCN MGCG, JPEG MGCG | GFX PG, VCN, VCN DPG, JPEG |
| 11.5.0, 11.5.2, 11.5.3, 11.5.4 | GFX CGCG, CGLS, MGCG, FGCG, RFGCG, PERF, 3D CGCG, 3D CGLS; MC MGCG, LS; HDP LS, DS, SD; ATHUB MGCG, LS; IH CG; BIF MGCG, LS; VCN MGCG, JPEG MGCG | GFX PG, VCN, VCN DPG, JPEG, JPEG DPG |
| 11.5.1 (Strix Halo) | as 11.5.0 | GFX PG, VCN, VCN DPG, JPEG (no JPEG DPG) |
| 11.5.6 | as 11.5.0 without VCN and JPEG MGCG | GFX PG only |
| 11.7.0, 11.7.1 | as 11.5.0 | GFX PG, VCN, VCN DPG, JPEG |

Enabling GFX clock gating (all inside RLC safe mode; register fields in the KernelRegisters companion):

1. **Coarse grain (CGCG / CGLS):** clear `GFXIP_CGCG_OVERRIDE`, `GFXIP_CGLS_OVERRIDE` and `GFXIP_GFX3D_CG_OVERRIDE` in
   `RLC_CGTT_MGCG_OVERRIDE` (seg 1, 0x4C48). `RLC_CGCG_CGLS_CTRL` (0x4C49): `CGCG_GFX_IDLE_THRESHOLD` = 0x36, `CGCG_EN` = 1,
   `CGLS_REP_COMPANSAT_DELAY` = 0xF, `CGLS_EN` = 1; the same in `RLC_CGCG_CGLS_CTRL_3D` for 3D CGCG/CGLS. Then
   `CP_RB_WPTR_POLL_CNTL`: `POLL_FREQUENCY` = 0x100, `IDLE_POLL_COUNT` = 0x90; enable the GUI-idle interrupts in `CP_INT_CNTL`
   (`CNTX_BUSY`, `CNTX_EMPTY`, `CMP_BUSY`, `GFX_IDLE`); set `CGCG_INT_ENABLE` in `SDMA0_RLC_CGCG_CTRL` and `SDMA1_RLC_CGCG_CTRL`.
   Disable reverses each step (overrides set, enables cleared).
2. **Medium grain (MGCG):** clear `GRBM_CGTT_SCLK_OVERRIDE`, `RLC_CGTT_SCLK_OVERRIDE` and `GFXIP_MGCG_OVERRIDE` in
   `RLC_CGTT_MGCG_OVERRIDE` (set them to disable).
3. **Repeater fine grain:** clear `GFXIP_REPEATER_FGCG_OVERRIDE`. **SRAM fine grain (FGCG):** clear `GFXIP_FGCG_OVERRIDE`.
4. **Performance-counter clock:** clear `PERFMON_CLOCK_STATE` in `RLC_PERFMON_CLK_CNTL` to let the counters' clock gate (set to
   keep it running while profiling).
5. Leave safe mode.

Power gating: `RLC_PG_CNTL.GFX_POWER_GATING_ENABLE` turns RLC-controlled GFX power gating on (APUs); on the APUs 11.0.1, 11.0.4,
11.5.x and 11.7.x also write `RLC_PG_DELAY_3` = 0x1388. GFXOFF (powering GFX down when idle) is driven by the SMU: the driver allows
or disallows it with SMU messages and must disallow it before touching GC registers from the CPU. `RLC_PG_CNTL.SMU_HANDSHAKE_DISABLE`
(bit 23) = 1 stops the RLC from handing GFX power control to the SMU (used when GFXOFF is disabled).

Common blocks (NBIO 4.3.0/4.3.1/7.7.0/7.7.1/7.11.0 to 7.11.4): NBIO medium-grain clock gating through `CPM_CONTROL` (`LCLK_DYN_GATE_ENABLE`,
`TXCLK_DYN_GATE_ENABLE`, `TXCLK_LCNT_GATE_ENABLE`, `TXCLK_REGS_GATE_ENABLE`, `TXCLK_PRBS_GATE_ENABLE`, `REFCLK_REGS_GATE_ENABLE`),
light sleep through `PCIE_CNTL2.SLV_MEM_LS_EN`, and HDP gating (15.1). LSDMA 6.0.0 and 6.0.2 memory power gating: section 13.2.

### 15.4 Reset

**Choosing a method** (by the SMU / MP1 version):

| MP1 version | Default method |
|---|---|
| 13.0.0, 13.0.7, 13.0.10 (Navi 3x discrete) | mode 1 (whole-chip reset through the SMU, or the PSP if the SMU cannot) |
| 13.0.4, 13.0.11, 14.0.0, 14.0.1, 14.0.4, 14.0.5, 15.0.0, 15.0.5, 15.0.9 (APUs) | mode 2 (GFX-only reset through the SMU) |
| other | BACO (bus active, chip off) if supported, else mode 1 |

**Mode 1:** set the "engine hung" flag in the BIOS scratch register, clear PCI bus mastering, save PCI config space, ask the SMU (or
PSP) for a mode-1 reset, restore config space, then poll the NBIO memory-size register every microsecond until it no longer reads
0xFFFFFFFF; clear the hung flag. Everything must then be re-initialised from section 7.1.

**GFX soft reset** (recover the gfx engine without a chip reset):

1. Enter RLC safe mode; disable the busy/idle interrupts in `CP_INT_CNTL`.
2. For every compute queue: select it, `CP_HQD_DEQUEUE_REQUEST` = 2, `SPI_COMPUTE_QUEUE_RESET` = 1. For every gfx queue:
   `CP_GFX_HQD_DEQUEUE_REQUEST` = 1. Select (0, 0, 0) again.
3. Take the CP index mutex: write `CP_GFX_INDEX_MUTEX` = `REQUEST` [0] 1 | `CLIENTID` [3:1] 4 and read back until it equals the
   written value.
4. `CP_VMID_RESET` = 0xFFFFFFFE (all VMIDs except 0); read it back 3 times.
5. Release the mutex: write `CP_GFX_INDEX_MUTEX` = `REQUEST` 0 | `CLIENTID` 4 (0x8) and read back until the value is no longer
   0x9 (`REQUEST` 1 with client 4); another value means unlocked or taken by the firmware. Both acquire and release retry every
   microsecond up to the usec timeout.
6. Poll until every `CP_HQD_ACTIVE` and `CP_GFX_HQD_ACTIVE` reads 0.
7. `GRBM_SOFT_RESET` (read-modify-write): set `SOFT_RESET_CP`, `SOFT_RESET_GFX`, `SOFT_RESET_CPF`, `SOFT_RESET_CPC`,
   `SOFT_RESET_CPG`; then read it again and clear the same five bits. The reference driver puts no delay between the two writes.
8. `CP_SOFT_RESET_CNTL.CMP_HQD_REG_RESET` = 1; `CP_ME_CNTL` = 0; `CP_MEC_RS64_CNTL` = 0 (halts all CP firmware).
9. Poll `CP_VMID_RESET` until 0; re-enable the interrupts; leave safe mode.
10. Restart the CP (7.3 step 14), then send the MES a `RESUME` frame (10.2) for all queues: the soft reset also stopped the
    scheduler's queues.

Idle test: `GRBM_STATUS.GUI_ACTIVE` = 0.

**Per-queue reset (MMIO path).**

- Gfx queue: enter safe mode; take the CP index mutex; select the queue with `GRBM_GFX_CNTL`; for a user queue read its VMID from
  `CP_GFX_HQD_VMID`; `GRBM_GFX_INDEX` = `SE_BROADCAST_WRITES` (0x80000000); `CP_VMID_RESET` = `RESET_REQUEST` (1 << vmid) |
  `PIPE0_QUEUES` or `PIPE1_QUEUES` (1 << queue); poll `CP_GFX_HQD_ACTIVE` bit 0 until 0; release the mutex; leave safe mode.
- Compute queue: select it; `CP_HQD_DEQUEUE_REQUEST` = 2; `SPI_COMPUTE_QUEUE_RESET` = 1; poll `CP_HQD_ACTIVE` until 0.
- SDMA queue: `SDMAn_QUEUE_RESET_REQ` = 1 << queue, poll until it reads 0; then restart the queue's ring (10.7).
- If a gfx queue reset fails, reset the whole gfx pipe: in `CP_ME_CNTL` set `PFP_PIPEn_RESET` and `ME_PIPEn_RESET`, then clear them;
  poll `CP_VMID_RESET` bit (16 + 8 x pipe + queue) and `CP_GFX_HQD_ACTIVE` until clear; then for each other kernel queue on that
  pipe: preempt, wait until inactive, restore its MQD from the saved copy and map it again. Compute pipe reset: RS64 firmware:
  set `MEC_PIPEn_RESET` in `CP_MEC_RS64_CNTL`, write `CP_HQD_ACTIVE` = 0 and `CP_HQD_DEQUEUE_REQUEST` = 0 for each queue of the pipe,
  clear the reset bit; F32 firmware: `CP_MEC_CNTL.MEC_ME1_PIPEn_RESET` / `MEC_ME2_PIPEn_RESET`.

**Per-queue reset (MES path).** Normally kernel and user queues are reset with the MES `RESET` frame (10.2), and hung queues are
found with `RESET` in "hang detect only" or "detect then reset" mode: the firmware writes the doorbell offsets of the hung queues to
an array whose address the frame carries. The kernel SDMA queues are reset through the MES with MMIO allowed (`use_mmio`).

**SDMA engine soft reset:** halt the queues; for each instance set `SDMAn_FREEZE.FREEZE`, set `HALT` and `TH1_RESET` in
`SDMAn_F32_CNTL`, write `SDMAn_QUEUE0_PREEMPT` = 0, wait 100 us; `GRBM_SOFT_RESET` = `SOFT_RESET_SDMA0` << instance, read back,
wait 100 us, write 0, read back, wait 100 us; then restart SDMA (10.7).

### 15.5 PCIe ASPM on NBIO 4.3 (PCIe IP 7.4.0 or 7.6.0 only)

1. `PCIE_LC_CNTL`: clear `LC_L1_INACTIVITY` and `LC_L0S_INACTIVITY`, set `LC_PMI_TO_L1_DIS`.
2. `PCIE_LC_CNTL7`: set `LC_NBIF_ASPM_INPUT_EN`. `PCIE_LC_CNTL3`: set `LC_DSC_DONT_ENTER_L23_AFTER_PME_ACK`.
3. `RCC_BIF_STRAP3`: clear `STRAP_VLINK_ASPM_IDLE_TIMER` and `STRAP_VLINK_PM_L1_ENTRY_TIMER`. `RCC_BIF_STRAP5`: clear
   `STRAP_VLINK_LDN_ENTRY_TIMER`.
4. `BIF_CFG_DEV0_EPF0_DEVICE_CNTL2`: clear `LTR_EN`. `BIF_CFG_DEV0_EPF0_PCIE_LTR_CAP` = 0x10011001.
5. `PSWUSP0_PCIE_LC_CNTL2`: set `LC_ALLOW_PDWN_IN_L1` and `LC_ALLOW_PDWN_IN_L23`, clear `LC_RCV_L0_TO_RCV_L0S_DIS`.
6. `PCIE_LC_CNTL4`: set `LC_L1_POWERDOWN`. `PCIE_LC_RXRECOVER_RXSTANDBY_CNTL`: set `LC_RX_L0S_STANDBY_EN`.
7. LTR (when the bridge supports it): 7.2 step 1.
8. `RCC_BIF_STRAP3` |= 0x5DE0 << `ASPM_IDLE_TIMER` shift, 0x10 << `PM_L1_ENTRY_TIMER` shift; `RCC_BIF_STRAP5` |= 0x10 <<
   `LDN_ENTRY_TIMER` shift.
9. `PCIE_LC_CNTL`: `LC_L0S_INACTIVITY` = 0, `LC_L1_INACTIVITY` = 9, clear `LC_PMI_TO_L1_DIS`.
10. `PCIE_LC_CNTL3`: clear `LC_DSC_DONT_ENTER_L23_AFTER_PME_ACK`.

### 15.6 Clocks and timestamps

- GPU timestamp: read `GOLDEN_TSC_COUNT_UPPER`, then `GOLDEN_TSC_COUNT_LOWER`, then `UPPER` again; if the two upper values differ,
  read `LOWER` again and use the second upper value (SMUIO block; segment 1 indices 0x30 / 0x31 with SMUIO 15.0.0). Under SR-IOV
  use `CP_MES_MTIME_HI` / `LO` instead.
- Reference clock ("xclk"): the value from the firmware info table; APUs whose reference is 100 MHz actually run at 99.81 MHz and
  must report that.
- DIDT registers are reached through the `DIDT_IND_INDEX` / `DIDT_IND_DATA` pair.
- User space may read these registers through the kernel (`AMDGPU_INFO_READ_MMR_REG`): `GRBM_STATUS`, `GRBM_STATUS2`,
  `GRBM_STATUS_SE0` to `SE3`, `SDMA0_STATUS_REG`, `SDMA1_STATUS_REG`, `CP_STAT`, `CP_STALLED_STAT1` to `3`, `CP_CPF_BUSY_STAT`,
  `CP_CPF_STALLED_STAT1`, `CP_CPF_STATUS`, `CP_CPC_BUSY_STAT`, `CP_CPC_STALLED_STAT1`, `CP_CPC_STATUS`, `GB_ADDR_CONFIG`.

## 16. Quirks and workarounds

### 16.1 Golden registers

Applied once in GC hardware init (7.3 step 7) as read-modify-write triples (register, AND mask, OR value), not under SR-IOV:
on GC 11.0.1 and 11.0.4 first the `gc_11_0_1` list, then on **every** GFX11 chip the `gc_11_0` list. Both lists are in
[Navi3x.GoldenRegisters.md](Navi3x.GoldenRegisters.md). Where the mask is 0xFFFFFFFF the value is written directly.

### 16.2 TCP harvest

The kernel's TCP (texture cache per pipe) harvest step is an empty function on GFX11 (and on GFX12): nothing is written. On GFX10 the
step existed only for GC 10.1.x (Navi 10, 12, 14) and was already skipped for every GFX10.3 chip. What it did there, for each SE and
SA with inactive WGPs (selected through `GRBM_GFX_INDEX`), was set two TCP bits per inactive WGP and one SQC bit per inactive WGP in
`GCRD_SA_TARGETS_DISABLE` (TCP bits [2k+1:2k], SQC bits from 2 x WGPs-per-SA), and the TCP and SQC bits in
`UTCL1_UTCL0_INVREQ_DISABLE`, keeping the GL1C, RMI and SQG bits above them.

GFX11 still has the target registers: `UTCL1_UTCL0_INVREQ_DISABLE` (segment 1 index 0x1984, 32 bits), `GCRD_SA0_TARGETS_DISABLE`
(0x1987) and `GCRD_SA1_TARGETS_DISABLE` (0x1989), at the same indices on GC 11.0.0, 11.0.3 and 11.5.0; the two GCRD registers
are 19 bits [18:0] wide on GC 11.0.0 and 11.0.3 and 16 bits [15:0] on GC 11.5.0. The mainline
driver leaves them as the RLC and firmware set them, and the active TCP set follows the WGP masks of 7.6. Whether the RLC fills them
on harvested chips is the hardware test listed in section 19.

### 16.3 Hardware bugs that drivers work around (from Mesa)

| Bug | Chips | Workaround |
|---|---|---|
| Attribute-ring reuse | GFX11, GFX11.5 | the hardware starts culling when all exports are done, not when all waves of the NGG workgroup end; if every primitive is culled it frees the workgroup's attribute-ring space while attribute stores may still be in flight, so two workgroups can share it. Shaders issue the attribute stores and wait for them before the last export (compiler) |
| Export conflict | GFX11 (not 11.5) | a driver state rule, not a compiler one (Mesa flag `has_export_conflict_bug`): when the draw uses 1 coverage sample and blending is enabled on at least one colour target that is written, set `DB_SHADER_CONTROL` (0x2880C) `OVERRIDE_INTRINSIC_RATE_ENABLE` [25] = 1 and `OVERRIDE_INTRINSIC_RATE` [28:26] = 2. Re-evaluate when blend enables, the sample count or polygon/line smoothing (which raises the coverage sample count) change. RADV skips it when POPS (fragment-shader interlock) already programs the override. Neither Mesa driver, nor any other source searched, says what the conflict is in hardware; the rule above is complete for a driver |
| Multi-part shader waits | GFX11 | the compiler adds waits in shaders built from several parts (Mesa flag `needs_llvm_wait_wa`) |
| Perf-counter stop | GFX11 | never send the `PERFCOUNTER_STOP` event |
| `DRAW_OPAQUE` | GFX11.5 | the GE can compute a wrong index count for back-to-back opaque draws (draw-transform-feedback) when the `DRAW_OPAQUE` registers change within 5 cycles on different contexts; emit 3 `SQ_NON_EVENT` events after each `DRAW_OPAQUE` draw packet |
| SMEM on a null PRT page | GFX11 and 11.5 except GFX1156 | a scalar memory load from an unmapped ("NULL") sparse page raises a VM fault and hangs the GPU; never let scalar loads touch unbacked sparse pages |
| Navi 33 cache sizes | Navi 33 | Mesa overrides the reported TCP size to 32 KiB and GL1 to 256 KiB |

Other Mesa limits: 768 wave64 VGPRs per SIMD on Navi 31, Navi 32 and Strix Halo, 512 on the other GFX11 chips (when the kernel does
not report it); ray-tracing hardware version 2.0; peak FLOPs estimate = 256 x CUs x MHz x 10^6.

### 16.4 Register shadowing for kernel gfx queues

The CP can save and restore all gfx context registers to a "shadow" buffer on preemption (`SET_Q_PREEMPTION_MODE`, 10.5). For
kernel queues it is **off** on GFX11 (for performance): Mesa replays its full preamble after every context switch instead. User gfx
queues always provide a shadow buffer (73728 bytes, 256-byte aligned) and a CSA (firmware work area, 484 bytes, 256-byte aligned)
in their MQD extras (section 17).

### 16.5 Kernel-side notes

- With RS64 CP firmware, with TMZ (protected content) or with kernel queues disabled, the kernel uses one gfx ring; otherwise two
  (one per gfx pipe).
- The IMU runs in "mission mode" on APUs and "debug mode" on discrete chips (8.3).
- `amdgpu_user_queue` setting: -1 or 0 = kernel queues only; 1 = kernel and user queues; 2 = user queues only.
- After the MES is up the kernel stops using its own KIQ ring and maps everything through MES frames.
- Under SR-IOV `SET_HW_RESOURCES.oversubscription_timer` = 50 and the MES info context lives in the resource page + 4 KiB.

## 17. Kernel-to-user interface

The generic amdgpu interface (buffer objects, VA mapping, command submission, the info query) is in [AmdgpuCore.md](AmdgpuCore.md)
and its structure layouts in [AmdgpuCore.Uapi.md](AmdgpuCore.Uapi.md). GFX11-specific parts:

### 17.1 Device information

The `AMDGPU_INFO_DEV_INFO` reply carries, for GFX11: `tcp_cache_size`, `num_sqc_per_wgp`, `sqc_data_cache_size`,
`sqc_inst_cache_size`, `gl1c_cache_size`, `gl2c_cache_size`, `mall_size`, `enabled_rb_pipes_mask_hi`, the gfx shadow sizes
(`shadow_size` 73728, `shadow_alignment` 256, `csa_size` 484, `csa_alignment` 256) and `userq_ip_mask` (which engines accept user
queues). `AMDGPU_INFO_UQ_FW_AREAS` returns per engine the sizes user space must allocate for a queue's extra areas: gfx shadow and
CSA (above), compute EOP buffer (2048 bytes), SDMA CSA (32 bytes).

### 17.2 User queues

Ioctls `DRM_AMDGPU_USERQ` (0x16), `DRM_AMDGPU_USERQ_SIGNAL` (0x17), `DRM_AMDGPU_USERQ_WAIT` (0x18). Creating a queue
(`AMDGPU_USERQ_OP_CREATE` = 1; free = 2):

| Input | Meaning |
|---|---|
| `ip_type` | GFX, COMPUTE or DMA |
| `doorbell_handle`, `doorbell_offset` | a doorbell buffer object of the process (one page) and the 32-bit slot in it the queue uses; the kernel turns the pair into the absolute doorbell offset. Mesa uses slot 0x08D for gfx, 4 for compute and 0x100 for SDMA |
| `flags` | priority [1:0] (0 normal-low, 1 low, 2 normal-high, 3 high; high needs privileges) mapped to MES NORMAL, LOW, MEDIUM, HIGH; `SECURE` [2] for a TMZ queue |
| `queue_va`, `queue_size` | ring buffer GPU address and size in bytes (a multiple of 256 bytes; Mesa uses 64 KiB) |
| `rptr_va` | where the hardware writes the ring's read pointer |
| `wptr_va` | the 64-bit write-pointer word user space updates; its page is mapped into the GART so the MES can read it (at most one page) |
| `mqd`, `mqd_size` | per-engine extras: gfx `{shadow_va, csa_va}` (16 bytes), compute `{eop_va}` (8 bytes, 2 KiB EOP buffer), SDMA `{csa_va}` (8 bytes) |

What the kernel does with it: validates every VA against the process's mappings, allocates the MQD and fills it from these values
(10.3) plus `fence_address` = a kernel-owned 64-bit fence slot (read-only to the process), allocates a 4 KiB process context page (once
per process) and a gang context page (per queue), and maps the queue with MES `ADD_QUEUE` (10.2: process quantum 100000, gang
quantum 10000, `queue_size` in dwords, `wptr_addr` = the GART address of the write-pointer page).

Submitting work on a user queue (what Mesa writes into the ring, gfx and compute):

1. GFX11.5 gfx queues only: a `COND_EXEC` whose skip count is patched at the end with the job length | `EXEC_USERQ_OVERRULE_CMD`, so
   that a job can be skipped as a whole after a preemption.
2. For dependencies: `FENCE_WAIT_MULTI` (0xD1) with body dword 0 = `ENGINE_SEL` 1 | `POLL_INTERVAL` 4 | `PREEMPTABLE` 1 and then
   4 dwords per fence (address low, high, 64-bit value low, high); at most 32 fences per packet on discrete chips, 4 on APUs.
3. `HDP_FLUSH` (0x95), body 0.
4. The user's IB: `INDIRECT_BUFFER` with `INHERIT_VMID` (PFP form on gfx; MEC form plus `VALID` on compute).
5. `RELEASE_MEM` writing the 64-bit job sequence number to the queue's user-visible fence (event `CACHE_FLUSH_AND_INV_TS_EVENT`,
   index 5, `GLM_WB`, `GLM_INV`, `GL2_WB`, `SEQ`, cache policy 3, `DATA_SEL` 2).
6. `PROTECTED_FENCE_SIGNAL` (0xD0), body 0: the CP writes the queue's monotonic read pointer to the kernel fence slot from the MQD
   (`fence_address`); this is the value the kernel's `USERQ_WAIT` returns for other queues to wait on.
7. Store the new write pointer (in dwords, 64-bit) to the write-pointer word, then write it to the doorbell (64-bit).

SDMA user queues use the SDMA fence-wait and fence packets instead and pad so that the packet ends on an 8-dword boundary. The kernel
learns that a user queue finished work from the EOP interrupt carrying its doorbell offset (14.4).

`USERQ_SIGNAL` attaches a kernel fence to buffer objects and syncobjs for the job just submitted; `USERQ_WAIT` returns, for a set of
syncobjs and buffers, the list of (fence address, value) pairs to put in `FENCE_WAIT_MULTI`. Structures:
[AmdgpuCore.Uapi.md](AmdgpuCore.Uapi.md).

### 17.3 Kernel queues

Command submission through the kernel (`DRM_AMDGPU_CS`) works as on GFX10: the kernel wraps the IB as in 10.5. Mesa does not use
`CLEAR_STATE` and rebuilds state from its preamble (11.7). The user-readable registers are listed in 15.6.

## 18. Implementation checklist

1. Match vendor 0x1002 display-class devices, map the register, doorbell and VRAM BARs, read IP discovery and select the GC 11
   paths by version (section 1).
2. Common init: ASPM, NBIO straps and FB enable, HDP remap, doorbell aperture (7.2); reset first if the PSP left the chip dirty.
3. GMC: locate VRAM, set up the GART and MMHUB (section 9).
4. IH rings, NBIO IH doorbell range, interrupt routing (14.3).
5. PSP and SMU bring-up and firmware loading ([FirmwarePspSmu.md](FirmwarePspSmu.md)), or the RLC backdoor auto-load path with the
   IMU (sections 8.3 to 8.5).
6. GC init (7.3): wait for boot-load completion, decode `GB_ADDR_CONFIG`, GFXHUB, golden registers (16.1), constants, SH_MEM
   apertures, GDS, CP doorbell routing, RLC resume with the clear-state buffer (11.2).
7. CP firmware start (8.7 or 8.8) and MES start (7.5); send `SET_HW_RESOURCES` (and `_1`).
8. Map the kernel compute and gfx queues through the MES (10.4) and test them (10.6); emit the clear-state sequence on gfx ring 0.
9. SDMA 6 rings and test (10.7).
10. Enable CP interrupts (14.5), then clock and power gating in RLC safe mode (15.2, 15.3).
11. Implement the fence path (`RELEASE_MEM` + EOP interrupt), VM switches and TLB flushes (9.5), and the page-fault handler (9.6).
12. Implement resets: per-queue (MES `RESET` or MMIO), soft reset, mode 1 / mode 2 by MP1 version (15.4).
13. For user space: surfaces with the GFX11 swizzle modes and equations (11.3, [Navi3x.Swizzle.md](Navi3x.Swizzle.md)), DCC rules,
    descriptors (11.4), attribute, tessellation and scratch rings (11.5), PWS barriers (11.6), the state preamble (11.7), and the
    shader ISA ([GcnShaderIsa.md](GcnShaderIsa.md)).
14. Optional: user queues (17.2), register shadowing (16.4), LSDMA (13.2).

## 19. Open gaps

What no source answers, grouped by what it would take to settle. Each entry says what was searched and how to settle it.

### Hardware internals a driver does not need

- **What the S2A doorbell entry with `RANGE_SIZE` = 0 means in hardware, and what the AWID values name (15.1).** Searched: every
  NBIO/NBIF file of the kernel (4.3, 6.3.1, 6.3.2, 7.10, 7.11.5), their register headers (field names only), Mesa, libdrm, the web.
  A driver does not need it: the rule (write 0x30000007 to entry 0 and 0x3000000D to entry 3, exactly) is complete. To learn the
  meaning on a Navi 31 or Navi 33: after bring-up, read `S2A_DOORBELL_ENTRY_0_CTRL` and `_3_CTRL` (NBIO 4.3) to see what the firmware
  left; then give entry 0 a range that covers only the MES scheduler doorbell (`RANGE_OFFSET` 0x16, `RANGE_SIZE` 2, in the 32-bit slot
  units the SDMA entry uses) and ring that doorbell and a user compute queue doorbell (index 0x10, slot 0x20). If only the MES doorbell
  still reaches the CP, size 0 means "match everything not claimed by another entry"; if both still reach it, the entry is not a range
  match. Restore the constants afterwards.
- **Why GFX11 has the export conflict that the `DB_SHADER_CONTROL` override works around (16.3).** Searched: Mesa (radeonsi, RADV,
  `ac_gpu_info.c`), Linux, the web. A driver does not need it: the state rule of 16.3 is complete.

### Needs a hardware test

The sources document or strongly imply the expected behaviour; only hardware can confirm it. In every case the driver selects its
programming model from the discovery versions, so it works whatever the outcome.

- **Hawk Point GC revisions (1.1).** Expected: device 0x1900 ("HawkPoint1", Radeon 780M/760M) reports GC 11.0.1 and device 0x1901
  ("HawkPoint2", Radeon 740M) reports GC 11.0.4 in IP discovery, and both report silicon revisions that give Phoenix 1 / Phoenix 2
  external revisions. Test: on a Ryzen 8040 laptop, read the GC version from the discovery table and `STRAP_ATI_REV_ID_DEV0_F0`.
- **GC revision of device 0x1902 ("Krackan2", Radeon 820M / 840M; [Navi3x.PciIds.md](Navi3x.PciIds.md)).** No source names it
  (searched: Linux, Mesa, libdrm, pci.ids file and online database, the web). Test: read the GC version from IP discovery on such a
  part.
- **Which GC revisions carry VCN 5.3.0 (1.2).** The commit history ties it to GC 11.7.0 / 11.7.1 (JPEG DPG commit); whether GC 11.5.4
  also has it is open. Test: read the VCN version from IP discovery on a GC 11.5.4 and a GC 11.7.x part.
- **NBIO version per GC revision (15.1).** Expected from the commit history: NBIO 7.11.2 with GC 11.5.3, 7.11.4 with GC 11.5.4,
  7.11.5 with GC 11.5.6 or 11.7.x. Test: read both versions from IP discovery on each part.
- **IMU RLC RAM address flags (8.5).** Expected: 0xE0000000 = broadcast to all SE, SA and instances in `GRBM_GFX_INDEX` bit
  positions, 0 = SE 0 / SA 0 / instance 0. Test on a Navi 31 with backdoor auto-load: add one entry for an instanced register (for
  example a per-SE `SPI_` or `TA_` register whose segment base + index is below 0x10000, so that it cannot overlap bit 16) with flags
  0x00010000 (SE 1, no broadcast) and a recognisable value; after GFX power-up read the register through `GRBM_GFX_INDEX` from SE 0
  and SE 1. The value only on SE 1 confirms the encoding; on both, the bits are ignored or mean something else. Copying the tables as
  given is correct either way.
- **TCP harvest on harvested chips (16.2).** Expected (mainline behaviour since GFX10.3): the RLC or firmware programs
  `GCRD_SA0/1_TARGETS_DISABLE` and `UTCL1_UTCL0_INVREQ_DISABLE` itself. Test on a harvested part (Navi 32 RX 7700, Navi 31 RX 7900 GRE,
  Phoenix 2): after RLC start, for each SE and SA read the three registers and the inactive WGP mask (7.6). Bits set for exactly the
  inactive WGPs mean nothing is needed; all-zero registers with inactive WGPs mean the driver should apply the GFX10 rule of 16.2.
- **CP doorbell routing on NBIO 7.7 and 7.11.0 to 7.11.3 (15.1).** Expected: doorbells not claimed by a `GDC0_BIF_*_DOORBELL_RANGE`
  reach the CP (no CP range register exists). Implied by the mainline driver, which runs MES gfx and compute queues on Phoenix and
  Strix with no CP routing write; a direct test is to ring a user compute queue doorbell after bring-up and see the queue advance.
- Nothing in this document has been checked on hardware; it is derived from the Linux (21eda3ea) and Mesa (3a97c266) sources and the
  further sources of section 2.

### Covered by other documents

- Display (DCN) programming: [DisplayCore.md](DisplayCore.md). Video decode and encode (VCN, JPEG, VPE): [VideoCodecs.md](VideoCodecs.md).
  PSP firmware loading and SMU messages: [FirmwarePspSmu.md](FirmwarePspSmu.md). This document gives only the versions that select
  them (1.2).
