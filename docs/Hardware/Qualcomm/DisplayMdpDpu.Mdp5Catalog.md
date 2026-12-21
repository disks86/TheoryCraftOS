# Qualcomm display: MDP5 per-SoC configuration

Generated from Linux `drivers/gpu/drm/msm/disp/mdp5/mdp5_cfg.c` (commit 21eda3ea). MDP5 is chosen when MDP_HW_VERSION
(MDP base + 0x0) reads major 1; the minor field selects the row of the revision table below. Block `base` values are
byte offsets from the MDP5 register region (the `mdp_phys` region; on MSM8974 it starts at MDSS + 0x100, 0xfd900100,
see the main document). In flag lists `/` stands for a bitwise OR. `smp.clients[PIPE]` is the first SMP client id of a pipe (Y; Cr = +1, Cb = +2).
`smp.reserved[client]` is the number of MMBs reserved for that client; `reserved_state` is the bitmap of MMBs that are
never handed out. `intf.connect[n]` is the interface type wired to INTFn. `perf` holds the bandwidth and clock
inefficiency factors in percent.

## Revision table

| MDP_HW_VERSION minor | Configuration |
|---|---|
| 1 | msm8x26_config |
| 2 | msm8x74_config |
| 3 | apq8084_config |
| 6 | msm8x16_config |
| 8 | msm8x36_config |
| 9 | msm8x94_config |
| 7 | msm8x96_config |
| 11 | msm8x76_config |
| 12 | msm8952_config |
| 14 | msm8937_config |
| 15 | msm8917_config |
| 16 | msm8x53_config |

## msm8x26_config (minor 1)

| Field | Value |
|---|---|
| name | "msm8x26" |
| mdp.count | 1 |
| mdp.caps | MDP_CAP_SMP / 0 |
| smp.mmb_count | 7 |
| smp.mmb_size | 4096 |
| smp.clients[SSPP_VIG0] | 1 |
| smp.clients[SSPP_DMA0] | 4 |
| smp.clients[SSPP_RGB0] | 7 |
| ctl.count | 2 |
| ctl.base | 0x00500, 0x00600 |
| ctl.flush_hw_mask | 0x0003ffff |
| pipe_vig.count | 1 |
| pipe_vig.base | 0x01100 |
| pipe_vig.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP / MDP_PIPE_CAP_SCALE / MDP_PIPE_CAP_CSC / 0 |
| pipe_rgb.count | 1 |
| pipe_rgb.base | 0x01d00 |
| pipe_rgb.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP / MDP_PIPE_CAP_SCALE / 0 |
| pipe_dma.count | 1 |
| pipe_dma.base | 0x02900 |
| pipe_dma.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP / 0 |
| lm.count | 2 |
| lm.base | 0x03100, 0x03d00 |
| lm.instances[0] | {id=0, pp=0, dspp=0, caps=MDP_LM_CAP_DISPLAY} |
| lm.instances[1] | {id=1, pp=-1, dspp=-1, caps=MDP_LM_CAP_WB} |
| lm.nb_stages | 2 |
| lm.max_width | 2048 |
| lm.max_height | 0xFFFF |
| dspp.count | 1 |
| dspp.base | 0x04500 |
| pp.count | 1 |
| pp.base | 0x21a00 |
| intf.base | 0x00000, 0x21200 |
| intf.connect[0] | INTF_DISABLED |
| intf.connect[1] | INTF_DSI |
| perf.ab_inefficiency | 100 |
| perf.ib_inefficiency | 200 |
| perf.clk_inefficiency | 125 |
| max_clk | 200000000 |

## msm8x74_config (minor 2)

