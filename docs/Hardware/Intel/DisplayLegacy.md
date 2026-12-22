# Intel legacy display engine (Gen2 to Gen8)

The display engine of Intel integrated graphics from the i830 (2002) to Broadwell and Cherryview (2015): pipes, planes, cursors, the
display PLLs, the panel fitter, the south display in the PCH with its FDI link, and every output type these chips drive (analog VGA,
LVDS, DVO, SDVO, TV, HDMI, DisplayPort, eDP, MIPI DSI). Skylake and later engines (universal planes, DBUF, DMC firmware) are a different
design and are described in [DisplaySkylakeAndLater.md](DisplaySkylakeAndLater.md).

Companion files (generated from the register headers, they are the complete register list):

- [DisplayLegacy.Registers.md](DisplayLegacy.Registers.md): every MMIO register of the legacy display engine with its fields.
- [DisplayLegacy.Sideband.md](DisplayLegacy.Sideband.md): Valleyview/Cherryview DPIO PHY registers, the IOSF sideband units (Punit,
  CCK, Bunit, FLISDSI) and the MIPI DSI controller registers.
- [DisplayLegacy.Tables.md](DisplayLegacy.Tables.md): Haswell/Broadwell DDI buffer translation tables, the WRPLL ppm budget, the
  Pineview self-refresh latency table and the SDVO command constants.
- [DisplayLegacy.Overlay.md](DisplayLegacy.Overlay.md): the video overlay register image, its default filter coefficients and
  constants (section 5.3.1).
- [DisplayLegacy.Tv.md](DisplayLegacy.Tv.md): the TV encoder mode table, colour conversion, video levels, the 206-dword filter
  table and the TV register constants (section 12.13.4).
- [DisplayLegacy.Sdvo.md](DisplayLegacy.Sdvo.md): byte layouts of every SDVO command argument and reply (section 12.13).
- [DisplayLegacy.Dvo.md](DisplayLegacy.Dvo.md): DVO port bits and the register constants and tables of the six DVO encoder chips
  (section 12.13.3).
- [DisplayLegacy.Gpio.md](DisplayLegacy.Gpio.md): Valleyview and Cherryview SoC GPIO pad tables for the VBT GPIO element
  (section 12.22.2).

If an offset quoted in the prose below disagrees with a companion table, the companion table is right (it is generated). The PCH
AUX channel registers are at `0xE4110`, `0xE4210` and `0xE4310` for channels B, C and D (`0xE4010 + 0x100 * channel`), with the
data registers at `+4` to `+0x14`.

## 1. Scope and identification

### 1.1 Generations

| Display generation | Platforms | South display | Pipes | Notes |
|---|---|---|---|---|
| Gen2 | i830, i845G, i85x (855GM), i865G | none (single chip, "GMCH display") | 2 (i830, i85x), 1 (i845G, i865G) | DVO ports, LVDS on mobile, 8xx PLL |
| Gen3 | i915G/GM, i945G/GM, G33/Q33/Q35, Pineview (Atom N4xx/D5xx) | none | 2 | SDVO B/C, LVDS, TV on mobile, 9xx PLL |
| Gen4 | i965G/Q, i965GM (Crestline), G45/Q45/G41 (Eaglelake), GM45 (Cantiga) | none | 2 | G4x adds native HDMI and DisplayPort |
| Gen5 | Ironlake desktop (Clarkdale) and mobile (Arrandale) | Ibex Peak (IBX) | 2 | CPU/PCH split, FDI, CPU eDP on port A |
| Gen6 | Sandy Bridge | Cougar Point (CPT) | 2 | |
| Gen7 | Ivy Bridge | CPT or Panther Point (PPT, same as CPT for display) | 3 | third pipe shares FDI lanes with pipe B |
| Gen7 | Valleyview (Bay Trail) | none (GMCH-style, display at `0x180000`) | 2 | DPIO PHY over IOSF sideband, MIPI DSI |
| Gen7.5 | Haswell | Lynx Point (LPT-H, LPT-LP) | 3 + eDP transcoder | DDI ports A to E, power well, IPS, PSR |
| Gen8 | Broadwell | LPT or Wildcat Point (WPT, same as LPT for display) | 3 + eDP transcoder | as Haswell, variable CDCLK |
| Gen8 | Cherryview (Braswell) | none (GMCH-style, display at `0x180000`) | 3 | two DPIO PHYs, ports B/C/D, MIPI DSI |

"GMCH display" below means every platform without a PCH display part: Gen2 to Gen4, Valleyview and Cherryview. "PCH split" means
Ironlake, Sandy Bridge, Ivy Bridge, Haswell and Broadwell. "DDI platforms" means Haswell and Broadwell.

### 1.2 PCI device IDs (vendor `0x8086`, class `0x0300`, device 0:2.0)

| Platform | Device IDs |
|---|---|
| i830 | `3577` |
| i845G | `2562` |
| i85x | `3582`, `358E` |
| i865G | `2572` |
| i915G | `2582`, `258A` |
| i915GM | `2592` |
| i945G | `2772` |
| i945GM | `27A2`, `27AE` |
| i965G/Q | `2972`, `2982`, `2992`, `29A2` |
| G33/Q33/Q35 | `29B2`, `29C2`, `29D2` |
| i965GM | `2A02`, `2A12` |
| GM45 | `2A42` |
| G45/Q45/G41 | `2E02`, `2E12`, `2E22`, `2E32`, `2E42`, `2E92` |
| Pineview | `A001` (desktop), `A011` (mobile) |
| Ironlake | `0042` (desktop), `0046` (mobile) |
| Sandy Bridge | desktop `0102`, `010A`, `0112`, `0122`; mobile `0106`, `0116`, `0126` |
| Ivy Bridge | mobile `0156`, `0166`; desktop `0152`, `015A`, `0162`, `016A` |
| Valleyview | `0F30`, `0F31`, `0F32`, `0F33` |
| Haswell | `04x2`, `04x6`, `04xA`, `04xB`, `04xE`, the same with `0C` (SDV) and `0D` (Crystal Well) as high byte, for x = 0, 1, 2 |
| Haswell ULT | `0A02`, `0A06`, `0A0A`, `0A0B`, `0A12`, `0A16`, `0A1A`, `0A1B`, `0A22`, `0A26`, `0A2A`, `0A2B`, `0A2E` |
| Haswell ULX | `0A0E`, `0A1E` |
| Broadwell | `16x2`, `16x6`, `16xA`, `16xB`, `16xD`, `16xE` for x = 0, 1, 2, 3 (ULT: `16x6`, `16xB`; ULX: `16xE`) |
| Cherryview | `22B0`, `22B1`, `22B2`, `22B3` |

### 1.3 Capabilities per platform

| Platform | Outputs | Features that differ |
|---|---|---|
| i830 | DVO A/B/C, LVDS, VGA | mobile; overlay; cursor and overlay registers take physical addresses; pipes must never be disabled |
| i845G | DVO B/C, VGA | one pipe; 256-entry gamma; cursor of the 845 type (`CURSIZE`, variable size) |
| i85x | DVO B/C, LVDS, VGA | mobile; FBC; cursor and overlay need physical addresses |
| i865G | DVO B/C, VGA | one pipe; FBC; 845-type cursor |
| i915G | SDVO B/C, VGA | overlay; cursor needs a physical address |
| i915GM | SDVO B/C, LVDS, TV, VGA | FBC; overlay; cursor needs a physical address |
| i945G | SDVO B/C, VGA | hotplug interrupts; cursor needs a physical address |
| i945GM | SDVO B/C, LVDS, TV, VGA | hotplug; FBC; cursor needs a physical address |
| G33, Pineview | SDVO B/C, VGA (+LVDS on mobile Pineview) | hotplug; Pineview has its own PLL divider coding |
| i965G | SDVO B/C, VGA | hotplug; overlay |
| i965GM | SDVO B/C, LVDS, TV, VGA | hotplug; FBC; overlay |
| G45 | SDVO/HDMI B/C, DP B/C/D, VGA | hotplug |
| GM45 | as G45 plus LVDS, TV | FBC |
| Ironlake | eDP A, SDVO/HDMI B, HDMI C/D, DP B/C/D (PCH), LVDS, VGA | FBC on mobile; 1024-entry 10-bit gamma |
| Sandy Bridge | as Ironlake | FBC |
| Ivy Bridge | as Ironlake | 3 pipes; FBC; split gamma |
| Valleyview | HDMI/DP B and C, VGA, DSI A/C | 2 sprites per pipe |
| Haswell, Broadwell | DDI A (eDP), B, C, D (HDMI/DP), E (FDI to the PCH VGA DAC, or DP) | DP MST, PSR, IPS, FBC, audio, power well |
| Cherryview | HDMI/DP B, C, D, DSI A/C | 3 pipes; CGM colour block on every pipe |

Gamma table sizes: every GMCH part has the 256-entry 8-bit legacy palette. i845G, i865G, i915G, i945G and G33 have only that. i830,
i85x, i915GM, i945GM, Pineview, all Gen4 parts and Valleyview also have a 10-bit mode of 129 points (Gen2/Gen3: "value and slope"
pairs; Gen4 and VLV: 10.6 fixed point pairs plus `PIPEGCMAX` for the 129th point; section 5.6). Ironlake and Sandy Bridge: 1024
entries of 10 bits. Ivy Bridge, Haswell, Broadwell: 1024-entry gamma plus a 1024-entry (split 512/512) degamma. Cherryview: 65-entry
degamma and 257-entry gamma in the CGM block.

### 1.4 Detecting the PCH

On PCH-split platforms the south display type is found by scanning for an ISA bridge (PCI class `0x0601`, vendor `0x8086`) and
masking its device ID with `0xFF80`:

| Masked ID | PCH | Used with |
|---|---|---|
| `0x3B00` | Ibex Peak (IBX) | Ironlake |
| `0x1C00` | Cougar Point (CPT) | Sandy Bridge, Ivy Bridge |
| `0x1E00` | Panther Point (PPT): treat as CPT | Sandy Bridge, Ivy Bridge |
| `0x8C00` | Lynx Point (LPT-H) | Haswell, Broadwell |
| `0x9C00` | Lynx Point LP (LPT-LP) | Haswell ULT/ULX, Broadwell ULT/ULX |
| `0x8C80` | Wildcat Point (WPT-H): treat as LPT-H | Haswell, Broadwell |
| `0x9C80` | Wildcat Point LP: treat as LPT-LP | Haswell, Broadwell |

A virtual machine may present an ISA bridge that is a virtual PCH: masked ID `0x7100` (P2X) or `0x7000` (P3X), or masked ID `0x2900`
with the Red Hat/Qumranet subsystem vendor and the QEMU subsystem device ID (the QEMU Q35 bridge is `0x2918`). Then pick the PCH by CPU
generation (IBX for Ironlake, CPT for Sandy/Ivy Bridge, LPT-LP for ULT/ULX parts and LPT-H for the other Haswell/Broadwell parts).

### 1.5 Fuses and straps that remove display features

- Gen7/Gen8 PCH-split: the display is absent when `FUSE_STRAP` (`0x42014`) has `ILK_INTERNAL_DISPLAY_DISABLE`, or `SFUSE_STRAP`
  (`0xC2014`) has `SFUSE_STRAP_DISPLAY_DISABLED`, or (CPT only) `SFUSE_STRAP_FUSE_LOCK` is clear.
- Ivy Bridge: `FUSE_STRAP` bit `IVB_PIPE_C_DISABLE` removes pipe C.
- Haswell: `FUSE_STRAP` bit `HSW_CDCLK_LIMIT` caps CDCLK at 450 MHz. `FUSE_STRAP3` bit `HSW_REF_CLK_SELECT` selects a 24 MHz
  non-SSC reference for the WRPLLs instead of 135 MHz.
- Port presence: `DP_DETECTED`/`SDVO_DETECTED`/`ADPA` strap bits in each port register on GMCH and IBX/CPT platforms,
  `SFUSE_STRAP_DDIB/C/D_DETECTED` and `DDI_BUF_CTL(A)` bit `DDI_INIT_DISPLAY_DETECTED` on DDI platforms, `DDI_A_4_LANES` in
  `DDI_BUF_CTL(A)` telling whether port A has four lanes (then port E does not exist).

## 2. Sources

Linux kernel at commit `21eda3ea` (7.4-rc7). All paths are under `linux/drivers/gpu/drm/i915/` unless noted. The Mesa tree has no
display code and was not used for this document. Other trees, named beside each fact they support: igt-gpu-tools (`lib/intel_reg.h`,
`tools/intel_audio_dump.c`), xf86-video-intel (`src/legacy/i810/i810_reg.h`, `src/legacy/i810/i810_driver.c`, the SNA overlay
defaults), xf86-video-intel 2.9.1 (`src/i830_video.c`, the computed overlay filter, shallow-cloned at that tag), and the Linux
`gma500` driver (`linux/drivers/gpu/drm/gma500/psb_intel_sdvo.c`, `psb_intel_reg.h`).

Intel PRMs (the x.org copies answer with HTTP 403 or 418 to direct fetches; read through the Internet Archive's copies of
`www.x.org/docs/intel/`), named beside each fact they support:

| PRM | Used for |
|---|---|
| Intel 965 Express Chipset Family PRM, Volume 3 "Display Registers" | timing field widths, `DSPCNTR` formats, overlay filter coefficient format |
| Intel G45 Express Chipset PRM, Volume 3 "Display Registers" | timing field widths |
| Sandy Bridge PRM Volume 3 Part 2 (display registers) and Part 3 (south display engine) | timing widths, pipe CSC pre-offsets |
| Ivy Bridge PRM Volume 3 Part 3 (display registers) | timing widths, `CSC_PREOFF`/`CSC_POSTOFF` |
| Broadwell PRM Volume 2c "Command Reference: Registers", Volume 11 "Display", Volume 14 "Workarounds" | timing widths, CSC offsets, `SRD_CTL`, audio ELD buffer, package C8 sequences |

No Haswell, Valleyview, Ironlake, Gen3 or Gen2 display register PRM could be obtained (HTTP 403/404 on every copy tried); the
Cherryview volumes that could be read (2c registers, 12 display) contain no display-engine registers beyond VGA.

| Area | Files |
|---|---|
| Register definitions | `display/intel_display_regs.h`, `display/i9xx_plane_regs.h`, `display/intel_sprite_regs.h`, `display/intel_cursor_regs.h`, `display/intel_pfit_regs.h`, `display/intel_color_regs.h`, `display/intel_fdi_regs.h`, `display/intel_crt_regs.h`, `display/intel_lvds_regs.h`, `display/intel_dvo_regs.h`, `display/intel_tv_regs.h`, `display/intel_pps_regs.h`, `display/intel_backlight_regs.h`, `display/intel_gmbus_regs.h`, `display/intel_dp_aux_regs.h`, `display/i9xx_wm_regs.h`, `display/intel_fbc_regs.h`, `display/intel_audio_regs.h`, `display/intel_sbi_regs.h`, `display/intel_vga_regs.h`, `display/intel_pipe_crc_regs.h`, `display/intel_psr_regs.h`, `display/intel_dip_regs.h`, `display/vlv_dpio_phy_regs.h`, `display/vlv_dsi_regs.h`, `display/vlv_dsi_pll_regs.h`, `vlv_iosf_sb_reg.h`, `i915_reg.h`, `linux/include/drm/intel/mchbar_regs.h`, `linux/include/drm/intel/pci_config.h`, `linux/include/drm/intel/intel_gmd_interrupt_regs.h`, `linux/include/drm/intel/intel_pcode_regs.h` |
| Platform tables, register bases, IDs | `display/intel_display_device.c`, `linux/include/drm/intel/pciids.h`, `display/intel_pch.c` (PCH IDs, PCH clock gating) |
| Mode setting order, timings, M/N | `display/intel_display.c`, `display/i9xx_display_sr.c`, `display/hsw_ips.c` |
| PLLs | `display/intel_dpll.c` (Gen2 to Gen7, VLV, CHV), `display/intel_dpll_mgr.c` (PCH PLLs, WRPLL, SPLL, LCPLL), `display/intel_pch_refclk.c`, `display/intel_sbi.c`, `display/intel_cdclk.c` |
| FDI and PCH transcoder | `display/intel_fdi.c`, `display/intel_pch_display.c` |
| Outputs | `display/intel_crt.c`, `display/intel_lvds.c`, `display/intel_dvo.c`, `display/intel_sdvo.c`, `display/intel_sdvo_regs.h`, `display/intel_tv.c`, `display/g4x_hdmi.c`, `display/intel_hdmi.c`, `display/g4x_dp.c`, `display/intel_dp.c`, `display/intel_dp_link_training.c`, `display/intel_dp_aux.c`, `display/intel_ddi.c`, `display/intel_ddi_buf_trans.c`, `display/vlv_dsi.c`, `display/vlv_dsi_pll.c` |
| Buses and panel | `display/intel_gmbus.c`, `display/intel_pps.c`, `display/intel_backlight.c` |
| Planes | `display/i9xx_plane.c`, `display/intel_sprite.c`, `display/intel_cursor.c`, `display/intel_overlay.c`, `display/intel_pfit.c`, `display/intel_color.c` |
| Watermarks, FBC | `display/i9xx_wm.c`, `display/intel_fbc.c` |
| VLV/CHV PHY and sideband | `display/intel_dpio_phy.c`, `vlv_iosf_sb.c`, `display/vlv_sideband.c`, `display/vlv_clock.c` |
| Overlay, TV, DVO, SDVO extras | `display/intel_overlay.c`, `i915_overlay.c`, `display/dvo_sil164.c`, `display/dvo_ch7xxx.c`, `display/dvo_ch7017.c`, `display/dvo_ivch.c`, `display/dvo_tfp410.c`, `display/dvo_ns2501.c` |
| PSR, MST, audio, HDCP, eDP DPCD backlight | `display/intel_psr.c`, `display/intel_dp_mst.c`, `display/intel_audio.c`, `display/intel_hdcp.c`, `display/intel_dp_aux_backlight.c`, `linux/drivers/gpu/drm/display/drm_dp_helper.c`, `linux/include/drm/display/drm_dp.h` |
| DSI panel support outside i915 | `display/intel_dsi_vbt.c`, `display/intel_dsi_dcs_backlight.c`, `display/intel_bios.c`, `linux/drivers/pinctrl/intel/pinctrl-baytrail.c`, `linux/drivers/pinctrl/intel/pinctrl-cherryview.c`, `linux/drivers/pwm/pwm-crc.c`, `linux/drivers/pwm/pwm-lpss.c`, `linux/drivers/pwm/pwm-lpss-platform.c`, `linux/drivers/gpio/gpio-crystalcove.c`, `linux/drivers/mfd/intel_soc_pmic_crc.c`, `linux/drivers/acpi/pmic/intel_pmic*.c`, `linux/include/video/mipi_display.h` |
| Power, interrupts | `display/intel_display_power_well.c`, `display/intel_display_power_map.c`, `display/intel_display_irq.c`, `display/intel_hotplug_irq.c`, `display/intel_hotplug.c`, `display/intel_fifo_underrun.c`, `display/intel_vblank.c`, `i915_irq.c`, `i915_pci.c` (which parts lose the display on a GT reset) |

## 3. Hardware overview

### 3.1 Blocks

```
              +---------+   +-------+   +------------+   +------------+      GMCH: port (ADPA, LVDS, DVO/SDVO, HDMI, DP, TV)
 framebuffer  | planes  |   | pipe  |   | panel      |   | transcoder |----> PCH split: FDI TX --lanes--> FDI RX -> PCH transcoder
 (GGTT) ----> | primary |-->| blend |-->| fitter     |-->| (timing    |                                          -> PCH port
              | sprite  |   | gamma |   | (scaler)   |   |  generator)|      DDI: DDI buffer -> port (DP/HDMI), DDI E -> FDI
              | cursor  |   | CSC   |   +------------+   +------------+
              +---------+   +-------+          ^ dot clock from DPLL / PCH DPLL / WRPLL / SPLL / LCPLL / DPIO PLL
```

- A **plane** fetches pixels from graphics memory (an offset in the global GTT, see [MemoryAndSubmission.md](MemoryAndSubmission.md))
  into a FIFO. Each pipe has one primary plane, a cursor, and from Ironlake on one sprite (Valleyview/Cherryview: two sprites; G4x:
  one video sprite). Gen2 to Gen4 also have one legacy video overlay for the whole device.
- A **pipe** blends its planes, applies gamma and (Ironlake and later, Cherryview) a colour-space matrix, and feeds the panel fitter.
- The **transcoder** generates timings. Before Haswell pipe N and transcoder N are one unit and share one register block. Haswell and
  Broadwell add the eDP transcoder, which can take its pixels from any pipe and drives DDI A.
- The **dot clock** comes from a DPLL: two (three on Cherryview) on GMCH chips inside the GPU; on Ironlake to Ivy Bridge two PLLs in
  the PCH (and a fixed-frequency PLL for CPU eDP); on Haswell/Broadwell WRPLL1/2, SPLL and three taps of LCPLL; on
  Valleyview/Cherryview a PLL per pipe inside the DPIO PHY, programmed over the sideband.
- **PCH split**: the CPU pipe sends its pixels over FDI (a DisplayPort-like 2.7 Gbit/s link of up to four lanes) to an FDI receiver in
  the PCH, where a PCH transcoder regenerates timings and feeds the port (VGA, LVDS, SDVO, HDMI, DP). CPU eDP on port A bypasses FDI.
  On Haswell/Broadwell only the VGA DAC is left in the PCH: it is fed by DDI E in FDI mode through PCH transcoder A.

### 3.2 Pipe-to-output routing

- GMCH and IBX: every port register has a pipe select field (one bit, two on Cherryview). A port takes the pipe named there.
- CPT/PPT: port registers carry a two-bit pipe select (`*_PIPE_SEL_CPT`); DP ports additionally need `TRANS_DP_CTL(pipe)` to name the
  port, because on CPT the PCH transcoder selects its DP port rather than the reverse.
- DDI: `TRANS_DDI_FUNC_CTL(transcoder)` names the DDI port and mode; `PORT_CLK_SEL(port)` names the PLL feeding the port and
  `TRANS_CLK_SEL(transcoder)` names the port whose clock the transcoder uses.
- Gen2/Gen3 primary planes can be attached to either pipe (`DISP_PIPE_SEL` in `DSPCNTR`). On Gen2/Gen3 mobile chips with FBC, plane A
  is put on pipe B and plane B on pipe A, because only plane A can be compressed and the LVDS panel is on pipe B. From Gen4 use
  plane N on pipe N; from Gen5 the select does not exist.

### 3.3 Reference clocks

| Platform | PLL reference |
|---|---|
| Gen2 | 48 MHz |
| Gen3, Gen4 | 96 MHz |
| any GMCH with LVDS spread spectrum | the frequency given by the VBT (`lvds_ssc_freq`, 66, 96 or 100 MHz), selected with `PLLB_REF_INPUT_SPREADSPECTRUMIN` |
| Ironlake to Ivy Bridge (PCH PLLs) | 120 MHz (LVDS with SSC: the VBT value, usually 100 or 120 MHz) |
| Valleyview, Cherryview | 100 MHz |
| Haswell, Broadwell WRPLL | 2700 MHz LC reference; SSC reference 135 MHz; non-SSC 135 MHz or 24 MHz by `HSW_REF_CLK_SELECT` |

"Raw clock" (`rawclk`), used by the AUX channel dividers, the PPS divider and the backlight PWM: on PCH platforms the PCH raw clock
(`PCH_RAWCLK_FREQ` at `0xC6204`, 125 MHz on IBX/CPT, 24 MHz on LPT-LP class parts); on G4x and Pineview the front-side-bus-derived
HRAWCLK read from `CLKCFG` (see [Gen4Gen5.md](Gen4Gen5.md)); on Valleyview/Cherryview 200 MHz from the CCK
(`RAWCLK_FREQ_VLV` at `0x186024` is written with the value in MHz).

## 4. Bus resources

- PCI device 0:2.0. BAR 0 is the MMIO (and, from Gen4, GTT) BAR; the display registers live in its MMIO half. Gen2 uses BAR 1 for
  MMIO and BAR 0 for the aperture. See the per-generation documents ([Gen3.md](Gen3.md), [Gen4Gen5.md](Gen4Gen5.md),
  [Gen6SandyBridge.md](Gen6SandyBridge.md), [Gen7IvyBridgeHaswell.md](Gen7IvyBridgeHaswell.md), [Gen8Broadwell.md](Gen8Broadwell.md))
  for BAR sizes and the GTT.
- Display registers start at offset 0 of the MMIO BAR, except on Valleyview and Cherryview where the whole display block is displaced
  by `0x180000` (`DB` in the companion tables). PCH display registers are at `0xC0000` to `0xFFFFF` of the same BAR.
- PCI configuration registers used by the display: `GCFGC` (`0xF0`, word, Gen3+; on i85x `HPLLCC` at `0xC0` of device 0:0.3)
  for the display core clock, `BSM` (`0x5C`) for stolen memory (FBC buffer), `LBB`/`LBPC` (`0xF4`, byte) legacy backlight brightness,
  `ASLS` (`0xFC`) OpRegion address (VBT). See `pci_config.h` rows in the companion.
- MCHBAR (host bridge memory-mapped registers, mirrored into the GPU BAR at `0x10000` on Gen2 to Gen5 and at `0x140000` on Gen6+):
  `HPLLVCO` (`0x10C38`), `HPLLVCO_MOBILE` (`0x10C0F`), `MLTR_ILK` (`0x11222`), `MCH_SSKPD` (`0x145D10`), `D_COMP_HSW` (`0x145F0C`),
  `CLKCFG` and the Pineview/Ironlake memory timing registers.
- One interrupt line (INTx or MSI) shared with the render engine; the display bits are described in section 14.
- Legacy VGA I/O ports `0x3C0` to `0x3DF` (and VGA memory) are decoded until the VGA plane is disabled (section 7.3).

### 4.1 Pipe, transcoder and cursor register bases

Register addresses in the companion are written `PB(pipe)+X`, `TB(trans)+X` and `CB(pipe)+X`, where `X` is the pipe A address and
the base term is `DB` plus the displacement below. Example: `TRANSCONF` for pipe C on Cherryview is
`0x180000 + (0x74000 - 0x70000) + 0x70008 = 0x1F4008`.

| Unit | Address of instance A | B | C | EDP (HSW/BDW only) |
|---|---|---|---|---|
| Pipe block `PB` (PIPEDSL, PIPECONF/TRANSCONF, PIPESTAT, frame counters, plane registers) | `0x70000` | `0x71000` | `0x72000` (IVB, HSW, BDW), `0x74000` (CHV) | `0x7F000` |
| Transcoder block `TB` (timings, PIPESRC, M/N, DDI function) | `0x60000` | `0x61000` | `0x62000` (IVB, HSW, BDW), `0x63000` (CHV) | `0x6F000` |
| Cursor block `CB` | `0x70080` | `0x700C0` (GMCH, ILK, SNB, VLV, CHV), `0x71080` (IVB, HSW, BDW) | `0x72080` (IVB, HSW, BDW), `0x700E0` (CHV) | none |

Other bases:

- Panel power sequencer block `PPS`: `0x61200` on GMCH, `0x1E1200` on Valleyview/Cherryview (two instances `0x100` apart, one per
  pipe A/B), `0xC7200` on PCH platforms.
- GMBUS and GPIO block: `0x5100`/`0x5010` on GMCH, `0x180000` higher on Valleyview/Cherryview, `0xC0000` higher on PCH platforms.
  `GPIO(n)` is at base + `0x5010 + 4*n`.
- i845G and i865G have only pipe A, plane A and cursor A.

## 5. Register reference

All registers are 32 bits, little endian, read/write unless noted. The complete lists with every field are in
[DisplayLegacy.Registers.md](DisplayLegacy.Registers.md) and [DisplayLegacy.Sideband.md](DisplayLegacy.Sideband.md); this section
explains the groups and the registers whose behaviour is not obvious from the field names. Field names are the ones in the companion.

### 5.1 Pipe and transcoder timing

| Register | Pipe A address | Content |
|---|---|---|
| `TRANS_HTOTAL` | `0x60000` | bits 15:0 active width - 1; bits 31:16 total - 1 (field widths per platform: see the table below) |
| `TRANS_HBLANK` | `0x60004` | low half blank start - 1, high half blank end - 1 |
| `TRANS_HSYNC` | `0x60008` | low half sync start - 1, high half sync end - 1 |
| `TRANS_VTOTAL` | `0x6000C` | low half active lines - 1, high half total lines - 1 |
| `TRANS_VBLANK` | `0x60010` | low half blank start - 1, high half blank end - 1 |
| `TRANS_VSYNC` | `0x60014` | low half sync start - 1, high half sync end - 1 |
| `PIPESRC` | `0x6001C` | high half source width - 1, low half source height - 1 (the size the planes are composed in, before the panel fitter) |
| `BCLRPAT` | `0x60020` | border colour (GMCH only) |
| `TRANS_VSYNCSHIFT` | `0x60028` | Gen4+: horizontal position of the second field's vertical sync for interlaced modes |
| `TRANS_MULT` | `0x6002C` | HSW/BDW: pixel multiplier - 1 |
| `PIPE_DATA_M1`/`N1`, `PIPE_LINK_M1`/`N1` | `0x60030`, `0x60034`, `0x60040`, `0x60044` | DP/FDI M/N values; `DATA_M` bits 30:25 carry the transfer unit size - 1 |
| `PIPE_DATA_M2`/`N2`, `PIPE_LINK_M2`/`N2` | `0x60038`, `0x6003C`, `0x60048`, `0x6004C` | second M/N set for reduced refresh rate (Gen5 to Gen7, CHV, HSW/BDW eDP transcoder only) |
| `PIPE_DATA_M_G4X` and friends | `0x70050`.. | G4x and VLV/CHV location of the M/N registers (per pipe, see companion) |
| `TRANSCONF` (`PIPECONF`) | `0x70008` | enable (bit 31), state (bit 30, read-only, Gen4+), double-wide (bit 30 on Gen2/3 i.e. before the state bit existed), interlace mode, bits per colour, dither, gamma mode, colour range |
| `PIPEDSL` | `0x70000` | current scan line (bit 31 = field); read-only |
| `PIPESTAT` | `0x70024` | GMCH: interrupt status (low 16 bits, write 1 to clear) and enables (high 16 bits) for this pipe |
| `PIPEFRAME`/`PIPEFRAMEPIXEL` | `0x70040`, `0x70044` | Gen3/i965 frame counter split over two registers (high 16 bits in `PIPEFRAME`, low 8 bits in the top byte of `PIPEFRAMEPIXEL`; read high, low, high until stable) |
| `PIPE_FRMCOUNT_G4X`, `PIPE_FLIPCOUNT_G4X` | `0x70040`, `0x70044` | G4x and later: 32-bit frame and flip counters. Gen2 has no frame counter |
| `PIPE_MISC` | `0x70030` | Broadwell: bits per colour, dither, YUV output |
| `WM_LINETIME` | `0x45270 + 4*pipe` | HSW/BDW: line time in 1/8 microsecond units (bits 8:0), IPS line time (bits 24:16) |

Implemented field widths. The driver writes each value into a 16-bit half; the hardware uses only the low bits listed here, and
the mode limits below are what keep the values inside them:

| Platform | Active / blank start / sync start (low half) | Total / blank end / sync end (high half) | Mode limits (hdisplay, vdisplay, htotal, vtotal) | Source |
|---|---|---|---|---|
| Gen2 (i830 to i865) | horizontal and vertical active: 11 bits (10:0); horizontal blank start and sync start: 12 bits (11:0) | 12 bits (27:16) | 2048, 2048, 4096, 4096 | field masks: xf86-video-intel `src/legacy/i810/i810_reg.h` (`I830_HTOTAL_MASK` `0x0FFF0000`, `I830_HACTIVE_MASK` `0x7FF`, `I830_HBLANKSTART_MASK` `0xFFF`, and the same for V); limits: Linux `intel_mode_valid` |
| Gen3 (i915 to i945, G33, Pineview), Valleyview, Cherryview | not documented in any readable source; Linux limits only | not documented | 4096, 4096, 8192, 8192 | Linux `intel_mode_valid` |
| i965, G4x, Sandy Bridge, Ivy Bridge (CPU pipe/transcoder) | horizontal and vertical active: 12 bits (11:0); horizontal and vertical blank start and sync start: 13 bits (12:0) | 13 bits (28:16) | 4096, 4096, 8192, 8192 | widths: Intel 965 Express Chipset Family PRM Volume 3 and G45 PRM Volume 3 ("Display Registers", `HTOTAL_A`..`VSYNC_A`), Sandy Bridge PRM Volume 3 Part 2 and Ivy Bridge PRM Volume 3 Part 3 (`HTOTAL`..`VSYNC`); limits: Linux `intel_mode_valid`. Ironlake (no PRM available) is limited by Linux the same way |
| Haswell, Broadwell (CPU transcoders A to C and eDP) | horizontal active, all blank/sync starts: 13 bits (12:0); vertical active: 12 bits (11:0) | 13 bits (28:16) | 8192 (4096 when the output goes over FDI), 4096, 8192, 8192 | widths: Broadwell PRM Volume 2c (`TRANS_HTOTAL` .. `TRANS_VSYNC`); Haswell assumed equal (no Haswell register PRM could be read; Linux treats both alike); limits: Linux `intel_mode_valid` |
| PCH transcoders (Ibex Peak, Cougar Point, Panther Point, Lynx Point) | horizontal and vertical active: 12 bits (11:0); blank and sync starts: 13 bits (12:0) | 13 bits (28:16) | as the CPU side | Sandy Bridge PRM Volume 3 Part 3 (South Display Engine `HTOTAL`..`VSYNC`), Broadwell PRM Volume 2c (LPT:H `TRANS_HTOTAL_A`, `0xE0000`) |

`PIPESRC`: horizontal source size 27:16 and vertical 11:0 (12 bits each) on i965, G4x, Sandy Bridge and Ivy Bridge (same PRMs);
on Broadwell `PIPE_SRCSZ` has the horizontal size in 28:16 (13 bits) and the vertical in 11:0. `TRANS_VSYNCSHIFT` is 12:0 on
Sandy Bridge and Ivy Bridge. Bits outside the fields are reserved and must be written as zero.

`intel_mode_valid` also refuses a line time (`htotal / clock`) above 64 µs, and checks hsync start/end against the total limit.
`intel_cpu_transcoder_mode_valid` adds: horizontal blank (`htotal - hdisplay`) at least 32 everywhere; vertical blank at least 5
lines (Ironlake and later) or 3 lines (before); hdisplay at least 64 (Ironlake and later); and on G4x and Ironlake and later a
horizontal front porch of 0 (`hsync_start == hdisplay`) is refused. Writing a value above a limit is undefined: keep modes inside
them. The Gen3, Valleyview/Cherryview and Haswell widths are listed under "Needs a hardware test" in section 19.

Rules:

- Timing registers latch at the next vertical blank while the transcoder runs; write them all before enabling.
- For an interlaced mode program `vtotal - 1` and `vblank_end - 1` one less again (the hardware adds the half lines), and write
  `TRANS_VSYNCSHIFT` = `(htotal - 1) / 2` when the output is SDVO, otherwise `hsync_start - htotal / 2`, plus `htotal` if negative.
- Haswell/Broadwell: when the eDP transcoder is driven from pipe B or C, also write the `TRANS_VTOTAL` of that pipe's own transcoder
  with the same value (the pipe's scan line counter uses it).
- `TRANSCONF` double-wide (`TRANSCONF_DOUBLE_WIDE`) is needed on Gen2/Gen3 (pipe A only on most) when the dot clock exceeds 90% of the
  core display clock; it halves the pipe's pixel rate requirement by processing two pixels per clock.

### 5.2 Primary planes

Addresses for plane A (add the pipe displacement): `DSPCNTR` `0x70180`, `DSPADDR`/`DSPLINOFF` `0x70184`, `DSPSTRIDE` `0x70188`,
`DSPPOS` `0x7018C`, `DSPSIZE` `0x70190`, `DSPSURF` `0x7019C`, `DSPTILEOFF` `0x701A4` (`DSPOFFSET` on HSW/BDW at the same address),
`DSPSURFLIVE` `0x701AC`. Cherryview pipe B primary also has `PRIMPOS`, `PRIMSIZE` and `PRIMCNSTALPHA`.

`DSPCNTR` fields: `DISP_ENABLE` (31), `DISP_PIPE_GAMMA_ENABLE` (30), `DISP_FORMAT_MASK` (29:26), `DISP_STEREO` bits, pipe select
(`DISP_PIPE_SEL`, 25:24, Gen2 to Gen4 only), `DISP_PIPE_CSC_ENABLE` (24, ILK+), `DISP_ROTATE_180` (15), `DISP_TRICKLE_FEED_DISABLE`
(14), `DISP_TILED` (10), `DISP_ASYNC_FLIP` (9), `DISP_MIRROR` (8, CHV pipe B).

| Pixel format (memory order B,G,R,X unless noted) | `DISP_FORMAT_` value | Available on |
|---|---|---|
| 8-bit indexed | `8BPP` (value 2) | all |
| x1r5g5b5 | `BGRX555` (4) | Gen2, Gen3 |
| a1r5g5b5 | `BGRA555` (value 3) | do not use: Linux defines the encoding but offers it on no platform, and neither igt (`lib/intel_reg.h`, which has no value 3) nor xf86-video-intel (`DISPPLANE_*` in `src/legacy/i810/i810_reg.h`, also no value 3) uses it; the i965 PRM (Volume 3, `DSPACNTR` bits 29:26) lists values 3 and 4 as reserved on i965, so at most Gen2/Gen3 could implement it; open gap in section 19 |
| r5g6b5 | `BGRX565` (5) | all |
| x8r8g8b8 | `BGRX888` (6) | all |
| x8b8g8r8 | `RGBX888` (14) | Gen4+ |
| a8r8g8b8, a8b8g8r8 | `BGRA888` (7), `RGBA888` (15) | VLV/CHV |
| x2r10g10b10 | `BGRX101010` (10) | Gen4+ |
| x2b10g10r10 | `RGBX101010` (8) | Gen4+ |
| a2r10g10b10, a2b10g10r10 | `BGRA101010` (11), `RGBA101010` (9) | VLV/CHV |
| x16b16g16r16 half float | `RGBX161616` (12) | Gen4+ including VLV/CHV, except Ivy Bridge (its primary planes output fp16 at a quarter of the amplitude, so the format is not used there) |

The value is the 4-bit `DISP_FORMAT_MASK` field (29:26). Linear and X-tiled layouts are accepted for every format.

Programming a primary plane (all values latch on the write of the surface address at the next vertical blank, or immediately when
`DISP_ASYNC_FLIP` is set):

1. `DSPSTRIDE` = stride in bytes.
2. Gen2/Gen3: `DSPPOS` = `y << 16 | x` and `DSPSIZE` = `(h - 1) << 16 | (w - 1)` (the plane can be windowed inside the pipe on
   plane B and C; write them for all planes). Cherryview pipe B: `PRIMPOS`, `PRIMSIZE` in the same layout and `PRIMCNSTALPHA` = 0.
3. Offset of the first pixel: HSW/BDW `DSPOFFSET` = `y << 16 | x`; Gen4+ `DSPLINOFF` = byte offset for linear buffers and
   `DSPTILEOFF` = `y << 16 | x` for X-tiled buffers (write both); Gen2/Gen3 add the byte offset to the address instead.
4. `DSPCNTR` = `DISP_ENABLE` | format | `DISP_TILED` (Gen4+, X-tiled) | rotation | gamma/CSC enables | pipe select (Gen2 to Gen4)
   | `DISP_TRICKLE_FEED_DISABLE` on G4x, Ironlake, Sandy Bridge and Ivy Bridge.
5. Gen4+: `DSPSURF` = GGTT address of the surface (page aligned; with `DSPLINOFF`/`DSPTILEOFF` giving the rest). Gen2/Gen3:
   `DSPADDR` = GGTT address + byte offset. This write arms the update.

Disable: `DSPCNTR` = gamma/CSC/pipe-select bits only (enable clear), then `DSPSURF` (or `DSPADDR`) = 0 to arm.

Limits (maximum stride in bytes): Gen2 8 KiB (4 KiB for plane C); Gen3 8 KiB X-tiled, 16 KiB linear; Gen4, G4x, Valleyview and
Cherryview `min(4096 * cpp, 16 KiB)` X-tiled, 32 KiB linear; Ironlake to Ivy Bridge `min(4096 * cpp, 32 KiB)` X-tiled, 32 KiB linear;
Haswell/Broadwell `min(8192 * cpp, 32 KiB)`.
180-degree rotation exists from Gen4; on HSW/BDW with rotation the offset registers hold the last pixel. Only Ivy Bridge's
planes A to C, Haswell/Broadwell plane A, Gen4 to Gen6 planes A and B, and Gen2/3 plane A can be FBC sources.

### 5.3 Sprites and the video overlay

- Ironlake/Sandy Bridge: one sprite per pipe, registers `DVSCNTR`, `DVSLINOFF`, `DVSSTRIDE`, `DVSPOS`, `DVSSIZE`, `DVSKEYVAL`,
  `DVSKEYMSK`, `DVSSURF`, `DVSKEYMAX`, `DVSTILEOFF`, `DVSSCALE`, `DVSGAMC` at `0x72180` + pipe * `0x1000`.
- Ivy Bridge/Haswell/Broadwell: `SPRCTL`, `SPRLINOFF`, `SPRSTRIDE`, `SPRPOS`, `SPRSIZE`, `SPRKEYVAL`, `SPRKEYMSK`, `SPRSURF`,
  `SPRKEYMAX`, `SPRTILEOFF`, `SPROFFSET`, `SPRSCALE`, `SPRGAMC` at `0x70280` + pipe * `0x1000`.
- Valleyview/Cherryview: two sprites per pipe, `SPCNTR`, `SPLINOFF`, `SPSTRIDE`, `SPPOS`, `SPSIZE`, `SPKEYMINVAL`, `SPKEYMSK`,
  `SPSURF`, `SPKEYMAXVAL`, `SPTILEOFF`, `SPCONSTALPHA`, `SPCLRC0/1`, `SPGAMC` at `0x1F2180 + (2*pipe + sprite) * 0x100`; Cherryview
  adds a per-sprite CSC (`SPCSCYGOFF`.. see companion) for pipe B sprites.
- G4x: the same `DVS*` register layout at the GMCH addresses (companion) for its video sprite.

The update rule is the one of the primary plane: write stride, position (`y << 16 | x`), size (`(h-1) << 16 | (w-1)`), offsets,
scale (`SPRITE_SCALE_ENABLE | (src_w-1) << 16 | (src_h-1)` when the source size differs from the destination), colour key, then the
control register, then the surface address, which arms the update. Sprite pixel formats include packed YUV 4:2:2 in its four byte
orders in addition to the RGB formats; YUV to RGB conversion uses the fixed BT.601 or BT.709 matrix selected in the control register.
The exact bit values are in the companion tables for `intel_sprite_regs.h`.

The Gen2 to Gen4 video overlay is a separate unit programmed through a register image in memory and the `MI_OVERLAY_FLIP` ring
command (section 5.3.1). Its MMIO registers are `OVADD` (`0x30000`), `DOVSTA` (`0x30008`), `OGAMC5..0` (`0x30010`..), and it is
switched with the render ring (see [Gen3.md](Gen3.md)).

#### 5.3.1 Video overlay (Gen2 to i965)

Present on i830, i845G, i85x, i865G, every Gen3 part (i915G/GM, i945G/GM, G33, Pineview) and i965G/GM; not on G4x or later (Linux
`intel_display_device.c`, `has_overlay`). The overlay scans one YUV or RGB surface, scales it with polyphase filters and blends it
over the pipe through a destination colour key. Source: Linux `display/intel_overlay.c`, with the gamma defaults from
xf86-video-intel `src/sna/sna_video_overlay.c` (not used by Linux).

Register image: one page of graphics memory laid out as in [DisplayLegacy.Overlay.md](DisplayLegacy.Overlay.md) table 1 (dwords
at `0x00`..`0xA4`, then four u16 coefficient arrays: `Y_VCOEFS` at `0x200` (3 taps x 17 phases), `Y_HCOEFS` at `0x300` (5 x 17),
`UV_VCOEFS` at `0x500` (3 x 17), `UV_HCOEFS` at `0x600` (3 x 17)). The address given to the hardware is a physical address on
i830, i845G, i85x, i865G, i915G/GM and i945G/GM (`overlay_needs_physical`), and a GGTT address on G33, Pineview and i965. The page
must stay mapped and unchanged while the hardware may read it.

Image fields:

| Field | Content |
|---|---|
| `OBUF_0Y`, `OBUF_0U`, `OBUF_0V` (and `_1*` for the second buffer) | graphics address of the source buffer plus the byte offset of the Y, U and V plane (U/V only for planar); Linux uses buffer 0 only |
| `OSTART_*`, `OTILEOFF_*`, `FASTHSCALE`, the phase registers (`YRGB_VPH`, `UV_VPH`, `HORZ_PH`, `INIT_PHS`) | not written by Linux (the image page starts zeroed) |
| `OSTRIDE` | Y (or packed) stride in bytes in 15:0, UV stride in 31:16 |
| `DWINPOS` | destination `y << 16 \| x` on the pipe |
| `DWINSZ` | destination `h << 16 \| w` |
| `SWIDTH` | source width in pixels: Y in 15:0, UV (width / horizontal subsampling) in 31:16 |
| `SWIDTHSW` | source width in units for the fetch: `(round_up((offset & 31) + width_in_bytes, 32) - 32) >> 3` on Gen2 (alignment 32), the same with 64 on Gen3/i965; Y in 15:0, for planar the larger of the U and V values in 31:16 |
| `SHEIGHT` | source height: Y in 15:0, UV (height / vertical subsampling) in 31:16 |
| `YRGBSCALE`, `UVSCALE` | `(yscale & 0xFFF) << 20 \| (xscale >> 12) << 16 \| (xscale & 0xFFF) << 3` (12.12 fixed point, see below) |
| `UVSCALEV` | `(yscale >> 12) << 16 \| (yscale_uv >> 12)` |
| `OCLRC0` | contrast `<< 18` \| brightness `& 0xFF` |
| `OCLRC1` | saturation |
| `DCLRKV` | destination colour key value (24-bit, below) |
| `DCLRKM` | key mask; bit 31 enables the destination key |
| `SCLRKVH`, `SCLRKVL`, `SCLRKEN` | source key high/low/enable (Linux writes 0) |
| `OCONFIG` | bit 18 pipe B (0 = pipe A); bit 16 gamma 2 enable (Linux sets it when the pipe gamma is enabled); bit 5 BT.709 CSC (0 = BT.601; Linux sets it on i965 only); bit 4 CSC bypass; bit 3 colour-correction output 8 bit (Linux sets it when the pipe gamma is enabled in 8-bit mode); bit 2 test; bit 0 three-line buffer (0 = two-line; Linux leaves it 0). Written only while the overlay is off |
| `OCMD` | bit 0 enable; bit 1 field select; bits 3:2 buffer select (0 buffer 0, 1 buffer 1); bit 4 test; bit 5 buffer type (0 frame, 1 field); bit 7 TV sync flip enable; bit 9 TV sync flip parity; bits 13:10 source format (1 RGB888, 2 RGB555, 3 RGB565, 8 YUV 4:2:2 packed, 9 YUV 4:1:1 packed, 12 YUV 4:2:0 planar, 13 YUV 4:2:2 planar, 14 YUV 4:1:0 / 4:1:1 planar); bits 15:14 byte order for packed YUV (0 YUYV, 1 YVYU, 2 UYVY, 3 VYUY); bits 18:17 mirror (1 horizontal, 2 vertical, 3 both); bit 19 tiled source |

Linux comments the RGB and 4:1:1 packed source formats as missing from the i965 documentation; it accepts only packed and planar YUV.
The i965 PRM (Volume 3, `OCOMD`) agrees: on i965 it lists only formats 8, 12, 13 and 14, marks 9 and 15 reserved and bit 9 reserved,
and confirms bit 1 as the field select and bits 3:2 as the buffer select (Linux's unused `OCMD_FIELD_SELECT` define names bit 2,
which is wrong).

Scaling (12-bit fraction):

1. `xscale = ((src_w - 1) << 12) / dst_w` when `dst_w > 1`, else `1 << 12`; the same for `yscale` with the heights.
2. UV: `xscale_uv = xscale / horizontal subsampling`, `yscale_uv = yscale / vertical subsampling`; then recompute
   `xscale = xscale_uv * horizontal subsampling` and the same vertically, so the Y and UV steps stay in an exact ratio.
3. Write `YRGBSCALE`, `UVSCALE` (from the UV values) and `UVSCALEV`.
4. When the scale changed since the last flip, load the horizontal filter tables of
   [DisplayLegacy.Overlay.md](DisplayLegacy.Overlay.md) tables 2 and 3 into `Y_HCOEFS` and `UV_HCOEFS` (Linux leaves the vertical
   tables zero) and request a filter update with the flip (below). The fixed tables are enough for a working driver; step 5
   computes filters matched to the scale instead.
5. Coefficient word (sources: Intel 965 Express Chipset Family PRM Volume 3 "Display Registers", section 3.2.17 "Overlay
   Polyphase Filter Coefficient Registers"; xf86-video-intel 2.9.1 `src/i830_video.c`, `SetCoeffRegs`, `UpdateCoeff` and
   `i830_store_coeffs_in_overlay_regs`, the user-mode overlay code that predates the Linux kernel overlay; Linux only loads the
   fixed tables, which decode consistently with this layout): bit 15 sign (1 = negative), bits 14:12 exponent `e` (0 = 1.6
   format with a maximum just under 2.0, 1 = 0.7, 2 = 0.8, 3 = 0.9; 4 to 7 reserved), bits 11:0 the mantissa field `m`, of which
   only the top 6 to 9 bits are significant and the rest must be zero; magnitude = `m * 2^-(11 + e)`, so `0x0800` is +1.0,
   `0x3000` is 0 and `0x1930` is about +0.574. The PRM gives the significant bits per tap (vertical Y centre 8, other vertical
   taps 6, horizontal Y and UV centre 9, other horizontal taps 7), stores taps right to left (horizontal) or top to bottom
   (vertical) and then phases from 0, and says that in two-line vertical mode the centre tap is 0. The
   encoder picks the largest `e` whose mantissa still fits: with `s` significant mantissa bits it tries `round(|c| * 2^(s+2-k))`
   for k = 0..3 (e = 3..0) and takes the first below `2^s`, then shifts it left by `12 - s`. Significant bits used: 7 for the
   outer horizontal taps and 9 for the centre horizontal tap; 6 and 8 for vertical taps, except that every vertical UV tap uses 6
   (the same as the PRM). |c| must stay below 2.0. The 2.9.1 filter is a Hamming-windowed sinc over `taps * 16` points per side with cutoff
   `xscale / 4096` clamped to 1.0..3.0, sampled at phase `i` and tap `j` from point `i + 32 j`, normalised per phase to a sum of
   1.0; rounding error is put back on the centre tap first, then the taps next to it outwards, until the encoded phase sums to
   exactly 1.0. Only the horizontal tables were ever computed (Y with the Y scale, UV with the UV scale).

Colour key (`DCLRKV`, written with the key enabled in `DCLRKM`):

| Primary plane format | Key value from the 32-bit key colour `c` | `DCLRKM` mask (low 24 bits) |
|---|---|---|
| 8-bit indexed | the index byte copied into all three bytes | 0 |
| RGB565 | `(c & 0xF800) << 8 \| (c & 0x7E0) << 5 \| (c & 0x1F) << 3` | `0x070307` |
| RGB555 | `(c & 0x7C00) << 9 \| (c & 0x3E0) << 6 \| (c & 0x1F) << 3` | `0x070707` |
| 30-bit (10 bpc) | `(c & 0x3FC00000) >> 6 \| (c & 0xFF000) >> 4 \| (c & 0x3FC) >> 2` | 0 |
| 24-bit | `c` | 0 |

Defaults in Linux: key `0x0101FE`, brightness -19, contrast 75, saturation 146; accepted ranges brightness -128..127, contrast
0..255, saturation 0..1023.

Gamma (Gen3 and i965 only; Gen2 has no `OGAMC`): `OGAMC5` `0x30010`, `OGAMC4` `0x30014`, `OGAMC3` `0x30018`, `OGAMC2` `0x3001C`,
`OGAMC1` `0x30020`, `OGAMC0` `0x30024`, each a 24-bit RGB point (bits 31:24 zero). Linux requires every colour byte to increase
strictly along 0 < `OGAMC0` < `OGAMC1` < ... < `OGAMC5` < `0xFF`, and no byte of `OGAMC5` may be `0x80` (a hardware erratum). Write them only while the overlay is off. Default ramp (from
xf86-video-intel `sna_video_overlay.c`): `0x080808`, `0x101010`, `0x202020`, `0x404040`, `0x808080`, `0xC0C0C0` for gamma 0..5.

Limits (Linux): source at most 2048 x 2046 (1024 x 1088 on i830 and i845G), at least 20 pixels wide (4 x the 5 horizontal taps)
and 12 lines high (4 x the 3 vertical taps); the source width a multiple of the horizontal chroma subsampling; packed YUV plane
offset a multiple of the pixel size; destination inside the pipe; downscale below 8x in each direction; source stride a multiple of 256 bytes on i830/i845G and
64 elsewhere; Y stride at least 512 on i965; Y (packed) stride at most 4096 for planar and 8192 for packed; UV stride at most 2048;
the surface must be linear (Linux refuses tiled buffers even though `OCMD` has a tiled bit); not on a pipe in double-wide mode. When
the pipe source is wider than 1024 and the GMCH panel fitter is enabled, Linux scales `dst_y` and `dst_h` by the fitter's vertical
ratio (`PFIT_PGM_RATIOS` vertical field on i965, the auto ratios or programmed ratios on Gen3) so the overlay follows the scaled image.

Flip protocol (render ring commands, see [Gen3.md](Gen3.md)):

- `MI_OVERLAY_FLIP` is MI opcode `0x11` with bits 22:21 = 0 continue, 1 on, 2 off; the next dword is the image address, with bit 0
  set (`OFC_UPDATE`) to make the hardware reload the filter coefficients.
- `MI_WAIT_FOR_EVENT` with bit 16 (`MI_WAIT_FOR_OVERLAY_FLIP`) waits until the flip is done.
- On: `MI_OVERLAY_FLIP | ON`, `address | OFC_UPDATE`, then wait for the flip.
- Update while on: `MI_OVERLAY_FLIP | CONTINUE`, `address` (with `OFC_UPDATE` if the scale changed); no wait is needed, but the old
  source buffer may be released only after `GEN2_ISR` bit 9 (`I915_OVERLAY_PLANE_FLIP_PENDING_INTERRUPT`) has cleared; if it is
  still set, queue `MI_WAIT_FOR_EVENT | MI_WAIT_FOR_OVERLAY_FLIP` and release the buffer when that completes.
- Off: `MI_OVERLAY_FLIP | CONTINUE`, `address | OFC_UPDATE`, wait; then `MI_OVERLAY_FLIP | OFF`, `address | OFC_UPDATE`, wait.
- `DOVSTA` bit 17 reports an overlay underrun.
- i830 only, before switching on: write `DSPCLK_GATE_D` = `OVRUNIT_CLOCK_GATE_DISABLE` (bit 3) and set bit 2
  (`I830_L2_CACHE_CLOCK_GATE_DISABLE`) of byte `0xC8` (`I830_CLOCK_GATE`) in the PCI configuration space of the host bridge
  (device 0:0.0). After switching off: write `DSPCLK_GATE_D` = 0 and clear that bit again.

Turning the overlay on or off is also tied to the pipe: Linux switches it off at the start of every plane-disable pass on its pipe
(which every pipe disable and full mode set goes through), before the planes are disabled, and leaves it off; the client switches it
on again with a new position. The overlay is refused on an inactive pipe.

### 5.4 Cursor

Registers per cursor block: `CURCNTR` (+0), `CURBASE` (+4), `CURPOS` (+8), `CURSIZE` (+0x20 on i845G/i865G; on other parts this
address is `CUR_FBC_CTL`, IVB+), `CURSURFLIVE` (+0x2C).

- `CURPOS`: bits 14:0 X magnitude, bit 15 X sign, bits 30:16 Y magnitude, bit 31 Y sign (sign-magnitude, not two's complement).
- i845G/i865G (`CURSOR_*` fields): `CURCNTR` = `CURSOR_ENABLE | CURSOR_FORMAT_ARGB | CURSOR_STRIDE(stride)` (+ gamma enable);
  `CURSIZE` = `height << 12 | width` (height bits 21:12, width bits 9:0). Sizes: i845G width exactly 64, i865G width a multiple of
  64 up to 512; height any value from 1 to 1023 on both; stride (bytes) 256, 512, 1024 or 2048.
  To change base, size or control the cursor must be off: write `CURCNTR` = 0, `CURBASE`, `CURSIZE`, `CURPOS`, then `CURCNTR`.
  A pure move is a write to `CURPOS` alone.
- All others (`MCURSOR_*` fields): `CURCNTR` = mode | `MCURSOR_PIPE_SEL(pipe)` (bits 29:28; Gen2 to Gen4 except G4x, which have a
  fixed cursor-to-pipe mapping) | gamma/CSC enables | `MCURSOR_TRICKLE_FEED_DISABLE` (bit 14; Sandy Bridge and Ivy Bridge only) |
  `MCURSOR_ROTATE_180`. Modes: `MCURSOR_MODE_64_ARGB_AX`, `MCURSOR_MODE_128_ARGB_AX`, `MCURSOR_MODE_256_ARGB_AX` (premultiplied
  ARGB8888, square), plus the 2-bit-per-pixel legacy modes (`MCURSOR_MODE_64_2B` and friends). Maximum size: 64x64 on i830, i85x,
  i915G and i915GM (only the 64 mode); 256x256 (64, 128 or 256) on all later parts. The cursor stride is the width times 4.
  Full update: (IVB+: `CUR_FBC_CTL`,) `CURCNTR`, `CURPOS`, then `CURBASE`; the `CURBASE` write arms the other registers, except when
  the cursor is being enabled, where the `CURCNTR` write arms it. A move is `CURPOS` followed by `CURBASE` (rewrite the same
  address): on some parts `CURPOS` only arms with a `CURBASE` write, and a write to any cursor register cancels an armed update.
- IVB+ non-square cursors: `CUR_FBC_CTL` = `CUR_FBC_EN | (height - 1)` shows only the first `height` lines of a square image
  (height 8 up to the width).
- `CURBASE` is a GGTT address, except on i830, i85x, i915G, i915GM, i945G and i945GM where it is a physical bus address of
  contiguous memory.

### 5.5 Panel fitter

- GMCH (`PFIT_CONTROL` `0x61230`, `PFIT_PGM_RATIOS` `0x61234`, `PFIT_AUTO_RATIOS` `0x61238`): one scaler for the whole chip, used for LVDS
  (and eDP/DSI on VLV/CHV). `PFIT_CONTROL` = `PFIT_ENABLE` | pipe select (Gen4+: bits 30:29) | scaling mode. Gen4+ modes:
  `PFIT_SCALING_AUTO`, `PFIT_SCALING_PILLAR`, `PFIT_SCALING_LETTER`, `PFIT_SCALING_PROGRAMMED`, filter `PFIT_FILTER_FUZZY`. Gen2/3:
  `PFIT_VERT_AUTO_SCALE`/`PFIT_HORIZ_AUTO_SCALE` with `PFIT_VERT_INTERP_BILINEAR`/`PFIT_HORIZ_INTERP_BILINEAR`, or programmed ratios in
  `PFIT_PGM_RATIOS` = `vert << 20 | horiz << 4` (Gen2/3: 12-bit fixed point `source * 4096 / destination`, rounded, in bits 31:20 and
  15:4; Gen4 has 13-bit fields at 28:16 and 12:0, but only the automatic modes are used there). Centred (unscaled) modes use the LVDS
  border bit (`LVDS_BORDER_ENABLE`) and adjusted sync positions rather than the fitter. Write the ratios, then `PFIT_CONTROL`, while the
  pipe is off; write `BCLRPAT` = 0 as well. The fitter may only be changed with the pipe disabled; 18-bit panels on Gen2/3 also get
  `PFIT_PANEL_8TO6_DITHER_ENABLE`.
- Ironlake and later (`PF_CTL` `0x68080`, `PF_WIN_POS` `0x68070`, `PF_WIN_SZ` `0x68074`, + pipe * `0x800`): one scaler per pipe.
  `PF_CTL` = `PF_ENABLE | PF_FILTER_MED_3x3` (| `PF_PIPE_SEL_IVB(pipe)` on Ivy Bridge and Haswell/Broadwell);
  `PF_WIN_POS` = `x << 16 | y`; `PF_WIN_SZ` = `w << 16 | h` of the destination window. Writing `PF_WIN_SZ` arms the three registers.
  Disable by writing 0 to all three. Enable before the pipe starts.

### 5.6 Colour management

- Legacy 8-bit palette: `PALETTE(pipe, i)` (GMCH: `DB + 0xA000 + 0x800*pipe + 4*i`, Cherryview pipe C at `0xC000`) or `LGC_PALETTE`
  (`0x4A000 + 0x800*pipe + 4*i`, ILK+), 256 entries of `r << 16 | g << 8 | b`. On GMCH the palette can only be written while the
  pipe's PLL is running (and, for DSI on VLV/CHV, the DSI PLL). Each 8-bit entry is `r` in bits 23:16, `g` 15:8, `b` 7:0.
- GMCH 10-bit mode (`TRANSCONF` gamma mode 10-bit): 128 segments, each written as two consecutive `PALETTE` words
  (`PALETTE(2i)` "even" and `PALETTE(2i+1)` "odd"), same byte lanes per colour as the 8-bit palette (red 23:16, green 15:8,
  blue 7:0):
  - Gen2/Gen3 (i830, i85x, i915GM, i945GM, Pineview), "value and slope" format, per colour with `a` = 10-bit value of point i and
    `b` = 10-bit value of point i+1: even byte = `a & 0xFF`; odd byte = `exponent << 6 | mantissa << 2 | a >> 8`, where the slope
    `b - a` is clamped to 0 .. 0x7F, then `exponent` starts at 3 and the slope is halved (and `exponent` decremented) until it fits in
    4 bits; the hardware reconstructs `b = a + mantissa << (3 - exponent)`.
  - Gen4 (i965 to GM45) and Valleyview, "10.6" format: each point is a 16-bit 10.6 fixed-point value; even byte = bits 7:0, odd
    byte = bits 15:8, for points 0 to 127. The 129th point (the value at 1.0) goes to `PIPEGCMAX(pipe, 0/1/2)` for red, green, blue
    (`0x70010` + pipe displacement, u1.16 registers, 11.6 used, values above `0xFFFF` clamped).
- Ironlake and later precision palette: `PREC_PALETTE(pipe, i)` (ILK/SNB, 1024 entries of 10 bits per colour at
  `0x4B000 + 0x1000*pipe + 4*i`; red 29:20, green 19:10, blue 9:0) or `PREC_PAL_INDEX`/`PREC_PAL_DATA`
  (`0x4A400`/`0x4A404` + pipe * `0x800`, IVB+) with auto-increment (`PAL_PREC_AUTO_INCREMENT`) and split mode (`PAL_PREC_SPLIT_MODE`: 512 degamma + 512 gamma entries), `PREC_PAL_GC_MAX` for values
  above 1.0. `GAMMA_MODE(pipe)` (`0x4A480`, HSW+) or the `TRANSCONF_GAMMA_MODE` field selects 8-bit, 10-bit, 12-bit or split.
- Pipe CSC (ILK+), pipe A addresses (+ pipe * `0x100`): `PIPE_CSC_COEFF_RY_GY` `0x49010`, `_BY` `0x49014`, `_RU_GU` `0x49018`,
  `_BU` `0x4901C`, `_RV_GV` `0x49020`, `_BV` `0x49024`, `PIPE_CSC_MODE` `0x49028`, `PIPE_CSC_PREOFF_HI/ME/LO` `0x49030`/`34`/`38`,
  `PIPE_CSC_POSTOFF_HI/ME/LO` `0x49040`/`44`/`48` (post-offsets Ivy Bridge and later only). The output is
  `out = C x (in + preoff) + postoff` with rows R/Cr, G/Y, B/Cb. Coefficients c0..c8 (row-major) are 16-bit values packed two per
  register in the high then low half: `RY_GY` = c0 << 16 | c1, `BY` = c2 << 16, `RU_GU` = c3 << 16 | c4, `BU` = c5 << 16,
  `RV_GV` = c6 << 16 | c7, `BV` = c8 << 16.
  - Coefficient format: bit 15 sign, bits 14:12 exponent code, bits 11:3 a 9-bit mantissa (bits 2:0 zero). Codes and the number of
    fraction bits of the mantissa: `3` for |c| < 0.125 (12 fraction bits), `2` for < 0.25 (11), `1` for < 0.5 (10), `0` for < 1.0
    (9), `7` for < 2.0 (8), `6` for < 4.0 (7). Encode `mantissa_field = min(round(|c| * 2^(fraction bits + 3)), 0xFFF) & 0xFF8`
    (round by adding 4 before masking). 1.0 is `0x7800`; magnitudes are clamped below 4.0.
  - Offsets: each pre- and post-offset register holds a 13-bit two's-complement fraction of full scale in bits 12:0 (bits 31:13
    must be zero), range -1 to +1 exclusive, so 12 fraction bits: one half is `0x800`, -1/2 is `0x1800`, the 8-bit black level 16
    is `16 << 4` = `0x100` and -16/256 is `0x1F00` (sources: Sandy Bridge PRM Volume 3 Part 2, section 2.11.1 "Pipe A Color
    Control", `Pre-CSC_A ... Color Channel Offset`; Ivy Bridge PRM Volume 3 Part 3, sections 3.10.3/3.10.4 `CSC_PREOFF`/
    `CSC_POSTOFF`; Broadwell PRM Volume 2c, `CSC_PREOFF`/`CSC_POSTOFF`). The Sandy Bridge PRM's YCbCr-to-RGB example programs
    pre-offsets of -128, -16 and -128 (in 8-bit terms) for the high, medium and low channels. Linux itself only writes zero or
    positive offsets on these parts. No Ironlake PRM was available; Linux programs the Ironlake and Sandy Bridge pipe CSC
    identically.
  - Full-range RGB to limited-range RGB: diagonal `(235 - 16) << 4` = `0xDB0` (exponent 0), post-offsets `0x100`.
    BT.709 full-range RGB to limited YCbCr: c = `0x1E08, 0x9CC0, 0xB528, 0x2BA8, 0x09D8, 0x37E8, 0xBCE8, 0x9AD8, 0x1E08`,
    post-offsets `0x800, 0x100, 0x800`.
  - `PIPE_CSC_MODE`: bit 1 `CSC_POSITION_BEFORE_GAMMA`; on Ironlake/Sandy Bridge, which have no post-offset registers, bit 0
    `CSC_MODE_YUV_TO_RGB` and bit 2 `CSC_BLACK_SCREEN_OFFSET` choose fixed post-offsets: (0,0) gives 1/2, 0, 1/2; (0,1) gives 1/2,
    1/16, 1/2; (1,0) gives 0, 0, 0; (1,1) gives 1/16 on all three.
- Cherryview colour gamut mapping (CGM) block, one per pipe, applied in the order degamma, CSC, gamma (Linux
  `display/intel_color.c`, `intel_color_regs.h`). Addresses (display base `0x180000` included; pipe B at +`0x2000`, pipe C at
  +`0x4000` for every register):

  | Register | Pipe A | Content |
  |---|---|---|
  | `CGM_PIPE_DEGAMMA(i, w)` | `0x1E6000 + 8 * i + 4 * w` | 65 entries; word 0: green 29:16, blue 13:0; word 1: red 13:0 (14-bit unsigned, 0x3FFF = 1.0) |
  | `CGM_PIPE_GAMMA(i, w)` | `0x1E7000 + 8 * i + 4 * w` | 257 entries; word 0: green 25:16, blue 9:0; word 1: red 9:0 (10-bit unsigned) |
  | `CGM_PIPE_CSC_COEFF01` .. `COEFF8` | `0x1E7900`, `04`, `08`, `0C`, `10` | `COEFF01` = c1 << 16 \| c0, `COEFF23` = c3 << 16 \| c2, `COEFF45` = c5 << 16 \| c4, `COEFF67` = c7 << 16 \| c6, `COEFF8` = c8 |
  | `CGM_PIPE_MODE` | `0x1E7A00` | bit 2 gamma enable, bit 1 CSC enable, bit 0 degamma enable |

  CSC: `out = C x in` with rows R, G, B (`c0 c1 c2` produce R). Each coefficient is 16-bit two's complement s4.12 (1.0 = `0x1000`,
  range -8.0 to just under +8.0; Linux rounds the magnitude to 12 fraction bits, applies the sign, then clamps to that range). Rules from Linux:
  - keep the CSC enabled at all times (load the identity matrix when none is wanted): switching it on or off outside the short
    window between the start of vertical blank and the frame start causes underruns;
  - with the CGM gamma disabled, the legacy palette (`PALETTE`, 10.6 mode as on Gen4) is used instead;
  - load the tables, then write `CGM_PIPE_MODE`.
  Gamma and degamma entries must be non-decreasing.
- Valleyview/Cherryview wide gamut colour correction (WGC) CSC per pipe, enabled by `TRANSCONF_WGC_ENABLE` (bit 15 of `TRANSCONF`):
  `PIPE_WGC_C01_C00` `0x1E00B0` (c1 << 16 \| c0), `PIPE_WGC_C02` `0x1E00B4` (c2), `PIPE_WGC_C11_C10` `0x1E00B8`, `PIPE_WGC_C12`
  `0x1E00BC`, `PIPE_WGC_C21_C20` `0x1E00C0`, `PIPE_WGC_C22` `0x1E00C4` (pipe B at +`0x1000`), rows R, G, B. Coefficients are
  12-bit two's complement s2.10 in the low bits of each 16-bit half (1.0 = `0x400`, range -2.0 to just under +2.0). Linux uses the WGC
  only on Valleyview (when a colour matrix is set) and the CGM CSC on Cherryview.
- Cherryview pipe B sprite CSC (sprites 0 and 1 of pipe B; sprite 1 registers at +`0x1000`), YCbCr to RGB for YUV sources only (RGB
  sources bypass it). `out = C x (in + in_offset) + out_offset`, input order (Cr, Y, Cb), output order (R, G, B):

  | Register | Address (sprite 0) | Fields |
  |---|---|---|
  | `SPCSCYGOFF`, `SPCSCCBOFF`, `SPCSCCROFF` | `0x1ED900`, `04`, `08` | output offset 26:16, input offset 10:0, both 11-bit two's complement |
  | `SPCSCC01`, `C23`, `C45`, `C67` | `0x1ED90C`, `10`, `14`, `18` | odd coefficient 30:16, even coefficient 14:0, 15-bit two's complement s3.12 (1.0 = 4096) |
  | `SPCSCC8` | `0x1ED91C` | c8 in 14:0 |
  | `SPCSCYGICLAMP`, `CBICLAMP`, `CRICLAMP` | `0x1ED920`, `24`, `28` | input max 26:16, input min 10:0 (11-bit two's complement) |
  | `SPCSCYGOCLAMP`, `CBOCLAMP`, `CROCLAMP` | `0x1ED92C`, `30`, `34` | output max 25:16, output min 9:0 (10-bit unsigned) |

  Linux programs zero offsets, input clamps Y 0..1023 and Cb/Cr -512..512, output clamps 0..1023, and the full-range matrices
  BT.601 c0..c8 = 5743, 4096, 0, -2925, 4096, -1410, 0, 4096, 7258 and BT.709 = 6450, 4096, 0, -1917, 4096, -767, 0, 4096, 7601
  (Cb and Cr arrive already signed). On every Valleyview and Cherryview sprite (all pipes, Linux `vlv_sprite_update_clrc`),
  limited-range YCbCr input is expanded by the sprite colour controls:
  `SPCLRC0` = contrast (u3.6, bits 26:18) \| brightness (s8, bits 7:0), `SPCLRC1` = sine (s4.7, 26:16) \| cosine (u3.7, 9:0);
  for limited-range YCbCr Linux uses contrast `round(255 * 64 / 219)`, brightness `-round(16 * 255 / 219)`, cosine
  `round(128 * 128 / 112)`, sine 0; for full range contrast 64, brightness 0, cosine 128, sine 0. These colour registers are not
  double-buffered. The Valleyview sprites and the Cherryview pipe A/C sprites have only the fixed BT.601/BT.709 conversion
  selected in `SPCNTR`.

### 5.7 PLL registers

| Register | Address | Notes |
|---|---|---|
| `DPLL(pipe)` | `DB + 0x6014`, `0x6018`, `0x6030` (CHV C) | control: enable, mode, P1, P2, reference select |
| `DPLL_MD(pipe)` | `DB + 0x601C`, `0x6020`, `0x603C` | Gen4+: pixel multiplier (UDI), VLV/CHV multiplier |
| `FP0(pipe)`, `FP1(pipe)` | `0x6040 + 8*pipe`, `0x6044 + 8*pipe` | N (bits 21:16), M1 (13:8), M2 (5:0); FP1 is the reduced-clock set |
| `PCH_DPLL(n)`, `PCH_FP0(n)`, `PCH_FP1(n)` | `0xC6014`/`0xC6018`, `0xC6040`/`0xC6048`, `0xC6044`/`0xC604C` | IBX/CPT PLL A and B |
| `PCH_DPLL_SEL` | `0xC7000` | CPT: per transcoder, PLL enable and A/B select |
| `PCH_DREF_CONTROL` | `0xC6200` | IBX/CPT reference clock tree |
| `DP_A` bits `EDP_PLL_ENABLE`, `EDP_PLL_FREQ_*` | `0x64000` | CPU eDP PLL on Ironlake to Ivy Bridge |
| `LCPLL_CTL` | `0x130040` | HSW/BDW LCPLL and CDCLK select |
| `SPLL_CTL` | `0x46020` | HSW/BDW SPLL |
| `WRPLL_CTL(n)` | `0x46040`, `0x46060` | HSW/BDW WRPLL1/2 |
| `PORT_CLK_SEL(port)` | `0x46100 + 4*port` | DDI port clock source |
| `TRANS_CLK_SEL(trans)` | `0x46140 + 4*trans` | transcoder clock source (a port, or none) |
| `CDCLK_FREQ` | `0x46200` | Broadwell: CDCLK in MHz - 1 |
| `DPIO_CTL` | `0x182110` | VLV: `DPIO_CMNRST` (common lane reset, active low) |
| `DISPLAY_PHY_CONTROL`, `DISPLAY_PHY_STATUS` | `0x1E0100`, `0x1E0104` | CHV PHY lane power-down overrides and status |
| `DPIO_PHY_STATUS` | `0x186240` | CHV port D ready bits |

### 5.8 Port registers

| Port | GMCH | IBX/CPT | VLV/CHV |
|---|---|---|---|
| Analog VGA `ADPA` | `0x61100` | `PCH_ADPA` `0xE1100` (LPT: same address, no pipe select) | `0x1E1100` |
| LVDS | `0x61180` | `PCH_LVDS` `0xE1180` | none |
| DVO A/B/C (Gen2) | `0x61120`, `0x61140`, `0x61160` (+ `DVOx_SRCDIM` at `0x61124`, `0x61144`, `0x61164`) | none | none |
| SDVO B/C (Gen3/4) | `GEN3_SDVOB` `0x61140`, `GEN3_SDVOC` `0x61160` | SDVO B at `0xE1140` | none |
| HDMI B/C/D | same registers as SDVO B/C on G4x | `0xE1140`, `0xE1150`, `0xE1160` | `0x1E1140`, `0x1E1160`, CHV D `0x1E116C` |
| DP A (CPU eDP) | none | `DP_A` `0x64000` | none |
| DP B/C/D | `0x64100`, `0x64200`, `0x64300` (G4x) | `PCH_DP_B/C/D` `0xE4100`, `0xE4200`, `0xE4300` | `0x1E4100`, `0x1E4200`, CHV D `0x1E4300` |
| TV | `TV_CTL` `0x68000` and the block up to `0x68400` | none | none |
| DDI (HSW/BDW) | `DDI_BUF_CTL(port)` `0x64000 + 0x100*port`, `DP_TP_CTL(port)` `0x64040 + 0x100*port`, `DP_TP_STATUS(port)` `0x64044 + 0x100*port`, `DDI_BUF_TRANS_LO/HI(port, i)` `0x64E00 + 0x60*port + 8*i (+4)`, `TRANS_DDI_FUNC_CTL(trans)` `TB + 0x60400` | | |

Common layout of the SDVO/HDMI port register: `SDVO_ENABLE` (31), pipe select (30 on GMCH/IBX, 30:29 on CPT, 25:24 on CHV),
`SDVO_STALL_SELECT` (29, SDVO), `SDVO_BORDER_ENABLE` (7), `SDVO_AUDIO_ENABLE` (6), colour format (28:26: 8 bpc or 12 bpc),
`SDVO_ENCODING_SDVO`/`SDVO_ENCODING_HDMI` (11:10), `HDMI_MODE_SELECT_HDMI` (9, send infoframes/audio; clear = DVI),
`HDMI_COLOR_RANGE_16_235` (8, G4x/VLV/CHV), sync polarities (4:3), `SDVO_DETECTED` (2).

Common layout of the DP port register: `DP_PORT_EN` (31), pipe select, link training pattern field, voltage swing and pre-emphasis
fields, `DP_PORT_WIDTH(lanes)` (21:19, lanes - 1), `DP_ENHANCED_FRAMING` (18), `DP_COLOR_RANGE_16_235` (8), `DP_AUDIO_OUTPUT_ENABLE`
(6), sync polarities (4:3), `DP_DETECTED` (2). On CPT ports B to D and Ivy Bridge port A the training pattern field is at a different
position (`DP_LINK_TRAIN_*_CPT`), and Sandy/Ivy Bridge port A uses combined voltage/pre-emphasis codes (section 12.6).

### 5.9 FDI, PCH transcoder and south chicken registers

`FDI_TX_CTL(pipe)` `0x60100 + 0x1000*pipe`; `FDI_RX_CTL(pipe)` `0xF000C + 0x1000*pipe`; `FDI_RX_MISC` `0xF0010`; `FDI_RX_IIR`
`0xF0014`; `FDI_RX_IMR` `0xF0018`; `FDI_RX_TUSIZE1` `0xF0030`; `FDI_RX_CHICKEN(pipe)` `0xC200C + 4*pipe`; PCH transcoder timings
`PCH_TRANS_HTOTAL`.. at `0xE0000 + 0x1000*pipe` in the layout of the CPU timing registers; PCH M/N at `0xE0030`..;
`PCH_TRANSCONF(pipe)` `0xF0008 + 0x1000*pipe` (LPT uses only instance A); `TRANS_DP_CTL(pipe)` `0xE0300 + 0x1000*pipe` (CPT);
`TRANS_CHICKEN1/2(pipe)` `0xF0060`/`0xF0064 + 0x1000*pipe`; `SOUTH_CHICKEN1` `0xC2000`; `SOUTH_CHICKEN2` `0xC2004`;
`SOUTH_DSPCLK_GATE_D` `0xC2020`; `SBI_ADDR`/`SBI_DATA`/`SBI_CTL_STAT` `0xC6000`/`0xC6004`/`0xC6008`; `PIXCLK_GATE` `0xC6020`.

The FDI RX interrupt bits (`FDI_RX_BIT_LOCK` bit 8, `FDI_RX_SYMBOL_LOCK` bit 9, and the error bits) are in `FDI_RX_IIR`; in the
companion table the generator attached them to the `FDI_RX_TUSIZE` row.

### 5.10 Panel power, backlight, GMBUS, AUX

- Panel power sequencer: `PP_STATUS` (+0), `PP_CONTROL` (+4), `PP_ON_DELAYS` (+8), `PP_OFF_DELAYS` (+0xC), `PP_DIVISOR` (+0x10) from
  the PPS base of section 4.1.
- Backlight: GMCH `BLC_PWM_CTL2` `0x61250`, `BLC_PWM_CTL` `0x61254`, `BLC_HIST_CTL` `0x61260`; PCH-split CPU side `BLC_PWM_CPU_CTL2`
  `0x48250`, `BLC_PWM_CPU_CTL` `0x48254`; PCH side `BLC_PWM_PCH_CTL1` `0xC8250`, `BLC_PWM_PCH_CTL2` `0xC8254`; Valleyview/Cherryview
  one set per pipe (`VLV_BLC_PWM_CTL2(pipe)`, `VLV_BLC_PWM_CTL(pipe)`).
- GMBUS: `GMBUS0`..`GMBUS5` at base + `0x5100`..`0x5120` (`GMBUS5` at `0x5120`), GPIO pin pairs at base + `0x5010 + 4*n`.
- DP AUX: `DP_AUX_CH_CTL(ch)` at `0x64010 + 0x100*ch` (G4x channels B to D; CPU channel A on PCH-split; all channels on DDI),
  `PCH_DP_AUX_CH_CTL(ch)` at `0xE4010 + 0x100*ch` (channels B to D on IBX/CPT/LPT), Valleyview/Cherryview at `0x180000` higher; five
  data registers follow each control register (+4 to +0x14).

### 5.11 Watermark, FIFO, FBC and power registers

`DSPARB` `DB + 0x70030` (FIFO split), `DSPFW1..3` `DB + 0x70034..0x7003C` (G4x, i965, Pineview, VLV/CHV watermarks; VLV/CHV add
`DSPFW4..9`, `DSPHOWM`, `DSPARB2/3`, `VLV_DDL(pipe)`), `FW_BLC` `0x20D8`, `FW_BLC2` `0x20DC`, `FW_BLC_SELF` `0x20E0` (Gen2/3),
`FW_BLC_SELF_VLV` `0x186500`, `WM0_PIPE_ILK(pipe)` `0x45100`, `0x45104`, `0x45200`, `WM1_LP_ILK` `0x45108`, `WM2_LP_ILK` `0x4510C`,
`WM3_LP_ILK` `0x45110`, `WM1S_LP_ILK` `0x45120`, `WM2S_LP_IVB` `0x45124`, `WM3S_LP_IVB` `0x45128`, `DISP_ARB_CTL` `0x45000`,
`DISP_ARB_CTL2` `0x45004`, `WM_MISC` `0x45260`, FBC `0x3200`..`0x3300` (GMCH) and `0x43200`.. (ILK+), `IPS_CTL` `0x43408`,
`HSW_PWR_WELL_CTL1..4` `0x45400`..`0x4540C` (BIOS, driver, KVMR, debug request registers; bit 31 request, bit 30 state).

## 6. Access patterns

### 6.1 Plain MMIO

Most display registers are plain 32-bit MMIO with no locking sequence. Points to observe:

- Read back ("posting read") after a write that must have reached the hardware before a delay starts (PLL, port and power registers).
- Double-buffered registers (plane, cursor, pipe scaler, palette index mode, watermarks on ILK+) latch on the next vertical blank after
  the arming register is written. To update several planes of a pipe atomically, write all their registers inside one frame and well
  away from the vertical blank start: wait until the scan line is outside the window `[vblank_start - N lines, vblank_start]` where N
  covers about 100 microseconds, with interrupts off, then write.
- On Haswell/Broadwell the display registers in the range of power well 2 (pipes B and C, their planes, transcoders A to C, DDI B to
  D functions, VGA, audio) read as zero and ignore writes while the well is off.
- On Valleyview/Cherryview the display registers are inside the "display" power well (Punit controlled); accessing them with the well
  off returns garbage. Pipe-A-related registers on Cherryview are in the "pipe A" well.
- Write-1-to-clear status: `PIPESTAT` low half, `PORT_HOTPLUG_STAT`, `FDI_RX_IIR`, all `IIR` registers, `DP_AUX_CH_CTL` done/error
  bits, `GEN7_ERR_INT`, `SERR_INT`, `MIPI_INTR_STAT`.
- `PIPESTAT` holds enables in bits 31:16 and status in bits 15:0 (status bit n is enabled by bit n+16). When changing enables, write
  the new enable half together with only those status bits you intend to clear; writing back a value just read clears every pending
  status bit.
- `PP_CONTROL` on GMCH, IBX and CPT platforms ignores writes unless bits 31:16 hold `0xABCD` (`PANEL_UNLOCK_REGS`). While the panel
  power sequencer reports the registers locked (panel on, key not present) the PLL (`DPLL`, `FP0/1`), the LVDS register and the
  panel fitter of the panel's pipe are write-protected. The reference driver writes the key on every platform without DDI (Valleyview and
  Cherryview included); Haswell/Broadwell (LPT) have no lock field and get 0 in those bits.

### 6.2 IOSF sideband (Valleyview, Cherryview)

The PHY (DPIO), the clock control unit (CCK), the Punit (power and frequency control), the Bunit, the "north cluster" (NC) and the
DSI FLIS are reached through a mailbox of three MMIO registers:

| Register | Address | Content |
|---|---|---|
| `VLV_IOSF_DOORBELL_REQ` | `0x182100` | bits 31:24 device/function (always 0), 23:16 opcode, 15:8 port, 7:4 byte enables, 3:1 BAR, bit 0 busy |
| `VLV_IOSF_DATA` | `0x182104` | data in/out |
| `VLV_IOSF_ADDR` | `0x182108` | register address inside the unit |

| Unit | Port | Read / write opcode |
|---|---|---|
| Bunit | `0x03` | `0x06` / `0x07` |
| Punit | `0x04` | `0x06` / `0x07` |
| NC | `0x11` | `0x06` / `0x07` |
| DPIO (VLV PHY; CHV PHY0 = ports B, C) | `0x12` | `0x00` / `0x01` |
| GPIO NC | `0x13` | `0x06` / `0x07` |
| CCK | `0x14` | `0x06` / `0x07` |
| DPIO 2 (CHV PHY1 = port D) | `0x1A` | `0x00` / `0x01` |
| FLISDSI | `0x1B` | `0x06` / `0x07` |
| GPIO SC, GPIO SUS (CHV: SE, E, SW `0xB2`) | `0x48`, `0xA8` | `0x06` / `0x07` |
| CCU | `0xA9` | `0x06` / `0x07` |

One access:

1. Wait until bit 0 (busy) of `VLV_IOSF_DOORBELL_REQ` is clear (up to 5 ms); fail if it stays set.
2. Write the unit register address to `VLV_IOSF_ADDR`.
3. Write the data to `VLV_IOSF_DATA` (0 for a read).
4. Write `VLV_IOSF_DOORBELL_REQ` = `opcode << 16 | port << 8 | 0xF << 4 | 1`.
5. Poll until bit 0 clears (busy-wait, up to 10 ms). For a read, the result is in `VLV_IOSF_DATA`.

Do the whole access without being preempted, and serialise all sideband users with one lock. On Valleyview, a Punit access races
with the CPU entering deep C-states: keep the CPUs out of C6 (or wake them) for the duration of a Punit transaction.

Unit registers are listed in [DisplayLegacy.Sideband.md](DisplayLegacy.Sideband.md). PHY and channel selection: Valleyview has one
PHY with channel 0 for port B and channel 1 for port C. Cherryview has PHY0 (channel 0 = port B, channel 1 = port C) and PHY1
(channel 0 = port D). The PLL in the PHY belongs to a pipe: pipe A uses PHY0 channel 0, pipe B PHY0 channel 1, pipe C PHY1 channel 0.

### 6.3 SBI (Lynx Point sideband)

LPT's iCLK (clock generator) and mPHY (FDI receiver PHY) registers are reached through `SBI_ADDR`, `SBI_DATA`, `SBI_CTL_STAT`:

1. Wait until `SBI_CTL_STAT` status field (`SBI_STATUS_MASK`, bit 0) reads ready (0), up to 100 ms.
2. `SBI_ADDR` = register offset in bits 31:16 (`SBI_ADDR_VALUE`).
3. `SBI_DATA` = data (0 for a read).
4. `SBI_CTL_STAT` = destination (bit 16: 0 iCLK, 1 mPHY) | opcode (bits 15:8) | `SBI_STATUS_BUSY` (bit 0). Opcodes: iCLK read
   `SBI_CTL_OP_CRRD` = 6, iCLK write `SBI_CTL_OP_CRWR` = 7, mPHY read `SBI_CTL_OP_IORD` = 2, mPHY write `SBI_CTL_OP_IOWR` = 3 (a
   write is the read opcode with bit 8 set). Example iCLK read: `0x0000_0601`; mPHY write: `0x0001_0301`.
5. Wait for ready again (100 ms); the response field (bits 2:1) = 1 (`SBI_RESPONSE_FAIL`) means the access failed. For a read,
   the result is in `SBI_DATA`.

### 6.4 Pcode mailbox (Haswell, Broadwell)

CDCLK changes on Broadwell and the display voltage request go through the GT pcode mailbox (`GEN6_PCODE_MAILBOX` `0x138124`,
`GEN6_PCODE_DATA` `0x138128`, described in [Gen7IvyBridgeHaswell.md](Gen7IvyBridgeHaswell.md)): commands
`BDW_PCODE_DISPLAY_FREQ_CHANGE_REQ` (`0x18`, data 0) before the change and `HSW_PCODE_DE_WRITE_FREQ_REQ` (`0x17`, data = voltage level
index) after; Broadwell IPS uses `DISPLAY_IPS_CONTROL` (`0x19`, data `IPS_ENABLE | IPS_PCODE_CONTROL` = bits 31 and 30 to enable, 0 to
disable, section 15.4); Haswell writes `D_COMP` through `GEN6_PCODE_WRITE_D_COMP` (`0x11`, section 12.9). A mailbox transaction: wait for
`GEN6_PCODE_READY` (bit 31) clear, write `GEN6_PCODE_DATA`, write `GEN6_PCODE_MAILBOX` = `GEN6_PCODE_READY | command`, wait for bit 31 to
clear, then the low byte of the mailbox (`GEN6_PCODE_ERROR_MASK`) is the error code (0 = success).

## 7. Initialization

### 7.1 Bring-up order

A driver taking over the display from firmware does the following once at load and again after every resume from a state that
lost display power (S3, runtime D3, or a power well turning off):

1. Map the MMIO BAR. Identify the platform (section 1.2), the PCH (section 1.4) and the fused-off features (section 1.5).
2. Read the VBT from the OpRegion (section 8). It gives the outputs present, the LVDS/eDP panel timings and power delays, the
   SSC frequency, the backlight PWM frequency, the DDI buffer levels for HDMI, and the FDI receiver polarity.
3. Power up what is needed (section 7.7): Haswell/Broadwell power well 2; Valleyview/Cherryview display well and DPIO common
   lanes.
4. Program clock gating and chicken bits (section 7.2).
5. Read the core display clock (CDCLK) and the raw clock (sections 7.5, 7.6). These feed the AUX, PPS, GMBUS and PWM dividers.
6. Program the PCH reference clocks (section 7.4) on PCH-split platforms.
7. Initialise every panel power sequencer: unlock the registers (`PANEL_UNLOCK_REGS`) and program the delays and divider
   (section 12.16) for each panel present.
8. Disable the VGA plane (section 7.3).
9. Either read and keep the pipe configuration the firmware set up, or turn everything off: for each active pipe run its disable
   sequence (section 12). The simplest correct driver disables all pipes, ports and PLLs here and sets modes from scratch.
10. Set up interrupts (section 14) and hotplug detection (section 12.18).
11. Set the watermarks for the configuration (section 12.19) and then the first mode (section 12).

### 7.2 Clock gating and chicken bits

Apply these at init and after each resume. All are set or cleared with read-modify-write unless a value is given.

| Platform | Settings |
|---|---|
| i965GM | `DSPCLK_GATE_D` = 0 |
| G4x | `DSPCLK_GATE_D` = `VRHUNIT_CLOCK_GATE_DISABLE` \| `OVRUNIT_CLOCK_GATE_DISABLE` \| `OVCUNIT_CLOCK_GATE_DISABLE` (GM45 also `DSSUNIT_CLOCK_GATE_DISABLE`); trickle feed disable on all primary planes |
| Ironlake | `ILK_DSPCLK_GATE_D` = `ILK_VRHUNIT_CLOCK_GATE_DISABLE` \| `ILK_DPFCRUNIT_CLOCK_GATE_DISABLE` \| `ILK_DPFCUNIT_CLOCK_GATE_DISABLE` \| `ILK_DPFDUNIT_CLOCK_GATE_ENABLE` \| `ILK_DPARBUNIT_CLOCK_GATE_ENABLE`; `ILK_DISPLAY_CHICKEN2` \|= `ILK_DPARB_GATE` \| `ILK_VSDPFD_FULL` \| `ILK_ELPIN_409_SELECT`; `DISP_ARB_CTL` \|= `DISP_FBC_WM_DIS`; mobile: `ILK_DISPLAY_CHICKEN1` \|= `ILK_FBCQ_DIS`; trickle feed disable on all primary planes |
| Sandy Bridge | `ILK_DSPCLK_GATE_D` = `ILK_VRHUNIT_CLOCK_GATE_DISABLE`, then \|= `ILK_DPARBUNIT_CLOCK_GATE_ENABLE` \| `ILK_DPFDUNIT_CLOCK_GATE_ENABLE`; `ILK_DISPLAY_CHICKEN2` \|= `ILK_ELPIN_409_SELECT` \| `ILK_DPARB_GATE` \| `ILK_VSDPFD_FULL`; `ILK_DISPLAY_CHICKEN1` \|= `ILK_FBCQ_DIS` \| `ILK_PABSTRETCH_DIS`; trickle feed disable |
| Ivy Bridge | `ILK_DSPCLK_GATE_D` = `ILK_VRHUNIT_CLOCK_GATE_DISABLE`; `ILK_DISPLAY_CHICKEN1` \|= `ILK_FBCQ_DIS`; trickle feed disable |
| Haswell, Broadwell | `CHICKEN_PIPESL_1(PIPE_A)` \|= `HSW_FBCQ_DIS` (bit 22); `CHICKEN_PAR1_1` \|= `HSW_MASK_VBL_TO_PIPE_IN_SRD` (bit 15); for every pipe `CHICKEN_PIPESL_1(pipe)` \|= `HSW_UNMASK_VBL_TO_REGS_IN_SRD` (bit 15) on Haswell, `BDW_UNMASK_VBL_TO_REGS_IN_SRD` (bit 0) on Broadwell; Broadwell also `CHICKEN_PAR2_1` \|= `KVM_CONFIG_CHANGE_NOTIFICATION_SELECT` |
| IBX | `SOUTH_DSPCLK_GATE_D` = `PCH_DPLSUNIT_CLOCK_GATE_DISABLE` |
| CPT/PPT | `SOUTH_DSPCLK_GATE_D` = `PCH_DPLSUNIT_CLOCK_GATE_DISABLE` \| `PCH_DPLUNIT_CLOCK_GATE_DISABLE` \| `PCH_CPUNIT_CLOCK_GATE_DISABLE`; `SOUTH_CHICKEN2` \|= `DPLS_EDP_PPS_FIX_DIS`; for each pipe: `TRANS_CHICKEN2(pipe)` \|= `TRANS_CHICKEN2_TIMING_OVERRIDE`, with `TRANS_CHICKEN2_FDI_POLARITY_REVERSED` set if the VBT says the FDI receiver polarity is inverted, and the two deep-colour bits (`TRANS_CHICKEN2_DISABLE_DEEP_COLOR_COUNTER`, `..._MODESWITCH`) cleared; `TRANS_CHICKEN1(pipe)` = `TRANS_CHICKEN1_DP0UNIT_GC_DISABLE` |
| LPT | LPT-LP: `SOUTH_DSPCLK_GATE_D` \|= `PCH_LP_PARTITION_LEVEL_DISABLE`; `TRANS_CHICKEN1(PIPE_A)` \|= `TRANS_CHICKEN1_DP0UNIT_GC_DISABLE` |

"Trickle feed disable" means: for every primary plane set `DISP_TRICKLE_FEED_DISABLE` in `DSPCNTR` and rewrite `DSPSURF` with its
current value to latch it.

### 7.3 Disabling the VGA plane

The legacy VGA plane is controlled by `VGACNTRL` (`0x71400`) on Gen2 to Gen4, `CPU_VGACNTRL` (`0x41000`) on Ironlake and later,
and `VLV_VGACNTRL` (`0x1F1400`) on Valleyview/Cherryview. Bit 31 `VGA_DISP_DISABLE` turns it off.

1. If `VGA_DISP_DISABLE` is already set and VGA decoding is off, go to step 5.
2. With VGA I/O decoding enabled for the device, write 0x01 to the sequencer index port `0x3C4`, read `0x3C5`, set bit 5
   (screen off) and write it back.
3. Read the miscellaneous output register at `0x3CC`, clear bit 1 (memory access enable) and bit 0 (colour/CGA addressing,
   which selects MDA addressing), and write it to `0x3C2`.
4. Wait 300 microseconds.
5. Write `VGA_DISP_DISABLE` to the VGA control register and read it back.

On Haswell/Broadwell the VGA control register is in power well 2 and loses its value when the well turns off; repeat the write after
each power-up of the well. On Valleyview/Cherryview repeat it after each display well power-up.

### 7.4 PCH reference clocks

#### Ironlake to Ivy Bridge (`PCH_DREF_CONTROL`, `0xC6200`)

Fields: CPU source output (bits 14:13: 0 disabled, 2 downspread, 3 non-spread), SSC source (12:11: 0 off, 2 on), non-spread
source (10:9: 0 off, 1 CK505, 2 on), superspread source (8:7), `DREF_SSC4_CENTERSPREAD` (6), `DREF_SSC1_ENABLE` (1),
`DREF_SSC4_ENABLE` (0).

Compute the final state, and do nothing if it equals the current value:

- Non-spread source: CK505 if IBX and the VBT says a CK505 clock chip is present, otherwise the internal source.
- If a panel (LVDS or eDP) exists: SSC source on; `DREF_SSC1_ENABLE` if the panel uses SSC (VBT) and SSC is possible (always on
  CPT, only with CK505 on IBX); CPU source output downspread (with SSC) or non-spread (without) if there is a CPU eDP on port A,
  otherwise disabled.
- If no panel but a running PCH PLL uses the SSC input (`PLL_REF_INPUT_MASK` = `PLLB_REF_INPUT_SPREADSPECTRUMIN`): SSC source and
  `DREF_SSC1_ENABLE` on.
- Otherwise SSC source and SSC1 off, CPU output disabled.

Apply in steps, each followed by a posting read and a 200 microsecond wait:

1. With a panel: write the value with the non-spread source and the SSC source/SSC1 bits; then write the CPU source output field.
2. Without a panel: write CPU source output disabled; then, unless a PLL uses SSC, write SSC source disabled and SSC1 off.

Before the IBX B stepping the hardware ignores this register.

#### Lynx Point (iCLK over SBI)

The CLKOUT_DP reference that feeds the CPU's SPLL/WRPLL SSC input and the FDI link is set in the iCLK unit (section 6.3). If
any of SPLL (reference `SPLL_REF_MUXED_SSC` without `HSW_CPU_SSC_ENABLE` in `FUSE_STRAP`, or `SPLL_REF_PCH_SSC_BDW`) or WRPLL1/2
(`WRPLL_REF_PCH_SSC`, or on Broadwell and Haswell ULT the muxed SSC reference without `HSW_CPU_SSC_ENABLE`) runs from the PCH SSC
reference, leave the clock alone. Otherwise, if a VGA (CRT) output exists, bend the clock to 0 and enable it with spread and FDI;
else disable it.

Enable CLKOUT_DP (`with_spread`, `with_fdi`; FDI needs spread; LPT-LP has no FDI):

1. iCLK `SBI_SSCCTL` (`0x020C`): clear `SBI_SSCCTL_DISABLE` (bit 0), set `SBI_SSCCTL_PATHALT` (bit 3). Wait 24 microseconds.
2. With spread: clear `SBI_SSCCTL_PATHALT`. With FDI also program the FDI mPHY (below).
3. Set `SBI_GEN0_CFG_BUFFENABLE_DISABLE` (bit 0) in `SBI_GEN0` (`0x1F00`, LPT-LP) or `SBI_DBUFF0` (`0x2A00`, LPT-H).

Disable CLKOUT_DP: clear bit 0 of `SBI_GEN0`/`SBI_DBUFF0`; then if `SBI_SSCCTL` is not disabled: set `PATHALT` if it was clear
and wait 32 microseconds, then set `SBI_SSCCTL_DISABLE`.

Bend (spread offset in steps of 5 from -50 to +50; the driver uses 0): `SBI_SSCDITHPHASE` (`0x0204`) = `0xAAAAAAAB` if the step
is an odd multiple of 5, else 0; low 16 bits of `SBI_SSCDIVINTPHASE` (`0x0200`) from the table:

| Steps | 50, 45 | 40, 35 | 30, 25 | 20, 15 | 10, 5 | 0, -5 | -10, -15 | -20, -25 | -30, -35 | -40, -45 | -50 |
|---|---|---|---|---|---|---|---|---|---|---|---|
| Value | `0x3B23` | `0x3C23` | `0x3D23` | `0x3E23` | `0x3F23` | `0x0025` | `0x0125` | `0x0225` | `0x0325` | `0x0425` | `0x0525` |

FDI mPHY programming (LPT-H only):

1. Reset the mPHY sideband: set `FDI_MPHY_IOSFSB_RESET_CTL` (bit 12) in `SOUTH_CHICKEN2`, wait up to 100 microseconds for
   `FDI_MPHY_IOSFSB_RESET_STATUS` (bit 13); clear bit 12 and wait up to 100 microseconds for bit 13 to clear.
2. Read-modify-write these mPHY registers (SBI destination mPHY):

| mPHY register | Change |
|---|---|
| `0x8008` | bits 31:24 = `0x12` |
| `0x2008`, `0x2108` | set bit 11 |
| `0x206C`, `0x216C` | set bits 24, 21, 18 |
| `0x2080`, `0x2180` | bits 15:13 = 5 |
| `0x208C`, `0x218C` | bits 7:0 = `0x1C` |
| `0x2098`, `0x2198` | bits 23:16 = `0x1C` |
| `0x20C4`, `0x21C4` | set bit 27 |
| `0x20EC`, `0x21EC` | bits 31:28 = 4 |

### 7.5 Core display clock (CDCLK)

The CDCLK limits the pixel rate of each pipe and clocks the AUX channel on CPU port A. Read it at init; only Broadwell,
Valleyview and Cherryview let the driver change it.

Fixed values (kHz): i830 133333; i845G 200000; i865G 266667; i915G 333333; i945G, i965G/Q, Sandy Bridge, Ivy Bridge 400000;
Ironlake 450000.

Read from configuration space or MCHBAR:

| Platform | Rule (kHz) |
|---|---|
| i85x | PCI revision 1 of device 0:0.0: 133333. Otherwise `HPLLCC` (config `0xC0` of device 0:0.3) bits 2:0: 0, 1, 4 → 200000; 7 → 250000; 2 → 133333; 3, 5, 6 → 266667 |
| i915GM | `GCFGC` (config `0xF0` of 0:2.0) bit 7 set → 133333; else bits 6:4 = 4 → 333333, otherwise 190000 |
| i945GM | as i915GM, values 133333 / 320000 / 200000 |
| Pineview | `GCFGC` bits 6:4: 0 → 266667, 1 → 333333, 2 → 444444, 5 → 200000, 6 → 133333, 7 → 166667 |
| G33, G45 | divisor table below |
| i965GM | divisor table below |
| GM45 | VCO 2666667, 4000000 or 5333333: `GCFGC` bit 12 set → 333333 else 222222. VCO 3200000: 320000 or 228571 |
| Haswell | `LCPLL_CTL` `LCPLL_CD_SOURCE_FCLK` set → 800000; else `FUSE_STRAP` `HSW_CDCLK_LIMIT` → 450000; else frequency field (bits 27:26) = 0 → 450000; else ULT/ULX → 337500, others 540000 |
| Broadwell | `LCPLL_CD_SOURCE_FCLK` set → 800000; else `HSW_CDCLK_LIMIT` fused → 450000; else `LCPLL_CTL` bits 27:26: 0 → 450000, 1 → 540000, 2 → 337500, 3 → 675000 |
| Valleyview, Cherryview | CCK clock (below) |

The HPLL VCO is read from MCHBAR `HPLLVCO` (`0x10C38` in the GPU BAR) or `HPLLVCO_MOBILE` (`0x10C0F`) on Pineview and mobile
parts; bits 2:0 index:

| Platform | 0 | 1 | 2 | 3 | 4 | 5 | 6 |
|---|---|---|---|---|---|---|---|
| G33 | 3200000 | 4000000 | 5333333 | 4800000 | 6400000 | | |
| Pineview | 3200000 | 4000000 | 5333333 | 4800000 | 2666667 | | |
| i965GM | 3200000 | 4000000 | 5333333 | 6400000 | 3333333 | 3566667 | 4266667 |
| G45 | 3200000 | 4000000 | 5333333 | 4800000 | | | |
| GM45 | 3200000 | 4000000 | 5333333 | 6400000 | 2666667 | 4266667 | |

G33/G45: index = `GCFGC` bits 6:4 into the row for the VCO; CDCLK = round(VCO / divisor). If the VCO or the index is outside the
table, use 190476.

| VCO (MHz) | divisors for index 0..5 |
|---|---|
| 3200 | 12, 10, 8, 7, 5, 16 |
| 4000 | 14, 12, 10, 8, 6, 20 |
| 4800 | 20, 14, 12, 10, 8, 24 |
| 5333 | 20, 16, 12, 12, 8, 28 |

i965GM: index = `GCFGC` bits 12:8 minus 1; VCO 3200 → 16, 10, 8; 4000 → 20, 12, 10; 5333 → 24, 16, 14.

Valleyview/Cherryview CCK clocks: HPLL VCO = {800, 1600, 2000, 2400} MHz indexed by CCK `CCK_FUSE_REG` (`0x08`) bits 1:0. A CCK
clock-control register holds a divider in bits 4:0 and the status (current divider) in bits 12:8; the clock is
`round(2 * VCO / (status + 1))`. CDCLK uses `CCK_DISPLAY_CLOCK_CONTROL` (`0x6B`), the raw clock `CCK_DISPLAY_REF_CLOCK_CONTROL`
(`0x6C`), the CZ clock `CCK_CZ_CLOCK_CONTROL`.

#### Choosing the CDCLK (Broadwell, Valleyview, Cherryview)

For each pipe the minimum CDCLK is `ceil(pixel_rate * 100 / (guardband * ppc))`, where `ppc` is 2 for a double-wide pipe and 1
otherwise, and the guardband is 100 on Haswell/Broadwell, 95 on Cherryview and 90 on every other platform. Other users raise the
minimum of a pipe:

- IPS (Haswell/Broadwell): pixel rate at most 95% of CDCLK (section 15.4).
- Audio on Broadwell: a DP output with audio, a link rate of 5.4 Gbit/s or more and four lanes needs CDCLK >= 432000 (so 450000).
- Audio on Valleyview/Cherryview DP: CDCLK >= the DP link clock in kHz (162000 or 270000; 270000 means at least 320000).
- MIPI DSI on Valleyview: CDCLK >= 320000 (some panels lose sync below it). No DSI minimum on Cherryview.
- FBC on Haswell/Broadwell, and IPS on Broadwell: `ceil(pixel_rate * 100 / 95)`. If that exceeds the maximum CDCLK, FBC or IPS
  is simply not used instead.
- Each enabled plane: `ceil(pixel_rate * num / den)` (`pixel_rate` already includes panel fitter downscaling; `cpp` is bytes per
  pixel; "active" counts the primary and sprites of the pipe, not the cursor):

  | Planes | Ratio `num/den` |
  |---|---|
  | Gen2 to Gen6 primary (`i9xx`) | 10/8 for 8 bytes per pixel, else 1; halve (den x 2) on a double-wide pipe |
  | Ivy Bridge primary | 2 active planes: 10/8 (cpp 8), 17/16 (cpp 4), else 1; otherwise 9/8 (cpp 8), else 1 |
  | Ivy Bridge sprite, unscaled | as the Ivy Bridge primary |
  | Ivy Bridge sprite, scaled horizontally | 12/8 (cpp 8), 19/16 (cpp 4), 33/32 (cpp 2), else 1; the result is further multiplied by `src_w / min(src_w, dst_w)` |
  | Haswell/Broadwell primary and sprite | 2 active planes: 10/8 (cpp 8), else 1; otherwise 9/8 (cpp 8), else 1 |
  | Valleyview/Cherryview primary and sprites | 3 active: 11/8 (cpp 8), 18/16 (cpp 4), else 1; 2 active: 10/8 (cpp 8), 17/16 (cpp 4), else 1; 1 active: 10/8 (cpp 8), else 1 |
  | G4x, Ironlake, Sandy Bridge sprite | `hscale` = max(1, src_w/dst_w) in 16.16; `decimate` = floor(log2(hscale)); `hscale >>= decimate`; `limit` = 9 - decimate, minus 1 more for RGB formats; result `ceil(pixel_rate * 10 * hscale / (limit << 16))` |

The device CDCLK is the maximum over all pipes; a request above the platform maximum is refused.

- Broadwell: required > 540000 → 675000; > 450000 → 540000; > 337500 → 450000; else 337500. Voltage level: 337500 → 2,
  450000 → 0, 540000 → 1, 675000 → 3.
- Valleyview and Cherryview: `freq_320` = 333333 if `(2 * VCO) % 320000 != 0`, else 320000. Valleyview only: required >
  `freq_320` → 400000. Both: required > 266667 → `freq_320`; required > 0 → 266667; no pipe active → 200000 (200 MHz gives an
  unstable picture, so it is used only with all pipes off).
- Voltage level: Valleyview CDCLK >= 320000 → 2, >= 266667 → 1, else 0. Cherryview level = `round(2 * VCO / CDCLK) - 1`.

#### Changing the CDCLK

Broadwell (all pipes may stay on, but the change must not race with modesets):

1. Send pcode `BDW_PCODE_DISPLAY_FREQ_CHANGE_REQ` (`0x18`, data 0) and wait for completion (section 6.4).
2. Check `LCPLL_CTL`: of the bits `LCPLL_PLL_DISABLE`, `LCPLL_PLL_LOCK`, `LCPLL_CD_CLOCK_DISABLE`, `LCPLL_ROOT_CD_CLOCK_DISABLE`,
   `LCPLL_CD2X_CLOCK_DISABLE`, `LCPLL_POWER_DOWN_ALLOW` and `LCPLL_CD_SOURCE_FCLK` only `LCPLL_PLL_LOCK` may be set; otherwise
   the CDCLK is not running from the LCPLL and must not be changed.
3. Set `LCPLL_CD_SOURCE_FCLK` (bit 21); wait up to 100 microseconds for `LCPLL_CD_SOURCE_FCLK_DONE` (bit 19).
4. Write the frequency field (bits 27:26) for the new CDCLK.
5. Clear `LCPLL_CD_SOURCE_FCLK`; wait up to 1 microsecond for `FCLK_DONE` to clear.
6. Write `CDCLK_FREQ` (`0x46200`) = CDCLK in MHz (rounded) minus 1.
7. Send pcode `HSW_PCODE_DE_WRITE_FREQ_REQ` (`0x17`) with the voltage level.

If the pcode request of step 1 fails, do not change the clock.

Valleyview:

1. Punit `PUNIT_REG_DSPSSPM` (`0x36`): write the voltage level into the guarantee field `DSPFREQGUAR` (bits 15:14); poll the status
   field `DSPFREQSTAT` (bits 31:30) every 500 microseconds, up to 50 ms, until it equals the level.
2. For 400000 only: write `round(2 * VCO / CDCLK) - 1` into bits 4:0 of CCK `CCK_DISPLAY_CLOCK_CONTROL` and poll bits 12:8 until
   they equal it (50 ms).
3. Bunit `BUNIT_REG_BISOC` (unit `0x03`, register `0x11`): low 7 bits = 18 for 400000, else 12.
4. Program the PFI credits (below).

Cherryview: Punit `PUNIT_REG_DSPSSPM` guarantee field bits 12:8 = level, status bits 28:24, same polling; then the PFI credits.

PFI credits (`GCI_CONTROL`, `0x18650C`): `PFI_CREDIT(x)` = `(x - 8) << 28` for x in 8..15, `PFI_CREDIT_63` = `9 << 28`
(Cherryview), `PFI_CREDIT_RESEND` bit 27, `VGA_FAST_MODE_DISABLE` bit 14. Default credit value 12 on Cherryview, 8 on Valleyview; if CDCLK
>= the CZ clock use `PFI_CREDIT_63` on Cherryview, `PFI_CREDIT(15)` on Valleyview. Write `VGA_FAST_MODE_DISABLE | PFI_CREDIT(default)`
first, then `VGA_FAST_MODE_DISABLE | credits | PFI_CREDIT_RESEND`.

### 7.6 Raw clock

| Platform | Raw clock |
|---|---|
| IBX, CPT, LPT | `PCH_RAWCLK_FREQ` (`0xC6204`) bits 9:0, in MHz |
| Valleyview, Cherryview | CCK `CCK_DISPLAY_REF_CLOCK_CONTROL` clock (section 7.5); write the MHz value to `RAWCLK_FREQ_VLV` |
| G4x, Pineview | front-side-bus clock / 4. FSB from MCHBAR `CLKCFG` straps (400, 533, 667, 800, 1067, 1333 MHz; table in [Gen4Gen5.md](Gen4Gen5.md)) |
| Ironlake (FSB for the memory-bandwidth tables) | `CSIPLL0` bits 9:0: `0x0C` → 3200000, `0x0E` → 3733333, `0x10` → 4266667, `0x12` → 4800000, `0x14` → 5333333, `0x16` → 5866667, `0x18` → 6400000 kHz |

### 7.7 Display power wells

#### Haswell, Broadwell

Power well 2 holds pipes B and C, transcoders A to C with their DDI functions, the panel fitters of B and C, VGA, audio, and the
DDI B to E port logic. The eDP transcoder, pipe A and DDI A are always powered. Each requester (BIOS, driver, KVMR, debug) has a
register: `HSW_PWR_WELL_CTL1` (BIOS, `0x45400`), `HSW_PWR_WELL_CTL2` (driver, `0x45404`), `..CTL3` (KVMR), `..CTL4` (debug). Bit
31 requests the well, bit 30 reports its state. The well is on while any requester asks for it.

Enable: set bit 31 in `HSW_PWR_WELL_CTL2`, wait up to 1 ms for bit 30. Then (Broadwell) re-initialise the interrupt registers of
pipes B and C (`GEN8_DE_PIPE_IMR/IER(pipe)`, section 14), whose contents were lost, and rewrite `VGACNTRL`.
Disable: (Broadwell) mask and clear the pipe B/C interrupt registers first; clear bit 31; poll bit 30 clear. The well stays on
while another requester's bit is set: at takeover, move a BIOS request (bit 31 of `HSW_PWR_WELL_CTL1`) to the driver register
and clear the BIOS bit.

#### Valleyview

Wells are controlled by the Punit (section 6.2): control `PUNIT_REG_PWRGT_CTRL` (`0x60`), status `PUNIT_REG_PWRGT_STATUS`
(`0x61`), two bits per well at bit `2 * index`: 0 = on, 1 = clock gated, 2 = reset, 3 = power gated. Indices: display (`DISP2D`)
3, DPIO common lane 5, TX lanes B 0/1 6, B 2/3 7, C 0/1 8, C 2/3 9, RX lanes 0x0A, 0x0B; Cherryview DPIO common D 0x0C.

Set a well: if the status already matches, stop; otherwise write the new value into its field of the control register and poll
the status every 500 microseconds up to 100 ms.

Display well, after power-on:

1. For each pipe, `DPLL(pipe)` \|= `DPLL_REF_CLK_ENABLE_VLV` \| `DPLL_VGA_MODE_DIS` (\| `DPLL_INTEGRATED_CRI_CLK_VLV` for pipes B
   and C).
2. `VLV_DSPCLK_GATE_D`: set `VRHUNIT_CLOCK_GATE_DISABLE`, keep `DPOUNIT_CLOCK_GATE_DISABLE` as found (a DSI pipe left running
   by the firmware hangs if it is cleared), clear the rest. `MI_ARB_VLV` = `MI_ARB_DISPLAY_TRICKLE_FEED_DISABLE_VLV`.
   `CBR1_VLV` = 0. `RAWCLK_FREQ_VLV` = raw clock in MHz.
3. Enable the display interrupts (section 14), set up hotplug, reset the CRT hotplug block, disable VGA (section 7.3), and write
   `PANEL_UNLOCK_REGS` into both PPS control registers.

Before power-off: disable display interrupts and reset the PPS state of both sequencers (power sequencer to port mapping becomes
invalid).

DPIO common lane well: after power-on set `DPIO_CMNRST` (bit 0) in `DPIO_CTL` (`0x182110`); before power-off all pipe PLLs must
be off, then clear `DPIO_CMNRST`.

#### Cherryview

As Valleyview, plus:

- Pipe A has its own well, controlled through Punit `PUNIT_REG_DSPSSPM` (`0x36`): control field at bits `2 * pipe + 1 : 2 * pipe`,
  status at bits `2 * pipe + 17 : 2 * pipe + 16`, same values (0 on, 1 clock gated, 2 reset, 3 power gated), polled every 500
  microseconds up to 100 ms. The display-well initialisation of Valleyview runs after this well is powered on, and its
  de-initialisation before power-off.
- DPIO common lane wells (PHY0 for ports B/C, PHY1 for port D). Enable:
  1. Wait 1 microsecond; Punit power on (indices 5 and 0x0C).
  2. Poll `DISPLAY_PHY_STATUS` (`0x1E0104`) bit `PHY_POWERGOOD(phy)` (PHY0 bit 31, PHY1 bit 30) up to 1 ms.
  3. DPIO `CHV_CMN_DW28` \|= `DPIO_DYNPWRDOWNEN_CH0` \| `DPIO_CL1POWERDOWNEN` \| `DPIO_SUS_CLK_CONFIG_GATE_CLKREQ`.
  4. PHY0: `CHV_CMN_DW6_CH1` \|= `DPIO_DYNPWRDOWNEN_CH1`. PHY1: `CHV_CMN_DW30` \|= `DPIO_CL2_LDOFUSE_PWRENB`.
  5. `DISPLAY_PHY_CONTROL` (`0x1E0100`) \|= `PHY_COM_LANE_RESET_DEASSERT(phy)` (bit `phy`).
  Disable: all PLLs of that PHY off; clear `PHY_COM_LANE_RESET_DEASSERT(phy)`; Punit power gate.
- `DISPLAY_PHY_CONTROL` also overrides lane power-down: `PHY_CH_POWER_DOWN_OVRD_EN(phy, ch)` at bit `2*phy + ch + 27`,
  `PHY_CH_POWER_DOWN_OVRD(mask, phy, ch)` (4-bit lane mask) at bit `8*phy + 4*ch + 11`, `PHY_LDO_SEQ_DELAY(delay, phy)` at bit
  `2*phy + 23` (0 = 0 ns, 1 = 200 ns, 2 = 600 ns), `PHY_CH_POWER_MODE(mode, phy, ch)` at bit `6*phy + 3*ch + 2` (1 = SU_PSR,
  7 = DEEP_PSR). To power-gate unused lanes of a channel write the mask of lanes to keep off into the OVRD field and set
  OVRD_EN; to release, clear OVRD_EN. Keep a software copy of this register, since it is write-mostly.
- Port D readiness is in `DPIO_PHY_STATUS` (`0x186240`); ports B and C in `DPLL(PIPE_A)` bits 3:0 and 7:4 (section 12.21).

### 7.8 Reading the firmware's configuration

To keep a mode set by the firmware ("fastboot"), read back for each pipe: `TRANSCONF` (enabled, bpc), the timing registers (add 1
to each field), `PIPESRC`, the panel fitter, the PLL (`DPLL`/`FP0` and the formulas of section 12.5, or `PORT_CLK_SEL` and the
WRPLL/SPLL/LCPLL settings on DDI platforms, or the DPIO dividers on Valleyview/Cherryview), the M/N registers, which port is
enabled with this pipe selected, and the primary plane surface and stride. If any value cannot be explained by the driver's own
computation for the same mode, disable that pipe and set the mode again.

## 8. Firmware

The display engine runs no firmware on these generations (the DMC microcontroller starts with Skylake). What the driver needs from
the platform firmware is the Video BIOS Table (VBT): on systems with ACPI it is found through the OpRegion, whose physical
address is in the `ASLS` PCI configuration register (`0xFC`); otherwise it is inside the legacy video option ROM. The VBT format
(blocks for general features, child devices, LVDS/eDP panel data, backlight, SDVO mapping, MIPI sequences) is shared with later
generations and is described in [DisplaySkylakeAndLater.md](DisplaySkylakeAndLater.md). Values this engine needs from it:

- Child device list: which ports exist, their type (HDMI, DP, DVI, eDP, LVDS, VGA, TV), DDC/GMBUS pin, AUX channel, HDMI level
  shifter (DDI buffer entry for HDMI, section 12.8), and SDVO slave address and wiring.
- LVDS: fixed mode, dual-link flag, SSC enable and frequency, 18/24 bpp, power sequencer delays.
- eDP: power sequencer delays (T1+T3, T8, T9, T10, T11+T12 in 100 microsecond units), link rate and lane count preference,
  vswing table selection (low-swing eDP table on Broadwell).
- Backlight: PWM frequency in Hz, polarity, minimum level, controller (CPU or PCH).
- CK505 clock chip presence (IBX), FDI receiver polarity (CPT/LPT), and the `display_clock_mode`.
- The OpRegion also carries the ASLE mailbox used for firmware-requested backlight changes (the `I915_ASLE_INTERRUPT` / `DE_GSE`
  interrupt, section 14).

## 9. Memory management

The display engine reads only through the global GTT. Every surface address programmed into a plane, sprite or cursor register is a
GGTT offset (see [MemoryAndSubmission.md](MemoryAndSubmission.md)), with these exceptions and rules:

- Surface alignment (GGTT address): primary plane on Gen2/Gen3 no extra requirement; i965 X-tiled 4 KiB, linear 128 KiB; G4x
  and Ironlake to Broadwell 4 KiB, 256 KiB when the plane is used for asynchronous flips. Sprites 4 KiB. Cursor: i845G/i865G 32
  bytes; i830 16 KiB (physical); i85x 256 bytes (physical); all others 4 KiB. With VT-d (an IOMMU) translating display accesses on
  Sandy Bridge to Broadwell, use 256 KiB for primary planes, 128 KiB for sprites and 64 KiB for cursors.
- Stride: a multiple of 64 bytes; X-tiled surfaces a multiple of the tile width (512 bytes; 128 bytes on Gen2).
- Tiling: the planes read X-tiled surfaces (`DISP_TILED`, `SPRITE_TILED`); Y tiling is not displayable before Skylake. On Gen2 to
  Gen4 an X-tiled scanout buffer must be covered by a fence register (FBC requires a fence on every generation up to Sandy Bridge,
  section 12.20). Tiled stride limits are in section 5.2.
- Physical cursor and overlay: on i830, i85x, i915G/GM and i945G/GM the cursor base (`CURBASE`) and the overlay register image
  (`OVADD`) are physical bus addresses of contiguous memory, not GGTT offsets.
- Stolen memory: the FBC compressed buffer (CFB) and, on Gen2 to Gen4, the line-length buffer (LLB, 4 KiB) live in stolen memory
  (`BSM`). The CFB must lie in the first 256 MiB of stolen memory on G4x and later (4 GiB elsewhere), and on Broadwell not in the
  last 8 MiB of stolen memory.
- The GGTT entries backing a scanout buffer must stay valid while the plane is enabled; an invalid entry raises a display page
  fault (`DE_GTT_FAULT`, `ERR_INT_*_FAULT`, `GEN8_PIPE_*_FAULT`, `DPINVGTT` on Valleyview/Cherryview, section 14).
- Caching: the display engine does not snoop CPU caches. Scanout surfaces must be mapped uncached or write-combined for the CPU,
  or the CPU must flush the lines it wrote before the plane reads them.

## 10. Command submission

The display engine is programmed through MMIO, not through rings. The render and blitter rings can, however, update the display
synchronously with rendering, which these generations use for tear-free page flips:

- `MI_DISPLAY_FLIP` (Gen2 to Gen7): changes the surface address of a primary plane (and on Gen4+ the stride and tiling) at the next
  vertical blank, from the command stream. Completion is reported with the plane's flip-done interrupt
  (`DE_PLANE_FLIP_DONE`, `I915_DISPLAY_PLANE_x_FLIP_PENDING_INTERRUPT`).
- `MI_WAIT_FOR_EVENT` with a pipe's vblank or scan-line event, and `MI_LOAD_SCAN_LINES_INCL/EXCL`, let a ring wait for a scan-out
  position.
- `MI_OVERLAY_FLIP` (Gen2 to Gen4) loads the overlay register image.

The command encodings are described in the per-generation documents ([Gen3.md](Gen3.md), [Gen4Gen5.md](Gen4Gen5.md),
[Gen6SandyBridge.md](Gen6SandyBridge.md), [Gen7IvyBridgeHaswell.md](Gen7IvyBridgeHaswell.md), [Gen8Broadwell.md](Gen8Broadwell.md)).
A driver can do every display update with MMIO alone; the MMIO path (section 5.2) is the one described here.

## 11. Rendering and compute state

Not applicable to the display engine.

## 12. Display

### 12.1 Mode-set sequence: Gen2 to Gen4 (GMCH)

Enable a pipe (the port, PLL and panel fitter belong to it; "encoder" steps are those of the output, sections 12.6 to 12.14):

1. Compute the PLL dividers (section 12.5), the timings and `TRANSCONF`.
2. Write the M/N registers (DP on G4x only, section 12.7), the timing registers (section 5.1), `PIPESRC` = `(w - 1) << 16 | (h - 1)`,
   and `TRANSCONF` without the enable bit (bits: double wide; on G4x the bpc field `TRANSCONF_BPC_6/8/10` (bits 7:5 = 2, 0, 1) and
   `TRANSCONF_DITHER_EN | TRANSCONF_DITHER_TYPE_SP` when dithering below 30 bpp; interlace mode `TRANSCONF_INTERLACE_W_FIELD_INDICATION`
   (6) for Gen2/3 or SDVO, `TRANSCONF_INTERLACE_W_SYNC_SHIFT` (5) for Gen4 others, progressive 0; gamma mode; frame start delay 0).
3. Encoder pre-enable (port register set up without its enable bit; LVDS port powered, section 12.14).
4. Enable the PLL (section 12.5).
5. Panel fitter (section 5.5), palette (section 5.6).
6. Watermarks for the new configuration (section 12.19).
7. Set `TRANSCONF_ENABLE`. If the pipe has no frame counter (Gen2), wait until `PIPEDSL` changes (the scan line moves).
8. Enable vblank interrupts for the pipe, then the planes (section 5.2).
9. Encoder enable (port enable, panel power on, backlight).
10. Gen2: wait one vblank.

Disable a pipe:

1. Gen2: wait one vblank. Encoder disable (backlight off, panel off, port off for most outputs).
2. Disable planes and vblank interrupts.
3. Clear `TRANSCONF_ENABLE` (and `TRANSCONF_DOUBLE_WIDE`); on Gen4+ wait up to 100 ms for `TRANSCONF_STATE_ENABLE` (bit 30) to clear,
   on Gen2/3 wait until `PIPEDSL` stops changing (sample it twice 5 ms apart, up to 100 ms).
4. Disable the panel fitter.
5. Encoder post-disable (port off where it was not done in step 1).
6. Disable the PLL: write `DPLL` = `DPLL_VGA_MODE_DIS` and read it back.
7. Recompute watermarks.
8. i830 only: both pipes must keep running. Instead of disabling, set up pipe and PLL with a 640x480 dummy mode and leave them on.

### 12.2 Mode-set sequence: Valleyview, Cherryview

1. Write M/N (DP), timings, `PIPESRC`, `TRANSCONF` (as G4x, plus `TRANSCONF_COLOR_RANGE_SELECT` for limited-range output).
   `VLV_PIPE_MSA_MISC(pipe)` = 0. Cherryview pipe B: `CHV_BLEND` = `CHV_BLEND_LEGACY`, `CHV_CANVAS` = 0.
2. Encoder pre-PLL-enable: port register without enable; DPIO lane reset and clock-channel setup (section 12.21).
3. Enable the PLL (section 12.5).
4. Encoder pre-enable: DPIO lane programming and signal levels, infoframes; for HDMI and DP the port enable happens here and the
   driver waits for the lanes to report ready (section 12.21).
5. Panel fitter, palette, watermarks; set `TRANSCONF_ENABLE`; enable vblank interrupts and planes; encoder enable (DP link training,
   backlight).

Disable is the reverse, with the PLL disabled after encoder post-disable: Valleyview `DPLL` = `DPLL_INTEGRATED_REF_CLK_VLV |
DPLL_REF_CLK_ENABLE_VLV | DPLL_VGA_MODE_DIS` (| `DPLL_INTEGRATED_CRI_CLK_VLV` for pipes B, C); Cherryview the same with
`DPLL_SSC_REF_CLK_CHV` in place of the integrated reference bit, then clear `DPIO_DCLKP_EN` in `CHV_CMN_DW14(ch)`. The DSI path
does not use the DPLL (section 12.22).

### 12.3 Mode-set sequence: Ironlake, Sandy Bridge, Ivy Bridge

Outputs on the PCH (VGA, LVDS, HDMI/SDVO, PCH DP) go through FDI; CPU eDP on port A does not.

Enable:

1. CPU transcoder: M/N (FDI M/N for PCH outputs, DP M/N for CPU eDP), timings, `PIPESRC`, `TRANSCONF` (bpc field 6/8/10/12 bpc;
   dithering; interlace `TRANSCONF_INTERLACE_IF_ID_ILK` (3) or progressive (0); `TRANSCONF_COLOR_RANGE_SELECT` for limited range
   except on SDVO; output colour space YUV709 when outputting YCbCr; gamma mode; `TRANSCONF_MSA_TIMING_DELAY`).
2. Encoder pre-enable (CPU eDP: program `DP_A` and turn on the eDP PLL, section 12.6).
3. PCH outputs: enable the FDI PLLs (section 12.10).
4. Panel fitter, palette, watermarks.
5. Set `TRANSCONF_ENABLE`.
6. PCH outputs (section 12.10): FDI link training; CPT: `PCH_DPLL_SEL` |= `TRANS_DPLL_ENABLE(pipe)` and select PLL A or B
   (`TRANS_DPLLB_SEL(pipe)`); enable the PCH PLL (section 12.5); PCH M/N for DP; copy the CPU timing registers to the PCH
   transcoder; switch FDI to normal pixels; CPT DP: `TRANS_DP_CTL(pipe)`; enable the PCH transcoder.
7. Enable vblank interrupts and planes; encoder enable.
8. CPT: wait until `PIPEDSL` moves. With a PCH output, wait two vblanks before re-enabling FIFO underrun reporting.

Disable (reverse): encoder disable; planes and vblank off; CPU transcoder off (wait for the state bit); panel fitter off
(`PF_CTL` = `PF_WIN_POS` = `PF_WIN_SZ` = 0); PCH outputs: FDI off (section 12.10); encoder post-disable (ports off); PCH outputs:
PCH transcoder off, CPT `TRANS_DP_CTL` = port none, `PCH_DPLL_SEL` bits for the pipe cleared, FDI PLLs off, PCH PLL off.

FIFO underruns are expected while pipes and the FDI link change state; mask the CPU and PCH underrun interrupts for the duration
and unmask them at the end of the sequence.

### 12.4 Mode-set sequence: Haswell, Broadwell

1. Encoder pre-PLL-enable (none for these ports); enable the port PLL (WRPLL or SPLL, section 12.9; LCPLL taps are always on).
2. Encoder pre-enable: for DDI ports the whole port bring-up of section 12.8 (port clock select, buffer translations, link training
   for DP); for CRT the FDI training of section 12.10.
3. `PIPESRC`; Broadwell `PIPE_MISC` (bpc, dithering).
4. CPU transcoder: M/N, timings, `TRANS_MULT` = pixel multiplier - 1 (not for the eDP transcoder), frame-start delay in
   `CHICKEN_TRANS` (`HSW_FRAME_START_DELAY` = delay - 1), `TRANSCONF` (interlace field bits 22:21, YUV colour space bit 11,
   gamma mode).
5. Panel fitter, palette, `WM_LINETIME(pipe)` = line time in 1/8 microsecond units (bits 8:0) and the IPS line time (bits 24:16,
   computed with the CDCLK in place of the pixel clock), watermarks.
6. Encoder enable: `TRANS_DDI_FUNC_CTL` and `TRANSCONF_ENABLE` (section 12.8), then the port, PCH transcoder for CRT, backlight.
7. Haswell only: when the panel fitter of pipe A drives the eDP transcoder with another pipe active ("workaround pipe"), wait two
   vblanks on that other pipe.

Disable: encoder disable (backlight off, port into idle, `TRANSCONF` off, DDI function off, panel fitter off, port off, section
12.8); port PLL off.

### 12.5 Display PLLs: Gen2 to Ivy Bridge and Valleyview/Cherryview

#### Divider formulas

| Platform | M | P | VCO | Dot clock |
|---|---|---|---|---|
| Gen2, Gen3 (except Pineview), Gen4, Ironlake to Ivy Bridge PCH PLLs | `5 * (m1 + 2) + (m2 + 2)` | `p1 * p2` | `round(ref * M / (n + 2))` | `round(VCO / P)` |
| Pineview | `m2 + 2` (one divider) | `p1 * p2` | `round(ref * M / n)` | `round(VCO / P)` |
| Valleyview | `m1 * m2` | `p1 * p2 * 5` | `round(ref * M / n)` | `round(VCO / P)` |
| Cherryview | `m1 * m2`, m2 is 22-bit binary fixed point (value << 22) | `p1 * p2 * 5` | `round(ref * M / (n << 22))` | `round(VCO / P)` |

All frequencies in kHz. The "dot clock" is the port clock: for SDVO/HDMI it includes the pixel multiplier, for DP it is the link
rate (162000 or 270000), and on Valleyview/Cherryview it is five times the symbol clock (the `* 5` term).

Reference clocks: 48 MHz Gen2, 96 MHz Gen3/Gen4, 120 MHz PCH PLLs, 100 MHz Valleyview/Cherryview, or the LVDS SSC frequency from
the VBT when the LVDS uses SSC; the SDVO TV clock input when an SDVO TV encoder drives the clock.

#### Limits

Ranges are inclusive (min, max). `p2`: when the target is below `dot limit` use `p2 slow`, otherwise `p2 fast`; for LVDS use
`p2 fast` for dual-link and `p2 slow` for single-link instead.

| Table | dot | VCO | n | m | m1 | m2 | p | p1 | dot limit | p2 slow | p2 fast |
|---|---|---|---|---|---|---|---|---|---|---|---|
| i8xx DAC | 25000-350000 | 908000-1512000 | 2-16 | 96-140 | 18-26 | 6-16 | 4-128 | 2-33 | 165000 | 4 | 2 |
| i8xx DVO | 25000-350000 | 908000-1512000 | 2-16 | 96-140 | 18-26 | 6-16 | 4-128 | 2-33 | 165000 | 4 | 4 |
| i8xx LVDS | 25000-350000 | 908000-1512000 | 2-16 | 96-140 | 18-26 | 6-16 | 4-128 | 1-6 | 165000 | 14 | 7 |
| i9xx SDVO/DAC | 20000-400000 | 1400000-2800000 | 1-6 | 70-120 | 8-18 | 3-7 | 5-80 | 1-8 | 200000 | 10 | 5 |
| i9xx LVDS | 20000-400000 | 1400000-2800000 | 1-6 | 70-120 | 8-18 | 3-7 | 7-98 | 1-8 | 112000 | 14 | 7 |
| G4x SDVO | 25000-270000 | 1750000-3500000 | 1-4 | 104-138 | 17-23 | 5-11 | 10-30 | 1-3 | 270000 | 10 | 10 |
| G4x HDMI/DAC | 22000-400000 | 1750000-3500000 | 1-4 | 104-138 | 16-23 | 5-11 | 5-80 | 1-8 | 165000 | 10 | 5 |
| G4x LVDS single | 20000-115000 | 1750000-3500000 | 1-3 | 104-138 | 17-23 | 5-11 | 28-112 | 2-8 | 0 | 14 | 14 |
| G4x LVDS dual | 80000-224000 | 1750000-3500000 | 1-3 | 104-138 | 17-23 | 5-11 | 14-42 | 2-6 | 0 | 7 | 7 |
| Pineview SDVO/DAC | 20000-400000 | 1700000-3500000 | 3-6 | 2-256 | 0-0 | 0-254 | 5-80 | 1-8 | 200000 | 10 | 5 |
| Pineview LVDS | 20000-400000 | 1700000-3500000 | 3-6 | 2-256 | 0-0 | 0-254 | 7-112 | 1-8 | 112000 | 14 | 14 |
| ILK DAC/HDMI/SDVO | 25000-350000 | 1760000-3510000 | 1-5 | 79-127 | 12-22 | 5-9 | 5-80 | 1-8 | 225000 | 10 | 5 |
| ILK LVDS single | 25000-350000 | 1760000-3510000 | 1-3 | 79-118 | 12-22 | 5-9 | 28-112 | 2-8 | 225000 | 14 | 14 |
| ILK LVDS dual | 25000-350000 | 1760000-3510000 | 1-3 | 79-127 | 12-22 | 5-9 | 14-56 | 2-8 | 225000 | 7 | 7 |
| ILK LVDS single, 100 MHz ref | 25000-350000 | 1760000-3510000 | 1-2 | 79-126 | 12-22 | 5-9 | 28-112 | 2-8 | 225000 | 14 | 14 |
| ILK LVDS dual, 100 MHz ref | 25000-350000 | 1760000-3510000 | 1-3 | 79-126 | 12-22 | 5-9 | 14-42 | 2-6 | 225000 | 7 | 7 |

Valleyview: dot 25000-270000, VCO 4000000-6000000, n 1-7, m1 2-3, m2 11-156, p1 2-3, p2 from 20 down to 2.
Cherryview: dot 25000-540000, VCO 4800000-6480000, n 1, m1 2, m2 (24 << 22) to (175 << 22), p1 2-4, p2 from 14 down to 1.

Table selection: Gen2 LVDS / DVO / other; Gen3 and i965 LVDS / other; G4x LVDS (single or dual) / HDMI or analog / SDVO, and the
i9xx SDVO table for any other output; Pineview LVDS / other; Ironlake to Ivy Bridge LVDS (single or dual, 100 MHz SSC reference or
not) / other. "Dual link" LVDS is decided in section 12.14.

A candidate is valid when n, p1, m1, m2 are in range; `m1 > m2` (except Pineview, Valleyview, Cherryview); p and m are in range
(except Valleyview, Cherryview); and VCO and dot clock are in range.

#### Search algorithms

- Gen2, Gen3, i965 (`i9xx` search): fix p2. For m1 ascending, m2 ascending while `m2 < m1`, n ascending, p1 ascending: compute the
  clock; skip invalid candidates; keep the candidate with the smallest `|dot - target|` (strictly smaller replaces). Fail if no
  candidate was better than an error equal to the target.
- Pineview: the same loops without the `m2 < m1` stop, using the Pineview formula.
- G4x and Ironlake to Ivy Bridge (`g4x` search): fix p2. Allowed error starts at `(target >> 8) + (target >> 9)` (about 0.59%).
  For n ascending up to `max_n`, m1 descending, m2 descending, p1 descending: compute; skip invalid; if `|dot - target|` < allowed
  error, take it, set allowed error to this error and `max_n` to this n (so smaller n is preferred). Fail if nothing was found.
- Valleyview: `max_n = min(7, ref / 19200)`. For n ascending to `max_n`, p1 descending, p2 descending (step 2 while p2 > 10,
  then 1): `P = p1 * p2 * 5`; for m1 ascending: `m2 = round(target * P * n / (ref * m1))`; compute; skip invalid; error in ppm =
  `1000000 * |target - dot| / target`. Take the candidate if (error < 100 ppm and its P is larger than the best P) or (error + 10
  < best error). Start with best error 1000000.
- Cherryview: n = 1, m1 = 2. For p1 descending, p2 descending as above: `P = p1 * p2 * 5`;
  `m2 = round((target * P * n) << 22 / (ref * m1))`; compute; skip invalid; take the candidate whenever its P is larger than the
  best P found so far.
- DisplayPort uses fixed dividers instead of a search:

| Platform | 162000 | 270000 |
|---|---|---|
| G4x | n 2, m1 23, m2 8, p1 2, p2 10 | n 1, m1 14, m2 2, p1 1, p2 10 |
| PCH (Ironlake to Ivy Bridge) | n 1, m1 12, m2 9, p1 2, p2 10 | n 2, m1 14, m2 8, p1 1, p2 10 |
| Valleyview | n 5, m1 3, m2 81, p1 3, p2 2 | n 1, m1 2, m2 27, p1 2, p2 2 |
| Cherryview | n 1, m1 2, m2 `0x819999A` (32.4), p1 4, p2 2 | n 1, m1 2, m2 `0x6C00000` (27.0), p1 4, p2 1 |

#### Register encoding (`FP0`/`FP1`, `DPLL`, `DPLL_MD`)

`FPx` = `n << 16 | m1 << 8 | m2`. Pineview: `FPx` = `(1 << n) << 16 | m2` (n is a one-hot ring counter). Ironlake to Ivy Bridge:
also set `FP_CB_TUNE` (bits 23:22 = 3) when `M < factor * n`, where factor is 25 for LVDS with a 100 MHz SSC reference or for
dual-link LVDS on IBX, 20 for an SDVO TV clock, otherwise 21. `FP1` holds the reduced-refresh dividers (or the same as `FP0`).

`DPLL` (Gen3 to Ivy Bridge, `i9xx` layout):

| Bits | Value |
|---|---|
| 31 `DPLL_VCO_ENABLE` | 1 |
| 30 `DPLL_SDVO_HIGH_SPEED` | for SDVO, HDMI and DP (and on 3-pipe Ivy Bridge also for VGA, so that VGA and HDMI can share a PLL) |
| 28 `DPLL_VGA_MODE_DIS` | 1 (not on Ironlake to Ivy Bridge) |
| 27:26 mode | `DPLLB_MODE_DAC_SERIAL` (1) or `DPLLB_MODE_LVDS` (2) |
| 25:24 p2 | DAC/serial: 0 = divide by 10, 1 = divide by 5. LVDS: 0 = divide by 14, 1 = divide by 7 |
| 23:16 p1 | one-hot: bit `16 + p1 - 1` (Pineview: bits 23:15, bit `15 + p1 - 1`) |
| 15:13 reference | 0 = `PLL_REF_INPUT_DREFCLK`, 2 = `PLL_REF_INPUT_TVCLKINBC` (SDVO TV clock), 3 = `PLLB_REF_INPUT_SPREADSPECTRUMIN` (LVDS SSC) |
| 12:9 | Gen4 and G4x: `PLL_LOAD_PULSE_PHASE` = 6. Ironlake to Ivy Bridge: pixel multiplier - 1 (`PLL_REF_SDVO_HDMI_MULTIPLIER`) |
| 7:0 | G4x and Ironlake to Ivy Bridge: p1 of the reduced clock, one-hot (`DPLL_FPA1_P1_POST_DIV`). i945G/GM, G33, Pineview: bits 7:4 pixel multiplier - 1 (`SDVO_MULTIPLIER_SHIFT_HIRES`) |
| 8 `DISPLAY_RATE_SELECT_FPA1` | selects `FP1` (reduced clock) when set |

`DPLL` (Gen2, `i8xx` layout): `DPLL_VCO_ENABLE | DPLL_VGA_MODE_DIS`; LVDS: p1 one-hot at bit `16 + p1 - 1`; other outputs:
`PLL_P1_DIVIDE_BY_TWO` (bit 21) if p1 = 2, else `(p1 - 2) << 16`, and `PLL_P2_DIVIDE_BY_4` (bit 23) if p2 = 4; `DPLL_DVO_2X_MODE`
(bit 30) on i830 and for DVO outputs; reference as above.

`DPLL_MD` (Gen4+): bits 13:8 pixel multiplier - 1 (`DPLL_MD_UDI_MULTIPLIER`).

Valleyview `DPLL`: `DPLL_INTEGRATED_REF_CLK_VLV` (13) | `DPLL_REF_CLK_ENABLE_VLV` (29) | `DPLL_VGA_MODE_DIS` (28), plus
`DPLL_INTEGRATED_CRI_CLK_VLV` (14) for pipes B/C, plus `DPLL_VCO_ENABLE` (31) | `DPLL_EXT_BUFFER_ENABLE_VLV` (30) unless the pipe
drives DSI. Cherryview: `DPLL_SSC_REF_CLK_CHV` (13) in place of bit 13's integrated reference, no external buffer bit. Lock is
`DPLL_LOCK_VLV` (bit 15). The dividers themselves go into the DPIO PHY (below).

#### Enable and disable

Gen2 to Gen4 (`DPLL(pipe)`, `FP0/1(pipe)`; the transcoder must be off and, on mobile parts and Pineview (not i830), the panel
power sequencer must be unlocked):

1. Write `FP0`, `FP1`.
2. Write `DPLL` with `DPLL_VGA_MODE_DIS` clear, then write it again with the final value (the p1/p2 change only takes effect when
   passing through VGA mode).
3. Posting read, wait 150 microseconds.
4. Gen4+: write `DPLL_MD`. Gen2/3: write `DPLL` again (the pixel multiplier is only taken once the clock is stable).
5. Three times: write `DPLL`, posting read, wait 150 microseconds.

Disable: `DPLL` = `DPLL_VGA_MODE_DIS` (never on i830).

PCH PLLs (IBX/CPT, `PCH_DPLL(n)` `0xC6014 + 4n`, `PCH_FP0(n)` `0xC6040 + 8n`, `PCH_FP1(n)` `0xC6044 + 8n`). The PCH reference
clock must be running (section 7.4). IBX ties PLL A to transcoder A and PLL B to transcoder B; CPT lets any transcoder use either
PLL through `PCH_DPLL_SEL` (`TRANS_DPLL_ENABLE(pipe)` = bit `4 * pipe + 3`, `TRANS_DPLLB_SEL(pipe)` = bit `4 * pipe`), and two
transcoders may share one PLL when the values are identical.

1. Write `PCH_FP0`, `PCH_FP1`, `PCH_DPLL`; posting read; wait 150 microseconds.
2. Write `PCH_DPLL` again (the pixel multiplier latches now); posting read; wait 200 microseconds.

Disable: `PCH_DPLL` = 0, posting read, wait 200 microseconds.

Valleyview (sideband, section 6.2; registers in [DisplayLegacy.Sideband.md](DisplayLegacy.Sideband.md); `ch` = 0 for pipe A,
1 for pipe B):

1. Write `DPLL` with `DPLL_VCO_ENABLE` and `DPLL_EXT_BUFFER_ENABLE_VLV` cleared (reference clocks on).
2. Pipe B only, op-amp recalibration: `VLV_PLL_DW17(ch)` bits 7:0 = `0x30`; `VLV_REF_DW11` bits 31:24 = `0x8C`; `VLV_PLL_DW17(ch)`
   bits 7:0 = 0; `VLV_REF_DW11` bits 31:24 = `0xB0`.
3. `VLV_PCS_DW17_BCAST` = `0x0100000F`. `VLV_PLL_DW16(ch)` bits 31:24 = 0. `VLV_CMN_DW0` = `0x610`.
4. `VLV_PLL_DW3(ch)` = `DPIO_M1_DIV(m1) | DPIO_M2_DIV(m2) | DPIO_P1_DIV(p1) | DPIO_P2_DIV(p2) | DPIO_N_DIV(n) | DPIO_K_DIV(1) |
   DPIO_S1_DIV(DPIO_S1_DIV_HDMIDP)`; write it again with `DPIO_ENABLE_CALIBRATION` added.
5. `VLV_PLL_DW18(ch)` = `0x009F0003` for 162000 (DP), VGA and HDMI; `0x00D0000F` otherwise.
6. `VLV_PLL_DW5(ch)`: DP: `0x0DF40000` on pipe A, `0x0DF70000` on pipe B. HDMI/VGA: `0x0DF70000` on pipe A, `0x0DF40000` on pipe B.
7. `VLV_PLL_DW7(ch)` = (old value & `0x0000FF00`) | `0x01C00000`, plus `0x01000000` for DP.
8. `VLV_PLL_DW19(ch)` = `0x87871000`.
9. Write the final `DPLL`; posting read; wait 150 microseconds; wait up to 1 ms for `DPLL_LOCK_VLV`.
10. Write `DPLL_MD` (pixel multiplier).

Cherryview (`ch` = channel of the PHY; pipe A and B use PHY0 channels 0 and 1, pipe C PHY1 channel 0):

1. Write `DPLL` without `DPLL_VCO_ENABLE`.
2. `CHV_CMN_DW13(ch)` = `DPIO_CHV_S1_DIV(5) | DPIO_CHV_P1_DIV(p1) | DPIO_CHV_P2_DIV(p2) | DPIO_CHV_K_DIV(1)`.
3. `CHV_PLL_DW0(ch)` = `DPIO_CHV_M2_DIV(m2 >> 22)`; `CHV_PLL_DW1(ch)` = `DPIO_CHV_M1_DIV(DPIO_CHV_M1_DIV_BY_2) | DPIO_CHV_N_DIV(1)`;
   `CHV_PLL_DW2(ch)` = `DPIO_CHV_M2_FRAC_DIV(m2 & 0x3FFFFF)`.
4. `CHV_PLL_DW3(ch)`: feed-forward gain = 2; `DPIO_CHV_FRAC_DIV_EN` if the fraction is non-zero.
5. `CHV_PLL_DW9(ch)`: lock threshold = 5; `DPIO_CHV_INT_LOCK_THRESHOLD_SEL_COARSE` if the fraction is zero.
6. Loop filter `CHV_PLL_DW6(ch)` and `CHV_PLL_DW8(ch)` TDC target count by VCO:

| VCO (kHz) | `PROP_COEFF` | `INT_COEFF` | `GAIN_CTRL` | TDC target |
|---|---|---|---|---|
| = 5400000 | 3 | 8 | 1 | 9 |
| <= 6200000 | 5 | 0xB | 3 | 9 |
| <= 6480000 | 4 | 9 | 3 | 8 |
| above (not supported) | 4 | 9 | 3 | 0 |

7. `CHV_CMN_DW14(ch)` \|= `DPIO_AFC_RECAL`.
8. `CHV_CMN_DW14(ch)` \|= `DPIO_DCLKP_EN` (10-bit clock to the display); wait at least 100 ns (1 microsecond).
9. Write the final `DPLL`; wait up to 1 ms for `DPLL_LOCK_VLV`.
10. `DPLL_MD`: pipe A directly. Pipes B and C share `DPLL_MD(PIPE_B)`: write `CBR4_VLV` = `CBR_DPLLBMD_PIPE(pipe)` (bit
    `7 + 11 * pipe`), write `DPLL_MD(PIPE_B)`, write `CBR4_VLV` = 0. Remember the value: it cannot be read back for pipe C.

The CPU eDP PLL of Ironlake to Ivy Bridge (port A) is described in section 12.6.

### 12.6 DisplayPort ports on G4x, PCH platforms, Valleyview and Cherryview

Port registers: `DP_B/C/D` (G4x `0x64100`, `0x64200`, `0x64300`), `PCH_DP_B/C/D` (`0xE4100`, `0xE4200`, `0xE4300`), CPU eDP `DP_A`
(`0x64000`, Ironlake to Ivy Bridge), Valleyview/Cherryview `0x1E4100`, `0x1E4200` and (Cherryview) `0x1E4300`.

| Bits | Field | Values |
|---|---|---|
| 31 | `DP_PORT_EN` | |
| 30 | pipe select (G4x, IBX, Valleyview, Sandy Bridge port A) | 0 = A, 1 = B |
| 30:29 | pipe select, Ivy Bridge port A (`DP_PIPE_SEL_IVB`) | pipe number |
| 17:16 | pipe select, Cherryview (`DP_PIPE_SEL_CHV`) | pipe number |
| 29:28 | link training pattern (G4x, IBX, Valleyview/Cherryview, Sandy Bridge port A) | 0 pattern 1, 1 pattern 2, 2 idle, 3 off (normal) |
| 10:8 | link training pattern, CPT ports B to D and Ivy Bridge port A (`_CPT`) | 0 pattern 1, 1 pattern 2, 2 idle, 3 off |
| 27:25 | voltage swing (G4x layout) | 0 = 0.4 V, 1 = 0.6 V, 2 = 0.8 V, 3 = 1.2 V |
| 24:22 | pre-emphasis (G4x layout) | 0 = 0 dB, 1 = 3.5 dB, 2 = 6 dB, 3 = 9.5 dB |
| 27:22 | combined swing/pre-emphasis code, Sandy Bridge and Ivy Bridge port A | tables below |
| 21:19 | `DP_PORT_WIDTH` | lanes - 1 |
| 18 | `DP_ENHANCED_FRAMING` (not on CPT ports B to D: in `TRANS_DP_CTL`) | |
| 17:16 | `EDP_PLL_FREQ` (port A, Ironlake to Ivy Bridge) | 0 = 270 MHz, 1 = 162 MHz |
| 15 | `DP_PORT_REVERSAL` | |
| 14 | `EDP_PLL_ENABLE` (port A) | |
| 12 | scrambling disable (7 on Ironlake port A) | |
| 8 | `DP_COLOR_RANGE_16_235` (G4x, Valleyview, Cherryview) | |
| 6 | `DP_AUDIO_OUTPUT_ENABLE` | |
| 4, 3 | `DP_SYNC_VS_HIGH`, `DP_SYNC_HS_HIGH` (not CPT ports B to D) | |
| 2 | `DP_DETECTED` (read-only strap; preserve when writing) | |

CPT ports B to D take enhanced framing, sync polarity and the port select from the PCH transcoder: `TRANS_DP_CTL(pipe)`
(`0xE0300 + 0x1000 * pipe`): `TRANS_DP_OUTPUT_ENABLE` (31), port select (30:29: B 0, C 1, D 2, none 3), `TRANS_DP_AUDIO_ONLY` (26),
`TRANS_DP_ENH_FRAMING` (18), bpc (10:9, same encoding as `TRANSCONF` bits 7:5 shifted), `TRANS_DP_VSYNC_ACTIVE_HIGH` (4),
`TRANS_DP_HSYNC_ACTIVE_HIGH` (3).

Sandy Bridge port A codes (`EDP_LINK_TRAIN_*_SNB_B`, field 27:22):

| Requested vswing / pre-emphasis level | Code |
|---|---|
| 0/0, 1/0 | `0x00` (400-600 mV, 0 dB) |
| 0/1 | `0x01` (400 mV, 3.5 dB) |
| 0/2, 1/2 | `0x3A` (400-600 mV, 6 dB) |
| 1/1, 2/1 | `0x39` (600-800 mV, 3.5 dB) |
| 2/0, 3/0 | `0x38` (800-1200 mV, 0 dB) |
| anything else | `0x00` |

Ivy Bridge port A codes (`EDP_LINK_TRAIN_*_IVB`, field 27:22):

| Level | 0/0 | 0/1 | 0/2 | 1/0 | 1/1 | 1/2 | 2/0 | 2/1 | other |
|---|---|---|---|---|---|---|---|---|---|
| Code | `0x24` | `0x2A` | `0x2F` | `0x30` | `0x36` | `0x2F` | `0x38` | `0x3E` | `0x00` (500 mV, 0 dB) |

Maximum levels requested from the sink: voltage swing 3 and pre-emphasis 3 on PCH ports B to D, Valleyview and Cherryview; 2 and 2
on G4x and on CPU port A. Valid combinations always satisfy swing + pre-emphasis <= 3. Valleyview/Cherryview program the levels
into the DPIO PHY (section 12.21); the port register fields are left at 0.

Port value prepared before enabling: keep `DP_DETECTED`; voltage 0 and pre-emphasis 0; port width; then for Ivy Bridge port A:
sync polarities, `DP_LINK_TRAIN_OFF_CPT`, enhanced framing, `DP_PIPE_SEL_IVB`; for CPT ports B to D: `DP_LINK_TRAIN_OFF_CPT` only
(enhanced framing goes into `TRANS_DP_CTL`); otherwise: G4x limited range bit, sync polarities, `DP_LINK_TRAIN_OFF`, enhanced framing
and the pipe select (`DP_PIPE_SEL_CHV` on Cherryview).

CPU eDP PLL (port A, Ironlake to Ivy Bridge; the pipe and the port must be off):

1. Set `EDP_PLL_FREQ` for 162 or 270 MHz, write `DP_A`, posting read, wait 500 microseconds.
2. Ironlake: wait for a vblank on the other pipe (`pipe ^ 1`), a hardware workaround.
3. Set `EDP_PLL_ENABLE`, write, posting read, wait 200 microseconds.

Off: clear `EDP_PLL_ENABLE`, write, posting read, wait 200 microseconds.

Enable (encoder enable step, after the transcoder runs; on Valleyview/Cherryview the panel power sequencer is first bound to the
port, section 12.16):

1. Set the pattern field to pattern 1 and write the register without `DP_PORT_EN`, then set `DP_PORT_EN` and write it again
   (Valleyview/Cherryview need the two writes or training fails after a power sequencer change), posting read.
2. eDP: VDD on, panel power on (section 12.16), VDD off.
3. Valleyview/Cherryview: wait for the lanes to report ready (section 12.21).
4. DPCD `SET_POWER` (`0x600`) = 1 (D0), then link training (section 12.7) and switch to the normal pattern.
5. Backlight on (eDP).

Disable: backlight off, VDD on, `SET_POWER` = 2 (D3), panel off; then (post-disable) clear `DP_PORT_EN`, write, posting read. On IBX
when the port was on pipe B (and is not port A), re-enable it on pipe A with pattern 1 and disable it again, then wait for a vblank on
pipe A: otherwise the matching HDMI port cannot be enabled on transcoder A. Wait the panel power-down delay. Port A: eDP PLL off.
Cherryview: assert the data lane soft reset.

### 12.7 DisplayPort link: M/N, AUX channel and link training

#### Transfer unit and M/N

DP and FDI pack pixels into transfer units of 64 symbols. Registers (CPU transcoder `PIPE_DATA_M1`/`N1`/`LINK_M1`/`N1` at
`0x60030`..`0x6003C` + transcoder offset, `_M2`/`_N2` for the reduced refresh rate; G4x `PIPE_DATA_M_G4X(pipe)` at `0x70050`/`0x71050`
and so on; PCH transcoders `PCH_TRANS_DATA_M1(pipe)` at `0xE0030 + 0x1000 * pipe`): `TU_SIZE` in bits 30:25 of the data M register
(value 63 for 64 symbols), M and N in bits 23:0.

- Data M/N = `ceil(pixel_clock * bpp / 8)` : `link_symbol_clock * lanes` (both in kByte/s), with N fixed at `0x8000000` and
  `M = floor(data_rate * 0x8000000 / (link_symbol_clock * lanes))` (64-bit intermediate).
- Link M/N = `pixel_clock` : `link_symbol_clock`, with N fixed at `0x80000` and `M = floor(pixel_clock * 0x80000 / link_symbol_clock)`.
- Then shift M and N right together while either is larger than `0xFFFFFF`. TU size is always 64.
- The link symbol clock is the port clock in kHz (162000 or 270000, 540000 on HSW/BDW) for DP and the FDI link frequency for FDI.
- No spread-spectrum or other overhead is added to the data rate for single-stream DP or FDI M/N (the reference adds the 0.6% SSC margin,
  6000 ppm, only when computing MST stream payloads). For the eDP reduced refresh rate (`_M2/_N2`) the same
  formulas use the down-clocked mode's pixel clock.

#### AUX channel

Registers: control at `DP_AUX_CH_CTL(ch)`, five data registers following it (bytes packed big-endian: byte 0 of the message in bits
31:24 of data register 1). Channel addresses: G4x B/C/D at `0x64110`/`0x64210`/`0x64310`; CPU channel A (Ironlake and later) at
`0x64010`; PCH channels B/C/D at `0xE4110`, `0xE4210`, `0xE4310` (`0xE4010 + 0x100 * ch`);
Haswell/Broadwell all channels on the CPU (`0x64010 + 0x100 * ch`); Valleyview/Cherryview `0x184110 + 0x100 * (ch - 1)`.

| Bits | Field |
|---|---|
| 31 | `SEND_BUSY`: write 1 to start; hardware clears it at the end |
| 30 | `DONE` (write 1 to clear) |
| 29 | `INTERRUPT` (raise an interrupt on completion) |
| 28 | `TIME_OUT_ERROR` (write 1 to clear) |
| 27:26 | timeout: 0 = 400 us, 1 = 600 us, 2 = 800 us, 3 = maximum, 1.6 ms on G4x to Broadwell according to a note in the reference driver |
| 25 | `RECEIVE_ERROR` (write 1 to clear) |
| 24:20 | message size in bytes (1 to 20); on completion, the received size |
| 19:16 | precharge time in 2 us units |
| 10:0 | bit clock divider: the AUX bit clock is 2 MHz = input clock / divider |

Divider: G4x, Valleyview, Cherryview: `round(rawclk_kHz / 2000)`. Ironlake to Broadwell: channel A `round(cdclk_kHz / 2000)`, other
channels `round(rawclk_kHz / 2000)`; on Haswell with LPT-H, channels other than A use 63 first and 72 on the retry pass (the PCH
clock is 125 MHz there). Precharge 3 (6 us, `(32 - 10 - 16) / 2`). Timeout 600 us on Broadwell, 400 us otherwise.

Transaction:

1. Wait for `SEND_BUSY` clear: three reads 1 ms apart.
2. For each divider, up to 5 attempts: write the data registers; write the control register =
   `SEND_BUSY | DONE | TIME_OUT_ERROR | RECEIVE_ERROR | timeout | size << 20 | precharge << 16 | divider` (plus `INTERRUPT` when
   waiting for the interrupt); wait up to 10 ms for `SEND_BUSY` to clear; write back the status with `DONE | TIME_OUT_ERROR |
   RECEIVE_ERROR` to clear them. A timeout: try again. A receive error: wait 400 to 500 us and try again. `DONE`: finished.
3. After success read the size from bits 24:20 and the data registers. The first received byte is the AUX reply code (native ACK,
   NACK, DEFER; I2C-over-AUX ACK, NACK, DEFER) as defined by the DisplayPort specification; DEFER replies are retried by the caller.

On eDP the panel needs VDD for AUX: force VDD on first (section 12.16).

#### Link training (8b/10b)

1. Read the sink capabilities (DPCD `0x000`..`0x00F`), pick link rate and lane count, write `DOWNSPREAD_CTRL` (`0x107`) and
   `MAIN_LINK_CHANNEL_CODING_SET` (`0x108` = 1) as two bytes, then `LINK_BW_SET` (`0x100`: 0x06 for 1.62 Gbit/s, 0x0A for 2.7, 0x14
   for 5.4) and `LANE_COUNT_SET` (`0x101` = lanes | `0x80` for enhanced framing) as two bytes. eDP 1.4 sinks with a rate table use
   `LANE_COUNT_SET` and `LINK_RATE_SET` (`0x115`) instead.
2. DDI platforms: write `DP_TP_CTL` = `ENABLE | PAT1 | SST mode | enhanced framing` and enable the buffer (section 12.8).
3. Clock recovery: set all lane drive settings to level 0/0 and program them, set the source to pattern 1, and write DPCD
   `TRAINING_PATTERN_SET` (`0x102`) = `0x21` (pattern 1, scrambling disabled) followed by one `TRAINING_LANEx_SET` byte per lane.
   Loop up to 10 times (DPCD revision 1.4 or later) or 80 times (older sinks): wait the clock recovery interval (100 us, or the
   `TRAINING_AUX_RD_INTERVAL` value for DPCD 1.4+); read `LANE0_1_STATUS`..`ADJUST_REQUEST_LANE2_3` (`0x202`..`0x207`); if every
   used lane reports `CR_DONE`, continue with step 4. Otherwise take the highest requested swing and pre-emphasis over the lanes,
   limit pre-emphasis to the source maximum (setting `MAX_PRE_EMPHASIS_REACHED`, bit 5), limit swing to `3 - pre-emphasis` and to
   the source maximum (setting `MAX_SWING_REACHED`, bit 2), program the source and write `TRAINING_LANEx_SET` (`0x103`..). Give up
   when the same request has been seen five times in a row or after the maximum swing was programmed.
4. Channel equalisation: pattern 2 (pattern 3 for 5.4 Gbit/s with a sink that supports it; DDI ports only) with scrambling
   disabled; up to 5 iterations of: wait the EQ interval (400 us, or the `TRAINING_AUX_RD_INTERVAL` value), read the status, fail
   if clock recovery was lost, succeed when `CHANNEL_EQ_DONE`, `SYMBOL_LOCKED` and `INTERLANE_ALIGN_DONE` are all set, otherwise
   apply the new adjust requests.
5. Write DPCD `TRAINING_PATTERN_SET` = 0; set the source to the idle pattern (DDI: `DP_TP_CTL` link train field = idle, then wait up
   to 2 ms for `DP_TP_STATUS_IDLE_DONE`, except on port A); once the transcoder runs, set the source to normal pixels.
6. On failure, retry at a lower link rate or lane count.

### 12.8 DDI ports (Haswell, Broadwell)

Ports A to E share one block (`DDI_BUF_CTL(port)` at `0x64000 + 0x100 * port`). Port A is eDP only and has four lanes only when the
VBT/straps give DDI A four lanes (`DDI_A_4_LANES`, then port E is not available); port E drives the FDI link to the PCH for the
analog VGA output.

Registers and fields:

| Register | Field | Value |
|---|---|---|
| `DDI_BUF_CTL` | 31 `DDI_BUF_CTL_ENABLE` | |
| | 27:24 `DDI_BUF_TRANS_SELECT` | buffer translation entry (level, below) |
| | 16 `DDI_BUF_PORT_REVERSAL` | |
| | 7 `DDI_BUF_IS_IDLE` | status |
| | 4 `DDI_A_4_LANES` | port A only |
| | 3:1 port width | lanes - 1 (DP) |
| | 0 `DDI_INIT_DISPLAY_DETECTED` | strap |
| `DDI_BUF_TRANS_LO/HI(port, i)` | `0x64E00 + 0x60 * port + 8 * i` (+4) | entries 0 to 8 for DP/eDP/FDI, entry 9 for HDMI ([DisplayLegacy.Tables.md](DisplayLegacy.Tables.md)) |
| `DP_TP_CTL(port)` (`0x64040 + 0x100 * port`) | 31 enable, 27 MST mode, 18 enhanced framing, 15 `FDI_AUTOTRAIN`, 10:8 pattern (0 pattern 1, 1 pattern 2, 4 pattern 3, 2 idle, 3 normal), 7 scramble disable | |
| `DP_TP_STATUS(port)` (`+4`) | 25 `IDLE_DONE`, 24 `ACT_SENT`, 12 `AUTOTRAIN_DONE` | |
| `PORT_CLK_SEL(port)` (`0x46100 + 4 * port`) | 31:29 | 0 LCPLL 2700, 1 LCPLL 1350, 2 LCPLL 810, 3 SPLL, 4 WRPLL1, 5 WRPLL2, 7 none |
| `TRANS_CLK_SEL(trans)` (`0x46140 + 4 * trans`, transcoders A to C) | 31:29 | 0 disabled, `port + 1` |
| `TRANS_DDI_FUNC_CTL(trans)` (`0x60400`, `0x61400`, `0x62400`, eDP `0x6F400`) | 31 enable; 30:28 port; 26:24 mode (0 HDMI, 1 DVI, 2 DP SST, 3 DP MST, 4 FDI); 22:20 bpc (0 = 8, 1 = 10, 2 = 6, 3 = 12); 17 VS high; 16 HS high; 14:12 eDP input (0 pipe A always-on, 4 pipe A on/off, 5 pipe B, 6 pipe C); 8 `DP_VC_PAYLOAD_ALLOC`; 3:1 port width (lanes - 1, DP and FDI) | |
| `TRANS_MSA_MISC(trans)` (`0x60410` + transcoder offset) | DP MSA MISC0/1 bytes | bit 0 synchronous clock, bits 7:5 bpc (6 bpc 0, 8 bpc 1, 10 bpc 2, 12 bpc 3), bit 3 CEA (limited) range |

DP and eDP level numbering (the index into the buffer translation table and the `DDI_BUF_TRANS_SELECT` value):

| Level | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 |
|---|---|---|---|---|---|---|---|---|---|---|
| vswing / pre-emphasis | 0/0 | 0/1 | 0/2 | 0/3 | 1/0 | 1/1 | 1/2 | 2/0 | 2/1 | 3/0 |

With 9 table entries the source supports at most vswing 2 (level 8) and pre-emphasis 3. HDMI uses one entry, written into slot 9:
the VBT `hdmi_level_shift` value if present, else the table default (Haswell 6, Broadwell 7); `DDI_BUF_TRANS_SELECT` is then left 0
and ignored. Broadwell eDP uses the low-swing eDP table when the VBT selects it, the DP table otherwise.

DP/eDP port enable (encoder pre-enable):

1. Prepare the buffer value: port width, `DDI_BUF_TRANS_SELECT(0)`, lane reversal, `DDI_A_4_LANES`.
2. eDP: panel power on (section 12.16).
3. `PORT_CLK_SEL(port)` = the PLL (LCPLL 810 for 1.62 Gbit/s, 1350 for 2.7, 2700 for 5.4).
4. Write all nine DP/eDP buffer translations for the port.
5. Write `DDI_BUF_CTL` with the level of the first training step.
6. DPCD `SET_POWER` = D0.
7. Link training (section 12.7), which first writes `DP_TP_CTL` = `ENABLE | PAT1 | SST | enhanced framing`, posting read, then
   `DDI_BUF_CTL` with `DDI_BUF_CTL_ENABLE` and waits 518 microseconds (the buffer becomes active). Each new level is written into
   `DDI_BUF_TRANS_SELECT` of `DDI_BUF_CTL`. For ports other than A the source switches to normal pixels at the end of training.
8. `TRANS_CLK_SEL(transcoder)` = port + 1 (not for the eDP transcoder).
9. `TRANS_MSA_MISC`.

Then (encoder enable): `TRANS_DDI_FUNC_CTL` with the enable bit, set `TRANSCONF_ENABLE`; port A switches to normal pixels only now
(a hardware issue requires the pipe to start while the port sends the idle pattern); backlight on; infoframes.

HDMI/DVI port enable: `PORT_CLK_SEL` = WRPLL; `TRANS_CLK_SEL`; infoframes; then in the enable step write the HDMI entry into slot 9,
`DDI_BUF_CTL` = `DDI_BUF_CTL_ENABLE` (with reversal and `DDI_A_4_LANES` if they apply), wait 518 microseconds; `TRANS_DDI_FUNC_CTL`
with mode HDMI or DVI and the enable bit; `TRANSCONF_ENABLE`.

Disable (both): vblank interrupts off; clear `TRANSCONF_ENABLE` and wait for the state bit; clear the enable bit of
`TRANS_DDI_FUNC_CTL` (the reference also clears the port select); panel fitter off; infoframes off; DP: `SET_POWER` = D3;
`TRANS_CLK_SEL` = 0; clear `DDI_BUF_CTL_ENABLE`; clear `DP_TP_CTL` enable (DP); wait up to 10 ms for `DDI_BUF_IS_IDLE`; eDP: VDD on,
panel off; `PORT_CLK_SEL` = none; disable the PLL if no other port uses it.

### 12.9 Haswell/Broadwell PLLs

| PLL | Register | Use |
|---|---|---|
| LCPLL | `LCPLL_CTL` (`0x130040`) | fixed 2.7 GHz; taps at 810, 1350, 2700 MHz give the DP link clocks 162, 270, 540 MHz; also the CDCLK source |
| SPLL | `SPLL_CTL` (`0x46020`) | the FDI link (VGA): 31 enable; 29:28 reference (0 BCLK, 1 muxed SSC, 2 non-SSC on Haswell / PCH SSC on Broadwell, 3 LCPLL); 27:26 frequency (0 810 MHz, 1 1350 MHz, 2 2700 MHz) |
| WRPLL1, WRPLL2 | `WRPLL_CTL(n)` (`0x46040`, `0x46060`) | HDMI/DVI: 31 enable; 29:28 reference (0 BCLK, 1 PCH SSC, 2 muxed SSC on Broadwell / special on Haswell, 3 LCPLL); 23:16 feedback divider N2; 13:8 post divider P; 7:0 reference divider R2 |

`LCPLL_CTL` bits: 31 `LCPLL_PLL_DISABLE`, 30 `LCPLL_PLL_LOCK`, 29:28 reference (0 non-SSC, 2 BCLK, 3 PCH SSC), 27:26 CDCLK frequency
(section 7.5), 25 CD clock disable, 24 root CD clock disable, 23 CD2X disable, 22 `LCPLL_POWER_DOWN_ALLOW`, 21 `LCPLL_CD_SOURCE_FCLK`,
19 `LCPLL_CD_SOURCE_FCLK_DONE`.

SPLL for VGA: `SPLL_CTL` = `SPLL_PLL_ENABLE | SPLL_FREQ_1350MHz | SPLL_REF_MUXED_SSC`, posting read, wait 20 microseconds. FDI then
runs at 2.7 Gbit/s (port clock 270000). Disable: clear the enable bit, posting read.

WRPLL: write `WRPLL_CTL` = `WRPLL_PLL_ENABLE | WRPLL_REF_LCPLL | R2 | N2 << 16 | P << 8`, posting read, wait 20 microseconds.
Disable: clear `WRPLL_PLL_ENABLE`, posting read. After disabling a PLL that used the PCH SSC reference, re-evaluate the LPT CLKOUT_DP
setting (section 7.4). Output: `clock_kHz = (ref_kHz * N2 / 10) / (P * R2) * 2` with the LCPLL reference 2700000 kHz; in other words
the WRPLL runs from a reference `2700 MHz / (R2 / 2)` with VCO `reference * N2 / 2` and divides it by P to produce the 10-bit TMDS
clock.

WRPLL divider search (target in Hz, `freq2k = target / 100`; the special value 540 MHz uses R2 = 2, N2 = 2, P = 1, bypassing the VCO):

- Constants: LC = 2700 (MHz), reference allowed 48 to 400 MHz, VCO allowed 2400 to 4800 MHz, P from 2 to 64 in steps of 2.
- For R2 from `2 * LC / 400 + 1` to `2 * LC / 48`; for N2 from `2400 * R2 / LC + 1` to `4800 * R2 / LC`; for each even P: compare
  the candidate with the best so far using the ppm budget of [DisplayLegacy.Tables.md](DisplayLegacy.Tables.md) table 2:
  - `diff = |freq2k * P * R2 - LC * 2000 * N2|`; the candidate is within budget when `freq2k * budget * P * R2 >= 1000000 * diff`.
  - If no best yet: take it.
  - Both over budget: take the candidate if `best.P * best.R2 * diff < P * R2 * best.diff` (relatively closer).
  - Candidate within budget, best over: take it.
  - Both within budget: take the candidate if `N2 * best.R2^2 > best.N2 * R2^2` (prefers a higher reference times VCO).

LCPLL disable and restore (package C8 and runtime suspend on Haswell/Broadwell; all pipes, ports, PLLs, the panel power, the CPU
and PCH backlight PWMs, the utility pin PWM and interrupts other than hotplug must be off):

1. LPT-LP: clear `PCH_LP_PARTITION_LEVEL_DISABLE` in `SOUTH_DSPCLK_GATE_D`. Disable CLKOUT_DP (section 7.4).
2. Set `LCPLL_CD_SOURCE_FCLK`; wait up to 1 microsecond for `LCPLL_CD_SOURCE_FCLK_DONE`.
3. Set `LCPLL_PLL_DISABLE`; posting read; wait up to 1 ms for `LCPLL_PLL_LOCK` to clear.
4. Set `D_COMP_COMP_DISABLE` (bit 0) in `D_COMP`: Haswell through the pcode mailbox (`GEN6_PCODE_WRITE_D_COMP`, `0x11`; the
   register reads at MCHBAR mirror `0x145F0C`), Broadwell by MMIO `D_COMP_BDW` (`0x138144`). Wait 100 ns, then poll
   `D_COMP_RCOMP_IN_PROGRESS` (bit 9) until clear (up to 1 ms).
5. Set `LCPLL_POWER_DOWN_ALLOW`; posting read.

Restore: if `LCPLL_CTL` shows only `LCPLL_PLL_LOCK` of these four bits, nothing to do. Otherwise clear `LCPLL_POWER_DOWN_ALLOW`;
write `D_COMP` with `D_COMP_COMP_FORCE` (bit 8) set and `D_COMP_COMP_DISABLE` clear; clear `LCPLL_PLL_DISABLE` and wait up to 5 ms for
lock; if `LCPLL_CD_SOURCE_FCLK` is set, clear it and wait up to 1 microsecond for `FCLK_DONE` to clear; re-read the CDCLK; redo the PCH
reference clock (section 7.4) and the clock gating (section 7.2), which do not survive package C8.

### 12.10 FDI link and PCH transcoder

#### FDI configuration

- Link frequency: Ironlake `((FDI_PLL_BIOS_0 & 0xFF) + 2) * 10000` kHz (`FDI_PLL_BIOS_0` at `0x46000`); Sandy Bridge and Ivy Bridge
  270000 kHz; Haswell/Broadwell the port clock (270000).
- Lanes: `ceil(pixel_clock * bpp * 21 / 20 / (link_kHz * 8))` (5% spread-spectrum margin), at most 4. Ivy Bridge has three pipes but
  eight FDI lanes: pipe B may use more than 2 lanes only when pipe C is off, and pipe C may use at most 2 lanes and only if pipe B uses
  2 or fewer; `SOUTH_CHICKEN1` bit `FDI_BC_BIFURCATION_SELECT` (bit 12) must be set whenever pipe C uses FDI or pipe B uses 2 lanes or
  fewer, and changed only while the FDI B and C receivers are off. LPT receives at most 2 lanes at 8 bpc.
- M/N: section 12.7 with the FDI link frequency.

`FDI_TX_CTL(pipe)` (`0x60100 + 0x1000 * pipe`): 31 enable; 29:28 training pattern (0 pattern 1, 1 pattern 2, 2 idle, 3 none = normal);
27:22 voltage/pre-emphasis (Sandy Bridge codes `0x00` 400 mV/0 dB, `0x3A` 400 mV/6 dB, `0x39` 600 mV/3.5 dB, `0x38` 800 mV/0 dB);
21:19 port width (lanes - 1); 18 enhanced framing; 14 `FDI_TX_PLL_ENABLE`; 11 composite sync; 10 auto train; 9:8 Ivy Bridge training
pattern (0 pattern 1, 1 pattern 2, 2 idle, 3 none).

`FDI_RX_CTL(pipe)` (`0xF000C + 0x1000 * pipe`): 31 enable; 27, 26 FS and FE error correction; 21:19 port width; 18:16 bpc (the
`TRANSCONF` bpc field shifted left by 11); 16 LPT receive polarity reverse; 13 `FDI_RX_PLL_ENABLE`; 11 composite sync; 10 auto train;
9:8 CPT training pattern (0 pattern 1, 1 pattern 2, 2 idle, 3 normal); 6 enhanced framing; 4 `FDI_PCDCLK` (PCD clock select).

`FDI_RX_MISC(pipe)` (`0xF0010 + 0x1000 * pipe`): 27:26 and 25:24 lane power-down (`FDI_RX_PWRDN_LANE1/0`), 21:20 TP1 to TP2 time
(`FDI_RX_TP1_TO_TP2_48` = 2), 7:0 FDI delay (`0x90`). `FDI_RX_IIR(pipe)` (`0xF0014 + 0x1000 * pipe`): bit 9 `FDI_RX_SYMBOL_LOCK`,
bit 8 `FDI_RX_BIT_LOCK`, bits 7:0 error bits; write 1 to clear. `FDI_RX_IMR` is the same layout at `+4`. `FDI_RX_TUSIZE1/2` at
`0xF0030`/`0xF0038`. `FDI_RX_CHICKEN(pipe)` (`0xC200C + 4 * pipe`): bit 1 `FDI_RX_PHASE_SYNC_POINTER_OVR`, bit 0
`FDI_RX_PHASE_SYNC_POINTER_EN`.

FDI PLL enable (Ironlake to Ivy Bridge, before the CPU transcoder is enabled):

1. `FDI_RX_CTL`: set port width and bpc, then `FDI_RX_PLL_ENABLE`; posting read; wait 200 microseconds.
2. Set `FDI_PCDCLK`; posting read; wait 200 microseconds.
3. If `FDI_TX_PLL_ENABLE` is clear, set it; posting read; wait 100 microseconds.

FDI PLL disable: clear `FDI_PCDCLK`; clear `FDI_TX_PLL_ENABLE`, wait 100 microseconds; clear `FDI_RX_PLL_ENABLE`, wait 100
microseconds.

#### FDI training

Ironlake:

1. Copy the TU size field of the transcoder data M register into `FDI_RX_TUSIZE1`. Unmask `FDI_RX_SYMBOL_LOCK | FDI_RX_BIT_LOCK` in
   `FDI_RX_IMR`; posting read; wait 150 microseconds.
2. `FDI_TX_CTL`: port width, pattern 1, enable. `FDI_RX_CTL`: pattern 1, enable. Posting read, wait 150 microseconds.
3. `FDI_RX_CHICKEN` = `OVR`, then `OVR | EN` (phase sync pointer).
4. Up to 5 times: read `FDI_RX_IIR`; if `FDI_RX_BIT_LOCK`, write it back to clear and continue.
5. Pattern 2 on both sides; posting read; wait 150 microseconds; up to 5 times: check `FDI_RX_SYMBOL_LOCK`, clear it.

Sandy Bridge (IBX or CPT):

1. As Ironlake steps 1 and 2, with TX voltage code `0x00` and, on CPT, the RX pattern in bits 9:8. `FDI_RX_MISC` =
   `FDI_RX_TP1_TO_TP2_48 | FDI_RX_FDI_DELAY_90`. Wait 150 microseconds.
2. For each of the four codes `0x00`, `0x3A`, `0x39`, `0x38`: write it to `FDI_TX_CTL` 27:22, posting read, wait 500 microseconds;
   up to 5 times read `FDI_RX_IIR` 50 microseconds apart; on `FDI_RX_BIT_LOCK` clear it and stop.
3. Pattern 2 on both sides (Sandy Bridge B stepping: TX code `0x00`), wait 150 microseconds, the same four codes looking for
   `FDI_RX_SYMBOL_LOCK`.

Ivy Bridge (CPT receiver), each level tried twice:

1. Unmask the lock bits; posting read; wait 150 microseconds. Copy the TU size.
2. For `j` from 0 to 7 (code `{0x00, 0x3A, 0x39, 0x38}[j / 2]`):
   1. Disable TX and RX (clear enable and the auto-train bit), set both to pattern 1 and wait 1 to 2 microseconds.
   2. `FDI_TX_CTL` = width | Ivy Bridge pattern 1 (bits 9:8) | code | composite sync | enable; `FDI_RX_MISC` as Sandy Bridge;
      `FDI_RX_CTL` = CPT pattern 1 | composite sync | enable; posting read; wait 1 to 2 microseconds.
   3. Up to 4 times: check `FDI_RX_BIT_LOCK` (or `SYMBOL_LOCK` already set), clear it; on failure continue with the next `j`.
   4. Pattern 2 on both sides; wait 2 to 3 microseconds; up to 4 times check `FDI_RX_SYMBOL_LOCK`; on success stop.

Switch to normal pixels (all): `FDI_TX_CTL` pattern none (Ivy Bridge field) | enhanced framing; `FDI_RX_CTL` pattern normal (CPT
field) or none | enhanced framing; posting read; wait 1 ms. Ivy Bridge: set FS and FE error correction in `FDI_RX_CTL`.

FDI disable (Ironlake to Ivy Bridge): clear TX enable; clear RX enable keeping bpc; posting read; wait 100 microseconds. IBX:
`FDI_RX_CHICKEN` = `OVR`. Set pattern 1 on TX and RX; posting read; wait 100 microseconds.

Haswell/Broadwell FDI (port E to the LPT receiver on transcoder A; auto training):

1. Write the FDI buffer translations for port E. `FDI_RX_MISC(A)` = `PWRDN_LANE1(2) | PWRDN_LANE0(2) | TP1_TO_TP2_48 | DELAY_90`.
2. `FDI_RX_CTL(A)` = `FDI_RX_PLL_ENABLE | FDI_DP_PORT_WIDTH(lanes) | enhanced framing` (plus LPT polarity from the VBT); wait 220
   microseconds; set `FDI_PCDCLK`.
3. `PORT_CLK_SEL(E)` = SPLL.
4. For `i` from 0 to `2 * entries - 1` (each buffer entry twice):
   1. `DP_TP_CTL(E)` = `FDI_AUTOTRAIN | enhanced framing | PAT1 | ENABLE`.
   2. `DDI_BUF_CTL(E)` = `ENABLE | (lanes - 1) << 1 | DDI_BUF_TRANS_SELECT(i / 2)`; posting read; wait 600 microseconds.
   3. `FDI_RX_TUSIZE1(A)` = `TU_SIZE(64)`; set `FDI_RX_ENABLE | FDI_LINK_TRAIN_AUTO` in `FDI_RX_CTL(A)`; posting read; wait 30
      microseconds.
   4. Clear the lane power-down fields of `FDI_RX_MISC(A)`; posting read; wait 5 microseconds.
   5. If `DP_TP_STATUS(E)` has `AUTOTRAIN_DONE`: done.
   6. Otherwise undo: clear `FDI_RX_ENABLE`; clear `DDI_BUF_CTL(E)` enable; clear `DP_TP_CTL(E)` enable; wait for `DDI_BUF_IS_IDLE`;
      set the power-down fields back to 2/2.
5. `DP_TP_CTL(E)` = `FDI_AUTOTRAIN | LINK_TRAIN_NORMAL | enhanced framing | ENABLE`.

Haswell FDI disable: clear `FDI_RX_ENABLE`; clear `DDI_BUF_CTL(E)` enable, wait for idle; `PORT_CLK_SEL(E)` = none; power-down fields
2/2; clear `FDI_PCDCLK`; clear `FDI_RX_PLL_ENABLE`.

#### PCH transcoder

Registers per transcoder (`0xE0000 + 0x1000 * pipe` timing copies, M/N at `0xE0030`.., `PCH_TRANSCONF(pipe)` at `0xF0008 + 0x1000
* pipe`, `TRANS_CHICKEN2(pipe)` at `0xF0064 + 0x1000 * pipe`). `PCH_TRANSCONF`: 31 `TRANS_ENABLE`, 30 `TRANS_STATE_ENABLE`, 28:27
frame start delay, 23:21 interlace (0 progressive, 3 interlaced, 2 legacy vsync), 7:5 bpc (IBX).

Enable (FDI already trained):

1. CPT: `TRANS_CHICKEN2(pipe)` set `TRANS_CHICKEN2_TIMING_OVERRIDE` (workaround) and the frame-start delay field. IBX: frame start delay
   and bpc in `PCH_TRANSCONF` (HDMI always 8 bpc), copied from the CPU `TRANSCONF`.
2. Interlace: interlaced CPU mode → `TRANS_INTERLACED`, except IBX with SDVO → `TRANS_LEGACY_INTERLACED_ILK`; else progressive.
3. Set `TRANS_ENABLE`; wait up to 100 ms for `TRANS_STATE_ENABLE`.

Disable: clear `TRANS_ENABLE`; wait up to 50 ms for `TRANS_STATE_ENABLE` to clear; CPT: clear the timing override.

Lynx Point (one transcoder, fed by transcoder A of the CPU through FDI): program iCLKIP (below) for the pixel clock, copy the timings
into PCH transcoder A, set `TRANS_CHICKEN2(A)` timing override, then `LPT_TRANSCONF` (`0xF0008`) enable with the interlace mode and
wait for the state bit. Disable: clear, wait for the state bit, clear the override.

#### iCLKIP (Lynx Point VGA pixel clock)

The VGA pixel clock is synthesised by the PCH clock unit from a 172.8 GHz virtual root (in kHz: `172800 * 1000`) with a 64-step
phase interpolator:

1. For `auxdiv` = 0 then 1: `divisor = round(172800000 / (clock_kHz << auxdiv))`; `divsel = divisor / 64 - 2`; `phaseinc = divisor % 64`.
   Stop at the first `auxdiv` for which `divsel <= 0x7F`.
2. `PIXCLK_GATE` (`0xC6020`) = 0 (gate the clock); iCLK `SBI_SSCCTL6` (`0x060C`): set `SBI_SSCCTL_DISABLE`.
3. iCLK `SBI_SSCDIVINTPHASE6` (`0x0600`): `DIVSEL` bits 7:1 = divsel, `INCVAL` bits 14:8 = phaseinc, `DIR` bit 15 = 0, `PROPAGATE`
   bit 0 = 1.
4. iCLK `SBI_SSCAUXDIV6` (`0x0610`): bit 4 = auxdiv.
5. Clear `SBI_SSCCTL_DISABLE` in `SBI_SSCCTL6`; wait 24 microseconds; `PIXCLK_GATE` = 1.

The resulting clock is `172800000 / ((divsel + 2) * 64 + phaseinc) >> auxdiv` kHz; use that as the pipe clock.

### 12.11 Analog VGA (CRT)

`ADPA` is at `0x61100` (GMCH), `0xE1100` (`PCH_ADPA`) and `0x1E1100` (Valleyview/Cherryview). Haswell/Broadwell drive VGA from the LPT
DAC through FDI (section 12.10).

| Bits | Field |
|---|---|
| 31 | `ADPA_DAC_ENABLE` |
| 30 | pipe select (GMCH, IBX); 30:29 on CPT; none on LPT (always transcoder A) |
| 25:24 | `ADPA_CRT_HOTPLUG_MONITOR`: 0 none, 2 mono, 3 colour (PCH, Valleyview) |
| 23 | `ADPA_CRT_HOTPLUG_ENABLE` (PCH, Valleyview) |
| 22 | hotplug period: 0 = 64, 1 = 128 |
| 21 | warm-up time: 0 = 5 ms, 1 = 10 ms |
| 20 | sample: 0 = 2 s, 1 = 4 s |
| 19:18 | compare voltage: 0 = 40, 1 = 50, 2 = 60, 3 = 70 |
| 17 | reference voltage: 0 = 325 mV, 1 = 475 mV |
| 16 | `ADPA_CRT_HOTPLUG_FORCE_TRIGGER` |
| 15 | `ADPA_USE_VGA_HVPOLARITY` |
| 11, 10 | HSYNC, VSYNC output disable (DPMS) |
| 4, 3 | VSYNC, HSYNC active high |

The PCH hotplug configuration value is `ENABLE | PERIOD_128 | WARMUP_10MS | SAMPLE_4S | VOLTAGE_50 | VOLREF_325MV`.

Mode set: GMCH writes `BCLRPAT(pipe)` = 0 first. Value = sync polarity bits | pipe select (`ADPA_PIPE_SEL` / `_CPT`); enable =
`ADPA_DAC_ENABLE`. DPMS standby adds the HSYNC disable, suspend the VSYNC disable, off clears the DAC enable and sets both.

Limits: pixel clock at least 25 MHz and at most 400 MHz on Gen3 and Gen4 (including G4x), 270 MHz on Valleyview, 180 MHz on LPT
(Haswell/Broadwell VGA, also limited to 8 bpc, 2 FDI lanes and `hdisplay <= 4096`), 350 MHz elsewhere. Haswell/Broadwell VGA mode set:
port clock 270000, FDI enhanced framing, the FDI training of section 12.10 in pre-enable, `TRANS_DDI_FUNC_CTL` mode FDI.

Detection:

- PCH (and Valleyview): save `ADPA`, set `ADPA_CRT_HOTPLUG_FORCE_TRIGGER` (on PCH with the DAC disabled), wait up to 1 s for the bit to
  clear, restore the saved value, then read `ADPA_CRT_HOTPLUG_MONITOR`: non-zero means a monitor is attached. Ironlake runs the trigger
  only once after a reset; later uses keep the last result.
- GMCH (Gen3 with hotplug, Gen4): set `CRT_HOTPLUG_FORCE_DETECT` (bit 3) in `PORT_HOTPLUG_EN`, wait up to 1 s for it to clear (G4x runs
  this twice: the first result after power-up is unreliable), read `PORT_HOTPLUG_STAT` bits 9:8 (`CRT_HOTPLUG_MONITOR_*`), write
  `CRT_HOTPLUG_INT_STATUS` (bit 11) to clear the event.
- Then read the EDID over the VGA DDC pin (section 12.15) to confirm a digital-vs-analog sink.
- Load detection on parts without hotplug (Gen2, Gen3 without `HAS_HOTPLUG`): on an active pipe, set `BCLRPAT(pipe)` = `0x500050`,
  set `TRANSCONF` bit 25 (force border) unless the vertical border already exists, wait a vblank, and read bit 4 of the VGA status
  register `0x3C2` ("sense"); on Gen2 sample the bit repeatedly during one border scan line and declare a monitor present when more than
  three quarters of the samples are set. Restore everything. Without an active pipe the reference driver sets up a temporary 640x480
  mode on a free pipe first.

### 12.12 HDMI and DVI on G4x, PCH platforms, Valleyview and Cherryview

Port registers: G4x/Gen4 `HDMIB` `0x61140` and `HDMIC` `0x61160` (shared with SDVO B/C, see 12.13); PCH `0xE1140` (B), `0xE1150` (C),
`0xE1160` (D); Valleyview `0x1E1140`, `0x1E1160`; Cherryview adds `HDMID` `0x1E116C`.

| Bits | Field |
|---|---|
| 31 | `SDVO_ENABLE` |
| 30 (G4x, IBX), 30:29 (CPT), 25:24 (Cherryview) | pipe select |
| 28:26 | colour format: 0 = 8 bpc, 3 = 12 bpc (IBX/CPT) |
| 11:10 | encoding: 0 SDVO, 2 HDMI/TMDS |
| 9 | `HDMI_MODE_SELECT_HDMI` (1 = HDMI with data islands, 0 = DVI) |
| 8 | `HDMI_COLOR_RANGE_16_235` (not PCH: on PCH the range comes from the transcoder) |
| 6 | `HDMI_AUDIO_ENABLE` |
| 4, 3 | VSYNC, HSYNC active high |
| 2 | `SDVO_DETECTED` |

Source maximum TMDS clock: 165 MHz before Ironlake, 225 MHz Ironlake to Ivy Bridge and Valleyview/Cherryview (display version 5 to 7),
300 MHz Haswell/Broadwell, or lower when the VBT gives a limit. 12 bpc (TMDS clock 1.5 times the pixel clock) is only on PCH and DDI
ports.

Prepare: value = `SDVO_ENCODING_HDMI` | limited range (GMCH) | sync polarities | 12 bpc or 8 bpc | `HDMI_MODE_SELECT_HDMI` for an HDMI
sink | pipe select; write, posting read. Infoframes are set up after this (below).

Enable:

- G4x, Valleyview, Cherryview: set `SDVO_ENABLE` (and the audio enable), write, posting read. Valleyview/Cherryview first program the
  PHY (section 12.21; HDMI signal level on Valleyview: TX_DW4 `0x2B245F5F`, PCS_DW9 `0x00002000`, TX_DW2 `0x5578B83A`, lane 3 TX_DW4
  `0x2B247878`; Cherryview: de-emphasis 128, margin 102).
- IBX: write the register with `SDVO_ENABLE` twice (posting read after each): the first write may be lost. With 12 bpc and a pixel
  multiplier, disable, then enable twice again.
- CPT: with 12 bpc, set `TRANS_CHICKEN1(pipe)` (`0xF0060 + 0x1000 * pipe`) bit 10 (`HDMIUNIT_GC_DISABLE`), enable the port at 8 bpc,
  then switch the colour format field to 12 bpc and clear bit 10 again.

Disable: clear `SDVO_ENABLE`, posting read. IBX with the port on pipe B: switch it to pipe A with `SDVO_ENABLE` (written twice), then
disable it and wait for a vblank on pipe A, with FIFO underrun reporting off on pipe A meanwhile (otherwise transcoder A cannot later
use the port). Turn infoframes off.

Infoframes (data islands):

- G4x (one shared unit): `VIDEO_DIP_CTL` `0x61170`, `VIDEO_DIP_DATA` `0x61178`. Control bits: 31 enable, 30:29 port (B 1, C 2, D 3),
  24:21 enable AVI (1), vendor (2), gamut (4), SPD (8), 20:19 select (AVI 0, vendor 1, gamut 2, SPD 3), 17:16 frequency (0 once,
  1 every vsync, 2 every second vsync), 3:0 data offset.
- IBX/CPT per transcoder `TVIDEO_DIP_CTL(pipe)` `0xE0200 + 0x1000 * pipe`, data `0xE0208`, `TVIDEO_DIP_GCP` `0xE0210`; Valleyview and
  Cherryview per pipe `VLV_TVIDEO_DIP_CTL` at `0x1E0200` (pipe A), `0x1E1170` (pipe B), and so on. Same control layout plus bit 25
  (`VIDEO_DIP_ENABLE_GCP`).
- Haswell/Broadwell per transcoder `HSW_TVIDEO_DIP_CTL` at transcoder offset `+0x60200` with one enable bit per packet type (VSC 20,
  GCP 16, AVI 12, vendor-specific 8, gamut 4, SPD 0) and separate data buffers: AVI `+0x60220`, VS `+0x60260`, SPD `+0x602A0`, GMP
  `+0x602E0`, VSC `+0x60320`; GCP `+0x60210`.
- Write procedure (G4x/IBX/CPT/VLV): select the packet type and reset the data offset (clear bits 3:0), clear the type's enable bit,
  write the packet as 32-bit words (header bytes and checksum in the first word, byte order of the CEA-861 packet), fill the rest of the
  32-byte buffer with zero words (the hardware computes ECC over the whole buffer), then set the enable bit and frequency "every vsync".
  Haswell: clear the type's enable bit, write the words to that type's data buffer, pad with zeros, set the enable bit.
- `GCP` register bits: 2 colour indication (deep colour), 1 default phase, 0 AV mute. Program it before enabling the GCP packet.
- An HDMI sink gets AVI (and optionally SPD and vendor-specific) infoframes; a DVI sink gets none.

### 12.13 SDVO, DVO and TV

SDVO uses the `SDVOB`/`SDVOC` port registers (`0x61140`/`0x61160`; IBX `PCH_SDVOB` `0xE1140`) and an external SDVO transmitter chip
that is controlled over I2C (the DDC/"SDVO control" GMBUS pin pair, slave address `0x70` for port B and `0x72` for port C in 8-bit form,
unless the VBT gives another address).

Port bits: 31 enable; 30 pipe select (30:29 on CPT); 29 stall select (set before Ironlake when the input timing asks for it); 26 SDVO
interrupt enable; 25:23 `SDVO_PORT_MULTIPLY` (pixel multiplier - 1; only i915G/GM: on i945, G33 and Pineview the multiplier is in `DPLL`,
on Gen4 in `DPLL_MD`); 22:19 phase select (`SDVO_PHASE_SELECT_MASK`; the default is 6, `SDVO_PHASE_SELECT_DEFAULT` in Linux, igt
`lib/intel_reg.h` and xf86-video-intel `src/legacy/i810/i810_reg.h`; Linux and gma500 write 9 on Gen3 and leave the field 0 on Gen4
and later; what each value selects is not described by any available source; a driver does not need it: write 9 on Gen3 and 0 on
Gen4 and later as the reference does, see section 19); 18 clock
output invert; 16 port C gang mode; 7 border enable; 4:3 sync polarity (Gen4+); 3 port B PCIe concurrency (Gen3); 2 detected. Preserve
bits 17, 16, 14 and 26 of `SDVOB` and bits 17 and 26 of `SDVOC` when writing. On GMCH, writes to `SDVOB` and `SDVOC` interfere: write the
target register, then write both twice (each with its own value). IBX: write twice.

Command protocol (registers in the SDVO chip, see [DisplayLegacy.Tables.md](DisplayLegacy.Tables.md) table 4 for the opcodes):

1. Write the argument bytes to registers `0x07` (argument 0) downward to `0x00` (argument 7); only as many as the command has.
2. Write the opcode to register `0x08`.
3. Read the status register `0x09`: while it is "pending" (or "target not specified") read it again, first 5 times 15 microseconds
   apart, then up to 9 more times 15 ms apart (15 reads at most). "Success" ends the command; other values are errors.
4. Read return values from registers `0x0A` (return 0) upward.

The chip also forwards DDC traffic: send `SET_CONTROL_BUS_SWITCH` with the DDC bus number immediately before the I2C transaction to the
monitor (address `0x50`), with no other command in between.

Pre-enable sequence (commands): `SET_IN_OUT_MAP`; `SET_TARGET_OUTPUT`; `SET_OUTPUT_TIMINGS_PART1/2` with the output DTD; `SET_TARGET_INPUT`;
for HDMI outputs `SET_ENCODE` (HDMI or DVI), colorimetry, the AVI infoframe through `SET_HBUF_*`, pixel replication; TV outputs
`SET_TV_FORMAT`; `SET_INPUT_TIMINGS_PART1/2`; `SET_CLOCK_RATE_MULT` (1x when the pixel clock is at least 100 MHz, 2x at least 50 MHz,
else 4x, and the PLL then produces that multiple). Then write the port register (Gen4: sync polarities and the border bit, which PCH
does not have; pipe select; Gen3 multiplier) without the enable bit.

Enable: set the port enable bit; wait two vblanks; `GET_TRAINED_INPUTS` (input 0 must report trained); `SET_ACTIVE_OUTPUTS` with the output
mask. Disable: `SET_ACTIVE_OUTPUTS` = 0; clear the port enable bit; IBX pipe-B workaround as for HDMI.

Detailed timing descriptor (DTD) for `SET_*_TIMINGS`:

| Part 1 byte | Content |
|---|---|
| 0-1 | pixel clock in 10 kHz units (little-endian) |
| 2 | horizontal active, low 8 bits |
| 3 | horizontal blank, low 8 bits |
| 4 | horizontal active bits 11:8 << 4 | horizontal blank bits 11:8 |
| 5 | vertical active, low 8 bits |
| 6 | vertical blank, low 8 bits |
| 7 | vertical active bits 11:8 << 4 | vertical blank bits 11:8 |

| Part 2 byte | Content |
|---|---|
| 0 | horizontal sync offset (sync start - active), low 8 bits |
| 1 | horizontal sync width, low 8 bits |
| 2 | vertical sync offset bits 3:0 << 4 | vertical sync width bits 3:0 |
| 3 | high bits: h sync offset 9:8 << 6, h sync width 9:8 << 4, v sync offset 5:4 << 2, v sync width 5:4 |
| 4 | DTD flags: `0x18` (digital separate sync), `0x80` interlaced, `0x02` hsync positive, `0x04` vsync positive |
| 5 | SDVO flags (scaling, stall; 0) |
| 6 | vertical sync offset bits 7:6 << 6 (high part) |
| 7 | reserved |

The byte layouts of every other command argument and reply (capabilities, output flags, pixel clock range, preferred input timing
arguments, trained inputs, input/output map, interrupt event source, target input, TV format, SDTV and HDTV resolution request and
reply, panel power sequencing, backlight, ambient light, picture enhancements and their limits, encode) are in
[DisplayLegacy.Sdvo.md](DisplayLegacy.Sdvo.md), generated from `intel_sdvo_regs.h`.

#### 12.13.1 SDVO HDMI: infoframes and audio

Source: Linux `display/intel_sdvo.c`.

- The SDVO chip holds data island buffers ("HBUF"), selected by index: 0 = ELD, 1 = AVI infoframe (`SDVO_HBUF_INDEX_ELD`,
  `SDVO_HBUF_INDEX_AVI_IF`). Transmit rate byte: 0 disabled, `2 << 6` once, `3 << 6` every vsync.
- Writing a buffer: `SET_HBUF_INDEX` with 2 bytes `[index, 0]`; `GET_HBUF_INFO` returns 1 byte, the buffer size minus 1 (0 means
  empty: size 0); the data must fit. Then `SET_HBUF_DATA` with 8-byte chunks until the whole buffer size is written (zero-padded
  after the data); last `SET_HBUF_TXRATE` with the rate byte.
- AVI infoframe (HDMI sinks): pack the infoframe (header and payload, as for native HDMI) and write it to index 1 with rate "every
  vsync". Colorimetry: `SET_COLORIMETRY` with `SDVO_COLORIMETRY_RGB220` (limited range) when the chip reports that capability in
  `GET_COLORIMETRY_CAP` and limited range is wanted, else `SDVO_COLORIMETRY_RGB256`. `SET_ENCODE` 1 = HDMI, 0 = DVI.
- Audio (when the sink has audio): `SET_AUDIO_STAT` 0; write the sink's ELD (from its EDID) to buffer index 0 with rate "disabled"
  (the ELD is passed to the chip's audio function, not transmitted); `SET_AUDIO_STAT` with `SDVO_AUDIO_ELD_VALID` (bit 0) |
  `SDVO_AUDIO_PRESENCE_DETECT` (bit 1). Disable: `SET_AUDIO_STAT` 0. Bit 2 of the audio status is `SDVO_AUDIO_CP_READY`. The
  port register's audio enable bit (6) is set as for HDMI (section 12.12). Reading back: `GET_AUDIO_STAT`; with ELD valid, read
  buffer 0 with `GET_HBUF_DATA` 8 bytes at a time.

#### 12.13.2 SDVO TV outputs

Source: Linux `display/intel_sdvo.c`.

1. `SET_TARGET_OUTPUT` (TV output) and `SET_OUTPUT_TIMINGS_PART1/2` with the requested mode.
2. `CREATE_PREFERRED_INPUT_TIMING` with the arguments of `intel_sdvo_preferred_input_timing_args` (clock / 10 kHz, width, height,
   flags: bit 0 interlace, bit 1 scaled), then `GET_PREFERRED_INPUT_TIMING_PART1/2`: the returned DTD is the pipe mode; keep its
   `sdvo_flags` byte for `SET_INPUT_TIMINGS_PART2` (bit 7, `SDVO_NEED_TO_STALL`, also sets the port stall bit before Ironlake).
3. `SET_TV_FORMAT` with 6 bytes: a one-hot bit mask in the order NTSC-M, NTSC-J, NTSC-443, PAL-B, PAL-D, PAL-G, PAL-H, PAL-I,
   PAL-M, PAL-N, PAL-NC, PAL-60, SECAM-B, SECAM-D, SECAM-G, SECAM-K, SECAM-K1, SECAM-L, SECAM-60 (bit 0 upward), followed by the
   HDTV standards (layout in [DisplayLegacy.Sdvo.md](DisplayLegacy.Sdvo.md), `intel_sdvo_tv_format`).
4. The pixel PLL does not use the divider search: it takes the SDVO TV clock input (`DPLL` reference `PLL_REF_INPUT_TVCLKINBC`)
   with fixed dividers: dot clock 100000 to 140499 kHz: P1 2, P2 10, N 3, M1 16, M2 8; 140500 to 200000 kHz: P1 1, P2 10, N 6,
   M1 12, M2 8; other clocks are refused.
5. The TV formats the chip supports come from `GET_SUPPORTED_TV_FORMATS`; the resolutions for one format from
   `GET_SDTV_RESOLUTION_SUPPORT` (request and reply layouts in the companion).

#### 12.13.3 DVO (i830 to i865)

Sources: Linux `display/intel_dvo.c`, `display/intel_dvo_regs.h`, `display/dvo_*.c`. All register constants and the NS2501 tables
are in [DisplayLegacy.Dvo.md](DisplayLegacy.Dvo.md).

Port registers `DVO(port)` = `DVOA` `0x61120`, `DVOB` `0x61140`, `DVOC` `0x61160`; `DVO_SRCDIM(port)` at `+4` (horizontal size
bits 22:12, vertical 10:0, written with the active width and height). `DVO` bits: 31 enable; 30 pipe select; 29:28 stall
(`DVO_PIPE_STALL` = 1, `DVO_PIPE_STALL_TV` = 2); 27 interrupt select; 26 dedicated interrupt enable; 25:24 preserve; 15 VGA sync;
14 data order (1 = flat panel order); 11/10 vsync/hsync disable; 9/8 tristate; 7 border enable; 6 active data order; 4 vsync active
high, 3 hsync active high, 2 blank active high.

Probing (each entry in this order; the first chip that answers is used; i830 to i865 only):

| Chip | DVO port | I2C address (7-bit) | Type | GMBUS pin used for the chip |
|---|---|---|---|---|
| Silicon Image SiI164 | C | `0x38` | TMDS | `GMBUS_PIN_DPB` |
| Chrontel CH7xxx (CH7009/CH7010/CH7011/CH7301) | C | `0x76` | TMDS | `GMBUS_PIN_DPB` |
| Chrontel CH7010 (alternative address) | C | `0x75` | TMDS | `GMBUS_PIN_DPB` |
| Intel IVCH (i82807AA "LVDS") | A | `0x02` | LVDS | `GMBUS_PIN_SSC` |
| TI TFP410 | C | `0x38` | TMDS | `GMBUS_PIN_DPB` |
| Chrontel CH7017/CH7018/CH7019 | C | `0x75` | LVDS | `GMBUS_PIN_DPB` (given explicitly) |
| National Semiconductor NS2501 | B | `0x38` | LVDS without fixed mode | `GMBUS_PIN_DPB` |

While probing, force the bus to bit-banging (GMBUS NAK handling was unreliable) and set `DPLL_DVO_2X_MODE` in every pipe's `DPLL`
(the NS2501 answers only with the DVO 2x clock running); restore the `DPLL` values afterwards. The monitor's DDC (for TMDS chips) is
on `GMBUS_PIN_DPC`; TMDS chips are polled for connect and disconnect. LVDS chips (IVCH, CH7017) take their fixed panel mode
from the mode the firmware is currently driving through the DVO port (Linux reads it back from the pipe; the VBIOS keeps it in a
format Linux does not parse).

Mode set: `DVO` = (old value & (bit 26 | bits 25:24 | bit 6)) | flat panel data order | border enable | blank active high | pipe
select | `DVO_PIPE_STALL` | sync polarities; write `DVO_SRCDIM`, then `DVO`. Enable: chip mode set; set `DVO` bit 31 (posting
read); chip power on. Disable: chip power off; clear bit 31 (posting read).

Chip programming (register numbers are I2C register offsets; each byte register is written with a 2-byte write `[reg, value]` and
read with a write of `[reg]` followed by a 1-byte read):

- **SiI164** (probe: register 0 = `0x01` and register 2 = `0x06`, the low bytes of vendor ID `0x0001` and device ID `0x0006`): detect reads register 9 bit 1 (hot plug). Mode set
  writes register 8 = `0x30` (VEN | HEN), register 9 = `0x08` (TSEL), register `0x0C` = `0x09` (PLL filter 4 << 1 | PFEN). Power:
  register 8 bit 0 (PD, 1 = on).
- **CH7xxx** (vendor ID register `0x4A`: `0x83` CH7011, `0x05` CH7010B, `0x84` CH7009A, `0x85` CH7009B, `0x95` CH7301; device ID
  register `0x4B` = `0x17`, or `0x16` for the CH7010): detect: save register `0x49` (PM), write it with bit 0 (FPD) cleared and bits
  6 (DVIL) and 7 (DVIP) set, read register `0x20` (CDET) bit 5, restore PM. Mode set: `0x31` (TCTL) = 0, `0x32` (TVCO), `0x33`
  (TPCP), `0x34` (TPD), `0x35` (TPVT) = `0x30`, `0x36` (TLPF), `0x37` (TCT) = 0, with TVCO/TPCP/TPD/TLPF = `0x23`/`0x08`/`0x16`/`0x60`
  for clocks up to 65 MHz and `0x2D`/`0x06`/`0x26`/`0xA0` above; register `0x1F` (IDF, read-modify-write): set bit 7 (IBS), clear bits 3 (HSP) and 4 (VSP), then
  set HSP for positive hsync and VSP for positive vsync; `0x21` (DAC control) = `0x08`; `0x22` (clock output) = `0x10 | 6`. Power: PM = `0xC0` on,
  `0x01` off. Maximum 165 MHz.
- **TFP410** (probe: vendor ID `0x014C` in registers 0 (low) and 1 (high), device ID `0x0410` in registers 2 and 3): detect reads register 9 (CTL_2) bit 2 (RSEN); power is
  register 8 (CTL_1) bit 0 (PD, 1 = on); mode set writes nothing (the chip follows the input).
- **IVCH** (registers are 16-bit "VR" registers, little-endian on the wire): read = three messages in one transfer: a zero-length
  message with the read bit, then the register byte without a new start condition, then a 2-byte read without a new start
  condition; write = one message `[reg, low, high]`. VR00 bits 6:0 must equal the I2C address. At init read VR20/VR21 (panel width
  and height) and save the registers listed in [DisplayLegacy.Dvo.md](DisplayLegacy.Dvo.md) table 11. Reset = write VR10 = 0, then
  write the saved values back in the same order (VR10 last). The chip always reports a connected panel. Power: reset, VR80 = 1 (on)
  or 0 (off), set or clear VR01 bits 2 (LCD enable) and 0 (DVO enable), poll VR30 bit 15 (panel on) until it matches, up to 100
  times 1 ms apart, then wait 16 ms. Mode set: reset; VR01 = bit 4 (dither) when the saved VR10 bits 3:2 say an 18-bit panel (0 or
  2); VR40 = bit 13 (stall) | bit 12 (vertical interpolation) | bit 10 (horizontal interpolation); when the mode differs from the
  panel's also set VR01 bit 3 (panel fit) and VR40 bit 8 (clock gating) and write VR42 = `(((hdisplay - 1) << 16) / (panel_hdisplay
  - 1)) >> 2` and VR41 = the same for the heights; write VR01, then VR40. Maximum 112 MHz.
- **CH7017/18/19** (device ID register `0x4B` = `0x1B`, `0x1A`, `0x19`; always reported connected). Mode set (power off first):
  below 100 MHz: `0x73` (outputs) = channel A (`0x08`) | charge pump low (0), `0x71` (PLL feedback divider) = `0x80 | 2 << 4 |
  13`, `0x72` (PLL VCO control) = `0x80 | 2 << 4 | 3`, `0x78` (LVDS control 2) = `1 << 5`; at 100 MHz and above (dual channel
  assumed): `0x73` = channel A | channel B (`0x10`) | charge pump high (3), `0x71` = `0x80 | 2 << 4 | 3`, `0x72` = `0x80 | 2 << 4 |
  13`, `0x78` = `3 << 5`. Size registers: `0x5F` (horizontal active input) and `0x62` (horizontal active output) = hdisplay bits
  7:0, `0x61` (vertical active output) = vdisplay bits 7:0, `0x60` = hdisplay bits 10:8 | vdisplay bits 10:8 << 3, `0x63` (LVDS
  power down) = `0x08` | hdisplay bits 10:8. Write order: `0x5F`, `0x62`, `0x61`, `0x60`, `0x72`, `0x71`, `0x78`, `0x73`, `0x63`.
  Power: write `0x49` (power management) = `0x3E` (DAC0 to DAC3 and the TV block powered down), then clear (on) or set (off) bit 6 of
  `0x63`; wait 20 ms. Maximum 160 MHz.
- **NS2501** (probe: register 0 = `0x05` and register 2 = `0x26`, the low bytes of vendor ID `0x1305` and device ID `0x6726`): only 640 x 480 at 25.175 MHz, 800 x 600 at 40 MHz and 1024 x 768 at 65 MHz on
  a 1024 x 768 panel. Mode set: write the 3 `regs_init` values, the 61 mode-independent values, then from the per-mode table:
  register 8 = `conf`, `0x1B` = `pll_a`, `0x1C`/`0x1D` = `pll_b`, `0xC1`/`0xC2` = `hstart`, `0xC3`/`0xC4` = `hstop`, `0xC5`/`0xC6` =
  `vstart`, `0xC7`/`0xC8` = `vstop`, `0x80`/`0x81` = `vsync`, `0x82`/`0x83` = `vtotal`, `0x98`/`0x99` = `hpos`, `0x8E`/`0x8F` =
  `vpos`, `0x9C`/`0x9D` = `voffs`, `0xB8`/`0xB9` = `hscale`, `0x10`/`0x11` = `vscale` (low byte first), `0xF9` = `dither`, `0x41`
  = `syncb`, `0xC0` = `sync`. Other mode sizes are ignored. Power on: `0xC0` = `sync | 0x08`, `0x41` = `syncb`, `0x34` = 1 (output
  enable), wait 15 ms, register 8 = `conf |` bit 2 (BPAS, bypass), then register 8 = `conf` again if `conf` has BPAS clear, wait 200
  ms, `0x34` = 3 (output and backlight enable), `0xC0` = `sync`. Power off: `0x34` = 1, wait 200 ms, register 8 =
  `0x34`, wait 15 ms, `0x34` = 0. The values are reverse-engineered by the Linux authors from one laptop's firmware.

#### 12.13.4 TV encoder (i915GM, i945GM, i965GM, GM45)

Sources: Linux `display/intel_tv.c`, `display/intel_tv_regs.h`. All mode, colour and filter values are in
[DisplayLegacy.Tv.md](DisplayLegacy.Tv.md).

Presence: skip the encoder when `TV_CTL` bits 5:4 (fuse state) read 2 (disabled), when the VBT has no integrated TV child device, or
when `TVDAC_STATE_CHG_EN` (bit 27 of `TV_DAC`) does not read back as written (set, then clear, then restore).

Modes (one per TV standard, chosen by the user; the TV standard is not detectable): NTSC-M, NTSC-443, NTSC-J, PAL-M, PAL-N, PAL,
and component-only 480p, 576p, 720p@60, 720p@50, 1080i@50, 1080i@60, 1080p@30, 1080p@50, 1080p@60. A requested pipe mode is
accepted only if its refresh rate is within 1 Hz of the TV mode's. Linux does not offer the 1080p@50/60 modes (oversample 1) on Gen3
(it marks them unsupported there).

Pipe timing from a TV mode (Linux `intel_tv_mode_to_mode`), then scaled to the requested size:

1. `clock = tv.clock / (oversample >> (interlaced ? 1 : 0))`; `hdisplay = hblank_start - hblank_end`; `hsync_start = hdisplay +
   htotal - hblank_start`; `hsync_end = hsync_start + tv.hsync_end`; `htotal = tv.htotal + 1`.
2. `vdisplay = nbr_end + 1` (progressive) or `2 * (nbr_end + 1)` (interlaced). Progressive: `vsync_start = vdisplay +
   vsync_start_f1 + 1`, `vsync_end = vsync_start + vsync_len`, `vtotal = vdisplay + vi_end_f1 + 1`. Interlaced: `vsync_start =
   vdisplay + vsync_start_f1 + 1 + vsync_start_f2 + 1`, `vsync_end = vsync_start + 2 * vsync_len`, `vtotal = vdisplay + vi_end_f1 +
   1 + vi_end_f2 + 1`.
3. Margins (defaults left 54, top 36, right 46, bottom 37) shrink the TV window. If the source is wider than 1024 on Gen3, or the
   requested height equals the TV height minus the margins (no vertical scaling), the vertical filter is bypassed: the extra lines
   are split between top and bottom margin in the ratio of the configured margins, and for interlaced modes the pipe runs an
   interlaced mode at half the clock. A source taller than the TV area with the bypass is refused.
4. Scale horizontally: `new_htotal = htotal * hdisplay_requested / (hdisplay - left - right)`, `clock = clock * new_htotal / htotal`,
   sync positions scaled by `new_htotal / htotal` and offset by the right margin; then vertically the same way with the top/bottom
   margins.
5. 24 bpp, port clock = the TV mode clock (108 MHz or 148.5 MHz), normal 96 MHz reference PLL search. On i965GM the pipe pixel
   counter is unusable with the TV encoder: use the scan line counter for vblank timestamps.

Pre-enable (with the pipe still off):

1. `tv_ctl` = `TV_CTL` & `TV_CTL_SAVE` (bits 11, 10:9, 8:6, 3:0); add the output type in bits 29:28 (0 composite, 1
   S-video, 2 component); component uses `component_levels` and `sdtv_csc_yprpb` when the mode has burst enabled, else
   `hdtv_csc_yprpb`, with burst off; composite and S-video use the mode's own levels and colour table. Add the pipe select (bit
   30), oversample (bits 19:18: 8x = 3, 4x = 0, 2x = 1, none = 2), progressive (bit 17), tri-level sync (bit 21), PAL burst (bit 16);
   on i915GM also bits 10 (`TV_ENC_C0_FIX`) and 11 (`TV_ENC_SDP_FIX`).
2. Timing registers `TV_H_CTL_1..3`, `TV_V_CTL_1..7` from the mode (field placement in [DisplayLegacy.Tv.md](DisplayLegacy.Tv.md)
   table 4: e.g. `TV_H_CTL_1` = hsync_end << 16 | htotal; `TV_H_CTL_2` = burst enable bit 31 | hburst_start << 16 | hburst_len;
   `TV_H_CTL_3` = hblank_end << 16 | hblank_start; `TV_V_CTL_1` = nbr_end << 16 | vi_end_f1 << 8 | vi_end_f2; `TV_V_CTL_2` =
   vsync_len << 16 | vsync_start_f1 << 8 | vsync_start_f2; `TV_V_CTL_3` = equalisation enable bit 31 | veq_len << 16 | veq_start_f1
   << 8 | veq_start_f2; `TV_V_CTL_4..7` = vburst_start_fN << 16 | vburst_end_fN).
3. Subcarrier: `TV_SC_CTL_1` = DDA1/2/3 enable (bits 31, 30, 29, each set when its increment is non-zero) | sc_reset (25:24) |
   burst level << 16 | dda1_inc; `TV_SC_CTL_2` = dda2_size << 16 | dda2_inc; `TV_SC_CTL_3` = dda3_size << 16 | dda3_inc. The
   subcarrier is `pixel_clock * (dda1_inc + dda2_inc / dda2_size) / 4096` (Linux's description of the DDA).
4. Colour conversion `TV_CSC_Y/Y2/U/U2/V/V2` from the chosen table; `TV_CLR_KNOBS` = `0x00404000` on i965GM/GM45, `0x00606000` on
   Gen3 (brightness 31:24, contrast 23:16, saturation 15:8, hue 7:0); `TV_CLR_LEVEL` = black << 16 | blank.
5. `TV_FILTER_CTL_1` = `TV_AUTO_SCALE` (bit 31) | `TV_V_FILTER_BYPASS` (bit 29) when bypassed; this must be written before
   `TV_WIN_SIZE`.
6. `TV_WIN_POS` = left << 16 | top; `TV_WIN_SIZE` = (hblank_start - hblank_end - left - right) << 16 | (TV vdisplay - top -
   bottom).
7. The 206 filter dwords into `TV_H_LUMA`, `TV_H_CHROMA`, `TV_V_LUMA`, `TV_V_CHROMA`.
8. `TV_DAC` = `TV_DAC` & `0x00FFFF00`; then `TV_CTL` = `tv_ctl` (still without the enable bit).

Enable (after the pipe runs): wait one vblank, set `TV_ENC_ENABLE` (bit 31). Disable: clear bit 31.

Connection detection (load sense; needs a running pipe, done with the TV hotplug interrupts in `PIPESTAT` masked):

1. Save `TV_CTL` and `TV_DAC`. `TV_CTL`: clear enable, pipe select and the test mode field, set test mode 7
   (`TV_TEST_MODE_MONITOR_DETECT`) and the pipe.
2. `TV_DAC`: clear the sense bits 30:28 and the DAC level fields; set `TVDAC_STATE_CHG_EN` (27), the A/B/C sense controls (26:24),
   `DAC_CTL_OVERRIDE` (7) and the 0.7 V level for DACs A, B, C. On GM45 clear bits 27:24 again (hardware requirement).
3. Write `TV_CTL`, `TV_DAC`, posting read, wait one vblank, read `TV_DAC` sense bits A (30), B (29), C (28): B and C set with A clear
   = composite; A set with B clear = S-video; none set = component; anything else = nothing connected.
4. Write `TV_DAC` = saved value with bit 27 clear, `TV_CTL` = saved value, posting read, wait one vblank (the reference notes the
   hardware misbehaves without this wait).

### 12.14 LVDS

`LVDS` is at `0x61180` (GMCH) and `0xE1180` (`PCH_LVDS`). Only mobile parts have it.

| Bits | Field |
|---|---|
| 31 | `LVDS_PORT_EN` |
| 30 (GMCH, IBX), 30:29 (CPT) | pipe select |
| 25 | `LVDS_ENABLE_DITHER` (Gen4: dithering for 18-bit panels) |
| 21, 20 | `LVDS_VSYNC_POLARITY`, `LVDS_HSYNC_POLARITY` (set = active low) |
| 15 | `LVDS_BORDER_ENABLE` |
| 9:8 | A0-A2 data pairs and clock A power: 3 = up, 0 = down |
| 7:6 | A3 data pair power (24-bit panels) |
| 5:4 | clock B power (dual channel) |
| 3:2 | B0-B3 data pairs power (dual channel) |
| 1 | `LVDS_DETECTED` |

Single or dual channel: if the panel's fixed mode clock is above 112999 kHz, dual; else use the VBT setting, or the current B-channel
bits of the register when the firmware lit the panel. The channel choice changes the PLL limits (section 12.5). Colour depth: 24 bpp if
the A3 pair is powered, else 18 bpp. Before Gen4 LVDS can only be on pipe B. The panel's fixed mode (from the VBT, or from EDID over the
panel DDC pin, or read back from the running pipe) is the only mode: other modes go through the panel fitter (section 5.5).

Pre-enable (with the PLL enabled after this, because the PLL needs the LVDS pins powered to lock): PPS setup (section 12.16); value =
the firmware's value with `LVDS_PORT_EN` and A0-A2 power set; pipe select; border on when the panel fitter is not used on Gen2/3;
dual channel: B0-B3 and clock B power up, else down; A3 as the firmware left it (or by bpp); sync polarities; Gen4 dithering for 18 bpp.

Enable: set `LVDS_PORT_EN`, write, posting read; `PP_CONTROL` |= `PANEL_POWER_ON`; wait up to 5 s for `PP_STATUS` `PP_ON`; backlight on
(section 12.17). Disable: backlight off; clear `PANEL_POWER_ON`; wait up to 1 s for `PP_ON` to clear; clear `LVDS_PORT_EN`, posting read.

### 12.15 GMBUS and GPIO (DDC)

Registers (base `0x5100` on GMCH, `0x185100` on Valleyview/Cherryview, `0xC5100` on PCH platforms; field list in the companion file):
`GMBUS0` (rate and pin select), `GMBUS1` (command), `GMBUS2` (status), `GMBUS3` (data, 4 bytes little-endian), `GMBUS4` (interrupt
mask), `GMBUS5` (2-byte index). GPIO bit-bang registers at base `0x5010 + 4 * n` (`GPIO_n`).

Pin numbers (`GMBUS0` bits 2:0):

| Pin | Name | GPIO | Present on |
|---|---|---|---|
| 1 | SSC | `GPIO_1` | GMCH, IBX, CPT |
| 2 | VGA DDC | `GPIO_0` | all with VGA (not LPT-LP) |
| 3 | panel | `GPIO_2` | GMCH, IBX, CPT |
| 4 | DP/HDMI C | `GPIO_3` | all |
| 5 | DP/HDMI B, SDVO | `GPIO_4` | all |
| 6 | DP/HDMI D | `GPIO_5` | all but LPT-LP |

The VBT names the DDC pin of each output. i830 GMBUS does not work: use GPIO bit-banging there.

Transfer (rate 100 kHz, `GMBUS0` = pin | rate 0):

1. Write `GMBUS0`.
2. For each message (an I2C write of 1 or 2 bytes followed by a read or write to the same address is combined into one "index"
   cycle: 1-byte index into `GMBUS1` bits 15:8 with `GMBUS_CYCLE_INDEX` (2 << 25); 2-byte index into `GMBUS5` with bit 31 set):
   - Write: put the first up to 4 bytes into `GMBUS3`; write `GMBUS1` = index | `GMBUS_CYCLE_WAIT` (1 << 25) | byte count << 16
     (at most 256 per command) | address << 1 | 0 (write) | `GMBUS_SW_RDY` (bit 30). For the next 4 bytes each: write `GMBUS3`, wait
     for `GMBUS_HW_RDY` (bit 11).
   - Read: write `GMBUS1` = index | `GMBUS_CYCLE_WAIT` | count << 16 | address << 1 | 1 | `GMBUS_SW_RDY`; for every 4 bytes wait for
     `GMBUS_HW_RDY` and read `GMBUS3`.
   - Each wait also checks `GMBUS_SATOER` (bit 10, slave acknowledge timeout/NAK): fail with "no device". Wait up to 50 ms.
   - After the message wait for `GMBUS_HW_WAIT_PHASE` (bit 14).
3. Write `GMBUS1` = `GMBUS_CYCLE_STOP` (4 << 25) | `GMBUS_SW_RDY`; wait up to 10 ms for `GMBUS_ACTIVE` (bit 9) to clear; write `GMBUS0` = 0.
4. On a NAK: wait for idle, write `GMBUS1` = `GMBUS_SW_CLR_INT` (bit 31), then `GMBUS1` = 0, `GMBUS0` = 0 (this clears the error and
   releases the bus). A NAK on the first message is retried once. On a timeout, fall back to bit-banging through the GPIO register.
5. Interrupt-driven waits use `GMBUS4` (`HW_RDY_EN` 0, `HW_WAIT_EN` 1, `IDLE_EN` 2, `NAK_EN` 3); the event arrives as `PIPESTAT` bit 11 of
   pipe A on GMCH, `SDE_GMBUS` (IBX bit 24, CPT bit 17) on PCH platforms.

GPIO bit-banging: bit 0 clock direction mask, 1 clock direction out, 2 clock value mask, 3 clock value out, 4 clock value in; bits 8 to
12 the same for data. To drive a line low, write direction mask + out + value mask with value 0; to release it, write direction mask
with direction in (the pull-up raises it); read the "in" bit. Preserve bits 5 (pull-up disable) and 13 when writing (reserved on some
parts).

### 12.16 Panel power sequencer

PPS instances: one at `0x61200` (GMCH), `0xC7200` (PCH), two at `0x1E1200` and `0x1E1300` (Valleyview/Cherryview, one per pipe A/B,
assignable to port B or C). Registers and fields: `PP_STATUS`, `PP_CONTROL`, `PP_ON_DELAYS`, `PP_OFF_DELAYS`, `PP_DIVISOR` (companion
file).

Delays (all in units of 100 microseconds in the registers, as in the VBT):

| Delay | Meaning | Register field |
|---|---|---|
| T1+T3 | power on to panel ready (`panel_power_up_delay`) | `PP_ON_DELAYS` 28:16 |
| T8 | panel ready (link on) to backlight on | `PP_ON_DELAYS` 12:0 |
| T9 | backlight off to link off | `PP_OFF_DELAYS` 12:0 |
| T10 | link off to power off | `PP_OFF_DELAYS` 28:16 |
| T11+T12 | power cycle (off to next on) | `PP_DIVISOR` 4:0, in units of 100 ms, value + 1 |

The driver takes the larger of the VBT values and the current register values, falling back to the eDP specification limits (T1+T3
210 ms, T8 50 ms, T9 50 ms, T10 500 ms, T11+T12 510 ms) when both are zero. LVDS keeps the
firmware's values (and its `PANEL_POWER_RESET` setting and divider) and writes them back before enabling; before Ironlake, if the four
delay fields are all zero, it uses power-up 40 ms, backlight-on 200 ms, power-down 35 ms and backlight-off 200 ms. `PP_DIVISOR`
bits 31:8 = `100 * rawclk_MHz / 2 - 1` (rawclk in whole MHz), bits 4:0 = `ceil(power_cycle_ms / 100) + 1`. `PP_ON_DELAYS` bits 31:30
select the port: Valleyview/Cherryview the port number (1 = port B, 2 = port C), PCH 0 LVDS, 1 port A (eDP), 2 port C, 3 port D.

Write `PP_CONTROL` with `0xABCD` in bits 31:16 on GMCH, IBX and CPT. Bits: 0 `PANEL_POWER_ON`, 1 `PANEL_POWER_RESET` (keep the panel
powered across a reset; not on Ironlake), 2 `EDP_BLC_ENABLE` (backlight enable output), 3 `EDP_FORCE_VDD`.

Sequences (eDP; LVDS uses only the power on/off part):

- VDD on (needed for AUX while the panel is off): if the panel is off, wait until the power cycle delay has passed since it was turned
  off; set `EDP_FORCE_VDD`; posting read; if the panel was off, wait `panel_power_up_delay`.
- VDD off: clear `EDP_FORCE_VDD`; posting read; record the time (it counts as a power-off for the cycle delay). The reference driver
  delays VDD off by about 5 times the power-cycle delay to avoid toggling.
- Panel on: wait for the power cycle delay; Ironlake: clear `PANEL_POWER_RESET` and write first; set `PANEL_POWER_ON` (and
  `PANEL_POWER_RESET` elsewhere); posting read; wait until `PP_STATUS` = on and idle (`PP_ON` set, sequence none, state "on idle"),
  polling every 10 ms for up to 5 s. Ironlake: then set `PANEL_POWER_RESET`.
- Panel off: clear `PANEL_POWER_ON`, `PANEL_POWER_RESET`, `EDP_FORCE_VDD` and `EDP_BLC_ENABLE` together; posting read; wait until
  `PP_ON` is clear and the sequence is none; record the time.
- Backlight on: wait the T8 delay after panel on; set `EDP_BLC_ENABLE`. Backlight off: clear it; wait T9 before turning the panel off.
- Valleyview/Cherryview: before the first use pick a free PPS instance (the one of a pipe that no other port uses) for the port,
  program its port select, and "kick" it so that it latches the port: if the pipe's DPLL is off, enable it temporarily (Cherryview also
  forces the common lane override on); write the port register with `DP_DETECTED` kept, swing and pre-emphasis 0, one lane, pattern 1
  and the pipe select; write it again with `DP_PORT_EN`; write it again without `DP_PORT_EN` (posting read after each); then turn the
  temporary DPLL off.

### 12.17 Backlight PWM

| Platform | Registers | Frequency (PWM period in clocks) | Duty |
|---|---|---|---|
| Gen2, Gen3, Pineview | `BLC_PWM_CTL` `0x61254`: 31:17 period, 16 legacy (combination) mode, 15:1 duty, bit 0 polarity (Pineview) | `clock / (Hz * 32)`, clock = CDCLK (Pineview: raw clock) | `level << 1` into 15:1 |
| Gen4, G4x | `BLC_PWM_CTL2` `0x61250` (31 enable, 30 combination mode, 29 pipe, 28 polarity), `BLC_PWM_CTL` 31:16 period, 15:0 duty | `clock / (Hz * 128)`, clock = CDCLK (G4x: raw clock) | 15:0 (the period is still `max / 255` in combination mode) |
| Ironlake to Ivy Bridge | CPU `BLC_PWM_CPU_CTL2` `0x48250` (31 enable, 30:29 pipe/transcoder select), `BLC_PWM_CPU_CTL` `0x48254` 15:0 duty; PCH `BLC_PWM_PCH_CTL1` `0xC8250` (31 enable, 30 override, 29 polarity), `BLC_PWM_PCH_CTL2` `0xC8254` 31:16 period | `rawclk / (Hz * 128)` | CPU register 15:0 |
| Haswell, Broadwell (LPT) | PCH registers only, `BLC_PWM_PCH_CTL1` with the override bit 30 set (the PCH generates and the PCH duty is used), `BLC_PWM_PCH_CTL2` 31:16 period, 15:0 duty | `clock / (Hz * mul)`: clock 135 MHz (LPT-H) or 24 MHz (LPT-LP); `mul` 128, or 16 when `SOUTH_CHICKEN2` bit 5 (`LPT_PWM_GRANULARITY`) is set | PCH CTL2 15:0 |
| Valleyview, Cherryview | per pipe `VLV_BLC_PWM_CTL2(pipe)` `0x1E1250 + 0x100 * pipe` (31 enable, 28 polarity), `VLV_BLC_PWM_CTL(pipe)` 31:16 period, 15:0 duty | `CBR1_VLV` bit `CBR_PWM_CLOCK_MUX_SELECT` clear: 25 MHz (Cherryview 19.2 MHz) / (Hz * 16); set: rawclk / (Hz * 128) | 15:0 |

The PWM frequency comes from the VBT (200 Hz if absent). Combination mode (Gen2 to Gen4): the duty is split between the PWM and the
legacy backlight control byte `LBPC` in PCI configuration space at `0xF4`: `lbpc = level * 254 / max + 1`, PWM duty = `level / lbpc`, and
the period field holds `max / 255`.

Enable order: disable the PWM if found enabled; program the period (and the polarity bit if the VBT says active-low); select the pipe
(Gen4, PCH CPU side); enable (CPU side first on Ironlake to Ivy Bridge, then the PCH side after writing its period); set the duty.
Gen2 also sets `BLC_HIST_CTL` bit 31 (`BLM_HISTOGRAM_ENABLE`). Disable: duty 0, then clear the enable bits (CPU, then PCH). eDP panels
also need `EDP_BLC_ENABLE` in `PP_CONTROL` (section 12.16).

#### 12.17.1 eDP backlight through DPCD (VESA interface)

Sources: Linux `drivers/gpu/drm/display/drm_dp_helper.c` (`drm_edp_backlight_*`), `display/intel_dp_aux_backlight.c`,
`include/drm/display/drm_dp.h`. The interface is the panel's, so it is the same on every GPU generation.

When to use it (Linux default behaviour): the VBT backlight type of the panel (`0` PMIC, `1` LPSS PWM, `2` display DDI PWM, `3` DSI
DCS, `4` panel driver, `5` VESA eDP AUX) selects the method: type 5 tries the VESA interface, type 2 tries the Intel proprietary
DPCD interface (only on eDP 1.4b and older, a sink with Intel's OUI; Linux probes it first because programming the Intel OUI can
stop the VESA interface working), other types use the PWM of section 12.17. An eDP 1.5 or newer sink always also tries VESA. A
per-sink quirk list can force the DPCD path.

Capability bytes: read DPCD `0x700` to `0x703` once.

| DPCD | Bits used |
|---|---|
| `0x700` eDP revision | 3 = eDP 1.4, 4 = 1.4a, 5 = 1.4b, 6 = 1.5 |
| `0x701` general capability 1 | 0 TCON backlight adjustment capable; 2 backlight enable through AUX capable |
| `0x702` backlight adjustment capability | 0 PWM pin capable; 1 brightness set through AUX capable; 2 brightness byte count (1 = 16-bit); 5 frequency set through AUX capable |
| `0x703` general capability 2 | 4 luminance (nits) control capable; 6 smooth brightness capable |

The VESA interface is usable when (luminance capable and smooth brightness capable), or (TCON adjustment capable and AUX
brightness set capable, with a valid PWM bit-count range: minimum at least 1 and maximum at least the minimum).

Control registers: `0x720` bit 0 backlight enable; `0x721` mode set: bits 1:0 brightness control mode (0 PWM pin, 1 preset, 2 DPCD,
3 product specific), bit 3 frequency set enable, bit 7 luminance control enable; `0x722`/`0x723` brightness MSB/LSB; `0x724` PWM
generator bit count (4:0); `0x725`/`0x726` bit count minimum/maximum (4:0); `0x728` backlight frequency pre-divider; `0x734`..`0x736`
target luminance in millinits, 24-bit little-endian.

Initialisation:

1. `aux_enable` = `0x701` bit 2; `aux_set` = `0x702` bit 1; `lsb_reg_used` (16-bit level) = `0x702` bit 2; `luminance_set` =
   revision at least 1.5 and `0x703` bit 4.
2. Level range: with luminance, minimum and maximum come from the EDID's luminance data in nits (0 to 512 if absent). Otherwise,
   with `aux_set`: read the bit count `pn` (`0x724`), `pn_min` (`0x725`), `pn_max` (`0x726`), all masked to bits 4:0; refuse the
   panel if `pn_min > pn_max`; if `pn < pn_min` use `pn_min`; maximum level = `2^pn - 1`.
3. Frequency (only when the VBT gives a PWM frequency in Hz): `fxp = round(27000000 / Hz)` (27 MHz base); accept `fxp` from
   `round(fxp * 3 / 4)` to `round(fxp * 5 / 4)`; if `fxp_min < 2^pn_min` or `255 * 2^pn_max < fxp_max` keep the panel's bit count;
   otherwise for `pn` from `pn_max` down to `pn_min` take `F = clamp(round(fxp / 2^pn), 1, 255)` and stop at the first `F * 2^pn`
   inside the window. Write `0x724` = `pn` (also when step 2 changed it), maximum level = `2^pn - 1`; when `0x702` bit 5 is set,
   remember `F` for `0x728`.
4. Read the current mode (`0x721`) and level: in DPCD mode read `0x722` (and `0x723` if 16-bit), level = MSB << 8 | LSB, or MSB
   alone; with luminance read the 3 bytes at `0x734` and divide by 1000; otherwise the panel is driven by the PWM pin.

Enable:

1. If neither `aux_enable` nor `luminance_set`: enable the GPU PWM as in section 12.17, at the requested level when the panel has
   no AUX brightness, or at full duty (the DPCD then sets the brightness).
2. Write `0x724` = `pn` again if a bit count was chosen; when a pre-divider was chosen write `0x728` = `F`. Then `0x721` = mode
   DPCD (2) if `aux_set`, else PWM (0), | bit 7 if `luminance_set`, | bit 3 if the pre-divider write succeeded.
3. Write the level: luminance: `level * 1000` as 3 bytes little-endian at `0x734`; 16-bit: `0x722` = level >> 8, `0x723` = level &
   0xFF in one 2-byte write; 8-bit: `0x722` = level (Linux writes 2 bytes with `0x723` = 0).
4. If `aux_enable`: read `0x720`, set bit 0, write it back.

Disable: if `aux_enable`, clear `0x720` bit 0; if neither `aux_enable` nor `luminance_set`, disable the GPU PWM (duty 0).

### 12.18 Hotplug detection

GMCH (Gen3 with hotplug, Gen4, G4x, Valleyview, Cherryview): `PORT_HOTPLUG_EN` (`0x61110`, Valleyview/Cherryview `0x1E1110`) bits 29, 28,
27 ports B, C, D (DP/HDMI), 26, 25 SDVO B, C, 18 TV, 9 CRT, 8 CRT activation period 64 (G4x), 7 CRT DAC on time 4 ms, 6:5 CRT compare
voltage (50 = 1), 4 detect delay, 3 `CRT_HOTPLUG_FORCE_DETECT`, 2 detect voltage. Status `PORT_HOTPLUG_STAT` (`0x61114`): ports B/C/D
long/short pulse at 18:17, 20:19, 22:21 (value 2 long, 1 short); live status B 29, C 28, D 27 (G4x and later); 11 CRT event, 10 TV event,
9:8 CRT monitor, 6:4 AUX B/C/D done (G4x, Valleyview), SDVO B/C at 3:2 (G4x) or 7:6 (i915). Writes of 1 clear; the status must be cleared
repeatedly until it reads 0 (up to 10 reads) because new events can latch while clearing. The register is reported through `IIR` bit 17
(`I915_DISPLAY_PORT_INTERRUPT`). On G45, write the low 4 bits of `PEG_BAND_GAP_DATA` (`0x14D68`) to `0xD` (a band-gap workaround for HDMI
hotplug).

PCH platforms: `PCH_PORT_HOTPLUG` (`0xC4030`, called `SHOTPLUG_CTL`): port D enable bit 20, pulse duration 19:18 (0 = 2 ms), status
17:16 (1 short, 2 long); port C bits 12, 11:10, 9:8; port B bits 4, 3:2, 1:0; LPT-LP port A at 28 and status 25:24. Write 1 to the
status bits to clear. Use a 2 ms pulse duration. CPU port A (eDP) on Ironlake to Ivy Bridge uses `DIGITAL_PORT_HOTPLUG_CNTRL` (`0x44030`)
bit 4 enable, 3:2 pulse duration, 1:0 status, with the event in `DE_DP_A_HOTPLUG` (Ironlake/Sandy Bridge bit 19, Ivy Bridge/Haswell bit
27); Broadwell reports port A in `GEN8_DE_PORT_IIR` bit 3 and the PCH ports through the SDE registers. CRT hotplug on PCH is configured
in `ADPA` (section 12.11) and reported as `SDE_CRT_HOTPLUG` (IBX bit 11, CPT bit 19).

Long pulse (more than about 2 ms low): a connect or disconnect; re-detect the output. Short pulse (0.5 to 1 ms): a DisplayPort sink
"IRQ_HPD": read the sink's link status and service requests (`DEVICE_SERVICE_IRQ_VECTOR`, retrain if the link lost lock). HDMI has
only long pulses. A storm of more than 50 events in 1 s on one pin should switch that pin to polling (the reference driver re-enables it
after 2 minutes).

### 12.19 Watermarks and FIFO

The display engine fetches each plane's data into a FIFO; the watermark is the FIFO level at which a new memory request starts. It
must cover the memory latency at the plane's fetch rate. All methods below use the pixel rate in kHz (`clock`), bytes per pixel
(`cpp`), the plane width in pixels, `htotal`, and the latency in 0.1 microsecond units (`latency`).

- Method 1 (bytes fetched during the latency): `ceil(clock * cpp * latency / 10000)`.
- Method 2 (whole lines): `(latency * clock / (htotal * 10000) + 1) * width * cpp`.

#### Gen2, Gen3 (i830 to i945, G33) and Pineview

FIFO split: `DSPARB` (`0x70030`): Gen3: plane A gets bits 6:0 entries, plane B `(bits 13:7) - A`; Gen2 (i85x): A bits 8:0, B
`(bits 17:9) - A`; i845: A bits 6:0 only. FIFO entries are cache lines of 64 bytes (i830 and i845: 32 bytes).

`wm = fifo_size - (ceil(method1 / cacheline) + guard)`, clamped to the maximum, replaced by the default if not positive, and at least 8.
Latency 5 us. Parameters:

| Set | FIFO | max | default | guard | cacheline |
|---|---|---|---|---|---|
| i945 | 127 | 63 | 1 | 2 | 64 |
| i915 | 95 | 63 | 1 | 2 | 64 |
| i830 plane A | 127 | 63 | 1 | 2 | 32 |
| i830 planes B, C | 127 | 31 | 1 | 2 | 32 |
| i845 | 95 | 63 | 1 | 2 | 32 |
| Pineview display | 512 | 511 | 63 (0 with HPLL off) | 10 | 64 |
| Pineview cursor | 64 | 63 | 0 | 5 | 64 |
| i965 cursor | 64 | 32 | 8 | 2 | 64 |

i9xx registers: `FW_BLC` (`0x20D8`) = `planeB_wm << 16 | planeA_wm | 1 << 24 | 1 << 8` (burst sizes), `FW_BLC2` (`0x20DC`) = `cursor_wm |
1 << 8` (cursor wm 2). i845: `FW_BLC` bits 11:0 = `3 << 8 | planeA_wm`.

Self-refresh (CxSR) when a single pipe is active: method 2 with 6 us latency → entries → `srwm = fifo_size - entries` (at least 1). i945:
`FW_BLC_SELF` (`0x20E0`) = `FW_BLC_SELF_FIFO_MASK` (bit 16) | `srwm & 0xFF`; i915GM: `srwm & 0x3F`, and not with a linear (untiled)
framebuffer; i915GM/i945GM compute it with cpp 4. CxSR enable: i945 `FW_BLC_SELF` masked write of bit 15 (`FW_BLC_SELF_EN` with mask bit
31); i915GM `INSTPM` masked bit 12 (`INSTPM_SELF_EN`); G4x and i965GM `FW_BLC_SELF` bit 15; Pineview `DSPFW3` bit 30; Valleyview/Cherryview
`FW_BLC_SELF_VLV` (`0x186500`) bit 15. Turning CxSR off takes effect at the next vblank: wait for it before reducing a FIFO.

i965 (not G4x): planes A/B wm 8 fixed; self-refresh with 12 us via method 2: `srwm = 512 - ceil(entries / 64)` (1 if not positive),
masked to 9 bits; cursor SR = `64 - (ceil(entries / 64) + 2)` limited to 32 (cursor method 2 with cursor width 64). `DSPFW1` (`0x70034`) =
`srwm << 23 | 8 << 16 | 8 << 8 | 8`; `DSPFW2` = `8 << 8 | 8`; `DSPFW3` = cursor SR << 24.

Pineview: four self-refresh values from the latency table of [DisplayLegacy.Tables.md](DisplayLegacy.Tables.md) table 3 (selected by
desktop/mobile, DDR2/DDR3, FSB and memory frequency): display SR → `DSPFW1` 31:23; cursor SR → `DSPFW3` 29:24; HPLL-off display SR →
`DSPFW3` 8:0; HPLL-off cursor → `DSPFW3` 21:16. If no table row matches, disable CxSR.

#### G4x

Levels: normal (5 us), self-refresh (12 us), HPLL off (35 us). Per plane and level:

- Primary at the normal level: method 1; cursor: method 2; others: the smaller of both. For SR and HPLL levels compute the primary with
  cpp at least 4.
- Add the TLB miss allowance `max(0, fifo_size * 64 - width * cpp * 8)`.
- `wm = ceil(bytes / 64) + 2`.
- FIFO sizes: cursor 63; primary 127 at the normal level and 511 for SR/HPLL; sprite 127 at normal, 0 above.
- Limits: the FBC watermarks at most 7 (SR) and 15 (HPLL): `fbc_wm = ceil(primary_wm_bytes * 64 / (width * cpp)) + 2` (lines).
- SR and HPLL levels only with one active pipe whose only active plane is the primary.

Registers: `DSPFW1` = SR 31:23 | cursor B 21:16 | plane B 14:8 | plane A 6:0; `DSPFW2` = FBC SR enable 31 | FBC SR 30:28 | FBC HPLL 27:24 |
sprite B 22:16 | cursor A 13:8 | sprite A 6:0; `DSPFW3` = HPLL SR enable 31 | cursor SR 29:24 | HPLL cursor 21:16 | HPLL SR 8:0.

#### Valleyview, Cherryview

Levels: PM2 (3 us); Cherryview also PM5 (12 us) and DDR DVFS (33 us). Per plane `wm = ceil(method2 / 64)` (cursor always uses 63 FIFO
entries; maximum 511, cursor 63). FIFO per pipe 511 entries split between primary, sprite 0 and sprite 1 in proportion to
`clock * cpp` (sprite 0 gets one more entry when only sprite 1 is active), the remainder spread out; cursor separate. The register value
is `fifo_size - wm` (the hardware counts free entries). Self-refresh FIFO: `pipes * 512 - 1`. CxSR (PM2+) only with one active pipe,
not pipe C, and one active plane.

`DSPARB` (`0x1F0030`): sprite start offsets in 8-bit fields (pipe A sprite 0 bits 7:0, sprite 1 15:8; pipe B 23:16, 31:24), the ninth
bit in `DSPARB2` (`0x1F0060`), pipe C in `DSPARB3` (`0x1F006C`, Cherryview). Drain latency: `VLV_DDL(pipe)` (`0x1F0050 + 4 * pipe`) =
for each plane `DDL_PRECISION_HIGH (bit 7) | 2`, cursor at shift 24, sprite n at `8 + 8 * n`, primary at 0.

Write: `VLV_DDL`; zero `DSPHOWM`, `DSPHOWM1`, `DSPFW4`, `DSPFW5`, `DSPFW6`; `DSPFW1` = SR 31:23 | cursor B 21:16 | plane B 15:8 | plane A
7:0; `DSPFW2` = sprite B 23:16 | cursor A 13:8 | sprite A 7:0; `DSPFW3` = cursor SR 29:24; `DSPFW7` (Valleyview `0x1F007C`, Cherryview
`DSPFW7_CHV` `0x1F00B4`) = sprite D 31:24 | sprite C 15:8; Cherryview `DSPFW8_CHV` (`0x1F00B8`) sprite F/E, `DSPFW9_CHV` (`0x1F007C`)
plane C 31:24 | cursor C 21:16; `DSPHOWM` (`0x1F0064`) the bit 8 of every plane value and SR bits 10:9 at 25:24.

Level transitions (Cherryview): before lowering, disable DDR DVFS (Punit register `0x139` `DDR_SETUP2`: set bit 0 `FORCE_DDR_HIGH_FREQ`,
clear bit 1, set bit 8 `FORCE_DDR_FREQ_REQ_ACK`, poll until bit 8 clears, up to 3 ms), disable PM5 (Punit `DSPSSPM` `0x36` bit 6), then
CxSR; write the values; enable in the reverse order (DVFS: clear `FORCE_DDR_HIGH_FREQ` with the ACK bit).

#### Ironlake to Broadwell

Latencies: level 0 in 0.1 us; levels 1 and up in 0.5 us units (multiply the raw value by 5). Sources:

- Ironlake: MCHBAR `MLTR_ILK` (`0x11222`): level 1 bits 5:0, level 2 bits 13:8 (in 0.5 us); level 0 is 7 (0.7 us) for the primary
  and 13 for sprite and cursor.
- Sandy Bridge, Ivy Bridge: MCHBAR `SSKPD` (`0x145D10`, 32 bits): levels 0 to 3 in bits 5:0, 13:8, 21:16, 29:24. Sandy Bridge: raise
  every latency to at least 12 (0.1 us units, level 0) and 3 (levels 1 and up), and do not use level 3 (LP3).
- Haswell, Broadwell: 64-bit `SSKPD`: level 0 bits 63:56 (if zero: bits 3:0), levels 1 to 4 bits 11:4, 19:12, 28:20, 40:32. Level 4 is
  used only if its latency is non-zero.

Per plane and level: primary level 0 method 1; primary and sprite at levels 1 and up: the smaller of method 1 and method 2; cursor
method 2; each `ceil(bytes / 64) + 2`. FBC watermark: `ceil(primary_bytes * 64 / (width * cpp)) + 2`.

Maxima (the "display FIFO"): 512 entries (Ironlake, Sandy Bridge), 768 (Ivy Bridge, Haswell), 3072 (Broadwell). At level 0, or with more
than one active pipe, divide by the number of pipes, and on Ironlake/Sandy Bridge by 2 more. With an enabled sprite the primary gets
1/2 (or 5/6 with the 5/6 data partition, low-power levels and a single pipe) and the sprite the rest. Register limits: primary and sprite
level 0: 127 (Broadwell 255); low-power levels: primary 511 (Ironlake/Sandy Bridge), 1023 (Ivy Bridge/Haswell), 2047 (Broadwell), sprite
255, 1023, 2047; cursor 31/63 before Ivy Bridge and 63/255 from Ivy Bridge (level 0 / low-power); FBC 15 (31 on Broadwell). A level is
usable only when every plane's value fits.

Low-power levels (LP1 to LP3) are allowed only with a single active pipe before Haswell. Ironlake and Sandy Bridge do not allow LP2
and higher with an enabled sprite; no level with a scaled sprite. The FBC watermark is always disabled on Ironlake. When level 4
exists, the three LP registers hold levels 1, 3, 4; otherwise 1, 2, 3.

Registers:

- `WM0_PIPE_ILK(pipe)` (`0x45100`, `0x45104`, `0x45200`): primary 31:16 (bits 23:16 used), sprite 15:8, cursor 7:0.
- `WM1_LP_ILK` (`0x45108`), `WM2_LP_ILK` (`0x4510C`), `WM3_LP_ILK` (`0x45110`): 31 enable; 30:24 latency (Haswell/Broadwell: level × 2,
  in 0.5 us; others the raw latency); FBC 23:20 (Broadwell 23:19); primary 18:8; cursor 7:0.
- Sprite LP: `WM1S_LP_ILK` (`0x45120`, Ironlake/Sandy Bridge with enable bit 31), `WM2S_LP_IVB` (`0x45124`), `WM3S_LP_IVB` (`0x45128`):
  value 10:0.
- `DISP_ARB_CTL` (`0x45000`) bit 15 `DISP_FBC_WM_DIS` (set to disable the FBC watermark).
- Data partition 5/6: `WM_MISC` (`0x45260`) bit 0 on Haswell/Broadwell, `DISP_ARB_CTL2` (`0x45004`) bit 6 elsewhere.

Write order: clear the enable of each LP register that changes (3, then 2, then 1); write `WM0_PIPE` of each changed pipe; write the
partition bit; write `DISP_ARB_CTL`; write the sprite LP registers; write `WM1/2/3_LP`. The `WM0` and LP registers are latched at the next
vblank, so increase watermarks before a configuration change that needs them and decrease them after it ("intermediate" watermarks).

Haswell/Broadwell also need `WM_LINETIME(pipe)` (`0x45270 + 4 * pipe`): bits 8:0 = `round(htotal * 8000 / clock)` (line time in 1/8
us), bits 24:16 the same with the CDCLK for IPS (section 15.4), maximum `0x1FF`.

### 12.20 Frame buffer compression (FBC)

FBC compresses the primary plane of one pipe into a buffer in stolen memory (CFB) and scans out from it while the plane does not
change. Available on i85x, i865G, i915GM, i945GM, i965GM, GM45, mobile Ironlake, and every Sandy Bridge, Ivy Bridge, Haswell and
Broadwell;
planes: Gen2/3 plane A only; Gen4 to Sandy Bridge A or B; Ivy Bridge A, B or C; Haswell/Broadwell plane A only (pipe A).

Constraints:

- Format XRGB8888 or XBGR8888; RGB565 and XRGB1555 also on Gen3/4 (not Gen2), RGB565 not on G4x. No per-pixel alpha.
- X-tiled framebuffer with a fence register (up to Sandy Bridge the fence gives the compressor its tiling geometry).
- Stride: Gen2/3 exactly 4096 or 8192 bytes; Gen4 2048 to 16384; G4x and later any.
- Rotation 0 only before G4x. No interlace. No double-wide pipe.
- Maximum source area including the panning offsets: 2048x1536 (Gen2 to Gen4), 4096x2048 (G4x to Sandy Bridge), 4096x4096 (Ivy Bridge
  to Broadwell).
- Haswell/Broadwell: the pixel rate must not exceed 95% of the CDCLK; enable FBC only on pipe A.

CFB stride (bytes, at 1:1) = plane stride in pixels × max(cpp, 4); CFB size = `min(height, limit_height) * cfb_stride`, divided by the
compression limit (1x, 2x, 4x; G4x only 1x); limit height 1536 (Gen2 to Gen4), 2048 (G4x to Haswell), 2560 (Broadwell). With 16-bit
formats the minimum limit is 2. Allocate the CFB 4 KiB aligned in stolen memory within the first 256 MiB of stolen memory on G4x and later
(4 GiB before), on Broadwell not in the last 8 MiB of stolen memory. Gen2 to Gen4 also need a 4 KiB line-length buffer (LLB). If the full
size does not fit, try 2x and 4x limits.

Gen2 to Gen4 (`0x3200` block):

| Register | Address | Content |
|---|---|---|
| `FBC_CFB_BASE` | `0x3200` | physical address of the CFB (stolen base + offset) |
| `FBC_LL_BASE` | `0x3204` | physical address of the LLB |
| `FBC_CONTROL` | `0x3208` | 31 enable; 30 periodic compression; 29:16 interval (in frames; the refresh rate); 15 stop on modification; 14 uncompressible; 13 C3 idle (i945GM); 12:5 CFB stride `(cfb_stride / limit) / 32 - 1` (Gen2) or `/ 64 - 1`; 3:0 fence number (Gen2/3) |
| `FBC_COMMAND` | `0x320C` | 0 compress |
| `FBC_STATUS` | `0x3210` | 31 compressing, 30 compressed, 28:0 line |
| `FBC_CONTROL2` | `0x3214` | Gen4: 4 fence double, 2 idle immediate, 1 CPU fence enable, 1:0 plane |
| `FBC_FENCE_OFF` | `0x3218` | Gen4: Y offset of the plane in the fence |
| `FBC_TAG(i)` | `0x3300 + 4 * i` | compression tags: clear `(1536 / 32) + 1` of them before enabling |

Activate: clear the tags; Gen4: `FBC_CONTROL2` = `FENCE_DBL | IDLE_IMM | plane` (| `CPU_FENCE_EN` with a fence) and `FBC_FENCE_OFF`
= the plane's Y offset inside the fence; `FBC_CONTROL` = `EN | PERIODIC | interval << 16 | stride | fence` (| `C3_IDLE` on i945GM), with
the interval set to the refresh rate. Deactivate:
clear enable; wait up to 10 ms for `FBC_STATUS` compressing to clear. Nuke (invalidate after a CPU or GPU write to the front buffer):
rewrite the plane's `DSPADDR` (Gen2/3) or `DSPSURF` (Gen4, G4x, Ironlake).

G4x (`DPFC`, same `0x3200` block): `DPFC_CB_BASE` `0x3200` = CFB offset in stolen memory; `DPFC_CONTROL` `0x3208`: 31 enable, 30 plane
(G4x), 29 fence enable, 25 persistent mode, 10 self-refresh enable (G4x), 9 SR exit disable, 7:6 limit (1x 0, 2x 1, 4x 2), 3:0 fence
number; `DPFC_FENCE_YOFF` `0x3218`. Activate: write the Y offset, then `DPFC_CONTROL` with the enable bit; deactivate: clear it. Status in
`DPFC_STATUS` `0x3210` bits 10:0 compressed segments.

Ironlake to Broadwell: the same layout at `0x43200` (`ILK_DPFC_CB_BASE`), `0x43208` (`ILK_DPFC_CONTROL`), `0x43210` (status),
`0x43214` (`ILK_DPFC_STATUS2`, Ivy Bridge+ segments 11:0), `0x43218` (`ILK_DPFC_FENCE_YOFF`), `0x43224` (`ILK_DPFC_CHICKEN`). Ivy Bridge
and later: plane select 30:29 (Ivy Bridge), fence enable bit 28, false colour bit 10. Sandy Bridge also needs the CPU fence in the GT:
`SNB_DPFC_CTL_SA` (`0x100100`) = bit 29 fence enable | fence number 4:0, `SNB_DPFC_CPU_FENCE_OFFSET` (`0x100104`) = Y offset. The GT
render-tracking registers (`ILK_FBC_RT_BASE` `0x2128`, `IVB_FBC_RT_BASE` `0x7020`) are not used by the reference driver: it
invalidates explicitly. Nuke on Sandy Bridge to Broadwell: write `MSG_FBC_REND_STATE` (`0x50380`) = `FBC_REND_NUKE` (bit 2), posting
read. The CFB base on Ironlake and later is the offset inside stolen memory (not a physical address).

### 12.21 Valleyview and Cherryview DPIO PHY lanes

The PHY registers are reached through the IOSF sideband (section 6.2) with the DPIO port; addresses per channel are in
[DisplayLegacy.Sideband.md](DisplayLegacy.Sideband.md). Channel 0 serves port B, channel 1 port C; Cherryview port D is channel 0 of the
second PHY.

Valleyview, before the PLL is enabled (DP and HDMI):

1. `VLV_PCS_DW0(ch)` = `DPIO_PCS_TX_LANE2_RESET | DPIO_PCS_TX_LANE1_RESET` (lanes in reset).
2. `VLV_PCS_DW1(ch)` = `DPIO_PCS_CLK_CRI_RXEB_EIOS_EN | DPIO_PCS_CLK_CRI_RXDIGFILTSG_EN | 1 << DPIO_PCS_CLK_DATAWIDTH_SHIFT |
   DPIO_PCS_CLK_SOFT_RESET`.
3. `VLV_PCS_DW12(ch)` = `0x00750F00`; `VLV_TX_DW11(ch)` = `0x00001500`; `VLV_TX_DW14(ch)` = `0x40400000`.

Valleyview, before the port is enabled: `VLV_PCS_DW8(ch)` = `DPIO_PCS_USEDCLKCHANNEL_OVRRIDE` | (pipe B: `DPIO_PCS_USEDCLKCHANNEL`) |
`0xC4`; `VLV_PCS_DW14(ch)` = `0x00760018`; `VLV_PCS_DW23(ch)` = `0x00400888`. On disable: `VLV_PCS_DW0(ch)` = 0, `VLV_PCS_DW1(ch)` =
`0x00E00060`.

Valleyview signal levels (`VLV_TX_DW5` = 0; `VLV_TX_DW4` = de-emphasis; `VLV_TX_DW2` = unique transition scale; `VLV_TX_DW3` =
`0x0C782040`; `VLV_PCS_DW11` = `0x00030000`; `VLV_PCS_DW9` = pre-emphasis; `VLV_TX_DW5` = `DPIO_TX_OCALINIT_EN`), DP values:

| Pre-emphasis | PCS_DW9 | Swing 0: TX_DW4 / TX_DW2 | Swing 1 | Swing 2 | Swing 3 |
|---|---|---|---|---|---|
| 0 | `0x0004000` | `0x2B405555` / `0x552AB83A` | `0x2B404040` / `0x5548B83A` | `0x2B245555` / `0x5560B83A` | `0x2B405555` / `0x5598DA3A` |
| 1 | `0x0002000` | `0x2B404040` / `0x5552B83A` | `0x2B404848` / `0x5580B83A` | `0x2B404040` / `0x55ADDA3A` | - |
| 2 | `0x0000000` | `0x2B305555` / `0x5570B83A` | `0x2B2B4040` / `0x55ADDA3A` | - | - |
| 3 | `0x0006000` | `0x1B405555` / `0x55ADDA3A` | - | - | - |

Lane ready: after enabling the port wait up to 1 s until the lane status bits report ready: ports B and C in `DPLL(A)` (port C's mask
shifted left by 4; mask `0xF` per port for four lanes), port D in `DPIO_PHY_STATUS` (`0x186240`).

Cherryview, before the PLL is enabled: for channel 0 used by pipe B force the common lane 2 power override on (`DISPLAY_PHY_CONTROL`,
section 7.7); power-gate unused lanes; assert the data lane soft reset; clock distribution: pipe A or C uses `CHV_CMN_DW5_CH0`
`CHV_BUFLEFTENA1_FORCE`/`CHV_BUFRIGHTENA1_FORCE`, pipe B uses `CHV_CMN_DW1_CH1` `CHV_BUFLEFTENA2_FORCE`/`CHV_BUFRIGHTENA2_FORCE`; set
`CHV_PCS_USEDCLKCHANNEL_OVRRIDE` and, for pipe B, `CHV_PCS_USEDCLKCHANNEL` in `VLV_PCS01_DW8` and `VLV_PCS23_DW8`, and for pipe B
`CHV_CMN_USEDCLKCHANNEL` in `CHV_CMN_DW19(ch)`. After the PLL is disabled: clear the clock distribution and the lane power override.

Cherryview, before the port is enabled: clear `DPIO_LANEDESKEW_STRAP_OVRD` in `VLV_PCS01_DW11` (and `PCS23` for more than 2 lanes);
`CHV_TX_DW14(ch, lane)` set `DPIO_UPAR_SHIFT` for every lane except lane 1 of a link and the only lane of a 1-lane link; stagger by port
clock: above 270000 → `0x18`, above 135000 → `0xD`, above 67500 → 7, above 33750 → 4, else 2; `VLV_PCS01_DW11` |=
`DPIO_TX2_STAGGER_MASK(0x1F)` (and `PCS23`); `VLV_PCS01_DW12` = `DPIO_LANESTAGGER_STRAP(stagger) | DPIO_LANESTAGGER_STRAP_OVRD |
DPIO_TX1_STAGGER_MASK(0x1F) | DPIO_TX1_STAGGER_MULT(6) | DPIO_TX2_STAGGER_MULT(0)`; `VLV_PCS23_DW12` the same with multipliers 7 and 5;
then deassert the data lane reset (`VLV_PCS_DW0` `DPIO_PCS_TX_LANE2_RESET | DPIO_PCS_TX_LANE1_RESET` set, `VLV_PCS_DW1`
`CHV_PCS_REQ_SOFTRESET_EN` set).

Cherryview signal levels (DP: de-emphasis / margin; HDMI uses 128 / 102):

| Pre-emphasis | Swing 0 | Swing 1 | Swing 2 | Swing 3 |
|---|---|---|---|---|
| 0 | 128 / 52 | 128 / 77 | 128 / 102 | 128 / 154 (unique transition scale) |
| 1 | 85 / 78 | 85 / 116 | 85 / 154 | - |
| 2 | 64 / 104 | 64 / 154 | - | - |
| 3 | 43 / 154 | - | - | - |

Programming: clear the swing calculation enables (`DPIO_SWING_CALC_INIT`, `DPIO_PCS_SWING_CALC_TX0_TX2`/`TX1_TX3` in
`VLV_PCS01_DW10`/`PCS23_DW10`) and set their de-emphasis field to 9.5 dB default; `VLV_TX_DW3` margin field 000; per lane write the
de-emphasis into `CHV_TX_DW4(ch, lane)` and the margin into `CHV_TX_DW2(ch, lane)` with `DPIO_UNIQ_TRANS_SCALE` = `0x9A`; set or clear
`DPIO_TX_UNIQ_TRANS_SCALE_EN` in `CHV_TX_DW3(ch, lane)`; set the swing calculation enables again. Register addresses and field masks:
companion file.

### 12.22 MIPI DSI (Valleyview, Cherryview)

Valleyview and Cherryview have a MIPI DSI controller with two ports, A and C (C is used for dual link). Its registers are MMIO at
`0x180000` + the offsets of [DisplayLegacy.Sideband.md](DisplayLegacy.Sideband.md): `MIPI_DEVICE_READY` at `0x18B000` (port A) and
`0x18B800` (port C), the other controller registers following at the same per-port distance of `0x800`; `VLV_MIPI_PORT_CTRL` is at
`0x1E1190` (A) and `0x1E1700` (C). The DSI PLL is in the CCK sideband unit (`CCK_REG_DSI_PLL_CONTROL` `0x48`,
`CCK_REG_DSI_PLL_DIVIDER` `0x4C`); the PHY compensation is in the FLISDSI unit. Panel parameters come from the VBT MIPI blocks
(section 8): lane count (VBT value + 1), pixel format, video or command mode, video transfer mode (non-burst with sync pulses,
non-burst with sync events, burst), dual link and pixel overlap, escape clock selection, timeouts, D-PHY timings and the MIPI sequence
block.

Pixel clock and burst ratio (all clocks in kHz):

- Start from the VBT panel mode clock. Dual link: halve it; for front/back dual link add `ceil(vtotal * pixel_overlap * 60 / 1000)`.
- Bit rate = `pclk * bpp / lane_count` (bpp 24 for RGB888, 18 for packed RGB666, 24 for loosely packed RGB666, 16 for RGB565).
- Burst mode: the VBT target burst frequency must not be below the bit rate (a value slightly below it within the fuzzy clock check is
  replaced by the bit rate; otherwise the mode is refused); `burst_mode_ratio = ceil(target * 100 / bitrate)` and
  `pclk = ceil(pclk * burst_mode_ratio / 100)`. Non-burst modes use a ratio of 100.

DSI PLL divider computation:

1. Target DSI clock = `round(pclk * bpp / lane_count)`; it must lie in 300000 to 1150000, else the mode is refused.
2. Valleyview: reference 25000, N = 1, M from 62 to 92. Cherryview: reference 100000, N = 4, M from 70 to 96. P from 2 to 6.
3. Search all M and P (M outer, P inner, stop at an exact match) for the smallest `|target - M * ref / (P * N)|`; ties keep the first.
4. `CCK_REG_DSI_PLL_CONTROL` value = `1 << (17 + P - 2)` (one-hot P1 post divider in bits 25:17) | `DSI_PLL_CLK_GATE_DSI0_DSIPLL`
   (bit 8, port A used) | `DSI_PLL_CLK_GATE_DSI1_DSIPLL` (bit 7, port C used) | `DSI_PLL_VCO_EN` (bit 31).
5. `CCK_REG_DSI_PLL_DIVIDER` value = `log2(N) << 16` | `LFSR(M)`, where the M divider is written as a 9-bit LFSR code from this
   table (index M - 62):

| M | Codes |
|---|---|
| 62 to 70 | 426, 469, 234, 373, 442, 221, 110, 311, 411 |
| 71 to 80 | 461, 486, 243, 377, 188, 350, 175, 343, 427, 213 |
| 81 to 90 | 106, 53, 282, 397, 454, 227, 113, 56, 284, 142 |
| 91 to 100 | 71, 35, 273, 136, 324, 418, 465, 488, 500, 506 |

6. Resulting pixel clock (used as the port clock, doubled for the pipe in dual link): `dsi_clock = M * ref / (P * N)`,
   `pclk = round(dsi_clock * lane_count / bpp)`.

DSI PLL enable (CCK sideband, section 6.2): write `CCK_REG_DSI_PLL_CONTROL` = 0; write the divider; write the control value without
`DSI_PLL_VCO_EN`; wait at least 0.5 us (the reference sleeps 10 to 50 us); write the control value with `DSI_PLL_VCO_EN`; poll
`DSI_PLL_LOCK` (bit 0) every 500 us for up to 20 ms. Disable: read the control register, clear `DSI_PLL_VCO_EN`, set
`DSI_PLL_LDO_GATE` (bit 30), write it back. The reference always disables and re-enables the PLL before an enable, because a PLL left
by the firmware may not lock otherwise.

D-PHY parameters (from the VBT `mipi_config` times in ns; `ui_den` = bit rate in kHz, `ui_num` = 1000000, `mul` = 2):

- `tlpx_ns` = 50, 100 or 200 for escape clock selection 0, 1 or 2; `lp_byte_clk = ceil(tlpx_ns * ui_den / (8 * ui_num))`.
- `ths_prepare_ns = max(ths_prepare, tclk_prepare)`; `prepare_cnt = ceil(ths_prepare_ns * ui_den / (ui_num * mul))`, at most `0x3F`.
- `exit_zero_cnt = ceil((ths_prepare_hszero - ths_prepare_ns) * ui_den / (ui_num * mul))`, plus 1 if it is below
  `55 * ui_den / ui_num` and that division has a remainder; at most `0x3F`.
- `clk_zero_cnt = ceil((tclk_prepare_clkzero - ths_prepare_ns) * ui_den / (ui_num * mul))`, at most `0xFF`.
- `trail_cnt = ceil(max(tclk_trail, ths_trail) * ui_den / (ui_num * mul))`, at most `0x1F`.
- `MIPI_DPHY_PARAM` = `exit_zero_cnt << 24 | trail_cnt << 16 | clk_zero_cnt << 8 | prepare_cnt`.
- Extra byte count: 2 for 1 or 2 lanes, 4 for 3 lanes, 3 for 4 lanes. `tlpx_ui = ceil(tlpx_ns * ui_den / ui_num)`.
- `MIPI_HIGH_LOW_SWITCH_COUNT` = `max(ceil((4 * tlpx_ui + prepare_cnt * 2 + exit_zero_cnt * 2 + 10) / 8),
  ceil((ths_trail + 2 * tlpx_ui) / 8))` + extra byte count. The reference mixes the ns value `ths_trail` into this UI formula
  as written.
- `MIPI_CLK_LANE_SWITCH_TIME_CNT` = `(ceil((4 * tlpx_ui + prepare_cnt * 2 + clk_zero_cnt * 2) / 8) + extra) << 16 |
  (ceil((2 * tlpx_ui + trail_cnt * 2 + 8) / 8) + extra)` (LP to HS in the high half, HS to LP in the low half).

Controller programming ("prepare", done with `MIPI_DEVICE_READY` off), for each used port:

1. `MIPI_CTRL(A)` escape clock divider (bits 6:5, shared by both ports) = 0 (divide by 1, 20 MHz); `MIPI_CTRL(port)` read request
   priority = high.
2. `MIPI_INTR_STAT` = `0xFFFFFFFF` (clear), `MIPI_INTR_EN` = `0xFFFFFFFF`.
3. `MIPI_DPHY_PARAM` as above; `MIPI_DPI_RESOLUTION` = `vdisplay << 16 | hdisplay` (per link: halved for dual link, plus the pixel
   overlap for front/back).
4. Timings: horizontal values in high-speed byte clocks, `txbyteclkhs(pixels) = ceil(ceil(pixels * bpp * burst_ratio / 800) /
   lane_count)`, per link (dual link halves hactive, hfp, hsync, hbp and adds the overlap to hactive): `MIPI_HACTIVE_AREA_COUNT`,
   `MIPI_HFP_COUNT`, `MIPI_HSYNC_PADDING_COUNT`, `MIPI_HBP_COUNT`; vertical values in lines: `MIPI_VFP_COUNT`,
   `MIPI_VSYNC_PADDING_COUNT`, `MIPI_VBP_COUNT`.
5. `MIPI_DSI_FUNC_PRG` = lane count (bits 2:0) | for command mode the virtual channel `<< 5` and `CMD_MODE_DATA_WIDTH_8_BIT`, for
   video mode the channel `<< 3` and the pixel format (RGB565 1, packed RGB666 2, RGB666 3, RGB888 4 in bits 10:7).
6. `MIPI_HS_TX_TIMEOUT` = `txbyteclkhs(htotal) + 1` in burst video mode, else `txbyteclkhs(vtotal * htotal) + 1`;
   `MIPI_LP_RX_TIMEOUT`, `MIPI_TURN_AROUND_TIMEOUT`, `MIPI_DEVICE_RESET_TIMER` from the VBT.
7. `MIPI_INIT_COUNT` = `txclkesc(100)` (20, 10 or 5 escape clocks per us for divider 1, 2, 4), then `MIPI_EOT_DISABLE` =
   `EOT_DISABLE` if the VBT disables EoT packets, plus `CLOCKSTOP` if it enables clock stop; then `MIPI_INIT_COUNT` = the VBT master
   init timer (the second write wins).
8. `MIPI_HIGH_LOW_SWITCH_COUNT`, `MIPI_LP_BYTECLK` = `lp_byte_clk`, `MIPI_DBI_BW_CTRL` = VBT DBI bandwidth timer,
   `MIPI_CLK_LANE_SWITCH_TIME_CNT` as above.
9. Video mode: `MIPI_VIDEO_MODE_FORMAT` = (`DISABLE_VIDEO_BTA` if the VBT disables BTA) | `IP_TG_CONFIG` |
   `RANDOM_DPI_DISPLAY_RESOLUTION` | the transfer mode (non-burst sync pulse, non-burst sync events, burst).

Enable sequence (before the pipe and planes are enabled):

1. Wait for the panel power cycle delay since the last power off.
2. DSI PLL off, then on (above). Set `DPOUNIT_CLOCK_GATE_DISABLE` (bit 11) in `VLV_DSPCLK_GATE_D` (`0x186200`); a gated DPO unit
   can stall the pipe.
3. Controller programming (above).
4. VBT sequences: power on, wait the VBT panel-on delay (VBT unit 100 us, divided by 10 to ms), deassert reset.
5. Device ready: FLISDSI register `0x04` = `0x0004` (compensation, needed after every power gate); band gap reset: FLISDSI `0x08` =
   1, `0x0F` = 5, `0x0F` = `0x25`, wait 150 us, `0x0F` = 0, `0x08` = 0. Then per port: `MIPI_DEVICE_READY` = `ULPS_STATE_ENTER`
   (`2 << 1`), wait 2.5 ms; set `LP_OUTPUT_HOLD` (bit 16) in `VLV_MIPI_PORT_CTRL(A)` (one bit for both ports), wait 1 ms;
   `ULPS_STATE_EXIT` (`1 << 1`), wait 2.5 ms; `DEVICE_READY` (bit 0), wait 2.5 ms. The lanes are now in LP-11.
6. VBT sequence "init OTP" (initial DCS commands in low-power mode).
7. Command mode: `MIPI_MAX_RETURN_PKT_SIZE` = 32; VBT sequences tear on and display on. Video mode: wait 20 ms; per port send the
   `TURN_ON` special packet; wait 100 ms; VBT display on; then enable the port: for front/back dual link program the pixel overlap
   (`VLV_CHICKEN_3` `0x1F040C`); per port clear the lane configuration and dual link mode fields of `VLV_MIPI_PORT_CTRL`, for dual
   link set `DUAL_LINK_MODE` = VBT dual link mode - 1 (bit 26) and the lane configuration `DUAL_LINK_A` (1) or, on pipe B,
   `DUAL_LINK_B` (2); set `DITHERING_ENABLE` (bit 25) unless the format is RGB888; set `DPI_ENABLE` (bit 31); posting read.
8. Backlight on (PWM or PMIC) and the VBT backlight-on sequence.

Special packet send: set `DPI_LP_MODE` (bit 6) for low-power, clear it for high speed; write `SPL_PKT_SENT_INTERRUPT` (bit 30) to
`MIPI_INTR_STAT`; write the command to `MIPI_DPI_CONTROL` (`TURN_ON` bit 1, `SHUTDOWN` bit 0); wait up to 100 ms for
`SPL_PKT_SENT_INTERRUPT`. The reference logs a timeout and goes on.

Disable sequence:

1. VBT backlight off, backlight off. Video mode: send `SHUTDOWN` in low-power mode on each port, wait 10 ms (the reference does this
   for every VBT version).
2. After the pipe is off: video mode: wait up to 100 ms for the four FIFO-empty bits of `MIPI_GEN_FIFO_STAT`, clear `DPI_ENABLE`
   (posting read), wait 2 to 5 ms.
3. Unprepare, per port: `MIPI_DEVICE_READY` = 0; escape clock divider back to the VBT value; `MIPI_EOT_DISABLE` = `CLOCKSTOP`; clear
   the video format field of `MIPI_DSI_FUNC_PRG`; `MIPI_DEVICE_READY` = 1.
4. Command mode: VBT tear off. VBT display off.
5. Clear device ready, per port: `DEVICE_READY | ULPS_STATE_ENTER`, wait 2 ms; `DEVICE_READY | ULPS_STATE_EXIT`, wait 2 ms;
   `DEVICE_READY | ULPS_STATE_ENTER`, wait 2 ms; for port A wait up to 30 ms for `AFE_LATCHOUT` (bit 17 of `VLV_MIPI_PORT_CTRL(A)`)
   to clear (clock lanes in LP-00; port C has no such bit); clear `LP_OUTPUT_HOLD`, wait 1 ms; `MIPI_DEVICE_READY` = 0, wait 2 ms.
6. DSI PLL off; clear `DPOUNIT_CLOCK_GATE_DISABLE`.
7. VBT assert reset, wait the VBT panel-off delay, VBT power off; record the power-off time for the power cycle delay.

Valleyview raises the minimum CDCLK to 320000 when a DSI output is active (section 7.5). The pipe reports the DSI PLL lock in
`TRANSCONF` bit 29 (Valleyview, pipe A). A driver without DSI support should leave a firmware-lit DSI panel as it is and not report
the output.

#### 12.22.1 VBT MIPI sequences

Sources: Linux `display/intel_dsi_vbt.c`, `display/intel_bios.c`, `display/intel_dsi_vbt_defs.h`. The block layout (block 53:
version byte, panel entries, sequence IDs, element encodings for sequence versions 1 to 3) is in
[DisplaySkylakeAndLater.md](DisplaySkylakeAndLater.md) section 8 ("Block 53 (MIPI sequences)"); it is the same VBT format.

Running one sequence:

1. Look up the sequence by ID in the panel's entry; a missing sequence is skipped (no error).
2. Skip the sequence ID byte, and on sequence version 3 or later the u32 size that follows.
3. Repeat until the element byte is 0 (end): read the element opcode; on version 3 or later read a u8 element size. Opcodes 1 to 6
   run the element below. On version 3, check that the element consumed exactly its size (stop the sequence if not) and skip
   unknown opcodes by their size; below version 3 an unknown opcode stops the sequence (its length is unknown).
4. Around the sequence: when the board has a panel-enable GPIO (below), set it before the power-on sequence and clear it after
   the power-off sequence; when it has a backlight-enable GPIO, set it before backlight on and clear it after backlight off.

Elements on Valleyview and Cherryview:

- **Send packet**: build a DSI packet from the data type and payload (short packets: header bytes = data type | virtual channel
  << 6, parameter 0, parameter 1; long packets: data type | channel << 6, word count low, word count high, then the payload) and
  send it through the generic FIFO of the chosen port (below) in LP mode (flags bit 0 clear) or HS mode. Supported types: generic
  short write with 0, 1 or 2 parameters, generic long write, DCS short write without and with one parameter, DCS long write.
  Read requests are not executed. After each packet wait (up to 100 ms) until the port's four FIFO-empty bits are set.
- **Delay**: u32 microseconds.
- **GPIO**: drive a SoC pad (section 12.22.2).
- **I2C** (version 2+): one I2C write to the 7-bit target address (u16 at +3) of the register byte (+5) followed by the payload
  (length at +6, data at +7), on a SoC I2C controller (the "designware" LPSS I2C of the SoC, not GMBUS). The VBT bus number (+2) is
  only a fallback: Linux searches the graphics device's ACPI `_CRS` for an `I2cSerialBus` resource with the same target address
  and uses the controller it names.
- **SPI** (version 3): not executed by the reference driver (skipped by its length at +5). See section 19.
- **PMIC** (version 3): read-modify-write of a PMIC register: `new = (old & ~mask) | (value & mask)` with the u16 I2C address
  at +1, u32 register at +3, u32 value at +7, u32 mask at +11 (byte 0 is reserved). With the Crystal Cove PMIC of Valleyview and
  Cherryview tablets the address must be `0x6E` (the PMIC itself); X-Powers AXP288 boards use address `0x34` and the access must
  hold the P-unit's I2C semaphore (the PMIC bus is shared with the P-unit; Linux `iosf_mbi_block_punit_i2c_access`); Whiskey Cove
  (Cherryview) takes the address as the high byte of a 16-bit register number (`address << 8 | register`, both at most `0xFF`);
  Dollar Cove TI expects `0x5E`. Sources: Linux `drivers/acpi/pmic/intel_pmic*.c`.

Fix-up (Linux `vlv_fixup_mipi_sequences`): for video-mode panels with sequence version 1 or 2 that have init-OTP and assert-reset
sequences but no deassert-reset sequence, the init-OTP sequence starts with the GPIO/delay steps that deassert reset. Walk the
init-OTP elements from the start (delay = 5 bytes, GPIO = 3 bytes, anything else ends the scan without a fix-up); at the first
send-packet element, if it is not the first element, split there: the part before it becomes the deassert-reset sequence and the
rest the init-OTP sequence. Deassert reset must run before the device-ready step of the enable sequence.

#### 12.22.2 VBT GPIO element on Valleyview and Cherryview

Sources: Linux `display/intel_dsi_vbt.c`, `drivers/pinctrl/intel/pinctrl-baytrail.c`, `pinctrl-cherryview.c`. The pin tables are in
[DisplayLegacy.Gpio.md](DisplayLegacy.Gpio.md).

Element layout: sequence version 1-2: GPIO number, value byte (bit 0 level; version 2: bits 2:1 source); version 3 and later: GPIO
index, GPIO number, value byte (bit 0 level).

- **Valleyview**: the GPIO number is a pin of the north-core (NC) community, ACPI `INT33FC` with `_UID` 2 (second instance, Linux
  name `INT33FC:01`), whose MMIO base is in its `_CRS`. On version 1-2, source 1 (the south-core community) is not supported by
  the reference and is ignored, source 2 and above are unknown and ignored. Pad = base + pad offset x 16 from the companion's
  table 1. Programming: make sure `CONF0` bits 2:0 (function) are 0, the GPIO function on the NC community (the reference rewrites
  a wrong value); then one write of `VAL` (pad + 8) = `VAL` with bits 2:1 cleared (both input and output buffers enabled; the
  bits are active low) and bit 0 = level.
- **Cherryview**: version 3 and later: GPIO number 0 to 72 = North community (`INT33FF` `_UID` 2, Linux `INT33FF:01`), pin =
  number; 73 to 99 = East (`_UID` 3, `INT33FF:02`), pin = number - 73; 100 to 197 = Southwest (`_UID` 1, `INT33FF:00`), pin = number - 100; 198 and
  above = Southeast (`_UID` 4, `INT33FF:03`), pin = number - 198 (the reference is unsure whether the last numbers up to 255 belong to
  Southeast). Version 2: source must be 0 and the number below 73 (North only). Pad registers: `PADCTRL0` at base + `0x4400` +
  `0x400` x (pin / 15) + 8 x (pin % 15), `PADCTRL1` at +4. Programming: if `PADCTRL1` bit 31 (configuration lock) is set, the pad
  can only be used if `PADCTRL0` bit 15 (GPIO enable) is already set; otherwise clear the pad's interrupt triggering, set
  `PADCTRL0` bit 15 (a pad in Hi-Z mode, bits 10:8 = 3, becomes input 2 first). Then set the level in `PADCTRL0` bit 1 (TX state)
  and set bits 10:8 to 1 (GPO, output only).

Boards with panel control outside the VBT sequences (Linux `intel_dsi_vbt_gpio_init`), chosen by the VBT MIPI configuration's
backlight-control field `pwm_blc`:

| `pwm_blc` | Platform | Panel enable | Backlight enable | Backlight PWM |
|---|---|---|---|---|
| PMIC | Valleyview, Cherryview | Crystal Cove virtual GPIO 94 (`0x5E`) = PMIC register `GPIOPANELCTL` `0x52` bit 0 | none | PMIC PWM (below) |
| SoC | Valleyview | NC pin 11 (`PANEL1_BKLTCTL` pad) | NC pin 10 (`PANEL1_BKLTEN`) | SoC LPSS PWM 0 (below); its pin must be switched from GPIO to the PWM function (pin group `pwm0_grp` of `INT33FC:00`, the south-core community) |
| SoC | Cherryview | none | none | SoC LPSS PWM (below) |

At driver load the GPIOs are taken over in the state matching whether the firmware left the panel on.

#### 12.22.3 DSI panel backlight

Selected by the VBT backlight type of the panel (section 12.17.1 lists the type values):

- **PMIC PWM (Crystal Cove)** (Linux `drivers/pwm/pwm-crc.c`): PMIC registers over its I2C address `0x6E`: `PWM0_CLK_DIV` `0x4B`
  (bit 7 output enable, bits 6:0 divider - 1), `PWM0_DUTY_CYCLE` `0x4E` (0 to 255), `BACKLIGHT_EN` `0x51` (1 on, 0 off). Base clock
  6 MHz; period = divider x 256 / 6 MHz, so the longest period is 5461334 ns (183 Hz) and the divider for a period is
  `6 * period_ns / 256000` minus 1 (0 stays 0). Only normal polarity. Enable from off: write the duty (`duty_ns * 255 / period_ns`),
  write `PWM0_CLK_DIV` = divider | bit 7, then `BACKLIGHT_EN` = 1. Changing the period while on: write `PWM0_CLK_DIV` = 0 first,
  then the new value with bit 7. Disable: `BACKLIGHT_EN` = 0, then `PWM0_CLK_DIV` without bit 7. The display driver uses a period of
  1 s / VBT PWM frequency and a level in percent (VBT minimum to 100), inverted if the VBT says so.
- **SoC LPSS PWM** (Linux `drivers/pwm/pwm-lpss.c`): a separate SoC device (ACPI `80860F09` on Valleyview, `80862288` on
  Cherryview, from Linux `pwm-lpss-platform.c`), one register `PWM` at offset 0: bit 31 enable, bit 30 software update, bits
  23:8 base unit (16 bits), bits 7:0 on-time divider. Input clock 25 MHz (Valleyview) or 19.2 MHz (Cherryview).
  `base_unit = clamp(round(65536 * freq_hz / clock), 1, 65535)`; `on_time_div = 255 - 255 * duty / period`. Programming: if bit
  30 is still set, do not write (the PWM can freeze); write the new base unit and divider, write again with bit 30, set bit 31,
  then wait (40 us polls, up to 500 ms) until bit 30 clears. On Cherryview firmware AML may also touch the register.
- **DSI DCS** (Linux `display/intel_dsi_dcs_backlight.c`): maximum level 255, or `2^n - 1` when the VBT brightness precision `n` is
  above 8. Enable, on each backlight port of the VBT (`dl_dcs_backlight_ports`, or the DSI port): read DCS `0x54`
  (`GET_CONTROL_DISPLAY`) and write `0x53` (`WRITE_CONTROL_DISPLAY`) with bits 5 (brightness control block), 3 (display dimming)
  and 2 (backlight) set; on each CABC port write `0x55` (`WRITE_POWER_SAVE`) = 2 (medium); then set the level. Level: DCS `0x51`
  (`SET_DISPLAY_BRIGHTNESS`) in HS mode with 1 byte, or 2 bytes most significant first when the maximum is above 255. Disable:
  level 0, `0x55` = 0 on the CABC ports, and `0x53` with bits 5, 3 and 2 cleared. Reading the level uses DCS `0x52`, which needs a
  DSI read (below).
- **Display PWM**: the Valleyview/Cherryview per-pipe PWM of section 12.17 is used for other backlight types.

#### 12.22.4 Generic packet FIFO

Sources: Linux `display/vlv_dsi.c`, `display/vlv_dsi_regs.h`. Per port (port C at +`0x800`), offsets from `0x180000`:
`MIPI_LP_GEN_DATA` `0xB064`, `MIPI_HS_GEN_DATA` `0xB068`, `MIPI_LP_GEN_CTRL` `0xB06C`, `MIPI_HS_GEN_CTRL` `0xB070`,
`MIPI_GEN_FIFO_STAT` `0xB074` (bits 26 LP control FIFO empty, 24 LP control full, 18 HS control empty, 16 HS control full, 10 LP
data empty, 8 LP data full, 2 HS data empty, 0 HS data full), `MIPI_INTR_STAT` `0xB004` (bit 29 `GEN_READ_DATA_AVAIL`).

Sending (pick the LP or HS register pair):

1. Long packet: wait up to 50 ms until the data FIFO is not full, then write the payload in 32-bit words, little-endian, the last
   word zero-padded.
2. For a read request write bit 29 to `MIPI_INTR_STAT` (clear).
3. Wait up to 50 ms until the control FIFO is not full; write the control register = header byte 2 << 16 | byte 1 << 8 | byte 0
   (data type 5:0, virtual channel 7:6, then the two parameters or the word count).
4. Read request: wait up to 50 ms for `GEN_READ_DATA_AVAIL`, then read the reply from the same data register, 4 bytes per read.

Reads are used only for the DCS backlight; the VBT sequences never read. Command-mode frame transfer registers (field layout
from Linux `vlv_dsi_regs.h`; port C at +`0x800`): `MIPI_DATA_ADDRESS` `0xB108` (bits 31:5 memory address, bit 0 data valid),
`MIPI_DATA_LENGTH` `0xB10C` (bits 19:0 length), `MIPI_COMMAND_ADDRESS` `0xB110` (bits 31:5 memory address, bit 2 automatic
power gating enable, bit 1 `MEMORY_WRITE_DATA_FROM_PIPE_RENDERING`, bit 0 command valid), `MIPI_COMMAND_LENGTH` `0xB114` (four
8-bit lengths, command n in bits 8n+7:8n), `MIPI_READ_DATA_RETURN0..7` `0xB118` + 4n. The reference driver never writes them, so
the sequence that refreshes a command-mode panel's frame memory from the pipe through them is not documented here (section 19).

### 12.23 Panel self refresh (Haswell, Broadwell)

Sources: Linux `display/intel_psr.c`, `display/intel_psr_regs.h`, `display/intel_display_clock_gating.c`. The sink side (DPCD
capability bytes `0x070`/`0x071`, setup time, sync latency, `DP_PSR_EN_CFG`) is shared with later parts and described in
[DisplaySkylakeAndLater.md](DisplaySkylakeAndLater.md) section 12.11.2; only PSR1 exists here (no PSR2, no Panel Replay).

Availability: only on the eDP panel of DDI A; the setup time in lines must fit in `vtotal - vdisplay - 1` lines; never with VRR
(none here). The VBT PSR block gives the full-link (link standby) choice, idle frames and the TP1 and TP2/TP3 wake-up times.

Registers (Haswell at fixed addresses; Broadwell in the eDP transcoder's block):

| Register | Haswell | Broadwell | Fields |
|---|---|---|---|
| `SRD_CTL` / `EDP_PSR_CTL` | `0x64800` | `0x6F800` | 31 enable; 30 single frame update (Broadwell); 29 restore PSR-active context (hardware owned: preserve on writes); 27 link standby; 26:25 minimum link entry time (0 = 8 lines, 1 = 4, 2 = 2, 3 = 0); 24:20 maximum sleep time; 12 skip AUX on exit; 11 training pattern on exit (0 TP1 then TP2, 1 TP1 then TP3); 10 CRC enable (Broadwell); 9:8 TP2/TP3 time (0 = 500 us, 1 = 100 us, 2 = 2500 us, 3 = 0); 5:4 TP1 time (same encoding); 3:0 idle frames before entry |
| `SRD_AUX_CTL` | `0x64810` | `0x6F810` | AUX control used by the hardware on exit |
| `SRD_AUX_DATA(i)` | `0x64814 + 4i`, i = 0..4 | `0x6F814 + 4i` | the AUX message the hardware sends on exit |
| `SRD_STATUS` | `0x64840` | `0x6F840` | 31:29 state (0 idle, 1 SRDONACK, 2 SRDENT, 3 BUFOFF, 4 BUFON, 5 AUXACK, 6 SRDOFFACK); other fields counters |
| `SRD_PERF_CNT` | `0x64844` | `0x6F844` | residency counter |
| `SRD_DEBUG` / `EDP_PSR_DEBUG` | `0x64860` | `0x6F860` | masks of exit events: 28 max sleep, 27 LPSP, 26 MEMUP, 25 HPD, 24 FBC modify, 23 primary flip (Haswell), 22 HDCP enable, 21 sprite enable (Haswell), 20 cursor move (Haswell), 19 vblank/vsync interrupt (Haswell), 18 DPST phase-in (Haswell), 17 KVMR session enable, 16 display register write, 2 RFB update sent (Broadwell), 1 entry completion |
| `EDP_PSR_IMR` / `EDP_PSR_IIR` | `0x64834` / `0x64838` | same | eDP transcoder at shift 0: bit 2 error, 1 post-exit, 0 pre-entry |

Broadwell PRM facts (Volume 2c `SRD_CTL`, `SRD_IIR`; Volume 11 "SRD"; Volume 14 "Workarounds"), which Linux follows except
where noted:

- The PRM marks `SRD_CTL` bits 26:25, 12 and 10 reserved on Broadwell; Linux writes the minimum link entry time (26:25) only on
  Haswell and never sets bit 12 here, but always sets bit 10 (CRC enable) on Broadwell; the two sources disagree on bit 10 and
  this document follows Linux.
- Maximum sleep time is in steps of about 1/8 s (default 1; all ones is about 3.875 s); 0 is invalid. Bit 27 (link standby) is
  ignored by transcoders A to C. Only the enable bit (31) and single frame update (30) may change while SRD is enabled.
- SRD must not be enabled when the sink's PSR setup time (DPCD `0x071`) exceeds the vertical blank minus one line, nor together
  with interlacing, black frame insertion or audio on the same transcoder. Linux does not check the audio restriction.
- Before enabling SRD and while it is on: `0x42080` (`CHICKEN_PAR1_1`) bit 15 and `0x420B0`/`0x420B4`/`0x420B8`
  (`CHICKEN_PIPESL_1` of pipes A to C) bit 0 set (section 7.2).
- Single frame update (bit 30): mask register-write exit events (`EDP_PSR_DEBUG` bit 16) while it is used; when sprites are used
  with it, mask the sprite enable in `PIPE_MISC`; with vblank or vsync interrupts, mask them in `PIPE_MISC` (workaround
  `WaMaskVBIduringSFU`: `PIPE_MISC` bit 20). Linux does not use single frame update on these parts.
- Enable order: FBC host and render tracking configured (FBC itself need not be on), the eDP transcoder's VSC DIP written for PSR,
  then `SRD_CTL`. Disable: clear the enable and wait for `SRD_STATUS` idle, which takes up to one frame plus up to 6 ms of exit
  training plus up to 1.5 ms of AUX handshake.
- eDP workaround: package C6 entered with the display power well off can make eDP link training fail; write the maximum sleep time
  to 0 in `SRD_CTL` of the eDP transcoder before eDP link training and restore it after `TRANSCONF` of the eDP transcoder is
  enabled.
- `SRD_IMR`/`SRD_IIR` (`0x64834`/`0x64838`, Linux `EDP_PSR_IMR`/`EDP_PSR_IIR`) hold the PSR interrupt bits.

The PSR interrupt reaches the CPU through `DE_IIR` bit 19 (`DE_EDP_PSR_INT_HSW`) on Haswell and `GEN8_DE_MISC_IIR` bit 19 on
Broadwell (section 14). On Broadwell the per-pipe exit masks for planes, cursor and vblank are in `PIPE_MISC` (bits 23 primary
flip, 22 sprite enable, 21 cursor move, 20 vblank/vsync interrupt), not in `EDP_PSR_DEBUG`.

One-time setup (section 7.2): `CHICKEN_PAR1_1` bit 15 (`HSW_MASK_VBL_TO_PIPE_IN_SRD`), and per pipe `CHICKEN_PIPESL_1` bit 15
(Haswell) or bit 0 (Broadwell) to let vblank reach the registers during self refresh.

Enable (after the pipe and planes run):

1. Sink: `DP_PSR_EN_CFG` (DPCD `0x170`) = "main link active" (bit 1) when link standby is used, | CRC verification (bit 2) on
   Broadwell; write it, then write it again with bit 0 (enable).
2. Exit AUX message (`hsw_psr_setup_aux`): the hardware sends one native AUX write of `DP_SET_POWER` (DPCD `0x600`) = 1 (D0) on
   exit. Write the 5 bytes `0x80`, `0x06`, `0x00`, `0x00` (length - 1), `0x01` into `SRD_AUX_DATA` packed big-endian (byte 0 in
   bits 31:24 of the first register; the reference packs with its AUX data helper), then `SRD_AUX_CTL` = the port's normal AUX
   control value (section 12.7) limited to the timeout, message size (5), precharge and bit-clock-2x divider fields.
3. `SRD_DEBUG`/`EDP_PSR_DEBUG` = HPD | MEMUP | MAX_SLEEP masks, plus LPSP on Broadwell and on Haswell ULT only (the reference
   leaves LPSP unmasked on other Haswell parts because external displays flickered), plus on Haswell the sprite-enable mask.
4. Unmask the PSR interrupts in `EDP_PSR_IMR` if wanted.
5. Activate: `SRD_CTL` = enable | idle frames | maximum sleep time `0x1F` | (Haswell) minimum link entry time 8 lines | link
   standby (if used) | TP1 time | TP2/TP3 time | training pattern select (TP3 when both source and sink support TPS3) | (Broadwell)
   CRC enable, preserving bit 29.
   - Idle frames = max(6, VBT idle frames, sink sync latency + 1), at most 15.
   - TP times from the VBT wake-up times in us: 0 -> code 3, up to 100 -> 1, up to 500 -> 0, above -> 2.
   - Workaround 0479 (Haswell, Broadwell): TP1 and TP2/TP3 must not both be skipped: if both VBT times are 0, use 100 us for
     TP2/TP3. Linux ORs the 100 us code (1) into a field that already holds the 0 us code (3), so its written value stays 3; the
     intended setting, which this document follows, is code 1 (100 us).

Exit and re-entry: the hardware leaves self refresh on the unmasked events. To force an exit after a front-buffer change, write
`CURSURFLIVE(pipe)` (any value; the reference writes 0), or deactivate: clear bit 31 of `SRD_CTL` and wait up to 2 s for
`SRD_STATUS` bits 31:29 to read 0 before changing the configuration. Disable: deactivate, wait for idle, then write
`DP_PSR_EN_CFG` = 0.

### 12.24 DisplayPort MST (Haswell, Broadwell)

Sources: Linux `display/intel_dp_mst.c`, `display/intel_ddi.c`, `display/intel_display_regs.h`. The general model (master
transcoder, payload table, PBN/time slots, ACT) is in [DisplaySkylakeAndLater.md](DisplaySkylakeAndLater.md) section 12.5.5; this
section lists what differs on Haswell and Broadwell.

- Ports B, C, D only (not eDP, not port A, not port E). Up to 3 streams (one per pipe) on one port.
- `DP_TP_CTL(port)` bit 27 selects MST mode (set before link training) and bit 25 forces an ACT.
- `DP_TP_STATUS(port)` (`0x64044 + 0x100 * port`): 25 idle done, 24 ACT sent (write 1 to clear), 23 MST mode active, 17:16 streams
  enabled (bit 18 must be zero on Haswell), 12 autotrain done, payload mapping VC2 9:8, VC1 5:4, VC0 1:0.
- Each stream transcoder's `TRANS_DDI_FUNC_CTL` uses mode 3 (DP MST) and the shared port; `TRANS_CLK_SEL` of every stream
  transcoder selects the port clock.

Per-stream enable:

1. First stream only: sink `DP_SET_POWER` = D0, then the normal DDI port enable of section 12.8 with `DP_TP_CTL` MST mode set
   (link training as for SST).
2. Allocate the stream's time slots in the sink's payload table (DisplayPort standard sideband and DPCD `0x1C0`..`0x1C2` writes,
   part 1).
3. `TRANS_CLK_SEL(transcoder)` = the port; program the transcoder timing, M/N (computed with the MST data rate) and MSA.
4. `TRANS_DDI_FUNC_CTL` with enable; write `DP_TP_STATUS` bit 24 to clear ACT sent; set `TRANS_DDI_FUNC_CTL` bit 8
   (`DP_VC_PAYLOAD_ALLOC`); wait up to 1 ms for ACT sent; check the sink's payload table update status (DPCD `0x2C0` bit 1 "ACT
   handled"); finish the sink payload (part 2); enable `TRANSCONF`.

Per-stream disable: disable `TRANSCONF` (wait for the pipe to stop); remove the payload in the sink (part 1); clear ACT sent;
clear `DP_VC_PAYLOAD_ALLOC`; wait for ACT sent; payload removal part 2; disable `TRANS_DDI_FUNC_CTL`; panel fitter off;
`TRANS_CLK_SEL` = none. The last stream then disables the port as for SST.

### 12.25 HD audio (G4x to Broadwell, Valleyview, Cherryview)

Sources: Linux `display/intel_audio.c`, `display/intel_audio_regs.h`; igt `tools/intel_audio_dump.c` (field names of registers
Linux does not decode). The HD-audio controller and codec are outside the display engine; the display side enables audio on the
port, tells the codec that a sink is present with its ELD, and sets the audio clock recovery values. The N/CTS tables for HDMI
are the same as in [DisplaySkylakeAndLater.md](DisplaySkylakeAndLater.md) section 12.16.7.

Port bits: HDMI `SDVO/HDMI` port bit 6 (audio enable, section 12.12); DP port `DP_AUDIO_OUTPUT_ENABLE` (bit 6, section 12.6); DDI
ports use the transcoder registers below. Audio needs CDCLK constraints of section 7.5.

`AUD_CONFIG` (all generations, per pipe or transcoder): 29 N value index (1 = DP, hardware M/N; 0 = HDMI), 28 N programming enable,
27:20 N bits 19:12, 19:16 HDMI pixel clock index, 15:4 N bits 11:0, 3 disable N/CTS. Pixel clock index: 0 = 25.175 MHz, 1 =
25.2 (default), 2 = 27, 3 = 27.027, 4 = 54, 5 = 54.054, 6 = 74.176, 7 = 74.25, 8 = 148.352, 9 = 148.5, 10 = 296.703, 11 = 297, 12
= 593.407, 13 = 594 MHz; a clock not in the list, and on these generations any clock above 148.5 MHz, uses index 1.

**G4x** (one audio function): `G4X_AUD_CNTL_ST` `0x620B4`: 14 ELD valid, 13:9 ELD buffer size in dwords (read only), 8:5 ELD write
address, 4 ELD acknowledge; `G4X_HDMIW_HDMIEDID` `0x6210C`: ELD data port (each write advances the address).
- Enable: wait a vblank; clear bit 14 and the address; write the ELD dwords (little-endian) to the data port, then zeros up to the
  buffer size; set bit 14.
- Disable: clear bit 14; wait two vblanks.

**Ironlake (IBX), Cougar Point/Panther Point (CPT, PPT) and Valleyview/Cherryview**, per pipe (B at +`0x100`):

| Register | IBX | CPT/PPT | Valleyview/Cherryview |
|---|---|---|---|
| `AUD_CFG(pipe)` | `0xE2000` | `0xE5000` | `0x1E2000` |
| `HDMIW_HDMIEDID(pipe)` | `0xE2050` | `0xE5050` | `0x1E2050` |
| `AUD_CNTL_ST(pipe)` (14:10 buffer size, 9:5 address, 4 ack) | `0xE20B4` | `0xE50B4` | `0x1E20B4` |
| `AUD_CNTL_ST2` (one register; port B/C/D at 4 bits each: bit `4 * (port - 1)` ELD valid, `+1` CP ready) | `0xE20C0` | `0xE50C0` | `0x1E20C0` |

- Enable (HDMI or DP port B to D; port A has no audio): wait a vblank; clear the port's ELD valid; `AUD_CFG` = (`AUD_CFG` with bits
  29, 28 and 19:16 cleared) | bit 29 for DP, or the pixel clock index for HDMI.
- Disable: `AUD_CFG` with bits 29, 27:20 and 15:4 cleared, then bit 28 set and (DP) bit 29 set; clear the port's ELD valid; wait two
  vblanks.

**Haswell, Broadwell**, per transcoder A to C (B at +`0x100`):

| Register | Address (A) | Fields |
|---|---|---|
| `HSW_AUD_CFG` | `0x65000` | as `AUD_CONFIG` above |
| `HSW_AUD_MISC_CTRL` | `0x65010` | |
| `HSW_AUD_M_CTS_ENABLE` | `0x65028` | 21 M value index, 20 M programming enable, 19:0 M |
| `HSW_AUD_EDID_DATA` | `0x65050` | ELD data port |
| `HSW_AUD_DIP_ELD_CTRL` | `0x650B4` | 30:29 DIP port select, 24:21 DIP type enables, 20:18 DIP buffer index, 17:16 DIP transmit frequency, 14:10 ELD buffer size, 4 ELD acknowledge (igt `tools/intel_audio_dump.c`; igt does not decode an ELD address field here, the 9:5 address of the IBX/CPT/VLV `AUD_CNTL_ST` is the likely counterpart but no source confirms it) |
| `HSW_AUD_PIPE_CONV_CFG` | `0x6507C` | |
| `AUD_DIG_CNVT` | `0x65080` | 1:0 DIP port select |
| `HSW_AUD_PIN_ELD_CP_VLD` | `0x650C0` (one register) | per transcoder 4 bits at `4 * transcoder`: +3 inactive, +2 output enable (presence detect), +1 CP ready, +0 ELD valid |

- Enable: set the transcoder's output-enable bit in `HSW_AUD_PIN_ELD_CP_VLD`; wait a vblank; clear its ELD-valid bit; then DP:
  `HSW_AUD_CFG` with bits 29, 19:16, 27:20, 15:4 and 28 cleared, then bit 29 set (hardware computes Maud/Naud). HDMI: clear bits 29,
  19:16 and 28, set the pixel clock index; if the HDMI N table has an entry for this TMDS clock and the sample rate, write N into
  27:20/15:4 and set bit 28; then clear bits 20 and 21 of `HSW_AUD_M_CTS_ENABLE` (hardware CTS).
- Disable: `HSW_AUD_CFG` with bits 29, 27:20 and 15:4 cleared, bit 28 set, bit 29 set for DP; clear ELD valid; wait two vblanks;
  clear output enable.
- The sample rate of a stream is known only to the audio driver; it is passed to the display side so that the HDMI N value can be
  chosen (Linux: through its audio component), and the HDMI N is re-programmed when the rate changes.

ELD delivery: on G4x the ELD is written into the hardware buffer. On Ironlake and later Linux leaves the hardware ELD buffer alone
and hands the ELD to its HD-audio driver directly (the "audio component"), together with the port and pipe; the HD-audio codec
driver then sets ELD valid / presence through its own codec verbs. An operating system whose display and audio drivers share
memory can do the same.

Hardware ELD buffer on Broadwell (Broadwell PRM Volume 2c `AUD_DIP_ELD_CTRL_ST`, `AUD_EDID_DATA`; Volume 11 "Audio Programming
Sequence" and the codec's "F2Fh: Get ELD Data" verb), for a codec driver that reads the ELD with the HD-audio verb instead of
receiving it from the display driver:

- `HSW_AUD_DIP_ELD_CTRL` (`AUD_DIP_ELD_CTRL_ST`, reset value `0x00005400`): 14:10 ELD buffer size in dwords (read only, 21 =
  84 bytes), 9:5 ELD access address (dword index, takes effect at once, auto-increments on each data access), 4 ELD acknowledge
  (set by the audio driver after it has read the ELD), 3:0 DIP access address. The PRM gives the address wrap point as `0x1F` in
  this register and as `0xF` in the `AUD_EDID_DATA` description, and limits the data written to 48 bytes there although the buffer
  is 84 bytes; write no more than the buffer size and never rely on wrapping.
- Write: clear the transcoder's ELD-valid bit in `HSW_AUD_PIN_ELD_CP_VLD`; write the access address (bits 9:5) = 0; write the ELD
  one whole dword at a time to `HSW_AUD_EDID_DATA` (ELD byte 0 in bits 7:0, as Linux packs it for the G4x buffer; the PRM does not
  state the byte order; the address advances by itself); set
  ELD valid. The codec re-checks the valid bit on every byte it reads, so the display driver may rewrite the ELD at any time. Read
  back the same way with reads of `HSW_AUD_EDID_DATA`. The buffer is not cleared when ELD valid is cleared.
- Codec enable order (Volume 11): presence detect (output enable) on, wait one vblank, load the ELD and set ELD valid, then
  `AUD_CONFIG` (bit 29 by port type, bit 28 cleared, N only if a non-default N is needed), then sample fabrication
  (`HSW_AUD_MISC_CTRL` bit 2) if wanted. Disable order: sample fabrication off; `AUD_CONFIG` bit 29 by port type, bit 28 set, N
  fields 0; ELD valid off; wait two vblanks; optionally presence detect off. The audio controller side (HD-audio verbs `706`
  stream ID, `732` infoframe transmission, `70D` digital enable) runs after the codec enable and before the codec disable.
  Linux follows this order; it differs only in setting bit 28 when it programs an N value from its HDMI table.

Haswell uses the same registers in Linux; no Haswell PRM could be read. The Ironlake to Ivy Bridge and Valleyview/Cherryview
buffers (`AUD_CNTL_ST`: 14:10 size, 9:5 address, 4 acknowledge; `HDMIW_HDMIEDID` data) have the same fields, and Linux's G4x code
uses the G4x equivalent this way, but no source describes the write procedure for those parts (section 19).

### 12.26 HDCP (Haswell, Broadwell)

Linux enables HDCP only from display version 9 (`has_hdcp` is set first in the Skylake device description), so it never
authenticates a link on these parts. Two facts it does state for Haswell and Broadwell: the display loads the HDCP 1.4 key from
fuses by itself when the display comes out of reset (software cannot trigger a load; if `HDCP_KEY_STATUS` does not show "load
done", the key is unusable), and key loading depends on the global power well rather than Skylake's power well 1. The Skylake
HDCP 1.4 procedure is in [DisplaySkylakeAndLater.md](DisplaySkylakeAndLater.md) section 12.14; whether its per-DDI register blocks
apply unchanged to Haswell and Broadwell is not confirmed by any available source (section 19).

## 13. Video and other engines

The display engine has no video decoder or encoder; those belong to the GT (see the generation documents). The parts of the display
block that serve video playback are:

- The sprite planes (section 5.3), which scan out YUV 4:2:2 packed surfaces with colour conversion and (Ironlake to Broadwell)
  scaling. These are the normal way to show video from Gen4/G4x (video sprite on Ironlake) onward.
- The legacy overlay of Gen2 and Gen3 (and i965, which still has it): a scaled YUV plane driven by a register image in memory
  (`OVADD` `0x30000` points to it; `DOVSTA` `0x30008` status; the `MI_OVERLAY_FLIP` command of the render ring loads a new image).
  Programming is in section 5.3.1.
- MIPI DSI on Valleyview/Cherryview (section 12.22).
- HD audio: from G4x, Ironlake on, the display codec receives the ELD (EDID-like data of the sink) and audio is embedded in HDMI or DP
  data islands (`HDMI_AUDIO_ENABLE`, `DP_AUDIO_OUTPUT_ENABLE`). The display-side programming (`AUD_CONFIG`, `AUD_CNTL_ST`, ELD,
  N/CTS) is in section 12.25.

## 14. Interrupts

All display interrupts arrive on the one interrupt of the graphics device (legacy INTx, or MSI, which the parts support). Each source
group has the classic four registers: ISR (live state), IMR (mask: 1 = masked), IIR (latched; write 1 to clear), IER (enable). An event
reaches the IIR only if it is not masked; IER gates the latched bit to the interrupt line.

### 14.1 Gen2 to G4x

`GEN2_IER` `0x20A0`, `GEN2_IIR` `0x20A4`, `GEN2_IMR` `0x20A8`, `GEN2_ISR` `0x20AC`; error registers `EIR` `0x20B0`, `EMR` `0x20B4`.
Display bits of `IIR`:

| Bit | Meaning |
|---|---|
| 17 | `I915_DISPLAY_PORT_INTERRUPT`: an event in `PORT_HOTPLUG_STAT` (hotplug, G4x DP AUX done) |
| 15 | master error (read `EIR`) |
| 11, 10 | plane A, B flip pending (Gen2/3 `MI_DISPLAY_FLIP` style flips) |
| 7, 5 | pipe A, B vblank (Gen2/Gen3 direct bits) |
| 6, 4 | pipe A, B event: a `PIPESTAT(pipe)` bit is set |
| 0 | `I915_ASLE_INTERRUPT`: ACPI/OpRegion backlight request (mobile) |

`PIPESTAT(pipe)` (`0x70024`, `0x71024`): status in bits 15:0, the matching enable in bits 31:16 (enable of status bit n is bit n + 16),
except bit 31, which is the FIFO underrun status itself (write 1 to clear, no enable). Status bits used: 1 vblank, 2 start of vblank
(Gen4+), 9 vsync, 10 Valleyview plane flip done / hotplug (Gen3), 11 GMBUS event (pipe A), 12 CRC done, 6 legacy backlight event
(ASLE), 7 DPST event.

Handler (i965/G4x; Gen2/3 equal apart from the bit list):

1. Read `IIR`; if 0 return.
2. If a pipe-event bit is set, read each `PIPESTAT` masked with the enabled status bits (plus bit 31) and clear it by writing the
   read status bits, then rewrite the enable mask. The second write is needed because the IIR is edge-triggered: toggling the enables
   produces a new edge if a status bit stays set.
3. If bit 17 is set, clear `PORT_HOTPLUG_STAT` (section 12.18) by repeatedly writing back what was read until it reads 0.
4. Write the read value to `IIR`.
5. Process the collected events (vblank counting, flip completion, hotplug work, GMBUS waiters, AUX waiters, underrun reporting).

Gen2 to i965GM: a GT reset also resets the display engine; after a GPU reset the whole display must be re-initialised and modes set
again. G4x and later keep the display running through a GT reset.

### 14.2 Valleyview and Cherryview

The display interrupt registers move to `VLV_IER` `0x1820A0`, `VLV_IIR` `0x1820A4`, `VLV_IMR` `0x1820A8`, `VLV_ISR` `0x1820AC`, with the
GMCH bit layout (pipe A/B event 6/4, Cherryview pipe C event 9, port interrupt 17, MIPI A/C 18/19, LPE audio 20/21/12); `PIPESTAT` and
`PORT_HOTPLUG_STAT` are at `0x1F0024`.. and `0x1E1114`. The master enable is `VLV_MASTER_IER` (`0x4400C`) bit 31 on Valleyview and
`GEN8_MASTER_IRQ` (`0x44200`) bit 31 on Cherryview. Handler: write 0 to the master enable; save `VLV_IER` and write 0 to it; read and
clear the GT sources; acknowledge `PIPESTAT` and `PORT_HOTPLUG_STAT` as in 14.1; write the read value to `VLV_IIR`; restore `VLV_IER`; set
the master enable again; then process. Zeroing `VLV_IER` while clearing guarantees a new edge for events that arrive meanwhile. `PIPESTAT`
also reports plane flip done (bit 10, enable 26) and sprite 0 / sprite 1 flip done (status bits 14 / 15, enables 22 / 30) on these parts.

### 14.3 Ironlake to Haswell (DE and SDE)

North display: `DEISR` `0x44000`, `DEIMR` `0x44004`, `DEIIR` `0x44008`, `DEIER` `0x4400C`. Ironlake and Sandy Bridge bits:

| Bit | Meaning |
|---|---|
| 31 | `DE_MASTER_IRQ_CONTROL` (in `DEIER`: master enable of the whole device interrupt) |
| 29, 28 | sprite B, A flip done |
| 27, 26 | plane B, A flip done |
| 25 | PCU event |
| 24 | GTT fault |
| 23 | poison |
| 21 | `DE_PCH_EVENT`: a south (SDE) interrupt is pending |
| 20 | DP AUX channel A done |
| 19 | DP port A hotplug |
| 18 | GSE (ASLE) |
| 15, 14, 13, 12, 11, 10, 8 | pipe B vblank, even field, odd field, line compare, vsync, CRC done, FIFO underrun |
| 7, 6, 5, 4, 3, 2, 0 | the same for pipe A |

Ivy Bridge and Haswell bits: 31 master control, 30 `DE_ERR_INT_IVB` (read `GEN7_ERR_INT`), 29 GSE, 28 PCH event, 27 port A hotplug, 26
AUX A, 19 eDP PSR (Haswell), 14/13 sprite C/plane C flip done, 10 pipe C vblank, 9/8 sprite B/plane B flip done, 5 pipe B vblank, 4/3
sprite A/plane A flip done, 0 pipe A vblank. FIFO underruns and pipe CRCs are in `GEN7_ERR_INT` (`0x44040`): underrun pipe n at bit
`3 * n`, CRC done at `3 * n + 2`, poison 31, plane fault bits 15 to 23, unclaimed MMIO 13.

South display (PCH): `SDEISR` `0xC4000`, `SDEIMR` `0xC4004`, `SDEIIR` `0xC4008`, `SDEIER` `0xC400C`.

| Source | IBX bit | CPT/PPT/LPT bit |
|---|---|---|
| GMBUS | 24 | 17 |
| AUX B, C, D | 13, 14, 15 | 25, 26, 27 |
| hotplug B, C, D | 8, 9, 10 | 21, 22, 23 |
| CRT hotplug | 11 | 19 |
| SDVO B hotplug | 6 | 18 |
| FDI RX A, B, C | 16, 17 | 0, 4, 8 |
| transcoder A/B CRC done, CRC error, FIFO underrun | 2, 1, 0 / 5, 4, 3 | via `SERR_INT` |
| error | (poison 19) | 16 `SDE_ERROR_CPT`: read `SERR_INT` (`0xC4040`): transcoder underrun at `3 * n`, poison 31 |
| audio power, HDCP, CP | 20 to 27 | 29 to 31, 1 to 10 |

LPT-LP port A hotplug (eDP) also appears in the CPT position of port A in `PCH_PORT_HOTPLUG`; Haswell uses the north port A hotplug.

Handler:

1. Save `DEIER`, write it without `DE_MASTER_IRQ_CONTROL`. Unless there is no PCH, save `SDEIER` and write 0 to it (so that a south
   event that arrives while the north IIR is being cleared produces a new edge).
2. Read and clear the GT IIRs.
3. Read `DEIIR`, write it back to clear. For each pipe and source handle the event. If the PCH event bit is set: read `SDEIIR`, handle
   the south events (hotplug through `PCH_PORT_HOTPLUG` status, AUX, GMBUS, FDI, `SERR_INT`), then write the read value back to `SDEIIR`.
   The south IIR must be cleared before the north PCH bit or the next south event is lost.
4. Ivy Bridge/Haswell `DE_ERR_INT_IVB`: read `GEN7_ERR_INT`, handle, write back.
5. Restore `DEIER` (master bit) and `SDEIER`.

FIFO underrun reporting: underruns are expected during mode sets (the pipe or the transcoder is not yet fed). Mask the underrun source
(the `DE_PIPE_FIFO_UNDERRUN` bit or `DE_ERR_INT_IVB` for the CPU pipe, `SDE_TRANS*_FIFO_UNDER` or `SDE_ERROR_CPT` for the PCH
transcoder) before touching a pipe and clear the stale status before unmasking. Ivy Bridge/Haswell have one `DE_ERR_INT_IVB` bit for all
pipes: unmask it only when no pipe has underrun reporting disabled. The same holds for `SDE_ERROR_CPT`.

### 14.4 Broadwell

`GEN8_MASTER_IRQ` (`0x44200`): 31 master enable, 30 PCU, 23 PCH (DE PCH = the SDE registers), 22 DE misc, 20 DE port, 18/17/16 DE pipe
C/B/A, 6 to 0 GT. Per group ISR/IMR/IIR/IER at:

- `GEN8_DE_PIPE_*(pipe)` `0x44400 + 0x10 * pipe` (+0 ISR, +4 IMR, +8 IIR, +0xC IER): 31 FIFO underrun, 29 CRC error, 28 CRC done, 10
  cursor fault, 9 sprite fault, 8 primary fault, 5 sprite flip done, 4 primary flip done, 2 scan line event, 1 vsync, 0 vblank.
- `GEN8_DE_PORT_*` `0x44440`: bit 0 AUX A, bit 3 port A hotplug.
- `GEN8_DE_MISC_*` `0x44460`: bit 27 GSE, bit 19 eDP PSR.
- South: the CPT/LPT SDE registers of 14.3, reached when bit 23 is set.

Handler: read `GEN8_MASTER_IRQ`, write 0 to it (disables everything), if the value without bit 31 is 0 re-enable and return; handle GT
bits; for each set DE bit read the group's IIR, write it back, handle; for the PCH bit read `SDEIIR`, handle, write back; finally write
`GEN8_MASTER_IRQ` = bit 31. A pipe group's registers are in power well 2 for pipes B and C: re-program their IMR/IER after the well
comes back on (section 7.7).

### 14.5 Vblank counter and timestamps

Gen3 and Gen4 have a 24-bit frame counter split over `PIPEFRAME(pipe)` (`0x70040`, bits 15:0 = high 16 bits) and `PIPEFRAMEPIXEL(pipe)`
(`0x70044`, bits 31:24 = low 8 bits, bits 23:0 = the current pixel); read high, low, high again and retry if the two high reads differ.
G4x and later have a 32-bit counter `PIPE_FRMCOUNT_G4X(pipe)` at the same `0x70040`. `PIPEDSL(pipe)` (`0x70000`) holds the current scan
line in its low bits (field 19:0) and, from G4x, the current field in bit 31. Gen2 has no frame counter: count vblank interrupts. For flip
completion use the flip-done bits (14.3, 14.4) or, before Ironlake, compare the live surface address register (`DSPSURFLIVE`, G4x and
later) with the target.

## 15. Power, clocks, thermal, reset

### 15.1 Power wells

Section 7.7 gives the power well registers and their enable sequences. Rules for the rest of the driver:

- Haswell/Broadwell: power well 2 (the "display" well) feeds pipes B and C, transcoders A to C (not eDP), the panel fitters of B and C,
  DDI B to E functions, audio and VGA. Turn it off only when only pipe A drives the eDP transcoder with its panel fitter not in use,
  or when everything is off. After it comes back: re-program the pipe B/C interrupt masks (14.4), restore the palette of pipes B and C,
  and re-enable VGA memory decoding if needed (VGA is disabled again by section 7.3).
- Valleyview/Cherryview: the display well (Punit index of section 7.7), the DPIO common lane wells (one per PHY), and on Cherryview the
  pipe A well. A PHY well must be on while any of its ports or its PLLs are used.
- The well state must be on before any register access in it; reads of a well that is off return 0 or garbage.

### 15.2 CDCLK

Section 7.5. The reference driver changes CDCLK only during a mode set, with the pipes that the change affects disabled; on Broadwell the
change goes through the pcode handshake (`0x18`, then `0x17` with the voltage level) with FCLK as the temporary source. Every pipe's pixel
rate must stay below the CDCLK limit of section 7.5, and the IPS and FBC limits (95% of the CDCLK on Broadwell/Haswell) when those
features are used.

### 15.3 Memory self-refresh and display FIFO power states

- CxSR / self-refresh (Gen3 mobile, Pineview, i965GM, G4x, Valleyview/Cherryview): the memory controller may enter self-refresh when
  the display FIFO can cover the exit latency; enable bits in section 12.19. Disable before changing plane sizes or turning on a second
  pipe, wait one vblank, then reprogram.
- G4x HPLL off: the self-refresh "HPLL" level (`DSPFW3` bit 31) lets the host PLL stop.
- Cherryview PM5 (`DSPSSPM` bit 6) and DDR DVFS (`DDR_SETUP2`): section 12.19.
- Ironlake to Broadwell: the LP1 to LP3 watermarks (section 12.19) let the memory controller enter deeper states; package C states
  above C7 on Haswell/Broadwell additionally need LCPLL off (15.5).

### 15.4 Intermediate Pixel Storage (Haswell, Broadwell)

IPS keeps pipe A's pixels in a compressed on-die buffer so the memory path can idle. Only pipe A; pipe bpp at most 24; on Broadwell the
pixel rate at most 95% of the CDCLK; needs an enabled primary (or sprite) plane; Haswell: disable it while loading a split-gamma
palette. `IPS_CTL` (`0x43408`): bit 31 `IPS_ENABLE`, bit 4 false colour (debug).

- Enable (after a plane is on and one vblank has passed): Haswell: write `IPS_CTL` = `IPS_ENABLE` and wait up to 50 ms for the bit to
  read back as set (it becomes set at the next vblank). Broadwell: pcode mailbox command `DISPLAY_IPS_CONTROL` (`0x19`) with data
  `IPS_ENABLE | IPS_PCODE_CONTROL` (bit 30); do not rely on `IPS_CTL` reading back.
- Disable (before the last plane of pipe A goes off): Haswell: write 0, posting read; Broadwell: pcode `DISPLAY_IPS_CONTROL` with 0,
  then wait up to 100 ms for `IPS_ENABLE` to clear. Then wait one vblank before disabling the plane.
- `WM_LINETIME` bits 24:16 (section 12.19) must hold the IPS line time.

### 15.5 LCPLL off and package C8/C9 (Haswell, Broadwell)

The LCPLL disable and restore sequences are in section 12.9. Conditions: all pipes, ports, WRPLLs and SPLL off; power well 2 off; panel
power, backlight PWMs and the utility pin off; PCH GTC (`PCH_GTC_CTL` `0xE7000` bit 31) off; display interrupts other than hotplug
masked. After restore, re-initialise the PCH reference clock (section 7.4) and the clock gating (section 7.2), and program the
hotplug detection (`PCH_PORT_HOTPLUG`, section 12.18) again, as the reference driver does after package C8. Linux enters PC8
(`hsw_enable_pc8`) by clearing the LPT-LP `PCH_LP_PARTITION_LEVEL_DISABLE` bit of `SOUTH_DSPCLK_GATE_D`, switching off
`CLKOUT_DP` (section 7.4) and disabling LCPLL; it leaves (`hsw_disable_pc8`) by restoring LCPLL, re-initialising the PCH reference
clock and running the clock-gating setup; the hotplug registers are rewritten by its runtime-resume path (`intel_hpd_init`) in any
case. A display interrupt other than hotplug that fires while in PC8 can hang the machine (Linux comment), so mask them all first.

The Broadwell PRM (Volume 11 "Display", "Broadwell Sequences for Package C8+") states the hotplug side: the hardware itself saves
and restores part of the display state across C8+; a PCH display interrupt from DDI B, C or D hotplug wakes the package from C8+,
and those three hotplug detections and their interrupts may stay enabled while C8+ is allowed, whereas DDI A (eDP) hotplug cannot
wake it and must be disabled and masked in both the CPU and the PCH display beforehand; the PCH display interrupt line must read 0
(no pending interrupt) for C8+ to be entered. Its allow sequence is: full mode-set disable of everything (including panel power,
backlight PWM, utility pin, GTC, the audio controller, the display power well and the PCH SSC `CLKOUT_DP`); clear and mask
interrupts as above; save the registers the driver chooses; set `LCPLL_CTL` bit 21 (CD clock source Fclk) and poll bit 19 (Fclk
selected, 1 us timeout); set bit 31 (PLL disable) and poll bit 30 (lock) to clear (1 ms, continue on timeout); set `D_COMP` bit 0
(disable), wait 100 ns, poll bit 9 (RCOMP in progress) to clear (1 ms); set `LCPLL_CTL` bit 22 (display power-down allow). The
disallow sequence reads `LCPLL_CTL`, clears bit 22 if set, and if bit 21 is set: `D_COMP` bit 8 (force) set and bit 0 cleared,
`LCPLL_CTL` bit 31 cleared, poll bit 30 set (5 ms), clear bit 21, poll bit 19 clear (1 us); then restores the saved registers if
power-down had been allowed, services the waking interrupt, and runs a full mode set if displays are wanted. So `PCH_PORT_HOTPLUG`
for ports B to D is meant to stay effective through C8+; rewriting it afterwards, as Linux does, is harmless. Haswell is assumed
to behave the same (Linux treats both alike; no Haswell display PRM could be read).

### 15.6 Thermal and reset

The display engine has no thermal sensors or throttling of its own (the GT and package handle it). Reset: section 14.1 (GT reset
clobbers the display on Gen2 to i965GM). There is no separate display reset; a function-level reset of the device resets the display
too, after which section 7 is run again.

### 15.7 Suspend and resume

Treat every display register as lost across S3 and S4. Save the PPS delays and backlight PWM configuration before suspending (or
recompute them from the VBT); planes, palettes and watermarks are re-written by the mode set. Resume: run
section 7 (clock gating, VGA disable, PCH reference clocks, CDCLK readout, power wells), then restore modes. On Valleyview/Cherryview
the DPIO PHY needs its common lane reset sequence again (section 7.7).

## 16. Quirks and workarounds

| Quirk | Platforms | Handling |
|---|---|---|
| A port that was on pipe B cannot later be enabled on transcoder A | IBX | On disable of an HDMI, SDVO or DP port that used pipe B, re-enable it on pipe A (writing twice) and disable it again, then wait a vblank on pipe A (sections 12.6, 12.12) |
| First write to `HDMI`/`SDVO` port registers may be lost | IBX | Write the port register twice (12.12, 12.13) |
| SDVOB and SDVOC writes interfere | Gen3, Gen4 | Write both registers twice (12.13) |
| Pipes A and B must stay enabled | i830 | Keep both pipes running (with a dummy mode) even when unused; the PLLs of both stay on; see section 12.1 |
| LP3 watermark unreliable | Sandy Bridge | Never enable `WM3_LP` (12.19); also raise all latencies to at least 1.2 us / 1.5 us |
| CPU eDP PLL needs a vblank of the other pipe | Ironlake | Wait for a vblank on the other pipe before enabling the eDP PLL (12.6) |
| Port A training must stay idle until the pipe runs | Haswell, Broadwell | Switch port A to normal pixels only after the transcoder is enabled (12.8) |
| DP port enable needs two writes | Valleyview, Cherryview | Write the port with pattern 1 first, then with `DP_PORT_EN` (12.6) |
| Common lane 2 of PHY 0 needs a power override when pipe B uses channel 0 | Cherryview | Force the CL2 override on in `DISPLAY_PHY_CONTROL` during the PLL and port enable (12.21, 7.7) |
| PPS does not latch a new port until the port runs | Valleyview, Cherryview | "Kick" the PPS with the DPLL on (12.16) |
| Spurious FIFO underruns during mode set | all | Mask underrun reporting per pipe and transcoder while changing them (14.3) |
| `PORT_HOTPLUG_STAT` can latch new bits while being cleared | GMCH, Valleyview/Cherryview | Loop until the register reads 0 (12.18) |
| CRT hotplug result unreliable on the first detect cycle | G4x | Run the force-detect twice (12.11) |
| Band gap on HDMI hotplug | G45 | `PEG_BAND_GAP_DATA` low nibble = `0xD` (12.18) |
| GMBUS broken | i830 | Use GPIO bit-banging for DDC (12.15) |
| LP watermarks must be off while WM0 and the data partition change | Ironlake to Broadwell | Follow the write order of 12.19 |
| FBC requires a fenced, X-tiled front buffer | up to Sandy Bridge | Do not enable FBC on linear buffers (12.20) |
| FBC above 95% of CDCLK | Haswell, Broadwell | Leave FBC off (12.20) |
| IPS and split gamma | Haswell | Disable IPS while loading the split-gamma palette (15.4) |
| AUX on LPT-H channels B to D needs other dividers | Haswell with LPT-H | Use 63, then 72 (12.7) |
| 12 bpc HDMI enable | CPT | Enable at 8 bpc with `TRANS_CHICKEN1` bit 10 set, then switch (12.12) |
| PCH transcoder timing override | CPT, LPT | Set `TRANS_CHICKEN2` bit 31 before enabling a PCH transcoder (12.10) |
| GT reset clobbers the display | Gen2 to i965GM | Re-initialise the display after a GPU reset (14.1) |

## 17. Kernel-to-user interface

The display engine has no user-mode command interface of its own. A driver exposes it through the operating system's mode-setting
interface (in Linux: DRM KMS objects for planes, CRTCs (pipes), encoders and connectors; atomic commits; page flips with vblank events;
the `i915` or `xe` property names). Everything in this document is programmed by the kernel. User-mode drivers (Mesa) only need to know
the scan-out constraints of section 9 (stride, tiling, alignment, formats) when they allocate a front buffer, and render-to-front
invalidation for FBC (the kernel performs the nuke when it is told about a front-buffer write). See
[MemoryAndSubmission.md](MemoryAndSubmission.md) for buffer objects and the command streamer side of flips.

## 18. Implementation checklist

1. Identify the platform and PCH from the PCI IDs (sections 1.2 and 1.4); map the MMIO BAR
   and, for Valleyview/Cherryview, set up the IOSF sideband access (section 6.2).
2. Read the VBT through the OpRegion (or the VBIOS) and parse the outputs, panel data, backlight and PPS delays (section 8).
3. Read out what the firmware programmed: CDCLK, raw clock, power wells, active pipes and their modes (section 7.8); keep a lit panel
   as it is if a full mode set is not needed.
4. Initialise clock gating, disable VGA, set up the PCH reference clock, power wells and (Valleyview/Cherryview) the PHY common lanes
   (section 7).
5. GMBUS and DDC with GPIO fallback; read EDIDs (12.15).
6. Hotplug and interrupts: enable the IIR sources, implement the handlers with the clearing order of section 14.
7. Planes and pipe timing: primary plane programming, the cursor, the palette, the panel fitter (section 5).
8. PLLs: the divider search and programming of 12.5 (Gen2 to Ivy Bridge, Valleyview/Cherryview) or 12.9 (Haswell/Broadwell).
9. One output end to end on the target platform: the analog VGA (12.11) or LVDS (12.14) for GMCH, HDMI (12.12), then DP with AUX and
   link training (12.6 to 12.8), eDP with the PPS and backlight (12.16, 12.17).
10. PCH platforms: FDI training and the PCH transcoder (12.10); Haswell/Broadwell VGA over FDI with iCLKIP.
11. Watermarks for the platform (12.19); verify no FIFO underrun is reported in each mode.
12. Power management: CxSR/LP watermarks, FBC (12.20), IPS (15.4), CDCLK changes (7.5), LCPLL off (15.5), power well gating (15.1).
13. Suspend/resume (15.7) and GPU reset recovery on Gen2 to i965GM (14.1).
14. Older outputs where the platform has them: SDVO with its HDMI and TV extras (12.13 to 12.13.2), DVO chips on i830 to i865
    (12.13.3), the TV encoder with load detection (12.13.4), the video overlay (5.3.1).
15. Valleyview/Cherryview DSI panels: the VBT sequence interpreter, GPIO, I2C and PMIC elements, the PMIC/SoC/DCS backlight and the
    generic packet FIFO (12.22.1 to 12.22.4).
16. eDP extras: the DPCD backlight (12.17.1) and, on Haswell/Broadwell, PSR (12.23); DP MST on Haswell/Broadwell (12.24); HD audio
    on every platform with HDMI or DP (12.25); the Cherryview CGM and sprite CSC (5.6).
17. Test: every output type on every platform the driver claims; mode changes on two pipes at once; hotplug during scan-out; long
    sessions without underruns.

## 19. Open gaps

Every item below was searched for in Linux 7.4-rc7 (`drivers/gpu/drm/i915`, `drivers/gpu/drm/gma500`, `drivers/pinctrl`,
`drivers/pwm`, `drivers/acpi/pmic`), igt-gpu-tools, xf86-video-intel (current and 2.9.1), Mesa and mesa-amber, and in the Intel
PRMs listed in section 2 (965, G45, Sandy Bridge, Ivy Bridge, Broadwell, Cherryview; the Haswell, Valleyview, Ironlake and Gen2/Gen3
volumes could not be obtained). Each entry says what is unknown, why it remains, and how to settle it.

Needs a hardware test (the reference behaviour is documented; only a run on the part can confirm the rest):

- **BGRA555 primary format (value 3 of `DSPCNTR` 29:26, Gen2/Gen3).** Linux defines the encoding but offers it on no platform;
  igt and xf86-video-intel list no value 3; the i965 PRM marks it reserved on i965. No Gen2/Gen3 PRM was available. Section 5.2
  says not to use it. Test: set format 3 on a Gen2 and a Gen3 part, scan out a surface with bit 15 varying, and look for alpha
  or a corrupt image.
- **Timing register widths on Gen3, Valleyview/Cherryview and Haswell (section 5.1).** The widths are now documented for i965, G4x,
  Sandy Bridge, Ivy Bridge, Broadwell and the PCH transcoders; for these three the driver limits of section 5.1 are all that is
  known (Haswell is assumed equal to Broadwell). Test: write all-ones into the timing registers and read them back.
- **HDMI 12 bpc on Valleyview/Cherryview.** Linux refuses 12 bpc on every GMCH platform (`intel_hdmi_source_bpc_possible`); the
  port colour-format field exists; no Valleyview display PRM was available. Test: 12 bpc with a 1.5x TMDS clock on a
  12-bit-capable sink; check the picture and the sink's reported depth.
- **Gen2 interrupt register width.** Linux uses 32-bit access to `GEN2_IIR`/`IMR`/`IER` on all GMCH parts; xf86-video-intel's i810
  driver uses 16-bit accesses, but that is the i810, not the i830/i845, and no i830/i845 PRM was available. Test: write
  `0xFFFFFFFF` to `IMR` on an i830/i845 and read it back.
- **Hardware ELD buffer on Ironlake to Ivy Bridge and Valleyview/Cherryview (section 12.25).** The Broadwell procedure is now
  documented from its PRM; for the older parts only the register fields are known (Linux uses its audio component instead, and
  an OS can do the same, so a driver does not depend on this path). Test: write the ELD through `HDMIW_HDMIEDID` as on Broadwell
  and read it back with the HD-audio "get ELD" verb.
- **PSR workaround 0479 value.** Linux ORs the 100 us code into a field that already holds the 0 us code (writing 3); this
  document follows the intended code 1; the Broadwell PRM and workaround volume do not list this workaround. Test: compare PSR
  exit with TP2/TP3 time code 1 and code 3 on a Haswell/Broadwell eDP panel whose VBT gives zero wake-up times.
- **No sequence in this document has been run on hardware for this project.** In particular every DVO chip sequence (12.13.3),
  the TV encoder modes and load detection (12.13.4), SDVO TV and audio (12.13.1, 12.13.2), the overlay including computed filter
  coefficients (5.3.1), the Valleyview/Cherryview DSI sequence interpreter, GPIO pads and PMIC/SoC/DCS backlights (12.22), the eDP
  DPCD backlight (12.17.1), Haswell/Broadwell PSR and MST (12.23, 12.24), the audio programming (12.25) and the package C8
  sequences (15.5) need a run on each platform.

No public source:

- **DSI SPI element (section 12.22.1).** Linux skips it; no available source (no Valleyview PRM could be obtained) describes the
  SPI controller it drives. A VBT that contains SPI elements cannot be executed completely; the remaining elements still run.
  Settling it needs a device whose VBT uses the element and its schematic.
- **DSI command-mode frame transfer (section 12.22.4).** The register fields are documented, but the reference driver never uses
  them and no Valleyview/Cherryview display PRM is available, so the sequence that refreshes a command-mode panel's frame memory
  from the pipe is unknown. Settling it needs a command-mode DSI panel on a Valleyview/Cherryview device.
- **HDCP on Haswell/Broadwell (section 12.26).** Linux enables HDCP only from Skylake, and the Broadwell PRM volumes that could be
  read contain no HDCP registers. Whether the Skylake per-DDI HDCP registers and procedure apply is unknown. Settling it needs the
  HDCP 1.4 procedure of the Skylake document run on DDI B with `HDCP_STATUS` and the sink's link verification values checked.

Not needed by a driver:

- **SDVO phase select (port bits 22:19).** Linux, igt and xf86-video-intel (current and 2.9.1) define a default of 6 and write 9 on
  Gen3 and 0 on Gen4 and later, with no explanation; gma500 describes the similar `DPLL` load-pulse phase as a phase of the 10x
  clock. A driver needs only the values the reference writes (section 12.13), not their meaning.
