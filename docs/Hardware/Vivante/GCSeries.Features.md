# Vivante GC series: feature words and hardware database

Generated companion to [GCSeries.md](GCSeries.md). Sources: Mesa `src/etnaviv/hw/common.xml.h`,
`src/etnaviv/drm/etnaviv_gpu.c`, `src/etnaviv/hwdb/etna_hwdb.c` and `src/etnaviv/hwdb/*/gc_feature_database.h`;
Linux `drivers/gpu/drm/etnaviv/etnaviv_hwdb.c`.

## Chip model numbers (HI_CHIP_MODEL)

| Model | Name |
|---|---|
| 0x200 | GC200 |
| 0x300 | GC300 |
| 0x320 | GC320 |
| 0x328 | GC328 |
| 0x350 | GC350 |
| 0x355 | GC355 |
| 0x400 | GC400 |
| 0x410 | GC410 |
| 0x420 | GC420 |
| 0x428 | GC428 |
| 0x450 | GC450 |
| 0x500 | GC500 |
| 0x520 | GC520 |
| 0x530 | GC530 |
| 0x600 | GC600 |
| 0x620 | GC620 |
| 0x700 | GC700 |
| 0x800 | GC800 |
| 0x860 | GC860 |
| 0x880 | GC880 |
| 0x900 | GC900 |
| 0x1000 | GC1000 |
| 0x1500 | GC1500 |
| 0x2000 | GC2000 |
| 0x2100 | GC2100 |
| 0x2200 | GC2200 |
| 0x2500 | GC2500 |
| 0x3000 | GC3000 |
| 0x4000 | GC4000 |
| 0x5000 | GC5000 |
| 0x5200 | GC5200 |
| 0x6400 | GC6400 |
| 0x7000 | GC7000 |
| 0x7400 | GC7400 |
| 0x8000 | GC8000 |
| 0x8100 | GC8100 |
| 0x8200 | GC8200 |
| 0x8400 | GC8400 |

## Feature words

Word 0 (`chipFeatures`) is HI_CHIP_FEATURE (0x1C). Minor words 0..5 are read from HI_CHIP_MINOR_FEATURE_0..5; words
6..12 exist only in hardware database entries (the kernel table or the vendor database), since the chips that need them
are identified by model and revision. The kernel passes word n to user space as GET_PARAM 0x03 + n
(FEATURES_0 = 0x03 ... FEATURES_12 = 0x0F). The "Mesa feature" column is the driver capability that Mesa derives from
the bit when it reads the words from the kernel; empty means no user-space consumer in the reference trees.

### chipFeatures (uAPI FEATURES_0, param 0x03; HI_CHIP_FEATURE)

| Bit | Name | Mesa feature |
|---|---|---|
| 0 | FAST_CLEAR | FAST_CLEAR |
| 1 | SPECIAL_ANTI_ALIASING |  |
| 2 | PIPE_3D | PIPE_3D |
| 3 | DXT_TEXTURE_COMPRESSION | DXT_TEXTURE_COMPRESSION |
| 4 | DEBUG_MODE |  |
| 5 | Z_COMPRESSION |  |
| 6 | YUV420_SCALER |  |
| 7 | MSAA | MSAA |
| 8 | DC |  |
| 9 | PIPE_2D |  |
| 10 | ETC1_TEXTURE_COMPRESSION | ETC1_TEXTURE_COMPRESSION |
| 11 | FAST_SCALER |  |
| 12 | HIGH_DYNAMIC_RANGE |  |
| 13 | YUV420_TILER | YUV420_TILER |
| 14 | MODULE_CG |  |
| 15 | MIN_AREA |  |
| 16 | NO_EARLY_Z | NO_EARLY_Z |
| 17 | NO_422_TEXTURE |  |
| 18 | BUFFER_INTERLEAVING |  |
| 19 | BYTE_WRITE_2D |  |
| 20 | NO_SCALER |  |
| 21 | YUY2_AVERAGING |  |
| 22 | HALF_PE_CACHE |  |
| 23 | HALF_TX_CACHE |  |
| 24 | YUY2_RENDER_TARGET |  |
| 25 | MEM32 |  |
| 26 | PIPE_VG |  |
| 27 | VGTS |  |
| 28 | FE20 |  |
| 29 | BYTE_WRITE_3D |  |
| 30 | RS_YUV_TARGET |  |
| 31 | 32_BIT_INDICES | 32_BIT_INDICES |

### chipMinorFeatures0 (uAPI FEATURES_1, param 0x04; HI_CHIP_MINOR_FEATURE_0)

| Bit | Name | Mesa feature |
|---|---|---|
| 0 | FLIP_Y |  |
| 1 | DUAL_RETURN_BUS |  |
| 2 | ENDIANNESS_CONFIG |  |
| 3 | TEXTURE_8K | TEXTURE_8K |
| 4 | CORRECT_TEXTURE_CONVERTER |  |
| 5 | SPECIAL_MSAA_LOD |  |
| 6 | FAST_CLEAR_FLUSH |  |
| 7 | 2DPE20 |  |
| 8 | CORRECT_AUTO_DISABLE |  |
| 9 | RENDERTARGET_8K | RENDERTARGET_8K |
| 10 | 2BITPERTILE | 2BITPERTILE |
| 11 | SEPARATE_TILE_STATUS_WHEN_INTERLEAVED |  |
| 12 | SUPER_TILED | SUPER_TILED |
| 13 | VG_20 |  |
| 14 | TS_EXTENDED_COMMANDS |  |
| 15 | COMPRESSION_FIFO_FIXED |  |
| 16 | HAS_SIGN_FLOOR_CEIL | HAS_SIGN_FLOOR_CEIL |
| 17 | VG_FILTER |  |
| 18 | VG_21 |  |
| 19 | SHADER_HAS_W |  |
| 20 | HAS_SQRT_TRIG | HAS_SQRT_TRIG |
| 21 | MORE_MINOR_FEATURES |  |
| 22 | MC20 | MC20 |
| 23 | MSAA_SIDEBAND |  |
| 24 | BUG_FIXES0 |  |
| 25 | VAA |  |
| 26 | BYPASS_IN_MSAA |  |
| 27 | HZ |  |
| 28 | NEW_TEXTURE |  |
| 29 | 2D_A8_TARGET |  |
| 30 | CORRECT_STENCIL |  |
| 31 | ENHANCE_VR |  |

### chipMinorFeatures1 (uAPI FEATURES_2, param 0x05; HI_CHIP_MINOR_FEATURE_1)

| Bit | Name | Mesa feature |
|---|---|---|
| 0 | RSUV_SWIZZLE |  |
| 1 | V2_COMPRESSION |  |
| 2 | VG_DOUBLE_BUFFER |  |
| 3 | EXTRA_EVENT_STATES |  |
| 4 | NO_STRIPING_NEEDED |  |
| 5 | TEXTURE_STRIDE |  |
| 6 | BUG_FIXES3 |  |
| 7 | AUTO_DISABLE | AUTO_DISABLE |
| 8 | AUTO_RESTART_TS |  |
| 9 | DISABLE_PE_GATING |  |
| 10 | L2_WINDOWING |  |
| 11 | HALF_FLOAT | HALF_FLOAT |
| 12 | PIXEL_DITHER |  |
| 13 | TWO_STENCIL_REFERENCE |  |
| 14 | EXTENDED_PIXEL_FORMAT |  |
| 15 | CORRECT_MIN_MAX_DEPTH |  |
| 16 | 2D_DITHER |  |
| 17 | BUG_FIXES5 |  |
| 18 | NEW_2D |  |
| 19 | NEW_FP |  |
| 20 | TEXTURE_HALIGN | TEXTURE_HALIGN |
| 21 | NON_POWER_OF_TWO | NON_POWER_OF_TWO |
| 22 | LINEAR_TEXTURE_SUPPORT | LINEAR_TEXTURE_SUPPORT |
| 23 | HALTI0 | HALTI0 |
| 24 | CORRECT_OVERFLOW_VG |  |
| 25 | NEGATIVE_LOG_FIX |  |
| 26 | RESOLVE_OFFSET |  |
| 27 | OK_TO_GATE_AXI_CLOCK |  |
| 28 | MMU_VERSION | MMU_VERSION |
| 29 | WIDE_LINE | WIDE_LINE |
| 30 | BUG_FIXES6 |  |
| 31 | FC_FLUSH_STALL |  |

### chipMinorFeatures2 (uAPI FEATURES_3, param 0x06; HI_CHIP_MINOR_FEATURE_2)

| Bit | Name | Mesa feature |
|---|---|---|
| 0 | LINE_LOOP | LINE_LOOP |
| 1 | LOGIC_OP | LOGIC_OP |
| 2 | SEAMLESS_CUBE_MAP | SEAMLESS_CUBE_MAP |
| 3 | SUPERTILED_TEXTURE | SUPERTILED_TEXTURE |
| 4 | LINEAR_PE | LINEAR_PE |
| 5 | RECT_PRIMITIVE |  |
| 6 | COMPOSITION |  |
| 7 | CORRECT_AUTO_DISABLE_COUNT |  |
| 8 | PE_SWIZZLE |  |
| 9 | END_EVENT |  |
| 10 | S1S8 |  |
| 11 | HALTI1 | HALTI1 |
| 12 | RGB888 |  |
| 13 | TX__YUV_ASSEMBLER |  |
| 14 | DYNAMIC_FREQUENCY_SCALING |  |
| 15 | TX_FILTER |  |
| 16 | FULL_DIRECTFB |  |
| 17 | 2D_TILING |  |
| 18 | THREAD_WALKER_IN_PS |  |
| 19 | TILE_FILLER |  |
| 20 | YUV_STANDARD |  |
| 21 | 2D_MULTI_SOURCE_BLIT |  |
| 22 | YUV_CONVERSION |  |
| 23 | FLUSH_FIXED_2D |  |
| 24 | INTERLEAVER |  |
| 25 | MIXED_STREAMS |  |
| 26 | 2D_420_L2CACHE |  |
| 27 | BUG_FIXES7 |  |
| 28 | 2D_NO_INDEX8_BRUSH |  |
| 29 | TEXTURE_TILED_READ | TEXTURE_TILED_READ |
| 30 | DECOMPRESS_Z16 |  |
| 31 | BUG_FIXES8 | BUG_FIXES8 |

### chipMinorFeatures3 (uAPI FEATURES_4, param 0x07; HI_CHIP_MINOR_FEATURE_3)

| Bit | Name | Mesa feature |
|---|---|---|
| 0 | ROTATION_STALL_FIX |  |
| 1 | OCL_ONLY |  |
| 2 | 2D_MULTI_SOURCE_BLT_EX |  |
| 3 | INSTRUCTION_CACHE | INSTRUCTION_CACHE |
| 4 | GEOMETRY_SHADER |  |
| 5 | TEX_COMPRESSION_SUPERTILED |  |
| 6 | GENERICS |  |
| 7 | BUG_FIXES9 |  |
| 8 | FAST_MSAA |  |
| 9 | WCLIP |  |
| 10 | BUG_FIXES10 |  |
| 11 | UNIFIED_SAMPLERS | UNIFIED_SAMPLERS |
| 12 | BUG_FIXES11 |  |
| 13 | PERFORMANCE_COUNTERS |  |
| 14 | HAS_FAST_TRANSCENDENTALS | HAS_FAST_TRANSCENDENTALS |
| 15 | BUG_FIXES12 |  |
| 16 | BUG_FIXES13 |  |
| 17 | DE_ENHANCEMENTS1 |  |
| 18 | ACE |  |
| 19 | TX_ENHANCEMENTS1 |  |
| 20 | SH_ENHANCEMENTS1 |  |
| 21 | SH_ENHANCEMENTS2 |  |
| 22 | PE_ENHANCEMENTS1 |  |
| 23 | 2D_FC_SOURCE |  |
| 24 | BUG_FIXES_14 |  |
| 25 | POWER_OPTIMIZATIONS_0 |  |
| 26 | NEW_HZ |  |
| 27 | PE_DITHER_FIX | PE_DITHER_FIX |
| 28 | DE_ENHANCEMENTS3 |  |
| 29 | SH_ENHANCEMENTS3 |  |
| 30 | SH_ENHANCEMENTS4 |  |
| 31 | TX_ENHANCEMENTS2 |  |

### chipMinorFeatures4 (uAPI FEATURES_5, param 0x08; HI_CHIP_MINOR_FEATURE_4)

| Bit | Name | Mesa feature |
|---|---|---|
| 0 | FE_ENHANCEMENTS1 |  |
| 1 | PE_ENHANCEMENTS2 |  |
| 2 | FRUSTUM_CLIP_FIX |  |
| 3 | DE_NO_GAMMA |  |
| 4 | PA_ENHANCEMENTS_2 |  |
| 5 | 2D_GAMMA |  |
| 6 | SINGLE_BUFFER | SINGLE_BUFFER |
| 7 | HI_ENHANCEMENTS_1 |  |
| 8 | TX_ENHANCEMENTS_3 |  |
| 9 | SH_ENHANCEMENTS_5 |  |
| 10 | FE_ENHANCEMENTS_2 |  |
| 11 | TX_LERP_PRECISION_FIX |  |
| 12 | 2D_COLOR_SPACE_CONVERSION |  |
| 13 | TEXTURE_ASTC | TEXTURE_ASTC |
| 14 | PE_ENHANCEMENTS_4 |  |
| 15 | MC_ENHANCEMENTS_1 |  |
| 16 | HALTI2 | HALTI2 |
| 17 | 2D_MIRROR_EXTENSION |  |
| 18 | SMALL_MSAA | SMALL_MSAA |
| 19 | BUG_FIXES_17 |  |
| 20 | NEW_RA |  |
| 21 | 2D_OPF_YUV_OUTPUT |  |
| 22 | 2D_MULTI_SOURCE_BLT_EX2 |  |
| 23 | NO_USER_CSC |  |
| 24 | ZFIXES |  |
| 25 | BUG_FIXES18 | BUG_FIXES18 |
| 26 | 2D_COMPRESSION |  |
| 27 | PROBE |  |
| 28 | MEDIUM_PRECISION |  |
| 29 | 2D_SUPER_TILE_VERSION |  |
| 30 | BUG_FIXES19 |  |
| 31 | SH_ENHANCEMENTS6 |  |

