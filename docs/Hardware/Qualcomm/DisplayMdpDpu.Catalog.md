# Qualcomm display: DPU hardware catalog per SoC

Generated from Linux `drivers/gpu/drm/msm/disp/dpu1/catalog/*.h` and `dpu_hw_catalog.c` (commit 21eda3ea).
One section per DPU core version (MDSS_HW_VERSION major.minor). All `base` values are byte offsets from the start of the
MDP register region (the `mdp` reg of the display controller node, i.e. MDSS base + 0x1000 on DPU >= 3.0 SoCs;
see the main document). `len` is the register span of the block. `IRQ(REG, bit)` names an interrupt status register
and bit (see DisplayMdpDpu.md, Interrupts). Feature names are bits of the per-block feature masks described in the
main document; composite masks (VIG_SDM845_MASK_SDMA and similar) are expanded in the "Feature masks" section.

## Feature masks

| Mask | Expands to |
|---|---|
| VIG_BASE_MASK | (DPU_SSPP_QOS / DPU_SSPP_CDP / DPU_SSPP_TS_PREFILL / DPU_SSPP_EXCL_RECT) |
| VIG_MASK | (VIG_BASE_MASK / DPU_SSPP_CSC_10BIT) |
| VIG_MSM8953_MASK | (DPU_SSPP_QOS / DPU_SSPP_SCALER_QSEED2 / DPU_SSPP_CSC) |
| VIG_MSM8996_MASK | (DPU_SSPP_QOS / DPU_SSPP_CDP / DPU_SSPP_TS_PREFILL / DPU_SSPP_SCALER_QSEED2 / DPU_SSPP_CSC) |
| VIG_MSM8998_MASK | (VIG_MASK / DPU_SSPP_SCALER_QSEED3_COMPATIBLE) |
| VIG_SDM845_MASK_NO_SDMA | (VIG_MASK / DPU_SSPP_SCALER_QSEED3_COMPATIBLE) |
| VIG_SDM845_MASK_SDMA | (VIG_SDM845_MASK_NO_SDMA / DPU_SSPP_SMART_DMA_V2) |
| VIG_QCM2290_MASK | (VIG_BASE_MASK) |
| DMA_MSM8953_MASK | (DPU_SSPP_QOS) |
| DMA_MSM8996_MASK | (DPU_SSPP_QOS / DPU_SSPP_TS_PREFILL / DPU_SSPP_CDP) |
| DMA_MSM8998_MASK | (DPU_SSPP_QOS / DPU_SSPP_TS_PREFILL / DPU_SSPP_TS_PREFILL_REC1 / DPU_SSPP_CDP / DPU_SSPP_EXCL_RECT) |
| VIG_SC7280_MASK | (VIG_SDM845_MASK_NO_SDMA / DPU_SSPP_INLINE_ROTATION) |
| VIG_SC7280_MASK_SDMA | (VIG_SC7280_MASK / DPU_SSPP_SMART_DMA_V2) |
| DMA_SDM845_MASK_NO_SDMA | (DPU_SSPP_QOS / DPU_SSPP_TS_PREFILL / DPU_SSPP_TS_PREFILL_REC1 / DPU_SSPP_CDP / DPU_SSPP_EXCL_RECT) |
| DMA_CURSOR_SDM845_MASK_NO_SDMA | (DMA_SDM845_MASK_NO_SDMA / DPU_SSPP_CURSOR) |
| DMA_SDM845_MASK_SDMA | (DMA_SDM845_MASK_NO_SDMA / DPU_SSPP_SMART_DMA_V2) |
| DMA_CURSOR_SDM845_MASK_SDMA | (DMA_CURSOR_SDM845_MASK_NO_SDMA / DPU_SSPP_SMART_DMA_V2) |
| DMA_CURSOR_MSM8996_MASK | (DMA_MSM8996_MASK / DPU_SSPP_CURSOR) |
| DMA_CURSOR_MSM8998_MASK | (DMA_MSM8998_MASK / DPU_SSPP_CURSOR) |
| RGB_MSM8953_MASK | (DPU_SSPP_QOS) |
| RGB_MSM8996_MASK | (DPU_SSPP_QOS / DPU_SSPP_CDP / DPU_SSPP_TS_PREFILL / DPU_SSPP_SCALER_RGB) |
| MIXER_MSM8998_MASK | (DPU_MIXER_SOURCESPLIT) |
| WB_SDM845_MASK | (DPU_WB_LINE_MODE / DPU_WB_UBWC / DPU_WB_YUV_CONFIG / DPU_WB_PIPE_ALPHA / DPU_WB_XY_ROI_OFFSET / DPU_WB_QOS / DPU_WB_QOS_8LVL / DPU_WB_CDP) |

## Shared sub-block, VBIF and QoS definitions (dpu_hw_catalog.c)

- `dpu_rot_sc7280_cfg_v2` (dpu_rotation_cfg): {rot_maxheight=1088, rot_num_formats=count(rotation_v2_formats), rot_format_list=rotation_v2_formats}
- `dpu_vig_sblk_qseed2` (dpu_sspp_sub_blks): _VIG_SBLK_QSEED2()
- `dpu_vig_sblk_noscale` (dpu_sspp_sub_blks): _VIG_SBLK_NOSCALE()
- `dpu_vig_sblk_qseed3_1_2` (dpu_sspp_sub_blks): _VIG_SBLK(SSPP_SCALER_VER(1, 2))
- `dpu_vig_sblk_qseed3_1_3` (dpu_sspp_sub_blks): _VIG_SBLK(SSPP_SCALER_VER(1, 3))
- `dpu_vig_sblk_qseed3_1_4` (dpu_sspp_sub_blks): _VIG_SBLK(SSPP_SCALER_VER(1, 4))
- `dpu_vig_sblk_qseed3_2_4` (dpu_sspp_sub_blks): _VIG_SBLK(SSPP_SCALER_VER(2, 4))
- `dpu_vig_sblk_qseed3_3_0` (dpu_sspp_sub_blks): _VIG_SBLK(SSPP_SCALER_VER(3, 0))
- `dpu_vig_sblk_qseed3_3_0_rot_v2` (dpu_sspp_sub_blks): _VIG_SBLK_ROT(SSPP_SCALER_VER(3, 0), &dpu_rot_sc7280_cfg_v2)
- `dpu_vig_sblk_qseed3_3_1` (dpu_sspp_sub_blks): _VIG_SBLK(SSPP_SCALER_VER(3, 1))
- `dpu_vig_sblk_qseed3_3_2` (dpu_sspp_sub_blks): _VIG_SBLK(SSPP_SCALER_VER(3, 2))
- `dpu_vig_sblk_qseed3_3_3` (dpu_sspp_sub_blks): _VIG_SBLK(SSPP_SCALER_VER(3, 3))
- `dpu_vig_sblk_qseed3_3_4` (dpu_sspp_sub_blks): _VIG_SBLK(SSPP_SCALER_VER(3, 4))
- `dpu_vig_sblk_qseed3_3_5` (dpu_sspp_sub_blks): _VIG_SBLK_REC0_REC1(SSPP_SCALER_VER(3, 5))
- `dpu_rgb_sblk` (dpu_sspp_sub_blks): _RGB_SBLK()
- `dpu_dma_sblk` (dpu_sspp_sub_blks): _DMA_SBLK()
- `dpu_dma_sblk_v13` (dpu_sspp_sub_blks): _DMA_SBLK_V13()
- `msm8998_lm_sblk` (dpu_lm_sub_blks): {maxblendstages=7, blendstage_base={0x20, 0x50, 0x80, 0xb0, 0x230, 0x260, 0x290}}
- `sdm845_lm_sblk` (dpu_lm_sub_blks): {maxblendstages=11, blendstage_base={0x20, 0x38, 0x50, 0x68, 0x80, 0x98, 0xb0, 0xc8, 0xe0, 0xf8, 0x110}}
- `sc7180_lm_sblk` (dpu_lm_sub_blks): {maxblendstages=7, blendstage_base={0x20, 0x38, 0x50, 0x68, 0x80, 0x98, 0xb0}}
- `sm8750_lm_sblk` (dpu_lm_sub_blks): {maxblendstages=11, blendstage_base={0x40, 0x70, 0xa0, 0xd0, 0x100, 0x130, 0x160, 0x190, 0x1c0, 0x1f0, 0x220}}
- `qcm2290_lm_sblk` (dpu_lm_sub_blks): {maxblendstages=4, blendstage_base={0x20, 0x38, 0x50, 0x68}}
- `msm8998_dspp_sblk` (dpu_dspp_sub_blks): {pcc={name="pcc", base=0x1700, len=0x90, version=0x10007}, gc={name="gc", base=0x17c0, len=0x40, version=0x10007}}
- `sdm845_dspp_sblk` (dpu_dspp_sub_blks): {pcc={name="pcc", base=0x1700, len=0x90, version=0x40000}, gc={name="gc", base=0x17c0, len=0x40, version=0x10008}}
- `sm8750_dspp_sblk` (dpu_dspp_sub_blks): {pcc={name="pcc", base=0x1700, len=0x90, version=0x60000}, gc={name="gc", base=0x17c0, len=0x40, version=0x10008}}
- `msm8996_pp_sblk` (dpu_pingpong_sub_blks): {}
- `sdm845_pp_sblk` (dpu_pingpong_sub_blks): {dither={name="dither", base=0x30e0, len=0x20, version=0x10000}}
- `sc7280_pp_sblk` (dpu_pingpong_sub_blks): {dither={name="dither", base=0xe0, len=0x20, version=0x20000}}
- `kaanapali_pp_sblk` (dpu_pingpong_sub_blks): {dither={name="dither", base=0xc0, len=0x40, version=0x30000}}
- `dsc_sblk_0` (dpu_dsc_sub_blks): {enc={name="enc", base=0x100, len=0x9c}, ctl={name="ctl", base=0xF00, len=0x10}}
- `dsc_sblk_1` (dpu_dsc_sub_blks): {enc={name="enc", base=0x200, len=0x9c}, ctl={name="ctl", base=0xF80, len=0x10}}
- `milos_dsc_sblk_0` (dpu_dsc_sub_blks): {enc={name="enc", base=0x100, len=0x100}, ctl={name="ctl", base=0xF00, len=0x80}}
- `milos_dsc_sblk_1` (dpu_dsc_sub_blks): {enc={name="enc", base=0x200, len=0x100}, ctl={name="ctl", base=0xF80, len=0x80}}
- `sm8750_dsc_sblk_0` (dpu_dsc_sub_blks): {enc={name="enc", base=0x100, len=0x100}, ctl={name="ctl", base=0xF00, len=0x24}}
- `sm8750_dsc_sblk_1` (dpu_dsc_sub_blks): {enc={name="enc", base=0x200, len=0x100}, ctl={name="ctl", base=0xF80, len=0x24}}
- `dpu_cdm_1_x_4_x` (dpu_cdm_cfg): {name="cdm_0", id=CDM_0, len=0x224, base=0x79200}
- `dpu_cdm_5_x` (dpu_cdm_cfg): {name="cdm_0", id=CDM_0, len=0x228, base=0x79200}
- `dpu_cdm_13_x` (dpu_cdm_cfg): {name="cdm_0", id=CDM_0, len=0x240, base=0x19e000}
- `msm8998_rt_pri_lvl` (u32): {1, 2, 2, 2}
- `msm8998_nrt_pri_lvl` (u32): {1, 1, 1, 1}
- `sdm845_rt_pri_lvl` (u32): {3, 3, 4, 4, 5, 5, 6, 6}
- `sdm845_nrt_pri_lvl` (u32): {3, 3, 3, 3, 3, 3, 3, 3}
- `sm8650_rt_pri_lvl` (u32): {4, 4, 5, 5, 5, 5, 5, 6}
- `msm8998_ot_rdwr_cfg` (dpu_vbif_dynamic_ot_cfg): {{pps=1920 * 1080 * 30, ot_limit=2}, {pps=1920 * 1080 * 60, ot_limit=4}, {pps=3840 * 2160 * 30, ot_limit=16}}
- `milos_vbif` (dpu_vbif_cfg): {len=0x1074, features=DPU_VBIF_QOS_REMAP, xin_halt_timeout=0x4000, qos_rp_remap_size=0x40, qos_rt_tbl={npriority_lvl=count(sdm845_rt_pri_lvl), priority_lvl=sdm845_rt_pri_lvl}, qos_nrt_tbl={npriority_lvl=count(sdm845_nrt_pri_lvl), priority_lvl=sdm845_nrt_pri_lvl}, memtype_count=16, memtype={3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3}}
- `msm8996_vbif` (dpu_vbif_cfg): {len=0x1040, default_ot_rd_limit=32, default_ot_wr_limit=16, features=DPU_VBIF_QOS_REMAP | DPU_VBIF_QOS_OTLIM, xin_halt_timeout=0x4000, qos_rp_remap_size=0x20, dynamic_ot_rd_tbl={count=count(msm8998_ot_rdwr_cfg), cfg=msm8998_ot_rdwr_cfg}, dynamic_ot_wr_tbl={count=count(msm8998_ot_rdwr_cfg), cfg=msm8998_ot_rdwr_cfg}, qos_rt_tbl={npriority_lvl=count(msm8998_rt_pri_lvl), priority_lvl=msm8998_rt_pri_lvl}, qos_nrt_tbl={npriority_lvl=count(msm8998_nrt_pri_lvl), priority_lvl=msm8998_nrt_pri_lvl}}
- `msm8998_vbif` (dpu_vbif_cfg): {len=0x1040, default_ot_rd_limit=32, default_ot_wr_limit=32, features=DPU_VBIF_QOS_REMAP | DPU_VBIF_QOS_OTLIM, xin_halt_timeout=0x4000, qos_rp_remap_size=0x20, dynamic_ot_rd_tbl={count=count(msm8998_ot_rdwr_cfg), cfg=msm8998_ot_rdwr_cfg}, dynamic_ot_wr_tbl={count=count(msm8998_ot_rdwr_cfg), cfg=msm8998_ot_rdwr_cfg}, qos_rt_tbl={npriority_lvl=count(msm8998_rt_pri_lvl), priority_lvl=msm8998_rt_pri_lvl}, qos_nrt_tbl={npriority_lvl=count(msm8998_nrt_pri_lvl), priority_lvl=msm8998_nrt_pri_lvl}, memtype_count=14, memtype={2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2}}
- `sdm845_vbif` (dpu_vbif_cfg): {len=0x1040, features=DPU_VBIF_QOS_REMAP, xin_halt_timeout=0x4000, qos_rp_remap_size=0x40, qos_rt_tbl={npriority_lvl=count(sdm845_rt_pri_lvl), priority_lvl=sdm845_rt_pri_lvl}, qos_nrt_tbl={npriority_lvl=count(sdm845_nrt_pri_lvl), priority_lvl=sdm845_nrt_pri_lvl}, memtype_count=14, memtype={3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3}}
- `sm8550_vbif` (dpu_vbif_cfg): {len=0x1040, features=DPU_VBIF_QOS_REMAP, xin_halt_timeout=0x4000, qos_rp_remap_size=0x40, qos_rt_tbl={npriority_lvl=count(sdm845_rt_pri_lvl), priority_lvl=sdm845_rt_pri_lvl}, qos_nrt_tbl={npriority_lvl=count(sdm845_nrt_pri_lvl), priority_lvl=sdm845_nrt_pri_lvl}, memtype_count=16, memtype={3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3}}
- `sm8650_vbif` (dpu_vbif_cfg): {len=0x1074, features=DPU_VBIF_QOS_REMAP, xin_halt_timeout=0x4000, qos_rp_remap_size=0x40, qos_rt_tbl={npriority_lvl=count(sm8650_rt_pri_lvl), priority_lvl=sm8650_rt_pri_lvl}, qos_nrt_tbl={npriority_lvl=count(sdm845_nrt_pri_lvl), priority_lvl=sdm845_nrt_pri_lvl}, memtype_count=16, memtype={3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3}}
- `msm8998_qos_linear` (dpu_qos_lut_entry): {{fl=4, lut=0x1b}, {fl=5, lut=0x5b}, {fl=6, lut=0x15b}, {fl=7, lut=0x55b}, {fl=8, lut=0x155b}, {fl=9, lut=0x555b}, {fl=10, lut=0x1555b}, {fl=11, lut=0x5555b}, {fl=12, lut=0x15555b}, {fl=0, lut=0x55555b}}
- `sdm845_qos_linear` (dpu_qos_lut_entry): {{fl=4, lut=0x357}, {fl=5, lut=0x3357}, {fl=6, lut=0x23357}, {fl=7, lut=0x223357}, {fl=8, lut=0x2223357}, {fl=9, lut=0x22223357}, {fl=10, lut=0x222223357}, {fl=11, lut=0x2222223357}, {fl=12, lut=0x22222223357}, {fl=13, lut=0x222222223357}, {fl=14, lut=0x1222222223357}, {fl=0, lut=0x11222222223357}}
- `msm8998_qos_macrotile` (dpu_qos_lut_entry): {{fl=10, lut=0x1aaff}, {fl=11, lut=0x5aaff}, {fl=12, lut=0x15aaff}, {fl=0, lut=0x55aaff}}
- `sc7180_qos_linear` (dpu_qos_lut_entry): {{fl=0, lut=0x0011222222335777}}
- `kaanapali_qos_linear` (dpu_qos_lut_entry): {{fl=0, lut=0x0011223344556666}}
- `sm6350_qos_linear_macrotile` (dpu_qos_lut_entry): {{fl=0, lut=0x0011223445566777}}
- `sm8150_qos_linear` (dpu_qos_lut_entry): {{fl=0, lut=0x0011222222223357}}
- `sc8180x_qos_linear` (dpu_qos_lut_entry): {{fl=4, lut=0x0000000000000357}}
- `qcm2290_qos_linear` (dpu_qos_lut_entry): {{fl=0, lut=0x0011222222335777}}
- `sdm845_qos_macrotile` (dpu_qos_lut_entry): {{fl=10, lut=0x344556677}, {fl=11, lut=0x3344556677}, {fl=12, lut=0x23344556677}, {fl=13, lut=0x223344556677}, {fl=14, lut=0x1223344556677}, {fl=0, lut=0x112233344556677}}
- `sc7180_qos_macrotile` (dpu_qos_lut_entry): {{fl=0, lut=0x0011223344556677}}
- `kaanapali_qos_macrotile` (dpu_qos_lut_entry): {{fl=0, lut=0x0011223344556666}}
- `sc8180x_qos_macrotile` (dpu_qos_lut_entry): {{fl=10, lut=0x0000000344556677}}
- `msm8998_qos_nrt` (dpu_qos_lut_entry): {{fl=0, lut=0x0}}
- `sdm845_qos_nrt` (dpu_qos_lut_entry): {{fl=0, lut=0x0}}
- `sc7180_qos_nrt` (dpu_qos_lut_entry): {{fl=0, lut=0x0}}

## DPU 1.7: MSM8996 (dpu_1_7_msm8996.h)

- `msm8996_dpu_caps` (dpu_caps): {max_mixer_width=DEFAULT_DPU_OUTPUT_LINE_WIDTH, max_mixer_blendstages=0x7, has_src_split=true, max_linewidth=DEFAULT_DPU_OUTPUT_LINE_WIDTH, pixel_ram_size=DEFAULT_PIXEL_RAM_SIZE, max_hdeci_exp=MAX_HORZ_DECIMATION, max_vdeci_exp=MAX_VERT_DECIMATION}
`msm8996_mdp` (dpu_mdp_cfg):

| name | base | len | clk_ctrls |
|---|---|---|---|
| "top_0" | 0x0 | 0x454 | {VIG0@0x2ac:0, VIG1@0x2b4:0, VIG2@0x2bc:0, VIG3@0x2c4:0, RGB0@0x2ac:4, RGB1@0x2b4:4, RGB2@0x2bc:4, RGB3@0x2c4:4, DMA0@0x2ac:8, DMA1@0x2b4:8, CURSOR0@0x3a8:16, CURSOR1@0x3b0:16} |

`msm8996_ctl` (dpu_ctl_cfg):

| name | id | base | len |
|---|---|---|---|
| "ctl_0" | CTL_0 | 0x1000 | 0x64 |
| "ctl_1" | CTL_1 | 0x1200 | 0x64 |
| "ctl_2" | CTL_2 | 0x1400 | 0x64 |
| "ctl_3" | CTL_3 | 0x1600 | 0x64 |
| "ctl_4" | CTL_4 | 0x1800 | 0x64 |

`msm8996_sspp` (dpu_sspp_cfg):

| name | id | base | len | type | features | sblk | xin_id | clk_ctrl |
|---|---|---|---|---|---|---|---|---|
| "sspp_0" | SSPP_VIG0 | 0x4000 | 0x150 | SSPP_TYPE_VIG | VIG_MSM8996_MASK | &dpu_vig_sblk_qseed2 | 0 | DPU_CLK_CTRL_VIG0 |
| "sspp_1" | SSPP_VIG1 | 0x6000 | 0x150 | SSPP_TYPE_VIG | VIG_MSM8996_MASK | &dpu_vig_sblk_qseed2 | 4 | DPU_CLK_CTRL_VIG1 |
| "sspp_2" | SSPP_VIG2 | 0x8000 | 0x150 | SSPP_TYPE_VIG | VIG_MSM8996_MASK | &dpu_vig_sblk_qseed2 | 8 | DPU_CLK_CTRL_VIG2 |
| "sspp_3" | SSPP_VIG3 | 0xa000 | 0x150 | SSPP_TYPE_VIG | VIG_MSM8996_MASK | &dpu_vig_sblk_qseed2 | 12 | DPU_CLK_CTRL_VIG3 |
| "sspp_4" | SSPP_RGB0 | 0x14000 | 0x150 | SSPP_TYPE_RGB | RGB_MSM8996_MASK | &dpu_rgb_sblk | 1 | DPU_CLK_CTRL_RGB0 |
| "sspp_5" | SSPP_RGB1 | 0x16000 | 0x150 | SSPP_TYPE_RGB | RGB_MSM8996_MASK | &dpu_rgb_sblk | 5 | DPU_CLK_CTRL_RGB1 |
| "sspp_6" | SSPP_RGB2 | 0x18000 | 0x150 | SSPP_TYPE_RGB | RGB_MSM8996_MASK | &dpu_rgb_sblk | 9 | DPU_CLK_CTRL_RGB2 |
| "sspp_7" | SSPP_RGB3 | 0x1a000 | 0x150 | SSPP_TYPE_RGB | RGB_MSM8996_MASK | &dpu_rgb_sblk | 13 | DPU_CLK_CTRL_RGB3 |
| "sspp_8" | SSPP_DMA0 | 0x24000 | 0x150 | SSPP_TYPE_DMA | DMA_MSM8996_MASK | &dpu_dma_sblk | 2 | DPU_CLK_CTRL_DMA0 |
| "sspp_9" | SSPP_DMA1 | 0x26000 | 0x150 | SSPP_TYPE_DMA | DMA_MSM8996_MASK | &dpu_dma_sblk | 10 | DPU_CLK_CTRL_DMA1 |

`msm8996_lm` (dpu_lm_cfg):

| name | id | base | len | features | sblk | lm_pair | pingpong | dspp |
|---|---|---|---|---|---|---|---|---|
| "lm_0" | LM_0 | 0x44000 | 0x320 | MIXER_MSM8998_MASK | &msm8998_lm_sblk | LM_1 | PINGPONG_0 | DSPP_0 |
| "lm_1" | LM_1 | 0x45000 | 0x320 | MIXER_MSM8998_MASK | &msm8998_lm_sblk | LM_0 | PINGPONG_1 | DSPP_1 |
| "lm_2" | LM_2 | 0x46000 | 0x320 | MIXER_MSM8998_MASK | &msm8998_lm_sblk | LM_5 | PINGPONG_2 |  |
| "lm_5" | LM_5 | 0x49000 | 0x320 | MIXER_MSM8998_MASK | &msm8998_lm_sblk | LM_2 | PINGPONG_3 |  |

`msm8996_pp` (dpu_pingpong_cfg):

| name | id | base | len | sblk | intr_done | intr_rdptr |
|---|---|---|---|---|---|---|
| "pingpong_0" | PINGPONG_0 | 0x70000 | 0xd4 | &msm8996_pp_sblk | IRQ(MDP_SSPP_TOP0_INTR, 8) | IRQ(MDP_SSPP_TOP0_INTR, 12) |
| "pingpong_1" | PINGPONG_1 | 0x70800 | 0xd4 | &msm8996_pp_sblk | IRQ(MDP_SSPP_TOP0_INTR, 9) | IRQ(MDP_SSPP_TOP0_INTR, 13) |
| "pingpong_2" | PINGPONG_2 | 0x71000 | 0xd4 | &msm8996_pp_sblk | IRQ(MDP_SSPP_TOP0_INTR, 10) | IRQ(MDP_SSPP_TOP0_INTR, 14) |
| "pingpong_3" | PINGPONG_3 | 0x71800 | 0xd4 | &msm8996_pp_sblk | IRQ(MDP_SSPP_TOP0_INTR, 11) | IRQ(MDP_SSPP_TOP0_INTR, 15) |

`msm8996_dsc` (dpu_dsc_cfg):

| name | id | base | len |
|---|---|---|---|
| "dsc_0" | DSC_0 | 0x80000 | 0x140 |
| "dsc_1" | DSC_1 | 0x80400 | 0x140 |

`msm8996_dspp` (dpu_dspp_cfg):

| name | id | base | len | sblk |
|---|---|---|---|---|
| "dspp_0" | DSPP_0 | 0x54000 | 0x1800 | &msm8998_dspp_sblk |
| "dspp_1" | DSPP_1 | 0x56000 | 0x1800 | &msm8998_dspp_sblk |

`msm8996_intf` (dpu_intf_cfg):

| name | id | base | len | type | controller_id | prog_fetch_lines_worst_case | intr_underrun | intr_vsync |
|---|---|---|---|---|---|---|---|---|
| "intf_0" | INTF_0 | 0x6a000 | 0x268 | INTF_NONE |  | 25 | IRQ(MDP_SSPP_TOP0_INTR, 24) | IRQ(MDP_SSPP_TOP0_INTR, 25) |
| "intf_1" | INTF_1 | 0x6a800 | 0x268 | INTF_DSI | MSM_DSI_CONTROLLER_0 | 25 | IRQ(MDP_SSPP_TOP0_INTR, 26) | IRQ(MDP_SSPP_TOP0_INTR, 27) |
| "intf_2" | INTF_2 | 0x6b000 | 0x268 | INTF_DSI | MSM_DSI_CONTROLLER_1 | 25 | IRQ(MDP_SSPP_TOP0_INTR, 28) | IRQ(MDP_SSPP_TOP0_INTR, 29) |
| "intf_3" | INTF_3 | 0x6b800 | 0x268 | INTF_HDMI |  | 25 | IRQ(MDP_SSPP_TOP0_INTR, 30) | IRQ(MDP_SSPP_TOP0_INTR, 31) |

- `msm8996_perf_data` (dpu_perf_cfg): {max_bw_low=9600000, max_bw_high=9600000, min_core_ib=2400000, min_llcc_ib=0, min_dram_ib=800000, undersized_prefill_lines=2, xtra_prefill_lines=2, dest_scale_prefill_lines=3, macrotile_prefill_lines=4, yuv_nv12_prefill_lines=8, linear_prefill_lines=1, downscaling_prefill_lines=1, amortizable_threshold=25, min_prefill_lines=21, danger_lut_tbl={0xf, 0xffff, 0x0}, safe_lut_tbl={0xfffc, 0xff00, 0xffff}, qos_lut_tbl={{nentry=count(msm8998_qos_linear), entries=msm8998_qos_linear}, {nentry=count(msm8998_qos_macrotile), entries=msm8998_qos_macrotile}, {nentry=count(msm8998_qos_nrt), entries=msm8998_qos_nrt}}, cdp_cfg={{rd_enable=1, wr_enable=1}, {rd_enable=1, wr_enable=0}}, clk_inefficiency_factor=105, bw_inefficiency_factor=120}
- `msm8996_mdss_ver` (dpu_mdss_version): {core_major_ver=1, core_minor_ver=7}
- Top-level `dpu_msm8996_cfg`: {mdss_ver=&msm8996_mdss_ver, caps=&msm8996_dpu_caps, mdp=msm8996_mdp, cdm=&dpu_cdm_1_x_4_x, ctl=msm8996_ctl, sspp=msm8996_sspp, mixer=msm8996_lm, dspp=msm8996_dspp, pingpong=msm8996_pp, dsc=msm8996_dsc, intf=msm8996_intf, vbif=&msm8996_vbif, perf=&msm8996_perf_data}

## DPU 1.14: MSM8937 (dpu_1_14_msm8937.h)

- `msm8937_dpu_caps` (dpu_caps): {max_mixer_width=DEFAULT_DPU_LINE_WIDTH, max_mixer_blendstages=0x4, max_linewidth=DEFAULT_DPU_LINE_WIDTH, pixel_ram_size=40 * 1024, max_hdeci_exp=MAX_HORZ_DECIMATION, max_vdeci_exp=MAX_VERT_DECIMATION}
`msm8937_mdp` (dpu_mdp_cfg):

| name | base | len | clk_ctrls |
|---|---|---|---|
| "top_0" | 0x0 | 0x454 | {VIG0@0x2ac:0, RGB0@0x2ac:4, RGB1@0x2b4:4, DMA0@0x2ac:8, CURSOR0@0x3a8:16} |

`msm8937_ctl` (dpu_ctl_cfg):

| name | id | base | len |
|---|---|---|---|
| "ctl_0" | CTL_0 | 0x1000 | 0x64 |
| "ctl_1" | CTL_1 | 0x1200 | 0x64 |
| "ctl_2" | CTL_2 | 0x1400 | 0x64 |

`msm8937_sspp` (dpu_sspp_cfg):

| name | id | base | len | type | features | sblk | xin_id | clk_ctrl |
|---|---|---|---|---|---|---|---|---|
| "sspp_0" | SSPP_VIG0 | 0x4000 | 0x150 | SSPP_TYPE_VIG | VIG_MSM8953_MASK | &dpu_vig_sblk_qseed2 | 0 | DPU_CLK_CTRL_VIG0 |
| "sspp_4" | SSPP_RGB0 | 0x14000 | 0x150 | SSPP_TYPE_RGB | RGB_MSM8953_MASK | &dpu_rgb_sblk | 1 | DPU_CLK_CTRL_RGB0 |
| "sspp_5" | SSPP_RGB1 | 0x16000 | 0x150 | SSPP_TYPE_RGB | RGB_MSM8953_MASK | &dpu_rgb_sblk | 5 | DPU_CLK_CTRL_RGB1 |
| "sspp_8" | SSPP_DMA0 | 0x24000 | 0x150 | SSPP_TYPE_DMA | DMA_MSM8953_MASK / DPU_SSPP_CURSOR | &dpu_dma_sblk | 2 | DPU_CLK_CTRL_DMA0 |

`msm8937_lm` (dpu_lm_cfg):

| name | id | base | len | sblk | lm_pair | pingpong | dspp |
|---|---|---|---|---|---|---|---|
| "lm_0" | LM_0 | 0x44000 | 0x320 | &msm8998_lm_sblk | LM_1 | PINGPONG_0 | DSPP_0 |
| "lm_1" | LM_1 | 0x45000 | 0x320 | &msm8998_lm_sblk | LM_0 | PINGPONG_1 |  |

`msm8937_pp` (dpu_pingpong_cfg):

| name | id | base | len | sblk | intr_done | intr_rdptr |
|---|---|---|---|---|---|---|
| "pingpong_0" | PINGPONG_0 | 0x70000 | 0xd4 | &msm8996_pp_sblk | IRQ(MDP_SSPP_TOP0_INTR, 8) | IRQ(MDP_SSPP_TOP0_INTR, 12) |
| "pingpong_1" | PINGPONG_1 | 0x70800 | 0xd4 | &msm8996_pp_sblk | IRQ(MDP_SSPP_TOP0_INTR, 9) | IRQ(MDP_SSPP_TOP0_INTR, 13) |

`msm8937_dspp` (dpu_dspp_cfg):

| name | id | base | len | sblk |
|---|---|---|---|---|
| "dspp_0" | DSPP_0 | 0x54000 | 0x1800 | &msm8998_dspp_sblk |

`msm8937_intf` (dpu_intf_cfg):

| name | id | base | len | type | controller_id | prog_fetch_lines_worst_case | intr_underrun | intr_vsync |
|---|---|---|---|---|---|---|---|---|
| "intf_1" | INTF_1 | 0x6a800 | 0x268 | INTF_DSI | MSM_DSI_CONTROLLER_0 | 14 | IRQ(MDP_SSPP_TOP0_INTR, 26) | IRQ(MDP_SSPP_TOP0_INTR, 27) |
| "intf_2" | INTF_2 | 0x6b000 | 0x268 | INTF_DSI | MSM_DSI_CONTROLLER_1 | 14 | IRQ(MDP_SSPP_TOP0_INTR, 28) | IRQ(MDP_SSPP_TOP0_INTR, 29) |

- `msm8937_perf_data` (dpu_perf_cfg): {max_bw_low=3100000, max_bw_high=3100000, min_core_ib=2400000, min_llcc_ib=0, min_dram_ib=800000, undersized_prefill_lines=2, xtra_prefill_lines=2, dest_scale_prefill_lines=3, macrotile_prefill_lines=4, yuv_nv12_prefill_lines=8, linear_prefill_lines=1, downscaling_prefill_lines=1, amortizable_threshold=25, min_prefill_lines=14, danger_lut_tbl={0xf, 0xffff, 0x0}, safe_lut_tbl={0xfffc, 0xff00, 0xffff}, qos_lut_tbl={{nentry=count(msm8998_qos_linear), entries=msm8998_qos_linear}, {nentry=count(msm8998_qos_macrotile), entries=msm8998_qos_macrotile}, {nentry=count(msm8998_qos_nrt), entries=msm8998_qos_nrt}}, cdp_cfg={{rd_enable=1, wr_enable=1}, {rd_enable=1, wr_enable=0}}, clk_inefficiency_factor=105, bw_inefficiency_factor=120}
- `msm8937_mdss_ver` (dpu_mdss_version): {core_major_ver=1, core_minor_ver=14}
- Top-level `dpu_msm8937_cfg`: {mdss_ver=&msm8937_mdss_ver, caps=&msm8937_dpu_caps, mdp=msm8937_mdp, cdm=&dpu_cdm_1_x_4_x, ctl=msm8937_ctl, sspp=msm8937_sspp, mixer=msm8937_lm, dspp=msm8937_dspp, pingpong=msm8937_pp, intf=msm8937_intf, vbif=&msm8996_vbif, perf=&msm8937_perf_data}

## DPU 1.15: MSM8917 (dpu_1_15_msm8917.h)

- `msm8917_dpu_caps` (dpu_caps): {max_mixer_width=DEFAULT_DPU_LINE_WIDTH, max_mixer_blendstages=0x4, max_linewidth=DEFAULT_DPU_LINE_WIDTH, pixel_ram_size=16 * 1024, max_hdeci_exp=MAX_HORZ_DECIMATION, max_vdeci_exp=MAX_VERT_DECIMATION}
`msm8917_mdp` (dpu_mdp_cfg):

| name | base | len | clk_ctrls |
|---|---|---|---|
| "top_0" | 0x0 | 0x454 | {VIG0@0x2ac:0, RGB0@0x2ac:4, RGB1@0x2b4:4, DMA0@0x2ac:8, CURSOR0@0x3a8:16} |

`msm8917_ctl` (dpu_ctl_cfg):

| name | id | base | len |
|---|---|---|---|
| "ctl_0" | CTL_0 | 0x1000 | 0x64 |
| "ctl_1" | CTL_1 | 0x1200 | 0x64 |
| "ctl_2" | CTL_2 | 0x1400 | 0x64 |

`msm8917_sspp` (dpu_sspp_cfg):

| name | id | base | len | type | features | sblk | xin_id | clk_ctrl |
|---|---|---|---|---|---|---|---|---|
| "sspp_0" | SSPP_VIG0 | 0x4000 | 0x150 | SSPP_TYPE_VIG | VIG_MSM8953_MASK | &dpu_vig_sblk_qseed2 | 0 | DPU_CLK_CTRL_VIG0 |
| "sspp_4" | SSPP_RGB0 | 0x14000 | 0x150 | SSPP_TYPE_RGB | RGB_MSM8953_MASK | &dpu_rgb_sblk | 1 | DPU_CLK_CTRL_RGB0 |
| "sspp_5" | SSPP_RGB1 | 0x16000 | 0x150 | SSPP_TYPE_RGB | RGB_MSM8953_MASK | &dpu_rgb_sblk | 5 | DPU_CLK_CTRL_RGB1 |
| "sspp_8" | SSPP_DMA0 | 0x24000 | 0x150 | SSPP_TYPE_DMA | DMA_MSM8953_MASK / DPU_SSPP_CURSOR | &dpu_dma_sblk | 2 | DPU_CLK_CTRL_DMA0 |

`msm8917_lm` (dpu_lm_cfg):

| name | id | base | len | sblk | pingpong | dspp |
|---|---|---|---|---|---|---|
| "lm_0" | LM_0 | 0x44000 | 0x320 | &msm8998_lm_sblk | PINGPONG_0 | DSPP_0 |

`msm8917_pp` (dpu_pingpong_cfg):

| name | id | base | len | sblk | intr_done | intr_rdptr |
|---|---|---|---|---|---|---|
| "pingpong_0" | PINGPONG_0 | 0x70000 | 0xd4 | &msm8996_pp_sblk | IRQ(MDP_SSPP_TOP0_INTR, 8) | IRQ(MDP_SSPP_TOP0_INTR, 12) |

`msm8917_dspp` (dpu_dspp_cfg):

| name | id | base | len | sblk |
|---|---|---|---|---|
| "dspp_0" | DSPP_0 | 0x54000 | 0x1800 | &msm8998_dspp_sblk |

`msm8917_intf` (dpu_intf_cfg):

| name | id | base | len | type | controller_id | prog_fetch_lines_worst_case | intr_underrun | intr_vsync |
|---|---|---|---|---|---|---|---|---|
| "intf_1" | INTF_1 | 0x6a800 | 0x268 | INTF_DSI | MSM_DSI_CONTROLLER_0 | 14 | IRQ(MDP_SSPP_TOP0_INTR, 26) | IRQ(MDP_SSPP_TOP0_INTR, 27) |