| Field | Value |
|---|---|
| name | "msm8x74" |
| mdp.count | 1 |
| mdp.caps | MDP_CAP_SMP / 0 |
| smp.mmb_count | 22 |
| smp.mmb_size | 4096 |
| smp.clients[SSPP_VIG0] | 1 |
| smp.clients[SSPP_VIG1] | 4 |
| smp.clients[SSPP_VIG2] | 7 |
| smp.clients[SSPP_DMA0] | 10 |
| smp.clients[SSPP_DMA1] | 13 |
| smp.clients[SSPP_RGB0] | 16 |
| smp.clients[SSPP_RGB1] | 17 |
| smp.clients[SSPP_RGB2] | 18 |
| ctl.count | 5 |
| ctl.base | 0x00500, 0x00600, 0x00700, 0x00800, 0x00900 |
| ctl.flush_hw_mask | 0x0003ffff |
| pipe_vig.count | 3 |
| pipe_vig.base | 0x01100, 0x01500, 0x01900 |
| pipe_vig.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP / MDP_PIPE_CAP_SCALE / MDP_PIPE_CAP_CSC / MDP_PIPE_CAP_DECIMATION |
| pipe_rgb.count | 3 |
| pipe_rgb.base | 0x01d00, 0x02100, 0x02500 |
| pipe_rgb.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP / MDP_PIPE_CAP_SCALE / MDP_PIPE_CAP_DECIMATION |
| pipe_dma.count | 2 |
| pipe_dma.base | 0x02900, 0x02d00 |
| pipe_dma.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP |
| lm.count | 5 |
| lm.base | 0x03100, 0x03500, 0x03900, 0x03d00, 0x04100 |
| lm.instances[0] | {id=0, pp=0, dspp=0, caps=MDP_LM_CAP_DISPLAY} |
| lm.instances[1] | {id=1, pp=1, dspp=1, caps=MDP_LM_CAP_DISPLAY} |
| lm.instances[2] | {id=2, pp=2, dspp=2, caps=MDP_LM_CAP_DISPLAY} |
| lm.instances[3] | {id=3, pp=-1, dspp=-1, caps=MDP_LM_CAP_WB} |
| lm.instances[4] | {id=4, pp=-1, dspp=-1, caps=MDP_LM_CAP_WB} |
| lm.nb_stages | 5 |
| lm.max_width | 2048 |
| lm.max_height | 0xFFFF |
| dspp.count | 3 |
| dspp.base | 0x04500, 0x04900, 0x04d00 |
| ad.count | 2 |
| ad.base | 0x13000, 0x13200 |
| pp.count | 3 |
| pp.base | 0x12c00, 0x12d00, 0x12e00 |
| intf.base | 0x12400, 0x12600, 0x12800, 0x12a00 |
| intf.connect[0] | INTF_eDP |
| intf.connect[1] | INTF_DSI |
| intf.connect[2] | INTF_DSI |
| intf.connect[3] | INTF_HDMI |
| perf.ab_inefficiency | 200 |
| perf.ib_inefficiency | 120 |
| perf.clk_inefficiency | 125 |
| max_clk | 320000000 |

## apq8084_config (minor 3)

