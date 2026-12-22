# NVIDIA video BIOS (VBIOS)

This document describes the NVIDIA video BIOS as a driver consumes it: how to find and copy the ROM image (from the GPU's
flash, from its own copy in video memory, from ACPI or the platform), how the image is laid out (PCI expansion-ROM images, the
NVIDIA "NPDE" extension, the firmware-security image), the two directory structures (BMP on NV04 to NV3x, BIT from NV4x onwards),
and every table a driver reads through them: the init (devinit) scripts and their interpreter, the display configuration block
(DCB) with its I2C, GPIO, connector and external-device tables, the display output (IED) and DisplayPort tables, PLL limits and
the PLL algorithms, the legacy LVDS, TMDS and flat-panel tables, the performance, voltage, thermal and fan tables, the memory
configuration and training tables, the PMU devinit images of Maxwell 2 and Pascal, and the FWSEC image that Turing and later run
before the GSP boots.

Companion files in this folder:

- [VideoBios.InitOpcodes.md](VideoBios.InitOpcodes.md): the init script interpreter and the byte layout and effect of every
  opcode.
- [VideoBios.PerfTables.md](VideoBios.PerfTables.md): performance levels, voltage and voltage maps, thermal, fan, clock step,
  boost, virtual P-state, power budget, current sensor, and the memory (strap, rammap, ramcfg, timing, training) tables.
- [VideoBios.DevinitSpec.md](VideoBios.DevinitSpec.md): generated table of all 143 init opcodes of NVIDIA's devinit
  specification (layouts, condition-flag behaviour, VBIOS generations).

Related NVIDIA documents: the EVO/NVDisplay display engine that runs the IED and DP scripts ([DisplayEvo.md](DisplayEvo.md));
the falcon microcontroller that runs the PMU devinit and FWSEC images ([Falcon.md](Falcon.md)); the GSP boot that consumes
FWSEC's results ([GspRm.md](GspRm.md)); memory controllers and reclocking ([MemoryAndFifo.md](MemoryAndFifo.md)); and the
per-generation documents [NV30NV40.md](NV30NV40.md), [NV50Tesla.md](NV50Tesla.md), [NVC0Fermi.md](NVC0Fermi.md),
[NVE0Kepler.md](NVE0Kepler.md), [MaxwellPascal.md](MaxwellPascal.md), [TuringAndLater.md](TuringAndLater.md) and
[Tegra.md](Tegra.md). The shader ISA ([ShaderIsa.md](ShaderIsa.md)) is not involved here.

## 1. Scope and identification

### Chips covered

Every discrete NVIDIA GPU from NV04 (Riva TNT) to Ada (AD10x) and Hopper/Blackwell for the parts that still apply. The VBIOS
format changed in steps; a driver chooses its path by what it finds in the image and by the chipset number in `PMC_BOOT_0`
(BAR0 0x000000, see the per-generation documents), never by the PCI device ID.

| Chipsets | Directory | Boot ("POST") done by | Notes |
|---|---|---|---|
| NV04 - NV3x (0x04 - 0x3x) | BMP | x86 option ROM, or the driver interpreting init scripts | BMP version 0.x - 5.x; old-style init below BMP 5.10 |
| NV4x, C51/C61/C67/C68/C73 (0x40 - 0x4f, 0x60 - 0x6x) | BIT (often also a BMP stub) | as above | IGPs (chipset >= 0x4c) have no PROM window |
| NV50 - GT21x, MCP7x/MCP89 (0x50 - 0xaf) | BIT | as above, plus IED script 0 per output | NV50+ register-address modifiers in scripts |
| GF100 - GM10x (0xc0 - 0x11x) | BIT | as above | "devinit done" bit in 0x02240c |
| GM20x - GP10x, GV100 (0x12x - 0x14x) | BIT | the PMU falcon running the VBIOS DEVINIT image | BIT 'I' v1 with PMU tables; BIT 'p' application images |
| TU10x - AD10x (0x16x - 0x19x) | BIT + FWSEC image | GPU firmware (GFW) on its own at power-up; the driver waits | FWSEC runs FRTS / secure-boot commands for the GSP |
| GH100 and later | BIT + FWSEC | FSP (not covered) | no GFW wait; PCI config mirror at 0x092000 |

Tegra SoCs (GK20A, GM20B, GP10B) have no VBIOS; their equivalents come from the device tree ([Tegra.md](Tegra.md)).

### Identifying the image

- PCI expansion ROM signature 0xAA55 at image offset 0 (also accepted: 0xBB77, and 0x4E56 "NV").
- BMP: the 5 bytes `FF 7F 4E 56 00` ("\xff\x7fNV\0"), first occurrence in the shadowed image (the reference scans the whole copy,
  in practice it lies in image 0). BMP version = byte +5 (major), byte +6 (minor).
- BIT: the 5 bytes `FF B8 42 49 54` ("\xff\xb8BIT"), first occurrence, found the same way. An image may carry both; the BIT
  directory then takes precedence and the BMP is only used for the fall-backs that name it.
- The version number "major.chip.minor.micro.patch": from BIT token 'i' when its length is at least 4 (bytes +3, +2, +1, +0,
  +4), otherwise from the BMP (bytes +13, +12, +11, +10; no patch).

## 2. Sources

Written from Linux 7.4-rc7 (commit 21eda3ea). Mesa has no VBIOS code (its NVIDIA drivers get everything from the kernel), so no
Mesa file was used.

Linux, `drivers/gpu/drm/nouveau/`:

- `nvkm/subdev/bios/`: `base.c`, `shadow.c`, `shadowramin.c`, `shadowrom.c`, `shadowacpi.c`, `shadowpci.c`, `shadowof.c`,
  `image.c`, `pcir.c`, `npde.c`, `bit.c`, `bmp.h` (include), `init.c`, `dcb.c`, `conn.c`, `gpio.c`, `xpio.c`, `i2c.c`,
  `extdev.c`, `mxm.c`, `disp.c`, `dp.c`, `pll.c`, `perf.c`, `volt.c`, `vmap.c`, `therm.c`, `fan.c`, `cstep.c`, `boost.c`,
  `vpstate.c`, `power_budget.c`, `iccsense.c`, `P0260.c`, `pmu.c`, `ramcfg.c`, `rammap.c`, `timing.c`, `M0203.c`, `M0205.c`,
  `M0209.c`, `fan.c`; headers in `include/nvkm/subdev/bios/`.
- `nvkm/subdev/devinit/`: `base.c`, `nv04.c`, `nv05.c`, `nv10.c`, `nv1a.c`, `nv20.c`, `nv50.c`, `g84.c`, `g98.c`, `gt215.c`,
  `mcp89.c`, `gf100.c`, `gm107.c`, `gm200.c`, `gv100.c`, `tu102.c`, `ga100.c`.
- `nvkm/subdev/clk/`: `base.c`, `pllnv04.c`, `pllgt215.c`, `gt215.c`, `gf100.c`, `gk104.c`.
- `nvkm/subdev/gpio/`: `base.c`, `nv10.c`, `nv50.c`, `g94.c`, `gf119.c`, `gk104.c`, `ga102.c`.
- `nvkm/subdev/i2c/`: `base.c`, `bit.c`, `busnv04.c`, `busnv4e.c`, `busnv50.c`, `busgf119.c`, `anx9805.c` (external encoder ids).
- `nvkm/engine/disp/vga.c` (VGA port mapping, CRTC lock, head owner), `nvkm/engine/device/pci.c` (per-board quirks),
  `nvkm/subdev/pci/base.c` and the per-chip `pci/*.c` (configuration-space mirror base and the ROM shadow bit).
- `nvkm/subdev/mxm/`: `base.c`, `mxms.c`, `nv50.c`.
- `nvkm/subdev/volt/`: `base.c`, `gpio.c`, `gf100.c`, `gk104.c`.
- `nvkm/subdev/therm/`: `base.c`, `fan.c`, `fanpwm.c`, `temp.c`, `ic.c`, `nv40.c`, `nv50.c`, `g84.c`.
- `nvkm/subdev/iccsense/base.c`, `nvkm/subdev/fb/ramgk104.c`, `nvkm/engine/gr/gm107.c`.
- `nvkm/engine/disp/`: `nv50.c`, `gf119.c`, `conn.c`, `dp.c` (IED and DP script use).
- `nvkm/subdev/gsp/fwsec.c` (FWSEC on Turing to Ada).
- `nouveau_bios.c`, `nouveau_bios.h` (BMP, legacy LVDS/TMDS/FP tables, DCB quirks), `dispnv04/` (users of those tables),
  `nouveau_hwmon.c`.

Linux, `drivers/gpu/nova-core/`: `vbios.rs` (image chain, BIT, PMU lookup table, FWSEC descriptors), `firmware.rs`,
`firmware/fwsec.rs`, `regs.rs`, `gpu/hal/tu102.rs`, `gpu/hal/gh100.rs`; `Documentation/gpu/nova/core/vbios.rst`.

Other sources, named beside each fact they gave:

- NVIDIA's published documents (`nvidia-open-gpu-doc`): `BIOS-Information-Table` (the BIT and its tokens, called "BIT
  specification" below), `DCB/DCB-4.x-Specification` ("DCB specification"), `Devinit/devinit.xml` (the init opcodes, "devinit
  specification"), `pascal/BIT_DISPLAY_PTRS-U-BIT_DP_PTRS-d.pdf` ("display tables specification"), `MemoryClockTable`,
  `MemoryTweakTable` and `virtual-p-state-table` (used in the PerfTables companion).
- NVIDIA's open kernel driver (`open-gpu-kernel-modules`, commit f6913565): `src/nvidia/src/kernel/gpu/vbios/kern_vbios.c`,
  `.../vbios/arch/turing/kern_vbios_tu102.c` (falcon ucode table, FWSEC descriptors, FRTS and SB commands, IFR versions),
  `kernel_gsp_tu102.c` (when FWSEC-SB runs), the `dev_fuse.h` headers (debug fuse), `disp/v04_00/dev_disp.h` and
  `kern_disp_0400.c` (VGA workspace register). Called "open RM" below.
- envytools (commit f102b823): `docs/hw/bus/hwsq.rst`, `rnndb/bus/pbus.xml`, `rnndb/io/pnvio.xml`, `rnndb/pm/g80_pclock.xml`,
  `rnndb/display/g80_pdisplay.xml` (ROM window register),
  `nvbios/nvbios.c`, `nvbios/bios.c`, `nvbios/T.c` (HWSQ, GPIO bit names, PLL registers, PLL table fields, macro tables, TMDS
  table header).

## 3. Hardware overview

### Where the ROM lives

The VBIOS is stored in a SPI/parallel flash on the board, behind the GPU. The GPU exposes it three ways:

1. **PROM**: a 1 MiB read-only window in BAR0 at 0x300000 (all chips with a flash; not NV4x IGPs). It must be enabled through a
   bit in the PCI configuration space (section 6).
2. **PCI expansion ROM BAR**: the standard PCI ROM BAR; the platform maps the same flash there.
3. **PRAMIN copy (NV50 and later)**: the x86 option ROM (or the GPU firmware) copies the image into video memory, and the
   display engine's VGA window register records where. The driver reads it through the PRAMIN window (BAR0 0x700000).

Platforms also provide copies: ACPI `_ROM` on laptops (often the only source for a switchable-graphics GPU whose flash is not
populated), the firmware's shadow of the option ROM ("platform ROM"), and the OpenFirmware property `NVDA,BMP` on PowerPC Macs.

### What is in the image

```
image 0  PCI-AT (type 0x00)  : x86 code, BMP and/or BIT directory, all tables, init scripts
image 1  EFI (type 0x03)     : UEFI GOP driver (not used by a driver)
image 2+ FWSEC (type 0xE0)   : falcon images (PMU devinit / FWSEC) and their data, Turing and later
         NBSI (type 0x70)    : NVIDIA board-specific info, always last (not used)
```

Each image starts with a PCI expansion-ROM header and has a PCI Data Structure ("PCIR"), optionally followed by an NVIDIA
extension ("NPDE") that overrides the image length. The tables are reached from the directory in image 0:

```
BMP (NV04-NV3x)                    BIT (NV4x+): tokens id/version/length/offset
 +- init script table              'i' version, DAC load-detect     'I' init tables, PMU devinit tables
 +- memory init / SDR / DDR seq    'C' PLL limits                    'P' perf, voltage, thermal, ... (companion)
 +- TMDS / LVDS / FP tables        'M' memory straps, training       'L' LVDS   'T' TMDS   'D' FP modes
 +- PLL limits (BMP 5.24+)         'U' display (IED) table           'd' DisplayPort table
ROM 0x36 -> DCB                    'x' MXM                           'A' DAC load values
 +- I2C (CCB) table                'p' (0x70) falcon application / PMU lookup table (PMU devinit, FWSEC)
 +- GPIO table (+ XPIO)
 +- connector table
 +- external device table
```

The DCB (display configuration block) is found through the u16 at ROM offset 0x36 on every generation (from NV05 onwards).

## 4. Bus resources

| Resource | Use |
|---|---|
| BAR0 0x300000 - 0x3fffff | PROM window (32-bit reads only). |
| BAR0 0x700000 - 0x7fffff | PRAMIN window: 1 MiB of VRAM at the base set in 0x001700 (NV50 and later). |
| BAR0 0x088000 + n | PCI configuration space mirror (NV10 and later; NV04 uses 0x001800; GH100 0x092000). Offset +0x50 bit 0 = ROM shadow enable. |
| PCI ROM BAR | Expansion ROM, via the platform's PCI layer. |
| ACPI `_ROM` | Method on the GPU's ACPI node: arguments (offset, length), returns a buffer of at most 4 KiB per call. |
| ACPI `_DSM` (MXM GUID) / WMI `WMMX` | MXM system information structure (laptops with MXM modules). |
| I2C (board) | MXM SIS EEPROM at 7-bit 0x54 or 0x56; thermal, voltage and power sensors listed in the extdev table. |

No interrupt is needed to read the VBIOS. Running the init scripts uses timers (delays in microseconds and milliseconds) and, on
GM20x - GP10x, the PMU falcon.

## 5. Register reference

Registers the VBIOS handling touches. Generation-specific registers named by tables (PLL, GPIO, I2C) are listed where the tables
are described (sections 6 and 12). Widths are 32 bits.

### ROM access

| Register | Chips | Fields and use |
|---|---|---|
| 0x300000 (PROM) | all with flash | 1 MiB ROM window; read 32 bits at a time. Word 0 is "NVGI" (0x4947564e) when the flash starts with an IFR header (Turing+), else the ROM itself. |
| cfg mirror +0x50 | NV04 - Ampere | bit 0: ROM shadow enable. Clear it to read the PROM window; set it back afterwards. Mirror base 0x001800 (NV04), 0x088000 (later); also at 0x001850 as used by INIT_RESET. |
| 0x001700 | NV50+ | PRAMIN window base: bits 23:0 = VRAM address >> 16. Save, set, restore. |
| 0x619f04 | NV50 - GP10x | VGA window (display): bit 3 = window enabled, bits 1:0 = target (1 = VRAM), bits 31:8 = VRAM address >> 8. |
| 0x625f04 | GV100+ | same layout as 0x619f04. |
| 0x022500 | GF100 - GK2xx | bit 0 set = display disabled (fuse) |
| 0x021c04 | GM107 - TU1xx | bit 0 set = display disabled (fuse) |
| 0x820c04 | GA100+ | bit 0 set = display disabled (fuse) |

### Boot state and straps

| Register | Fields and use |
|---|---|
| 0x000000 PMC_BOOT_0 | chipset and revision (per-generation documents) |
| 0x000200 PMC_ENABLE | engine enables. Bit 0 must stay set when scripts write it; NV04 pre-init sets bit 0. |
| 0x101000 PEXTDEV_BOOT_0 | straps. Bits 5:2 = RAM configuration strap; bits 19:16 = flat-panel strap (pre-NV50); bits 27:24 = flat-panel strap (NV50 - Kepler); bit 6 and bits 5:2 feed CR3C on BMP-era boards. |
| 0x001800 | GM10x and later: bits 3:0 = flat-panel strap. |
| 0x100000 PFB_BOOT_0 | memory type/size on NV04 - NV2x; RAM_CONDITION tests its low byte. |
| 0x001540 | GT215: bits 23:16 = enabled memory partition mask. NV50: bit 30 clear = MPEG fused off. |
| 0x02240c | GF100+: bit 1 set = devinit has run since power-up (clears on suspend). |
| 0x118128 | TU102+: bit 0 set = FWSEC has lowered the privilege level of the boot-status register (it may now be read). |
| 0x118234 | TU102+: bits 7:0 = GPU firmware boot progress; 0xff = done. |
| 0x1183a4 | TU102+: usable framebuffer size in MiB (written by the GPU firmware). |
| 0x1180f8 | TU102+: bit 26 = boot stage 3 handoff (FWSEC). |
| 0x001400 + 4 n | Turing - Ada: NV_PBUS_SW_SCRATCH. Scratch 0x0e bits 31:16 = FRTS error code; scratch 0x15 bits 15:0 = secure-boot (SB) error code. |
| 0x1fa824 / 0x1fa828 | Turing - Ada: WPR2 lower / upper bound, bits 31:4 = address >> 12 (written by FWSEC FRTS). |

### VGA CRTC registers used by the VBIOS (pre-GSP)

| Register | Use |
|---|---|
| CR1F (CR3F on NV50 VGA) | extended register lock: write 0x57 to unlock, 0x99 to lock. |
| CR00, CR1A | non-zero after the x86 ROM has set a mode: used to decide whether the board was posted (NV50+). |
| CR06, CR07 bits 0/5, CR25 bit 0, CR41 bit 0 | horizontal total pieces; total 0 = not posted (pre-NV50). |
| CR3C | memory configuration strap copy (BMP-era CONFIGURE_* opcodes). |
| CR44 | head owner (pre-NV50). |
| CR57 / CR58 | indexed scratch: with CR57 = 0x0f, CR58 bits 3:0 = flat-panel strap on BMP < 5 boards. |

### PMU falcon (GM20x - GP10x devinit)

| Register | Use |
|---|---|
| 0x10a040 | mailbox/status: write 0x5000 before start; bit 13 (0x2000) set = DEVINIT done. |
| 0x10a100 | CPU control: write 2 to start. |
| 0x10a104 | boot vector (start address). |
| 0x10a10c | DMA control: write 0. |
| 0x10a180 / 0x10a184 / 0x10a188 | IMEM control (bit 24 = auto-increment, bit 28 = secure page, bits 15:0 = byte address) / data / tag (address >> 8 per 256-byte block). |
| 0x10a1c0 / 0x10a1c4 | DMEM control (bit 24 = auto-increment, address) / data. |

Falcon reset and its other registers are in [Falcon.md](Falcon.md).

## 6. Access patterns

### Reading the ROM image

All multi-byte values in the VBIOS are little-endian and unaligned. A reader must bounds-check every access against the copied
image and treat an out-of-range read as an error (the reference returns 0, which in practice turns into "table absent").

