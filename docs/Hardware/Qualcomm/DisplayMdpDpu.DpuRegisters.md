# Qualcomm display: DPU register offsets

Register offsets and constants of the DPU (MDP 1.7 and later) blocks, extracted from the Linux driver sources (commit 21eda3ea). Offsets are relative to the base of the block instance given in DisplayMdpDpu.Catalog.md (the TOP block is at MDP base + 0). Function-like entries give the address formula for indexed registers. Field layouts are described in DisplayMdpDpu.md.

## MDSS wrapper (`msm_mdss.c`)

| Name | Value |
|---|---|
| `MIN_IB_BW` | `400000000UL` |
| `MDSS_HW_VER(major, minor, step)` | `((((major) & 0xf) << 28) \| (((minor) & 0xfff) << 16) \| ((step) & 0xffff))` |
| `MDP5_MDSS_NUM_CLOCKS` | `3` |

## TOP register map (MDP_TOP) (`disp/dpu1/dpu_hwio.h`)

| Name | Value |
|---|---|
| `DISP_INTF_SEL` | `0x004` |
| `INTR_EN` | `0x010` |
| `INTR_STATUS` | `0x014` |
| `INTR_CLEAR` | `0x018` |
| `INTR2_EN` | `0x008` |
| `INTR2_STATUS` | `0x00c` |
| `SSPP_SPARE` | `0x028` |
| `INTR2_CLEAR` | `0x02c` |
| `HIST_INTR_EN` | `0x01c` |
| `HIST_INTR_STATUS` | `0x020` |
| `HIST_INTR_CLEAR` | `0x024` |
| `SPLIT_DISPLAY_EN` | `0x2F4` |
| `SPLIT_DISPLAY_UPPER_PIPE_CTRL` | `0x2F8` |
| `DSPP_IGC_COLOR0_RAM_LUTN` | `0x300` |
| `DSPP_IGC_COLOR1_RAM_LUTN` | `0x304` |
| `DSPP_IGC_COLOR2_RAM_LUTN` | `0x308` |
| `DANGER_STATUS` | `0x360` |
| `SAFE_STATUS` | `0x364` |
| `HW_EVENTS_CTL` | `0x37C` |
| `MDP_WD_TIMER_0_CTL` | `0x380` |
| `MDP_WD_TIMER_0_CTL2` | `0x384` |
| `MDP_WD_TIMER_0_LOAD_VALUE` | `0x388` |
| `MDP_WD_TIMER_1_CTL` | `0x390` |
| `MDP_WD_TIMER_1_CTL2` | `0x394` |
| `MDP_WD_TIMER_1_LOAD_VALUE` | `0x398` |
| `CLK_CTRL3` | `0x3A8` |
| `CLK_STATUS3` | `0x3AC` |
| `CLK_CTRL4` | `0x3B0` |
| `CLK_STATUS4` | `0x3B4` |
| `CLK_CTRL5` | `0x3B8` |
| `CLK_STATUS5` | `0x3BC` |
| `CLK_CTRL7` | `0x3D0` |
| `CLK_STATUS7` | `0x3D4` |
| `SPLIT_DISPLAY_LOWER_PIPE_CTRL` | `0x3F0` |
| `SPLIT_DISPLAY_TE_LINE_INTERVAL` | `0x3F4` |
| `INTF_SW_RESET_MASK` | `0x3FC` |
| `HDMI_DP_CORE_SELECT` | `0x408` |
| `MDP_OUT_CTL_0` | `0x410` |
| `MDP_VSYNC_SEL` | `0x414` |
| `MDP_WD_TIMER_2_CTL` | `0x420` |
| `MDP_WD_TIMER_2_CTL2` | `0x424` |
| `MDP_WD_TIMER_2_LOAD_VALUE` | `0x428` |
| `MDP_WD_TIMER_3_CTL` | `0x430` |
| `MDP_WD_TIMER_3_CTL2` | `0x434` |
| `MDP_WD_TIMER_3_LOAD_VALUE` | `0x438` |
| `MDP_WD_TIMER_4_CTL` | `0x440` |
| `MDP_WD_TIMER_4_CTL2` | `0x444` |
| `MDP_WD_TIMER_4_LOAD_VALUE` | `0x448` |
| `DCE_SEL` | `0x450` |
| `MDP_DP_PHY_INTF_SEL` | `0x460` |
| `MDP_DP_PHY_INTF_SEL_INTF0` | `GENMASK(2, 0)` |
| `MDP_DP_PHY_INTF_SEL_INTF1` | `GENMASK(5, 3)` |
| `MDP_DP_PHY_INTF_SEL_PHY0` | `GENMASK(8, 6)` |
| `MDP_DP_PHY_INTF_SEL_PHY1` | `GENMASK(11, 9)` |
| `MDP_DP_PHY_INTF_SEL_PHY2` | `GENMASK(14, 12)` |
| `MDP_PERIPH_TOP0` | `MDP_WD_TIMER_0_CTL` |
| `MDP_PERIPH_TOP0_END` | `CLK_CTRL3` |

## TOP (MDP_TOP) (`disp/dpu1/dpu_hw_top.c`)

| Name | Value |
|---|---|
| `FLD_SPLIT_DISPLAY_CMD` | `BIT(1)` |
| `FLD_SMART_PANEL_FREE_RUN` | `BIT(2)` |
| `FLD_INTF_1_SW_TRG_MUX` | `BIT(4)` |
| `FLD_INTF_2_SW_TRG_MUX` | `BIT(8)` |
| `FLD_TE_LINE_INTER_WATERLEVEL_MASK` | `0xFFFF` |
| `TRAFFIC_SHAPER_EN` | `BIT(31)` |
| `TRAFFIC_SHAPER_RD_CLIENT(num)` | `(0x030 + (num * 4))` |
| `TRAFFIC_SHAPER_WR_CLIENT(num)` | `(0x060 + (num * 4))` |
| `TRAFFIC_SHAPER_FIXPOINT_FACTOR` | `4` |

## CTL (`disp/dpu1/dpu_hw_ctl.c`)

| Name | Value |
|---|---|
| `CTL_LAYER(lm)` | `(((lm) == LM_5) ? (0x024) : (((lm) - LM_0) * 0x004))` |
| `CTL_LAYER_EXT(lm)` | `(0x40 + (((lm) - LM_0) * 0x004))` |
| `CTL_LAYER_EXT2(lm)` | `(0x70 + (((lm) - LM_0) * 0x004))` |
| `CTL_LAYER_EXT3(lm)` | `(0xA0 + (((lm) - LM_0) * 0x004))` |
| `CTL_LAYER_EXT4(lm)` | `(0xB8 + (((lm) - LM_0) * 0x004))` |
| `CTL_TOP` | `0x014` |
| `CTL_FLUSH` | `0x018` |
| `CTL_START` | `0x01C` |
| `CTL_PREPARE` | `0x0d0` |
| `CTL_SW_RESET` | `0x030` |
| `CTL_LAYER_EXTN_OFFSET` | `0x40` |
| `CTL_MERGE_3D_ACTIVE` | `0x0E4` |
| `CTL_DSC_ACTIVE` | `0x0E8` |
| `CTL_WB_ACTIVE` | `0x0EC` |
| `CTL_CWB_ACTIVE` | `0x0F0` |
| `CTL_INTF_ACTIVE` | `0x0F4` |
| `CTL_CDM_ACTIVE` | `0x0F8` |
| `CTL_FETCH_PIPE_ACTIVE` | `0x0FC` |
| `CTL_MERGE_3D_FLUSH` | `0x100` |
| `CTL_DSC_FLUSH` | `0x104` |
| `CTL_WB_FLUSH` | `0x108` |
| `CTL_CWB_FLUSH` | `0x10C` |
| `CTL_INTF_FLUSH` | `0x110` |
| `CTL_CDM_FLUSH` | `0x114` |
| `CTL_PERIPH_FLUSH` | `0x128` |
| `CTL_PIPE_ACTIVE` | `0x12c` |
| `CTL_LAYER_ACTIVE` | `0x130` |
| `CTL_INTF_MASTER` | `0x134` |
| `CTL_DSPP_n_FLUSH(n)` | `((0x13C) + ((n) * 4))` |
| `CTL_MIXER_BORDER_OUT` | `BIT(24)` |
| `CTL_FLUSH_MASK_CTL` | `BIT(17)` |
| `DPU_REG_RESET_TIMEOUT_US` | `2000` |
| `MERGE_3D_IDX` | `23` |
| `DSC_IDX` | `22` |
| `CDM_IDX` | `26` |
| `PERIPH_IDX` | `30` |
| `INTF_IDX` | `31` |
| `WB_IDX` | `16` |
| `CWB_IDX` | `28` |
| `DSPP_IDX` | `29` |
| `CTL_INVALID_BIT` | `0xffff` |
| `CTL_DEFAULT_GROUP_ID` | `0xf` |

