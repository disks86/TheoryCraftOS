# NVIDIA NVC0 family (Fermi: GF100 to GF119)

Hardware reference for the Fermi generation of NVIDIA GPUs: chip identification, the PCI/MMIO resources, the master
controller, PFIFO with its single runlist and PBDMA units, the Fermi virtual memory system, PGRAPH with its FUC
context-switch firmware (FECS/GPCCS), the 3D/compute/2D/M2MF classes and their state, the copy and video engines,
interrupts, clocks, PMU, thermal and voltage. Subsystems shared with other NVIDIA generations are described once in
their own documents and only the Fermi specifics are given here:

- [Falcon.md](Falcon.md): the Falcon microcontroller core (FECS, GPCCS, PMU, copy engines and video engines are Falcons),
  its IMEM/DMEM ports, interrupts and instruction set.
- [VideoBios.md](VideoBios.md): the VBIOS image, BIT tables, DCB, init scripts (DEVINIT), memory timing tables, PLL limits.
- [DisplayEvo.md](DisplayEvo.md): the EVO display engine (GT215-style on GF100-GF116, GF119-style on GF117/GF119).
- [MemoryAndFifo.md](MemoryAndFifo.md): the generic NVIDIA memory/channel model (instance memory, push buffers, channels).
- [ShaderIsa.md](ShaderIsa.md): the Fermi shader instruction set (SM20/SM21), shader program headers.
- [NV50Tesla.md](NV50Tesla.md) is the predecessor (and supplies the G94/GT215 GPIO, I2C, AUX, thermal and display units
  that Fermi reuses), [NVE0Kepler.md](NVE0Kepler.md) the successor.

Companion files (generated tables):

- [NVC0Fermi.InitLists.md](NVC0Fermi.InitLists.md): PGRAPH MMIO init lists per chip (section 7.6).
- [NVC0Fermi.GoldenContext.md](NVC0Fermi.GoldenContext.md): register lists used to build the golden context (section 11.3).
- [NVC0Fermi.ContextMethods.md](NVC0Fermi.ContextMethods.md): the golden-context bundle (ICMD) lists and the default
  values of every class method (section 11.3).
- [NVC0Fermi.Methods3D.md](NVC0Fermi.Methods3D.md): every method of FERMI_A (0x9097) with fields, and the FERMI_B/FERMI_C
  differences.
- [NVC0Fermi.MethodsOther.md](NVC0Fermi.MethodsOther.md): the channel (0x906f), compute (0x90c0/0x91c0), 2D (0x902d),
  M2MF (0x9039) and copy-engine (0x90b5) methods.
- [NVC0Fermi.TextureHeaders.md](NVC0Fermi.TextureHeaders.md): texture header (TIC) and sampler (TSC) word layouts.
- [NVC0Fermi.Tables.md](NVC0Fermi.Tables.md): the memory-kind table and the PCI device ID list.
- [NVC0Fermi.Video.md](NVC0Fermi.Video.md): the video decoder (MSVLD/MSPDEC/MSPPP, VP4 and VP5) and its command protocol
  (section 13.3).

Conventions: register addresses are BAR0 offsets. `mask(reg, m, v)` means read `reg`, clear the bits in `m`, set `v`,
write back. "Wait for X" means poll with the timeout given (nouveau uses 2 s unless stated otherwise) and treat expiry as
an error. Bits are numbered from 0.

## 1. Scope and identification

All Fermi parts are PCI Express display controllers, vendor 0x10de. The class code is 0x0300 (VGA-compatible) on boards
that drive displays, and 0x0302 (3D controller) on parts that are not the primary display adapter, such as the
render-only GPU of an Optimus laptop. nouveau binds to the whole display base class 0x03 and, when it looks for the
discrete GPU of a switchable-graphics laptop, accepts exactly the two sub-classes 0x0300 and 0x0302 (`nouveau_drm.c`
PCI match table, `nouveau_acpi.c` DSM probe). The driver identifies the chip from the BOOT0 register, never from the
PCI device ID.

### 1.1 Chips

| Chipset (BOOT0) | Code name | Family | GR implementation | Notes |
|---|---|---|---|---|
| 0xc0 | GF100 | NVC0 | gf100 | GeForce GTX 465/470/480, Quadro 5000/6000, Tesla C2050/2070. 2 copy engines. |
| 0xc4 | GF104 | NVC0 | gf104 | GeForce GTX 460. 2 copy engines. |
| 0xc3 | GF106 | NVC0 | gf104 | GeForce GTS 450, GT 440. 1 copy engine. |
| 0xc1 | GF108 | NVC0 | gf108 | GeForce GT 430/440/630. 1 copy engine. Adds FERMI_B. |
| 0xc8 | GF110 | NVC0 | gf110 | GeForce GTX 570/580, Tesla M2090. 2 copy engines. Adds FERMI_B/C, COMPUTE_B. |
| 0xce | GF114 | NVC0 | gf104 | GeForce GTX 560 Ti. 2 copy engines. |
| 0xcf | GF116 | NVC0 | gf104 | GeForce GTX 550 Ti, GT 545. 1 copy engine. |
| 0xd7 | GF117 | NVD0 | gf117 | Mobile only (GeForce 610M-720M). No PMU, one PPC per GPC. 1 copy engine. |
| 0xd9 | GF119 | NVD0 | gf119 | GeForce GT 520/610, NVS 310. 1 copy engine. GF119-style display. |

The marketing names above are examples. [NVC0Fermi.Tables.md](NVC0Fermi.Tables.md) lists every PCI device ID nouveau
knows in the Fermi ranges.

### 1.2 BOOT0 and BOOT1

- `BOOT0` (0x000000): `chipset = (BOOT0 & 0x1ff00000) >> 20`, `revision = BOOT0 & 0xff`. The value is valid when
  `BOOT0 & 0x1f000000` is non-zero. Chipset 0x0c0-0x0cf and 0x0d0-0x0df are the Fermi family.
- `BOOT1` (0x000004): endianness of BAR0 accesses. 0 means little-endian, 0x01000001 big-endian. A big-endian host writes
  0x01000001 to switch the GPU to its byte order and reads the register back to check.

### 1.3 Reference crystal

The crystal frequency comes from the straps register 0x101000, bits `0x00400040`:

| `0x101000 & 0x00400040` | Crystal |
|---|---|
| 0x00000000 | 13500 kHz |
| 0x00000040 | 14318 kHz |
| 0x00400000 | 27000 kHz |
| 0x00400040 | 25000 kHz |

### 1.4 Units present per chip

Every Fermi chip has: BAR (gf100), BUS (gf100), CLK (gf100), DEVINIT (gf100), FUSE (gf100), current sensor (gf100),
instance memory (NV50-style), LTC (gf100), MC (gf100), MMU (gf100), MXM (NV50), timer (NV41), DMA objects (gf100;
gf119 format on GF117/GF119), PFIFO (gf100), video engines MSPDEC/MSPPP/MSVLD (gf100) and the software class (gf100).
The rest differs:

| Chip | FB | PCI | GPIO / I2C | PRIVRING | Therm | Volt | Copy engines | Display | GR | PMU |
|---|---|---|---|---|---|---|---|---|---|---|
| GF100 | gf100 | gf100 | G94 / G94 | gf100 | GT215 | gf100 | CE0, CE1 | GT215 | gf100 | gf100 |
| GF108 | gf108 | gf106 | G94 / G94 | gf100 | GT215 | gf100 | CE0 | GT215 | gf108 | gf100 |
| GF106 | gf100 | gf106 | G94 / G94 | gf100 | GT215 | gf100 | CE0 | GT215 | gf104 | gf100 |
| GF104 | gf100 | gf100 | G94 / G94 | gf100 | GT215 | gf100 | CE0, CE1 | GT215 | gf104 | gf100 |
| GF110 | gf100 | gf100 | G94 / G94 | gf100 | GT215 | gf100 | CE0, CE1 | GT215 | gf110 | gf100 |
| GF114 | gf100 | gf100 | G94 / G94 | gf100 | GT215 | gf100 | CE0, CE1 | GT215 | gf104 | gf100 |
| GF116 | gf100 | gf106 | G94 / G94 | gf100 | GT215 | gf100 | CE0 | GT215 | gf104 | gf100 |
| GF117 | gf100 | gf106 | gf119 / gf117 | gf117 | gf119 | gf117 | CE0 | gf119 | gf117 | none |
| GF119 | gf100 | gf106 | gf119 / gf119 | gf117 | gf119 | gf100 | CE0 | gf119 | gf119 | gf119 |

Graphics classes per GR implementation:

| GR | 2D | M2MF | 3D | Compute |
|---|---|---|---|---|
| gf100, gf104 | 0x902d FERMI_TWOD_A | 0x9039 FERMI_MEMORY_TO_MEMORY_FORMAT_A | 0x9097 FERMI_A | 0x90c0 FERMI_COMPUTE_A |
| gf108 | 0x902d | 0x9039 | 0x9097, 0x9197 FERMI_B | 0x90c0 |
| gf110, gf117, gf119 | 0x902d | 0x9039 | 0x9097, 0x9197, 0x9297 FERMI_C | 0x90c0, 0x91c0 FERMI_COMPUTE_B |

Other classes: channel 0x906f (GF100_CHANNEL_GPFIFO), copy 0x90b5 (FERMI_DMA, on CE0) and 0x90b8 (FERMI_DECOMPRESS, on
CE1), video 0x90b1 (MSVLD), 0x90b2 (MSPDEC), 0x90b3 (MSPPP).

### 1.5 Unit counts

The numbers of GPCs, TPCs, ROP partitions and frame-buffer partitions are read from the hardware (sections 5.6 and 9.6)
because the same chip ships with units fused off. The full (unfused) configuration of each die, from envytools
`docs/hw/gpu.rst` (Fermi table; values in square brackets there are marked by envytools as its own estimate and are
given here with "est."):

| Chip | Core PCI IDs | HDA function ID | GPCs | TPCs per GPC | ROP partitions | Memory controllers | ZCULLs per GPC | Copy engines | Heads | PPCs per GPC | Subpartitions per partition | PBDMAs | Video engine |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| GF100 | 0x06c0-0x06df | 0x0be5 | 4 | 4 | 6 | 6 (est.) | 4 (est.) | 2 (est.) | 2 (est.) | - | 2 | 3 | VP4 |
| GF104 | 0x0e20-0x0e3f | 0x0beb | 2 | 4 | 4 | 4 (est.) | 4 (est.) | 2 (est.) | 2 (est.) | - | 2 | 3 | VP4 |
| GF114 | 0x1200-0x121f | 0x0e0c | 2 | 4 | 4 | 4 (est.) | 4 (est.) | 2 (est.) | 2 (est.) | - | 2 | 3 | VP4 |
| GF106 | 0x0dc0-0x0ddf | 0x0be9 | 1 | 4 | 3 | 3 (est.) | 4 (est.) | 2 (est.) | 2 (est.) | - | 2 | 3 | VP4 |
| GF116 | 0x1240-0x125f | 0x0bee | 1 | 4 | 3 | 3 (est.) | 4 (est.) | 2 (est.) | 2 (est.) | - | 2 | 3 | VP4 |
| GF108 | 0x0de0-0x0dff, 0x0f00-0x0f1f | 0x0bea | 1 | 2 | 1 | 2 | 4 | 2 (est.) | 2 (est.) | - | 2 | 1 | VP4 |
| GF110 | 0x1080-0x109f | 0x0e09 | 4 | 4 | 6 | 6 (est.) | 4 (est.) | 2 (est.) | 2 (est.) | - | 2 | 3 | VP4 |
| GF119 | 0x1040-0x107f | 0x0e08 | 1 | 1 | 1 | 1 | 4 | 1 | 2 | - | 1 | 1 | VP5 |
| GF117 | 0x1140-0x117f | none | 1 | 2 | 1 | 1 | 4 | 1 | none (envytools: 4 register sets, no display) | 1 | 2 | 1 | VP5 |

A "-" means envytools gives no value. envytools counts copy-engine register sets ("PCOPYs") as an estimate of 2 on
GF106/GF108/GF116; nouveau instantiates only CE0 on those chips (section 1.4), which is what a driver should follow.
PBDMAs are envytools' "SPOONs" (the PFIFO subunits of section 10). The video column is from Mesa
(`nvc0_video.c`: chipsets below 0xd0 are VP4, 0xd0 and above VP5). The GF117 PPC count agrees with nouveau
(`gr/gf117.c`). For GF117 envytools records no display, while nouveau
creates the GF119-style display engine for it (section 12); nouveau's behaviour is the one this document follows, and
the fuse 0x022500 bit 0 decides at run time (section 7.2).

Each TPC holds one SM. The number of CUDA cores per SM (32 on GF100/GF110, compute capability 2.0; 48 on the other
chips, compute capability 2.1) is given by NVIDIA's CUDA C Programming Guide (NVIDIA, published), appendix "Compute
Capabilities", section "Compute Capability 2.x", "Architecture". No driver programs or reads it; the scheduler-visible
units are the TPC counts above.

## 2. Sources

All facts in this document come from the following files. Paths are relative to the Linux tree
(`drivers/gpu/drm/nouveau/`, commit 21eda3ea) and the Mesa tree (commit 3a97c266).

Linux, nvkm core and engines:

- `nvkm/engine/device/base.c` (chip table, BOOT0/BOOT1, crystal), `nvkm/engine/device/pci.c` (PCI IDs).
- `nvkm/engine/gr/gf100.c`, `gf100.h`, `gf104.c`, `gf108.c`, `gf110.c`, `gf117.c`, `gf119.c`, `nv50.c` (data error names).
- `nvkm/engine/gr/ctxgf100.c`, `ctxgf100.h`, `ctxgf104.c`, `ctxgf108.c`, `ctxgf110.c`, `ctxgf117.c`, `ctxgf119.c`.
- `nvkm/engine/gr/fuc/os.h`, `macros.fuc`, `hub.fuc`, `gpc.fuc`, `com.fuc`, `hubgf100.fuc3`, `gpcgf100.fuc3`
  (the FECS/GPCCS context-switch firmware sources) and the matching `.h` images.
- `nvkm/engine/fifo/gf100.c`, `nv50.c`, `base.c`, `runl.c`, `chan.c`.
- `nvkm/engine/ce/gf100.c`, `gt215.c`, `nvkm/engine/falcon.c`; `nvkm/engine/msvld/gf100.c`, `mspdec/gf100.c`,
  `msppp/gf100.c` and their `base.c`.
- `nvkm/engine/sw/gf100.c`; `nvkm/engine/dma/usergf100.c`, `usergf119.c`.
- `nvkm/subdev/mmu/gf100.c`, `vmmgf100.c`, `memgf100.c`, `vmm.h`; `nvkm/subdev/bar/gf100.c`, `g84.c`, `base.c`;
  `nvkm/subdev/instmem/nv50.c`.
- `nvkm/subdev/fb/gf100.c`, `gf108.c`, `gf100.h`, `base.c`, `ramgf100.c`, `ramgf108.c`, `ramfuc.h`.
- `nvkm/subdev/ltc/gf100.c`, `base.c`; `nvkm/subdev/mc/gf100.c`, `nv50.c`, `gt215.c`, `nv04.c`.
- `nvkm/subdev/privring/gf100.c`, `gf117.c`; `nvkm/subdev/bus/gf100.c`; `nvkm/subdev/devinit/gf100.c`;
  `nvkm/subdev/fuse/gf100.c`; `nvkm/subdev/pci/gf100.c`, `gf106.c`, `g84.c`, `nv40.c`; `nvkm/subdev/timer/nv41.c`,
  `nv04.c`, `regsnv04.h`.
- `nvkm/subdev/clk/gf100.c`, `pllgt215.c`.
- `nvkm/subdev/pmu/gf100.c`, `gf119.c`, `gt215.c`, `memx.c`, `fuc/os.h`, `fuc/memx.fuc`.
- `nvkm/subdev/therm/gf100.c`, `gf119.c`, `gt215.c`, `g84.c`, `nv50.c`; `nvkm/subdev/volt/gf100.c`, `gf117.c`;
  `nvkm/subdev/iccsense/gf100.c`.
- `nvkm/subdev/gpio/gf119.c`, `g94.c`, `nv50.c`; `nvkm/subdev/i2c/busgf119.c`, `padgf119.c`, `gf119.c`, `gf117.c`,
  `auxgf119.c`, `auxg94.c`, `padg94.c`, `g94.c`.

Linux, DRM side and interfaces:

- `include/nvif/class.h`, `cl9097.h`, `cl0002.h`; `include/nvhw/class/cl906f.h`.
- `nouveau_abi16.c`, `nouveau_bo.c`, `nouveau_gem.c`, `nouveau_chan.c`, `nouveau_dma.c`, `nouveau_dma.h`,
  `nouveau_exec.h`, `nvc0_fence.c`, `nvif/chan.c`, `nvif/chan506f.c`, `nvif/chan906f.c`.
- `include/uapi/drm/nouveau_drm.h` (top of the Linux tree).

Mesa:

- `src/nouveau/headers/nvidia/classes/cl906f.h`, `cl9097.h`, `cl9197.h`, `cl9297.h`, `cl9097tex.h`, `cl90c0.h`,
  `cl91c0.h`, `cl902d.h`, `cl9039.h`, `cl90b5.h` (NVIDIA's published class headers).
- `src/nouveau/mme/mme_fermi.h`, `mme_fermi.c`, `mme_fermi_sim.c` (macro engine instruction set).
- `src/nouveau/nil/tiling.rs`, `copy.rs` (GOB layout).
- `src/gallium/drivers/nouveau/nvc0/nvc0_screen.c`, `nvc0_winsys.h`, `nvc0_miptree.c`, `nvc0_resource.h`,
  `nvc0_context.h`, `nvc0_tex.c`, `nvc0_program.c`; `src/gallium/drivers/nouveau/nv50/nv50_miptree.c`.
- `src/gallium/drivers/nouveau/nvc0/nvc0_video*.c`, `nouveau_vp3_video*.c` (video decoder, [NVC0Fermi.Video.md](NVC0Fermi.Video.md)).

Other sources (not mainline; every fact taken from one of them names it where it is used):

- envytools (commit f102b823): `rnndb/bus/pmc.xml`, `rnndb/bus/pbus.xml`, `rnndb/fifo/gf100_pfifo.xml`, `rnndb/falcon.xml`,
  `rnndb/nv_defs.xml`, `rnndb/memory/gf100_pffb.xml`, `gf100_pbfb.xml`, `rnndb/gf100_pcounter.xml`,
  `rnndb/graph/gf100_pgraph/pgraph.xml`, `rnndb/graph/g80_texture.xml`, `rnndb/graph/nv_m2mf.xml`,
  `rnndb/graph/gf100_compute.xml`, `rnndb/fifo/gk104_copy.xml`, `rnndb/hw_blk.xml`, `envydis/macro.c` (macro ISA, reverse-engineered on
  hardware), `docs/hw/gpu.rst`, `docs/hw/pciid.rst`, `docs/hw/bus/pmc.rst`, `docs/hw/fifo/dma-pusher.rst`, `docs/hw/fifo/puller.rst`, `docs/envydis/index.rst`,
  `docs/hw/memory/g80-surface.rst`, `docs/hw/pm/gf100-clock.rst`, `docs/hw/pm/pdaemon/*.rst`, `docs/hw/pcounter/fermi.rst`,
  `docs/hw/graph/fermi/ctxctl/intro.rst`, `docs/hw/vdec/vp3/*.rst`.
- nvgpu (NVIDIA's Tegra driver, commit 7fbefcbf, under `drivers/gpu/nvgpu/`): `include/nvgpu/hw/gk20a/hw_ram_gk20a.h`,
  `hw_pbdma_gk20a.h`, `hw_fifo_gk20a.h`, `common/mc/mc_gm20b.c`. These describe GK20A, the Kepler-class Tegra GPU whose PFIFO, PBDMA, RAMFC and
  USERD layouts continue Fermi's; they are used here only where envytools gives the same register on GF100.
- nvidia-open-gpu-kernel-modules: `src/common/inc/swref/published/turing/tu102/dev_fbif_v4.h` and
  `turing/tu102/dev_sec_addendum.h` and `nvswitch/lr10/dev_soe_ip.h` (falcon memory-interface port fields on later chips,
  section 8.1).
- The PCI ID database `pci.ids` (version 2025.06.09) for the device names and chips in
  [NVC0Fermi.Tables.md](NVC0Fermi.Tables.md).
- NVIDIA's CUDA C Programming Guide (cores per SM, section 1.5).

## 3. Hardware overview

```
 PCIe ── BAR0 (MMIO) ── PMC 0x000000 ── interrupt tree, engine enables
       │                       PBUS 0x001000, PFIFO 0x002000, PBDMA 0x040000 + n*0x2000
       │                       PTIMER 0x009000, PCI config mirror 0x088000
       │                       PDISP 0x610000.., GPIO/I2C/AUX 0x00d000/0x00e000
       │                       video falcons 0x084000 (MSVLD) 0x085000 (MSPDEC) 0x086000 (MSPPP)
       │                       copy falcons 0x104000 (CE0) 0x105000 (CE1)
       │                       PMU falcon 0x10a000, FB/MMU 0x100000, PFB partitions 0x110000
       │                       PRIVRING 0x120000, LTC 0x140000/0x17e000, CLK 0x137000/0x132000
       │                       PGRAPH 0x400000 (hub) / 0x418000 (GPC broadcast) / 0x500000 (per GPC)
       ├── BAR1 (VRAM aperture, through the BAR1 virtual address space)
       └── BAR2/3 (instance aperture, through the BAR2 virtual address space)
```

- **PFIFO** fetches commands for up to 128 channels. A single runlist lists the channels that may run. One PBDMA unit per
  engine group (up to 3 on Fermi, read at run time) parses the push buffers of the channel that the scheduler picked and
  hands methods to the engine on the subchannel's object.
- **PGRAPH** is split into a hub (front end, data-stream, primitive distributor, memory format, ROP interface) and up to
  four GPCs. Each GPC holds up to eight TPCs (each with one SM, texture unit and L1) plus the rasteriser, zcull and setup.
  GF117 adds one PPC (primitive processing cluster) per GPC. ROP units sit next to the L2 slices.
- **FECS** (at 0x409000) and **GPCCS** (one per GPC at 0x502000 + gpc*0x8000, broadcast at 0x41a000) are Falcon
  microcontrollers that save and restore graphics context on channel switches. Fermi uses firmware built by nouveau
  from `gr/fuc/*.fuc` or, optionally, NVIDIA's own images (section 8).
- **Copy engines** (CE0, CE1) and the **video engines** (MSVLD bitstream decoder, MSPDEC picture decoder, MSPPP
  post-processor) are Falcons driven through PFIFO like PGRAPH.
- **L2/LTC**: one L2 slice set per active frame-buffer partition, which also holds the compression tag RAM and the
  zero-bandwidth clear tables.
- **PMU** (GF100-GF116, GF119): a Falcon used for memory reclocking (MEMX scripts), fan and performance control.
- Memory is accessed through 40-bit GPU virtual addresses translated by per-channel page tables (section 9).

## 4. Bus resources

### 4.1 PCI BARs

| BAR | Contents |
|---|---|
| 0 | MMIO registers: 32-bit, non-prefetchable, 16 MiB (envytools `docs/hw/bus/bars.rst`: 16 MiB since NV40, larger sizes possible by straps; read the size from the BAR rather than assuming it). |
| 1 | Frame-buffer aperture. The CPU sees the BAR1 virtual address space (section 9.5), not VRAM directly. 64-bit prefetchable on most boards. |
| 2/3 | Instance-memory aperture (the BAR2 virtual address space). Its BAR index is 3 when BAR1 is 64-bit (it occupies two slots), otherwise 2. |
| 5 | 128 bytes of I/O ports, present on G80 and later (envytools `docs/hw/bus/bars.rst`). Not used by nouveau. Layout: +0x00 signature 0x2469fdb9 on read, writing it is the master enable of the window; +0x04 enable; +0x08/+0x0c BAR0 address/data pair (24-bit address); +0x10/+0x14 BAR1 address/data pair; +0x18/+0x1c BAR2/3 (instance aperture) address/data pair (24-bit address). It gives indirect register and memory access to firmware that cannot map memory BARs. |
| 6 | Expansion ROM (the VBIOS image, [VideoBios.md](VideoBios.md)). |

Besides the BARs the card decodes the legacy VGA ranges (I/O 0x3b0-0x3bb and 0x3c0-0x3df, memory 0xa0000-0xbffff) when
VGA decoding is enabled (envytools `docs/hw/bus/bars.rst`). BAR1 is 64-bit on PCIe parts with a size between 64 MiB and
64 GiB chosen by straps; the instance-memory aperture is prefetchable on these chips (same source).

### 4.2 PCI configuration mirror and PCIe link

The PCI configuration space is mirrored at BAR0 0x088000 (0x1000 bytes). Through the mirror:

- Extended tags: if mirror 0x07c bit 5 is set, set mirror 0x080 bit 8; otherwise clear bits 0x60 of mirror 0x41c (limits
  outstanding requests to 32 when extended tags are off). Only for PCIe boards.
- Current link speed: mirror 0x088 bits 17:16 (1 = 2.5 GT/s, 2 = 5 GT/s, 3 = 8 GT/s).
- Maximum link speed: mirror 0x460 `& 0x3300` equals 0x2200 when 5 GT/s is supported, otherwise 2.5 GT/s.
- Change link speed: `mask(mirror 0x460, 0x30, 0x20)` for 5 GT/s or `0x10` for 2.5 GT/s, then set mirror 0x460 bit 0.
- MSI re-arm after every interrupt: GF100, GF104, GF110 and GF114 write byte 0xff to mirror 0x704; GF106, GF108, GF116,
  GF117 and GF119 write byte 0xff to mirror 0x068.

Register 0x02241c (outside the mirror) controls the PCIe generation the card announces:

| Bit | Meaning |
|---|---|
| 0 | Version: 0 = PCIe 1.x, 1 = PCIe 2.0 (`version = bit0 + 1`). |
| 7 | Full speed capability (5 GT/s) advertised. Set at init when the link currently runs at 5 GT/s, and together with every link-speed change. |

### 4.3 Interrupt lines

One legacy INTx/MSI interrupt. All sources are collected in PMC (section 14). MSI must be re-armed (section 4.2).

## 5. Register reference

This section groups the registers by unit. Bit fields of the larger units are given where the unit is described (sections
7 to 15); here are the summary maps. The PGRAPH init and context registers are listed per chip in the companion files.

### 5.1 PMC (master control), 0x000000

| Register | Name | Description |
|---|---|---|
| 0x000000 | BOOT0 | Chip ID (section 1.2). |
| 0x000004 | BOOT1 | Endianness. |
| 0x000100 | INTR_0 | Stall interrupt status, one bit per unit (section 14.1). |
| 0x000104 | INTR_1 | Non-stall interrupt status ("NRHOST"), same bit layout as INTR_0 (envytools `rnndb/bus/pmc.xml`). |
| 0x000108 | INTR_DAEMON | Third interrupt tree with the same bit layout, routed to the PMU Falcon (its interrupt line 10) instead of the host (envytools `rnndb/bus/pmc.xml`, `docs/hw/bus/pmc.rst`). |
| 0x000140 | INTR_EN_0 | 1 = route stall interrupts to the host, 0 = disarm. |
| 0x000144 | INTR_EN_1 | Same for non-stall. |
| 0x000148 | INTR_EN_DAEMON | Same for the PMU tree. In all three enable registers bit 0 enables hardware sources and bit 1 the software interrupt (bit 31 of the status). |
| 0x000160, 0x000164, 0x000168 | INTR_LINE_* | Read-only state of the HOST, NRHOST and DAEMON interrupt lines; 1 = line asserted (envytools). |
| 0x00017c | INTR_PMFB | One bit per memory-partition (PMFB) unit with an interrupt pending (envytools). |
| 0x000180 | INTR_PBFB | One bit per frame-buffer partition (PBFB) unit with an interrupt pending (envytools). |
| 0x000200 | ENABLE | Engine enable/reset bits (section 15.1). Writing 0 to a bit holds the unit in reset. |
| 0x000204 | PBDMA_ENABLE | One enable bit per PBDMA ("SPOON" in envytools; section 10). |
| 0x000208 | UNK208 | Same bit assignment as ENABLE; envytools records the reset value as all ones except the display bit; function unknown. |
| 0x00020c | UNK20C | Engine bits like ENABLE; function unknown (envytools). |
| 0x000260 | UNK260 | First of six single-bit registers 0x000260-0x000274 that envytools (`rnndb/bus/pmc.xml`, `FIFO_ENG_UNK260`) relates to the PFIFO engines and marks as not yet reverse-engineered. nouveau writes 0 to 0x000260 before, and 1 after, every Falcon firmware upload and golden-context generation (`gr/gf100.c`, `gr/ctxgf100.c`), and never touches 0x000264-0x000274. What the bit gates is not known (section 19, with the test that would settle it). |
| 0x000300, 0x000304 | VRAM_HIDE | Pre-Fermi VRAM hiding window; no effect on GF100 and later (envytools). |
| 0x000640 | INTR_MASK_0 | Per-leaf stall interrupt mask (gf100-style MC). |
| 0x000644 | INTR_MASK_1 | Per-leaf non-stall interrupt mask. On the non-stall tree every source except the software bit can be masked; the software interrupt works even when masked (envytools). |
| 0x000648 | INTR_MASK_DAEMON | Per-leaf mask for the PMU tree. |
| 0x000a00 | NEW_ID | Mirror of the device's PCI ID as programmed by straps (envytools `rnndb/bus/pmc.xml`). |

### 5.2 PBUS, PTIMER, PRIVRING, FUSE

| Register | Description |
|---|---|
| 0x001100 | PBUS interrupt status. Bits 1-3 are MMIO access faults. Write 1 to clear. |
| 0x001140 | PBUS interrupt enable (init: 0x0000000e). |
| 0x001700 | PRAMIN window base: bits 23:0 = VRAM address >> 16, bits 25:24 = target (0 VRAM; envytools `rnndb/bus/pbus.xml`). The 1 MiB window appears at 0x700000. |
| 0x001704 | BAR1 instance block: `0x80000000 | inst >> 12`. |
| 0x001714 | BAR2 instance block: bits 29:0 = `inst >> 12`, bit 31 = mode (1 = through the VM described by that instance block, 0 = VRAM direct; envytools `rnndb/bus/pbus.xml`). Bit 30 is named UNK30 by envytools with no known function; nouveau sets it only with the option `NvBar2Halve`, and then sizes the BAR2 address space at half the PCI BAR length (`bar/gf100.c`). See section 19. |
| 0x001718 | Channel instance for the software semaphore release path ("PEEPHOLE" in envytools): same field layout as 0x001714 (section 10.9). |
| 0x009084 | MMIO fault address (bit 1 = the access was a write). |
| 0x009088 | MMIO fault data. |
| 0x009100 | PTIMER interrupt status (bit 0 alarm). |
| 0x009140 | PTIMER interrupt enable. |
| 0x009200 | PTIMER numerator. |
| 0x009210 | PTIMER denominator. |
| 0x009220 | PTIMER input multiplier minus one (NV41+). |
| 0x009400 | PTIMER time, low 32 bits (nanoseconds). |
| 0x009410 | PTIMER time, high 32 bits. |
| 0x009420 | PTIMER alarm (low 32 bits of the time at which to interrupt). |
| 0x021000 | FUSE control (bit 0, mask 0x1, set while reading fuses; restore afterwards). |
| 0x021100 + n | Fuse word at byte offset n. |
| 0x022400 | Fuse access gate (bit 11 set while reading fuses). Read sequence: save 0x022400 and 0x021000, set 0x022400 bit 11, set 0x021000 bit 0, read `0x021100 + addr`, restore both registers. |
| 0x02240c | Bit 1 set once DEVINIT (POST) has run. |
| 0x02241c | PCIe version/speed control (section 4.2). |
| 0x022430 | Maximum GPC count (used for the SM-to-GPC table). |
| 0x022434 | Maximum TPCs per GPC. |
| 0x022438 | Frame-buffer partition (FBP) count. |
| 0x02243c | FBPA count (GF108). |
| 0x022500 | Disabled-engine fuses (section 7.2). |
| 0x022554 | FBP disable mask. |
| 0x121c4c | PRIVRING command; bits 5:0 = 2 acknowledges the error interrupt, cleared by hardware when done. |
| 0x121c58 | PRIVRING interrupt status 0. |
| 0x121c5c | PRIVRING interrupt status 1. |
| 0x121c70 | Number of hub stations. |
| 0x121c74 | Number of ROP stations (also read by the L2 eviction setup, section 9.7). |
| 0x121c78 | Number of GPC stations. |
| 0x122120 + i*0x400 | Hub station i error: address. +4 data, +8 status. |
| 0x124120 + i*0x400 | ROP station i error records (same layout). |
| 0x128120 + i*0x400 | GPC station i error records (same layout). |

PTIMER is programmed so that TIME counts nanoseconds; read TIME_1, TIME_0, then TIME_1 again and retry until the two
TIME_1 reads agree.

### 5.3 PFIFO, 0x002000, and PBDMA, 0x040000

| Register | Description |
|---|---|
| 0x002100 | PFIFO interrupt status (section 14.3). Write 1 to clear. |
| 0x002140 | PFIFO interrupt enable. Bit 31 is the non-stall (engine) interrupt enable. |
| 0x002200 | Bit 0: PFIFO enable. |
| 0x002204 | PBDMA enable mask (mirror of 0x000204). |
| 0x002208 + e*4 | Engine e (PGRAPH, MSPDEC, MSPPP, MSVLD, CE0, CE1) PBDMA assignment: the complement of the bit of the PBDMA that serves it (section 10.2). |
| 0x002254 | USERD base: `0x10000000 | (BAR1 address of the USERD area) >> 12`. |
| 0x002270 | Runlist base: `target << 28 | address >> 12` (target 0 VRAM, 3 non-coherent system memory). |
| 0x002274 | Runlist submit: `0x01f00000 | entry count`. Writing starts the update. |
| 0x00227c | Runlist status: bit 20 set while an update is pending. |
| 0x00252c | BIND_ERROR code (bit 0 of 0x2100; section 14.3). |
| 0x00254c | SCHED_ERROR code (bit 8 of 0x2100). |
| 0x00256c | CHSW_ERROR detail (bit 16 of 0x2100). |
| 0x00258c | LB_ERROR source (bit 24 of 0x2100). |
| 0x002310 + e*4, e = 0..15 | Runlist timeslice of engine e; the value is copied into RAMFC 0x0f8 (section 10.3; envytools `ENG_RAMFC_UNKF8`). |
| 0x002350 + e*4, e = 0..15 | Push-buffer timeslice of engine e; copied into RAMFC 0x0fc (envytools). |
| 0x002a08, 0x002a0c | Push-buffer and engine timeouts (envytools `PB_TIMEOUT`, `ENG_TIMEOUT`; nvgpu: bit 31 = detection enable, low bits = period). envytools records the GF100 reset values 0x80ffffff and 0xffffffff. |
| 0x002a18, 0x002a20 | Channel-switch and priv-access timeouts (envytools; reset values 0x80ffffff and 0x8000ffff on GF100). |
| 0x00259c | MMU fault: mask of units with a pending fault. |
| 0x0025a0 | PBDMA interrupt pending mask. |
| 0x0025a4 | Mask of engines with a pending engine (non-stall) interrupt (one bit per engine e). |
| 0x0025a8 + e*4 | Engine e interrupt word: eight 4-bit fields (units). Write the value read back to acknowledge (section 14.3). |
| 0x002628 | Engine interrupt enable mask (init: 1). |
| 0x00262c | Engine fault state; clear by reading it and writing the value back (section 10.8). |
| 0x002630 | Runlist block mask (1 = scheduler skips this runlist). |
| 0x002634 | Preempt: write the channel ID; bit 20 reads 1 while the preempt is pending. |
| 0x002640 + n*4 | Engine n status (section 10.8). |
| 0x002800 + u*0x10 | MMU fault of unit u: +0 instance, +4 VA low, +8 VA high, +0xc fault info. |
| 0x002a00 | Runlist interrupt status (bit 28 = runlist update done). |
| 0x002a04 | FB_TIMEOUT (envytools and nvgpu `fifo_fb_timeout_r`): bit 31 = timeout detection enable, bits 29:0 = period; GF100 reset value 0x8001ffff (envytools). nouveau writes `mask(0x2a04, 0xbfffffff, 0xbfffffff)` at init, which enables detection with the longest period (nouveau does not name the register; it is not a runlist interrupt mask). |
| 0x002a30 + n*4 | Force an MMU fault on engine n: `0x00000100 | fault engine id`. |
| 0x003000 + c*8 | Channel c instance: `0xc0000000 | inst >> 12` (0 = unbound). |
| 0x003004 + c*8 | Channel c control: write 0x001f0001 to enable; clear bit 0 to disable. |
| 0x040000 + p*0x2000 | PBDMA p registers (section 10.7). |

### 5.4 Memory controller and MMU, 0x100000

| Register | Description |
|---|---|
| 0x100c10 | System-memory flush page: physical address >> 8 of a page the hardware writes on SYSMEMBAR. |
| 0x100c80 | MMU control. Bit 0: big page size (0 = 128 KiB, 1 = 64 KiB). Bit 12: comptag RAM uses 17-bit (1) or 16-bit (0) tag lines (section 9.7). Bits 23:16: TLB-invalidate request queue space (non-zero = can accept). Bit 15: invalidate done. |
| 0x100cb8 | TLB invalidate: page directory `(PD address >> 12) << 4 | target`. |
| 0x100cbc | TLB invalidate trigger: `0x80000000 | type` (1 = all pages of the PDB, 2 = all PDBs, 4 = hub only). |
| 0x100800.. | Frame-buffer interrupt sources (section 14.6). |
| 0x10f910, 0x10f914 | GDDR5 training command per channel (section 9.8). |
| 0x10f918-0x10f96c | GDDR5 training pattern registers. |
| 0x11020c + p*0x1000 | Memory size of FB partition p, in MiB. |
| 0x110974 + p*0x1000 | Partition p training status (bits 3:0 zero when done). |
| 0x137300 | Memory PLL reference select (bit 8). |
| 0x1373f0 | Memory clock source (bit 1: 1 = MPLL, 0 = divider). |

### 5.5 BAR flush, L2 control, 0x070000

| Register | Description |
|---|---|
| 0x070000 | BAR/host flush: write 1, wait until bit 1 reads 0. |
| 0x070004 | L2 invalidate: write 1, wait until bits 1:0 read 0. |
| 0x070010 | L2 flush (write back dirty lines): write 1, wait until bits 1:0 read 0. |

### 5.6 PGRAPH address map

PGRAPH occupies 0x400000-0x5fffff:

| Range | Contents |
|---|---|
| 0x400000-0x407fff | Hub: front end (FE), data-stream (DS), primitive distributor (PD), memory format, scc, BE, trap status. |
| 0x408800 + r | ROP broadcast (`ROP_BCAST(r)`). |
| 0x409000-0x409fff | FECS falcon. |
| 0x410000 + u*0x400 + r | ROP unit u (`ROP_UNIT(u, r)`). |
| 0x418000 + r | GPC broadcast (`GPC_BCAST(r)`). 0x419000-0x419fff is the TPC broadcast part, 0x41a000-0x41afff the GPCCS broadcast, 0x41be00.. PPC broadcast. |
| 0x500000 + g*0x8000 + r | GPC g (`GPC_UNIT(g, r)`); GPCCS of GPC g is at +0x2000 (0x502000 + g*0x8000). |
| 0x503000 + g*0x8000 + m*0x200 + r | PPC m of GPC g (`PPC_UNIT`), GF117. |
| 0x504000 + g*0x8000 + t*0x800 + r | TPC t of GPC g (`TPC_UNIT`). |

Limits used by the address scheme: up to 32 GPCs and 8 TPCs per GPC (Fermi uses at most 4 and 4).

Topology registers:

| Register | Description |
|---|---|
| 0x409604 | Bits 4:0 GPC count, bits 20:16 ROP count. |
| GPC_UNIT(g, 0x2608) | Bits 4:0: TPC count of GPC g. |
| GPC_UNIT(g, 0x0c30) + m*4 | TPC mask of PPC m of GPC g (GF117). |

## 6. Access patterns

- **MMIO**: all registers are 32-bit and must be accessed as 32-bit words through BAR0. A write to a priv register that
  does not exist, or to a unit that is powered down or fused off, does not fault the CPU; it is reported through the
  PRIVRING error records (section 14.8) and PBUS (section 14.9).
- **PRAMIN**: VRAM can be reached without page tables through the 1 MiB window at 0x700000. Write the 64 KiB-aligned
  VRAM address >> 16 to 0x001700, then access `0x700000 + (address & 0xfffff)`. This is how the instance blocks of BAR1
  and BAR2 and the first page tables are written before BAR2 works.
- **BAR2 (instance aperture)**: after BAR2 is set up, instance memory (channel instance blocks, page tables, runlists,
  context buffers) is written through BAR2. After writing through BAR1 or BAR2, issue the BAR flush (0x070000) before
  telling the GPU to use the data.
- **Polling**: use the PTIMER nanosecond counter for timeouts.
- **Broadcast**: a write to a `GPC_BCAST`/TPC broadcast address reaches every GPC/TPC; reads from broadcast addresses are
  not meaningful (read per-unit addresses).
- **Big-endian hosts**: switch BOOT1 first (section 1.2). Push buffers and in-memory structures are always little-endian.

## 7. Initialization

### 7.1 Order

A working bring-up order, following nouveau's subdevice order:

1. Identify the chip (BOOT0) and set the byte order (BOOT1).
2. Run DEVINIT if the board was not POSTed (section 7.2), using the VBIOS init scripts ([VideoBios.md](VideoBios.md)).
3. PMC: write 0xffffffff to 0x000200 (all engines out of reset) and set up the interrupt masks (section 14.1).
4. PBUS interrupts (0x1100 = 0xffffffff, 0x1140 = 0x0000000e), PRIVRING (section 7.3), PTIMER (section 7.4).
5. FB and LTC: read the memory configuration, set up the comptag RAM and L2 (sections 9.6, 9.7); program the
   system-memory flush page (0x100c10).
6. MMU: choose the big page size; build the BAR1 and BAR2 address spaces and bind them (section 9.5).
7. Thermal, clocks, voltage, PMU (section 15).
8. PFIFO (section 10.2), then PGRAPH (section 7.6), copy engines and video engines (section 8.5), display
   ([DisplayEvo.md](DisplayEvo.md)).

### 7.2 DEVINIT and engine fuses

- The board needs POST when `0x02240c & 0x2` is 0. nouveau skips POST anyway when the VGA CRTC registers 0x00 or 0x1a
  read non-zero (a VGA BIOS already ran).
- Disabled engines are fused in 0x022500:

| Mask | Engine disabled |
|---|---|
| 0x001 | Display |
| 0x002 | MSPDEC and MSPPP |
| 0x004 | MSVLD |
| 0x008 | MSENC (not present on Fermi) |
| 0x100 | CE0 |
| 0x200 | CE1 |

- Video PLL programming during DEVINIT (the VPLL at `reg`): `reg+0x0c |= 0x100`, `reg+0x04 = P << 16 | N << 8 | M`,
  `reg+0x10 = fN << 16` (fractional part, from the PLL calculation in section 15.3).

### 7.3 PRIVRING

GF100-GF116: `mask(0x122310, 0x0003ffff, 0x00000800)`; write 0x00100064 to 0x12232c, 0x122330 and 0x122334;
`mask(0x122348, 0x0003ffff, 0x00000100)`.

GF117/GF119: `mask(0x122310, 0x0003ffff, 0x00000800)`, `mask(0x122348, 0x0003ffff, 0x00000100)`,
`mask(0x1223b0, 0x0003ffff, 0x00000fff)`.

### 7.4 PTIMER

The timer runs from the crystal; it is programmed so that TIME advances in nanoseconds (31.25 MHz tick with 32 ns
steps). With `f` = crystal in kHz (the value from section 1.3, for example 27000):

1. `d = 1000000 / 32 = 31250`, `n = f`, `m = 1`. While `n < 2 * d`: `n += n / m`, `m += 1`.
2. While both `n` and `d` are divisible by 5, divide both by 5. Then the same for 2.
3. While `n > 0xffff` or `d > 0xffff`, shift both right by one.
4. Write `m - 1` to 0x009220, `n` to 0x009200 (numerator), `d` to 0x009210 (denominator).

Alarm: write the low 32 bits of the target time to 0x009420 and 1 to 0x009140; the interrupt is bit 0 of 0x009100
(write 1 to acknowledge).

### 7.5 PFIFO

See section 10.2.

### 7.6 PGRAPH initialisation

PGRAPH needs (1) its MMIO init lists, (2) floor-sweeping configuration that depends on which GPCs/TPCs are present,
(3) the context-switch firmware, (4) a golden context image (section 11.3) before the first channel can use it.

**One-time topology read** (at first init):

1. Ask the PMU to turn GPC power-gating off (`pgob(false)`, section 15.5) before touching GPC registers (the init path
   after a reset does the same). Then `rop_nr = (0x409604 & 0x001f0000) >> 16`, `gpc_nr = 0x409604 & 0x1f`.
2. For each GPC g: `tpc_nr[g] = rd32(GPC_UNIT(g, 0x2608))` (nouveau uses the value unmasked; the count lives in the low
   bits); on GF117 also read the PPC TPC masks at `GPC_UNIT(g, 0xc30 + m*4)` for `m < 1`; `tpc_total = sum(tpc_nr)`.
3. Compute the screen-tile row offset and the tile-to-GPC map (section 11.4).
4. The GPC MMU debug read and write targets (`mmu_rd`, `mmu_wr`) are allocated once by the frame-buffer code, not by
   PGRAPH: two instance-memory buffers, 4 KiB aligned, each `1 << big_page_shift` bytes (128 KiB with the default
   128 KiB big pages, 64 KiB with 64 KiB pages; nouveau option `MmuDebugBufferSize` overrides it, minimum 0x1000).

**Init sequence** (every resume or reset):

1. `mask(0x400500, 0x00010001, 0)` (disable FIFO access and the PGRAPH front end).
2. GPC MMU setup:
   - `0x418880 = rd32(0x100c80) & 0x00000001` (mirror the big-page size),
   - `0x4188a4 = 0x03000000`,
   - `0x418888 = 0x418894 = 0x41888c = 0x418890 = 0`,
   - `0x4188b4 = mmu_wr >> 8`, `0x4188b8 = mmu_rd >> 8`.
3. Apply the MMIO init lists of the chip ([NVC0Fermi.InitLists.md](NVC0Fermi.InitLists.md)), then wait for PGRAPH idle
   (section 11.3).
4. GF108 only: `0x405a14 = 0x80000000`.
5. `mask(TPC_UNIT(0, 0, 0x05c), 0x00000001, 0x00000001)` (the first TPC is the VSC stream master).
6. Zcull configuration (section 11.4).
7. `GPC_BCAST(0x08ac) = rd32(0x100800)`: copies the hub's partition configuration to the GPCs. 0x100800 (PFFB
   PART_CONFIG, envytools `rnndb/memory/gf100_pffb.xml`): bits 3:0 = number of active memory partitions, bit 4 =
   MEM_SPLIT_ENABLE (set when the partitions carry unequal amounts of memory, the "mixed" layout of section 9.6).
8. `0x400500 = 0x00010001`.
9. Interrupts: `0x400100 = 0xffffffff` (clear), `0x40013c = 0xffffffff` (enable all), `0x400124 = 0x00000002`.
10. FECS interrupt-up enable: `0x409c24 = 0x000e0001` with the built-in firmware, `0x000e0000` with NVIDIA's firmware.
11. Trap enables, each written `0xc0000000` ("enable and reset"): 0x404000 (dispatch), 0x404600 (M2MF), 0x408030
    (CCACHE), 0x40601c (unk6), 0x406018, 0x404490 (macro), 0x405840 (shader); then `0x405844 = 0x00ffffff`.
12. `mask(0x419cc0, 0x00000008, 0x00000008)`; for every TPC `TPC_UNIT(g, t, 0x48c) = 0xc0000000` (L1C trap);
    `mask(0x419eb4, 0x00001000, 0x00001000)`.
13. For each GPC g: `GPC_UNIT(g, 0x0420)`, `GPC_UNIT(g, 0x0900)`, `GPC_UNIT(g, 0x1028)`, `GPC_UNIT(g, 0x0824)` =
    `0xc0000000`; for each TPC t of g: `TPC_UNIT(g, t, 0x508) = 0xffffffff`, `TPC_UNIT(g, t, 0x50c) = 0xffffffff`,
    `TPC_UNIT(g, t, 0x224) = 0xc0000000` (texture), `TPC_UNIT(g, t, 0x084) = 0xc0000000` (poly),
    `TPC_UNIT(g, t, 0x644) = 0x001ffffe` (SM warp error enables), `TPC_UNIT(g, t, 0x64c) = 0x0000000f` (SM global
    error enables); then `GPC_UNIT(g, 0x2c90) = 0xffffffff`, `GPC_UNIT(g, 0x2c94) = 0xffffffff`.
14. For each ROP unit r: `ROP_UNIT(r, 0x144) = 0x40000000`, `ROP_UNIT(r, 0x070) = 0x40000000`,
    `ROP_UNIT(r, 0x204) = 0xffffffff`, `ROP_UNIT(r, 0x208) = 0xffffffff`.
15. `0x400108`, `0x400138`, `0x400118`, `0x400130`, `0x40011c`, `0x400134` = `0xffffffff` (clear and enable trap
    reporting); `0x400054 = 0x34ce3464`.
16. Zero-bandwidth clear tables (section 11.8).
17. Load and start the context-switch firmware (section 8.2), which also returns the context image size. The first
    time, generate the golden context (section 11.3).

All six Fermi GR implementations run exactly this sequence; they differ only in the init lists, the GF108 0x405a14
write and the GF117 zcull variant.

### 7.7 Engine recovery: PGRAPH reset

1. `mask(0x400500, 0x00000001, 0)`.
2. Ask FECS to halt the pipeline (FECS method 0x04, section 8.3).
3. Stop the firmware, clear interrupts.
4. Disable PGRAPH in PMC (0x000200 bit 12), re-enable it, and run the init sequence of section 7.6 again (the golden
   context image is kept).

## 8. Firmware

Fermi runs firmware on several Falcon cores. Fermi has no secure boot: every Falcon accepts unsigned code written
through its IMEM/DMEM ports (the Falcon core and its ports are described in [Falcon.md](Falcon.md)).

| Falcon | Base | Firmware |
|---|---|---|
| FECS (graphics hub context switch) | 0x409000 | Built-in (nouveau `hubgf100.fuc3`, `hubgf117.fuc3` on GF117) or NVIDIA's `fuc409c`/`fuc409d` |
| GPCCS (per-GPC context switch) | 0x41a000 broadcast, 0x502000 + g*0x8000 | Built-in (`gpcgf100.fuc3`, `gpcgf117.fuc3`) or NVIDIA's `fuc41ac`/`fuc41ad` |
| CE0, CE1 | 0x104000, 0x105000 | Built-in (`ce/fuc/gf100.fuc3`) |
| MSVLD, MSPDEC, MSPPP | 0x084000, 0x085000, 0x086000 | External only: `nouveau/nvXX_fuc084`, `_fuc085`, `_fuc086` (see 8.5) |
| PMU | 0x10a000 | Built-in (`pmu/fuc/gf100.fuc3` for GF100-GF116, `gf119.fuc4` for GF119); GF117 has no PMU |

### 8.1 Generic Falcon bring-up (copy and video engines)

1. Capabilities: version = `rd32(base + 0x12c) & 0xf`, secure level = `(rd32(base + 0x12c) & 0x30) >> 4`.
   Code limit = `(rd32(base + 0x108) & 0x1ff) << 8` bytes, data limit = `(rd32(base + 0x108) & 0x3fe00) >> 1` bytes.
2. If the secure level is non-zero and the version is below 4: wait (2 s) until `base + 0x180` bit 31 clears (version 1-3)
   or `base + 0x008` bit 4 is set (version 0), then write `base + 0x004 = 0x10`.
3. Disable all interrupts: `base + 0x014 = 0xffffffff`.
4. Upload code (version 3 and later, which covers all Fermi Falcons): `base + 0x180 = 0x01000000` (IMEM port, address 0,
   auto-increment), then for every 32-bit word i: when `i % 64 == 0` write the 256-byte block tag `i >> 6` to
   `base + 0x188`; write the word to `base + 0x184`.
5. Upload data: `base + 0x1c0 = 0x01000000`, write the data words to `base + 0x1c4`, then zero-fill up to the data
   limit.
6. Start: `base + 0x10c = 1` (block on FIFO), `base + 0x104 = 0` (entry point), `base + 0x100 = 2` (start), and enable
   the FIFO and channel-switch interfaces with `base + 0x048 = 3`.
7. Engine-specific setup (8.4, 8.5).

Alternatively, a "self-bootstrapping" image may be placed in VRAM (256-byte aligned) and loaded by the Falcon's DMA:
`base + 0x618 = 0x00000114`, `base + 0x11c = 0`, `base + 0x110 = address >> 8`, `base + 0x114 = 0`,
`base + 0x118 = 0x00006610`, then start as in step 6. The fields (envytools `rnndb/falcon.xml`, `docs/hw/falcon/xfer.rst`):

| Register | Name | Value written and meaning |
|---|---|---|
| `base + 0x618` | MEMIF port 6 configuration (`0x600 + port*4`) | 0x114: bits 2:0 = 4 (VRAM, physical), bits 5:4 = 1 and bits 9:8 = 1 (write and read request attributes). Other target values: 0 = through the channel VM, 5 = system memory (snooped), 6 = system memory (not snooped). envytools names bits 5:4 and 9:8 only as unknown write and read request fields. NVIDIA's published headers for the same register on later falcons (`FBIF_TRANSCFG(port)` in nvidia-open-gpu-kernel-modules: `turing/tu102/dev_fbif_v4.h` gives it relative to the FBIF block, which the Turing addenda such as `dev_sec_addendum.h` place at falcon base + 0x600; `nvswitch/lr10/dev_soe_ip.h` gives it directly at 0x600 + port*4) split the target field the same way: bits 1:0 = 0 video memory, 1 coherent system memory, 2 non-coherent system memory, bit 2 = physical (1) or virtual (0), which gives exactly envytools' values 4, 5, 6 and 0. `dev_soe_ip.h` (the Turing header stops at bit 2) names bits 5:4 L2C_WR and bits 9:8 L2C_RD, the L2 eviction class of writes and reads: 0 evict first, 1 evict normal (the reset value), 2 evict last. So 0x114 means physical VRAM with normal L2 eviction for both directions. That the Fermi field has the same meaning is inferred from the matching layout (section 19, hardware test list). |
| `base + 0x11c` | XFER_EXT_OFFSET | 0: byte offset added to the base; for a code load also the virtual code address the loaded page is tagged with. |
| `base + 0x110` | XFER_EXT_BASE | External address >> 8. |
| `base + 0x114` | XFER_LOCAL_ADDRESS | 0: physical address in the Falcon's code (or data) memory. |
| `base + 0x118` | XFER_CTRL | 0x6610: bits 5:4 = 1 (code load; 0 = data load, 2 = data store), bits 10:8 = 6 (transfer size 4 << 6 = 256 bytes; code loads always move 256 bytes), bits 14:12 = 6 (MEMIF port 6). Writing the register queues the transfer; bit 0 reads 1 while the request still waits for a queue slot. |

The DMA therefore copies only the first 256-byte page of the image into code memory at address 0; that page must load
the rest of the image itself (with the Falcon's own transfer instructions), hence "self-bootstrapping". Transfer status:
`base + 0x120` bit 1 = a data transfer is pending, bits 18:16 = stores pending, bits 26:24 = loads pending. Pre-Fermi
Falcons used the value 0x04000000 for the port register instead (port layout differs; `engine/falcon.c`).

Shutdown: `mask(base + 0x048, 3, 0)` and `base + 0x014 = 0xffffffff`.

Interrupts (all Falcons driven through PFIFO): `pending = rd32(base + 0x008) & rd32(base + 0x01c) &
~(rd32(base + 0x01c) >> 16)`; the current channel instance is `(rd32(base + 0x050) & 0x3fffffff) << 12`. Bit 6 is the
engine-defined error interrupt, bit 4 means the microcode halted. Acknowledge by writing the bits to `base + 0x004`.

### 8.2 FECS/GPCCS context-switch firmware: loading

**Built-in firmware** (the default):

1. `0x000260 = 0`.
2. Load the FECS data segment into DMEM at 0 and its code into IMEM at 0 through the FECS ports (0x4091c0/0x4091c4,
   0x409180/0x409184/0x409188). Load the GPCCS images the same way through the GPCCS broadcast ports
   (0x41a1c0/0x41a1c4, 0x41a180/0x41a184/0x41a188): one upload reaches every GPC.
3. `0x000260 = 1`.
4. Append the golden-context register lists to the firmware's DMEM tables ("csdata", below): the `hub` list to FECS
   (table at DMEM 0x000, registers relative to 0), `gpc_0` and `gpc_1` to GPCCS (table at 0x000, relative to 0x418000),
   `tpc` to GPCCS (table at 0x004, relative to 0x419800), `ppc` (GF117) to GPCCS (table at 0x008, relative to 0x41be00).
   The lists are those of [NVC0Fermi.GoldenContext.md](NVC0Fermi.GoldenContext.md): the firmware saves and restores
   exactly these registers.
5. `0x40910c = 0`, `0x409100 = 2` (start FECS; FECS starts the GPCCS units itself).
6. Wait (2 s) for `0x409800` bit 31. The size of a channel's PGRAPH context image is then in `0x409804`.

csdata upload, for one list with table offset `T` (0x000/0x004/0x008) and base address `B`:

1. `falcon + 0x1c0 = 0x02000000 + T` (DMEM read with auto-increment at T). Read `falcon + 0x1c4` twice: the first read
   is the list start, the second the list end. `star = max(first, second)` is where new entries go.
2. `falcon + 0x1c0 = 0x01000000 + star` (DMEM write with auto-increment).
3. Walk the list's registers in order (each init row expands into `count` registers `addr + i * pitch`). Group runs of
   consecutive registers (each 4 bytes after the previous) of at most 32 registers. Emit one word per run:
   `((run_length - 1) << 26) | (first_register - B)`, advancing `star` by 4 for every word but the last.
4. `falcon + 0x1c0 = 0x01000004 + T`, `falcon + 0x1c4 = star + 4` (new list end).

**NVIDIA firmware** (optional, nouveau uses it only with the `NvGrUseFW` option): files `nouveau/nvXX_fuc409c` (FECS
code), `nvXX_fuc409d` (FECS data), `nvXX_fuc41ac` (GPCCS code), `nvXX_fuc41ad` (GPCCS data), `XX` the chipset in hex;
without the `nvXX_` prefix as a fallback.

1. `0x000260 = 0`; load the four images into DMEM/IMEM at 0 as above; `0x000260 = 1`.
2. `0x409800 = 0`, `0x41a10c = 0`, `0x40910c = 0`; start GPCCS and then FECS. This path uses the falcon library's start:
   no entry-point write; write 2 to `base + 0x130` if `base + 0x100` bit 6 is set, otherwise to `base + 0x100`
   (GPCCS base 0x41a000, FECS base 0x409000).
3. Wait (2 s) for `0x409800` bit 0.
4. Set the watchdog (FECS method 0x21 with data 0x7fffffff), then query the context image size (method 0x10), the zcull
   image size (0x16) and the PM image size (0x25) (section 8.3).

### 8.3 FECS host interface ("FECS methods")

The host talks to FECS through two FIFO registers and the CC_SCRATCH registers:

| Register | Name | Use |
|---|---|---|
| 0x409500 | FIFO data | Argument of the next command. |
| 0x409504 | FIFO command | Writing queues the command (data from 0x409500). |
| 0x409800 + n*4 | CC_SCRATCH[n] | n = 0..7. Status words written by the firmware. |
| 0x409820 + n*4 | CC_SCRATCH_SET[n] | Write 1-bits to set bits of SCRATCH[n]. |
| 0x409840 + n*4 | CC_SCRATCH_CLR[n] | Write 1-bits to clear bits of SCRATCH[n]. |
| 0x409b00 | CHAN_ADDR | Current channel: bits 27:0 = instance >> 12, bit 31 = valid. |
| 0x409b04 | CHAN_NEXT | Next channel (bit 31 = valid). |
| 0x409c18 | INTR_UP | Firmware-to-host interrupt status. |
| 0x409c1c | INTR_UP_SET | Set by the firmware to raise INTR_UP. |
| 0x409c20 | INTR_UP_ACK | Host writes the bits to acknowledge. |
| 0x409c24 | INTR_UP_EN | Enable mask (section 7.6 step 10). |

**Built-in firmware commands.** The host sets `0x409840` (SCRATCH_CLR[0]) to clear the status, writes the argument
to 0x409500 and the command to 0x409504, and waits for `0x409800` bit 31:

| Command | Argument | Action |
|---|---|---|
| 0x0001 | `0x80000000 | instance >> 12` | Make the channel current for context-switch purposes without transferring context (used while building the golden context). |
| 0x0002 | channel | Save the current channel's context to its image. |
| 0x4001 | (internal) | Context switch requested by the hardware (queued by the CHSW interrupt). |
| other | | Error `E_BAD_COMMAND`, reported as `command << 16 | 1`; no completion bit is set for it. |

Errors: the firmware writes the error code to CC_SCRATCH[5] (0x409814) and raises INTR_UP bit 0. Codes:
`E_BAD_COMMAND` = 1, `E_CMD_OVERFLOW` = 2 (command queue full), `E_BAD_FWMTHD` = 3. For `E_BAD_FWMTHD` (a class method
that the hardware routes to the firmware and that the firmware does not handle) CC_SCRATCH[2] (0x409808) holds the
class, CC_SCRATCH[3] (0x40980c) the method address and CC_SCRATCH[4] (0x409810) the data; the firmware then writes
`0x400144 = 0x100` to release PGRAPH.

**NVIDIA firmware commands.** Data goes to 0x409500, the command to 0x409504; every wait is 2 s:

| Command | Name | Before | Data | Completion |
|---|---|---|---|---|
| 0x03 | BIND_POINTER | `mask(0x409800, 0x30, 0)` | `0x80000000 | instance >> 12` | 0x409800 bit 4 done, bit 5 failed. |
| 0x04 | HALT_PIPELINE | `0x409804 = 0xffffffff`, `0x409800 = 0` | 0xffffffff | 0x409804 == 1 done, == 2 failed. |
| 0x09 | WFI_GOLDEN_SAVE | `mask(0x409800, 3, 0)` | instance (as for 0x03) | 0x409800 bit 0 done, bit 1 failed. |
| 0x10 | DISCOVER_IMAGE_SIZE | `0x409800 = 0` | 0 | Size in bytes = 0x409800 once non-zero. |
| 0x16 | DISCOVER_ZCULL_IMAGE_SIZE | `0x409800 = 0` | 0 | As above. |
| 0x21 | SET_WATCHDOG_TIMEOUT | | timeout (nouveau: 0x7fffffff) | No completion wait. |
| 0x25 | DISCOVER_PM_IMAGE_SIZE | `0x409800 = 0` | 0 | As 0x10. |
| 0x30 | DISCOVER_REGLIST_IMAGE_SIZE | `0x409800 = 0` | 1 | As 0x10. |
| 0x31 | SET_REGLIST_BIND_INSTANCE | `0x409810 = instance`, `0x409800 = 0` | 1 | 0x409800 == 1. |
| 0x32 | SET_REGLIST_VIRTUAL_ADDRESS | `0x409810 = address >> 8`, `0x409800 = 0` | 1 | 0x409800 == 1. |
| 0x38 | STOP_CTXSW | `0x409804 = 0xffffffff`, `0x409800 = 0` | 0xffffffff | 0x409804 == 1 done, == 2 failed. |
| 0x39 | START_CTXSW | as 0x38 | 0xffffffff | as 0x38. |

nouveau uses 0x38/0x39 to pause and resume context switching (nested: the first pause sends 0x38, the matching last
resume sends 0x39) and sends 0x04 only when NVIDIA's firmware is loaded. The built-in firmware's command decoder only
knows 0x0001, 0x0002 and 0x4001. Its main loop (`gr/fuc/hub.fuc`) answers any other command, 0x38 and 0x39 included, by
writing `command << 16 | 1` (E_BAD_COMMAND) to CC_SCRATCH[5] and raising its host interrupt (FECS status bit 0, section
14.2); it does not set bit 31 of CC_SCRATCH[0] and never writes 0x409804, so 0x409804 keeps the 0xffffffff the host wrote
and the host's wait for 1 or 2 times out (nouveau: -ETIMEDOUT after 2 s). With the built-in firmware a driver must
therefore not send 0x38/0x39. nouveau never does on Fermi: its only callers of the pause/resume pair are in the Pascal
fault-replay code (`subdev/mmu/vmmgp100.c`), and 0x04 is sent only when NVIDIA's firmware is loaded.

Context-switch load detection (used in recovery): with the built-in firmware a load is in progress when 0x40981c
bit 6 is set; with NVIDIA's firmware when 0x409808 bit 19 is set.

FECS reset (`fecs_reset`): `0x409614 = 0x00000070`, wait 10 us, `mask(0x409614, 0x700, 0x700)`, wait 10 us, read
0x409614 back.

### 8.4 FECS/GPCCS firmware internals (built-in firmware)

This describes what the built-in firmware does, so that a replacement can be written.

Register names (FECS at 0x409000; GPCCS at 0x41a000 + the same offsets):

| Offset | Name | Notes |
|---|---|---|
| 0x004 | INTR_ACK | |
| 0x008 | INTR | Bits: FIFO 0x004, CHSW 0x100, FWMTHD 0x400. |
| 0x00c | INTR_MODE | FIFO interrupt is level-triggered, the others edge. |
| 0x010 | INTR_EN_SET | Firmware writes 0x8704 (FIFO, CHSW, 9, FWMTHD, 15). |
| 0x01c | INTR_ROUTE | |
| 0x048 | ACCESS | Bit 1: FIFO. |
| 0x064 | FIFO_DATA | |
| 0x068 | FIFO_CMD | |
| 0x074 | FIFO_ACK | |
| 0x108 | CAPS | Bits 17:9 x 256 = DMEM size (stack placed at the top). |
| 0x400 | SIGNAL | |
| 0x404 | IROUTE | Interrupt routing table. |
| 0x40c, 0x410 | BAR_MASK0/1 | GPC completion barrier masks (`(1 << gpc_count) - 1`). |
| 0x414 | BAR | Barrier status. |
| 0x418 | BAR_SET | GPCs set their bit here when a transfer completes. |
| 0x608 | UNITS (GPCCS) | Unit presence. |
| 0x614 | RED_SWITCH | FECS: ENABLE_ROP 0x400, ENABLE_GPC 0x200, ENABLE_MAIN 0x100, POWER_ROP 0x40, POWER_GPC 0x20, POWER_MAIN 0x10, PAUSE_GPC 2, PAUSE_MAIN 1. GPCCS: UNK11 0x800, ENABLE 0x200, POWER 0x20, PAUSE 2. |
| 0x618 | MYINDEX (GPCCS) | Index of this GPC. |
| 0x700 | MMCTX_SAVE_SWBASE | Context base for register save. |
| 0x704 | MMCTX_LOAD_SWBASE | Context base for register load. |
| 0x710 | MMCTX_BASE | MMIO base of the list. |
| 0x714 | MMCTX_CTRL | Start/direction of an MMIO context transfer. |
| 0x718 | MMCTX_MULTI_STRIDE | Stride for per-TPC transfers (0x800). |
| 0x71c | MMCTX_MULTI_MASK | TPC mask. |
| 0x720 | MMCTX_QUEUE | List entries are written here. |
| 0x724-0x730 | MMIO_BASE, MMIO_CTRL, MMIO_RDVAL, MMIO_WRVAL | Firmware-side priv register access. |
| 0x74c | MMCTX_LOAD_COUNT | |
| 0x800-0x81c | CC_SCRATCH[0..7] | |
| 0x820-0x83c | CC_SCRATCH_SET[0..7] | |
| 0x840-0x85c | CC_SCRATCH_CLR[0..7] | |
| 0x86c | UNK86C | Set to 0x00 or 0x10 around strand transfers (0x10 needed for correct strand save). |
| 0x880 | STRANDS_CNT | Number of strands. |
| 0x908, 0x90c | STRAND_SAVE_SWBASE, STRAND_LOAD_SWBASE | |
| 0x910 | STRAND_WORDS | Size of the selected strand. |
| 0x918 | STRAND_DATA | |
| 0x91c | STRAND_SELECT | |
| 0x928 | STRAND_CMD | SEEK 1, GET_INFO 2, SAVE 3, LOAD 4, ACTIVATE_FILTER 0xa, DEACTIVATE_FILTER 0xb, ENABLE 0xc, DISABLE 0xd. |
| 0x93c | STRAND_FILTER | |
| 0xa04 | MEM_BASE | Base (>> 8) for the Falcon's external memory transfers. |
| 0xa0c | MEM_CHAN | Channel for MEM_CMD. |
| 0xa10 | MEM_CMD | 7 = LOAD_CHAN (select a channel's VM). |
| 0xa20 | MEM_TARGET | Bit 31 (UNK31), bits 1:0: 1 = VM (virtual), 2 = VRAM (physical). |
| 0xb00 | CHAN_ADDR | |
| 0xb04 | CHAN_NEXT | |
| 0xb0c | CHSW | Write 1 (ACK) to acknowledge a context switch request. |
| 0xc1c | INTR_UP_SET | |
| 0xc24 | INTR_UP_EN | |
| 0xcfc | TPC_STATUS (GPCCS) | |

FECS start-up:

1. Stack at the top of DMEM (CAPS bits 17:9 times 256). Enable FIFO access (ACCESS bit 1).
2. Interrupt routing (IROUTE): 0x2003 -> Falcon interrupt 8 (channel switch), 0x2004 -> 9, 0x200b -> 10 (firmware
   method), 0x200c -> 15. INTR_EN_SET = 0x8704; FIFO interrupt level-triggered.
3. Read the GPC and ROP counts; BAR_MASK0/1 = `(1 << gpc_count) - 1`.
4. Context layout: the first 256 bytes of every context image are reserved for the firmware (the header below). The
   hub's MMIO register list (from csdata) follows, then the strands (256-byte aligned; strand size in 256-byte blocks
   = `(STRAND_WORDS >> 6) + 1`), then each GPC's area. The formula is the firmware's own (`gr/fuc/com.fuc`,
   `strand_ctx_init`): after a GET_INFO command on all strands it walks the strands in order, writes the running offset
   (256-byte units) into each strand's STRAND_SAVE_SWBASE (0x409908) and STRAND_LOAD_SWBASE (0x40990c), reads the strand's
   size in 32-bit words from 0x409910 and advances by `(words >> 6) + 1` blocks; the strand count is in 0x409880. Because
   the firmware itself programs every strand's base, the layout it builds is by definition the one the hardware uses; the
   extra block when the size is an exact multiple of 64 words is just slack.
5. For each GPC g: write the GPC's context offset to `GPC g CC_SCRATCH[1]` (`0x502804 + g*0x8000`), `0x50210c = 0`,
   `0x502104 = 0` (entry), `0x502100 = 2` (start); wait for `GPC g CC_SCRATCH[0]` (0x502800) bit 31; add the size that
   the GPC returns in CC_SCRATCH[1] to the total.
6. Write the total size to CC_SCRATCH[1] (0x409804) and set CC_SCRATCH[0] bit 31: the host sees "ready".

FECS data segment: the hub register list is pre-seeded with one entry, `0x0417e91c` (register 0x17e91c, 2 registers:
the L2 configuration words) before the host appends the csdata list.

Context switch (CHSW interrupt, command 0x4001):

1. If a channel is current, save its context: hub MMIO list through MMCTX, strands, and the GPC contexts. GPC
   transfers are started by `0x41a500 = context pointer` (GPC broadcast write-command data) and `0x41a504 = load_bit |
   (direction_flags << 1)` (command 0-3 = transfer variants); each GPC writes its bit to BAR_SET (0x409418) when done.
2. Load the new channel: read the channel's instance block at offset 0x210 (16 bytes): context pointer =
   `(word[1] << 24) | (word[0] >> 8)` (that is, the GPU virtual address >> 8). Select the channel's VM (MEM_CMD
   LOAD_CHAN), then fetch the 256-byte context header.
3. If the header's MMIO list count is non-zero (first load of the channel), execute the list: each 8-byte entry is
   `register, value`; then store count = 0 back into the header so it never runs again.
4. Restore hub registers, strands and GPC contexts; acknowledge with CHSW = 1.

Context image header (first 256 bytes of a channel's PGRAPH context, written by the host):

| Offset | Built-in firmware | NVIDIA firmware |
|---|---|---|
| 0x00 | MMIO list entry count (pairs) | |
| 0x04 | MMIO list GPU VA >> 8 | |
| 0x10 | | MMIO list entry count |
| 0x14 | | MMIO list VA, low 32 bits |
| 0x18 | | MMIO list VA, high 32 bits |
| 0x1c | | 1 |
| 0x20 | | 0 |
| 0x28 | | 0 |
| 0x2c | | 0 |
| 0xf4 | | 0 |
| 0xf8 | | 0 |

GPCCS: same structure on each GPC. Its own register list covers `GPC_UNIT(g, ...)` registers (the gpc_0/gpc_1 lists
relocated to `0x500000 + g * 0x8000`), and the TPC list relocated to `0x504000 + g * 0x8000` and replicated for each TPC
with stride 0x800 under the TPC mask (MMCTX_MULTI_STRIDE/MASK).

### 8.5 Copy and video engines

- Copy engines: built-in Falcon firmware (code and data from `ce/fuc/gf100.fuc3`), loaded as in 8.1. After start,
  write `base + 0x084 = n` (n = 0 for CE0, 1 for CE1; the engine instance index). CE0 exposes class 0x90b5 (FERMI_DMA),
  CE1 exposes 0x90b8 (FERMI_DECOMPRESS). Error interrupt (Falcon bit 6): `status = rd32(0x104040 + n*0x1000)`; bits 15:0
  are the error (1 ILLEGAL_MTHD, 2 INVALID_ENUM, 3 INVALID_BITFIELD), bits 26:16 hold the method (`(value >> 16 &
  0x7ff) << 2`) and bits 29:27 the subchannel; the data is in `0x104044 + n*0x1000`.
- Video engines MSVLD (0x084000), MSPDEC (0x085000), MSPPP (0x086000): nouveau has no firmware of its own. It loads
  `nouveau/nvXX_fucYYY` (self-bootstrapping image in VRAM, 8.1) or the pair `nouveau/nvXX_fucYYYd` (data) and
  `nouveau/nvXX_fucYYYc` (code), with `XX` the chipset and `YYY` the base >> 12 (084, 085, 086). After start it writes
  `base + 0x010 = 0x0000fff2` and `base + 0x01c = 0x0000fff2` (interrupt enables and routing). The command interface of
  these engines (classes 0x90b1, 0x90b2, 0x90b3) is defined by that firmware; Mesa's reverse-engineered protocol is in
  [NVC0Fermi.Video.md](NVC0Fermi.Video.md).
- PMU: section 15.5.

## 9. Memory management

### 9.1 Address spaces

- GPU virtual addresses are 40 bits; physical (DMA) addresses are 40 bits.
- Every channel has an address space (VM), described by a page directory whose address is in the channel's instance
  block (section 10.3). BAR1 and BAR2 each have their own VM (section 9.5). PGRAPH's FECS/GPCCS access channel context
  through the channel's VM.
- Apertures (the "target" of a page table, page or instance block): VRAM, coherent system memory ("host"), and
  non-coherent system memory.

### 9.2 Page tables

Two levels: a page directory (PGD) with 8-byte entries, and per PDE either or both of a small-page table (SPT, 4 KiB
pages) and a big-page table (LPT). The big page size is global, selected by 0x100c80 bit 0 (0 = 128 KiB, 1 = 64 KiB); the
GPC MMU copy of it is 0x418880 (section 7.6). All tables are 4 KiB aligned.

| Big page | Level | Index bits | Entry size | Covers per entry |
|---|---|---|---|---|
| 128 KiB | PGD | 13 (VA 39:27) | 8 | 128 MiB |
| 128 KiB | SPT | 15 (VA 26:12) | 8 | 4 KiB |
| 128 KiB | LPT | 10 (VA 26:17) | 8 | 128 KiB |
| 64 KiB | PGD | 14 (VA 39:26) | 8 | 64 MiB |
| 64 KiB | SPT | 14 (VA 25:12) | 8 | 4 KiB |
| 64 KiB | LPT | 10 (VA 25:16) | 8 | 64 KiB |

Big pages can map VRAM only (and may be compressed); 4 KiB pages can map VRAM or system memory and are never compressed.

**PDE** (64 bits):

| Bits | Field |
|---|---|
| 1:0 | Big-page table aperture: 0 = none, 1 = VRAM, 2 = coherent system memory, 3 = non-coherent system memory. |
| 31:4 | Big-page table address >> 12 (the entry holds `address >> 8`; the table is 4 KiB aligned so bits 3:0 of that are 0). |
| 33:32 | Small-page table aperture (same encoding). |
| 34 | Small-page table volatile (set for coherent system memory). |
| 35 | Big-page table volatile (set for coherent system memory). |
| 63:36 | Small-page table address >> 12 (the entry holds `(address >> 8) << 32`). |

A PDE that has neither table is 0.

**PTE** (64 bits):

| Bits | Field |
|---|---|
| 0 | Valid. |
| 1 | Privileged (only privileged clients, such as FECS, may access). |
| 2 | Read-only. |
| 31:4 | Physical address >> 12 (the entry holds `address >> 8` from bit 0 upward, combined with bits 2:0). |
| 32 | Volatile (do not cache in L2; used for coherent system memory). |
| 34:33 | Aperture: 0 = VRAM, 2 = coherent system memory, 3 = non-coherent system memory. |
| 43:36 | Kind (storage type, section 9.3). |
| 63:44 | Compression tag line (comptag) index; increments by 1 for each consecutive big page of a compressed mapping. |

Invalid (unmapped) PTEs are written as 0.

**TLB invalidate** (after every page-table change):

1. Wait (2 s) until `0x100c80 & 0x00ff0000` is non-zero (space in the invalidate queue).
2. Unless invalidating all address spaces: `0x100cb8 = ((PD address >> 12) << 4) | aperture` (aperture 0 VRAM, 2 coherent
   host, 3 non-coherent host).
3. `0x100cbc = 0x80000000 | type`: type bit 0 = all pages of the given PDB, bit 1 = all PDBs, bit 2 = hub only (used for
   the BAR address spaces).
4. Wait (2 s) for `0x100c80` bit 15.

The host methods MEM_OP_A/MEM_OP_B of the channel class let a channel invalidate its own TLB
([NVC0Fermi.MethodsOther.md](NVC0Fermi.MethodsOther.md)).

### 9.3 Kinds and compression

The PTE kind selects the memory layout (pitch, block-linear color of a given element size and sample count, depth formats)
and whether the page is compressed. The complete 256-entry table, with the uncompressed fallback of every compressed
kind, is in [NVC0Fermi.Tables.md](NVC0Fermi.Tables.md). Rules:

- Kind 0x00 is pitch (linear) memory. Kind 0xfe is the generic block-linear color kind (8- to 128-bit elements,
  uncompressed). Mesa's choices for render targets on Fermi:

| Surface | Uncompressed kind | Compressed kind (`ms` = log2 sample count) |
|---|---|---|
| Z16 | 0x01 | 0x02 + ms |
| S8Z24 / X8Z24 | 0x46 | 0x51 + ms |
| Z24S8 / Z24X8 | 0x11 | 0x17 + ms |
| Z32F | 0x7b | 0x86 + ms |
| Z32F_X24S8 | 0xc3 | 0xce + ms |
| 128-bit color | 0xfe | 0xf4 + 2*ms |
| 64-bit color | 0xfe | 0xe6 (1x), 0xeb (2x), 0xed (4x), 0xf2 (8x) |
| 32-bit color | 0xfe | 0xdd (2x), 0xdf (4x), 0xe4 (8x); single-sampled 32-bit is left uncompressed (0xdb gives wrong results in Mesa's experience) |
| 8/16-bit color | 0xfe | none |
| Linear, cursor | 0x00 | none |

- A compressed kind is only valid on VRAM and with a big page size; the mapping needs comptag lines: one line per 128 KiB
  (with 64 KiB big pages nouveau allocates `size >> 16` lines). Lines are allocated from the comptag RAM (section 9.7),
  cleared before use, and the first line index goes into PTE bits 63:44. If no lines are available, map with the
  fallback (uncompressed) kind from the table instead.

### 9.4 Block-linear surface layout

Block-linear surfaces are made of GOBs (groups of bytes) of 64 bytes x 8 rows = 512 bytes, arranged into blocks of
`2^y` GOBs high and `2^z` GOBs deep (one GOB wide). The tile mode word used by the 3D/2D/copy classes and by nouveau's
`tile_mode` has:

| Bits | Field |
|---|---|
| 3:0 | log2 block width in GOBs (always 0 on Fermi). |
| 7:4 | log2 block height in GOBs (0-5: 8 to 256 rows). |
| 11:8 | log2 block depth in GOBs (0-5). |

Mesa picks the block height from the surface height in blocks: `> 64` rows -> 4 (16 GOBs), `> 32` -> 3, `> 16` -> 2,
`> 8` -> 1, else 0; 3D textures cap the height at 2 and pick the depth from the depth (`> 16` -> 5 only when height < 2,
`> 8` -> 4, `> 4` -> 3, `> 2` -> 2, `> 1` -> 1). A mip level's pitch is the row size in bytes rounded up to 64 bytes
(`64 << x`); the level size is `pitch * align(rows, 8 << y) * align(depth, 1 << z)`; array layers are spaced by the
total mip-chain size rounded up to the size of one block of level 0.

Within a color GOB the bytes are arranged in 16-byte lines. With `x` the byte offset in the 64-byte row and `y` the row
(0-7), the 16 lines of the GOB are at these byte offsets (from Mesa's NIL copy code):

| GOB offset | x (bytes) | y |
|---|---|---|
| 0x000 | 0-15 | 2 |
| 0x010 | 0-15 | 3 |
| 0x020 | 0-15 | 0 |
| 0x030 | 0-15 | 1 |
| 0x040 | 16-31 | 0 |
| 0x050 | 16-31 | 1 |
| 0x060 | 16-31 | 2 |
| 0x070 | 16-31 | 3 |
| 0x080 | 16-31 | 4 |
| 0x090 | 16-31 | 5 |
| 0x0a0 | 16-31 | 6 |
| 0x0b0 | 16-31 | 7 |
| 0x0c0 | 0-15 | 6 |
| 0x0d0 | 0-15 | 7 |
| 0x0e0 | 0-15 | 4 |
| 0x0f0 | 0-15 | 5 |
| 0x100-0x1f0 | as 0x000-0x0f0 with x + 32 | same |

(The comment that accompanies this code in Mesa draws the sector grid differently from what the code does; the table
follows the code.)

This arrangement inside the GOB is what envytools (`docs/hw/memory/g80-surface.rst`) calls the low-level rearrangement.
It depends on the storage type (kind), and the VM hides it: when a surface is accessed through a virtual mapping whose
PTEs carry the surface's own kind (section 9.3), the CPU or engine sees only the high-level block-linear layout, in which
a Fermi GOB is 64 bytes by 8 rows stored row by row (row y of the GOB at byte `y * 64`, GOB size and alignment 0x200
bytes; G80 GOBs are 64 bytes by 4 rows). The low-level arrangement is visible only when the memory is read with a
different kind, such as kind 0 (pitch) or through PRAMIN. The table above is the arrangement Mesa's NIL applies when it
copies between linear memory and a tiled colour image on the CPU, so it is the one to use when the CPU mapping does not
carry the colour kind; with a correctly kinded BAR1 mapping the CPU uses the plain row-by-row GOB instead (envytools).

Depth/stencil surfaces use their own low-level arrangement (Mesa's NIL names it "FermiZS" and describes it nowhere;
envytools does not describe it either). A driver never needs it: map the depth surface for the CPU through BAR1 with the
depth surface's own kind, and the memory controller presents the high-level layout above; or copy it with the copy
engine or the 2D engine. Only a CPU access through a kind-0 or PRAMIN mapping would see the unknown arrangement.

### 9.5 BAR1 and BAR2

- Each BAR has a VM covering the BAR size (BAR2 may be halved: then write bit 30 in 0x1714 as well; envytools names
  bit 30 of the BAR1, BAR3 (= nouveau's BAR2) and PEEPHOLE binding registers 0x001704/0x001714/0x001718 `UNK30` without a
  meaning; section 16) and a 4 KiB instance
  block whose words 0x200-0x20f hold the page-directory pointer as in section 10.3.
- BAR1: `0x001704 = 0x80000000 | instance >> 12` (bit 31 = enable; clear bit 31 to disable).
- BAR2: `0x001714 = 0x80000000 | instance >> 12`. The BAR2 page tables must be allocated in full before it is enabled
  (they cannot be written through BAR2 before it works); write them through PRAMIN.
- TLB invalidates for BAR VMs use the hub-only type (bit 2).
- After CPU writes through a BAR, flush: `0x070000 = 1`, wait (2 s) until bit 1 reads 0. nouveau's BAR1/BAR2 "wait"
  on Fermi performs this flush twice in a row (the reason is not given in the sources).

### 9.6 Frame buffer

- Partitions: `fbp_count = rd32(0x022438)`, disabled mask `rd32(0x022554)`. For each enabled partition p the amount of
  memory in MiB is `rd32(0x11020c + p*0x1000)`, with one L2 slice (LTC) per partition. On GF108 the partition-to-FBPA
  relation is read from 0x02243c: FBPAs per FBP = `rd32(0x02243c) / fbp_count`; the bits of 0x022554 are then per
  FBPA, the size of a partition is the sum over its enabled FBPAs, and the partition counts as one LTC.
- Mixed memory (partitions with different sizes): with `common = min(size / ltcs)` over enabled partitions and
  `ltc_total` the number of LTCs, the lower region `[0, common * ltc_total)` is interleaved over all partitions; the
  remainder (`total - lower`) is addressed from `common + 0x2_0000_0000` (note: the per-LTC common size plus 8 GiB, not
  the lower region's size). nouveau uses the same 8 GiB base (`.upper = 0x2_0000_0000`) for GF100, GF108 and GK104,
  and 64 GiB for GM107 and later. envytools (`rnndb/memory/gf100_pffb.xml`) names the hardware control: PFFB
  `PART_CONFIG` (0x100800) bits 3:0 = partition count, bit 4 = MEM_SPLIT_ENABLE (and on GK104 and later bits 7:5 = the
  partition that holds the second region). Neither source states the formula the memory controller uses for the
  second region's address; nouveau's is the only one given (section 19, hardware test list).
- Reserved VRAM: nouveau keeps the first 256 KiB and the last 1 MiB out of the allocator (VBIOS, display, VGA).
- Memory type: from the VBIOS M0203 table (`ramcfg = (rd32(0x101000) & 0x3c) >> 2` selects the entry)
  ([VideoBios.md](VideoBios.md)): DDR2, DDR3, GDDR3, GDDR5.
- Debug buffers: the MMU needs two scratch buffers (`mmu_rd`, `mmu_wr`) in instance memory, 4 KiB aligned, each
  `1 << big_page_shift` bytes (128 KiB by default; at least 0x1000), whose addresses are given to the GPC MMU
  (section 7.6).
- Big-page size: 128 KiB by default (nouveau option `NvFbBigPage`, 16 or 17); `mask(0x100c80, 1, 1)` selects 64 KiB,
  `mask(0x100c80, 1, 0)` 128 KiB. PGRAPH mirrors this bit into 0x418880 (section 7.6).
- System-memory flush page: `0x100c10 = physical address >> 8` of a 4 KiB system-memory page.
- FB interrupts: PMC bits 27 (PFFB) and 13 (PBFB) (section 14.6).

### 9.7 L2 cache and compression tags (LTC)

- `ltc_count` = number of enabled FB partitions (0x022438 with mask 0x022554). `lts_per_ltc = rd32(0x17e8dc) >> 28`.
  Per-slice registers are at `0x141000 + ltc*0x2000 + lts*0x400`.
- Comptag RAM size: `tags = (VRAM size >> 17) / 4` (enough for a quarter of VRAM); cap it at `1 << 16` lines when
  `0x100c80` bit 12 is set, otherwise at `1 << 17` (the PTE comptag field width); round up to a multiple of 64. With
  `align = ltc_count * 0x800` and `margin = max(0x6000, align)`, allocate `tags / 64 * 0x6000 + margin + align` bytes of
  VRAM (4 KiB aligned, contiguous). `tag_base = ceil((address + margin) / align)`.
- Init:
  1. `mask(0x17e820, 0x00100000, 0)` (0x17e820 is the LTC interrupt enable; this clears one enable bit).
  2. `0x17e8d8 = ltc_count`, `0x17e8d4 = tag_base`.
  3. `mask(0x17e8c0, 0x00000002, big_page_is_128k ? 2 : 0)`.
- Clear comptag lines `[start, end]`: `0x17e8cc = start`, `0x17e8d0 = end`, `0x17e8c8 = 4`; then for every LTC c and
  slice s wait (2 s) until `0x1410c8 + c*0x2000 + s*0x400` reads 0.
- ZBC (L2 side): `0x17ea44 = index` (bits 3:0), color words `0x17ea48-0x17ea54`, depth `0x17ea58` (section 11.8).
- L2 eviction tuning: if `0x121c74` (PRIVRING ROP station count) equals 1, `mask(0x17e91c, 0x001f0000, 0x00090000)`
  (max ways evict = 9).
- Invalidate: `0x070004 = 1`, wait until bits 1:0 clear. Flush (write back): `0x070010 = 1`, wait until bits 1:0 clear.
- Interrupt: register 0x00017c holds one bit per LTC with a pending interrupt; for each such LTC c and each slice s read
  `0x141020 + c*0x2000 + s*0x400`; bits 15:0 give the reasons below; acknowledge by
  writing the value back. Bits:

| Bit | Name |
|---|---|
| 0x0001 | IDLE_ERROR_IQ |
| 0x0002 | IDLE_ERROR_CBC |
| 0x0004 | IDLE_ERROR_TSTG |
| 0x0008 | IDLE_ERROR_DSTG |
| 0x0010 | EVICTED_CB |
| 0x0020 | ILLEGAL_COMPSTAT |
| 0x0040 | BLOCKLINEAR_CB |
| 0x0100 | ECC_SEC_ERROR |
| 0x0200 | ECC_DED_ERROR |
| 0x0400 | DEBUG |
| 0x0800 | ATOMIC_TO_Z |
| 0x1000 | ILLEGAL_ATOMIC |
| 0x2000 | BLKACTIVITY_ERR |

### 9.8 Memory training and reclocking

GDDR5 training patterns are loaded at init (gf100 RAM code): for `i = 0 .. 0x2f`:

1. `0x10f968 = i << 8`, `0x10f96c = i << 8`.
2. `0x10f920 = 0x100 | train0[i % 12]`, `0x10f924 = 0x100 | train0[i % 12]`.
3. `0x10f918 = train1[i % 12]`, `0x10f91c = train1[i % 12]`.
4. `0x10f920 = train0[i % 12]`, `0x10f924 = train0[i % 12]`.
5. `0x10f918 = train1[i % 12]`, `0x10f91c = train1[i % 12]`.

`train0 = {0x00, 0xff, 0x55, 0xaa, 0x33, 0xcc, 0x00, 0xff, 0xff, 0x00, 0xff, 0x00}`,
`train1 = {0x00000000, 0xffffffff, 0x55555555, 0xaaaaaaaa, 0x33333333, 0xcccccccc, 0xf0f0f0f0, 0x0f0f0f0f, 0x00ff00ff,
0xff00ff00, 0x0000ffff, 0xffff0000}`. nouveau (`ramgf100.c`, `gf100_ram_init`) indexes both 12-entry tables with
`i % 12` for the 48 entries (`i` = 0 to 0x2f), so the 12 patterns repeat four times. envytools describes neither the
pattern registers nor the training engine; whether the hardware needs these exact patterns is a hardware question
(section 19).

Training command: write the command to 0x10f910 and 0x10f914; if bit 31 of the command is set, wait (500 us) for
`0x110974 + p*0x1000 & 0xf == 0` on every enabled partition p.

Memory reclocking is done by building a script of register writes, waits and delays and executing it on the PMU (MEMX,
section 15.5) while the frame buffer is paused. The script contents (MPLL/refpll programming, timing registers from the
VBIOS rammap (version 0x10, entries at least 0x0e bytes) and timing table (entries at least 0x19 bytes), mode
registers) follow nouveau's `ramgf100.c`; the sequence is long and specific to the memory type. nouveau does not
enable memory reclocking on Fermi by default, and its GDDR5 path has a known defect (section 16), so this document does
not present that sequence as a working recipe; a driver that wants memory reclocking must port `ramgf100.c` with the
VBIOS tables in [VideoBios.md](VideoBios.md) and test it on hardware (section 19). Memory clock
source: 0x1373f0 bit 1 (1 = MPLL from the reference PLL, 0 = divider), reference SPPLL0/1 chosen by 0x137300 bit 8; the
VBIOS PLL limits use type 0x0c for the reference PLL and 0x04 for the memory PLL.

### 9.9 Instance memory and DMA objects

Instance memory (channel instance blocks, page tables, runlists, context buffers) is ordinary VRAM accessed through
BAR2 (or PRAMIN before BAR2 is up). Fermi graphics classes use GPU virtual addresses directly; DMA objects (ctxdma) are
only used by the display engine and legacy interfaces. Formats (24 bytes, written by the host):

GF100-GF116 (gf100 DMA object):

| Word | Contents |
|---|---|
| 0x00 | `flags0 = class | (kind << 22) | (priv << 20) | target | access`. target: 0x00000 VM, 0x10000 VRAM, 0x20000 coherent system, 0x30000 non-coherent system. access: 0 VM, 0x40000 read-only, 0x80000 read/write. priv: 0 VM, 1 user, 2 supervisor. kind: 0x00 pitch, 0xff use the VM's kind. |
| 0x04 | limit, low 32 bits |
| 0x08 | start, low 32 bits |
| 0x0c | `(limit >> 32) << 24 | (start >> 32)` |
| 0x10 | 0 |
| 0x14 | `flags5 = unkn << 16` (unkn = 2 for non-VM targets without explicit arguments, else 0) |

GF117/GF119 (gf119 DMA object):

| Word | Contents |
|---|---|
| 0x00 | `(kind << 20) | (page << 6) | target`, target 0x9 = VRAM; page 0 = big pages, 1 = small pages; kind as above. |
| 0x04 | start >> 8 |
| 0x08 | limit >> 8 |
| 0x0c-0x14 | 0 |

## 10. Command submission

### 10.1 Model

A **channel** (128 of them, IDs 0-127) is a 4 KiB instance block (RAMFC + engine context pointers + page directory
pointer), a USERD page with the PUT/GET registers, a GPFIFO ring of 8-byte entries that point at push buffers, and the
push buffers themselves. Up to eight subchannels per channel each hold one object (class instance); a method is sent to
a subchannel. The single **runlist** lists the channels the scheduler may run. A **PBDMA** fetches GPFIFO entries and
push-buffer data of the channel the scheduler selected and delivers methods to the engine that owns the subchannel's
object. Engines are switched between channels by context switching (PGRAPH through FECS; the other engines in hardware or
in their firmware).

Runlist engine IDs (bit positions in the runlist block/allow masks and engine status registers):

| ID | Engine | MMU fault engine ID | PBDMA |
|---|---|---|---|
| 0 | PGRAPH | 0x00 | 0 |
| 1 | MSPDEC (PVP) | 0x14 | 1 |
| 2 | MSPPP | 0x11 | 1 |
| 3 | MSVLD | 0x10 | 1 |
| 4 | CE0 | 0x15 | 2 |
| 5 | CE1 | 0x16 | 1 |
| 15 | Software (methods handled by the host driver) | none | |

### 10.2 PFIFO initialisation

1. Count PBDMAs: `save = rd32(0x000204)`, write 0xffffffff, read back the mask of implemented PBDMAs, restore `save`.
   (Fermi has up to 3.)
2. Enable them: `0x000204 = mask`, `0x002204 = mask`.
3. If PBDMAs 0-2 all exist, assign engines to PBDMAs. Register `0x002208 + e*4` is for engine e in the order PGRAPH,
   MSPDEC, MSPPP, MSVLD, CE0, CE1; the value is the complement of the PBDMA bit:
   `0x002208 = ~1`, `0x00220c = ~2`, `0x002210 = ~2`, `0x002214 = ~2`, `0x002218 = ~4`, `0x00221c = ~2`.
4. `mask(0x002a04, 0xbfffffff, 0xbfffffff)`: the frame-buffer access timeout, enabled with the longest period (envytools and
   nvgpu name 0x002a04 FB_TIMEOUT; see section 5.3).
5. For each PBDMA p: `mask(0x04013c + p*0x2000, 0x10000100, 0)`, `0x040108 + p*0x2000 = 0xffffffff` (clear),
   `0x04010c + p*0x2000 = 0xfffffeff` (enable all PBDMA interrupts but bit 8).
6. `mask(0x002200, 1, 1)` (enable PFIFO).
7. `0x002254 = 0x10000000 | (BAR1 address of the USERD area) >> 12`.
8. `0x002100 = 0xffffffff`, `0x002140 = 0x7fffffff` (bit 31, the non-stall engine interrupt, is enabled on demand),
   `0x002628 = 1` (engine interrupt enable).

### 10.3 Channel instance block (RAMFC)

4 KiB, 4 KiB aligned, zeroed, then:

| Offset | Value written by nouveau | Meaning (PBDMA register at the same offset; envytools `gf100_pfifo.xml` PSUBFIFO, nvgpu `hw_ram_gk20a.h` and `hw_pbdma_gk20a.h`) |
|---|---|---|
| 0x000 | 0 | GP_PUT (GPFIFO put index; the PBDMA copy of USERD 0x8c). |
| 0x008 | USERD address of this channel (section 10.4), low 32 bits | USERD: bits 1:0 target (0 VRAM, 2 coherent system memory, 3 non-coherent; nvgpu), address bits 31:9. |
| 0x00c | USERD address, high bits | USERD_HI. |
| 0x010 | 0x0000face | SIGNATURE. The PBDMA checks the low 16 bits against 0xface when it loads the channel and raises PBDMA interrupt bit 31 (SIGNATURE) on a mismatch (envytools, nvgpu). |
| 0x014 | 0 | GP_GET. |
| 0x018, 0x01c | 0 | Push-buffer GET (low, high). |
| 0x020, 0x024 | 0 | Top-level (main push buffer) GET (low, high). |
| 0x028 | 0 | REF counter (the value the SET_REFERENCE method writes; USERD 0x48). |
| 0x030 | 0xfffff902 | ACQUIRE (semaphore acquire retry and timeout): bits 6:0 retry mantissa = 2, bits 10:7 retry exponent = 2, bits 14:11 timeout exponent = 0xf, bits 30:15 timeout mantissa = 0xffff, bit 31 timeout enable (nvgpu `pbdma_acquire`; envytools gives the same TIMEOUT_SHIFT 14:11, TIMEOUT 30:15, TIMEOUT_ENABLE 31). So the acquire polls with a short back-off and times out only after the longest possible interval. |
| 0x034 | 0 | Semaphore acquire deadline. |
| 0x038-0x044 | 0 | Semaphore state words A-D (address high/low, payload, execute). |
| 0x048 | GPFIFO GPU virtual address, low 32 bits | GP_BASE. |
| 0x04c | GPFIFO address high bits `\| ilog2(GPFIFO entries) << 16` (entries = byte length / 8, a power of two) | GP_BASE_HI: bits 7:0 address bits 39:32, bits 20:16 log2 of the entry count (nvgpu LIMIT2; envytools calls bits 31:16 ORDER). |
| 0x050 | 0 | GP_FETCH (nvgpu); envytools: unknown. |
| 0x054 | 0x00000002 | nvgpu: PB_FETCH; envytools: IB_ENTRY_LOW. What the value 2 selects is not stated by either source; nouveau's Kepler code does not write this word (section 19). |
| 0x05c, 0x060 | 0 | Push-buffer PUT (low, high). |
| 0x084 | 0x20400000 | PB_HEADER: the initial method-header state. 0x20000000 = header type "increasing methods", 0x00400000 = "first" (nvgpu `pbdma_pb_header_first_true`, `type_inc`); envytools DMA_STATE: mode in bits 31:29. |
| 0x094 | `0x30000000 \| devm` (devm = 0xfff, the subdevice mask) | SUBDEVICE: bits 11:0 subdevice ID mask, bit 28 status active, bit 29 channel DMA enable (nvgpu); envytools names it SLI with MASK, ACTIVE and ENABLE. |
| 0x09c | 0x00000100 | FORMATS: bits 9:8 = 1, push-buffer command format "Fermi" (nvgpu `pbdma_formats_pbdma_fermi1`; envytools FEATURE_ENABLE.CMD_TYPES: 0 old NV50 headers only, 1 new headers only, 2 both). |
| 0x0a4, 0x0a8 | 0x1f1f1f1f | Fermi engine binding per subchannel: four 5-bit fields per word (bits 4:0, 12:8, 20:16, 28:24) for subchannels 0-3 and 4-7; the value is the engine the object on that subchannel belongs to, 0x1f = none yet (envytools; on Kepler these words are reused). |
| 0x0ac | 0x0000001f | Current target engine: 0x1f = none / software (envytools). |
| 0x0b8 | 0xf8000000 | envytools `UNKB8` (GF100 to GF119 only): its reset value is 0xf8000000 and writable mask 0xf800007f, so nouveau writes the reset value. Meaning unknown (section 19). |
| 0x0c0-0x0d8 | 0 | Method cache: address/data pairs (envytools). |
| 0x0e0 | 0 | IB flags (envytools). |
| 0x0f8 | 0x10003080 | Runlist timeslice, copied from PFIFO 0x002310 + engine*4: bits 7:0 timeout = 0x80, bits 15:12 timescale = 3, bit 28 enable (nvgpu `fifo_runlist_timeslice`; envytools `ENG_RAMFC_UNKF8`). The slice length is `timeout << timescale` PTIMER-derived microsecond units, here 128 << 3 = 1024, about 1 ms. |
| 0x0fc | 0x10000010 | Push-buffer timeslice, copied from PFIFO 0x002350 + engine*4: timeout 0x10, timescale 0, enabled (nvgpu `fifo_pb_timeslice`). |
| 0x200 | Page directory: `PD address | aperture` (aperture bits 1:0: 0 VRAM, 2 coherent host (also set bit 2, volatile), 3 non-coherent host), low 32 bits |
| 0x204 | Page directory address, high bits |
| 0x208 | VM limit - 1, low 32 bits |
| 0x20c | VM limit - 1, high bits |
| 0x210 | PGRAPH context: GPU VA of the context buffer `| 4`, low 32 bits (0 = none) |
| 0x214 | PGRAPH context VA, high bits |
| 0x230 + n*0x10 | Copy engine n context pointer (same format, 8 bytes) |
| 0x250 | MSPDEC context pointer |
| 0x260 | MSPPP context pointer |
| 0x270 | MSVLD context pointer |

RAMFC is the save area of the PBDMA: when the scheduler loads a channel, the PBDMA registers at `0x040000 + p*0x2000 +
offset` are loaded from RAMFC at the same offset, and saved back there when it switches away (envytools, nvgpu). Every
word above is therefore a PBDMA register's initial value. Engine context buffers are mapped into the channel's own VM with 4 KiB pages; the pointer holds the
virtual address with bit 2 set.

### 10.4 USERD

Every channel has a 0x1000-byte USERD slot in one buffer of `128 * 0x1000` bytes that is mapped through BAR1 (its BAR1
address goes to 0x002254; the CPU writes GP_PUT through that mapping). Channel c's slot is at offset `c * 0x1000`;
RAMFC words 0x08/0x0c point at it. The
host clears these words when the channel is created:

| Offset | Name | Meaning |
|---|---|---|
| 0x40 | PUT | Push-buffer put pointer (legacy DMA mode). |
| 0x44 | GET | Push-buffer get pointer. |
| 0x48 | REF | Reference counter: the value of the last SET_REFERENCE method (channel method 0x0050) executed; read-only for the CPU (nvgpu `ram_userd_ref`; envytools `dma-pusher.rst`). |
| 0x4c | PUT_HI | High bits of PUT. |
| 0x50 | REF_THRESHOLD | nvgpu: reference-count threshold; envytools marks the word as present on GF100 and later with an unknown function. |
| 0x54 | DMA_CGET | envytools: the push-buffer "current get" used for conditional fetches. |
| 0x58 | TOP_LEVEL_GET low | Address of the last main-level push buffer fetched. |
| 0x5c | TOP_LEVEL_GET high | Bits 7:0 address bits 39:32, bit 31 = valid. |
| 0x60 | GET_HI | High bits of GET. |
| 0x88 | GP_GET | Index of the next GPFIFO entry the PBDMA will read. |
| 0x8c | GP_PUT | Index one past the last valid GPFIFO entry; written by the producer to submit work. |

### 10.5 GPFIFO entries

A GPFIFO entry is 8 bytes:

| Word | Bits | Field |
|---|---|---|
| 0 | 1:0 | Must be 0 for a push-buffer fetch (bit 0 FETCH conditional, bit 1 NO_CONTEXT_SWITCH in NVIDIA's header) |
| 0 | 31:2 | Push buffer GPU VA bits 31:2 |
| 1 | 7:0 | Push buffer GPU VA bits 39:32 |
| 1 | 8 | PRIV (0 user, 1 kernel) |
| 1 | 9 | LEVEL: 0 = main, 1 = subroutine |
| 1 | 30:10 | Length in 32-bit words |
| 1 | 31 | SYNC_WAIT in NVIDIA's header; nouveau and Mesa set this bit as "no prefetch" |

When LENGTH is 0 the entry is a control entry and word 1 bits 7:0 are an opcode (0 NOP, 1 ILLEGAL, 2 GP_CRC, 3 PB_CRC).
nouveau marks the kernel's own pushes as main level and user pushes as subroutines.

Submission: write entries at `GP_PUT`, write the GPFIFO memory barrier (CPU write barrier), then write the new index to
USERD 0x8c. The free space is `GP_GET - GP_PUT - 1` modulo the ring size. nouveau's kernel channel code for class
0x906f does not trust GP_GET in USERD for its own progress tracking: after the entries it pushes, it appends a host
semaphore release (SEMAPHOREA-D, RELEASE with WFI disabled, 16-byte) whose payload is
`(next GPFIFO index << pb_bits) | push-buffer offset`, and reads both positions back from that semaphore word. This is
a software convention, not a hardware requirement.

### 10.6 Push-buffer format

Push buffers contain method headers followed by data words. Header encoding (bits):

| Bits 31:29 | Type | Bits 28:16 | Bits 15:13 | Bits 11:0 |
|---|---|---|---|---|
| 1 | Incrementing: data words go to method, method+4, ... | count | subchannel | method >> 2 |
| 3 | Non-incrementing: all data words go to the same method | count | subchannel | method >> 2 |
| 4 | Immediate: no data word follows; bits 28:16 are the 13-bit data | data | subchannel | method >> 2 |
| 5 | Increment once: the first word goes to method, the rest to method+4 | count | subchannel | method >> 2 |
| 0 | Group 0: bits 17:16 select increment (0) or subdevice-mask operations (1 set, 2 store, 3 use) | | | |
| 7 | End of push-buffer segment | | | |

Mesa writes exactly: `0x20000000 | count << 16 | subc << 13 | mthd >> 2` (incrementing), `0x60000000 | ...`
(non-incrementing), `0x80000000 | data << 16 | subc << 13 | mthd >> 2` (immediate, data < 0x2000), `0xa0000000 | ...`
(increment once). The maximum count is 2047 in Mesa (13 bits allow 8191).

Subchannel conventions used by nouveau and Mesa on Fermi (any assignment works, the object is bound by method 0x0000
SET_OBJECT on the subchannel): 0 = 3D (FERMI_A/B/C), 1 = compute, 2 = M2MF, 3 = 2D, 4 = copy, 7 = software object.

Methods 0x0000-0x00ff are host methods handled by the PBDMA (class 0x906f, see
[NVC0Fermi.MethodsOther.md](NVC0Fermi.MethodsOther.md)): SET_OBJECT, NOP, semaphores (SEMAPHOREA-D at 0x10-0x1c),
NON_STALL_INTERRUPT (0x20), FB_FLUSH (0x24), MEM_OP_A/B (0x28/0x2c, TLB invalidate and L2 operations), SET_REFERENCE
(0x50), YIELD (0x80). Methods from 0x0100 upward go to the engine. SET_OBJECT data: class ID in bits 15:0, engine ID in
bits 20:16 (0x1f = software).

### 10.7 PBDMA

Per PBDMA p at `0x040000 + p*0x2000`:

| Offset | Description |
|---|---|
| 0x0c0 | Faulting method: bits 13:2 method address, bits 18:16 subchannel. Write 0x80600008 after handling to clear the stalled method. |
| 0x0c4 | Faulting method data. |
| 0x108 | Interrupt status (write 1 to clear). |
| 0x10c | Interrupt enable (init 0xfffffeff). |
| 0x120 | Channel ID of the PBDMA's current channel (bits 6:0). |
| 0x13c | Control; init clears bits 28 and 8. |

Interrupt bits (`0x040108 & 0x04010c`): 0x00200000 ILLEGAL_MTHD, 0x00800000 EMPTY_SUBC (a method to a subchannel with
no object: the host may treat it as a software method, see 10.9). Other bits are errors; those in `0xc67fe000` are fatal
to the channel (the driver should kill it). Handling: read 0x0c0/0x0c4/0x120, process, write `0x0c0 = 0x80600008`,
write the status bits back to 0x108.

### 10.8 Runlist, scheduling, preemption

- Runlist entry: 8 bytes, `word0 = channel ID`, `word1 = 0x00000004`.
- The runlist is double-buffered: build the new list in the inactive half of a buffer sized for `2 * 128` entries (each
  half aligned to 4 KiB), then commit: `0x002270 = target << 28 | address >> 12` (target 0 VRAM, 3 non-coherent system
  memory), `0x002274 = 0x01f00000 | entry_count`. Wait (10 s) until `0x00227c` bit 20 clears.
- Channel enable/bind: `0x003000 + c*8 = 0xc0000000 | instance >> 12` (bind), `0x003004 + c*8 = 0x001f0001` (enable).
  Disable: `mask(0x003004 + c*8, 1, 0)`; unbind: `0x003000 + c*8 = 0`.
- Preempt a channel: `0x002634 = c`; wait until `0x002634` bit 20 clears.
- Block/unblock engines in the scheduler: `mask(0x002630, engine_mask, engine_mask)` / `mask(0x002630, engine_mask, 0)`.
- Engine status `0x002640 + e*4`: bit 28 busy, bit 20 context save in progress, bit 14 and bit 12 context switch
  pending (load/save of the next/previous channel; nouveau calls them unk0/unk1), bits 6:0 current channel.
- Fault clear: read 0x00262c and write the value back.

### 10.9 Software methods and the software object

Methods that reach the host (PBDMA EMPTY_SUBC on a subchannel bound to the software class, class ID
`NVIF_CLASS_SW_GF100`) are executed by the driver. nouveau's Fermi software object implements:

| Method | Action |
|---|---|
| 0x0400 | Vblank semaphore address, bits 39:32. |
| 0x0404 | Vblank semaphore address, bits 31:0. |
| 0x0408 | Vblank semaphore release value. |
| 0x040c | Arm: on the next vblank of head `data`, release the semaphore: `0x001718 = 0x80000000 | channel instance >> 12`, flush BAR, `0x06000c = address high`, `0x060010 = address low`, `0x060014 = value`. |
| 0x0600 | `0x419e00 = data` (MP performance-monitor control). |
| 0x0644 | If `data & ~0x001ffffe == 0`: `0x419e44 = data` (MP warp error trap enables). |
| 0x06ac | `0x419eac = data`. |

PGRAPH also traps method 0x1528 on 3D and compute classes (ILLEGAL_MTHD interrupt, section 14.4): set shader exceptions,
`0x419e44 = 0x419e4c = data ? 0xffffffff : 0`.

### 10.10 Fences and synchronisation

The host semaphore methods implement fences (nouveau's Fermi fence code):

- Release (signal): SEMAPHOREA = address bits 39:32, SEMAPHOREB = address bits 31:0 (4-byte aligned), SEMAPHOREC =
  payload, SEMAPHORED = `OPERATION_RELEASE (2) | RELEASE_WFI_EN (bit 20 = 0) | RELEASE_SIZE_16BYTE (bit 24 = 0)`; then
  NON_STALL_INTERRUPT = 0 to wake the CPU. A 16-byte release writes the payload and a timestamp.
- Acquire (wait): same address/payload, SEMAPHORED = `OPERATION_ACQ_GEQ (4) | ACQUIRE_SWITCH_ENABLED (bit 12)` (the
  channel yields while waiting).
- Other operations: ACQUIRE (1, equal), ACQ_AND (8).
- Graphics-side semaphores and queries use the 3D class's SET_REPORT_SEMAPHORE methods
  ([NVC0Fermi.Methods3D.md](NVC0Fermi.Methods3D.md)).

### 10.11 Error recovery

On a fatal channel error (PBDMA fatal bits, MMU fault, engine error):

1. Block the runlist (0x002630 with the engines involved).
2. Disable the channel (`mask(0x003004 + c*8, 1, 0)`), preempt it (`0x002634 = c`) and remove it from the runlist.
3. Reset the engines the channel was using (PMC 0x000200 bit toggle and the engine's own init).
4. Commit the new runlist, clear the fault (read/write back 0x00262c), unblock (0x002630), wait for the runlist update.

Context-switch timeout (SCHED_ERROR code 0x0a): find engines whose status shows busy with bit 14 or bit 12 set; for
each, force an MMU fault on it: disable SCHED interrupts (`mask(0x002140, 0x100, 0)`), `0x002100 = 0x100`,
`0x002a30 + e*4 = 0x00000100 | fault_engine_id`. When the resulting MMU fault arrives, `0x002a30 + e*4` bit 8 is set:
clear it, re-enable SCHED interrupts (`mask(0x002140, 0x100, 0x100)`) and reset the engine as above.

MMU faults on BAR1 reset BAR1 (rewrite 0x001704), on BAR3/instance memory reset BAR2 (rewrite 0x001714), on PEEPHOLE
touch 0x001718 (read and write back).

## 11. Rendering and compute state

### 11.1 Classes and objects

PGRAPH executes the 3D (FERMI_A/B/C), compute (FERMI_COMPUTE_A/B), 2D (FERMI_TWOD_A) and M2MF
(FERMI_MEMORY_TO_MEMORY_FORMAT_A) classes; the copy engines execute FERMI_DMA. An object is created by binding its class
to a subchannel with method 0x0000 (SET_OBJECT); there is no object storage in instance memory on Fermi. All state of
all PGRAPH classes of a channel lives in the channel's PGRAPH context image. The method lists, with fields, are in
[NVC0Fermi.Methods3D.md](NVC0Fermi.Methods3D.md) and [NVC0Fermi.MethodsOther.md](NVC0Fermi.MethodsOther.md); the
default value of every method is in [NVC0Fermi.ContextMethods.md](NVC0Fermi.ContextMethods.md) (mthd tables).

FERMI_B adds 2 methods and changes 1 compared with FERMI_A; FERMI_C adds 12 and changes 5; FERMI_COMPUTE_B adds 1 and
changes 6 compared with FERMI_COMPUTE_A (see the companion files for the list).

### 11.2 Channel context

For every channel that uses PGRAPH the host creates:

1. The context image: `context_size` bytes (from 0x409804 after the firmware started, section 8.2), filled with a copy of
   the golden image (11.3), mapped in the channel's VM; RAMFC 0x210/0x214 = its VA | 4.
2. Three buffers shared by all channels (allocated once, mapped into every channel's VM with 4 KiB pages):

| Buffer | Size | Alignment | Mapping |
|---|---|---|---|
| Page pool | 0x8000 | 0x100 | privileged |
| Bundle circular buffer | 0x1800 | 0x100 | privileged |
| Attribute circular buffer | `0x20 * (attrib_nr_max + alpha_nr_max) * tpc_total` | 0x1000 | not privileged |

3. An MMIO ("patch") list: a 0x1000-byte buffer (0x100 aligned) mapped privileged, holding `(register, value)` pairs
   that the context-switch firmware writes on the first load of the channel. With the built-in firmware, word 0x00 of
   the context image = number of pairs and word 0x04 = list VA >> 8. With NVIDIA's firmware: 0x10 = number of pairs,
   0x14/0x18 = list VA low/high, 0x1c = 1, 0x20 = 0, 0x28 = 0, 0x2c = 0, 0xf4 = 0, 0xf8 = 0. The list contains:

   - Page pool: `0x40800c = VA >> 8`, `0x408010 = 0x80000000`, `0x419004 = VA >> 8`, `0x419008 = 0`.
   - Bundle buffer: `0x408004 = VA >> 8`, `0x408008 = 0x80000000 | size >> 8`, `0x418808 = VA >> 8`,
     `0x41880c = 0x80000000 | size >> 8`.
   - Attribute buffer: `0x418810 = 0x80000000 | VA >> 12`, `0x419848 = 0x10000000 | VA >> 12`.
   - Attribute partitioning (`attrib_nr = 0x218`, `attrib_nr_max = 0x324` on all Fermi chips):
     - GF100, GF104, GF106, GF110, GF114, GF116: `0x405830 = attrib_nr << 16`; for each TPC in GPC-major order,
       `TPC_UNIT(g, t, 0x520) = attrib_nr << 16 | bo`, `bo` starting at 0 and growing by `attrib_nr_max` per TPC.
     - GF108 and GF119 (`alpha_nr = 0x218`, `alpha_nr_max = 0x324`): `0x405830 = attrib_nr << 16 | alpha_nr`,
       `0x4064c4 = (alpha_nr / 4) << 16 | 0xffff`; for each TPC: `TPC_UNIT(g, t, 0x520) = 1 << 28 | attrib_nr << 16 |
       bo` (bo as above), `TPC_UNIT(g, t, 0x544) = alpha_nr << 16 | ao`, `ao` starting at `attrib_nr_max * tpc_total`
       and growing by `alpha_nr_max` per TPC.
     - GF117 (`alpha_nr = 0x324`, `alpha_nr_max = 0x7ff`): the same two global writes; then per GPC g and present PPC p
       with `n` TPCs: `PPC_UNIT(g, p, 0xc0) = 1 << 28 | (attrib_nr * n) << 16 | bo`, `bo += attrib_nr_max * n`;
       `PPC_UNIT(g, p, 0xe4) = (alpha_nr * n) << 16 | ao`, `ao += alpha_nr_max * n`.

### 11.3 Golden context generation

The golden context is a context image captured from the hardware after all default state has been written. It is made
once, with the first channel that uses PGRAPH, and copied into every new channel's image.

1. `0x404170 = 0x12` (front end power: force on); wait (2 s) until bit 4 clears.
2. FECS reset (section 8.3).
3. `0x404170 = 0x10` (power mode auto); wait until bit 4 clears.
4. `0x40802c = 1` (initialise the SCC RAM).
5. Allocate `0x80000 + context_size` bytes, map them in the channel's VM; RAMFC 0x210 = `(VA + 0x80000) | 4`, 0x214 =
   high bits (the first 0x80000 bytes are a dummy area for the global buffers).
6. Make the channel current: built-in firmware: `0x409840 = 0x80000000`, `0x409500 = 0x80000000 | instance >> 12`,
   `0x409504 = 1`, wait for 0x409800 bit 31. NVIDIA firmware: BIND_POINTER with the same value, then write the header
   words 0x1c = 1, 0x20 = 0, 0x28 = 0, 0x2c = 0 of the image.
7. Main sequence (the patch writes of 11.2 go straight to the registers at this point):
   1. `0x000260 = 0`.
   2. Write the register lists `hub`, `gpc_0`, `zcull`, `gpc_1`, `tpc`, `ppc` of
      [NVC0Fermi.GoldenContext.md](NVC0Fermi.GoldenContext.md).
   3. Wait for PGRAPH idle. Save `0x404154` and write 0 to it (idle timeout off).
   4. Page pool, bundle buffer, attribute buffer and attribute partitioning writes (11.2).
   5. Chip extras (`unkn`): GF108/GF119: set bits `0x418c6c |= 1`, `0x41980c |= 0x10`, `0x419814 |= 4`,
      `0x4064c0 |= 0x80000000`, `0x405800 |= 0x08000000`, `0x419c00 |= 8`. GF117: the same but `0x41be08 |= 4` instead
      of `0x419814`. Others: nothing.
   6. Floor-sweeping (11.4).
   7. Wait for idle; upload the chip's icmd list (bundles) through the bundle port, see below.
   8. Restore `0x404154`.
   9. Execute the chip's mthd lists (class default state), see below.
   10. `0x000260 = 1`; `mask(0x419cb8, 0x00007c00, 0)`; wait for idle.
8. Save: built-in firmware: `mask(0x409b04, 0x80000000, 0)` (no next channel), `0x409000 = 0x100` (fake a channel
   switch interrupt to FECS), wait (2 s) until 0x409b00 bit 31 clears. NVIDIA firmware: WFI_GOLDEN_SAVE, then
   `mask(0x409b00, 0x80000000, 0)`.
9. Copy `context_size` bytes from offset 0x80000 of the buffer: this is the golden image. Clear RAMFC 0x210/0x214.

**ICMD (bundle) upload**: `0x400208 = 0x80000000`; for every list row (bundle address `a`, count, step, value `v`): if
`v` differs from the last value written (or it is the first row) write `0x400204 = v` (and `0x40020c = v >> 32` for
64-bit lists); then for each of the `count` addresses write `0x400200 = address`, wait for idle if `(address & 0xffff)
== 0xe100`, and wait (2 s) until `0x400700` bit 2 clears. Finish with `0x400208 = 0`.

**Method upload**: for every list row of class `c`: write `0x40448c = value` when it changed, then for each address
`0x404488 = 0x80000000 | c | (method << 14)` (the method byte address shifted left by 14, that is the method index in
bits 29:16).

**Wait for idle** (2 s): read 0x400700 (refreshes the engine status), then PGRAPH is idle if PMC 0x000200 bit 12 is 0
(disabled), or if `0x40060c` bit 0 is 0 (not busy) and PFIFO's engine status for PGRAPH (0x002640) shows no context
switch in progress (bits 14 and 12 clear while busy).

### 11.4 Floor-sweeping (GPC/TPC configuration)

All values depend on `gpc_nr`, `tpc_nr[g]`, `tpc_total`, `tpc_max = max(tpc_nr)`.

**SM numbering** (once): walk `t = 0 .. tpc_max-1`, and inside it `g = 0 .. gpc_nr-1`; every `(g, t)` with
`t < tpc_nr[g]` gets the next SM number. For each SM s at (g, t): `TPC_UNIT(g, t, 0x698) = s`,
`TPC_UNIT(g, t, 0x4e8) = s`, `GPC_UNIT(g, 0x0c10 + t*4) = s`, `TPC_UNIT(g, t, 0x088) = s`, and
`GPC_UNIT(g, 0x0c08) = tpc_nr[g]`, `GPC_UNIT(g, 0x0c8c) = tpc_nr[g]`.

**TPCs per GPC**: pack `tpc_nr[g]` as 4-bit fields, eight GPCs per word, into `0x405870 + i*4` (data stream) and
`0x406028 + i*4` (primitive distributor), `i = 0..3`.

**SM-to-GPC table**: `gpcmax = rd32(0x022430)`, `tpcmax = rd32(0x022434) * gpcmax`; for `i < ceil(tpcmax / 4)`:
`0x4060a8 + i*4` = four bytes, byte j = GPC of SM `4i + j`, or 0x1f when that SM does not exist.

**Screen tile row offset**: by `tpc_total`: 15 -> 6, 14 -> 5, 13 -> 2, 11 -> 7, 10 -> 6, 7 -> 1, 5 -> 1, 3 -> 2,
2 -> 1, 1 -> 1; otherwise the smallest prime of {3, 5, 7, ..., 61} that does not divide `tpc_total` (3 if none).

**Tile-to-GPC map** (`tile[0..31]`, unused entries 0xff):

1. Sort the GPC indices by `tpc_nr` descending (stable bubble sort) into `map[]`.
2. `mul = (gpc_nr * tpc_max) odd ? 2 : 1`; `denom = gpc_nr * tpc_max * mul`.
3. For each sorted position i: `frac[i] = tpc_nr[map[i]] * gpc_nr * mul`, `err[i] = i * tpc_max * mul - denom / 2`,
   `run[i] = frac[i] + err[i]`.
4. Until `tpc_total` tiles are assigned, loop over i: if `2 * run[i] >= denom`, assign the next tile to GPC `map[i]` and
   `run[i] += frac[i] - denom`; otherwise `run[i] += frac[i]`.

**ROP/tile mapping**:

1. `data[i / 6] |= (tile[i] & 7) << ((i % 6) * 5)` for `i = 0..31` (6 words).
2. `ntpcv = tpc_total`, `shift = 0`; while bit 4 of `ntpcv` is clear: `ntpcv <<= 1`, `shift++`.
3. `data2[0] = ntpcv << 16 | shift << 21 | ((1 << 5) % ntpcv) << 24`;
   `data2[1] = OR over i = 1..6 of ((1 << (i + 5)) % ntpcv) << ((i - 1) * 5)`.
4. Write: `0x418bb8 = tpc_total << 8 | row_offset`; `0x418b08 + i*4 = data[i]`; `0x419bd0 = tpc_total << 8 |
   row_offset | data2[0]`; `0x419be4 = data2[1]`; `0x419b00 + i*4 = data[i]`; `0x4078bc = tpc_total << 8 | row_offset`;
   `0x40780c + i*4 = data[i]`. GF117 uses 0x41bfd0, 0x41bfe4 and 0x41bf00 in place of 0x419bd0, 0x419be4 and 0x419b00.

**Alpha/beta tables**: for each of 32 entries i, `target = map[tpc_total][i]` from the table below. Hand out `target`
"alpha" TPCs round-robin over the GPCs (one per GPC per pass, skipping full GPCs); `abits[g]` is the count for GPC g.
`amask |= ((1 << abits[g]) - 1) << (g * 8)`, `bmask |= ((1 << (tpc_nr[g] - abits[g])) - 1) << abits[g] << (g * 8)`.
Write `0x406800 + i*0x20 = amask`, `0x406c00 + i*0x20 = bmask`. If the table has no row for `tpc_total` (3, 5, 6, 9,
10, 12, 13), nouveau uses `max(tpc_total * i / 32, 1)`. No other source has these tables: envytools does not describe
0x406800/0x406c00, nvgpu (Kepler and later) declares a hook for these tables but no chip in its tree implements it, and NVIDIA's open
kernel modules do not cover Fermi. The fallback is nouveau's guess (section 19).

| tpc_total | Alpha target for entries 0..31 (value x count) |
|---|---|
| 1, 2 | 1 x 32 |
| 4 | 1 x 8, 2 x 16, 3 x 8 |
| 7 | 1 x 4, 2 x 6, 3 x 6, 4 x 6, 5 x 6, 6 x 4 |
| 8 | 1 x 3, 2 x 5, 3 x 5, 4 x 6, 5 x 5, 6 x 5, 7 x 3 |
| 11 | 1 x 2, 2 x 4, 3 x 3, 4 x 4, 5 x 3, 6 x 3, 7 x 4, 8 x 3, 9 x 4, 10 x 2 |
| 14 | 1 x 2, 2 x 2, 3 x 3, 4 x 3, 5 x 2, 6 x 3, 7 x 2, 8 x 3, 9 x 2, 10 x 3, 11 x 3, 12 x 2, 13 x 2 |
| 15 | 1 x 2, 2 x 2, 3 x 2, 4 x 3, 5 x 2, 6 x 3, 7 x 2, 8 x 2, 9 x 3, 10 x 2, 11 x 3, 12 x 2, 13 x 2, 14 x 2 |
| 16 | 1 x 2, 2 x 2, 3 x 2, 4 x 2, 5 x 2, 6 x 3, 7 x 2, 8 x 2, 9 x 2, 10 x 3, 11 x 2, 12 x 2, 13 x 2, 14 x 2, 15 x 2 |

**L2 eviction**: if `0x121c74 == 1`, `mask(0x17e91c, 0x001f0000, 0x00090000)`.

**GF117 distribution skip table**: `0x4064d0 + i*4 = 0` for `i = 0..7`.

**Zcull** (at init, section 7.6):

1. `magic = ceil(0x800000 / tpc_total)`.
2. Bank map: for tiles `i = 0 .. tpc_total-1` in groups of 8, each tile gets a 4-bit field holding how many earlier tiles
   went to the same GPC (`bank[tile[i]]++`); write the group word to `GPC_BCAST(0x0980 + (i / 8) * 4)` for every group up
   to `align(tpc_total, 32)`.
3. Per GPC g: `GPC_UNIT(g, 0x0914) = row_offset << 8 | tpc_nr[g]`, `GPC_UNIT(g, 0x0910) = 0x00040000 | tpc_total`,
   `GPC_UNIT(g, 0x0918) = magic`.
4. `GPC_BCAST(0x1bd4) = magic` (GF117: `GPC_BCAST(0x3fd4)`).

### 11.5 Shader programs and the 3D pipeline

Programs are Fermi ISA binaries ([ShaderIsa.md](ShaderIsa.md)) with a 0x50-byte shader program header in front, stored
in one code segment: CODE_ADDRESS_HIGH/LOW (3D 0x1608/0x160c, compute similar) point at it and each stage's
SET_PIPELINE_PROGRAM offset is relative to it. Mesa leaves the last 0x800 bytes of its code segment unused: its
comment (`nvc0_screen.c`) says that NVIDIA advised a 2 KiB over-allocation at the end of shader storage to avoid
instruction-prefetch faults. On Fermi each program's start (SP_START_ID) must also be 0x40-byte aligned (`nvc0_program.c`).

Mesa's 3D screen setup on Fermi (useful as a known-good initial state; method names from
[NVC0Fermi.Methods3D.md](NVC0Fermi.Methods3D.md)):

1. Bind the objects: subchannel 0 = 3D, 1 = compute, 2 = M2MF, 3 = 2D, 7 = software object.
2. 2D: SET_OBJECT; 0x0884 (SINGLE_GPC) = 0; OPERATION = SRCCOPY; CLIP_ENABLE = 0; COLOR_KEY_ENABLE = 0;
   SET_PIXELS_FROM_MEMORY_CORRAL_SIZE = 0x3f; SAFE_OVERLAP = 1; COND_MODE = always; notify address.
3. 3D: COND_MODE = always; WATCHDOG_TIMER = 0x17 (kills a shader after about one second); ZETA/RT compression enable
   (when the kernel supports compression); RT_CONTROL = 1; CSAA off;
   multisample off; MULTISAMPLE_MODE = 1x; LINE_WIDTH_SEPARATE = 1; PRIM_RESTART_WITH_DRAW_ARRAYS = 1;
   BLEND_SEPARATE_ALPHA = 1; BLEND_ENABLE_COMMON = 0; SHADE_MODEL = smooth; TEX_MISC = 0; CALL_LIMIT_LOG = 8;
   ZCULL_STATCTRS_ENABLE = 1; FERMI_B and FERMI_C only (not FERMI_A): CACHE_SPLIT = 48K shared / 16K L1.
4. Undocumented 3D methods with the values Mesa writes on every Fermi class: 0x10cc = 0xff, 0x10e0/0x10e4 = 0xff,
   0x10ec/0x10f0 = 0xff, 0x074c = 0x3f, 0x16a8 = 0x00030003, 0x1794 = 0x00020002, 0x12ac = 0, 0x0218 = 0x10,
   0x10fc = 0x10, 0x1290 = 0x10, 0x12d8/0x12dc = 0x10, 0x1140 = 0x10, 0x1610 = 0xe, VERTEX_ID_GEN_MODE = draw-arrays
   add start, 0x030c = 0, 0x0300 = 3, 0x02d0 = 0x3fffff, 0x0fdc = 1, 0x19c0 = 1, 0x075c = 3.
5. Code segment (CODE_ADDRESS); constant buffer for driver data (CB_SIZE/CB_ADDRESS, CB_POS/CB_DATA); vertex runout
   address; TEMP_ADDRESS_HIGH/LOW/SIZE for local memory: size = `align((lpos + lneg) * 32 + cstack, ...)`: per-warp
   bytes `(128*16)*32 + 0x200` times 48 warps per SM (64 on Kepler), aligned to 0x8000, times the SM count, aligned to
   128 KiB; WARP_TEMP_ALLOC = 0; LOCAL_BASE = 0xff000000 (the local-memory window in the shader's address space).
6. VERTEX_QUARANTINE_ADDRESS (poly cache, 1 MiB, 128 KiB aligned) with size code 3.
7. TIC and TSC pools: TIC_ADDRESS = pool, limit 2047 (2048 entries of 32 bytes); TSC_ADDRESS = pool + 64 KiB, limit
   2047.
8. SCREEN_Y_CONTROL = 0, WINDOW_OFFSET = 0, ZCULL_REGION = 0x3f (zcull off), clip rectangles off, VIEWPORT_TRANSFORM_EN
   = 1, depth range 0..1 per viewport, scissors enabled with 0..16384.
9. Macros (11.7) uploaded; RASTERIZE_ENABLE = 1; RT_SEPARATE_FRAG_DATA = 1; MACRO_GP_SELECT = 0x40; LAYER = 0;
   MACRO_TEP_SELECT = 0x30; PATCH_VERTICES = 3; SP_SELECT(2) = 0x20; SP_SELECT(0) = 0; POINT_COORD_REPLACE = 0;
   POINT_RASTER_RULES = OGL; EDGEFLAG = 1; LINKED_TSC = 0.

Mesa reads the SM count for the local-memory computation from the kernel (GRAPH_UNITS, section 17).

### 11.6 Textures and samplers

Texture headers (TIC entries, 32 bytes) and samplers (TSC entries, 32 bytes) live in two pools in memory, set with
TIC_ADDRESS_HIGH/LOW/LIMIT and TSC_ADDRESS_HIGH/LOW/LIMIT; shaders and the BIND_TEXTURE/BIND_SAMPLER methods use
indices into them. LINKED_TSC = 1 makes the sampler index equal to the texture index. After writing entries into the
pools (by CPU or by M2MF/copy), invalidate the texture caches with the TEX_CACHE_CTL / TIC/TSC flush methods. Word
layouts with all field values: [NVC0Fermi.TextureHeaders.md](NVC0Fermi.TextureHeaders.md).

### 11.7 Macro engine (MME)

FERMI_A/B/C contain a macro engine that runs small programs ("macros") on the method stream. A call to macro j is
method `0x3800 + j*8` (CALL_MME_MACRO, first parameter); further parameters are sent to `0x3804 + j*8` (CALL_MME_DATA).

Upload: LOAD_MME_INSTRUCTION_RAM_POINTER (0x0114) = start word, then the instruction words to
LOAD_MME_INSTRUCTION_RAM (0x0118); LOAD_MME_START_ADDRESS_RAM_POINTER (0x011c) = macro index j,
LOAD_MME_START_ADDRESS_RAM (0x0120) = start word of macro j. The instruction RAM holds 0x800 32-bit words: envytools
(`rnndb/graph/gf100_pgraph/pgraph.xml`, MACRO unit at 0x404400; `envydis/macro.c`) gives the code space as 0x800 words
saved with the PGRAPH context, and the trap PC field is 11 bits wide (0x404494 bits 10:0). Mesa uses the same limit. The shadow scratch registers
(SET_MME_SHADOW_SCRATCH, 0x3400 + i*4; Mesa's macro simulator models 128) can be read by macros through the STATE operation.

Instruction format (32 bits):

| Bits | Field |
|---|---|
| 3:0 | Operation: 0 ALU_REG, 1 ADD_IMM, 2 MERGE, 3 BFE_LSL_IMM, 4 BFE_LSL_REG, 5 STATE, 6 (unknown), 7 BRANCH |
| 6:4 | Assignment (not for BRANCH), see below; for BRANCH bit 4 = branch if not zero, bit 5 = no delay slot |
| 7 | End: execution stops after the next instruction (the delay slot) |
| 10:8 | Destination register (R0-R7; R0 reads 0 and ignores writes) |
| 13:11 | Source register A |
| 16:14 | Source register B (ALU_REG, MERGE, BFE) |
| 21:17 | ALU op (ALU_REG); source bit (MERGE/BFE) |
| 26:22 | Bit-field size (MERGE/BFE) |
| 31:27 | Destination bit (MERGE/BFE) |
| 31:14 | 18-bit signed immediate (ADD_IMM, STATE, BRANCH) |

ALU ops: 0 ADD, 1 ADDC (add with carry), 2 SUB, 3 SUBB (subtract with borrow), 8 XOR, 9 OR, 10 AND, 11 AND_NOT
(`A & ~B`), 12 NAND; others reserved.

Operations: ALU_REG `A op B`; ADD_IMM `A + imm`; MERGE `(A & ~(mask << dst)) | (((B >> src) & mask) << dst)` with
`mask = (1 << size) - 1`; BFE_LSL_IMM = `((B >> A) & mask) << dst_bit` (extract position from register A, shift
from the instruction's destination-bit field); BFE_LSL_REG = `((B >> src_bit) & mask) << A` (extract position from
the instruction, shift from register A); both give 0 when the register-supplied amount is above 31 (Mesa's simulator).
envytools' disassembler, which was built by running macros on hardware, decodes operations 3 and 4 with the same operand
roles (`extrshl`), so the two sources agree. STATE reads the method shadow value at
`(A + imm) * 4`; BRANCH jumps to `pc + imm` if `A == 0` (or `!= 0` with bit 4), executing the next instruction first
unless bit 5 is set.

Assignments (what happens to the result `r`):

| Value | Name | Effect |
|---|---|---|
| 0 | LOAD | dst = next parameter (r discarded) |
| 1 | MOVE | dst = r |
| 2 | MOVE_SET_MADDR | dst = r; method address = r |
| 3 | LOAD_EMIT | dst = next parameter; emit r |
| 4 | MOVE_EMIT | dst = r; emit r |
| 5 | LOAD_SET_MADDR | method address = r; dst = next parameter (envytools: "use result as maddr, then fetch param"). Mesa's simulator sets dst = r instead; the sources disagree and mainline Mesa follows its simulator (section 19, hardware test list) |
| 6 | MOVE_SET_MADDR_LOAD_EMIT | dst = r; method address = r; emit next parameter |
| 7 | MOVE_SET_MADDR_LOAD_EMIT_HIGH | dst = r; method address = r; emit `(r >> 12) & 0x3f` |

The method address register holds `(r & 0xfff) << 2` as the method and the increment (in methods) from the bits above:
Mesa's simulator takes 4 bits (`(r >> 12) & 0xf`), envytools 6 bits (bits 17:12, matching the 6-bit value that assignment
7 emits). Each emit sends the value to the current method and then advances it by the increment. At macro start R1
holds the first parameter.

Further hardware behaviour recorded by envytools (`envydis/macro.c`):

- Operation 5 (STATE) is a method read of method `(A + imm) << 2`; operation 6 is unknown.
- Branch bit 5 ("annul"): the delay-slot instruction is skipped if the branch is taken. The end bit (7) also has a delay
  slot; on a branch it ends the macro only if the branch is not taken. A branch in a delay slot is an error (trap
  DOUBLE_BRANCH).
- A parameter left unread at the end of the macro, or a method other than 0x3804 + j*8 arriving while the macro waits for
  a parameter, raises the MACRO trap (TOO_MANY_PARAMS / TOO_FEW_PARAMS, section 14.4).
- Registers (base 0x404400): R0-R7 at 0x404400 + i*4, current opcode 0x404420, PC 0x404424, next PC 0x404428, state
  0x40442c (bit 0 carry, bit 8 running, bit 9 opcode pending), entry position 0x404460, code position 0x404464, watchdog
  0x404468, instruction count 0x40446c, method-shadow access 0x404488 (bits 15:0 class, bits 27:16 method >> 2, bit 30
  read trigger, bit 31 write trigger) with data at 0x40448c, trap status 0x404490 (bits 0-4 as in section 14.4, bit 29
  BLOCK, bit 30 CLEAR, bit 31 ENABLE), trap location 0x404494 (bits 10:0 PC, bit 28 valid), status 0x4044a0.

### 11.8 Zero-bandwidth clears (ZBC)

The L2 and PGRAPH keep a table of 16 clear colors and 16 clear depths (index 0 reserved); a compressed surface whose
tiles are cleared to a table value needs no memory traffic.

- Color entry i: `0x405804..0x405810 = ds[0..3]` (data-stream values), `0x405814 = format`, `0x405820 = i`,
  `0x405824 = 4`; L2 side: `mask(0x17ea44, 0xf, i)`, `0x17ea48..0x17ea54 = l2[0..3]`.
- Depth entry i: `0x405818 = ds`, `0x40581c = format`, `0x405820 = i`, `0x405824 = 5`; L2 side: `mask(0x17ea44, 0xf, i)`,
  `0x17ea58 = l2`.
- Defaults written at init (indices 1..): color format 1 (ZERO) with all zero; format 2 (UNORM_ONE) with
  `ds = 1.0f x 4`, `l2 = 0xffffffff x 4`; format 4 (RF32_GF32_BF32_AF32) all 0.0; format 4 all 1.0f. Depth format 1
  (FP32) 0.0 and 1.0 (0x3f800000).
- Valid color formats (FERMI_A ZBC interface): 0x01 ZERO, 0x02 UNORM_ONE, 0x04 RF32_GF32_BF32_AF32, 0x08
  R16_G16_B16_A16, 0x0c RN16_GN16_BN16_AN16, 0x10 RS16_GS16_BS16_AS16, 0x14 RU16_GU16_BU16_AU16, 0x16
  RF16_GF16_BF16_AF16, 0x18 A8R8G8B8, 0x1c A8RL8GL8BL8, 0x20 A2B10G10R10, 0x24 AU2BU10GU10RU10, 0x28 A8B8G8R8,
  0x2c A8BL8GL8RL8, 0x30 AN8BN8GN8RN8, 0x34 AS8BS8GS8RS8, 0x38 AU8BU8GU8RU8, 0x3c A2R10G10B10, 0x40 BF10GF11RF11.
  Depth: 0x01 FP32.

### 11.9 Compute

FERMI_COMPUTE_A/B launch grids directly through methods (no queue meta-data structure on Fermi): grid and block
dimensions, shared memory size, the program offset in the code segment, constant buffers, then LAUNCH
([NVC0Fermi.MethodsOther.md](NVC0Fermi.MethodsOther.md)). The compute class shares the code segment, TIC/TSC pools and
local memory window with 3D (each class has its own address methods).

## 12. Display

Fermi uses the EVO display engine, described in [DisplayEvo.md](DisplayEvo.md); only the Fermi split is given here.

| Chips | Display generation | Root class | Core | Base | Overlay | Overlay immediate | Cursor |
|---|---|---|---|---|---|---|---|
| GF100, GF104, GF106, GF108, GF110, GF114, GF116 | GT215 style (as on [NV50Tesla.md](NV50Tesla.md)) | 0x8570 GT214_DISP | 0x857d | 0x857c | 0x857e | 0x857b | 0x857a |
| GF117, GF119 | GF119 style (registers at 0x610000-0x61ffff re-arranged, per-head blocks at 0x616000 + head*0x800) | 0x9070 GF110_DISP | 0x907d | 0x907c | 0x907e | 0x907b | 0x907a |

- The display interrupt is PMC bit 26 (section 14.1).
- nouveau creates the display engine on every chip in the table of section 1.4, GF117 included, and then sizes it from
  the hardware: on GT215-style display the head mask is fixed at 2 heads (`nv50_head_cnt`) and the DAC, SOR and PIOR
  masks come from `0x610184` (bits 22:20 DACs, bits 27:24 SORs as read by the G94 code GT215-style display uses, bits 30:28
  PIORs); on GF119-style display `0x612004` gives the
  head mask (bits 3:0), the DAC mask (bits 7:4) and the SOR mask (bits 15:8), and `0x022448` the head count. Before
  that, the engine fuse `0x022500` bit 0 (section 7.2) removes the display engine altogether when set
  (`devinit/gf100.c`). A die or board without display is therefore recognised by that fuse, or by empty masks.
  envytools (`docs/hw/gpu.rst`) lists GF117 with no heads; which of these reads tell that on a GF117 board is a hardware
  question (section 19).
- The vblank semaphore of the software class (section 10.9) depends on the display's vblank interrupt.
- Mode setting, the EVO push-buffer channels, SOR/DAC/PIOR output routing, HDMI/DP link training and the I2C/AUX
  channels used for EDID are covered in [DisplayEvo.md](DisplayEvo.md) and [VideoBios.md](VideoBios.md) (DCB, scripts).
- MEMX reclocking (section 15.5) waits for vblank of the head with the largest resolution, using `0x610050` (heads
  active), `0x610b40 + head*0x540` (size) on GT215-style display (GF117/GF119 use different registers; see
  [DisplayEvo.md](DisplayEvo.md)).

## 13. Video and other engines

### 13.1 Copy engines

CE0 (0x104000) and CE1 (0x105000; absent on GF106, GF108, GF116, GF117, GF119) are Falcons running a nouveau-built
firmware (section 8.5). They take commands through PFIFO on their own runlist IDs (4 and 5) and PBDMAs. CE0 exposes
class FERMI_DMA (0x90b5), CE1 FERMI_DECOMPRESS (0x90b8); both run the same firmware image and therefore the same
method interface. The engine context pointer goes into RAMFC 0x230 (CE0) or 0x240 (CE1). MMU fault engine IDs: 0x15
(CE0), 0x16 (CE1). Reset bits in PMC 0x000200: 6 (CE0, mask 0x40), 7 (CE1, mask 0x80). Interrupts: PMC bits 5 (CE0,
mask 0x20) and 6 (CE1, mask 0x40); the Falcon interrupt decoding is in section 14.2.

**Important: two different method layouts exist for class 0x90b5.** The NVIDIA class header (`cl90b5.h`, listed in
[NVC0Fermi.MethodsOther.md](NVC0Fermi.MethodsOther.md): OFFSET_IN_UPPER at 0x400, LAUNCH_DMA at 0x300, ...) describes
the interface of NVIDIA's own copy-engine firmware, which the sources do not contain. nouveau loads its own firmware
(`engine/ce/fuc/com.fuc`, built for Fermi as `gf100.fuc3`), and that firmware decodes a different, smaller method set.
A driver must use the layout that matches the firmware it loaded. The built-in firmware's methods are:

| Method | Name | Valid bits | Meaning |
|---|---|---|---|
| 0x0000 | OBJECT | all | Object handle (stored only). |
| 0x0100 | NOP | all | No operation. |
| 0x0140 | PM_TRIGGER | all | Performance-monitor trigger. |
| 0x0200 | SRC_TILE_MODE | 0x00000fff | Source tiling, see below. |
| 0x0204 | SRC_XSIZE | 0x0007ffff | Source surface width in bytes. |
| 0x0208 | SRC_YSIZE | 0x00001fff | Source surface height in rows. |
| 0x020c | SRC_ZSIZE | 0x000007ff | Source surface depth. |
| 0x0210 | SRC_ZOFF | 0x00000fff | Source start slice. |
| 0x0214 | SRC_XOFF | 0x0007ffff | Source start x (bytes). |
| 0x0218 | SRC_YOFF | 0x00001fff | Source start row. |
| 0x0220-0x0238 | DST_TILE_MODE ... DST_YOFF | as SRC | Same seven fields for the destination. |
| 0x0300 | EXEC | all | Start the copy; flags below. |
| 0x0304 | WRCACHE_FLUSH | all | Flush the engine's write cache. |
| 0x030c | SRC_ADDRESS_HIGH | 0x000000ff | Source VA bits 39:32. |
| 0x0310 | SRC_ADDRESS_LOW | all | Source VA bits 31:0. |
| 0x0314 | DST_ADDRESS_HIGH | 0x000000ff | Destination VA bits 39:32. |
| 0x0318 | DST_ADDRESS_LOW | all | Destination VA bits 31:0. |
| 0x031c | SRC_PITCH | 0x0007ffff | Source pitch in bytes (linear). |
| 0x0320 | DST_PITCH | 0x0007ffff | Destination pitch in bytes (linear). |
| 0x0324 | XCNT | 0x0000ffff | Line length: bytes without FORMAT, elements with FORMAT. |
| 0x0328 | YCNT | 0x00001fff | Number of lines. |
| 0x032c | FORMAT | 0x0333ffff | Component remapping, below. |
| 0x0330 | SWZ_CONST0 | all | Constant usable as a destination component. |
| 0x0334 | SWZ_CONST1 | all | Second constant. |
| 0x0338 | QUERY_ADDRESS_HIGH | 0x000000ff | Query VA bits 39:32. |
| 0x033c | QUERY_ADDRESS_LOW | all | Query VA bits 31:0. |
| 0x0340 | QUERY_COUNTER | all | Value written by a query. |

- EXEC flags: bit 0 = apply FORMAT (otherwise a plain byte copy, component size 1); bit 4 = source is linear (0 =
  tiled); bit 8 = destination is linear (0 = tiled); bit 12 = write a query after the copy; bit 13 = short query (only
  the counter; otherwise a long query with the counter and a timestamp). EXEC waits for the previous copy first.
- FORMAT: bits 15:0 hold four 4-bit selectors, one per destination component (0-3 = source component X-W, 4 =
  SWZ_CONST0, 5 = SWZ_CONST1, 6 or more = zero); bits 17:16 = bytes per component minus one; bits 21:20 = source
  components minus one; bits 25:24 = destination components minus one.
- TILE_MODE: bits 3:0 select the GOB width (0xe = 16 bytes, otherwise 64 bytes); bits 7:4 plus 3 = log2 of the GOB
  height in rows; bits 11:8 = log2 of the block depth in GOBs (0-5). The depth field matches the block-dimension word
  that envytools (`rnndb/nv_defs.xml`, `block_dimensions`) gives for the M2MF block-linear parameters (`graph/nv_m2mf.xml`),
  the Fermi compute class (`graph/gf100_compute.xml`) and the hardware copy engines from GK104 (`fifo/gk104_copy.xml`): bits 3:0 width
  (0-1), 7:4 height (0-5), 11:8 depth (0-5), and bits 15:12 the GOB height (0 = 4 rows as on Tesla, 1 = 8 rows as on
  Fermi). nouveau's firmware reads only bits 11:0, so a block depth above 0 works as the firmware's address calculation
  defines it.
- Errors: an unknown method raises ILLEGAL_MTHD (code 1), data with bits outside the valid mask INVALID_BITFIELD (code
  3). The firmware puts the code in bits 15:0 and the method (method >> 2 in bits 26:16, subchannel in bits 29:27) in
  SCRATCH0 (`base + 0x040`) and the data in SCRATCH1 (`base + 0x044`), raises Falcon interrupt bit 6 and waits for the
  host to acknowledge it (decoding in section 8.5).
- Context switch: the firmware reads the 16-byte context pointer at channel instance 0x230 (CE0) or 0x240 (CE1),
  chosen by `base + 0x084` bit 0, which the host writes at init (0 for CE0, 1 for CE1); the context address is
  `(word1 << 24) | (word0 >> 8)` in 256-byte units, and the firmware saves and loads its 256-byte data segment there.
- Example (nouveau's buffer move): SRC/DST_ADDRESS, SRC_PITCH = DST_PITCH = XCNT = 4096, YCNT = up to 8191 pages, then
  `EXEC = 0x110` (both linear, no format, no query).

### 13.2 M2MF

FERMI_MEMORY_TO_MEMORY_FORMAT_A (0x9039) is executed by PGRAPH (it shares the GR context) and can upload inline data
from the push buffer into memory (LINE_LENGTH_IN, LINE_COUNT, OFFSET_OUT, EXEC, then DATA words) and copy between
linear and block-linear layouts. Errors are reported through the PGRAPH M2MF trap (section 14.4).

### 13.3 Video decoding (MSVLD, MSPDEC, MSPPP)

The three video Falcons (0x084000 MSVLD, 0x085000 MSPDEC, 0x086000 MSPPP) form the video decoder: VP4 on GF100, GF104,
GF106, GF108, GF110, GF114 and GF116, VP5 on GF117 and GF119 (Mesa `nvc0_video.c`: chipset below 0xd0 is VP4; envytools
agrees). MSVLD parses the bitstream (VLD), MSPDEC reconstructs pictures, MSPPP post-processes. nouveau loads NVIDIA's
firmware images taken from the binary driver (section 8.5); the method streams of classes 0x90b1, 0x90b2 and 0x90b3 are
defined by that firmware and were reverse-engineered by Mesa: see [NVC0Fermi.Video.md](NVC0Fermi.Video.md) (one channel,
the three objects on subchannels 5, 6 and 7; VP4 also needs per-codec vµc microcode from user space). What is known from the
hardware side:

| Engine | Base | Runlist ID | PBDMA | PMC enable/intr bit | MMU fault ID | Context pointer |
|---|---|---|---|---|---|---|
| MSVLD | 0x084000 | 3 | 1 | 15 | 0x10 | RAMFC 0x270 |
| MSPDEC | 0x085000 | 1 | 1 | 17 | 0x14 | RAMFC 0x250 |
| MSPPP | 0x086000 | 2 | 1 | 1 (enable), 0 (intr) | 0x11 | RAMFC 0x260 |

Engine context: when a channel first uses one of these engines (and the copy engines too), nouveau allocates a
zeroed 256-byte object in instance memory, maps it into the channel's VM with 4 KiB pages, and writes
`VA | 4` (low word, then high word) into the RAMFC context pointer above. The firmware saves and restores its state there.
A driver that cannot obtain the firmware must not advertise these classes.

### 13.4 PMU

The PMU (0x10a000) is a Falcon present on all Fermi chips. nouveau has no PMU driver for GF117 (its chip entry has no
PMU), so GF117 gets no reclocking, MEMX or PMU-side I2C. envytools (`docs/hw/pm/pdaemon/falcon.rst`) lists the PDAEMON
as v2 on GF100 to GF116 and v3 from GF119 on, and puts GF117 in the GF119 subfamily (`docs/hw/gpu.rst`), so a GF117 driver
would start from the GF119 PMU (`gf119.fuc4`); no source has tried it (section 19). It runs a
nouveau-built RTOS (`pmu/fuc/gf100.fuc3`, `gf119.fuc4`) with processes for memory reclocking (MEMX), performance
counters, I2C and tests; see section 15.5.

### 13.5 Other units

- PCOUNTER (performance counters; MMU fault engine 0x13, hub client 0x11). Mainline nouveau no longer drives it. envytools
  (`rnndb/gf100_pcounter.xml`, `docs/hw/pcounter/fermi.rst`) describes it, and the layout is given here from that source:
  - Range 0x180000-0x1bffff. Counter domains, each a block of registers with stride 0x200: GPC domains at
    `0x180000 + gpc*0x1000 + dom*0x200` (8 per GPC), partition domains at `0x1a0000 + part*0x1000 + dom*0x200`, hub
    domains at `0x1b0000 + dom*0x200`. Domain-set control blocks at 0x1b8000 + gpc*0x200 (GPC), 0x1bc000 + part*0x200
    (partitions) and 0x1be000 (hub); the record/trace block at 0x1b4000.
  - Per domain (offsets from its base): 0x00-0x1c signal status; selectors and logic-function words for the
    PRE (0x40/0x44), START (0x48/0x4c), EVENT (0x50/0x54), STOP (0x58/0x5c), SETFLAG (0x60) and CLRFLAG (0x64) conditions: each source
    word holds four 8-bit signal numbers, each function word a 16-bit truth table over those four inputs; counters
    CTR_CYCLES 0x70, CTR_EVENT 0x80, CTR_START 0x88, CTR_PRE 0x8c, CTR_STOP 0x90; THRESHOLD 0x98; CTRL 0x9c (bits 2:0 mode:
    0 halted, 1 single, 2 quad, 3 and 5 record modes; bits 5:3 counter mode; bits 23:21 periodic sampling period, 0 off,
    1-7 = 1K to 64K cycles); the "next" copies of the counters 0xa4-0xc4; STATE 0xe4; USER_TRIGGER 0xec (bits 3:0 levels,
    7:4 pulses); FILTER 0x100 (bits 30:0 source mask, bit 31 enable).
  - Record block (0x1b4000): 0x70 channel to record for (bits 29:0, bit 31 valid), 0x74 start, 0x78 address high, 0x7c
    limit, 0x80 position, 0x84 count.
  - Signal numbers per domain on GF100 are listed in envytools `docs/hw/pcounter/fermi.rst` (for example hub domain 6
    carries DISPATCH, CCACHE and others; GPC domain 0 carries the TPC L1, TEX, PROP, POLY and ESETUP signals). Many
    signals there are still marked unknown; Mesa's nvc0 driver reads the SM counters with its own compute programs instead
    of PCOUNTER.
- The current sensor (iccsense) and MXM tables come from the VBIOS ([VideoBios.md](VideoBios.md)).

## 14. Interrupts

### 14.1 PMC interrupt tree

Fermi has two interrupt trees: stall (`0x000100` status, `0x000640` per-bit enable) and non-stall (`0x000104` status,
`0x000644` per-bit enable). `0x000140` and `0x000144` are the global enables: write 1 to arm, 0 to disarm. Handler:
disarm both (write 0 to 0x140/0x144 and read 0x140 back to post the write), read 0x100 and 0x104, dispatch, re-arm
(write 1). The status bits are level: they clear when the unit's own status is cleared. Mask a bit in 0x640 when its unit
is not handled, or it re-fires at once.

| Bit | Mask | Unit |
|---|---|---|
| 0 | 0x00000001 | MSPPP |
| 5 | 0x00000020 | CE0 |
| 6 | 0x00000040 | CE1 |
| 8 | 0x00000100 | PFIFO |
| 12 | 0x00001000 | PGRAPH (stall) |
| 13 | 0x00002000 | PBFB (frame buffer partition, section 14.6) |
| 15 | 0x00008000 | MSVLD |
| 17 | 0x00020000 | MSPDEC |
| 18 | 0x00040000 | PTHERM |
| 20 | 0x00100000 | PTIMER |
| 21 | 0x00200000 | GPIO and I2C (shared) |
| 24 | 0x01000000 | PMU |
| 25 | 0x02000000 | LTC |
| 26 | 0x04000000 | PDISP |
| 27 | 0x08000000 | PFFB (frame buffer hub, section 14.6) |
| 28 | 0x10000000 | PBUS |
| 30 | 0x40000000 | PRIVRING |

The PFIFO non-stall interrupt (engine semaphore/NON_STALL_INTERRUPT events) is PFIFO status bit 31 (`0x002100`),
enabled with `mask(0x002140, 0x80000000, 0x80000000)` and disabled with `mask(0x002140, 0x80000000, 0)` when nobody is
waiting. nouveau delivers it through the ordinary stall tree: PFIFO's PMC bit 8 in 0x000100/0x000640, decoded in
section 14.3. nouveau's gf100 MC has both trees (`intr_nonstall = true`: leaves 0x000640 and 0x000644) and arms and reads
both (0x140/0x144, 0x100/0x104), but registers every Fermi interrupt source on the stall leaf and sets no bit in
0x000644.

The non-stall ("NRHOST") tree has the same bit positions as the stall tree. envytools (`docs/hw/bus/pmc.rst`, GF100+
list) records which inputs have a separate non-stall line: bit 0 MSPPP, 5 CE0, 6 CE1, 12 PGRAPH, 15 MSVLD, 17 MSPDEC and
28 PBUS. For PFIFO, envytools gives a routing register instead: `0x002528` (INTR_EN_NRHOST) has the bit layout of the
PFIFO interrupt status 0x002100 and selects which PFIFO interrupts go to the non-stall line (`0x002530`, INTR_HALT_MASK,
has the same layout). nvgpu, for the Kepler-class GK20A and later, enables PFIFO and the engine bits in the non-stall mask
(`mc_gm20b.c`) and uses it for the engine (semaphore) events. A driver that wants fences on the non-stall line would set
bit 31 in 0x002528 and bit 8 in 0x000644; nouveau does not do this, so the combination is untested by any source (section
19, hardware test list).

### 14.2 Falcon engines (CE, video, PMU, FECS)

Generic Falcon interrupt status: `pending = rd32(base + 0x008) & rd32(base + 0x01c) & ~(rd32(base + 0x01c) >> 16)`.
Bit 4 = halt (the firmware stopped), bit 6 = engine-specific (on the copy engines: an error, decode as in section 8.5;
read the faulting channel instance from `base + 0x050 & 0x3fffffff`, << 12), others are firmware-defined. Acknowledge
by writing the bits to `base + 0x004`.

PMU (`0x10a000`): bit 5: if `0x10a16c` bit 31 is set, the PMU reports an access fault at address `0x10a16c & 0xffffff`
(data in 0x10a168); write 0 to 0x10a16c. Bit 6: a message is waiting in the PMU-to-host queue (process it, section
15.5). Bit 7: debug output of the firmware (`0x10a7a0` address, `0x10a7a4` value). Ack via 0x10a004. Interrupt enables
are written at start: `0x10a010 = 0xe0`; at shutdown `0x10a014 = 0x60`.

FECS (`0x409c18` status, `0x409c20` ack; the PGRAPH status bit 19): with the built-in firmware, bit 0 = firmware error
with the code in `0x409814` (E_BAD_FWMTHD 3: an unknown firmware method; class in 0x409808, method/subchannel in
0x40980c as for 0x400704, data in 0x409810; any other code is a firmware error such as E_BAD_COMMAND), bit 19
(0x00080000) = FECS watchdog timeout (nouveau logs it, dumps the FECS state and acknowledges; it does no further
recovery here, a stuck context switch is caught later by the PFIFO CTXSW_TIMEOUT path, section 10.11). Any other
bit: dump FECS state and acknowledge. With NVIDIA's firmware
nouveau does not decode bits 0 and 19 and treats every bit as "other".

### 14.3 PFIFO

Status `0x002100`, enable `0x002140`; handle `0x002100 & 0x002140`:

| Bit | Name | Handling |
|---|---|---|
| 0 | BIND_ERROR (nvgpu; envytools CHAN_TABLE_ERROR): a bad write to the channel table 0x003000 | Code in 0x00252c: 1 CHANNEL_IN_USE (a valid channel was modified), 2 NO_POLL (a channel with POLL_ENABLE was made valid while the poll area is off), 3 CHANNEL_ACTIVE (a channel active on a PBDMA was made invalid), 4 CHANNEL_PENDING, 5 NO_ENGINE, 6 INVALID_TARGET (instance with an invalid memory target), 0x0b CHANNEL_RUNNABLE (a runnable channel on the runlist was made invalid) (envytools). Write 1 to 0x002100. |
| 4 | PIO_ERROR (nvgpu; envytools BYPASS_ERROR) | Error of the PFIFO direct-access path; log and write the bit back. |
| 8 | SCHED_ERROR (envytools PLAYLIST) | Code = `0x00254c & 0xff`: 0x01 INACTIVE_CHANNEL, 0x04 unknown, 0x0a ENGINE_TIMEOUT = CTXSW_TIMEOUT: recover as in section 10.11. Write 0x100 to 0x002100. |
| 16 | CHSW_ERROR (nvgpu) | Channel-switch error; detail in 0x00256c (envytools INTR_CHSW_ERROR, contents not decoded by any source). Write the bit back. |
| 23 | FB_FLUSH_TIMEOUT (nvgpu) | A frame-buffer flush did not complete within FB_TIMEOUT (0x002a04). Write the bit back. |
| 24 | LB_ERROR (nvgpu) | Detail in 0x00258c (envytools INTR24_SOURCE: 0 = overflow of an internal buffer sum, "UNKBUF0_SUM_OVERFLOW"). Write the bit back. |
| 27 | DROPPED_MMU_FAULT (nvgpu) | An MMU fault was lost because the fault records were full. Write the bit back. |
| 28 | MMU_FAULT | For each set bit u in `0x00259c`: decode unit u (section 14.5), then write `1 << u` to 0x00259c. |
| 29 | PBDMA | For each set bit p in `0x0025a0`: handle PBDMA p (section 10.7), then write `1 << p` to 0x0025a0. |
| 30 | RUNLIST | `0x002a00`: bit 28 = runlist update done (write it back); other bits are errors (write them back). |
| 31 | ENGINE (non-stall) | Read `0x0025a4` (one bit per engine e with a pending event). For each such e: read `0x0025a8 + e*4` and write the value back to acknowledge; it holds eight 4-bit fields; AND each field with `0x002628`; field bit 0 = non-stall event (signal waiters); any other bit is an error: log it and clear those bits in 0x002628. nouveau does not write 0x002100 for this bit: it drops once the engine words are acknowledged. |

Any other bit: log it, clear it in 0x002140 (stop it re-firing) and write it to 0x002100. nouveau decodes only bits 8,
28, 29, 30 and 31 and logs the others; the names above come from nvgpu (GK20A, same bit positions) and envytools (GF100),
which agree on the positions. The four-bit engine fields of 0x0025a8 are, per envytools: bit 0 NOTIFY (the non-stall
event), bit 1 unknown, bit 2 IDLE, bit 3 unknown.

### 14.4 PGRAPH

Status `0x400100` (write 1 to clear). Context of the event: channel instance `0x409b00 & 0x0fffffff` (<< 12), method
address `0x400704` (method bits 13:2, subchannel bits 18:16), data `0x400708`, data error code `0x400110`, class of the
subchannel `0x404200 + subc*4`. After handling, write `0x400500 = 0x00010001` to let PGRAPH continue.

| Bit | Name | Handling |
|---|---|---|
| 0 | NOTIFY | Only used for cycle statistics; acknowledge. |
| 1 | COMPUTE_QUERY | (from the NV50 names; not handled on Fermi) |
| 4 | ILLEGAL_MTHD | Software methods: class 0x..97 or 0x..c0 method 0x1528 = set shader exceptions (`0x419e44` and `0x419e4c` = `data ? 0xffffffff : 0`). Others: error on the channel. |
| 5 | ILLEGAL_CLASS | Error. |
| 19 | FECS | Section 14.2. |
| 20 | DATA_ERROR | Code in 0x400110, table below. |
| 21 | TRAP | Unit traps, below. |

DATA_ERROR codes: 0x03 INVALID_OPERATION, 0x04 INVALID_VALUE, 0x05 INVALID_ENUM, 0x08 INVALID_OBJECT, 0x09
READ_ONLY_OBJECT, 0x0a SUPERVISOR_OBJECT, 0x0b INVALID_ADDRESS_ALIGNMENT, 0x0c INVALID_BITFIELD, 0x0d BEGIN_END_ACTIVE,
0x0e SEMANTIC_COLOR_BACK_OVER_LIMIT, 0x0f VIEWPORT_ID_NEEDS_GP, 0x10 RT_DOUBLE_BIND, 0x11 RT_TYPES_MISMATCH, 0x12
RT_LINEAR_WITH_ZETA, 0x15 FP_TOO_FEW_REGS, 0x16 ZETA_FORMAT_CSAA_MISMATCH, 0x17 RT_LINEAR_WITH_MSAA, 0x18
FP_INTERPOLANT_START_OVER_LIMIT, 0x19 SEMANTIC_LAYER_OVER_LIMIT, 0x1a RT_INVALID_ALIGNMENT, 0x1b SAMPLER_OVER_LIMIT, 0x1c
TEXTURE_OVER_LIMIT, 0x1e GP_TOO_MANY_OUTPUTS, 0x1f RT_BPP128_WITH_MS8, 0x21 Z_OUT_OF_BOUNDS, 0x23 XY_OUT_OF_BOUNDS, 0x24
VP_ZERO_INPUTS, 0x27 CP_MORE_PARAMS_THAN_SHARED, 0x28 CP_NO_REG_SPACE_STRIPED, 0x29 CP_NO_REG_SPACE_PACKED, 0x2a
CP_NOT_ENOUGH_WARPS, 0x2b CP_BLOCK_SIZE_MISMATCH, 0x2c CP_NOT_ENOUGH_LOCAL_WARPS, 0x2d CP_NOT_ENOUGH_STACK_WARPS, 0x2e
CP_NO_BLOCKDIM_LATCH, 0x31 ENG2D_FORMAT_MISMATCH, 0x3f PRIMITIVE_ID_NEEDS_GP, 0x44 SEMANTIC_VIEWPORT_OVER_LIMIT, 0x45
SEMANTIC_COLOR_FRONT_OVER_LIMIT, 0x46 LAYER_ID_NEEDS_GP, 0x47 SEMANTIC_CLIP_OVER_LIMIT, 0x48 SEMANTIC_PTSZ_OVER_LIMIT.
(The table is shared with NV50; the sources do not say which codes Fermi can raise.)

**Traps** (`0x400108`, write each handled bit back). Every unit trap register is re-armed by writing `0xc0000000`
(bits 31:30 = enable and reset), the same value used at init (section 7.6):

| 0x400108 bit | Unit | Status register | Decoding |
|---|---|---|---|
| 0 | DISPATCH | 0x404000 (bits 29:0) | bit 0 INJECTED_BUNDLE_ERROR, 1 CLASS_SUBCH_MISMATCH, 2 SUBCHSW_DURING_NOTIFY |
| 1 | M2MF | 0x404600 | bit 0 PUSH_TOO_MUCH_DATA, 1 PUSH_NOT_ENOUGH_DATA |
| 3 | CCACHE | 0x408030 | bit 0 INTR, 1 LDCONST_OOB |
| 4 | SHADER | 0x405840 | bits 23:0 shader program header address, bits 29:24 stage |
| 6 | UNK6 | 0x40601c | bit 0 TEMP_TOO_SMALL (local memory too small) |
| 7 | MACRO | 0x404490 (bits 28:0); pc in 0x404494 bits 10:0 (bit 28 = pc valid); opcode in 0x40449c | bit 0 TOO_FEW_PARAMS, 1 TOO_MANY_PARAMS, 2 ILLEGAL_OPCODE, 3 DOUBLE_BRANCH, 4 WATCHDOG |
| 8 | SKED in nouveau's shared handler. envytools defines the SKED unit (0x407000) and trap bit 8 only from GK104 on, so on Fermi this bit has no known source; mask it and treat it as unknown if it fires | 0x407020 bits 29:0 | nouveau decodes it with the Kepler SKED names: 0x40 CTA_RESUME, 0x80 CONSTANT_BUFFER_SIZE, 0x200 LOCAL_MEMORY_SIZE_POS, 0x400 LOCAL_MEMORY_SIZE_NEG, 0x800 WARP_CSTACK_SIZE, 0x1000 TOTAL_TEMP_SIZE, 0x2000 REGISTER_COUNT, 0x40000 TOTAL_THREADS, 0x100000 PROGRAM_OFFSET, 0x200000 SHARED_MEMORY_SIZE, 0x800000 CTA_THREAD_DIMENSION_ZERO, 0x1000000 MEMORY_WINDOW_OVERLAP, 0x2000000 SHARED_CONFIG_TOO_SMALL, 0x4000000 TOTAL_REGISTER_COUNT. If non-zero write 0x40000000 to 0x407020 |
| 24 | GPC | 0x400118: one bit per GPC | Per GPC, below; write the GPC bit back to 0x400118 |
| 25 | ROP | Per ROP r: `ROP_UNIT(r, 0x070)` (Z) and `ROP_UNIT(r, 0x144)` (color) | Re-arm both with 0xc0000000 |

GPC trap (`GPC_UNIT(g, 0x2c90)`): bit 0 PROP (`0x420` status bits 29:0: bit 1 RT_PITCH_OVERRUN, 4 RT_WIDTH_OVERRUN, 5
RT_HEIGHT_OVERRUN, 7 ZETA_STORAGE_TYPE_MISMATCH, 8 RT_STORAGE_TYPE_MISMATCH, 10 RT_LINEAR_MISMATCH; x = `0x434` bits
15:0, y = bits 31:16, format = `0x438` bits 13:8, storage type = `0x43c` bits 7:0), bit 1 ZCULL (`0x900`), bit 2
CCACHE (`0x1028`), bit 3 ESETUP (`0x824`), bits 16+t TPC t (write `0x10000 << t` back to 0x2c90).

TPC trap (`TPC_UNIT(g, t, 0x508)`): bit 0 TEX (`0x224`), bit 1 MP (below), bit 2 POLY (`0x084`), bit 3 L1C (`0x48c`),
bit 4 MPC (`0x430`). Re-arm each status register with 0xc0000000.

MP (SM) trap: warp error `TPC_UNIT(g, t, 0x648)` bits 15:0, global error `TPC_UNIT(g, t, 0x650)`; clear by writing 0 to
0x648 and the read value back to 0x650.

| Warp error | Name | Warp error | Name |
|---|---|---|---|
| 0x01 | STACK_ERROR | 0x0c | INVALID_CONST_ADDR |
| 0x02 | API_STACK_ERROR | 0x0d | OOR_REG |
| 0x03 | RET_EMPTY_STACK_ERROR | 0x0e | OOR_ADDR |
| 0x04 | PC_WRAP | 0x0f | MISALIGNED_ADDR |
| 0x05 | MISALIGNED_PC | 0x10 | INVALID_ADDR_SPACE |
| 0x06 | PC_OVERFLOW | 0x11 | ILLEGAL_INSTR_PARAM2 |
| 0x07 | MISALIGNED_IMMC_ADDR | 0x12 | INVALID_CONST_ADDR_LDC |
| 0x08 | MISALIGNED_REG | 0x13 | GEOMETRY_SM_ERROR |
| 0x09 | ILLEGAL_INSTR_ENCODING | 0x14 | DIVERGENT |
| 0x0a | ILLEGAL_SPH_INSTR_COMBO | 0x15 | WARP_EXIT |
| 0x0b | ILLEGAL_INSTR_PARAM | | |

Global error bits: 0 SM_TO_SM_FAULT, 1 L1_ERROR, 2 MULTIPLE_WARP_ERRORS, 3 PHYSICAL_STACK_OVERFLOW, 4 BPT_INT, 5
BPT_PAUSE, 6 SINGLE_STEP_COMPLETE, 29 ECC_SEC_ERROR, 30 ECC_DED_ERROR, 31 TIMEOUT.

### 14.5 MMU faults

PFIFO interrupt bit 28; one record per fault unit u (= the MMU fault engine ID) at `0x002800 + u*0x10`:

| Offset | Content |
|---|---|
| +0x0 | Instance block address >> 12 of the faulting context |
| +0x4 | Faulting virtual address, bits 31:0 |
| +0x8 | Faulting virtual address, bits 63:32 |
| +0xc | Type: bits 3:0 reason, bit 6 hub (1) or GPC (0) client, bit 7 access (0 read, 1 write), bits 12:8 client, bits 28:24 GPC |

Engine (unit) IDs: 0x00 PGRAPH, 0x03 PEEPHOLE, 0x04 BAR1, 0x05 BAR3 (BAR2 instance aperture), 0x07 PFIFO, 0x10 PMSVLD,
0x11 PMSPPP, 0x13 PCOUNTER, 0x14 PMSPDEC, 0x15 PCE0, 0x16 PCE1, 0x17 PMU.

Reasons: 0x00 PT_NOT_PRESENT, 0x01 PT_TOO_SHORT, 0x02 PAGE_NOT_PRESENT, 0x03 VM_LIMIT_EXCEEDED, 0x04 NO_CHANNEL, 0x05
PAGE_SYSTEM_ONLY, 0x06 PAGE_READ_ONLY, 0x0a COMPRESSED_SYSRAM, 0x0c INVALID_STORAGE_TYPE.

Hub clients: 0x01 PCOPY0, 0x02 PCOPY1, 0x04 DISPATCH, 0x05 CTXCTL, 0x06 PFIFO, 0x07 BAR_READ, 0x08 BAR_WRITE, 0x0b PVP
(MSPDEC), 0x0c PMSPPP, 0x0d PMSVLD, 0x11 PCOUNTER, 0x12 PMU, 0x14 CCACHE, 0x15 CCACHE_POST. GPC clients: 0x01 TEX, 0x0c
ESETUP, 0x0e CTXCTL, 0x0f PROP.

Handling: if the engine's `0x002a30 + e*4` bit 8 is set, the fault was forced by the context-switch-timeout recovery
(section 10.11): finish that recovery. Otherwise BAR1 faults: rewrite BAR1's instance (`0x001704`); BAR3 faults: rewrite
BAR2's (`0x001714`); PEEPHOLE: `mask(0x001718, 0, 0)` (read and write back). Then find the channel from the instance
address and recover it (section 10.11). Acknowledge with `1 << u` to 0x00259c.

### 14.6 Frame buffer and L2

- PMC bits 27 (PFFB) and 13 (PBFB) are only logged by nouveau. envytools (`rnndb/memory/gf100_pffb.xml`) records
  `0x100c78` (PFFB `INTR_PBFB`, read-only) as one bit per PBFB unit with a pending interrupt, and PMC `0x000180` as the
  same summary at the PMC level (section 5.1); the PBFB units' own interrupt status registers and the PFFB interrupt
  reasons are listed as "to be written" in envytools (`docs/hw/memory/pbfb.rst`, `pffb.rst`) and appear in no other
  source. Mask both bits in 0x000640 (section 19).
- LTC (PMC bit 25): `0x00017c` = mask of L2 units (LTC) with a pending interrupt. For each LTC c and each slice s (slices
  per LTC from section 9.7): read `0x141020 + c*0x2000 + s*0x400`; bits 15:0 are the reasons; write the whole value back
  to clear. Reasons: 0 IDLE_ERROR_IQ, 1 IDLE_ERROR_CBC, 2 IDLE_ERROR_TSTG, 3 IDLE_ERROR_DSTG, 4 EVICTED_CB, 5
  ILLEGAL_COMPSTAT, 6 BLOCKLINEAR_CB, 8 ECC_SEC_ERROR, 9 ECC_DED_ERROR, 10 DEBUG, 11 ATOMIC_TO_Z, 12 ILLEGAL_ATOMIC, 13
  BLKACTIVITY_ERR.

### 14.7 GPIO, I2C, thermal

- GPIO (PMC bit 21, G94-style on all Fermi chips): status `0x00e054` (lines 0-15) and `0x00e074` (lines 16-31), enables
  `0x00e050` and `0x00e070`, same layout: bits 15:0 = line went high, bits 31:16 = line went low. Handler: `pending =
  status & enable`, then write the status value back to 0x00e054/0x00e074 to clear. Hot-plug detect and other GPIO
  functions are found in the DCB
  GPIO table ([VideoBios.md](VideoBios.md)).
- AUX (same PMC bit 21): status `0x00e06c`, enable `0x00e068`; 4 bits per AUX channel ch (8 channels) at bit `ch*4`:
  +0 plug, +1 unplug, +2 IRQ (sink request), +3 transfer done. Handler: `pending = status & enable`; write the status
  value back to 0x00e06c.
- PTHERM (PMC bit 18): nouveau polls the temperature instead of using thermal alarms on Fermi; mask the bit.

### 14.8 PRIVRING

PMC bit 30. `0x121c58` (hub and ROP status) and `0x121c5c` (GPC status). Counts: hubs `0x121c70`, ROPs `0x121c74`, GPCs
`0x121c78`.

- Bits 15:8 of 0x121c58 = hub station i (8 + i): error record at `0x122120 + i*0x400` (address), `+0x124` (data), `+0x128`
  (status).
- Bits 31:16 of 0x121c58 = ROP station i: record at `0x124120 + i*0x400`.
- Bits of 0x121c5c = GPC station i: record at `0x128120 + i*0x400`.
- Acknowledge all: `mask(0x121c4c, 0x3f, 0x02)`, then wait until `0x121c4c & 0x3f` reads 0.

A PRIVRING error usually means an access to a register of a unit that is powered down, fused off or in reset.

### 14.9 PBUS

PMC bit 28. Status `0x001100`, enable `0x001140` (init: `0x001100 = 0xffffffff`, `0x001140 = 0x0000000e`). Bits 1-3 = MMIO
access fault: bit 1 to an engine that did not respond, bit 2 PRIVRING error, bit 3 timeout. Fault record: `0x009084`
(bits 23:2 address, bit 1 = write) and `0x009088` (data). Clear: `0x009084 = 0`, write bits 1-3 to 0x001100. Any other
bit: disable it in 0x001140.

### 14.10 PTIMER

PMC bit 20. Status `0x009100`, enable `0x009140`. Bit 0 = alarm: the 64-bit time (`0x009400` low, `0x009410` high, in
ns) reached `0x009420` (low 32 bits). To arm: write the alarm time to 0x009420, `0x009140 = 1`. Handler: write 1 to
0x009100. Read the time as high, low, high again until the two high reads match.

## 15. Power, clocks, thermal and reset

### 15.1 Engine enable and reset

PMC `0x000200`: a unit is held in reset while its bit is 0. Init writes 0xffffffff. To reset a unit: clear its bit, read
0x000200 back, set the bit, read back.

| Bit | Unit |
|---|---|
| 1 | MSPPP |
| 6 | CE0 |
| 7 | CE1 |
| 8 | PFIFO |
| 12 | PGRAPH |
| 13 | PMU (also used for the PMU reset sequence: clear then set) |
| 15 | MSVLD |
| 17 | MSPDEC |

`0x000260` (written 0 before and 1 after Falcon firmware loads and golden-context generation, section 7.6) has an
unknown function. PGRAPH also has its own resets: FECS (section 8.3) and the front-end power mode `0x404170` (section
11.3).

Engine-level clock gating and power gating are not programmed on Fermi by any source. nouveau's PMU "power-gate on
boot" request made before PGRAPH set-up (`nvkm_pmu_pgob`) is implemented only for GK104, GK110 and GK208, so on Fermi it
does nothing. envytools (`rnndb/hw_blk.xml`) lists per-unit gating register blocks on GF100 without their fields: BLCG and SLCG
(block- and second-level clock gating, group `gf100_hw_cgblk`, used in PGRAPH and the GPCs) and ELPG0/ELPG1 (engine-level
power gating, group `gf100_hw_blk`, used in PMFB, PBFB and PXBAR; PGRAPH has its own ELPG0/ELPG1 at 0x14/0x24 of that
block). Leaving them at their reset values is what every working Fermi driver in the
sources does.

### 15.2 Clock tree

Clock domains, each with a source select bit in `0x137100` (1 = PLL path) and a final divider `0x137250 + idx*4`:

| idx | Domain | Has PLL (0x137000 + idx*0x20) |
|---|---|---|
| 0x00 | GPC (envytools: GPCPLL, clocks the GPCs) | yes |
| 0x01 | ROP (envytools: ROPPLL; absent on GF108, which clocks its ROPs from the XBAR clock) | yes |
| 0x02 | HUB07 (envytools: XBAR clock, the crossbar between GPCs and ROPs) | yes |
| 0x07 | HUB06 (envytools: core clock NVPLL) | yes (PLL at 0x1370e0) |
| 0x08 | HUB01 (envytools: VM clock, a guess there) | no (uses HUB06 as PLL source) |
| 0x09 | COPY (envytools: HUB clock, the common part of PGRAPH and the copy engines) | no (uses HUB06) |
| 0x0c | PMU (envytools: daemon clock) | no |
| 0x0e | VDEC (envytools: video-decoder falcons) | no (uses HUB06) |

envytools also names domain 0x0b the PTIMER clock (TCLK). For the GPC domain, nouveau reports the "core" clock as the
GPC clock divided by two (its domain table gives `nv_clk_src_gpc` a display divisor of 2000 instead
of the 1000 used for every other domain), so the GPC PLL runs at twice the clock nouveau shows as "core". nouveau thus treats
domain 0 as the shader ("hot") clock, with the graphics clock at half of it; no source states that the halving is done in
hardware after the GPC divider (section 19, hardware test list). nouveau uses the same divisor on GK104, which has no
separate shader clock, so the divisor alone does not prove the Fermi ratio.

(The PLL path is allowed for the domains in the mask 0x00004387: 0, 1, 2, 7, 8, 9, 14.)

**Reading a clock** (all frequencies in kHz):

- Fixed sources: `read_div(idx, src_reg, ctl_reg)`: `s = rd32(src_reg + idx*4)`. `s & 3`: 0 = crystal (or 108000 if
  `s & 0x30000 == 0x30000`), 2 = 100000 (HREF), 3 = VCO: the VCO is SPPLL0 (`0x00e800`) if `s` bit 8 is 0, else SPPLL1
  (`0x00e820`); then, for idx <= 2, if `ctl = rd32(ctl_reg + idx*4)` has bit 31 set, `div = ((s bit 8 ? ctl >> 8 : ctl)
  & 0x3f) + 2`, else `div = 2`; result `vco * 2 / div`.
- PLLs: `ctrl = rd32(pll)`, `coef = rd32(pll + 4)`; off if ctrl bit 0 = 0; `P = coef bits 21:16`, `N = bits 15:8`,
  `M = bits 7:0`; reference: SPPLL0/1 use the crystal and P = 1; MPLL (0x132000) uses the MPLL source PLL (0x132020),
  which uses `read_div(0, 0x137320, 0x137330)`; domain PLLs 0x137000/0x137020/0x137040/0x1370e0 use
  `read_div(pll_index, 0x137120, 0x137140)`. Frequency = `ref * N / M / P`.
- Domain idx: `sctl = rd32(0x137250 + idx*4)`; if `0x137100` bit idx is set: `clk = PLL(idx < 7 ? 0x137000 + idx*0x20 :
  0x1370e0)`, `div = ((sctl >> 8) & 0x3f) + 2`; else `clk = read_div(idx, 0x137160, 0x1371d0)`, `div = (sctl & 0x3f) +
  2`. If `sctl` bit 31 is set, the frequency is `clk * 2 / div`, else `clk`.
- Memory: if `0x1373f0` bit 1: MPLL; else `read_div(0, 0x137300, 0x137310)`.

**Programming** (nouveau does not enable reclocking on Fermi by default; the sequence is what it implements):

1. For each domain, choose between (a) a divider from a fixed source: 27000 or 108000 (`src = 0`, `| 0x30000` for 108000),
   100000 (`src = 2`), else VCO (`src = 3`) with `div = clamp(2 * vco / f, 2, 65)` (`ddiv = div - 2`), followed by the
   final divider computed the same way; or (b) the PLL (computed with the PLL limits from the VBIOS for register
   `0x137000 + idx*0x20`, reference = `read_div(idx, 0x137120, 0x137140)`) followed by the final divider. Take whichever
   is closer.
2. Stage 0 (domains using dividers only, idx < 7): `mask(0x1371d0 + idx*4, 0x80003f3f, ddiv)` with
   `ddiv = 0x80000000 | d << 8 | d` when a divider is used; `0x137160 + idx*4 = src`.
3. Stage 1: `mask(0x137100, 1 << idx, 0)` and wait until the bit reads 0 (switch the domain to the divider path).
4. Stage 2 (idx <= 7): `mask(pll, 4, 0)`, `mask(pll, 1, 0)`; if a PLL is used: `pll + 4 = P << 16 | N << 8 | M`,
   `mask(pll, 1, 1)`, `mask(pll, 0x10, 0)`, wait for `pll` bit 17 (lock), `mask(pll, 0x10, 0x10)`, `mask(pll, 4, 4)`
   (sync mode).
5. Stage 3: if a PLL is used: `mask(0x137100, 1 << idx, 1 << idx)` and wait for it.
6. Stage 4: `mask(0x137250 + idx*4, 0x3f3f, mdiv)`: divider path `0x80000000 | d`, PLL path `0x80000000 | d << 8`.

### 15.3 PLL coefficient calculation

For target f, reference r and the VBIOS limits (vco1 min/max input frequency, min/max N and M, min/max P):

1. `P = vco_max / f`, clamped to [min_p, max_p].
2. `lM = max((r + in_max) / in_max, min_m)`, `hM = min((r + in_min) / in_min, max_m)`, `lM = min(lM, hM)`.
3. For M from lM to hM: `t = f * P * M`, `N = t / r`, round N up if `t % r >= r / 2`; skip if N < min_n, stop if
   N > max_n; error = `|f - r * N / M / P|`; keep the best.
4. Result `r * N / M / P`; fail if no M produced a valid N.
5. Fractional-N PLL (the VPLLs, section 7.2): instead of rounding up, `N = t / r` is decremented by one when
   `t % r < r / 2`, so that the remainder `t - N*r` lies in [r/2, 3r/2); then
   `fN = ((((t - N*r) << 13) + r/2) / r - 4096) & 0xffff`. The first M whose N passes the range checks is returned
   (no search for the smallest error), and the function reports the requested frequency.

### 15.4 Voltage

The core voltage is set through up to eight VID GPIOs (DCB GPIO functions VID0-VID7, [VideoBios.md](VideoBios.md)):
write each bit of the VID to its GPIO; the VID-to-voltage table is in the VBIOS voltage table. The speedo (chip
quality) value that selects the voltage entry is read from fuse `0x1cc` (GF117: `0x3a8`) through the fuse block at
0x021000 (section 7.2).

### 15.5 PMU firmware interface

Bring-up (`0x10a000`, Falcon, see [Falcon.md](Falcon.md)):

1. If PMC bit 13 is set (running): `0x10a014 = 0xffff` (disable interrupts), wait until `0x10a04c` reads 0.
2. Reset: clear and set PMC 0x000200 bit 13.
3. Wait until `0x10a10c & 6` is 0 (IMEM/DMEM scrubbing finished).
4. Data: `0x10a1c0 = 0x01000000`, then the words to `0x10a1c4`. Code: `0x10a180 = 0x01000000`, for each word i: if
   `i % 64 == 0` write `0x10a188 = i >> 6`; write the word to `0x10a184`.
5. `0x10a10c = 0`, `0x10a104 = 0`, `0x10a100 = 2` (start).
6. Wait until `0x10a4d0` is non-zero: host-to-PMU queue base (bits 15:0, DMEM offset) and size (bits 31:16). Wait until
   `0x10a4dc` is non-zero: PMU-to-host queue base and size.
7. `0x10a010 = 0xe0` (enable interrupts 5-7).

Queues: 8 slots of 16 bytes each (four words: process, message, data0, data1). DMEM access is shared through a hardware
mutex at `0x10a580`: write the owner value until it reads back (1 = sender, 2 = receiver, 3 = MEMX script writer), write
0 to release.

- Send: PUT is `0x10a4a0`, GET `0x10a4b0`; the indices are 4 bits wide (wrap at 16) and the slot is `index & 7`, so
  the queue is full when `GET == PUT ^ 8`. Wait until it is not full, take mutex 1, `0x10a1c0 = 0x01000000 |
  (base + (put & 7) * 16)`, write the four words to 0x10a1c4, `0x10a4a0 = (put + 1) & 0xf`, release.
- Receive (PMU interrupt bit 6): GET `0x10a4cc`, PUT `0x10a4c8`; if different: take mutex 2, `0x10a1c0 = 0x02000000 |
  (base + (get & 7) * 16)`, read four words from 0x10a1c4, `0x10a4cc = (get + 1) & 0xf`, release.

Process IDs (four ASCII characters, little-endian): KERN 0x52544e49 (the characters "INTR"), `IDLE` 0x454c4449, `HOST` 0x54534f48, `MEMX`
0x584d454d, `PERF` 0x46524550, `I2C_` 0x5f433249, `TEST` 0x54534554.

MEMX (memory reclocking scripts): send (MEMX, INFO 0, INFO_DATA 0, 0) and get (script base, size) in DMEM; take mutex 3;
`0x10a1c0 = 0x01000000 | base`; write commands as `size << 16 | opcode` followed by `size` words; read the end offset
from `0x10a1c0 & 0xffffff`, release; send (MEMX, EXEC 1, base, end) and wait for the reply. Opcodes: 1 ENTER (the
firmware clears bits 0x00000aa2 and then bit 0 of 0x001620, clears bit 0 of 0x0026f0, asserts its FB_PAUSE output and
waits until the pause is acknowledged), 2 LEAVE (the reverse, in reverse order), 3 WR32 (pairs of address, value), 4 WAIT
(address, mask, value, timeout ns), 5 DELAY (ns), 6 VBLANK (wait for vblank), 7 TRAIN. On Fermi two of these do nothing
in nouveau's firmware (`pmu/fuc/memx.fuc`): TRAIN has a body only in the GT215 build (it runs GT215's DDR3 training loop
and stores 0x100 bytes of results), and VBLANK is an empty operation in the GF119 build (it waits on the PMU's vblank
inputs only in the GT215 and GF100 builds). INFO 1 (INFO_TRAIN) returns the location of the training-result buffer in
DMEM, which only the GT215 TRAIN fills; nouveau's GF100 memory code never sends TRAIN through MEMX (it drives the
training engine with ordinary WR32 and WAIT script entries for the 0x10f910/0x10f914 commands of section 9.8). So INFO_TRAIN has no use on Fermi. The
memory reclock sequence itself is in nouveau's `ramgf100.c` (section 9.8).

I2C process: `I2C_` message 0 RD08 / 1 WR08; data0 = port << 24 | address << 14 | register (and bit 8 = sync for
WR08); data1 = value.

### 15.6 Thermal and fans

- Temperature: if fuse `0x1a8` == 1, the internal sensor is calibrated: at init `mask(0x020008, 0x80008000, 0x80000000)`,
  `mask(0x02000c, 0x80000003, 0)`, wait 20 ms; temperature in degrees C = `rd32(0x020400)`. If the fuse is not 1 there
  is no usable internal sensor (use an external I2C sensor from the VBIOS).
- Fan tachometer (GT215 style, GF100-GF116): `mask(0x00e720, 3, 2)`; with a tach GPIO: `0x00e724 = crystal * 1000`
  (one-second window), `mask(0x00e720, 0x001f0000, line << 16)`, `mask(0x00e720, 1, 1)`; then `mask(0x00e720, 2, 0)`.
  RPM = `(0x00e728 & 0xffff) * 60 / 2` when 0x00e720 bit 0 is set. GF117/GF119: the tach line goes into
  `mask(0x00d79c, 0xff, line)` instead of 0x00e720 bits 20:16.
- Fan PWM, GT215 style: as NV50 ([NV50Tesla.md](NV50Tesla.md)).
- Fan PWM, GF117/GF119: the GPIO line's control `0x00d610 + line*4`: bits 7:6 must be 0 or 1 (normal or special),
  bits 4:0 select the PWM: 0x19 = PWM 1, 0x1c = PWM 0, 0x00 or 0x1e = PTHERM PWM (index 2). PWM 0/1: enable with
  `mask(0x00d610 + line*4, 0xc0, 0x40)`; divider `0x00e114 + i*8`, duty `0x00e118 + i*8` (write duty `| 0x80000000`);
  clock = crystal * 1000 / 20 Hz. PTHERM PWM: divider `0x0200d8` bits 12:0 (keep the high bits), duty `0x0200dc` bits
  12:0 (write duty `| 0x40000000`); clock = crystal * 1000 / 10 Hz. Duty cycle = duty / divider.
- Thermal protection (shutdown/throttle) is configured by the VBIOS; nouveau only polls the temperature on Fermi.

### 15.7 GPIO, I2C and AUX

- GF100-GF116 use the G94 GPIO/I2C/AUX units described in [NV50Tesla.md](NV50Tesla.md).
- GF117/GF119 GPIO: 32 lines, control `0x00d610 + line*4`: bit 12 = output value, bit 13 = output disable (1 = input),
  bit 14 = input value; after changing write `mask(0x00d604, 1, 1)` (latch). Reset from the DCB GPIO table: entry bits
  5:0 line, bit 7 default state, bits 15:8 function, bits 23:16 written to `0x00d610 + line*4` bits 7:0, bits 28:24 (if
  non-zero, n) select `0x00d740 + (n-1)*4` whose bits 7:0 receive the line (input routing).
- GF117/GF119 I2C bit-banging: port d at `0x00d014 + d*0x20`: bit 0 SCL out, bit 1 SDA out, bit 4 SCL in, bit 5 SDA in;
  write 7 to release both lines. AUX channels and the pad switch (I2C or AUX mode) follow the G94 layout at
  `0x00e4c0 + ch*0x50` and `0x00e500` (see [NV50Tesla.md](NV50Tesla.md)). GF119 uses the same AUX registers and the
  same transfer routine as G94 (`i2c/auxgf119.c` calls the G94 transfer code); the only difference nouveau makes is that
  GF119 AUX channels accept address-only transactions. GF119 has 4 AUX channels with interrupts through 0x00e068/0x00e06c
  as on G94 (`i2c/gf119.c`); nouveau's GF117 I2C has no AUX interrupt support (`i2c/gf117.c`), in line with GF117 having
  no display outputs (section 12).

## 16. Quirks and workarounds

- **PGRAPH context-switch-timeout recovery** uses a forced MMU fault (section 10.11); the resulting MMU fault interrupt
  must be recognised by `0x002a30 + e*4` bit 8 and not treated as a real fault.
- **Fault clear** (0x00262c) must be written with the value just read; writing 0xffffffff is not what nouveau does.
- **PBDMA EMPTY_SUBC** is the path for software methods; do not treat it as an error when the subchannel's object is the
  software class.
- **GF108** needs `0x405a14 = 0x80000000` during PGRAPH init.
- **MSI re-arm**: after every interrupt write the PCI MSI re-arm register (section 4.2), or no further interrupts arrive.
- **ICMD GO_IDLE**: when an ICMD bundle address has `(address & 0xffff) == 0xe100`, wait for PGRAPH idle before the next.
- **PGRAPH idle check**: read 0x400700 before PFIFO's engine status, or the status is stale.
- **Golden context with the built-in firmware** is saved by faking a channel-switch interrupt (`0x409000 = 0x100`) with
  "next channel valid" cleared.
- **ZBC slot 0** is reserved (means "no ZBC"); allocate from 1.
- **BAR2 halve** (`NvBar2Halve`, off by default): nouveau can build the BAR2 VM over half the BAR2 window and then sets
  bit 30 of 0x001714 (`0x80000000 | 0x40000000 | instance >> 12`). The same code path is used on Turing (`bar/tu102.c`).
  envytools names bit 30 of the BAR binding registers `UNK30` and nouveau gives no reason, so what the bit changes in the
  hardware is unknown (section 19). A driver should leave it clear and map the full window.
- **Alpha/beta table** has no entries for TPC counts 3, 5, 6, 9, 10, 12 and 13; nouveau falls back to a linear guess.
- **nouveau's GDDR5 reclock code** (ramgf100) assigns its `r_0x137310` register object twice, first with address
  0x137300 and then with 0x137310, and never initialises the `r_0x137300` object; the script's reads and writes of
  0x137300 therefore go through an uninitialised register object (a source defect; do not copy: program 0x137300
  itself).
- **GRAPH_UNITS** packs the ROP count at bit 32; Mesa takes `value >> 8` into a 16-bit field, which drops it. Consumers
  must mask bits 31:8 for the TPC count.
- **Mesa's GOB comment** draws the sector arrangement differently from what its code does; this document follows the
  code (section 9.4).
- **Tiled depth (FermiZS)**: the low-level GOB arrangement of depth/stencil kinds is described by no source; access
  depth surfaces through a mapping with their own kind, which hides it (section 9.4).
- **Thermal sensor** needs fuse 0x1a8 == 1; otherwise the internal reading is invalid.

## 17. Kernel-to-user interface

TheoryCraftOS defines its own interface; the reference (what Mesa's nouveau drivers expect) is the Linux nouveau DRM
interface (`include/uapi/drm/nouveau_drm.h`). The facts a user-mode 3D driver needs from the kernel, whatever the
interface:

- Chip identity (chipset from BOOT0, PCI IDs), VRAM size, BAR1 size, a PTIMER read.
- GRAPH_UNITS: `gpc_nr | tpc_total << 8 | rop_nr << 32` (gpc_nr = `0x409604 & 0x1f`, rop_nr = `(0x409604 >> 16) & 0x1f`,
  tpc_total = sum of `GPC_UNIT(g, 0x2608)`). Mesa sizes the local-memory area from it.
- Classes available per chip (section 1.4) and a channel with the 3D, compute, 2D, M2MF and copy objects bound.
- Buffer objects with a placement (VRAM, GART/system), a memory kind for tiling/compression (section 9.3) and a tile
  mode, mapped into the channel's GPU VM; CPU mappings through BAR1.
- Submission of push buffers (GPFIFO entries) with fences, and waiting on a fence.
- ZBC table management (FERMI_A ZBC_COLOR/ZBC_DEPTH, section 11.8).

nouveau's ioctls (`DRM_COMMAND_BASE + n`): 0x00 GETPARAM, 0x02 CHANNEL_ALLOC, 0x03 CHANNEL_FREE, 0x07 NVIF, 0x08/0x09
SVM_INIT/SVM_BIND, 0x10 VM_INIT, 0x11 VM_BIND, 0x12 EXEC, 0x13 GET_ZCULL_INFO, 0x40 GEM_NEW, 0x41 GEM_PUSHBUF, 0x42
GEM_CPU_PREP, 0x43 GEM_CPU_FINI, 0x44 GEM_INFO (0x01, 0x04-0x06 deprecated).

- GETPARAM IDs: 3 PCI vendor, 4 PCI device, 5 bus type, 8 FB size, 9 AGP size, 11 chipset ID, 12 VM VRAM base
  (deprecated, returns 0), 13 GRAPH_UNITS, 14 PTIMER time, 15 HAS_BO_USAGE, 16 HAS_PAGEFLIP, 17 EXEC_PUSH_MAX, 18 VRAM BAR
  size, 19 VRAM used, 20 HAS_VMA_TILEMODE.
- CHANNEL_ALLOC: in fb/tt ctxdma handles (unused on Fermi), out channel ID, push-buffer domains, notifier handle, up to
  8 subchannel (handle, class) pairs.
- GEM_NEW: size, alignment, domain (CPU 1, VRAM 2, GART 4, MAPPABLE 8, COHERENT 0x10, NO_SHARE 0x20) and `tile_flags`:
  on Fermi the memory kind is `(tile_flags & 0xff00) >> 8`; NONCONTIG = 8; compression is implied by the kind.
- GEM_PUSHBUF (legacy submission): a buffer list (with read/write domains), relocations (LOW 1, HIGH 2, OR 4) and up to
  512 pushes (handle, offset, length; bit 23 of the length = NO_PREFETCH, matching GPFIFO entry bit 31). The kernel writes
  one GPFIFO entry per push and returns a fence through the suffix words.
- GEM_CPU_PREP: wait for the GPU to finish with a buffer (NOWAIT 1, WRITE 4).
- VM_INIT/VM_BIND/EXEC: the newer interface where user space manages its own GPU VA space and submits pushes by address.
  The most pushes per EXEC call is EXEC_PUSH_MAX = `ib_max / 2 - 1` with `ib_max = 0x2000 / 8 - 1` = 1023, so 510
  (half the GPFIFO ring, keeping one entry for the fence).

## 18. Implementation checklist

1. Identify the chip from BOOT0 and pick the per-chip unit set (section 1); fix endianness through BOOT1.
2. Map BAR0; enable PCIe features and MSI, and re-arm MSI on every interrupt (section 4).
3. Run DEVINIT from the VBIOS if the card was not POSTed ([VideoBios.md](VideoBios.md)); read the crystal (1.3).
4. PMC: enable all units, set up the interrupt tree (14.1); PBUS, PRIVRING (7.3), PTIMER (7.4).
5. Size VRAM and partitions, init LTC and compression tags (9.6, 9.7).
6. Instance memory and BAR1/BAR2 page tables, BAR flush (9.5).
7. MMU: page tables with big (128 KiB) and small (4 KiB) pages, kinds, TLB invalidation (9.2, 9.3).
8. PFIFO: USERD area in BAR1, PBDMA assignment, runlist, interrupts (10.2-10.8).
9. Copy engines: Falcon firmware load and start (8.1, 8.5); CE classes.
10. PGRAPH: read GPC/TPC/ROP counts, compute tiles, allocate global buffers, init sequence and lists (7.6), ZBC (11.8),
    load FECS/GPCCS firmware and read the context size (8.2-8.4).
11. Per channel: instance block, RAMFC, VM, USERD; PGRAPH context with patch list; first channel builds the golden
    context (11.2, 11.3).
12. Submission: GPFIFO entries, GP_PUT, semaphores and non-stall interrupts for fences (10.5-10.10).
13. Interrupt handlers for PFIFO, PBDMA, PGRAPH (with traps), MMU faults, LTC, PRIVRING, PBUS, PTIMER (14).
14. Error recovery: channel kill, engine reset, context-switch timeout (10.11, 7.7).
15. Software methods: vblank semaphore, 0x1528 (10.9, 14.4).
16. Display through EVO ([DisplayEvo.md](DisplayEvo.md)).
17. Thermal sensor, fan control, voltage GPIOs (15.4, 15.6); PMU firmware with queues if reclocking is wanted (15.5).
18. Video engines only with NVIDIA's firmware (13.3).
19. User interface: buffer objects with kinds, channel with classes, submission and fences, GRAPH_UNITS, ZBC (17).
20. Verify: run Mesa's nvc0 driver (or an equivalent) on GF100, GF108 and GF119 class hardware; check traps and MMU
    faults stay silent.

## 19. Open gaps

Every entry says what is unknown, where it was looked for (nouveau, Mesa, mesa-amber, libdrm, igt, envytools, nvgpu,
NVIDIA's open kernel modules and documentation repository, linux-firmware headers), and the experiment that would settle
it. The entries are grouped by what closing them needs. No statement in this document or its companions is marked
(unverified); the uncertain ones are listed here.

### Not needed by a driver (hardware internals)

A driver works without knowing these: it writes the values the sources write, or never uses the feature.

- **PMC 0x000260-0x000274.** envytools knows only that these six single-bit registers relate to the PFIFO engines;
  nouveau toggles 0x000260 around firmware loads (section 15.1), and a driver does the same. No other source names them.
  Experiment: on a GF100-class board, leave 0x000260 at 1 during a FECS firmware upload and golden-context generation (and
  separately at 0 afterwards), and see which step fails or which engine stops responding; repeat for 0x000264-0x000274.
- **RAMFC 0x054 (value 2) and 0x0b8 (0xf8000000).** nvgpu calls 0x054 PB_FETCH and envytools IB_ENTRY_LOW; neither says
  what 2 selects. 0x0b8 is envytools' UNKB8 and nouveau writes its reset value. A driver writes nouveau's values
  (section 10.3). Experiment: create channels with 0x054 = 0, 1, 2, 3 and compare GPFIFO fetch behaviour; for 0x0b8 read
  the PBDMA register back while a channel runs and try the writable bits 6:0.
- **Low-level GOB arrangement of depth/stencil kinds ("FermiZS").** Not described anywhere; not needed when the surface
  is accessed through a mapping with its own kind, or copied by the copy or 2D engine (section 9.4). Experiment: write a
  known pattern through a BAR1 mapping with a Z kind, then read the same pages through a kind-0 mapping or PRAMIN.
- **BAR binding bit 30 (0x001714 "halve").** envytools: UNK30; nouveau: an option (`NvBar2Halve`, off by default) that
  halves the BAR2 VM and sets the bit. A driver leaves it clear. Experiment: set the bit with a full-size BAR2 VM and
  test which half of the window still translates.
- **Double BAR flush (section 9.5).** nouveau flushes twice after BAR writes and says it does not know why; a driver
  repeats the double flush.

### No public source

Nothing public answers these; the driver-side handling given in the document (mask, log, fall back) is enough to run.

- **PBFB and PFFB interrupts (PMC bits 13 and 27, section 14.6).** envytools gives only the summary registers
  0x100c78 and 0x000180; the PBFB status registers and all reasons are "to be written" there and absent elsewhere
  (nvgpu and NVIDIA's open modules cover only later chips with a different FB unit). Experiment: unmask the bits,
  provoke memory errors (access beyond the end of VRAM through a pitch mapping, ECC errors on a Tesla/Quadro board) and
  read the PBFB register space `0x110000 + p*0x1000` for changed words.
- **PCOUNTER signal meanings.** The register layout is known (section 13.5); many signal numbers in envytools are marked
  unknown. Experiment: run known workloads (pure fill, pure texture, compute) and see which signals count.
- **Trap bit 8 of 0x400108 (0x407020).** envytools defines SKED only from GK104; nouveau's decoding with Kepler names is
  shared code. A driver masks it on Fermi (section 14.4). Experiment: keep the trap enabled while running compute
  programs that violate the Kepler conditions and see whether bit 8 ever fires on Fermi.
- **Alpha/beta tables for 3, 5, 6, 9, 10, 12 and 13 TPCs.** Only nouveau has these tables, and only for the other counts;
  envytools, nvgpu and NVIDIA's open modules have none for Fermi. nouveau's linear fallback works. Experiment: on a board
  fused to one of these counts, read 0x406800/0x406c00 after NVIDIA's own driver has initialised the GPU (or read them
  out of its golden context), and compare with the fallback.

### Needs a hardware test

The behaviour below is documented by a source, but only hardware can confirm it.

- **PCI IDs 0x109a and 0x109b** are GF110 by envytools' range and per-ID list but GF100 by pci.ids
  ([NVC0Fermi.Tables.md](NVC0Fermi.Tables.md)); a driver uses BOOT0 in any case (section 1.2). Read BOOT0 on such a board.
- **Built-in FECS firmware and methods 0x38/0x39 (section 8.3).** From the firmware source: E_BAD_COMMAND and a host
  timeout. Send 0x38 once and check CC_SCRATCH[5] = 0x00380001.
- **Falcon port attribute bits 5:4 and 9:8 (section 8.1).** Taken from the matching layout of NVIDIA's later FBIF
  headers (L2 eviction class). Compare L2 hit counts for a falcon DMA load with the values 0, 1 and 2.
- **Mixed-density VRAM (section 9.6).** nouveau places the upper region at `common + 8 GiB` and envytools names the
  MEM_SPLIT_ENABLE bit; the controller's address formula is not stated. Test on a board with unequal partitions (for
  example a 1.5 GiB or 768 MiB GF114/GF116 card): write through the upper region and read back through PRAMIN.
- **GDDR5 training patterns (section 9.8).** nouveau loads the 12 patterns four times over the 48 entries. Run training
  with these patterns on a GDDR5 board and check the training status bits in 0x110974.
- **Memory reclocking (sections 9.8 and 15.5).** nouveau's `ramgf100.c` sequence, not enabled by default and with the
  defect noted in section 16, has to be ported and tried on each memory type (DDR3 and GDDR5 boards).
- **MME LOAD_SET_MADDR and the method-increment width (section 11.7).** envytools says assignment 5 loads the next
  parameter into dst and the increment is 6 bits wide (its MACRO register 0x404438 also holds an 18-bit MADDR field);
  Mesa's simulator says dst = result and 4 bits. Run a macro using assignment 5 and an increment of 0x10 and dump the
  method stream (for example through the method shadow 0x404488/0x40448c).
- **GPC clock versus shader clock (section 15.2).** nouveau reports half the GPC clock as "core". Run a timed ALU-bound
  shader of known instruction count and compare the achieved rate with the GPC PLL frequency.
- **Non-stall interrupts through 0x002528 and 0x000644 (section 14.1).** envytools' routing register has never been used
  by nouveau. Set bit 31 in 0x002528 and bit 8 in 0x000644, release a semaphore with NON_STALL_INTERRUPT, and check that
  0x000104 bit 8 rises while 0x000100 stays clear.
- **GF117 display (section 12).** envytools lists no heads; nouveau creates a GF119 display unless fuse 0x022500 bit 0
  is set. Read 0x022500, 0x612004 and 0x022448 on a GF117 board.
- **GF117 PMU (section 13.4).** nouveau has no PMU for GF117; envytools puts GF117 in the GF119 subfamily (PDAEMON v3).
  Load nouveau's `gf119.fuc4` PMU image on a GF117 and check that the queues of section 15.5 come up.
- **Video stage ordering on one channel** ([NVC0Fermi.Video.md](NVC0Fermi.Video.md), sections 3 and 6): envytools'
  puller description says the puller waits for the previous engine on an engine change, with its own note that this is
  unverified; the test is given there.
- **Hardware use of TEXHEADV2** ([NVC0Fermi.TextureHeaders.md](NVC0Fermi.TextureHeaders.md)): Mesa uses it on Fermi and
  envytools says the bit should always be set on G84 and later; a texture with a restricted view mip range would confirm
  that word 7 is honoured.
- **CE firmware TILE_MODE depth (section 13.1).** A 3D copy with block depth 1 and 2 through nouveau's CE firmware,
  checked against the 2D engine or CPU de-tiling.
- Nothing in this document was checked on real hardware by its author; it is derived from the sources in section 2.

### Covered by other documents

- Display programming (modes, EVO channels, output routing, link training, the GF119-style registers) is in
  [DisplayEvo.md](DisplayEvo.md), which covers both the GT215-style and the GF119-style display used by Fermi (its
  section 1.3 gives the 0x610184 and 0x612004/0x022448 capability masks); the VBIOS tables are in
  [VideoBios.md](VideoBios.md).

Not a gap but a limit: the NVIDIA copy-engine firmware interface (`cl90b5.h` layout) cannot be used with the firmware in
the sources (section 13.1).