- `msm8917_perf_data` (dpu_perf_cfg): {max_bw_low=1800000, max_bw_high=1800000, min_core_ib=2400000, min_llcc_ib=0, min_dram_ib=800000, undersized_prefill_lines=2, xtra_prefill_lines=2, dest_scale_prefill_lines=3, macrotile_prefill_lines=4, yuv_nv12_prefill_lines=8, linear_prefill_lines=1, downscaling_prefill_lines=1, amortizable_threshold=25, min_prefill_lines=21, danger_lut_tbl={0xf, 0xffff, 0x0}, safe_lut_tbl={0xfffc, 0xff00, 0xffff}, qos_lut_tbl={{nentry=count(msm8998_qos_linear), entries=msm8998_qos_linear}, {nentry=count(msm8998_qos_macrotile), entries=msm8998_qos_macrotile}, {nentry=count(msm8998_qos_nrt), entries=msm8998_qos_nrt}}, cdp_cfg={{rd_enable=1, wr_enable=1}, {rd_enable=1, wr_enable=0}}, clk_inefficiency_factor=105, bw_inefficiency_factor=120}
- `msm8917_mdss_ver` (dpu_mdss_version): {core_major_ver=1, core_minor_ver=15}
- Top-level `dpu_msm8917_cfg`: {mdss_ver=&msm8917_mdss_ver, caps=&msm8917_dpu_caps, mdp=msm8917_mdp, cdm=&dpu_cdm_1_x_4_x, ctl=msm8917_ctl, sspp=msm8917_sspp, mixer=msm8917_lm, dspp=msm8917_dspp, pingpong=msm8917_pp, intf=msm8917_intf, vbif=&msm8996_vbif, perf=&msm8917_perf_data}

## DPU 1.16: MSM8953 (dpu_1_16_msm8953.h)

- `msm8953_dpu_caps` (dpu_caps): {max_mixer_width=DEFAULT_DPU_LINE_WIDTH, max_mixer_blendstages=0x4, max_linewidth=DEFAULT_DPU_LINE_WIDTH, pixel_ram_size=40 * 1024, max_hdeci_exp=MAX_HORZ_DECIMATION, max_vdeci_exp=MAX_VERT_DECIMATION}
`msm8953_mdp` (dpu_mdp_cfg):

| name | base | len | clk_ctrls |
|---|---|---|---|
| "top_0" | 0x0 | 0x454 | {VIG0@0x2ac:0, RGB0@0x2ac:4, RGB1@0x2b4:4, DMA0@0x2ac:8, CURSOR0@0x3a8:16} |

`msm8953_ctl` (dpu_ctl_cfg):

| name | id | base | len |
|---|---|---|---|
| "ctl_0" | CTL_0 | 0x1000 | 0x64 |
| "ctl_1" | CTL_1 | 0x1200 | 0x64 |
| "ctl_2" | CTL_2 | 0x1400 | 0x64 |

`msm8953_sspp` (dpu_sspp_cfg):

| name | id | base | len | type | features | sblk | xin_id | clk_ctrl |
|---|---|---|---|---|---|---|---|---|
| "sspp_0" | SSPP_VIG0 | 0x4000 | 0x150 | SSPP_TYPE_VIG | VIG_MSM8953_MASK | &dpu_vig_sblk_qseed2 | 0 | DPU_CLK_CTRL_VIG0 |
| "sspp_4" | SSPP_RGB0 | 0x14000 | 0x150 | SSPP_TYPE_RGB | RGB_MSM8953_MASK | &dpu_rgb_sblk | 1 | DPU_CLK_CTRL_RGB0 |
| "sspp_5" | SSPP_RGB1 | 0x16000 | 0x150 | SSPP_TYPE_RGB | RGB_MSM8953_MASK | &dpu_rgb_sblk | 5 | DPU_CLK_CTRL_RGB1 |
| "sspp_8" | SSPP_DMA0 | 0x24000 | 0x150 | SSPP_TYPE_DMA | DMA_MSM8953_MASK / DPU_SSPP_CURSOR | &dpu_dma_sblk | 2 | DPU_CLK_CTRL_DMA0 |

`msm8953_lm` (dpu_lm_cfg):

| name | id | base | len | sblk | lm_pair | pingpong | dspp |
|---|---|---|---|---|---|---|---|
| "lm_0" | LM_0 | 0x44000 | 0x320 | &msm8998_lm_sblk | LM_1 | PINGPONG_0 | DSPP_0 |
| "lm_1" | LM_1 | 0x45000 | 0x320 | &msm8998_lm_sblk | LM_0 | PINGPONG_1 |  |

`msm8953_pp` (dpu_pingpong_cfg):

| name | id | base | len | sblk | intr_done | intr_rdptr |
|---|---|---|---|---|---|---|
| "pingpong_0" | PINGPONG_0 | 0x70000 | 0xd4 | &msm8996_pp_sblk | IRQ(MDP_SSPP_TOP0_INTR, 8) | IRQ(MDP_SSPP_TOP0_INTR, 12) |
| "pingpong_1" | PINGPONG_1 | 0x70800 | 0xd4 | &msm8996_pp_sblk | IRQ(MDP_SSPP_TOP0_INTR, 9) | IRQ(MDP_SSPP_TOP0_INTR, 13) |

`msm8953_dspp` (dpu_dspp_cfg):

| name | id | base | len | sblk |
|---|---|---|---|---|
| "dspp_0" | DSPP_0 | 0x54000 | 0x1800 | &msm8998_dspp_sblk |

`msm8953_intf` (dpu_intf_cfg):

| name | id | base | len | type | controller_id | prog_fetch_lines_worst_case | intr_underrun | intr_vsync |
|---|---|---|---|---|---|---|---|---|
| "intf_1" | INTF_1 | 0x6a800 | 0x268 | INTF_DSI | MSM_DSI_CONTROLLER_0 | 14 | IRQ(MDP_SSPP_TOP0_INTR, 26) | IRQ(MDP_SSPP_TOP0_INTR, 27) |
| "intf_2" | INTF_2 | 0x6b000 | 0x268 | INTF_DSI | MSM_DSI_CONTROLLER_1 | 14 | IRQ(MDP_SSPP_TOP0_INTR, 28) | IRQ(MDP_SSPP_TOP0_INTR, 29) |

- `msm8953_perf_data` (dpu_perf_cfg): {max_bw_low=3400000, max_bw_high=3400000, min_core_ib=2400000, min_llcc_ib=0, min_dram_ib=800000, undersized_prefill_lines=2, xtra_prefill_lines=2, dest_scale_prefill_lines=3, macrotile_prefill_lines=4, yuv_nv12_prefill_lines=8, linear_prefill_lines=1, downscaling_prefill_lines=1, amortizable_threshold=25, min_prefill_lines=14, danger_lut_tbl={0xf, 0xffff, 0x0}, safe_lut_tbl={0xfffc, 0xff00, 0xffff}, qos_lut_tbl={{nentry=count(msm8998_qos_linear), entries=msm8998_qos_linear}, {nentry=count(msm8998_qos_macrotile), entries=msm8998_qos_macrotile}, {nentry=count(msm8998_qos_nrt), entries=msm8998_qos_nrt}}, cdp_cfg={{rd_enable=1, wr_enable=1}, {rd_enable=1, wr_enable=0}}, clk_inefficiency_factor=105, bw_inefficiency_factor=120}
- `msm8953_mdss_ver` (dpu_mdss_version): {core_major_ver=1, core_minor_ver=16}
- Top-level `dpu_msm8953_cfg`: {mdss_ver=&msm8953_mdss_ver, caps=&msm8953_dpu_caps, mdp=msm8953_mdp, cdm=&dpu_cdm_1_x_4_x, ctl=msm8953_ctl, sspp=msm8953_sspp, mixer=msm8953_lm, dspp=msm8953_dspp, pingpong=msm8953_pp, intf=msm8953_intf, vbif=&msm8996_vbif, perf=&msm8953_perf_data}

## DPU 3.0: MSM8998 (dpu_3_0_msm8998.h)

- `msm8998_dpu_caps` (dpu_caps): {max_mixer_width=DEFAULT_DPU_OUTPUT_LINE_WIDTH, max_mixer_blendstages=0x7, has_src_split=true, has_dim_layer=true, has_idle_pc=true, has_3d_merge=true, max_linewidth=DEFAULT_DPU_OUTPUT_LINE_WIDTH, pixel_ram_size=DEFAULT_PIXEL_RAM_SIZE, max_hdeci_exp=MAX_HORZ_DECIMATION, max_vdeci_exp=MAX_VERT_DECIMATION}
- `msm8998_mdp` (dpu_mdp_cfg): {name="top_0", base=0x0, len=0x458, clk_ctrls={VIG0@0x2ac:0, VIG1@0x2b4:0, VIG2@0x2bc:0, VIG3@0x2c4:0, DMA0@0x2ac:8, DMA1@0x2b4:8, DMA2@0x2c4:8, DMA3@0x2c4:12, CURSOR0@0x3a8:16, CURSOR1@0x3b0:16}}
`msm8998_ctl` (dpu_ctl_cfg):

| name | id | base | len | features |
|---|---|---|---|---|
| "ctl_0" | CTL_0 | 0x1000 | 0x94 | DPU_CTL_SPLIT_DISPLAY |
| "ctl_1" | CTL_1 | 0x1200 | 0x94 |  |
| "ctl_2" | CTL_2 | 0x1400 | 0x94 | DPU_CTL_SPLIT_DISPLAY |
| "ctl_3" | CTL_3 | 0x1600 | 0x94 |  |
| "ctl_4" | CTL_4 | 0x1800 | 0x94 |  |

`msm8998_sspp` (dpu_sspp_cfg):

| name | id | base | len | type | features | sblk | xin_id | clk_ctrl |
|---|---|---|---|---|---|---|---|---|
| "sspp_0" | SSPP_VIG0 | 0x4000 | 0x1ac | SSPP_TYPE_VIG | VIG_MSM8998_MASK | &dpu_vig_sblk_qseed3_1_2 | 0 | DPU_CLK_CTRL_VIG0 |
| "sspp_1" | SSPP_VIG1 | 0x6000 | 0x1ac | SSPP_TYPE_VIG | VIG_MSM8998_MASK | &dpu_vig_sblk_qseed3_1_2 | 4 | DPU_CLK_CTRL_VIG1 |
| "sspp_2" | SSPP_VIG2 | 0x8000 | 0x1ac | SSPP_TYPE_VIG | VIG_MSM8998_MASK | &dpu_vig_sblk_qseed3_1_2 | 8 | DPU_CLK_CTRL_VIG2 |
| "sspp_3" | SSPP_VIG3 | 0xa000 | 0x1ac | SSPP_TYPE_VIG | VIG_MSM8998_MASK | &dpu_vig_sblk_qseed3_1_2 | 12 | DPU_CLK_CTRL_VIG3 |
| "sspp_8" | SSPP_DMA0 | 0x24000 | 0x1ac | SSPP_TYPE_DMA | DMA_MSM8998_MASK | &dpu_dma_sblk | 1 | DPU_CLK_CTRL_DMA0 |
| "sspp_9" | SSPP_DMA1 | 0x26000 | 0x1ac | SSPP_TYPE_DMA | DMA_MSM8998_MASK | &dpu_dma_sblk | 5 | DPU_CLK_CTRL_DMA1 |
| "sspp_10" | SSPP_DMA2 | 0x28000 | 0x1ac | SSPP_TYPE_DMA | DMA_CURSOR_MSM8998_MASK | &dpu_dma_sblk | 9 | DPU_CLK_CTRL_DMA2 |
| "sspp_11" | SSPP_DMA3 | 0x2a000 | 0x1ac | SSPP_TYPE_DMA | DMA_CURSOR_MSM8998_MASK | &dpu_dma_sblk | 13 | DPU_CLK_CTRL_DMA3 |

`msm8998_lm` (dpu_lm_cfg):

| name | id | base | len | features | sblk | lm_pair | pingpong | dspp |
|---|---|---|---|---|---|---|---|---|
| "lm_0" | LM_0 | 0x44000 | 0x320 | MIXER_MSM8998_MASK | &msm8998_lm_sblk | LM_1 | PINGPONG_0 | DSPP_0 |
| "lm_1" | LM_1 | 0x45000 | 0x320 | MIXER_MSM8998_MASK | &msm8998_lm_sblk | LM_0 | PINGPONG_1 | DSPP_1 |
| "lm_2" | LM_2 | 0x46000 | 0x320 | MIXER_MSM8998_MASK | &msm8998_lm_sblk | LM_5 | PINGPONG_2 |  |
| "lm_5" | LM_5 | 0x49000 | 0x320 | MIXER_MSM8998_MASK | &msm8998_lm_sblk | LM_2 | PINGPONG_3 |  |

`msm8998_pp` (dpu_pingpong_cfg):

| name | id | base | len | sblk | intr_done | intr_rdptr |
|---|---|---|---|---|---|---|
| "pingpong_0" | PINGPONG_0 | 0x70000 | 0xd4 | &sdm845_pp_sblk | IRQ(MDP_SSPP_TOP0_INTR, 8) | IRQ(MDP_SSPP_TOP0_INTR, 12) |
| "pingpong_1" | PINGPONG_1 | 0x70800 | 0xd4 | &sdm845_pp_sblk | IRQ(MDP_SSPP_TOP0_INTR, 9) | IRQ(MDP_SSPP_TOP0_INTR, 13) |
| "pingpong_2" | PINGPONG_2 | 0x71000 | 0xd4 | &sdm845_pp_sblk | IRQ(MDP_SSPP_TOP0_INTR, 10) | IRQ(MDP_SSPP_TOP0_INTR, 14) |
| "pingpong_3" | PINGPONG_3 | 0x71800 | 0xd4 | &sdm845_pp_sblk | IRQ(MDP_SSPP_TOP0_INTR, 11) | IRQ(MDP_SSPP_TOP0_INTR, 15) |

`msm8998_dsc` (dpu_dsc_cfg):

| name | id | base | len |
|---|---|---|---|
| "dsc_0" | DSC_0 | 0x80000 | 0x140 |
| "dsc_1" | DSC_1 | 0x80400 | 0x140 |

`msm8998_dspp` (dpu_dspp_cfg):

| name | id | base | len | sblk |
|---|---|---|---|---|
| "dspp_0" | DSPP_0 | 0x54000 | 0x1800 | &msm8998_dspp_sblk |
| "dspp_1" | DSPP_1 | 0x56000 | 0x1800 | &msm8998_dspp_sblk |

`msm8998_intf` (dpu_intf_cfg):

| name | id | base | len | type | controller_id | prog_fetch_lines_worst_case | intr_underrun | intr_vsync |
|---|---|---|---|---|---|---|---|---|
| "intf_0" | INTF_0 | 0x6a000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_0 | 21 | IRQ(MDP_SSPP_TOP0_INTR, 24) | IRQ(MDP_SSPP_TOP0_INTR, 25) |
| "intf_1" | INTF_1 | 0x6a800 | 0x280 | INTF_DSI | MSM_DSI_CONTROLLER_0 | 21 | IRQ(MDP_SSPP_TOP0_INTR, 26) | IRQ(MDP_SSPP_TOP0_INTR, 27) |
| "intf_2" | INTF_2 | 0x6b000 | 0x280 | INTF_DSI | MSM_DSI_CONTROLLER_1 | 21 | IRQ(MDP_SSPP_TOP0_INTR, 28) | IRQ(MDP_SSPP_TOP0_INTR, 29) |
| "intf_3" | INTF_3 | 0x6b800 | 0x280 | INTF_HDMI |  | 21 | IRQ(MDP_SSPP_TOP0_INTR, 30) | IRQ(MDP_SSPP_TOP0_INTR, 31) |

- `msm8998_perf_data` (dpu_perf_cfg): {max_bw_low=6700000, max_bw_high=6700000, min_core_ib=2400000, min_llcc_ib=800000, min_dram_ib=800000, undersized_prefill_lines=2, xtra_prefill_lines=2, dest_scale_prefill_lines=3, macrotile_prefill_lines=4, yuv_nv12_prefill_lines=8, linear_prefill_lines=1, downscaling_prefill_lines=1, amortizable_threshold=25, min_prefill_lines=25, danger_lut_tbl={0xf, 0xffff, 0x0}, safe_lut_tbl={0xfffc, 0xff00, 0xffff}, qos_lut_tbl={{nentry=count(msm8998_qos_linear), entries=msm8998_qos_linear}, {nentry=count(msm8998_qos_macrotile), entries=msm8998_qos_macrotile}, {nentry=count(msm8998_qos_nrt), entries=msm8998_qos_nrt}}, cdp_cfg={{rd_enable=1, wr_enable=1}, {rd_enable=1, wr_enable=0}}, clk_inefficiency_factor=200, bw_inefficiency_factor=120}
- `msm8998_mdss_ver` (dpu_mdss_version): {core_major_ver=3, core_minor_ver=0}
- Top-level `dpu_msm8998_cfg`: {mdss_ver=&msm8998_mdss_ver, caps=&msm8998_dpu_caps, mdp=&msm8998_mdp, cdm=&dpu_cdm_1_x_4_x, ctl=msm8998_ctl, sspp=msm8998_sspp, mixer=msm8998_lm, dspp=msm8998_dspp, pingpong=msm8998_pp, dsc=msm8998_dsc, intf=msm8998_intf, vbif=&msm8998_vbif, perf=&msm8998_perf_data}

## DPU 3.2: SDM660 (dpu_3_2_sdm660.h)

- `sdm660_dpu_caps` (dpu_caps): {max_mixer_width=DEFAULT_DPU_OUTPUT_LINE_WIDTH, max_mixer_blendstages=0x7, has_src_split=true, has_dim_layer=true, has_idle_pc=true, has_3d_merge=true, max_linewidth=DEFAULT_DPU_OUTPUT_LINE_WIDTH, pixel_ram_size=DEFAULT_PIXEL_RAM_SIZE, max_hdeci_exp=MAX_HORZ_DECIMATION, max_vdeci_exp=MAX_VERT_DECIMATION}
- `sdm660_mdp` (dpu_mdp_cfg): {name="top_0", base=0x0, len=0x458, clk_ctrls={VIG0@0x2ac:0, VIG1@0x2b4:0, DMA0@0x2ac:8, DMA1@0x2b4:8, DMA2@0x2c4:8, CURSOR0@0x3a8:16}}
`sdm660_ctl` (dpu_ctl_cfg):

| name | id | base | len | features |
|---|---|---|---|---|
| "ctl_0" | CTL_0 | 0x1000 | 0x94 | DPU_CTL_SPLIT_DISPLAY |
| "ctl_1" | CTL_1 | 0x1200 | 0x94 |  |
| "ctl_2" | CTL_2 | 0x1400 | 0x94 | DPU_CTL_SPLIT_DISPLAY |
| "ctl_3" | CTL_3 | 0x1600 | 0x94 |  |
| "ctl_4" | CTL_4 | 0x1800 | 0x94 |  |

`sdm660_sspp` (dpu_sspp_cfg):

| name | id | base | len | type | features | sblk | xin_id | clk_ctrl |
|---|---|---|---|---|---|---|---|---|
| "sspp_0" | SSPP_VIG0 | 0x4000 | 0x1ac | SSPP_TYPE_VIG | VIG_MSM8998_MASK | &dpu_vig_sblk_qseed3_1_2 | 0 | DPU_CLK_CTRL_VIG0 |
| "sspp_1" | SSPP_VIG1 | 0x6000 | 0x1ac | SSPP_TYPE_VIG | VIG_MSM8998_MASK | &dpu_vig_sblk_qseed3_1_2 | 4 | DPU_CLK_CTRL_VIG1 |
| "sspp_8" | SSPP_DMA0 | 0x24000 | 0x1ac | SSPP_TYPE_DMA | DMA_MSM8998_MASK | &dpu_dma_sblk | 1 | DPU_CLK_CTRL_DMA0 |
| "sspp_9" | SSPP_DMA1 | 0x26000 | 0x1ac | SSPP_TYPE_DMA | DMA_MSM8998_MASK | &dpu_dma_sblk | 5 | DPU_CLK_CTRL_DMA1 |
| "sspp_10" | SSPP_DMA2 | 0x28000 | 0x1ac | SSPP_TYPE_DMA | DMA_CURSOR_MSM8998_MASK | &dpu_dma_sblk | 9 | DPU_CLK_CTRL_DMA2 |

`sdm660_lm` (dpu_lm_cfg):

| name | id | base | len | features | sblk | lm_pair | pingpong | dspp |
|---|---|---|---|---|---|---|---|---|
| "lm_0" | LM_0 | 0x44000 | 0x320 | MIXER_MSM8998_MASK | &msm8998_lm_sblk | LM_1 | PINGPONG_0 | DSPP_0 |
| "lm_1" | LM_1 | 0x45000 | 0x320 | MIXER_MSM8998_MASK | &msm8998_lm_sblk | LM_0 | PINGPONG_1 | DSPP_1 |
| "lm_2" | LM_2 | 0x46000 | 0x320 | MIXER_MSM8998_MASK | &msm8998_lm_sblk | LM_5 | PINGPONG_2 |  |
| "lm_5" | LM_5 | 0x49000 | 0x320 | MIXER_MSM8998_MASK | &msm8998_lm_sblk | LM_2 | PINGPONG_3 |  |

`sdm660_pp` (dpu_pingpong_cfg):

| name | id | base | len | sblk | intr_done | intr_rdptr |
|---|---|---|---|---|---|---|
| "pingpong_0" | PINGPONG_0 | 0x70000 | 0xd4 | &sdm845_pp_sblk | IRQ(MDP_SSPP_TOP0_INTR, 8) | IRQ(MDP_SSPP_TOP0_INTR, 12) |
| "pingpong_1" | PINGPONG_1 | 0x70800 | 0xd4 | &sdm845_pp_sblk | IRQ(MDP_SSPP_TOP0_INTR, 9) | IRQ(MDP_SSPP_TOP0_INTR, 13) |
| "pingpong_2" | PINGPONG_2 | 0x71000 | 0xd4 | &sdm845_pp_sblk | IRQ(MDP_SSPP_TOP0_INTR, 10) | IRQ(MDP_SSPP_TOP0_INTR, 14) |
| "pingpong_3" | PINGPONG_3 | 0x71800 | 0xd4 | &sdm845_pp_sblk | IRQ(MDP_SSPP_TOP0_INTR, 11) | IRQ(MDP_SSPP_TOP0_INTR, 15) |

`sdm660_dsc` (dpu_dsc_cfg):

| name | id | base | len |
|---|---|---|---|
| "dsc_0" | DSC_0 | 0x80000 | 0x140 |
| "dsc_1" | DSC_1 | 0x80400 | 0x140 |

`sdm660_dspp` (dpu_dspp_cfg):

| name | id | base | len | sblk |
|---|---|---|---|---|
| "dspp_0" | DSPP_0 | 0x54000 | 0x1800 | &msm8998_dspp_sblk |
| "dspp_1" | DSPP_1 | 0x56000 | 0x1800 | &msm8998_dspp_sblk |

`sdm660_intf` (dpu_intf_cfg):

| name | id | base | len | type | controller_id | prog_fetch_lines_worst_case | intr_underrun | intr_vsync |
|---|---|---|---|---|---|---|---|---|
| "intf_0" | INTF_0 | 0x6a000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_0 | 21 | IRQ(MDP_SSPP_TOP0_INTR, 24) | IRQ(MDP_SSPP_TOP0_INTR, 25) |
| "intf_1" | INTF_1 | 0x6a800 | 0x280 | INTF_DSI | MSM_DSI_CONTROLLER_0 | 21 | IRQ(MDP_SSPP_TOP0_INTR, 26) | IRQ(MDP_SSPP_TOP0_INTR, 27) |
| "intf_2" | INTF_2 | 0x6b000 | 0x280 | INTF_DSI | MSM_DSI_CONTROLLER_1 | 21 | IRQ(MDP_SSPP_TOP0_INTR, 28) | IRQ(MDP_SSPP_TOP0_INTR, 29) |

- `sdm660_perf_data` (dpu_perf_cfg): {max_bw_low=6600000, max_bw_high=6600000, min_core_ib=3100000, min_llcc_ib=800000, min_dram_ib=800000, undersized_prefill_lines=2, xtra_prefill_lines=2, dest_scale_prefill_lines=3, macrotile_prefill_lines=4, yuv_nv12_prefill_lines=8, linear_prefill_lines=1, downscaling_prefill_lines=1, amortizable_threshold=25, min_prefill_lines=25, danger_lut_tbl={0xf, 0xffff, 0x0}, safe_lut_tbl={0xfffc, 0xff00, 0xffff}, qos_lut_tbl={{nentry=count(msm8998_qos_linear), entries=msm8998_qos_linear}, {nentry=count(msm8998_qos_macrotile), entries=msm8998_qos_macrotile}, {nentry=count(msm8998_qos_nrt), entries=msm8998_qos_nrt}}, cdp_cfg={{rd_enable=1, wr_enable=1}, {rd_enable=1, wr_enable=0}}, clk_inefficiency_factor=200, bw_inefficiency_factor=120}
- `sdm660_mdss_ver` (dpu_mdss_version): {core_major_ver=3, core_minor_ver=2}
- Top-level `dpu_sdm660_cfg`: {mdss_ver=&sdm660_mdss_ver, caps=&sdm660_dpu_caps, mdp=&sdm660_mdp, cdm=&dpu_cdm_1_x_4_x, ctl=sdm660_ctl, sspp=sdm660_sspp, mixer=sdm660_lm, dspp=sdm660_dspp, pingpong=sdm660_pp, dsc=sdm660_dsc, intf=sdm660_intf, vbif=&msm8998_vbif, perf=&sdm660_perf_data}

## DPU 3.3: SDM630 (dpu_3_3_sdm630.h)

- `sdm630_dpu_caps` (dpu_caps): {max_mixer_width=DEFAULT_DPU_LINE_WIDTH, max_mixer_blendstages=0x7, has_src_split=true, has_dim_layer=true, has_idle_pc=true, has_3d_merge=true, max_linewidth=DEFAULT_DPU_LINE_WIDTH, pixel_ram_size=DEFAULT_PIXEL_RAM_SIZE, max_hdeci_exp=MAX_HORZ_DECIMATION, max_vdeci_exp=MAX_VERT_DECIMATION}
- `sdm630_mdp` (dpu_mdp_cfg): {name="top_0", base=0x0, len=0x458, clk_ctrls={VIG0@0x2ac:0, DMA0@0x2ac:8, DMA1@0x2b4:8, DMA2@0x2c4:8, CURSOR0@0x3a8:16}}
`sdm630_ctl` (dpu_ctl_cfg):

| name | id | base | len | features |
|---|---|---|---|---|
| "ctl_0" | CTL_0 | 0x1000 | 0x94 | DPU_CTL_SPLIT_DISPLAY |
| "ctl_1" | CTL_1 | 0x1200 | 0x94 |  |
| "ctl_2" | CTL_2 | 0x1400 | 0x94 | DPU_CTL_SPLIT_DISPLAY |
| "ctl_3" | CTL_3 | 0x1600 | 0x94 |  |
| "ctl_4" | CTL_4 | 0x1800 | 0x94 |  |

`sdm630_sspp` (dpu_sspp_cfg):

| name | id | base | len | type | features | sblk | xin_id | clk_ctrl |
|---|---|---|---|---|---|---|---|---|
| "sspp_0" | SSPP_VIG0 | 0x4000 | 0x1ac | SSPP_TYPE_VIG | VIG_MSM8998_MASK | &dpu_vig_sblk_qseed3_1_2 | 0 | DPU_CLK_CTRL_VIG0 |
| "sspp_8" | SSPP_DMA0 | 0x24000 | 0x1ac | SSPP_TYPE_DMA | DMA_MSM8998_MASK | &dpu_dma_sblk | 1 | DPU_CLK_CTRL_DMA0 |
| "sspp_9" | SSPP_DMA1 | 0x26000 | 0x1ac | SSPP_TYPE_DMA | DMA_MSM8998_MASK | &dpu_dma_sblk | 5 | DPU_CLK_CTRL_DMA1 |
| "sspp_10" | SSPP_DMA2 | 0x28000 | 0x1ac | SSPP_TYPE_DMA | DMA_CURSOR_MSM8998_MASK | &dpu_dma_sblk | 9 | DPU_CLK_CTRL_DMA2 |

`sdm630_lm` (dpu_lm_cfg):

| name | id | base | len | features | sblk | pingpong | dspp |
|---|---|---|---|---|---|---|---|
| "lm_0" | LM_0 | 0x44000 | 0x320 | MIXER_MSM8998_MASK | &msm8998_lm_sblk | PINGPONG_0 | DSPP_0 |
| "lm_2" | LM_2 | 0x46000 | 0x320 | MIXER_MSM8998_MASK | &msm8998_lm_sblk | PINGPONG_2 |  |

`sdm630_pp` (dpu_pingpong_cfg):

| name | id | base | len | sblk | intr_done | intr_rdptr |
|---|---|---|---|---|---|---|
| "pingpong_0" | PINGPONG_0 | 0x70000 | 0xd4 | &sdm845_pp_sblk | IRQ(MDP_SSPP_TOP0_INTR, 8) | IRQ(MDP_SSPP_TOP0_INTR, 12) |
| "pingpong_2" | PINGPONG_2 | 0x71000 | 0xd4 | &sdm845_pp_sblk | IRQ(MDP_SSPP_TOP0_INTR, 10) | IRQ(MDP_SSPP_TOP0_INTR, 14) |

`sdm630_dspp` (dpu_dspp_cfg):

| name | id | base | len | sblk |
|---|---|---|---|---|
| "dspp_0" | DSPP_0 | 0x54000 | 0x1800 | &msm8998_dspp_sblk |

`sdm630_intf` (dpu_intf_cfg):

| name | id | base | len | type | controller_id | prog_fetch_lines_worst_case | intr_underrun | intr_vsync |
|---|---|---|---|---|---|---|---|---|
| "intf_0" | INTF_0 | 0x6a000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_0 | 21 | IRQ(MDP_SSPP_TOP0_INTR, 24) | IRQ(MDP_SSPP_TOP0_INTR, 25) |
| "intf_1" | INTF_1 | 0x6a800 | 0x280 | INTF_DSI | MSM_DSI_CONTROLLER_0 | 21 | IRQ(MDP_SSPP_TOP0_INTR, 26) | IRQ(MDP_SSPP_TOP0_INTR, 27) |

- `sdm630_perf_data` (dpu_perf_cfg): {max_bw_low=4100000, max_bw_high=4100000, min_core_ib=3200000, min_llcc_ib=800000, min_dram_ib=800000, undersized_prefill_lines=2, xtra_prefill_lines=2, dest_scale_prefill_lines=3, macrotile_prefill_lines=4, yuv_nv12_prefill_lines=8, linear_prefill_lines=1, downscaling_prefill_lines=1, amortizable_threshold=25, min_prefill_lines=25, danger_lut_tbl={0xf, 0xffff, 0x0}, safe_lut_tbl={0xfffc, 0xff00, 0xffff}, qos_lut_tbl={{nentry=count(msm8998_qos_linear), entries=msm8998_qos_linear}, {nentry=count(msm8998_qos_macrotile), entries=msm8998_qos_macrotile}, {nentry=count(msm8998_qos_nrt), entries=msm8998_qos_nrt}}, cdp_cfg={{rd_enable=1, wr_enable=1}, {rd_enable=1, wr_enable=0}}, clk_inefficiency_factor=200, bw_inefficiency_factor=120}
- `sdm630_mdss_ver` (dpu_mdss_version): {core_major_ver=3, core_minor_ver=3}
- Top-level `dpu_sdm630_cfg`: {mdss_ver=&sdm630_mdss_ver, caps=&sdm630_dpu_caps, mdp=&sdm630_mdp, cdm=&dpu_cdm_1_x_4_x, ctl=sdm630_ctl, sspp=sdm630_sspp, mixer=sdm630_lm, dspp=sdm630_dspp, pingpong=sdm630_pp, intf=sdm630_intf, vbif=&msm8998_vbif, perf=&sdm630_perf_data}

## DPU 4.0: SDM845 (dpu_4_0_sdm845.h)

- `sdm845_dpu_caps` (dpu_caps): {max_mixer_width=DEFAULT_DPU_OUTPUT_LINE_WIDTH, max_mixer_blendstages=0xb, has_src_split=true, has_dim_layer=true, has_idle_pc=true, has_3d_merge=true, max_linewidth=DEFAULT_DPU_OUTPUT_LINE_WIDTH, pixel_ram_size=DEFAULT_PIXEL_RAM_SIZE, max_hdeci_exp=MAX_HORZ_DECIMATION, max_vdeci_exp=MAX_VERT_DECIMATION}
- `sdm845_mdp` (dpu_mdp_cfg): {name="top_0", base=0x0, len=0x45c, clk_ctrls={VIG0@0x2ac:0, VIG1@0x2b4:0, VIG2@0x2bc:0, VIG3@0x2c4:0, DMA0@0x2ac:8, DMA1@0x2b4:8, DMA2@0x2bc:8, DMA3@0x2c4:8}}
`sdm845_ctl` (dpu_ctl_cfg):

| name | id | base | len | features | intr_start |
|---|---|---|---|---|---|
| "ctl_0" | CTL_0 | 0x1000 | 0xe4 | DPU_CTL_SPLIT_DISPLAY | IRQ(MDP_SSPP_TOP0_INTR2, 9) |
| "ctl_1" | CTL_1 | 0x1200 | 0xe4 | DPU_CTL_SPLIT_DISPLAY | IRQ(MDP_SSPP_TOP0_INTR2, 10) |
| "ctl_2" | CTL_2 | 0x1400 | 0xe4 |  | IRQ(MDP_SSPP_TOP0_INTR2, 11) |
| "ctl_3" | CTL_3 | 0x1600 | 0xe4 |  | IRQ(MDP_SSPP_TOP0_INTR2, 12) |
| "ctl_4" | CTL_4 | 0x1800 | 0xe4 |  | IRQ(MDP_SSPP_TOP0_INTR2, 13) |

`sdm845_sspp` (dpu_sspp_cfg):

| name | id | base | len | type | features | sblk | xin_id | clk_ctrl |
|---|---|---|---|---|---|---|---|---|
| "sspp_0" | SSPP_VIG0 | 0x4000 | 0x1c8 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_1_3 | 0 | DPU_CLK_CTRL_VIG0 |
| "sspp_1" | SSPP_VIG1 | 0x6000 | 0x1c8 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_1_3 | 4 | DPU_CLK_CTRL_VIG1 |
| "sspp_2" | SSPP_VIG2 | 0x8000 | 0x1c8 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_1_3 | 8 | DPU_CLK_CTRL_VIG2 |
| "sspp_3" | SSPP_VIG3 | 0xa000 | 0x1c8 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_1_3 | 12 | DPU_CLK_CTRL_VIG3 |
| "sspp_8" | SSPP_DMA0 | 0x24000 | 0x1c8 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 1 | DPU_CLK_CTRL_DMA0 |
| "sspp_9" | SSPP_DMA1 | 0x26000 | 0x1c8 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 5 | DPU_CLK_CTRL_DMA1 |
| "sspp_10" | SSPP_DMA2 | 0x28000 | 0x1c8 | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_SDMA | &dpu_dma_sblk | 9 | DPU_CLK_CTRL_DMA2 |
| "sspp_11" | SSPP_DMA3 | 0x2a000 | 0x1c8 | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_SDMA | &dpu_dma_sblk | 13 | DPU_CLK_CTRL_DMA3 |

`sdm845_lm` (dpu_lm_cfg):

| name | id | base | len | features | sblk | lm_pair | pingpong | dspp |
|---|---|---|---|---|---|---|---|---|
| "lm_0" | LM_0 | 0x44000 | 0x320 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_1 | PINGPONG_0 | DSPP_0 |
| "lm_1" | LM_1 | 0x45000 | 0x320 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_0 | PINGPONG_1 | DSPP_1 |
| "lm_2" | LM_2 | 0x46000 | 0x320 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_5 | PINGPONG_2 | DSPP_2 |
| "lm_5" | LM_5 | 0x49000 | 0x320 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_2 | PINGPONG_3 | DSPP_3 |

`sdm845_dspp` (dpu_dspp_cfg):

| name | id | base | len | sblk |
|---|---|---|---|---|
| "dspp_0" | DSPP_0 | 0x54000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_1" | DSPP_1 | 0x56000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_2" | DSPP_2 | 0x58000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_3" | DSPP_3 | 0x5a000 | 0x1800 | &sdm845_dspp_sblk |

`sdm845_pp` (dpu_pingpong_cfg):

| name | id | base | len | sblk | intr_done | intr_rdptr |
|---|---|---|---|---|---|---|
| "pingpong_0" | PINGPONG_0 | 0x70000 | 0xd4 | &sdm845_pp_sblk | IRQ(MDP_SSPP_TOP0_INTR, 8) | IRQ(MDP_SSPP_TOP0_INTR, 12) |
| "pingpong_1" | PINGPONG_1 | 0x70800 | 0xd4 | &sdm845_pp_sblk | IRQ(MDP_SSPP_TOP0_INTR, 9) | IRQ(MDP_SSPP_TOP0_INTR, 13) |
| "pingpong_2" | PINGPONG_2 | 0x71000 | 0xd4 | &sdm845_pp_sblk | IRQ(MDP_SSPP_TOP0_INTR, 10) | IRQ(MDP_SSPP_TOP0_INTR, 14) |
| "pingpong_3" | PINGPONG_3 | 0x71800 | 0xd4 | &sdm845_pp_sblk | IRQ(MDP_SSPP_TOP0_INTR, 11) | IRQ(MDP_SSPP_TOP0_INTR, 15) |

`sdm845_dsc` (dpu_dsc_cfg):

| name | id | base | len |
|---|---|---|---|
| "dsc_0" | DSC_0 | 0x80000 | 0x140 |
| "dsc_1" | DSC_1 | 0x80400 | 0x140 |
| "dsc_2" | DSC_2 | 0x80800 | 0x140 |
| "dsc_3" | DSC_3 | 0x80c00 | 0x140 |

`sdm845_intf` (dpu_intf_cfg):

| name | id | base | len | type | controller_id | prog_fetch_lines_worst_case | intr_underrun | intr_vsync |
|---|---|---|---|---|---|---|---|---|
| "intf_0" | INTF_0 | 0x6a000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 24) | IRQ(MDP_SSPP_TOP0_INTR, 25) |
| "intf_1" | INTF_1 | 0x6a800 | 0x280 | INTF_DSI | MSM_DSI_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 26) | IRQ(MDP_SSPP_TOP0_INTR, 27) |
| "intf_2" | INTF_2 | 0x6b000 | 0x280 | INTF_DSI | MSM_DSI_CONTROLLER_1 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 28) | IRQ(MDP_SSPP_TOP0_INTR, 29) |
| "intf_3" | INTF_3 | 0x6b800 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 30) | IRQ(MDP_SSPP_TOP0_INTR, 31) |

