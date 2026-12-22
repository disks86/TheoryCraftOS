# Radeon KMS core (R100 to Sea Islands common parts)

## 1. Scope and identification

This document describes what is common to every Radeon from R100 to the Sea Islands generation as the Linux `radeon` kernel driver
drives it: register access, BIOS discovery, the GART, the command ring and indirect buffers, command-stream checking, fences and
semaphores, the per-process virtual address space, interrupts and MSI rules, display (legacy CRTCs and AVIVO/DCE CRTCs driven through
ATOM BIOS command tables), pixel PLLs, I2C, DisplayPort, the cursor, power management, the UVD video decoder, the VCE video encoder and
the user interface. The 3D engine state, the family-specific memory controller, GART registers, interrupt registers, CP packets and
DPM are in the family documents:

| Families | Document |
|---|---|
| R100, R200, R300, R400, RS400/RS480, R500, RS600/RS690/RS740 | [R300.md](R300.md) |
| R600, RV6xx, RS780/RS880, RV7xx | [R600R700.md](R600R700.md) |
| Evergreen (Cedar to Hemlock), Palm/Sumo, Northern Islands (Barts to Cayman), Aruba | [EvergreenNorthernIslands.md](EvergreenNorthernIslands.md) |
| Southern Islands (Tahiti to Hainan), Sea Islands (Bonaire, Kaveri, Kabini, Hawaii, Mullins) | [SouthernSeaIslands.md](SouthernSeaIslands.md) |
| ATOM BIOS interpreter, data and command table layouts | [AtomBios.md](AtomBios.md) |
| Display blocks in detail (DCE) | [DisplayCore.md](DisplayCore.md) |
| UVD and VCE protocols in detail | [VideoCodecs.md](VideoCodecs.md) |
| SMC and other firmware | [FirmwarePspSmu.md](FirmwarePspSmu.md) |

All devices have PCI vendor ID 0x1002. The device ID selects a chip family and a set of flags; the full table (1 entry per device ID)
is in [RadeonKmsCore.PciIds.md](RadeonKmsCore.PciIds.md).

### Chip families

The families form an ordered list. Many decisions are made with "family >= X", so the order matters:

| Index | Family | Index | Family | Index | Family | Index | Family |
|---|---|---|---|---|---|---|---|
| 0 | R100 | 16 | RS400 | 32 | RV635 | 48 | TURKS |
| 1 | RV100 | 17 | RS480 | 33 | RS780 | 49 | CAICOS |
| 2 | RS100 | 18 | RS600 | 34 | RS880 | 50 | CAYMAN |
| 3 | RV200 | 19 | RS690 | 35 | RV770 | 51 | ARUBA |
| 4 | RS200 | 20 | RS740 | 36 | RV730 | 52 | TAHITI |
| 5 | R200 | 21 | RV515 | 37 | RV710 | 53 | PITCAIRN |
| 6 | RV250 | 22 | R520 | 38 | RV740 | 54 | VERDE |
| 7 | RS300 | 23 | RV530 | 39 | CEDAR | 55 | OLAND |
| 8 | RV280 | 24 | RV560 | 40 | REDWOOD | 56 | HAINAN |
| 9 | R300 | 25 | RV570 | 41 | JUNIPER | 57 | BONAIRE |
| 10 | R350 | 26 | R580 | 42 | CYPRESS | 58 | KAVERI |
| 11 | RV350 | 27 | R600 | 43 | HEMLOCK | 59 | KABINI |
| 12 | RV380 | 28 | RV610 | 44 | PALM | 60 | HAWAII |
| 13 | R420 | 29 | RV630 | 45 | SUMO | 61 | MULLINS |
| 14 | R423 | 30 | RV670 | 46 | SUMO2 |  |  |
| 15 | RV410 | 31 | RV620 | 47 | BARTS |  |  |

Only the relative order matters for the rules in this document (the driver compares families with `>=` and `<`).

### Flags

Flags are the upper 16 bits of the per-device data word.

| Flag | Value | Meaning |
|---|---|---|
| IS_MOBILITY | 0x00010000 | mobile chip (LVDS panel handling, power quirks) |
| IS_IGP | 0x00020000 | integrated chip: no own VRAM chips, BIOS image may be in the top of stolen memory |
| SINGLE_CRTC | 0x00040000 | only one CRTC |
| IS_AGP | 0x00080000 | set at probe when the device has an AGP capability (cleared for IGP >= RS400) |
| HAS_HIERZ | 0x00100000 | hierarchical Z present |
| IS_PCIE | 0x00200000 | set at probe when the device has a PCI Express capability |
| NEW_MEMMAP | 0x00400000 | uses the "new" memory map |
| IS_PCI | 0x00800000 | set at probe when neither AGP nor PCIE |
| IS_IGPGART | 0x01000000 | GART is the integrated chipset's |
| IS_PX | 0x02000000 | hybrid graphics (PowerXpress) with ATPX power control |

### Display generation predicates

| Name | Condition |
|---|---|
| legacy | family < RS600: two "Radeon" CRTCs, register programmed directly, COMBIOS or ATOM tables for data only |
| AVIVO | family >= RS600 |
| DCE2 | RS600, RS690, RS740, or family >= R600 |
| DCE3 | family >= RV620 |
| DCE3.2 | family >= RV730 |
| DCE4 | family >= CEDAR |
| DCE4.1 | family >= PALM and IS_IGP |
| DCE5 | family >= BARTS |
| DCE6 | family >= ARUBA |
| DCE6.1 | family >= ARUBA and IS_IGP |
| DCE6.4 | OLAND |
| no DCE | HAINAN (no display hardware at all) |
| DCE8 | family >= BONAIRE |
| DCE8.1 | KAVERI |
| DCE8.2 | BONAIRE |
| DCE8.3 | KABINI, MULLINS |

Other device-ID predicates: "RN50" is device 0x515e or 0x5969 (server chip, single CRTC, DAC always reports connected); "RV100 class"
is RV100, RV200, RS100, RS200, RV250, RV280, RS300; "R300 class" is R300, RV350, R350, RV380, R420, R423, RV410, RS400, RS480; "X2"
(dual-GPU boards) is device 0x9441, 0x9443, 0x944B, 0x9506, 0x9509, 0x950F, 0x689C, 0x689D; "Lombok" is device 0x6849, 0x6850, 0x6858,
0x6859, 0x6840, 0x6841, 0x6842, 0x6843.

### Number of CRTCs and engines per family

| Family | CRTCs | UVD | VCE |
|---|---|---|---|
| any with SINGLE_CRTC | 1 | - | - |
| R100 to R600 | 2 | no | no |
| RV610, RV630, RV620, RV635, RV670 | 2 | yes | no |
| RS780, RS880 | 2 | yes, except devices 0x9616, 0x9611, 0x9613, 0x9711, 0x9713 | no |
| RV770, RV730, RV710, RV740 | 2 | yes | no |
| CEDAR | 4 | yes | no |
| REDWOOD, JUNIPER, CYPRESS, HEMLOCK | 6 | yes | no |
| PALM, SUMO, SUMO2 | 2 | yes | no |
| CAICOS | 4 | yes | no |
| BARTS, TURKS | 6 | yes | no |
| CAYMAN | 6 | yes | no |
| ARUBA | 4 | yes | yes |
| TAHITI, PITCAIRN, VERDE | 6 | yes | yes |
| OLAND | 2 | yes | no |
| HAINAN | 0 | no | no |
| BONAIRE, HAWAII | 6 | yes | yes |
| KAVERI | 4 | yes | yes |
| KABINI, MULLINS | 2 | yes | yes |

## 2. Sources

Linux (commit 21eda3ea, 7.4-rc7), under `linux/drivers/gpu/drm/radeon/` unless a longer path is given:

- Device and resources: `radeon_device.c`, `radeon_asic.c`, `radeon.h`, `radeon_family.h`, `radeon_drv.c`,
  `linux/include/drm/drm_pciids.h`.
- BIOS: `radeon_bios.c`, `radeon_atombios.c`, `radeon_combios.c` (read in full; table layouts in the COMBIOS companion).
- Memory: `radeon_gart.c`, `radeon_vm.c`, `radeon_object.c`, `radeon_ttm.c`, `radeon_gem.c`.
- Submission: `radeon_ring.c`, `radeon_ib.c`, `radeon_cs.c`, `radeon_fence.c`, `radeon_semaphore.c`, `radeon_sync.c`.
- Interrupts: `radeon_irq_kms.c`.
- Display: `radeon_display.c`, `radeon_cursor.c`, `atombios_crtc.c`, `atombios_encoders.c`, `atombios_dp.c`, `radeon_dp_auxch.c`,
  `radeon_legacy_crtc.c`, `radeon_legacy_encoders.c`, `radeon_i2c.c`, `atombios_i2c.c`, `radeon_connectors.c`, `radeon_encoders.c`.
- Clocks and power: `radeon_clocks.c`, `radeon_pm.c`.
- Video: `radeon_uvd.c`, `uvd_v1_0.c`, `uvd_v2_2.c`, `uvd_v3_1.c`, `uvd_v4_2.c`, `radeon_vce.c`, `vce_v1_0.c`, `vce_v2_0.c`.
- Firmware: `radeon_ucode.h`, `radeon_ucode.c`.
- Register headers: `radeon_reg.h`, `avivod.h`, `r500_reg.h`, `r600_reg.h`, `evergreen_reg.h`, `ni_reg.h`, `nid.h`, `cik_reg.h`,
  `r600d.h`, `rv770d.h`, `sid.h`, `cikd.h`.
- Indirect register accessors: `r100.c`, `r300.c`, `rs400.c`, `rs600.c`, `rs690.c`, `rv515.c`, `r600.c`, `evergreen.c`, `ni.c`, `cik.c`.
- User interface: `linux/include/uapi/drm/radeon_drm.h`, `radeon_kms.c`.

- Display, legacy and TV: `radeon_legacy_tv.c`; audio: `radeon_audio.c`, `r600_hdmi.c`, `dce3_1_afmt.c`, `evergreen_hdmi.c`,
  `dce6_afmt.c`; platform: `radeon_agp.c`, `radeon_acpi.c`, `radeon_acpi.h`, `radeon_atpx_handler.c`; power: `radeon_pm.c`
  (profile tables), `si.c`, `cik.c`, `ci_dpm.c`, `kv_dpm.c` (UVD clock and power gating).
- Other mainline Linux drivers used for comparison: `linux/drivers/video/fbdev/aty/radeon_base.c` (radeonfb, R100 to R480 frame
  buffer driver) and `linux/drivers/video/fbdev/aty/aty128fb.c` (Rage 128, the predecessor PLL design); the amdgpu headers
  `linux/drivers/gpu/drm/amd/include/asic_reg/dce/dce_6_0_d.h`, `dce_8_0_d.h`, `.../uvd/uvd_3_1_d.h`, `uvd_4_0_d.h`, `uvd_4_2_d.h`,
  `uvd_6_0_d.h`, `linux/drivers/gpu/drm/amd/amdgpu/uvd_v3_1.c`, and `linux/drivers/gpu/drm/amd/display/dc/dce/dce_transform.c`
  (DENORM modes).

Mesa (commit 3a97c266, 27.0.0-devel): `mesa/src/gallium/winsys/radeon/drm/` (`radeon_drm_winsys.c`, `radeon_drm_cs.c`,
`radeon_drm_bo.c`) is the user-space counterpart of section 17; read for the queries and submission flags it uses (Platform
companion section 6). Other trees searched without further radeon KMS facts: `xf86-video-ati` (KMS only, uses the same kernel
interface) and `mesa-amber` (holds only a copy of the legacy register header).

Companion files generated from the headers:

- [RadeonKmsCore.PciIds.md](RadeonKmsCore.PciIds.md): device ID, family and flags.
- [RadeonKmsCore.LegacyRegisters.md](RadeonKmsCore.LegacyRegisters.md): every definition of the legacy register header.
- [RadeonKmsCore.Registers.md](RadeonKmsCore.Registers.md): AVIVO, DCE4 to DCE8 display, AUX, UVD/UPLL and VCE definitions.
- [RadeonKmsCore.Uapi.md](RadeonKmsCore.Uapi.md): request numbers, constants and structure layouts of the user interface.

