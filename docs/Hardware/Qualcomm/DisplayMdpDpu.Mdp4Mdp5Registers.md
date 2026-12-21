# Qualcomm display: MDSS, MDP4 and MDP5 registers

Generated from the rules-ng register database in Linux `drivers/gpu/drm/msm/registers/display/` (commit 21eda3ea).
Offsets are byte offsets from the base of the block named in each heading. Registers inside an array are listed at the offset of instance 0;
other instances are at the instance offsets or stride given in the "Array:" line above the table. Field notation: `NAME`[hi:lo] or `NAME`[bit].
Enumerated field values are listed as value=NAME. All registers are 32 bits wide unless stated.

## MDSS (from mdss.xml)

| Offset | Register | Fields |
|---|---|---|
| 0x00000 | HW_VERSION | `MAJOR`[31:28]; `MINOR`[27:16]; `STEP`[15:0] |
| 0x00010 | HW_INTR_STATUS | `INTR_EDP`[12]; `INTR_HDMI`[8]; `INTR_DSI1`[5]; `INTR_DSI0`[4]; `INTR_MDP`[0] |
| 0x00058 | UBWC_DEC_HW_VERSION |  |
| 0x00144 | UBWC_STATIC | `MACROTILE_MODE`[12]; `UBWC_AMSBC`[10]; `UBWC_MIN_ACC_LEN`[9:8]; `HIGHEST_BANK_BIT`[6:4]; `UBWC_BANK_SPREAD`[3]; `UBWC_SWIZZLE`[2:0] |
| 0x00150 | UBWC_CTRL_2 |  |
| 0x00154 | UBWC_PREDICTION_MODE |  |

## MDP4 (from mdp4.xml)

| Offset | Register | Fields |
|---|---|---|
| 0x00000 | VERSION | `MAJOR`[31:24]; `MINOR`[23:16] |
| 0x00004 | OVLP0_KICK |  |
| 0x00008 | OVLP1_KICK |  |
| 0x000D0 | OVLP2_KICK |  |
| 0x0000C | DMA_P_KICK |  |
| 0x00010 | DMA_S_KICK |  |
| 0x00014 | DMA_E_KICK |  |
| 0x00018 | DISP_STATUS |  |
| 0x00038 | DISP_INTF_SEL | `DSI_CMD`[7]; `DSI_VIDEO`[6]; `EXT`[5:4] (0=INTF_LCDC_DTV, 1=INTF_DSI_VIDEO, 2=INTF_DSI_CMD, 3=INTF_EBI2_TV); `SEC`[3:2] (0=INTF_LCDC_DTV, 1=INTF_DSI_VIDEO, 2=INTF_DSI_CMD, 3=INTF_EBI2_TV); `PRIM`[1:0] (0=INTF_LCDC_DTV, 1=INTF_DSI_VIDEO, 2=INTF_DSI_CMD, 3=INTF_EBI2_TV) |
| 0x0003C | RESET_STATUS |  |
| 0x0004C | READ_CNFG |  |
| 0x00050 | INTR_ENABLE | see bitset `MDP4_IRQ` |
| 0x00054 | INTR_STATUS | see bitset `MDP4_IRQ` |
| 0x00058 | INTR_CLEAR | see bitset `MDP4_IRQ` |
| 0x00060 | EBI2_LCD0 |  |
| 0x00064 | EBI2_LCD1 |  |
| 0x00070 | PORTMAP_MODE |  |
| 0x000C0 | CS_CONTROLLER0 |  |
| 0x000C4 | CS_CONTROLLER1 |  |
| 0x100F0 | LAYERMIXER2_IN_CFG | `PIPE7_MIXER1`[31]; `PIPE7`[30:28] (enum `mdp_mixer_stage_id`); `PIPE6_MIXER1`[27]; `PIPE6`[26:24] (enum `mdp_mixer_stage_id`); `PIPE5_MIXER1`[23]; `PIPE5`[22:20] (enum `mdp_mixer_stage_id`); `PIPE4_MIXER1`[19]; `PIPE4`[18:16] (enum `mdp_mixer_stage_id`); `PIPE3_MIXER1`[15]; `PIPE3`[14:12] (enum `mdp_mixer_stage_id`); `PIPE2_MIXER1`[11]; `PIPE2`[10:8] (enum `mdp_mixer_stage_id`); `PIPE1_MIXER1`[7]; `PIPE1`[6:4] (enum `mdp_mixer_stage_id`); `PIPE0_MIXER1`[3]; `PIPE0`[2:0] (enum `mdp_mixer_stage_id`) |
| 0x100FC | LAYERMIXER_IN_CFG_UPDATE_METHOD |  |
| 0x10100 | LAYERMIXER_IN_CFG | `PIPE7_MIXER1`[31]; `PIPE7`[30:28] (enum `mdp_mixer_stage_id`); `PIPE6_MIXER1`[27]; `PIPE6`[26:24] (enum `mdp_mixer_stage_id`); `PIPE5_MIXER1`[23]; `PIPE5`[22:20] (enum `mdp_mixer_stage_id`); `PIPE4_MIXER1`[19]; `PIPE4`[18:16] (enum `mdp_mixer_stage_id`); `PIPE3_MIXER1`[15]; `PIPE3`[14:12] (enum `mdp_mixer_stage_id`); `PIPE2_MIXER1`[11]; `PIPE2`[10:8] (enum `mdp_mixer_stage_id`); `PIPE1_MIXER1`[7]; `PIPE1`[6:4] (enum `mdp_mixer_stage_id`); `PIPE0_MIXER1`[3]; `PIPE0`[2:0] (enum `mdp_mixer_stage_id`) |
| 0x30050 | VG2_SRC_FORMAT |  |
| 0x31008 | VG2_CONST_COLOR |  |
| 0x18000 | OVERLAY_FLUSH | `RGB2`[5]; `RGB1`[4]; `VG2`[3]; `VG1`[2]; `OVLP1`[1]; `OVLP0`[0] |

Array: OVLP: instances at 0x10000, 0x18000, 0x88000.

| Offset | Register | Fields |
|---|---|---|
| 0x10004 | OVLP[i].CFG |  |
| 0x10008 | OVLP[i].SIZE | `HEIGHT`[31:16]; `WIDTH`[15:0] |
| 0x1000C | OVLP[i].BASE |  |
| 0x10010 | OVLP[i].STRIDE | uint |
| 0x10014 | OVLP[i].OPMODE |  |

Array: OVLP: instances at 0x10000, 0x18000, 0x88000; STAGE: instances at 0x0104, 0x0124, 0x0144, 0x0160.

| Offset | Register | Fields |
|---|---|---|
| 0x10104 | OVLP[i].STAGE[j].OP | `BG_TRANSP`[9]; `FG_TRANSP`[8]; `BG_MOD_ALPHA`[7]; `BG_INV_ALPHA`[6]; `BG_ALPHA`[5:4] (0=FG_CONST, 1=BG_CONST, 2=FG_PIXEL, 3=BG_PIXEL); `FG_MOD_ALPHA`[3]; `FG_INV_ALPHA`[2]; `FG_ALPHA`[1:0] (0=FG_CONST, 1=BG_CONST, 2=FG_PIXEL, 3=BG_PIXEL) |
| 0x10108 | OVLP[i].STAGE[j].FG_ALPHA |  |
| 0x1010C | OVLP[i].STAGE[j].BG_ALPHA |  |
| 0x10110 | OVLP[i].STAGE[j].TRANSP_LOW0 |  |
| 0x10114 | OVLP[i].STAGE[j].TRANSP_LOW1 |  |
| 0x10118 | OVLP[i].STAGE[j].TRANSP_HIGH0 |  |
| 0x1011C | OVLP[i].STAGE[j].TRANSP_HIGH1 |  |

Array: OVLP: instances at 0x10000, 0x18000, 0x88000; STAGE_CO3: instances at 0x1004, 0x1404, 0x1804, 0x1b84.

| Offset | Register | Fields |
|---|---|---|
| 0x11004 | OVLP[i].STAGE_CO3[j].SEL | `FG_ALPHA`[0] |

Array: OVLP: instances at 0x10000, 0x18000, 0x88000.