- `sdm845_perf_data` (dpu_perf_cfg): {max_bw_low=6800000, max_bw_high=6800000, min_core_ib=2400000, min_llcc_ib=800000, min_dram_ib=800000, undersized_prefill_lines=2, xtra_prefill_lines=2, dest_scale_prefill_lines=3, macrotile_prefill_lines=4, yuv_nv12_prefill_lines=8, linear_prefill_lines=1, downscaling_prefill_lines=1, amortizable_threshold=25, min_prefill_lines=24, danger_lut_tbl={0xf, 0xffff, 0x0}, safe_lut_tbl={0xfff0, 0xf000, 0xffff}, qos_lut_tbl={{nentry=count(sdm845_qos_linear), entries=sdm845_qos_linear}, {nentry=count(sdm845_qos_macrotile), entries=sdm845_qos_macrotile}, {nentry=count(sdm845_qos_nrt), entries=sdm845_qos_nrt}}, cdp_cfg={{rd_enable=1, wr_enable=1}, {rd_enable=1, wr_enable=0}}, clk_inefficiency_factor=105, bw_inefficiency_factor=120}
- `sdm845_mdss_ver` (dpu_mdss_version): {core_major_ver=4, core_minor_ver=0}
- Top-level `dpu_sdm845_cfg`: {mdss_ver=&sdm845_mdss_ver, caps=&sdm845_dpu_caps, mdp=&sdm845_mdp, cdm=&dpu_cdm_1_x_4_x, ctl=sdm845_ctl, sspp=sdm845_sspp, mixer=sdm845_lm, dspp=sdm845_dspp, pingpong=sdm845_pp, dsc=sdm845_dsc, intf=sdm845_intf, vbif=&sdm845_vbif, perf=&sdm845_perf_data}

## DPU 4.1: SDM670 (dpu_4_1_sdm670.h)

- `sdm670_mdp` (dpu_mdp_cfg): {name="top_0", base=0x0, len=0x45c, clk_ctrls={VIG0@0x2ac:0, VIG1@0x2b4:0, DMA0@0x2ac:8, DMA1@0x2b4:8, DMA2@0x2bc:8}}
`sdm670_sspp` (dpu_sspp_cfg):

| name | id | base | len | type | features | sblk | xin_id | clk_ctrl |
|---|---|---|---|---|---|---|---|---|
| "sspp_0" | SSPP_VIG0 | 0x4000 | 0x1c8 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_1_3 | 0 | DPU_CLK_CTRL_VIG0 |
| "sspp_1" | SSPP_VIG1 | 0x6000 | 0x1c8 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_1_3 | 4 | DPU_CLK_CTRL_VIG0 |
| "sspp_8" | SSPP_DMA0 | 0x24000 | 0x1c8 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 1 | DPU_CLK_CTRL_DMA0 |
| "sspp_9" | SSPP_DMA1 | 0x26000 | 0x1c8 | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_SDMA | &dpu_dma_sblk | 5 | DPU_CLK_CTRL_DMA1 |
| "sspp_10" | SSPP_DMA2 | 0x28000 | 0x1c8 | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_SDMA | &dpu_dma_sblk | 9 | DPU_CLK_CTRL_DMA2 |

`sdm670_lm` (dpu_lm_cfg):

| name | id | base | len | features | sblk | lm_pair | pingpong | dspp |
|---|---|---|---|---|---|---|---|---|
| "lm_0" | LM_0 | 0x44000 | 0x320 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_1 | PINGPONG_0 | DSPP_0 |
| "lm_1" | LM_1 | 0x45000 | 0x320 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_0 | PINGPONG_1 | DSPP_1 |
| "lm_2" | LM_2 | 0x46000 | 0x320 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_5 | PINGPONG_2 |  |
| "lm_5" | LM_5 | 0x49000 | 0x320 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_2 | PINGPONG_3 |  |

`sdm670_dspp` (dpu_dspp_cfg):

| name | id | base | len | sblk |
|---|---|---|---|---|
| "dspp_0" | DSPP_0 | 0x54000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_1" | DSPP_1 | 0x56000 | 0x1800 | &sdm845_dspp_sblk |

`sdm670_dsc` (dpu_dsc_cfg):

| name | id | base | len |
|---|---|---|---|
| "dsc_0" | DSC_0 | 0x80000 | 0x140 |
| "dsc_1" | DSC_1 | 0x80400 | 0x140 |

- `sdm670_mdss_ver` (dpu_mdss_version): {core_major_ver=4, core_minor_ver=1}
- Top-level `dpu_sdm670_cfg`: {mdss_ver=&sdm670_mdss_ver, caps=&sdm845_dpu_caps, mdp=&sdm670_mdp, cdm=&dpu_cdm_1_x_4_x, ctl=sdm845_ctl, sspp=sdm670_sspp, mixer=sdm670_lm, dspp=sdm670_dspp, pingpong=sdm845_pp, dsc=sdm670_dsc, intf=sdm845_intf, vbif=&sdm845_vbif, perf=&sdm845_perf_data}

## DPU 5.0: SM8150 (dpu_5_0_sm8150.h)

- `sm8150_dpu_caps` (dpu_caps): {max_mixer_width=DEFAULT_DPU_OUTPUT_LINE_WIDTH, max_mixer_blendstages=0xb, has_src_split=true, has_dim_layer=true, has_idle_pc=true, has_3d_merge=true, max_linewidth=4096, pixel_ram_size=DEFAULT_PIXEL_RAM_SIZE, max_hdeci_exp=MAX_HORZ_DECIMATION, max_vdeci_exp=MAX_VERT_DECIMATION}
- `sm8150_mdp` (dpu_mdp_cfg): {name="top_0", base=0x0, len=0x45c, clk_ctrls={VIG0@0x2ac:0, VIG1@0x2b4:0, VIG2@0x2bc:0, VIG3@0x2c4:0, DMA0@0x2ac:8, DMA1@0x2b4:8, DMA2@0x2bc:8, DMA3@0x2c4:8, WB2@0x2bc:16}}
`sm8150_ctl` (dpu_ctl_cfg):

| name | id | base | len | intr_start |
|---|---|---|---|---|
| "ctl_0" | CTL_0 | 0x1000 | 0x1e0 | IRQ(MDP_SSPP_TOP0_INTR2, 9) |
| "ctl_1" | CTL_1 | 0x1200 | 0x1e0 | IRQ(MDP_SSPP_TOP0_INTR2, 10) |
| "ctl_2" | CTL_2 | 0x1400 | 0x1e0 | IRQ(MDP_SSPP_TOP0_INTR2, 11) |
| "ctl_3" | CTL_3 | 0x1600 | 0x1e0 | IRQ(MDP_SSPP_TOP0_INTR2, 12) |
| "ctl_4" | CTL_4 | 0x1800 | 0x1e0 | IRQ(MDP_SSPP_TOP0_INTR2, 13) |
| "ctl_5" | CTL_5 | 0x1a00 | 0x1e0 | IRQ(MDP_SSPP_TOP0_INTR2, 23) |

`sm8150_sspp` (dpu_sspp_cfg):

| name | id | base | len | type | features | sblk | xin_id | clk_ctrl |
|---|---|---|---|---|---|---|---|---|
| "sspp_0" | SSPP_VIG0 | 0x4000 | 0x1f0 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_1_4 | 0 | DPU_CLK_CTRL_VIG0 |
| "sspp_1" | SSPP_VIG1 | 0x6000 | 0x1f0 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_1_4 | 4 | DPU_CLK_CTRL_VIG1 |
| "sspp_2" | SSPP_VIG2 | 0x8000 | 0x1f0 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_1_4 | 8 | DPU_CLK_CTRL_VIG2 |
| "sspp_3" | SSPP_VIG3 | 0xa000 | 0x1f0 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_1_4 | 12 | DPU_CLK_CTRL_VIG3 |
| "sspp_8" | SSPP_DMA0 | 0x24000 | 0x1f0 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 1 | DPU_CLK_CTRL_DMA0 |
| "sspp_9" | SSPP_DMA1 | 0x26000 | 0x1f0 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 5 | DPU_CLK_CTRL_DMA1 |
| "sspp_10" | SSPP_DMA2 | 0x28000 | 0x1f0 | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_SDMA | &dpu_dma_sblk | 9 | DPU_CLK_CTRL_DMA2 |
| "sspp_11" | SSPP_DMA3 | 0x2a000 | 0x1f0 | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_SDMA | &dpu_dma_sblk | 13 | DPU_CLK_CTRL_DMA3 |

`sm8150_lm` (dpu_lm_cfg):

| name | id | base | len | features | sblk | lm_pair | pingpong | dspp |
|---|---|---|---|---|---|---|---|---|
| "lm_0" | LM_0 | 0x44000 | 0x320 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_1 | PINGPONG_0 | DSPP_0 |
| "lm_1" | LM_1 | 0x45000 | 0x320 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_0 | PINGPONG_1 | DSPP_1 |
| "lm_2" | LM_2 | 0x46000 | 0x320 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_3 | PINGPONG_2 | DSPP_2 |
| "lm_3" | LM_3 | 0x47000 | 0x320 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_2 | PINGPONG_3 | DSPP_3 |
| "lm_4" | LM_4 | 0x48000 | 0x320 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_5 | PINGPONG_4 |  |
| "lm_5" | LM_5 | 0x49000 | 0x320 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_4 | PINGPONG_5 |  |

`sm8150_dspp` (dpu_dspp_cfg):

| name | id | base | len | sblk |
|---|---|---|---|---|
| "dspp_0" | DSPP_0 | 0x54000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_1" | DSPP_1 | 0x56000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_2" | DSPP_2 | 0x58000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_3" | DSPP_3 | 0x5a000 | 0x1800 | &sdm845_dspp_sblk |

`sm8150_pp` (dpu_pingpong_cfg):

| name | id | base | len | sblk | merge_3d | intr_done |
|---|---|---|---|---|---|---|
| "pingpong_0" | PINGPONG_0 | 0x70000 | 0xd4 | &sdm845_pp_sblk | MERGE_3D_0 | IRQ(MDP_SSPP_TOP0_INTR, 8) |
| "pingpong_1" | PINGPONG_1 | 0x70800 | 0xd4 | &sdm845_pp_sblk | MERGE_3D_0 | IRQ(MDP_SSPP_TOP0_INTR, 9) |
| "pingpong_2" | PINGPONG_2 | 0x71000 | 0xd4 | &sdm845_pp_sblk | MERGE_3D_1 | IRQ(MDP_SSPP_TOP0_INTR, 10) |
| "pingpong_3" | PINGPONG_3 | 0x71800 | 0xd4 | &sdm845_pp_sblk | MERGE_3D_1 | IRQ(MDP_SSPP_TOP0_INTR, 11) |
| "pingpong_4" | PINGPONG_4 | 0x72000 | 0xd4 | &sdm845_pp_sblk | MERGE_3D_2 | IRQ(MDP_SSPP_TOP0_INTR2, 30) |
| "pingpong_5" | PINGPONG_5 | 0x72800 | 0xd4 | &sdm845_pp_sblk | MERGE_3D_2 | IRQ(MDP_SSPP_TOP0_INTR2, 31) |

`sm8150_merge_3d` (dpu_merge_3d_cfg):

| name | id | base | len |
|---|---|---|---|
| "merge_3d_0" | MERGE_3D_0 | 0x83000 | 0x8 |
| "merge_3d_1" | MERGE_3D_1 | 0x83100 | 0x8 |
| "merge_3d_2" | MERGE_3D_2 | 0x83200 | 0x8 |

`sm8150_dsc` (dpu_dsc_cfg):

| name | id | base | len |
|---|---|---|---|
| "dsc_0" | DSC_0 | 0x80000 | 0x140 |
| "dsc_1" | DSC_1 | 0x80400 | 0x140 |
| "dsc_2" | DSC_2 | 0x80800 | 0x140 |
| "dsc_3" | DSC_3 | 0x80c00 | 0x140 |

`sm8150_wb` (dpu_wb_cfg):

| name | id | base | len | features | xin_id | clk_ctrl | intr_wb_done | maxlinewidth | format_list | num_formats |
|---|---|---|---|---|---|---|---|---|---|---|
| "wb_2" | WB_2 | 0x65000 | 0x2c8 | WB_SDM845_MASK | 6 | DPU_CLK_CTRL_WB2 | IRQ(MDP_SSPP_TOP0_INTR, 4) | 4096 | wb2_formats_rgb_yuv | count(wb2_formats_rgb_yuv) |

`sm8150_intf` (dpu_intf_cfg):

| name | id | base | len | type | controller_id | prog_fetch_lines_worst_case | intr_underrun | intr_vsync | intr_tear_rd_ptr |
|---|---|---|---|---|---|---|---|---|---|
| "intf_0" | INTF_0 | 0x6a000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 24) | IRQ(MDP_SSPP_TOP0_INTR, 25) |  |
| "intf_1" | INTF_1 | 0x6a800 | 0x2bc | INTF_DSI | MSM_DSI_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 26) | IRQ(MDP_SSPP_TOP0_INTR, 27) | IRQ(MDP_INTF1_TEAR_INTR, 2) |
| "intf_2" | INTF_2 | 0x6b000 | 0x2bc | INTF_DSI | MSM_DSI_CONTROLLER_1 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 28) | IRQ(MDP_SSPP_TOP0_INTR, 29) | IRQ(MDP_INTF2_TEAR_INTR, 2) |
| "intf_3" | INTF_3 | 0x6b800 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 30) | IRQ(MDP_SSPP_TOP0_INTR, 31) |  |

- `sm8150_perf_data` (dpu_perf_cfg): {max_bw_low=12800000, max_bw_high=12800000, min_core_ib=2400000, min_llcc_ib=800000, min_dram_ib=800000, min_prefill_lines=24, danger_lut_tbl={0xf, 0xffff, 0x0}, safe_lut_tbl={0xfff8, 0xf000, 0xffff}, qos_lut_tbl={{nentry=count(sm8150_qos_linear), entries=sm8150_qos_linear}, {nentry=count(sc7180_qos_macrotile), entries=sc7180_qos_macrotile}, {nentry=count(sc7180_qos_nrt), entries=sc7180_qos_nrt}}, cdp_cfg={{rd_enable=1, wr_enable=1}, {rd_enable=1, wr_enable=0}}, clk_inefficiency_factor=105, bw_inefficiency_factor=120}
- `sm8150_mdss_ver` (dpu_mdss_version): {core_major_ver=5, core_minor_ver=0}
- Top-level `dpu_sm8150_cfg`: {mdss_ver=&sm8150_mdss_ver, caps=&sm8150_dpu_caps, mdp=&sm8150_mdp, cdm=&dpu_cdm_5_x, ctl=sm8150_ctl, sspp=sm8150_sspp, mixer=sm8150_lm, dspp=sm8150_dspp, dsc=sm8150_dsc, pingpong=sm8150_pp, merge_3d=sm8150_merge_3d, wb=sm8150_wb, intf=sm8150_intf, vbif=&sdm845_vbif, perf=&sm8150_perf_data}

## DPU 5.1: SC8180X (dpu_5_1_sc8180x.h)

- `sc8180x_dpu_caps` (dpu_caps): {max_mixer_width=DEFAULT_DPU_OUTPUT_LINE_WIDTH, max_mixer_blendstages=0xb, has_src_split=true, has_dim_layer=true, has_idle_pc=true, has_3d_merge=true, max_linewidth=4096, pixel_ram_size=DEFAULT_PIXEL_RAM_SIZE, max_hdeci_exp=MAX_HORZ_DECIMATION, max_vdeci_exp=MAX_VERT_DECIMATION}
- `sc8180x_mdp` (dpu_mdp_cfg): {name="top_0", base=0x0, len=0x45c, clk_ctrls={VIG0@0x2ac:0, VIG1@0x2b4:0, VIG2@0x2bc:0, VIG3@0x2c4:0, DMA0@0x2ac:8, DMA1@0x2b4:8, DMA2@0x2bc:8, DMA3@0x2c4:8, WB2@0x2bc:16}}
`sc8180x_ctl` (dpu_ctl_cfg):

| name | id | base | len | intr_start |
|---|---|---|---|---|
| "ctl_0" | CTL_0 | 0x1000 | 0x1e0 | IRQ(MDP_SSPP_TOP0_INTR2, 9) |
| "ctl_1" | CTL_1 | 0x1200 | 0x1e0 | IRQ(MDP_SSPP_TOP0_INTR2, 10) |
| "ctl_2" | CTL_2 | 0x1400 | 0x1e0 | IRQ(MDP_SSPP_TOP0_INTR2, 11) |
| "ctl_3" | CTL_3 | 0x1600 | 0x1e0 | IRQ(MDP_SSPP_TOP0_INTR2, 12) |
| "ctl_4" | CTL_4 | 0x1800 | 0x1e0 | IRQ(MDP_SSPP_TOP0_INTR2, 13) |
| "ctl_5" | CTL_5 | 0x1a00 | 0x1e0 | IRQ(MDP_SSPP_TOP0_INTR2, 23) |

`sc8180x_sspp` (dpu_sspp_cfg):

| name | id | base | len | type | features | sblk | xin_id | clk_ctrl |
|---|---|---|---|---|---|---|---|---|
| "sspp_0" | SSPP_VIG0 | 0x4000 | 0x1f0 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_1_4 | 0 | DPU_CLK_CTRL_VIG0 |
| "sspp_1" | SSPP_VIG1 | 0x6000 | 0x1f0 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_1_4 | 4 | DPU_CLK_CTRL_VIG1 |
| "sspp_2" | SSPP_VIG2 | 0x8000 | 0x1f0 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_1_4 | 8 | DPU_CLK_CTRL_VIG2 |
| "sspp_3" | SSPP_VIG3 | 0xa000 | 0x1f0 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_1_4 | 12 | DPU_CLK_CTRL_VIG3 |
| "sspp_8" | SSPP_DMA0 | 0x24000 | 0x1f0 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 1 | DPU_CLK_CTRL_DMA0 |
| "sspp_9" | SSPP_DMA1 | 0x26000 | 0x1f0 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 5 | DPU_CLK_CTRL_DMA1 |
| "sspp_10" | SSPP_DMA2 | 0x28000 | 0x1f0 | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_SDMA | &dpu_dma_sblk | 9 | DPU_CLK_CTRL_DMA2 |
| "sspp_11" | SSPP_DMA3 | 0x2a000 | 0x1f0 | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_SDMA | &dpu_dma_sblk | 13 | DPU_CLK_CTRL_DMA3 |

`sc8180x_lm` (dpu_lm_cfg):

| name | id | base | len | features | sblk | lm_pair | pingpong | dspp |
|---|---|---|---|---|---|---|---|---|
| "lm_0" | LM_0 | 0x44000 | 0x320 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_1 | PINGPONG_0 | DSPP_0 |
| "lm_1" | LM_1 | 0x45000 | 0x320 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_0 | PINGPONG_1 | DSPP_1 |
| "lm_2" | LM_2 | 0x46000 | 0x320 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_3 | PINGPONG_2 | DSPP_2 |
| "lm_3" | LM_3 | 0x47000 | 0x320 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_2 | PINGPONG_3 | DSPP_3 |
| "lm_4" | LM_4 | 0x48000 | 0x320 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_5 | PINGPONG_4 |  |
| "lm_5" | LM_5 | 0x49000 | 0x320 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_4 | PINGPONG_5 |  |

`sc8180x_dspp` (dpu_dspp_cfg):

| name | id | base | len | sblk |
|---|---|---|---|---|
| "dspp_0" | DSPP_0 | 0x54000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_1" | DSPP_1 | 0x56000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_2" | DSPP_2 | 0x58000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_3" | DSPP_3 | 0x5a000 | 0x1800 | &sdm845_dspp_sblk |

`sc8180x_pp` (dpu_pingpong_cfg):

| name | id | base | len | sblk | merge_3d | intr_done |
|---|---|---|---|---|---|---|
| "pingpong_0" | PINGPONG_0 | 0x70000 | 0xd4 | &sdm845_pp_sblk | MERGE_3D_0 | IRQ(MDP_SSPP_TOP0_INTR, 8) |
| "pingpong_1" | PINGPONG_1 | 0x70800 | 0xd4 | &sdm845_pp_sblk | MERGE_3D_0 | IRQ(MDP_SSPP_TOP0_INTR, 9) |
| "pingpong_2" | PINGPONG_2 | 0x71000 | 0xd4 | &sdm845_pp_sblk | MERGE_3D_1 | IRQ(MDP_SSPP_TOP0_INTR, 10) |
| "pingpong_3" | PINGPONG_3 | 0x71800 | 0xd4 | &sdm845_pp_sblk | MERGE_3D_1 | IRQ(MDP_SSPP_TOP0_INTR, 11) |
| "pingpong_4" | PINGPONG_4 | 0x72000 | 0xd4 | &sdm845_pp_sblk | MERGE_3D_2 | IRQ(MDP_SSPP_TOP0_INTR2, 30) |
| "pingpong_5" | PINGPONG_5 | 0x72800 | 0xd4 | &sdm845_pp_sblk | MERGE_3D_2 | IRQ(MDP_SSPP_TOP0_INTR2, 31) |

`sc8180x_merge_3d` (dpu_merge_3d_cfg):

| name | id | base | len |
|---|---|---|---|
| "merge_3d_0" | MERGE_3D_0 | 0x83000 | 0x8 |
| "merge_3d_1" | MERGE_3D_1 | 0x83100 | 0x8 |
| "merge_3d_2" | MERGE_3D_2 | 0x83200 | 0x8 |

`sc8180x_dsc` (dpu_dsc_cfg):

| name | id | base | len |
|---|---|---|---|
| "dsc_0" | DSC_0 | 0x80000 | 0x140 |
| "dsc_1" | DSC_1 | 0x80400 | 0x140 |
| "dsc_2" | DSC_2 | 0x80800 | 0x140 |
| "dsc_3" | DSC_3 | 0x80c00 | 0x140 |
| "dsc_4" | DSC_4 | 0x81000 | 0x140 |
| "dsc_5" | DSC_5 | 0x81400 | 0x140 |

`sc8180x_wb` (dpu_wb_cfg):

| name | id | base | len | features | xin_id | clk_ctrl | intr_wb_done | maxlinewidth | format_list | num_formats |
|---|---|---|---|---|---|---|---|---|---|---|
| "wb_2" | WB_2 | 0x65000 | 0x2c8 | WB_SDM845_MASK | 6 | DPU_CLK_CTRL_WB2 | IRQ(MDP_SSPP_TOP0_INTR, 4) | 4096 | wb2_formats_rgb_yuv | count(wb2_formats_rgb_yuv) |

`sc8180x_intf` (dpu_intf_cfg):

| name | id | base | len | type | controller_id | prog_fetch_lines_worst_case | intr_underrun | intr_vsync | intr_tear_rd_ptr |
|---|---|---|---|---|---|---|---|---|---|
| "intf_0" | INTF_0 | 0x6a000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 24) | IRQ(MDP_SSPP_TOP0_INTR, 25) |  |
| "intf_1" | INTF_1 | 0x6a800 | 0x2bc | INTF_DSI | MSM_DSI_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 26) | IRQ(MDP_SSPP_TOP0_INTR, 27) | IRQ(MDP_INTF1_TEAR_INTR, 2) |
| "intf_2" | INTF_2 | 0x6b000 | 0x2bc | INTF_DSI | MSM_DSI_CONTROLLER_1 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 28) | IRQ(MDP_SSPP_TOP0_INTR, 29) | IRQ(MDP_INTF2_TEAR_INTR, 2) |
| "intf_3" | INTF_3 | 0x6b800 | 0x280 | INTF_DP | 999 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 30) | IRQ(MDP_SSPP_TOP0_INTR, 31) |  |
| "intf_4" | INTF_4 | 0x6c000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_1 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 20) | IRQ(MDP_SSPP_TOP0_INTR, 21) |  |
| "intf_5" | INTF_5 | 0x6c800 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_2 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 22) | IRQ(MDP_SSPP_TOP0_INTR, 23) |  |

- `sc8180x_perf_data` (dpu_perf_cfg): {max_bw_low=9600000, max_bw_high=9600000, min_core_ib=2400000, min_llcc_ib=800000, min_dram_ib=800000, min_prefill_lines=24, danger_lut_tbl={0xf, 0xffff, 0x0}, safe_lut_tbl={0xfff0, 0xf000, 0xffff}, qos_lut_tbl={{nentry=count(sc7180_qos_linear), entries=sc7180_qos_linear}, {nentry=count(sc7180_qos_macrotile), entries=sc7180_qos_macrotile}, {nentry=count(sc7180_qos_nrt), entries=sc7180_qos_nrt}}, cdp_cfg={{rd_enable=1, wr_enable=1}, {rd_enable=1, wr_enable=0}}, clk_inefficiency_factor=105, bw_inefficiency_factor=120}
- `sc8180x_mdss_ver` (dpu_mdss_version): {core_major_ver=5, core_minor_ver=1}
- Top-level `dpu_sc8180x_cfg`: {mdss_ver=&sc8180x_mdss_ver, caps=&sc8180x_dpu_caps, mdp=&sc8180x_mdp, cdm=&dpu_cdm_5_x, ctl=sc8180x_ctl, sspp=sc8180x_sspp, mixer=sc8180x_lm, dspp=sc8180x_dspp, dsc=sc8180x_dsc, pingpong=sc8180x_pp, merge_3d=sc8180x_merge_3d, wb=sc8180x_wb, intf=sc8180x_intf, vbif=&sdm845_vbif, perf=&sc8180x_perf_data}

## DPU 5.2: SM7150 (dpu_5_2_sm7150.h)

- `sm7150_dpu_caps` (dpu_caps): {max_mixer_width=DEFAULT_DPU_OUTPUT_LINE_WIDTH, max_mixer_blendstages=0xb, has_src_split=true, has_dim_layer=true, has_idle_pc=true, has_3d_merge=true, max_linewidth=2880, pixel_ram_size=DEFAULT_PIXEL_RAM_SIZE, max_hdeci_exp=MAX_HORZ_DECIMATION, max_vdeci_exp=MAX_VERT_DECIMATION}
- `sm7150_mdp` (dpu_mdp_cfg): {name="top_0", base=0x0, len=0x45c, clk_ctrls={VIG0@0x2ac:0, VIG1@0x2b4:0, DMA0@0x2ac:8, DMA1@0x2b4:8, DMA2@0x2bc:8, WB2@0x2bc:16}}
`sm7150_ctl` (dpu_ctl_cfg):

| name | id | base | len | intr_start |
|---|---|---|---|---|
| "ctl_0" | CTL_0 | 0x1000 | 0x1e0 | IRQ(MDP_SSPP_TOP0_INTR2, 9) |
| "ctl_1" | CTL_1 | 0x1200 | 0x1e0 | IRQ(MDP_SSPP_TOP0_INTR2, 10) |
| "ctl_2" | CTL_2 | 0x1400 | 0x1e0 | IRQ(MDP_SSPP_TOP0_INTR2, 11) |
| "ctl_3" | CTL_3 | 0x1600 | 0x1e0 | IRQ(MDP_SSPP_TOP0_INTR2, 12) |
| "ctl_4" | CTL_4 | 0x1800 | 0x1e0 | IRQ(MDP_SSPP_TOP0_INTR2, 13) |
| "ctl_5" | CTL_5 | 0x1a00 | 0x1e0 | IRQ(MDP_SSPP_TOP0_INTR2, 23) |

`sm7150_sspp` (dpu_sspp_cfg):

| name | id | base | len | type | features | sblk | xin_id | clk_ctrl |
|---|---|---|---|---|---|---|---|---|
| "sspp_0" | SSPP_VIG0 | 0x4000 | 0x1f0 | SSPP_TYPE_VIG | VIG_SDM845_MASK_NO_SDMA | &dpu_vig_sblk_qseed3_2_4 | 0 | DPU_CLK_CTRL_VIG0 |
| "sspp_1" | SSPP_VIG1 | 0x6000 | 0x1f0 | SSPP_TYPE_VIG | VIG_SDM845_MASK_NO_SDMA | &dpu_vig_sblk_qseed3_2_4 | 4 | DPU_CLK_CTRL_VIG1 |
| "sspp_2" | SSPP_DMA0 | 0x24000 | 0x1f0 | SSPP_TYPE_DMA | DMA_SDM845_MASK_NO_SDMA | &dpu_dma_sblk | 1 | DPU_CLK_CTRL_DMA0 |
| "sspp_9" | SSPP_DMA1 | 0x26000 | 0x1f0 | SSPP_TYPE_DMA | DMA_SDM845_MASK_NO_SDMA | &dpu_dma_sblk | 5 | DPU_CLK_CTRL_DMA1 |
| "sspp_10" | SSPP_DMA2 | 0x28000 | 0x1f0 | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_NO_SDMA | &dpu_dma_sblk | 9 | DPU_CLK_CTRL_DMA2 |

`sm7150_lm` (dpu_lm_cfg):

| name | id | base | len | features | sblk | lm_pair | pingpong | dspp |
|---|---|---|---|---|---|---|---|---|
| "lm_0" | LM_0 | 0x44000 | 0x320 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_1 | PINGPONG_0 | DSPP_0 |
| "lm_1" | LM_1 | 0x45000 | 0x320 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_0 | PINGPONG_1 | DSPP_1 |
| "lm_2" | LM_2 | 0x46000 | 0x320 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_3 | PINGPONG_2 |  |
| "lm_3" | LM_3 | 0x47000 | 0x320 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_2 | PINGPONG_3 |  |

`sm7150_dspp` (dpu_dspp_cfg):

| name | id | base | len | sblk |
|---|---|---|---|---|
| "dspp_0" | DSPP_0 | 0x54000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_1" | DSPP_1 | 0x56000 | 0x1800 | &sdm845_dspp_sblk |

`sm7150_pp` (dpu_pingpong_cfg):

| name | id | base | len | sblk | merge_3d | intr_done |
|---|---|---|---|---|---|---|
| "pingpong_0" | PINGPONG_0 | 0x70000 | 0xd4 | &sdm845_pp_sblk | MERGE_3D_0 | IRQ(MDP_SSPP_TOP0_INTR, 8) |
| "pingpong_1" | PINGPONG_1 | 0x70800 | 0xd4 | &sdm845_pp_sblk | MERGE_3D_0 | IRQ(MDP_SSPP_TOP0_INTR, 9) |
| "pingpong_2" | PINGPONG_2 | 0x71000 | 0xd4 | &sdm845_pp_sblk | MERGE_3D_1 | IRQ(MDP_SSPP_TOP0_INTR, 10) |
| "pingpong_3" | PINGPONG_3 | 0x71800 | 0xd4 | &sdm845_pp_sblk | MERGE_3D_1 | IRQ(MDP_SSPP_TOP0_INTR, 11) |

`sm7150_merge_3d` (dpu_merge_3d_cfg):

| name | id | base | len |
|---|---|---|---|
| "merge_3d_0" | MERGE_3D_0 | 0x83000 | 0x8 |
| "merge_3d_1" | MERGE_3D_1 | 0x83100 | 0x8 |

`sm7150_dsc` (dpu_dsc_cfg):

| name | id | base | len |
|---|---|---|---|
| "dsc_0" | DSC_0 | 0x80000 | 0x140 |
| "dsc_1" | DSC_1 | 0x80400 | 0x140 |

`sm7150_intf` (dpu_intf_cfg):

| name | id | base | len | type | controller_id | prog_fetch_lines_worst_case | intr_underrun | intr_vsync | intr_tear_rd_ptr |
|---|---|---|---|---|---|---|---|---|---|
| "intf_0" | INTF_0 | 0x6a000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 24) | IRQ(MDP_SSPP_TOP0_INTR, 25) |  |
| "intf_1" | INTF_1 | 0x6a800 | 0x2bc | INTF_DSI | MSM_DSI_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 26) | IRQ(MDP_SSPP_TOP0_INTR, 27) | IRQ(MDP_INTF1_TEAR_INTR, 2) |
| "intf_2" | INTF_2 | 0x6b000 | 0x2bc | INTF_DSI | MSM_DSI_CONTROLLER_1 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 28) | IRQ(MDP_SSPP_TOP0_INTR, 29) | IRQ(MDP_INTF2_TEAR_INTR, 2) |
| "intf_3" | INTF_3 | 0x6b800 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 30) | IRQ(MDP_SSPP_TOP0_INTR, 31) |  |

`sm7150_wb` (dpu_wb_cfg):

| name | id | base | len | features | xin_id | clk_ctrl | intr_wb_done | maxlinewidth | format_list | num_formats |
|---|---|---|---|---|---|---|---|---|---|---|
| "wb_2" | WB_2 | 0x65000 | 0x2c8 | WB_SDM845_MASK | 6 | DPU_CLK_CTRL_WB2 | IRQ(MDP_SSPP_TOP0_INTR, 4) | 4096 | wb2_formats_rgb_yuv | count(wb2_formats_rgb_yuv) |

- `sm7150_perf_data` (dpu_perf_cfg): {max_bw_low=7100000, max_bw_high=7100000, min_core_ib=2400000, min_llcc_ib=800000, min_dram_ib=800000, min_prefill_lines=24, danger_lut_tbl={0xf, 0xffff, 0x0}, safe_lut_tbl={0xfff8, 0xf000, 0xffff}, qos_lut_tbl={{nentry=count(sm8150_qos_linear), entries=sm8150_qos_linear}, {nentry=count(sc7180_qos_macrotile), entries=sc7180_qos_macrotile}, {nentry=count(sc7180_qos_nrt), entries=sc7180_qos_nrt}}, cdp_cfg={{rd_enable=1, wr_enable=1}, {rd_enable=1, wr_enable=0}}, clk_inefficiency_factor=105, bw_inefficiency_factor=120}
- `sm7150_mdss_ver` (dpu_mdss_version): {core_major_ver=5, core_minor_ver=2}
- Top-level `dpu_sm7150_cfg`: {mdss_ver=&sm7150_mdss_ver, caps=&sm7150_dpu_caps, mdp=&sm7150_mdp, cdm=&dpu_cdm_5_x, ctl=sm7150_ctl, sspp=sm7150_sspp, mixer=sm7150_lm, dspp=sm7150_dspp, pingpong=sm7150_pp, merge_3d=sm7150_merge_3d, dsc=sm7150_dsc, intf=sm7150_intf, wb=sm7150_wb, vbif=&sdm845_vbif, perf=&sm7150_perf_data}

## DPU 5.3: SM6150 (dpu_5_3_sm6150.h)

- `sm6150_dpu_caps` (dpu_caps): {max_mixer_width=DEFAULT_DPU_OUTPUT_LINE_WIDTH, max_mixer_blendstages=0x9, has_dim_layer=true, has_idle_pc=true, max_linewidth=2160, pixel_ram_size=DEFAULT_PIXEL_RAM_SIZE, max_hdeci_exp=MAX_HORZ_DECIMATION, max_vdeci_exp=MAX_VERT_DECIMATION}
- `sm6150_mdp` (dpu_mdp_cfg): {name="top_0", base=0x0, len=0x45c, clk_ctrls={VIG0@0x2ac:0, DMA0@0x2ac:8, DMA1@0x2b4:8, DMA2@0x2bc:8, DMA3@0x2c4:8, WB2@0x2bc:16}}
`sm6150_ctl` (dpu_ctl_cfg):

| name | id | base | len | intr_start |
|---|---|---|---|---|
| "ctl_0" | CTL_0 | 0x1000 | 0x1e0 | IRQ(MDP_SSPP_TOP0_INTR2, 9) |
| "ctl_1" | CTL_1 | 0x1200 | 0x1e0 | IRQ(MDP_SSPP_TOP0_INTR2, 10) |
| "ctl_2" | CTL_2 | 0x1400 | 0x1e0 | IRQ(MDP_SSPP_TOP0_INTR2, 11) |
| "ctl_3" | CTL_3 | 0x1600 | 0x1e0 | IRQ(MDP_SSPP_TOP0_INTR2, 12) |
| "ctl_4" | CTL_4 | 0x1800 | 0x1e0 | IRQ(MDP_SSPP_TOP0_INTR2, 13) |
| "ctl_5" | CTL_5 | 0x1a00 | 0x1e0 | IRQ(MDP_SSPP_TOP0_INTR2, 23) |

`sm6150_sspp` (dpu_sspp_cfg):

| name | id | base | len | type | features | sblk | xin_id | clk_ctrl |
|---|---|---|---|---|---|---|---|---|
| "sspp_0" | SSPP_VIG0 | 0x4000 | 0x1f0 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_2_4 | 0 | DPU_CLK_CTRL_VIG0 |
| "sspp_8" | SSPP_DMA0 | 0x24000 | 0x1f0 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 1 | DPU_CLK_CTRL_DMA0 |
| "sspp_9" | SSPP_DMA1 | 0x26000 | 0x1f0 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 5 | DPU_CLK_CTRL_DMA1 |
| "sspp_10" | SSPP_DMA2 | 0x28000 | 0x1f0 | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_SDMA | &dpu_dma_sblk | 9 | DPU_CLK_CTRL_DMA2 |
| "sspp_11" | SSPP_DMA3 | 0x2a000 | 0x1f0 | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_SDMA | &dpu_dma_sblk | 13 | DPU_CLK_CTRL_DMA3 |

`sm6150_lm` (dpu_lm_cfg):

| name | id | base | len | sblk | pingpong | dspp |
|---|---|---|---|---|---|---|
| "lm_0" | LM_0 | 0x44000 | 0x320 | &sdm845_lm_sblk | PINGPONG_0 | DSPP_0 |
| "lm_1" | LM_1 | 0x45000 | 0x320 | &sdm845_lm_sblk | PINGPONG_1 |  |
| "lm_2" | LM_2 | 0x46000 | 0x320 | &sdm845_lm_sblk | PINGPONG_2 |  |

`sm6150_dspp` (dpu_dspp_cfg):

| name | id | base | len | sblk |
|---|---|---|---|---|
| "dspp_0" | DSPP_0 | 0x54000 | 0x1800 | &sdm845_dspp_sblk |

`sm6150_pp` (dpu_pingpong_cfg):

| name | id | base | len | sblk | intr_done |
|---|---|---|---|---|---|
| "pingpong_0" | PINGPONG_0 | 0x70000 | 0xd4 | &sdm845_pp_sblk | IRQ(MDP_SSPP_TOP0_INTR, 8) |
| "pingpong_1" | PINGPONG_1 | 0x70800 | 0xd4 | &sdm845_pp_sblk | IRQ(MDP_SSPP_TOP0_INTR, 9) |
| "pingpong_2" | PINGPONG_2 | 0x71000 | 0xd4 | &sdm845_pp_sblk | IRQ(MDP_SSPP_TOP0_INTR, 10) |

`sm6150_wb` (dpu_wb_cfg):

| name | id | base | len | features | xin_id | clk_ctrl | intr_wb_done | maxlinewidth | format_list | num_formats |
|---|---|---|---|---|---|---|---|---|---|---|
| "wb_2" | WB_2 | 0x65000 | 0x2c8 | WB_SDM845_MASK | 6 | DPU_CLK_CTRL_WB2 | IRQ(MDP_SSPP_TOP0_INTR, 4) | 2160 | wb2_formats_rgb_yuv | count(wb2_formats_rgb_yuv) |