### chipMinorFeatures5 (uAPI FEATURES_6, param 0x09; HI_CHIP_MINOR_FEATURE_5)

| Bit | Name | Mesa feature |
|---|---|---|
| 0 | SH_ENHANCEMENTS7 |  |
| 1 | BUG_FIXES20 |  |
| 2 | DE_ADDRESS_40 |  |
| 3 | MINI_MMU_FIX |  |
| 4 | EEZ |  |
| 5 | BUG_FIXES21 |  |
| 6 | EXTRA_VG_CAPS |  |
| 7 | MULTI_SRC_V15 |  |
| 8 | BUG_FIXES22 |  |
| 9 | HALTI3 | HALTI3 |
| 10 | TESSELATION_SHADERS |  |
| 11 | 2D_ONE_PASS_FILTER_TAP |  |
| 12 | MULTI_SRC_V2_STR_QUAD |  |
| 13 | SEPARATE_SRC_DST |  |
| 14 | HALTI4 | HALTI4 |
| 15 | RA_WRITE_DEPTH | RA_WRITE_DEPTH |
| 16 | ANDROID_ONLY |  |
| 17 | HAS_PRODUCTID |  |
| 18 | TX_SUPPORT_DEC |  |
| 19 | S8_MSAA_COMPRESSION |  |
| 20 | PE_DITHER_FIX2 |  |
| 21 | L2_CACHE_REMOVE |  |
| 22 | FE_ALLOW_RND_VTX_CNT |  |
| 23 | CUBE_MAP_FL28 |  |
| 24 | TX_6BIT_FRAC |  |
| 25 | FE_ALLOW_STALL_PREFETCH_ENG |  |
| 26 | THIRD_PARTY_COMPRESSION |  |
| 27 | RS_DEPTHSTENCIL_NATIVE_SUPPORT |  |
| 28 | V2_MSAA_COMP_FIX |  |
| 29 | HALTI5 | HALTI5 |
| 30 | EVIS |  |
| 31 | BLT_ENGINE | BLT_ENGINE |

### chipMinorFeatures6 (uAPI FEATURES_7, param 0x0A; database only)

| Bit | Name | Mesa feature |
|---|---|---|
| 0 | BUG_FIXES_23 |  |
| 1 | BUG_FIXES_24 |  |
| 2 | DEC |  |
| 3 | VS_TILE_NV12 |  |
| 4 | VS_TILE_NV12_10BIT |  |
| 5 | RENDER_TARGET_8 |  |
| 6 | TEX_LOD_FLOW_CORR |  |
| 7 | FACE_LOD |  |
| 8 | MULTI_CORE_SEMAPHORE_STALL_V2 |  |
| 9 | VMSAA |  |
| 10 | CHIP_ENABLE_LINK |  |
| 11 | MULTI_SRC_BLT_1_5_ENHANCEMENT |  |
| 12 | MULTI_SRC_BLT_BILINEAR_FILTER |  |
| 13 | RA_HZEZ_CLOCK_CONTROL |  |
| 14 | CACHE128B256BPERLINE | CACHE128B256BPERLINE |
| 15 | V4_COMPRESSION | V4_COMPRESSION |
| 16 | PE2D_MAJOR_SUPER_TILE |  |
| 17 | PE_32BPC_COLORMASK_FIX | PE_32BPC_COLORMASK_FIX |
| 18 | ALPHA_BLENDING_OPT |  |
| 19 | NEW_GPIPE | NEW_GPIPE |
| 20 | PIPELINE_32_ATTRIBUTES |  |
| 21 | MSAA_SHADING |  |
| 22 | NO_ANISTRO_FILTER |  |
| 23 | NO_ASTC | NO_ASTC |
| 24 | NO_DXT |  |
| 25 | HWTFB |  |
| 26 | RA_DEPTH_WRITE_MSAA1X_FIX |  |
| 27 | EZHZ_CLOCKGATE_FIX |  |
| 28 | SH_SNAP2PAGE_FIX |  |
| 29 | SH_HALFDEPENDENCY_FIX |  |
| 30 | USC_MCFILL_FIX |  |
| 31 | TPG_TCPERF_FIX |  |

### chipMinorFeatures7 (uAPI FEATURES_8, param 0x0B; database only)

| Bit | Name | Mesa feature |
|---|---|---|
| 0 | USC_MDFIFO_OVERFLOW_FIX |  |
| 1 | SH_TEXLD_BARRIER_IN_CS_FIX |  |
| 2 | RS_NEW_BASEADDR | RS_NEW_BASEADDR |
| 3 | PE_8BPP_DUALPIPE_FIX |  |
| 4 | SH_ADVANCED_INSTR |  |
| 5 | SH_FLAT_INTERPOLATION_DUAL16_FIX |  |
| 6 | USC_CONTINUOUS_FLUS_FIX |  |
| 7 | SH_SUPPORT_V4 |  |
| 8 | SH_SUPPORT_ALPHA_KILL |  |
| 9 | PE_NO_ALPHA_TEST | PE_NO_ALPHA_TEST |
| 10 | TX_LOD_NEAREST_SELECT |  |
| 11 | SH_FIX_LDEXP |  |
| 12 | SUPPORT_MOVAI |  |
| 13 | SH_SNAP2PAGE_MAXPAGES_FIX |  |
| 14 | PE_RGBA16I_FIX | PE_RGBA16I_FIX |
| 15 | BLT_8bpp_256TILE_FC_FIX | BLT_8BPP_256TILE_FC_FIX |
| 16 | PE_64BIT_FENCE_FIX |  |
| 17 | USC_FULL_CACHE_FIX |  |
| 18 | TX_YUV_ASSEMBLER_10BIT |  |
| 19 | FE_32BIT_INDEX_FIX |  |
| 20 | BLT_64BPP_MASKED_CLEAR_FIX | BLT_64BPP_MASKED_CLEAR_FIX |
| 21 | BIT_SECURITY |  |
| 22 | BIT_ROBUSTNESS |  |
| 23 | USC_ATOMIC_FIX |  |
| 24 | SH_PSO_MSAA1x_FIX |  |
| 25 | BIT_USC_VX_PERF_FIX |  |
| 26 | EVIS_NO_ABSDIFF |  |
| 27 | EVIS_NO_BITREPLACE |  |
| 28 | EVIS_NO_BOXFILTER |  |
| 29 | EVIS_NO_CORDIAC |  |
| 30 | EVIS_NO_DP32 |  |
| 31 | EVIS_NO_FILTER |  |

### chipMinorFeatures8 (uAPI FEATURES_9, param 0x0C; database only)

| Bit | Name | Mesa feature |
|---|---|---|
| 0 | EVIS_NO_IADD |  |
| 1 | EVIS_NO_SELECTADD |  |
| 2 | EVIS_LERP_7OUTPUT |  |
| 3 | EVIS_ACCSQ_8OUTPUT |  |
| 4 | USC_GOS_ADDR_FIX |  |
| 5 | TX_8BIT_UVFRAC |  |
| 6 | TX_DESC_CACHE_CLOCKGATE_FIX |  |
| 7 | RSBLT_MSAA_DECOMPRESSION |  |
| 8 | TX_INTEGER_COORDINATE |  |
| 9 | DRAWID |  |
| 10 | PSIO_SAMPLEMASK_IN_R0ZW_FIX |  |
| 11 | TX_INTEGER_COORDINATE_V2 | TX_INTEGER_COORDINATE_V2 |
| 12 | MULTI_CORE_BLOCK_SET_CONFIG |  |
| 13 | VG_RESOLVE_ENGINE |  |
| 14 | VG_PE_COLOR_KEY |  |
| 15 | VG_IM_INDEX_FORMAT |  |
| 16 | SNAPPAGE_CMD |  |
| 17 | SH_NO_INDEX_CONST_ON_A0 |  |
| 18 | SH_NO_ONECONST_LIMIT | SH_NO_ONECONST_LIMIT |
| 19 | SH_IMG_LDST_ON_TEMP |  |
| 20 | COMPUTE_ONLY |  |
| 21 | SH_IMG_LDST_CLAMP |  |
| 22 | SH_ICACHE_ALLOC_COUNT_FIX |  |
| 23 | SH_ICACHE_PREFETCH |  |
| 24 | PE2D_SEPARATE_CACHE |  |
| 25 | VG_AYUV_INPUT_OUTPUT |  |
| 26 | VG_DOUBLE_IMAGE |  |
| 27 | VG_RECTANGLE_STRIPE_MODE |  |
| 28 | VG_MMU |  |
| 29 | VG_IM_FILTER |  |
| 30 | VG_IM_YUV_PACKET |  |
| 31 | VG_IM_YUV_PLANAR |  |

### chipMinorFeatures9 (uAPI FEATURES_10, param 0x0D; database only)

| Bit | Name | Mesa feature |
|---|---|---|
| 0 | VG_PE_YUV_PACKET |  |
| 1 | VG_COLOR_PRECISION_8_BIT |  |
| 2 | PE_MSAA_OQ_FIX |  |
| 3 | PSIO_MSAA_CL_FIX |  |
| 4 | USC_DEFER_FILL_FIX |  |
| 5 | SH_CLOCK_GATE_FIX |  |
| 6 | FE_NEED_DUMMYDRAW |  |
| 7 | PE2D_LINEAR_YUV420_OUTPUT |  |
| 8 | PE2D_LINEAR_YUV420_10BIT |  |
| 9 | MULTI_CLUSTER |  |
| 10 | VG_TS_CULLING |  |
| 11 | VG_FP25 |  |
| 12 | SH_MULTI_WG_PACK |  |
| 13 | SH_DUAL16_SAMPLEMASK_ZW |  |
| 14 | TPG_TRIVIAL_MODE_FIX |  |
| 15 | TX_ASTC_MULTISLICE_FIX |  |
| 16 | FE_ROBUST_FIX |  |
| 17 | SH_GPIPE_ACCESS_FULLTEMPS |  |
| 18 | PSIO_INTERLOCK |  |
| 19 | PA_WIDELINE_FIX |  |
| 20 | WIDELINE_HELPER_FIX |  |
| 21 | G2D_3RD_PARTY_COMPRESSION_1_1 |  |
| 22 | TX_FLUSH_L1CACHE |  |
| 23 | PE_DITHER_FIX2 |  |
| 24 | G2D_DEC400 |  |
| 25 | SH_TEXLD_U_FIX |  |
| 26 | MC_FCCACHE_BYTEMASK |  |
| 27 | SH_MULTI_WG_PACK_FIX |  |
| 28 | DC_OVERLAY_SCALING |  |
| 29 | DC_SOURCE_ROTATION |  |
| 30 | DC_TILED |  |
| 31 | DC_YUV_L1 |  |

### chipMinorFeatures10 (uAPI FEATURES_11, param 0x0E; database only)

| Bit | Name | Mesa feature |
|---|---|---|
| 0 | DC_D30_OUTPUT |  |
| 1 | DC_MMU |  |
| 2 | DC_COMPRESSION |  |
| 3 | DC_QOS |  |
| 4 | PE_ADVANCE_BLEND_PART0 |  |
| 5 | FE_PATCHLIST_FETCH_FIX |  |
| 6 | RA_CG_FIX |  |
| 7 | EVIS_VX2 |  |
| 8 | NN_FLOAT |  |
| 9 | DEC400 | DEC400 |
| 10 | LS_SUPPORT_PERCOMP_DEPENDENCY |  |
| 11 | TP_ENGINE |  |
| 12 | MULTI_CORE_BLOCK_SET_CONFIG2 |  |
| 13 | PE_VMSAA_COVERAGE_CACHE_FIX |  |
| 14 | SECURITY_AHB |  |
| 15 | MULTICORE_SEMAPHORESTALL_V3 |  |
| 16 | SMALLBATCH |  |
| 17 | SH_CMPLX |  |
| 18 | SH_IDIV0_SWZL_EHS |  |
| 19 | TX_LERP_LESS_BIT |  |
| 20 | SH_GM_ENDIAN |  |
| 21 | SH_GM_USC_UNALLOC |  |
| 22 | SH_END_OF_BB |  |
| 23 | VIP_V7 |  |
| 24 | TX_BORDER_CLAMP_FIX | TX_BORDER_CLAMP_FIX |
| 25 | SH_IMG_LD_LASTPIXEL_FIX |  |
| 26 | ASYNC_BLT |  |
| 27 | ASYNC_FE_FENCE_FIX |  |
| 28 | PSCS_THROTTLE |  |
| 29 | SEPARATE_LS |  |
| 30 | MCFE |  |
| 31 | WIDELINE_TRIANGLE_EMU | WIDELINE_TRIANGLE_EMU |

### chipMinorFeatures11 (uAPI FEATURES_12, param 0x0F; database only)

| Bit | Name | Mesa feature |
|---|---|---|
| 0 | VG_RESOLUTION_8K |  |
| 1 | FENCE_32BIT |  |
| 2 | FENCE_64BIT |  |
| 3 | NN_INTERLEVE8 |  |
| 4 | TP_REORDER |  |
| 5 | PE_DEPTH_ONLY_OQFIX |  |