## SSPP (up to DPU 12) (`disp/dpu1/dpu_hw_sspp.c`)

| Name | Value |
|---|---|
| `DPU_FETCH_CONFIG_RESET_VALUE` | `0x00000087` |
| `SSPP_SRC_SIZE` | `0x00` |
| `SSPP_SRC_XY` | `0x08` |
| `SSPP_OUT_SIZE` | `0x0c` |
| `SSPP_OUT_XY` | `0x10` |
| `SSPP_SRC0_ADDR` | `0x14` |
| `SSPP_SRC1_ADDR` | `0x18` |
| `SSPP_SRC2_ADDR` | `0x1C` |
| `SSPP_SRC3_ADDR` | `0x20` |
| `SSPP_SRC_YSTRIDE0` | `0x24` |
| `SSPP_SRC_YSTRIDE1` | `0x28` |
| `SSPP_SRC_FORMAT` | `0x30` |
| `SSPP_SRC_UNPACK_PATTERN` | `0x34` |
| `SSPP_SRC_OP_MODE` | `0x38` |
| `SSPP_SRC_CONSTANT_COLOR` | `0x3c` |
| `SSPP_EXCL_REC_CTL` | `0x40` |
| `SSPP_UBWC_STATIC_CTRL` | `0x44` |
| `SSPP_FETCH_CONFIG` | `0x48` |
| `SSPP_DANGER_LUT` | `0x60` |
| `SSPP_SAFE_LUT` | `0x64` |
| `SSPP_CREQ_LUT` | `0x68` |
| `SSPP_QOS_CTRL` | `0x6C` |
| `SSPP_SRC_ADDR_SW_STATUS` | `0x70` |
| `SSPP_CREQ_LUT_0` | `0x74` |
| `SSPP_CREQ_LUT_1` | `0x78` |
| `SSPP_DECIMATION_CONFIG` | `0xB4` |
| `SSPP_SW_PIX_EXT_C0_LR` | `0x100` |
| `SSPP_SW_PIX_EXT_C0_TB` | `0x104` |
| `SSPP_SW_PIX_EXT_C0_REQ_PIXELS` | `0x108` |
| `SSPP_SW_PIX_EXT_C1C2_LR` | `0x110` |
| `SSPP_SW_PIX_EXT_C1C2_TB` | `0x114` |
| `SSPP_SW_PIX_EXT_C1C2_REQ_PIXELS` | `0x118` |
| `SSPP_SW_PIX_EXT_C3_LR` | `0x120` |
| `SSPP_SW_PIX_EXT_C3_TB` | `0x124` |
| `SSPP_SW_PIX_EXT_C3_REQ_PIXELS` | `0x128` |
| `SSPP_TRAFFIC_SHAPER` | `0x130` |
| `SSPP_CDP_CNTL` | `0x134` |
| `SSPP_UBWC_ERROR_STATUS` | `0x138` |
| `SSPP_CDP_CNTL_REC1` | `0x13c` |
| `SSPP_TRAFFIC_SHAPER_PREFILL` | `0x150` |
| `SSPP_TRAFFIC_SHAPER_REC1_PREFILL` | `0x154` |
| `SSPP_TRAFFIC_SHAPER_REC1` | `0x158` |
| `SSPP_OUT_SIZE_REC1` | `0x160` |
| `SSPP_OUT_XY_REC1` | `0x164` |
| `SSPP_SRC_XY_REC1` | `0x168` |
| `SSPP_SRC_SIZE_REC1` | `0x16C` |
| `SSPP_MULTIRECT_OPMODE` | `0x170` |
| `SSPP_SRC_FORMAT_REC1` | `0x174` |
| `SSPP_SRC_UNPACK_PATTERN_REC1` | `0x178` |
| `SSPP_SRC_OP_MODE_REC1` | `0x17C` |
| `SSPP_SRC_CONSTANT_COLOR_REC1` | `0x180` |
| `SSPP_EXCL_REC_SIZE_REC1` | `0x184` |
| `SSPP_EXCL_REC_XY_REC1` | `0x188` |
| `SSPP_EXCL_REC_SIZE` | `0x1B4` |
| `SSPP_EXCL_REC_XY` | `0x1B8` |
| `SSPP_UBWC_STATIC_CTRL_REC1` | `0x1c0` |
| `SSPP_UBWC_ERROR_STATUS_REC1` | `0x1c8` |
| `SSPP_CLK_CTRL` | `0x330` |
| `MDSS_MDP_OP_DEINTERLACE` | `BIT(22)` |
| `MDSS_MDP_OP_DEINTERLACE_ODD` | `BIT(23)` |
| `MDSS_MDP_OP_IGC_ROM_1` | `BIT(18)` |
| `MDSS_MDP_OP_IGC_ROM_0` | `BIT(17)` |
| `MDSS_MDP_OP_IGC_EN` | `BIT(16)` |
| `MDSS_MDP_OP_FLIP_UD` | `BIT(14)` |
| `MDSS_MDP_OP_FLIP_LR` | `BIT(13)` |
| `MDSS_MDP_OP_BWC_EN` | `BIT(0)` |
| `MDSS_MDP_OP_PE_OVERRIDE` | `BIT(31)` |
| `MDSS_MDP_OP_BWC_LOSSLESS` | `(0 << 1)` |
| `MDSS_MDP_OP_BWC_Q_HIGH` | `(1 << 1)` |
| `MDSS_MDP_OP_BWC_Q_MED` | `(2 << 1)` |
| `SSPP_QOS_CTRL_VBLANK_EN` | `BIT(16)` |
| `SSPP_QOS_CTRL_DANGER_SAFE_EN` | `BIT(0)` |
| `SSPP_QOS_CTRL_DANGER_VBLANK_MASK` | `0x3` |
| `SSPP_QOS_CTRL_DANGER_VBLANK_OFF` | `4` |
| `SSPP_QOS_CTRL_CREQ_VBLANK_MASK` | `0x3` |
| `SSPP_QOS_CTRL_CREQ_VBLANK_OFF` | `20` |
| `SSPP_VIG_OP_MODE` | `0x0` |
| `SCALE_CONFIG` | `0x04` |
| `COMP0_3_PHASE_STEP_X` | `0x10` |
| `COMP0_3_PHASE_STEP_Y` | `0x14` |
| `COMP1_2_PHASE_STEP_X` | `0x18` |
| `COMP1_2_PHASE_STEP_Y` | `0x1c` |
| `COMP0_3_INIT_PHASE_X` | `0x20` |
| `COMP0_3_INIT_PHASE_Y` | `0x24` |
| `COMP1_2_INIT_PHASE_X` | `0x28` |
| `COMP1_2_INIT_PHASE_Y` | `0x2C` |
| `VIG_0_QSEED2_SHARP` | `0x30` |
| `SSPP_TRAFFIC_SHAPER_BPC_MAX` | `0xFF` |
| `VIG_OP_CSC_DST_DATAFMT` | `BIT(19)` |
| `VIG_OP_CSC_SRC_DATAFMT` | `BIT(18)` |
| `VIG_OP_CSC_EN` | `BIT(17)` |
| `VIG_OP_MEM_PROT_CONT` | `BIT(15)` |
| `VIG_OP_MEM_PROT_VAL` | `BIT(14)` |
| `VIG_OP_MEM_PROT_SAT` | `BIT(13)` |
| `VIG_OP_MEM_PROT_HUE` | `BIT(12)` |
| `VIG_OP_HIST` | `BIT(8)` |
| `VIG_OP_SKY_COL` | `BIT(7)` |
| `VIG_OP_FOIL` | `BIT(6)` |
| `VIG_OP_SKIN_COL` | `BIT(5)` |
| `VIG_OP_PA_EN` | `BIT(4)` |
| `VIG_OP_PA_SAT_ZERO_EXP` | `BIT(2)` |
| `VIG_OP_MEM_PROT_BLEND` | `BIT(1)` |
| `SSPP_VIG_CSC_10_OP_MODE` | `0x0` |
| `VIG_CSC_10_SRC_DATAFMT` | `BIT(1)` |
| `VIG_CSC_10_EN` | `BIT(0)` |
| `CSC_10BIT_OFFSET` | `4` |
| `TS_CLK` | `19200000` |

