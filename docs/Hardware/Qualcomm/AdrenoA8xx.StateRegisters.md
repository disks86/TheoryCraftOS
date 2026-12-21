# Adreno A8xx: 3D pipeline state registers (0x8000-0xffff)

Generated from the Mesa register database (`src/freedreno/registers/adreno/a6xx.xml`, Mesa commit 3a97c266)
by selecting every register and bit field whose `variants` range includes A8XX. Companion of
[AdrenoA8xx.md](AdrenoA8xx.md). Conventions are those of [AdrenoA8xx.Registers.md](AdrenoA8xx.Registers.md).

These are the context ("state") registers written from command streams with `CP_TYPE4_PKT`, `CP_CONTEXT_REG_BUNCH`
and draw-state groups. On A8xx most of them exist once per pipe (BR and BV); a command stream reaches the bank of
the pipe executing it, so the command-stream writer does not select banks itself (see `CP_THREAD_CONTROL`).

### 0x08000-0x087ff: GRAS (rasterizer)

| Offset (dwords) | Register | Bits | Usage | Fields (bit range, name, type) |
|---|---|---|---|---|
| 0x08080 | GRAS_CL_INTERP_CNTL | 32 | draw | `0` IJ_PERSP_PIXEL : boolean<br>`1` IJ_PERSP_CENTROID : boolean<br>`2` IJ_PERSP_SAMPLE : boolean<br>`3` IJ_LINEAR_PIXEL : boolean<br>`4` IJ_LINEAR_CENTROID : boolean<br>`5` IJ_LINEAR_SAMPLE : boolean<br>`9:6` COORD_MASK : hex<br>`10` FACENESS : boolean<br>`11` CENTERRHW : boolean |
| 0x08086 | GRAS_SU_DEPTH_CNTL | 32 | draw | `0` Z_TEST_ENABLE : boolean |
| 0x08087 | GRAS_SU_STENCIL_CNTL | 32 | draw | `0` STENCIL_ENABLE : boolean |
| 0x08088 | GRAS_SU_RENDER_CNTL | 32 | draw | `7` FS_DISABLE : boolean |
| 0x08089 | GRAS_SU_DEPTH_PLANE_CNTL | 32 | draw | `1:0` Z_MODE : a6xx_ztest_mode |
| 0x0808a | GRAS_SU_POLY_OFFSET_SCALE | 32 | draw | value : float |
| 0x0808b | GRAS_SU_POLY_OFFSET_OFFSET | 32 | draw | value : float |
| 0x0808c | GRAS_SU_POLY_OFFSET_OFFSET_CLAMP | 32 | draw | value : float |
| 0x0808d | GRAS_SU_DEPTH_BUFFER_INFO | 32 | draw | `2:0` DEPTH_FORMAT : a6xx_depth_format<br>`3` READ_ONLY : boolean |
| 0x0808e | GRAS_QUALITY_BUFFER_INFO | 32 | draw | `0` LAYERED : boolean<br>`2:1` TILE_MODE : a6xx_tile_mode<br>`5:4` QUALITY_BUFFER_SHIFT_X : uint<br>`7:6` QUALITY_BUFFER_SHIFT_Y : uint |
| 0x0808f | GRAS_QUALITY_BUFFER_DIMENSION | 32 | draw | `15:0` WIDTH : uint<br>`31:16` HEIGHT : uint |
| 0x08090 | GRAS_QUALITY_BUFFER_BASE | 64 | draw | value : waddress |
| 0x08092 | GRAS_QUALITY_BUFFER_PITCH | 32 | draw | `7:0` PITCH : uint (shr 6)<br>`28:10` ARRAY_PITCH : uint (shr 6) |
| 0x0809a | GRAS_SU_PATH_RENDERING_CNTL | 32 |  | `0` UNK0 : boolean<br>`1` LINELENGTHEN : boolean |
| 0x080c0 + i*0x2, i<16 | GRAS_CL_VIEWPORT_ZCLAMP[i].MIN | 32 | draw | value : float |
| 0x080c1 + i*0x2, i<16 | GRAS_CL_VIEWPORT_ZCLAMP[i].MAX | 32 | draw | value : float |
| 0x08101 | GRAS_LRZ_CB_CNTL | 32 | draw | `31:8` DOUBLE_BUFFER_PITCH (shr 8) |
| 0x08102 | GRAS_LRZ_PS_INPUT_CNTL | 32 | draw | `0` SAMPLEID : boolean<br>`2:1` FRAGCOORDSAMPLEMODE : a6xx_fragcoord_sample_mode |
| 0x08103 | GRAS_LRZ_MRT_BUFFER_INFO_0 | 32 | draw | `7:0` COLOR_FORMAT : a6xx_format |
| 0x08104 | GRAS_LRZ_BUFFER_BASE | 64 | draw | value : waddress |
| 0x08106 | GRAS_LRZ_FAST_CLEAR_BUFFER_BASE | 64 | resolve | value : waddress |
| 0x08108 | GRAS_LRZ_BUFFER_PITCH | 32 | draw | `7:0` PITCH : uint (shr 6)<br>`28:10` ARRAY_PITCH : uint (shr 8) |
| 0x08109 | GRAS_LRZ_PS_SAMPLEFREQ_CNTL | 32 | draw | `0` PER_SAMP_MODE : boolean |
| 0x0810a | GRAS_LRZ_VIEW_INFO | 32 | cmd | `10:0` BASE_LAYER : uint<br>`26:16` LAYER_COUNT : uint<br>`31:28` BASE_MIP_LEVEL : uint |
| 0x0810b | GRAS_LRZ_CNTL2 | 32 | draw | `0` DISABLE_ON_WRONG_DIR : boolean<br>`1` FC_ENABLE : boolean |
| 0x0810c | GRAS_LRZ_COLOR_COMP_MASK | 32 |  | `3:0` MRT0<br>`7:4` MRT1<br>`11:8` MRT2<br>`15:12` MRT3<br>`19:16` MRT4<br>`23:20` MRT5<br>`27:24` MRT6<br>`31:28` MRT7 |
| 0x0810d | GRAS_LRZ_DEPTH_CLEAR | 32 |  | value : float |
| 0x0810e | GRAS_LRZ_BUFFER_STRIDE | 32 | draw |  |
| 0x0810f | GRAS_LRZ_DEPTH_BUFFER_INFO | 32 | draw | `2:0` DEPTH_FORMAT : a6xx_depth_format<br>`3` READ_ONLY : boolean |
| 0x08110 | GRAS_LRZ_BUFFER_SLICE_PITCH | 32 |  | value : uint |
| 0x08130 + i*0x1, i<2 | GRAS_LRZ_QUALITY_LOOKUP_TABLE[i] | 32 |  |  |
| 0x08200 | GRAS_CL_CNTL | 32 | draw | `0` CLIP_DISABLE : boolean<br>`1` ZNEAR_CLIP_DISABLE : boolean<br>`2` ZFAR_CLIP_DISABLE : boolean<br>`5` Z_CLAMP_ENABLE : boolean<br>`6` ZERO_GB_SCALE_Z : boolean<br>`7` VP_CLIP_CODE_IGNORE : boolean<br>`8` VP_XFORM_DISABLE : boolean<br>`9` PERSP_DIVISION_DISABLE : boolean |
| 0x08201 | GRAS_CL_VS_CLIP_CULL_DISTANCE | 32 | draw | `7:0` CLIP_MASK<br>`15:8` CULL_MASK |
| 0x08202 | GRAS_CL_DS_CLIP_CULL_DISTANCE | 32 | draw | `7:0` CLIP_MASK<br>`15:8` CULL_MASK |
| 0x08203 | GRAS_CL_GS_CLIP_CULL_DISTANCE | 32 | draw | `7:0` CLIP_MASK<br>`15:8` CULL_MASK |
| 0x08204 | GRAS_CL_ARRAY_SIZE | 32 | draw | value : uint |
| 0x08205 | GRAS_CL_GUARDBAND_CLIP_ADJ | 32 | draw | `8:0` HORZ : uint<br>`18:10` VERT : uint |
| 0x08206 | GRAS_BIN_FOVEAT | 32 | cmd | `6` BINSCALEEN : boolean<br>`7` FDM_OFFSET_EN : boolean<br>`9:8` XSCALE_0 : a7xx_bin_scale<br>`11:10` YSCALE_0 : a7xx_bin_scale<br>`13:12` XSCALE_1 : a7xx_bin_scale<br>`15:14` YSCALE_1 : a7xx_bin_scale<br>`17:16` XSCALE_2 : a7xx_bin_scale<br>`19:18` YSCALE_2 : a7xx_bin_scale<br>`21:20` XSCALE_3 : a7xx_bin_scale<br>`23:22` YSCALE_3 : a7xx_bin_scale<br>`25:24` XSCALE_4 : a7xx_bin_scale<br>`27:26` YSCALE_4 : a7xx_bin_scale<br>`29:28` XSCALE_5 : a7xx_bin_scale<br>`31:30` YSCALE_5 : a7xx_bin_scale |
| 0x08207 | GRAS_ROTATION_CNTL | 32 | cmd |  |
| 0x08208 | GRAS_VRS_CONFIG | 32 | draw | `0` PIPELINE_FSR_ENABLE : boolean<br>`2:1` FRAG_SIZE_X : uint<br>`4:3` FRAG_SIZE_Y : uint<br>`7:5` COMBINER_OP_1 : a6xx_fsr_combiner<br>`10:8` COMBINER_OP_2 : a6xx_fsr_combiner<br>`12:11` COMBINER_CLAMP_MODE : a6xx_fsr_combiner_clamp_mode<br>`13` ATTACHMENT_FSR_ENABLE : boolean<br>`20` PRIMITIVE_FSR_ENABLE : boolean |
| 0x08209 | GRAS_SU_CNTL | 32 | draw | `0` CULL_FRONT : boolean<br>`1` CULL_BACK : boolean<br>`2` FRONT_CW : boolean<br>`10:3` LINEHALFWIDTH : fixed (radix 2)<br>`11` POLY_OFFSET : boolean<br>`12` UNK12<br>`13` LINE_MODE : a5xx_line_mode<br>`16:15` UNK15<br>`17` MULTIVIEW_ENABLE : boolean |
| 0x0820a | GRAS_SU_POINT_MINMAX | 32 | draw | `15:0` MIN : ufixed (radix 4)<br>`31:16` MAX : ufixed (radix 4) |
| 0x0820b | GRAS_SU_POINT_SIZE | 32 | draw | value : fixed |
| 0x0820c | GRAS_SU_STEREO_CNTL | 32 | draw | `0` RENDERTARGETINDEXINCR : boolean<br>`1` VIEWPORTINDEXINCR : boolean |
| 0x0820d | GRAS_SU_CONSERVATIVE_RAS_CNTL | 32 | cmd | `0` CONSERVATIVERASEN : boolean<br>`2:1` SHIFTAMOUNT : a6xx_shift_amount<br>`3` INNERCONSERVATIVERASEN : boolean<br>`5:4` UNK4 |
| 0x0820e | GRAS_SU_VS_SIV_CNTL | 32 | draw | `0` WRITES_LAYER : boolean<br>`1` WRITES_VIEW : boolean |
| 0x0820f | GRAS_SU_GS_SIV_CNTL | 32 | draw | `0` WRITES_LAYER : boolean<br>`1` WRITES_VIEW : boolean |
| 0x08210 | GRAS_SU_DS_SIV_CNTL | 32 | draw | `0` WRITES_LAYER : boolean<br>`1` WRITES_VIEW : boolean |
| 0x08211 | GRAS_RAST_CNTL | 32 | draw | `1:0` MODE : a6xx_polygon_mode |
| 0x08212 | GRAS_LRZ_CNTL | 32 | draw | `0` ENABLE : boolean<br>`1` LRZ_WRITE : boolean<br>`2` GREATER : boolean<br>`4` Z_WRITE_ENABLE : boolean<br>`5` Z_BOUNDS_ENABLE : boolean<br>`7:6` DIR : a6xx_lrz_dir_status<br>`8` DIR_WRITE : boolean<br>`13:11` Z_FUNC : adreno_compare_func |
| 0x08213 | GRAS_MODE_CNTL | 32 | cmd |  |
| 0x08220 + i*0x1, i<6 | GRAS_BIN_FOVEAT_XY[i].OFFSET | 32 | cmd | `13:0` XOFFSET : uint<br>`29:16` YOFFSET : uint |
| 0x08228 + i*0x1, i<6 | GRAS_BIN_FOVEAT_XY_FDM[i].OFFSET | 32 | cmd | `13:0` XOFFSET : uint<br>`29:16` YOFFSET : uint |
| 0x08230 | GRAS_SC_CNTL | 32 | draw | `4:3` SINGLE_PRIM_MODE : a6xx_single_prim_mode<br>`5` RASTER_MODE : a6xx_raster_mode<br>`7:6` RASTER_DIRECTION : a6xx_raster_direction<br>`8` SEQUENCED_THREAD_DISTRIBUTION : a6xx_sequenced_thread_dist<br>`9` UNK9 : boolean<br>`11:10` ROTATION : uint<br>`12` EARLYVIZOUTEN : boolean |
| 0x08231 | GRAS_SC_BIN_CNTL | 32 | cmd | layout `a8xx_bin_cntl` (see "Shared bit layouts"), plus: `10` CONS_VIS_IN_BINNING : boolean<br>`14` FORCE_BI_DIR_LRZ_DISABLE : boolean<br>`15` FORCE_LRZ_DIS : boolean<br>`27` BIN_VRS_DIS : boolean |
| 0x08232 | GRAS_SC_RAS_MSAA_CNTL | 32 | draw | `1:0` SAMPLES : a3xx_msaa_samples<br>`2` UNK2<br>`3` UNK3 |
| 0x08233 | GRAS_SC_DEST_MSAA_CNTL | 32 | draw | `1:0` SAMPLES : a3xx_msaa_samples<br>`2` MSAA_DISABLE : boolean |
| 0x08234 | GRAS_SC_SCREEN_SCISSOR_CNTL | 32 | cmd | `0` SCISSOR_DISABLE : boolean |
| 0x08235 | GRAS_SC_WINDOW_SCISSOR_TL | 32 | draw | `13:0` X : uint<br>`29:16` Y : uint |
| 0x08236 | GRAS_SC_WINDOW_SCISSOR_BR | 32 | draw | `13:0` X : uint<br>`29:16` Y : uint |
| 0x08237 | GRAS_SC_MSAA_SAMPLE_POS_CNTL | 32 | draw | `0` UNK0<br>`1` LOCATION_ENABLE : boolean |
| 0x08238 | GRAS_SC_PROGRAMMABLE_MSAA_POS_0 | 32 | draw | layout `a6xx_programmable_msaa_pos` (see "Shared bit layouts") |
| 0x08239 | GRAS_SC_PROGRAMMABLE_MSAA_POS_1 | 32 | draw | layout `a6xx_programmable_msaa_pos` (see "Shared bit layouts") |
| 0x0823a | GRAS_SC_PROGRAMMABLE_MSAA_POS_2 | 32 | draw | layout `a6xx_programmable_msaa_pos` (see "Shared bit layouts") |
| 0x0823b | GRAS_SC_PROGRAMMABLE_MSAA_POS_3 | 32 | draw | layout `a6xx_programmable_msaa_pos` (see "Shared bit layouts") |
| 0x08240 + i*0x2, i<16 | GRAS_SC_SCREEN_SCISSOR[i].TL | 32 | draw | `15:0` X : uint<br>`31:16` Y : uint |
| 0x08241 + i*0x2, i<16 | GRAS_SC_SCREEN_SCISSOR[i].BR | 32 | draw | `15:0` X : uint<br>`31:16` Y : uint |
| 0x08270 + i*0x2, i<16 | GRAS_SC_VIEWPORT_SCISSOR[i].TL | 32 | draw | `15:0` X : uint<br>`31:16` Y : uint |
| 0x08271 + i*0x2, i<16 | GRAS_SC_VIEWPORT_SCISSOR[i].BR | 32 | draw | `15:0` X : uint<br>`31:16` Y : uint |
| 0x0829f | GRAS_SC_WINDOW_INV_SCISSOR_CNTL | 32 |  | `0` INCLUSION : boolean<br>`4` VP0_INV_SCISSOR_0_EN : boolean<br>`5` VP0_INV_SCISSOR_1_EN : boolean<br>`6` VP1_INV_SCISSOR_0_EN : boolean<br>`7` VP1_INV_SCISSOR_1_EN : boolean<br>`8` VP2_INV_SCISSOR_0_EN : boolean<br>`9` VP2_INV_SCISSOR_1_EN : boolean<br>`10` VP3_INV_SCISSOR_0_EN : boolean<br>`11` VP3_INV_SCISSOR_1_EN : boolean<br>`12` VP4_INV_SCISSOR_0_EN : boolean<br>`13` VP4_INV_SCISSOR_1_EN : boolean<br>`14` VP5_INV_SCISSOR_0_EN : boolean<br>`15` VP5_INV_SCISSOR_1_EN : boolean |
| 0x082a0 + i*0x4, i<6 | GRAS_SC_WINDOW_VP[i].INV_SCISSOR_0_TL | 32 |  | `15:0` X : uint<br>`31:16` Y : uint |
| 0x082a1 + i*0x4, i<6 | GRAS_SC_WINDOW_VP[i].INV_SCISSOR_0_BR | 32 |  | `15:0` X : uint<br>`31:16` Y : uint |
| 0x082a2 + i*0x4, i<6 | GRAS_SC_WINDOW_VP[i].INV_SCISSOR_1_TL | 32 |  | `15:0` X : uint<br>`31:16` Y : uint |
| 0x082a3 + i*0x4, i<6 | GRAS_SC_WINDOW_VP[i].INV_SCISSOR_1_BR | 32 |  | `15:0` X : uint<br>`31:16` Y : uint |
| 0x082d0 + i*0x6, i<16 | GRAS_CL_VIEWPORT[i].XOFFSET | 32 | draw | value : float |
| 0x082d1 + i*0x6, i<16 | GRAS_CL_VIEWPORT[i].XSCALE | 32 | draw | value : float |
| 0x082d2 + i*0x6, i<16 | GRAS_CL_VIEWPORT[i].YOFFSET | 32 | draw | value : float |
| 0x082d3 + i*0x6, i<16 | GRAS_CL_VIEWPORT[i].YSCALE | 32 | draw | value : float |
| 0x082d4 + i*0x6, i<16 | GRAS_CL_VIEWPORT[i].ZOFFSET | 32 | draw | value : float |
| 0x082d5 + i*0x6, i<16 | GRAS_CL_VIEWPORT[i].ZSCALE | 32 | draw | value : float |
| 0x08500 | GRAS_A2D_BLT_CNTL | 32 | blit | layout `a6xx_a2d_blt_cntl` (see "Shared bit layouts") |
| 0x08501 | GRAS_A2D_SRC_XMIN | 32 | blit | value : int |
| 0x08502 | GRAS_A2D_SRC_XMAX | 32 | blit | value : int |
| 0x08503 | GRAS_A2D_SRC_YMIN | 32 | blit | value : int |
| 0x08504 | GRAS_A2D_SRC_YMAX | 32 | blit | value : int |
| 0x08505 | GRAS_A2D_DEST_TL | 32 | blit | `13:0` X : uint<br>`29:16` Y : uint |
| 0x08506 | GRAS_A2D_DEST_BR | 32 | blit | `13:0` X : uint<br>`29:16` Y : uint |
| 0x08507 | GRAS_A2D_SCISSOR_TL | 32 | blit | `13:0` X : uint<br>`29:16` Y : uint |
| 0x08508 | GRAS_A2D_SCISSOR_BR | 32 | blit | `13:0` X : uint<br>`29:16` Y : uint |
| 0x08600 | GRAS_TSEFE_DBG_ECO_CNTL | 32 |  |  |
| 0x08610 + i*0x1, i<6 | GRAS_PERFCTR_TSEFE_SEL[i] | 32 |  |  |
| 0x08700 | GRAS_NC_MODE_CNTL | 32 |  |  |
| 0x08702 | GRAS_DBG_ECO_CNTL | 32 |  |  |
| 0x08710 + i*0x1, i<6 | GRAS_PERFCTR_TSE_SEL[i] | 32 |  |  |
| 0x08720 + i*0x1, i<4 | GRAS_PERFCTR_RAS_SEL[i] | 32 |  |  |
| 0x08730 + i*0x1, i<6 | GRAS_PERFCTR_LRZ_SEL[i] | 32 |  |  |