### chipMinorFeatures12 (no uAPI parameter; database only)

| Bit | Name | Mesa feature |
|---|---|---|
| 5 | G2D_DEC400EX |  |

## Other common constants (common.xml.h)

| Name | Value |
|---|---|
| PIPE_ID_PIPE_3D | 0x0 |
| PIPE_ID_PIPE_2D | 0x1 |
| SYNC_RECIPIENT_FE | 0x1 |
| SYNC_RECIPIENT_RA | 0x5 |
| SYNC_RECIPIENT_PE | 0x7 |
| SYNC_RECIPIENT_DE | 0xB |
| SYNC_RECIPIENT_BLT | 0x10 |
| ENDIAN_MODE_NO_SWAP | 0x0 |
| ENDIAN_MODE_SWAP_16 | 0x1 |
| ENDIAN_MODE_SWAP_32 | 0x2 |
| RGBA_BITS_R | 0x1 |
| RGBA_BITS_G | 0x2 |
| RGBA_BITS_B | 0x4 |
| RGBA_BITS_A | 0x8 |

## Kernel hardware database

Chips whose feature registers are incomplete or wrong. When model and revision match, and product id, customer id and
eco id match or are ~0U in the entry, the kernel takes every value below instead of reading HI_CHIP_FEATURE,
HI_CHIP_MINOR_FEATURE_n and HI_CHIP_SPECS_n (then restores the real product, customer and eco ids).

| Field | 0x400/0x4652 | 0x520/0x5341 | 0x7000/0x6202 | 0x7000/0x6203 | 0x7000/0x6204 | 0x7000/0x6214 | 0x8000/0x6205 | 0x8000/0x7120 | 0x8000/0x8002 |
|---|---|---|---|---|---|---|---|---|---|
| model | 0x400 | 0x520 | 0x7000 | 0x7000 | 0x7000 | 0x7000 | 0x8000 | 0x8000 | 0x8000 |
| revision | 0x4652 | 0x5341 | 0x6202 | 0x6203 | 0x6204 | 0x6214 | 0x6205 | 0x7120 | 0x8002 |
| product_id | 0x70001 | 0x5202 | 0x70003 | 0x70003 | ~0U | ~0U | 0x80003 | 0x45080009 | 0x5080009 |
| customer_id | 0x100 | 0x204 | 0 | 0x4 | ~0U | ~0U | 0x15 | 0x88 | 0x9f |
| eco_id | 0 | 0 | 0 | 0 | 0 | ~0U | 0 | 0 | 0x6000000 |
| stream_count | 4 | 1 | 8 | 16 | 16 | 16 | 16 | 8 | 8 |
| register_max | 64 | 64 | 64 | 64 | 64 | 64 | 64 | 64 | 64 |
| thread_count | 128 | 256 | 512 | 512 | 512 | 1024 | 512 | 256 | 256 |
| shader_core_count | 1 | 1 | 2 | 2 | 2 | 4 | 2 | 1 | 1 |
| nn_core_count | 0 |  | 0 | 0 |  | 0 | 2 | 8 | 6 |
| vertex_cache_size | 8 | 8 | 16 | 16 | 16 | 16 | 16 | 16 | 16 |
| vertex_output_buffer_size | 1024 | 512 | 1024 | 1024 | 1024 | 1024 | 1024 | 1024 | 1024 |
| pixel_pipes | 1 | 1 | 1 | 1 | 1 | 2 | 1 | 1 | 1 |
| instruction_count | 256 | 256 | 512 | 512 | 512 | 512 | 512 | 512 | 512 |
| num_constants | 320 | 168 | 320 | 320 | 320 | 320 | 320 | 320 | 320 |
| buffer_size | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| varyings_count | 8 | 8 | 16 | 16 | 16 | 16 | 16 | 16 | 16 |
| features | 0xa0e9e004 | 0xe02c7eca | 0xe0287cad | 0xe0287c8d | 0xe0287c8d | 0xe0287cad | 0xe0287c8d | 0xe0287cac | 0xe0287cac |
| minor_features0 | 0xe1299fff | 0xe9399eff | 0xc1489eff | 0xc1589eff | 0xc1589eff | 0xc1799eff | 0xc1799eff | 0xc1799eff | 0xc1799eff |
| minor_features1 | 0xbe13b219 | 0xfe1fb2db | 0xfefbfad9 | 0xfefbfad9 | 0xfefbfad9 | 0xfefbfad9 | 0xfefbfad9 | 0xfefbfadb | 0xfefbfadb |
| minor_features2 | 0xce110010 | 0xcedf0080 | 0xeb9d4fbf | 0xeb9d4fbf | 0xeb9d4fbf | 0xeb9d4fbf | 0xeb9d4fbf | 0xeb9d6fbf | 0xeb9d6fbf |
| minor_features3 | 0x8000001 | 0x10800005 | 0xedfffced | 0xedfffced | 0xedfffced | 0xedfffced | 0xedfffced | 0xedfffced | 0xedfffced |
| minor_features4 | 0x20102 | 0x20000000 | 0xdb0dafc7 | 0xdb0dafc7 | 0xdb0dafc7 | 0xdb0dafc7 | 0xdb0dafc7 | 0xd30dafc7 | 0xd30dafc7 |
| minor_features5 | 0x120000 | 0x00020880 | 0x3b5ac333 | 0x3b5ac333 | 0x3b5ac333 | 0xbb5ac333 | 0x7b5ac333 | 0x7b5ac333 | 0x7b5ac333 |
| minor_features6 | 0x0 | 0x00000000 | 0xfccee201 | 0xfcce6000 | 0xfcce6000 | 0xfc8ee200 | 0xfcce6000 | 0xfc8ee200 | 0xfc8ee200 |
| minor_features7 | 0x0 | 0x00001000 | 0x03fffa6f | 0xfffbfa6f | 0xfffbfa6f | 0x03fbfa6f | 0x03fbfa6f | 0x03fffa6f | 0x03fffa6f |
| minor_features8 | 0x0 | 0x00000000 | 0x00e10ef0 | 0x00e10ef3 | 0x00e10ef3 | 0x00ef0ef0 | 0x00ef0ef0 | 0x00fe0ef0 | 0x00fe0ef0 |
| minor_features9 | 0x0 | 0x00000000 | 0x0088003c | 0x00c8003c | 0x04c8003c | 0x0edbf03c | 0x0eca703c | 0x0088003c | 0x0088003c |
| minor_features10 | 0x0 | 0x00000000 | 0x00004040 | 0x00004040 | 0x00004060 | 0x90044250 | 0x898048f0 | 0x108048c0 | 0x108048c0 |
| minor_features11 | 0x0 | 0x00000000 | 0x00000024 | 0x00000024 | 0x00000024 | 0x00000024 | 0x00000034 | 0x00000010 | 0x00000010 |

## Mesa vendor hardware database

Mesa carries the vendor feature database (the same table the Vivante user-space driver uses) for chips that ship in
the listed SoC vendors' kernels. An entry is a fixed record: ChipID, ChipRevision, ProductID, EcoID, CustomerID,
PatchVersion, ProductName, FormalRelease, then numeric `gcFEATURE_VALUE_*` limits and one-bit `gcFEATURE_BIT_*` flags.
Lookup: first an entry with FormalRelease set whose ChipID, ChipRevision, ProductID, EcoID and CustomerID all equal
the chip's; failing that, an entry without FormalRelease whose ChipID matches and whose ChipRevision equals the chip's
with the low 4 bits ignored (rev & 0xFFF0), and whose ProductID, EcoID and CustomerID match. The tables below list each
distinct entry once, with the vendors whose database contains it.

### Identity and limits