| Offset | Register | Fields |
|---|---|---|
| 0x10180 | OVLP[i].TRANSP_LOW0 |  |
| 0x10184 | OVLP[i].TRANSP_LOW1 |  |
| 0x10188 | OVLP[i].TRANSP_HIGH0 |  |
| 0x1018C | OVLP[i].TRANSP_HIGH1 |  |
| 0x10200 | OVLP[i].CSC_CONFIG |  |

Array: OVLP: instances at 0x10000, 0x18000, 0x88000; CSC: 1 entries, stride 0x700; MV: 9 entries, stride 4.

| Offset | Register | Fields |
|---|---|---|
| 0x12400 | OVLP[i].CSC[j].MV[k].VAL |  |

Array: OVLP: instances at 0x10000, 0x18000, 0x88000; CSC: 1 entries, stride 0x700; PRE_BV: 3 entries, stride 4.

| Offset | Register | Fields |
|---|---|---|
| 0x12500 | OVLP[i].CSC[j].PRE_BV[k].VAL |  |

Array: OVLP: instances at 0x10000, 0x18000, 0x88000; CSC: 1 entries, stride 0x700; POST_BV: 3 entries, stride 4.

| Offset | Register | Fields |
|---|---|---|
| 0x12580 | OVLP[i].CSC[j].POST_BV[k].VAL |  |

Array: OVLP: instances at 0x10000, 0x18000, 0x88000; CSC: 1 entries, stride 0x700; PRE_LV: 6 entries, stride 4.

| Offset | Register | Fields |
|---|---|---|
| 0x12600 | OVLP[i].CSC[j].PRE_LV[k].VAL |  |

Array: OVLP: instances at 0x10000, 0x18000, 0x88000; CSC: 1 entries, stride 0x700; POST_LV: 6 entries, stride 4.

| Offset | Register | Fields |
|---|---|---|
| 0x12680 | OVLP[i].CSC[j].POST_LV[k].VAL |  |

| Offset | Register | Fields |
|---|---|---|
| 0x90070 | DMA_P_OP_MODE |  |

Array: LUTN: 2 entries, stride 0x400; LUT: 0x100 entries, stride 4.

| Offset | Register | Fields |
|---|---|---|
| 0x94800 | LUTN[i].LUT[j].VAL |  |

| Offset | Register | Fields |
|---|---|---|
| 0xA0028 | DMA_S_OP_MODE |  |
| 0xB0070 | DMA_E_QUANT |  |

Array: DMA: instances at 0x90000, 0xa0000, 0xb0000 (index enum mdp4_dma).

| Offset | Register | Fields |
|---|---|---|
| 0x90000 | DMA[i].CONFIG | `DEFLKR_EN`[24]; `DITHER_EN`[24]; `PACK`[15:8]; `PACK_ALIGN_MSB`[7]; `R_BPC`[5:4] (0=BPC4, 1=BPC5, 2=BPC6, 3=BPC8); `B_BPC`[3:2] (0=BPC4, 1=BPC5, 2=BPC6, 3=BPC8); `G_BPC`[1:0] (0=BPC4, 1=BPC5, 2=BPC6, 3=BPC8) |
| 0x90004 | DMA[i].SRC_SIZE | `HEIGHT`[31:16]; `WIDTH`[15:0] |
| 0x90008 | DMA[i].SRC_BASE |  |
| 0x9000C | DMA[i].SRC_STRIDE | uint |
| 0x90010 | DMA[i].DST_SIZE | `HEIGHT`[31:16]; `WIDTH`[15:0] |
| 0x90044 | DMA[i].CURSOR_SIZE | `HEIGHT`[22:16]; `WIDTH`[6:0] |
| 0x90048 | DMA[i].CURSOR_BASE |  |
| 0x9004C | DMA[i].CURSOR_POS | `Y`[31:16]; `X`[15:0] |
| 0x90060 | DMA[i].CURSOR_BLEND_CONFIG | `TRANSP_EN`[3]; `FORMAT`[2:1] (1=CURSOR_ARGB, 2=CURSOR_XRGB); `CURSOR_EN`[0] |
| 0x90064 | DMA[i].CURSOR_BLEND_PARAM |  |
| 0x90068 | DMA[i].BLEND_TRANS_LOW |  |
| 0x9006C | DMA[i].BLEND_TRANS_HIGH |  |
| 0x91004 | DMA[i].FETCH_CONFIG |  |

Array: DMA: instances at 0x90000, 0xa0000, 0xb0000 (index enum mdp4_dma); CSC: 1 entries, stride 0x700; MV: 9 entries, stride 4.

| Offset | Register | Fields |
|---|---|---|
| 0x93400 | DMA[i].CSC[j].MV[k].VAL |  |

Array: DMA: instances at 0x90000, 0xa0000, 0xb0000 (index enum mdp4_dma); CSC: 1 entries, stride 0x700; PRE_BV: 3 entries, stride 4.

| Offset | Register | Fields |
|---|---|---|
| 0x93500 | DMA[i].CSC[j].PRE_BV[k].VAL |  |

Array: DMA: instances at 0x90000, 0xa0000, 0xb0000 (index enum mdp4_dma); CSC: 1 entries, stride 0x700; POST_BV: 3 entries, stride 4.

| Offset | Register | Fields |
|---|---|---|
| 0x93580 | DMA[i].CSC[j].POST_BV[k].VAL |  |

Array: DMA: instances at 0x90000, 0xa0000, 0xb0000 (index enum mdp4_dma); CSC: 1 entries, stride 0x700; PRE_LV: 6 entries, stride 4.

| Offset | Register | Fields |
|---|---|---|
| 0x93600 | DMA[i].CSC[j].PRE_LV[k].VAL |  |

Array: DMA: instances at 0x90000, 0xa0000, 0xb0000 (index enum mdp4_dma); CSC: 1 entries, stride 0x700; POST_LV: 6 entries, stride 4.

| Offset | Register | Fields |
|---|---|---|
| 0x93680 | DMA[i].CSC[j].POST_LV[k].VAL |  |

Array: PIPE: 6 entries, stride 0x10000 (index enum mdp4_pipe).

| Offset | Register | Fields |
|---|---|---|
| 0x20000 | PIPE[i].SRC_SIZE | `HEIGHT`[31:16]; `WIDTH`[15:0] |
| 0x20004 | PIPE[i].SRC_XY | `Y`[31:16]; `X`[15:0] |
| 0x20008 | PIPE[i].DST_SIZE | `HEIGHT`[31:16]; `WIDTH`[15:0] |
| 0x2000C | PIPE[i].DST_XY | `Y`[31:16]; `X`[15:0] |
| 0x20010 | PIPE[i].SRCP0_BASE |  |
| 0x20014 | PIPE[i].SRCP1_BASE |  |
| 0x20018 | PIPE[i].SRCP2_BASE |  |
| 0x2001C | PIPE[i].SRCP3_BASE |  |
| 0x20040 | PIPE[i].SRC_STRIDE_A | `P1`[31:16]; `P0`[15:0] |
| 0x20044 | PIPE[i].SRC_STRIDE_B | `P3`[31:16]; `P2`[15:0] |
| 0x20048 | PIPE[i].SSTILE_FRAME_SIZE | `HEIGHT`[31:16]; `WIDTH`[15:0] |
| 0x20050 | PIPE[i].SRC_FORMAT | `FRAME_FORMAT`[30:29] (0=FRAME_LINEAR, 1=FRAME_TILE_ARGB_4X4, 2=FRAME_TILE_YCBCR_420); `CHROMA_SAMP`[27:26] (0=CHROMA_FULL, 1=CHROMA_H2V1, 2=CHROMA_H1V2, 3=CHROMA_420); `SOLID_FILL`[22]; `FETCH_PLANES`[20:19]; `UNPACK_ALIGN_MSB`[18]; `UNPACK_TIGHT`[17]; `UNPACK_COUNT`[14:13]; `ROTATED_90`[12]; `CPP`[10:9] (8bit characters per pixel minus 1); `ALPHA_ENABLE`[8]; `A_BPC`[7:6] (0=BPC1A, 1=BPC4A, 2=BPC6A, 3=BPC8A); `R_BPC`[5:4] (0=BPC4, 1=BPC5, 2=BPC6, 3=BPC8); `B_BPC`[3:2] (0=BPC4, 1=BPC5, 2=BPC6, 3=BPC8); `G_BPC`[1:0] (0=BPC4, 1=BPC5, 2=BPC6, 3=BPC8) |
| 0x20054 | PIPE[i].SRC_UNPACK | `ELEM3`[31:24]; `ELEM2`[23:16]; `ELEM1`[15:8]; `ELEM0`[7:0] |
| 0x20058 | PIPE[i].OP_MODE | `DEINT_ODD_REF`[19]; `DEINT_EN`[18]; `IGC_LUT_EN`[16]; `DITHER_EN`[15]; `FLIP_UD`[14]; `FLIP_LR`[13]; `CSC_EN`[11]; `DST_YCBCR`[10]; `SRC_YCBCR`[9]; `SCALEY_UNIT_SEL`[5:4] (0=SCALE_FIR, 1=SCALE_MN_PHASE, 2=SCALE_PIXEL_RPT); `SCALEX_UNIT_SEL`[3:2] (0=SCALE_FIR, 1=SCALE_MN_PHASE, 2=SCALE_PIXEL_RPT); `SCALEY_EN`[1]; `SCALEX_EN`[0] |
| 0x2005C | PIPE[i].PHASEX_STEP |  |
| 0x20060 | PIPE[i].PHASEY_STEP |  |
| 0x21004 | PIPE[i].FETCH_CONFIG |  |
| 0x21008 | PIPE[i].SOLID_COLOR |  |