### 0x08800-0x08fff: RB (render backend)

| Offset (dwords) | Register | Bits | Usage | Fields (bit range, name, type) |
|---|---|---|---|---|
| 0x08800 | RB_CNTL | 32 | cmd | layout `a8xx_bin_cntl` (see "Shared bit layouts") |
| 0x08801 | RB_RENDER_CNTL | 32 | draw | `6` EARLYVIZOUTEN : boolean<br>`7` FS_DISABLE : boolean<br>`8` RASTER_MODE : a6xx_raster_mode<br>`10:9` RASTER_DIRECTION : a6xx_raster_direction<br>`11` CONSERVATIVERASEN : boolean<br>`12` INNERCONSERVATIVERASEN : boolean |
| 0x08802 | RB_RAS_MSAA_CNTL | 32 | draw | `1:0` SAMPLES : a3xx_msaa_samples<br>`2` UNK2<br>`3` UNK3 |
| 0x08803 | RB_DEST_MSAA_CNTL | 32 | draw | `1:0` SAMPLES : a3xx_msaa_samples<br>`2` MSAA_DISABLE : boolean |
| 0x08804 | RB_MSAA_SAMPLE_POS_CNTL | 32 | draw | `0` UNK0<br>`1` LOCATION_ENABLE : boolean |
| 0x08805 | RB_PROGRAMMABLE_MSAA_POS_0 | 32 | draw | layout `a6xx_programmable_msaa_pos` (see "Shared bit layouts") |
| 0x08806 | RB_PROGRAMMABLE_MSAA_POS_1 | 32 | draw | layout `a6xx_programmable_msaa_pos` (see "Shared bit layouts") |
| 0x08807 | RB_PROGRAMMABLE_MSAA_POS_2 | 32 | draw | layout `a6xx_programmable_msaa_pos` (see "Shared bit layouts") |
| 0x08808 | RB_PROGRAMMABLE_MSAA_POS_3 | 32 | draw | layout `a6xx_programmable_msaa_pos` (see "Shared bit layouts") |
| 0x08809 | RB_INTERP_CNTL | 32 | draw | `0` IJ_PERSP_PIXEL : boolean<br>`1` IJ_PERSP_CENTROID : boolean<br>`2` IJ_PERSP_SAMPLE : boolean<br>`3` IJ_LINEAR_PIXEL : boolean<br>`4` IJ_LINEAR_CENTROID : boolean<br>`5` IJ_LINEAR_SAMPLE : boolean<br>`9:6` COORD_MASK : hex<br>`10` INTERP_EN : boolean |
| 0x0880a | RB_PS_INPUT_CNTL | 32 | draw | `0` SAMPLEMASK : boolean<br>`1` POSTDEPTHCOVERAGE : boolean<br>`2` FACENESS : boolean<br>`3` SAMPLEID : boolean<br>`5:4` FRAGCOORDSAMPLEMODE : a6xx_fragcoord_sample_mode<br>`6` CENTERRHW : boolean<br>`7` LINELENGTHEN : boolean<br>`8` FOVEATION : boolean |
| 0x0880b | RB_PS_OUTPUT_CNTL | 32 | draw | `0` DUAL_COLOR_IN_ENABLE : boolean<br>`1` FRAG_WRITES_Z : boolean<br>`2` FRAG_WRITES_SAMPMASK : boolean<br>`3` FRAG_WRITES_STENCILREF : boolean |
| 0x0880c | RB_PS_MRT_CNTL | 32 | draw | `3:0` MRT : uint |
| 0x0880d | RB_PS_OUTPUT_MASK | 32 | draw | `3:0` RT0<br>`7:4` RT1<br>`11:8` RT2<br>`15:12` RT3<br>`19:16` RT4<br>`23:20` RT5<br>`27:24` RT6<br>`31:28` RT7 |
| 0x0880e | RB_DITHER_CNTL | 32 | cmd | `1:0` DITHER_MODE_MRT0 : adreno_rb_dither_mode<br>`3:2` DITHER_MODE_MRT1 : adreno_rb_dither_mode<br>`5:4` DITHER_MODE_MRT2 : adreno_rb_dither_mode<br>`7:6` DITHER_MODE_MRT3 : adreno_rb_dither_mode<br>`9:8` DITHER_MODE_MRT4 : adreno_rb_dither_mode<br>`11:10` DITHER_MODE_MRT5 : adreno_rb_dither_mode<br>`13:12` DITHER_MODE_MRT6 : adreno_rb_dither_mode<br>`15:14` DITHER_MODE_MRT7 : adreno_rb_dither_mode |
| 0x0880f | RB_SRGB_CNTL | 32 | draw | `0` SRGB_MRT0 : boolean<br>`1` SRGB_MRT1 : boolean<br>`2` SRGB_MRT2 : boolean<br>`3` SRGB_MRT3 : boolean<br>`4` SRGB_MRT4 : boolean<br>`5` SRGB_MRT5 : boolean<br>`6` SRGB_MRT6 : boolean<br>`7` SRGB_MRT7 : boolean |
| 0x08810 | RB_PS_SAMPLEFREQ_CNTL | 32 | draw | `0` PER_SAMP_MODE : boolean |
| 0x08811 | RB_MODE_CNTL | 32 | cmd |  |
| 0x08812 | RB_BUFFER_CNTL | 32 | draw | `0` Z_SYSMEM : boolean<br>`1` S_SYSMEM : boolean<br>`2` RT0_SYSMEM : boolean<br>`3` RT1_SYSMEM : boolean<br>`4` RT2_SYSMEM : boolean<br>`5` RT3_SYSMEM : boolean<br>`6` RT4_SYSMEM : boolean<br>`7` RT5_SYSMEM : boolean<br>`8` RT6_SYSMEM : boolean<br>`9` RT7_SYSMEM : boolean<br>`10` Z_FULL_IN_GMEM : boolean<br>`11` S_FULL_IN_GMEM : boolean<br>`12` RT0_FULL_IN_GMEM : boolean<br>`13` RT1_FULL_IN_GMEM : boolean<br>`14` RT2_FULL_IN_GMEM : boolean<br>`15` RT3_FULL_IN_GMEM : boolean<br>`16` RT4_FULL_IN_GMEM : boolean<br>`17` RT5_FULL_IN_GMEM : boolean<br>`18` RT6_FULL_IN_GMEM : boolean<br>`19` RT7_FULL_IN_GMEM : boolean |
| 0x08813 | RB_DEPTH_GMEM_DIMENSION | 32 |  | `14:0` WIDTH : uint<br>`30:16` HEIGHT : uint |
| 0x08814 | RB_STENCIL_GMEM_DIMENSION | 32 |  | `14:0` WIDTH : uint<br>`30:16` HEIGHT : uint |
| 0x08815 | RB_RESOLVE_GMEM_DIMENSION | 32 | resolve | `14:0` WIDTH : uint<br>`30:16` HEIGHT : uint |
| 0x08816 | RB_RESOLVE_CR_CNTL | 32 | resolve |  |
| 0x08818 | RB_UNKNOWN_8818 | 32 | cmd |  |
| 0x08819 | RB_UNKNOWN_8819 | 32 | cmd |  |
| 0x0881a | RB_UNKNOWN_881A | 32 | cmd |  |
| 0x0881b | RB_UNKNOWN_881B | 32 | cmd |  |
| 0x0881c | RB_UNKNOWN_881C | 32 | cmd |  |
| 0x0881d | RB_UNKNOWN_881D | 32 | cmd |  |
| 0x0881e | RB_UNKNOWN_881E | 32 | cmd |  |
| 0x0881f | RB_PS_CNTL | 32 | draw | `0` PIXLODENABLE : boolean<br>`1` LODPIXMASK : boolean |
| 0x08820 + i*0x8, i<8 | RB_MRT[i].CONTROL | 32 | draw | `0` COLOR_BLEND_EN : boolean<br>`1` ALPHA_BLEND_EN : boolean<br>`2` ROP_ENABLE : boolean<br>`6:3` ROP_CODE : a3xx_rop_code<br>`10:7` COMPONENT_ENABLE : hex |
| 0x08821 + i*0x8, i<8 | RB_MRT[i].BLEND_CONTROL | 32 | draw | `4:0` RGB_SRC_FACTOR : adreno_rb_blend_factor<br>`7:5` RGB_BLEND_OPCODE : a3xx_rb_blend_opcode<br>`12:8` RGB_DEST_FACTOR : adreno_rb_blend_factor<br>`20:16` ALPHA_SRC_FACTOR : adreno_rb_blend_factor<br>`23:21` ALPHA_BLEND_OPCODE : a3xx_rb_blend_opcode<br>`28:24` ALPHA_DEST_FACTOR : adreno_rb_blend_factor |
| 0x08822 + i*0x8, i<8 | RB_MRT[i].BUF_INFO | 32 | draw | `7:0` COLOR_FORMAT : a6xx_format<br>`9:8` COLOR_TILE_MODE : a6xx_tile_mode<br>`10` UNK10<br>`11` LOSSLESSCOMPEN : boolean<br>`14:13` COLOR_SWAP : a3xx_color_swap<br>`16` MUTABLEEN : boolean |
| 0x08823 + i*0x8, i<8 | RB_MRT[i].PITCH | 32 | draw | value : uint |
| 0x08824 + i*0x8, i<8 | RB_MRT[i].ARRAY_PITCH | 32 | draw | value : uint |
| 0x08825 + i*0x8, i<8 | RB_MRT[i].BASE | 64 | draw | value : waddress |
| 0x08827 + i*0x8, i<8 | RB_MRT[i].BASE_GMEM | 32 | draw |  |
| 0x08860 | RB_BLEND_CONSTANT_RED_FP32 | 32 | draw | value : float |
| 0x08861 | RB_BLEND_CONSTANT_GREEN_FP32 | 32 | draw | value : float |
| 0x08862 | RB_BLEND_CONSTANT_BLUE_FP32 | 32 | draw | value : float |
| 0x08863 | RB_BLEND_CONSTANT_ALPHA_FP32 | 32 | draw | value : float |
| 0x08864 | RB_ALPHA_TEST_CNTL | 32 | cmd | `7:0` ALPHA_REF : hex<br>`8` ALPHA_TEST : boolean<br>`11:9` ALPHA_TEST_FUNC : adreno_compare_func |
| 0x08865 | RB_BLEND_CNTL | 32 | draw | `7:0` BLEND_READS_DEST<br>`8` INDEPENDENT_BLEND : boolean<br>`9` DUAL_COLOR_IN_ENABLE : boolean<br>`10` ALPHA_TO_COVERAGE : boolean<br>`11` ALPHA_TO_ONE : boolean<br>`31:16` SAMPLE_MASK |
| 0x08866 | RB_LB_PARAM_LIMIT | 32 | draw | `2:0` PRIMALLOCTHRESHOLD : uint |
| 0x08870 | RB_DEPTH_PLANE_CNTL | 32 | draw | `1:0` Z_MODE : a6xx_ztest_mode |
| 0x08871 | RB_DEPTH_CNTL | 32 | draw | `0` Z_TEST_ENABLE : boolean<br>`1` Z_WRITE_ENABLE : boolean<br>`4:2` ZFUNC : adreno_compare_func<br>`5` Z_CLAMP_ENABLE : boolean<br>`6` Z_READ_ENABLE : boolean<br>`7` Z_BOUNDS_ENABLE : boolean<br>`8` O_DEPTH_01_CLAMP_EN : boolean |
| 0x08872 | RB_DEPTH_BUFFER_INFO | 32 | draw | `2:0` DEPTH_FORMAT : a6xx_depth_format<br>`3` READ_ONLY : boolean<br>`4:3` PRT<br>`6:5` TILEMODE : a6xx_tile_mode<br>`7` LOSSLESSCOMPEN : boolean |
| 0x08873 | RB_DEPTH_BUFFER_PITCH | 32 | draw | value : uint |
| 0x08874 | RB_DEPTH_BUFFER_ARRAY_PITCH | 32 | draw | value : uint |
| 0x08875 | RB_DEPTH_BUFFER_BASE | 64 | draw | value : waddress |
| 0x08877 | RB_DEPTH_GMEM_BASE | 32 | draw |  |
| 0x08878 | RB_DEPTH_BOUND_MIN | 32 | draw | value : float |
| 0x08879 | RB_DEPTH_BOUND_MAX | 32 | draw | value : float |
| 0x08880 | RB_STENCIL_CNTL | 32 | draw | `0` STENCIL_ENABLE : boolean<br>`1` STENCIL_ENABLE_BF : boolean<br>`2` STENCIL_READ : boolean<br>`10:8` FUNC : adreno_compare_func<br>`13:11` FAIL : adreno_stencil_op<br>`16:14` ZPASS : adreno_stencil_op<br>`19:17` ZFAIL : adreno_stencil_op<br>`22:20` FUNC_BF : adreno_compare_func<br>`25:23` FAIL_BF : adreno_stencil_op<br>`28:26` ZPASS_BF : adreno_stencil_op<br>`31:29` ZFAIL_BF : adreno_stencil_op |
| 0x08881 | RB_STENCIL_BUFFER_INFO | 32 | draw | `0` SEPARATE_STENCIL : boolean<br>`1` UNK1 : boolean<br>`3:2` TILEMODE : a6xx_tile_mode |
| 0x08882 | RB_STENCIL_BUFFER_PITCH | 32 | draw | value : uint |
| 0x08883 | RB_STENCIL_BUFFER_ARRAY_PITCH | 32 | draw | value : uint |
| 0x08884 | RB_STENCIL_BUFFER_BASE | 64 | draw | value : waddress |
| 0x08886 | RB_STENCIL_GMEM_BASE | 32 | draw |  |
| 0x08887 | RB_STENCIL_REF_CNTL | 32 | draw | `7:0` REF<br>`15:8` BFREF |
| 0x08888 | RB_STENCIL_MASK | 32 | draw | `7:0` MASK<br>`15:8` BFMASK |
| 0x08889 | RB_STENCIL_WRITE_MASK | 32 | draw | `7:0` WRMASK<br>`15:8` BFWRMASK |
| 0x08890 | RB_WINDOW_OFFSET | 32 | cmd | `13:0` X : uint<br>`29:16` Y : uint |
| 0x08891 | RB_SAMPLE_COUNTER_CNTL | 32 | cmd | `0` DISABLE : boolean<br>`1` COPY : boolean |
| 0x08898 | RB_LRZ_CNTL | 32 | draw | `0` ENABLE : boolean |
| 0x08899 | RB_LRZ_CNTL2 | 32 | cmd | `0` ENABLE_BIDIRECTIONAL_LRZ : boolean |
| 0x088af | RB_RESOLVE_GMEM_PARTITION | 32 | resolve |  |
| 0x088b0 + i*0x1, i<16 | RB_VIEWPORT_ZCLAMP_MIN[i] | 32 | draw | value : float |
| 0x088c0 + i*0x1, i<16 | RB_VIEWPORT_ZCLAMP_MAX[i] | 32 | draw | value : float |
| 0x088d0 | RB_RESOLVE_CNTL_0 | 32 | resolve | `1:0` YUV_PLANE_ID |
| 0x088d1 | RB_RESOLVE_CNTL_1 | 32 | resolve | `13:0` X : uint<br>`29:16` Y : uint |
| 0x088d2 | RB_RESOLVE_CNTL_2 | 32 | resolve | `13:0` X : uint<br>`29:16` Y : uint |
| 0x088d3 | RB_RESOLVE_CNTL_3 | 32 | resolve | `9:0` BINW : uint (shr 5)<br>`26:16` BINH : uint (shr 4) |
| 0x088d4 | RB_RESOLVE_WINDOW_OFFSET | 32 | resolve | `13:0` X : uint<br>`29:16` Y : uint |
| 0x088d5 | RB_RESOLVE_GMEM_BUFFER_INFO | 32 | resolve | `4:3` SAMPLES : a3xx_msaa_samples |
| 0x088d6 | RB_RESOLVE_GMEM_BUFFER_BASE | 32 | resolve |  |
| 0x088d7 | RB_RESOLVE_SYSTEM_BUFFER_INFO | 32 | resolve | `1:0` TILE_MODE : a6xx_tile_mode<br>`2` FLAGS : boolean<br>`4:3` SAMPLES : a3xx_msaa_samples<br>`6:5` COLOR_SWAP : a3xx_color_swap<br>`14:7` COLOR_FORMAT : a6xx_format<br>`15` UNK15 : boolean<br>`16` MUTABLEEN : boolean |
| 0x088d8 | RB_RESOLVE_SYSTEM_BUFFER_BASE | 64 | resolve | value : waddress |
| 0x088da | RB_RESOLVE_SYSTEM_BUFFER_PITCH | 32 | resolve | value : uint |
| 0x088db | RB_RESOLVE_SYSTEM_BUFFER_ARRAY_PITCH | 32 | resolve | value : uint |
| 0x088dc | RB_RESOLVE_SYSTEM_FLAG_BUFFER_BASE | 64 | resolve | value : waddress |
| 0x088de | RB_RESOLVE_SYSTEM_FLAG_BUFFER_PITCH | 32 | resolve | `10:0` PITCH : uint (shr 6)<br>`28:11` ARRAY_PITCH : uint (shr 7) |
| 0x088df | RB_RESOLVE_CLEAR_COLOR_DW0 | 32 | resolve |  |
| 0x088e0 | RB_RESOLVE_CLEAR_COLOR_DW1 | 32 | resolve |  |
| 0x088e1 | RB_RESOLVE_CLEAR_COLOR_DW2 | 32 | resolve |  |
| 0x088e2 | RB_RESOLVE_CLEAR_COLOR_DW3 | 32 | resolve |  |
| 0x088e3 | RB_RESOLVE_OPERATION | 32 | resolve | `1:0` TYPE : a6xx_blit_event_type<br>`2` SAMPLE_0 : boolean<br>`3` DEPTH : boolean<br>`7:4` CLEAR_MASK<br>`9:8` LAST<br>`15:12` BUFFER_ID |
| 0x088e4 | RB_CLEAR_TARGET | 32 | resolve | `0` CLEAR_MODE : a7xx_blit_clear_mode |
| 0x088e5 | RB_CCU_CACHE_CNTL | 32 | cmd | `13:0` COLOR_OFFSET : hex (shr 12)<br>`15:14` COLOR_CACHE_SIZE : a6xx_ccu_cache_size<br>`29:16` DEPTH_OFFSET : hex (shr 12)<br>`31:30` DEPTH_CACHE_SIZE : a6xx_ccu_cache_size |
| 0x088e6 | RB_RESOLVE_GMEM_BUFFER_CNTL | 32 | resolve | `0` FULL_IN_GMEM : boolean |
| 0x088f0 | RB_RESOLVE_CNTL_4 | 32 | resolve |  |
| 0x088f1 | RB_RESOLVE_CNTL_5 | 32 | resolve |  |
| 0x088f4 | RB_VRS_CONFIG | 32 | draw | `2` UNK2 : boolean<br>`4` PIPELINE_FSR_ENABLE : boolean<br>`5` ATTACHMENT_FSR_ENABLE : boolean<br>`18` PRIMITIVE_FSR_ENABLE : boolean |
| 0x088f5 | RB_BIN_FOVEAT | 32 | cmd | `6` BINSCALEEN : boolean |
| 0x08900 | RB_DEPTH_FLAG_BUFFER_BASE | 64 | draw | value : waddress |
| 0x08902 | RB_DEPTH_FLAG_BUFFER_PITCH | 32 | draw | `6:0` PITCH : uint (shr 6)<br>`10:8` UNK8<br>`27:11` ARRAY_PITCH : uint (shr 7) |
| 0x08903 + i*0x3, i<8 | RB_COLOR_FLAG_BUFFER[i].ADDR | 64 | draw | value : waddress |
| 0x08905 + i*0x3, i<8 | RB_COLOR_FLAG_BUFFER[i].PITCH | 32 | draw | `10:0` PITCH : uint (shr 6)<br>`28:11` ARRAY_PITCH : uint (shr 7) |
| 0x08927 | RB_SAMPLE_COUNTER_BASE | 64 | cmd | value : waddress |
| 0x08930 + i*0x1, i<8 | RB_MRT_GMEM_DIMENSION[i] | 32 |  | `14:0` WIDTH : uint<br>`30:16` HEIGHT : uint |
| 0x08950 + i*0x1, i<6 | RB_BIN_FOVEAT_XY[i].OFFSET | 32 | cmd | `13:0` XOFFSET : uint<br>`29:16` YOFFSET : uint |
| 0x08960 + i*0x1, i<6 | RB_BIN_FOVEAT_XY_FDM[i].OFFSET | 32 | cmd | `13:0` XOFFSET : uint<br>`29:16` YOFFSET : uint |
| 0x08c00 | RB_A2D_BLT_CNTL | 32 | blit | layout `a6xx_a2d_blt_cntl` (see "Shared bit layouts") |
| 0x08c01 | RB_A2D_PIXEL_CNTL | 32 | blit | `1:0` PIXEL_OP : a6xx_a2d_pixel_op<br>`10:6` COLOR_SRC_FACTOR : adreno_rb_blend_factor<br>`13:11` COLOR_BLEND_OP : a3xx_rb_blend_opcode<br>`18:14` COLOR_DST_FACTOR : adreno_rb_blend_factor<br>`23:19` ALPHA_SRC_FACTOR : adreno_rb_blend_factor<br>`26:24` ALPHA_BLEND_OP : a3xx_rb_blend_opcode<br>`31:27` ALPHA_DST_FACTOR : adreno_rb_blend_factor |
| 0x08c17 | RB_A2D_DEST_BUFFER_INFO | 32 | blit | `7:0` COLOR_FORMAT : a6xx_format<br>`9:8` TILE_MODE : a6xx_tile_mode<br>`11:10` COLOR_SWAP : a3xx_color_swap<br>`12` FLAGS : boolean<br>`13` SRGB : boolean<br>`15:14` SAMPLES : a3xx_msaa_samples<br>`17` MUTABLEEN : boolean |
| 0x08c18 | RB_A2D_DEST_BUFFER_BASE | 64 | blit | value : waddress |
| 0x08c1a | RB_A2D_DEST_BUFFER_PITCH | 32 | blit | value : uint |
| 0x08c1b | RB_A2D_DEST_BUFFER_BASE_1 | 64 | blit | value : waddress |
| 0x08c1d | RB_A2D_DEST_BUFFER_PITCH_1 | 32 | blit | value : uint |
| 0x08c1e | RB_A2D_DEST_BUFFER_BASE_2 | 64 | blit | value : waddress |
| 0x08c20 | RB_A2D_DEST_FLAG_BUFFER_BASE | 64 | blit | value : waddress |
| 0x08c22 | RB_A2D_DEST_FLAG_BUFFER_PITCH | 32 | blit | `10:0` PITCH : uint (shr 6)<br>`28:11` ARRAY_PITCH : uint (shr 7) |
| 0x08c23 | RB_A2D_DEST_FLAG_BUFFER_BASE_1 | 64 | blit | value : waddress |
| 0x08c25 | RB_A2D_DEST_FLAG_BUFFER_PITCH_1 | 32 | blit | value : uint |
| 0x08c2c | RB_A2D_CLEAR_COLOR_DW0 | 32 | blit |  |
| 0x08c2d | RB_A2D_CLEAR_COLOR_DW1 | 32 | blit |  |
| 0x08c2e | RB_A2D_CLEAR_COLOR_DW2 | 32 | blit |  |
| 0x08c2f | RB_A2D_CLEAR_COLOR_DW3 | 32 | blit |  |
| 0x08c34 | RB_A2D_DEST_BUFFER_ARRAY_PITCH | 32 | blit |  |
| 0x08e01 | RB_RBP_CNTL | 32 | cmd |  |
| 0x08e04 | RB_DBG_ECO_CNTL | 32 | cmd |  |
| 0x08e06 | RB_CCU_DBG_ECO_CNTL | 32 | cmd |  |
| 0x08e07 | RB_CCU_CNTL | 32 | cmd | `0` GMEM_FAST_CLEAR_DISABLE : boolean<br>`3:2` CONCURRENT_RESOLVE_MODE : a7xx_concurrent_resolve_mode<br>`6:5` CONCURRENT_UNRESOLVE_MODE : a7xx_concurrent_unresolve_mode |
| 0x08e08 | RB_CCU_NC_MODE_CNTL | 32 |  |  |
| 0x08e09 | RB_GC_GMEM_PROTECT | 32 |  |  |
| 0x08e0a | RB_LPAC_GMEM_PROTECT | 32 |  |  |
| 0x08e10 + i*0x1, i<8 | RB_PERFCTR_RB_SEL[i] | 32 |  |  |
| 0x08e18 + i*0x1, i<5 | RB_PERFCTR_CCU_SEL[i] | 32 |  |  |
| 0x08e3b | RB_SUB_BLOCK_SEL_CNTL_HOST | 32 |  |  |
| 0x08e3d | RB_SUB_BLOCK_SEL_CNTL_CD | 32 |  |  |
| 0x08e50 | RB_CONTEXT_SWITCH_GMEM_SAVE_RESTORE_ENABLE | 32 |  | value : boolean |
| 0x08e51 | RB_CONTEXT_SWITCH_GMEM_SAVE_RESTORE_ADDR | 32 |  | value : waddress |
| 0x08e77 | RB_SLICE_UFC_PREFETCH_CNTL | 32 |  |  |
| 0x08e78 | RB_SLICE_UFC_DBG_CNTL | 32 |  |  |
| 0x08f00 | RB_CMP_NC_MODE_CNTL | 32 |  |  |
| 0x08f01 | RB_RESOLVE_PREFETCH_CNTL | 32 | resolve |  |
| 0x08f02 | RB_CMP_DBG_ECO_CNTL | 32 |  |  |
| 0x08f03 | RB_UNSLICE_STATUS | 32 |  |  |
| 0x08f04 + i*0x1, i<4 | RB_PERFCTR_CMP_SEL[i] | 32 |  |  |
| 0x08f10 + i*0x1, i<6 | RB_PERFCTR_UFC_SEL[i] | 32 |  |  |
| 0x08f29 | RB_UFC_DBG_CNTL | 32 |  |  |

