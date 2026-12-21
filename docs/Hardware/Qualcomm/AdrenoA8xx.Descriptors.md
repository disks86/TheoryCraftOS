# Adreno A8xx: descriptor layouts

Generated from `src/freedreno/registers/adreno/a8xx_descriptors.xml` (Mesa commit 3a97c266). Companion of
[AdrenoA8xx.md](AdrenoA8xx.md). Each row is one 32-bit dword of the descriptor; "Offset" is the dword index.
A field tagged `[DESC_...]` exists only in that descriptor flavour: `DESC_SINGLE_PLANE` (ordinary image),
`DESC_MULTI_PLANE` (YUV image with separate U/V planes), `DESC_BUFFER` (texel/storage buffer) and `DESC_WEIGHT`
(QCOM image-processing weight texture). Fields without a tag apply to all flavours.

## Sampler descriptor (A8XX_TEX_SAMP, 4 dwords)

| Dword | Name | Bits | Usage | Fields |
|---|---|---|---|---|
| 0x00000 | 0 | 32 |  | `0` MIPFILTER_LINEAR_NEAR : boolean<br>`1` MIPMAPING_DIS : boolean<br>`3:2` XY_MAG : a6xx_tex_filter<br>`5:4` XY_MIN : a6xx_tex_filter<br>`8:6` WRAP_S : a6xx_tex_clamp<br>`11:9` WRAP_T : a6xx_tex_clamp<br>`14:12` WRAP_R : a6xx_tex_clamp<br>`15` MSAA_BOX_FILTERING : boolean<br>`28:16` LOD_BIAS : fixed (radix 8)<br>`31:29` ANISO : a6xx_tex_aniso |
| 0x00001 | 1 | 32 |  | `11:0` MAX_LOD : ufixed (radix 8)<br>`23:12` MIN_LOD : ufixed (radix 8)<br>`25:24` REDUCTION_MODE : a6xx_reduction_mode<br>`28:26` COMPARE_FUNC : adreno_compare_func<br>`29` CHROMA_LINEAR : boolean<br>`30` CUBEMAPSEAMLESSFILTOFF : boolean<br>`31` UNNORM_COORDS : boolean |
| 0x00002 | 2 | 32 |  | `0` FASTBORDERCOLOREN : boolean<br>`2:1` FASTBORDERCOLOR : a6xx_fast_border_color<br>`31:7` BCOLOR |
| 0x00003 | 3 | 32 |  |  |

## Texture / image / buffer descriptor (A8XX_TEX_MEMOBJ, 16 dwords)