`sm6150_intf` (dpu_intf_cfg):

| name | id | base | len | type | controller_id | prog_fetch_lines_worst_case | intr_underrun | intr_vsync | intr_tear_rd_ptr |
|---|---|---|---|---|---|---|---|---|---|
| "intf_0" | INTF_0 | 0x6a000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 24) | IRQ(MDP_SSPP_TOP0_INTR, 25) |  |
| "intf_1" | INTF_1 | 0x6a800 | 0x2c0 | INTF_DSI | MSM_DSI_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 26) | IRQ(MDP_SSPP_TOP0_INTR, 27) | IRQ(MDP_INTF1_TEAR_INTR, 2) |
| "intf_3" | INTF_3 | 0x6b800 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 30) | IRQ(MDP_SSPP_TOP0_INTR, 31) |  |

- `sm6150_perf_data` (dpu_perf_cfg): {max_bw_low=4800000, max_bw_high=4800000, min_core_ib=2400000, min_llcc_ib=0, min_dram_ib=800000, min_prefill_lines=24, danger_lut_tbl={0xf, 0xffff, 0x0}, safe_lut_tbl={0xfff8, 0xf000, 0xffff}, qos_lut_tbl={{nentry=count(sm8150_qos_linear), entries=sm8150_qos_linear}, {nentry=count(sc7180_qos_macrotile), entries=sc7180_qos_macrotile}, {nentry=count(sc7180_qos_nrt), entries=sc7180_qos_nrt}}, cdp_cfg={{rd_enable=1, wr_enable=1}, {rd_enable=1, wr_enable=0}}, clk_inefficiency_factor=105, bw_inefficiency_factor=120}
- `sm6150_mdss_ver` (dpu_mdss_version): {core_major_ver=5, core_minor_ver=3}
- Top-level `dpu_sm6150_cfg`: {mdss_ver=&sm6150_mdss_ver, caps=&sm6150_dpu_caps, mdp=&sm6150_mdp, cdm=&dpu_cdm_5_x, ctl=sm6150_ctl, sspp=sm6150_sspp, mixer=sm6150_lm, dspp=sm6150_dspp, pingpong=sm6150_pp, wb=sm6150_wb, intf=sm6150_intf, vbif=&sdm845_vbif, perf=&sm6150_perf_data}

## DPU 5.4: SM6125 (dpu_5_4_sm6125.h)

- `sm6125_dpu_caps` (dpu_caps): {max_mixer_width=DEFAULT_DPU_OUTPUT_LINE_WIDTH, max_mixer_blendstages=0x6, has_dim_layer=true, has_idle_pc=true, max_linewidth=2160, pixel_ram_size=DEFAULT_PIXEL_RAM_SIZE, max_hdeci_exp=MAX_HORZ_DECIMATION, max_vdeci_exp=MAX_VERT_DECIMATION}
- `sm6125_mdp` (dpu_mdp_cfg): {name="top_0", base=0x0, len=0x45c, clk_ctrls={VIG0@0x2ac:0, DMA0@0x2ac:8, DMA1@0x2b4:8, WB2@0x2bc:16}}
`sm6125_ctl` (dpu_ctl_cfg):

| name | id | base | len | intr_start |
|---|---|---|---|---|
| "ctl_0" | CTL_0 | 0x1000 | 0x1e0 | IRQ(MDP_SSPP_TOP0_INTR2, 9) |
| "ctl_1" | CTL_1 | 0x1200 | 0x1e0 | IRQ(MDP_SSPP_TOP0_INTR2, 10) |
| "ctl_2" | CTL_2 | 0x1400 | 0x1e0 | IRQ(MDP_SSPP_TOP0_INTR2, 11) |
| "ctl_3" | CTL_3 | 0x1600 | 0x1e0 | IRQ(MDP_SSPP_TOP0_INTR2, 12) |
| "ctl_4" | CTL_4 | 0x1800 | 0x1e0 | IRQ(MDP_SSPP_TOP0_INTR2, 13) |
| "ctl_5" | CTL_5 | 0x1a00 | 0x1e0 | IRQ(MDP_SSPP_TOP0_INTR2, 23) |

`sm6125_sspp` (dpu_sspp_cfg):

| name | id | base | len | type | features | sblk | xin_id | clk_ctrl |
|---|---|---|---|---|---|---|---|---|
| "sspp_0" | SSPP_VIG0 | 0x4000 | 0x1f0 | SSPP_TYPE_VIG | VIG_SDM845_MASK_NO_SDMA | &dpu_vig_sblk_qseed3_2_4 | 0 | DPU_CLK_CTRL_VIG0 |
| "sspp_8" | SSPP_DMA0 | 0x24000 | 0x1f0 | SSPP_TYPE_DMA | DMA_SDM845_MASK_NO_SDMA | &dpu_dma_sblk | 1 | DPU_CLK_CTRL_DMA0 |
| "sspp_9" | SSPP_DMA1 | 0x26000 | 0x1f0 | SSPP_TYPE_DMA | DMA_SDM845_MASK_NO_SDMA | &dpu_dma_sblk | 5 | DPU_CLK_CTRL_DMA1 |

`sm6125_lm` (dpu_lm_cfg):

| name | id | base | len | sblk | lm_pair | pingpong | dspp |
|---|---|---|---|---|---|---|---|
| "lm_0" | LM_0 | 0x44000 | 0x320 | &sdm845_lm_sblk | LM_1 | PINGPONG_0 | DSPP_0 |
| "lm_1" | LM_1 | 0x45000 | 0x320 | &sdm845_lm_sblk | LM_0 | PINGPONG_1 | 0 |

`sm6125_dspp` (dpu_dspp_cfg):

| name | id | base | len | sblk |
|---|---|---|---|---|
| "dspp_0" | DSPP_0 | 0x54000 | 0x1800 | &sdm845_dspp_sblk |

`sm6125_pp` (dpu_pingpong_cfg):

| name | id | base | len | sblk | merge_3d | intr_done |
|---|---|---|---|---|---|---|
| "pingpong_0" | PINGPONG_0 | 0x70000 | 0xd4 | &sdm845_pp_sblk | 0 | IRQ(MDP_SSPP_TOP0_INTR, 8) |
| "pingpong_1" | PINGPONG_1 | 0x70800 | 0xd4 | &sdm845_pp_sblk | 0 | IRQ(MDP_SSPP_TOP0_INTR, 9) |

`sm6125_wb` (dpu_wb_cfg):

| name | id | base | len | features | xin_id | clk_ctrl | intr_wb_done | maxlinewidth | format_list | num_formats |
|---|---|---|---|---|---|---|---|---|---|---|
| "wb_2" | WB_2 | 0x65000 | 0x2c8 | WB_SDM845_MASK | 6 | DPU_CLK_CTRL_WB2 | IRQ(MDP_SSPP_TOP0_INTR, 4) | 2160 | wb2_formats_rgb_yuv | count(wb2_formats_rgb_yuv) |

`sm6125_intf` (dpu_intf_cfg):

| name | id | base | len | type | controller_id | prog_fetch_lines_worst_case | intr_underrun | intr_vsync | intr_tear_rd_ptr |
|---|---|---|---|---|---|---|---|---|---|
| "intf_0" | INTF_0 | 0x6a000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 24) | IRQ(MDP_SSPP_TOP0_INTR, 25) |  |
| "intf_1" | INTF_1 | 0x6a800 | 0x2c0 | INTF_DSI | 0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 26) | IRQ(MDP_SSPP_TOP0_INTR, 27) | IRQ(MDP_INTF1_TEAR_INTR, 2) |

- `sm6125_perf_data` (dpu_perf_cfg): {max_bw_low=4100000, max_bw_high=4100000, min_core_ib=2400000, min_llcc_ib=0, min_dram_ib=800000, min_prefill_lines=24, danger_lut_tbl={0xf, 0xffff, 0x0}, safe_lut_tbl={0xfff8, 0xf000, 0xffff}, qos_lut_tbl={{nentry=count(sm8150_qos_linear), entries=sm8150_qos_linear}, {nentry=count(sc7180_qos_macrotile), entries=sc7180_qos_macrotile}, {nentry=count(sc7180_qos_nrt), entries=sc7180_qos_nrt}}, cdp_cfg={{rd_enable=1, wr_enable=1}, {rd_enable=1, wr_enable=0}}, clk_inefficiency_factor=105, bw_inefficiency_factor=120}
- `sm6125_mdss_ver` (dpu_mdss_version): {core_major_ver=5, core_minor_ver=4}
- Top-level `dpu_sm6125_cfg`: {mdss_ver=&sm6125_mdss_ver, caps=&sm6125_dpu_caps, mdp=&sm6125_mdp, cdm=&dpu_cdm_5_x, ctl=sm6125_ctl, sspp=sm6125_sspp, mixer=sm6125_lm, dspp=sm6125_dspp, pingpong=sm6125_pp, wb=sm6125_wb, intf=sm6125_intf, vbif=&sdm845_vbif, perf=&sm6125_perf_data}

## DPU 6.0: SM8250 (dpu_6_0_sm8250.h)

- `sm8250_dpu_caps` (dpu_caps): {max_mixer_width=DEFAULT_DPU_OUTPUT_LINE_WIDTH, max_mixer_blendstages=0xb, has_src_split=true, has_dim_layer=true, has_idle_pc=true, has_3d_merge=true, max_linewidth=4096, pixel_ram_size=DEFAULT_PIXEL_RAM_SIZE}
- `sm8250_mdp` (dpu_mdp_cfg): {name="top_0", base=0x0, len=0x494, clk_ctrls={VIG0@0x2ac:0, VIG1@0x2b4:0, VIG2@0x2bc:0, VIG3@0x2c4:0, DMA0@0x2ac:8, DMA1@0x2b4:8, DMA2@0x2bc:8, DMA3@0x2c4:8, REG_DMA@0x2bc:20, WB2@0x2bc:16}}
`sm8250_ctl` (dpu_ctl_cfg):

| name | id | base | len | intr_start |
|---|---|---|---|---|
| "ctl_0" | CTL_0 | 0x1000 | 0x1e0 | IRQ(MDP_SSPP_TOP0_INTR2, 9) |
| "ctl_1" | CTL_1 | 0x1200 | 0x1e0 | IRQ(MDP_SSPP_TOP0_INTR2, 10) |
| "ctl_2" | CTL_2 | 0x1400 | 0x1e0 | IRQ(MDP_SSPP_TOP0_INTR2, 11) |
| "ctl_3" | CTL_3 | 0x1600 | 0x1e0 | IRQ(MDP_SSPP_TOP0_INTR2, 12) |
| "ctl_4" | CTL_4 | 0x1800 | 0x1e0 | IRQ(MDP_SSPP_TOP0_INTR2, 13) |
| "ctl_5" | CTL_5 | 0x1a00 | 0x1e0 | IRQ(MDP_SSPP_TOP0_INTR2, 23) |

`sm8250_sspp` (dpu_sspp_cfg):

| name | id | base | len | type | features | sblk | xin_id | clk_ctrl |
|---|---|---|---|---|---|---|---|---|
| "sspp_0" | SSPP_VIG0 | 0x4000 | 0x1f8 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_0 | 0 | DPU_CLK_CTRL_VIG0 |
| "sspp_1" | SSPP_VIG1 | 0x6000 | 0x1f8 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_0 | 4 | DPU_CLK_CTRL_VIG1 |
| "sspp_2" | SSPP_VIG2 | 0x8000 | 0x1f8 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_0 | 8 | DPU_CLK_CTRL_VIG2 |
| "sspp_3" | SSPP_VIG3 | 0xa000 | 0x1f8 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_0 | 12 | DPU_CLK_CTRL_VIG3 |
| "sspp_8" | SSPP_DMA0 | 0x24000 | 0x1f8 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 1 | DPU_CLK_CTRL_DMA0 |
| "sspp_9" | SSPP_DMA1 | 0x26000 | 0x1f8 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 5 | DPU_CLK_CTRL_DMA1 |
| "sspp_10" | SSPP_DMA2 | 0x28000 | 0x1f8 | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_SDMA | &dpu_dma_sblk | 9 | DPU_CLK_CTRL_DMA2 |
| "sspp_11" | SSPP_DMA3 | 0x2a000 | 0x1f8 | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_SDMA | &dpu_dma_sblk | 13 | DPU_CLK_CTRL_DMA3 |

`sm8250_lm` (dpu_lm_cfg):

| name | id | base | len | features | sblk | lm_pair | pingpong | dspp |
|---|---|---|---|---|---|---|---|---|
| "lm_0" | LM_0 | 0x44000 | 0x320 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_1 | PINGPONG_0 | DSPP_0 |
| "lm_1" | LM_1 | 0x45000 | 0x320 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_0 | PINGPONG_1 | DSPP_1 |
| "lm_2" | LM_2 | 0x46000 | 0x320 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_3 | PINGPONG_2 | DSPP_2 |
| "lm_3" | LM_3 | 0x47000 | 0x320 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_2 | PINGPONG_3 | DSPP_3 |
| "lm_4" | LM_4 | 0x48000 | 0x320 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_5 | PINGPONG_4 |  |
| "lm_5" | LM_5 | 0x49000 | 0x320 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_4 | PINGPONG_5 |  |

`sm8250_dspp` (dpu_dspp_cfg):

| name | id | base | len | sblk |
|---|---|---|---|---|
| "dspp_0" | DSPP_0 | 0x54000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_1" | DSPP_1 | 0x56000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_2" | DSPP_2 | 0x58000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_3" | DSPP_3 | 0x5a000 | 0x1800 | &sdm845_dspp_sblk |

`sm8250_pp` (dpu_pingpong_cfg):

| name | id | base | len | sblk | merge_3d | intr_done |
|---|---|---|---|---|---|---|
| "pingpong_0" | PINGPONG_0 | 0x70000 | 0xd4 | &sdm845_pp_sblk | MERGE_3D_0 | IRQ(MDP_SSPP_TOP0_INTR, 8) |
| "pingpong_1" | PINGPONG_1 | 0x70800 | 0xd4 | &sdm845_pp_sblk | MERGE_3D_0 | IRQ(MDP_SSPP_TOP0_INTR, 9) |
| "pingpong_2" | PINGPONG_2 | 0x71000 | 0xd4 | &sdm845_pp_sblk | MERGE_3D_1 | IRQ(MDP_SSPP_TOP0_INTR, 10) |
| "pingpong_3" | PINGPONG_3 | 0x71800 | 0xd4 | &sdm845_pp_sblk | MERGE_3D_1 | IRQ(MDP_SSPP_TOP0_INTR, 11) |
| "pingpong_4" | PINGPONG_4 | 0x72000 | 0xd4 | &sdm845_pp_sblk | MERGE_3D_2 | IRQ(MDP_SSPP_TOP0_INTR2, 30) |
| "pingpong_5" | PINGPONG_5 | 0x72800 | 0xd4 | &sdm845_pp_sblk | MERGE_3D_2 | IRQ(MDP_SSPP_TOP0_INTR2, 31) |

`sm8250_merge_3d` (dpu_merge_3d_cfg):

| name | id | base | len |
|---|---|---|---|
| "merge_3d_0" | MERGE_3D_0 | 0x83000 | 0x8 |
| "merge_3d_1" | MERGE_3D_1 | 0x83100 | 0x8 |
| "merge_3d_2" | MERGE_3D_2 | 0x83200 | 0x8 |

`sm8250_dsc` (dpu_dsc_cfg):

| name | id | base | len |
|---|---|---|---|
| "dsc_0" | DSC_0 | 0x80000 | 0x140 |
| "dsc_1" | DSC_1 | 0x80400 | 0x140 |
| "dsc_2" | DSC_2 | 0x80800 | 0x140 |
| "dsc_3" | DSC_3 | 0x80c00 | 0x140 |

`sm8250_intf` (dpu_intf_cfg):

| name | id | base | len | type | controller_id | prog_fetch_lines_worst_case | intr_underrun | intr_vsync | intr_tear_rd_ptr |
|---|---|---|---|---|---|---|---|---|---|
| "intf_0" | INTF_0 | 0x6a000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 24) | IRQ(MDP_SSPP_TOP0_INTR, 25) |  |
| "intf_1" | INTF_1 | 0x6a800 | 0x2c0 | INTF_DSI | MSM_DSI_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 26) | IRQ(MDP_SSPP_TOP0_INTR, 27) | IRQ(MDP_INTF1_TEAR_INTR, 2) |
| "intf_2" | INTF_2 | 0x6b000 | 0x2c0 | INTF_DSI | MSM_DSI_CONTROLLER_1 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 28) | IRQ(MDP_SSPP_TOP0_INTR, 29) | IRQ(MDP_INTF2_TEAR_INTR, 2) |
| "intf_3" | INTF_3 | 0x6b800 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 30) | IRQ(MDP_SSPP_TOP0_INTR, 31) |  |

`sm8250_wb` (dpu_wb_cfg):

| name | id | base | len | features | xin_id | clk_ctrl | intr_wb_done | maxlinewidth | format_list | num_formats |
|---|---|---|---|---|---|---|---|---|---|---|
| "wb_2" | WB_2 | 0x65000 | 0x2c8 | WB_SDM845_MASK | 6 | DPU_CLK_CTRL_WB2 | IRQ(MDP_SSPP_TOP0_INTR, 4) | 4096 | wb2_formats_rgb_yuv | count(wb2_formats_rgb_yuv) |

- `sm8250_perf_data` (dpu_perf_cfg): {max_bw_low=13700000, max_bw_high=16600000, min_core_ib=4800000, min_llcc_ib=0, min_dram_ib=800000, min_prefill_lines=35, danger_lut_tbl={0xf, 0xffff, 0x0}, safe_lut_tbl={0xfff0, 0xff00, 0xffff}, qos_lut_tbl={{nentry=count(sc7180_qos_linear), entries=sc7180_qos_linear}, {nentry=count(sc7180_qos_macrotile), entries=sc7180_qos_macrotile}, {nentry=count(sc7180_qos_nrt), entries=sc7180_qos_nrt}}, cdp_cfg={{rd_enable=1, wr_enable=1}, {rd_enable=1, wr_enable=0}}, clk_inefficiency_factor=105, bw_inefficiency_factor=120}
- `sm8250_mdss_ver` (dpu_mdss_version): {core_major_ver=6, core_minor_ver=0}
- Top-level `dpu_sm8250_cfg`: {mdss_ver=&sm8250_mdss_ver, caps=&sm8250_dpu_caps, mdp=&sm8250_mdp, cdm=&dpu_cdm_5_x, ctl=sm8250_ctl, sspp=sm8250_sspp, mixer=sm8250_lm, dspp=sm8250_dspp, dsc=sm8250_dsc, pingpong=sm8250_pp, merge_3d=sm8250_merge_3d, intf=sm8250_intf, vbif=&sdm845_vbif, wb=sm8250_wb, perf=&sm8250_perf_data}

## DPU 6.2: SC7180 (dpu_6_2_sc7180.h)

- `sc7180_dpu_caps` (dpu_caps): {max_mixer_width=DEFAULT_DPU_OUTPUT_LINE_WIDTH, max_mixer_blendstages=0x9, has_dim_layer=true, has_idle_pc=true, max_linewidth=DEFAULT_DPU_OUTPUT_LINE_WIDTH, pixel_ram_size=DEFAULT_PIXEL_RAM_SIZE}
- `sc7180_mdp` (dpu_mdp_cfg): {name="top_0", base=0x0, len=0x494, clk_ctrls={VIG0@0x2ac:0, DMA0@0x2ac:8, DMA1@0x2b4:8, DMA2@0x2c4:8, WB2@0x2bc:16}}
`sc7180_ctl` (dpu_ctl_cfg):

| name | id | base | len | intr_start |
|---|---|---|---|---|
| "ctl_0" | CTL_0 | 0x1000 | 0x1dc | IRQ(MDP_SSPP_TOP0_INTR2, 9) |
| "ctl_1" | CTL_1 | 0x1200 | 0x1dc | IRQ(MDP_SSPP_TOP0_INTR2, 10) |
| "ctl_2" | CTL_2 | 0x1400 | 0x1dc | IRQ(MDP_SSPP_TOP0_INTR2, 11) |

`sc7180_sspp` (dpu_sspp_cfg):

| name | id | base | len | type | features | sblk | xin_id | clk_ctrl |
|---|---|---|---|---|---|---|---|---|
| "sspp_0" | SSPP_VIG0 | 0x4000 | 0x1f8 | SSPP_TYPE_VIG | VIG_SDM845_MASK_NO_SDMA | &dpu_vig_sblk_qseed3_3_0 | 0 | DPU_CLK_CTRL_VIG0 |
| "sspp_8" | SSPP_DMA0 | 0x24000 | 0x1f8 | SSPP_TYPE_DMA | DMA_SDM845_MASK_NO_SDMA | &dpu_dma_sblk | 1 | DPU_CLK_CTRL_DMA0 |
| "sspp_9" | SSPP_DMA1 | 0x26000 | 0x1f8 | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_NO_SDMA | &dpu_dma_sblk | 5 | DPU_CLK_CTRL_DMA1 |
| "sspp_10" | SSPP_DMA2 | 0x28000 | 0x1f8 | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_NO_SDMA | &dpu_dma_sblk | 9 | DPU_CLK_CTRL_DMA2 |

`sc7180_lm` (dpu_lm_cfg):

| name | id | base | len | features | sblk | lm_pair | pingpong | dspp |
|---|---|---|---|---|---|---|---|---|
| "lm_0" | LM_0 | 0x44000 | 0x320 | MIXER_MSM8998_MASK | &sc7180_lm_sblk | LM_1 | PINGPONG_0 | DSPP_0 |
| "lm_1" | LM_1 | 0x45000 | 0x320 | MIXER_MSM8998_MASK | &sc7180_lm_sblk | LM_0 | PINGPONG_1 |  |

`sc7180_dspp` (dpu_dspp_cfg):

| name | id | base | len | sblk |
|---|---|---|---|---|
| "dspp_0" | DSPP_0 | 0x54000 | 0x1800 | &sdm845_dspp_sblk |

`sc7180_pp` (dpu_pingpong_cfg):

| name | id | base | len | sblk | merge_3d | intr_done |
|---|---|---|---|---|---|---|
| "pingpong_0" | PINGPONG_0 | 0x70000 | 0xd4 | &sdm845_pp_sblk | 0 | IRQ(MDP_SSPP_TOP0_INTR, 8) |
| "pingpong_1" | PINGPONG_1 | 0x70800 | 0xd4 | &sdm845_pp_sblk | 0 | IRQ(MDP_SSPP_TOP0_INTR, 9) |

`sc7180_intf` (dpu_intf_cfg):

| name | id | base | len | type | controller_id | prog_fetch_lines_worst_case | intr_underrun | intr_vsync | intr_tear_rd_ptr |
|---|---|---|---|---|---|---|---|---|---|
| "intf_0" | INTF_0 | 0x6a000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 24) | IRQ(MDP_SSPP_TOP0_INTR, 25) |  |
| "intf_1" | INTF_1 | 0x6a800 | 0x2c0 | INTF_DSI | MSM_DSI_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 26) | IRQ(MDP_SSPP_TOP0_INTR, 27) | IRQ(MDP_INTF1_TEAR_INTR, 2) |

`sc7180_wb` (dpu_wb_cfg):

| name | id | base | len | features | xin_id | clk_ctrl | intr_wb_done | maxlinewidth | format_list | num_formats |
|---|---|---|---|---|---|---|---|---|---|---|
| "wb_2" | WB_2 | 0x65000 | 0x2c8 | WB_SDM845_MASK | 6 | DPU_CLK_CTRL_WB2 | IRQ(MDP_SSPP_TOP0_INTR, 4) | 4096 | wb2_formats_rgb_yuv | count(wb2_formats_rgb_yuv) |

- `sc7180_perf_data` (dpu_perf_cfg): {max_bw_low=6800000, max_bw_high=6800000, min_core_ib=2400000, min_llcc_ib=800000, min_dram_ib=1600000, min_prefill_lines=24, danger_lut_tbl={0xff, 0xffff, 0x0}, safe_lut_tbl={0xfff0, 0xff00, 0xffff}, qos_lut_tbl={{nentry=count(sc7180_qos_linear), entries=sc7180_qos_linear}, {nentry=count(sc7180_qos_macrotile), entries=sc7180_qos_macrotile}, {nentry=count(sc7180_qos_nrt), entries=sc7180_qos_nrt}}, cdp_cfg={{rd_enable=1, wr_enable=1}, {rd_enable=1, wr_enable=0}}, clk_inefficiency_factor=105, bw_inefficiency_factor=120}
- `sc7180_mdss_ver` (dpu_mdss_version): {core_major_ver=6, core_minor_ver=2}
- Top-level `dpu_sc7180_cfg`: {mdss_ver=&sc7180_mdss_ver, caps=&sc7180_dpu_caps, mdp=&sc7180_mdp, cdm=&dpu_cdm_5_x, ctl=sc7180_ctl, sspp=sc7180_sspp, mixer=sc7180_lm, dspp=sc7180_dspp, pingpong=sc7180_pp, intf=sc7180_intf, wb=sc7180_wb, vbif=&sdm845_vbif, perf=&sc7180_perf_data}

## DPU 6.3: SM6115 (dpu_6_3_sm6115.h)

- `sm6115_dpu_caps` (dpu_caps): {max_mixer_width=DEFAULT_DPU_LINE_WIDTH, max_mixer_blendstages=0x4, has_dim_layer=true, has_idle_pc=true, max_linewidth=2160, pixel_ram_size=DEFAULT_PIXEL_RAM_SIZE}
- `sm6115_mdp` (dpu_mdp_cfg): {name="top_0", base=0x0, len=0x494, clk_ctrls={VIG0@0x2ac:0, DMA0@0x2ac:8}}
`sm6115_ctl` (dpu_ctl_cfg):

| name | id | base | len | intr_start |
|---|---|---|---|---|
| "ctl_0" | CTL_0 | 0x1000 | 0x1dc | IRQ(MDP_SSPP_TOP0_INTR2, 9) |

`sm6115_sspp` (dpu_sspp_cfg):

| name | id | base | len | type | features | sblk | xin_id | clk_ctrl |
|---|---|---|---|---|---|---|---|---|
| "sspp_0" | SSPP_VIG0 | 0x4000 | 0x1f8 | SSPP_TYPE_VIG | VIG_SDM845_MASK_NO_SDMA | &dpu_vig_sblk_qseed3_3_0 | 0 | DPU_CLK_CTRL_VIG0 |
| "sspp_8" | SSPP_DMA0 | 0x24000 | 0x1f8 | SSPP_TYPE_DMA | DMA_SDM845_MASK_NO_SDMA | &dpu_dma_sblk | 1 | DPU_CLK_CTRL_DMA0 |

`sm6115_lm` (dpu_lm_cfg):

| name | id | base | len | sblk | pingpong | dspp |
|---|---|---|---|---|---|---|
| "lm_0" | LM_0 | 0x44000 | 0x320 | &qcm2290_lm_sblk | PINGPONG_0 | DSPP_0 |

`sm6115_dspp` (dpu_dspp_cfg):

| name | id | base | len | sblk |
|---|---|---|---|---|
| "dspp_0" | DSPP_0 | 0x54000 | 0x1800 | &sdm845_dspp_sblk |

`sm6115_pp` (dpu_pingpong_cfg):

| name | id | base | len | sblk | merge_3d | intr_done |
|---|---|---|---|---|---|---|
| "pingpong_0" | PINGPONG_0 | 0x70000 | 0xd4 | &sdm845_pp_sblk | 0 | IRQ(MDP_SSPP_TOP0_INTR, 8) |

`sm6115_intf` (dpu_intf_cfg):

| name | id | base | len | type | controller_id | prog_fetch_lines_worst_case | intr_underrun | intr_vsync | intr_tear_rd_ptr |
|---|---|---|---|---|---|---|---|---|---|
| "intf_1" | INTF_1 | 0x6a800 | 0x2c0 | INTF_DSI | MSM_DSI_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 26) | IRQ(MDP_SSPP_TOP0_INTR, 27) | IRQ(MDP_INTF1_TEAR_INTR, 2) |

- `sm6115_perf_data` (dpu_perf_cfg): {max_bw_low=3100000, max_bw_high=4000000, min_core_ib=2400000, min_llcc_ib=800000, min_dram_ib=800000, min_prefill_lines=24, danger_lut_tbl={0xff, 0xffff, 0x0}, safe_lut_tbl={0xfff0, 0xff00, 0xffff}, qos_lut_tbl={{nentry=count(sc7180_qos_linear), entries=sc7180_qos_linear}, {nentry=count(sc7180_qos_macrotile), entries=sc7180_qos_macrotile}, {nentry=count(sc7180_qos_nrt), entries=sc7180_qos_nrt}}, cdp_cfg={{rd_enable=1, wr_enable=1}, {rd_enable=1, wr_enable=0}}, clk_inefficiency_factor=105, bw_inefficiency_factor=120}
- `sm6115_mdss_ver` (dpu_mdss_version): {core_major_ver=6, core_minor_ver=3}
- Top-level `dpu_sm6115_cfg`: {mdss_ver=&sm6115_mdss_ver, caps=&sm6115_dpu_caps, mdp=&sm6115_mdp, ctl=sm6115_ctl, sspp=sm6115_sspp, mixer=sm6115_lm, dspp=sm6115_dspp, pingpong=sm6115_pp, intf=sm6115_intf, vbif=&sdm845_vbif, perf=&sm6115_perf_data}

## DPU 6.4: SM6350 (dpu_6_4_sm6350.h)

- `sm6350_dpu_caps` (dpu_caps): {max_mixer_width=DEFAULT_DPU_OUTPUT_LINE_WIDTH, max_mixer_blendstages=0x7, has_src_split=true, has_dim_layer=true, has_idle_pc=true, max_linewidth=DEFAULT_DPU_OUTPUT_LINE_WIDTH, pixel_ram_size=DEFAULT_PIXEL_RAM_SIZE}
- `sm6350_mdp` (dpu_mdp_cfg): {name="top_0", base=0x0, len=0x494, clk_ctrls={VIG0@0x2ac:0, DMA0@0x2ac:8, DMA1@0x2b4:8, DMA2@0x2c4:8, WB2@0x2bc:16, REG_DMA@0x2bc:20}}
`sm6350_ctl` (dpu_ctl_cfg):

| name | id | base | len | intr_start |
|---|---|---|---|---|
| "ctl_0" | CTL_0 | 0x1000 | 0x1dc | IRQ(MDP_SSPP_TOP0_INTR2, 9) |
| "ctl_1" | CTL_1 | 0x1200 | 0x1dc | IRQ(MDP_SSPP_TOP0_INTR2, 10) |
| "ctl_2" | CTL_2 | 0x1400 | 0x1dc | IRQ(MDP_SSPP_TOP0_INTR2, 11) |
| "ctl_3" | CTL_3 | 0x1600 | 0x1dc | IRQ(MDP_SSPP_TOP0_INTR2, 12) |

`sm6350_sspp` (dpu_sspp_cfg):

| name | id | base | len | type | features | sblk | xin_id | clk_ctrl |
|---|---|---|---|---|---|---|---|---|
| "sspp_0" | SSPP_VIG0 | 0x4000 | 0x1f8 | SSPP_TYPE_VIG | VIG_SDM845_MASK_NO_SDMA | &dpu_vig_sblk_qseed3_3_0 | 0 | DPU_CLK_CTRL_VIG0 |
| "sspp_8" | SSPP_DMA0 | 0x24000 | 0x1f8 | SSPP_TYPE_DMA | DMA_SDM845_MASK_NO_SDMA | &dpu_dma_sblk | 1 | DPU_CLK_CTRL_DMA0 |
| "sspp_9" | SSPP_DMA1 | 0x26000 | 0x1f8 | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_NO_SDMA | &dpu_dma_sblk | 5 | DPU_CLK_CTRL_DMA1 |
| "sspp_10" | SSPP_DMA2 | 0x28000 | 0x1f8 | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_NO_SDMA | &dpu_dma_sblk | 9 | DPU_CLK_CTRL_DMA2 |

`sm6350_lm` (dpu_lm_cfg):

| name | id | base | len | features | sblk | lm_pair | pingpong | dspp |
|---|---|---|---|---|---|---|---|---|
| "lm_0" | LM_0 | 0x44000 | 0x320 | MIXER_MSM8998_MASK | &sc7180_lm_sblk | LM_1 | PINGPONG_0 | DSPP_0 |
| "lm_1" | LM_1 | 0x45000 | 0x320 | MIXER_MSM8998_MASK | &sc7180_lm_sblk | LM_0 | PINGPONG_1 | 0 |

`sm6350_dspp` (dpu_dspp_cfg):

| name | id | base | len | sblk |
|---|---|---|---|---|
| "dspp_0" | DSPP_0 | 0x54000 | 0x1800 | &sdm845_dspp_sblk |

`sm6350_pp` (dpu_pingpong_cfg; declared without `const` in the source, which the generator first missed):

| name | id | base | len | sblk | merge_3d | intr_done |
|---|---|---|---|---|---|---|
| "pingpong_0" | PINGPONG_0 | 0x70000 | 0xd4 | &sdm845_pp_sblk | 0 | IRQ(MDP_SSPP_TOP0_INTR, 8) |
| "pingpong_1" | PINGPONG_1 | 0x70800 | 0xd4 | &sdm845_pp_sblk | 0 | IRQ(MDP_SSPP_TOP0_INTR, 9) |

`sm6350_dsc` (dpu_dsc_cfg):

| name | id | base | len |
|---|---|---|---|
| "dsc_0" | DSC_0 | 0x80000 | 0x140 |

`sm6350_wb` (dpu_wb_cfg):

| name | id | base | len | features | xin_id | clk_ctrl | intr_wb_done | maxlinewidth | format_list | num_formats |
|---|---|---|---|---|---|---|---|---|---|---|
| "wb_2" | WB_2 | 0x65000 | 0x2c8 | WB_SDM845_MASK | 6 | DPU_CLK_CTRL_WB2 | IRQ(MDP_SSPP_TOP0_INTR, 4) | 1920 | wb2_formats_rgb_yuv | count(wb2_formats_rgb_yuv) |

`sm6350_intf` (dpu_intf_cfg):

| name | id | base | len | type | controller_id | prog_fetch_lines_worst_case | intr_underrun | intr_vsync | intr_tear_rd_ptr |
|---|---|---|---|---|---|---|---|---|---|
| "intf_0" | INTF_0 | 0x6a000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_0 | 35 | IRQ(MDP_SSPP_TOP0_INTR, 24) | IRQ(MDP_SSPP_TOP0_INTR, 25) |  |
| "intf_1" | INTF_1 | 0x6a800 | 0x2c0 | INTF_DSI | MSM_DSI_CONTROLLER_0 | 35 | IRQ(MDP_SSPP_TOP0_INTR, 26) | IRQ(MDP_SSPP_TOP0_INTR, 27) | IRQ(MDP_INTF1_TEAR_INTR, 2) |

- `sm6350_perf_data` (dpu_perf_cfg): {max_bw_low=4200000, max_bw_high=5100000, min_core_ib=2500000, min_llcc_ib=0, min_dram_ib=1600000, min_prefill_lines=35, danger_lut_tbl={0xffff, 0xffff, 0x0}, safe_lut_tbl={0xff00, 0xff00, 0xffff}, qos_lut_tbl={{nentry=count(sm6350_qos_linear_macrotile), entries=sm6350_qos_linear_macrotile}, {nentry=count(sm6350_qos_linear_macrotile), entries=sm6350_qos_linear_macrotile}, {nentry=count(sc7180_qos_nrt), entries=sc7180_qos_nrt}}, cdp_cfg={{rd_enable=1, wr_enable=1}, {rd_enable=1, wr_enable=0}}, clk_inefficiency_factor=105, bw_inefficiency_factor=120}
- `sm6350_mdss_ver` (dpu_mdss_version): {core_major_ver=6, core_minor_ver=4}
- Top-level `dpu_sm6350_cfg`: {mdss_ver=&sm6350_mdss_ver, caps=&sm6350_dpu_caps, mdp=&sm6350_mdp, cdm=&dpu_cdm_5_x, ctl=sm6350_ctl, sspp=sm6350_sspp, mixer=sm6350_lm, dspp=sm6350_dspp, dsc=sm6350_dsc, pingpong=sm6350_pp, wb=sm6350_wb, intf=sm6350_intf, vbif=&sdm845_vbif, perf=&sm6350_perf_data}

## DPU 6.5: QCM2290 (dpu_6_5_qcm2290.h)

- `qcm2290_dpu_caps` (dpu_caps): {max_mixer_width=DEFAULT_DPU_LINE_WIDTH, max_mixer_blendstages=0x4, has_dim_layer=true, has_idle_pc=true, max_linewidth=2160, pixel_ram_size=DEFAULT_PIXEL_RAM_SIZE}
- `qcm2290_mdp` (dpu_mdp_cfg): {name="top_0", base=0x0, len=0x494, clk_ctrls={VIG0@0x2ac:0, DMA0@0x2ac:8}}
`qcm2290_ctl` (dpu_ctl_cfg):

| name | id | base | len | intr_start |
|---|---|---|---|---|
| "ctl_0" | CTL_0 | 0x1000 | 0x1dc | IRQ(MDP_SSPP_TOP0_INTR2, 9) |

`qcm2290_sspp` (dpu_sspp_cfg):

| name | id | base | len | type | features | sblk | xin_id | clk_ctrl |
|---|---|---|---|---|---|---|---|---|
| "sspp_0" | SSPP_VIG0 | 0x4000 | 0x1f8 | SSPP_TYPE_VIG | VIG_QCM2290_MASK | &dpu_vig_sblk_noscale | 0 | DPU_CLK_CTRL_VIG0 |
| "sspp_8" | SSPP_DMA0 | 0x24000 | 0x1f8 | SSPP_TYPE_DMA | DMA_SDM845_MASK_NO_SDMA | &dpu_dma_sblk | 1 | DPU_CLK_CTRL_DMA0 |

`qcm2290_lm` (dpu_lm_cfg):

| name | id | base | len | sblk | pingpong | dspp |
|---|---|---|---|---|---|---|
| "lm_0" | LM_0 | 0x44000 | 0x320 | &qcm2290_lm_sblk | PINGPONG_0 | DSPP_0 |

`qcm2290_dspp` (dpu_dspp_cfg):

| name | id | base | len | sblk |
|---|---|---|---|---|
| "dspp_0" | DSPP_0 | 0x54000 | 0x1800 | &sdm845_dspp_sblk |

`qcm2290_pp` (dpu_pingpong_cfg):

| name | id | base | len | sblk | merge_3d | intr_done |
|---|---|---|---|---|---|---|
| "pingpong_0" | PINGPONG_0 | 0x70000 | 0xd4 | &sdm845_pp_sblk | 0 | IRQ(MDP_SSPP_TOP0_INTR, 8) |