### 0x09000-0x092ff: VPC (varyings)

| Offset (dwords) | Register | Bits | Usage | Fields (bit range, name, type) |
|---|---|---|---|---|
| 0x090c0 | VPC_GS_PARAM_0 | 32 | draw | layout `a6xx_gs_param_0` (see "Shared bit layouts") |
| 0x090c1 | VPC_STEREO_RENDERING_VIEWMASK | 32 | draw | value : hex |
| 0x09180 | VPC_SO_MAPPING_WPTR | 32 | draw | `7:0` ADDR : hex<br>`16` RESET : boolean |
| 0x09181 | VPC_SO_MAPPING_PORT | 32 | draw | `1:0` A_BUF : uint<br>`10:2` A_OFF : uint (shr 2)<br>`11` A_EN : boolean<br>`13:12` B_BUF : uint<br>`22:14` B_OFF : uint (shr 2)<br>`23` B_EN : boolean |
| 0x09182 | VPC_SO_QUERY_BASE | 64 | cmd | value : waddress |
| 0x09184 + i*0x7, i<4 | VPC_SO[i].BUFFER_BASE | 64 | cmd | value : waddress |
| 0x09186 + i*0x7, i<4 | VPC_SO[i].BUFFER_SIZE | 32 | cmd |  |
| 0x09187 + i*0x7, i<4 | VPC_SO[i].BUFFER_STRIDE | 32 | cmd |  |
| 0x09188 + i*0x7, i<4 | VPC_SO[i].BUFFER_OFFSET | 32 | cmd |  |
| 0x09189 + i*0x7, i<4 | VPC_SO[i].FLUSH_BASE | 64 | cmd | value : waddress |
| 0x09240 + i*0x1, i<8 | VPC_VARYING_INTERP_MODE[i].MODE | 32 | draw |  |
| 0x09248 + i*0x1, i<8 | VPC_VARYING_REPLACE_MODE[i].MODE | 32 | draw |  |
| 0x09252 + i*0x1, i<4 | VPC_VARYING_LM_TRANSFER_CNTL[i].DISABLE | 32 | draw |  |
| 0x0927b | VPC_PA_BUFFER_STRIDE | 32 | cmd | value : uint |

