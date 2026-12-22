# Qualcomm display: MDSS, MDP4, MDP5 and DPU, DSI, HDMI and DisplayPort

This document describes the display hardware of Qualcomm Snapdragon SoCs from MSM8x60 to the 2025 parts: the Mobile Display
SubSystem (MDSS) wrapper, the three generations of display processor (MDP4, MDP5 and DPU, the "Display Processing Unit"), the
DSI host controller and its PHYs, the HDMI transmitter and the DisplayPort/eDP controller with link training. It is written so that
a driver can be built from it without reading Linux or Mesa. Long tables live in companion files:

| Companion | Contents |
|---|---|
| [DisplayMdpDpu.DpuRegisters.md](DisplayMdpDpu.DpuRegisters.md) | DPU register offsets and fields of every sub-block |
| [DisplayMdpDpu.Catalog.md](DisplayMdpDpu.Catalog.md) | DPU hardware catalog per core version 1.7 to 13.0: block bases, lengths, features, IRQ bits, VBIF and QoS tables |
| [DisplayMdpDpu.Mdp4Mdp5Registers.md](DisplayMdpDpu.Mdp4Mdp5Registers.md) | MDSS wrapper, MDP4 and MDP5 registers |
| [DisplayMdpDpu.Mdp5Catalog.md](DisplayMdpDpu.Mdp5Catalog.md) | MDP5 per-SoC configuration (block bases, SMP, flush masks) |
| [DisplayMdpDpu.DsiRegisters.md](DisplayMdpDpu.DsiRegisters.md) | DSI host and DSI PHY (28 nm-8960, 28 nm, 20 nm, 14 nm, 10 nm, 7 nm) registers |
| [DisplayMdpDpu.HdmiEdpRegisters.md](DisplayMdpDpu.HdmiEdpRegisters.md) | HDMI TX, HDMI PHYs, the legacy eDP block and the SFPB arbiter |
| [DisplayMdpDpu.DpRegisters.md](DisplayMdpDpu.DpRegisters.md) | DisplayPort controller registers (AHB, AUX, link and pixel blocks) |
| [DisplayMdpDpu.Formats.md](DisplayMdpDpu.Formats.md) | SSPP source formats: SRC_FORMAT and UNPACK values per pixel format |
| [DisplayMdpDpu.Algorithms.md](DisplayMdpDpu.Algorithms.md) | D-PHY timing, DSI PHY PLLs, HDMI PLL search, DP transfer units, DP M/N |

The GPU that shares the memory system and the UBWC compression format is described in [AdrenoA6xx.md](AdrenoA6xx.md),
[AdrenoA7xx.md](AdrenoA7xx.md) and [AdrenoA8xx.md](AdrenoA8xx.md); the GPU management unit, which shares the interconnect voting
scheme, in [AdrenoGmu.md](AdrenoGmu.md).

## 1. Scope and identification

### 1.1 Generations

| Generation | Identification | SoCs (examples) |
|---|---|---|
| MDP4 | MDP_HW_VERSION major 4 at MDP + 0x0; minor is the revision (0, 1, 2) | MSM8x60, MSM8960, APQ8064 (rev 2 needs a LUT clock) |
| MDP5 | MDSS_HW_VERSION / MDP_HW_VERSION major 1; minor selects the configuration | MSM8x74 (2), MSM8x26 (1), APQ8084 (3), MSM8x16 (6), MSM8x36 (8), MSM8x94 (9), MSM8x96 (7, only when DPU is not used), MSM8x76 (11), MSM8952 (12), MSM8x53 (16), MSM8917 (15), MSM8937 (14) |
| DPU | MDSS_HW_VERSION at MDSS + 0x0: major.minor (bits [31:28] major, [27:16] minor) is the DPU core version | DPU 1.7 MSM8996 to DPU 13.0 Kaanapali, listed in 1.2 |

MDP5 and DPU share the MDSS wrapper. For SoCs that have both a MDP5 and a DPU description (MSM8917, MSM8937, MSM8953, MSM8996,
MSM8998, SDM630, SDM660) either driver model can be used; the DPU one is the current one.

### 1.2 DPU core versions and SoCs

The catalog companion has one section per entry. Feature gates that change the programming model fall at major versions 4, 5, 7, 8,
9, 12 and 13 (section 5.1).

| DPU | SoC | DPU | SoC |
|---|---|---|---|
| 1.7 | MSM8996 | 6.3 | SM6115 |
| 1.14 | MSM8937 | 6.4 | SM6350 |
| 1.15 | MSM8917 | 6.5 | QCM2290 |
| 1.16 | MSM8953 | 6.9 | SM6375 |
| 3.0 | MSM8998 | 7.0 | SM8350 |
| 3.2 | SDM660 | 7.2 | SC7280 |
| 3.3 | SDM630 | 8.0 | SC8280XP |
| 4.0 | SDM845 | 8.1 | SM8450 |
| 4.1 | SDM670 | 8.4 | SA8775P |
| 5.0 | SM8150 | 9.0 | SM8550 |
| 5.1 | SC8180X | 9.1 | SAR2130P |
| 5.2 | SM7150 | 9.2 | X1E80100 (X Elite) |
| 5.3 | SM6150 | 10.0 | SM8650 |
| 5.4 | SM6125 | 10.2 | Milos |
| 6.0 | SM8250 | 12.0 | SM8750 |
| 6.2 | SC7180 | 12.2 | Glymur |
| 12.4 | Eliza | 13.0 | Kaanapali |

### 1.3 Peripheral versions

- DSI host: "DSI v2" (APQ8064, register at 0x1f0 non-zero) or "DSI 6G" (all later SoCs, version register at 0x0, every other
  register shifted by 4 bytes). The 6G minor is a 32-bit value `major << 28 | minor << 16 | step` read from 0x0; table in 7.9.
- DSI PHY: 28 nm-8960 (APQ8064), 28 nm (HPM, HPM family B, LP, 8226, 8937 variants), 20 nm (MSM8994), 14 nm (MSM8996, SDM660,
  MSM8953, QCM2290/SM6125, SM6150), 10 nm (SDM845, MSM8998), 7 nm family (7 nm, 7 nm-8150, SC7280, SM6375, 5 nm SM8350/SM8450/SA8775P/
  SAR2130P, 4 nm SM8550/SM8650/Milos, 3 nm SM8750/Kaanapali).
- HDMI TX: MSM8x60/MSM8960/APQ8064 ("8960" configuration) and MSM8974/APQ8084/MSM8994/MSM8996/MSM8998 ("8974" configuration), each
  with its own PHY (8x60, 8960 with the 8960 PLL, 8x74, 8996, 8998).
- DisplayPort: controller version at DP AHB + 0x4 (`DP_HW_VERSION`), `0x10000000` is 1.0 and `0x10020000` is 1.2; SDM845, SC7180,
  SC7280, SC8180X, SC8280XP, SM8350, SM8650, X1E80100, SA8775P and Glymur. The legacy eDP block of MSM8x74 has its own registers
  (HdmiEdp companion).
- MDP4 also drives LCDC/LVDS through an internal LVDS PHY and PLL.

## 2. Sources

All facts come from reading these files; nothing was measured on hardware.

- Linux, commit 21eda3ea (7.4-rc7), under `drivers/gpu/drm/msm/`:
  - `msm_mdss.c`; `include/linux/soc/qcom/ubwc.h`; `drivers/soc/qcom/ubwc_config.c`.
  - `disp/dpu1/`: `dpu_hw_catalog.c`, `catalog/*.h`, `dpu_hw_top.c`, `dpu_hw_ctl.c`, `dpu_hw_lm.c`, `dpu_hw_sspp.c/.h`,
    `dpu_hw_sspp_v13.c`, `dpu_hw_util.c/.h`, `dpu_hw_intf.c`, `dpu_hw_pingpong.c`, `dpu_hw_dspp.c`, `dpu_hw_wb.c`, `dpu_hw_cdm.c`,
    `dpu_hw_dsc.c`, `dpu_hw_dsc_1_2.c`, `dpu_hw_merge3d.c`, `dpu_hw_cwb.c`, `dpu_hw_vbif.c`, `dpu_vbif.c`, `dpu_hw_interrupts.c/.h`,
    `dpu_hwio.h`, `dpu_kms.c`, `dpu_rm.c`, `dpu_core_perf.c`, `dpu_crtc.c`, `dpu_plane.c`, `dpu_encoder.c`,
    `dpu_encoder_phys_vid.c`, `dpu_encoder_phys_cmd.c`, `dpu_encoder_phys_wb.c`.
  - `disp/mdp5/`: `mdp5_cfg.c`, `mdp5_kms.c`, `mdp5_ctl.c`, `mdp5_smp.c`, `mdp5_crtc.c`, `mdp5_plane.c`, `mdp5_encoder.c`,
    `mdp5_cmd_encoder.c`, `mdp5_irq.c`, `mdp5_mixer.c`, `mdp5_pipe.c`.
  - `disp/mdp4/`: `mdp4_kms.c`, `mdp4_crtc.c`, `mdp4_plane.c`, `mdp4_irq.c`, `mdp4_dtv_encoder.c`, `mdp4_lcdc_encoder.c`,
    `mdp4_dsi_encoder.c`, `mdp4_lvds_pll.c`; `disp/mdp_format.c`, `disp/mdp_kms.c`.
  - `dsi/`: `dsi_host.c`, `dsi_cfg.c/.h`, `dsi_manager.c`, `dsi.c`; `dsi/phy/dsi_phy.c`, `dsi_phy_7nm.c`, `dsi_phy_10nm.c`,
    `dsi_phy_14nm.c`, `dsi_phy_20nm.c`, `dsi_phy_28nm.c`, `dsi_phy_28nm_8960.c`.
  - `hdmi/`: `hdmi.c`, `hdmi_bridge.c`, `hdmi_hpd.c`, `hdmi_i2c.c`, `hdmi_audio.c`, `hdmi_hdcp.c`, `hdmi_phy*.c`, `hdmi_pll_8960.c`.
  - `dp/`: `dp_ctrl.c`, `dp_link.c`, `dp_aux.c`, `dp_panel.c`, `dp_display.c`, `dp_audio.c`, `dp_utils.c`, `dp_reg.h`.
  - `registers/display/*.xml` (mdss, mdp4, mdp5, dsi, dsi_phy_*, hdmi, edp, sfpb), used for the register companions.
  - `include/drm/display/drm_dp.h` for the DPCD constants used during link training; `drivers/gpu/drm/i915/display/
    intel_dp_link_training.c` and `drivers/gpu/drm/nouveau/nvkm/engine/disp/dp.c` for the LTTPR training order (12.7.3).
  - `drivers/clk/qcom/mmcc-msm8960.c` (MDP4 core clock table).
  - `drivers/phy/qualcomm/`: `phy-qcom-qmp-combo.c`, `phy-qcom-edp.c`, `phy-qcom-qmp-common.h`, `phy-qcom-qmp-*.h` (DP and eDP PHY,
    tables in the DpPhy companion); `drivers/clk/clk-divider.c` (generic divider rate selection, Algorithms companion 2.1).
- Downstream Qualcomm display driver ("SDE"), two trees cloned from CodeLinaro
  `clo/la/platform/vendor/opensource/display-drivers` (marked "downstream" or "SRC1"/"SRC2" in the text):
  - SRC1: commit cfc9b7fd (2020, SM8250 era): `msm/sde/sde_plane.c` (pixel extension, QoS), `msm/sde/sde_hw_sspp.c`,
    `msm/sde/sde_hwio.h`, `msm/sde/sde_hw_color_processing_v1_7.c` (PCC), `msm/sde/sde_hw_catalog.c`, `pll/dsi_pll_20nm.c`,
    `pll/dsi_20nm_pll_util.c` (20 nm DSI PLL), `pll/hdmi_pll_28hpm.c` (MSM8974 HDMI PLL), `msm/dp/dp_catalog.c`,
    `msm/sde_hdcp_1x.c`, `msm/sde_hdcp_2x.c`.
  - SRC2: branch `display-kernel.lnx.12.5.r27-rel`, commit 7bb6d566: `msm/sde/sde_hw_sspp.c/.h` (scaler version, UBWC, QoS
    fields), `msm/sde/sde_vbif.c`, `msm/sde/sde_formats.c`, `msm/dsi/dsi_ctrl.c`, `dsi_ctrl_hw_cmn.c`, `dsi_phy_hw_v4_0.c`,
    `dsi_phy_hw_v5_0.c`, `dsi_phy_hw_v7_2.c`, `dsi_phy_timing_v4_0.c`, `dsi_phy_timing_calc.c`, `msm/dp/dp_ctrl.c`,
    `dp_catalog.c`, `dp_panel.c`, `dp_display.c`, `dp_reg.h` (MST, DSC over DP, LTTPR mode), `msm/sde_hdcp_1x.c`.
- Android kernel `kernel/msm`, branch `android-msm-mako-3.4-kitkat-mr1` (android.googlesource.com), `arch/arm/mach-msm/`:
  `board-8960-display.c`, `board-8064-display.c`, `board-8930-display.c`, `clock-8960.c`, `clock-8x60.c` (MDP4 core clock limits);
  cross-checked against the same files, plus `board-msm8x60.c`, in a LineageOS msm 3.4 tree (branch `cm-14.1`, commit 1eec0b48).
- Mesa, commit 3a97c266: Mesa has no display driver for these blocks. `src/freedreno/fdl/fd6_layout.c` defines the UBWC surface layout
  that the SSPP fetches; it is described in [AdrenoA6xx.md](AdrenoA6xx.md) section 9.4.

## 3. Hardware overview

### 3.1 Data path

```
 memory ──VBIF/AXI──> SSPP (fetch, unpack, decimate, scale, CSC) ──> LM (layer mixer, up to 8+ blend stages)
                                                                     │
                                       DSPP (PCC, gamma LUT, ...) <──┘
                                                │
                                       PINGPONG (dither, tear check before DPU 5, DSC mux)
                                                │
                     MERGE_3D (joins two LMs) ──┤── DSC encoder ── CDM (RGB->YUV, chroma down-sample)
                                                │
                                          INTF (timing engine) ──> DSI host / DP controller / HDMI TX ──> PHY ──> panel
                                                │
                                          WB (writeback to memory), CWB (concurrent writeback tap)
 CTL: chooses which SSPPs feed which LM stages, which INTF/WB/DSC/MERGE_3D/CDM are active, and double-buffers everything.
 TOP: global muxes, split display, watchdog timers, clock forcing, danger/safe status.
```

MDP5 has the same block types with fixed connections (`intf.connect`, SMP shared fetch memory instead of per-pipe buffers). MDP4
has VG/RGB pipes, two overlay mixers ("OVLP0/1"), three DMA output engines (DMA_P, DMA_S, DMA_E) and the LCDC, DTV and DSI
timing generators.

### 3.2 Block summary (DPU)

| Block | Purpose |
|---|---|
| MDSS wrapper | Chained interrupt controller for MDP, DSI, HDMI, eDP; UBWC static configuration; reset and bus votes |
| TOP | Split display, MDP_VSYNC_SEL, watchdog timers (vsync generation), clock force bits, danger/safe status |
| SSPP: VIG, DMA, RGB, CURSOR | Source pipes. VIG has the scaler (QSEED2/3/3LITE/4) and a YUV-to-RGB CSC; DMA pipes have no scaler. Two rectangles per pipe ("multirect") on SmartDMA parts |
| LM | Layer mixer: alpha blending of up to 7 to 12 stages, border colour, output size |
| CTL | Path configuration and flush (double buffer) control |
| DSPP | Per-mixer colour processing: PCC (3x3 matrix) and gamma correction LUT |
| PINGPONG | Ping-pong buffer after the mixer: dither, tear check (DPU < 5), DSC mux (DPU < 7) |
| MERGE_3D | Joins the output of two mixers into one stream (3D mux) |
| DSC | VESA DSC 1.1 encoder (DPU < 7) or 1.2 encoder pairs (DPU >= 7) |
| CDM | Chroma down-sampler and RGB-to-YUV CSC for YUV outputs (DP 4:2:0, writeback) |
| INTF | Timing engine for DSI, DP, HDMI; programmable fetch, tear check (DPU >= 5), widebus, compression flags |
| WB | Writeback: writes the mixer output back to memory |
| CWB | Concurrent writeback mux (taps a mixer or DSPP output to WB while a display is active) |
| VBIF | AXI bridge for the fetch clients: outstanding-transaction limits, QoS remap, halt handshake |

### 3.3 Programming model

All block registers are memory mapped and double buffered. Software writes the next frame's configuration, then marks the touched
blocks in the CTL flush register; the hardware latches the flushed registers at the next frame boundary (video mode) or when the CTL
start bit is written (command mode and writeback). There is no command processor and no firmware: every frame is programmed by the
CPU through MMIO, and completion is signalled by interrupts (vsync, ping-pong done, writeback done, underrun).

## 4. Bus resources

### 4.1 Register regions

| Region (device tree name) | Contents |
|---|---|
| MDSS `mdss` | Wrapper: HW_VERSION 0x0, HW_INTR_STATUS 0x10, UBWC_STATIC 0x144, UBWC_CTRL_2 0x150, UBWC_PREDICTION_MODE 0x154 |
| DPU `mdp` | All DPU blocks. On DPU >= 3.0 it starts at MDSS + 0x1000; catalog `base` values are offsets from it. The first word (TOP + 0x0) is the core revision |
| DPU `vbif` (`vbif_phys` on nodes that keep the MDP5 binding) | VBIF RT; an optional second VBIF for non-real-time clients |
| DPU `regdma` | Optional; not used by Linux |
| MDP5 `mdp_phys` | MDP5 blocks; MSM8974 starts at MDSS + 0x100 (0xfd900100) |
| DSI `dsi_ctrl` | DSI host. Linux matches the base address against the configuration table (7.9) to get the controller index |
| DSI PHY `dsi_phy`, `dsi_phy_lane`, `dsi_pll`, optional `dsi_phy_regulator` | PHY common block, lane block, PLL block |
| DP | 5 regions (`ahb`, `aux`, `link`, `p0`, optional `p1..p3`) or one region split by default offsets: AHB 0x0 (size 0x200), AUX 0x200 (0x200), LINK 0x400 (0xc00), P0 0x1000 (0x400) |
| HDMI `core_physical`, `qfprom_physical` (8x74 family, for HDCP keys), PHY and PLL regions | |

DPU block bases (CTL, LM, SSPP, ...) per SoC are in the catalog companion.

### 4.2 Interrupts

