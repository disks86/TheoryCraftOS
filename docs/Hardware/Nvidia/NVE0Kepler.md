# NVIDIA NVE0 family (Kepler: GK104, GK106, GK107, GK110, GK110B, GK208, GK208B)

Kepler is the second generation of the "Fermi-style" NVIDIA GPU: the PGRAPH unit layout, the FECS/GPCCS context-switch falcons, the
GPFIFO channel model and the MMU format all continue from Fermi ([NVC0Fermi.md](NVC0Fermi.md)). What Kepler changes, and what this
document concentrates on, is:

- a new host (PFIFO): per-channel control registers in a 4096-entry table, explicit runlists per engine, PBDMA units, the
  device-information table (PTOP) that enumerates engines, and (GK110 and later) channel groups (TSGs);
- the PGRAPH generation for the GK1xx parts (new context layout, SKED, PPC units, KEPLER_A/B and KEPLER_COMPUTE_A/B classes with the
  queue meta data (QMD) launch model);
- a new clock tree (`0x137000` block), PWM voltage control and the PMU-driven memory reclock;
- three copy engines (KEPLER_DMA_COPY_A) instead of the Fermi PCOPY pair.

Shared material is not repeated here. See [NVC0Fermi.md](NVC0Fermi.md) for the Fermi base, [MaxwellPascal.md](MaxwellPascal.md) for
the successors, [Falcon.md](Falcon.md) for the falcon microcontroller, [VideoBios.md](VideoBios.md) for the VBIOS tables and devinit
scripts, [DisplayEvo.md](DisplayEvo.md) for the display engine, [MemoryAndFifo.md](MemoryAndFifo.md) for the shared MMU/FIFO
concepts, [ShaderIsa.md](ShaderIsa.md) for the SM30/SM35 instruction set, [GspRm.md](GspRm.md) for the GSP path (not used on Kepler)
and [Tegra.md](Tegra.md) for GK20A (the Tegra K1 GPU).

Companion files:

| File | Content |
|---|---|
| [NVE0Kepler.GrInit.md](NVE0Kepler.GrInit.md) | PGRAPH mmio init lists per chip, PGRAPH and FB BLCG clock-gating lists |
| [NVE0Kepler.GrContext.md](NVE0Kepler.GrContext.md) | Golden context lists per chip: hub/gpc/zcull/tpc/ppc register lists, icmd bundles, method defaults |
| [NVE0Kepler.Methods3D.md](NVE0Kepler.Methods3D.md) | KEPLER_A (0xa097) methods, KEPLER_B (0xa197) differences |
| [NVE0Kepler.MethodsOther.md](NVE0Kepler.MethodsOther.md) | GPFIFO host methods (0xa06f/0xa16f), compute (0xa0c0/0xa1c0), inline-to-memory (0xa040/0xa140), copy (0xa0b5), QMD layout |
| [NVE0Kepler.PciIds.md](NVE0Kepler.PciIds.md) | PCI device IDs and product names |
| [NVE0Kepler.Video.md](NVE0Kepler.Video.md) | Video engines (MSVLD, MSPDEC, MSPPP, MSENC) and the VP5 decode protocol: firmware interface, picture-parameter structures, submission order |
| [NVE0Kepler.MemoryReclock.md](NVE0Kepler.MemoryReclock.md) | GDDR5 and DDR3 memory reclock: VBIOS inputs, PLL calculation, mode registers, the full MEMX script in order |

## 1. Scope and identification

### 1.1 Chips

| Chip | PMC_BOOT_0 chipset (bits 28:20) | Family code | 3D class | Compute class | GPFIFO class | Notes |
|---|---|---|---|---|---|---|
| GK104 | 0x0e4 | NVE4 | KEPLER_A 0xa097 | KEPLER_COMPUTE_A 0xa0c0 | 0xa06f | 4096 channels, no TSG in runlist |
| GK106 | 0x0e6 | NVE6 | KEPLER_A 0xa097 | KEPLER_COMPUTE_A 0xa0c0 | 0xa06f | as GK104 |
| GK107 | 0x0e7 | NVE7 | KEPLER_A 0xa097 | KEPLER_COMPUTE_A 0xa0c0 | 0xa06f | as GK104 |
| GK20A | 0x0ea | NVEA | KEPLER_C 0xa297 (envytools `docs/hw/graph/intro.rst`: GK20A only) | KEPLER_COMPUTE_A 0xa0c0 (envytools) | | Tegra K1, see [Tegra.md](Tegra.md); not covered here |
| GK110 | 0x0f0 | NVF0 | KEPLER_B 0xa197 | KEPLER_COMPUTE_B 0xa1c0 | 0xa16f | TSG runlist entries, 2 PPCs per GPC |
| GK110B | 0x0f1 | NVF1 | KEPLER_B 0xa197 | KEPLER_COMPUTE_B 0xa1c0 | 0xa16f | own GR init list and token limit |
| GK208B | 0x106 | NV106 | KEPLER_B 0xa197 | KEPLER_COMPUTE_B 0xa1c0 | 0xa06f | as GK208 |
| GK208 | 0x108 | NV108 | KEPLER_B 0xa197 | KEPLER_COMPUTE_B 0xa1c0 | 0xa06f | 1024 channels, TSG runlist entries as GK110 but the GPFIFO_A channel class, gk20a-style MC, fuc5 PMU |

The Linux driver groups chipsets by `chipset & 0x1f0`: 0x0e0, 0x0f0 and 0x100 are all the "NV_E0" card type. The 0x100 group also
contains no other Kepler parts; GM107 (0x117) and later are Maxwell ([MaxwellPascal.md](MaxwellPascal.md)).

Per-chip block versions (what differs between the chips; the rest is identical across the family):

| Block | GK104/106/107 | GK110 | GK110B | GK208/GK208B |
|---|---|---|---|---|
| BAR | gf100 | gf100 | gf100 | gf100 |
| Clock | gk104 | gk104 | gk104 | gk104 |
| Devinit (VBIOS scripts) | gf100 | gf100 | gf100 | gf100 |
| FB / RAM | gk104 | gk110 (same BLCG list as gk104 except two values, section 15.5) | gk110 | gk110 |
| GPIO | gk104 | gk104 | gk104 | gk104 |
| I2C / AUX | gk104 | gk110 (auto-DPCD bit) | gk110 | gk110 |
| Instance memory | nv50 (PRAMIN window) | nv50 | nv50 | nv50 |
| LTC (L2) | gk104 | gk104 | gk104 | gk104 |
| MC (interrupt routing) | gk104 | gk104 | gk104 | gk20a |
| MMU | gk104 | gk104 | gk104 | gk104 |
| PCIe | gk104 | gk104 | gk104 | gk104 |
| PMU | gk104 | gk110 | gk110 | gk208 |
| PRIV ring | gk104 | gk104 | gk104 | gk104 |
| Thermal | gk104 | gk104 | gk104 | gk104 |
| Timer | nv41 | nv41 | nv41 | nv41 |
| PTOP | gk104 | gk104 | gk104 | gk104 |
| Voltage | gk104 | gk104 | gk104 | gk104 |
| Copy engines | 3 x gk104 | 3 x gk104 | 3 x gk104 | 3 x gk104 |
| Display | gk104 | gk110 | gk110 | gk110 |
| FIFO | gk104 | gk110 | gk110 | gk208 |
| GR | gk104 | gk110 | gk110b | gk208 |
| MSPDEC / MSVLD / MSPPP | gk104 / gk104 / gf100 | same | same | same |

### 1.2 Identification registers

| Register | Offset | Meaning |
|---|---|---|
| PMC_BOOT_0 | 0x000000 | bits 28:20 chipset (mask 0x1ff00000); bits 7:0 revision. Kepler: chipset & 0x1f0 is 0x0e0, 0x0f0 or 0x100 |
| PMC_BOOT_1 | 0x000004 | endianness: reads 0x00000000 when the register interface is little-endian, 0x01000001 when big-endian; write 0x01000001 to swap |
| Strap | 0x101000 | crystal select, bits 0x00400040: 0x00000000 = 13500 kHz, 0x00000040 = 14318 kHz, 0x00400000 = 27000 kHz, 0x00400040 = 25000 kHz |

Identify the chip from PMC_BOOT_0, never from the PCI device ID. The PCI IDs and marketing names are in
[NVE0Kepler.PciIds.md](NVE0Kepler.PciIds.md); vendor 0x10de, class 0x0300 (VGA) or 0x0302 (3D).

### 1.3 Revisions

No revision-specific workaround keyed on PMC_BOOT_0 bits 7:0 exists in the sources for Kepler. Differences are per chipset only
(section 16).

## 2. Sources

Linux (`drivers/gpu/drm/nouveau/`, commit 21eda3ea, 7.4-rc7):

- `nvkm/engine/device/base.c` (chip tables, identification, crystal), `nvkm/engine/device/pci.c` (PCI IDs)
- `nvkm/subdev/top/gk104.c`; `nvkm/subdev/mc/gk104.c`, `gf100.c`, `gk20a.c`, `nv04.c`, `nv50.c`, `gt215.c`, `base.c`
- `nvkm/engine/fifo/gk104.c`, `gk110.c`, `gk208.c`, `gf100.c`, `runl.c`, `base.c`, `nv50.c`, `chan.c`
- `nvkm/engine/gr/gf100.c`, `gf100.h`, `gk104.c`, `gk104.h`, `gk110.c`, `gk110b.c`, `gk208.c`, `gf108.c`, `gf117.c`, `gf119.c`,
  `ctxgf100.c`, `ctxgf108.c`, `ctxgf117.c`, `ctxgf119.c`, `ctxgk104.c`, `ctxgk110.c`, `ctxgk110b.c`, `ctxgk208.c`
- `nvkm/engine/ce/gk104.c`; `nvkm/engine/mspdec/gk104.c`, `gf100.c`, `base.c`; `nvkm/engine/msvld/gk104.c`, `gf100.c`, `base.c`;
  `nvkm/engine/msppp/gf100.c`, `base.c`; `nvkm/engine/falcon.c`
- `nvkm/engine/disp/gk104.c`, `gk110.c`
- `nvkm/subdev/clk/gk104.c`, `pllgt215.c`; `nvkm/subdev/volt/gk104.c`
- `nvkm/subdev/therm/gk104.c`, `gk104.h`, `gf119.c`, `gt215.c`, `gf100.c`, `g84.c`, `base.c`
- `nvkm/subdev/pmu/gk104.c`, `gk110.c`, `gk208.c`, `gt215.c`, `gf100.c`, `memx.c`, `base.c`, `fuc/os.h`
- `nvkm/subdev/fb/gk104.c`, `gk110.c`, `gf100.c`, `ramgk104.c`, `ramfuc.h`, `ramgf100.c`, `ramgf108.c`
- `nvkm/subdev/ltc/gk104.c`, `gf100.c`, `base.c`
- `nvkm/subdev/mmu/gk104.c`, `gf100.c`, `vmmgk104.c`, `vmmgf100.c`
- `nvkm/subdev/privring/gk104.c`; `nvkm/subdev/pci/gk104.c`, `gf100.c`, `g84.c`, `nv40.c`
- `nvkm/subdev/gpio/gk104.c`, `gf119.c`; `nvkm/subdev/i2c/gk104.c`, `gk110.c`
- `nvkm/subdev/bar/gf100.c`, `g84.c`; `nvkm/subdev/instmem/nv50.c`; `nvkm/subdev/timer/nv41.c`, `nv04.c`
- `include/nvif/class.h`, `include/nvkm/subdev/therm.h`, `include/uapi/drm/nouveau_drm.h`, `nouveau_abi16.c`

Mesa (commit 3a97c266):

- `src/nouveau/headers/nvidia/classes/cla097.h`, `cla197.h`, `cla097tex.h`, `cla097sph.h`, `cla0c0.h`, `cla1c0.h`, `cla0c0qmd.h`,
  `cla1c0qmd.h`, `cla040.h`, `cla140.h`, `cla0b5.h`, `cla06f.h`, `cla16f.h`, and `cl9097tex.h` for the comparison with Fermi
- `src/gallium/drivers/nouveau/nvc0/nve4_compute.c`, `nve4_compute.h`, `nvc0_screen.c`, `qmda0c0.c`
- `src/nouveau/vulkan/nvk_physical_device.c`, `nvk_device.c`, `nvk_shader.c`, `nvk_cmd_draw.c`, `nvk_image.c`
- `src/nouveau/nil/tiling.rs`

Other sources (each fact from them names its source where it is used):

- envytools (`envytools/rnndb` and `envytools/docs/hw`): `rnndb/fifo/gf100_pfifo.xml` (PBDMA, semaphore state), `rnndb/bus/ptimer.xml`
  and `docs/hw/bus/ptimer.rst` (PTIMER clock source), `docs/hw/bus/pmc.rst` (0x000260), `rnndb/bus/pci.xml` (config 0x41c,
  0x08c040, 0x08c1c0), `rnndb/display/g80_pdisplay.xml` (HDMI block at 0x690000), `rnndb/pm/ptherm.xml` (thermal interrupts
  and slowdown), `rnndb/memory/gf100_pbfb.xml` and `nv_pfb.xml` (PBFB register names), `docs/hw/fifo/puller.rst` (semaphore
  acquire conditions), `docs/hw/graph/intro.rst` (class lists per chip), `docs/hw/vdec/pvenc.rst` and
  `docs/nvrm/rnndb/nvrm_object.xml` (MSENC), `docs/hw/pciid.rst` (PCI ID ranges). envytools is reverse-engineered like nouveau;
  where it and an NVIDIA header disagree, the NVIDIA header is followed.
- NVIDIA nvgpu (the Tegra GPU driver, `drivers/gpu/nvgpu`): register headers `include/nvgpu/hw/gk20a/hw_pbdma_gk20a.h`,
  `hw_ram_gk20a.h`, `hw_gmmu_gk20a.h`, `hw_ctxsw_prog_gk20a.h`, `hw_gr_gk20a.h`, `hw_bus_gk20a.h`, and
  `include/nvgpu/hw/gp106/hw_xp_gp106.h`, `hw_xve_gp106.h`; code `gk20a/fifo_gk20a.c`, `gk20a/gr_gk20a.c`, `gk20a/gk20a.c`,
  `common/fifo/channel.c`, `common/xve/xve_gp106.c`, `os/linux/module.c`. GK20A is the Tegra K1 Kepler GPU, so its headers
  describe the same PFIFO, MMU, RAMIN and context-switch formats as the discrete Kepler chips.
- NVIDIA open-gpu-doc (`nvidia-open-gpu-doc`): `manuals/volta/gv100/dev_ram.ref.txt`, `dev_pbdma.ref.txt`, `dev_nv_xve3g_fn0.ref.txt`, `manuals/turing/tu104/dev_ram.ref.txt`
  (later-generation definitions of the same fields, used where the Kepler headers give only positions), and the VBIOS
  specifications "Memory Clock Table" and "Memory Tweak Table".
- NVIDIA open-gpu-kernel-modules: `src/common/inc/swref/published/kepler/gk104/dev_timer.h`,
  `src/common/inc/swref/published/turing/tu102/dev_nv_xve.h`, and `src/common/unix/nvidia-3d/src/nvidia-3d-kepler.c`,
  `nvidia-3d-init.c` (version 535.113.01; SET_SPA_VERSION).

## 3. Hardware overview

```
               PCIe x16 (gen 1/2/3)
                     |
   BAR0 (MMIO 16 MiB)  BAR1 (VRAM aperture, through BAR1 VM)  BAR3 (PRAMIN/instance aperture, through BAR2 VM)
                     |
   +-----------------+-------------------------------------------------------------------------+
   | PMC (0x000000)  PBUS (0x001000)  PTOP (0x022400)  PFIFO host (0x002000) + PBDMA (0x040000) |
   | PTIMER (0x009000) PTHERM (0x020000) PCLOCK (0x137000) PMU falcon (0x10a000)                 |
   | GPIO/I2C/AUX (0x00d000-0x00e7ff)  PRIV ring (0x120000)  PCIe mirror (0x088000)              |
   |                                                                                            |
   | PGRAPH (0x400000):  FE/PD/DS/SKED/CWD/SCC (hub)   FECS falcon (0x409000)                    |
   |        GPC 0..n (0x500000 + g*0x8000, broadcast 0x418000): GPCCS falcon, GPM, SETUP, ZCULL,  |
   |             PPC (PES, CBM, WWDX) x1 or x2, TPC 0..m (SM/MP, TEX, L1C, PE)                    |
   |        ROP units (0x410000 + r*0x400)                                                       |
   | Copy engines CE0/CE1/CE2 (0x104000 + i*0x1000)                                              |
   | Video: MSVLD (0x084000), MSPDEC (0x085000), MSPPP (0x086000) falcons                         |
   | PDISP (0x610000)                                                                           |
   | MMU/PFB (0x100000), LTC/L2 (0x140000-0x17ffff), FBPA memory controllers (0x110000)          |
   +--------------------------------------------------------------------------------------------+
```

- The host (PFIFO) fetches GPFIFO entries from each channel, PBDMA units decode push-buffer methods and route them to engines.
  Each engine has a runlist; the scheduler switches channels on each runlist and asks the engine's context-switch logic (FECS for
  PGRAPH) to save and restore engine state in the channel's context buffer.
- PGRAPH is split into a hub (front end, primitive distributor, SKED compute scheduler, CWD work distributor) and GPCs. Each GPC
  holds TPCs (one SMX each on Kepler; the "MP" registers address it) and one or two PPCs (attribute/primitive engines shared by a
  set of TPCs). Floorswept (disabled) units are visible through counts and masks (section 7.6).
- All engines share one virtual memory system per channel (page directory in the channel instance block), backed by VRAM or
  system memory through the L2 cache (LTC).
- The PMU falcon runs nouveau's own firmware and executes the memory reclock scripts (MEMX) with precise timing.

## 4. Bus resources

| Resource | Use |
|---|---|
| BAR0 | 16 MiB MMIO register space. All register offsets in this document are BAR0 offsets |
| BAR1 | VRAM aperture. Accesses are translated through the BAR1 virtual address space, whose instance block is set in 0x001704 |
| BAR2/BAR3 | Second aperture (64-bit BAR pair, reported as BAR3 when BAR1 is 64-bit). Translated through the BAR2 virtual address space (instance block in 0x001714); the driver uses it to map instance memory (channel instance blocks, page tables, USERD) |
| Interrupt | One PCI interrupt (MSI supported). Two trees: stall (leaf 0) and non-stall (leaf 1), section 14 |
| PRAMIN window | BAR0 0x700000-0x7fffff shows 1 MiB of VRAM; 0x001700 = VRAM address >> 16 selects the base |
| Clocks | Crystal (strap, section 1.2); everything else from PLLs in section 15 |
| Resets | PMC_ENABLE (0x000200) engine enable bits, section 15.6 |

BAR1 and BAR2 VM setup:

| Register | Value |
|---|---|
| 0x001704 | BAR1 instance block: 0x80000000 \| (instance address >> 12). Clear bit 31 to disable |
| 0x001714 | BAR2 instance block: 0x80000000 \| (instance address >> 12). Clear bit 31 to disable |
| 0x070000 | BAR flush: write 0x00000001, then wait until bit 1 (0x00000002) reads 0 |

The BAR instance blocks are ordinary channel instance blocks: they carry the page directory base at 0x200 and the address limit
at 0x208 (section 9.4).

## 5. Register reference

This section lists every register the sources touch, grouped by unit. Widths are 32 bits. "RW" registers are read-write, "W1C"
are write-one-to-clear, "RO" read-only. Fields not listed are reserved or unknown; preserve them with read-modify-write.

### 5.1 PMC (master control)

| Offset | Name | Access | Fields and use |
|---|---|---|---|
| 0x000000 | BOOT_0 | RO | section 1.2 |
| 0x000004 | BOOT_1 | RW | endian switch, section 1.2 |
| 0x000100 + leaf*4 | INTR(leaf) | RO | pending interrupt sources, leaf 0 = stall, leaf 1 = non-stall. Bits in table 5.1a |
| 0x000140 + leaf*4 | INTR_EN(leaf) | RW | master enable of a leaf: write 1 to (re)arm, 0 to disarm |
| 0x000640 + leaf*4 | INTR_MASK(leaf) | RW | per-source enable of a leaf (same bit layout as INTR) |
| 0x000200 | ENABLE | RW | engine enable/reset bits, section 15.6. Write 0xffffffff at init |
| 0x000204 | PBDMA_ENABLE | RW | one bit per PBDMA; write 0xffffffff then read back to count PBDMAs |
| 0x000260 | UNK260 | RW | write 0 before uploading falcon code into PGRAPH or PMU, 1 afterwards. envytools (`docs/hw/bus/pmc.rst`) lists 0x260 as the first of six single-bit registers (0x260-0x274, Fermi and later) that it associates with the PFIFO engines, with no further meaning; the function is still unknown (section 19) |

Table 5.1a, PMC interrupt bits (gk104; GK208 uses the same bit positions through gk20a MC, see section 14.1):

| Bit mask | Source |
|---|---|
| 0x00000100 | PFIFO |
| 0x00001000 | PGRAPH (engine bit from PTOP) |
| 0x00002000 | PFB (with 0x08000000) |
| 0x00040000 | PTHERM |
| 0x00100000 | PTIMER |
| 0x00200000 | GPIO / I2C / AUX |
| 0x01000000 | PMU |
| 0x02000000 | LTC |
| 0x04000000 | PDISP |
| 0x08000000 | PFB (with 0x00002000) |
| 0x10000000 | PBUS |
| 0x40000000 | PRIV ring |
| other | engines as given by the PTOP interrupt field (copy engines, video engines, see section 5.3) |

### 5.2 PBUS, PTIMER, PRAMIN

| Offset | Name | Access | Use |
|---|---|---|---|
| 0x001700 | PRAMIN_BASE | RW | VRAM address >> 16 shown at BAR0 0x700000 |
| 0x001704 | BAR1_INST | RW | section 4 |
| 0x001714 | BAR2_INST | RW | section 4 |
| 0x009100 | PTIMER_INTR_0 | W1C | bit 0 alarm |
| 0x009140 | PTIMER_INTR_EN_0 | RW | bit 0 alarm |
| 0x009200 | PTIMER_NUMERATOR | RW | bits 15:0; envytools calls it CLOCK_DIV |
| 0x009210 | PTIMER_DENOMINATOR | RW | bits 15:0; envytools calls it CLOCK_MUL. The counter advances by 32 every tick, and ticks come at source * DENOMINATOR / NUMERATOR; DENOMINATOR must not exceed NUMERATOR, 0 stops the timer |
| 0x009220 | PTIMER_CLOCK_SOURCE | RW | table 5.2a |
| 0x009400 | PTIMER_TIME_0 | RW | bits 31:5 nanoseconds bits 31:5 (bits 4:0 read 0) |
| 0x009410 | PTIMER_TIME_1 | RW | bits 28:0 nanoseconds bits 60:32. Read HI, LO, HI again and retry if HI changed |
| 0x009420 | PTIMER_ALARM_0 | RW | alarm time, bits 31:5 (low 32 bits of the time) |

Table 5.2a, PTIMER_CLOCK_SOURCE (0x009220), from envytools (`rnndb/bus/ptimer.xml`, `docs/hw/bus/ptimer.rst`):

| Bits | Field | Meaning |
|---|---|---|
| 7:0 | INTERNAL_MUL | the internal source is the crystal times (INTERNAL_MUL + 1) / (INTERNAL_DIV + 1); a counter, not a PLL, so it cannot run faster than the PTIMER logic clock |
| 12:8 | INTERNAL_DIV | ptimer.rst gives bits 11:8, the XML 12:8; the nv41 setup writes 0 here |
| 16 | SELECT | 0 internal source (above), 1 external TCLK input |

The nv41 setup (section 7.4) writes m - 1 into INTERNAL_MUL with DIV = 0 and SELECT = 0, so the source is crystal * m. Field
widths of TIME_0/TIME_1/ALARM_0 and the 0x009100/0x009140 alarm bit are confirmed by NVIDIA's published Kepler header
`src/common/inc/swref/published/kepler/gk104/dev_timer.h` (nvidia-open-gpu-kernel-modules); the time is a 56-bit counter in
bits 60:5.

### 5.3 PTOP (device information)

0x022700 + i*4, i = 0..63, read-only. Each word describes part of an engine; bit 31 set means the next word belongs to the same
engine. Bits 1:0 give the word type:

| Type (bits 1:0) | Meaning | Fields |
|---|---|---|
| 0 | not valid | skip |
| 1 | DATA | bits 29:26 instance; bits 23:12 (mask 0x00fff000) register base; if bit 2 set: bits 9:3 MMU fault ID |
| 2 | ENUM | if bit 5: bits 29:26 engine ID; if bit 4: bits 24:21 runlist ID; if bit 3: bits 19:15 interrupt bit; if bit 2: bits 13:9 reset (PMC_ENABLE) bit |
| 3 | ENGINE_TYPE | bits 30:2 engine type |

Engine types:

| Type | Engine | Type | Engine |
|---|---|---|---|
| 0x00 | GR | 0x0c | VIC |
| 0x01 | CE0 | 0x0d | SEC2 |
| 0x02 | CE1 | 0x0e | NVENC0 |
| 0x03 | CE2 | 0x0f | NVENC1 |
| 0x08 | MSPDEC | 0x10 | NVDEC |
| 0x09 | MSPPP | 0x13 | CE (instanced) |
| 0x0a | MSVLD | 0x14 | GSP |
| 0x0b | MSENC | 0x15 | NVJPG |

The interrupt bit (ENUM, bits 19:15) is the bit number in PMC_INTR; the reset bit (bits 13:9) is the bit number in PMC_ENABLE.
The runlist and engine IDs index the FIFO runlist registers and the engine status registers (section 10). Entries also exist for
units without a runlist; types not in the table are ignored.

Engines that are not described with a reset bit use fixed PMC_ENABLE bits: PFIFO 0x00000100, PMU 0x00002000.

### 5.4 PFIFO (host) and PBDMA

| Offset | Name | Access | Fields and use |
|---|---|---|---|
| 0x002100 | INTR | W1C | section 14.3 |
| 0x002140 | INTR_EN | RW | 0x7fffffff at init |
| 0x002254 | USERD_BAR1 | RW | 0x10000000 \| (BAR1 address of the USERD area >> 12) |
| 0x00252c | BIND_ERROR | RO | bits 7:0 error code (section 14.3) |
| 0x00254c | SCHED_ERROR | RO | bits 7:0 code; 0x0a = CTXSW_TIMEOUT |
| 0x00256c | CHSW_ERROR | W1C | write the read value back to clear |
| 0x00259c | MMU_FAULT_UNITS | W1C | one bit per fault unit with a pending fault (also used for the DROPPED_MMU_FAULT status) |
| 0x0025a0 | PBDMA_INTR | RO | one bit per PBDMA with a pending interrupt |
| 0x002270 | RUNLIST_BASE | RW | bits 31:28 target (0 VRAM, 3 non-coherent sysmem), bits 27:0 runlist address >> 12 |
| 0x002274 | RUNLIST_SUBMIT | RW | bits 23:20 runlist ID, bits 15:0 entry count. Writing starts the update |
| 0x002284 + runl*8 | RUNLIST_STATUS | RO | bit 20 (0x00100000) set while the update is pending |
| 0x00227c | (gf100 runlist pending) | RO | bit 20; Fermi form, not used for Kepler runlists |
| 0x00262c | FAULT_CLEAR | W | write BIT(runlist) to clear a runlist's MMU fault state |
| 0x002630 | RUNLIST_BLOCK | RW | bit per runlist: 1 = blocked (scheduler stops picking new channels), 0 = allowed |
| 0x002634 | PREEMPT | RW | write channel ID (GK110+ channel group: 0x01000000 \| TSG ID). Bit 20 (0x00100000) set while pending |
| 0x002640 + engn*8 | ENGINE_STATUS | RO | table 5.4a |
| 0x002390 + pbdma*4 | PBDMA_RUNLIST_MASK | RO | runlists served by this PBDMA |
| 0x002800 + unit*16 | MMU_FAULT_INST | RO | faulting instance block address >> 12 (bits 27:0) |
| 0x002804 + unit*16 | MMU_FAULT_VA_LO | RO | fault virtual address bits 31:0 |
| 0x002808 + unit*16 | MMU_FAULT_VA_HI | RO | fault virtual address bits 63:32 |
| 0x00280c + unit*16 | MMU_FAULT_INFO | RO | bits 28:24 GPC, bits 12:8 client, bit 7 write access, bit 6 client is a hub client (else GPC client), bits 3:0 reason |
| 0x002a00 | RUNLIST_INTR | W1C | bit per runlist: update completed / runlist event |
| 0x002a04 | RUNLIST_INTR_EN | RW | set mask 0xbfffffff at init |
| 0x002a30 + engn*4 | ENGINE_FAULT_TRIGGER | RW | 0x100 \| MMU fault ID forces an MMU fault on that engine (recovery, section 15.7) |
| 0x003080 + pbdma*4 | PBDMA_STATUS | RO | PBDMA idle when bits 15:13 (mask 0xe000) are 0 |
| 0x800000 + ch*8 | CHAN_INST | RW | bit 31 bound, bits 27:0 instance block address >> 12. Write 0 to unbind |
| 0x800004 + ch*8 | CHAN_CTRL | RW | bits 19:16 runlist ID; bit 10 (0x400) write 1 to enable; bit 11 (0x800) write 1 to disable |

Table 5.4a, ENGINE_STATUS (0x002640 + engine*8):

| Bits | Field |
|---|---|
| 31 | BUSY |
| 30 | FAULTED |
| 28 | NEXT_IS_TSG |
| 27:16 | NEXT_ID (channel or TSG) |
| 15 | CTXSW in progress |
| 14 | SAVE |
| 13 | LOAD |
| 12 | PREV_IS_TSG |
| 11:0 | PREV_ID |