### 0x09300-0x097ff: Other context state

| Offset (dwords) | Register | Bits | Usage | Fields (bit range, name, type) |
|---|---|---|---|---|
| 0x09300 | VPC_VS_CNTL | 32 | draw | layout `a6xx_vpc_xs_cntl` (see "Shared bit layouts") |
| 0x09301 | VPC_GS_CNTL | 32 | draw | layout `a6xx_vpc_xs_cntl` (see "Shared bit layouts") |
| 0x09302 | VPC_DS_CNTL | 32 | draw | layout `a6xx_vpc_xs_cntl` (see "Shared bit layouts") |
| 0x09303 | VPC_PS_CNTL | 32 | draw | `7:0` NUMNONPOSVAR : uint<br>`15:8` PRIMIDLOC : uint<br>`16` VARYING : boolean<br>`31:24` VIEWIDLOC : uint |
| 0x09304 | VPC_SO_CNTL | 32 | draw | `2:0` BUF0_STREAM : uint<br>`5:3` BUF1_STREAM : uint<br>`8:6` BUF2_STREAM : uint<br>`11:9` BUF3_STREAM : uint<br>`18:15` STREAM_ENABLE : hex |
| 0x09305 | VPC_SO_OVERRIDE | 32 | draw | `0` DISABLE : boolean |
| 0x09306 | VPC_PS_RAST_CNTL | 32 | draw | `1:0` MODE : a6xx_polygon_mode |
| 0x09307 | VPC_VS_CLIP_CULL_CNTL | 32 | draw | `7:0` CLIP_MASK : uint<br>`15:8` CLIP_DIST_03_LOC : uint<br>`23:16` CLIP_DIST_47_LOC : uint |
| 0x09308 | VPC_GS_CLIP_CULL_CNTL | 32 | draw | `7:0` CLIP_MASK : uint<br>`15:8` CLIP_DIST_03_LOC : uint<br>`23:16` CLIP_DIST_47_LOC : uint |
| 0x09309 | VPC_DS_CLIP_CULL_CNTL | 32 | draw | `7:0` CLIP_MASK : uint<br>`15:8` CLIP_DIST_03_LOC : uint<br>`23:16` CLIP_DIST_47_LOC : uint |
| 0x0930a | VPC_VS_SIV_CNTL | 32 | draw | `7:0` LAYERLOC : uint<br>`15:8` VIEWLOC : uint<br>`23:16` SHADINGRATELOC : uint |
| 0x0930b | VPC_GS_SIV_CNTL | 32 | draw | `7:0` LAYERLOC : uint<br>`15:8` VIEWLOC : uint<br>`23:16` SHADINGRATELOC : uint |
| 0x0930c | VPC_DS_SIV_CNTL | 32 | draw | `7:0` LAYERLOC : uint<br>`15:8` VIEWLOC : uint<br>`23:16` SHADINGRATELOC : uint |
| 0x0930d | VPC_RAST_STREAM_CNTL | 32 | draw | `1:0` STREAM : uint<br>`2` DISCARD : boolean |
| 0x0930e | VPC_RAST_CNTL | 32 | draw | `1:0` MODE : a6xx_polygon_mode |
| 0x0930f | VPC_PC_CNTL | 32 | draw | layout `a6xx_pc_cntl` (see "Shared bit layouts") |
| 0x09310 | VPC_REPLACE_MODE_CNTL | 32 | cmd | `0` INVERT : boolean |
| 0x09311 | VPC_PA_CNTL | 32 | cmd | `7:0` NUMTOTALPAVAR : uint<br>`15:8` STARTVARYID4PA : uint<br>`16` VPCPAFETCHEN : boolean |
| 0x09312 | VPC_ROTATION_CNTL | 32 | cmd |  |
| 0x09313 | VPC_MESH_CNTL | 32 | draw | `0` MESHSHADEREN : boolean<br>`1` VIEW : boolean<br>`2` LAYER : boolean<br>`3` SHADINGRATE : boolean |
| 0x09314 | VPC_ATTR_BUF_GMEM_SIZE | 32 | cmd | value : uint |
| 0x09315 | VPC_ATTR_BUF_GMEM_BASE | 32 | cmd | value : hex |
| 0x09316 | VPC_POS_BUF_GMEM_SIZE | 32 | cmd | value : uint |
| 0x09317 | VPC_POS_BUF_GMEM_BASE | 32 | cmd | value : hex |
| 0x09318 | VPC_BV_POS_BUF_GMEM_SIZE | 32 | cmd | value : uint |
| 0x09319 | VPC_BV_POS_BUF_GMEM_BASE | 32 | cmd | value : hex |
| 0x0931a | VPC_STEREO_RENDERING_CNTL | 32 | draw | `0` ENABLE : boolean<br>`1` DISABLEMULTIPOS : boolean<br>`6:2` VIEWS : uint |
| 0x09600 | VPC_STATUS | 32 |  |  |
| 0x09602 | VPC_CONTEXT_SWITCH_SO_SAVE_ADDR | 64 |  | value : waddress |
| 0x09604 | VPC_DBG_ECO_CNTL_2 | 32 |  |  |
| 0x09670 + i*0x1, i<12 | VPC_PERFCTR_VPC_SEL_2[i] | 32 |  |  |
| 0x09680 | VPC_DBG_ECO_CNTL | 32 |  |  |
| 0x09690 + i*0x1, i<12 | VPC_PERFCTR_VPC_SEL[i] | 32 |  |  |
| 0x09740 | VPC_LB_MODE_CNTL | 32 |  |  |
| 0x09741 | VPC_FLATSHADE_MODE_CNTL | 32 |  |  |
| 0x09742 | VPC_DBG_ECO_CNTL_1 | 32 |  |  |
| 0x09745 | VPC_DBG_ECO_CNTL_3 | 32 |  |  |
| 0x09750 + i*0x1, i<12 | VPC_PERFCTR_VPC_SEL_1[i] | 32 |  |  |

### 0x09800-0x09fff: PC (primitive control)