Array: PIPE: 6 entries, stride 0x10000 (index enum mdp4_pipe); CSC: 1 entries, stride 0x700; MV: 9 entries, stride 4.

| Offset | Register | Fields |
|---|---|---|
| 0x24400 | PIPE[i].CSC[j].MV[k].VAL |  |

Array: PIPE: 6 entries, stride 0x10000 (index enum mdp4_pipe); CSC: 1 entries, stride 0x700; PRE_BV: 3 entries, stride 4.

| Offset | Register | Fields |
|---|---|---|
| 0x24500 | PIPE[i].CSC[j].PRE_BV[k].VAL |  |

Array: PIPE: 6 entries, stride 0x10000 (index enum mdp4_pipe); CSC: 1 entries, stride 0x700; POST_BV: 3 entries, stride 4.

| Offset | Register | Fields |
|---|---|---|
| 0x24580 | PIPE[i].CSC[j].POST_BV[k].VAL |  |

Array: PIPE: 6 entries, stride 0x10000 (index enum mdp4_pipe); CSC: 1 entries, stride 0x700; PRE_LV: 6 entries, stride 4.

| Offset | Register | Fields |
|---|---|---|
| 0x24600 | PIPE[i].CSC[j].PRE_LV[k].VAL |  |

Array: PIPE: 6 entries, stride 0x10000 (index enum mdp4_pipe); CSC: 1 entries, stride 0x700; POST_LV: 6 entries, stride 4.

| Offset | Register | Fields |
|---|---|---|
| 0x24680 | PIPE[i].CSC[j].POST_LV[k].VAL |  |

Array: LCDC: 1 entries, stride 0x1000.

| Offset | Register | Fields |
|---|---|---|
| 0xC0000 | LCDC[i].ENABLE |  |
| 0xC0004 | LCDC[i].HSYNC_CTRL | `PERIOD`[31:16]; `PULSEW`[15:0] |
| 0xC0008 | LCDC[i].VSYNC_PERIOD | uint |
| 0xC000C | LCDC[i].VSYNC_LEN | uint |
| 0xC0010 | LCDC[i].DISPLAY_HCTRL | `END`[31:16]; `START`[15:0] |
| 0xC0014 | LCDC[i].DISPLAY_VSTART | uint |
| 0xC0018 | LCDC[i].DISPLAY_VEND | uint |
| 0xC001C | LCDC[i].ACTIVE_HCTL | `ACTIVE_START_X`[31]; `END`[30:16]; `START`[14:0] |
| 0xC0020 | LCDC[i].ACTIVE_VSTART | uint |
| 0xC0024 | LCDC[i].ACTIVE_VEND | uint |
| 0xC0028 | LCDC[i].BORDER_CLR |  |
| 0xC002C | LCDC[i].UNDERFLOW_CLR | `ENABLE_RECOVERY`[31]; `COLOR`[23:0] |
| 0xC0030 | LCDC[i].HSYNC_SKEW |  |
| 0xC0034 | LCDC[i].TEST_CNTL |  |
| 0xC0038 | LCDC[i].CTRL_POLARITY | `DATA_EN_LOW`[2]; `VSYNC_LOW`[1]; `HSYNC_LOW`[0] |

| Offset | Register | Fields |
|---|---|---|
| 0xC2000 | LCDC_LVDS_INTF_CTL | `CH2_CLK_LANE_EN`[17]; `CH1_CLK_LANE_EN`[16]; `CH2_DATA_LANE3_EN`[15]; `CH2_DATA_LANE2_EN`[14]; `CH2_DATA_LANE1_EN`[13]; `CH2_DATA_LANE0_EN`[12]; `CH1_DATA_LANE3_EN`[11]; `CH1_DATA_LANE2_EN`[10]; `CH1_DATA_LANE1_EN`[9]; `CH1_DATA_LANE0_EN`[8]; `ENABLE`[7]; `CH2_RES_BIT`[6]; `CH1_RES_BIT`[5]; `CH_SWAP`[4]; `RGB_OUT`[3]; `MODE_SEL`[2] |

Array: LCDC_LVDS_MUX_CTL: 4 entries, stride 0x8.

| Offset | Register | Fields |
|---|---|---|
| 0xC2014 | LCDC_LVDS_MUX_CTL[i].3_TO_0 | `BIT3`[31:24]; `BIT2`[23:16]; `BIT1`[15:8]; `BIT0`[7:0] |
| 0xC2018 | LCDC_LVDS_MUX_CTL[i].6_TO_4 | `BIT6`[23:16]; `BIT5`[15:8]; `BIT4`[7:0] |

| Offset | Register | Fields |
|---|---|---|
| 0xC2034 | LCDC_LVDS_PHY_RESET |  |
| 0xC3000 | LVDS_PHY_PLL_CTRL_0 |  |
| 0xC3004 | LVDS_PHY_PLL_CTRL_1 |  |
| 0xC3008 | LVDS_PHY_PLL_CTRL_2 |  |
| 0xC300C | LVDS_PHY_PLL_CTRL_3 |  |
| 0xC3014 | LVDS_PHY_PLL_CTRL_5 |  |
| 0xC3018 | LVDS_PHY_PLL_CTRL_6 |  |
| 0xC301C | LVDS_PHY_PLL_CTRL_7 |  |
| 0xC3020 | LVDS_PHY_PLL_CTRL_8 |  |
| 0xC3024 | LVDS_PHY_PLL_CTRL_9 |  |
| 0xC3080 | LVDS_PHY_PLL_LOCKED |  |
| 0xC3108 | LVDS_PHY_CFG2 |  |
| 0xC3100 | LVDS_PHY_CFG0 | `CHANNEL1`[7]; `CHANNEL0`[6]; `SERIALIZATION_ENBLE`[4] |

Array: DTV: 1 entries, stride 0x1000.

| Offset | Register | Fields |
|---|---|---|
| 0xD0000 | DTV[i].ENABLE |  |
| 0xD0004 | DTV[i].HSYNC_CTRL | `PERIOD`[31:16]; `PULSEW`[15:0] |
| 0xD0008 | DTV[i].VSYNC_PERIOD | uint |
| 0xD000C | DTV[i].VSYNC_LEN | uint |
| 0xD0018 | DTV[i].DISPLAY_HCTRL | `END`[31:16]; `START`[15:0] |
| 0xD001C | DTV[i].DISPLAY_VSTART | uint |
| 0xD0020 | DTV[i].DISPLAY_VEND | uint |
| 0xD002C | DTV[i].ACTIVE_HCTL | `ACTIVE_START_X`[31]; `END`[30:16]; `START`[14:0] |
| 0xD0030 | DTV[i].ACTIVE_VSTART | uint |
| 0xD0038 | DTV[i].ACTIVE_VEND | uint |
| 0xD0040 | DTV[i].BORDER_CLR |  |
| 0xD0044 | DTV[i].UNDERFLOW_CLR | `ENABLE_RECOVERY`[31]; `COLOR`[23:0] |
| 0xD0048 | DTV[i].HSYNC_SKEW |  |
| 0xD004C | DTV[i].TEST_CNTL |  |
| 0xD0050 | DTV[i].CTRL_POLARITY | `DATA_EN_LOW`[2]; `VSYNC_LOW`[1]; `HSYNC_LOW`[0] |