| ChipID | Rev | ProductID | EcoID | CustomerID | Name | Formal | Vendors | TempRegisters | ThreadCount | NumShaderCores | InstructionCount | NumberOfConstants | Streams | VaryingCount | VertexOutputBufferSize | BufferSize | VertexCacheSize | NumPixelPipes | NumResolvePipes | RESULT_WINDOW_MAX_SIZE | USC_MAX_PAGES | L1CacheSize | VIRTUAL_ADDRESS_BITS | PHYSICAL_ADDRESS_BITS | NNCoreCount | TPEngine_CoreCount | VIP_SRAM_SIZE | AXI_SRAM_SIZE |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 0x320 | 0x5007 | 0x0 | 0x0 | 0x0 |  | 0x1 | nxp | 0x40 | 0x400 | 0x4 | 0x100 | 0x100 | 0x1 | 0x8 | 0x400 | 0x8 | 0x10 | 0x2 | 0x1 | 0x0 | 0x0 | 0x0 | 0x20 | 0x0 | 0x0 | 0x0 | 0x0 | 0x0 |
| 0x320 | 0x5303 | 0x0 | 0x0 | 0x0 |  | 0x1 | nxp | 0x40 | 0x100 | 0x1 | 0x100 | 0xa8 | 0x1 | 0x8 | 0x200 | 0x0 | 0x8 | 0x1 | 0x1 | 0x0 | 0x0 | 0x0 | 0x20 | 0x0 | 0x0 | 0x0 | 0x0 | 0x0 |
| 0x320 | 0x5341 | 0x3202 | 0x0 | 0x0 |  | 0x0 | nxp | 0x40 | 0x100 | 0x1 | 0x100 | 0xa8 | 0x1 | 0x8 | 0x200 | 0x0 | 0x8 | 0x1 | 0x1 | 0x0 | 0x0 | 0x0 | 0x20 | 0x0 | 0x0 | 0x0 | 0x0 | 0x0 |
| 0x355 | 0x1215 | 0x0 | 0x0 | 0x0 |  | 0x0 | nxp | 0x40 | 0x100 | 0x1 | 0x100 | 0xa8 | 0x1 | 0x8 | 0x200 | 0x0 | 0x8 | 0x1 | 0x1 | 0x0 | 0x0 | 0x0 | 0x20 | 0x0 | 0x0 | 0x0 | 0x0 | 0x0 |
| 0x400 | 0x4645 | 0x0 | 0x0 | 0x0 |  | 0x1 | nxp | 0x40 | 0x80 | 0x1 | 0x100 | 0x240 | 0x4 | 0x8 | 0x80 | 0x0 | 0x8 | 0x1 | 0x1 | 0x0 | 0x0 | 0x0 | 0x20 | 0x0 | 0x0 | 0x0 | 0x0 | 0x0 |
| 0x400 | 0x4652 | 0x70001 | 0x0 | 0x100 |  | 0x1 | st | 0x40 | 0x80 | 0x1 | 0x100 | 0x140 | 0x4 | 0x8 | 0x80 | 0x0 | 0x8 | 0x1 | 0x1 | 0x0 | 0x0 | 0x0 | 0x20 | 0x0 | 0x0 | 0x0 | 0x0 | 0x0 |
| 0x520 | 0x5341 | 0x5202 | 0x0 | 0x0 |  | 0x0 | nxp | 0x40 | 0x100 | 0x1 | 0x100 | 0xa8 | 0x1 | 0x8 | 0x200 | 0x0 | 0x8 | 0x1 | 0x1 | 0x0 | 0x0 | 0x0 | 0x20 | 0x0 | 0x0 | 0x0 | 0x0 | 0x0 |
| 0x520 | 0x5341 | 0x5202 | 0x0 | 0x204 |  | 0x0 | nxp | 0x40 | 0x100 | 0x1 | 0x100 | 0xa8 | 0x1 | 0x8 | 0x200 | 0x0 | 0x8 | 0x1 | 0x1 | 0x0 | 0x0 | 0x0 | 0x20 | 0x0 | 0x0 | 0x0 | 0x0 | 0x0 |
| 0x600 | 0x4652 | 0x70005 | 0x0 | 0x0 |  | 0x0 | st | 0x40 | 0x100 | 0x1 | 0x100 | 0x140 | 0x4 | 0x8 | 0x200 | 0x0 | 0x8 | 0x1 | 0x1 | 0x0 | 0x0 | 0x0 | 0x20 | 0x0 | 0x0 | 0x0 | 0x0 | 0x0 |
| 0x600 | 0x4653 | 0x70005 | 0x0 | 0x0 |  | 0x1 | nxp | 0x40 | 0x100 | 0x1 | 0x100 | 0x140 | 0x4 | 0x8 | 0x200 | 0x0 | 0x8 | 0x1 | 0x1 | 0x0 | 0x0 | 0x0 | 0x20 | 0x0 | 0x0 | 0x0 | 0x0 | 0x0 |
| 0x600 | 0x4653 | 0x70005 | 0x0 | 0x102 |  | 0x1 | nxp | 0x40 | 0x100 | 0x1 | 0x100 | 0x140 | 0x4 | 0x8 | 0x200 | 0x0 | 0x8 | 0x1 | 0x1 | 0x0 | 0x0 | 0x0 | 0x20 | 0x0 | 0x0 | 0x0 | 0x0 | 0x0 |
| 0x880 | 0x5106 | 0x0 | 0x0 | 0x0 |  | 0x1 | nxp | 0x40 | 0x100 | 0x1 | 0x200 | 0x100 | 0x8 | 0xb | 0x200 | 0x0 | 0x8 | 0x1 | 0x1 | 0x0 | 0x0 | 0x0 | 0x20 | 0x0 | 0x0 | 0x0 | 0x0 | 0x0 |
| 0x2000 | 0x5108 | 0x0 | 0x0 | 0x0 |  | 0x1 | nxp | 0x40 | 0x400 | 0x4 | 0x200 | 0xa8 | 0x8 | 0xb | 0x200 | 0x0 | 0x10 | 0x2 | 0x2 | 0x0 | 0x0 | 0x4 | 0x20 | 0x0 | 0x0 | 0x0 | 0x0 | 0x0 |
| 0x2000 | 0xffff5450 | 0x0 | 0x0 | 0x0 |  | 0x1 | nxp | 0x40 | 0x400 | 0x4 | 0x200 | 0x140 | 0x10 | 0x10 | 0x400 | 0x0 | 0x10 | 0x2 | 0x2 | 0x0 | 0x0 | 0x4 | 0x20 | 0x0 | 0x0 | 0x0 | 0x0 | 0x0 |
| 0x3000 | 0x5514 | 0x70002 | 0x0 | 0x0 |  | 0x1 | nxp | 0x40 | 0x400 | 0x4 | 0x200 | 0x140 | 0x10 | 0x10 | 0x400 | 0x0 | 0x10 | 0x2 | 0x2 | 0x0 | 0x0 | 0x4 | 0x20 | 0x0 | 0x0 | 0x0 | 0x0 | 0x0 |
| 0x7000 | 0x6008 | 0x70008 | 0x0 | 0x0 |  | 0x1 | nxp | 0x40 | 0x800 | 0x8 | 0x200 | 0x140 | 0x10 | 0x1f | 0x400 | 0x0 | 0x10 | 0x2 | 0x2 | 0x100 | 0x40 | 0x40 | 0x20 | 0x0 | 0x0 | 0x0 | 0x0 | 0x0 |
| 0x7000 | 0x6009 | 0x70008 | 0x0 | 0x0 |  | 0x1 | nxp | 0x40 | 0x800 | 0x8 | 0x200 | 0x140 | 0x10 | 0x1f | 0x400 | 0x0 | 0x10 | 0x2 | 0x2 | 0x100 | 0x40 | 0x40 | 0x20 | 0x0 | 0x0 | 0x0 | 0x0 | 0x0 |
| 0x7000 | 0x6009 | 0x70008 | 0x1 | 0x0 |  | 0x1 | nxp | 0x40 | 0x800 | 0x8 | 0x200 | 0x140 | 0x10 | 0x1f | 0x400 | 0x0 | 0x10 | 0x2 | 0x2 | 0x100 | 0x40 | 0x40 | 0x20 | 0x0 | 0x0 | 0x0 | 0x0 | 0x0 |
| 0x7000 | 0x6202 | 0x70003 | 0x0 | 0x0 |  | 0x0 | nxp | 0x40 | 0x200 | 0x2 | 0x200 | 0x140 | 0x8 | 0x10 | 0x400 | 0x0 | 0x10 | 0x1 | 0x1 | 0x10 | 0x10 | 0x10 | 0x20 | 0x0 | 0x0 | 0x0 | 0x0 | 0x0 |
| 0x7000 | 0x6203 | 0x70003 | 0x0 | 0x4 |  | 0x0 | nxp | 0x40 | 0x200 | 0x2 | 0x200 | 0x140 | 0x10 | 0x10 | 0x400 | 0x0 | 0x10 | 0x1 | 0x1 | 0x10 | 0x8 | 0x8 | 0x20 | 0x0 | 0x0 | 0x0 | 0x0 | 0x0 |
| 0x7000 | 0x6204 | 0x70003 | 0x0 | 0x11 |  | 0x0 | nxp | 0x40 | 0x200 | 0x2 | 0x200 | 0x140 | 0x10 | 0x10 | 0x400 | 0x0 | 0x10 | 0x1 | 0x1 | 0x10 | 0x8 | 0x8 | 0x20 | 0x0 | 0x0 | 0x0 | 0x0 | 0x0 |
| 0x7000 | 0x6204 | 0x70003 | 0x1 | 0x11 |  | 0x0 | nxp | 0x40 | 0x200 | 0x2 | 0x200 | 0x140 | 0x10 | 0x10 | 0x400 | 0x0 | 0x10 | 0x1 | 0x1 | 0x10 | 0x8 | 0x8 | 0x20 | 0x0 | 0x0 | 0x0 | 0x0 | 0x0 |
| 0x7000 | 0x6204 | 0x70007 | 0x0 | 0x13 | GCNANOULTRA31_VIP2 | 0x0 | st | 0x40 | 0x200 | 0x2 | 0x200 | 0x140 | 0x10 | 0x10 | 0x400 | 0x0 | 0x10 | 0x1 | 0x1 | 0x10 | 0x10 | 0x8 | 0x20 | 0x0 | 0x2 | 0x1 | 0x200 | 0x0 |
| 0x7000 | 0x6205 | 0x70007 | 0x0 | 0x12 | GCNANOULTRA31 | 0x0 | nxp | 0x40 | 0x200 | 0x1 | 0x200 | 0x140 | 0x10 | 0x10 | 0x400 | 0x0 | 0x10 | 0x1 | 0x1 | 0x10 | 0x8 | 0x8 | 0x20 | 0x0 | 0x0 | 0x0 | 0x0 | 0x0 |
| 0x7000 | 0x6205 | 0x70007 | 0x1 | 0x12 | GCNANOULTRA31 | 0x0 | nxp | 0x40 | 0x200 | 0x1 | 0x200 | 0x140 | 0x10 | 0x10 | 0x400 | 0x0 | 0x10 | 0x1 | 0x1 | 0x10 | 0x8 | 0x8 | 0x20 | 0x0 | 0x0 | 0x0 | 0x0 | 0x0 |
| 0x7000 | 0x6214 | 0x70002 | 0x0 | 0x30 |  | 0x1 | nxp | 0x40 | 0x400 | 0x4 | 0x200 | 0x140 | 0x10 | 0x10 | 0x400 | 0x0 | 0x10 | 0x2 | 0x1 | 0x100 | 0x10 | 0x8 | 0x20 | 0x0 | 0x0 | 0x0 | 0x0 | 0x0 |
| 0x7000 | 0x6214 | 0x70002 | 0x1 | 0x30 |  | 0x1 | nxp | 0x40 | 0x400 | 0x4 | 0x200 | 0x140 | 0x10 | 0x10 | 0x400 | 0x0 | 0x10 | 0x2 | 0x1 | 0x100 | 0x10 | 0x8 | 0x20 | 0x0 | 0x0 | 0x0 | 0x0 | 0x0 |
| 0x8000 | 0x6205 | 0x80003 | 0x0 | 0x15 | GCNANOULTRA31_VIP2 | 0x0 | st | 0x40 | 0x200 | 0x2 | 0x200 | 0x140 | 0x10 | 0x10 | 0x400 | 0x0 | 0x10 | 0x1 | 0x1 | 0x10 | 0x10 | 0x8 | 0x20 | 0x0 | 0x2 | 0x1 | 0x20000 | 0x0 |
| 0x8000 | 0x6205 | 0x80003 | 0x1 | 0x15 | GCNANOULTRA31_VIP2 | 0x0 | st | 0x40 | 0x200 | 0x2 | 0x200 | 0x140 | 0x10 | 0x10 | 0x400 | 0x0 | 0x10 | 0x1 | 0x1 | 0x10 | 0x10 | 0x8 | 0x20 | 0x0 | 0x2 | 0x1 | 0x20000 | 0x0 |
| 0x8000 | 0x6207 | 0xa080007 | 0x0 | 0x19 | GC8000NANOULTRA31_vip1 | 0x0 | st | 0x40 | 0x200 | 0x1 | 0x200 | 0x140 | 0x8 | 0x10 | 0x400 | 0x0 | 0x10 | 0x1 | 0x1 | 0x10 | 0x8 | 0x8 | 0x20 | 0x0 | 0x2 | 0x0 | 0x20000 | 0x0 |
| 0x8000 | 0x6214 | 0x80002 | 0x0 | 0x33 |  | 0x0 | d-robotics | 0x40 | 0x400 | 0x4 | 0x200 | 0x140 | 0x10 | 0x10 | 0x400 | 0x0 | 0x10 | 0x2 | 0x1 | 0x10 | 0x10 | 0x8 | 0x20 | 0x0 | 0x0 | 0x0 | 0x0 | 0x0 |
| 0x8000 | 0x7004 | 0x45080009 | 0x0 | 0x7d |  | 0x0 | amlogic | 0x40 | 0x100 | 0x1 | 0x200 | 0x140 | 0x8 | 0x10 | 0x400 | 0x0 | 0x10 | 0x1 | 0x0 | 0x100 | 0x10 | 0x10 | 0x20 | 0x0 | 0x8 | 0x4 | 0x80000 | 0x100000 |
| 0x8000 | 0x7004 | 0x45080009 | 0x1 | 0x7d |  | 0x0 | amlogic | 0x40 | 0x100 | 0x1 | 0x200 | 0x140 | 0x8 | 0x10 | 0x400 | 0x0 | 0x10 | 0x1 | 0x0 | 0x100 | 0x10 | 0x10 | 0x20 | 0x0 | 0x8 | 0x4 | 0x80000 | 0x100000 |
| 0x8000 | 0x7120 | 0x45080009 | 0x0 | 0x88 |  | 0x0 | amlogic | 0x40 | 0x100 | 0x1 | 0x200 | 0x140 | 0x8 | 0x10 | 0x400 | 0x0 | 0x10 | 0x1 | 0x0 | 0x100 | 0x10 | 0x10 | 0x20 | 0x0 | 0x8 | 0x4 | 0x80000 | 0x100000 |
| 0x8000 | 0x7131 | 0x5000009 | 0x8000000 | 0xa1 |  | 0x0 | amlogic | 0x40 | 0x100 | 0x1 | 0x200 | 0x140 | 0x8 | 0x10 | 0x400 | 0x0 | 0x10 | 0x1 | 0x0 | 0x100 | 0x10 | 0x10 | 0x20 | 0x0 | 0x8 | 0x6 | 0x100000 | 0x43f000 |
| 0x8000 | 0x7131 | 0x8000001 | 0x2000000 | 0x99 |  | 0x0 | amlogic | 0x40 | 0x100 | 0x1 | 0x200 | 0x140 | 0x8 | 0x10 | 0x400 | 0x0 | 0x10 | 0x1 | 0x0 | 0x100 | 0x10 | 0x10 | 0x20 | 0x0 | 0x2 | 0x1 | 0x80000 | 0x0 |
| 0x8000 | 0x8002 | 0x5080009 | 0x6000000 | 0x9f |  | 0x0 | nxp | 0x40 | 0x100 | 0x1 | 0x200 | 0x140 | 0x8 | 0x10 | 0x400 | 0x0 | 0x10 | 0x1 | 0x0 | 0x100 | 0x10 | 0x10 | 0x20 | 0x0 | 0x6 | 0x3 | 0x40000 | 0x0 |
| 0x8000 | 0x8002 | 0x5080009 | 0x6000000 | 0xa0 |  | 0x0 | nxp | 0x40 | 0x100 | 0x1 | 0x200 | 0x140 | 0x8 | 0x10 | 0x400 | 0x0 | 0x10 | 0x1 | 0x0 | 0x100 | 0x10 | 0x10 | 0x20 | 0x0 | 0x6 | 0x3 | 0x40000 | 0x0 |
| 0x8200 | 0x6401 | 0x82008 | 0x0 | 0x70 |  | 0x0 | nxp | 0x40 | 0x800 | 0x10 | 0x200 | 0x140 | 0x10 | 0x10 | 0x400 | 0x0 | 0x10 | 0x2 | 0x1 | 0x100 | 0x40 | 0x40 | 0x20 | 0x28 | 0x0 | 0x0 | 0x0 | 0x0 |
| 0x9000 | 0x8101 | 0x5090009 | 0x4000000 | 0xb9 |  | 0x0 | amlogic | 0x40 | 0x100 | 0x1 | 0x200 | 0x140 | 0x8 | 0x10 | 0x400 | 0x0 | 0x10 | 0x1 | 0x0 | 0x100 | 0x10 | 0x10 | 0x20 | 0x0 | 0x4 | 0x1 | 0x80000 | 0x0 |
| 0x9000 | 0x8102 | 0x5090009 | 0x8000000 | 0xbe |  | 0x0 | amlogic | 0x40 | 0x100 | 0x1 | 0x200 | 0x140 | 0x8 | 0x10 | 0x400 | 0x0 | 0x10 | 0x1 | 0x0 | 0x100 | 0x10 | 0x10 | 0x20 | 0x0 | 0x8 | 0x3 | 0x100000 | 0x3e000 |
| 0x9000 | 0x8302 | 0x5090009 | 0x8000000 | 0xe8 |  | 0x0 | amlogic | 0x40 | 0x100 | 0x1 | 0x200 | 0x140 | 0x8 | 0x10 | 0x400 | 0x0 | 0x10 | 0x1 | 0x0 | 0x100 | 0x10 | 0x10 | 0x20 | 0x0 | 0x8 | 0x1 | 0x100000 | 0x0 |
| 0x9000 | 0x8303 | 0x809000c | 0x3000000 | 0xee |  | 0x0 | allwinner | 0x20 | 0x100 | 0x1 | 0x200 | 0xa0 | 0x8 | 0x10 | 0x400 | 0x0 | 0x10 | 0x1 | 0x0 | 0x100 | 0x10 | 0x10 | 0x20 | 0x0 | 0x3 | 0x1 | 0x20000 | 0x0 |
| 0x9000 | 0x8304 | 0x5090009 | 0xc000000 | 0xdf |  | 0x0 | eys3d | 0x40 | 0x100 | 0x1 | 0x200 | 0x140 | 0x8 | 0x10 | 0x400 | 0x0 | 0x10 | 0x1 | 0x0 | 0x100 | 0x10 | 0x10 | 0x20 | 0x0 | 0xc | 0x4 | 0x100000 | 0x0 |
| 0x9000 | 0x9001 | 0x5090001 | 0x4000000 | 0x1000000e |  | 0x0 | amlogic | 0x40 | 0x100 | 0x1 | 0x200 | 0x140 | 0x8 | 0x10 | 0x400 | 0x0 | 0x10 | 0x1 | 0x0 | 0x100 | 0x10 | 0x10 | 0x20 | 0x0 | 0x4 | 0x1 | 0x40000 | 0x0 |
| 0x9000 | 0x9002 | 0x5090009 | 0xc000000 | 0x1000000b |  | 0x0 | eys3d | 0x40 | 0x100 | 0x1 | 0x200 | 0x140 | 0x8 | 0x10 | 0x400 | 0x0 | 0x10 | 0x1 | 0x0 | 0x100 | 0x10 | 0x10 | 0x20 | 0x0 | 0xc | 0x4 | 0x40000 | 0x0 |
| 0x9000 | 0x9003 | 0x5090009 | 0x6000000 | 0x10000016 |  | 0x0 | allwinner | 0x40 | 0x100 | 0x1 | 0x200 | 0x140 | 0x8 | 0x10 | 0x400 | 0x0 | 0x10 | 0x1 | 0x0 | 0x100 | 0x10 | 0x10 | 0x20 | 0x0 | 0x6 | 0x2 | 0x80000 | 0x0 |
| 0x9000 | 0x9113 | 0x509000b | 0xc000000 | 0x10000021 |  | 0x0 | allwinner | 0x40 | 0x100 | 0x2 | 0x200 | 0x140 | 0x8 | 0x10 | 0x400 | 0x0 | 0x10 | 0x1 | 0x0 | 0x100 | 0x10 | 0x10 | 0x20 | 0x0 | 0xc | 0x0 | 0x80000 | 0x0 |
| 0x9000 | 0x9202 | 0x5090009 | 0x8000000 | 0x1000003b |  | 0x0 | allwinner | 0x40 | 0x100 | 0x1 | 0x200 | 0x140 | 0x8 | 0x10 | 0x400 | 0x0 | 0x10 | 0x1 | 0x0 | 0x100 | 0x8 | 0x8 | 0x20 | 0x0 | 0x8 | 0x0 | 0x80000 | 0x0 |