**Address relocation.** After the image is copied, let `image0_size` be the length of the first (PC-AT) image and `imaged_addr`
the offset of the first image of type 0xE0 (FWSEC). Only when such an image exists (`imaged_addr != 0`), any address
`a >= image0_size` used by a table pointer is rebased: `a' = a - image0_size + imaged_addr`; without a 0xE0 image addresses are
used unchanged. The image chain walk itself (below) uses raw offsets, with the rebasing switched off. The reason: pointers in
BIT tokens to falcon data are offsets into the concatenation of
image 0 and the FWSEC images, without the EFI image that sits between them. Apply the same rule to every read (the reference
does) and also when following the PMU lookup table (section 8).

### Image chain

Starting at offset 0, for each image:

1. The u16 at +0 must be 0xAA55, 0xBB77 or 0x4E56; otherwise stop.
2. The u16 at +0x18 is the offset (from the image start) of the PCI data structure. Its u32 signature must be "PCIR"
   (0x52494350), "RGIS" (0x53494752) or "NPDS" (0x5344504e).
3. PCIR fields (offsets from the PCIR start):

| Offset | Width | Field |
|---|---|---|
| +0x00 | u32 | signature |
| +0x04 | u16 | vendor ID (0x10de) |
| +0x06 | u16 | device ID |
| +0x08 | u16 | device list pointer |
| +0x0a | u16 | structure length |
| +0x0c | u8 | structure revision |
| +0x0d | u8 x 3 | class code |
| +0x10 | u16 | image length in 512-byte units |
| +0x12 | u16 | code revision |
| +0x14 | u8 | code type (image type): 0x00 PC-AT, 0x03 EFI, 0x70 NBSI, 0xE0 FWSEC |
| +0x15 | u8 | indicator: bit 7 = last image |
| +0x16 | u16 | maximum runtime image length |

4. NPDE: at `(PCIR + PCIR length + 0x0f) & ~0x0f` (16-byte aligned after the PCIR), u32 signature "NPDE" (0x4544504e):

| Offset | Width | Field |
|---|---|---|
| +0x04 | u16 | revision |
| +0x06 | u16 | length |
| +0x08 | u16 | sub-image length in 512-byte units (overrides the PCIR length) |
| +0x0a | u8 | bit 7 = last image (overrides the PCIR flag) |

5. Image size = length x 512 (NPDE if present, else PCIR). An image of type 0x70 is always the last one, whatever the flags say.
6. The next image starts at `start + size` (aligned up to 512 bytes; nova also stops the scan at 1 MiB).

### Shadowing: choosing a source

Try the sources in this order, scoring each, and keep the best:

| Source | Skip threshold | Read-write | Requires a valid checksum |
|---|---|---|---|
| OpenFirmware property `NVDA,BMP` | 0 | no | no (no PCIR; checksum ignored) |
| PRAMIN copy | 0 | yes | no |
| PROM window | 0 | no | no |
| ACPI `_ROM`, fast (large reads) | 0 | no | yes |
| ACPI `_ROM`, slow (4 KiB reads) | 4 | no | no |
| PCI ROM BAR | 1 | no | no |
| Platform ROM copy | 1 | no | no |

A source with a non-zero threshold is tried only if the best score so far is below its threshold. A user override (a source name
or a file path) replaces the search.

Scoring a source:

1. For each image of the chain: read the first 0x1000 bytes, parse the header; if it is not a valid image, stop.
2. Read the whole image (in 4-byte-aligned chunks).
3. Score: +1 for the image; then, for a type 0x00 image, +3 if its 8-bit byte sum is 0, else +1 (+2 if the source is
   read-write) unless the source requires a valid checksum, in which case the image is rejected. Any other image type: +3.
4. The source's score is the sum over its images; stop at the last image.

The best-scoring source wins; ties go to the earlier source. A score of 0 everywhere means no VBIOS.

### PROM window

1. Not on NV4x IGPs (chipset 0x4c and later within the NV40 family).
2. Clear bit 0 of config-mirror +0x50; read; set the bit again when done.
3. On Turing and later the flash begins with an IFR (information ROM) header. If the word at 0x300000 is "NVGI" (0x4947564e):
   - `fixed1 = read(0x300004)`: version = bits 15:8, fixed data size = bits 30:16.
   - Version 1 or 2: ROM offset = `read(0x300000 + fixed_size + 4)`.
   - Version 3: total data size = `read(0x300008) & 0xfffff`; flash status offset = `read(0x300000 + total)`; ROM directory =
     that offset + 4096; the directory's u32 at +0 must be "RFRD" (0x44524652); ROM offset = the u32 at directory + 8.
   - The ROM offset must be below 1 MiB and the word there must start with 0xAA55; reads of the image are then relative to it.

### PRAMIN copy (NV50 and later)

1. If the display engine is fused off (section 5), there is no copy.
2. `v = read(0x619f04)` (0x625f04 on GV100+). Bit 3 must be set and bits 1:0 must equal 1 (VRAM); otherwise no copy.
3. `addr = (v & 0xffffff00) << 8`. If `addr` is 0, nouveau uses `(read(0x001700) << 16) + 0xf0000` (the last 64 KiB of the
   1 MiB block that BAR0 PRAMIN currently maps). No other source documents this fall-back (see Open gaps); since the copy is
   scored like any other source, a wrong guess only costs a failed score.
4. Save 0x001700, write `addr >> 16` to it, read the image through BAR0 0x700000 + offset, restore 0x001700.

Second sources for the register: envytools (`rnndb/display/g80_pdisplay.xml`) names 0x619f04 ROM_WINDOW with bits 31:8 = base
(the address is `base << 16`, the same as step 3), bit 3 = enable and bits 1:0 = target (1 VRAM, 2 system memory, 3 system memory
non-snooped, the last marked as a guess); its neighbour 0x619f00 RAM_WINDOW has the same layout with the base at bits 31:10 (`<<
18`). Open RM (`dev_disp.h` v04_00, `kern_disp_0400.c`) calls 0x625f04 NV_PDISP_VGA_WORKSPACE_BASE (bit 3 = valid, bits 31:8 =
address, `<< 16`) and uses it only to find the VBIOS's VRAM workspace when laying out the GSP's memory map; it never reads the
ROM image from there. Neither source mentions the address-0
fall-back.

### ACPI

`_ROM(offset, length)` returns at most 4 KiB per call. The fast variant asks for the whole image size at once and requires a
correct checksum; boards that refuse large reads fall through to the slow variant (4 KiB chunks).

### Finding BIT tokens

`bit` = offset of the BIT signature (the 0xFF byte).

| Offset | Width | Field |
|---|---|---|
| +0x00 | u16 | 0xB8FF |
| +0x02 | 4 bytes | "BIT\0" |
| +0x06 | u16 | BCD version (0x0100) |
| +0x08 | u8 | header size (12) |
| +0x09 | u8 | token size (6, or 8) |
| +0x0a | u8 | token count |
| +0x0b | u8 | checksum |

The BIT specification: the 8-bit sum of the `header size` header bytes must be 0. Open RM checks it when searching and also
accepts tokens of 8 bytes, whose data offset is a u32 (layout id u8, version u8, length u16, offset u32); nouveau reads only the
6-byte form. A token whose data offset is 0 is treated as a NOP token (the BIT specification), as is token id 'N' (0x4e). The
specification's search rule for a ROM file that has extra data in front of the expansion ROM: look for 0x55 0xAA at each 512-byte
boundary and accept the first one whose PCIR is valid.

Tokens start at `bit + 12` (nova: `bit + header size`, identical in practice) and are `token size` bytes apart:

| Offset | Width | Field |
|---|---|---|
| +0 | u8 | id (an ASCII letter or a number) |
| +1 | u8 | version |
| +2 | u16 | data length |
| +4 | u16 (u32 in 8-byte tokens) | data offset (ROM address) |

Pointer relocation in the BIT specification: a pointer above the length of the PC-AT image is to be increased by the length of the
UEFI image. This is the same rule as nouveau's relocation (section "Reading the ROM image"), expressed the other way round.

Every field read from a token's data must be checked against its length; older tokens are shorter.

### Tokens

| Id | Version | Contents (offsets into the token data) |
|---|---|---|
| 'i' (0x69) | | +0..+4 VBIOS version (micro, minor, chip, major, patch); +5 feature byte (bit 4 = mobile; length >= 6); +13 u16 DAC load-detect table (length >= 15; section 12) |
| 'A' (0x41) | | length exactly 3: +0 u16 load-detect values table (section 12); read only when the VBIOS major version is 0x60 or later |
| 'C' (0x43) | 1 | +8 u16 PLL limits table |
| 'C' | 2 | +0 u32 PLL limits table |
| 'D' (0x44) | | length exactly 4: +2 u16 flat-panel mode table |
| 'I' (0x49) | 1 | init tables (below); +0x14 u16 PMU devinit table image, +0x16 u16 its length, +0x18 u16 boot scripts image, +0x1a u16 its length (GM20x+, length >= 0x1c) |
| 'L' (0x4c) | | length exactly 2: +0 u16 LVDS table |
| 'M' (0x4d) | 1, 2 | memory (see [VideoBios.PerfTables.md](VideoBios.PerfTables.md) section 1) |
| 'P' (0x50) | 1, 2 | performance and power tables (companion section 1) |
| 'T' (0x54) | | length exactly 2: +0 u16 TMDS table |
| 'U' (0x55) | 1 | +0 u16 display (IED) table |
| 'd' (0x64) | 1 | +0 u16 DisplayPort table (length >= 2) |
| 'p' (0x70) | 2 | length >= 4: +0 u32 falcon application (PMU) table, also called the "PMU lookup table" or "falcon data" (section 8). nova reads the same token (id 0x70) without checking its version. |
| 'x' (0x78) | 1 | MXM (length >= 3): +0 MXM version (BCD: high nibble major, low nibble minor; 0 = no MXM), +1 module flags, +2 configuration flags (both below), +3 DP drive strength scale, +4 u16 SOR map ("digital connector table", length >= 6), +6 u16 DDC map ("DDC/AUX to CCB table", length >= 8) |

Further tokens from the BIT specification (nouveau reads none of them):

| Id | Contents |
|---|---|
| '2' (0x32) | I2C script pointers |
| 'B' (0x42) | BIOSDATA (versions 1, 2): BIOS version and option data; open RM takes the VBIOS version from it |
| 'S' (0x53) | string pointers (version 1, deprecated): u16 pointer and u8 maximum length for each string, the sign-on message first |
| 'V' (0x56) | virtual strap fields: u16 virtual strap field table, the strap register, and a translation table so the virtual straps can be sparse (used by the `*_XLAT_VFIELD` init opcodes) |
| 'c' (0x63) | 32-bit pointer data: tables outside the first 64 KiB that the VBIOS copies into its run-time image during POST (no structure defined) |
| 'C' (0x43) version 2 | (BIT specification) u32 pointers to the PLL information, VBE-mode pixel clock, clocks, clock programming, NAFLL, ADC and frequency-controller tables; nouveau reads only the first |
| 'u' (0x75) | UEFI driver data |
| 'R' (0x52) | bridge firmware data |
| 'p' (0x70) | version 2: u32 pointer to the falcon ucode table (section 8) |

BIT 'x' module flags (+1): bits 3:0 form factor: 0 not MXM, 1 - 4 MXM type I - IV, 0xf undefined. Configuration flags (+2): bit 0
= the MXM structure is required, bit 1 = its validation failed, bits 3:2 = DCB modification status (0 = the VBIOS has changed the
DCB to match the MXM data, 3 = the MXM default DCB is in use), bits 7:4 = package type (0 older than G3, 1 G3, 2 GB1-128/256, 3
GB1-64, 4 GB4-256). (BIT specification.)

BIT 'U' (display): +0 u16 display script (IED) table, +2 display control flags: bit 0 white overscan border, bit 1 no display
subsystem (display-less compute part), bit 2 FPGA, bit 3 the VBIOS avoids the memory pool while drivers run, bit 4 offset the
pixel clock between two heads, bit 5 boot with DP hot-plug disabled, bit 6 detect DP sinks by a DPCD read; +3 u16 SLI table.
(BIT specification and display tables specification; the latter marks bits 0 and 2 reserved.) BIT 'A' (DAC) data: +0 u16 DAC
data pointer, +2 flags with bit 0 = DAC sleep supported.

### Init tables

The init table is the data of BIT 'I'; on BMP-only images from BMP 5.10 it is the 14 bytes at BMP +75.

| Offset | Width | Table |
|---|---|---|
| +0x00 | u16 | script table (u16 script pointers, 0-terminated) |
| +0x02 | u16 | macro index table |
| +0x04 | u16 | macro table (8-byte {reg, value} entries) |
| +0x06 | u16 | condition table (12-byte entries) |
| +0x08 | u16 | IO condition table (5-byte entries) |
| +0x0a | u16 | IO flag condition table (9-byte entries) |
| +0x0c | u16 | function table: one u16 per VBIOS routine, called by INIT_FUNCTION (0x35, not in nouveau) |
| +0x0e | u16 | VBIOS private boot script, run after the script table (only if the init table is at least 16 bytes) |
| +0x10 | u16 | data arrays table (XLAT table): u16 pointers to byte arrays, used by opcode 0x96 |
| +0x12 | u16 | PCIe settings script |
| +0x14 / +0x16 | u16 | devinit tables image and its size (PMU devinit, GM20x+) |
| +0x18 / +0x1a | u16 | boot scripts image and its size |
| +0x1c | u16 | NVLink configuration data |
| +0x1e / +0x20 | u16 | boot scripts for the non-GC6 path, and their size |

Names from the BIT specification (BIT_NVINIT_PTRS); nouveau reads +0x00 - +0x10 and the four PMU fields.

A field beyond the token length is absent. See [VideoBios.InitOpcodes.md](VideoBios.InitOpcodes.md).

### BMP structure (NV04 - NV3x)

`bmp` = offset of `FF 7F 4E 56 00`. The checksum: the 8-bit sum of the 8 bytes at `bmp` must be 0. Versions with a major below 5
must have minor 1; major 0 carries nothing useful; majors above 5 do not exist (BIT replaced BMP). For a major version below 5, the
word at ROM 0x36 is not a DCB pointer and must be treated as 0.

Usable length by version (fields beyond it are absent):

| Version | Length |
|---|---|
| 1.x | 44 |
| 2.x | 48 |
| 3.x | 54 |
| 4.x (and 5.00) | 62 |
| 5.01 - 5.05 | 67 |
| 5.06 - 5.0f | 75 |
| 5.10 | 89 |
| 5.11 - 5.13 | 118 |
| 5.14 - 5.23 | 123 |
| 5.24 - 5.26 | 144 |
| 5.27 and later | 158 |

| Offset | Width | Field |
|---|---|---|
| +5 / +6 | u8 | major / minor version |
| +9 | u8 | feature byte: bit 4 = mobile or Quadro, bit 5 = flat-panel tables present, bit 6 = TV BIOS |
| +10 .. +13 | u8 | BCD BIOS version (micro, minor, chip, major) |
| +14 | u16 | init script 0 (major below 2) |
| +16 | u16 | init script 1 (major below 2) |
| +18 | u16 | init script 0 (major 2 and later, below 5.10) |
| +20 | u16 | init script 1 ("extra" script) |
| +24 | u16 | memory init table (major 3 and later) |
| +26 | u16 | SDR sequence table |
| +28 | u16 | DDR sequence table |
| +54 / +55 / +56 | u8 | I2C index for CRT / TV / flat panel (major 4 and later; on major 2 and 3 these bytes are at absolute ROM 0x48 - 0x4a) |
| +58 / +59 | u8 | I2C pair 0: write / read CRTC index (absolute 0x4c / 0x4d on BMP < 4) |
| +60 / +61 | u8 | I2C pair 1: write / read CRTC index |
| +67 | u32 | maximum single-stage VCO (kHz) (length > 74) |
| +71 | u32 | minimum single-stage VCO (kHz) |
| +75 | 14 bytes | init table (BMP 5.10 and later) |
| +89 / +91 | u16 | TMDS output A / B script table (length > 94) |
| +95 | u16 | LVDS single-link output A script |
| +105 / +107 | u16 | flat-panel mode table / flat-panel strap translation table (length > 108) |
| +117 / +119 | u16 | LVDS manufacturer table / its strap translation table (length > 120) |
| +142 | u16 | PLL limits table (BMP 5.24 and later; see section 12) |
| +0x94 | u16 | perf table (minor >= 0x25) |
| +156 | u16 | LVDS dual-link transition clock, 10 kHz units (length > 157) |

Defaults when absent: minimum digital front porch 0x4b, maximum VCO 256000 kHz, minimum 128000 kHz, dual-link transition
90000 kHz. "Old-style init" applies when the major version is below 5 or the minor below 0x10.

Embedded EDID: some BMP laptop images contain an EDID block; find the 8-byte header `00 FF FF FF FF FF FF 00` followed by a
128-byte block whose byte sum is 0.

NV17 hardware sequencer (HWSQ) block (BMP-only images, VBIOS major version below 5; loaded at every driver start, whether or not
the board is posted, because it drives the LVDS panel power GPIOs): find the first ASCII string "HWSQ". The next two bytes are the
entry count and the entry size (which must be 36). Only entry 0 is loaded (the count must therefore be at least 1): write its
first u32 to BAR0 0x001304 (sequencer control), then its remaining 32 bytes as 8 u32 to 0x001400 - 0x00141c, then OR 0x18 into
NV_PBUS_DEBUG_4 (0x001098). BIT images do not have this block (their scripts do the same work).

What the words are (envytools `hwsq.rst` and `pbus.xml`; envytools calls 0x001098 PBUS DEBUG_6): the hardware sequencer is a small
script engine on NV17 - NV1F and NV25 - GF100. 0x001304 holds four 8-bit entry points (byte `n` = start address of entry point
`n`), so the first u32 of the VBIOS entry sets all four; 0x001400 is its code memory (0x40 bytes on NV17 - NV40, 0x80 on NV41 - G7x,
0x100 on G80, and a 0x200-byte window at 0x080000 on G92 - GT21x), so the 32 bytes are sequencer code. 0x001098 bit 3 makes the
sequencer's flag overrides and register writes take effect (with it clear, programs still run but overrides are ignored and
register writes stall until it is set); bit 4 = 1 makes CPU reads of an overridden register bit return the override value instead
of the pre-override value. 0x00130c starts it (bit 0 = 1 start, 0 abort; bits 3:2 = entry point; bit 1 = execution slot, 1 = A,
0 = B, NV17 - G8x only; G92+ have one slot). Opcodes: 0x00 - 0x3f wait, 0x40 set the address's low 16 bits and write, 0x42 set the
data's low 16 bits, 0x5f wait for an event, 0x7f exit, 0x80 - 0x9f release flag `n` (bits 4:0), 0xa0 - 0xbf force flag `n` to 1,
0xc0 - 0xdf force it to 0, 0xe0 set the full address and write, 0xe2 set the full data (the address and data opcodes and 0x5f exist
only from NV41). The flags override register bits elsewhere: flags 0 - 3 are GPIO 2 and 3 output and output-enable bits (0x60081c
bits 0, 1, 4, 5), flags 4 - 7 PRAMDAC bits (0x680880 / 0x682880 bits 28, 29), which is how the VBIOS sequences the LVDS panel power
lines. 0x001310 holds the values of flags 0 - 15 (bits 15:0) and their override enables (bits 31:16); 0x001314 the same for flags
16 - 31.