One interrupt line for the MDSS wrapper; the DSI, HDMI and DP controllers are children of the wrapper and receive their interrupts
through it (MDSS_HW_INTR_STATUS bits: MDP 0, DSI0 4, DSI1 5, HDMI 8, EDP 12; on DPU SoCs the DP controller has its own line from
the wrapper's interrupt domain, see section 14). See section 14 for the register sets.

### 4.3 Clocks

| Block | Clocks (device tree names) |
|---|---|
| MDSS wrapper | `iface` (AHB), `bus` (AXI), `vsync`; on newer SoCs only `iface`, `bus`, `core` |
| DPU | `bus`, `iface`, `core` (MDP core clock, scaled by OPP), `lut`, `vsync`, `rot`; set per SoC in the device tree |
| MDP5 | `bus`, `iface`, `core`, `vsync` (all required); `lut`, `tbu`, `tbu_rt` optional |
| MDP4 | `core_clk`, `iface_clk`, `bus_clk`, `lut_clk` (rev >= 2), `lcdc_clk` (from the LVDS PLL). Maximum core clock (Android `kernel/msm` 3.4, `arch/arm/mach-msm`; two limits, the display board file's `mdp_max_clk` and the clock driver's `fmax` per voltage level LOW / NOMINAL / HIGH): APQ8064 board 266.667 MHz, clock LOW 128 / NOMINAL 266.667; MSM8960 board 200 MHz, clock LOW 96 / NOMINAL 200; MSM8960AB board 200 MHz (`board-8960-display.c` has one value for both), although its clock driver raises `fmax` to LOW 128 / NOMINAL 266.667 with its own rate table; MSM8930 board 200 MHz, clock as MSM8960; MSM8x60 board 200 MHz (`board-msm8x60.c`), clock LOW 85.33 / NOMINAL 200 / HIGH 228.571. A driver should use the board value. Linux's MSM8960 MMCC table (`mmcc-msm8960.c`) offers rates up to 266.667 MHz for every SoC, so the per-SoC cap must come from this list |
| DSI v2 | `core_mmss`, `iface`, `bus`, plus `byte`, `pixel`, `esc`, `src` |
| DSI 6G v1.x | `mdp_core`, `iface`, `bus`, `core_mmss` (subset per SoC), plus `byte`, `pixel`, `core` (escape), and `byte_intf` from v2.0 |
| DSI 6G >= 2.9 | as v2, plus `byte_src` and `pixel_src`, re-parented at runtime to the PHY PLL outputs |
| DP | `core_iface`, `core_aux`, `ctrl_link`, `ctrl_link_iface`, `stream_pixel` (and `stream_1_pixel` ... for MST) |
| HDMI 8960 | `core`, `master_iface`, `slave_iface`; 8x74 family `iface`, `core`, `mdp_core`, `alt_iface`; `extp` is the TMDS pixel clock |

### 4.4 Interconnect (bus bandwidth) votes

- MDSS: paths `mdp0-mem` and `mdp1-mem` voted with average 0 and peak 400 MB/s whenever the wrapper is powered; path `cpu-cfg`
  (register access) voted with a per-SoC peak of 14000, 57000, 74000, 76800 or 153600 (interconnect units, kB/s).
- DPU: the CRTC bandwidth (section 15.1) is voted on the same `mdp0-mem` / `mdp1-mem` paths; the peak vote is `min_dram_ib` from the
  catalog performance table.
- DSI, DP: OPP tables scale the core voltage with the byte/link clock.

### 4.5 Power domains and supplies

- MDSS GDSC (power domain of the wrapper), MMCX/CX performance state through OPP for the DPU core clock and the DP/DSI link clocks.
- DSI host supplies and loads: per version in the table of 7.9.
- DSI 7 nm PHY supply `vdds` with loads of 36000 to 98400 µA depending on the SoC.
- MDP4 optional `vdd` regulator.

### 4.6 DMA and IOMMU

All fetch and writeback clients go through the SMMU. The display uses its own IOMMU context (the "mdp" stream IDs on the MDSS node);
the DSI command DMA buffer on DSI 6G is a normal buffer mapped in the display address space (DSI v2 uses a physical address). Before
the IOMMU is attached, the driver turns off every timing engine so that a splash screen left by the bootloader does not fault
(section 7.2).

## 5. Register reference

Every register, its offset and its fields are in the companions. This section gives the version gates, the encodings that the
companions do not explain, and the per-block register maps that matter for the sequences in sections 6 to 15.

### 5.1 DPU version gates

| Condition | Effect |
|---|---|
| DPU < 4 | LM per-stage FG_ALPHA/BG_ALPHA registers at stage + 4 / + 8; DPU >= 4: one CONST_ALPHA register at stage + 4 |
| DPU 4, 5 | `HDMI_DP_CORE_SELECT` (TOP 0x408) = 1 selects DP for the shared audio core |
| DPU < 5 | Tear check lives in PINGPONG; vsync source from MDP_VSYNC_SEL (TOP 0x414) |
| DPU >= 5 | "CTL v1": per-type active registers and sub-block flush registers; tear check in INTF; MDP_DP_PHY_INTF_SEL (TOP 0x460) exists |
| DPU 5 to 7 | Watchdog vsync from the TOP timers; DPU >= 8: watchdog timer 0 inside each INTF |
| DPU < 7 | DSC 1.1 encoder per PINGPONG (PP DSC_MODE 0xa0), PP_DONE drives command mode completion |
| DPU >= 7 | DSC 1.2 (encoder plus control sub-blocks), DSPP flush through CTL_DSPP_n_FLUSH, CTL TOP carries group id 0xf << 28, FETCH_PIPE_ACTIVE |
| DPU >= 8 | Separate REC1 UBWC registers for multirect; TOP snapshot gains a second range from 0x3a8 |
| DPU >= 9 | Per-SSPP clock control in the pipe (SSPP + 0x330 bit 0) and WB (0x178 bit 0) instead of TOP clk_ctrl bits; CTL LAYER_EXT4 |
| DPU >= 12 | Blend-stage source selection moved from CTL into LM (per-stage FG_SRC_SEL, LM BG_SRC_SEL); CTL PIPE_ACTIVE and LAYER_ACTIVE |
| DPU >= 13 | SSPP split into a common block plus REC0/REC1 register files; new interrupt register set; INTF moved to 0x18d000 range |

### 5.2 MDSS wrapper

| Offset | Register | Notes |
|---|---|---|
| 0x000 | HW_VERSION | [31:28] major, [27:16] minor, [15:0] step |
| 0x010 | HW_INTR_STATUS | read-only summary, one bit per child (MDP 0, DSI0 4, DSI1 5, HDMI 8, EDP 12) |
| 0x144 | UBWC_STATIC | see 9.3 |
| 0x150 | UBWC_CTRL_2 | MDSS >= 6.0: UBWC version code (3.0 -> 1, 4.0 -> 2, 4.3 -> 3, 5.0 -> 4, 6.0 -> 5, 7.0 -> 6) |
| 0x154 | UBWC_PREDICTION_MODE | MDSS >= 6.0: 1 when the UBWC encoder version is >= 4.0, else 0 |

### 5.3 TOP (DPU, offset 0 of the `mdp` region)

| Offset | Register | Fields and use |
|---|---|---|
| 0x008 / 0x00c / 0x02c | INTR2_EN / STATUS / CLEAR | second interrupt register |
| 0x010 / 0x014 / 0x018 | INTR_EN / STATUS / CLEAR | first interrupt register |
| 0x01c / 0x020 / 0x024 | HIST_INTR_EN / STATUS / CLEAR | histogram interrupts |
| 0x028 | SSPP_SPARE | bit 0: single flush for split display (`SPLIT_DPL_SINGLE_FLUSH_EN`) |
| 0x2f4 | SPLIT_DISPLAY_EN | 1 enables split |
| 0x2f8 | SPLIT_DISPLAY_UPPER_PIPE_CTRL | see 12.2 |
| 0x3f0 | SPLIT_DISPLAY_LOWER_PIPE_CTRL | see 12.2 |
| 0x360 / 0x364 | DANGER_STATUS / SAFE_STATUS | 2-bit levels: MDP [1:0], VIG0..3 at 4/6/8/10, RGB0..3 at 12/14/16/18, DMA0/1 at 20/22, CURSOR0/1 at 24/26, DMA2/3 at 28/30 |
| 0x380 / 0x384 / 0x388 | WD_TIMER_0 CTL / CTL2 / LOAD_VALUE | watchdog vsync timer 0; timers 1..4 at 0x390, 0x420, 0x430, 0x440 (same layout) |
| 0x3fc | INTF_SW_RESET_MASK | |
| 0x408 | HDMI_DP_CORE_SELECT | DPU 4/5: 1 = DP owns the audio core |
| 0x410 | MDP_OUT_CTL_0 | |
| 0x414 | MDP_VSYNC_SEL | DPU < 5: 4-bit source per PINGPONG: PP0 [15:12], PP1 [11:8], PP2 [7:4], PP3 [22:19], PP4 [27:24] |
| 0x450 | DCE_SEL | |
| 0x460 | MDP_DP_PHY_INTF_SEL | DPU >= 5: INTF0 [2:0], INTF1 [5:3], PHY0 [8:6], PHY1 [11:9], PHY2 [14:12]; value is DP index + 1 |
| catalog `clk_ctrls` | clock force registers | one bit per client (for example SDM845: VIG0 0x2ac bit 0, DMA0 0x2ac bit 8); setting it forces the client clock on |

Vsync source codes (for MDP_VSYNC_SEL and INTF TEAR_MDP_VSYNC_SEL): GPIO 0..2 = 0..2, INTF0..3 = 3..6, watchdog timer 4..0 = 11..15
(timer 0 is 15).

### 5.4 CTL

| Offset | Register | Notes |
|---|---|---|
| 0x000 + 4 * lm | LAYER(lm) | blend-stage configuration for mixer `lm` (LM_0 .. LM_4); LM_5 is at 0x024 |
| 0x014 | TOP | interface and mode selection (12.1) |
| 0x018 | FLUSH | flush mask (5.4.1) |
| 0x01c | START | write 1 to start command mode / writeback |
| 0x030 | SW_RESET | write 1, then poll bit 0 until clear |
| 0x040 + 4 * lm | LAYER_EXT(lm) | extension bits |
| 0x070 + 4 * lm | LAYER_EXT2(lm) | DMA2..DMA3 and multirect fields |
| 0x0a0 + 4 * lm | LAYER_EXT3(lm) | DMA4/DMA5 |
| 0x0b8 + 4 * lm | LAYER_EXT4(lm) | DPU >= 9 |
| 0x0d0 | PREPARE | command mode prepare |
| 0x0e4 | MERGE_3D_ACTIVE | DPU >= 5, bit per MERGE_3D |
| 0x0e8 | DSC_ACTIVE | |
| 0x0ec | WB_ACTIVE | |
| 0x0f0 | CWB_ACTIVE | |
| 0x0f4 | INTF_ACTIVE | |
| 0x0f8 | CDM_ACTIVE | |
| 0x0fc | FETCH_PIPE_ACTIVE | DPU >= 7: VIG0..3 bits 16..19, DMA0..5 bits 0..5 |
| 0x100 | MERGE_3D_FLUSH | sub-block flush (DPU >= 5) |
| 0x104 | DSC_FLUSH | |
| 0x108 | WB_FLUSH | |
| 0x10c | CWB_FLUSH | |
| 0x110 | INTF_FLUSH | |
| 0x114 | CDM_FLUSH | |
| 0x128 | PERIPH_FLUSH | DP controller flush (DP >= 1.2 "SDE periph update" mode) |
| 0x12c | PIPE_ACTIVE | DPU >= 12, same bit layout as FETCH_PIPE_ACTIVE |
| 0x130 | LAYER_ACTIVE | DPU >= 12, bit `lm - LM_0` |
| 0x134 | INTF_MASTER | |
| 0x13c + 4 * n | DSPP_n_FLUSH | DPU >= 7: PCC bit 4, GC (IGC/gamma) bit 5 |

#### 5.4.1 CTL_FLUSH bits

| Bit | Block | Bit | Block |
|---|---|---|---|
| 0, 1, 2 | VIG0, VIG1, VIG2 | 18 | VIG3 |
| 3, 4, 5 | RGB0, RGB1, RGB2 | 19 | RGB3 |
| 6 .. 10 | LM0 .. LM4 | 20, 21, 27 | LM5, LM6, LM7 |
| 11, 12 | DMA0, DMA1 | 24, 25 | DMA2, DMA3 |
| 13, 14 | DMA4, DMA5 (DPU >= 7); DSPP0, DSPP1 before | 15, 21 | DSPP2, DSPP3 (before DPU 7) |
| 16 | WB | 17 | CTL (set together with any mixer flush) |
| 22, 23 | CURSOR0, CURSOR1 (legacy) / DSC, MERGE_3D (DPU >= 5) | 26 | CDM |
| 28 | CWB (DPU >= 5) / INTF3 timing (legacy) | 29 | DSPP (DPU >= 7) / INTF2 timing (legacy) |
| 30 | PERIPH (DPU >= 5) / INTF1 timing (legacy) | 31 | INTF (DPU >= 5) / INTF0 timing (legacy) |

On DPU >= 5 the INTF, WB, MERGE_3D, DSC, CDM, CWB and PERIPH bits are "group" bits: the exact instance is chosen by the sub-block
flush registers at 0x100..0x128, and the DSPP bit 29 is qualified by DSPP_n_FLUSH. Write the sub-block flush registers first, then
CTL_FLUSH.

#### 5.4.2 Blend-stage encoding (DPU < 12)

For every mixer the stage of each pipe rectangle is written into one of five words (LAYER, LAYER_EXT, LAYER_EXT2, LAYER_EXT3,
LAYER_EXT4). The table gives `(word, shift, ext_shift)` for rectangle 0 and `(word, shift)` for rectangle 1. For a stage index
`s` (0 = base):

- In LAYER (word 0) a 3-bit field holds `(s + 1) & 7` at `shift`, and the overflow bit `s >= 7` goes into LAYER_EXT at
  `ext_shift`.
- In LAYER_EXT, LAYER_EXT2, LAYER_EXT3 and LAYER_EXT4 (words 1 to 4) a 4-bit field holds `(s + 1) & 0xf` at `shift` (word 1 is
  used this way only by the cursor pipes).
- Bit 24 of LAYER enables the border colour output (always set by Linux). All five words are rewritten for every mixer on each
  update (LAYER_EXT4 only on DPU >= 9); a pipe that is not staged leaves its field 0.

| Pipe | rect 0 (word, shift, ext_shift) | rect 1 (word, shift) |
|---|---|---|
| VIG0 | 0, 0, 0 | 3, 0 |
| VIG1 | 0, 3, 2 | 3, 4 |
| VIG2 | 0, 6, 4 | 3, 8 |
| VIG3 | 0, 26, 6 | 3, 12 |
| RGB0 | 0, 9, 8 | — |
| RGB1 | 0, 12, 10 | — |
| RGB2 | 0, 15, 12 | — |
| RGB3 | 0, 29, 14 | — |
| DMA0 | 0, 18, 16 | 2, 8 |
| DMA1 | 0, 21, 18 | 2, 12 |
| DMA2 | 2, 0 | 2, 16 |
| DMA3 | 2, 4 | 2, 20 |
| DMA4 | 4, 0 | 4, 8 |
| DMA5 | 4, 4 | 4, 12 |
| CURSOR0 | 1, 20 | — |
| CURSOR1 | 1, 26 | — |

(Word 3 is LAYER_EXT3 at 0xa0, word 4 LAYER_EXT4 at 0xb8; the table indexes follow Linux's internal order where index 2 is
LAYER_EXT2, 3 is LAYER_EXT3 and 4 is LAYER_EXT4.)

MDP5 uses the same LAYER register with 3-bit fields per pipe and an EXT register for the fourth stage bit and the cursor stages
(Mdp4Mdp5Registers companion, `CTL[i].LAYER_REG` and `LAYER_EXT_REG`).

### 5.5 LM (layer mixer)

| Offset | Register | Notes |
|---|---|---|
| 0x000 | OP_MODE | bit 31: this mixer is the right half of a source split; bits 0..n: per-stage "use FG alpha" (alpha output select) |
| 0x004 | OUT_SIZE | height [31:16], width [15:0] |
| 0x008 / 0x010 | BORDER_COLOR_0 / _1 | 12-bit components at [11:0] and [27:16]; DPU >= 12 at 0x01c / 0x020 with 10-bit components |
| 0x014 | BG_SRC_SEL | DPU >= 12: two bytes (rect 0 and rect 1 of the base layer); reset value 0xc0c0 |
| stage base + 0x0 | BLENDn_OP | blend operation (below) |
| stage base + 0x4 | BLENDn_CONST_ALPHA | DPU >= 4: `bg >> 8 \| (fg >> 8) << 16` (16-bit alpha inputs); DPU >= 12: FG_SRC_SEL here and CONST_ALPHA at + 0x8 with `>> 6` (10-bit) |
| stage base + 0x4 / 0x8 | FG_ALPHA / BG_ALPHA | DPU < 4 |
| 0x310 / 0x314 | MISR_CTRL / MISR_SIGNATURE | CRC: clear bit 10, enable bit 8, status bit 9, free-run bit 31, frame count [7:0] = 1, input select [27:24] |

Stage bases are per SoC (`blendstage_base` in the catalog). BLENDn_OP fields: FG alpha select [1:0] (0 FG_CONST, 1 BG_CONST,
2 FG_PIXEL, 3 BG_PIXEL), FG_INV bit 2, FG_MOD bit 3, FG_INV_MOD bit 4, FG_TRANSP_EN bit 5; the same for BG at bits [9:8], 10, 11,
12, 13. DPU >= 12: bit 30 of BLENDn_OP replaces the OP_MODE per-stage alpha bit.

Source select byte (DPU >= 12): `type << 6 | rect << 4 | pipe_index` with type 0 = DMA and 1 = VIG.

### 5.6 SSPP

Common offsets from the pipe base (DPU < 13; DPU 13 in 5.6.2):

| Offset | Register | Offset | Register |
|---|---|---|---|
| 0x000 | SRC_SIZE (height << 16, width) | 0x040 | EXCL_REC_CTL |
| 0x008 | SRC_XY | 0x044 | UBWC_STATIC_CTRL |
| 0x00c | OUT_SIZE | 0x048 | FETCH_CONFIG |
| 0x010 | OUT_XY | 0x060 / 0x064 | DANGER_LUT / SAFE_LUT |
| 0x014 .. 0x020 | SRC0..SRC3_ADDR | 0x068 | CREQ_LUT (DPU < 4) |
| 0x024 / 0x028 | SRC_YSTRIDE0 / 1 | 0x06c | QOS_CTRL |
| 0x030 | SRC_FORMAT | 0x074 / 0x078 | CREQ_LUT_0 / _1 (DPU >= 4) |
| 0x034 | SRC_UNPACK_PATTERN | 0x100 .. 0x128 | SW_PIX_EXT_C0/C1C2/C3 LR, TB, REQ_PIXELS |
| 0x038 | SRC_OP_MODE | 0x134 / 0x13c | CDP_CNTL / CDP_CNTL_REC1 |
| 0x03c | SRC_CONSTANT_COLOR | 0x138 | UBWC_ERROR_STATUS (write bit 31 to clear) |
| 0x160 .. 0x188 | REC1 copies (SRC_SIZE, XY, OUT, FORMAT, UNPACK, OP_MODE, CONST) | 0x170 | MULTIRECT_OPMODE |
| 0x1b4 / 0x1b8 | EXCL REC1 | 0x1c0 / 0x1c8 | UBWC REC1 (DPU >= 8) |
| 0x330 | SSPP_CLK_CTRL (DPU >= 9, bit 0) | | |

Sub-blocks: VIG scaler at pipe + 0xa00 (QSEED3/3LITE/4, length 0xa0), VIG CSC at pipe + 0x1a00 (10-bit CSC registers start 4 bytes
in), QSEED2 at + 0x200 with its CSC at + 0x320, RGB scaler at + 0x200.

SRC_FORMAT fields: G/Y bpc [1:0], B/Cb bpc [3:2], R/Cr bpc [5:4], A bpc [7:6] (bpc codes: 0 = 4 bits, 1 = 5, 2 = 6, 3 = 8),
SRCC3_EN (alpha present) bit 8, bytes per pixel minus 1 [10:9], ROT90 bit 11, unpack count minus 1 [13:12], DX (10-bit) bit 14,
YUV bit 15, UNPACK_TIGHT bit 17, UNPACK_ALIGN_MSB bit 18, fetch plane type [20:19] (0 interleaved, 1 planar, 2 pseudo-planar),
solid fill bit 22, chroma sampling [25:23] (0 full, 1 H2V1, 2 H1V2, 3 4:2:0), frame format (fetch mode) [31:30] (0 linear,
1 tile, 2 UBWC). UNPACK_PATTERN holds the four component indices `e3 << 24 | e2 << 16 | e1 << 8 | e0` (G/Y 0, B/Cb 1, R/Cr 2, A 3).
The per-format values are in the Formats companion.

SRC_OP_MODE: BWC enable bit 0 (set for every UBWC format), BWC quality [2:1], FLIP_LR bit 13, FLIP_UD bit 14, IGC enable bit 16,
PE_OVERRIDE bit 31 (software pixel extension; Linux always sets it, so the pixel extension registers must always be written).
Bits 0, 13, 14 and 31 are read-modify-written; the other bits are preserved. With 90° rotation (SRC_FORMAT bit 11) the chroma
sampling code H2V1 and H1V2 are swapped before being written. SRCC3_EN (bit 8) is set only for interleaved formats with alpha.

FETCH_CONFIG: for tiled and UBWC formats `0x87 | (highest_bank_bit - 13) << 18`; linear fetches leave it alone.

UBWC_STATIC_CTRL (written for non-linear formats; `hbb = highest_bank_bit - 13`, `swizzle` from the UBWC configuration):

| UBWC encoder version | value |
|---|---|
| 1.0 | `alpha ? BIT(31) : 0` (fast clear) `\| (swizzle & 1) \| BIT(8) \| hbb << 4` |
| 2.0 | `alpha ? BIT(31) : 0 \| swizzle \| hbb << 4` |
| 3.0 | `BIT(30) \| swizzle \| hbb << 4` |
| 4.0, 4.3 | RGB: `BIT(30)`; YUV: 0 |
| 5.0, 6.0 | RGB: `BIT(30)`, plus `BIT(31)` when not a 10-bit (DX) format; YUV: 0 |
| > 6.0 | Linux has no case and leaves the register unwritten; the downstream driver uses its 5.0 rule (below) for every encoder version with major >= 5 |

The downstream driver (SRC2 `sde_hw_sspp.c`, `sde_hw_sspp_setup_ubwc`) agrees with Linux up to UBWC 4.0 and differs from 4.3 on:
for 4.3 and every version with major >= 5 it writes `BIT(30)` for RGB (0 for YUV) plus a lossy-compression field [17:16]: 3 for
the 2:1 lossy UBWC formats, 1 for the 8:5 lossy formats, 0 for lossless. It never sets `BIT(31)` on 5.x/6.x, where Linux sets it for
8-bit formats. Mainline Linux follows its own rule above (it has no lossy UBWC formats). On SSPPs with UBWC statistics, rectangle 1
has its own UBWC_STATIC_CTRL at SSPP + 0x1c0 and UBWC_ERROR_STATUS at + 0x1c8 (downstream; rectangle 0 keeps 0x44 / 0x138).
Downstream also always sets FETCH_CONFIG bit 10 (automatic software-interface mode; a compile-time constant in SRC2, so on
every target), and on UBWC 3.0 sets `BIT(30)` only when constant colour is enabled, where Linux sets it unconditionally.

After writing the format, clear UBWC_ERROR_STATUS by writing `BIT(31)`.

#### 5.6.1 Multirect

A DMA or VIG pipe with SmartDMA can fetch two rectangles. MULTIRECT_OPMODE: bit 0 rectangle 0 in use, bit 1 rectangle 1 in use
(each is ORed in when that rectangle is programmed; write 0 for a single-rectangle pipe), bit 2 time-multiplexed (otherwise
parallel). Rectangle 0 uses SRC0/SRC2 addresses and the low 16 bits of the strides,
rectangle 1 uses SRC1/SRC3 and the high 16 bits.

Constraints Linux applies before sharing one SSPP between two rectangles (`dpu_plane.c`, `dpu_plane_is_multirect_capable`,
`dpu_plane_try_multirect_parallel`, `dpu_plane_try_multirect_shared`):

1. Both rectangles: no scaling (source size equals destination size), no 90° rotation, RGB format (no YUV), and the SSPP has the
   SmartDMA v1 or v2 feature. The scaler, when present, belongs to rectangle 0 only.
2. Parallel mode additionally needs, for UBWC formats, a source width of at most half the SSPP's maximum line width, and the two
   destination rectangles must not overlap horizontally (`x1` of one >= `x2` of the other).
3. Otherwise time-multiplexed mode is used when the destination rectangles are separated vertically by at least twice the
   tallest UBWC tile height of the two formats (1 line for linear formats): `y1` of one >= `y2` of the other + 2 * tile height.
4. If neither holds, the planes need separate SSPPs. A plane wider than the maximum line width is split over the two rectangles of
   one SSPP in parallel mode (rectangle 0 left half, rectangle 1 right half) under rule 1 and 2.

#### 5.6.2 DPU 13 SSPP layout

| Common offset | Register | Per-rectangle offset (REC0 + 0x1000, REC1 + 0x3000) | Register |
|---|---|---|---|
| 0x00 | CMN_CLK_CTRL | 0x00 | SRC_FORMAT |
| 0x10 | MULTI_REC_OP_MODE | 0x04 | UNPACK_PATTERN |
| 0x28 | QOS_CTRL | 0x08 | OP_MODE |
| 0x2c / 0x30 | DANGER / SAFE LUT | 0x0c | CONSTANT_COLOR |
| 0x34 / 0x38 | CREQ_LUT_0 / _1 | 0x14 / 0x18 | SRC_SIZE / SRC_XY |
| | | 0x1c / 0x20 | OUT_SIZE / OUT_XY |
| | | 0x24 / 0x28 | PIX_EXT LR / TB (0x40 / 0x44 for the "ODX" pair) |
| | | 0x4c .. 0x58 | ADDR0..3 |
| | | 0x5c / 0x60 | YSTRIDE0 (`pitch0 \| pitch2 << 16`) / YSTRIDE1 (`pitch1 \| pitch3 << 16`) |
| | | 0x78 | CDP_CNTL |
| | | 0x90 | UBWC_STATIC_CTRL |
| | | 0xd0 | UBWC_ERROR_STATUS |

DPU 13 scaler is at pipe + 0x2000 (length 0xec) and the CSC at + 0x1800.

#### 5.6.3 Software pixel extension

For each of the three register groups (C0 = plane 0 at 0x100, C1C2 = chroma planes at 0x110, C3 = alpha at 0x120):

| Register | Fields |
|---|---|
| `_LR` (+0x0) | right fetch [31:24], right repeat [23:16], left fetch [15:8], left repeat [7:0] (pixel counts) |
| `_TB` (+0x4) | bottom fetch [31:24], bottom repeat [23:16], top fetch [15:8], top repeat [7:0] |
| `_REQ_PIXELS` (+0x8) | total rows requested [31:16] = roi height + top + bottom extension; total columns [15:0] = roi width + left + right |

Linux never extends: it writes LR = 0 and TB = 0 for every group, and REQ_PIXELS = `h << 16 | w` where `w`/`h` are the source
rectangle size, divided by the horizontal/vertical chroma subsampling factor for the C1C2 group. (Linux writes the C3 `_TB`
register with the C3 `_LR` value; with the all-zero values used this makes no difference.) The downstream driver (SRC1
`sde_plane.c`, `_sde_plane_setup_scaler3`) does the same for QSEED3/3LITE/4 pipes: zero extension, REQ_PIXELS = plane source size.

Non-zero extension, QSEED2 pipes (MDP5 and DPU 1.x VIG). The downstream default algorithm (SRC1 `sde_plane.c`,
`_sde_plane_setup_pixel_ext`) computes, per plane and per direction, with 21-bit phase steps (`PHASE_STEP_SHIFT` 21,
`PHASE_RESIDUAL` 15):

1. `dsrc` is the decimated luma source size, `ceil(src / 2^decimation)`. The luma (and alpha) phase step is
   `(dsrc << 21) / dst`; the chroma step is that step divided by the chroma subsampling factor (the subsampling is taken as 1 in
   a direction that is decimated). After the steps are computed, a horizontal `dsrc` of a YUV format is rounded down to even.
   Per plane, `psrc` is `dsrc` divided by the plane's subsampling factor (chroma planes only).
2. `caf` = `1 << 21` for the luma plane of a YUV format whose luma filter is the CA filter, else 0 (never for the other planes).
3. Scale class: horizontally it compares the undecimated source width with `dst`; vertically it compares the plane's `psrc` with
   `dst`. Edges as signed values: unity (`src == dst`) on an RGB format: both 0. Upscale (`dst >= src`, which includes equal
   sizes on a YUV format): left/top `edge1 = (1 << 15) - caf`; right/bottom
   `edge2 = -((1 << 15) + (dst - 1) * step - (psrc - 1) * 2^21 + caf)`. Downscale: `edge1 = 0`;
   `edge2 = -((dst - 1) * step - (psrc - 1) * 2^21 + step)`.
4. Convert each edge to pixels: `edge >= 0` gives `-(edge >> 21)`; `edge < 0` gives `ceil(-edge / 2^21)`.
5. A result >= 0 goes into the repeat field, a negative result into the fetch field (as a signed byte); the other field is 0.
6. REQ_PIXELS = `(roi_h + top + bottom) << 16 | (roi_w + left + right)` with the signed counts, where `roi_w`/`roi_h` are the
   plane's `psrc` in each direction. The C3 (alpha) group uses plane 3's values; downstream, like Linux, writes C3 `_TB` with the
   C3 `_LR` value (SRC1 `sde_hw_sspp.c`, `sde_hw_sspp_setup_pe_config`).

QSEED2 filter choice in the same code: YUV sources use the CA filter for luma and bilinear (upscale) or PCMN (downscale) for
chroma; RGB sources use bilinear/PCMN for component 0 and nearest-neighbour for components 1 and 2 (filter codes NEAREST 0,
BIL 1, PCMN 2, CA 3; SCALE_CONFIG horizontal filters at bits 8/12/16 with enable bit 0, vertical at 10/14/18 with enable bit 1).
The algorithm has not been exercised against hardware (see the hardware-test list in section 19).

### 5.7 QSEED3 / QSEED3LITE / QSEED4 scaler (offsets from the scaler base)

| Offset | Register | Fields |
|---|---|---|
| 0x000 | HW_VERSION | read; Linux compares against 0x1002 (QSEED3 1.2), 0x2004 (QSEED3LITE) and 0x3000 (QSEED4) |
| 0x004 | OP_MODE | enable bit 0, dir-enable bit 4, detail-enhancer bit 8, alpha bit 10, YUV (separate chroma filter) bit 12, not-DX (8-bit) bit 14, Y filter [17:16], UV filter [25:24], alpha filter bit 30 (v1.2) or [30:29], blend bit 31 |
| 0x00c | PHASE_INIT (v1.2: 6-bit fields) | |
| 0x010 .. 0x01c | Y/UV horizontal and vertical phase steps (24-bit) | |
| 0x020 | PRELOAD | 7-bit fields: x0 [6:0], y0 [14:8], x1 [22:16], y1 [30:24] |
| 0x024 .. 0x03c | Detail enhancer (sharpen, thresholds, adjust) | |
| 0x040 / 0x044 / 0x048 | SRC_SIZE_Y_RGB_A / SRC_SIZE_UV / DST_SIZE | `w \| h << 16` (17-bit widths) |
| 0x04c | LUT control | bit 0 swaps the coefficient LUT bank |
| 0x090 .. 0x09c | Phase init (21-bit, versions other than 1.2) | |
| 0x100 / 0x300 | QSEED3LITE LUT tables (33 entries), dir weight at 0x060 | |

Default (non-sharpening) configuration:

```
phase_step = (src << 21) / dst         per plane; chroma planes divide src by the subsampling factor
preload: horizontal 4, vertical 3 (QSEED4: vertical 2)
filters: bilinear for Y, UV and alpha; blend 1
enable only when scaling or when the source is YUV
with inline rotation (90°), swap the source width and height before computing steps
pixel extension: no repeat or extra fetch (LR = TB = 0); REQ_PIXELS = plane height << 16 | plane width (5.6.3)
```

The catalog stores the scaler version as `major << 16 | minor` (1.2 = 0x10002 on MSM8998/SDM845-class, 1.3, 1.4, 2.4, 3.0 to 3.4,
and 3.5 on DPU 13) while the comparisons above use the hardware register encoding. As a result Linux in practice: never takes the
QSEED3 1.2 path (6-bit PHASE_INIT at 0x00c), always writes the four 21-bit phase-init registers at 0x090..0x09c (all zero by
default), always uses the QSEED4 vertical preload of 2, and puts the alpha filter in [30:29]. When the scaler is not enabled,
OP_MODE is still written with bit 14 (8-bit source) and the alpha bits.

The downstream driver settles which encoding the checks need. SRC1 (`sde_hw_sspp.c`, `_sde_hw_sspp_get_scaler3_ver`, and
`sde_hw_util.c`, `sde_hw_get_scaler3_ver`) reads HW_VERSION (scaler + 0x000) once when the pipe is initialised and compares that
register value, not a catalog value. SRC2 (`sde_hw_sspp.c` pipe init, `sde_hw_catalog.c`) no longer reads the register: it takes
the value from the device-tree property `qcom,sde-qseed-scalar-version`, written in the same register encoding (its catalog
names 0x3005 as QSEED 3.5). Both use the same thresholds (`sde_hw_util.c`: 0x2004 QSEED3LITE, 0x3000 QSEED4). So the register
holds 0x1002 on QSEED3 1.2 hardware, and the rules are: register value 0x1002 uses the 6-bit
PHASE_INIT at 0x00c and the alpha filter in bit 30; any other value uses the 21-bit phase-init registers at 0x090..0x09c and the
alpha filter in [30:29]; values below 0x2004 use the QSEED3 LUT layout below; values below 0x3000 preload vertical 3 / horizontal
4, QSEED4 (0x3000 and up) vertical 2 / horizontal 4. OP_MODE bit 13 disables dynamic expansion, bit 5 enables corner detection and bit 6 the 45-degree direction filter (both only
with bit 4); downstream sets all three only when the user-space scaler configuration asks, so they are 0 by default. A driver
should therefore read HW_VERSION rather than trust the catalog encoding; Linux's catalog comparison reaches the right answer
only for QSEED4.

Coefficient LUTs (downstream, `sde_hwio.h` and `sde_hw_util.c`; Linux never loads them and relies on the reset contents):

- QSEED3 (version < 0x2004): LUT base scaler + 0x100. Five filter groups of four regions, each region `{count, offset}`, each count
  unit four 32-bit words: directional {18, 0x000}, {12, 0x120}, {12, 0x1e0}, {8, 0x2a0}; Y circular {6, 0x320}, {3, 0x3e0},
  {3, 0x440}, {3, 0x4a0}; UV circular {6, 0x500}, {3, 0x5c0}, {3, 0x620}, {3, 0x680}; Y separable {6, 0x380}, {3, 0x410},
  {3, 0x470}, {3, 0x4d0}; UV separable {6, 0x560}, {3, 0x5f0}, {3, 0x650}, {3, 0x6b0}. A directional LUT is 200 words, circular and
  separable LUTs 60 words each, 9 circular and 10 separable LUT sets selectable.
- QSEED3LITE: two separable filters at LUT base 0x100 + 0x000 (Y) and 0x100 + 0x200 (UV), 33 words each, 10 sets;
  DIR_FILTER_WEIGHT at scaler + 0x060 (low 8 bits).
- After writing, toggle the LUT swap bit (scaler + 0x04c bit 0) so the new bank is used at the next frame.

Detail-enhancer packing (downstream): SHARPEN level 1 [8:0], level 2 [24:16]; SHARPEN_CTL limit [12:9], precision shift [15:13],
clip [18:16], blend [23:20]; SHAPE_CTL quiet threshold [7:0], die-out [25:16]; THRESHOLD low [9:0], high [25:16]; ADJUST_DATA_0/1/2
three 10-bit values at bits 0, 10, 20. The coefficient and detail-enhancer values themselves are produced by Qualcomm's closed
user-space colour library and are not in any source (section 19).

QSEED2 (MDP5 and DPU 1.x VIG): phase steps are 21-bit fractions (unity `1 << 21`, maximum downscale 31, the register is 26 bits);
SCALE_CONFIG enables X and Y scaling with filters per component (bilinear when upscaling or equal, PCMN when downscaling; YUV
always enables scaling); decimation registers divide before the scaler.

### 5.8 CSC (VIG CSC, CDM, WB)

Nine matrix coefficients (stored as `value >> 7`, 13 bits, signed) are packed in pairs from offset +0x00 to +0x10; pre-clamp
(low/high per component) at +0x14..+0x1c and post-clamp at +0x20..+0x28 (shift 8 for 8-bit, 16 for the 10-bit CSC); pre-bias at
+0x2c..+0x34; post-bias at +0x38..+0x40. Where the CSC lives:

- QSEED2 VIG pipes with a CSC (MSM8996, MSM8953 class): the matrix block at pipe + 0x320; the enable bits are in the VIG OP_MODE
  register at the scaler base (pipe + 0x200): CSC enable bit 17, source is YUV bit 18, destination YUV bit 19.
- 10-bit CSC pipes (all QSEED3/3LITE/4 VIG pipes): the block at pipe + 0x1a00 (DPU 13: + 0x1800) starts with its own OP register
  (bit 0 enable, bit 1 source YUV) and the matrix registers begin 4 bytes later.

Default matrices (BT.601 limited range, 9-bit fractional values, so 0x200 = 1.0):

| Use | Matrix (row-major) | Pre-bias | Post-bias | Clamps |
|---|---|---|---|---|
| YUV -> RGB | 0x254 0x000 0x331 / 0x254 0xff37 0xfe60 / 0x254 0x409 0x000 | 0xfff0 0xff80 0xff80 | 0 0 0 | pre and post 0..0xff |
| RGB -> YUV | 0x083 0x102 0x032 / 0x1fb5 0x1f6c 0x0e1 / 0x0e1 0x1f45 0x1fdc | 0 0 0 | 0x10 0x80 0x80 | post: Y 0x10..0xeb, C 0x10..0xf0 |
| identity | 0x200 diagonal | 0 | 0 | 0..0xff |

(These are the MDP5 values.) DPU writes its tables through the packing described above (coefficient register = S15.16 value >> 7,
masked to 13 bits, so a negative coefficient appears as e.g. 0x1f37; each clamp register holds `low << shift | high`, i.e. the low
limit in the upper half). DPU tables:

| DPU table | Matrix (S4.9) | Pre-bias | Post-bias | Pre-clamp (low, high per component) | Post-clamp |
|---|---|---|---|---|---|
| YUV -> RGB, 8-bit CSC (QSEED2-class VIG) | 0x254 0 0x331 / 0x254 0x1f37 0x1e60 / 0x254 0x409 0 | 0xfff0 0xff80 0xff80 | 0 0 0 | Y 0x10..0xeb, Cb/Cr 0x10..0xf0 | 0..0xff |
| YUV -> RGB, 10-bit CSC (QSEED3/4 VIG) | same | 0xffc0 0xfe00 0xfe00 | 0 0 0 | Y 0x40..0x3ac, Cb/Cr 0x40..0x3c0 | 0..0x3ff |
| RGB -> YUV, 10-bit (CDM for DP YUV / writeback) | 0x083 0x102 0x032 / 0x1fb5 0x1f6c 0x0e1 / 0x0e1 0x1f45 0x1fdc | 0 0 0 | 0x40 0x200 0x200 | 0..0x3ff | Y 0x40..0x3ac, C 0x40..0x3c0 |

### 5.9 INTF (timing engine)

Offsets from the INTF base (full list in the DpuRegisters companion):

| Offset | Register | Offset | Register |
|---|---|---|---|
| 0x000 | TIMING_ENGINE_EN (bit 0) | 0x048 | UNDERFLOW_COLOR |
| 0x004 | CONFIG: ACTIVE_H_EN bit 29, ACTIVE_V_EN bit 30, PROG_FETCH_EN bit 31 | 0x04c | HSYNC_SKEW |
| 0x008 | HSYNC_CTL: period [31:16], pulse width [15:0] | 0x050 | POLARITY_CTL: HSYNC low bit 0, VSYNC low bit 1, DEN bit 2 |
| 0x00c / 0x010 | VSYNC_PERIOD_F0 / F1 (in pixel clocks) | 0x060 | CONFIG2: DATABUS_WIDEN bit 0, DATA_HCTL_EN bit 4, DCE_DATA_COMPRESS bit 12 |
| 0x014 / 0x018 | VSYNC_PULSE_WIDTH_F0 / F1 (pixel clocks) | 0x064 / 0x068 | DISPLAY_DATA_HCTL / ACTIVE_DATA_HCTL |
| 0x01c / 0x020 | DISPLAY_V_START_F0 / F1 | 0x084 | DSI_CMD_MODE_TRIGGER_EN |
| 0x024 / 0x028 | DISPLAY_V_END_F0 / F1 | 0x090 | PANEL_FORMAT |
| 0x02c .. 0x038 | ACTIVE_V_START/END F0/F1 | 0x0a8 / 0x0ac / 0x0b0 | FRAME_LINE_COUNT_EN / FRAME_COUNT / LINE_COUNT |
| 0x03c | DISPLAY_HCTL: end [31:16], start [15:0] | 0x170 | PROG_FETCH_START |
| 0x040 | ACTIVE_HCTL | 0x180 / 0x184 | MISR_CTRL / SIGNATURE |
| 0x044 | BORDER_COLOR | 0x230 / 0x234 / 0x238 | WD_TIMER_0 CTL / CTL2 / LOAD (DPU >= 8) |
| 0x25c | MUX: PINGPONG index [3:0] (0xf = none) | 0x26c | STATUS: bit 0 timing engine enabled; frame and line counts in FRAME_COUNT/LINE_COUNT |
| 0x280 | TEAR_MDP_VSYNC_SEL [3:0] | 0x284 .. 0x2b4 | Tear check (same layout as PP 0x000 .. 0x030, see 5.10) |

Timing formulas (all values in pixels or pixel-clock counts; `hpw/hbp/hfp/vpw/vbp/vfp` from the mode as `hsync_end - hsync_start`,
`htotal - hsync_end`, `hsync_start - hdisplay`, and the same vertically):

```
hsync_period = hpw + hbp + width + hfp
vsync_period = vpw + vbp + height + vfp
display_v_start = (vpw + vbp) * hsync_period + hsync_skew
display_v_end   = (vsync_period - vfp) * hsync_period + hsync_skew - 1
hsync_start_x = hbp + hpw;  hsync_end_x = hsync_period - hfp - 1
HSYNC_CTL = hsync_period << 16 | hpw
VSYNC_PERIOD_F0 = vsync_period * hsync_period;  VSYNC_PULSE_WIDTH_F0 = vpw * hsync_period
DISPLAY_HCTL = hsync_end_x << 16 | hsync_start_x
ACTIVE_HCTL / ACTIVE_V_*: 0 unless the active region differs from the display region (then
    active_h_start = hsync_start_x, active_h_end = start + xres - 1, active_v_end = active_v_start + yres * hsync_period - 1)
data_width = width; with DSC on a non-DP INTF: ceil(dce_bytes_per_line / 6) with widebus, else / 3;
             widebus without DSC on a non-DP INTF: width / 2
DISPLAY_DATA_HCTL = (hsync_start_x + data_width - 1) << 16 | hsync_start_x
DP INTF: display_v_start += hpw + hbp; display_v_end -= hfp; ACTIVE_* always programmed;
         DISPLAY_HCTL = ACTIVE_HCTL; CONFIG gets ACTIVE_H_EN | ACTIVE_V_EN
PANEL_FORMAT = bpc_g | bpc_b << 2 | bpc_r << 4 | 0x21 << 8   (YUV: 8-bit codes for all three)
UNDERFLOW_COLOR = 0xff; BORDER_COLOR = 0; FRAME_LINE_COUNT_EN = 3
POLARITY_CTL: bit set for a negative sync; DSI interfaces always 0
CONFIG2 (DPU >= 5): DATA_HCTL_EN unless (DSC and not widebus); DCE_DATA_COMPRESS for DSC on DSI with DPU >= 7
```

Mode adjustments before these formulas: for DP with widebus, move the front porches into the back porches and then halve every
horizontal value (width, back porch, front porch, pulse width). For DSI with DSC, `width = ceil(width * bpp / (bpc * 3))`. For
bonded (dual) DSI each INTF receives half of the horizontal values.

Programmable fetch (video mode): the hardware may need to begin fetching before vsync. With `wc = prog_fetch_lines_worst_case` from
the catalog (typically 24) and `sof = vbp + vpw`: if `sof >= wc` no early fetch is needed; otherwise use
`lines = min(vfp, wc - sof)`, `PROG_FETCH_START = (vtotal - lines) * htotal + 1` and set CONFIG bit 31.

### 5.10 PINGPONG

| Offset | Register | Notes |
|---|---|---|
| 0x000 | TEAR_CHECK_EN | 1 enables |
| 0x004 | SYNC_CONFIG_VSYNC | VSYNC_COUNTER_EN bit 19, VSYNC_IN_EN (hardware vsync) bit 20, count [18:0] |
| 0x008 | SYNC_CONFIG_HEIGHT | |
| 0x00c | SYNC_WRCOUNT | `start_pos + thresh_start + 1` |
| 0x010 | VSYNC_INIT_VAL | |
| 0x014 | INT_COUNT_VAL | read-only: read-pointer frame count [31:16], read-pointer line count [15:0] |
| 0x018 | SYNC_THRESH | continue [31:16], start [15:0] |
| 0x01c | START_POS | |
| 0x020 / 0x024 | RD_PTR_IRQ / WR_PTR_IRQ | line numbers that raise the read and write pointer interrupts |
| 0x028 / 0x02c | OUT_LINE_COUNT / LINE_COUNT | LINE_COUNT [15:0]: write-pointer line (line the DPU is currently sending) |
| 0x030 | AUTOREFRESH_CONFIG | enable bit 31, frame count [15:0] |
| 0x0a0 | DSC_MODE | 1 enables the DSC path (DPU < 7) |
| 0x0c8 | DCE_DATA_OUT_SWAP | bit 18: endian flip, set when DSC is used |
| dither base + 0x0 / 0x4 / 0x8.. | DITHER_EN / BITDEPTH / MATRIX | see below |

Tear check values for a command-mode panel (`vsync_hz` = rate of the `vsync` clock, 19.2 MHz):

```
SYNC_CONFIG_VSYNC = BIT(19) | BIT(20) | vsync_hz / (vtotal * refresh)
SYNC_CONFIG_HEIGHT = 2 * vtotal
VSYNC_INIT_VAL = vdisplay;  START_POS = vdisplay;  RD_PTR_IRQ = vdisplay + 1
SYNC_THRESH = 4 << 16 | 4;  SYNC_WRCOUNT = vdisplay + 4 + 1;  TEAR_CHECK_EN = 1
```

DPU >= 5 uses the identical registers in the INTF (0x280 .. 0x2b4: MDP_VSYNC_SEL, TEAR_CHECK_EN, SYNC_CONFIG_VSYNC, HEIGHT, WRCOUNT,
VSYNC_INIT_VAL, INT_COUNT_VAL, SYNC_THRESH, START_POS, RD_PTR_IRQ, WR_PTR_IRQ, OUT_LINE_COUNT, LINE_COUNT, AUTOREFRESH_CONFIG).

Current scan line of a command panel: if `SYNC_CONFIG_HEIGHT[15:0] < VSYNC_INIT_VAL[15:0]` the value is invalid (0xffff); else
`line = INT_COUNT_VAL[15:0]`, and `line - init` when `line >= init`, otherwise `line + 0xffff - init`.

Dither (DPU >= 3, used when the panel has 6 bits per component; writing `DITHER_EN = 0` alone turns it off): BITDEPTH = per-component code
(code 0 for a target depth of 6 bits or less, 1 for 7 bits, 2 for 8 bits) in 2-bit fields for components 0..3 and temporal
enable bit 8; the 4x4 matrix `15 7 13 5 / 3 11 1 9 / 12 4 14 6 / 0 8 2 10` is written four 4-bit entries per word at MATRIX + 0,
+4, +8, +12; then `DITHER_EN = 1`.

### 5.11 MERGE_3D and CWB

MERGE_3D: MUX at 0x0, MODE at 0x4 (`BIT(0) | (blend_mode - 1) << 1`, blend modes 1 frame interleave, 2 horizontal row interleave,
3 vertical row interleave, 4 column interleave; Linux uses horizontal row interleave (MODE = 3) to join two mixers for one
interface; 0 disables). CWB: MUX at 0x0 (source [3:0]), MODE at 0x4 ([2:0], tap point). The CWB block takes the output of a mixer
pair (odd mixers to odd CWB muxes, even to even) and sends it to the WB block through the CWB ping-pong ports.

### 5.12 DSC

DSC 1.1 (DPU < 7), offsets from the DSC base:

| Offset | Register | Contents |
|---|---|---|
| 0x000 | COMMON_MODE | SPLIT_PANEL bit 0, MULTIPLEX bit 1, VIDEO bit 2 |
| 0x004 | ENC | initial_lines [31:20] (command mode adds 1), slice_last_group_size [19:18] = `(slice_width + 2) mod 3`, bits_per_pixel [17:8] (4 fractional bits), block_pred_enable bit 7, line_buf_depth [6:3], simple_422 bit 2, convert_rgb bit 1, 10-bit input bit 0 |
| 0x008 | PICTURE | width [31:16], height [15:0] |
| 0x00c | SLICE | width [31:16], height [15:0] |
| 0x010 | CHUNK_SIZE | slice_chunk_size << 16 |
| 0x014 | DELAY | initial_dec_delay [31:16], initial_xmit_delay [15:0] |
| 0x018 / 0x01c / 0x020 | SCALE_INITIAL / DEC_INTERVAL / INC_INTERVAL | |
| 0x024 | FIRST_LINE_BPG_OFFSET | |
| 0x028 | BPG_OFFSET | nfl_bpg_offset [31:16], slice_bpg_offset [15:0] |
| 0x02c | DSC_OFFSET | initial_offset [31:16], final_offset [15:0] |
| 0x030 | FLATNESS | det_thresh [17:10] (`2 << (bpc - 8)`), max_qp [9:5], min_qp [4:0] |
| 0x034 | RC_MODEL_SIZE | |
| 0x038 | RC | tgt_offset_low [21:18], tgt_offset_high [17:14], quant_incr_limit1 [13:9], limit0 [8:4], edge_factor [3:0] |
| 0x03c + 4i | RC_BUF_THRESH[i] | i = 0..13 |
| 0x074 + 4i / 0x0b0 + 4i / 0x0ec + 4i | RANGE_MIN_QP / MAX_QP / BPG_OFFSET | i = 0..14 |
| DSC base + `0x1800 - 0x3fc * index` | DSC_CTL(index) | source PINGPONG [2:0], 0xf = none |

Initial lines: `ssm = 84` for bpc < 10 else 92; `pixels = 3 * ssm + initial_xmit_delay + 47`, plus `3 * ssm` when one encoder
handles more than one slice of a line; `initial_lines = ceil(pixels / slice_width)`. The encoder input width is
`(pic_width / slice_width) * slice_width / num_dsc`.

DSC 1.2 (DPU >= 7) has a common register (`CMN_MAIN_CNF` at the DSC base: SPLIT_PANEL bit 0, MULTIPLEX bit 1, active slices per
encoder [8:7]), an encoder sub-block and a control sub-block. A DSC 1.2 block holds two encoders: encoder 0 at
+0x100 with its control at +0xf00, encoder 1 at +0x200 with its control at +0xf80 (catalog sub-block bases):

| Encoder offset | Register | Contents |
|---|---|---|
| 0x00 | DF_CTRL | initial_lines [7:0], VIDEO bit 9, output buffer max address [31:18] = `2400 / slices_per_encoder` (halved with native 4:2:x) `- 1` |
| 0x30 | MAIN_CONF | DSC minor version [31:28], native 4:2:2 bit 22, native 4:2:0 bit 21, block prediction bit 20, bpp [19:10] (doubled for native 4:2:x), line_buf_depth [9:6], convert_rgb bit 4, bpc [3:0] |
| 0x34 / 0x38 | PICTURE_SIZE / SLICE_SIZE | width [15:0], height [31:16] |
| 0x3c | MISC_SIZE | slice_chunk_size |
| 0x40 | HRD_DELAYS | initial_xmit_delay [15:0], initial_dec_delay [31:16] |
| 0x44 / 0x48 | RC_SCALE / RC_SCALE_INC_DEC | initial scale [5:0] / increment [15:0], decrement [26:16] |
| 0x4c .. 0x58 | RC_OFFSETS_1..4 | first/second line bpg [4:0]/[9:5]; nfl/slice bpg; initial/final offset; nsl bpg / second-line adjust |
| 0x5c | FLATNESS_QP | min [4:0], max [9:5], det_thresh [17:10] |
| 0x60 | RC_MODEL_SIZE | |
| 0x64 | RC_CONFIG | edge factor [3:0], limit0 [12:8], limit1 [17:13], tgt high [23:20], tgt low [27:24] |
| 0x68 .. 0x74 | RC_BUF_THRESH_0..3 | four 8-bit thresholds per word (14 in total) |
| 0x78 .. 0x80 / 0x84 .. 0x8c | RC_MIN_QP_0..2 / RC_MAX_QP_0..2 | five 5-bit values per word |
| 0x90 .. 0x98 | RC_RANGE_BPG_OFFSETS_0..2 | five 6-bit values per word |

| Control offset | Register | Contents |
|---|---|---|
| 0x00 | CTL | source PINGPONG [2:0], 0xf = none |
| 0x04 | CFG | native 4:2:2 bit 8, native 4:2:0 bit 9, input is YUV (no RGB conversion) bit 10, 8 bpc bit 11, split panel bit 12, multiplex bit 13, command mode bit 17 |
| 0x08 / 0x0c | DATA_IN_SWAP / CLK_CTRL | |

DSC pairs are allocated starting at an even index and each DSC must be fed from a PINGPONG of the same parity (even with even).

### 5.13 WB (writeback) and CDM

WB registers are listed in the DpuRegisters companion. DST_FORMAT has the SSPP SRC_FORMAT layout (chroma [25:23], plane type
[20:19], alpha present bit 8, alpha forced from WB_ALPHA_X_VALUE bit 14, YUV bit 15, pack tight bit 17, MSB align bit 18, unpack
count [13:12], bpp-1 [10:9]); DST_PACK_PATTERN holds the element order; YSTRIDE0 = `pitch0 | pitch1 << 16`, YSTRIDE1 =
`pitch2 | pitch3 << 16`; OUT_SIZE = `height << 16 | width`; ALPHA_X_VALUE = 0xff; DST0..3_ADDR are the plane addresses; WB_MUX
[3:0] selects the source PINGPONG (`pp & 7`), or 0xd / 0xb for the first or second CWB port pair, 0xf for none.

CDM (chroma down-sampler, used for YUV output on DP and WB): a CSC with the RGB-to-YUV matrix from 5.8 followed by a horizontal
and vertical down-sampler (CDWN2 at CDM + 0x100) and, for HDMI/DP packing, HDMI_PACK at + 0x200. The DPU binds it to an INTF or WB
through its MUX and flushes it with CTL bit 26 plus CTL_CDM_FLUSH.

CDM registers (offsets from the CDM base; Linux `dpu_hw_cdm.c`, same layout in SRC2 `sde_hw_cdm.c`):

| Offset | Register | Fields |
|---|---|---|
| 0x000 | CSC_10_OPMODE | enable bit 0, source is YUV bit 1, destination is YUV bit 2 (Linux: enable and destination YUV, source RGB) |
| 0x004 .. | CSC_10 matrix, clamps and biases | 10-bit CSC layout of 5.8 (RGB -> YUV BT.601 limited table) |
| 0x100 | CDWN2_OP_MODE | enable bit 0, horizontal enable bit 1, vertical enable bit 2, horizontal method [4:3], vertical method [6:5], 8-bit output bit 7 (clear for 10-bit output) |
| 0x104 | CDWN2_CLAMP_OUT | `high << 16 \| low`; Linux writes 0x3ff << 16 \| 0 |
| 0x108 / 0x10c | CDWN2_PARAMS_3D_0 / _1 | not written by Linux |
| 0x110 .. 0x118 | CDWN2_COEFF_COSITE_H_0..2 | horizontal co-sited filter: 0x00000016, 0x000001cc, 0x0100009e |
| 0x11c .. 0x124 | CDWN2_COEFF_OFFSITE_H_0..2 | horizontal off-site filter: 0x000b0005, 0x01db01eb, 0x00e40046 |
| 0x128 | CDWN2_COEFF_COSITE_V | 0x00080004 |
| 0x12c | CDWN2_COEFF_OFFSITE_V | 0x00060002 |
| 0x130 | CDWN2_OUT_SIZE | `height << 16 \| width` (16 bits each) |
| 0x200 | HDMI_PACK_OP_MODE | enable bit 0, chroma sampling code (5.6 SRC_FORMAT encoding) in [2:1] |
| 0x224 | CDM_MUX (DPU >= 5) | [3:0]: PINGPONG index `pp & 7`, 0xd for a CWB pingpong, 0xf for none |

Down-sampler method codes (both directions): 0 pixel drop, 1 average, 2 co-sited filter, 3 off-site filter. The coefficient
registers are written only for the method that uses them. Linux selects the methods from the output chroma sampling: 4:4:4 no
down-sampling; 4:2:2 (H2V1) horizontal co-sited only; 4:2:0 horizontal co-sited and vertical off-site; H1V2 is rejected. HDMI
packing (output type HDMI, also used for DP) sets HDMI_PACK_OP_MODE = `1 | chroma_sample << 1`; writeback leaves it 0. The output
size is the mode's active size; the output is 10-bit only for DX (10-bit) formats.

WB registers beyond the format (Linux `dpu_hw_wb.c`): DST_OP_MODE (0x004) written 0; DST_WRITE_CONFIG (0x048) 0;
DST_ADDR_SW_STATUS (0x2b0) 0; QoS LUTs DANGER 0x084, SAFE 0x088, QOS_CTRL 0x090, CREQ_LUT_0/1 0x098/0x09c (DPU 13 uses the common
v13 QoS block instead); UBWC_STATIC_CTRL 0x144; CROP_CTRL / CROP_OFFSET 0x154 / 0x158 (not used by Linux); CLK_CTRL 0x178 bit 0
forces the clock on (DPU >= 9); CDP_CNTL 0x2b4 (5.6 CDP layout); with the XY-ROI feature OUT_IMAGE_SIZE (0x2c0) =
`dest_h << 16 | dest_w`, OUT_XY (0x2c4) = 0 and OUT_SIZE = the ROI size.

The downstream writeback code (SRC2 `sde_hw_wb.c`) adds what Linux leaves out: DST_FORMAT bit 21 for 10-bit (DX) formats, bit 11
for 90° rotation, bit 31 for tiled and UBWC formats; for UBWC also DST_OP_MODE bit 0 and DST_WRITE_CONFIG = `hbb << 8` plus 0x8
for RGB565, and on UBWC 1.0/2.0 UBWC_STATIC_CTRL = `swizzle | hbb << 4` (plus bit 8 on 1.0); OUT_XY (0x2c4) = `roi_y << 16 |
roi_x` for a non-zero ROI origin; CROP_CTRL (0x154) = 1 to enable cropping with CROP_OFFSET (0x158) = `y << 16 | x`, 0 to
disable; DST_ADDR_SW_STATUS bit 0 for a secure (protected) buffer. Registers listed by both drivers but written by neither:
DITHER_BITDEPTH 0x024, MATRIX_ROW0..3 0x030..0x03c, ROTATION_DNSCALER 0x050, ROTATOR_PIPE_DOWNSCALER 0x054,
N16_INIT_PHASE_X/Y_C03/C12 0x060..0x06c, CSC base 0x260. Writeback works without them (both drivers leave them at reset); their
field layouts are in no public source (section 19). Downstream dithers concurrent-writeback output in the PINGPONG dither block
instead of WB DITHER_BITDEPTH.

### 5.14 VBIF

| Offset | Register | Use |
|---|---|---|
| 0x0000 | VERSION | |
| 0x0008 / 0x000c | CLK_FORCE_CTRL0 / 1 | per-client clock force (bit `xin_id`) |
| 0x0020 .. 0x002c | QOS_REMAP_00 .. 11 | |
| 0x00ac | WRITE_GATHER_EN | bit `xin_id` set for every write client |
| 0x00b0 + 4 * (xin / 4) | IN_RD_LIM_CONF0..2 | outstanding read limit, 8 bits per client at `(xin mod 4) * 8` |
| 0x00c0 + 4 * (xin / 4) | IN_WR_LIM_CONF0..2 | outstanding write limit, same layout |
| 0x0160 / 0x0164 | OUT_AXI_AMEMTYPE_CONF0 / 1 | memory type, 3 bits per client at `(xin mod 8) * 4`; clients 8..15 in CONF1 |
| 0x0190 / 0x0194 / 0x019c | XIN_PND_ERR / XIN_SRC_ERR / XIN_CLR_ERR | error status and clear |
| 0x0200 / 0x0204 | XIN_HALT_CTRL0 / 1 | request halt (bit `xin`) / halt acknowledged (bit `xin`) |
| 0x0550 + 8 * level + 4 * (xin >= 8) | XINL_QOS_RP_REMAP_000 | priority remap, 3 bits per client at `(xin mod 8) * 4` |
| RP_REMAP + `qos_rp_remap_size` + same | XINL_QOS_LVL_REMAP | level remap, same layout (size per SoC in the catalog, 0x20 or 0x40) |

Outstanding-transaction (OT) limit update for one client `xin` (done when a pipe is configured):

1. For write clients set `WRITE_GATHER_EN` bit `xin`.
2. Limit = catalog `default_ot_rd_limit` or `default_ot_wr_limit` (0 means leave alone). For writeback-to-display ("WFD") clients
   on VBIFs with the dynamic OT feature, pick the first entry of the dynamic table whose pixel rate `fps * w * h` is not exceeded.
3. If the current IN_*_LIM_CONF field already holds the value, stop.
4. Write the new 8-bit value, set XIN_HALT_CTRL0 bit `xin`, poll XIN_HALT_CTRL1 bit `xin` every 0.5 to 1 ms up to the catalog
   `xin_halt_timeout` (0x4000 µs on most SoCs), then clear the halt request (XIN_HALT_CTRL0 bit `xin` = 0). The clear is
   unconditional: both Linux (`dpu_vbif.c`, `dpu_vbif_set_ot_limit`) and the downstream driver (SRC2 `sde_vbif.c`) write it after
   the wait whether or not the acknowledge arrived; a time-out is only logged. Downstream forces the client clock on
   (CLK_FORCE_CTRL) around the halt and releases it afterwards.

QoS remap: for every priority level `i` of the catalog's RT or NRT table write the level value into both remap registers for the
client. Memory types: at init write `memtype[j]` for every client `j` listed in the catalog.

### 5.15 DSPP

PCC (polynomial colour correction) at the PCC sub-block: three rows of coefficients (R, G, B outputs) with constant, R, G, B terms;
each coefficient is written into an 18-bit field with 15 fractional bits after taking the CTM's S31.32 sign-magnitude value
(Linux drops the sign bit when converting; hardware-test list in section 19). PCC enable bit 0 at the sub-block base.

PCC register layout from the downstream driver (SRC1 `sde_hw_color_processing_v1_7.c`), offsets from the PCC sub-block, each term
three registers `+ 4 * output` (output 0 = R/Y, 1 = G/Cb, 2 = B/Cr): constant 0x004 (16-bit field, mask 0xffff), R 0x010, G
0x01c, B 0x028, RG 0x034, RB 0x040, GB 0x04c, RGB 0x058, and on PCC v4 also RR 0x064, GG 0x070, BB 0x07c (second-order terms;
SRC1 `sde_hw_color_proc_common_v4.h` and `sde_hw_color_proc_v4.c`, which writes the 11 terms per output without masking).
In the v1.7 code coefficient registers take 18 bits (mask 0x3ffff). Linux (`dpu_hw_dspp.c`, `dpu_crtc.c`) writes only the nine
R, G, B terms (the constant registers keep their reset value), each as `((value & ~BIT63) >> 17) & 0x3ffff` from the S31.32 CTM
entry, i.e. 3 integer bits and 15 fraction bits of the magnitude, sign dropped; it then writes 1 to the enable register. The
downstream driver writes whatever user space supplies masked to 18 bits, so the 18-bit field is presumably two's complement
S2.15; no source states it (hardware-test list in section 19). GC (gamma) LUT at the GC
sub-block. On DPU >= 7 flush via CTL_DSPP_n_FLUSH bit 4 (PCC) or bit 5 (GC) and CTL_FLUSH bit 29; earlier DPUs flush DSPP0..3 with
CTL_FLUSH bits 13, 14, 15, 21.

### 5.16 MDP5 specifics

The MDP5 register map is in the Mdp4Mdp5Registers companion and the per-SoC block bases in the Mdp5Catalog companion. The points
that differ from DPU:

- **SMP (shared memory pool).** Source pipes have no private line buffers; they borrow 2 KB or 4 KB "MMBs" from a pool. Entries per
  MMB = `mmb_size / 16`. For each plane of a format, `blocks = ceil(width * cpp / hsub * 2 lines / mmb_size)` (two lines of
  buffering; YUV chroma planes use the subsampled width). MMBs are assigned to clients (client id = per-pipe base from the catalog +
  plane index) through SMP_ALLOC_W and SMP_ALLOC_R, where each 32-bit register describes three MMBs (`register index = mmb / 3`,
  8 bits per MMB holding the client id). Watermarks per pipe: with `n` blocks and `e` entries per block,
  `unit = n * e / 4`; WM0 = unit, WM1 = 2 * unit, WM2 = 3 * unit (REQPRIO_FIFO_WM0..2). Blocks listed in `reserved_state` are never
  handed out, and `reserved[client]` blocks are pre-assigned. Release clears the client field and the watermarks.
- **CTL_OP.** `INTF_NUM(intf + 1)` (0 for a virtual/writeback interface), CMD_MODE for DSI command panels, WB line mode for
  writeback, `PACK_3D_ENABLE | PACK_3D(1)` when a right mixer is paired with the left one.
- **DISP_INTF_SEL.** Fields INTF0..INTF3 hold the interface type (DSI, HDMI, eDP, WB per `mdp5_intf_type`).
- **CTL start.** `CTL_START = 1` only for writeback, or for DSI command mode while the encoder is enabled.
- **Cursor.** Hardware cursor pipes are staged through LAYER_EXT_REG CURSOR0/CURSOR1 fields; LAYER_REG gets CURSOR_OUT. Stages >= 6
  set the pipe's bit-3 field in LAYER_EXT_REG. BORDER_COLOR is set in LAYER_REG when no base plane is present. When the SoC has no
  cursor flush bit, a cursor flush becomes a mixer flush. The pending flush mask is ANDed with the per-SoC `flush_hw_mask`; the CTL
  flush bit 17 is added whenever a blend-trigger is pending. A commit is complete when CTL_FLUSH reads back as 0 for the flushed bits.
- **Scaler (QSEED2-like).** `phase_step = (src << 21) / dst` (26-bit field); chroma planes divide `src` by the subsampling. The
  field holds a step below `2^26`, i.e. a ratio strictly below 32 (`31 + 2097151 / 2^21`); Linux rejects only `src > 32 * dst`,
  so an exact 32:1 request passes its check and overflows the field (the step `32 << 21` needs 27 bits): limit downscaling to
  `src < 32 * dst`. The downstream catalog (SRC1 `sde_hw_catalog.c`, written for the DPU-era SDE targets) is stricter still: VIG and
  RGB pipes upscale at most 20x and downscale at most 4x without decimation. Filters: bilinear when upscaling or equal, PCMN when downscaling.
  Pixel extension for scaling: left/top extension 0, right/bottom 1.
- **Layer mixer.** Per-stage FG_ALPHA = `alpha >> 8`, BG_ALPHA = `0xff - fg` for constant-alpha planes; the opaque / premultiplied /
  coverage policies of 12.3 apply. The right mixer of a split pair sets `BLEND_COLOR_OUT.SPLIT_LEFT_RIGHT`. LM_OUT_SIZE is half the
  mode width when two mixers drive one display.
- **Video-mode interface timing** (MDP5 INTF registers, same meaning as DPU INTF):

  ```
  hsync_start_x = htotal - hsync_start;  hsync_end_x = htotal - (hsync_start - hdisplay) - 1
  vsync_period = vtotal * htotal;        vsync_len = (vsync_end - vsync_start) * htotal
  display_v_start = (vtotal - vsync_start) * htotal;  display_v_end = vsync_period - (vsync_start - vdisplay) * htotal - 1
  eDP: display_v_start += htotal - hsync_start;  display_v_end -= hsync_start - hdisplay
  PANEL_FORMAT = 0x2100 | (bpc 4 -> 0x00, 5 -> 0x15, 6 -> 0x2a, 8 -> 0x3f)
  UNDERFLOW_COLOR = 0xff; FRAME_LINE_COUNT_EN = 3; DSI: sync polarities active high
  ```

  Disable: TIMING_ENGINE_EN = 0, flush, wait one vblank. Enable: TIMING_ENGINE_EN = 1, then flush.
- **Command-mode tear check** (PINGPONG on MDP5): vsync clock 19.2 MHz; `SYNC_CONFIG_VSYNC = COUNTER_EN | IN_EN |
  clk / (vtotal * refresh)`; HEIGHT = `2 * vtotal`; the other values as in 5.10 (`INIT = vdisplay`, `RD_PTR_IRQ = vdisplay + 1`,
  `START_POS = vdisplay`, threshold 4/4), AUTOREFRESH = 0, TEAR_CHECK_EN = 1.
- **Interrupts.** MDP5_INTR_EN / STATUS / CLEAR in the MDP block (bit list in the companion); enable a source by writing its CLEAR
  bit and then setting its EN bit.

### 5.17 MDP4 specifics

- Overlay mixers OVLP0 (LCDC/DSI) and OVLP1 (DTV), each with stages whose FG_ALPHA, BG_ALPHA, OP, CO3 and transparency registers
  are in the companion. Per stage: FG_ALPHA 0xff, BG_ALPHA 0; OP = `FG_PIXEL | BG_FG_PIXEL | BG_INV` for planes with alpha, otherwise
  the constant-alpha selections; CO3 = 1; transparency low/high = 0.
- LAYERMIXER_IN_CFG assigns pipes to mixer stages; with revision >= 2 set LAYERMIXER_IN_CFG_UPDATE_METHOD = 1 (update at vsync).
- OVERLAY_FLUSH bits: OVLP0 0, OVLP1 1, VG1 2, VG2 3, RGB1 4, RGB2 5.
- DISP_INTF_SEL: PRIM, SEC and EXT selections plus DSI video / DSI command bits.
- DMA_E quantisation (for the DTV path): DMA_E_QUANT(0..2) = 0x00ff0000 each.
- LVDS: see 12.6.

## 6. Access patterns

- All registers are 32-bit, little endian, accessed with plain 32-bit loads and stores. The DPU, DSI, DP and HDMI blocks have no
  side-effect-on-read registers except interrupt status registers (which are cleared by writing the CLEAR register, not by reading).
- Read-modify-write is required for shared registers: CTL ACTIVE registers (several encoders share a CTL), INTF_CONFIG (fetch enable
  shares it with the active-region bits), INTF_MUX, VBIF limit and remap registers, MDP_VSYNC_SEL, SPLIT_DISPLAY registers,
  clock-force registers and SSPP multirect registers.
- Ordering: register writes to a block must be complete before the flush that latches them, and the flush must precede the START
  for command mode. Linux issues a write barrier (`wmb`) between them; a driver needs a store barrier between the programming writes
  and the CTL_FLUSH / CTL_START writes, and between clock-force writes and the following register access.
- CTL double buffering: everything except CTL_FLUSH, CTL_START, CTL_PREPARE, CTL_SW_RESET and interrupt registers is latched at the
  next vsync (video) or at START (command / writeback). Reading back a register returns the programmed (not the active) value.
- Polling idioms used by the sequences: CTL_SW_RESET bit 0 (2 ms budget), VBIF halt acknowledge, DSI and DP status bits
  (section 7), INTF_STATUS bit 0 for "timing engine running".
- DSI 6G: all host register offsets in the DsiRegisters companion are the v2 offsets; on 6G add 4 to every offset except the
  version register at 0x0.
- DP: the controller is split into AHB, AUX, LINK and per-stream P0..P3 regions; the register companion names each register with its
  region. AUX data is pushed and pulled through a single data register with an index (section 13.4).

## 7. Initialization

### 7.1 MDSS wrapper

1. Power the MDSS GDSC, enable the wrapper clocks and vote the interconnect paths (`mdp0-mem`/`mdp1-mem` peak 400 MB/s, `cpu-cfg` per SoC).
2. Read MDSS_HW_VERSION and pick the UBWC configuration for the SoC (highest bank bit, swizzle, AMSBC, macrotile mode, UBWC version).
3. Write UBWC_STATIC (9.3) and, on MDSS >= 6.0, UBWC_CTRL_2 and UBWC_PREDICTION_MODE.
4. Register the chained interrupt handler (14.1).

### 7.2 DPU

1. Runtime-resume the DPU (clocks per 4.3; set `core` to the catalog maximum while probing).
2. Read the core revision at TOP + 0x0 and select the catalog entry by the device tree compatible (the revision is informational).
3. Attach the SMMU context bank. Before doing so, if the bootloader left a display running, stop every INTF timing engine
   (TIMING_ENGINE_EN = 0) so that no fetch hits an unmapped address (MDP5 does the same and waits 16 ms; MDP4 clears its
   DTV/LCDC/DSI enables and waits 16 ms).
4. Initialise each block from the catalog (no register writes are needed except as below).
5. VBIF: write the memory types (5.14), and for each SSPP/WB client set the default OT limits and QoS remap when the pipe is first
   used.
6. SC8180X only: program MDP_DP_PHY_INTF_SEL with `INTF0 = 1, INTF1 = 2` style mapping of DP controllers to PHYs (Linux passes
   the pair {1, 2}); other SoCs have a fixed mapping.
7. Initialise the interrupt block: select the register set by major version (legacy < 7, 7xxx for 7..12, 13xx for >= 13), clear
   every enabled register (write all ones to each CLEAR) and write 0 to each EN.
8. Set the performance limits from the catalog (`max_core_clk_rate` default from the `core` clock's OPP table, `min_dram_ib`,
   `bw_inefficiency_factor`, `clk_inefficiency_factor`, `max_bw_low/high`).

### 7.3 MDP5

1. Enable `bus`, `iface`, `core`, `vsync` (and `lut` if present). Read MDP_HW_VERSION and select the configuration by its minor.
2. Clear all interrupts (CLEAR = ~0) and disable them (EN = 0).
3. For every CTL write CTL_OP = 0; write DISP_INTF_SEL = 0.
4. For each interface: TIMING_ENGINE_EN = 0 and FRAME_LINE_COUNT_EN = 3 (so splash fetches stop), then wait 16 ms.
5. Attach the IOMMU, initialise SMP with the per-SoC pool size and reserved blocks.

### 7.4 MDP4

1. Enable `core_clk` (APQ8064: 266.667 MHz), `iface_clk`, `bus_clk`, and `lut_clk` for revision >= 2.
2. Read MDP_HW_VERSION; major must be 4, minor is the revision.
3. Revision > 1: write CS_CONTROLLER0 = 0x0707ffff and CS_CONTROLLER1 = 0x03073f3f.
4. PORTMAP_MODE = 3; READ_CNFG = 0x02222.
5. Fetch configuration for DMA_P, DMA_S, DMA_E and VG1, VG2: 0x47 when the revision >= 1 or the core clock >= 90 MHz; otherwise
   0x27 for the DMA engines and 0x43 for the VG pipes.
6. Revision >= 2: LAYERMIXER_IN_CFG_UPDATE_METHOD = 1.
7. LAYERMIXER_IN_CFG = 0; VG1/VG2 op mode = 0; DMA_P/S/E op mode = 0 and OVLP CSC config = 0.
8. Revision > 1: RESET_STATUS = 1.
9. DTV_ENABLE = LCDC_ENABLE = DSI_ENABLE = 0; wait 16 ms before attaching the IOMMU.

### 7.5 DSI host

1. Map the `dsi_ctrl` region (with the AHB clock on). Read the 32-bit word at offset 0x1f0 (DSI_VERSION, MAJOR in [31:24]).
   Non-zero: an old host; MAJOR must be <= 2 (2 = DSI v2, APQ8064), other values are rejected; the registers use the unshifted
   offsets. Zero (on 6G this offset is an unused scratch register): read 0x1f4 (DSI_VERSION shifted by 4); its MAJOR must be 3
   ("6G"), and the 32-bit HW_VERSION at offset 0x0 is the minor used for the table in 7.9. On 6G every register other than
   HW_VERSION is 4 bytes above its v2 offset.
2. Pick the configuration (supplies, clocks, base addresses) from the version table in 7.9. The controller index is the position of
   the region's base address in that table.
3. Get the PHY (section 7.7), the bus clocks and the link clocks (`byte`, `pixel`, `core`/esc, `byte_intf`).
4. Software reset (7.6 step 5) and power down until a mode is set.

### 7.6 DSI power-on for a mode

1. Enable the SFPB master port (APQ8064 only; SFPB arbiter register in the HdmiEdp companion).
2. Enable the supplies with the loads from 4.5.
3. Compute the link clocks (12.4) and set the rates: `byte`, `pixel`, `core` (escape) and `byte_intf` (byte / 2 when the PHY
   requests it). On v2 also `src` = pclk * bpp / 8 and an escape clock found by searching dividers 1..16 for a rate between 20 MHz
   and 5 MHz. On 6G >= 2.9, first re-parent `byte_src` and `pixel_src` to the PHY PLL outputs.
4. Enable the PHY: for bonded DSI reset both PHYs (PHY_RESET = 1, wait 1 ms, 0, wait 100 µs) and enable both before either host;
   otherwise reset and enable the one PHY. PHY enable programs the PLL rate, the lane timings (Algorithms companion, section 1) and
   the lane configuration (section 15.4).
5. Enable the link clocks: 6G order `core` (esc), `byte`, `pixel`, `byte_intf`; v2 order `byte`, `esc`, `src`, `pixel`.
6. Program the timing registers (12.4), then software-reset the host: if CTRL.ENABLE is set, write CTRL with ENABLE cleared and
   a barrier; write CLK_CTRL = AHBS_HCLK_ON | AHBM_SCLK_ON | PCLK_ON | DSICLK_ON | BYTECLK_ON | ESCCLK_ON | FORCE_ON_DYN_AHBM_HCLK (the
   reset only works with the clocks running), barrier; RESET = 1, wait 20 ms, RESET = 0, barrier; if ENABLE was set before, write the
   original CTRL value back.
7. Program the host (12.4 "host enable").
8. At display enable, set the operating mode (video: VID_MODE_EN; command: CMD_MODE_EN plus the CMD_MDP_DONE interrupt).

### 7.7 DSI PHY

The PHY driver programs, in this order: regulators (`vdds`, or the 28 nm `vddio`), the PLL (Algorithms companion section 2), the
timing registers from the D-PHY/C-PHY generator (Algorithms section 1) and the lane settings. The 7 nm family sequence is given in
full in 15.4; the 10 nm sequence in 15.5; the 14 nm, 20 nm, 28 nm and 28 nm-8960 sequences in 15.6.

### 7.8 HDMI

1. Enable the per-SoC HPD supplies, the HPD clocks and the HPD/DDC pins.
2. HPD block: USEC_REFTIMER = 0x0001001b (19.2 MHz reference, 1 µs tick); PHY software reset (toggle HDMI_PHY_CTRL SW_RESET and
   SW_RESET_PLL according to their *_LOW polarity bits with 100 ms between assert and release); HPD_INT_CTRL = INT_CONNECT | INT_EN;
   HPD_CTRL with TIMEOUT 0x1fff, written once with ENABLE cleared and once with ENABLE set.
3. DDC: see 13.3.
4. On a mode set: power the PHY (8996: PLL per the Algorithms companion section 3), program timing and infoframes (12.5), then turn
   the controller on.

### 7.9 Configuration tables

DSI host versions (6G minor values read from offset 0x0; `major` 3 for 6G):

| Version | HW_VERSION value | Configuration | io_start (DSI0 / DSI1) | Supplies (load µA) | Bus clocks |
|---|---|---|---|---|---|
| v2 (APQ8064) | DSI_VERSION at 0x1f0 != 0 | 8064 | 0x4700000 / 0x5800000 | vdda 100000, avdd 10000, vddio 100000 | core_mmss, iface, bus |
| 1.0, 1.0.2, 1.1, 1.1.1, 1.2 | 0x10000000, 0x10000002, 0x10010000, 0x10010001, 0x10020000 | MSM8974 / APQ8084 | 0xfd922800 / 0xfd922b00 | vdd 150000, vdda 100000, vddio 100000 | mdp_core, iface, bus, core_mmss |
| 1.3 | 0x10030000 | MSM8994 | 0xfd998000 / 0xfd9a0000 | vdda 100000, vddio 100000, vcca 10000, vdd 100000, lab_reg, ibb_reg | mdp_core, iface, bus, core_mmss |
| 1.3.1 | 0x10030001 | MSM8916 | 0x1a98000 | vdda 100000, vddio 100000 | mdp_core, iface, bus |
| 1.4.1 | 0x10040001 | MSM8996 | 0x994000 / 0x996000 | vdda 18160, vcca 17000, vddio 100000 | mdp_core, iface, bus, core_mmss |
| 1.4.2 | 0x10040002 | MSM8976 | 0x1a94000 / 0x1a96000 | vdda 100000, vddio 100000 | mdp_core, iface, bus |
| 2.0.0 | 0x20000000 | MSM8998 | 0xc994000 / 0xc996000 | vdd 367000, vdda 62800 | iface, bus, core |
| 2.1.0 | 0x20010000 | SDM660 | 0xc994000 / 0xc996000 | vdda 12560 | iface, bus, core, core_mmss |
| 2.2.1, 2.3.0, 2.3.1, 2.4.0, 2.4.1, 2.6.0 | 0x20020001 .. 0x20040001, 0x20060000 | SDM845 family | 0xae94000 / 0xae96000, or 0x5e94000 (QCM2290, SM6115, SM6125, SM6375) | vdda 21800, refgen | iface, bus |
| 2.5.0 | 0x20050000 | SC7280 | 0xae94000 / 0xae96000 | vdda 8350, refgen | iface, bus |
| 2.5.1 | 0x20050001 | SA8775P | 0xae94000 / 0xae96000 | vdda 8300, refgen | iface, bus |
| 2.7.0 | 0x20070000 | SM8550 | 0xae94000 / 0xae96000 | vdda 16800 | iface, bus |
| 2.8.0 | 0x20080000 | SM8650 | 0xae94000 / 0xae96000 | vdda 16600 | iface, bus |
| 2.9.0 | 0x20090000 | SM8750 (SM8650 configuration, newer host operations) | 0xae94000 / 0xae96000 | vdda 16600 | iface, bus; byte_src and pixel_src re-parented |
| 2.10.0 | 0x200a0000 | Kaanapali | 0x9ac0000 / 0x9ac3000 | vdda 16600 | iface, bus; as 2.9 |

(Hosts 2.0 and later use the "v2" host operations with a GEM-allocated DMA buffer and the `byte_intf` clock. Version-gated
host features: BLOCK_DMA_WITHIN_FRAME from 1.2, CMD_MDP_CTRL2 burst mode from 1.3, CLKOUT
T_CLK_PRE_EXTEND from 1.1, RDBK_DATA_CTRL clear from 1.1, DATABUS_WIDEN for DSC video from 2.5.0, widebus support from 2.5.0.)

DSI 7 nm family PHY configurations:

| PHY | io_start (PHY0 / PHY1) | Generation | VCO range |
|---|---|---|---|
| 7 nm (SC7180, SM8250, SM6350 and others) | 0xae94400 / 0xae96400 | V4_1 | 600 MHz .. 5 GHz |
| SM6375 | 0x5e94400 | V4_1 | 600 MHz .. 5 GHz |
| SM8150 | 0xae94400 / 0xae96400 | V4_0 | 1.0 .. 3.5 GHz |
| SC7280 | 0xae94400 | V4_1 | 600 MHz .. 5 GHz |
| SM8350 (5 nm), SA8775P | 0xae94400 / 0xae96400 | V4_2 | 600 MHz .. 5 GHz |
| SM8450 | 0xae94400 / 0xae96400 | V4_3 | 600 MHz .. 5 GHz |
| SM8550, SM8650, SAR2130P (4 nm) | 0xae95000 / 0xae97000 | V5_2 | 600 MHz .. 5 GHz |
| Milos | 0xae95000 | V5_2 | 600 MHz .. 5 GHz |
| SM8750 (3 nm) | 0xae95000 / 0xae97000 | V7_2 | 600 MHz .. 5 GHz |
| Kaanapali | 0x9ac1000 / 0x9ac4000 | V7_2 | 600 MHz .. 5 GHz |

Other PHYs: 10 nm 0xae94400 / 0xae96400 (MSM8998 0xc994400 / 0xc996400 with the "old timings" quirk), VCO 1.0 .. 3.5 GHz;
14 nm 0x994400 / 0x996400 (MSM8996), 0xc994400 / 0xc996400 (SDM660), 0x1a94400 / 0x1a96400 (MSM8953), 0x5e94400 (QCM2290, SM6125),
0xae94400 (SM6150), VCO 1.3 .. 2.6 GHz; 20 nm 0xfd998500 / 0xfd9a0500; 28 nm-8960 0x4700300 / 0x5800300 (27 MHz reference,
VCO 600 .. 1200 MHz); 28 nm VCO 350 .. 750 MHz.

DisplayPort controllers (io_start of each controller; the first match gives the controller index):

| SoC | Controllers | Wide bus |
|---|---|---|
| SDM845 | 0xae90000 | no |
| SC7180, SM8350 | 0xae90000 | yes |
| SC7280 | 0xae90000 (DP), 0xaea0000 (eDP) | yes |
| SC8180X | 0xae90000, 0xae98000, 0xae9a000 (eDP) | yes |
| SC8280XP | 0xae90000, 0xae98000, 0xae9a000, 0xaea0000 (MDSS0); 0x22090000, 0x22098000, 0x2209a000, 0x220a0000 (MDSS1) | yes |
| X1E80100 | 0xae90000, 0xae98000, 0xae9a000, 0xaea0000 | yes |
| SM8650 | 0xaf54000 | yes |
| SA8775P | 0xaf54000, 0xaf5c000 (MDSS0); 0x22154000, 0x2215c000 (MDSS1) | yes |
| Glymur | 0xaf54000, 0xaf5c000, 0xaf64000, 0xaf6c000 | yes |

## 8. Firmware

The display blocks have no firmware. Everything is programmed by MMIO. The only firmware involvement is:

- The bootloader may leave a splash screen running; see 7.2 step 3.
- The HDMI HDCP 1.x key selection vector lives in QFPROM (`qfprom_physical` region) on the 8x74 family; the device keys are fused
  and never visible. HDCP 1.x authentication is in 12.5.1; HDCP 2.2 runs in a TrustZone application (section 19).
- The interconnect and clock controllers (RPMh/RPM) are managed by other firmware through their own drivers.

## 9. Memory management

### 9.1 Address spaces

All fetch (SSPP), writeback (WB) and DSI command DMA traffic uses device virtual addresses through the SMMU context of the display.
The VBIF translates client requests to AXI; there is no page table in the display hardware itself.

### 9.2 Surface requirements

- SSPP source addresses: plane addresses SRC0..SRC3 and strides (5.6). Linear surfaces: neither Linux nor the downstream driver
  (SRC2 `sde_formats.c`, linear plane-size and address code) imposes an address or pitch alignment. Both require only that the
  pitch is at least `width * bytes per pixel` for each plane (chroma planes: the subsampled width, doubled for the interleaved
  CbCr plane), and both reject linear YUV surfaces whose width or height is not a multiple of the chroma subsampling.
  Whether the fetch hardware has an undocumented address alignment requirement is on the hardware-test list (section 19). UBWC
  surfaces use the layout shared with the GPU: metadata plane followed by
  the pixel plane, macrotile alignment and the highest-bank-bit swizzle of [AdrenoA6xx.md](AdrenoA6xx.md) section 9.4.
- For UBWC, SRC0 is the Y/RGB pixel plane, SRC2 its metadata; SRC1 and SRC3 are the UV pixel and metadata planes (Formats
  companion).
- Framebuffers are at most 0x3fff x 0x3fff pixels.
- Linear layout: interleaved formats need `pitch0 >= width * bytes_per_pixel`; planar and pseudo-planar formats need the width and
  height to be multiples of the chroma subsampling, `pitch0 >= width * b` (b = 2 for 10-bit NV12 (P010-style), else 1),
  `pitch1 >= pitch0 / h_sub` (doubled for pseudo-planar), and planar `pitch2 = pitch1`. Larger pitches from the buffer are used
  as given. Plane addresses come straight from the buffer.
- Tiled and UBWC layout (DPU computes it itself; every plane size is rounded up to 4096 bytes):

  | Format class | Pixel planes | Metadata planes (UBWC only) |
  |---|---|---|
  | RGB | `pitch0 = align(width * bpp, 256)`, `size0 = align(pitch0 * align(height, 16), 4096)` | `pitch2 = align(ceil(width / 16), 64)`, rows `align(ceil(height / 4), 16)` |
  | YUV 8-bit (NV12) | `stride = align(width, 128)`; Y rows `align(height, 32)`, UV rows `align((height + 1) / 2, 32)`; tile 32x8 | Y meta pitch `align(ceil(width / 32), 64)`, rows `align(ceil(height / 8), 16)`; UV meta pitch `align(ceil(((width + 1) / 2) / 16), 64)`, rows `align(ceil(((height + 1) / 2) / 8), 16)` |
  | YUV 10-bit (TP10, tight) | `stride = align(align(width, 192) * 4 / 3, 256)`; rows `align(height, 16)` and `align((height + 1) / 2, 16)`; tile 48x4 | as above with tile width 48 (UV 24) and tile height 4 |
  | YUV 10-bit (P010, loose) | `stride = align(width * 2, 256)`; rows as TP10; tile 32x4 | as above with tile width 32 (UV 16) and tile height 4 |

  Placement in one buffer at address `B`: RGB: metadata at `B` (SRC2), pixels at `B + size2` (SRC0), SRC1 = SRC3 = 0. YUV: Y
  metadata at `B` (SRC2), Y pixels at `B + size2` (SRC0), UV metadata at `B + size0 + size2` (SRC3), UV pixels at
  `B + size0 + size2 + size3` (SRC1). Strides: YSTRIDE0 = `pitch0 | pitch1 << 16`, YSTRIDE1 = `pitch2 | pitch3 << 16`.
- Cursor planes are 512x512 maximum on DPU (`cursor_width/height = 512`).
- MDP5 BWC (bandwidth compression) formats use SRC_OP_MODE BWC_EN with lossless quality.

### 9.3 UBWC static configuration (MDSS + 0x144)

UBWC_STATIC fields: SWIZZLE [2:0], BANK_SPREAD bit 3, HIGHEST_BANK_BIT [6:4] (only [5:4] exist before UBWC 4.0),
MIN_ACC_LEN [9:8], AMSBC bit 10, MACROTILE_MODE bit 12. The register is written while the wrapper is powered (also after every
runtime resume), chosen by MDSS_HW_VERSION:

| MDSS version | Value written |
|---|---|
| < 4.0 (UBWC 1.0 or none) | nothing |
| 4.x | `SWIZZLE = swizzle & 1`, `HBB = hbb - 13`, `MIN_ACC_LEN = 1` only when the UBWC encoder version is exactly 1.0 (64-byte minimum access), else 0 |
| 5.x | as 4.x, plus MACROTILE_MODE when the encoder version is >= 3.1 (8-channel macrotiling) and AMSBC when it is >= 3.0 |
| >= 6.0 | `SWIZZLE = full swizzle` (all three bits), `HBB`, BANK_SPREAD always set, MACROTILE_MODE when encoder >= 3.1, MIN_ACC_LEN as above; then UBWC_CTRL_2 = version tag (encoder >= 7.0 -> 6, >= 6.0 -> 5, >= 5.0 -> 4, >= 4.3 -> 3, >= 4.0 -> 2, >= 3.0 -> 1, else 0) and UBWC_PREDICTION_MODE = 0 below UBWC 4.0, else 1 |

The swizzle value is a 3-bit mask (bit 0 level 1, bit 1 level 2, bit 2 level 3): 0 when the SoC has no UBWC, 7 for UBWC 1.0, and
otherwise 6 with bit 1 cleared when the SoC disables level-2 swizzling and bit 2 cleared when it disables level 3. UBWC encoder
versions are encoded `major << 28 | minor << 16` (1.0 = 0x10000000, 3.1 = 0x30010000, 4.3 = 0x40030000). The register is not
written when MDSS_HW_VERSION is below 4.0 or on MDP5 wrappers. Linux checks the version as `MDSS_HW_VERSION >= major << 28 | minor << 16`.

The SoC values (highest bank bit, swizzle levels, AMSBC, macrotile, bank spread, UBWC versions) are the same table the GPU uses;
see [AdrenoA6xx.md](AdrenoA6xx.md) section 7.5. The MDP5 wrappers are skipped (their registers need the MDP clock, which the
wrapper does not enable).

### 9.4 MDP5 SMP

See 5.16. The pool is per SoC (MMB count and size in the Mdp5Catalog companion).

## 10. Command submission

The display has no command queue. A "submission" is a frame commit:

### 10.1 DPU video mode

1. For each changed plane: program SSPP format, addresses, sizes, scaler, CSC, QoS and OT limits; set the SSPP flush bit.
2. For each mixer: program LM out size, blend stages, border colour; blend-stage selection in CTL LAYER registers (DPU < 12) or LM
   source selection (DPU >= 12); set the LM flush bit (and the CTL bit 17).
3. DSPP/PP/INTF changes: set their flush bits (sub-block flush registers on DPU >= 5).
4. Write the sub-block flush registers (MERGE_3D, DSC, WB, CWB, INTF, CDM, PERIPH, DSPP_n), a store barrier, then CTL_FLUSH with
   the accumulated mask.
5. The hardware latches all flushed registers at the next vsync and raises the INTF vsync interrupt. Completion: wait for the
   vsync interrupt (84 ms timeout) and check that CTL_FLUSH reads 0.

### 10.2 DPU command mode

1-4 as for video, then:
5. Optionally wait until the previous frame's ping-pong done (or INTF/PP read-pointer) interrupt arrived.
6. Write CTL_START = 1. The DPU transfers one frame to the DSI host, which sends it to the panel as DCS memory writes (0x2c/0x3c).
7. Completion: CTL_START interrupt (the hardware accepted the start), then PINGPONG_DONE (DPU < 7) or INTF / PP "frame done" interrupt
   (84 ms timeout each). Autorefresh mode (PP or INTF AUTOREFRESH_CONFIG bit 31 plus a frame count) repeats the transfer without
   software. To disable it before reconfiguring, when AUTOREFRESH_CONFIG bit 31 is set: (a) clear SYNC_CONFIG_VSYNC bit 20
   (disconnect the external TE), (b) write AUTOREFRESH_CONFIG = 0, (c) repeat { wait 2000 µs; read LINE_COUNT[15:0] } while it is
   non-zero and below vdisplay, giving up (error) after more than 84 ms, (d) set SYNC_CONFIG_VSYNC bit 20 again. On DPU >= 5 the
   same steps use the INTF tear registers (0x280 range).

### 10.3 Writeback

Program the WB block (5.13), set WB flush bits, CTL_FLUSH, then CTL_START = 1; wait for the WB done interrupt.

### 10.4 MDP5 and MDP4

MDP5: same flush/start model with the MDP5 CTL (5.16). MDP4: write the pipe and overlay registers, then OVERLAY_FLUSH with the
affected bits; DMA_P/DMA_S/DMA_E register changes take effect at vsync of their interface; completion via the per-interface
vsync/DMA done interrupts.

## 11. Rendering and compute state

Not applicable: the display controller has no rendering or compute engine. Rendering is done by the Adreno GPU, described in the
Adreno documents of this folder (for example [AdrenoA6xx.md](AdrenoA6xx.md) and [AdrenoA7xx.md](AdrenoA7xx.md)); the display side
only scans out the buffers it produces (formats in section 9 and the Formats companion).

## 12. Display

### 12.1 DPU path configuration (CTL)

For each display (CRTC plus encoder) the resource manager picks blocks (12.8) and the CTL is configured as follows.

CTL_TOP:

- DPU >= 5 ("CTL v1"): `0xf << 28` (default group id) on DPU >= 7, plus bit 17 for command mode. The connections are given by the
  active registers, each read-modify-written to add this display's blocks: INTF_ACTIVE bit `intf`, WB_ACTIVE bit `wb`, CWB_ACTIVE
  the CWB mask, DSC_ACTIVE the DSC mask, MERGE_3D_ACTIVE bit `merge_3d`, CDM_ACTIVE, and INTF_MASTER bit of the master INTF in a
  bonded pair. The PINGPONG feeding each INTF is set in the INTF MUX register, and for DPU >= 5 the DSC feeding is set in DSC_CTL.
- DPU < 5: `intf << 4` in [7:4]; 3D mux: bit 19 plus `(mode - 1) << 20`; writeback: `(wb & 3) + 2` in [3:0]; command mode bit 17 and
  stream select `(stream & 3) << 15`.

Disabling (CTL v1): clear this display's bits from the active registers (and INTF_MASTER if it was this INTF), flush and START (for
command mode), clear the pending mask.