| Offset (dwords) | Register | Bits | Usage | Fields (bit range, name, type) |
|---|---|---|---|---|
| 0x09800 | PC_DRAW_INITIATOR | 32 |  | `7:0` STATE_ID |
| 0x09801 | PC_KERNEL_INITIATOR | 32 |  | `7:0` STATE_ID |
| 0x09802 | PC_EVENT_INITIATOR | 32 |  | `6:0` EVENT : vgt_event_type<br>`23:16` STATE_ID |
| 0x0980b | PC_UNKNOWN_980B | 32 |  |  |
| 0x09812 | PC_DGEN_RAST_CNTL | 32 | draw | `1:0` MODE : a6xx_polygon_mode |
| 0x09813 | PC_HS_PATCH_SIZE | 32 | cmd |  |
| 0x09814 | PC_HS_BUFFER_SIZE | 32 | cmd |  |
| 0x09815 | PC_TF_BUFFER_SIZE | 32 | cmd |  |
| 0x09816 | PC_TESS_BASE | 64 | cmd | value : waddress |
| 0x09880 | PC_MARKER | 32 |  |  |
| 0x09b00 | PC_MODE_CNTL | 32 | draw |  |
| 0x09b01 | PC_CNTL | 32 | draw | layout `a6xx_pc_cntl` (see "Shared bit layouts") |
| 0x09b02 | PC_VS_CNTL | 32 | draw | layout `a6xx_pc_xs_cntl` (see "Shared bit layouts") |
| 0x09b03 | PC_GS_CNTL | 32 | draw | layout `a6xx_pc_xs_cntl` (see "Shared bit layouts") |
| 0x09b04 | PC_HS_CNTL | 32 | draw | layout `a6xx_pc_xs_cntl` (see "Shared bit layouts") |
| 0x09b05 | PC_DS_CNTL | 32 | draw | layout `a6xx_pc_xs_cntl` (see "Shared bit layouts") |
| 0x09b06 | PC_PS_CNTL | 32 | draw | `0` PRIMITIVEIDEN : boolean |
| 0x09b07 | PC_PA_CNTL | 32 | cmd | `0` MESH_PRIMIDEN : boolean |
| 0x09b08 | PC_DGEN_SU_CONSERVATIVE_RAS_CNTL | 32 |  | `0` CONSERVATIVERASEN : boolean |
| 0x09b09 | PC_STEREO_RENDERING_CNTL | 32 | draw | `0` ENABLE : boolean<br>`1` DISABLEMULTIPOS : boolean<br>`6:2` VIEWS : uint |
| 0x09b0a | PC_DGEN_SO_OVERRIDE | 32 | draw | `0` DISABLE : boolean |
| 0x09b0b | PC_DGEN_SO_CNTL | 32 | draw | `18:15` STREAM_ENABLE : hex |
| 0x09b0c | PC_VS_INPUT_CNTL | 32 | draw | `5:0` INSTR_CNT : uint<br>`8:6` SIDEBAND_CNT : uint |
| 0x09b0d | PC_STEREO_RENDERING_VIEWMASK | 32 | draw | value : hex |
| 0x09b10 | PC_HS_PARAM_0 | 32 | draw | value : uint |
| 0x09b11 | PC_HS_PARAM_1 | 32 | draw | `10:0` SIZE : uint<br>`13` UNK13 |
| 0x09b12 | PC_DS_PARAM | 32 | draw | `1:0` SPACING : a6xx_tess_spacing<br>`3:2` OUTPUT : a6xx_tess_output |
| 0x09b13 | PC_GS_PARAM_0 | 32 | draw | layout `a6xx_gs_param_0` (see "Shared bit layouts") |
| 0x09b15 | PC_RESTART_INDEX | 32 | draw | value : uint |
| 0x09b16 | PC_ATTR_BUF_GMEM_SIZE | 32 | cmd | value : uint |
| 0x09b17 | PC_POS_BUF_GMEM_SIZE | 32 | cmd | value : uint |
| 0x09b18 | PC_BV_POS_BUF_GMEM_SIZE | 32 | cmd | value : uint |
| 0x09c00 | PC_2D_EVENT_CMD | 32 |  | `6:0` EVENT : vgt_event_type<br>`15:8` STATE_ID |
| 0x09e00 | PC_DRAWCALL_CNTL | 32 |  | `5:0` PRIM_TYPE : pc_di_primtype<br>`7:6` SOURCE_SELECT : pc_di_src_sel<br>`9:8` VIS_CULL : pc_di_vis_cull_mode<br>`11:10` INDEX_SIZE : a4xx_index_size<br>`13:12` PATCH_TYPE : a6xx_patch_type<br>`16` GS_ENABLE : boolean<br>`17` TESS_ENABLE : boolean |
| 0x09e01 | PC_DRAWCALL_INSTANCE_NUM | 32 |  | value : uint |
| 0x09e02 | PC_DRAWCALL_SIZE | 32 |  | value : uint |
| 0x09e04 | PC_DRAWCALL_CNTL_OVERRIDE | 32 |  | `0` OVERRIDE : boolean |
| 0x09e06 | PC_DMA_BASE | 64 |  | value : address |
| 0x09e08 | PC_DMA_OFFSET | 32 |  | value : uint |
| 0x09e09 | PC_DMA_SIZE | 32 |  | value : uint |
| 0x09e0a | PC_AUTO_VERTEX_STRIDE | 32 |  | value : uint |
| 0x09e0d | PC_VIS_STREAM_CNTL | 32 |  | `15:0` UNK0<br>`21:16` VSC_SIZE : uint<br>`26:22` VSC_N : uint |
| 0x09e0e | PC_PVIS_STREAM_BIN_BASE | 64 |  | value : waddress |
| 0x09e10 | PC_DVIS_STREAM_BIN_BASE | 64 |  | value : waddress |
| 0x09e17 | PC_UNKNOWN_9E17 | 32 | draw |  |
| 0x09e22 | PC_CHICKEN_BITS_3 | 32 |  |  |
| 0x09e23 | PC_CHICKEN_BITS_4 | 32 |  |  |
| 0x09e24 | PC_UNKNOWN_9E24 | 32 | init |  |
| 0x09e30 + i*0x1, i<16 | PC_PERFCTR_PC_SEL[i] | 32 |  |  |
| 0x09e50 | PC_CHICKEN_BITS_1 | 32 |  |  |
| 0x09e53 | PC_DBG_ECO_CNTL | 32 |  |  |
| 0x09e63 | PC_CONTEXT_SWITCH_GFX_PREEMPTION_MODE | 32 |  |  |
| 0x09e64 | PC_CONTEXT_SWITCH_STABILIZE_CNTL_1 | 32 |  |  |
| 0x09f00 + i*0x1, i<16 | PC_SLICE_PERFCTR_PC_SEL[i] | 32 |  |  |
| 0x09f20 | PC_CHICKEN_BITS_2 | 32 |  |  |
| 0x09f23 | PC_CHICKEN_BITS_5 | 32 |  |  |

### 0x0a000-0x0a7ff: VFD (vertex fetch)

| Offset (dwords) | Register | Bits | Usage | Fields (bit range, name, type) |
|---|---|---|---|---|
| 0x0a000 | VFD_CNTL_0 | 32 | draw | `5:0` FETCH_CNT : uint<br>`13:8` DECODE_CNT : uint |
| 0x0a001 | VFD_CNTL_1 | 32 | draw | `7:0` REGID4VTX : a3xx_regid<br>`15:8` REGID4INST : a3xx_regid<br>`23:16` REGID4PRIMID : a3xx_regid<br>`31:24` REGID4VIEWID : a3xx_regid |
| 0x0a002 | VFD_CNTL_2 | 32 | draw | `7:0` REGID_HSRELPATCHID : a3xx_regid<br>`15:8` REGID_INVOCATIONID : a3xx_regid |
| 0x0a003 | VFD_CNTL_3 | 32 | draw | `7:0` REGID_DSPRIMID : a3xx_regid<br>`15:8` REGID_DSRELPATCHID : a3xx_regid<br>`23:16` REGID_TESSX : a3xx_regid<br>`31:24` REGID_TESSY : a3xx_regid |
| 0x0a004 | VFD_CNTL_4 | 32 | draw | `7:0` REGID_DSVIEWID : a3xx_regid |
| 0x0a005 | VFD_CNTL_5 | 32 | draw | `7:0` REGID_GSHEADER : a3xx_regid<br>`15:8` REGID_GSVIEWID : a3xx_regid |
| 0x0a006 | VFD_CNTL_6 | 32 | draw | `0` PRIMID4PSEN : boolean |
| 0x0a007 | VFD_RENDER_MODE | 32 | cmd | `2:0` RENDER_MODE : a6xx_render_mode |
| 0x0a008 | VFD_STEREO_RENDERING_CNTL | 32 | draw | `0` ENABLE : boolean<br>`1` DISABLEMULTIPOS : boolean<br>`6:2` VIEWS : uint |
| 0x0a009 | VFD_MODE_CNTL | 32 | cmd | `0` VERTEX : boolean<br>`1` INSTANCE : boolean |
| 0x0a00e | VFD_INDEX_OFFSET | 32 | draw |  |
| 0x0a00f | VFD_INSTANCE_START_OFFSET | 32 | draw |  |
| 0x0a010 + i*0x4, i<32 | VFD_VERTEX_BUFFER[i].BASE | 64 | draw | value : address |
| 0x0a012 + i*0x4, i<32 | VFD_VERTEX_BUFFER[i].SIZE | 32 | draw | value : uint |
| 0x0a013 + i*0x4, i<32 | VFD_VERTEX_BUFFER[i].STRIDE | 32 | draw | value : uint |
| 0x0a090 + i*0x2, i<32 | VFD_FETCH_INSTR[i].INSTR | 32 | draw | `4:0` IDX : uint<br>`16:5` OFFSET<br>`17` INSTANCED : boolean<br>`27:20` FORMAT : a6xx_format<br>`29:28` SWAP : a3xx_color_swap<br>`30` UNK30 : boolean<br>`31` FLOAT : boolean |
| 0x0a091 + i*0x2, i<32 | VFD_FETCH_INSTR[i].STEP_RATE | 32 | draw | value : uint |
| 0x0a0d0 + i*0x1, i<32 | VFD_DEST_CNTL[i].INSTR | 32 | draw | `3:0` WRITEMASK : hex<br>`11:4` REGID : a3xx_regid |
| 0x0a600 | VFD_DBG_ECO_CNTL | 32 | init |  |
| 0x0a610 + i*0x1, i<16 | VFD_PERFCTR_VFD_SEL[i] | 32 |  |  |
| 0x0a639 | VFD_CB_BV_THRESHOLD | 32 |  |  |
| 0x0a63a | VFD_CB_BR_THRESHOLD | 32 |  |  |
| 0x0a63b | VFD_CB_BUSY_REQ_CNT | 32 |  |  |
| 0x0a63c | VFD_CB_LP_REQ_CNT | 32 |  |  |

### 0x0a800-0x0afff: SP (shader processor)