Array: DSI: 1 entries, stride 0x1000.

| Offset | Register | Fields |
|---|---|---|
| 0xE0000 | DSI[i].ENABLE |  |
| 0xE0004 | DSI[i].HSYNC_CTRL | `PERIOD`[31:16]; `PULSEW`[15:0] |
| 0xE0008 | DSI[i].VSYNC_PERIOD | uint |
| 0xE000C | DSI[i].VSYNC_LEN | uint |
| 0xE0010 | DSI[i].DISPLAY_HCTRL | `END`[31:16]; `START`[15:0] |
| 0xE0014 | DSI[i].DISPLAY_VSTART | uint |
| 0xE0018 | DSI[i].DISPLAY_VEND | uint |
| 0xE001C | DSI[i].ACTIVE_HCTL | `ACTIVE_START_X`[31]; `END`[30:16]; `START`[14:0] |
| 0xE0020 | DSI[i].ACTIVE_VSTART | uint |
| 0xE0024 | DSI[i].ACTIVE_VEND | uint |
| 0xE0028 | DSI[i].BORDER_CLR |  |
| 0xE002C | DSI[i].UNDERFLOW_CLR | `ENABLE_RECOVERY`[31]; `COLOR`[23:0] |
| 0xE0030 | DSI[i].HSYNC_SKEW |  |
| 0xE0034 | DSI[i].TEST_CNTL |  |
| 0xE0038 | DSI[i].CTRL_POLARITY | `DATA_EN_LOW`[2]; `VSYNC_LOW`[1]; `HSYNC_LOW`[0] |

### Bitset MDP4_IRQ

| Bits | Field | Meaning |
|---|---|---|
| 0 | OVERLAY0_DONE | boolean |
| 1 | OVERLAY1_DONE | boolean |
| 2 | DMA_S_DONE | boolean |
| 3 | DMA_E_DONE | boolean |
| 4 | DMA_P_DONE | boolean |
| 5 | VG1_HISTOGRAM | boolean |
| 6 | VG2_HISTOGRAM | boolean |
| 7 | PRIMARY_VSYNC | boolean |
| 8 | PRIMARY_INTF_UDERRUN | boolean |
| 9 | EXTERNAL_VSYNC | boolean |
| 10 | EXTERNAL_INTF_UDERRUN | boolean |
| 11 | PRIMARY_RDPTR | boolean |
| 17 | DMA_P_HISTOGRAM | boolean |
| 26 | DMA_S_HISTOGRAM | boolean |
| 30 | OVERLAY2_DONE | boolean |

## MDP5 (from mdp5.xml)

| Offset | Register | Fields |
|---|---|---|
| 0x00000 | HW_VERSION | `MAJOR`[31:28]; `MINOR`[27:16]; `STEP`[15:0] |
| 0x00004 | DISP_INTF_SEL | `INTF3`[31:24] (enum `mdp5_intf_type`); `INTF2`[23:16] (enum `mdp5_intf_type`); `INTF1`[15:8] (enum `mdp5_intf_type`); `INTF0`[7:0] (enum `mdp5_intf_type`) |
| 0x00010 | INTR_EN | see bitset `MDP5_IRQ` |
| 0x00014 | INTR_STATUS | see bitset `MDP5_IRQ` |
| 0x00018 | INTR_CLEAR | see bitset `MDP5_IRQ` |
| 0x0001C | HIST_INTR_EN |  |
| 0x00020 | HIST_INTR_STATUS |  |
| 0x00024 | HIST_INTR_CLEAR |  |
| 0x00028 | SPARE_0 | `SPLIT_DPL_SINGLE_FLUSH_EN`[0] |

Array: SMP_ALLOC_W: 8 entries, stride 4.

| Offset | Register | Fields |
|---|---|---|
| 0x00080 | SMP_ALLOC_W[i].REG | `CLIENT2`[23:16]; `CLIENT1`[15:8]; `CLIENT0`[7:0] |

Array: SMP_ALLOC_R: 8 entries, stride 4.

| Offset | Register | Fields |
|---|---|---|
| 0x00130 | SMP_ALLOC_R[i].REG | `CLIENT2`[23:16]; `CLIENT1`[15:8]; `CLIENT0`[7:0] |

Array: IGC: instances at 0x00200, 0x00210, 0x00220, 0x00300 (index enum mdp5_igc_type); LUT: 3 entries, stride 4.

| Offset | Register | Fields |
|---|---|---|
| 0x00200 | IGC[i].LUT[j].REG | `DISABLE_PIPE_2`[30]; `DISABLE_PIPE_1`[29]; `DISABLE_PIPE_0`[28]; `INDEX_UPDATE`[25]; `VAL`[11:0] |

| Offset | Register | Fields |
|---|---|---|
| 0x002F4 | SPLIT_DPL_EN |  |
| 0x002F8 | SPLIT_DPL_UPPER | `INTF2_SW_TRG_MUX`[8]; `INTF1_SW_TRG_MUX`[4]; `SMART_PANEL_FREE_RUN`[2]; `SMART_PANEL`[1] |
| 0x003F0 | SPLIT_DPL_LOWER | `INTF2_TG_SYNC`[8]; `INTF1_TG_SYNC`[4]; `SMART_PANEL_FREE_RUN`[2]; `SMART_PANEL`[1] |

Array: CTL instance base taken from the per-SoC catalog, offsets below are relative to it; LAYER: instances at 0x000, 0x004, 0x008, 0x00C, 0x010, 0x024.

| Offset | Register | Fields |
|---|---|---|
| 0x00000 | CTL[i].LAYER[j].REG | `RGB3`[31:29]; `VIG3`[28:26]; `CURSOR_OUT`[25]; `BORDER_COLOR`[24]; `DMA1`[23:21]; `DMA0`[20:18]; `RGB2`[17:15]; `RGB1`[14:12]; `RGB0`[11:9]; `VIG2`[8:6]; `VIG1`[5:3]; `VIG0`[2:0] |

Array: CTL instance base taken from the per-SoC catalog, offsets below are relative to it.

| Offset | Register | Fields |
|---|---|---|
| 0x00014 | CTL[i].OP | `PACK_3D`[21:20] (0=PACK_3D_FRAME_INT, 1=PACK_3D_H_ROW_INT, 2=PACK_3D_V_ROW_INT, 3=PACK_3D_COL_INT); `PACK_3D_ENABLE`[19]; `CMD_MODE`[17]; `INTF_NUM`[6:4] (enum `mdp5_intfnum`); `MODE`[3:0] (enum `mdp5_ctl_mode`) |
| 0x00018 | CTL[i].FLUSH | `TIMING_0`[31]; `TIMING_1`[30]; `TIMING_2`[29]; `TIMING_3`[28]; `CHROMADOWN_0`[26]; `CURSOR_1`[23]; `CURSOR_0`[22]; `DSPP3`[21]; `LM5`[20]; `RGB3`[19]; `VIG3`[18]; `CTL`[17]; `WB`[16]; `DSPP2`[15]; `DSPP1`[14]; `DSPP0`[13]; `DMA1`[12]; `DMA0`[11]; `LM4`[10]; `LM3`[9]; `LM2`[8]; `LM1`[7]; `LM0`[6]; `RGB2`[5]; `RGB1`[4]; `RGB0`[3]; `VIG2`[2]; `VIG1`[1]; `VIG0`[0] |
| 0x0001C | CTL[i].START |  |
| 0x00020 | CTL[i].PACK_3D |  |

Array: CTL instance base taken from the per-SoC catalog, offsets below are relative to it; LAYER_EXT: instances at 0x040, 0x044, 0x048, 0x04C, 0x050, 0x054.