### DCB: display configuration block

Pointer: u16 at ROM 0x36 (not on NV04, and not on BMP below 5).

| DCB version (byte +0) | Layout |
|---|---|
| 0x42 and above | not supported by the reference (unknown) |
| 0x30 - 0x41 | header length +1, entry count +2, entry length +3; u32 signature 0x4edcbdcb at +6 |
| 0x20 - 0x2f | u32 signature 0x4edcbdcb at +4; header 8 bytes; entries 8 bytes; count = (I2C table pointer (+2) - DCB) / 8 |
| 0x15 - 0x1f | the string "DEV_REC" at DCB - 7; header 4 bytes; entries 10 bytes; count = (I2C pointer (+2) - DCB) / 10 |
| below 0x15 | not usable (fall back as described under "No DCB") |

Generations, from the DCB specification: DCB 1.x was used by VBIOS "core3" (NV5 - NV20), 2.x by core4 (NV17, NV25, NV28, NV3x), 3.0
by core5 (NV4x, G7x) and 4.x from G80. A version byte of 0 tells the driver to use a built-in table. DCB 4.1 (GM20x and later)
changes two fields: the output resource mask becomes a pad-macro mask and the link mask becomes pad links 0/1 (below). No
published source describes a DCB above 4.1; open RM's NVSwitch ROM code also knows only 0x41.

DCB 3.0 and later header pointers (u16, ROM addresses):

| Offset | Table |
|---|---|
| +0x04 | I2C (CCB) table |
| +0x0a | GPIO table (header length >= 0x0c) |
| +0x0c | input devices table (DCB specification; video-in devices on VIVO boards) |
| +0x0e | personal cinema table (DCB specification) |
| +0x10 | spread spectrum table (DCB specification) |
| +0x12 | external device table ("I2C devices table") |
| +0x14 | connector table (header length >= 0x16) |
| +0x16 | u8 flags (DCB specification): bit 0 = two boot displays allowed; bits 5:4 = VIP on pin set A (1) or B (2); bit 6 / bit 7 = distributed-rendering pin set A / B routed to the SLI connector |
| +0x17 | HDTV translation table (header 25 bytes or more) |
| +0x19 | switched outputs table (header 27 bytes) |

DCB 4.x header sizes: 23 bytes at first, 25 from August 2006, 27 from November 2006 (DCB specification). +0x06 is the signature in
both 3.0 and 4.x headers.

DCB 1.5 - 2.x: the I2C table pointer is at +2. DCB 2.2 and later without the 3.0 GPIO pointer also have a GPIO table pointer at
DCB - 0x0f if the byte at DCB - 1 is 0x13 or more. DCB 2.2 - 2.x also define a fixed TV-DAC 0 GPIO (function 0x0c), used when
the GPIO table has no entry for it: configuration byte at DCB - 5 (bit 0 = present; bit 1 set = active low: the "off" state drives
1 and the "on" state drives 0; clear = active high), line = byte at DCB - 4, bits 7:4.

#### Output entries, DCB 2.0 and later (8 bytes: two u32)

Word 0 ("conn"):

| Bits | Field |
|---|---|
| 3:0 | type: 0 analog (CRT), 1 TV, 2 TMDS, 3 LVDS, 5 SDI (DCB specification), 6 DisplayPort, 8 wireless (WFD; the DCB specification lists 8 as reserved), 0xe end of list, 0xf unused/skip; 4 and other values reserved |
| 7:4 | I2C (CCB) index of the EDID bus; 0xf = none |
| 11:8 | heads (bit mask; heads 2 and 3 only from GK107) |
| 15:12 | connector table index |
| 19:16 | bus: a logical number only; two outputs with the same bus number cannot be used at the same time (DCB specification) |
| 21:20 | location: 0 on-chip, 1 on the board (external encoder), 2 reserved |
| 22 | (DCB specification) not allowed as a boot display |
| 23 | (DCB specification) BBDR: if set, the board may not boot when no display is detected |
| 27:24 | OR (output resource) bit mask; DCB 4.1 DFPs: pad macro mask, macro 0 - 3 = links A/B, C/D, E/F, G |
| 28 | (DCB specification) virtual device |
| 31:29 | reserved |

Entries are in boot priority order; LVDS entries must come before eDP entries; a DVI-I connector has two entries (CRT and DFP)
that share the I2C index (DCB specification).

Word 1 ("conf"), by type:

| Type | Bits | Field |
|---|---|---|
| CRT | 15:0 (DCB < 3.0) | maximum pixel clock in 10 kHz units |
| CRT | 7:0 (DCB >= 3.0) | maximum pixel clock in 10 MHz units |
| TV | 7 (DCB >= 3.0) | component output |
| LVDS | 0 | use straps (panel identified by the flat-panel strap) |
| LVDS | 1 | EDID comes from ACPI (`_DDC`) |
| LVDS | 2 | use the LVDS power scripts. DCB < 2.2: bits 2 or 3 mean "power scripts", and straps are assumed. |
| LVDS (DCB >= 2.2) | 5:4 | SOR link mask (1 = A, 2 = B, 3 = both) |
| TMDS | 10:8 (DCB 3.x) / 6:4 (DCB 2.2 - 2.x) | slave address of an external TMDS transmitter |
| DP (DCB 4.x) | 23:21 | maximum link rate: 0 = 1.62 Gb/s (bw 0x06), 1 = 2.7 (0x0a), 2 = 5.4 (0x14), 3 and above = 8.1 (0x1e) |
| DP (DCB 4.x) | 27:24 | maximum lanes: 0xf or 4 -> 4; 3 or 2 -> 2; else 1 |
| TMDS, LVDS, DP (DCB 4.x) | 5:4 | SOR link mask: 1 = A, 2 = B, 3 = both (dual link) |
| TMDS, LVDS, DP (DCB 4.x), location != 0 | 15:8 | external encoder type. Known values: 0x0d = ANX9805 at 8-bit I2C address 0x39, 0x0e = ANX9805 at 0x3b (a DP/TMDS encoder reached over the output's I2C bus, which then provides the DP AUX channel or the DDC bus). These are not extdev-table types. |
| any | 20 | "I2C upper default": scripts' default bus is the secondary one (DCB specification: external communications port, 0 = primary, 1 = secondary) |
| DFP (DCB 4.x) | 1:0 | EDID source: 0 DDC, 1 straps and VBIOS tables, 2 ACPI `_DDC` or INT15 (DCB specification) |
| DFP (DCB 4.x) | 3:2 | power and backlight control: 0 external, 1 scripts, 2 system BIOS callbacks |
| DFP (DCB 4.x) | 17 | HDMI allowed on this output (also read by envytools) |
| TV (DCB 4.x) | 2:0 | SDTV format: 0 NTSC-M, 1 NTSC-J, 2 PAL-M, 3 PAL-BDGHI, 4 PAL-N, 5 PAL-NC |
| TV | 7:4, 19:16 | TV DAC assignment, low and high bits (values 0x02 - 0x13 in the DCB specification's table) |
| TV | 15:8 | encoder: 0x00 - 0x07 Brooktree/Conexant, 0x40 - 0x4b Chrontel, 0x80 - 0x88 Philips, 0xc0 NVIDIA internal |
| TV | 20 | (named "E" in the DCB specification) |
| TV | 22:21 | number of connectors |
| TV | 26:23 | HDTV format: 0 576i, 1 480i, 2 480p60, 3 576p50, 4 720p50, 5 720p60, 6 1080i50, 7 1080i60, 8 1080p24 |

DFP maximum lane field (27:24) in the DCB specification: 1 = one lane, 2 = two lanes and 4 = four lanes (Maxwell and later), 3 =
two lanes and 0xf = four lanes (older encodings, deprecated). A dual-link connection does not force dual-link operation: the
driver uses dual link only above the 165 MHz single-link limit. External link types (word 1 bits 15:8, location 1), with their
8-bit I2C addresses: 0 undefined; 1 SiI164 (0x70); 2 SiI178 (0x70); 3 dual SiI178 (0x70, 0x72); 4 CH7009 (0xea); 5 CH7019
(0xea); 6 DS90C387; 7 SiI164 (0x74); 8 CH7301; 9 SiI1162 (0x72); 0xa reserved; 0xb ANX9801 (0x70, 0x72); 0xc DP501; 0xd ANX9805
(0x70, 0x72, 0x7a, 0x74); 0xe ANX9805 (0x78, 0x76, 0x7e, 0x7c). Nouveau's ANX9805 addresses 0x39 / 0x3b are the 7-bit forms of
the first address of each list.

Dual link: DCB 4.x when the link mask is 3; earlier, when the OR field equals 3 x (its lowest set bit) (two adjacent ORs).

Iteration: stop at an entry whose first u32 is 0x00000000 (seen with DCB 1.5) or 0xffffffff (seen with DCB 2.0); skip an entry
whose type (byte 0 bits 3:0) is 0xf; stop at type 0xe. The DCB specification defines the type as bits 3:0 alone, so mask; the
kernel-mode nvkm walker compares the whole byte 0 with 0x0f/0x0e, which matches only entries with I2C index 0 (a nouveau bug;
the older walker masks). An on-chip TV output
(type 1, location 0) has its I2C index forced to 0xf (none): boards exist with bogus values there.

Matching an output with the IED and DP tables uses two 16-bit keys: `hasht = extdev << 8 | location << 4 | type` (extdev only
when location is not 0) and `hashm = heads << 8 | link << 6 | or_mask`, where `link` is the SOR link mask (0 when the entry has
none, which includes every entry below DCB 4.0 in the kernel-mode parser) (the IED lookup during a mode set uses
`0x100 << head | ffs(link_mask) << 6 | or_mask` for the head being set). A table entry matches when its 16-bit type equals
`hasht` and `(entry_mask & hashm) == hashm` (see "IED table").

#### Output entries, DCB 1.5 (10 bytes)

`conn` = u32 at +0, `conf` = u32 at +6.

| Bits of conn | Field |
|---|---|
| 3:0 | 0 CRT, 1 TV, 2 or 4 flat panel (LVDS if `conn` bit 4 is set, else TMDS), 3 LVDS; other values: stop parsing |
| 13:8 | LVDS: 0x10 = the panel mode does not come from the straps |
| 17:14 | I2C index |
| 20:18 | heads value; the head field is this value + 1, and the OR field is set to the same value (reference assumption) |
| 24:21 | location |
| 27:25 | bus |

CRT: maximum pixel clock = `(conf & 0xffff) x 10` kHz. LVDS outputs always use the power scripts, and use the straps unless
bits 13:8 equal 0x10. No dual link on DCB 1.5.

DCB below 2.1: merge entries that have the same I2C index, type, location and OR by ORing their head masks.

#### Connector table (DCB 3.0+, versions 0x30 and 0x40)

Header: `+0 version`, `+1 header length`, `+2 entry count`, `+3 entry length`, `+4` platform (DCB specification, header of 5
bytes): 0 normal add-in card, 1 add-in card with two back plates, 2 configurable add-in card, 7 desktop with integrated full DP, 8
mobile add-in, 9 MXM module, 0x10 mobile system with all displays on the back, 0x11 mobile with connectors on the back and the left side,
0x18 mobile with extra connectors on the dock, 0x20 Crush (nForce chipset) back plate. Entries were 2 bytes long until mid-2007, 4
bytes since. Entry (bit numbers of the u32; field names from the DCB
specification, which corrects the names the reference uses):

| Bits | Byte.bits | Field |
|---|---|---|
| 7:0 | 0.7:0 | connector type (below) |
| 11:8 | 1.3:0 | location (connector number on the back plate) |
| 12, 13 | 1.5:4 | hot-plug A, B |
| 14, 15 | 1.7:6 | DP-to-DVI dongle detect A, B (GPIO functions 0x4a, 0x4b). Nouveau calls these "DP AUX select"; it does not use them. |
| 16, 17 | 2.1:0 | hot-plug C, D (entry length >= 4) |
| 18, 19 | 2.3:2 | DP-to-DVI dongle detect C, D (GPIO functions 0x53, 0x54) |
| 20 - 23 | 2.7:4 | DP AUX / I2C select A - D (GPIO functions 0x5a - 0x5d: a GPIO that switches the connector's pins between the AUX channel and the DDC bus). Nouveau's "DI". |
| 24 - 26 | 3.2:0 | hot-plug E, F, G |
| 27 | 3.3 | panel self refresh frame lock A (GPIO function 0x85). Nouveau's "SR". |
| 30:28 | 3.6:4 | LCD id (which LCD's GPIO functions, LCD0 - LCD7, belong to this connector) |
| 31 | 3.7 | reserved |

Hot-plug: the lowest set bit of the 7-bit hot-plug select picks a GPIO function: bit 0 -> 0x07, 1 -> 0x08, 2 -> 0x51,
3 -> 0x52, 4 -> 0x5e, 5 -> 0x5f, 6 -> 0x60; the GPIO table then gives the line (HPD interrupt source). No bit = no hot plug.

| Type | Connector |
|---|---|
| 0x00 | VGA |
| 0x01 | DVI-A |
| 0x02 | pod VGA |
| 0x10 | TV composite |
| 0x11 | TV S-video |
| 0x12 | TV S-video breakout |
| 0x13 | TV component |
| 0x14 | TV SCART |
| 0x16 | TV SCART-D (DCB specification: composite and SCART over the blue line of a D-connector) |
| 0x17 | TV D-terminal |
| 0x18 - 0x1a | pod TV (composite, S-video, ...) |
| 0x20 - 0x22 | DVI-I with TV |
| 0x30 | DVI-I |
| 0x31 | DVI-D |
| 0x32 | ADC (Apple Display Connector) |
| 0x38, 0x39 | DMS-59 (DVI halves) |
| 0x3c | BNC |
| 0x40 - 0x43 | LVDS (internal panel, SPWG, ...) |
| 0x45 | TMDS (internal) |
| 0x46 | DisplayPort |
| 0x47 | embedded DisplayPort |
| 0x48 | mini DisplayPort |
| 0x50 - 0x59 | docking-station connectors |
| 0x60 | 3-pin DIN stereo connector in the DCB specification; nouveau treats it as HDMI type A |
| 0x61 | HDMI type A |
| 0x62 | S/PDIF |
| 0x63 | HDMI type C |
| 0x64, 0x65 | DMS-59 DisplayPort halves |
| 0x70 | wireless (WFD) |
| 0x71 | USB-C (nouveau; not in the 2014 DCB specification) |
| 0xff | skip |

The connector table is used only when the DCB is version 0x30 or later with a header of at least 0x16 bytes and the table's own
version is 0x30 or 0x40.

Making up connectors (pre-NV50 driver path): if any output entry has a non-zero connector field, trust the fields as they are.
Otherwise (and always on the board PCI 10de:0392, subsystem 107d:20a2, whose fields are wrong) assign them: walk the outputs in
order; an output with no I2C bus (index 0xf) gets a new connector index of its own; outputs sharing an I2C index share one
connector, numbered in order of first appearance. If more than one output was walked, treat the connector table as absent (its
entries may be random rather than stubs).

#### GPIO table

| Version | Header | Count | Entry length |
|---|---|---|---|
| below 0x30 | 3 | +2 | +1 |
| 0x30 - 0x41 | +1 | +2 | +3 |
| above 0x41 | unsupported | | |

Entry formats:

| Version | Width | line | function | log[0] | log[1] | param | reset fields |
|---|---|---|---|---|---|---|---|
| below 0x40 | u16 | 4:0 | 10:5 | 12:11 | 14:13 | 15 | |
| 0x40 | u32 | 4:0 | 15:8 | 28:27 | 30:29 | 31 | default 24, unk0 25, unk1 26 |
| 0x41 | u32 + u8 | 5:0 | 15:8 | byte +4 bits 5:4 | byte +4 bits 7:6 | 31 | default 7, unk0 23:16, unk1 28:24 |

`log[state]` says how to drive the line for logical state 0 (off) or 1 (on): bit 0 = output value `out`, bit 1 = a direction
flag `D` passed to the drive registers below. The DCB specification defines it for GPIO 4.x: `D = 0` makes the pin an output
driving `out`, `D = 1` makes it an input (tristate). On NV50 and later nouveau writes `!D` into the output-enable bit, which
matches. On NV10 - NV4x nouveau writes `D` unchanged into bit 1 of the line's field, and envytools names that bit OE (output
enable) in its NV17 - G80 sequencer flag list; if both are right, nouveau drives these chips' lines the wrong way round. Which is
true is a hardware question (Open gaps, "Needs a hardware test"). Reading a function's state: `state = (pin_level == (log[1] &
1))`. Function 0xff = unused entry.

GPIO 4.1 entries in full (DCB specification; header 6 bytes, entries 5 bytes):

| Bits | Field |
|---|---|
| 5:0 | GPIO number (0 for a dedicated lock pin) |
| 6 | I/O type: 0 = normal GPIO, 1 = dedicated lock pin (no GPIO behind it) |
| 7 | initial state at boot: 0 = use the "off" fields, 1 = the "on" fields (nouveau's `default`) |
| 15:8 | function |
| 23:16 | output hardware select (nouveau's `unk0`), below |
| 28:24 | input hardware select (nouveau's `unk1`), below |
| 29 | G-SYNC header: raster sync / flip lock connected |
| 30 | reserved |
| 31 | the pin carries a PWM signal |
| 35:32 | lock pin number (0xf = none) |
| 36 / 37 | off data / off enable (1 = input) |
| 38 / 39 | on data / on enable (1 = input) |

Output hardware select: 0x00 normal GPIO; 0x40 - 0x43 raster sync 0 - 3; 0x48 - 0x4b stereo; 0x50 - 0x53 swap-ready out; 0x58
thermal overtemperature; 0x59 fan alert; 0x5a, 0x5b thermal load step; 0x5c PWM output; 0x80 + 4n, +1, +2 = SOR n TMDS PWM, pin A,
pin B. Input hardware select: 1 - 7 AUX hot-plug 0 - 6; 9 - 12 raster sync 0 - 3; 0x11, 0x12 swap ready 0, 1; 0x15 thermal
overtemperature; 0x16 thermal alert; 0x17 power alert; 0x18 fan tachometer. GPIO 4.1 header +4 is a u16 pointer to the external
GPIO master table (below).

| Function | Meaning |
|---|---|
| 0x01 | panel power |
| 0x04, 0x05, 0x06, 0x1a, 0x73, 0x74, 0x75, 0x76 | voltage VID bits 0 - 7 |
| 0x07, 0x08, 0x51, 0x52, 0x5e, 0x5f, 0x60 | hot-plug detect for connectors (see connector table) |
| 0x09 | fan (PWM or on/off) |
| 0x0c | DCB specification: DAC 1 select (switches a DAC between CRT and TV); nouveau calls it TV-DAC 0 |
| 0x10 | thermal / external power event (asserted = missing power) |
| 0x2d | DCB specification: RSET select for HDTV; nouveau calls it TV-DAC 1 |
| 0x3d | fan tachometer |
| 0x4c | power alert (asserted = missing power) |
| 0x79 | external power low (asserted = missing power) |
| 0x81 | voltage regulator PWM |
| 0x84 | logo LED PWM |
| 0xff | unused |

The DCB specification lists about 180 functions. The ones not above (decimal numbers as the specification gives them; hex in
brackets): 0 LCD0 backlight, 2 power status, 3 VSYNC, 13 DAC1 alternate load detect, 14 / 15 stereo, 17 thermal event, 24 FBVDDQ
select, 25 customer, 27 default voltage select, 33 (0x21) LCD0 brightness PWM, 34 required power sense, 35 overtemperature, 39
optional power sense, 42 software slowdown request, 43 hardware slowdown enable, 44 disable power sense, 46 FBVREF select, 48
generic "initialised", 52 / 53 thermal alert / critical, 74 / 75 / 83 / 84 (0x4a, 0x4b, 0x53, 0x54) DP-to-DVI dongle A - D, 77 DAC0
load detect, 79 SCL keeper (for the ANX9805, whose clock stretching the software I2C cannot follow), 90 - 93 (0x5a - 0x5d) DP AUX /
I2C select A - D, 99 GPIO expander 1 interrupt, 106 switched outputs, 108 - 110 MXM direct GPIO 0 - 2, 111 hardware-only slowdown,
120 fan fail-safe PWM, 121 external power emergency, 122 NVVDD PSI, 123 fan with overtemperature, 124 "POSTed" LED, 129 serial VID
PWM for NVVDD, 131 SLI bridge LED, 132 logo LED (0x84), 133 (0x85) PSR frame lock A, 134 / 135 framebuffer clamp, 138 - 179 the
LCD1 - LCD7 groups (six functions each, like LCD0's), 255 skip. Hardware slowdown: functions 16, 17, 34, 39 and 43 relate to GPIO 8,
which (NV18 and NV30 and later) halves, quarters or eighths the clocks when pulled low.

#### External GPIO (XPIO) tables

DCB specification. GPIO 4.0/4.1 header +4 (header of 6 bytes or more) points to the external GPIO master table: header `+0
version` (0x40), `+1 header length` (4), `+2 entry count`, `+3 entry length` (2); entries are u16 pointers to specific tables, 0 =
skip. Specific table header (version 0x40, 7 bytes, entries 4 bytes):

| Offset | Field |
|---|---|
| +4 | expander type: 0 skip the table, 1 PCA9555 on a VIVO pod, 2 ADT7473 fan controller, 3 CX25875 outputs, 4 PCA9555 for MXM HDMI, 5 PCA9536 HDMI/DVI multiplexer, 6 PCA9555, 7 PCA9536, 8 PCA9555 (S/PDIF detect and TV LEDs), 9 ANX9805 (deprecated), 0xa PIC18F24K20 (deprecated) |
| +5 | 8-bit I2C address |
| +6 | bits 1:0 interrupt: 0 none, 1 through the GPU GPIO with function 99; bit 4 bus: 0 primary, 1 secondary |

Its entries use the internal GPIO entry format (function 0 = skip); the GPIO number is the expander's pin (its own pin label, or
pins counted from the one nearest the part's pin 0). The function codes are specific to the expander type, not the internal list:

| Expander type | Functions |
|---|---|
| 1 (VIVO pod PCA9555, 16 pins) | 1, 3, 5, 7, 8, 10 D-connector lines 1A, 1B, 2A, 2B, 3A, 3B; 2 / 4 / 6 user wants 480p-576p / 720p / 1080i; 9 SDTV load detect; 11 enable SDTV connectors; 12 D-connector sense; 13 boot default SDTV rather than component; 14, 15 pod locale bits 0, 1: both 0 North America YPrPb, bit 0 only Japanese D-connector, bit 1 only European SCART RGB, both reserved (the specification's table has no column headings; read here as bit 0 then bit 1) |
| 2 (ADT7473) | 1 fan control (on, off or PWM; as an input the chip switches to automatic control); the GPIO number picks one of its 3 fan controllers |
| 3 (CX25875, 3 pins) | 1 SCART composite (low) / RGB (high); 2 SCART aspect 16:9 (low) / 4:3 (high) |
| 4 (MXM HDMI PCA9555) | 1 digital encoder interrupt enable (SI1930 firmware update I2C clock); 2 SI1930 programming; 3 SI1930 reset |
| 5 (HDMI/DVI mux PCA9536) | 1 DVI/HDMI select; 2 HDMI I2C enable; 3 DVI I2C enable (never both): DVI mode = 1/0/1, HDMI mode = 0/1/0 |
| 6, 7 (PCA9555, PCA9536) | 1 switched-output control (DDC expander or mux); 5 - 7 D-connector lines 1 - 3; 8 D-connector plug detect; 9 - 11 D-connector spare lines 1 - 3; 12 - 19 VSEL0 - VSEL7; 31 LCD self test; 32 LCD lamp status; 36 HDTV select; 37 HDTV alternate detect |
| 8 (PCA9555, S/PDIF and LEDs) | 1 - 5 LEDs for 480/576i, 480/576p, 720p, 1080i, 1080p (outputs); 6 HD audio signal detect; 7 / 8 S/PDIF coax / header signal detect (inputs); 9 S/PDIF input select (0 coax, 1 header); 10 "panic" button (lowest resolution); 11 resolution-change button |
| 9 (ANX9805, deprecated from Fermi) | 1 - 4 DP-to-DVI dongle detect A - D (inputs, tied to the connector table's DP2DVI bits) |
| 0xa (PIC18F24K20, deprecated from Fermi) | 1 switched-output control |

(DCB specification, "External GPIO Assignment Specific Table Entry".) Nouveau parses the
headers (reading bit 4 as "AUX channel 1"; the specification calls it the I2C bus) but its parser never returns an entry, so
mainline never drives an expander. A driver drives an expander pin by writing the expander's own output and configuration
registers over I2C; for the PCA95xx parts those are in the parts' data sheets.

#### GPIO registers

| Chips | Drive (`D` = log bit 1, `out` = log bit 0) | Sense | Interrupt status / enable |
|---|---|---|---|
| NV10 - NV4x | lines 0-1: 0x600818, shift 16 x line, field mask 0x11: bit 4 = `D`, bit 0 = `out`. Lines 2-9: 0x60081c, shift 4 x (line - 2), bit 1 = `D`, bit 0 = `out`. Lines 10-13: 0x600850, shift 4 x (line - 10), same bits. Read-modify-write. | lines 0-1: bit 8 of the shifted value; others: bit 2 | 0x001104 (status, write the read value back to clear) / 0x001144 (enable) |
| NV50 - GT21x | `0xe104, 0xe108, 0xe280, 0xe284` for lines 0-7, 8-15, 16-23, 24-31; 4 bits per line at shift 4 x (line & 7): bit 1 = `!D` (output enable), bit 0 = `out` | bit 2 | 0x00e054 / 0x00e050; G94+: also 0x00e074 / 0x00e070 for lines 16-31 |
| GF119 - Turing | 0x00d610 + 4 x line: bit 13 = `!D` (output enable), bit 12 = `out`; then set bit 0 of 0x00d604 (update latch) | bit 14 | GF119: as G94; GK104+: 0x00dc00 / 0x00dc08 (lines 0-15), 0x00dc80 / 0x00dc88 (16-31) |
| GA102 and later | 0x021200 + 4 x line, same bits; latch 0x00d604 bit 0 | bit 14 | 0x021640 / 0x021648 (0-15), 0x02164c / 0x021654 (16-31) |

Interrupt words: bits 15:0 = "went high" for lines 0-15, bits 31:16 = "went low"; the second register does the same for lines
16-31. Handling: `stat = status & enable`; write the status value that was read back to the status register to acknowledge. NV10
and NV50 (not G94) have 16 interrupt lines; G94 and later 32. Line numbers outside a generation's range are invalid.

GPIO reset (put every function into its default state; INIT_GPIO, and at driver start):

- NV50 - GT21x (GPIO v0x40): for each entry with function != 0xff, drive it to state `default` (bit 24), then
  `R[0xe100 (lines 0-15) or 0xe28c (16-31)]`: mask `0x00010001 << (line & 15)`, value `(unk1 << 16 | unk0) << (line & 15)`.
- GF119 and later (v0x41): drive to `default` (bit 7), then the low byte of `0x00d610 + 4 x line` (0x021200 + 4 x line on GA102+)
  = unk0 (the pin's alternate function select); if unk1 != 0, the low byte of `0x00d740 + 4 x (unk1 - 1)` = line (routes the pin to
  a special function input).

#### I2C (CCB) table

| DCB version | Location | Header | Count | Entry length |
|---|---|---|---|---|
| 0x30 and later | u16 at DCB +4; byte +0 = CCB version | +1 | +2 | +3 |
| 0x15 - 0x2f | u16 at DCB +2 | 0 | 16 | 4 |

The reference rejects the table when the DCB version is 0x42 or above (which the DCB parser already refuses); it does not check
the CCB's own version byte beyond choosing the entry format below. CCB 3.0 and 4.0 header byte +4: bits 3:0 = primary ("default
0") bus index, bits 7:4 = secondary. CCB 4.1 (DCB specification) has a 6-byte header with the primary index in byte +4 and the
secondary in byte +5; nouveau reads the 4.0 form for both, which gives the same primary only while the secondary is 0. Without a
CCB 3.0 header (DCB below 3.0) nouveau uses index 2 for both; no specification of those older DCBs is published.

CCB 4.0 entries in the DCB specification are a u32: bits 31:24 access method (0 - 4 reserved, used by older DCBs; 5 = I2C, 6 = DP
AUX). I2C method: bits 3:0 physical I2C port (0 DDC0, 1 DDC1, 2 DDC2, 3 I2C), bits 7:4 speed (0 default, 1 100 kHz, 2 200 kHz, 3
400 kHz, 4 800 kHz, 5 1.6 MHz, 6 3.4 MHz, 7 60 kHz), bit 8 the pad is a hybrid I2C/AUX pad, bits 12:9 the DP AUX port that shares
it. AUX method: bits 3:0 AUX port, bit 8 hybrid, bits 12:9 the I2C port that shares the pad. These are nouveau's types 5 and 6
(byte +3) with the shared-port bit at byte +1 bit 0. CCB 4.1 entries: bits 4:0 I2C port, bits 9:5 AUX port (0x1f = unused), bits
31:28 speed (as above; 8 = 300 kHz).

Entry formats:

| CCB version | Type | Fields |
|---|---|---|
| 0x41 | "PMGR" (I2C and AUX in the I2C controller block) | u32 bits 4:0 = I2C port, bits 9:5 = AUX port; 0x1f = none; both 0x1f = unused entry. The AUX port shares the pad with the I2C port. |
| 0x30 - 0x40 | byte +3 | as below |
| below 0x30 | byte +3 & 7; 7 = unused | as below |

| Type | Name | Fields |
|---|---|---|
| 0 | NV04 bit-bang | +0 drive CRTC index, +1 sense CRTC index |
| 4 | NV4E bit-bang | +1 register offset (0x600800 + offset) |
| 5 | NVIO bit-bang | +0 bits 3:0 port; if +1 bit 0, shared with AUX port +1 >> 1 |
| 6 | NVIO AUX | +0 bits 3:0 AUX port; if +1 bit 0, shared (I2C over the same pad) |

BMP fall-back (no CCB entry, BMP present, index 0 or 1): type 0 with drive/sense CRTC indexes from BMP +58/+59 (index 0, defaults
0x3f/0x3e) or +60/+61 (index 1, defaults 0x37/0x36); these bytes are at absolute 0x4c - 0x4f for BMP major below 4.

Bit-bang registers:

| Type | SCL drive | SDA drive | SCL sense | SDA sense |
|---|---|---|---|---|
| NV04 (CRTC indexed, head 0) | CR[drive] bit 5 (always write bit 0 = 1) | CR[drive] bit 4 | CR[sense] bit 2 | CR[sense] bit 3 |
| NV4E | R[0x600800 + off]: mask 0x2f, value 0x21 (high) / 0x01 (low) | mask 0x1f, 0x11 / 0x01 | bit 18 | bit 19 |
| NV50 - GT21x port n | R[port_reg[n]] bit 0 (keep a shadow; write the whole word) | bit 1 | bit 0 | bit 1 |
| GF119+ port n | R[0x00d014 + 0x20 n] bit 0 | bit 1 | bit 4 | bit 5 |

NV50 port registers: 0x00e138, 0x00e150, 0x00e168, 0x00e180, 0x00e254, 0x00e274, 0x00e764, 0x00e780, 0x00e79c, 0x00e7b8
(ports 0 - 9; a higher port number is invalid). Initial value 0x00000007 on NV50 and GF119 (written when the bus is set up). NV04
type: the drive write always sets bit 0 of the CRTC register as well. The hardware I2C/AUX engines are in
[DisplayEvo.md](DisplayEvo.md).

Bit-bang timing used by the reference's own bit-banging code (it can also use the generic Linux algorithm instead): wait 1 us
after each SCL/SDA rise or fall and 5 us of hold time around each clock edge and at start/stop; when releasing SCL, poll the SCL
sense bit every 1 us for up to 2.2 ms (clock stretching) before giving up with a timeout.

#### External device table

DCB 0x30, 0x40 or 0x41 exactly: u16 at DCB +0x12 (0 = none). Header: version, header length, entry count, entry length; entries
start at table + header length. Entry: `+0 type`,
`+1 8-bit I2C address`, `+2` bit 4 = bus (0 primary, 1 secondary). Version 0x40 with a header of 5 or more: header byte +4 bit 0 =
do not probe for undeclared devices. The DCB specification calls it the I2C device table and adds, in the entry's u32: bit 20 the
bus (= byte +2 bit 4), bits 23:21 write-access privilege level and bits 26:24 read-access privilege level (all values reserved so
far, so 0).

Device types, nouveau's list:

| Type | Device |
|---|---|
| 0x02 | LM89 temperature sensor |
| 0x40 | VT1103M voltage controller |
| 0x41 | PX3540 voltage controller |
| 0x42 | VT1105M voltage controller |
| 0x4c | INA219 current sensor |
| 0x4d | INA209 current sensor |
| 0x4e | INA3221 three-channel current sensor |
| 0x70 | ADT7473 temperature/fan controller |
| 0x90 | HDCP key EEPROM |
| 0xff | unused |

The DCB specification's list: thermal sensors 0x01 ADM1032, 0x02 MAX6649, 0x03 LM99, 0x06 MAX1617, 0x07 LM64, 0x0a ADT7473, 0x0b
LM89, 0x0c TMP411, 0x0d ADT7461 (0x04, 0x05, 0x08, 0x09 deprecated); 0x30 ADS1112 ADC; 0xc0 PIC16F690 microcontroller; voltage
controllers 0x40 VT1103, 0x41 PX3540, 0x42 VT1165, 0x43 CHL8203/8212/8213/8214, 0x44 NCP4208, 0x48 CHL8112A/B, 8225, 8228, 0x49
CHL8266, 8316, 0x4a DS4424N, 0x4b NCT3933U; current sensors 0x4c INA219, 0x4d INA209, 0x4e INA3221; 0x50 CY2XP304 clock
generator; GPIO expanders 0x60 PCA9555, 0x82 PCA9536; 0x70 ADT7473; 0x80 SI1930 microcontroller; 0xb0 I2C slave of GT21x - GF10x,
0xb1 I2C slave of GF11x and later; 0xd0 ANX9805; 0xff skip. Disagreements with nouveau: the specification has 0x02 = MAX6649 and
0x0b = LM89 where nouveau says 0x02 = LM89, and 0x42 = VT1165 where nouveau says VT1105M. Mainline follows its own list.

#### Spread spectrum table

DCB specification; header +0x10. Header: version 0x41, header length 5, entry count, entry length 2. Entry (u16): bit 0 valid; bits
2:1 VPLL source (0 internal VPLL 0, 1 internal VPLL 1, 2 external, 3 the PLL itself); bits 7:4 DCB index; bits 13:8 frequency
deviation in 0.05 % steps; bit 14 type, 0 = centre spread, 1 = down spread; bits 3 and 15 reserved. Header byte +4 is a flags byte
with no bits defined. The deviation and type are used only when the source is 3 (the VPLL's own spread): centre spread then spans
twice the deviation, down spread once. The modulation frequency is fixed at 33 kHz. Nouveau does not read this table.

#### HDTV translation and switched outputs tables

DCB specification; nouveau reads neither. HDTV translation (header +0x17): header `+0 version` (0), `+1 header length` (4), `+2
entry count`, `+3 entry length` (1); the state of the two HD-dongle strap GPIOs indexes the entries; entry bits 3:0 = HD standard
(0 576i, 1 480i, 2 480p60, 3 576p50, 4 720p50, 5 720p60, 6 1080i50, 7 1080i60, 8 1080p24).

Switched outputs (header +0x19), for boards where a GPIO switches detection, selection or the DDC bus between outputs: header
version 0x10, header length 4, entry count, entry length 5. Entry: bits 4:0 DCB index, bits 7:5 reserved, then four 8-bit groups,
in this order: device selection, detection switching, detection load, DDC switching. Each group: bit 0 = GPIO is on an external
expander, bits 5:1 = GPIO number (0x1f = not used), bit 6 = state, bit 7 reserved. For selection, detection switching and DDC
switching the state is the logical GPIO state to set before using the output; for detection load it is the physical level that
means "connected". To detect: set the detection-switching GPIO, then read the load GPIO.

#### MXM

BIT 'x' (version 1). SOR map (versions 0x10, 0x11): header length +1, count +3, then one byte per MXM digital connection:
bits 3:0 = SOR, bits 5:4 = link mask. DDC map (version 0x10): same header, one byte per MXM DDC port: bits 3:0 = I2C index for
non-DP outputs, bits 7:4 = for DP (AUX). Built-in SOR maps when the table is missing (index by digital connection):

| Chips | Map |
|---|---|
| G84, G86 | 00 12 22 11 32 31 11 31, then 00 |
| G92 | 00 12 22 11 32 31 11 31 11 31, then 00 |
| G94, G96 | 00 14 24 11 34 31 11 31 11 31 12, then 00 |
| G98 | 00 14 12 11 00 31 11 31 11 31, then 00 |

Default DDC map for MXM 2.x: `(port << 4) | port`.

The MXM System Information Structure (SIS) comes from, tried in this order: an I2C EEPROM at 7-bit 0x54 (or 0x56) on the bus
given by the low nibble of DDC map entry 1 (the LVDS DDC; 0xf = none) (read 6 bytes from offset 0, then header + structure
length); ACPI `_DSM` with GUID 4004A400-917D-4CF2-B89C-79B62FD55665, revision
`(version & 0xf0) << 4 | (version & 0x0f)`, function 0x10, argument buffer {0}; or WMI GUID F6CB5C3C-9CAE-4EBD-B577-931EA32A2CC0
method with {"MXMI" (0x494d584d), version, 0} to get the version and {"MXMS" (0x534d584d), version, 0} for the structure.
SIS: u32 "MXM_" (0x5f4d584d), version bytes +4/+5 (0x0200, 0x0201 or 0x0300), u16 length +6, 8-bit sum over header + length must be
0. Descriptors follow (type = byte 0 bits 3:0): 0 output device (header 8 bytes in 3.0, else 6), 1 cooling, 2 thermal, 3 input
power (4), 4 GPIO (4 + 2 x ((u32 bits 24:20))), 5 vendor (8), 6 backlight (3.0: 4 + 8 x (byte 1 bits 7:4); else 8), 7 fan (8 +
4 x (byte 1 bits 2:0)). Output device: bits 7:4 output type, 11:8 DDC port, 16:12 connector type, 22:19 digital connection.

With MXM present on a DCB 4.0/4.1 board, the reference "sanitises" the DCB: for each DCB output find an SIS output device of the
same type (and for digital outputs, whose SOR map entry matches the OR and link); if none, disable the output (type 0xf);
otherwise set the I2C index from the DDC map, the link mask from the SOR map, and correct the connector type (MXM connector 0x02 ->
HDMI, 0x03 -> DVI-D, 0x0e -> eDP with conf bit 16 and the power-script bit, 0x07 -> eDP; LVDS 0x01 sets the power-script bit).

## 7. Initialization

### Deciding whether the board needs a POST

| Chips | Test |
|---|---|
| NV04 - NV4x | Not posted if the CRTC horizontal total (CR06, CR07 bits 0 and 5, CR25 bit 0, CR41 bit 0) is 0. |
| NV50 - GT21x | Posted unless the display engine is absent (then assume a secondary GPU: post) or CR00 and CR1A are both 0. |
| GF100 - GP10x, GV100 | Not posted if 0x02240c bit 1 is clear; but if the display engine exists and CR00 or CR1A is non-zero, treat as posted (some VBIOSes forget the bit). |
| TU102 and later | Never posted by the driver: wait for the GPU firmware (below). |

Resume from suspend (other than power-off) always requires a new POST. A user option may force one.

### NV04 - GT21x and GF100 - GM10x: running the scripts

1. NV04 - NV4x pre-init: set bit 0 of PMC_ENABLE 0x000200 (makes the I2C buses reachable); read the VGA owner (CR44; NV11 below)
   once, keep it for unload, and set the owner to head 0 (CR44 = 0). Then do the "posted" test above.
2. Unlock the extended CRTC registers on every chip (CR1F = 0x57 before NV50, CR3F = 0x57 on NV50 and later; on NV11 also CR1F
   of head 1 unless 0x001084 bit 28 is set).
3. Run the boot scripts ([VideoBios.InitOpcodes.md](VideoBios.InitOpcodes.md) section 4). On BMP-era boards the scripts use
   CONFIGURE_PREINIT / CONFIGURE_MEM / CONFIGURE_CLK or COMPUTE_MEM to bring up memory (section 9).
4. NV50 and later, after a POST: for every DCB output entry, find its IED output entry (section 12) and run its script 0 with
   that output, `or = index of the lowest set bit of the OR mask`, and the SOR link. The interpreter's link test (bit 29 address
   modifier, InitOpcodes section 1) expects the link mask (1 = A, 2 = B), as the display code passes it; the reference's devinit
   instead passes `1 if the link mask is 2 else 0`, so in this run the bit-29 modifier never adds 0x80 and a link-A output
   reports "script needs OR link". The devinit specification defines the bit-29 input as the sublink index of the output (link B
   adds 0x80), so this is a nouveau bug: pass the link mask, as the display code does.
5. On unload: restore the saved VGA owner (pre-NV50) and lock the CRTC registers again (0x99 to CR1F / CR3F).

The NV11 VGA owner is not a plain CR44 read: if 0x001084 bit 28 is set the heads are tied (owner 4); otherwise, with
`sl = CR28 bit 7` and `tv = CR33 bit 0` read on each head, the owner is head A (0) if A has sl and not tv, else head B (3) if B
has sl and not tv, else A if A has sl, else B if B has sl, else A. Writing the owner (value 0 or 3, or 4 = tied): on NV11 first
read CR1F of both heads (a hardware lock-up workaround), then write CR44 on head 0, and on NV11 also write the same value to CR2E
twice.

### GM20x - GP10x, GV100: devinit on the PMU

1. BIT 'I' must be version 1 and at least 0x1c bytes; otherwise fail.
2. Find the PMU application of type 0x04 (DEVINIT) in the BIT 'p' table (section 8). If none, fail.
3. Reset the PMU falcon ([Falcon.md](Falcon.md)).
4. Upload the boot (non-secure) code: write `0x10a180 = 0x01000000 | boot_pmu_addr`; for each 32-bit word at byte offset `i`,
   if `(i & 0xff) == 0` write `0x10a188 = (boot_pmu_addr + i) >> 8`; write the word to 0x10a184. Pad with zero words to a
   256-byte boundary.
5. Upload the code (secure) the same way with `0x10a180 = 0x11000000 | code_pmu_addr`.
6. Upload the data: `0x10a1c0 = 0x01000000 | data_pmu_addr`, then each word to 0x10a1c4.
7. Read the argument pointer: write `0x10a1c0 = args_pmu_addr + 8`; `p = read(0x10a1c4)`. Then for slot `s`: write
   `0x10a1c0 = p + s`, read 0x10a1c4.
8. Upload the opcode tables image ('I' +0x14, length 'I' +0x16) as data to the DMEM address in slot 0x08.
9. Upload the boot scripts image ('I' +0x18, length 'I' +0x1a) to the address in slot 0x10.
10. Write `0x10a040 = 0x00005000`; start: `0x10a104 = init_pmu_addr`, `0x10a10c = 0`, `0x10a100 = 2`.
11. Poll 0x10a040 bit 13 for up to 2 s; time out = failure.
12. Optionally load and start the PRE_OS application (type 0x01) the same way (steps 3 - 6 and 10's start, without the tables):
    it controls the fans until the driver's own PMU firmware runs.
13. Then step 4 of the previous procedure (IED script 0 per output), if posted.

When no POST is needed, step 12 may still be skipped; the reference loads PRE_OS only when posting.

For BMP-era boards the pre-NV50 display path also: does nothing further (no HWSQ load) on VBIOS major version 0; takes the "mobile"
flag from CR4B bit 6 (not the BMP feature byte) on images below major 5, since the init always sets it; and resets its LVDS
bookkeeping (last script run, "init" done) when the board was not posted.

### TU102 and later: waiting for the GPU firmware

1. Poll (every 1 - 2 ms; the reference allows about 2 to 4 seconds) until `0x118128` bit 0 is set and then `0x118234 & 0xff`
   equals 0xff. Read 0x118234 only after 0x118128 bit 0 is set (until then the register is not readable from the CPU).
2. GH100 and later: no wait (the FSP handles boot).
3. FWSEC must then be run by the driver for the GSP boot (section 8).

### BMP-era memory initialisation (NV04 - NV2x)

Run by COMPUTE_MEM (0x63) or by CONFIGURE_MEM (0x66) on very old images. All probes write and read 32-bit words through the
framebuffer aperture (BAR1), with write-combining flushed after each write. "readback(off, v)" = write `v` at `off` and report
whether reading `off` returns `v`. Registers: PFB_BOOT_0 0x100000 (bits 1:0 amount: 0 = 32 MiB, 1 = 4, 2 = 8, 3 = 16; bit 2 =
128-bit bus; bits 5,3 type (mask 0x28): 0x00 SGRAM 8 Mbit, 0x08 SGRAM 16 Mbit, 0x10 SGRAM 16 Mbit 4-bank, 0x18 SDRAM 16 Mbit,
0x20 SDRAM 64 Mbit, 0x28 SDRAM 64 Mbit x16; bit 8 UMA enable; bits 15:12 UMA size), PFB_DEBUG_0 0x100080 (bit 4 refresh off),
CFG0 0x100200 (bit 29 scrambler enable), CFG1 0x100204, scrambler words 0x100400 + 4 i (i = 0 - 7), REFCTRL 0x100210 (bit 31
valid). Which sequence a chip uses (nouveau's devinit per chipset):

| Chips | Sequence |
|---|---|
| NV04 | NV04 |
| NV05 | NV05 |
| NV10, NV11, NV15, NV17, NV18, NV34 | NV10 |
| NV20, NV25, NV28, NV2A, NV30, NV31, NV35, NV36 | NV20 |
| NV1A, NV1F (IGPs), NV40 family | none (COMPUTE_MEM does nothing) |

**NV04.** `p = 0xdeadbeef`.

1. Screen off: SR01 |= 0x20. Refresh off: PFB_DEBUG_0 |= 0x10.
2. PFB_BOOT_0 = 0x0b (16 MiB, 128-bit, SGRAM 16 Mbit; the whole register is replaced). Write `p` to offsets 0, 4, 8, 0xc; write `p + 1` to 0x400000.
3. If offset 0 now reads `p + 1` (the 4 MiB write wrapped): type = SDRAM 16 Mbit (0x18), refresh on, write `p` to 0 - 0xc again;
   if the low 16 bits at 0xc differ from those of `p`, clear the 128-bit bit and set the amount to 8 MiB.
4. Else, if the high 16 bits at 0xc differ from those of `p`: clear the 128-bit bit and set the amount to 4 MiB.
5. Else, if offset 0 does not read `p`: amount = 8 MiB if readback(0x800000, p) succeeds, else 4 MiB; type = SGRAM 8 Mbit.
6. Else, if readback(0x800000, p) fails: amount = 8 MiB.
7. Refresh on (clear PFB_DEBUG_0 bit 4); screen on (SR01 &= ~0x20).

**NV05.** `strap = (R[0x101000] >> 2) & 0xf`. With the BMP memory init table (BMP +24): `cfg0 = rom8(table + 2 strap)`,
`cfg1 = rom8(table + 2 strap + 1)`; without it, from the built-in table indexed by strap (strap 0 - 7: {0x24, 0}, {0x28, 0},
{0x24, 1}, {0x1f, 0}, {0x0f, 0}, {0x17, 0}, {0x06, 0}, {0, 0}).

1. Screen off (SR01 |= 0x20). If PFB_BOOT_0 bit 8 (UMA) is set, go to step 7.
2. Refresh on (PFB_DEBUG_0 &= ~0x10).
3. With the table: write the eight u32 at table + 0x10 to 0x100400 - 0x10041c.
4. PFB_BOOT_0 bits 5:0 = `cfg0`. If `cfg1` bit 7: CFG0 |= bit 29. CFG1 = (CFG1 & ~0x700001) | ((cfg1 & 1) << 20), then CFG1
   |= 1.
5. Width: write `p` (0xdeadbeef) to 0 - 0xc; if 0xc does not read `p`, clear the 128-bit bit.
6. Amount (`v` = amount field now): if `v` is 32 MiB and either readback(0x1000000, p + 1) or readback(0, p + 2) fails, set
   16 MiB; if `v` is 16 MiB and readback(0x800000, p + 3) fails, set 8 MiB (each test increments `p` first, so the values are
   p + 1, p + 2, ... in the order the tests run); then if readback(0x400000, next p) fails, set 4 MiB.
7. Screen on (SR01 &= ~0x20). Refresh stays on.

**NV10.** Widths tried (CFG0 bits 5:4): 0x10, 0x00 and, on NV17, NV18 and NV34 (chipset 0x17 and later), also 0x20.

1. REFCTRL = 0x80000000.
2. For each width: CFG0 bits 5:4 = width; up to four times: write 0 to offset 0x1c four times, write `p` (0xdeadbeef) to 0x1c
   and 0 to 0x3c; if 0x1c reads `p`, keep this width and stop. If none matches, the last width stays.
3. `p <<= 1` (0xbd5b7dde). Up to four times: `off = R[0x10020c] - 1 MiB`; write `p` at `off` and 0 at 0; read offset 0 four
   times; if `off` reads `p`, done.
4. If no attempt matched, a memory chip is missing: clear CFG0 bit 12 (use only the lower half of the address space).

**NV20.** `mask = 0x300` on chipset 0x25 and later, else 0x900.

1. REFCTRL = 0x80000000; CFG0 |= `mask` (full addressing).
2. `amount = R[0x10020c]`; for `off = amount` down to above 32 MiB in 32 MiB steps: write the value `off` at offset `off - 4`.
3. If the word at `amount - 4` does not read back as `amount`, clear the `mask` bits of CFG0 (upper half missing).

NV30-family specifics (CFG0 layout, which bits the mask selects) are in [NV30NV40.md](NV30NV40.md) section 7.

## 8. Firmware

The VBIOS carries falcon programs: on GM20x - GV100 the PMU devinit and PRE_OS applications, and on Turing to Ada the FWSEC
program that the driver must run on the GSP falcon to set up the protected region the GSP-RM boots from. No firmware file is
needed for these; they are read from the ROM (after the relocation rule of section 6).

### Falcon application table (BIT 'p', version 2)

The token's +0 u32 points to a table: `+0 version`, `+1 header length`, `+2 entry length`, `+3 entry count`. Entry (at table +
header length + i x entry length): `+0 type u8` (nova calls it the application id), `+1 target id u8` (unused), `+2 data u32`
(ROM address of the application's descriptor, subject to the relocation rule of section 6).

| Type | Application |
|---|---|
| 0x01 | PRE_OS (fan control before the driver) |
| 0x04 | DEVINIT |
| 0x05 | FIRMWARE_SEC_LIC: open RM accepts it as an FWSEC image in every mode (it takes the first entry that is 0x05, or 0x45 / 0x85 as below) |
| 0x45 | FWSEC, debug-signed: open RM uses it when the GPU's debug fuse says debug mode (below) |
| 0x85 | FWSEC, production-signed: used on production-fused GPUs (the only FWSEC entry nouveau and nova use) |

Open RM's falcon ucode table header (version 1) is 6 bytes: `+0 version`, `+1 header size`, `+2 entry size`, `+3 entry count`,
`+4 descriptor version`, `+5 descriptor size`; entries are `{app id u8, target id u8, descriptor pointer u32}` as above.

Application descriptor for PRE_OS and DEVINIT (`d` = descriptor address). The program bytes start at `d + 0x30`:

| Offset | Width | Field |
|---|---|---|
| +0x08 | u32 | init (entry) address in falcon IMEM |
| +0x0c | u32 | arguments address in DMEM |
| +0x10 | u32 | IMEM base address |
| +0x18 | u32 | boot code start, as an offset (`bs`) |
| +0x1c | u32 | boot code end (`be`); boot size = `be - bs` |
| +0x20 | u32 | code size |
| +0x24 | u32 | data offset from `d + 0x30` |
| +0x28 | u32 | data DMEM address |
| +0x2c | u32 | data size |

Derived load parameters:

| Part | ROM source | Falcon destination | Size |
|---|---|---|---|
| boot code (non-secure) | `d + 0x30` | IMEM `R(+0x10) + R(+0x18)` | `R(+0x1c) - R(+0x18)` |
| code (secure) | `d + 0x30 + boot size` | IMEM boot address + boot size | `R(+0x20)` |
| data | `d + 0x30 + R(+0x24)` | DMEM `R(+0x28)` | `R(+0x2c)` |

(Nothing in the reference gives meaning to bytes +0x00 - +0x07 and +0x14 of the descriptor.) nova reaches the same table for
FWSEC, see below.

### PMU lookup table (Turing and later, nova's path)

This is the same 'p' table as above, located without the relocation helper:

1. BIT token 0x70 ('p') +0 u32 = ROM address of the table. Subtract the length of the PC-AT image; the result is an offset into
   the FWSEC section (the bytes of all images of type 0xE0, concatenated, skipping the EFI image). A result below 0 is an error.
2. Table header: `+0 version`, `+1 header length`, `+2 entry length`, `+3 entry count`. Entries: `+0 application id u8`,
   `+1 target id u8`, `+2 data u32`; the table must fit in the section.
3. For FWSEC, take the first entry with application id 0x85 (production); the ucode descriptor is at `entry data - PC-AT image
   length` within the FWSEC section. Nouveau and nova use 0x85 only. Open RM chooses: 0x05 always qualifies; 0x45 when the GPU is
   in debug mode; else 0x85. Debug mode is fuse `NV_FUSE_OPT_SECURE_GSP_DEBUG_DIS` bit 0 = 0: register 0x02174c on TU10x and
   0x82074c on GA100 and later (open RM `dev_fuse.h`). A production board reads 1 there and needs 0x85.

### FWSEC ucode descriptor

The first u32 ("Hdr"): bit 0 must be 1 (version field valid), bit 1 reserved, bit 2 = image encrypted, bits 7:3 reserved, bits
15:8 = version (2 or 3; open RM also defines 1, which GSP-RM does not use, and 4), bits 31:16 = descriptor size in bytes (open
RM). The ucode image (IMEM part followed by DMEM part, `IMEMLoadSize + DMEMLoadSize` bytes) starts at `descriptor + descriptor
size`.

Version 2 (all u32): Hdr, StoredSize, UncompressedSize, VirtualEntry, InterfaceOffset, IMEMPhysBase, IMEMLoadSize, IMEMVirtBase,
IMEMSecBase, IMEMSecSize, DMEMOffset, DMEMPhysBase, DMEMLoadSize, alternate IMEM load size, alternate DMEM load size (60 bytes).
Loading: non-secure IMEM = image bytes 0 .. `IMEMLoadSize - IMEMSecSize` to IMEM `IMEMPhysBase`; secure IMEM = `IMEMSecSize` bytes
to IMEM `IMEMSecBase` (nouveau takes them from image offset 0 as well); DMEM = `DMEMLoadSize` bytes from image offset `DMEMOffset`
to DMEM `DMEMPhysBase`. A generic falcon bootloader (the "acr/bl" firmware file: its descriptor's start tag x 256 is the boot
address) loads and starts it. Open RM loads version 2 the same way: the non-secure IMEM part is `IMEMLoadSize - IMEMSecSize`
bytes at `IMEMPhysBase`; the secure part (its size rounded up to 256) goes to `IMEMSecBase - IMEMVirtBase + IMEMPhysBase`; the
entry point is `VirtualEntry`; the DMEM data is at image offset `DMEMOffset`, and the interface table offset is relative to that
DMEM data. So the DMEM image offset for the interface table is `DMEMOffset`, as nouveau has it; nova's `IMEMLoadSize` gives the
same result only when the DMEM part follows the IMEM part directly. Open RM for version 3: image size = `StoredSize` rounded up to
256, DMEM data at image offset `IMEMLoadSize`, total signature bytes = descriptor size - 44.

Version 3 (0x2c bytes):

| Offset | Width | Field |
|---|---|---|
| +0x00 | u32 | Hdr |
| +0x04 | u32 | StoredSize |
| +0x08 | u32 | PKCDataOffset (where in DMEM the signature goes) |
| +0x0c | u32 | InterfaceOffset (DMEM offset of the application interface table) |
| +0x10 | u32 | IMEMPhysBase |
| +0x14 | u32 | IMEMLoadSize |
| +0x18 | u32 | IMEMVirtBase |
| +0x1c | u32 | DMEMPhysBase |
| +0x20 | u32 | DMEMLoadSize |
| +0x24 | u16 | EngineIdMask |
| +0x26 | u8 | UcodeId |
| +0x27 | u8 | SignatureCount |
| +0x28 | u16 | SignatureVersions (bit mask) |
| +0x2a | u16 | reserved |

Version 3: the `SignatureCount` RSA-3K signatures of 384 bytes each start at descriptor + 0x2c; the image follows at descriptor +
descriptor size. Load IMEM = image bytes 0 .. `IMEMLoadSize` to IMEM `IMEMPhysBase`; DMEM = the next `DMEMLoadSize` bytes (padded
to a multiple of 256) to DMEM `DMEMPhysBase`; the boot address is 0. Choosing the signature: read the falcon's fuse version `f`
for (`EngineIdMask`, `UcodeId`) ([Falcon.md](Falcon.md)); bit `f` of `SignatureVersions` must be set, otherwise fail; the index of
the signature to use is the number of set bits of `SignatureVersions` below bit `f`. Copy it (96 u32) into the DMEM image at
`PKCDataOffset` before loading. If `SignatureCount` is 0, nothing is patched. The heavy-secure boot itself is in
[Falcon.md](Falcon.md) and [GspRm.md](GspRm.md).

### Application interface and the DMEM mapper

In the DMEM part of the image, at offset `InterfaceOffset` (for v3: image offset `IMEMLoadSize + InterfaceOffset`): header
`+0 version` (must be 1), `+1 header size`, `+2 entry size`, `+3 entry count`; entries (at header + header size + i x entry size)
`{u32 id, u32 dmem_offset}`. Id 4 is the DMEM mapper, a structure at DMEM-image offset `dmem_offset` (version 3 layout); if no
entry has id 4, fail:

| Field (in order, u32 unless stated) |
|---|
| signature, version (u16), size (u16) |
| command-in buffer offset, command-in size |
| command-out buffer offset, command-out size |
| NVF image offset, NVF image size |
| printf header, ucode build timestamp, ucode signature |
| init command (u32): the command to run |
| feature flags, command mask 0, command mask 1, multi-target table |

Commands: 0x15 = FRTS (set up the firmware runtime security region in VRAM), 0x19 = SB (secure boot). Open RM runs FWSEC-SB
when the driver unloads, to put back the pre-OS applications (fan control and the like) that the GSP boot stopped. Open RM
requires the interface table to have at least 2 entries.

Patch the mapper's init command, then fill the command-in buffer (DMEM-image offset `command-in buffer offset`); the same
read_vbios part is written for both commands, frts_region only for FRTS:

| Part | Fields (all u32 unless stated, in this order) |
|---|---|
| read_vbios (24 bytes) | ver = 1, hdr = 24 (its own size), addr u64 = 0, size = 0, flags = 2 |
| frts_region (20 bytes) | ver = 1, hdr = 20, addr = (FB offset of the region) >> 12, size = (region size) >> 12, ftype = 2 (framebuffer) |

The firmware is then run on the GSP falcon in heavy-secure mode with mailbox 0 = 0 ([Falcon.md](Falcon.md)). nova also checks that
the resulting WPR2 lower bound equals the requested FRTS address.

After FWSEC halts: FRTS error = `read(0x001400 + 0x0e x 4) >> 16`, must be 0; SB error = `read(0x001400 + 0x15 x 4) & 0xffff`.
The WPR2 bounds are then readable at 0x1fa824 / 0x1fa828 and must be non-zero. The region size and placement are given in
[GspRm.md](GspRm.md).

Open RM's arguments and checks (TU102 code, used up to Ada):

| Command | Command-in buffer | Checks after the run |
|---|---|---|
| FRTS (0x15) | read_vbios (24 bytes, flags 2) followed by frts_region: size 0x100 pages of 4 KiB (1 MiB), media type 2 (framebuffer), address = FRTS offset >> 12 | scratch 0x0e bits 31:16 = 0; WPR2 upper bound non-zero; WPR2 lower bound == FRTS offset >> 12 |
| SB (0x19) | read_vbios only, flags 2 | the PRIV level mask of secure scratch group 05 has read protection level 0 enabled; the GPU firmware boot progress reads "completed"; scratch 0x15 bits 15:0 = 0 |

Images usually carry two type-0xE0 images; all drivers treat them as one concatenated section (section 6), and open RM uses only
the first one's offset for relocation. GH100 and later boot through the FSP instead ([GspRm.md](GspRm.md) section 7.3); FWSEC is then not run by the driver.

### IFR and EFI

The IFR header in the flash (section 6) is skipped by the PROM reader. The EFI image (type 0x03) is the UEFI driver and is not
used.

Open RM's image walk (TU102 code) adds: IFR version 3 directories of version 3 or 4 (the "RFRD" directory at flash status offset +
4096, option ROM offset at directory +8, which must be 4-byte aligned); NPDE revisions 0x10 and 0x11; an image whose NPDE length
does not reach the "last image" byte and whose sub-image length is below the image length is not the last; and the expansion-ROM
offset used for pointers = offset of the first type-0xE0 image - size of the first type-0x00 image (the same relocation as
section 6).

## 9. Memory management

The VBIOS does not define address spaces. It does define the memory configuration the driver must use for reclocking:

- RAM configuration index ("ramcfg") from the strap 0x101000 bits 5:2 through BIT 'M' (strap translation or M0203 groups).
- Per-frequency memory settings (rammap), per-configuration settings (ramcfg), timings, and GDDR5 training data (M0205/M0209).

All layouts and the GK104 training-pattern upload are in [VideoBios.PerfTables.md](VideoBios.PerfTables.md) section 13. The
memory controller registers they feed are in [MemoryAndFifo.md](MemoryAndFifo.md) and the per-generation documents.

## 12. Display

### Display (IED) output table, BIT 'U'

Versions 0x20, 0x21, 0x22. Header: `+1 header length`, `+2 entry length`, `+3 entry count`, `+4 sub-entry length`. Each entry
starts with a u16 pointer to an output entry:

The table header's sub-entry length (+4) is the length of each output entry's header; it must be at least 0x0a.

| Offset | Width | Field |
|---|---|---|
| +0x00 | u16 | type, compared with `hasht` |
| +0x02 | u16 | mask, tested against `hashm`: bits 3:0 OR mask, bits 7:6 link, bits 11:8 heads |
| +0x04 | u8 | flags (display tables specification): bit 1 = driver skip, bit 2 = manual power control; others reserved |
| +0x05 | u8 | number of output configurations |
| +0x06 | u16 | script 0 (InitScript: run once at boot) |
| +0x08 | u16 | script 1 (OffINT1Script: output going off, supervisor 1) |
| +0x0a | u16 | script 2 (OffINT2Script: supervisor 2) (only if the header is at least 0x0c) |

Table version 0x20: OR 0x00c0 into the mask (its outputs match any link).

From NVIDIA's display tables specification (BIT 'U' and 'd' document): the table header is `+0 version` (0x20, 0x21, 0x22 =
versions 2.0 - 2.2), `+1 header size` (5), `+2 entry size` (2), `+3 entry count`, `+4 target size` (the output-entry header size;
the structure it describes is 12 bytes, although the specification's sample header shows 14, so read the field rather than
assume either); a null entry pointer is allowed. The output entry's first 4 bytes (`type` and `mask` above) form a u32 key built from DCB fields
(the same split nouveau uses for `type` and `mask`): bits 3:0 type, 5:4 location, 15:8 external encoder type (only when the location is "on board"), 19:16 output resource mask (DCB
4.1 boards: pad macro mask), bits 25:24 (2.0) or 27:24 (2.1, 2.2) head mask, and from 2.1 bits 23:22 the sublink mask (2.2: pad
links). A key matches a DCB entry when type, location and encoder type are equal, and the key's head, OR and sublink masks each
share a bit with the entry's (for the head: with the head being driven). Nouveau's test `(entry_mask & hashm) == hashm` is the
same during a mode set, where `hashm` has one bit per field, but at POST it passes the DCB entry's whole head and link masks and so
demands every head and link of the entry; follow the specification (any shared bit) there. Flags: "driver skip" asks a driver not to use the entry (the VBIOS may still), and "manual power
control" marks devices (typically external PIOR encoders) that need a running pixel clock while they are talked to over I2C.
Configuration flags (+1 of each 6-byte configuration) are defined for flat panels only: bit 0 = dual link, bit 1 = 24 bpp (LVDS;
0 for TMDS).

Output configurations (6 bytes each, after the output entry header):

| Offset | Width | Field |
|---|---|---|
| +0 | u8 | protocol (as the display engine's OR protocol field; 0xff = any) |
| +1 | u8 | flags: bit 0 = dual link, bit 1 = 24-bit LVDS |
| +2 | u16 | clock-compare list 0 |
| +4 | u16 | clock-compare list 1 |

Matching: find the output entry (scan all IED entries in order) whose type equals `hasht` and whose mask contains `hashm`. Among
its configurations take the first with `protocol == OR protocol` (or 0xff) and `flags == wanted flags` exactly, where the wanted
flags are 0x01 for a dual-link SOR (link mask 3) and 0x02 for an LVDS output driven at 24 bits per pixel (both may be set). The OR
protocol is bits 11:8 of the SOR control register (bits 1:0 or the low bits = head):

| Chips | Requested ("assembly") state | Armed (active) state |
|---|---|---|
| NV50 (G80) | 0x610b70 + 8 x SOR | 0x610b74 + 8 x SOR |
| G94 - GT21x | 0x610794 + 8 x SOR | 0x610798 + 8 x SOR |
| GF119 - GP10x | 0x660200 + 0x20 x SOR | 0x640200 + 0x20 x SOR |
| GV100 and later | 0x680300 + 0x20 x SOR | 0x688300 + 0x20 x SOR |

Values: 0 LVDS, 1 TMDS single link A, 2 TMDS single link B, 5 TMDS dual link, and (G94 and later) 8 DP link A, 9 DP link B.

Clock-compare list: 4-byte entries `{u16 pixel clock in 10 kHz units, u16 script}` in descending clock order; take the first
entry with `kHz / 10 >= entry clock` and run its script (nouveau's test; the display tables specification asks for the first entry
whose clock is strictly below the SOR clock, so the two differ only when the SOR clock equals an entry's clock exactly, where the
specification picks the next, lower entry). The display tables specification fixes the terminator: the last entry
always has clock 0, so a match is always found; a list with no frequency dependence has just that one entry. A null list pointer
or a null script pointer means "run nothing". The clock compared is the SOR clock, which equals the pixel clock except for
dual-link DVI, HDMI deep colour and pixel repetition. (Bound the walk by the image size anyway.)

Script use during a mode set (EVO supervisor interrupts, see [DisplayEvo.md](DisplayEvo.md)):

| Moment | Script | Run with |
|---|---|---|
| After POST, once per output | script 0 | output, OR, link |
| Supervisor 1.0 (output going off) | script 1 | the output being disabled |
| Supervisor 2.0 | script 2 | the output being disabled |
| Supervisor 2.1 | (none: program VPLL(head) to the pixel clock, section 12 "PLLs") | |
| Supervisor 2.2 (output going on) | clock-compare list 0 | the output being enabled, with head |
| Supervisor 3.0 | clock-compare list 1 | same |

### DisplayPort table, BIT 'd'

Versions 0x20, 0x21, 0x30, 0x40, 0x41, 0x42. Header: `+1 header length`, `+2 entry length`, `+3 entry count`. Entries are u16
pointers to output entries.

Display tables specification, versions 4.1 (0x41) and 4.2 (0x42, Pascal and later): header `+4 target size` (19), `+5` number of
level tables (2 or 3 for 4.2), `+6` level entry size (4 for 4.1, 3 for 4.2), `+7` level entries per table (40 for 4.1, 10 for
4.2), `+8 flags`: bit 0 force single-stream, bit 1 force multi-stream, bit 2 MST enabled, bit 3 stream cloning enabled, bit 4
post-cursor-2 disabled (4.1 only). Version 4.2 adds two u16 fields, the regular voltage swing (link rates below HBR3) and the low
voltage swing (HBR3), each bits 7:0 DRVI (driver current), 11:8 DRVZ (driver impedance), 15:12 CMH (common-mode voltage); the
specification still gives the header size as 9, so look for them only when the header length says they are there. Output entry
(19 bytes): `+0` u32 key (as the IED key), `+4` flags (bit 0 SPPLL0, bit 1 SPPLL1, bits 3:2 reserved for more SPPLLs, bit 4 default
colour depth 18 bpp instead of 24), `+5` before link training, `+7` after link training, `+9` link-rate list, `+0x0b` enable
spread, `+0x0d` disable spread, `+0x0f` disable link training (undoes "before link training"), `+0x11` level table index, `+0x12`
reserved ("HBR2 minimum VDT index"). Version 2x/0x30 header: `+4` output-entry header length, `+5` output-entry length, and the output
entry's level count at its +4.

Output entry:

| Field | v0x20 - 0x30 | v0x40 - 0x42 |
|---|---|---|
| type (u16) / mask (u16), matched like the IED table | +0 / +2 (v0x20: mask `\|= 0x00c0`) | +0 / +2 |
| flags | +5 | +4 |
| script 0: before link training | +6 | +5 |
| script 1: after link training | +8 | +7 |
| link-compare list | +0x0a (entry length >= 0x0c) | +9 |
| script 2: enable spread spectrum | +0x0c (length >= 0x0f) | +0x0b |
| script 3: disable spread spectrum | +0x0e (length >= 0x0f) | +0x0d |
| script 4: disable link training (output off) | +0x10 (length >= 0x11) | +0x0f |
| drive-level table selector | | +0x11 (v0x40/0x41 with header >= 0x12; v0x42) |

For versions 0x20 - 0x30 the drive-level entries follow each output entry: at `output + output header length (table +4) + i x
level length (table +5)`, `i` below the level count at output +4.

Flags: bit 0 = use SPPLL0, bit 1 = use SPPLL1 (the GENERIC_CONDITION opcodes test these). DP table version 0x40 or later: table
header byte +8 bit 2 = the board supports DP multi-stream (MST).

Link-compare list (entries in descending rate order): version below 0x30: entries `{u16 link rate in 10 kHz units (compare with
bw code x 2700), u16 script}`; version 0x30 and later: `{u8 bw code (0x06, 0x0a, 0x14, 0x1e), u16 script}`. Skip entries while
the configured link rate is below the entry's rate; run the script of the first entry whose rate is at or below the configured
rate, after choosing the link configuration and before programming the source for training. The display tables specification
shows the list as one 3-byte entry per supported link rate, highest first, ending with 1.62 Gb/s (0x06): three entries on Kepler
and Maxwell, four (adding 8.1 Gb/s) from GP100. There is no rate-0 terminator. The walk still ends because every configured rate is
at least 1.62 Gb/s; bound it by the number of DP link rates (4) and the image size.

Order of the DP scripts around link training (each run with the output, `or` = SOR index, `link` = link mask, no head):

1. Before training starts: script 2 (enable spread spectrum) if the sink's DPCD MAX_DOWNSPREAD bit (DPCD 0x003 bit 0) is set,
   else script 3 (disable spread). Then, before GA100, script 0 (before link training).
2. For each link configuration tried: on GA100 and later, script 0 is not run as a script but treated as a second link-compare
   list in the version-0x30 format (`{u8 bw, u16 script}`), walked the same way and its script run; then the normal link-compare
   list above.
3. After training: script 1.
4. When the output is turned off: script 4.

Before GF119 (chipset below 0xd0) the source cannot send training pattern 3, and before GM200 (chipset below 0x110) not pattern 4:
clear the sink's TPS3 / TPS4 capability bits before choosing patterns.

Drive levels (pre-emphasis, voltage swing): version 0x40 and later: the level table starts at `table + header length + entry
length x entry count`; table header byte +6 = level entry length, +5 x +7 = count (multi-table). Fields of a level entry:

| Version | Fields |
|---|---|
| 0x20, 0x21 | +0 voltage swing, +1 pre-emphasis (search key), +2 drive current, +3 pre-emphasis setting, +4 TX power-up (follows the output entry's header) |
| 0x30, 0x40, 0x41 | +0 post-cursor, +1 drive current, +2 pre-emphasis, +3 TX power-up |
| 0x42 | +0 drive current, +1 pre-emphasis, +2 TX power-up |

The display tables specification prints one default level table per version. Version 4.1 (index order post-cursor-2, swing,
pre-emphasis; the 10 (swing, pre-emphasis) pairs repeat for post-cursor-2 levels 0 - 3 with post-cursor value 0): drive current /
pre-emphasis / TX power-up = 0x11/0x00/2, 0x15/0x04/2, 0x1a/0x08/4, 0x22/0x11/4, 0x1a/0x00/4, 0x20/0x06/4, 0x27/0x0d/4,
0x22/0x00/4, 0x2b/0x11/4, 0x33/0x00/4 for (vs, pe) = (0,0), (0,1), (0,2), (0,3), (1,0), (1,1), (1,2), (2,0), (2,1), (3,0). Version
4.2 uses the same ten triples without the post-cursor byte. Boards may carry other values; use the table in the image.

Index (version 0x30 and later): `pc x 10 + vsoff[vs] + pe` with `vsoff = {0, 4, 7, 9}` (only the 10 legal (vs, pe) pairs with
vs + pe <= 3) and `pc` the post-cursor-2 level, plus `selector x 40` when the version is 0x40/0x41 and the DP table header byte +4
(the output-entry header length) is 0x12 or more, or `selector x 10` for version 0x42; `selector` is the output entry's byte
+0x11. Version 2x: search the level entries from index 0 for the first with +0 = vs and +1 = pe.

The sink's requested levels (per lane) are clamped first: post-cursor-2 at most 3 (reporting "max post-cursor reached" when it
is 3); if pre-emphasis is 3 or more, pre-emphasis = 3 and voltage swing = 0, both reported as maximum; else if
`vs >= 3 - pe`, vs = 3 - pe, reported as maximum swing. The clamped values are written back to the sink's lane-set registers.
The drive current, pre-emphasis and TX power-up values go to the SOR's lane registers ([DisplayEvo.md](DisplayEvo.md)).

### DAC load detection

BIT 'i' +13: u16 pointer to a table (0 = none): `+0 version` (0x00 or 0x10; others unsupported), `+1 header length`; after the
header, u32 DAC test value and u32 TV-DAC test value. BIT 'A' +0: u16 pointer to a load-value table that must be version 0x10 with
header length 4, entry length 4 and exactly 2 entries; on VBIOS major 0x60 and later the first entry's u32 AND 0x3ff replaces the
DAC test value from 'i' (the second entry is not used). Used by the NV04-style DAC load detection ([NV30NV40.md](NV30NV40.md)).

### PLL limits table

Location: BIT 'C' (v1: u16 at +8; v2: u32 at +0); or, on BMP 5.24 and later, the u16 at BMP +142. Header: `+0 version`, `+1 header
length`, `+2 entry length`, `+3 entry count`. For the BMP pointer the reference reads only the version byte and assumes header
length 1, one entry of 0x18 bytes. envytools' table printer reads versions 0x10 and 0x11 the same way (header 1, one 0x18-byte
record).

Finding the entry for a PLL:

- Version 0x30 and later: entries (after the header) carry `+0 type` and, below version 0x50, `+3 u32 register`. Look up by
  type, or by register. Version 0x50 entries have no register: the PLL is identified by type only.
- Version 0x20, 0x21: entries begin with a u32 register at +0; find the entry whose register equals the PLL's register from the
  fixed map below; if none matches, use the first entry (it is the default).
- Version 0x10, 0x11: a single set of limits starts at table + 1 (right after the version byte) and applies to every PLL.
- No table: the fixed map gives the register; limits come from the fall-back below.

Fixed type -> register maps (versions below 0x30):

| Chips | Map |
|---|---|
| NV04 - NV3x | core 0x680500, memory 0x680504, VPLL0 0x680508, VPLL1 0x680520 |
| NV40 family | core 0x004000, memory 0x004020, VPLL0 0x680508, VPLL1 0x680520 |
| NV50 | core 0x4028, shader 0x4020, 0x03 -> 0x4000, memory 0x4008, 0x40 -> 0xe810, 0x41 -> 0xe818, 0x42 -> 0xe824, VPLL0 0x614100, VPLL1 0x614900 |
| G84 - G98, MCP77/79 (0x84 - 0xa0, 0xaa, 0xac) | core 0x4028, shader 0x4020, memory 0x4008, video decoder 0x4030, 0x41 -> 0xe818, VPLL0 0x614100, VPLL1 0x614900 |

Types: 0x01 core, 0x02 shader, 0x03 NVIO PLL (register 0x4000), 0x04 memory, 0x05 video decoder, 0x40 ZPLL (0xe810), 0x41 RPLL1
(0xe818), 0x42 RPLL2 (0xe824 on G80 and GT200, 0xe840 on G94 - G98; envytools `pnvio.xml`), 0x80 - 0x83 VPLL0 - VPLL3. The names of 0x03 and 0x40 -
0x42 come from envytools (`rnndb/io/pnvio.xml`, `rnndb/pm/g80_pclock.xml`), which names the registers nouveau's map assigns to them;
nouveau calls them PLL_UNK03 and PLL_UNK40 - 42. The devinit specification adds that PLL IDs from 0x80 come in groups of 16 sharing
one set of limits.

Limits by version (offsets from the entry, or from the pointed-to block; frequencies in kHz after the stated scaling):

| Version | Offset | Field |
|---|---|---|
| 0x10, 0x11 | +0, +4, +8, +12 | u32 VCO1 min, VCO1 max, VCO2 min, VCO2 max (kHz) |
| | +16, +20 | u32 VCO1 minimum input, VCO2 minimum input (maximum inputs unlimited) |
| | fixed | max P 7 (usable 6); N1 1 - 255 (min 5 on NV36); M1 1 - 13; N2 4 - 0x28 (0x1f on NV30 and NV35); M2 1 - 4 |
| 0x20, 0x21 | +4, +6, +8, +10 | u16 x 1000: VCO1 min, VCO1 max, VCO2 min, VCO2 max |
| | +12, +14, +16, +18 | u16 x 1000: VCO1 input min, VCO2 input min, VCO1 input max, VCO2 input max |
| | +20 .. +27 | u8: N1 min, N1 max, M1 min, M1 max, N2 min, N2 max, M2 min, M2 max |
| | +29 | max P (usable maximum 6 when the VBIOS chip byte is below 0x60) |
| | +30 | P bias |
| | +31 | u32 reference clock (kHz), only if the entry is longer than 0x22 bytes |
| 0x30 | +1 | u16 pointer to a block with the 0x20 fields at: +0 .. +14 (the eight u16 x 1000 values), +16 .. +23 (N/M bytes), +25 max P, +27 P bias, +28 u32 reference clock |
| 0x40 | +9 | u16 reference clock x 1000 |
| | +1 | u16 pointer to a block: +0/+2 VCO min/max, +4/+6 input min/max (u16 x 1000), +8/+9 M min/max, +10/+11 N min/max, +12/+13 P min/max |
| 0x50 | +1 | u16 reference clock x 1000 (+3: an alternate reference clock, unused) |
| | +5/+7 | VCO min/max (u16 x 1000) |
| | +9/+11 | input min/max (u16 x 1000) |
| | +13/+14, +15/+16, +17/+18 | M min/max, N min/max, P min/max |

envytools (`nvbios/nvbios.c`) reads the version 0x20/0x21 input-frequency words in a different order: +12/+14 as VCO1 input
minimum/maximum and +16/+18 as VCO2 input minimum/maximum (nouveau: +12 VCO1 min, +14 VCO2 min, +16 VCO1 max, +18 VCO2 max), and
it also names +28 "minimum log2 P" (+24 in the version 0x30 block, with +26 unnamed). No NVIDIA document gives this layout (the
devinit specification points to an unpublished "Core 6 Design Specification" for the PLL table); mainline follows its own
order, and the disagreement is listed under Open gaps.

Fix-ups after parsing:

- Reference clock 0 means the crystal frequency (from the straps; see the per-generation documents). envytools decodes it from
  0x101000 bits 22 and 6: neither set 13.5 MHz, bit 6 only 14.318 MHz, bit 22 only 27 MHz, both 25 MHz. Version 0x40 entries
  also carry an alternate reference clock at +7 (envytools) next to the reference clock at +9.
- C51 (VBIOS chip byte 0x51) VPLLs: if `SEL_CLK` 0x680524 has bit 5 (0x20, for VPLL0 0x680508) or bit 7 (0x80, for VPLL1
  0x680520) set, the reference clock is 200 MHz when CR27 is below 0xa3, else 25 MHz.
- If VCO1 max is still 0 (no table, or an empty one as on some NV18 boards): VCO1 range from BMP +67 (max) / +71 (min), or
  128 - 256 MHz when the BMP version is below 5.06; input range unlimited; N 1 - 255; M min 1; with a 13.5 MHz crystal M max 13
  and M min 7 on chips below NV11; with other crystals M max 14 and M min 8 on chips below NV11; max P 4 on chips below NV17 and
  on NV1A and NV20, else 5.

### PLL algorithms

Choosing the NV04-style algorithm: use the single-stage search when the limits have no VCO2 (VCO2 max 0) or the PLL being
programmed has only one stage (then report N2 = M2 = 1); otherwise use the two-stage search. GT215 and later use the third
algorithm for every PLL they program. A result of 0 (no acceptable values) is a failure. "Chip" in the conditions below is the
VBIOS chip byte (BIT 'i' +2 or BMP +12), not `PMC_BOOT_0`.

**Single-stage (NV04 style).** Inputs: target `f` (kHz), reference `ref`, limits (VCO1, input range, M, N, P min to usable max).

1. On boards with BIOS major version below 0x60, lower M max by the target: chips below NV17 and NV1A/NV20: 6 above 250 MHz, 2
   above 340 MHz; other chips below NV40: 6 above 150 MHz, 4 above 200 MHz, 2 above 340 MHz.
2. If `f << maxP` is below VCO min, set VCO min = `f x maxP` and VCO max = twice that (as the reference does; note it multiplies
   by maxP, not 2^maxP). If `f + f / 200` exceeds VCO max, raise VCO max to it.
3. For P from P min to max: `clkP = f << P`; skip while `clkP` < VCO min; stop when above VCO max. For M from M min to max: stop
   if `ref / M` is below the input minimum; skip if above the maximum; `N = (clkP x M + ref / 2) / ref`; skip if below N min,
   next P if above N max; `calc = ((N x ref + P'/2) / P' + M/2) / M` with `P' = 2^P`; keep the smallest `|calc - f|`; return at
   once on an exact match.

**Two-stage (NV04 - NV4x "double").** `vco2 = (VCO2 max - VCO2 max / 200) / 2`; start with `log2P = 0` and increase it while
`log2P < usable max P` and `f <= vco2 >> log2P`. `clkP = f << log2P`. If `f + f / 200` exceeds VCO2 max, raise VCO2 max to it.
"Fixed gain" when M2 min == M2 max and N2 min == N2 max (second stage bypassed). Search:

1. M1 from min to max: stop if `ref / M1` is below the VCO1 input minimum; skip if above the maximum.
2. N1 from min to max: `vco1 = ref x N1 / M1`; skip below VCO1 min; next M1 above VCO1 max.
3. M2 from min to max: next N1 if `vco1 / M2` is below the VCO2 input minimum; skip above the maximum.
4. `N2 = (clkP x M2 + vco1 / 2) / vco1`; skip below N2 min, next N1 above N2 max.
5. Unless fixed gain: on chips below 0x60 skip unless `4 <= N2 / M2 <= 10` (integer division); `vco2 = vco1 x N2 / M2`; next N1
   below VCO2 min; skip above VCO2 max. With fixed gain, `vco2 = vco1`.
6. Output = `vco2 >> log2P`; keep the least error; return at once on an exact match.

**GT215 and later.** `P = VCO max / f`, clamped to [P min, P max] (P is a plain divider here). `lM = max((ref + input max) /
input max, M min)`, `hM = min((ref + input min) / input min, M max)`, `lM = min(lM, hM)`. For M from lM to hM: `t = f x P x M`;
`N = t / ref`, `rem = t % ref`.

- Integer PLLs: round N up if `rem >= ref / 2`. Skip if N below N min, stop if above N max. Error = `|f - ref x N / M / P|`;
  keep the best.
- Fractional PLLs (with SDM): if `rem < ref / 2`, decrement N; `rem = t - N x ref`; check N's range as above; then
  `fN = (((rem << 13) + ref / 2) / ref - 4096) & 0xffff` and return with the first M that passes (no search for the best M).
  The output is then `ref x (N + (fN + 4096) / 8192) / M / P` (fN is a signed fraction of the reference in units of 1/8192).

### Programming the PLLs (devinit pll_set)

| Chips | PLL | Writes |
|---|---|---|
| NV04 - NV4x | single-stage | NV04 `setPLL_single`: register = M bits 7:0, N bits 15:8, P bits 18:16 (see [NV30NV40.md](NV30NV40.md)) |
| NV04 - NV4x | two-stage, "high" registers (0x680500 ...) | 0x680580 single-stage select bits, 0xc040 power masks, 0x001584 power control; full sequence in [NV30NV40.md](NV30NV40.md) |
| NV40 family | two-stage "low" registers (0x4000, 0x4020) | 0x4020 / 0x4038 / 0x4600 sequence ([NV30NV40.md](NV30NV40.md)) |
| NV50 - G98 | VPLL (0x614100 / 0x614900) | `R[reg] = 0x10000611`; `R[reg+4] = (R & ~0x00ff00ff) \| M1 << 16 \| N1`; `R[reg+8] = (R & ~0x7fff00ff) \| P << 28 \| M2 << 16 \| N2` |
| NV50 - G98 | memory (0x4008) | `R[reg] = (R & ~0x01ff0000) \| P << 22 \| bias << 19 \| P << 16`; `R[reg+4] = N1 << 8 \| M1` |
| NV50 - G98 | others | `R[reg] = (R & ~0x00070000) \| P << 16`; `R[reg+4] = N << 8 \| M` |
| GT215 - GT21x | VPLL | `R[reg] = 0x50000610`; `R[reg+4] = (R & ~0x003fffff) \| P << 16 \| M << 8 \| N`; `R[reg+8] = fN` |
| GF100 - GP10x | VPLL | `R[reg+0x0c] \|= 0x100`; `R[reg+4] = P << 16 \| N << 8 \| M`; `R[reg+0x10] = fN << 16` |
| GV100 | VPLL head h | `R[0x00ef10 + 0x40 h] = fN << 16`; `R[0x00ef04 + 0x40 h] = P << 16 \| N << 8 \| M` |
| TU102 | VPLL head h | as GV100, then `R[0x00ef0c + 0x40 h] = 0x900`; `R[0x00ef00 + 0x40 h] = 0x02000014` |
| GA100 and later | VPLL head h | `R[0x00ef00 + 0x40 h] = 0x02080004`; `R[0x00ef18 + 0x40 h] = N << 16 \| fN`; `R[0x00ef04 + 0x40 h] = P << 16 \| M`; `R[0x00e9c0 + 4 h] = 1` |

The NV50 "type" argument used by RAM_RESTRICT_PLL is a PLL limits type; the other script opcodes give a register address, which
the driver looks up in the PLL limits table (entry with that register) to get the limits.

### Legacy flat-panel tables (NV04 - NV4x)

**Flat-panel strap.** BMP below 5 with ROM byte 0x48 bit 2 set: write CR57 = 0x0f, strap = CR58 & 0xf. Otherwise: GM10x+ 0x001800
bits 3:0; NV50 - Kepler `(0x101000 >> 24) & 0xf`; earlier `(0x101000 >> 16) & 0xf`.

**Flat-panel mode table** (BMP +105 or BIT 'D' +2), with the strap translation table (BMP +107) mapping strap -> record index:

| Version | Record length | Record offset adjustment | Header |
|---|---|---|---|
| 0x05 | 42 | -1 | none |
| 0x10 | 44 | 0 | none |
| 0x20 | +2 | -7 | +1 header length, +2 record length, +3 entry count, +4 minimum digital front porch |

Mode record (offsets from the record start plus the adjustment): `+7 u16` pixel clock in 10 kHz; `+11` hdisplay; `+17` hsync
start; `+19` hsync end; `+21` htotal; `+25` vdisplay; `+31` vsync start; `+33` vsync end; `+35` vtotal (all u16, stored minus 1:
add 1); `+37` flags: bit 4 = hsync positive, bit 0 = vsync positive.

**LVDS table** (BIT 'L' +0; on BMP images the "LVDS manufacturer table" at BMP +117, with its strap translation table at +119).
Header by version (byte +0):

| Version | Chips | Header length | Record length |
|---|---|---|---|
| 0x0a | before NV40 | 2 | byte +1 |
| 0x30 | NV4x | byte +1 (at least 0x1f) | byte +2 |
| 0x40 | G80/G9x | byte +1 (at least 7) | byte +2 |

Record index: version 0x0a: `xlat[fp_strap]` from the translation table; versions 0x30/0x40: the flat-panel strap itself. The
record is at `table + header length + index x record length`.

Version 0x0a record: byte +0 configuration: bit 0 power off before reset, bit 1 reset after a pixel-clock change, bit 2 dual link,
bit 3 "link C increment" (use the next script for an output on OR C), bit 4 24-bit panel; bytes +1 .. +6 are script-table indexes
(INIT_SUB numbers) for the operations init (1), reset (2), backlight on (3), backlight off (4), panel on (5), panel off (6) — the
byte at `record + operation` (plus 1 when link C increment applies and the output uses OR C); u16 at +7 = delay in ms after panel
off. For panels with EDID (no straps) the index is recomputed from the pixel clock: NV17 - NV24: `(BMP +95 bit 0 ? 2 : 0)` plus 1
at or above the dual-link transition clock; NV25 - NV28: 0 (the real VBIOS matches a "pidt" panel-id table, not handled); NV31,
NV34: 0, 2 at or above the dual-link clock, 3 at or above 140 MHz.

Versions 0x30/0x40: the header carries the panel data:

| Offset | Field |
|---|---|
| +4 | "strapless 24-bit" mask: bit 0 OR-A single link, bit 1 OR-A dual link, bit 2 OR-C (OR mask 4) single, bit 3 OR-C dual |
| +5 | u16 dual-link transition clock (10 kHz units) |
| +7 / +9 | u16 panel-on / backlight-on script for output set 0 / 1 (set 1 = OR mask 4) |
| +11 / +13 | u16 panel-off / backlight-off script for output set 0 / 1 |
| +15 + 8 s + 4 d + 2 b | u16 reset clock-compare table for output set `s`, dual link `d`, 24-bit `b` |

Record byte +0: bit 0 dual link, bit 1 24-bit (straps case). Both "power off before reset" and "reset after pixel-clock change"
are assumed true. With EDID the dual-link flag is `pixel clock >= transition clock` (all chips except NV25 - NV28), and the 24-bit
flag comes from the strapless mask bit for the output set and link mode.

Running an LVDS operation: skip it if it was the last one run on the same head; run "init" once first (versions below 0x30 only);
before "panel on" run "reset" if configured; before "reset" run "panel off" if configured. The reset script comes from the
clock-compare table for the mode's pixel clock. Select the head through CR44 (0 or 3), run the script, then re-bind the panel to
the head. Preserve bits 0x50000 of SEL_CLK (0x680524) across the script, and write NV_PBUS_POWERCTRL_2 (0x001588) = 0 afterwards
(some scripts set it and break the video overlay).

**TMDS table** (BIT 'T' +0 u16, table version byte 0x11; on BMP images the two clock-compare tables are BMP +89 and +91):

| Offset | Width | Field |
|---|---|---|
| +0 | u8 | version (0x11; others unsupported) |
| +7, +9 | u16 | two script pointers, expected to be empty (first byte 0x71 DONE); nouveau only warns when they are not and never runs them. No available source names them (the BIT specification only names the token "TMDS table pointers"). |
| +11 | u16 | clock-compare table for output 0 |
| +13 | u16 | clock-compare table for output 1 |

Use: for an output with `ffs(OR mask) == 1` take the output 0 table, for 2 or 3 the output 1 table. Off-chip TMDS transmitters
use these scripts only on chips below NV17 and on NV1A and NV20; on other chips only on-chip TMDS does. Walk the clock-compare
table (records of 3 bytes `{u16 clock in 10 kHz, u8 script-table index}` before BIT, 4 bytes `{u16 clock, u16 script pointer}`
with BIT; first record with `pixel kHz >= clock x 10`; a clock of 0 ends the table and always matches) and run that script with
the output and head (selected through CR44), then bind the flat-panel output to the head as dual link when the pixel clock is
165 MHz or more. Preserve bits 0x50000 (the PLL-to-head binding) of SEL_CLK (0x680524) across the script.

TMDS 2.0 tables (NV50+) are not parsed by nouveau (the IED table replaces them). envytools (`nvbios/T.c`) knows their header
only: version 0x11 or 0x20, `+1 header length`, `+2 entry length`, `+3 entry count`, entries at `table + header length`; it dumps
the entries as bytes.

### No DCB (or an unusable one)

Only BMP images (no BIT) get made-up outputs; a BIT image without a usable DCB is an error. Let `all` = heads 0 and 1 (mask 3) on
two-head chips, else mask 1:

1. A CRT (analog) on OR B (mask 2), head mask 1, I2C index = the BMP CRT index (BMP +54).
2. If a TV encoder answers on the BMP TV I2C index (BMP +55; probe the known external TV encoders on that bus,
   [NV30NV40.md](NV30NV40.md)): a TV output on OR A (mask 1), heads `all`, I2C = TV index.
3. Else, if the BMP has a TMDS script table (BMP +89 or +91 non-zero): a TMDS output on OR B, heads `all`, I2C = the panel index
   (BMP +56).

Made-up non-analog outputs are marked off-chip (location 1). Apple iMac G4 (device-tree machine "PowerMac4,5", NV17/NV18): instead
of the above, a TMDS output (OR B, I2C 0, heads `all`) and a CRT (OR C, I2C 1, heads `all`); its TV-DAC GPIO line also comes from a
built-in quirk value (active high), not from the DCB: PCI 10de:0189 with subsystem 10de:0010 uses GPIO line 4 for TV-DAC 0
whenever neither the GPIO table nor the DCB 2.2 fixed entry names one.

## 13. Video and other engines

The VBIOS does not configure video engines. The devinit code reads engine-disable fuses so that a driver does not touch missing
units:

| Chips | Register | Bits |
|---|---|---|
| NV50 | 0x001540 | bit 30 clear = MPEG decoder absent |
| G84 - G9x | 0x001540, 0x00154c | 0x001540 bit 30 clear = MPEG, VP, BSP and cipher absent. 0x00154c (bits are "present" flags, clear = absent): bit 2 display, bit 5 BSP, bit 6 cipher |
| G98, MCP7x | same | 0x001540 bit 30 clear = MSPDEC, MSVLD, MSPPP absent. 0x00154c clear: bit 2 display, bit 5 MSVLD, bit 6 SEC |
| GT215 - GT21x | same | 0x001540 bit 30 clear = MSPDEC, MSPPP absent. 0x00154c clear: bit 2 display, bit 5 MSVLD, bit 9 copy engine |
| MCP89 | same | as GT215, plus 0x00154c bit 6 clear = VIC absent |
| GF100 - GK2xx | 0x022500 | set = disabled: bit 0 display; bit 1 MSPDEC and MSPPP; bit 2 MSVLD; bit 3 MSENC; bit 8 copy engine 0; bit 9 copy engine 1 |
| GM107 - Turing | 0x021c00, 0x021c04 | set = disabled: 0x021c00 bit 0 copy engine 0, bit 2 copy engine 2; 0x021c04 bit 0 display |
| GA100 and later | 0x820c04 | set = disabled: bit 0 display |

When GSP-RM owns the GPU (Turing and later with GSP firmware), only the display bit is acted on.

## 14. Interrupts

The VBIOS itself raises no interrupts. The tables it carries configure two interrupt sources:

- Hot-plug: the connector table's hot-plug select names a GPIO function; its line's "went high / went low" bits in the GPIO
  interrupt registers (section 6) signal plug and unplug. Acknowledge by writing the status bits back; enable per line and
  direction.
- Thermal alarms (G84 and later): thresholds from the thermal table are programmed into the thermal block, which interrupts on
  crossing ([VideoBios.PerfTables.md](VideoBios.PerfTables.md) section 5).

GPIO functions 0x10, 0x4c and 0x79 asserted mean the board lacks auxiliary power; drivers check them at start and warn.

## 15. Power, clocks, thermal, reset

Performance levels, voltage control (GPIO VID and PWM regulators, registers 0x020340/0x020344), the speedo fuse, voltage maps,
temperature calibration, fan control, power capping and current sensing are described in
[VideoBios.PerfTables.md](VideoBios.PerfTables.md). The PLL limits and programming are in section 12 above.

Suspend: any suspend other than power-off loses the devinit state; the board must be re-posted on resume (NV04 - GV100) or the
GPU firmware waited for again (TU102+).

## 16. Quirks and workarounds

| Condition | Workaround |
|---|---|
| NV4x IGP (NV40 family, chipset 0x4c and later) | No PROM window; use PRAMIN/ACPI/platform. |
| BMP below 5 | The word at ROM 0x36 is not a DCB pointer: ignore it. |
| NV51 VPLL | Reference clock from SEL_CLK and CR27 (section 12). |
| PCI 10de:040d, subsystem 1028:019b (Dell) | Drop the DCB entry 0x02026312 / 0x00000020. |
| PCI 10de:0201, subsystem 1462:8851 (MSI) | Entry 0xf2005014 / 0xffffffff is a TMDS output on I2C 1, head 1, OR B. |
| PCI 10de:0ca3, subsystem 1682:3003 (XFX) | Replace the DCB outputs with: 02001300/00000028, 01010312/00020030, 01010310/00000028, 02022362/00020010, end of list. |
| PCI 10de:0615, subsystem 1682:2605 (XFX) | Replace with: 02002300/00000028, 01010312/00020030, 04020310/00000028, 02021322/00020010, end of list. |
| PCI 10de:0421, subsystem 3842:c793 (eVGA) | Swap 02000300 and 02011300; 04011310 -> 04000310; 02011312 -> 02000312. |
| PCI 10de:0392, subsystem 107d:20a2 | Do not fake connectors for missing connector-table entries. |
| Apple MacBookPro10,1 | Reset all GPIOs at start (DCB defaults are wrong otherwise). |
| iMac G4: PCI 10de:0189, subsystem 10de:0010 (NV18) | TV-DAC 0 GPIO = line 4, active high (not in the DCB). |
| iMac G4 machine "PowerMac4,5" without a DCB | Made-up outputs: TMDS on OR B (I2C 0) and CRT on OR C (I2C 1) (section 12, "No DCB"). |
| PCI 10de:01f0 subsystem 1462:5710; 10de:0322 subsystems 19da:1035 and 19da:2035 | TV load-detection pin mask 0xc instead of the VBIOS-derived one (used by the NV04-style TV encoder code, [NV30NV40.md](NV30NV40.md)). |
| On-chip TV output in the DCB | Ignore its I2C index (set to 0xf). |
| NV11 | VGA owner read from CR28/CR33 of both heads; CR1F of both heads read before every CR44 write, CR2E written twice after it (section 7). |
| NV50+ INIT_IO port 0x3c3 value 1 | Fixed display reset sequence before the write ([VideoBios.InitOpcodes.md](VideoBios.InitOpcodes.md) 0x69). |
| GT215, GT216, GT218 (chipsets 0xa3, 0xa5, 0xa8) partitioned ranges | Skip script accesses to absent memory partitions (InitOpcodes section 1). |
| BIOS major 0x70 and later | Read the RAM strap once and cache it; re-reading upsets the memory controller. |
| Some VBIOS do not set 0x02240c bit 1 | Fall back to the CR00/CR1A test (section 7). |
| Voltage table VID mask with no matching GPIO (e.g. NVS 295) | Drop those VID bits. |
| PWM voltage table without the PWM GPIO | Fall back to GPIO mode. |
| MXM boards (DCB 4.0/4.1) | Sanitise the DCB with the SIS (section 6, MXM). |
| ACPI `_ROM` that rejects reads over 4 KiB | Use the slow (4 KiB) variant. |
| Some ACPI `_DSM` MXM implementations | Pass the exact MXM revision, not 0 ("highest"). |
| Nouveau deviations from the NVIDIA specifications | INIT_MACRO ignores the macro index table; INIT_CONDITION_TIME timing; I2C_CONDITION address; IED script 0 link; DCB type mask; vpstate base clock index; the XPIO parser never returns a table (sections 6, 7, 12 and the companions). |

## 17. Kernel-to-user interface

The Linux driver exposes the shadowed image read-only through debugfs (`vbios.rom`), accepts a module option `NvBios` naming a
shadow source ("PRAMIN", "PROM", "ACPI", "PCIROM", "PLATFORM", "OpenFirmware") or a firmware file to load instead, `NvForcePost`
to force a POST, `NvFanPWM` to forbid PWM fan control, and `NvMXMDCB` to turn off MXM DCB sanitising. Thermal thresholds, fan
mode and duty, voltage, and power (cap from the power budget table, input from the current sensors) are reported through hwmon
(temperatures in millidegrees, voltage in millivolts, power in microwatts). For our design, the VBIOS should be parsed once in
the kernel driver into a validated, bounds-checked structure, and only derived values (connectors, limits) exposed.

## 18. Implementation checklist

1. **Image reader**: bounds-checked little-endian accessors over an owned copy; image-chain parser (PCIR, NPDE, 512-byte units,
   type 0x70 last); the relocation rule. Host-test with real dumps plus truncated and bit-flipped variants.
2. **Shadowing**: PROM (with the config-mirror enable bit and IFR on Turing+), PRAMIN (NV50+), PCI ROM BAR, ACPI `_ROM`; the scoring
   rules. Test on QEMU with a VBIOS file passed as the PCI ROM, then on hardware.
3. **Directories**: BMP (checksum, version-dependent length) and BIT (token walk with length checks); version string.
4. **DCB**: header versions, output entries, connector, CCB, GPIO, extdev tables; the quirk list. Print a decoded dump and compare it
   with the board's real outputs.
5. **GPIO and I2C**: drive/sense per generation; GPIO reset; bit-bang I2C per CCB type; read the monitor EDID on each DCB output.
6. **Init interpreter**: every opcode of the companion file, with the execute flags and address modifiers; a parse-only walk over
   every script of the dump must end at DONE with no unknown opcode. Then run the boot scripts on an un-posted secondary GPU (or
   after a suspend) and compare register state with the x86 ROM's.
7. **PLL limits and algorithms**: compare the computed M/N/P with what the x86 ROM programmed for the same clock.
8. **Display tables**: IED and DP tables; run their scripts from the supervisor handlers; DP drive levels.
9. **Perf/thermal/fan/voltage** (companion): read-only reporting first, then fan control, then reclocking.
10. **GM20x - GV100 PMU devinit**, then **Turing+ GFW wait and FWSEC FRTS** (with [GspRm.md](GspRm.md)).

## 19. Open gaps

Each entry says what is unknown, where it was looked for, and what would settle it. Sources searched for every entry: Linux
nouveau and nova-core, NVIDIA's `nvidia-open-gpu-doc` (BIT, DCB 4.x, devinit, display tables, memory clock and tweak, virtual
P-state documents), NVIDIA's open kernel driver (open RM), envytools (`rnndb`, `docs`, `nvbios`), xf86-video-nouveau and
xf86-video-nv.

Each entry is tagged with its class: **[hardware test]** (a source documents the expected behaviour; only a run on hardware or a
real VBIOS dump can confirm it; also listed under "Needs a hardware test"), **[no public source]** (nothing public answers it),
**[not needed by a driver]** (a driver works without it; the reason is given), **[other document]** (covered by the named
sibling document).

- **PRAMIN fall-back** [hardware test]. When the VGA window register (0x619f04 / 0x625f04) is enabled but holds address 0,
  nouveau reads the image at `(0x001700 << 16) + 0xf0000`. Only nouveau has this; envytools names the register ROM_WINDOW and
  open RM names 0x625f04 the VGA workspace base, but neither says what address 0 means, and open RM never reads the ROM from VRAM.
  A wrong guess only costs a failed score (section 6). Settle it by dumping, on an NV50 or later board whose 0x619f04 address
  field is 0 after POST, 64 KiB at that address through PRAMIN and checking for 0xAA55 and a valid PCIR.
- **DCB above 4.1, CCB above 4.1** [no public source]. The DCB specification ends at 4.1, open RM's NVSwitch ROM code knows only
  0x41, nouveau rejects 0x42 and later. A driver that meets a higher version must treat the DCB as unusable. Reading the DCB
  version byte (ROM 0x36 -> DCB +0) in VBIOS dumps of Ada, Hopper and Blackwell boards would show whether one exists.
- **CCB without a 3.0 header** [hardware test] (DCB below 3.0): nouveau uses bus index 2 as both defaults; the DCB 1.x/2.x
  specifications are not published. Settle it on an NV1x - NV3x board by checking which bus carries the TV encoder or external
  TMDS transmitter that the scripts address with index 0x80/0x81.
- **INIT_FUNCTION routines (0x35)** [no public source]. The devinit specification says only that the opcode calls VBIOS routine
  `n` through the function table (init table +0x0c); the routines are x86 code in the PC-AT image and are not documented. A driver
  must stop the script at this opcode.
- **0x3c3 sequence** [hardware test] (InitOpcodes 0x69): nouveau's extra display reset around a VGA-enable write on NV50 and
  later has no source explaining it; the devinit specification defines INIT_IO without it.
- **Display-method opcode flags** [not needed by a driver] (0x1e, 0x2e, 0x95): the bit positions of the head/DAC/SOR/PIOR flags
  in the method offset are not given (only "top nibble"). The devinit specification says these opcodes are never included in
  scripts the driver sees, so a driver never has to execute them.
- **Boot-script data buffer source** [no public source]: the devinit specification leaves the name of the BIT-referenced table
  that pre-fills the boot scripts' data buffer open ("TBD"). Only the VBIOS and the PMU/GPU firmware run boot scripts with a data
  buffer; on the chips where a driver runs the boot scripts itself (before GM20x) no image examined uses the data-buffer opcodes.
- **INIT_NV_REG_ARRAY_REITERATE (0xaf)** [not needed by a driver]: the specification gives an `{addr, data}` array with
  `reiterate` and `count` but not how addresses and data are split across passes. Its own audit lists only the PMU devinit engine
  as implementing it, so it belongs to the boot scripts the PMU or the GPU firmware runs (GM20x and later), not to scripts a driver
  interprets; a driver that meets it stops the script.
- **TMDS table +7/+9 scripts and TMDS 2.0 entries** [not needed by a driver]: no source names the two script pointers at +7/+9,
  and nouveau never runs them (it only checks that they are empty); TMDS 2.0 tables are on NV50 and later, where the IED table
  (section 12) replaces them. envytools dumps their entries as raw bytes.
- **NV25 - NV28 "pidt" panel-id table** [no public source]: named only in a nouveau comment; no tool parses it. Without it the
  LVDS script index for EDID panels on these chips is 0 (section 12), which is what mainline does.
- **Two FWSEC (type 0xE0) images** [not needed by a driver]: nova notes that it is not clear why the ROM has two; every driver,
  open RM included, treats them as one concatenated section and finds what it needs through the 'p' table.
- **PLL limits version 0x20/0x21 field order** [hardware test]: nouveau and envytools read the input-frequency words at +12 - +18
  in different orders, and envytools names +28 as "minimum log2 P" (section 12). No NVIDIA document gives the table (the devinit
  specification refers to an unpublished "Core 6 Design Specification"). Settle it by checking, on an NV3x/NV4x board, which
  reading gives input ranges that contain the reference clock divided by the M values the VBIOS itself programs.
- **Perf companion: names and units** (see [VideoBios.PerfTables.md](VideoBios.PerfTables.md)). [no public source]: the clock
  domains nouveau calls "hubk01", "hubk06", "hubk07"; the M0203 header pointer at +5, the M0205 header frequency and the M0209
  "v00_40" / "v02_40" flags; and the rammap, ramcfg and timing fields that neither nouveau nor NVIDIA's memory clock and memory
  tweak specifications name (nouveau passes them to the registers as bit fields, which the companion records). NVIDIA publishes no
  layout for the voltage, power-policy, M0205 or M0209 tables. [hardware test]: the unit of the version 0x50 voltage table PWM
  frequency (nouveau assumes Hz) and of the power budget ("power policy") table (nouveau assumes uW); settle them on a board
  whose PWM frequency and TDP are known (PWM measured with a scope; TDP from the board's specification).
- **NV30 - NV4x PLL programming and NV30-family memory probing** [other document]: given in full in [NV30NV40.md](NV30NV40.md)
  (section 7 "Memory probing on NV30-family POST"; section 15 "PLLs", "PLL coefficient algorithm" and "Writing a PLL"; section 12
  "Pixel clock"); NV04 - NV2x memory sizing is in section
  7 above. The single- and two-stage NV04-style PLL registers (0x680500 ...) that NV04 - NV2x share with NV3x are also
  described there.
- Sections 10 and 11 (command submission, rendering state) do not apply to the VBIOS and are omitted.

Known nouveau deviations, each described where it occurs and to be done the specification's way: INIT_MACRO ignores the macro
index table; CONDITION_TIME waits `timeout` seconds capped at 2 s instead of `timeout x 100` ms; I2C_CONDITION uses its address
unshifted and truncates a failed read's error code; INIT_INDEX_IO and INIT_IO read byte operands with 16-bit reads (harmless); a
non-indexed VGA port access from a head-less script uses head -1 before NV50; IED script 0 at devinit gets the link as 0/1; the
nvkm DCB walker compares the whole byte 0 with the skip/end types; the sub-script condition flag is shared rather than saved and
restored; the vpstate base clock is read from +0x0f instead of +0x11; GENERIC_CONDITION does not know id 6; the IED
clock-compare walk takes an entry whose clock equals the SOR clock (the specification wants a strictly lower one); the IED match
at POST demands every head and link of the DCB entry instead of any shared one.

### Needs a hardware test

Nothing in this document has been checked on hardware. The entries below are the ones where a source documents the expected
behaviour but only hardware (or a real VBIOS dump) can confirm it:

- **GPIO direction bit on NV10 - NV4x.** Expected (DCB specification): log bit 1 = 1 makes the pin an input. Nouveau writes the bit
  unchanged into bit 1 of the line's field at 0x600818 / 0x60081c / 0x600850, which envytools names "output enable". Test: on an
  NV17 - NV4x board, pick a GPIO entry with log bit 1 set (e.g. a hot-plug input), program it both ways and read the sense bit with
  the pin driven externally; the setting under which the sense bit follows the external level is "input".
- **Opcodes 0x34, 0x59 and 0x5a.** Expected (devinit specification): 0x34 has a 16-bit PLL register (`10 + 2n` bytes), 0x59 is
  IO_RESTRICT_PROG_WM (`15 + 4n`), 0x5a is POLL_I2C (7 bytes). Nouveau and envytools read 0x34 with a 32-bit register, 0x59 as a
  7-byte PLL_INDIRECT and 0x5a as ZM_REG_INDIRECT. Test: parse-only walks of VBIOS dumps from core3 - core6 era boards that contain
  these opcodes, under each reading; the reading under which every script ends at DONE with plausible operands (valid I2C bus
  indexes and 8-bit device addresses for POLL_I2C; ROM pointers inside the image for ZM_REG_INDIRECT) is the one the images use.
- **CONDITION_TIME (POLL_NV) timeout.** Expected (devinit specification): `timeout x 100` ms. Test: run a script with a condition
  that never becomes true under the x86 VBIOS (QEMU with the option ROM and MMIO tracing) and time the poll.
- **0x3c3 sequence on NV50+.** Expected (devinit specification): INIT_IO only writes the port. Test: on an NV50 - GT21x board, run
  the boot scripts with and without nouveau's extra sequence and compare whether VGA text output and the VPLLs come up.
- **Virtual P-state base clock.** Expected (virtual P-state specification): base clock = entry named by header +0x11. Test: on a
  GF11x - GM20x board compare the graphics clock of the entries named by +0x0f and +0x11 with the base clock the board is sold with.
- **External GPIO expanders.** Expected (DCB specification): a pin on an XPIO expander behaves like an internal GPIO entry. Test:
  on a board with an XPIO table, drive an expander pin by its function and observe the function (for example an HDMI/DVI mux).
- **I2C device types 0x02 and 0x42.** The DCB specification and nouveau name different parts; reading the device's ID registers on
  boards that list these types settles which part is fitted.
- **FWSEC debug selection.** Expected (open RM): on a debug-fused part (fuse 0x02174c / 0x82074c bit 0 = 0) the 0x45 image must be
  used. Test only on such a part; production boards read 1 there.
- **PRAMIN fall-back address.** Expected (nouveau only): with the window enabled at address 0 the image is at
  `(0x001700 << 16) + 0xf0000`. Test as described under Open gaps.
- **CCB defaults below DCB 3.0.** Expected (nouveau): index 2 for both the primary and the secondary bus. Test as described under
  Open gaps.
- **PLL limits version 0x20/0x21 input-frequency order.** Two readings (nouveau, envytools); test as described under Open gaps.
- **Voltage PWM frequency and power budget units.** Expected (nouveau): Hz and microwatts. Test as described under Open gaps.