`qcm2290_intf` (dpu_intf_cfg):

| name | id | base | len | type | controller_id | prog_fetch_lines_worst_case | intr_underrun | intr_vsync | intr_tear_rd_ptr |
|---|---|---|---|---|---|---|---|---|---|
| "intf_1" | INTF_1 | 0x6a800 | 0x2c0 | INTF_DSI | MSM_DSI_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 26) | IRQ(MDP_SSPP_TOP0_INTR, 27) | IRQ(MDP_INTF1_TEAR_INTR, 2) |

- `qcm2290_perf_data` (dpu_perf_cfg): {max_bw_low=2700000, max_bw_high=2700000, min_core_ib=1300000, min_llcc_ib=0, min_dram_ib=1600000, min_prefill_lines=24, danger_lut_tbl={0xff, 0x0, 0x0}, safe_lut_tbl={0xfff0, 0x0, 0x0}, qos_lut_tbl={{nentry=count(qcm2290_qos_linear), entries=qcm2290_qos_linear}}, cdp_cfg={{rd_enable=1, wr_enable=1}, {rd_enable=1, wr_enable=0}}, clk_inefficiency_factor=105, bw_inefficiency_factor=120}
- `qcm2290_mdss_ver` (dpu_mdss_version): {core_major_ver=6, core_minor_ver=5}
- Top-level `dpu_qcm2290_cfg`: {mdss_ver=&qcm2290_mdss_ver, caps=&qcm2290_dpu_caps, mdp=&qcm2290_mdp, ctl=qcm2290_ctl, sspp=qcm2290_sspp, mixer=qcm2290_lm, dspp=qcm2290_dspp, pingpong=qcm2290_pp, intf=qcm2290_intf, vbif=&sdm845_vbif, perf=&qcm2290_perf_data}

## DPU 6.9: SM6375 (dpu_6_9_sm6375.h)

- `sm6375_dpu_caps` (dpu_caps): {max_mixer_width=DEFAULT_DPU_LINE_WIDTH, max_mixer_blendstages=0x4, has_dim_layer=true, has_idle_pc=true, max_linewidth=2160, pixel_ram_size=DEFAULT_PIXEL_RAM_SIZE}
- `sm6375_mdp` (dpu_mdp_cfg): {name="top_0", base=0x0, len=0x494, clk_ctrls={VIG0@0x2ac:0, DMA0@0x2ac:8}}
`sm6375_ctl` (dpu_ctl_cfg):

| name | id | base | len | intr_start |
|---|---|---|---|---|
| "ctl_0" | CTL_0 | 0x1000 | 0x1dc | IRQ(MDP_SSPP_TOP0_INTR2, 9) |

`sm6375_sspp` (dpu_sspp_cfg):

| name | id | base | len | type | features | sblk | xin_id | clk_ctrl |
|---|---|---|---|---|---|---|---|---|
| "sspp_0" | SSPP_VIG0 | 0x4000 | 0x1f8 | SSPP_TYPE_VIG | VIG_SDM845_MASK_NO_SDMA | &dpu_vig_sblk_qseed3_3_0 | 0 | DPU_CLK_CTRL_VIG0 |
| "sspp_8" | SSPP_DMA0 | 0x24000 | 0x1f8 | SSPP_TYPE_DMA | DMA_SDM845_MASK_NO_SDMA | &dpu_dma_sblk | 1 | DPU_CLK_CTRL_DMA0 |

`sm6375_lm` (dpu_lm_cfg):

| name | id | base | len | sblk | lm_pair | pingpong | dspp |
|---|---|---|---|---|---|---|---|
| "lm_0" | LM_0 | 0x44000 | 0x320 | &qcm2290_lm_sblk | 0 | PINGPONG_0 | DSPP_0 |

`sm6375_dspp` (dpu_dspp_cfg):

| name | id | base | len | sblk |
|---|---|---|---|---|
| "dspp_0" | DSPP_0 | 0x54000 | 0x1800 | &sdm845_dspp_sblk |

`sm6375_pp` (dpu_pingpong_cfg):

| name | id | base | len | sblk | merge_3d | intr_done |
|---|---|---|---|---|---|---|
| "pingpong_0" | PINGPONG_0 | 0x70000 | 0xd4 | &sdm845_pp_sblk | 0 | IRQ(MDP_SSPP_TOP0_INTR, 8) |

`sm6375_dsc` (dpu_dsc_cfg):

| name | id | base | len |
|---|---|---|---|
| "dsc_0" | DSC_0 | 0x80000 | 0x140 |

`sm6375_intf` (dpu_intf_cfg):

| name | id | base | len | type | controller_id | prog_fetch_lines_worst_case | intr_underrun | intr_vsync | intr_tear_rd_ptr |
|---|---|---|---|---|---|---|---|---|---|
| "intf_1" | INTF_1 | 0x6a800 | 0x2c0 | INTF_DSI | MSM_DSI_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 26) | IRQ(MDP_SSPP_TOP0_INTR, 27) | IRQ(MDP_INTF1_TEAR_INTR, 2) |

- `sm6375_perf_data` (dpu_perf_cfg): {max_bw_low=5200000, max_bw_high=6200000, min_core_ib=2500000, min_llcc_ib=0, min_dram_ib=1600000, min_prefill_lines=24, danger_lut_tbl={0xffff, 0xffff, 0x0}, safe_lut_tbl={0xfe00, 0xfe00, 0xffff}, qos_lut_tbl={{nentry=count(sm6350_qos_linear_macrotile), entries=sm6350_qos_linear_macrotile}, {nentry=count(sm6350_qos_linear_macrotile), entries=sm6350_qos_linear_macrotile}, {nentry=count(sc7180_qos_nrt), entries=sc7180_qos_nrt}}, cdp_cfg={{rd_enable=1, wr_enable=1}, {rd_enable=1, wr_enable=0}}, clk_inefficiency_factor=105, bw_inefficiency_factor=120}
- `sm6375_mdss_ver` (dpu_mdss_version): {core_major_ver=6, core_minor_ver=9}
- Top-level `dpu_sm6375_cfg`: {mdss_ver=&sm6375_mdss_ver, caps=&sm6375_dpu_caps, mdp=&sm6375_mdp, ctl=sm6375_ctl, sspp=sm6375_sspp, mixer=sm6375_lm, dspp=sm6375_dspp, dsc=sm6375_dsc, pingpong=sm6375_pp, intf=sm6375_intf, vbif=&sdm845_vbif, perf=&sm6375_perf_data}

## DPU 7.0: SM8350 (dpu_7_0_sm8350.h)

- `sm8350_dpu_caps` (dpu_caps): {max_mixer_width=DEFAULT_DPU_OUTPUT_LINE_WIDTH, max_mixer_blendstages=0xb, has_src_split=true, has_dim_layer=true, has_idle_pc=true, has_3d_merge=true, max_linewidth=4096, pixel_ram_size=DEFAULT_PIXEL_RAM_SIZE}
- `sm8350_mdp` (dpu_mdp_cfg): {name="top_0", base=0x0, len=0x494, clk_ctrls={VIG0@0x2ac:0, VIG1@0x2b4:0, VIG2@0x2bc:0, VIG3@0x2c4:0, DMA0@0x2ac:8, DMA1@0x2b4:8, DMA2@0x2bc:8, DMA3@0x2c4:8, WB2@0x2bc:16, REG_DMA@0x2bc:20}}
`sm8350_ctl` (dpu_ctl_cfg):

| name | id | base | len | intr_start |
|---|---|---|---|---|
| "ctl_0" | CTL_0 | 0x15000 | 0x1e8 | IRQ(MDP_SSPP_TOP0_INTR2, 9) |
| "ctl_1" | CTL_1 | 0x16000 | 0x1e8 | IRQ(MDP_SSPP_TOP0_INTR2, 10) |
| "ctl_2" | CTL_2 | 0x17000 | 0x1e8 | IRQ(MDP_SSPP_TOP0_INTR2, 11) |
| "ctl_3" | CTL_3 | 0x18000 | 0x1e8 | IRQ(MDP_SSPP_TOP0_INTR2, 12) |
| "ctl_4" | CTL_4 | 0x19000 | 0x1e8 | IRQ(MDP_SSPP_TOP0_INTR2, 13) |
| "ctl_5" | CTL_5 | 0x1a000 | 0x1e8 | IRQ(MDP_SSPP_TOP0_INTR2, 23) |

`sm8350_sspp` (dpu_sspp_cfg):

| name | id | base | len | type | features | sblk | xin_id | clk_ctrl |
|---|---|---|---|---|---|---|---|---|
| "sspp_0" | SSPP_VIG0 | 0x4000 | 0x1f8 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_0 | 0 | DPU_CLK_CTRL_VIG0 |
| "sspp_1" | SSPP_VIG1 | 0x6000 | 0x1f8 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_0 | 4 | DPU_CLK_CTRL_VIG1 |
| "sspp_2" | SSPP_VIG2 | 0x8000 | 0x1f8 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_0 | 8 | DPU_CLK_CTRL_VIG2 |
| "sspp_3" | SSPP_VIG3 | 0xa000 | 0x1f8 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_0 | 12 | DPU_CLK_CTRL_VIG3 |
| "sspp_8" | SSPP_DMA0 | 0x24000 | 0x1f8 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 1 | DPU_CLK_CTRL_DMA0 |
| "sspp_9" | SSPP_DMA1 | 0x26000 | 0x1f8 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 5 | DPU_CLK_CTRL_DMA1 |
| "sspp_10" | SSPP_DMA2 | 0x28000 | 0x1f8 | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_SDMA | &dpu_dma_sblk | 9 | DPU_CLK_CTRL_DMA2 |
| "sspp_11" | SSPP_DMA3 | 0x2a000 | 0x1f8 | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_SDMA | &dpu_dma_sblk | 13 | DPU_CLK_CTRL_DMA3 |

`sm8350_lm` (dpu_lm_cfg):

| name | id | base | len | features | sblk | lm_pair | pingpong | dspp |
|---|---|---|---|---|---|---|---|---|
| "lm_0" | LM_0 | 0x44000 | 0x320 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_1 | PINGPONG_0 | DSPP_0 |
| "lm_1" | LM_1 | 0x45000 | 0x320 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_0 | PINGPONG_1 | DSPP_1 |
| "lm_2" | LM_2 | 0x46000 | 0x320 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_3 | PINGPONG_2 | DSPP_2 |
| "lm_3" | LM_3 | 0x47000 | 0x320 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_2 | PINGPONG_3 | DSPP_3 |
| "lm_4" | LM_4 | 0x48000 | 0x320 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_5 | PINGPONG_4 |  |
| "lm_5" | LM_5 | 0x49000 | 0x320 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_4 | PINGPONG_5 |  |

`sm8350_dspp` (dpu_dspp_cfg):

| name | id | base | len | sblk |
|---|---|---|---|---|
| "dspp_0" | DSPP_0 | 0x54000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_1" | DSPP_1 | 0x56000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_2" | DSPP_2 | 0x58000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_3" | DSPP_3 | 0x5a000 | 0x1800 | &sdm845_dspp_sblk |

`sm8350_pp` (dpu_pingpong_cfg):

| name | id | base | len | sblk | merge_3d | intr_done |
|---|---|---|---|---|---|---|
| "pingpong_0" | PINGPONG_0 | 0x69000 | 0 | &sc7280_pp_sblk | MERGE_3D_0 | IRQ(MDP_SSPP_TOP0_INTR, 8) |
| "pingpong_1" | PINGPONG_1 | 0x6a000 | 0 | &sc7280_pp_sblk | MERGE_3D_0 | IRQ(MDP_SSPP_TOP0_INTR, 9) |
| "pingpong_2" | PINGPONG_2 | 0x6b000 | 0 | &sc7280_pp_sblk | MERGE_3D_1 | IRQ(MDP_SSPP_TOP0_INTR, 10) |
| "pingpong_3" | PINGPONG_3 | 0x6c000 | 0 | &sc7280_pp_sblk | MERGE_3D_1 | IRQ(MDP_SSPP_TOP0_INTR, 11) |
| "pingpong_4" | PINGPONG_4 | 0x6d000 | 0 | &sc7280_pp_sblk | MERGE_3D_2 | IRQ(MDP_SSPP_TOP0_INTR2, 30) |
| "pingpong_5" | PINGPONG_5 | 0x6e000 | 0 | &sc7280_pp_sblk | MERGE_3D_2 | IRQ(MDP_SSPP_TOP0_INTR2, 31) |

`sm8350_merge_3d` (dpu_merge_3d_cfg):

| name | id | base | len |
|---|---|---|---|
| "merge_3d_0" | MERGE_3D_0 | 0x4e000 | 0x8 |
| "merge_3d_1" | MERGE_3D_1 | 0x4f000 | 0x8 |
| "merge_3d_2" | MERGE_3D_2 | 0x50000 | 0x8 |

`sm8350_dsc` (dpu_dsc_cfg):

| name | id | base | len | features | sblk |
|---|---|---|---|---|---|
| "dce_0_0" | DSC_0 | 0x80000 | 0x4 |  | &dsc_sblk_0 |
| "dce_0_1" | DSC_1 | 0x80000 | 0x4 |  | &dsc_sblk_1 |
| "dce_1_0" | DSC_2 | 0x81000 | 0x4 | DPU_DSC_NATIVE_42x_EN | &dsc_sblk_0 |
| "dce_1_1" | DSC_3 | 0x81000 | 0x4 | DPU_DSC_NATIVE_42x_EN | &dsc_sblk_1 |

`sm8350_wb` (dpu_wb_cfg):

| name | id | base | len | features | xin_id | clk_ctrl | intr_wb_done | maxlinewidth | format_list | num_formats |
|---|---|---|---|---|---|---|---|---|---|---|
| "wb_2" | WB_2 | 0x65000 | 0x2c8 | WB_SDM845_MASK | 6 | DPU_CLK_CTRL_WB2 | IRQ(MDP_SSPP_TOP0_INTR, 4) | 4096 | wb2_formats_rgb_yuv | count(wb2_formats_rgb_yuv) |

`sm8350_intf` (dpu_intf_cfg):

| name | id | base | len | type | controller_id | prog_fetch_lines_worst_case | intr_underrun | intr_vsync | intr_tear_rd_ptr |
|---|---|---|---|---|---|---|---|---|---|
| "intf_0" | INTF_0 | 0x34000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 24) | IRQ(MDP_SSPP_TOP0_INTR, 25) |  |
| "intf_1" | INTF_1 | 0x35000 | 0x2c4 | INTF_DSI | MSM_DSI_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 26) | IRQ(MDP_SSPP_TOP0_INTR, 27) | IRQ(MDP_INTF1_TEAR_INTR, 2) |
| "intf_2" | INTF_2 | 0x36000 | 0x2c4 | INTF_DSI | MSM_DSI_CONTROLLER_1 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 28) | IRQ(MDP_SSPP_TOP0_INTR, 29) | IRQ(MDP_INTF2_TEAR_INTR, 2) |
| "intf_3" | INTF_3 | 0x37000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 30) | IRQ(MDP_SSPP_TOP0_INTR, 31) |  |

- `sm8350_perf_data` (dpu_perf_cfg): {max_bw_low=11800000, max_bw_high=15500000, min_core_ib=2500000, min_llcc_ib=0, min_dram_ib=800000, min_prefill_lines=40, danger_lut_tbl={0x3ffff, 0x3ffff, 0x0}, safe_lut_tbl={0xfe00, 0xfe00, 0xffff}, qos_lut_tbl={{nentry=count(sc7180_qos_linear), entries=sc7180_qos_linear}, {nentry=count(sc7180_qos_macrotile), entries=sc7180_qos_macrotile}, {nentry=count(sc7180_qos_nrt), entries=sc7180_qos_nrt}}, cdp_cfg={{rd_enable=1, wr_enable=1}, {rd_enable=1, wr_enable=0}}, clk_inefficiency_factor=105, bw_inefficiency_factor=120}
- `sm8350_mdss_ver` (dpu_mdss_version): {core_major_ver=7, core_minor_ver=0}
- Top-level `dpu_sm8350_cfg`: {mdss_ver=&sm8350_mdss_ver, caps=&sm8350_dpu_caps, mdp=&sm8350_mdp, cdm=&dpu_cdm_5_x, ctl=sm8350_ctl, sspp=sm8350_sspp, mixer=sm8350_lm, dspp=sm8350_dspp, pingpong=sm8350_pp, dsc=sm8350_dsc, merge_3d=sm8350_merge_3d, wb=sm8350_wb, intf=sm8350_intf, vbif=&sdm845_vbif, perf=&sm8350_perf_data}

## DPU 7.2: SC7280 (dpu_7_2_sc7280.h)

- `sc7280_dpu_caps` (dpu_caps): {max_mixer_width=DEFAULT_DPU_OUTPUT_LINE_WIDTH, max_mixer_blendstages=0x7, has_dim_layer=true, has_idle_pc=true, max_linewidth=2400, has_3d_merge=true, pixel_ram_size=DEFAULT_PIXEL_RAM_SIZE}
- `sc7280_mdp` (dpu_mdp_cfg): {name="top_0", base=0x0, len=0x2014, clk_ctrls={VIG0@0x2ac:0, DMA0@0x2ac:8, DMA1@0x2b4:8, DMA2@0x2c4:8, WB2@0x2bc:16}}
`sc7280_ctl` (dpu_ctl_cfg):

| name | id | base | len | intr_start |
|---|---|---|---|---|
| "ctl_0" | CTL_0 | 0x15000 | 0x1e8 | IRQ(MDP_SSPP_TOP0_INTR2, 9) |
| "ctl_1" | CTL_1 | 0x16000 | 0x1e8 | IRQ(MDP_SSPP_TOP0_INTR2, 10) |
| "ctl_2" | CTL_2 | 0x17000 | 0x1e8 | IRQ(MDP_SSPP_TOP0_INTR2, 11) |
| "ctl_3" | CTL_3 | 0x18000 | 0x1e8 | IRQ(MDP_SSPP_TOP0_INTR2, 12) |

`sc7280_sspp` (dpu_sspp_cfg):

| name | id | base | len | type | features | sblk | xin_id | clk_ctrl |
|---|---|---|---|---|---|---|---|---|
| "sspp_0" | SSPP_VIG0 | 0x4000 | 0x1f8 | SSPP_TYPE_VIG | VIG_SC7280_MASK_SDMA | &dpu_vig_sblk_qseed3_3_0_rot_v2 | 0 | DPU_CLK_CTRL_VIG0 |
| "sspp_8" | SSPP_DMA0 | 0x24000 | 0x1f8 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 1 | DPU_CLK_CTRL_DMA0 |
| "sspp_9" | SSPP_DMA1 | 0x26000 | 0x1f8 | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_SDMA | &dpu_dma_sblk | 5 | DPU_CLK_CTRL_DMA1 |
| "sspp_10" | SSPP_DMA2 | 0x28000 | 0x1f8 | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_SDMA | &dpu_dma_sblk | 9 | DPU_CLK_CTRL_DMA2 |

`sc7280_lm` (dpu_lm_cfg):

| name | id | base | len | features | sblk | lm_pair | pingpong | dspp |
|---|---|---|---|---|---|---|---|---|
| "lm_0" | LM_0 | 0x44000 | 0x320 | MIXER_MSM8998_MASK | &sc7180_lm_sblk |  | PINGPONG_0 | DSPP_0 |
| "lm_2" | LM_2 | 0x46000 | 0x320 | MIXER_MSM8998_MASK | &sc7180_lm_sblk | LM_3 | PINGPONG_2 |  |
| "lm_3" | LM_3 | 0x47000 | 0x320 | MIXER_MSM8998_MASK | &sc7180_lm_sblk | LM_2 | PINGPONG_3 |  |

`sc7280_dspp` (dpu_dspp_cfg):

| name | id | base | len | sblk |
|---|---|---|---|---|
| "dspp_0" | DSPP_0 | 0x54000 | 0x1800 | &sdm845_dspp_sblk |

`sc7280_pp` (dpu_pingpong_cfg):

| name | id | base | len | sblk | merge_3d | intr_done |
|---|---|---|---|---|---|---|
| "pingpong_0" | PINGPONG_0 | 0x69000 | 0 | &sc7280_pp_sblk | 0 | IRQ(MDP_SSPP_TOP0_INTR, 8) |
| "pingpong_1" | PINGPONG_1 | 0x6a000 | 0 | &sc7280_pp_sblk | 0 | IRQ(MDP_SSPP_TOP0_INTR, 9) |
| "pingpong_2" | PINGPONG_2 | 0x6b000 | 0 | &sc7280_pp_sblk | MERGE_3D_1 | IRQ(MDP_SSPP_TOP0_INTR, 10) |
| "pingpong_3" | PINGPONG_3 | 0x6c000 | 0 | &sc7280_pp_sblk | MERGE_3D_1 | IRQ(MDP_SSPP_TOP0_INTR, 11) |

`sc7280_merge_3d` (dpu_merge_3d_cfg):

| name | id | base | len |
|---|---|---|---|
| "merge_3d_1" | MERGE_3D_1 | 0x4f000 | 0x8 |

`sc7280_dsc` (dpu_dsc_cfg):

| name | id | base | len | features | sblk |
|---|---|---|---|---|---|
| "dce_0_0" | DSC_0 | 0x80000 | 0x4 | DPU_DSC_NATIVE_42x_EN | &dsc_sblk_0 |

`sc7280_wb` (dpu_wb_cfg):

| name | id | base | len | features | xin_id | clk_ctrl | intr_wb_done | maxlinewidth | format_list | num_formats |
|---|---|---|---|---|---|---|---|---|---|---|
| "wb_2" | WB_2 | 0x65000 | 0x2c8 | WB_SDM845_MASK | 6 | DPU_CLK_CTRL_WB2 | IRQ(MDP_SSPP_TOP0_INTR, 4) | 4096 | wb2_formats_rgb_yuv | count(wb2_formats_rgb_yuv) |

`sc7280_intf` (dpu_intf_cfg):

| name | id | base | len | type | controller_id | prog_fetch_lines_worst_case | intr_underrun | intr_vsync | intr_tear_rd_ptr |
|---|---|---|---|---|---|---|---|---|---|
| "intf_0" | INTF_0 | 0x34000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 24) | IRQ(MDP_SSPP_TOP0_INTR, 25) |  |
| "intf_1" | INTF_1 | 0x35000 | 0x2c4 | INTF_DSI | MSM_DSI_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 26) | IRQ(MDP_SSPP_TOP0_INTR, 27) | IRQ(MDP_INTF1_TEAR_INTR, 2) |
| "intf_5" | INTF_5 | 0x39000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_1 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 22) | IRQ(MDP_SSPP_TOP0_INTR, 23) |  |

- `sc7280_perf_data` (dpu_perf_cfg): {max_bw_low=4700000, max_bw_high=8800000, min_core_ib=2500000, min_llcc_ib=0, min_dram_ib=1600000, min_prefill_lines=24, danger_lut_tbl={0xffff, 0xffff, 0x0}, safe_lut_tbl={0xff00, 0xff00, 0xffff}, qos_lut_tbl={{nentry=count(sc7180_qos_macrotile), entries=sc7180_qos_macrotile}, {nentry=count(sc7180_qos_macrotile), entries=sc7180_qos_macrotile}, {nentry=count(sc7180_qos_nrt), entries=sc7180_qos_nrt}}, cdp_cfg={{rd_enable=1, wr_enable=1}, {rd_enable=1, wr_enable=0}}, clk_inefficiency_factor=105, bw_inefficiency_factor=120}
- `sc7280_mdss_ver` (dpu_mdss_version): {core_major_ver=7, core_minor_ver=2}
- Top-level `dpu_sc7280_cfg`: {mdss_ver=&sc7280_mdss_ver, caps=&sc7280_dpu_caps, mdp=&sc7280_mdp, cdm=&dpu_cdm_5_x, ctl=sc7280_ctl, sspp=sc7280_sspp, dspp=sc7280_dspp, mixer=sc7280_lm, pingpong=sc7280_pp, merge_3d=sc7280_merge_3d, dsc=sc7280_dsc, wb=sc7280_wb, intf=sc7280_intf, vbif=&sdm845_vbif, perf=&sc7280_perf_data}

## DPU 8.0: SC8280XP (dpu_8_0_sc8280xp.h)

- `sc8280xp_dpu_caps` (dpu_caps): {max_mixer_width=DEFAULT_DPU_OUTPUT_LINE_WIDTH, max_mixer_blendstages=11, has_src_split=true, has_dim_layer=true, has_idle_pc=true, has_3d_merge=true, max_linewidth=5120, pixel_ram_size=DEFAULT_PIXEL_RAM_SIZE}
- `sc8280xp_mdp` (dpu_mdp_cfg): {name="top_0", base=0x0, len=0x494, clk_ctrls={VIG0@0x2ac:0, VIG1@0x2b4:0, VIG2@0x2bc:0, VIG3@0x2c4:0, DMA0@0x2ac:8, DMA1@0x2b4:8, DMA2@0x2bc:8, DMA3@0x2c4:8, REG_DMA@0x2bc:20}}
`sc8280xp_ctl` (dpu_ctl_cfg):

| name | id | base | len | intr_start |
|---|---|---|---|---|
| "ctl_0" | CTL_0 | 0x15000 | 0x204 | IRQ(MDP_SSPP_TOP0_INTR2, 9) |
| "ctl_1" | CTL_1 | 0x16000 | 0x204 | IRQ(MDP_SSPP_TOP0_INTR2, 10) |
| "ctl_2" | CTL_2 | 0x17000 | 0x204 | IRQ(MDP_SSPP_TOP0_INTR2, 11) |
| "ctl_3" | CTL_3 | 0x18000 | 0x204 | IRQ(MDP_SSPP_TOP0_INTR2, 12) |
| "ctl_4" | CTL_4 | 0x19000 | 0x204 | IRQ(MDP_SSPP_TOP0_INTR2, 13) |
| "ctl_5" | CTL_5 | 0x1a000 | 0x204 | IRQ(MDP_SSPP_TOP0_INTR2, 23) |

`sc8280xp_sspp` (dpu_sspp_cfg):

| name | id | base | len | type | features | sblk | xin_id | clk_ctrl |
|---|---|---|---|---|---|---|---|---|
| "sspp_0" | SSPP_VIG0 | 0x4000 | 0x2ac | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_0 | 0 | DPU_CLK_CTRL_VIG0 |
| "sspp_1" | SSPP_VIG1 | 0x6000 | 0x2ac | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_0 | 4 | DPU_CLK_CTRL_VIG1 |
| "sspp_2" | SSPP_VIG2 | 0x8000 | 0x2ac | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_0 | 8 | DPU_CLK_CTRL_VIG2 |
| "sspp_3" | SSPP_VIG3 | 0xa000 | 0x2ac | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_0 | 12 | DPU_CLK_CTRL_VIG3 |
| "sspp_8" | SSPP_DMA0 | 0x24000 | 0x2ac | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 1 | DPU_CLK_CTRL_DMA0 |
| "sspp_9" | SSPP_DMA1 | 0x26000 | 0x2ac | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 5 | DPU_CLK_CTRL_DMA1 |
| "sspp_10" | SSPP_DMA2 | 0x28000 | 0x2ac | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_SDMA | &dpu_dma_sblk | 9 | DPU_CLK_CTRL_DMA2 |
| "sspp_11" | SSPP_DMA3 | 0x2a000 | 0x2ac | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_SDMA | &dpu_dma_sblk | 13 | DPU_CLK_CTRL_DMA3 |

`sc8280xp_lm` (dpu_lm_cfg):

| name | id | base | len | features | sblk | lm_pair | pingpong | dspp |
|---|---|---|---|---|---|---|---|---|
| "lm_0" | LM_0 | 0x44000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_1 | PINGPONG_0 | DSPP_0 |
| "lm_1" | LM_1 | 0x45000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_0 | PINGPONG_1 | DSPP_1 |
| "lm_2" | LM_2 | 0x46000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_3 | PINGPONG_2 | DSPP_2 |
| "lm_3" | LM_3 | 0x47000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_2 | PINGPONG_3 | DSPP_3 |
| "lm_4" | LM_4 | 0x48000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_5 | PINGPONG_4 |  |
| "lm_5" | LM_5 | 0x49000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_4 | PINGPONG_5 |  |

`sc8280xp_dspp` (dpu_dspp_cfg):

| name | id | base | len | sblk |
|---|---|---|---|---|
| "dspp_0" | DSPP_0 | 0x54000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_1" | DSPP_1 | 0x56000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_2" | DSPP_2 | 0x58000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_3" | DSPP_3 | 0x5a000 | 0x1800 | &sdm845_dspp_sblk |

`sc8280xp_pp` (dpu_pingpong_cfg):

| name | id | base | len | sblk | merge_3d | intr_done |
|---|---|---|---|---|---|---|
| "pingpong_0" | PINGPONG_0 | 0x69000 | 0 | &sc7280_pp_sblk | MERGE_3D_0 | IRQ(MDP_SSPP_TOP0_INTR, 8) |
| "pingpong_1" | PINGPONG_1 | 0x6a000 | 0 | &sc7280_pp_sblk | MERGE_3D_0 | IRQ(MDP_SSPP_TOP0_INTR, 9) |
| "pingpong_2" | PINGPONG_2 | 0x6b000 | 0 | &sc7280_pp_sblk | MERGE_3D_1 | IRQ(MDP_SSPP_TOP0_INTR, 10) |
| "pingpong_3" | PINGPONG_3 | 0x6c000 | 0 | &sc7280_pp_sblk | MERGE_3D_1 | IRQ(MDP_SSPP_TOP0_INTR, 11) |
| "pingpong_4" | PINGPONG_4 | 0x6d000 | 0 | &sc7280_pp_sblk | MERGE_3D_2 | IRQ(MDP_SSPP_TOP0_INTR2, 30) |
| "pingpong_5" | PINGPONG_5 | 0x6e000 | 0 | &sc7280_pp_sblk | MERGE_3D_2 | IRQ(MDP_SSPP_TOP0_INTR2, 31) |

`sc8280xp_merge_3d` (dpu_merge_3d_cfg):

| name | id | base | len |
|---|---|---|---|
| "merge_3d_0" | MERGE_3D_0 | 0x4e000 | 0x8 |
| "merge_3d_1" | MERGE_3D_1 | 0x4f000 | 0x8 |
| "merge_3d_2" | MERGE_3D_2 | 0x50000 | 0x8 |

`sc8280xp_dsc` (dpu_dsc_cfg):

| name | id | base | len | features | sblk |
|---|---|---|---|---|---|
| "dce_0_0" | DSC_0 | 0x80000 | 0x4 |  | &dsc_sblk_0 |
| "dce_0_1" | DSC_1 | 0x80000 | 0x4 |  | &dsc_sblk_1 |
| "dce_1_0" | DSC_2 | 0x81000 | 0x4 | DPU_DSC_NATIVE_42x_EN | &dsc_sblk_0 |
| "dce_1_1" | DSC_3 | 0x81000 | 0x4 | DPU_DSC_NATIVE_42x_EN | &dsc_sblk_1 |
| "dce_2_0" | DSC_4 | 0x82000 | 0x4 |  | &dsc_sblk_0 |
| "dce_2_1" | DSC_5 | 0x82000 | 0x4 |  | &dsc_sblk_1 |

`sc8280xp_intf` (dpu_intf_cfg):

| name | id | base | len | type | controller_id | prog_fetch_lines_worst_case | intr_underrun | intr_vsync | intr_tear_rd_ptr |
|---|---|---|---|---|---|---|---|---|---|
| "intf_0" | INTF_0 | 0x34000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 24) | IRQ(MDP_SSPP_TOP0_INTR, 25) |  |
| "intf_1" | INTF_1 | 0x35000 | 0x300 | INTF_DSI | MSM_DSI_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 26) | IRQ(MDP_SSPP_TOP0_INTR, 27) | IRQ(MDP_INTF1_TEAR_INTR, 2) |
| "intf_2" | INTF_2 | 0x36000 | 0x300 | INTF_DSI | MSM_DSI_CONTROLLER_1 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 28) | IRQ(MDP_SSPP_TOP0_INTR, 29) | IRQ(MDP_INTF2_TEAR_INTR, 2) |
| "intf_3" | INTF_3 | 0x37000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 30) | IRQ(MDP_SSPP_TOP0_INTR, 31) |  |
| "intf_4" | INTF_4 | 0x38000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_1 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 20) | IRQ(MDP_SSPP_TOP0_INTR, 21) |  |
| "intf_5" | INTF_5 | 0x39000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_3 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 22) | IRQ(MDP_SSPP_TOP0_INTR, 23) |  |
| "intf_6" | INTF_6 | 0x3a000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_2 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 16) | IRQ(MDP_SSPP_TOP0_INTR, 17) |  |
| "intf_7" | INTF_7 | 0x3b000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_2 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 18) | IRQ(MDP_SSPP_TOP0_INTR, 19) |  |
| "intf_8" | INTF_8 | 0x3c000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_1 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 12) | IRQ(MDP_SSPP_TOP0_INTR, 13) |  |

- `sc8280xp_perf_data` (dpu_perf_cfg): {max_bw_low=13600000, max_bw_high=18200000, min_core_ib=2500000, min_llcc_ib=0, min_dram_ib=800000, danger_lut_tbl={0xf, 0xffff, 0x0}, safe_lut_tbl={0xfe00, 0xfe00, 0xffff}, qos_lut_tbl={{nentry=count(sc8180x_qos_linear), entries=sc8180x_qos_linear}, {nentry=count(sc8180x_qos_macrotile), entries=sc8180x_qos_macrotile}, {nentry=count(sc7180_qos_nrt), entries=sc7180_qos_nrt}}, cdp_cfg={{rd_enable=1, wr_enable=1}, {rd_enable=1, wr_enable=0}}, clk_inefficiency_factor=105, bw_inefficiency_factor=120}
- `sc8280xp_mdss_ver` (dpu_mdss_version): {core_major_ver=8, core_minor_ver=0}
- Top-level `dpu_sc8280xp_cfg`: {mdss_ver=&sc8280xp_mdss_ver, caps=&sc8280xp_dpu_caps, mdp=&sc8280xp_mdp, cdm=&dpu_cdm_5_x, ctl=sc8280xp_ctl, sspp=sc8280xp_sspp, mixer=sc8280xp_lm, dspp=sc8280xp_dspp, pingpong=sc8280xp_pp, dsc=sc8280xp_dsc, merge_3d=sc8280xp_merge_3d, intf=sc8280xp_intf, vbif=&sdm845_vbif, perf=&sc8280xp_perf_data}

## DPU 8.1: SM8450 (dpu_8_1_sm8450.h)

- `sm8450_dpu_caps` (dpu_caps): {max_mixer_width=DEFAULT_DPU_OUTPUT_LINE_WIDTH, max_mixer_blendstages=0xb, has_src_split=true, has_dim_layer=true, has_idle_pc=true, has_3d_merge=true, max_linewidth=5120, pixel_ram_size=DEFAULT_PIXEL_RAM_SIZE}
- `sm8450_mdp` (dpu_mdp_cfg): {name="top_0", base=0x0, len=0x494, clk_ctrls={VIG0@0x2ac:0, VIG1@0x2b4:0, VIG2@0x2bc:0, VIG3@0x2c4:0, DMA0@0x2ac:8, DMA1@0x2b4:8, DMA2@0x2bc:8, DMA3@0x2c4:8, WB2@0x2bc:16, REG_DMA@0x2bc:20}}
`sm8450_ctl` (dpu_ctl_cfg):

| name | id | base | len | intr_start |
|---|---|---|---|---|
| "ctl_0" | CTL_0 | 0x15000 | 0x204 | IRQ(MDP_SSPP_TOP0_INTR2, 9) |
| "ctl_1" | CTL_1 | 0x16000 | 0x204 | IRQ(MDP_SSPP_TOP0_INTR2, 10) |
| "ctl_2" | CTL_2 | 0x17000 | 0x204 | IRQ(MDP_SSPP_TOP0_INTR2, 11) |
| "ctl_3" | CTL_3 | 0x18000 | 0x204 | IRQ(MDP_SSPP_TOP0_INTR2, 12) |
| "ctl_4" | CTL_4 | 0x19000 | 0x204 | IRQ(MDP_SSPP_TOP0_INTR2, 13) |
| "ctl_5" | CTL_5 | 0x1a000 | 0x204 | IRQ(MDP_SSPP_TOP0_INTR2, 23) |

`sm8450_sspp` (dpu_sspp_cfg):

| name | id | base | len | type | features | sblk | xin_id | clk_ctrl |
|---|---|---|---|---|---|---|---|---|
| "sspp_0" | SSPP_VIG0 | 0x4000 | 0x32c | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_1 | 0 | DPU_CLK_CTRL_VIG0 |
| "sspp_1" | SSPP_VIG1 | 0x6000 | 0x32c | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_1 | 4 | DPU_CLK_CTRL_VIG1 |
| "sspp_2" | SSPP_VIG2 | 0x8000 | 0x32c | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_1 | 8 | DPU_CLK_CTRL_VIG2 |
| "sspp_3" | SSPP_VIG3 | 0xa000 | 0x32c | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_1 | 12 | DPU_CLK_CTRL_VIG3 |
| "sspp_8" | SSPP_DMA0 | 0x24000 | 0x32c | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 1 | DPU_CLK_CTRL_DMA0 |
| "sspp_9" | SSPP_DMA1 | 0x26000 | 0x32c | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 5 | DPU_CLK_CTRL_DMA1 |
| "sspp_10" | SSPP_DMA2 | 0x28000 | 0x32c | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_SDMA | &dpu_dma_sblk | 9 | DPU_CLK_CTRL_DMA2 |
| "sspp_11" | SSPP_DMA3 | 0x2a000 | 0x32c | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_SDMA | &dpu_dma_sblk | 13 | DPU_CLK_CTRL_DMA3 |

`sm8450_lm` (dpu_lm_cfg):

| name | id | base | len | features | sblk | lm_pair | pingpong | dspp |
|---|---|---|---|---|---|---|---|---|
| "lm_0" | LM_0 | 0x44000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_1 | PINGPONG_0 | DSPP_0 |
| "lm_1" | LM_1 | 0x45000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_0 | PINGPONG_1 | DSPP_1 |
| "lm_2" | LM_2 | 0x46000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_3 | PINGPONG_2 | DSPP_2 |
| "lm_3" | LM_3 | 0x47000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_2 | PINGPONG_3 | DSPP_3 |
| "lm_4" | LM_4 | 0x48000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_5 | PINGPONG_4 |  |
| "lm_5" | LM_5 | 0x49000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_4 | PINGPONG_5 |  |

`sm8450_dspp` (dpu_dspp_cfg):