The channel that owns the engine is: when BUSY and CTXSW are set, if both LOAD and SAVE are set it is NEXT when PGRAPH is loading
(0x409808 bit 19 set with NVIDIA firmware, 0x40981c bit 6 set with nouveau's firmware) and PREV otherwise; if only LOAD, NEXT;
otherwise PREV. When CTXSW is clear but LOAD is set, PREV.

PBDMA registers (base 0x040000 + pbdma*0x2000):

| Offset | Name | Use |
|---|---|---|
| +0x0c0 | METHOD0 | faulting method: bits 18:16 subchannel, bits 13:2 method address (mask 0x3ffc). Write 0x80600008 after handling an interrupt (resets the method slot to a NOP) |
| +0x0c4 | DATA0 | data of the faulting method |
| +0x108 | INTR_0 | W1C, bit names in section 14.3 (PBDMA) |
| +0x10c | INTR_EN_0 | 0xfffffeff at init |
| +0x120 | CHANNEL | bits 11:0 channel ID being processed |
| +0x12c | TIMEOUT | bits 31:0 PERIOD. GK208 (Linux) writes 0x000f4240 (1000000) at init; nvgpu's GK20A init writes the maximum 0xffffffff. NVIDIA's Volta `dev_pbdma.ref.txt` (nvidia-open-gpu-doc), same offset and field: the period is in microseconds (reset value 0x10000 there), not context-switched, and bounds the PBDMA's memory request/acknowledge/read-data waits (GPFIFO fetch, method fetch) and its connection to the LB; it does not time semaphore acquires (those use ACQUIRE). So the Linux GK208 value is 1 s. Kepler use of the same unit: section 19, hardware tests |
| +0x13c | INTR_STALL | same bit layout as INTR_0: a set bit makes that INTR_0 source halt (stall) the PBDMA until the interrupt is cleared; a clear bit lets the PBDMA keep running while the interrupt is pending (NVIDIA's Volta `dev_pbdma.ref.txt`, same offset; envytools names it INTR_HALT_MASK). The Volta manual says all bits are set by default. Linux clears bits 0x10000100 (LBREQ, bit 8, and bit 28) at init; nvgpu clears LBREQ and also uses the result as INTR_EN_0 |
| +0x140 | INTR_STALL_1 | same for INTR_1; bit 0 HCE_ILLEGAL_OP. nvgpu writes INTR_STALL_1 without HCE_ILLEGAL_OP into INTR_EN_1 |
| +0x148 | INTR_1 (HCE) | W1C, 0xffffffff at init; bits in section 14.3 (PBDMA step 5) |
| +0x14c | INTR_EN_1 | 0xffffffff at init |

Further PBDMA registers named by NVIDIA's `hw_pbdma_gk20a.h` (nvgpu); they hold the state of the channel being processed and are
loaded from and saved to RAMFC (section 10.2) on a channel switch, so a driver normally only reads them for debugging:

| Offset | Name | Fields |
|---|---|---|
| +0x000 | GP_PUT | GPFIFO put index |
| +0x008 / +0x00c | USERD / USERD_HI | USERD address of the channel |
| +0x010 | SIGNATURE | RAMFC signature |
| +0x014 | GP_GET | GPFIFO get index |
| +0x018 / +0x01c | GET / GET_HI | push-buffer get address |
| +0x030 | ACQUIRE | semaphore acquire retry and timeout: bits 6:0 retry mantissa, bits 10:7 retry exponent (nvgpu GK20A writes 2 and 2 at these positions; the widths are from NVIDIA's Volta `dev_pbdma.ref.txt`), bits 14:11 timeout exponent, bits 30:15 timeout mantissa, bit 31 timeout enable. Volta manual: retry wait = MAN * 2^EXP host-clock cycles; acquire timeout = 1024 ns * MAN * 2^EXP, raising the PBDMA ACQUIRE interrupt (INTR_0 bit 26) |
| +0x048 / +0x04c | GP_BASE / GP_BASE_HI | GPFIFO base; HI bits 7:0 address bits 39:32, bits 20:16 = log2 of the entry count |
| +0x050 | GP_FETCH | GPFIFO fetch index |
| +0x054 / +0x058 | PB_FETCH / PB_FETCH_HI | push-buffer fetch address |
| +0x05c / +0x060 | PUT / PUT_HI | push-buffer put address |
| +0x084 | PB_HEADER | current method header |
| +0x094 | SUBDEVICE | subdevice mask state |
| +0x09c | FORMATS | |
| +0x0a4 / +0x0a8 | SYNCPOINTA / B | Tegra syncpoint operations (unused on discrete chips) |
| +0x0ac | TARGET | target engine |
| +0x0e4 | HCE_CTRL | bit 5 = privileged channel (needed for some host methods) |
| +0x100 | STATUS | |
| +0x110 / +0x114 / +0x118 | GP_SHADOW_0 / GP_SHADOW_1 / HDR_SHADOW | copies of the current GPFIFO entry and method header |
| +0x120 | CHANNEL | channel ID (bits 11:0) |

envytools (`rnndb/fifo/gf100_pfifo.xml`) calls +0x12c UNK12C and +0x13c INTR_HALT_MASK; nvgpu's names are used above.

### 5.5 PGRAPH

Address helpers used throughout (all BAR0 offsets):

| Helper | Address |
|---|---|
| GPC broadcast | 0x418000 + offset (reaches every GPC) |
| GPC g | 0x500000 + g*0x8000 + offset |
| PPC p of GPC g | 0x503000 + g*0x8000 + p*0x200 + offset |
| TPC t of GPC g | 0x504000 + g*0x8000 + t*0x800 + offset |
| TPC broadcast (all TPCs) | 0x419800-0x419fff; the register lists use base 0x419800 for TPC registers and 0x41be00 for PPC registers (broadcast) |
| ROP r | 0x410000 + r*0x400 + offset |

| Offset | Name / use |
|---|---|
| 0x400100 | INTR (W1C), table 14.4 |
| 0x400108 | TRAP status (W1C per sub-unit bit), section 14.4 |
| 0x40013c | INTR_EN: 0xffffffff at init |
| 0x400110 | DATA_ERROR code |
| 0x400118, 0x400130, 0x400138 | trap enables, 0xffffffff at init |
| 0x40011c, 0x400134 | exception-2 status and enable, 0xffffffff at init |
| 0x400124 | 0x00000002 at init |
| 0x400200 | ICMD address (writing starts the command) |
| 0x400204 | ICMD data bits 31:0 |
| 0x400208 | ICMD control: 0x80000000 while loading bundles, 0 afterwards |
| 0x40020c | ICMD data bits 63:32 (64-bit bundles; not used on Kepler) |
| 0x400500 | 0x00010001 to enable FIFO access to PGRAPH (written at end of init and after every interrupt) |
| 0x400700 | STATUS: bit 0 busy, bit 2 ICMD busy |
| 0x40060c | bit 0 set while the hub front end is busy (wait-idle) |
| 0x400054 | 0x34ce3464 at init |
| 0x404154 | context-switch idle timeout; saved, cleared during golden-context generation, restored |
| 0x404170 | context-switch control: 0x12 then wait bit 4 clear, later 0x10 (golden context generation) |
| 0x404488 | MTHD injector: 0x80000000 \| class \| (method << 14) |
| 0x40448c | MTHD injector data |
| 0x404000 | DISPATCH trap status (sub-unit 0x1 of 0x400108) |
| 0x404600 | M2MF trap status |
| 0x400704 | trapped method: bits 18:16 subchannel, bits 13:2 method address |
| 0x400708 | trapped method data |
| 0x404200 + subc*4 | class bound to subchannel subc (valid for subchannels 0-3 on Kepler; 4-7 read as 0) |
| 0x409b00 | bits 27:0: instance block (>> 12) of the channel currently loaded in PGRAPH |
| 0x405840 | 0xc0000000 at init |
| 0x405844 | 0x00ffffff at init |
| 0x405804-0x405814, 0x405820, 0x405824 | ZBC table write (section 11.8) |
| 0x406028, 0x405870 | TPCs per GPC table (golden context floorsweep) |
| 0x4064c4, 0x4064c8, 0x4064cc, 0x4064d0 | attrib CB limits, bundle limits, pagepool valid, distribution skip table |
| 0x406800 + i*0x20, 0x406c00 + i*0x20 | alpha/beta PPC TPC tables |
| 0x407020 | SKED HWW ESR: 0x40000000 \| ... at init (section 7.5) |
| 0x408004, 0x408008 | bundle circular buffer address >> 8, size |
| 0x40800c, 0x408010 | pagepool address >> 8, size |
| 0x40802c | 0x00000001 during golden-context generation |
| 0x408850, 0x408958 | active FBPs: bits 3:0 = FBP count read from 0x120074 |
| 0x409000.. | FECS falcon, section 8.2 |
| 0x409500, 0x409504 | FECS method data and method number |
| 0x409604 | bits 4:0 GPC count, bits 20:16 ROP count |
| 0x409614 | FECS reset control |
| 0x409800, 0x409804, 0x409808, 0x409810, 0x40981c | FECS mailbox / status registers |
| 0x409840 | FECS bind control (0x80000000) |
| 0x409b04 | FECS context control; bit 31 cleared when unloading the golden context |
| 0x409c14, 0x409c18, 0x409c20, 0x409c24 | FECS exception enable / status / ack / config |
| 0x409ffc | 0 at init (GK104) |
| 0x41a000.. | GPCCS falcon broadcast (section 8.2) |
| 0x418808, 0x41880c, 0x418810 | bundle CB and attrib CB in the GPC broadcast space |
| 0x418880, 0x418888-0x418894, 0x4188a4, 0x4188b4, 0x4188b8 | GPC MMU setup (section 7.5) |
| 0x419004, 0x419008, 0x419848 | pagepool and attrib CB in the TPC broadcast space |
| 0x419e44, 0x419e4c | shader exception enables (software method 0x1528) |
| 0x419eb0, 0x419eb4, 0x419cc0, 0x419f78 | per-chip SM tweaks (section 16) |
| GPC 0x2608 | TPC count of the GPC |
| GPC 0x0c30 + p*4 | TPC mask of PPC p |
| GPC 0x3018 | VSC stream master: 1 at init |

### 5.6 PMU, MEMX, video and copy falcons

Falcon registers (base B = 0x10a000 PMU, 0x409000 FECS, 0x41a000 GPCCS broadcast, 0x084000 MSVLD, 0x085000 MSPDEC, 0x086000
MSPPP). The common falcon register file is in [Falcon.md](Falcon.md); the offsets used here:

| Offset | Use |
|---|---|
| B+0x004 | INTR clear (W1C) |
| B+0x008 | INTR status. bit 4 halted, bit 6 software interrupt |
| B+0x010 | INTR enable set |
| B+0x014 | INTR enable clear (0xffffffff disables all) |
| B+0x01c | INTR routing (bits 15:0 to host, bits 31:16 to falcon) |
| B+0x048 | FIFO/CHSW enable: bit 0 FIFO, bit 1 context switch |
| B+0x04c | idle status (PMU) |
| B+0x050 | current channel instance >> 12 (bits 29:0) |
| B+0x100 | CPUCTL: 0x2 starts the processor |
| B+0x104 | boot vector (ENTRY) |
| B+0x108 | HWCFG: bits 8:0 IMEM size in 256-byte units, bits 17:9 DMEM size in 256-byte units |
| B+0x10c | DMA control; 0 before start, PMU waits for bits 2:1 clear after reset; legacy falcons write 1 (BLOCK_ON_FIFO) |
| B+0x110, +0x114, +0x118, +0x11c | DMA transfer: external base >> 8, falcon offset, command, external offset |
| B+0x12c | HWCFG2: bits 3:0 version, bits 5:4 secure level |
| B+0x180, +0x184, +0x188 | IMEM port 0: control (address \| 0x01000000 auto-increment), data, tag (address >> 8 every 256 bytes) |
| B+0x1c0, +0x1c4 | DMEM port 0: control (address \| 0x01000000 auto-increment write, 0x02000000 auto-increment read), data |
| B+0x618 | DMA aperture setup: 0x00000114 on Fermi and later |

PMU-specific:

| Offset | Use |
|---|---|
| 0x10a4a0 + q*4 | host-to-PMU queue head |
| 0x10a4b0 + q*4 | host-to-PMU queue tail |
| 0x10a4c8 / 0x10a4cc | PMU-to-host queue head / tail |
| 0x10a4d0 | after boot: host-to-PMU queue base (bits 15:0) and size (bits 31:16) |
| 0x10a4dc | after boot: PMU-to-host queue base and size |
| 0x10a580 | DMEM mutex for the queues (section 8.3) |
| 0x10a78c | PGOB control bits 0 and 1 (section 15.4) |

Copy engines (i = 0..2):

| Offset | Use |
|---|---|
| 0x104904 + i*0x1000 | interrupt mask |
| 0x104908 + i*0x1000 | interrupt status (W1C): bit 0 BLOCKPIPE, bit 1 NONBLOCKPIPE, bit 2 LAUNCHERR |
| 0x104f14 + i*0x1000 | launch error code, bits 3:0 (table 13.1); write 0 to clear |

Video engine init values (written after each start, legacy falcon path): MSVLD 0x084010 = 0x0000fff2 and 0x08401c = 0x0000fff2;
MSPDEC 0x085010 and 0x08501c = 0x0000fff2; MSPPP 0x086010 and 0x08601c = 0x0000fff2. 0xfff2 sets interrupt enables (B+0x010) and the
routing word (B+0x01c); the exact meaning of each bit follows the falcon interrupt layout in [Falcon.md](Falcon.md).

### 5.7 MMU, FB, LTC

| Offset | Use |
|---|---|
| 0x100c10 | system-memory flush page address >> 8 |
| 0x100c80 | MMU control: bit 0 = 1 for 64 KiB big pages, 0 for 128 KiB; bit 12 selects 16 (set) or 17 (clear) compression tag bits in the PTE; bits 23:16 TLB flush slots free (wait while 0); bit 15 TLB flush done |
| 0x100cb8 | TLB invalidate: page directory address >> 8 with aperture in bits 1:0 (section 9.5) |
| 0x100cbc | TLB invalidate trigger: 0x80000000 \| type |
| 0x100770, 0x100750, 0x100710, 0x100778 | FB control touched by the GDDR5 reclock (section 15.3) |
| 0x022438 | number of FB partitions (FBPs) |
| 0x02243c | number of FBPAs |
| 0x022554 | disabled FB partition mask |
| 0x110204 + p*0x1000 | per-partition configuration (read during RAM probe) |
| 0x11020c + p*0x1000 | VRAM size of partition p in MiB |
| 0x17e000 | LTC count (written at init) |
| 0x17e8c0 | bit 1 = 1 when big pages are 128 KiB |
| 0x17e8c8 | CBC control: 0x4 clears the tag range in 0x17e8cc..0x17e8d0 |
| 0x17e8cc, 0x17e8d0 | CBC clear first tag, last tag |
| 0x17e8d4 | tag RAM base (in units of LTC count * 0x800 bytes) |
| 0x17e8d8 | LTC count |
| 0x17e8dc | bits 31:28 slices (LTS) per LTC |
| 0x17ea44 | ZBC index (bits 3:0) |
| 0x17ea48-0x17ea54 | ZBC color clear value, 4 words |
| 0x17ea58 | ZBC depth clear value |
| 0x1410c8 + c*0x2000 + s*0x400 | CBC busy per LTC c, slice s (wait for 0) |
| 0x141020 + c*0x2000 + s*0x400 | LTS interrupt status (bits 15:0 sources, write back to clear) |
| 0x00017c | LTC interrupt pending mask (bit per LTC) |
| 0x070004 | L2 invalidate: write 1, wait until bits 1:0 read 0 |
| 0x070010 | L2 flush: write 1, wait until bits 1:0 read 0 |

### 5.8 PRIV ring, PCIe, GPIO, I2C/AUX

| Offset | Use |
|---|---|
| 0x120058 | PRIV ring interrupt status 0: bits 15:8 = error in hub station 0..7, bits 31:16 = error in ROP station 0..15 |
| 0x12005c | PRIV ring interrupt status 1: bit g = error in GPC station g |
| 0x12004c | PRIV ring command: write 0x2 to acknowledge, wait for bits 5:0 to clear |
| 0x120070, 0x120074, 0x120078 | number of hub, ROP and GPC ring stations |
| 0x122120 + i*0x800 | hub station i error: +0x00 address, +0x04 data, +0x08 status |
| 0x124120 + i*0x800 | ROP station i error, same layout |
| 0x128120 + i*0x800 | GPC station i error, same layout |
| 0x122318, 0x12231c, 0x122310, 0x122348, 0x1223b0, 0x122358 | PRIV ring timing values at init (section 7.3) |
| 0x122634 | fuse access control for the speedo read (section 15.2) |
| 0x088000-0x088fff | PCI configuration space mirror (0x088000 + config offset) |
| 0x08c040 | PCIe link control (envytools PPCI_2 CONFIG_LINK, GK104 and later; NVIDIA's GP106 `hw_xp_gp106.h` in nvgpu calls it XP_PL_LINK_CONFIG): bits 3:0 LTSSM_DIRECTIVE (0 normal operation, 1 change speed), bit 4 LTSSM_STATUS (0 idle, 1 active), bits 19:18 target speed (0 = 8.0 GT/s, 1 = 5.0, 2 = 2.5), bits 22:20 target width (nvgpu GP106: 0 x16, 4 x8, 5 x4, 6 x2, 7 x1). Section 15.1a |
| 0x08c1c0 | PCIe speed capability (envytools UNK1C0: PCIE_V2_SUPPORTED, LNK_CAP_SPEED, SYSTEM_MAX_SPEED): bit 2 set when the gen-2/3 speed controls exist; bits 17:16 advertised cap speed (1 = 2.5, 2 = 5.0, 3 = 8.0 GT/s); bits 21:20 maximum supported speed (0 = 8.0, 1 = 5.0, 2 = 2.5 GT/s) |
| 0x02240c | bit 1 set by the VBIOS init scripts; reads 0 on a card that still needs posting (section 7.2) |
| 0x02241c | bit 0: PCIe version (0 = 1.x, 1 = 2.0 or later), writable; bit 7: full-speed capability advertised (set for 5.0/8.0, clear for 2.5) |
| 0x088068 | PCI config 0x68 (MSI): write 0xff to re-arm MSI after each interrupt |
| 0x0880a8 | PCI config 0xa8 (link control 2): bits 1:0 target link speed (1 = 2.5, 2 = 5.0, 3 = 8.0 GT/s) |
| 0x088088 | PCI config 0x88 (link status): bits 17:16 current link speed |
| 0x00d604 | GPIO update trigger: write 1 after changing outputs |
| 0x00d610 + line*4 | GPIO line config: bits 13:12 output value / direction function, bit 14 input sense |
| 0x00dc00 / 0x00dc08 | GPIO interrupt status / enable, lines 0-15: bits 15:0 = line went high, bits 31:16 = line went low |
| 0x00dc80 / 0x00dc88 | GPIO interrupt status / enable, lines 16-31, same layout (bit n = line 16+n) |
| 0x00dc60 / 0x00dc68 | AUX channel interrupt status / enable, 4 bits per port |
| 0x00e4f8 + aux*0x50 | GK110+: bit 16 automatic DPCD reads by the AUX unit (cleared by nouveau before manual transfers) |

### 5.9 Clock, thermal, voltage

| Offset | Use |
|---|---|
| 0x00e800, 0x00e820 | VCO PLLs (reference = crystal): +0 control (bit 0 enable), +4 coefficients (N bits 15:8, M bits 7:0) |
| 0x00e720, 0x00e724, 0x00e728 | fan tachometer configuration and count |
| 0x132000, 0x132020 | memory PLLs (0x132020 = reference PLL, 0x132000 = main mem PLL); +4 coefficients; 0x132030 bits 31:16 fractional N of 0x132020 |
| 0x132040 | memory clock control bit 16 (used during reclock) |
| 0x137000 + i*0x20 | domain PLL i: +0 control (bit 0 enable, bit 2 sync mode, bit 4 lock test, bit 17 locked), +4 coefficients (P bits 21:16, N bits 15:8, M bits 7:0) |
| 0x137100 | domain source select: bit i = 1 uses PLL i, 0 uses divider path |
| 0x137120 + i*4, 0x137140 + i*4 | PLL i reference source and reference divider |
| 0x137160 + i*4 | divider-path source of domain i: bits 1:0 (0 crystal or 108 MHz, 2 = 100 MHz, 3 = VCO); bits 17:16 = 3 selects 108 MHz; bit 8 selects VCO 0x00e820 instead of 0x00e800; bit 30 (with bit 8) selects PLL 0x1370e0 for domains 7 and up |
| 0x1371d0 + i*4 | divider-path divider: bit 31 enable, bits 5:0 divider - 2 |
| 0x137250 + i*4 | final post divider: bit 31 enable, bits 5:0 divider for the divider path, bits 13:8 divider for the PLL path; output = 2 * input / (value + 2) |
| 0x137320, 0x137330 | memory reference PLL source and divider |
| 0x1373f0, 0x1373f4 | memory clock source: 0x1373f4 bits 3:0 = 1 reference PLL (0x132020), 2 = main mem PLL (0x132000) |
| 0x020008, 0x02000c | temperature sensor setup masks (section 15.2) |
| 0x020400 | temperature in degrees Celsius (whole register value); valid only when fuse word 0x1a8 reads 1 |
| 0x020000, 0x020100, 0x001100 | thermal fini: 0x020000 = 0, 0x020100 = 0xffffffff, 0x001100 = 0x00010000 |
| 0x020200 + off | engine clock gating control (section 15.5) |
| 0x020288, 0x02028c | engine clock gating idle filters: 0x00001000 |
| 0x0200d8, 0x0200dc | fan PWM divider (bits 12:0) and duty (bits 12:0); write duty with bit 30 set to latch it |
| 0x00e114 + i*8, 0x00e118 + i*8 | PWM i divider and duty; write duty with bit 31 set to latch it |
| 0x020340, 0x020344 | voltage PWM: divider, duty \| 0x80000000 to latch |
| 0x00d79c | tachometer GPIO selection |

## 6. Access patterns

- **Direct MMIO.** Every register is a 32-bit access in BAR0. There is no index/data pair for the main register file. Unaligned or
  sub-word accesses are not used by the sources.
- **PRAMIN window** (instance memory before BAR2 exists, and as a slow fallback): set 0x001700 = VRAM address >> 16, then access BAR0
  0x700000 + (address & 0xfffff). Serialise users of the window with a lock; the window base is global.
- **Broadcast registers.** PGRAPH has broadcast ranges that write all GPCs (0x418000-0x41ffff), all TPCs (0x419800-) and all ROPs.
  Reads from a broadcast address are not meaningful; read per-unit addresses (section 5.5).
- **Falcon memories** are loaded through the auto-incrementing IMEM/DMEM ports (section 5.6): write the control word once, then
  stream data words; for IMEM write the tag register every 256 bytes (64 words) with the block number. Read DMEM back the same way
  using the read-increment control bit (0x02000000).
- **FECS methods** (PGRAPH context-switch firmware): a mailbox protocol over 0x409500 (argument), 0x409504 (method number) and
  0x409800/0x409804 (status/result), section 8.2.
- **PMU commands** go through DMEM ring queues guarded by a hardware mutex (section 8.3).
- **Posting.** After changing PMC_ENABLE, read 0x000200 back before touching the engine. After masking PMC interrupt enables read
  0x000140 back. After a BAR VM change, flush with 0x070000 (section 4).
- **Polling and timeouts.** The sources poll with a 2 second limit (falcons, FECS, runlist, CBC, L2 flush), 10 seconds for channel
  preemption and runlist updates, and 200 ms for memory-training waits. Treat expiry as a hang and go to recovery (section 15.7).
- **Locking.** Runlist submission (0x002270/0x002274) must be serialised; one update at a time per device, then wait on the
  runlist's pending bit. The FECS mailbox is single-user (serialise method calls). The PMU queue is protected by the 0x10a580 mutex
  plus a driver-side lock.
- **Channel control registers** (0x800000 + ch*8) are written per channel without a global lock, but bind/unbind must not race
  with the runlist containing that channel.

## 7. Initialization

The order below is the order in which the Linux driver brings up the units. Each later step depends on the earlier ones.

### 7.1 Identify and prepare

1. Map BAR0. Read PMC_BOOT_1 (0x000004); if it is not 0, write 0x01000001 to switch the register interface to little-endian.
2. Read PMC_BOOT_0 (0x000000); chipset = bits 28:20. Reject chipsets outside table 1.1.
3. Read the crystal frequency from 0x101000 (section 1.2).
4. Read the PTOP device table (section 5.3) to learn which engines exist, their PMC_ENABLE and PMC_INTR bits, runlist IDs and fault
   IDs.

### 7.2 VBIOS and devinit

1. Read the VBIOS image (PROM through BAR0 0x300000, PRAMIN shadow, or ACPI/platform copies; see [VideoBios.md](VideoBios.md)).
2. If the GPU has not been posted by the system firmware, run the VBIOS init scripts (devinit, gf100 flavour). On a posted card skip
   this. gf100-family detection: the card needs posting when 0x02240c bit 1 is clear (the VBIOS sets it and it returns to 0 over a
   suspend). Because some VBIOS init sequences forget to set it, the reference then also reads VGA CRTC registers 0x00 and 0x1a
   (when a display engine exists) and treats the card as posted if either is non-zero. Running the scripts twice can harm the
   board, so get this right.
3. Parse the VBIOS tables needed later: PLL limits (per PLL register address 0x137000 + i*0x20, 0x132000, 0x132020, 0x00e800,
   0x00e820), performance levels and clock domains, voltage map and PWM parameters, thermal thresholds, fan, GPIO and DCB, memory
   configuration (ramcfg/timing, indexed by strap), and the PCIe options.

### 7.3 PRIV ring, buses and MC

1. PRIV ring timing (gk104 privring init), each a read-modify-write of bits 17:0 (mask 0x0003ffff):
   1. 0x122318 = 0x00001000
   2. 0x12231c = 0x00000200
   3. 0x122310 = 0x00000800
   4. 0x122348 = 0x00000100
   5. 0x1223b0 = 0x00000fff
   6. 0x122348 = 0x00000200
   7. 0x122358 = 0x00002880
2. PCIe (gk104): if 0x02241c bit 0 says version 2 or later, compare the cap speed (0x08c1c0 bits 17:16) with the maximum (bits
   21:20) and raise the cap to the maximum (write bits 17:16; for 2.5 GT/s also clear 0x02241c bit 7, otherwise set it), then do
   the same for the link-control target speed in PCI config 0xa8 bits 1:0. Changing the actual link speed is done later with
   0x08c040 (section 15.1).
3. PCI init (g84 flavour, through the config mirror at 0x088000): config 0x7c is the PCIe Device Capabilities register and bit 5
   is Extended Tag Field Supported; config 0x80 is Device Control and bit 8 is Extended Tag Field Enable. If 0x7c bit 5 is set,
   set 0x80 bit 8; otherwise clear config 0x41c bits 6:5. The Linux driver's reading is that clearing those bits limits the GPU
   to 32 outstanding tags (5 tag bits). Config 0x41c is NVIDIA's private XVE register: envytools (`rnndb/bus/pci.xml`, register
   CONFIG, G84 and later) names bit 8 AER_EN, bit 10 UNK600_CAP_EN, bits 12:11 GEN2_DIS (3 disables gen 2), bit 17 MSG_CAP_EN,
   bit 18 CLKPM, bits 21:19 L1_LAT and bit 23 INTR_ROUTE (0 PMC, 1 PDAEMON); NVIDIA's Turing `src/common/inc/swref/published/turing/tu102/dev_nv_xve.h` (nvidia-open-gpu-kernel-modules) calls it
   NV_XVE_PRIV_MISC_1. NVIDIA's Volta and Ampere manuals (`manuals/volta/gv100/dev_nv_xve3g_fn0.ref.txt`, nvidia-open-gpu-doc)
   define the whole register: bits 7:0 NUM_NPT_VC1 (by its name a non-posted transaction count for virtual channel 1; reset value 0), bit 8 CYA_AER,
   bit 10 vendor-specific enhanced capability, bits 11/12 gen-2 protocol override enable/value (envytools reads the pair as
   GEN2_DIS), bits 13/14 gen-2 speed override enable/value (1 = 2.5 GT/s), bits 15/16 gen-3 protocol override enable/value,
   bit 17 message box, bit 18 link-capability clock PM, bits 21:19 device-capability L1 acceptable latency, bit 23 route
   message-box interrupts to the PMU (envytools' INTR_ROUTE), bit 24 read completion boundary (0 = 64 bytes, 1 = 128 bytes).
   So on Volta bits 6:5 are part of the NUM_NPT_VC1 count; whether the Kepler register has the same field there, and how that
   count relates to the "32 tags" of the Linux driver's comment, is not stated (section 19).
4. MC: write PMC_ENABLE (0x000200) = 0xffffffff. Clear the per-source enables 0x000640 and 0x000644, then set in them the bits of
   the sources the driver has handlers for (table 5.1a and the PTOP engine bits; section 14.1). Then arm both leaves:
   0x000140 = 1, 0x000144 = 1.

### 7.4 Timer, instance memory, FB, LTC, MMU, BAR

1. PTIMER (nv41 timer on every Kepler chip): aim for a 31.25 MHz tick so that 0x009400 (low)
   and 0x009410 (high) count nanoseconds. With f = crystal in kHz (section 1.2): d = 31250, n = f, m = 1; while n < 2*d:
   n += n / m, m += 1. Remove common factors 5 and then 2 from n and d, then halve both until each is at most 0xffff. Write
   0x009220 = m - 1, 0x009200 = n, 0x009210 = d. Then load the current time: 0x009410 = high word first, 0x009400 = low word.
   Read the 64-bit time as high, low, high again, and retry while the two high reads differ. Alarm: 0x009420 = deadline (low
   32 bits), 0x009140 = 1 enables the interrupt, 0x009100 bit 0 is the pending bit (write 1 to clear); 0x009140 = 0 when no
   alarm is pending. [NV50Tesla.md](NV50Tesla.md) uses the same computation.
2. FB/RAM probe, once (gk104 RAM with the gf100 RAM constructor and the gf108 per-FBP amount):
   1. FBP count = 0x022438; FBPA total = 0x02243c; FBPAs per FBP = FBPA total / FBP count; FBPA disable mask = 0x022554.
   2. For FBP f, its FBPAs are f*per .. f*per + per - 1. FBP size in MiB = the sum of 0x11020c + a*0x1000 over its FBPAs a whose
      bit in 0x022554 is clear. An FBP whose size is 0 is disabled. Each enabled FBP counts as one LTC here.
   3. lcomm = the smallest enabled FBP size; lower = lcomm * number of enabled FBPs; total = sum of all FBP sizes.
   4. If lower == total the VRAM is linear: the allocatable range is 256 KiB .. total - 1 MiB.
   5. Otherwise ("mixed memory": uneven FBPs or disabled FBPAs) the range 256 KiB .. lower is interleaved normally, and the
      remainder (total - lower, minus the 1 MiB tail) is placed at upper base = lcomm + 0x2_0000_0000 in the GPU physical address
      space; the reference keeps it in a separate pool because some operations cannot use it.
   6. The first 256 KiB (VGA memory) and the last 1 MiB (VBIOS and firmware) are never allocated.
   7. Memory type comes from the VBIOS RAM configuration (GDDR5 or DDR3) and selects the reclock path (section 15.3). The memory
      clock PLL limits come from VBIOS PLL entries 0x0c (reference PLL) and 0x04 (memory PLL); the memory voltage GPIOs are DCB
      GPIO functions 0x18 and 0x2e; the per-partition RAM configuration that is checked for mismatches is 0x110204 + p*0x1000.
3. FB init, every time (in this order):
   1. RAM init (gk104):
      1. Find the VBIOS rammap table; it needs a header of at least 0x15 bytes. The byte at header + 0x14 is taken as a script
         count and the 32-bit value at header + 0x10 as a pointer to an array of script pointers. The Linux driver calls both
         offsets guesses, and NVIDIA's published "Memory Clock Table" specification (nvidia-open-gpu-doc, version 0x11 header,
         26 bytes) lists only bytes 0-5 (version, header size, base entry size, strap entry size, strap entry count, entry
         count) and marks bytes 6-25 reserved, so it neither confirms nor contradicts them (still open, section 19).
      2. Save 0x10f65c bits 7:4 (envytools: FBIO_DELAY, field PRIV). For every index i below the count other than the saved one: set 0x10f65c bits 7:4 = i and run
         VBIOS init script i. Then restore bits 7:4.
      3. Clear 0x10f584 bits 0x11000000; write 0x10ecc0 = 0xffffffff; set 0x10f160 bit 4.
      4. Read the link-training tables (VBIOS M0205/M0209 entries of types 0x00 to 0xff for the current RAM configuration). For
         GDDR5 only, types 0, 1, 4, 6, 7, 8 and 9 must all be present (mask 0x3d3), else init fails. Then, for i = 0 .. 0x2f
         and for j = 0 and 4: 0x10f968 + j = i << 8; 0x10f920 + j = type08[i] << 4 | type06[i]; 0x10f918 + j = type00[i];
         0x10f920 + j = 0x100 | type09[i] << 4 | type07[i]; 0x10f918 + j = type01[i]. Then for j = 0 and 4 and i = 0 .. 0xff:
         0x10f968 + j = i; 0x10f900 + j = type04[i]. DDR3 boards skip this upload.
   2. Sysmem flush page: 0x100c10 = (DMA address of a 4 KiB system page) >> 8.
   3. If clock gating is enabled, apply the FB BLCG list (section 15.5).
   4. Big page size: 0x100c80 bit 0 set = 64 KiB big pages, clear = 128 KiB. nouveau uses 128 KiB on Kepler by default (big page
      shift 17) and can switch to 64 KiB (shift 16).
4. LTC (L2) init:
   1. ltc_nr = number of enabled partitions (0x022438 minus disabled bits of 0x022554); lts_nr = 0x17e8dc bits 31:28.
   2. Allocate compression tag RAM in VRAM (section 9.7), giving tag_base.
   3. Write 0x17e8d8 = ltc_nr, 0x17e000 = ltc_nr, 0x17e8d4 = tag_base, and 0x17e8c0 bit 1 = 1 if the big page is 128 KiB.
   4. The reference does not clear the tag RAM at init: it clears each tag range when a compressed mapping allocates it
      (0x17e8cc = first tag, 0x17e8d0 = last tag, 0x17e8c8 = 0x4, then wait up to 2 s for every 0x1410c8 + c*0x2000 + s*0x400
      to read 0, for each LTC c and slice s). A driver may clear the whole range once here with the same writes.
5. BAR: create the BAR2 VM (instance block, page directory), write 0x001714 = 0x80000000 | inst >> 12 (bit 30 also set when the
   BAR2 aperture is halved, a debug option); same for BAR1 with 0x001704. Flush with 0x070000 (write 1, wait up to 2 s for bit 1
   to clear).

### 7.5 PGRAPH bring-up

Before PGRAPH init the PMU power-gating sequence is run with "disable" (section 15.4), so that all GPCs are powered.

One-time discovery:

1. ROP count = (0x409604 >> 16) & 0x1f; GPC count = 0x409604 & 0x1f.
2. For each GPC g: TPC count = GPC(g, 0x2608); for each PPC p < ppc_nr (1 on GK104/GK208, 2 on GK110/GK110B): PPC TPC mask =
   GPC(g, 0x0c30 + p*4). A zero mask means the PPC is absent.
3. Allocate global context buffers in VRAM: pagepool (0x8000 bytes, 256-byte aligned), bundle CB (0x3000 bytes, 256-byte
   aligned) and attribute CB (0x20 * (attrib_nr_max + alpha_nr_max) * TPC total bytes = 0x20 * (0x324 + 0x7ff) * TPCs, 4 KiB
   aligned). These buffers are mapped into every channel's address space.
4. Compute the screen tile mapping and SM IDs (section 11.6).

Init (every time PGRAPH is brought up):

1. Stop FIFO access to PGRAPH: clear bits 0x00010001 of 0x400500.
2. GPC MMU, copied from the FB MMU:
   1. 0x418880 = 0x100c80 & 0x00000001 (big page size)
   2. 0x4188a4 = 0x03000000
   3. 0x418888 = 0, 0x41888c = 0, 0x418890 = 0, 0x418894 = 0
   4. 0x4188b4 = (VRAM address of the FB "MMU write" scratch buffer) >> 8; 0x4188b8 = (address of the "MMU read" scratch buffer)
      >> 8. Both buffers are allocated by the FB code at init (Fermi-style; see [NVC0Fermi.md](NVC0Fermi.md)).
3. Apply the chip's PGRAPH mmio list ([NVE0Kepler.GrInit.md](NVE0Kepler.GrInit.md)).
4. Wait for PGRAPH idle (section 7.7).
5. If engine clock gating is enabled, apply the chip's PGRAPH BLCG list (GK104, GK110 only; section 15.5).
6. VSC stream master: GPC(0, 0x3018) = 0x00000001.
7. Zcull and screen tiles (section 11.6).
8. Active LTCs: GPC broadcast 0x4188ac = value read from 0x100800.
9. Active ROP FBPs: n = 0x120074 (number of ROP/FBP ring stations); set bits 3:0 of 0x408850 (ZROP) and of 0x408958 (CROP) to n.
10. 0x400500 = 0x00010001; 0x400100 = 0xffffffff (clear pending); 0x40013c = 0xffffffff (enable all); 0x400124 = 0x00000002.
11. FECS exceptions: GK104: 0x409ffc = 0, 0x409c14 = 0x00003e3e, 0x409c24 = 0x000f0001. GK110, GK110B, GK208: 0x409c24 =
    0x000e0001 with nouveau's context firmware, 0x000e0000 with NVIDIA's.
12. Front-end exception reporting (each = 0xc0000000): 0x404000, 0x404600, 0x408030, 0x406018, 0x404490.
13. SKED: 0x407020 = 0x40000000.
14. 0x405840 = 0xc0000000; 0x405844 = 0x00ffffff.
15. Set bit 3 of 0x419cc0; then for every GPC g and TPC t: TPC(g, t, 0x48c) = 0xc0000000.
16. 0x419eb4: GK104 sets bit 12 (0x00001000). GK110 and GK110B set bits 12, 13, 14 and 15 one after the other, then clear them
    one after the other in the same order. GK208 leaves 0x419eb4 alone.
17. PPC exceptions: for each GPC g and each PPC p that is present: PPC(g, p, 0x038) = 0xc0000000.
18. For each GPC g:
    1. GPC(g, 0x0420) = 0xc0000000, GPC(g, 0x0900) = 0xc0000000, GPC(g, 0x1028) = 0xc0000000, GPC(g, 0x0824) = 0xc0000000.
    2. For each TPC t: TPC(g, t, 0x508) = 0xffffffff, TPC(g, t, 0x50c) = 0xffffffff, TPC(g, t, 0x224) = 0xc0000000 (TEX HWW ESR),
       TPC(g, t, 0x084) = 0xc0000000, TPC(g, t, 0x644) = 0x001ffffe and TPC(g, t, 0x64c) = 0x0000000f (SM exceptions).
    3. GPC(g, 0x2c90) = 0xffffffff, GPC(g, 0x2c94) = 0xffffffff.
19. For each ROP r: ROP(r, 0x144) = 0x40000000, ROP(r, 0x070) = 0x40000000, ROP(r, 0x204) = 0xffffffff, ROP(r, 0x208) = 0xffffffff.
20. Trap enables: 0x400108 = 0xffffffff, 0x400138 = 0xffffffff, 0x400118 = 0xffffffff, 0x400130 = 0xffffffff.
21. Exception 2: 0x40011c = 0xffffffff, 0x400134 = 0xffffffff.
22. 0x400054 = 0x34ce3464.
23. ZBC: load the clear-value tables into PGRAPH and LTC (section 11.8).
24. Load and start the context-switch falcons (section 8.2). The first time, build the golden context image (section 11.5).

### 7.6 Floorsweeping and unit counts

| Quantity | Source |
|---|---|
| GPCs | 0x409604 bits 4:0 |
| ROPs | 0x409604 bits 20:16 |
| TPCs of GPC g | GPC(g, 0x2608) |
| PPC TPC masks | GPC(g, 0x0c30 + p*4), p < ppc_nr |
| LTCs | partitions (0x022438) minus disabled (0x022554) |
| L2 slices per LTC | 0x17e8dc bits 31:28 |
| PBDMAs | write 0x000204 = 0xffffffff, read back, popcount, restore |
| Copy engines, video engines | PTOP (section 5.3) |

### 7.7 Waiting for PGRAPH idle

Repeat for up to 2 seconds:

1. Read 0x400700 (this refreshes the FIFO engine status).
2. If PMC_ENABLE bit 12 (0x00001000, PGRAPH) is clear, PGRAPH is off: done.
3. Done when 0x40060c bit 0 is 0 (PGRAPH busy) and no context switch is in progress on the GR engine (FIFO engine status, table
   5.4a, bit 15 clear).

### 7.8 FIFO bring-up

1. Count PBDMAs (section 7.6) and write 0x000204 = mask of present PBDMAs.
2. For each PBDMA i (base 0x040000 + i*0x2000): clear +0x13c bits 0x10000100; +0x108 = 0xffffffff (clear); +0x10c = 0xfffffeff;
   +0x148 = 0xffffffff; +0x14c = 0xffffffff. GK208 additionally writes +0x12c = 0x000f4240.
3. Runlist interrupts: 0x002a04 |= 0xbfffffff.
4. USERD: allocate channel_count * 0x200 bytes (4096 * 0x200 = 2 MiB on GK104/GK110, 1024 * 0x200 on GK208), map it through BAR1
   and write 0x002254 = 0x10000000 | (BAR1 address >> 12).
5. 0x002100 = 0xffffffff (clear), 0x002140 = 0x7fffffff (enable all except non-stall). Non-stall interrupts (0x80000000) are
   enabled on demand.
6. Bring up the engines (PGRAPH, copy engines, video) and populate empty runlists.

### 7.9 Copy and video engines

- Copy engines need no init beyond PMC_ENABLE; their methods are decoded by hardware. Interrupts: section 14.6.
- Video engines (MSVLD 0x084000, MSPDEC 0x085000, MSPPP 0x086000) are falcons booted from firmware (section 8.4), then the init
  writes in section 5.6.

## 8. Firmware

### 8.1 Summary

| Falcon | Base | Firmware | Required |
|---|---|---|---|
| FECS (PGRAPH hub context switch) | 0x409000 | nouveau's own (built into the driver), or NVIDIA's `nouveau/nvXX_fuc409c` (code) + `nouveau/nvXX_fuc409d` (data) when the user asks for it | yes |
| GPCCS (per-GPC context switch) | 0x41a000 broadcast (0x502000 + g*0x8000 per GPC) | nouveau's own, or `nouveau/nvXX_fuc41ac` + `nouveau/nvXX_fuc41ad` | yes |
| PMU | 0x10a000 | nouveau's own (gk104 and gk110 use the gf119 "fuc4" build, gk208 its own "fuc5" build) | for reclocking and power gating |
| MSVLD | 0x084000 | `nouveau/nvXX_fuc084` (self-bootstrapping) or `nouveau/nvXX_fuc084d` + `nouveau/nvXX_fuc084c` | for video decode |
| MSPDEC | 0x085000 | `nouveau/nvXX_fuc085` or `...d` + `...c` | for video decode |
| MSPPP | 0x086000 | `nouveau/nvXX_fuc086` or `...d` + `...c` | for video decode |
| Copy engines | | none (fixed function) | |

`XX` is the chipset in two lower-case hex digits for the 0xe4..0xf1 chips (`nve4`, `nve6`, `nve7`, `nvf0`, `nvf1`) and three digits
for GK208 (`nv106`, `nv108`), as produced by printf `%02x`. For the PGRAPH files the loader tries `nouveau/nvXX_<name>` first and
then `nouveau/<name>`. The NVIDIA images are extracted from the proprietary driver; they are not signed on Kepler (no secure boot,
no ACR). Kepler has no GSP ([GspRm.md](GspRm.md) does not apply).

### 8.2 FECS and GPCCS

Loading nouveau's internal firmware (the default path):

1. Write 0x000260 = 0 (not on GK208).
2. FECS: DMEM port 0x4091c0 = 0x01000000 (address 0, auto-increment), write the data image words to 0x4091c4. IMEM port
   0x409180 = 0x01000000, then for each 32-bit code word, every 64 words write 0x409188 = block number, then write the word to
   0x409184. Pad the last block.
3. GPCCS: same through the broadcast falcon 0x41a1c0/0x41a1c4 and 0x41a180/0x41a184/0x41a188 (loads every GPC at once).
4. Write 0x000260 = 1.
5. Upload the context-switch register lists into falcon DMEM ("csdata"), one list per falcon, in this order: hub list into FECS
   (base address 0, list slot 0x000), gpc_0 and gpc_1 lists into GPCCS (address base 0x418000, slot 0x000), tpc list into GPCCS
   (address base 0x419800, slot 0x004), ppc list into GPCCS (address base 0x41be00, slot 0x008). The lists are the golden-context
   register lists of [NVE0Kepler.GrContext.md](NVE0Kepler.GrContext.md). Format of one list upload:
   1. Write falcon+0x1c0 = 0x02000000 + slot (read mode); read falcon+0x1c4 twice and take the larger value as `star` (the DMEM
      address where the list goes).
   2. Write falcon+0x1c0 = 0x01000000 + star (write mode).
   3. Walk every register of the list in order (each list row expands to Count registers spaced Pitch apart); subtract the base.
      Merge consecutive registers that are exactly 4 bytes apart into runs of up to 32. For each run write one word:
      ((run length - 1) << 26) | first offset; advance `star` by 4 for every word written.
   4. After the last run, write falcon+0x1c0 = 0x01000004 + slot and falcon+0x1c4 = star + 4 (end pointer of the list).
6. Start FECS: 0x40910c = 0; 0x409100 = 0x2. FECS starts the GPCCS falcons itself.
7. Wait (2 s) for 0x409800 bit 31. The context image size in bytes is then 0x409804.

Loading NVIDIA's firmware (optional path):

1. Write 0x000260 = 0. Load fuc409d into FECS DMEM, fuc409c into FECS IMEM, fuc41ad into GPCCS DMEM, fuc41ac into GPCCS IMEM (same
   ports as above). Write 0x000260 = 1.
2. 0x409800 = 0; 0x41a10c = 0; 0x40910c = 0; start GPCCS (0x41a100 = 2) then FECS (0x409100 = 2).
3. Wait for 0x409800 bit 0 (2 s).
4. Set the watchdog: method 0x21 with argument 0x7fffffff.
5. Query sizes: method 0x10 (context image), 0x16 (zcull image), 0x25 (perfmon image).

FECS method protocol (NVIDIA firmware; nouveau's firmware implements the subset nouveau uses):

| Method (0x409504) | Argument (0x409500) | Other setup | Completion | Meaning |
|---|---|---|---|---|
| 0x03 | 0x80000000 \| inst >> 12 (with aperture bits per 9.4) | clear 0x409800 bits 5:4 | 0x409800 bit 4 ok, bit 5 error | bind channel instance (BIND_POINTER) |
| 0x04 | 0xffffffff | 0x409804 = 0xffffffff, 0x409800 = 0 | 0x409804 == 1 ok, 2 error | halt pipeline |
| 0x09 | instance | clear 0x409800 bits 1:0 | 0x409800 bit 0 ok, bit 1 error | wait-for-idle and save the golden context (WFI_GOLDEN_SAVE) |
| 0x10 | 0 | 0x409800 = 0 | 0x409800 != 0 gives the size | context image size |
| 0x16 | 0 | 0x409800 = 0 | as above | zcull image size |
| 0x21 | timeout | 0x409800 = 0 | none | watchdog timeout |
| 0x25 | 0 | 0x409800 = 0 | as above | perfmon image size |
| 0x30 | 1 | 0x409800 = 0 | as above | register-list (ELPG) image size |
| 0x31 | 1 | 0x409810 = instance, 0x409800 = 0 | 0x409800 == 1 | register-list bind instance |
| 0x32 | 1 | 0x409810 = VA >> 8, 0x409800 = 0 | 0x409800 == 1 | register-list virtual address |
| 0x38 | 0xffffffff | 0x409804 = 0xffffffff, 0x409800 = 0 | 0x409804 == 1 ok, 2 error | stop context switching |
| 0x39 | 0xffffffff | as 0x38 | as 0x38 | start context switching |

FECS reset (used before golden context generation): 0x409614 = 0x00000070, wait 10 µs, set 0x409614 bits 0x00000700, wait 10 µs,
read 0x409614.

The FECS also raises PGRAPH interrupt bit 19 (0x00080000) for its own events; the status is in 0x409c18 and is acknowledged by
writing the bits to 0x409c20 (section 14.4).

### 8.3 PMU

Boot:

1. If the PMU is enabled (PMC_ENABLE bit 13, 0x00002000): mask its interrupts (0x10a014 = 0x0000ffff) and wait (2 s) for
   0x10a04c to read 0 (idle).
2. Reset: clear PMC_ENABLE bit 13, then set it again (read 0x000200 back).
3. Wait (2 s) for 0x10a10c bits 2:1 (mask 0x6) to read 0 (IMEM/DMEM scrubbing finished).
4. DMEM: 0x10a1c0 = 0x01000000, then write the data image words to 0x10a1c4.
5. IMEM: 0x10a180 = 0x01000000; for each code word i, when i % 64 == 0 write 0x10a188 = i / 64; write the word to 0x10a184.
6. 0x10a10c = 0; 0x10a104 = 0 (entry); 0x10a100 = 0x2 (start).
7. Wait (2 s) until 0x10a4d0 is non-zero: bits 15:0 = DMEM address of the host-to-PMU queue, bits 31:16 its size. Then wait for
   0x10a4dc the same way (PMU-to-host queue).
8. 0x10a010 = 0x000000e0 (enable interrupt bits 5, 6, 7 towards the host).

Queues: each queue has 8 slots of 16 bytes. The head and tail registers hold a 4-bit index (0-15); the slot address is
queue base + (index & 7) * 16, and the queue is full when tail == head ^ 8. A message is four words: process tag, message number,
data0, data1. Process tags are four ASCII characters stored little-endian; the memory-transfer process is `MEMX` = 0x584d454d.

Sending (host to PMU):

1. Wait (2 s) until 0x10a4b0 (tail) != 0x10a4a0 (head) ^ 8.
2. Take the DMEM mutex: write 0x10a580 = 1 until it reads back 1.
3. 0x10a1c0 = 0x01000000 | (base + (head & 7) * 16); write process, message, data0, data1 to 0x10a1c4.
4. 0x10a4a0 = (head + 1) & 0xf. Release the mutex: 0x10a580 = 0.
5. If a reply is expected, wait for the receive path to deliver a message with the same process tag; its data0/data1 are the reply.

Receiving (PMU to host), on a PMU interrupt (PMC bit 24, 0x01000000):

1. Pending = 0x10a008 & 0x10a01c & ~(0x10a01c >> 16).
2. Bit 5 (0x20): falcon memory (UAS) fault. If 0x10a16c bit 31 is set, a fault is pending: 0x10a16c bits 23:0 give the fault
   location and 0x10a168 the faulting address; write 0x10a16c = 0, which also clears this interrupt. Otherwise step 5
   acknowledges it.
3. Bit 6 (0x40): messages are available. Repeat while 0x10a4cc (tail) != 0x10a4c8 (head): take the mutex with value 2 (write
   0x10a580 = 2 until it reads 2); 0x10a1c0 = 0x02000000 | (base + (tail & 7) * 16); read four words from 0x10a1c4;
   0x10a4cc = (tail + 1) & 0xf; release (0x10a580 = 0). Acknowledge with 0x10a004 = 0x40.
4. Bit 7 (0x80): debug print request from the firmware: address 0x10a7a0, value 0x10a7a4. Acknowledge with 0x10a004 = 0x80.
5. Acknowledge anything else by writing it to 0x10a004.

Shutting down: 0x10a014 = 0x00000060 (mask the message and exception interrupts).

MEMX (memory transfer scripts, used by the memory reclock in 15.3): the host builds a script in PMU DMEM and asks the MEMX process
to run it with interrupts and the display stalled. Script opcodes (each preceded by a header word (size << 16) | opcode):

| Opcode | Name | Arguments |
|---|---|---|
| 1 | ENTER | none: stop FIFO and wait for the memory to be idle |
| 2 | LEAVE | none: undo ENTER |
| 3 | WR32 | pairs of (address, value) |
| 4 | WAIT | address, mask, value, timeout in ns |
| 5 | DELAY | nanoseconds |
| 6 | VBLANK | one head index: wait for vertical blank on that head |
| 7 | TRAIN | run memory training and return the result |

Running a script (all with the nouveau PMU firmware; NVIDIA's own PMU firmware is not used on Kepler by the open drivers):

1. Send {MEMX, message 0 (INFO), data0 0 (DATA), 0}; the reply's data0 is the DMEM address of the script buffer, data1 its size.
2. Take the DMEM mutex with value 3 (write 0x10a580 = 3 until it reads 3); 0x10a1c0 = 0x01000000 | buffer address.
3. Write the commands to 0x10a1c4. Consecutive commands with the same opcode may be merged under one header (the size is the total
   argument word count). nouveau keeps a 64-word buffer and writes it out before an append would reach 64 words, or when the
   opcode changes. WAIT, DELAY and VBLANK are always written out on their own, because the firmware handles only one of them per
   header. The mutex taken in step 2 is held for the whole time the script is written.
4. Read 0x10a1c0 bits 23:0 (the auto-incremented end address), release the mutex (0x10a580 = 0).
5. Send {MEMX, message 1 (EXEC), data0 = buffer address, data1 = end address} and wait for the reply (data0 = execution time in ns,
   as reported by nouveau's firmware).
6. Training results: send {MEMX, 0 (INFO), 1 (TRAIN), 0}; the reply gives the DMEM address and size in bytes; read them through
   0x10a1c0 = 0x02000000 | address and 0x10a1c4.

The VBLANK argument is a single head index. The reference computes it only for chipsets below 0xd0 (pre-Kepler display): it
picks, among the heads enabled in 0x610050, the one with the largest width x height from 0x610b40 + head*0x540, and emits no
VBLANK command when no head qualifies. On Kepler (chipset 0xe4 and up) that branch is skipped and no VBLANK is ever emitted;
the gk104 memory reclock script (15.3) does not ask for a vertical-blank wait in the first place. What ENTER and LEAVE do inside
the PMU is nouveau's firmware design, not hardware.

### 8.4 Video falcons (MSVLD, MSPDEC, MSPPP)

Legacy falcon engine loader (version from B+0x12c bits 3:0, secret level bits 5:4; IMEM size = (B+0x108 bits 8:0) << 8 bytes, DMEM
size = (B+0x108 bits 17:9) << 8 bytes):

1. If the falcon reports a secret level and version < 4: wait (2 s) for halt (version 0: B+0x008 bit 4; otherwise B+0x180 bit 31
   clear), then write B+0x004 = 0x10.
2. B+0x014 = 0xffffffff (mask interrupts).
3. Firmware: try `nouveau/nvXX_fucYYY` (YYY = base >> 12 in hex: 084, 085, 086) as a self-bootstrapping image; else load
   `nouveau/nvXX_fucYYYd` (data) and `nouveau/nvXX_fucYYYc` (code).
4. Self-bootstrapping image: copy it into VRAM (256-byte aligned) and let the falcon DMA it in: B+0x618 = 0x00000114, B+0x11c = 0,
   B+0x110 = VRAM address >> 8, B+0x114 = 0, B+0x118 = 0x00006610.
5. Separate code/data: check sizes against the limits; IMEM through B+0x180 = 0x01000000, B+0x188 = block every 64 words, B+0x184
   = data. DMEM through B+0x1c0 = 0x01000000, B+0x1c4 = data, then zero the rest of DMEM up to the DMEM size.
6. Start: B+0x10c = 1 (block on FIFO), B+0x104 = 0 (entry), B+0x100 = 2 (start), B+0x048 = 3 (accept FIFO methods and context
   switches).
7. Engine-specific init writes (section 5.6).

Shutdown: B+0x048 &= ~3; B+0x014 = 0xffffffff.

Interrupts: status = B+0x008 & B+0x01c & ~(B+0x01c >> 16); the current channel is B+0x050 bits 29:0 (instance >> 12). Bit 6 is an
engine-defined interrupt, bit 4 "ucode halted"; acknowledge through B+0x004.

The video engines' context is a 256-byte object in the channel instance (pointer at instance offsets 0x250/0x260/0x270, section
10.3). The decode method interface and firmware protocol (as Mesa drives NVIDIA's video firmware) are in
[NVE0Kepler.Video.md](NVE0Kepler.Video.md); the encoder's are not described by any source (section 19).

## 9. Memory management

### 9.1 Address spaces

- GPU virtual address space per channel: 40 bits (1 TiB). nouveau limits DMA addressing of the GPU to 40 bits.
- Physical apertures in PTEs and PDEs: VRAM, coherent system memory (snooped), non-coherent system memory.
- BAR1 and BAR2 have their own address spaces (section 4).

### 9.2 Page table layout

Two-level: page directory (PD) entries each point to one big-page table (LPT) and one small-page table (SPT) covering the same
range. Small pages are 4 KiB. Big pages are 128 KiB (0x100c80 bit 0 = 0, nouveau default) or 64 KiB (bit 0 = 1).

| Big page | Bits per PD index | Range per PDE | LPT entries | SPT entries | PD entries (40-bit space) |
|---|---|---|---|---|---|
| 128 KiB (shift 17) | 13 | 128 MiB (bit 27) | 1024 (10 bits) | 32768 (15 bits) | 8192 |
| 64 KiB (shift 16) | 14 | 64 MiB (bit 26) | 1024 (10 bits) | 16384 (14 bits) | 16384 |

PDE (8 bytes). Each half describes one page table; an aperture of 0 means that table is absent.

| Bits | Field |
|---|---|
| 1:0 | big-page table aperture: 0 = absent, 1 = VRAM, 2 = coherent sysmem, 3 = non-coherent sysmem |
| 31:4 | big-page table address bits 39:12 (the low word holds address >> 8 ORed with the aperture) |
| 33:32 | small-page table aperture (same encoding) |
| 34 | small-page table volatile (set for coherent sysmem) |
| 35 | big-page table volatile (set for coherent sysmem) |
| 63:36 | small-page table address bits 39:12 (the 64-bit entry holds address << 24) |

PTE (8 bytes, both page sizes):

| Bits | Field |
|---|---|
| 0 | VALID |
| 1 | PRIVILEGED |
| 2 | READ_ONLY |
| 31:4 | physical address bits 39:12 (the entry holds address >> 8) |
| 32 | VOLATILE (bypass L2 for sysmem) |
| 34:33 | aperture: 0 VRAM, 2 coherent sysmem, 3 non-coherent sysmem |
| 43:36 | kind (memory layout/compression, table 9.6) |
| 60:44 | compression tag line (17 bits: word 1 bits 28:12); it advances by one per PTE, that is per big page (64 KiB or 128 KiB) |
| 62 | READ_DISABLE (word 1 bit 30) |
| 63 | WRITE_DISABLE (word 1 bit 31) |

The field widths come from NVIDIA's `hw_gmmu_gk20a.h` (nvgpu): the comptag line is word 1 bits 28:12, bit 29 is unused, and bits
30 and 31 of word 1 disable reads and writes. Address bits 31:4 of word 0 are 28 bits for a system-memory page; for a VRAM page
nvgpu writes only bits 28:4 (25 bits), which covers the 40-bit range of section 9.3. Kind 0xff is "invalid", kind 0 is pitch.

A big-page PTE with VALID = 0 and PRIVILEGED = 1 (low word 0x00000002) tells the MMU to ignore the small-page entries under it
(the range faults instead of falling through). A big-page PTE of 0 lets the MMU use the small-page table for that range.

### 9.3 Mapping rules

- Big pages require 128 KiB (or 64 KiB) physical contiguity and alignment.
- The kind table (gf100's, also used by every Kepler chip; 40-bit DMA addressing) maps each kind to itself if it is uncompressed,
  to its uncompressed equivalent if it is compressed, and to an "invalid" marker if the MMU rejects it. A kind beyond the table
  or marked invalid is refused.
- Compressed kinds are allowed only for VRAM (aperture 0) on big pages; small pages or sysmem with a compressed kind are refused.
- Tags per mapping = (memory size rounded up to 128 KiB) >> 16 for 64 KiB big pages, >> 17 for 128 KiB big pages. The first
  tag written is (start of the allocated tag range) + (offset in the memory object >> 17); each following PTE adds one. New tag
  ranges are cleared when they are allocated (section 7.4 step 4.4).
- If no tags could be allocated (tag RAM exhausted, or the caller asked for no compression), the mapping silently uses the
  uncompressed kind from the table instead.
- Each PTE also gets PRIVILEGED (bit 1), READ_ONLY (bit 2), VOLATILE (bit 32), the aperture (bits 34:33) and the kind (bits
  43:36). When the caller gives no arguments, VOLATILE is set for coherent system memory and everything else is 0.
- Sysmem mappings set VOLATILE when the CPU may write without the GPU's knowledge (coherent buffers).

### 9.4 Instance block

4 KiB aligned. Contains the RAMFC (channel state, section 10.2), engine context pointers (10.3) and the VM description:

| Offset | Value |
|---|---|
| 0x200 | page directory address (low 32 bits) with aperture in bits 1:0 (0 VRAM, 2 coherent sysmem with bit 2 VOL, 3 non-coherent) |
| 0x204 | page directory address bits 63:32 |
| 0x208 | address-space limit, low 32 bits (limit - 1) |
| 0x20c | address-space limit, high 32 bits |

### 9.5 TLB invalidation

1. Wait until 0x100c80 bits 23:16 (0x00ff0000) are non-zero (a flush slot is free).
2. Write 0x100cb8 = (page directory address >> 8) | aperture bits (as in instance 0x200).
3. Write 0x100cbc = 0x80000000 | type. Types: 0x1 = invalidate all pages of this page directory, 0x2 = all PDBs, 0x4 = hub only
   (do not invalidate GPC TLBs). Linux uses 0x80000001 for a VM flush and adds 0x4 when only the BAR VM changed.
4. Wait until 0x100c80 bit 15 (0x00008000) is set.

### 9.6 Kinds

The PTE kind selects tiling, compression and the depth/stencil packing. Kepler uses the same kind numbers as Fermi: 0x00 pitch
(linear), 0xfe generic 16Bx2 block linear (uncompressed), 0x01-0xfd depth, stencil and color kinds with or without compression.
nouveau's valid-kind table for gf100/gk104 marks which kinds the MMU accepts; an unsupported kind raises an MMU fault with reason
UNSUPPORTED_KIND. The full kind list is in [NVC0Fermi.md](NVC0Fermi.md) (identical on Kepler).

### 9.7 Compression tag RAM

1. num_tags = (VRAM size >> 17) / 4 (one tag per 128 KiB, for a quarter of VRAM), capped at 2^17 (2^16 when 0x100c80 bit 12 set),
   rounded up to a multiple of 64.
2. tag_align = ltc_nr * 0x800; tag_margin = max(0x6000, tag_align).
3. size = (num_tags / 64) * 0x6000 + tag_margin + tag_align bytes, allocated in VRAM (4 KiB pages).
4. tag_base = roundup(VRAM address + tag_margin, tag_align) / tag_align; written to 0x17e8d4.
5. When a tag range is freed or newly allocated, clear it with the CBC clear (section 7.4 step 4.4).

### 9.8 Surface layout (block linear)

Kepler uses the Fermi GOB: 64 bytes x 8 rows = 512 bytes, made of 32-byte sectors. Blocks are 1 GOB wide and 2^h GOBs high and
2^d GOBs deep (h, d from 0 to 5). The swizzle inside a GOB is the Fermi color layout described in [NVC0Fermi.md](NVC0Fermi.md);
Mesa's layout library uses the same "Fermi color" GOB for Kepler. Kepler-specific limits relevant to layouts: image (surface)
access from shaders uses addresses computed in the shader on Kepler, not hardware image descriptors (section 11.4).

## 10. Command submission

### 10.1 Channels

- GK104/GK106/GK107/GK110/GK110B: 4096 channel IDs. GK208/GK208B: 1024.
- A channel = instance block (4 KiB) + USERD (0x200 bytes) + GPFIFO ring + push buffers + context buffers.
- GK110 and later: channels are grouped in TSGs (channel groups, class KEPLER_CHANNEL_GROUP_A 0xa06c) that share an engine context
  and are scheduled as a unit. GK104 runlists only contain channels.

Creating a channel:

1. Allocate the instance block in VRAM (4 KiB aligned) and write RAMFC (10.2), the VM description (9.4) and the engine context
   pointers (10.3).
2. Choose a channel ID and a runlist (the engine's runlist from PTOP).
3. Write 0x800004 + ch*8 bits 19:16 = runlist ID (read-modify-write).
4. Bind: 0x800000 + ch*8 = 0x80000000 | (instance address >> 12).
5. Enable: set 0x800004 + ch*8 bit 10 (write with 0x400 set).
6. Add the channel (or its TSG) to the runlist and commit (10.4).

Destroying: disable (0x800004 bit 11 = 1), preempt (10.5), remove from the runlist and commit, unbind (0x800000 + ch*8 = 0).

### 10.2 RAMFC

RAMFC is the first 0x200 bytes of the instance block. Values written at channel creation:

| Offset | Name (nvgpu `hw_ram_gk20a.h`) | Value |
|---|---|---|
| 0x08 | USERD | USERD address, low 32 bits (GPU address of this channel's 0x200-byte USERD) |
| 0x0c | USERD_HI | USERD address, high 32 bits |
| 0x10 | SIGNATURE | 0x0000face |
| 0x30 | ACQUIRE | 0xfffff902 = timeout enable (bit 31), timeout mantissa 0xffff and exponent 0xf (the maximum), retry exponent 2 and mantissa 2 (nvgpu writes the same value from its named fields) |
| 0x48 | GP_BASE | GPFIFO ring address, low 32 bits |
| 0x4c | GP_BASE_HI | GPFIFO ring address bits 39:32 \| (log2(number of entries) << 16) |
| 0x84 | PB_HEADER | 0x20400000 = method header type "increasing" (0x20000000) and FIRST (0x00400000) |
| 0x94 | SUBDEVICE | 0x30000000 \| subdevice mask 0xfff: bit 28 STATUS_ACTIVE, bit 29 CHANNEL_DMA_ENABLE, bits 11:0 ID |
| 0x9c | FORMATS | 0x00000100 = push buffer format FERMI1 |
| 0xac | TARGET | 0x0000001f = engine "software" |
| 0xb8 | (word 46, not named) | 0xf8000000 |
| 0xe4 | HCE_CTRL | 0x00000020 (HCE_PRIV_MODE) for a privileged (kernel) channel, else 0 |
| 0xe8 | CHID | channel ID |
| 0xf8 | RUNLIST_TIMESLICE | 0x10003080 (mirror of PFIFO 0x002310) |
| 0xfc | PB_TIMESLICE | 0x10000010 (mirror of PFIFO 0x002350) |

nvgpu's names for the other RAMFC words (word index = offset / 4): 0 GP_PUT, 5 GP_GET, 6/7 PB_GET/HI, 8/9 PB_TOP_LEVEL_GET/HI,
14-17 SEMAPHOREA-D, 20 GP_FETCH, 21/22 PB_FETCH/HI, 23/24 PB_PUT/HI, 34 PB_COUNT, 41/42 SYNCPOINTA/B. Most RAMFC words sit at
the same offset as the PBDMA register of the same name (section 5.4: GP_GET +0x14, ACQUIRE +0x30, GP_BASE +0x48, PB_HEADER +0x84,
HCE_CTRL +0xe4, ...); CHID is an exception (PBDMA CHANNEL is at +0x120).

The GPFIFO ring must have a power-of-two number of 8-byte entries. Before starting the channel, clear these USERD words: 0x40, 0x44,
0x48, 0x4c, 0x50, 0x58, 0x5c, 0x60, 0x88, 0x8c.

USERD (0x200 bytes per channel, readable and writable by the user through BAR1):

| Offset | Field |
|---|---|
| 0x40 | Put (push-buffer, legacy DMA mode) |
| 0x44 | Get (read only) |
| 0x48 | Reference count (SET_REFERENCE method result) |
| 0x4c | Put high bits |
| 0x50 | Reference-count threshold (nvgpu `hw_ram_gk20a.h` REF_THRESHOLD) |
| 0x58 / 0x5c | top-level Get / Get high |
| 0x60 | Get high |
| 0x88 | GP_GET: index of the next GPFIFO entry the host will fetch (read only) |
| 0x8c | GP_PUT: index after the last valid GPFIFO entry; writing it kicks the channel |

### 10.3 Engine context pointers

Each engine that keeps per-channel state has a context pointer in the instance block, written as (context address | 4) low word and
upper address bits in the next word:

| Offset | Engine |
|---|---|
| 0x210 | GR (PGRAPH context buffer) |
| 0x220 | SEC (not present on Kepler desktop parts) |
| 0x250 | MSPDEC |
| 0x260 | MSPPP |
| 0x270 | MSVLD |
| 0x280 | VIC (not present) |
| 0x290 | MSENC (the Linux driver does not drive the Kepler video encoder; envytools (`docs/hw/vdec/pvenc.rst`) lists PVENC as present from GK104 up to GM107, that is on every Kepler chip; see [NVE0Kepler.Video.md](NVE0Kepler.Video.md)) |

The address is the context buffer's GPU virtual address in the channel's own address space (not a VRAM physical address), ORed
with 4. The low bits of the pointer word are flags. NVIDIA's `hw_ram_gk20a.h` in nvgpu names the fields of the GR word
(instance word 132) and the WFI_MODE and CS values; it gives WFI_TARGET a position but no values, so the target values below are
from NVIDIA's Volta/Turing `dev_ram.ref.txt` (nvidia-open-gpu-doc), whose word 132 has the same layout:

| Bits | Field | Values |
|---|---|---|
| 1:0 | WFI_TARGET (aperture of a physical pointer) | 0 VRAM, 2 coherent sysmem, 3 non-coherent sysmem (Volta/Turing manual) |
| 2 | WFI_MODE | 0 physical address, 1 virtual address (in the channel's VM) |
| 3 | CS (context-switch type) | 0 WFI, 1 FG (nvgpu GK20A); the Volta/Turing manual calls the CS field deprecated. Linux and nvgpu write 0 |
| 31:12 | address bits 31:12 | |
| next word, 7:0 | address bits 39:32 | |

So the `| 4` selects the virtual-address mode, which is why the context must be mapped in the channel VM. The video falcons' context must be mapped
non-privileged in the channel VM, because a privileged mapping makes them fault with PRIV_VIOLATION. Copy engines have no context
pointer. Removing an engine context writes 0 to both words. Every other engine context (GR included) is mapped privileged, 4 KiB
aligned.

### 10.4 Runlists

A runlist is an array of 8-byte entries in VRAM or non-coherent system memory (4 KiB aligned), one runlist per engine runlist ID.

Entry formats:

| Entry | Word 0 | Word 1 |
|---|---|---|
| Channel | channel ID (bits 11:0) | 0 |
| TSG header (GK110+) | (number of channels << 26) \| (128 << 18) \| (3 << 14) \| 0x2000 \| TSG ID | 0 |

A TSG header is followed by its channel entries. Word 0 fields of a TSG header (nvgpu `hw_ram_gk20a.h` names them; the Linux
driver writes only the default values):

| Bits | Field | Linux/nvgpu default |
|---|---|---|
| 11:0 | TSG ID | |
| 13 | TYPE: 0 channel, 1 TSG header (0x2000) | 1 |
| 17:14 | TIMESLICE_SCALE | 3 |
| 25:18 | TIMESLICE_TIMEOUT | 128 |
| 31:26 | TSG_LENGTH: number of channel entries that follow | |

The timeslice is TIMEOUT << SCALE units of 1024 ns (NVIDIA's Volta `dev_ram.ref.txt` in nvidia-open-gpu-doc gives this formula
for the same named fields, which sit at other bit positions there: SCALE 19:16, TIMEOUT 31:24; the Kepler positions above are
nvgpu's GK20A ones): the default 128 << 3 = 1024 units is about 1.05 ms.
nvgpu (`common/fifo/channel.c`, `gk20a/fifo_gk20a.c`) treats the unit as one microsecond of a 31.25 MHz PTIMER source (it scales
by the PTIMER source frequency over 31.25 MHz), converts a requested timeslice by shifting it right and raising SCALE until it
fits the 8-bit TIMEOUT, and when TIMEOUT << SCALE would reach 2^19 it clamps to TIMEOUT 255, SCALE 10.

Commit:

1. Build the new list in a second buffer (double-buffer: the hardware may still be reading the old one).
2. 0x002270 = (target << 28) | (list address >> 12), target 0 = VRAM, 3 = non-coherent sysmem.
3. 0x002274 = (runlist ID << 20) | number of entries.
4. Wait (up to 10 s) for 0x002284 + runlist*8 bit 20 to clear.

### 10.5 Preemption and scheduling control

- Preempt a channel: 0x002634 = channel ID (GK110+ TSG: 0x01000000 | TSG ID); wait for bit 20 of 0x002634 to clear (10 s).
- Block a runlist from being scheduled: set bit (runlist) in 0x002630; allow again by clearing it.
- Clear a faulted runlist: 0x00262c = BIT(runlist).

### 10.6 GPFIFO entries

Each GPFIFO entry is 8 bytes:

| Word | Bits | Field |
|---|---|---|
| 0 | 0 | FETCH: 0 unconditional, 1 conditional |
| 0 | 31:2 | push-buffer address bits 31:2 |
| 1 | 7:0 | push-buffer address bits 39:32 |
| 1 | 8 | PRIV: 0 user, 1 kernel |
| 1 | 9 | LEVEL: 0 main, 1 subroutine |
| 1 | 30:10 | length in 32-bit words |
| 1 | 31 | SYNC: 0 proceed, 1 wait for the previous entries to finish |

An entry with length 0 is a control entry: word 1 bits 7:0 are the opcode (0 NOP, 1 ILLEGAL, 2 GP_CRC, 3 PB_CRC) and word 0 the
operand. The Linux driver sets word 1 bit 31 when user space asks for "no prefetch" (the push buffer may still change after
submission, for example an indirect-draw buffer written by an earlier command); the class header names the same bit SYNC = WAIT.
The kernel sets bit 9 for entries that are not part of the main push stream.

Kick: write the new GP_PUT index into USERD 0x8c.

### 10.7 Push-buffer method headers

| Bits 31:29 | Header type | Bits 28:16 | Bits 15:13 | Bits 11:0 |
|---|---|---|---|---|
| 1 | increasing: Count data words go to consecutive methods | count | subchannel | method address >> 2 |
| 3 | non-increasing: all data words go to the same method | count | subchannel | method address >> 2 |
| 4 | immediate: no data words; bits 28:16 are the 13-bit data | data | subchannel | method address >> 2 |
| 5 | increment once: first data word to the method, the rest to method + 4 | count | subchannel | method address >> 2 |
| 7 | end of push-buffer segment | | | |
| 0, with bits 17:16 = 1/2/3 | set / store / use subdevice mask (bits 15:4 mask) | | | |

Method addresses in the header are the byte offset divided by 4 (bits 11:0 hold offset >> 2, so methods up to 0x3ffc). Eight
subchannels exist; by convention Mesa's Gallium driver uses 0 = 3D, 1 = compute, 2 = inline-to-memory, 3 = 2D, 4 = copy and
7 = software. PGRAPH keeps a class per subchannel for subchannels 0-3 (0x404200 + subc*4); objects on subchannels 4-7 go to other
engines (copy engine) or to the driver (software object).
Binding a class to a subchannel: method 0x0000 (SET_OBJECT) with the class number (bits 15:0); for engine 0x1f (software) bits
20:16 = 0x1f.

### 10.8 Host methods (all subchannels, methods 0x0000-0x00ff)

The full list is in [NVE0Kepler.MethodsOther.md](NVE0Kepler.MethodsOther.md). The ones used for synchronisation:

- Semaphores: SEMAPHOREA (0x10) address bits 39:32, SEMAPHOREB (0x14) address bits 31:2, SEMAPHOREC (0x18) payload, SEMAPHORED
  (0x1c): bits 3:0 operation (1 ACQUIRE: wait until the value equals the payload; 2 RELEASE: write the payload; 4 ACQ_GEQ: wait
  until the value is >= the payload; 8 ACQ_AND), bit 12 ACQUIRE_SWITCH (1 = the scheduler may switch channels while waiting),
  bit 20 RELEASE_WFI (0 = wait for idle before releasing, 1 = do not), bit 24 RELEASE_SIZE (0 = 16-byte report with a timestamp,
  1 = 4-byte payload only). Acquire conditions (envytools `docs/hw/fifo/puller.rst` and `rnndb/fifo/gf100_pfifo.xml`; NVIDIA's
  Volta `dev_pbdma.ref.txt` in nvidia-open-gpu-doc defines its ACQ_CIRC_GEQ and ACQ_AND the same way):
  - ACQ_GEQ is a wrapping ("circular") compare: it succeeds when the signed 32-bit difference (value - payload) is >= 0, so a
    payload that has wrapped past 0xffffffff still compares correctly as long as the two are less than 2^31 apart.
  - ACQ_AND succeeds when (value AND payload) is non-zero.
  - A failed acquire is retried: the PBDMA re-reads the semaphore, and with ACQUIRE_SWITCH set it may switch to another channel in
    between. The PBDMA ACQUIRE register (+0x030, section 5.4) sets the retry interval and timeout.
  - The 16-byte release writes the payload (word 0), 0 (word 1) and the 64-bit PTIMER time (words 2-3).
- NON_STALL_INTERRUPT (0x20): raise the FIFO non-stall interrupt (PMC leaf 1) when reached; the Linux driver uses it to wake fence
  waiters.
- FB_FLUSH (0x24).
- MEM_OP_A (0x28) / MEM_OP_B (0x2c): memory operations from the channel. MEM_OP_B bits 31:27 select the operation: 5 SYSMEMBAR_FLUSH,
  6 SOFT_FLUSH, 9 MMU_TLB_INVALIDATE, 0xd L2_PEERMEM_INVALIDATE, 0xe L2_SYSMEM_INVALIDATE, 0xf L2_CLEAN_COMPTAGS, 0x10
  L2_FLUSH_DIRTY. For a TLB invalidate, MEM_OP_A bits 29:2 hold the page directory address >> 12 and bits 31:30 its aperture
  (0 VRAM, 2 coherent, 3 non-coherent sysmem); MEM_OP_B bit 0 = 1 for all PDBs, bit 1 = 1 to skip the GPC TLBs, bits 7:0 hold
  the operand high bits for operations that take an address.
- SET_REFERENCE (0x50): sets the channel's reference count, which software reads back from USERD offset 0x48 (read only for
  software; the USERD layout is defined in the class header `cla06f.h`).
- CRC_CHECK (0x7c), YIELD (0x80).

Fences in the Linux Kepler path: emit = SEMAPHOREA..D with the fence address, the 32-bit sequence number and operation RELEASE
(RELEASE_WFI = EN, RELEASE_SIZE = 16BYTE), followed by NON_STALL_INTERRUPT 0; a cross-channel wait = SEMAPHOREA..D with operation
ACQ_GEQ and ACQUIRE_SWITCH = ENABLED.

### 10.9 Software methods

Methods that PGRAPH flags as ILLEGAL_MTHD are given to the driver (section 14.4). The only one the sources implement for KEPLER_A/B
and KEPLER_COMPUTE_A/B is method 0x1528 (SET_SHADER_EXCEPTIONS): data != 0 writes 0x419e44 = 0xffffffff and 0x419e4c = 0xffffffff;
data == 0 writes 0 to both. The Linux driver also offers a software object class (NVIF_CLASS_SW_GF100) that user space binds on
subchannel 7; its methods are handled by the driver, not the hardware.

## 11. Rendering and compute state

### 11.1 Engines and classes

| Class | Name | Chips | Engine |
|---|---|---|---|
| 0xa097 | KEPLER_A | GK104, GK106, GK107 | PGRAPH 3D |
| 0xa197 | KEPLER_B | GK110, GK110B, GK208, GK208B | PGRAPH 3D |
| 0xa0c0 | KEPLER_COMPUTE_A | GK104, GK106, GK107 | PGRAPH compute |
| 0xa1c0 | KEPLER_COMPUTE_B | GK110, GK110B, GK208, GK208B | PGRAPH compute |
| 0xa040 | KEPLER_INLINE_TO_MEMORY_A | GK104, GK106, GK107 | PGRAPH (inline data upload) |
| 0xa140 | KEPLER_INLINE_TO_MEMORY_B | GK110 and later | PGRAPH |
| 0x902d | FERMI_TWOD_A | all | PGRAPH 2D |
| 0xa0b5 | KEPLER_DMA_COPY_A | all | copy engines (section 13.1) |

The method lists are in [NVE0Kepler.Methods3D.md](NVE0Kepler.Methods3D.md) and
[NVE0Kepler.MethodsOther.md](NVE0Kepler.MethodsOther.md). KEPLER_B differs from KEPLER_A only by two added methods (0x02c4
SET_GLOBAL_LOAD_VIA_TEXTURE, 0x0ddc SET_SM_QUADRANT_SELECTION_CONTROL). FERMI_TWOD_A is described in [NVC0Fermi.md](NVC0Fermi.md).
The GPU uses Kepler-generation SASS (SM 3.0 on GK104/GK106/GK107, SM 3.5 on GK110/GK110B/GK208/GK208B); the instruction set is in
[ShaderIsa.md](ShaderIsa.md).

### 11.2 Global buffers per channel

PGRAPH needs three circular buffers that the driver allocates once (shared by all channels) in instance memory of the kind whose
contents may be lost over suspend (they are rebuilt, not saved), and maps into each channel's address space. The page pool and the
bundle CB are mapped with the privileged bit set (PTE bit 1). On Kepler the attribute CB is mapped without it (the reference sets
it for the attribute CB only from GP100 on):

| Buffer | Alignment | Size | Registers (written through the context "mmio list", section 11.5) |
|---|---|---|---|
| Page pool | 0x100 | 0x8000 bytes | 0x40800c = VA >> 8, 0x408010 = 0x80000000; 0x419004 = VA >> 8, 0x419008 = 0; Kepler also 0x4064cc = 0x80000000 |
| Bundle CB | 0x100 | 0x3000 bytes on all Kepler parts | 0x408004 = VA >> 8, 0x408008 = 0x80000000 \| (size >> 8); 0x418808 = VA >> 8, 0x41880c = 0x80000000 \| (size >> 8); 0x4064c8 = (state_limit << 16) \| token_limit |
| Attribute CB | 0x1000 | 0x20 * (attrib_nr_max + alpha_nr_max) * total TPCs | 0x418810 = 0x80000000 \| (VA >> 12); 0x419848 = 0x10000000 \| (VA >> 12) |

Bundle limits: state_limit = min(bundle_min_gpm_fifo_depth, size / 0x20) with the depth 0x180 (GK208: 0xc2); token_limit 0x600
(GK104), 0x7c0 (GK110), 0x600 (GK110B), 0x200 (GK208). Attribute constants on every Kepler part: attrib_nr_max 0x324,
attrib_nr 0x218, alpha_nr_max 0x7ff, alpha_nr 0x648. These are the values the Linux driver uses.

How the sizes follow from the register fields (NVIDIA's `hw_gr_gk20a.h`, nvgpu, for the same registers on GK20A):

| Register | Field | Unit and limit |
|---|---|---|
| 0x408010 SCC_PAGEPOOL | bits 7:0 TOTAL_PAGES, bits 15:8 MAX_VALID_PAGES, bit 31 VALID | pages of 256 bytes; TOTAL_PAGES = 0 means the hardware maximum of 0x80 pages, that is 0x8000 bytes. This is why the page pool is 0x8000 bytes and the register is written 0x80000000 |
| 0x4064cc PD_PAGEPOOL | bits 7:0 TOTAL_PAGES, bit 31 VALID | as above |
| 0x408008 SCC_BUNDLE_CB_SIZE | bits 10:0 size in 256-byte units, bit 31 VALID | 0x3000 bytes = 0x30 units. nvgpu's GK20A production value is 0x18 units (0x1800 bytes) |
| 0x4064c8 PD_AB_DIST_CFG2 | bits 11:0 TOKEN_LIMIT, bits 27:16 STATE_LIMIT | STATE_LIMIT counts 32-byte bundle granules (hence size / 0x20); GK20A uses a minimum GPM FIFO depth of 0x62 and an initial token limit of 0x100 |
| 0x405830 DS_TGA_CONSTRAINTLOGIC | bits 11:0 ALPHA_CBSIZE, bits 27:16 BETA_CBSIZE | |
| PPC +0x0c0 CBM_CFG / +0x0e4 CBM_CFG2 | bits 15:0 start offset, bits 27:16 size, bit 28 (CFG only) timeslice mode | nvgpu gives both size fields a granularity of 0x20, the 0x20 factor in the attribute CB size; GK20A defaults 0x240 (CFG, beta) and 0x648 (CFG2, alpha) |

The discrete-chip values (bundle CB 0x3000, attrib_nr 0x218, attrib_nr_max 0x324, alpha_nr_max 0x7ff, the token limits) are not in
any NVIDIA header for those chips; they come from the Linux driver only (section 19).

### 11.3 Attribute and alpha buffer distribution

For each channel, after the buffer addresses:

1. 0x405830 = (beta << 16) | alpha, where alpha = alpha_nr (0x648) and beta = attrib_nr (0x218).
2. 0x4064c4 = ((alpha / 4) << 16) | 0xffff (maximum batches).
3. Walk every present PPC (GPC g, PPC p, skipping PPCs absent from the GPC's PPC mask), with running offsets bo = 0 and
   ao = attrib_nr_max * total TPCs:
   - PPC(g, p, 0x0c0) = (1 << 28) | ((beta * tpcs_in_ppc) << 16) | bo; bo += attrib_nr_max * tpcs_in_ppc.
   - PPC(g, p, 0x0e4) = ((alpha * tpcs_in_ppc) << 16) | ao; ao += alpha_nr_max * tpcs_in_ppc.
4. Every Kepler part (GK104, GK110, GK110B, GK208) also patches 0x17e91c and 0x17e920 with their current values (the LTC values
   are carried into the context unchanged).

### 11.4 Images, textures and samplers

- Texture headers (TIC, 32 bytes) and samplers (TSC, 32 bytes) use the Fermi layouts ([NVC0Fermi.md](NVC0Fermi.md)), except that
  TEXHEAD word 3 bits 30 and 31 (Fermi ANISO_CLAMP_AT_MAX_LOD and ANISO_POW2) are reserved on Kepler.
- Kepler has no hardware image descriptors for shader stores: image loads and stores are lowered by the compiler to address
  arithmetic plus global memory access (Mesa does this for every chip before Maxwell). Typed loads without a format are not
  supported (NVK leaves out STORAGE_READ_WITHOUT_FORMAT on Kepler).
- Kepler texture instructions take operands in "Kepler order": set SET_TEXTURE_INSTRUCTION_OPERAND to ORDERING_KEPLER_ORDER.
- The texture constant buffer index: Mesa binds the bindless texture handles in constant buffer 15 for 3D and 7 for compute.
- NVK reserves one sampler for TXF (texel fetch) on Kepler.

### 11.5 Golden context image

PGRAPH context switching saves and restores a per-channel image whose layout belongs to the FECS firmware. The driver builds one
"golden" image at the first channel creation and copies it into every new channel's context buffer.

Building it (all on a temporary channel whose instance block has GR context pointer 0x210/0x214 = buffer VA + 0x80000, bit 2 set
in the low word):

1. 0x404170 = 0x12 (force front-end power on); wait (2 s) for bit 4 to clear.
2. Reset FECS (0x409614 = 0x70, 10 us, set bits 0x700, 10 us, read back).
3. 0x404170 = 0x10 (automatic); wait for bit 4 to clear.
4. 0x40802c = 1 (initialise the SCC RAM).
5. Allocate 0x80000 + context size bytes, map them into the channel.
6. Make the channel current:
   - NVIDIA firmware: FECS method 0x03 (bind pointer) with 0x80000000 | (instance address >> 12) (section 8.2); then write
     the image header words 0x1c = 1, 0x20 = 0, 0x28 = 0, 0x2c = 0.
   - nouveau firmware: 0x409840 = 0x80000000; 0x409500 = 0x80000000 | (instance >> 12); 0x409504 = 1; wait for 0x409800 bit 31.
7. Write the initial state (MC_UNK260 = 0 first):
   1. Register lists hub, gpc_0, zcull, gpc_1, tpc, ppc ([NVE0Kepler.GrContext.md](NVE0Kepler.GrContext.md)).
   2. Wait idle; save 0x404154 and write 0 to it.
   3. Page pool, bundle, attribute CB and attribute distribution (sections 11.2, 11.3), written directly to the registers.
   4. Kepler extra bits ("unkn"): set 0x418c6c bit 0, 0x41980c bit 4, 0x41be08 bit 2, 0x4064c0 bit 31, 0x405800 bit 27,
      0x419c00 bit 3.
   5. Floorsweeping (section 11.6).
   6. Wait idle; load the ICMD bundle list; restore 0x404154; load the method list (both in
      [NVE0Kepler.GrContext.md](NVE0Kepler.GrContext.md)).
   7. MC_UNK260 = 1. GK110 and GK110B: set 0x419eb0 bit 12. Wait idle.
8. Save the image:
   - NVIDIA firmware: FECS method 0x09 (WFI golden save) with 0x80000000 | (instance >> 12); then clear 0x409b00 bit 31.
   - nouveau firmware: clear 0x409b04 bit 31, write 0x409000 = 0x100 (fake context-switch request); wait (2 s) for 0x409b00 bit 31
     to clear.
9. Copy the context-size bytes at offset 0x80000 out as the golden image. Clear 0x210/0x214.

Each real channel gets its own "mmio list": a 0x1000-byte buffer (0x100-aligned, mapped privileged in the channel VM) of
(register, value) word pairs that the FECS firmware applies when it first loads the context. The list holds the page pool, bundle
and attribute registers of 11.2 and 11.3 with the channel's own VAs, the attribute distribution of 11.3 and the two LTC values
(11.3 step 4). The channel's context buffer (context-size bytes) is then filled with a copy of the golden image, after which the header
words are overwritten:

| Firmware | Context image words written per channel |
|---|---|
| nouveau's | 0x00 = number of (register, value) pairs in the mmio list; 0x04 = mmio list VA >> 8 |
| NVIDIA's | 0xf4 = 0; 0xf8 = 0; 0x10 = number of pairs; 0x14 = mmio list VA bits 31:0; 0x18 = VA bits 63:32; 0x1c = 1; 0x20 = 0; 0x28 = 0; 0x2c = 0 |

The NVIDIA firmware's context header (the first 0x100 bytes of the FECS part of the image) is named in NVIDIA's
`hw_ctxsw_prog_gk20a.h` (nvgpu), which also explains the values above:

| Byte offset | Field | Encoding |
|---|---|---|
| 0x08 | NUM_GPCS | GPC count in the image |
| 0x10 | PATCH_COUNT | number of (register, value) pairs in the patch ("mmio") list |
| 0x14 / 0x18 | PATCH_ADR_LO / PATCH_ADR_HI | patch list GPU virtual address |
| 0x1c | ZCULL mode | 1 = NO_CTXSW (zcull state not saved; what the Linux driver writes), 2 = SEPARATE_BUFFER (saved to the buffer at 0x20) |
| 0x20 | ZCULL_PTR | zcull save buffer VA >> 8 (0 when not used) |
| 0x28 | PM | bits 2:0 PM mode (0 no context switch of the performance monitors, 1 context-switched); bits 5:3 SMPC mode. 0 = monitors not saved |
| 0x2c | PM_PTR | PM save buffer VA >> 8 (0 when not used) |
| 0x3c | MISC_OPTIONS | bit 3 verification features (0 = disabled) |
| 0xa0 | PRIV_ACCESS_MAP_CONFIG | bits 1:0: 0 allow all register accesses from the channel, 2 use the access map |
| 0xa4 / 0xa8 | PRIV_ACCESS_MAP_ADDR_LO / HI | access map address |
| 0xac | TIMESTAMP_BUFFER_CONTROL | bits 15:0 number of records |
| 0xb0 / 0xb4 | TIMESTAMP_BUFFER_PTR_HI / PTR | HI: bits 27:0 address high bits, bits 29:28 target (0 VRAM, 2 coherent, 3 non-coherent sysmem) |
| 0xec | EXTENDED_BUFFER_CONTROL | bits 15:0 offset, bits 23:16 size |
| 0xf0 | CONTEXT_ID | |
| 0xf4 | NUM_SAVE_OPS | number of context saves (by its name); the Linux driver writes 0 |
| 0xf8 | NUM_RESTORE_OPS | number of context restores; the Linux driver writes 0 |
| 0xfc | MAGIC | 0x600dc0de |

The GPCCS (local) part of the image has its own 0x100-byte header: 0x0c private register control offset, 0xf4 PPC information
(bits 15:0 PPC count, bits 31:16 PPC mask), 0xf8 TPC count, 0xfc magic 0xad0becab. A FECS timestamp record is 128 bytes and its
high magic word is 0x600dbeef.

### 11.6 Floorsweeping, screen tiles, zcull and SM IDs

Unit counts: GPC count from 0x409604 bits 4:0, ROP count from 0x409604 bits 20:16, TPCs per GPC from GPC(g, 0x2608) bits 4:0,
PPC TPC masks from GPC(g, 0x0c30 + p*4).

Screen tile row offset by total TPC count: 15 -> 6, 14 -> 5, 13 -> 2, 11 -> 7, 10 -> 6, 7 and 5 -> 1, 3 -> 2, 2 and 1 -> 1; any
other count: the first of 3, 5, 7, 11, 13, ..., 61 that does not divide the TPC count (3 if none).

Tile to GPC map (one entry per TPC):

1. Sort GPC indices by TPC count, largest first.
2. mul = 2 if (gpc_nr * tpc_max) is odd, else 1; denom = gpc_nr * tpc_max * mul.
3. For each sorted GPC i: frac[i] = tpc_nr * gpc_nr * mul; err[i] = frac[i] + i * tpc_max * mul - denom/2.
4. Repeat until every TPC has a tile: for each sorted GPC j, if 2*err[j] >= denom, give the next tile to GPC j and
   err[j] += frac[j] - denom; otherwise err[j] += frac[j].

SM IDs: walk TPC index t outer, GPC g inner; each existing (g, t) gets the next SM number.

Zcull (at PGRAPH init):

1. For tile groups of 8: GPC broadcast 0x418980 + (i/8)*4 = for each tile j, (running count of tiles already given to the same
   GPC) << (j * 4).
2. For each GPC: GPC(g, 0x0914) = (row_offset << 8) | tpc_nr[g]; GPC(g, 0x0910) = 0x00040000 | total TPCs;
   GPC(g, 0x0918) = ceil(0x800000 / total TPCs).
3. GPC broadcast 0x41bfd4 (= 0x418000 + 0x3fd4) = ceil(0x800000 / total TPCs).

Floorsweep registers in the golden context:

1. For each SM: TPC(g, t, 0x698) = sm, TPC(g, t, 0x4e8) = sm, GPC(g, 0x0c10 + t*4) = sm, TPC(g, t, 0x088) = sm;
   GPC(g, 0x0c08) = GPC(g, 0x0c8c) = tpc_nr[g].
2. TPCs per GPC, 4 bits per GPC, 8 GPCs per word: 0x405870 + i*4 and 0x406028 + i*4.
3. ROP mapping: pack tile[i] & 7 into 5-bit fields, 6 per word (data[i/6] at bits (i%6)*5), for 32 tiles. Compute shift and ntpcv:
   ntpcv = total TPCs, shifted left (counting shifts) until bit 4 is set. Then
   - 0x418bb8 = (total << 8) | row_offset; 0x418b08 + i*4 = data[i] (i = 0..5).
   - 0x41bfd0 = (total << 8) | row_offset | (ntpcv << 16) | (shift << 21) | ((32 % ntpcv) << 24);
     0x41bfe4 = for i = 1..6, ((1 << (i + 5)) % ntpcv) << ((i - 1) * 5); 0x41bf00 + i*4 = data[i].
   - 0x4078bc = (total << 8) | row_offset; 0x40780c + i*4 = data[i].
4. Alpha/beta tables, 32 rows: for row i, atarget = max(total * i / 32, 1), btarget = total - atarget. Walk GPCs and PPCs; each PPC
   gives all its TPCs to the side that is currently short (alpha while atarget < btarget), alternating sides after any PPC that got
   TPCs. Build 8-bit-per-GPC masks; write 0x406800 + i*0x20 + j (alpha) and 0x406c00 + i*0x20 + j (beta), 4 GPCs per word.
5. Distribution skip table: 0x4064d0 + i*4 = 0 for i = 0..7.
6. 0x405b00 = (total TPCs << 8) | GPC count.
7. 0x419f78: GK104 clears bits 0 and 3; GK110 and later clear bit 3. Bit 3 set disables loads in fragment-shader helper invocations.

### 11.7 Compute launch (QMD)

Compute work is launched from a 256-byte queue meta-data structure (QMD version 00_06 on Kepler; layout in
[NVE0Kepler.MethodsOther.md](NVE0Kepler.MethodsOther.md)) placed in GPU memory at a 256-byte boundary:

1. Once per channel: SET_SHADER_LOCAL_MEMORY (TEMP_ADDRESS) with the scratch buffer; then the per-SM local memory size twice,
   as SET_SHADER_LOCAL_MEMORY_NON_THROTTLED_A/B/C (0x02e4-0x02ec) and SET_SHADER_LOCAL_MEMORY_THROTTLED_A/B/C (0x02f0-0x02f8):
   A = size bits 39:32, B = size bits 31:0, C = MAX_SM_COUNT (bits 8:0). Mesa uses size = scratch total / SM count with the low
   word rounded down to 0x8000 bytes, and MAX_SM_COUNT = 0xff. SET_SHADER_LOCAL_MEMORY_WINDOW (LOCAL_BASE) = 0xff << 24 and
   SET_SHADER_SHARED_MEMORY_WINDOW (SHARED_BASE) = 0xfe << 24; CODE_ADDRESS = the shader heap base. Mesa also writes
   SET_SPA_VERSION (0x0310; MINOR bits 7:0, MAJOR bits 15:8) = 0x400 on GK110+ and 0x300 on GK104, that is SPA version 4.0 and 3.0,
   and, on GK110+ only, SET_CWD_REF_COUNTER (0x0248; SELECT bits 5:0, VALUE bits 23:8) for every counter i = 63 down to 0 with
   VALUE 0x380 (data 0x38000 | i), followed by SERIALIZE.
   - SPA version: NVIDIA's own 3D client (`src/common/unix/nvidia-3d/src/nvidia-3d-kepler.c` and `nvidia-3d-init.c` in
     nvidia-open-gpu-kernel-modules 535.113.01) explains that SET_SPA_VERSION only tells NVIDIA's simulators (AModel, fmodel)
     which shader ISA version to model and has no effect on real hardware. NVIDIA's statement is about the 3D-class method
     (KEPLER_A 0xa097, also at 0x0310 with the same fields); the compute-class method of the same name and layout is assumed to
     behave alike. The SPA version is the ISA version and need not equal
     the SM version (NVIDIA's table maps SM 6.0 and 6.1 to SPA 5.5 and SM 6.2 to SPA 5.6; it has no Kepler rows), so Mesa's 3.0
     and 4.0 for SM 3.0 and SM 3.5 parts are labels, not a rule. A driver for real hardware may skip the method.
   - CWD reference counters: there are 64 (SELECT is 6 bits), each loaded with a 16-bit VALUE. They are tied to QMD launches
     only through the QMD 01_06 and 01_07 fields (same positions in both; 01_06 is defined in KEPLER_COMPUTE_A's header only)
     CWD_REFERENCE_COUNT_ID (bits 357:352), CWD_REFERENCE_COUNT_DELTA_MINUS_ONE (365:358),
     CWD_REFERENCE_COUNT_INCR_ENABLE (367) and CWD_REFERENCE_COUNT_DECR_ENABLE (371) ([NVE0Kepler.MethodsOther.md](NVE0Kepler.MethodsOther.md)),
     whose names say that a launch can increment or decrement the selected counter by DELTA_MINUS_ONE + 1 (when exactly is
     not stated). The 00_06 QMD that Mesa and NVK build has no such
     fields, so with 00_06 the counters only need their initial value. What the work distributor does when a counter reaches a
     limit is not documented (section 19).
2. Fill the QMD: invalidate texture header/sampler/constant caches as needed; RELEASE_MEMBAR_TYPE = FE_SYSMEMBAR,
   CWD_MEMBAR_TYPE = L1_SYSMEMBAR; API_VISIBLE_CALL_LIMIT = NO_CHECK; SASS_VERSION = 0x30; PROGRAM_OFFSET (from CODE_ADDRESS);
   grid (CTA_RASTER_WIDTH/HEIGHT/DEPTH) and block (CTA_THREAD_DIMENSION0..2); SHARED_MEMORY_SIZE aligned to 0x100;
   SHADER_LOCAL_MEMORY_LOW_SIZE from the shader header; SHADER_LOCAL_MEMORY_CRS_SIZE = 0x800; L1_CONFIGURATION (16, 32 or 48 KiB
   shared memory); REGISTER_COUNT; BARRIER_COUNT; constant buffer 0 (user data, up to 64 KiB) and the driver's auxiliary buffer
   (Mesa uses CB 7, 2 KiB) with CONSTANT_BUFFER_VALID bits.
3. SEND_PCAS_A (0x02b4) = QMD address >> 8; SEND_SIGNALING_PCAS_B (0x02bc) = 3, that is INVALIDATE (bit 0) and SCHEDULE (bit 1);
   then SERIALIZE before dependent work.
4. Indirect dispatch: copy the three grid dimensions into the QMD before launch (Mesa patches 8 bytes at QMD offset 48 and 4 bytes at
   offset 54) using a memory copy from the GPU command stream.

### 11.8 Zero-bandwidth clears (ZBC)

PGRAPH and the L2 keep tables of 16 clear colours and 16 clear depths; entry 0 means "disabled". At init the driver loads:

| Entry | Kind | Value |
|---|---|---|
| colour 1 | format 1 (zero) | all words 0 |
| colour 2 | format 2 (unorm one) | DS words 0x3f800000 x4, L2 words 0xffffffff x4 |
| colour 3 | format 4 (float) | all 0 |
| colour 4 | format 4 (float) | 0x3f800000 x8 |
| depth 1 | format 1 | 0 |
| depth 2 | format 1 | 0x3f800000 (1.0) |

Writing colour entry n: 0x405804..0x405810 = four DS words (only if the format is non-zero), 0x405814 = format, 0x405820 = n,
0x405824 = 4. Then the L2 side: 0x17ea44 = n, 0x17ea48..0x17ea54 = four L2 words. Depth entry n: 0x405818 = value, 0x40581c =
format, 0x405820 = n, 0x405824 = 5; L2: 0x17ea44 = n, 0x17ea58 = value. Unused entries are written with format 0.

### 11.9 3D pipeline notes

- Initial 3D state: Mesa writes SET_TEXTURE_INSTRUCTION_OPERAND (0x07fc) = 1 (ORDERING = KEPLER_ORDER, Kepler 3D classes only)
  and SET_MAX_TI_WARPS_PER_BATCH (0x075c, bits 5:0) = 3, sets the TIC/TSC pools, uploads its macros, and (NVK) sets
  SET_SHADER_SCHEDULING to OLDEST_THREAD_FIRST and SET_MAX_TI_WARPS_PER_BATCH to 3.
- Shader code: each program begins with a 0x50-byte shader program header (SPH, see [ShaderIsa.md](ShaderIsa.md)); NVK aligns
  programs to 0x80 bytes and points the program offset 0x30 bytes before the header, so the code after it is 0x80-aligned.
- Vertex attribute buffering (VAB) needs a 256 KiB memory area on Fermi and Kepler (NVK allocates it per queue).
- Scratch (local memory) is sized per warp: Mesa uses 64 warps per SM on Kepler when computing the total.
- The SM count for scratch sizing comes from GETPARAM GRAPH_UNITS (section 17).

## 12. Display

Kepler display is the GF119 ("NVD9") EVO display: same register layout, same channel classes apart from version numbers, same
supervisor interrupts. The full description, including the core/base/overlay/cursor channel methods, the supervisor sequence and the
SOR/DAC/PIOR programming, is in [DisplayEvo.md](DisplayEvo.md).

| Class | GK104, GK106, GK107 | GK110, GK110B, GK208, GK208B |
|---|---|---|
| Display root | 0x9170 GK104_DISP | 0x9270 GK110_DISP |
| Core channel (DMA) | 0x917d | 0x927d |
| Base channel (DMA) | 0x917c | 0x927c |
| Overlay channel (DMA) | 0x917e | 0x917e |
| Overlay immediate | 0x917b | 0x917b |
| Cursor | 0x917a | 0x917a |

Head, DAC and SOR counts are read from the hardware as on GF119. The differences from GF119 are in the SOR HDMI block, which moved
to 0x690000:

| Register | Use |
|---|---|
| 0x616798 + head*0x800 | HDMI control: bit 30 enable, bits 20:16 max audio packets, bits 6:0 rekey (mask 0x401f007f) |
| 0x690000 + head*0x400 | AVI infoframe CTRL: bit 0 ENABLE, bit 4 OTHER, bit 8 SINGLE, bit 9 CHECKSUM_HW |
| 0x690004 + head*0x400 | AVI infoframe STATUS |
| 0x690008-0x690018 + head*0x400 | AVI infoframe HEADER, then SUBPACK words 0-3 (subpack 0 low/high, subpack 1 low/high) |
| 0x690080 + head*0x400 | ACR_CTRL (audio clock regeneration packet), table 12a |
| 0x6900c0 + head*0x400 | GCP (general control packet) CTRL: bit 0 ENABLE, bit 4 OTHER, bit 8 SINGLE |
| 0x6900c4 + head*0x400 | GCP STATUS |
| 0x6900cc + head*0x400 | GCP SUBPACK: bits 7:0 SB0 (0x01 SET_AVMUTE, 0x10 CLR_AVMUTE), bits 15:8 SB1, bits 23:16 SB2 |
| 0x690100 + head*0x400 | generic (vendor-specific) infoframe CTRL: bit 0 ENABLE, bit 4 OTHER, bit 8 SINGLE, bit 12 HBLANK, bit 16 AUDIO |
| 0x690104 + head*0x400 | generic infoframe STATUS |
| 0x690108-0x690128 + head*0x400 | generic infoframe HEADER (0x108) and SUBPACK words 0-7 (0x10c-0x128) (the Linux driver writes only header and subpack 0) |

The field names of the 0x690000 block come from envytools (`rnndb/display/g80_pdisplay.xml`, array PHDMI, GK104 to GV100; four
instances at stride 0x400).

Table 12a, ACR_CTRL (0x690080 + head*0x400):

| Bits | Field | Values |
|---|---|---|
| 0 | PACKET_ENABLE | |
| 16 | FREQS_ENABLE | |
| 20 | PRIORITY | |
| 27:24 | FREQS | 0x3 32 kHz, 0x0 44.1 kHz, 0x2 48 kHz, 0x8 88.2 kHz, 0xa 96 kHz, 0xc 176.4 kHz, 0xe 192 kHz |
| 31 | CTS_SOURCE | 0 software, 1 hardware-measured CTS |

So the Linux value 0x82000000 selects hardware CTS with the 48 kHz code and leaves the packet and frequency enables at 0; the
0x6900cc = 0x10 write is a GCP that clears AV mute.

Enabling HDMI: disable 0x6900c0 bit 0, write 0x6900cc = 0x10, set 0x6900c0 bit 0; write 0x690080 = 0x82000000; then write the
control register. Writing an infoframe: clear its enable bit, write header and subpacks (packed as in the HDMI specification), set
the enable bit. Disabling: clear 0x616798 bit 30 and the enable bits of 0x690100, 0x6900c0 and 0x690000.

Overlay channel state in the display's register mirror starts at 0x665000 (GK104 overlay method lists map method m to
0x665000 + m). DisplayPort, HDA audio and backlight are as on GF119.

## 13. Video and other engines

### 13.1 Copy engines

Up to three copy engines (CE0, CE1, CE2, from PTOP), each with its own runlist, decoding class 0xa0b5 KEPLER_DMA_COPY_A (methods in
[NVE0Kepler.MethodsOther.md](NVE0Kepler.MethodsOther.md)). Registers per instance (base 0x104000 + inst*0x1000):

| Register | Use |
|---|---|
| +0x904 | interrupt enable |
| +0x908 | interrupt status (W1C): bit 0 BLOCKPIPE, bit 1 NONBLOCKPIPE, bit 2 LAUNCHERR |
| +0xf14 | launch error code, bits 3:0 (write 0 to clear) |

Launch error codes: 0 NO_ERR, 1 2D_LAYER_EXCEEDS_DEPTH, 2 INVALID_ARGUMENT, 3 MEM2MEM_RECT_OUT_OF_BOUNDS, 4 SRC_LINE_EXCEEDS_PITCH,
5 SRC_LINE_EXCEEDS_NEG_PITCH, 6 DST_LINE_EXCEEDS_PITCH, 7 DST_LINE_EXCEEDS_NEG_PITCH, 8 BAD_SRC_PIXEL_COMP_REF, 9 INVALID_VALUE,
0xa UNUSED_FIELD, 0xb INVALID_OPERATION.

A copy is programmed with OFFSET_IN/OFFSET_OUT, pitches or block-linear parameters (SET_SRC_*, SET_DST_*), LINE_LENGTH_IN and
LINE_COUNT, optional remapping (SET_REMAP_*) and semaphore release, then LAUNCH_DMA with the transfer type, layouts and semaphore
mode. Clock gating offsets in 0x020200: CE0 0x10, CE1 0x14, CE2 0x1c.

### 13.2 Video decode (MSVLD, MSPDEC, MSPPP) and encode (MSENC)

| Engine | Base | Class | Role |
|---|---|---|---|
| MSVLD | 0x084000 | 0x95b1 GK104_MSVLD | bitstream (variable-length) decode |
| MSPDEC | 0x085000 | 0x95b2 GK104_MSPDEC | picture decode |
| MSPPP | 0x086000 | 0x90b3 GF100_MSPPP | post-processing |
| MSENC | 0x1c2000 | 0x90b7 (envytools name VENC_GK104) | H.264 encode; present in PTOP and in the clock-gating list, not supported by the open drivers. Base, class, falcon version 4 (code 0x4000, data 0x1800 bytes), PMC interrupt bit 16, PMC enable bit 18, MMU fault engine 0x19 and hub client 0x1b are from envytools (`docs/hw/vdec/pvenc.rst`, `docs/nvrm/rnndb/nvrm_object.xml`) |

Each is a falcon ([Falcon.md](Falcon.md)) loaded by the host as in section 8.4, with init writes +0x010 = 0xfff2 and
+0x01c = 0xfff2. The engines are reached through FIFO channels on their own runlists; context pointers in the instance block are
MSVLD 0x270, MSPDEC 0x250, MSPPP 0x260, MSENC 0x290. The decode command protocol is defined by NVIDIA's video firmware, which the
open drivers load from files taken from the proprietary driver (`nouveau/nvXX_fuc084`, `nvXX_fuc085`, `nvXX_fuc086` and their
data files). The decode protocol (the VP5 firmware's method interface, picture-parameter structures for MPEG-1/2,
VC-1 and H.264, the bitstream and slice buffers, and the order of the MSVLD/MSPDEC/MSPPP submissions) is in
[NVE0Kepler.Video.md](NVE0Kepler.Video.md), from Mesa's `nvc0_video*.c` and `nouveau_vp3_video*.c`. The MSENC method interface is
not described by any source (section 19).

### 13.3 Other units

- PMU (falcon at 0x10a000): section 8.3, used for MEMX and PGOB.
- PTHERM, voltage and fan: section 15.
- I2C and AUX: GF119-style pads, see [NVC0Fermi.md](NVC0Fermi.md); AUX interrupts in 0xdc60/0xdc68 (4 bits per port).
- Secure engines (SEC/MSENC) are not used by the reference drivers on these chips.

## 14. Interrupts

### 14.1 Top level (PMC)

One PCI interrupt (MSI or legacy INTx). Two trees:

- Stall tree, leaf 0: 0x000100 status, 0x000640 per-source enable. Non-stall tree, leaf 1: 0x000104, 0x000644.
- Master enable per leaf: 0x000140 / 0x000144. The handler writes 0 to both on entry (reading 0x000140 back) and 1 to both on exit
  (re-arm).
- With MSI, re-arm the MSI by writing 0xff to byte 0x68 of the PCI config space (through the 0x088000 mirror) at the end of every
  interrupt.
- GK208/GK208B use the GK20A MC variant: same registers and bit positions, without MC_UNK260.

Source bits are in table 5.1a. Engine bits not in the table (copy and video engines) come from the PTOP device table's
interrupt field (PTOP-described engines use bits within 0xffffefff; PGRAPH is 0x00001000). The reference enables in 0x000640 only the
sources it has a handler for (block all with a mask of 0, then allow the wanted bits), and dispatches each pending bit to its unit.

### 14.2 Timer, PRIV ring, bus, FB, LTC

- PTIMER (bit 0x00100000): 0x009100 bit 0 = alarm reached (W1C). Alarm time in 0x009420; enable mask 0x009140.
- PRIV ring (bit 0x40000000): status in 0x120058 (bits 15:8 hub stations, bits 31:16 ROP stations) and 0x12005c (GPC stations);
  per-station error registers as in [NVC0Fermi.md](NVC0Fermi.md). Acknowledge: 0x12004c bits 5:0 = 2, then wait for them to
  read 0.
- PBUS (bit 0x10000000): bus errors (bad PRI accesses), as on Fermi.
- LTC (bit 0x02000000): 0x00017c is a bitmask of LTCs with pending interrupts. For LTC c and each slice s, read
  0x141020 + c*0x2000 + s*0x400; bits 15:0 are: 0x1 IDLE_ERROR_IQ, 0x2 IDLE_ERROR_CBC, 0x4 IDLE_ERROR_TSTG, 0x8 IDLE_ERROR_DSTG,
  0x10 EVICTED_CB, 0x20 ILLEGAL_COMPSTAT, 0x40 BLOCKLINEAR_CB, 0x100 ECC_SEC_ERROR, 0x200 ECC_DED_ERROR, 0x400 DEBUG,
  0x800 ATOMIC_TO_Z, 0x1000 ILLEGAL_ATOMIC, 0x2000 BLKACTIVITY_ERR. Write the value back to clear.
- FB (bits 0x08002000): FB unit errors; nouveau only reports them.

### 14.3 PFIFO

0x002100 & 0x002140; acknowledge each handled bit by writing it to 0x002100.

| Bit | Name | Handling |
|---|---|---|
| 0x00000001 | BIND_ERROR | code in 0x00252c bits 7:0: 1 BIND_NOT_UNBOUND, 2 SNOOP_WITHOUT_BAR1, 3 UNBIND_WHILE_RUNNING, 5 INVALID_RUNLIST, 6 INVALID_CTX_TGT, 0xb UNBIND_WHILE_PARKED |
| 0x00000010 | PIO_ERROR | report |
| 0x00000100 | SCHED_ERROR | code in 0x00254c bits 7:0; 0x0a CTXSW_TIMEOUT: recovery 15.7 |
| 0x00010000 | CHSW_ERROR | read 0x00256c, write it back |
| 0x00800000 | FB_FLUSH_TIMEOUT | report |
| 0x01000000 | LB_ERROR | report |
| 0x08000000 | DROPPED_MMU_FAULT | read 0x00259c and report |
| 0x10000000 | MMU_FAULT | for each set bit (unit) in 0x00259c: read 0x002800..0x00280c + unit*16, write BIT(unit) to 0x00259c, recover (15.7) |
| 0x20000000 | PBDMA_INTR | for each set bit in 0x0025a0: service PBDMA n (below), write BIT(n) to 0x0025a0 |
| 0x40000000 | RUNLIST | for each runlist bit in 0x002a00: write the bit back (update completed; wake waiters) |
| 0x80000000 | ENGINE / non-stall | write the bit, signal the non-stall event (semaphore NON_STALL_INTERRUPT) |

An unhandled bit is masked off in 0x002140 and acknowledged.

MMU fault decode (0x00280c): bits 3:0 reason, bit 6 hub client (else GPC client), bit 7 write, bits 12:8 client, bits 28:24 GPC.
The unit index of 0x00259c is the engine's MMU fault ID. Reasons: 0 PDE, 1 PDE_SIZE, 2 PTE, 3 VA_LIMIT_VIOLATION,
4 UNBOUND_INST_BLOCK, 5 PRIV_VIOLATION, 6 RO_VIOLATION, 7 WO_VIOLATION, 8 PITCH_MASK_VIOLATION, 9 WORK_CREATION,
0xa UNSUPPORTED_APERTURE, 0xb COMPRESSION_FAILURE, 0xc UNSUPPORTED_KIND, 0xd REGION_VIOLATION, 0xe BOTH_PTES_VALID,
0xf INFO_TYPE_POISONED. The fault registers of unit u: 0x002800 + u*16 = instance block address >> 12, 0x002804 = faulting VA
bits 31:0, 0x002808 = VA bits 63:32, 0x00280c = the decode above.

MMU fault engine IDs (the unit index; gk104 table, used by every Kepler chip):

| ID | Engine | ID | Engine |
|---|---|---|---|
| 0x00 | GR | 0x10 | MSVLD |
| 0x01 | DISPLAY | 0x11 | MSPPP |
| 0x02 | CAPTURE | 0x13 | PERF |
| 0x03 | IFB | 0x14 | MSPDEC |
| 0x04 | BAR1 | 0x15 | CE0 |
| 0x05 | BAR2 | 0x16 | CE1 |
| 0x06 | SCHED | 0x17 | PMU |
| 0x07-0x0e | HOST0-HOST7 | 0x18 | PTP |
| 0x0f | HOSTSR | 0x19 | MSENC |
| | | 0x1b | CE2 |

Hub clients (bit 6 set), 0x00 to 0x1f in order: VIP, CE0, CE1, DNISO, FE, FECS, HOST, HOST_CPU, HOST_CPU_NB, ISO, MMU, MSPDEC,
MSPPP, MSVLD, NISO, P2P, PD, PERF, PMU, RASTERTWOD, SCC, SCC_NB, SEC, SSYNC, GR_CE, CE2, XV, MMU_NB, MSENC, DFALCON, SKED, AFALCON.

GPC clients (bit 6 clear; GPC number in bits 28:24): 0x00-0x0b L1_n, T1_n, PE_n for n = 0..3 (three IDs per n, in that order);
0x0c RAST; 0x0d GCC; 0x0e GPCCS; 0x0f-0x12 PROP_0 to PROP_3; 0x13-0x1e L1_n, T1_n, PE_n for n = 4..7; 0x1f GPM; 0x20-0x23
LTP_UTLB_0 to LTP_UTLB_3; 0x24 GPC_RGG_UTLB.

Fault recovery (per faulting unit, after decoding):

1. If the engine is one whose fault was raised on purpose by the context-switch-timeout recovery (15.7), recover that engine and
   stop here.
2. Engine 0x04 (BAR1): rewrite 0x001704 (section 7.4 step 5) and flush twice. Engine 0x05 (BAR2): rewrite 0x001714 and flush
   twice. Engine 0x03 (IFB): read and rewrite 0x001718 unchanged. By its position next to BAR1_BLOCK (0x001704) and BAR2_BLOCK
   (0x001714), whose rewrite re-binds those BARs, 0x001718 is probably the IFB's block (instance) register, but no source names
   it (section 19).
3. Look up the channel by the instance address; if there is one, recover its whole channel group (15.7). A fault with no channel
   is only reported.

PBDMA n (base 0x040000 + n*0x2000):

1. stat0 = +0x108 & +0x10c; method = +0x0c0 (subchannel bits 18:16, method bits 13:2); data = +0x0c4; channel = +0x120 bits 11:0.
2. If stat0 bit 23 (DEVICE) is set, the method belongs to a software object: give (channel, subchannel, method, data) to the
   driver's software-method handler; if handled, do not report it.
3. If any of 0xc67fe000 is set in stat0, the channel is broken: mark it in error (stop it and kill its work; 15.7).
4. Write +0x0c0 = 0x80600008, then +0x108 = stat0.
5. stat1 = +0x148 & +0x14c (host copy engine errors: 1 RE_ILLEGAL_OP, 2 RE_ALIGNB, 4 PRIV, 8 ILLEGAL_MTHD, 0x10 ILLEGAL_CLASS);
   report and write back.

INTR_0 bit names: 0x1 MEMREQ, 0x2 MEMACK_TIMEOUT, 0x4 MEMACK_EXTRA, 0x8 MEMDAT_TIMEOUT, 0x10 MEMDAT_EXTRA, 0x20 MEMFLUSH,
0x40 MEMOP, 0x80 LBCONNECT, 0x100 LBREQ, 0x200 LBACK_TIMEOUT, 0x400 LBACK_EXTRA, 0x800 LBDAT_TIMEOUT, 0x1000 LBDAT_EXTRA,
0x2000 GPFIFO, 0x4000 GPPTR, 0x8000 GPENTRY, 0x10000 GPCRC, 0x20000 PBPTR, 0x40000 PBENTRY, 0x80000 PBCRC, 0x100000 XBARCONNECT,
0x200000 METHOD, 0x400000 METHODCRC, 0x800000 DEVICE, 0x2000000 SEMAPHORE, 0x4000000 ACQUIRE, 0x8000000 PRI,
0x20000000 NO_CTXSW_SEG, 0x40000000 PBSEG, 0x80000000 SIGNATURE.

### 14.4 PGRAPH

At entry: stat = 0x400100; trapped method 0x400704 (subchannel bits 18:16, method bits 13:2), data 0x400708, code 0x400110, class
0x404200 + subc*4 (subchannels 0-3), channel instance 0x409b00 bits 27:0.

| Bit | Name | Handling |
|---|---|---|
| 0x00000001 | NOTIFY | acknowledge (only used for cycle statistics) |
| 0x00000010 | ILLEGAL_MTHD | software method (10.9), matched on the low byte of the class (0x97 3D, 0xc0 compute); if not handled, report only. The reference does not kill the channel |
| 0x00000020 | ILLEGAL_CLASS | report only |
| 0x00080000 | FECS | context-switch firmware interrupt (below) |
| 0x00100000 | DATA_ERROR | report the code in 0x400110 (names as on NV50, [NV50Tesla.md](NV50Tesla.md)); report only |
| 0x00200000 | TRAP | sub-unit traps (below) |

Each handled bit is written to 0x400100; at the end write 0x400500 = 0x00010001 to let FIFO feed PGRAPH again.

Traps (0x400108; after handling a unit, write its bit to 0x400108):

| Bit | Unit | Status register; clear by writing |
|---|---|---|
| 0x00000001 | DISPATCH | 0x404000 bits 29:0; 0xc0000000 |
| 0x00000002 | M2MF | 0x404600; 0xc0000000 |
| 0x00000008 | CCACHE | 0x408030; 0xc0000000 |
| 0x00000010 | SHADER | 0x405840; 0xc0000000 |
| 0x00000040 | UNK6 | 0x40601c; 0xc0000000 |
| 0x00000080 | MACRO | 0x404490 (PC 0x404494, opcode 0x40449c); 0xc0000000 |
| 0x00000100 | SKED | 0x407020 bits 29:0; 0x40000000 |
| 0x01000000 | GPC | 0x400118 bit per GPC; handle that GPC, write its bit to 0x400118 |
| 0x02000000 | ROP | for each ROP: 0x410070 + r*0x400 (ZROP), 0x410144 + r*0x400 (CROP); 0xc0000000 to both |

GPC g (status GPC(g, 0x2c90)): bit 0 GPC ROP (GPC(g, 0x420) bits 29:0 and 0x434/0x438/0x43c details; clear 0x420 = 0xc0000000),
bit 1 GPC(g, 0x900), bit 2 GPC(g, 0x1028), bit 3 GPC(g, 0x824) (each cleared with 0xc0000000); bits 16+t: TPC t, then write the bit
to GPC(g, 0x2c90).

TPC t (status TPC(g, t, 0x508)): bit 0 TEX (0x224), bit 1 SM (below), bit 2 (0x084), bit 3 (0x48c), bit 4 (0x430); each cleared
with 0xc0000000 to the register in brackets.

SM trap: warp error TPC(g, t, 0x648) bits 15:0, global error TPC(g, t, 0x650); clear 0x648 = 0 and write the global value back to
0x650. Warp error codes: 1 STACK_ERROR, 2 API_STACK_ERROR, 3 RET_EMPTY_STACK_ERROR, 4 PC_WRAP, 5 MISALIGNED_PC, 6 PC_OVERFLOW,
7 MISALIGNED_IMMC_ADDR, 8 MISALIGNED_REG, 9 ILLEGAL_INSTR_ENCODING, 0xa ILLEGAL_SPH_INSTR_COMBO, 0xb ILLEGAL_INSTR_PARAM,
0xc INVALID_CONST_ADDR, 0xd OOR_REG, 0xe OOR_ADDR, 0xf MISALIGNED_ADDR, 0x10 INVALID_ADDR_SPACE, 0x11 ILLEGAL_INSTR_PARAM2,
0x12 INVALID_CONST_ADDR_LDC, 0x13 GEOMETRY_SM_ERROR, 0x14 DIVERGENT, 0x15 WARP_EXIT. Global error bits: 0x1 SM_TO_SM_FAULT,
0x2 L1_ERROR, 0x4 MULTIPLE_WARP_ERRORS, 0x8 PHYSICAL_STACK_OVERFLOW, 0x10 BPT_INT, 0x20 BPT_PAUSE, 0x40 SINGLE_STEP_COMPLETE,
0x20000000 ECC_SEC_ERROR, 0x40000000 ECC_DED_ERROR, 0x80000000 TIMEOUT.

FECS interrupt (status 0x409c18, acknowledge by writing bits to 0x409c20):

- With nouveau's firmware: bit 0 = firmware error, code in 0x409814: 1 bad command, 2 command queue overflow, 3 bad firmware
  method. For code 3 the method is in class 0x409808, address 0x40980c (subchannel bits 18:16, method bits 13:2), data 0x409810.
  Bit 19 (0x00080000) = FECS watchdog timeout: dump the falcon state for debugging and acknowledge.
- Any other bit (and every bit with NVIDIA's firmware): report, dump the FECS and GPCCS state, acknowledge. None of these
  handlers resets PGRAPH or the channel; recovery only happens through the FIFO paths of 15.7.

### 14.5 PMU, thermal, GPIO, display

- PMU (bit 0x01000000): section 8.3.
- PTHERM (bit 0x00040000): the Linux driver does not use thermal interrupts on Kepler; it polls the temperature. The threshold
  interrupt registers that exist from G84 on are listed in section 15.2.
- GPIO (bit 0x00200000): 0x00dc00 & 0x00dc08 and 0x00dc80 & 0x00dc88 (layout in section 5.8); write the handled bits back to the
  status registers. AUX: 0x00dc60 & 0x00dc68.
- PDISP (bit 0x04000000): as GF119 ([DisplayEvo.md](DisplayEvo.md)).

### 14.6 Copy engines and video engines

- Copy engine (PTOP interrupt bit): read 0x104908 + inst*0x1000 & 0x104904 + inst*0x1000. Bit 0 BLOCKPIPE and bit 1 NONBLOCKPIPE
  are reported and acknowledged; bit 2 LAUNCHERR: read 0x104f14 + inst*0x1000 bits 3:0 (codes in 13.1), write 0 to it, acknowledge
  the bit. Acknowledge any remaining bits by writing them.
- Video falcons: falcon interrupt registers (+0x008 status, +0x004 clear), as in [Falcon.md](Falcon.md).

## 15. Power, clocks, thermal, reset

### 15.1 Clocks

Reference: crystal (27 MHz or 25 MHz, section 1.2), plus fixed 100 MHz and 108 MHz sources.

Domains (the index selects the registers below; the VBIOS column is the domain's position in the VBIOS performance-level
entries):

| Index | Domain | VBIOS position | Use |
|---|---|---|---|
| 0 | gpc | 0 | graphics core |
| 1 | rop | 2 | ROP/L2 |
| 2 | hubk07 | 1 | hub clock |
| 7 | hubk06 | 4 | hub clock; its PLL (0x1370e0) can also feed domains 8 and above |
| 8 | hubk01 | 5 | hub clock |
| 0xc | pmu | 7 | PMU |
| 0xe | vdec | 6 | video decode |
| - | mem | 3 | memory (section 15.3) |

Reading a PLL at base B: coefficients C = B + 4; P = C bits 21:16, N = bits 15:8, M = bits 7:0; fractional fN (16 bits) where
present. Output = (ref * N + ((fN + 4096) * ref >> 13)) / (M * P) (no fN term for PLLs without it); a PLL whose control word
B bit 0 (enable) is clear outputs 0.

| PLL | Reference | Notes |
|---|---|---|
| 0x00e800, 0x00e820 | crystal | P forced to 1 |
| 0x132020 (memory reference PLL) | divider read at 0x137320/0x137330 | fN = 0x132030 bits 31:16 |
| 0x132000 (memory PLL) | output of 0x132020 | P = 2 if C bit 28 set, else 1: the P field is the single bit 28 (the reclock writes (P - 1) << 28 \| N << 8 \| M under mask 0x103fffff, [NVE0Kepler.MemoryReclock.md](NVE0Kepler.MemoryReclock.md) section 3) |
| 0x137000 + idx*0x20 (idx 0, 1, 2, 7) | divider read at 0x137120 + idx*4 / 0x137140 + idx*4 | per-domain PLLs |

Divider read, for a source register S and a divider register D (domain dividers: S = 0x137160 + idx*4, D = 0x1371d0 + idx*4;
PLL references: S = 0x137120 + idx*4, D = 0x137140 + idx*4):

- S bits 1:0 = 0: crystal; if S bits 17:16 = 3, 108 MHz instead.
- S bits 1:0 = 2: 100 MHz.
- S bits 1:0 = 3: a VCO: 0xe820 if S bit 8 is set, else 0xe800. If D bit 31 is set, output = 2 * vco / ((D & 0x3f) + 2), else the vco.

Memory clock source: 0x1373f4 bits 3:0 = 1 selects PLL 0x132020, 2 selects PLL 0x132000.

Domain clock (idx):

1. idx < 7: if 0x137100 bit idx is set, the domain runs from its PLL (0x137000 + idx*0x20) and uses the PLL post-divider field;
   else from the divider (S = 0x137160 + idx*4, D = 0x1371d0 + idx*4) and the divider post-divider field.
2. idx >= 7: S = 0x137160 + idx*4. If S bits 1:0 = 3 and S bit 8 is set, the PLL path: S bit 30 selects PLL 0x1370e0 (the PLL of
   domain 7), otherwise the divider output is used, in both cases with the PLL post-divider field. Otherwise the divider path.
3. Final post-divider at 0x137250 + idx*4: when bit 31 is set, out = 2 * in / (field + 2), field = bits 13:8 (PLL path) or bits
   5:0 (divider path).

Choosing settings for a target frequency f in a domain:

1. Divider path: source = 27000 or 108000 kHz exactly: dsrc 0 (or 0x00030000 for 108 MHz), no source division; 100000 kHz:
   dsrc 2. Otherwise dsrc 3 (VCO from the current source register) and, for idx < 7, a source divider: div = min(2 * vco / f, 65),
   at least 2, ddiv = div - 2. Then a post-divider computed the same way from the result: mdiv.
2. PLL path, only if the divider path is not exact and idx is in mask 0xff87 (domains 0, 1, 2 and 7-15):
   - idx <= 7: compute P, N, M with the domain PLL's limits from the VBIOS PLL table and reference = divider read of
     S = 0x137120 + idx*4, D = 0x137140 + idx*4. Search: P = vco_max / f clamped to [min_p, max_p]; M from
     lM = (ref + max_in) / max_in (at least min_m) to hM = (ref + min_in) / min_in (at most max_m); for each M,
     N = round(f * P * M / ref); skip N < min_n, stop at N > max_n; keep the smallest error. Coefficients = (P << 16) | (N << 8) | M.
   - idx > 7: the input is the hubk06 frequency of the same performance level.
   - Then a post-divider from the PLL output, as in step 1.
3. Take whichever path is closer (the divider path on a tie). Divider path: ssel = 0, ddiv |= 0x80000000 if non-zero,
   mdiv = 0x80000000 | div if non-zero. PLL path: ssel = 1 << idx, dsrc = 0x40000100, mdiv = 0x80000000 | (div << 8) if non-zero.

Programming (stages run for all domains before the next stage; stage masks list the domains the stage applies to: 0x7f, 0x7f,
0xff80, 0xff, 0xff80, 0x7f, 0xff80):

1. Domains with no PLL selected: 0x1371d0 + idx*4 (mask 0x8000003f) = ddiv; 0x137160 + idx*4 = dsrc.
2. idx < 7: clear 0x137100 bit idx; wait for 0x137100 bit idx to read 0 (domain switched to the divider).
3. idx >= 7: clear 0x137160 + idx*4 bit 8.
4. PLL at 0x137000 + idx*0x20 (domains 0..7): clear control bit 2 and bit 0; if a PLL setting is wanted: write C = coefficients,
   set bit 0, clear bit 4, wait for bit 17 (lock), set bit 4, set bit 2.
5. Post-divider 0x137250 + idx*4: mask 0x3f00 (PLL path) or 0x3f (divider path) = mdiv.
6. idx < 7 with ssel: set 0x137100 bit idx; wait for it to read back set.
7. idx >= 7 with ssel: set 0x137160 + idx*4 bits 30 and 8.

Because of the stage masks, step 1 and the divider-mode select apply only to domains 0-6, the PLL step to domains 0-7, and the
final post-divider (step 5) only to domains 7 and up; domains 0-6 get their post-divider through the divider or PLL setting
alone. A domain whose computed frequency is 0 (not part of the new level) is skipped by every stage.

Performance levels come from the VBIOS performance table and the boost/cstep tables ([VideoBios.md](VideoBios.md)). A level change
is: raise voltage if needed, memory reclock (15.3), domain clocks, lower voltage if possible.

### 15.1a PCIe link speed

The Linux driver (gk104) changes the link speed in one step: it limits the requested speed to the capability (0x08c1c0 bits 17:16)
and to the link-control target (config 0xa8 bits 1:0), writes 0x08c040 bits 19:18 and sets bit 0 (LTSSM_DIRECTIVE = change speed).
It does not wait for completion.

NVIDIA's nvgpu (`common/xve/xve_gp106.c`, for GP106; the register names in `hw_xp_gp106.h` and `hw_xve_gp106.h`) gives the full
sequence that the hardware expects for the same 0x08c040 register, with link status read from config 0x88 (bits 19:16 speed:
1 = 2.5, 2 = 5.0, 3 = 8.0 GT/s; bits 25:20 width):

1. Save the XVE ASPM control (XVE 0x150, PRIV_XV) and disable L0s and L1 (bits 7 and 8).
2. Set XP_DL_MGR (0x08b8c0) bit 2 SAFE_TIMING.
3. Wait (up to 500 ms) until 0x08c040 shows LTSSM_STATUS idle and LTSSM_DIRECTIVE normal.
4. Write the target speed (bits 19:18) and a target width equal to the current width (bits 22:20); repeat the write until it
   reads back.
5. Set LTSSM_DIRECTIVE = change speed. Poll (up to 500 ms) until the status is idle and the directive has returned to normal; a
   read of 0xffffffff means the device fell off the bus.
6. Read the link status; if the speed is not the target, retry from step 3, up to 10 times. If it still fails, write the current
   speed back as the target and report an error.
7. Restore XP_DL_MGR and the ASPM control.

Which of steps 1, 2 and 4 Kepler needs is not stated anywhere: the XP_DL_MGR and PRIV_XV registers are documented only for GP106
(section 19, hardware tests). envytools places this CONFIG_LINK register (PPCI_2 at 0x08c000) on GK104 and later and gives the same speed encoding up to
TU102, so the register itself is the same on Kepler and GP106; only the extra steps are unconfirmed.

### 15.2 Voltage, speedo, thermal, fans

Voltage:

- Mode selection: PWM mode is used only when the DCB GPIO table has a line with function 0x81 (VID_PWM) and the VBIOS voltage
  table is of type PWM; otherwise GPIO VID mode. A PWM-type table without the 0x81 GPIO is reported as a mismatch and falls back
  to GPIO VID mode.
- PWM regulator (VBIOS voltage table type PWM): 0x020340 = divider, 0x020344 = 0x80000000 | duty. The divider is
  27648000 / pwm_freq (the NVIDIA driver's reference); duty = ceil((uV - base) * divider / range); read back:
  uV = base + range * duty / divider. base, range and frequency come from the VBIOS voltage table.
- GPIO VID regulator: the VID bits are driven on the GPIO lines named by the VBIOS (VID function GPIOs), with the VID-to-voltage
  map from the VBIOS voltage table.
- Speedo (silicon speed grade, used by the boost tables): 0x122634 = 0; read fuse 0x3a8; 0x122634 = 0x41.

Fuses: read through 0x021100 + offset while 0x022400 bit 11 and 0x021000 bit 0 are set (save and restore both around the read).

Temperature: valid only if fuse 0x1a8 reads 1. Setup: mask 0x020008 bits 0x80008000 to 0x80000000, mask 0x02000c bits 0x80000003
to 0, wait 20 ms. The temperature in degrees Celsius is 0x020400. The Linux driver polls it on Kepler (the gk104 thermal code has
no interrupt handler and uses the polling alarm path) and compares it with the VBIOS thermal thresholds (fan boost, down-clock,
critical, shutdown).

The hardware also has threshold interrupts and an automatic slowdown. The Linux driver uses the interrupts only on G84 to GF1xx
parts (`therm/g84.c`), and envytools (`rnndb/pm/ptherm.xml`) lists the registers for G84 and later without an upper limit, so
they are expected on Kepler too but untested there (section 19, hardware tests):

| Register | Fields | Source |
|---|---|---|
| 0x020000 CTRL_0 | 2-bit direction per source: bits 1:0 threshold CRIT, 3:2 threshold 1, 5:4 threshold 2, 7:6 threshold 3, 9:8 threshold 4, 11:10 / 13:12 / 15:14 inputs 0-2, 17:16 power budget (a guess in envytools); direction 0 disabled, 1 rising, 2 falling, 3 both. Bits 24:20 read-only "above/below" state of thresholds CRIT, 1, 2, 3, 4 (the sense alternates: CRIT, 2 and 4 read 1 when above, 1 and 3 read 1 when below); bits 27:25 input states | envytools |
| 0x020100 INTR | bit 0 threshold 3, 1 threshold 4, 2 CRIT, 3 threshold 1, 4 threshold 2, 5-7 inputs 0-2, 8 power budget (a guess in envytools), 9-14 thresholds 5-10 (G94+); thresholds 5-10 take their directions from 0x020108 | envytools |
| 0x0200fc INTR_DISPATCH | per INTR bit: 0 deliver to PMC, 1 to the PMU falcon (interrupt 12). envytools' text says PMC line 19; the Linux gf100/gk104 interrupt tables put PTHERM at PMC bit 18 (0x00040000), which is what a Kepler driver should use | envytools (GT215+) |
| 0x020134 INTR_EN | per INTR bit enable | envytools (GT215+) |
| 0x020480 / 0x020484 | threshold CRIT (Linux: shutdown) / its hysteresis | Linux g84.c (state bit 20 of 0x020000) |
| 0x0204c4 | threshold 1 (Linux: fan boost) | Linux g84.c |
| 0x0204c0 | threshold 2 (Linux: critical) | Linux g84.c |
| 0x020414 | threshold 4 (Linux: down-clock) | Linux g84.c |
| 0x020110 THERMAL_PROTECT_FSRM_CFG_0 | per-threshold slowdown settings: bits 7:0 CRIT, 15:8 threshold 4, 23:16 threshold 2 | envytools (G94+) |
| 0x020074 FSRM_CFG_5 | clock divider applied on a threshold: bits 2:0 CRIT, 6:4 threshold 2, 10:8 threshold 4; bits 26:24 current divider (read-only); bit 31 force the alternative divider | envytools (GF100+) |
| 0x020138 | divider offsets per threshold (CRIT 2:0, threshold 2 6:4, threshold 4 10:8; offset = 8 * value) | envytools (GF100+) |
| 0x020160 / 0x020180 (4 each) | FSRM_2 / FSRM_3: bits 5:0 divider, 15:8 FSRM | envytools (GF100+) |
| 0x0201e0 (4) | FSRM_STATUS: bits 5:0 current divider, 15:8 current FSRM, bit 17 FSRM_3 active, bit 18 FSRM_4 active, bit 19 thermal protection active | envytools (GF100+) |

The G84-style interrupt use (Linux g84.c): write 0x020000 = 0x3ff (both directions for thresholds CRIT, 1, 2, 3, 4), program the
thresholds, and on an interrupt read 0x020100 & 0x3ff. The hardware has no hysteresis, so the driver emulates it: when a threshold
fires and its register holds the threshold, it is reprogrammed to (threshold - hysteresis) and the state becomes "above";
otherwise it is set back to the threshold and the state becomes "below", corrected by the current temperature. Acknowledge with
0x020100 = 0xffffffff and PBUS 0x001100 = 0x00010000.

Fans:

- PWM output: the fan GPIO line's 0x00d610 + line*4 bits 4:0 give the PWM unit: 0x1c -> PWM 0, 0x19 -> PWM 1, 0x00 or 0x1e ->
  PTHERM PWM ("2"). Enabling PWM 0/1 sets the line's bit 6 (mask 0xc0 = 0x40).
- PWM 0/1: 0x00e114 + n*8 = divider, 0x00e118 + n*8 = duty | 0x80000000; clock = crystal * 1000 / 20 Hz.
- PTHERM PWM: 0x0200d8 bits 12:0 = divider (keep the upper bits), 0x0200dc = duty | 0x40000000; clock = crystal * 1000 / 10 Hz.
- Tachometer (gf119 therm init, used by Kepler, after the sensor setup above): set 0x00e720 bits 1:0 = 2; if the DCB has a fan
  tach GPIO: 0x00d79c bits 7:0 = its line, 0x00e724 = crystal (kHz) * 1000, set 0x00e720 bit 0 (count revolutions per second);
  then clear 0x00e720 bit 1. Speed in RPM = (0x00e728 bits 15:0) * 60 / 2 when 0x00e720 bit 0 is set (two pulses per
  revolution assumed by the reference).

Shutdown of PTHERM (suspend): 0x020000 = 0, 0x020100 = 0xffffffff, 0x001100 = 0x00010000.

### 15.3 Memory reclock

GDDR5 and DDR3 reclock follow the NVIDIA driver's sequence, driven by the VBIOS memory tables (ramcfg, timing and training tables,
[VideoBios.md](VideoBios.md)). The sequence runs as a MEMX script on the PMU (section 8.3), because the memory is unusable for
software while it runs. Outline of the GDDR5 sequence as the Linux driver performs it:

1. Block the host (MEMX ENTER). The reference does not wait for vertical blank here (section 8.3).
2. Adjust MR1 (drive and termination) for the new level, disable 0x10f200 bit 11, set training mode (0x10f910/0x10f914, mask
   0x01020000 = 0x000c0000).
3. Stop refresh: 0x10f210 = 0 (REFRESH_AUTO off), 1 us, 0x10f310 = 1 (REFRESH), 1 us; precharge: set 0x10f200 bit 31,
   0x10f314 = 1 (PRECHARGE), clear 0x10f200 bit 31; 0x10f090 = 0x61 then 0xc000007f, 1 us.
4. Switch the memory clock: through the reference PLL 0x132020 and the memory PLL 0x132000 (0x132040 bit 16, 0x1373f0 source bits,
   0x10f200 mode bits 0x18008000, 0x10f808, 0x62c000 = 0x0f0f0000 during the switch), with the PLL lock waits; the exact path
   depends on whether the new level uses the memory PLL ("mode 2") or the reference PLL only.
5. Program timings from the VBIOS timing entry: 0x10f290-0x10f2ac, 0x10f248, 0x10f2cc, 0x10f2e8, 0x10f604, 0x10f614, 0x10f610,
   0x10f870, 0x10f250, 0x10f24c, 0x10f224, and the ramcfg-dependent controls 0x10f65c, 0x10f6b8/0x10f6bc, 0x10f694, 0x10f60c,
   0x10f670, 0x10f82c, 0x10f830, 0x10f824, 0x10f698/0x10f69c, 0x100770, 0x100750, 0x100710 (wait for bit 31), 0x100778,
   0x10fec4/0x10fec8.
6. 0x10f090 = 0x4000007e, 2 us; precharge (0x10f314 = 1), refresh (0x10f310 = 1), refresh auto on (0x10f210 = 0x80000000).
7. Retrain if the VBIOS asks for it (0x10f910/0x10f914 with 0xbc0e0000 / 0xa4010000, then wait for 0x110974 + part*0x1000 bits
   3:0 = 0 on each active partition).
8. Write the mode registers: GDDR5 MR0 at 0x10f300, MR1-MR7 at 0x10f330-0x10f348 (4 bytes apart), MR8 at 0x10f354, MR15 at
   0x10f34c; DDR3 MR0 0x10f300, MR1 0x10f304, MR2 0x10f320.
9. Final training (0x10f910/0x10f914 with 0xbc0f0000), 0x10f318, 0x10f978, unblock (MEMX LEAVE).

The complete sequence, with every condition controlled by a rammap, ramcfg or timing field, the transition configuration, the PLL
calculation, the mode-register values and the shorter DDR3 sequence, is in
[NVE0Kepler.MemoryReclock.md](NVE0Kepler.MemoryReclock.md). That file also maps the VBIOS fields to NVIDIA's published Memory Clock
and Memory Tweak Table specifications. Most of the 0x10f4xx-0x10f9xx controls it writes still have no name in any source.

### 15.4 Power gating of GPCs (PGOB)

The reference driver only ever turns power gating off ("enable = false"), before PGRAPH init:

GK104 (only if fuse 0x31c bit 0 is set):

1. 0x000200: clear bit 12, read back, set bit 27 (0x08000000); wait 50 ms.
2. 0x10a78c: set bit 1, set bit 0, clear bit 0.
3. 0x020004: bits 31:30 = 01 (0x40000000; "enable" would be 11).
4. Wait 50 ms.
5. 0x10a78c: clear bit 1, set bit 0, clear bit 0.
6. 0x000200: clear bit 27, set bit 12, read back.
7. GK104-family PRIV workaround: for each value v in the chip's list (GK104 0x04, 0x06, 0x0c, 0x0e; GK106 0x02, 0x04, 0x0a; GK107
   0x02), with ctrl = v << 24, run the 0x00c800 sequence twice: once with 0x8000a41f | ctrl and 6 data words, once with
   0x80000421 | ctrl and 1 data word. Sequence: 0x00c800 = 0, 0x00c808 = 0, 0x00c800 = control, wait for 0x00c800 bit 30, write
   0x00c804 = 0 the given number of times, 0x00c800 = 0.

GK110, GK110B, GK208: the same PMC and 0x10a78c framing, plus 0x0206b4 (mask 0, value 0) and a fixed table of writes, each followed
by a wait for bit 31 of the same register to clear: 0x020520 = 0xfffffffc; 0x020524 = 0xfffffffe, 0xfffffffc, 0xfffffff8,
0xffffffe0; 0x020530 = 0xfffffffe; 0x02052c = 0xfffffffa, 0xfffffff0, 0xffffffc0, 0xffffff00, 0xfffffc00, 0xfffcfc00,
0xfff0fc00, 0xff80fc00; 0x020528 = 0xfffffffe, 0xfffffffc.

### 15.5 Clock gating

Engine-level clock gating (ELCG) is controlled per engine through 0x020200 + offset: GR 0x00, MSPDEC 0x04, MSPPP 0x08, MSVLD 0x0c,
CE0 0x10, CE1 0x14, MSENC 0x18, CE2 0x1c. nouveau enables it only when asked (option NvPmEnableGating):

1. Apply the block-level clock gating (BLCG) lists ([NVE0Kepler.GrInit.md](NVE0Kepler.GrInit.md)). PGRAPH: GK104 and GK110 only in
   the reference (applied at PGRAPH init, 7.5 step 5). FB: every chip, applied at FB init (7.4 step 3.3); GK104/106/107 use the
   gk104 FB list (`gk104/blcg/unk_0`, `vm_0`, `main_0`, `bcast_0`), GK110, GK110B and GK208 the same list with `gk110/blcg/unk_0`
   in place of the first, which differs only in 0x100d10 = 0xc242 (gk104: 0xc244) and 0x100d48 = 0xc242 (gk104: 0x0242).
2. For each present engine: 0x020200 + offset bits 15:8 = 0x45 (engine idle filter and mantissa).
3. 0x020288 = 0x00001000 (FECS idle filter), 0x02028c = 0x00001000 (hub MMU idle filter).
4. For each present engine: bits 7:0 = 0x45 (clock: RUN -> AUTO).

Before suspend or unload: bits 7:0 = 0x54 for each engine (clock back to RUN, power AUTO).

### 15.6 Reset

PMC_ENABLE (0x000200) bit per unit, written 0xffffffff at init. Kepler bits used by the reference: PFIFO 0x00000100, PGRAPH
0x00001000, PMU 0x00002000; other engines take their reset bit from the PTOP device table. Resetting a unit: clear its bit, read
back, set it, read back. MC_UNK260 (0x000260) is set to 0 around falcon code uploads and set back to 1 (GK104-GK110B; absent on
GK208).

### 15.7 Recovery

Channel error (PBDMA fatal bits, MMU fault, context-switch timeout; PGRAPH interrupts and traps are only reported by the reference
and do not start a recovery):

1. Block the channel's runlist (0x002630 bit), disable the channel (0x800004 bit 11), and preempt (0x002634).
2. Remove the channel from the runlist; wait for the runlist's PBDMAs to go idle (0x003080 + n*4 bits 15:13 = 0).
3. For each engine still holding the channel (ENGINE_STATUS, table 5.4a): reset that engine (PMC_ENABLE).
4. Submit the updated runlist; clear the fault state (0x00262c = BIT(runlist)); unblock the runlist; wait for the update.

Context-switch timeout (SCHED_ERROR 0x0a): for each engine whose status shows a context switch waiting (busy and ctxsw):

1. Block the runlist.
2. Find the channel (or TSG) on that engine; trigger an MMU fault on every engine holding it: mask PFIFO bit 0x100 in 0x002140,
   write 0x100 to 0x002100, then 0x002a30 + engine*4 = 0x100 | engine MMU fault ID.
3. Allow the runlist (the hardware keeps it disabled until the fault is handled).
4. When the MMU fault arrives, 0x002a30 + engine*4 bit 8 tells that it was triggered: clear it, re-enable 0x002140 bit 8, and recover
   the channel as above.

### 15.8 Suspend and resume

The reference driver tears the units down in the reverse of the init order (section 7) and brings them back with the normal init
path; nothing Kepler-specific is saved by the hardware.

Suspend (each unit's fini, in the reverse of the init order; if any unit fails, the units already stopped are initialised
again and the suspend is abandoned):

1. FIFO: block its interrupt handler and stop every runlist. PGRAPH: block its interrupt handler and release the FECS and
   GPCCS falcons. The golden context image stays in system memory and is reused, so it is not rebuilt on resume.
2. PMU: mask its interrupts (0x10a014 = 0x60). PTHERM: the shutdown writes of 15.2.
3. Instance memory: copy every instance object that must survive (everything except the PGRAPH global buffers of 11.2, which are
   allocated as "contents lost on suspend") into system memory; disable BAR2 (clear 0x001714 bit 31); then save the objects that
   were set up before BAR2 existed (the BAR2 page tables themselves) through the PRAMIN window. BAR1 is disabled by clearing
   0x001704 bit 31.
4. Devinit: mark the card as needing a post, so that the VBIOS init scripts run again on resume (unless the device is only
   being powered off for unload).
5. After every unit: ELCG back to RUN (0x54, section 15.5) if clock gating was enabled, then disarm both MC interrupt leaves
   (0x000140 = 0, 0x000144 = 0, read 0x000140 back).

Resume: run the init sequence of section 7 again from 7.2. The VBIOS scripts run because of step 4 (and 0x02240c bit 1 reads 0
after a real power loss). Instance memory restores the early objects through PRAMIN, re-enables BAR2 (0x001714), then copies the
other saved objects back. FB init redoes the RAM init of 7.4 step 3.1, PGRAPH init runs in full (7.5) and the FECS/GPCCS firmware
is loaded again. Each channel's instance block and context buffer were saved with the instance objects.

NVIDIA's nvgpu (GK20A; `os/linux/module.c`, `gk20a/gk20a.c`, `common/fifo/channel.c`, `gk20a/gr_gk20a.c`) states the channel
side explicitly, and a Kepler driver can follow it so that work in flight continues after resume:

1. Wait until every engine is idle; if they do not become idle, abandon the suspend.
2. For every channel that has not been marked as timed out: disable it (or its TSG), preempt it (so that FECS saves its context
   into the context buffer), and cancel its pending completion-notifier work, waiting for any that is running. Then remove all those channels from their runlists (one runlist
   update per affected runlist) and unbind each channel (CHAN_INST = 0).
3. PGRAPH: wait for it to be empty, disable PGRAPH's GPFIFO access, clear and disable the PGRAPH interrupts and exceptions, flush
   the channel TLBs.
4. Power off the rest (MM, FIFO, copy engines, interrupts masked).
5. On resume, after the normal init (which on nvgpu keeps the software state, the golden image and the global buffers allocated),
   bind every such channel again and resubmit the runlists with them.

A channel preempted this way restarts from its saved context. The Linux nouveau driver does not preempt channels at suspend; it
only stops the runlists. The global buffers of 11.2: nouveau allocates them as "contents may be lost" and does not rebuild them;
nvgpu keeps the same buffers; whether their contents must survive a context restore is not stated anywhere (section 19).

## 16. Quirks and workarounds

| Chips | Quirk | Handling |
|---|---|---|
| GK104, GK106, GK107 | GPC power gating (PGOB) state at boot | turn PGOB off before PGRAPH init (15.4), gated by fuse 0x31c bit 0 |
| GK104, GK106, GK107 | PRIV access workaround after PGOB | 0x00c800 sequence (15.4 step 7) |
| GK110, GK110B, GK208 | PGOB | fixed 0x0205xx table (15.4) |
| GK104 | 0x419eb4 bit 12 | set at PGRAPH init |
| GK110, GK110B | 0x419eb4 bits 12-15 | set one by one, then clear one by one, at PGRAPH init; GK110/GK110B also set 0x419eb0 bit 12 in the golden context |
| all | 0x419f78 bit 3 disables loads in fragment helper invocations | clear it (GK104 also clears bit 0) |
| GK104 | FECS exception setup differs | 0x409ffc = 0, 0x409c14 = 0x3e3e, 0x409c24 = 0x000f0001 |
| GK110 and later | FECS exception config depends on the firmware | 0x409c24 = 0x000e0001 (nouveau) or 0x000e0000 (NVIDIA) |
| GK208, GK208B | no MC_UNK260 | skip it |
| GK208, GK208B | 1024 channels | channel ID mask 0x3ff |
| GK208, GK208B | PBDMA +0x12c TIMEOUT | 0x000f4240 at init, 1 s if the unit is the microsecond of NVIDIA's Volta manual (section 5.4); the Linux driver writes nothing there on GK104-GK110B |
| all | PBDMA method slot after an interrupt | write +0x0c0 = 0x80600008 before acknowledging |
| GK110 and later | channel groups | runlist entries for TSGs (section 10.4) |
| all | 64 KiB vs 128 KiB big pages | follow 0x100c80 bit 0, and use the same choice for the GPC MMU (0x418880) |
| all | compression tags | allocated in VRAM, base written to 0x17e8d4 (9.7); clear new ranges |
| all | display | GF119 behaviour with the HDMI block at 0x690000 (section 12) |
| GK104 | 0x418800 bit 21 / 0x41be10 bit 23 | present in the reference as a disabled tweak; not applied |

## 17. Kernel-to-user interface

The Linux driver's user-space ABI (nouveau DRM), which Mesa (Gallium nvc0 and NVK) uses on Kepler:

GETPARAM (ioctl 0x00) parameters:

| ID | Name | Value |
|---|---|---|
| 3 | PCI_VENDOR | 0x10de |
| 4 | PCI_DEVICE | PCI device ID |
| 5 | BUS_TYPE | 0 AGP, 1 PCI, 2 PCIe, 3 SoC |
| 8 | FB_SIZE | VRAM size |
| 9 | AGP_SIZE | AGP aperture size |
| 11 | CHIPSET_ID | chipset from PMC_BOOT_0 (0xe4 ...) |
| 12 | VM_VRAM_BASE | 0 |
| 13 | GRAPH_UNITS | GPC count \| (total TPCs << 8) \| (ROP count << 32) |
| 14 | PTIMER_TIME | PTIMER nanoseconds |
| 15 | HAS_BO_USAGE | 1 |
| 16 | HAS_PAGEFLIP | 1 |
| 17 | EXEC_PUSH_MAX | maximum pushes per EXEC |
| 18 | VRAM_BAR_SIZE | BAR1 size |
| 19 | VRAM_USED | VRAM in use |
| 20 | HAS_VMA_TILEMODE | support for VM_BIND tile modes |

Mesa's fallback when GRAPH_UNITS is unavailable on GK104 is 4 GPCs and 8 TPCs ((8 << 8) | 4).

Ioctls: 0x00 GETPARAM, 0x02 CHANNEL_ALLOC, 0x03 CHANNEL_FREE, 0x07 NVIF, 0x08 SVM_INIT, 0x09 SVM_BIND, 0x10 VM_INIT, 0x11 VM_BIND,
0x12 EXEC, 0x13 GET_ZCULL_INFO, 0x40 GEM_NEW, 0x41 GEM_PUSHBUF, 0x42 GEM_CPU_PREP, 0x43 GEM_CPU_FINI, 0x44 GEM_INFO.

- Buffer domains: CPU 0x1, VRAM 0x2, GART 0x4, MAPPABLE 0x8, COHERENT 0x10, NO_SHARE 0x20. Tiling is the kind and tile mode
  (section 9.6, 9.8).
- GEM_PUSHBUF: legacy submission with buffer lists and relocations; each push entry's length may carry bit 23 (no prefetch),
  which becomes GPFIFO entry bit 31 (10.6).
- VM_INIT / VM_BIND / EXEC: user-managed GPU virtual address space; VM_BIND operations MAP (0) and UNMAP (1), flag SPARSE (bit 8),
  with sync objects for waits and signals; EXEC submits pushes as (VA, length, flags) with flag 1 = no prefetch.
- CHANNEL_ALLOC returns the channel's subchannel bindings and the notifier; Gallium binds 3D on subchannel 0, compute 1,
  inline-to-memory 2, 2D 3, copy 4, software 7.

A new kernel for this hardware needs to give user space the same information: chip ID, unit counts (GPC/TPC/ROP), VRAM size, a
virtual memory interface with kinds and big pages, GPFIFO submission with fences, and the software-method/notifier behaviour of
sections 10.8 and 10.9.

## 18. Implementation checklist

1. Map BAR0, read PMC_BOOT_0, identify the chip (1.1); set BOOT_1 for little-endian.
2. Read the crystal from the strap; read the VBIOS (PROM or PRAMIN), run devinit scripts if the board was not POSTed
   ([VideoBios.md](VideoBios.md)).
3. PMC_ENABLE = 0xffffffff; PRIV ring init (7.3); PCIe and MSI.
4. Read PTOP (5.3) to find engines, runlists, reset and interrupt bits, MMU fault IDs.
5. PTIMER, FB size, LTC init and tag RAM (9.7), MMU defaults, BAR1/BAR2 page tables and BAR flush (7.4).
6. Interrupt handler skeleton: PMC leaves (14.1), unit dispatch, MSI rearm.
7. PFIFO: PBDMAs, runlists, USERD BAR1 area, interrupt enables (7.8).
8. Channels: instance block, RAMFC, VM, GPFIFO, USERD, runlist update, doorbell by USERD GP_PUT (10).
9. Copy engine channel: run a 0xa0b5 copy and a semaphore release; verify with the CPU.
10. PMU: load firmware (nouveau's own or a replacement), queues, MEMX (8.3).
11. PGOB off (15.4), PGRAPH init (7.5) with the per-chip lists, FECS/GPCCS firmware (8.2), golden context (11.5).
12. 3D and compute classes: bind on subchannels, run a compute QMD that writes memory (11.7); then a 3D clear and draw.
13. Interrupt handling for FIFO, PBDMA, PGRAPH traps, CE, LTC (14), and recovery (15.7).
14. Display: GF119 EVO bring-up, modeset, HDMI infoframes (12).
15. Thermal polling, fan control, voltage (15.2). Optional: memory and core reclock (15.1, 15.3), clock gating (15.5).
16. Video engines only if the decode firmware is available (13.2); the decode protocol is in [NVE0Kepler.Video.md](NVE0Kepler.Video.md).

## 19. Open gaps

Every gap below says what is unknown, what was searched, and how it could be settled. Searched for every item: Linux nouveau
(commit 21eda3ea), Mesa (commit 3a97c266), envytools (rnndb and docs), NVIDIA's nvgpu (GK20A and later headers), NVIDIA's
open-gpu-doc (published manuals, VBIOS table specifications, class headers) and NVIDIA's open-gpu-kernel-modules (published
register headers, which start at Kepler only for a few units such as `kepler/gk104/dev_timer.h`).

The gaps fall into three groups. Nothing in them is a value this document had to invent; each says what is recorded and why
the rest stays open.

### No public source

Nothing public answers these; a driver either works without them (as said in each item) or must supply its own design.

- gk104 RAM init: the rammap-table script count (header byte 0x14) and script pointer array (header u32 at 0x10) are the Linux
  driver's guesses; NVIDIA's Memory Clock Table specification marks those header bytes reserved. What FBIO_DELAY (0x10f65c,
  envytools name) selects, and the meaning of 0x10f584 bits 0x11000000, 0x10ecc0, 0x10f160 bit 4 and the 0x10f900-0x10f968
  training upload, are not described anywhere. The M0205/M0209 training tables have no published specification. Experiment:
  dump the VBIOS of several boards and compare header bytes 0x10-0x14 with the number and position of init scripts that NVIDIA's
  driver runs (traced with an MMIO tracer).
- Memory reclock: the sequence in [NVE0Kepler.MemoryReclock.md](NVE0Kepler.MemoryReclock.md) is complete as the Linux driver
  performs it, but most 0x10f4xx-0x10f9xx, 0x100710-0x100778, 0x1373ec-0x1373f4, 0x132028/0x132040 and 0x62c000 controls have
  no names, several VBIOS fields the Linux driver uses are "reserved" in NVIDIA's specification, and how NVIDIA chooses the
  reference frequency for the memory PLL is unknown. Settle by MMIO traces of NVIDIA's driver. A driver can perform the
  reclock exactly as recorded there without the names; what is missing is NVIDIA's own choice of reference frequency.
- Video encode (MSENC, class 0x90b7): base, class, interrupt, reset and fault IDs are known from envytools; its method interface
  and firmware protocol are not described by any source. The decode protocol is complete in
  [NVE0Kepler.Video.md](NVE0Kepler.Video.md); the decode firmware itself must still come from NVIDIA's driver.
- PMU firmware: nouveau's PMU firmware (queues, MEMX process) is its own design; NVIDIA's Kepler PMU firmware interface is not
  documented, and a new driver must supply its own PMU program (or do without MEMX, which rules out memory reclock).
- QMD version 01_07 ([NVE0Kepler.MethodsOther.md](NVE0Kepler.MethodsOther.md)): both Kepler compute class headers define it
  (KEPLER_COMPUTE_A's header also defines a 01_06 layout), but no source says which chips accept a 01_07 QMD; Mesa and NVK build
  only 00_06, and neither uses SET_QMD_VERSION (0x0288) or CHECK_QMD_VERSION (0x0290), so how a version is encoded in their
  CURRENT field is not known either. Experiment: launch a QMD with QMD_MAJOR_VERSION 1 and QMD_VERSION 7 on each chip and check
  for a PGRAPH error, then try CHECK_QMD_VERSION with candidate encodings.
  A driver that builds 00_06 QMDs, as Mesa and NVK do, does not need it.

### Hardware-internal, not needed by a driver

The reference drivers work without knowing these; a driver repeats the documented writes.

- MC_UNK260 (0x000260): toggled to 0 around falcon code uploads and back to 1 (GK104-GK110B). envytools
  (`docs/hw/bus/pmc.rst`) lists six single-bit registers at 0x260-0x274 as FIFO_ENG_UNK260, "related to PFIFO engines", and
  nothing more; no NVIDIA header names it. Experiment: upload falcon code with 0x000260 left at 1 and compare the falcon's IMEM
  read-back and start-up.
  A driver only has to repeat the Linux toggle around each upload; the meaning is hardware-internal.
- PCI config 0x41c bits 6:5: the Linux driver clears them when the device does not advertise extended tags and reads this as
  "32 tags". NVIDIA's Volta/Ampere manuals put them inside PRIV_MISC_1 bits 7:0 NUM_NPT_VC1 (section 7.3); no source describes
  the Kepler register's low byte or the link to the tag count. The Linux behaviour (clear them when extended tags are not
  supported) is all a driver needs; checking it takes a PCIe analyser: with extended tags off, count the outstanding read tags
  with the bits set and cleared.
- 0x001718 (rewritten unchanged by the MMU fault recovery for the IFB engine): no source names it; by position it is likely the
  IFB block register next to BAR1_BLOCK and BAR2_BLOCK (nvgpu `hw_bus_gk20a.h` names 0x001700-0x001714 only). Experiment: read
  0x001718 on a running board and check whether its value is an instance-block pointer in the BAR1/BAR2 format.
  A driver only has to repeat the Linux read-and-rewrite; the meaning is hardware-internal.
- PBDMA INTR_0 bit 28: the Linux driver removes it (with LBREQ) from INTR_STALL at init. No source names it: not nvgpu's GK20A to
  GV100 headers, not NVIDIA's Volta `dev_pbdma.ref.txt` (which defines no INTR_0 bits 28 or 29), not envytools. A driver
  needs nothing more than to clear it from INTR_STALL as the Linux driver does and to acknowledge it like any other INTR_0 bit;
  its meaning is hardware-internal.
- FECS/GPCCS internal context layout beyond the 0x100-byte headers (section 11.5, from nvgpu), and NVIDIA's FECS firmware method
  set beyond what nouveau and nvgpu use: not documented. nouveau's own falcon firmware is its own design.
  A driver loads the firmware and treats the image as opaque apart from the documented header, so it does not need the rest.
- CWD reference counters: the counter count, value width and the QMD 01_06/01_07 fields that use them are known (section 11.7); what
  the work distributor does when a counter reaches a limit is not documented.
  The 00_06 QMD a Kepler driver builds does not use the counters, so a driver does not need this.
- PTIMER INTERNAL_DIV width (table 5.2a): envytools' text says bits 11:8, its XML 12:8, and no NVIDIA header defines 0x009220.
  A driver writes 0 there (Linux nv41 setup), so the width does not matter to it. Check if wanted: write 0x1f << 8 and read back.

### Needs a hardware test

Documented behaviour exists for these items, but only for another chip or without a Kepler statement, so a run on real Kepler
hardware has to confirm it.

- PBDMA +0x12c TIMEOUT (section 5.4): nvgpu names the register and its 32-bit PERIOD field (GK20A, written 0xffffffff); the
  Linux driver writes 1000000 on GK208. NVIDIA's Volta manual gives the unit (microseconds) and the waits it bounds (memory and
  LB request/acknowledge timeouts, not semaphore acquires). Test on Kepler: read the reset value (Volta: 0x10000) and, with a
  small period, provoke a slow system-memory GPFIFO fetch and time the MEMACK/MEMDAT_TIMEOUT interrupt against PTIMER.
- KEPLER_C (0xa297) on discrete chips: envytools lists it for GK20A only, and the Linux and Mesa drivers bind only KEPLER_A/B on
  the discrete chips. Test: bind 0xa297 on GK104 and GK110 and expect an ILLEGAL_CLASS error.
- PCIe link speed change (section 15.1a): the full sequence (ASPM off, XP_DL_MGR safe timing, idle waits, retries) is NVIDIA's
  for GP106; on Kepler the Linux driver only writes the target and the change bit. Test: change speed on a GK104 with and without
  the GP106 steps and read the link status; check that 0x08b8c0 and XVE 0x150 hold the GP106 fields on Kepler.
- Thermal threshold interrupts and hardware slowdown (section 15.2): the registers are documented from G84 on (envytools, Linux
  g84.c) and the Linux driver uses them up to GF1xx, but never on Kepler. Test: program threshold 4 a few degrees above the
  current temperature with 0x020000 = 0x3ff and 0x020134 enabled, warm the GPU, and check the PTHERM bit of PMC_INTR and
  FSRM_STATUS (0x0201e0).
- TSG timeslice unit (section 10.4): the formula (TIMEOUT << SCALE) * 1024 ns is NVIDIA's for Volta, and nvgpu's GK20A code
  treats the unit as one microsecond; the Kepler header defines only the field positions. Test: two TSGs with busy loops and
  different timeslices, measure the switch interval with PTIMER timestamps.
- Suspend with busy channels (section 15.8): nvgpu's preempt-and-unbind sequence is for GK20A; on a discrete Kepler, check that a
  compute job preempted at suspend completes correctly after a real power cycle.
- PGRAPH global buffer sizes on the discrete chips (section 11.2): the register units are known (from nvgpu's GK20A header), but
  the discrete-chip values (bundle CB 0x3000, attrib_nr 0x218, attrib_nr_max 0x324, alpha_nr_max 0x7ff, token limits 0x600/0x7c0/
  0x200, GPM FIFO depth 0x180/0xc2) exist only in the Linux driver, and whether the buffers' contents must survive a suspend is
  not stated. Experiment: read the reset values of the PD/SCC/CBM registers on each chip.