## SSPP (DPU 13 split layout) (`disp/dpu1/dpu_hw_sspp_v13.c`)

| Name | Value |
|---|---|
| `SSPP_CMN_CLK_CTRL` | `0x0` |
| `SSPP_CMN_CLK_STATUS` | `0x4` |
| `SSPP_CMN_MULTI_REC_OP_MODE` | `0x10` |
| `SSPP_CMN_ADDR_CONFIG` | `0x14` |
| `SSPP_CMN_CAC_CTRL` | `0x20` |
| `SSPP_CMN_SYS_CACHE_MODE` | `0x24` |
| `SSPP_CMN_QOS_CTRL` | `0x28` |
| `SSPP_CMN_FILL_LEVEL_SCALE` | `0x3c` |
| `SSPP_CMN_FILL_LEVELS` | `0x40` |
| `SSPP_CMN_STATUS` | `0x44` |
| `SSPP_CMN_FETCH_DMA_RD_OTS` | `0x48` |
| `SSPP_CMN_FETCH_DTB_WR_PLANE0` | `0x4c` |
| `SSPP_CMN_FETCH_DTB_WR_PLANE1` | `0x50` |
| `SSPP_CMN_FETCH_DTB_WR_PLANE2` | `0x54` |
| `SSPP_CMN_DTB_UNPACK_RD_PLANE0` | `0x58` |
| `SSPP_CMN_DTB_UNPACK_RD_PLANE1` | `0x5c` |
| `SSPP_CMN_DTB_UNPACK_RD_PLANE2` | `0x60` |
| `SSPP_CMN_UNPACK_LINE_COUNT` | `0x64` |
| `SSPP_CMN_TPG_CONTROL` | `0x68` |
| `SSPP_CMN_TPG_CONFIG` | `0x6c` |
| `SSPP_CMN_TPG_COMPONENT_LIMITS` | `0x70` |
| `SSPP_CMN_TPG_RECTANGLE` | `0x74` |
| `SSPP_CMN_TPG_BLACK_WHITE_PATTERN_FRAMES` | `0x78` |
| `SSPP_CMN_TPG_RGB_MAPPING` | `0x7c` |
| `SSPP_CMN_TPG_PATTERN_GEN_INIT_VAL` | `0x80` |
| `SSPP_REC_SRC_FORMAT` | `0x0` |
| `SSPP_REC_SRC_UNPACK_PATTERN` | `0x4` |
| `SSPP_REC_SRC_OP_MODE` | `0x8` |
| `SSPP_REC_SRC_CONSTANT_COLOR` | `0xc` |
| `SSPP_REC_SRC_IMG_SIZE` | `0x10` |
| `SSPP_REC_SRC_SIZE` | `0x14` |
| `SSPP_REC_SRC_XY` | `0x18` |
| `SSPP_REC_OUT_SIZE` | `0x1c` |
| `SSPP_REC_OUT_XY` | `0x20` |
| `SSPP_REC_SW_PIX_EXT_LR` | `0x24` |
| `SSPP_REC_SW_PIX_EXT_TB` | `0x28` |
| `SSPP_REC_SRC_SIZE_ODX` | `0x30` |
| `SSPP_REC_SRC_XY_ODX` | `0x34` |
| `SSPP_REC_OUT_SIZE_ODX` | `0x38` |
| `SSPP_REC_OUT_XY_ODX` | `0x3c` |
| `SSPP_REC_SW_PIX_EXT_LR_ODX` | `0x40` |
| `SSPP_REC_SW_PIX_EXT_TB_ODX` | `0x44` |
| `SSPP_REC_PRE_DOWN_SCALE` | `0x48` |
| `SSPP_REC_SRC0_ADDR` | `0x4c` |
| `SSPP_REC_SRC1_ADDR` | `0x50` |
| `SSPP_REC_SRC2_ADDR` | `0x54` |
| `SSPP_REC_SRC3_ADDR` | `0x58` |
| `SSPP_REC_SRC_YSTRIDE0` | `0x5c` |
| `SSPP_REC_SRC_YSTRIDE1` | `0x60` |
| `SSPP_REC_CURRENT_SRC0_ADDR` | `0x64` |
| `SSPP_REC_CURRENT_SRC1_ADDR` | `0x68` |
| `SSPP_REC_CURRENT_SRC2_ADDR` | `0x6c` |
| `SSPP_REC_CURRENT_SRC3_ADDR` | `0x70` |
| `SSPP_REC_SRC_ADDR_SW_STATUS` | `0x74` |
| `SSPP_REC_CDP_CNTL` | `0x78` |
| `SSPP_REC_TRAFFIC_SHAPER` | `0x7c` |
| `SSPP_REC_TRAFFIC_SHAPER_PREFILL` | `0x80` |
| `SSPP_REC_PD_MEM_ALLOC` | `0x84` |
| `SSPP_REC_QOS_CLAMP` | `0x88` |
| `SSPP_REC_UIDLE_CTRL_VALUE` | `0x8c` |
| `SSPP_REC_UBWC_STATIC_CTRL` | `0x90` |
| `SSPP_REC_UBWC_STATIC_CTRL_OVERRIDE` | `0x94` |
| `SSPP_REC_UBWC_STATS_ROI` | `0x98` |
| `SSPP_REC_UBWC_STATS_WORST_TILE_ROW_BW_ROI0` | `0x9c` |
| `SSPP_REC_UBWC_STATS_TOTAL_BW_ROI0` | `0xa0` |
| `SSPP_REC_UBWC_STATS_WORST_TILE_ROW_BW_ROI1` | `0xa4` |
| `SSPP_REC_UBWC_STATS_TOTAL_BW_ROI1` | `0xa8` |
| `SSPP_REC_UBWC_STATS_WORST_TILE_ROW_BW_ROI2` | `0xac` |
| `SSPP_REC_UBWC_STATS_TOTAL_BW_ROI2` | `0xb0` |
| `SSPP_REC_EXCL_REC_CTRL` | `0xb4` |
| `SSPP_REC_EXCL_REC_SIZE` | `0xb8` |
| `SSPP_REC_EXCL_REC_XY` | `0xbc` |
| `SSPP_REC_LINE_INSERTION_CTRL` | `0xc0` |
| `SSPP_REC_LINE_INSERTION_OUT_SIZE` | `0xc4` |
| `SSPP_REC_FETCH_PIPE_ACTIVE` | `0xc8` |
| `SSPP_REC_META_ERROR_STATUS` | `0xcc` |
| `SSPP_REC_UBWC_ERROR_STATUS` | `0xd0` |
| `SSPP_REC_FLUSH_CTRL` | `0xd4` |
| `SSPP_REC_INTR_EN` | `0xd8` |
| `SSPP_REC_INTR_STATUS` | `0xdc` |
| `SSPP_REC_INTR_CLEAR` | `0xe0` |
| `SSPP_REC_HSYNC_STATUS` | `0xe4` |
| `SSPP_REC_FP16_CONFIG` | `0x150` |
| `SSPP_REC_FP16_CSC_MATRIX_COEFF_R_0` | `0x154` |
| `SSPP_REC_FP16_CSC_MATRIX_COEFF_R_1` | `0x158` |
| `SSPP_REC_FP16_CSC_MATRIX_COEFF_G_0` | `0x15c` |
| `SSPP_REC_FP16_CSC_MATRIX_COEFF_G_1` | `0x160` |
| `SSPP_REC_FP16_CSC_MATRIX_COEFF_B_0` | `0x164` |
| `SSPP_REC_FP16_CSC_MATRIX_COEFF_B_1` | `0x168` |
| `SSPP_REC_FP16_CSC_PRE_CLAMP_R` | `0x16c` |
| `SSPP_REC_FP16_CSC_PRE_CLAMP_G` | `0x170` |
| `SSPP_REC_FP16_CSC_PRE_CLAMP_B` | `0x174` |
| `SSPP_REC_FP16_CSC_POST_CLAMP` | `0x178` |