| Field | Value |
|---|---|
| name | "apq8084" |
| mdp.count | 1 |
| mdp.caps | MDP_CAP_SMP / MDP_CAP_SRC_SPLIT / 0 |
| smp.mmb_count | 44 |
| smp.mmb_size | 8192 |
| smp.clients[SSPP_VIG0] | 1 |
| smp.clients[SSPP_VIG1] | 4 |
| smp.clients[SSPP_VIG2] | 7 |
| smp.clients[SSPP_VIG3] | 19 |
| smp.clients[SSPP_DMA0] | 10 |
| smp.clients[SSPP_DMA1] | 13 |
| smp.clients[SSPP_RGB0] | 16 |
| smp.clients[SSPP_RGB1] | 17 |
| smp.clients[SSPP_RGB2] | 18 |
| smp.clients[SSPP_RGB3] | 22 |
| smp[3] | .reserved_state[0] = GENMASK(7, 0) |
| smp.reserved[16] | 2 |
| smp.reserved[17] | 2 |
| smp.reserved[18] | 2 |
| smp.reserved[22] | 2 |
| ctl.count | 5 |
| ctl.base | 0x00500, 0x00600, 0x00700, 0x00800, 0x00900 |
| ctl.flush_hw_mask | 0x003fffff |
| pipe_vig.count | 4 |
| pipe_vig.base | 0x01100, 0x01500, 0x01900, 0x01d00 |
| pipe_vig.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP / MDP_PIPE_CAP_SCALE / MDP_PIPE_CAP_CSC / MDP_PIPE_CAP_DECIMATION |
| pipe_rgb.count | 4 |
| pipe_rgb.base | 0x02100, 0x02500, 0x02900, 0x02d00 |
| pipe_rgb.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP / MDP_PIPE_CAP_SCALE / MDP_PIPE_CAP_DECIMATION |
| pipe_dma.count | 2 |
| pipe_dma.base | 0x03100, 0x03500 |
| pipe_dma.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP |
| lm.count | 6 |
| lm.base | 0x03900, 0x03d00, 0x04100, 0x04500, 0x04900, 0x04d00 |
| lm.instances[0] | {id=0, pp=0, dspp=0, caps=MDP_LM_CAP_DISPLAY / MDP_LM_CAP_PAIR} |
| lm.instances[1] | {id=1, pp=1, dspp=1, caps=MDP_LM_CAP_DISPLAY} |
| lm.instances[2] | {id=2, pp=2, dspp=2, caps=MDP_LM_CAP_DISPLAY / MDP_LM_CAP_PAIR} |
| lm.instances[3] | {id=3, pp=-1, dspp=-1, caps=MDP_LM_CAP_WB} |
| lm.instances[4] | {id=4, pp=-1, dspp=-1, caps=MDP_LM_CAP_WB} |
| lm.instances[5] | {id=5, pp=3, dspp=3, caps=MDP_LM_CAP_DISPLAY} |
| lm.nb_stages | 5 |
| lm.max_width | 2048 |
| lm.max_height | 0xFFFF |
| dspp.count | 4 |
| dspp.base | 0x05100, 0x05500, 0x05900, 0x05d00 |
| ad.count | 3 |
| ad.base | 0x13400, 0x13600, 0x13800 |
| pp.count | 4 |
| pp.base | 0x12e00, 0x12f00, 0x13000, 0x13100 |
| intf.base | 0x12400, 0x12600, 0x12800, 0x12a00, 0x12c00 |
| intf.connect[0] | INTF_eDP |
| intf.connect[1] | INTF_DSI |
| intf.connect[2] | INTF_DSI |
| intf.connect[3] | INTF_HDMI |
| perf.ab_inefficiency | 200 |
| perf.ib_inefficiency | 120 |
| perf.clk_inefficiency | 105 |
| max_clk | 320000000 |

## msm8x16_config (minor 6)

| Field | Value |
|---|---|
| name | "msm8x16" |
| mdp.count | 1 |
| mdp.base | 0x0 |
| mdp.caps | MDP_CAP_SMP / 0 |
| smp.mmb_count | 8 |
| smp.mmb_size | 8192 |
| smp.clients[SSPP_VIG0] | 1 |
| smp.clients[SSPP_DMA0] | 4 |
| smp.clients[SSPP_RGB0] | 7 |
| smp.clients[SSPP_RGB1] | 8 |
| ctl.count | 5 |
| ctl.base | 0x01000, 0x01200, 0x01400, 0x01600, 0x01800 |
| ctl.flush_hw_mask | 0x4003ffff |
| pipe_vig.count | 1 |
| pipe_vig.base | 0x04000 |
| pipe_vig.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP / MDP_PIPE_CAP_SCALE / MDP_PIPE_CAP_CSC / MDP_PIPE_CAP_DECIMATION |
| pipe_rgb.count | 2 |
| pipe_rgb.base | 0x14000, 0x16000 |
| pipe_rgb.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP / MDP_PIPE_CAP_DECIMATION |
| pipe_dma.count | 1 |
| pipe_dma.base | 0x24000 |
| pipe_dma.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP |
| lm.count | 2 |
| lm.base | 0x44000, 0x47000 |
| lm.instances[0] | {id=0, pp=0, dspp=0, caps=MDP_LM_CAP_DISPLAY} |
| lm.instances[1] | {id=3, pp=-1, dspp=-1, caps=MDP_LM_CAP_WB} |
| lm.nb_stages | 8 |
| lm.max_width | 2048 |
| lm.max_height | 0xFFFF |
| dspp.count | 1 |
| dspp.base | 0x54000 |
| intf.base | 0x00000, 0x6a800 |
| intf.connect[0] | INTF_DISABLED |
| intf.connect[1] | INTF_DSI |
| perf.ab_inefficiency | 100 |
| perf.ib_inefficiency | 200 |
| perf.clk_inefficiency | 105 |
| max_clk | 320000000 |

## msm8x36_config (minor 8)