### Database flags and the Mesa features they enable

| Database field | Mesa feature |
|---|---|
| REG_TessellationShaders | TESSELLATION_SHADERS |
| REG_FastClear | FAST_CLEAR |
| REG_Pipe3D | PIPE_3D |
| REG_FE20BitIndex | 32_BIT_INDICES |
| REG_MSAA | MSAA |
| REG_DXTTextureCompression | DXT_TEXTURE_COMPRESSION |
| REG_ETC1TextureCompression | ETC1_TEXTURE_COMPRESSION |
| REG_NoEZ | NO_EARLY_Z |
| REG_MC20 | MC20 |
| REG_Render8K | RENDERTARGET_8K |
| REG_Texture8K | TEXTURE_8K |
| REG_ExtraShaderInstructions0 | HAS_SIGN_FLOOR_CEIL |
| REG_ExtraShaderInstructions1 | HAS_SQRT_TRIG |
| REG_TileStatus2Bits | 2BITPERTILE |
| REG_SuperTiled32x32 | SUPER_TILED |
| REG_CorrectAutoDisable1 | AUTO_DISABLE |
| REG_TextureHorizontalAlignmentSelect | TEXTURE_HALIGN |
| REG_MMU | MMU_VERSION |
| REG_HalfFloatPipe | HALF_FLOAT |
| REG_WideLine | WIDE_LINE |
| REG_Halti0 | HALTI0 |
| REG_NonPowerOfTwo | NON_POWER_OF_TWO |
| REG_LinearTextureSupport | LINEAR_TEXTURE_SUPPORT |
| REG_LinearPE | LINEAR_PE |
| REG_SuperTiledTexture | SUPERTILED_TEXTURE |
| REG_LogicOp | LOGIC_OP |
| REG_Halti1 | HALTI1 |
| TX_SEAMLESS_CUBE | SEAMLESS_CUBE_MAP |
| REG_LineLoop | LINE_LOOP |
| REG_TextureTileStatus | TEXTURE_TILED_READ |
| REG_BugFixes8 | BUG_FIXES8 |
| REG_BugFixes15 | PE_DITHER_FIX |
| PE_32BPC_COLORMASK_FIX | PE_32BPC_COLORMASK_FIX |
| PE_RGBA16I_FIX | PE_RGBA16I_FIX |
| REG_InstructionCache | INSTRUCTION_CACHE |
| REG_ExtraShaderInstructions2 | HAS_FAST_TRANSCENDENTALS |
| REG_SmallMSAA | SMALL_MSAA |
| REG_BugFixes18 | BUG_FIXES18 |
| REG_TXEnhancements4 | TEXTURE_ASTC |
| REG_PEEnhancements3 | SINGLE_BUFFER |
| REG_Halti2 | HALTI2 |
| REG_BltEngine | BLT_ENGINE |
| REG_Halti3 | HALTI3 |
| REG_Halti4 | HALTI4 |
| REG_Halti5 | HALTI5 |
| REG_RAWriteDepth | RA_WRITE_DEPTH |
| REG_YUV420Tiler | YUV420_TILER |
| CACHE128B256BPERLINE | CACHE128B256BPERLINE |
| NEW_GPIPE | NEW_GPIPE |
| NO_ANISTRO_FILTER | NO_ANISO |
| NO_ASTC | NO_ASTC |
| V4Compression | V4_COMPRESSION |
| RS_NEW_BASEADDR | RS_NEW_BASEADDR |
| PE_NO_ALPHA_TEST | PE_NO_ALPHA_TEST |
| SH_NO_ONECONST_LIMIT | SH_NO_ONECONST_LIMIT |
| COMPUTE_ONLY | COMPUTE_ONLY |
| DEC400 | DEC400 |
| VIP_V7 | VIP_V7 |
| NN_XYDP0 | NN_XYDP0 |
| NN_FLOAT_POST_MULT | NN_FLOAT_POST_MULT |
| TP_BFLOAT16 | TP_BFLOAT16 |
| MSAA_FRAGMENT_OPERATION | MSAA_FRAGMENT_OPERATION |
| REG_RSS8 | S8 |
| HWTFB | HWTFB |
| BLT_64bpp_MASKED_CLEAR_FIX | BLT_64BPP_MASKED_CLEAR_FIX |
| BLT_8bpp_256TILE_FC_FIX | BLT_8BPP_256TILE_FC_FIX |
| WIDELINE_TRIANGLE_EMU | WIDELINE_TRIANGLE_EMU |
| REG_UnifiedSamplers | UNIFIED_SAMPLERS |
| PE_A8B8G8R8 | PE_A8B8G8R8 |
| TX_INTEGER_COORDINATE_V2 | TX_INTEGER_COORDINATE_V2 |
| TX_BORDER_CLAMP_FIX | TX_BORDER_CLAMP_FIX |
| PE_ADVANCE_BLEND_PART0 | PE_ADVANCE_BLEND_PART0 |
| MSAA_FLOAT_64BIT | MSAA_FLOAT_64BIT |

Additionally: every entry enables CORE_GPU; NNCoreCount != 0 enables CORE_NPU; COMPUTE_ONLY clears CORE_GPU.

### Flags set per entry (only the fields Mesa maps)