## SSPP shared definitions (`disp/dpu1/dpu_hw_sspp.h`)

| Name | Value |
|---|---|
| `DPU_SSPP_MAX_PITCH_SIZE` | `0xffff` |
| `DPU_SSPP_FLIP_LR` | `BIT(0)` |
| `DPU_SSPP_FLIP_UD` | `BIT(1)` |
| `DPU_SSPP_SOURCE_ROTATED_90` | `BIT(2)` |
| `DPU_SSPP_ROT_90` | `BIT(3)` |
| `DPU_SSPP_SOLID_FILL` | `BIT(4)` |

## Scaler, CSC and QoS helpers (`disp/dpu1/dpu_hw_util.c`)

| Name | Value |
|---|---|
| `QSEED3_HW_VERSION` | `0x00` |
| `QSEED3_OP_MODE` | `0x04` |
| `QSEED3_RGB2Y_COEFF` | `0x08` |
| `QSEED3_PHASE_INIT` | `0x0C` |
| `QSEED3_PHASE_STEP_Y_H` | `0x10` |
| `QSEED3_PHASE_STEP_Y_V` | `0x14` |
| `QSEED3_PHASE_STEP_UV_H` | `0x18` |
| `QSEED3_PHASE_STEP_UV_V` | `0x1C` |
| `QSEED3_PRELOAD` | `0x20` |
| `QSEED3_DE_SHARPEN` | `0x24` |
| `QSEED3_DE_SHARPEN_CTL` | `0x28` |
| `QSEED3_DE_SHAPE_CTL` | `0x2C` |
| `QSEED3_DE_THRESHOLD` | `0x30` |
| `QSEED3_DE_ADJUST_DATA_0` | `0x34` |
| `QSEED3_DE_ADJUST_DATA_1` | `0x38` |
| `QSEED3_DE_ADJUST_DATA_2` | `0x3C` |
| `QSEED3_SRC_SIZE_Y_RGB_A` | `0x40` |
| `QSEED3_SRC_SIZE_UV` | `0x44` |
| `QSEED3_DST_SIZE` | `0x48` |
| `QSEED3_COEF_LUT_CTRL` | `0x4C` |
| `QSEED3_COEF_LUT_SWAP_BIT` | `0` |
| `QSEED3_COEF_LUT_DIR_BIT` | `1` |
| `QSEED3_COEF_LUT_Y_CIR_BIT` | `2` |
| `QSEED3_COEF_LUT_UV_CIR_BIT` | `3` |
| `QSEED3_COEF_LUT_Y_SEP_BIT` | `4` |
| `QSEED3_COEF_LUT_UV_SEP_BIT` | `5` |
| `QSEED3_BUFFER_CTRL` | `0x50` |
| `QSEED3_CLK_CTRL0` | `0x54` |
| `QSEED3_CLK_CTRL1` | `0x58` |
| `QSEED3_CLK_STATUS` | `0x5C` |
| `QSEED3_PHASE_INIT_Y_H` | `0x90` |
| `QSEED3_PHASE_INIT_Y_V` | `0x94` |
| `QSEED3_PHASE_INIT_UV_H` | `0x98` |
| `QSEED3_PHASE_INIT_UV_V` | `0x9C` |
| `QSEED3_COEF_LUT` | `0x100` |
| `QSEED3_FILTERS` | `5` |
| `QSEED3_LUT_REGIONS` | `4` |
| `QSEED3_CIRCULAR_LUTS` | `9` |
| `QSEED3_SEPARABLE_LUTS` | `10` |
| `QSEED3_LUT_SIZE` | `60` |
| `QSEED3_ENABLE` | `2` |
| `QSEED3_DIR_LUT_SIZE` | `(200 * sizeof(u32))` |
| `QSEED3_CIR_LUT_SIZE` | `(QSEED3_LUT_SIZE * QSEED3_CIRCULAR_LUTS * sizeof(u32))` |
| `QSEED3_SEP_LUT_SIZE` | `(QSEED3_LUT_SIZE * QSEED3_SEPARABLE_LUTS * sizeof(u32))` |
| `QSEED3LITE_COEF_LUT_Y_SEP_BIT` | `4` |
| `QSEED3LITE_COEF_LUT_UV_SEP_BIT` | `5` |
| `QSEED3LITE_COEF_LUT_CTRL` | `0x4C` |
| `QSEED3LITE_COEF_LUT_SWAP_BIT` | `0` |
| `QSEED3LITE_DIR_FILTER_WEIGHT` | `0x60` |
| `QSEED3LITE_FILTERS` | `2` |
| `QSEED3LITE_SEPARABLE_LUTS` | `10` |
| `QSEED3LITE_LUT_SIZE` | `33` |
| `QSEED3LITE_SEP_LUT_SIZE` | `(QSEED3LITE_LUT_SIZE * QSEED3LITE_SEPARABLE_LUTS * sizeof(u32))` |
| `QOS_DANGER_LUT` | `0x00` |
| `QOS_SAFE_LUT` | `0x04` |
| `QOS_CREQ_LUT` | `0x08` |
| `QOS_QOS_CTRL` | `0x0C` |
| `QOS_CREQ_LUT_0` | `0x14` |
| `QOS_CREQ_LUT_1` | `0x18` |
| `SSPP_CMN_QOS_CTRL` | `0x28` |
| `SSPP_CMN_DANGER_LUT` | `0x2c` |
| `SSPP_CMN_SAFE_LUT` | `0x30` |
| `SSPP_CMN_CREQ_LUT_0` | `0x34` |
| `SSPP_CMN_CREQ_LUT_1` | `0x38` |
| `QOS_QOS_CTRL_DANGER_SAFE_EN` | `BIT(0)` |
| `QOS_QOS_CTRL_DANGER_VBLANK_MASK` | `GENMASK(5, 4)` |
| `QOS_QOS_CTRL_VBLANK_EN` | `BIT(16)` |
| `QOS_QOS_CTRL_CREQ_VBLANK_MASK` | `GENMASK(21, 20)` |
| `CDP_ENABLE` | `BIT(0)` |
| `CDP_UBWC_META_ENABLE` | `BIT(1)` |
| `CDP_TILE_AMORTIZE_ENABLE` | `BIT(2)` |
| `CDP_PRELOAD_AHEAD_64` | `BIT(3)` |
| `TO_S15D16(_x_)` | `((_x_) << 7)` |

## Scaler, CSC and QoS helpers (header) (`disp/dpu1/dpu_hw_util.h`)

| Name | Value |
|---|---|
| `REG_MASK(n)` | `((BIT(n)) - 1)` |
| `MISR_FRAME_COUNT` | `0x1` |
| `MISR_CTRL_ENABLE` | `BIT(8)` |
| `MISR_CTRL_STATUS` | `BIT(9)` |
| `MISR_CTRL_STATUS_CLEAR` | `BIT(10)` |
| `MISR_CTRL_FREE_RUN_MASK` | `BIT(31)` |
| `TO_S15D16(_x_)` | `((_x_) << 7)` |
| `MDP_TICK_COUNT` | `16` |
| `XO_CLK_RATE` | `19200` |
| `MS_TICKS_IN_SEC` | `1000` |
| `CALCULATE_WD_LOAD_VALUE(fps)` | `((uint32_t)((MS_TICKS_IN_SEC * XO_CLK_RATE)/(MDP_TICK_COUNT * fps)))` |
| `DPU_REG_WRITE(c, off, val)` | `dpu_reg_write(c, off, val, #off)` |
| `DPU_REG_READ(c, off)` | `dpu_reg_read(c, off)` |