| Dword | Name | Bits | Usage | Fields |
|---|---|---|---|---|
| 0x00000 | 0 | 32 |  | `31:0` INSTANCE_DESC_BASE_LO [DESC_BUFFER]<br>`31:6` BASE_LO (shr 6) [DESC_SINGLE_PLANE DESC_MULTI_PLANE DESC_WEIGHT] |
| 0x00001 | 1 | 32 |  | `16:0` BASE_HI [DESC_SINGLE_PLANE DESC_MULTI_PLANE DESC_WEIGHT]<br>`16:0` INSTANCE_DESC_BASE_HI [DESC_BUFFER]<br>`19:17` TYPE : a6xx_tex_type<br>`31:20` DEPTH : uint [DESC_SINGLE_PLANE DESC_WEIGHT]<br>`31:20` STRUCTSIZETEXELS : uint [DESC_BUFFER] |
| 0x00002 | 2 | 32 |  | `14:0` WIDTH : uint [DESC_SINGLE_PLANE DESC_MULTI_PLANE DESC_WEIGHT]<br>`31:0` NUM_ELEMENTS : uint [DESC_BUFFER]<br>`29:15` HEIGHT : uint [DESC_SINGLE_PLANE DESC_MULTI_PLANE DESC_WEIGHT]<br>`31:30` SAMPLES : a3xx_msaa_samples [DESC_SINGLE_PLANE DESC_WEIGHT] |
| 0x00003 | 3 | 32 |  | `7:0` FMT : a6xx_format<br>`9:8` SWAP : a3xx_color_swap<br>`12:10` SWIZ_X : a8xx_tex_swiz [DESC_SINGLE_PLANE DESC_MULTI_PLANE DESC_BUFFER]<br>`15:13` SWIZ_Y : a8xx_tex_swiz [DESC_SINGLE_PLANE DESC_MULTI_PLANE DESC_BUFFER]<br>`18:16` SWIZ_Z : a8xx_tex_swiz [DESC_SINGLE_PLANE DESC_MULTI_PLANE DESC_BUFFER]<br>`21:19` SWIZ_W : a8xx_tex_swiz [DESC_SINGLE_PLANE DESC_MULTI_PLANE DESC_BUFFER] |
| 0x00004 | 4 | 32 |  | `1:0` TILE_MODE : a6xx_tile_mode [DESC_SINGLE_PLANE DESC_MULTI_PLANE DESC_WEIGHT]<br>`2` FLAG : boolean [DESC_SINGLE_PLANE DESC_MULTI_PLANE DESC_WEIGHT]<br>`3` PRT_EN : boolean [DESC_SINGLE_PLANE DESC_WEIGHT]<br>`4` TILE_ALL : boolean [DESC_SINGLE_PLANE]<br>`5` SRGB : boolean<br>`31:6` FLAG_LO (shr 6) [DESC_SINGLE_PLANE]<br>`31:6` BASE_U_LO (shr 6) [DESC_MULTI_PLANE] |
| 0x00005 | 5 | 32 |  | `6:0` FILTER_SIZE_X : uint [DESC_WEIGHT]<br>`16:0` FLAG_HI [DESC_SINGLE_PLANE]<br>`16:0` BASE_U_HI [DESC_MULTI_PLANE]<br>`13:7` FILTER_SIZE_Y : uint [DESC_WEIGHT]<br>`24:17` FLAG_BUFFER_PITCH : uint (shr 6) [DESC_SINGLE_PLANE DESC_MULTI_PLANE]<br>`24:19` FILTER_OFFSET_X : uint [DESC_WEIGHT]<br>`30:25` FILTER_OFFSET_Y : uint [DESC_WEIGHT]<br>`29` ALL_SAMPLES_CENTER : boolean [DESC_SINGLE_PLANE]<br>`31` MUTABLEEN : boolean [DESC_SINGLE_PLANE DESC_WEIGHT] |
| 0x00006 | 6 | 32 |  | `23:0` TEX_LINE_OFFSET : uint [DESC_SINGLE_PLANE DESC_MULTI_PLANE DESC_WEIGHT]<br>`27:24` MIN_LINE_OFFSET : uint [DESC_SINGLE_PLANE DESC_MULTI_PLANE DESC_WEIGHT]<br>`31:28` MIPLVLS : uint [DESC_SINGLE_PLANE DESC_WEIGHT] |
| 0x00007 | 7 | 32 |  | `22:0` ARRAY_SLICE_OFFSET : uint (shr 12) [DESC_SINGLE_PLANE DESC_WEIGHT]<br>`23` ASO_UNIT [DESC_SINGLE_PLANE DESC_WEIGHT]<br>`25:24` UV_OFFSET_H : ufixed (radix 2) [DESC_MULTI_PLANE]<br>`27:24` MIN_ARRAY_SLIZE_OFFSET (shr 12) [DESC_SINGLE_PLANE]<br>`27:24` DILATION : uint [DESC_WEIGHT]<br>`27:26` UV_OFFSET_V : ufixed (radix 2) [DESC_MULTI_PLANE]<br>`28` GMEM_TILING_FALLBACK_EN : boolean [DESC_SINGLE_PLANE]<br>`30:28` LOG2_PHASES : uint [DESC_WEIGHT]<br>`30` CORNER_BASED_EN : boolean [DESC_SINGLE_PLANE DESC_MULTI_PLANE]<br>`31` GMEM_FULL_SURF : boolean [DESC_SINGLE_PLANE DESC_MULTI_PLANE DESC_WEIGHT] |
| 0x00008 | 8 | 32 |  | `14:0` FLAG_ARRAY_PITCH : uint (shr 12) [DESC_SINGLE_PLANE]<br>`31:6` BASE_V_LO (shr 6) [DESC_MULTI_PLANE]<br>`27:24` FLAG_BUFFER_LOGW : uint [DESC_SINGLE_PLANE]<br>`31:28` FLAG_BUFFER_LOGH : uint [DESC_SINGLE_PLANE] |
| 0x00009 | 9 | 32 |  | `16:0` BASE_V_HI [DESC_MULTI_PLANE]<br>`26:17` UV_PITCH (shr 6) [DESC_MULTI_PLANE]<br>`30:19` MIN_LOD_CLAMP : ufixed (radix 8) [DESC_SINGLE_PLANE] |
| 0x0000a | 10 | 32 |  |  |
| 0x0000b | 11 | 32 |  |  |
| 0x0000c | 12 | 32 |  |  |
| 0x0000d | 13 | 32 |  |  |
| 0x0000e | 14 | 32 |  |  |
| 0x0000f | 15 | 32 |  |  |