| Offset | Register | Fields |
|---|---|---|
| 0x00040 | CTL[i].LAYER_EXT[j].REG | `CURSOR1`[29:26] (enum `mdp_mixer_stage_id`); `CURSOR0`[23:20] (enum `mdp_mixer_stage_id`); `DMA1_BIT3`[18]; `DMA0_BIT3`[16]; `RGB3_BIT3`[14]; `RGB2_BIT3`[12]; `RGB1_BIT3`[10]; `RGB0_BIT3`[8]; `VIG3_BIT3`[6]; `VIG2_BIT3`[4]; `VIG1_BIT3`[2]; `VIG0_BIT3`[0] |

Array: PIPE instance base taken from the per-SoC catalog (index enum mdp5_pipe), offsets below are relative to it.

| Offset | Register | Fields |
|---|---|---|
| 0x00200 | PIPE[i].OP_MODE | `CSC_DST_DATA_FORMAT`[19] (0=DATA_FORMAT_RGB, 1=DATA_FORMAT_YUV); `CSC_SRC_DATA_FORMAT`[18] (0=DATA_FORMAT_RGB, 1=DATA_FORMAT_YUV); `CSC_1_EN`[17] |
| 0x002C4 | PIPE[i].HIST_CTL_BASE |  |
| 0x002F0 | PIPE[i].HIST_LUT_BASE |  |
| 0x00300 | PIPE[i].HIST_LUT_SWAP |  |
| 0x00320 | PIPE[i].CSC_1_MATRIX_COEFF_0 | `COEFF_12`[28:16]; `COEFF_11`[12:0] |
| 0x00324 | PIPE[i].CSC_1_MATRIX_COEFF_1 | `COEFF_21`[28:16]; `COEFF_13`[12:0] |
| 0x00328 | PIPE[i].CSC_1_MATRIX_COEFF_2 | `COEFF_23`[28:16]; `COEFF_22`[12:0] |
| 0x0032C | PIPE[i].CSC_1_MATRIX_COEFF_3 | `COEFF_32`[28:16]; `COEFF_31`[12:0] |
| 0x00330 | PIPE[i].CSC_1_MATRIX_COEFF_4 | `COEFF_33`[12:0] |

Array: PIPE instance base taken from the per-SoC catalog (index enum mdp5_pipe), offsets below are relative to it; CSC_1_PRE_CLAMP: 3 entries, stride 4.

| Offset | Register | Fields |
|---|---|---|
| 0x00334 | PIPE[i].CSC_1_PRE_CLAMP[j].REG | `LOW`[15:8]; `HIGH`[7:0] |

Array: PIPE instance base taken from the per-SoC catalog (index enum mdp5_pipe), offsets below are relative to it; CSC_1_POST_CLAMP: 3 entries, stride 4.

| Offset | Register | Fields |
|---|---|---|
| 0x00340 | PIPE[i].CSC_1_POST_CLAMP[j].REG | `LOW`[15:8]; `HIGH`[7:0] |

Array: PIPE instance base taken from the per-SoC catalog (index enum mdp5_pipe), offsets below are relative to it; CSC_1_PRE_BIAS: 3 entries, stride 4.

| Offset | Register | Fields |
|---|---|---|
| 0x0034C | PIPE[i].CSC_1_PRE_BIAS[j].REG | `VALUE`[8:0] |

Array: PIPE instance base taken from the per-SoC catalog (index enum mdp5_pipe), offsets below are relative to it; CSC_1_POST_BIAS: 3 entries, stride 4.

| Offset | Register | Fields |
|---|---|---|
| 0x00358 | PIPE[i].CSC_1_POST_BIAS[j].REG | `VALUE`[8:0] |

Array: PIPE instance base taken from the per-SoC catalog (index enum mdp5_pipe), offsets below are relative to it.

| Offset | Register | Fields |
|---|---|---|
| 0x00000 | PIPE[i].SRC_SIZE | `HEIGHT`[31:16]; `WIDTH`[15:0] |
| 0x00004 | PIPE[i].SRC_IMG_SIZE | `HEIGHT`[31:16]; `WIDTH`[15:0] |
| 0x00008 | PIPE[i].SRC_XY | `Y`[31:16]; `X`[15:0] |
| 0x0000C | PIPE[i].OUT_SIZE | `HEIGHT`[31:16]; `WIDTH`[15:0] |
| 0x00010 | PIPE[i].OUT_XY | `Y`[31:16]; `X`[15:0] |
| 0x00014 | PIPE[i].SRC0_ADDR |  |
| 0x00018 | PIPE[i].SRC1_ADDR |  |
| 0x0001C | PIPE[i].SRC2_ADDR |  |
| 0x00020 | PIPE[i].SRC3_ADDR |  |
| 0x00024 | PIPE[i].SRC_STRIDE_A | `P1`[31:16]; `P0`[15:0] |
| 0x00028 | PIPE[i].SRC_STRIDE_B | `P3`[31:16]; `P2`[15:0] |
| 0x0002C | PIPE[i].STILE_FRAME_SIZE |  |
| 0x00030 | PIPE[i].SRC_FORMAT | `CHROMA_SAMP`[24:23] (0=CHROMA_FULL, 1=CHROMA_H2V1, 2=CHROMA_H1V2, 3=CHROMA_420); `FETCH_TYPE`[20:19] (0=MDP_PLANE_INTERLEAVED, 1=MDP_PLANE_PLANAR, 2=MDP_PLANE_PSEUDO_PLANAR); `UNPACK_ALIGN_MSB`[18]; `UNPACK_TIGHT`[17]; `UNPACK_COUNT`[13:12]; `ROT90`[11]; `CPP`[10:9] (8bit characters per pixel minus 1); `ALPHA_ENABLE`[8]; `A_BPC`[7:6] (0=BPC1A, 1=BPC4A, 2=BPC6A, 3=BPC8A); `R_BPC`[5:4] (0=BPC4, 1=BPC5, 2=BPC6, 3=BPC8); `B_BPC`[3:2] (0=BPC4, 1=BPC5, 2=BPC6, 3=BPC8); `G_BPC`[1:0] (0=BPC4, 1=BPC5, 2=BPC6, 3=BPC8) |
| 0x00034 | PIPE[i].SRC_UNPACK | `ELEM3`[31:24]; `ELEM2`[23:16]; `ELEM1`[15:8]; `ELEM0`[7:0] |
| 0x00038 | PIPE[i].SRC_OP_MODE | `SW_PIX_EXT_OVERRIDE`[31]; `DEINTERLACE_ODD`[23]; `DEINTERLACE`[22]; `IGC_ROM_1`[18]; `IGC_ROM_0`[17]; `IGC_EN`[16]; `FLIP_UD`[14]; `FLIP_LR`[13]; `BWC`[2:1] (0=BWC_LOSSLESS, 1=BWC_Q_HIGH, 2=BWC_Q_MED); `BWC_EN`[0] |
| 0x0003C | PIPE[i].SRC_CONSTANT_COLOR |  |
| 0x00048 | PIPE[i].FETCH_CONFIG |  |
| 0x0004C | PIPE[i].VC1_RANGE |  |
| 0x00050 | PIPE[i].REQPRIO_FIFO_WM_0 |  |
| 0x00054 | PIPE[i].REQPRIO_FIFO_WM_1 |  |
| 0x00058 | PIPE[i].REQPRIO_FIFO_WM_2 |  |
| 0x00070 | PIPE[i].SRC_ADDR_SW_STATUS |  |
| 0x000A4 | PIPE[i].CURRENT_SRC0_ADDR |  |
| 0x000A8 | PIPE[i].CURRENT_SRC1_ADDR |  |
| 0x000AC | PIPE[i].CURRENT_SRC2_ADDR |  |
| 0x000B0 | PIPE[i].CURRENT_SRC3_ADDR |  |
| 0x000B4 | PIPE[i].DECIMATION | `HORZ`[15:8]; `VERT`[7:0] |

Array: PIPE instance base taken from the per-SoC catalog (index enum mdp5_pipe), offsets below are relative to it; SW_PIX_EXT: instances at 0x100, 0x110, 0x120 (index enum mdp_component_type).

| Offset | Register | Fields |
|---|---|---|
| 0x00100 | PIPE[i].SW_PIX_EXT[j].LR | `RIGHT_OVF`[31:24] (signed); `RIGHT_RPT`[23:16]; `LEFT_OVF`[15:8] (signed); `LEFT_RPT`[7:0] |
| 0x00104 | PIPE[i].SW_PIX_EXT[j].TB | `BOTTOM_OVF`[31:24] (signed); `BOTTOM_RPT`[23:16]; `TOP_OVF`[15:8] (signed); `TOP_RPT`[7:0] |
| 0x00108 | PIPE[i].SW_PIX_EXT[j].REQ_PIXELS | `TOP_BOTTOM`[31:16]; `LEFT_RIGHT`[15:0] |