## LM (layer mixer) (`disp/dpu1/dpu_hw_lm.c`)

| Name | Value |
|---|---|
| `LM_OP_MODE` | `0x00` |
| `LM_OUT_SIZE` | `0x04` |
| `LM_BORDER_COLOR_0` | `0x08` |
| `LM_BORDER_COLOR_1` | `0x010` |
| `LM_BLEND0_OP` | `0x00` |
| `LM_BLEND0_CONST_ALPHA` | `0x04` |
| `LM_FG_COLOR_FILL_COLOR_0` | `0x08` |
| `LM_FG_COLOR_FILL_COLOR_1` | `0x0C` |
| `LM_FG_COLOR_FILL_SIZE` | `0x10` |
| `LM_FG_COLOR_FILL_XY` | `0x14` |
| `LM_BG_SRC_SEL_V12` | `0x14` |
| `LM_BG_SRC_SEL_V12_RESET_VALUE` | `0x0000c0c0` |
| `LM_BORDER_COLOR_0_V12` | `0x1c` |
| `LM_BORDER_COLOR_1_V12` | `0x20` |
| `LM_BLEND0_FG_SRC_SEL_V12` | `0x04` |
| `LM_BLEND0_CONST_ALPHA_V12` | `0x08` |
| `LM_FG_COLOR_FILL_COLOR_0_V12` | `0x0c` |
| `LM_FG_COLOR_FILL_COLOR_1_V12` | `0x10` |
| `LM_FG_COLOR_FILL_SIZE_V12` | `0x14` |
| `LM_FG_COLOR_FILL_XY_V12` | `0x18` |
| `LM_BLEND0_FG_ALPHA` | `0x04` |
| `LM_BLEND0_BG_ALPHA` | `0x08` |
| `LM_MISR_CTRL` | `0x310` |
| `LM_MISR_SIGNATURE` | `0x314` |

## DSPP (`disp/dpu1/dpu_hw_dspp.c`)

| Name | Value |
|---|---|
| `PCC_EN` | `BIT(0)` |
| `PCC_DIS` | `0` |
| `PCC_RED_R_OFF` | `0x10` |
| `PCC_RED_G_OFF` | `0x1C` |
| `PCC_RED_B_OFF` | `0x28` |
| `PCC_GREEN_R_OFF` | `0x14` |
| `PCC_GREEN_G_OFF` | `0x20` |
| `PCC_GREEN_B_OFF` | `0x2C` |
| `PCC_BLUE_R_OFF` | `0x18` |
| `PCC_BLUE_G_OFF` | `0x24` |
| `PCC_BLUE_B_OFF` | `0x30` |
| `GC_EN` | `BIT(0)` |
| `GC_DIS` | `0` |
| `GC_8B_ROUND_EN` | `BIT(1)` |
| `GC_LUT_SWAP_OFF` | `0x1c` |
| `GC_C0_OFF` | `0x4` |
| `GC_C1_OFF` | `0xc` |
| `GC_C2_OFF` | `0x14` |
| `GC_C0_INDEX_OFF` | `0x8` |
| `GC_C1_INDEX_OFF` | `0x10` |
| `GC_C2_INDEX_OFF` | `0x18` |

## DSPP (header) (`disp/dpu1/dpu_hw_dspp.h`)

| Name | Value |
|---|---|
| `DPU_GAMMA_LUT_SIZE` | `1024` |
| `PGC_TBL_LEN` | `512` |
| `PGC_8B_ROUND` | `BIT(0)` |

## PINGPONG (`disp/dpu1/dpu_hw_pingpong.c`)

| Name | Value |
|---|---|
| `PP_TEAR_CHECK_EN` | `0x000` |
| `PP_SYNC_CONFIG_VSYNC` | `0x004` |
| `PP_SYNC_CONFIG_HEIGHT` | `0x008` |
| `PP_SYNC_WRCOUNT` | `0x00C` |
| `PP_VSYNC_INIT_VAL` | `0x010` |
| `PP_INT_COUNT_VAL` | `0x014` |
| `PP_SYNC_THRESH` | `0x018` |
| `PP_START_POS` | `0x01C` |
| `PP_RD_PTR_IRQ` | `0x020` |
| `PP_WR_PTR_IRQ` | `0x024` |
| `PP_OUT_LINE_COUNT` | `0x028` |
| `PP_LINE_COUNT` | `0x02C` |
| `PP_AUTOREFRESH_CONFIG` | `0x030` |
| `PP_FBC_MODE` | `0x034` |
| `PP_FBC_BUDGET_CTL` | `0x038` |
| `PP_FBC_LOSSY_MODE` | `0x03C` |
| `PP_DSC_MODE` | `0x0a0` |
| `PP_DCE_DATA_IN_SWAP` | `0x0ac` |
| `PP_DCE_DATA_OUT_SWAP` | `0x0c8` |
| `PP_DITHER_EN` | `0x000` |
| `PP_DITHER_BITDEPTH` | `0x004` |
| `PP_DITHER_MATRIX` | `0x008` |
| `DITHER_DEPTH_MAP_INDEX` | `9` |

## PINGPONG (header) (`disp/dpu1/dpu_hw_pingpong.h`)

| Name | Value |
|---|---|
| `DITHER_MATRIX_SZ` | `16` |

## MERGE_3D (`disp/dpu1/dpu_hw_merge3d.c`)

| Name | Value |
|---|---|
| `MERGE_3D_MUX` | `0x000` |
| `MERGE_3D_MODE` | `0x004` |

## INTF (`disp/dpu1/dpu_hw_intf.c`)