Blend stages: section 5.4.2 (DPU < 12) or LM FG/BG source select (DPU >= 12, where CTL PIPE_ACTIVE and LAYER_ACTIVE must also hold
the fetch pipes and mixers in use). On DPU >= 7 FETCH_PIPE_ACTIVE must list every pipe that fetches.

### 12.2 Split display (two INTFs, one panel)

TOP registers: SSPP_SPARE (0x28) = 1 enables a single flush for both halves; SPLIT_DISPLAY_LOWER_PIPE_CTRL (0x3f0) and
SPLIT_DISPLAY_UPPER_PIPE_CTRL (0x2f8) hold: command split bit 1, smart-panel free run bit 2, INTF1 software trigger mux bit 4,
INTF2 software trigger mux bit 8; SPLIT_DISPLAY_EN (0x2f4) bit 0.

| Mode | Master INTF | LOWER | UPPER |
|---|---|---|---|
| Command | INTF2 | bit 1 + bit 4 | same as LOWER |
| Command | INTF1 | bit 1 + bit 8 | same as LOWER |
| Video | INTF2 | bit 4 | bit 8 |
| Video | INTF1 | bit 8 | bit 4 |

### 12.3 Blending

For each non-base stage the plane alpha `a` (16-bit DRM value, 0xffff = opaque) and the pixel blend mode choose BLENDn_OP and the
two constant alphas (FG/BG alpha select codes from 5.5: FG_CONST 0, FG_PIXEL 2 in [1:0]; BG field [9:8] uses the same codes, so
"BG from FG pixel" is 2 << 8; INV/MOD/INV_MOD bits are 2/3/4 for FG and 10/11/12 for BG):