| name | id | base | len | sblk |
|---|---|---|---|---|
| "dspp_0" | DSPP_0 | 0x54000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_1" | DSPP_1 | 0x56000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_2" | DSPP_2 | 0x58000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_3" | DSPP_3 | 0x5a000 | 0x1800 | &sdm845_dspp_sblk |

`sm8450_pp` (dpu_pingpong_cfg):

| name | id | base | len | sblk | merge_3d | intr_done |
|---|---|---|---|---|---|---|
| "pingpong_0" | PINGPONG_0 | 0x69000 | 0 | &sc7280_pp_sblk | MERGE_3D_0 | IRQ(MDP_SSPP_TOP0_INTR, 8) |
| "pingpong_1" | PINGPONG_1 | 0x6a000 | 0 | &sc7280_pp_sblk | MERGE_3D_0 | IRQ(MDP_SSPP_TOP0_INTR, 9) |
| "pingpong_2" | PINGPONG_2 | 0x6b000 | 0 | &sc7280_pp_sblk | MERGE_3D_1 | IRQ(MDP_SSPP_TOP0_INTR, 10) |
| "pingpong_3" | PINGPONG_3 | 0x6c000 | 0 | &sc7280_pp_sblk | MERGE_3D_1 | IRQ(MDP_SSPP_TOP0_INTR, 11) |
| "pingpong_4" | PINGPONG_4 | 0x6d000 | 0 | &sc7280_pp_sblk | MERGE_3D_2 | IRQ(MDP_SSPP_TOP0_INTR2, 30) |
| "pingpong_5" | PINGPONG_5 | 0x6e000 | 0 | &sc7280_pp_sblk | MERGE_3D_2 | IRQ(MDP_SSPP_TOP0_INTR2, 31) |
| "pingpong_cwb_0" | PINGPONG_CWB_0 | 0x65800 | 0 | &sc7280_pp_sblk | MERGE_3D_3 |  |
| "pingpong_cwb_1" | PINGPONG_CWB_1 | 0x65c00 | 0 | &sc7280_pp_sblk | MERGE_3D_3 |  |

`sm8450_merge_3d` (dpu_merge_3d_cfg):

| name | id | base | len |
|---|---|---|---|
| "merge_3d_0" | MERGE_3D_0 | 0x4e000 | 0x8 |
| "merge_3d_1" | MERGE_3D_1 | 0x4f000 | 0x8 |
| "merge_3d_2" | MERGE_3D_2 | 0x50000 | 0x8 |
| "merge_3d_3" | MERGE_3D_3 | 0x65f00 | 0x8 |

`sm8450_dsc` (dpu_dsc_cfg):

| name | id | base | len | features | sblk |
|---|---|---|---|---|---|
| "dce_0_0" | DSC_0 | 0x80000 | 0x4 |  | &dsc_sblk_0 |
| "dce_0_1" | DSC_1 | 0x80000 | 0x4 |  | &dsc_sblk_1 |
| "dce_1_0" | DSC_2 | 0x81000 | 0x4 | DPU_DSC_NATIVE_42x_EN | &dsc_sblk_0 |
| "dce_1_1" | DSC_3 | 0x81000 | 0x4 | DPU_DSC_NATIVE_42x_EN | &dsc_sblk_1 |

`sm8450_wb` (dpu_wb_cfg):

| name | id | base | len | features | xin_id | clk_ctrl | intr_wb_done | maxlinewidth | format_list | num_formats |
|---|---|---|---|---|---|---|---|---|---|---|
| "wb_2" | WB_2 | 0x65000 | 0x2c8 | WB_SDM845_MASK | 6 | DPU_CLK_CTRL_WB2 | IRQ(MDP_SSPP_TOP0_INTR, 4) | 4096 | wb2_formats_rgb_yuv | count(wb2_formats_rgb_yuv) |

`sm8450_intf` (dpu_intf_cfg):

| name | id | base | len | type | controller_id | prog_fetch_lines_worst_case | intr_underrun | intr_vsync | intr_tear_rd_ptr |
|---|---|---|---|---|---|---|---|---|---|
| "intf_0" | INTF_0 | 0x34000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 24) | IRQ(MDP_SSPP_TOP0_INTR, 25) |  |
| "intf_1" | INTF_1 | 0x35000 | 0x300 | INTF_DSI | MSM_DSI_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 26) | IRQ(MDP_SSPP_TOP0_INTR, 27) | IRQ(MDP_INTF1_TEAR_INTR, 2) |
| "intf_2" | INTF_2 | 0x36000 | 0x300 | INTF_DSI | MSM_DSI_CONTROLLER_1 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 28) | IRQ(MDP_SSPP_TOP0_INTR, 29) | IRQ(MDP_INTF2_TEAR_INTR, 2) |
| "intf_3" | INTF_3 | 0x37000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 30) | IRQ(MDP_SSPP_TOP0_INTR, 31) |  |

- `sm8450_perf_data` (dpu_perf_cfg): {max_bw_low=13600000, max_bw_high=18200000, min_core_ib=2500000, min_llcc_ib=0, min_dram_ib=800000, min_prefill_lines=35, danger_lut_tbl={0x3ffff, 0x3ffff, 0x0}, safe_lut_tbl={0xfe00, 0xfe00, 0xffff}, qos_lut_tbl={{nentry=count(sc7180_qos_linear), entries=sc7180_qos_linear}, {nentry=count(sc7180_qos_macrotile), entries=sc7180_qos_macrotile}, {nentry=count(sc7180_qos_nrt), entries=sc7180_qos_nrt}}, cdp_cfg={{rd_enable=1, wr_enable=1}, {rd_enable=1, wr_enable=0}}, clk_inefficiency_factor=105, bw_inefficiency_factor=120}
- `sm8450_mdss_ver` (dpu_mdss_version): {core_major_ver=8, core_minor_ver=1}
- Top-level `dpu_sm8450_cfg`: {mdss_ver=&sm8450_mdss_ver, caps=&sm8450_dpu_caps, mdp=&sm8450_mdp, cdm=&dpu_cdm_5_x, ctl=sm8450_ctl, sspp=sm8450_sspp, mixer=sm8450_lm, dspp=sm8450_dspp, pingpong=sm8450_pp, dsc=sm8450_dsc, merge_3d=sm8450_merge_3d, wb=sm8450_wb, intf=sm8450_intf, vbif=&sdm845_vbif, perf=&sm8450_perf_data}

## DPU 8.4: SA8775P (dpu_8_4_sa8775p.h)

- `sa8775p_dpu_caps` (dpu_caps): {max_mixer_width=DEFAULT_DPU_OUTPUT_LINE_WIDTH, max_mixer_blendstages=0xb, has_src_split=true, has_dim_layer=true, has_idle_pc=true, has_3d_merge=true, max_linewidth=5120, pixel_ram_size=DEFAULT_PIXEL_RAM_SIZE}
- `sa8775p_mdp` (dpu_mdp_cfg): {name="top_0", base=0x0, len=0x494, clk_ctrls={VIG0@0x2ac:0, VIG1@0x2b4:0, VIG2@0x2bc:0, VIG3@0x2c4:0, DMA0@0x2ac:8, DMA1@0x2b4:8, DMA2@0x2bc:8, DMA3@0x2c4:8, WB2@0x2bc:16, REG_DMA@0x2bc:20}}
`sa8775p_ctl` (dpu_ctl_cfg):

| name | id | base | len | intr_start |
|---|---|---|---|---|
| "ctl_0" | CTL_0 | 0x15000 | 0x204 | IRQ(MDP_SSPP_TOP0_INTR2, 9) |
| "ctl_1" | CTL_1 | 0x16000 | 0x204 | IRQ(MDP_SSPP_TOP0_INTR2, 10) |
| "ctl_2" | CTL_2 | 0x17000 | 0x204 | IRQ(MDP_SSPP_TOP0_INTR2, 11) |
| "ctl_3" | CTL_3 | 0x18000 | 0x204 | IRQ(MDP_SSPP_TOP0_INTR2, 12) |
| "ctl_4" | CTL_4 | 0x19000 | 0x204 | IRQ(MDP_SSPP_TOP0_INTR2, 13) |
| "ctl_5" | CTL_5 | 0x1a000 | 0x204 | IRQ(MDP_SSPP_TOP0_INTR2, 23) |

`sa8775p_sspp` (dpu_sspp_cfg):

| name | id | base | len | type | features | sblk | xin_id | clk_ctrl |
|---|---|---|---|---|---|---|---|---|
| "sspp_0" | SSPP_VIG0 | 0x4000 | 0x32c | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_1 | 0 | DPU_CLK_CTRL_VIG0 |
| "sspp_1" | SSPP_VIG1 | 0x6000 | 0x32c | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_1 | 4 | DPU_CLK_CTRL_VIG1 |
| "sspp_2" | SSPP_VIG2 | 0x8000 | 0x32c | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_1 | 8 | DPU_CLK_CTRL_VIG2 |
| "sspp_3" | SSPP_VIG3 | 0xa000 | 0x32c | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_1 | 12 | DPU_CLK_CTRL_VIG3 |
| "sspp_8" | SSPP_DMA0 | 0x24000 | 0x32c | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 1 | DPU_CLK_CTRL_DMA0 |
| "sspp_9" | SSPP_DMA1 | 0x26000 | 0x32c | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 5 | DPU_CLK_CTRL_DMA1 |
| "sspp_10" | SSPP_DMA2 | 0x28000 | 0x32c | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_SDMA | &dpu_dma_sblk | 9 | DPU_CLK_CTRL_DMA2 |
| "sspp_11" | SSPP_DMA3 | 0x2a000 | 0x32c | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_SDMA | &dpu_dma_sblk | 13 | DPU_CLK_CTRL_DMA3 |

`sa8775p_lm` (dpu_lm_cfg):

| name | id | base | len | features | sblk | lm_pair | pingpong | dspp |
|---|---|---|---|---|---|---|---|---|
| "lm_0" | LM_0 | 0x44000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_1 | PINGPONG_0 | DSPP_0 |
| "lm_1" | LM_1 | 0x45000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_0 | PINGPONG_1 | DSPP_1 |
| "lm_2" | LM_2 | 0x46000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_3 | PINGPONG_2 | DSPP_2 |
| "lm_3" | LM_3 | 0x47000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_2 | PINGPONG_3 | DSPP_3 |
| "lm_4" | LM_4 | 0x48000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_5 | PINGPONG_4 |  |
| "lm_5" | LM_5 | 0x49000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_4 | PINGPONG_5 |  |

`sa8775p_dspp` (dpu_dspp_cfg):

| name | id | base | len | sblk |
|---|---|---|---|---|
| "dspp_0" | DSPP_0 | 0x54000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_1" | DSPP_1 | 0x56000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_2" | DSPP_2 | 0x58000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_3" | DSPP_3 | 0x5a000 | 0x1800 | &sdm845_dspp_sblk |

`sa8775p_pp` (dpu_pingpong_cfg):

| name | id | base | len | sblk | merge_3d | intr_done |
|---|---|---|---|---|---|---|
| "pingpong_0" | PINGPONG_0 | 0x69000 | 0 | &sc7280_pp_sblk | MERGE_3D_0 | IRQ(MDP_SSPP_TOP0_INTR, 8) |
| "pingpong_1" | PINGPONG_1 | 0x6a000 | 0 | &sc7280_pp_sblk | MERGE_3D_0 | IRQ(MDP_SSPP_TOP0_INTR, 9) |
| "pingpong_2" | PINGPONG_2 | 0x6b000 | 0 | &sc7280_pp_sblk | MERGE_3D_1 | IRQ(MDP_SSPP_TOP0_INTR, 10) |
| "pingpong_3" | PINGPONG_3 | 0x6c000 | 0 | &sc7280_pp_sblk | MERGE_3D_1 | IRQ(MDP_SSPP_TOP0_INTR, 11) |
| "pingpong_4" | PINGPONG_4 | 0x6d000 | 0 | &sc7280_pp_sblk | MERGE_3D_2 | IRQ(MDP_SSPP_TOP0_INTR2, 30) |
| "pingpong_5" | PINGPONG_5 | 0x6e000 | 0 | &sc7280_pp_sblk | MERGE_3D_2 | IRQ(MDP_SSPP_TOP0_INTR2, 31) |
| "pingpong_6" | PINGPONG_CWB_0 | 0x65800 | 0 | &sc7280_pp_sblk | MERGE_3D_3 |  |
| "pingpong_7" | PINGPONG_CWB_1 | 0x65c00 | 0 | &sc7280_pp_sblk | MERGE_3D_3 |  |

`sa8775p_merge_3d` (dpu_merge_3d_cfg):

| name | id | base | len |
|---|---|---|---|
| "merge_3d_0" | MERGE_3D_0 | 0x4e000 | 0x8 |
| "merge_3d_1" | MERGE_3D_1 | 0x4f000 | 0x8 |
| "merge_3d_2" | MERGE_3D_2 | 0x50000 | 0x8 |
| "merge_3d_3" | MERGE_3D_3 | 0x65f00 | 0x8 |

`sa8775p_dsc` (dpu_dsc_cfg):

| name | id | base | len | features | sblk |
|---|---|---|---|---|---|
| "dce_0_0" | DSC_0 | 0x80000 | 0x4 |  | &dsc_sblk_0 |
| "dce_0_1" | DSC_1 | 0x80000 | 0x4 |  | &dsc_sblk_1 |
| "dce_1_0" | DSC_2 | 0x81000 | 0x4 | DPU_DSC_NATIVE_42x_EN | &dsc_sblk_0 |
| "dce_1_1" | DSC_3 | 0x81000 | 0x4 | DPU_DSC_NATIVE_42x_EN | &dsc_sblk_1 |
| "dce_2_0" | DSC_4 | 0x82000 | 0x4 |  | &dsc_sblk_0 |
| "dce_2_1" | DSC_5 | 0x82000 | 0x4 |  | &dsc_sblk_1 |

`sa8775p_wb` (dpu_wb_cfg):

| name | id | base | len | features | xin_id | clk_ctrl | intr_wb_done | maxlinewidth | format_list | num_formats |
|---|---|---|---|---|---|---|---|---|---|---|
| "wb_2" | WB_2 | 0x65000 | 0x2c8 | WB_SDM845_MASK | 6 | DPU_CLK_CTRL_WB2 | IRQ(MDP_SSPP_TOP0_INTR, 4) | 4096 | wb2_formats_rgb_yuv | count(wb2_formats_rgb_yuv) |

`sa8775p_intf` (dpu_intf_cfg):

| name | id | base | len | type | controller_id | prog_fetch_lines_worst_case | intr_underrun | intr_vsync | intr_tear_rd_ptr |
|---|---|---|---|---|---|---|---|---|---|
| "intf_0" | INTF_0 | 0x34000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 24) | IRQ(MDP_SSPP_TOP0_INTR, 25) |  |
| "intf_1" | INTF_1 | 0x35000 | 0x300 | INTF_DSI | MSM_DSI_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 26) | IRQ(MDP_SSPP_TOP0_INTR, 27) | IRQ(MDP_INTF1_TEAR_INTR, 2) |
| "intf_2" | INTF_2 | 0x36000 | 0x300 | INTF_DSI | MSM_DSI_CONTROLLER_1 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 28) | IRQ(MDP_SSPP_TOP0_INTR, 29) | IRQ(MDP_INTF2_TEAR_INTR, 2) |
| "intf_3" | INTF_3 | 0x37000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 30) | IRQ(MDP_SSPP_TOP0_INTR, 31) |  |
| "intf_4" | INTF_4 | 0x38000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_1 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 20) | IRQ(MDP_SSPP_TOP0_INTR, 21) |  |
| "intf_6" | INTF_6 | 0x3A000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 16) | IRQ(MDP_SSPP_TOP0_INTR, 17) |  |
| "intf_7" | INTF_7 | 0x3b000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 18) | IRQ(MDP_SSPP_TOP0_INTR, 19) |  |
| "intf_8" | INTF_8 | 0x3c000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_1 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 12) | IRQ(MDP_SSPP_TOP0_INTR, 13) |  |

- `sa8775p_perf_data` (dpu_perf_cfg): {max_bw_low=13600000, max_bw_high=18200000, min_core_ib=2500000, min_llcc_ib=0, min_dram_ib=800000, min_prefill_lines=35, danger_lut_tbl={0x3ffff, 0x3ffff, 0x0}, safe_lut_tbl={0xfff0, 0xfff0, 0x1}, qos_lut_tbl={{nentry=count(sm6350_qos_linear_macrotile), entries=sm6350_qos_linear_macrotile}, {nentry=count(sm6350_qos_linear_macrotile), entries=sm6350_qos_linear_macrotile}, {nentry=count(sc7180_qos_nrt), entries=sc7180_qos_nrt}}, cdp_cfg={{rd_enable=1, wr_enable=1}, {rd_enable=1, wr_enable=0}}, clk_inefficiency_factor=105, bw_inefficiency_factor=120}
- `sa8775p_mdss_ver` (dpu_mdss_version): {core_major_ver=8, core_minor_ver=4}
- Top-level `dpu_sa8775p_cfg`: {mdss_ver=&sa8775p_mdss_ver, caps=&sa8775p_dpu_caps, mdp=&sa8775p_mdp, cdm=&dpu_cdm_5_x, ctl=sa8775p_ctl, sspp=sa8775p_sspp, mixer=sa8775p_lm, dspp=sa8775p_dspp, pingpong=sa8775p_pp, dsc=sa8775p_dsc, merge_3d=sa8775p_merge_3d, wb=sa8775p_wb, intf=sa8775p_intf, vbif=&sdm845_vbif, perf=&sa8775p_perf_data}

## DPU 9.0: SM8550 (dpu_9_0_sm8550.h)

- `sm8550_dpu_caps` (dpu_caps): {max_mixer_width=DEFAULT_DPU_OUTPUT_LINE_WIDTH, max_mixer_blendstages=0xb, has_src_split=true, has_dim_layer=true, has_idle_pc=true, has_3d_merge=true, max_linewidth=5120, pixel_ram_size=DEFAULT_PIXEL_RAM_SIZE}
- `sm8550_mdp` (dpu_mdp_cfg): {name="top_0", base=0, len=0x494, clk_ctrls={REG_DMA@0x2bc:20}}
`sm8550_ctl` (dpu_ctl_cfg):

| name | id | base | len | intr_start |
|---|---|---|---|---|
| "ctl_0" | CTL_0 | 0x15000 | 0x290 | IRQ(MDP_SSPP_TOP0_INTR2, 9) |
| "ctl_1" | CTL_1 | 0x16000 | 0x290 | IRQ(MDP_SSPP_TOP0_INTR2, 10) |
| "ctl_2" | CTL_2 | 0x17000 | 0x290 | IRQ(MDP_SSPP_TOP0_INTR2, 11) |
| "ctl_3" | CTL_3 | 0x18000 | 0x290 | IRQ(MDP_SSPP_TOP0_INTR2, 12) |
| "ctl_4" | CTL_4 | 0x19000 | 0x290 | IRQ(MDP_SSPP_TOP0_INTR2, 13) |
| "ctl_5" | CTL_5 | 0x1a000 | 0x290 | IRQ(MDP_SSPP_TOP0_INTR2, 23) |

`sm8550_sspp` (dpu_sspp_cfg):

| name | id | base | len | type | features | sblk | xin_id |
|---|---|---|---|---|---|---|---|
| "sspp_0" | SSPP_VIG0 | 0x4000 | 0x344 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_2 | 0 |
| "sspp_1" | SSPP_VIG1 | 0x6000 | 0x344 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_2 | 4 |
| "sspp_2" | SSPP_VIG2 | 0x8000 | 0x344 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_2 | 8 |
| "sspp_3" | SSPP_VIG3 | 0xa000 | 0x344 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_2 | 12 |
| "sspp_8" | SSPP_DMA0 | 0x24000 | 0x344 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 1 |
| "sspp_9" | SSPP_DMA1 | 0x26000 | 0x344 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 5 |
| "sspp_10" | SSPP_DMA2 | 0x28000 | 0x344 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 9 |
| "sspp_11" | SSPP_DMA3 | 0x2a000 | 0x344 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 13 |
| "sspp_12" | SSPP_DMA4 | 0x2c000 | 0x344 | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_SDMA | &dpu_dma_sblk | 14 |
| "sspp_13" | SSPP_DMA5 | 0x2e000 | 0x344 | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_SDMA | &dpu_dma_sblk | 15 |

`sm8550_lm` (dpu_lm_cfg):

| name | id | base | len | features | sblk | lm_pair | pingpong | dspp |
|---|---|---|---|---|---|---|---|---|
| "lm_0" | LM_0 | 0x44000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_1 | PINGPONG_0 | DSPP_0 |
| "lm_1" | LM_1 | 0x45000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_0 | PINGPONG_1 | DSPP_1 |
| "lm_2" | LM_2 | 0x46000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_3 | PINGPONG_2 | DSPP_2 |
| "lm_3" | LM_3 | 0x47000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_2 | PINGPONG_3 | DSPP_3 |
| "lm_4" | LM_4 | 0x48000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_5 | PINGPONG_4 |  |
| "lm_5" | LM_5 | 0x49000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_4 | PINGPONG_5 |  |

`sm8550_dspp` (dpu_dspp_cfg):

| name | id | base | len | sblk |
|---|---|---|---|---|
| "dspp_0" | DSPP_0 | 0x54000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_1" | DSPP_1 | 0x56000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_2" | DSPP_2 | 0x58000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_3" | DSPP_3 | 0x5a000 | 0x1800 | &sdm845_dspp_sblk |

`sm8550_pp` (dpu_pingpong_cfg):

| name | id | base | len | sblk | merge_3d | intr_done |
|---|---|---|---|---|---|---|
| "pingpong_0" | PINGPONG_0 | 0x69000 | 0 | &sc7280_pp_sblk | MERGE_3D_0 | IRQ(MDP_SSPP_TOP0_INTR, 8) |
| "pingpong_1" | PINGPONG_1 | 0x6a000 | 0 | &sc7280_pp_sblk | MERGE_3D_0 | IRQ(MDP_SSPP_TOP0_INTR, 9) |
| "pingpong_2" | PINGPONG_2 | 0x6b000 | 0 | &sc7280_pp_sblk | MERGE_3D_1 | IRQ(MDP_SSPP_TOP0_INTR, 10) |
| "pingpong_3" | PINGPONG_3 | 0x6c000 | 0 | &sc7280_pp_sblk | MERGE_3D_1 | IRQ(MDP_SSPP_TOP0_INTR, 11) |
| "pingpong_4" | PINGPONG_4 | 0x6d000 | 0 | &sc7280_pp_sblk | MERGE_3D_2 | IRQ(MDP_SSPP_TOP0_INTR2, 30) |
| "pingpong_5" | PINGPONG_5 | 0x6e000 | 0 | &sc7280_pp_sblk | MERGE_3D_2 | IRQ(MDP_SSPP_TOP0_INTR2, 31) |
| "pingpong_cwb_0" | PINGPONG_CWB_0 | 0x66000 | 0 | &sc7280_pp_sblk | MERGE_3D_3 |  |
| "pingpong_cwb_1" | PINGPONG_CWB_1 | 0x66400 | 0 | &sc7280_pp_sblk | MERGE_3D_3 |  |

`sm8550_merge_3d` (dpu_merge_3d_cfg):

| name | id | base | len |
|---|---|---|---|
| "merge_3d_0" | MERGE_3D_0 | 0x4e000 | 0x8 |
| "merge_3d_1" | MERGE_3D_1 | 0x4f000 | 0x8 |
| "merge_3d_2" | MERGE_3D_2 | 0x50000 | 0x8 |
| "merge_3d_3" | MERGE_3D_3 | 0x66700 | 0x8 |

`sm8550_dsc` (dpu_dsc_cfg):

| name | id | base | len | features | sblk |
|---|---|---|---|---|---|
| "dce_0_0" | DSC_0 | 0x80000 | 0x4 |  | &dsc_sblk_0 |
| "dce_0_1" | DSC_1 | 0x80000 | 0x4 |  | &dsc_sblk_1 |
| "dce_1_0" | DSC_2 | 0x81000 | 0x4 | DPU_DSC_NATIVE_42x_EN | &dsc_sblk_0 |
| "dce_1_1" | DSC_3 | 0x81000 | 0x4 | DPU_DSC_NATIVE_42x_EN | &dsc_sblk_1 |

`sm8550_wb` (dpu_wb_cfg):

| name | id | base | len | features | xin_id | intr_wb_done | maxlinewidth | format_list | num_formats |
|---|---|---|---|---|---|---|---|---|---|
| "wb_2" | WB_2 | 0x65000 | 0x2c8 | WB_SDM845_MASK | 6 | IRQ(MDP_SSPP_TOP0_INTR, 4) | 4096 | wb2_formats_rgb_yuv | count(wb2_formats_rgb_yuv) |

`sm8550_intf` (dpu_intf_cfg):

| name | id | base | len | type | controller_id | prog_fetch_lines_worst_case | intr_underrun | intr_vsync | intr_tear_rd_ptr |
|---|---|---|---|---|---|---|---|---|---|
| "intf_0" | INTF_0 | 0x34000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 24) | IRQ(MDP_SSPP_TOP0_INTR, 25) |  |
| "intf_1" | INTF_1 | 0x35000 | 0x300 | INTF_DSI | MSM_DSI_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 26) | IRQ(MDP_SSPP_TOP0_INTR, 27) | IRQ(MDP_INTF1_TEAR_INTR, 2) |
| "intf_2" | INTF_2 | 0x36000 | 0x300 | INTF_DSI | MSM_DSI_CONTROLLER_1 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 28) | IRQ(MDP_SSPP_TOP0_INTR, 29) | IRQ(MDP_INTF2_TEAR_INTR, 2) |
| "intf_3" | INTF_3 | 0x37000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 30) | IRQ(MDP_SSPP_TOP0_INTR, 31) |  |

- `sm8550_perf_data` (dpu_perf_cfg): {max_bw_low=13600000, max_bw_high=18200000, min_core_ib=2500000, min_llcc_ib=0, min_dram_ib=800000, min_prefill_lines=35, danger_lut_tbl={0x3ffff, 0x3ffff, 0x0}, safe_lut_tbl={0xfe00, 0xfe00, 0xffff}, qos_lut_tbl={{nentry=count(sc7180_qos_linear), entries=sc7180_qos_linear}, {nentry=count(sc7180_qos_macrotile), entries=sc7180_qos_macrotile}, {nentry=count(sc7180_qos_nrt), entries=sc7180_qos_nrt}}, cdp_cfg={{rd_enable=1, wr_enable=1}, {rd_enable=1, wr_enable=0}}, clk_inefficiency_factor=105, bw_inefficiency_factor=120}
- `sm8550_mdss_ver` (dpu_mdss_version): {core_major_ver=9, core_minor_ver=0}
- Top-level `dpu_sm8550_cfg`: {mdss_ver=&sm8550_mdss_ver, caps=&sm8550_dpu_caps, mdp=&sm8550_mdp, cdm=&dpu_cdm_5_x, ctl=sm8550_ctl, sspp=sm8550_sspp, mixer=sm8550_lm, dspp=sm8550_dspp, pingpong=sm8550_pp, dsc=sm8550_dsc, merge_3d=sm8550_merge_3d, wb=sm8550_wb, intf=sm8550_intf, vbif=&sm8550_vbif, perf=&sm8550_perf_data}

## DPU 9.1: SAR2130P (dpu_9_1_sar2130p.h)

- `sar2130p_dpu_caps` (dpu_caps): {max_mixer_width=DEFAULT_DPU_OUTPUT_LINE_WIDTH, max_mixer_blendstages=0xb, has_src_split=true, has_dim_layer=true, has_idle_pc=true, has_3d_merge=true, max_linewidth=5120, pixel_ram_size=DEFAULT_PIXEL_RAM_SIZE}
- `sar2130p_mdp` (dpu_mdp_cfg): {name="top_0", base=0, len=0x494, clk_ctrls={REG_DMA@0x2bc:20}}
`sar2130p_ctl` (dpu_ctl_cfg):

| name | id | base | len | intr_start |
|---|---|---|---|---|
| "ctl_0" | CTL_0 | 0x15000 | 0x290 | IRQ(MDP_SSPP_TOP0_INTR2, 9) |
| "ctl_1" | CTL_1 | 0x16000 | 0x290 | IRQ(MDP_SSPP_TOP0_INTR2, 10) |
| "ctl_2" | CTL_2 | 0x17000 | 0x290 | IRQ(MDP_SSPP_TOP0_INTR2, 11) |
| "ctl_3" | CTL_3 | 0x18000 | 0x290 | IRQ(MDP_SSPP_TOP0_INTR2, 12) |
| "ctl_4" | CTL_4 | 0x19000 | 0x290 | IRQ(MDP_SSPP_TOP0_INTR2, 13) |
| "ctl_5" | CTL_5 | 0x1a000 | 0x290 | IRQ(MDP_SSPP_TOP0_INTR2, 23) |

`sar2130p_sspp` (dpu_sspp_cfg):

| name | id | base | len | type | features | sblk | xin_id |
|---|---|---|---|---|---|---|---|
| "sspp_0" | SSPP_VIG0 | 0x4000 | 0x344 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_2 | 0 |
| "sspp_1" | SSPP_VIG1 | 0x6000 | 0x344 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_2 | 4 |
| "sspp_2" | SSPP_VIG2 | 0x8000 | 0x344 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_2 | 8 |
| "sspp_3" | SSPP_VIG3 | 0xa000 | 0x344 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_2 | 12 |
| "sspp_8" | SSPP_DMA0 | 0x24000 | 0x344 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 1 |
| "sspp_9" | SSPP_DMA1 | 0x26000 | 0x344 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 5 |
| "sspp_10" | SSPP_DMA2 | 0x28000 | 0x344 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 9 |
| "sspp_11" | SSPP_DMA3 | 0x2a000 | 0x344 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 13 |
| "sspp_12" | SSPP_DMA4 | 0x2c000 | 0x344 | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_SDMA | &dpu_dma_sblk | 14 |
| "sspp_13" | SSPP_DMA5 | 0x2e000 | 0x344 | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_SDMA | &dpu_dma_sblk | 15 |

`sar2130p_lm` (dpu_lm_cfg):

| name | id | base | len | features | sblk | lm_pair | pingpong | dspp |
|---|---|---|---|---|---|---|---|---|
| "lm_0" | LM_0 | 0x44000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_1 | PINGPONG_0 | DSPP_0 |
| "lm_1" | LM_1 | 0x45000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_0 | PINGPONG_1 | DSPP_1 |
| "lm_2" | LM_2 | 0x46000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_3 | PINGPONG_2 | DSPP_2 |
| "lm_3" | LM_3 | 0x47000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_2 | PINGPONG_3 | DSPP_3 |
| "lm_4" | LM_4 | 0x48000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_5 | PINGPONG_4 |  |
| "lm_5" | LM_5 | 0x49000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_4 | PINGPONG_5 |  |

`sar2130p_dspp` (dpu_dspp_cfg):

| name | id | base | len | sblk |
|---|---|---|---|---|
| "dspp_0" | DSPP_0 | 0x54000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_1" | DSPP_1 | 0x56000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_2" | DSPP_2 | 0x58000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_3" | DSPP_3 | 0x5a000 | 0x1800 | &sdm845_dspp_sblk |

`sar2130p_pp` (dpu_pingpong_cfg):

| name | id | base | len | sblk | merge_3d | intr_done |
|---|---|---|---|---|---|---|
| "pingpong_0" | PINGPONG_0 | 0x69000 | 0 | &sc7280_pp_sblk | MERGE_3D_0 | IRQ(MDP_SSPP_TOP0_INTR, 8) |
| "pingpong_1" | PINGPONG_1 | 0x6a000 | 0 | &sc7280_pp_sblk | MERGE_3D_0 | IRQ(MDP_SSPP_TOP0_INTR, 9) |
| "pingpong_2" | PINGPONG_2 | 0x6b000 | 0 | &sc7280_pp_sblk | MERGE_3D_1 | IRQ(MDP_SSPP_TOP0_INTR, 10) |
| "pingpong_3" | PINGPONG_3 | 0x6c000 | 0 | &sc7280_pp_sblk | MERGE_3D_1 | IRQ(MDP_SSPP_TOP0_INTR, 11) |
| "pingpong_4" | PINGPONG_4 | 0x6d000 | 0 | &sc7280_pp_sblk | MERGE_3D_2 | IRQ(MDP_SSPP_TOP0_INTR2, 30) |
| "pingpong_5" | PINGPONG_5 | 0x6e000 | 0 | &sc7280_pp_sblk | MERGE_3D_2 | IRQ(MDP_SSPP_TOP0_INTR2, 31) |
| "pingpong_cwb_0" | PINGPONG_CWB_0 | 0x66000 | 0 | &sc7280_pp_sblk | MERGE_3D_3 |  |
| "pingpong_cwb_1" | PINGPONG_CWB_1 | 0x66400 | 0 | &sc7280_pp_sblk | MERGE_3D_3 |  |

`sar2130p_merge_3d` (dpu_merge_3d_cfg):

| name | id | base | len |
|---|---|---|---|
| "merge_3d_0" | MERGE_3D_0 | 0x4e000 | 0x8 |
| "merge_3d_1" | MERGE_3D_1 | 0x4f000 | 0x8 |
| "merge_3d_2" | MERGE_3D_2 | 0x50000 | 0x8 |
| "merge_3d_3" | MERGE_3D_3 | 0x66700 | 0x8 |

`sar2130p_dsc` (dpu_dsc_cfg):

| name | id | base | len | features | sblk |
|---|---|---|---|---|---|
| "dce_0_0" | DSC_0 | 0x80000 | 0x4 |  | &dsc_sblk_0 |
| "dce_0_1" | DSC_1 | 0x80000 | 0x4 |  | &dsc_sblk_1 |
| "dce_1_0" | DSC_2 | 0x81000 | 0x4 | DPU_DSC_NATIVE_42x_EN | &dsc_sblk_0 |
| "dce_1_1" | DSC_3 | 0x81000 | 0x4 | DPU_DSC_NATIVE_42x_EN | &dsc_sblk_1 |

`sar2130p_wb` (dpu_wb_cfg):

| name | id | base | len | features | xin_id | intr_wb_done | maxlinewidth | format_list | num_formats |
|---|---|---|---|---|---|---|---|---|---|
| "wb_2" | WB_2 | 0x65000 | 0x2c8 | WB_SDM845_MASK | 6 | IRQ(MDP_SSPP_TOP0_INTR, 4) | 4096 | wb2_formats_rgb_yuv | count(wb2_formats_rgb_yuv) |

`sar2130p_intf` (dpu_intf_cfg):

| name | id | base | len | type | controller_id | prog_fetch_lines_worst_case | intr_underrun | intr_vsync | intr_tear_rd_ptr |
|---|---|---|---|---|---|---|---|---|---|
| "intf_0" | INTF_0 | 0x34000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 24) | IRQ(MDP_SSPP_TOP0_INTR, 25) |  |
| "intf_1" | INTF_1 | 0x35000 | 0x300 | INTF_DSI | MSM_DSI_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 26) | IRQ(MDP_SSPP_TOP0_INTR, 27) | IRQ(MDP_INTF1_TEAR_INTR, 2) |
| "intf_2" | INTF_2 | 0x36000 | 0x300 | INTF_DSI | MSM_DSI_CONTROLLER_1 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 28) | IRQ(MDP_SSPP_TOP0_INTR, 29) | IRQ(MDP_INTF2_TEAR_INTR, 2) |
| "intf_3" | INTF_3 | 0x37000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 30) | IRQ(MDP_SSPP_TOP0_INTR, 31) |  |

- `sar2130p_perf_data` (dpu_perf_cfg): {max_bw_low=13600000, max_bw_high=18200000, min_core_ib=2500000, min_llcc_ib=0, min_dram_ib=800000, min_prefill_lines=35, danger_lut_tbl={0x3ffff, 0x3ffff, 0x0}, safe_lut_tbl={0xfe00, 0xfe00, 0xffff}, qos_lut_tbl={{nentry=count(sc7180_qos_linear), entries=sc7180_qos_linear}, {nentry=count(sc7180_qos_macrotile), entries=sc7180_qos_macrotile}, {nentry=count(sc7180_qos_nrt), entries=sc7180_qos_nrt}}, cdp_cfg={{rd_enable=0, wr_enable=0}, {rd_enable=0, wr_enable=0}}, clk_inefficiency_factor=105, bw_inefficiency_factor=120}
- `sar2130p_mdss_ver` (dpu_mdss_version): {core_major_ver=9, core_minor_ver=1}
- Top-level `dpu_sar2130p_cfg`: {mdss_ver=&sar2130p_mdss_ver, caps=&sar2130p_dpu_caps, mdp=&sar2130p_mdp, cdm=&dpu_cdm_5_x, ctl=sar2130p_ctl, sspp=sar2130p_sspp, mixer=sar2130p_lm, dspp=sar2130p_dspp, pingpong=sar2130p_pp, dsc=sar2130p_dsc, merge_3d=sar2130p_merge_3d, wb=sar2130p_wb, intf=sar2130p_intf, vbif=&sm8550_vbif, perf=&sar2130p_perf_data}

## DPU 9.2: X1E80100 (dpu_9_2_x1e80100.h)

- `x1e80100_dpu_caps` (dpu_caps): {max_mixer_width=DEFAULT_DPU_OUTPUT_LINE_WIDTH, max_mixer_blendstages=0xb, has_src_split=true, has_dim_layer=true, has_idle_pc=true, has_3d_merge=true, max_linewidth=5120, pixel_ram_size=DEFAULT_PIXEL_RAM_SIZE}
- `x1e80100_mdp` (dpu_mdp_cfg): {name="top_0", base=0, len=0x494, clk_ctrls={REG_DMA@0x2bc:20}}
`x1e80100_ctl` (dpu_ctl_cfg):

| name | id | base | len | intr_start |
|---|---|---|---|---|
| "ctl_0" | CTL_0 | 0x15000 | 0x290 | IRQ(MDP_SSPP_TOP0_INTR2, 9) |
| "ctl_1" | CTL_1 | 0x16000 | 0x290 | IRQ(MDP_SSPP_TOP0_INTR2, 10) |
| "ctl_2" | CTL_2 | 0x17000 | 0x290 | IRQ(MDP_SSPP_TOP0_INTR2, 11) |
| "ctl_3" | CTL_3 | 0x18000 | 0x290 | IRQ(MDP_SSPP_TOP0_INTR2, 12) |
| "ctl_4" | CTL_4 | 0x19000 | 0x290 | IRQ(MDP_SSPP_TOP0_INTR2, 13) |
| "ctl_5" | CTL_5 | 0x1a000 | 0x290 | IRQ(MDP_SSPP_TOP0_INTR2, 23) |

`x1e80100_sspp` (dpu_sspp_cfg):

