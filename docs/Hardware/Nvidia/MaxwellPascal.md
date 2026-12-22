# NVIDIA Maxwell and Pascal (GM10x, GM20x, GP10x)

This document covers what a driver must do differently on Maxwell and Pascal GPUs compared with Kepler: signed firmware and
secure boot (ACR), the PGRAPH, FIFO and memory-management changes, and the graphics, compute, copy and channel classes. Subsystems
that work the same way as on earlier or later chips are described once in the shared documents and only referenced here:

| Shared document | What it holds for these chips |
|---|---|
| [NV50Tesla.md](NV50Tesla.md) | PMC_BOOT_0 decoding, the general BAR0 map |
| [NVC0Fermi.md](NVC0Fermi.md) | PGRAPH structure (HUB, GPC, TPC, PPC), FECS/GPCCS, context switching, ZBC, the PBDMA method stream |
| [NVE0Kepler.md](NVE0Kepler.md) | PFIFO with runlists, PBDMAs and PTOP, channel groups, the copy engines, PMU fuc firmware, GDDR5 reclocking |
| [TuringAndLater.md](TuringAndLater.md) | What changes after Pascal (Volta's TSG/subcontexts, Turing's GSP); for comparison only |
| [GspRm.md](GspRm.md) | GSP-RM does not exist on these chips; listed because nouveau refuses some Pascal paths when it runs |
| [Falcon.md](Falcon.md) | Falcon registers, PIO, DMA, reset, HS/LS loading, RTOS queues, ACR containers (generic part) |
| [VideoBios.md](VideoBios.md) | BIT tables, init scripts (the devinit interpreter), the 'P' and 'I' tables used below |
| [DisplayEvo.md](DisplayEvo.md) | The display engine (EVO/NVD), its channels, methods and the supervisor protocol |
| [MemoryAndFifo.md](MemoryAndFifo.md) | Memory types, page-table walking in general, the GPFIFO/pushbuffer format |
| [ShaderIsa.md](ShaderIsa.md) | The Maxwell/Pascal shader instruction set (SM 5.x, 6.x) and the shader program header |
| [Tegra.md](Tegra.md) | GM20B (Tegra X1) and GP10B (Tegra X2) SoC integration: clocks, power rails, IOMMU, carveouts |

Companion files of this document (generated tables):

| File | Content |
|---|---|
| [MaxwellPascal.PciIds.md](MaxwellPascal.PciIds.md) | PCI device IDs with product names (nouveau's table for Maxwell, NVIDIA's table for Maxwell and Pascal) |
| [MaxwellPascal.Methods3D.md](MaxwellPascal.Methods3D.md) | 3D class methods: MAXWELL_B (0xB197) in full, MAXWELL_A, PASCAL_A, PASCAL_B as differences |
| [MaxwellPascal.MethodsOther.md](MaxwellPascal.MethodsOther.md) | Compute (0xB0C0..0xC1C0), copy (0xB0B5..0xC1B5) and GPFIFO channel (0xB06F, 0xC06F) methods |
| [MaxwellPascal.Descriptors.md](MaxwellPascal.Descriptors.md) | Compute QMD 1.7 and 2.1, texture headers (TIC), samplers (TSC) |
| [MaxwellPascal.GrInit.md](MaxwellPascal.GrInit.md) | GM107/GM108 PGRAPH register, context, bundle and method default lists |
| [MaxwellPascal.KindTables.md](MaxwellPascal.KindTables.md) | Memory kind tables (compressed kind to uncompressed fallback) |
| [MaxwellPascal.Firmware.md](MaxwellPascal.Firmware.md) | Byte layouts of every firmware header, ACR descriptor, WPR/LSB header and RTOS message |

## 1. Scope and identification

### 1.1 Chips covered

All chips are PCI Express devices of vendor 0x10de, class 0x03 (display), except the two Tegra parts, which are platform devices
on the SoC (see [Tegra.md](Tegra.md)).

| Chipset (BOOT_0 bits 28:20) | Chip | Family | SM version | Products |
|---|---|---|---|---|
| 0x117 | GM107 | Maxwell 1 | 5.0 | GeForce GTX 750/750 Ti, 860M, Quadro K620/K1200/K2200 |
| 0x118 | GM108 | Maxwell 1 | 5.0 | GeForce 830M..940M (no display engine use on most boards) |
| 0x120 | GM200 | Maxwell 2 | 5.2 | GeForce GTX 980 Ti, TITAN X, Quadro M6000 |
| 0x124 | GM204 | Maxwell 2 | 5.2 | GeForce GTX 970/980, 965M..980M |
| 0x126 | GM206 | Maxwell 2 | 5.2 | GeForce GTX 950/960 |
| 0x12b | GM20B | Maxwell 2 (Tegra X1) | 5.3 | Tegra X1 SoC GPU |
| 0x130 | GP100 | Pascal | 6.0 | Tesla P100, Quadro GP100 |
| 0x132 | GP102 | Pascal | 6.1 | GeForce GTX 1080 Ti, TITAN X/Xp |
| 0x134 | GP104 | Pascal | 6.1 | GeForce GTX 1070/1080 |
| 0x136 | GP106 | Pascal | 6.1 | GeForce GTX 1060 |
| 0x137 | GP107 | Pascal | 6.1 | GeForce GTX 1050/1050 Ti |
| 0x138 | GP108 | Pascal | 6.1 | GeForce GT 1030, MX150 |
| 0x13b | GP10B | Pascal (Tegra X2) | 6.2 | Tegra X2 (Parker) SoC GPU |

The product column is informational. The product-to-chip mapping follows the PCI ID database (`/usr/share/misc/pci.ids`, version
2025.06.09, whose device entries name the chip, e.g. "GP106 [GeForce GTX 1060 6GB]") and the device-ID ranges per chip in envytools
`docs/hw/pciid.rst`; they agree wherever both cover an ID listed in [MaxwellPascal.PciIds.md](MaxwellPascal.PciIds.md) (11 IDs,
mostly GM200, are covered only by pci.ids). One product name can span
two chips: the GTX 1060 exists as GP104 (0x1b83/0x1b84) and as GP106 (0x1c02/0x1c03); pci.ids also lists a Kepler GTX 750 Ti (GK106
0x11c7), a Kepler GTX 860M (GK104M 0x119a) and a GM206 "GTX 750 v2" (0x1407). The chip is always taken from PMC_BOOT_0.

### 1.2 Identification registers

| Register | Offset | Use |
|---|---|---|
| PMC_BOOT_0 | 0x000000 | bits 28:20 chipset (table above), bits 7:0 revision. Decode as described in [NV50Tesla.md](NV50Tesla.md) |
| Crystal strap | 0x101000 | `value & 0x00400040`: 0x00000000 = 13500 kHz, 0x00000040 = 14318 kHz, 0x00400000 = 27000 kHz, 0x00400040 = 25000 kHz |
| PTOP device info | 0x022700 + 4*i, i = 0..63 | Engine list, see 5.3 |

The PCI device ID only selects a marketing name: see [MaxwellPascal.PciIds.md](MaxwellPascal.PciIds.md). Always identify the
chip from PMC_BOOT_0.

### 1.3 Per-chip blocks

The table lists which variant of each block a chip uses; the variant names are the earliest chip that introduced that
programming model, and each variant is described in the section named in the last row.

| Block | GM107/GM108 | GM200/GM204/GM206 | GM20B | GP100 | GP102/GP104/GP106/GP107 | GP108 | GP10B |
|---|---|---|---|---|---|---|---|
| MC (interrupts, reset) | GK20A-style | GK20A-style | GK20A-style | GP100 | GP100 | GP100 | GP10B |
| BAR | GM107 | GM107 | GM20B (BAR1 only) | GM107 | GM107 | GM107 | GM20B (BAR1 only) |
| Devinit | GM107 (host) | GM200 (PMU) | none | GM200 (PMU) | GM200 (PMU) | GM200 (PMU) | none |
| FB | GM107 | GM200 | GM20B | GP100 | GP102 | GP102 | GP10B |
| LTC | GM107 | GM200 | GM200 | GP100 | GP102 | GP102 | GP10B |
| MMU / page tables | GK104 (v1) | GM200 (v1) | GM200 (v1) | GP100 (v2) | GP100 (v2) | GP100 (v2) | GP100 (v2) |
| Fault buffer | none | none | none | GP100 | GP100 | GP100 | GP10B |
| Privring | GK104 | GM200 | GK20A | GM200 | GM200 | GM200 | GP10B |
| Therm | GM107 | GM200 | none | GP100 | GP100 | GP100 | none |
| Clocks | GK104 | none in nouveau | GM20B | none | none | none | GP10B |
| PMU | GM107 (fuc) | GM200 (HS only) | GM20B (LS RTOS) | GM200 (HS only) | GP102 (HS unload) | GP102 | GP10B (LS RTOS) |
| SEC2 | none | none | none | none | GP102 | GP108 | none |
| ACR (secure boot) | none | GM200 | GM20B | GM200 | GP102 | GP108 | GP10B |
| FIFO | GM107 | GM200 | GM200 | GP100 | GP100 | GP100 | GP100 |
| GR | GM107 | GM200 | GM20B | GP100 | GP102/GP104/GP104/GP107 | GP108 | GP10B |
| Copy engines (mask) | 0x5 | 0x7 | 0x4 | 0x3f | 0xf | 0xf | 0x1 |
| Display | GM107 | GM200 | none | GP100 | GP102 | GP102 | none |
| NVDEC / NVENC (mask) | 1 / 0x3 (GM108: none) | 1 / 0x3 (GM206: 0x1) | none | 1 / 0x7 | 1 / 0x3 (GP106: 0x1) | 1 / none | none |

Engine classes per chip:

| Chip | 3D | Compute | 2D | Inline-to-memory | Copy | Channel | Display core |
|---|---|---|---|---|---|---|---|
| GM107, GM108 | MAXWELL_A 0xB097 | MAXWELL_COMPUTE_A 0xB0C0 | FERMI_TWOD_A 0x902D | KEPLER_INLINE_TO_MEMORY_B 0xA140 | KEPLER_DMA_COPY_A 0xA0B5, MAXWELL_DMA_COPY_A 0xB0B5 | KEPLER_CHANNEL_GPFIFO_B 0xA16F | GM107_DISP 0x9470 |
| GM200, GM204, GM206 | MAXWELL_B 0xB197 | MAXWELL_COMPUTE_B 0xB1C0 | 0x902D | 0xA140 | MAXWELL_DMA_COPY_A 0xB0B5 | MAXWELL_CHANNEL_GPFIFO_A 0xB06F | GM200_DISP 0x9570 |
| GM20B | MAXWELL_B 0xB197 | MAXWELL_COMPUTE_B 0xB1C0 | 0x902D | 0xA140 | 0xB0B5 | 0xB06F | none |
| GP100, GP10B | PASCAL_A 0xC097 | PASCAL_COMPUTE_A 0xC0C0 | 0x902D | 0xA140 | PASCAL_DMA_COPY_A 0xC0B5 | PASCAL_CHANNEL_GPFIFO_A 0xC06F | GP100_DISP 0x9770 (GP100 only) |
| GP102..GP108 | PASCAL_B 0xC197 | PASCAL_COMPUTE_B 0xC1C0 | 0x902D | 0xA140 | PASCAL_DMA_COPY_B 0xC1B5 and 0xC0B5 | 0xC06F | GP102_DISP 0x9870 |

Every chip also exposes channel groups as KEPLER_CHANNEL_GROUP_A (0xA06C). On GP100 and later every channel must be in a
channel group (TSG). Display class numbers are given in [DisplayEvo.md](DisplayEvo.md).

GR topology constants (maximums used to size arrays; the actual counts come from registers, 7.8):

| Chip | GPCs (max) | TPCs per GPC (max) | PPCs per GPC | SMs per TPC | Compute shared memory per SM |
|---|---|---|---|---|---|
| GM107, GM108 | from 0x409604 | from 0x502608 | 2 | 1 | 64 KiB |
| GM200..GM206 | from 0x409604 | 4 | 2 | 1 | 96 KiB |
| GM20B | from 0x409604 | from 0x502608 | 1 | 1 | 64 KiB |
| GP100 | 6 | 5 | 2 | 2 | 64 KiB |
| GP102, GP104 | 6 | 5 | 3 | 1 | 96 KiB |
| GP107 (and GP108) | 2 | 3 | 1 | 1 | 96 KiB |
| GP10B | 1 | 2 | 1 | 1 | 64 KiB |

## 2. Sources

All sources were read directly; nothing in this document is copied from them.

Linux kernel, `drivers/gpu/drm/nouveau/` (nvkm):

- Chip tables: `nvkm/engine/device/base.c` (nv117..nv13b), `nvkm/engine/device/pci.c` (device IDs).
- MC: `nvkm/subdev/mc/gk20a.c`, `gp100.c`, `gp10b.c`, `gt215.c`, `nv50.c`, `base.c`.
- BAR: `nvkm/subdev/bar/gm107.c`, `gm20b.c`, `gf100.c`. Instmem: `nvkm/subdev/instmem/nv50.c`, `gk20a.c`.
- Devinit: `nvkm/subdev/devinit/gm107.c`, `gm200.c`, `nv50.c`; BIOS tables `nvkm/subdev/bios/pmu.c`, `P0260.c`, `rammap.c`.
- FB and RAM: `nvkm/subdev/fb/gf100.c`, `gm107.c`, `gm200.c`, `gm20b.c`, `gp100.c`, `gp102.c`, `gp10b.c`, `ramgf100.c`, `ramgf108.c`,
  `ramgm107.c`, `ramgm200.c`, `ramgp100.c`, `base.c`.
- LTC: `nvkm/subdev/ltc/gf100.c`, `gm107.c`, `gm200.c`, `gp100.c`, `gp102.c`, `gp10b.c`, `base.c`.
- MMU: `nvkm/subdev/mmu/vmmgf100.c`, `vmmgk104.c`, `vmmgm200.c`, `vmmgm20b.c`, `vmmgp100.c`, `vmmgp10b.c`, `gm200.c`, `gp100.c`,
  `gp10b.c`, `kindgf100.c` (kind tables are in `gf100.c`/`gm200.c` of that directory).
- Fault buffer: `nvkm/subdev/fault/gp100.c`, `gp10b.c`, `base.c`, `user.c`; `include/nvif/clb069.h`.
- Privring, PCI, fuses, timer, top: `nvkm/subdev/privring/gk104.c`, `gm200.c`, `gk20a.c`, `gp10b.c`; `nvkm/subdev/pci/gk104.c`, `gp100.c`,
  `nv40.c`; `nvkm/subdev/fuse/gm107.c`; `nvkm/subdev/top/gk104.c`.
- Therm: `nvkm/subdev/therm/gm107.c`, `gm200.c`, `gp100.c`, `g84.c`, `gf119.c`.
- PMU: `nvkm/subdev/pmu/gm107.c`, `gm200.c`, `gm20b.c`, `gp102.c`, `gp10b.c`, `gf100.c`.
- Falcon library: `nvkm/falcon/base.c`, `gm200.c`, `gp102.c`, `fw.c`, `cmdq.c`, `msgq.c`, `qmgr.c`, `v1.c`.
- ACR: `nvkm/subdev/acr/base.c`, `gm200.c`, `gm20b.c`, `gp102.c`, `gp108.c`, `gp10b.c`, `hsfw.c`, `lsfw.c`.
- SEC2 and NVDEC/NVENC: `nvkm/engine/sec2/base.c`, `gp102.c`, `gp108.c`; `nvkm/engine/nvdec/gm107.c`; `nvkm/engine/nvenc/gm107.c`.
- FIFO: `nvkm/engine/fifo/gf100.c`, `gk104.c`, `gk110.c`, `gk208.c`, `gm107.c`, `gm200.c`, `gp100.c`, `runl.c`, `chan.c`.
- GR: `nvkm/engine/gr/gf100.c`, `gf117.c`, `gk104.c`, `gk20a.c`, `gm107.c`, `gm200.c`, `gm20b.c`, `gp100.c`, `gp102.c`, `gp104.c`,
  `gp107.c`, `gp108.c`, `gp10b.c` and the matching `ctxgf100.c`, `ctxgf117.c`, `ctxgk104.c`, `ctxgk110.c`, `ctxgm107.c`, `ctxgm200.c`,
  `ctxgm20b.c`, `ctxgp100.c`, `ctxgp102.c`, `ctxgp104.c`, `ctxgp107.c`; `gf100.h`.
- CE: `nvkm/engine/ce/gk104.c`, `gm107.c`, `gm200.c`, `gp100.c`, `gp102.c`.
- Display: `nvkm/engine/disp/gm107.c`, `gm200.c`, `gp100.c`, `gp102.c`, `gf119.c`, `gk104.c`; `nvkm/subdev/i2c/gm200.c`.
- Firmware structures: `include/nvfw/fw.h`, `hs.h`, `ls.h`, `acr.h`, `flcn.h`, `pmu.h`, `sec2.h`; `include/nvkm/subdev/acr.h`.
- Userspace interface: `nouveau_dma.h`, `nvif/chan506f.c`, `nvif/chanc36f.c`, `include/nvif/class.h`, `include/nvif/cl*.h`.

Mesa:

- NVIDIA's product-name table `src/nouveau/headers/nvidia/g_nv_name_released.h` (PCI IDs, companion PciIds), and
  `src/nouveau/winsys/nouveau_device.c` (SM version, SMs per TPC and shared memory per chipset).
- Class headers `src/nouveau/headers/nvidia/classes/`: `clb097.h`, `clb197.h`, `clc097.h`, `clc197.h`, `clb0c0.h`, `clb1c0.h`,
  `clc0c0.h`, `clc1c0.h`, `clb0b5.h`, `clc0b5.h`, `clc1b5.h`, `clb06f.h`, `clc06f.h`, `clb0c0qmd.h`, `clb1c0qmd.h`, `clc0c0qmd.h`,
  `clc1c0qmd.h`, `clb097tex.h`, `clb197tex.h`, `clc097tex.h`, `clc197tex.h`.
- Gallium: `src/gallium/drivers/nouveau/nvc0/nvc0_screen.c`, `nvc0_macros.h`, `nve4_compute.c`, `nvc0_compute.c`.
- NVK: `src/nouveau/vulkan/nvk_physical_device.c`, `nvk_cmd_dispatch.c`, `nvk_cmd_draw.c`, `nvk_mme.c`, `nvk_image_view.c`,
  `nvk_sampler.c`.

Firmware file names are from the `MODULE_FIRMWARE` lists of the files above. The linux-firmware tree (`nvidia/gm200` ..
`nvidia/gp10b`) was inspected only as data: file sizes, signature sizes and the address/value records of the `gr/sw_*.bin` lists
were read with a parsing script; no image was executed or loaded.

Other reference trees (all read only; where they disagree with nouveau both are given and the text says which one mainline
follows):

- nvgpu, NVIDIA's own driver for Tegra GPUs which also contains the GP106 discrete GPU (`drivers/gpu/nvgpu/`): register headers
  `include/nvgpu/hw/{gm20b,gp10b,gp106,gv100}/hw_*.h`; `gk20a/fifo_gk20a.c` (RAMFC), `gk20a/gr_gk20a.c` (SM numbering, sw_ctx
  loading), `gp10b/gr_gp10b.c` (preemption), `common/priv_ring/priv_ring_gm20b.c` and `priv_ring_gp10b.c`, `common/mc/mc_gm20b.c`,
  `common/fb/fb_gm20b.c`, `fb_gp106.c`, `common/ltc/ltc_gm20b.c`, `ltc_gp10b.c`, `common/therm/therm_gm20b.c`, `therm_gp10b.c`,
  `common/vbios/bios.c`, `gp106/bios_gp106.c`, `gp106/mclk_gp106.c`, `gp106/acr_gp106.c`, `gp106/clk_gp106.c`,
  `include/nvgpu/bios.h`, `include/nvgpu/falcon.h`, `include/nvgpu/acr/acr_lsfm.h`, `acr_flcnbl.h`, `common/mm/gmmu` users in
  `gk20a/mm_gk20a.c` and `gp10b/mm_gp10b.c`.
- NVIDIA open-gpu-kernel-modules 570.144: UVM hardware references `kernel-open/nvidia-uvm/hwref/maxwell/gm107/dev_mmu.h`,
  `hwref/pascal/gp100/dev_mmu.h`, `dev_fault.h`, `dev_fb.h`, `clb069.h`; published `src/common/inc/swref/published/pascal/gp100/`
  `dev_ram.h` and `dev_ctxsw_prog.h`. The published `pascal/gp100/dev_pmc.h` is not in the 570.144 tree; it is in the current
  open-gpu-kernel-modules checkout (`nvidia-open-gpu-kernel-modules/src/common/inc/swref/published/pascal/gp100/dev_pmc.h`), as are
  the NVSwitch LR10 priv-ring headers `published/nvswitch/lr10/dev_pri_ringmaster.h` used for the ring master (5.4). There is no
  published Maxwell `dev_pmc.h`.
- nvgpu `include/nvgpu/hw/gk20a/hw_pri_ringstation_fbp_gk20a.h` (FBP station MASTER_CONFIG), `hw_ram_gk20a.h` and `hw_fifo_gk20a.h`
  (RAMFC word 63, PFIFO timeslice copies), and `common/clock_gating/gm20b_gating_reglist.c`, `gp10b_gating_reglist.c` (priv-ring
  SLCG).
- open-gpu-doc `manuals/volta/gv100/dev_pbdma.ref.txt` (PBDMA ACQUIRE and TIMEOUT fields and units, METHOD0 fields), used by
  analogy where the Maxwell/Pascal headers give no unit.
- NVIDIA open-gpu-doc: `pascal/gp100-fbpa.txt`, `pascal/gp100-msi-intr.txt`, `classes/3d/README.txt` (class per chip),
  `classes/3d/cl*tex.h`, `classes/compute/cl*qmd.h`, `manuals/volta/gv100/dev_top.ref.txt`.
- envytools `docs/hw/pciid.rst` (device-ID ranges per chip).
- The PCI ID database `/usr/share/misc/pci.ids` (version 2025.06.09) on the documentation host.

## 3. Hardware overview

The units, their BAR0 ranges, and what changed from Kepler:

| Unit | BAR0 range | Change from Kepler |
|---|---|---|
| PMC | 0x000000..0x000fff | Interrupt routing via the GK20A scheme (0x000140/0x000640); Pascal adds set/clear mask registers (0x000160/0x000180) and a FAULT interrupt bit |
| PBUS | 0x001000..0x001fff | BAR1/BAR2 bind with separate pending bits |
| PFIFO | 0x002000..0x003fff | Same runlist model; Pascal puts two PBDMAs on one runlist and requires channel groups |
| PTOP | 0x022400..0x0227ff | Device info table (also on GK104); from GP102 it also lists SEC2 |
| FUSE | 0x021000..0x021fff | Floorsweeping fuses (FBP, CE, display) |
| PBDMA | 0x040000 + 0x2000*n | Unchanged method stream |
| PFB / FBHUB / MMU | 0x100000..0x100fff | Big page size per address space (GM200+); new page-table format v2 on Pascal; WPR registers 0x100cd4 |
| PMU falcon | 0x10a000 | Runs the HS secure-boot firmware on GM200/GP100; runs VBIOS devinit on GM200+ |
| LTC | 0x140000.., broadcast 0x17e000 | Compression tags; ZBC tables |
| PGRAPH | 0x400000..0x41ffff, GPCs at 0x500000 | Signed FECS/GPCCS firmware from GM200; register lists come from firmware files |
| SEC2 falcon | PTOP (GP102+) | Runs the HS ACR, then an LS RTOS that boots FECS/GPCCS |
| NVDEC falcon | PTOP | Runs the VPR scrubber on GP102+ |
| Display | 0x610000..0x6fffff | EVO/NVD; GM200 SOR changes, GP102 new channel control |
| CE (copy) | interrupts at 0x104000.. | GP100 groups CE status at 0x104400 |

**Secure boot.** From GM200 (and GM20B) the GPU only lets FECS, GPCCS (and on Tegra the PMU, on GP102+ SEC2) run firmware that
NVIDIA has signed. The chain is:

1. The host builds a Write-Protected Region (WPR) image in VRAM (or carveout on Tegra) containing each "light secure" (LS)
   firmware with its signature and a header (section 8).
2. The host loads a "heavy secure" (HS) ACR firmware on a falcon that can enter HS mode (PMU on GM200/GM20B/GP100/GP10B, SEC2 on
   GP102..GP108). Its signature is checked by falcon hardware.
3. The HS ACR programs the memory controller to protect the WPR, verifies each LS image's signature, and either loads the LS
   falcons itself or leaves that to an LS RTOS (PMU RTOS on Tegra, SEC2 RTOS on GP102+).
4. LS falcons (FECS, GPCCS) then run with privilege level that lets them access protected registers. The host can no longer load
   code into them; to restart them it must ask the RTOS, or rerun the HS ACR.

**PGRAPH vs Kepler.** The organisation (HUB, GPCs, TPCs, PPCs, FECS/GPCCS, golden context) is that of Fermi/Kepler. Differences:
TPCs have one SM each (two on GP100); Maxwell adds per-SM IDs in three places (7.8); the attribute and alpha circular buffers are
sized per PPC; GM200+ need the GPC-to-SM mapping tables 0x405b60/0x405ba0; GP100+ have the ZBC tables in GPC broadcast space and
GP102+ add a stencil ZBC table; GM200+ get the register lists from firmware files (`sw_nonctx`, `sw_ctx`, `sw_bundle_init`,
`sw_method_init`) instead of tables built into the driver.