| Field | Value |
|---|---|
| name | "msm8x36" |
| mdp.count | 1 |
| mdp.base | 0x0 |
| mdp.caps | MDP_CAP_SMP / 0 |
| smp.mmb_count | 8 |
| smp.mmb_size | 10240 |
| smp.clients[SSPP_VIG0] | 1 |
| smp.clients[SSPP_DMA0] | 4 |
| smp.clients[SSPP_RGB0] | 7 |
| smp.clients[SSPP_RGB1] | 8 |
| ctl.count | 3 |
| ctl.base | 0x01000, 0x01200, 0x01400 |
| ctl.flush_hw_mask | 0x4003ffff |
| pipe_vig.count | 1 |
| pipe_vig.base | 0x04000 |
| pipe_vig.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP / MDP_PIPE_CAP_SCALE / MDP_PIPE_CAP_CSC / MDP_PIPE_CAP_DECIMATION |
| pipe_rgb.count | 2 |
| pipe_rgb.base | 0x14000, 0x16000 |
| pipe_rgb.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP / MDP_PIPE_CAP_DECIMATION |
| pipe_dma.count | 1 |
| pipe_dma.base | 0x24000 |
| pipe_dma.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP |
| lm.count | 2 |
| lm.base | 0x44000, 0x47000 |
| lm.instances[0] | {id=0, pp=0, dspp=0, caps=MDP_LM_CAP_DISPLAY} |
| lm.instances[1] | {id=1, pp=-1, dspp=-1, caps=MDP_LM_CAP_WB} |
| lm.nb_stages | 8 |
| lm.max_width | 2560 |
| lm.max_height | 0xFFFF |
| pp.count | 1 |
| pp.base | 0x70000 |
| ad.count | 1 |
| ad.base | 0x78000 |
| dspp.count | 1 |
| dspp.base | 0x54000 |
| intf.base | 0x00000, 0x6a800, 0x6b000 |
| intf.connect[0] | INTF_DISABLED |
| intf.connect[1] | INTF_DSI |
| intf.connect[2] | INTF_DSI |
| perf.ab_inefficiency | 100 |
| perf.ib_inefficiency | 200 |
| perf.clk_inefficiency | 105 |
| max_clk | 366670000 |

## msm8x94_config (minor 9)

| Field | Value |
|---|---|
| name | "msm8x94" |
| mdp.count | 1 |
| mdp.caps | MDP_CAP_SMP / MDP_CAP_SRC_SPLIT / 0 |
| smp.mmb_count | 44 |
| smp.mmb_size | 8192 |
| smp.clients[SSPP_VIG0] | 1 |
| smp.clients[SSPP_VIG1] | 4 |
| smp.clients[SSPP_VIG2] | 7 |
| smp.clients[SSPP_VIG3] | 19 |
| smp.clients[SSPP_DMA0] | 10 |
| smp.clients[SSPP_DMA1] | 13 |
| smp.clients[SSPP_RGB0] | 16 |
| smp.clients[SSPP_RGB1] | 17 |
| smp.clients[SSPP_RGB2] | 18 |
| smp.clients[SSPP_RGB3] | 22 |
| smp[3] | .reserved_state[0] = GENMASK(23, 0) |
| smp.reserved[1] | 1 |
| smp.reserved[4] | 1 |
| smp.reserved[7] | 1 |
| smp.reserved[19] | 1 |
| smp.reserved[16] | 5 |
| smp.reserved[17] | 5 |
| smp.reserved[18] | 5 |
| smp.reserved[22] | 5 |
| ctl.count | 5 |
| ctl.base | 0x01000, 0x01200, 0x01400, 0x01600, 0x01800 |
| ctl.flush_hw_mask | 0xf0ffffff |
| pipe_vig.count | 4 |
| pipe_vig.base | 0x04000, 0x06000, 0x08000, 0x0a000 |
| pipe_vig.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP / MDP_PIPE_CAP_SCALE / MDP_PIPE_CAP_CSC / MDP_PIPE_CAP_DECIMATION |
| pipe_rgb.count | 4 |
| pipe_rgb.base | 0x14000, 0x16000, 0x18000, 0x1a000 |
| pipe_rgb.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP / MDP_PIPE_CAP_SCALE / MDP_PIPE_CAP_DECIMATION |
| pipe_dma.count | 2 |
| pipe_dma.base | 0x24000, 0x26000 |
| pipe_dma.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP |
| lm.count | 6 |
| lm.base | 0x44000, 0x45000, 0x46000, 0x47000, 0x48000, 0x49000 |
| lm.instances[0] | {id=0, pp=0, dspp=0, caps=MDP_LM_CAP_DISPLAY / MDP_LM_CAP_PAIR} |
| lm.instances[1] | {id=1, pp=1, dspp=1, caps=MDP_LM_CAP_DISPLAY} |
| lm.instances[2] | {id=2, pp=2, dspp=2, caps=MDP_LM_CAP_DISPLAY / MDP_LM_CAP_PAIR} |
| lm.instances[3] | {id=3, pp=-1, dspp=-1, caps=MDP_LM_CAP_WB} |
| lm.instances[4] | {id=4, pp=-1, dspp=-1, caps=MDP_LM_CAP_WB} |
| lm.instances[5] | {id=5, pp=3, dspp=3, caps=MDP_LM_CAP_DISPLAY} |
| lm.nb_stages | 8 |
| lm.max_width | 2048 |
| lm.max_height | 0xFFFF |
| dspp.count | 4 |
| dspp.base | 0x54000, 0x56000, 0x58000, 0x5a000 |
| ad.count | 3 |
| ad.base | 0x78000, 0x78800, 0x79000 |
| pp.count | 4 |
| pp.base | 0x70000, 0x70800, 0x71000, 0x71800 |
| intf.base | 0x6a000, 0x6a800, 0x6b000, 0x6b800, 0x6c000 |
| intf.connect[0] | INTF_DISABLED |
| intf.connect[1] | INTF_DSI |
| intf.connect[2] | INTF_DSI |
| intf.connect[3] | INTF_HDMI |
| perf.ab_inefficiency | 100 |
| perf.ib_inefficiency | 100 |
| perf.clk_inefficiency | 105 |
| max_clk | 400000000 |