| name | id | base | len | type | features | sblk | xin_id |
|---|---|---|---|---|---|---|---|
| "sspp_0" | SSPP_VIG0 | 0x4000 | 0x344 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_3 | 0 |
| "sspp_1" | SSPP_VIG1 | 0x6000 | 0x344 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_3 | 4 |
| "sspp_2" | SSPP_VIG2 | 0x8000 | 0x344 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_3 | 8 |
| "sspp_3" | SSPP_VIG3 | 0xa000 | 0x344 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_3 | 12 |
| "sspp_8" | SSPP_DMA0 | 0x24000 | 0x344 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 1 |
| "sspp_9" | SSPP_DMA1 | 0x26000 | 0x344 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 5 |
| "sspp_10" | SSPP_DMA2 | 0x28000 | 0x344 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 9 |
| "sspp_11" | SSPP_DMA3 | 0x2a000 | 0x344 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 13 |
| "sspp_12" | SSPP_DMA4 | 0x2c000 | 0x344 | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_SDMA | &dpu_dma_sblk | 14 |
| "sspp_13" | SSPP_DMA5 | 0x2e000 | 0x344 | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_SDMA | &dpu_dma_sblk | 15 |

`x1e80100_lm` (dpu_lm_cfg):

| name | id | base | len | features | sblk | lm_pair | pingpong | dspp |
|---|---|---|---|---|---|---|---|---|
| "lm_0" | LM_0 | 0x44000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_1 | PINGPONG_0 | DSPP_0 |
| "lm_1" | LM_1 | 0x45000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_0 | PINGPONG_1 | DSPP_1 |
| "lm_2" | LM_2 | 0x46000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_3 | PINGPONG_2 | DSPP_2 |
| "lm_3" | LM_3 | 0x47000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_2 | PINGPONG_3 | DSPP_3 |
| "lm_4" | LM_4 | 0x48000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_5 | PINGPONG_4 |  |
| "lm_5" | LM_5 | 0x49000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_4 | PINGPONG_5 |  |

`x1e80100_dspp` (dpu_dspp_cfg):

| name | id | base | len | sblk |
|---|---|---|---|---|
| "dspp_0" | DSPP_0 | 0x54000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_1" | DSPP_1 | 0x56000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_2" | DSPP_2 | 0x58000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_3" | DSPP_3 | 0x5a000 | 0x1800 | &sdm845_dspp_sblk |

`x1e80100_pp` (dpu_pingpong_cfg):

| name | id | base | len | sblk | merge_3d | intr_done |
|---|---|---|---|---|---|---|
| "pingpong_0" | PINGPONG_0 | 0x69000 | 0 | &sc7280_pp_sblk | MERGE_3D_0 | IRQ(MDP_SSPP_TOP0_INTR, 8) |
| "pingpong_1" | PINGPONG_1 | 0x6a000 | 0 | &sc7280_pp_sblk | MERGE_3D_0 | IRQ(MDP_SSPP_TOP0_INTR, 9) |
| "pingpong_2" | PINGPONG_2 | 0x6b000 | 0 | &sc7280_pp_sblk | MERGE_3D_1 | IRQ(MDP_SSPP_TOP0_INTR, 10) |
| "pingpong_3" | PINGPONG_3 | 0x6c000 | 0 | &sc7280_pp_sblk | MERGE_3D_1 | IRQ(MDP_SSPP_TOP0_INTR, 11) |
| "pingpong_4" | PINGPONG_4 | 0x6d000 | 0 | &sc7280_pp_sblk | MERGE_3D_2 | IRQ(MDP_SSPP_TOP0_INTR2, 30) |
| "pingpong_5" | PINGPONG_5 | 0x6e000 | 0 | &sc7280_pp_sblk | MERGE_3D_2 | IRQ(MDP_SSPP_TOP0_INTR2, 31) |
| "pingpong_cwb_0" | PINGPONG_CWB_0 | 0x66000 | 0 | &sc7280_pp_sblk | MERGE_3D_3 |  |
| "pingpong_cwb_1" | PINGPONG_CWB_1 | 0x66400 | 0 | &sc7280_pp_sblk | MERGE_3D_3 |  |

`x1e80100_merge_3d` (dpu_merge_3d_cfg):

| name | id | base | len |
|---|---|---|---|
| "merge_3d_0" | MERGE_3D_0 | 0x4e000 | 0x8 |
| "merge_3d_1" | MERGE_3D_1 | 0x4f000 | 0x8 |
| "merge_3d_2" | MERGE_3D_2 | 0x50000 | 0x8 |
| "merge_3d_3" | MERGE_3D_3 | 0x66700 | 0x8 |

`x1e80100_dsc` (dpu_dsc_cfg):

| name | id | base | len | features | sblk |
|---|---|---|---|---|---|
| "dce_0_0" | DSC_0 | 0x80000 | 0x4 |  | &dsc_sblk_0 |
| "dce_0_1" | DSC_1 | 0x80000 | 0x4 |  | &dsc_sblk_1 |
| "dce_1_0" | DSC_2 | 0x81000 | 0x4 | DPU_DSC_NATIVE_42x_EN | &dsc_sblk_0 |
| "dce_1_1" | DSC_3 | 0x81000 | 0x4 | DPU_DSC_NATIVE_42x_EN | &dsc_sblk_1 |

`x1e80100_wb` (dpu_wb_cfg):

| name | id | base | len | features | xin_id | intr_wb_done | maxlinewidth | format_list | num_formats |
|---|---|---|---|---|---|---|---|---|---|
| "wb_2" | WB_2 | 0x65000 | 0x2c8 | WB_SDM845_MASK | 6 | IRQ(MDP_SSPP_TOP0_INTR, 4) | 4096 | wb2_formats_rgb_yuv | count(wb2_formats_rgb_yuv) |

`x1e80100_intf` (dpu_intf_cfg):

| name | id | base | len | type | controller_id | prog_fetch_lines_worst_case | intr_underrun | intr_vsync | intr_tear_rd_ptr |
|---|---|---|---|---|---|---|---|---|---|
| "intf_0" | INTF_0 | 0x34000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 24) | IRQ(MDP_SSPP_TOP0_INTR, 25) |  |
| "intf_1" | INTF_1 | 0x35000 | 0x300 | INTF_DSI | MSM_DSI_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 26) | IRQ(MDP_SSPP_TOP0_INTR, 27) | IRQ(MDP_INTF1_TEAR_INTR, 2) |
| "intf_2" | INTF_2 | 0x36000 | 0x300 | INTF_DSI | MSM_DSI_CONTROLLER_1 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 28) | IRQ(MDP_SSPP_TOP0_INTR, 29) | IRQ(MDP_INTF2_TEAR_INTR, 2) |
| "intf_3" | INTF_3 | 0x37000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 30) | IRQ(MDP_SSPP_TOP0_INTR, 31) |  |
| "intf_4" | INTF_4 | 0x38000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_1 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 20) | IRQ(MDP_SSPP_TOP0_INTR, 21) |  |
| "intf_5" | INTF_5 | 0x39000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_3 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 22) | IRQ(MDP_SSPP_TOP0_INTR, 23) |  |
| "intf_6" | INTF_6 | 0x3A000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_2 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 16) | IRQ(MDP_SSPP_TOP0_INTR, 17) |  |
| "intf_7" | INTF_7 | 0x3b000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_2 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 18) | IRQ(MDP_SSPP_TOP0_INTR, 19) |  |
| "intf_8" | INTF_8 | 0x3c000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_1 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 12) | IRQ(MDP_SSPP_TOP0_INTR, 13) |  |

- `x1e80100_perf_data` (dpu_perf_cfg): {max_bw_low=13600000, max_bw_high=18200000, min_core_ib=2500000, min_llcc_ib=0, min_dram_ib=800000, min_prefill_lines=35, danger_lut_tbl={0x3ffff, 0x3ffff, 0x0}, safe_lut_tbl={0xfe00, 0xfe00, 0xffff}, qos_lut_tbl={{nentry=count(sc7180_qos_linear), entries=sc7180_qos_linear}, {nentry=count(sc7180_qos_macrotile), entries=sc7180_qos_macrotile}, {nentry=count(sc7180_qos_nrt), entries=sc7180_qos_nrt}}, cdp_cfg={{rd_enable=1, wr_enable=1}, {rd_enable=1, wr_enable=0}}, clk_inefficiency_factor=105, bw_inefficiency_factor=120}
- `x1e80100_mdss_ver` (dpu_mdss_version): {core_major_ver=9, core_minor_ver=2}
- Top-level `dpu_x1e80100_cfg`: {mdss_ver=&x1e80100_mdss_ver, caps=&x1e80100_dpu_caps, mdp=&x1e80100_mdp, cdm=&dpu_cdm_5_x, ctl=x1e80100_ctl, sspp=x1e80100_sspp, mixer=x1e80100_lm, dspp=x1e80100_dspp, pingpong=x1e80100_pp, dsc=x1e80100_dsc, merge_3d=x1e80100_merge_3d, wb=x1e80100_wb, intf=x1e80100_intf, vbif=&sm8550_vbif, perf=&x1e80100_perf_data}

## DPU 10.0: SM8650 (dpu_10_0_sm8650.h)

- `sm8650_dpu_caps` (dpu_caps): {max_mixer_width=DEFAULT_DPU_OUTPUT_LINE_WIDTH, max_mixer_blendstages=0xb, has_src_split=true, has_dim_layer=true, has_idle_pc=true, has_3d_merge=true, max_linewidth=8192, pixel_ram_size=DEFAULT_PIXEL_RAM_SIZE}
- `sm8650_mdp` (dpu_mdp_cfg): {name="top_0", base=0, len=0x494, clk_ctrls={REG_DMA@0x2bc:20}}
`sm8650_ctl` (dpu_ctl_cfg):

| name | id | base | len | intr_start |
|---|---|---|---|---|
| "ctl_0" | CTL_0 | 0x15000 | 0x1000 | IRQ(MDP_SSPP_TOP0_INTR2, 9) |
| "ctl_1" | CTL_1 | 0x16000 | 0x1000 | IRQ(MDP_SSPP_TOP0_INTR2, 10) |
| "ctl_2" | CTL_2 | 0x17000 | 0x1000 | IRQ(MDP_SSPP_TOP0_INTR2, 11) |
| "ctl_3" | CTL_3 | 0x18000 | 0x1000 | IRQ(MDP_SSPP_TOP0_INTR2, 12) |
| "ctl_4" | CTL_4 | 0x19000 | 0x1000 | IRQ(MDP_SSPP_TOP0_INTR2, 13) |
| "ctl_5" | CTL_5 | 0x1a000 | 0x1000 | IRQ(MDP_SSPP_TOP0_INTR2, 23) |

`sm8650_sspp` (dpu_sspp_cfg):

| name | id | base | len | type | features | sblk | xin_id |
|---|---|---|---|---|---|---|---|
| "sspp_0" | SSPP_VIG0 | 0x4000 | 0x344 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_3 | 0 |
| "sspp_1" | SSPP_VIG1 | 0x6000 | 0x344 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_3 | 4 |
| "sspp_2" | SSPP_VIG2 | 0x8000 | 0x344 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_3 | 8 |
| "sspp_3" | SSPP_VIG3 | 0xa000 | 0x344 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_3 | 12 |
| "sspp_8" | SSPP_DMA0 | 0x24000 | 0x344 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 1 |
| "sspp_9" | SSPP_DMA1 | 0x26000 | 0x344 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 5 |
| "sspp_10" | SSPP_DMA2 | 0x28000 | 0x344 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 9 |
| "sspp_11" | SSPP_DMA3 | 0x2a000 | 0x344 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 13 |
| "sspp_12" | SSPP_DMA4 | 0x2c000 | 0x344 | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_SDMA | &dpu_dma_sblk | 14 |
| "sspp_13" | SSPP_DMA5 | 0x2e000 | 0x344 | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_SDMA | &dpu_dma_sblk | 15 |

`sm8650_lm` (dpu_lm_cfg):

| name | id | base | len | features | sblk | lm_pair | pingpong | dspp |
|---|---|---|---|---|---|---|---|---|
| "lm_0" | LM_0 | 0x44000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_1 | PINGPONG_0 | DSPP_0 |
| "lm_1" | LM_1 | 0x45000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_0 | PINGPONG_1 | DSPP_1 |
| "lm_2" | LM_2 | 0x46000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_3 | PINGPONG_2 | DSPP_2 |
| "lm_3" | LM_3 | 0x47000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_2 | PINGPONG_3 | DSPP_3 |
| "lm_4" | LM_4 | 0x48000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_5 | PINGPONG_4 |  |
| "lm_5" | LM_5 | 0x49000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_4 | PINGPONG_5 |  |

`sm8650_dspp` (dpu_dspp_cfg):

| name | id | base | len | sblk |
|---|---|---|---|---|
| "dspp_0" | DSPP_0 | 0x54000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_1" | DSPP_1 | 0x56000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_2" | DSPP_2 | 0x58000 | 0x1800 | &sdm845_dspp_sblk |
| "dspp_3" | DSPP_3 | 0x5a000 | 0x1800 | &sdm845_dspp_sblk |

`sm8650_pp` (dpu_pingpong_cfg):

| name | id | base | len | sblk | merge_3d | intr_done |
|---|---|---|---|---|---|---|
| "pingpong_0" | PINGPONG_0 | 0x69000 | 0 | &sc7280_pp_sblk | MERGE_3D_0 | IRQ(MDP_SSPP_TOP0_INTR, 8) |
| "pingpong_1" | PINGPONG_1 | 0x6a000 | 0 | &sc7280_pp_sblk | MERGE_3D_0 | IRQ(MDP_SSPP_TOP0_INTR, 9) |
| "pingpong_2" | PINGPONG_2 | 0x6b000 | 0 | &sc7280_pp_sblk | MERGE_3D_1 | IRQ(MDP_SSPP_TOP0_INTR, 10) |
| "pingpong_3" | PINGPONG_3 | 0x6c000 | 0 | &sc7280_pp_sblk | MERGE_3D_1 | IRQ(MDP_SSPP_TOP0_INTR, 11) |
| "pingpong_4" | PINGPONG_4 | 0x6d000 | 0 | &sc7280_pp_sblk | MERGE_3D_2 | IRQ(MDP_SSPP_TOP0_INTR2, 30) |
| "pingpong_5" | PINGPONG_5 | 0x6e000 | 0 | &sc7280_pp_sblk | MERGE_3D_2 | IRQ(MDP_SSPP_TOP0_INTR2, 31) |
| "pingpong_cwb_0" | PINGPONG_CWB_0 | 0x66000 | 0 | &sc7280_pp_sblk | MERGE_3D_3 |  |
| "pingpong_cwb_1" | PINGPONG_CWB_1 | 0x66400 | 0 | &sc7280_pp_sblk | MERGE_3D_3 |  |
| "pingpong_cwb_2" | PINGPONG_CWB_2 | 0x7e000 | 0 | &sc7280_pp_sblk | MERGE_3D_4 |  |
| "pingpong_cwb_3" | PINGPONG_CWB_3 | 0x7e400 | 0 | &sc7280_pp_sblk | MERGE_3D_4 |  |

`sm8650_merge_3d` (dpu_merge_3d_cfg):

| name | id | base | len |
|---|---|---|---|
| "merge_3d_0" | MERGE_3D_0 | 0x4e000 | 0x8 |
| "merge_3d_1" | MERGE_3D_1 | 0x4f000 | 0x8 |
| "merge_3d_2" | MERGE_3D_2 | 0x50000 | 0x8 |
| "merge_3d_3" | MERGE_3D_3 | 0x66700 | 0x8 |
| "merge_3d_4" | MERGE_3D_4 | 0x7e700 | 0x8 |

`sm8650_dsc` (dpu_dsc_cfg):

| name | id | base | len | features | sblk |
|---|---|---|---|---|---|
| "dce_0_0" | DSC_0 | 0x80000 | 0x6 | DPU_DSC_NATIVE_42x_EN | &dsc_sblk_0 |
| "dce_0_1" | DSC_1 | 0x80000 | 0x6 | DPU_DSC_NATIVE_42x_EN | &dsc_sblk_1 |
| "dce_1_0" | DSC_2 | 0x81000 | 0x6 | DPU_DSC_NATIVE_42x_EN | &dsc_sblk_0 |
| "dce_1_1" | DSC_3 | 0x81000 | 0x6 | DPU_DSC_NATIVE_42x_EN | &dsc_sblk_1 |
| "dce_2_0" | DSC_4 | 0x82000 | 0x6 |  | &dsc_sblk_0 |
| "dce_2_1" | DSC_5 | 0x82000 | 0x6 |  | &dsc_sblk_1 |

`sm8650_wb` (dpu_wb_cfg):

| name | id | base | len | features | xin_id | intr_wb_done | maxlinewidth | format_list | num_formats |
|---|---|---|---|---|---|---|---|---|---|
| "wb_2" | WB_2 | 0x65000 | 0x2c8 | WB_SDM845_MASK | 6 | IRQ(MDP_SSPP_TOP0_INTR, 4) | 4096 | wb2_formats_rgb_yuv | count(wb2_formats_rgb_yuv) |

`sm8650_cwb` (dpu_cwb_cfg):

| name | id | base | len |
|---|---|---|---|
| "cwb_0" | CWB_0 | 0x66200 | 0x8 |
| "cwb_1" | CWB_1 | 0x66600 | 0x8 |
| "cwb_2" | CWB_2 | 0x7E200 | 0x8 |
| "cwb_3" | CWB_3 | 0x7E600 | 0x8 |

`sm8650_intf` (dpu_intf_cfg):

| name | id | base | len | type | controller_id | prog_fetch_lines_worst_case | intr_underrun | intr_vsync | intr_tear_rd_ptr |
|---|---|---|---|---|---|---|---|---|---|
| "intf_0" | INTF_0 | 0x34000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 24) | IRQ(MDP_SSPP_TOP0_INTR, 25) |  |
| "intf_1" | INTF_1 | 0x35000 | 0x300 | INTF_DSI | MSM_DSI_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 26) | IRQ(MDP_SSPP_TOP0_INTR, 27) | IRQ(MDP_INTF1_TEAR_INTR, 2) |
| "intf_2" | INTF_2 | 0x36000 | 0x300 | INTF_DSI | MSM_DSI_CONTROLLER_1 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 28) | IRQ(MDP_SSPP_TOP0_INTR, 29) | IRQ(MDP_INTF2_TEAR_INTR, 2) |
| "intf_3" | INTF_3 | 0x37000 | 0x280 | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 30) | IRQ(MDP_SSPP_TOP0_INTR, 31) |  |

- `sm8650_perf_data` (dpu_perf_cfg): {max_bw_low=17000000, max_bw_high=27000000, min_core_ib=2500000, min_llcc_ib=0, min_dram_ib=800000, min_prefill_lines=35, danger_lut_tbl={0x3ffff, 0x3ffff, 0x0}, safe_lut_tbl={0xfe00, 0xfe00, 0xffff}, qos_lut_tbl={{nentry=count(sc7180_qos_linear), entries=sc7180_qos_linear}, {nentry=count(sc7180_qos_macrotile), entries=sc7180_qos_macrotile}, {nentry=count(sc7180_qos_nrt), entries=sc7180_qos_nrt}}, cdp_cfg={{rd_enable=1, wr_enable=1}, {rd_enable=1, wr_enable=0}}, clk_inefficiency_factor=105, bw_inefficiency_factor=120}
- `sm8650_mdss_ver` (dpu_mdss_version): {core_major_ver=10, core_minor_ver=0}
- Top-level `dpu_sm8650_cfg`: {mdss_ver=&sm8650_mdss_ver, caps=&sm8650_dpu_caps, mdp=&sm8650_mdp, cdm=&dpu_cdm_5_x, ctl=sm8650_ctl, sspp=sm8650_sspp, mixer=sm8650_lm, dspp=sm8650_dspp, pingpong=sm8650_pp, dsc=sm8650_dsc, merge_3d=sm8650_merge_3d, wb=sm8650_wb, cwb=sm8650_cwb, intf=sm8650_intf, vbif=&sm8650_vbif, perf=&sm8650_perf_data}

## DPU 10.2: MILOS (dpu_10_2_milos.h)

- `milos_dpu_caps` (dpu_caps): {max_mixer_width=DEFAULT_DPU_OUTPUT_LINE_WIDTH, max_mixer_blendstages=0x7, has_src_split=true, has_dim_layer=true, has_idle_pc=true, has_3d_merge=true, max_linewidth=8192, pixel_ram_size=DEFAULT_PIXEL_RAM_SIZE}
- `milos_mdp` (dpu_mdp_cfg): {name="top_0", base=0, len=0x494, clk_ctrls={REG_DMA@0x2bc:20}}
`milos_ctl` (dpu_ctl_cfg):

| name | id | base | len | intr_start |
|---|---|---|---|---|
| "ctl_0" | CTL_0 | 0x15000 | 0x1000 | IRQ(MDP_SSPP_TOP0_INTR2, 9) |
| "ctl_1" | CTL_1 | 0x16000 | 0x1000 | IRQ(MDP_SSPP_TOP0_INTR2, 10) |
| "ctl_2" | CTL_2 | 0x17000 | 0x1000 | IRQ(MDP_SSPP_TOP0_INTR2, 11) |
| "ctl_3" | CTL_3 | 0x18000 | 0x1000 | IRQ(MDP_SSPP_TOP0_INTR2, 12) |

`milos_sspp` (dpu_sspp_cfg):

| name | id | base | len | type | features | sblk | xin_id |
|---|---|---|---|---|---|---|---|
| "sspp_0" | SSPP_VIG0 | 0x4000 | 0x344 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_3 | 0 |
| "sspp_8" | SSPP_DMA0 | 0x24000 | 0x344 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 1 |
| "sspp_9" | SSPP_DMA1 | 0x26000 | 0x344 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 5 |
| "sspp_10" | SSPP_DMA2 | 0x28000 | 0x344 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 9 |

`milos_lm` (dpu_lm_cfg):

| name | id | base | len | features | sblk | lm_pair | pingpong | dspp |
|---|---|---|---|---|---|---|---|---|
| "lm_0" | LM_0 | 0x44000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk |  | PINGPONG_0 | DSPP_0 |
| "lm_2" | LM_2 | 0x46000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_3 | PINGPONG_2 |  |
| "lm_3" | LM_3 | 0x47000 | 0x400 | MIXER_MSM8998_MASK | &sdm845_lm_sblk | LM_2 | PINGPONG_3 |  |

`milos_dspp` (dpu_dspp_cfg):

| name | id | base | len | sblk |
|---|---|---|---|---|
| "dspp_0" | DSPP_0 | 0x54000 | 0x1800 | &sdm845_dspp_sblk |

`milos_pp` (dpu_pingpong_cfg):

| name | id | base | len | sblk | merge_3d | intr_done |
|---|---|---|---|---|---|---|
| "pingpong_0" | PINGPONG_0 | 0x69000 | 0 | &sc7280_pp_sblk |  | IRQ(MDP_SSPP_TOP0_INTR, 8) |
| "pingpong_2" | PINGPONG_2 | 0x6b000 | 0 | &sc7280_pp_sblk | MERGE_3D_1 | IRQ(MDP_SSPP_TOP0_INTR, 10) |
| "pingpong_3" | PINGPONG_3 | 0x6c000 | 0 | &sc7280_pp_sblk | MERGE_3D_1 | IRQ(MDP_SSPP_TOP0_INTR, 11) |
| "pingpong_cwb_0" | PINGPONG_CWB_0 | 0x66000 | 0 | &sc7280_pp_sblk |  |  |

`milos_merge_3d` (dpu_merge_3d_cfg):

| name | id | base | len |
|---|---|---|---|
| "merge_3d_1" | MERGE_3D_1 | 0x4f000 | 0x8 |

`milos_dsc` (dpu_dsc_cfg):

| name | id | base | len | features | sblk |
|---|---|---|---|---|---|
| "dce_0_0" | DSC_0 | 0x80000 | 0x6 | DPU_DSC_NATIVE_42x_EN | &milos_dsc_sblk_0 |
| "dce_0_1" | DSC_1 | 0x80000 | 0x6 | DPU_DSC_NATIVE_42x_EN | &milos_dsc_sblk_1 |

`milos_wb` (dpu_wb_cfg):

| name | id | base | len | features | xin_id | intr_wb_done | maxlinewidth | format_list | num_formats |
|---|---|---|---|---|---|---|---|---|---|
| "wb_2" | WB_2 | 0x65000 | 0x2c8 | WB_SDM845_MASK | 6 | IRQ(MDP_SSPP_TOP0_INTR, 4) | 4096 | wb2_formats_rgb_yuv | count(wb2_formats_rgb_yuv) |

`milos_cwb` (dpu_cwb_cfg):

| name | id | base | len |
|---|---|---|---|
| "cwb_0" | CWB_0 | 0x66200 | 0x8 |

`milos_intf` (dpu_intf_cfg):

| name | id | base | len | type | controller_id | prog_fetch_lines_worst_case | intr_underrun | intr_vsync | intr_tear_rd_ptr |
|---|---|---|---|---|---|---|---|---|---|
| "intf_0" | INTF_0 | 0x34000 | 0x300 | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 24) | IRQ(MDP_SSPP_TOP0_INTR, 25) |  |
| "intf_1" | INTF_1 | 0x35000 | 0x300 | INTF_DSI | MSM_DSI_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 26) | IRQ(MDP_SSPP_TOP0_INTR, 27) | IRQ(MDP_INTF1_TEAR_INTR, 2) |
| "intf_3" | INTF_3 | 0x37000 | 0x300 | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 30) | IRQ(MDP_SSPP_TOP0_INTR, 31) |  |

- `milos_perf_data` (dpu_perf_cfg): {max_bw_low=7100000, max_bw_high=9800000, min_core_ib=2500000, min_llcc_ib=0, min_dram_ib=1600000, min_prefill_lines=40, danger_lut_tbl={0x3ffff, 0x3ffff, 0x0}, safe_lut_tbl={0xff00, 0xfff0, 0x0fff}, qos_lut_tbl={{nentry=count(sc7180_qos_linear), entries=sc7180_qos_linear}, {nentry=count(sc7180_qos_macrotile), entries=sc7180_qos_macrotile}, {nentry=count(sc7180_qos_nrt), entries=sc7180_qos_nrt}}, cdp_cfg={{rd_enable=1, wr_enable=1}, {rd_enable=1, wr_enable=0}}, clk_inefficiency_factor=105, bw_inefficiency_factor=120}
- `milos_mdss_ver` (dpu_mdss_version): {core_major_ver=10, core_minor_ver=2}
- Top-level `dpu_milos_cfg`: {mdss_ver=&milos_mdss_ver, caps=&milos_dpu_caps, mdp=&milos_mdp, cdm=&dpu_cdm_5_x, ctl=milos_ctl, sspp=milos_sspp, mixer=milos_lm, dspp=milos_dspp, pingpong=milos_pp, dsc=milos_dsc, merge_3d=milos_merge_3d, wb=milos_wb, cwb=milos_cwb, intf=milos_intf, vbif=&milos_vbif, perf=&milos_perf_data}

## DPU 12.0: SM8750 (dpu_12_0_sm8750.h)

- `sm8750_dpu_caps` (dpu_caps): {max_mixer_width=DEFAULT_DPU_OUTPUT_LINE_WIDTH, max_mixer_blendstages=0xb, has_src_split=true, has_dim_layer=true, has_idle_pc=true, has_3d_merge=true, max_linewidth=8192, pixel_ram_size=DEFAULT_PIXEL_RAM_SIZE}
- `sm8750_mdp` (dpu_mdp_cfg): {name="top_0", base=0, len=0x494, clk_ctrls={REG_DMA@0x2bc:20}}
`sm8750_ctl` (dpu_ctl_cfg):

| name | id | base | len | intr_start |
|---|---|---|---|---|
| "ctl_0" | CTL_0 | 0x15000 | 0x1000 | IRQ(MDP_SSPP_TOP0_INTR2, 9) |
| "ctl_1" | CTL_1 | 0x16000 | 0x1000 | IRQ(MDP_SSPP_TOP0_INTR2, 10) |
| "ctl_2" | CTL_2 | 0x17000 | 0x1000 | IRQ(MDP_SSPP_TOP0_INTR2, 11) |
| "ctl_3" | CTL_3 | 0x18000 | 0x1000 | IRQ(MDP_SSPP_TOP0_INTR2, 12) |
| "ctl_4" | CTL_4 | 0x19000 | 0x1000 | IRQ(MDP_SSPP_TOP0_INTR2, 13) |
| "ctl_5" | CTL_5 | 0x1a000 | 0x1000 | IRQ(MDP_SSPP_TOP0_INTR2, 23) |

`sm8750_sspp` (dpu_sspp_cfg):

| name | id | base | len | type | features | sblk | xin_id |
|---|---|---|---|---|---|---|---|
| "sspp_0" | SSPP_VIG0 | 0x4000 | 0x344 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_4 | 0 |
| "sspp_1" | SSPP_VIG1 | 0x6000 | 0x344 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_4 | 4 |
| "sspp_2" | SSPP_VIG2 | 0x8000 | 0x344 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_4 | 8 |
| "sspp_3" | SSPP_VIG3 | 0xa000 | 0x344 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_4 | 12 |
| "sspp_8" | SSPP_DMA0 | 0x24000 | 0x344 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 1 |
| "sspp_9" | SSPP_DMA1 | 0x26000 | 0x344 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 5 |
| "sspp_10" | SSPP_DMA2 | 0x28000 | 0x344 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 9 |
| "sspp_11" | SSPP_DMA3 | 0x2a000 | 0x344 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 13 |
| "sspp_12" | SSPP_DMA4 | 0x2c000 | 0x344 | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_SDMA | &dpu_dma_sblk | 14 |
| "sspp_13" | SSPP_DMA5 | 0x2e000 | 0x344 | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_SDMA | &dpu_dma_sblk | 15 |

`sm8750_lm` (dpu_lm_cfg):

| name | id | base | len | features | sblk | lm_pair | pingpong | dspp |
|---|---|---|---|---|---|---|---|---|
| "lm_0" | LM_0 | 0x44000 | 0x400 | MIXER_MSM8998_MASK | &sm8750_lm_sblk | LM_1 | PINGPONG_0 | DSPP_0 |
| "lm_1" | LM_1 | 0x45000 | 0x400 | MIXER_MSM8998_MASK | &sm8750_lm_sblk | LM_0 | PINGPONG_1 | DSPP_1 |
| "lm_2" | LM_2 | 0x46000 | 0x400 | MIXER_MSM8998_MASK | &sm8750_lm_sblk | LM_3 | PINGPONG_2 | DSPP_2 |
| "lm_3" | LM_3 | 0x47000 | 0x400 | MIXER_MSM8998_MASK | &sm8750_lm_sblk | LM_2 | PINGPONG_3 | DSPP_3 |
| "lm_4" | LM_4 | 0x48000 | 0x400 | MIXER_MSM8998_MASK | &sm8750_lm_sblk | LM_5 | PINGPONG_4 |  |
| "lm_5" | LM_5 | 0x49000 | 0x400 | MIXER_MSM8998_MASK | &sm8750_lm_sblk | LM_4 | PINGPONG_5 |  |
| "lm_6" | LM_6 | 0x4a000 | 0x400 | MIXER_MSM8998_MASK | &sm8750_lm_sblk | LM_7 | PINGPONG_6 |  |
| "lm_7" | LM_7 | 0x4b000 | 0x400 | MIXER_MSM8998_MASK | &sm8750_lm_sblk | LM_6 | PINGPONG_7 |  |

`sm8750_dspp` (dpu_dspp_cfg):

| name | id | base | len | sblk |
|---|---|---|---|---|
| "dspp_0" | DSPP_0 | 0x54000 | 0x1800 | &sm8750_dspp_sblk |
| "dspp_1" | DSPP_1 | 0x56000 | 0x1800 | &sm8750_dspp_sblk |
| "dspp_2" | DSPP_2 | 0x58000 | 0x1800 | &sm8750_dspp_sblk |
| "dspp_3" | DSPP_3 | 0x5a000 | 0x1800 | &sm8750_dspp_sblk |

`sm8750_pp` (dpu_pingpong_cfg):

| name | id | base | len | sblk | merge_3d | intr_done |
|---|---|---|---|---|---|---|
| "pingpong_0" | PINGPONG_0 | 0x69000 | 0 | &sc7280_pp_sblk | MERGE_3D_0 | IRQ(MDP_SSPP_TOP0_INTR, 8) |
| "pingpong_1" | PINGPONG_1 | 0x6a000 | 0 | &sc7280_pp_sblk | MERGE_3D_0 | IRQ(MDP_SSPP_TOP0_INTR, 9) |
| "pingpong_2" | PINGPONG_2 | 0x6b000 | 0 | &sc7280_pp_sblk | MERGE_3D_1 | IRQ(MDP_SSPP_TOP0_INTR, 10) |
| "pingpong_3" | PINGPONG_3 | 0x6c000 | 0 | &sc7280_pp_sblk | MERGE_3D_1 | IRQ(MDP_SSPP_TOP0_INTR, 11) |
| "pingpong_4" | PINGPONG_4 | 0x6d000 | 0 | &sc7280_pp_sblk | MERGE_3D_2 | IRQ(MDP_SSPP_TOP0_INTR2, 30) |
| "pingpong_5" | PINGPONG_5 | 0x6e000 | 0 | &sc7280_pp_sblk | MERGE_3D_2 | IRQ(MDP_SSPP_TOP0_INTR2, 31) |
| "pingpong_6" | PINGPONG_6 | 0x6f000 | 0 | &sc7280_pp_sblk | MERGE_3D_3 | IRQ(MDP_SSPP_TOP0_INTR2, 20) |
| "pingpong_7" | PINGPONG_7 | 0x70000 | 0 | &sc7280_pp_sblk | MERGE_3D_3 | IRQ(MDP_SSPP_TOP0_INTR2, 21) |
| "pingpong_cwb_0" | PINGPONG_CWB_0 | 0x66000 | 0 | &sc7280_pp_sblk | MERGE_3D_4 |  |
| "pingpong_cwb_1" | PINGPONG_CWB_1 | 0x66400 | 0 | &sc7280_pp_sblk | MERGE_3D_4 |  |
| "pingpong_cwb_2" | PINGPONG_CWB_2 | 0x7e000 | 0 | &sc7280_pp_sblk | MERGE_3D_5 |  |
| "pingpong_cwb_3" | PINGPONG_CWB_3 | 0x7e400 | 0 | &sc7280_pp_sblk | MERGE_3D_5 |  |

`sm8750_merge_3d` (dpu_merge_3d_cfg):

| name | id | base | len |
|---|---|---|---|
| "merge_3d_0" | MERGE_3D_0 | 0x4e000 | 0x1c |
| "merge_3d_1" | MERGE_3D_1 | 0x4f000 | 0x1c |
| "merge_3d_2" | MERGE_3D_2 | 0x50000 | 0x1c |
| "merge_3d_3" | MERGE_3D_3 | 0x51000 | 0x1c |
| "merge_3d_4" | MERGE_3D_4 | 0x66700 | 0x1c |
| "merge_3d_5" | MERGE_3D_5 | 0x7e700 | 0x1c |

`sm8750_dsc` (dpu_dsc_cfg):

| name | id | base | len | features | sblk |
|---|---|---|---|---|---|
| "dce_0_0" | DSC_0 | 0x80000 | 0x8 | DPU_DSC_NATIVE_42x_EN | &sm8750_dsc_sblk_0 |
| "dce_0_1" | DSC_1 | 0x80000 | 0x8 | DPU_DSC_NATIVE_42x_EN | &sm8750_dsc_sblk_1 |
| "dce_1_0" | DSC_2 | 0x81000 | 0x8 | DPU_DSC_NATIVE_42x_EN | &sm8750_dsc_sblk_0 |
| "dce_1_1" | DSC_3 | 0x81000 | 0x8 | DPU_DSC_NATIVE_42x_EN | &sm8750_dsc_sblk_1 |
| "dce_2_0" | DSC_4 | 0x82000 | 0x8 | DPU_DSC_NATIVE_42x_EN | &sm8750_dsc_sblk_0 |
| "dce_2_1" | DSC_5 | 0x82000 | 0x8 | DPU_DSC_NATIVE_42x_EN | &sm8750_dsc_sblk_1 |
| "dce_3_0" | DSC_6 | 0x83000 | 0x8 | DPU_DSC_NATIVE_42x_EN | &sm8750_dsc_sblk_0 |
| "dce_3_1" | DSC_7 | 0x83000 | 0x8 | DPU_DSC_NATIVE_42x_EN | &sm8750_dsc_sblk_1 |

`sm8750_wb` (dpu_wb_cfg):

| name | id | base | len | features | xin_id | intr_wb_done | maxlinewidth | format_list | num_formats |
|---|---|---|---|---|---|---|---|---|---|
| "wb_2" | WB_2 | 0x65000 | 0x2c8 | WB_SDM845_MASK | 6 | IRQ(MDP_SSPP_TOP0_INTR, 4) | 4096 | wb2_formats_rgb_yuv | count(wb2_formats_rgb_yuv) |

`sm8750_cwb` (dpu_cwb_cfg):

| name | id | base | len |
|---|---|---|---|
| "cwb_0" | CWB_0 | 0x66200 | 0x20 |
| "cwb_1" | CWB_1 | 0x66600 | 0x20 |
| "cwb_2" | CWB_2 | 0x7e200 | 0x20 |
| "cwb_3" | CWB_3 | 0x7e600 | 0x20 |

`sm8750_intf` (dpu_intf_cfg):

| name | id | base | len | type | controller_id | prog_fetch_lines_worst_case | intr_underrun | intr_vsync | intr_tear_rd_ptr |
|---|---|---|---|---|---|---|---|---|---|
| "intf_0" | INTF_0 | 0x34000 | 0x4bc | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 24) | IRQ(MDP_SSPP_TOP0_INTR, 25) |  |
| "intf_1" | INTF_1 | 0x35000 | 0x4bc | INTF_DSI | MSM_DSI_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 26) | IRQ(MDP_SSPP_TOP0_INTR, 27) | IRQ(MDP_INTF1_TEAR_INTR, 2) |
| "intf_2" | INTF_2 | 0x36000 | 0x4bc | INTF_DSI | MSM_DSI_CONTROLLER_1 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 28) | IRQ(MDP_SSPP_TOP0_INTR, 29) | IRQ(MDP_INTF2_TEAR_INTR, 2) |
| "intf_3" | INTF_3 | 0x37000 | 0x4bc | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 30) | IRQ(MDP_SSPP_TOP0_INTR, 31) |  |