Companion files written from the driver sources (their long tables generated by a script from the driver's data arrays):

- [RadeonKmsCore.LegacyDisplay.md](RadeonKmsCore.LegacyDisplay.md): legacy CRTC, RMX, P2PLL, every legacy encoder and load detection,
  TV-out, the hardware I2C engines.
- [RadeonKmsCore.Combios.md](RadeonKmsCore.Combios.md): COMBIOS table pointers and layouts, scripts, defaults, quirks and the
  built-in connector tables.
- [RadeonKmsCore.Platform.md](RadeonKmsCore.Platform.md): AGP and its quirk list, ACPI ATIF/ATCS/ATPX/ATRM, radeon HDMI/DP audio,
  connector detection, backlight, the Mesa winsys.

## 3. Hardware overview

Every chip in scope has the same outer structure:

- A register aperture (memory-mapped, optionally also reachable through an I/O port BAR) holding directly addressed registers and a
  number of index/data pairs for register spaces that are not directly mapped (PLL, memory controller, PCIE port, SMC and others).
- A frame-buffer aperture (VRAM) and a GPU address space in which VRAM and a GART (a table that maps system pages into the GPU address
  space, here called GTT) are placed. From Cayman on, each process additionally gets its own page-table based address space (VM).
- A command processor (CP) that reads 32-bit words from a ring buffer in GPU-addressable memory. The host writes commands, then
  advances a write pointer register; the CP advances a read pointer. Large command streams sit in indirect buffers (IB) that the ring
  refers to. Later chips have several rings: up to three CP rings, two DMA rings, one UVD ring and two VCE rings.
- A display controller: two fixed-function CRTCs on legacy chips; from RS600 on the "AVIVO" controller and its successors (DCE2 to
  DCE8) with 2 to 6 CRTCs, programmed mostly by running command tables stored in the video BIOS (ATOM BIOS).
- A video BIOS that holds data tables (clock limits, connector layout, panel timing, power states) and, on ATOM chips, the command
  tables. Legacy chips have a "COMBIOS" with data tables only.
- From RV6xx: UVD (decoder with its own VCPU running loaded firmware). From Aruba/Tahiti: VCE (encoder, also with a firmware-run CPU).

Data path of a rendering job: user space builds an IB and a relocation list, the kernel validates the buffers into VRAM/GTT, checks or
patches the IB, copies it into a kernel IB, emits a "call IB" packet and a fence packet on the ring, and bumps the write pointer. The
fence packet makes the chip store a sequence number and raise a software interrupt.

## 4. Bus resources

| Resource | Chips | Use |
|---|---|---|
| BAR 0 (memory, prefetchable) | all | frame-buffer aperture (VRAM as seen by the CPU) |
| BAR 2 (memory) | family < BONAIRE | register aperture (MMIO) |
| BAR 5 (memory) | family >= BONAIRE | register aperture (MMIO) |
| BAR 2 (memory) | family >= BONAIRE | doorbell aperture, 32-bit doorbells, at most 1024 are used |
| first I/O BAR | where present | I/O-port view of the first registers; used for ATOM "IIO" register access |
| expansion ROM | discrete | video BIOS |

- The register aperture is at least 0x10000 bytes. Registers at or above the mapped size are reached through the MM index pair
  (section 6).
- DMA addressing: 40 bits by default; 32 bits on AGP, and 32 bits on plain PCI chips up to RS740. GPU address width (the
  mask used when placing VRAM and GTT): 40 bits for family >= CAYMAN, 36 bits for family >= CEDAR, otherwise 32 bits.
- Interrupt: one line. MSI may be used under the rules of section 14.
- The device participates in VGA arbitration and decodes legacy VGA I/O and memory until told otherwise.
- PCI configuration register 0x7c: writing the value 0x39d5e86b triggers a PCI-config ASIC reset on chips that support it (used by
  the Southern/Sea Islands reset path).

## 5. Register reference

The long lists are in the companion files. This section explains the registers the common code touches. All offsets are in the
register aperture and all registers are 32 bits wide, little endian, unless noted.

### 5.1 Access windows

| Register | Offset | Access | Meaning |
|---|---|---|---|
| MM_INDEX | 0x0000 | RW | address for MM_DATA |
| MM_DATA | 0x0004 | RW | data at the address in MM_INDEX |
| CLOCK_CNTL_INDEX | 0x0008 | RW (8-bit write) | bits 5:0 PLL register number, bit 7 write enable |
| CLOCK_CNTL_DATA | 0x000c | RW | PLL register data (legacy chips) |
| BIOS_0_SCRATCH .. BIOS_7_SCRATCH | 0x0010 .. 0x002c (legacy, R500) | RW | scratch words shared with the video BIOS |
| BIOS_0_SCRATCH .. BIOS_7_SCRATCH | 0x1724 .. 0x1740 (R600 and later) | RW | same, new location |
| GEN_INT_CNTL / GEN_INT_STATUS | 0x0040 / 0x0044 | RW | legacy interrupt enable and status |
| CONFIG_CNTL | 0x00e0 | RW | revision ID field and aperture configuration (legacy) |
| CONFIG_MEMSIZE | 0x00f8 (legacy), 0x5428 (R600 and later) | RW | VRAM size in bytes; non-zero once the BIOS has posted the card |
| CONFIG_APER_SIZE | 0x0108 | RO | size of the frame-buffer aperture (legacy) |
| SURFACE_CNTL | 0x0b00 | RW | surface/swapper control; written 0 at start on chips before R600 |
| SURFACE0_INFO, LOWER_BOUND, UPPER_BOUND | 0x0b0c, 0x0b04, 0x0b08 (+0x10 per surface, 8 surfaces) | RW | tiling surface registers |
| SCRATCH_REG0 .. | 0x15e0 + 4*n | RW | CP-writable scratch registers: 5 before R300, 7 from R300 on |

### 5.2 Index/data pairs

| Space | Index | Data | Chips | Protocol |
|---|---|---|---|---|
| MM (whole register space) | 0x0000 | 0x0004 | all | write address, then read or write data |
| I/O-port MM | port base + 0x0 | port base + 0x4 | with I/O BAR | same, for offsets beyond the I/O BAR size |
| PLL | 0x0008 | 0x000c | legacy, R500 | see 6.2 |
| PCIE (GART etc.) | 0x0030 | 0x0034 | RV370 to R5xx PCIE | index = register AND a per-chip mask |
| MC, RS400/RS480 | 0x0168 | 0x016c | RS400, RS480 | index bits 7:0, bit 8 write enable; write 0xff to the index afterwards |
| MC, RS600 | 0x0070 | 0x0074 | RS600 | index bits 15:0 address, bit 21 must be set, bit 23 write enable |
| MC, RS690/RS740 | 0x0078 | 0x007c | RS690, RS740 | index bits 8:0, bit 9 write enable; afterwards clear the address (read) or write 0x7f (write) |
| MC, RV515/R5xx | 0x0070 | 0x0074 | RV515, R520 to R580 | read: index = 0x7f0000 OR (reg AND 0xffff); write: 0xff0000 OR reg; then index = 0 |
| MC, RS780/RS880 | 0x28f8 | 0x28fc | RS780, RS880 | as RS690 |
| PCIE port | 0x0038 | 0x003c | R600 and later | index, read back, data |
| RCU | 0x0100 | 0x0104 | R600 and later | index = reg AND 0x1fff |
| UVD context | 0xf4a0 | 0xf4a4 | UVD chips | index = reg AND 0x1ff |
| SMC | 0x0200 | 0x0204 | Trinity and later | plain index/data |
| CG | 0x08f8 | 0x08fc | Evergreen and later | index = reg AND 0xffff |
| PIF PHY0 / PHY1 | 0x0008 / 0x0010 | 0x000c / 0x0014 | Evergreen and later | index = reg AND 0xffff |
| PCIE | 0x0038 | 0x003c | Sea Islands | write index, read index back, access data, read data back after a write |
| DIDT | 0xca00 | 0xca04 | Sea Islands | plain index/data |

Each pair needs its own lock: an interrupt handler or another thread that uses the same pair between the index write and the data
access corrupts the access.

### 5.3 Display registers used by the common code

Legacy CRTC block (CRTC 2 in parentheses): `CRTC_GEN_CNTL` 0x0050 (`CRTC2_GEN_CNTL` 0x03f8), `CRTC_EXT_CNTL` 0x0054, `DAC_CNTL` 0x0058,
`CRTC_STATUS` 0x005c (0x03fc), `DAC_CNTL2` 0x007c, `PALETTE_INDEX` 0x00b0, `PALETTE_DATA` 0x00b4, `PALETTE_30_DATA` 0x00b8,
`CRTC_H_TOTAL_DISP` 0x0200 (0x0300), `CRTC_H_SYNC_STRT_WID` 0x0204 (0x0304), `CRTC_V_TOTAL_DISP` 0x0208 (0x0308),
`CRTC_V_SYNC_STRT_WID` 0x020c (0x030c), `CRTC_VLINE_CRNT_VLINE` 0x0210 (0x0310), `CRTC_CRNT_FRAME` 0x0214 (0x0314), `CRTC_OFFSET`
0x0224 (0x0324), `CRTC_OFFSET_CNTL` 0x0228 (0x0328), `CRTC_PITCH` 0x022c (0x032c), `OVR_CLR` 0x0230, `OVR_WID_LEFT_RIGHT` 0x0234,
`OVR_WID_TOP_BOTTOM` 0x0238, `DISPLAY_BASE_ADDR` 0x023c (0x033c), cursor `CUR_OFFSET` 0x0260 (0x0360), `CUR_HORZ_VERT_POSN` 0x0264
(0x0364), `CUR_HORZ_VERT_OFF` 0x0268 (0x0368), `FP_GEN_CNTL` 0x0284, `FP2_GEN_CNTL` 0x0288, `FP_HORZ_STRETCH` 0x028c, `FP_VERT_STRETCH`
0x0290, `TMDS_TRANSMITTER_CNTL` 0x02a4, `TMDS_PLL_CNTL` 0x02a8, `LVDS_GEN_CNTL` 0x02d0, `LVDS_PLL_CNTL` 0x02d4, `TV_DAC_CNTL` 0x088c,
`DISP_PWR_MAN` 0x0d08, `DISP_HW_DEBUG` 0x0d14, `DISP_OUTPUT_CNTL` 0x0d64, DDC lines `GPIO_VGA_DDC` 0x0060, `GPIO_DVI_DDC` 0x0064,
`GPIO_MONID` 0x0068, `GPIO_CRT2_DDC` 0x006c, hardware I2C `I2C_CNTL_0/1/DATA` 0x0090/0x0094/0x0098 and `DVI_I2C_CNTL_0/1/DATA`
0x02e0/0x02e4/0x02e8. Fields are in [RadeonKmsCore.LegacyRegisters.md](RadeonKmsCore.LegacyRegisters.md).

AVIVO block (CRTC 1; CRTC 2 is at +0x800): `D1CRTC_V_BLANK_START_END` 0x6024, `D1CRTC_CONTROL` 0x6080 (bit 0 enable), `D1CRTC_STATUS`
0x609c, `D1CRTC_STATUS_POSITION` 0x60a0, `D1CRTC_FRAME_COUNT` 0x60a4, `D1MODE_MASTER_UPDATE_LOCK` 0x60e0, `D1MODE_MASTER_UPDATE_MODE`
0x60e4, `D1GRPH_ENABLE` 0x6100, `D1GRPH_CONTROL` 0x6104, `D1GRPH_LUT_SEL` 0x6108, `D1GRPH_PRIMARY_SURFACE_ADDRESS` 0x6110,
`D1GRPH_SECONDARY_SURFACE_ADDRESS` 0x6118, `D1GRPH_PITCH` 0x6120, `D1GRPH_SURFACE_OFFSET_X/Y` 0x6124/0x6128, `D1GRPH_X_START/Y_START`
0x612c/0x6130, `D1GRPH_X_END/Y_END` 0x6134/0x6138, `D1GRPH_UPDATE` 0x6144 (bit 2 update pending, bit 16 lock), `D1GRPH_FLIP_CONTROL`
0x6148, `D1CUR_CONTROL` 0x6400, `D1CUR_SURFACE_ADDRESS` 0x6408, `D1CUR_SIZE` 0x6410, `D1CUR_POSITION` 0x6414, `D1CUR_HOT_SPOT` 0x6418,
`D1CUR_UPDATE` 0x6424 (bit 16 lock), `D1MODE_DATA_FORMAT` 0x6528 (bit 0 interleave), `D1MODE_DESKTOP_HEIGHT` 0x652c,
`D1MODE_VIEWPORT_START` 0x6580, `D1MODE_VIEWPORT_SIZE` 0x6584. Shared: `VGA_RENDER_CONTROL` 0x0300, `D1VGA_CONTROL` 0x0330,
`D2VGA_CONTROL` 0x0338, LUT `DC_LUT_RW_SELECT` 0x6480, `DC_LUT_RW_MODE` 0x6484, `DC_LUT_RW_INDEX` 0x6488, `DC_LUT_30_COLOR` 0x6494,
`DC_LUT_WRITE_EN_MASK` 0x649c, `DC_LUTA_CONTROL` 0x64c0, black offsets 0x64c4/0x64c8/0x64cc, white offsets 0x64d0/0x64d4/0x64d8 (LUT B
block at +0x800), hardware I2C `DC_I2C_STATUS1` 0x7d30, `DC_I2C_RESET` 0x7d34, `DC_I2C_CONTROL1/2/3` 0x7d38/0x7d3c/0x7d40,
`DC_I2C_DATA` 0x7d44, `DC_I2C_INTERRUPT_CONTROL` 0x7d48, `DC_I2C_ARBITRATION` 0x7d50, panel sequencer `LVTMA_PWRSEQ_CNTL` 0x7af4 and
`LVTMA_PWRSEQ_STATE` 0x7af8 (R600 positions).

DCE4 and later (CRTC 0; add the CRTC offset): `GRPH_ENABLE` 0x6800, `GRPH_CONTROL` 0x6804, `GRPH_SWAP_CONTROL` 0x680c,
`GRPH_PRIMARY_SURFACE_ADDRESS` 0x6810, `GRPH_SECONDARY_SURFACE_ADDRESS` 0x6814, `GRPH_PITCH` 0x6818,
`GRPH_PRIMARY_SURFACE_ADDRESS_HIGH` 0x681c, `GRPH_SECONDARY_SURFACE_ADDRESS_HIGH` 0x6820, `GRPH_SURFACE_OFFSET_X/Y` 0x6824/0x6828,
`GRPH_X_START/Y_START/X_END/Y_END` 0x682c/0x6830/0x6834/0x6838, `GRPH_UPDATE` 0x6844, `GRPH_FLIP_CONTROL` 0x6848, `CUR_CONTROL` 0x6998,
`CUR_SURFACE_ADDRESS` 0x699c, `CUR_SIZE` 0x69a0, `CUR_SURFACE_ADDRESS_HIGH` 0x69a4, `CUR_POSITION` 0x69a8, `CUR_HOT_SPOT` 0x69ac,
`CUR_UPDATE` 0x69b8 (bit 16 lock), `DC_LUT_RW_MODE` 0x69e0, `DC_LUT_RW_INDEX` 0x69e4, `DC_LUT_30_COLOR` 0x69f0, `DC_LUT_WRITE_EN_MASK`
0x69f8, `DC_LUT_CONTROL` 0x6a00, black offsets 0x6a04/0x6a08/0x6a0c, white offsets 0x6a10/0x6a14/0x6a18, `DATA_FORMAT` 0x6b00,
`DESKTOP_HEIGHT` 0x6b04, `VIEWPORT_START` 0x6d70, `VIEWPORT_SIZE` 0x6d74, `CRTC_V_BLANK_START_END` 0x6e34, `CRTC_CONTROL` 0x6e70 (bit 0
master enable), `CRTC_STATUS_POSITION` 0x6e90, `CRTC_UPDATE_LOCK` 0x6ed4, `MASTER_UPDATE_MODE` 0x6ef8. DCE5 colour pipeline:
`INPUT_GAMMA_CONTROL` 0x6840, `PRESCALE_GRPH_CONTROL` 0x68b4, `PRESCALE_OVL_CONTROL` 0x68c4, `INPUT_CSC_CONTROL` 0x68d4,
`OUTPUT_CSC_CONTROL` 0x68f0, `DEGAMMA_CONTROL` 0x6960, `GAMUT_REMAP_CONTROL` 0x6964, `REGAMMA_CONTROL` 0x6a80; DCE8 `ALPHA_CONTROL`
0x6af0 (bit 1 cursor alpha blend).

CRTC register offsets for DCE4 and later:

| CRTC | Offset | VGA control register |
|---|---|---|
| 0 | 0x0000 | 0x0330 |
| 1 | 0x0c00 | 0x0338 |
| 2 | 0x9800 | 0x03e0 |
| 3 | 0xa400 | 0x03e4 |
| 4 | 0xb000 | 0x03e8 |
| 5 | 0xbc00 | 0x03ec |

The digital encoder blocks (DCE5) have the same offsets (0, 0xc00, 0x9800, 0xa400, 0xb000, 0xbc00 from 0x7000); the UNIPHY blocks are
0x40 apart from 0x6600.

## 6. Access patterns

### 6.1 Direct and MM-indexed access

1. If the register offset is below the mapped size of the register aperture, read or write it directly (32-bit, little endian).
2. Otherwise write the offset to MM_INDEX (0x0000) and read or write MM_DATA (0x0004), under a lock.
3. The cursor show/hide writes (CUR_CONTROL on AVIVO/DCE4+, CRTC_GEN_CNTL/CRTC2_GEN_CNTL on legacy chips) deliberately go through the
   MM_INDEX/MM_DATA path even though the registers are inside the aperture; the other cursor registers are written directly.
4. Registers below 0x10000 are always accessed directly, even if the BAR reports a smaller size.
5. The I/O-port variant works the same way with ports instead of memory: offsets below the port BAR size directly, others through
   port base + 0 (index) and port base + 4 (data).

ATOM BIOS command tables address registers by word index: register offset = index * 4. They use the memory aperture, or the I/O BAR
for "IIO" port accesses when it exists.

### 6.2 PLL registers (legacy and R500)

Read: write `(reg AND 0x3f)` as a byte to CLOCK_CNTL_INDEX, apply the after-index erratum, read CLOCK_CNTL_DATA, apply the after-data
erratum. Write: write `(reg AND 0x3f) OR 0x80` as a byte to the index, after-index erratum, write the data, after-data erratum.

Errata:

| Erratum | Chips | Action |
|---|---|---|
| dummy reads | RV200, RS200 | after writing the index: read CLOCK_CNTL_DATA and CRTC_GEN_CNTL and discard the values |
| PLL delay | RV100, RS100, RS200 | after the data access: wait 5 ms |
| R300 clock gating | R300 whose revision field in CONFIG_CNTL equals the A11 code | after the data access: save the index register, write it back with bits 5:0 and bit 7 cleared, read the data register, restore the index register |

### 6.3 Register sequences ("golden" settings)

Per-chip fix-up tables are lists of triples (register, and-mask, or-value). For each triple: if the and-mask is 0xffffffff write the
or-value; otherwise read the register, clear the bits of the and-mask, OR in the or-value (itself limited to the and-mask) and write
it back. The tables themselves are in the family documents.

### 6.4 Polling conventions

- Register poll loops run for at most 100000 iterations with 1 µs between them unless stated otherwise.
- A ring is declared locked up when its read pointer has not moved for the lockup timeout (10 s by default) while work is pending.
- The fence checker runs every half second when no interrupt has arrived.

## 7. Initialization

### 7.1 Bring-up order

1. Read the family and flags from the device table. Add the bus flag: AGP capability present → IS_AGP, PCI Express capability →
   IS_PCIE, else IS_PCI. For IGP chips of family >= RS400 clear IS_AGP.
2. Choose the GART size when not given: 2048 MiB for family >= TAHITI, 1024 MiB for family >= RV770, otherwise 512 MiB. It must be a
   power of two and at least 32 MiB.
3. Choose the per-process VM size (default 8 GiB; power of two, 1 to 1024 GiB, an invalid setting falls back to 4 GiB) and the page-table
   block size: with
   `bits = log2(size in GiB) + 18`, the block size is `bits - 9` when the size is at most 8 GiB, else `(bits + 3) / 2`. A requested
   block size below 9 becomes 9; one above 24, or one for which `2^block_size` exceeds `size in GiB * 1024`, falls back to 9.
   The number of GPU pages in a VM is `size in GiB << 18`.
4. Set the DMA mask (section 4) and map the register aperture; on Bonaire and later also map the doorbell aperture. Find the I/O BAR.
5. Register with the VGA arbiter.
6. Run the family start-up (family documents): fetch and parse the BIOS (7.2), reset if needed, post the card if it is not posted
   (7.3), read the clock information (section 15), set up the memory controller and the VRAM/GTT placement (section 9), load
   microcode, create the GART, start the rings, enable interrupts.
7. If acceleration start-up fails on an AGP card: reset the chip, tear the family state down, clear the AGP flag and run step 6
   again as a PCI/PCIE card.
8. Run the ring tests and one IB test per ring (section 10.6). A failed IB test on the graphics ring disables acceleration; the
   display keeps working.
9. Mobile TURKS only: when DPM is enabled, disable and re-enable DPM once after start-up (workaround for a hang seen on these parts).

### 7.2 Finding the video BIOS

Try in this order and take the first image that starts with bytes 0x55 0xaa:

1. ACPI `ATRM` method of a display-class device (hybrid graphics): read 256 KiB in 4096-byte calls (offset, length). Not used for IGP.
2. ACPI `VFCT` table: walk the image records after the table header; each has a header with vendor, device, bus, device and
   function numbers and an image length. Take the record that matches this device.
3. IGP only: read 256 KiB from the start of the frame-buffer aperture (BAR 0).
4. The PCI expansion ROM.
5. The "disabled ROM" procedure below, then the expansion ROM again.
6. A platform-provided ROM image.

Then validate: the word at 0x18 points to the PCI data structure; the byte at that offset + 0x14 must be 0 (x86 code type). The word
at 0x48 is the offset of the BIOS header and must be non-zero. If the four bytes at header + 4 are "ATOM" or "MOTA" it is an ATOM BIOS,
otherwise a COMBIOS. The COMBIOS table pointers, table layouts, initialisation scripts and per-board quirks are in
[RadeonKmsCore.Combios.md](RadeonKmsCore.Combios.md); the ATOM data tables in [AtomBios.DataTables.md](AtomBios.DataTables.md).

Disabled-ROM procedure. Save every register that is changed, read the expansion ROM, then restore all of them. The RV730 SPLL wait
(CG_SPLL_STATUS at 0x060c, bit 1 SPLL_CHG_STATUS) has no time-out in `radeon_bios.c`, neither before nor after the ROM read. The DPM
code waits on the same register and bit in `rv770_set_clk_bypass_mode` (`rv770.c`) with a bound of 100000 polls 1 µs apart
(the driver's 100 ms `usec_timeout`) and carries on after it; the corresponding SPLL change waits of other generations use the same
bound (R6xx `r600_wait_for_spll_change`, which polls bit 29 of CG_SPLL_FUNC_CNTL; Southern Islands, SPLL_STATUS 0x0614 bit 1 in
radeon `si.c` and CG_SPLL_STATUS in amdgpu `si.c`). A new driver should use the same 100 ms bound. The time the
hardware actually needs is not documented (section 19, hardware tests).

| Chips | Steps before reading the ROM |
|---|---|
| IGP | none (read from VRAM as in step 3) |
| legacy (before RS600) | SEPROM_CNTL1 (0x01c0): prescale field (bits 31:24) = 0x0c; VIPH_CONTROL (0x0c40): clear bit 21; BUS_CNTL (0x0030, bit 12; or 0x004c, bit 2 on PCIE chips): clear the ROM-disable bit; CRTC_GEN_CNTL: clear enable, set the display-request-disable and extended-display-enable bits; on chips without the SINGLE_CRTC flag also CRTC2_GEN_CNTL (clear enable, set request-disable); on device 0x5159 also FP2_GEN_CNTL (clear the on bit); CRTC_EXT_CNTL: clear CRT-on, set sync tristate and display-disable |
| AVIVO before R600 | SEPROM_CNTL1 prescale = 0x0c; GPIOPAD_A (0x019c), GPIOPAD_EN (0x01a0), GPIOPAD_MASK (0x0198) = 0; VIPH_CONTROL clear bit 21; BUS_CNTL (0x004c) clear bit 2; D1VGA_CONTROL and D2VGA_CONTROL: clear bits 0 and 8; VGA_RENDER_CONTROL: clear bits 17:16 |
| R600 to RS880 | VIPH_CONTROL clear bit 21; BUS_CNTL (0x5420) clear bit 1; D1VGA/D2VGA/VGA_RENDER as above; ROM_CNTL (0x1600): bits 31:28 = 1 and set bit 1; GENERAL_PWRMGT (0x618): clear bit 11; clear bit 10 (0x400) in the registers at 0x724, 0x720, 0x71c and 0x718; set bit 10 in the register at 0x710 |
| RV770 to Cayman (before BARTS) | VIPH_CONTROL, BUS_CNTL, D1VGA/D2VGA/VGA_RENDER as for R600; ROM_CNTL: set bit 1. On RV730 instead: set bit 3 (bypass) of CG_SPLL_FUNC_CNTL (0x600), wait until bit 1 of CG_SPLL_STATUS (0x60c) is set, clear bit 1 of ROM_CNTL; undo and wait for the same status bit afterwards |
| BARTS and later | BUS_CNTL clear bit 1; on chips with display hardware D1VGA/D2VGA/VGA_RENDER as above; ROM_CNTL set bit 1 |

### 7.3 Is the card posted?

The card needs to be posted (run the BIOS init tables) when none of these holds:

| Chips | Posted when |
|---|---|
| DCE4 and later with display | the OR of CRTC_CONTROL of CRTCs 0 and 1 (and 2, 3 if at least 4 CRTCs; and 4, 5 if 6 CRTCs) has bit 0 set |
| AVIVO | D1CRTC_CONTROL or D2CRTC_CONTROL has bit 0 set |
| legacy | CRTC_GEN_CNTL or CRTC2_GEN_CNTL has the CRTC enable bit set |
| any (fallback) | CONFIG_MEMSIZE (0x5428 from R600 on, else 0x00f8) is non-zero |

Exceptions: a virtual machine guest with family >= BONAIRE is always treated as not posted; an Apple EFI machine with a chip older
than R600 is treated as not posted; HAINAN skips the CRTC test.

### 7.4 Scratch registers and write-back

The CP can write to scratch registers and, on chips with write-back, the chip mirrors ring read pointers and fence values into one
4096-byte page in GTT. Write-back is disabled on AGP cards and on chips before R300; otherwise it is enabled, and from R600 on the
"event" (fence) slots are used too. From PALM on write-back with events is always on.

Offsets inside the write-back page:

| Offset | Content |
|---|---|
| 0 | scratch register copies (4 bytes each) |
| 256 + 4*ring | "next read pointer" saved by the ring before each IB (used to recover after a hang) |
| 1024 | read pointer of the graphics CP ring |
| 1280 | read pointer of CP ring 1 |
| 1536 | read pointer of CP ring 2 |
| 1792 | read pointer of DMA ring 0 |
| 2048 | interrupt-handler ring write pointer |
| 2304 | read pointer of DMA ring 1 |
| 3072 + 4*ring | last signalled fence sequence number of that ring |
| 3328 | Sea Islands compute ring 1 write pointer |
| 3584 | Sea Islands compute ring 2 write pointer |
| 3588 | DMA ring 0 test word |
| 3592 | DMA ring 1 test word |

### 7.5 Suspend, resume and reset

Suspend:

1. Turn every connector off (DPMS off); unpin cursor and frame buffers; evict VRAM contents to system memory.
2. For each ring wait until all fences have signalled; if that fails, force them complete.
3. Save the BIOS scratch registers, stop power management, run the family suspend (stops rings, interrupts, GART), disable hot-plug
   detection, suspend AGP, evict the remaining pinned objects.
4. Save PCI state. For a hibernation freeze on a discrete chip of family >= CEDAR do an ASIC reset and leave the device on; otherwise
   put the device into D3hot.

Resume: set D0 and restore PCI state, resume AGP, run the family resume, run the IB tests, restart power management, restore the BIOS
scratch registers, re-pin the cursors (on legacy chips the cursor image must lie in the first 128 MiB of VRAM), on ATOM chips re-run the
encoder init tables and (DCE4+) the display-engine PLL setup and restore the backlight level, re-enable hot-plug detection, and set
the previous modes again.

GPU reset (after a ring lockup):

1. Save the BIOS scratch registers and run the family suspend.
2. For each ring, copy the commands that were not yet executed: from the saved "next read pointer" (write-back page or the ring's
   scratch register) up to the write pointer.
3. Run the family reset, then the family resume, and restore the scratch registers.
4. Re-submit the saved commands on each ring (or, if the resume failed, mark all fences complete). Restart power management,
   re-initialize encoders and hot-plug, run the IB tests. If the IB tests fail with saved commands replayed, reset once more without
   replaying.

## 8. Firmware

The common code loads two firmware families itself; CP, RLC, MC and SMC microcode are loaded by the family code (sizes below are given
for reference, the load procedures are in the family documents and [FirmwarePspSmu.md](FirmwarePspSmu.md)).

### 8.1 UVD firmware

| Families | File |
|---|---|
| RV610, RV630, RV670, RV620, RV635 | `radeon/R600_uvd.bin` |
| RS780, RS880 | `radeon/RS780_uvd.bin` |
| RV770 | `radeon/RV770_uvd.bin` |
| RV710, RV730, RV740 | `radeon/RV710_uvd.bin` |
| CEDAR, REDWOOD, JUNIPER, CYPRESS, HEMLOCK | `radeon/CYPRESS_uvd.bin` |
| PALM, SUMO, SUMO2, BARTS, TURKS, CAICOS, CAYMAN | `radeon/SUMO_uvd.bin` |
| ARUBA, TAHITI, PITCAIRN, VERDE, OLAND | `radeon/TAHITI_uvd.bin` |
| BONAIRE, KAVERI, KABINI, HAWAII, MULLINS | `radeon/bonaire_uvd.bin` (new format), fall back to `radeon/BONAIRE_uvd.bin` |

The old files are raw images. The new-format file starts with the common header of 8.3 and is accepted only if the header's total
size equals the file size; otherwise (or if it is missing) the old file is loaded instead. The header's microcode version word
holds the UVD firmware version: bits 31:24 major, bits 15:8 minor, bits 7:0 family id. When major >= 1 and minor >= 0x37 the
firmware supports 30 sessions instead of 10 (the session limit is then written to UVD_GP_SCRATCH4 at every resume). The whole
file, header included, is copied to the firmware buffer; the 4.2 cache window then starts 0x200 bytes in. Loading is described in
section 13.1.

### 8.2 VCE firmware

| Families | File |
|---|---|
| TAHITI, PITCAIRN, VERDE, ARUBA | `radeon/TAHITI_vce.bin` |
| BONAIRE, KAVERI, KABINI, HAWAII, MULLINS | `radeon/BONAIRE_vce.bin` |

The image contains two ASCII markers that give its version: `[ATI LIB=VCEFW,` followed by `MM.mm.rr]` (decimal, two digits each) and
`[ATI LIB=VCEFWSTATS,` followed by a decimal feedback version and `]`. Search the whole image for them. The firmware version word is
`MM << 24 | mm << 16 | rr << 8`; only 40.2.2, 50.0.1 and 50.1.2 are accepted. Loading is described in section 13.2.

### 8.3 Common header of new-format files

All new-format firmware files (lower-case names) start with this little-endian header:

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | total size in bytes |
| 4 | 4 | header size in bytes |
| 8 | 2 | header version major |
| 10 | 2 | header version minor |
| 12 | 2 | IP version major |
| 14 | 2 | IP version minor |
| 16 | 4 | microcode version |
| 20 | 4 | microcode size in bytes |
| 24 | 4 | offset of the microcode from the start of the file |
| 28 | 4 | CRC32 |

The only generic validation is that the total size (offset 0) equals the file size. The header area is treated as a 256-byte
(0x100) union of the variants below. Extensions after offset 32: MC files add the size and offset of an I/O debug array (pairs
of register index and value); SMC files add the start address; graphics CP files add a feature version, a jump-table offset and a jump-table size; RLC files add a feature version,
save/restore list offset, clear-state descriptor offset, number of scratch RAM locations and master packet description offset; SDMA
files add a feature version, a change version, a jump-table offset and size.

### 8.4 Legacy microcode sizes

Sizes are in 32-bit words for CP/RLC/MC microcode and in bytes for SMC images.

| Kind | Sizes |
|---|---|
| PFP | R600 576, R700 848, Evergreen 1120, Cayman 2176, SI 2144, CIK 2144 |
| ME / PM4 | R600 1792, R700 1360, Evergreen 1376, Cayman 2176, SI 2144, CIK 2144 |
| CE | SI 2144, CIK 2144 |
| MEC | CIK 4192 |
| RLC | R600 768, R700 1024, Evergreen 768, Cayman 1024, Aruba 1536, SI 2048, Bonaire 2048, Kabini 2560, Kaveri 2560, Mullins 2560 |
| MC | BTC 6024, Cayman 6037, SI 7769, Tahiti 7808, Pitcairn 7775, Verde 7875, Oland 7863, Bonaire 7866 (MC2 7948), Hawaii 7933 (MC2 8091) |
| SDMA | CIK 1050 |
| SMC (start 0x0100, interrupt vectors 0x40 bytes at 0xffc0) | RV770 0x410d, RV730 0x412c, RV710 0x3f1f, RV740 0x41c5, Cedar 0x5d50, Redwood 0x5f0a, Juniper 0x5f1f, Cypress 0x61f7, Barts 0x6107, Turks 0x605b, Caicos 0x5fbd, Cayman 0x79ec |
| SMC (start 0x10000) | Tahiti 0xf458, Pitcairn 0xe9f4, Verde 0xebe4, Oland 0xe7b4, Hainan 0xe67c |
| SMC (start 0x20000) | Bonaire 0x1fdec, Hawaii 0x1fdec |

## 9. Memory management

### 9.1 GPU address space layout

The GPU address space holds VRAM and the GTT. The memory-controller registers that set the two ranges are family specific; the
placement rule is common:

1. VRAM starts at a chosen base (0 on most chips, or the bus address of the aperture where the chip requires it). Its size is the
   real VRAM size. If base + size would exceed the GPU address mask, or if on AGP it would overlap the AGP aperture, limit the usable
   VRAM to the CPU-visible aperture size.
2. Compute the free space before VRAM (`vram_start AND NOT gtt_align`) and after VRAM
   (`(mask - vram_end + gtt_align) AND NOT gtt_align`), where `gtt_align` is the family's GTT base alignment minus one. Put the GTT in
   the larger of the two (the "before" space wins only if strictly larger) and shrink the GTT size to the space if needed. Before
   VRAM the GTT ends at the aligned VRAM start (`gtt_start = (vram_start AND NOT gtt_align) - gtt_size`); after VRAM it starts at
   `(vram_end + 1 + gtt_align) AND NOT gtt_align`.
3. With an AGP aperture, the GTT is the AGP aperture itself (base and size from the AGP bridge).

The GPU page size is always 4096 bytes, whatever the CPU page size; one CPU page may need several GART entries.

### 9.2 GART

The GART is a flat table with one entry per GPU page of the GTT. The entry format and the registers that point the chip to the table
and flush its TLB are family specific (32-bit entries on R100/RS400/RV370 style GARTs, 64-bit entries from RS600 and R600 on).

- The table lives either in system memory (coherent DMA memory; mapped uncached on RS400, RS480, RS690 and RS740 on x86) or in a
  pinned VRAM buffer (PCIE GARTs and all R600 and later chips).
- Keep a shadow array with the entry for each GPU page. When a VRAM table is pinned again (resume), rewrite the whole table from the
  shadow, then flush the TLB.
- Every entry that maps nothing points to one "dummy" page, so that a stray access hits harmless memory.
- Bind: for each CPU page write the entries of its GPU pages (address + flags), then issue a memory barrier and flush the TLB.
  Unbind: write the dummy-page entry, barrier, flush.

Entry flags as the common code passes them to the family code: valid 1, readable 2, writable 4, snooped 8. Hardware bits of the
64-bit page-table entry used from R600 on (GART and VM tables):

| Bit | Meaning |
|---|---|
| 0 | valid |
| 1 | system page (address is a bus address, not VRAM) |
| 2 | snooped |
| 5 | readable |
| 6 | writable |
| 11:7 | fragment size: 0 = 4 KiB, 4 = 64 KiB, 6 = 256 KiB |
| 63:12 | page address |

### 9.3 Per-process address spaces (Cayman and later)

Each client that sets the "use VM" flag gets a two-level page table:

- Page directory: one 8-byte entry per block of `2^block_size` pages, so `max_pfn >> block_size` entries, rounded up to a GPU page.
  A directory entry is the VRAM address of a page table OR-ed with the valid bit. Page tables hold `2^block_size` 8-byte entries each
  and are allocated in VRAM on first use. Both are aligned to min(32768, page-table size).
- Directory and tables are filled by the GPU itself: an IB of at most a few hundred words on the DMA ring writes the entries (the
  family code supplies three primitives: copy entries from the GART table, write explicit entries, and "set pages" with a start
  address and an increment). New tables are cleared with a set-pages of zero.
- Choice of primitive: when the flags have valid, system, readable and writable all set, the entries equal the GART's, so copy them
  from the GART table at `gart table address + (address >> 12) * 8`; else for system pages or for fewer than 3 entries write explicit
  entries; else use set-pages.
- Entry flags of a mapping: readable and writable come from the user's request (writable is dropped for a read-only user-pointer
  buffer); valid is set when the buffer is in VRAM or GTT; system is set for GTT; snooped is set for GTT buffers that are neither
  write-combined nor uncached.
- Large fragments: for runs of non-system, valid entries, the middle part whose entry addresses are aligned to the fragment size
  gets the fragment field: 64 KiB fragments (entry-address alignment 0x80 bytes, i.e. 16 entries) on all chips, except Cayman and
  Aruba which use 256 KiB fragments (alignment 0x200 bytes, 64 entries). The unaligned head and tail are written as 4 KiB entries.
- Addresses of system pages are passed through the GART shadow to get bus addresses; VRAM addresses get the VRAM base offset added.
- The first 8 MiB of every VM are reserved; the kernel maps its IB pool at 1 MiB inside it. User mappings start at 8 MiB.
- There are 16 hardware contexts (VM IDs); ID 0 is the GART context. Before each submission a VM needs an ID on that ring: keep the
  old ID if it is still the last user; else take a free one; else take the one whose last use is the oldest fence (prefer one last
  used on the same ring) and wait for that fence. After an ID change, or when page tables changed since the last flush, emit the
  family "VM flush" packet (writes the page-directory address into the context's register and invalidates its TLB).
- The page directory address can change (it is an evictable buffer); compare it before each submission and re-emit the flush.

### 9.4 Buffer placement rules

- Domains: CPU 1, GTT 2, VRAM 4. A buffer can be pinned (frame buffers, cursors, rings, tables) or movable.
- Buffers referenced by a UVD command stream must lie in the same 256 MiB segment as the UVD firmware buffer (section 13.1); the
  first relocation of a UVD stream (all of them on AGP, RS780 and RS880) is forced into VRAM.
- The IB pool is 16 * 64 KiB with 256-byte alignment, in GTT (write-combined mapping on Bonaire and later).
- Moves between VRAM and GTT use the family copy routine (blit, CP DMA or the DMA ring; see the family documents).

## 10. Command submission

### 10.1 Rings

| Index | Ring | Present on |
|---|---|---|
| 0 | graphics CP | all |
| 1 | CP1 (compute) | Cayman and later |
| 2 | CP2 (compute) | Cayman and later |
| 3 | DMA 0 | R600 and later |
| 4 | DMA 1 | Cayman and later |
| 5 | UVD | chips with UVD |
| 6 | VCE 1 | chips with VCE |
| 7 | VCE 2 | chips with VCE |

A ring is a buffer of 32-bit words in GTT, page aligned, with a power-of-two size. The pointer mask is `size_in_words - 1`. The chip
owns the read pointer (a register, mirrored into the write-back page where available); the host owns the write pointer register.
The register addresses, the no-op word and the alignment are family specific.

- Free words: `(rptr + size_in_words - wptr) AND mask`; a result of 0 means the ring is empty and all words are free. At most
  `free - 1` words may be written, so that wptr never catches up with rptr.
- To emit: round the request up to the ring's alignment (in words). If there is not enough room, wait for the next fence on that
  ring and re-read the read pointer.
- To commit: optionally emit the family "flush HDP cache" packet, pad with no-op words up to the alignment, issue a memory barrier,
  then (when the HDP flush is done by register instead) do it, and write the write pointer register (or doorbell). Read the register
  back where the family requires it.
- To undo an emission that was not committed, reset the software write pointer to the saved value.
- Lockup test: remember the read pointer and a time stamp whenever it changes; the ring is hung if it has not changed for the
  lockup timeout while fences are outstanding.

### 10.2 Indirect buffers

A kernel IB is a piece of the IB pool. Its GPU address is the pool address plus the offset; inside a VM it is
`1 MiB + offset` (the pool is mapped at the same place in every VM). The maximum IB size in a VM is 65536 words.

Scheduling an IB on a ring:

1. Reserve `64 + 4 * 8` words on the ring (room for semaphores, the flush, the IB call and the fence).
2. If the IB belongs to a VM, get a VM ID (9.3).
3. Synchronize with the other rings (10.4).
4. Emit the VM flush if needed.
5. If there is a constant-engine IB (Tahiti and later), emit its call first.
6. Emit the family "call IB" packet with address and length.
7. Emit a fence (10.3), commit the ring.

### 10.3 Fences

Each ring has a 64-bit sequence counter. A fence takes the next number; the hardware only stores the low 32 bits. The family fence
packet makes the chip write the number to the ring's fence slot (write-back page offset 3072 + 4*ring, or a scratch register when
write-back is off) and raise the software interrupt of that ring. The UVD ring keeps its fence word inside the UVD firmware buffer, at
the firmware size rounded up to 8 bytes.

Reading: take the 32-bit value and put the upper 32 bits of the last known 64-bit value above it; if the result is smaller than the
last known value, use the upper 32 bits of the last emitted number instead; if the result is then beyond the last emitted number, the
value is stale and the last known value stands. Everything up to that number is complete. The fence slot is the write-back event
slot when "event" fences are used (R600 and later) or the ring cannot write scratch registers; otherwise a CP scratch register (its
write-back mirror at offset `4 * scratch index` is read when write-back is on).

Waiting: enable the ring's software interrupt, sleep; a periodic check every half second covers lost interrupts. If nothing
progresses and the ring is locked up, mark the device as needing a reset, wake all waiters and return "deadlock" so that the caller
runs the reset of 7.5.

### 10.4 Cross-ring synchronization

When an IB depends on a fence of another ring: if the hardware has semaphores (R600-class "MEM_SEMAPHORE" packets, Cayman and later
in practice) allocate an 8-byte semaphore word in GTT, emit a "signal" on the other ring (16 words reserved there) followed by a
commit, and emit a "wait" on this ring. If either emission fails, or semaphores are disabled, wait for the fence on the CPU instead.
Only the latest needed fence per ring is tracked (4 sync slots).

### 10.5 The submission request (command-stream checking)

A submission is a list of chunks. Each chunk has an ID, a length in words and a pointer to the data.

| Chunk ID | Content |
|---|---|
| 1 RELOCS | relocation entries, 4 words each: buffer handle, read domains, write domain, flags |
| 2 IB | the command words |
| 3 FLAGS | word 0: flags (1 keep tiling flags, 2 use VM, 4 end of frame); word 1: ring; word 2: priority (signed) |
| 4 CONST_IB | constant-engine commands (Tahiti and later, VM only) |

Ring selection from the FLAGS chunk (default graphics):

| Ring value | Ring used |
|---|---|
| 0 GFX | graphics CP |
| 1 COMPUTE | Tahiti and later: CP1 if priority > 0, else CP2; older chips: graphics CP |
| 2 DMA | Cayman and later: DMA 0 if priority > 0, else DMA 1; RV770 and later: DMA 0; older: rejected |
| 3 UVD | UVD ring |
| 4 VCE | VCE ring 1 |

Rules:

1. A submission without the VM flag is only accepted on chips whose family has a command checker; with the VM flag it is only
   accepted on Cayman and later with VM support, and then the checker is the lighter "VM" checker of the family.
2. Relocations: the buffer priority is `(flags AND 0xf) * 2 + (1 if written)`; 32 is reserved for forced placements. The domain
   used is the write domain if non-zero, else the read domains; if it contains the CPU bit the submission is rejected. That domain is
   preferred; if it is exactly VRAM, GTT is also allowed. User-pointer buffers must have GTT in that domain and are then placed only in
   GTT. Buffers exported through dma-buf may not be placed in VRAM (rejected if nothing else is allowed). On the UVD ring the first
   relocation (the message buffer), and all of them on AGP boards and on RS780/RS880, are forced into VRAM at priority 32.
3. Validate (move and reserve) all buffers, highest priority first; in a VM also the page directory and page tables.
4. Without VM: run the family checker over the IB. It parses packets, checks every register write and every address against the
   bounds of the referenced buffer, and patches GPU addresses into the stream.
5. With VM: update the page directory, clear mappings of freed buffers, update the mapping of the IB pool and of every referenced
   buffer, then run the VM checker (it only rejects privileged packets and registers; addresses are virtual and need no patching).
6. Copy the checked stream into a kernel IB, schedule it, attach the fence to all buffers.
7. A "deadlock" result triggers a GPU reset and the submission is restarted by the caller.

Packet header parsing (common to all CP generations):

| Bits 31:30 | Type | Fields |
|---|---|---|
| 0 | register write | count - 1 in bits 29:16; R100 to R500: register = bits 12:0 * 4, bit 15 = write all values to the same register; R600 and later: register = bits 15:0 * 4 |
| 2 | filler | no payload (count treated as -1) |
| 3 | command | count - 1 in bits 29:16, opcode in bits 15:8 |

Type 1 packets are rejected. The packet occupies `count + 2` words.

Relocation reference: where a packet needs a buffer address, the next packet in the stream must be a type-3 NOP (opcode 0x10) with
one payload word that is the offset, in words, of the relocation entry inside the RELOCS chunk (so entry number = value / 4). The
checker replaces address fields with the validated GPU offset of that buffer. In the legacy "no memory manager" path the address is
taken from the relocation entry itself: word 0 is the low part and word 3 the high part of the offset.

### 10.6 Ring and IB tests

Run after every start, resume and reset:

- Ring test (family specific): write a known value into a scratch register through the ring and poll for it (up to 100000 µs).
- IB test: submit a small IB that does the same through an IB and wait up to 1 s for its fence.
- UVD ring test: section 13.1. VCE ring test: emit one END command and wait for the read pointer to move.

## 11. Rendering and compute state

Not in scope; see the family documents. The common code only needs these facts about the 3D pipeline:

- The tiling configuration, pipe counts, backend map and shader-engine counts that each family computes at start are reported to
  user space through the INFO request (section 17).
- Tahiti and later keep a 32-entry tile mode array and Bonaire and later a 16-entry macro-tile array; the display code reads them to
  program scan-out of tiled frame buffers (section 12.6).

## 12. Display

### 12.1 Model

- CRTC: timing generator plus one graphics surface, a cursor and a colour lookup table (LUT).
- Encoder: DAC, TMDS/LVDS transmitter, digital encoder (DIG) plus UNIPHY transmitter, or an external encoder chip behind DVO or DP.
- Connector: described by the BIOS object tables (ATOM) or the COMBIOS connector table, with its DDC line, hot-plug pin and, for
  shared connectors, an I2C-controlled router (mux).
- Pixel PLLs: two (P1PLL, P2PLL) up to DCE3; from DCE4 also a display-engine PLL (DCPLL) for the DisplayPort reference clock; later a
  third PLL (PPLL0) and external clock inputs.

Limits: maximum frame-buffer size 4096 x 4096 on legacy chips, 8192 x 8192 on AVIVO, 16384 x 16384 from DCE5. Cursor 64 x 64 (128 x 128
from Bonaire). The vertical blank counter is 21 bits wide on legacy chips and 24 bits on AVIVO and later.

On legacy chips the driver writes the CRTC, PLL and encoder registers itself. On AVIVO and later it executes ATOM command tables for
timing, PLLs, scaling and encoders, and writes the surface, LUT, cursor and flip registers itself. The table argument structures are
in [AtomBios.md](AtomBios.md); the tables and the values passed are listed below.

### 12.2 Pixel PLL limits and divider search

Limits come from the BIOS (ATOM firmware-info table or COMBIOS PLL block): reference frequency, reference divider, input range, VCO
output range, and on ATOM the LCD-specific VCO range. All frequencies are in units of 10 kHz. Fallback when the BIOS has no table:
reference 27.00 MHz (14.32 MHz on IGP), reference divider from the PLL's reference-divider register (12 if that reads below 2), VCO
range 200 to 500 MHz with input 1 to 13.5 MHz on R420 and later, else VCO 125 to 350 MHz with input 0.4 to 5 MHz.

Divider ranges:

| PLL | Post divider | Reference divider | Feedback divider | Fractional feedback |
|---|---|---|---|---|
| P1PLL legacy | 1 to 16 | 2 to 0x3ff | 4 to 0x7ff | none |
| P2PLL legacy | 1 to 12 | 2 to 0x3ff | 4 to 0x7ff | none |
| P1PLL/P2PLL AVIVO | 2 to 0x7f | 2 to 0x3ff | 4 to 0x7ff | 0 to 9 (tenths) |
| DCPLL | 2 to 0x7f | 2 to 0x3ff | 4 to 0xfff | 0 to 9 |
| SPLL, MPLL (legacy engine/memory) | 1 | 2 to 0xff | 4 to 0xff | none |

Output frequency: `f = reference * (feedback + frac/10) / (reference_divider * post_divider)`.

**AVIVO search** (RS600 and later). Input: the wanted pixel clock `freq` in kHz. All arithmetic is unsigned integer arithmetic
(divisions truncate).

1. Working unit: with the "fractional feedback" flag the target is `freq` (units of 1 kHz, i.e. tenths of the 10 kHz unit) and the
   feedback limits and VCO limits are multiplied by 10; without it the target is `freq / 10` (units of 10 kHz).
2. Reference divider range: minimum = the BIOS reference divider with the "use reference divider" flag, else the PLL minimum. Maximum
   = the BIOS reference divider if both "fractional feedback" and "use reference divider" are set; else `min(limit, 7)` with "prefer
   minimum M over maximum P" (an RS880 fix); else the PLL maximum.
3. Post divider range: with "use post divider" both ends are the given post divider. Otherwise take the VCO range (the LCD VCO range
   with the "is LCD" flag): minimum = `vco_min / target`, plus 1 if `target * minimum < vco_min`, raised to the PLL minimum;
   maximum = `vco_max / target`, minus 1 if `target * maximum > vco_max`, lowered to the PLL maximum.
4. Ratio: `nom = target`, `den = reference frequency`; divide both by their greatest common divisor; if `nom` is below the feedback
   minimum multiply both by `ceil(fb_min / nom)`; then if `den` is below the post divider minimum multiply both by
   `ceil(post_min / den)`.
5. For each post divider from the minimum up to the maximum: `rmax = clamp(100 / post_div, 1, ref_div_max)`;
   `ref_div = clamp(den / post_div, 1, rmax)`; `fb_div = round(nom * ref_div * post_div / den)`; if `fb_div` exceeds the feedback
   maximum, set `ref_div = ref_div * fb_max / fb_div` and `fb_div = fb_max`. Error = `|target - reference * fb_div / (ref_div *
   post_div)|`. Keep the post divider with the smallest error; on equal error the later (larger) one wins, except with "prefer
   minimum M over maximum P", where the first (smaller) one is kept. The initial choice before the loop is the minimum post divider
   with that flag, else the maximum.
6. Recompute `ref_div` and `fb_div` for the chosen post divider as in step 5, then apply the ratio step 4 to the pair
   (`fb_div : ref_div`) with the feedback minimum and the reference divider minimum as the lower bounds.
7. Fractional feedback only: if `fb_div mod 10` is not 0, the feedback minimum becomes `max(fb_min, (9 - fb_div mod 10) * 20 + 50)`;
   if `fb_div` is below it, multiply `fb_div` and `ref_div` by `ceil(minimum / fb_div)` (this keeps small fractional dividers away,
   because they cause jitter). Then the integer feedback divider is `fb_div / 10` and the fraction `fb_div mod 10`.
8. The resulting clock (10 kHz units) is `(reference * fb * 10 + reference * frac) / (ref_div * post_div * 10)`.

**Legacy search** (before RS600; on AVIVO only when the legacy search is selected). The target is `freq * 1000` (Hz, `freq` in kHz);
the reference frequency (10 kHz units) is scaled by 10000 so that candidate clocks are in Hz too, and the error thresholds below are in
Hz. VCO values stay in 10 kHz units.

1. VCO range: the PLL output range (the LCD range with "is LCD"), with the lower bound capped at 64800 (648 MHz).
2. Reference divider range: with "use reference divider" both ends are the BIOS value. Otherwise binary-search the PLL range
   (`mid = (min + max) / 2`; if `reference / mid` is below the input minimum, `max = mid`; above the input maximum, `min = mid`;
   else stop) while `min < max - 1`.
3. Post divider range: with "use post divider" both ends are the given post divider. Fractional feedback range 0..9 with the
   "fractional feedback" flag, else 0..0.
4. For each post divider from the maximum down to the minimum, skip odd values with "no odd post divider", and with the "legacy"
   flag skip 5, 7, 9, 10, 11, 13, 14 and 15 (the legacy PLL cannot divide by them). For each reference divider in its range whose
   PLL input `reference / ref_div` lies inside the input range: binary-search the feedback divider over `[fb_min, fb_max + 1)`.
   For each probe, `vco = reference * fb / ref_div`; below the VCO minimum go up, above the maximum go down. Otherwise
   binary-search the fraction over `[frac_min, frac_max + 1)`: `current = (reference * 10000 * fb + reference * 1000 * frac) /
   (ref_div * post_div)`; error = `|current - target|`, or "infinite" when the "prefer closest lower" flag is set and `current` is
   above the target. Move the search up when `current` is below the target, else down.
5. Candidate acceptance: with no preferred VCO (`best_vco = 0`), take it when its error is smaller than the best. With a preferred
   VCO, take it when its error is more than 100 below the best error (and the best error is above 100), or when the two errors are
   within 100 of each other and its VCO is closer to the preferred VCO. Otherwise, when `current` equals the target exactly: take it
   if nothing was taken yet, or if one of the flags "prefer low / high reference divider", "prefer low / high feedback divider",
   "prefer low / high post divider" favours it over the current best.
6. Result: dot clock `best / 10000`, and the chosen feedback, fraction, reference and post dividers.

Legacy post divider encoding in the PLL divider register (bits 18:16):

| Divider | 1 | 2 | 4 | 8 | 3 | 16 | 6 | 12 |
|---|---|---|---|---|---|---|---|---|
| Code | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 |

### 12.3 Legacy CRTC programming (before RS600)

Timing registers for a mode (CRTC 1 at 0x0200 to 0x020c, CRTC 2 at 0x0300 to 0x030c):

| Register | Packing |
|---|---|
| CRTC_H_TOTAL_DISP | bits 9:0 = htotal/8 - 1; bits 24:16 = hdisplay/8 - 1 |
| CRTC_H_SYNC_STRT_WID | bits 12:0 = hsync start - 8 (in pixels; bits 12:3 character, 2:0 pixel); bits 21:16 = sync width / 8 (0 becomes 1); bit 23 = negative polarity |
| CRTC_V_TOTAL_DISP | bits 15:0 = vtotal - 1; bits 31:16 = vdisplay - 1 |
| CRTC_V_SYNC_STRT_WID | bits 11:0 = vsync start - 1; bits 20:16 = sync width in lines (0 becomes 1); bit 23 = negative polarity |

The KMS driver subtracts a flat 8 from the horizontal sync start for every pixel format. radeonfb instead adds a per-depth correction
after subtracting 8; the mainline KMS driver does not, and is what this document follows
([RadeonKmsCore.LegacyDisplay.md](RadeonKmsCore.LegacyDisplay.md) section 1 gives both).
CRTC_GEN_CNTL: bits 11:8 pixel format (2 = 8 bpp, 3 = 15, 4 = 16, 5 = 24, 6 = 32), CRTC_EN 0x02000000, EXT_DISP_EN 0x01000000,
DISP_REQ_EN_B 0x04000000, DBL_SCAN 0x1, INTERLACE 0x2, CSYNC 0x10. CRTC2_GEN_CNTL uses the same format codes with its own bit
positions (VSYNC_DIS 0x20000000, HSYNC_DIS 0x10000000, CSYNC 0x08000000, DISP_DIS 0x00800000). The full mode-set and DPMS bit lists
are in the LegacyDisplay companion, section 1.

Surface base (full arithmetic in the LegacyDisplay companion, section 2):

1. The buffer must lie in the first 128 MiB of VRAM. DISPLAY_BASE_ADDR (CRTC 2: DISPLAY2_BASE_ADDR) = VRAM start in the GPU address
   space.
2. CRTC_PITCH = pitch in units of 8 pixels, in bits 10:0, repeated in bits 26:16.
3. CRTC_OFFSET = byte offset of the first visible pixel from VRAM start, aligned down to 8 bytes. Tiled on R300-class chips: x | y << 16
   into CRTC_TILE_X0_Y0 and the base rounded down to 2 KiB. Tiled on older chips: with s = bits per pixel >> 4, add
   (((y >> 3) * pitch + x) >> (8 - s)) << 11, plus ((x << s) mod 256) + ((y mod 8) << 8), and put y mod 16 in the low bits of
   CRTC_OFFSET_CNTL.
4. CRTC_OFFSET_CNTL: 0x10000000, plus on R300-class chips X_Y_MODE_EN, MICRO_TILE_BUFFER_DIS and MACRO_TILE_EN, or on older chips
   TILE_EN, for a macro-tiled surface. Micro-tiled surfaces cannot be scanned out.

LUT load: select the CRTC with the palette-access bit of DAC_CNTL2 (bit 5 = CRTC 2), write 0 as a byte to PALETTE_INDEX, then write
256 words to PALETTE_30_DATA, each `red[15:6] << 20 | green[15:6] << 10 | blue[15:6]`.

Pixel PLL programming (PLL-indexed registers; P1PLL shown, P2PLL has the same sequence with its own registers 0x2a to 0x2d):

1. Compute the dividers (12.2). Pick the PLL gain from `vco = reference * feedback / reference_divider` (10 kHz units): >= 30000
   (300 MHz) → 7, >= 18000 (180 MHz) → 4, else 1 (also 1 when the reference divider is 0).
2. Mobile chips only: if PPLL_REF_DIV bits 9:0 and PPLL_DIV_3 bits 18:16 and 10:0 already hold the new values, just select divider set
   3 in CLOCK_CNTL_INDEX (bits 9:8 = 3) and stop (reprogramming identical values blanks some panels).
3. VCLK_ECP_CNTL (PLL 0x08) bits 1:0 = 0 (pixel clock from the CPU clock, so the CRTC keeps running).
4. PPLL_CNTL (PLL 0x02): set bit 0 (reset), bit 16 (atomic-update enable) and bit 17 (VGA atomic-update enable) and write the gain
   into bits 13:11, in one read-modify-write.
5. CLOCK_CNTL_INDEX bits 9:8 = 3 (select divider set 3), followed by the PLL errata of 6.2.
6. PPLL_REF_DIV (PLL 0x03): on R300-class chips and on RS300, RS400 and RS480 the reference divider goes into bits 27:18 (if the value
   being restored already has bits in that field, it is written as a whole instead); on other chips into bits 9:0.
7. PPLL_DIV_3 (PLL 0x07): feedback divider into bits 10:0, then the post divider code (table below) into bits 18:16.
8. Atomic update: wait until bit 15 of PPLL_REF_DIV reads 0, set bit 15, then poll at most 10000 times until it reads 0 again. The
   first wait is unbounded in the KMS driver and in radeonfb; radeonfb notes that on some R300 revisions the bit never clears, and
   aty128fb (Rage 128) bounds both waits at 10 ms and continues. Bound the first wait the same way.
9. HTOTAL_CNTL (PLL 0x09; P2PLL: HTOTAL2_CNTL) = `htotal AND 7` (0 when a COMBIOS LVDS panel supplies its own dividers; TV-out
   computes its own value).
10. PPLL_CNTL: clear bits 0, 1 (sleep), 16 and 17.
11. Wait 50 ms for the PLL to lock, then VCLK_ECP_CNTL bits 1:0 = 3 (pixel clock from the PPLL).

Panel scaling (RMX, CRTC 1 only): FP_HORZ_STRETCH and FP_VERT_STRETCH hold the panel size and a fixed-point ratio (4096 = 1.0).
Horizontal ratio = ((source_width + inc) * 4096) / panel_width + 1, where inc is the hardware's AUTO_RATIO_INC bit; vertical likewise
with 12 bits. In centre mode the stretch is off, the auto-centre bits of CRTC_MORE_CNTL are set and the FP timing registers carry the
blanking widths. The LegacyDisplay companion, section 3, has every field and step; section 4 has the P2PLL sequence.

### 12.4 Legacy encoders (before RS600)

All sequences read-modify-write the named registers. The register-level steps, with every bit value, are in
[RadeonKmsCore.LegacyDisplay.md](RadeonKmsCore.LegacyDisplay.md); this is the summary.

- **LVDS on**: DISP_PWR_MAN set AUTO_PWRUP_EN; LVDS_PLL_CNTL set LVDS_PLL_EN, wait 1 ms, clear LVDS_PLL_RESET; LVDS_GEN_CNTL clear
  "display disable", set "on", "enable", "digital on", "backlight on" and the backlight level (bits 15:8); wait the panel power delay
  (BIOS, default 2000 ms); write. **Off**: clear PIXCLK_LVDS_ALWAYS_ONb in PIXCLKS_CNTL, set "display disable", write, clear "on",
  "backlight on", "enable", "digital on", wait, write, restore PIXCLKS_CNTL, wait again (companion section 5).
- **LVDS mode set**: LVDS_PLL_CNTL clear enable; power-sequence delays into LVDS_SS_GEN_CNTL; LVDS_GEN_CNTL = BIOS panel value with
  "display disable" set; CRTC routing through the LVDS_PLL_CNTL source field on R300 class, LVDS_GEN_CNTL SEL_CRTC2 before.
- **Primary DAC**: on = CRTC_EXT_CNTL "CRT on", clear power-down in DAC_CNTL and DAC_MACRO_CNTL; off is the reverse; mode set selects
  the CRTC (DISP_OUTPUT_CNTL on R200 and R300 class, DAC_CNTL2 before) and sets the 8-bit, VGA-address and mask bits (section 6).
- **Primary DAC load detection**: force constant data (0x1b6 on R300 class, 0x1ac on RV100, RV200, RS100, RS200, RV250, RV280 and
  RS300, 0x180 otherwise) through DAC_EXT_CNTL,
  enable the comparator, wait 2 ms, read DAC_CNTL bit 7. RN50 always reports a monitor.
- **Internal TMDS (DVI)**: FP_GEN_CNTL FPON and TMDS_EN; mode set writes TMDS_PLL_CNTL from the BIOS table of (frequency limit,
  value) pairs, taking the first entry whose limit is above the pixel clock (in 10 kHz units; a zero limit ends the table), with the
  R300/RV280 merge rule and the RV280 bit-22 inversion; clears TMDS_PLLRST; sets the panel format and source bits (section 8.1).
- **External TMDS / DVO**: FP2_GEN_CNTL "on", "DVO enable", "blank" clear; the external transmitter is initialised from the COMBIOS
  script or the built-in SiI 164 sequence (section 8.2). Quirk: device 0x4850 with subsystem 1028:2001 must not get PAD_FLOP_EN.
- **TV DAC**: power bits in TV_DAC_CNTL (R420, R423 and RV410 use different bits), source selection in DISP_OUTPUT_CNTL (R300 class),
  DISP_TV_OUT_CNTL (R200 and later) or DISP_HW_DEBUG (older), CRT2 "on" in CRTC2_GEN_CNTL for a CRT (section 7). Load detection for a
  CRT and for a TV, and the R200 external-DAC probe, are in section 7.1.
- **TV-out** (RV100 and later, not R200): 800x600 only, four timing sets by standard and reference clock, its own TV PLL, code tables
  loaded through a host FIFO; companion section 9.

### 12.5 ATOM command tables used for display (RS600 and later)

Tables are called by name through the master command table. Arguments are little-endian structures; the version of each table (frev,
crev) is read from its header and selects the structure variant.

| Table | When | Main arguments |
|---|---|---|
| EnableCRTC | DPMS on/off | CRTC id, enable |
| EnableCRTCMemReq | DPMS on/off, DCE3 up to before DCE6 | CRTC id, enable |
| BlankCRTC | DPMS | CRTC id, blank on/off (on DCE8 set bit 0 of the CRTC's VGA control register before and restore after) |
| EnableDispPowerGating | DCE6 and later, CRTC prepare/disable | CRTC id, enable/disable |
| UpdateCRTC_DoubleBufferRegisters | around mode set | CRTC id, lock/unlock |
| SetCRTC_UsingDTDTiming | mode set | active sizes, blanking times, sync offsets and widths, borders, flags, CRTC id |
| SetCRTC_Timing | mode set, pre-DCE3 path | totals, display, sync start/width, overscan, flags, CRTC id |
| SetCRTC_OverScan | mode set | left, right, top, bottom borders, CRTC id |
| EnableScaler | mode set | scaler id, mode (disable, centre, expansion, multi-tap for TV), TV standard |
| AdjustDisplayPll | before PLL set-up | pixel clock, transmitter id, encoder mode, flags; returns adjusted clock and forced dividers |
| SetPixelClock | PLL set-up | pixel clock or dividers, PLL id, CRTC id, encoder id and mode, flags |
| EnableSpreadSpectrumOnPPLL | PLL set-up | PLL id, percentage, type, step, delay, range or amount/step |
| SelectCRTC_Source | encoder prepare | CRTC id, device or encoder id, encoder mode |
| DAC1EncoderControl, DAC2EncoderControl | DAC | pixel clock, standard (PS2, NTSC, PAL, CV), action |
| TVEncoderControl | TV | standard, pixel clock, action |
| DVOEncoderControl | DVO | pixel clock, device, action, configuration |
| LVDSEncoderControl, TMDS1/TMDS2EncoderControl, LVTMAEncoderControl | pre-DIG digital outputs | pixel clock, misc bits (dual link, 888 colour, coherent, spatial/temporal dither), action |
| DIG1EncoderControl, DIG2EncoderControl, DIGxEncoderControl | DIG encoders | pixel clock, encoder mode, lane count, link rate bits, bits per colour, action, HPD id, panel mode |
| UNIPHYTransmitterControl, LVTMATransmitterControl, DIG1/DIG2TransmitterControl, DVOOutputControl | transmitters | pixel clock or (lane select, voltage swing, pre-emphasis), action, PHY id, link A/B, clock source, coherent, lane count, HPD |
| ExternalEncoderControl | external DP bridges and encoders | pixel clock, action, lane count, link rate, bits per colour, encoder mode |
| LCD1OutputControl and other OutputControl tables | pre-DIG DPMS, backlight | action |
| DAC_LoadDetection | analog detect | device mask, DAC id, misc |
| EnableYUV | TV/CV | enable, CRTC id |
| DPEncoderService | DP | link rate, lane count, action (get sink type etc.) |
| ProcessAuxChannelTransaction | DP AUX | request offset, reply offset, channel id, delay, HPD id |
| ProcessI2cChannelTransaction | hardware I2C from DCE3 | see 12.11 |
| ASIC_Init and the init tables | post | default engine and memory clock |

Before a group of table calls that reprogram a CRTC, the BIOS scratch registers are marked so that the BIOS does not touch the
outputs (bit in BIOS_6_SCRATCH; "lock" semantics), and the connected/active device bits in BIOS_0, BIOS_3 and BIOS_5 scratch are kept
up to date after detection and DPMS. The backlight level lives in a byte field of BIOS_2_SCRATCH.

### 12.6 AVIVO and DCE CRTC programming

Mode set order for one CRTC:

1. Prepare: on DCE6 and later disable power gating for the CRTC (EnableDispPowerGating), lock the double-buffered registers, DPMS off.
2. Pick a PLL (12.7) and program it (12.8).
3. Timing: SetCRTC_UsingDTDTiming; on chips before DCE3 additionally SetCRTC_Timing. Horizontal/vertical borders from underscan go
   into the blanking and overscan arguments.
4. Surface base (below).
5. SetCRTC_OverScan and EnableScaler (12.9).
6. Restore the cursor, commit: DPMS on, unlock.

DPMS on: EnableCRTC(on), EnableCRTCMemReq(on) where it exists, BlankCRTC(off), then reload the LUT. DPMS off: BlankCRTC(on),
EnableCRTCMemReq(off), EnableCRTC(off). Disabling a CRTC also turns its PLL off through SetPixelClock with a zero clock, unless
another enabled CRTC shares the PLL; PPLL0 is only turned off on Aruba, Kaveri, Bonaire and Hawaii; power gating is enabled again on
DCE6 and later.

**Surface base, DCE4 and later** (per-CRTC registers at the CRTC offset):

1. Format and control word for GRPH_CONTROL, swap word for GRPH_SWAP_CONTROL. GRPH_CONTROL fields: depth bits 1:0 (0 = 8 bpp,
   1 = 16 bpp, 2 = 32 bpp); number of banks bits 3:2 (0..3 = 2, 4, 8, 16 banks); bank width bits 7:6; format bits 10:8; bank height
   bits 12:11; tile split bits 15:13 (0..6 = 64 B .. 4 KiB); macro-tile aspect bits 19:18; array mode bits 22:20 (0 linear general,
   1 linear aligned, 2 1D tiled thin, 4 2D tiled thin); pipe configuration bits 28:24 (SI and CIK; 4 = P4_8x16, 10 = P8_32x32_8x16);
   micro-tile mode bits 31:29 (CIK; 0 = display). GRPH_SWAP_CONTROL: endian swap bits 1:0 (0 none, 1 8-in-16, 2 8-in-32, 3 8-in-64),
   red crossbar bits 5:4 and blue crossbar bits 9:8 (2 selects the other colour, i.e. swaps red and blue).

   | Frame-buffer format | Depth | Format code (bits 10:8) | Notes |
   |---|---|---|---|
   | 8-bit indexed | 0 | 0 (indexed) | |
   | 16-bit ARGB/XRGB 4444 | 1 | 2 | |
   | 16-bit ARGB/XRGB 1555 | 1 | 0 | |
   | 16-bit BGRA/BGRX 5551 | 1 | 5 | |
   | 16-bit RGB565 | 1 | 1 | |
   | 32-bit ARGB/XRGB 8888 | 2 | 0 | |
   | 32-bit ARGB/XRGB 2101010 | 2 | 1 | set the 10-bit LUT bypass |
   | 32-bit BGRA/BGRX 1010102 | 2 | 4 | set the 10-bit LUT bypass |
   | ABGR/XBGR variants of the above | as the ARGB case | as the ARGB case | red and blue crossbars = 2 |

   Format codes 3 (AI88) and 4 (MONO16) also exist for 16 bpp but are not used for scan-out. On big-endian hosts the endian-swap
   field is 1 (8-in-16) for 16 bpp and 2 (8-in-32) for 32 bpp; it is 0 for 8 bpp. The 10-bit LUT bypass is bit 8 of
   GRPH_LUT_10BIT_BYPASS_CONTROL (0x6808 + CRTC offset) on DCE4 and later; it is written for every mode set (set or cleared).
2. Tiling: for a 2D-tiled surface (array mode 4) fill bank width, bank height, macro-tile aspect and tile split from the buffer's
   tiling flags, and the number of banks as follows. Evergreen and Cayman: from the chip's tile configuration bits 7:4 (0 → 4 banks,
   1 → 8, 2 → 16). Tahiti to Hainan: bits 21:20 of tile mode array entry 10 for 8 bpp, entry 11 (2D scan-out 16 bpp) for 16 bpp, entry
   12 (2D scan-out 32 bpp) otherwise. Bonaire and later: `tile_bytes = min(64 << tile_split, 64 * bytes per pixel)`; the entry index
   is `log2(tile_bytes / 64)` (must stay below 16); the bank count is bits 7:6 of that macro-tile mode array entry. For 1D tiling use
   array mode 2; a linear surface leaves the field 0 (linear general). On Tahiti/Pitcairn the pipe configuration is
   P8_32x32_8x16, on Verde, Oland and Hainan P4_8x16; on Bonaire and later it is bits 10:6 of tile mode array entry 10, and the micro-tile mode is display.
3. Write, in this order: the CRTC's VGA control register = 0; GRPH_FLIP_CONTROL = 0 (flip at vertical retrace);
   GRPH_PRIMARY_SURFACE_ADDRESS_HIGH and
   GRPH_SECONDARY_SURFACE_ADDRESS_HIGH = address bits 39:32 (bits 7:0); GRPH_PRIMARY_SURFACE_ADDRESS and GRPH_SECONDARY_SURFACE_ADDRESS
   = address bits 31:8 in bits 31:8; GRPH_CONTROL; GRPH_SWAP_CONTROL; the 10-bit LUT bypass bit; GRPH_SURFACE_OFFSET_X = 0,
   GRPH_SURFACE_OFFSET_Y = 0; GRPH_X_START = 0, GRPH_Y_START = 0; GRPH_X_END = frame-buffer width, GRPH_Y_END = frame-buffer height;
   GRPH_PITCH = pitch in pixels; GRPH_ENABLE = 1; DESKTOP_HEIGHT = frame-buffer height (on Bonaire and later the register is
   LB_DESKTOP_HEIGHT, 0x6b0c + CRTC offset; before that DESKTOP_HEIGHT 0x6b04); VIEWPORT_START = `(x AND NOT 3) << 16 | (y AND NOT 1)`;
   VIEWPORT_SIZE = `mode width << 16 | mode height` with the height rounded up to an even number (and then doubled for interlaced
   modes on Sea Islands); MASTER_UPDATE_MODE = 0 (update at vertical blank).

**Surface base, AVIVO (RS600 to RV7xx)**: same idea with the D1/D2 registers, in this order: D1VGA_CONTROL or D2VGA_CONTROL = 0;
D1GRPH_FLIP_CONTROL = 0; on RV770 and later the CRTC's primary and secondary address-high registers = address bits 39:32 (always
written); D1GRPH_PRIMARY_SURFACE_ADDRESS and D1GRPH_SECONDARY_SURFACE_ADDRESS = address bits 31:0; D1GRPH_CONTROL with depth bits
1:0 (0 = 8 bpp, 1 = 16, 2 = 32) and format bits 10:8 (16 bpp: 0 = 1555, 1 = 565, 2 = 4444; 32 bpp: 0 = 8888, 1 = 2101010) plus
tiling: R600 and later use the array-mode field at bits 22:20 (4 = 2D tiled thin for macro tiling, else 2 = 1D tiled thin for micro
tiling), earlier AVIVO chips set bit 21 (macro address mode) and bit 20 (tiled) independently; for ABGR/XBGR formats R5xx sets bit 16
(swap red and blue) while R600 and later use the crossbar fields of D1GRPH_SWAP_CONTROL (R600 and later only, which also carries the
big-endian swap); the 10-bit LUT bypass bit (bit 8) of D1GRPH_LUT_SEL for 2101010 formats; surface offsets, start, end, pitch, enable,
desktop height (frame-buffer height), viewport start and size as above (no interlace doubling); D1MODE_MASTER_UPDATE_MODE = 3 (take
the new surface only at the start of vertical blank).