## msm8x96_config (minor 7)

| Field | Value |
|---|---|
| name | "msm8x96" |
| mdp.count | 1 |
| mdp.caps | MDP_CAP_DSC / MDP_CAP_CDM / MDP_CAP_SRC_SPLIT / 0 |
| ctl.count | 5 |
| ctl.base | 0x01000, 0x01200, 0x01400, 0x01600, 0x01800 |
| ctl.flush_hw_mask | 0xf4ffffff |
| pipe_vig.count | 4 |
| pipe_vig.base | 0x04000, 0x06000, 0x08000, 0x0a000 |
| pipe_vig.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP / MDP_PIPE_CAP_SCALE / MDP_PIPE_CAP_CSC / MDP_PIPE_CAP_DECIMATION / MDP_PIPE_CAP_SW_PIX_EXT / 0 |
| pipe_rgb.count | 4 |
| pipe_rgb.base | 0x14000, 0x16000, 0x18000, 0x1a000 |
| pipe_rgb.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP / MDP_PIPE_CAP_SCALE / MDP_PIPE_CAP_DECIMATION / MDP_PIPE_CAP_SW_PIX_EXT / 0 |
| pipe_dma.count | 2 |
| pipe_dma.base | 0x24000, 0x26000 |
| pipe_dma.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP / MDP_PIPE_CAP_SW_PIX_EXT / 0 |
| pipe_cursor.count | 2 |
| pipe_cursor.base | 0x34000, 0x36000 |
| pipe_cursor.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP / MDP_PIPE_CAP_SW_PIX_EXT / MDP_PIPE_CAP_CURSOR / 0 |
| lm.count | 6 |
| lm.base | 0x44000, 0x45000, 0x46000, 0x47000, 0x48000, 0x49000 |
| lm.instances[0] | {id=0, pp=0, dspp=0, caps=MDP_LM_CAP_DISPLAY / MDP_LM_CAP_PAIR} |
| lm.instances[1] | {id=1, pp=1, dspp=1, caps=MDP_LM_CAP_DISPLAY} |
| lm.instances[2] | {id=2, pp=2, dspp=-1, caps=MDP_LM_CAP_DISPLAY / MDP_LM_CAP_PAIR} |
| lm.instances[3] | {id=3, pp=-1, dspp=-1, caps=MDP_LM_CAP_WB} |
| lm.instances[4] | {id=4, pp=-1, dspp=-1, caps=MDP_LM_CAP_WB} |
| lm.instances[5] | {id=5, pp=3, dspp=-1, caps=MDP_LM_CAP_DISPLAY} |
| lm.nb_stages | 8 |
| lm.max_width | 2560 |
| lm.max_height | 0xFFFF |
| dspp.count | 2 |
| dspp.base | 0x54000, 0x56000 |
| ad.count | 3 |
| ad.base | 0x78000, 0x78800, 0x79000 |
| pp.count | 4 |
| pp.base | 0x70000, 0x70800, 0x71000, 0x71800 |
| cdm.count | 1 |
| cdm.base | 0x79200 |
| dsc.count | 2 |
| dsc.base | 0x80000, 0x80400 |
| intf.base | 0x6a000, 0x6a800, 0x6b000, 0x6b800, 0x6c000 |
| intf.connect[0] | INTF_DISABLED |
| intf.connect[1] | INTF_DSI |
| intf.connect[2] | INTF_DSI |
| intf.connect[3] | INTF_HDMI |
| perf.ab_inefficiency | 100 |
| perf.ib_inefficiency | 200 |
| perf.clk_inefficiency | 105 |
| max_clk | 412500000 |