## Mesh shader descriptor read by the AQE (A8XX_MESH_SHADER)

| Dword | Name | Bits | Usage | Fields |
|---|---|---|---|---|
| 0x00000 | 0 | 32 |  | `0` TASK_SHADER_EN : boolean<br>`1` SKIP_DRAW : boolean<br>`2` MESH_VIS_EN : boolean<br>`3` USE_PRIMITIVE_VARYINGS : boolean<br>`6:5` PRIM_TYPE : a8xx_mesh_prim_type<br>`7` SET_CS_BASE : boolean<br>`8` PS_PER_PRIMITIVE_VARYING : boolean<br>`9` MESH_VIS_PER_VIEW : boolean<br>`10` SET_PS_BASE : boolean |
| 0x00001 | TASK_IB_BASE | 64 |  | value : address |
| 0x00003 | 3 | 32 |  | `19:0` TASK_IB_SIZE |
| 0x00004 | MESH_IB_BASE | 64 |  | value : address |
| 0x00006 | 6 | 32 |  | `19:0` MESH_IB_SIZE |
| 0x00007 | INDEX_MESH_STRIDE | 32 |  |  |
| 0x00008 | INDEX_VIEW_STRIDE | 32 |  |  |
| 0x00009 | VARYING_MESH_STRIDE | 32 |  |  |
| 0x0000a | VARYING_VIEW_STRIDE | 32 |  |  |
| 0x0000b | PRIMITIVE_VARYING_MESH_STRIDE | 32 |  |  |
| 0x0000c | PRIMITIVE_VARYING_VIEW_SRIDE | 32 |  |  |
| 0x0000d | MESH_VIS_MESH_STRIDE | 32 |  |  |
| 0x0000e | 14 | 32 |  |  |
| 0x0000f | VERTEX_OFFSET_VIEW_STRIDE | 32 |  |  |
| 0x00010 | 16 | 32 |  |  |
| 0x00011 | 17 | 32 |  | `0` MESHSHADEREN : boolean<br>`1` VIEW : boolean<br>`2` LAYER : boolean<br>`3` SHADINGRATE : boolean |
| 0x00012 | TASK_NDRANGE_0 | 32 |  | `1:0` KERNELDIM : uint<br>`11:2` LOCALSIZEX : uint<br>`21:12` LOCALSIZEY : uint<br>`31:22` LOCALSIZEZ : uint |
| 0x00013 | MESH_NDRANGE_0 | 32 |  | `1:0` KERNELDIM : uint<br>`11:2` LOCALSIZEX : uint<br>`21:12` LOCALSIZEY : uint<br>`31:22` LOCALSIZEZ : uint |
| 0x00014 | TASK_CS_BASE | 64 |  | value : address |
| 0x00016 | MESH_CS_BASE | 64 |  | value : address |
| 0x00018 | SP_PS_BASE | 64 |  | value : address |

## Uniform buffer descriptor (A6XX_UBO, unchanged on A8xx)

| Dword | Name | Bits | Usage | Fields |
|---|---|---|---|---|
| 0x00000 | 0 | 32 |  | `31:0` BASE_LO |
| 0x00001 | 1 | 32 |  | `16:0` BASE_HI<br>`31:17` SIZE |