- `sm8750_perf_data` (dpu_perf_cfg): {max_bw_low=18900000, max_bw_high=28500000, min_core_ib=2500000, min_llcc_ib=0, min_dram_ib=800000, min_prefill_lines=35, danger_lut_tbl={0x3ffff, 0x3ffff, 0x0}, safe_lut_tbl={0xfe00, 0xfe00, 0xffff}, qos_lut_tbl={{nentry=count(sc7180_qos_linear), entries=sc7180_qos_linear}, {nentry=count(sc7180_qos_macrotile), entries=sc7180_qos_macrotile}, {nentry=count(sc7180_qos_nrt), entries=sc7180_qos_nrt}}, cdp_cfg={{rd_enable=1, wr_enable=1}, {rd_enable=1, wr_enable=0}}, clk_inefficiency_factor=105, bw_inefficiency_factor=120}
- `sm8750_mdss_ver` (dpu_mdss_version): {core_major_ver=12, core_minor_ver=0}
- Top-level `dpu_sm8750_cfg`: {mdss_ver=&sm8750_mdss_ver, caps=&sm8750_dpu_caps, mdp=&sm8750_mdp, cdm=&dpu_cdm_5_x, ctl=sm8750_ctl, sspp=sm8750_sspp, mixer=sm8750_lm, dspp=sm8750_dspp, pingpong=sm8750_pp, dsc=sm8750_dsc, merge_3d=sm8750_merge_3d, wb=sm8750_wb, cwb=sm8650_cwb, intf=sm8750_intf, vbif=&sm8650_vbif, perf=&sm8750_perf_data}

## DPU 12.2: GLYMUR (dpu_12_2_glymur.h)

- `glymur_dpu_caps` (dpu_caps): {max_mixer_width=DEFAULT_DPU_OUTPUT_LINE_WIDTH, max_mixer_blendstages=0xb, has_src_split=true, has_dim_layer=true, has_idle_pc=true, has_3d_merge=true, max_linewidth=8192, pixel_ram_size=DEFAULT_PIXEL_RAM_SIZE}
- `glymur_mdp` (dpu_mdp_cfg): {name="top_0", base=0, len=0x494, clk_ctrls={REG_DMA@0x2bc:20}}
`glymur_ctl` (dpu_ctl_cfg):

| name | id | base | len | intr_start |
|---|---|---|---|---|
| "ctl_0" | CTL_0 | 0x15000 | 0x1000 | IRQ(MDP_SSPP_TOP0_INTR2, 9) |
| "ctl_1" | CTL_1 | 0x16000 | 0x1000 | IRQ(MDP_SSPP_TOP0_INTR2, 10) |
| "ctl_2" | CTL_2 | 0x17000 | 0x1000 | IRQ(MDP_SSPP_TOP0_INTR2, 11) |
| "ctl_3" | CTL_3 | 0x18000 | 0x1000 | IRQ(MDP_SSPP_TOP0_INTR2, 12) |
| "ctl_4" | CTL_4 | 0x19000 | 0x1000 | IRQ(MDP_SSPP_TOP0_INTR2, 13) |
| "ctl_5" | CTL_5 | 0x1a000 | 0x1000 | IRQ(MDP_SSPP_TOP0_INTR2, 23) |
| "ctl_6" | CTL_6 | 0x1b000 | 0x1000 | IRQ(MDP_SSPP_TOP0_INTR2, 14) |
| "ctl_7" | CTL_7 | 0x1c000 | 0x1000 | IRQ(MDP_SSPP_TOP0_INTR2, 15) |

`glymur_sspp` (dpu_sspp_cfg):

| name | id | base | len | type | features | sblk | xin_id |
|---|---|---|---|---|---|---|---|
| "sspp_0" | SSPP_VIG0 | 0x4000 | 0x344 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_4 | 0 |
| "sspp_1" | SSPP_VIG1 | 0x6000 | 0x344 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_4 | 4 |
| "sspp_2" | SSPP_VIG2 | 0x8000 | 0x344 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_4 | 8 |
| "sspp_3" | SSPP_VIG3 | 0xa000 | 0x344 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_4 | 12 |
| "sspp_8" | SSPP_DMA0 | 0x24000 | 0x344 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 1 |
| "sspp_9" | SSPP_DMA1 | 0x26000 | 0x344 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 5 |
| "sspp_10" | SSPP_DMA2 | 0x28000 | 0x344 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 9 |
| "sspp_11" | SSPP_DMA3 | 0x2a000 | 0x344 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 13 |
| "sspp_12" | SSPP_DMA4 | 0x2c000 | 0x344 | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_SDMA | &dpu_dma_sblk | 14 |
| "sspp_13" | SSPP_DMA5 | 0x2e000 | 0x344 | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_SDMA | &dpu_dma_sblk | 15 |

`glymur_lm` (dpu_lm_cfg):

| name | id | base | len | features | sblk | lm_pair | pingpong | dspp |
|---|---|---|---|---|---|---|---|---|
| "lm_0" | LM_0 | 0x44000 | 0x400 | MIXER_MSM8998_MASK | &sm8750_lm_sblk | LM_1 | PINGPONG_0 | DSPP_0 |
| "lm_1" | LM_1 | 0x45000 | 0x400 | MIXER_MSM8998_MASK | &sm8750_lm_sblk | LM_0 | PINGPONG_1 | DSPP_1 |
| "lm_2" | LM_2 | 0x46000 | 0x400 | MIXER_MSM8998_MASK | &sm8750_lm_sblk | LM_3 | PINGPONG_2 | DSPP_2 |
| "lm_3" | LM_3 | 0x47000 | 0x400 | MIXER_MSM8998_MASK | &sm8750_lm_sblk | LM_2 | PINGPONG_3 | DSPP_3 |
| "lm_4" | LM_4 | 0x48000 | 0x400 | MIXER_MSM8998_MASK | &sm8750_lm_sblk | LM_5 | PINGPONG_4 |  |
| "lm_5" | LM_5 | 0x49000 | 0x400 | MIXER_MSM8998_MASK | &sm8750_lm_sblk | LM_4 | PINGPONG_5 |  |
| "lm_6" | LM_6 | 0x4a000 | 0x400 | MIXER_MSM8998_MASK | &sm8750_lm_sblk | LM_7 | PINGPONG_6 |  |
| "lm_7" | LM_7 | 0x4b000 | 0x400 | MIXER_MSM8998_MASK | &sm8750_lm_sblk | LM_6 | PINGPONG_7 |  |

`glymur_dspp` (dpu_dspp_cfg):

| name | id | base | len | sblk |
|---|---|---|---|---|
| "dspp_0" | DSPP_0 | 0x54000 | 0x1800 | &sm8750_dspp_sblk |
| "dspp_1" | DSPP_1 | 0x56000 | 0x1800 | &sm8750_dspp_sblk |
| "dspp_2" | DSPP_2 | 0x58000 | 0x1800 | &sm8750_dspp_sblk |
| "dspp_3" | DSPP_3 | 0x5a000 | 0x1800 | &sm8750_dspp_sblk |
| "dspp_4" | DSPP_4 | 0x5c000 | 0x1800 | &sm8750_dspp_sblk |
| "dspp_5" | DSPP_5 | 0x5e000 | 0x1800 | &sm8750_dspp_sblk |
| "dspp_6" | DSPP_6 | 0x60000 | 0x1800 | &sm8750_dspp_sblk |
| "dspp_7" | DSPP_7 | 0x62000 | 0x1800 | &sm8750_dspp_sblk |

`glymur_pp` (dpu_pingpong_cfg):

| name | id | base | len | sblk | merge_3d | intr_done |
|---|---|---|---|---|---|---|
| "pingpong_0" | PINGPONG_0 | 0x69000 | 0 | &sc7280_pp_sblk | MERGE_3D_0 | IRQ(MDP_SSPP_TOP0_INTR, 8) |
| "pingpong_1" | PINGPONG_1 | 0x6a000 | 0 | &sc7280_pp_sblk | MERGE_3D_0 | IRQ(MDP_SSPP_TOP0_INTR, 9) |
| "pingpong_2" | PINGPONG_2 | 0x6b000 | 0 | &sc7280_pp_sblk | MERGE_3D_1 | IRQ(MDP_SSPP_TOP0_INTR, 10) |
| "pingpong_3" | PINGPONG_3 | 0x6c000 | 0 | &sc7280_pp_sblk | MERGE_3D_1 | IRQ(MDP_SSPP_TOP0_INTR, 11) |
| "pingpong_4" | PINGPONG_4 | 0x6d000 | 0 | &sc7280_pp_sblk | MERGE_3D_2 | IRQ(MDP_SSPP_TOP0_INTR2, 30) |
| "pingpong_5" | PINGPONG_5 | 0x6e000 | 0 | &sc7280_pp_sblk | MERGE_3D_2 | IRQ(MDP_SSPP_TOP0_INTR2, 31) |
| "pingpong_6" | PINGPONG_6 | 0x6f000 | 0 | &sc7280_pp_sblk | MERGE_3D_3 | IRQ(MDP_SSPP_TOP0_INTR2, 20) |
| "pingpong_7" | PINGPONG_7 | 0x70000 | 0 | &sc7280_pp_sblk | MERGE_3D_3 | IRQ(MDP_SSPP_TOP0_INTR2, 21) |
| "pingpong_cwb_0" | PINGPONG_CWB_0 | 0x66000 | 0 | &sc7280_pp_sblk | MERGE_3D_4 |  |
| "pingpong_cwb_1" | PINGPONG_CWB_1 | 0x66400 | 0 | &sc7280_pp_sblk | MERGE_3D_4 |  |

`glymur_merge_3d` (dpu_merge_3d_cfg):

| name | id | base | len |
|---|---|---|---|
| "merge_3d_0" | MERGE_3D_0 | 0x4e000 | 0x1c |
| "merge_3d_1" | MERGE_3D_1 | 0x4f000 | 0x1c |
| "merge_3d_2" | MERGE_3D_2 | 0x50000 | 0x1c |
| "merge_3d_3" | MERGE_3D_3 | 0x51000 | 0x1c |

`glymur_dsc` (dpu_dsc_cfg):

| name | id | base | len | features | sblk |
|---|---|---|---|---|---|
| "dce_0_0" | DSC_0 | 0x80000 | 0x8 | DPU_DSC_NATIVE_42x_EN | &sm8750_dsc_sblk_0 |
| "dce_0_1" | DSC_1 | 0x80000 | 0x8 | DPU_DSC_NATIVE_42x_EN | &sm8750_dsc_sblk_1 |
| "dce_1_0" | DSC_2 | 0x81000 | 0x8 | DPU_DSC_NATIVE_42x_EN | &sm8750_dsc_sblk_0 |
| "dce_1_1" | DSC_3 | 0x81000 | 0x8 | DPU_DSC_NATIVE_42x_EN | &sm8750_dsc_sblk_1 |
| "dce_2_0" | DSC_4 | 0x82000 | 0x8 | DPU_DSC_NATIVE_42x_EN | &sm8750_dsc_sblk_0 |
| "dce_2_1" | DSC_5 | 0x82000 | 0x8 | DPU_DSC_NATIVE_42x_EN | &sm8750_dsc_sblk_1 |
| "dce_3_0" | DSC_6 | 0x83000 | 0x8 | DPU_DSC_NATIVE_42x_EN | &sm8750_dsc_sblk_0 |
| "dce_3_1" | DSC_7 | 0x83000 | 0x8 | DPU_DSC_NATIVE_42x_EN | &sm8750_dsc_sblk_1 |

`glymur_wb` (dpu_wb_cfg):

| name | id | base | len | features | xin_id | intr_wb_done | maxlinewidth | format_list | num_formats |
|---|---|---|---|---|---|---|---|---|---|
| "wb_2" | WB_2 | 0x65000 | 0x2c8 | WB_SDM845_MASK | 6 | IRQ(MDP_SSPP_TOP0_INTR, 4) | 4096 | wb2_formats_rgb_yuv | count(wb2_formats_rgb_yuv) |

`glymur_cwb` (dpu_cwb_cfg):

| name | id | base | len |
|---|---|---|---|
| "cwb_0" | CWB_0 | 0x66200 | 0x20 |
| "cwb_1" | CWB_1 | 0x66600 | 0x20 |
| "cwb_2" | CWB_2 | 0x7e200 | 0x20 |
| "cwb_3" | CWB_3 | 0x7e600 | 0x20 |

`glymur_intf` (dpu_intf_cfg):

| name | id | base | len | type | controller_id | prog_fetch_lines_worst_case | intr_underrun | intr_vsync | intr_tear_rd_ptr |
|---|---|---|---|---|---|---|---|---|---|
| "intf_0" | INTF_0 | 0x34000 | 0x400 | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 24) | IRQ(MDP_SSPP_TOP0_INTR, 25) |  |
| "intf_1" | INTF_1 | 0x35000 | 0x400 | INTF_DSI | MSM_DSI_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 26) | IRQ(MDP_SSPP_TOP0_INTR, 27) | IRQ(MDP_INTF1_TEAR_INTR, 2) |
| "intf_2" | INTF_2 | 0x36000 | 0x400 | INTF_DSI | MSM_DSI_CONTROLLER_1 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 28) | IRQ(MDP_SSPP_TOP0_INTR, 29) | IRQ(MDP_INTF2_TEAR_INTR, 2) |
| "intf_3" | INTF_3 | 0x37000 | 0x400 | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 30) | IRQ(MDP_SSPP_TOP0_INTR, 31) |  |
| "intf_4" | INTF_4 | 0x38000 | 0x400 | INTF_DP | MSM_DP_CONTROLLER_1 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 20) | IRQ(MDP_SSPP_TOP0_INTR, 21) |  |
| "intf_5" | INTF_5 | 0x39000 | 0x400 | INTF_DP | MSM_DP_CONTROLLER_3 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 22) | IRQ(MDP_SSPP_TOP0_INTR, 23) |  |
| "intf_6" | INTF_6 | 0x3A000 | 0x400 | INTF_DP | MSM_DP_CONTROLLER_2 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 16) | IRQ(MDP_SSPP_TOP0_INTR, 17) |  |
| "intf_7" | INTF_7 | 0x3b000 | 0x400 | INTF_DP | MSM_DP_CONTROLLER_2 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 18) | IRQ(MDP_SSPP_TOP0_INTR, 19) |  |
| "intf_8" | INTF_8 | 0x3c000 | 0x400 | INTF_DP | MSM_DP_CONTROLLER_1 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 12) | IRQ(MDP_SSPP_TOP0_INTR, 13) |  |

- `glymur_perf_data` (dpu_perf_cfg): {max_bw_low=18900000, max_bw_high=28500000, min_core_ib=2500000, min_llcc_ib=0, min_dram_ib=800000, min_prefill_lines=35, danger_lut_tbl={0x3ffff, 0x3ffff, 0x0}, safe_lut_tbl={0xfe00, 0xfe00, 0xffff}, qos_lut_tbl={{nentry=count(sc7180_qos_linear), entries=sc7180_qos_linear}, {nentry=count(sc7180_qos_macrotile), entries=sc7180_qos_macrotile}, {nentry=count(sc7180_qos_nrt), entries=sc7180_qos_nrt}}, cdp_cfg={{rd_enable=1, wr_enable=1}, {rd_enable=1, wr_enable=0}}, clk_inefficiency_factor=105, bw_inefficiency_factor=120}
- `glymur_mdss_ver` (dpu_mdss_version): {core_major_ver=12, core_minor_ver=2}
- Top-level `dpu_glymur_cfg`: {mdss_ver=&glymur_mdss_ver, caps=&glymur_dpu_caps, mdp=&glymur_mdp, cdm=&dpu_cdm_5_x, ctl=glymur_ctl, sspp=glymur_sspp, mixer=glymur_lm, dspp=glymur_dspp, pingpong=glymur_pp, dsc=glymur_dsc, merge_3d=glymur_merge_3d, wb=glymur_wb, cwb=sm8650_cwb, intf=glymur_intf, vbif=&sm8650_vbif, perf=&glymur_perf_data}

## DPU 12.4: ELIZA (dpu_12_4_eliza.h)

- `eliza_dpu_caps` (dpu_caps): {max_mixer_width=DEFAULT_DPU_OUTPUT_LINE_WIDTH, max_mixer_blendstages=0xb, has_src_split=true, has_dim_layer=true, has_idle_pc=true, has_3d_merge=true, max_linewidth=8192, pixel_ram_size=DEFAULT_PIXEL_RAM_SIZE}
- `eliza_mdp` (dpu_mdp_cfg): {name="top_0", base=0, len=0x494, clk_ctrls={REG_DMA@0x2bc:20}}
`eliza_ctl` (dpu_ctl_cfg):

| name | id | base | len | intr_start |
|---|---|---|---|---|
| "ctl_0" | CTL_0 | 0x15000 | 0x1000 | IRQ(MDP_SSPP_TOP0_INTR2, 9) |
| "ctl_1" | CTL_1 | 0x16000 | 0x1000 | IRQ(MDP_SSPP_TOP0_INTR2, 10) |
| "ctl_2" | CTL_2 | 0x17000 | 0x1000 | IRQ(MDP_SSPP_TOP0_INTR2, 11) |
| "ctl_3" | CTL_3 | 0x18000 | 0x1000 | IRQ(MDP_SSPP_TOP0_INTR2, 12) |

`eliza_sspp` (dpu_sspp_cfg):

| name | id | base | len | type | features | sblk | xin_id |
|---|---|---|---|---|---|---|---|
| "sspp_0" | SSPP_VIG0 | 0x4000 | 0x344 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_4 | 0 |
| "sspp_1" | SSPP_VIG1 | 0x6000 | 0x344 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_4 | 4 |
| "sspp_8" | SSPP_DMA0 | 0x24000 | 0x344 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 1 |
| "sspp_9" | SSPP_DMA1 | 0x26000 | 0x344 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 5 |
| "sspp_10" | SSPP_DMA2 | 0x28000 | 0x344 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 9 |
| "sspp_11" | SSPP_DMA3 | 0x2a000 | 0x344 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk | 13 |

`eliza_lm` (dpu_lm_cfg):

| name | id | base | len | features | sblk | lm_pair | pingpong | dspp |
|---|---|---|---|---|---|---|---|---|
| "lm_0" | LM_0 | 0x44000 | 0x400 | MIXER_MSM8998_MASK | &sm8750_lm_sblk | LM_1 | PINGPONG_0 | DSPP_0 |
| "lm_1" | LM_1 | 0x45000 | 0x400 | MIXER_MSM8998_MASK | &sm8750_lm_sblk | LM_0 | PINGPONG_1 | DSPP_1 |
| "lm_2" | LM_2 | 0x46000 | 0x400 | MIXER_MSM8998_MASK | &sm8750_lm_sblk | LM_3 | PINGPONG_2 | DSPP_2 |
| "lm_3" | LM_3 | 0x47000 | 0x400 | MIXER_MSM8998_MASK | &sm8750_lm_sblk | LM_2 | PINGPONG_3 |  |

`eliza_dspp` (dpu_dspp_cfg):

| name | id | base | len | sblk |
|---|---|---|---|---|
| "dspp_0" | DSPP_0 | 0x54000 | 0x1800 | &sm8750_dspp_sblk |
| "dspp_1" | DSPP_1 | 0x56000 | 0x1800 | &sm8750_dspp_sblk |
| "dspp_2" | DSPP_2 | 0x58000 | 0x1800 | &sm8750_dspp_sblk |

`eliza_pp` (dpu_pingpong_cfg):

| name | id | base | len | sblk | merge_3d | intr_done |
|---|---|---|---|---|---|---|
| "pingpong_0" | PINGPONG_0 | 0x69000 | 0 | &sc7280_pp_sblk | MERGE_3D_0 | IRQ(MDP_SSPP_TOP0_INTR, 8) |
| "pingpong_1" | PINGPONG_1 | 0x6a000 | 0 | &sc7280_pp_sblk | MERGE_3D_0 | IRQ(MDP_SSPP_TOP0_INTR, 9) |
| "pingpong_2" | PINGPONG_2 | 0x6b000 | 0 | &sc7280_pp_sblk | MERGE_3D_1 | IRQ(MDP_SSPP_TOP0_INTR, 10) |
| "pingpong_3" | PINGPONG_3 | 0x6c000 | 0 | &sc7280_pp_sblk | MERGE_3D_1 | IRQ(MDP_SSPP_TOP0_INTR, 11) |
| "pingpong_cwb_0" | PINGPONG_CWB_0 | 0x66000 | 0 | &sc7280_pp_sblk | MERGE_3D_2 |  |
| "pingpong_cwb_1" | PINGPONG_CWB_1 | 0x66400 | 0 | &sc7280_pp_sblk | MERGE_3D_2 |  |
| "pingpong_cwb_2" | PINGPONG_CWB_2 | 0x7e000 | 0 | &sc7280_pp_sblk | MERGE_3D_3 |  |
| "pingpong_cwb_3" | PINGPONG_CWB_3 | 0x7e400 | 0 | &sc7280_pp_sblk | MERGE_3D_3 |  |

`eliza_merge_3d` (dpu_merge_3d_cfg):

| name | id | base | len |
|---|---|---|---|
| "merge_3d_0" | MERGE_3D_0 | 0x4e000 | 0x1c |
| "merge_3d_1" | MERGE_3D_1 | 0x4f000 | 0x1c |
| "merge_3d_2" | MERGE_3D_2 | 0x66700 | 0x1c |
| "merge_3d_3" | MERGE_3D_3 | 0x7e700 | 0x1c |

`eliza_dsc` (dpu_dsc_cfg):

| name | id | base | len | features | sblk |
|---|---|---|---|---|---|
| "dce_0_0" | DSC_0 | 0x80000 | 0x8 | DPU_DSC_NATIVE_42x_EN | &sm8750_dsc_sblk_0 |
| "dce_0_1" | DSC_1 | 0x80000 | 0x8 | DPU_DSC_NATIVE_42x_EN | &sm8750_dsc_sblk_1 |
| "dce_1_0" | DSC_2 | 0x81000 | 0x8 | DPU_DSC_NATIVE_42x_EN | &sm8750_dsc_sblk_0 |

`eliza_wb` (dpu_wb_cfg):

| name | id | base | len | features | xin_id | intr_wb_done | maxlinewidth | format_list | num_formats |
|---|---|---|---|---|---|---|---|---|---|
| "wb_2" | WB_2 | 0x65000 | 0x2c8 | WB_SDM845_MASK | 6 | IRQ(MDP_SSPP_TOP0_INTR, 4) | 4096 | wb2_formats_rgb_yuv | count(wb2_formats_rgb_yuv) |

`eliza_cwb` (dpu_cwb_cfg):

| name | id | base | len |
|---|---|---|---|
| "cwb_0" | CWB_0 | 0x66200 | 0x20 |
| "cwb_1" | CWB_1 | 0x66600 | 0x20 |
| "cwb_2" | CWB_2 | 0x7e200 | 0x20 |
| "cwb_3" | CWB_3 | 0x7e600 | 0x20 |

`eliza_intf` (dpu_intf_cfg):

| name | id | base | len | type | controller_id | prog_fetch_lines_worst_case | intr_underrun | intr_vsync | intr_tear_rd_ptr |
|---|---|---|---|---|---|---|---|---|---|
| "intf_0" | INTF_0 | 0x34000 | 0x4bc | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 24) | IRQ(MDP_SSPP_TOP0_INTR, 25) |  |
| "intf_1" | INTF_1 | 0x35000 | 0x4bc | INTF_DSI | MSM_DSI_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 26) | IRQ(MDP_SSPP_TOP0_INTR, 27) | IRQ(MDP_INTF1_TEAR_INTR, 2) |
| "intf_2" | INTF_2 | 0x36000 | 0x4bc | INTF_DSI | MSM_DSI_CONTROLLER_1 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 28) | IRQ(MDP_SSPP_TOP0_INTR, 29) | IRQ(MDP_INTF2_TEAR_INTR, 2) |
| "intf_3" | INTF_3 | 0x37000 | 0x4bc | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 30) | IRQ(MDP_SSPP_TOP0_INTR, 31) |  |

- `eliza_perf_data` (dpu_perf_cfg): {max_bw_low=6800000, max_bw_high=14200000, min_core_ib=2500000, min_llcc_ib=0, min_dram_ib=1600000, min_prefill_lines=35, danger_lut_tbl={0x3ffff, 0x3ffff, 0x0}, safe_lut_tbl={0xfe00, 0xfe00, 0xffff}, qos_lut_tbl={{nentry=count(sc7180_qos_linear), entries=sc7180_qos_linear}, {nentry=count(sc7180_qos_macrotile), entries=sc7180_qos_macrotile}, {nentry=count(sc7180_qos_nrt), entries=sc7180_qos_nrt}}, cdp_cfg={{rd_enable=1, wr_enable=1}, {rd_enable=1, wr_enable=0}}, clk_inefficiency_factor=105, bw_inefficiency_factor=120}
- `eliza_mdss_ver` (dpu_mdss_version): {core_major_ver=12, core_minor_ver=4}
- Top-level `dpu_eliza_cfg`: {mdss_ver=&eliza_mdss_ver, caps=&eliza_dpu_caps, mdp=&eliza_mdp, cdm=&dpu_cdm_5_x, ctl=eliza_ctl, sspp=eliza_sspp, mixer=eliza_lm, dspp=eliza_dspp, pingpong=eliza_pp, dsc=eliza_dsc, merge_3d=eliza_merge_3d, wb=eliza_wb, cwb=eliza_cwb, intf=eliza_intf, vbif=&sm8650_vbif, perf=&eliza_perf_data}

## DPU 13.0: KAANAPALI (dpu_13_0_kaanapali.h)

- `kaanapali_dpu_caps` (dpu_caps): {max_mixer_width=DEFAULT_DPU_OUTPUT_LINE_WIDTH, max_mixer_blendstages=0xb, has_src_split=true, has_dim_layer=true, has_idle_pc=true, has_3d_merge=true, max_linewidth=8192, pixel_ram_size=DEFAULT_PIXEL_RAM_SIZE}
- `kaanapali_mdp` (dpu_mdp_cfg): {name="top_0", base=0, len=0x494, clk_ctrls={REG_DMA@0x2bc:20}}
`kaanapali_ctl` (dpu_ctl_cfg):

| name | id | base | len | intr_start |
|---|---|---|---|---|
| "ctl_0" | CTL_0 | 0x1f000 | 0x1000 | IRQ(MDP_SSPP_TOP0_INTR2, 9) |
| "ctl_1" | CTL_1 | 0x20000 | 0x1000 | IRQ(MDP_SSPP_TOP0_INTR2, 10) |
| "ctl_2" | CTL_2 | 0x21000 | 0x1000 | IRQ(MDP_SSPP_TOP0_INTR2, 11) |
| "ctl_3" | CTL_3 | 0x22000 | 0x1000 | IRQ(MDP_SSPP_TOP0_INTR2, 12) |
| "ctl_4" | CTL_4 | 0x23000 | 0x1000 | IRQ(MDP_SSPP_TOP0_INTR2, 13) |
| "ctl_5" | CTL_5 | 0x24000 | 0x1000 | IRQ(MDP_SSPP_TOP0_INTR2, 23) |

`kaanapali_sspp` (dpu_sspp_cfg):

| name | id | base | len | type | features | sblk | xin_id |
|---|---|---|---|---|---|---|---|
| "sspp_0" | SSPP_VIG0 | 0x2b000 | 0x84 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_5 | 0 |
| "sspp_1" | SSPP_VIG1 | 0x34000 | 0x84 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_5 | 4 |
| "sspp_2" | SSPP_VIG2 | 0x3d000 | 0x84 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_5 | 8 |
| "sspp_3" | SSPP_VIG3 | 0x46000 | 0x84 | SSPP_TYPE_VIG | VIG_SDM845_MASK_SDMA | &dpu_vig_sblk_qseed3_3_5 | 12 |
| "sspp_8" | SSPP_DMA0 | 0x97000 | 0x84 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk_v13 | 1 |
| "sspp_9" | SSPP_DMA1 | 0xa0000 | 0x84 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk_v13 | 5 |
| "sspp_10" | SSPP_DMA2 | 0xa9000 | 0x84 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk_v13 | 9 |
| "sspp_11" | SSPP_DMA3 | 0xb2000 | 0x84 | SSPP_TYPE_DMA | DMA_SDM845_MASK_SDMA | &dpu_dma_sblk_v13 | 13 |
| "sspp_12" | SSPP_DMA4 | 0xbb000 | 0x84 | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_SDMA | &dpu_dma_sblk_v13 | 14 |
| "sspp_13" | SSPP_DMA5 | 0xc4000 | 0x84 | SSPP_TYPE_DMA | DMA_CURSOR_SDM845_MASK_SDMA | &dpu_dma_sblk_v13 | 15 |

`kaanapali_lm` (dpu_lm_cfg):

| name | id | base | len | features | sblk | lm_pair | pingpong | dspp |
|---|---|---|---|---|---|---|---|---|
| "lm_0" | LM_0 | 0x103000 | 0x400 | MIXER_MSM8998_MASK | &sm8750_lm_sblk | LM_1 | PINGPONG_0 | DSPP_0 |
| "lm_1" | LM_1 | 0x10b000 | 0x400 | MIXER_MSM8998_MASK | &sm8750_lm_sblk | LM_0 | PINGPONG_1 | DSPP_1 |
| "lm_2" | LM_2 | 0x113000 | 0x400 | MIXER_MSM8998_MASK | &sm8750_lm_sblk | LM_3 | PINGPONG_2 | DSPP_2 |
| "lm_3" | LM_3 | 0x11b000 | 0x400 | MIXER_MSM8998_MASK | &sm8750_lm_sblk | LM_2 | PINGPONG_3 | DSPP_3 |
| "lm_4" | LM_4 | 0x123000 | 0x400 | MIXER_MSM8998_MASK | &sm8750_lm_sblk | LM_5 | PINGPONG_4 |  |
| "lm_5" | LM_5 | 0x12b000 | 0x400 | MIXER_MSM8998_MASK | &sm8750_lm_sblk | LM_4 | PINGPONG_5 |  |
| "lm_6" | LM_6 | 0x133000 | 0x400 | MIXER_MSM8998_MASK | &sm8750_lm_sblk | LM_7 | PINGPONG_6 |  |
| "lm_7" | LM_7 | 0x13b000 | 0x400 | MIXER_MSM8998_MASK | &sm8750_lm_sblk | LM_6 | PINGPONG_7 |  |

`kaanapali_dspp` (dpu_dspp_cfg):

| name | id | base | len | sblk |
|---|---|---|---|---|
| "dspp_0" | DSPP_0 | 0x105000 | 0x1800 | &sm8750_dspp_sblk |
| "dspp_1" | DSPP_1 | 0x10d000 | 0x1800 | &sm8750_dspp_sblk |
| "dspp_2" | DSPP_2 | 0x115000 | 0x1800 | &sm8750_dspp_sblk |
| "dspp_3" | DSPP_3 | 0x11d000 | 0x1800 | &sm8750_dspp_sblk |

`kaanapali_pp` (dpu_pingpong_cfg):

| name | id | base | len | sblk | merge_3d | intr_done |
|---|---|---|---|---|---|---|
| "pingpong_0" | PINGPONG_0 | 0x108000 | 0 | &kaanapali_pp_sblk | MERGE_3D_0 | IRQ(MDP_SSPP_TOP0_INTR, 8) |
| "pingpong_1" | PINGPONG_1 | 0x110000 | 0 | &kaanapali_pp_sblk | MERGE_3D_0 | IRQ(MDP_SSPP_TOP0_INTR, 9) |
| "pingpong_2" | PINGPONG_2 | 0x118000 | 0 | &kaanapali_pp_sblk | MERGE_3D_1 | IRQ(MDP_SSPP_TOP0_INTR, 10) |
| "pingpong_3" | PINGPONG_3 | 0x120000 | 0 | &kaanapali_pp_sblk | MERGE_3D_1 | IRQ(MDP_SSPP_TOP0_INTR, 11) |
| "pingpong_4" | PINGPONG_4 | 0x128000 | 0 | &kaanapali_pp_sblk | MERGE_3D_2 | IRQ(MDP_SSPP_TOP0_INTR2, 30) |
| "pingpong_5" | PINGPONG_5 | 0x130000 | 0 | &kaanapali_pp_sblk | MERGE_3D_2 | IRQ(MDP_SSPP_TOP0_INTR2, 31) |
| "pingpong_6" | PINGPONG_6 | 0x138000 | 0 | &kaanapali_pp_sblk | MERGE_3D_3 | IRQ(MDP_SSPP_TOP0_INTR2, 20) |
| "pingpong_7" | PINGPONG_7 | 0x140000 | 0 | &kaanapali_pp_sblk | MERGE_3D_3 | IRQ(MDP_SSPP_TOP0_INTR2, 21) |
| "pingpong_cwb_0" | PINGPONG_CWB_0 | 0x169000 | 0 | &kaanapali_pp_sblk | MERGE_3D_4 |  |
| "pingpong_cwb_1" | PINGPONG_CWB_1 | 0x169400 | 0 | &kaanapali_pp_sblk | MERGE_3D_4 |  |
| "pingpong_cwb_2" | PINGPONG_CWB_2 | 0x16a000 | 0 | &kaanapali_pp_sblk | MERGE_3D_5 |  |
| "pingpong_cwb_3" | PINGPONG_CWB_3 | 0x16a400 | 0 | &kaanapali_pp_sblk | MERGE_3D_5 |  |

`kaanapali_merge_3d` (dpu_merge_3d_cfg):

| name | id | base | len |
|---|---|---|---|
| "merge_3d_0" | MERGE_3D_0 | 0x163000 | 0x1c |
| "merge_3d_1" | MERGE_3D_1 | 0x164000 | 0x1c |
| "merge_3d_2" | MERGE_3D_2 | 0x165000 | 0x1c |
| "merge_3d_3" | MERGE_3D_3 | 0x166000 | 0x1c |
| "merge_3d_4" | MERGE_3D_4 | 0x169700 | 0x1c |
| "merge_3d_5" | MERGE_3D_5 | 0x16a700 | 0x1c |

`kaanapali_dsc` (dpu_dsc_cfg):

| name | id | base | len | features | sblk |
|---|---|---|---|---|---|
| "dce_0_0" | DSC_0 | 0x181000 | 0x8 | DPU_DSC_NATIVE_42x_EN | &sm8750_dsc_sblk_0 |
| "dce_0_1" | DSC_1 | 0x181000 | 0x8 | DPU_DSC_NATIVE_42x_EN | &sm8750_dsc_sblk_1 |
| "dce_1_0" | DSC_2 | 0x183000 | 0x8 | DPU_DSC_NATIVE_42x_EN | &sm8750_dsc_sblk_0 |
| "dce_1_1" | DSC_3 | 0x183000 | 0x8 | DPU_DSC_NATIVE_42x_EN | &sm8750_dsc_sblk_1 |
| "dce_2_0" | DSC_4 | 0x185000 | 0x8 | DPU_DSC_NATIVE_42x_EN | &sm8750_dsc_sblk_0 |
| "dce_2_1" | DSC_5 | 0x185000 | 0x8 | DPU_DSC_NATIVE_42x_EN | &sm8750_dsc_sblk_1 |
| "dce_3_0" | DSC_6 | 0x187000 | 0x8 | DPU_DSC_NATIVE_42x_EN | &sm8750_dsc_sblk_0 |
| "dce_3_1" | DSC_7 | 0x187000 | 0x8 | DPU_DSC_NATIVE_42x_EN | &sm8750_dsc_sblk_1 |

`kaanapali_wb` (dpu_wb_cfg):

| name | id | base | len | features | xin_id | intr_wb_done | maxlinewidth | format_list | num_formats |
|---|---|---|---|---|---|---|---|---|---|
| "wb_2" | WB_2 | 0x16e000 | 0x2c8 | WB_SDM845_MASK | 6 | IRQ(MDP_SSPP_TOP0_INTR, 4) | 4096 | wb2_formats_rgb_yuv | count(wb2_formats_rgb_yuv) |

`kaanapali_cwb` (dpu_cwb_cfg):

| name | id | base | len |
|---|---|---|---|
| "cwb_0" | CWB_0 | 0x169200 | 0x20 |
| "cwb_1" | CWB_1 | 0x169600 | 0x20 |
| "cwb_2" | CWB_2 | 0x16a200 | 0x20 |
| "cwb_3" | CWB_3 | 0x16a600 | 0x20 |

`kaanapali_intf` (dpu_intf_cfg):

| name | id | base | len | type | controller_id | prog_fetch_lines_worst_case | intr_underrun | intr_vsync | intr_tear_rd_ptr |
|---|---|---|---|---|---|---|---|---|---|
| "intf_0" | INTF_0 | 0x18d000 | 0x4bc | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 24) | IRQ(MDP_SSPP_TOP0_INTR, 25) |  |
| "intf_1" | INTF_1 | 0x18e000 | 0x4bc | INTF_DSI | MSM_DSI_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 26) | IRQ(MDP_SSPP_TOP0_INTR, 27) | IRQ(MDP_INTF1_TEAR_INTR, 2) |
| "intf_2" | INTF_2 | 0x18f000 | 0x4bc | INTF_DSI | MSM_DSI_CONTROLLER_1 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 28) | IRQ(MDP_SSPP_TOP0_INTR, 29) | IRQ(MDP_INTF2_TEAR_INTR, 2) |
| "intf_3" | INTF_3 | 0x190000 | 0x4bc | INTF_DP | MSM_DP_CONTROLLER_0 | 24 | IRQ(MDP_SSPP_TOP0_INTR, 30) | IRQ(MDP_SSPP_TOP0_INTR, 31) |  |

- `kaanapali_perf_data` (dpu_perf_cfg): {max_bw_low=21400000, max_bw_high=30200000, min_core_ib=2500000, min_llcc_ib=0, min_dram_ib=800000, min_prefill_lines=35, danger_lut_tbl={0x0ffff, 0x0ffff, 0x0}, safe_lut_tbl={0xff00, 0xff00, 0xffff}, qos_lut_tbl={{nentry=count(kaanapali_qos_linear), entries=kaanapali_qos_linear}, {nentry=count(kaanapali_qos_macrotile), entries=kaanapali_qos_macrotile}, {nentry=count(sc7180_qos_nrt), entries=sc7180_qos_nrt}}, cdp_cfg={{rd_enable=1, wr_enable=1}, {rd_enable=1, wr_enable=0}}, clk_inefficiency_factor=105, bw_inefficiency_factor=120}
- `kaanapali_mdss_ver` (dpu_mdss_version): {core_major_ver=13, core_minor_ver=0}
- Top-level `dpu_kaanapali_cfg`: {mdss_ver=&kaanapali_mdss_ver, caps=&kaanapali_dpu_caps, mdp=&kaanapali_mdp, cdm=&dpu_cdm_13_x, ctl=kaanapali_ctl, sspp=kaanapali_sspp, mixer=kaanapali_lm, dspp=kaanapali_dspp, pingpong=kaanapali_pp, dsc=kaanapali_dsc, merge_3d=kaanapali_merge_3d, wb=kaanapali_wb, cwb=kaanapali_cwb, intf=kaanapali_intf, vbif=&sm8650_vbif, perf=&kaanapali_perf_data}