| ChipID/Rev/Product/Eco/Customer | Set flags |
|---|---|
| 0x320/0x5007/0x0/0x0/0x0 | REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_YUV420Tiler, RS_NEW_BASEADDR |
| 0x320/0x5303/0x0/0x0/0x0 | REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_WideLine, REG_BugFixes8, REG_YUV420Tiler |
| 0x320/0x5341/0x3202/0x0/0x0 | REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_WideLine, REG_BugFixes8, REG_YUV420Tiler |
| 0x355/0x1215/0x0/0x0/0x0 | REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_Texture8K, REG_YUV420Tiler |
| 0x400/0x4645/0x0/0x0/0x0 | REG_FastClear, REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_TextureHorizontalAlignmentSelect, REG_WideLine, REG_BugFixes8, REG_BugFixes15, REG_YUV420Tiler |
| 0x400/0x4652/0x70001/0x0/0x100 | REG_Pipe3D, REG_FE20BitIndex, REG_NoEZ, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_WideLine, REG_LinearPE, REG_BugFixes8, REG_BugFixes15, REG_YUV420Tiler |
| 0x520/0x5341/0x5202/0x0/0x0 | REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_WideLine, REG_BugFixes8, REG_YUV420Tiler |
| 0x520/0x5341/0x5202/0x0/0x204 | REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_WideLine, REG_BugFixes8, REG_YUV420Tiler |
| 0x600/0x4652/0x70005/0x0/0x0 | REG_Pipe3D, REG_FE20BitIndex, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_NoEZ, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_WideLine, REG_LinearPE, REG_BugFixes8, REG_BugFixes15, REG_YUV420Tiler |
| 0x600/0x4653/0x70005/0x0/0x0 | REG_FastClear, REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_NoEZ, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_WideLine, REG_LinearPE, REG_BugFixes8, REG_BugFixes15, REG_YUV420Tiler |
| 0x600/0x4653/0x70005/0x0/0x102 | REG_FastClear, REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_NoEZ, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_WideLine, REG_LinearPE, REG_BugFixes8, REG_BugFixes15, REG_YUV420Tiler |
| 0x880/0x5106/0x0/0x0/0x0 | REG_FastClear, REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_YUV420Tiler |
| 0x2000/0x5108/0x0/0x0/0x0 | REG_FastClear, REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_NoEZ, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_YUV420Tiler, RS_NEW_BASEADDR |
| 0x2000/0xffff5450/0x0/0x0/0x0 | REG_FastClear, REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_HalfFloatPipe, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_LinearPE, REG_SuperTiledTexture, REG_LogicOp, REG_Halti1, TX_SEAMLESS_CUBE, REG_LineLoop, REG_TextureTileStatus, REG_BugFixes8, REG_BugFixes15, REG_InstructionCache, REG_ExtraShaderInstructions2, REG_SmallMSAA, REG_BugFixes18, REG_TXEnhancements4, REG_PEEnhancements3, REG_Halti2, REG_YUV420Tiler, RS_NEW_BASEADDR, REG_UnifiedSamplers |
| 0x3000/0x5514/0x70002/0x0/0x0 | REG_FastClear, REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_HalfFloatPipe, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_LinearPE, REG_SuperTiledTexture, REG_LogicOp, REG_Halti1, TX_SEAMLESS_CUBE, REG_LineLoop, REG_TextureTileStatus, REG_BugFixes8, REG_BugFixes15, REG_InstructionCache, REG_ExtraShaderInstructions2, REG_SmallMSAA, REG_BugFixes18, REG_TXEnhancements4, REG_PEEnhancements3, REG_Halti2, REG_Halti3, REG_Halti4, REG_YUV420Tiler, RS_NEW_BASEADDR, MSAA_FRAGMENT_OPERATION, REG_RSS8, REG_UnifiedSamplers |
| 0x7000/0x6008/0x70008/0x0/0x0 | REG_TessellationShaders, REG_FastClear, REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_HalfFloatPipe, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_LinearPE, REG_SuperTiledTexture, REG_LogicOp, REG_Halti1, TX_SEAMLESS_CUBE, REG_LineLoop, REG_TextureTileStatus, REG_BugFixes8, REG_BugFixes15, REG_InstructionCache, REG_ExtraShaderInstructions2, REG_SmallMSAA, REG_BugFixes18, REG_TXEnhancements4, REG_PEEnhancements3, REG_Halti2, REG_BltEngine, REG_Halti3, REG_Halti4, REG_Halti5, REG_RAWriteDepth, REG_YUV420Tiler, NEW_GPIPE, RS_NEW_BASEADDR, MSAA_FRAGMENT_OPERATION, REG_RSS8, HWTFB, REG_UnifiedSamplers, TX_INTEGER_COORDINATE_V2 |
| 0x7000/0x6009/0x70008/0x0/0x0 | REG_TessellationShaders, REG_FastClear, REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_HalfFloatPipe, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_LinearPE, REG_SuperTiledTexture, REG_LogicOp, REG_Halti1, TX_SEAMLESS_CUBE, REG_LineLoop, REG_TextureTileStatus, REG_BugFixes8, REG_BugFixes15, REG_InstructionCache, REG_ExtraShaderInstructions2, REG_SmallMSAA, REG_BugFixes18, REG_TXEnhancements4, REG_PEEnhancements3, REG_Halti2, REG_BltEngine, REG_Halti3, REG_Halti4, REG_Halti5, REG_RAWriteDepth, REG_YUV420Tiler, NEW_GPIPE, RS_NEW_BASEADDR, MSAA_FRAGMENT_OPERATION, REG_RSS8, HWTFB, REG_UnifiedSamplers, TX_INTEGER_COORDINATE_V2 |
| 0x7000/0x6009/0x70008/0x1/0x0 | REG_TessellationShaders, REG_FastClear, REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_HalfFloatPipe, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_LinearPE, REG_SuperTiledTexture, REG_LogicOp, REG_Halti1, TX_SEAMLESS_CUBE, REG_LineLoop, REG_TextureTileStatus, REG_BugFixes8, REG_BugFixes15, REG_InstructionCache, REG_ExtraShaderInstructions2, REG_SmallMSAA, REG_BugFixes18, REG_TXEnhancements4, REG_PEEnhancements3, REG_Halti2, REG_BltEngine, REG_Halti3, REG_Halti4, REG_Halti5, REG_RAWriteDepth, REG_YUV420Tiler, NEW_GPIPE, RS_NEW_BASEADDR, MSAA_FRAGMENT_OPERATION, REG_RSS8, HWTFB, REG_UnifiedSamplers, TX_INTEGER_COORDINATE_V2 |
| 0x7000/0x6202/0x70003/0x0/0x0 | REG_FastClear, REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_HalfFloatPipe, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_LinearPE, REG_SuperTiledTexture, REG_LogicOp, REG_Halti1, REG_LineLoop, REG_TextureTileStatus, REG_BugFixes8, REG_BugFixes15, PE_32BPC_COLORMASK_FIX, PE_RGBA16I_FIX, REG_InstructionCache, REG_ExtraShaderInstructions2, REG_SmallMSAA, REG_BugFixes18, REG_TXEnhancements4, REG_PEEnhancements3, REG_Halti2, REG_Halti3, REG_Halti4, REG_Halti5, REG_RAWriteDepth, REG_YUV420Tiler, CACHE128B256BPERLINE, NEW_GPIPE, NO_ANISTRO_FILTER, NO_ASTC, V4Compression, RS_NEW_BASEADDR, PE_NO_ALPHA_TEST, MSAA_FRAGMENT_OPERATION, REG_RSS8, BLT_64bpp_MASKED_CLEAR_FIX, BLT_8bpp_256TILE_FC_FIX, REG_UnifiedSamplers, TX_INTEGER_COORDINATE_V2 |
| 0x7000/0x6203/0x70003/0x0/0x4 | REG_FastClear, REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_HalfFloatPipe, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_LinearPE, REG_SuperTiledTexture, REG_LogicOp, REG_Halti1, TX_SEAMLESS_CUBE, REG_LineLoop, REG_TextureTileStatus, REG_BugFixes8, REG_BugFixes15, PE_32BPC_COLORMASK_FIX, PE_RGBA16I_FIX, REG_InstructionCache, REG_ExtraShaderInstructions2, REG_SmallMSAA, REG_BugFixes18, REG_TXEnhancements4, REG_PEEnhancements3, REG_Halti2, REG_Halti3, REG_Halti4, REG_Halti5, REG_RAWriteDepth, REG_YUV420Tiler, CACHE128B256BPERLINE, NEW_GPIPE, NO_ANISTRO_FILTER, NO_ASTC, RS_NEW_BASEADDR, PE_NO_ALPHA_TEST, MSAA_FRAGMENT_OPERATION, REG_RSS8, BLT_64bpp_MASKED_CLEAR_FIX, BLT_8bpp_256TILE_FC_FIX, REG_UnifiedSamplers, PE_A8B8G8R8, TX_INTEGER_COORDINATE_V2 |
| 0x7000/0x6204/0x70003/0x0/0x11 | REG_FastClear, REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_HalfFloatPipe, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_LinearPE, REG_SuperTiledTexture, REG_LogicOp, REG_Halti1, TX_SEAMLESS_CUBE, REG_LineLoop, REG_TextureTileStatus, REG_BugFixes8, REG_BugFixes15, PE_32BPC_COLORMASK_FIX, PE_RGBA16I_FIX, REG_InstructionCache, REG_ExtraShaderInstructions2, REG_SmallMSAA, REG_BugFixes18, REG_TXEnhancements4, REG_PEEnhancements3, REG_Halti2, REG_Halti3, REG_Halti4, REG_Halti5, REG_RAWriteDepth, REG_YUV420Tiler, CACHE128B256BPERLINE, NEW_GPIPE, NO_ANISTRO_FILTER, NO_ASTC, RS_NEW_BASEADDR, PE_NO_ALPHA_TEST, MSAA_FRAGMENT_OPERATION, REG_RSS8, BLT_64bpp_MASKED_CLEAR_FIX, BLT_8bpp_256TILE_FC_FIX, REG_UnifiedSamplers, PE_A8B8G8R8, TX_INTEGER_COORDINATE_V2 |
| 0x7000/0x6204/0x70003/0x1/0x11 | REG_FastClear, REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_HalfFloatPipe, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_LinearPE, REG_SuperTiledTexture, REG_LogicOp, REG_Halti1, TX_SEAMLESS_CUBE, REG_LineLoop, REG_TextureTileStatus, REG_BugFixes8, REG_BugFixes15, PE_32BPC_COLORMASK_FIX, PE_RGBA16I_FIX, REG_InstructionCache, REG_ExtraShaderInstructions2, REG_SmallMSAA, REG_BugFixes18, REG_TXEnhancements4, REG_PEEnhancements3, REG_Halti2, REG_Halti3, REG_Halti4, REG_Halti5, REG_RAWriteDepth, REG_YUV420Tiler, CACHE128B256BPERLINE, NEW_GPIPE, NO_ANISTRO_FILTER, NO_ASTC, RS_NEW_BASEADDR, PE_NO_ALPHA_TEST, MSAA_FRAGMENT_OPERATION, REG_RSS8, BLT_64bpp_MASKED_CLEAR_FIX, BLT_8bpp_256TILE_FC_FIX, REG_UnifiedSamplers, PE_A8B8G8R8, TX_INTEGER_COORDINATE_V2 |
| 0x7000/0x6204/0x70007/0x0/0x13 | REG_FastClear, REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_HalfFloatPipe, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_LinearPE, REG_SuperTiledTexture, REG_LogicOp, REG_Halti1, TX_SEAMLESS_CUBE, REG_LineLoop, REG_TextureTileStatus, REG_BugFixes8, REG_BugFixes15, PE_32BPC_COLORMASK_FIX, PE_RGBA16I_FIX, REG_InstructionCache, REG_ExtraShaderInstructions2, REG_SmallMSAA, REG_BugFixes18, REG_TXEnhancements4, REG_PEEnhancements3, REG_Halti2, REG_Halti3, REG_Halti4, REG_Halti5, REG_RAWriteDepth, REG_YUV420Tiler, CACHE128B256BPERLINE, NEW_GPIPE, NO_ANISTRO_FILTER, NO_ASTC, RS_NEW_BASEADDR, PE_NO_ALPHA_TEST, SH_NO_ONECONST_LIMIT, VIP_V7, MSAA_FRAGMENT_OPERATION, REG_RSS8, BLT_64bpp_MASKED_CLEAR_FIX, BLT_8bpp_256TILE_FC_FIX, WIDELINE_TRIANGLE_EMU, REG_UnifiedSamplers, PE_A8B8G8R8, TX_INTEGER_COORDINATE_V2, TX_BORDER_CLAMP_FIX, PE_ADVANCE_BLEND_PART0, MSAA_FLOAT_64BIT |
| 0x7000/0x6205/0x70007/0x0/0x12 | REG_FastClear, REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_HalfFloatPipe, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_LinearPE, REG_SuperTiledTexture, REG_LogicOp, REG_Halti1, TX_SEAMLESS_CUBE, REG_LineLoop, REG_TextureTileStatus, REG_BugFixes8, REG_BugFixes15, PE_32BPC_COLORMASK_FIX, PE_RGBA16I_FIX, REG_InstructionCache, REG_ExtraShaderInstructions2, REG_SmallMSAA, REG_BugFixes18, REG_TXEnhancements4, REG_PEEnhancements3, REG_Halti2, REG_Halti3, REG_Halti4, REG_Halti5, REG_RAWriteDepth, REG_YUV420Tiler, CACHE128B256BPERLINE, NEW_GPIPE, NO_ANISTRO_FILTER, NO_ASTC, RS_NEW_BASEADDR, PE_NO_ALPHA_TEST, SH_NO_ONECONST_LIMIT, MSAA_FRAGMENT_OPERATION, REG_RSS8, BLT_64bpp_MASKED_CLEAR_FIX, BLT_8bpp_256TILE_FC_FIX, WIDELINE_TRIANGLE_EMU, REG_UnifiedSamplers, PE_A8B8G8R8, TX_INTEGER_COORDINATE_V2, TX_BORDER_CLAMP_FIX, PE_ADVANCE_BLEND_PART0 |
| 0x7000/0x6205/0x70007/0x1/0x12 | REG_FastClear, REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_HalfFloatPipe, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_LinearPE, REG_SuperTiledTexture, REG_LogicOp, REG_Halti1, TX_SEAMLESS_CUBE, REG_LineLoop, REG_TextureTileStatus, REG_BugFixes8, REG_BugFixes15, PE_32BPC_COLORMASK_FIX, PE_RGBA16I_FIX, REG_InstructionCache, REG_ExtraShaderInstructions2, REG_SmallMSAA, REG_BugFixes18, REG_TXEnhancements4, REG_PEEnhancements3, REG_Halti2, REG_Halti3, REG_Halti4, REG_Halti5, REG_RAWriteDepth, REG_YUV420Tiler, CACHE128B256BPERLINE, NEW_GPIPE, NO_ANISTRO_FILTER, NO_ASTC, RS_NEW_BASEADDR, PE_NO_ALPHA_TEST, SH_NO_ONECONST_LIMIT, MSAA_FRAGMENT_OPERATION, REG_RSS8, BLT_64bpp_MASKED_CLEAR_FIX, BLT_8bpp_256TILE_FC_FIX, WIDELINE_TRIANGLE_EMU, REG_UnifiedSamplers, PE_A8B8G8R8, TX_INTEGER_COORDINATE_V2, TX_BORDER_CLAMP_FIX, PE_ADVANCE_BLEND_PART0 |
| 0x7000/0x6214/0x70002/0x0/0x30 | REG_FastClear, REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_HalfFloatPipe, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_LinearPE, REG_SuperTiledTexture, REG_LogicOp, REG_Halti1, TX_SEAMLESS_CUBE, REG_LineLoop, REG_TextureTileStatus, REG_BugFixes8, REG_BugFixes15, PE_32BPC_COLORMASK_FIX, PE_RGBA16I_FIX, REG_InstructionCache, REG_ExtraShaderInstructions2, REG_SmallMSAA, REG_BugFixes18, REG_TXEnhancements4, REG_PEEnhancements3, REG_Halti2, REG_BltEngine, REG_Halti3, REG_Halti4, REG_Halti5, REG_RAWriteDepth, REG_YUV420Tiler, CACHE128B256BPERLINE, NEW_GPIPE, NO_ASTC, V4Compression, RS_NEW_BASEADDR, PE_NO_ALPHA_TEST, SH_NO_ONECONST_LIMIT, DEC400, MSAA_FRAGMENT_OPERATION, REG_RSS8, BLT_64bpp_MASKED_CLEAR_FIX, BLT_8bpp_256TILE_FC_FIX, WIDELINE_TRIANGLE_EMU, REG_UnifiedSamplers, TX_INTEGER_COORDINATE_V2, PE_ADVANCE_BLEND_PART0, MSAA_FLOAT_64BIT |
| 0x7000/0x6214/0x70002/0x1/0x30 | REG_FastClear, REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_HalfFloatPipe, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_LinearPE, REG_SuperTiledTexture, REG_LogicOp, REG_Halti1, TX_SEAMLESS_CUBE, REG_LineLoop, REG_TextureTileStatus, REG_BugFixes8, REG_BugFixes15, PE_32BPC_COLORMASK_FIX, PE_RGBA16I_FIX, REG_InstructionCache, REG_ExtraShaderInstructions2, REG_SmallMSAA, REG_BugFixes18, REG_TXEnhancements4, REG_PEEnhancements3, REG_Halti2, REG_BltEngine, REG_Halti3, REG_Halti4, REG_Halti5, REG_RAWriteDepth, REG_YUV420Tiler, CACHE128B256BPERLINE, NEW_GPIPE, NO_ASTC, V4Compression, RS_NEW_BASEADDR, PE_NO_ALPHA_TEST, SH_NO_ONECONST_LIMIT, DEC400, MSAA_FRAGMENT_OPERATION, REG_RSS8, BLT_64bpp_MASKED_CLEAR_FIX, BLT_8bpp_256TILE_FC_FIX, WIDELINE_TRIANGLE_EMU, REG_UnifiedSamplers, TX_INTEGER_COORDINATE_V2, PE_ADVANCE_BLEND_PART0, MSAA_FLOAT_64BIT |
| 0x8000/0x6205/0x80003/0x0/0x15 | REG_FastClear, REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_HalfFloatPipe, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_LinearPE, REG_SuperTiledTexture, REG_LogicOp, REG_Halti1, TX_SEAMLESS_CUBE, REG_LineLoop, REG_TextureTileStatus, REG_BugFixes8, REG_BugFixes15, PE_32BPC_COLORMASK_FIX, PE_RGBA16I_FIX, REG_InstructionCache, REG_ExtraShaderInstructions2, REG_SmallMSAA, REG_BugFixes18, REG_TXEnhancements4, REG_PEEnhancements3, REG_Halti2, REG_Halti3, REG_Halti4, REG_Halti5, REG_RAWriteDepth, REG_YUV420Tiler, CACHE128B256BPERLINE, NEW_GPIPE, NO_ANISTRO_FILTER, NO_ASTC, RS_NEW_BASEADDR, PE_NO_ALPHA_TEST, SH_NO_ONECONST_LIMIT, VIP_V7, MSAA_FRAGMENT_OPERATION, REG_RSS8, BLT_64bpp_MASKED_CLEAR_FIX, BLT_8bpp_256TILE_FC_FIX, WIDELINE_TRIANGLE_EMU, REG_UnifiedSamplers, PE_A8B8G8R8, TX_INTEGER_COORDINATE_V2, TX_BORDER_CLAMP_FIX, PE_ADVANCE_BLEND_PART0, MSAA_FLOAT_64BIT |
| 0x8000/0x6205/0x80003/0x1/0x15 | REG_FastClear, REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_HalfFloatPipe, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_LinearPE, REG_SuperTiledTexture, REG_LogicOp, REG_Halti1, TX_SEAMLESS_CUBE, REG_LineLoop, REG_TextureTileStatus, REG_BugFixes8, REG_BugFixes15, PE_32BPC_COLORMASK_FIX, PE_RGBA16I_FIX, REG_InstructionCache, REG_ExtraShaderInstructions2, REG_SmallMSAA, REG_BugFixes18, REG_TXEnhancements4, REG_PEEnhancements3, REG_Halti2, REG_Halti3, REG_Halti4, REG_Halti5, REG_RAWriteDepth, REG_YUV420Tiler, CACHE128B256BPERLINE, NEW_GPIPE, NO_ANISTRO_FILTER, NO_ASTC, RS_NEW_BASEADDR, PE_NO_ALPHA_TEST, SH_NO_ONECONST_LIMIT, VIP_V7, MSAA_FRAGMENT_OPERATION, REG_RSS8, BLT_64bpp_MASKED_CLEAR_FIX, BLT_8bpp_256TILE_FC_FIX, WIDELINE_TRIANGLE_EMU, REG_UnifiedSamplers, PE_A8B8G8R8, TX_INTEGER_COORDINATE_V2, TX_BORDER_CLAMP_FIX, PE_ADVANCE_BLEND_PART0, MSAA_FLOAT_64BIT |
| 0x8000/0x6207/0xa080007/0x0/0x19 | REG_FastClear, REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_HalfFloatPipe, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_LinearPE, REG_SuperTiledTexture, REG_LogicOp, REG_Halti1, TX_SEAMLESS_CUBE, REG_LineLoop, REG_TextureTileStatus, REG_BugFixes8, REG_BugFixes15, PE_32BPC_COLORMASK_FIX, PE_RGBA16I_FIX, REG_InstructionCache, REG_ExtraShaderInstructions2, REG_SmallMSAA, REG_BugFixes18, REG_TXEnhancements4, REG_PEEnhancements3, REG_Halti2, REG_Halti3, REG_Halti4, REG_Halti5, REG_RAWriteDepth, REG_YUV420Tiler, CACHE128B256BPERLINE, NEW_GPIPE, NO_ANISTRO_FILTER, NO_ASTC, RS_NEW_BASEADDR, PE_NO_ALPHA_TEST, SH_NO_ONECONST_LIMIT, VIP_V7, NN_XYDP0, NN_FLOAT_POST_MULT, TP_BFLOAT16, MSAA_FRAGMENT_OPERATION, REG_RSS8, BLT_64bpp_MASKED_CLEAR_FIX, BLT_8bpp_256TILE_FC_FIX, WIDELINE_TRIANGLE_EMU, REG_UnifiedSamplers, PE_A8B8G8R8, TX_INTEGER_COORDINATE_V2, TX_BORDER_CLAMP_FIX, PE_ADVANCE_BLEND_PART0 |
| 0x8000/0x6214/0x80002/0x0/0x33 | REG_FastClear, REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_HalfFloatPipe, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_LinearPE, REG_SuperTiledTexture, REG_LogicOp, REG_Halti1, TX_SEAMLESS_CUBE, REG_LineLoop, REG_TextureTileStatus, REG_BugFixes8, REG_BugFixes15, PE_32BPC_COLORMASK_FIX, PE_RGBA16I_FIX, REG_InstructionCache, REG_ExtraShaderInstructions2, REG_SmallMSAA, REG_BugFixes18, REG_TXEnhancements4, REG_PEEnhancements3, REG_Halti2, REG_BltEngine, REG_Halti3, REG_Halti4, REG_Halti5, REG_RAWriteDepth, REG_YUV420Tiler, CACHE128B256BPERLINE, NEW_GPIPE, NO_ASTC, V4Compression, RS_NEW_BASEADDR, PE_NO_ALPHA_TEST, SH_NO_ONECONST_LIMIT, DEC400, MSAA_FRAGMENT_OPERATION, REG_RSS8, BLT_64bpp_MASKED_CLEAR_FIX, BLT_8bpp_256TILE_FC_FIX, WIDELINE_TRIANGLE_EMU, REG_UnifiedSamplers, PE_A8B8G8R8, TX_INTEGER_COORDINATE_V2, TX_BORDER_CLAMP_FIX, PE_ADVANCE_BLEND_PART0, MSAA_FLOAT_64BIT |
| 0x8000/0x7004/0x45080009/0x0/0x7d | REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_HalfFloatPipe, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_LinearPE, REG_SuperTiledTexture, REG_LogicOp, REG_Halti1, REG_LineLoop, REG_TextureTileStatus, REG_BugFixes8, REG_BugFixes15, PE_32BPC_COLORMASK_FIX, PE_RGBA16I_FIX, REG_InstructionCache, REG_ExtraShaderInstructions2, REG_SmallMSAA, REG_BugFixes18, REG_TXEnhancements4, REG_PEEnhancements3, REG_Halti2, REG_Halti3, REG_Halti4, REG_Halti5, REG_RAWriteDepth, REG_YUV420Tiler, CACHE128B256BPERLINE, NEW_GPIPE, NO_ASTC, V4Compression, RS_NEW_BASEADDR, PE_NO_ALPHA_TEST, SH_NO_ONECONST_LIMIT, COMPUTE_ONLY, VIP_V7, MSAA_FRAGMENT_OPERATION, REG_RSS8, BLT_64bpp_MASKED_CLEAR_FIX, BLT_8bpp_256TILE_FC_FIX, REG_UnifiedSamplers, TX_INTEGER_COORDINATE_V2 |
| 0x8000/0x7004/0x45080009/0x1/0x7d | REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_HalfFloatPipe, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_LinearPE, REG_SuperTiledTexture, REG_LogicOp, REG_Halti1, REG_LineLoop, REG_TextureTileStatus, REG_BugFixes8, REG_BugFixes15, PE_32BPC_COLORMASK_FIX, PE_RGBA16I_FIX, REG_InstructionCache, REG_ExtraShaderInstructions2, REG_SmallMSAA, REG_BugFixes18, REG_TXEnhancements4, REG_PEEnhancements3, REG_Halti2, REG_Halti3, REG_Halti4, REG_Halti5, REG_RAWriteDepth, REG_YUV420Tiler, CACHE128B256BPERLINE, NEW_GPIPE, NO_ASTC, V4Compression, RS_NEW_BASEADDR, PE_NO_ALPHA_TEST, SH_NO_ONECONST_LIMIT, COMPUTE_ONLY, VIP_V7, MSAA_FRAGMENT_OPERATION, REG_RSS8, BLT_64bpp_MASKED_CLEAR_FIX, BLT_8bpp_256TILE_FC_FIX, REG_UnifiedSamplers, TX_INTEGER_COORDINATE_V2 |
| 0x8000/0x7120/0x45080009/0x0/0x88 | REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_HalfFloatPipe, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_LinearPE, REG_SuperTiledTexture, REG_LogicOp, REG_Halti1, REG_LineLoop, REG_TextureTileStatus, REG_BugFixes8, REG_BugFixes15, PE_32BPC_COLORMASK_FIX, PE_RGBA16I_FIX, REG_InstructionCache, REG_ExtraShaderInstructions2, REG_SmallMSAA, REG_BugFixes18, REG_TXEnhancements4, REG_PEEnhancements3, REG_Halti2, REG_Halti3, REG_Halti4, REG_Halti5, REG_RAWriteDepth, REG_YUV420Tiler, CACHE128B256BPERLINE, NEW_GPIPE, NO_ASTC, V4Compression, RS_NEW_BASEADDR, PE_NO_ALPHA_TEST, SH_NO_ONECONST_LIMIT, COMPUTE_ONLY, VIP_V7, MSAA_FRAGMENT_OPERATION, REG_RSS8, BLT_64bpp_MASKED_CLEAR_FIX, BLT_8bpp_256TILE_FC_FIX, REG_UnifiedSamplers, TX_INTEGER_COORDINATE_V2 |
| 0x8000/0x7131/0x5000009/0x8000000/0xa1 | REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_HalfFloatPipe, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_LinearPE, REG_SuperTiledTexture, REG_LogicOp, REG_Halti1, REG_LineLoop, REG_TextureTileStatus, REG_BugFixes8, REG_BugFixes15, PE_32BPC_COLORMASK_FIX, PE_RGBA16I_FIX, REG_InstructionCache, REG_ExtraShaderInstructions2, REG_SmallMSAA, REG_BugFixes18, REG_TXEnhancements4, REG_PEEnhancements3, REG_Halti2, REG_Halti3, REG_Halti4, REG_Halti5, REG_RAWriteDepth, REG_YUV420Tiler, CACHE128B256BPERLINE, NEW_GPIPE, NO_ASTC, V4Compression, RS_NEW_BASEADDR, PE_NO_ALPHA_TEST, SH_NO_ONECONST_LIMIT, COMPUTE_ONLY, VIP_V7, MSAA_FRAGMENT_OPERATION, REG_RSS8, BLT_64bpp_MASKED_CLEAR_FIX, BLT_8bpp_256TILE_FC_FIX, REG_UnifiedSamplers, TX_INTEGER_COORDINATE_V2 |
| 0x8000/0x7131/0x8000001/0x2000000/0x99 | REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_HalfFloatPipe, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_LinearPE, REG_SuperTiledTexture, REG_LogicOp, REG_Halti1, REG_LineLoop, REG_TextureTileStatus, REG_BugFixes8, REG_BugFixes15, PE_32BPC_COLORMASK_FIX, PE_RGBA16I_FIX, REG_InstructionCache, REG_ExtraShaderInstructions2, REG_SmallMSAA, REG_BugFixes18, REG_TXEnhancements4, REG_PEEnhancements3, REG_Halti2, REG_Halti3, REG_Halti4, REG_Halti5, REG_RAWriteDepth, REG_YUV420Tiler, CACHE128B256BPERLINE, NEW_GPIPE, NO_ASTC, V4Compression, RS_NEW_BASEADDR, PE_NO_ALPHA_TEST, SH_NO_ONECONST_LIMIT, COMPUTE_ONLY, VIP_V7, MSAA_FRAGMENT_OPERATION, REG_RSS8, BLT_64bpp_MASKED_CLEAR_FIX, BLT_8bpp_256TILE_FC_FIX, REG_UnifiedSamplers, TX_INTEGER_COORDINATE_V2 |
| 0x8000/0x8002/0x5080009/0x6000000/0x9f | REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_HalfFloatPipe, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_LinearPE, REG_SuperTiledTexture, REG_LogicOp, REG_Halti1, REG_LineLoop, REG_TextureTileStatus, REG_BugFixes8, REG_BugFixes15, PE_32BPC_COLORMASK_FIX, PE_RGBA16I_FIX, REG_InstructionCache, REG_ExtraShaderInstructions2, REG_SmallMSAA, REG_BugFixes18, REG_TXEnhancements4, REG_PEEnhancements3, REG_Halti2, REG_Halti3, REG_Halti4, REG_Halti5, REG_RAWriteDepth, REG_YUV420Tiler, CACHE128B256BPERLINE, NEW_GPIPE, NO_ASTC, V4Compression, RS_NEW_BASEADDR, PE_NO_ALPHA_TEST, SH_NO_ONECONST_LIMIT, COMPUTE_ONLY, VIP_V7, NN_XYDP0, MSAA_FRAGMENT_OPERATION, REG_RSS8, BLT_64bpp_MASKED_CLEAR_FIX, BLT_8bpp_256TILE_FC_FIX, REG_UnifiedSamplers, TX_INTEGER_COORDINATE_V2 |
| 0x8000/0x8002/0x5080009/0x6000000/0xa0 | REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_HalfFloatPipe, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_LinearPE, REG_SuperTiledTexture, REG_LogicOp, REG_Halti1, REG_LineLoop, REG_TextureTileStatus, REG_BugFixes8, REG_BugFixes15, PE_32BPC_COLORMASK_FIX, PE_RGBA16I_FIX, REG_InstructionCache, REG_ExtraShaderInstructions2, REG_SmallMSAA, REG_BugFixes18, REG_TXEnhancements4, REG_PEEnhancements3, REG_Halti2, REG_Halti3, REG_Halti4, REG_Halti5, REG_RAWriteDepth, REG_YUV420Tiler, CACHE128B256BPERLINE, NEW_GPIPE, NO_ASTC, V4Compression, RS_NEW_BASEADDR, PE_NO_ALPHA_TEST, SH_NO_ONECONST_LIMIT, COMPUTE_ONLY, VIP_V7, NN_XYDP0, MSAA_FRAGMENT_OPERATION, REG_RSS8, BLT_64bpp_MASKED_CLEAR_FIX, BLT_8bpp_256TILE_FC_FIX, REG_UnifiedSamplers, TX_INTEGER_COORDINATE_V2 |
| 0x8200/0x6401/0x82008/0x0/0x70 | REG_TessellationShaders, REG_FastClear, REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_HalfFloatPipe, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_LinearPE, REG_SuperTiledTexture, REG_LogicOp, REG_Halti1, TX_SEAMLESS_CUBE, REG_LineLoop, REG_TextureTileStatus, REG_BugFixes8, REG_BugFixes15, PE_32BPC_COLORMASK_FIX, PE_RGBA16I_FIX, REG_InstructionCache, REG_ExtraShaderInstructions2, REG_SmallMSAA, REG_BugFixes18, REG_TXEnhancements4, REG_PEEnhancements3, REG_Halti2, REG_BltEngine, REG_Halti3, REG_Halti4, REG_Halti5, REG_RAWriteDepth, REG_YUV420Tiler, CACHE128B256BPERLINE, NEW_GPIPE, V4Compression, RS_NEW_BASEADDR, PE_NO_ALPHA_TEST, SH_NO_ONECONST_LIMIT, MSAA_FRAGMENT_OPERATION, REG_RSS8, HWTFB, BLT_64bpp_MASKED_CLEAR_FIX, BLT_8bpp_256TILE_FC_FIX, REG_UnifiedSamplers, TX_INTEGER_COORDINATE_V2, PE_ADVANCE_BLEND_PART0, MSAA_FLOAT_64BIT |
| 0x9000/0x8101/0x5090009/0x4000000/0xb9 | REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_HalfFloatPipe, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_LinearPE, REG_SuperTiledTexture, REG_LogicOp, REG_Halti1, REG_LineLoop, REG_TextureTileStatus, REG_BugFixes8, REG_BugFixes15, PE_32BPC_COLORMASK_FIX, PE_RGBA16I_FIX, REG_InstructionCache, REG_ExtraShaderInstructions2, REG_SmallMSAA, REG_BugFixes18, REG_TXEnhancements4, REG_PEEnhancements3, REG_Halti2, REG_Halti3, REG_Halti4, REG_Halti5, REG_RAWriteDepth, REG_YUV420Tiler, CACHE128B256BPERLINE, NEW_GPIPE, NO_ASTC, V4Compression, RS_NEW_BASEADDR, PE_NO_ALPHA_TEST, SH_NO_ONECONST_LIMIT, COMPUTE_ONLY, VIP_V7, NN_XYDP0, MSAA_FRAGMENT_OPERATION, REG_RSS8, BLT_64bpp_MASKED_CLEAR_FIX, BLT_8bpp_256TILE_FC_FIX, REG_UnifiedSamplers, TX_INTEGER_COORDINATE_V2 |
| 0x9000/0x8102/0x5090009/0x8000000/0xbe | REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_HalfFloatPipe, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_LinearPE, REG_SuperTiledTexture, REG_LogicOp, REG_Halti1, REG_LineLoop, REG_TextureTileStatus, REG_BugFixes8, REG_BugFixes15, PE_32BPC_COLORMASK_FIX, PE_RGBA16I_FIX, REG_InstructionCache, REG_ExtraShaderInstructions2, REG_SmallMSAA, REG_BugFixes18, REG_TXEnhancements4, REG_PEEnhancements3, REG_Halti2, REG_Halti3, REG_Halti4, REG_Halti5, REG_RAWriteDepth, REG_YUV420Tiler, CACHE128B256BPERLINE, NEW_GPIPE, NO_ASTC, V4Compression, RS_NEW_BASEADDR, PE_NO_ALPHA_TEST, SH_NO_ONECONST_LIMIT, COMPUTE_ONLY, VIP_V7, NN_XYDP0, MSAA_FRAGMENT_OPERATION, REG_RSS8, BLT_64bpp_MASKED_CLEAR_FIX, BLT_8bpp_256TILE_FC_FIX, REG_UnifiedSamplers, TX_INTEGER_COORDINATE_V2 |
| 0x9000/0x8302/0x5090009/0x8000000/0xe8 | REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_HalfFloatPipe, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_LinearPE, REG_SuperTiledTexture, REG_LogicOp, REG_Halti1, REG_LineLoop, REG_TextureTileStatus, REG_BugFixes8, REG_BugFixes15, PE_32BPC_COLORMASK_FIX, PE_RGBA16I_FIX, REG_InstructionCache, REG_ExtraShaderInstructions2, REG_SmallMSAA, REG_BugFixes18, REG_TXEnhancements4, REG_PEEnhancements3, REG_Halti2, REG_Halti3, REG_Halti4, REG_Halti5, REG_RAWriteDepth, REG_YUV420Tiler, CACHE128B256BPERLINE, NEW_GPIPE, NO_ASTC, V4Compression, RS_NEW_BASEADDR, PE_NO_ALPHA_TEST, SH_NO_ONECONST_LIMIT, COMPUTE_ONLY, VIP_V7, NN_XYDP0, NN_FLOAT_POST_MULT, TP_BFLOAT16, MSAA_FRAGMENT_OPERATION, REG_RSS8, BLT_64bpp_MASKED_CLEAR_FIX, BLT_8bpp_256TILE_FC_FIX, REG_UnifiedSamplers, TX_INTEGER_COORDINATE_V2 |
| 0x9000/0x8303/0x809000c/0x3000000/0xee | REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_HalfFloatPipe, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_LinearPE, REG_SuperTiledTexture, REG_LogicOp, REG_Halti1, REG_LineLoop, REG_TextureTileStatus, REG_BugFixes8, REG_BugFixes15, PE_32BPC_COLORMASK_FIX, PE_RGBA16I_FIX, REG_InstructionCache, REG_ExtraShaderInstructions2, REG_SmallMSAA, REG_BugFixes18, REG_TXEnhancements4, REG_PEEnhancements3, REG_Halti2, REG_Halti3, REG_Halti4, REG_Halti5, REG_RAWriteDepth, REG_YUV420Tiler, CACHE128B256BPERLINE, NEW_GPIPE, NO_ASTC, V4Compression, RS_NEW_BASEADDR, PE_NO_ALPHA_TEST, SH_NO_ONECONST_LIMIT, COMPUTE_ONLY, VIP_V7, NN_XYDP0, NN_FLOAT_POST_MULT, MSAA_FRAGMENT_OPERATION, REG_RSS8, BLT_64bpp_MASKED_CLEAR_FIX, BLT_8bpp_256TILE_FC_FIX, REG_UnifiedSamplers, TX_INTEGER_COORDINATE_V2 |
| 0x9000/0x8304/0x5090009/0xc000000/0xdf | REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_HalfFloatPipe, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_LinearPE, REG_SuperTiledTexture, REG_LogicOp, REG_Halti1, REG_LineLoop, REG_TextureTileStatus, REG_BugFixes8, REG_BugFixes15, PE_32BPC_COLORMASK_FIX, PE_RGBA16I_FIX, REG_InstructionCache, REG_ExtraShaderInstructions2, REG_SmallMSAA, REG_BugFixes18, REG_TXEnhancements4, REG_PEEnhancements3, REG_Halti2, REG_Halti3, REG_Halti4, REG_Halti5, REG_RAWriteDepth, REG_YUV420Tiler, CACHE128B256BPERLINE, NEW_GPIPE, NO_ASTC, V4Compression, RS_NEW_BASEADDR, PE_NO_ALPHA_TEST, SH_NO_ONECONST_LIMIT, COMPUTE_ONLY, VIP_V7, NN_XYDP0, NN_FLOAT_POST_MULT, TP_BFLOAT16, MSAA_FRAGMENT_OPERATION, REG_RSS8, BLT_64bpp_MASKED_CLEAR_FIX, BLT_8bpp_256TILE_FC_FIX, REG_UnifiedSamplers, TX_INTEGER_COORDINATE_V2 |
| 0x9000/0x9001/0x5090001/0x4000000/0x1000000e | REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_HalfFloatPipe, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_LinearPE, REG_SuperTiledTexture, REG_LogicOp, REG_Halti1, REG_LineLoop, REG_TextureTileStatus, REG_BugFixes8, REG_BugFixes15, PE_32BPC_COLORMASK_FIX, PE_RGBA16I_FIX, REG_InstructionCache, REG_ExtraShaderInstructions2, REG_SmallMSAA, REG_BugFixes18, REG_TXEnhancements4, REG_PEEnhancements3, REG_Halti2, REG_Halti3, REG_Halti4, REG_Halti5, REG_RAWriteDepth, REG_YUV420Tiler, CACHE128B256BPERLINE, NEW_GPIPE, NO_ASTC, V4Compression, RS_NEW_BASEADDR, PE_NO_ALPHA_TEST, SH_NO_ONECONST_LIMIT, COMPUTE_ONLY, VIP_V7, NN_XYDP0, NN_FLOAT_POST_MULT, TP_BFLOAT16, MSAA_FRAGMENT_OPERATION, REG_RSS8, BLT_64bpp_MASKED_CLEAR_FIX, BLT_8bpp_256TILE_FC_FIX, REG_UnifiedSamplers, TX_INTEGER_COORDINATE_V2 |
| 0x9000/0x9002/0x5090009/0xc000000/0x1000000b | REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_HalfFloatPipe, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_LinearPE, REG_SuperTiledTexture, REG_LogicOp, REG_Halti1, REG_LineLoop, REG_TextureTileStatus, REG_BugFixes8, REG_BugFixes15, PE_32BPC_COLORMASK_FIX, PE_RGBA16I_FIX, REG_InstructionCache, REG_ExtraShaderInstructions2, REG_SmallMSAA, REG_BugFixes18, REG_TXEnhancements4, REG_PEEnhancements3, REG_Halti2, REG_Halti3, REG_Halti4, REG_Halti5, REG_RAWriteDepth, REG_YUV420Tiler, CACHE128B256BPERLINE, NEW_GPIPE, NO_ASTC, V4Compression, RS_NEW_BASEADDR, PE_NO_ALPHA_TEST, SH_NO_ONECONST_LIMIT, COMPUTE_ONLY, VIP_V7, NN_XYDP0, NN_FLOAT_POST_MULT, TP_BFLOAT16, MSAA_FRAGMENT_OPERATION, REG_RSS8, BLT_64bpp_MASKED_CLEAR_FIX, BLT_8bpp_256TILE_FC_FIX, REG_UnifiedSamplers, TX_INTEGER_COORDINATE_V2 |
| 0x9000/0x9003/0x5090009/0x6000000/0x10000016 | REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_HalfFloatPipe, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_LinearPE, REG_SuperTiledTexture, REG_LogicOp, REG_Halti1, REG_LineLoop, REG_TextureTileStatus, REG_BugFixes8, REG_BugFixes15, PE_32BPC_COLORMASK_FIX, PE_RGBA16I_FIX, REG_InstructionCache, REG_ExtraShaderInstructions2, REG_SmallMSAA, REG_BugFixes18, REG_TXEnhancements4, REG_PEEnhancements3, REG_Halti2, REG_Halti3, REG_Halti4, REG_Halti5, REG_RAWriteDepth, REG_YUV420Tiler, CACHE128B256BPERLINE, NEW_GPIPE, NO_ASTC, V4Compression, RS_NEW_BASEADDR, PE_NO_ALPHA_TEST, SH_NO_ONECONST_LIMIT, COMPUTE_ONLY, VIP_V7, NN_XYDP0, NN_FLOAT_POST_MULT, TP_BFLOAT16, MSAA_FRAGMENT_OPERATION, REG_RSS8, BLT_64bpp_MASKED_CLEAR_FIX, BLT_8bpp_256TILE_FC_FIX, REG_UnifiedSamplers, TX_INTEGER_COORDINATE_V2 |
| 0x9000/0x9113/0x509000b/0xc000000/0x10000021 | REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_HalfFloatPipe, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_LinearPE, REG_SuperTiledTexture, REG_LogicOp, REG_Halti1, REG_LineLoop, REG_TextureTileStatus, REG_BugFixes8, REG_BugFixes15, PE_32BPC_COLORMASK_FIX, PE_RGBA16I_FIX, REG_InstructionCache, REG_ExtraShaderInstructions2, REG_SmallMSAA, REG_BugFixes18, REG_TXEnhancements4, REG_PEEnhancements3, REG_Halti2, REG_Halti3, REG_Halti4, REG_Halti5, REG_RAWriteDepth, REG_YUV420Tiler, CACHE128B256BPERLINE, NEW_GPIPE, NO_ASTC, V4Compression, RS_NEW_BASEADDR, PE_NO_ALPHA_TEST, SH_NO_ONECONST_LIMIT, COMPUTE_ONLY, VIP_V7, NN_XYDP0, NN_FLOAT_POST_MULT, TP_BFLOAT16, MSAA_FRAGMENT_OPERATION, REG_RSS8, BLT_64bpp_MASKED_CLEAR_FIX, BLT_8bpp_256TILE_FC_FIX, REG_UnifiedSamplers, TX_INTEGER_COORDINATE_V2 |
| 0x9000/0x9202/0x5090009/0x8000000/0x1000003b | REG_Pipe3D, REG_FE20BitIndex, REG_MSAA, REG_DXTTextureCompression, REG_ETC1TextureCompression, REG_MC20, REG_Render8K, REG_Texture8K, REG_ExtraShaderInstructions0, REG_ExtraShaderInstructions1, REG_TileStatus2Bits, REG_SuperTiled32x32, REG_CorrectAutoDisable1, REG_TextureHorizontalAlignmentSelect, REG_MMU, REG_HalfFloatPipe, REG_WideLine, REG_Halti0, REG_NonPowerOfTwo, REG_LinearTextureSupport, REG_LinearPE, REG_SuperTiledTexture, REG_LogicOp, REG_Halti1, REG_LineLoop, REG_TextureTileStatus, REG_BugFixes8, REG_BugFixes15, PE_32BPC_COLORMASK_FIX, PE_RGBA16I_FIX, REG_InstructionCache, REG_ExtraShaderInstructions2, REG_SmallMSAA, REG_BugFixes18, REG_TXEnhancements4, REG_PEEnhancements3, REG_Halti2, REG_Halti3, REG_Halti4, REG_Halti5, REG_RAWriteDepth, REG_YUV420Tiler, CACHE128B256BPERLINE, NEW_GPIPE, NO_ASTC, V4Compression, RS_NEW_BASEADDR, PE_NO_ALPHA_TEST, SH_NO_ONECONST_LIMIT, COMPUTE_ONLY, VIP_V7, NN_XYDP0, NN_FLOAT_POST_MULT, TP_BFLOAT16, MSAA_FRAGMENT_OPERATION, REG_RSS8, BLT_64bpp_MASKED_CLEAR_FIX, BLT_8bpp_256TILE_FC_FIX, REG_UnifiedSamplers, TX_INTEGER_COORDINATE_V2 |
