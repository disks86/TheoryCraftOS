# Intel display engine, Gen9 (Skylake) and later, including Xe

This document describes the display engine of Intel GPUs from display version 9 (Skylake, 2015) to display version 35 (Nova
Lake): universal planes, pipes, scalers, transcoders, DDI ports, the display PLLs and the PHYs behind them (combo, MG, Dekel, Synopsys,
C10, C20, LT), Type-C, power wells and DC states, the DMC firmware, display buffer (DBUF) allocation and watermarks, SAGV and memory
bandwidth limits, DSC, PSR and Panel Replay, VRR, colour management, HDCP, DisplayPort MST, MIPI DSI and the CD clock. The pre-Skylake
engines are in [DisplayLegacy.md](DisplayLegacy.md); the GPU side of the same chips is in [Gen9Skylake.md](Gen9Skylake.md),
[Gen11IceLake.md](Gen11IceLake.md), [Gen12XeLP.md](Gen12XeLP.md), [XeHPG.md](XeHPG.md) and [Xe2Xe3.md](Xe2Xe3.md); GuC/HuC/GSC
firmware (used by HDCP on newer parts) is in [GuCHuC.md](GuCHuC.md); the MMIO BAR, GTT and stolen memory are in
[MemoryAndSubmission.md](MemoryAndSubmission.md).

Companion files:

| File | Content |
|---|---|
| [DisplaySkylakeAndLater.Registers.md](DisplaySkylakeAndLater.Registers.md) | Generated register tables: display core, planes, watermarks, colour, DSB, VRR, PSR, DSC, DMC, HDCP, AUX, audio, FBC, pcode commands |
| [DisplaySkylakeAndLater.PhyRegisters.md](DisplaySkylakeAndLater.PhyRegisters.md) | Generated register tables: Broxton DPIO PHY, combo PHY, MG PHY, Dekel PHY, Synopsys PHY, C10/C20 PHY, LT PHY, DSI |
| [DisplaySkylakeAndLater.PowerWells.md](DisplaySkylakeAndLater.PowerWells.md) | Per-platform power well lists, request bit indices and the power domains each well serves |
| [DisplaySkylakeAndLater.BufferTranslations.md](DisplaySkylakeAndLater.BufferTranslations.md) | DDI buffer (voltage swing / pre-emphasis) translation tables for every PHY and the rules that pick one |
| [DisplaySkylakeAndLater.PllTables.md](DisplaySkylakeAndLater.PllTables.md) | Synopsys, C10, C20 and LT PHY PLL register states per link rate, and the HDMI PLL computation |
| [DisplaySkylakeAndLater.DscTables.md](DisplaySkylakeAndLater.DscTables.md) | DSC rate-control parameter tables (range thresholds, offsets, quantisation parameters) per bpc and bpp |
| [DisplaySkylakeAndLater.DsiRegisters.md](DisplaySkylakeAndLater.DsiRegisters.md) | MIPI DSI transcoder, D-PHY timing and Broxton DSI register tables |
| [DisplaySkylakeAndLater.Vbt.md](DisplaySkylakeAndLater.Vbt.md) | VBT (Video BIOS Table) constants, enumerations and the byte layout of every block structure |
| [DisplaySkylakeAndLater.Dg2SnpsPhy.md](DisplaySkylakeAndLater.Dg2SnpsPhy.md) | DG2 Synopsys PHY MPLLB and TX equalisation tables from Intel's Alchemist PRM (38.4 MHz reference, SSC variants, UHBR compliance presets) |

Conventions: registers are 32 bits, little endian, in BAR 0. Bit ranges are written `[high:low]`. Frequencies are in kHz unless a
unit is given; "link rate" or `port_clock` is the DisplayPort link symbol clock in kHz as the Linux driver uses it (162000 for RBR,
270000 HBR, 540000 HBR2, 810000 HBR3; UHBR10 = 1000000, UHBR13.5 = 1350000, UHBR20 = 2000000), and for HDMI the TMDS character
clock in kHz. "Version 12" etc. is the display IP version (section 1.2), not the graphics version. Register names follow the Linux
names so that the companion tables can be searched; a name like `PLANE_CTL(pipe, plane)` is defined in the companion with its offset
rule.

## 1. Scope and identification

### 1.1 Display versions and platforms

The display engine has its own IP version, separate from the GPU's. Up to version 13 it is implied by the PCI device ID; from version
14 it is read from the `GMD_ID_DISPLAY` register (1.3).

| Display version | Platforms (Linux name) | Pipes | Transcoders | Ports | DBUF blocks / slices | Notes |
|---|---|---|---|---|---|---|
| 9 | Skylake (SKL), Kaby Lake (KBL), Coffee Lake (CFL, incl. Whiskey Lake), Comet Lake (CML) | A, B, C | A, B, C, EDP | A-E | 892 / 1 | DDI with Skylake DPLLs, DMC, PSR, FBC on pipe A |
| 9 (LP) | Broxton (BXT) | A, B, C | A, B, C, EDP, DSI A, DSI C | A-C | 508 / 1 | Broxton DPIO PHYs and port PLLs, Broxton MIPI DSI |
| 10 | Gemini Lake (GLK) | A, B, C | as BXT | A-C | 1020 / 1 | Broxton-style PHYs, 33-entry degamma |
| 11 | Ice Lake (ICL), Jasper Lake (JSL), Elkhart Lake (EHL) | A, B, C | A, B, C, EDP, DSI 0, DSI 1 | ICL A-E (+F on some SKUs), JSL/EHL A-D | 2048 / 2 | combo PHYs, MG PHY Type-C (ICL), DSC, Gen11 DSI |
| 12 | Tiger Lake (TGL), Rocket Lake (RKL), DG1, Alder Lake-S/Raptor Lake-S (ADL-S) | A-D (RKL A-C) | A-D, DSI 0/1 (RKL A-C) | TGL A, B, TC1-TC6; RKL/DG1 A, B, TC1, TC2; ADL-S A, TC1-TC4 | 2048 / 2 | Dekel PHY Type-C (TGL), DSB, transcoder EDP removed |
| 13 | Alder Lake-P/N, Raptor Lake-P/U (ADL-P), DG2 (Alchemist) | A-D | A-D (+DSI on ADL-P) | ADL-P A, B, TC1-TC4; DG2 A-D (D at index 7), TC1 | 4096 / 4 | ADL-P: CDCLK crawl; DG2: Synopsys PHY, CDCLK squash |
| 14 | Meteor Lake, Arrow Lake (MTL/ARL) | A-D | A-D | A, B, TC1-TC4 | 4096 / 4 | C10/C20 PHYs (Cx0), PM demand, GMD_ID |
| 14.01 | Battlemage (BMG) | A-D | A-D | A, TC1-TC4 | 4096 / 4 | discrete, C20 |
| 20 | Lunar Lake (LNL) | A-D | A-D, CMTG 0/1 | A, B, TC1-TC4 | 4096 / 4 | Xe2_LPD; PICA power well, DMC wakelock (optional) |
| 30 | Panther Lake (PTL) | A-D | A-D, CMTG 0/1 | A, B, TC1-TC4 | 4096 / 4 | Xe3_LPD; eDP on Type-C PHY possible |
| 30.02 | Wildcat Lake (WCL) | A-C | A-C | A, B, TC1, TC2 | 4096 / 4 | one scaler per pipe |
| 35 | Nova Lake (NVL-S, NVL-P) | A-D | A-D, CMTG 0/1 | A, B, TC1-TC4 | 4096 / 4 | Xe3p_LPD; LT PHY |

Source: `linux/drivers/gpu/drm/i915/display/intel_display_device.c`. The DBUF block count of versions 9 and 10 is the hardware size
minus 4 blocks reserved for the bypass path. TC*n* is a Type-C port; in register indexing TC1 is port index 3 (port D), TC2 is 4 and
so on (section 5 conventions).

Per-version counts that the driver derives at run time:

| Item | Rule |
|---|---|
| Universal planes per pipe (excluding cursor) | version 9 Skylake-class: 3 on pipes A/B, 2 on C (the topmost plane is shared with the cursor and the driver hides it); Broxton: 3/3/2 (2,2,1 sprites exposed); version 10: 4 (3 sprites); version 11-12: 7 (6 sprites); version 13+ and RKL (plane minimisation): 5 (4 sprites) |
| Pipe scalers | version 9-10: 2 on pipe A, 2 on B, 1 on C; version 11+: 2 per pipe; version 30.02: 1 per pipe; ADL-S A0/A1 (Wa_14011765242): 0; version 20+: 1 per pipe if `XE2LPD_DE_CAP` scaler field = single |
| Maximum CDCLK | section 12.8 |
| Colour LUT sizes | version 9: degamma 1024, gamma 1024 (IVB layout); version 10: degamma 33, gamma 1024; version 11-12: degamma 33, gamma 262145 (multi-segment); version 13+: degamma 129, gamma 1024 |
| FBC instances | A on 9-13; A, B on 14; A-D on 20+; A-C on 30.02 |
| HDCP, DMC, DSC | present by default from 9 (HDCP, DMC) and 11 (DSC); removed by fuses (1.4) |

### 1.2 PCI device IDs (vendor `0x8086`)

The display is part of the integrated GPU at 0:2.0 (or the discrete GPU's function 0). The ID tables below are the complete lists the
Linux driver binds for display versions 9 and later (`linux/include/drm/intel/pciids.h`).

| Platform | Device IDs |
|---|---|
| Skylake | 0x1906, 0x1913, 0x190E, 0x1915, 0x1902, 0x190A, 0x190B, 0x1917, 0x1916, 0x1921, 0x191E, 0x1912, 0x191A, 0x191B, 0x191D, 0x1923, 0x1926, 0x1927, 0x192A, 0x192B, 0x192D, 0x1932, 0x193A, 0x193B, 0x193D |
| Skylake ULT (U) subset | 0x1906, 0x1913, 0x1916, 0x1921, 0x1923, 0x1926, 0x1927 |
| Skylake ULX (Y) subset | 0x190E, 0x1915, 0x191E |
| Kaby Lake | 0x5906, 0x5913, 0x590E, 0x5915, 0x5902, 0x5908, 0x590A, 0x590B, 0x5916, 0x5921, 0x591E, 0x5912, 0x5917, 0x591A, 0x591B, 0x591D, 0x5926, 0x5923, 0x5927, 0x593B, 0x591C, 0x87C0 |
| Kaby Lake ULT subset | 0x5906, 0x5913, 0x5916, 0x5921, 0x5926 |
| Kaby Lake ULX subset (incl. Amber Lake) | 0x590E, 0x5915, 0x591E, 0x591C, 0x87C0 |
| Coffee Lake | 0x3E90, 0x3E93, 0x3E99, 0x3E91, 0x3E92, 0x3E96, 0x3E98, 0x3E9A, 0x3E9C, 0x3E94, 0x3E9B, 0x3EA9, 0x3EA5, 0x3EA6, 0x3EA7, 0x3EA8, 0x87CA |
| Whiskey Lake (driven as Coffee Lake) | 0x3EA1, 0x3EA4, 0x3EA0, 0x3EA3, 0x3EA2 |
| Coffee Lake ULT subset | 0x3EA9, 0x3EA5, 0x3EA6, 0x3EA7, 0x3EA8, 0x3EA1, 0x3EA4, 0x3EA0, 0x3EA3, 0x3EA2 |
| Coffee Lake ULX subset (Amber Lake) | 0x87CA |
| Comet Lake | 0x9BA2, 0x9BA4, 0x9BA5, 0x9BA8, 0x9BC2, 0x9BC4, 0x9BC5, 0x9BC6, 0x9BC8, 0x9BE6, 0x9BF6, 0x9B21, 0x9BAA, 0x9BAC, 0x9B41, 0x9BCA, 0x9BCC |
| Comet Lake ULT subset | 0x9B21, 0x9BAA, 0x9BAC, 0x9B41, 0x9BCA, 0x9BCC |
| Broxton | 0x0A84, 0x1A84, 0x1A85, 0x5A84, 0x5A85 |
| Gemini Lake | 0x3184, 0x3185 |
| Ice Lake | 0x8A50, 0x8A52, 0x8A53, 0x8A54, 0x8A56, 0x8A57, 0x8A58, 0x8A59, 0x8A5A, 0x8A5B, 0x8A5C, 0x8A70, 0x8A71, 0x8A51, 0x8A5D |
| Ice Lake with port F | all Ice Lake IDs except 0x8A51 and 0x8A5D |
| Elkhart Lake | 0x4541, 0x4551, 0x4555, 0x4557, 0x4570, 0x4571 |
| Jasper Lake | 0x4E51, 0x4E55, 0x4E57, 0x4E61, 0x4E71 |
| Tiger Lake | 0x9A60, 0x9A68, 0x9A70, 0x9A40, 0x9A49, 0x9A59, 0x9A78, 0x9AC0, 0x9AC9, 0x9AD9, 0x9AF8 |
| Tiger Lake UY subset | 0x9A40, 0x9A49, 0x9A59, 0x9A78, 0x9AC0, 0x9AC9, 0x9AD9, 0x9AF8 |
| Rocket Lake | 0x4C80, 0x4C8A, 0x4C8B, 0x4C8C, 0x4C90, 0x4C9A |
| DG1 | 0x4905, 0x4906, 0x4907, 0x4908, 0x4909 |
| Alder Lake-S | 0x4680, 0x4682, 0x4688, 0x468A, 0x468B, 0x4690, 0x4692, 0x4693 |
| Raptor Lake-S (subplatform of ADL-S) | 0xA780, 0xA781, 0xA782, 0xA783, 0xA788, 0xA789, 0xA78A, 0xA78B |
| Alder Lake-P | 0x46A0, 0x46A1, 0x46A2, 0x46A3, 0x46A6, 0x46A8, 0x46AA, 0x462A, 0x4626, 0x4628, 0x46B0, 0x46B1, 0x46B2, 0x46B3, 0x46C0, 0x46C1, 0x46C2, 0x46C3 |
| Alder Lake-N (subplatform of ADL-P) | 0x46D0, 0x46D1, 0x46D2, 0x46D3, 0x46D4 |
| Raptor Lake-U (subplatform of ADL-P) | 0xA721, 0xA7A1, 0xA7A9, 0xA7AC, 0xA7AD |
| Raptor Lake-P (subplatform of ADL-P) | 0xA720, 0xA7A0, 0xA7A8, 0xA7AA, 0xA7AB |
| DG2 G10 | 0x56A0, 0x56A1, 0x56A2, 0x56BE, 0x56BF, 0x5690, 0x5691, 0x5692 |
| DG2 G11 | 0x56A5, 0x56A6, 0x56B0, 0x56B1, 0x56BA, 0x56BB, 0x56BC, 0x56BD, 0x5693, 0x5694, 0x5695 |
| DG2 G12 | 0x56A3, 0x56A4, 0x56B2, 0x56B3, 0x5696, 0x5697 |
| Meteor Lake | 0x7D40, 0x7D45, 0x7D55, 0x7D60, 0x7DD5 (U subset: 0x7D40, 0x7D45, and Arrow Lake U 0x7D41) |
| Arrow Lake | 0x7D51, 0x7DD1 (H), 0x7D41 (U), 0x7D67, 0xB640 (S) |
| Lunar Lake | 0x6420, 0x64A0, 0x64B0 |
| Battlemage | 0xE202, 0xE209, 0xE20B, 0xE20C, 0xE20D, 0xE210, 0xE211, 0xE212, 0xE216, 0xE220, 0xE221, 0xE222, 0xE223 |
| Panther Lake | 0xB080, 0xB081, 0xB082, 0xB083, 0xB084, 0xB085, 0xB086, 0xB087, 0xB08F, 0xB090, 0xB0A0, 0xB0A1, 0xB0B0 |
| Wildcat Lake (subplatform of PTL) | 0xFD80, 0xFD81 |
| Nova Lake-S | 0xD740, 0xD741, 0xD742, 0xD743, 0xD745, 0xD74A, 0xD74B |
| Nova Lake-P | 0xD750, 0xD751, 0xD752, 0xD753, 0xD75F |

The "U"/"Y" (ULT/ULX) subsets matter for the DDI buffer translation tables (companion BufferTranslations) and nothing else in the
display. Raptor Lake-U also selects its own CDCLK table (12.8).

### 1.3 Reading the display version (version 14 and later)

For Meteor Lake and later the device ID selects only the platform; the display IP is identified by reading 32-bit `GMD_ID_DISPLAY`
at BAR 0 offset `0x510A0` before anything else is set up:

| Bits | Field |
|---|---|
| [31:22] | architecture (display version: 14, 20, 30, 35) |
| [21:14] | release (0, 1, 2) |
| [5:0] | stepping: 0 = A0, 1 = A1, ... in the order A0, A1, A2, A3, B0, B1, B2, B3, C0, ... (the driver adds it to its A0 step code) |

A value of 0 means the device has no display. Known (version, release) pairs: (14, 0) Meteor/Arrow Lake, (14, 1) Battlemage,
(20, 0) Lunar Lake, (30, 0) Panther Lake, (30, 2) Wildcat Lake, (35, 0) Nova Lake. Any other pair is unknown and the display must be
left alone. Before version 14 the stepping comes from the PCI revision ID through per-platform tables
(`intel_display_device.c`): Skylake revision 6 = G0, 7 = H0, 9 = J0, 0xA = I1; Kaby Lake 1-3 = B0, 4 = C0, 5-6 = B1, 7 = C0; Broxton
0xA-0xB = C0, 0xC = D0, 0xD = E0; Gemini Lake 3 = B0; Ice Lake 7 = D0; Jasper/Elkhart Lake 0 = A0, 1 = B0; Tiger Lake 0 = B0, 1 = D0;
Tiger Lake UY 0 = A0, 1-2 = C0, 3 = D0; DG1 0 = A0, 1 = B0; Rocket Lake 0 = A0, 1 = B0, 4 = C0; ADL-S 0 = A0, 1 = A2, 4 = B0, 8 = B0,
0xC = C0; RPL-S 4 = D0, 0xC = C0; ADL-P 0 = A0, 4 = B0, 8 = C0, 0xC = D0; ADL-N 0 = D0; RPL-P/U 4 = E0; DG2 G10 0-1 = A0, 4 = B0,
8 = C0; G11 0 = B0, 4-5 = C0; G12 0-1 = C0. An unknown revision takes the next known entry's stepping, or "future" when none follows.

### 1.4 Fuses that remove display features

Read at start-up, after the device is identified:

1. Discrete parts and every version 14+ part: if `GU_CNTL_PROTECTED` (see Registers companion, `intel_gmd_misc_regs.h`) bit
   `DEPRESENT` is clear, the display is fused off entirely.
2. `SKL_DFSM` (0x51000): pipe A/B/C disable bits remove the pipe, its transcoder and its FBC; on version 12+ the pipe D disable bit as
   well. If no pipe is left the display is absent. `SKL_DFSM_DISPLAY_HDCP_DISABLE` removes HDCP. `SKL_DFSM_DISPLAY_PM_DISABLE` removes
   FBC (only on DG2 and versions below 13). On version 11+, `ICL_DFSM_DMC_DISABLE` removes the DMC. On versions 10-12,
   `GLK_DFSM_DISPLAY_DSC_DISABLE` removes DSC. On version 20+, `XE2LPD_DFSM_DBUF_OVERLAP_DISABLE` turns off DBUF overlap detection.
   On version 9, `SKL_DFSM_CDCLK_LIMIT` limits the CD clock (12.8).
3. Version 20+: `XE2LPD_DE_CAP` (0x41100): DSC field [29:28] = 1 means DSC removed; the scaler field = "single" means one scaler per
   pipe; bits [31:30] report the 3D LUT capability.
4. Version 30+: `PICA_PHY_CONFIG_CONTROL` (0x16FE68) bit 31 `EDP_ON_TYPEC` set means eDP may be routed to a Type-C PHY (used when
   choosing the C20 eDP PLL table, companion PllTables).

### 1.5 The PCH and the "south display"

On versions 9 to 13 (integrated parts) part of the display (hot-plug detection for the PCH ports, GMBUS, the panel power sequencer,
backlight PWM, the raw clock) is in the PCH, reached through the same MMIO BAR at offsets 0xC0000-0xCFFFF. The PCH type is found by
scanning PCI ISA bridges (class 0x0601) for a device with vendor 0x8086 and taking `device & 0xFF80`:

| `device & 0xFF80` | PCH | Used with |
|---|---|---|
| 0xA100, 0x9D00 (LP) | Sunrise Point (SPT) | Skylake, Kaby Lake, Coffee Lake |
| 0xA280 | Kaby Point (SPT-compatible) | Kaby/Coffee/Comet Lake |
| 0xA380 | Comet Point V (SPT-compatible) | Coffee/Comet Lake |
| 0xA300, 0x9D80 (LP) | Cannon Point (CNP) | Coffee/Comet Lake |
| 0x0280, 0x0680 | Comet Point (CNP-compatible) | Comet Lake, Rocket Lake |
| 0x3480, 0x3880 | Ice Point (ICP) | Ice Lake |
| 0x4D80 | Jasper Point (ICP-compatible) | Jasper/Elkhart Lake |
| 0x4B00 | Mule Creek Canyon (TGP-compatible) | Jasper/Elkhart Lake |
| 0xA080, 0x4380 | Tiger Point (TGP) | Tiger Lake, Rocket Lake |
| 0x7A80, 0x5180, 0x7A00, 0x5480 | Alder Point (ADP) | Alder Lake-S/P, Raptor Lake |

Virtual machines with the GPU passed through often expose an emulated bridge instead of the real PCH. If the first Intel ISA bridge
masks to 0x7100 or 0x7000 (PIIX/PIIX3), or to 0x2900 with subsystem vendor 0x1AF4 and subsystem device 0x1100 (QEMU Q35), assume
the PCH that the CPU platform implies: ADP for Alder Lake-S/P, TGP for Tiger/Rocket Lake, MCC for Jasper/Elkhart Lake, ICP for Ice
Lake, CNP for Coffee/Comet Lake, SPT for Skylake/Kaby Lake. An Intel ISA bridge with an unknown ID is skipped and the scan goes on;
no matching bridge at all means "no PCH", except when running as a virtual-machine guest, where the platform's PCH is assumed as
above (`intel_pch.c`).

Broxton and Gemini Lake have no PCH for display (no south display; the reset handshake must be off, 7.1). DG1, DG2, Meteor Lake,
Battlemage and version 20+ keep the "south" functions on the GPU device itself; treat them as DG1, DG2, MTL and LNL "PCH" types
respectively. The PCH type selects the hot-plug registers (14), the raw clock programming (12.8.6) and some workarounds.

## 2. Sources

Linux (commit `21eda3ea`), directory `linux/drivers/gpu/drm/i915/display/` unless another path is given:

- Device identification and capabilities: `intel_display_device.c`, `intel_display_device.h`, `intel_pch.c`, `intel_pch.h`,
  `intel_step.c`, `linux/include/drm/intel/pciids.h`, `linux/include/drm/intel/intel_gmd_misc_regs.h`.
- Register definitions (source of the companion tables): `intel_display_regs.h`, `skl_universal_plane_regs.h`, `intel_cursor_regs.h`,
  `skl_watermark_regs.h`, `intel_color_regs.h`, `intel_casf_regs.h`, `intel_dsb_regs.h`, `intel_cmtg_regs.h`, `intel_vrr_regs.h`,
  `intel_psr_regs.h`, `intel_vdsc_regs.h`, `intel_dmc_regs.h`, `intel_hdcp_regs.h`, `intel_dp_aux_regs.h`, `intel_pps_regs.h`,
  `intel_backlight_regs.h`, `intel_audio_regs.h`, `intel_fbc_regs.h`, `intel_pipe_crc_regs.h`, `intel_dip_regs.h`, `intel_pfit_regs.h`,
  `intel_gmbus_regs.h`, `intel_hti_regs.h`, `bxt_dpio_phy_regs.h`, `intel_combo_phy_regs.h`, `intel_mg_phy_regs.h`,
  `intel_dkl_phy_regs.h`, `intel_snps_phy_regs.h`, `intel_cx0_phy_regs.h`, `intel_lt_phy_regs.h`, `icl_dsi_regs.h`,
  `linux/include/drm/intel/intel_pcode_regs.h`, `linux/include/drm/intel/intel_gmd_interrupt_regs.h`.
- Power: `intel_display_power.c`, `intel_display_power_well.c`, `intel_display_power_map.c`, `intel_dmc.c`, `intel_dmc_wl.c`,
  `intel_pmdemand.c`, `linux/drivers/gpu/drm/i915/intel_pcode.c`.
- Clocks and bandwidth: `intel_cdclk.c`, `intel_bw.c`, `intel_dbuf_bw.c`, `intel_dram.c`, `skl_watermark.c`, `intel_wm.c`.
- Planes and pipes: `skl_universal_plane.c`, `intel_cursor.c`, `intel_plane.c`, `intel_fb.c`, `skl_scaler.c`, `intel_pfit.c`,
  `intel_crtc.c`, `intel_display.c`, `intel_vblank.c`, `intel_color.c`, `intel_casf.c`, `intel_dsb.c`, `intel_flipq.c`,
  `intel_fbc.c`, `intel_cmtg.c`.
- Ports and PHYs: `intel_ddi.c`, `intel_ddi_buf_trans.c`, `intel_dpll_mgr.c`, `intel_dpll.c`, `intel_combo_phy.c`, `intel_dpio_phy.c`,
  `intel_mg_phy_regs.h`, `intel_dkl_phy.c`, `intel_snps_phy.c`, `intel_snps_hdmi_pll.c`, `intel_cx0_phy.c`, `intel_lt_phy.c`,
  `intel_tc.c`, `intel_dp.c`, `intel_dp_link_training.c`, `intel_dp_aux.c`, `intel_dp_mst.c`, `intel_hdmi.c`, `intel_hotplug.c`,
  `intel_hotplug_irq.c`, `intel_display_irq.c`, `intel_audio.c`, `intel_pps.c`, `intel_backlight.c`, `intel_gmbus.c`.
- Features: `intel_psr.c`, `intel_alpm.c`, `intel_vdsc.c`, `intel_qp_tables.c`, `intel_vrr.c`, `intel_hdcp.c`, `intel_hdcp_gsc.c`,
  `intel_hdcp_gsc_message.c`, `icl_dsi.c`, `intel_dsi_vbt.c`, `intel_bios.c`, `intel_vbt_defs.h`, `intel_quirks.c`,
  `intel_display_wa.c`, `intel_display_clock_gating.c`.
- Firmware tables and backlight paths: `intel_opregion.c`, `intel_acpi.c`, `intel_dp_aux_backlight.c`, `intel_dsi_dcs_backlight.c`,
  `intel_hti.c`, `intel_display_reset.c`, `intel_fifo_underrun.c`, `intel_lspcon.c`,
  `linux/drivers/gpu/drm/display/drm_dp_dual_mode_helper.c`.
- DRAM decode and user interface: `linux/include/drm/intel/mchbar_regs.h`, `intel_sprite_uapi.c`, `linux/include/uapi/drm/i915_drm.h`.
- Xe driver glue for the same display code: `linux/drivers/gpu/drm/xe/display/`.

Mesa does not program the display engine. The only display-related facts it holds are the framebuffer modifiers and auxiliary
(CCS) surface layouts shared with the display (`mesa/src/intel/isl/isl_drm.c`, `mesa/src/intel/isl/isl.c`), which section 9 refers to.

Sources other than Linux and Mesa (each fact taken from them names its source where it is stated):

- Intel's public Programmer's Reference Manuals (PRMs), "Volume 12: Display" / "Display Engine", from Intel's graphics-for-Linux
  developer reference pages: Skylake (IHD-OS-SKL-Vol 12-05.16), Ice Lake (IHD-OS-ICLLP-Vol 12), Tiger Lake (IHD-OS-TGL-Vol 12-12.21)
  and Alchemist/DG2 (IHD-OS-ACM-Vol 12-3.23). Cited below as "SKL PRM", "ICL PRM", "TGL PRM", "ACM PRM" with the section name. The
  register volumes ("Volume 2c: Command Reference: Registers") of Skylake (IHD-OS-SKL-Vol 2c-05.16, parts 1 and 2) and Ice Lake
  (IHD-OS-ICLLP-Vol 2c-1.20, parts 1 and 2) were read too, cited as "SKL PRM vol 2c" and "ICL PRM vol 2c" (12.6.1, 12.13.2, 12.15.1,
  12.16.1, 15.2); the Tiger Lake and DG2 register volumes could not be obtained (see 19). No PRM is public for Alder Lake, Meteor
  Lake or later display versions.
- `linux-firmware` (`i915/*_dmc*.bin`, `WHENCE`): the DMC image headers were read with a script (8.2, 8.3).
- Two Linux mailing-list patches that are no longer in the tree but record register encodings: "drm/i915/icl: Enable Plane Input CSC
  for YUV to RGB Conversion" (intel-gfx, October 2018) and "drm/i915: Prevent double YUV range correction on HDR planes"
  (intel-gfx, February 2021) (12.13.2).
- `linux/drivers/gpu/drm/xe/xe_pci.c` for the tile count of each device (12, multi-tile parts).

## 3. Hardware overview

### 3.1 Blocks

```
 memory --(GGTT or DPT)--> plane fetch --> DBUF (shared display buffer, 1-4 slices)
                                             |
 planes 1..7 + cursor --> pipe blender --> pipe scalers / panel fitter --> pipe CSC and gamma --> (DSC engine) --> transcoder
                                                                                                                 |
                                       timing generator, VRR, PSR, audio, infoframes, MSA, HDCP                  |
                                                                                                                 v
                                                      DDI port (DP/HDMI/DSI encoder logic, buffer)  --> PHY (combo / MG / Dekel /
                                                                                                         Synopsys / C10 / C20 / LT)
 clocks: CDCLK PLL --> CD clock (display core);  DPLLs / port PLLs / PHY PLLs --> port and pixel clocks
 DMC microcontroller: saves and restores state across DC5/DC6/DC3CO, runs pipe event handlers and flip queues
 MBUS / ABOX: memory interface; SAGV and QGV points set how much memory bandwidth the display may use
```

- **Planes.** Each pipe has up to 7 "universal" planes (any of them can be primary or overlay; formats, tiling, rotation, CCS
  decompression and per-plane colour are uniform) plus a cursor. Plane 1 is the bottom of the stack. Each plane fetches into its share
  of the DBUF and has its own watermarks (12.9).
- **Pipe.** Blends the planes, optionally scales (pipe scalers, 12.3), applies the pipe colour pipeline (degamma, CSC, gamma, 12.13)
  and outputs to a transcoder. Pipes A-D correspond 1:1 to transcoders A-D; versions 9-11 also have a transcoder EDP that can take any
  pipe, versions 11-13 two DSI transcoders, versions 20+ two CMTG (common timing generator) "transcoders" used to keep panels in
  sync during low-power states.
- **Transcoder.** Generates timing (`TRANS_HTOTAL` etc.), and through `TRANS_DDI_FUNC_CTL` selects the port and the protocol (HDMI,
  DVI, DP SST, DP MST, DSI), the bit depth and the sync polarities. It also owns the DP M/N values, infoframes, VRR, PSR, the audio
  stream, HDCP stream encryption and (versions 11+) the DSC engines feeding it.
- **DDI ports.** A port is a digital encoder (A, B, ... and TC1..TC6) with its buffer control `DDI_BUF_CTL`. The port drives a PHY:
  on 9/10 the PHY is integrated in the DDI (Skylake) or the Broxton DPIO PHY; on 11+ either a **combo PHY** (DP, eDP, HDMI, DSI on
  ports A-C/E) or a **Type-C PHY** (MG on version 11, Dekel on 12-13, C10/C20 on 14+ from the "PICA" block, LT on 35); DG2 uses
  Synopsys PHYs on every port.
- **Clocks.** The CD clock runs the display core and must be high enough for the pixel rates (12.8). Each port needs a link clock from
  a PLL: Skylake DPLL0-3, Broxton per-port PLLs, combo PLLs (DPLL0/1/4), MG/Dekel PLLs per Type-C port, the Thunderbolt PLL, or the
  PLL inside the PHY (Synopsys, C10, C20, LT). A **reference clock** is 24 MHz on version 9 and from version 10 on comes from a
  strap: 19.2, 24 or 38.4 MHz (versions 14+ always 38.4).
- **Power.** Display hardware is split into power wells (PG0..PG5, pipe wells, DDI IO, AUX IO, Type-C cold blocking, PICA) that the
  driver requests (15.1). In idle the DMC firmware enters DC5/DC6 (or DC3CO) and turns off everything except the "always-on" logic,
  restoring register state on exit.
- **DBUF/MBUS.** The display buffer is the on-chip memory into which planes prefetch; it is divided into blocks of 512 bytes
  (the watermark arithmetic uses 512-byte blocks on every version, 256-byte blocks for Yf-tiled 8-bit planes on 11+, 12.9.3) and
  allocated per plane by the driver through `PLANE_BUF_CFG` (12.9). From
  version 11 it is split into slices that are powered separately; from version 13, MBUS "joining" merges slices for a single pipe.

### 3.2 Pipe, transcoder, port and PHY relationships

- Pipe *n* drives transcoder *n* (A-D); transcoder EDP (versions 9-11) and the DSI transcoders can be driven by any pipe: the pipe is
  selected in `TRANS_DDI_FUNC_CTL` (EDP input select) or the DSI transcoder's own register.
- A transcoder selects one DDI port in `TRANS_DDI_FUNC_CTL` (port field [30:28] on 9-11, [30:27] on 12+ where the value is port
  index + 1, 0 = none). In DP MST mode several transcoders select the same port; one of them is the "master" and the others name it
  in `TRANS_DDI_FUNC_CTL2` / MST master field (12.5.4).
- Ports map to PHYs (PHY A = 0, B = 1, ... I = 8) by these rules, tried in order (`intel_port_to_phy` in `intel_display.c`):
  version 13+ and port index >= 7 (`PORT_D_XELPD` = 7, `PORT_E_XELPD` = 8): PHY = D + (port - 7); version 13+ and port >= TC1 (3):
  PHY = F + (port - 3); ADL-S and port >= TC1: PHY = B + (port - 3); DG1/Rocket Lake and port >= TC1: PHY = C + (port - 3);
  Jasper/Elkhart Lake port D: PHY A (the two share a PHY, 12.6.1); otherwise PHY = port.
- Which PHYs are combo PHYs: ADL-S A-E; DG1/RKL A-D; JSL/EHL A-C; ADL-P and other versions 11-12 A-B (Ice Lake A-B, ports C-F are MG
  Type-C); none on DG2 and version 14+. Which are Type-C PHYs: never on discrete parts; version 13+ F-I; Tiger Lake D-I; Ice Lake
  C-F; on version 30+ PHY B as well when `EDP_ON_TYPEC` is set. DG2 uses Synopsys PHYs for PHYs A-E (the source treats "PHY <= E"
  as Synopsys although its port TC1 maps to PHY F by the rule above; see Open gaps). Version 14+ non-Type-C ports A/B use C10 PHYs,
  Type-C ports C20 (12.6.5).
- A port's AUX channel is fixed by default (AUX A for port A and so on) but the VBT may remap it.

### 3.3 Revisions at a glance

| Feature | First version |
|---|---|
| Universal planes, pipe scalers, DMC, DBUF and per-plane watermarks, DPLL0-3 | 9 |
| Broxton DPIO PHY and port PLLs, Broxton DSI | 9 (Broxton), 10 |
| Plane colour (`PLANE_COLOR_CTL`), 33-entry degamma | 10 |
| Combo PHYs, MG Type-C PHY, Thunderbolt PLL, DSC (VDSC), Gen11 DSI, 2 DBUF slices, 7 planes, HDR planes, multi-segment gamma | 11 |
| Dekel PHY, DSB (display state buffer), transcoder D, RC (render) CCS with clear colour, `BW_BUDDY`, DC3CO | 12 |
| DPT (display page tables), 4 DBUF slices with MBUS joining, CDCLK crawl (ADL-P) or squash (DG2), Synopsys PHY (DG2), 128b/132b UHBR (DG2) | 13 |
| C10/C20 PHYs (message bus), PM demand, `GMD_ID`, FBC on two pipes | 14 |
| PICA power well, flip queues in pipe DMCs, CMTG, DMC wakelock (opt-in), MDCLK from CDCLK PLL, `XE2LPD_DE_CAP` | 20 |
| CASF sharpness filter, eDP on Type-C, no CDCLK voltage index | 30 |
| LT PHY, DC count enable, DC3CO count | 35 |

## 4. Bus resources

- **MMIO.** All display registers are in BAR 0 (GTTMMADR) of the GPU at the offsets given here; the display uses offsets 0x40000
  to 0x16FFFF (some PHY windows near 0x160000-0x16FFFF, the Dekel PHY at 0x168000-0x16DFFF, the C10/C20 Type-C PHY bus at
  0x16F200+). No forcewake is needed for display registers (they are not in the GT forcewake domains) but the power well holding
  a register must be on (15.1) and, on version 20+ with the wakelock enabled, the DMC must be awake (6.5). The full BAR layout is in
  [MemoryAndSubmission.md](MemoryAndSubmission.md).
- **Memory.** Planes read framebuffers through the global GTT; on version 13+ a plane may instead use a display page table (DPT,
  section 9.3). The DMC firmware is copied into MMIO-mapped program memory (section 8), not system memory. DSB buffers are in GGTT-mapped
  memory (12.16.2).
- **Interrupts.** Display interrupts arrive through the GPU's single MSI/MSI-X vector; the display part is a branch of the GPU master
  interrupt (section 14).
- **Clocks.** Reference clock (strap: 24 MHz on version 9; 19.2/24/38.4 MHz on 10-13, read from `SKL_DSSM` (0x51004) bits [31:29]
  on version 11+; 38.4 MHz on DG2 and on version 14+). The raw clock (used by the panel power sequencer, backlight PWM and GMBUS/AUX
  timing on newer parts) is programmed by the driver in `PCH_RAWCLK_FREQ` (12.8.6).
- **Power.** The display has no separate PCI power state; power wells (15.1) and DC states (15.2) are its power management. The punit
  (pcode) firmware must be told about CD clock and SAGV changes through the pcode mailbox (6.2).
- **Resets.** The display is reset together with the GPU (function-level reset). The "PCH reset handshake" bit tells the display to
  wait for the PCH during reset (7.1).

## 5. Register reference

The complete register tables (offset rule, fields, enumerated values) are generated into two companion files:
[DisplaySkylakeAndLater.Registers.md](DisplaySkylakeAndLater.Registers.md) (display core and features) and
[DisplaySkylakeAndLater.PhyRegisters.md](DisplaySkylakeAndLater.PhyRegisters.md) (PHYs and DSI). Instance indices are: pipe and
transcoder A = 0 ... D = 3, EDP = 4 (accessed through its own block), DSI0 = 5, DSI1 = 6; universal plane 1 = 0 ... 7 = 6; port A = 0
... I = 8, where TC1 = 3 ... TC6 = 8; Type-C port TC1 = 0 ... TC6 = 5. Every register is 32 bits wide and read/write unless the field
list or the text says otherwise.

### 5.1 Address map

| Range | Content |
|---|---|
| 0x41000-0x413FF | `XE2LPD_DE_CAP` (0x41100) and other capability/chicken bits (`DISP_ARB_CTL` is at 0x45000, `GEN9_CLKGATE_DIS_0..4` at 0x46530-0x4653C) |
| 0x42000-0x42FFF | display chicken and clock gating registers (`CHICKEN_PAR1_1`, `CHICKEN_MISC_2`, `CHICKEN_PIPESL_1`, `GEN8_CHICKEN_DCPR_1` 0x46430) |
| 0x44000-0x444FF | display engine interrupts (`GEN8_DE_*`, `GEN11_DE_HPD_*`, `GEN8_DE_PIPE_*` at 0x44400 + 0x10*pipe), `MBUS_CTL` 0x4438C, DBUF slices 3/4 |
| 0x45000-0x456FF | `DBUF_CTL_S1/S2` (0x45008, 0x44FE8), `MBUS_ABOX_CTL`, `BW_BUDDY_*` (0x45130), `HSW_PWR_WELL_CTL1..4` (0x45400-0x4540C), ICL AUX/DDI well groups (0x45440, 0x45450), DC state (`DC_STATE_EN` 0x45504, `DC_STATE_DEBUG` 0x45520), `XELPDP_INITIATE_PMDEMAND_REQUEST` 0x45230/0x45234, `PIPEDMC_CONTROL` 0x45250 |
| 0x46000-0x464FF | clocks: `CDCLK_CTL` 0x46000, `CDCLK_SQUASH_CTL` 0x46008, `LCPLL1/2_CTL` 0x46010/0x46014, `TBT_PLL_ENABLE` 0x46020, `MG_PLL_ENABLE` 0x46030+, `ICL_DPLL_ENABLE` 0x46010+, `BXT_DE_PLL_ENABLE` 0x46070, `DDI_CLK_SEL` 0x46100+, `TRANS_CLK_SEL` 0x46140+ |
| 0x4F000-0x4FFFF | `GEN9_*` and memory-latency related registers (`UAIMI_SPR1`), MBUS DBOX |
| 0x51000-0x5100F | fuses and straps: `SKL_DFSM` 0x51000, `SKL_DSSM` 0x51004 |
| 0x510A0 | `GMD_ID_DISPLAY` |
| 0x5F000-0x5FFFF | pipe DMC registers (version 13+) |
| 0x60000-0x6FFFF | transcoders: A 0x60000, B 0x61000, C 0x62000, D 0x63000, EDP 0x6F000, DSI0 0x6B000, DSI1 0x6B800; DDI ports `DDI_BUF_CTL` 0x64000 + 0x100*port, `DP_TP_CTL` 0x64040+, buffer translations 0x64E00+, AUX 0x64010 + 0x100*port, PICA C10/C20 ports A/B (version 14) 0x64000-0x641FF |
| 0x6C000-0x6D0FF | Skylake DPLL control (`DPLL_CTRL1` 0x6C058, `DPLL_CTRL2` 0x6C05C, `DPLL_STATUS` 0x6C060, CFGCR 0x6C040+), `BXT_DE_PLL_CTL` 0x6D000, BXT PHY (0x6C000, 0x162000, 0x163000) |
| 0x68000-0x69FFF | pipe scalers: `SKL_PS_CTRL` at 0x68180 + 0x800*pipe + 0x100*scaler, sharpness filter `SHARPNESS_CTL` 0x682B0 + 0x800*pipe |
| 0x49000-0x4BFFF | pipe colour: CSC 0x49010 + 0x100*pipe, gamma/degamma LUTs and `GAMMA_MODE` at 0x4A400-0x4A4FF + 0x800*pipe |
| 0x70000-0x73FFF | pipes and planes: pipe A 0x70000, B 0x71000, C 0x72000, D 0x73000; within a pipe: cursor +0x80, plane *n* +0x180 + 0x100*(n-1) (`PLANE_CTL` 0x70180) |
| 0x80000-0x8FFFF | DMC program memory (0x80000) and DMC registers (0x8F000-0x8FFFF) |
| 0x90000-0x9FFFF | pipe DMC A/B program memory on version 12 (0x90000, 0x98000) |
| 0xC0000-0xCFFFF | south display: hot-plug (`SHOTPLUG_CTL_DDI` 0xC4030, `SHOTPLUG_CTL_TC` 0xC4034), `PCH_RAWCLK_FREQ` 0xC6204, GMBUS 0xC5100, panel power sequencer 0xC7200, backlight 0xC8250 |
| 0x101000-0x10FFFF | `GU_CNTL_PROTECTED` 0x10100C, `HIP_INDEX_REG0/1` 0x1010A0/0x1010A4, punit mailbox 0x138124 |
| 0x162000-0x16FFFF | combo PHY blocks (0x162000 PHY A, 0x6C000 PHY B, 0x160000 PHY C, 0x161000 PHY D, 0x16B000 PHY E; Registers in PhyRegisters companion), `ICL_DPCLKA_CFGCR0` 0x164280, combo PLL configuration 0x164000+, Synopsys PHY (DG2) 0x168000+, MG PHY 0x168000+ (ICL), Dekel 0x168000-0x16DFFF, Type-C C20 message bus 0x16F200 + 0x200 per port, `PICA_PHY_CONFIG_CONTROL` 0x16FE68 |

### 5.2 Instance offset rules worth knowing by heart

- Per pipe: `base + 0x1000 * pipe` (pipe registers at 0x70000+ and many at 0x44400+ with stride 0x10).
- Per transcoder: the table above (not a stride: EDP and DSI are separate blocks).
- Per universal plane the block starts at `0x70180 + 0x1000 * pipe + 0x100 * plane` (plane = 0 for plane 1): `PLANE_CTL` +0x0,
  `PLANE_STRIDE` +0x8, `PLANE_POS` +0xC, `PLANE_SIZE` +0x10, `PLANE_KEYVAL` +0x14, `PLANE_KEYMSK` +0x18, `PLANE_SURF` +0x1C,
  `PLANE_KEYMAX` +0x20, `PLANE_OFFSET` +0x24, `PLANE_PIXEL_NORMALIZE` +0x28, `PLANE_SURFLIVE` +0x2C, `PLANE_CC_VAL` +0x34 (two
  dwords), `PLANE_AUX_DIST` +0x40, `PLANE_CUS_CTL` +0x48, `PLANE_COLOR_CTL` +0x4C, `PLANE_WM(level)` +0xC0 + 4*level,
  `PLANE_CHICKEN` +0xEC, `PLANE_MIN_BUF_CFG` +0xF4, `PLANE_BUF_CFG` +0xFC. The watermark, transition and SAGV watermark registers
  and the others are in the companion, which is authoritative.
- Pipe scalers: `SKL_PS_CTRL` at `0x68180 + 0x800 * pipe + 0x100 * scaler`; in the same block `PS_WIN_POS` -0x10, `PS_WIN_SZ` -0xC,
  `PS_VPHASE` +0x8, `PS_HPHASE` +0x14, coefficient index/data set *s* +0x18/+0x1C + 8*s.
- Ports: `0x64000 + 0x100 * port` (`DDI_BUF_CTL`, `DDI_AUX_CTL` +0x10, `DP_TP_CTL` +0x40, `DP_TP_STATUS` +0x44); on version 12+ the
  DP transport registers moved to the transcoder (`TGL_DP_TP_CTL` 0x60540 + transcoder block).
- On version 20+ the PICA port registers of non-Type-C ports A/B are re-indexed into the Type-C range (port A uses index 7, B index 8,
  through the `__xe2lpd_port_idx` rule: index = port for TC ports, 7 + port for A and B).

### 5.3 Registers by function (where each is described)

| Function | Key registers | Section |
|---|---|---|
| Identification | `GMD_ID_DISPLAY`, `SKL_DFSM`, `XE2LPD_DE_CAP`, `GU_CNTL_PROTECTED`, `PICA_PHY_CONFIG_CONTROL` | 1.3, 1.4 |
| Power wells, DC states | `HSW_PWR_WELL_CTL*`, `ICL_PWR_WELL_CTL_AUX*`, `ICL_PWR_WELL_CTL_DDI*`, `SKL_FUSE_STATUS`, `DC_STATE_EN`, `DC_STATE_DEBUG`, `XE2LPD_PICA_PW_CTL` | 15.1, 15.2 |
| CD clock | `CDCLK_CTL`, `LCPLL1_CTL`, `DPLL_CTRL1`, `BXT_DE_PLL_CTL`, `BXT_DE_PLL_ENABLE`, `CDCLK_SQUASH_CTL`, `CDCLK_PLL_ENABLE` | 12.8 |
| Display PLLs | `DPLL_CTRL1/2`, `DPLL_STATUS`, `DPLL_CFGCR1/2`, `ICL_DPLL_ENABLE`, `ICL_DPLL_CFGCR0/1` (and TGL/RKL/DG1/ADL-S variants), `MG_PLL_*`, `DKL_PLL_*`, `TBT_PLL_ENABLE`, `ICL_DPCLKA_CFGCR0`, `DDI_CLK_SEL` | 12.4 |
| Ports | `DDI_BUF_CTL`, `DDI_BUF_TRANS_*`, `DP_TP_CTL`, `DP_TP_STATUS`, `TRANS_DDI_FUNC_CTL`, `TRANS_DDI_FUNC_CTL2`, `TRANS_CLK_SEL`, `TRANS_MSA_MISC` | 12.5 |
| PHYs | combo `ICL_PORT_*`, BXT `BXT_PORT_*`, MG `MG_*`, Dekel `DKL_*`, Synopsys `SNPS_PHY_*`, C10/C20 `XELPDP_PORT_*` and message-bus addresses, LT | 12.6 |
| Type-C | `PORT_TX_DFLEXDPSP`, `PORT_TX_DFLEXDPPMS`, `PORT_TX_DFLEXDPCSSS`, `PORT_TX_DFLEXPA1`, `TCSS_DDI_STATUS`, `XELPDP_PORT_BUF_CTL1` ownership bits | 12.7 |
| Planes | `PLANE_*`, `CUR_*` | 12.2 |
| Scalers | `PS_*` (`SKL_PS_*`) | 12.3 |
| Pipe and transcoder timing | `TRANS_HTOTAL`, `TRANS_HBLANK`, `TRANS_HSYNC`, `TRANS_VTOTAL`, `TRANS_VBLANK`, `TRANS_VSYNC`, `TRANS_VSYNCSHIFT`, `PIPESRC`, `TRANSCONF`, `PIPE_MISC`, `PIPE_DATA_M1/N1`, `PIPE_LINK_M1/N1`, `TRANS_SET_CONTEXT_LATENCY` | 12.1 |
| Watermarks, DBUF, MBUS | `PLANE_WM*`, `CUR_WM*`, `PLANE_BUF_CFG`, `CUR_BUF_CFG`, `DBUF_CTL_S`, `MBUS_CTL`, `MBUS_ABOX_CTL`, `PIPE_MBUS_DBOX_CTL`, `BW_BUDDY_*` | 12.9 |
| Colour | `PIPE_CSC_*`, `PRE_CSC_GAMC_*`, `PREC_PAL_*`, `GAMMA_MODE`, `CGM_*`, `PLANE_INPUT_CSC_*`, `PLANE_PRE_CSC_GAMC_*`, `PLANE_POST_CSC_GAMC_*` | 12.13 |
| DSC | `DSCA_*`, `DSCC_*`, `ICL_DSC0_*`, `ICL_DSC1_*` (picture parameter set registers) | 12.10 |
| PSR / Panel Replay | `EDP_PSR_*`, `TRANS_PSR2_*`, `PSR2_MAN_TRK_CTL`, `ALPM_CTL`, `TRANS_DP2_*` | 12.11 |
| VRR | `TRANS_VRR_*`, `TRANS_PUSH` | 12.12 |
| HDCP | `HDCP_*`, `HDCP2_*`, `PORT_HDCP_*`, `TRANS_HDCP_*` | 12.14 |
| DSI | `ICL_DSI_*`, `DSI_TRANS_FUNC_CONF`, `DSI_CMD_*` | 12.15 |
| AUX, GMBUS, PPS, backlight, audio, FBC, DSB, CRC | `DP_AUX_CH_*`, `GMBUS*`, `PP_*`, `BLC_*`, `AUD_*`, `ILK_DPFC_*`, `DSB_*`, `PIPE_CRC_*` | 12.16 |
| DMC | `DMC_PROGRAM`, `DMC_SSP_BASE`, `DMC_HTP_SKL`, `DMC_EVT_HTP`, `DMC_EVT_CTL`, `PIPEDMC_*`, `DMC_WAKELOCK*` | 8, 6.5 |
| Interrupts | `GEN8_DE_*`, `GEN11_DE_HPD_*`, `SDE*`, `PICAINTERRUPT_*`, `GEN11_GU_MISC_*` | 14 |
| PM demand (version 14+) | `XELPDP_INITIATE_PMDEMAND_REQUEST(0/1)`, `GEN12_DCPR_STATUS_1` | 15.4 |

## 6. Access patterns

### 6.1 Plain MMIO and double-buffered registers

Display registers are plain 32-bit MMIO. Most pipe, plane and transcoder registers are **double buffered**: a write goes to an
"armed" copy that the hardware latches at the start of the next vertical blank. For universal planes and cursors, writing the
surface address register (`PLANE_SURF`, `CUR_BASE`) is the arming write: all other plane registers written since the last latch are
applied together with it at the next vblank (or immediately if the pipe is off). Program the other plane registers first and
`PLANE_SURF` last. Scalers latch with the plane or pipe they are attached to. Watermark and `PLANE_BUF_CFG` registers latch at the
vblank too; their ordering rules are in 12.9.

Some registers are "self-arming" or single-buffered (`DDI_BUF_CTL`, PLL registers, power well registers, `TRANS_DDI_FUNC_CTL`);
program them only while the function is off as each section says.

Posting reads: after programming a sequence that must take effect before a delay or a poll, read back any register of the same block
so that the writes have left the CPU write buffers.

Polls in this document are written "wait until X (timeout T)": read the register in a loop, with short sleeps for timeouts in the
millisecond range, and treat expiry as a failure of the operation.

### 6.2 Pcode (punit) mailbox

The display tells the power management firmware (pcode) about CD clock changes, SAGV, memory latencies and some other things through
the GT mailbox:

| Register | Offset | Content |
|---|---|---|
| `GEN6_PCODE_MAILBOX` | 0x138124 | [31] READY (busy), [23:16] PARAM2, [15:8] PARAM1, [7:0] COMMAND; on version 7+ the low bits [7:0] of the register read back the error code after completion |
| `GEN6_PCODE_DATA` | 0x138128 | data 0 |
| `GEN6_PCODE_DATA1` | 0x13812C | data 1 |

Protocol:

1. If READY is set, the mailbox is busy: fail (or retry later).
2. Write the data registers (DATA0, and DATA1 or 0).
3. Write `READY | command` (with PARAM1/PARAM2 as the command needs) to the mailbox register.
4. Wait until READY clears. Timeouts: 500 µs busy-wait first, then up to 20 ms with sleeps for reads; 1 ms default for writes; some
   commands use longer.
5. Read DATA0 (and DATA1) for the reply, and the error code from `MAILBOX & 0xFF`: 0 success, 1 illegal command, 2 timeout,
   3 illegal data, 4 illegal subcommand, 6 locked, 0x10 frequency/ratio out of range, 0x11 request rejected. Map any non-zero code
   to a failure.

"Request until acknowledged" pattern (used for `SKL_PCODE_CDCLK_CONTROL` and SAGV control): repeat the write of a request and
compare `(reply & reply_mask) == reply_value`; poll every 10 µs or so until it matches, for up to `timeout_base` ms, then keep
retrying with preemption allowed for up to a further 50 ms (3 ms base for the CD clock request, 1 ms for SAGV). A non-zero mailbox
error ends the loop with failure.

Discrete parts (DG1 and later): before the first mailbox use, wait for pcode to report it is initialised: send command
`DG1_PCODE_STATUS` (0x7E) with PARAM1 = `DG1_UNCORE_GET_INIT_STATUS` until the returned data bit `DG1_UNCORE_INIT_STATUS_COMPLETE`
is set (values in the Registers companion). Linux allows up to 180 s for this.

Commands the display uses:

| Command | Value | Data | Purpose |
|---|---|---|---|
| `SKL_PCODE_LOAD_HDCP_KEYS` | 0x5 | write 1 | load HDCP 1.4 keys (version 9 except Broxton; others use `HDCP_KEY_CONF`; 12.14) |
| `GEN9_PCODE_READ_MEM_LATENCY` | 0x6 | read; DATA0 = levels 0-3 (8 bits each), then read again with DATA0 = 1 for levels 4-7 | memory latencies for watermarks (12.9.2) |
| `SKL_PCODE_CDCLK_CONTROL` | 0x7 | write `SKL_CDCLK_PREPARE_FOR_CHANGE` (0x3), reply ready bit `SKL_CDCLK_READY_FOR_CHANGE` (0x1); then write the voltage level | CD clock voltage (12.8) |
| `ICL_PCODE_MEM_SUBSYSYSTEM_INFO` | 0xD | read with PARAM1 = 0 (global info), PARAM1 = 1 and PARAM2 = point (QGV point *point*), or PARAM1 = 2 (ADL-S+ PSF GV info) | DRAM type, channels, QGV points (12.9.4) |
| `ICL_PCODE_SAGV_DE_MEM_SS_CONFIG` | 0xE | write the mask of QGV points the display does *not* allow in DATA0 [7:0] and (ADL-S class) the disallowed PSF GV points in [10:8]; reply [1:0] QGV status and [3:2] PSF status: 0 safe, 1 poll again, 2 rejected | restrict SAGV points (12.9.4) |
| `HSW_PCODE_DE_WRITE_FREQ_REQ` | 0x17 | write 0x80000000 before, then the voltage level after; both writes with a 2 ms completion time-out | Broxton/Gemini Lake CD clock (12.8) |
| `GEN9_PCODE_SAGV_CONTROL` | 0x21 | write `GEN9_SAGV_DISABLE` (0x0) / `GEN9_SAGV_ENABLE` (0x3); reply mask `GEN9_SAGV_IS_DISABLED` (0x1) | SAGV on/off (version 9-11; 12.9.4) |
| `GEN12_PCODE_READ_SAGV_BLOCK_TIME_US` | 0x23 | read; DATA0 = time in µs | SAGV block time (12.9.4) |
| `TGL_PCODE_TCCOLD` | 0x26 | write 0 = block TC-cold, bit 0 set = unblock; reply bit 0 set = TC-cold exit failed | Type-C (12.7) |
| `ICL_PCODE_EXIT_TCCOLD` | 0x12 | write 0 | Ice Lake Type-C legacy AUX (15.1) |
| `SKL_PCODE_CDCLK_CONTROL` (DG2 form) | 0x7 | request-until-acknowledged with DATA0 = update mask: CD clock in MHz [25:16] (maximum 0x28D = 653), active pipe count [30:28], voltage level [1:0] (3 = maximum), bit 27 = CD clock field valid, bit 31 = pipe count field valid; reply mask and value 0x1 (`SKL_CDCLK_READY_FOR_CHANGE`), 3 ms base timeout | DG2 CD clock notify (12.8) |

The exact command numbers and fields of every pcode command are in the Registers companion (`intel_pcode_regs.h` table).

### 6.3 C10/C20 PHY message bus (version 14 and later)

The C10 and C20 PHYs (and on version 35 the LT PHY, 12.6.6) are not memory mapped. Each port has, per PHY lane pair ("lane 0" serves
TX lanes 0-1, "lane 1" TX lanes 2-3), a message-bus master interface in MMIO:

| Register | Ports A/B (version 14) | Type-C ports (and A/B on version 20+, index 7/8) | Fields |
|---|---|---|---|
| `XELPDP_PORT_M2P_MSGBUS_CTL(port, lane)` | 0x64040 / 0x64140 + 4*lane | 0x16F240 + 0x200*(idx-3) + 4*lane | [31] TRANSACTION_PENDING; [30:27] command: 1 write uncommitted, 2 write committed, 3 read; [24] P2P pending; [23:16] data; [15] TRANSACTION_RESET; [11:0] PHY address |
| `XELPDP_PORT_P2M_MSGBUS_STATUS(port, lane)` | M2P + 8 | M2P + 8 | [31] RESPONSE_READY (write 1 to clear); [30:27] response: 4 read ack, 5 write ack; [23:16] read data; [15] ERROR_SET (write 1 to clear) |
| `XELPDP_PORT_MSGBUS_TIMER(port, lane)` | 0x640D8 / 0x641D8 + 4*lane | 0x16F258 + 0x200*(idx-3) + 4*lane | [31] TIMED_OUT; [23:0] timer value; program 0xA000 before any transaction |

Rules: the DMC must not enter DC5/DC6 and PSR must be paused during PHY transactions (hold DC off; 15.2). Program the timer field of
both lanes to 0xA000 first.

Read of PHY address `a` on lane `l`:

1. Wait until `M2P_MSGBUS_CTL.TRANSACTION_PENDING` is clear (1 ms); on timeout do a bus reset (below) and fail this try.
2. Clear `RESPONSE_READY` and `ERROR_SET` in `P2M_MSGBUS_STATUS` (write 1s).
3. Write `M2P_MSGBUS_CTL = PENDING | command 3 (read) | address a`.
4. Wait until `RESPONSE_READY` is set (1 ms). On timeout: check `MSGBUS_TIMER.TIMED_OUT` (if clear, the PHY did not answer at all),
   bus reset, fail. If `ERROR_SET` is set or the response type is not 4 (read ack): bus reset, fail.
5. Clear the response flags again; data is `P2M_MSGBUS_STATUS[23:16]`.
6. On versions below 30, do a bus reset after every successful transaction as well (a workaround to leave the bus in a known state).
7. Retry steps 1-6 up to three times.

Write of `d` to address `a`: steps 1-2 as above; write `PENDING | command (1 = uncommitted, 2 = committed) | d << 16 | a`; wait for
`PENDING` to clear (1 ms). For a committed write wait for a response of type 5 (write ack) as in step 4; for an uncommitted write only
check that `ERROR_SET` is clear. Then steps 5-7. "Committed" writes are acknowledged by the PHY; use uncommitted writes only inside a
burst that ends with a committed write (for C10 PLL bytes every fourth byte is committed).

Bus reset: write `M2P_MSGBUS_CTL = TRANSACTION_RESET`, wait until it reads back clear (1 ms), clear the response flags.

Read-modify-write of a PHY byte: read, compute `(old & ~clear) | set`, write only if different.

C20 SRAM access (16-bit words through 8-bit registers; addresses in the PhyRegisters companion): write = write address high byte
to `PHY_C20_WR_ADDRESS_H`, low byte to `_L`, data high to `PHY_C20_WR_DATA_H` (all uncommitted), data low to `_L` committed. Read =
write the address to `PHY_C20_RD_ADDRESS_H/L` (low byte committed), then read `PHY_C20_RD_DATA_H` and `_L`.

C10 vendor register access: before writing C10 vendor registers set `C10_VDR_CTRL_MSGBUS_ACCESS` in `PHY_C10_VDR_CONTROL(1)`
(committed rmw on the lanes concerned); after the writes set `C10_VDR_CTRL_UPDATE_CFG` (plus `C10_VDR_CTRL_MASTER_LANE` on the master
lane when programming the PLL) in the same register to make the PHY load them.

Which lanes belong to the display: all of them, except in DP-alt mode with pin assignment D (at most 2 DP lanes), where only lane 0
(TX 0-1) is the display's and lane 1 belongs to USB; never touch the USB lane.

### 6.4 Dekel PHY index window (version 12-13 Type-C)

Each Dekel (DKL) PHY has 16 KB of registers but only a 4 KB window per port in MMIO at `0x168000 + 0x1000 * tc_port` (TC1 = 0).
A PHY-internal address `o` (bits [15:12] = bank, [11:0] = offset) is accessed as:

1. Write the bank into the port's byte of the HIP index register: `HIP_INDEX_REG0` (0x1010A0) for tc_port 0-3,
   `HIP_INDEX_REG1` (0x1010A4) for tc_port 4-5; the value is `bank << (8 * (tc_port % 4))`. The Linux driver writes the whole
   register (other ports' bytes become 0), which is safe only if every access sets the index first.
2. Read or write MMIO `0x168000 + 0x1000 * tc_port + (o & 0xFFF)`.

Steps 1 and 2 must not be interleaved with another Dekel access, from any CPU: serialise all Dekel accesses with one lock. The PHY
register list (with internal offsets) is in the PhyRegisters companion. Ice Lake MG PHY registers are directly mapped and need no
window.

### 6.5 DMC wakelock (version 20 and later)

On Lunar Lake (opt-in) and Panther Lake and later (default) the DMC can keep the display in DC5/DC6 while the driver touches
registers; the driver must then wake it for accesses to some ranges. Setup: with the DMC firmware loaded, set `DMC_WAKELOCK_CFG` (0x8F1B0)
bit 31 (enable) immediately before writing a DC5, DC6 or DC3CO value into `DC_STATE_EN`. When disabling DC states: take the lock,
write `DC_STATE_EN` = 0, release the lock, then clear the enable bit (release any lock still held first; clearing `REQ` is allowed
with users outstanding). If the lock was wanted before the enable bit was set, take it right after setting the bit.

Taking the lock (when a DC5/DC6/DC3CO state is enabled and the register is in a covered range):

1. Write `DMC_WAKELOCK1_CTL` (0x8F140) bit 31 REQ = 1.
2. Wait until bit 15 ACK = 1 (5 ms).
3. Access the registers. Release by clearing REQ and waiting for ACK = 0 (5 ms). Linux holds the lock for 5 ms after the last access
   to avoid churn.

Registers that need the lock (offsets inclusive):

- Always while any DC state is enabled: 0x44400-0x4447F (pipe interrupt registers) and 0x60000-0x7FFFF (transcoders, ports, pipes,
  planes), which are powered off in DC states.
- With DC5 or DC6 enabled, also: 0x45500 (`DC_STATE_SEL`), 0x457A0-0x457B0 (DC residency counters), 0x45504 (`DC_STATE_EN`),
  0x45400-0x4540C (`PWR_WELL_CTL_*`), 0x454F0 (retention control), the DBUF/MBUS registers 0x44300, 0x44304, 0x44F00, 0x44F04,
  0x44FE8, 0x45008, the CD clock registers 0x46070, 0x46000, 0x46008, 0x6FA88 and 0x6FB88, 0x46430 and 0x46434 (`CHICKEN_DCPR_1/2`),
  0x454A0 (`CHICKEN_DCPR_4`), 0x42084 and 0x42088 (`CHICKEN_MISC_2/3`), 0x46160 (`CMTG_CLK_SEL`), 0x8F000-0x8FFFF (main DMC
  registers) and 0x45230 (PM demand request).
- With DC3CO enabled instead: 0x454A0, 0x45504, the six DBUF/MBUS registers above, 0x46070, 0x46000, 0x46008, 0x8F000-0x8FFFF, and
  the first registers of each pipe's timing block: 0x70000, 0x70004, 0x70014, 0x70018 and the same offsets at 0x71000, 0x72000,
  0x73000, 0x7B000 and 0x7C000.

Taking the lock around every display register access while DC states are enabled is also correct, only slower.

## 7. Initialization

### 7.1 Display core initialisation (power-on, resume, driver load)

The order below is for version 11 and later; the differences for 9/10 follow.

1. Disable DC states: write `DC_STATE_EN` = 0 (DC5/DC6/DC3CO and DC9 cleared) with the rewrite loop of 15.2, and hold the "DC off"
   power domain for the whole initialisation.
2. Wa_14011294188 (PCH types from Tiger Point up to before DG1, i.e. TGP and ADP): set `PCH_DPMGUNIT_CLOCK_GATE_DISABLE` in
   `SOUTH_DSPCLK_GATE_D` (0xC2020).
3. PCH reset handshake: in `HSW_NDE_RSTWRN_OPT` (0x46408) set `RESET_PCH_HANDSHAKE_ENABLE` (bit 4) if a PCH with south display is
   present (not on Broxton/Gemini Lake, where it must be 0); on versions 14 to 30 also set `MTL_RESET_PICA_HANDSHAKE_EN` (bit 6);
   on version 35 neither bit is set (field values in the Registers companion).
4. Combo PHY initialisation (versions 11-13 with combo PHYs, 12.6.1).
5. Enable power well 1 (and on 9-10 also MISC_IO; version 20+ also the PICA well when a Type-C/PICA port is used later) per 15.1.
   On version 14, clear `HOLD_PHY_PG1_LATCH` and `HOLD_PHY_CLKREQ_PG1_LATCH` in `DC_STATE_EN` afterwards.
   Version 30+: read `PICA_PHY_CONFIG_CONTROL` bit 31 (`EDP_ON_TYPEC`): when set, eDP may be wired to the Type-C PHY of port B
   (TC PHY "B"), which then is treated as a Type-C PHY (3.2) with the eDP rate table of the C20 PHY (PllTables companion).
6. Initialise the CD clock (12.8.4): read out what the firmware left; if it is not a valid configuration, program the bypass/minimum
   configuration.
7. Version 12 and DG2: set `DBUF_TRACKER_STATE_SERVICE` = 8 in every `DBUF_CTL_S(slice)`.
8. Enable DBUF slice S1 (and any slice already in use) per 12.9.5; on version 14+ tell PM demand (15.4) how many slices are on.
9. Initialise MBUS (12.9.5): on version 11-13 except ADL-P, read-modify-write `MBUS_ABOX_CTL` (0x45038), and `MBUS_ABOX1_CTL`
   (0x45048) / `MBUS_ABOX2_CTL` (0x4504C) for the ABOX instances present (on version 12 always ABOX0 as well), with BT credit pool 1
   [4:0] = 16, BT credit pool 2 [12:8] = 16, B credit [19:16] = 1, BW credit [21:20] = 1.
10. Version 12+ integrated parts and DG1 (not other discrete parts): program the BW buddy page masks (12.9.5).
11. DG2: wait for Synopsys PHY calibration (12.6.4).
12. Battlemage (14.01), before any plane or cursor is enabled: program `BMG_DARB_HALF_BLK_END_BURST` (bit 27) of `CHICKEN_MISC_2`
    (0x42084). The reference performs a read-modify-write that clears bit 27 and sets bit 0, which looks like a swapped argument:
    the patch that added it was titled "Add missing chicken bit register programming" (v2) and "Configure CHICKEN_MISC_2 before
    enabling planes" (v3, April 2024), which reads as setting the named bit. No public specification covers Battlemage, so which
    value the hardware wants is an open gap (19).
13. On resume, reload the DMC firmware (8.4) if its program memory was lost.
14. Wa_14011508470 (display versions 12.00 to 13.00: Tiger Lake, Rocket Lake, DG1, ADL-S, ADL-P, DG2): set the `DCPR_CLEAR_MEMSTAT_DIS`,
    `DCPR_SEND_RESP_IMM`, `DCPR_MASK_LPMODE` and `DCPR_MASK_MAXLATENCY_MEMUP_CLR` bits of `GEN11_CHICKEN_DCPR_2` (0x46434).
15. Wa_14011503030 (version 13): write `XELPD_DISPLAY_ERR_FATAL_MASK` (0x4421C) = 0xFFFFFFFF.
16. Wa_15013987218 (version 20): toggle `PCH_GMBUSUNIT_CLOCK_GATE_DISABLE` in `SOUTH_DSPCLK_GATE_D` (set
    then clear) once.
17. Set up interrupts (14), hot-plug (14.3), then probe the outputs from the VBT (8.6).

Version 9 (Skylake class): DC off; PCH reset handshake; enable PW1 and MISC_IO; CD clock init (12.8.3); enable DBUF slice S1; load
the DMC on resume. Broxton/Gemini Lake: the same, with handshake = 0, and the Broxton DPIO PHYs are initialised when their common
lane well is enabled (12.6.2). Wa #1183 does not belong here; it is part of CD clock changes and DC entry (15.2).

Uninitialisation (before suspend or unload) is the reverse: disable DC states, disable MBUS joining, disable all DBUF slices, CD clock
to the bypass/minimal configuration (`DPLL0`/CD PLL off), disable PW1 (wait 10 µs afterwards), uninitialise the combo PHYs.

### 7.2 Reading out the firmware's (GOP/VBIOS) configuration

At driver load the UEFI GOP or VBIOS normally leaves one pipe running. To take over without a flicker read: power well request bits
(BIOS register `HSW_PWR_WELL_CTL1` and the AUX/DDI BIOS groups; move them to the driver register), the CD clock (12.8.4), the enabled
PLLs and their configuration (12.4), `TRANS_DDI_FUNC_CTL` of each transcoder, the timings, the plane registers and the DBUF
allocation; then either keep it or disable it in the order of 12.5.1.

### 7.3 Boot order summary

1. Identify (1.2-1.4) and detect the PCH (1.5); read the VBT (8.6).
2. Core init (7.1), DMC load (8), power well take-over (15.1).
3. Read memory information and QGV points from pcode; compute bandwidth limits (12.9.4).
4. Initialise Type-C ports (12.7) and hot-plug; register outputs.
5. Read out and keep or disable the firmware's mode; then normal mode sets.

## 8. Firmware: the DMC, the VBT and the ACPI OpRegion

### 8.1 What it does

The DMC (called CSR on Skylake) is a small controller in the display engine. Its firmware implements the DC5, DC6 and DC3CO states
(saving and restoring display registers, powering wells down and up), and on version 12+ separate "pipe DMC" programs per pipe that
run event handlers (used for flip queues on version 20+, PSR/Panel Replay helpers and the like). The display works without it, but
DC5/DC6 and runtime power saving are then not available. Firmware files come from the `linux-firmware` repository, directory `i915/`.

### 8.2 Firmware files

| Platform | File | Max payload (bytes) |
|---|---|---|
| Version 35 (Nova Lake) | `i915/xe3p_lpd_dmc.bin` | 0x8000 |
| Version 30.02 (Wildcat Lake) | `i915/xe3lpd_3002_dmc.bin` | 0x8000 |
| Version 30 (Panther Lake) | `i915/xe3lpd_dmc.bin` | 0x8000 |
| Version 20 (Lunar Lake) | `i915/xe2lpd_dmc.bin` | 0x8000 |
| Battlemage (14.01) | `i915/bmg_dmc.bin` | 0x7000 |
| Meteor/Arrow Lake (14) | `i915/mtl_dmc.bin` | 0x7000 |
| DG2 | `i915/dg2_dmc_ver2_08.bin` | 0x20000 |
| Alder Lake-P/N, Raptor Lake-P/U | `i915/adlp_dmc.bin`, fallback `i915/adlp_dmc_ver2_16.bin` | 0x20000 |
| Alder Lake-S, Raptor Lake-S | `i915/adls_dmc_ver2_01.bin` | 0x6000 |
| DG1 | `i915/dg1_dmc_ver2_02.bin` | 0x6000 |
| Rocket Lake | `i915/rkl_dmc_ver2_03.bin` | 0x6000 |
| Tiger Lake | `i915/tgl_dmc_ver2_12.bin` | 0x6000 |
| Ice Lake, Jasper/Elkhart Lake | `i915/icl_dmc_ver1_09.bin` | 0x6000 |
| Gemini Lake | `i915/glk_dmc_ver1_04.bin` | 0x4000 |
| Kaby Lake, Coffee Lake, Comet Lake | `i915/kbl_dmc_ver1_04.bin` | 0x3000 |
| Skylake | `i915/skl_dmc_ver1_27.bin` | 0x3000 |
| Broxton | `i915/bxt_dmc_ver1_07.bin` | 0x3000 |

Jasper Lake and Elkhart Lake use the Ice Lake file: the driver picks `icl_dmc_ver1_09.bin` for every display version 11 part, and
`linux-firmware` ships no DMC image of their own (its `i915/` directory and `WHENCE` list only GuC and HuC images for Elkhart Lake,
`ehl_guc_*`/`ehl_huc_*`). The file is not loaded if the DMC is fused off (1.4).

### 8.3 File format

All multi-byte fields are little endian. The file is: a CSS header, a package header with a table of firmware entries, then one or
more DMC images.

**CSS header** (128 bytes, at offset 0):

| Offset | Size | Field |
|---|---|---|
| 0x00 | 4 | module type (0x9 for DMC) |
| 0x04 | 4 | header length in dwords (must be 32, i.e. 128 bytes) |
| 0x08 | 4 | header version (0x10000) |
| 0x0C | 4 | module id |
| 0x10 | 4 | module vendor |
| 0x14 | 4 | date (BCD yyyymmdd) |
| 0x18 | 4 | size in dwords (header + payload) |
| 0x1C | 4 | key size |
| 0x20 | 4 | modulus size |
| 0x24 | 4 | exponent size |
| 0x28 | 48 | reserved (12 dwords) |
| 0x58 | 4 | firmware version: major << 16 \| minor |
| 0x5C | 32 | reserved (8 dwords) |
| 0x7C | 4 | kernel header info (not used) |

Only the header length and the version are used by the loader. The images carry no signature: the TGL PRM ("DMC Firmware Package",
CSS header) marks the key size, modulus size and exponent size fields "not used", and in every DMC image in `linux-firmware`
(`i915/skl_*` through `xe3p_lpd_dmc.bin`, read with a script) all three fields are 0 and the file holds no key or signature block
after the CSS header. The driver copies the payload into the program storage and the DMC runs it without authentication.

**Package header** (immediately after the CSS header):

| Offset | Size | Field |
|---|---|---|
| 0x00 | 1 | header length in dwords |
| 0x01 | 1 | header version: 1 (up to 20 entries) or 2 (up to 32 entries) |
| 0x02 | 10 | reserved |
| 0x0C | 4 | number of valid entries |
| 0x10 | 12 * max entries | firmware info entries |

The package length must equal `header length * 4`, which must equal 16 + 12 * (20 or 32). Each **firmware info entry** (12 bytes):

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | reserved |
| 1 | 1 | DMC id: 0 = main DMC, 1 = pipe A, 2 = pipe B, 3 = pipe C, 4 = pipe D (package version 2 only; version 1 entries are all main) |
| 2 | 1 | stepping letter (ASCII), `*` = any |
| 3 | 1 | substepping digit (ASCII), `*` = any |
| 4 | 4 | offset of the DMC image in dwords, counted from the end of the package header |
| 8 | 4 | reserved |

Entry selection, per DMC id, first match wins in table order: (a) stepping and substepping equal the device's (from 1.3), (b)
stepping equal and substepping `*`, (c) both `*`. An entry with an unknown DMC id or one for a pipe that does not exist is ignored.
The TGL PRM ("DMC Firmware Package") adds two rules: the table lists the stepping-specific exceptions before the wildcard defaults,
and an offset of 0xFFFFFFFF means that no firmware exists for that stepping (a loader should then load nothing for that DMC and
leave DC states off). The Skylake packages use it: `skl_dmc_ver1_23/26/27.bin` hold three entries, stepping `A*` and `B*` with
offset 0xFFFFFFFF and `**` with offset 0, so Skylake A and B steppings get no DMC (read from the files with a script). Linux defines
the value but does not test for it explicitly (the offset arithmetic then points outside the images and the header checks reject
it); a new loader should test for it before using the offset. It names files
`<project>_dmc_ver<major>_<minor>.bin` and raises the major version whenever the header layout changes, so a loader should refuse a
major version it does not know.

**DMC header** (at the selected offset). Common start:

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | signature 0x40403E3E |
| 4 | 1 | header length (version 1: in bytes; version 3: in dwords) |
| 5 | 1 | header version: 1 (Skylake to Gemini Lake) or 3 (Ice Lake and later) |
| 6 | 2 | DMCC version |
| 8 | 4 | project |
| 12 | 4 | firmware size in dwords (the payload) |
| 16 | 4 | firmware version |

Version 1 continues: offset 20 MMIO count (4 bytes), 8 MMIO addresses (4 bytes each), 8 MMIO data values, a 32-byte file name, 12
reserved bytes; the payload loads at 0x80000. Version 3 continues: offset 20 start MMIO address (4 bytes, where the payload is
loaded), 9 reserved dwords, a 32-byte file name, MMIO count (4 bytes), 20 MMIO addresses, 20 MMIO data values. The payload (firmware
size * 4 bytes) follows the header.

Checks (reject the image if any fails): header length matches the version's size; MMIO count is 1..8 (v1) or 1..20 (v3); every
MMIO address is in the allowed range for that DMC (v1: 0x80000-0x8FFFF; v3 main DMC on version 12+: 0x8F000-0x8FFFF; pipe DMCs on
version 13+: 0x5F000-0x5FFFF; version 12 pipe A 0x92000-0x93FFF, pipe B 0x96000-0x97FFF); payload size does not exceed the platform
maximum (8.2); the load address range is allowed (main 0x80000-0x86FFF, pipe A 0x90000-0x96FFF, pipe B 0x98000-0x9EFFF, pipe C
0x52000-0x53FFF, pipe D 0x59000-0x5AFFF).

### 8.4 Load procedure

The program memory is lost when power well 1 goes down (DC6, DC9, suspend), so load the firmware at init and on resume; the DMC
itself restores it across DC5/DC6 from a saved copy on parts where that is supported (Linux reloads on every resume).

1. Make sure PW1 is on and DC states are disabled.
2. Version 12+: disable all event handlers of the main DMC and every pipe DMC that will be loaded: for each of the 8 handlers write
   `DMC_EVT_CTL(dmc, i)` = event type "edge 0->1" (3 in [17:16]) | event id "false" (1 in [15:8]) and `DMC_EVT_HTP(dmc, i)` = 0.
   Main DMC: `DMC_EVT_HTP_0` at 0x8F004, `DMC_EVT_CTL_0` at 0x8F034, 4 bytes per handler. Pipe DMC *n* (n = 1 for pipe A): base
   0x5F000 + 0x400 * (n - 1) on version 13+ (offsets as in the Registers companion), 0x92000/0x96000 on version 12.
3. For each DMC: write the payload dwords to `start + 4 * i` (start = 0x80000 for v1 and the header's start address for v3).
4. Write the MMIO pairs from the header in order, with these exceptions: the `DMC_EVT_CTL` writes of pipe DMCs are written with the
   handler disabled (they are enabled when the pipe is enabled); on Tiger Lake the main DMC's `CLK_MSEC` handler and on Tiger
   Lake/ADL-S the `VBLANK_DELAYED_A` handler are kept disabled; on ADL-S the main DMC's handler for `VBLANK_A` is written as 0; on
   Tiger Lake/ADL-S an event id of `VBLANK_A` is replaced by `VBLANK_DELAYED_A` (0x2E). These two rewrites apply to a `DMC_EVT_CTL`
   pair entry
   that is immediately followed by the `DMC_EVT_HTP` entry of the same handler (ADL-S zeroes both). The `ENABLE` bit (31) of
   `DMC_EVT_CTL` is
   sticky: once set it cannot be cleared except by reset, which is why handlers are written disabled first.
5. Version 20+: program `DMC_FQ_W2_PTS_CFG_SEL` per pipe (flip queue timestamp source; field values in the Registers companion).
6. Set `DC_STATE_DEBUG` (0x45520) bits `DC_STATE_DEBUG_MASK_CORES` (bit 0) and `DC_STATE_DEBUG_MASK_MEMORY_UP` (bit 1).
7. Version 35: write `DC_COUNT_EN` (0x457B4) = bit 31 (`DC_COUNT_EN_COUNTER_ENABLE`) so the DC counters run.
8. Version 20+ with wakelock: enable it (6.5).
9. Pipe DMCs: when a pipe is enabled, enable its DMC: version 14+ set bit `4 * pipe` in `MTL_PIPEDMC_CONTROL` (0x45250); version 12-13
   set bit 0 of `PIPEDMC_CONTROL(pipe)` (0x45250 for A, 0x45254 for B, ...). On version 20+ also unmask the pipe DMC interrupt bits
   in `PIPEDMC_INTERRUPT_MASK` (0x5F194 + 0x400 * pipe): flip-queue programming done, GTT/ATS fault and error, depending on the
   version. On version 12 the pipe DMC payload is reloaded when its pipe is enabled (it lives in the pipe's power well); on versions
   13-14 and 30-35 the MMIO pairs of the pipe C/D DMCs are rewritten when those pipes' wells come back.
10. Clock gating (Wa_16015201720): on version 13, before loading set `PIPEDMC_GATING_DIS` in `CLKGATE_DIS_PSL_EXT(pipe)` for
    pipes A-D, and after loading clear it again for pipes C and D (A and B keep gating disabled permanently). On Meteor Lake set
    `MTL_PIPEDMC_GATING_DIS(A)` and `(B)` in `GEN9_CLKGATE_DIS_0` before loading.

Firmware version check: none is enforced; Linux logs the version from the CSS header.

### 8.5 Event and residency registers

DMC event ids used by the loader rules (full list in the Registers companion, `intel_dmc_regs.h`): `MAINDMC_EVENT_CLK_MSEC`,
`MAINDMC_EVENT_VBLANK_A` and `MAINDMC_EVENT_VBLANK_DELAYED_A` (0x2E) on Tiger Lake, and the pipe DMC events used by flip queues on
version 20+. DC entry counters (read-only, maintained by the DMC): Skylake/Kaby/Coffee/Comet Lake DC3->DC5 0x80030 and DC5->DC6 0x8002C;
Broxton and Gemini Lake DC3->DC5 0x80038 (no DC6 counter); version 11 as Skylake; Tiger Lake, Rocket Lake, ADL-S, ADL-P DC5
0x101084 and DC6 0x101088; discrete parts (DG1, DG2, Battlemage) and every version 14+ part DC5 0x134154 and no DC6 counter (the
reference tracks time with DC6 allowed in software, from the DC5 counter); version 35 additionally a DC3CO entry counter at 0x8F05C
and the DC3CO residency at `DC_STATE_DC3CO_RESIDENCY` 0x457B8. `DMC_DEBUG3` (0x101090, discrete 0x13415C) is a firmware debug
register. They count entries and are useful to verify DC states.

### 8.6 The VBT and the ACPI OpRegion

The board firmware describes the board to the driver in the Video BIOS Table (VBT): which DDI ports are wired and to what (HDMI, DP,
eDP, DSI, Type-C, Thunderbolt), each port's AUX channel and DDC pin, lane reversal, HPD polarity, I-boost and swing overrides, link
rate caps, the internal panel's timings, power sequencing delays, backlight PWM, PSR and DRRS options, the DSI configuration and the
DSI panel's command sequences. Without it a driver can only guess (8.6.6). The byte layout of every structure is in
[DisplaySkylakeAndLater.Vbt.md](DisplaySkylakeAndLater.Vbt.md).

#### 8.6.1 Finding the VBT

Try these sources in order and take the first one that passes the validation of 8.6.2:

1. A VBT file supplied by the user or the OS image (an override, for broken firmware).
2. The ACPI OpRegion (integrated GPUs, and discrete GPUs whose firmware provides one), 8.6.5:
   - OpRegion version 2.0 or later with a mailbox 3 (ASLE) whose `rvda` and `rvds` fields are both non-zero: the VBT is `rvds` bytes
     at `rvda`. On OpRegion 2.0 `rvda` is a physical address; on 2.1 and later it is an offset from the start of the OpRegion (and
     is then at least 8 KiB, beyond the OpRegion itself). Used when the VBT is too large for mailbox 4.
   - Otherwise mailbox 4: the VBT starts at OpRegion offset 0x400 and may run to 0x1C00 if mailbox 5 (ASLE extension) is present,
     else to the end of the 8 KiB OpRegion. The size passed to validation is that space (6 KiB or 7 KiB); the VBT header gives the
     real size.
3. Discrete GPUs only: the SPI flash that holds the option ROM. Read `SPI_STATIC_REGIONS` (0x102090) [7:0] (the option ROM region
   ID) and write it to `PRIMARY_SPI_REGIONID` (0x102084); the option ROM starts at the flash offset `OROM_OFFSET` (0x1020C0) [20:16]
   (the field is used unshifted, as a byte offset); treat the region as 2 MiB. To read a dword at offset `x` write
   `PRIMARY_SPI_ADDRESS` (0x102080) = start + `x`, then read `PRIMARY_SPI_TRIGGER` (0x102040). Reads are dword-granular.
4. The PCI expansion ROM (option ROM BAR), on any GPU that exposes one.

In a ROM (3 and 4), scan dword-aligned offsets for the four bytes `$VBT`; the VBT header must fit between that offset and the end
of the ROM, and so must its `vbt_size` (16-bit field at header offset 0x18). Copy `vbt_size` bytes (rounded up to a multiple of 4 for
dword reads) and validate the copy. Some machines have an OpRegion VBT that is known to be wrong; Linux keeps a DMI list of them and
skips the OpRegion VBT there (no such list is needed to drive the hardware, but expect bad OpRegion VBTs in the field).

#### 8.6.2 VBT header, BDB header and validation

The VBT is a 48-byte `vbt_header` followed (at `bdb_offset`) by the BIOS Data Block (BDB): a 22-byte `bdb_header` and a sequence of
blocks.

| Header | Field | Use |
|---|---|---|
| `vbt_header` | `signature` (20 bytes) | starts with `$VBT` |
| | `vbt_size` (u16 at 0x18) | total size of the VBT in bytes |
| | `bdb_offset` (u32 at 0x1C) | offset of the BDB header from the start of the VBT |
| `bdb_header` | `signature` (16 bytes) | `BIOS_DATA_BLOCK` text (not checked by Linux) |
| | `version` (u16 at 0x10) | the BDB version; every version-dependent rule below refers to it |
| | `header_size` (u16 at 0x12) | offset of the first block from the BDB start |
| | `bdb_size` (u16 at 0x14) | size of the BDB including its header |

Validation, in order:

1. The buffer holds at least a `vbt_header` (48 bytes) and starts with `$VBT`.
2. `vbt_size` <= the buffer size; from now on use `vbt_size` as the size.
3. `bdb_offset` + 22 <= `vbt_size` (the BDB header fits), using overflow-safe arithmetic.
4. `bdb_offset` + `bdb_size` <= `vbt_size`.

The checksum byte is not verified by Linux.

#### 8.6.3 Walking the blocks

Each block is a 3-byte header followed by its data: byte 0 the block ID, bytes 1-2 the data size (u16). Exception: block 53 (MIPI
sequence) with sequence version >= 3 (its first data byte) has a 32-bit size at data offset 1 (block offset 4), and that size counts
the data after the 5-byte sequence header; a reader that copies the block must add those 5 bytes.

Walk: start at `header_size` from the BDB start; while at least 3 bytes remain before `bdb_size`, read the ID and size, step over the
3-byte header, stop with failure if the data would run past `bdb_size`, else this is the block; step over its data. The first block
with a given ID wins.

Copy each block that will be used into a buffer of at least the size of its structure in the companion, zero-filled beyond the
block's own size. This makes fields of a newer version than the VBT read as zero instead of reading past the block. Linux does this
for these IDs: 1, 2, 9, 12, 22, 23, 27, 40, 41, 42, 43, 44, 52, 53, 56, 57, 58. Block IDs used on Gen9+ (full list in the companion,
`bdb_block_id`):

| ID | Block | Used for |
|---|---|---|
| 1 | General features | SSC, panel rotation (181+), AFC start-up override (249+) |
| 2 | General definitions | child device table: one entry per output (8.6.4) |
| 9 | PSR | per-panel PSR parameters |
| 12 | Driver features | DRRS / PSR enables for BDB < 228 |
| 27 | eDP | per-panel PPS delays, bpp, link parameters, swing, max rate, DSC and joiner permissions |
| 40 | LFP options | panel type index, DRRS type per panel |
| 41 | LFP data pointers | where each panel's entry sits inside block 42 |
| 42 | LFP data | per-panel timing (EDID DTD), PnP ID, panel name, seamless-DRRS minimum refresh |
| 43 | LFP backlight | per-panel PWM frequency, polarity, minimum and default level, controller |
| 44 | LFP power | per-panel PSR, DRRS, DMRRS, HOBL (232+), VRR (233+) bits for BDB 228+ |
| 52 | MIPI configuration | DSI configuration and DSI power sequencing delays per panel |
| 53 | MIPI sequence | DSI panel command sequences |
| 56 | Compression parameters | DSC parameters for DSI panels (198+) |
| 57 | Vswing/pre-emphasis override | replacement swing tables (218+) |
| 58 | Generic DTD | panel timing in a plain format (229+), preferred over block 42 |

#### 8.6.4 Child devices (block 2)

Block 2 starts with a 5-byte header: DDC pin for an analog output, flags, boot display, and `child_dev_size` (byte 4), followed by
(block size - 5) / `child_dev_size` entries of `child_device_config`. The expected entry size by BDB version: 22 (below 106), 27
(106-110), 33 (111-194), 37 (195), 38 (196-215), 39 (216-255), 40 (256-262), 44 (263-264); for a version above 264 assume the newest
known layout. A mismatch is only a warning, but an entry size below 33 means the table is unusable. Copy min(`child_dev_size`, 44)
bytes of each entry into a zeroed 44-byte structure. Skip entries whose `device_type` is 0.

**Device type** (`device_type`, u16 at 0x02, bit values in the companion's `DEVICE_TYPE_*` constants):

- DisplayPort capable: bit 2 (`DEVICE_TYPE_DISPLAYPORT_OUTPUT`).
- eDP: DP capable and bit 12 (`DEVICE_TYPE_INTERNAL_CONNECTOR`).
- DVI/TMDS capable: bit 4 (`DEVICE_TYPE_TMDS_DVI_SIGNALING`); HDMI = TMDS and not bit 11 (`DEVICE_TYPE_NOT_HDMI_OUTPUT`).
- DSI: bit 10 (`DEVICE_TYPE_MIPI_OUTPUT`).
- Analog (CRT): bit 0. Not present on Gen9+ DDI parts except through an external converter.

On versions below 12, port A cannot carry HDMI: if an entry for port A claims TMDS, clear the TMDS bit and set the not-HDMI bit.

**Port mapping.** `dvo_port` (byte 0x10) names the connector with a `DVO_PORT_*` code: HDMI A-D 0-3, DP B-D 7-9, DP A 10, DP E 11,
HDMI E 12, DP F 13, HDMI F 14, DP G 15, HDMI G 16, DP H 17, HDMI H 18, DP I 19, HDMI I 20, MIPI A-D 21-24 (CRT 6). HDMI x and DP x
name the same DDI. The DDI it means depends on the platform:

| Platform | DVO A | DVO B | DVO C | DVO D | DVO E | DVO F | DVO G | DVO H | DVO I |
|---|---|---|---|---|---|---|---|---|---|
| Version 9-12 (except below) | A | B | C | D | E (also `DVO_PORT_CRT`) | F | G | H | I |
| Rocket Lake, DG1 | A | B | TC1 | TC2 | - | - | - | - | - |
| Alder Lake-S, Raptor Lake-S | A | TC1 | TC2 | TC3 | TC4 | - | - | - | - |
| Version 13 and later | A | B | C | D (XELPD) | E (XELPD) | TC1 | TC2 | TC3 | TC4 |

On version 11+, if the code is not an HDMI/DP code, MIPI A means DSI on port A and MIPI C means DSI on port B (below version 11 MIPI
C is port C, Broxton DSI 1). Drop an entry whose port does not exist on the platform (on Ice Lake port F exists only on SKUs that
have it). TC*n* is the n-th Type-C port (12.7).

**Fields a driver uses** (offsets in `child_device_config`; minimum BDB version in brackets):

| Field | Meaning |
|---|---|
| `handle` (0x00) | `DEVICE_HANDLE_LFP1` (0x0008) or `DEVICE_HANDLE_LFP2` (0x0080) selects which panel type applies (8.6.7) |
| `hdmi_level_shifter_value` [158] | default HDMI buffer-translation level (used below version 14) |
| `hdmi_max_data_rate` [204] | TMDS clock cap: 0 platform default, otherwise 297, 165, 594, 340 or 300 MHz by code (companion `HDMI_MAX_DATA_RATE_*`) |
| `compression_enable`, `compression_method_cps`, `compression_structure_index` [198] | DSC for this output; index into block 56 |
| `ddc_pin` (0x13) | DDC/GMBUS pin, platform-mapped (below) |
| `dp_usb_type_c` [195], `tbt` [209] | the port is Type-C / Thunderbolt capable |
| `aux_channel` (0x19) | AUX channel code, platform-mapped (below); 0 = default for the port |
| `lane_reversal` [184] | DDI lanes reversed (used for the Type-C and DDI lane maps, 12.5) |
| `lspcon` [192] | an LSPCON DP-to-HDMI 2.0 converter sits on this port (12.5.7) |
| `iboost` [196], `dp_iboost_level`, `hdmi_iboost_level` [196] | I-boost requested; level code 0, 1, 2 means boost 1, 3, 7 (12.5) |
| `hpd_invert` [196] | invert the HPD input; honoured only on Broxton/Gemini Lake (`PCH_PORT_HOTPLUG` invert bits, 14.3). DG1 and MTP-class south displays always invert, whatever the VBT says |
| `use_vbt_vswing` [218] | use the block 57 tables for this port |
| `dp_max_lane_count` [244] | maximum DP lanes = value + 1 |
| `dp_max_link_rate` [216] | BDB 216-229: 0 HBR3, 1 HBR2, 2 HBR, 3 RBR; BDB 230+: 0 no cap, 1 RBR, 2 HBR, 3 HBR2, 4 HBR3, 5 UHBR10, 6 UHBR13.5, 7 UHBR20 |
| `edp_data_rate_override` [263] | mask of eDP link rates the driver must not use: bit 0 1.62, 1 2.16, 2 2.43, 3 2.7, 4 3.24, 5 4.32, 6 5.4, 7 6.75, 8 8.1, 9 10, 10 13.5, 11 20 Gbps; all 12 bits set means no restriction |
| `dedicated_external` and `dyn_port_over_tc` [264] | the port is a dedicated (non-Type-C) external port; if set, ignore its Type-C, TBT and dynamic flags |

**AUX channel codes** (`aux_channel`): `DP_AUX_A` 0x40, B 0x10, C 0x20, D 0x30, E 0x50, F 0x60, G 0x70, H 0x80, I 0x90. The code's
position in that list (A = 0 ... I = 8) names an AUX channel, mapped per platform:

| Platform | Mapping (VBT code -> AUX channel) |
|---|---|
| Version 9-12 (except below) | direct: A->A, B->B, ..., I->I (on version 12 D..I are USBC1..6) |
| Rocket Lake, DG1 | A->A, B->B, C->USBC1, D->USBC2 |
| Alder Lake-S, Raptor Lake-S | A->A, B->USBC1, C->USBC2, D->USBC3, E->USBC4 |
| Version 13 and later | A->A, B->B, C->C, D->D (XELPD), E->E (XELPD), F->USBC1, G->USBC2, H->USBC3, I->USBC4 |

Two DP outputs naming the same AUX channel share it; then only one of them can be in use.

**DDC pin codes** (`ddc_pin`). The VBT gives a board "DDC bus" number; the GMBUS pin (12.16.1) is:

| Platform | VBT value -> GMBUS pin |
|---|---|
| Sunrise Point, Broxton, Gemini Lake | the GMBUS pin itself |
| Cannon Point (version 9) | 1->1, 2->2, 3->4, 4->3 |
| Tiger Point PCH with a version 9 CPU | 1->2, 2->9, 3->10 |
| Ice Point to Tiger Point (version 11-12, except the rows below) | 1->1, 2->2, 3->3, 4->9, 5->10, 6->11, 7->12, 8->13, 9->14 |
| Rocket Lake with a Tiger Point PCH | 1->1, 2->2, 3->9, 4->10 |
| DG1, DG2 | the GMBUS pin itself |
| Alder Lake-S | 1->1, 2->9, 3->10, 4->11, 5->12 |
| Alder Lake-P, and MTL PCH or later | 1->1, 2->2, 3->9, 4->10, 5->11, 6->12 |

A value with no mapping is treated as "no pin".

#### 8.6.5 The ACPI OpRegion

The OpRegion is an 8 KiB area of system memory that the firmware shares with the graphics driver. Its physical address is in PCI
config register `ASLS` (0xFC) of the GPU; 0 means there is none. It starts with the 16-byte signature `IntelGraphicsMem`, then:

| Offset | Size | Content |
|---|---|---|
| 0x000 | 256 | Header: signature, size (u32 at 0x10), version (u32 at 0x14: byte 1 revision, byte 2 minor, byte 3 major), BIOS and VBIOS version strings, `mboxes` (u32 at 0x58), driver model, `pcon` (u32 at 0x60) |
| 0x100 | 256 | Mailbox 1, public ACPI (`mboxes` bit 0) |
| 0x200 | 256 | Mailbox 2, SWSCI (bit 1; only below OpRegion 3.0), or backlight (bit 5, 3.0+) |
| 0x300 | 256 | Mailbox 3, ASLE (bit 2) |
| 0x400 | 6 KiB or 7 KiB | Mailbox 4, the VBT (8.6.1) |
| 0x1C00 | 1 KiB | Mailbox 5, ASLE extension (bit 4): panel EDID |

`pcon` bit 13 (OpRegion 2.3 and later) marks a headless SKU: the display is fused or wired away and the driver should not drive it.

**Mailbox 1 (ACPI).** Fields as u32 from 0x100: `drdy` (+0x00, driver ready), `csts` (+0x04), `cevt` (+0x08), `didl[8]` (+0x20),
`cpdl[8]`, `cadl[8]`, `nadl[8]`, `aslp`, `tidx`, `chpd`, `clid`, `cdck`, `sxsw`, `evts`, `cnot`, `nrdy`, `did2[7]`, `cpd2[7]`. On
setup write `chpd` = 1 (the driver handles hot-plug). On load and resume, fill `didl` (then `did2`) with one ACPI device ID per
connector and a 0 terminator, fill `cadl` the same way (up to 8), write `csts` = 0 and `drdy` = 1. On suspend write `drdy` = 0. ACPI
device ID: bits [11:8] type (1 VGA, 2 TV, 3 external digital = DP/HDMI/DVI, 4 internal digital = eDP/DSI/LVDS, 0 other), bits [3:0]
a running index per type, in connector order. The firmware's `_DOD`/`_DGS` methods report these IDs to the OS's ACPI video driver.

**Mailbox 3 (ASLE).** The firmware's way to ask the driver for something (backlight hot-keys and the like). Fields from 0x300:
`ardy` (+0x00), `aslc` (+0x04), `tche` (+0x08), `alsi`, `bclp` (+0x10), `pfit`, `cblv` (+0x18), `bclm[20]` (u16), `cpfm`, `epfm`,
`plut[74]`, `pfmb`, `cddv`, `pcft`, `srot`, `iuer`, `fdss` (u64), `fdsp`, `stat`, `rvda` (u64), `rvds`. On load write `ardy` = 0
(not ready); when ready write `tche` = bit 1 (backlight control supported) and `ardy` = 1; on suspend `ardy` = 0. The firmware raises
the GSE interrupt (14) after writing `aslc`. Handling: read `aslc`; if none of bits [8:0] is set, ignore. For each request bit act and
collect failure bits; write the collected status back to `aslc`.

| `aslc` request | Driver action | Failure bit |
|---|---|---|
| bit 0 ambient light | none (accepted) | 10 |
| bit 1 backlight | `bclp` bit 31 must be set and [30:0] <= 255; set the panel backlight to `bclp` / 255 of its range; write `cblv` = ceil(`bclp` x 100 / 255) with bit 31 set. Ignore the request when the OS uses native backlight control instead of ACPI | 12 |
| bit 2 panel fitting | none (accepted) | 14 |
| bit 3 PWM frequency | none (accepted) | 16 |
| bit 4 rotation | none (accepted) | 18 |
| bit 5 button array, bit 6 convertible, bit 7 docking | none (accepted; `iuer` bits: 0 power, 1 Windows, 2 volume up, 3 volume down, 4 rotation lock, 6 convertible, 7 docking) | 20, 22, 24 |
| bit 8 ISCT state | none (accepted) | 26 |

**Mailbox 5.** `phed` (u32 at 0x1C00) [1:0] = number of 128-byte EDID blocks in `bddc` (256 bytes at 0x1C04): an EDID for the
internal panel that the driver can use when the panel itself provides none.

**SWSCI (mailbox 2, OpRegion below 3.0).** A synchronous call into the system firmware. Fields: `scic` (+0x00), `parm` (+0x04),
`dslp` (+0x08, the firmware's maximum time in ms, 0 = use 50, capped at 1500). A function code is main function << 1 | sub-function
<< 8. To call:

1. If `scic` bit 0 is set, the firmware is busy: fail.
2. Write `parm`, then `scic` = function | 1.
3. In PCI config register `SWSCI` (0xE8, 16 bits): if bit 15 (`SCISEL`) is clear or bit 0 (`GSSCIE`) is set, set bit 15 and clear
   bit 0 and write it; then set bit 0 and write it again. The rising edge raises an SMI/SCI.
4. Poll `scic` every 1 ms until bit 0 clears, for at most `dslp` ms.
5. Exit status `scic` [7:5] must be 1 (success); the result is in `parm`.

Discovery: call GBDA (main 4) sub 0 ("supported calls": result << 1 | 1 is the mask of usable GBDA sub-functions) and GBDA sub 1
("requested callbacks": the SBCB sub-functions the firmware wants), then SBCB (main 6) sub 0 ("supported callbacks"; the result's
bits [10:0] map to sub-functions 1-11 and bits [31:12] to 16 and up, so mask = (bits[31:12] << 4) | (bits[10:0] << 1) | 1). Call
only sub-functions in these masks. The calls a driver makes on Gen9+:

- SBCB 7 "adapter power state" on every PCI power change: `parm` = 0 for D0, 1 D1, 2 D2, 4 D3hot or D3cold.
- SBCB 8 "display power state" when an encoder is enabled or disabled: port index p = port + 1, except port E (and DSI) which use
  p = 0 with no port bit; `parm` = (bit `port` set unless port E/DSI) | (4 << 8 if disabling) | (type << (16 + 3 p)), with type 2
  for an external panel (DP, HDMI, MST) and 3 for an internal one (eDP, DSI); p must be <= 4.
- GBDA 5 "panel details": `parm` [15:8] = panel type + 1 (0 = not given; above 0x10 invalid). Linux uses it only on machines
  listed by DMI (8.6.7).

The GPU's ACPI `_DSM` method also has a function that lists the BIOS data functions the firmware implements; Linux only logs
it.

#### 8.6.6 Defaults when there is no VBT

Without a VBT, create one child device per non-Type-C DDI port the platform has: HDMI code A + port (E and F use their own codes);
TMDS for every port except A and E; DP for every port except E; port A also internal (eDP). Treat the BDB version as 155. The panel
backlight is assumed present. This is only a fallback: it will probe ports that are not wired.

#### 8.6.7 Panel data

Each internal panel (eDP or DSI) selects one of 16 per-panel entries in the panel blocks by its panel type:

1. If the OpRegion SWSCI "panel details" call returns a valid type (0-15) and the machine is one where that is trusted, use it.
2. Read block 40 `panel_type` (or `panel_type2` for the child with handle LFP2). 0-15 is a direct index; 0xFF means "match by PnP
   ID": compare the panel EDID's manufacturer/product/serial/week/year (10 bytes) with each of the 16 PnP IDs in block 42, an exact
   match first, then one with week and year ignored.
3. If neither gives a type, use the VBT value if it is 0-15, else 0 (only once the EDID has been read; before that, wait).

Per-panel values packed in bit fields: panel `n` uses bits `[n*w + w-1 : n*w]` of the field, `w` = 1, 2 or 4.

**Block 40 (LFP options).** `dps_panel_type_bits` (2 bits per panel, only if the block is >= 16 bytes): 0 static DRRS, 2 seamless
DRRS, other none.

**Blocks 41/42 (LFP data).** Block 41 holds, for each of 16 panels, three (offset, size) pairs locating the `fp_timing`, the 18-byte
EDID-format DTD and the 10-byte PnP ID inside block 42, plus one pair for the panel-name table (16 x 13 bytes). The offsets are
relative to the start of the BDB in the VBT; subtract the offset of block 42's data to make them block-relative (fail if any is
smaller). Validate before use: 3 entries; `fp_timing` size >= 32; DTD size 18; PnP size 10; name size 0 or 13; a uniform stride
between panels equal to fp_timing + DTD + PnP sizes (a stride 6 larger than that is accepted by growing the fp_timing size by 6); the
three tables contiguous in panel 0's entry; everything inside block 42; the last u16 of each `fp_timing` = 0xFFFF. If block 41 is
missing (BDB >= 155), generate it: stride = 38 + 18 + 10, entries laid out from offset 0 in the order fp_timing, DTD, PnP ID; the
name table follows the 16 entries if the block is large enough. The tail after the name table holds `seamless_drrs_min_refresh_rate`
per panel (BDB 188+).

DTD decode (`bdb_edid_dtd`): hactive = hactive_hi << 8 | lo; hsync_start = hactive + (hsync_off_hi << 8 | lo); hsync_end =
hsync_start + (pulse width hi << 8 | lo); htotal = hactive + (hblank_hi << 8 | lo); vertical the same but the sync offset and pulse
width high parts are shifted by 4; clock = `clock` x 10 kHz; polarity from the positive-sync bits; image size in mm. Clamp
hsync_end/vsync_end to htotal/vtotal.

**Block 58 (generic DTD, BDB 229+).** u16 entry size (24, a different size is warned about) and up to 24 entries of
`generic_dtd_entry`: pixel clock (kHz), hactive, hblank, hfront porch, hsync, vactive, vblank, vfront porch, vsync, width and height in
mm, sync polarity bits. If present it replaces the block 42 timing; the panel type must be below the entry count.

**Block 43 (backlight).** `entry_size` must be 6. The panel's entry: `type` must be 2 (PWM) or the panel has no VBT-described
backlight; `active_low_pwm` (inverted polarity), `pwm_freq_hz`, `min_brightness`. BDB 191+: per-panel `backlight_control` (type,
controller = which PWM instance, 12.16.5). Level: BDB 234+ per-panel 16-bit `brightness_level` and `brightness_min_level` (scaled
down by 255 when the precision is 16 bits: BDB 236+ `brightness_precision_bits` = 16, or for 234-235 when the level is above 255);
older VBTs a per-panel byte. BDB 239+: `hdr_dpcd_refresh_timeout` per panel; ceil(value / 100) is the time in ms to wait after writing the
source OUI
to the panel before using the Intel HDR DPCD backlight interface (default 30 ms when older).

**Block 27 (eDP).** Per panel:

- `power_seqs[n]` (5 x u16, 100 µs units like the PPS registers, 12.16.4): T1+T3 power up, T8 backlight on, T9 backlight off, T10
  power down, T11+T12 power cycle.
- `color_depth` 2 bits per panel: 0 18 bpp, 1 24 bpp, 2 30 bpp.
- Link: BDB 224+ `edp_fast_link_training_rate[n]` x 20 kHz; older `fast_link_params[n].rate` 0 RBR, 1 HBR, 2 HBR2; lanes code 0 ->
  1, 1 -> 2, 3 -> 4; pre-emphasis 0-3 and voltage swing 0-3 map to DP levels 0-3. Used for fast link training only.
- `edp_vswing_preemph` (BDB 173+) 4 bits per panel: 0 means use the low-voltage-swing eDP tables (BufferTranslations).
- `sdrrs_msa_timing_delay` 2 bits per panel.
- BDB 244+ `edp_max_port_link_rate[n]` x 20 kHz (0 = no cap); BDB 251+ `edp_dsc_disable` (1 bit per panel); BDB 261+
  `pipe_joiner_enable` (1 bit per panel).

**Blocks 12 and 44 (power features).** BDB below 228: block 12 `psr_enabled` enables PSR; if `drrs_enabled` is clear, DRRS becomes
static when `dmrrs_enabled` is set, else none. BDB 228+: block 44 has one bit per panel for `psr`, `drrs`, `dmrrs` with the same
meaning, BDB 232+ `hobl` (hours-of-battery-life swing tables), BDB 233+ `vrr_feature_enabled` (eDP VRR is allowed only if set).

**Block 9 (PSR).** Per panel: `full_link` (keep the main link on in PSR1), `require_aux_to_wakeup`, `idle_frames` (4 bits), and TP1
and TP2/TP3 wake-up times. On BDB 205+ (Gen9+, not Broxton) each time is a code: 0 500 µs, 1 100 µs, 2 2.5 ms, 3 0 µs (an unknown
code is taken as 2.5 ms); on older VBTs or Broxton it is the value x 100 µs. BDB 226+: `psr2_tp2_tp3_wakeup_time` 2 bits per panel:
0 500 µs, 1 100 µs, 2 2.5 ms, 3 50 µs; before 226 PSR2 uses the TP2/TP3 time above. Use in 12.11.

**Block 1 (general features).** `enable_ssc`/`ssc_freq` (spread spectrum for the reference clock; on Gen9+ the alternate frequency
is 100 MHz, else 120 MHz), BDB 181+ `rotate_180` (panel mounted upside down), BDB 249+ `afc_startup_config` (1 -> AFC start-up value
0, 2 -> 7, 0 -> leave the hardware default; used by the TGL+ combo PLL, 12.4).

**Block 56 (DSC, BDB 198+).** `entry_size` must equal the entry structure size; a DSI child with `compression_enable` and not
`compression_method_cps` uses entry `compression_structure_index`. From the entry: DSC version major/minor; bpc 12, 10 or 8, the
highest the entry supports and the sink path allows; compressed bpp = min(pipe bpp, 6 + 2 x `max_bpp`); slices per line from
`slices_per_line` (bit 2 -> 4, bit 1 -> 2, bit 0 -> 1); RC buffer size = 1024 x (`rc_buffer_size` + 1) x {1, 4, 16, 64}[block size
code]; line buffer depth = `line_buffer_depth` + 8 bits; block prediction enable; slice height. The active width must divide evenly
into the slices (12.10).

**Block 57 (swing override, BDB 218+).** `num_tables`, `num_columns`, then `num_tables` x rows x `num_columns` u32 values; rows = 16
on version 14+, else 10. Table index: C20 PHY 4 (DP) or 5 (UHBR); C10 PHY eDP 3 above 5.4 Gbps else 2, DP 1 above 2.7 Gbps else 0;
Elkhart Lake combo PHY low-swing eDP 2 above 5.4 Gbps else 1, otherwise 1 above 2.7 Gbps else 0; Jasper Lake combo PHY low-swing eDP
0 above 5.4 Gbps, 2 above 2.7 Gbps, else 1, otherwise 0. Columns per row: C10/C20: vswing, pre-cursor, post-cursor; combo PHY: DW2
swing select, DW7 N scalar, DW4 cursor coefficient, DW4 post-cursor 2, DW4 post-cursor 1. Used only for DP/eDP outputs whose child
sets `use_vbt_vswing`; it replaces the table of BufferTranslations.

**Block 52 (MIPI configuration).** Per panel a `mipi_config` (122 bytes) and a `mipi_pps_data`. From the configuration: lane count
= `lane_cnt` + 1; pixel format (1 RGB565, 2 RGB666, 3 RGB666 loosely packed, 4 RGB888); command or video mode; video transfer mode
(1 non-burst sync pulse, 2 non-burst sync events, 3 burst); dual link (0 none, 1 front/back, 2 pixel alternate) and pixel overlap;
escape clock divider (`byte_clk_sel`); LP RX, HS TX, turnaround, reset and init timers; DBI bandwidth timer; BTA disable; RGB flip
(BGR); EoT packets disabled; clock stop; LP clock during LPM and blanking packets during BLLP; rotation (0, 90, 180, 270 -> panel
orientation); the D-PHY timing fields (12.15); target burst frequency. Pixel clock: the panel mode's clock, halved for dual link,
plus ceil(vtotal x overlap x 60 / 1000) for front/back; in burst mode, ratio = ceil(target burst frequency x 100 / bit rate) (the
target must not be below the bit rate, except within the usual clock tolerance, then it is raised to it), pixel clock = ceil(pclk x
ratio / 100). DSI PPS delays (`mipi_pps_data`): panel on, panel off, backlight enable, backlight disable, power cycle, in 100 µs units
(divide by 10 for ms). Backlight and CABC DCS ports for dual link (BDB 197+): `dl_dcs_backlight_ports` and `dl_dcs_cabc_ports`: 0
port A, 1 port C (port B on version 11+), 2 both; single link uses the DSI port.

**Block 53 (MIPI sequences).** Only for a panel whose MIPI configuration was read (generic panel). Byte 0 is the sequence block
version (1-3; version 4 and later are not understood). Version 3 adds a 4-byte size after it. The data then holds up to 6 panel
entries, each with a 3-byte (version 1-2: ID, u16 size) or 5-byte (version 3: ID, u32 size) header; pick the entry whose ID equals the
panel type. Inside it, sequences follow one another until a byte 0 (end): each starts with a sequence ID (1 deassert reset, 2 init
OTP, 3 display on, 4 display off, 5 assert reset, 6 backlight on, 7 backlight off, 8 tear on, 9 tear off, 10 power on, 11 power off;
names in the companion's `mipi_seq`), on version 3 followed by a u32 sequence size, then elements until element byte 0:

| Element | Version 1-2 payload | Version 3 |
|---|---|---|
| 1 send packet | flags (bit 0 HS mode (else LP), bits 2:1 virtual channel, bits 4:3 port: 0 first DSI port, 1 the second), DSI data type, u16 length, payload | each element is opcode, u8 size, payload; unknown opcodes are skipped by size |
| 2 delay | u32 µs | same |
| 3 GPIO | version 1-2: GPIO number, value byte (bit 0 level; on version 2 bits 2:1 source) | GPIO index, GPIO number, value byte (bit 0 level, bit 1 = not native on sequence version 4) |
| 4 I2C | (version 2+) bytes 0-1 not used by Linux, bus number at +2, u16 target address at +3, register at +5, payload length at +6, payload at +7: one I2C write of the register byte followed by the payload. The bus number is a board I2C controller (found through ACPI), not GMBUS | same |
| 5 SPI | (version 3) payload length at +5; not executed by Linux | |
| 6 PMIC | (version 3) u16 I2C address at +1, u32 register at +3, u32 value at +7, u32 mask at +11: read-modify-write a PMIC register | |

Send-packet data types are the MIPI DSI ones: generic short write with 0, 1 or 2 parameters, generic long write, DCS short write
(0 or 1 parameter) and DCS long write; reads are not executed. With a single DSI port all packets go to it. With two ports a non-zero port
field selects
the second link (port B on version 11+, port C on Broxton/Gemini Lake), zero selects port A. Below version 11 wait for the port's FIFOs to
empty after
each packet.

GPIO element, version 11+ ("native" GPIOs): GPIO number 0/5 = panel reset 1/2: drive the HPD pin of DDI A/B as an output through
`SHOTPLUG_CTL_DDI` (clear the HPD enable bit and set or clear the output-data bit, 14.3); 1/6 = panel power (AVDD) 1/2: `PP_CONTROL`
of PPS 0/1 bit 0 (power on); 2/7 = backlight enable 1/2: `PP_CONTROL` bit 2; 3/8 = AVEE 1/2: the clock pin of `GPIO(1)`/`GPIO(2)`
(12.16.1) as an output with the value; 4/9 = VIO 1/2: the data pin of the same `GPIO` registers. On version 9-10 (Broxton/Gemini
Lake) the GPIO element drives a SoC GPIO through the platform's GPIO controller, outside the display engine (the GPIO index selects
the pin of the ACPI-described panel GPIO resource).

Fix-up on version 11+: if there is no init-OTP sequence but there is a display-on sequence, swap them.

Sequence use in the DSI enable and disable paths: 12.15.

## 9. Memory management (display side)

The GTT itself, stolen memory, PAT/MOCS and the memory manager are in [MemoryAndSubmission.md](MemoryAndSubmission.md). This
section covers what the display needs from memory.

### 9.1 Framebuffer placement and alignment

Planes fetch through the global GTT (GGTT). `PLANE_SURF` bits [31:12] hold the GGTT address of the surface (4 KB aligned); bit 2
`PLANE_SURF_DECRYPT` marks a protected (PXP) surface; on version 30+ bit 0 `PLANE_SURF_ASYNC_UPDATE` requests an asynchronous flip.
Minimum GGTT alignment of the surface (Linux values):

| Version | Linear / X | Y / Yf / CCS | Tile 4, Y (Gen12) | Gen12+ CCS | CCS aux plane |
|---|---|---|---|---|---|
| 9-11 | 256 KB | 1 MB | - | - | 4 KB (any non-main colour plane) |
| 12+ | 4 KB | - | 4 KB | 16 KB | 4 KB |

On versions 9-11 with the IOMMU (VT-d) translating display accesses Linux raises cursor and some plane alignments to 64 KB
(scanout VT-d workaround). On version 12+ with DPT (9.3) multiply the 4 KB figures by 512 (the DPT itself must be aligned to
alignment/512 in GGTT); Alder
Lake-P surfaces that may be flipped asynchronously need 16 KB (x512 with DPT). Discrete parts of version 14+ need framebuffers in
memory with 64 KB physical pages for Tile 4 (`NEED64K_PHYS`).

The scanout must be in memory that the display can read coherently: write-combined or uncached CPU mappings, or flushed caches before
the flip. The display does not snoop CPU caches.

### 9.2 Tiling formats and modifiers

| DRM modifier (fourcc_mod_code(INTEL, n)) | Versions | `PLANE_CTL` tiling and compression bits |
|---|---|---|
| `DRM_FORMAT_MOD_LINEAR` | all | tiling 0 (linear); stride in 64-byte units |
| `I915_FORMAT_MOD_X_TILED` (1) | 9-29 (none on 30+) | `PLANE_CTL_TILED_X` |
| `I915_FORMAT_MOD_Y_TILED` (2) | 9-13 | `PLANE_CTL_TILED_Y` |
| `I915_FORMAT_MOD_Yf_TILED` (3) | 9-11 | `PLANE_CTL_TILED_YF` |
| `I915_FORMAT_MOD_Y_TILED_CCS` (4), `Yf_TILED_CCS` (5) | 9-11 | Y or Yf + `RENDER_DECOMPRESSION_ENABLE`; aux CCS at colour plane 1 |
| `I915_FORMAT_MOD_Y_TILED_GEN12_RC_CCS` (6) | 12-13 | Y + render decompression + `CLEAR_COLOR_DISABLE`; CCS at plane 1 |
| `I915_FORMAT_MOD_Y_TILED_GEN12_MC_CCS` (7) | 12-13 | Y + `MEDIA_DECOMPRESSION_ENABLE`; CCS planes 1 (or 2/3 for NV12-like) |
| `I915_FORMAT_MOD_Y_TILED_GEN12_RC_CCS_CC` (8) | 12-13 | Y + render decompression (clear colour on); CCS plane 1, clear colour plane 2 |
| `I915_FORMAT_MOD_4_TILED` (9) | 13+ | `PLANE_CTL_TILED_4` |
| `I915_FORMAT_MOD_4_TILED_DG2_RC_CCS` (10) | 13 (DG2) | 4 + render decompression + clear colour disable; CCS in a reserved area outside the object (flat CCS) |
| `I915_FORMAT_MOD_4_TILED_DG2_MC_CCS` (11) | 13 (DG2) | 4 + media decompression + clear colour disable; flat CCS |
| `I915_FORMAT_MOD_4_TILED_DG2_RC_CCS_CC` (12) | 13 (DG2) | 4 + render decompression; flat CCS; clear colour at plane 1 |
| `I915_FORMAT_MOD_4_TILED_MTL_RC_CCS` (13) | 14 | 4 + render decompression + clear colour disable; CCS plane 1 |
| `I915_FORMAT_MOD_4_TILED_MTL_MC_CCS` (14) | 14 | 4 + media decompression; CCS planes 1 (or 2/3) |
| `I915_FORMAT_MOD_4_TILED_MTL_RC_CCS_CC` (15) | 14 | 4 + render decompression; CCS plane 1, clear colour plane 2 |
| `I915_FORMAT_MOD_4_TILED_LNL_CCS` (16) | 20+ | 4 + render decompression; compression state kept by the memory controller (Xe2) |
| `I915_FORMAT_MOD_4_TILED_BMG_CCS` (17) | 14+ (discrete, Battlemage) | 4 + render decompression; Xe2 discrete compression |

Tile geometry: X tile = 512 bytes x 8 rows; Y tile = 128 bytes x 32 rows (16-byte columns); Yf = 4 KB tile with 2D sub-tiles
(size per bpp); Tile 4 = 4 KB tile, 128 bytes x 32 rows, with 64 B x 8 row units inside (see
[ExecutionUnitIsa.md](ExecutionUnitIsa.md) and the Mesa `isl` tiling code for the exact swizzles). Stride register value: linear
surfaces in units of 64 bytes; tiled surfaces in units of the tile width in bytes (512 for X, 128 for Y/Tile 4), or, when rotated 90
or 270 degrees, in units of the tile height in rows.

**Gen12 CCS (versions 12-14):** the CCS is a linear plane where one 64-byte CCS cache line covers 4 x 1 main-surface tiles (4 bits
per main-surface cache-line pair). The main surface pitch must be a multiple of 4 tile widths. `PLANE_AUX_DIST` holds the distance
from the main surface to the CCS in bytes ([31:12]); on versions 9-11 its [11:0] also hold the CCS stride (in the same units as
the main stride). On version 12+ the CCS stride is implied. **Clear colour (`_CC` modifiers):** the clear-colour plane holds 32
bytes: four 32-bit raw channel values (used by the render engine), then the 64-bit converted value that the display uses, then 8
bytes ignored by the display. The driver reads the converted value at offset 16 of the clear-colour plane and writes it to
`PLANE_CC_VAL` (two dwords: low then high) before each flip. **Flat CCS (DG2, Xe2):** compression metadata is held by the memory
controller in a reserved region; the display needs only the decompression bit.

Gen9-11 CCS: each CCS tile (a 128 B x 32 row Y tile) covers a 1024 x 512 pixel area of the main surface; CCS pitch is a multiple of
128 bytes. Only 8:8:8:8 RGB formats; on Skylake only planes 1 and 2 of pipes A and B (and Gemini Lake any plane on pipes A and B)
support it.

Which planes support what (Linux capability rules): version 9: X, Y, Yf; RC CCS on planes 1-2 of pipes A/B. Version 10: as 9 but RC
CCS on every plane of pipes A/B. Version 11: X, Y, Yf, RC CCS on every plane. Version 12+: X (to version 29), Y (12) or Tile 4 (13+),
RC CCS and RC CCS with clear colour on every plane, MC CCS on planes 1-5 (not on Tiger Lake steppings needing Wa_14010477008).

### 9.3 Display page tables (DPT, version 13+)

From version 13 a tiled framebuffer may be mapped through a per-framebuffer **display page table**: a contiguous array of 64-bit
GGTT-format PTEs (one per 4 KB page of the framebuffer, same encoding as the GGTT) placed in GGTT-visible memory (local memory on
discrete parts, else stolen or system memory). The DPT is itself mapped into the GGTT. With DPT, `PLANE_SURF` = GGTT address of the
DPT + (surface offset within the DPT address space) / 512, i.e. the GGTT address of the PTE of the first page. Linear framebuffers
never use DPT. Enable or disable DPT use: version 13 `CHICKEN_MISC_2` bit `CHICKEN_MISC_DISABLE_DPT`; version 14 per plane
`PLANE_CHICKEN` bit 19 `PLANE_CHICKEN_DISABLE_DPT` (clear to use DPT). On Alder Lake-P and version 14+ with DPT, the driver remaps
the framebuffer so that each row of tiles starts at a power-of-two stride in the DPT address space (the "POT stride remap");
`PLANE_STRIDE` is then the remapped stride. The remapped stride in tiles is the source stride (CCS framebuffers, whose AUX stride the
hardware derives from the main stride) or the visible width in tiles (others), raised to at least 8 tiles and rounded up to a power
of two; each colour plane's remapped view starts on a 2 MB boundary of the DPT address space (512 PTEs). The Linux driver states
this as an Alder Lake-P hardware need ("the only platform needing a POT stride has a minimum of 8 main surface tiles") and applies
the same rule to every version 14+ part; no public specification for Alder Lake-P or later says so (19).

The ACM PRM (DG2, "Display Page Tables") adds: on DG2 tiled framebuffers must be mapped through a DPT (linear ones through the
GGTT); a DPT need only cover its framebuffer plus padding, its pages may be physically discontiguous, and padding entries need not
be valid; each surface starts at offset 0 of its own DPT, and the Y and UV surfaces of a planar YUV framebuffer and an integrated
part's compression control surface each have their own DPT; display scan-out is the only engine that walks a DPT, so a framebuffer
that other engines access through the GTT needs a GGTT mapping as well; and a DPT holds physical addresses, so it must never be
mapped into a CPU or GPU address space an untrusted client can reach. (Linux maps all colour planes of one framebuffer into one
DPT, each plane at its own offset; the PRM rule of one DPT per surface is the documented form.)

DPT contents are lost across suspend if they are in stolen memory; rewrite them on resume.

## 10. Command submission: DSB and flip queues

The display has no ring buffer. Two mechanisms let the hardware apply register writes on its own.

### 10.1 Display State Buffer (DSB, version 12+)

Each pipe has DSB engines (three in Linux use: id 0-2) that fetch a buffer of instructions from GGTT memory and perform register
writes timed to the pipe, so that many registers can be updated inside one vertical blank without CPU timing. DSBs can only write
pipe, plane, transcoder and some related registers (not read them).

Registers per DSB at `0x70B00 + 0x1000 * pipe + 0x100 * id`: `DSB_HEAD` +0x0 (GGTT address of the first instruction), `DSB_TAIL`
+0x4 (GGTT address after the last; writing it starts execution), `DSB_CTRL` +0x8 ([31] ENABLE, [29] buffer reiterate, [28] wait for
vblank before starting, [27] wait for a scanline window, [16] HALT, [8] NON_POSTED, [0] BUSY), `DSB_MMIOCTRL`, `DSB_POLLFUNC`,
`DSB_POLLMASK`, `DSB_STATUS`, `DSB_INTERRUPT` +0x28 (enable and status bits for programming done, poll error, response timeout,
GTT fault, ATS fault, GOSUB), `DSB_CURRENT_HEAD`, `DSB_PMCTRL` (DEwake scanline), `DSB_PMCTRL_2`, `DSB_CHICKEN` +0xF0. Fields are in
the Registers companion.

Instruction format: 8 bytes, little endian, aligned to 8 bytes. Dword 1 bits [31:24] = opcode; the buffer length must be a multiple of
64 bytes (pad with zeros, which are NOOPs).

| Opcode | Name | Dword 0 | Dword 1 [23:0] |
|---|---|---|---|
| 0x0 | NOOP | 0 | 0 |
| 0x1 | MMIO write | value | [23:20] byte enables (0xF = all four bytes), [19:0] register offset |
| 0x2 | wait µs | count + 1 (Linux adds one) | 0 |
| 0x3 | wait for scanline | (unused by Linux) | |
| 0x4 | wait vblanks | number of vblanks | 0 |
| 0x5 | wait while the scanline is inside a window | lower scanline in [19:0] of the 64-bit window value (bits [39:20] upper scanline, spanning both dwords) | upper bits of the window |
| 0x6 | wait while the scanline is outside a window | as 0x5 | as 0x5 |
| 0x7 | raise interrupt (`DSB_PROG_INT_STATUS`) | 0 | 0 |
| 0x9 | indexed write: write N values to one register (for LUT data ports) | N (count of values) | [19:0] register offset; the N values follow as dwords, padded to 8 bytes |
| 0xA | poll register until `(reg & POLLMASK) == value`, as configured by `DSB_POLLFUNC` (wait time, count) | value | [19:0] register offset |
| 0xC | GOSUB (version 30+): run another buffer of the same DSB | the low 32 bits of the 64-bit value (tail >> 6) \| ((head >> 6) << 26): tail in [25:0], head bits [5:0] in [31:26] | [19:0] = the rest of head >> 6 (bits 51:32 of the value; head occupies value bits [51:26]), [23:20] reserved. Head and tail are GGTT addresses in 64-byte units. Wa_16024917128: the GOSUB must not sit in quadword slot 6 or 7 of a 64-byte line (pad with NOOPs to the next line), and the rest of the line after it must be NOOPs |

Scanline values in DSB instructions use the hardware scanline counter numbering, which is offset from the mode's line numbers (the
same offset as `PIPEDSL`, see 12.1.3).

Starting a DSB: check `DSB_CTRL.BUSY` is clear; write `DSB_CTRL = ENABLE` (plus wait-for-vblank when wanted); program `DSB_CHICKEN`
and `DSB_INTERRUPT` (clear old status, enable programming-done and error interrupts); write `DSB_PMCTRL = 0`; write `DSB_HEAD`, then
`DSB_TAIL`. Waiting: poll `BUSY` clear (Linux 1 ms); on timeout write `ENABLE | HALT`. Then write `DSB_CTRL = 0` and clear the
interrupt status. A "non-posted" section (set `DSB_NON_POSTED` in `DSB_CTRL` from the buffer, then 4 NOOPs) makes each write
complete before the next. Before a poll instruction write `DSB_POLLMASK` and `DSB_POLLFUNC` from the buffer and add 5 NOOPs.

### 10.2 Flip queues (version 20+)

On version 20+ the pipe DMC can run a DSB buffer at a given time stamp ("flip queue", FQ; `intel_flipq.c`). Linux uses it only when
the `enable_flipq` parameter is set, the DMC firmware is loaded, and the version is 20, or 30+ with the VRR timing generator always in
use. Pipe *p* registers are at the pipe A offset + 0x400 × *p*:

| Register | Pipe A | Fields |
|---|---|---|
| `PIPEDMC_CTL` | 0x5F064 | [31] HALT, [27] STEP, [23] CLOCKGATE |
| `PIPEDMC_FQ_CTRL` | 0x5F078 | [31] ENABLE, [29] ASYNC, [0] PREEMPT |
| `PIPEDMC_FQ_STATUS` | 0x5F098 | [31] BUSY, [1] window-2 live, [0] window-1 live |
| `PIPEDMC_FPQ_ATOMIC_TP` | 0x5F0A0 | tails written together: plane 3 queue [31:26], plane 2 [24:19], plane 1 [17:12], fast [10:6], general [4:0] |
| `PIPEDMC_SCANLINECMPLOWER` / `UPPER` | 0x5F120 / 0x5F124 | lower: [31] in-range compare enable, [30] out-of-range enable, [20:0] line; upper: [20:0] line |
| `PIPEDMC_FPQ_HP` / `_TP` / `_CHP` (head, tail, current head) per queue | plane 1 0x5F128/12C/130, plane 2 0x5F138/13C/140, plane 3 0x5F168/16C/170, general 0x5F174/178/17C, fast 0x5F180/184/188 | entry index |
| `PIPEDMC_FPQ_TS` | 0x5F134 | current time stamp (the clock the entries' presentation times are in) |
| `PIPEDMC_FPQ_CTL1` | 0x5F160 | [0] software DMC wake |
| `PIPEDMC_INTERRUPT` / `_MASK` | 0x5F190 / 0x5F194 | [3] flip-queue programming done, [2] error, [1] GTT fault, [0] ATS fault |

Queues live in the pipe DMC's memory, at the pipe DMC payload's load address (8.3) plus: plane 1 queue 0x008, plane 2 0x108, plane 3
0x208 (64 dwords each, 4-dword entries, so 16 entries), general queue 0x308 and fast queue 0x3C8 (48 dwords each, 6-dword entries, 8
entries). Entry layout, version 20: dword 0 presentation time stamp; dword 1 DSB head (GGTT address); dword 2 [31] interrupt when
executed, [30:29] DSB engine id, [28] executed (set by the DMC), [15:0] DSB buffer size in 64-byte units; dword 3 0; general/fast
queues add dword 4 (second DSB head) and dword 5 (second DSB id and size), 0 when unused. Version 30+: dword 0 time stamp; dword 1 0;
dword 2 [31] interrupt, [30] need push, [29] block push, [28] executed, [25:24] DSB id, [15:0] size in 64-byte units; dword 3 DSB
head; general/fast dword 4 second DSB id and size, dword 5 second DSB head.

Procedure:

- Reset (pipe disabled): `FQ_CTRL` = 0, both scan-line compare registers 0, every queue's HP and CHP 0, `FPQ_ATOMIC_TP` = 0.
- Enable: execution time = 100 µs (DSB) + ceil(CD clock kHz × *f* / 540000) µs + SAGV block time, with *f* = 120 on version 30+ and
  280 on version 20; convert to lines; trigger line = vertical blank start − those lines. Version 30+: write the line count to
  pipe DMC memory at load address + 0x6B8 and 100 to load address + 0x6C0 (firmware variables). Write `SCANLINECMPUPPER` = trigger
  line, `SCANLINECMPLOWER` = in-range enable | (trigger line − 2); enable the pipe DMC event 0x2D (scan line in range, version 20)
  or 0x2B (full flip-queue wake, version 30+) (8.4); `FQ_CTRL` = ENABLE.
- Queue a flip: check the queue is not full ((tail − current head) mod size < size − 1); add the current `FPQ_TS` to the wanted
  time; set `FQ_CTRL.PREEMPT` and wait for `FQ_STATUS.BUSY` to clear (time-out = the execution time rounded up to ms); write the
  entry dwords at queue base + 4 × (tail × entry size + i); advance the tail; write all tails to `FPQ_ATOMIC_TP`; clear PREEMPT;
  write `FPQ_CTL1` = 1 to wake the DMC.
- Disable: preempt as above, `FQ_CTRL` = 0, disable the event, clear both scan-line compare registers.
- Wa_18034343758 (version 20, Panther Lake A0): the DSB buffers run by the queue wait 2 µs before their writes and end by writing 0
  to `PIPEDMC_CTL` (un-halting the pipe DMC).

## 11. Rendering / compute state

Not applicable: the display engine has no rendering or compute pipeline. See [Gen9Skylake.md](Gen9Skylake.md) and the other GPU
documents.

## 12. Display

### 12.1 Pipes, transcoders and timings

#### 12.1.1 Timing registers

All timing registers hold values minus one. Per transcoder (offset rule in 5.2):

| Register | [31:16] | [15:0] |
|---|---|---|
| `TRANS_HTOTAL` | htotal - 1 | hactive - 1 |
| `TRANS_HBLANK` | hblank end - 1 | hblank start - 1 |
| `TRANS_HSYNC` | hsync end - 1 | hsync start - 1 |
| `TRANS_VTOTAL` | vtotal - 1 | vactive - 1 |
| `TRANS_VBLANK` | vblank end - 1 | vblank start - 1 |
| `TRANS_VSYNC` | vsync end - 1 | vsync start - 1 |
| `TRANS_VSYNCSHIFT` | - | horizontal position of vsync in interlaced modes (versions below 35) |
| `PIPESRC` (per pipe) | source width - 1 | source height - 1 |

Rules:

- Interlaced: subtract one more from vtotal and vblank end; `TRANS_VSYNCSHIFT` = hsync start - htotal/2 (add htotal if negative).
  Version 35 has no interlace support (no `VSYNCSHIFT`, no interlace field in `TRANSCONF`).
- Version 12: vblank start = vactive + set context latency (SCL). Version 13+: write `TRANS_SET_CONTEXT_LATENCY` = SCL and program
  vblank start = 1 (the hardware derives the delayed vblank). SCL is the number of lines between the undelayed vblank (start of
  the safe window for double-buffered updates) and the delayed vblank where registers latch: 0 unless PSR needs more, at least 1
  on version 30+. On versions below 12, use `CHICKEN_TRANS` "frame start delay" (field = delay - 1, delay normally 1).
- Version 30+: write `DP_MIN_HBLANK_CTL(transcoder)` with the minimum hblank in symbols (computed for DP 128b/132b and DSC; 0 when
  not needed).
- Nova Lake A-stepping: vtotal is programmed as 1 (hardware bug workaround; the real total comes from VRR registers).
- `TRANS_MULT` = pixel multiplier - 1 (not for transcoder EDP).
- `PIPE_MISC`: bpc field [7:5] (0 = 8, 1 = 10, 2 = 6, 4 = 12 on version 13+), dither enable [4] with type [3:2] (0 spatial), output
  colour space YUV [11] for YCbCr 4:4:4/4:2:0 output, YUV420 enable [27] (and full-blend mode [26] below version 30), HDR precision
  mode [23] on version 11+ when only HDR planes are used, pixel rounding truncation [8] on version 12+.

#### 12.1.2 DP M/N values

For DP and eDP the transcoder needs the data and link M/N ratios (`PIPE_DATA_M1`, `PIPE_DATA_N1`, `PIPE_LINK_M1`, `PIPE_LINK_N1`;
the "2" set is for DRRS on eDP). Each value is 24 bits ([23:0]); `DATA_M1` bits [30:25] hold TU size - 1 (TU = 64).

- data M/N: M / N = (pixel clock * bpp / 8 * bw overhead) / (link rate * lanes * coding efficiency / 8), with N fixed to 0x8000000
  and M computed accordingly, then both halved until they fit in 24 bits. bpp is the link bpp (compressed bpp with DSC). The
  overhead factor covers SSC (0.5%), FEC, MST and DSC symbol overheads as defined by the DisplayPort standard (Linux uses the DRM
  helper `drm_dp_bw_overhead`). Coding efficiency is 8/10 for 8b/10b and 128/132 for UHBR rates.
- link M/N: M / N = pixel clock / link symbol clock, with N fixed to 0x80000; link symbol clock = link rate * 10 / 10 for 8b/10b and
  link rate * 10 / 32 for 128b/132b.
- Write `LINK_N1` last: it arms the double-buffered update of all four registers.

#### 12.1.3 Mode-set order for one pipe (Haswell-style, used on all Gen9+)

Enable:

1. Enable the pipe's DMC (8.4 step 9).
2. Port "pre-PLL" step (Type-C: take PHY ownership, 12.7), then enable the PLL (12.4), then the port's pre-enable (DDI clock
   routing, power up the PHY lanes, link training for DP, 12.5.1).
3. Enable DSC (12.10) and on version 14+ the uncompressed joiner if used; write `PIPESRC` and `PIPE_MISC`.
4. Transcoder: M/N, timings, `TRANS_MULT`, frame start delay, `TRANSCONF` (interlace mode; enable bit set later).
5. Scalers / panel fitter (12.3), colour (12.13), line-time watermark (`WM_LINETIME`, 12.9), `PIPE_CHICKEN` (version 11+),
   initial watermarks.
6. Port enable (12.5.1): this enables `TRANS_DDI_FUNC_CTL`, then `TRANSCONF.ENABLE` ([31]); on version 13+ with DSC also set
   `TRANSCONF` pixel count scaling to x4 (Wa_1409098942); on version 14+ clear `DP_DSC_INSERT_SF_AT_EOL_WA` and on version 14 set
   `DP_FEC_BS_JITTER_WA` in `CHICKEN_TRANS` before enabling. Wait until the scanline counter (`PIPEDSL`) moves.
7. Planes are enabled afterwards by the normal plane update.

Disable: planes off, port disable (which clears `TRANSCONF.ENABLE`, waits for the pipe to stop by checking that `PIPEDSL` stops
changing (100 ms), clears `TRANS_DDI_FUNC_CTL`), on version 12+ clear `FECSTALL_DIS_DPTSTREAM_DPTTG` in `CHICKEN_TRANS`, port
post-disable, PLL off, pipe DMC off.

The scanline counter `PIPEDSL` (0x70000 + pipe stride; [19:0] line, [31] current field) increments at the leading edge of hsync and
counts from vtotal - 1 on the first active line, so it reads one less than the mode's line number. Convert with
`line = (PIPEDSL + vtotal + offset) mod vtotal`, where offset = 1 on version 20+ and Battlemage; on versions 9-14 offset = 2 for an
HDMI output and 1 for every other output. A reading of 0 just before vblank start can be spurious: re-read every 1 µs (up to 100
times) until the value changes. The hardware frame counter `PIPE_FRMCOUNT` (0x70040 + stride) is a full 32-bit counter usable as
the vblank counter; `PIPE_FLIPCOUNT` (0x70044) counts flips. `PIPE_FRMTMSTMP` (0x70048) latches the free-running microsecond
counter `IVB_TIMESTAMP_CTR` (0x44070) at every start of vertical blank (`PIPE_FLIPTMSTMP`, 0x7004C, at flips). Where the scanline
counter is unusable, compute the line as `vblank_start + (TIMESTAMP_CTR - FRMTMSTMP) x pixel_clock_kHz / (1000 x htotal)` (clamped
to vtotal - 1, modulo vtotal), reading `FRMTMSTMP` before and after `TIMESTAMP_CTR` and retrying until both reads agree. On version
11+ DSI command mode (TE driven) the frame counter only advances at the TE after the one that started the frame, so use a software
counter there.

#### 12.1.4 Big joiner and uncompressed joiner

A mode too wide for one pipe (above the per-pipe width or pixel rate limits) is split across two (or four on version 14+ "ultra
joiner") adjacent pipes: the primary pipe drives the transcoder and the secondary pipes each render a vertical slice. With DSC the
slices are compressed separately ("big joiner", version 11+); without DSC version 14+ supports the uncompressed joiner. Control bits
are in `ICL_PIPE_DSS_CTL1` (joiner enable, primary/secondary, uncompressed joiner, ultra joiner) per pipe; the limits, the
programming and the order are in 12.10.4.

### 12.2 Universal planes and cursor

#### 12.2.1 Plane numbering and capabilities

| Versions | Planes per pipe | HDR planes (input CSC, chroma upsampler, 16:16:16:16 F, wide gamut) | SDR planes usable as NV12 Y source |
|---|---|---|---|
| 9 | 3 (pipe C: 2) | none | none (NV12 on planes 1-2 of pipes A/B, two-pass via the scaler's NV12 mode) |
| 10 | 4 | none | none |
| 11-12 (except RKL) | 7 | planes 1-3 | planes 6 and 7 |
| RKL, 13+ | 5 | planes 1-3 | planes 4 and 5 |

FBC (12.16.3) is attached to plane 1 before version 20 and to any HDR plane (1-3) on version 20+.

Pixel formats (`PLANE_CTL` format field and order bits; names are DRM fourccs; companion has the exact encodings):

| Group | Formats |
|---|---|
| All versions | C8 (indexed), RGB565, XRGB/XBGR/ARGB/ABGR8888, XRGB/XBGR2101010, XRGB/XBGR16161616F (only HDR planes on 11+), YUYV/YVYU/UYVY/VYUY, XYUV8888 |
| Version 9 planes 1-2 of pipes A/B | + NV12 |
| Version 10 | + NV12, P010, P012, P016 |
| Version 11+ SDR planes | + ARGB/ABGR2101010, Y210, Y212, Y216, XVYU2101010 (Y410); the UV-capable planes (1-5) also NV12, P010, P012, P016 |
| Version 11+ HDR planes | everything above plus ARGB/ABGR16161616F, XVYU12_16161616 (Y412), XVYU16161616 (Y416) |

`PLANE_CTL` encoding rules used by Linux: XBGR/ABGR orders set the "RGBX order" bit; YUV 4:2:2 orders are a 2-bit field; alpha
handling is in `PLANE_CTL` on version 9 (disable / software-premultiplied / hardware-premultiplied) and in `PLANE_COLOR_CTL` from
version 10. Rotation field: 0, 90, 180, 270 degrees (note that the hardware's 90 and 270 are the reverse of DRM's counter-clockwise
convention: DRM 90 is hardware 270). Version 11+: horizontal flip bit. Colour key enable bits (source or destination). ADL-P
(Wa_22012358565, version 13): arbitration slots field [30:28]: semi-planar 16-bit 1, else 0; packed 8 bytes/pixel 3, 4 bytes 1, else
0; also set `PIPE_ARB_USE_PROG_SLOTS` in `PIPE_ARB_CTL` when enabling the transcoder.

Size limits (source width x height in pixels):

| Version | Max width | Max height | Min width |
|---|---|---|---|
| 9 | linear/X: 5120 (4096 for 8 bytes/pixel); Y/Yf: 4096 (2048 for 8 B/px) | 4096 | - |
| 10 | linear/X: 5120 (4096 at 8 B/px); Y/Yf: 5120 (2048 at 8 B/px) | 4096 | - |
| 11-29 SDR planes | 5120 | 4320 | 16 / bytes per pixel + 2; on ADL-P and version 14+: 16 / bytes per pixel |
| 11-29 HDR planes | 5120 (4096 for semi-planar YUV) | 4320 | as above |
| 30+ | 6144 (4096 for semi-planar YUV) | 4320 | 16 / bytes per pixel |

Maximum stride: version 9-12: min(8192 pixels, 32 KB); version 13+: min(65536 pixels, 128 KB) (for 90/270 rotation the pixel limit
applies to bytes / bpp).

#### 12.2.2 Programming a plane

Registers that are not armed (any order; take effect with the arming write): `PLANE_STRIDE` (stride in units, 12.2 / 9.2),
`PLANE_POS` (y << 16 | x on the pipe; 0,0 when the plane uses a scaler), `PLANE_SIZE` ((height - 1) << 16 | (width - 1) of the
source), `PLANE_KEYVAL`, `PLANE_KEYMSK`, `PLANE_KEYMAX` (colour key), `PLANE_OFFSET` (y << 16 | x: the x/y offset of the top-left
source pixel inside the surface, in pixels, after the surface base was aligned to a tile boundary), `PLANE_CC_VAL` (clear colour),
`PLANE_AUX_DIST`, `PLANE_CUS_CTL` (HDR planes: chroma upsampler for NV12-like formats on versions 11+), `PLANE_COLOR_CTL` (10+),
the plane input CSC and LUTs (12.13), watermarks and `PLANE_BUF_CFG` (12.9), `SEL_FETCH_PLANE_*` for PSR2 selective fetch (12.11).

Arming sequence: program the scaler for the plane if any (12.3); selective-fetch enable; `PLANE_PIXEL_NORMALIZE` (HDR planes on parts
that have it, needed with FBC for FP16 formats: enable with factor 1.0); `PLANE_CTL`; finally `PLANE_SURF`. Disable: write the
watermarks (all zero / disabled), `PLANE_CUS_CTL` = 0 for HDR planes, `PLANE_CTL` = 0, `PLANE_SURF` = 0.

Asynchronous flip (update the address without waiting for vblank; only the surface address may change): version 9-11 with X/Y/Yf
(Yf/CCS: Ice Lake only; never linear); version 12+ with linear, X, Y, Tile 4 and RC CCS without clear colour. Below version 30 set
`PLANE_CTL_ASYNC_FLIP` in `PLANE_CTL`; on 30+ set bit 0 of `PLANE_SURF`. Write `PLANE_CTL` then `PLANE_SURF`. The flip-done interrupt
(14) reports completion.

**NV12 on version 11+ SDR planes:** semi-planar YUV is split across two planes: the UV plane (the one the client programmed) and a
linked Y plane (planes 6/7, or 4/5 on 13+ and RKL) that the driver allocates; set `PLANE_CUS_CTL` on HDR planes, or for SDR planes
bind the scaler in planar mode with `PS_BINDING_Y_PLANE` naming the Y plane, and set bit 19 (`PLANE_CTL_YUV420_Y_PLANE`) in the Y
plane's `PLANE_CTL`. For HDR UV planes `PLANE_CUS_CTL` names the Y plane: bit 30 selects plane 6 (0) or 7 (1) on versions 11-12, plane
4 (0) or 5 (1) on Rocket Lake and version 13+, with the enable bit 31 and the upsampler phase fields (companion).

**Reading back what firmware programmed:** `PLANE_CTL` format/tiling, `PLANE_SURF` (GGTT address), `PLANE_STRIDE`, `PLANE_SIZE` and
`PLANE_OFFSET` give enough to wrap the firmware framebuffer and take it over.

**90 and 270 degree rotation** (TGL PRM and ACM PRM, "Plane Rotation Programming"; Linux allows it on versions 9-12 with Y or Yf
tiling only, and not at all from version 13): 180 degrees needs nothing but the rotation field, because the hardware walks pages and
cache lines in reverse. For 90 and 270 degrees the hardware cannot walk the pages of a tiled surface sideways, so it is a hardware
requirement (not a driver convenience) that the driver gives it a remapped GTT view: a second set of GTT entries for the same pages,
ordered so that the hardware reads them sequentially as if the image were not rotated. For 90 degrees the view takes each column of
tiles from the bottom tile row up (in the PRM's example, a surface 6 tiles wide and 4 tile rows high, the remapped view starts with
pages 18, 12, 6, 0). Then program, for 90 degrees:

- `PLANE_SURF` = GGTT address of the remapped view;
- `PLANE_STRIDE` = surface height in tiles (the stride of the remapped view, not of the original surface);
- `PLANE_SIZE` width and height swapped (plane width = original plane height, height = original width);
- `PLANE_OFFSET` x = surface height in tiles x tile height - plane y offset - plane height (always >= 0), y = original plane x offset;
- use a scaler if the rotated image must be fitted to the pipe.

270 degrees uses the same remapped view with the rotation field set to 270; the left/right split regions of a joined plane swap
positions for 180 and 270 degrees. For planar YUV each of the Y and UV surfaces is remapped separately (pages holding both are mapped
twice) and the UV start is x = UV surface height in tiles x tile height - UV y start - UV height, y = UV x start (non-rotated
values). Decompression (render-compressed surfaces) and 16-bit RGB formats are not supported with 90/270 rotation. Worked example
from the PRM: a 1920x1200, 4 bytes/pixel Y-tiled plane panned to (100, 150) in a surface 50 tiles high has, unrotated, stride 60,
size 1920x1200, offset (100, 150); rotated 90 degrees it has stride 50, size 1200x1920, offset (250, 100), where 250 = 50 x 32 - 150 -
1200.

#### 12.2.3 Cursor

The cursor is a separate plane per pipe (above all universal planes) at `0x70080 + 0x1000 * pipe`: `CURCNTR` (mode: 64x64, 128x128
or 256x256 ARGB; 180-degree rotation; ADL-P arbitration slots = 1), `CURBASE` (GGTT address, arming register), `CURPOS` (signed
x/y with sign bits), `CUR_FBC_CTL` +0x20 (versions 9-13: non-square cursor: enable [31] and height - 1 in [7:0]; height 8 to the
width when unrotated), watermarks `CUR_WM(level)` 0x70140 + 4*level, `CUR_WM_TRANS` 0x70168, SAGV watermarks, `CUR_BUF_CFG`
0x7017C. Write order: `CUR_FBC_CTL`, `CURCNTR`, `CURPOS`, `CURBASE` (if only the position changed, `CURPOS` then `CURBASE`).
Cursor surfaces must be linear ARGB8888, 4 KB aligned (64 KB on versions 9-11 when the IOMMU translates display accesses).

### 12.3 Pipe scalers and the panel fitter

Each pipe has up to two scalers (12.1 table) that can be bound either to a plane (scaling that plane before blending) or to the
whole pipe output ("panel fitter", for driving a panel at its native resolution, or YCbCr 4:2:0 output down-sampling).

`SKL_PS_CTRL(pipe, scaler)` fields used: [31] enable; on version 9 the mode field [29:28]: 0 dynamic, 1 high quality (only when a
pipe has two scalers and only one is in use: use scaler 0 in HQ mode), 2 NV12; on version 10+ mode bit [29]: 0 normal, 1 planar
(for SDR-plane NV12 with a linked Y plane: `PS_BINDING_Y_PLANE` field [7:5] = Y plane index + 1, plane 1 = index 0; versions 11-12);
binding [27:25]: 0 = pipe, plane id + 1 = that plane; filter [24:23]: 0 medium (default), 1 programmed coefficients.
Version 30+ scaler 1 can also run the CASF sharpness filter (`SHARPNESS_CTL`: enable [31], strength [15:8], window 3x3/5x5/7x7 in
[1:0]); with CASF the filter select is "programmed".

Programming a scaler:

1. `PS_CTRL` = enable | binding | mode | filter select.
2. Phases: `PS_VPHASE` and `PS_HPHASE` = Y phase << 16 | UV/RGB phase. Phase for a subsampling factor `sub` (1 or 2), scale
   `scale` (16.16 fixed point = source / destination) and whether chroma is co-sited: start at -0x8000 (i.e. -0.5); if co-sited add
   (sub - 1) * 0x8000 / sub; add scale / (2 * sub). If the result is negative add 0x10000 and leave the "trip" bit clear, else set
   the trip bit [0]. The register value is ((phase >> 2) & 0xFFFE) | trip. For NV12 on non-HDR planes: Y phases with sub = 1, UV
   horizontal with sub = 2 co-sited, UV vertical with sub = 2 not co-sited. Otherwise Y phases 0 and RGB phases with sub = 1.
3. `PS_WIN_POS` = x << 16 | y, `PS_WIN_SZ` = width << 16 | height of the destination window on the pipe.
4. Nearest-neighbour filter (versions 10+, when requested): write `GLK_PS_COEF_INDEX_SET(set 0)` = auto-increment (bit 10), then
   17 x 7 taps as 16-bit values, two per dword (tap index = i mod 7; tap 3 = 0x0800, the others 0x3000), then reset the index to 0;
   select "programmed" filter with all four filter selects 0.

Limits: source 8x8 minimum (16x16 for semi-planar YUV); source maximum 4096x4096 (9-10), 5120x4096 (11), 5120x8192 (12-13), 4096x8192
(14+); destination 8x8 to 4096x4096 (9-10), 5120x4096 (11), 8192x8192 (12+). Scale factor (source/destination) up to 3.0 (exclusive)
in each direction; version 9 semi-planar YUV up to 2.0; version 14+ only scaler 0 may downscale vertically (scaler 1 vertical
factor at most 1.0). Pipe scaling with YCbCr 4:2:0 output: horizontal downscale below 1.5 and no vertical downscale. Each
downscaling plane or pipe scaler raises the minimum CD clock and the watermark/prefill needs (12.8, 12.9).

Panel fitter for the pipe uses binding = pipe with destination window = the fitted area. ADL-P (Wa_14011503117): mask
`XELPD_DISPLAY_ERR_FATAL_MASK` = ~0 while enabling the pipe scaler, then write 1 to `SKL_PS_ECC_STAT` of that scaler and restore the
mask to 0 after the first vblank. Gemini Lake (and version 10) pipe-scaler clock gating workaround: set the scaler's clock-gating
disable bits while enabling and clear them after the next vblank (bit names in the Registers companion under `CLKGATE_DIS_PSL`).

### 12.4 Display PLLs

Every DDI needs a port clock ("link clock", `port_clock` in kHz below): for DP the link rate (162000, 216000, 243000, 270000,
324000, 432000, 540000, 810000, and on 128b/132b PHYs 1000000, 1350000, 2000000 for UHBR10/13.5/20), for HDMI the TMDS character
rate (pixel clock x bpc/8, or the FRL rate), for DSI the DSI PLL frequency (12.15). Which PLL may drive which port:

| Platform | PLLs | Port assignment |
|---|---|---|
| SKL, KBL, CFL, CML (9) | DPLL0 (also the CD clock source, `LCPLL1_CTL`), DPLL1 (`LCPLL2_CTL`), DPLL2/3 (`WRPLL_CTL(0/1)`) | eDP: DPLL0 only (rate from the CD clock VCO); DP/HDMI: DPLL1-3 |
| BXT, GLK | one port PLL per port (`BXT_PORT_PLL_ENABLE(port)`, 0x46074 + 4*port) | port A, B, C use PLL 0, 1, 2 |
| ICL (11) | DPLL0, DPLL1 (combo), TBT PLL, MG PLL 1-4 | combo PHYs: DPLL0/1; Type-C: TBT PLL in Thunderbolt mode, else the port's MG PLL |
| JSL, EHL | DPLL0, DPLL1, DPLL4 | any; port A cannot use DPLL4 |
| TGL (12) | DPLL0, DPLL1, TBT PLL, TC PLL 1-6 (Dekel) | as ICL |
| RKL | DPLL0, DPLL1, DPLL4 | any |
| DG1 | DPLL0-3 | PHY A/B: DPLL0/1; PHY C/D: DPLL2/3 |
| ADL-S, RPL-S | DPLL0-3 | any |
| ADL-P, RPL-P (13) | DPLL0, DPLL1, TBT PLL, TC PLL 1-4 (Dekel) | as TGL |
| DG2 | one Synopsys MPLLB per PHY (A-D and TC1) | fixed: PHY A..D, TC1 |
| 14-30 (MTL, LNL, BMG, PTL) | the C10/C20 PHY PLL of each port; TBT PLL (always on, fixed) | fixed per port: port A/B (non-Type-C) "DPLL0/1", Type-C ports their TC PLL |
| 35 (NVL) | LT PHY PLL per port; TBT PLL | as above |

Linux lets ports share a PLL when the computed state is identical (two HDMI outputs at the same clock, MST streams). Ports can also be
reserved by the BIOS for "HTI" (hardware test interface): `HDPORT_STATE` (0x45050) bits tell which PLLs and PHYs are reserved; do
not use them (field layout in the Registers companion).

Reference clocks: Skylake to version 13 combo and Type-C PLLs use the CD clock reference (24, 19.2 or 38.4 MHz, 12.8); Broxton and
Gemini Lake port PLLs and the DG2 MPLLB use 100 MHz; C10/C20 and LT PHYs use their own reference (38.4 MHz).

#### 12.4.1 Skylake class (version 9 except BXT/GLK)

`DPLL_CTRL1` (0x6C058) holds six bits per PLL at bit `6*id`: [0] override (always set), [3:1] DP link rate, [4] SSC, [5] HDMI mode.
DP link rate codes (programmed value = port_clock / 2): 2700 MHz = 0 (port_clock 540000), 1350 = 1 (270000), 810 = 2 (162000),
1620 = 3 (324000), 1080 = 4 (216000), 2160 = 5 (432000). For HDMI set HDMI mode and program `DPLL_CFGCR1(id)`/`DPLL_CFGCR2(id)`
(0x6C040/0x6C044 for DPLL1, +8 per PLL; `DPLL_CFGCR1(0)` does not exist).

HDMI divider search (all integer arithmetic, frequencies in Hz): AFE clock = 5 x port_clock. Candidate DCO centre frequencies 8.4,
9.0 and 9.6 GHz. Even dividers 4, 6, 8, 10, 12, 14, 16, 18, 20, 24, 28, 30, 32, 36, 40, 42, 44, 48, 52, 54, 56, 60, 64, 66, 68, 70,
72, 76, 78, 80, 84, 88, 90, 92, 96, 98; odd dividers 3, 5, 7, 9, 15, 21, 35. For each centre and each even divider p compute
dco = p x AFE and deviation = 10000 x |dco - centre| / centre; accept it if dco >= centre and deviation < 100, or dco < centre and
deviation < 600, and it beats the best deviation so far (stop when a deviation of 0 is found). Try the odd list only if no even
divider was accepted. Split the chosen p into p0 (P divider), p1 (Q divider) and p2 (K divider):

| p | p0 | p1 | p2 |
|---|---|---|---|
| even, p/2 in {1, 2, 3, 5} | 2 | 1 | p/2 |
| even, p/2 even | 2 | p/4 | 2 |
| even, p/2 multiple of 3 | 3 | p/6 | 2 |
| even, p/2 multiple of 7 | 7 | p/14 | 2 |
| 3, 9 | 3 | 1 | p/3 |
| 5, 7 | p | 1 | 1 |
| 15 / 21 / 35 | 3 / 7 / 7 | 1 | 5 / 3 / 5 |

Register values: DCO = p0 x p1 x p2 x AFE; integer = DCO / (reference in Hz); fraction = (DCO / reference in MHz - integer x 10^6)
x 0x8000 / 10^6. `DPLL_CFGCR1` = [31] frequency enable | fraction << 9 ([23:9]) | integer ([8:0]). `DPLL_CFGCR2` = p1 << 8 (Q
ratio [15:8]) | (p1 != 1) << 7 (Q mode) | K code << 5 (p2 = 5, 2, 3, 1 -> 0, 1, 2, 3) | P code << 2 (p0 = 1, 2, 3, 7 -> 0, 1, 2, 4) |
centre code ([1:0]: 9.6 GHz = 0, 9.0 = 1, 8.4 = 3). Resulting port clock = DCO / (p0 p1 p2 x 5).

Enable DPLL1-3: read-modify-write the PLL's six bits in `DPLL_CTRL1`; write `CFGCR1`, `CFGCR2`; set bit 31 of the control register
(`LCPLL2_CTL` 0x46014, `WRPLL_CTL(0)` 0x46040, `WRPLL_CTL(1)` 0x46060); wait for `DPLL_STATUS` (0x6C060) bit `8*id` (lock), 5 ms.
DPLL0 only gets its `DPLL_CTRL1` bits written (it is running for the CD clock). Disable: clear bit 31.

Port clock routing: `DPLL_CTRL2` (0x6C05C): for port n, [3n] "select override" = 1, [3n+2:3n+1] PLL id, [15+n] "DDI clock off"
(clear to enable, set to gate). Write the selection and clear the gate in one read-modify-write.

DDI buffer drive strength on these parts: the DP entries of the buffer translation table go into `DDI_BUF_TRANS_LO/HI(port, i)`
(0x64E00 + 0x60*port + 8*i, i = 0..9; HDMI uses entry 9 only, loaded with the selected HDMI level) before the port is enabled,
with `DDI_BUF_BALANCE_LEG_ENABLE` (bit 31 of LO) when the VBT requests an I-boost. The level is selected per link-training step by
`DDI_BUF_CTL.DDI_BUF_TRANS_SELECT` ([27:24]). I-boost: `DISPIO_CR_TX_BMU_CR0` (0x6C00C) per-port balance leg field (value 1, 3 or 7
from the VBT or the table; else the per-port disable bit); for a 4-lane port A also program port E's field. Tables: BufferTranslations
companion.

#### 12.4.2 Broxton / Gemini Lake port PLLs

Reference 100 MHz, N = 1, M1 = 2, M2 in 10.22 fixed point. dot = round(round(ref x M1 x M2 / (N << 22)) / (P1 x P2 x 5)), where the
inner value is the VCO. DP rates use fixed dividers (P1, P2, M2): 162000: 4, 2, 32.4 (0x819999A); 216000: 3, 2, 32.4; 243000: 4, 1,
24.3 (0x6133333); 270000: 4, 1, 27.0 (0x6C00000); 324000: 4, 1, 32.4; 432000: 3, 1, 32.4; 540000: 2, 1, 27.0.

HDMI search: for P1 = 4 down to 2, for P2 = 20, 18, ..., 12, 10, 9, ..., 1: M2 = round(target x P1 x P2 x 5 x 2^22 / (ref x 2));
compute VCO and dot; valid if M2 is within [2, 255] x 2^22, VCO within 4.8-6.7 GHz and dot within 25-594 MHz; error_ppm =
10^6 x |target - dot| / target; take a candidate if error_ppm < 100 and its P is larger than the best so far (treat its error as 0),
or if error_ppm + 10 < best error.

Loop parameters by VCO (kHz): 6200000-6700000: prop 4, int 9, gain 3, target count 8; 4800000-6199999 except exactly 5400000:
prop 5, int 11, gain 3, target 9; 5400000: prop 3, int 8, gain 1, target 9. Lane stagger by port_clock: > 270000: 0x18; > 135000:
0x0D; > 67000: 0x07; > 33000: 0x04; else 0x02.

Enable sequence (registers `BXT_PORT_PLL_*` of the PHY/channel that drives the port, 12.6.2):

1. `BXT_PORT_PLL_ENABLE(port)`: set `PORT_PLL_REF_SEL` (bit 27, non-SSC reference).
2. Gemini Lake: set `PORT_PLL_POWER_ENABLE` (26) and wait for `PORT_PLL_POWER_STATE` (25), 200 µs.
3. `BXT_PORT_PLL_EBB_4`: clear the 10-bit clock enable. `EBB_0`: P1, P2. `PLL(0)`: M2 integer (M2 >> 22). `PLL(1)`: N.
   `PLL(2)`: M2 fraction (low 22 bits). `PLL(3)`: fraction enable if the fraction is non-zero. `PLL(6)`: proportional and integral
   coefficients and gain. `PLL(8)`: target count. `PLL(9)`: lock threshold 5. `PLL(10)`: DCO amplitude 15 with its override enable.
   (Read-modify-write only those fields.)
4. `EBB_4`: set `PORT_PLL_RECALIBRATE`, then write again with the 10-bit clock enable set.
5. Set `PORT_PLL_ENABLE` (31); wait for `PORT_PLL_LOCK` (30), 200 µs.
6. Gemini Lake: write `BXT_PORT_TX_DW5` (group) with `DCC_DELAY_RANGE_2` added to the lane-0 value.
7. `BXT_PORT_PCS_DW12` (group, read from lanes 0/1): lane stagger value | `LANESTAGGER_STRAP_OVRD`.

Disable: clear `PORT_PLL_ENABLE`; Gemini Lake: clear the power enable and wait for the power state to clear (200 µs).

#### 12.4.3 Combo PHY PLLs (versions 11-13)

`CFGCR0` = DCO fraction << 10 ([24:10]) | DCO integer ([9:0]); `CFGCR1` = Q ratio << 10 ([17:10]) | Q mode << 9 | K code << 6
([8:6]: K = 1, 2, 3 -> 1, 2, 4) | P code << 2 ([5:2]: P = 2, 3, 5, 7 -> 1, 2, 4, 8) | central frequency ([1:0]: 3 = 8400 on
version 11; 0 = "normal crystal" on 12+). Register addresses:

| Platform | CFGCR0 / CFGCR1 | Enable register |
|---|---|---|
| ICL, JSL, EHL | 0x164000 / 0x164004 + 0x80*pll (EHL DPLL4 uses index 4: 0x164200) | DPLL0 0x46010, DPLL1 0x46014; EHL DPLL4 0x46030 |
| TGL, ADL-P | DPLL0 0x164284/0x164288, DPLL1 0x16428C/0x164290, TBT 0x16429C/0x1642A0 | DPLL0/1 as ICL, TBT 0x46020 |
| RKL | 0x164284 + 8*pll / 0x164288 + 8*pll (DPLL4 = index 2) | 0x46010, 0x46014, DPLL4 0x46018 |
| DG1 | DPLL0/1 0x164284/0x16428C, DPLL2/3 0x16C284/0x16C28C (CFGCR1 +4) | 0x46010, 0x46014, 0x46030, 0x46034 |
| ADL-S | DPLL0 0x164284, DPLL1 0x16428C, DPLL2 0x164294, DPLL3 0x1642C0 (CFGCR1 +4) | 0x46010, 0x46014, 0x46018, 0x46030 |

Enable register bits (all of these PLLs): [31] `PLL_ENABLE`, [30] `PLL_LOCK`, [27] `PLL_POWER_ENABLE`, [26] `PLL_POWER_STATE`.
`TGL_DPLL0_DIV0(pll)` (0x164B00 + 0x100*pll) [27:25] is the AFC start-up value, written only when the VBT overrides it.

DP rates use fixed values (integer, fraction, P, K, Q mode, Q ratio; P/K as divider values):

| port_clock | 24 MHz reference | 19.2 / 38.4 MHz reference |
|---|---|---|
| 162000 | 0x151, 0x4000, P5, K2 | 0x1A5, 0x7000, P5, K2 |
| 216000 | 0x168, 0, P2, K2, Q mode 1, Q 2 | 0x1C2, 0, P2, K2, Q mode 1, Q 2 |
| 270000 | 0x151, 0x4000, P3, K2 | 0x1A5, 0x7000, P3, K2 |
| 324000 | 0x151, 0x4000, P5, K1 | 0x1A5, 0x7000, P5, K1 |
| 432000 | 0x168, 0, P2, K2 | 0x1C2, 0, P2, K2 |
| 540000 | 0x151, 0x4000, P3, K1 | 0x1A5, 0x7000, P3, K1 |
| 648000 | 0x195, 0, P3, K1 | 0x1FA, 0x2000, P3, K1 |
| 810000 | 0x151, 0x4000, P2, K1 | 0x1A5, 0x7000, P2, K1 |

HDMI and DSI: AFE = 5 x port_clock (kHz); DCO must lie in 7998000-10000000 kHz; dividers 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 24,
28, 30, 32, 36, 40, 42, 44, 48, 50, 52, 54, 56, 60, 64, 66, 68, 70, 72, 76, 78, 80, 84, 88, 90, 92, 96, 98, 100, 102, 3, 5, 7, 9,
15, 21; choose the one whose DCO is closest to the middle (8999000). Split: 2 -> P2 Q1 K1; multiple of 4 -> P2, Q = d/4, K2; multiple
of 6 -> P3, Q = d/6, K2; multiple of 5 -> P5, Q = d/10, K2; multiple of 14 -> P7, Q = d/14, K2; 3, 5, 7 -> P = d, Q1, K1; 9, 15, 21
-> P = d/3, Q1, K3. DCO register value = (DCO << 15) / reference (kHz); integer = value >> 15, fraction = value & 0x7FFF. With a
38.4 MHz CD clock reference the computation uses 19.2 MHz. On Elkhart Lake B0+ and version 12+ with a 38.4 MHz reference, program
fraction / 2 (rounded) (hardware divides the reference; the readout must double it).

TBT PLL (fixed, the DDI clock select picks the 162/270/540/810 output): version 11: 24 MHz: 0x151/0x4000 P5 K1; 19.2/38.4 MHz:
0x1A5/0x7000 P5 K1. Version 12+: 19.2/38.4 MHz: integer 0x54, fraction 0x3000; 24 MHz: 0x43, 0x4000 (dividers unused).

Enable (combo, TBT and MG/Dekel PLLs alike):

1. Set `PLL_POWER_ENABLE`; wait for `PLL_POWER_STATE` (Linux 1 ms).
2. Write the PLL configuration (CFGCR0/CFGCR1, or the MG/Dekel registers, 12.4.4).
3. If the new clock needs a higher voltage, the CD clock code must already have raised it (12.8).
4. Set `PLL_ENABLE`; wait for `PLL_LOCK` (specification 600 µs, Linux 1 ms).
5. ADL-P A0 DPLL0 only (Wa_16011069516): set `DISABLE_DPT_CLK_GATING` in `TRANS_CMTG_CHICKEN`.

Disable: clear `PLL_ENABLE`, wait for `PLL_LOCK` clear (1 ms); clear `PLL_POWER_ENABLE`, wait for `PLL_POWER_STATE` clear.

Port clock routing (combo PHYs): one register selects the PLL and gates the clock per PHY:

| Platform | Register | Per-PHY select field | Clock-off bit |
|---|---|---|---|
| ICL, JSL/EHL, TGL, ADL-P | `ICL_DPCLKA_CFGCR0` 0x164280 | [2*(phy & 3)+1 : 2*(phy & 3)] = PLL id | PHY A 10, B 11, C 24, D 4, E 5 |
| RKL | 0x164280 | PHY A [1:0], B [3:2], C [5:4], D [28:27] | bit 10 + phy |
| DG1 | 0x164280 (PHY A/B), 0x16C280 (PHY C/D) | [2*(phy % 2)+1 : 2*(phy % 2)] = PLL id % 2 | bit 10 + phy % 2 |
| ADL-S | 0x164280 (PHY A, B, C(=I)), 0x1642BC (D(=J), E(=K)) | [2*(phy % 3)+1 : 2*(phy % 3)] | ICL positions |

Program the select field first, then clear the clock-off bit (separate read-modify-writes, under a lock shared with all ports).
Disable: set the clock-off bit.

Type-C ports on versions 11-13: `DDI_CLK_SEL(port)` (0x46100 + 4*port) [31:28]: 0 none, 8 MG/Dekel PLL, 0xC/0xD/0xE/0xF = TBT
162/270/540/810; then clear the port's TC clock-off bit in `ICL_DPCLKA_CFGCR0` (TC1-TC3: bits 12-14; TC4-TC6: bits 21-23).
Jasper/Elkhart Lake port D (combo PHY A used as DDI-D): `DDI_CLK_SEL` = MG, plus the combo routing above.

Transcoder clock: `TRANS_CLK_SEL(transcoder)` (0x46140 + 4*transcoder, not for EDP/DSI): versions 9-11 [31:29] = port + 1; version
12 [31:28] = port + 1; version 13+ [31:28] = PHY + 1; 0 = none.

#### 12.4.4 MG (version 11) and Dekel (12, 13) Type-C PLLs

Divider search (port_clock in kHz): for div1 in 7, 5, 3, 2 and div2 from 10 down to 1, DCO = div1 x div2 x port_clock x 5; DP needs
DCO exactly 8100000 kHz; HDMI needs 7992000 (8000000 with SSC; Linux never enables SSC) to 10000000. Take the first hit. Then:
A-divratio = (div2 >= 2) ? (DP 10, HDMI 5) : 5; TLINEDRV clock select = (div2 >= 2) ? (MG 2, Dekel 1) : 0; core input select =
DP 0, HDMI 1; HS divider code (div1 = 2, 3, 5, 7 -> 0, 1, 2, 3); DS divider = div2.

Feedback: M1 = 2; M2 integer = DCO / (ref x M1); if above 255, MG retries with M1 = 4 (Dekel fails). M2 remainder = DCO mod (ref x
M1); M2 fraction = remainder x 2^22 / (ref x M1). Reference-dependent constants: 19.2 MHz: IREF N-divider 1, IREF trim 28, pulse width
1; 24 MHz: 1, 25, 2; 38.4 MHz: 2, 28, 1. TDC target count = (2 x 10^9 / (132 x ref_kHz) + 5) / 10 (integer). Feed-forward gain =
(remainder > 0) ? M1 x 10^8 / (DCO_kHz x 3 / 10) : 0. Proportional/integral coefficients: DCO >= 9000000 kHz: 5 / 10, else 4 / 8. SSC
step size and length 0, step count field 4.

Register values (fields in the PHY companion):

| Register | MG (version 11) | Dekel (12-13) |
|---|---|---|
| `REFCLKIN_CTL` | OD_2_MUX = 1 | same |
| `CLKTOP2_CORECLKCTL1` | A_DIVRATIO | same |
| `CLKTOP2_HSCLKCTL` | TLINEDRV, INPUTSEL, HS ratio, DS ratio | same |
| `PLL_DIV0` | FRACNEN_H if remainder > 0, FBDIV_FRAC, FBDIV_INT | INTEG_COEFF, PROP_COEFF, FBPREDIV = M1, FBDIV_INT (+ AFC start-up from VBT) |
| `PLL_DIV1` | IREF_NDIVRATIO, DITHER_DIV_2, NDIVRATIO 1, FBPREDIV = M1 | IREF_TRIM, TDC_TARGET_CNT |
| `PLL_LF` | TDCTARGETCNT, AFCCNTSEL_512, GAINCTRL 1, INT_COEFF, PROP_COEFF | - |
| `PLL_FRAC_LOCK` | TRUELOCK_CRIT_32, EARLYLOCK_CRIT_32, LOCKTHRESH 10, DCODITHEREN, FEEDFWRDGAIN (+ FEEDFWRDCAL_EN if remainder > 0) | - |
| `PLL_SSC` | SSC_TYPE 2, STEPLENGTH, STEPNUM 4, FLLEN, STEPSIZE | IREF_NDIV_RATIO, STEP_LEN, STEP_NUM 4 |
| `PLL_BIAS` | BIAS_GB_SEL 3, INIT_DCOAMP 0x3F, BIAS_BONUS 10, BIASCAL_EN, CTRIM 12, VREF_RDAC 4, IREFTRIM | FRAC_EN_H if fraction, FBDIV_FRAC |
| `PLL_TDC_COLDST_BIAS` | COLDSTART, IREFINT_EN, REFBIAS_START_PULSE_W, TDCOVCCORR_EN, TDCSEL 3 | SSC_STEP_SIZE, FEED_FWD_GAIN |

MG writes: read-modify-write `REFCLKIN_CTL`, `CORECLKCTL1`, `HSCLKCTL` (only the fields above); write `DIV0`, `DIV1`, `LF`,
`FRAC_LOCK`, `SSC`; read-modify-write `BIAS` and `TDC_COLDST_BIAS` with a mask that is all ones, except with a 38.4 MHz reference
where `BIAS` is not touched and only `COLDSTART` of `TDC_COLDST_BIAS` is written. Dekel writes go through the HIP window (6.4) and
all are read-modify-write of the fields listed. MG register base: 0x168000 + 0x1000 * tc (PLL block at +0xA00, CLKTOP2 at +0x8D4/
+0x8D8, REFCLKIN at +0x92C); Dekel offsets inside the window are in the PHY companion.

Port clock from register values: M1 x (M2int + M2frac / 2^22) x ref / (5 x div1 x div2).

Enable registers: ICL/TGL `MG_PLL_ENABLE(tc)` 0x46030 + 4*tc; ADL-P `PORTTC_PLL_ENABLE(tc)` 0x46038 + 8*tc. Same enable
procedure as 12.4.3.

#### 12.4.5 DG2 Synopsys MPLLB

Each PHY has an MPLLB programmed by seven registers (`SNPS_PHY_MPLLB_CP`, `_DIV`, `_DIV2`, `_SSCEN`, `_SSCSTEP`, `_FRACN1`, `_FRACN2`)
with values from the tables in the PllTables companion (DP 100 MHz reference tables, eDP tables, HDMI tables), and for HDMI clocks
without a table entry from the HDMI algorithm in that companion. Output: port_clock = round((ref x (multiplier x 2^16 + quotient) +
round(ref x remainder / denominator)) / (10 x 2^(tx_clk_div + 16))), with ref = 100000 >> (REF_CLK_DIV - 1), multiplier = MULTIPLIER
field / 2 + 16, and the fraction fields used only when FRACN_EN is set.

Enable: write the seven registers; set `PLL_ENABLE` in the enable register (PHY A-D: 0x46010, 0x46014, 0x46018, 0x4601C; TC1:
0x46030); write `MPLLB_DIV` again with `SNPS_PHY_MPLLB_FORCE_EN` set (only after enabling, so the PLL has sampled the dividers); wait for
`PLL_LOCK` (5 ms). Disable: clear `PLL_ENABLE`, clear `FORCE_EN`, wait for `PLL_LOCK` clear (5 ms). DG2 needs no separate clock
routing: each PHY has its own PLL.

The ACM PRM ("Port Clock Programming") gives the same order with the hardware's part and the voltage steps in it. Enable: (1) set
up genlock's reference clock first if genlock is being switched; (2) the hardware puts the lanes in the right P-state; (3) write the
seven MPLLB registers; (4) if the new rate needs a higher voltage level, run the pre-change DVFS step (12.8.5); (5) set
`PLL_ENABLE`; (6-8) the hardware raises a transmitter-settings request to the PHY and waits for its acknowledgement; (9) set
`FORCE_EN`, which keeps the PLL running during lane programming and across a Type-C DP cable disconnect (never before step 5: the
PLL would start before sampling the dividers); (10) poll `PLL_LOCK`, which mirrors the PHY's MPLLB state; (11) post-change DVFS step.
Disable: pre-change DVFS step; clear `PLL_ENABLE`; clear `FORCE_EN`; poll `PLL_LOCK` for the PHY's acknowledgement; post-change DVFS
step. Never change the frequency of an enabled PLL: disable, then enable with the new values. After reset the MPLLB runs at 13.5
GHz until display software programs it. The PLL power request and the DDI IO power request exist on DG2 for compatibility only:
their state bits acknowledge at once.

Reference clocks (ACM PRM, "Link Rates Supported"): ports A-D always use the 100 MHz reference; TC1 uses 100 MHz or, in DP-alt mode,
38.4 MHz. Linux carries only the 100 MHz tables; the 38.4 MHz tables, and the spread-spectrum variant of each 8b/10b rate, are in
[DisplaySkylakeAndLater.Dg2SnpsPhy.md](DisplaySkylakeAndLater.Dg2SnpsPhy.md). eDP rates R216, R243, R324 and R432 exist on ports
A-D only. UHBR10 and UHBR13.5 need SSC.

#### 12.4.6 C10/C20 (versions 14-30) and LT (35) PHY PLLs

The PLL lives in the PHY and is programmed over the message bus; the full sequence is 12.6.5 (C10/C20) and 12.6.6 (LT), the tables are
in the PllTables companion. The DDI clock select in `XELPDP_PORT_CLOCK_CTL` (6.3) replaces `DPCLKA`/`DDI_CLK_SEL`. The TBT PLL is
always running; a port in Thunderbolt mode only selects its output (6.3, TBT clock).

### 12.5 DDI ports

#### 12.5.1 Port and transcoder registers

`DDI_BUF_CTL(port)` (0x64000 + 0x100*port; port index as in the Registers companion: TC1 = 3 ... TC6 = 8 on version 12+): [31] enable, [29]
D2D link enable and [28] D2D link state (version 20+), [27:24] buffer translation select (version 9), [23:20] PHY link rate (ADL-P
Type-C: 162000 = 0, 270000 = 1, 540000 = 2, 810000 = 3, 216000 = 4, 243000 = 5, 324000 = 6, 432000 = 7), [19:18] port data width
(version 14+: 0 = 10 bit for 8b/10b, 2 = 40 bit for 128b/132b), [16] lane reversal, [15:8] lane stagger delay (versions 11-13 Type-C:
ceil(port_clock / (symbol size x 1000)), symbol size 10 or 32), [7] idle (read-only), [6] Type-C PHY ownership (ADL-P, not in
Thunderbolt mode), [4] DDI A uses 4 lanes (version 9-10, strap), [3:1] port width (lanes - 1, i.e. 0, 1, 3), [0] init display detected
(strap). Version 14+ also has `XELPDP_PORT_BUF_CTL1/2/3` (6.3).

`TRANS_DDI_FUNC_CTL(transcoder)` (+0x400 in the transcoder block): [31] enable; port select [30:28] = port (versions 9-11) or
[30:27] = port + 1 (12+); mode [26:24]: 0 HDMI, 1 DVI, 2 DP SST, 3 DP MST, 4 128b/132b (DP SST or MST on UHBR); bpc [22:20]: 0 = 8,
1 = 10, 2 = 6, 3 = 12; [19:18] port sync master select and [15] port sync enable (versions 9-10); [17] VSYNC active high, [16] HSYNC
active high; EDP input [14:12] (transcoder EDP only: pipe A "always on" 0, pipe A/B/C "on/off" 4/5/6); MST transport select [11:10] =
master transcoder (version 12+, MST and 128b/132b); [9] HDCP signalling; [8] VC payload allocate; HDMI scrambling bits [7], [6], [0]
and [4] high TMDS character rate; [3:1] port width (DP, and HDMI on version 14+). `TRANS_DDI_FUNC_CTL2` (+0x404, version 11+): [4]
port sync enable, [2:0] master select (0 = EDP, else transcoder + 1). Version 12+ moved `DP_TP_CTL`/`DP_TP_STATUS` per transcoder
(`TGL_DP_TP_CTL`/`STATUS` at +0x540 / +0x544 in the transcoder block, i.e. 0x60540 for transcoder A; MST uses the master
transcoder's copy); before that they are per port (0x64040 / 0x64044 + 0x100*port).
`DP_TP_CTL`: [31] enable, [30] FEC enable, [27] mode (0 SST, 1 MST/128b132b), [25] force ACT, [20:19] TPS4 variant, [18] enhanced
framing, [10:8] training pattern (0 TPS1, 1 TPS2, 4 TPS3, 5 TPS4, 2 idle, 3 normal), [7] scrambling disable. `DP_TP_STATUS`: idle
done (5 idle patterns sent), ACT sent, FEC status bits (companion). `TRANS_DP2_CTL` (+0xA0, DG2 and version 14+): [31] 128b/132b
channel coding. `TRANS_DP2_VFREQHIGH/LOW`: pixel clock in Hz split in two 24-bit halves (write before enabling 128b/132b SST).
`TRANS_MSA_MISC` (+0x410): MSA MISC0/1 bytes: sync clock bit, bpc code (6/8/10/12 bpc), colour format (CEA range for limited RGB,
YCbCr 4:4:4 BT.709), "use VSC SDP for colorimetry" bit.

#### 12.5.2 DP enable sequence

Linux follows the Bspec "enable and train DisplayPort" order; per version (steps after the PLL is enabled):

Versions 9-11:

1. Compute the `DDI_BUF_CTL` value (width, reversal, DDI-A 4 lanes) but do not enable yet. Panel power on (eDP, 12.16.4).
2. Route the PLL to the port (12.4); take the port's DDI IO power well (15.1); Type-C: program MG/Dekel DP mode (below).
3. Version 9: load `DDI_BUF_TRANS` entries (12.4.1); program signal levels (12.5.3) for the first training level; combo PHY: power up
   the used lanes (`PORT_CL_DW10` power-down mask, 12.6.1).
4. Sink: set D0 power state, configure protocol converters, enable DSC decompression, set FEC_READY in the sink if FEC will be used.
5. Link training (12.5.4); afterwards set `DP_TP_CTL` to normal (unless transcoders are port-synced, then after all are enabled).
6. Enable FEC (`DP_TP_CTL.FEC_ENABLE`) if used; SST: set `TRANS_CLK_SEL`, write the DSC PPS.

Versions 12-13 (TGL/ADL): panel power on; route the PLL; DDI IO power; Type-C DP mode; `TRANS_CLK_SEL`; configure
`TRANS_DDI_FUNC_CTL` without the enable bit (and `TRANS_DP2_CTL`); signal levels; combo lane power-up; eDP MSO configuration
(`ICL_PIPE_DSS_CTL1` splitter enable, 2 or 4 segments, overlap pixels: pipe A only, on ADL-P pipes A/B, any pipe above version 20);
sink setup as above; link training; normal pattern; FEC; 128b/132b SST: write the payload table in the sink (VC 1, slot 0, TU slots);
write PPS.

Versions 14+: `PORT_BUF_CTL1.IO_SELECT_TBT` set in Thunderbolt mode (cleared otherwise); route the clock (6.3 PLL enable already
selected it); `TRANS_CLK_SEL`; configure `TRANS_DDI_FUNC_CTL`/`TRANS_DP2_CTL`; MSO; sink setup; link training, where the
"prepare link retrain" step does: write `DP_TP_CTL` = enable | TPS1 | mode (MST bit for MST or 128b/132b, else SST with enhanced
framing if the sink supports it); enable the D2D link (`PORT_BUF_CTL1` [29] on 14, `DDI_BUF_CTL` [29] on 20+; wait for the state bit,
100 µs); signal levels (12.6.5); `PORT_BUF_CTL1` width ([3:1]), data width (10 or 40 bit) and lane reversal; enable `DDI_BUF_CTL`
(and wait for the idle bit to clear, 10 ms); AUX-less ALPM configuration (12.11). Then normal pattern, FEC with retry (version 30+:
wait for the FEC status; on failure toggle FEC enable up to 3 times), SDP line configuration, 128b/132b payload, PPS. `DP_MSA_MISC` is
written for SST after the port is up.

Versions 9-13 "prepare link retrain": write `DP_TP_CTL` as above; ADL-P Type-C in DP-alt or legacy mode (not TBT): clear
`DKL_PCS_DW5_CORE_SOFTRESET` in lanes 0 and 1 (workaround for a TBT to DP-alt switch); enable `DDI_BUF_CTL`; wait for the buffer to
leave idle (version 10+: poll the idle bit clear, 10 ms; version 9: fixed 518 µs).

Then the transcoder (12.1.3): 128b/132b SST: `TRANS_DP2_VFREQHIGH/LOW`; enable `TRANS_DDI_FUNC_CTL`; VRR enable (12.12); 128b/132b
SST: clear "ACT sent", set `VC_PAYLOAD_ALLOC`, wait for ACT sent (1 ms), wait for the sink's ACT handled; `TRANSCONF` enable; wait FEC
status; then backlight and infoframes/SDPs, HDCP.

Disable (DP): stop infoframes; sink to D3; version 12+ with MST or 128b/132b: clear port select and mode in `TRANS_DDI_FUNC_CTL`;
versions below 12 SST: clear `TRANS_CLK_SEL`; then buffer disable: clear `DDI_BUF_CTL` enable (version 14+: wait idle 10 ms), disable
D2D (wait state clear 100 µs), clear `DP_TP_CTL` enable, clear FEC enable, version below 14: wait idle (Broxton: fixed 16 µs); wait
FEC status off; clear sink FEC_READY; clear `TRANS_DP2_CTL`; version 12+: clear `TRANS_CLK_SEL`; panel power off; release DDI IO power;
gate the port clock; version 14+: clear `IO_SELECT_TBT`. The transcoder side before it (12.1.3): disable transcoder; 128b/132b: clear
the payload in the sink, clear ACT sent, clear `VC_PAYLOAD_ALLOC`, wait ACT sent; VRR off; `TRANS_DDI_FUNC_CTL2` = 0 and clear
`TRANS_DDI_FUNC_CTL` enable (and port/mode on versions below 12, or 12+ except an MST master); DSC off; scaler off.

Type-C DP mode on versions 11-13 (not Thunderbolt): set `DP_MODE` of PHY lanes 0 and 1 (MG: `MG_DP_MODE(ln, tc)`; Dekel: `DKL_DP_MODE`
through the window) from the pin assignment (12.7) and the lane count: legacy (no pin assignment) x1 -> lane 1 X1 mode, else both X2;
assignment A: x4 -> both X2; B: x2 -> both X2; C, E, D, F: x1 -> both X1, else both X2; all other cases leave both bits clear.
Versions 12-13 (Wa_14018221282): read the two values back and rewrite any that did not stick.

#### 12.5.3 Signal levels (voltage swing and pre-emphasis)

The level index per lane is the DP (swing, pre-emphasis) pair mapped to 0-9 (BufferTranslations companion), the TX FFE preset for
UHBR, or the HDMI level (VBT, else the table's default). Per PHY:

- Version 9 (not BXT): only `DDI_BUF_CTL.TRANS_SELECT` = level and the I-boost (12.4.1). HDMI uses entry 9 loaded at enable.
- Broxton/Gemini Lake: `BXT_PORT_PCS_DW10` group: clear both TX swing-calc-init bits; per lane: `TX_DW2` margin [23:16] and unique
  transition scale [15:8]; `TX_DW3` `SCALE_DCOMP_METHOD` [26] when the entry's enable is set; `TX_DW4` de-emphasis [31:24]; then set
  both swing-calc-init bits again (group write of the lane-0/1 value).
- Combo PHY (11-13): (1) `PORT_PCS_DW1` group: `COMMON_KEEPER_EN` for DP/eDP, clear for HDMI. (2) Per lane `PORT_TX_DW4.LOADGEN_SELECT`:
  port_clock > 600000: 0 on all lanes; 4 lanes: lanes 1-3 set; 1-2 lanes: lanes 1 and 2 set. (3) `PORT_CL_DW5.SUS_CLOCK_CONFIG` = 3.
  (4) Clear `PORT_TX_DW5.TX_TRAINING_EN` (group). (5) eDP: set or clear `EDP4K2K_MODE_OVRD_EN | _OPTIMIZED` in `PORT_CL_DW10` for the HOBL
  table; `PORT_TX_DW5` group: scaling mode 2, RTERM select 6, TAP3 disable, clear TAP2 disable, cursor program and coefficient polarity;
  per lane `TX_DW2` swing select (upper bit [15] = bit 3 of the value, lower [13:11]) and RCOMP scalar 0x98; per lane `TX_DW4` post
  cursor 1/2 and cursor coefficient (per-lane writes, a group write would clobber the load generator bits); per lane `TX_DW7` N scalar.
  (6) Set `TX_TRAINING_EN` (group) to apply.
- MG (11): skipped in Thunderbolt mode. For TX1 and TX2 of both PHY lanes: clear `CRI_USE_FS32` in `TX_LINK_PARAMS`; `TX_SWINGCTRL`
  de-emphasis override [17:12]; `TX_DRVCTRL` overrides [11:6] and [5:0] plus override enable; `MG_CLKHUB` low-rate enable when
  port_clock < 300000; `TX_DCC` clock divider override = 1 with enable when port_clock > 500000 (else cleared); finally set
  `CRI_CALCINIT` in `TX_PISO_READLOAD`. Lane `ln` of the PHY carries DDI lanes 2*ln (TX1) and 2*ln+1 (TX2).
- Dekel (12-13): skipped in Thunderbolt mode. Per PHY lane: ADL-P (Wa_16011342517: HDMI at 594000 or DP at 162000) set
  `LOADGEN_SHARING_PMD_DISABLE` in `DKL_TX_DPCNTL2`, else clear it; `DKL_TX_PMD_LANE_SUS` = 0; `DKL_TX_DPCNTL0` (TX1) and `DPCNTL1`
  (TX2): pre-shoot [17:13], de-emphasis [12:8], swing [2:0]; clear `DKL_TX_DP20BITMODE`; ADL-P: load-generator selects in `DPCNTL2`:
  HDMI lane 0 TX1 = 0, TX2 = 2, lane 1 both 3; DP all 0.
- DG2 Synopsys: per lane `SNPS_PHY_TX_EQ(ln, phy)` = main (vswing), pre-cursor and post-cursor fields.
- C10/C20 and LT: 12.6.5 and 12.6.6.

#### 12.5.4 DP link training (source side)

The DPCD side follows the DisplayPort standard (clock recovery with TPS1, channel equalisation with TPS2/3/4, LTTPR per-hop training
in non-transparent mode, 128b/132b channel equalisation and CDS for UHBR). The source hardware steps are:

- Select the pattern in `DP_TP_CTL` [10:8] (TPS4 also needs scrambling; TPS1-3 run with scrambling disabled by the hardware) and the
  requested swing/pre-emphasis or FFE preset per lane (12.5.3).
- After 8b/10b training (all hops), switch to the idle pattern ([10:8] = 2) and wait for `DP_TP_STATUS` idle-done (5 idle patterns
  sent, 2 ms; port A below version 12 skips the wait), optionally run the post-training adjust-request phase, then switch to
  "normal" ([10:8] = 3) once the stream is ready.
- On failure, Linux reduces the link rate, then the lane count, and retries (fallback is policy, not hardware).

#### 12.5.5 DP MST

One port carries several streams, each with its own pipe and transcoder. The first stream's transcoder is the MST master (its
`DP_TP_CTL` is used); every stream's `TRANS_DDI_FUNC_CTL` selects mode MST (or 128b/132b), the port, and the master transcoder in the
transport-select field. Per stream: allocate the VC payload in the sink's payload table (DPCD), program the transcoder's M/N with TU
= time slots, set `VC_PAYLOAD_ALLOC`, and trigger and wait for ACT (`DP_TP_STATUS` ACT sent, 1 ms) after each payload change. The
port (`DDI_BUF_CTL`, `DP_TP_CTL`) is enabled with the first stream and disabled with the last. `TRANS_CLK_SEL` is set for every
stream transcoder on versions below 12; on 12+ the master's clock select is programmed by the port enable and the other streams set
their own. On version 13+ each additional stream also gets its `TRANS_DDI_FUNC_CTL` configured (without enable) before the stream's
transcoder is enabled. Per-stream enable order: (UHBR) `TRANS_DP2_VFREQHIGH/LOW`; ADL-P D0+ workarounds in
`CHICKEN_MISC_3` (0x42088): with FEC or UHBR set `DP_MST_FEC_BS_JITTER_WA` (bit 0 + transcoder) (Wa_14013163432); on E0+
(Wa_14014143976) also set `DP_MST_SHORT_HBLANK_WA` (bit 5 + transcoder) for UHBR or clear it for FEC, and set
`DP_MST_DPT_DPTP_ALIGN_WA` (bit 9 + transcoder) with FEC or UHBR;
`TRANS_DDI_FUNC_CTL` enable; VRR; clear ACT sent; set `VC_PAYLOAD_ALLOC`; wait ACT sent (1 ms) and the sink's ACT status; first
stream: wait for FEC status; finish the payload in the sink; version 12+: `CHICKEN_TRANS.FECSTALL_DIS_DPTSTREAM_DPTTG` = FEC enabled;
enable `TRANSCONF`. Disable per stream reverses it (clear `VC_PAYLOAD_ALLOC`, ACT). MST is not offered on eDP, on port A below
version 12 or on port E below version 11. The slot count is computed from the stream bandwidth with the PBN formula of the
DisplayPort standard (64 slots per MTP, slot 0 reserved for 8b/10b). With 128b/132b and DSC below version 20 the DSC-to-DP
interface is 72 bits wide, which caps the compressed bpp (Linux computes the limit from the pixel clock and the link rate).

#### 12.5.6 HDMI

HDMI on a DDI: `TRANS_DDI_FUNC_CTL` mode HDMI (sink is HDMI) or DVI, scrambling and the high TMDS character-rate bit when the TMDS
clock exceeds 340 MHz (also written to the sink's SCDC); version 14+: port width = lane count (3 for TMDS, 4 for FRL); the PLL runs at
the TMDS character rate (or the FRL rate on version 14+ C20 ports); infoframes through the DIP registers (12.16.6).

Enable: (pre-enable) route the clock, take DDI IO power, Type-C DP mode (12.5.2 rules use the HDMI lane count), `TRANS_CLK_SEL`,
infoframes; (enable, after the transcoder) program the sink scrambling; version 9: load buffer entry 9; version 14+: D2D link on;
signal levels; Skylake-class Display WA #1143 (not BXT): set the "training override enable" and "override value" bits for the port in
the `CHICKEN_TRANS` register that belongs to the port (port A -> EDP, B -> A, C -> B, D -> C, E -> A; port E uses the separate
`DDIE_` bits), wait 1 µs, clear them; combo lane power-up; then `DDI_BUF_CTL` = enable | reversal | DDI-A 4 lanes | (version 14+:
`PORT_BUF_CTL1` width/reversal and `DDI_BUF_CTL` port width; version 20+: D2D enable) | (ADL-P Type-C: PHY ownership); wait for
the buffer to leave idle; poll the sink's scrambling status. Disable mirrors DP without the sink steps. A quirk adds 100 ms after
clearing `TRANS_DDI_FUNC_CTL` for some HDMI sinks.

Minimum voltage level needed by a DDI (input to the CD clock voltage, 12.8): port_clock > 594000 -> level 1 (version 11 and 14+), 2
(versions 12-13), 3 (Jasper/Elkhart Lake); else 0.

#### 12.5.7 LSPCON (DP-to-HDMI 2.0 protocol converter)

Some Gen9 boards put an LSPCON chip (MegaChips "MCA", or Parade PS175) between a DDI and an HDMI connector. The VBT child device
`lspcon` flag (8.6, BDB 192+) says so; such a port is driven as DisplayPort (the DDI runs in DP mode and link-trains with the chip),
and the chip produces HDMI 2.0, including YCbCr 4:2:0 from a 4:4:4 pipe. Talking to it:

- Dual-mode registers over I2C-over-AUX at I2C address 0x40: offset 0x00-0x0F the 16-byte HDMI ID string "DP-HDMI ADAPTOR" followed
  by byte 0x04; offset 0x10 adaptor ID. An LSPCON has the HDMI ID and adaptor ID 0xA8 (type-2 class 0xA0 with the "has DPCD" bit
  0x08); 0xA0 alone is a plain type-2 adaptor; 0x00 or 0xFF a type-1 adaptor. Offset 0x40 is the LSPCON mode change (write 1 for PCON
  mode, 0 for LS mode), offset 0x41 the current mode (bit 0: 1 = PCON, 0 = LS, "level shifter", where it passes TMDS through).
- Probe (driver load, and on resume if the port was not yet active): read DPCD 0x000 (DPCD revision); if it answers, the chip is
  expected in PCON mode, else in LS mode. Read the dual-mode ID up to 6 times (0.5-1 ms apart) until it reports an LSPCON. Wait for
  the expected mode (poll the current-mode register every 5 ms, up to the settle time: 800 ms for Parade, 400 ms otherwise), then, if
  the chip is not in PCON mode, switch it: write the mode-change register and re-read the current mode every 10 ms until it matches
  or the settle time has passed. Read the DPCD capabilities and the branch device descriptor; the vendor follows from the
  branch OUI: 0x0060AD = MCA, 0x001CF8 = Parade; any other OUI is rejected. Only PCON mode is used, so both HDMI 1.4 and 2.0 sinks
  work.
- Resume: if the DPCD answers, wait up to 1 s (checking every 10-15 ms) for the port's hot-plug live state before waiting for PCON
  mode; if the chip comes back in LS mode, switch it to PCON again.
- HDR capability: one DPCD byte, bit 0 (MCA: DPCD 0x70003; Parade: DPCD 0x511). With HDR the gamut-metadata / HDR packet goes out
  through the transcoder's own DIP registers (12.16.6, the GMP enable bit of `VIDEO_DIP_CTL`).
- AVI infoframe (the DIP AVI slot is not used; the chip builds the HDMI packet):
  - MCA: write the packed infoframe byte by byte from DPCD 0x5C0 (each write retried up to 5 times, 50 ms apart), then
    read-modify-write DPCD 0x5DF: clear bit 1 ("handled"), set bit 0 ("kick off"). The firmware sets bit 1 once it has taken the
    frame.
  - Parade: build a 32-byte buffer: a non-zero token byte, the 3 header bytes, then the payload (at most 31 bytes after the token).
    Send it as four 8-byte blocks: for each block, wait until DPCD 0x51E bit 7 is clear (up to 5 reads, 200-300 µs apart), write the
    8 bytes at DPCD 0x516, then write DPCD 0x51E = 0x80 | block number (0-3).
  - Contents: colour space YCbCr 4:2:0 when the pipe outputs 4:4:4 (the chip down-samples), else RGB; colorimetry from the connector
    state; for RGB the quantisation range (limited or full), for YCbCr the default RGB range and limited YCC range; content type.
  - Read-back (state readout): the AVI frame counts as enabled when the kick-off bit (MCA 0x5DF bit 0, Parade 0x51E bit 7) reads set.

### 12.6 PHYs

Field positions of every register named here are in the PhyRegisters companion.

#### 12.6.1 Combo PHY (versions 11-13)

Combo PHY register bases: A 0x162000, B 0x6C000, C 0x160000 (Elkhart/Jasper Lake), D 0x161000 (Rocket Lake), E 0x16B000 (ADL-S).
`ICL_PORT_CL_DWn` = base + 4*n, `ICL_PORT_COMP_DWn` = base + 0x100 + 4*n; the PCS and TX register groups sit at base + 0x600 / 0x680
(group copy, write-only broadcast), with per-lane and AUX copies (offsets in the companion). `ICL_PHY_MISC(phy)` is 0x64C00 + 4*phy
(only A and B exist).

Which PHYs have `PHY_MISC`: ADL-S only PHY A; Jasper/Elkhart Lake, Rocket Lake and DG1 PHYs A and B; others all combo PHYs.

The PHY counts as initialised when (if it has `PHY_MISC`) `PHY_MISC.DE_IO_COMP_PWR_DOWN` (bit 23) is clear and `COMP_DW0.COMP_INIT`
(bit 31) is set. A driver that finds it initialised should still verify the state below; if any check fails, re-run the
initialisation.

Initialisation of PHY `p` (done at display core init, 7.1, and on resume from DC9):

1. If it has `PHY_MISC`: on Jasper/Elkhart Lake PHY A, set `PHY_MISC_MUX_DDID` (bit 28) when the VBT routes an external display
   through DDI-D (a child device on port D, nothing on port A, no DSI), else clear it; clear `DE_IO_COMP_PWR_DOWN`.
2. Version 12+: in the TX group `PORT_TX_DW8` set `ODCC_CLK_SEL` (bit 31) and `ODCC_CLK_DIV_SEL` [30:29] = 1 (divide by 2); in the
   PCS group `PORT_PCS_DW1` set `DCC_MODE_SELECT` [21:20] = 0 (run once).
3. Process monitor reference values. Read `COMP_DW3`: voltage `VOLTAGE_INFO` [25:24] (0 = 0.85 V, 1 = 0.95 V, 2 = 1.05 V) and process
   `PROCESS_INFO` [28:26] (0 = dot-0, 1 = dot-1, 2 = dot-4). Program from this table (`COMP_DW1` with read-modify-write of mask
   0x00FF00FF only; `COMP_DW9` and `COMP_DW10` whole):

   | Voltage, process | `COMP_DW1` bits in 0x00FF00FF | `COMP_DW9` | `COMP_DW10` |
   |---|---|---|---|
   | 0.85 V, dot-0 | 0x00000000 | 0x62AB67BB | 0x51914F96 |
   | 0.95 V, dot-0 | 0x00000000 | 0x86E172C7 | 0x77CA5EAB |
   | 0.95 V, dot-1 | 0x00000000 | 0x93F87FE1 | 0x8AE871C5 |
   | 1.05 V, dot-0 | 0x00000000 | 0x98FA82DD | 0x89E46DC1 |
   | 1.05 V, dot-1 | 0x00440000 | 0x9A00AB25 | 0x8AE38FF1 |

   The ICL PRM and the TGL PRM ("Combo PHY Initialization Sequence", "Procmon Reference Values") give exactly these five rows, with
   the same values, and mark 0.85 V dot-1 "N/A": that combination does not occur on those parts, and neither PRM lists dot-4 (the
   `PROCESS_INFO` encoding 2) at all. The reference driver falls back to the 0.85 V dot-0 row for any combination without a row. No
   public table exists for the combo PHYs of Rocket Lake, DG1, Alder Lake or Jasper/Elkhart Lake (where other process corners may be
   reported); see 19 for the check to make on such a part.
4. Master PHYs (PHY A always; ADL-S also PHY D; DG1 and Rocket Lake also PHY C): set `COMP_DW8.IREFGEN` (bit 24). The master supplies
   the reference current for its slaves, so it must be initialised first and uninitialised last.
5. Set `COMP_DW0.COMP_INIT`.
6. Set `CL_DW5.CL_POWER_DOWN_ENABLE` (bit 4).

Uninitialisation (before DC9 / driver unload): (Jasper/Elkhart Lake PHY A: clear `MUX_DDID`), set `DE_IO_COMP_PWR_DOWN` if the PHY
has `PHY_MISC`, clear `COMP_INIT`.

Lane power-down: before enabling a port, write `PORT_CL_DW10.PWR_DOWN_LN` [7:4] with the lanes to power down:

| Use | 1 lane | 2 lanes | 3 lanes | 4 lanes |
|---|---|---|---|---|
| DDI, normal | 0xE | 0xC | - | 0x0 |
| DDI, lane reversal | 0x7 | 0x3 | - | 0x0 |
| DSI (no reversal) | 0xB | 0xA | 0x8 | 0x0 |

`PORT_CL_DW10` also has the eDP 4K2K mode override bits used with the HOBL buffer table (12.5.3). Signal levels: 12.5.3. AUX on a
combo PHY needs the AUX power well (15.1); on Ice Lake the AUX well enable also sets `ICL_PORT_CL_DW12.ICL_LANE_ENABLE_AUX` (bit 0)
of the PHY and, for a non-eDP AUX A/B (Display WA #1178), `O_FUNC_OVRD_EN | O_LDO_BYPASS_CRI` in the AUX copy of `PORT_TX_DW6`.

#### 12.6.2 Broxton / Gemini Lake DPIO PHYs

Broxton has two PHYs: PHY0 (dual channel: channel 0 = port B, channel 1 = port C; it takes its resistor compensation (RCOMP)
from PHY1) and PHY1 (single channel, port A). Gemini Lake has three single-channel PHYs: PHY0 = port B, PHY1 = port A, PHY2 = port C;
PHY0 and PHY2 take RCOMP from PHY1. Power-on bits in `BXT_P_CR_GT_DISP_PWRON` (0x138090): Broxton PHY0 bit 0, PHY1 bit 1; Gemini Lake
PHY0 bit 0, PHY1 bit 3, PHY2 bit 1. Gemini Lake needs a 20 µs delay before
releasing the common reset; Broxton none.

A PHY is enabled when its power-on bit is set, `PORT_CL1CM_DW0` has `PHY_POWER_GOOD` (bit 16) set and `PHY_RESERVED` (bit 7) clear,
and `BXT_PHY_CTL_FAMILY(phy).COMMON_RESET_DIS` (bit 31) is set. If enabled, verify the GRC and power-down settings below and
reinitialise on mismatch.

Initialisation (powering a PHY that is an RCOMP source for another first, enabling the source temporarily if it is off):

1. Set the power-on bit; wait up to 1 ms for `CL1CM_DW0.PHY_POWER_GOOD`.
2. `CL1CM_DW9.IREF0RC_OFFSET` [15:8] = 0xE4; `CL1CM_DW10.IREF1RC_OFFSET` [15:8] = 0xE4.
3. Set `CL1CM_DW28`: `OCL1_POWER_DOWN_EN`, `OLDO_DYN_PWR_DOWN_EN` and `SUS_CLK_CONFIG` = 3. Dual-channel PHY: also set
   `CL2CM_DW6.OLDO_DYN_PWR_DOWN_EN`.
4. If the PHY has an RCOMP source: wait up to 10 ms for `REF_DW3.GRC_DONE` on the source PHY; read `GRC_CODE` [31:24] of the
   source's `REF_DW6`; write that code into this PHY's `REF_DW6` fast [23:16], slow [15:8] and nominal [7:0] fields; set
   `REF_DW8.GRC_DIS | GRC_RDY_OVRD`.
5. Gemini Lake: wait 20 µs. Set `COMMON_RESET_DIS` in `BXT_PHY_CTL_FAMILY(phy)`.

Uninitialisation: clear `COMMON_RESET_DIS`, clear the power-on bit. The per-port PLL is 12.4.2.

Per-port lane control: before the PLL is enabled, set `TX_DW14_LN.LATENCY_OPTIM` (bit 30) on the lanes of the lane-count mask
(1 lane: none; 2 lanes: lanes 0 and 2; 4 lanes: lanes 0, 2 and 3) and clear it on the others. The lane stagger is part of the PLL
enable (12.4.2). Lane status bits are in `BXT_PHY_CTL(port)` (`LANE_ENABLED` bit 8, lane and common-lane power-down acknowledge
bits 9 and 10).

#### 12.6.3 MG (version 11) and Dekel (versions 12-13) Type-C PHYs

These PHYs have no global initialisation step in the display driver: the Type-C subsystem (TCSS) firmware brings them up, and the
display takes ownership per connection (12.7). The display programs:

- the PLL (12.4.4),
- the lane-mode registers for DP (`MG_DP_MODE` on Ice Lake, `DKL_DP_MODE` on Tiger Lake class) from the pin assignment (12.5.2),
- signal levels (12.5.3),
- the FIA lane count (`PORT_TX_DFLEXDPMLE1`, 12.7) before the port is enabled.

Dekel registers are reached through the HIP index window (6.4). Each Type-C port's PHY has two "PHY lanes" (TX1/TX2 each), so DDI
lanes 0-1 are PHY lane 0 and DDI lanes 2-3 PHY lane 1. In Thunderbolt mode the PHY belongs to the Thunderbolt controller and the
display programs none of the above (it only selects the TBT PLL clock).

#### 12.6.4 Synopsys PHY (DG2)

Ports A-D have Synopsys PHYs A-D; the Type-C-capable port TC1 has PHY E (the reference driver also names this PHY "F" in places;
see 19). After the display core init (7.1 step 11), wait up to 25 ms for `DG2_PHY_MISC(phy)` DP TX acknowledge bits (`DP_TX_ACK_MASK`)
to clear for every PHY that is present: this is the end of the PHY's own calibration. A PHY that fails to calibrate must not be used.

Per port: the MPLLB (12.4.5), signal levels through `SNPS_PHY_TX_EQ` (12.5.3), and for PSR the lane power state in
`SNPS_PHY_TX_REQ(lane, phy).LN_DIS_PWR_STATE_PSR` (2 when PSR may power down the lanes, 3 otherwise). Signal-level tables differ for
eDP, DP and HDMI (BufferTranslations companion).

PHY rules from the ACM PRM ("Synopsys PHY", "Sequences for DisplayPort", "Initialize Sequence"):

- The calibration poll of the display initialisation is the last step of display init (after CD clock, the first DBUF slice and
  MBUS); it may be skipped for PHYs that will not be used; time-out 25 ms.
- The PHY drives DP and, as low-voltage AC-coupled signalling, HDMI; the MPLLB is used for both. P0 is the mission-mode power state
  and P3 the lowest. All TX lanes must be disabled for a PHY mode change, and they pass through P3 at every mode transition. Voltage
  swing and pre-emphasis may only be changed in P0. Changing the lane count changes which lane is the de-skew primary, so the lanes'
  reset must be asserted when the lane count changes. The PHY ignores the display engine's reset on TX lanes display does not own.
- DP enable, step "enable port PLL": for 128b/132b (DP 2.0 UHBR) set `dp2_mode` (PHY shim forwarded-clock mux in DP 2.0 mode) and
  `dp_shim_div32_clk_sel` (div32 clock) in `SNPS_PHY_MPLLB_DIV`; for every other mode clear both (the Linux UHBR13.5 state sets only
  `dp2_mode`, see the companion). Then the DDI IO power request (20 µs time-out), transcoder clock select, `TRANS_DP2_CTL` for 128b/132b,
  `TRANS_DDI_FUNC_CTL`, `DP_TP_CTL` with training pattern 1, then voltage swing (`SNPS_PHY_TX_EQ` per lane) and training as in 12.5.2.
- TX equalisation tables, including the UHBR presets P0-P15 with the compliance-test variants Linux does not carry, are in
  [DisplaySkylakeAndLater.Dg2SnpsPhy.md](DisplaySkylakeAndLater.Dg2SnpsPhy.md); the 8b/10b and UHBR V1 values there are identical to
  the Linux `dg2_snps_trans` and `dg2_snps_trans_uhbr` tables.

`SNPS_PHY_REF_CONTROL` (`REF_RANGE` [31:27]) belongs to the firmware: both the PRM and Linux only read it back. The fields of
`SNPS_PHY_MPLLB_STATUS`, `SNPS_PHY_AUX_CNFG`, `SNPS_PHY_I2C_CNFG`, `SNPS_PHY_TX_COMMON` and `SNPS_PHY_TYPEC_STATUS` (listed by the
ACM PRM, used in none of its display sequences, and not defined in the Linux headers) are in the DG2 register volume only, which
was not obtained; a driver does not need them (19).

#### 12.6.5 C10 and C20 PHYs (versions 14 to 30)

On Meteor Lake, Lunar Lake, Battlemage and version 30, ports A and B use C10 PHYs (8b/10b only, up to HBR3 and HDMI 2.0) and the
Type-C ports use C20 PHYs (adds UHBR and HDMI FRL). Battlemage and some version 30 parts have C20 on port A (6.3 and 1.4 list the
per-platform PHY types). All PHY registers are reached through the message bus (6.3).

Owned lanes: in DP-alt mode with pin assignment D only PHY lane 0 belongs to the display (lane 1 carries USB), so all writes go to
lane 0 only; otherwise both lanes.

C10 register access: PHY address 0xC70 (`PHY_C10_VDR_CONTROL1`) bit 2 `MSGBUS_ACCESS` must be set (on the owned lanes) before
writing configuration, and the update is committed by setting `UPDATE_CFG` (bit 0), plus `MASTER_LANE` (bit 1) when committing the
PLL on lane 0.

C20 SRAM access: the context SRAM is 16-bit and indirect. Write: write the address high byte to 0xC03 and low byte to 0xC02
(uncommitted), the data high byte to 0xC05 (uncommitted) and the low byte to 0xC04 (committed). Read: address to 0xC07 / 0xC06 (the
low byte committed), then read 0xC09 (high) and 0xC08 (low).

Lane control registers in `XELPDP_PORT_BUF_CTL2/3` (MMIO, per port): pipe reset per PHY lane (bits 31/30), PHY current status
(29/28), power-down update (25/24), new power-down state per lane, the "ready" power state value [7:4] in `BUF_CTL2` and the "active"
power state [3:0] plus the PLL lane-stagger delay [15:8] in `BUF_CTL3`. Power state values: 0 = P0 active, 2 = P2 ready (also used as
the reset state), 9 = P2-PG disabled, 0xC = P4-PG disabled (and 4 = P4 disabled on version 35).

Power-down change for a lane mask: write the new state field of those lanes in `BUF_CTL2`; wait until no message-bus transaction is
pending on those lanes (1 ms each, bus reset on timeout); set the power-down update bits of those lanes; wait for them to clear
(2 ms).

PLL enable (all steps with DC states blocked and PSR paused, 6.3):

1. `XELPDP_PORT_BUF_CTL1.PORT_REVERSAL` (bit 16) = lane reversal (never in DP-alt mode: the Type-C mux handles cable flip).
   `XELPDP_PORT_CLOCK_CTL`: `LANE1_PHY_CLOCK_SELECT` if reversed; `FORWARD_CLOCK_UNGATE`; DDI clock select = MAXPCLK (8), or DIV18CLK
   (9) for HDMI FRL; SSC enable for PLL A (UHBR10 and UHBR20 use MPLLA) or PLL B (all other rates) when SSC is wanted (DP only, when
   the VBT allows SSC and the sink supports 0.5% downspread).
2. Lane reset: wait up to 100 µs for `BUF_CTL1.SOC_PHY_READY` (bit 24); set pipe reset for the owned lanes; wait 10 µs for their
   current-status bits to set; request the reference clock on the maxPCLK lane (lane 1 if reversed, else 0) in `PORT_CLOCK_CTL`
   (`PCLK_REFCLK_REQUEST`, bit 29 - 4*lane) and wait 10 µs for its acknowledge (bit 28 - 4*lane, and the other lane's clear); change
   both lanes to the reset power state (2); program `BUF_CTL2` ready state = 2 and `BUF_CTL3` active state = 0 with stagger delay 0;
   clear the pipe reset bits; wait up to 15 ms for the current-status bits to clear.
3. Change both lanes to P2 ready.
4. (Timer programming was done when the transaction began.)
5. Program the PLL:
   - C10: set `MSGBUS_ACCESS` on both lanes; write `pll[0..19]` to 0xC00-0xC13 on lane 0 (bytes 0, 4, 8, 12 and 16 committed, the
     others uncommitted); `cmn` to 0xC20 and `tx` to 0xC30 (committed); clear the custom-width field [1:0] of 0xD02 on both lanes
     (8b/10b); commit with `UPDATE_CFG | MASTER_LANE` on lane 0. Without SSC, `pll[4..8]` are written as 0.
   - C20: read the context toggle (bit 0 of 0xD00) on lane 0. If the port is in legacy (non-Type-C-mode) operation, clear the four
     `RAWLANEAONX_DIG_TX_MPLLB_CAL_DONE_BANK` SRAM words (0x303D-0x3040) and wait 4 ms (protocol switch between HDMI and DP). Write
     the configuration into the context not in use (context A if the toggle is set, else B): TX words (3), common words (4), then the
     MPLLB words (11) if `tx[0]` bit 7 (`USE_MPLLB`) is set, else the MPLLA words (10). SRAM addresses (word i is at base - i):

     | Context word base | A, version 14/20/30 | B, version 14/20/30 | A, Battlemage | B, Battlemage |
     |---|---|---|---|---|
     | TX | 0xCF2E | 0xCF2A | 0xCF5E | 0xCF5A |
     | Common | 0xCDAA | 0xCDA5 | 0xCE8E | 0xCE89 |
     | MPLLA | 0xCCF0 | 0xCCE5 | 0xCE58 | 0xCE4D |
     | MPLLB | 0xCB5A | 0xCB4E | 0xCCC2 | 0xCCB6 |

     Then program the vendor-defined rate registers on the owned lanes: custom width (0xD02 [1:0]: 2 for UHBR, 1 for HDMI FRL, else
     0); serdes rate (0xD00: bit 6 = DP, DP rate code in the bits above the toggle (see below), bit 7 = HDMI FRL); for HDMI also the
     HDMI rate (0xD01 [1:0], both lanes). Finally flip the context toggle bit on the owned lanes (committed) so the PHY loads the new
     context.
6. Enable/disable transmitters: for each of the four TX (lane 0 TX1/TX2, lane 1 TX1/TX2) on owned lanes, set or clear
   `DISABLE_SINGLE_TX` (bit 6) at PHY address 0x400 + (tx - 1)*0x200 + 2. Disabled mask: reversed: 0xF >> lane_count, else
   (0xF << lane_count) & 0xF; DP-alt with one lane: TX0 enabled and TX1 disabled within the lower pair.
7. (Voltage/frequency switch before the clock change: CD clock code, 12.8.)
8. `DDI_CLK_VALFREQ(port)` = link symbol clock in kHz: DP: port_clock for 8b/10b rates and round(port_clock x 10 / 32) for
   UHBR rates; HDMI FRL: round(port_clock x 10 / 18); HDMI TMDS: port_clock.
9. Set `PCLK_PLL_REQUEST` (bit 31 - 4*lane) for the maxPCLK lane; wait up to 3.2 ms for `PCLK_PLL_ACK` (bit 30 - 4*lane).
10. (Voltage/frequency switch after the change.)
11. C10 with HDMI (Wa_13013502646, lane-to-lane skew): change both lanes to P0 and then back to P2.

DP rate codes in the serdes-rate field (C20): 162000 -> 0, 270000 -> 1, 540000 -> 2, 810000 -> 3, 216000 -> 4, 243000 -> 5,
324000 -> 6, 432000 -> 7, 1000000 -> 8, 1350000 -> 9, 2000000 -> 10, 648000 -> 11, 675000 -> 12. HDMI rate code: 0 for TMDS
(25175-600000 kHz), 1 for FRL 3/6/12 Gbit/s per lane, 2 for 8, 3 for 10.

PLL disable: change both lanes to the disabled state (C10: 9 = P2-PG; C20: 0xC = P4-PG, except Battlemage port A and version 30+
eDP which use 9); clear both lanes' `PCLK_PLL_REQUEST` and `PCLK_REFCLK_REQUEST`; `DDI_CLK_VALFREQ` = 0; wait 20 µs for the
acknowledges to clear; clear the DDI clock select, then `FORWARD_CLOCK_UNGATE`.

Thunderbolt clock (a Type-C port in TBT-alt mode): `PORT_CLOCK_CTL` DDI clock select = TBT 162 (0xC), 270 (0xD), 540 (0xE),
810 (0xF), and on version 30+ also 312.5 MHz (UHBR10) and 625 MHz (UHBR20) codes (below version 30 UHBR over TBT is not possible);
set `FORWARD_CLOCK_UNGATE`; set `TBT_CLOCK_REQUEST` (bit 19), wait 100 µs for `TBT_CLOCK_ACK` (bit 18); write `DDI_CLK_VALFREQ`.
Disable: clear the request, wait 10 µs for the acknowledge to clear, clear clock select and ungate, `DDI_CLK_VALFREQ` = 0.

Port clock from a PLL state (needed for readout):

- C10: multiplier = ((pll[3] & 0xF) << 8 | pll[2]) / 2 + 16; if `pll[0]` bit 4 (fraction enable): quotient = pll[12]:pll[11],
  remainder = pll[14]:pll[13], denominator = pll[10]:pll[9] (else 0, 0, 1); tx_clk_div = pll[15] [2:0]; hdmi_div = pll[15] [5:3];
  clock = round((38400 x (multiplier x 2^16 + quotient) + round(38400 x remainder / denominator)) / (10 x 2^(tx_clk_div + 16))),
  doubled if hdmi_div is non-zero.
- C20: with MPLLB (`tx[0]` bit 7): multiplier = mpllb[0] [11:0], tx_clk_div = mpllb[0] [15:13], fraction enable mpllb[6] bit 13,
  reference divider mpllb[6] [12:10], denominator/quotient/remainder = mpllb[7]/[8]/[9], rate multiplier 1, feedback divide-by-4 0.
  With MPLLA: multiplier = mplla[0] [11:0], tx_clk_div = mplla[1] [10:8], fraction enable mplla[6] bit 14, reference divider
  mplla[6] [12:10], feedback divide-by-4 = mplla[0] bit 13, fraction words mplla[7..9], rate multiplier 2. Then frac = quotient +
  round(remainder / denominator) when enabled; ref = round(38400 x 2^(1 + fb_div4) / 2^ref_div); vco = round(((ref x (multiplier x
  2^15 + frac)) >> 17) / 10); clock = (vco << rate_mult) >> tx_clk_div >> tx_rate, with tx_rate = `tx[0]` [2:0].

C20 HDMI TMDS computation (for TMDS clocks 25175-600000 kHz without a table entry):

1. datarate = clock_khz x 10000 (bit/s). tx_clk_div = floor(log2(9 999 999 999 / datarate)).
   vco_shift = floor(log2(4 999 999 999 x 256 / datarate)); vco = (datarate << vco_shift) >> 8.
2. m = (vco << 28) / (38 400 000 >> 4) (a 64-bit fixed-point value with 32 fraction bits). Multiplier = 2 x (m >> 32); fracn_quot =
   (m >> 16) & 0xFFFF; fracn_rem = m & 0xFFFF. div_multiplier = min(255, (vco x 16 + datarate / 2) / datarate).
3. VCO band `ana_freq_vco`: vco <= 3.0 GHz -> 3, <= 3.5 GHz -> 2, <= 4.0 GHz -> 1, else 0.
4. Words: `tx[0]` = 0xBE88; `tx[1]` = TX misc [7:0] | DCC calibration range 8 in [11:8] | DCC bypass bit 12 | termination control
   [15:13], where TX misc is 5 and termination 4 on version 20+, misc 0 on Battlemage, misc 3 on Meteor Lake-U and Arrow Lake-S
   (identified by host bridge ID), else misc 7, termination 2 otherwise; `tx[2]` = 0; `cmn` = 0x0500, 0x0005, 0, 0.
   MPLLB: [0] = tx_clk_div [15:13] | multiplier [11:0]; [1] = calibration DAC code 31 in [14:10] | word clock divide bit 8 |
   div_multiplier [7:0]; [2] = ana_freq_vco [15:14] | charge-pump proportional 20 [13:7] | integral 6 [6:0]; [3] = V2I 2 [15:14] |
   proportional gain select 30 [13:7] | integral gain select 28 [6:0]; [4] = [5] = 0; [6] = fraction enable bit 13 | SSC up-spread
   bit 9; [7] = 0xFFFF (denominator); [8] = fracn_quot; [9] = fracn_rem; [10] = HDMI divider 1 in [2:0].

Signal levels (C10 and C20, skipped in TBT mode), on the owned lanes, inside `MSGBUS_ACCESS` (C10):

- C10 only: `PHY_C10_VDR_CMN3` (0xC23) TX vboost [7:5] = 5 for DP (not eDP) at 540000/810000 and for HDMI, else 4;
  `PHY_C10_VDR_TX1` (0xC31) termination [7:5] = 5 for DP (not eDP) at 540000/810000, 2 for other DP/eDP, 6 for HDMI.
- Per DDI lane ln (PHY lane ln/2, TX ln%2): override registers at 0xD80 + ((lane XOR tx) x 0x10) + n: n = 0 pre-cursor, 1 swing,
  2 post-cursor, each in [5:0], from the buffer table entry of that lane's level.
- Set the override enables at 0xD71 (bits 0 and 2 for TX1 and TX2) and commit (C10: `UPDATE_CFG`).

Other C10/C20 rules:

- Version 20+ with AUX-less ALPM (12.11): during link retrain set `CONTROL0_MAC_TRANSMIT_LFPS` (bit 1) at PHY address
  0x800 + (tx - 1)*0x200 for each owned TX.
- Version 30 power-saving workaround: at init, for every C10 port whose PLL is off, enable and immediately disable the PLL with the
  eDP 162000 table state and 4 lanes.
- Version 30 Type-C PHY power request goes through the TCSS mailbox first (12.7).

#### 12.6.6 LT PHY (version 35)

Version 35 replaces C10/C20 with the LT PHY on all DDI ports. It uses the same message bus and `PORT_CLOCK_CTL`/`PORT_BUF_CTL`
registers, plus `XE3PLPD_PORT_BUF_CTL5` (MacCLK reset bit 11, MacCLK rate [4:0], default 0x1F) and a "peer-to-peer" (P2P) write
mode. Owned lanes as for C10/C20 (pin assignment D in DP-alt: lane 0 only).

PHY addresses used: 0xC02 `VDR_0_CONFIG` (rate code [6:3], mode [2:0]: 3 DP, 4 HDMI 2.0, 5 HDMI FRL), 0xC03 `VDR_1_CONFIG`, 0xCC3
`VDR_2_CONFIG`, thirteen address/data groups at 0xC04 + 6*i (address MSB), 0xC05 + 6*i (address LSB), 0xC06..0xC09 + 6*i (data byte
3..0), 0xCC4 rate update (bit 0 `RATE_CONTROL_VDR_UPDATE`); per TX (idx 0/1): 0x402/0x403/0x404 + 0x200*idx pre/main/post cursor
[5:0], 0x408 + 0x200*idx swing level [7:4] and swing bit 3, 0x40A + 0x200*idx TX lane enable bit 0. The MAC-side copies used for P2P
are MMIO addresses with the same numbers (`LT_PHY_MAC_VDR` 0xC00, `TXY_CTL10_MAC`).

P2P write (used for the rate update and TX enables): wait until `M2P_MSGBUS_CTL` P2P pending (bit 24) is clear (bus reset on
timeout); touch `P2M_MSGBUS_STATUS`; write `M2P_MSGBUS_CTL` = P2P pending | write-committed | data | address; wait for the write
acknowledge; if `ERROR_SET`, clear the P2P status (`XE3PLPD_PORT_P2M_MSGBUS_STATUS_P2P` response-ready bit) and reset the bus; wait
150 µs; clear the response-ready flags. Retry up to three times.

Lane reset: `BUF_CTL5` MacCLK rate = 0x1F; `BUF_CTL1` PHY mode = DP; set up the power-down states as C10/C20; owned lanes to the reset
state; clear `MACCLK_RESET_0`; set `PCLK_PLL_REQUEST` lane 0 and wait 2 ms for its acknowledge; set `FORWARD_CLOCK_UNGATE`; clear the
owned lanes' pipe reset and PHY pulse status bits in `BUF_CTL2`; wait 2 ms for current status to clear, then 1 ms for pulse status
to set; clear the pulse status.

PLL enable:

1. Lane reset (MacCLK at the default 162 MHz).
2. `BUF_CTL1` reversal; `PORT_CLOCK_CTL`: forward clock ungate, clock select DIV18CLK for HDMI FRL else MAXPCLK, SSC enable PLL A
   when SSC is used.
3. Owned lanes to P2 ready.
4. Read `VDR_0_CONFIG` on lane 0. The PLL is reprogrammed unless the mode is DP, the wanted rate is 162000 and the current rate code
   is 0 (the PHY default).
5. If reprogramming: write config[0] to 0xC02 (owned lanes), config[1] to 0xC03 (lane 0), config[2] to 0xCC3 (owned lanes), the
   thirteen groups on lane 0 (MSB, LSB, then data[0..3] to 0xC09+6i down to 0xC06+6i); P2P-write 0xCC4 = 1 on the owned lanes,
   expecting the MAC register 0xC00 to show `PCLKIN_GATE`; clear `PCLK_PLL_REQUEST` lane 0 and wait 10 µs for the acknowledge to
   clear; (voltage switch before); `DDI_CLK_VALFREQ` = link symbol clock; set `PCLK_PLL_REQUEST` lane 0, wait 2 ms for the
   acknowledge; set `FORWARD_CLOCK_UNGATE`; clear pulse status; clear bit 0 of 0xCC4 on the owned lanes; wait 1 ms for pulse status;
   clear it. Otherwise only write `DDI_CLK_VALFREQ`.
6. (Voltage switch after.) Owned lanes to P0; enable the transmitters by P2P writes of 0x40A/0x60A (bit 0) on lane 0 and lane 1 per
   the mask: 1 lane: TX3 if reversed else TX0 (DP-alt: TX0 for pin assignment D, else TX1); 2 lanes: TX2-3 reversed, else TX0-1
   (DP-alt TX0-1); 3 lanes: TX1-3 reversed, else TX0-2; 4 lanes: all.

PLL disable: clear pulse status; set pipe reset on the owned lanes, wait 10 µs for current status; clear pulse status; (voltage
switch before); clear `PCLK_PLL_REQUEST` lane 0; `DDI_CLK_VALFREQ` = 0; wait 10 µs for the acknowledge to clear; (voltage switch
after); clear clock select and forward ungate; set `MACCLK_RESET_0`.

Signal levels: per DDI lane (PHY lane ln/2, TX ln%2) read-modify-write 0x408 swing level and swing bit, 0x402 pre-cursor, 0x403 main
cursor, 0x404 post-cursor from the LT buffer table (BufferTranslations companion). Skipped in TBT mode.

Rate decoding of `VDR_0_CONFIG` for DP: 0 162000, 1 270000, 2 540000, 3 810000, 4 216000, 5 243000, 6 324000, 7 432000, 8 1000000,
9 1350000, 10 2000000, 11 675000. eDP states additionally set config[2] = 1. HDMI 2.0 port clock from a state: d8 = reg57 [14:7],
m2_int = reg3 [14:5], m2_frac = reg5 (32 bits); clock = (m2_int x 38400 + (m2_frac x 38400) >> 32) / (d8 x 10).

LT HDMI computation (for TMDS clocks without a table entry; reference 38.4 MHz; fixed point Q32):

1. Find the loop count y and target DCO: for 5 passes (ppm limit 2 in the third pass, else 1), for two DCO ranges (11850-16200 MHz,
   then 10000-12000 MHz), for y = 2, 4, ... 254: val = y x clock_khz / 200 (MHz); m2div = (val << 32) / 38400 x 500 (Q32);
   approximation = m2div x 38400 / 500 (Q32); ppm = |int(approximation) - val| / val; accept the first y where the integer part is
   inside the DCO range and ppm is below the limit; target_dco = approximation rounded up to 1/100 MHz. No hit: the clock is
   unsupported.
2. m2div = target_dco / 38400 x 1000 (Q32, ndiv = m1div = 1); fail if its integer part > 511. m2_int, m2_frac = integer and fraction
   parts; frac_en = m2_frac != 0.
3. tdc_res = 70 if frac_en else 36; tdc_fine = tdc_res > 50. t0 = tdc_res x 40 x 11; tdc_target = (tdc_res < 50 ? ((4 x 10^7 + t0) x
   500) / (t0 x 38400) : (8 x 10^7 + t0 x 38400 / 1000) / (t0 x 38400 / 1000)) / 2. feedfwd_gain = frac_en ? 10^7 / int(target_dco x
   tdc_res) : 0.
4. dco = int(target_dco); prop_coeff = dco >= 11850 ? 3 : 4; int_coeff = 7 : 8; ana_cfg = 8 : 6; dco_12g = dco < 11850; d7 = dco >
   12960 ? 10 : 8; d8 = y / 2; d4 = 2 x d8; d1 = 2; d3 = 5; postdiv = 9; d6 = 40.
5. Register values (32-bit; the reference ORs fields with "+", the fields do not overlap):
   - reg4 = 38 << 17 | 1 << 9 | 1 << 4 (reference MHz, ndiv, constant)
   - reg3 = d4 << 21 | d3 << 18 | d1 << 15 | m2_int << 5
   - reg5 = m2_frac
   - reg57 = d7 << 24 | postdiv << 15 | d8 << 7 | d6
   - lf = frac_en << 31 | 1 << 30 | frac_en << 29 | frac_en << 28 | tdc_fine << 27 | 2 << 24 | feedfwd_gain << 16 | int_coeff << 12 |
     prop_coeff << 8 | tdc_target
   - tdc = 2 << 30 | 15 << 16 | 1 << 15 | 1 << 14 | 1 << 12 | 2 << 10 | 1 << 8 | (tdc_fine ? 5 : 11) << 4 | (tdc_fine ? 3 : 5)
   - ssc = 1 << 31 | ana_cfg << 24 (no spread)
   - bias2 = 1 << 24 | 1 << 23 | 32 << 16 | 1 << 8
   - bias_trim = 1 << 30 | 11 << 24
   - dco_med = 39 << 24 | 8 << 21
   - dco_fine = 2 << 19 | (dco_12g ? 4 : 3) << 16 | 5 << 11 | (dco_12g ? 2 : 1) << 8 | 2 << 3 | (dco_12g ? 4 : 3)
   - ssc_inj = 0; surv_bonus = 0
6. PLL type = 0 for clocks 2500, 10000, 20000 kHz or when dco_12g, else 1. Group addresses (add 0x200 for PLL type 1): reg4 0x8510,
   reg3 0x850C, reg5 0x8514, reg57 0x85E4, lf 0x860C, tdc 0x8610, ssc 0x8614, bias2 0x8618, bias_trim 0x8648, dco_med 0x8640, dco_fine
   0x864C, ssc_inj 0x8624, surv_bonus 0x8644, in that order as groups 0-12, data bytes most significant first. config[0] = 0x84,
   config[1] = 0x2D.

### 12.7 Type-C ports (versions 11 and later)

A Type-C port (TC1-TC6) can be in one of three modes:

- **Legacy**: a native DP/HDMI connector wired to the Type-C PHY on the board (VBT says so); hot-plug through the south display
  (PCH) interrupt.
- **DP-alt**: a USB-C connector in DisplayPort alternate mode; the display owns the PHY lanes the pin assignment gives it.
- **TBT-alt**: Thunderbolt / USB4 tunnelling; the Thunderbolt controller owns the PHY; the display only feeds the TBT PLL clock and
  needs no ownership.

Hot-plug live status that selects the mode (highest set wins: legacy > DP-alt > TBT):

| Versions | DP-alt live | TBT live | Legacy live |
|---|---|---|---|
| 11, 12 (ICL, TGL, RKL has no TC) | `PORT_TX_DFLEXDPSP(fia)` bit idx*8+5 | same register bit idx*8+6 | `SDEISR` port bit |
| 13 (ADL-P) | `GEN11_DE_HPD_ISR` TC hot-plug bit | `GEN11_DE_HPD_ISR` TBT hot-plug bit | `SDEISR` |
| 14+ | `PICAINTERRUPT_ISR` DP-alt bit | `PICAINTERRUPT_ISR` TBT bit | `SDEISR` (only for a VBT legacy port) |

FIA (Flexible IO Adapter) registers, in the FIA blocks at 0x163000 (FIA1), 0x16E000 (FIA2), 0x16F000 (FIA3): Ice Lake uses only
FIA1 with idx = tc_port. Tiger Lake reads `PORT_TX_DFLEXDPSP(FIA1)` bit 4 (`MODULAR_FIA`): if set, FIA = tc_port / 2 and idx =
tc_port % 2; ADL-P and later are always modular.

| Register | Offset in FIA | Use |
|---|---|---|
| `PORT_TX_DFLEXPA1` | 0x880 | pin assignment, 4 bits per idx (versions 11-14) |
| `PORT_TX_DFLEXDPPMS` | 0x890 | bit idx: PHY mode status completed ("PHY ready"), versions 11-12 |
| `PORT_TX_DFLEXDPCSSS` | 0x894 | bit idx: "DP PHY mode status not safe" = display owns the PHY, versions 11-12 |
| `PORT_TX_DFLEXDPSP` | 0x8A0 | lane assignment (4 bits at idx*8), live states, modular-FIA bit |
| `PORT_TX_DFLEXDPMLE1` | 0x8C0 | main-link lane enables, 4 bits at idx*4: 1 = lane 0, 3 = lanes 1-0, 8 = lane 3, 0xC = lanes 3-2, 0xF = all |

Version 13+: `TCSS_DDI_STATUS(tc)` at 0x161500 + 4*tc: bit 2 ready, bit 1 TBT live, bit 0 DP-alt live, [28:25] pin assignment
(version 20+ reads the pin assignment here instead of `DFLEXPA1`).

Pin assignments (USB-C DP alt mode): A, B, F are older (DP 1.3 era) assignments; C and E give 4 DP lanes; D gives 2 DP lanes plus
USB. Maximum DP lanes: versions 11-13 from the `DFLEXDPSP` lane-assignment nibble (one bit -> 1 lane, 0x3 or 0xC -> 2, 0xF -> 4);
version 14+ from the pin assignment (C, E -> 4, D -> 2, none -> 0). Not DP-alt: 4.

TC-cold: when no Type-C port needs it, the TCSS may enter a low-power state in which its registers read as all ones. Before touching
FIA/PHY registers the driver blocks TC-cold:

- Ice Lake: legacy ports by holding the port's AUX power well (whose enable sends `ICL_PCODE_EXIT_TCCOLD`), others need nothing.
- Tiger Lake class and version 14+: the `TC_COLD_OFF` power well (pcode `TGL_PCODE_TCCOLD`, PowerWells companion).
- ADL-P: legacy and DP-alt ports by the port's AUX power well; TBT by `TC_COLD_OFF`.

A read of 0xFFFFFFFF from a FIA register means TC-cold was not blocked or the TCSS is gone; treat it as "not ready / not owned".

Connect (when a sink is detected or a mode-set needs the port; `required_lanes` = lanes of the mode):

- TBT-alt: block TC-cold, read the pin configuration (none), done.
- Versions 11-12: block TC-cold; the PHY must be ready (`DFLEXDPPMS` bit) and then take ownership by setting `DFLEXDPCSSS` bit idx;
  read lane/pin configuration; for DP-alt the DP-alt live bit must still be set and the maximum lanes must be >= required lanes, else
  release ownership and fail.
- Version 13 (ADL-P): hold the port's DDI power domain; set `DDI_BUF_CTL.TC_PHY_OWNERSHIP` (bit 6); then wait for `TCSS_DDI_STATUS`
  ready (poll every 1 ms, 500 ms); block TC-cold; read configuration; verify as above.
- Version 14+: block TC-cold; request TCSS power by setting `XELPDP_PORT_BUF_CTL1.TCSS_POWER_REQUEST` (bit 5) (version 30: first
  send the request through the TCSS display mailbox: wait for `TCSS_DISP_MAILBOX_IN_CMD` (0x161300) bit 31 to clear (10 ms), write
  `TCSS_DISP_MAILBOX_IN_DATA` (0x161304) = 1 (0 to release), write the command register = bit 31 | command 1, wait for bit 31 to
  clear); wait for the PHY ready bit (500 ms) and for `BUF_CTL1.TCSS_POWER_STATE` (bit 4) to follow (poll every 200 µs, 5 ms); set
  `BUF_CTL1.TC_PHY_OWNERSHIP` (bit 6); read configuration; verify as above (a pin assignment giving 0 lanes is treated as 4 at
  readout).

Then, for DP-alt and legacy on versions 11-13, program `DFLEXDPMLE1` for the lane count before enabling the port (lane reversal only
in legacy mode): 1 lane: ML0 (reversed ML3); 2 lanes: ML1_0 (reversed ML3_2); 4 lanes: ML3_0. Version 14+ needs no
`DFLEXDPMLE1`.

Disconnect reverses the steps: release ownership (and on 14+ drop the TCSS power request and wait for the power state to clear), then
unblock TC-cold. The PHY must not be disconnected while a PLL or port on it is enabled.

Current mode at driver load (readout): read live status; the PHY is "owned by display" if (versions below 20) ready and owned, or
(20+) owned. Owned: mode = live mode if that is legacy or DP-alt, else legacy for a VBT legacy port, else DP-alt. Not owned: TBT-alt
if live status says DP-alt or TBT (or nothing, for a non-legacy port), else disconnected. A port whose state does not match the PLL
in use (TBT PLL vs the PHY's own PLL) must be reset: disable the outputs on it and reconnect.

The VBT legacy flag can be wrong; if exactly one live-status bit is set and it contradicts the flag, flip the flag.

Link reset: if a port with active links is in DP-alt mode and the mode chosen from the current live status differs (for example the
sink was unplugged, or the dock switched to TBT), the driver disables the outputs on the port (a full mode-set), disconnects the PHY
and connects again in the new mode, rather than leaving the PHY owned.

### 12.8 CD clock (CDCLK)

The CD clock runs the display core: pipe pixel processing, plane fetch, AUX, GMBUS and the audio codec link. It is shared by all
pipes; changing it normally needs all pipes off, except for the cases in 12.8.5.

#### 12.8.1 Minimum CD clock and voltage level

Per pipe, the minimum is the largest of:

- pixel rate: ceil(pixel_rate_kHz x 100 / (100 x ppc)), ppc = 2 on version 10+ (Gemini Lake and later), 1 on version 9;
- each plane: the plane's CD-clock pixel rate = pipe pixel rate x scale, where scale (16.16 fixed point) = max(h' << 16, h x v),
  h and v the horizontal and vertical downscale factors (each at least 1.0) and h' = integer part of h + min(ppc x fraction of h,
  1.0) (the horizontal filter works at 2 pixels per clock but a fractional step costs a full clock). Then version 9: rate x 9/8 for
  64-bit formats, else x 1; version 10: rate x 10/8 for 64-bit formats, else x 1, divided by 2; version 11+: rate / 2;
- version 12+: memory bandwidth: ceil(sum of the pipe's plane data rates (pixel rate x bytes per pixel, all non-cursor planes; on
  version < 11 also the NV12 Y planes) x 10 / 512);
- FBC, IPS (not on Gen9+), DSI and DSC needs (12.10, 12.15, 12.16.3);
- audio: at least 2 x 96 MHz (twice the HD audio BCLK) on version 9+; with DP at HBR2 or above on 4 lanes also 432000 on version 9
  (Display WA #1144) and 316800 on Gemini Lake (WA #1145);
- Gemini Lake with more than one enabled pipe (whether or not audio is used): at least 2 x 96 MHz for the whole device, so that a
  later audio enable needs no full mode-set (only a divider change).

The CD clock is the lowest table frequency (12.8.4) not below the largest per-pipe minimum, and not above the platform maximum:
version 35: 787200; display version 30.02: 480000; version 30: 691200; Jasper/Elkhart Lake: 552000 (24 MHz reference) or 556800;
other versions 11-20: 648000 (24 MHz) or 652800; Gemini Lake 316800; Broxton 624000; version 9: from `SKL_DFSM` (0x51000)
[24:23] (0 = 675, 1 = 540, 2 = 450, 3 = 337.5 MHz class, mapped to the chosen VCO's frequency list).

Voltage level (sent to pcode or PM demand; ports can raise it, 12.5.6): the index of the first limit that is >= CDCLK:

| Platform | Limits (kHz) for level 0, 1, 2, 3 |
|---|---|
| Version 9 (Skylake class) | 337500, 450000, 540000, above -> 3 |
| Broxton, Gemini Lake | not a table: level = ceil(cdclk / 25000) |
| Ice Lake | 312000, 556800, 652800 |
| Jasper/Elkhart Lake | 180000, 312000, 326400, 652800 |
| Tiger Lake, Rocket Lake, DG1, ADL-S, ADL-P (not RPL-U), DG2 | 312000, 326400, 556800, 652800 |
| Raptor Lake-U, version 14 and 20 (Meteor Lake, Battlemage, Lunar Lake) | 312000, 480000, 556800, 652800 |
| Version 30 and 35 | always 0 (PM demand carries the real values) |

#### 12.8.2 Skylake class (version 9 except Broxton/Gemini Lake)

The CD clock comes from DPLL0 (which also feeds eDP on port A, 12.4.1): VCO 8100 MHz (DPLL0 link rate 810 MHz, DP rates
1.62/2.7/5.4 GHz) or 8640 MHz (link rate 1080 MHz, for eDP at 2.16/4.32 GHz). Reference 24 MHz; with DPLL0 off the CD clock is the
24 MHz bypass.

| CDCLK, VCO 8100 | CDCLK, VCO 8640 | `CDCLK_CTL` [27:26] |
|---|---|---|
| 337500 | 308571 | 2 |
| 450000 | 432000 | 0 |
| 540000 | 540000 | 1 |
| 675000 | 617143 | 3 |

`CDCLK_CTL` (0x46000) [10:0] = decimal = round((cdclk_kHz - 1000) / 500); bit 19 `CDCLK_DIVMUX_CD_OVERRIDE`.

Programming (pipes off; around it the pcode notifications of 12.8.5):

1. If DPLL0 is on with a different VCO: clear `LCPLL1_CTL` (0x46010) bit 31, wait up to 1 ms for lock (bit 30) to clear.
2. If the VCO changes: write `CDCLK_CTL` with the new frequency select and decimal.
3. Set `CDCLK_DIVMUX_CD_OVERRIDE`; posting read.
4. If the VCO changes: in `DPLL_CTRL1` for DPLL0 clear HDMI mode and SSC, set override and link rate (810 MHz code for 8100, 1080 MHz
   code for 8640); posting read; set `LCPLL1_CTL` bit 31; wait up to 5 ms for lock.
5. Write `CDCLK_CTL` with frequency select and decimal cleared; write it with the new values; clear the override; posting read.

Disabling (suspend / uninit): the same with CDCLK = bypass and VCO 0.

#### 12.8.3 Skylake-class start-up

Read `LCPLL1_CTL` and `DPLL_CTRL1`: the VCO is known if DPLL0 is locked with override set and HDMI mode clear (link rate 810 ->
8100, 1080 -> 8640). Read the frequency from `CDCLK_CTL` [27:26] with that VCO. The firmware setting is kept if DPLL0 is on, the CD
clock is not the bypass, and `CDCLK_CTL` equals frequency select | expected decimal (a wrong decimal alone is corrected in place).
Otherwise program VCO 8100 (or the VCO an eDP panel needs) with the lowest frequency (337500 / 308571).

#### 12.8.4 Broxton, Gemini Lake and version 11 and later

A dedicated CD clock PLL (`BXT_DE_PLL_ENABLE`, 0x46070) multiplies the reference; a CD2X divider and, where present, a squasher
(which drops clock pulses according to a 16-bit waveform) produce the CD clock:

    vco = ref x ratio
    cdclk = vco x popcount(waveform) / (16 x divider)     (no squasher or waveform 0: popcount 16)

divider is 2, 3, 4 or 8, written to `CDCLK_CTL` [23:22] as 0 (/1 of CD2X), 1 (/1.5), 2 (/2), 3 (/4). The reference is 19.2 MHz on
Broxton/Gemini Lake; on version 11+ it is `SKL_DSSM` (0x51004) [31:29]: 0 = 24 MHz, 1 = 19.2 MHz, 2 = 38.4 MHz.

Operating points (CDCLK kHz / PLL ratio / squash waveform):

| Platform | Points |
|---|---|
| Broxton (ref 19200) | 144000/60, 288000/60, 384000/60, 576000/60, 624000/65 |
| Gemini Lake (ref 19200) | 79200/33, 158400/33, 316800/33 |
| Ice Lake, Jasper/Elkhart Lake, Tiger Lake, DG1, ADL-S | ref 19200: 172800/18, 192000/20, 307200/32, 326400/68, 556800/58, 652800/68; ref 24000: 180000/15, 192000/16, 312000/26, 324000/54, 552000/46, 648000/54; ref 38400: 172800/9, 192000/10, 307200/16, 326400/34, 556800/29, 652800/34 |
| Rocket Lake | as Ice Lake with every ratio doubled |
| ADL-P A-step (Wa_22011320316) | ref 19200: 307200/32, 556800/58, 652800/68; ref 24000: 312000/26, 552000/46, 648000/54 (the reference table lists this last entry under a 24400 kHz reference, so with a 24 MHz reference it never matches and 552000 is the highest point used); ref 38400: 307200/16, 556800/29, 652800/34 |
| ADL-P | ref 19200: 172800/27, 192000/20, 307200/32, 556800/58, 652800/68; ref 24000: 176000/22, 192000/16, 312000/26, 552000/46, 648000/54; ref 38400: 179200/14, 192000/10, 307200/16, 556800/29, 652800/34 |
| Raptor Lake-U | ADL-P plus 480000 (ratio 50 / 40 / 25 for 19.2 / 24 / 38.4 MHz) |
| DG2 (ref 38400, ratio 34) | 163200/0x8888, 204000/0x9248, 244800/0xA4A4, 285600/0xA54A, 326400/0xAAAA, 367200/0xAD5A, 408000/0xB6B6, 448800/0xDBB6, 489600/0xEEEE, 530400/0xF7DE, 571200/0xFEFE, 612000/0xFFFE, 652800/0xFFFF |
| Meteor Lake (version 14.00, ref 38400) | 172800/16/0xAD5A, 192000/16/0xB6B6, 307200/16/none, 480000/25/none, 556800/29/none, 652800/34/none |
| Battlemage (14.01) | 652800/34/0xFFFF only |
| Lunar Lake (20, ref 38400) | ratio 16: 153600/0xAAAA, 172800/0xAD5A, 192000/0xB6B6, 211200/0xDBB6, 230400/0xEEEE, 249600/0xF7DE, 268800/0xFEFE, 288000/0xFFFE, 307200/0xFFFF; ratio 25: 330000/0xDBB6, 360000/0xEEEE, 390000/0xF7DE, 420000/0xFEFE, 450000/0xFFFE, 480000/0xFFFF; ratio 29: 487200/0xFEFE, 522000/0xFFFE, 556800/0xFFFF; ratio 34: 571200/0xFEFE, 612000/0xFFFE, 652800/0xFFFF |
| Version 30 (ref 38400) | ratio 16 with the nine Lunar Lake ratio-16 points; then waveform 0xFFFF with ratios 17 to 36: cdclk = ratio x 19200 (326400 to 691200) |
| Version 35 (ref 38400) | ratio 21: 151200/0xA4A4, 176400/0xAA54, 201600/0xAAAA, 226800/0xAD5A, 252000/0xB6B6, 277200/0xDBB6, 302400/0xEEEE, 327600/0xF7DE, 352800/0xFEFE, 378000/0xFFFE, 403200/0xFFFF; then waveform 0xFFFF with ratios 22 to 41 (422400 to 787200) |

The divider follows from the formula (2 wherever a waveform is given; on version 30+ it is always 2, field value 0).

`CDCLK_CTL` fields on these platforms: [23:22] CD2X divider; CD2X pipe select for a divider change synchronised to a pipe's vblank
(Broxton/Gemini Lake [21:20], 3 = none, else pipe; versions 11-20 [21:19], 7 = none, else pipe x 2; not present on version 30+);
bit 16 `SSA_PRECHARGE_ENABLE` (Broxton/Gemini Lake, set when CDCLK >= 500000); [10:0] decimal (as on Skylake; not used on version
20+); version 20+: bit 25 MDCLK source (0 = CD2X clock, 1 = CD clock PLL; the driver uses the PLL). `CDCLK_SQUASH_CTL` (0x46008):
bit 31 enable, [27:24] window size (always 15), [15:0] waveform. `BXT_DE_PLL_ENABLE`: bit 31 enable, bit 30 lock, bit 23
`FREQ_REQ`, bit 22 `FREQ_REQ_ACK`, [7:0] ratio (version 11+); Broxton/Gemini Lake take the ratio from `BXT_DE_PLL_CTL` (0x6D000)
[7:0].

Squash and crawl capabilities: crawl (change the PLL ratio while running) on ADL-P/RPL and version 14+; squash on DG2 and version
14+.

One programming step for configuration (cdclk, vco), optional synchronising pipe:

1. PLL:
   - Crawl (hardware can crawl, PLL on before and after, ratio differs): write `BXT_DE_PLL_ENABLE` = ratio | enable; write again with
     `FREQ_REQ`; wait up to 1 ms for lock and `FREQ_REQ_ACK`; write without `FREQ_REQ`.
   - Version 11+ otherwise: on DG2, version 14.00 and 20.00 with the PLL running, first write `CDCLK_SQUASH_CTL` = 0. If the PLL is on
     with a different VCO: (Wa_13012396614 on versions 30.00 and 35.00: first set the MDCLK source to CD2X) clear bit 31, wait up to
     1 ms for lock to clear. If the new VCO is not 0 and differs: write the ratio, then ratio | enable, wait up to 1 ms for lock.
   - Broxton/Gemini Lake: disable by writing 0 to `BXT_DE_PLL_ENABLE` and waiting 1 ms for lock to clear; enable by writing the ratio
     to `BXT_DE_PLL_CTL`, writing `BXT_DE_PLL_ENABLE` = enable, waiting 1 ms for lock.
2. Squasher (if present): `CDCLK_SQUASH_CTL` = enable | window 15 | waveform, or 0 for waveform 0 (bypass).
3. `CDCLK_CTL` = divider | pipe select (or "none") | precharge | (version 20+: MDCLK source = PLL, but CD2X with Wa_13012396614 when
   the VCO is 0) | (below version 20: decimal).
4. If a pipe was selected, wait for its next vblank (the divider changes there).

When both ratio and waveform change on hardware with crawl and squash, go through a mid point so the CD clock never goes above the
higher of old and new: if the new waveform has more pulses, the mid point is (old VCO, new waveform); else (new VCO, old waveform).
Apply the mid point, then the final configuration.

Start-up (12.8.4 readout, also after DC6/DC9 exit): read the reference; the VCO from the PLL (0 if not locked); the divider from
`CDCLK_CTL`; the waveform from `CDCLK_SQUASH_CTL` (0xFFFF if squashing is off); compute the CD clock. Keep the firmware's
configuration only if the PLL is on, the CD clock is not the bypass, it is a table frequency whose VCO matches, and `CDCLK_CTL`
(ignoring the pipe select) equals what the driver would write (below version 20 a wrong decimal alone is corrected in place).
Otherwise program the lowest table frequency. Suspend/uninit programs the bypass (reference clock, VCO 0).

#### 12.8.5 Change procedure and notifications

A CD clock change is done with PSR paused on all panels, no AUX or GMBUS transfer in flight, and on version 13+ the audio time-stamp
divider disabled (`AUD_TS_CDCLK_M` enable bit cleared) and rewritten afterwards (M = 60, N = cdclk_kHz x 60 / 24000, with enable).

Pcode notification around the change:

- Version 9, 11 to 13 (not DG2): before: command `SKL_PCODE_CDCLK_CONTROL` (0x7) with data 3 (prepare), repeated until the reply has
  bit 0 (ready) set, up to 3 ms; after: command 0x7 with the voltage level.
- Broxton/Gemini Lake: before: command `HSW_PCODE_DE_WRITE_FREQ_REQ` (0x17) with 0x80000000 (2 ms time-out); after: the same command
  with the voltage level.
- DG2: command 0x7 with an update word: voltage [1:0], CD clock in MHz (rounded up) [25:16], bit 27 "CD clock valid", active pipe count
  [30:28], bit 31 "pipe count valid", polled for the ready bit (3 ms). Before: voltage 3, the larger of old and new CD clock (when it
  changes), and the new pipe count when it rises. After: the real voltage, the new CD clock (when it changed), the new pipe count when
  it fell.
- Version 14+: no pcode; the PM demand request (15.4) carries CD clock, voltage and the other resources.

Version 20+: the DBUF/MBUS clock-ratio fields (12.9.5) depend on MDCLK / CDCLK = ceil(vco / cdclk) (or 2 when MDCLK comes from
CD2X): program them before the change when the CD clock decreases and after when it increases.

Changes that do not need the pipes off: squash-only (same VCO); crawl-only; crawl plus squash; and on hardware with a CD2X pipe select
and no squasher a divider-only change with the same VCO and reference, synchronised to the one active pipe. Any other change: all
pipes off first.

#### 12.8.6 Raw clock

The PCH raw clock times the panel power sequencer, the backlight PWM and (on older PCHs) GMBUS/AUX.

- Cannon Point through Alder Point PCH: `SFUSE_STRAP` (0xC2014) bit 8 set -> 24 MHz, else 19.2 MHz. Program `PCH_RAWCLK_FREQ`
  (0xC6204): divider [25:16] = 24 or 19; for 19.2 MHz also denominator [29:26] = round(1000 / 200) - 1 = 4 and, on Ice Point and
  later, numerator (starting at bit 11) = 1.
- DG1 and DG2 (no PCH): write divider 37, denominator 4, numerator 2 (38.4 MHz).
- Meteor Lake and later: 38.4 MHz, nothing to program.
- Sunrise Point (Skylake/Kaby Lake PCH): read the frequency in MHz from `PCH_RAWCLK_FREQ` [9:0].
### 12.9 Watermarks, DBUF, MBUS and memory bandwidth

#### 12.9.1 Watermark and buffer registers

Every plane (including the cursor) has, per pipe: eight (version 9 to 13) or six (version 14+) level watermark registers
`PLANE_WM(pipe, plane, level)` (plane 1 pipe A level 0 at 0x70240, + 4 per level), a transition watermark `PLANE_WM_TRANS` (0x70268),
from version 12 a SAGV level-0 watermark `PLANE_WM_SAGV` (0x70258) and SAGV transition watermark `PLANE_WM_SAGV_TRANS` (0x7025C), and
a buffer allocation `PLANE_BUF_CFG` (0x7027C), on version 9/10 also `PLANE_NV12_BUF_CFG` (0x70278) for the second colour plane, and on
version 30+ `PLANE_MIN_BUF_CFG` (0x70274). The cursor has the same set as `CUR_WM`, `CUR_WM_TRANS`, `CUR_WM_SAGV`, `CUR_BUF_CFG`
(Registers companion). Per-plane instances follow the plane register stride (+0x100 per plane, +0x1000 per pipe).

Watermark register: bit 31 enable; bit 30 ignore lines; bit 29 automatic minimum DBUF allocation (version 30+); bits 26:14 lines; bits
12:0 blocks. Buffer register: bits 28:16 end (inclusive, i.e. end − 1 of a half-open range), bits 12:0 start, both in DBUF blocks;
writing 0 releases the allocation. `PLANE_MIN_BUF_CFG`: bit 31 automatic minimum enable plus a minimum block count. Watermark and
buffer registers are double-buffered and latch with the plane's surface address write (12.2).

#### 12.9.2 Memory latency and IPC

**Latency table.** Level latencies in microseconds:

- Version 9 to 13: pcode command `GEN9_PCODE_READ_MEM_LATENCY` (0x6) with data 0 returns levels 0 to 3, with data 1 levels 4 to 7, one
  byte each from the low byte upwards.
- Version 14+: registers `MTL_LATENCY_LP0_LP1` 0x45780, `LP2_LP3` 0x45784, `LP4_LP5` 0x45788: even level in bits 12:0, odd level in
  bits 28:16.

Adjust in this order: DG2: multiply all by 2. Version 35: force level 0 to 0. If a level above 0 reads 0, zero all higher levels too
(they are unusable). Make the table monotonic (a level may not be lower than the previous one). If level 0 is 0: add the "read
latency" (2 µs on version 9 to 11, 3 µs on version 12/13, 6 µs on version 14+) to level 0 and to every non-zero level. On Skylake, Kaby
Lake, Coffee Lake, Comet Lake and version 11
with 16 GB DIMMs add 1 µs more to level 0 and all non-zero levels. At use, add 4 µs on Kaby/Coffee/Comet Lake when IPC is enabled, and
15 µs for X-tiled planes on platforms needing the memory-bandwidth workaround (Skylake family).

**IPC** (isochronous priority control): bit `DISP_IPC_ENABLE` in `DISP_ARB_CTL2`. Never on Skylake; on Kaby/Coffee/Comet Lake only
with symmetric memory population; otherwise allowed. Enabling it changes the transition watermark (below).

#### 12.9.3 Watermark computation

**Per-plane parameters** (per colour plane; a planar YUV UV plane uses half the width):

- `cpp` = bytes per pixel of that colour plane; `width` = source width in pixels; `pixel_rate` = the plane's adjusted pixel rate in
  kHz (pipe pixel rate scaled by the plane's down-scale factors).
- DBUF block size: 256 bytes for Yf-tiled planes with cpp 1 on version 11+, else 512.
- `y_min_scanlines`: 4; for 90/270 rotation 16, 8, 4 for cpp 1, 2, 4; doubled on platforms with the memory-bandwidth workaround.
- `bytes_per_line = width × cpp`.
- `blocks_per_line` (16.16 fixed point): Y/Yf/4-tiled: `(ceil(bytes_per_line × y_min_scanlines / block) + k) / y_min_scanlines`
  where k = 1 on version 10 to 20, k = 1 only if the plane's x pan offset is non-zero on version 30+, k = 0 on version 9. Otherwise:
  `ceil(bytes_per_line / block)`, plus 1 unless the plane is X-tiled on version 9.
- `y_tile_minimum = y_min_scanlines × blocks_per_line`; `linetime_us = ceil(htotal × 1000 / pixel_rate)`.

**Level computation** for latency L (µs) of a level:

- `method1 = L × pixel_rate × cpp / (1000 × block)` (+1 on version 10+).
- `method2 = ceil(L × pixel_rate / (htotal × 1000)) × blocks_per_line`.
- Selection: Y-tiled: `max(method2, y_tile_minimum)`. Version 35: method2. Otherwise: if both `cpp × htotal / block < 1` and
  `bytes_per_line / block < 1`: method2; else if `L ≥ linetime_us`: method2 (on version 9 the smaller of method1 and method2); else
  method1.
- `blocks = ceil(selected)` (+1 below version 30); for levels that carry a line count, `blocks = max(blocks, ceil(blocks_per_line))`;
  `lines = ceil(selected / blocks_per_line)`.
- Version 9 only: level 0 of a render-compressed (CCS) surface adds `ceil(y_tile_minimum)` blocks; levels 1 to 7 of Y-tiled planes add
  `ceil(y_tile_minimum)` blocks and `y_min_scanlines` lines, other planes add 1 block; and no level may be smaller than the previous
  level (take the max of blocks and of lines).
- Minimum allocation: version 11+: Y-tiled: `(lines + extra) × blocks_per_line` rounded up, where extra = `y_min_scanlines` if
  `lines` is a multiple of it, else `2 × y_min_scanlines − lines mod y_min_scanlines`; others: `blocks + ceil(blocks / 10)`.
  The level needs `max(min_alloc, blocks) + 1` blocks of DBUF.
- A level is unusable when its latency is 0, or when `lines` exceeds 31 (255 on version 13+). Level 0 on version 9 carries no line count
  (program lines = 0);
  all other levels and versions do.
- On version 13 to 20 a plane doing an asynchronous flip only uses level 0.
- Version 30+: level 0 of non-cursor planes sets the automatic minimum allocation bit and `PLANE_MIN_BUF_CFG` receives the level-0
  minimum allocation.

**Transition watermark** (only when IPC is enabled, never on version 9): `trans_min` = 4 (version 11+) or 14 (version 10);
`trans_amount` = 0 on version 10, else 10; `offset = trans_min + trans_amount`; with `wm0 = level0.blocks − 1`: Y-tiled:
`max(wm0, ceil(2 × y_tile_minimum)) + offset`; others `wm0 + offset + 1`. It needs `max(level0 min alloc, blocks + 1)` blocks.

**SAGV watermark** (version 12+): level 0 recomputed with latency `sagv_block_time + latency[0]`, plus a transition watermark derived
from it; written to `PLANE_WM_SAGV` / `PLANE_WM_SAGV_TRANS`. If SAGV must stay off, write the normal level 0 and transition values
into these registers.

**Vblank check.** The highest level that may be enabled is limited by the vertical blank: a level whose latency (plus the pipe's
prefill time: scaler and DSC line buffers at the worst-case down-scale factors) does not fit into the guard band of the vblank is
disabled together with all higher levels; if level 0 does not fit the configuration is invalid. The same test with the SAGV block time
decides whether the SAGV watermarks stay enabled.

**Cursor.** Compute as an ARGB8888 linear plane of the maximum cursor width; its fixed DBUF allocation is the largest usable level's
minimum, but at least 32 blocks with one active pipe and 8 otherwise, taken from the end of the pipe's allocation.

#### 12.9.4 Memory bandwidth, SAGV and QGV points

System-agent geyserville (SAGV) changes the memory frequency at run time. The display must (a) never ask for more memory bandwidth
than the selected operating point provides and (b) tolerate the blackout while the frequency changes ("SAGV block time").

**SAGV block time:** version 9/10: 30 µs; version 11: 10 µs; version 12/13: pcode read `GEN12_PCODE_READ_SAGV_BLOCK_TIME_US`
(0x23); version 14+: bits 12:0 of `MTL_LATENCY_SAGV` (0x4578C). 0 means SAGV is unavailable.

**Can a pipe tolerate SAGV?** Version 9 to 11: for every enabled plane, find the lowest "highest enabled level" over all enabled planes;
that level's latency must be at
least the block time for every enabled plane. Version 12+: every enabled plane must have its SAGV level-0 watermark enabled. In all
versions an interlaced pipe, or a pipe whose state was inherited from the firmware and not yet recomputed, cannot tolerate SAGV.

**Version 9/10 control:** pcode `GEN9_PCODE_SAGV_CONTROL` (0x21): write 0x3 to enable; to disable write 0x0 repeatedly until the
reply has bit 0 set (`GEN9_SAGV_IS_DISABLED`), for up to 1 ms. Disable before a commit that cannot tolerate SAGV, enable after a
commit that can. An "illegal command" reply on Skylake means the firmware does not control SAGV; stop trying.

**QGV points (version 11+).** Each operating point has a memory clock and DRAM timings:

- Version 11 to 13 (not DG1): pcode `ICL_PCODE_MEM_SUBSYSYSTEM_INFO` (0xD) with sub-command 1 in bits 15:8 ("read QGV point info") and the
  point index in bits 23:16
  of the mailbox command; reply word 1: dclk ratio bits 15:0, tRP bits 23:16, tRCD
  bits 31:24; reply word 2: tRDPRE bits 7:0, tRAS bits 15:8. `dclk_MHz = round(ratio × 100 / 6)`; `tRC = tRP + tRAS`. The number of
  points comes from the memory-subsystem global info (below).
- DG1: a single point read from MCHBAR registers (`SA_PERF_STATUS`, `MC_BIOS_DATA`, `CH0_CR_TC_PRE`).
- Version 14+: registers `MTL_MEM_SS_INFO_QGV_POINT_LOW(point)` = 0x45710 + 8 × point and `_HIGH(point)` = 0x45714 + 8 × point (dclk
  ratio, tRP, tRCD in the low word; tRDPRE, tRAS in the high word; field positions in the companion).
- Alder Lake-S+ PSF points: sub-command 2 in bits 15:8 ("read PSF GV info"): up to 3 points, one byte each: clock ratio; bandwidth
  `= round(64 × clk × 100 / 6)`.

**Bandwidth table.** Parameters: SoC limit `deprogbwlimit` (GB/s) and `derating` (%): Ice Lake/JSL/EHL 25/10; Tiger Lake, DG1
34/10; Rocket Lake 20/10; Alder Lake-S, Meteor Lake, Lunar Lake 38/10; Alder Lake-P 38/20; Battlemage 53/30 (53/45 with ECC GDDR);
Panther Lake, Nova Lake 65/10; Wildcat Lake 22/10. Display parameters `deburst` / `displayrtids`: version 11 and Rocket Lake
8 / 128; version 12/13 16 / 256; version 14+ 32 / 256. Memory-type parameters (burst length `t_bl`, maximum channels, channel width,
de-interleave):

| Version | DDR4 | DDR5 | LPDDR4 / LPDDR5 |
|---|---|---|---|
| 11 | t_bl 4; maximum channels 1 | t_bl 8 | t_bl 8 |
| 12/13 | t_bl 4 (8 if the platform still supports Y-tiling), 2 channels, width 64, de-interleave 2 (1) | t_bl 8 (16), 4 channels, width 32, de-interleave 2 (1) | t_bl 16, 8 channels, width 16, de-interleave 4 (2); Rocket Lake LPDDR4: t_bl 8, 4 channels, width 32, de-interleave 2 |
| 14+ | t_bl 4, 2 channels, width 64, de-interleave 2 | t_bl 8, 4 channels, width 32, de-interleave 2 | t_bl 16, 8 channels (16 on version 35, Wa_16030862157), width 16, de-interleave 4; GDDR: width 32 |

Version 12+ algorithm (version 11 differs only in the caps: `maxdebw = min(limit × 1000, dclk_max × 16 × 6 / 10)`, de-interleave =
`ceil(channels / (Y-tile ? 4 : 2))`, and plane counts `(ipqdepth − clpchgroup) / clpchgroup + 1`):

1. `channels` = populated channels (×2 for LPDDR4/5 before version 14), then capped at the maximum; if fewer than the maximum,
   halve the de-interleave (minimum 1).
2. `peakbw = channels × (width / 8) × dclk_max` (MB/s); `maxdebw = min(limit × 1000, peakbw × 60 / 100)`.
3. `ipqdepth = min(16, displayrtids / channels)`; `clperchgroup = 4 × max(8 / channels, 1) × deinterleave`.
4. For group i = 0..5: `clpchgroup = (deburst × deinterleave / channels) << i`; the *next* group's plane limit is
   `(ipqdepth − clpchgroup) / clpchgroup` when `clpchgroup < clperchgroup`, else 0 (group 0 has no limit). For each QGV point:
   `ct = max(tRC, tRP + tRCD + (clpchgroup − 1) × t_bl + tRDPRE)`; `bw = dclk × clpchgroup × 32 × channels / ct`;
   `derated = min(maxdebw, bw × (100 − derating) / 100)`.
5. Per-point peak bandwidth `= channels × (width / 8) × dclk`. Version 30+ appends one synthetic point when there are 2 to 7 real points:
   peak and derated bandwidth 20000 MB/s for every group.
6. DG2: one point, 50000 MB/s (38000 on DG2-G11) regardless of plane count. Battlemage: per point
   `min(maxdebw, (100 − derating) × peak / 100)`.

The bandwidth available for a configuration with N active planes at point p is the `derated` value of the last group (highest i)
whose plane limit is ≥ N (version 12+), or of the first group whose limit is ≤ N (version 11).

**Required data rate:** the sum over all planes of `pixel_rate × cpp` (in bytes/ms → MB/s after dividing by 1000), +5 % when the
IOMMU is active on version 13+.

**Choosing points.** Version 11 to 13: build a mask of allowed QGV points (those whose bandwidth ≥ required) and PSF points
likewise; fail the configuration if no point fits. If SAGV cannot be tolerated, restrict to the single point with the highest
bandwidth. Tell pcode with `ICL_PCODE_SAGV_DE_MEM_SS_CONFIG` (0xE): data = *disallowed* QGV points in bits 7:0 and disallowed PSF
points in bits 10:8; repeat (up to 1 ms) until the reply shows "safe" (0) in both its QGV field (bits 1:0) and PSF field
(bits 3:2); 1 means "poll again", 2 "rejected". Apply the union of old and new restrictions
before the plane update and the new restriction alone after it. Version 14+: no pcode; choose the fitting point with the lowest
bandwidth and report its peak bandwidth / 100 through PM demand (0xFFFF if SAGV must be blocked).

DRAM information. Needed inputs: memory type, channel count, whether memory is symmetric, 16 GB DIMM presence, and the number of QGV/PSF
points.
Version 9/10 reads MCHBAR channel registers; version 11 to 13 uses pcode 0xD sub-command 0 ("read global info": DDR type,
channel count, QGV point count, PSF point count); version 14+ reads `MTL_MEM_SS_INFO_GLOBAL` (0x45700: DDR type bits 3:0, populated
channels bits 7:4, enabled QGV points bits 11:8; version 35 also bit 12 "ECC impacts display bandwidth"). The MCHBAR registers are
read through the GPU BAR 0 mirror at 0x140000 + offset (`intel_dram.c`, `linux/include/drm/intel/mchbar_regs.h`):

| Source | Register (BAR 0 offset) | Decode |
|---|---|---|
| Version 9 (not Broxton/Gemini Lake) memory type | `SKL_MAD_INTER_CHANNEL` 0x145000 | [1:0]: 0 DDR4, 1 DDR3, 2 LPDDR3, 3 LPDDR4 |
| Version 9 and 11 channel 0 / 1 DIMMs | `SKL_MAD_DIMM_CH0` 0x14500C, `SKL_MAD_DIMM_CH1` 0x145010 | two DIMMs per register, "L" and "S". Version 9: L size [5:0], L width [9:8], L ranks [10]; S size [21:16], S width [25:24], S ranks [26]. Version 11: L size [6:0], L width [8:7], L ranks [10:9]; S size [22:16], S width [25:24], S ranks [27:26]. Size in units of 8 Gb (version 11: 4 Gb) for the whole DIMM; width 0/1/2 = x8/x16/x32; ranks = field + 1. Size 0 = no DIMM. |
| Broxton / Gemini Lake | `BXT_D_CR_DRP0_DUNIT(n)`, n = 8..11, at 0x141000 + 0x200 × (n − 8) | a value of 0xFFFFFFFF means the channel is absent; ranks [1:0] (1 single, 3 dual); width [5:4] (x8 << field); size per device [8:6]: 0 4 Gb, 1 6, 2 8, 3 12, 4 16; type [24:22]: 0 DDR3, 1 LPDDR3, 2 LPDDR4, 4 DDR4 |
| Version 12-13 pcode global info type | pcode 0xD, PARAM1 0, DATA0 [3:0] | 0 DDR4, 1 DDR5, 2 LPDDR5, 3 LPDDR4, 4 DDR3, 5 LPDDR3 (version 11: 0 DDR4, 1 DDR3, 2 LPDDR3, 3 LPDDR4); [7:4] channels, [11:8] QGV points, [13:12] PSF GV points |
| Version 14+ type | `MTL_MEM_SS_INFO_GLOBAL` [3:0] | as version 12, plus 8 GDDR and 9 GDDR with ECC (discrete); on version 35 a channel count of 15 means 16 (Wa_16030862157) |

Derived values (versions 9 and 11, which read the DIMM registers): a channel is populated when either DIMM has a non-zero size;
the channel has 2 ranks if either DIMM has 2 ranks or both have 1, else 1. Devices per DIMM = ranks × 64 / width; a DIMM is "16 Gb"
when size / devices ≥ 16, and the system has 16 Gb DIMMs if any channel has one; if the DIMM registers cannot be decoded (no populated
channel, no rank information) assume 16 Gb DIMMs are present (the 16 GB DIMM latency adjustment of 12.9.2; version 9 Skylake-class and
version 11 only). Memory is symmetric
when both channels decode identically and, within channel 0, the S DIMM is absent or identical to the L DIMM (used by the version 9
IPC rule of 12.9.2). DG2 reads no DRAM information.

#### 12.9.5 DBUF slices, allocation and MBUS

The data buffer is divided into slices (`DBUF_CTL_S1..S4` at 0x45008, 0x44FE8, 0x44300, 0x44304): version 9/10 one slice (Skylake family
892 usable blocks, Broxton 508, Gemini Lake 1020; 4 blocks
of each are reserved for the bypass path), version 11/12 two slices of 1024, version 13+ four slices of 1024.
Slice control: bit 31 power request, bit 30 power state (after changing the request wait 10 µs, then the state bit must
equal the request),
bits 23:19 tracker state service (set to 8 at init on version 12+, see 7.1), bits 18:16 minimum tracker state service (version 13+;
bits 20:16 on version 35).

**Slice assignment.** Which slices each pipe uses depends only on the set of active pipes (and, where MBUS joining exists, whether
the buses are joined). Version 9/10: every active pipe uses S1.

**Version 11 (Ice Lake, Jasper/Elkhart Lake)**

| Active pipes | MBUS joined | Pipe A | Pipe B | Pipe C | Pipe D |
|---|---|---|---|---|---|
| A | no | S1 |  |  |  |
| B | no |  | S1 |  |  |
| AB | no | S1 | S2 |  |  |
| C | no |  |  | S2 |  |
| AC | no | S1 |  | S2 |  |
| BC | no |  | S1 | S2 |  |
| ABC | no | S1 | S1 | S2 |  |

**Version 12 (Tiger Lake, Rocket Lake, DG1, Alder Lake-S)**

| Active pipes | MBUS joined | Pipe A | Pipe B | Pipe C | Pipe D |
|---|---|---|---|---|---|
| A | no | S1+S2 |  |  |  |
| B | no |  | S1+S2 |  |  |
| AB | no | S2 | S1 |  |  |
| C | no |  |  | S2+S1 |  |
| AC | no | S1 |  | S2 |  |
| BC | no |  | S1 | S2 |  |
| ABC | no | S1 | S1 | S2 |  |
| D | no |  |  |  | S2+S1 |
| AD | no | S1 |  |  | S2 |
| BD | no |  | S1 |  | S2 |
| ABD | no | S1 | S1 |  | S2 |
| CD | no |  |  | S1 | S2 |
| ACD | no | S1 |  | S2 | S2 |
| BCD | no |  | S1 | S2 | S2 |
| ABCD | no | S1 | S1 | S2 | S2 |

**Version 13+ except DG2 (Alder Lake-P and later)**

| Active pipes | MBUS joined | Pipe A | Pipe B | Pipe C | Pipe D |
|---|---|---|---|---|---|
| A | yes | S1+S2+S3+S4 |  |  |  |
| B | yes |  | S1+S2+S3+S4 |  |  |
| A | no | S1+S2 |  |  |  |
| B | no |  | S3+S4 |  |  |
| AB | no | S1+S2 | S3+S4 |  |  |
| C | no |  |  | S3+S4 |  |
| AC | no | S1+S2 |  | S3+S4 |  |
| BC | no |  | S3+S4 | S3+S4 |  |
| ABC | no | S1+S2 | S3+S4 | S3+S4 |  |
| D | no |  |  |  | S1+S2 |
| AD | no | S1+S2 |  |  | S1+S2 |
| BD | no |  | S3+S4 |  | S1+S2 |
| ABD | no | S1+S2 | S3+S4 |  | S1+S2 |
| CD | no |  |  | S3+S4 | S1+S2 |
| ACD | no | S1+S2 |  | S3+S4 | S1+S2 |
| BCD | no |  | S3+S4 | S3+S4 | S1+S2 |
| ABCD | no | S1+S2 | S3+S4 | S3+S4 | S1+S2 |

**DG2**

| Active pipes | MBUS joined | Pipe A | Pipe B | Pipe C | Pipe D |
|---|---|---|---|---|---|
| A | no | S1+S2 |  |  |  |
| B | no |  | S1+S2 |  |  |
| AB | no | S1 | S2 |  |  |
| C | no |  |  | S3+S4 |  |
| AC | no | S1+S2 |  | S3+S4 |  |
| BC | no |  | S1+S2 | S3+S4 |  |
| ABC | no | S1 | S2 | S3+S4 |  |
| D | no |  |  |  | S3+S4 |
| AD | no | S1+S2 |  |  | S3+S4 |
| BD | no |  | S1+S2 |  | S3+S4 |
| ABD | no | S1 | S2 |  | S3+S4 |
| CD | no |  |  | S3 | S4 |
| ACD | no | S1+S2 |  | S3 | S4 |
| BCD | no |  | S1+S2 | S3 | S4 |
| ABCD | no | S1 | S2 | S3 | S4 |

MBUS joining (version 13+ except DG2) is used when exactly one of pipe A or pipe B is active: that pipe then gets all four slices.

**Pipe allocation.** Pipes sharing the same slice set divide that range in proportion to their weights (weight = the pipe's
horizontal active size), ordered by pipe: `start = range × weight_before / weight_total`, `end = range × (weight_before + own) /
weight_total`, offset by the first block of the lowest slice in the set. The DBUF is addressed per MBUS: when the buses are not
joined, slices S3/S4 form a separate address space, so plane buffer values for pipes on S3/S4 are relative to the start of S3
(subtract `2 × slice_size`).

**Plane allocation inside the pipe range:**

1. Reserve the cursor allocation at the end.
2. Find the highest level at which the sum of all planes' minimum allocations fits in the rest; fail the configuration if not even
   level 0 fits.
3. Give every plane its minimum for that level, then distribute the remaining blocks in proportion to each plane's relative data
   rate (`width × height × cpp` of the source after scaling ratio, per colour plane), each share rounded up and clamped to what is
   left. Planes are packed in plane-id order starting at the range start. On version 9/10 a planar-YUV plane gets two ranges, the Y range
   allocated first and the UV range
   after it (which of `PLANE_BUF_CFG` / `PLANE_NV12_BUF_CFG` takes which range: see 12.2); on version 11+ the Y plane is
   a separate hardware plane linked to the UV plane (12.2).
4. Disable every higher level whose `min_alloc` exceeds the plane's final size (on version 9/10 also levels whose block count
   exceeds it). A disabled level above 0 is still written with the blocks, lines and ignore-lines flag of the level below
   it (enable bit clear) on the platforms that need this workaround (the reference driver does this on all platforms; it is required on
   Ice Lake, Elkhart Lake, Tiger Lake and Alder
   Lake by several workarounds because PSR and other units still read the disabled registers).
5. Apply the same size check to the transition and SAGV watermarks.

**Update order.** When allocations of several pipes change in one commit, a pipe may only be updated when its new range does not
overlap the still-current range of any other pipe; update pipes in an order that satisfies this, waiting one vblank after each pipe
whose allocation shrank or moved before using the freed blocks. Slices that become needed are powered on before the plane update;
slices no longer needed are powered off after the vblank following it.

**MBUS registers.**

- `MBUS_CTL` 0x4438C: bit 31 join; bit 30 hashing mode (0 = 2x2, 1 = 1x4); bits 28:26 the pipe the joined bus serves (7 = none);
  bits 15:13 (16:13 on version 35) translation throttle minimum (version 20+).
- `PIPE_MBUS_DBOX_CTL(pipe)` 0x7003C + 0x1000 × pipe: bits 24:20 back-to-back transactions maximum, 19:17 back-to-back delay, 16
  regulate enable (all version 12+); 15:14 BW credits; 12:8 B credits; 7:5 I credits; 3:0 A credits.

DBOX values per pipe (written for every active pipe whenever the active pipe set or the join state changes):

| Field | Version 11 | Version 12 (and 13 other than ADL-P) | Alder Lake-P | Version 14+ |
|---|---|---|---|---|
| A credits | 2 | 2 | 4, or 6 when joined (Wa_22010947358; else 2) | 8, or 12 when joined |
| B credits | 8 | 12 | 8 | 10 |
| BW credits | 1 | 2 | 2 | version 14.00 only: 8-credit setting when the pipe is the only active one of its bank (A/D or B/C), else 4-credit setting; other versions leave the field 0 |
| I credits | 0 | 0 | 0 | 2 |
| B2B max / delay / regulate | none | 16 / 1 / on | 16 / 1 / on | 16 / 1 / on |

Joining: to join, before the plane/DDB update write `MBUS_CTL` = join | 1x4 hashing | pipe select = the single pipe if it stays
active across the commit without a modeset (else none), then update DBOX credits and the tracker values. To un-join, after the DDB
update write the tracker and DBOX values, then `MBUS_CTL` = 2x2 hashing, no join, and wait for the next vblank of the pipe.

**MDCLK/CDCLK ratio (version 20+).** With `ratio = ceil(mdclk / cdclk)` (mdclk is the CD2X divider input, 12.8): write
`ratio − 1` to the translation throttle minimum field of `MBUS_CTL`, and `(ratio × (joined ? 2 : 1)) − 1` to the minimum tracker
state service field of every slice. Update before a CDCLK increase and after a decrease.

#### 12.9.6 Package C-state latency (version 20+)

`LNL_PKG_C_LATENCY` 0x46460: bits 12:0 latency, bits 28:16 added wake time. Latency = the
highest usable watermark level's latency (levels ≥ 1), rounded up to a multiple of the longest line time (µs) of the active pipes; if
VRR is enabled on any pipe or there is no usable latency, write all ones (0x1FFF) to the latency field (deep package C-states are then
not limited by display) with added wake time 0. With the flip queue in use the added wake time is the DMC's flip-queue execution time;
on version 20 and 30 it is folded into the latency field instead.

**ABOX credits (version 11 to 13 except Alder Lake-P).** At display core initialisation write, in every ABOX instance present
(ABOX0 `MBUS_ABOX_CTL` 0x45038, ABOX1 0x45048, ABOX2 0x4504C): BT credit pool 1 [4:0] = 16, BT credit pool 2 [12:8] = 16, B
credit [19:16] = 1, BW credit [21:20] = 1 (read-modify-write of those fields only). Instances: Ice Lake class and Rocket Lake ABOX0;
Tiger Lake, DG1 and Alder Lake-S ABOX0, ABOX1 and ABOX2; DG2 ABOX0 and ABOX1.

**BW buddy (version 12+ integrated parts and DG1).** Two instances (`BW_BUDDY_CTL` 0x45130 / 0x45140, `BW_BUDDY_PAGE_MASK` 0x45134 /
0x45144), one per ABOX in the platform's ABOX mask. Choose the page mask from the memory type and channel count:

| Channels | Memory | Page mask | Page mask on Alder Lake-S and Rocket Lake A0 (Wa_1409767108) |
|---|---|---|---|
| 1 | DDR4, DDR5 | 0xF | 0x1 |
| 1 | LPDDR4, LPDDR5 | not listed | 0x1 |
| 2 | LPDDR4, LPDDR5 | 0x1C | 0x3 |
| 2 | DDR4 | 0x1F | 0x3 |
| 2 | DDR5 | 0x1E | 0x3 |
| 4 | LPDDR4, LPDDR5 | 0x38 | not listed |

Write the mask to each instance's `BW_BUDDY_PAGE_MASK`; on version 12 also set the TLB request timer [21:16] of `BW_BUDDY_CTL` to 8
(Wa_22010178259). For a configuration not in the table, set `BW_BUDDY_DISABLE` (bit 31) in each `BW_BUDDY_CTL` (only below version
20; from version 20 nothing is written).


### 12.10 Display Stream Compression (DSC) and joiners

#### 12.10.1 Engines and where they live

Each DSC engine ("VDSC") compresses one stream of vertical slices at one pixel per CD clock. Availability: version 11+ where the
device's DSC fuse is not set (1.4). On version 11 the eDP and DSI transcoders use the transcoder-level engines (DSC A and C:
`DSS_CTL1/2` 0x67400/0x67404, PPS at `DSCA_PPS(n)` 0x6B200 + 4n and `DSCC_PPS(n)` 0x6BA00 + 4n, RC registers in the same blocks)
in the power well that also contains the eDP transcoder (the "VDSC PW2" domain); pipe A has no engine and transcoder A cannot use
DSC. Pipes B, C (and on version 12+ every pipe, for every transcoder) use the per-pipe engines: `ICL_PIPE_DSS_CTL1/2(pipe)`
0x78000/0x78004 + 0x200 x pipe (pipe A at 0x78000, B at 0x78200), engine 0 PPS at 0x78070 + 0x200 x pipe + 4n, engine 1 PPS at
0x78170 + ..., on Battlemage a third engine `BMG_DSC2_PPS` at 0x78870 + 0x100 x pipe + 4n. The per-pipe engines are in the pipe's
power well, except pipe A on version 12 (not Rocket Lake), which needs the VDSC PW2 domain (15.1). Version 20+: `LNL_DSC0/1_SU_
PARAMETER_SET_0` (0x78064/0x78164 + 0x200 x pipe) for PSR2 selective-update early transport (12.11).

Engines per pipe: 1 (one slice per pipe), 2 (2 or 4 slices per pipe, two slices per engine), 3 (Battlemage only, 3 slices per pipe,
only with the 4-pipe ultra joiner). The slice count per line = pipes x engines per pipe x slices per engine; it must be one the sink
supports, must divide the active width, and must be at least the minimum (below). With joined pipes at least 2 slices per pipe are
needed (the joiner requires the small joiner of 12.10.4).

Source limits: DSC input 8 to 10 bpc on version 11, 8 to 12 bpc on version 12+; compressed bpp at least 8 and at most 23 (below
version 13) or 27 (13+); below version 13 the compressed bpp must be one of 6, 8, 10, 12, 15 (the VESA table values); version 14+
allows fractional bpp in steps of 1/16 x (the sink's increment); DSC version 1.1 below version 14 and 1.2 from 14 (minimum of source
and sink); native 4:2:0 from version 14 (4:2:2 not used); DSC over MST from version 12; output 4:2:0 from version 11.

Bandwidth limits on the compressed bpp:

- small joiner RAM: bpp <= RAM bits / hdisplay x number of joined pipes, RAM = 6144 x 8 (version 10), 7680 x 8 (11-12), 17280 x 8
  (13+) bits;
- big joiner interface: bpp <= max CDCLK x 2 x interface bits / (mode clock with FEC overhead) x (joined pipes / 2), interface bits 24
  below version 14, 36 from 14;
- ultra joiner (4 pipes): bpp <= 4 x 72 x 512 / hdisplay.

Minimum slice count (DP): for eDP the panel's maximum slice count. Otherwise ceil(mode clock / sink slice throughput), raised to 2
when the mode clock is at least 85 % of the maximum CD clock, and to ceil(hdisplay / sink maximum slice width); a branch device's
overall throughput and maximum line width are hard limits.

CD clock with DSC (12.8.1): pixel rate with slice "bubbles" = pixel rate x (htotal + 14 x slices per line) / htotal; minimum CD clock =
that / number of engines in use (all pipes); with a joiner also >= ceil(compressed bpp) x bubble-adjusted (FEC-adjusted) clock / (2 x
interface bits). Watermark prefill (12.9.3): DSC adds 1.5 lines.

#### 12.10.2 Picture parameters

The engine is programmed with the standard VESA DSC picture parameter set (PPS) in register form, plus the RC tables:

| Register | Contents |
|---|---|
| PPS0 | version major [3:0] = 1, minor [7:4], bpc [11:8], line buffer depth [15:12], block prediction bit 16, colour-space conversion (RGB) bit 17, simple 4:2:2 bit 18, VBR bit 19, alternate ICH selection bit 20 (set for DSC 1.2), native 4:2:0 bit 22, native 4:2:2 bit 23 |
| PPS1 | compressed bits per pixel in 1/16 bpp [9:0] (doubled for native 4:2:0) |
| PPS2 | picture height [15:0], picture width per engine (pic_width / total engines) [31:16] |
| PPS3 | slice height [15:0], slice width [31:16] |
| PPS4 | initial transmit delay [9:0], initial decode delay [31:16] |
| PPS5 | scale increment interval [15:0], scale decrement interval [27:16] |
| PPS6 | initial scale value [5:0], first-line BPG offset [12:8], flatness min QP [20:16], flatness max QP [28:24] |
| PPS7 | slice BPG offset [15:0], non-first-line BPG offset [31:16] |
| PPS8 | final offset [15:0], initial offset [31:16] |
| PPS9 | RC model size [15:0] (8192), RC edge factor [19:16] (6) |
| PPS10 | quant increment limit 0 [4:0], limit 1 [12:8], target offset high [19:16] (3), target offset low [23:20] (3) |
| PPS16 | slice chunk size [15:0], slices per line per engine [18:16], slice rows per frame [31:20] |
| PPS17 (version 14+) | second-line BPG offset [31:27] |
| PPS18 (version 14+) | second-line offset adjust [15:0], non-second-line BPG offset [31:16] |

`RC_BUF_THRESH_0/_UDW/_1/_UDW` (4 registers) hold the 14 thresholds (value / 64) one byte each, threshold i in byte i mod 4 of
register i / 4. `RC_RANGE_PARAMETERS_0..3` and their `_UDW` (8 registers) hold the 15 ranges, two per register (range i in half
i mod 2 of register i / 2), each half = min QP [4:0] | max QP [9:5] | BPG offset (6-bit two's complement) [15:10]. Write every
register to each engine in use on the pipe (DSC0 and DSC1, and DSC2 on Battlemage; on version 11 eDP/DSI: DSC A and DSC C).

#### 12.10.3 Computing the parameters

Inputs: active width and height, slice count (12.10.1), bpc (pipe bpp / 3, at least 8), compressed bpp, output format.

- slice width = ceil(width / slices per line); slice height (DP) = the smallest even divisor of the active height from 108 upwards,
  else 2; DSI and eDP may take it from the VBT (8.6). Checks: RGB/4:4:4: slice height <= 4095 and slice width x height >= 15000;
  4:2:0: even width and height, height <= 4094, product >= 30000.
- convert RGB = output is RGB; native 4:2:0 on version 14+ for 4:2:0 output (bpp doubled in the PPS); line buffer depth = min(13,
  sink's depth) (DP), from VBT (DSI); block prediction as the sink allows; RC model size 8192; mux word size 48 (bpc <= 10) or 64.
- RC thresholds: the 14 standard values (companion `DisplaySkylakeAndLater.DscTables.md` section 2).
- Rate-control set:
  - Version 13+ (except DSI panels with DSC 1.1): computed. first-line BPG offset = 12 + 9 x min(34, slice height - 8) / 100 for
    slice height >= 8, else 2 x (slice height - 1), clamped to [0, 3 x (3 x bpc + (RGB ? 0 : 2)) - 3 x bpp]; initial offset =
    2048 (bpp >= 12), 5632 - ceil((bpp - 10) x 3584 / 2) (10 <= bpp < 12), 6144 - ceil((bpp - 8) x 512 / 2) (8 <= bpp < 10), else
    6144 (integer bpp); initial transmit delay = ceil(8192 / (2 x bpp)); flatness min/max QP = 3 / 12 plus 2 x (bpc - 8); quant
    limits 0 and 1 = 11 + 2 x (bpc - 8); per range: min and max QP from the QP tables (companion section 1) and BPG offset
    interpolated between anchor sets (4:4:4 anchors at 6, 8, 12, 15 bpp; native 4:2:0 at 8, 10, 12, 16 bpp, i.e. 4, 5, 6, 8 target
    bpp): offset = low + ceil((high - low) x (bpp - bpp_low) / (bpp_high - bpp_low)). Native 4:2:0 also: second-line BPG offset = 12
    (or 2 x (slice height - 1) below 8), second-line offset adjust = 512, non-second-line BPG offset = ceil((second-line offset << 11)
    / (slice height - 1)). The anchor offset lists are: 4:4:4 6 bpp: 0, -2, -2, -4, -6, -6, -8, -8, -8, -10, -10, -12, -12, -12,
    -12; 8 and 12 bpp: 2, 0, 0, -2, -4, -6, -8, -8, -8, -10, -10, -10, -12, -12, -12; 15 bpp: 10, 8, 6, 4, 2, 0, -2, -4, -6, -8,
    -10, -10, -12, -12, -12. 4:2:0 4 bpp: 2, 0, 0, -2, -4, -6, -8, -8, -8, -10, -10, -12, -12, -12, -12; 5 and 6 bpp: as 4:4:4 8 bpp;
    8 bpp: as 4:4:4 15 bpp.
  - Below version 13 (and DSI DSC 1.1 panels): look up the recommended set for (bpp, bpc): the "pre-SCR" DSC 1.1 table for 8 or 12
    bpp at 8/10/12 bpc, else the DSC 1.2 4:4:4 table (companion sections 3 and 4).
- initial scale value = 8 x rc_model_size / (rc_model_size - initial offset) (U3.3).
- Derived (VESA DSC 1.2 formulas, as the DRM helper computes them): groups per line = ceil(slice width (halved for native 4:2:0/4:2:2)
  / 3); slice chunk size = ceil(slice width (halved likewise) x bpp_x16 / 128) bytes; extra mux bits = 3 x (mux word + 4 x bpc + 4 -
  2) for RGB, 3 x mux word + (4 x bpc + 4) + 2 x 4 x bpc - 2 for YCbCr 4:4:4/4:2:0 (4 x mux word + (4 x bpc + 4) + 3 x 4 x bpc - 2 for
  native 4:2:2), then decreased until (8 x chunk size x slice height - extra) is a multiple of the mux word; if groups per line <
  initial scale - 8 then initial scale = groups per line + 8; scale decrement interval = groups per line / (initial scale - 8) (or
  4095 when initial scale <= 8); final offset = model size - (initial xmit delay x bpp_x16 + 8) / 16 + extra (must be < model
  size); final scale = 8 x model size / (model size - final offset); non-first-line BPG offset = ceil((first-line offset << 11) /
  (slice height - 1)) (0 for height 1); slice BPG offset = ceil(((model size - initial offset + extra) << 11) / (groups per line x
  slice height)); scale increment interval = final offset x 2048 / ((nfl + slice BPG offset) x (final scale - 9)) when final scale >
  9, else 0; rbs_min = model size - initial offset + ceil(initial xmit delay x bpp_x16 / 16) + groups per line x first-line offset;
  hrd delay = ceil(rbs_min x 16 / bpp_x16); initial decode delay = hrd delay - initial xmit delay.

#### 12.10.4 Enabling DSC and the joiners

`DSS_CTL1` / `ICL_PIPE_DSS_CTL1`: bit 30 joiner enable (small joiner: two engines share the pipe), bit 31 splitter (eDP MSO,
12.5.2), [19:16] overlap pixels, bit 24 dual-link interleave (DSI), [11:0] left dual-link buffer depth; per-pipe register only: bit 29
big joiner enable, bit 28 primary big joiner, bit 27 VGA centring, [26:25] splitter configuration (2 or 4 segments), bit 23 ultra
joiner enable, bit 22 primary ultra joiner, bit 21 uncompressed joiner primary, bit 20 uncompressed joiner secondary. `DSS_CTL2`:
bit 31 engine 0 enable, bit 15 engine 1, bit 30 engine 2 (Battlemage), bit 23 "small joiner with 3 engines", [11:0] right dual-link
buffer depth.

Joined pipes: 2 pipes ("big joiner", version 11+ with DSC; on version 11 not on port A; on version 13+ also without DSC, the
uncompressed joiner) or 4 pipes (ultra joiner, discrete version 14 parts, i.e. Battlemage; always with DSC); not on display version
30.02 (Wildcat Lake); not with eDP MSO; on eDP only if the VBT allows it. The pipes must be consecutive. Each pipe handles at most
5120 (6144 on version 30+) active pixels; the maximum dot clock per pipe is ppc x maximum CD clock (version 30.02 at most 937500 kHz,
other 30+ 1350000 kHz uncompressed) and multiplies by the number of joined pipes. The primary pipe (lowest) owns the transcoder; each
secondary pipe gets the same timings and its own planes for its horizontal slice of the picture.

Enable order (after the encoder pre-enable, before the pipe source size and the transcoder timings, per joined pipe): write all PPS and
RC registers; `DSS_CTL2` = engine 0 enable (+ engine 1 and `DSS_CTL1` joiner enable with two engines; + engine 2 and the 3-engine bit
with three); `DSS_CTL1` |= big joiner enable (and primary on the primary pipe) and ultra joiner enable (on every pipe of an ultra
joined set, and primary ultra on the first pipe) when pipes are joined. Without DSC but joined (version 13+): `ICL_PIPE_DSS_CTL1` =
uncompressed joiner primary or secondary. Disable: write 0 to both registers after the transcoder is off. Sink side (DP): set the
sink's DSC enable (DPCD 0x160) before link training; DSC on an external DP port (not eDP) needs FEC (12.5.2), so it needs a source
with FEC: version 12+, or version 11
on ports other than A and not over MST; after training send the PPS to the sink as a PPS SDP (12.16.6) with header bytes 0x00, 0x10
(type), 0x7F, 0x00 and the 128-byte VESA PPS; DSI sends it with the DSI PPS and compression-mode commands (12.15).

### 12.11 Panel Self Refresh, Panel Replay and ALPM

PSR lets an eDP panel with its own frame buffer refresh itself while the source stops sending (PSR1), or update only changed lines
(PSR2 "selective update", SU). Panel Replay (DP 2.x / eDP 1.5) is the newer form, also on external DP. ALPM (advanced link power
management) is the link sleep/wake protocol under PSR2 and Panel Replay on eDP, and on version 20+ also under "link off between
frames" (LOBF) without PSR.

#### 12.11.1 Where it is available

- PSR registers are per transcoder (`EDP_PSR_CTL` 0x60800, `EDP_PSR2_CTL` 0x60900 and the rest at the transcoder stride; the eDP
  transcoder's copy at 0x6F800). Below version 12 only port A on the eDP transcoder is used; version 12+ any transcoder.
- PSR (PSR1/PSR2) only on eDP and only where the device has PSR. PSR2 only on transcoders: eDP (version 9-11), A (version 12, 13
  except ADL-P), A or B (ADL-P and version 14+). Not on Jasper/Elkhart Lake (eDP 1.3 panels), not on ADL-P A-steps, not with DSC below
  version 14 except ADL-P, not with VRR on ADL-P A-steps, not with pipe CRC. Without selective fetch (12.11.4) the mode must fit
  3640 x 2304 at 24 bpp (version 9), 4096 x 2304 at 24 bpp (10-11), 5120 x 3200 at 30 bpp (12-14); version 20+ has no limit (bpp up to
  the pipe bpp).
- Panel Replay: source support on DG2 and version 14+ for non-eDP DP, and version 20+ also on eDP (pipes A/B only, not with UHBR,
  not with HDCP); selective update with Panel Replay from version 14; Panel Replay with DSC only if the sink says so (and with SU only
  if the sink supports DSC with SU).
- No PSR while VRR is enabled (12.12) in the reference driver.

Interrupts: version 12+: per transcoder `TRANS_PSR_IMR`/`TRANS_PSR_IIR` (0x60814/0x60818 at transcoder stride): bit 0 pre-entry, bit 1
post-exit, bit 2 error; they are reported through the DE misc interrupt (14). Below version 12: `EDP_PSR_IMR`/`EDP_PSR_IIR`
(0x64834/0x64838) with 3 bits per transcoder (bits 8 + 8 x n: pre-entry, post-exit, error). Unmask the error bit (and the other two
for debugging). On an error: mask it, disable PSR and keep it off. After a post-exit `PSR_EVENT` (0x60848) holds the exit reason
(write the read value back to clear).

#### 12.11.2 Sink capabilities and setup

Read the sink's PSR capability (DPCD 0x070 version, 0x071 capabilities), the synchronisation latency (DPCD 0x2009 [3:0]; assume 8
if unreadable), the PSR setup time (0x071 [3:1]), the SU granularity (if 0x071 bit 5 "granularity required": X at 0x072 (16-bit, 0 ->
4), Y at 0x074 (0 -> 1); otherwise X = Y = 4), ALPM capabilities (0x02E), and for Panel Replay its capability block. The setup time in
lines must fit in vblank - 1 lines; version 20+ may instead use one "entry setup frame" (the sink is told to capture the frame first).

Sink enable (before the source): ALPM (DPCD 0x116 = enable | lock-error IRQ_HPD enable, | AUX-less mode for Panel Replay or AUX-less
LOBF) when PSR2 or Panel Replay on eDP, or LOBF. PSR: `DP_PSR_EN_CFG` (0x170) written first without and then with the enable bit:
PSR2 -> "PSR2 enable" and "IRQ_HPD with CRC errors"; PSR1 -> "main link active" if link standby is used and CRC verification;
"SU region scanline capture" when the SDP-prior-scanline indication is used; "SU region early transport" when enabled; "frame
capture" when entry setup frames are used. Panel Replay: `PANEL_REPLAY_CONFIG` (0x1B0) = enable, VSC SDP CRC, unrecoverable-error,
RFB-storage-error and active-frame-CRC-error reporting (+ SU enable, + SU region early transport), second byte CRC verification (+
scanline capture); `PANEL_REPLAY_CONFIG3` (0x11A) = Adaptive-Sync SDP setup time T1. eDP: then write `DP_SET_POWER` = D0.

#### 12.11.3 Source programming

Common enable (after the pipe is running and has planes): `EDP_PSR_DEBUG` (0x60860) mask = HPD (below version 20, or on eDP), on eDP
also MEMUP, LPSP, MAX_SLEEP (below 20) and DISP_REG_WRITE (versions 9-10); unmask the PSR interrupts; on hardware with both HW
tracking and selective fetch (version 12-13 except where HW tracking was removed) set `CHICKEN_PAR1_1` (0x42080) bit 1 "ignore PSR2 HW
tracking" when selective fetch is used, clear it otherwise. Workarounds (16):
- `GEN8_CHICKEN_DCPR_1` (0x46430) "latency reporting removed" for the pipe (pipe A bit 23, B 24, C 25, D 31): set on version 11-14 when
  a watermark level had to be disabled, and on version 12 when vblank start differs from vdisplay; cleared on disable.
- PSR2 on version 9: `CHICKEN_TRANS` (0x420C0/4/8, eDP 0x420CC, D 0x420D8; version 14+ at 0x604E0 + transcoder stride) bits 12
  "VSC programmable header" and 15 "add vertical line count".
- PSR2 (not Panel Replay) on ADL-P and MTL A0-B0: `CHICKEN_TRANS` bit 18 "1-based X granularity" (Wa_16014451276); MTL A0-B0:
  `MTL_CLKGATE_DIS_TRANS` (0x604E8 + stride) bit 7 DMASC gating disable; ADL-P: `CLKGATE_DIS_MISC` (0x46534) bit 21 (Wa_16012604467),
  undone on disable.
- Version 35 (Wa_14026643300), PSR2 without early transport: `XE3P_CHICKEN_DCPR_4` (0x454A0) bit 24 "block DC3CO in active frame".
- Version 20 and 30.00 A-step, PSR (not Panel Replay): ask the DMC to block package C-states for the pipe while PSR is enabled
  (Wa_16025596647; 8.1).
Then ALPM (12.11.5), and on version 20+ `TRANS_PUSH` (0x60A70) with "PSR/PR frame change" enable (bit 16), so a push (bit 30) is the
frame-change event.

PSR1 activation: `EDP_PSR_CTL` = enable | idle frames [3:0] = max(6, VBT idle frames, sink sync latency + 1) (at most 15) | max sleep
time [24:20] = 0x1F (below version 20) | link standby bit 27 (if used: below version 12 from the VBT "full link" flag; version 12+
never) | TP1 time [5:4] and TP2/TP3 time [9:8] from the VBT wake-up times (0 -> 0 µs, <= 100 -> 100 µs, <= 500 -> 500 µs, else 2.5
ms) | TP4 time [7:6] = 0 µs (version 11+) | TP1-then-TP3 bit 11 when source and sink support TPS3, else TP1/TP2 | CRC enable bit 10 |
entry setup frames [17:16] (version 20+); bit 29 is preserved.

PSR2 activation: `EDP_PSR_CTL` = only the entry setup frames (version 20+), else 0 (the TP3 bit must stay clear with PSR2);
`EDP_PSR2_CTL` = enable bit 31 | idle frames [3:0] (0 when DC3CO is allowed or for Wa_16025596647, else as PSR1) | SU tracking bit 30
(below version 14 except ADL-P) | Y-coordinate bit 25 (versions 10-12) | frames before SU [7:4] = max(sync latency + 1, 2), at least
entry setup frames + 1 | TP2 time [9:8] (<= 50 µs -> 3, <= 100 -> 1, <= 500 -> 0, else 2) | block count bit 28 (versions 12-14: 3
blocks when 12 lines are needed, i.e. either wake time >= 9 lines, else 2) | wake lines: version 9-11 I/O buffer wake [14:13] = 8 -
lines and fast wake [12:11] = 8 - lines; version 12-14 [15:13] and [12:10] = lines - 5; ADL-P (Wa_22012278275) maps lines 5..12 to
codes 2, 1, 0, 3, 6, 5, 4, 7; version 20+ I/O buffer wake [18:13] = lines - 5 | SU SDP scanline bit 25 (when the scanline indication
is used; same bit as the Y-coordinate bit) | SU region early transport bit 27 (version 20+). With selective fetch `PSR2_MAN_TRK_CTL`
must already be enabled (12.11.4); on version 12+ without it, write `PSR2_MAN_TRK_CTL` = 0.

Panel Replay activation (DG2, version 14+): on eDP with SU write `EDP_PSR2_CTL` = early transport bit | scanline bit (no enable);
`PSR2_MAN_TRK_CTL` |= continuous full frame; `TRANS_DP2_CTL` |= Panel Replay enable (bit 30), and bit 26 "PR tunnelling" set when
the port is a DP tunnel with bandwidth allocation supporting it (cleared otherwise).

Exit (deactivate): Panel Replay: clear `TRANS_DP2_CTL` bit 30; PSR2: clear `EDP_PSR2_CTL` enable; PSR1: clear `EDP_PSR_CTL` enable.
Then wait up to 2 s for the state field (`EDP_PSR2_STATUS` [31:28] for eDP PSR2/Panel Replay, else `EDP_PSR_STATUS` [31:29]) to read
0 (idle). Disable: exit; wait; undo the workarounds; on DG2 eDP update the PHY PSR power state (12.6.4); Panel Replay on eDP: clear
ALPM enable and LOBF enable in `ALPM_CTL`; PSR: write 0 to DPCD 0x170 and (PSR2) DPCD 0x116.

Pause (around CD clock changes and similar): exit and wait for idle the first time; resume re-activates. Before a pipe update
(vblank evasion, also from a DSB) wait up to 50 ms: PSR1 for `EDP_PSR_STATUS` state = 0; PSR2 for `EDP_PSR2_STATUS` to be below deep
sleep (bit 31 clear). The guard band of the pipe must hold the wake lines: PSR2 below version 20 the block-count lines (8 or 12),
version 20+ the I/O wake lines, Panel Replay the AUX-less wake lines, plus the set-context latency, plus 1 with the SDP-prior-scanline
indication; otherwise drop SU / Panel Replay.

Front-buffer rendering (a CPU or GPU write to a scanned-out buffer without a flip): with PSR1/HW tracking a write to `CURSURFLIVE`
(0x700AC + pipe offset) of the pipe forces a PSR exit and one full update ("force update"). Invalidate: with selective fetch below
version 20 switch `PSR2_MAN_TRK_CTL` to continuous full frame (single full frame + continuous + partial) and force an update; otherwise
exit PSR. Flush: version 20+ exit; selective fetch: single full frame (version 20+ `LNL_SFF_CTL` 0x60918 bit 0, else the
`PSR2_MAN_TRK_CTL` bits) and force update; otherwise force update; re-activate when nothing is busy. Version 20+ commits signal a
frame change by the `TRANS_PUSH` send (or, where not used, by a `CURSURFLIVE` write from the commit DSB).

Sink errors (IRQ_HPD short pulse): read the sink PSR status (DPCD 0x2008) or Panel Replay status, and the error status (0x2006 or
Panel Replay error status 0x2020; Panel Replay status at 0x2022): sink internal error, RFB storage error, VSC SDP uncorrectable error or
link CRC error -> disable and do
not re-enable; write the error status back to clear it. PSR2: also the ALPM lock-timeout error (DPCD 0x200B bit 0; clear it by writing
it back) and "PSR capabilities changed" (DPCD 0x2007 bit 0) disable PSR.

Skylake and Broxton (Display WA #1136): no PSR while a watermark level is disabled. DC5/DC6 need at least 6 idle frames before PSR is
active.

#### 12.11.4 PSR2 selective fetch and manual tracking (version 12+)

With selective fetch the driver tells the hardware which lines changed. Per commit compute the SU area: the union over planes of
damaged areas (old and new plane rectangles when a plane moved, appeared, disappeared or changed alpha; else the merged damage clips
in screen space), as full-width lines; any scaled or rotated plane, a plane with negative position, a pipe scaler or an asynchronous
flip forces a full update. Workarounds: start at line 0 with eDP MSO on Tiger Lake/ADL-P/MTL A-B (PSR2), and with the scanline
indication without early transport where Wa_16029024088 applies; version 30 Panel Replay SU on external DP: if the area is empty
(0..0) and hactive >= 273 (615 with UHBR; 546/1230 for 4:2:0), extend it by one line. Align: y1 down and y2 up to the SU Y granularity
(with DSC on ADL-P/14+: the DSC slice height); with early transport also grow it to include the whole cursor, and repeat the
alignment while the area changes.

SU Y granularity: below ADL-P/14 the sink's granularity must be <= 2 (-> 4) or a multiple of 4; ADL-P and 14+ use it as is; the
active height (and the DSC slice height) must be a multiple of it; the active width must be a multiple of the X granularity (Panel
Replay "full line" = width). Hardware tracking (no selective fetch) requires a Y granularity of exactly 4.

Programming (each commit, also from the DSB):

- `PSR2_MAN_TRK_CTL` (0x60910): versions 12-13 except ADL-P: bit 31 enable | bit 1 partial frame update | start [30:21] = y1 / 4 + 1,
  end [20:11] = y2 / 4 + 1 (4-line units); ADL-P and 14+: bit 31 partial frame update | start [28:16] = y1, end [12:0] = y2 - 1;
  full update: also continuous full frame (bit 2, or bit 13 on ADL-P/14+). Below version 20 do not overwrite it while the continuous
  full frame from an invalidate is active.
- Early transport (version 20+): `PIPE_SRCSZ_ERLY_TPT` (0x70074 + pipe) = (width - 1) << 16 | (height - 1) of the SU area (0 for full
  update); with DSC `LNL_DSC0/1_SU_PARAMETER_SET_0` = SU slice rows (height / slice height) [31:20] | SU picture height [15:0]; the
  cursor position for early transport goes to `CURPOS_ERLY_TPT`.
- Per plane: the plane's part of the area (y range in plane coordinates). If non-empty: `SEL_FETCH_PLANE_POS` = (y << 16) | dst x,
  where y = plane dst y1 - area y1 clamped at 0 with early transport, else clip y1 + dst y1; `SEL_FETCH_PLANE_OFFSET` = (y << 16) | x
  with the plane's surface x and y + clip y1 (UV plane: y + ceil(clip y1 / 2)); `SEL_FETCH_PLANE_SIZE` = (clip height - 1) << 16 |
  (source width - 1); then (arming) `SEL_FETCH_PLANE_CTL` bit 31. Empty: clear `SEL_FETCH_PLANE_CTL`. Cursor: `SEL_FETCH_CUR_CTL` =
  the cursor control value, or 0 (with early transport an off-area cursor still gets its position programmed, Wa_16021440873). The
  linked Y plane of a planar format uses the UV plane's area. When selective fetch is turned off, clear every plane's selective fetch
  enable.

#### 12.11.5 ALPM and LOBF

Wake times (µs), from the eDP specification: precharge = 10 (fast-wake sync length 18 minus preamble 8; 12 for panels with the
sync-length quirk), preamble 8, PHY wake 4, fast-wake exit latency 20; I/O buffer wake 18 (below version 12) or 10; I/O wake time =
max(precharge, I/O buffer wake) + 8 + 4 + 20; fast wake time = precharge + 8 + 4 + 20. In lines (rounded up with the mode's line
time) each must be <= 8 (below version 12), 12 (12-14) or 68 (20+); the programmed values are at least 7.

Version 20+ also: ALPM entry check = 2 + ceil(5 µs in lines), at most 15. AUX-less wake (eDP Panel Replay, AUX-less LOBF):
LFPS cycle time = the middle of 650-750 ns (700) below HBR2, else of 140-800 ns (470); silence period = the middle of 80-180 ns
(130 ns) in link symbol clocks;
LFPS half cycle = cycle time x port clock / (2 x 10) in symbols; AUX-less wake time = ceil((12000 + LFPS cycle + 130 + 50000 + 2 x
t2) / 1000) µs (ns inside) where t2 = (8 + ceil(6500 / tps4)) x tps4 and tps4 = 252 x 10^6 / port clock (port clock in the
link-rate units of 12.5, 162000 for RBR); limits: wake lines <= 63, silence
period <= 255, half cycle <= 31.

Registers (version 20+): `ALPM_CTL` (0x60950 + stride): AUX-less: enable bit 31 | AUX-less enable bit 30 | sleep hold time 50
symbols ([23:21] = 0) | AUX-less wake time in lines [5:0]; AUX wake: extended fast wake enable bit 28 | extended fast wake time [13:8]
= fast wake lines - 5; plus LOBF enable bit 29 and entry check [19:16]. `PORT_ALPM_CTL` (0x16FA2C + 0x200 x port): AUX-less enable bit 31 |
max PHY swing setup [25:20] = 15 | hold [19:16] = 0 | silence period [7:0]; `PORT_ALPM_LFPS_CTL` (0x16FA30 + 0x200 x port): cycle
count [27:24] = count - 7 (3 for the 10 cycles used) | half-cycle, first and last half-cycle durations
[20:16], [12:8], [4:0]; both written as 0 when AUX-less is not used. `PR_ALPM_CTL` (0x60948): Adaptive-Sync SDP position [1:0] (T1
= 1), bit 6 "link off between AS SDP and SU" when the sink allows it, bit 4 "no AS SDP in active" when the sink cannot handle async
video timing, bit 7 "DC3CO idle protocol" when DC3CO is allowed; version 35: AS SDP skip frames [27:16] = max/min refresh - 1 (when
periodic AS SDP is used without VRR; then bits 4 and 7 stay clear).

LOBF (version 20+, eDP, no PSR, fixed refresh through the VRR timing generator with Adaptive-Sync SDP support, sink ALPM): allowed when
the vblank minus (guard band + set-context latency) is greater than the entry check lines, and set-context latency + guard band >
(vtotal - vsync start) + wake lines.

### 12.12 Variable refresh rate (VRR), CMRR and DC balance

The VRR timing generator (version 11+) stretches the vertical blank of each frame between a minimum and a maximum vertical total; a
flip ends the stretched blank early ("push"). It drives DP and eDP sinks that can ignore the MSA timing (DPCD 0x007 bit 6); HDMI VRR
and DP branch devices (PCONs) are not used by the reference driver. A sink qualifies when its EDID range gives min and max refresh
with max - min > 10 Hz; eDP also needs the VBT VRR flag; not over MST and not with joined pipes.

Timing values (lines): vmin = the mode's vtotal; vmax = max(vtotal, pixel clock x 1000 / (htotal x minimum refresh)); flipline =
vmin. Fixed refresh (VRR possible but off, or the refresh is out of range): vmin = vmax = flipline = vtotal. Below version 13 every
value is programmed relative to "vtotal minus the set-context latency" (12.1.1) and vmin is programmed 1 lower (the hardware
requires flipline >= vmin + 1). Each register holds value - 1.

Guard band (lines before the end of the frame during which the next frame's registers are fetched and latched): the largest of the
plane prefill need (watermark prefill at the worst latency: max(SAGV block time, level-1 latency), 12.9), the PSR/Panel Replay wake
lines (12.11.3), the DP SDP needs and the LOBF need (12.11.5), but HDMI uses vmin - vdisplay; capped at vmin - vdisplay - set-context
latency - (1 on versions 11-12) and at the field maximum. On version 30+, where the VRR timing generator is always used, vblank start
is set to vtotal - guard band. Below version 13 the guard band is expressed as "pipeline full" = guard band - frame-start delay - 1.

Registers (transcoder stride; the companion has the fields): `TRANS_VRR_CTL` (0x60420): bit 31 enable, bit 30 ignore max shift,
bit 29 flip-line enable, bit 27 CMRR enable, bit 28 DC-balance adjust enable; below version 13 pipeline full [10:3] with override bit
0; version 13+ guard band [15:0]. `TRANS_VRR_VMIN` (0x60434) [15:0], `TRANS_VRR_VMAX` (0x60424) [19:0], `TRANS_VRR_FLIPLINE`
(0x60438) [19:0], `TRANS_VRR_STATUS` (0x6042C, bit 27 "VRR live"), `TRANS_VRR_VSYNC` (0x60078, version 13+: vsync start [12:0] and end
[28:16] counted back from vtotal, used for the Adaptive-Sync SDP), `TRANS_PUSH` (0x60A70): bit 31 push enable, bit 30 send (self
clearing), bit 16 PSR/Panel Replay frame change (version 20+).

Control value: version 14+: flip-line enable | guard band; version 13: ignore max shift | flip-line enable | guard band; below 13:
ignore max shift | flip-line enable | pipeline full | override.

Programming:

1. Transcoder enable (12.1.3): on versions 12-13 set `CHICKEN_TRANS` bit 31 "pipe vblank with delay". If VRR is not possible write
   `TRANS_VRR_CTL` = 0. Otherwise write the fixed-refresh vmin/vmax/flipline (and CMRR, below); below version 30 write the control
   value without the enable bit; version 13+ write `TRANS_VRR_VSYNC`; on version 30+ enable the VRR timing generator now: `TRANS_PUSH`
   = push enable (| frame change bit on 20+), `TRANS_VRR_CTL` = enable | control (| CMRR).
2. Enable VRR (after the transcoder; also at run time without a mode set): write the VRR vmin/vmax/flipline; DC balance (below);
   below version 30 enable the timing generator as above.
3. A flip with VRR: after the plane registers are written, write `TRANS_PUSH` = enable | send (from a DSB as a non-posted write); the
   frame ends at the next line after the flip line, or at vmax. Check the send bit cleared before the next push.
4. Disable: below version 30 write the control value without enable, wait up to 1 s for `TRANS_VRR_STATUS` bit 27 to clear, clear
   `TRANS_PUSH` enable; disable DC balance; restore the fixed-refresh timings. Version 30+ keeps the timing generator running with fixed
   timings until the transcoder is disabled (then the same disable).

Vblank evasion with VRR (12.1): the safe window for register updates starts at vdisplay (vdisplay - set-context latency on 30+) and ends
at vmin vblank start - set-context latency, where vmin vblank start = vmin (hardware value) - guard band.

CMRR (content-matched refresh rate, version 20+ with the always-on VRR timing generator): to hit a refresh rate that is not a whole
number of lines (for example 59.94 Hz), the hardware alternates frame lengths using a remainder accumulator: with target rate R
(mHz), N = R x htotal x m / 1000 and vtotal = floor(clock x d x 1000 / N), M = the remainder (m/d = 1000/1001 for video rates, else
1/1). Write `TRANS_CMRR_M_HI/LO` (0x604F4/0x604F0), `TRANS_CMRR_N_HI/LO` (0x604FC/0x604F8) as 64-bit values and set CMRR enable in
`TRANS_VRR_CTL`.

DC balance (version 30+, pipes A and B, with VRR): the DMC keeps the panel's average refresh balanced (to avoid charge build-up on
panels with long variable frames). Values: vmin/vmax = the VRR values, max increase = max decrease = vmax - vmin, guard band =
ceil(vmax x 30 / 100), slope = ceil(10000 µs / guard band in µs), vblank target = ceil((vmax - vmin) x 50 / 100). Enable: write
`TRANS_VRR_DCB_ADJ_VMAX_CFG` (0x604D8) and its live copy (0x906F8 + 0x8000 x transcoder), `TRANS_VRR_DCB_VMAX` (0x60414) and live
(0x906F4), `TRANS_VRR_DCB_FLIPLINE` (0x60418) and live (0x906FC), `TRANS_VRR_DCB_ADJ_FLIPLINE_CFG` (0x604D4) and live (0x90700), each
= value - 1; the pipe DMC registers `PIPEDMC_DCB_VMIN/VMAX` (0x5F1A4/0x5F1A8, value - 1), `MAX_INCREASE` 0x5F1AC, `MAX_DECREASE`
0x5F1B0, `GUARDBAND` 0x5F1B4, `SLOPE` 0x5F1B8, `VBLANK` 0x5F1BC (pipe B at +0x400); enable the DMC "adaptive DC balance trigger"
event (8.4); `TRANS_ADAPTIVE_SYNC_DCB_CTL` (0x604C0) bit 31 counter enable; `PIPEDMC_DCB_CTL` (0x5F1A0) bit 31; then
`TRANS_VRR_CTL` |= DC-balance adjust enable. Each flip increments `PIPEDMC_DCB_FLIP_COUNT` (0x906A4, pipe B 0x986A4). Disable in reverse
and zero everything; on a mode set also zero the flip count and `PIPEDMC_DCB_BALANCE_RESET` (0x906A8). With DC balance the next
vblank start is read from the live copies (count field [31:24] non-zero -> the adjusted value [19:0] + 1 is the next vtotal).

CMTG (common primary timing generator, version 13+ except DG2): a timing generator that transcoders A/B can follow as secondaries
(dual eDP, or keeping timing in DC6v). The reference driver only uses it on version 35 for eDP on transcoders A/B and otherwise turns
any inherited CMTG off. Registers: `CMTG_CLK_SEL` (0x46160, version 14+): CMTG A [31:29] (4 = PHY A), CMTG B [15:13] (6 = PHY B), 0 =
disabled; `TRANS_CMTG_CTL` (0x6FA88 for A, 0x6FB88 for B; B from version 20): bit 31 enable, bit 29 sync to port, bit 23 state;
`CMTG_HW_GB` (0x6FA8C/0x6FB8C): break-even [11:0], DC5 exit latency [27:16], [31:28]; `CMTG_SCANLINE_GB1` (0x456A0/0x456C0) bit 31;
secondary mode is `TRANS_DDI_FUNC_CTL2` bit 3; the CMTG's own timing registers are a transcoder block at 0x6F000 (CMTG0) and 0x6F100
(CMTG1) on version 20+. Sanitize at start-up: below version 20, a transcoder already in secondary mode needs a full mode set; otherwise
clear secondary mode on A/B, clear CMTG enable, set the clock selects to disabled. Enable (version 35): clock select, copy the timings,
fixed VRR timings, `TRANS_VRR_CTL` (enable | flip line | guard band | CMRR) and link M/N into the CMTG block; set sync-to-port and
enable, wait (50 ms) for sync-to-port to clear; `CMTG_HW_GB` = ceil(55 µs / line time) | ceil(40 µs / line time) << 16 | 1 << 28 (line
time from the watermark line time, 75 µs if unknown); set secondary mode and `CMTG_SCANLINE_GB1` bit 31; unmask the CMTG vblank
interrupt (DE port bits 14/17). Disable: clear VRR enable/flip line in the CMTG block, secondary mode, the guard-band enable and
CMTG enable; wait up to 50 ms for the state bit to clear; clear the clock select; mask the interrupt.

### 12.13 Colour management

The pipe colour pipeline is: blended planes -> pre-CSC LUT ("degamma") -> pipe CSC (3x3 matrix with offsets) -> post-CSC LUT
("gamma") -> on version 11+ the output CSC (RGB to YCbCr or full to limited range) -> dithering and bit depth (`PIPE_MISC`, 12.1).
Version 9 (Skylake class) has one CSC and a single 1024-entry LUT that can be split into a pre- and post-CSC half; Gemini Lake
(version 10) adds the separate degamma LUT. Each HDR plane (planes 1-3, version 11+) has its own input CSC, pre-CSC LUT, CSC and
post-CSC LUT; version 12+ pipes A/B have a 3D LUT. Register addresses below are for pipe A; pipe B is at +0x100 (CSC, 3D LUT) or
+0x800 (LUTs, `GAMMA_MODE`), with the same stride for pipes C/D.

#### 12.13.1 Registers

| Register | Address (pipe A) | Use |
|---|---|---|
| `PIPE_CSC_COEFF_RY_GY`, `_BY`, `_RU_GU`, `_BU`, `_RV_GV`, `_BV` | 0x49010-0x49024 | 9 coefficients, two per register in [31:16] and [15:0] (the second register of each row only [31:16]) |
| `PIPE_CSC_MODE` | 0x49028 | bit 31 CSC enable (11+), bit 30 output CSC enable (11+), bit 1 CSC before gamma (before version 10) |
| `PIPE_CSC_PREOFF_HI/ME/LO` | 0x49030/34/38 | pre-offsets (R/G/B) |
| `PIPE_CSC_POSTOFF_HI/ME/LO` | 0x49040/44/48 | post-offsets |
| `PIPE_CSC_OUTPUT_COEFF_*` (11+) | 0x49050-0x49064 | output CSC coefficients, same packing |
| `PIPE_CSC_OUTPUT_PREOFF_HI/ME/LO` | 0x49068/6C/70 | |
| `PIPE_CSC_OUTPUT_POSTOFF_HI/ME/LO` | 0x49074/78/7C | |
| `LUT_3D_CTL` (12+, pipes A/B) | 0x490A4 | bit 31 enable, bit 30 ready (busy loading), [23:22] binding: 0 pipe, 1-3 plane 1-3 |
| `LUT_3D_INDEX` / `LUT_3D_DATA` | 0x490A8 / 0x490AC | index [12:0], auto increment bit 13; data R [29:20] G [19:10] B [9:0] |
| `LGC_PALETTE` | 0x4A000 + 4 x i | legacy 256-entry 8-bit LUT, R [23:16] G [15:8] B [7:0] |
| `PREC_PAL_INDEX` | 0x4A400 | bit 31 split mode, bit 15 auto increment, index [9:0] |
| `PREC_PAL_DATA` | 0x4A404 | 10-bit entry R [29:20] G [19:10] B [9:0], or one half of a 12.4 entry |
| `PREC_PAL_MULTI_SEG_INDEX` / `_DATA` (11-12) | 0x4A408 / 0x4A40C | super-fine segment, index [4:0], auto increment bit 15 |
| `PREC_PAL_GC_MAX(i)` | 0x4A410 + 4 x i | last point (R, G, B), u1.16 |
| `PREC_PAL_EXT_GC_MAX(i)` | 0x4A420 + 4 x i | extended point, u3.16 |
| `PREC_PAL_EXT2_GC_MAX(i)` (10+) | 0x4A430 + 4 x i | second extended point, u3.16 |
| `GAMMA_MODE` | 0x4A480 | bit 31 pre-CSC gamma enable (11+), bit 30 post-CSC gamma enable (11+), bit 15 palette anti-collision disable, [1:0] 0 = 8-bit, 1 = 10-bit, 2 = 12-bit, 3 = split (version 9) or 12-bit multi-segment (11-12) |
| `PRE_CSC_GAMC_INDEX` / `_DATA` (10+) | 0x4A484 / 0x4A488 | degamma LUT, index [7:0], auto increment bit 10 |
| `SKL_BOTTOM_COLOR` | 0x70034 (pipe B 0x71034) | background colour 10:10:10 in [29:0]; before version 11 bit 31 = pipe gamma enable, bit 30 = pipe CSC enable |

Before version 11 the pipe gamma and CSC are also switched per plane: `PLANE_COLOR_CTL` bit 30 (pipe gamma enable) and bit 23 (pipe
CSC enable) on version 10, `PLANE_CTL` bits 30 and 23 on version 9 (12.2). From version 11 the pipe stages apply to all planes and
`GAMMA_MODE`/`PIPE_CSC_MODE` control them.

#### 12.13.2 CSC coefficient format

Each coefficient is 16 bits: bit 15 sign, [14:12] exponent, [11:3] mantissa (bits [2:0] zero). The exponent gives the scale: with
F = 12, 11, 10, 9, 8, 7 for exponents 3, 2, 1, 0, 7, 6, the magnitude is [11:0] / 2^(F+3), so the ranges are |c| < 0.125, < 0.25,
< 0.5, < 1.0, < 2.0 and < 4.0. To convert c (|c| < 4): pick the smallest range that holds |c|, compute floor(|c| x 2^(F+3)) + 4
(rounding), clamp to 0xFFF and clear bits [2:0]. 1.0 is 0x7800.

The pre- and post-offsets (`*_CSC_PREOFF_HI/ME/LO`, `*_CSC_POSTOFF_HI/ME/LO`, the output CSC and plane input CSC copies) are 13-bit
two's complement values in bits [12:0], in units of 1/4096 of full scale, so the range is -1.0 (0x1000) to +4095/4096 (0x0FFF):
+1/16 (16/255 of range, the limited-range black level) is 0x0100, +1/2 is 0x0800, -1/2 is 0x1800 and -1/16 is 0x1F00. The register
volumes confirm the layout: each offset dword has [31:13] reserved (must be zero) and [12:0] a two's complement fraction between -1
and +1 (SKL PRM vol 2c part 1, `CSC_PREOFF`/`CSC_POSTOFF`; ICL PRM vol 2c part 2, `PLANE_INPUT_CSC_PREOFF`/`_POSTOFF` and
`OUTPUT_CSC_PREOFF`/`_POSTOFF`). The pipe CSC offsets are double-buffered and armed by a write to `CSC_MODE`, the plane input CSC
offsets by a write to `PLANE_SURF`, both taking effect at the next start of vertical blank. Further sources: the
Linux plane input CSC writes 0x1800 for the -1/2 chroma pre-offset; the Intel-authored 2018 patch that introduced it ("Enable Plane
Input CSC for YUV to RGB Conversion") wrote 0x1F00 for the -1/16 luma pre-offset (later replaced by 0 for full-range input, February
2021), which only a 13-bit two's complement field reads as -1/16 (sign-magnitude would be 0x1100); and an earlier Linux version
masked the offsets with 0x1FFF. The TGL PRM ("Color Space Conversion") gives the offsets in the same units: post-offsets +1/2, +1/16,
+1/2 for RGB to YUV (high, medium, low channel) and pre-offsets -1/2, -1/16, -1/2 for YUV to RGB.

Constant matrices (coefficients in register order RY, GY, BY, RU, GU, BU, RV, GV, BV):

| Matrix | Coefficients | Pre-offsets | Post-offsets |
|---|---|---|---|
| Identity | 0x7800, 0, 0, 0, 0x7800, 0, 0, 0, 0x7800 | 0 | 0 |
| Full to limited range RGB | 0xDB0 on the diagonal (219/255 at exponent 0, i.e. (235-16) << 4), 0 elsewhere | 0 | 0x100 each (16 << 4) |
| BT.709 full-range RGB to limited-range YCbCr | 0x1E08, 0x9CC0, 0xB528, 0x2BA8, 0x09D8, 0x37E8, 0xBCE8, 0x9AD8, 0x1E08 | 0 | 0x800, 0x100, 0x800 |

The user CTM (S31.32 sign-magnitude values) is converted coefficient by coefficient with the rule above. When the CSC also has to
produce limited range (versions 9-10), each coefficient is first multiplied by 219/255 and the limited-range post-offsets are used.

Plane input CSC (HDR planes, version 11+, YCbCr formats): `PLANE_INPUT_CSC_COEFF` (plane 1 of pipe A at 0x701E0, six registers in
the same two-per-register packing), `PLANE_INPUT_CSC_PREOFF` (0x701F8, three registers) and `PLANE_INPUT_CSC_POSTOFF` (0x70204). Planes
2/3 are at +0x100/+0x200 and pipe B at +0x1000. Pre-offsets are 0x1800, 0x0000, 0x1800 (Cr, Y, Cb: -0.5, 0, -0.5) and the post-offsets
are 0. The coefficients, in register order, are:

| Encoding | Coefficients |
|---|---|
| BT.601 | 0x7AF8, 0x7800, 0, 0x8B28, 0x7800, 0x9AC0, 0, 0x7800, 0x7DD8 |
| BT.709 | 0x7C98, 0x7800, 0, 0x9EF8, 0x7800, 0xAC00, 0, 0x7800, 0x7ED8 |
| BT.2020 | 0x7BC8, 0x7800, 0, 0x8928, 0x7800, 0xAA88, 0, 0x7800, 0x7F10 |

`PLANE_COLOR_CTL` enables it with bit 20 (input CSC enable). Non-HDR planes instead use the fixed conversion in [19:17]: 1 = YUV601 to
RGB, 2 = YUV709, 3 = YUV2020, 4 = RGB709 to RGB2020. Bit 28 disables the limited-range expansion for full-range YCbCr. Bit 21 enables
the plane CSC and bit 14 the plane pre-CSC gamma. Bit 15 (12+) enables the multi-segment post-CSC gamma and bit 13 disables the plane
gamma. The reference always sets bit 13 unless a plane colour pipeline is in use.

Plane colour pipeline (HDR planes, version 12+; version 35 adds the 3D LUT on the primary plane):

- Plane CSC: `PLANE_CSC_COEFF` (0x70210), `PLANE_CSC_PREOFF` (0x70228), `PLANE_CSC_POSTOFF` (0x70234). The coefficients use the format
  above. The post-offsets are 13-bit two's complement with 12 fraction bits.
- Pre-CSC LUT: `PLANE_PRE_CSC_GAMC_INDEX_ENH` (0x701D0, auto increment bit 10) and `_DATA_ENH` (0x701D4). Write 128 entries of u0.24,
  then 3 extended entries (1 << 24 for the identity curve).
- Post-CSC LUT, HDR planes: `PLANE_POST_CSC_GAMC_INDEX_ENH` (0x701D8) and `_DATA_ENH` (0x701DC). Write 32 entries of u0.24 and 3
  extended entries.
- Post-CSC LUT, SDR planes 4+: `PLANE_POST_CSC_GAMC_INDEX` (0x704D8) and `_DATA` (0x704DC), indexed by plane - 3. Write 32 entries of
  u0.16 and 3 extended entries (1 << 16).
- After a LUT is written, reset the index to 0.

#### 12.13.3 Pipe LUT formats and loading

All LUT writes go through an index register with auto increment: write the index with auto increment set, write the data registers
in order, then write the index back to 0. The pipe LUTs are single-buffered below version 30. The hardware reads them during scanout,
so the driver either:

- loads them before the planes are enabled, when no LUT was active ("preload"); or
- writes them during vertical blank from a DSB (12.16) started at the frame start of the update.

From version 30 the LUTs are double-buffered and latch with the other pipe registers.

- **8-bit legacy (all versions).** `GAMMA_MODE` [1:0] = 0. 256 entries in `LGC_PALETTE`, 8 bits per channel. The reference writes
  each entry twice when the write goes through a DSB. It gives no reason for this.
- **10-bit (versions 9-10, and 13+).** Mode 1. 1024 entries through `PREC_PAL_INDEX`/`_DATA`, 10 bits per channel. Then set
  `PREC_PAL_EXT_GC_MAX` and, on 10+, `PREC_PAL_EXT2_GC_MAX` to 1.0 (1 << 16) for all three channels.
- **Split (version 9).** Mode 3. Used when both degamma and gamma are requested. Both LUTs are resampled to 512 entries. Write the
  pre-CSC half at index 0 with the split bit set, write the extended maximum, then write the post-CSC half at index 512 with the split
  bit. With split gamma the CSC sits between the halves. `PIPE_CSC_MODE` bit 1 (CSC before gamma) is set only when there is no
  degamma, no YCbCr output and no limited-range CSC.
- **Degamma (version 10+).** One curve shared by all channels; the green value is used. Write 33 entries on versions 10-12 and 129 on
  13+, as u0.16 (u0.24 on 14+), through `PRE_CSC_GAMC_INDEX`/`_DATA`. Pad the table to the hardware size (35 entries on 10-12, 131 on
  13+) with 1.0 (1 << 16, or 1 << 24 on 14+). On version 10 a CSC without degamma still needs the LUT loaded, with a linear 33-entry
  ramp.
- **12-bit multi-segment (versions 11-12).** Mode 3. The client's curve has 262145 points (8 x 128 x 256 + 1) and three segments are
  loaded from it:
  1. Super-fine segment: 9 entries (points 0-8) through `PREC_PAL_MULTI_SEG_INDEX`/`_DATA`.
  2. Fine segment: 256 entries (points 8, 16, ..., 2048) through `PREC_PAL_INDEX`/`_DATA`.
  3. Coarse segment: 256 entries (points 0, 1024, ..., 255 x 1024), continuing through the same index.
  4. Then `PREC_PAL_GC_MAX` = point 262144, and both extended maxima = 1.0.

  Each entry is two dwords in the "12.4" format:
  - first dword: the low 6 bits of each 16-bit channel value, R [29:24], G [19:14], B [9:4];
  - second dword: the high 10 bits, R [29:20], G [19:10], B [9:0].
- **3D LUT (version 12+, pipes A/B).**
  1. Read `LUT_3D_CTL` and do not write while bit 30 (ready/busy) is set.
  2. Write the index with auto increment.
  3. Write 17 x 17 x 17 = 4913 entries of 10 bits per channel, then reset the index.
  4. Enable with `LUT_3D_CTL` = enable | ready | binding.

  The reference binds it to plane 1 and uses tetrahedral interpolation. It exposes the 3D LUT only on version 35.

#### 12.13.4 Choosing modes

Versions 9-10:

- Gamma is enabled when a gamma or degamma LUT is present and no C8 (palette) plane is active.
- 8-bit mode is used for a 256-entry LUT; otherwise 10-bit (or split, on version 9).
- The CSC is enabled for YCbCr output, for a user CTM or for limited-range RGB output. On 10 it is also enabled for a degamma LUT.
- YCbCr output cannot be combined with a CTM, nor with degamma and gamma together.
- On version 10, YCbCr output with only a gamma LUT moves that LUT into the degamma (pre-CSC) position, so it acts before the RGB to
  YCbCr conversion.
- Limited range: when a gamma LUT is used together with degamma or a CTM (on 10: whenever a gamma LUT is used), the gamma LUT is
  compressed into 16-235 instead of using the CSC. Each value maps to v x (219 << 8) / 0xFFFF + (16 << 8).

Version 11+ (`GAMMA_MODE`/`PIPE_CSC_MODE`):

- `GAMMA_MODE` bit 31 is set when there is a degamma LUT. Bit 30 is set when there is a gamma LUT and no C8 plane.
- The mode field is 8-bit for no LUT or a 256-entry LUT, 12-bit multi-segment on 11-12, and 10-bit on 13+.
- `PIPE_CSC_MODE` bit 31 is set when there is a CTM. Bit 30 (output CSC) is set for YCbCr output or limited-range RGB, loaded with the
  BT.709 or limited-range matrix.

Commit order: the CSC coefficient and offset registers are written "unarmed" before the frame starts. `GAMMA_MODE`, `PIPE_CSC_MODE`
and `SKL_BOTTOM_COLOR` are written with the other arming registers.

Two hardware quirks affect the CSC:

- **Version 9 with PSR.** The latched CSC values are lost if the CSC registers are disarmed between DC5 exit and PSR exit, and the
  planes then output black. Write the CSC registers in the arming phase, after PSR exit.
- **Version 11.** Once `PIPE_CSC_MODE` is armed, the CSC coefficient and offset registers become self-arming. After the update has
  latched, read `PIPE_CSC_PREOFF_HI` to disarm them before the next coefficient writes. A register read disarms the CSC. Version 12+
  does not need this.

### 12.14 HDCP

The display engine encrypts HDCP 1.4 and HDCP 2.2/2.3 (DP and HDMI). HDCP 1.4 is done by the driver with the hardware's key and
SHA-1 engine. HDCP 2.x authentication runs in firmware: the ME (through the MEI HDCP client) before version 14, the GSC firmware on
the media GT (version 14+). The driver relays messages between the sink and the firmware, and the firmware programs the session key
into the display. The sink-side messages and DPCD/DDC offsets follow the HDCP specifications (DP: DPCD 0x68000 for 1.4 with BCAPS at
0x68028 and BSTATUS at 0x68029, 0x69000 for 2.2 with RxStatus at 0x69493 and stream type at 0x69494; HDMI: DDC address 0x3A (8-bit
0x74), 1.4 registers 0x00-0x43, 2.2 version 0x50, write message 0x60, RxStatus 0x70, read message 0x80).

Availability: HDCP is fused off when `SKL_DFSM` bit 25 is set (9.1). Before version 12 only ports A-D support it. eDP is never
protected. HDCP 2.2 needs version 10+ or Kaby Lake/Coffee Lake/Comet Lake on version 9, plus the ME HDCP client; on version 14+ it
needs the GSC firmware loaded with its proxy set up ([GuCHuC.md](GuCHuC.md)).

#### 12.14.1 Registers

Before version 12 the cipher is per DDI; from version 12 it is per transcoder (A-D). Per-unit blocks (HDCP 1.4 and 2.2 share them):

| Unit | Block base |
|---|---|
| DDI A / B / C / D / E / F (versions 9-11) | 0x66800 / 0x66500 / 0x66600 / 0x66700 / 0x66A00 / 0x66900 |
| Transcoder A / B / C / D (version 12+) | 0x66400 / 0x66500 / 0x66600 / 0x66700 |

| Offset | Register | Fields |
|---|---|---|
| +0x00 | `HDCP_CONF` | 1 = capture An, 3 = authenticate and encrypt, 0 = off |
| +0x04 | `HDCP_ANINIT` | write a random value twice to seed An |
| +0x08 / +0x0C | `HDCP_ANLO` / `HDCP_ANHI` | the 64-bit An |
| +0x10 / +0x14 | `HDCP_BKSVLO` / `HDCP_BKSVHI` | the receiver's 40-bit BKSV |
| +0x18 | `HDCP_RPRIME` | Ri' read from the sink (16 bits) |
| +0x1C | `HDCP_STATUS` | bit 31-28 stream A-D encrypted (MST), 21 authenticated, 20 encrypting, 19 Ri match, 18 R0 ready, 17 An ready, 16 cipher on, [15:8] frame count |
| +0x98 | `HDCP2_AUTH` | bit 31 link authenticated, 30 link type, 19 force clear input counter, 18 clear keys |
| +0xB0 | `HDCP2_CTL` | bit 31 link encryption request |
| +0xB4 | `HDCP2_STATUS` | bit 22 link type, 21 link authenticated, 20 link encrypting |
| +0xC0 | `HDCP2_STREAM_STATUS` (version 12+ transcoder block) | bit 31 stream encrypted, bit 30 stream type |

Before version 12 the HDCP 2.2 stream status is per pipe: 0x668C0, 0x665C0, 0x666C0 and 0x667C0 for pipes A-D. `HDCP2_AUTH_STREAM`
(bit 31 = stream type) is at 0x66F00 + 4 x port before version 12 and 0x66F00 + 4 x transcoder from version 12.

Global registers:

| Register | Address | Fields |
|---|---|---|
| `HDCP_KEY_CONF` | 0x66C00 | bit 31 send AKSV, bit 30 clear keys, bit 8 load keys |
| `HDCP_KEY_STATUS` | 0x66C04 | bit 7 fuse in progress, 6 fuse error, 5 fuse done, 1 key load status (OK), 0 key load done (write 1 to clear) |
| `HDCP_AKSV_LO` / `_HI` | 0x66C10 / 0x66C14 | the transmitter's AKSV |
| `HDCP_REP_CTL` | 0x66D00 | repeater present per unit, M0 select, SHA-1 control (below) |
| `HDCP_SHA_V_PRIME(0-4)` | 0x66D04-0x66D14 | V' from the repeater |
| `HDCP_SHA_TEXT` | 0x66D18 | SHA-1 input, big-endian |

`HDCP_REP_CTL` fields:

- Repeater present: version 12+ bits 31/30/29/28 for transcoders A/B/C/D; before 12 bits 29/30/28/27/25/26 for DDI A/B/C/D/E/F.
- M0 select [22:20]: version 12+ 1-4 for transcoders A-D; before 12 2/1/3/4/6/5 for DDI A/B/C/D/E/F. The reference notes that the
  value for DDI E may be wrong ("Bspec says 5", which would also be F's value); the public register volumes (SKL and ICL vol 2c) leave out the HDCP
  registers, so DDI E's value is an open gap (19). The repeater-present bits follow the same pattern (E bit 25, F bit 26).
- Bit 19 V match, 18 SHA-1 complete, 17 SHA-1 ready, 16 SHA-1 busy.
- [3:1] text mode: 1 = 32 bits of text, 2 = complete hash, 4 = 24 bits of text and 8 of M0, 5 = 16 and 16, 6 = 8 and 24, 7 = 32 bits
  of M0.

Signalling: `TRANS_DDI_FUNC_CTL` bit 9 enables HDCP signalling (HDMI) and bit 5 selects HDCP for an MST stream. Line rekeying is
disabled for HDCP 2.x on HDMI and re-enabled for 1.4:

- `TRANS_DDI_FUNC_CTL` bit 15 on version 30+;
- `TRANS_DDI_FUNC_CTL` bit 12 on 14.01 B0+ and 20.00 B0+;
- `CHICKEN_TRANS` bit 0 on 14.00 D0+.

#### 12.14.2 HDCP 1.4

1. **Keys.**
   1. Power well 1 must be on.
   2. If `HDCP_KEY_STATUS` shows done and OK, go to step 3.
   3. Otherwise start the key load: the pcode mailbox command 0x5 (`SKL_PCODE_LOAD_HDCP_KEYS`, data 1) on version 9 except Broxton,
      or `HDCP_KEY_CONF` = load on all others.
   4. Wait up to 1 ms for "done" and check "OK". On failure write clear keys and clear the status bits, then retry (5 attempts).
   5. Write `HDCP_KEY_CONF` = send AKSV.
2. **Authentication.**
   1. Check the sink's capability.
   2. Write `HDCP_ANINIT` twice with random values, set `HDCP_CONF` = capture An, wait 1 ms for An ready, then read An.
   3. Send An and AKSV to the sink.
   4. Read BKSV, which must have exactly 20 ones, and check it against the revocation list.
   5. Write BKSV to `HDCP_BKSVLO/HI`.
   6. If the sink is a repeater, set its bits in `HDCP_REP_CTL`.
   7. Enable signalling (HDMI: `TRANS_DDI_FUNC_CTL` bit 9).
   8. Set `HDCP_CONF` = 3, then poll every 100 µs for up to 1 ms for R0 ready (or encrypting).
   9. Wait until 300 ms after An was written, then read R0' from the sink and write it to `HDCP_RPRIME`. Poll for Ri match (100 µs
      steps, 1 ms). Try three times.
   10. Wait up to 50 ms for encrypting.
   11. For MST, enable the stream: `TRANS_DDI_FUNC_CTL` bit 5 on the stream's transcoder, then wait 50 ms for that stream's bit in
       `HDCP_STATUS`.
3. **Repeater (second part).**
   1. Wait for the KSV FIFO to be ready.
   2. Read BSTATUS/BINFO and fail if max devices or max cascade is exceeded, or if no device is downstream.
   3. Read the KSV list and check it against revocation.
   4. Write V' to `HDCP_SHA_V_PRIME`.
   5. Feed SHA-1 with the KSV list, the 2 bytes of BSTATUS/BINFO and M0:
      1. Write `HDCP_REP_CTL` = unit bits | text mode 32.
      2. Write each 32-bit word to `HDCP_SHA_TEXT` and wait up to 1 ms for SHA-1 ready. Rewrite the control register every 64
         bytes.
      3. At the tail, use the text-mode values that splice in the 8 bytes of M0. The KSVs are 5 bytes, so the leftover byte count
         after the last KSV (0-3) decides the combination.
         - With 2 bytes left over, the hardware does not add the 0x80 terminator, so write it by hand.
      4. Pad with zero words until 4 bytes remain in the 64-byte block, then write the bit length: (5 x count + 10) x 8.
      5. Write text mode "complete hash" and wait 1 ms for complete.
      6. Check V match.
   6. Try three times.
4. **Link check (every 2048 ms).**
   1. The unit must still be authenticated and encrypting.
   2. HDMI: read Ri' and write it to `HDCP_RPRIME`, then check Ri match.
   3. DP: check BSTATUS for link-integrity failure or a reauthentication request. A CP_IRQ (12.16) triggers the same check.
   4. On failure, disable and authenticate again.
5. **Disable.**
   1. For MST, clear the stream select and wait for the stream bit to clear. Stop here if other streams remain.
   2. Write `HDCP_CONF` = 0 and wait 50 ms for `HDCP_STATUS` to read 0.
   3. Clear the unit's `HDCP_REP_CTL` bits.
   4. Turn off signalling. HDMI needs at least 6 µs before this.

Kaby Lake HDMI workaround: after enabling signalling, wait until `PIPEDSL` is between 100 and 200 lines. Then toggle bit 9 off and on
again, which moves the window of opportunity.

#### 12.14.3 HDCP 2.2 / 2.3

Each firmware message has a 16-byte header, little-endian:

- API version 0x00010000;
- command id;
- status (0 = success);
- length of the rest.

It is followed by a port id:

- port type: 1 = integrated;
- physical port (before version 12): DDI B-F = 1-5, DDI A = 7;
- attached transcoder (version 12+): A-D = 0x10-0x13;
- one reserved byte.

The unused field of the pair is 0.

| Command | Id | Request payload | Reply payload |
|---|---|---|---|
| Initiate session | 0x31000 | protocol (1 HDMI, 2 DP) | rtx (8), TxCaps (3) |
| Verify receiver cert | 0x31001 | cert (522), rrx (8), RxCaps (3) | km stored flag, 3 reserved, then Ekpub(km) (128) or Ekh(km) (16) + m (16) |
| AKE send H' | 0x31002 | H' (32) | none |
| Send pairing info | 0x31003 | Ekh(km) (16) | none |
| Init locality check | 0x31004 | none | rn (8) |
| Validate locality | 0x31005 | L' (32) | none |
| Get session key | 0x31006 | none | Edkey(ks) (16), riv (8) |
| Enable auth | 0x31007 | stream type (1) | none |
| Verify repeater | 0x31008 | RxInfo (2), seq_num_V (3), V' (16), receiver ids (up to 155) | content type supported (1), V (16) |
| Repeater auth stream request | 0x31009 | seq_num_M (3), M' (32), k (2), then k x {stream id, type} | none |
| Close session | 0x3100A | none | none |

Before version 14 these go through the ME's HDCP client. On version 14+ they go to the GSC firmware:

- Each message is prefixed by the GSC memory header with HECI address 18 (HDCP), validity marker 0xA578875A and a random 64-bit host
  session id.
- It is sent with a GSC command through the media GT's GSC engine (see [GuCHuC.md](GuCHuC.md) and
  [MemoryAndSubmission.md](MemoryAndSubmission.md)).
- If the reply sets the "pending" flag, resend the request with the returned handle, up to 20 times, 50 ms apart.

Sequence (the sink messages and timeouts are those of the HDCP 2.2 specification):

1. On HDMI, disable line rekeying.
2. AKE: Initiate session -> AKE_Init to the sink -> AKE_Send_Cert -> Verify receiver cert -> AKE_No_Stored_km or AKE_Stored_km ->
   AKE_Send_H_prime -> AKE send H' -> (if not stored) AKE_Send_Pairing_Info -> Send pairing info.
3. Locality check, up to 3 tries: Init locality check -> LC_Init -> LC_Send_L_prime -> Validate locality.
4. Session key: Get session key -> SKE_Send_Eks.
5. Stream type: write it to the sink on DP (DPCD 0x69494); HDMI carries it in Enable auth.
6. Repeater: RepeaterAuth_Send_ReceiverID_List -> Verify repeater -> RepeaterAuth_Send_Ack. Then RepeaterAuth_Stream_Manage ->
   Stream_Ready -> Repeater auth stream request. seq_num_M counts up, and authentication restarts when it wraps.
7. Enable auth with the stream type. The firmware then programs the keys, and `HDCP2_STATUS` shows link authenticated.
8. Wait at least 200 ms after SKE, then enable signalling (HDMI).
9. If link authenticated, set `HDCP2_CTL` bit 31 and wait 50 ms for link encrypting.
10. For MST, set the stream select (`TRANS_DDI_FUNC_CTL` bit 5) on the stream's transcoder and wait 50 ms for `HDCP2_STREAM_STATUS`
    bit 31. Check that the stream type matches `HDCP2_AUTH_STREAM` (before version 30) or `HDCP2_STREAM_STATUS` bit 30 (30+).
11. If any step fails, send Close session and retry, 3 attempts.

Link check every 500 ms: `HDCP2_STATUS` must still show encrypting, and the sink's RxStatus must show neither a reauthentication
request nor a link-integrity failure. A topology change re-runs only the repeater step. On failure:

1. Clear the stream select.
2. Clear `HDCP2_CTL` bit 31 and wait 50 ms for encrypting to clear.
3. Turn off signalling.
4. Close session.
5. Authenticate again.

### 12.15 MIPI DSI

Two DSI controllers exist. Broxton and Gemini Lake (versions 9-10) have the older MIPI controller on ports A and C (the same register
layout as Valleyview's, at base 0x60000: port A registers at 0x6B000, port C at 0x6B800), with its own DSI PLL. From version 11,
DSI uses the combo PHYs of ports A and B, has two dedicated transcoders (DSI 0 at 0x6B000, DSI 1 at 0x6B800), and is clocked from a
combo-PHY DPLL. All register tables are in [DisplaySkylakeAndLater.DsiRegisters.md](DisplaySkylakeAndLater.DsiRegisters.md). The panel's
parameters (lane count, pixel format, video or command mode, burst ratio, D-PHY timings in ns, escape clock divider, timeouts,
dual link, pixel overlap) and its command sequences come from the VBT MIPI blocks (8.6).

#### 12.15.1 Version 11 and later

Clocks:

- AFE (link bit) clock per lane = pixel clock x bits per pixel / lane count, where bits per pixel is the compressed rate when DSC is
  on. The DPLL is computed with the HDMI/WRPLL algorithm (12.4) for port clock = AFE clock / 5.
- Escape clock (at most 20 MHz): divider M = ceil(AFE / 20000 kHz). On Alder Lake-S/P instead:
  - word clock = ceil(AFE / (8 x 20000));
  - act = max(3, the odd value at or above word clock);
  - M = act x 8;
  - PHY divider = (act - 1) / 2, written to `ADL_MIPIO_DW(port, 8)` [23:16].
- Write M to `ICL_DSI_ESC_CLK_DIV` (0x6B090 / 0x6B890) and `ICL_DPHY_ESC_CLK_DIV` (0x162190 / 0x6C190), field [8:0].
- tLPX = 50, 100 or 200 ns for VBT escape divider 0, 1 or 2.

D-PHY timing registers. Each value is in escape clocks (ceil(ns / tLPX)), and the prepare times are scaled x4. Write each value
with its override bit set to both `DSI_*` (transcoder) and `DPHY_*` (PHY) copies:

- `CLK_TIMING_PARAM`: prepare [30:28] (max 7), zero [23:20] (prepare+zero minus prepare, max 15), pre [17:16] (max 3).
- `DATA_TIMING_PARAM`: HS prepare [26:24] (max 7), HS zero [19:16] (max 15), HS exit [2:0] (max 7).
- On version 11 with AFE <= 800 MHz, also write `TA_TIMING_PARAM` TA-sure = 0 with override.

Enable sequence:

1. Wait out the panel power cycle delay.
2. Run the VBT sequences Power On, then (after the panel-on delay) Deassert Reset.
3. Set `ICL_DSI_IO_MODECTL` bit 0 (combo PHY in DSI mode) and take the DDI IO power domain of ports A/B.
4. Program the escape clock dividers.
5. Enable the DPLL (12.4). Map it in `ICL_DPCLKA_CFGCR0` with the clock-off bit cleared.
6. Power up the lanes (`PORT_CL_DW10`, 12.6.1).
7. Lane sequence. For each PHY:
   1. Clear LOADGEN_SELECT in `PORT_TX_DW4` on the AUX lane.
   2. Set it on lanes 0, 1 and 3 (not 2).
   3. Set FRC latency optimisation = 5 in `PORT_TX_DW2`.
   4. On Jasper/Elkhart Lake and version 12+, set `PORT_PCS_DW1` latency optimisation: 0 on the AUX lane, 1 on the group.
8. Voltage swing:
   1. Clear `PORT_PCS_DW1` common keeper, set `PORT_CL_DW5` SUS clock config, and clear `PORT_TX_DW5` TX training enable.
   2. `PORT_TX_DW5`: scaling mode 2, tap2 and tap3 disabled, RTERM select 6.
   3. `PORT_TX_DW2`: swing select upper and lower 2, RCOMP scalar 0x98.
   4. `PORT_TX_DW4` on all lanes and AUX: post cursor 1 and 2 = 0, cursor coefficient 0x3F.
   5. Set TX training enable.
9. Write the D-PHY timings to the `DPHY_*` registers. On Jasper/Elkhart Lake, set `ICL_DPHY_CHKN` bit 7 (AFE over PPI strap).
10. Set `DDI_BUF_CTL` enable and wait 500 µs for idle to clear.
11. Gate the DDI clock (`ICL_DPCLKA_CFGCR0` clock off).
12. Write `ICL_DSI_T_INIT_MASTER` = VBT init count, then the `DSI_*` timing copies.
13. Command mode on port A only: configure the utility pin as the TE input (`UTIL_PIN_CTL` 0x48400 bit 31 enable, bit 19 direction
    input).
14. Timeouts in escape clocks: value = ceil(VBT value x 8 000 000 / (tLPX x AFE kHz x 1000)). Write HS TX to `DSI_HSTX_TO` [31:16],
    LP RX to `DSI_LPRX_HOST_TO` [15:0] and turnaround to `DSI_TA_TO` [15:0].
15. `DSI_TRANS_FUNC_CONF`:
    - EoTp disable bit 0 unless the VBT wants EoT packets;
    - link calibration "initial only" (2 << 4) when AFE >= 1.5 GHz;
    - clock mode [9:8]: 0 = enter LP after data (clock stop), 3 = continuous HS;
    - bit 7 LP clock during LPM (12+, VBT);
    - pixel buffer threshold 1/4;
    - virtual channel 0;
    - bit 15 BGR;
    - pixel format [18:16]: 0 RGB565, 1 RGB666 packed, 2 RGB666 loose, 3 RGB888, 6 compressed;
    - bit 2 blanking packets (12+, video mode, VBT);
    - operation mode [29:28]: 2 video sync events, 3 video sync pulse, 1 command mode TE-gated with bit 27 TE from GPIO.
16. Dual link:
    1. Set `TRANS_DDI_FUNC_CTL2` port sync enable (bit 4) on both DSI transcoders.
    2. `DSS_CTL1` (0x67400, or the pipe's `ICL_PIPE_DSS_CTL1` on 12+): bit 31 splitter enable, overlap pixels [19:16]. Set bit 24 for
       interleaved links. For front/back links clear bit 24 and set the left buffer target depth [11:0] = hactive / 2 + overlap
       (at most 0x5A0).
    3. Set the same depth in `DSS_CTL2` [11:0].
17. `TRANS_DDI_FUNC_CTL` of each DSI transcoder: port width = lane count, eDP/DSI input pipe select, enable. Wait 2.5 ms for
    `DSI_TRANS_FUNC_CONF` bit 20 link ready.
18. Panel power-up:
    1. Set the maximum return packet size to 4 x `DSI_CMD_RXCTL` [7:0].
    2. Run the VBT Init OTP sequence.
    3. Wait until all commands are dispatched: header credits = 16 and payload credits = 64, send a DCS NOP in LP mode, wait for the
       header credits, then wait 20 µs for `DSI_LP_MSG` bit 17 to clear.
19. Write the DSC PPS (12.10) if compression is on.
20. Write the transcoder timings:
    - `TRANS_HTOTAL`: active and total, halved per link with the overlap added for front/back.
    - Video mode: `TRANS_HSYNC`, `TRANS_VSYNC`, `TRANS_VSYNCSHIFT` = hsync start - htotal / 2.
    - With DSC in video mode, scale the horizontal values by compressed bpp / uncompressed bpp.
    - Command mode: htotal = hactive + 160, vtotal = vactive + ceil(400 µs / line time).
    - `TRANS_VTOTAL`, and on 12+ `TRANS_VBLANK`.
    - Constraints: hactive >= 256, hsync >= 16 and back porch >= 16 for sync pulses, RGB666 loose needs hactive % 4 == 0.
21. Version 11, pipe B: set `CHICKEN_PAR1_1` bit 23 (ignore KVMR pipe A). Version 13: `TGL_DSI_CHKN_REG` LP-HS wake guard band
    [15:12] = 4.
22. Set `TRANSCONF` enable and wait 10 ms for its state bit.
23. Run the VBT Display On sequence, enable the backlight (12.16.5), then run Backlight On.

Command packets (`DSI_CMD_TXHDR` 0x6B100 + 0x800 x transcoder, `DSI_CMD_TXPYLD` +4):

- For a long packet, first write the payload as little-endian dwords to `TXPYLD`, waiting for one free payload credit
  (`DSI_CMD_TXCTL` [7:0]) before each dword. A payload holds at most 64 dwords.
- Then wait for a header credit (`TXCTL` [12:8]) and write `TXHDR`:
  - bit 31 payload present;
  - bit 30 LP data transfer, or bit 28 pipeline flush for HS;
  - word count / parameters [23:8];
  - virtual channel [7:6];
  - data type [5:0].
- Credit waits poll every 10 µs for 100 µs.

Reads from the panel (the reference driver does not implement them; the sequence is from the ICL PRM and TGL PRM, "Data Receipt
Sequence" and "Performing LP Transactions in Video Mode"):

1. Before the first read, send a Set Maximum Return Packet Size packet (data type 0x37) so the panel never returns more than the
   host expects. Program the turn-around timeout `DSI_TA_TO`, the peripheral bus-ownership timeout `DSI_LPRX_HOST_TO` and the
   peripheral response timeout `DSI_PWAIT_TO`, and give the panel's own equivalent timers shorter values than the host's (in video
   mode the time the panel may own the link must be shorter than the time between sync events). If the panel has no ECC, mask the
   single- and multi-bit ECC error bits in `DSI_INTR_MASK_REG`; if it has no checksum, mask the checksum error bit.
2. Queue the read request with the normal command injection above (`DSI_CMD_TXHDR`, read data type, no payload). In video mode it is
   sent in the next vertical blanking line; setting the vertical blank fence bit (`VBLANK_FENCE`, `DSI_CMD_TXHDR` bit 29) holds it to
   the start of the next vertical blank. To fetch only an error status, skip this step.
3. Queue a bus turn-around (BTA) through `DSI_LP_MSG`; this takes a header credit like a command. Commands from `DSI_CMD_TXHDR` and
   `DSI_LP_MSG` go out in the order written, and in video mode the BTA goes in the vertical blanking line after the read, never the
   same one. While an LP message runs `DSI_LP_MSG.LPTX_IN_PROGRESS` (bit 17) is set and the register shows the link direction; when it
   is done the hardware clears the request bit and `LPTX_IN_PROGRESS`.
4. Wait for `DSI_INTR_IDENT_REG` bit 30 (`DSI_RX_DATA_OR_BTA_TERMINATED`: a response arrived or the BTA ended) or bit 27
   (`DSI_NON_TE_TRIGGER_RECEIVED`: the panel only acknowledged, it had no data and no error), unmasking them in `DSI_INTR_MASK_REG` to
   get an interrupt. An Acknowledge and Error Report from the panel lands in the low 16 bits of the identity register (the
   peripheral error bits [15:0]); after a severe error the panel may send no read response.
5. Read the response header from `DSI_CMD_RXHDR` and, for a long response, the payload from `DSI_CMD_RXPYLD`, one dword per read.
   `DSI_CMD_RXCTL` [7:0] gives the number of payload dwords queued; with `READ_UNLOADS_DW` (bit 16) set each read of `RXPYLD` removes the
   dword from the queue. `RXCTL` bits 15-12 report received unassigned, acknowledge, tear-effect and reset triggers, and bits 11/10
   report a lost payload or CRC.

Receive and LP-message registers not defined in the Linux headers (ICL PRM vol 2c part 1, "DSI_CMD_RXHDR", "DSI_CMD_RXPYLD",
"DSI_CMD_RXCTL", "DSI_LP_MSG"; all in power well 1, reset on soft reset):

| Register | DSI transcoder 0 | DSI transcoder 1 | Fields |
|---|---|---|---|
| `DSI_CMD_RXHDR` (RO) | 0x6B0E0 | 0x6B8E0 | [31:0] header of the last read response packet; reading it never consumes anything (bit 16 of `RXCTL` does not apply) |
| `DSI_CMD_RXPYLD` (RO) | 0x6B0E4 | 0x6B8E4 | [31:0] next dword (payload bytes, then the packet CRC) from the head of the 8-dword receive queue; reads as 0 when the queue is empty; the queue is flushed at the start of every BTA |
| `DSI_LP_MSG` | 0x6B0D8 | 0x6B8D8 | 18 link direction (RO, 1 = reverse: the panel owns the link); 17 LP transmission in progress (RO); 16 in ULPS (RO); 10:9 trigger type (0 reset trigger 01100010b; 1, 2, 3 the codes 01011101b, 00100001b, 10100000b; written lsb first); 8 ULPS type (0 LP-00, 1 LP-11); 2 send trigger message (set, cleared by hardware when sent); **1 bus turn-around request** (set, cleared by hardware); 0 enter ULPS (set) |

The register volume words bit 16 of `DSI_CMD_RXCTL` two ways (its own description: 1 = each payload read unloads a dword; the
`RXPYLD` description: with the bit set, reads repeat the head dword). Linux never sets it; use the `RXCTL` reading (1 = unload) and
confirm with the count in `RXCTL` [7:0] dropping after a read. In video mode the hardware sends a requested BTA by itself in the next
vertical blank line, so `DSI_TA_TO` and `DSI_LPRX_HOST_TO` must let the whole BTA and response fit in one blank line (same source).

Command mode frames: a frame update is started with `DSI_CMD_FRMCTL` (0x6B034 / 0x6B834) bit 31. Bit 29 enables periodic updates.
TE events arrive in `DSI_INTR_IDENT_REG` bit 31 and as `GEN8_DE_PORT` DSI0/DSI1 TE bits (14).

Disable:

1. Run Backlight Off and disable the backlight.
2. Clear `TRANSCONF` enable and wait 50 ms.
3. Run Display Off and wait for dispatch.
4. Command mode: clear periodic frame update.
5. Set `DSI_LP_MSG` enter ULPS (bit 0, type LP11 bit 8 cleared) and wait 10 µs for bit 16 in ULPS.
6. Clear `TRANS_DDI_FUNC_CTL` enable, and port sync.
7. Disable DSC and the scaler.
8. Ungate the clock, clear `DDI_BUF_CTL` enable, wait 8 µs for idle, then gate the clock again.
9. Release the utility pin, release the IO power, and clear `ICL_DSI_IO_MODECTL`.
10. Run Assert Reset, wait the panel-off delay, then run Power Off.

#### 12.15.2 Broxton and Gemini Lake

- **PLL.** DSI bit rate = pixel clock x bpp / lanes. Ratio = ceil(2 x rate / 19200 kHz), limits 0x22-0x7D (Broxton) or 0x22-0x6F
  (Gemini Lake).
  - `BXT_DSI_PLL_CTL` (0x161000) = ratio [7:0] | DSI A divider "16x by 2" (1 << 8) | DSI C "16x by 2" (1 << 10, if port C is
    used). On Broxton with ratio <= 50, also PVD ratio 1 (1 << 16).
  - The resulting link clock is ratio x 19.2 MHz / 2.
- **Escape clock.**
  - Broxton: `BXT_MIPI_CLOCK_CTL` (0x46090). Per port, TX escape divider = ceil(rate / 20 MHz) - 1, RX divider = ceil(rate / 150 MHz)
    - 1 split into lower and upper 2-bit fields, and 8x/3 divider = 2.
  - Gemini Lake: `MIPIO_TXESC_CLK_DIV1` (0x160004) and `_DIV2` (0x160008) take one-hot divider values.
    - div1 = round(rate / 2 / 20 MHz);
    - first divider = div1 if <= 10, else ceil(div1/2), /4, /6 or /8 for div1 up to 20, 30, 40 or 50, else 10;
    - second divider = min(ceil(div1 / first), 10).
- **Enable sequence.**
  1. Enable the PLL: `BXT_DSI_PLL_ENABLE` (0x46080) bit 31, then wait 1 ms for lock (bit 30).
  2. Broxton: set `BXT_P_CR_GT_DISP_PWRON` (0x138090) bit 2 (MIPI IO reset control), `BXT_P_DSI_REGULATOR_CFG` (0x160020) = 1 and
     `BXT_P_DSI_REGULATOR_TX_CTRL` (0x160054) = 0.
  3. Prepare the ports (the Gemini Lake order is in step 5):
     1. Pipe select in `MIPI_CTRL`. Clear and enable all interrupts.
     2. `MIPI_DPHY_PARAM` from the VBT.
     3. `MIPI_DPI_RESOLUTION`, the `BXT_MIPI_TRANS_HACTIVE/VACTIVE/VTOTAL` registers, and the horizontal counts in byte clocks.
        A count = ceil(ceil(pixels x bpp x burst ratio / 800) / lanes).
     4. `MIPI_DSI_FUNC_PRG` (lanes, channel, format).
     5. Timeouts and init counts.
     6. `MIPI_EOT_DISABLE` with the D-PHY defeature bits.
     7. The LP/HS switch counts.
  4. Run Power On, wait the panel-on delay, then run Deassert Reset.
  5. Gemini Lake only:
     1. Enable MIPI IO, release reset and wait for the port to be powered.
     2. A cold boot, where `DEVICE_READY` is clear, prepares now. Otherwise the ports leave ULPS (enter, exit, normal) and prepare
        afterwards.
  6. Device ready:
     - Broxton: set LP output hold in `BXT_MIPI_PORT_CTRL`, wait 2 ms, clear the ULPS state, wait 2 ms, then set `DEVICE_READY`.
     - Gemini Lake: also wait for data lane stop state and for AFE latch-out.
  7. Run Init OTP.
  8. Command mode: max return packet = 32, then Tear On and Display On.
  9. Video mode: send the DPI "turn on" command, wait 100 ms, run Display On, then enable the port.
     - `BXT_MIPI_PORT_CTRL` bit 31 DPI enable, dual-link mode and lane configuration for ports A + C.
     - Dithering is enabled unless the format is RGB888.
     - Front/back links put the pixel overlap in `MIPI_CTRL`.
  10. Backlight On.

### 12.16 Other display units

#### 12.16.1 DP AUX channels and GMBUS

**AUX channel registers.** Each AUX channel has a control register `DP_AUX_CH_CTL` and five data registers `DP_AUX_CH_DATA1..5` at
+0x4 to +0x14, which hold 20 bytes, packed big-endian (the first byte is bits [31:24] of DATA1).

| Version | AUX A | AUX B | Others |
|---|---|---|---|
| 9-13 | 0x64010 | 0x64110 | +0x100 per channel (C 0x64210, D 0x64310, E 0x64410, F 0x64510; on 12+ USBC1-6 reuse the D-I slots) |
| 14 | 0x64010 | 0x64110 | USBC1 0x16F210, USBC2 0x16F410, ... +0x200 per channel |
| 20+ | 0x16FA10 | 0x16FC10 | USBC1-4 0x16F210-0x16F810 (+0x200); A and B follow USBC4 in the same range |

The VBT can remap a port's AUX channel (8.6).

**`DP_AUX_CH_CTL` fields (version 9+):**

| Bits | Field |
|---|---|
| 31 | SEND_BUSY: write 1 to start; the hardware clears it when done |
| 30 | DONE (write 1 to clear) |
| 29 | interrupt on done enable |
| 28 | time-out error (write 1 to clear) |
| 27:26 | time-out: 0 400 µs, 1 600 µs, 2 800 µs, 3 maximum: 1600 µs on Skylake class (SKL PRM), 4000 µs on Ice Lake, Tiger Lake and DG2 (ICL, TGL, ACM PRMs, "AUX programming sequence"; the SKL and ICL register volumes, `DDI_AUX_CTL`, agree, mark 0 "do not use" on Skylake, drop it from the list on Ice Lake and give 1 as the Ice Lake reset value); the PRMs require at least 600 µs and, from Ice Lake, the maximum so that LTTPR (link-training-tunable PHY repeater) delays fit. The reference uses 3 on version 9+. Later versions: no public value (19) |
| 25 | receive error (write 1 to clear) |
| 24:20 | message size: bytes to send; after completion, bytes received |
| 19 | (14+) AUX power request; 18 power status |
| 15 | AKSV select (HDCP 1.4 over DP: send An/Aksv from the hardware) |
| 14 | PSR data AUX register select |
| 11 | (11+) Thunderbolt IO: set when the Type-C port is in TBT-alt mode |
| 9:5 | fast-wake sync pulse count - 1 |
| 4:0 | sync pulse count - 1 |

**Transfer** (the AUX clock is derived internally on version 9+, no divider):

1. Hold the AUX power well of the port (15.1). For eDP, have VDD on (12.16.4).
2. Wait up to 3 ms (three 1 ms polls) for SEND_BUSY to clear. If it stays set, the channel is busy.
3. At most 20 bytes are sent and at most 20 received. Pack the request into the DATA registers. Header:
   - byte 0 = request << 4 | address [19:16];
   - byte 1 = address [15:8];
   - byte 2 = address [7:0];
   - byte 3 = length - 1, omitted for a zero-length (address-only) request.
4. Write the control register:
   - SEND_BUSY | DONE | interrupt enable | time-out error | time-out 3 | receive error;
   - message size;
   - fast-wake sync = 18 pulses (10 precharge + 8 preamble; 20 with a panel quirk);
   - sync = 32 pulses (16 precharge + 16 preamble);
   - plus TBT IO and, on 14+, power request.
5. Wait up to 10 ms for SEND_BUSY to clear, or take the AUX-done interrupt (14).
6. Write back the status with DONE and the two error bits set, to clear them.
7. Retry up to 5 times: immediately on a time-out, after 400-500 µs on a receive error.
8. After DONE:
   - a receive error is an I/O error and a time-out is a time-out;
   - a received size of 0 or above 20 is invalid;
   - otherwise unpack the reply from the DATA registers. Byte 0 is the reply code; the DP AUX protocol (ACK, NACK, DEFER and their
     retries) is in the DisplayPort specification.

Version 9+ eDP PSR uses the AUX registers too (12.11). HDCP 1.4 over DP writes Aksv by sending with AKSV select (12.14).

The PRMs add ("AUX programming sequence"): disable DC5 and DC6 before a transaction on DDI A's AUX channel (version 12+: on any
channel), because power wells may switch off by themselves while they are allowed. PSR1, PSR2 and GTC use the AUX channel on their
own. Skylake class (SKL PRM) arbitrates with a hardware mutex while any of them is enabled: write `DDI_AUX_MUTEX` bit 31 (enable)
without disturbing it if already set, read bit 30 (status), and while it reads 1 wait 500 µs and poll until it reads 0; then run
the transaction. Afterwards release the mutex by writing bits [31:30] = 11b (keep the mutex function enabled) or 01b (disable it);
bit 30 is cleared by writing 1. `DDI_AUX_MUTEX` (SKL PRM vol 2c part 1) is at 0x6402C for DDI A (power well 1), 0x6412C, 0x6422C and
0x6432C for DDI B, C and D (power well 2), that is `DP_AUX_CH_CTL` + 0x1C; reset value 0. Bit 31 enables the mutex; bit 30 is a
sticky status that a read sets to 1 while the mutex is enabled (so a read returning 0 means this agent now holds it, and 1 that it
was already held); bits [29:0] are reserved. Linux defines no such register and never takes the mutex. From Ice Lake (ICL and TGL PRMs) there is no mutex step: disable PSR1, PSR2 and GTC on that DDI before a
transaction. Completion is the AUX-done interrupt or `DDI_AUX_CTL` [31:30] = 01b; on a receive error (bit 25) write 1 to clear it
and do not read the data registers. The AUX IO power well needs
600 µs after its request before the first transaction (ACM PRM, "AUX IO Power Enabling"; on DG2 the request has no acknowledgement
and reads as done at once).

**GMBUS registers.** GMBUS is the hardware I2C master used for DDC (EDID, SCDC, HDCP over HDMI, DP dual-mode adaptors). Its
registers are in the south display block: base 0xC0000 on PCH platforms and on Broxton/Gemini Lake, which have no PCH. Discrete GPUs
use the same offsets. All the registers below are at that base:

| Register | Offset | Fields |
|---|---|---|
| `GPIO(n)` | +0x5010 + 4 n | bit-bang control for pin pair n: clock [0] dir mask, [1] dir out, [2] value mask, [3] value out, [4] value in, [5] pull-up disable; data the same at [8]-[13] |
| `GMBUS0` | +0x5100 | [11] AKSV select; [10:8] rate (0 100 kHz, 1 50 kHz); [6] byte count override (burst read); [4:0] pin pair select |
| `GMBUS1` | +0x5104 | [31] SW clear interrupt; [30] SW ready; [27:25] bus cycle (1 wait, 2 index, 4 stop; combinations OR together); [24:16] byte count (max 256 below version 9, 511 from 9); [15:8] 8-bit index; [7:1] 7-bit slave address; [0] read |
| `GMBUS2` | +0x5108 | status: [15] in use, [14] HW wait phase, [13] stall time-out, [12] interrupt, [11] HW ready, [10] slave ack time-out or error (NAK), [9] active |
| `GMBUS3` | +0x510C | data: four bytes, little-endian, first byte in [7:0] |
| `GMBUS4` | +0x5110 | interrupt mask: [4] slave time-out, [3] NAK, [2] idle, [1] HW wait, [0] HW ready |
| `GMBUS5` | +0x5120 | [31] 2-byte index enable; [15:0] the 2-byte index |

**Pin pairs** (the VBT names a pin per output):

| Platform | Pins |
|---|---|
| Sunrise Point (version 9 PCH) | 5 DP B, 4 DP C, 6 DP D (their bit-bang `GPIO` registers are 4, 3 and 5; on every other row the `GPIO` register number equals the pin number) |
| Broxton, Gemini Lake | 1 DDI B, 2 DDI C, 3 misc |
| Cannon Point (CFL/CML PCH) | 1 DDI B, 2 DDI C, 3 misc, 4 DDI D |
| Ice Point to Alder Point (ICL-ADL) | 1 DDI A, 2 DDI B, 3 DDI C, 9-14 Type-C 1-6 |
| DG1 | 1-4 DDI A-D |
| DG2 | 1-4 DDI A-D, 9 Type-C 1 |
| MTL PCH and later (14+) | 1-5 DDI A-E, 9-12 Type-C 1-4 |

**GMBUS transfer:**

1. Hold the GMBUS power domain.
2. Disable GMBUS clock gating while the transfer runs:
   - Broxton/Gemini Lake: `GEN9_CLKGATE_DIS_4` (0x4653C) bit 14;
   - Sunrise Point and Cannon Point: `SOUTH_DSPCLK_GATE_D` GMBUS unit gate disable.
3. Write `GMBUS0` = rate | pin.
4. Write. Put the first 4 bytes in `GMBUS3`, then write `GMBUS1` = SW ready | cycle wait | byte count | address << 1 | write. For
   every further 4 bytes, write `GMBUS3` and wait for HW ready.
5. Read. Write `GMBUS1` = SW ready | cycle wait | byte count | address << 1 | read. Then repeatedly wait for HW ready and take 4 bytes
   from `GMBUS3`.
6. Index transfer: a write of 1 or 2 bytes followed by a transfer to the same address is merged into one cycle.
   - A 1-byte index uses cycle index | index << 8 in `GMBUS1`.
   - A 2-byte index goes in `GMBUS5` with bit 31 set; clear `GMBUS5` afterwards.
7. Burst reads longer than the byte-count limit work on Kaby Lake and version 10+, up to 767 bytes per chunk:
   1. Set the `GMBUS0` byte count override and program size = len % 256 + 256. Extend a 512-byte read by one dummy byte.
   2. Restore `GMBUS0` without the override when 4 bytes remain.
8. After each message, wait for HW wait phase (`GMBUS2` bit 14).
9. Finish with `GMBUS1` = cycle stop | SW ready. Wait up to 10 ms for active (bit 9) to clear, then write `GMBUS0` = 0.

Waits poll `GMBUS2` for the wanted bit or bit 10 (NAK): first for 2 µs, then every 0.5 ms for up to 50 ms. With interrupts, enable
the matching `GMBUS4` bit; the interrupt arrives through the south display (14).

On a NAK:

1. Wait for idle.
2. Write `GMBUS1` = SW clear interrupt, then `GMBUS1` = 0, then `GMBUS0` = 0.
3. A NAK on the first message is retried once.

If a transfer times out, fall back to bit-banging the pins through `GPIO(n)`:

- An I2C bit-bang algorithm with a 10 µs rise/fall delay and a 2.2 ms time-out.
- Versions 30.00, 30.02 and 35.00 (Wa_16025573575) must set the four mask bits in `GPIO(n)` and keep them set while bit-banging.

#### 12.16.2 Display State Buffer memory

The DSB engine and its instruction format are described in 10.1. Each buffer is a GGTT-pinned object, mapped write-combined for the
CPU:

- Size: a multiple of 64 bytes, rounded up to a whole page.
- Placement: local memory on discrete parts, uncached system memory otherwise.
- Every buffer start and end used as `DSB_HEAD`/`DSB_TAIL` must be 64-byte aligned.

#### 12.16.3 Frame buffer compression (FBC)

FBC compresses a plane's pixels into a compressed frame buffer (CFB) in stolen memory, so that the display can scan out from fewer
bytes and the memory can stay in self-refresh. Instances (one per pipe, attached to one plane) are listed in 1.1. On version 20+ the
plane is chosen with `DPFC_CTL` [12:11] (plane binding, the plane id).

**Registers** (instance A, instance B at +0x40):

| Register | A | Use |
|---|---|---|
| `ILK_DPFC_CB_BASE` | 0x43200 | CFB offset in stolen memory |
| `ILK_DPFC_CONTROL` | 0x43208 | [31] enable; [28] fence enable (versions with GGTT fences); [12:11] plane binding (20+); [10] false colour (debug); [7:6] compression limit (0 1:1, 1 2:1, 2 4:1) |
| `ILK_DPFC_RECOMP_CTL` | 0x4320C | recompression stall enable [27], stall watermark [26:16], timer [5:0] |
| `ILK_DPFC_STATUS` | 0x43210 | [26:16] invalidated segments, [10:0] compressed segments |
| `ILK_DPFC_STATUS2` | 0x43214 | [11:0] compressed segments (the "is compressing" check) |
| `ILK_DPFC_FENCE_YOFF` | 0x43218 | fence y offset |
| `FBC_DEBUG_STATUS` | 0x43220 | [27] underrun during decompression |
| `ILK_DPFC_CHICKEN` | 0x43224 | [23] nuke on any modification, [14] compress dummy pixel, [13] force SLB invalidation, [8] disable dummy0 |
| `GLK_FBC_STRIDE` | 0x43228 | (10+) [15] stride override, [14:0] stride |
| `XE3_FBC_DIRTY_RECT` | 0x43230 | (30+) end line [31:16], start line [15:0] |
| `XE3_FBC_DIRTY_CTL` | 0x43234 | (30+) [31] dirty-rectangle enable |
| `CHICKEN_MISC_4` | 0x4208C | (version 9) [13] stride override, [12:0] stride |
| `SNB_DPFC_CTL_SA` | 0x100100 | [29] CPU fence enable, [4:0] fence number |
| `SNB_DPFC_CPU_FENCE_OFFSET` | 0x100104 | fence y offset for CPU writes |
| `MSG_FBC_REND_STATE` | 0x50380 (B 0x50384) | write [2] nuke to force recompression ([1] cache clean) |
| `XE3P_LPD_FBC_SYS_CACHE_USAGE_CFG` | 0x1344E0 | (35, integrated) start base [31:16] in 4 KiB units, cacheable range [15:4] in 64 KiB units, tag [3:2] (3 use reserved space), read enable [0] |

**Conditions for FBC** (versions 9+):

- Plane: visible; not interlaced; not double-wide.
- Pixel formats:
  - XRGB8888 and XBGR8888, and RGB565 (not with 90/270 rotation);
  - 20+ adds ARGB8888 and ABGR8888;
  - 35 adds FP16 ARGB/ABGR, which needs the plane's pixel normaliser.
- Any tiling.
- Stride:
  - version 9: a linear surface needs a 512-byte multiple;
  - 11+: any.
- Below version 20, no per-pixel alpha blending.
- Plane size: version 10-19 at most 5120 x 4096 (version 9 4096 x 4096); 20+ the plane's maximum width x 4096.
- Surface size: x + width and y + height within 4096 x 4096 (version 9), 5120 x 4096 (10), 8192 x 4096 (11-19); no limit on 20+.
- Versions 9-12: the y offset and y + height must be multiples of 4.
- Not on Skylake/Broxton with VT-d active.
- Not with PSR2 selective update (12+).
- Not with PSR1 on versions 12-13 and 14.00 A0-B (Wa_14016291713).
- Not on Battlemage at all (Wa_15018326506), nor where the GT workaround 16023588340 applies.
- On DG2 and versions 9-12, the `SKL_DFSM` PM-disable fuse removes FBC (1.4).

**CFB size.**

1. cpp = max(4, plane cpp). Plane CFB stride = plane stride in pixels x cpp.
2. On version 9+ the CFB stride is max(align(stride, 512), the minimum). The minimum is align(width x cpp x 4 / limit + 64 (the +64
   is Wa_16011863758, on 11+), 512) x limit / 4. A segment is 4 lines; 4:1 is the worst-case limit.
3. CFB size = min(height, 2560) x CFB stride.
4. Allocate in stolen memory with 4 KiB alignment:
   - Try twice the size at the minimum limit (2 for 16-bit formats, else 1), then halve the size for each limit up to 4:1.
   - The buffer must be below 256 MiB of stolen memory. On version 9 except Broxton, also not in its last 8 MiB.
5. If the CFB stride differs from the plane's, or on version 9 with a linear surface, or on Battlemage, program the override stride:
   - value = CFB stride x 4 / 64 / limit;
   - into `CHICKEN_MISC_4` (version 9) or `GLK_FBC_STRIDE` (10+).

**Enable:**

1. Write `ILK_DPFC_CB_BASE`.
2. Workarounds in `ILK_DPFC_CHICKEN`:
   - Skylake/Broxton: disable dummy0;
   - Skylake to Comet Lake: nuke on any modification;
   - 11-12 (Wa_1409120013): compress dummy pixel;
   - 11.00-14.00 (Wa_22014263786): force SLB invalidation.
3. Disable compressor clock gating: DG2 `GEN9_CLKGATE_DIS_4` bit 31; version 14+ `MTL_PIPE_CLKGATE_DIS2` (0x60114 + pipe) bit 6.
4. Version 35 integrated parts: the system-cache configuration, which only one FBC instance may use. Its read-enable bit is left clear
   under Wa_14025769978.
5. Activation:
   1. Stride override.
   2. CPU fence, if the platform has GGTT fences and the surface has one.
   3. On 20+, `DPFC_CONTROL` without enable first.
   4. On 30+, dirty-rect enable.
   5. `DPFC_CONTROL` with enable.
   6. A nuke (`MSG_FBC_REND_STATE` bit 2).

**Operation:**

- On a flip whose format, modifier, stride, CFB stride/size and override are unchanged, FBC stays on and the flip nukes it.
- Otherwise deactivate (clear enable, and dirty-rect control on 30+). On version 10+, if FBC was active, wait a vblank before the
  update, then reactivate after it.
- After CPU or GPU front-buffer rendering, nuke.
- Version 30+ dirty rectangles: each update programs the changed line range (start, end - 1) into `XE3_FBC_DIRTY_RECT`, from the DSB
  of the update, so only those lines are recompressed. Enabling FBC programs the full plane.
- On a FIFO underrun, FBC is turned off (after a vblank) until the underrun state is cleared.
- Version 9+ have no FBC-specific CD clock minimum.

#### 12.16.4 Panel power sequencer (PPS)

The PPS sequences eDP panel VDD, panel power and backlight enable with the eDP timing T1-T12. Registers are at 0xC7200 on PCH
platforms and on Broxton/Gemini Lake, with instance n at + 0x100 x n.

Number of instances:

- two on Broxton/Gemini Lake, Ice Point to Alder Point, and MTL PCH or later;
- one on DG1/DG2 and the version 9 PCH platforms.

On Ice Point to Alder Point, the second instance's IO is only routed when `SOUTH_CHICKEN1` (0xC2000) bit 2 is set. The VBT's
backlight controller number selects the instance for a panel.

| Register | Offset | Fields |
|---|---|---|
| `PP_STATUS` | +0x00 | [31] panel on, [30] ready, [29:28] sequence in progress (0 none, 1 up, 2 down), [27] power-cycle delay active, [3:0] state (0 off idle, 8 on idle, 1-3 off steps, 9-B on steps, F reset) |
| `PP_CONTROL` | +0x04 | [31:16] unlock key 0xABCD (pre-DDI only), [8:4] power cycle delay (Broxton/Gemini Lake and CNP+), [3] force VDD, [2] backlight enable, [1] reset on power off, [0] power on |
| `PP_ON_DELAYS` | +0x08 | [28:16] power-up delay (T1+T3), [12:0] backlight-on delay (T8); 100 µs units |
| `PP_OFF_DELAYS` | +0x0C | [28:16] power-down delay (T10), [12:0] backlight-off delay (T9); 100 µs units |
| `PP_DIVISOR` | +0x10 | Sunrise Point only: [31:8] reference divider = raw clock in MHz x 100 / 2 - 1, [4:0] power-cycle delay |

**Delays.**

1. For each delay take the larger of the firmware's value (read from the registers at load) and the VBT's.
2. If both are 0, use the eDP limits: T1+T3 210 ms, T8 50 ms, T9 50 ms, T10 500 ms, T11+T12 510 ms. A panel quirk raises T11+T12 to
   1300 ms.
3. Round the power cycle up to 100 ms, and program it as ceil(ms / 100) + 1, in 100 ms units.
4. The hardware gets backlight-on and backlight-off = 1 (100 µs). The driver times T8 and T9 itself.

**Sequences:**

- **VDD on** (needed for AUX to an eDP panel that is off):
  1. If the panel is off, wait out the power cycle: the remaining time since power-off, then `PP_STATUS` masked by on, sequence,
     cycle-active and state = off idle.
  2. Set force VDD.
  3. If the panel was off, wait the power-up delay.
  - VDD is released by a deferred step, 5 x the power-cycle delay after the last use.
- **Panel on:**
  1. Wait out the power cycle.
  2. Versions 13-14: set `SOUTH_DSPCLK_GATE_D` DPLS unit clock gate disable.
  3. Set power on and reset-on-power-off.
  4. Wait until `PP_STATUS` on = 1, no sequence and state on idle. Poll every 10 ms, up to 5 s.
  5. Clear the clock gate disable from step 2.
- **Backlight on:** wait the backlight-on delay from the power-on time, then set backlight enable. Then enable the PWM (12.16.5).
- **Backlight off:** clear backlight enable, then wait the backlight-off delay before panel off.
- **Panel off:**
  1. Clear power on, reset, force VDD and backlight enable together.
  2. Wait for on = 0 and no sequence.
  3. Record the time for the power cycle.

#### 12.16.5 Backlight PWM

The VBT gives, per panel:

- the controller number;
- the PWM frequency in Hz (200 Hz if 0);
- the polarity;
- the minimum brightness (0-255, clamped to 64);
- the control method: PWM, or over DPCD for VESA or Intel-HDR eDP backlight interfaces (the DPCD methods are panel protocols, not
  display-engine registers).

| Platform | Registers | Frequency conversion (value = maximum duty) |
|---|---|---|
| Skylake to Comet Lake on Sunrise Point (SPT) | `BLC_PWM_PCH_CTL1` 0xC8250: [31] enable, [29] polarity; `BLC_PWM_PCH_CTL2` 0xC8254: [31:16] maximum (period), [15:0] duty. `SOUTH_CHICKEN1` bit 0 selects the 128 increment | round(24 MHz / (Hz x 16)), or x 128 with the alternate increment |
| Broxton, Gemini Lake | `BXT_BLC_PWM_CTL(c)` 0xC8250 / 0xC8350: [31] enable, [29] polarity; `BXT_BLC_PWM_FREQ(c)` 0xC8254 / 0xC8354: period; `BXT_BLC_PWM_DUTY(c)` 0xC8258 / 0xC8358 | round(19.2 MHz / Hz) |
| CNP and later PCH, discrete | same as Broxton; controllers: 2 on Ice Point to Alder Point (controller 1 only if the second PPS IO is selected) and on MTL PCH+, 1 on CNP, DG1, DG2 | round(raw clock / Hz) |

**Enable:**

1. If the PWM is enabled, disable it first.
2. Write the period (`FREQ`, or CTL2 [31:16]) and then the duty.
3. Write CTL with the polarity, then CTL with polarity | enable.

On Broxton, controller 1 drives the utility pin. Before the PWM, program `UTIL_PIN_CTL` (0x48400):

- bit 31 enable;
- [30:29] pipe;
- [27:24] mode = 1 (PWM);
- bit 22 polarity.

On disable, clear the utility pin enable.

**Level:**

- Duty = level, scaled from the user range into [minimum, maximum].
- If the VBT polarity is inverted, the duty is maximum - level.
- Read the maximum back from `FREQ` (or CTL2) if the firmware set it; otherwise compute it from the VBT frequency.

**DSI backlight over DCS** (VBT backlight type "DSI DCS", `intel_dsi_dcs_backlight.c`): maximum level = 2^`brightness_precision_bits`
− 1 when the VBT gives more than 8 bits, else 255; the level is 1 byte (big-endian 2 bytes when the maximum exceeds 255). Set: DCS
`SET_DISPLAY_BRIGHTNESS` (0x51) in high-speed mode to every port in the VBT's backlight-port mask. Enable: on those ports read
`GET_CONTROL_DISPLAY` (0x54), set bits 5 (BCTRL), 3 (DD) and 2 (BL), write it with `WRITE_CONTROL_DISPLAY` (0x53); on the CABC
ports write `WRITE_POWER_SAVE` (0x55) = 2 (medium); then set the level. (On version 11+ the DSI host sends the read request but
receives nothing, 12.15.1, so the control value written is just those three bits.) Disable: level 0, power save 0 on the CABC ports,
clear the
three control bits.

**eDP backlight over DPCD** (`intel_dp_aux_backlight.c`). Many eDP panels (OLED and HDR panels in particular) take brightness over
AUX instead of, or as well as, the PWM. Two interfaces exist:

- **Source OUI.** Intel-specific sink services only appear after the source writes its IEEE OUI 00-AA-01 to DPCD `DP_SOURCE_OUI`
  (0x300-0x302). Read it first and write only if different (a rewrite can reset panel state); after a write, wait the VBT block 43
  `hdr_dpcd_refresh_timeout` (8.6.7, 30 ms default) before touching the Intel interface. Check and write it each time the sink is set
  to DPCD power
  state D0 (`DP_SET_POWER`), and again after a long hot-plug pulse.
- **Which interface.** With the VBT backlight type "VESA eDP AUX" try the VESA interface; with type "display DDI" (PWM) try the Intel
  interface; any other type means no DPCD backlight. Panels with eDP revision 1.5 or later (DPCD 0x700 >= 1.5) are always also tried
  with VESA. Probe Intel first (only on eDP 1.4b or older panels), because on many panels writing the Intel OUI stops the VESA
  interface from working; then VESA.
- **Intel HDR interface** (DPCD 0x340-0x359). Read 4 bytes from 0x340 (`TCON_CAP0..3`): usable if CAP0 >= 1, CAP1 bit 4 (brightness in
  nits) is set and the panel EDID has HDR static metadata type 1 (the luminance range is needed). CAP1 bits: 0 PQ (2084) decode,
  1 BT.2020 gamut, 2 tone mapping, 3 segmented backlight, 4 nits brightness, 5 optimisation, 6 colorimetry from SDP, 7 sRGB-to-panel
  conversion. CAP2 bit 0: SDR brightness also through AUX (otherwise SDR uses the PWM). Control register 0x344 (`GETSET_CTRL_PARAMS`):
  bit 0 PQ decode enable, 1 BT.2020 enable, 2 tone mapping enable (keep clear below display version 11), 3 segmented backlight
  enable (set with PQ decode whenever HDR metadata is being sent), 4 brightness-over-AUX enable, 5 sRGB-to-panel enable, 7 take
  colorimetry from the SDP rather than AUX (set only if CAP1 bit 6 and the port can send gamut-metadata SDPs). Setup: range = the
  EDID's min/max luminance (else 0-512 nits); write min and max (u16 little endian each) to 0x34A (`PANEL_LUMINANCE_OVERRIDE`).
  Level: write the nits value as u16 to 0x354/0x355 (4 bytes written from 0x354, upper two 0). Enable: read 0x344, set bit 4 if in
  HDR mode or SDR uses AUX (else drive the PWM and clear bit 4), apply the bits above, write it back if changed; in HDR mode also
  write MaxCLL and MaxFALL (u16 each) to 0x346. Disable: nothing over AUX; turn the PWM to 0 if SDR used it.
- **VESA interface**: the standard eDP DPCD backlight registers (`DP_EDP_*` in the DisplayPort/eDP specification, 0x701-0x732); when
  the panel supports luminance control, the target luminance is the 24-bit value at `DP_EDP_PANEL_TARGET_LUMINANCE_VALUE` in
  millinits. If the panel takes brightness over AUX but not the enable over AUX, the PWM still has to be enabled at full duty.

#### 12.16.6 Data island packets (infoframes and SDPs)

The transcoder sends HDMI infoframes and DP secondary data packets from per-transcoder buffers.

`VIDEO_DIP_CTL` is at 0x60200 (transcoder offsets as for the other transcoder registers). Enable bits:

| Bit | Enables |
|---|---|
| 28 | DRM (HDR metadata), version 10+ |
| 24 | PPS (DSC), version 11+ |
| 23 | Adaptive-Sync SDP, version 13+ |
| 20 | VSC |
| 16 | GCP |
| 12 | AVI |
| 8 | vendor-specific |
| 4 | gamut metadata |
| 0 | SPD |

Other `VIDEO_DIP_CTL` fields:

- [26:25] VSC header/data select: 2 = hardware data, software header; the reference always uses 2 for VSC.
- [27] PSR VSC bit 7.

Data buffers (transcoder A; 4-byte registers):

| Packet | Data | Size (bytes) | ECC |
|---|---|---|---|
| AVI | 0x60220 | 32 | 0x60240 |
| GCP | 0x60210 (single register: [2] colour indication, [1] default phase, [0] AV mute) | 4 | - |
| VS | 0x60260 | 32 | 0x60280 |
| SPD | 0x602A0 | 32 | 0x602C0 |
| GMP | 0x602E0 | 36 | 0x60300 |
| VSC | 0x60320 | 36 | 0x60344 |
| PPS | 0x60350 | 132 | 0x603D4 |
| DRM | 0x60440 | 32 | - |
| Adaptive-Sync | 0x60484 | 36 | - |

**Writing one packet:**

1. Clear its enable bit.
2. Write the data dwords from index 1 upward (padding with zeros to the buffer size).
3. Write dword 0 last.
4. Set the enable bit. For VSC, also set the header select = 2. Wa_14013475917: versions 13-14 with PSR1 (not Panel Replay) do not
   enable VSC here; PSR sends it.

An HDMI infoframe is laid out as:

- bytes 0-2: the infoframe header (type, version, length);
- byte 3: zero;
- byte 4: the checksum;
- bytes 5 onward: the payload.

The transcoder function must be disabled while HDMI infoframe enables change. HDMI with deep colour sets the GCP colour-indication
bit when the sink supports it.

**Transmission lines:**

- 14.01 and 20+: `EMP_AS_SDP_TL` (0x60204) [12:0] gives the line on which the Adaptive-Sync SDP is sent, the VRR vsync start.
- 35: `CMN_SDP_TL` (0x6020C) gives a common base line, with [31] enable and [12:0] the line.
  - The line is the Adaptive-Sync line, or the guardband - 1.
  - `CMN_SDP_TL_STGR_CTL` (0x60214) staggers the other packets after it: VSC-ext [11:8] = 2, PPS [7:4] = 1, GMP [3:0] = 0.

#### 12.16.7 Audio

The display engine carries HD-audio streams to the DP/HDMI transcoders. The HD-audio controller drives the codec; the display
driver programs the transcoder side and tells the audio driver about the sink's ELD.

Registers (transcoder A; B at +0x100, and so on):

| Register | Address | Fields |
|---|---|---|
| `HSW_AUD_CFG` | 0x65000 | [29] N value index (1 = DP: hardware M/N; 0 = HDMI), [28] N programming enable, [27:20] N [19:12], [19:16] HDMI pixel clock index, [15:4] N [11:0], [3] disable N/CTS |
| `HSW_AUD_MISC_CTRL` | 0x65010 | |
| `HSW_AUD_M_CTS_ENABLE` | 0x65028 | [21] M value index, [20] M programming enable, [19:0] M |
| `HSW_AUD_EDID_DATA` | 0x65050 | ELD data port (written by the audio side) |
| `HSW_AUD_PIPE_CONV_CFG` | 0x6507C | |
| `AUD_DIG_CNVT` | 0x65080 | [1:0] DIP port select |
| `HSW_AUD_DIP_ELD_CTRL` | 0x650B4 | |
| `AUD_DP_2DOT0_CTRL` | 0x650BC | (DP 2.0 capable versions) [31] SDP split enable |
| `HSW_AUD_PIN_ELD_CP_VLD` | 0x650C0 | per transcoder t (bits 4 t ...): +3 inactive, +2 output enable, +1 CP ready, +0 ELD valid |
| `AUD_FREQ_CNTRL` | 0x65900 | [15:14] T mode (2 = 8T), [12:11] pull clocks, [4] BCLK 96 MHz |
| `AUD_TS_CDCLK_M` / `_N` | 0x65EA0 / 0x65EA4 | (13+) [31] enable, M; N |
| `AUD_CONFIG_BE` | 0x65EF0 | (11+) per transcoder: early hblank enable (11: bit 20 - t; 12+: bit 24 + t), hblank start count [5+6t:3+6t], samples per line [1+6t:6t] |
| `HSW_AUD_CHICKENBIT` | 0x65F10 | [15] codec wake signal |
| `AUD_CHICKENBIT_REG3` | 0x65F1C | [18] DACBE disable minimum hblank fix |
| `AUD_PIN_BUF_CTL` | 0x48414 | (10+) [31] audio pin buffer enable |

HDMI pixel clock index for `AUD_CFG` [19:16]:

| Index | Pixel clock (kHz) |
|---|---|
| 0 | 25175 |
| 1 | 25200 |
| 2 | 27000 |
| 3 | 27027 |
| 4 | 54000 |
| 5 | 54054 |
| 6 | 74176 |
| 7 | 74250 |
| 8 | 148352 |
| 9 | 148500 |
| 10 | 296703 |
| 11 | 297000 |
| 12 | 593407 |
| 13 | 594000 |

- The exact mode clock must match an entry. Below version 12, clocks above 148500 are not allowed.
- Use 25200 (index 1) when nothing matches.

**Enable** (after the port is running):

1. DP on version 11+:
   - set the early-hblank enable bit for the transcoder in `AUD_CONFIG_BE`;
   - with DSC at 3840 x 2160 or more, also program the hblank start count (bucket 32/64/96/128) and the samples per line from the
     link-clock and hblank calculation.
2. SDP split on DP 2.0 parts. Set `AUD_CHICKENBIT_REG3` bit 18 on 14.01, 20.00 and 30.00 (Wa_14020863754).
3. Set output enable in `AUD_PIN_ELD_CP_VLD`, wait a vblank, then clear ELD valid. The audio driver sets it again once it has read
   the new ELD.
4. Write `AUD_CFG`:
   - DP: N value index = 1, with the N fields and N programming enable clear.
   - HDMI: N value index = 0, the pixel clock index, and N from the tables below when the TMDS clock and sample rate match (with N
     programming enable). Then clear M programming enable and M index in `AUD_M_CTS_ENABLE`.

**Disable:**

1. `AUD_CFG` = N programming enable, plus N value index for DP.
2. Clear ELD valid and wait two vblanks.
3. Clear output enable, the Wa_14020863754 bit, and SDP split.

**Audio power and clocks:**

- On the audio driver's power request, version 9+ rewrite `AUD_FREQ_CNTRL`. Its value:
  - version 12+: 8T | BCLK 96 MHz, except Tiger Lake and Rocket Lake, which keep the firmware's value unless it is 8T, pull clocks 2,
    96 MHz;
  - otherwise the firmware value.
- Version 10+ also set `AUD_PIN_BUF_CTL` enable on power-up.
- Gemini Lake forces CD clock to at least 192 MHz while audio is powered.
- Codec wake (version 9+): clear `HSW_AUD_CHICKENBIT` bit 15, wait 1-1.5 ms, set it, wait 1-1.5 ms.
- CD clock minima for audio are in 12.8. On version 13+, update `AUD_TS_CDCLK_M/N` with every CD clock change (M = 60, N = cdclk x 60
  / 24000).

HDMI audio N values for the 297/594 MHz-class TMDS clocks:

- Only N is programmed; the hardware measures CTS.
- For other clocks the hardware chooses N itself from the pixel clock index.
- The CTS values in these tables are for reference.

8 bpc (24 bpp), N / CTS by TMDS clock (kHz):

| Sample rate (Hz) | 296703 | 297000 | 593407 | 594000 |
|---|---|---|---|---|
| 32000 | 5824 / 421875 | 3072 / 222750 | 5824 / 843750 | 3072 / 445500 |
| 44100 | 4459 / 234375 | 4704 / 247500 | 8918 / 937500 | 9408 / 990000 |
| 88200 | 8918 / 234375 | 9408 / 247500 | 17836 / 937500 | 18816 / 990000 |
| 176400 | 17836 / 234375 | 18816 / 247500 | 35672 / 937500 | 37632 / 990000 |
| 48000 | 5824 / 281250 | 5120 / 247500 | 5824 / 562500 | 6144 / 594000 |
| 96000 | 11648 / 281250 | 10240 / 247500 | 11648 / 562500 | 12288 / 594000 |
| 192000 | 23296 / 281250 | 20480 / 247500 | 23296 / 562500 | 24576 / 594000 |

10 bpc (30 bpp), N / CTS by TMDS clock (kHz):

| Sample rate (Hz) | 370878 | 371250 |
|---|---|---|
| 32000 | 5824 / 527344 | 6144 / 556875 |
| 44100 | 8918 / 585938 | 4704 / 309375 |
| 88200 | 17836 / 585938 | 9408 / 309375 |
| 176400 | 35672 / 585938 | 18816 / 309375 |
| 48000 | 11648 / 703125 | 5120 / 309375 |
| 96000 | 23296 / 703125 | 10240 / 309375 |
| 192000 | 46592 / 703125 | 20480 / 309375 |

12 bpc (36 bpp), N / CTS by TMDS clock (kHz):

| Sample rate (Hz) | 445054 | 445500 |
|---|---|---|
| 32000 | 5824 / 632813 | 4096 / 445500 |
| 44100 | 8918 / 703125 | 4704 / 371250 |
| 88200 | 17836 / 703125 | 9408 / 371250 |
| 176400 | 35672 / 703125 | 18816 / 371250 |
| 48000 | 5824 / 421875 | 5120 / 371250 |
| 96000 | 11648 / 421875 | 10240 / 371250 |
| 192000 | 23296 / 421875 | 20480 / 371250 |

#### 12.16.8 Pipe CRC

`PIPE_CRC_CTL` (0x60050, per transcoder) [31] enable, [30:28] source:

| Value | Source |
|---|---|
| 0 | plane 1 |
| 2 | plane 2 |
| 6 | plane 3 |
| 7 | plane 4 |
| 5 | plane 5 |
| 3 | plane 6 |
| 1 | plane 7 |
| 4 | pipe output (DMUX) |

- The 32-bit result is in `PIPE_CRC_RES` (0x60064), updated each frame. `PIPE_CRC_EXP` (0x60054) holds an expected value.
- Completion raises the pipe's CRC-done interrupt (14).
- The first results after enabling are not valid: on version 9+ discard the first two CRC-done results.

#### 12.16.9 Legacy VGA plane

The VGA plane is never used by a native driver, but firmware can leave it enabled and it then fights with the universal planes. At
start-up and after every enable of power well 1 or the well that carries VGA (the `has_vga` flag in the PowerWells companion):

1. If the host bridge (bus 0, device 0, function 0) config word `SNB_GMCH_CTRL` (offset 0x50) has bit 1 (`VGA_DISABLE`) set, legacy
   VGA decode is off: only do step 5.
2. On integrated parts, enable I/O decode on the GPU (PCI command bit 0) for the duration of the sequence (discrete parts must also
   own the legacy I/O range through the VGA arbiter / bridge VGA enable).
3. Blank the screen through the VGA sequencer: write 0x01 to I/O port 0x3C4, read 0x3C5, set bit 5 (screen off), write it back.
4. Read the miscellaneous output register (port 0x3CC); clear bit 1 (memory access enable) and bit 0 (colour/CGA addressing, so that
   the GPU-level and display-level decode stay in step after a power well reset); write it to port 0x3C2. Restore the I/O decode
   state. Wait 300 µs.
5. Write `CPU_VGACNTRL` (0x41000) = bit 31 (`VGA_DISP_DISABLE`) and read it back to post the write.

Skylake and later have no VGA pipe select field: the VGA plane, when enabled, always used pipe A.

## 13. Video and other engines

Not applicable: the display engine has no codecs or copy engines. Media and copy engines are described in the GPU documents listed at
the top. The audio codec link used for HDMI/DP audio is in 12.16.7; HDCP's use of the GSC firmware is in 12.14.3 and
[GuCHuC.md](GuCHuC.md).

## 14. Interrupts

### 14.1 Tree and top-level registers

The display's interrupts reach the CPU through the GPU's single PCI interrupt (MSI). The levels are:

| Level | Register(s) | Content |
|---|---|---|
| Top (version 9-10) | `GEN8_MASTER_IRQ` (0x44200) | [31] master enable, [30] PCU, [23] DE_PCH, [22] DE_MISC, [20] DE_PORT, [16 + pipe] DE_PIPE A-C, [6:0] GT units |
| Top (version 11+, integrated) | `GEN11_GFX_MSTR_IRQ` (0x190010) | [31] master enable, [30] PCU, [29] GU_MISC, [16] DISPLAY, low bits GT |
| Tile (DG1 and later discrete) | `DG1_MSTR_TILE_INTR` (0x190008) | [31] master enable, [n] tile n; one level above `GEN11_GFX_MSTR_IRQ` |
| Display (version 11+) | `GEN11_DISPLAY_INT_CTL` (0x44200) | [31] enable, [24] audio codec, [23] DE_PCH, [22] DE_MISC, [21] DE_HPD, [20] DE_PORT, [16 + pipe] DE_PIPE A-D |
| GU misc (version 11+) | `GEN11_GU_MISC_ISR/IMR/IIR/IER` (0x444F0/4/8/C) | [27] GSE (OpRegion ASLE request, 8.6) |
| DE pipe | `GEN8_DE_PIPE_ISR/IMR/IIR/IER(pipe)` (0x44400/4/8/C + 0x10 x pipe) | per-pipe events, 14.2 |
| DE port | `GEN8_DE_PORT_ISR/IMR/IIR/IER` (0x44440/4/8/C) | AUX done, Broxton hot-plug and GMBUS, DSI TE, CMTG vblank |
| DE misc | `GEN8_DE_MISC_ISR/IMR/IIR/IER` (0x44460/4/8/C) | PSR, GSE (below 11), PM demand, register-access timeout, DBUF overlap |
| DE HPD (version 11+) | `GEN11_DE_HPD_ISR/IMR/IIR/IER` (0x44470/4/8/C) | Type-C and Thunderbolt hot-plug (versions 11-13) |
| PICA (version 14+) | `PICAINTERRUPT_ISR/IMR/IIR/IER` (0x16FE50/4/8/C) | Type-C hot-plug and AUX of the PICA ports; reaches the CPU through the south display |
| South display | `SDEISR/IMR/IIR/IER` (0xC4000/4/8/C) | PCH hot-plug, GMBUS, PICA cascade (version 14+) |

Every leaf group has the same four registers: ISR is the live (unlatched) state, IMR masks an event from IIR (1 = masked), IIR
latches unmasked events (write 1 to clear), IER selects which IIR bits raise the interrupt. The display interrupt is level
triggered: a bit stays asserted while any enabled IIR bit is set.

Reset of a group (before install, on suspend, when the well holding it powers off): IMR = 0xFFFFFFFF, IER = 0, then write IIR =
0xFFFFFFFF twice, each followed by a read of IIR (one write may leave a second queued event). Init: check IIR reads 0 (if not, clear it
as above and report it), write IER, then IMR, then read IMR to post the writes.

Top-level handler, version 11+ integrated:

1. Write `GEN11_GFX_MSTR_IRQ` = 0, read it back: the value is the set of pending level indications. If 0, re-enable (write bit 31)
   and return "not ours".
2. Service GT units.
3. If bit 16 (DISPLAY): read `GEN11_DISPLAY_INT_CTL`, write 0 to it, service the display (below), write bit 31 back.
4. If bit 29 (GU_MISC): read `GEN11_GU_MISC_IIR`, write the value back to clear it.
5. Write `GEN11_GFX_MSTR_IRQ` = bit 31. Then act on GU_MISC (GSE -> OpRegion ASLE handling) outside the masked window.

Discrete parts (DG1 and later): write `DG1_MSTR_TILE_INTR` = 0, read it; if 0, re-enable and return; write the value back to ack;
only tile 0 is handled: read `GEN11_GFX_MSTR_IRQ` and write the value back to ack it, then proceed as steps 2-4; finally write
`DG1_MSTR_TILE_INTR` = bit 31. Handling tile 0 alone is complete for the display: the display engine, its MMIO, its pcode mailbox
and its buffers (DSB, framebuffers in local memory) belong to the root tile, and no part that has a display has more than one tile
(in `xe_pci.c` the only device with a remote tile, Ponte Vecchio, has no display; ATS-M has none either). Version 9-10: write
`GEN8_MASTER_IRQ` = 0, read it, service GT and then the display sources indicated
by bits [23:16], write bit 31 back.

Display service order (all versions): DE_MISC, DE_HPD (11+), DE_PORT, each pipe whose bit is set, then DE_PCH. For each, read IIR,
write the same value back to clear it before acting on the bits (an IIR that reads 0 although the parent bit was set is a spurious
indication; ignore it). The PCH branch with PICA (version 14+): save `PICAINTERRUPT_IER`, write it 0, read `PICAINTERRUPT_IIR` and
write it back if non-zero, write `SDEIIR` back, restore `PICAINTERRUPT_IER`; then act on PICA bits first, then on SDE bits. Clearing
the PICA IER around the SDE ack prevents a new PICA event from being lost between the two acks.

Postinstall (driver load and resume), version 11+:

1. Reset every group above (pipes only where the pipe's power well is on).
2. DE_PIPE (for each pipe whose well is on): unmask the fault bits of the version (below), CRC done, the DSB interrupts (versions with
   DSB), the pipe DMC interrupt (version 20+); enable those plus vblank, FIFO underrun and plane 1 flip done. Vblank is unmasked on
   demand (only while someone waits for vblank).
3. DE_PORT: unmask and enable the AUX bits of the version (none on 20+, where AUX comes through PICA); Broxton/Gemini Lake add GMBUS and
   the hot-plug bits; versions 11-13 add DSI0/DSI1 TE if the VBT describes a DSI panel.
4. DE_MISC: `EDP_PSR`; below 11 the GSE bit; version 14+ `PMDEMAND_RSP`, `PMDEMAND_RSPTOUT_ERR` and `RM_TIMEOUT`; version 20+
   `DBUF_OVERLAP_DETECTED`.
5. DE_HPD (versions 11-13): enable the TC and TBT hot-plug bits of the ports that exist; the IMR is opened by the hot-plug setup.
6. PICA (version 14+): unmask the AUX bits; enable AUX, DP-alt hot-plug and TBT hot-plug.
7. SDE: unmask GMBUS (and on 14+ the PICA cascade bit); IER = 0xFFFFFFFF; hot-plug bits are unmasked by the hot-plug setup (14.3).
8. Write `GEN11_DISPLAY_INT_CTL` = bit 31 (enable) and enable the top level.

Pipe interrupt state is lost when a pipe's well (the wells with `irq_pipes` in the PowerWells companion) powers off: reset that pipe's
group just before the well is disabled, and program IMR/IER again (step 2, with vblank enabled if anyone is waiting) right after it is
enabled. On display versions 14 through 35, around those two points also apply Wa_22021048059: after the enable, clear the DSS clock
gating disable bits for pipes A-D in `CLKGATE_DIS_DSSDSC` (0x46548, bits 25, 27, 29 and 31); before the disable, set them.

### 14.2 Bits and actions

`GEN8_DE_PIPE_*` bits:

| Bit | Event | Versions |
|---|---|---|
| 31 | FIFO underrun | all |
| 29 | CRC error | all |
| 28 | CRC done (12.16.8) | all |
| 26 | pipe DMC interrupt | 12+ |
| 25 | pipe DMC fault | 12-14 |
| 24 | pipe DMC ATS fault (14); flip queue done (12-13) | 12-14 |
| 22, 21 | plane 7, plane 6 fault | 11-12 |
| 20 | plane 5 fault | 11+ |
| 19 | undelayed vblank | 12+ |
| 18 | plane 7 flip done (11-12); plane ATS fault (14+) | |
| 17 | plane 6 flip done (11-12); pipe DMC flip queue done (14+) | |
| 16 | plane 5 flip done | 11+ |
| 15, 14, 13 | DSB 2, 1, 0 done | 12+ |
| 11 | cursor fault | all |
| 10, 9, 8, 7 | plane 4, 3, 2, 1 fault | all |
| 6, 5, 4, 3 | plane 4, 3, 2, 1 flip done | all |
| 2 | scan line event | all |
| 1 | vsync | all |
| 0 | vblank | all |

Fault bits enabled per version: 9-10 cursor and planes 1-4; 11 adds planes 5-7; 12 adds the pipe DMC fault; 13 (and 12 parts with
fewer planes) cursor, planes 1-5, pipe DMC fault; 14 adds plane ATS and pipe DMC ATS faults; 20+ cursor, planes 1-5 and plane ATS
fault. A fault means a plane (or the pipe DMC) fetched through an invalid GTT/DPT or ATS translation: report it with the plane's live
surface address and treat it as a driver bug; the hardware keeps scanning.

Actions on the other pipe bits:

- Vblank: advance the vblank count and timestamp (14.4) and complete pending page-flip events whose flip has latched.
- Plane 1 flip done: completes an asynchronous flip (the only flip-done bit the driver enables).
- DSB n done: the DSB program finished (10.1); wake its waiter.
- Pipe DMC interrupt (version 20+): read `PIPEDMC_INTERRUPT` (0x5F190 + 0x400 x pipe), write the value back. Bit 3: flip queue
  programming done (10.2); deliver the flip event. Bits 1/0: GTT/ATS fault, bit 2: error. On all versions, a non-zero interrupt vector
  in `PIPEDMC_STATUS` [15:8] (0x5F06C + 0x400 x pipe) with no other cause is an error report from the pipe DMC (1 = scan line compare
  error, 2 = DC6v / flip queue overlap error; Lunar Lake A0 reports flip queue programming done as 0xFF).
- CRC done: read the result (12.16.8).
- FIFO underrun: see 15.6.

`GEN8_DE_PORT_*` bits:

| Bit | Event | Versions |
|---|---|---|
| 31, 30 | DSI1, DSI0 non-TE | 11-13 |
| 29, 28 | AUX F, AUX E done | 11 |
| 27, 26, 25 | AUX D, C, B done | 9-10 |
| 24, 23 | DSI1, DSI0 TE | 11-13 |
| 17, 14 | CMTG B, CMTG A vblank | 35 |
| 13-8 | AUX USBC6-1 done (Tiger Lake numbering); AUX E [13] and D [12] on version 13 | 12-13 |
| 5, 4, 3 | Broxton/Gemini Lake hot-plug C, B, A | 9 (BXT/GLK) |
| 2, 1, 0 | AUX C, B, A done (12+); [1] GMBUS on BXT/GLK; [0] AUX A on 9-11 | |

AUX bits used per version: 9-10 A-D; 11 A-F; 12 A-C and USBC1-6; 13 A, B, C (= USBC1 numbering used for D/E on ADL-P), D, E and USBC1-4;
14 A and B only (Type-C AUX is in PICA); 20+ none. AUX done wakes the AUX transfer waiting in 12.16.1.

DSI TE (versions 11-13, command mode panels): find the DSI transcoder: if `TRANS_DDI_FUNC_CTL2` of DSI transcoder 0 has port sync
enabled (dual link), a TE on either DSI port belongs to transcoder DSI 0; otherwise DSI0 TE -> DSI 0, DSI1 TE -> DSI 1. Ignore it unless
`DSI_TRANS_FUNC_CONF` of that transcoder selects command mode with TE gating. Read the pipe from `TRANS_DDI_FUNC_CTL` (input select),
deliver a vblank for it, and clear bit 31 of `DSI_INTR_IDENT_REG` (0x6B074 for DSI 0, 0x6B874 for DSI 1) by writing it back. The
TE source is unmasked in `DSI_INTR_MASK_REG` (0x6B070 / 0x6B870) bit 31 (12.15.1).

`GEN8_DE_MISC_*` bits:

| Bit | Event | Versions | Action |
|---|---|---|---|
| 29 | register access timeout | 14+ | read `RM_TIMEOUT_REG_CAPTURE` (0x420E0): the offset of the access that timed out; report |
| 27 | PM demand response timeout (14+); GSE (9-10) | | 14+: report, then treat as a response; 9-10: OpRegion ASLE request (8.6) |
| 19 | eDP PSR | all | per PSR transcoder read and clear `TRANS_PSR_IIR` (0x60818 + transcoder, version 12+) or `EDP_PSR_IIR` (0x64838, 9-11; mask `EDP_PSR_IMR` 0x64834) and handle (12.11) |
| 3 | PM demand response | 14+ | wake the PM demand waiter (15.4) |
| 1 | DBUF overlap detected | 20+ | two planes' DBUF allocations overlap; report (driver bug) |

`GEN11_DE_HPD_*` bits (versions 11-13): [16 + n] Type-C port n (n = 0..5 for TC1-TC6) hot-plug (DP-alt), [n] Thunderbolt hot-plug of
port n. Pulse type in `GEN11_TC_HOTPLUG_CTL` (0x44038) and `GEN11_TBT_HOTPLUG_CTL` (0x44030): 4 bits per port (port n at bits 4n+3..4n):
8 = detection enable, 2 = long pulse seen, 1 = short pulse seen; write the value back to clear the status.

`PICAINTERRUPT_*` bits (version 14+): [19:16] DP-alt hot-plug TC4-TC1 (bit 16 + n), [11:8] AUX done TC4-TC1, [7:6] AUX done DDI B and
A (version 20+), [3:0] Thunderbolt hot-plug TC4-TC1. Pulse type in `XELPDP_PORT_HOTPLUG_CTL(tc)` (0x16F270 + 0x200 x tc): [6] TBT
detection enable, [5] TBT long, [4] TBT short, [2] DP-alt detection enable, [1] DP-alt long, [0] DP-alt short; write the value back to
clear.

`SDE*` bits (south display): Ice Point and later: [31] PICA cascade (version 14+), [24 + tc] Type-C legacy hot-plug (DG2: [25 + tc]),
[23] GMBUS, [16 + n] hot-plug of combo DDI pin n (A = 0). Sunrise Point / Cannon Point / Comet Point: [25] port E, [24] port A, [23:21]
ports D, C, B hot-plug, [17] GMBUS. `SERR_INT` (0xC4040) holds south error bits that the driver does not use on these PCHs.

### 14.3 Hot-plug

#### 14.3.1 Pins

Each output has a hot-plug pin. Pin per port:

| Platform | Mapping |
|---|---|
| Skylake class (Sunrise/Cannon/Comet Point PCH) | port n -> pin n (A-E); with a Tiger Point PCH (some Comet Lake boards) the Ice Lake mapping |
| Broxton / Gemini Lake | ports A-C -> pins A-C in `GEN8_DE_PORT` (no PCH) |
| Ice Lake | A, B -> DDI pins A, B; C-F -> TC1-TC4 |
| Jasper / Elkhart Lake | A-C -> DDI pins; port D (sharing PHY A) uses pin A |
| Tiger Lake, ADL-P, version 14+ | A-C (or A, B) -> DDI pins; Type-C ports -> TC1-TC6 / TC1-TC4 |
| Rocket Lake | DDI pins A, B, then C and D for the next ports, unless the PCH is Tiger Point (then TC1, TC2) |
| DG1 | A, B -> DDI A, B; Type-C-numbered ports -> DDI pins C, D |
| ADL-S, DG2, version 13 discrete-like layouts | ports numbered D and later -> DDI pins D, E (the "D_XELPD" ports) |

Skylake has no north (CPU-side) hot-plug: port A (eDP) is on the PCH like the others.

#### 14.3.2 Enabling detection

South display, Sunrise/Cannon/Comet Point (`PCH_PORT_HOTPLUG`, 0xC4030, and `PCH_PORT_HOTPLUG2`, 0xC403C):

| Port | Enable | Status [long, short] | Invert (Broxton only, VBT flag) |
|---|---|---|---|
| A | bit 28 | [25:24] | bit 27 |
| B | bit 4 | [1:0] | bit 3 |
| C | bit 12 | [9:8] | bit 11 |
| D | bit 20 | [17:16] | - |
| E (`PCH_PORT_HOTPLUG2`) | bit 4 | [1:0] | - |

Status values: 1 = short pulse, 2 = long pulse (both may be set). Broxton/Gemini Lake use the same register layout and bits for ports
A-C but report through `GEN8_DE_PORT`. Sequence: on Cannon Point set `SOUTH_CHICKEN1` (0xC2000) `CHASSIS_CLK_REQ_DURATION` [11:8] = 0xF
(Wa #1179, avoids a hard hang on hot-plug); on Cannon Point and later write `SHPD_FILTER_CNT` (0xC4038) = 0x1D9; program SDE IMR for the
pins in use; set the enable bits of the pins of existing encoders.

Ice Point and later (`SHOTPLUG_CTL_DDI`, 0xC4030; `SHOTPLUG_CTL_TC`, 0xC4034): 4 bits per pin (pin n at bits 4n+3..4n): 8 = enable,
4 = output data (unused), [1:0] = status (1 short, 2 long). Sequence: `SHPD_FILTER_CNT` = 0xF8 (250 µs filter; the DP 1.4a timing for
short pulses); DG1: set the invert bits for DDI A-D in `SOUTH_CHICKEN1` (bits 15-18); Meteor Point (version 14 PCH): set the invert bits
for DDI A-C, TC1-TC4 (bits 23-26), DDI D (bit 27) and DDI E (bit 28); program SDE IMR; set the enable nibbles. The Lunar Lake class
south display (version 20+) is programmed the same way without the filter or invert writes.

North side: versions 11-13 open `GEN11_DE_HPD_IMR` for the TC/TBT pins and set the enable nibbles in `GEN11_TC_HOTPLUG_CTL` and
`GEN11_TBT_HOTPLUG_CTL`. Version 14+ opens `PICAINTERRUPT_IMR` for the DP-alt/TBT pins and sets bits 6 and 2 of
`XELPDP_PORT_HOTPLUG_CTL(tc)` for every TC pin that has an encoder (and clears them for the others).

#### 14.3.3 Handling a pulse

1. From the IIR bits, find the pins that fired. Read the matching hot-plug control register and write the value back (clears the
   status bits, which are write-1-to-clear, without touching the enables).
2. Classify each pin: long pulse if its long-status bit is set, else short. A long pulse is a connect or disconnect; a short pulse is a
   DisplayPort sink IRQ (read the DPCD service IRQ vectors, link status, MST messages, CP_IRQ for HDCP, PSR errors).
3. Storm detection: per pin, count events in a 1000 ms window (a long pulse counts 10, a short pulse 1; short pulses are counted only
   if MST is not in use on the port, since MST sideband traffic generates them legitimately). When the count exceeds the threshold (50),
   mark the pin "disabled", mask it, and fall back to polling the connector; re-enable it after 2 minutes.
4. Defer the actual detection to a thread. For a long pulse, detect the connector (for Type-C ports first update the PHY mode, 12.7).
   If the detection says the link is not stable yet, retry it after 1000 ms.
5. Live connection state for detection: version 11+ non-Type-C and Skylake: the pin's `SDEISR` bit; Broxton/Gemini Lake: the
   `GEN8_DE_PORT_ISR` hot-plug bit; Type-C: the live-status sources of 12.7.

DP short pulses on eDP during PSR, and pulses while the port's PPS/VDD is being switched, are expected; HDMI has no short pulses.

### 14.4 Vblank counter and timestamps

Use `PIPE_FRMCOUNT` as the hardware vblank counter (full 32 bits; it counts frames while the pipe runs). Vblank interrupts are needed
only while someone waits; disable them otherwise, because an unmasked vblank keeps the display out of DC states. Vblank timestamps:
take the scan-out position (12.1.3, `PIPEDSL` with the per-version offset) and convert it to time with the mode's line time. On
version 20+ with the DMC wakelock enabled, the pipe registers are in the ranges that need the wakelock (6.5) while a DC state is
allowed.

## 15. Power, clocks, thermal, reset

### 15.1 Power wells

The display is split into power wells. The DMC and the punit own the hardware state; the driver expresses its need through request
bits. The per-platform list of wells, their order and indices, and which functions each serves, is in the PowerWells companion.
Enable wells in the listed order and disable them in reverse. Generic rule: a function may be used only while every well in its
"power domain" is on, and a register of a well that is off reads 0 or all ones and drops writes.

Request register groups (four registers per group, one per requester; the driver uses the DRIVER register):

| Group | BIOS | DRIVER | KVMR | DEBUG | Wells |
|---|---|---|---|---|---|
| Main | 0x45400 | 0x45404 | 0x45408 | 0x4540C | PG1-PG5, PW A-D, MISC_IO, version 9 DDI IO wells |
| AUX (11+) | 0x45440 | 0x45444 | - | 0x4544C | AUX wells |
| DDI (11+) | 0x45450 | 0x45454 | - | 0x4545C | DDI IO wells |

(`HSW_PWR_WELL_CTL5` 0x45410 and `CTL6` 0x45414 are debug registers that the driver does not use.) For a well with index i: request
bit = 2i + 1, state bit = 2i. A well is on when any requester asks for it and the hardware has finished; the driver considers its own
request on when both its request bit and the state bit are set. On Skylake-class parts (not Broxton), for PG1 and MISC_IO also treat a
BIOS request as "on" (the DMC firmware sets it on DC exit).

Index constants (the PowerWells companion lists them per platform):

| Group | Version 9-10 | Version 11 | Version 12+ (Tiger Lake numbering) | Version 13 (ADL-P/DG2 additions) |
|---|---|---|---|---|
| Main | MISC_IO 0, DDI A/E 1, DDI B-D 2-4, AUX A-C 8-10 (Gemini Lake), PG1 14, PG2 15 | PG1-PG4 0-3 | PG1-PG5 0-4 | PW A-D 5-8 |
| AUX | - | A-F 0-5, TBT1-TBT4 8-11 | A-C 0-2, TC1-TC6 3-8, TBT1-TBT6 9-14 | AUX D/E (XELPD) 7, 8 |
| DDI | - | A-F 0-5 | A-C 0-2, TC1-TC6 3-8 | DDI D/E (XELPD) 7, 8 |

`SKL_FUSE_STATUS` (0x42000): [31] fuse download done; bit 27 - n = power gate n fuse distribution done (PG0 bit 27 ... PG4 bit 23).

Enable, main group well:

1. Wells with the `has_fuses` flag that are PG1: wait for PG0 fuse distribution (1 ms). On ADL-P before PG1 also set
   `DISABLE_FLR_SRC` (bit 15) in `GEN8_CHICKEN_DCPR_1` (0x46430) (Wa_16013190616).
2. Set the request bit in the DRIVER register.
3. Wait for the state bit: poll up to 1 ms (wells with a longer `enable_timeout` up to that many ms, e.g. 500 ms for the ADL-P Type-C
   AUX wells, Wa_14017248603); wells with `fixed_enable_delay` (DG2, ADL-P AUX) do not poll: wait 600-1200 µs.
4. `has_fuses`: wait for this power gate's fuse distribution bit (1 ms).
5. Reprogram the pipe interrupts of `irq_pipes` (14.1); if the well has `has_vga`, re-disable the VGA plane (12.16.9).

Disable: reset the pipe interrupts of `irq_pipes`, clear the DRIVER request bit, then wait (1 ms) for the state bit to clear, but only
if no other requester (BIOS, KVMR, DEBUG) holds it; a well kept on by another requester stays on and is not an error.

Take-over at load: for every well whose BIOS register request bit is set, set the same bit in DRIVER, then clear it in BIOS, so the
driver alone controls it (7.2).

AUX wells, version 11+:

- Combo PHY AUX (Ice Lake): set the request bit; set `ICL_LANE_ENABLE_AUX` (bit 0) of `ICL_PORT_CL_DW12` of the PHY; wait for the
  state bit; Wa #1178: for AUX A or B that is not driving eDP, set `O_FUNC_OVRD_EN` and `O_LDO_BYPASS_CRI` in `ICL_PORT_TX_DW6_AUX`.
  Disable: clear the lane enable, then the request.
- Type-C AUX (11-13): set or clear `DP_AUX_CH_CTL.TBT_IO` (bit 11) for the TBT/non-TBT flavour; set the request bit. Ice Lake legacy
  ports: exit TC-cold with pcode command `ICL_PCODE_EXIT_TCCOLD` (0x12), retrying up to 3 times 1 ms apart, then wait 1 ms. Wait for the
  state bit (a timeout is expected for a TBT well or after a TC-cold exit; do not treat it as fatal). Version 12+, non-TBT: poll the
  Dekel `DKL_CMN_UC_DW_27` microcontroller health bit every 100 µs for up to 1 ms.
- `TC_COLD_OFF` pseudo-well (Tiger Lake class): pcode `TGL_PCODE_TCCOLD` with "block" on enable and "unblock" on disable; a reply
  with the "exit failed" flag set on block is a failure; up to 3 tries 1 ms apart.
- Version 14+ AUX wells (`xelpdp_aux`): set `XELPDP_DP_AUX_CH_CTL` bit 19 (`POWER_REQUEST`); with the LT PHY (version 35) poll bit 18
  (`POWER_STATUS`) for 2 ms on enable and for clear for 1 ms on disable; otherwise wait a fixed 600 µs after enabling and 10 µs after
  disabling.
- Version 20+ PICA well: `XE2LPD_PICA_PW_CTL` (0x16FE04) bit 31 request, bit 30 status; wait for the status to follow (1 ms) both ways.

Broxton/Gemini Lake DPIO common lane wells: enabling one initialises that PHY (12.6.2), disabling it uninitialises it.

"DC off" pseudo-well: while on, DC states are disabled (15.2); its "enable" is the DC disable sequence and its "disable" re-allows the
target DC state.

Power domains that need care: the VDSC engine of pipe A on version 12 (except Rocket Lake) lives in PW2, not PW1 (12.10); audio MMIO
needs PG2 (or PW A on 13+) during probing; the transcoder EDP / pipe A path is in PG1 on 11+, so an eDP-only configuration can run
with PG2 off (a precondition of DC5/DC6).

### 15.2 DC states

`DC_STATE_EN` (0x45504):

| Bits | Field |
|---|---|
| 1:0 | deepest DC state allowed: 0 none, 1 up to DC5, 2 up to DC6, 3 up to DC3CO |
| 3 | DC9 enable (Broxton/Gemini Lake, version 11+) |
| 10 | CMTG 0 DC mask (read only; version 13+ except DG2) |
| 11 | CMTG 1 DC mask (read only; version 20+) |
| 20 | `HOLD_PHY_PG1_LATCH` (version 14) |
| 21 | `HOLD_PHY_CLKREQ_PG1_LATCH` (version 14) |
| 29 | DC3CO status (read only) |

`DC_STATE_DEBUG` (0x45520): bit 0 mask cores, bit 1 mask memory up; both are set once after the DMC is loaded (8.4) and never
cleared.
Version 35: `DC_COUNT_EN` (0x457B4) bit 31 enables the residency counters; `DC_STATE_DC3CO_RESIDENCY` (0x457B8).

Writing `DC_STATE_EN`: write the value; then loop: read it back; if it differs from the written value (ignoring the read-only bits
10, 11 and 29), write again and restart the reread count; stop after 6 consecutive matching reads or 100 rewrites, and report a
failure if the last read still differs. (The DMC sometimes overwrites an early write while it is exiting a DC state.) Before changing
the state, if the current value differs from what was last written, the DMC ignored a request: report it.

Allowed mask and maximum per platform:

| Platform | States the register may hold | Deepest state allowed by default |
|---|---|---|
| Version 35 | DC5, DC6, DC3CO, DC9 | DC6 and DC3CO (level 4) |
| Versions 20-30 | DC5, DC6, DC3CO, DC9 | DC6 (level 2) |
| DG2 | DC5, DC6, DC3CO, DC9 | DC5 (level 1) |
| DG1 | DC5, DC6, DC3CO, DC9 | DC5 and DC3CO (level 3) |
| Versions 12-13 integrated | DC5, DC6, DC3CO, DC9 | DC6 and DC3CO (level 4) |
| Version 11 | DC5, DC6, DC9 | DC6 |
| Broxton / Gemini Lake | DC5, DC9 | DC5 |
| Skylake class | DC5, DC6 | DC6 |

Levels: 1 = DC5, 2 = DC6, 3 = DC3CO + DC5, 4 = DC3CO + DC6. DC9 is always allowed where it exists. The Linux driver uses DC3CO only on
version 35 (the CMTG of 12.12 keeps eDP timing while in DC3CO): its DC3CO support check requires display version 35 or later. On
12-13 the level-4 default puts DC3CO in the allowed mask, but the driver never selects it as the target.

The TGL PRM ("eDP Sequences for Display C3 Clock Off") documents DC3CO on version 12 (Tiger Lake) as a supported state:

- In DC3CO the hardware turns off the CD clock PLL, DBUF power and panel fitter power while PSR2 is idle between frame updates, and
  runs the CD clock from a slower SoC clock so that registers stay reachable. It enters when software allows it and PSR2 is idle,
  and leaves when software disallows it or PSR2 must send an update. It is driven by the DMC program, which must be loaded first
  and is lost on DC9, cold boot, warm reset, function level reset and suspend/hibernate.
- Requirements: eDP only, on pipe A with DDI A (pipe A with DDI B does not work); audio codec idle and disabled; every external
  output and the WD transcoders disabled; backlight not driven from the display utility pin (the south display PWM is fine); PSR2 with
  deep sleep disabled (`PSR2_CTL` idle frames = 0); DC5 and DC6 not allowed at the same time. Software chooses between DC3CO and
  DC5/DC6 from the flip rate: DC5/DC6 save more but need several idle frames in a row (typically 4) for PSR2 deep sleep, which video
  playback does not give.
- Allow: (1) load the DMC (8.4) if it is not loaded; (2) set `DC_STATE_EN` [1:0] = 0 (DC states off), disable PSR2, set its idle
  frames to 0, re-enable PSR2; (3) program `TRANS_EXITLINE` (0x60018 + transcoder offset): `EXITLINE_ENABLE` bit 31 and in [12:0] the
  early-exit line = ceil(200 µs / line time) + 1, where 200 µs covers polling, firmware run time, DBUF power-up, PLL lock and margin;
  (4) set the "Display Clock Off Enable" bit of `DC_STATE_EN`.
- Disallow: (1) write 0 to the DC3CO status bit (`DC_STATE_EN` bit 29); (2) clear "Display Clock Off Enable"; (3) wait the exit time
  (200 µs) before touching PLLs or DBUF; (4) disable PSR2, restore its idle frames, and re-enable it if it is still wanted.
- Disallow DC3CO before any mode set, AUX transaction, PLL or DBUF programming, and allow it again afterwards.

The PRM names the DC3CO enable as a bit of its own ("Display Clock Off Enable"), separate from the "Dynamic DC State Enable" field
[1:0], and its position is in the Tiger Lake register volume only. The ICL register volume (vol 2c part 1, `DC_STATE_EN`) lists
[1:0] with values 0-2 only, bit 3 DC9 allow, bit 31 "mode set in progress" (gates DMC start requests while software sets a mode) and
bits 4, 8, 9 as hardware-owned; mainline Linux encodes DC3CO as value 3 in [1:0] and uses it on version 35 only. Which encoding a
version 12-13 part expects is (unverified); whether a given part and DMC firmware reach DC3CO with this sequence can only be seen on
hardware; the check is in 19.

What the TGL PRM ("Sequences for Display C5 and C6") states about DC5 and DC6 beyond the above: in DC5 the hardware switches off
power wells and PLLs and saves their registers; it is entered when allowed, only the permitted wells are on (PG3 and above must be
off, the DMC refuses entry otherwise) and all pipes are off or the remaining low-power pipe is in PSR. DC6 additionally removes power
and needs the power controller's agreement; it is required for S0ix. The pipe 3D LUT contents are lost in DC5 and DC6. Port A's
combo PHY programming survives DC6; the other combo PHYs may lose theirs, so after leaving DC6 re-run their initialisation (12.6.1)
and re-enable their AUX IO power before using them. Never switch directly between "up to DC5" and "up to DC6": go through "disabled"
and reload the DMC program in between. MMIO accesses are slower while DC5/DC6 are allowed, so disallow them around a batch of
register writes. DC5 and DC6 are not supported while a MIPI DSI output is enabled.

Choosing the target: the deepest allowed of DC6, DC5, DC3CO, none (in that order). DC3CO instead of DC6 when: exactly one pipe is active,
it drives eDP, the pipe/port pair is A/A or B/B (version 35) or both are A or B (other versions), it is not part of a joiner, PSR2 deep
sleep is not used, and there is a DC3CO trigger: link-off-between-frames (ALPM LOBF), Panel Replay with an adaptive-sync SDP, or PSR2
selective update. Adaptive-sync SDP frame skipping disables DC3CO. When leaving DC3CO for DC6 on version 35, the CMTG configuration is
lost and must be restored before the next commit (12.12).

Allowing a DC state after the last user of the "DC off" well goes away: wait (17 ms for DC6, 1 ms for DC3CO) before allowing it, so
that short gaps between users do not cycle DC entry and exit. A DC3CO exit needs 6 frame times of idleness before it is re-armed by
PSR.

Enable DC5 (and DC3CO):

1. PG2 (version 12: PG3) must be off and the DMC firmware loaded (8.4); DC5/DC6 cannot be entered with the firmware missing.
2. Skylake class (not Broxton/Gemini Lake): Wa #1183: set `SKL_SELECT_ALTERNATE_DC_EXIT` (bit 30) in `GEN8_CHICKEN_DCPR_1` (0x46430).
3. Version 20+: enable the DMC wakelock (6.5).
4. Write the new `DC_STATE_EN` with the rewrite loop; tell PSR that DC5/DC6 are possible.

Enable DC6: as DC5, and the utility pin (`UTIL_PIN_CTL`) must not be in PWM mode (backlight through the utility pin blocks DC6).

Disable (DC off well on):

1. Take the DMC wakelock (version 20+), write `DC_STATE_EN` with bits 1:0 = 0 using the loop.
2. If the previous state was DC5, DC6 or DC3CO, disable the wakelock.
3. Unless the previous state was DC3CO (which does not lose them), verify the state the DMC restored: the CD clock configuration matches
   what the driver programmed (12.8), the DBUF slices that should be on are on, and the Broxton PHYs are still initialised; on version
   11+ re-run combo PHY initialisation for every PHY except A, because the DMC restores context only for port A.

DC9 (Broxton/Gemini Lake, version 11+, only from suspend): Broxton/Gemini Lake reset every panel power sequencer state first (12.16.4)
because DC9 loses it. Enable: assert DC5/DC6 are off, write `DC_STATE_EN` with bit 3 set. Disable: clear bit 3; on Broxton/Gemini Lake
unlock the PPS registers again.

### 15.3 Suspend, resume and runtime suspend

System suspend:

1. Disable all outputs (atomic commit to off), flush DMC/PSR work, disable hot-plug and interrupts.
2. If the platform supports S0ix, DC9 is not allowed and the DMC is loaded, leave the display core as it is (the DMC preserves it in
   DC6). Otherwise uninitialise the core (7.1 reverse).
3. Late in suspend (version 11+ and Broxton/Gemini Lake): enable DC9. Wa_14010685332 (PCH from Cannon Point up to before DG1, i.e. CNP
   to TGP): set `SBCLK_RUN_REFCLK_DIS` (bit 7) in `SOUTH_CHICKEN1` before entering.

Resume:

1. Early: clear the Wa_14010685332 bit; disable DC9; sanitize the power wells (any well the firmware turned on without a user is
   turned off); re-initialise the core (7.1) and reload the DMC if its program memory was lost (8.4).
2. Re-enable interrupts and hot-plug, restore the CD clock and outputs (full mode set from the saved state), re-allow DC states.

Runtime suspend (the GPU goes to D3 while the display is idle and all outputs are off or in a state that survives DC9): uninitialise the
core, enable DC9. Runtime resume: disable DC9, initialise the core, then allow DC6 (or DC5 where DC6 is not supported) again if the DMC
is loaded.

Hot-plug while runtime suspended: hot-plug interrupts are not reliable once the device is in D3. Unless the PCI device can wake the
system with PME, the reference driver switches every hot-plug-capable connector to polling (every 10 s) at runtime suspend and back
to interrupts at runtime resume. On runtime suspend it also tells the OpRegion firmware that the adapter is in state "D1" (which
current firmware reads as "runtime suspended", 8.6).

The TGL PRM ("Hot Plug Detection", "Resets and Power States", "Type-C" connect and disconnect flows) states: hot-plug interrupts can be
missed across cold boot, warm reset, S3/S4, DC9, function level reset and the hand-over from the GOP/VBIOS; after any of them enable
`HOTPLUG_CTL` and the interrupt registers first, then read the live state of every port (for Type-C ports `PORT_TX_DFLEXDPPMS`,
`PORT_TX_DFLEXDPCSSS` and `PORT_TX_DFLEXDPSP`) and process any connect or disconnect that was missed, unless a real interrupt arrives
for that port meanwhile. Before entering DC9, D3, S3, S4 or S5 (or unloading), software must abort a Type-C connect in progress and
give an "early disconnect" for every connected Type-C port, because it cannot answer the Type-C subsystem during those states; the
connect flow is run again after the state is left. No PRM says whether a south-display (PCH) hot-plug event raises PME from D3, so
polling (or the live-state check on runtime resume) is the documented safe behaviour; see 19 for the hardware check.

### 15.4 PM demand (version 14 and later)

On version 14+ the driver does not tell pcode about CD clock and voltage changes through the mailbox (12.8); it publishes the display's
resource needs in PM demand registers and the punit grants them.

`XELPDP_INITIATE_PMDEMAND_REQUEST(0)` (0x45230):

| Bits | Field |
|---|---|
| 31:16 | QCLK GV bandwidth (MB/s) needed |
| 14:12 | voltage index |
| 11:8 | QCLK GV index (written 0; the punit chooses) |
| 7:4 (version 30+) / 7:6 (14-20) | active pipes |
| 5:4 (14-20) | active DBUF slices |
| 2:0 | active PHYs (non-Type-C), at most 7 |

`XELPDP_INITIATE_PMDEMAND_REQUEST(1)` (0x45234):

| Bits | Field |
|---|---|
| 31 | request enable / busy (set by the driver, cleared by the punit when done) |
| 30:20 | CD clock frequency in MHz |
| 18:8 | highest DDI clock in MHz, rounded up |
| 6:4 (14-20) | active scalers (the driver writes 7) |
| 2:0 | PLLs in use: active non-Type-C PHYs + 1, at most 7 |

Pipes and DBUF slices are capped at 3 below version 30.

Protocol, for every commit that changes any of these values:

1. Wait for the previous request: `REQUEST(1)` bit 31 clear (10 ms) and `GEN12_DCPR_STATUS_1` (0x46440) bit 26 (in-flight) clear
   (10 ms).
2. Before the plane/CD clock update: write a request equal to the field-wise maximum of the old state, the new state, and (if commits
   are not serialised) the current hardware state. After the update: write the maximum of the new and the current state. This keeps
   the grant sufficient during the transition.
3. Write a register only if its value changes; then set `REQUEST(1)` bit 31.
4. Wait up to 10 ms for bit 31 to clear: through the PM demand response interrupt (DE_MISC bit 3; bit 27 is the timeout error), or on
   version 20 by polling (Wa_14024400148).

At initialisation, after enabling DBUF slices: write the slice count (capped at 3) and request. Version 14.00 steppings A0 to C0
(Wa_14016740474): set `DMD_RSP_TIMEOUT_DISABLE` (bit 19) in `XELPD_CHICKEN_DCPR_3` (0x46438). DBUF slice enable itself: set the
slice's request bit in `DBUF_CTL_S`, wait 10 µs, check its state bit (12.9.5).

### 15.5 Clock gating and chicken bits

Apply at core initialisation and after resume (after the core is up and before outputs are enabled):

| Platform | Register | Bits | Reference |
|---|---|---|---|
| Skylake class, Broxton, Gemini Lake | `CHICKEN_PAR1_1` (0x42080) | set bit 3 `SKL_EDP_PSR_FIX_RDWRAP` | Wa #828 |
| Skylake class, Broxton, Gemini Lake | `GEN8_CHICKEN_DCPR_1` (0x46430) | set bit 13 `MASK_WAKEMEM` | |
| Skylake class, Broxton, Gemini Lake | `DISP_ARB_CTL` (0x45000) | set bit 31 `DISP_FBC_MEMORY_WAKE` | Wa #0859 |
| Skylake, Kaby Lake, Coffee Lake, Comet Lake | `CHICKEN_PAR1_1` | set bit 15 `SKL_DE_COMPRESSED_HASH_MODE` | #0390 |
| Skylake, Kaby Lake, Coffee Lake, Comet Lake, Broxton | `DISP_ARB_CTL` | set bit 15 `DISP_FBC_WM_DIS` | Wa #0562 |
| Kaby Lake, Coffee Lake, Comet Lake | `CHICKEN_PAR1_1`; `CHICKEN_MISC_2` (0x42084) | set bit 22; set bit 14 and clear bit 13 | Wa #1142 |
| Broxton | `GEN9_CLKGATE_DIS_0` (0x46530) | set bits 13 and 14 (PWM1/PWM2 gating disable) | |
| Broxton | `RM_TIMEOUT` (0x42060) | 950 µs (field value per the Registers companion) | |
| Gemini Lake | `GEN9_CLKGATE_DIS_0` | set bits 13 and 14 | |
| Cannon Point PCH and later | `SOUTH_DSPCLK_GATE_D` (0xC2020) | set bit 13 `CNP_PWM_CGE_GATING_DISABLE` (on CNP) | Wa #1181 |
| Versions 10-12 | `GEN9_CLKGATE_DIS_0` | set bit 27 `DARBF_GATING_DIS` | Wa_14010480278 |
| Version 11 | `GEN8_CHICKEN_DCPR_1` | set bit 22 `ICL_DELAY_PMRSP` | Wa_14010594013 |
| Version 12 | `CLKREQ_POLICY` (0x101038) | clear bit 1 `MEM_UP_OVRD` | Wa_14013723622 |
| ADL-P | `GEN9_CLKGATE_DIS_5` (0x46540) | set bit 17 `DPCE_GATING_DIS` | Wa_22011091694 |
| ADL-P | `GEN8_CHICKEN_DCPR_1` | clear bit 7 `DDI_CLOCK_REG_ACCESS` | initialisation sequence |
| Version 35 | `GEN9_CLKGATE_DIS_0` | set bit 21 `DMG_GATING_DIS` | Wa_22021451799 |

Per pipe, on every pipe enable (version 11+), `PIPE_CHICKEN` (0x70038 + pipe stride): set bit 7 (per-pixel alpha bypass for 0 and 0xFF,
Wa #1153) and bit 15 (pixel rounding truncation, frame buffer pass-through, Wa_1605353570); on versions 13-29 set bit 30 (disables
underrun recovery, which must not be used there); DG2 has the opposite meaning for bit 30 and clears it; DG2 also sets bit 12
(`DG2_RENDER_CCSTAG_4_3_EN`, Wa_14010547955).

Per pipe, dynamic (version 11 only): while a pipe uses a scaler, set `DPFR_GATING_DIS` (bit 8) in `CLKGATE_DIS_PSL(pipe)` (0x46520 +
4 x pipe) (Wa_2006604312); while a pipe shows HDR output with the cursor enabled, set `CURSOR_GATING_DIS` (bit 28) there
(Wa_1604331009). Set before the plane update that needs it and clear after the update that no longer needs it.

GMBUS (Wa #0868, Skylake class PCHs and Broxton/Gemini Lake): disable GMBUS clock gating during a transfer (PCH: `SOUTH_DSPCLK_GATE_D`
bit 31; Broxton/Gemini Lake: `GEN9_CLKGATE_DIS_4` (0x4653C) bit 14) and re-enable it afterwards (12.16.1).

### 15.6 FIFO underruns, recovery and reset

A FIFO underrun means a plane's data did not arrive in time: wrong watermarks or DBUF allocation, too low CD clock or memory
bandwidth, or SAGV/package C-state latency higher than assumed. Handling:

1. On the pipe's underrun interrupt, mask it in the pipe IMR (reporting is turned off for that pipe until the next mode set, so a
   persistent underrun does not flood the CPU) and record it. FBC on that pipe is disabled (12.16.3).
2. Version 35 debug registers (read, report, then clear):
   - `UNDERRUN_DBG1` (0x70064 + pipe stride): four 6-bit plane masks (bit 0 = cursor, bit n = plane n): [29:24] DBUF block not valid,
     [21:16] DDB empty, [13:8] DBUF not filled, [5:0] below watermark 0. Write the value back to clear.
   - `UNDERRUN_DBG2` (0x70068 + stride): [31] counters frozen; if set, [30:20] frame count and [19:0] line of the underrun. Clear by
     writing bit 31.
   - `GEN12_DCPR_STATUS_1` (0x46440) bit 21: a package C-state was blocking memory (seen on one pipe only). Clear by writing it.
3. When re-enabling underrun reporting (after a mode set), clear these debug registers first, without reporting.

Underrun recovery (hardware re-fetch after an underrun): must stay disabled on versions 13-29 (`PIPE_CHICKEN` bit 30, 15.5).

GPU reset: on Gen9 and later a GPU (render/media/GuC) reset does not reset the display, so scan-out continues. A full display reset
(only used after a hang of the display itself, or a device-level reset): disable all outputs, reinitialise the display core (7.1), the
clock gating of 15.5, hot-plug and interrupts, run Wa_14022081154 (16.2) on version 30, then restore the saved atomic state with a full
mode set.

Thermal: the display has no thermal sensors of its own; the punit lowers memory or CD clock limits through the QGV/PM demand grants
(12.9.4, 15.4).

## 16. Quirks and workarounds

### 16.1 Device quirks

Machine-specific quirks, keyed by PCI device ID, subsystem vendor and subsystem device (any = wildcard):

| Device | Subsystem | Effect |
|---|---|---|
| 0x191B | 0x1179:0xF840 | panel power cycle delay (T12) at least 1300 ms |
| 0x3185, 0x3184 (Gemini Lake) | 0x8086:0x2072, 0x1849:0x2212, 0x1019:0xA94D | wait 100 ms after disabling a DDI that carried HDMI |
| 0x0F31 | 0x103C:0x220F | invert backlight brightness |
| 0x8A52 | 0x1028:0x08B0 | limit eDP to HBR2 (540000) |
| 0x7D55 | 0x103C:0x8C31 | limit eDP to HBR2 |
| 0xB081, 0xB080 | 0x1D72:0x2424 | do not use PSR2 |
| 0x7D67 | 0x1043:0x3B29 | allow the joiner on eDP |

By DMI (firmware strings): systems from "NCR Corporation" and the Thundersoft "TST178" invert brightness; Google "Lindar" with SKUs
524294 and 524295 must not use the panel power sequencer's backlight power hook.

Sink quirks keyed by PCI device, subsystem and the sink's DPCD OUI:

| Device | Subsystem | Sink OUI | Effect |
|---|---|---|---|
| 0x7D55 | 0x1028:0x0CC7 | 38:EC:11 | add 2 to the fast-wake sync precharge pulses (12.11) |
| any | 0x1028:0x0DB9, 0x1028:0x0DBA | 00:22:B9 | do not use eDP Panel Replay |
| 0x591B | 0x1558:0x9501 | 38:EC:11 | use DPCD (AUX) backlight control |
| 0x3E9B | 0x1558:0x8500 | 38:EC:11 | use DPCD backlight control |

The remaining Linux quirk entries (LVDS SSC, Acer brightness inversion, Chromebook "backlight present") are for pre-Skylake chips
([DisplayLegacy.md](DisplayLegacy.md)).

### 16.2 Workaround list

Workarounds are identified by Intel's numbers: "Wa_<14-digit id>" (lineage numbers) or "Display WA #<n>" (older short numbers). The
table gives the condition and where the change is described. Steppings use the display stepping (1.3).

| Workaround | Condition | Change | Section |
|---|---|---|---|
| #0390 | Skylake, Kaby Lake, Coffee Lake, Comet Lake | compressed hash mode | 15.5 |
| #0529 | Skylake, Kaby Lake, Broxton | FBC with a stride override: `CHICKEN_MISC_4` (0x4208C) bit 13 + stride / limit in [12:0] | 12.16.3 |
| #0531 | Skylake, Broxton, Kaby Lake, Gemini Lake | render-compressed plane wider than 3840 with panning: stride a multiple of 4 tiles | 9.2 |
| #0562 | Skylake class, Broxton | FBC watermark disable | 15.5 |
| #0731, #1159 | Skylake (#0731), Gemini Lake (#1159) | no asynchronous flips with render compression | 12.2 |
| #0828 | version 9 | `SKL_EDP_PSR_FIX_RDWRAP` | 15.5 |
| #0859 | Skylake class, Broxton, Gemini Lake | FBC memory wake | 15.5 |
| #0868 | Skylake class PCH, Broxton, Gemini Lake | GMBUS clock gating off during transfers | 15.5 |
| #0870 | Skylake, Broxton | no planar (NV12) formats on any plane | 12.2 |
| #0883 | Skylake, Broxton | FBC: set `DPFC_DISABLE_DUMMY0` (bit 8) in `ILK_DPFC_CHICKEN` (0x43224) | 12.16.3 |
| #0884 | version 9+ (used through 13) | PSR exit by writing 0 to the cursor live-surface register of the PSR pipe | 12.11 |
| #1105 | Skylake class, Broxton, Gemini Lake | FBC: linear buffers need a stride multiple of 512 bytes | 12.16.3 |
| #1125, #1126 | version 9 | watermark block/line additions for render-compressed and Y-tiled planes | 12.9 |
| #1135 | Broxton, Gemini Lake with IPC | halve the line-time watermark | 12.9 |
| #1141 | Kaby Lake, Coffee Lake, Comet Lake | IPC only with symmetric memory; +4 µs latency with IPC | 12.9 |
| #1142 | Kaby Lake, Coffee Lake, Comet Lake | arbiter fill spare bits | 15.5 |
| #1153 | version 11+ | per-pixel alpha bypass | 15.5 |
| #1175 | Gemini Lake | planes may not start within 4 pixels of the right edge or end within 4 pixels of the left edge | 12.2 |
| #1178 | Ice Lake combo AUX A/B, not eDP | AUX TX DW6 override | 15.1 |
| #1179 | Cannon Point PCH | chassis clock request duration 0xF | 14.3.2 |
| #1181 | Cannon Point PCH | PWM CGE gating disable | 15.5 |
| #1183 | Skylake class (not Broxton/Gemini Lake) | alternate DC exit select | 15.2, 12.8 |
| #1184, Wa_1406463849 | Skylake to Ice Lake | reading the CSC coefficient registers disarms a pending double-buffered update: never read them while an update is armed | 12.13 |
| #1198 | Gemini Lake and later | an extra vblank wait between FBC disable and plane updates | 12.16.3 |
| Wa_1405510057 | version 11 | HDMI YCbCr 4:2:0 at 10 bpc not allowed when (hblank end - hblank start) mod 8 = 2 | 12.5 |
| Wa_1408961008, Wa_14012656716, Wa_14017887344, Wa_14017868169 | Ice Lake, Tiger Lake, ADL | disabled watermark levels must still hold sane (copied) values | 12.9 |
| Wa_1409054076 | Ice Lake, Jasper/Elkhart Lake | DSI on pipe B with pipe A off: set `IGNORE_KVMR_PIPE_A` (bit 23) of `CHICKEN_PAR1_1` while DSI on pipe B is on | 12.15.1 |
| Wa_1604331009 | version 11 | cursor clock gating off with HDR output | 15.5 |
| Wa_1605353570 | version 11+ | pixel rounding pass-through | 15.5 |
| Wa_1606054188 | Tiger Lake, ADL-S | no source colour keying with P010/P012/P016 formats | 12.2 |
| Wa_2006604312 | version 11 | scaler clock gating off while a scaler is in use | 15.5 |
| Wa_14010480278 | versions 10-12 | DARBF gating disable | 15.5 |
| Wa_14010547955 | DG2 | `PIPE_CHICKEN` bit 12 | 15.5 |
| Wa_14010594013 | version 11 | delay PM response | 15.5 |
| Wa_14010685332 | Cannon Point to Tiger Point PCH | refclk disable around suspend | 15.3 |
| Wa_14011050563, Wa_14011264657 | version 11+ | minimum plane width (16 / bytes per pixel) + 2 pixels | 12.2 |
| Wa_14013723622 | version 12 | `CLKREQ_POLICY` memory-up override cleared | 15.5 |
| Wa_14014971492 | 14.00 A0-B0, ADL-P, Tiger Lake, with the MSO splitter and no Panel Replay | PSR2 selective update area must start at line 0 | 12.11 |
| Wa_14015401596 | versions 13-14 with VRR possible | set context latency (SCL) at least 1 line | 12.1, 12.12 |
| Wa_14015648006, Wa_16013835468 | versions 11-14 with a disabled watermark level (14015648006); version 12 with vblank start != vdisplay (16013835468) | set `LATENCY_REPORTING_REMOVED(pipe)` (bits 23-25, 31) in `GEN8_CHICKEN_DCPR_1` while PSR is active | 12.11 |
| Wa_14016740474 | 14.00 A0-C0 | PM demand response timeout disable | 15.4 |
| Wa_14017248603 | ADL-P Type-C AUX wells | 500 ms enable timeout | 15.1 |
| Wa_14024400148 | version 20 | poll for the PM demand response | 15.4 |
| Wa_15015413771 | Battlemage-class discrete (Xe2_HPD) | single fixed CD clock table entry (652800 at 38.4 MHz reference) | 12.8 |
| Wa_16011181250 | Rocket Lake, ADL-S, DG2 | PSR2 not supported | 12.11 |
| Wa_16011303918 | ADL-P A0-B0 | listed in the reference workaround table, no code uses it | - |
| Wa_16012360555 | ADL-P | program the DSI LP-to-HS wake-up guard band | 12.15.1 |
| Wa_16013190616 | ADL-P | `DISABLE_FLR_SRC` before PG1 | 15.1 |
| Wa_16018781658 | Lunar Lake A0 | pipe DMC reports flip queue done as vector 0xFF | 14.2 |
| Wa_16023981245 | versions 20.00, 30.00, 30.02 | semi-planar YUV with an odd source x needs horizontal subsampling 2 (version 35: vertical 2 as well) | 12.2 |
| Wa_16024710867 | after version 30 | DP transcoder port sync (tiled monitors) defeatured; the reference uses it only on versions 9-30 | 12.5 |
| Wa_18034343758 | version 20 and PTL (30.00) A0-B0 | when halting the pipe DMC around flip-queue programming wait 2 µs, and write `PIPEDMC_CTL` = 0 to unhalt | 10.2 |
| Wa_18037818876 | version 20 | no PSR1 with entry setup frames > 0 (PSR state machine hang) | 12.11 |
| Wa_22010492432 | Elkhart Lake B0+, version 12+ with 38.4 MHz reference | program half of the DCO fraction | 12.4 |
| Wa_22010751166 | versions 9-12 | no FBC if the plane's last line (y offset + height) is not a multiple of 4 | 12.16.3 |
| Wa_22011091694 | ADL-P | DPCE gating disable | 15.5 |
| Wa_22012279113 | ADL-P | no "SDP prior scan line" early transport indication (requires version 14) | 12.11 |
| Wa_22020299601 | version 20+ | package C latency rounded up to a multiple of the longest line time | 12.9 |
| Wa_22020432604 | versions 20-30 | package C "added wake time" field broken: add it to the latency and write 0 | 12.9 |
| Wa_22021048059 | versions 14-35 | DSS clock gating around pipe power well changes | 14.1 |
| Wa_22021451799 | version 35 | DMG gating disable | 15.5 |
| Wa_14022081154 | version 30 | see below | 16.2 |

The other numbered workarounds are described where they apply; their numbers appear in the text of sections 1.1, 7.1, 8.4, 9.2, 10.1,
12.1-12.16 (search for "Wa_" and "WA #").

Wa_14022081154 (version 30): a C10 PHY whose PLL was never enabled since power-up can disturb the others. At PLL sanitize (driver load)
and after a display reset, for every C10 PHY whose PLL is off: enable its PLL with the eDP 162000 (RBR) 4-lane state from the PllTables
companion, then disable it again.

Package C latency (Wa_22020299601 / Wa_22020432604), version 20+: `LNL_PKG_C_LATENCY` (0x46460): [12:0] latency in µs, [28:16]
added wake time. The latency written is the highest watermark-level latency in use rounded up to a multiple of the longest pipe line
time; on versions 20-30 add the wake time to the latency and write 0 to the wake time field.

## 17. Kernel-to-user interface

The Linux driver exposes the display through the generic DRM KMS interface (CRTCs = pipes, planes = universal planes and cursor,
connectors, encoders, atomic commits, dumb buffers, modifiers). The Intel-specific parts:

Ioctls (number = `DRM_COMMAND_BASE` 0x40 + the value below, all read/write):

| Ioctl | Nr | Structure | Behaviour |
|---|---|---|---|
| `I915_GET_PIPE_FROM_CRTC_ID` | 0x25 | `{ u32 crtc_id; u32 pipe; }` | returns the hardware pipe index of a CRTC; ENOENT if the CRTC does not exist |
| `I915_GET_SPRITE_COLORKEY` | 0x2A | `{ u32 plane_id, min_value, channel_mask, max_value, flags; }` | obsolete: a no-op entry that returns success (0) without touching the structure; DRM master only |
| `I915_SET_SPRITE_COLORKEY` | 0x2B | same | sets the colour key of an overlay plane; DRM master only |

Colour key flags: 1 = none (ignored), 2 = destination key, 4 = source key; both 2 and 4 together is EINVAL; any other bit is EINVAL;
the plane must be an overlay plane (ENOENT otherwise); on version 9+ only plane 2 may use destination keying (against plane 1). The
key goes to `PLANE_KEYVAL` (min value), `PLANE_KEYMAX` (max value, [23:0], plus alpha) and `PLANE_KEYMSK` (channel mask, alpha
enable) of the plane (12.2).

Connector properties:

| Property | Values | Connectors |
|---|---|---|
| "Broadcast RGB" | "Automatic", "Full", "Limited 16:235" | HDMI, DP |
| "audio" | "force-dvi", "off", "auto", "on" | HDMI, DP |
| "scaling mode" | aspect, full screen, center | eDP, DSI |
| "max bpc" | DP 6-10 or 6-12 (by version), HDMI 8-12, MST 6-12 | HDMI, DP |
| "content type" | standard DRM values | HDMI |
| "HDR_OUTPUT_METADATA" | blob | HDMI, DP |
| "vrr_capable" | read only | DP, eDP, HDMI 2.1 |
| "Colorspace" | standard DRM values | HDMI, DP |
| "Content Protection", "HDCP Content Type" | standard DRM values | HDMI, DP (12.14) |
| "privacy-screen sw-state/hw-state" | standard DRM values | eDP with an ACPI privacy screen |
| "subconnector" | DP downstream port type | DP |
| "aspect ratio" | picture aspect | HDMI |

CRTC properties: "SCALING_FILTER" (default, nearest neighbour; version 11+), "BACKGROUND_COLOR" (version 9+), "SHARPNESS_STRENGTH"
(version 20+ with at least two scalers on the pipe; 12.3), "DEGAMMA_LUT", "CTM", "GAMMA_LUT" and their size properties (12.13).

Plane properties: "rotation" (0/90/180/270 and reflect, by version and modifier, 12.2), "alpha", "pixel blend mode" (none,
pre-multiplied, coverage), "zpos" (immutable, fixed by plane id), "FB_DAMAGE_CLIPS" (selective fetch, 12.11), "SCALING_FILTER" (11+),
and the colour pipeline property on versions with plane colour management.

Modifiers accepted on planes: linear and the `I915_FORMAT_MOD_*` values 1-17 (`fourcc_mod_code(INTEL, n)`), per version as in 9.2.

Module parameters that change display behaviour (defaults are "per platform" unless said): `dmc_firmware_path` (override the DMC
file), `vbt_firmware` (load a VBT from a file), `enable_dc` (-1 auto, 0 none, 1 DC5, 2 DC6, 3 DC3CO+DC5, 4 DC3CO+DC6), `enable_dpt`,
`enable_dsb`, `enable_flipq`, `enable_sagv`, `disable_power_well` (1 = allow wells to switch off), `enable_fbc`, `enable_psr` (-1 auto,
0 off, 1 PSR1, 2 PSR2), `enable_panel_replay`, `enable_psr2_sel_fetch`, `enable_dmc_wl` (DMC wakelock), `enable_dp_mst`,
`enable_dpcd_backlight`, `enable_dc_balance`, `edp_vswing` (0 VBT, 1 low power, 2 default), `invert_brightness`.

Debug interfaces (debugfs): per-CRTC CRC capture (sources "plane1".."plane7", "pipe", "auto"), the hot-plug storm threshold, PSR and
DMC status, FIFO underrun state. A new driver needs CRC capture at least: it is how display conformance tests compare output.

## 18. Implementation checklist

Bring-up order with the test for each step. Steps marked "QEMU" have no meaning there: QEMU emulates no Intel display engine, so all of
this is tested on hardware (HIL machine) or against register traces.

1. **Identify** (1.2-1.5): read the PCI ID, the display version (1.3) and the fuse registers. Test: the reported pipes, ports and
   version match the tables of section 1 for every machine available.
2. **Take over firmware state** (7.2, 15.1): move BIOS power well requests to the driver, read out CD clock, PLLs, transcoders and the
   active plane. Test: the boot console keeps showing the GOP framebuffer after the driver loads, with no flicker.
3. **VBT and OpRegion** (8.6): parse the child devices. Test: the ports, AUX channels, DDC pins and hot-plug pins derived from the VBT
   match the physical connectors.
4. **Core init and DC off** (7.1, 15.2): power wells, CD clock, DBUF, MBUS, combo PHY init. Test: no FIFO underrun, `DC_STATE_EN` reads
   what was written, the wells' state bits follow requests.
5. **Interrupts** (14.1-14.2): master, pipe, port, misc, PCH, PICA. Test: vblank interrupts arrive at the mode's refresh rate; the
   frame counter advances by one per vblank; AUX done interrupts arrive.
6. **AUX and GMBUS** (12.16.1): read the EDID over DDC and the DPCD over AUX. Test: EDID checksums are valid on every connector type.
7. **Hot-plug** (14.3): Test: plug and unplug produce exactly one long pulse each; a DP sink's IRQ produces a short pulse.
8. **Single pipe mode set on one port type at a time** (12.1, 12.4, 12.5, 12.6): eDP first (PPS and backlight, 12.16.4-12.16.5), then
   DP (link training), then HDMI. Test: an image appears; pipe CRCs of a known pattern are stable over 100 frames; no underruns.
9. **Planes and formats** (12.2, 9.2): linear, X, Y/4-tiled, CCS, NV12, rotation. Test: per-format CRC comparison with a software
   rendering of the same image.
10. **Watermarks and DBUF** (12.9): Test: several planes at maximum size on several pipes without underruns; SAGV enabled.
11. **DMC and DC states** (8, 15.2): Test: the DC5/DC6 counters (8.5) increase while idle; the display survives entering and leaving
   DC6 a thousand times without corruption.
12. **Type-C** (12.7): Test: DP-alt monitor, TBT dock, legacy port; unplug during use; TC-cold blocked around register access (no reads of
   0xFFFFFFFF).
13. **Multi-pipe, MST, joiner, DSC** (12.10, 12.5): Test: a 2-3 monitor MST hub, an 8K or 5K monitor needing the joiner/DSC.
14. **PSR and Panel Replay** (12.11): Test: PSR entry (status register), selective update with a cursor moving, exit on update; no
   stale image.
15. **VRR, colour, HDCP, audio, DSI** (12.12-12.16): Test: VRR range honoured, gamma/CTM via CRC, HDCP 1.4 and 2.x authentication
   with a real sink, HDMI/DP audio playback, DSI panels on the machines that have them.
16. **Suspend, runtime PM, DC9** (15.3): Test: 100 suspend/resume cycles with outputs restored; runtime suspend with the screen off;
   hot-plug while runtime suspended.
17. **Workarounds** (16): check the table against every platform and stepping supported before calling a platform done.

## 19. Open gaps

Not covered by this document (scope):

- Pre-Skylake display engines: see [DisplayLegacy.md](DisplayLegacy.md).
- Display versions after 35 and any parts not in the 1.2 tables.
- The CMTG beyond what the reference driver uses (version 35 eDP): no public specification covers version 35.

Not needed by a driver (hardware internal):

- The DMC firmware's internal programs. What the DMC does is described from the driver's side and from the TGL PRM (which states
  that DC5/DC6 power off wells and PLLs and save and restore their registers, that the 3D LUT is lost and which PHY state survives,
  15.2). Which registers its save lists contain and what its event handlers execute is inside the firmware images; a driver only
  loads the image (8.4) and follows the rules of 15.2, so it does not need them.
- The fields of `SNPS_PHY_MPLLB_STATUS`, `SNPS_PHY_AUX_CNFG`, `SNPS_PHY_I2C_CNFG`, `SNPS_PHY_TX_COMMON` and `SNPS_PHY_TYPEC_STATUS`
  (DG2, 12.6.4): the ACM PRM lists the registers but uses them in none of its display sequences and Linux never touches them; PLL lock
  is read from `PLL_LOCK` in the port PLL enable register. They are defined only in the DG2 register volume, which could not be
  obtained.

Sources used and their limits: Intel's public PRM display volumes for Skylake, Ice Lake, Tiger Lake and DG2, and the Skylake and Ice
Lake register volumes, were used (section 2). They settled the `DDI_AUX_MUTEX` layout (12.16.1), the MIPI DSI receive registers and
BTA bit (12.15.1), the CSC offset width (12.13.2) and the Ice Lake AUX time-out encoding. The Tiger Lake register volume (Intel's
forum copy now returns 404) and the DG1 and DG2 register volumes (the `xorg.freedesktop.org` mirror refuses automated fetches) were
not obtained. No public PRM exists for Alder Lake, Meteor Lake, Lunar Lake, Battlemage or later; facts for those come from Linux
only.

Open, no public source (each with the hardware check that would settle it):

- `HDCP_REP_CTL` M0 select value for DDI E before version 12 (12.14.1): Linux uses 6 with a note that the specification says 5.
  The public register volumes (SKL and ICL vol 2c) omit every HDCP register, so no public document settles it. On hardware:
  authenticate a repeater on DDI E of a Skylake-class part with the value 6, then 5; with the wrong M0 select the SHA-1 V'
  comparison (`HDCP_REP_CTL` bit 19, V match) fails.
- DC3CO enable bit on display version 12 (15.2): the TGL PRM sequence sets a "Display Clock Off Enable" bit of `DC_STATE_EN` whose
  position is in the Tiger Lake register volume only (the ICL volume predates DC3CO); mainline Linux encodes DC3CO as 3 in [1:0].
  On a Tiger Lake laptop: follow the 15.2 allow sequence with value 3 in [1:0] and read `DC_STATE_EN` back after the rewrite loop
  of 15.2; a value the hardware does not keep, or DC3CO status (bit 29) never set with PSR2 idle, rules that encoding out.
- AUX time-out "maximum" (setting 3) on display versions 13 (Alder Lake) and 14 and later (12.16.1): 1600 µs on Skylake class and
  4000 µs on Ice Lake, Tiger Lake and DG2 are documented; for later versions no public value exists. On hardware: issue an AUX read
  to a port with nothing connected and time from `SEND_BUSY` to the time-out error bit with the free-running timestamp counter
  (`IVB_TIMESTAMP_CTR`, 12.1.3).
- Battlemage `CHICKEN_MISC_2` at display initialisation (7.1 step 12): Linux clears bit 27 and sets bit 0, which contradicts the
  bit's name and the patch title. On a Battlemage card: read 0x42084 after the GOP has run (the firmware's choice is a hint), then
  run a three-plane plus cursor scan-out at the highest DBUF load with each setting (bit 27 set; bit 27 clear) and count FIFO
  underruns (15.6); keep the setting that gives none.
- POT stride remap for DPT framebuffers (9.3): Linux states it as an Alder Lake-P hardware need (minimum 8 tiles) and applies it to
  every version 14+ part; no specification says so for any of them (the ACM PRM's DPT rules do not mention it). On an Alder Lake-P
  and a Meteor Lake part: scan out a Tile 4 framebuffer through a DPT with a non-power-of-two stride (for example 30 tiles) and
  compare the CRC with the remapped layout; corruption or underruns on the non-power-of-two layout confirm the requirement.
- Combo PHY process-monitor values for process corners without a table row (12.6.1): the ICL and TGL PRMs list five rows and mark
  0.85 V dot-1 as not applicable; the ICL register volume (`PORT_COMP_DW3`) defines dot-4 (process 2) but no PRM gives values for it,
  and no public table exists for Rocket Lake, DG1, Alder Lake or Jasper/Elkhart Lake. On each such part, read `PORT_COMP_DW3`
  [28:24] for every combo PHY and record the voltage and process found; if any part reports dot-4 or 0.85 V dot-1, the fallback to
  the 0.85 V dot-0 row is in use there and its HBR3/HBR2 eye margin should be checked against a part with a table row.
- LSPCON chips other than the MegaChips MCA and Parade parts (12.5.7): Linux refuses other vendors, and no other open driver
  supports one. On a board with another LSPCON: read the DPCD branch device OUI (0x500-0x502) to identify it and test whether the
  vendor-neutral DP dual-mode LSPCON mode register (I2C address 0x40, offset 0x40/0x41) switches it to PCON mode.
- LSPCON AVI infoframe read-back (12.5.7): the reference driver writes the frame but never reads it back; no source documents a
  read-back path. A driver does not need it to drive the output.
- Scan-line counter offset on discrete Battlemage-class parts (12.1.3): the offset of 1 comes from the Linux platform check; the PRMs
  list `PIPE_SCANLINE` without the offset rule. On a Battlemage card: enable the scan-line compare interrupt (`PIPE_SCANLINECOMP`) for
  line vblank_start - 1 and read `PIPEDSL` in the handler; the difference from the expected value gives the offset, for HDMI and DP
  outputs separately.

Needs a hardware test (a source documents the expected behaviour):

- DC3CO on display versions 12-13 (15.2): the TGL PRM documents the requirements and the allow/disallow sequence; Linux does not use
  it below version 35. On a Tiger Lake laptop with a PSR2 eDP panel and the DMC loaded: follow the 15.2 sequence with a slowly
  blinking cursor as the only update, and check `DC_STATE_EN` bit 29 (DC3CO status) and the PSR2 status; then repeat with pipe A on
  DDI B to see the documented failure.
- Hot-plug while the device is in D3 (15.3): the TGL PRM says interrupts can be missed across cold boot, warm reset, S3/S4, DC9,
  function level reset and the firmware hand-over, gives the live-state recovery sequence, and requires an early disconnect of
  Type-C ports before D3; it does not say whether a south-display hot-plug raises PME. On one part of each south display generation
  in 1.5: runtime-suspend with interrupts enabled and PME armed, plug an HDMI monitor into a legacy port, and see whether the device
  wakes; in either case the live-state check after runtime resume must find the connection.
- `DSI_CMD_RXCTL` bit 16 ("read unloads dword", 12.15.1): the ICL register volume describes it two opposite ways; issue a long DCS
  read and compare `RXCTL` [7:0] before and after one `DSI_CMD_RXPYLD` read with the bit set.
- DG2 PLL tables Linux does not carry (12.4.5, the Dg2SnpsPhy companion): the 38.4 MHz reference tables for TC1 in DP-alt mode and the
  spread-spectrum variants of the 8b/10b rates are from the ACM PRM only. Lock and link-train TC1 in DP-alt mode with them on an Arc
  A-series card whose TC1 is wired to USB-C.
- DG2 UHBR13.5 `dp_shim_div32_clk_sel` (Dg2SnpsPhy companion): the PRM requires it for every 128b/132b rate, Linux leaves it clear
  for UHBR13.5. Train a UHBR13.5 link with each setting and compare link status and symbol errors.
- DG2 PHY naming: Linux calls the TC1 port's PHY "E" in some places and "F" in others (12.6.4); the ACM PRM names the port TC1 and
  gives no PHY letter. This affects only names, not offsets.

Nothing in this document has been tested on hardware by the TheoryCraftOS project yet.