| Case | BLENDn_OP | fg const | bg const |
|---|---|---|---|
| blend mode "none", or format without alpha | FG from FG_CONST, BG from BG_CONST | a | 0xffff - a |
| premultiplied, a opaque | FG_CONST, BG from FG pixel, BG_INV | a | 0 |
| premultiplied, a not opaque | FG_CONST, BG from FG pixel, BG_MOD, BG_INV_MOD | a | a |
| coverage, a opaque | FG from FG pixel, BG from FG pixel, BG_INV | a | 0 |
| coverage, a not opaque | FG from FG pixel, BG from FG pixel, FG_MOD, FG_INV_MOD, BG_MOD, BG_INV_MOD | a | a |

CONST_ALPHA (DPU >= 4) = `(bg >> 8) | (fg >> 8) << 16`; DPU >= 12 uses 10-bit constants (`>> 6`) at the moved offsets. LM_OP_MODE
keeps bits 31 and 30 and sets bit `stage` for every stage whose plane is blended with alpha output (Linux sets it for every staged
plane, and clears the whole field when a background-alpha plane without alpha is staged); on DPU >= 12 the same per-stage bit is
bit 30 of that stage's BLENDn_OP. The base stage (stage 0) is not blended; with no base plane the border colour shows.

LM_OUT_SIZE is the mixer width (half the mode width per mixer when two mixers drive one output) and height. For a right mixer of a
source split, set LM_OP_MODE bit 31.