| Name | Value |
|---|---|
| `INTF_TIMING_ENGINE_EN` | `0x000` |
| `INTF_CONFIG` | `0x004` |
| `INTF_HSYNC_CTL` | `0x008` |
| `INTF_VSYNC_PERIOD_F0` | `0x00C` |
| `INTF_VSYNC_PERIOD_F1` | `0x010` |
| `INTF_VSYNC_PULSE_WIDTH_F0` | `0x014` |
| `INTF_VSYNC_PULSE_WIDTH_F1` | `0x018` |
| `INTF_DISPLAY_V_START_F0` | `0x01C` |
| `INTF_DISPLAY_V_START_F1` | `0x020` |
| `INTF_DISPLAY_V_END_F0` | `0x024` |
| `INTF_DISPLAY_V_END_F1` | `0x028` |
| `INTF_ACTIVE_V_START_F0` | `0x02C` |
| `INTF_ACTIVE_V_START_F1` | `0x030` |
| `INTF_ACTIVE_V_END_F0` | `0x034` |
| `INTF_ACTIVE_V_END_F1` | `0x038` |
| `INTF_DISPLAY_HCTL` | `0x03C` |
| `INTF_ACTIVE_HCTL` | `0x040` |
| `INTF_BORDER_COLOR` | `0x044` |
| `INTF_UNDERFLOW_COLOR` | `0x048` |
| `INTF_HSYNC_SKEW` | `0x04C` |
| `INTF_POLARITY_CTL` | `0x050` |
| `INTF_TEST_CTL` | `0x054` |
| `INTF_TP_COLOR0` | `0x058` |
| `INTF_TP_COLOR1` | `0x05C` |
| `INTF_CONFIG2` | `0x060` |
| `INTF_DISPLAY_DATA_HCTL` | `0x064` |
| `INTF_ACTIVE_DATA_HCTL` | `0x068` |
| `INTF_DSI_CMD_MODE_TRIGGER_EN` | `0x084` |
| `INTF_PANEL_FORMAT` | `0x090` |
| `INTF_FRAME_LINE_COUNT_EN` | `0x0A8` |
| `INTF_FRAME_COUNT` | `0x0AC` |
| `INTF_LINE_COUNT` | `0x0B0` |
| `INTF_DEFLICKER_CONFIG` | `0x0F0` |
| `INTF_DEFLICKER_STRNG_COEFF` | `0x0F4` |
| `INTF_DEFLICKER_WEAK_COEFF` | `0x0F8` |
| `INTF_TPG_ENABLE` | `0x100` |
| `INTF_TPG_MAIN_CONTROL` | `0x104` |
| `INTF_TPG_VIDEO_CONFIG` | `0x108` |
| `INTF_TPG_COMPONENT_LIMITS` | `0x10C` |
| `INTF_TPG_RECTANGLE` | `0x110` |
| `INTF_TPG_INITIAL_VALUE` | `0x114` |
| `INTF_TPG_BLK_WHITE_PATTERN_FRAMES` | `0x118` |
| `INTF_TPG_RGB_MAPPING` | `0x11C` |
| `INTF_PROG_FETCH_START` | `0x170` |
| `INTF_PROG_ROT_START` | `0x174` |
| `INTF_MISR_CTRL` | `0x180` |
| `INTF_MISR_SIGNATURE` | `0x184` |
| `INTF_WD_TIMER_0_CTL` | `0x230` |
| `INTF_WD_TIMER_0_CTL2` | `0x234` |
| `INTF_WD_TIMER_0_LOAD_VALUE` | `0x238` |
| `INTF_MUX` | `0x25C` |
| `INTF_STATUS` | `0x26C` |
| `INTF_AVR_CONTROL` | `0x270` |
| `INTF_AVR_MODE` | `0x274` |
| `INTF_AVR_TRIGGER` | `0x278` |
| `INTF_AVR_VTOTAL` | `0x27C` |
| `INTF_TEAR_MDP_VSYNC_SEL` | `0x280` |
| `INTF_TEAR_TEAR_CHECK_EN` | `0x284` |
| `INTF_TEAR_SYNC_CONFIG_VSYNC` | `0x288` |
| `INTF_TEAR_SYNC_CONFIG_HEIGHT` | `0x28C` |
| `INTF_TEAR_SYNC_WRCOUNT` | `0x290` |
| `INTF_TEAR_VSYNC_INIT_VAL` | `0x294` |
| `INTF_TEAR_INT_COUNT_VAL` | `0x298` |
| `INTF_TEAR_SYNC_THRESH` | `0x29C` |
| `INTF_TEAR_START_POS` | `0x2A0` |
| `INTF_TEAR_RD_PTR_IRQ` | `0x2A4` |
| `INTF_TEAR_WR_PTR_IRQ` | `0x2A8` |
| `INTF_TEAR_OUT_LINE_COUNT` | `0x2AC` |
| `INTF_TEAR_LINE_COUNT` | `0x2B0` |
| `INTF_TEAR_AUTOREFRESH_CONFIG` | `0x2B4` |
| `INTF_CFG_ACTIVE_H_EN` | `BIT(29)` |
| `INTF_CFG_ACTIVE_V_EN` | `BIT(30)` |
| `INTF_CFG2_DATABUS_WIDEN` | `BIT(0)` |
| `INTF_CFG2_DATA_HCTL_EN` | `BIT(4)` |
| `INTF_CFG2_DCE_DATA_COMPRESS` | `BIT(12)` |

## DSC 1.1 (`disp/dpu1/dpu_hw_dsc.c`)

| Name | Value |
|---|---|
| `DSC_COMMON_MODE` | `0x000` |
| `DSC_ENC` | `0x004` |
| `DSC_PICTURE` | `0x008` |
| `DSC_SLICE` | `0x00C` |
| `DSC_CHUNK_SIZE` | `0x010` |
| `DSC_DELAY` | `0x014` |
| `DSC_SCALE_INITIAL` | `0x018` |
| `DSC_SCALE_DEC_INTERVAL` | `0x01C` |
| `DSC_SCALE_INC_INTERVAL` | `0x020` |
| `DSC_FIRST_LINE_BPG_OFFSET` | `0x024` |
| `DSC_BPG_OFFSET` | `0x028` |
| `DSC_DSC_OFFSET` | `0x02C` |
| `DSC_FLATNESS` | `0x030` |
| `DSC_RC_MODEL_SIZE` | `0x034` |
| `DSC_RC` | `0x038` |
| `DSC_RC_BUF_THRESH` | `0x03C` |
| `DSC_RANGE_MIN_QP` | `0x074` |
| `DSC_RANGE_MAX_QP` | `0x0B0` |
| `DSC_RANGE_BPG_OFFSET` | `0x0EC` |
| `DSC_CTL(m)` | `(0x1800 - 0x3FC * (m - DSC_0))` |

## DSC (header) (`disp/dpu1/dpu_hw_dsc.h`)

| Name | Value |
|---|---|
| `DSC_MODE_SPLIT_PANEL` | `BIT(0)` |
| `DSC_MODE_MULTIPLEX` | `BIT(1)` |
| `DSC_MODE_VIDEO` | `BIT(2)` |

## DSC 1.2 (`disp/dpu1/dpu_hw_dsc_1_2.c`)

| Name | Value |
|---|---|
| `DSC_CMN_MAIN_CNF` | `0x00` |
| `ENC_DF_CTRL` | `0x00` |
| `ENC_GENERAL_STATUS` | `0x04` |
| `ENC_HSLICE_STATUS` | `0x08` |
| `ENC_OUT_STATUS` | `0x0C` |
| `ENC_INT_STAT` | `0x10` |
| `ENC_INT_CLR` | `0x14` |
| `ENC_INT_MASK` | `0x18` |
| `DSC_MAIN_CONF` | `0x30` |
| `DSC_PICTURE_SIZE` | `0x34` |
| `DSC_SLICE_SIZE` | `0x38` |
| `DSC_MISC_SIZE` | `0x3C` |
| `DSC_HRD_DELAYS` | `0x40` |
| `DSC_RC_SCALE` | `0x44` |
| `DSC_RC_SCALE_INC_DEC` | `0x48` |
| `DSC_RC_OFFSETS_1` | `0x4C` |
| `DSC_RC_OFFSETS_2` | `0x50` |
| `DSC_RC_OFFSETS_3` | `0x54` |
| `DSC_RC_OFFSETS_4` | `0x58` |
| `DSC_FLATNESS_QP` | `0x5C` |
| `DSC_RC_MODEL_SIZE` | `0x60` |
| `DSC_RC_CONFIG` | `0x64` |
| `DSC_RC_BUF_THRESH_0` | `0x68` |
| `DSC_RC_BUF_THRESH_1` | `0x6C` |
| `DSC_RC_BUF_THRESH_2` | `0x70` |
| `DSC_RC_BUF_THRESH_3` | `0x74` |
| `DSC_RC_MIN_QP_0` | `0x78` |
| `DSC_RC_MIN_QP_1` | `0x7C` |
| `DSC_RC_MIN_QP_2` | `0x80` |
| `DSC_RC_MAX_QP_0` | `0x84` |
| `DSC_RC_MAX_QP_1` | `0x88` |
| `DSC_RC_MAX_QP_2` | `0x8C` |
| `DSC_RC_RANGE_BPG_OFFSETS_0` | `0x90` |
| `DSC_RC_RANGE_BPG_OFFSETS_1` | `0x94` |
| `DSC_RC_RANGE_BPG_OFFSETS_2` | `0x98` |
| `DSC_CTL` | `0x00` |
| `DSC_CFG` | `0x04` |
| `DSC_DATA_IN_SWAP` | `0x08` |
| `DSC_CLK_CTRL` | `0x0C` |

## WB (`disp/dpu1/dpu_hw_wb.c`)