**PFIFO vs Kepler.** Runlists, PBDMAs, RAMFC and USERD are those of Kepler. Differences: GM107 has 2048 channels, GM200+ read
the channel count from 0x002008 and the PBDMA count from 0x002004; Pascal runlist entries carry the PBDMA index (runq) and every
channel must be in a TSG; the MMU fault registers decode differently on Pascal; Pascal adds a replayable fault buffer.

## 4. Bus resources

| Resource | Use |
|---|---|
| BAR0 | 16 MiB MMIO register space |
| BAR1 | VRAM aperture through the BAR1 page tables (USERD, CPU mapping of buffers) |
| BAR2/BAR3 | Aperture through the BAR2 page tables, used by the driver to reach instance memory (RAMIN). GM20B and GP10B have no BAR2: instance memory is system memory |
| BAR5 / I/O | VGA I/O ports when VGA is enabled |
| Interrupt | One line (INTx or MSI). Both the stall tree (leaf 0) and the non-stall tree (leaf 1) are routed to it |
| PCI config mirror | BAR0 0x088000..0x088fff mirrors the PCI configuration space |
| HD audio | Function 1 (when present), see 12 |

MSI re-arm after each interrupt:

| Chip | How |
|---|---|
| GM107..GM206 | write 0xff to config byte 0x68 (through the mirror: BAR0 0x088068) |
| GP100..GP108 | write 0x00000000 to config dword 0x704 (BAR0 0x088704) |

PCIe link speed (GM107..GM206, the GK104 scheme): see [NVE0Kepler.md](NVE0Kepler.md); the current speed is read from 0x08c1c0
bits 17:16.

## 5. Register reference

Only registers whose use differs on Maxwell/Pascal, or that a Maxwell/Pascal driver needs and the shared documents do not list,
are given here. All registers are 32 bits wide and accessed as 32-bit words through BAR0. "RW" means read/write, "W1C" means
write a 1 to clear, "RO" read-only. Register names in capitals are descriptive names chosen for this document unless the source
names them.

### 5.1 PMC (master control)

| Offset | Name | Access | Description |
|---|---|---|---|
| 0x000000 | PMC_BOOT_0 | RO | bits 28:20 chipset, bits 7:0 revision |
| 0x000100 + 4*leaf | PMC_INTR(leaf) | RO | Pending interrupt bits; leaf 0 = stall tree, leaf 1 = non-stall tree |
| 0x000140 + 4*leaf | PMC_INTR_EN(leaf) | RW | GM107..GM206, GM20B: bit 0 arms the whole leaf (1 = deliver, 0 = hold off). Read 0x000140 back after writing to flush |
| 0x000160 + 4*leaf | PMC_INTR_EN_SET(leaf) | W | Pascal: writing a mask enables those bits of the leaf |
| 0x000180 + 4*leaf | PMC_INTR_EN_CLEAR(leaf) | W | Pascal: writing a mask disables those bits of the leaf |
| 0x000200 | PMC_ENABLE | RW | Unit enable (reset release) bits. Write 0xffffffff at init. Change one unit with read-modify-write, then read the register back |
| 0x000204 | PMC_PBDMA_ENABLE | RW | One bit per PBDMA |
| 0x00020c | PMC_ELPG_ENABLE (GP10B) | RW | GP10B writes 0xffffffff at init to take every unit out of ELPG |
| 0x000640 + 4*leaf | PMC_INTR_MASK(leaf) | RW | GM107..GM206, GM20B: per-bit allow mask (set bit = allowed). NVIDIA calls it INTR_IMSK and lists it as removed on Pascal |
| 0x000120 + 4*leaf | PMC_INTR_MODE(leaf) | RO | Pascal: per bit, 0 = level-triggered, 1 = edge-triggered |
| 0x0001a0 + 4*leaf | PMC_INTR_SW(leaf) | RW | Pascal: software-triggered interrupts (bit 31 of the leaf is SW) |
| 0x00017c / 0x0001c0 | PMC_INTR_LTC | RO | One bit per LTC with a pending interrupt: 0x17c before Pascal, 0x1c0 on Pascal |
| 0x000180 / 0x0001d0 | PMC_INTR_FBPA | RO | One bit per FBPA with a pending interrupt: 0x180 before Pascal (where Pascal puts INTR_EN_CLEAR), 0x1d0 on Pascal |

The Pascal changes are documented by NVIDIA in `open-gpu-doc/pascal/gp100-msi-intr.txt` (and the published `pascal/gp100/dev_pmc.h`
of open-gpu-kernel-modules): PMC_INTR becomes read-only, PMC_INTR_EN becomes a read-only view of the enables (writes go to
EN_SET/EN_CLEAR), PMC_INTR(2) at 0x108 is gone, and INTR_READ (0x160), INTR_IMSK (0x640), INTR_LTC (0x17c) and INTR_FBPA (0x180)
no longer exist; the move to EN_SET/EN_CLEAR is for MSI-X.

Interrupt bits of PMC_INTR. Every source below is taken on leaf 0 (the stall tree, 0x000100); nouveau also arms leaf 1
(0x000104, the non-stall tree, same bit numbering) on all these chips, where engines raise their non-stall (semaphore/notify)
interrupts. The "Source" column gives the unit that owns the bit:

| Bit mask | Source |
|---|---|
| 0x00000100 | PFIFO |
| 0x00000200 | Replayable fault buffer (Pascal only) |
| 0x00001000 | PTOP-listed engine at bit 12 (GR), which gets its own dedicated handler (Maxwell mask) |
| 0x00009000 | PTOP-listed engines at bits 12 and 15 with dedicated handlers (GR; which engine sits at bit 15 comes from PTOP) (Pascal mask) |
| 0xffffefff / 0xffff6fff | Every other PTOP-listed engine (CE, NVDEC, NVENC, SEC2): the bit given by PTOP (5.3) goes to that engine's handler (Maxwell / Pascal masks) |
| 0x00040000 | THERM |
| 0x00100000 | PTIMER |
| 0x00200000 | GPIO and I2C (shared bit) |
| 0x01000000 | PMU |
| 0x02000000 | LTC |
| 0x04000000 | DISP |
| 0x08002000 | PFB (two bits). NVIDIA's Pascal table names bit 13 (0x2000) PFB, and nvgpu `hw_mc_gp10b.h` names 0x2000 PFB as well; bit 27 (0x08000000) is not named by any source (19) |
| 0x10000000 | PBUS |
| 0x40000000 | PRIVRING |

Arming: on GM107..GM206 and GM20B, write 1 to PMC_INTR_EN(leaf) (0x000140 + 4*leaf) to deliver and 0 to hold off (read 0x000140
back after the hold-off write); per-source enables are read-modify-write sets/clears in 0x000640 + 4*leaf. On Pascal, hold off by
writing 0xffffffff to 0x000180 + 4*leaf, and re-arm by writing the leaf's full allowed mask to 0x000160 + 4*leaf.

For engines that PTOP lists (GR, CE, NVDEC, NVENC, SEC2), the interrupt bit and the reset bit are taken from PTOP (5.3); the masks
above are the union that nouveau enables. NVIDIA's `gp100-msi-intr.txt` gives the fixed Pascal assignment, which PTOP should
match: 1 NVENC1, 2 CE5, 4 NVENC2, 5 CE0, 6 CE1, 7 CE2 (GR copy), 8 PFIFO, 9 replayable fault, 10 CE3, 11 CE4, 12 PGRAPH, 13 PFB,
15 SEC (SEC2), 16 NVENC0, 17 NVDEC, 18 THERMAL, 20 PTIMER, 24 PMU, 25 LTC, 31 SW. So the second dedicated bit in nouveau's Pascal
mask (bit 15) is SEC2. The other bits nouveau enables (21 GPIO/I2C, 26 DISP, 28 PBUS, 30 PRIVRING; the last two also in nvgpu
`hw_mc_gm20b.h`) keep their pre-Pascal places, as the document says legacy units do. PMC_ENABLE bits for fixed units: 0x00000100 PFIFO, 0x00002000 PMU, 0x00001000 GR (on
GP107/GP108, used by the reset work-around in 16).

### 5.2 PBUS and BAR binding

| Offset | Name | Access | Description |
|---|---|---|---|
| 0x001704 | BAR1_BLOCK | RW | bit 31 valid; bits 27:0 instance block address >> 12. Write 0 to unbind |
| 0x001710 | BAR_BIND_STATUS | RO | bits 1:0 BAR1 bind pending; bits 3:2 BAR2 bind pending |
| 0x001714 | BAR2_BLOCK | RW | As BAR1_BLOCK, for BAR2 |
| 0x001718 | BAR flush trigger (on fault recovery) | RW | written with its own value after an MMU fault on BAR1/BAR2 |
| 0x070000 | FLUSH | RW | Write 1 to flush host writes to VRAM; bit 1 is busy |
| 0x070004 | L2_INVALIDATE | RW | Write 1; poll bits 1:0 = 0 (2 s) |
| 0x070010 | L2_FLUSH_DIRTY | RW | Write 1; poll bits 1:0 = 0 (2 s) |

### 5.3 PTOP device table

64 words at 0x022700 + 4*i. Each word's bits 1:0 give its type; bit 31 set means "more words follow for the same engine", clear
means this word ends the entry.

| Type (bits 1:0) | Fields |
|---|---|
| 0 NOT_VALID | skip |
| 1 DATA | bits 29:26 instance number (for engine types with several instances); bits 23:12 falcon/unit base address (byte address, low 12 bits zero); if bit 2 is set, bits 9:3 = MMU fault engine ID |
| 2 ENUM | bit 5 set: bits 29:26 = engine ID (host engine number); bit 4 set: bits 24:21 = runlist; bit 3 set: bits 19:15 = interrupt bit in PMC_INTR; bit 2 set: bits 13:9 = reset bit in PMC_ENABLE |
| 3 ENGINE_TYPE | bits 30:2 engine type |

Engine types seen on these chips:

| Type | Engine |
|---|---|
| 0x00 | GR |
| 0x01, 0x02, 0x03 | CE0, CE1, CE2 (Maxwell numbering) |
| 0x0d | SEC2 (GP102..GP108) |
| 0x0e | NVENC (instance from the DATA word) |
| 0x0f | NVENC instance 1 (fixed instance; NVIDIA's GV100 manual `dev_top.ref.txt` names type 14 NVENC0 and 15 NVENC1. Which of these chips report 15 rather than 14 with an instance number is not stated, see the hardware-test list in 19) |
| 0x10 | NVDEC (instance from the DATA word) |
| 0x13 | CE with instance from the DATA word (Pascal) |

Other types that nouveau's decoder knows but that belong to other generations or are not expected here: 0x08 MSPDEC, 0x09 MSPPP,
0x0a MSVLD, 0x0b MSENC, 0x0c VIC, 0x12 IOCTRL (the NVLink controller; the type number is confirmed by NVIDIA's GV100
`dev_top.ref.txt` and nvgpu `hw_top_gv100.h`, but no source lists GP100's PTOP content, so whether GP100 reports it is a hardware
test), 0x14 GSP, 0x15 NVJPG. Any other type is ignored.

The falcon base for SEC2 and NVDEC on these chips is the DATA word's address field. nouveau uses no fixed addresses for these
chips. NVIDIA's nvgpu driver does: `include/nvgpu/falcon.h` fixes the falcon bases at PMU 0x10a000, SEC2 0x087000, NVDEC 0x084000,
FECS 0x409000 and GPCCS 0x41a000 (the macros carry the 'PWR' and 'SEC' names), and `hw_psec_gp106.h` lists the GP106 SEC2 falcon
registers from 0x087000 (IRQSSET) with CPUCTL at 0x087100 and the CPUCTL alias at 0x087130, i.e. the generic falcon layout of
[Falcon.md](Falcon.md) at base 0x087000. A driver should still take the PTOP value and treat these as the expected result.

### 5.4 Privring (PRI ring)

| Offset | Description |
|---|---|
| 0x120048 | Ring command data (nvgpu `hw_pri_ringmaster_gm20b.h`) |
| 0x12004c | Ring command, bits 5:0 (reads 0 = no command pending). nvgpu names 1 start ring, 2 acknowledge interrupt, 3 enumerate stations. Write 2 to acknowledge interrupts (bits 5:0 must read back 0; nouveau waits up to 2 s, nvgpu polls 100 times 20 us); nouveau and nvgpu both write 4 at start-up. NVIDIA's published ring-master header for the NVSwitch LR10 (`swref/published/nvswitch/lr10/dev_pri_ringmaster.h`, the same ring master at the same offsets) names 4 ENUMERATE_AND_START_RING and 5 NO_TAG_ENUMERATE_AND_START_RING, gives bits 9:6 as the broadcast group of an enumerate (0 all, 1 GPC, 2 FBP, 3 SYS, 4 ROP/L2) and the start-ring seed in bits 7:0 of 0x120048 (reset 0x53). No GPU header names value 4; the LR10 meaning is applied by analogy |
| 0x120050 | Start results: bit 0 = connectivity passed (nvgpu) |
| 0x120058, 0x12005c | Interrupt status 0 and 1 (master). Status 0: bit 0 ring start connectivity fault, bit 1 disconnect fault, bit 2 overflow fault, bit 8 global write error on the SYS station; status 1 has one bit per GPC station (nvgpu). Bits 2:0 of 0x120058 non-zero on GK20A/GM20B means the ring is down |
| 0x120060 | Global control: bit 0 ring reset asserted (nvgpu) |
| 0x12006c | Number of active FBPs (GM200+: also used as the LTC count and ROP count); nvgpu names it ENUM_LTC, count in bits 4:0 |
| 0x120070, 0x120074, 0x120078 | Counts of HUB, FBP (GM107 ROP count), GPC stations (nvgpu: ENUM_FBP 0x120074 and ENUM_GPC 0x120078, count in bits 4:0) |
| 0x1200a8 | Ring master CG1 (clock gating; name and field from NVIDIA's LR10 `dev_pri_ringmaster.h`): bit 0 SLCG, 0 = second-level clock gating enabled (the production value), 1 = disabled (the reset value). nvgpu writes 0 there on GM20B, GP10B and GP106 as its whole "priv ring SLCG" list (`common/clock_gating/gm20b_gating_reglist.c`, `gp10b_gating_reglist.c`, `gp106_gating_reglist.c`) just before it starts the ring; nouveau's GP10B write of 0 is the same setting |
| 0x122120 + 0x800*i | HUB station i: error address (+0), data (+4), status (+8) |
| 0x124120 + 0x800*i | ROP/FBP station i: same three words |
| 0x128120 + 0x800*i | GPC station i: same three words |
| 0x122204 | SYS station DECODE_CONFIG (nvgpu). Field RING in bits 2:0; nvgpu names only its value 1, "drop on ring not started" (requests are dropped until the ring has started). Both drivers write 2 during start-up and read it back; the name of value 2 is not given |
| 0x122300 + 4*i | SYS station MASTER_CONFIG(i) (nvgpu); 0x122354 is i = 0x15 |
| 0x124300 + 4*i | FBP station MASTER_CONFIG(i), 64 entries (nvgpu `hw_pri_ringstation_fbp_gk20a.h`, the only FBP-station header in nvgpu): bits 17:0 timeout (reset 0x64), bits 22:20 setup clocks, bits 26:24 wait clocks, bits 29:27 hold clocks, bit 30 floorswept action (0 error, 1 soldier on), bit 31 reset action (0 error, 1 soldier on). 0x124320 is i = 8. The header is GK20A's; GM20B's SYS and GPC stations keep the same offsets, so the FBP layout is taken to be unchanged |
| 0x128300 + 4*i | GPC station MASTER_CONFIG(i) (nvgpu); 0x128328 is i = 0x0a |
| 0x137250 | GK20A/GM20B: TRIM_SYS_GPC2CLK_OUT (nvgpu `hw_trim_gm20b.h`): bits 5:0 bypass divider, bits 13:8 VCO divider, bit 31 SDIV14. Ring start-up clears bits 5:0 (bypass divider) |
| 0x009080 | PTIMER PRI_TIMEOUT (nvgpu `hw_timer_gp10b.h`): bits 23:0 period, bit 31 enable. 0x009084/0x009088 save the address/data of a timed-out access (save 0: bit 1 write, bits 23:2 address >> 2, bit 31 FECS target), 0x00908c FECS error code |

GM107 (GK104 scheme) start-up writes (each a masked write with mask 0x0003ffff, i.e. bits 17:0 replaced): 0x122318 = 0x1000,
0x12231c = 0x200, 0x122310 = 0x800, 0x122348 = 0x100, 0x1223b0 = 0xfff, 0x122348 = 0x200, 0x122358 = 0x2880. GM200..GP108 do no
start-up writes (the ring is set up by the VBIOS devinit). GM20B and GP10B: see 7.3.

### 5.5 PFB, MMU control and WPR

| Offset | Name | Access | Description |
|---|---|---|---|
| 0x100800 | Number of active LTCs | RW | Copied into GR (0x4188ac); GP10B writes the LTC count here |
| 0x100804 | LTC config (GM200+) | RO | Copied into GR 0x41833c |
| 0x100c10 | SYSMEM_FLUSH_PAGE | RW | Address >> 8 of a 4 KiB system page used by the flush logic |
| 0x100c14 | bit 18: address remapper enable (GP100+; nouveau clears it) | RW | |
| 0x100c80 | MMU_CTRL | RW | bit 0: big page size select on GF100/GM107 (1 = 64 KiB, 0 = 128 KiB); GM200+: bits 12:11 and bit 0 (see 9.1); bits 23:16 free invalidate slots; bit 15 invalidate queue not full; bit 12 (GM107): compression tag width (1 = 16-bit). nvgpu `hw_fb_gm20b.h` names bit 11 USE_PDB_BIG_PAGE_SIZE and bit 12 USE_FULL_COMP_TAG_LINE (one comptag line covers a full 128 KiB and the top tag bit selects its 64 KiB half, see 9.2), bit 15 PRI FIFO empty, bits 23:16 PRI FIFO space |
| 0x100cb8 | MMU_INVALIDATE_PDB | W | Page directory to invalidate: bits 1:0 aperture (0 VRAM, 2 coherent sysmem, 3 non-coherent sysmem), bits 31:4 = PDB address >> 12 |
| 0x100cbc | MMU_INVALIDATE | W | bit 31 trigger; bit 0 PAGE_ALL; bit 1 ALL_PDB; bit 2 HUB_ONLY. Pascal adds (nvgpu `hw_fb_gp106.h`, UVM `hwref/pascal/gp100/dev_fb.h`): bits 5:3 replay (0 none, 1 start, 2 start and acknowledge all, 3 cancel targeted, 4 cancel global), bit 6 system membar, bits 8:7 acknowledge (0 none, 1 globally, 2 intranode), bits 14:9 cancel client ID, bits 19:15 cancel GPC ID, bit 20 cancel client type (0 GPC, 1 hub), bits 26:24 cache level (0 all, 1 PTE only, 2..7 up to PDE0..PDE5) |
| 0x100cc4 | MMU debug control | RW | GM200+: bits 18:17 = min(debug buffer size >> 16, 2); bit 16 debug mode enabled (nvgpu) |
| 0x100cc8 | MMU_DEBUG_WR | RW | Debug write buffer address >> 8. nvgpu field names: bits 1:0 aperture, bit 2 volatile, bits 31:4 address >> 12 |
| 0x100ccc | MMU_DEBUG_RD | RW | Debug read buffer address >> 8; same fields as MMU_DEBUG_WR |
| 0x100cd0 | VPR control (GP102+) | RW | Write 2, then bit 4 set = VPR locked (needs the scrubber, 7.6). On GM20B nvgpu names this register VPR_INFO: bits 1:0 index (0 address low, 1 address high, 2 CYA low, 3 CYA high), bit 2 fetch |
| 0x100cd4 | WPR info select/data | RW | Write 2 then read: WPR start = (value & 0xffffff00) << 8. Write 3 then read: WPR end = ((value & 0xffffff00) << 8) + 0x20000. nvgpu (`hw_fb_gm20b.h`) names the index values 0 allow-read mask, 1 allow-write mask, 2 WPR1 low, 3 WPR1 high, 4 WPR2 low, 5 WPR2 high, so nouveau's 2/3 read WPR1 |
| 0x100ce0 | VRAM size (GP102+) | RO | bits 9:4 lmag, bits 3:0 lsca: size = lmag << (lsca + 20) bytes; if bit 30 is set, size = size * 15 / 16 |
| 0x100ce4 | GM20B secure bypass | RW | Write 0xffffffff when secure boot is not used (7.3) |
| 0x100cec | MMU_INVALIDATE_PDB_HI (GP100+) | W | Upper 32 bits of the PDB invalidate word |
| 0x1fac80, 0x1facc4, 0x1facc8, 0x1faccc | GP100 only | RW | NVLink high-speed hub MMU copies of 0x100c80/0x100cc4/0x100cc8/0x100ccc (nvgpu `hw_fb_gv100.h` HSMMU_PRI_MMU_CTRL, HSMMU_PRI_MMU_DEBUG_CTRL; 7.4 step 8) |
| 0x10ecc0 | GP100 RAM init | W | Written 0xffffffff after the RAM scripts; no source names it (19) |
| 0x9a065c | GP100 FBPA broadcast FBIO_DELAY | RW | bits 3:0 active shadow register set, bits 7:4 shadow set that register writes go to (nvgpu `hw_fb_gp106.h`; 7.4) |
| 0x9a08e0 | FBIO_CMD_DELAY (GP106 in nvgpu) | RW | Same layout as FBIO_DELAY, for the memory command scripts |
| 0x9a0584, 0x9a0160 | GP100 FBPA broadcast | RW | Written at the end of the GP100 RAM init (7.4); no source names them (19) |

VRAM partitions:

| Offset | Description |
|---|---|
| 0x022438 | Number of FBPs (total, including disabled) |
| 0x02243c | Number of FBPAs (GM107: FBPAs per FBP = this / 0x022438) |
| 0x022450 | LTCs per FBP (GM200+) |
| 0x022458 | FBPAs per FBP (GM200+) |
| 0x021c14 | FBPA disable fuse mask (bit per FBPA; GM107 also uses it as FBP disable mask for LTC counting) |
| 0x021d38 | FBP disable mask (GM200+) |
| 0x021d70 + 4*fbp | LTC disable mask within FBP (GM200+) |
| 0x11020c + 0x1000*fbpa | Memory amount of FBPA in MiB (GM107..GM206) |
| 0x90020c + 0x4000*fbpa | Memory amount of FBPA in MiB (GP100+) |

### 5.6 LTC (L2 cache)

LTC c, slice s registers are at 0x140000 + 0x2000*c + 0x200*s; broadcast registers at 0x17e000.

| Offset | Description |
|---|---|
| 0x00017c | GM107..GM206: bitmask of LTCs with a pending interrupt |
| 0x0001c0 | Pascal: bitmask of LTCs with a pending interrupt |
| 0x14040c + 0x2000*c + 0x200*s | Slice interrupt status: bits 15:0 cause (below), write the value back to clear |
| 0x14046c + 0x2000*c + 0x200*s | CBC (compression bit cache) status: bit 2 busy |
| 0x17e000 | GP10B: number of LTCs |
| 0x17e204 | GP102+: ZBC stencil value for the index selected in 0x17e338 |
| 0x17e264 | bit 1: 128 KiB big pages (GM107; set when 0x100c80 bit 0 is 0) |
| 0x17e26c | CBC control (CTRL1): bit 0 clean, bit 1 invalidate, bit 2 clear the range given by 0x17e270/0x17e274. Each bit stays set while the operation runs; poll the per-slice copy at 0x14046c + 0x2000*c + 0x200*s (nvgpu `hw_ltc_gp10b.h`) |
| 0x17e270, 0x17e274 | First and last compression tag line for the clear (CTRL2/CTRL3, 18-bit fields; the largest line is 0x3ffff) |
| 0x17e278 | Compression tag base (tag RAM address / (LTC count * 0x800), rounded up, see 9.3) |
| 0x17e27c | Number of LTCs (GM107, GP10B) |
| 0x17e280 | CBC_PARAM: bits 15:0 comptags per cache line, bits 27:24 cache line size (512 << value bytes), bits 31:28 slices per LTC |
| 0x17e3f4 | CBC_PARAM2 (Pascal, nvgpu): bits 15:0 GOBs per comptag line per slice |
| 0x14058c | TSTG_INFO_1 of LTC 0 slice 0 (nvgpu): bits 15:0 slice size in KiB, bits 20:16 slices per LTC |
| 0x17e338 | ZBC table index (bits 3:0) |
| 0x17e33c..0x17e348 | ZBC colour value words 0..3 for the selected index |
| 0x17e34c | ZBC depth value for the selected index |
| 0x160000 | GP10B: SMMU stream ID << 2 (Tegra IOMMU) |

Slice interrupt causes: 0x1 IDLE_ERROR_IQ, 0x2 IDLE_ERROR_CBC, 0x4 IDLE_ERROR_TSTG, 0x8 IDLE_ERROR_DSTG, 0x10 EVICTED_CB,
0x20 ILLEGAL_COMPSTAT, 0x40 BLOCKLINEAR_CB, 0x100 ECC_SEC_ERROR, 0x200 ECC_DED_ERROR, 0x400 DEBUG, 0x800 ATOMIC_TO_Z,
0x1000 ILLEGAL_ATOMIC, 0x2000 BLKACTIVITY_ERR.

### 5.7 Replayable fault buffer (GP100, GP10B and the GP102 family)

| Offset | Description |
|---|---|
| 0x002a70 | Buffer address bits 31:12 (low 12 bits zero) with bit 0 = enable |
| 0x002a74 | Buffer address bits 63:32 |
| 0x002a78 | Number of entries (RO: read by the driver to size the buffer; allocate entries * 32 bytes, 4 KiB aligned) |
| 0x002a7c | GET index (written by software) |
| 0x002a80 | PUT index (written by hardware) |

The address is a BAR2 virtual address on GP100-family dGPUs and a physical (IOMMU) address on GP10B. The interrupt is PMC bit
0x200 (REPLAYABLE_FAULT). nouveau exposes the buffer to user space as class MAXWELL_FAULT_BUFFER_A (0xB069) with arguments
{entries, get, put}, and does not decode the Pascal entries itself (it decodes only the Volta layout).

Entry layout (32 bytes, 8 dwords), from the class header `clb069.h` of NVIDIA's UVM driver (open-gpu-kernel-modules 570.144,
`kernel-open/nvidia-uvm/`), with the field values from `hwref/pascal/gp100/dev_fault.h`:

| Dword | Bits | Field |
|---|---|---|
| 0 | 9:8 | Instance block aperture: 0 VRAM, 2 coherent system memory, 3 non-coherent system memory |
| 0 | 31:12 | Instance block address bits 31:12 |
| 1 | 31:0 | Instance block address bits 63:32 |
| 2, 3 | 31:0 | Faulting virtual address, low and high dword |
| 4, 5 | 31:0 | Timestamp, low and high dword |
| 6 | 31:0 | Reserved |
| 7 | 4:0 | Fault type: 0 PDE, 1 PDE size, 2 PTE, 3 VA limit violation, 4 unbound instance block, 5 privilege violation, 6 read-only violation, 8 pitch mask violation, 9 work creation, 0xa unsupported aperture, 0xb compression failure, 0xc unsupported kind, 0xd region violation, 0xe poisoned, 0xf atomic violation (7 is not defined) |
| 7 | 14:8 | Client ID (the GPC or hub client list of 14.3, chosen by bit 20) |
| 7 | 18:16 | Access type: 0 read, 1 write, 2 atomic, 3 prefetch |
| 7 | 20 | MMU client type: 0 GPC, 1 hub |
| 7 | 28:24 | GPC ID |
| 7 | 31 | Valid. Hardware sets it when it writes the entry; software clears it after consuming the entry |

A replayable fault is resolved by fixing the page tables, then writing MMU_INVALIDATE (0x100cbc, 5.5) with a replay field of 1
(start) to make the faulting units retry, or 3/4 (cancel targeted/global) to drop the faulting accesses.

### 5.8 PFIFO

PFIFO is the Kepler design ([NVE0Kepler.md](NVE0Kepler.md)); the registers used on these chips:

| Offset | Description |
|---|---|
| 0x002004 | GM200+: bits 7:0 number of PBDMAs |
| 0x002008 | GM200+: number of channels (GM107: fixed 2048) |
| 0x002100 | PFIFO interrupt status (W1C), bits below |
| 0x002140 | PFIFO interrupt enable. Init: 0x7fffffff |
| 0x002254 | USERD BAR1 base: bit 28 enable, bits 27:0 = BAR1 address >> 12 of the USERD array |
| 0x00252c | Bind error: bits 7:0 code |
| 0x00254c | Scheduler error code |
| 0x00256c | Channel-switch error status (W1C) |
| 0x00259c | MMU fault: bitmask of fault units with a pending fault (W1C per bit) |
| 0x0025a0 | PBDMA interrupt pending: bit per PBDMA (W1C) |
| 0x00262c | Runlist fault clear: write BIT(runlist) |
| 0x002630 | Runlist block: bit per runlist (1 = blocked) |
| 0x002634 | Preempt: write chid (channel) or 0x01000000 \| tsgid (TSG); bit 20 reads 1 while pending |
| 0x002640 + 8*engine | Engine status: bit 31 busy, 30 faulted, 28 next is TSG, 27:16 next id, 15 ctxsw in progress, 14 save, 13 load, 12 prev is TSG, 11:0 prev id |
| 0x002270 | Runlist base: bits 29:28 target (0 VRAM, 3 non-coherent sysmem), bits 27:0 address >> 12 |
| 0x002274 | Runlist submit: bits 23:20 runlist id, bits 15:0 entry count. Writing triggers the update |
| 0x002284 + 8*runlist | Runlist status: bit 20 = update pending |
| 0x002800 + 0x10*unit | Fault unit: instance >> 12 |
| 0x002804 + 0x10*unit, 0x002808 + 0x10*unit | Fault virtual address low, high |
| 0x00280c + 0x10*unit | Fault type/info, see 14.3 |
| 0x002a00 | Runlist interrupt: bit per runlist (W1C) |
| 0x002a04 | PBDMA config; init masks 0xbfffffff to all-ones |
| 0x002a30 + 4*engine | Engine fault/kill control (bit 8) |
| 0x003080 + 4*pbdma | PBDMA status: bits 15:13 non-zero = busy |
| 0x800000 + 8*chid | Channel instance: bit 31 bound, bits 27:0 instance block >> 12 |
| 0x800004 + 8*chid | Channel control: bit 10 ENABLE_SET (write 1), bit 11 ENABLE_CLR (write 1) |

PFIFO interrupt bits (0x002100): 0x1 BIND_ERROR, 0x10 PIO_ERROR, 0x100 SCHED_ERROR, 0x10000 CHSW_ERROR, 0x800000
FB_FLUSH_TIMEOUT, 0x1000000 LB_ERROR, 0x8000000 DROPPED_MMU_FAULT, 0x10000000 MMU_FAULT, 0x20000000 PBDMA_INTR, 0x40000000
RUNLIST_EVENT, 0x80000000 non-stall (engine) event.

PBDMA n registers (base 0x040000 + 0x2000*n):

| Offset | Description |
|---|---|
| +0x108 | INTR_0 status (W1C), bits in 14.4 |
| +0x10c | INTR_0 enable; init 0xfffffeff |
| +0x12c | PBDMA_TIMEOUT (nvgpu `hw_pbdma_gk20a.h`, used by its shared GK20A/GM20B/GP10B FIFO code `gk20a/fifo_gk20a.c`): bits 31:0 period. nouveau writes 0x000f4240 (1,000,000) at init on GK208+; nvgpu sets the period to the maximum 0xffffffff. NVIDIA's GV100 manual (`open-gpu-doc/manuals/volta/gv100/dev_pbdma.ref.txt`, same offset and field) gives the unit as microseconds and lists what it bounds (PBDMA memory request/acknowledge/read-data timeouts and the PBDMA-to-latency-buffer connection); with that unit nouveau's value is 1 s. That the unit is the same on Maxwell/Pascal is an inference from the unchanged register |
| +0x120 | bits 11:0 channel ID of the current channel |
| +0x13c | mask 0x10000100 cleared at init |
| +0x148 | INTR_1 (HCE) status; init write 0xffffffff |
| +0x14c | INTR_1 enable; init 0xffffffff |
| +0x150, +0x154 | INTR_1 extra information |

### 5.9 PGRAPH

Unit addresses: `GPC_BCAST(r) = 0x418000 + r`, `GPC_UNIT(g, r) = 0x500000 + 0x8000*g + r`, `PPC_UNIT(g, p, r) = 0x503000 +
0x8000*g + 0x200*p + r`, `TPC_UNIT(g, t, r) = 0x504000 + 0x8000*g + 0x800*t + r`, `ROP_UNIT(u, r) = 0x410000 + 0x400*u + r`. The
TPC broadcast within all GPCs is 0x419800 + r (`GPC_BCAST(0x1800 + r)`).

| Offset | Description |
|---|---|
| 0x400100 | PGRAPH interrupt status (W1C): 0x1 notify, 0x10 illegal method (software method), 0x20 illegal class, 0x80000 FECS (ctxctl), 0x100000 data error, 0x200000 trap |
| 0x400108, 0x400118, 0x400130, 0x400138, 0x40011c, 0x400134 | Exception status/enables; written 0xffffffff at init |
| 0x400110 | Data error code |
| 0x400124 | Write 2 at init |
| 0x40013c | Interrupt enable; 0xffffffff |
| 0x400200 | Bundle (ICMD) address/trigger |
| 0x400204, 0x40020c | Bundle data, low and high words |
| 0x400208 | Bundle mode: 0x80000000 enters, 0 leaves |
| 0x400500 | FIFO access: write 0x00010001 to enable, clear bits 16 and 0 to stop |
| 0x400700 | Status: bit 2 busy with bundles |
| 0x400704 | Trapped method: bits 13:2 method, bits 18:16 subchannel |
| 0x400708 | Trapped method data |
| 0x40060c | bit 0 = GR busy |
| 0x404154 | Idle timeout; saved, set to 0 during golden-context build, restored |
| 0x404170 | FE power mode: 0x12 force on, 0x10 auto; bit 4 busy |
| 0x404200 + 4*subc | Class bound to subchannel |
| 0x404488, 0x40448c | Method-default address and data (11.1) |
| 0x40802c | Write 1 to initialise the SCC RAM |
| 0x405b00 | (TPC total << 8) \| GPC count |
| 0x405b60 + 4*i | GM200+: SM-to-(GPC,TPC) map, four SMs per word (7.8) |
| 0x405ba0 + 4*i | GM200+: per-GPC TPC-to-SM map (7.8) |
| 0x405870 + 4*i, 0x406028 + 4*i | TPCs per GPC, 4 bits each, eight GPCs per word (DS and PD copies) |
| 0x4041c4 | GM200+: TPC enable mask, per GPC `tpc_nr` bits (GM20B: 4 bits per GPC) |
| 0x4064d0 + 4*i (8 words) | Distribution skip table (7.8) |
| 0x4181d0 | GP102+: SWDX PES mask (7.8) |
| 0x409604 | bits 4:0 number of GPCs; bits 20:16 ROP count (GM107) |
| 0x502608 + 0x8000*g | Number of TPCs in GPC g |
| 0x500c30 + 0x8000*g + 4*p | TPC mask of PPC p in GPC g |
| 0x500c50 + 0x8000*g | GP102+: bits 3:0 PES mask of GPC g |
| 0x405804..0x405824 | GM107..GM206, GM20B: ZBC table write port (11.5) |
| 0x418010..0x418198 | GP100+: ZBC tables in GPC broadcast space (11.5) |
| 0x409000.. | FECS falcon; 0x409500/0x409504 method data/method; 0x409800/0x409804 mailbox/status (11.3) |
| 0x41a000.. | GPCCS falcon (broadcast) |

## 6. Access patterns

- All registers are accessed with 32-bit reads and writes through BAR0. Read-modify-write is needed for every register where only a
  field changes (marked "mask" in the sequences: `reg = (reg & ~mask) | value`).
- After a write to PMC_ENABLE or a privring configuration register, read the register back before continuing (the write must have
  reached the unit).
- Posting: PRI writes to units behind the privring are posted. A PRI access to a unit that is powered down or in reset returns
  0xbadf.... values and raises a PRIVRING interrupt; read the station status registers (5.4) to find the failing address.
- Instance memory (RAMIN) is reached through BAR2 (dGPU) and written with 32-bit stores; after writing page tables or instance
  blocks, flush with 0x070000 = 1 and poll bit 1 until clear before telling the GPU to use them.
- Falcon PIO (IMEM/DMEM/EMEM loads) uses auto-incrementing ports: the control register is written once, then data words are written
  back-to-back. The per-falcon layout is in [Falcon.md](Falcon.md); offsets used here: IMEM port 0x180 + 0x10*port (control),
  0x184 (data), 0x188 (tag); DMEM port 0x1c0 + 8*port (control), 0x1c4 (data). IMEM control bit 24 = auto-increment on write,
  bit 28 = mark the loaded block secure. DMEM control bit 24 = auto-increment on write, bit 25 = auto-increment on read. On SEC2,
  DMEM addresses at or above 0x01000000 select EMEM.
- Timeouts: unless stated otherwise every poll below has a 2000 ms timeout. The falcon instance bind polls use 10 ms.

## 7. Initialization

The order of a full start-up:

1. Map BAR0; read PMC_BOOT_0 and select the chip variant (1.3).
2. MC init (7.1), PRIVRING init (7.3 or the VBIOS devinit on GM200+).
3. VBIOS devinit if the GPU has not been posted (7.2).
4. FB, RAM and LTC (7.4, 7.5), then the MMU (9) and the BARs (9.4).
5. On GP102..GP108: VPR scrub on NVDEC (7.6).
6. ACR: build the WPR image and run the HS "load" firmware (8.3..8.7).
7. PFIFO (7.7), copy engines, display.
8. PGRAPH (7.8..7.10), which asks ACR (or SEC2) to boot FECS/GPCCS.

### 7.1 MC

1. Write 0xffffffff to PMC_ENABLE (0x000200). GP10B: also write 0xffffffff to 0x00020c.
2. Start with every interrupt bit blocked (a driver choice, not a hardware requirement): Maxwell: write 0 to 0x000640 and
   0x000644; Pascal: write 0xffffffff to 0x000180 and 0x000184.
3. After the units are set up, allow the interrupts of each unit in its leaf (Maxwell: set its bits in 0x000640 + 4*leaf;
   Pascal: write its bits to 0x000160 + 4*leaf).
4. Arm: Maxwell: write 1 to 0x000140 and 0x000144, then read 0x000140. Pascal: the set/clear writes take effect directly.

Interrupt service: Maxwell: write 0 to 0x000140/0x000144 (unarm), read 0x000100/0x000104, handle every unit whose bits are set,
then write 1 to 0x000140/0x000144 (rearm). Pascal: write 0xffffffff to 0x000180/0x000184, read and handle, then write the saved
enable masks to 0x000160/0x000164. Re-arm MSI (4) at the end. Unlike Fermi and Kepler, nothing is written to register 0x000260
around firmware loads on these chips.

### 7.2 VBIOS devinit

The GPU must be posted before its memory controller works. Decide whether it is posted:

1. Read 0x02240c: bit 1 is set by the devinit scripts and drops back to 0 when the GPU is suspended. If it is set, the GPU is
   posted: skip the scripts.
2. Some VBIOS init sequences do not set that bit, so when it is clear, and only if the chip has a display engine, read the VGA
   CRTC index registers 0x00 and 0x1a (through the VGA I/O ports or their BAR0 mirror): if either is non-zero, the x86 VBIOS has
   posted the GPU after all. Otherwise run the devinit (below).
3. When resuming from suspend (not from a full power-off) treat the GPU as not posted and run the devinit again.

Disable fuses, read on every chip here (GM107..GP108) before deciding which engines exist: 0x021c00 bit 0 set = CE0 absent, bit 2
set = CE2 absent; 0x021c04 bit 0 set = display absent.

GM107/GM108 (host devinit): run the VBIOS init scripts with the host interpreter as on Kepler ([VideoBios.md](VideoBios.md)).

GM200 and later (devinit on the PMU). The init scripts of these chips are only run by the PMU. Steps:

1. Find BIT table 'I' (version 1, length at least 0x1c); without it the GPU cannot be posted. Find BIT table 'p' (version 2): the
   dword at its offset +0x00 points to a table with header {version u8, header size u8, entry size u8, entry count u8}; each entry
   has a type byte at +0 and a 32-bit image offset at +2. Find the entry of type 0x04 (DEVINIT application).
   nvgpu (`common/vbios/bios.c`) reads the same table as the falcon ucode table, version 1: header {version, header size, entry
   size, entry count, descriptor version, descriptor size}; entry {application id u8, target falcon id u8, descriptor pointer u32}.
   Target 1 is the PMU; application 4 is DEVINIT and 1 is PRE_OS. On boards whose image has an expansion-ROM header in front of the
   PCI image, nvgpu adds the expansion-ROM offset to the descriptor pointer.
2. From that application record (image offset `d`) compute: `init_addr_pmu = rd32(d+0x08)`, `args_addr_pmu = rd32(d+0x0c)`;
   boot code at image offset `d+0x30`, loaded at PMU IMEM address `boot_pmu = rd32(d+0x10) + rd32(d+0x18)`, size `boot_size =
   rd32(d+0x1c) - rd32(d+0x18)`; main code at image offset `d+0x30+boot_size`, loaded at IMEM `boot_pmu + boot_size`, size
   `rd32(d+0x20)`; data at image offset `d+0x30+rd32(d+0x24)`, loaded at DMEM `rd32(d+0x28)`, size `rd32(d+0x2c)`.
   nvgpu names the descriptor words (version 1, 0x30 bytes, `include/nvgpu/bios.h`): +0x00 stored size, +0x04 uncompressed size
   (must equal the stored size), +0x08 virtual entry, +0x0c interface offset, +0x10 IMEM physical base, +0x14 IMEM load size, +0x18
   IMEM virtual base, +0x1c IMEM secure base, +0x20 IMEM secure size, +0x24 DMEM offset, +0x28 DMEM physical base, +0x2c DMEM load
   size. So nouveau's `args_addr_pmu` is the interface offset, its boot code is the non-secure part of the IMEM image and its main
   code the secure part. When bit 0 of the first word is set the descriptor is version 2 instead (version in bits 15:8, size in bits
   31:16), which adds alternate IMEM/DMEM load sizes; nvgpu handles both.
3. Reset the PMU as in 8.7 step 1 (GM200..GM206 and GP100: PMC_ENABLE bit 0x2000 off then on; GP102..GP108: pulse falcon 0x3c0
   bit 0 instead) and wait for its memory scrub (0x10a10c bits 2:1 clear, 10 ms).
4. Load the boot code non-secure and the main code secure. For a code block at IMEM address `a`: write 0x10a180 = 0x01000000 \|
   (secure ? 0x10000000 : 0) \| a, then for each word i (byte offset) write the tag `(a + i) >> 8` to 0x10a188 whenever `i % 256 == 0`,
   and the word to 0x10a184; pad with zero words to a multiple of 256 bytes. Load the data: 0x10a1c0 = 0x01000000 \| dmem_addr, then
   the words to 0x10a1c4.
5. Argument pointers. To read argument slot `k`: write 0x10a1c0 = args_addr_pmu + 0x08, read 0x10a1c4 = pointer P; write 0x10a1c0 =
   P + k; read 0x10a1c4 = a DMEM address. Copy the BIT 'I' "init tables" (image offset = rd16('I'+0x14), length = rd16('I'+0x16))
   to the DMEM address of slot 0x08, and the "boot scripts" (rd16('I'+0x18), length rd16('I'+0x1a)) to the DMEM address of slot
   0x10 (both through 0x10a1c0 = 0x01000000 \| address, data to 0x10a1c4).
   nvgpu (`common/vbios/bios.c`, `gp106/bios_gp106.c`) explains this indirection. At DMEM offset `dmem_offset + interface_offset`
   lies an application interface table: header {version 1, header size, entry size, entry count}, entries {u32 id, u32 DMEM
   offset}; the entry with id 1 points to the devinit engine interface. nouveau's "+0x08" reads the DMEM offset of the first entry,
   which is the devinit entry in practice. nvgpu looks the id up instead, which is safer. The devinit engine interface has: +0x00
   version (u16, must be 1), +0x02 size, +0x04 application version, +0x06 features, +0x08 tables physical base, +0x0c tables virtual
   base, +0x10 script physical base, +0x14 script virtual base, +0x18 script virtual entry, +0x1c script size (u16), +0x1e memory
   strap count (u8), then a reserved byte and the virtual bases of the memory information table, the empty script, the condition
   tables, the I/O condition tables, the data arrays and the GPIO assignment table. So slot 0x08 is the DMEM address for the init
   tables and slot 0x10 the DMEM address for the boot scripts. The BIT 'I' fields used are the devinit tables pointer (+0x14) and
   size (+0x16) and the boot scripts pointer (+0x18) and size (+0x1a); the table also points to a PCIe settings script and the
   NVLink configuration data.
6. Run: 0x10a040 = 0x00005000, 0x10a104 = init_addr_pmu, 0x10a10c = 0, 0x10a100 = 2. Poll 0x10a040 until bit 0x2000 is set
   (2 s). nvgpu (GP106) uses a different completion test: it waits until the falcon has halted (CPUCTL 0x10a100 bit 4) and
   0x02240c bit 1 (devinit completed, the same bit as the posted check above) is set, polling every 100 us for up to 2 s, then
   clears the halt interrupt. It runs the devinit on GP106 unconditionally, without a posted check. Both tests are compatible;
   a driver can wait for either.
7. Then (only when the GPU was posted in this boot) load the PRE_OS application (type 0x01) the same way (steps 2..4) and start it at its
   init_addr_pmu at once (0x10a104, 0x10a10c = 0, 0x10a100 = 2), without arguments and without waiting; it keeps the fans under control
   until a driver loads its own PMU firmware.

The detailed version of this sequence with the generic falcon steps is [Falcon.md](Falcon.md) section 7.8.

### 7.3 Tegra (GM20B, GP10B) ring and secure-boot bypass

GM20B ring start-up:

1. Masked write 0x137250 bits 5:0 = 0.
2. PMC_ENABLE bit 5 (PRIV_RING) off, wait 20 us, on, wait 20 us. Both waits are what nvgpu's generic unit reset does on GM20B
   (`common/mc/mc_gm20b.c`: disable, 20 us, enable, read back, 20 us; copy engines get 500 us after the disable instead of 20).
3. 0x12004c = 4; 0x122204 = 2; read 0x122204 (nvgpu `gm20b_priv_ring_enable` does the same three accesses, preceded by loading
   the privring SLCG settings, i.e. 0x1200a8 = 0, 5.4). Command 4 is ENUMERATE_AND_START_RING in NVIDIA's NVSwitch ring-master
   header (5.4).
4. 0x122354 = 0x800; 0x128328 = 0x800; 0x124320 = 0x800. nvgpu names the first two MASTER_CONFIG(0x15) of the SYS station and
   MASTER_CONFIG(0x0a) of the GPC station (5.4) and writes them in `gm20b_priv_set_timeout_settings`: they raise a ring clock timeout
   from its default 0x400 to 0x800 because accesses failed at high GPC clock rates. nvgpu does not write the FBP station's
   0x124320; nouveau's third write is MASTER_CONFIG(8) of the FBP station, whose field layout (timeout in bits 17:0) nvgpu gives
   only in its GK20A header (5.4). In each case 0x800 sets the timeout field and leaves the action and clock fields 0.

GP10B: 0x1200a8 = 0; 0x12004c = 4; 0x122204 = 2 (read back); 0x009080 = 0x800186a0. The last is PTIMER PRI_TIMEOUT (5.4): timeout
detection enabled (bit 31) with a period of 100000 (0x186a0) timer units. The first write enables second-level clock gating of
the ring master (CG1, 5.4), as nvgpu's GP10B SLCG list does.

GM20B without ACR (no firmware): write 0xffffffff to 0x100ce4 before PGRAPH init, so that the non-secure falcons may access the
memory protected by the (absent) WPR. With ACR this write must not be done.

### 7.4 FB and RAM

1. RAM size. GM107..GP108 except GP102+: for each FBP f in 0..rd32(0x022438)-1 add the amounts of its non-disabled FBPAs (5.5);
   GM107: FBPAs per FBP = rd32(0x02243c) / rd32(0x022438), disabled mask 0x021c14; GM200/GP100: FBPAs per FBP = rd32(0x022458),
   the FBP is disabled if 0x021d38 bit f is set, its LTC count is popcount(~rd32(0x021d70 + 4*f) & ((1 << rd32(0x022450)) - 1)).
   GP102..GP108: use 0x100ce0 (5.5). nvgpu names 0x100ce0 MMU_LOCAL_MEMORY_RANGE: bits 3:0 scale, bits 9:4 magnitude, bit 30 ECC
   mode, so the 15/16 reduction is the space taken by ECC check bits.
   Before using VRAM on GP106, nvgpu (`common/fb/fb_gp106.c`) waits for the hardware memory scrubber: poll 0x100b20 (NISO scrub
   status) until bit 0 is set, every 100 us for up to 2 s. It then clears the write-violation bit of the MMU priv-level mask.
   nouveau does not wait, because the VBIOS devinit has run the scrub by the time it loads. A driver that loads earlier, or after a
   reset, should wait.
   The FB partition windows grew on Pascal (NVIDIA `open-gpu-doc/pascal/gp100-fbpa.txt`): each FBPA has 0x4000 bytes at 0x900000 +
   0x4000 * i (up to 16), the broadcast window is 0x9a0000 and the three multicast windows are at 0x980000 + 0x4000 * i (before
   Pascal: 0x110000 + 0x1000 * i, 0x10f000 and 0x11d000 + 0x1000 * i). Offsets inside a window are unchanged, so RAMAMOUNT stays at
   +0x20c. GP100 groups two HBM FBPAs into one logical FBP, given by 0x022458.
2. Mixed-density layout: `lcomm` = smallest (FBP size / LTCs in it); lower region = lcomm * total LTCs starting at 0; any rest is
   mapped at lcomm + 0x1000000000 (64 GiB) as an upper region. NVIDIA's `gp100-fbpa.txt` states the same rule for Maxwell and later
   (a difference in LTC coverage between partitions means mixed memory; the upper section starts at 0x10_0000_0000 plus the common
   partition size), and adds two things nouveau does not do: set bit 4 (MIXED_MEM_DENSITY) of 0x100800 on such boards, and keep
   displayable and compressed surfaces out of the upper section.
3. GP100 only: run the RAM scripts. Find the rammap table in the VBIOS ([VideoBios.md](VideoBios.md)); it must have a header of at
   least 0x15 bytes. Script count = byte at header +0x14, script table = dword at +0x10. Save
   `old = 0x9a065c & 0xf0`; for each script i except i == old >> 4: masked write 0x9a065c bits 7:4 = i and run script i. Restore
   bits 7:4 = old. Then masked write 0x9a0584 bits 28 and 24 = 0, write 0x10ecc0 = 0xffffffff, set 0x9a0160 bit 4.
   nvgpu (`include/nvgpu/bios.h`, `gp106/mclk_gp106.c`) identifies the table: nouveau's "rammap" pointer (BIT 'P' version 2, +4) is
   the VBIOS Memory Clock Table, version 0x11. Its header is {version, header size, base entry size, strap entry size, strap entry
   count, entry count, flags, FBVDD settle time, u32 power-down config value, u16 FBVDDQ high, u16 FBVDDQ low, u32 script list
   pointer (+0x10), u8 script list count (+0x14), u32 command script list pointer (+0x15), u8 command script count (+0x19)};
   header sizes 16, 21 and 26 bytes exist, so the 0x15 test checks that the script list is present. Each base entry (20 bytes in
   version 0x11) names its script by bits 3:2 of its flags1 byte, and its command script by bits 1:0 of flags2. 0x9a065c is the
   broadcast FBPA FBIO_DELAY register (nvgpu `hw_fb_gp106.h`): bits 3:0 select the shadow register set in use, bits 7:4 the shadow
   set that register writes go to (at most 2). nouveau therefore runs every script into its own shadow set, leaving the active one
   alone; nvgpu does the same for GP106 when it switches memory clocks, and also uses FBIO_CMD_DELAY (0x9a08e0, same layout, at most
   1) for the command scripts. The three final writes (0x9a0584, 0x10ecc0, 0x9a0160) are not named by any source (19).
4. Write the system memory flush page: 0x100c10 = page address >> 8.
5. Allocate two MMU debug buffers (size = big page size, at least 4 KiB, 4 KiB aligned) and write them: GM107 to GPC broadcast
   0x4188b4 (write) and 0x4188b8 (read) as address >> 8 (done in PGRAPH init); GM200+: 0x100cc8 (write), 0x100ccc (read), and
   masked write 0x100cc4 bits 18:17 = min(size >> 16, 2).
6. GP100+: clear the address remapper: 0x100c14 bit 18 = 0.
7. Big page size: see 9.1.
8. GP100 only: copy 0x100c80, 0x100cc4, 0x100cc8, 0x100ccc to 0x1fac80, 0x1facc4, 0x1facc8, 0x1faccc. nvgpu's GV100 headers
   (`hw_fb_gv100.h`) name 0x1fac80 and 0x1facc4 HSMMU_PRI_MMU_CTRL and HSMMU_PRI_MMU_DEBUG_CTRL: the MMU of the NVLink high-speed
   hub, which needs the same settings as the hub MMU. The GV100 copy also sets the atomic capability mode in bits 25:24. GP100 is
   the first chip with NVLink, so the copies keep the two MMUs in step.
9. GDDR5 reclocking on GM107 and GM20x uses the Kepler RAM code; see [NVE0Kepler.md](NVE0Kepler.md). nouveau has no clock
   control for GM200+ dGPUs, so the boot clocks are used.

### 7.5 LTC

1. GM107: LTC count = number of clear bits among the low rd32(0x022438) bits of rd32(0x021c14). GM200+: LTC count =
   rd32(0x12006c). Slices per LTC = rd32(0x17e280) >> 28.
2. Allocate compression tag RAM (GM107..GM206, GM20B; 9.3).
3. GM107: 0x17e27c = LTC count; 0x17e278 = tag base; masked write 0x17e264 bit 1 = 1 if 0x100c80 bit 0 is 0 (128 KiB big pages),
   else 0. GM200/GM20B: 0x17e278 = tag base. GP100..GP108: nouveau does nothing (it leaves compression off on these chips).
   GP10B: 0x17e27c = 0x17e000 = 0x100800 = LTC count; 0x160000 = SMMU stream ID << 2.
   Pascal compression set-up as NVIDIA's nvgpu does it on GP10B (`common/ltc/ltc_gp10b.c`, `ltc_gm20b.c`): the Maxwell registers are
   used unchanged. One comptag line covers 64 KiB (`gp10b_fb_compression_page_size`); lines = (memory to cover in MiB) * 16, capped
   at 0x3ffff. Backing size = roundup(lines * GOBs per line per slice (0x17e3f4), L2 cache line size) * slices per LTC * LTC count,
   rounded up to the 4 KiB compressible page, plus LTC count * 2 KiB for the base alignment, rounded up to 64 KiB. Program 0x17e278
   with ceil(backing address / (LTC count * 0x800)); clear the tag lines with 0x17e270/0x17e274/0x17e26c bit 2 in chunks of at most
   16384 lines, polling each slice for up to 2 s; invalidate the CBC (0x17e26c bit 1) after setting the base. For the GP106 dGPU nvgpu
   uses the same sizing and clear code but its HAL leaves the base write out (`init_cbc = NULL` in `gp106/hal_gp106.c`); how the base
   reaches the hardware on the dGPUs is not shown by any source (19).
4. Reload the ZBC tables (11.5) on resume.

Cache maintenance: invalidate = 0x070004 = 1 then poll bits 1:0 == 0; flush = 0x070010 = 1 then poll bits 1:0 == 0.

### 7.6 VPR scrub (GP102..GP108)

Video-protected memory may still be locked from the previous boot (or a VBIOS run). Then the driver cannot use the top of VRAM.

1. Write 0x100cd0 = 2 and read it: if bit 4 is clear, nothing to do.
2. Load `nvidia/<chip>/nvdec/scrubber.bin` as an HS image without boot loader on NVDEC (8.7) and run it; it must finish with
   mailbox 0 = 0.
3. Check 0x100cd0 again: bit 4 must now be clear.

### 7.7 PFIFO

1. Number of PBDMAs: GM107: write 0xffffffff to 0x000204, count the bits that read back set, restore the old value. GM200+:
   rd32(0x002004) & 0xff. Channels: GM107 2048; GM200+ rd32(0x002008).
2. Enable the PBDMAs: 0x000204 = mask of PBDMAs; masked write 0x002a04 bits 0xbfffffff all set.
3. For each PBDMA n: masked write 0x04013c + 0x2000n bits 0x10000100 = 0; 0x040108 + 0x2000n = 0xffffffff; 0x04010c + 0x2000n
   = 0xfffffeff; 0x040148 + 0x2000n = 0xffffffff; 0x04014c + 0x2000n = 0xffffffff; 0x04012c + 0x2000n = 0x000f4240.
4. Read PTOP (5.3) to build the engine list with their runlists, MMU fault IDs, interrupt and reset bits.
5. Allocate USERD: 0x200 bytes per channel, in VRAM, mapped through BAR1; write 0x002254 = 0x10000000 \| (BAR1 address >> 12).
6. Clear and enable interrupts: 0x002100 = 0xffffffff; 0x002140 = 0x7fffffff. Enable bit 0x80000000 (non-stall) only when a
   non-stall event is wanted.
7. Allow the PFIFO interrupt in PMC.

### 7.8 PGRAPH topology and floorsweeping

Read once:

1. `gpc_nr = rd32(0x409604) & 0x1f`. ROP count: GM107: (rd32(0x409604) >> 16) & 0x1f; GM200+: rd32(0x12006c).
2. For each GPC g: `tpc_nr[g] = rd32(0x502608 + 0x8000g)`; `tpc_max` = largest, `tpc_total` = sum. For each PPC p (count per chip,
   1.3): `ppc_tpc_mask[g][p] = rd32(0x500c30 + 0x8000g + 4p)`; a PPC with mask 0 is absent; `ppc_tpc_nr` = popcount; track the
   smallest (`ppc_tpc_min`) and largest (`ppc_tpc_max`) over present PPCs.
3. SM list. Number SMs in TPC-major order: for tpc in 0..tpc_max-1, for gpc in 0..gpc_nr-1, if tpc < tpc_nr[gpc], append
   (gpc, tpc). The SM index is the position in this list. nouveau uses the same order on GM200+, with a note that NVIDIA's order
   differs there. NVIDIA's own nvgpu driver uses exactly this TPC-major order (`gr_gk20a_init_sm_id_table` in `gk20a/gr_gk20a.c`)
   on GM20B, GP10B and GP106; only from GV100 does it switch to a different algorithm. The difference nouveau notes therefore
   concerns NVIDIA's desktop driver, and the TPC-major order is a valid order on these chips. GP100, with two SMs per TPC, is not
   covered by nvgpu (see the hardware-test list in 19).
4. Screen tile map (`tile[0..tpc_total-1]`, the GPC each screen tile goes to) and `screen_tile_row_offset`:
   - GM200 and later with (gpc_nr, tpc_total) = (2, 8): tiles 0,1,1,0,0,1,1,0, row offset 1; (4, 16): tiles
     0,1,2,3,2,3,0,1,3,0,1,2,1,2,3,0, row offset 4; (6, 24): tiles 0,1,2,3,4,5,3,4,5,0,1,2,0,1,2,3,4,5,3,4,5,0,1,2, row offset 5.
   - Otherwise (and on GM107): row offset by tpc_total: 15 -> 6, 14 -> 5, 13 -> 2, 11 -> 7, 10 -> 6, 7 and 5 -> 1, 3 -> 2, 2 and
     1 -> 1; any other count -> the first of 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37, 41, 43, 47, 53, 59, 61 that does not divide
     tpc_total (3 if none). Tiles: sort GPCs by tpc_nr, largest first (stable bubble sort); `mul = (gpc_nr * tpc_max) odd ? 2 : 1`;
     `denom = gpc_nr * tpc_max * mul`; for sorted position i: `frac[i] = tpc_nr[map[i]] * gpc_nr * mul`, `err[i] = frac[i] +
     i * tpc_max * mul - denom / 2`. Then until tpc_total tiles are assigned, loop over i: if `2 * err[i] >= denom`, assign the next
     tile to GPC map[i] and add `frac[i] - denom` to err[i]; else add frac[i].

Program (inside golden-context generation, 7.10, step "floorsweep"):

1. For every SM s = (g, t): write s to TPC_UNIT(g, t, 0x698), GPC_UNIT(g, 0x0c10 + 4t) and TPC_UNIT(g, t, 0x088). GM107 only: also
   GPC_UNIT(g, 0x0c08) = tpc_nr[g] and GPC_UNIT(g, 0x0c8c) = tpc_nr[g].
2. TPCs per GPC: pack tpc_nr of eight GPCs per word, 4 bits each (word i covers GPCs 8i..8i+7); write the four words to
   0x405870 + 4i, and also to 0x406028 + 4i.
3. ROP mapping: pack tile[i] & 7 into 5-bit fields, six per word (`data[i/6] |= (tile[i] & 7) << ((i % 6) * 5)`, i < 32). Compute
   `shift` = number of left shifts of tpc_total until bit 4 is set, and `ntpcv` = tpc_total << shift. `d0 = ntpcv << 16 | shift << 21
   | ((1 << 5) % ntpcv) << 24`; `d1 = OR over i = 1..6 of ((1 << (i + 5)) % ntpcv) << ((i - 1) * 5)`. Write: 0x418bb8 = tpc_total << 8
   \| row_offset; 0x418b08 + 4i = data[i] (i = 0..5); 0x41bfd0 = (tpc_total << 8) \| row_offset \| d0; 0x41bfe4 = d1; 0x41bf00 + 4i =
   data[i]; 0x4078bc = tpc_total << 8 \| row_offset; 0x40780c + 4i = data[i].
4. GM107 only, alpha/beta tables: for i = 0..31: `atarget = max(tpc_total * i / 32, 1)`, `btarget = tpc_total - atarget`, `alpha =
   atarget < btarget`; for each GPC g and PPC p: if alpha then `abits = atarget ? ppc_tpc_nr : 0`, `bbits = ppc_tpc_nr - abits`, else
   `bbits = btarget ? ppc_tpc_nr : 0`, `abits = ppc_tpc_nr - bbits`; from the PPC's TPC mask keep the lowest `abits` set bits as the
   alpha mask and the rest as the beta mask; place them at bit 8g of two 64-bit masks; subtract min(abits, atarget) from atarget and
   min(bbits, btarget) from btarget; if either bit count was non-zero, toggle `alpha`. Write the masks 32 bits per GPC group of four:
   0x406800 + 0x20i + j and 0x406c00 + 0x20i + j for j = 0, 4.. (one word per four GPCs).
5. Distribution skip table: GM107: write 0 to 0x4064d0 + 4i, i = 0..7. GM200+: for each GPC g and PPC p: `m` = the PPC's TPC
   mask, `n` = its TPC count; while `n > ppc_tpc_min`, clear the lowest set bit of `m` and decrement `n`; then `m ^= original mask`
   (the TPCs to skip); OR `m` into byte g of an 8-word (32-byte) array. Write the eight words to 0x4064d0 + 4i.
6. 0x406500: GM107 writes 1, GM200+ write 0.
7. 0x405b00 = (tpc_total << 8) \| gpc_nr.
8. GM107: masked write 0x419f78 bit 3 = 0 (allows loads in fragment-shader helper invocations). The GM20x and Pascal firmware
   lists do not clear it: the `sw_ctx` lists in linux-firmware write 0x419f78 = 0x00010beb (gm200, gm20b), 0x000107eb (gp100, gp102,
   gp107, gp108) and 0x000117eb (gp10b), all with bit 3 set. On those chips the bit is cleared from user space through the FECS
   SET_PRIV_REG path (11.6), as Mesa does.
9. GM200+: TPC mask 0x4041c4 = OR over g of ((1 << tpc_nr[g]) - 1) << (g * tpc_per_gpc), where tpc_per_gpc = 4 (GM200), 5 (GP100,
   GP102, GP104), 3 (GP107), 2 (GP10B), 4 (GM20B).
10. GM200+: SM ID config. For each SM s = (g, t): `dist[s/4] |= ((g << 4) | t) << ((s % 4) * 8)`; GM200/GM20B: `gpcs[g] |= s << (t * 8)`;
    Pascal: `gpcs[g + gpc_max * (t / 4)] |= s << ((t % 4) * 8)` with gpc_max the chip's GPC maximum (1.3). Write `dist[i]` to
    0x405b60 + 4i for i < ceil(tpc_total / 4), and gpcs to 0x405ba0 + 4i (GM200: gpc_nr words; Pascal: 16 words).
11. GP102..GP108: SWDX PES mask 0x4181d0 = OR over g of (rd32(0x500c50 + 0x8000g) & 0xf) << (4g) (done in PGRAPH init, 7.9).

### 7.9 PGRAPH init

GM107..GP108 (dGPU):

1. GP107 and GP108 only, before anything else: reset GR for 50 ms (16).
2. Masked write 0x400500 bits 16 and 0 = 0 (stop FIFO access).
3. GPC MMU: GM107: 0x418880 = 0, 0x418890 = 0, 0x418894 = 0, 0x4188b4 = MMU debug write buffer >> 8, 0x4188b8 = debug read buffer >>
   8. GM200+: 0x418880 = rd32(0x100c80) & 0xf0001fff, 0x418890 = 0, 0x418894 = 0, 0x4188b4 = rd32(0x100cc8), 0x4188b8 =
   rd32(0x100ccc), 0x4188b0 = rd32(0x100cc4).
4. Register list: GM107/GM108: the built-in list (companion [MaxwellPascal.GrInit.md](MaxwellPascal.GrInit.md), "PGRAPH MMIO init");
   GM200+: the `sw_nonctx` firmware list (8.2). Each entry writes `data` to `count` registers starting at `addr` with stride
   `pitch`.
5. Wait for GR idle (11.4).
6. GM107/GM200 only: VBIOS 'P' table settings. In BIT 'P' version 2 with length > 0x63, the dword at +0x60 points to table P0260
   (version 0x10: header byte count at +1, entry count at +2, extra-entry count at +3; entries 4 bytes, then extra entries). For
   entry E (E < 5) write its dword to the control register of pair E and then every extra dword in order to the data register of
   pair E; the pairs are (0x419ed8, 0x419ee0), (0x419ad0, 0x419ad4), (0x419ae0, 0x419ae4), (0x419af0, 0x419af4), (0x419af8,
   0x419afc).
7. 0x503018 bit 0 = 1 (GPC0 unit 0x3018: PE is the stream master).
8. ZCULL: with `bank[]` zeroed, for each group of eight tiles i..i+7 (tile_nr = tpc_total rounded up to 32, or gpc_max * tpc_max when
   the chip has fixed maxima): word = OR of bank[tile[j]] << ((j - i) * 4), incrementing bank[tile[j]] after each use; write to
   GPC_BCAST(0x0980 + (i / 8) * 4). For each GPC g: GPC_UNIT(g, 0x0914) = row_offset << 8 \| tpc_nr[g]; GPC_UNIT(g, 0x0910) =
   0x00040000 \| tpc_total; GPC_UNIT(g, 0x0918) = ceil(0x00800000 / tpc_total). GPC_BCAST(0x3fd4) = the same value.
9. Active LTCs: GPC_BCAST(0x08ac) = rd32(0x100800). GM200+ also GPC_BCAST(0x033c) = rd32(0x100804).
10. Active FBPs for ZROP/CROP: GM107: n = rd32(0x120074); GM200: n = rd32(0x12006c); Pascal: n = rd32(0x12006c) & 0xf. Masked
    write bits 3:0 of 0x408850 and 0x408958 = n.
11. GM107 only, second VBIOS step: BIT 'P' version 2 with length >= 0x2c: the dword at +0x28 points to a table; if its version byte
    is 0x20 and header >= 8, run the init script at the dword +0x04 with the interpreter, saving and restoring 0x619444 around it.
12. GP102..GP108: SWDX PES mask (7.8 step 11).
13. 0x400500 = 0x00010001. 0x400100 = 0xffffffff; 0x40013c = 0xffffffff; 0x400124 = 2.
14. FECS exceptions 0x409c24: GM107/GM200 with nouveau's own firmware 0x000e0001, with NVIDIA firmware 0x000e0000; Pascal 0x000e0002.
15. GM200+: 0x405848 = 0xc0000000; 0x40584c bit 0 = 1.
16. 0x404000 = 0xc0000000; 0x404600 = 0xc0000000; 0x408030 = 0xc0000000; 0x406018 = 0xc0000000; 0x404490 = 0xc0000000;
    0x407020 = 0x40000000; 0x405840 = 0xc0000000; 0x405844 = 0x00ffffff; 0x419cc0 bit 3 = 1.
17. GP100 only: 0x419c9c bits 16 and 17 = 1.
18. For each GPC g and present PPC p: PPC_UNIT(g, p, 0x038) = 0xc0000000.
19. For each GPC g: GPC_UNIT(g, 0x0420), (g, 0x0900), (g, 0x1028), (g, 0x0824) = 0xc0000000. For each TPC t of it: TPC_UNIT(g, t,
    0x508) = 0xffffffff, (0x50c) = 0xffffffff, (0x224) = 0xc0000000, (0x084) = 0xc0000000, (0x430) = 0xc0000000, (0x644) = 0x00dffffe,
    (0x64c) = 0x00000005 on Maxwell or 0x00000105 on Pascal. Then GPC_UNIT(g, 0x2c90) = GPC_UNIT(g, 0x2c94) = 0xffffffff.
20. For each ROP u: ROP_UNIT(u, 0x144) = 0x40000000, (0x070) = 0x40000000, (0x204) = 0xffffffff, (0x208) = 0xffffffff.
21. 0x400108, 0x400138, 0x400118, 0x400130, 0x40011c, 0x400134 = 0xffffffff.
22. Maxwell only: 0x400054 = 0x2c350f63.
23. Load the ZBC tables (11.5).
24. Start the context-switch firmware (7.10).

GM20B (GK20A scheme): 0x40802c = 1; run `sw_nonctx`; wait for FECS and GPCCS scrubbing (0x40910c and 0x41a10c bits 2:1 clear);
wait idle; GPC MMU (7.3 values: 0x418880 = rd32(0x100c80) & 0xf000187f, 0x418890 = 0x418894 = 0, 0x4188b0 = rd32(0x100cc4),
0x4188b4 = rd32(0x100cc8), 0x4188b8 = rd32(0x100ccc), 0x4188ac = rd32(0x100800)); 0x503018 bit 0 = 1; ZCULL as step 8; active
FBPs as GM107 (0x120074); 0x400500 = 0x00010001; 0x400100 = 0x40013c = 0xffffffff; 0x409c24 = 0x000f0000; 0x404000 = 0x404600 =
0xc0000000; shader exception masks 0x419e44 = 0x00dffffe and 0x419e4c = 0x00000005; 0x419d0c = 2; 0x41ac94 = ((1 << tpc_total) -
1) & 0xff) << 16; 0x400108, 0x400138, 0x400118, 0x400130, 0x40011c, 0x400134 = 0xffffffff; ZBC; context-switch firmware.