Array: PIPE instance base taken from the per-SoC catalog (index enum mdp5_pipe), offsets below are relative to it.

| Offset | Register | Fields |
|---|---|---|
| 0x00204 | PIPE[i].SCALE_CONFIG | `SCALEY_FILTER_COMP_3`[19:18] (0=SCALE_FILTER_NEAREST, 1=SCALE_FILTER_BIL, 2=SCALE_FILTER_PCMN, 3=SCALE_FILTER_CA); `SCALEX_FILTER_COMP_3`[17:16] (0=SCALE_FILTER_NEAREST, 1=SCALE_FILTER_BIL, 2=SCALE_FILTER_PCMN, 3=SCALE_FILTER_CA); `SCALEY_FILTER_COMP_1_2`[15:14] (0=SCALE_FILTER_NEAREST, 1=SCALE_FILTER_BIL, 2=SCALE_FILTER_PCMN, 3=SCALE_FILTER_CA); `SCALEX_FILTER_COMP_1_2`[13:12] (0=SCALE_FILTER_NEAREST, 1=SCALE_FILTER_BIL, 2=SCALE_FILTER_PCMN, 3=SCALE_FILTER_CA); `SCALEY_FILTER_COMP_0`[11:10] (0=SCALE_FILTER_NEAREST, 1=SCALE_FILTER_BIL, 2=SCALE_FILTER_PCMN, 3=SCALE_FILTER_CA); `SCALEX_FILTER_COMP_0`[9:8] (0=SCALE_FILTER_NEAREST, 1=SCALE_FILTER_BIL, 2=SCALE_FILTER_PCMN, 3=SCALE_FILTER_CA); `SCALEY_EN`[1]; `SCALEX_EN`[0] |
| 0x00210 | PIPE[i].SCALE_PHASE_STEP_X |  |
| 0x00214 | PIPE[i].SCALE_PHASE_STEP_Y |  |
| 0x00218 | PIPE[i].SCALE_CR_PHASE_STEP_X |  |
| 0x0021C | PIPE[i].SCALE_CR_PHASE_STEP_Y |  |
| 0x00220 | PIPE[i].SCALE_INIT_PHASE_X |  |
| 0x00224 | PIPE[i].SCALE_INIT_PHASE_Y |  |

Array: LM instance base taken from the per-SoC catalog, offsets below are relative to it.

| Offset | Register | Fields |
|---|---|---|
| 0x00000 | LM[i].BLEND_COLOR_OUT | `SPLIT_LEFT_RIGHT`[31]; `STAGE6_FG_ALPHA`[7]; `STAGE5_FG_ALPHA`[6]; `STAGE4_FG_ALPHA`[5]; `STAGE3_FG_ALPHA`[4]; `STAGE2_FG_ALPHA`[3]; `STAGE1_FG_ALPHA`[2]; `STAGE0_FG_ALPHA`[1] |
| 0x00004 | LM[i].OUT_SIZE | `HEIGHT`[31:16]; `WIDTH`[15:0] |
| 0x00008 | LM[i].BORDER_COLOR_0 |  |
| 0x00010 | LM[i].BORDER_COLOR_1 |  |

Array: LM instance base taken from the per-SoC catalog, offsets below are relative to it; BLEND: instances at 0x020, 0x050, 0x080, 0x0B0, 0x230, 0x260, 0x290.

| Offset | Register | Fields |
|---|---|---|
| 0x00020 | LM[i].BLEND[j].OP_MODE | `BG_TRANSP_EN`[13]; `BG_INV_MOD_ALPHA`[12]; `BG_MOD_ALPHA`[11]; `BG_INV_ALPHA`[10]; `BG_ALPHA`[9:8] (0=FG_CONST, 1=BG_CONST, 2=FG_PIXEL, 3=BG_PIXEL); `FG_TRANSP_EN`[5]; `FG_INV_MOD_ALPHA`[4]; `FG_MOD_ALPHA`[3]; `FG_INV_ALPHA`[2]; `FG_ALPHA`[1:0] (0=FG_CONST, 1=BG_CONST, 2=FG_PIXEL, 3=BG_PIXEL) |
| 0x00024 | LM[i].BLEND[j].FG_ALPHA |  |
| 0x00028 | LM[i].BLEND[j].BG_ALPHA |  |
| 0x0002C | LM[i].BLEND[j].FG_TRANSP_LOW0 |  |
| 0x00030 | LM[i].BLEND[j].FG_TRANSP_LOW1 |  |
| 0x00034 | LM[i].BLEND[j].FG_TRANSP_HIGH0 |  |
| 0x00038 | LM[i].BLEND[j].FG_TRANSP_HIGH1 |  |
| 0x0003C | LM[i].BLEND[j].BG_TRANSP_LOW0 |  |
| 0x00040 | LM[i].BLEND[j].BG_TRANSP_LOW1 |  |
| 0x00044 | LM[i].BLEND[j].BG_TRANSP_HIGH0 |  |
| 0x00048 | LM[i].BLEND[j].BG_TRANSP_HIGH1 |  |

Array: LM instance base taken from the per-SoC catalog, offsets below are relative to it.

| Offset | Register | Fields |
|---|---|---|
| 0x000E0 | LM[i].CURSOR_IMG_SIZE | `SRC_H`[31:16]; `SRC_W`[15:0] |
| 0x000E4 | LM[i].CURSOR_SIZE | `ROI_H`[31:16]; `ROI_W`[15:0] |
| 0x000E8 | LM[i].CURSOR_XY | `SRC_Y`[31:16]; `SRC_X`[15:0] |
| 0x000DC | LM[i].CURSOR_STRIDE | `STRIDE`[15:0] |
| 0x000EC | LM[i].CURSOR_FORMAT | `FORMAT`[2:0] (0=CURSOR_FMT_ARGB8888, 2=CURSOR_FMT_ARGB1555, 4=CURSOR_FMT_ARGB4444) |
| 0x000F0 | LM[i].CURSOR_BASE_ADDR |  |
| 0x000F4 | LM[i].CURSOR_START_XY | `Y_START`[31:16]; `X_START`[15:0] |
| 0x000F8 | LM[i].CURSOR_BLEND_CONFIG | `BLEND_TRANSP_EN`[3]; `BLEND_ALPHA_SEL`[2:1] (0=CURSOR_ALPHA_CONST, 2=CURSOR_ALPHA_PER_PIXEL); `BLEND_EN`[0] |
| 0x000FC | LM[i].CURSOR_BLEND_PARAM |  |
| 0x00100 | LM[i].CURSOR_BLEND_TRANSP_LOW0 |  |
| 0x00104 | LM[i].CURSOR_BLEND_TRANSP_LOW1 |  |
| 0x00108 | LM[i].CURSOR_BLEND_TRANSP_HIGH0 |  |
| 0x0010C | LM[i].CURSOR_BLEND_TRANSP_HIGH1 |  |
| 0x00110 | LM[i].GC_LUT_BASE |  |

Array: DSPP instance base taken from the per-SoC catalog, offsets below are relative to it.

| Offset | Register | Fields |
|---|---|---|
| 0x00000 | DSPP[i].OP_MODE | `GAMUT_ORDER`[24]; `GAMUT_EN`[23]; `PA_EN`[20]; `HIST_LUT_EN`[19]; `AUTO_CLEAR`[17]; `HIST_EN`[16]; `DITHER_EN`[8]; `PCC_EN`[4]; `IGC_TBL_IDX`[3:1]; `IGC_LUT_EN`[0] |
| 0x00030 | DSPP[i].PCC_BASE |  |
| 0x00150 | DSPP[i].DITHER_DEPTH |  |
| 0x00210 | DSPP[i].HIST_CTL_BASE |  |
| 0x00230 | DSPP[i].HIST_LUT_BASE |  |
| 0x00234 | DSPP[i].HIST_LUT_SWAP |  |
| 0x00238 | DSPP[i].PA_BASE |  |
| 0x002DC | DSPP[i].GAMUT_BASE |  |
| 0x002B0 | DSPP[i].GC_BASE |  |