## msm8x76_config (minor 11)

| Field | Value |
|---|---|
| name | "msm8x76" |
| mdp.count | 1 |
| mdp.caps | MDP_CAP_SMP / MDP_CAP_DSC / MDP_CAP_SRC_SPLIT / 0 |
| ctl.count | 3 |
| ctl.base | 0x01000, 0x01200, 0x01400 |
| ctl.flush_hw_mask | 0xffffffff |
| smp.mmb_count | 10 |
| smp.mmb_size | 10240 |
| smp.clients[SSPP_VIG0] | 1 |
| smp.clients[SSPP_VIG1] | 9 |
| smp.clients[SSPP_DMA0] | 4 |
| smp.clients[SSPP_RGB0] | 7 |
| smp.clients[SSPP_RGB1] | 8 |
| pipe_vig.count | 2 |
| pipe_vig.base | 0x04000, 0x06000 |
| pipe_vig.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP / MDP_PIPE_CAP_SCALE / MDP_PIPE_CAP_CSC / MDP_PIPE_CAP_DECIMATION / MDP_PIPE_CAP_SW_PIX_EXT / 0 |
| pipe_rgb.count | 2 |
| pipe_rgb.base | 0x14000, 0x16000 |
| pipe_rgb.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP / MDP_PIPE_CAP_DECIMATION / MDP_PIPE_CAP_SW_PIX_EXT / 0 |
| pipe_dma.count | 1 |
| pipe_dma.base | 0x24000 |
| pipe_dma.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP / MDP_PIPE_CAP_SW_PIX_EXT / 0 |
| lm.count | 2 |
| lm.base | 0x44000, 0x45000 |
| lm.instances[0] | {id=0, pp=0, dspp=0, caps=MDP_LM_CAP_DISPLAY} |
| lm.instances[1] | {id=1, pp=-1, dspp=-1, caps=MDP_LM_CAP_WB} |
| lm.nb_stages | 8 |
| lm.max_width | 2560 |
| lm.max_height | 0xFFFF |
| dspp.count | 1 |
| dspp.base | 0x54000 |
| pp.count | 3 |
| pp.base | 0x70000, 0x70800, 0x72000 |
| dsc.count | 2 |
| dsc.base | 0x80000, 0x80400 |
| intf.base | 0x6a000, 0x6a800, 0x6b000 |
| intf.connect[0] | INTF_DISABLED |
| intf.connect[1] | INTF_DSI |
| intf.connect[2] | INTF_DSI |
| max_clk | 360000000 |

## msm8952_config (minor 12)