**Page flip**. GRPH_FLIP_CONTROL bit 0 selects the moment the new address is taken: 0 = vertical retrace, 1 = horizontal retrace
(used for asynchronous flips).

- DCE4 and later (no lock): GRPH_FLIP_CONTROL = 1 for an asynchronous flip else 0; GRPH_PITCH = pitch in bytes / bytes per pixel;
  GRPH_PRIMARY_SURFACE_ADDRESS_HIGH = address bits 39:32; GRPH_PRIMARY_SURFACE_ADDRESS = address bits 31:0; read the address register
  back to post the writes. The flip is pending while bit 2 of GRPH_UPDATE (0x6844 + CRTC offset) is set.
- AVIVO (RS600 to RV7xx): read D1GRPH_UPDATE (0x6144 + CRTC offset) and set bit 16 (update lock); D1GRPH_FLIP_CONTROL as above;
  D1GRPH_PITCH; on RV770 and later the secondary and then the primary address-high register of that CRTC; the secondary and then the
  primary surface address (bits 31:0); poll D1GRPH_UPDATE bit 2 (update pending) up to the driver's time-out (100000 polls at 1 us)
  until it is set; then clear bit 16 again so the double-buffered registers latch inside the next blanking period.

The page-flip interrupt of the family code reports completion; the driver also checks the pending bit from the vertical-blank
handler.