| Offset (dwords) | Register | Bits | Usage | Fields (bit range, name, type) |
|---|---|---|---|---|
| 0x0a800 | SP_VS_CNTL_0 | 32 | draw | layout `a6xx_sp_xs_cntl_0` (see "Shared bit layouts"), plus: `20` MERGEDREGS : boolean<br>`21` EARLYPREAMBLE : boolean |
| 0x0a801 | SP_VS_BOOLEAN_CF_MASK | 32 |  | value : hex |
| 0x0a802 | SP_VS_OUTPUT_CNTL | 32 | draw | `5:0` OUT : uint |
| 0x0a803 + i*0x1, i<16 | SP_VS_OUTPUT[i] | 32 | draw | `7:0` A_REGID : a3xx_regid<br>`11:8` A_COMPMASK : hex<br>`23:16` B_REGID : a3xx_regid<br>`27:24` B_COMPMASK : hex |
| 0x0a813 + i*0x1, i<8 | SP_VS_VPC_DEST[i] | 32 | draw | `7:0` OUTLOC0 : uint<br>`15:8` OUTLOC1 : uint<br>`23:16` OUTLOC2 : uint<br>`31:24` OUTLOC3 : uint |
| 0x0a81b | SP_VS_PROGRAM_COUNTER_OFFSET | 32 | draw | value : uint |
| 0x0a81c | SP_VS_BASE | 64 | draw | value : address |
| 0x0a81e | SP_VS_PVT_MEM_PARAM | 32 | draw | `7:0` MEMSIZEPERITEM (shr 9)<br>`31:24` HWSTACKSIZEPERTHREAD |
| 0x0a81f | SP_VS_PVT_MEM_BASE | 64 | draw | value : waddress |
| 0x0a821 | SP_VS_PVT_MEM_SIZE | 32 | draw | `17:0` TOTALPVTMEMSIZE (shr 12)<br>`31` PERWAVEMEMLAYOUT : boolean |
| 0x0a822 | SP_VS_TSIZE | 32 | draw | value : uint |
| 0x0a823 | SP_VS_CONFIG | 32 | draw | layout `a6xx_sp_xs_config` (see "Shared bit layouts") |
| 0x0a824 | SP_VS_INSTR_SIZE | 32 | draw | value : uint |
| 0x0a825 | SP_VS_PVT_MEM_STACK_OFFSET | 32 | draw | `18:0` OFFSET (shr 11) |
| 0x0a826 | SP_VS_HYSTERESIS | 32 |  |  |
| 0x0a827 | SP_VS_CONST_CONFIG | 32 | draw | `7:0` CONSTLEN : uint (shr 2)<br>`8` ENABLED : boolean<br>`9` READ_IMM_SHARED_CONSTS : boolean |
| 0x0a82d | SP_VS_VGS_CNTL | 32 | cmd |  |
| 0x0a82f | SP_HS_VGS_CNTL | 32 | cmd |  |
| 0x0a830 | SP_HS_CNTL_0 | 32 | draw | layout `a6xx_sp_xs_cntl_0` (see "Shared bit layouts"), plus: `20` EARLYPREAMBLE : boolean |
| 0x0a831 | SP_HS_CNTL_1 | 32 | draw | value : uint |
| 0x0a832 | SP_HS_BOOLEAN_CF_MASK | 32 | draw | value : hex |
| 0x0a833 | SP_HS_PROGRAM_COUNTER_OFFSET | 32 | draw | value : uint |
| 0x0a834 | SP_HS_BASE | 64 | draw | value : address |
| 0x0a836 | SP_HS_PVT_MEM_PARAM | 32 | draw | `7:0` MEMSIZEPERITEM (shr 9)<br>`31:24` HWSTACKSIZEPERTHREAD |
| 0x0a837 | SP_HS_PVT_MEM_BASE | 64 | draw | value : waddress |
| 0x0a839 | SP_HS_PVT_MEM_SIZE | 32 | draw | `17:0` TOTALPVTMEMSIZE (shr 12)<br>`31` PERWAVEMEMLAYOUT : boolean |
| 0x0a83a | SP_HS_TSIZE | 32 | draw | value : uint |
| 0x0a83b | SP_HS_CONFIG | 32 | draw | layout `a6xx_sp_xs_config` (see "Shared bit layouts") |
| 0x0a83c | SP_HS_INSTR_SIZE | 32 | draw | value : uint |
| 0x0a83d | SP_HS_PVT_MEM_STACK_OFFSET | 32 | draw | `18:0` OFFSET (shr 11) |
| 0x0a83e | SP_HS_HYSTERESIS | 32 |  |  |
| 0x0a83f | SP_HS_CONST_CONFIG | 32 | draw | `7:0` CONSTLEN : uint (shr 2)<br>`8` ENABLED : boolean<br>`9` READ_IMM_SHARED_CONSTS : boolean |
| 0x0a840 | SP_DS_CNTL_0 | 32 | draw | layout `a6xx_sp_xs_cntl_0` (see "Shared bit layouts"), plus: `20` EARLYPREAMBLE : boolean |
| 0x0a841 | SP_DS_BOOLEAN_CF_MASK | 32 |  | value : hex |
| 0x0a842 | SP_DS_OUTPUT_CNTL | 32 | draw | `5:0` OUT : uint |
| 0x0a843 + i*0x1, i<16 | SP_DS_OUTPUT[i] | 32 | draw | `7:0` A_REGID : a3xx_regid<br>`11:8` A_COMPMASK : hex<br>`23:16` B_REGID : a3xx_regid<br>`27:24` B_COMPMASK : hex |
| 0x0a853 + i*0x1, i<8 | SP_DS_VPC_DEST[i] | 32 | draw | `7:0` OUTLOC0 : uint<br>`15:8` OUTLOC1 : uint<br>`23:16` OUTLOC2 : uint<br>`31:24` OUTLOC3 : uint |
| 0x0a85b | SP_DS_PROGRAM_COUNTER_OFFSET | 32 | draw | value : uint |
| 0x0a85c | SP_DS_BASE | 64 | draw | value : address |
| 0x0a85e | SP_DS_PVT_MEM_PARAM | 32 | draw | `7:0` MEMSIZEPERITEM (shr 9)<br>`31:24` HWSTACKSIZEPERTHREAD |
| 0x0a85f | SP_DS_PVT_MEM_BASE | 64 | draw | value : waddress |
| 0x0a861 | SP_DS_PVT_MEM_SIZE | 32 | draw | `17:0` TOTALPVTMEMSIZE (shr 12)<br>`31` PERWAVEMEMLAYOUT : boolean |
| 0x0a862 | SP_DS_TSIZE | 32 | draw | value : uint |
| 0x0a863 | SP_DS_CONFIG | 32 | draw | layout `a6xx_sp_xs_config` (see "Shared bit layouts") |
| 0x0a864 | SP_DS_INSTR_SIZE | 32 | draw | value : uint |
| 0x0a865 | SP_DS_PVT_MEM_STACK_OFFSET | 32 | draw | `18:0` OFFSET (shr 11) |
| 0x0a866 | SP_DS_HYSTERESIS | 32 |  |  |
| 0x0a867 | SP_DS_CONST_CONFIG | 32 | draw | `7:0` CONSTLEN : uint (shr 2)<br>`8` ENABLED : boolean<br>`9` READ_IMM_SHARED_CONSTS : boolean |
| 0x0a868 | SP_DS_VGS_CNTL | 32 | cmd |  |
| 0x0a870 | SP_GS_CNTL_0 | 32 | draw | layout `a6xx_sp_xs_cntl_0` (see "Shared bit layouts"), plus: `20` EARLYPREAMBLE : boolean |
| 0x0a871 | SP_GS_CNTL_1 | 32 | draw | value : uint |
| 0x0a872 | SP_GS_BOOLEAN_CF_MASK | 32 | draw | value : hex |
| 0x0a873 | SP_GS_OUTPUT_CNTL | 32 | draw | `5:0` OUT : uint<br>`13:6` FLAGS_REGID : a3xx_regid |
| 0x0a874 + i*0x1, i<16 | SP_GS_OUTPUT[i] | 32 | draw | `7:0` A_REGID : a3xx_regid<br>`11:8` A_COMPMASK : hex<br>`23:16` B_REGID : a3xx_regid<br>`27:24` B_COMPMASK : hex |
| 0x0a884 + i*0x1, i<8 | SP_GS_VPC_DEST[i] | 32 | draw | `7:0` OUTLOC0 : uint<br>`15:8` OUTLOC1 : uint<br>`23:16` OUTLOC2 : uint<br>`31:24` OUTLOC3 : uint |
| 0x0a88c | SP_GS_PROGRAM_COUNTER_OFFSET | 32 | draw | value : uint |
| 0x0a88d | SP_GS_BASE | 64 | draw | value : address |
| 0x0a88f | SP_GS_PVT_MEM_PARAM | 32 | draw | `7:0` MEMSIZEPERITEM (shr 9)<br>`31:24` HWSTACKSIZEPERTHREAD |
| 0x0a890 | SP_GS_PVT_MEM_BASE | 64 | draw | value : waddress |
| 0x0a892 | SP_GS_PVT_MEM_SIZE | 32 | draw | `17:0` TOTALPVTMEMSIZE (shr 12)<br>`31` PERWAVEMEMLAYOUT : boolean |
| 0x0a893 | SP_GS_TSIZE | 32 | draw | value : uint |
| 0x0a894 | SP_GS_CONFIG | 32 | draw | layout `a6xx_sp_xs_config` (see "Shared bit layouts") |
| 0x0a895 | SP_GS_INSTR_SIZE | 32 | draw | value : uint |
| 0x0a896 | SP_GS_PVT_MEM_STACK_OFFSET | 32 | draw | `18:0` OFFSET (shr 11) |
| 0x0a897 | SP_GS_HYSTERESIS | 32 |  |  |
| 0x0a898 | SP_GS_CONST_CONFIG | 32 | draw | `7:0` CONSTLEN : uint (shr 2)<br>`8` ENABLED : boolean<br>`9` READ_IMM_SHARED_CONSTS : boolean |
| 0x0a899 | SP_GS_VGS_CNTL | 32 | cmd |  |
| 0x0a8a0 | SP_VS_SAMPLER_BASE | 64 | cmd | value : address |
| 0x0a8a2 | SP_HS_SAMPLER_BASE | 64 | cmd | value : address |
| 0x0a8a4 | SP_DS_SAMPLER_BASE | 64 | cmd | value : address |
| 0x0a8a6 | SP_GS_SAMPLER_BASE | 64 | cmd | value : address |
| 0x0a8a8 | SP_VS_TEXMEMOBJ_BASE | 64 | cmd | value : address |
| 0x0a8aa | SP_HS_TEXMEMOBJ_BASE | 64 | cmd | value : address |
| 0x0a8ac | SP_DS_TEXMEMOBJ_BASE | 64 | cmd | value : address |
| 0x0a8ae | SP_GS_TEXMEMOBJ_BASE | 64 | cmd | value : address |
| 0x0a980 | SP_PS_CNTL_0 | 32 | draw | layout `a6xx_sp_xs_cntl_0` (see "Shared bit layouts"), plus: `20` THREADSIZE : a6xx_threadsize<br>`21` UNK21 : boolean<br>`22` VARYING : boolean<br>`23` LODPIXMASK : boolean<br>`24` INOUTREGOVERLAP : boolean<br>`25` UNK25 : boolean<br>`26` PIXLODENABLE : boolean<br>`28` EARLYPREAMBLE : boolean<br>`31` MERGEDREGS : boolean |
| 0x0a981 | SP_PS_BOOLEAN_CF_MASK | 32 |  | value : hex |
| 0x0a982 | SP_PS_PROGRAM_COUNTER_OFFSET | 32 | draw | value : uint |
| 0x0a983 | SP_PS_BASE | 64 | draw | value : address |
| 0x0a985 | SP_PS_PVT_MEM_PARAM | 32 | draw | `7:0` MEMSIZEPERITEM (shr 9)<br>`31:24` HWSTACKSIZEPERTHREAD |
| 0x0a986 | SP_PS_PVT_MEM_BASE | 64 | draw | value : waddress |
| 0x0a988 | SP_PS_PVT_MEM_SIZE | 32 | draw | `17:0` TOTALPVTMEMSIZE (shr 12)<br>`31` PERWAVEMEMLAYOUT : boolean |
| 0x0a989 | SP_BLEND_CNTL | 32 | draw | `7:0` ENABLE_BLEND<br>`8` INDEPENDENT_BLEND_EN : boolean<br>`9` DUAL_COLOR_IN_ENABLE : boolean<br>`10` ALPHA_TO_COVERAGE : boolean<br>`11` ALPHA_TO_ONE : boolean |
| 0x0a98a | SP_SRGB_CNTL | 32 | draw | `0` SRGB_MRT0 : boolean<br>`1` SRGB_MRT1 : boolean<br>`2` SRGB_MRT2 : boolean<br>`3` SRGB_MRT3 : boolean<br>`4` SRGB_MRT4 : boolean<br>`5` SRGB_MRT5 : boolean<br>`6` SRGB_MRT6 : boolean<br>`7` SRGB_MRT7 : boolean |
| 0x0a98b | SP_PS_OUTPUT_MASK | 32 | draw | `3:0` RT0<br>`7:4` RT1<br>`11:8` RT2<br>`15:12` RT3<br>`19:16` RT4<br>`23:20` RT5<br>`27:24` RT6<br>`31:28` RT7 |
| 0x0a98c | SP_PS_OUTPUT_CNTL | 32 | draw | `0` DUAL_COLOR_IN_ENABLE : boolean<br>`15:8` DEPTH_REGID : a3xx_regid<br>`23:16` SAMPMASK_REGID : a3xx_regid<br>`31:24` STENCILREF_REGID : a3xx_regid |
| 0x0a98d | SP_PS_MRT_CNTL | 32 | draw | `3:0` MRT : uint |
| 0x0a98e + i*0x1, i<8 | SP_PS_OUTPUT[i] | 32 | draw | `7:0` REGID : a3xx_regid<br>`8` HALF_PRECISION : boolean |
| 0x0a996 + i*0x1, i<8 | SP_PS_MRT[i] | 32 | draw | `7:0` COLOR_FORMAT : a6xx_format<br>`8` COLOR_SINT : boolean<br>`9` COLOR_UINT : boolean<br>`10` UNK10 : boolean |
| 0x0a99e | SP_PS_INITIAL_TEX_LOAD_CNTL | 32 | draw | `2:0` COUNT : uint<br>`3` IJ_WRITE_DISABLE : boolean<br>`4` ENDOFQUAD : boolean<br>`5` WRITE_COLOR_TO_OUTPUT : boolean<br>`14:6` CONSTSLOTID : uint<br>`24:16` CONSTSLOTID4COORD : uint |
| 0x0a99f + i*0x1, i<4 | SP_PS_INITIAL_TEX_LOAD[i].CMD | 32 | draw | `6:0` SRC : uint<br>`9:7` SAMP_ID : uint<br>`12:10` TEX_ID : uint<br>`18:13` DST : a3xx_regid<br>`22:19` WRMASK : hex<br>`23` HALF : boolean<br>`25` BINDLESS : boolean<br>`29:26` CMD : a6xx_tex_prefetch_cmd |
| 0x0a9a3 + i*0x1, i<4 | SP_PS_INITIAL_TEX_INDEX[i].CMD | 32 | draw | `15:0` SAMP_ID : uint<br>`31:16` TEX_ID : uint |
| 0x0a9a7 | SP_PS_TSIZE | 32 | draw | value : uint |
| 0x0a9a8 | SP_UNKNOWN_A9A8 | 32 | cmd |  |
| 0x0a9a9 | SP_PS_PVT_MEM_STACK_OFFSET | 32 | draw | `18:0` OFFSET (shr 11) |
| 0x0a9aa | SP_RENDER_CNTL | 32 | draw | `0` FS_DISABLE : boolean |
| 0x0a9ab | SP_PS_HYSTERESIS | 32 |  |  |
| 0x0a9ac | SP_DITHER_CNTL | 32 | cmd | `1:0` DITHER_MODE_MRT0 : adreno_rb_dither_mode<br>`3:2` DITHER_MODE_MRT1 : adreno_rb_dither_mode<br>`5:4` DITHER_MODE_MRT2 : adreno_rb_dither_mode<br>`7:6` DITHER_MODE_MRT3 : adreno_rb_dither_mode<br>`9:8` DITHER_MODE_MRT4 : adreno_rb_dither_mode<br>`11:10` DITHER_MODE_MRT5 : adreno_rb_dither_mode<br>`13:12` DITHER_MODE_MRT6 : adreno_rb_dither_mode<br>`15:14` DITHER_MODE_MRT7 : adreno_rb_dither_mode |
| 0x0a9ad | SP_VRS_CONFIG | 32 | draw | `0` PIPELINE_FSR_ENABLE : boolean<br>`1` ATTACHMENT_FSR_ENABLE : boolean<br>`3` PRIMITIVE_FSR_ENABLE : boolean |
| 0x0a9ae | SP_PS_CNTL_1 | 32 | draw | `7:0` SYSVAL_REGS_COUNT : uint<br>`8` DEFER_WAVE_ALLOC_DIS : boolean<br>`10:9` EVICT_BUF_MODE<br>`12:11` WAVE_PAIR_MODE : a8xx_wave_pair_mode<br>`20:13` NUM_TOTAL_VAR |
| 0x0a9b0 | SP_CS_CNTL_0 | 32 | compute | layout `a6xx_sp_xs_cntl_0` (see "Shared bit layouts"), plus: `20` THREADSIZE : a6xx_threadsize<br>`21` UNK21 : boolean<br>`22` COMPUTERRMODEEN : boolean<br>`23` EARLYPREAMBLE : boolean<br>`31` MERGEDREGS : boolean |
| 0x0a9b1 | SP_CS_CNTL_1 | 32 | compute | `4:0` SHARED_SIZE : uint<br>`6:5` CONSTANTRAMMODE : a6xx_const_ram_mode<br>`26` ALT_LM_ENCODE : boolean |
| 0x0a9b2 | SP_CS_BOOLEAN_CF_MASK | 32 | compute | value : hex |
| 0x0a9b3 | SP_CS_PROGRAM_COUNTER_OFFSET | 32 | compute | value : uint |
| 0x0a9b4 | SP_CS_BASE | 64 | compute | value : address |
| 0x0a9b6 | SP_CS_PVT_MEM_PARAM | 32 | compute | `7:0` MEMSIZEPERITEM (shr 9)<br>`31:24` HWSTACKSIZEPERTHREAD |
| 0x0a9b7 | SP_CS_PVT_MEM_BASE | 64 | compute | value : waddress |
| 0x0a9b9 | SP_CS_PVT_MEM_SIZE | 32 | compute | `17:0` TOTALPVTMEMSIZE (shr 12)<br>`31` PERWAVEMEMLAYOUT : boolean |
| 0x0a9ba | SP_CS_TSIZE | 32 | compute | value : uint |
| 0x0a9bb | SP_CS_CONFIG | 32 | compute | layout `a6xx_sp_xs_config` (see "Shared bit layouts") |
| 0x0a9bc | SP_CS_INSTR_SIZE | 32 | compute | value : uint |
| 0x0a9bd | SP_CS_PVT_MEM_STACK_OFFSET | 32 | compute | `18:0` OFFSET (shr 11) |
| 0x0a9be | SP_CS_HYSTERESIS | 32 | compute |  |
| 0x0a9bf | SP_A2D_OUTPUT_INFO | 32 | blit | `0` HALF_PRECISION : boolean<br>`2:1` IFMT_TYPE : adreno_2d_output_ifmt_type<br>`10:3` COLOR_FORMAT : a6xx_format<br>`11` SRGB : boolean<br>`15:12` MASK |
| 0x0a9c0 | SP_CS_BINDLESS_INVALIDATE | 32 | compute |  |
| 0x0a9c2 | SP_CS_WIE_CNTL_0 | 32 | compute | `7:0` WGIDCONSTID : a3xx_regid<br>`15:8` WGSIZECONSTID : a3xx_regid<br>`23:16` WGOFFSETCONSTID : a3xx_regid<br>`31:24` LOCALIDREGID : a3xx_regid |
| 0x0a9c3 | SP_CS_WIE_CNTL_1 | 32 | compute | `7:0` LINEARLOCALIDREGID : a3xx_regid<br>`8` THREADSIZE : a6xx_threadsize<br>`9` THREADSIZE_SCALAR : boolean<br>`15` WORKITEMRASTORDER : a7xx_workitem_rast_order |
| 0x0a9c5 | SP_CS_VGS_CNTL | 32 | cmd |  |
| 0x0a9c6 | SP_PS_WAVE_CNTL | 32 | draw | `1` VARYINGS : boolean |
| 0x0a9c7 | SP_LB_PARAM_LIMIT | 32 | draw | `2:0` PRIMALLOCTHRESHOLD : uint |
| 0x0a9c8 | SP_REG_PROG_ID_0 | 32 | draw | `7:0` FACEREGID : a3xx_regid<br>`15:8` SAMPLEID : a3xx_regid<br>`23:16` SAMPLEMASK : a3xx_regid<br>`31:24` CENTERRHW : a3xx_regid |
| 0x0a9c9 | SP_REG_PROG_ID_1 | 32 | draw | `7:0` IJ_PERSP_PIXEL : a3xx_regid<br>`15:8` IJ_LINEAR_PIXEL : a3xx_regid<br>`23:16` IJ_PERSP_CENTROID : a3xx_regid<br>`31:24` IJ_LINEAR_CENTROID : a3xx_regid |
| 0x0a9ca | SP_REG_PROG_ID_2 | 32 | draw | `7:0` IJ_PERSP_SAMPLE : a3xx_regid<br>`15:8` IJ_LINEAR_SAMPLE : a3xx_regid<br>`23:16` XYCOORDREGID : a3xx_regid<br>`31:24` ZWCOORDREGID : a3xx_regid |
| 0x0a9cb | SP_REG_PROG_ID_3 | 32 | draw | `7:0` LINELENGTHREGID : a3xx_regid<br>`15:8` FOVEATIONQUALITYREGID : a3xx_regid |
| 0x0a9cd | SP_CS_CONST_CONFIG | 32 | compute | `7:0` CONSTLEN : uint (shr 2)<br>`8` ENABLED : boolean<br>`9` READ_IMM_SHARED_CONSTS : boolean |
| 0x0a9d4 | SP_CS_NDRANGE_0 | 32 | compute | `1:0` KERNELDIM : uint<br>`11:2` LOCALSIZEX : uint<br>`21:12` LOCALSIZEY : uint<br>`31:22` LOCALSIZEZ : uint |
| 0x0a9d5 | SP_CS_NDRANGE_1 | 32 | compute | `31:0` GLOBALSIZE_X : uint |
| 0x0a9d6 | SP_CS_NDRANGE_2 | 32 | compute | `31:0` GLOBALOFF_X : uint |
| 0x0a9d7 | SP_CS_NDRANGE_3 | 32 | compute | `31:0` GLOBALSIZE_Y : uint |
| 0x0a9d8 | SP_CS_NDRANGE_4 | 32 | compute | `31:0` GLOBALOFF_Y : uint |
| 0x0a9d9 | SP_CS_NDRANGE_5 | 32 | compute | `31:0` GLOBALSIZE_Z : uint |
| 0x0a9da | SP_CS_NDRANGE_6 | 32 | compute | `31:0` GLOBALOFF_Z : uint |
| 0x0a9db | SP_CS_WGE_CNTL | 32 | compute | `7:0` LINEARLOCALIDREGID : a3xx_regid<br>`9` THREADSIZE : a6xx_threadsize<br>`11` WORKGROUPRASTORDERZFIRSTEN : boolean<br>`25:20` WGTILEWIDTH<br>`31:26` WGTILEHEIGHT |
| 0x0a9dc | SP_CS_KERNEL_GROUP_X | 32 | compute |  |
| 0x0a9dd | SP_CS_KERNEL_GROUP_Y | 32 | compute |  |
| 0x0a9de | SP_CS_KERNEL_GROUP_Z | 32 | compute |  |
| 0x0a9df | SP_CS_NDRANGE_7 | 32 | compute | `11:2` LOCALSIZEX : uint<br>`21:12` LOCALSIZEY : uint<br>`31:22` LOCALSIZEZ : uint |
| 0x0a9e0 | SP_PS_SAMPLER_BASE | 64 | draw | value : address |
| 0x0a9e2 | SP_CS_SAMPLER_BASE | 64 | compute | value : address |
| 0x0a9e4 | SP_PS_TEXMEMOBJ_BASE | 64 | draw | value : address |
| 0x0a9e6 | SP_CS_TEXMEMOBJ_BASE | 64 | compute | value : address |
| 0x0a9e8 + i*0x2, i<8 | SP_CS_BINDLESS_BASE[i].DESCRIPTOR | 64 | compute | `1:0` DESC_SIZE : a6xx_bindless_descriptor_size<br>`63:2` ADDR : address (shr 2) |
| 0x0a9f8 | SP_CS_UAV_BASE | 64 | compute | value : address |
| 0x0aa00 | SP_CS_USIZE | 32 | compute | value : uint |
| 0x0aa01 | SP_PS_VGS_CNTL | 32 | cmd | value : uint |
| 0x0aa02 | SP_PS_OUTPUT_CONST_CNTL | 32 | cmd | `0` ENABLED : boolean |
| 0x0aa03 | SP_PS_OUTPUT_CONST_MASK | 32 | cmd | `3:0` RT0<br>`7:4` RT1<br>`11:8` RT2<br>`15:12` RT3<br>`19:16` RT4<br>`23:20` RT5<br>`27:24` RT6<br>`31:28` RT7 |
| 0x0aa04 + i*0x1, i<8 | SP_MRT_BLEND_CNTL[i] | 32 |  | `0` COLOR_BLEND_EN : boolean<br>`1` ALPHA_BLEND_EN : boolean<br>`10:7` COMPONENT_WRITE_MASK |
| 0x0aa0c | SP_ALPHA_TEST_CNTL | 32 |  | `8` ALPHA_TEST : boolean |
| 0x0aaf2 | SP_UNKNOWN_AAF2 | 32 | cmd | value : uint |
| 0x0ab00 | SP_MODE_CNTL | 32 | draw | `0` CONSTANT_DEMOTION_ENABLE : boolean<br>`2:1` ISAMMODE : a6xx_isam_mode<br>`3` SHARED_CONSTS_ENABLE : boolean |
| 0x0ab01 | SP_UNKNOWN_AB01 | 32 | cmd |  |
| 0x0ab02 | SP_HLSQ_MODE_CNTL | 32 | cmd | `0` SHARED_CONSTS_ENABLE : boolean |
| 0x0ab03 | SP_PS_CONST_CONFIG | 32 | draw | `7:0` CONSTLEN : uint (shr 2)<br>`8` ENABLED : boolean<br>`9` READ_IMM_SHARED_CONSTS : boolean |
| 0x0ab04 | SP_PS_CONFIG | 32 | draw | layout `a6xx_sp_xs_config` (see "Shared bit layouts") |
| 0x0ab05 | SP_PS_INSTR_SIZE | 32 | draw | value : uint |
| 0x0ab06 | SP_BIN_SIZE | 32 | cmd | `9:0` BINW : uint (shr 5)<br>`26:16` BINH : uint (shr 4) |
| 0x0ab07 | SP_WINDOW_OFFSET | 32 | cmd | `13:0` X : uint<br>`29:16` Y : uint |
| 0x0ab08 | SP_GFX_BINDLESS_INVALIDATE | 32 | draw |  |
| 0x0ab09 | SP_GFX_USIZE | 32 | cmd | value : uint |
| 0x0ab0a + i*0x2, i<8 | SP_GFX_BINDLESS_BASE[i].DESCRIPTOR | 64 | draw | `1:0` DESC_SIZE : a6xx_bindless_descriptor_size<br>`63:2` ADDR : address (shr 2) |
| 0x0ab1a | SP_GFX_UAV_BASE | 64 | cmd | value : address |
| 0x0ab1c | SP_DRAW_INITIATOR | 32 |  | `7:0` STATE_ID |
| 0x0ab1d | SP_KERNEL_INITIATOR | 32 |  | `7:0` STATE_ID |
| 0x0ab1e | SP_EVENT_INITIATOR | 32 |  | `6:0` EVENT : vgt_event_type<br>`23:16` STATE_ID |
| 0x0ab1f | SP_UPDATE_CNTL | 32 | cmd,compute | `0` VS_STATE : boolean<br>`1` HS_STATE : boolean<br>`2` DS_STATE : boolean<br>`3` GS_STATE : boolean<br>`4` FS_STATE : boolean<br>`5` CS_STATE : boolean |
| 0x0ab23 | SP_UNKNOWN_AB23 | 32 |  |  |
| 0x0ab30 + i*0x1, i<128 | SP_SHARED_CONSTANT_GFX[i] | 32 | draw |  |
| 0x0ae00 | SP_DBG_ECO_CNTL | 32 | init |  |
| 0x0ae01 | SP_SHADER_PROFILING | 32 |  |  |
| 0x0ae02 | SP_NC_MODE_CNTL | 32 |  |  |
| 0x0ae03 | SP_CHICKEN_BITS | 32 | init | `1` EOLM_ENABLE : boolean |
| 0x0ae04 | SP_NC_MODE_CNTL_2 | 32 | init | `3` F16_NO_INF : boolean |
| 0x0ae05 | SP_SS_CHICKEN_BITS_0 | 32 |  |  |
| 0x0ae06 | SP_ISDB_CNTL | 32 | init |  |
| 0x0ae07 | SP_PERFCTR_CNTL | 32 |  |  |
| 0x0ae08 | SP_CHICKEN_BITS_1 | 32 | init |  |
| 0x0ae09 | SP_CHICKEN_BITS_2 | 32 | init | `30` INDEPENDENT_ICACHE_MISS : boolean |
| 0x0ae0a | SP_CHICKEN_BITS_3 | 32 | init |  |
| 0x0ae0b | SP_CHICKEN_BITS_4 | 32 |  |  |
| 0x0ae0c | SP_STATUS | 32 |  |  |
| 0x0ae0e | SP_L0_PERF_TUNE | 32 |  |  |
| 0x0ae0f | SP_PERFCTR_SHADER_MASK | 32 | init | `0` VS : boolean<br>`1` HS : boolean<br>`2` DS : boolean<br>`3` GS : boolean<br>`4` FS : boolean<br>`5` CS : boolean |
| 0x0ae10 | SP_HLSQ_GC_GMEM_RANGE_MIN | 64 |  |  |
| 0x0ae12 | SP_HLSQ_LPAC_GMEM_RANGE_MIN | 64 |  |  |
| 0x0ae14 | SP_CHICKEN_BITS_5 | 32 |  |  |
| 0x0ae15 | SP_LPAC_CPI_STATUS | 32 |  |  |
| 0x0ae16 | SP_LPAC_DBG_STATUS | 32 |  |  |
| 0x0ae17 | SP_LPAC_ISDB_BATCH_COUNT | 32 |  |  |
| 0x0ae18 | SP_LPAC_ISDB_BATCH_COUNT_INCR_EN | 32 |  |  |
| 0x0ae19 | SP_LPAC_ISDB_BATCH_COUNT_SHADERS | 32 |  |  |
| 0x0ae30 | SP_ISDB_BATCH_COUNT | 32 |  |  |
| 0x0ae31 | SP_ISDB_BATCH_COUNT_INCR_EN | 32 |  |  |
| 0x0ae32 | SP_ISDB_BATCH_COUNT_SHADERS | 32 |  |  |
| 0x0ae35 | SP_ISDB_DEBUG_CONFIG | 32 |  |  |
| 0x0ae3a | SP_SELF_THROTTLE_CONTROL | 32 |  |  |
| 0x0ae3b | SP_DISPATCH_CNTL | 32 |  |  |
| 0x0ae3c | SP_SW_DEBUG_ADDR | 64 |  |  |
| 0x0ae3e | SP_ISDB_DEBUG_ADDR | 64 |  |  |
| 0x0ae52 | SP_CONTEXT_SWITCH_GFX_PREEMPTION_SAFE_MODE | 32 |  |  |
| 0x0ae60 + i*0x1, i<6 | SP_PERFCTR_HLSQ_SEL[i] | 32 |  |  |
| 0x0ae6a | SP_UNKNOWN_AE6A | 32 | init |  |
| 0x0ae6b | SP_HLSQ_TIMEOUT_THRESHOLD_DP | 32 | init |  |
| 0x0ae6c | SP_HLSQ_DBG_ECO_CNTL | 32 | init |  |
| 0x0ae6d | SP_READ_SEL | 32 |  | `3:0` SPTP<br>`7:4` USPTP<br>`15:8` STATETYPE : a7xx_statetype_id<br>`17:16` PIPE : adreno_pipe<br>`20:18` LOCATION : a7xx_state_location<br>`25:21` SLICE<br>`30:26` CONTEXT |
| 0x0ae71 | SP_DBG_CNTL | 32 |  |  |
| 0x0ae73 | SP_HLSQ_DBG_ECO_CNTL_1 | 32 |  |  |
| 0x0ae74 | SP_HLSQ_DBG_ECO_CNTL_2 | 32 |  |  |
| 0x0ae76 | SP_HLSQ_DBG_ECO_CNTL_3 | 32 |  |  |
| 0x0ae80 + i*0x1, i<36 | SP_PERFCTR_SP_SEL[i] | 32 |  |  |
| 0x0aec0 + i*0x1, i<6 | SP_PERFCTR_HLSQ_SEL_2[i] | 32 |  |  |