### 7.10 FECS/GPCCS start and golden context

Start (firmware from NVIDIA, all chips except GM107/GM108 by default):

1. If FECS or GPCCS is managed by ACR (GM200+), ask ACR to boot them (8.6): SEC2 RTOS command on GP102+, PMU RTOS on Tegra, or rerun
   the HS ACR load on GM200/GP100. GM20B GPCCS is not ACR-managed: load `gpccs_inst`/`gpccs_data` into GPCCS by PIO (code at IMEM 0,
   data at DMEM 0).
2. 0x409800 = 0; 0x41a10c = 0; 0x40910c = 0.
3. Start GPCCS then FECS (falcon bases 0x41a000 and 0x409000): read the falcon's CPUCTL (+0x100); if its bit 6 is set (CPUCTL
   alias enabled) write 2 to the alias register +0x130, otherwise write 2 to +0x100. nvgpu names bit 6 CPUCTL_ALIAS_EN
   (`hw_falcon_gp106.h`) and states that once a falcon runs in light-secure mode only the alias register can start it
   (`common/pmu/pmu.c`). It therefore starts ACR-loaded FECS, GPCCS and PMU through +0x130 without testing the bit
   (`gm20b/gr_gm20b.c`, `gm20b/pmu_gm20b.c`). No host code in either driver sets the bit, so it is set while the HS ACR puts
   the falcon into LS mode (an inference from nvgpu's comment, not stated outright). nouveau's test of the bit and nvgpu's
   unconditional use of the alias give the same result after an ACR load.
4. Poll 0x409800 bit 0 set (2 s).
5. FECS method 0x21 with data 0x7fffffff (watchdog timeout), see 11.3.
6. FECS method 0x10: context image size; 0x16: ZCULL image size; 0x25: PM image size.

Start (GM107/GM108 with nouveau's own context-switch firmware): load the hub code/data into FECS and the GPC code/data into
GPCCS by PIO at address 0; then for each register list upload its address ranges to the falcon's DMEM (below); 0x40910c = 0;
0x409100 = 2; poll 0x409800 bit 31 (2 s); the context size is rd32(0x409804). The register-list upload ("csdata") for falcon base
F, list `L`, star offset S, unit base B:

1. F+0x1c0 = 0x02000000 + S; read F+0x1c4 twice and keep the larger value `star`; F+0x1c0 = 0x01000000 + star.
2. Walk all registers of L (each entry expands to count registers of the given pitch); offsets are `addr - B`. Group consecutive
   offsets (step 4, at most 32 per group) and write each group as one word `((n - 1) << 26) | first_offset` to F+0x1c4, adding 4
   to `star` per word.
3. After the last group, F+0x1c0 = 0x01000004 + S; F+0x1c4 = star + 4.

The lists and parameters: hub list at F = 0x409000, S = 0, B = 0; gpc_0 and gpc_1 at F = 0x41a000, S = 0, B = 0x418000; tpc at
F = 0x41a000, S = 4, B = 0x419800; ppc at F = 0x41a000, S = 8, B = 0x41be00.

Golden context (done once; the result is copied into every new context):

1. 0x404170 = 0x12; poll bit 4 clear. Reset FECS: 0x409614 = 0x70; wait 10 us; masked write bits 10:8 = 7; wait 10 us; read back.
   0x404170 = 0x10; poll bit 4 clear. 0x40802c = 1.
2. Allocate a context buffer (CB_RESERVED + context size; CB_RESERVED is the area for the MMIO list), map it into a channel VM, and
   write the context pointer into the channel's instance block: +0x210 = (VA + CB_RESERVED) low \| 4, +0x214 = high.
3. Bind: with NVIDIA firmware, FECS method 0x03 with data 0x80000000 \| (instance >> 12) (11.3) and then write into the context
   buffer words 0x1c = 1, 0x20 = 0, 0x28 = 0, 0x2c = 0. With nouveau firmware: 0x409840 = 0x80000000; 0x409500 = 0x80000000 \|
   (inst >> 12); 0x409504 = 1; poll 0x409800 bit 31.
4. Generate the context content ("main"):
   1. MMIO lists: GM107: the hub, gpc_0, zcull, gpc_1, tpc and ppc lists (companion); GM200+: `sw_ctx`.
   2. Wait idle. Save 0x404154 and write 0.
   3. Page pool, bundle, attribute buffers, attribute setup (11.2) - patch-list writes.
   4. Unit enables: masked writes 0x418c6c bit 0, 0x41980c bit 4, 0x41be08 bit 2, 0x4064c0 bit 31, 0x405800 bit 27, 0x419c00 bit 3, all
      = 1.
   5. Floorsweeping (7.8 steps 1..10).
   6. Wait idle. Bundles: write the bundle list through the bundle port (11.1): GM107 built-in "icmd" list, GM200+ `sw_bundle_init`.
   7. Restore 0x404154.
   8. Method defaults (11.1): GM107 built-in list, GM200+ `sw_method_init`.
   9. Chip fix-ups: GM107: masked writes 0x419e00 bits 0x00808080 = 1, 0x419ccc bit 31 = 1, 0x419f80 bit 31 = 1, 0x419f88 bit 31 = 1.
      GM200: 0x418e94 = 0xc4230000, 0x418e4c = 0x70000000. GM200..GP108: 0x419a3c bits 4 and 2 = 0. GP102: 0x408840 bits 1:0 = 0.
   10. Wait idle.
   GM20B differs in order: sw_ctx, wait idle, save 0x404154 = 0, attribute buffer and setup, unit enables, floorsweep (steps 1, 2, 3 of
   7.8), 0x4064d0..0x4064ec = 0, 0x405b00, 0x408908 = rd32(0x410108) \| 0x80000000, 0x4041c4 (4 bits per GPC), SM ID config,
   wait idle, restore 0x404154, wait idle, method defaults, wait idle, bundles, page pool, bundle buffer.
5. Save: with NVIDIA firmware FECS method 0x09 (WFI golden save) with data 0x80000000 \| (inst >> 12), then clear 0x409b00 bit 31.
   With nouveau firmware: clear 0x409b04 bit 31, write 0x409000 = 0x100, poll 0x409b00 bit 31 clear.
6. Copy the context image (from offset CB_RESERVED, the FECS-reported size) to system memory as the golden image. Clear the
   instance block words 0x210/0x214.

## 8. Firmware

The generic falcon loading steps, the container formats and the signature patching are in [Falcon.md](Falcon.md) sections 7 and
8. The byte layout of every structure named below is in [MaxwellPascal.Firmware.md](MaxwellPascal.Firmware.md). This section
gives what is specific to these chips: which files, which falcon, which descriptor variant and the exact values written.

### 8.1 Firmware files

Files live under `nvidia/<chip>/` in the linux-firmware tree, `<chip>` in lower case (gm200, gm204, gm206, gm20b, gp100, gp102,
gp104, gp106, gp107, gp108, gp10b). GM107/GM108 need no NVIDIA firmware (nouveau's own falcon firmware is used); the file names
`fuc409c`, `fuc409d`, `fuc41ac`, `fuc41ad` may optionally replace it (FECS code/data, GPCCS code/data, loaded by PIO without
signatures).

| File | GM200/204/206 | GM20B | GP100 | GP102/104/106/107 | GP108 | GP10B | Content |
|---|---|---|---|---|---|---|---|
| acr/bl.bin | yes | yes | yes | yes | yes | yes | HS boot loader for the ACR images (nvfw_bin_hdr + nvfw_bl_desc) |
| acr/ucode_load.bin | yes | yes | yes | yes | yes | yes | HS ACR "load": verifies and installs the WPR |
| acr/ucode_unload.bin | yes | - | yes | yes | yes | - | HS ACR "unload": removes WPR protection |
| acr/unload_bl.bin | - | - | - | yes | yes | - | HS boot loader for the unload image on the PMU |
| gr/fecs_bl.bin, fecs_inst.bin, fecs_data.bin, fecs_sig.bin | yes | yes | yes | yes | yes | yes | FECS LS image: boot loader, code, data, signature |
| gr/gpccs_bl.bin, gpccs_sig.bin | yes | - | yes | yes | yes | yes | GPCCS boot loader and signature |
| gr/gpccs_inst.bin, gpccs_data.bin | yes | yes | yes | yes | yes | yes | GPCCS code and data |
| gr/sw_nonctx.bin | yes | yes | yes | yes | yes | yes | PGRAPH register list (address/value pairs) |
| gr/sw_ctx.bin | yes | yes | yes | yes | yes | yes | Context register list (address/index/value triples) |
| gr/sw_bundle_init.bin | yes | yes | yes | yes | yes | yes | Bundle list (address/value pairs) |
| gr/sw_method_init.bin | yes | yes | yes | yes | yes | yes | Method defaults (address/value pairs, class in the address) |
| pmu/desc.bin, image.bin, sig.bin | - | yes | - | - | - | yes | PMU LS RTOS (Tegra) |
| sec2/desc.bin, image.bin, sig.bin | - | - | - | yes | yes | - | SEC2 LS RTOS, version 0 |
| sec2/desc-1.bin, image-1.bin, sig-1.bin | - | - | - | yes | - | - | SEC2 LS RTOS, version 1 (preferred when present) |
| nvdec/scrubber.bin | - | - | - | yes | yes | - | HS VPR scrubber run on NVDEC (7.6) |

No firmware exists for the PMU of GM200..GP108 dGPUs (the PMU only runs HS images there), nor for NVDEC/NVENC video decoding and
encoding on any of these chips (see Open gaps).

Register-list file formats (all little-endian, no header; the entry count is file size / entry size):

| File | Entry | Meaning |
|---|---|---|
| sw_nonctx, sw_bundle_init | {u32 addr, u32 data} | Write `data` to register `addr` (sw_nonctx) or send bundle `addr` with `data` (sw_bundle_init) |
| sw_ctx | {u32 addr, u32 index, u32 data} | Write `data` to register `addr`. Neither nouveau nor NVIDIA's nvgpu (`struct aiv_gk20a` {addr, index, value}, applied in `gk20a/gr_gk20a.c`) uses `index`, and it is 0 in every record of the linux-firmware `sw_ctx.bin` files for gm200, gm20b, gp100, gp102, gp107, gp108 and gp10b (checked with a parsing script). Its meaning is not named; a loader may ignore it |
| sw_method_init | {u32 addr, u32 data} | bits 15:0 of addr = class, bits 31:16 = method index (byte offset = bits 31:16 << 2); send as a method default (11.1). Consecutive entries of the same class form one group; nouveau supports up to 16 classes |

### 8.2 Light-secure (LS) images

Each LS falcon image (FECS, GPCCS, PMU on Tegra, SEC2 on GP102+) consists of a signature, an optional boot loader and the
application (code + data), and is described by these values, computed from the files:

| Value | Meaning |
|---|---|
| bl_size | Boot loader size, 256-byte aligned |
| bl_imem_off | IMEM address of the boot loader |
| app_start | Offset of the application within the image (= bl_size for split images, desc.app_start_offset for desc.bin images) |
| app_size | Application size, 256-byte aligned |
| app_resident_code_offset/size | Code part, relative to app_start |
| app_resident_data_offset/size | Data part, relative to app_start |
| app_imem_entry | Entry point |
| ucode_size | Size of the part loaded as code (includes the boot loader) |
| data_size | Size of the rest |

Split images (`*_bl.bin`, `*_inst.bin`, `*_data.bin`, `*_sig.bin`, used for FECS and GPCCS):

1. Boot loader: `bl.bin` starts with nvfw_bin_hdr; its `header_offset` points to nvfw_bl_desc. The code is at the header's
   `data_offset`, length = nvfw_bl_desc.code_size rounded up to 256. `bl_imem_off = nvfw_bl_desc.start_tag << 8`.
2. Image = boot loader code, then `inst` (code) padded to 256 bytes, then `data` padded to 256 bytes. `app_start = bl_size`;
   code offset 0 size align(inst, 256); data offset align(inst, 256) size align(data, 256); `app_size` = both together; entry 0.
3. `ucode_size = align(app_resident_data_offset, 256) + bl_size`; `data_size = app_size + bl_size - ucode_size`.
4. Signature: `sig.bin` is an lsf_signature on GM200..GM206, GP100, GM20B and GP10B, and an lsf_signature_v1 on GP102..GP108.
   The LSB header (8.4) begins with a copy of it.

desc.bin images (PMU on Tegra, SEC2): `desc.bin` is nvfw_ls_desc for the Tegra PMU and nvfw_ls_desc_v1 for SEC2 (both SEC2
versions); `image.bin` is used as is.
`bl_size = align(desc.bootloader_size, 256)`, `bl_imem_off = desc.bootloader_imem_offset`, `app_start =
desc.app_start_offset`, `app_size = align(desc.app_size, 256)`, resident code/data offsets and sizes from the descriptor, entry =
desc.app_imem_entry; `ucode_size = align(app_resident_data_offset, 256) + bl_size`, `data_size = app_size + bl_size - ucode_size`
(the same formulas).

### 8.3 Heavy-secure (HS) ACR images

`ucode_load.bin` and `ucode_unload.bin` start with nvfw_bin_hdr; `header_offset` points to nvfw_hs_header (with the debug and
production signature locations), which points to nvfw_hs_load_header (non-secure code offset/size, data offset/size, and the
application table). The values used to load:

- `nmem_base` = non_sec_code_off, `nmem_size` = non_sec_code_size (non-secure code).
- `imem_base` = align(apps[0].offset, 0x100), `imem_size` = apps[num_apps] (size of the secure code; the table holds num_apps offsets
  followed by num_apps sizes).
- `dmem_base` = 0; the image offset of the data = data_dma_base, size = data_size.
- The ACR descriptor (flcn_acr_desc, or flcn_acr_desc_v1 on GP102..GP108) is at the start of the data (image offset
  data_dma_base).

Signature patching: read falcon register `debug` (PMU 0xc08, SEC2 0x408, NVDEC 0xd00) of the falcon that will run the image: if bit
20 is set the falcon is in debug mode and the debug signature (`sig_dbg_offset`) must be used, otherwise the production signature
(`sig_prod_offset`). Copy it over the image at `patch_loc`. When the header's magic is 0x10de, `patch_loc` and `patch_sig` are
offsets of 32-bit words in the file that hold the actual location and signature index; with magic 0x3b1d14f0 they are the values
themselves. The patched signature lands inside the data section at offset `patch_loc - data_dma_base` of DMEM.

The HS boot loader (`acr/bl.bin`, and `acr/unload_bl.bin` on GP102+) is placed at the top of IMEM: IMEM address = IMEM size -
boot_size, tag `boot_addr >> 8`, where `boot_addr` = nvfw_bl_desc.start_tag << 8. Its descriptor goes at DMEM 0:

| Chip | Descriptor | Values |
|---|---|---|
| GM200..GP107 | flcn_bl_dmem_desc_v1 (76 bytes) | ctx_dma = 1 (virtual), code_dma_base = VA of the image, non_sec_code_off/size = nmem base/size, sec_code_off/size = imem base/size, code_entry_point = 0, data_dma_base = VA + data image offset, data_size |
| GP108 | flcn_bl_dmem_desc_v2 (84 bytes) | the same values, plus argc = 0, argv = 0 |
| GM20B, GP10B | flcn_bl_dmem_desc (76 bytes) | the same values with the DMA bases stored as address >> 8 in `code_dma_base`/`data_dma_base` and bits 63:40 in `code_dma_base1`/`data_dma_base1` |

Descriptor patch before the load (flcn_acr_desc for GM200/GP100/Tegra, flcn_acr_desc_v1 for GP102..GP108):

| Field | Value |
|---|---|
| wpr_region_id | 1 |
| regions.no_regions | 2 |
| region_props[0].start_addr | WPR start >> 8 |
| region_props[0].end_addr | WPR end >> 8 |
| region_props[0].region_id | 1 |
| region_props[0].read_mask | 0xf |
| region_props[0].write_mask | 0xc |
| region_props[0].client_mask | 0x2 |
| region_props[0].shadow_mem_start_addr (v1 only) | shadow copy start >> 8 |
| ucode_blob_base, ucode_blob_size (Tegra only) | address and size of the non-WPR blob (8.5) |

Expected mailbox 0 at completion: 0 for every load image; 0x1d for the GP102 family "unload" image (nouveau `acr/gp102.c` and
`gp108.c` expect it), 0 for the GM200/GP100 unload. nvgpu (`gp106/acr_gp106.c`) treats mailbox 0 as an error code with 0 meaning
success and reads the ACR capabilities from mailbox 1 after a load; it never runs the unload image, so no second source confirms
or names 0x1d (19).

### 8.4 WPR image construction

The WPR is built as one image, then copied into the protected region (dGPU) or into a separately allocated blob (Tegra):

1. Start with room for 11 wpr_header entries: wpr_header (20 bytes) on GM200..GM206, GP100, GM20B, GP10B; wpr_header_v1 (24
   bytes) on GP102..GP108. GP102..GP108: align to 256 and reserve another 0x100 bytes for the shared sub-WPR headers (left zero).
   The 0x100 equals nvgpu's maximum shared sub-WPR header size (`include/nvgpu/acr/acr_lsfm.h`, LSF_SUB_WPR_HEADERS_TOTAL_SIZE_MAX
   = align(2 use cases * 12 bytes, 256)); nvgpu's own builder (`gp106/acr_gp106.c`) places only (count + 1) such headers there. A sub-WPR header is {u32 use case ID, u32 start address, u32 size in 4 KiB units}; use case 1
   is the VBIOS tables for FRTS (0x100 * 4 KiB = 1 MiB), use case 2 PlayReady shared data (1 * 4 KiB); the array ends with use case
   0xffffffff, and the regions themselves follow later at 4 KiB alignment. The WPR header area before it is sized for the maximum
   of 11 falcons (align(11 * 24, 256)). nvgpu only builds sub-WPRs when its MULTIPLE_WPR feature is on, which it leaves off for
   GP106, and then reserves neither area. Both layouts boot, so the space may stay zero when no sub-WPR is used.
2. For each LS falcon (PMU on Tegra, FECS, GPCCS where ACR-managed, SEC2 on GP102+). The order of the entries is not fixed:
   nouveau adds them in the order the engines register their firmware, while nvgpu on GP106 discovers PMU, FECS, GPCCS, SEC2 and
   inserts each at the head of its list, so it writes them in the reverse order. Both boot, and the ACR walks the header array
   until the 0xffffffff terminator:
   align to 256 and place its LSB header (lsb_header, 124 bytes; lsb_header_v1, 240 bytes with an lsf_signature_v1, on
   GP102..GP108); align to 4096 and place the image (ucode_size + data_size bytes); align to 256 and reserve align(size of its
   boot-loader descriptor, 256) bytes for that descriptor.
3. Fill each wpr_header: `falcon_id`, `lsb_offset` (offset of the LSB header), `bootstrap_owner` (0 = PMU on GM200/GP100/Tegra, 7 =
   SEC2 on GP102+), `lazy_bootstrap` = 1 if an RTOS exists (Tegra PMU, SEC2) and this falcon is not the RTOS, else 0, (`bin_version`
   = the signature's version field, v1 only), `status` = 1 (COPY). Terminate the list with a header whose falcon_id is 0xffffffff.
4. Fill each LSB header: the signature copy, then `ucode_off` = image offset, `ucode_size`, `data_size`, `bl_code_size` = bl_size,
   `bl_imem_off`, `bl_data_off` = offset of its boot-loader descriptor, `bl_data_size` = size of that descriptor, `app_code_off` =
   app_start + app_resident_code_offset, `app_code_size`, `app_data_off` = app_start + app_resident_data_offset, `app_data_size`,
   `flags`.
5. Write each falcon's boot-loader descriptor (below) with addresses relative to the WPR start, then, after the WPR address is known,
   add the WPR start to every DMA base in them.

LSB flags: 0x1 LOAD_CODE_AT_0, 0x4 DMACTL_REQ_CTX, 0x8 FORCE_PRIV_LOAD. nouveau sets: FECS 0; GPCCS FORCE_PRIV_LOAD; PMU (Tegra)
DMACTL_REQ_CTX; SEC2 0.

Boot-loader descriptors written into the WPR (falcon id: PMU 0, FECS 2, GPCCS 3, NVDEC 4, SEC2 7):

| Falcon, chips | Descriptor | Values |
|---|---|---|
| FECS/GPCCS, GM200..GP107 | flcn_bl_dmem_desc_v1 | ctx_dma = 0 (ucode), code_dma_base = image + app_start + app_resident_code_offset, non_sec_code_off = app_resident_code_offset, non_sec_code_size = app_resident_code_size, code_entry_point = app_imem_entry, data_dma_base = image + app_start + app_resident_data_offset, data_size = app_resident_data_size |
| FECS/GPCCS, GP108 | flcn_bl_dmem_desc_v2 | the same values in the v2 layout |
| FECS (and GPCCS on GP10B), GM20B/GP10B | flcn_bl_dmem_desc | the same values, DMA bases >> 8 with the high bits in the `...1` fields |
| GPCCS, GM20B | none | GPCCS is not ACR-managed on GM20B |
| PMU, GM20B/GP10B | loader_config | dma_idx = 0, code_dma_base = (image + app_start + app_resident_code_offset) >> 8 (bits 63:40 in code_dma_base1), code_size_total = app_size, code_size_to_load = app_resident_code_size, code_entry_point = app_imem_entry, data_dma_base = (image + app_start + app_resident_data_offset) >> 8 (high bits in data_dma_base1), data_size = app_resident_data_size, overlay_dma_base = code_dma_base (and overlay_dma_base1), argc = 1, argv = DMEM size - sizeof(nv_pmu_args) (where the arguments are written, 8.8) |
| SEC2, GP102..GP107 version 0 | loader_config_v1 | dma_idx = 6, code_dma_base = image + app_start, code_size_total = app_size, code_size_to_load = app_resident_code_size, code_entry_point = app_imem_entry, data_dma_base = image + app_start + app_resident_data_offset, data_size = app_resident_data_size, overlay_dma_base = code_dma_base, argc = 1, argv = 0x01000000 (EMEM) |
| SEC2, GP102..GP107 version 1, GP108 | flcn_bl_dmem_desc_v2 | ctx_dma = 6, code_dma_base = image + app_start, non_sec_code_off = app_resident_code_offset, non_sec_code_size = app_resident_code_size, code_entry_point = app_imem_entry, data_dma_base = image + app_start + app_resident_data_offset, data_size = app_resident_data_size, argc = 1, argv = 0x01000000 (EMEM) |

The 84-byte descriptor that nouveau calls flcn_bl_dmem_desc_v2 is the one nvgpu calls flcn_bl_dmem_desc_v1
(`include/nvgpu/acr/acr_flcnbl.h`): four reserved words, four signature words, ctx_dma, 64-bit code DMA base, non-secure code
offset and size, secure code offset and size, code entry point, 64-bit data DMA base, data size, argc, argv. So the v2 layout always
has argc/argv. nvgpu fills them for the GP106 PMU (argc = 1, argv = top of DMEM minus the size of the PMU command-line arguments)
and leaves them 0 for the other LS falcons, which run NVIDIA's own firmware there; nouveau passes argc = 1, argv = EMEM for the SEC2
images of linux-firmware. The values a falcon needs depend on its firmware, not on the descriptor.

### 8.5 WPR placement and check

dGPU (GM200/GP100): reserve VRAM of size align(WPR image size, 0x40000) with alignment 0x40000; WPR start = its address, end = start
+ size; write the image there. GP102..GP108: reserve twice that size (same alignment); the lower half (`shadow_start`) receives the
image, the upper half is the WPR (start = shadow_start + half, end = start + half). The HS ACR is told both (8.3) and installs the
image into the WPR. nvgpu does the same on GP106 (`gp106/acr_gp106.c`): the blob is built in a non-WPR area of VRAM, the WPR lies
0x400000 above it, `flcn_acr_desc_v1` gets the non-WPR blob start and size and the shadow start (non-WPR base >> 8), and only the
HS ACR writes the WPR. So the ACR copies the shadow into the WPR; the host never writes the protected range.

In all cases the DMA bases in the boot-loader descriptors are first written relative to the image start and then increased by the
WPR start address, so they point into the WPR (not into the shadow copy or the Tegra blob).

Tegra (GM20B, GP10B): the WPR is a carveout set up by the boot firmware. Read it from 0x100cd4 (below); it must be at least the image
size. Allocate the image ("blob") in ordinary memory; the HS ACR copies it into the WPR (the descriptor's ucode_blob_base and
ucode_blob_size point to it).

Check after the HS load: write 0x100cd4 = 2, read: start = (value & 0xffffff00) << 8; write 0x100cd4 = 3, read: end = ((value &
0xffffff00) << 8) + 0x20000. Both must equal the values given to the ACR, else secure boot failed.

### 8.6 ACR control flow

The ACR state machine of a driver:

1. Build the WPR image (8.4) and place it (8.5).
2. Create the ACR address space: a VMM (9) with its own 4 KiB instance block; map the HS images into it.
3. "Load": boot `ucode_load` (8.7) on the HS falcon: PMU on GM200, GM204, GM206, GP100, GM20B and GP10B; SEC2 on GP102..GP108.
   Check the WPR registers (8.5).
4. If an RTOS is among the LS falcons (Tegra PMU, GP102+ SEC2), start it and wait for its init message (8.8); remember it.
5. To boot LS falcons (for PGRAPH: FECS and GPCCS):
   - With an RTOS: send the bootstrap command(s) (8.8). The SEC2 RTOS can boot FECS, GPCCS and SEC2; the Tegra PMU RTOS can boot
     PMU, FECS and GPCCS.
   - Without an RTOS (GM200..GM206, GP100): the HS load image itself loads every LS falcon whose wpr_header is not lazy. To
     (re)start FECS/GPCCS, run "unload" then "load" again. The HS ACR can boot PMU, FECS and GPCCS.
6. On shutdown or suspend: tell the RTOS to unload (SEC2: command unit UNLOAD, 8.8), then run `ucode_unload` on the PMU
   (GM200/GP100: PMU; GP102+: PMU with `unload_bl`); expected mailbox 0 (GM200) or 0x1d (GP102). Then the protection is gone.

### 8.7 HS image boot on a falcon

1. Reset the falcon. Disable: clear 0x048 bits 1:0, write 0xffffffff to 0x014 (disable interrupts), then, on falcons reset
   through PMC (GM200/GP100 PMU: bit 0x2000; SEC2 and NVDEC: the PTOP reset bit), clear their PMC_ENABLE bit. Enable: on the
   GP102..GP108 PMU and on SEC2 pulse falcon 0x3c0 bit 0 (set, wait 10 us, clear) and wait for the scrub (below); on falcons reset
   through PMC set their PMC_ENABLE bit again. The GP102..GP108 PMU is *not* reset through PMC_ENABLE, only through 0x3c0; SEC2 uses
   both. Scrub wait: read 0x040 (a dummy read-modify-write), then poll 0x10c until bits 2:1 are clear, timeout 10 ms. Finally write
   the value of PMC_BOOT_0 to falcon register 0x084.
2. If the image is run through the ACR VMM (all HS ACR images): set 0x048 bit 0; bind the instance block. GM200/GP100..GP108 PMU:
   write 0xe00 = 4, 0xe04 = 0, 0xe08 = 4, 0xe0c = 5, 0xe10 = 6 (DMA index table: ucode, virtual, physical VRAM, coherent and
   non-coherent sysmem), set 0x090 bit 16, then 0x480 = (1 << 30) \| (target << 28) \| (inst >> 12). SEC2 (and other falcons):
   clear 0x604 bits 2:0, 0x054 = (1 << 30) \| (target << 28) \| (inst >> 12), set 0x090 bit 16, set 0x0a4 bit 3. Target 0 = VRAM,
   2 = coherent sysmem, 3 = non-coherent. Wait (10 ms) for bind status 5, where the bind status is read as: GM200/GP100 PMU: write
   0x200 = 0x30e, then 0x20c bits 14:12; GP102..GP108 PMU and SEC2: 0x0dc bits 14:12 (SEC2 additionally only once 0x008 bit 3 is
   set). Then set 0x004 bit 3 and 0x058 bit 1, and wait (10 ms) until the bind status reads 0.
3. Without a VMM (the NVDEC scrubber): set 0x624 bit 7, write 0x10c = 0.
4. With a boot loader: PIO the boot loader to IMEM (8.3, non-secure, tag boot_addr >> 8) and the boot-loader descriptor to DMEM 0.
   Without a boot loader: PIO the non-secure code to IMEM `nmem_base` (tag nmem_base >> 8), the secure code to IMEM `imem_base` with
   the secure bit (tag imem_base >> 8), and the data to DMEM 0; `boot_addr` = non_sec_code_off.
5. Boot: write mailbox 0 (0x040) = 0xcafebeef; 0x104 = boot_addr; 0x100 = 2. Poll 0x100 bit 4 (halted) for 2 s. Read 0x040 and compare
   with the expected value (8.3). For the ACR images clear interrupt 0x10 by writing it to 0x004; the NVDEC scrubber clears
   nothing. The image failed if the halt poll times out or mailbox 0 differs.

### 8.8 LS RTOS protocols

Both RTOSes use the falcon queue protocol of [Falcon.md](Falcon.md) section 8.7: a command is {u8 unit_id, u8 size, u8 ctrl_flags,
u8 seq_id} followed by the payload; ctrl_flags = 0x1 STATUS \| 0x2 INTR; entries are 4-byte aligned; unit 0 is a REWIND marker that
sends the reader back to the queue start. A writer that finds `head >= tail` and too little space before the queue end (counting
the header) writes a REWIND and continues at the start. Messages are at most 128 bytes.

| RTOS | Command queue head/tail registers | Message queue head/tail | Init message |
|---|---|---|---|
| PMU (GM20B, GP10B) | head 0x10a4a0 + 4*index, tail 0x10a4b0 + 4*index | 0x10a4c8, 0x10a4cc | nv_pmu_init_msg (unit 0x07): queue_info[0] = high-priority command queue, [1] = low-priority command queue, [4] = message queue |
| SEC2 (GP102..GP108) | head 0xa00 + 8*index, tail 0xa04 + 8*index (falcon-relative) | 0xa30, 0xa34 | nv_sec2_init_msg (unit 0x01, type 0): each queue_info entry has an id (0 = command queue, 1 = message queue), index, offset, size |

The init message is read from the message queue at the offset given by the queue's tail register at that moment.

PMU RTOS (Tegra):

1. Before starting the PMU, write nv_pmu_args {..., secure_mode = 1} at DMEM (DMEM size - sizeof(nv_pmu_args)).
2. Start it (the HS ACR loaded it); wait for the init message (interrupt bit 0x40 on the falcon).
3. Send ACR command INIT_WPR_REGION (unit 0x0a, cmd_type 0x00, region_id = 1, wpr_offset = 0); wait for its reply.
4. Per falcon: BOOTSTRAP_FALCON (cmd_type 0x01, flags = 0 = reset yes, falcon_id); the reply's falcon_id must match. GP10B can
   instead send BOOTSTRAP_MULTIPLE_FALCONS (cmd_type 0x03) with a falcon bit mask and wpr base 0.

SEC2 RTOS (GP102..GP108):

1. The HS ACR loads SEC2 and leaves it halted. Enable all its interrupts (0x014 = 0xffffffff), start it (0x100 = 2).
2. Interrupt: read 0x01c (destination), 0x008 (status): pending = status & dest & ~(dest >> 16). Bit 6 (0x40): the first time,
   parse the init message and set up the queues; afterwards receive messages. Clear with 0x004 = 0x40. Bit 4 (0x10): SEC2 halted;
   clear with 0x004 = 0x10.
3. BOOTSTRAP_FALCON: unit 0x08 (ACR), cmd_type 0x00, flags 0 (reset yes; 1 = do not reset), falcon_id; wait up to 1 s for the reply. The
   reply carries the falcon id and an error code; a non-zero error code means the falcon was not booted. (The companion also lists v1
   variants of these messages, which nouveau does not use on these chips.)
4. Shutdown: send a header-only command with unit 0x06 (UNLOAD), then poll 0x100 bit 4 (2 s).

## 9. Memory management

See [MemoryAndFifo.md](MemoryAndFifo.md) for the general model. Instance blocks are 4 KiB; the page directory base sits at instance
+0x200 for every engine.

### 9.1 Page sizes and instance-block PDB word

| Chip | Format | Small page | Big page | Address bits |
|---|---|---|---|---|
| GM107, GM108 | v1 (Fermi/Kepler) | 4 KiB | 128 KiB (0x100c80 bit 0 = 0, nouveau's choice) or 64 KiB (bit 0 = 1), global | 40 |
| GM200..GM206, GM20B | v1 | 4 KiB | 64 KiB or 128 KiB per address space | 40 |
| Pascal | v2 | 4 KiB | 64 KiB, plus 2 MiB pages in PD0 | 49 (system memory DMA addresses: 47 bits) |

Big page selection on GM200+ (0x100c80): write bits 12:11 and 0 as: 64 KiB global = 0x1001 (bit 12 and bit 0); 128 KiB global =
0x0000; per address space = bits 12:11 = 0x1800 set (bit 0 unchanged). nouveau uses per-address-space mode; then bit 11 of the
instance block's PDB word selects 64 KiB for that space.

Instance block page-directory words (+0x200 low/high 32 bits as one 64-bit value, +0x208 = address-space limit - 1):

| Bits of +0x200 | Meaning |
|---|---|
| 1:0 | Aperture of the PDB: 0 VRAM, 2 coherent system memory, 3 non-coherent |
| 2 | Volatile (set for coherent system memory) |
| 4, 5 | Pascal: FAULT_REPLAY_TEX, FAULT_REPLAY_GCC (enable replayable faults; nvgpu `hw_ram_gp10b.h`) |
| 10 | Pascal: page-table format version 2 |
| 11 | GM200+: big page size 64 KiB for this address space (Pascal always sets it) |
| 63:12 | PDB address (4 KiB aligned) |

### 9.2 Page table formats

Version 1 (GM107..GM20B). Two levels: a page directory (PDE 8 bytes) and page tables for small and big pages.

| Address space | PDE covers | Entries per directory | Small-page table entries | Big-page table entries |
|---|---|---|---|---|
| 128 KiB big pages | 2^27 bytes | 2^13 | 2^15 | 2^10 |
| 64 KiB big pages | 2^26 bytes | 2^14 | 2^14 | 2^10 |

PDE (8 bytes), describing the big-page table in the low half and the small-page table in the high half:

| Bits | Field |
|---|---|
| 1:0 | Big-page table aperture: 0 none, 1 VRAM, 2 coherent system memory, 3 non-coherent |
| 3:2 | SIZE of the page tables this PDE points to: 0 full, 1 half, 2 quarter, 3 eighth (UVM `hwref/maxwell/gm107/dev_mmu.h`; nouveau and nvgpu always write 0, full) |
| 31:4 | Big-page table address >> 12 (the entry holds `address >> 8`) |
| 33:32 | Small-page table aperture, same encoding |
| 34 | Small-page table volatile (set for coherent system memory) |
| 35 | Big-page table volatile. GM200+: an entry with both apertures 0 and bit 35 set marks a sparse range |
| 63:36 | Small-page table address >> 12 (the entry holds `address << 24`) |

PTE v1 (8 bytes):

| Bits | Field |
|---|---|
| 0 | Valid |
| 1 | Privileged |
| 2 | Read-only |
| 3 | Encrypted (UVM `dev_mmu.h`; not used by nouveau or nvgpu) |
| 31:4 | Physical address >> 12 (the entry holds `address >> 8`; addresses up to 40 bits). For VRAM and peer memory only bits 28:4 are address; bits 31:29 then hold the peer ID for aperture 1 |
| 32 | Volatile (uncached). GM200+: valid = 0 with bit 32 set marks a sparse page |
| 34:33 | Aperture: 0 VRAM, 1 peer memory (another GPU, UVM `dev_mmu.h`), 2 coherent system memory, 3 non-coherent system memory |
| 35 | LOCK on Maxwell; the Pascal reference names the same bit of the version 1 format ATOMIC_DISABLE |
| 43:36 | Kind (see 9.3) |
| 60:44 | Compression tag line (17 bits, 16 when 0x100c80 bit 12 is set); on GM20x with 64 KiB pages bit 60 is a separate half-line flag (below) |
| 62 | Read disable |
| 63 | Write disable |

Compression applies to big pages only, and one tag line covers 128 KiB of the buffer: the first tag of a mapping is `T = tag
allocation start + (offset in the buffer >> 17)`. With 128 KiB big pages (and on GM107 with either size) the tag field of page n is
`T + n`. On GM20x with 64 KiB big pages nouveau runs a counter `c` that starts at `2T + 1`; for each PTE the tag field is `c >> 1`,
bit 60 is set when `c` is even, then `c` is incremented.
NVIDIA's nvgpu explains the bit (`gk20a/mm_gk20a.c`, `hw_fb_gm20b.h`): 0x100c80 bit 12 is USE_FULL_COMP_TAG_LINE. In that mode one
comptag line covers a full 128 KiB, the tag number goes in bits 59:44 and the top bit of the field (bit 60) selects which 64 KiB half
of the line the page uses. nvgpu sets bit 60 when bit 16 of the page's physical address is set (the page is the upper 64 KiB of
a 128 KiB block), while nouveau derives it from its per-page counter. The rules can differ for a given
placement; a driver should follow NVIDIA's physical-address rule, which matches the hardware meaning of the bit. On GM20B the
compression granularity is 128 KiB and the compressible page 64 KiB.

Big-page "invalid but ignore small" entries (GM107 big table): valid = 0 with bit 1 (privileged) set means the small-page table
decides for that range.

Version 2 (Pascal). Five levels; nouveau's layout:

| Level | Index bits of the VA | Entry size | Table size | Content |
|---|---|---|---|---|
| PD3 (top) | 48:47 | 8 | 4 KiB alloc, 4 entries used | PDE |
| PD2 | 46:38 | 8 | 4 KiB | PDE |
| PD1 | 37:29 | 8 | 4 KiB | PDE |
| PD0 | 28:21 | 16 (dual) | 4 KiB | dual PDE (big + small table) or a 2 MiB PTE |
| PT (big, 64 KiB pages) | 20:16 | 8 | 256 bytes | PTE |
| PT (small, 4 KiB pages) | 20:12 | 8 | 4 KiB | PTE |

PDE v2 (8 bytes; a PD0 entry holds two of them, bytes 0..7 for the big-page table and bytes 8..15 for the small-page table):

| Bits | Field |
|---|---|
| 0 | 0 (a PDE is not a PTE) |
| 2:1 | Aperture: 0 invalid, 1 VRAM, 2 coherent system memory, 3 non-coherent |
| 3 | Volatile (set for coherent system memory). An invalid entry with bit 3 set marks a sparse range |
| 63:4 | Next-level table address >> 8 (the entry holds `address >> 4`; tables are at least 256-byte aligned) |

PTE v2 (8 bytes):

| Bits | Field |
|---|---|
| 0 | Valid |
| 2:1 | Aperture: 0 VRAM, 2 coherent system memory, 3 non-coherent |
| 3 | Volatile. Invalid PTE with bit 3 set = sparse |
| 5 | Privileged. An invalid big-page PTE with bit 5 set means "use the small-page table for this range" |
| 6 | Read-only |
| 7 | Atomic disable: set to forbid atomics on the page (the sources set it on pages mapped through the HMM/PFN path when atomics are not allowed) |
| 8 and up | Physical address >> 12 (the entry holds `address >> 4`). System memory: bits 53:8. VRAM and peer memory: bits 32:8, with the peer ID in bits 35:33 for aperture 1 (peer) (UVM `hwref/pascal/gp100/dev_mmu.h`) |
| 53:36 | Compression tag line, 18 bits (UVM `dev_mmu.h`; nvgpu `hw_gmmu_gp10b.h`). nouveau fills it only on Turing under GSP-RM (one tag per 64 KiB of VRAM, tag for VRAM address A = 1 + (A >> 16)). nvgpu fills it on GP10B with ctag / 64 KiB (one comptag line per 64 KiB, `gp10b_fb_compression_page_size`) |
| 63:56 | Kind |

Bit 4 is ENCRYPTED (UVM `dev_mmu.h`); the drivers leave it 0. The aperture value 1 means peer memory (another GPU over NVLink or
PCIe). In a dual PD0 entry the reference places the big-page table address at bits 53:4 (address >> 8) and the small-page table
fields at bits 66:65 (aperture), 67 (volatile) and 117:72 (address >> 12), which is nouveau's layout above.

A 2 MiB page is mapped by writing a PTE v2 into the low 8 bytes of a PD0 entry (upper 8 bytes zero).

### 9.3 Kinds and compression

The kind selects tiling and compression. The tables (which kinds are valid, which are compressed, and the uncompressed fallback of
each) are in [MaxwellPascal.KindTables.md](MaxwellPascal.KindTables.md): GM107/GM108 use the Fermi/Kepler set, GM200 and later the
GM200 set. For kind k: if table[k] == 0xff the kind is invalid; if table[k] == k it is uncompressed; otherwise k is compressed and
table[k] is the kind to use when no compression tags are available.

Compression tags (GM107..GM206, GM20B):

1. Tag lines: `num_tags = (VRAM size >> 17) / 4`, at most 2^16 or 2^17 (0x100c80 bit 12: 16 bits), rounded up to 64.
2. Tag RAM: `align = LTC count * 0x800`; `margin = max(align, 0x6000)`; size = (num_tags / 64) * 0x6000 + margin + align; allocate in
   VRAM (4 KiB aligned). `tag_base = ceil((address + margin) / align)`; write it to 0x17e278 (7.5).
3. Before mapping a compressed kind, clear the tag range: 0x17e270 = first tag, 0x17e274 = last tag, masked write 0x17e26c bit 2 = 1,
   then for every LTC c and slice s poll 0x14046c + 0x2000c + 0x200s bit 2 clear.
4. In the PTE: see the tag-field rules under PTE v1 in 9.2 (one tag line per 128 KiB; bit 60 on GM20x 64 KiB pages).

Pascal: nouveau maps compressed kinds with their fallback kind (it only uses compressed kinds when GSP-RM manages the GPU, which
these chips do not support). NVIDIA's nvgpu shows that on GP10B the host can set up compression with the Maxwell registers (7.5):
one comptag line per 64 KiB, an 18-bit tag field in PTE v2 bits 53:36 holding ctag / 64 KiB, the CBC base in 0x17e278 and the
clears through 0x17e26c..0x17e274. For the GP100..GP108 dGPUs nvgpu (GP106) sizes and clears the tag store the same way but does not
write the base, so how the base is set on the dGPUs is still open (19).

### 9.4 BARs and TLB invalidate

BAR1 and BAR2 each have an instance block with a page directory (9.1). Bind:

1. BAR1: write 0x001704 = 0x80000000 \| (inst >> 12); poll 0x001710 bits 1:0 == 0 (2 s).
2. BAR2: write 0x001714 = 0x80000000 \| (inst >> 12); poll 0x001710 bits 3:2 == 0 (2 s).
3. To unbind, write 0 (bit 31 clear) to the same register.

GM20B/GP10B have only BAR1 (instance memory is in system memory; BAR1 is mapped uncached).

TLB invalidate after changing page tables:

1. Flush host writes (0x070000 = 1, poll bit 1 clear).
2. Poll 0x100c80 bits 23:16 non-zero (a free invalidate slot), 2 s.
3. Unless invalidating all address spaces: write the PDB to invalidate: 0x100cb8 = aperture (bits 1:0) \| (PDB address >> 12) << 4;
   Pascal also 0x100cec = upper 32 bits of that 64-bit value.
4. Write 0x100cbc = 0x80000000 \| type, type = 0x1 (PAGE_ALL) \| 0x4 (HUB_ONLY, for BAR address spaces) \| 0x2 (ALL_PDB, instead of
   step 3).
5. Poll 0x100c80 bit 15 set (2 s).

### 9.5 MMU faults

On a fault PFIFO raises MMU_FAULT (14.3). The fault is reported per fault unit in 0x002800.. (5.8). Pascal can also deliver
replayable faults (from the TEX and GCC units, when enabled in the instance block) to the fault buffer (5.7) instead.

## 10. Command submission

The channel model is that of Kepler ([NVE0Kepler.md](NVE0Kepler.md)), and the GPFIFO/pushbuffer format is in
[MemoryAndFifo.md](MemoryAndFifo.md). Chip-specific details:

### 10.1 Channel setup

1. Allocate a 4 KiB instance block (VRAM) and the GPFIFO ring (a power of two of 8-byte entries).
2. Point the instance block's page directory at the channel's address space (9.1).
3. RAMFC (in the instance block, offsets from its start). RAMFC is the saved state of a PBDMA: word n is the copy of PBDMA register
   0x040000 + 4n that the hardware loads when the channel is scheduled and stores when it is switched out. The field names below
   are from NVIDIA's nvgpu (`hw_ram_gp10b.h`, `hw_pbdma_gm20b.h`, `hw_fifo_gm20b.h`, and `hw_ram_gk20a.h`/`hw_fifo_gk20a.h` for word 63
   and the PFIFO RUNLIST_TIMESLICE copy; set-up in `gp10b/fifo_gp10b.c` and
   `gk20a/fifo_gk20a.c`), which writes the same values:

| Offset | Value | Field (PBDMA register) |
|---|---|---|
| 0x08 | USERD address, low 32 bits | USERD |
| 0x0c | USERD address, high 32 bits | USERD_HI |
| 0x10 | 0x0000face | SIGNATURE (0x040010): the value the hardware expects in a valid RAMFC |
| 0x30 | 0xfffff902 | ACQUIRE (0x040030): bit 31 semaphore-acquire timeout enabled, bits 30:15 timeout mantissa 0xffff (maximum), bits 14:11 timeout exponent 0xf (maximum), bits 10:7 retry exponent 2 (0x100), bits 6:0 retry mantissa 2. nvgpu names the retry values RETRY_EXP_2 and RETRY_MAN_2 (`hw_pbdma_gm20b.h`); the field widths and units are from NVIDIA's GV100 manual (`dev_pbdma.ref.txt`, same layout): the retry wait is MAN * 2^EXP host clocks (here 8) and the acquire timeout 1024 * MAN * 2^EXP ns (the manual caps the period at 0x7fff8000). nvgpu computes the mantissa and exponent from a configured timeout instead of using the maxima |
| 0x48 | GPFIFO address, low 32 bits | GP_BASE (0x040048) |
| 0x4c | GPFIFO address bits 39:32 \| log2(entries) << 16 | GP_BASE_HI (0x04004c): bits 20:16 LIMIT2 = log2 of the entry count |
| 0x84 | 0x20400000 | PB_HEADER (0x040084): bits 31:29 type 1 = incrementing method (3 = non-incrementing), bit 22 FIRST; level main, subchannel 0, method 0 |
| 0x94 | 0x30000000 \| subdevice ID (nouveau: 0xfff; nvgpu: 1) | SUBDEVICE (0x040094): bits 11:0 subdevice ID, bit 28 status active, bit 29 channel DMA enable |
| 0x9c | 0x00000100 | FORMATS (0x04009c): pushbuffer format FERMI1 (bit 8); GP and MP formats FERMI0 |
| 0xac | 0x0000001f | TARGET (0x0400ac): engine SW (0x1f) until the channel is bound to an engine |
| 0xb8 | 0xf8000000 | nouveau only; no nvgpu header names RAMFC word 46 or PBDMA register 0x0400b8, and nvgpu leaves it 0 (19) |
| 0xe4 | 0x20 for a privileged (kernel) channel, else 0 | HCE_CTRL (0x0400e4): bit 5 HCE privileged mode |
| 0xe8 | channel ID | CHID (word 58): bits 11:0 |
| 0xf4 | Pascal (nvgpu, privileged channels only): 0x100 | CONFIG (word 61, PBDMA 0x0400f4): authentication level privileged |
| 0xf8 | 0x10003080 | RUNLIST_TIMESLICE (word 62, PBDMA 0x0400f8; the PFIFO copy of the same register is 0x002310 + 4n): bits 7:0 timeout 128, bits 15:12 timescale 3, bit 28 enable |
| 0xfc | 0x10000010 | PB_TIMESLICE (word 63, `hw_ram_gk20a.h`; nvgpu's PFIFO register of the same fields is 0x002350 + 4n, `hw_fifo_gk20a.h`): timeout 16, timescale 0, enable (bit 28). nvgpu writes it in its GK20A/GM20B RAMFC set-up (`gk20a_fifo_setup_ramfc`); its GP10B/GP106 set-up leaves word 63 0 |

4. Clear the channel's USERD (0x200 bytes): words at 0x40, 0x44, 0x48, 0x4c, 0x50, 0x58, 0x5c, 0x60, 0x88, 0x8c = 0.
5. Bind: 0x800000 + 8*chid = 0x80000000 \| (inst >> 12).
6. Put the channel (in a TSG on Pascal) into its engine's runlist (10.2) and submit the runlist.
7. Enable: write 0x800004 + 8*chid with bit 10 set (masked write).

To stop: write bit 11 of 0x800004 + 8*chid; preempt (10.3); remove from the runlist; unbind (0x800000 + 8*chid = 0).

### 10.2 Runlists

The engine-to-runlist mapping comes from PTOP. A runlist is an array of 8-byte entries in VRAM (or non-coherent system memory):

| Entry | Word 0 | Word 1 |
|---|---|---|
| TSG header | bits 31:26 number of channels that follow, bits 25:18 timeslice timeout (nouveau 128), bits 15:14 timeslice scale (nouveau 3), bit 13 = 1 (TSG entry), bits 11:0 TSG ID | 0 |
| Channel, Maxwell | channel ID | instance block >> 12 |
| Channel, Pascal | channel ID \| runq << 14 (bit 14: which of the runlist's two PBDMAs serves it) | instance block >> 12 |

Submit: 0x002270 = (target << 28) \| (address >> 12); 0x002274 = (runlist << 20) \| entry count; poll 0x002284 + 8*runlist bit 20
clear (2 s).

### 10.3 Preemption

Channel: 0x002634 = chid. TSG: 0x002634 = 0x01000000 \| tsgid. Poll 0x002634 bit 20 clear (2 s). On Pascal channels are always in TSGs,
so preempt the TSG.

### 10.4 Kick-off

USERD of each channel is 0x200 bytes in the BAR1-mapped USERD array: GP_GET is at +0x88 (read), GP_PUT at +0x8c (written by the
submitter). To submit: write GPFIFO entries, then GP_PUT = index of the next free entry. There is no doorbell register on these
chips; the host polls USERD.

GPFIFO entry (8 bytes): word 0 = push buffer address bits 31:2 (address 4-byte aligned); word 1 = bits 7:0 address bits 39:32, bit 9
= 1 for a "non-main" (subroutine) fetch, bits 30:10 = length in 32-bit words, bit 31 = no-prefetch.

The method stream (headers, subchannels, the host methods 0x0000..0x00ff of the channel class) is that of Kepler; the channel class
methods are listed in [MaxwellPascal.MethodsOther.md](MaxwellPascal.MethodsOther.md).

## 11. Rendering and compute state

### 11.1 Bundle and method-default ports

Lists of "bundles" and "method defaults" are pushed into PGRAPH while a golden context is being built (7.10). The format of the
lists is in 8.1 (firmware) and [MaxwellPascal.GrInit.md](MaxwellPascal.GrInit.md) (GM107 built-in lists).

Bundle port:

1. Write 0x400208 = 0x80000000.
2. For each entry (address A, data D; a list entry with count n > 1 sends n consecutive addresses A, A + pitch, ...): if D differs
   from the previously written value, or this is the first entry, write 0x400204 = D (and 0x40020c = D >> 32 for 64-bit lists).
   Write 0x400200 = A. If `(A & 0xffff) == 0xe100` (the GO_IDLE bundle), wait for GR idle (11.4). Then, after every bundle,
   poll 0x400700 until bit 2 is clear (2 s).
3. Write 0x400208 = 0.

Method-default port: for each class group (class C) and entry (method byte offset M, data D): if D differs from the previous value
(or first entry) write 0x40448c = D; write 0x404488 = 0x80000000 \| C \| (M << 14) (so bits 27:16 hold the method index M / 4).

### 11.2 Global context buffers

Each channel gets three buffers mapped into its address space (privileged mappings), plus its context image. Sizes and patch-list
writes (written through the context's MMIO patch list, see below):

| Buffer | Size | Alignment | Chips |
|---|---|---|---|
| Page pool | 0x8000 (GM107, GM20B), 0x20000 (GM200, Pascal) | 0x100 | all |
| Bundle circular buffer | 0x3000 (GM20B: 0x1800) | 0x100 | all |
| Attribute circular buffer | see below | 0x1000 | all |

Per-chip constants:

| Chip | bundle_min_gpm_fifo_depth | bundle_token_limit | attrib_nr_max | attrib_nr | alpha_nr_max | alpha_nr | gfxp_nr |
|---|---|---|---|---|---|---|---|
| GM107/GM108 | 0x180 | 0x2c0 | 0xff0 | 0xaa0 | 0x1800 | 0x1000 | - |
| GM200..GM206 | 0x180 | 0x780 | 0x600 | 0x400 | 0x1800 | 0x1000 | - |
| GM20B | 0x182 | 0x1c0 | 0x600 | 0x400 | 0xc00 | 0x800 | - |
| GP100, GP10B | 0x180 | 0x1080 | 0x660 | 0x440 | 0xc00 | 0x800 | - |
| GP102, GP104 | 0x180 | 0x900 | 0x4b0 | 0x320 | 0xc00 | 0x800 | 0xba8 |
| GP107, GP108 | 0x180 | 0x300 | 0x15de | 0x540 | 0xc00 | 0x800 | 0xe94 |

Attribute buffer size:

- Maxwell: `0x20 * (attrib_nr_max + alpha_nr_max) * tpc_total`.
- GP100: `s = alpha_nr_max * tpc_total + gpc_nr * attrib_nr_max * ppc_per_gpc * ppc_tpc_max`; size = `(s * 0x20 + 128) & ~127`.
- GP102..GP108: `s = alpha_nr_max * tpc_total + gpc_nr * gfxp_nr * ppc_per_gpc * ppc_tpc_max`; size = `(s * 0x20 + 127) & ~127`.

Patch writes (each is a register/value pair applied when the context loads):

1. Page pool (address `pp`): 0x40800c = pp >> 8; 0x408010 = 0x80000000 (Pascal: 0x8007d800); 0x419004 = pp >> 8; 0x419008 = 0;
   Maxwell also 0x4064cc = 0x80000000 and 0x418e30 = 0x80000000.
2. Bundle buffer (address `b`, size `n`): 0x408004 = b >> 8; 0x408008 = 0x80000000 \| (n >> 8); 0x418e24 = b >> 8; 0x418e28 =
   0x80000000 \| (n >> 8); 0x4064c8 = (min(bundle_min_gpm_fifo_depth, n / 0x20) << 16) \| bundle_token_limit.
3. Attribute buffer (address `a`, size `n`): 0x418810 = 0x80000000 \| (a >> 12); 0x419848 = 0x10000000 \| (a >> 12); 0x419c2c =
   0x10000000 \| (a >> 12); Pascal also 0x419b00 = a >> 12 and 0x419b04 = 0x80000000 \| (n >> 7).
4. Attribute setup. Maxwell: 0x405830 = (attrib_nr << 16) \| alpha_nr; 0x4064c4 = ((alpha_nr / 4) << 16) \| 0xffff; beta offset `bo`
   = 0, alpha offset `ao` = attrib_nr_max * tpc_total; for each GPC g and PPC p (running index n over all GPC/PPC pairs, counting
   absent ones too) where the PPC is present: `as = alpha_nr * ppc_tpc_nr[g][p]`, `bs = attrib_nr * ppc_tpc_nr[g][p]`;
   PPC_UNIT(g, p, 0xc0) = bs; (0xf4) = bo; bo += attrib_nr_max * ppc_tpc_nr[g][p]; (0xe4) = as; (0xf8) = ao; ao += alpha_nr_max *
   ppc_tpc_nr[g][p]; 0x418ea0 + 4n = ((bs / 3) << 16) \| bs.
   GP100: 0x405830 = attrib_nr; 0x40585c = alpha_nr; 0x4064c4 as above; `ao` = 0, `bo` = alpha_nr_max * tpc_total; per present PPC:
   `as = alpha_nr * ppc_tpc_nr[g][p]`, `bs = attrib_nr * ppc_tpc_max`; PPC (0xc0) = bs; (0xf4) = bo; (0xf0) = bs; bo +=
   attrib_nr_max * ppc_tpc_max; (0xe4) = as; (0xf8) = ao; ao += alpha_nr_max * ppc_tpc_nr[g][p]; 0x418ea0 + 4n = bs. Finally
   0x418eec = 0 and 0x41befc = 0.
   GP102..GP108: as GP100 but with `gs = gfxp_nr * ppc_tpc_max`: PPC (0xc0) = gs; GPC_UNIT(g, 0xc44 + 4p) = bs; (0xf4) = bo; (0xf0) =
   bs; bo += gs; the rest as GP100; finally 0x4181e4 = 0x100 and 0x41befc = 0x100.

The MMIO patch list is a 4 KiB buffer of {address, value} pairs, mapped in the channel's address space. In the channel's context
image: with NVIDIA firmware write word 0x10 = number of pairs, 0x14/0x18 = buffer VA low/high, 0x1c = 1, 0x20 = 0, 0x28 = 0, 0x2c =
0, 0xf4 = 0, 0xf8 = 0; with nouveau's firmware word 0x00 = number of pairs and 0x04 = VA >> 8. The context image of a new channel
is a copy of the golden image with these words patched; the instance block gets the context pointer at +0x210/+0x214 (VA \| 4 in
the low word). nvgpu names the fields of instance word 132 (+0x210, `hw_ram_gp10b.h`): bit 2 WFI_MODE (1 = the pointer is a virtual
address in the channel's address space, 0 = physical), bit 3 engine context-switch mode (0 = wait for idle, 1 = foreground), bits
31:12 pointer bits 31:12; word 133 (+0x214) bits 7:0 pointer bits 39:32. nvgpu writes the same "WFI, virtual" combination
(`gk20a/gr_gk20a.c`).

Context image header (the first 256 bytes of the main context image; NVIDIA's names from nvgpu `hw_ctxsw_prog_gp10b.h`, also in
the published `pascal/gp100/dev_ctxsw_prog.h` of open-gpu-kernel-modules):

| Offset | Field |
|---|---|
| 0x08 | Number of GPCs |
| 0x0c | (local per-GPC image) priv register control |
| 0x10 | Patch list count (pairs) |
| 0x14, 0x18 | Patch list address low, high |
| 0x1c | ZCULL mode (1 = no ctxsw, the value written above) |
| 0x20 | ZCULL buffer pointer (address >> 8) |
| 0x28 | PM mode |
| 0x2c | PM buffer pointer |
| 0x3c | Misc options |
| 0x68 | Full preemption buffer pointer (address >> 8, Pascal GfxP/CILP) |
| 0x70 | PMU options |
| 0x80 | Graphics preemption options: bits 1:0, 1 = GfxP |
| 0x84 | Compute preemption options: bits 1:0, 1 = CTA, 2 = CILP |
| 0xa0, 0xa4, 0xa8 | Priv access map configuration, address low, high |
| 0xac, 0xb0, 0xb4 | Context timestamp buffer control, pointer high, pointer |
| 0xd0..0xdc | Number of WFI, CTA, GfxP and CILP save operations (statistics written by FECS) |
| 0xec | Extended buffer control |
| 0xf0 | Context ID (read back by the driver to identify a context) |
| 0xf4 | Number of save operations (in the local per-GPC image: PPC info, PPC count bits 15:0, PPC mask bits 31:16) |
| 0xf8 | Number of restore operations (local image: number of TPCs) |
| 0xfc | Magic value: 0x600dc0de in the main image, 0xad0becab in a local (per-GPC) image |

So the NVIDIA-firmware words patched above are the patch list (0x10..0x18), ZCULL (0x1c, 0x20), PM (0x28, 0x2c) and the save/restore
counters (0xf4, 0xf8).

### 11.3 FECS methods

FECS takes commands through 0x409500 (data) and 0x409504 (method); results arrive in the mailbox 0x409800 (and 0x409804). These
methods are used with NVIDIA's firmware; nvgpu `hw_gr_gp10b.h` gives the same numbers and adds 0x1a (preemption image size), 0x3a
(configure the interrupt-completion option, data = context ID, used to arm CILP preemption) and 0x3d (write a timestamp record).
nouveau's own firmware (GM107/GM108, `engine/gr/fuc/hub.fuc`) implements none of them: it accepts only command 1 (load the channel
whose instance is in the data word) and command 2 (save the current context), answers every other command with error code 1
(bad command) in its scratch register, and reports every firmware method from the pushbuffer with error 3 (bad firmware method).
With that firmware the driver reads the context size from 0x409804 at boot and generates the golden context with command 1 (7.10).

| Method | Data | Before | Completion |
|---|---|---|---|
| 0x03 bind pointer | 0x80000000 \| (instance >> 12) | clear 0x409800 bits 5:4 | 0x409800 bit 4 = done, bit 5 = error |
| 0x04 halt pipeline | 0xffffffff | ctrl sequence | ctrl sequence |
| 0x09 WFI and save golden context | 0x80000000 \| (instance >> 12) | clear 0x409800 bits 1:0 | bit 0 = done, bit 1 = error |
| 0x10 context image size | 0 | 0x409800 = 0 | 0x409800 non-zero = size in bytes |
| 0x16 ZCULL image size | 0 | 0x409800 = 0 | 0x409800 non-zero = size |
| 0x21 watchdog timeout | timeout (0x7fffffff) | 0x409800 = 0 | none awaited |
| 0x25 PM image size | 0 | 0x409800 = 0 | 0x409800 non-zero = size |
| 0x30 register-list image size | 1 | 0x409800 = 0 | 0x409800 non-zero = size |
| 0x31 register-list bind instance | 1; 0x409810 = instance | 0x409800 = 0 | 0x409800 == 1 |
| 0x32 register-list virtual address | 1; 0x409810 = VA >> 8 | 0x409800 = 0 | 0x409800 == 1 |
| 0x38 stop context switching | 0xffffffff | ctrl sequence | ctrl sequence |
| 0x39 start context switching | 0xffffffff | ctrl sequence | ctrl sequence |

"ctrl sequence": 0x409804 = 0xffffffff, 0x409800 = 0, 0x409500 = 0xffffffff, 0x409504 = method; poll 0x409804: 1 = done, 2 =
error (2 s). Methods 0x30..0x32 are for ELPG (power-gating of GR by the PMU); nouveau does not enable them on these chips.

### 11.4 Waiting for idle

GR is idle when (read 0x400700 first, to refresh the engine status): 0x000200 bit 12 is 0 (GR disabled), or 0x40060c bit 0 is 0 and
no context switch is in progress on the GR engine (PFIFO engine status 0x002640 + 8*engine bit 15 clear). Timeout 2 s.

### 11.5 ZBC (zero-bandwidth clear) tables

Index 0 is reserved (disabled); entries 1..15 hold colours, depths (and on GP102+ stencils). The LTC tables (5.6) and the GR
tables must be written with the same values.

GM107..GM206, GM20B (GR side, through a write port):

1. Colour entry i: if its format is not 0, 0x405804, 0x405808, 0x40580c, 0x405810 = the four "ds" words; 0x405814 = format; 0x405820
   = i; 0x405824 = 4 (trigger, write, colour).
2. Depth entry i: if format is not 0, 0x405818 = depth value; 0x40581c = format; 0x405820 = i; 0x405824 = 5 (trigger, write,
   depth).

Pascal (GR side, direct tables, `z = i - 1`):

1. Colour: 0x418010 + 4z, 0x41804c + 4z, 0x418088 + 4z, 0x4180c4 + 4z = the four words (when format is not 0); format into the 7-bit
   field `(z % 4) * 7` of 0x418100 + 4*(z / 4).
2. Depth: 0x418110 + 4z = value; format into the 7-bit field `(z % 4) * 7` of 0x41814c + 4*(z / 4).
3. GP102+ stencil: 0x41815c + 4z = value; format into the 7-bit field `(z % 4) * 7` of 0x418198 + 4*(z / 4). LTC side: 0x17e338
   bits 3:0 = i, 0x17e204 = value.

The colour/depth format codes are those of the ZBC tables in [NVC0Fermi.md](NVC0Fermi.md).

### 11.6 Class-level programming notes

The method lists are in the companions: [MaxwellPascal.Methods3D.md](MaxwellPascal.Methods3D.md) and
[MaxwellPascal.MethodsOther.md](MaxwellPascal.MethodsOther.md). Points that change behaviour:

- **Texture header format.** MAXWELL_A and later understand two TIC layouts. Set SET_SELECT_MAXWELL_TEXTURE_HEADERS (3D method 0x0f10,
  compute method 0x0218) to TRUE to use the Maxwell layout (Mesa does this only on MAXWELL_A and MAXWELL_COMPUTE_A and relies on the
  Maxwell layout without the write on later classes); the layout is given by HEADER_VERSION (bits 87:85 of
  the 256-bit header): 0 one-dimensional buffer, 1 pitch with colour key, 2 pitch, 3 block-linear, 4 block-linear with colour key.
  Layouts: [MaxwellPascal.Descriptors.md](MaxwellPascal.Descriptors.md). NVIDIA's open-gpu-doc class headers keep the method in
  MAXWELL_B, PASCAL_A and PASCAL_B (3D 0x0f10, compute 0x0218, values FALSE/TRUE). They also show that the Kepler header layouts
  (TEXHEADV2/TEXHEAD2) are still defined in `clb097tex.h` and `clb197tex.h` but are gone from `clc097tex.h`/`clc197tex.h`, so a
  Pascal header has only the Maxwell form. NVIDIA's method-default lists (`gr/sw_method_init.bin` of gm200, gp100, gp102, gp108,
  gp10b in linux-firmware) do not set the method. Its reset value on MAXWELL_B is therefore not documented; a driver should write
  TRUE on every class that has the method, which costs nothing (see the hardware-test list in 19).
  Image size limits used by Mesa: 1D and 2D images up to 0x4000 texels before PASCAL_B and 0x8000 from PASCAL_B, 3D 0x4000, cube
  0x8000. Mesa states that the 0x4000 limit before PASCAL_B comes from the copy engine, not from the texture or render units. The
  header fields bound what the texture unit can be told (open-gpu-doc `cl*tex.h`, block-linear layout): Maxwell has a 16-bit
  WIDTH_MINUS_ONE, a 16-bit HEIGHT_MINUS_ONE and a 14-bit DEPTH_MINUS_ONE (at most 65536 x 65536 x 16384); Pascal adds one bit to each
  (WIDTH_MINUS_ONE bits 144:128, HEIGHT_MINUS_ONE_BIT16 at 146, DEPTH_MINUS_ONE_BIT14 at 145: at most 131072 x 131072 x 32768). A 1D
  buffer header holds a 32-bit WIDTH_MINUS_ONE. The render-target and copy-engine limits are not stated by any source.
- **Compute launch.** A dispatch is described by a 256-byte, 256-byte-aligned Queue Meta Data (QMD): version 1.7 on Maxwell (Mesa's
  NVK) or 0.6 (Mesa's gallium driver, Kepler layout), version 2.1 on Pascal. NVIDIA's `clb0c0qmd.h` and `clb1c0qmd.h` define both
  0.6 and 1.7 for the Maxwell compute classes, and `clc0c0qmd.h`/`clc1c0qmd.h` define 1.7, 2.0 and 2.1 for Pascal. Every layout has
  QMD_VERSION in bits 579:576 and QMD_MAJOR_VERSION in bits 583:580. 1.7 keeps every 0.6 field in place and only gives meaning to bits
  that 0.6 marks reserved (the queue and dependent-QMD fields, CWD reference counts, FP32 NaN behaviour, SM disable masks). A 0.6 QMD
  with its reserved bits zero is therefore also a valid 1.7 QMD, consistent with both Mesa drivers working. Whether the hardware reads the
  version fields at all is not stated (19). Launch: SEND_PCAS_A (compute method 0x02b4) = QMD address
  >> 8, then SEND_SIGNALING_PCAS_B (0x02bc) = 3 (invalidate and schedule). MAXWELL_COMPUTE_B adds INVALIDATE_SKED_CACHES (0x0298).
  Indirect dispatch: the grid size words are at QMD byte offset 48: on Pascal three 32-bit words (12 bytes); on Maxwell 8 bytes at
  +48 and 4 bytes at +54. In the Maxwell layouts (0.6 and 1.7) CTA_RASTER_WIDTH is bits 415:384 (bytes 48..51), HEIGHT bits 431:416
  (bytes 52..53), DEPTH bits 447:432 (bytes 54..55) and CTA_RASTER_WIDTH_RESUME bits 479:448 (bytes 56..59), so the 4-byte write at +54
  also overwrites the low 16 bits of WIDTH_RESUME. In the Pascal layouts (2.x) WIDTH is bits 415:384, HEIGHT bits 431:416, bits 447:432
  are reserved and DEPTH is bits 463:448, so the third word must go to +56 and the resume fields live elsewhere (bits 255:192
  in 2.1, bits 1727:1664 in 2.0; `clc0c0qmd.h`, `clc1c0qmd.h`).
- **Shared memory.** Per SM: 64 KiB on SM 5.0 (GM107/GM108), 5.3 (GM20B), 6.0 (GP100) and 6.2 (GP10B); 96 KiB on SM 5.2
  (GM200..GM206) and 6.1 (GP102..GP108). Mesa takes these from NVIDIA's tuning guides; the hardware does not report them.
  SMs per TPC: 2 on GP100, 1 on every other chip here.
- **Shader exceptions.** Methods 0x1528 of the 3D and compute classes (SET_SHADER_EXCEPTIONS) are software methods: the kernel handles
  them when PGRAPH reports an illegal method (0x400100 bit 4): data != 0 writes 0xffffffff to 0x419e44 and 0x419e4c, data == 0 writes
  0 to both.
- **Privileged registers from user space (GM200+).** User space cannot write PGRAPH registers. Mesa uses a macro (3D method 0x3870 in
  gallium) that makes FECS write a register: wait for idle; SET_MME_SHADOW_SCRATCH(0) (method 0x3400) = 0, scratch(1) = value,
  scratch(2) = mask; SET_FALCON04 (method 0x2310) = register address; loop until scratch(0) reads 1. Uses: clear 0x419f78 bit 3 (allow
  loads in helper invocations), clear 0x419e44 bit 14 (warp error report mask), 0x418800 bits 24:23 (conservative rasterization,
  MAXWELL_B and later). The FECS firmware feature behind SET_FALCON04 is NVIDIA's. nouveau's firmware (GM107) does not implement
  it: `hub.fuc` treats every firmware method as an error (11.3), so on GM107 with that firmware these writes fail and the kernel
  must make them itself (7.8 step 8 does it for 0x419f78).
- **Conservative rasterization** exists from MAXWELL_B.
- **SM versions** for the shader compiler: 5.0, 5.2, 5.3, 6.0, 6.1, 6.2 (1.1). The instruction encoding is in
  [ShaderIsa.md](ShaderIsa.md).

## 12. Display

The display engine is described in [DisplayEvo.md](DisplayEvo.md) (method lists in [DisplayEvo.Methods.md](DisplayEvo.Methods.md)).
Device-specific points:

| Item | GM107 | GM200..GM206 | GP100 | GP102..GP108 |
|---|---|---|---|---|
| Root class | GM107_DISP 0x9470 | GM200_DISP 0x9570 | GP100_DISP 0x9770 | GP102_DISP 0x9870 |
| Core channel | 0x947d | 0x957d | 0x977d | 0x987d |
| Base / overlay / cursor | GK110 base, GK104 overlay and cursor | same | same | same |
| Channel control | GF119 scheme | GF119 scheme | GF119 scheme | GP102 scheme (below) |

SOR registers below are at the given address + 0x800 * SOR index. GM107 DisplayPort training patterns: masked write (mask
0x1f1f1f1f) of 0x61c110 when the SOR's link mask includes link A (bit 0), else 0x61c12c; values: pattern 0 (off) 0x10101010, 1
0x01010101, 2 0x02020202, 3 0x03030303, 4 0x1b1b1b1b (one byte per lane).

GM200 DisplayPort drive, per lane (byte `shift = lane * 8`, lanes map 1:1), registers + 0x800 * SOR + 0x80 for link B: 0x61c118
byte = drive current, 0x61c120 byte = pre-emphasis, 0x61c13c byte = "pc" (post-cursor) value; 0x61c130 bits 11:8 = "pu" value
(4 bits), written when the new value is larger than the current one or for lane 0. The values come from the VBIOS DP table
([VideoBios.md](VideoBios.md)). HDMI 2.0 (GM200+): masked write of 0x61c5bc + 0x800 * SOR bits 1:0: bit 1 = TMDS character rate
above 340 MHz, bit 0 = scrambling enabled (set when scrambling is used at high speed, or at low rates if the sink asks for it).

SOR routing (GM200+). Each output (DCB "or" index `o`) has two sublink routing words: 0x612308 + 0x100*o (sublink A) and
0x612388 + 0x100*o (sublink B), equivalently 0x612308 + 0x80*m with m = 2o + s. Bits 3:0 = SOR index + 1 (0 = not routed), bit
4 = which link of that SOR (0 = A, 1 = B). To route: for each sublink the output uses (A first), masked write bits 4:0 = (link
<< 4) \| (sor + 1), where link starts at 1 if the SOR is used through its link B (single-link on B) and increments after
sublink A. To read back the routing, the SOR must be the same in both used sublinks. I2C/AUX: eight DP AUX channels; bit 16 of
0x00d968 + 0x50*aux enables automatic DPCD reads (clear it around a manual transaction). The GM200 AUX channel registers
(0x00d930 + 0x50*ch..) and pad-mode registers (0x00d970/0x00d97c + 0x50*pad), and the transaction sequence, are in
[DisplayEvo.md](DisplayEvo.md) section 12.11.

HD audio present: read 0x08a15c; if bit 30 is clear use instead 0x101034 (GM200..GM206) or rd32(0x10ebb0) >> 8 (GP100+). Bit n of
the value used set = SOR n has an HD-audio stream.

GP102 channel start-up (DMA channel `ctrl`, push buffer `push`):

1. 0x611494 + 0x10*ctrl = push buffer descriptor (as for GF119), 0x611498 + 0x10*ctrl = 0x00010000, 0x61149c + 0x10*ctrl =
   0x00000001.
2. Masked write 0x610490 + 0x10*ctrl bit 4 = 1.
3. 0x640000 + 0x1000*ctrl = saved put pointer.
4. 0x610490 + 0x10*ctrl = 0x00000013 (core channel, ctrl 0: 0x01000013).
5. Poll bit 31 of 0x610490 + 0x10*ctrl clear (2 s).

GP102 channel error: 0x6111f0 + 12*chid (bits 11:2 method), 0x6111f4 + 12*chid (data), 0x6111f8 + 12*chid (a third word nouveau
only logs); acknowledge with 0x61009c = 1 << chid and 0x6111f0 + 12*chid = 0x90000000.
No source documents these registers for GP102. NVIDIA's GV100 display manual (`open-gpu-doc/manuals/volta/gv100/
dev_display_withoffset.ref.txt`) has the same three-word, 12-byte-stride group at 0x611020 + 12*i: EXCEPT (bits 11:0 method offset,
bits 14:12 reason: 1 pushbuffer error, 2 trap, 3 reserved method, 4 invalid argument, 5 invalid state, 7 unresolvable handle; bits
29:28 restart mode: 0 resume, 1 skip, 2 replay; bit 31 restart trigger), EXCEPTARG (the method's data) and EXCEPTERR (bits 23:0
error code). Read with that layout, nouveau's acknowledge value 0x90000000 means "restart, skipping the failed method", and the third
word is the error code. Applying the GV100 layout to GP102 is an inference; the hardware-test list in 19 has the check.

## 13. Video and other engines

### 13.1 Copy engines

PTOP lists the copy engines and their runlists. Interrupt status per CE instance i:

| Chips | Mask | Status | Launch error |
|---|---|---|---|
| GM107..GM206, GM20B | 0x104904 + 0x1000*i | 0x104908 + 0x1000*i | 0x104f14 + 0x1000*i (clear by writing 0) |
| Pascal | 0x10440c + 0x80*i | 0x104410 + 0x80*i | 0x104418 + 0x80*i, bits 3:0 code |

Status bits: 0 BLOCKPIPE, 1 NONBLOCKPIPE, 2 LAUNCHERR. Pascal launch error codes: 0 NO_ERR, 1 2D_LAYER_EXCEEDS_DEPTH, 2
INVALID_ALIGNMENT, 3 MEM2MEM_RECT_OUT_OF_BOUNDS, 4 SRC_LINE_EXCEEDS_PITCH, 5 SRC_LINE_EXCEEDS_NEG_PITCH, 6 DST_LINE_EXCEEDS_PITCH,
7 DST_LINE_EXCEEDS_NEG_PITCH, 8 BAD_SRC_PIXEL_COMP_REF, 9 INVALID_VALUE, 0xa UNUSED_FIELD, 0xb INVALID_OPERATION, 0xc NO_RESOURCES,
0xd INVALID_CONFIG. Write the handled bits back to the status register to clear them. Copy class methods:
[MaxwellPascal.MethodsOther.md](MaxwellPascal.MethodsOther.md).

### 13.2 NVDEC, NVENC

NVDEC (one instance, from GM107) and NVENC (up to three) are falcons found through PTOP. Their firmware is not available to open
drivers, so decoding and encoding cannot be implemented from these sources (Open gaps). On GP102..GP108 NVDEC is needed for the
VPR scrubber (7.6); its falcon debug register is 0xd00 and it is reset through PMC_ENABLE.

### 13.3 SEC2

GP102..GP108 only. Falcon found through PTOP; reset through PMC_ENABLE plus its own reset register 0x3c0 bit 0; debug register 0x408;
EMEM at DMEM addresses from 0x01000000; queues at 0xa00/0xa04 (command, stride 8) and 0xa30/0xa34 (message). Role: runs the HS ACR,
then the LS RTOS of 8.8.

## 14. Interrupts

### 14.1 Dispatch

PMC (5.1) tells which unit interrupted. Per unit:

| Unit | Status register | Handling |
|---|---|---|
| PFIFO | 0x002100 | 14.3, 14.4 |
| PGRAPH | 0x400100 | 14.2 |
| CE | 13.1 | log, clear |
| LTC | 0x00017c (Maxwell) / 0x0001c0 (Pascal), then per slice 0x14040c.. | log causes (5.6), write the slice status back |
| FB | 0x000100 bits 0x08000000 and 0x00002000 | MMU/FB error reporting. Bit 13 (0x2000) is PFB (NVIDIA `gp100-msi-intr.txt`, nvgpu); the cause registers behind it are not decoded by nouveau, and bit 27 (0x08000000) is unnamed (19) |
| Fault buffer | 0x002a7c/0x002a80 | consume entries between GET and PUT, then write GET |
| PRIVRING | 0x120058, 0x12005c | log station error registers (5.4), ack with 0x12004c = 2; GM20B: reset the ring (7.3) if 0x120058 bits 2:0 are set |
| SEC2 / PMU falcon | falcon 0x008 & 0x01c | 8.8 |
| THERM | 0x020100 | alarms (15) |

### 14.2 PGRAPH

On entry read: instance of the current context = 0x409b00 bits 27:0 (<< 12), status 0x400100, trapped method 0x400704 (method bits
13:2, subchannel bits 18:16), data 0x400708, data-error code 0x400110, class of the subchannel 0x404200 + 4*subc.

| Bit | Meaning | Action |
|---|---|---|
| 0x1 | Notify | Ignore, clear |
| 0x10 | Illegal method | Run the software method (11.6) or report; clear |
| 0x20 | Illegal class | Report; clear |
| 0x80000 | FECS (context switch firmware) | Read FECS status; clear |
| 0x100000 | Data error | Report with code 0x400110; clear |
| 0x200000 | Trap (unit exceptions) | Decode the trap registers as on Kepler ([NVE0Kepler.md](NVE0Kepler.md)); clear |

Clear by writing the bit to 0x400100. Finally write 0x400500 = 0x00010001 to let PGRAPH continue.

### 14.3 PFIFO and MMU faults

PFIFO interrupt bits are in 5.8. MMU_FAULT: 0x00259c gives the fault units with a pending fault; for each unit u read 0x002800 +
0x10u (instance >> 12), 0x002804/0x002808 (address), 0x00280c (info), handle, and write BIT(u) to 0x00259c.

Info word decoding:

| Field | Maxwell | Pascal |
|---|---|---|
| Reason | bits 3:0 | bits 4:0 |
| Hub (1) or GPC (0) client | bit 6 | bit 20 |
| Access | bit 7 (0 read, 1 write) | bits 18:16 (0 read, 1 write) |
| Client | bits 13:8 | bits 14:8 |
| GPC number | bits 28:24 | bits 28:24 |

Reasons: 0 PDE, 1 PDE_SIZE, 2 PTE, 3 VA_LIMIT_VIOLATION, 4 UNBOUND_INST_BLOCK, 5 PRIV_VIOLATION, 6 RO_VIOLATION, 7 WO_VIOLATION, 8
PITCH_MASK_VIOLATION, 9 WORK_CREATION, 0xa UNSUPPORTED_APERTURE, 0xb COMPRESSION_FAILURE, 0xc UNSUPPORTED_KIND, 0xd REGION_VIOLATION,
0xe BOTH_PTES_VALID, 0xf INFO_TYPE_POISONED.

Hub clients 0x00..0x1f: VIP, CE0, CE1, DNISO, FE, FECS, HOST, HOST_CPU, HOST_CPU_NB, ISO, MMU, MSPDEC, MSPPP, MSVLD, NISO, P2P, PD,
PERF, PMU, RASTERTWOD, SCC, SCC_NB, SEC, SSYNC, GR_CE, CE2, XV, MMU_NB, MSENC, DFALCON, SKED, AFALCON.

GPC clients: 0x00..0x0b L1_0, T1_0, PE_0, L1_1, T1_1, PE_1, L1_2, T1_2, PE_2, L1_3, T1_3, PE_3; 0x0c RAST; 0x0d GCC; 0x0e GPCCS;
0x0f..0x12 PROP_0..PROP_3; 0x13..0x1e L1_4, T1_4, PE_4, L1_5, T1_5, PE_5, L1_6, T1_6, PE_6, L1_7, T1_7, PE_7; 0x1f GPM; 0x20..0x23
LTP_UTLB_0..3; 0x24 GPC_RGG_UTLB.

Fault units (engines) with fixed numbers; GR, CE, NVDEC, NVENC and SEC2 take their fault ID from PTOP:

| Unit | Maxwell | Pascal |
|---|---|---|
| 0x01 | DISPLAY | DISPLAY |
| 0x02 | CAPTURE | - |
| 0x03 | IFB | IFB |
| 0x04 | BAR1 | BAR1 |
| 0x05 | BAR2 | BAR2 |
| 0x06 | SCHED | HOST0 |
| 0x07..0x0e | HOST0..HOST7 | HOST1..HOST8 |
| 0x0f | HOSTSR | HOST9 |
| 0x10 | - | HOST10 |
| 0x13 | PERF | PERF |
| 0x17 | PMU | PMU |
| 0x18 | PTP | PTP |
| 0x1f | - | PHYSICAL |

Recovery: for a BAR1/BAR2 fault, rewrite 0x001718 with its own value after fixing the mapping; for an engine fault, find the channel
from the instance address, disable it (10.1), mark its engine faulted, preempt, reset the engine through its PMC_ENABLE bit if it
stays busy, clear the runlist fault with 0x00262c = BIT(runlist), and resubmit the runlist.

Other PFIFO causes: BIND_ERROR code 0x00252c bits 7:0: 1 BIND_NOT_UNBOUND, 2 SNOOP_WITHOUT_BAR1, 3 UNBIND_WHILE_RUNNING, 5
INVALID_RUNLIST, 6 INVALID_CTX_TGT, 0xb UNBIND_WHILE_PARKED. SCHED_ERROR: code 0x00254c. CHSW_ERROR: status 0x00256c, written back.
RUNLIST_EVENT: 0x002a00 bit per runlist, written back. DROPPED_MMU_FAULT: 0x00259c read for logging.

### 14.4 PBDMA

0x0025a0 gives the PBDMAs with an interrupt. For PBDMA n: status = 0x040108 + 0x2000n & enable 0x04010c + 0x2000n; method address
0x0400c0 + 0x2000n (method bits 13:2, subchannel bits 18:16), data 0x0400c4 + 0x2000n, channel 0x040120 + 0x2000n bits 11:0.

INTR_0 bits: 0x1 MEMREQ, 0x2 MEMACK_TIMEOUT, 0x4 MEMACK_EXTRA, 0x8 MEMDAT_TIMEOUT, 0x10 MEMDAT_EXTRA, 0x20 MEMFLUSH, 0x40 MEMOP,
0x80 LBCONNECT, 0x100 LBREQ, 0x200 LBACK_TIMEOUT, 0x400 LBACK_EXTRA, 0x800 LBDAT_TIMEOUT, 0x1000 LBDAT_EXTRA, 0x2000 GPFIFO, 0x4000
GPPTR, 0x8000 GPENTRY, 0x10000 GPCRC, 0x20000 PBPTR, 0x40000 PBENTRY, 0x80000 PBCRC, 0x100000 XBARCONNECT, 0x200000 METHOD, 0x400000
METHODCRC, 0x800000 DEVICE (a method for a software object: run it in software), 0x2000000 SEMAPHORE, 0x4000000 ACQUIRE, 0x8000000
PRI, 0x20000000 NO_CTXSW_SEG, 0x40000000 PBSEG, 0x80000000 SIGNATURE.

After handling: write 0x0400c0 + 0x2000n = 0x80600008 (replaces the faulting method so the PBDMA can continue), then write the
status back to 0x040108 + 0x2000n, then 0x0025a0 = BIT(n).
NVIDIA's nvgpu (`gk20a/fifo_gk20a.c`, `hw_pbdma_gm20b.h`) names the METHOD0 fields: bit 31 VALID, bit 22 FIRST, bits 18:16 subchannel,
bits 13:2 method address (dword index). It resets a faulting method to VALID | FIRST | address of the NOP method (byte 0x8), i.e.
0x80400008, so the PBDMA executes a harmless NOP in its place. nouveau's 0x80600008 also sets bit 21, which no nvgpu header names
(19); both values replace the method with a NOP. nvgpu does this for METHOD, PBENTRY (also resetting PB_HEADER 0x040084 to FIRST
\| non-incrementing type, 0x60400000) and DEVICE interrupts. For DEVICE (software method) interrupts it walks the four method slots
METHOD0..3 (0x0400c0 + 8i) and resets only those whose subchannel is 5, 6 or 7: those subchannels carry software methods.

INTR_1 (0x040148 + 0x2000n, enable 0x04014c + 0x2000n): 0x1 HCE_RE_ILLEGAL_OP, 0x2 HCE_RE_ALIGNB, 0x4 HCE_PRIV, 0x8
HCE_ILLEGAL_MTHD, 0x10 HCE_ILLEGAL_CLASS; extra information in 0x040150/0x040154 + 0x2000n; write the status back.

## 15. Power, clocks, thermal, reset

Temperature:

| Chips | Register | Decoding |
|---|---|---|
| GM107..GM206 | 0x020400 | Degrees C. Valid only when fuse word 0x1a8 (BAR0 0x021100 + 0x1a8 = 0x0212a8) reads 1; otherwise the chip has no usable sensor |
| Pascal dGPU | 0x020460 | bit 29 = valid (no reading when clear), bit 30 = value comes from the shadow sensor; temperature in degrees C = (value & 0x1fff8) >> 8. nvgpu (`hw_therm_gp106.h`) names the register TSENSE: bits 16:3 a signed fixed-point value with 5 fraction bits (range -40 to 135 degrees C), bits 30:29 state (1 valid, 2 shadow) |

Sensor set-up (GM107..GM206, at therm init and resume): if fuse 0x1a8 reads 1, masked write 0x020008 bits 31 and 15 = 1 and 0,
masked write 0x02000c bits 31, 1 and 0 = 0, then wait 20 ms for the reading to settle. GM107 also starts the fan tachometer:
masked write 0x00e720 bits 1:0 = 2; if the VBIOS GPIO table has a tachometer line, write its line number to 0x00d79c bits 7:0,
0x00e724 = crystal frequency in Hz, and set 0x00e720 bit 0; finally clear 0x00e720 bit 1. Shutdown: 0x020000 = 0 (disable the
thermal interrupts), 0x020100 = 0xffffffff (acknowledge them), 0x001100 = 0x00010000 (acknowledge the PBUS bit).

Thermal thresholds: the hardware has the g84 alarm registers ([NV50Tesla.md](NV50Tesla.md): 0x020000 interrupt enables,
0x020480/0x020484 shutdown temperature/hysteresis, 0x0204c4 fan boost, 0x0204c0 critical, status 0x020100), but nouveau programs
none of them on these chips: it polls the temperature in software and reacts itself. Pascal: no thresholds are programmed by
nouveau, and NVIDIA's nvgpu programs none on GP106 either (temperature limits on the dGPUs belong to NVIDIA's PMU firmware).
Whether the g84 alarm registers still work on GM200..GP108 is a hardware test (19).

Thermal slowdown on the Tegra parts (nvgpu `common/therm/therm_gm20b.c`; `therm_gp10b.c` is the same). The SoC's thermal sensors
raise three external events, and the GPU slows its clock on them:

1. 0x020798 (USE_A) = 0x7: enable external events 0..2.
2. 0x020700, 0x020704, 0x020708 (EVT_EXT_THERM_0/1/2): slowdown factor in bits 13:8 = 0x2, 0x6, 0xe.
3. Gradual slowdown table: 0x0202c8 (table 0) holds five 6-bit factors 0x1, 0x2, 0x6, 0xe, 0xe, and 0x0202cc (table 1) five times
   0xe. Factor codes: 1 = divide by 1.5, 2 = by 2, 6 = by 4, 0xe = by 8.
4. 0x0203c0 (CLK_TIMING(0)): enable gradual slowdown. 0x020130 (CONFIG2): bit 31 gradual-slowdown enable, bit 24 extended slowdown
   factor. 0x0202c4 (GRAD_STEPPING1): bits 16:0 step duration = 32. 0x0202c0 (GRAD_STEPPING0): bit 0 feature enable.

The idle slowdown factor of each clock is at 0x020160 + 4*i (bits 21:16). For engine-level clock gating nvgpu sets the idle filter
in each engine's gate control 0x020200 + 4*engine (the PFIFO engine ID): exponent 9, mantissa 2 (2 << 9 = 1024 clocks idle before
gating) on GM20B and GP10B, exponent 2, mantissa 1 on GP106; it clears the FECS and hub MMU idle filters at 0x020288/0x02028c
(`therm_gm20b.c`, `therm_gp10b.c`, `therm_gp106.c`).

Fan (GM107 only, PWM output): divider 0x10eb20 bits 12:0, duty 0x10eb24 bits 12:0 (read). Set: masked write 0x10eb10 bits 12:0 =
divider, 0x10eb14 = duty \| 0x80000000. PWM input clock = crystal frequency. Fan tachometer: GT215 scheme. GM200 and Pascal: no fan
control in nouveau; the VBIOS PRE_OS PMU application (7.2) controls the fan.

Clocks and voltage: GM107/GM108 use the Kepler clock and voltage code ([NVE0Kepler.md](NVE0Kepler.md)). GM200..GP108 dGPU clocks
cannot be changed by open drivers here (the PMU firmware that NVIDIA uses for it is not available); the boot clocks are used.
GM20B and GP10B: see [Tegra.md](Tegra.md).

Reset: units are reset through PMC_ENABLE (5.1); engines listed in PTOP use their PTOP reset bit. A falcon is reset as in 8.7 step
1. GR: PMC_ENABLE bit 12 (0x1000).

Suspend/resume: the WPR protection and every falcon's state are lost when the GPU loses power, and 0x02240c bit 1 drops to 0.
Before suspend: stop the RTOS (SEC2 UNLOAD, 8.8), run the HS unload image (8.6), and save what must survive in VRAM-less states
(the golden context image is kept in system memory). On resume: treat the GPU as not posted and rerun the devinit (7.2), then
repeat the start-up of 7 (MC, FB, LTC, MMU, BARs, VPR scrub, ACR with a rebuilt WPR image, PFIFO, PGRAPH), reload the ZBC tables
and resubmit the runlists.

## 16. Quirks and workarounds

| Quirk | Chips | Workaround |
|---|---|---|
| GR stops answering PRI accesses after SEC2 boots FECS/GPCCS, mostly on cold boot | GP107, GP108 | Before PGRAPH init: clear PMC_ENABLE bit 12 (0x1000), read 0x000200, wait 50 ms, set bit 12, read back. NVIDIA's driver does not need this; root cause unknown |
| Non-secure falcons cannot reach memory on Tegra without ACR | GM20B | Write 0x100ce4 = 0xffffffff when running without secure boot |
| 0x000260 | all here | Do not write it; the Fermi/Kepler "unk260" toggles around firmware loads do not apply |
| Compression on Pascal | GP100..GP108 | Use the uncompressed fallback kinds (9.3) |
| Screen tile mapping | GM200+ with 2/8, 4/16, 6/24 GPC/TPC counts | Use the fixed tables of 7.8; the general algorithm produces mappings that fail there |
| SM ID order | GM200+ | nouveau uses the GM107 (TPC-major) order, which NVIDIA's nvgpu also uses on GM20B, GP10B and GP106 (7.8); NVIDIA's desktop driver is said by nouveau to differ |
| VPR locked at boot | GP102..GP108 | Run the NVDEC scrubber (7.6) before using VRAM |
| ACR without RTOS | GM200..GM206, GP100 | Restarting FECS/GPCCS needs a full unload + load of the HS ACR |
| Address remapper | GP100+ | Clear 0x100c14 bit 18 |
| GP100 FB | GP100 | Copy 0x100c80/0x100cc4/0x100cc8/0x100ccc to 0x1fac80.. (the NVLink high-speed hub MMU's copies, 7.4 step 8) |
| Helper invocation loads | GM107, and GM200+ through user-space SET_PRIV_REG | Clear 0x419f78 bit 3 |

## 17. Kernel-to-user interface

The kernel driver owns PFIFO, the MMU, ACR, PGRAPH initialisation and the ZBC tables. User space (Mesa) builds push buffers with the
classes of 1.3 and submits them through GPFIFO entries. What user space needs from the kernel:

1. The chip identity (chipset from PMC_BOOT_0) and the class numbers of 1.3, so it picks the right methods and QMD/TIC layouts.
2. GPU topology for compute: GPC count, TPCs per GPC, SMs per TPC, and the shared memory size (11.6).
3. Address spaces with a choice of big page size (64 or 128 KiB on GM200+; always 64 KiB on Pascal) and support for sparse
   mappings (9.2), and mapping with a kind (compressed kinds only where tag lines are available, 9.3).
4. Channels in TSGs (mandatory on Pascal), with GPFIFO and USERD access (10).
5. ZBC table entries: user space asks the kernel to add a colour/depth(/stencil) value; the kernel writes both the LTC and the GR
   tables (11.5).
6. Software methods: 0x1528 (11.6) and methods for software objects (PBDMA DEVICE interrupt).
7. Optionally, the replayable fault buffer (class 0xB069).
8. Error notification on MMU faults and engine errors, with the channel that caused them.

Privileged register writes needed by Mesa go through the FECS firmware (11.6), not through the kernel.

## 18. Implementation checklist

1. Identify the chip from PMC_BOOT_0 and pick the block variants (1.3).
2. MC: enable units, set up interrupt masks per scheme (7.1); MSI re-arm per chip (4).
3. Post the GPU if needed: host scripts on GM107/GM108, PMU devinit on GM200+ (7.2).
4. Privring set-up (5.4, 7.3) and its interrupt handler.
5. RAM size, FB init, MMU debug buffers, big page mode (7.4, 9.1).
6. LTC counts, tag RAM (Maxwell), ZBC LTC tables (7.5, 9.3).
7. Page tables v1 and v2, sparse entries, TLB invalidate (9.2, 9.4).
8. BAR1/BAR2 binding (9.4).
9. GP102+: VPR scrubber on NVDEC (7.6).
10. ACR: load firmware files (8.1), build LS images (8.2), parse HS images and patch signatures (8.3), build and place the WPR (8.4,
    8.5), boot the HS load image on the right falcon (8.7), verify WPR registers.
11. RTOS: SEC2 (GP102+) or PMU (Tegra) start, init message, ACR commands (8.8).
12. PFIFO: PBDMAs, PTOP, USERD, runlists, channels, TSGs, preemption, interrupts and fault recovery (7.7, 10, 14.3, 14.4).
13. PGRAPH: topology (7.8), init (7.9), FECS/GPCCS boot through ACR, golden context (7.10), global buffers and per-channel contexts
    (11.2), ZBC (11.5), interrupts (14.2).
14. Copy engines interrupts (13.1).
15. Display per [DisplayEvo.md](DisplayEvo.md) with the GM107/GM200/GP102 specifics (12).
16. Thermal reading and GM107 fan control (15).
17. Quirks (16).
18. Shutdown: SEC2 unload, HS unload (8.6).

Testing: under QEMU there is no Maxwell/Pascal device model, so all of this needs real hardware. Check: WPR registers after the HS
load equal the requested range; FECS method 0x10 returns a non-zero context size; a channel with a MAXWELL_B/PASCAL_B object can run a
NOP and a semaphore release; the 3D test of Mesa (or a simple clear through ZBC) completes; MMU faults are reported with the decoded
fields of 14.3.

## 19. Open gaps

Each entry says what is unknown, where it was looked for, and what would settle it. "Searched" always includes nouveau (Linux
`drivers/gpu/drm/nouveau`), Mesa, NVIDIA's nvgpu, the open-gpu-kernel-modules 570.144 headers (UVM hwref and swref/published),
open-gpu-doc (Pascal notes, class headers, the Volta/Turing manuals), envytools and the linux-firmware containers.

Every remaining gap is in one of three groups: no public source (this list), only a hardware run can confirm (next list), or a
hardware detail a driver does not need (last list).

### No public source

- Firmware for NVDEC/NVENC video decoding and encoding, and PMU firmware for dGPU clocks, voltage and power management, are not in
  linux-firmware (only `gp10b/pmu` and the ACR/GR/SEC2 images exist). nvgpu drives GP106 clocks through NVIDIA's PMU firmware
  (`gp106/clk_gp106.c` only measures frequencies with clock counters, from a 108 MHz crystal reference); the PMU interface itself is
  not documented. These features cannot be implemented from the sources; a driver runs the dGPUs at their boot clocks.
- PMC interrupt bit 27 (0x08000000), which nouveau routes to its PFB handler together with bit 13: no Maxwell/Pascal source names it
  and NVIDIA's GV100 `dev_master.ref.txt` leaves bit 27 undefined. A driver handles it as nouveau does (14.1).
- SEC2 version 1 messages: the two extra words of the version 1 bootstrap command (Firmware companion) are written 0 by nouveau;
  nvgpu's SEC2 interface (`include/nvgpu/sec2if/sec2_if_acr.h`, for NVIDIA's own SEC2 firmware) has no such words, only flags
  (0 = reset the falcon, 1 = do not) and the falcon ID. Writing 0 works with the linux-firmware SEC2 images.
- SET_FALCON04 / SET_PRIV_REG: the FECS side of the mechanism (which registers the firmware accepts, its error reporting) is a
  feature of NVIDIA's FECS firmware; only the protocol Mesa uses (11.6) is known.

Facts applied by analogy from another chip, each marked where it is used: the display exception register layout for GP102 (12,
from GV100); the PBDMA TIMEOUT unit and the ACQUIRE field widths (5.8, 10.1, from GV100); the ring command value 4 and the ring
master CG1 register (5.4, from NVIDIA's NVSwitch LR10 ring master); the FBP station MASTER_CONFIG layout (5.4, from GK20A).

### Needs a hardware test

No Maxwell or Pascal GPU was available: nothing in this document was tested on real hardware. These items have an expected
behaviour from a source but need a machine to confirm:

- HS ACR unload on GP102..GP108 completes with mailbox 0 = 0x1d (nouveau). nvgpu never runs the unload image. Test: run the
  unload, read both mailboxes, then check that the WPR registers (0x100cd4 index 2/3) read back cleared.
- PTOP engine types: which chips report type 0x0f (NVENC1) instead of 0x0e with an instance number, and whether GP100 lists IOCTRL
  (0x12) for its NVLink controller (numbers from NVIDIA's GV100 `dev_top.ref.txt`; GP100 has three NVENCs, PMC bits 1/4/16). Test:
  dump the 64 PTOP words on GM204/GM206 and GP100.
- SM numbering on GP100 (two SMs per TPC): nvgpu covers only one-SM-per-TPC chips with its TPC-major order. Test: run a compute
  kernel that records SM IDs and compare with the order of 7.8.
- Reset value of SET_SELECT_MAXWELL_TEXTURE_HEADERS on MAXWELL_B/PASCAL: expected TRUE-equivalent behaviour on Pascal (its headers
  only have the Maxwell layout). Test: sample a texture through a Maxwell-layout header without writing the method.
- Whether the hardware reads the QMD version fields (bits 583:576) on Maxwell: both 0.6 and 1.7 QMDs work with Mesa; a QMD with
  deliberately wrong version numbers would show whether launches are rejected.
- The texture size encodable in the headers (Maxwell 65536 x 65536 x 16384, Pascal 131072 x 131072 x 32768) against what the
  texture, render-target and copy units accept (Mesa limits 2D to 0x4000 before PASCAL_B, citing the copy engine). Test: create,
  render to and copy surfaces at each limit.
- The g84 thermal alarm registers on GM200..GP108 (0x020480/0x020484, 0x0204c0, 0x0204c4, interrupt enables 0x020000): expected
  to behave as on Tesla, but no driver programs them on these chips. Test: set a threshold below the current temperature and
  watch 0x020100 and the THERM PMC bit (18).
- GP102 display channel error words (12): expected to follow the GV100 EXCEPT/EXCEPTARG/EXCEPTERR layout. Test: send an invalid
  method on a display channel and decode the three words.
- CPUCTL_ALIAS_EN (falcon CPUCTL bit 6): expected to be set by the HS ACR when it loads a falcon in LS mode (inferred from nvgpu).
  Test: read CPUCTL of FECS/GPCCS before and after the ACR bootstrap.
- Order of LSF entries in the WPR: nouveau and nvgpu use different orders and both boot; an image with a third order would confirm
  that the ACR does not depend on it.
- The posted check (7.2): nvgpu does not test whether a GP106 is posted and always runs the devinit, waiting for the falcon halt and
  0x02240c bit 1; nouveau's VGA CRTC fallback for boards whose scripts leave the bit clear has no second source. Test: read
  0x02240c and the CRTC registers on cold boot with and without the x86 option ROM having run.
- Compression tag store base on the Pascal dGPUs (GP100..GP108): nvgpu sizes and clears it on GP106 with the GP10B code (7.5) but
  never writes 0x17e278 there (`init_cbc = NULL`), and nouveau does not use compression on Pascal. Unknown: who programs the base
  (VBIOS devinit, PMU or ACR firmware) and whether the host may write it. Test: read 0x17e278, 0x17e280 and 0x17e3f4 after boot;
  then write a base for a cleared tag store, map a compressed kind and check that rendering through it matches an uncompressed
  reference. Until then a driver maps compressed kinds with their uncompressed fallback, as nouveau does.
- The PBDMA TIMEOUT unit (microseconds on GV100, 5.8) and the ring command value 4 (ENUMERATE_AND_START_RING on NVSwitch LR10, 5.4)
  on these chips: both drivers write the same values, so only the names are unconfirmed.

### Not needed by a driver

These values are written exactly as recorded; the reference drivers that write them (nouveau, and nvgpu where it covers the chip)
work without knowing their meaning:

- 0x000260: not used on these chips (the Fermi/Kepler toggles around firmware loads are not done; the open-gpu-doc 0x260 entries are
  PCI configuration space, not BAR0). envytools lists it only as an unknown PFIFO-engine register from GF100.
- GP100 0x10ecc0 = 0xffffffff, 0x9a0584 bits 28/24 and 0x9a0160 bit 4 at the end of the RAM scripts (7.4): written as recorded, as nouveau does (nvgpu has no GP100 support).
- RAMFC word 46 (0xb8) = 0xf8000000: nouveau writes it, nvgpu leaves it 0; both run channels.
- Bit 21 of nouveau's PBDMA method reset value 0x80600008: nvgpu's 0x80400008 lacks it (GV100's METHOD0 has no field there either);
  both replace the faulting method with a NOP.
- DECODE_CONFIG (0x122204) value 2: both drivers write it at ring start-up; only value 1 is named.