**LUT load**:

- AVIVO: DC_LUTA_CONTROL (CRTC 2: LUT B, +0x800) = 0; black offsets (blue, green, red) = 0; white offsets = 0xffff;
  DC_LUT_RW_SELECT = CRTC id; DC_LUT_RW_MODE = 0; DC_LUT_WRITE_EN_MASK = 0x3f; DC_LUT_RW_INDEX = 0 (byte write); 256 writes to
  DC_LUT_30_COLOR with `red[15:6] << 20 | green[15:6] << 10 | blue[15:6]`; finally bit 0 of the CRTC's GRPH_LUT_SEL = CRTC id (selects
  LUT A for CRTC 1 and LUT B for CRTC 2).
- DCE4: the same with the per-CRTC registers: DC_LUT_CONTROL = 0, black offsets 0, white offsets 0xffff, DC_LUT_RW_MODE = 0,
  DC_LUT_WRITE_EN_MASK = 7, DC_LUT_RW_INDEX = 0, 256 writes to DC_LUT_30_COLOR.
- DCE5 and later (Cayman, SI, CIK): wait 10 ms first, then INPUT_CSC_CONTROL (0x68d4) = 0 (bypass for graphics, bits 1:0, and
  overlay, bits 5:4); PRESCALE_GRPH_CONTROL (0x68b4) and PRESCALE_OVL_CONTROL (0x68c4) = bit 4 (bypass); INPUT_GAMMA_CONTROL (0x6840) =
  0 (use the LUT for graphics bits 1:0 and overlay bits 5:4); load the LUT as for DCE4; DEGAMMA_CONTROL (0x6960) = 0 (bypass for
  graphics, overlay, icon and cursor, 2-bit fields at bits 1:0, 5:4, 9:8, 13:12); GAMUT_REMAP_CONTROL (0x6964) = 0 (bypass);
  REGAMMA_CONTROL (0x6a80) = 0 (bypass; graphics bits 2:0, overlay bits 6:4); OUTPUT_CSC_CONTROL (0x68f0) = the CRTC's output
  colour-space code in bits 2:0 (0 bypass, 1 TV RGB, 2 YCbCr 601, 3 YCbCr 709, 4 programmable coefficients, 5 shared matrix B) and 0
  (bypass) for overlay in bits 6:4; DENORM_CONTROL (0x6940) = 0; on DCE8 write ALPHA_CONTROL (0x6af0) = bit 1 (cursor alpha blend
  enable; bit 0 is the alpha round/truncate mode). All offsets are per CRTC.

  DENORM_CONTROL is not named in the radeon headers. The amdgpu register headers name it for DCE6 and DCE8 (`dce_6_0_d.h`,
  `dce_8_0_d.h`: DCP0 DENORM_CONTROL at dword 0x1a50, byte 0x6940): bits 2:0 DENORM_MODE, and on DCE8 bit 4 DENORM_14BIT_OUT. The
  DC display driver (`dce_transform.c`) gives the mode values: 0 unity (no change, used for 8 bpc and the value radeon writes), 1 x 63/64
  (6 bpc), 3 x 1023/1024 (10 bpc), 5 x 4095/4096 (12 bpc); the field scales the pipe's output to the panel's bit depth. No DCE5 header
  in the trees names the register; radeon writes it on DCE5 too, at the same offset.