### 0x0b000-0x0b7ff: TPL1 (texture)

| Offset (dwords) | Register | Bits | Usage | Fields (bit range, name, type) |
|---|---|---|---|---|
| 0x0b180 | TPL1_CS_BORDER_COLOR_BASE | 64 | cmd | value : address |
| 0x0b182 | TPL1_PS_ROTATION_CNTL | 32 | cmd |  |
| 0x0b183 | TPL1_PS_SWIZZLE_CNTL | 32 | cmd |  |
| 0x0b190 | SP_UNKNOWN_B190 | 32 |  |  |
| 0x0b191 | SP_UNKNOWN_B191 | 32 |  |  |
| 0x0b2c0 | TPL1_A2D_SRC_TEXTURE_INFO | 32 | blit | `7:0` COLOR_FORMAT : a6xx_format<br>`9:8` TILE_MODE : a6xx_tile_mode<br>`11:10` COLOR_SWAP : a3xx_color_swap<br>`12` FLAGS : boolean<br>`13` SRGB : boolean<br>`15:14` SAMPLES : a3xx_msaa_samples<br>`16` FILTER : boolean<br>`17` UNK17 : boolean<br>`18` SAMPLES_AVERAGE : boolean<br>`19` UNK19 : boolean<br>`20` UNK20 : boolean<br>`21` UNK21 : boolean<br>`22` UNK22 : boolean<br>`26:23` UNK23<br>`28` UNK28 : boolean<br>`29` MUTABLEEN : boolean |
| 0x0b2c1 | TPL1_A2D_SRC_TEXTURE_SIZE | 32 | blit | `14:0` WIDTH : uint<br>`29:15` HEIGHT : uint |
| 0x0b2c2 | TPL1_A2D_SRC_TEXTURE_BASE | 64 | blit | value : address |
| 0x0b2c4 | TPL1_A2D_SRC_TEXTURE_PITCH | 32 | blit | `23:3` PITCH : uint |
| 0x0b2c5 | TPL1_A2D_SRC_TEXTURE_BASE_1 | 64 | blit | value : address |
| 0x0b2c7 | TPL1_A2D_SRC_TEXTURE_PITCH_1 | 32 | blit | value : uint |
| 0x0b2c8 | TPL1_A2D_SRC_TEXTURE_BASE_2 | 64 | blit | value : address |
| 0x0b2ca | TPL1_A2D_SRC_TEXTURE_FLAG_BASE | 64 | blit | value : address |
| 0x0b2cc | TPL1_A2D_SRC_TEXTURE_FLAG_PITCH | 32 | blit | value : uint |
| 0x0b2d1 | TPL1_A2D_WINDOW_OFFSET | 32 | cmd | `13:0` X : uint<br>`29:16` Y : uint |
| 0x0b2d2 | TPL1_A2D_BLT_CNTL | 32 | blit | `0` RAW_COPY : boolean<br>`31:29` TYPE : a6xx_tex_type |
| 0x0b2d6 | TPL1_A2D_BIN_SIZE | 32 | cmd | `9:0` BINW : uint (shr 5)<br>`26:16` BINH : uint (shr 4) |
| 0x0b2d7 | TPL1_A2D_FILTER_CNTL | 32 | blit |  |
| 0x0b300 | TPL1_RAS_MSAA_CNTL | 32 | draw | `1:0` SAMPLES : a3xx_msaa_samples<br>`3:2` UNK2 |
| 0x0b301 | TPL1_DEST_MSAA_CNTL | 32 | draw | `1:0` SAMPLES : a3xx_msaa_samples<br>`2` MSAA_DISABLE : boolean |
| 0x0b302 | TPL1_GFX_BORDER_COLOR_BASE | 64 | cmd | value : address |
| 0x0b304 | TPL1_BIN_SIZE | 32 | cmd | `9:0` BINW : uint (shr 5)<br>`26:16` BINH : uint (shr 4) |
| 0x0b307 | TPL1_WINDOW_OFFSET | 32 | cmd | `13:0` X : uint<br>`29:16` Y : uint |
| 0x0b309 | TPL1_MODE_CNTL | 32 | cmd | `1:0` ISAMMODE : a6xx_isam_mode<br>`2` TEXCOORDROUNDMODE : a6xx_coord_round<br>`4:3` ARRAYCOORDROUNDMODE : a6xx_coord_round<br>`5` NEARESTMIPSNAP : a6xx_nearest_mode<br>`6` SAMPLEREPLICATE : boolean<br>`7` DESTDATATYPEOVERRIDE : boolean<br>`8` PACK_SAMP_REDUCED_PRECISION : boolean<br>`12` CLAMP_DISABLE : boolean |
| 0x0b310 | SP_UNKNOWN_B310 | 32 | cmd |  |
| 0x0b600 | TPL1_DBG_ECO_CNTL | 32 | init |  |
| 0x0b602 | TPL1_DBG_ECO_CNTL1 | 32 | init | `18` TP_UBWC_FLAG_HINT : boolean |
| 0x0b604 | TPL1_NC_MODE_CNTL | 32 |  | `0` MODE : boolean<br>`2:1` LOWER_BIT : uint<br>`3` MIN_ACCESS_LENGTH : boolean<br>`4` UPPER_BIT : uint<br>`7:6` UNK6 |
| 0x0b606 + i*0x1, i<25 | TPL1_BICUBIC_WEIGHTS_TABLE[i] | 32 |  |  |
| 0x0b620 + i*0x1, i<20 | TPL1_PERFCTR_TP_SEL[i] | 32 |  |  |