| Field | Value |
|---|---|
| name | "msm8952" |
| mdp.count | 1 |
| mdp.base | 0x0 |
| mdp.caps | MDP_CAP_SMP / 0 |
| smp.mmb_count | 8 |
| smp.mmb_size | 8192 |
| smp.clients[SSPP_VIG0] | 1 |
| smp.clients[SSPP_DMA0] | 4 |
| smp.clients[SSPP_RGB0] | 7 |
| smp.clients[SSPP_RGB1] | 8 |
| ctl.count | 3 |
| ctl.base | 0x01000, 0x01200, 0x01400 |
| ctl.flush_hw_mask | 0xffffffff |
| pipe_vig.count | 1 |
| pipe_vig.base | 0x04000 |
| pipe_vig.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP / MDP_PIPE_CAP_SCALE / MDP_PIPE_CAP_CSC / MDP_PIPE_CAP_DECIMATION |
| pipe_rgb.count | 2 |
| pipe_rgb.base | 0x14000, 0x16000 |
| pipe_rgb.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP / MDP_PIPE_CAP_DECIMATION |
| pipe_dma.count | 1 |
| pipe_dma.base | 0x24000 |
| pipe_dma.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP |
| lm.count | 2 |
| lm.base | 0x44000, 0x47000 |
| lm.instances[0] | {id=0, pp=0, dspp=0, caps=MDP_LM_CAP_DISPLAY} |
| lm.instances[1] | {id=3, pp=-1, dspp=-1, caps=MDP_LM_CAP_WB} |
| lm.nb_stages | 8 |
| lm.max_width | 2048 |
| lm.max_height | 0xFFFF |
| dspp.count | 1 |
| dspp.base | 0x54000 |
| pp.count | 3 |
| pp.base | 0x70000, 0x70800, 0x72000 |
| intf.base | 0x00000, 0x6a800 |
| intf.connect[0] | INTF_DISABLED |
| intf.connect[1] | INTF_DSI |
| max_clk | 320000000 |

## msm8x53_config (minor 16)

| Field | Value |
|---|---|
| name | "msm8x53" |
| mdp.count | 1 |
| mdp.caps | MDP_CAP_CDM |
| ctl.count | 3 |
| ctl.base | 0x01000, 0x01200, 0x01400 |
| ctl.flush_hw_mask | 0xffffffff |
| pipe_vig.count | 1 |
| pipe_vig.base | 0x04000 |
| pipe_vig.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP / MDP_PIPE_CAP_SCALE / MDP_PIPE_CAP_CSC / MDP_PIPE_CAP_DECIMATION / MDP_PIPE_CAP_SW_PIX_EXT / 0 |
| pipe_rgb.count | 2 |
| pipe_rgb.base | 0x14000, 0x16000 |
| pipe_rgb.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP / MDP_PIPE_CAP_DECIMATION / MDP_PIPE_CAP_SW_PIX_EXT / 0 |
| pipe_dma.count | 1 |
| pipe_dma.base | 0x24000 |
| pipe_dma.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP / MDP_PIPE_CAP_SW_PIX_EXT / 0 |
| pipe_cursor.count | 1 |
| pipe_cursor.base | 0x34000 |
| pipe_cursor.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP / MDP_PIPE_CAP_SW_PIX_EXT / MDP_PIPE_CAP_CURSOR / 0 |
| lm.count | 3 |
| lm.base | 0x44000, 0x45000 |
| lm.instances[0] | {id=0, pp=0, dspp=0, caps=MDP_LM_CAP_DISPLAY / MDP_LM_CAP_PAIR} |
| lm.instances[1] | {id=1, pp=1, dspp=-1, caps=MDP_LM_CAP_DISPLAY} |
| lm.nb_stages | 5 |
| lm.max_width | 2048 |
| lm.max_height | 0xFFFF |
| dspp.count | 1 |
| dspp.base | 0x54000 |
| pp.count | 2 |
| pp.base | 0x70000, 0x70800 |
| cdm.count | 1 |
| cdm.base | 0x79200 |
| intf.base | 0x6a000, 0x6a800, 0x6b000 |
| intf.connect[0] | INTF_DISABLED |
| intf.connect[1] | INTF_DSI |
| intf.connect[2] | INTF_DSI |
| perf.ab_inefficiency | 100 |
| perf.ib_inefficiency | 200 |
| perf.clk_inefficiency | 105 |
| max_clk | 400000000 |

## msm8917_config (minor 15)