| Name | Value |
|---|---|
| `WB_DST_FORMAT` | `0x000` |
| `WB_DST_OP_MODE` | `0x004` |
| `WB_DST_PACK_PATTERN` | `0x008` |
| `WB_DST0_ADDR` | `0x00C` |
| `WB_DST1_ADDR` | `0x010` |
| `WB_DST2_ADDR` | `0x014` |
| `WB_DST3_ADDR` | `0x018` |
| `WB_DST_YSTRIDE0` | `0x01C` |
| `WB_DST_YSTRIDE1` | `0x020` |
| `WB_DST_YSTRIDE1` | `0x020` |
| `WB_DST_DITHER_BITDEPTH` | `0x024` |
| `WB_DST_MATRIX_ROW0` | `0x030` |
| `WB_DST_MATRIX_ROW1` | `0x034` |
| `WB_DST_MATRIX_ROW2` | `0x038` |
| `WB_DST_MATRIX_ROW3` | `0x03C` |
| `WB_DST_WRITE_CONFIG` | `0x048` |
| `WB_ROTATION_DNSCALER` | `0x050` |
| `WB_ROTATOR_PIPE_DOWNSCALER` | `0x054` |
| `WB_N16_INIT_PHASE_X_C03` | `0x060` |
| `WB_N16_INIT_PHASE_X_C12` | `0x064` |
| `WB_N16_INIT_PHASE_Y_C03` | `0x068` |
| `WB_N16_INIT_PHASE_Y_C12` | `0x06C` |
| `WB_OUT_SIZE` | `0x074` |
| `WB_ALPHA_X_VALUE` | `0x078` |
| `WB_DANGER_LUT` | `0x084` |
| `WB_SAFE_LUT` | `0x088` |
| `WB_QOS_CTRL` | `0x090` |
| `WB_CREQ_LUT_0` | `0x098` |
| `WB_CREQ_LUT_1` | `0x09C` |
| `WB_UBWC_STATIC_CTRL` | `0x144` |
| `WB_MUX` | `0x150` |
| `WB_CROP_CTRL` | `0x154` |
| `WB_CROP_OFFSET` | `0x158` |
| `WB_CLK_CTRL` | `0x178` |
| `WB_CSC_BASE` | `0x260` |
| `WB_DST_ADDR_SW_STATUS` | `0x2B0` |
| `WB_CDP_CNTL` | `0x2B4` |
| `WB_OUT_IMAGE_SIZE` | `0x2C0` |
| `WB_OUT_XY` | `0x2C4` |

## CDM (`disp/dpu1/dpu_hw_cdm.c`)

| Name | Value |
|---|---|
| `CDM_CSC_10_OPMODE` | `0x000` |
| `CDM_CSC_10_BASE` | `0x004` |
| `CDM_CDWN2_OP_MODE` | `0x100` |
| `CDM_CDWN2_CLAMP_OUT` | `0x104` |
| `CDM_CDWN2_PARAMS_3D_0` | `0x108` |
| `CDM_CDWN2_PARAMS_3D_1` | `0x10C` |
| `CDM_CDWN2_COEFF_COSITE_H_0` | `0x110` |
| `CDM_CDWN2_COEFF_COSITE_H_1` | `0x114` |
| `CDM_CDWN2_COEFF_COSITE_H_2` | `0x118` |
| `CDM_CDWN2_COEFF_OFFSITE_H_0` | `0x11C` |
| `CDM_CDWN2_COEFF_OFFSITE_H_1` | `0x120` |
| `CDM_CDWN2_COEFF_OFFSITE_H_2` | `0x124` |
| `CDM_CDWN2_COEFF_COSITE_V` | `0x128` |
| `CDM_CDWN2_COEFF_OFFSITE_V` | `0x12C` |
| `CDM_CDWN2_OUT_SIZE` | `0x130` |
| `CDM_HDMI_PACK_OP_MODE` | `0x200` |
| `CDM_CSC_10_MATRIX_COEFF_0` | `0x004` |
| `CDM_MUX` | `0x224` |
| `CDM_CDWN2_OP_MODE_EN` | `BIT(0)` |
| `CDM_CDWN2_OP_MODE_ENABLE_H` | `BIT(1)` |
| `CDM_CDWN2_OP_MODE_ENABLE_V` | `BIT(2)` |
| `CDM_CDWN2_OP_MODE_BITS_OUT_8BIT` | `BIT(7)` |
| `CDM_CDWN2_V_PIXEL_METHOD_MASK` | `GENMASK(6, 5)` |
| `CDM_CDWN2_H_PIXEL_METHOD_MASK` | `GENMASK(4, 3)` |
| `CDM_CSC10_OP_MODE_EN` | `BIT(0)` |
| `CDM_CSC10_OP_MODE_SRC_FMT_YUV` | `BIT(1)` |
| `CDM_CSC10_OP_MODE_DST_FMT_YUV` | `BIT(2)` |
| `CDM_HDMI_PACK_OP_MODE_EN` | `BIT(0)` |

## CWB (`disp/dpu1/dpu_hw_cwb.c`)

| Name | Value |
|---|---|
| `CWB_MUX` | `0x000` |
| `CWB_MODE` | `0x004` |
| `CWB_MUX_MASK` | `GENMASK(3, 0)` |
| `CWB_MODE_MASK` | `GENMASK(2, 0)` |

## VBIF (`disp/dpu1/dpu_hw_vbif.c`)

| Name | Value |
|---|---|
| `VBIF_VERSION` | `0x0000` |
| `VBIF_CLK_FORCE_CTRL0` | `0x0008` |
| `VBIF_CLK_FORCE_CTRL1` | `0x000C` |
| `VBIF_QOS_REMAP_00` | `0x0020` |
| `VBIF_QOS_REMAP_01` | `0x0024` |
| `VBIF_QOS_REMAP_10` | `0x0028` |
| `VBIF_QOS_REMAP_11` | `0x002C` |
| `VBIF_WRITE_GATHER_EN` | `0x00AC` |
| `VBIF_IN_RD_LIM_CONF0` | `0x00B0` |
| `VBIF_IN_RD_LIM_CONF1` | `0x00B4` |
| `VBIF_IN_RD_LIM_CONF2` | `0x00B8` |
| `VBIF_IN_WR_LIM_CONF0` | `0x00C0` |
| `VBIF_IN_WR_LIM_CONF1` | `0x00C4` |
| `VBIF_IN_WR_LIM_CONF2` | `0x00C8` |
| `VBIF_OUT_RD_LIM_CONF0` | `0x00D0` |
| `VBIF_OUT_WR_LIM_CONF0` | `0x00D4` |
| `VBIF_OUT_AXI_AMEMTYPE_CONF0` | `0x0160` |
| `VBIF_OUT_AXI_AMEMTYPE_CONF1` | `0x0164` |
| `VBIF_XIN_PND_ERR` | `0x0190` |
| `VBIF_XIN_SRC_ERR` | `0x0194` |
| `VBIF_XIN_CLR_ERR` | `0x019C` |
| `VBIF_XIN_HALT_CTRL0` | `0x0200` |
| `VBIF_XIN_HALT_CTRL1` | `0x0204` |
| `VBIF_XINL_QOS_RP_REMAP_000` | `0x0550` |
| `VBIF_XINL_QOS_LVL_REMAP_000(vbif)` | `(VBIF_XINL_QOS_RP_REMAP_000 + (vbif)->cap->qos_rp_remap_size)` |

## Interrupts (`disp/dpu1/dpu_hw_interrupts.c`)