Array: PP instance base taken from the per-SoC catalog, offsets below are relative to it.

| Offset | Register | Fields |
|---|---|---|
| 0x00000 | PP[i].TEAR_CHECK_EN |  |
| 0x00004 | PP[i].SYNC_CONFIG_VSYNC | `IN_EN`[20]; `COUNTER_EN`[19]; `COUNT`[18:0] |
| 0x00008 | PP[i].SYNC_CONFIG_HEIGHT |  |
| 0x0000C | PP[i].SYNC_WRCOUNT | `FRAME_COUNT`[31:16]; `LINE_COUNT`[15:0] |
| 0x00010 | PP[i].VSYNC_INIT_VAL |  |
| 0x00014 | PP[i].INT_COUNT_VAL | `FRAME_COUNT`[31:16]; `LINE_COUNT`[15:0] |
| 0x00018 | PP[i].SYNC_THRESH | `CONTINUE`[31:16]; `START`[15:0] |
| 0x0001C | PP[i].START_POS |  |
| 0x00020 | PP[i].RD_PTR_IRQ |  |
| 0x00024 | PP[i].WR_PTR_IRQ |  |
| 0x00028 | PP[i].OUT_LINE_COUNT |  |
| 0x0002C | PP[i].PP_LINE_COUNT |  |
| 0x00030 | PP[i].AUTOREFRESH_CONFIG |  |
| 0x00034 | PP[i].FBC_MODE |  |
| 0x00038 | PP[i].FBC_BUDGET_CTL |  |
| 0x0003C | PP[i].FBC_LOSSY_MODE |  |

Array: WB instance base taken from the per-SoC catalog, offsets below are relative to it.

| Offset | Register | Fields |
|---|---|---|
| 0x00000 | WB[i].DST_FORMAT | `FRAME_FORMAT`[31:30]; `DST_CHROMA_SITE`[29:26]; `DST_CHROMA_SAMP`[25:23]; `DST_DITHER_EN`[22]; `WRITE_PLANES`[20:19]; `PACK_ALIGN_MSB`[18]; `PACK_TIGHT`[17]; `DST_ALPHA_X`[14]; `PACK_COUNT`[13:12]; `DST_BPP`[10:9]; `DSTC3_EN`[8]; `DSTC3_OUT`[7:6]; `DSTC2_OUT`[5:4]; `DSTC1_OUT`[3:2]; `DSTC0_OUT`[1:0] |
| 0x00004 | WB[i].DST_OP_MODE | `CHROMA_DWN_SAMPLE_V_MTHD`[14]; `CHROMA_DWN_SAMPLE_H_MTHD`[13]; `CHROMA_DWN_SAMPLE_FORMAT`[12]; `CHROMA_DWN_SAMPLE_EN`[11]; `CSC_DST_DATA_FORMAT`[10]; `CSC_SRC_DATA_FORMAT`[9]; `CSC_EN`[8]; `ROT_EN`[6]; `ROT_MODE`[5]; `BLOCK_SIZE`[4]; `BWC_ENC_OP`[2:1]; `BWC_ENC_EN`[0] |
| 0x00008 | WB[i].DST_PACK_PATTERN | `ELEMENT3`[25:24]; `ELEMENT2`[17:16]; `ELEMENT1`[9:8]; `ELEMENT0`[1:0] |
| 0x0000C | WB[i].DST0_ADDR |  |
| 0x00010 | WB[i].DST1_ADDR |  |
| 0x00014 | WB[i].DST2_ADDR |  |
| 0x00018 | WB[i].DST3_ADDR |  |
| 0x0001C | WB[i].DST_YSTRIDE0 | `DST1_YSTRIDE`[31:16]; `DST0_YSTRIDE`[15:0] |
| 0x00020 | WB[i].DST_YSTRIDE1 | `DST3_YSTRIDE`[31:16]; `DST2_YSTRIDE`[15:0] |
| 0x00024 | WB[i].DST_DITHER_BITDEPTH |  |
| 0x00030 | WB[i].DITHER_MATRIX_ROW0 |  |
| 0x00034 | WB[i].DITHER_MATRIX_ROW1 |  |
| 0x00038 | WB[i].DITHER_MATRIX_ROW2 |  |
| 0x0003C | WB[i].DITHER_MATRIX_ROW3 |  |
| 0x00048 | WB[i].DST_WRITE_CONFIG |  |
| 0x00050 | WB[i].ROTATION_DNSCALER |  |
| 0x00060 | WB[i].N16_INIT_PHASE_X_0_3 |  |
| 0x00064 | WB[i].N16_INIT_PHASE_X_1_2 |  |
| 0x00068 | WB[i].N16_INIT_PHASE_Y_0_3 |  |
| 0x0006C | WB[i].N16_INIT_PHASE_Y_1_2 |  |
| 0x00074 | WB[i].OUT_SIZE | `DST_H`[31:16]; `DST_W`[15:0] |
| 0x00078 | WB[i].ALPHA_X_VALUE |  |
| 0x00260 | WB[i].CSC_MATRIX_COEFF_0 | `COEFF_12`[28:16]; `COEFF_11`[12:0] |
| 0x00264 | WB[i].CSC_MATRIX_COEFF_1 | `COEFF_21`[28:16]; `COEFF_13`[12:0] |
| 0x00268 | WB[i].CSC_MATRIX_COEFF_2 | `COEFF_23`[28:16]; `COEFF_22`[12:0] |
| 0x0026C | WB[i].CSC_MATRIX_COEFF_3 | `COEFF_32`[28:16]; `COEFF_31`[12:0] |
| 0x00270 | WB[i].CSC_MATRIX_COEFF_4 | `COEFF_33`[12:0] |

Array: WB instance base taken from the per-SoC catalog, offsets below are relative to it; CSC_COMP_PRECLAMP: 3 entries, stride 4.

| Offset | Register | Fields |
|---|---|---|
| 0x00274 | WB[i].CSC_COMP_PRECLAMP[j].REG | `LOW`[15:8]; `HIGH`[7:0] |

Array: WB instance base taken from the per-SoC catalog, offsets below are relative to it; CSC_COMP_POSTCLAMP: 3 entries, stride 4.

| Offset | Register | Fields |
|---|---|---|
| 0x00280 | WB[i].CSC_COMP_POSTCLAMP[j].REG | `LOW`[15:8]; `HIGH`[7:0] |

Array: WB instance base taken from the per-SoC catalog, offsets below are relative to it; CSC_COMP_PREBIAS: 3 entries, stride 4.

| Offset | Register | Fields |
|---|---|---|
| 0x0028C | WB[i].CSC_COMP_PREBIAS[j].REG | `VALUE`[8:0] |

Array: WB instance base taken from the per-SoC catalog, offsets below are relative to it; CSC_COMP_POSTBIAS: 3 entries, stride 4.

| Offset | Register | Fields |
|---|---|---|
| 0x00298 | WB[i].CSC_COMP_POSTBIAS[j].REG | `VALUE`[8:0] |

Array: INTF instance base taken from the per-SoC catalog, offsets below are relative to it.