| Field | Value |
|---|---|
| name | "msm8917" |
| mdp.count | 1 |
| mdp.caps | MDP_CAP_CDM |
| ctl.count | 3 |
| ctl.base | 0x01000, 0x01200, 0x01400 |
| ctl.flush_hw_mask | 0xffffffff |
| pipe_vig.count | 1 |
| pipe_vig.base | 0x04000 |
| pipe_vig.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP / MDP_PIPE_CAP_SCALE / MDP_PIPE_CAP_CSC / MDP_PIPE_CAP_DECIMATION / MDP_PIPE_CAP_SW_PIX_EXT / 0 |
| pipe_rgb.count | 2 |
| pipe_rgb.base | 0x14000, 0x16000 |
| pipe_rgb.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP / MDP_PIPE_CAP_DECIMATION / MDP_PIPE_CAP_SW_PIX_EXT / 0 |
| pipe_dma.count | 1 |
| pipe_dma.base | 0x24000 |
| pipe_dma.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP / MDP_PIPE_CAP_SW_PIX_EXT / 0 |
| pipe_cursor.count | 1 |
| pipe_cursor.base | 0x34000 |
| pipe_cursor.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP / MDP_PIPE_CAP_SW_PIX_EXT / MDP_PIPE_CAP_CURSOR / 0 |
| lm.count | 2 |
| lm.base | 0x44000, 0x45000 |
| lm.instances[0] | {id=0, pp=0, dspp=0, caps=MDP_LM_CAP_DISPLAY} |
| lm.instances[1] | {id=1, pp=-1, dspp=-1, caps=MDP_LM_CAP_WB} |
| lm.nb_stages | 8 |
| lm.max_width | 2048 |
| lm.max_height | 0xFFFF |
| dspp.count | 1 |
| dspp.base | 0x54000 |
| pp.count | 1 |
| pp.base | 0x70000 |
| cdm.count | 1 |
| cdm.base | 0x79200 |
| intf.base | 0x6a000, 0x6a800 |
| intf.connect[0] | INTF_DISABLED |
| intf.connect[1] | INTF_DSI |
| max_clk | 320000000 |

## msm8937_config (minor 14)

| Field | Value |
|---|---|
| name | "msm8937" |
| mdp.count | 1 |
| mdp.caps | MDP_CAP_CDM |
| ctl.count | 3 |
| ctl.base | 0x01000, 0x01200, 0x01400 |
| ctl.flush_hw_mask | 0xffffffff |
| pipe_vig.count | 1 |
| pipe_vig.base | 0x04000 |
| pipe_vig.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP / MDP_PIPE_CAP_SCALE / MDP_PIPE_CAP_CSC / MDP_PIPE_CAP_DECIMATION / MDP_PIPE_CAP_SW_PIX_EXT / 0 |
| pipe_rgb.count | 2 |
| pipe_rgb.base | 0x14000, 0x16000 |
| pipe_rgb.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP / MDP_PIPE_CAP_DECIMATION / MDP_PIPE_CAP_SW_PIX_EXT / 0 |
| pipe_dma.count | 1 |
| pipe_dma.base | 0x24000 |
| pipe_dma.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP / MDP_PIPE_CAP_SW_PIX_EXT / 0 |
| pipe_cursor.count | 1 |
| pipe_cursor.base | 0x34000 |
| pipe_cursor.caps | MDP_PIPE_CAP_HFLIP / MDP_PIPE_CAP_VFLIP / MDP_PIPE_CAP_SW_PIX_EXT / MDP_PIPE_CAP_CURSOR / 0 |
| lm.count | 2 |
| lm.base | 0x44000, 0x45000 |
| lm.instances[0] | {id=0, pp=0, dspp=0, caps=MDP_LM_CAP_DISPLAY / MDP_LM_CAP_PAIR} |
| lm.instances[1] | {id=1, pp=1, dspp=-1, caps=MDP_LM_CAP_DISPLAY} |
| lm.nb_stages | 5 |
| lm.max_width | 2048 |
| lm.max_height | 0xFFFF |
| dspp.count | 1 |
| dspp.base | 0x54000 |
| pp.count | 2 |
| pp.base | 0x70000, 0x70800 |
| cdm.count | 1 |
| cdm.base | 0x79200 |
| intf.base | 0x00000, 0x6a800, 0x6b000 |
| intf.connect[0] | INTF_DISABLED |
| intf.connect[1] | INTF_DSI |
| intf.connect[2] | INTF_DSI |
| max_clk | 320000000 |