**Scan-out position**: DCE4: CRTC_V_BLANK_START_END and CRTC_STATUS_POSITION at the CRTC offset; AVIVO: 0x6024 and 0x60a0 (+0x800 for
CRTC 2); the position register has the vertical count in bits 12:0 and the horizontal count in bits 28:16; blank start is in bits
12:0 and blank end in bits 28:16 of the blank register. Legacy: vertical total and display end from CRTC_V_TOTAL_DISP, current line
from bits 26:16 of CRTC_VLINE_CRNT_VLINE, and bit 0 of CRTC_STATUS says "in vertical blank".

### 12.7 Choosing a PLL

| Generation | Rule |
|---|---|
| before DCE4 | PLL = CRTC id (CRTC 1 uses P1PLL, CRTC 2 uses P2PLL) |
| DCE4, DCE5, DCE6 discrete | DP: no pixel PLL when the board has an external DP reference clock; else PPLL0 on DCE6, the DCPLL on DCE5, and on DCE4 a PPLL shared with another DP output if one exists. Non-DP: share a PPLL that another non-DP CRTC already runs at the same clock if one exists. Otherwise the first free of PPLL1, PPLL2 |
| DCE4.1 (Palm, Sumo, Sumo2) | DP with an external reference clock: none. Otherwise the first free of PPLL1, PPLL2 (no sharing) |
| DCE6.1 (Aruba) | UNIPHY A link A always uses PPLL2. Otherwise DP: none with an external clock, else share with another DP output; non-DP: share at equal clock; else the first free of PPLL0, PPLL1 |
| DCE8 | DP: none with an external clock, else share with another DP output; non-DP: share at equal clock. Otherwise the first free of PPLL2, PPLL1 on Kabini and Mullins, and of PPLL2, PPLL1, PPLL0 on the others |

"None" means the encoder is clocked from the external reference and SetPixelClock is called with the invalid PLL id. When no PLL is
free the mode set fails.

### 12.8 Programming a PLL through ATOM

1. Flags for the search (12.2), set in this order:
   - AVIVO and later: RS600, RS690, RS740: PREFER_CLOSEST_LOWER. DCE3.2 with a pixel clock above 200 MHz: PREFER_HIGH_FB_DIV; every
     other AVIVO case: PREFER_LOW_REF_DIV. Families before RV770: PREFER_MINM_OVER_MAXP. DCE4.1, DCE6.1, DCE8: USE_FRAC_FB_DIV.
     RS780 and RS880 without spread spectrum: USE_FRAC_FB_DIV. DCE3.2 (or an iMac11,1) above 165 MHz: USE_FRAC_FB_DIV.
   - Not AVIVO (R420-class boards with an ATOM ROM, which take the ATOM CRTC path only when the `r4xx_atom` option is set; off by
     default): LEGACY, plus PREFER_HIGH_FB_DIV above 200 MHz, else PREFER_LOW_REF_DIV.
   - LCD with spread spectrum whose BIOS entry fixes a reference divider: USE_REF_DIV with that divider, plus USE_FRAC_FB_DIV on AVIVO
     chips other than RS780 and RS880.
   - AVIVO: the DVO1 encoder doubles the clock; TV outputs add PREFER_CLOSEST_LOWER; LCD outputs add IS_LCD. Not AVIVO: every encoder
     except a DAC adds NO_ODD_POST_DIV; LVDS adds USE_REF_DIV. (The COMBIOS path of 12.3 sets the same two flags and, for LVDS, uses
     the panel's BIOS dividers.)
2. Deep colour on HDMI multiplies the clock: 10 bpc x 5/4, 12 bpc x 3/2, 16 bpc x 2.
3. AdjustDisplayPll (DCE3 and later): give pixel clock (units of 10 kHz), transmitter id, encoder mode and flags (spread spectrum,
   dual link, coherent mode, deep colour); the table returns the clock to program and may return fixed reference and post dividers,
   which then set the "use reference divider" and "use post divider" flags.
4. Run the divider search. For DisplayPort the dividers are not searched: the PLL is set to the DP reference clock (2.7 GHz VCO
   class) chosen by the table.
   AdjustDisplayPll arguments: v1.1 and v1.2: clock / 10, transmitter (encoder object) id, encoder mode, and the spread-spectrum
   enable flag when SS is on. v1.3: the same plus a configuration byte: SS enable; for DP, coherent mode and the DP link clock / 10 in
   place of the pixel clock; for a DFP, coherent mode when the transmitter runs coherent and dual link above 165 MHz; and the external
   encoder (bridge) object id. The output is the clock to program (output field * 10); a non-zero returned reference divider sets
   USE_FRAC_FB_DIV | USE_REF_DIV, and a non-zero post divider sets USE_FRAC_FB_DIV | USE_POST_DIV.
5. Disable spread spectrum on that PLL, unless another enabled CRTC shares the PLL: EnableSpreadSpectrumOnPPLL with enable = 0; on
   AVIVO chips before DCE4 by clearing bit 0 of AVIVO_P1PLL_INT_SS_CNTL or AVIVO_P2PLL_INT_SS_CNTL, on DCE4 and later by clearing the
   SS enable bit of the PxPLL spread-spectrum control register.
6. SetPixelClock with: pixel clock, reference divider, feedback divider, fractional feedback, post divider, PLL id, CRTC id, encoder
   id, encoder mode, bits per colour and flags (force programming, spread enable, deep-colour ratio). Versions v1 to v3 take 16-bit
   clock in 10 kHz and dividers; v5 and v6 take the clock in 10 kHz units as a 24-bit/32-bit field plus deep-colour flags.
7. Enable spread spectrum when the BIOS has an entry for this output (skipped when its percentage is 0 or it is marked external,
   ATOM_EXTERNAL_SS_MASK 0x2). Where the entry comes from: DP: DCE4 and later ASIC_InternalSS with the "DP" id at the link clock / 10;
   before DCE4 the PPLL spread-spectrum table with id 2 at a 1.62 GHz link and id 1 otherwise (and the driver then turns SS off for
   DP on those chips). LVDS: DCE4 and later ASIC_InternalSS with the panel's SS id at clock / 10; before DCE4 the PPLL table with the
   panel's id. DVI and HDMI: DCE4 and later only, ASIC_InternalSS with the TMDS or HDMI id. ([AtomBios.md](AtomBios.md) has the
   tables.)

   DCE4 and later compute (fb = feedback divider, frac = its fractional digit, rate = modulation rate in 10 Hz units, ref =
   reference frequency in 10 kHz units, d = percentage divider: 100, or 1000 when the v3 table entry sets mode bit 0x10):
   - amount = ((fb * 10 + frac) * percentage) / (100 * d);
   - amount field = ((amount / 10) & 0xff) | (((amount - amount / 10) << 8) & 0x0f00) (the driver uses amount - amount / 10 here,
     not amount mod 10; the field means integer part in bits 7:0 and fraction in bits 11:8);
   - step = (centre spread ? 4 : 2) * amount * ref_div * (rate * 2048) / (125 * 25 * ref / 100).

   EnableSpreadSpectrumOnPPLL argument form by chip: DCE5 and later (v3): spread type bit 0 (centre) | PLL select (P1PLL 0, P2PLL
   0x04, DCPLL 0x08), amount field, step, enable. DCE4 (v2): percentage, type | the same PLL select values, amount, step, enable.
   DCE3 (v1): percentage, type, step, delay, range, PPLL id, enable. AVIVO before DCE3: the LVDS spread-spectrum table (second form)
   with percentage, type, step, delay, range, enable; a disable request, a zero percentage or an external entry instead clears the
   SS enable bit directly. Pre-AVIVO chips with an ATOM ROM (R420 class, `r4xx_atom` path): the first LVDS form, with step and delay packed
   as (step & 3) << 2 | (delay & 7) << 4.
   SetPixelClock: v1.1 and v1.2 set the reference-divider source flag; v1.3 has the CRTC 2 select and, with external spread spectrum,
   REF_DIV_SRC; v5 and v6 carry the fractional feedback as frac * 100000.
8. Display-engine clock (DCE4 and later, once at start and resume): SetPixelClock with CRTC id "invalid" and the default display
   clock from the firmware-info table, on PLL id DCPLL (DCE4/DCE5), PPLL0 (DCE6) or external PLL 1 (DCE6.1 and DCE8).

### 12.9 Scaling and underscan

- Ratios are 20.12 fixed point: `vsc = source_height / destination_height`, `hsc = source_width / destination_width`.
- EnableScaler: disabled when the mode equals the panel native mode; "expansion" for full-screen and aspect scaling, "centre" for
  centring; TV and component outputs use the multi-tap mode with the TV standard.
- Underscan (HDMI/DVI TVs): borders are user values or, in automatic mode for HDTV timings (480p at 720 wide, 576, 720 and 1080
  lines), `hborder = (hdisplay >> 5) + 16`, `vborder = (vdisplay >> 5) + 16`. The borders are subtracted on each side through
  SetCRTC_OverScan and the scaler is set to expansion.
- Interlaced modes set the interleave enable bit (bit 0) of DATA_FORMAT (AVIVO 0x6528 + CRTC offset; DCE4 0x6b00 + CRTC offset).

### 12.10 Encoders on ATOM chips

Encoder mode values passed to the tables: DP, LVDS, DVI, HDMI, SDVO, DP audio, TV, CV, CRT, DVO, DP MST. Selection: DVI-I/HDMI-B
connectors give HDMI when the monitor has audio and audio is enabled, else DVI (CRT for the analog device); DP and eDP connectors
give DP when the sink type read from the DP bridge or the connector says DisplayPort or eDP, otherwise HDMI or DVI; LVDS gives LVDS;
DVI-A and VGA give CRT; TV connectors give TV.

DIG encoder assignment (index of the DIG block): DCE6 and later and DCE4/DCE5 discrete: UNIPHY (A/B) → 0 for link A, 1 for link B;
UNIPHY1 (C/D) → 2 or 3; UNIPHY2 (E/F) → 4 or 5; UNIPHY3 (G, DCE6 and later) → 6. DCE4.1 before Aruba: on Palm 0 for link A and 1 for
link B, on Sumo the CRTC id. Before DCE4: on three Apple iMac models (10,1, 11,1, 11,2) 0 for link A and 1 for link B; DCE3.2: the
CRTC id; DCE3: LVTMA takes DIG 1 (the second), any other transmitter takes DIG 0 unless it is already in use, then DIG 1.

DIG encoder arguments: pixel clock in 10 kHz; lane count = DP lane count for DP, 8 for dual-link TMDS (clock above 165 MHz), else 4;
DP link rate bits for 1.62, 2.7 and 5.4 GHz; bits per colour code (6 → 1, 8 → 2, 10 → 3, 12 → 4, 16 → 5; 0 when unknown); HPD id + 1;
on pre-DCE4 the transmitter selection (UNIPHY, LVTMA) and link A/B bits.

Transmitter arguments: PHY id A to G, link A/B/both, clock source = the PLL id (or the external/DCPLL source for DP), coherent mode
for DVI/HDMI unless the connector requests otherwise, dual link, lane configuration for IGP boards (from the BIOS), and for DP
voltage-swing set-up the lane number with the swing and pre-emphasis levels.

DPMS on for a DIG output:

1. DCE4.1/DCE5 and later: encoder SETUP, then SETUP_PANEL_MODE with the panel mode (external DP by default; internal DP1/DP2 modes for
   eDP and bridges, from 12.12); with an external encoder on DCE4.1/DCE6.1 also its ENCODER_SETUP action. DCE4: encoder SETUP only.
   Before DCE4: encoder ENABLE, then transmitter SETUP.
2. For DP on an eDP connector: panel power on (transmitter POWER_ON action), then poll the hot-plug pin for up to 300 ms in 1 ms
   steps.
3. Transmitter ENABLE.
4. For DP: link training (12.12); then, on DCE4 and later (and on one Apple iMac model), encoder DP_VIDEO_ON.
5. For LCD devices: on Apple machines with a DCE3.2 chip (not DCE4 or later), if bit 0 (sequencer enable) of the register at
   LVTMA_PWRSEQ_CNTL + 0x18 (0x7b0c) is clear, write it with the sequencer enable, "sync enable override" and "digital on" bits set
   (`AVIVO_LVTMA_PWRSEQ_EN`, `AVIVO_LVTMA_SYNCEN_OVRD`, `AVIVO_LVTMA_DIGON` in the register list). Then set the backlight level or
   run the transmitter LCD_BLON action.
6. External encoder ENABLE if there is one.

DPMS off:

1. DCE4 and later, DP: encoder DP_VIDEO_OFF.
2. External encoder DISABLE.
3. LCD devices: transmitter LCD_BLOFF.
4. DP: set the sink to power state D3 (DPCD 0x600 = 2), except with a Travis bridge on chips before DCE5, where this is done after
   the transmitter is disabled.
5. Transmitter DISABLE; before DCE4 also encoder DISABLE.
6. eDP: panel power off (transmitter POWER_OFF action).

Mode set for an encoder: DAC, TV, DVO and pre-DIG LVDS/TMDS encoders run their EncoderControl table with action enable. DIG outputs
are programmed in the DPMS-on step. HDMI then enables the info-frame/audio block of the family. Before the mode set (prepare): pick
the DIG encoder, lock the BIOS scratch state, select the DDC router port if the connector has a mux, power the eDP panel, run
SelectCRTC_Source (v1: CRTC id + device index; v2: CRTC id, encoder id, encoder mode) and program the dithering/bit-depth block.

Encoder init at start and resume: for every DIG transmitter run the INIT action; for every external encoder its INIT action.

Analog detection: DAC_LoadDetection with the device mask and DAC id, then read BIOS_0_SCRATCH: CRT1 present = bits 1:0 (mono, colour);
CRT2 = bits 9:8; TV composite = bit 2 or bit 10; TV S-video = bit 3 or bit 11; component video = bits 5:4 or the second-DAC
component bits (mask names `ATOM_S0_CV_MASK`, `ATOM_S0_CV_MASK_A` in `atombios.h`).

Quirks: device 0x71c5 with subsystem 106b:0080 needs the LVTMA bit-depth register fixed for its panel; interlaced modes need the
interleave bit set explicitly on DCE3 and later.

### 12.11 I2C and DDC

Each DDC line is described by a record of eight registers and masks: for clock and for data a "mask" register (pin is under software
control), an "enable" register (output enable), an "A" register (output value) and a "Y" register (input value). On legacy chips all
are the same GPIO register (0x60, 0x64, 0x68 or 0x6c) with separate bits.

Bit-banged transfer:

1. Before: on DCE3 and later hardware-capable lines, clear bit 16 of the clock mask register (takes the pin away from the hardware
   engine). On R200 and later legacy chips, if the hardware I2C engine may share the pins, reset it by writing the soft-reset bit
   with the other DDC pair selected in DVI_I2C_CNTL_0. Clear the A (output value) bits for clock and data, clear both enable bits
   (inputs), set both mask bits. Read back to flush.
2. Drive a line low by setting its enable bit; release it (high, open drain) by clearing the enable bit. Read a line from its Y
   register bit.
3. Half period 10 µs, timeout for clock stretching 2200 µs.
4. After: clear both mask bits.

Hardware engines:

- R100 to R580 "I2C_CNTL" engine: I2C_CNTL_0/1 and I2C_DATA at 0x90/0x94/0x98 for the "MM" bus, DVI_I2C_CNTL_0/1 and DVI_I2C_DATA
  at 0x2e0/0x2e4/0x2e8 for the DDC lines. The DDC pin pair is selected by bits 4:3 of DVI_I2C_CNTL_0 (not CNTL_1), with a per-family
  value per GPIO register; the prescale (bits 31:16 of CNTL_0) comes from the current engine clock by one of three family formulas.
  One byte is moved per transaction; poll up to 32 times at 10 µs for GO to clear, then DONE means success; the time-limit field is
  48. [RadeonKmsCore.LegacyDisplay.md](RadeonKmsCore.LegacyDisplay.md) section 10.1 has the prescale formulas, the pin-select table,
  the per-family list of lines the engine may use, and the steps.
- R500 "DC_I2C" engine (RV515 to R580, 0x7d30 to 0x7d50): arbitration through DC_I2C_ARBITRATION, the pads handed over with bit 0 of
  the register at 0x494, pin select DDC1/DDC2/DDC3 in DC_I2C_CONTROL1 bits 17:16, chunks of at most 15 bytes, polls of 200 x 50 µs.
  Every chunk carries both START and STOP, so a register-address write followed by a read is two transactions. Section 10.2 of the
  companion has the register fields and steps.
- DCE3 and later: the ATOM table ProcessI2cChannelTransaction. Arguments: line number (the I2C id from the BIOS record), slave
  address shifted left by one, flags (read or write), register index/offset bytes, data count, speed 50 kHz. A write carries at most
  3 bytes (the first is the offset), a read returns up to 255 bytes in the table's scratch area. Longer transfers are split.

Which method is used: the "MM" bus always uses the I2C_CNTL engine (it exists only when hardware I2C is enabled). Other lines use a
hardware engine only when the user enables hardware I2C, the line is marked hardware capable and the chip is R100 to RS480 (I2C_CNTL
engine) or RV515 to R580 (DC_I2C engine, or I2C_CNTL on lines marked "MM"); from DCE3 the ATOM table is the hardware method. RS600,
RS690, RS740 and R600, RV610, RV630, RV670 have no hardware method in the driver (and none of the trees searched programs one), so
they always bit-bang. DisplayPort connectors use I2C-over-AUX instead.

DDC router (boards that share one DDC or clock/data pair among connectors): an I2C GPIO expander at a BIOS-given address; write its
register 3 (direction) to make the mux pins outputs, then register 1 (output state) with the pins set to the BIOS-given state. There
are separate mux settings for the DDC path and the clock/data path.

### 12.12 DisplayPort