### 12.4 DSI host

Clock computation:

```
pclk = mode clock (Hz)
with DSC: new_hdisplay = ceil(hdisplay * bpp_compressed / (bpc * 3)) per controller; pclk *= new_htotal / htotal
bonded DSI: pclk /= 2
D-PHY: byteclk = pclk * bpp / (8 * lanes);   C-PHY: byteclk = pclk * bpp / (16 * lanes)
bitclk = byteclk * 8 (D-PHY) or * 7 (C-PHY)
escape clock: 19.2 MHz on 6G hosts (the core clock); v2: search 20 MHz down to 5 MHz
```

Timing (6G offsets: add 4 except the version register; units are pixel clocks; `h/v` values from the mode, halved horizontally for
bonded DSI):

```
ha_start = htotal - hsync_start;  ha_end = ha_start + hdisplay
va_start = vtotal - vsync_start;  va_end = va_start + vdisplay
hs_end = hsync_end - hsync_start;  vs_end = vsync_end - vsync_start
video mode:
    ACTIVE_H = ha_end << 16 | ha_start;  ACTIVE_V = va_end << 16 | va_start
    TOTAL = (vtotal - 1) << 16 | (htotal - 1)
    ACTIVE_HSYNC = hs_end << 16 | 0;  ACTIVE_VSYNC_HPOS = 0;  ACTIVE_VSYNC_VPOS = vs_end << 16 | 0
command mode:
    CMD_MDP_STREAM0_CTRL = word_count << 16 | virtual_channel << 8 | 0x39 (DCS long write)
        word_count = hdisplay * bpp / 8 + 1  (DSC: slice_chunk_size * slices_per_packet + 1)
    CMD_MDP_STREAM0_TOTAL = vdisplay << 16 | hdisplay
DSC hdisplay for the timing registers: ceil(bytes_per_line * 8 / bits_per_pclk) with bits_per_pclk = 24,
    48 (command mode with widebus) or bpc * 3 (video mode with widebus)
```

DSC compression control (VIDEO_COMPRESSION_MODE_CTRL / COMMAND_COMPRESSION_MODE_CTRL, fields in the DsiRegisters companion):
datatype (0x39 for command mode, "compressed pixel stream" 0x0b for video), packets per line `>> 1` encoding, end-of-line byte count
`total_bytes_per_line mod 3`, enable; video mode adds WC = `slice_chunk_size * slices_per_packet`; command mode puts the slice
width in bytes (`slice_chunk_size`) into CTRL2. Linux supports DSC with 8, 10 and 12 bits per component, integer bits per pixel only,
`line_buf_depth = bpc + 1` and the DSC 1.1 pre-SCR rate-control tables.

Host enable (6G):

1. VID_CFG0 (video): PULSE_MODE_HSA_HE when the panel wants HSYNC end packets, HSA/HBP/HFP power-stop flags as the panel requests, BLLP
   and EOF-BLLP power stop always, traffic mode (0 non-burst sync pulse, 1 non-burst sync event, 2 burst), destination format (RGB565 0,
   packed RGB666 1, loosely packed RGB666 2, RGB888 3, RGB101010 4; command mode uses its own codes RGB565 6, RGB666 7, RGB888 8,
   RGB101010 9 per the DsiRegisters companion), virtual channel,
   DATABUS_WIDEN when DSC is on and the host >= 2.5.0. VID_CFG1 holds the colour order: R_SEL bit 0, G_SEL bit 4, B_SEL bit 8
   (each reverses the bit order of that component), RGB_SWAP [14:12] (0 RGB, 1 RBG, 2 BGR, 3 BRG, 4 GRB, 5 GBR). Linux computes the
   swap code from the panel's colour order (always RGB, code 0) and writes 0, which is the same value; the downstream driver
   (SRC2 `dsi_ctrl_hw_cmn.c`) writes `swap << 12` plus the bit-reverse flags taken from the device-tree colour order, default RGB.
   So for RGB panels 0 is correct; a panel wired in another order needs the swap code here. For command mode CMD_CFG0 has the
   bit-reverse flags at bits 4/8/12 and RGB_SWAP at [18:16] (Linux register XML; Linux writes code 0 there); the downstream
   command-engine setup writes only the bit-reverse flags, the format and INTERLEAVE_MAX [23:20], never a swap code. Downstream additionally writes TIMING_DB_MODE
   (6G + 0x1e8) = 0 and sets MDP_CTRL2 (0x1b8) bit 16 when it does not use MDP idle control.
   VIDEO_MODE_CTRL bit map (downstream, same register): last-line interleave bit 31, pulse mode HSA/HE bit 28, HFP LP11 bit 24, HBP
   LP11 bit 20, HSA LP11 bit 16, EOF BLLP power stop bit 15, BLLP power stop bit 12, traffic mode [9:8], destination format [6:4],
   virtual channel [1:0].
2. Command mode: CMD_CFG0 = RGB swap | destination format; CMD_CFG1 = WR_MEM_START 0x2c | WR_MEM_CONTINUE 0x3c << 8 | INSERT_DCS
   command; MDP_CTRL2 = BURST_MODE (host >= 1.3) | DATABUS_WIDEN when widebus.
3. CMD_DMA_CTRL = FROM_FRAME_BUFFER | LOW_POWER (DCS commands in LP mode by default).
4. TRIG_CTRL = TE (use the panel tear signal) | MDP trigger "none" | DMA trigger "software" | stream 0; BLOCK_DMA_WITHIN_FRAME for
   hosts >= 1.2.
5. CLKOUT_TIMING_CTRL = `clk_post << 8 | clk_pre` from the PHY timings; hosts > 1.0 with `clk_pre_inc_by_2` also set
   T_CLK_PRE_EXTEND_INC_BY_2_BYTECLK in the extended timing register.
6. EOT_PACKET_CTRL: append EOT unless the panel forbids it.
7. ERR_INT_MASK0 = 0x13ff3fe0; enable the error interrupt in INTR_CTRL.
8. CLK_CTRL: enable all clocks (AHBS_HCLK_ON, AHBM_SCLK_ON, PCLK_ON, DSICLK_ON, BYTECLK_ON, ESCCLK_ON, FORCE_ON_DYN_AHBM_HCLK).
9. CTRL = CLK_EN | lane enables (bit per data lane) | ENABLE; LANE_SWAP_CTRL = the DT lane order; for continuous-clock panels set
   LANE_CTRL.CLKLN_HS_FORCE_REQUEST (and on PHYs that support it clear HS_REQ_SEL_PHY).
10. C-PHY: CPHY_MODE_CTRL = 1.
11. At enable: CTRL |= VID_MODE_EN (video) or CMD_MODE_EN (command; also enable the CMD_MDP_DONE interrupt).

Power-off: CTRL = 0, disable the link clocks, PHY disable, supplies off.

### 12.5 HDMI

Mode programming (offsets in the HdmiEdp companion):

```
TOTAL = (vtotal - 1) << 16 | (htotal - 1)
ACTIVE_H: start = htotal - hsync_start;  end = start + hdisplay   -> end << 16 | start
ACTIVE_V: start = vtotal - vsync_start - 1;  end = start + vdisplay
interlaced: VSYNC_TOTAL_F2 = vtotal (field 2 total), ACTIVE_V_F2 = start + 1 / end + 1
FRAME_CTRL: HSYNC_LOW / VSYNC_LOW for negative syncs, INTERLACED_EN for interlaced modes
```

Power on: HDMI_CTRL = ENABLE | HDMI (HDMI mode; DVI sinks: ENABLE only). For a DVI sink Linux (`hdmi.c`, `msm_hdmi_set_mode`)
first writes ENABLE | HDMI and then, in the next write, ENABLE alone; it does this on every HDMI TX revision it supports (8x60,
8960, 8x74, 8996, 8998 configurations), not only on some, so the sequence is part of DVI enable everywhere. Power off: leave only
the HDMI bit and wait 20 ms before cutting the PHY.

#### 12.5.1 HDCP 1.x (HDMI TX)

Linux `hdmi_hdcp.c` implements HDCP 1.x authentication on the "8974"-configuration HDMI TX; registers are in the HdmiEdp companion
(HDCP_CTRL, HDCP_INT_CTRL 0x118, HDCP_LINK0_STATUS 0x11c, HDCP_RCVPORT_DATA0..12, HDCP_SHA_CTRL/STATUS/DATA 0x23c..0x244,
HDCP_DDC_CTRL_0/1, HDCP_DDC_STATUS, HDCP_ENTROPY_CTRL0/1, HDCP_SW_LOWER/UPPER_AKSV, HDCP_DEBUG_CTRL, HDCP_RESET). It is enabled
only when the device tree gives the `qfprom_physical` region, which holds the transmitter's public key selection vector (AKSV);
the device private keys are fused and never visible to software. On SoCs whose secure world offers the HDCP service, register
writes marked (TZ) below go through a secure-monitor call that takes a list of `{physical address, value}` pairs instead of a
plain write. The receiver's I2C address on DDC is 0x74 (8-bit form; 0x3a as a 7-bit address). DDC reads retry 5 times, writes 10
times, and a write carries at most 31 data bytes.

1. Prepare. Read AKSV from QFPROM offsets 0x60d8 (low 32 bits) and 0x60dc (high 8 bits); it must contain exactly 20 one-bits,
   otherwise HDCP is unavailable. Clear HDMI_CTRL.ENCRYPTED; switch the DDC to software control (clear
   DDC_ARBITRATION.HW_ARBITRATION); write SW_LOWER_AKSV / SW_UPPER_AKSV; write ENTROPY_CTRL0 = 0xb1ffb0ff and ENTROPY_CTRL1 =
   0xf00dface (fixed seed values of the driver); clear HDCP_DEBUG_CTRL.RNG_CIPHER; HDCP_CTRL = ENABLE. Then clear stale DDC
   failures: if HDCP_DDC_STATUS.FAILED, write HDCP_DDC_CTRL_0 = DISABLE, set HDCP_DDC_CTRL_1.FAILED_ACK, write HDCP_DDC_CTRL_0 = 0;
   if HDCP_DDC_STATUS.NACK0, pulse DDC_CTRL.SW_STATUS_RESET (20 ms) and DDC_CTRL.SOFT_RESET (20 ms).
2. Wait for keys: poll HDCP_LINK0_STATUS.KEY_STATE (bits [30:28]) until 3 (VALID; other codes 0 no keys, 1 not checked, 2
   checking, 4 AKSV invalid, 5 checksum mismatch, 6 production AKSV), then until AN_0_READY (bit 8) and AN_1_READY (bit 9);
   each poll up to 100 times at 20 ms.
3. Read the receiver's Bcaps (DDC offset 0x40, 1 byte); bit 6 set means the receiver is a repeater. Write Bcaps to
   RCVPORT_DATA12 (TZ).
4. Write 0 to RCVPORT_DATA4. Read An from RCVPORT_DATA5/6 and the transmitter AKSV from RCVPORT_DATA3/4; send An (8 bytes) to DDC
   offset 0x18, then AKSV (5 bytes, least significant first) to offset 0x10.
5. Read Bksv (offset 0x00, 5 bytes); it must contain 20 one-bits. Write its low 32 bits to RCVPORT_DATA0 and the fifth byte to
   RCVPORT_DATA1 (TZ).
6. Write HDCP_INT_CTRL = AUTH_SUCCESS_ACK | AUTH_SUCCESS_MASK | AUTH_FAIL_ACK | AUTH_FAIL_MASK | AUTH_FAIL_INFO_ACK.
7. Wait at least 125 ms, read R0' (offset 0x08, 2 bytes) and write `byte1 << 8 | byte0` to RCVPORT_DATA2_0.
8. Wait for the AUTH_SUCCESS or AUTH_FAIL interrupt (up to 10 s), then require HDCP_LINK0_STATUS.RI_MATCHES (bit 12). Write
   HDCP_CTRL = ENABLE | ENCRYPTION_ENABLE.
9. Receiver (not a repeater): done. Repeater: poll Bcaps bit 5 (KSV FIFO ready) up to 100 times at 20 ms; read Bstatus (offset
   0x41, 2 bytes): device count [6:0], MAX_DEVS_EXCEEDED bit 7, depth [10:8], MAX_CASCADE_EXCEEDED bit 11; fail on count 0 or
   either exceeded bit. Write `Bcaps | Bstatus << 8` to RCVPORT_DATA12 (TZ).
10. Read the KSV list (offset 0x43, 5 bytes per device; retried up to 100 times at 25 ms) and V' (offsets 0x20, 0x24, 0x28, 0x2c,
    0x30, four bytes each) into RCVPORT_DATA7..11 (TZ). Reset the SHA engine: SHA_CTRL = 1, then 0 (TZ).
11. Feed the KSV list to SHA_DATA one byte per write as `byte << 16`, setting bit 0 (DONE) on the last byte, in blocks of at most
    64 bytes; before each next block wait for SHA_STATUS.BLOCK_DONE (bit 0), and after the last for COMP_DONE (bit 4) (poll 20 ms,
    100 tries).
12. Poll HDCP_LINK0_STATUS.V_MATCHES (bit 20), 100 tries at 20 ms.
13. Success: restore DDC_ARBITRATION.HW_ARBITRATION (the hardware then runs the periodic Ri link checks) and set
    HDMI_CTRL.ENCRYPTED.

Interrupt handling: HDCP_INT_CTRL status bits are AUTH_SUCCESS_INT bit 0 and AUTH_FAIL_INT bit 4; acknowledge by writing the
status bits shifted left by one (plus AUTH_FAIL_INFO_ACK on failure). An AUTH_FAIL while authenticated starts re-authentication:
clear HPD_CTRL.ENABLE, HDCP_INT_CTRL = 0, HDCP_RESET = LINK0_DEAUTHENTICATE, wait until the DDC hardware engine is idle
(HDCP_DDC_STATUS XFER_DONE set and XFER_REQ clear and DDC_HW_STATUS DONE, polled at 20 ms up to 100 times), HDCP_CTRL = 0, set
HPD_CTRL.ENABLE again, and restart from step 1; Linux gives up after 30 re-authentications. Any failure during authentication
clears HDMI_CTRL.ENCRYPTED and takes the same path. HDCP off: clear HPD_CTRL.ENABLE, HDCP_INT_CTRL = 0, HDCP_RESET =
LINK0_DEAUTHENTICATE, HDCP_CTRL = 0, clear HDMI_CTRL.ENCRYPTED, set HPD_CTRL.ENABLE.

HDCP 2.2 is not driven by these registers: the downstream driver (SRC1 and SRC2 `sde_hdcp_2x.c`) hands the whole protocol to
a TrustZone application and only moves messages over DDC/AUX, so no register-level description exists (section 19).

AVI infoframe: pack the standard AVI infoframe; bytes from offset 3 (the checksum and data bytes) go into AVI_INFO(0..3) four bytes per
word, with the infoframe version in bits [31:24] of AVI_INFO(3); INFOFRAME_CTRL0 gets AVI_SEND | AVI_CONT; INFOFRAME_CTRL1 sets
the AVI line number to 1 (the other packets: audio infoframe SEND|CONT|SOURCE, line in CTRL1, GC packet every frame).

### 12.6 MDP4 LVDS (LCDC through the internal LVDS PHY)

1. LVDS PHY reset: LVDS_PHY_RESET = 0x33, then release.
2. PLL (72 MHz pixel clock entry, the only one in the table): PLL_CTRL_1 = 0x8f, _2 = 0x30, _3 = 0xc6, _5 = 0x10, _6 = 0x07,
   _7 = 0x62, _8 = 0x41, _9 = 0x0d; PLL_CTRL_0 = 1; poll the PLL_LOCKED bit. The PLL's parent is `pxo` (27 MHz).
3. Channel muxing (LCDC_LVDS_MUX_CTL_n_3_TO_0 and _6_TO_4, one byte per serial bit position):

   | bpp | Channel | 3_TO_0 (bytes 0..3) | 6_TO_4 (bytes 0..2) |
   |---|---|---|---|
   | 24 | 0 | 08 05 04 03 | 02 01 00 |
   | 24 | 1 | 11 10 0d 0c | 0b 0a 09 |
   | 24 | 2 | 1a 19 18 15 | 14 13 12 |
   | 24 | 3 | 1b 17 16 0f | 0e 07 06 |
   | 18 | 0 | 0a 07 06 05 | 04 03 02 |
   | 18 | 1 | 13 12 0f 0e | 0d 0c 0b |
   | 18 | 2 | 1a 19 18 17 | 16 15 14 |

   (Each listed byte goes into the field for that serial bit, lowest byte first; 18 bpp uses three channels.)
4. LVDS_PHY_CFG0 channel enables; LCDC_LVDS_INTF_CTL: channel enables, clock lane enables and ENABLE; LVDS_PHY_CFG2 = 0x30; wait
   1 µs; set the serialisation enable bit in CFG0.

### 12.7 DisplayPort

#### 12.7.1 Controller blocks and bring-up

1. Enable `core_iface`, `core_aux`; reset the controller (AHB SW_RESET = 1, 1 ms, 0) and read HW_VERSION.
2. HPD (DP, not eDP): HPD_REFTIMER |= ENABLE (bit 16); HPD_CTRL = HPD_EN; HPD_INT_MASK = PLUG (1) | IRQ_HPD (2) | REPLUG (4) |
   UNPLUG (8). HPD_INT_STATUS bits [31:29] give the state (0x40000000 = connected); acknowledge with HPD_INT_ACK (same bit
   positions as the mask).
3. Controller interrupts: INTR_STATUS / INTR_STATUS2 / INTR_STATUS4 at AHB 0x20 / 0x24 / 0x2c. Each source occupies three bits:
   status at `b`, acknowledge at `b << 1`, mask (enable) at `b << 2`. INTR_STATUS sources: HPD 0, AUX_DONE 3, WRONG_ADDR 6,
   TIMEOUT 9, NACK_DEFER 12, WRONG_DATA_CNT 15, I2C_NACK 18, I2C_DEFER 21, PLL_UNLOCKED 24, AUX_ERROR 27. INTR_STATUS2: READY_FOR_VIDEO
   0, IDLE_PATTERN_SENT 3, FRAME_END 6, CRC_UPDATED 9. Enabling writes the mask bits of the wanted sources (Linux enables every
   source listed except HPD); acknowledging writes the status bits shifted left by one together with the mask bits that must stay
   set. Disabling writes 0. INTR_STATUS4 (0x2c, PSR) does not follow the triplet layout: status bits PSR_UPDATE 0, PSR_CAPTURE 2,
   PSR_EXIT 4, PSR_UPDATE_ERROR 6, PSR_WAKE_ERROR 8, acknowledged by writing them shifted left by one; their enables are in a
   separate INTR_MASK4 (0x30) at bits 0..4 in the same order.
4. AUX: 13.4.

#### 12.7.2 Link setup (per connection)

1. Read the sink DPCD (receiver capabilities 0x0000..0x000e, extended caps, LTTPR caps 0xf0000..), the EDID (13.4) and choose a mode.
2. Link rate and lanes: the maximum supported by both sides and the PHY (RBR 1.62, HBR 2.7, HBR2 5.4, HBR3 8.1 Gb/s per lane; 1,
   2 or 4 lanes), reduced to the minimum that carries the mode when the platform policy says so (Linux uses the maximum).
3. Bring up the main link (12.7.4), then train (12.7.3).

#### 12.7.3 Link training

DPCD writes before training (through AUX): LANE_COUNT_SET (0x101) = lanes | ENHANCED_FRAME_EN when supported; LINK_BW_SET (0x100)
= rate code, or LINK_RATE_SET (0x115) = index into the sink's SUPPORTED_LINK_RATES table for eDP 1.4 panels; DOWNSPREAD_CTRL
(0x107) = SPREAD_AMP_0_5 when the sink supports down-spread; MAIN_LINK_CHANNEL_CODING_SET (0x108) = ANSI 8b/10b; for eDP with ASSR
support EDP_CONFIGURATION_SET (0x10a) = ASSR enable.