### 0x0b800-0x0bfff: HLSQ / SP

| Offset (dwords) | Register | Bits | Usage | Fields (bit range, name, type) |
|---|---|---|---|---|
| 0x0b820 | HLSQ_LOAD_STATE_GEOM_CMD | 32 |  |  |
| 0x0b821 | HLSQ_LOAD_STATE_GEOM_EXT_SRC_ADDR | 64 |  | value : address |
| 0x0b823 | HLSQ_LOAD_STATE_GEOM_DATA | 32 |  |  |
| 0x0b9a0 | HLSQ_LOAD_STATE_FRAG_CMD | 32 |  |  |
| 0x0b9a1 | HLSQ_LOAD_STATE_FRAG_EXT_SRC_ADDR | 64 |  | value : address |
| 0x0b9a3 | HLSQ_LOAD_STATE_FRAG_DATA | 32 |  |  |
| 0x0bd80 | HLSQ_2D_EVENT_CMD | 32 |  | `6:0` EVENT : vgt_event_type<br>`15:8` STATE_ID |
| 0x0be08 | HLSQ_UNKNOWN_BE08 | 32 |  |  |
| 0x0be10 + i*0x1, i<6 | HLSQ_PERFCTR_HLSQ_SEL[i] | 32 |  |  |

### 0x0c000-0x0ffff: Other context state (0xc000 and above)

| Offset (dwords) | Register | Bits | Usage | Fields (bit range, name, type) |
|---|---|---|---|---|
| 0x0c000 | SP_AHB_READ_APERTURE | 32 |  |  |
| 0x0c800 | HLSQ_DBG_AHB_READ_APERTURE | 32 |  |  |
| 0x0d000 | HLSQ_DBG_READ_SEL | 32 |  |  |
| 0x0d600 | CP_EVENT_START | 32 |  | `7:0` STATE_ID |
| 0x0d601 | CP_EVENT_END | 32 |  | `7:0` STATE_ID |
| 0x0d700 | CP_2D_EVENT_START | 32 |  | `7:0` STATE_ID |
| 0x0d701 | CP_2D_EVENT_END | 32 |  | `7:0` STATE_ID |
| 0x0f400 | RBBM_SECVID_TRUST_CNTL | 32 |  |  |
| 0x0f800 | RBBM_SECVID_TSB_TRUSTED_BASE | 64 |  |  |
| 0x0f802 | RBBM_SECVID_TSB_TRUSTED_SIZE | 32 |  |  |
| 0x0f803 | RBBM_SECVID_TSB_CNTL | 32 |  |  |
| 0x0fc00 | RBBM_SECVID_TSB_STATUS | 64 |  |  |

### Shared bit layouts

Bit layouts used by more than one register above.

#### a6xx_a2d_blt_cntl

| Bits | Field |
|---|---|
| 2:0 | ROTATE : a6xx_rotation |
| 3 | OVERWRITEEN : boolean |
| 6:4 | UNK4 |
| 7 | SOLID_COLOR : boolean |
| 15:8 | COLOR_FORMAT : a6xx_format |
| 16 | SCISSOR : boolean |
| 18:17 | UNK17 |
| 19 | IS_SRC_YUV : boolean |
| 23:20 | MASK |
| 26:24 | IFMT : adreno_2d_ifmt |
| 27 | FULL_RANGE_YUV : boolean |
| 28 | LINEAR_YUV : boolean |
| 29 | RASTER_MODE : a6xx_raster_mode |
| 30 | COPY : boolean |

#### a6xx_gs_param_0

| Bits | Field |
|---|---|
| 7:0 | GS_VERTICES_OUT : uint |
| 14:10 | GS_INVOCATIONS : uint |
| 15 | LINELENGTHEN : boolean |
| 17:16 | GS_OUTPUT : a6xx_tess_output |
| 18 | UNK18 |

#### a6xx_pc_cntl

| Bits | Field |
|---|---|
| 0 | PRIMITIVE_RESTART : boolean |
| 1 | PROVOKING_VTX_LAST : boolean |
| 2 | D3D_VERTEX_ORDERING : boolean |
| 3 | UNK3 : boolean |

#### a6xx_pc_xs_cntl

| Bits | Field |
|---|---|
| 7:0 | STRIDE_IN_VPC : uint |
| 8 | PSIZE : boolean |
| 9 | LAYER : boolean |
| 10 | VIEW : boolean |
| 11 | PRIMITIVE_ID : boolean |
| 23:16 | CLIP_MASK : uint |
| 24 | SHADINGRATE : boolean |

#### a6xx_programmable_msaa_pos

| Bits | Field |
|---|---|
| 3:0 | SAMPLE_0_X : fixed (radix 4) |
| 7:4 | SAMPLE_0_Y : fixed (radix 4) |
| 11:8 | SAMPLE_1_X : fixed (radix 4) |
| 15:12 | SAMPLE_1_Y : fixed (radix 4) |
| 19:16 | SAMPLE_2_X : fixed (radix 4) |
| 23:20 | SAMPLE_2_Y : fixed (radix 4) |
| 27:24 | SAMPLE_3_X : fixed (radix 4) |
| 31:28 | SAMPLE_3_Y : fixed (radix 4) |

#### a6xx_sp_xs_cntl_0

| Bits | Field |
|---|---|
| 0 | THREADMODE : a3xx_threadmode |
| 6:1 | HALFREGFOOTPRINT : uint |
| 12:7 | FULLREGFOOTPRINT : uint |
| 19:13 | BRANCHSTACK : uint |
| 20 | THREADSIZE : a6xx_threadsize |
| 21 | UNK21 : boolean |
| 22 | COMPUTERRMODEEN : boolean |
| 23 | EARLYPREAMBLE : boolean |
| 27 | FULLREGFOOTPRINT_LSB : uint |
| 30 | HALFREGFOOTPRINT_LSB : uint |
| 31 | MERGEDREGS : boolean |

#### a6xx_sp_xs_config

| Bits | Field |
|---|---|
| 0 | BINDLESS_TEX : boolean |
| 1 | BINDLESS_SAMP : boolean |
| 2 | BINDLESS_UAV : boolean |
| 3 | BINDLESS_UBO : boolean |
| 8 | ENABLED : boolean |
| 16:9 | NTEX : uint |
| 21:17 | NSAMP : uint |
| 28:22 | NUAV : uint |

#### a6xx_vpc_xs_cntl

| Bits | Field |
|---|---|
| 7:0 | STRIDE_IN_VPC : uint |
| 15:8 | POSITIONLOC : uint |
| 23:16 | PSIZELOC : uint |
| 27:24 | EXTRAPOS : uint |

#### a8xx_bin_cntl

| Bits | Field |
|---|---|
| 9:0 | BINW : uint (shr 5) |
| 13:11 | RENDER_MODE : a6xx_render_mode |
| 26:16 | BINH : uint (shr 4) |
| 30:28 | LRZ_FEEDBACK_ZMODE_MASK : a6xx_lrz_feedback_mask |
| 31 | FORCE_LRZ_WRITE_DIS : boolean |