| Name | Value |
|---|---|
| `MDP_INTF_OFF(intf)` | `(0x6A000 + 0x800 * (intf))` |
| `MDP_INTF_INTR_EN(intf)` | `(MDP_INTF_OFF(intf) + 0x1c0)` |
| `MDP_INTF_INTR_STATUS(intf)` | `(MDP_INTF_OFF(intf) + 0x1c4)` |
| `MDP_INTF_INTR_CLEAR(intf)` | `(MDP_INTF_OFF(intf) + 0x1c8)` |
| `MDP_INTF_TEAR_OFF(intf)` | `(0x6D700 + 0x100 * (intf))` |
| `MDP_INTF_INTR_TEAR_EN(intf)` | `(MDP_INTF_TEAR_OFF(intf) + 0x000)` |
| `MDP_INTF_INTR_TEAR_STATUS(intf)` | `(MDP_INTF_TEAR_OFF(intf) + 0x004)` |
| `MDP_INTF_INTR_TEAR_CLEAR(intf)` | `(MDP_INTF_TEAR_OFF(intf) + 0x008)` |
| `MDP_AD4_OFF(ad4)` | `(0x7C000 + 0x1000 * (ad4))` |
| `MDP_AD4_INTR_EN_OFF(ad4)` | `(MDP_AD4_OFF(ad4) + 0x41c)` |
| `MDP_AD4_INTR_CLEAR_OFF(ad4)` | `(MDP_AD4_OFF(ad4) + 0x424)` |
| `MDP_AD4_INTR_STATUS_OFF(ad4)` | `(MDP_AD4_OFF(ad4) + 0x420)` |
| `MDP_INTF_REV_7xxx_OFF(intf)` | `(0x34000 + 0x1000 * (intf))` |
| `MDP_INTF_REV_7xxx_INTR_EN(intf)` | `(MDP_INTF_REV_7xxx_OFF(intf) + 0x1c0)` |
| `MDP_INTF_REV_7xxx_INTR_STATUS(intf)` | `(MDP_INTF_REV_7xxx_OFF(intf) + 0x1c4)` |
| `MDP_INTF_REV_7xxx_INTR_CLEAR(intf)` | `(MDP_INTF_REV_7xxx_OFF(intf) + 0x1c8)` |
| `MDP_INTF_REV_7xxx_TEAR_OFF(intf)` | `(0x34800 + 0x1000 * (intf))` |
| `MDP_INTF_REV_7xxx_INTR_TEAR_EN(intf)` | `(MDP_INTF_REV_7xxx_TEAR_OFF(intf) + 0x000)` |
| `MDP_INTF_REV_7xxx_INTR_TEAR_STATUS(intf)` | `(MDP_INTF_REV_7xxx_TEAR_OFF(intf) + 0x004)` |
| `MDP_INTF_REV_7xxx_INTR_TEAR_CLEAR(intf)` | `(MDP_INTF_REV_7xxx_TEAR_OFF(intf) + 0x008)` |
| `MDP_INTF_REV_13xx_OFF(intf)` | `(0x18d000 + 0x1000 * (intf))` |
| `MDP_INTF_REV_13xx_INTR_EN(intf)` | `(MDP_INTF_REV_13xx_OFF(intf) + 0x1c0)` |
| `MDP_INTF_REV_13xx_INTR_STATUS(intf)` | `(MDP_INTF_REV_13xx_OFF(intf) + 0x1c4)` |
| `MDP_INTF_REV_13xx_INTR_CLEAR(intf)` | `(MDP_INTF_REV_13xx_OFF(intf) + 0x1c8)` |
| `MDP_INTF_REV_13xx_TEAR_OFF(intf)` | `(0x18d800 + 0x1000 * (intf))` |
| `MDP_INTF_REV_13xx_INTR_TEAR_EN(intf)` | `(MDP_INTF_REV_13xx_TEAR_OFF(intf) + 0x000)` |
| `MDP_INTF_REV_13xx_INTR_TEAR_STATUS(intf)` | `(MDP_INTF_REV_13xx_TEAR_OFF(intf) + 0x004)` |
| `MDP_INTF_REV_13xx_INTR_TEAR_CLEAR(intf)` | `(MDP_INTF_REV_13xx_TEAR_OFF(intf) + 0x008)` |
| `DPU_IRQ_MASK(irq_idx)` | `(BIT(DPU_IRQ_BIT(irq_idx)))` |

## Interrupts (header) (`disp/dpu1/dpu_hw_interrupts.h`)

| Name | Value |
|---|---|
| `MDP_INTFn_INTR(intf)` | `(MDP_INTF0_INTR + (intf - INTF_0))` |
| `DPU_IRQ_IDX(reg_idx, offset)` | `(1 + reg_idx * 32 + offset)` |
| `DPU_IRQ_REG(irq_idx)` | `((irq_idx - 1) / 32)` |
| `DPU_IRQ_BIT(irq_idx)` | `((irq_idx - 1) % 32)` |
| `DPU_NUM_IRQS` | `(MDP_INTR_MAX * 32)` |

## Catalog limits (`disp/dpu1/dpu_hw_catalog.h`)

| Name | Value |
|---|---|
| `MAX_BLOCKS` | `12` |
| `DPU_HW_BLK_NAME_LEN` | `16` |
| `DPU_MAX_IMG_WIDTH` | `0x3fff` |
| `DPU_MAX_IMG_HEIGHT` | `0x3fff` |
| `CRTC_DUAL_MIXERS` | `2` |
| `MAX_XIN_COUNT` | `16` |
| `DPU_HW_BLK_INFO` | `char name[DPU_HW_BLK_NAME_LEN]; u32 id; u32 base; u32 len` |

## Common definitions (`disp/dpu1/dpu_hw_mdss.h`)

| Name | Value |
|---|---|
| `DPU_NONE` | `0` |
| `DPU_CSC_MATRIX_COEFF_SIZE` | `9` |
| `DPU_CSC_CLAMP_SIZE` | `6` |
| `DPU_CSC_BIAS_SIZE` | `3` |
| `DPU_MAX_PLANES` | `4` |
| `STAGES_PER_PLANE` | `1` |
| `PIPES_PER_STAGE` | `2` |
| `PIPES_PER_PLANE` | `(PIPES_PER_STAGE * STAGES_PER_PLANE)` |
| `DPU_MAX_DE_CURVES` | `3` |
| `DPU_BLEND_FG_ALPHA_FG_CONST` | `(0 << 0)` |
| `DPU_BLEND_FG_ALPHA_BG_CONST` | `(1 << 0)` |
| `DPU_BLEND_FG_ALPHA_FG_PIXEL` | `(2 << 0)` |
| `DPU_BLEND_FG_ALPHA_BG_PIXEL` | `(3 << 0)` |
| `DPU_BLEND_FG_INV_ALPHA` | `(1 << 2)` |
| `DPU_BLEND_FG_MOD_ALPHA` | `(1 << 3)` |
| `DPU_BLEND_FG_INV_MOD_ALPHA` | `(1 << 4)` |
| `DPU_BLEND_FG_TRANSP_EN` | `(1 << 5)` |
| `DPU_BLEND_BG_ALPHA_FG_CONST` | `(0 << 8)` |
| `DPU_BLEND_BG_ALPHA_BG_CONST` | `(1 << 8)` |
| `DPU_BLEND_BG_ALPHA_FG_PIXEL` | `(2 << 8)` |
| `DPU_BLEND_BG_ALPHA_BG_PIXEL` | `(3 << 8)` |
| `DPU_BLEND_BG_INV_ALPHA` | `(1 << 10)` |
| `DPU_BLEND_BG_MOD_ALPHA` | `(1 << 11)` |
| `DPU_BLEND_BG_INV_MOD_ALPHA` | `(1 << 12)` |
| `DPU_BLEND_BG_TRANSP_EN` | `(1 << 13)` |
| `DPU_DBG_MASK_NONE` | `(1 << 0)` |
| `DPU_DBG_MASK_INTF` | `(1 << 1)` |
| `DPU_DBG_MASK_LM` | `(1 << 2)` |
| `DPU_DBG_MASK_CTL` | `(1 << 3)` |
| `DPU_DBG_MASK_PINGPONG` | `(1 << 4)` |
| `DPU_DBG_MASK_SSPP` | `(1 << 5)` |
| `DPU_DBG_MASK_WB` | `(1 << 6)` |
| `DPU_DBG_MASK_TOP` | `(1 << 7)` |
| `DPU_DBG_MASK_VBIF` | `(1 << 8)` |
| `DPU_DBG_MASK_ROT` | `(1 << 9)` |
| `DPU_DBG_MASK_DSPP` | `(1 << 10)` |
| `DPU_DBG_MASK_DSC` | `(1 << 11)` |
| `DPU_DBG_MASK_CDM` | `(1 << 12)` |
| `DPU_DBG_MASK_CWB` | `(1 << 13)` |