| Offset | Register | Fields |
|---|---|---|
| 0x00000 | INTF[i].TIMING_ENGINE_EN |  |
| 0x00004 | INTF[i].CONFIG |  |
| 0x00008 | INTF[i].HSYNC_CTL | `PERIOD`[31:16]; `PULSEW`[15:0] |
| 0x0000C | INTF[i].VSYNC_PERIOD_F0 | uint |
| 0x00010 | INTF[i].VSYNC_PERIOD_F1 | uint |
| 0x00014 | INTF[i].VSYNC_LEN_F0 | uint |
| 0x00018 | INTF[i].VSYNC_LEN_F1 | uint |
| 0x0001C | INTF[i].DISPLAY_VSTART_F0 | uint |
| 0x00020 | INTF[i].DISPLAY_VSTART_F1 | uint |
| 0x00024 | INTF[i].DISPLAY_VEND_F0 | uint |
| 0x00028 | INTF[i].DISPLAY_VEND_F1 | uint |
| 0x0002C | INTF[i].ACTIVE_VSTART_F0 | `ACTIVE_V_ENABLE`[31]; `VAL`[30:0] |
| 0x00030 | INTF[i].ACTIVE_VSTART_F1 | `VAL`[30:0] |
| 0x00034 | INTF[i].ACTIVE_VEND_F0 | uint |
| 0x00038 | INTF[i].ACTIVE_VEND_F1 | uint |
| 0x0003C | INTF[i].DISPLAY_HCTL | `END`[31:16]; `START`[15:0] |
| 0x00040 | INTF[i].ACTIVE_HCTL | `ACTIVE_H_ENABLE`[31]; `END`[30:16]; `START`[14:0] |
| 0x00044 | INTF[i].BORDER_COLOR |  |
| 0x00048 | INTF[i].UNDERFLOW_COLOR |  |
| 0x0004C | INTF[i].HSYNC_SKEW |  |
| 0x00050 | INTF[i].POLARITY_CTL | `DATA_EN_LOW`[2]; `VSYNC_LOW`[1]; `HSYNC_LOW`[0] |
| 0x00054 | INTF[i].TEST_CTL |  |
| 0x00058 | INTF[i].TP_COLOR0 |  |
| 0x0005C | INTF[i].TP_COLOR1 |  |
| 0x00084 | INTF[i].DSI_CMD_MODE_TRIGGER_EN |  |
| 0x00090 | INTF[i].PANEL_FORMAT | value: enum `mdp5_format` |
| 0x000A8 | INTF[i].FRAME_LINE_COUNT_EN |  |
| 0x000AC | INTF[i].FRAME_COUNT |  |
| 0x000B0 | INTF[i].LINE_COUNT |  |
| 0x000F0 | INTF[i].DEFLICKER_CONFIG |  |
| 0x000F4 | INTF[i].DEFLICKER_STRNG_COEFF |  |
| 0x000F8 | INTF[i].DEFLICKER_WEAK_COEFF |  |
| 0x00100 | INTF[i].TPG_ENABLE |  |
| 0x00104 | INTF[i].TPG_MAIN_CONTROL |  |
| 0x00108 | INTF[i].TPG_VIDEO_CONFIG |  |
| 0x0010C | INTF[i].TPG_COMPONENT_LIMITS |  |
| 0x00110 | INTF[i].TPG_RECTANGLE |  |
| 0x00114 | INTF[i].TPG_INITIAL_VALUE |  |
| 0x00118 | INTF[i].TPG_BLK_WHITE_PATTERN_FRAME |  |
| 0x0011C | INTF[i].TPG_RGB_MAPPING |  |

Array: AD instance base taken from the per-SoC catalog, offsets below are relative to it.

| Offset | Register | Fields |
|---|---|---|
| 0x00000 | AD[i].BYPASS |  |
| 0x00004 | AD[i].CTRL_0 |  |
| 0x00008 | AD[i].CTRL_1 |  |
| 0x0000C | AD[i].FRAME_SIZE |  |
| 0x00010 | AD[i].CON_CTRL_0 |  |
| 0x00014 | AD[i].CON_CTRL_1 |  |
| 0x00018 | AD[i].STR_MAN |  |
| 0x0001C | AD[i].VAR |  |
| 0x00020 | AD[i].DITH |  |
| 0x00024 | AD[i].DITH_CTRL |  |
| 0x00028 | AD[i].AMP_LIM |  |
| 0x0002C | AD[i].SLOPE |  |
| 0x00030 | AD[i].BW_LVL |  |
| 0x00034 | AD[i].LOGO_POS |  |
| 0x00038 | AD[i].LUT_FI |  |
| 0x0007C | AD[i].LUT_CC |  |
| 0x000C8 | AD[i].STR_LIM |  |
| 0x000CC | AD[i].CALIB_AB |  |
| 0x000D0 | AD[i].CALIB_CD |  |
| 0x000D4 | AD[i].MODE_SEL |  |
| 0x000D8 | AD[i].TFILT_CTRL |  |
| 0x000DC | AD[i].BL_MINMAX |  |
| 0x000E0 | AD[i].BL |  |
| 0x000E8 | AD[i].BL_MAX |  |
| 0x000EC | AD[i].AL |  |
| 0x000F0 | AD[i].AL_MIN |  |
| 0x000F4 | AD[i].AL_FILT |  |
| 0x000F8 | AD[i].CFG_BUF |  |
| 0x00100 | AD[i].LUT_AL |  |
| 0x00144 | AD[i].TARG_STR |  |
| 0x00148 | AD[i].START_CALC |  |
| 0x0014C | AD[i].STR_OUT |  |
| 0x00154 | AD[i].BL_OUT |  |
| 0x00158 | AD[i].CALC_DONE |  |

### Bitset MDP5_IRQ

| Bits | Field | Meaning |
|---|---|---|
| 0 | WB_0_DONE | boolean |
| 1 | WB_1_DONE | boolean |
| 4 | WB_2_DONE | boolean |
| 8 | PING_PONG_0_DONE | boolean |
| 9 | PING_PONG_1_DONE | boolean |
| 10 | PING_PONG_2_DONE | boolean |
| 11 | PING_PONG_3_DONE | boolean |
| 12 | PING_PONG_0_RD_PTR | boolean |
| 13 | PING_PONG_1_RD_PTR | boolean |
| 14 | PING_PONG_2_RD_PTR | boolean |
| 15 | PING_PONG_3_RD_PTR | boolean |
| 16 | PING_PONG_0_WR_PTR | boolean |
| 17 | PING_PONG_1_WR_PTR | boolean |
| 18 | PING_PONG_2_WR_PTR | boolean |
| 19 | PING_PONG_3_WR_PTR | boolean |
| 20 | PING_PONG_0_AUTO_REF | boolean |
| 21 | PING_PONG_1_AUTO_REF | boolean |
| 22 | PING_PONG_2_AUTO_REF | boolean |
| 23 | PING_PONG_3_AUTO_REF | boolean |
| 24 | INTF0_UNDER_RUN | boolean |
| 25 | INTF0_VSYNC | boolean |
| 26 | INTF1_UNDER_RUN | boolean |
| 27 | INTF1_VSYNC | boolean |
| 28 | INTF2_UNDER_RUN | boolean |
| 29 | INTF2_VSYNC | boolean |
| 30 | INTF3_UNDER_RUN | boolean |
| 31 | INTF3_VSYNC | boolean |

## Enumerations

### mdp5_ctl_mode

| Value | Name |
|---|---|
| 0 | MODE_NONE |
| 1 | MODE_WB_0_BLOCK |
| 2 | MODE_WB_1_BLOCK |
| 3 | MODE_WB_0_LINE |
| 4 | MODE_WB_1_LINE |
| 5 | MODE_WB_2_LINE |

### mdp5_intf_type

| Value | Name |
|---|---|
| 0x0 | INTF_DISABLED |
| 0x1 | INTF_DSI |
| 0x3 | INTF_HDMI |
| 0x5 | INTF_LCDC |
| 0x9 | INTF_eDP |
| 0x64 | INTF_VIRTUAL |
| 0x65 | INTF_WB |

### mdp5_intfnum

| Value | Name |
|---|---|
| 0 | NO_INTF |
| 1 | INTF0 |
| 2 | INTF1 |
| 3 | INTF2 |
| 4 | INTF3 |

### mdp5_pipe

| Value | Name |
|---|---|
| 0 | SSPP_NONE |
| 1 | SSPP_VIG0 |
| 2 | SSPP_VIG1 |
| 3 | SSPP_VIG2 |
| 4 | SSPP_RGB0 |
| 5 | SSPP_RGB1 |
| 6 | SSPP_RGB2 |
| 7 | SSPP_DMA0 |
| 8 | SSPP_DMA1 |
| 9 | SSPP_VIG3 |
| 10 | SSPP_RGB3 |
| 11 | SSPP_CURSOR0 |
| 12 | SSPP_CURSOR1 |

### mdp_mixer_stage_id

| Value | Name |
|---|---|
| 0 | STAGE_UNUSED |
| 1 | STAGE_BASE |
| 2 | STAGE0 |
| 3 | STAGE1 |
| 4 | STAGE2 |
| 5 | STAGE3 |
| 6 | STAGE4 |
| 7 | STAGE5 |
| 8 | STAGE6 |
| 8 | STAGE_MAX |