With LTTPRs (repeaters) in non-transparent mode, each repeater is trained in turn and then the DPRX. Linux walks the repeaters from the
highest index down to index 1 (PHY_REPEATER n uses the DPCD range starting at 0xf0010 + 0x50 * (n - 1)), running CR and EQ on
each and setting that repeater's TRAINING_PATTERN_SET back to 0 after it, then trains the sink; the first failure stops the
sequence. The DisplayPort specification text is not public, but two independent Linux drivers implement the same order: i915
(`drivers/gpu/drm/i915/display/intel_dp_link_training.c`, `intel_dp_link_train_all_phys`: repeaters from index `count - 1` down to
0 in its zero-based numbering, each followed by disabling that repeater's training pattern, then the DPRX) and nouveau
(`drivers/gpu/drm/nouveau/nvkm/engine/disp/dp.c`, training loop from the highest repeater down to the sink). i915 also treats the
highest-numbered repeater as the one adjacent to the source (its voltage and pre-emphasis limits are the source's). So the
sequence is: the repeater nearest the source first, then outward, the sink last.

The downstream driver takes a different route (SRC2 `dp_display.c` and `dp_panel.c`): when the LTTPR capability block reports at
least one repeater it writes PHY_REPEATER_MODE (DPCD 0xf0003) = 0x55 (transparent) and trains only the sink, giving as the reason
that some cables with repeaters misbehave unless the mode is set explicitly. Mainline Linux (`dp_display.c` through the DRM helper
`drm_dp_lttpr_init`) writes transparent and then non-transparent mode and trains each repeater as above. Both are allowed by the
capability registers; neither source measures which works better, so the choice is on the hardware-test list (section 19). A
driver can follow mainline and fall back to transparent mode when per-repeater training fails.

Wait times between programming the levels and reading the lane status (8b/10b):

| Target | Clock recovery | Channel equalisation |
|---|---|---|
| Sink, DPCD revision >= 1.4 | 100 µs | `TRAINING_AUX_RD_INTERVAL` (0x00e) & 0x7f: 0 -> 400 µs, v -> v * 4 ms |
| Sink, DPCD revision < 1.4 | same field: 0 -> 100 µs, v -> v * 4 ms | as above |
| Repeater n | 100 µs | `TRAINING_AUX_RD_INTERVAL_PHY_REPEATER` (0xf0020 + 0x50 * (n - 1)) & 0x7f: 0 -> 400 µs, v -> v * 4 ms; 400 µs if the read fails |

(Values above 4 are out of the specification range and are used as read.)

Clock recovery (TPS1):

1. STATE_CTRL = 0.
2. Source first: STATE_CTRL = LINK_TRAINING_PATTERN1 (bit 0); poll MAINLINK_READY bit `3 + 0` (`1 << (pattern - 1)` shifted by 3)
   every 1 ms for up to 10 ms; time-out fails the training.
3. Then the sink: TRAINING_PATTERN_SET (0x102, or the repeater's copy) = TPS1 | SCRAMBLING_DISABLE.
4. Program the PHY with voltage swing 0 and pre-emphasis 0 and write TRAINING_LANEx_SET (0x103..0x106) with the same levels.
5. Loop up to 4 times without a change of voltage swing (the counter restarts when the requested swing changes): wait the CR delay
   from TRAINING_AUX_RD_INTERVAL; read LANE0_1_STATUS..; if every active lane has CR_DONE, CR passed. If the current swing is at
   the maximum (level 3), fail. Otherwise read ADJUST_REQUEST_LANE0_1/2_3, take the maximum swing and pre-emphasis over the lanes,
   clamp swing to 3 and pre-emphasis to `3 - swing`, program the PHY and write TRAINING_LANEx_SET with MAX_SWING_REACHED and
   MAX_PRE-EMPHASIS_REACHED flags where the level is at its limit.

Channel equalisation (TPS2/3/4):

1. Pattern: TPS4 if both sides support it, else TPS3 if supported, else TPS2. Source STATE_CTRL bit 3 (TPS4), 2 (TPS3) or 1 (TPS2);
   poll MAINLINK_READY bit `3 + 3/2/1`.
2. Sink TRAINING_PATTERN_SET = pattern, with SCRAMBLING_DISABLE for TPS2 and TPS3 (TPS4 is scrambled).
3. Loop up to 6 times (5 adjustments plus the first check): wait the EQ delay; read the lane status; if every active lane has
   CR_DONE, CHANNEL_EQ_DONE and SYMBOL_LOCKED and INTERLANE_ALIGN_DONE is set, pass; otherwise apply the adjust request as above
   (there is no early exit on lost CR inside the loop; after 6 failures the step fails as an EQ failure, and the fallback below
   checks CR).
4. End: sink TRAINING_PATTERN_SET = 0, wait the EQ delay.

Fallback (up to 4 complete attempts, the main link re-initialised between attempts):

- CR failed in TPS1: lower the rate (8.1 -> 5.4 -> 2.7 -> 1.62 Gb/s, or the previous LINK_RATE_SET entry); at RBR, if at least half
  the lanes reached CR_DONE, halve the lane count; otherwise give up. Every lane-count reduction also restores the link rate to
  the sink's maximum and resets swing and pre-emphasis to 0. Training also stops when the sink is no longer connected.
- EQ failed: re-read the link status; if CR is no longer OK on all lanes, lower the rate as above, else halve the lane count
  (failure when already at the minimum); then set the sink TRAINING_PATTERN_SET = 0 before re-initialising.
- Re-initialisation: disable the main link, reconfigure the PHY, disable the link clocks, power the PHY off, wait 20 ms, power it on
  and enable the clocks again.

After success: STATE_CTRL = 0, set the sink to normal (pattern 0) and send video (12.7.5). Link maintenance after an IRQ_HPD with a
link-status change: PUSH_IDLE (STATE_CTRL bit 8, then wait the IDLE_PATTERN_SENT interrupt for 30 ms), reset levels to 0, retrain,
send video again.

#### 12.7.4 Main link and clocks

1. PHY: configure lanes, link rate (in units of 10 kHz: `rate_kHz / 100`) and spread spectrum (on when the sink supports
   down-spread), then power it on. The PHY is the QMP USB/DP combo PHY or the eDP PHY; programming in 15.8, tables in the DpPhy
   companion.
2. Link clock: set `ctrl_link` to `link_rate_kHz * 1000` (through the OPP table for voltage), enable `ctrl_link` and
   `ctrl_link_iface`.
3. Controller PHY reset: AHB PHY_CTRL = SW_RESET | SW_RESET_PLL, wait 1 ms, PHY_CTRL = 0.
4. Main link enable (read-modify-write of MAINLINK_CTRL): clear RESET (bit 1) and ENABLE (bit 0); set RESET; clear RESET; set
   ENABLE | FB_BOUNDARY_SEL (bit 25). The flush mode field [24:23] is 3 ("SDE periph update", flushed through the DPU CTL PERIPH bit)
   on controllers >= 1.2, else 1 ("update SDP", flushed by MMSS_DP_SDP_CFG3.UPDATE_SDP).
5. LOGICAL2PHYSICAL_LANE_MAPPING = `map[0] | map[1] << 2 | map[2] << 4 | map[3] << 6` (from the DT `data-lanes` order).
6. CONFIGURATION_CTRL (link part): LSCLK_DIV = 2 (`2 << 13`, link-symbol clock = link clock / 4), ASSR bit 10 when the sink supports
   alternate scrambler reset, NUM_OF_LANES `(lanes - 1) << 4`, ENHANCED_FRAMING bit 6 when supported, P_INTERLACED bit 2 (progressive),
   STATIC_DYNAMIC_CN bit 1, SYNC_ASYNC_CLK bit 0.

#### 12.7.5 Stream on

1. Set `stream_pixel` to the pixel clock (halved for wide bus or 4:2:0 output).
2. Lane mapping, peripheral flush (CTL PERIPH flush for >= 1.2 or MAINLINK_CTRL flush), CONFIGURATION_CTRL (stream part: RGB_YUV
   [12:11] = 1 for 4:2:0, BPC [9:8] = 0 for 6, 1 for 8, 2 for 10 bits, SEND_VSC bit 7 when PSR is used).
3. MISC1_MISC0 (stream block): SYNCHRONOUS_CLK bit 0, colorimetry `<< 1` (0 legacy RGB, 4 CEA RGB), test bit depth (same code as BPC)
   `<< 5`.
4. Timing (stream block, values from the mode; widebus halves horizontal values except the polarity bits):

   ```
   TOTAL_HOR_VER = vtotal << 16 | htotal
   START_HOR_VER_FROM_SYNC = (vtotal - vsync_start) << 16 | (htotal - hsync_start)
   HSYNC_VSYNC_WIDTH_POLARITY = vsw << 16 | vsync_low << 31 | hsw | hsync_low << 15
   ACTIVE_HOR_VER = vdisplay << 16 | hdisplay
   INTF_CONFIG (pixel block) DATABUS_WIDEN when wide bus
   ```

5. MVID/NVID (Algorithms companion section 5) and the TU parameters DP_TU, VALID_BOUNDARY, VALID_BOUNDARY_2 (section 4).
6. STATE_CTRL = SEND_VIDEO (bit 7); wait for the READY_FOR_VIDEO interrupt (500 ms); confirm MAINLINK_READY.
7. Enable the DPU INTF timing engine (DP INTF adjustments in 5.9) and flush.

Stream off: PUSH_IDLE, disable the DPU INTF, MAINLINK_CTRL = 0, clocks off, PHY off.

#### 12.7.6 Multi-stream (MST)

Mainline Linux maps the extra stream blocks (stream 1 in the main link block at 0x400.., streams 2 and 3 in separate `mst2link` /
`mst3link` regions, DpRegisters companion) and routes per-stream register writes to them, but does not yet program MST itself.
The hardware procedure below is from the downstream driver (SRC2 `dp_catalog.c`, `dp_ctrl.c`); downstream drives streams 0 and 1.

1. MST mode: MAINLINK_CTRL |= 0x04000100 (bit 8 MST enable, bit 26 also set); clear the same bits to leave MST.
2. Time-slot allocation per stream: the link has 63 slots, numbered 1..63. For stream 0 write DP0_TIMESLOT_1_32 (0x404) with bit
   `s - 1` for slots `s` = 1..32 and DP0_TIMESLOT_33_63 (0x408) with bit `s - 33` for slots 33..63; stream 1 uses 0x40c / 0x410
   (streams 2 and 3: TIMESLOT registers at 0x38 / 0x3c of their block). A stream owns `start .. start + count - 1`. All streams'
   registers are rewritten whenever any allocation changes. (Downstream's de-allocation helper uses 33 instead of 32 as the
   register split, an inconsistency in that code; allocation uses 32.)
3. Rate governor per stream: DP0_RG (0x4f8) / DP1_RG (0x4fc) = `x_int << 16 | y_frac_enum`, computed in fixed point:
   - `min_slots = pclk * bpp * 64 / (lclk * lanes * 8)` with the pixel clock `pclk` and the link symbol rate `lclk` both in kHz
     (`lclk` = 162000, 270000, 540000 or 810000), and `bpp` the compressed bits per pixel when DSC is on;
   - `max_slots = pbn * 54 * 1000 / (lclk * lanes)` with `pbn` the stream's PBN before DSC/FEC overhead;
   - `target = (min_slots + max_slots) / 2`, multiplied by the DSC overhead factor and the FEC overhead factor when they apply;
   - `ts_int = floor(target)`; `ts_frac = (target - ts_int) * 256 * lanes` (truncated) when target is not an integer, else
     `256 * lanes`; `strm_sym = (ts_int + ts_frac / (256 * lanes)) * lanes`;
   - `x_int = floor(strm_sym)`; `y_frac_enum = ceil((strm_sym - x_int) * 256)`.
4. Allocation change trigger (ACT): write DP_MST_ACT (0x500) = 1, wait one frame (20 ms), read it back: 0 means the ACT sequence
   was sent. Before a stream is turned off, rewrite the slot registers without it and send ACT again.
5. The sink side (payload table, ALLOCATE_PAYLOAD sideband messages, DPCD 0x1c0..0x1c2 payload table update) follows the generic
   DisplayPort MST topology manager; downstream uses the Linux DRM MST helpers for it.

#### 12.7.7 DSC over DisplayPort

Mainline Linux's DP code has a DSC branch in the TU calculation but never enables DSC on DP. Downstream (SRC2 `dp_panel.c`,
`dp_catalog.c`, `dp_ctrl.c`) programs it as follows; the DSC encoder blocks themselves are the DPU DSC blocks of 5.12.

1. FEC first: MAINLINK_CTRL |= bit 12 (FEC enable) | bit 22 (FEC sequence mode) | bits 23, 24 (SDE flush) | bit 25 (frame
   boundary select); to disable clear bits 12, 23, 24. The sink's FEC_CONFIGURATION (DPCD 0x120) is set through AUX; then
   DSC_ENABLE (DPCD 0x160) = 1 when the stream is compressed (with MST, written once when any stream uses DSC).
2. Picture parameter set: build the 88-byte DSC 1.1 parameter set; pack it into 22 little-endian words (`pps[4i] |
   pps[4i+1] << 8 | ...`), compute a parity byte for each word with the SDP header parity function (the same function used for
   SDP header bytes), and pack the parity bytes four per word (`22 / 4 + 1` = 6 words).
3. Per stream (stream 1 registers at + 0x3e0 from stream 0's): PPS_HB_0_3 (0x184) = 0x007f1000 (SDP header), PPS_PB_0_3
   (0x188) = 0x00a22300 (header parity), PPS_PB_4_7 (0x18c) onwards = the 6 parity words, PPS_PPS_0_3 .. PPS_PPS_84_87
   (0x1a8..0x1fc) = the 22 PPS words.
4. COMPRESSION_MODE_CTRL (0x180; stream 1 0x560): enable bit 0, end-of-line byte count `eol_byte_num << 3`, slices per packet
   minus 1 `<< 5`, "BE in lane" `<< 10`, bytes per packet per slice `<< 16`. Values:
   - `dsc_byte_count = ceil(h_active * bpc * 3 / ((src_bpp / tgt_bpp) * slices_per_pkt * 8))`; `slices_per_intf =
     ceil(h_active / slice_width)`; `eol_byte_num` = the padding that makes `dsc_byte_count * slices_per_intf` a multiple of 3;
   - `bytes_per_pkt` field = `bytes_per_pkt / slices_per_pkt`;
   - BE in lane: 10 in SST; in MST from `bytes_per_pkt * pkt_per_line mod 12`: 0 -> 8, 1..3 -> 1, 4..6 -> 2, 7..9 -> 4, 10..11 -> 8.
5. Pixel-clock DTO (stream pixel block): DSC_DTO_COUNT (0x84) = `pclk_per_line - 1` with `pclk_per_line =
   ceil(dsc_byte_count * slices_per_intf / 6)` (before the subtraction); DSC_DTO (0x7c) |= enable bit 0 | bit 3 | `n << 8` |
   `d << 16`, where `n/d` comes from the (compressed bpp, source bpp) pair in the downstream table: (12, 24) 1/2, (15, 30) 5/8,
   (8, 24) 1/3, (8, 30) 1/3, (10, 30) 5/12; `n` is doubled when the pixel clock factor is 4 (rejected if then `n > d`); pairs not
   in the table give no DTO. Bit 1 of DSC_DTO acknowledges a DTO update.
6. Extra pixel clocks per line: with `line_width = pic_width / 2`, count the DTO cycles needed for the acknowledges left after the
   last complete DTO set; if more are needed than `line_width mod d`, the difference is added to the horizontal timing as
   `extra_width`.
7. Bandwidth overhead used by the TU and MST calculations: `eoc = dsc_byte_count mod lanes`; `dwidth = dsc_byte_count *
   slices + lanes * slices + (eoc ? (lanes - eoc) * slices : 0)`; overhead factor = `dwidth / (dsc_byte_count * slices)`.
8. Flush: MMSS_DP_FLUSH (0x2f8; stream 1 0x2fc) bit 0 = PPS update, bit 1 = dynamic HDR metadata update; with continuous PPS
   transmission downstream clears bit 2 before setting bit 0.

#### 12.7.8 DP audio

1. SDP configuration: SDP_CFG |= bits 1, 2, 5, 6 and 20 (audio stream, timestamp, infoframe, copy management, ISRC packets and the
   generic SDP size bit as read); SDP_CFG2 clear bits 0 and 1.
2. SDP headers, each written as two words with a parity byte after each header byte (word 0: HB0 [7:0], P0 [15:8], HB1 [23:16],
   P1 [31:24]; word 1: HB2, P2, HB3, P3):

   | Packet | HB0 | HB1 | HB2 | HB3 | Registers |
   |---|---|---|---|---|---|
   | Audio stream | 0x00 | 0x02 | 0x00 | channels - 1 | AUDIO_STREAM_0/1 |
   | Audio timestamp | 0x00 | 0x01 | 0x17 | 0x11 << 2 | AUDIO_TIMESTAMP_0/1 |
   | Audio infoframe | 0x00 | 0x84 | 0x1b | 0x11 << 2 | AUDIO_INFOFRAME_0/1 |
   | Copy management | 0x00 | 0x05 | 0x0f | 0x00 | AUDIO_COPYMANAGEMENT_0/1 |
   | ISRC | 0x00 | 0x06 | 0x0f | keep the current HB3 of ISRC_1 | AUDIO_ISRC_0/1 |

   Parity of a header byte (the DP "SDP header parity", a Reed-Solomon style nibble code): process the byte as two 4-bit symbols,
   low nibble first; with state `x0 = x1 = 0`, for each symbol `c = symbol ^ x1`, `x1 = x0 ^ g1(c)`, `x0 = g0(c)` where, for
   `c = c3 c2 c1 c0`, `g0(c) = (c2, c1, c0 ^ c3, c3)` and `g1(c) = (c2 ^ c3, c1 ^ c2, c0 ^ c1 ^ c3, c0 ^ c3)` (bits listed from
   bit 3 to bit 0). Parity byte = `x1 | x0 << 4`.
3. AUDIO_ACR_CTRL = `select << 4 | BIT(31) | BIT(8) | BIT(14)` with select 0 for RBR, 1 HBR, 2 HBR2, 3 HBR3.
4. MAINLINK_LEVELS: keep bits [11:5] and set the safe-to-exit level [4:0] to 14 (1 lane), 8 (2 lanes) or 5 (4 lanes).
5. AUDIO_CFG bit 0 enables the audio engine.

### 12.8 Resource allocation rules (DPU)

- Mixers are allocated in pairs for dual-mixer displays: a primary LM and its catalog `lm_pair` peer, which must have a higher index.
  Each LM brings its fixed PINGPONG (catalog `pingpong` of the LM) and its DSPP when colour management is requested.
- DSC: encoders are taken in pairs starting at an even index; an even DSC must feed from an even PINGPONG and an odd from an odd.
- CWB: odd mixers use odd CWB muxes, even mixers even ones.
- MERGE_3D: the one attached to the PINGPONG pair (catalog `merge_3d` of the PINGPONG).
- CDM: a single block, shared by DP 4:2:0 output and YUV writeback.
- SSPP: a plane wider than the pipe's maximum line width (catalog `max_linewidth`, typically 2560) or crossing a mixer boundary uses
  two pipes (or two rectangles of one pipe in multirect).

## 13. Video and other engines

### 13.1 DSI command DMA (DCS packets)

Packet construction in memory (one buffer per packet, 4-byte aligned):

- Bytes 0..3: the MIPI packet header rearranged as `[hdr1, hdr2, hdr0, flags]`, where `hdr0` is the data identifier (virtual channel
  and data type), `hdr1/hdr2` the two header data bytes (word count for long packets), and the flags byte has bit 7 set (last packet
  of the batch; Linux always sets it), bit 6 for a long packet and bit 5 when a response is expected.
- Long packets: the payload follows the header and is padded to a multiple of 4 bytes with 0xff.
- Bit 7 is a host-controller flag, not part of the MIPI packet (the MIPI header is only the three bytes `hdr0..hdr2` plus the ECC
  the host generates). The downstream driver (SRC2 `dsi_ctrl.c`, `dsi_message_tx` and `dsi_ctrl_copy_and_pad_cmd`) shows its
  purpose: it can queue several packets back to back in the command buffer and sets bit 7 only on the final packet of the batch,
  then programs DMA_LEN with the total length of the batch and triggers once; the controller sends the packets in sequence and
  ends the burst at the packet marked last. Linux sends one packet per DMA and therefore always sets it. Downstream marks bit 5
  (BTA after the packet) exactly for DCS read and generic read requests with 0, 1 or 2 parameters, and for broadcast (both
  links) batches forces the last-packet flag once the batch would exceed 240 bytes, citing a hardware limit on broadcast
  command length (its comment names 512 bytes; the code enforces 240, the safer value).

Transfer:

1. Enable command mode for the transfer: CTRL |= CMD_MODE_EN | ENABLE; set HS mode unless the message asks for low power
   (CMD_DMA_CTRL.LOW_POWER).
2. Video mode panels: a DMA must not overlap active video. Reject packets longer than `hdisplay * bpp / 8` and wait for the
   VIDEO_DONE interrupt (70 ms) before triggering.
3. DMA_BASE = buffer address (6G: IOVA; v2: physical), DMA_LEN = length; TRIG_DMA = 1.
4. Wait for CMD_DMA_DONE (200 ms). Bonded DSI: when the command goes to both links, trigger DSI0 then DSI1.
5. Reads: first send "set maximum return packet size", then the read request; on hosts >= 1.1 clear RDBK_DATA_CTRL; read the
   RDBK_DATA0..3 registers in reverse order, each byte-swapped; byte 0 of the reassembled response is the response data type
   (acknowledge-and-error report, short read 1/2 bytes, long read).
6. Long-read chunking (Linux `dsi_host.c`, identical in SRC2 `dsi_ctrl.c` `dsi_message_rx`): the four RDBK registers hold only the
   last 16 bytes received. Reads of 1 or 2 bytes are one short read (4 bytes expected). Longer reads loop: first set the maximum
   return size to `min(rx_len, 10)` and expect `10 + 6` bytes (4-byte header, 10 data, 2 CRC); keep the data bytes (drop the 2
   CRC bytes and any bytes beyond `rx_len`); for each further pass raise the maximum return size by `min(remaining, 14)` and
   re-issue the whole read, since the panel always returns from the first byte. Bytes that scrolled out of the 16-byte window
   were read in earlier passes; the bytes still in the window that were already stored (`repeated = previous_offset -
   (expected_total - 16)`) are skipped. When the requested length is below 10 the data starts `10 - rx_len` bytes into the
   buffer. The downstream version (`dsi_ctrl_hw_cmn.c`, `get_cmd_read_data`) reads the received byte count from RDBK_DATA_CTRL [31:16]
instead of assuming it, and detects an
   appended acknowledge-and-error report (4 extra bytes: count equals 8 for a short read, or `max_return + 6 + 4` for a long read)
   and drops it.

### 13.2 DSI interrupts and errors

INTR_CTRL holds both the enable bits and the status bits (bit layout in the DsiRegisters companion: CMD_DMA_DONE, CMD_MDP_DONE,
VIDEO_DONE, BTA_DONE, ERROR with their MASK bits). Acknowledge by reading INTR_CTRL and writing the value back. On ERROR read and
clear: ACK_ERR_STATUS (write the value, then 0), TIMEOUT_STATUS, CLK_STATUS (PLL unlocked), FIFO_STATUS (an MDP FIFO underflow
requires a host software reset), STATUS0 (interleave contention), DLN0_PHY_ERR.

### 13.3 HDMI DDC (I2C) and hot plug

DDC engine (registers in the HdmiEdp companion):

1. Initialise: DDC_CTRL soft reset (SW_STATUS_RESET, then SOFT_RESET pulse); DDC_SPEED threshold 2, prescale 10; DDC_SETUP timeout
   0xff; DDC_REF = REFTIMER_ENABLE | REFTIMER(27). The reference-timer count is the number of reference-clock cycles per
   microsecond: the HDMI hot-plug timer uses the same encoding (`USEC_REFTIMER` = 0x0001001b, enable bit 16, count 27, for the 27 MHz
   reference of MSM8960/APQ8064), and the downstream HDCP code writes the DP controller's HPD_REFTIMER as 0x10013, count 19,
   for its 19.2 MHz reference (SRC1 and SRC2 `sde_hdcp_1x.c`). Linux writes 27 on every HDMI generation, including the 19.2 MHz-reference 8974 family, where
   the microsecond tick is then about 1.4 µs. How DDC_SPEED threshold 2 and prescale 10 turn that tick into the SCL frequency is not
   documented in any source read (hardware-test list in section 19).
2. Clear pending DDC interrupts in a loop (DDC_INT_CTRL SW_DONE_ACK) until clean.
3. A transfer of up to 4 I2C transactions: write DDC_DATA with INDEX_WRITE and index 0, then the bytes (address byte first, then data
   for writes); program I2C_TRANSACTION(i) with the byte count, RW bit, START on the first and STOP on the last transaction.
4. DDC_CTRL = TRANSACTION_CNT(n - 1) | GO. Wait for SW_DONE (250 ms). Check DDC_SW_STATUS for NACK0..3 per transaction.
5. Read data: write DDC_DATA = INDEX(offset) | INDEX_WRITE | RW, read one dummy byte, then the data bytes (DATA field of DDC_DATA).

Hot plug: HPD_INT_STATUS.CABLE_DETECTED gives the state; on an interrupt acknowledge with HPD_INT_CTRL.INT_ACK and re-arm with
INT_EN plus INT_CONNECT set to detect the opposite transition.

### 13.4 DP AUX

Registers (AUX region): AUX_CTRL (ENABLE bit 0, RESET bit 1), AUX_DATA, AUX_TRANS_CTRL (I2C bit 8, GO bit 9, NO_SEND_ADDR bit 10,
NO_SEND_STOP bit 11), TIMEOUT_COUNT, AUX_LIMITS; PHY_AUX_INTERRUPT_CLEAR in the PHY AUX block.

1. Enable: AUX_CTRL RESET pulse (1 ms), TIMEOUT_COUNT = 0xffff, AUX_LIMITS = 0xffff, AUX_CTRL = ENABLE.
2. Write a request (native or I2C-over-AUX):
   - Build the 4-byte header: `addr[19:16] | (read ? BIT(4) : 0)`, `addr[15:8]`, `addr[7:0]`, `len - 1`. Native and I2C-over-AUX
     requests use the same header; the I2C kind is selected by TRANS_CTRL.I2C (and the middle-of-transaction behaviour by
     NO_SEND_ADDR / NO_SEND_STOP).
   - Push the header bytes and, for writes, the data bytes, each as `byte << 8 | WRITE` (DATA field [15:8]), the first word with
     INDEX_WRITE (bit 31) to reset the FIFO index. Header plus data must fit the 128-byte command FIFO (at most 124 data bytes);
     Linux limits native transfers to 16 bytes and I2C transfers to 128.
   - TRANS_CTRL = 0; clear the PHY AUX interrupt (PHY_AUX_INTERRUPT_CLEAR 0x1f, then 0x9f, then 0); TRANS_CTRL = (I2C for I2C requests,
     NO_SEND_ADDR and NO_SEND_STOP for I2C writes without a stop) | GO.
   - Wait for an interrupt (250 ms).
3. Interrupt decode, in priority order: AUX_ERROR (PHY problem), NACK_DEFER, WRONG_ADDR, TIMEOUT, I2C_NACK, I2C_DEFER (treated as
   NACK when DONE is also set), DONE.
4. Read the reply: TRANS_CTRL clear GO; AUX_DATA = INDEX_WRITE | READ (index 0); read one dummy word (the reply command byte), then for
   each byte `i` (from 0) read AUX_DATA and take `(value >> 8) & 0xff`; the FIFO index is in [23:16] and must equal `i`, otherwise
   stop and report only the `i` bytes read so far (short reply).
5. Error handling: every 5th consecutive native failure triggers a PHY recalibration; while connected, reset the AUX block after an
   error.

EDID over AUX: I2C address 0x50, segment pointer 0x30 for blocks beyond 1; read in 16-byte steps.

### 13.5 HDMI audio

Audio clock regeneration: N and CTS from the standard HDMI table for the TMDS clock and sample rate (32, 44.1, 48 kHz and multiples);
for 88.2/96 kHz multiply N by 2 and for 176.4/192 kHz by 4, using the 44.1/48 kHz row. ACR_PKT_CTRL selects the 32/44.1/48 kHz family,
with SEND | CONT | SOURCE; ACR_32_0/1, ACR_44_0/1, ACR_48_0/1 hold CTS and N. AUDIO_PKT_CTRL2 sets the layout bit when the channel
count is not 2; GC packets are sent every frame (GC_PKT_CTRL SEND | CONT); AUDIO_CFG sets the FIFO watermark 4 and the engine
enable. The exact table values are the public HDMI 1.4 recommended N/CTS values (not reproduced).

## 14. Interrupts

### 14.1 MDSS wrapper

MDSS_HW_INTR_STATUS (0x10) is a read-only summary: bit 0 MDP (DPU/MDP5 core), 4 DSI0, 5 DSI1, 8 HDMI, 12 eDP. The wrapper's
interrupt is a chained controller: read the summary, dispatch each set bit to the child's handler, and let the child clear its own
source. Children on DPU SoCs (DP controllers) also get their interrupt through this domain (hwirq numbers from the DT).

### 14.2 DPU

Interrupt registers come in sets (EN, STATUS, CLEAR). The register index `r` and bit `b` give the interrupt number
`1 + 32 * r + b`. Register indexes:

| r | Register | Legacy (DPU < 7) | 7xxx (DPU 7..12) | 13xx (DPU >= 13) |
|---|---|---|---|---|
| 0 | SSPP_TOP0_INTR | TOP 0x010 / 0x014 / 0x018 (EN / STATUS / CLEAR) | same | same |
| 1 | SSPP_TOP0_INTR2 | TOP 0x008 / 0x00c / 0x02c | same | same |
| 2 | SSPP_TOP0_HIST_INTR | TOP 0x01c / 0x020 / 0x024 | same | same |
| 3..11 | INTF0..INTF8_INTR | `0x6a000 + 0x800 * n` + 0x1c0 / 0x1c4 / 0x1c8 (INTF0..5) | `0x34000 + 0x1000 * n` + same | `0x18d000 + 0x1000 * n` + same |
| 12, 13 | INTF1_TEAR / INTF2_TEAR | `0x6d700 + 0x100 * n` + 0 / 4 / 8 | `0x34800 + 0x1000 * n` + same | `0x18d800 + 0x1000 * n` + same |
| 14, 15 | AD4_0 / AD4_1 | `0x7c000 + 0x1000 * n` + 0x41c / 0x420 / 0x424 | — | — |

The bit assignments of each block (ping-pong done, read pointer, CTL start, writeback done, underrun, vsync, tear read pointer) are
listed per SoC in the catalog companion as `IRQ(register, bit)`. Typical values (SDM845, SM8450): PINGPONG_0..3 done
INTR bits 8..11, read pointer bits 12..15; WB2 done INTR bit 4; INTF0..3 underrun INTR bits 24, 26, 28, 30 and vsync 25, 27, 29, 31;
CTL0..4 start INTR2 bits 9..13; INTF1/INTF2 tear read pointer bit 2 of their tear registers.

Handling: for each register in use read STATUS and EN; write CLEAR with the full STATUS value; dispatch the bits set in
`STATUS & EN`. Enabling a source: write its CLEAR bit first, then set the EN bit (read-modify-write); disabling: clear the EN bit and
write CLEAR. A store barrier after the CLEAR writes ensures the line deasserts before returning.

### 14.3 MDP5 and MDP4

MDP5: INTR_EN / INTR_STATUS / INTR_CLEAR in the MDP block, bits in the companion (`MDP5_IRQ`: WB done, ping-pong done and read
pointer per PP, INTF underrun and vsync per INTF). MDP4: INTR_ENABLE / INTR_STATUS / INTR_CLEAR with `MDP4_IRQ` bits (OVERLAY0/1
done, DMA_P/S/E done, primary/external vsync, underruns).

### 14.4 Peripherals

DSI: 13.2. HDMI: HPD 13.3, DDC SW_DONE, HDCP. DP: 12.7.1 and HPD_INT_STATUS for hot plug, where HPD events are: PLUG, IRQ_HPD (sink
attention: read DPCD 0x200..0x205 and the service IRQ vector), REPLUG and UNPLUG; the event bits are `HPD_INT_STATUS & 0xf`.

## 15. Power, clocks, thermal, reset

### 15.1 DPU core clock and bandwidth

Per display (CRTC):

```
plane_clk  = dst_width * vtotal * refresh * max(1, src_height / dst_height)
plane_bw   = src_width * vtotal * refresh * bytes_per_pixel * max(1, src_height / dst_height)
prefill    = plane_bw * min_prefill_lines / L, with L = vbp + vpw if that exceeds min_prefill_lines,
             vbp + vpw + vfp if that is below min_prefill_lines, else min_prefill_lines
plane_fetch_bw = max(plane_bw, prefill)  (summed over the plane's pipes)
crtc_bw   = sum(plane_fetch_bw) * bw_inefficiency_factor / 100
core_clk  = max(vtotal * hdisplay * refresh, max(plane_clk)) * clk_inefficiency_factor / 100
peak (ib) = min_dram_ib from the catalog
```

The real-time clients' summed `crtc_bw / 1000` (kB/s) must not exceed `max_bw_high`, else the mode is rejected. The core clock is the
maximum over all displays (not above the catalog maximum); the bandwidth vote is the sum divided evenly over the memory paths
(`avg = bw / 1000 / num_paths`, `peak = min_dram_ib`).

### 15.2 SSPP QoS

- CREQ LUT: computed fill level `fl = buffer / ((src_width + 32) * bytes_per_pixel)` with `buffer = pixel_ram_size` (catalog) and the
  factor: pseudo-planar 4:2:0 `buffer / 2`, other pseudo-planar `buffer`, interleaved in parallel multirect `buffer`, other interleaved
  `2 * buffer`; then the first catalog `qos_lut_tbl` entry (per usage: linear, macrotile, non-real-time) whose `fl` is >= the
  computed level (an entry with `fl = 0` matches anything). Non-real-time pipes use fill level 0.
- DANGER_LUT / SAFE_LUT: fixed catalog values per usage. QOS_CTRL bit 0 (danger/safe enable) for real-time pipes except cursors;
  bit 16 VBLANK_EN (unused by Linux).
- CREQ LUT is 64-bit on DPU >= 4 (CREQ_LUT_0 low, CREQ_LUT_1 high), 32-bit before.
- Downstream fill level (SRC1 `sde_plane.c`, `_sde_plane_calc_fill_level`) refines the Linux rule: `w` is the widest source
  width over all rectangles sharing the pipe in multirect; `flip = (w + 32) * bpp` for horizontally flipped linear formats, else
  0; `unused = 23 * 128` bytes for pseudo-planar formats and `6 * 128` for the others; `d = (w + 32) * bpp`. Then: pseudo-planar
  4:2:0 `(ram / 2 - flip - unused) / d`; other pseudo-planar `(ram / 2 - flip - unused) * 2 / d`; interleaved in parallel
  multirect `(ram / 2 - flip - unused) * 2 / d`; other interleaved `(ram - flip - unused) * 2 / d` (Linux is the same with
  `flip = unused = 0`). Pipes with the "no fill-level calculation" feature use 0. Its usage classes add a "macrotile with
  QSEED" class. Table match: the first entry whose `fl` is >= the computed level; an entry with `fl = 0` is the default.
- QOS_CTRL fields (SRC2 `sde_hw_sspp.h`): DANGER_SAFE_EN bit 0, DANGER_VBLANK [5:4], VBLANK_EN bit 16, CREQ_VBLANK [21:20].
- What each CREQ LUT entry means: both drivers describe the LUT only as mapping the pipe's buffer fill level to a request
  ("creq") priority level; the catalog values are opaque per-SoC tuning. Neither driver documents how the fill level indexes the
  entries or what each level value does. A driver does not need it: it writes the catalog value the fill level selects, exactly
  as both drivers do. The meaning is hardware-internal and is not needed by the driver (section 19).
- CDP_CNTL: PRELOAD_AHEAD_64 always, ENABLE when the pipe is real time and CDP is supported, UBWC_META_ENABLE for UBWC, and
  TILE_AMORTIZE_ENABLE for UBWC and tiled formats (bit positions in the DpuRegisters companion).

### 15.3 Watchdog vsync timers

For command panels without a TE line (or for testing) a watchdog timer produces vsync: `LOAD = 1000 * 19200 / (16 * fps)`.
DPU < 8: TOP WD_TIMER_n (n = 0..4); write LOAD, CTL = 1 (clear), CTL2 |= BIT(8) (heartbeat) | BIT(0) (enable); MDP_VSYNC_SEL selects
source 15 - n. DPU >= 8: only timer 0, inside the INTF (0x230..0x238): LOAD, CTL = 1, CTL2 = BIT(8) | BIT(0) | BIT(1) (16-tick
select); INTF TEAR_MDP_VSYNC_SEL = 15.

### 15.4 DSI 7 nm family PHY enable

(PLL programming in the Algorithms companion section 2.1.)

0. Compute the D-PHY (or C-PHY) timings with the v4 generator (Algorithms companion section 1); a failure aborts the enable.
1. V4_3, V5_2, V7_2: CMN_GLBL_DIGTOP_SPARE10 = 1 (request the reference generator), wait 500 µs. On every generation poll
   CMN_PHY_STATUS bit 0 (reference generator ready) every 5 µs for up to 1000 µs; time-out aborts the enable.
2. Choose the analog values (`lt` = bit rate <= 1.5 Gb/s). Start from the defaults, then apply the generation override:

   | Value | D-PHY default | C-PHY default |
   |---|---|---|
   | CMN_VREG_CTRL_0 | `lt ? 0x53 : 0x52` | 0x51 |
   | CMN_VREG_CTRL_1 | 0x5c | 0x55 |
   | CMN_GLBL_STR_SWI_CAL_SEL_CTRL | 0x00 | 0x00 |
   | CMN_GLBL_HSTX_STR_CTRL_0 | 0x88 | 0x00 |
   | CMN_GLBL_PEMPH_CTRL_0 | 0x00 | 0x11 |
   | CMN_LANE_CTRL0 | 0x1f | 0x17 |

   | Generation | D-PHY overrides | C-PHY overrides |
   |---|---|---|
   | V7_2 (3 nm) | VREG_0 0x56, VREG_1 0x19, RESCODE top `lt ? 0x3c : 0x03`, bottom `lt ? 0x38 : 0x3c` | first PHY (index 0): VREG_0 0x57, VREG_1 0x41; second PHY (index 1): VREG_0 0x44, VREG_1 0x42 (downstream SRC2 `dsi_phy_hw_v7_2.c`; Linux uses the index-0 pair for both); top 0x3d, bottom 0x38 |
   | V5_2 (4 nm) | VREG_0 0x44, VREG_1 0x19, top `lt ? 0x3c : 0x03`, bottom `lt ? 0x38 : 0x3c` | VREG_0 0x45, VREG_1 0x41, top 0x00, bottom 0x00 |
   | V4_3 (SM8450) | top `lt ? 0x3d : 0x01`, bottom `lt ? 0x38 : 0x39` | top `lt ? 0x3d : 0x01`, bottom `lt ? 0x38 : 0x3b` |
   | V4_2 (SM8350, SA8775P) | top `lt ? 0x3c : 0x00`, bottom `lt ? 0x38 : 0x39` | top `lt ? 0x3d : 0x01`, bottom `lt ? 0x38 : 0x3b` |
   | V4_1 (7 nm, SC7280, SM6375) | top `lt ? 0x3d : 0x00`, bottom `lt ? 0x39 : 0x3c` | HSTX 0x88, top 0x00, bottom 0x3c |
   | V4_0 (SM8150) | VREG_0 `lt ? 0x5b : 0x59`, STR_SWI `lt ? 0x03 : 0x00`, HSTX `lt ? 0x66 : 0x88`, top 0x03, bottom 0x3c | STR_SWI 0x03, HSTX 0x66, top 0x03, bottom 0x3c |

   Linux marks its C-PHY path incomplete, but every C-PHY value in the table matches the downstream driver's C-PHY enable functions
   (SRC2 `dsi_phy_hw_v4_0.c` for V4_0/V4_1/V4_2 and later, with VREG 0x45/0x41 for its "4.3.2" = V5_2; `dsi_phy_hw_v5_0.c` V5_2:
   rescode 0/0; `dsi_phy_hw_v7_2.c` as in the table), including the write order of step 5 and PEMPH_CTRL_1 = 1, LPTX 0x55,
   CMN_CTRL_0 = 0x7f then LANE_CTRL0 = 0x17. Downstream refuses C-PHY together with split link. The C-PHY timing parameters of the
   Algorithms companion section 1.5 are the same percentages as downstream (`dsi_phy_timing_v4_0.c`: clk_prepare 50, clk_pre 20,
   clk_post 80, hs_rqst 1, hs_exit 10). Not yet run on C-PHY hardware (section 19).
3. CMN_CTRL_0 = DIGTOP_PWRDN_B | PLL_SHUTDOWNB; CMN_PLL_CNTRL = 0 (PLL core reset); CMN_RBUF_CTRL = 0 (resync FIFO off);
   CMN_CTRL_4 = 0x04 on V5_2/V7_2 and whenever `CMN_REVISION_ID0 & 0xf0 == 0x20`.
4. CMN_LANE_CFG0 = 0x21, CMN_LANE_CFG1 = 0x84 (fixed lane mapping); C-PHY: CMN_GLBL_CTRL = BIT(6).
5. CMN_VREG_CTRL_0, CMN_VREG_CTRL_1, CMN_CTRL_3 = 0, STR_SWI_CAL_SEL, HSTX_STR_CTRL_0, PEMPH_CTRL_0 (C-PHY: then
   CMN_GLBL_PEMPH_CTRL_1 = 1), RESCODE_OFFSET_TOP_CTRL, RESCODE_OFFSET_BOT_CTRL, CMN_GLBL_LPTX_STR_CTRL = 0x55, in this order.
6. CMN_CTRL_0 = 0x7f (all blocks on); CMN_LANE_CTRL0 = the value from step 2; D-PHY: CMN_CTRL_2 = 0x40 (full-rate mode).
7. Use-case (standalone / bonded master / bonded slave): 2.1 of the Algorithms companion.
8. Timing registers: D-PHY: CMN_TIMING_CTRL_0..13 = 0, clk_zero, clk_prepare, clk_trail, hs_exit, hs_zero, hs_prepare,
   hs_trail, hs_rqst, 0x02, 0x04, 0x00, clk_pre, clk_post. C-PHY: CTRL_0 = 0 (CTRL_1..3 are not written), CTRL_4 = hs_exit,
   CTRL_5 = clk_pre, CTRL_6 = clk_prepare, CTRL_7 = clk_post, CTRL_8 = hs_rqst, CTRL_9 = 0x02, CTRL_10 = 0x04, CTRL_11 = 0x00.
9. Lanes 0..4 (lane 4 is the clock lane): LN_LPRX_CTRL = 0 and LN_PIN_SWAP = 0 on each, then lane 0 LPRX_CTRL = 3 (LP receive
   and CD receive only on the physical lane carrying logical lane 0; lane swapping is not supported); then for each lane LN_CFG0 =
   LN_CFG1 = 0, LN_CFG2 = 0x0a (clock lane 0x8a), LN_TX_DCTRL = {0x00, 0x00, 0x00, 0x04, 0x01} on V4_0, else
   {0x40, 0x40, 0x40, 0x46, 0x41}.
10. Continuous clock (requested by the host, 12.4 step 9): set CMN_LANE_CTRL1 bits 5 and 6 (clear them for a gated clock).

Disable: lane 0 LPRX_CTRL = 0; V4_3/V5_2/V7_2: SPARE10 = 0, barrier, wait 2 µs; CMN_CTRL_0 &= ~0x1f; CMN_LANE_CTRL0 = 0;
CMN_CTRL_0 = 0; barrier.

### 15.5 DSI 10 nm PHY enable

Tuning inputs (device tree on Linux): per-lane rescode offsets top/bottom for lanes 0..4, signed -32..31, written as 6-bit
two's complement (`value & 0x3f`), default 0; LDO drive level 375, 400, 425, 450, 475 or 500 mV mapped to level 0..5 (default
400 mV = level 1), any other value rejected; `VREG = 0x58 | level`.

1. Compute the D-PHY timings with the v3 generator (Algorithms companion section 1). Poll CMN_PHY_STATUS bit 0 (reference
   generator ready) every 5 µs for up to 1000 µs; abort on time-out.
2. CMN_CTRL_0 = BIT(5) | BIT(6) (digital and PLL power-down released); CMN_PLL_CNTRL = 0 (PLL core reset); CMN_RBUF_CTRL = 0;
   CMN_GLBL_CTRL = 0x10 (MS1 byte clock); CMN_VREG_CTRL = VREG; CMN_LANE_CFG0 = 0x21, CMN_LANE_CFG1 = 0x84.
3. Timing CMN_TIMING_CTRL_0..11: 0 = hs_halfbyte_en, 1 = clk_zero, 2 = clk_prepare, 3 = clk_trail, 4 = hs_exit, 5 = hs_zero,
   6 = hs_prepare, 7 = hs_trail, 8 = hs_rqst, 9 = `ta_go | ta_sure << 3`, 10 = ta_get, 11 = 0.
4. CMN_CTRL_0 = 0x7f, then read it back and OR 0x1f (all lanes up); CMN_LANE_CTRL0 = 0x1f; CMN_CTRL_2 = 0x40 (full rate).
5. Use case and PLL as in 2.2 of the Algorithms companion.
6. Lanes 0..4 (4 = clock lane): LN_LPTX_STR_CTRL = 0x55, LN_LPRX_CTRL = 0, LN_PIN_SWAP = 0, LN_HSTX_STR_CTRL = 0x88; then lane 0
   LN_LPRX_CTRL = 3; then for each lane LN_CFG0 = LN_CFG1 = LN_CFG2 = 0, LN_CFG3 = 0x80 on the clock lane else 0,
   LN_OFFSET_TOP_CTRL / LN_OFFSET_BOT_CTRL = the rescode offsets, LN_TX_DCTRL = {0x00, 0x00, 0x00, 0x04, 0x01} (lane 3 = 0x02 with
   the old-timings quirk, MSM8998).
7. Without the old-timings quirk: write lane 3 LN_TX_DCTRL = 0x05 then 0x04 (pulsing bit 0 releases the I/O freeze).

Disable: lane 0 LN_LPRX_CTRL = 0; CMN_CTRL_0 &= ~0x1f; CMN_LANE_CTRL0 = 0; CMN_CTRL_0 = 0; barrier.

### 15.6 Other DSI PHYs

Register names are those of the DsiRegisters companion (blocks DSI_14nm_PHY_*, DSI_20nm_PHY_*, DSI_28nm_PHY_*,
DSI_28nm_8960_PHY_*). Timing values come from the generator of the Algorithms companion section 1 (version 2 for 14 nm, version 1
for the others). PLLs: Algorithms 2.3 (14 nm), 2.4 (28 nm, 28 nm-8960), 2.5 (20 nm).

**14 nm (MSM8996, SDM660, MSM8953, QCM2290/SM6125, SM6150).**

1. Timing per lane (lanes 0..3, lane 4 = clock lane): LN_TIMING_CTRL_4 = hs_exit, _5 = zero, _6 = prepare, _7 = trail, _8 = rqst,
   LN_CFG0 = prepare delay, LN_CFG1 = HALFBYTECLK_EN when half-byte mode is on, LN_TIMING_CTRL_9 = `ta_go | ta_sure << 4` (TA_GO [2:0], TA_SURE [6:4]), _10 =
   ta_get, _11 = 0xa0 (TRIG3 command). Data lanes use hs_zero, hs_prepare, hs_trail, hs_rqst, hs_prep_dly and hs_halfbyte_en; the
   clock lane uses clk_zero, clk_prepare, clk_trail and the clock-lane variants of rqst, prep_dly and halfbyte_en.
2. CMN_LDO_CNTRL = 0x1c, plus VREG_CTRL (value 32 in its field) when the PHY is not standalone; CMN_GLBL_TEST_CTRL = 1.
3. For each lane 0..4: LN_VREG_CNTRL = 0x1d, LN_STRENGTH_CTRL_0 = 0xff, LN_STRENGTH_CTRL_1 = 0x06 (clock lane 0x00), LN_CFG3 = 0x0f
   (clock lane 0x8f), LN_CFG2 = 0x10, LN_TEST_DATAPATH = 0, LN_TEST_STR = 0x88, then the lane's timing (step 1).
4. CMN_PLL_CNTRL = 0; CMN_CTRL_1 = 0x80, wait 100 µs, CMN_CTRL_1 = 0 (reset of the digital block). CMN_GLBL_TEST_CTRL.BITCLK_HS_SEL
   is set only on DSI1 when it is the slave of a bonded pair.
5. Use case: PLL_CLKBUFLR_EN = 1 standalone, 3 bonded master, 0 bonded slave (the slave also writes PLL_BANDGAP = 3).
6. CMN_CTRL_0 = 0xff (all blocks on).
7. Disable: CMN_GLBL_TEST_CTRL = 0, CMN_CTRL_0 = 0.

Supplies: `vcca` 17 mA (14 nm, MSM8953), 73.4 mA (SDM660), none on QCM2290; SM6150 `vdda` 36 mA.

**20 nm (MSM8994).**

1. Regulator: LDO mode (device-tree flag) writes LDO_CNTRL = 0x1d; DCDC mode writes REGULATOR_CTRL_1 = 3, _2 = 3, _3 = 0,
   _4 = 0x20, CAL_PWR_CFG = 1, LDO_CNTRL = 0, REGULATOR_CTRL_0 = 3.
2. STRENGTH_0 = 0xff. GLBL_TEST_CTRL.BITCLK_HS_SEL set on DSI1 when standalone, cleared otherwise.
3. Data lanes `i` = 0..3: LN_CFG_3 = `(i >> 1) * 0x40`, LN_TEST_STR_0 = 1, LN_TEST_STR_1 = 0x46, LN_CFG_0 = 2, LN_CFG_1 = 0xa0,
   LN_CFG_4 = 0x20, 0x40, 0x20, 0x00 for lanes 0..3.
4. Clock lane: LNCK_CFG_3 = 0x80, LNCK_TEST_STR0 = 1, LNCK_TEST_STR1 = 0x46, LNCK_CFG_0 = 0, LNCK_CFG_1 = 0xa0, LNCK_CFG_2 = 0,
   LNCK_CFG_4 = 0.
5. TIMING_CTRL_0..11 (version-1 layout as in the 28 nm list below); CTRL_1 = 0; STRENGTH_1 = 6; write barrier; CTRL_0 = 0x7f.
6. Disable: CTRL_0 = 0, REGULATOR_CAL_PWR_CFG = 0. Supplies `vddio` 100 mA, `vcca` 10 mA.

**28 nm (HPM, HPM family B, LP, 8226, 8937).**

1. STRENGTH_0 = 0xff.
2. Regulator, DCDC mode: REGULATOR_CTRL_0 = 0, CAL_PWR_CFG = 1, CTRL_5 = 0, CTRL_3 = 0, CTRL_2 = 3, CTRL_1 = 9, CTRL_0 = 7, CTRL_4 =
   0x20, LDO_CNTRL = 0. LDO mode (device-tree flag): CTRL_0 = 0, CAL_PWR_CFG = 0, CTRL_5 = 7, CTRL_3 = 0, CTRL_2 = 1, CTRL_1 = 1,
   CTRL_4 = 0x20, LDO_CNTRL = 0x05 on the LP variant, 0x0d otherwise.
3. TIMING_CTRL_0 = clk_zero (low 8 bits), _1 = clk_trail, _2 = clk_prepare, _3 = CLK_ZERO_8 when bit 8 of clk_zero is set, _4 =
   hs_exit, _5 = hs_zero, _6 = hs_prepare, _7 = hs_trail, _8 = hs_rqst, _9 = `ta_go | ta_sure << 4` (TA_GO [2:0], TA_SURE [6:4]), _10 = ta_get, _11 = 0 (TRIG3).
4. CTRL_1 = 0; CTRL_0 = 0x5f; STRENGTH_1 = 6.
5. Data lanes 0..3: LN_CFG_0..4 = 0, LN_TEST_DATAPATH = 0, LN_DEBUG_SEL = 0, LN_TEST_STR_0 = 1, LN_TEST_STR_1 = 0x97.
6. Clock lane: LNCK_CFG_4 = 0, LNCK_CFG_1 = 0xc0, LNCK_TEST_STR0 = 1, LNCK_TEST_STR1 = 0xbb.
7. CTRL_0 = 0x5f; GLBL_TEST_CTRL.BITCLK_HS_SEL cleared on DSI1 when it is a bonded slave, set otherwise.
8. Disable: CTRL_0 = 0, REGULATOR_CAL_PWR_CFG = 0. Supply `vddio` 100 mA on every variant.

PHY and PLL register regions per variant (physical addresses of the DSI0/DSI1 PHY instances used to identify the instance):
HPM 0xfd922b00 / 0xfd923100; HPM family B 0x1a94400 / 0x1a96400; LP 0x1a98500; 8226 0xfd922b00; 8937 0x1a94400 / 0x1a96400.
LP and 8937 use the LP PLL lock sequence (Algorithms 2.4).

**28 nm-8960 (APQ8064, MSM8960).**

1. Regulator: MISC_REGULATOR_CTRL_0..4 = 3, 1, 1, 0, 0x100; then LDO_CTRL = 4.
2. STRENGTH_0/1/2 = 0xff, 0x00, 0x06; CTRL_0..3 = 0x5f, 0x00, 0x00, 0x10.
3. Regulator CTRL_0..4 = 3, 0xa, 4, 0, 0x20.
4. Calibration: REGULATOR_CAL_PWR_CFG = 3, CAL_SW_CFG_2 = 0, CAL_HW_CFG_1 = 0x5a, CAL_HW_CFG_3 = 0x10, CAL_HW_CFG_4 = 1,
   CAL_HW_CFG_0 = 1; CAL_HW_TRIGGER = 1, wait 5 ms, CAL_HW_TRIGGER = 0; poll CAL_STATUS.CAL_BUSY clear every 1 µs up to 5000 times.
5. Data lanes 0..3: LN_CFG_0 = 0x80, LN_CFG_1 = 0x45, LN_CFG_2 = 0, LN_TEST_DATAPATH = 0, LN_TEST_STR_0 = 1, LN_TEST_STR_1 = 0x66.
6. Clock lane: LNCK_CFG_0 = 0x40, LNCK_CFG_1 = 0x67, LNCK_CFG_2 = 0, LNCK_TEST_DATAPATH = 0, LNCK_TEST_STR0 = 1, LNCK_TEST_STR1 =
   0x88.
7. BIST_CTRL_4 = 0x0f, BIST_CTRL_1 = 3, BIST_CTRL_0 = 3, BIST_CTRL_4 = 0.
8. Timing TIMING_CTRL_0..11 as for 28 nm (TIMING_CTRL_3 written 0).
9. Disable: CTRL_0 = 0. Supply `vddio` 100 mA. PHY instances at 0x4700300 (DSI0) and 0x5800300 (DSI1).

The 20 nm PHY instances are at 0xfd998500 and 0xfd9a0500.

### 15.7 HDMI PHYs

The 8996 PLL divider search, loop values, per-lane driver values and the programming, lock and power-down sequences are in
Algorithms section 3. PLL tables for the 8960 PLL and the MSM8974 28 nm PLL are in the HdmiPll companion.

**8x60 PHY (MSM8x60).** Power up: REG0 = DESER_DEL_CTRL(3); REG1 = DTEST_MUX_SEL(5) | OUTVOL_SWING_CTRL(3 when the pixel clock is
27 MHz, else 4); REG2 = all power-down bits (PD_PWRGEN, PD_PLL, PD_DRIVE_1..4, PD_DESER); REG2 without PD_PWRGEN; then without PD_PLL;
REG3 = PLL_ENABLE; REG9 = 0; REG12 = RETIMING_EN | PLL_LOCK_DETECT_EN; REG2 = PD_DESER; REG2 = RCV_SENSE_EN | PD_DESER;
REG4..REG11 = 0; REG12 |= FORCE_LOCK. Power down: PHY_CTRL SW_RESET pulse (10 µs); REG2 = PD_DRIVE_1..4 | PD_DESER; wait 10 µs;
REG3 = 0; REG2 = RCV_SENSE_EN | all power-down bits. Supply `core-vdda`; clock `slave_iface`. The PLL is the SoC's HDMI clock, not
part of this PHY.

**8960 PHY and PLL (MSM8960, APQ8064).** PHY power up: REG2 = 0, REG0 = 0x1b, REG1 = 0xf2, REG4..REG11 = 0, REG3 = 0x20; power down
REG2 = 0x7f. PLL (27 MHz PXO parent): choose the table entry (HdmiPll companion section 1) and write its list, then enable:

1. PLL LOCKDET_CFG2 = 0x8d, LOCKDET_CFG0 = 0x10, LOCKDET_CFG1 = 0x1a, wait 10 µs, LOCKDET_CFG2 = 0x0d.
2. PHY REG12 SW_RESET pulse (10 µs); REG2 = 0x3f; REG12 |= PWRDN_B; wait 10 µs.
3. PLL_PWRDN_B: set PLL_PWRDN_B, clear PD_PLL; PHY REG2 = 0x80.
4. Poll PLL STATUS0.PLL_LOCK every 1 µs up to 1000 times; on time-out pulse LOCKDET_CFG2 (0x8d, 10 µs, 0x0d), wait 350 µs and
   retry, up to 10 times. (Linux's loop exits after about 9 reads and reports success regardless; a new driver should implement the
   loop as described and fail on time-out.)
5. Disable: PHY REG12 &= ~PWRDN_B (bit 7). Linux then read-modify-writes the PLL PWRDN_B register (PLL + 0x18) with the REG12
   field masks: it sets bit 5 and clears bit 7. In the register database that register's fields are PD_PLL bit 1 and PLL_PWRDN_B
   bit 3, so Linux's write does not touch either and the PLL stays powered until the PHY's own power-down. The evident intent,
   and the inverse of step 3, is PD_PLL = 1 and PLL_PWRDN_B = 0; which of the two the hardware needs is on the hardware-test list
   (section 19).

**8x74 PHY and PLL (MSM8974, APQ8084, MSM8994 "28 nm HPM" HDMI).** Linux PHY: ANA_CFG0 = 0x1b, ANA_CFG1 = 0xf2, BIST_CFG0 = 0,
BIST_PATN0..3 = 0, PD_CTRL1 = 0x20; power down PD_CTRL0 = 0x7f; supplies `core-vdda`, `vddio`; clocks `iface`, `alt_iface`.
Linux has no driver for this PLL; the downstream driver (SRC1 `pll/hdmi_pll_28hpm.c`) programs it:

1. Clock tree: VCO 600..1800 MHz (19.2 MHz reference) -> divider selected by UNI_PLL POSTDIV1_CFG [1:0] (0 = /1, 1 = /2, 2 = /4,
   3 = /6) -> fixed /5 -> HDMI pixel clock (`extp_clk_src`). Example: 25.2 MHz = 756 MHz / 6 / 5.
2. Set rate: if the PLL is running, disable it first (UNI_PLL GLB_CFG = 0, 5 µs, PHY GLB_CFG = 0). For the VCO rates 756, 810,
   810.9, 650, 742.5, 1080, 1342.5 and 1485 MHz write the fixed list of the HdmiPll companion section 2. Any other rate: PHY
   GLB_CFG = 0x81, then the calculator below, then the common tail (PD_CTRL0 = 0x1f, 50 µs, UNI_PLL GLB_CFG = 0x0f, PD_CTRL1 = 0,
   ANA_CFG2 = 0x10, ANA_CFG0 = 0xdb, ANA_CFG1 = 0x43, then ANA_CFG2/ANA_CFG3 = 0x01/0x00 below 825 MHz, 0x05/0x03 from 825 MHz to
   below 1342.5 MHz, 0x06/0x03 from 1342.5 MHz; UNI_PLL VREG_CFG = 0x04; DCC_CFG0 = 0xd0, DCC_CFG1 = 0x1a, TXCAL_CFG0 = 0, TXCAL_CFG1 = 0,
   TXCAL_CFG2 = 0x01 below 825 MHz else 0x00, TXCAL_CFG3 = 0x05, BIST_PATN0..3 = 0x62, 0x03, 0x69, 0x02, wait 200 µs, BIST_CFG1 =
   0, BIST_CFG0 = 0). Re-enable if it was running.
3. Calculator (reference 19.2 MHz, SDM mode, reference doubler on: `fref = 38.4 MHz`, no spread spectrum; integer arithmetic):
   `dc_offset = (vco / fref - 1)`; `fb = vco * 10^7 / fref`; `seed = ((fb - dc_offset * 10^7 - 10^7) * 2^16 * 10 + 5) / 10^8`.
   REFCLK_CFG = 1; CHFPUMP_CFG = 0x02; VCOLPF_CFG = 0x19; VREG_CFG = 0x04; PWRGEN_CFG = 0; POSTDIV2_CFG = POSTDIV3_CFG = 0;
   LPFR_CFG = 0x0e; LPFC1_CFG = 0x20; LPFC2_CFG = 0x0d; SDM_CFG0 = 0; SDM_CFG1 = 64 + dc_offset; SDM_CFG2/3/4 = seed bytes 0/1/2;
   SSC_CFG0 = 128 + (fref / 2 - 10^6) / 10^6 (= 146); SSC_CFG1 = SSC_CFG2 = 0; SSC_CFG3 = 32; LKDET_CFG0/1/2 = 0x10, 0x1a, 0x05;
   CAL_CFG0..5 = 0x0a, 0x04, 0x01, 0, 0, 0; CAL_CFG6 = `(270 * 95 * 10000 / 6 + 500000) / 10^6` low byte; CAL_CFG7 = byte 1 of
   `(270 * 95 * 10000 / 6 - 10^6) / 10^6`; CAL_CFG8 = 96 (19.2 * 5); CAL_CFG9 = 0; CAL_CFG10/11 = `vco / 10^6` low / high byte.
   (In the source the SSC step and fraction terms are computed from a zero spread and evaluate to 0.)
4. Enable: PHY GLB_CFG = 0x81; PHY PD_CTRL0 = 0; wait 350 µs; UNI_PLL GLB_CFG = 0x01, 5 µs, 0x03, 350 µs, 0x0f, 350 µs; poll
   UNI_PLL STATUS bit 0 every 100 µs up to 2 ms; wait 350 µs; poll PHY STATUS bit 0 the same way; on either time-out disable.
5. Rate read-back: CAL_CFG11 << 8 | CAL_CFG10 holds the VCO in MHz (742 -> 742.5 MHz; 810 -> 810 MHz if SDM_CFG3 = 0x18 else
   810.9 MHz; 1342 -> 1342.5 MHz).

**8998 PHY and PLL (MSM8998; Linux `hdmi_phy_8998.c`).** Reference 19.2 MHz, VCO 8..12 GHz, core clock divider 5, lock compare
count 1024. TMDS rate is clamped to the HDMI 2.0 range. Thresholds on the bit clock `bclk` (10 * TMDS character rate): high 3.4 GHz,
digital 1.5 GHz, mid 750 MHz.

1. Divider search: ratios {1, 2, 3, 4, 5, 6, 9, 10, 12, 15, 25} times band {0, 1, 2, 3}: `f = (bclk >> half_rate) * ratio *
   2^band`. For each candidate `core = f / (ratio * 2 * 5)`; `th1 = round(19.2e6 * 16 * 10^6 / (1024 * core))`, `th2` the same with 8
   instead of 16. Valid when 8 GHz <= f <= 12 GHz and `th1` or `th2` lies in [500, 1000]. Pick the smallest valid `f` (on a tie the
   later candidate). If none, set `half_rate` and search again.
2. `hsclk_divsel` from the ratio: 1 -> 15, 2 -> 0, 3 -> 4, 4 -> 8, 5 -> 12, 6 -> 1, 9 -> 5, 10 -> 2, 12 -> 9, 15 -> 13, 25 -> 14;
   HSCLK_SEL = 0x20 | divsel; TX_BAND = the band.
3. `dec = vco / (4 * 19.2 MHz)`; `frac = round(vco * 2^20 / (4 * 19.2 MHz)) - dec * 2^20`; DEC_START_MODE0 = dec;
   DIV_FRAC_START1/2/3 = frac bits [7:0], [15:8], [19:16].
4. Loop: fractional (frac != 0): CP_CTRL 0x08, PLL_RCTRL 0x16, PLL_CCTRL 0x34, integral-loop gain 0x3f; integer: 0x30, 0x18,
   0x02, 0xc4; the gain is shifted left by 1 when `bclk <= 1.5 GHz` (digital clock divider 2). INTEGLOOP_GAIN0/1 = gain [7:0] /
   [11:8].
5. `pll_cmp = round(1024 * (vco / ratio) / (19.2 MHz * 10)) - 1`; LOCK_CMP1/2/3 = bits [7:0], [15:8], [17:16]; LOCK_CMP_EN = 0.
6. SVS_MODE_CLK_SEL = 1 if `bclk > 1.5 GHz` else 2; CORE_CLK_EN = 0x2c; CORECLK_DIV_MODE0 = 5; PHY MODE = 5 if `bclk > 3.4 GHz`
   else 4.
7. TX lane values (lanes 0..3):

   | bclk | DRV_LVL | EMP_POST1_LVL | PRE_DRIVER_1 | PRE_DRIVER_2 | DRV_LVL_RES_CODE_OFFSET |
   |---|---|---|---|---|---|
   | > 3.4 GHz | 0x0f all | 0x03, 0x02, 0x03, 0x00 | 0 | 0x1c, 0x1c, 0x1c, 0x00 | 0x03, 0x00, 0x00, 0x03 |
   | > 1.5 GHz | 0x0f all | 0x03, 0x03, 0x03, 0x00 | 0 | 0x16, 0x16, 0x16, 0x18 | 0x03, 0x00, 0x00, 0x00 |
   | > 750 MHz | 0x0f all | 0x05, 0x05, 0x05, 0x00 | 0 | 0x0e all | 0 |
   | otherwise | 0x01, 0x01, 0x01, 0x00 | 0 | 0 | 0x16, 0x16, 0x16, 0x18 | 0 |

8. Programming order: PHY PD_CTL = 0, wait 500 µs; PD_CTL = 1; COM RESETSM_CNTRL = 0x20; PHY CMN_CTRL = 0x06; per lane
   INTERFACE_SELECT_TX_BAND = band, CLKBUF_TERM_ENABLE = 1, LANE_MODE = 0x20; COM SYSCLK_BUF_ENABLE = 0x02, BIAS_EN_CLKBUFLR_EN
   = 0x0b, SYSCLK_EN_SEL = 0x37, SYS_CLK_CTRL = 0x02, CLK_ENABLE1 = 0x0e, SVS_MODE_CLK_SEL, PLL_IVCO = 0x07, VCO_TUNE_CTRL = 0
   (VCO calibration bypassed), CLK_SEL = 0x30, HSCLK_SEL, LOCK_CMP_EN, PLL_CCTRL, PLL_RCTRL, CP_CTRL, DEC_START, DIV_FRAC_START1..3,
   INTEGLOOP_GAIN0/1, LOCK_CMP1..3, VCO_TUNE_MAP = 0, CORE_CLK_EN, CORECLK_DIV_MODE0; per lane DRV_LVL, EMP_POST1_LVL,
   PRE_DRIVER_1/2, DRV_LVL_RES_CODE_OFFSET; PHY MODE; per lane LANE_CONFIG = 0x10; write barrier.
9. Prepare: PHY CFG = 1, 100 µs; CFG = 0x59, 100 µs; poll COM C_READY_STATUS bit 0 (100 tries, 150 µs apart); per lane
   LANE_CONFIG = 0x1f; poll PHY STATUS bit 0 the same way; restart the retiming buffer: CFG = 0x58, 1 µs, 0x59.
10. Unprepare: PHY PD_CTL = 0, wait 100 µs. Supplies `vddio`, `vcca`; clocks `iface`, `ref`, `xo`.

### 15.8 DP and eDP PHYs

Tables (per-SoC configuration, init tables with resolved offsets, swing and pre-emphasis) are in the DpPhy companion; sources are
Linux `phy-qcom-qmp-combo.c` and `phy-qcom-edp.c`. The sub-block offsets inside the combo PHY, the DP_PHY, DP_COM and eDP
register offsets, and the shared USB/DP common-block init that must run before any DP step are in DpPhy section 6.

**QMP USB/DP combo PHY, DP part.** Bit names: DP_PHY PD_CTL PWRDN bit 0, PSR_PWRDN bit 1, AUX_PWRDN bit 2, LANE_0_1_PWRDN bit 3,
LANE_2_3_PWRDN bit 4, PLL_PWRDN bit 5, DP_CLAMP_EN bit 6 (the "PWRDN" bits are active-low power enables: set means powered).
TX_DRV_LVL and TX_EMP_POST1_LVL: level [4:0], MUX_EN bit 5 (use the register value instead of the hardware default).

1. AUX init (at PHY init). V3: PD_CTL = PWRDN | AUX_PWRDN | PLL_PWRDN | DP_CLAMP_EN; COM BIAS_EN_CLKBUFLR_EN = BIAS_EN | BIAS_EN_MUX
   | CLKBUF_L_EN | EN_SYSCLK_TX_SEL (bits 0, 1, 3, 4); PD_CTL = PSR_PWRDN; PD_CTL = PWRDN | AUX_PWRDN | LANE_0_1_PWRDN |
   LANE_2_3_PWRDN | PLL_PWRDN | DP_CLAMP_EN; BIAS_EN_CLKBUFLR_EN = bits 0, 1, 2, 3, 4, 5; AUX_CFG0..9 = 0x00, 0x13, 0x24, 0x00,
   0x0a, 0x26, 0x0a, 0x03, 0xbb, 0x03; AUX_INTERRUPT_MASK = 0x1f. V4 and later (V4, V5, V6): PD_CTL = PWRDN | PSR_PWRDN |
   AUX_PWRDN | PLL_PWRDN | DP_CLAMP_EN; BIAS_EN_CLKBUFLR_EN = 0x17; AUX_CFG0..9 = 0x00, 0x13, 0xa4, 0x00, 0x0a, 0x26, 0x0a, 0x03,
   0xb7, 0x03; interrupt mask 0x1f. V8: as V4 with BIAS_EN_CLKBUFLR_EN = 0x1c and AUX_CFG2 = 0x06.
2. Power on: write the common DP serdes table, then the table for the link rate (RBR 1.62, HBR 2.7, HBR2 5.4, HBR3 8.1 Gb/s;
   other rates are refused); write the DP TX table to both TX blocks (lane masks 1 and 2).
3. TX tuning. V3: swing (below); `lanes == 1`: bias 0x3e, driver 0x13, else bias 0x3f, driver 0x10, into TX_HIGHZ_DRVR_EN and
   TX_TRANSCEIVER_BIAS_EN of both TX blocks. V4 and later: TX_DRV_LVL = 0x27 and TX_EMP_POST1_LVL = 0x20 on both, then swing.
4. Swing: take the maximum requested voltage-swing level and pre-emphasis level over the active lanes; look both up in the RBR/HBR
   table (rate <= 2.7 Gb/s) or the HBR2/HBR3 table; both 0xff means unsupported (fail); OR MUX_EN (bit 5) into each and write
   TX_DRV_LVL and TX_EMP_POST1_LVL of both TX blocks.
5. Mode: PD_CTL = PWRDN | AUX_PWRDN | PLL_PWRDN | DP_CLAMP_EN, plus LANE_0_1_PWRDN when 4 lanes or the Type-C orientation is
   reversed, plus LANE_2_3_PWRDN when 4 lanes or not reversed; DP_PHY MODE = 0x4c reversed, 0x5c normal.
6. V3 PHY configure: mode (5); TX0_TX1_LANE_CTL = TX2_TX3_LANE_CTL = 0x05; clocks (7); AUX_CFG2 = 0x04; CFG = 0x01, 0x05, 0x01, 0x09;
   COM RESETSM_CNTRL = 0x20; poll COM C_READY_STATUS bit 0 (500 µs steps, 10 ms); CFG = 0x19; poll DP_PHY STATUS bit 1; CFG =
   0x18, wait 2 ms, CFG = 0x19; poll STATUS bit 1.
7. Clocks (V3 helper, used by V3 to V6): VCO_DIV = 1 for RBR and HBR, 2 for HBR2, 0 for HBR3; link clock = rate * 100000 (the
   link symbol clock, rate/10); pixel source clock = link rate / 2 (RBR, HBR), / 4 (HBR2), / 6 (HBR3). V8: VCO_DIV = 4, 2, 4, 3
   for RBR, HBR, HBR2, HBR3; then CFG = 0x09, AUXLESS_SETUP_CYC = 0x04, AUXLESS_SILENCE_CYC = 0x08, LFPS_CYC = 0x08, LFPS_PERIOD =
   0x11, TSYNC_OVRD = 0x3e, TX2_TX3_LANE_CTL = TX0_TX1_LANE_CTL = 0x05, AUXLESS_CFG1 = 0x01, LFPS_PERIOD = 0x11, LN0_DRV_LVL =
   LN1_DRV_LVL = 0x1f.
8. V4/V5/V6 PHY configure: CFG_1 = 0x0f; mode (5); AUX_CFG1 = 0x13, AUX_CFG2 = 0xa4; lane controls 0x05; clocks; CFG = 0x01,
   0x05, 0x01, 0x09; RESETSM_CNTRL = 0x20; poll C_READY_STATUS bit 0, then COM CMN_STATUS bit 0 and bit 1; CFG = 0x19; poll
   DP_PHY STATUS bit 0 and bit 1. Then per orientation and lane count: 1 lane: bias0 `rev ? 0x3e : 0x15`, bias1 `rev ? 0x15 :
   0x3e`, drvr0 `rev ? 0x13 : 0x10`, drvr1 `rev ? 0x10 : 0x13`; 2 lanes: bias0 `rev ? 0x3f : 0x15`, bias1 `rev ? 0x15 : 0x3f`,
   drivers 0x10; 4 lanes: biases 0x3f, drivers 0x10 (V8: 0x34). Write them, CFG = 0x18, 2 ms, CFG = 0x19, poll STATUS bit 1;
   TX_POL_INV = 0x0a on both; TX_DRV_LVL = 0x27, TX_EMP_POST1_LVL = 0x20 on both. V8 instead: after the bias writes CFG = 0x08,
   100 µs, CFG = 0x09, 500 µs, poll STATUS bit 1, then TX_DRV_LVL = 0x00, TX_EMP_POST1_LVL = 0x2b.
9. Calibration (V3 only, called after AUX errors): cycle AUX_CFG1 through 0x13, 0x23, 0x1d (next value each call).
10. Power off: PD_CTL = PSR_PWRDN.

**eDP/DP PHY (`phy-qcom-edp.c`: SC7280, SC8180X, SC8280XP, SA8775P, X1E80100, Glymur).**

1. Init: supplies and clocks on; V8 only: COM CLK_FWD_CONFIG_1 = 0x3f; PD_CTL = PWRDN | AUX_PWRDN | PLL_PWRDN | DP_CLAMP_EN; COM
   BIAS_EN_CLKBUFLR_EN = 0x17 (V3/V4) or 0x1f (V6, V8); PD_CTL = PSR_PWRDN; wait 20 ms; PD_CTL = PWRDN | AUX_PWRDN | LANE_0_1_PWRDN |
   LANE_2_3_PWRDN | PLL_PWRDN | DP_CLAMP_EN; DP_PHY MODE = 0xfc; AUX_CFG0..12 from the configuration's array (AUX_CFG8 = 0xb7 when
   the PHY runs in DP rather than eDP mode); AUX_INTERRUPT_MASK = 0x1f; wait 20 ms.
2. Power on: PD_CTL as the last value of step 1, MODE = 0xfc, poll COM CMN_STATUS bit 7 (5 µs steps, 200 µs). LDO (TX LDO_CONFIG on
   TX0, and on TX1 only for more than 2 lanes, else 0): DP mode 0; eDP V3: 0x81 up to HBR, 0x41 above; V4: 0xc1 / 0x81; V6 and V8:
   0x51 / 0x91. TX0/TX1 LANE_MODE_1 = 0. Spread spectrum when requested (step 3). PLL (step 4).
3. SSC: SSC_EN_CENTER = 1, SSC_ADJ_PER1 = 0, SSC_PER1 = 0x36, SSC_PER2 = 0x01 (V8: 0x6b, 0x02), STEP_SIZE1/2_MODE0: V4 0x45/0x06
   (RBR, HBR, HBR3) or 0x5c/0x08 (HBR2); V6 0x92/0x01 or 0x18/0x02; V8 0x5b/0x02 for all rates.
4. PLL per link rate (DEC_START, DIV_FRAC_START2, DIV_FRAC_START3, LOCK_CMP1, LOCK_CMP2, HSCLK_SEL; V6/V8 also
   BIN_VCOCAL_CMP_CODE1/2):

   | Version | RBR | HBR | HBR2 | HBR3 |
   |---|---|---|---|---|
   | V3/V4 | 0x69, 0x80, 0x07, 0x6f, 0x08, 5 | 0x69, 0x80, 0x07, 0x0f, 0x0e, 3 | 0x8c, 0x00, 0x0a, 0x1f, 0x1c, 1 | 0x69, 0x80, 0x07, 0x2f, 0x2a, 0 |
   | V6 | 0x34, 0xc0, 0x0b, 0x37, 0x04, 5; 0x71, 0x0c | 0x34, 0xc0, 0x0b, 0x07, 0x07, 3; 0x71, 0x0c | 0x46, 0x00, 0x05, 0x0f, 0x0e, 1; 0x97, 0x10 | 0x34, 0xc0, 0x0b, 0x17, 0x15, 0; 0x71, 0x0c |
   | V8 | 0x34, 0xc0, 0x0b, 0x37, 0x04, 5; 0x71, 0x0c | 0x34, 0xc0, 0x0b, 0x07, 0x07, 3; 0x71, 0x0c | 0x4f, 0xa0, 0x01, 0x18, 0x15, 2; 0x14, 0x25 | same as HBR2 |

   Fixed writes, V3/V4: SVS_MODE_CLK_SEL 0x01, SYSCLK_EN_SEL 0x0b, SYS_CLK_CTRL 0x02, CLK_ENABLE1 0x0c, SYSCLK_BUF_ENABLE 0x06,
   CLK_SELECT 0x30, HSCLK_SEL, PLL_IVCO 0x0f, LOCK_CMP_EN 0x08, PLL_CCTRL_MODE0 0x36, PLL_RCTRL_MODE0 0x16, CP_CTRL_MODE0 0x06,
   DEC_START, DIV_FRAC_START1 0x00, START2, START3, CMN_CONFIG 0x02, INTEGLOOP_GAIN0 0x3f, GAIN1 0x00, VCO_TUNE_MAP 0x00,
   LOCK_CMP1, LOCK_CMP2, BG_TIMER 0x0a, CORECLK_DIV_MODE0 0x14, VCO_TUNE_CTRL 0x00, BIAS_EN_CLKBUFLR_EN 0x17, CORE_CLK_EN 0x0f,
   VCO_TUNE1_MODE0 0xa0, VCO_TUNE2_MODE0 0x03. V6: the same order with PLL_IVCO 0x07, HSCLK_SEL_1, CMN_CONFIG_1 0x12,
   PLL_CORE_CLK_DIV_MODE0 0x14, PLL_BIAS_EN_CLK_BUFLR_EN 0x1f, then BIN_VCOCAL_CMP_CODE1/2. V8: SYSCLK_EN_SEL 0x3b, PLL_IVCO
   0x07, LOCK_CMP_EN 0x00, CMN_CONFIG_1 0x96, CORECLK_DIV_MODE0 0x0a, BIAS_EN_CLKBUFLR_EN 0x1f, CORE_CLK_EN 0x00, VCO_TUNE2_MODE0
   0x01, then the two VCO-calibration codes. Offsets for each version are in the QMP COM headers (V4, V6 and DP V8 COM layouts).
5. TX0_TX1_LANE_CTL = TX2_TX3_LANE_CTL = 0x05. Each TX block: TRANSCEIVER_BIAS_EN 0x03, CLKBUF_ENABLE 0x0f, RESET_TSYNC_EN 0x03,
   TRAN_DRVR_EMP_EN 0x01, TX_BAND 0x04.
6. VCO_DIV from the configuration's array (V4 set: 1, 1, 2, 0 for RBR, HBR, HBR2, HBR3; V8 set: 0, 0, 2, 1); pixel source = link
   rate / 2, / 2, / 4, / 6.
7. CFG = 0x01, 0x05, 0x01, 0x09; COM RESETSM_CNTRL = 0x20, poll C_READY_STATUS bit 0 (500 µs steps, 10 ms); CFG = 0x19.
8. Each TX block: HIGHZ_DRVR_EN 0x1f then 0x04, TX_POL_INV 0, TX_DRV_LVL_OFFSET 0x10, RES_CODE_LANE_OFFSET_TX0 and _TX1 0x11,
   TX_EMP_POST1_LVL 0x10, TX_DRV_LVL 0x1f.
9. Lane count: 1 lane: bias0 0x01, bias1 0x00, drvr0 0x06, drvr1 0x07, CFG_1 = 0x1; 2 lanes: 0x03, 0x00, 0x04, 0x07, 0x3; 4 lanes:
   0x03, 0x03, 0x04, 0x04, 0xf. Write HIGHZ_DRVR_EN / TRANSCEIVER_BIAS_EN, DP_PHY CFG_1; CFG = 0x18, wait 100..1000 µs, CFG = 0x19;
   poll DP_PHY STATUS bit 1 (500 µs steps, 10 ms). Set the link clock (rate * 100000) and pixel clock.
10. Voltage levels (at every training adjustment): LDO as in step 2, then TX_DRV_LVL and TX_EMP_POST1_LVL of both TX blocks from
    the eDP or DP tables of the configuration (no MUX_EN bit on this PHY); 0xff in either table fails.
11. Power off: PD_CTL = PSR_PWRDN.

### 15.9 Resets

- CTL_SW_RESET: write 1, poll bit 0 clear for up to 2 ms; used to recover from errors before reusing a CTL.
- DSI host: software reset as in 7.6 step 6, also after an MDP FIFO underflow error.
- DSI PHY: PHY_RESET pulse (1 ms asserted, 100 µs settle).
- DP: AHB SW_RESET pulse (1 ms); PHY_CTRL reset (1 ms); AUX_CTRL RESET (1 ms).
- HDMI: PHY_CTRL SW_RESET and SW_RESET_PLL with polarity bits, 100 ms.
- VBIF: per-client halt (5.14) before changing limits.

### 15.10 Thermal

The display has no thermal sensors of its own. Clock and bandwidth reduction under thermal pressure goes through the OPP tables and
interconnect votes.

## 16. Quirks and workarounds

- DSI 6G register offsets are shifted by 4 bytes compared with v2; only the version register is at 0.
- DSI VID_CFG1 is written 0 by Linux; this equals the RGB colour order (swap code 0), so it is only wrong for panels wired in
  another order, which downstream supports through the device tree (12.4).
- DSI hosts >= 1.2 need BLOCK_DMA_WITHIN_FRAME so that command DMA does not collide with frame transfers.
- DSI MDP FIFO underflow leaves the host stuck until a software reset.
- DSI 7 nm V4_0 (SM8150) uses fixed clock inverter 0x28, IFILT 0x22 and different lane TX_DCTRL values; no PERF_OPTIMIZE.
- MSM8998 10 nm PHY uses older timing values ("old timings" quirk: lane 3 TX_DCTRL 0x02).
- DPU 8.x INTF tear check supports only GPIO TE sources and watchdog timer 0.
- SC8180X needs MDP_DP_PHY_INTF_SEL because it has fewer DP controllers than PHYs.
- DPU 4 and 5: HDMI_DP_CORE_SELECT must be set for DP audio.
- DP widebus: front porches are folded into the back porches and the horizontal timings halved for the DPU INTF.
- DP AUX: I2C_DEFER together with DONE is a NACK; every fifth native-AUX failure needs a PHY recalibration.
- MDP4 needs the LUT clock from revision 2, and fetch configuration depends on the core clock below 90 MHz.
- MDP5 cursor flush on SoCs without a cursor flush bit becomes an LM flush.
- Bootloader splash: timing engines must be stopped before the IOMMU is attached.
- QSEED3 version detection in Linux compares the catalog version encoding against register encodings; read the scaler
  HW_VERSION register instead, as downstream does (5.7).
- MDP4 maximum core clock differs per SoC (266.667 MHz on APQ8064, 200 MHz on MSM8960, MSM8960AB, MSM8930 and MSM8x60 by the
  Android board files; 4.3 clock table).
- HDMI 8960 PLL: Linux's lock poll gives up after about nine reads and reports success; its disable writes bits that are not
  the PLL power fields (15.7).

## 17. Kernel-to-user interface

The display is exposed through DRM KMS (planes, CRTCs, encoders, connectors) with atomic modesetting. Device-specific facts a driver
for another OS needs to mirror:

- Plane formats: those of the Formats companion; UBWC formats use the `DRM_FORMAT_MOD_QCOM_COMPRESSED` modifier, tiled ones
  `DRM_FORMAT_MOD_QCOM_TILED3`.
- Plane properties: zpos, alpha, pixel blend mode (none, premultiplied, coverage), rotation (0, 180 by flips; 90 for pipes with inline
  rotation and UBWC NV12 only).
- CRTC colour management: CTM (PCC) and gamma LUT (GC) when a DSPP is available.
- Cursor: up to 512x512.
- Writeback connector on SoCs with a WB block.
- DSI panels are described by device tree panel drivers (mode, lanes, burst/sync mode, DSC parameters); DP and HDMI read EDID.

## 18. Implementation checklist

1. MDSS wrapper: clocks, interconnect, UBWC static registers, chained interrupt controller.
2. DPU catalog import (Catalog companion) and block address map.
3. DPU interrupt core (three register sets) and vsync/underrun handling.
4. CTL programming: active registers, blend stages (both encodings), flush and start.
5. SSPP: formats (Formats companion), addresses and strides, UBWC static control, pixel extension, QSEED3/4 default scaler, CSC,
   QoS/CDP, multirect.
6. LM blending, border colour, DSPP PCC and gamma (optional).
7. INTF timing engine (video), programmable fetch, tear check (command), watchdog timers.
8. VBIF OT limits, QoS remap, memory types.
9. Resource manager (mixer pairs, DSC parity, MERGE_3D).
10. Performance: core clock and bandwidth votes.
11. DSI host: version detection, clocks, timing, video and command modes, command DMA, reads, error recovery.
12. DSI PHY + PLL for the target SoC (7 nm family covers SM8150 and later).
13. DP: AUX, HPD, link training with fallback, TU and M/N, stream enable, audio (optional); the QMP combo or eDP PHY (15.8, DpPhy
    companion); MST (12.7.6) and DSC over DP (12.7.7) when wanted.
14. HDMI (older SoCs): HPD, DDC, timing, infoframes, PHY/PLL for the SoC (15.7, HdmiPll companion, Algorithms 3), HDCP 1.x
    (12.5.1, optional).
15. MDP5 or MDP4 only if pre-DPU SoCs are targeted.
16. Verification: compare register dumps against Linux on the same panel, CRC (MISR) checks, underrun counters.
    MISR (frame CRC) on an LM (MISR_CTRL 0x310, input select 0) or an INTF (MISR_CTRL 0x180, input select 1): write MISR_CTRL =
    bit 10 (clear status and old signature), a write barrier, then MISR_CTRL = bit 31 (free run) | bit 8 (enable) | input_sel << 24 |
    1 (frame count). To read: if MISR_CTRL bit 8 is clear there is no data; if bit 9 (status, signature valid) is clear the
    signature is not ready yet; otherwise read MISR_SIGNATURE (LM 0x314, INTF 0x184) once per frame.

## 19. Open gaps

Each remaining gap is classified below. Searched for each: mainline Linux 21eda3ea (`drivers/gpu/drm/msm`,
`drivers/phy/qualcomm`, `drivers/clk`, the DRM DP helpers, i915 and nouveau for generic DP behaviour), the downstream display
drivers (SRC1, SRC2), the msm 3.4 board and clock files (LineageOS cm-14.1 tree), and the other trees under the reference directory.

### No public source

- QSEED3/3LITE coefficient LUT contents and detail-enhancer values. The LUT layout and loading procedure are known (5.7), but the
  values come from Qualcomm's closed user-space colour library; no open source carries them. Linux never loads LUTs and relies on
  the reset contents, which is a working fallback. To settle: read back the LUT region (scaler + 0x100 onwards) after reset on an
  SDM845 or SM8250 and compare it with a bilinear kernel, or capture the table from a running Android system (register dump
  through the downstream debugfs).
- HDCP 2.2. Both downstream drivers hand the protocol to a TrustZone application (12.5.1); there is no register-level
  description. It can only be implemented through the vendor secure application.
- WB registers that neither driver writes (DITHER_BITDEPTH, MATRIX_ROW0..3, the two downscaler registers, N16_INIT_PHASE, the WB
  CSC; 5.13): their field layouts are in no source read. Writeback works without them. To settle: read their reset values on
  SM8250 and compare with a later downstream release if one documents them.
- DP on `qcom,hawi-qmp-usb3-dp-phy` (DpPhy section 1): Linux 21eda3ea has only the USB tables for this PHY, and no source read
  has its DP serdes, TX, swing or AUX values. The sub-block offsets are known (DpPhy 6.1).

### Hardware-internal, not needed by the driver

- CREQ LUT meaning (15.2). Both drivers only write the catalog value selected by fill level; how the hardware indexes the 4-bit
  entries is internal to the fetch arbiter. A driver that writes the catalog values as described needs nothing more.

### Needs a hardware test

The sources document an expected behaviour for these, but only a run on the hardware can confirm it.

- General: no sequence or value in this document has been run; all come from reading Linux 21eda3ea and the downstream drivers.
  First check: compare register dumps against Linux on the same panel, and use the MISR checks of section 18 item 16.
- PCC negative coefficients (5.15). Downstream masks v1.7 coefficients to 18 bits and Linux drops the sign; two's-complement S2.15
  in the 18-bit field is presumed. Test: on an SDM845 with DSPP, program a CTM with -0.5 in one off-diagonal entry, read the frame
  CRC (MISR) and compare with a reference image; a match for two's complement confirms it, a match for sign-magnitude means bit 17
  is a sign bit.
- QSEED2 non-zero pixel extension (5.6.3). The downstream algorithm is transcribed; Linux always writes zero extension. Test on
  MDP5 (MSM8916 or MSM8996): upscale a YUV plane 2x with the downstream values and compare edge columns against zero extension;
  correct values remove the edge artefacts.
- Linear surface alignment (9.2). Neither driver enforces an address or pitch alignment. Test on SDM845: scan out a linear
  ARGB8888 surface with a pitch of `width * 4 + 4` and a base address offset by 4, 16 and 32 bytes; corruption or a fetch error
  interrupt at an offset means the hardware needs that alignment.
- DSI 7 nm family C-PHY (15.4, Algorithms 1.5). Linux and downstream agree on every value, but Linux marks the path incomplete.
  Test on an SM8250 or SM8450 board with a C-PHY panel: check that CMN_PHY_STATUS reaches ready and the panel shows an image.
- DSI v4 timing rounding of the clk_post and clk_pre minimums (Algorithms 1.4). Linux rounds these up and downstream truncates;
  the other parameters agree. Test at a rate where they differ (compute both) on SM8150 or later; both should work, and a failure
  of one shows which bound the hardware needs.
- HDMI DDC SCL rate (13.3). The reference count is cycles per microsecond, but how DDC_SPEED threshold 2 and prescale 10 give
  the SCL frequency is undocumented. Test: measure SCL with a scope on an MSM8974 or MSM8996 HDMI port during an EDID read; about
  100 kHz is expected. Repeat with REFTIMER 19 to see whether Linux's value of 27 is wrong on 19.2 MHz SoCs.
- HDMI 8960 PLL power-down (15.7). Linux's disable writes bits 5 and 7 of the PLL PWRDN_B register, which are not its PD_PLL (bit
  1) and PLL_PWRDN_B (bit 3) fields. Test on APQ8064: after disable read PLL STATUS0.PLL_LOCK; if it stays set, write PD_PLL = 1
  and PLL_PWRDN_B = 0 and confirm the lock drops and the PHY current falls.
- DSI 10 nm rescode offsets and LDO level (15.5). These are board-specific device-tree inputs; defaults are offset 0 and 400 mV.
  Test per board: take the values from that board's device tree (Linux properties `qcom,phy-rescode-offset-top`,
  `qcom,phy-rescode-offset-bot`, `qcom,phy-drive-ldo-level`) and check the eye or the panel's error counters.
- DP LTTPR transparent versus non-transparent mode (12.7.3). Mainline trains repeaters in non-transparent mode, downstream sets
  transparent mode; both follow the DP rules and nothing says which the Qualcomm PHY handles better with real repeaters. Test on
  SC7180 or SM8250 with a repeater cable in both modes.
- DP MST and DSC over DP (12.7.6, 12.7.7) are transcribed from the downstream driver only; mainline Linux has no MST or DP DSC
  path to compare with. Test on SM8250 or later with an MST hub and a DSC-capable monitor: ACT completes (DP_MST_ACT reads 0) and
  the monitor reports no DSC decode errors.
- HDCP 1.x (12.5.1) is from Linux only; test on an MSM8974/APQ8084 board with an HDCP sink: HDCP_LINK0_STATUS shows RI_MATCHES and
  the sink reports encryption.