**AUX through ATOM** (ProcessAuxChannelTransaction). The request is copied into the table scratch area starting 4 bytes in (scratch
dword 1), byte-swapped to little-endian dwords on big-endian hosts: byte 0 = address bits 7:0, byte 1 = address bits 15:8, byte 2 =
`request << 4 | address bits 19:16`, byte 3 = `size - 1` (0 for size 0) in the low nibble and a length in the high nibble: for a
write `4 + size` (header plus payload), for a read 4, and 3 for an address-only (size 0) message of either kind; a write's payload
follows at byte 4. The table arguments are: request offset 4, reply data offset 20 (both byte offsets into the scratch area), reply
length 0 on entry, channel id (the DDC record's AUX id), delay in units of 10 us (the driver passes 0), and on DCE4 and later the
hot-plug pin id. On return the argument block's reply-status byte is 1 = timeout, 2 = "flags not zero", 3 = transfer error (the
last two are I/O errors); any other value is the AUX reply code, with ACK/NACK/DEFER (or the I2C variants) in bits 7:4. The returned
reply length gives the number of data bytes, read from scratch byte 20 onwards (clipped to the caller's buffer). The table writes
the length nibble with 4 bits, so a write carries at most 12 payload bytes; reads carry up to 16.

**Native AUX engine** (DCE5 and later, optional): six engines, selected by the low nibble of the DDC record's AUX id, at offsets 0x00,
0x50, 0xa0, 0x100, 0x150 and 0x1a0 from the registers below.

| Register | Offset | Fields |
|---|---|---|
| AUX_CONTROL | 0x6200 | bit 0 enable, bit 8 "LS read enable", bit 12 LS update disable, bit 16 HPD disconnect, bit 18 detect enable, bits 22:20 HPD pin select, bit 24 impedance-calibration request enable, bit 28 test mode, bit 29 deglitch enable |
| AUX_SW_CONTROL | 0x6204 | bit 0 go, bit 2 LS read trigger, bits 7:4 start delay, bits 20:16 number of bytes to write |
| AUX_SW_INTERRUPT_CONTROL | 0x620c | bit 0 done interrupt, bit 1 done acknowledge, bit 2 done mask, bit 4 LS done, bit 6 LS done mask |
| AUX_SW_STATUS | 0x6210 | bit 0 done, bit 1 request, bits 6:4 timeout state, bit 7 receive timeout, bit 8 overflow, bit 9 HPD disconnect, bit 10 partial byte, bit 11 non-AUX mode, bit 12 minimum count violation, bit 14 invalid stop, bits 17/18 sync invalid low/high, bit 19 invalid start, bit 20 no detect, bits 22/23 receive invalid H/V; reply byte count in bits 28:24 |
| AUX_SW_DATA | 0x6218 | bit 0 read/write select, bits 15:8 data byte, bits 20:16 index, bit 31 auto-increment disable |

Transaction:

1. Set bit 16 of the DDC record's clock mask register (hands the pins to the AUX engine).
2. AUX_CONTROL = (current value AND the HPD-select field) OR HPD select = the connector's hot-plug pin OR enable OR "LS read enable";
   the other bits are cleared.
3. Header: byte 0 = `request << 4 | address bits 19:16`, byte 1 = address bits 15:8, byte 2 = address bits 7:0, byte 3 = `size - 1`.
   The byte count is 3 for an address-only message, else 4, plus the payload size for writes. Write the count into the write-bytes
   field of AUX_SW_CONTROL twice (the first write does not always stick).
4. Write AUX_SW_DATA = auto-increment disable OR index 0 OR `byte0 << 8` (write select), then each remaining header byte and each
   payload byte as `byte << 8` (the engine increments the index).
5. Acknowledge any old done status: write the done-acknowledge bit (bit 1) to AUX_SW_INTERRUPT_CONTROL.
6. Write AUX_SW_CONTROL with the byte count and the go bit.
7. Poll AUX_SW_STATUS for the done bit, up to 1000 times with 100 to 200 us between polls. No done → timeout.
8. Status: receive timeout (bit 7) → timeout. Overflow, HPD disconnect, partial byte, non-AUX mode, sync invalid low/high, invalid
   start, no detect, receive invalid H or V → I/O error. (Minimum count violation and invalid stop are not treated as errors.)
9. Reply length = bits 28:24. Write AUX_SW_DATA = auto-increment disable OR read select (bit 0) OR index 0, then read AUX_SW_DATA
   repeatedly; each read returns one byte in bits 15:8. The first byte is the reply code (bits 7:4 = ACK/NACK/DEFER); the rest (at
   most the requested size) is data. A write returns the payload size when it was acknowledged.
10. Acknowledge done again.

**Link configuration**: candidate rates are 162000, 270000 and 540000 (units of 10 kbit/s per lane: 1.62, 2.7 and 5.4 Gbit/s), up to
the sink's maximum rate (DPCD 0x001); candidate lane counts are 1, 2 and 4 up to the sink's maximum (DPCD 0x002 bits 4:0). A
configuration carries a pixel clock of `lanes * rate * 8 / bits_per_pixel` kHz. Take the first that fits the mode, trying rates from
low to high and, for each rate, lane counts from low to high. A Nutmeg DP-to-VGA bridge is fixed at 270000 and only the lane count is
searched. Bits per pixel = 3 * bits per colour (24 when the colour depth is unknown). The source counts as "DP 1.2 capable" only on DCE5 and
later with a default display clock of at least 539 MHz (53900 in 10 kHz units) and an encoder that reports HBR2 support (the sink's
capability is not part of this test). Without it, mode validation rejects modes above 340 MHz pixel clock and modes whose chosen link
rate is 5.4 Gbit/s; a mode for which no configuration fits is rejected too.

**Panel mode** (argument to the encoder SETUP_PANEL_MODE, DCE4 and later only): default "external DP". Behind a DP bridge chip
read DPCD 0x00d (eDP configuration capability): bit 0 set → "internal DP2"; else a Nutmeg or Travis bridge → "internal DP1"; else
external. On an eDP connector: bit 0 of DPCD 0x00d set → "internal DP2".

**Link training**:

0. Choose the source path: DCE4 and later always use the DIG encoder actions; before DCE4 the DPEncoderService table is used only if
   its content revision is at most 1 (newer revisions cannot program the pattern), else the DIG encoder actions. Pattern 3 is used
   only on DCE5 and later when the sink sets DPCD 0x002 bit 6.
1. Power the sink to D0 (DPCD 0x600 = 1) and wait 1 to 2 ms; done only when the DPCD revision is at least 1.1. If the sink supports
   0.5 % down-spread (DPCD 0x003 bit 0) write DPCD 0x107 = 0x10, else 0.
2. For the internal DP2 panel mode write DPCD 0x10a = 1 (alternate scrambler reset enable).
3. Write the lane count to DPCD 0x101, with bit 7 (enhanced framing) when the sink supports it; write the link rate code to DPCD
   0x100 (0x06, 0x0a, 0x14).
4. Start: encoder action LINK_TRAINING_START (or DPEncoderService "training start" with the link rate and encoder/link id), then
   DPCD 0x102 = 0 (pattern off).
5. Clock recovery: select pattern 1 in the source (encoder action PATTERN1, or DPEncoderService "pattern select" 0) and write DPCD
   0x102 = 1. Set voltage swing 0 and pre-emphasis 0: one transmitter action SETUP_VSEMPH with lane 0 and the lane-0 byte (it
   programs all lanes), and DPCD 0x103 onwards, one byte per active lane. Wait 400 us. Loop: wait the clock-recovery delay (DPCD
   0x00e bits 6:0: 0 → 100 us, else value * 4 ms; always 100 us for DPCD 1.4 and later), read the six link status bytes at
   DPCD 0x202 (a failed read ends training); if all active lanes report "CR done" go on; if every lane already has the "max swing
   reached" flag, fail; if lane 0's swing equals the previous round's count a try and fail at 5 (reset the count when it changes);
   otherwise take the highest swing and the highest pre-emphasis requested by any lane (DPCD 0x206/0x207), set the "max swing
   reached" / "max pre-emphasis reached" flags when level 3 is hit, apply the same byte to all lanes as above, and repeat.
6. Channel equalization: pattern 3 or 2 in the source (PATTERN3/PATTERN2, or DPEncoderService "pattern select" 1) and DPCD 0x102 = 3
   or 2. Loop: wait the equalization delay (DPCD 0x00e: 0 → 400 us, else value * 4 ms), read the link status; success when all
   lanes have CR done, channel EQ done and symbol lock, and inter-lane alignment is done; otherwise, after more than 5 tries fail,
   else apply the requested levels as above and retry.
7. Finish (always, also after a failure): wait 400 us, write DPCD 0x102 = 0, encoder action LINK_TRAINING_COMPLETE (or
   DPEncoderService "training complete").

Training is re-run from the hot-plug interrupt work when the link status read from the sink is no longer good.

### 12.13 Cursor

| Generation | Show | Position | Image |
|---|---|---|---|
| legacy | set bit 16 of CRTC_GEN_CNTL (CRTC2_GEN_CNTL for CRTC 2) with cursor mode field (bits 22:20) = 2 (24-bit ARGB); hide = clear bit 16 | CUR_HORZ_VERT_OFF = bit 31 (lock) OR `xorigin << 16 \| yorigin`, then CUR_HORZ_VERT_POSN = bit 31 OR `x << 16 \| y`, both relative to the CRTC (y doubled in double-scan modes) | CUR_OFFSET = image address - display base address + `yorigin * 256` (64 pixels * 4 bytes per line) |
| AVIVO | CUR_CONTROL = enable (bit 0) OR mode 2 (24-bit + 8-bit alpha) at bits 9:8; hide = mode only | CUR_POSITION = `x << 16 \| y`; CUR_HOT_SPOT = `xorigin << 16 \| yorigin`; CUR_SIZE = `(width - 1) << 16 \| (height - 1)` | CUR_SURFACE_ADDRESS (on RV770 and later the CRTC's high-address register first) |
| DCE4 and later | CUR_CONTROL = enable OR mode 2 (24+8 pre-multiplied) at bits 9:8 OR urgent control 4 (1/2) at bits 26:24; hide = the same without enable | same registers at the DCE4 offsets | CUR_SURFACE_ADDRESS_HIGH then CUR_SURFACE_ADDRESS |

Updates are bracketed by the lock: set bit 16 of CUR_UPDATE (legacy: bit 31 of CUR_OFFSET), write, clear it. Only the show/hide
writes (CUR_CONTROL, or the legacy CRTC_GEN_CNTL bits) go through MM_INDEX/MM_DATA; the other cursor registers are written directly
(section 6.1).

Position: on AVIVO and later the position is relative to the whole surface, so add the CRTC's panning offset (x, y) first. A negative
coordinate gives a hot-spot offset `origin = min(-coordinate, maximum cursor size - 1)`; the programmed position is then
`coordinate + origin` (0 for the clipped edge). The cursor is hidden while it lies completely outside the visible area (x <= pan x -
width, y <= pan y - height, x >= pan x + mode width or y >= pan y + mode height) and shown again when it comes back.

AVIVO before DCE6 (fixed in DCE6) with more than one CRTC enabled: the cursor image must not end on a 128-pixel boundary or past the
end of the CRTC's part of the frame buffer. With `cursor_end = x + width` and `frame_end = pan x + mode width`: if `cursor_end >=
frame_end`, cut the width by `cursor_end - frame_end` and by one more pixel if `frame_end` is a multiple of 128; else if
`cursor_end <= 0` hide the cursor; else if `cursor_end` is a multiple of 128 make it one pixel narrower. A resulting width of 0 or
less hides the cursor.

## 13. Video and other engines

### 13.1 UVD (decoder)

UVD is a decoder block with its own processor (VCPU). The host loads firmware into a VRAM buffer, points the VCPU's three cache
windows at it, starts the VCPU and then feeds it through a ring of register-write packets. Four generations are handled: 1.0 (RV6xx,
RS780/RS880, RV770), 2.2 (RV710/RV730/RV740 and Evergreen), 3.1 (Sumo/Palm, Northern Islands, Aruba, Southern Islands), 4.2 (Sea
Islands). Stream message formats are in [VideoCodecs.md](VideoCodecs.md).

**Registers** (full list with fields in [RadeonKmsCore.Registers.md](RadeonKmsCore.Registers.md)):

| Register | Offset | Use |
|---|---|---|
| UVD_SEMA_ADDR_LOW / HIGH, UVD_SEMA_CMD | 0xef00 / 0xef04 / 0xef08 | semaphore address and command |
| UVD_GPCOM_VCPU_CMD | 0xef0c | command to the VCPU |
| UVD_GPCOM_VCPU_DATA0 / DATA1 | 0xef10 / 0xef14 | command operands |
| UVD_ENGINE_CNTL | 0xef18 | engine control |
| UVD_UDEC_TILING_CONFIG, UVD_UDEC_DB_TILING_CONFIG, UVD_UDEC_DBW_TILING_CONFIG | 0xef40, 0xef44, 0xef48 (RV770 and later) | copies of the graphics tiling configuration |
| UVD_NO_OP | 0xeffc | filler |
| UVD_SEMA_CNTL | 0xf400 | semaphore control |
| UVD_RB_ARB_CTRL | 0xf480 | bit 3: stall ring arbitration |
| UVD_LMI_EXT40_ADDR | 0xf498 | bits 39:32 of buffer addresses |
| UVD_CTX_INDEX / DATA | 0xf4a0 / 0xf4a4 | indirect context registers |
| UVD_CGC_GATE | 0xf4a8 | clock gating |
| UVD_VCPU_CHIP_ID | 0xf4d4 (2.2 and later) | chip id for the firmware |
| UVD_VCPU_CACHE_OFFSET0/SIZE0 .. OFFSET2/SIZE2 | 0xf608 to 0xf61c in the R6xx header (`r600d.h`, used by the 1.0 code for R6xx, RS780/RS880 and RV770) and the Sea Islands header (`cikd.h`); 0xf4d8 to 0xf4ec in the RV7xx header (`rv770d.h`, used by the 2.2 and 3.1 code: RV710/730/740, Evergreen, Northern and Southern Islands) | the three VCPU memory windows; which range each generation uses is below the cache-window steps |
| UVD_GP_SCRATCH4 | 0xf4e0 (Sea Islands) | session limit for new firmware |
| UVD_LMI_CTRL2 | 0xf4f4 | bit 8: stall memory interface |
| UVD_MASTINT_EN | 0xf500 | bit 1 master interrupt, bit 2 VCPU interrupt enable |
| UVD_FW_START | 0xf51c | (1.0) first firmware word |
| UVD_LMI_ADDR_EXT | 0xf594 | bits 31:28 of the window addresses |
| UVD_LMI_CTRL | 0xf598 | memory interface control |
| UVD_LMI_SWAP_CNTL, UVD_MP_SWAP_CNTL | 0xf5b4, 0xf5bc | endian swap |
| UVD_MPC_CNTL, MPC_SET_MUXA0, MUXA1, MUXB0, MUXB1, MUX, ALU | 0xf5dc, 0xf5e4, 0xf5e8, 0xf5ec, 0xf5f0, 0xf5f4, 0xf5f8 | motion-compensation mux set-up |
| UVD_VCPU_CNTL | 0xf660 | bit 9 clock enable |
| UVD_SOFT_RESET | 0xf680 | per-block soft resets |
| UVD_RBC_IB_BASE / IB_SIZE | 0xf684 / 0xf688 | indirect buffer |
| UVD_RBC_RB_BASE, RB_RPTR, RB_WPTR, RB_WPTR_CNTL | 0xf68c, 0xf690, 0xf694, 0xf698 | ring |
| UVD_RBC_RB_CNTL | 0xf6a4 | ring size and control |
| UVD_RBC_RB_RPTR_ADDR | 0xf6a8 | read pointer write-back address |
| UVD_STATUS | 0xf6bc | bit 1: VCPU running |
| UVD_SEMA_TIMEOUT_STATUS, WAIT_INCOMPLETE, WAIT_FAULT, SIGNAL_INCOMPLETE timeout controls | 0xf6c0, 0xf6c4, 0xf6c8, 0xf6cc | semaphore time-outs |
| UVD_CONTEXT_ID | 0xf6f4 | scratch, used for the ring test and 2.2+ fences |

**Firmware buffer.** One pinned VRAM buffer of size `page_align(firmware size + 8) + 200 KiB (stack) + 256 KiB (heap) + 50 KiB *
sessions (10, or 30 with new firmware)`. At start and at every resume copy the firmware to its beginning and clear the rest. Every
buffer that a stream references must lie in the same 256 MiB-aligned segment as this buffer, because the VCPU addresses memory with a
28-bit offset plus the segment bits in UVD_LMI_ADDR_EXT.

**Cache windows** (resume step; offsets and sizes are written in units of 8 bytes):

1. Window 0 = firmware. Offset: 1.0 `(buffer address >> 3) + 16`; 2.2 and 3.1 `buffer address >> 3`; 4.2 `(buffer address + 0x200)
   >> 3` when the firmware file has the new-format header, else `buffer address >> 3`. Size: 1.0 `page_align(firmware size) >> 3`;
   later versions `page_align(firmware size + 4) >> 3`.
2. Window 1 = heap: starts where window 0 ends; size 256 KiB >> 3.
3. Window 2 = stack and session area: starts where window 1 ends; size `(200 KiB + 50 KiB * sessions) >> 3`.
4. UVD_LMI_ADDR_EXT = `n << 12 | n` with `n = (buffer address >> 28) AND 0xf`; UVD_LMI_EXT40_ADDR = `((buffer address >> 32) AND
   0xff) OR (0x9 << 16) OR (1 << 31)`.
5. 1.0 (including RV770): write the first 32-bit word of the firmware buffer to UVD_FW_START. 2.2 and 3.1: write the chip id to
   UVD_VCPU_CHIP_ID:

   | Family | Chip id | Family | Chip id |
   |---|---|---|---|
   | RV710 | 0x01000005 | PALM | 0x0100000e |
   | RV730 | 0x01000006 | CAYMAN | 0x0100000f |
   | RV740 | 0x01000007 | BARTS | 0x01000010 |
   | CYPRESS, HEMLOCK | 0x01000008 | TURKS | 0x01000011 |
   | JUNIPER | 0x01000009 | CAICOS | 0x01000012 |
   | REDWOOD | 0x0100000a | TAHITI | 0x01000014 |
   | CEDAR | 0x0100000b | VERDE | 0x01000015 |
   | SUMO, SUMO2 | 0x0100000c | PITCAIRN, OLAND | 0x01000016 |
   | | | ARUBA | 0x01000017 |

6. 4.2 with a new-format firmware file: write the session limit to UVD_GP_SCRATCH4.

Cache-window offsets per generation, as the mainline drivers program them:

| Hardware | radeon | amdgpu |
|---|---|---|
| R6xx, RS780/RS880, RV770 | 0xf608 to 0xf61c (`r600d.h`; RV770 runs the 1.0 resume) | not supported |
| RV710, RV730, RV740, Evergreen, Northern Islands, Aruba | 0xf4d8 to 0xf4ec (`rv770d.h`, 2.2 resume) | not supported |
| Southern Islands | 0xf4d8 to 0xf4ec (`si.c` calls the 2.2 resume) | 0xf608 to 0xf61c (`uvd_v3_1.c` with `uvd_3_1_d.h`) |
| Sea Islands | 0xf608 to 0xf61c (`cikd.h`, 4.2 resume) | 0xf608 to 0xf61c (`uvd_4_2_d.h`) |

The two drivers disagree on Southern Islands, and each is the mainline driver for SI (radeon by default, amdgpu when its SI support is
enabled), so each range is the one some shipping code uses. amdgpu's own headers disagree too: `uvd_4_0_d.h`, the UVD header that
amdgpu `si.c` includes, puts the three windows at 0xf4d8 to 0xf4ec (as radeon does) and in the same header also names the dword at
0xf4e0 UVD_GP_SCRATCH4 (two names for VCPU_CACHE_OFFSET1's address), while `uvd_3_1_d.h`, which `uvd_v3_1.c` programs, puts them at
0xf608 to 0xf61c. No source says whether one range aliases the other. On Sea Islands and later (radeon `cikd.h`, amdgpu
`uvd_4_2_d.h`, `uvd_6_0_d.h`) the dword at 0xf4e0 is UVD_GP_SCRATCH4 only, so the low range is not a cache window there. Follow radeon (the mainline driver for these chips) for
R6xx to Northern Islands and either for Southern Islands; whether 0xf4d8 and 0xf608 alias on SI is a hardware test (section 19).

**Bring-up order**: set the UVD clocks (VCLK = DCLK = 100 MHz on families before RV740, else VCLK 533 MHz and DCLK 400 MHz); run the
start sequence; run the ring test; emit the init packets (below); switch the clocks off again (they are turned on by the first use).
After a successful bring-up RV610, RV630 and RV620 write MC_CONFIG = 0, MC_CONFIG = 0x10, RS_DQ_RD_RET_CONF = 0x3f, MC_CONFIG = 0x1f
(memory-controller registers, see [R600R700.md](R600R700.md)), and these three plus RV670 and RV635 set bit 4 (0x10) of UVD_VCPU_CNTL.

**Start sequence** (1.0 code, used by all generations):

1. UVD_CGC_GATE = 0. UVD_MASTINT_EN: clear bit 1. UVD_LMI_CTRL2: set bit 8 (stall the memory interface). UVD_RB_ARB_CTRL: set bit 3.
   Wait 1 ms.
2. UVD_SOFT_RESET = LMI, VCPU, LBSI, RBC, CSM, CXW, TAP and LMI-UMC reset bits. Wait 5 ms.
3. Clear the UVD bit of the system soft-reset register (SRBM_SOFT_RESET). Wait 5 ms.
4. UVD_LMI_CTRL = `0x40 | 1 << 8 | 1 << 9 | 1 << 13 | 1 << 20 | 1 << 21`.
5. UVD_LMI_SWAP_CNTL = 0 (0xa on a big-endian host); UVD_MP_SWAP_CNTL = 0.
6. UVD_MPC_SET_MUXA0 = 0x40c2040, UVD_MPC_SET_MUXA1 = 0, UVD_MPC_SET_MUXB0 = 0x40c2040, UVD_MPC_SET_MUXB1 = 0, UVD_MPC_SET_ALU = 0,
   UVD_MPC_SET_MUX = 0x88.
7. UVD_SOFT_RESET = VCPU reset bit only. Wait 5 ms.
8. UVD_VCPU_CNTL = `1 << 9` (clock on). Clear bit 8 of UVD_LMI_CTRL2 and bit 3 of UVD_RB_ARB_CTRL. UVD_SOFT_RESET = 0. Wait 10 ms.
9. Wait for the VCPU: up to 10 attempts; in each, poll UVD_STATUS up to 100 times, 10 ms apart, for bit 1. If it does not come up:
   set the VCPU reset bit of UVD_SOFT_RESET, wait 10 ms, clear it, wait 10 ms, and try again. Fail after the 10th attempt.
10. UVD_MASTINT_EN: set bits 2:1.
11. Ring: UVD_RBC_RB_CNTL = 0x11010101 (ring held); UVD_RBC_RB_WPTR_CNTL = 0; UVD_LMI_EXT40_ADDR = `upper 32 bits of the ring
    address | 0x7 << 16 | 1 << 31`; UVD_RBC_RB_RPTR = 0; read UVD_RBC_RB_RPTR back and use the value as the write pointer;
    UVD_RBC_RB_WPTR = that value; UVD_RBC_RB_BASE = ring address (low 32 bits); finally in UVD_RBC_RB_CNTL replace the bits of mask
    0x11f1f with `1 << 8 | log2(ring size in bytes)`, which releases the ring.

Stop: UVD_RBC_RB_CNTL = 0x11010101; set bit 8 of UVD_LMI_CTRL2 and bit 3 of UVD_RB_ARB_CTRL; wait 1 ms; UVD_SOFT_RESET = VCPU reset;
wait 5 ms; UVD_VCPU_CNTL = 0; clear bit 8 of UVD_LMI_CTRL2 and bit 3 of UVD_RB_ARB_CTRL.

**Ring packets.** The UVD ring carries type-0 packets (register writes) only; a write to register R is the header `R >> 2` with
count 0 followed by the value. The ring's no-op is a type-0 write to UVD_NO_OP.

| Operation | Words |
|---|---|
| Ring test | write UVD_CONTEXT_ID = 0xCAFEDEAD directly, then through the ring write 0xDEADBEEF to it; poll up to 100000 µs |
| Init (once after start) | SEMA_WAIT_FAULT_TIMEOUT_CNTL = 0xFFFFF, SEMA_WAIT_INCOMPLETE_TIMEOUT_CNTL = 0xFFFFF, SEMA_SIGNAL_INCOMPLETE_TIMEOUT_CNTL = 0xFFFFF, SEMA_TIMEOUT_STATUS = 0x8 (clear), SEMA_CNTL = 3 (enable) |
| Execute IB | UVD_RBC_IB_BASE = IB address, UVD_RBC_IB_SIZE = length in words |
| Fence, 1.0 | DATA0 = fence address bits 31:0, DATA1 = sequence number, CMD = 0; then DATA0 = 0, DATA1 = 0, CMD = 2 (trap) |
| Fence, 2.2 and later | UVD_CONTEXT_ID = sequence number; DATA0 = fence address bits 31:0, DATA1 = address bits 39:32, CMD = 0; then DATA0 = 0, DATA1 = 0, CMD = 2 |
| Semaphore, 2.2 and later | UVD_SEMA_ADDR_LOW = `(address >> 3) AND 0xFFFFF`, UVD_SEMA_ADDR_HIGH = `(address >> 23) AND 0xFFFFF`, UVD_SEMA_CMD = 1 for wait or 0 for signal (3.1 and later OR 0x80). UVD 1.0 has no semaphores: the driver waits on the CPU instead |

**Stream checking.** A UVD IB is accepted only if:

1. Its length is a multiple of 16 words and the submission has a relocation chunk.
2. It contains only type-2 fillers and type-0 writes to UVD_GPCOM_VCPU_DATA0, DATA1, CMD, UVD_ENGINE_CNTL and UVD_NO_OP (one register
   per packet).
3. Each DATA0/DATA1 pair followed by CMD names one buffer: DATA0 holds an offset into the buffer, DATA1 the index of its relocation
   (in words of the relocation chunk; must be inside it). The kernel replaces DATA0 with the low and DATA1 with the high 32 bits of
   `buffer address + offset`. The command code is `CMD >> 1`:

   | Code | Buffer | Minimum size from the offset to the buffer end |
   |---|---|---|
   | 0 | message (offset must be a multiple of 64) | 2048 bytes |
   | 1 | decoded picture buffer | the DPB size from the decode message; 32 MiB if no decode message was parsed |
   | 2 | decoding target (image) | the image size from the decode message; 2048 * 1152 * 3 bytes otherwise |
   | 3 | feedback | 2048 bytes |
   | 0x100 | (any; used by newer user-mode drivers) | no size check |

   Any other code is rejected, as is an empty range (offset at or past the buffer end). Every buffer must not cross a 256 MiB
   boundary (start and last byte in the same segment). The message and the feedback buffer must be in the same 256 MiB segment as the
   firmware buffer.
4. The first buffer command must be the message, and an IB has exactly one message.

Message (32-bit little-endian words; word 2 = session handle, must be non-zero; word 1 = type):

- Create (type 0): word 4 = stream type, checked as below; the image size `word 7 * word 8` is stored with the handle; a free handle
  slot is taken (a handle already in use, or no free slot, is an error) and bound to the client.
- Decode (type 1): word 4 = stream type, word 6 = width, word 7 = height, word 9 = DPB size, word 28 = pitch (width > pitch is an
  error). The handle must exist (else "no entry") and belong to the client.
- Destroy (type 2): frees the handle. Any other type is rejected.

Stream types: 0 H.264, 1 VC-1 (always); 3 MPEG-2, 4 MPEG-4 (Palm and later only).

Minimum DPB size for a decode, with `image = align(w * h * 3 / 2, 1024)` (computed as `w*h + (w*h)/2`), `wmb = w / 16`,
`hmb = align(h / 16, 2)`:

| Stream | Minimum DPB bytes |
|---|---|
| H.264 | `17 * image + wmb * hmb * 17 * 192 + wmb * hmb * 32` |
| VC-1 | `3 * image + wmb * hmb * 128 + wmb * 64 + wmb * 128 + align(max(wmb, hmb) * 7 * 16, 64)` |
| MPEG-2 | `3 * image` |
| MPEG-4 | `3 * image + wmb * hmb * 64 + align(wmb * hmb * 32, 64)` |

A DPB size smaller than this is rejected; otherwise the DPB minimum for code 1 becomes the message's DPB size and the image minimum
for code 2 becomes `image`.

When a client closes, the kernel sends a destroy message for each of its handles. The kernel's own messages (IB test, close) are
built in the last GPU page of the firmware buffer: create = word 0 0x00000de4 (message size), word 1 type, word 2 handle, word 7
0x780 (1920), word 8 0x440 (1088), word 10 0x01b37000, the rest 0; destroy = word 0 0x00000de4, word 1 2, word 2 handle. They are
sent with a 16-word IB: DATA0 = message address low, DATA1 = message address high, CMD = 0, padded with UVD_NO_OP writes.

**Clocks.** UVD has its own PLL (UPLL) with two post dividers, for VCLK and DCLK. Defaults while decoding: VCLK 53300, DCLK 40000
(units of 10 kHz). After 1 s without UVD fences the clocks are switched off (or DPM is told that UVD is idle).

Divider search (inputs: wanted VCLK and DCLK, VCO range, feedback factor and mask, post divider range, "even above" limit):

1. Raise the VCO minimum to at least the larger of VCLK and DCLK.
2. For each VCO frequency from the minimum to the maximum in steps of 100 (1 MHz): feedback divider = `vco * factor / reference`;
   stop when it exceeds the mask. Post divider for each clock: `vco / target`, at least the minimum, plus 1 if the resulting clock
   would still be above the target, plus 1 more if it is above the "even" limit and odd; stop when it exceeds the maximum.
3. Score = `(VCLK - vco / vclk_div) + (DCLK - vco / dclk_div)`; keep the lowest; stop at 0.

Parameters:

| Chips | VCO range | Feedback factor | Feedback mask | Post dividers | Even above |
|---|---|---|---|---|---|
| R6xx, RS780/RS880 | 500 to 1600 MHz | reference divider + 1 (divider 34 with a 100 MHz SPLL reference, else 4) | 0xFFF | 2 to 30 | never |
| RV770 class | 500 to 1600 MHz | 43663 | 0x03FFFFFE | 1 to 30 | never (bit 0 of the feedback divider is set afterwards) |
| Evergreen, Northern Islands, Southern Islands | 1250 to 2500 MHz | 16384 | 0x03FFFFFF | 0 to 128 | 5 |

The Southern Islands VCE clock PLL uses the same search with the Evergreen parameters.

UPLL registers: CG_UPLL_FUNC_CNTL at 0x7e0 on R6xx (feedback bits 15:4, reference divider bits 21:16) and at 0x718 on RV770 and
later (with FUNC_CNTL_2 at 0x71c, FUNC_CNTL_3 at 0x720 holding the 25-bit feedback divider, and the spread-spectrum register at
0x79c). Bit 0 reset, bit 1 sleep, bit 2 bypass, bit 3 control request, bit 30 and bit 31 control acknowledges. Control-request
handshake after changing dividers: clear bit 3; wait 10 ms; set bit 3; poll up to 100 times, 10 ms apart, until both acknowledge bits
are set; clear bit 3; fail on time-out. The full reprogramming order (bypass, reset, dividers, handshake, un-bypass, post dividers) is
in the family documents.

**Clock gating.** UVD context registers are reached through UVD_CTX_INDEX (0xf4a0, index in bits 8:0) and UVD_CTX_DATA (0xf4a4).

- Dynamic clock mode (Southern and Sea Islands, `si_set_uvd_dcm`, also called from `cik.c`): UVD_CGC_CTRL (0xf4b0): clear CLK_OD
  (bits 10:6) and CG_DT (bits 5:2), then set DCM (bit 0), CG_DT = 1 and CLK_OD = 4. Hardware-controlled gating additionally sets bits
  0x7ffff800 of UVD_CGC_CTRL and writes context register UVD_CGC_CTRL2 (index 0xc1) = 0; software-controlled gating clears those bits
  and writes CTRL2 = DYN_OR_EN (bit 0) | DYN_RR_EN (bit 1) | G_DIV_ID = 7 (bits 4:2). The driver uses hardware control.
- Medium-grain gating, Southern Islands (Tahiti, Pitcairn, Verde, Oland; not Hainan, which has no UVD): enable = context register
  UVD_CGC_MEM_CTRL (index 0xc0) |= 0x3fff, set DCM, and the SMC-indirect registers CG_CGTT_LOCAL_0 and _1 (SMC_CG_IND_START 0xc0030000 + 0x400 and
  + 0x401) = 0; disable = clear the 0x3fff bits and DCM, and write
  0xffffffff to both LOCAL registers.
- Medium-grain gating, Sea Islands (Bonaire, Hawaii, Kaveri, Kabini, Mullins): enable = UVD_CGC_MEM_CTRL = 0xfff and set DCM;
  disable = clear both.
- Order: Southern Islands enables the UVD gating before the other internal clock gating; Sea Islands runs the internal gating first.
  Evergreen and Northern Islands only write UVD_CGC_GATE = 0 (no gating).

**Power gating and UVD DPM.**

- Sea Islands discrete (CI DPM): the UVD boot level is 0 when the SMU table supports UVD DPM or the UVD table is empty, else the last
  table entry; it goes into SMC table offset DPM_TABLE_475 (0x3f768) bits 31:24. The enabled-level mask is every level whose voltage
  is at most the maximum VDDC (only the top level without UVD DPM support), sent with message UVDDPM_SetEnabledMask (0x12d). While UVD
  is active, memory clock level 0 is removed from the memory-clock mask; it is restored afterwards.
- Kaveri, Kabini, Mullins (KV DPM): gate = stop UVD (1.0 stop sequence), clock gating off, update UVD DPM, then SMU message
  UVDPowerOFF (0x60). Ungate = UVDPowerON (0x61), 4.2 resume, 1.0 start, clock gating on, update UVD DPM. UVD DPM update: mask =
  1 << boot level, or 0x1f when all levels are allowed, then UVDDPM_Enable (0x154) or UVDDPM_Disable (0x155).
- The driver skips power gating while any decode stream is counted as active.

### 13.2 VCE (encoder)

VCE 1.0 is in Aruba, Tahiti, Pitcairn and Verde; VCE 2.0 in Sea Islands. Register block at 0x20000 (full list in
[RadeonKmsCore.Registers.md](RadeonKmsCore.Registers.md)):

| Register | Offset | Use |
|---|---|---|
| VCE_STATUS | 0x20004 | bit 0: host "busy" marker during start; bit 1: firmware loaded and running |
| VCE_VCPU_CNTL | 0x20014 | bit 0 clock enable |
| VCE_VCPU_CACHE_OFFSET0/SIZE0, 1, 2 | 0x20024 to 0x20038 | the three firmware memory windows |
| VCE_VCPU_SCRATCH7 | 0x200dc | 1.0: maximum number of sessions |
| VCE_SOFT_RESET | 0x20120 | bit 0 ECPU, bit 2 FME |
| VCE_RB_BASE_LO2, HI2, SIZE2, RPTR2, WPTR2 | 0x2016c to 0x2017c | ring 2 |
| VCE_RB_BASE_LO, HI, SIZE, RPTR, WPTR | 0x20180 to 0x20190 | ring 1 |
| VCE_CLOCK_GATING_A / B | 0x202f8 / 0x202fc | clock gating |
| VCE_UENC_CLOCK_GATING, VCE_UENC_REG_CLOCK_GATING | 0x205bc, 0x205c0 (1.0); 0x207bc, 0x207c0 (2.0) | encoder clock gating |
| VCE_CGTT_CLK_OVERRIDE | 0x207a0 (2.0) | gating override |
| VCE_FW_REG_STATUS | 0x20e10 (1.0) | bit 0 busy, bit 3 pass, bit 11 done |
| VCE_LMI_FW_START_KEYSEL | 0x20e18 (1.0) | key selector; writing starts signature validation |
| VCE_LMI_FW_PERIODIC_CTRL | 0x20e20 (1.0) | |
| VCE_SYS_INT_EN | 0x21300 (2.0) | bit 3 trap interrupt enable |
| VCE_LMI_VCPU_CACHE_40BIT_BAR | 0x2145c (2.0) | upper bits of the firmware address |
| VCE_LMI_CTRL2, LMI_CTRL, LMI_VM_CTRL, LMI_SWAP_CNTL, LMI_SWAP_CNTL1, LMI_CACHE_CTRL | 1.0: 0x20e74, 0x20e98, 0x20ea0, 0x20eb4, 0x20eb8, 0x20ef4; 2.0: 0x21474, 0x21498, 0x214a0, 0x214b4, 0x214b8, 0x214f4 | memory interface |

**Firmware buffer** (pinned VRAM, cleared at every resume): 256 KiB firmware + 64 KiB stack + data. Data size: 1.0 `7808 * (16 + 1)`
bytes; 2.0 `23552 * 16` bytes (16 sessions).

**VCE 1.0 firmware image.** The file starts with a signature block (little endian):

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | offset (signed, unused here) |
| 4 | 4 | length of the code image |
| 8 | 4 | number of signature entries (at most 8) |
| 12 + 40*i | 4 | entry i: chip id |
| 16 + 40*i | 4 | entry i: key selector |
| 20 + 40*i | 16 | entry i: nonce (4 words) |
| 36 + 40*i | 16 | entry i: signature value (4 words) |

The block is 332 bytes; the code follows it. Find the entry whose chip id matches: Tahiti 0x01000014, Verde 0x01000015, Pitcairn
0x01000016, Aruba 0x01000017. Build the buffer contents:

1. At byte offset 192 (= 256 - 64): the 4 nonce words, then one word = code length + 64, then 44 zero bytes.
2. At byte offset 256: the rest of the file after the signature block (the code).
3. At byte offset 192 + code length + 64: the 4 signature words.
4. Remember the key selector.

**VCE 1.0 resume**:

1. VCE_CLOCK_GATING_A: clear bit 16. VCE_UENC_CLOCK_GATING: within mask 0xFF9FF000 set 0x1FF000. VCE_UENC_REG_CLOCK_GATING: set the
   low 6 bits (0x3F). VCE_CLOCK_GATING_B = 0.
2. VCE_LMI_FW_PERIODIC_CTRL: set bit 2. VCE_LMI_CTRL = 0x00398000. VCE_LMI_CACHE_CTRL: clear bit 0. VCE_LMI_SWAP_CNTL = 0,
   VCE_LMI_SWAP_CNTL1 = 0, VCE_LMI_VM_CTRL = 0. VCE_VCPU_SCRATCH7 = 16.
3. Windows (addresses masked with 0x7fffffff): window 0 = buffer address + 256, size 256 KiB; window 1 follows, size 64 KiB; window 2
   follows, size = the data size.
4. VCE_LMI_CTRL2: clear bit 8. VCE_LMI_FW_START_KEYSEL = key selector.
5. Poll VCE_FW_REG_STATUS up to 10 times, 10 ms apart, for bit 11 (done); time-out is an error. Bit 3 (pass) must then be set, else
   the signature was rejected. Poll up to 10 times, 10 ms apart, until bit 0 (busy) is clear.
6. Initial clock gating: VCE_CLOCK_GATING_A set bit 16 (dynamic mode); VCE_CLOCK_GATING_B: set 0x1e, clear 0xe100e1;
   VCE_UENC_CLOCK_GATING: clear 0xff9ff000; VCE_UENC_REG_CLOCK_GATING: clear 0x3ff.

**VCE 2.0 resume**: the firmware file is copied unchanged to the start of the buffer. Step 1 as above but VCE_CLOCK_GATING_B = 0xf7;
VCE_LMI_CTRL = 0x00398000; clear bit 0 of VCE_LMI_CACHE_CTRL; swap controls and VM control 0;
VCE_LMI_VCPU_CACHE_40BIT_BAR = buffer address >> 8; windows are then offsets within that base: window 0 = address AND 0xff, size 256
KiB; window 1 and 2 follow (64 KiB, data size); clear bit 8 of VCE_LMI_CTRL2; set bit 3 of VCE_SYS_INT_EN; then clock-gating set-up
(gate delay timer 0, off delay 4, "wait awake" set in VCE_CLOCK_GATING_A; on/off delays 0 and 4 in VCE_UENC_CLOCK_GATING; in
VCE_CLOCK_GATING_B set 0x10 and clear 0x100000).

**Start (both versions)**:

1. Set bit 0 of VCE_STATUS (busy marker).
2. For each ring: RPTR = WPTR = current software write pointer, BASE_LO/HI = ring address, SIZE = ring size in words.
3. Set bit 0 of VCE_VCPU_CNTL (clock on). Set the ECPU and FME bits of VCE_SOFT_RESET; wait 100 ms; clear them.
4. Up to 10 attempts: poll VCE_STATUS up to 100 times, 10 ms apart, for bit 1. If it does not come up: set the ECPU reset bit,
   10 ms, clear it, 10 ms, try again.
5. Clear bit 0 of VCE_STATUS. Then run the ring test on both rings.

**Ring commands** (32-bit words, little endian):

| Command | Code | Operands |
|---|---|---|
| NO_OP | 0 | |
| END | 1 | |
| IB | 2 | IB address low, address high, length in words |
| FENCE | 3 | fence address low, address high, sequence number; followed by TRAP and END |
| TRAP | 4 | raises the VCE interrupt |
| IB_AUTO | 5 | |
| SEMAPHORE | 6 | `(address >> 3) AND 0xFFFFF`, `(address >> 23) AND 0xFFFFF`, `0x01003000 OR (1 if wait)`; a signal is followed by END |

**Stream checking.** A VCE IB is a sequence of commands, each starting with its length in bytes (at least 8, multiple of 4) and a
command code:

| Code | Meaning | Check |
|---|---|---|
| 0x00000001 | session | word 2 = handle; must be the first command; allocates one of 16 session slots or finds the client's existing one |
| 0x00000002 | task info | none |
| 0x01000001 | create | only for a newly allocated handle; remembers image size = word 8 * word 10 * 8 * 3 / 2 |
| 0x04000001, 0x04000002, 0x04000005, 0x04000007, 0x04000008, 0x04000009 | config extension, picture control, rate control, motion estimation, RDO, VUI | none |
| 0x03000001 | encode | relocations at words (10 low, 9 high) for the luma source, minimum size = image size, and (12, 11) for chroma, minimum image size / 3 |
| 0x02000001 | destroy | must be the last command; frees the slot |
| 0x05000001 | context buffer | relocation at (3, 2), minimum 2 * image size |
| 0x05000004 | bitstream buffer | relocation at (3, 2), minimum = word 4 |
| 0x05000005 | feedback buffer | relocation at (3, 2), minimum 4096 |

A relocation here is a pair of words: the "low" word holds an offset into the buffer and the "high" word the index into the RELOCS
chunk; both are replaced by the 64-bit address `buffer address + offset`. Anything else is rejected. A newly allocated handle that is
not followed by a create in the same IB is an error. The kernel's IB test sends a create (session, create for
a 128 x 96 picture, feedback) and a destroy (session, feedback, destroy) with handle 1, each in a 1024-word zero-padded IB; when a client
closes, a destroy is sent for each of its handles.

Clocks: while encoding the encoder clocks are set to EVCLK 53300 and ECCLK 40000 (10 kHz units) or DPM is told VCE is active; after
1 s without VCE fences they are set to 0.

## 14. Interrupts

The interrupt sources and registers are family specific (see the family documents); common rules:

- Sources that every family provides: one software interrupt per ring (fence), vertical blank per CRTC, page-flip per CRTC, hot-plug
  per pin (up to 6), HDMI audio format change per digital encoder (AFMT), DisplayPort short pulse, thermal and GUI idle.
- Each source has a reference count; the family "set interrupts" routine is called whenever a count changes between zero and
  non-zero and programs all enables from the current counts.
- Before enabling interrupts at start, and after a reset, clear all enables and acknowledge all status bits.
- Hot-plug and DP short-pulse handling runs outside the interrupt handler: re-detect connectors; for DP read the sink's link status
  and re-train if needed. Audio format changes and thermal events likewise.
- From R600 on, interrupts are delivered through a second ring buffer (the IH ring) that the chip writes; its write pointer is
  mirrored at offset 2048 of the write-back page.

MSI may be used when all of these hold: family >= RV380; not AGP; and

| Case | MSI |
|---|---|
| device 0x791f with subsystem 103c:30c2, 1028:01fc, 1028:01fd or 107b:0185 | yes |
| RS690 | yes |
| RV515 | no |
| IGP | only family >= PALM |
| otherwise | yes |

## 15. Power, clocks, thermal, reset

### 15.1 Clock information

From the BIOS: reference frequency and limits of P1PLL, P2PLL, DCPLL, SPLL (engine) and MPLL (memory), default engine and memory
clock, maximum pixel clock, default display clock, and whether an external DP reference clock exists. Units are 10 kHz.

Legacy read-back of the current clocks (PLL-indexed registers): M_SPLL_REF_FB_DIV (0x0a) holds the shared reference divider in bits
7:0, the memory PLL feedback divider in bits 15:8 and the engine PLL feedback divider in bits 23:16. Clock = `2 * feedback *
reference / reference_divider`, divided by the post divider selected by bits 2:0 of SCLK_CNTL (0x0d) for the engine or MCLK_CNTL
(0x12) for memory: value 2 → /2, 3 → /4, 4 → /8, otherwise /1.

Legacy engine clock change:

1. Divider choice: post divider 8 below 150 MHz, 4 below 300 MHz, 2 below 600 MHz, else 1; feedback = `round(target * post *
   reference_divider / (2 * reference))`, 8 bits.
2. Clear "don't use XTALIN" (bit 4) in CLK_PIN_CNTL (0x01). Clear the source field of SCLK_CNTL (run from the crystal). Wait 10 µs.
3. SPLL_CNTL (0x0c): set sleep (bit 0), wait 2 µs, set reset (bit 1), wait 200 µs.
4. Write the feedback divider into bits 23:16 of M_SPLL_REF_FB_DIV.
5. SPLL_CNTL gain field (bits 13:11) = 7 if the VCO (clock * post) is at least 900 MHz, else 4.
6. Clear sleep, wait 2 µs; clear reset, wait 200 µs.
7. SCLK_CNTL source field: 1 for post divider 1, 2 for 2, 3 for 4, 4 for 8. Wait 20 µs.
8. Set "don't use XTALIN" again, wait 10 µs.

ATOM chips set engine and memory clocks through the SetEngineClock and SetMemoryClock command tables (R420 and later with a BIOS).

### 15.2 Power-management methods

| Method | Chips | Behaviour |
|---|---|---|
| profile | default before RV6xx, and wherever DPM is not selected | fixed clock/voltage state per profile (default, auto, low, mid, high), separate entries for single and multi head and for displays off |
| dynpm | on request | every 100 ms count pending fences on all rings: 3 or more → plan an upclock, none → plan a downclock; act after 200 ms; paused with more than one active CRTC |
| DPM | RV6xx to Sea Islands when RLC (and, for discrete RV770 and later, SMC) firmware is present | hardware/SMC-driven state switching, family specific |

DPM selection: RV610, RV630, RV620, RV635, RV670, RS780, RS880 and RV770 use DPM only when asked for explicitly; RV730 and later use
it by default unless disabled by the user or by the quirk list (device 0x6759 with subsystem 1682:3195, device 0x6840 with subsystem
1179:fb81).

Profile tables. Each profile has two entries, used with displays on and with all CRTCs off: (power-state index, clock-mode index)
for each. "SH" profiles apply with at most one active CRTC, "MH" with more; "auto" means high on mains power and mid on battery. "dflt"
is the BIOS default power state; "B(n)" and "P(n)" are the n-th power state of type battery or performance in the BIOS table (the
default state when there is no such state); "idx" is B(0) on mobility chips and P(0) otherwise, "idx1" is B(1) on mobility and P(1)
otherwise. Values are written on/off; clock mode 0 where not given.

| Table (`init_profile`) | Used by | DEFAULT | LOW SH | MID SH | HIGH SH | LOW MH | MID MH | HIGH MH |
|---|---|---|---|---|---|---|---|---|
| r100 | R100 to RS480 (R100, R200, R300, R300 PCIe, RS400 ASIC tables) | dflt/dflt | 0/0 | 0/0 | dflt/0 | dflt/0 | dflt/0 | dflt/0 |
| r420 | R420, RS600, RS690, RV515, R520 tables | dflt/dflt | 0/0 | 1/0 | dflt/0 | dflt/0 | dflt/0 | dflt/0 |
| rs780, 2 states | RS780, RS880 | dflt/dflt | 0/0 | 0/0 | 1/0 | 0/0 | 0/0 | 1/0 |
| rs780, 3 states | RS780, RS880 | dflt/dflt | 1/1 | 1/1 | 2/1 | 1/1 | 1/1 | 2/1 |
| rs780, other | RS780, RS880 | dflt/dflt | 2/2 | 2/2 | 3/2 | 0/2 | 0/2 | 3/2 |
| r600, CHIP_R600 | R600 | dflt/dflt | dflt/dflt | dflt/dflt | dflt/dflt | dflt/dflt | dflt/dflt | dflt/dflt |
| r600, under 4 states | RV6xx, RV770 class, Evergreen | dflt/dflt, mode 2 on | 1/1, mode 0 | 1/1, mode 1 | 1/1, mode 2 | 2/2, mode 0 | 2/2, mode 1 | 2/2, mode 2 |
| r600, 4 or more states | same | dflt/dflt, mode 2 on | idx, mode 0 | idx, mode 1 | P(0), mode 2 | idx1, mode 0 | idx1, mode 1 | P(1), mode 2 |
| btc | Barts to Caicos, Cayman | dflt, mode 2 on | idx, mode 0 | idx, mode 1 | idx, mode 2 | idx, mode 0 | idx, mode 1 | idx, mode 2 |
| sumo | Sumo, Palm, Aruba, SI, CI, KV (only when DPM is off) | dflt, mode 0 | idx, mode 0 | idx, mode 0 | P(0), last mode | idx, mode 0 | idx, mode 0 | P(0), last mode |

In the r100 and r420 rows the pair is "displays on / displays off": the high and multi-head profiles run the default state when the
displays are on and state 0 when they are off; in the rs780 rows the pair is "on state / off state" with clock mode 0 throughout. For
btc the "idx" of every profile is B(0) on mobility and P(0) otherwise (the same state for single and multi head; only the clock mode
differs). "last mode" is the state's highest clock mode (number of clock modes - 1). With no active CRTC the "displays off" entry is
used. The R600 entry is a placeholder in the driver (all default).

Changing clocks in the profile and dynpm methods:

1. Wait for all rings to be idle (all fences signalled); unmap CPU mappings of VRAM buffers so nothing touches VRAM during the switch.
2. Hold vertical-blank interrupts on for the active CRTCs; wait for a vertical blank (up to 200 ms); dynpm proceeds only inside
   vertical blank.
3. Clamp the requested clocks to the BIOS defaults. If the engine clock goes down, do the voltage/misc step after the clock change,
   otherwise before. Set the engine clock, then the memory clock (where the family can change it).
4. On BARTS to CAYMAN with memory-controller firmware, the low and mid multi-head profiles keep the high profile's memory clock.
5. Recompute the display watermarks (family "bandwidth update").

After resume, and when DPM fails to start, BARTS to CAYMAN with MC firmware restore the default core voltage, memory-interface voltage,
engine clock and memory clock explicitly.

UVD and VCE activity is reported to DPM (which selects a UVD power state, and power-gates UVD when idle) or, without DPM, handled by
setting their clocks directly (section 13).

### 15.3 Thermal and fan

Thermal sensors, fan control and the hwmon interface are family specific (internal sensors from RV6xx, external I2C sensor chips
named by the BIOS power table). The common code exposes temperature, fan PWM (percent * 255 / 100) and PWM mode through the family
callbacks. See the family documents.

### 15.4 Reset

Reset kinds are family specific masks (graphics, compute, DMA, CP, RLC, SEM, IH, VMC, MC, display, GRBM; see the family documents).
The common procedure around a reset is in 7.5. The PCI-config reset (write 0x39d5e86b to config offset 0x7c) is the last resort on
Southern and Sea Islands.

## 16. Quirks and workarounds

| Condition | Action |
|---|---|
| Hybrid-graphics laptops: device/subsystem 6760/1025:0672, 6741/1043:108c, 6840/1043:2122, 6741/1043:2122, 6840/1043:2123 | do not use ATPX runtime power-off (PX disabled) |
| AGP card whose acceleration start-up fails | fall back to PCI GART (7.1 step 7) |
| Mobile TURKS with DPM | disable and re-enable DPM after start |
| RV200, RS200; RV100, RS100, RS200; R300 rev A11 | PLL access errata (6.2) |
| RS400, RS480, RS690, RS740 on x86 | GART table memory must be mapped uncached |
| Write-back on AGP or before R300 | not used; ring read pointers and fences are read from registers |
| RV610, RV630, RV620 | memory-controller workaround before starting UVD |
| RS780/RS880 devices 0x9616, 0x9611, 0x9613, 0x9711, 0x9713 | no UVD |
| UVD on AGP, RS780, RS880 | all UVD buffers forced into VRAM |
| Evergreen (CEDAR to HEMLOCK) | the old "accel working" query answers no; clients must use the second query |
| HAWAII | "accel working 2" answers 3 with new firmware, 2 with old (old firmware cannot do some operations), 0 without acceleration |
| RN50 | primary DAC always reported connected |
| Dell device 0x4850, subsystem 1028:2001 | different external TMDS (FP2) set-up |
| Apple laptop, device 0x71c5, subsystem 106b:0080 | LVTMA bit-depth fix |
| Apple iMac10,1, iMac11,1, iMac11,2 | DIG encoder chosen by link; iMac11,1 also sends DP video-on on pre-DCE4 |
| Apple machines, DCE3.2 | re-enable the panel power sequencer (register 0x7b0c) after enabling an LCD output |
| Travis DP bridge with LCD before DCE5 | sink power-down ordered after the transmitter disable |
| Nutmeg DP bridge | link rate fixed at 2.7 Gbit/s |
| AVIVO before DCE6, more than one CRTC enabled | cursor width adjustment at 128-pixel boundaries and at the frame end (12.13) |
| AUX native engine | byte-count register written twice |
| Legacy cursor after resume | cursor image must be in the first 128 MiB of VRAM |
| RV280-class internal TMDS | extra toggle of bit 22 in the TMDS PLL value |
| DCE8 BlankCRTC | VGA control bit 0 set around the table call |
| MSI | rules in section 14 |

## 17. Kernel-to-user interface

The device is a DRM device; all requests are DRM ioctls with command numbers `DRM_COMMAND_BASE (0x40) + n`. Numbers, constants and
structure layouts are in [RadeonKmsCore.Uapi.md](RadeonKmsCore.Uapi.md). The requests used by current user space (Mesa's radeon
winsys, the X driver):

| Request | n | Purpose |
|---|---|---|
| GEM_INFO | 0x1c | sizes of the GTT, VRAM and CPU-visible VRAM |
| GEM_CREATE | 0x1d | create a buffer: size, alignment, initial domain, flags (GTT write-combined, uncached, CPU access, no CPU access) |
| GEM_MMAP | 0x1e | get the mmap offset of a buffer |
| GEM_PREAD, GEM_PWRITE | 0x21, 0x22 | not implemented (return an error) |
| GEM_SET_DOMAIN | 0x23 | wait until the buffer is idle for CPU access |
| GEM_WAIT_IDLE | 0x24 | wait for a buffer's fences |
| CS | 0x26 | submit a command stream (section 10.5) |
| INFO | 0x27 | query (below) |
| GEM_SET_TILING, GEM_GET_TILING | 0x28, 0x29 | tiling flags and pitch of a buffer |
| GEM_BUSY | 0x2a | busy state and current domain |
| GEM_VA | 0x2b | map or unmap a buffer in the client's VM at a given address with page flags (readable 2, writable 4, snooped 16 as passed by user space). A request with VALID (1) or SYSTEM (8) set, an address below the reserved area, or another operation is rejected with `operation` = error; the kernel recomputes valid, system and snooped from the placement (9.3) |
| GEM_OP | 0x2c | get/set the initial domain of a buffer |
| GEM_USERPTR | 0x2d | create a buffer from user memory (flags: read-only, anonymous-only, validate, register) |

(The numbers are those of the header; check the companion file when implementing.)

Submission structure: number of chunks, a client id, a pointer to an array of chunk-header pointers, and on return the GART and VRAM
limits. Each chunk header: chunk id, length in words, pointer to data.

INFO: the caller passes a request number and a pointer; the kernel writes a 32-bit value unless noted.

| Request | Value |
|---|---|
| 0x00 DEVICE_ID | PCI device id |
| 0x01 NUM_GB_PIPES, 0x02 NUM_Z_PIPES | R300 to R500 pipe counts |
| 0x03 ACCEL_WORKING | acceleration usable (always 0 on CEDAR to HEMLOCK) |
| 0x04 CRTC_FROM_ID | in: KMS CRTC object id; out: hardware CRTC index |
| 0x05 ACCEL_WORKING2 | acceleration usable (HAWAII: 0, 2 or 3) |
| 0x06 TILING_CONFIG | family tiling configuration word (R600 and later) |
| 0x07 WANT_HYPERZ, 0x08 WANT_CMASK | in: 0 or 1; grants exclusive use to one client; out: granted or not |
| 0x09 CLOCK_CRYSTAL_FREQ | reference clock in kHz (stored value * 10) |
| 0x0a NUM_BACKENDS | render backends (backends per shader engine * shader engines from Cayman on) |
| 0x0b NUM_TILE_PIPES | tile pipes |
| 0x0c FUSION_GART_WORKING | 1 |
| 0x0d BACKEND_MAP | backend map |
| 0x0e VA_START | first usable VM address: 8 MiB (Cayman and later only) |
| 0x0f IB_VM_MAX_SIZE | maximum IB size in a VM, in words: 65536 |
| 0x10 MAX_PIPES | pipes per SIMD / compute units per shader array |
| 0x11 TIMESTAMP | 64-bit GPU clock counter (R600 and later) |
| 0x12 MAX_SE, 0x13 MAX_SH_PER_SE | shader engines, shader arrays per engine |
| 0x14 FASTFB_WORKING | direct frame-buffer access on IGP |
| 0x15 RING_WORKING | in: ring type (0 to 4); out: ring ready (DMA: either DMA ring) |
| 0x16 SI_TILE_MODE_ARRAY | 32 words (Tahiti and later) |
| 0x17 SI_CP_DMA_COMPUTE | 1 |
| 0x18 CIK_MACROTILE_MODE_ARRAY | 16 words (Bonaire and later) |
| 0x19 SI_BACKEND_ENABLED_MASK | enabled backend mask |
| 0x1a MAX_SCLK | maximum engine clock in kHz |
| 0x1b VCE_FW_VERSION, 0x1c VCE_FB_VERSION | VCE firmware and feedback versions (8.2) |
| 0x1d NUM_BYTES_MOVED, 0x1e VRAM_USAGE, 0x1f GTT_USAGE | 64-bit counters |
| 0x20 ACTIVE_CU_COUNT | active compute units / SIMDs |
| 0x21 CURRENT_GPU_TEMP | temperature in millidegrees, 0 if unknown |
| 0x22 CURRENT_GPU_SCLK, 0x23 CURRENT_GPU_MCLK | current engine and memory clock in MHz |
| 0x24 READ_REG | in: register offset; out: value, for the per-family whitelist below; any other offset fails with -EINVAL |
| 0x25 VA_UNMAP_WORKING | 1 |
| 0x26 GPU_RESET_COUNTER | number of GPU resets so far |

READ_REG whitelist (byte offsets; `*_get_allowed_info_register` in each family file):

| ASIC tables | Registers |
|---|---|
| R100 to R520 and RS600/RS690 (all pre-R600 tables) | none: every request fails |
| R600, RV6xx, RS780/RS880, RV770 class | GRBM_STATUS 0x8010, GRBM_STATUS2 0x8014, SRBM_STATUS 0x0e50, DMA_STATUS 0xd034, UVD_STATUS 0xf6bc |
| Evergreen, Sumo/Palm, Barts to Caicos | GRBM_STATUS 0x8010, GRBM_STATUS_SE0 0x8014, GRBM_STATUS_SE1 0x8018, SRBM_STATUS 0x0e50, SRBM_STATUS2 0x0ec4, DMA_STATUS 0xd034, UVD_STATUS 0xf6bc |
| Cayman, Aruba | as Evergreen, plus the second DMA engine's status 0xd834 |
| Southern Islands | as Cayman, plus GRBM_STATUS2 0x8008 |
| Sea Islands (CI and KV tables) | GRBM_STATUS 0x8010, GRBM_STATUS2 0x8008, GRBM_STATUS_SE0 to SE3 0x8014, 0x8018, 0x8038, 0x803c, SRBM_STATUS 0x0e50, SRBM_STATUS2 0x0e4c, SDMA0_STATUS 0xd034, SDMA1_STATUS 0xd834, UVD_STATUS 0xf6bc |

Mode setting, hot-plug, vertical blank events, page flips and PRIME buffer sharing use the generic DRM KMS interface. Sysfs
attributes of the device: `power_profile` (default, auto, low, mid, high), `power_method` (profile, dynpm), `power_dpm_state`
(battery, balanced, performance), `power_dpm_force_performance_level` (auto, low, high), and hwmon temperature and fan files.

Driver options that change hardware behaviour (defaults): GART size (auto), VM size 8 GiB, VM block size (auto), lockup timeout
10000 ms, MSI (auto), DPM (auto), AUX native engine (auto), page-flip interrupt use 2, UVD and VCE enabled, TV-out enabled, audio
(auto), PCIE gen 2 (auto), backlight control (auto), BAPM (auto), runtime power management (auto), AGP mode (auto).

## 18. Implementation checklist

1. Match the PCI id, get family and flags, detect the bus type (section 1, 7.1).
2. Map the register aperture (BAR 2, or BAR 5 from Bonaire) and implement direct, MM-indexed and the index/data accessors with
   locking, including the PLL errata (sections 5, 6).
3. Find and classify the BIOS; implement the ATOM interpreter ([AtomBios.md](AtomBios.md)) or the COMBIOS table reads and scripts
   (7.2, [RadeonKmsCore.Combios.md](RadeonKmsCore.Combios.md)).
4. Decide whether to post, and post through the BIOS init tables (7.3).
5. Read clock limits; implement the PLL divider searches (12.2, 15.1).
6. Size VRAM, place VRAM and GTT, build the GART with a dummy page and shadow (section 9; registers in the family documents).
7. Allocate the write-back page; create rings; implement emit, pad, commit and the free-space rule (10.1).
8. Load CP/RLC/MC microcode (family documents); start the rings; run ring tests.
9. Implement fences with the 32-to-64-bit extension and the half-second fallback check; then IBs and IB tests (10.2, 10.3, 10.6).
10. Enable interrupts with reference-counted sources; choose MSI by the rules (section 14).
11. Display: enumerate connectors and encoders from the BIOS (COMBIOS connector table or the built-in board tables on legacy chips);
    implement DDC (bit-bang first), then mode set for the chip's generation (legacy 12.3/12.4 with
    [RadeonKmsCore.LegacyDisplay.md](RadeonKmsCore.LegacyDisplay.md), or ATOM 12.5 to 12.10), LUT, cursor, page flip; connector
    detection and load detection by connector type, backlight, and HDMI/DP audio
    ([RadeonKmsCore.Platform.md](RadeonKmsCore.Platform.md) sections 3 to 5).
12. DisplayPort: AUX (ATOM table first, native engine optional), link configuration, link training (12.12).
13. Command-stream interface: chunk parsing, relocation handling, the family checker, VM page tables from Cayman on (9.3, 10.5).
14. Lockup detection and the reset procedure with ring replay (7.5).
15. Suspend and resume (7.5).
16. Power management: profile method first with the per-family profile tables (15.2), DPM from the family documents (section 15);
    UVD clock and power gating (13.1).
17. Platform: AGP with its mode quirks on AGP boards, ACPI ATIF/ATCS/ATPX on laptops ([RadeonKmsCore.Platform.md](RadeonKmsCore.Platform.md)
    sections 1 and 2).
18. UVD: firmware buffer, windows, start, ring, stream checker, UPLL (13.1). VCE: firmware (signature placement on 1.0), start,
    rings, stream checker (13.2).
19. User interface: GEM requests, INFO values, VA mapping (section 17).

## 19. Open gaps

Closed in this revision (where each answer now lives): COMBIOS tables and scripts ([RadeonKmsCore.Combios.md](RadeonKmsCore.Combios.md));
ATOM data-table and command-parameter layouts ([AtomBios.DataTables.md](AtomBios.DataTables.md),
[AtomBios.CommandParams.md](AtomBios.CommandParams.md)); legacy CRTC, encoders, load detection, TV-out and the hardware I2C engines
([RadeonKmsCore.LegacyDisplay.md](RadeonKmsCore.LegacyDisplay.md)); PLL flags and spread spectrum (12.8); 0x6940 (12.6); UVD windows,
clock and power gating (13.1); profile tables (15.2); READ_REG whitelist (17); AGP, ACPI, radeon audio, connector detection,
backlight and the Mesa winsys ([RadeonKmsCore.Platform.md](RadeonKmsCore.Platform.md)). DisplayPort MST: the radeon driver in Linux
7.4 has no MST support (`radeon_dp_mst.c` is absent from the tree; only the ATOM encoder-mode constant for MST remains), so the
mainline driver for these chips drives every DP output single-stream.

Every remaining gap falls into one of the four groups below.

### Needs a hardware test

A source documents the behaviour, or points to the likely answer, but only a board can confirm the register, the timing or the alias.

1. Hardware I2C on RS600, RS690, RS740 and on R600, RV610, RV630, RV670 (12.11). No driver in the trees searched (radeon, amdgpu,
   radeonfb, xf86-video-ati, Mesa) programs a native I2C engine on these chips. The radeon code leaves them on bit-banging with a
   "not implemented" note, and RV620 and later DCE3 chips use the ATOM table. It is unknown whether the R500 DC_I2C block at 0x7d30
   exists on these chips, and what prescale it needs. The only lead is non-mainline and was never run: xf86-video-ati 6.14.6 has a
   prescale formula for the ATOM ReadEDIDFromHWAssistedI2C table (LegacyDisplay companion section 10.2). The test: on an RS690 or
   RV630, program the DC_I2C sequence of LegacyDisplay 10.2 with the R520 prescale formula and read an EDID, then compare the
   result with the bit-banged read.
2. I2C prescale result (LegacyDisplay 10.2). The formulas are known, but no source states the bus frequency that the 128-based
   formula gives (RV380 to R580). The test: measure SCL on a scope while the driver reads an EDID through the hardware engine.
3. DENORM_CONTROL (0x6940) on DCE5 (12.6). Only the amdgpu DCE6, DCE8 and DCE10 headers name the register. There, bits 2:0 are
   DENORM_MODE, and amdgpu DC writes 1, 3 or 5 for 6, 10 or 12 bpc. Bit 4 (14-bit output) is named on DCE8 only. No DCE5 (Cayman,
   Barts to Caicos) header in the trees names the register. radeon writes 0 (unity) there, as on DCE6, which is the safe value. The
   test: on a DCE5 board, write 0x1f to 0x6940 + CRTC offset and read it back.
4. Southern Islands UVD cache-window aliasing (13.1). radeon programs 0xf4d8 to 0xf4ec; amdgpu `uvd_v3_1.c` programs 0xf608 to
   0xf61c. The test: on a Tahiti, Pitcairn, Verde or Oland board, write distinct values to UVD_VCPU_CACHE_OFFSET0 at 0xf608, read
   0xf4d8, then do the reverse. Also decode a stream with each driver's offsets.
5. RV730 SPLL_CHG_STATUS (7.2). radeon waits without limit for CG_SPLL_STATUS bit 1 around the disabled-ROM read. The other waits
   on that bit, and on the SPLL change bits of other generations, are bounded at 100 ms. The test: on an RV730, count how many 1 µs
   polls the bit takes for both transitions, to confirm that 100 ms is enough.
6. Legacy PPLL/P2PLL atomic-update bit (PPLL_REF_DIV bit 15, 12.3 step 8). The first wait has no bound in radeon or radeonfb;
   aty128fb uses 10 ms. The test: measure the clear time on R100, RV200, R300 and RV350 boards. Also check whether the R300
   revisions that radeonfb says never clear the bit really ignore the update.
7. TV-out flicker-filter index (LegacyDisplay 9.5). All four modes give flicker 3. The test: on an RV100 to RV410 board with
   S-video, confirm that the output is stable with the slope 2 / coefficient 0 entry, and find out whether a non-standard vertical
   total needs another entry.
8. TV load detection on RS400 and RS480 (LegacyDisplay 7.1). The driver turns it off because of false positives. The test: find
   out whether the R300-class probe is reliable there with longer settle times than the 4 ms and 6 ms used now.

### No public source

1. External SiI 1178 transmitter set-up. The driver recognises the chip but has no tested sequence. Its comment holds an untested
   one, which this document does not present as fact. Boards that need the chip rely on the COMBIOS EXT_TMDS script. Settling this
   needs a board with a SiI 1178 on the DVO port and an I2C trace of its firmware's set-up.
2. Legacy TV-out field meanings: most TV encoder fields (TV_MODULATOR_CNTL levels, the code-table words, TV_VSCALER bits,
   TV_UV_ADR). The trees give them only as the values the driver writes, and no register specification there defines them. The
   values work for the four 800x600 modes that the driver supports. Other modes cannot be derived without a specification.

### Hardware internals a driver does not need

1. COMBIOS AGP_CNTL bits 19:17. On chips before R200, radeon sets them as a "hardware workaround" (Platform companion section 1).
   xf86-video-ati 6.14.6 `radeon_dri.c` does the same, also without explaining it. No source names the bits. A driver only has to
   write the value as given; it never needs to read or interpret these bits.

### Covered by other documents

1. Family-specific parts: GART entry formats and registers, interrupt registers, CP packets, VM flush packets, the memory
   controller, DPM and thermal. They are in the family documents in the table of section 1, and this document does not repeat them:
   [R300.md](R300.md) (R100 to RS740), [R600R700.md](R600R700.md), [EvergreenNorthernIslands.md](EvergreenNorthernIslands.md) and
   [SouthernSeaIslands.md](SouthernSeaIslands.md).
