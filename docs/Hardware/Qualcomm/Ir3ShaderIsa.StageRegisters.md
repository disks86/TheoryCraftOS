# ir3 shader ISA: A6xx-A8xx shader-interface registers

Companion to [Ir3ShaderIsa.md](Ir3ShaderIsa.md). Generated from Mesa's register database
(`src/freedreno/registers/adreno/a6xx.xml`, domain `A6XX`, Mesa 3a97c266), filtered to the registers that describe a
shader program to the hardware: the SP (shader processor) and HLSQ (high-level sequencer) per-stage registers, vertex
fetch destinations, varying linkage (VPC), interpolation and fragment output registers. Performance counters are left out.
For the full register set of each generation see the device documents.

- **Offset** is the dword register offset (multiply by 4 for the byte offset in the register aperture). Arrays give the
  offset of element 0 and the stride in dwords.
- **Gens** is the `variants` attribute: `A6XX` = A6xx only, `A7XX-` = A7xx and later, empty = every generation the
  database covers (A6xx, A7xx, A8xx). A register listed twice at one offset has a different layout per generation.
- **Use** is the database's usage hint: `draw` (graphics state), `compute`, `cmd` (per command buffer), `rp_blit`.
- **Fields**: `NAME[hi:lo] type`; `value >> n` means the register holds the value shifted right by n bits.

| Offset | Register | Width | Gens | Use | Fields |
|---|---|---|---|---|---|
| 0x0ce2 | SP_UNKNOWN_0CE2 | 64 | A7XX- | cmd |  |
| 0x0ce4 | SP_UNKNOWN_0CE4 | 64 | A7XX- | cmd |  |
| 0x0ce6 | SP_UNKNOWN_0CE6 | 64 | A7XX- | cmd |  |
| 0x8005 | GRAS_CL_INTERP_CNTL | 32 | A6XX-A7XX | draw | IJ_PERSP_PIXEL[0] boolean<br>IJ_PERSP_CENTROID[1] boolean<br>IJ_PERSP_SAMPLE[2] boolean<br>IJ_LINEAR_PIXEL[3] boolean<br>IJ_LINEAR_CENTROID[4] boolean<br>IJ_LINEAR_SAMPLE[5] boolean<br>COORD_MASK[9:6] hex<br>FACENESS[10] boolean (A7XX-)<br>CENTERRHW[11] boolean (A7XX-) |
| 0x8080 | GRAS_CL_INTERP_CNTL | 32 | A8XX- | draw | IJ_PERSP_PIXEL[0] boolean<br>IJ_PERSP_CENTROID[1] boolean<br>IJ_PERSP_SAMPLE[2] boolean<br>IJ_LINEAR_PIXEL[3] boolean<br>IJ_LINEAR_CENTROID[4] boolean<br>IJ_LINEAR_SAMPLE[5] boolean<br>COORD_MASK[9:6] hex<br>FACENESS[10] boolean (A7XX-)<br>CENTERRHW[11] boolean (A7XX-) |
| 0x8809 | RB_INTERP_CNTL | 32 |  | draw | IJ_PERSP_PIXEL[0] boolean<br>IJ_PERSP_CENTROID[1] boolean<br>IJ_PERSP_SAMPLE[2] boolean<br>IJ_LINEAR_PIXEL[3] boolean<br>IJ_LINEAR_CENTROID[4] boolean<br>IJ_LINEAR_SAMPLE[5] boolean<br>COORD_MASK[9:6] hex<br>INTERP_EN[10] boolean |
| 0x880a | RB_PS_INPUT_CNTL | 32 |  | draw | SAMPLEMASK[0] boolean<br>POSTDEPTHCOVERAGE[1] boolean<br>FACENESS[2] boolean<br>SAMPLEID[3] boolean<br>FRAGCOORDSAMPLEMODE[5:4] a6xx_fragcoord_sample_mode (0=FRAGCOORD_CENTER, 3=FRAGCOORD_SAMPLE)<br>CENTERRHW[6] boolean<br>LINELENGTHEN[7] boolean<br>FOVEATION[8] boolean |
| 0x880b | RB_PS_OUTPUT_CNTL | 32 |  | draw | DUAL_COLOR_IN_ENABLE[0] boolean<br>FRAG_WRITES_Z[1] boolean<br>FRAG_WRITES_SAMPMASK[2] boolean<br>FRAG_WRITES_STENCILREF[3] boolean |
| 0x880c | RB_PS_MRT_CNTL | 32 |  | draw | MRT[3:0] uint |
| 0x880d | RB_PS_OUTPUT_MASK | 32 |  | draw | RT0[3:0]<br>RT1[7:4]<br>RT2[11:8]<br>RT3[15:12]<br>RT4[19:16]<br>RT5[23:20]<br>RT6[27:24]<br>RT7[31:28] |
| 0x8810 | RB_PS_SAMPLEFREQ_CNTL | 32 |  | draw | PER_SAMP_MODE[0] boolean |
| 0x881f | RB_PS_CNTL | 32 | A8XX- | draw | PIXLODENABLE[0] boolean<br>LODPIXMASK[1] boolean |
| 0x90c0 | VPC_GS_PARAM_0 | 32 | A8XX- | draw | GS_VERTICES_OUT[7:0] uint<br>GS_INVOCATIONS[14:10] uint<br>LINELENGTHEN[15] boolean<br>GS_OUTPUT[17:16] a6xx_tess_output (0x0=TESS_POINTS, 0x1=TESS_LINES, 0x2=TESS_CW_TRIS, 0x3=TESS_CCW_TRIS)<br>UNK18[18] |
| 0x90c1 | VPC_STEREO_RENDERING_VIEWMASK | 32 | A8XX- | draw | (hex) |
| 0x9100 | VPC_GS_PARAM | 32 | A6XX | draw | LINELENGTHLOC[7:0] uint |
| 0x9101 | VPC_VS_CLIP_CULL_CNTL | 32 | A6XX-A7XX | draw | CLIP_MASK[7:0] uint<br>CLIP_DIST_03_LOC[15:8] uint<br>CLIP_DIST_47_LOC[23:16] uint |
| 0x9102 | VPC_GS_CLIP_CULL_CNTL | 32 | A6XX-A7XX | draw | CLIP_MASK[7:0] uint<br>CLIP_DIST_03_LOC[15:8] uint<br>CLIP_DIST_47_LOC[23:16] uint |
| 0x9103 | VPC_DS_CLIP_CULL_CNTL | 32 | A6XX-A7XX | draw | CLIP_MASK[7:0] uint<br>CLIP_DIST_03_LOC[15:8] uint<br>CLIP_DIST_47_LOC[23:16] uint |
| 0x9104 | VPC_VS_SIV_CNTL | 32 | A6XX-A7XX | draw | LAYERLOC[7:0] uint<br>VIEWLOC[15:8] uint<br>SHADINGRATELOC[23:16] uint (A7XX-) |
| 0x9105 | VPC_GS_SIV_CNTL | 32 | A6XX-A7XX | draw | LAYERLOC[7:0] uint<br>VIEWLOC[15:8] uint<br>SHADINGRATELOC[23:16] uint (A7XX-) |
| 0x9106 | VPC_DS_SIV_CNTL | 32 | A6XX-A7XX | draw | LAYERLOC[7:0] uint<br>VIEWLOC[15:8] uint<br>SHADINGRATELOC[23:16] uint (A7XX-) |
| 0x9107 | VPC_RAST_STREAM_CNTL | 32 | A6XX-A7XX | draw | STREAM[1:0] uint<br>DISCARD[2] boolean |
| 0x9108 | VPC_RAST_CNTL | 32 | A6XX-A7XX | draw | MODE[1:0] a6xx_polygon_mode (1=POLYMODE6_POINTS, 2=POLYMODE6_LINES, 3=POLYMODE6_TRIANGLES) |
| 0x9109 | VPC_PC_CNTL | 32 | A7XX | draw | PRIMITIVE_RESTART[0] boolean<br>PROVOKING_VTX_LAST[1] boolean<br>D3D_VERTEX_ORDERING[2] boolean<br>UNK3[3] boolean |
| 0x910a | VPC_GS_PARAM_0 | 32 | A7XX | draw | GS_VERTICES_OUT[7:0] uint<br>GS_INVOCATIONS[14:10] uint<br>LINELENGTHEN[15] boolean<br>GS_OUTPUT[17:16] a6xx_tess_output (0x0=TESS_POINTS, 0x1=TESS_LINES, 0x2=TESS_CW_TRIS, 0x3=TESS_CCW_TRIS)<br>UNK18[18] |
| 0x910b | VPC_STEREO_RENDERING_VIEWMASK | 32 | A7XX | draw | (hex) |
| 0x910c | VPC_STEREO_RENDERING_CNTL | 32 | A7XX | draw | ENABLE[0] boolean<br>DISABLEMULTIPOS[1] boolean<br>VIEWS[6:2] uint |
| 0x9180 | VPC_SO_MAPPING_WPTR | 32 | A8XX- | draw | ADDR[7:0] hex<br>RESET[16] boolean |
| 0x9181 | VPC_SO_MAPPING_PORT | 32 | A8XX- | draw | A_BUF[1:0] uint<br>A_OFF[10:2] uint (value >> 2)<br>A_EN[11] boolean<br>B_BUF[13:12] uint<br>B_OFF[22:14] uint (value >> 2)<br>B_EN[23] boolean |
| 0x9182 | VPC_SO_QUERY_BASE | 64 | A8XX- | cmd | (waddress) |
| 0x9184 | VPC_SO_BUFFER_BASE[4] (stride 7) | 64 | A8XX- | cmd | (waddress) |
| 0x9186 | VPC_SO_BUFFER_SIZE[4] (stride 7) | 32 | A8XX- | cmd |  |
| 0x9187 | VPC_SO_BUFFER_STRIDE[4] (stride 7) | 32 | A8XX- | cmd |  |
| 0x9188 | VPC_SO_BUFFER_OFFSET[4] (stride 7) | 32 | A8XX- | cmd |  |
| 0x9189 | VPC_SO_FLUSH_BASE[4] (stride 7) | 64 | A8XX- | cmd | (waddress) |
| 0x9200 | VPC_VARYING_INTERP_MODE_MODE[8] (stride 1) | 32 | A6XX-A7XX | draw |  |
| 0x9208 | VPC_VARYING_REPLACE_MODE_MODE[8] (stride 1) | 32 | A6XX-A7XX | draw |  |
| 0x9210 | VPC_UNKNOWN_9210 | 32 | A6XX | cmd |  |
| 0x9211 | VPC_UNKNOWN_9211 | 32 | A6XX | cmd |  |
| 0x9212 | VPC_VARYING_LM_TRANSFER_CNTL_DISABLE[4] (stride 1) | 32 | A6XX-A7XX | draw |  |
| 0x9216 | VPC_SO_MAPPING_WPTR | 32 | A6XX-A7XX | draw | ADDR[7:0] hex<br>RESET[16] boolean |
| 0x9217 | VPC_SO_MAPPING_PORT | 32 | A6XX-A7XX | draw | A_BUF[1:0] uint<br>A_OFF[10:2] uint (value >> 2)<br>A_EN[11] boolean<br>B_BUF[13:12] uint<br>B_OFF[22:14] uint (value >> 2)<br>B_EN[23] boolean |
| 0x9218 | VPC_SO_QUERY_BASE | 64 | A6XX-A7XX | cmd | (waddress) |
| 0x921a | VPC_SO_BUFFER_BASE[4] (stride 7) | 64 | A6XX-A7XX | cmd | (waddress) |
| 0x921c | VPC_SO_BUFFER_SIZE[4] (stride 7) | 32 | A6XX-A7XX | cmd |  |
| 0x921d | VPC_SO_BUFFER_STRIDE[4] (stride 7) | 32 | A6XX-A7XX | cmd |  |
| 0x921e | VPC_SO_BUFFER_OFFSET[4] (stride 7) | 32 | A6XX-A7XX | cmd |  |
| 0x921f | VPC_SO_FLUSH_BASE[4] (stride 7) | 64 | A6XX-A7XX | cmd | (waddress) |
| 0x9236 | VPC_REPLACE_MODE_CNTL | 32 | A6XX-A7XX | cmd | INVERT[0] boolean |
| 0x9237 | VPC_PA_CNTL | 32 | A7XX | cmd | NUMTOTALPAVAR[7:0] uint<br>STARTVARYID4PA[15:8] uint<br>VPCPAFETCHEN[16] boolean |
| 0x923b | VPC_PA_BUFFER_STRIDE | 32 | A7XX | cmd | (uint) |
| 0x9240 | VPC_VARYING_INTERP_MODE_MODE[8] (stride 1) | 32 | A8XX- | draw |  |
| 0x9248 | VPC_VARYING_REPLACE_MODE_MODE[8] (stride 1) | 32 | A8XX- | draw |  |
| 0x9252 | VPC_VARYING_LM_TRANSFER_CNTL_DISABLE[4] (stride 1) | 32 | A8XX- | draw |  |
| 0x927b | VPC_PA_BUFFER_STRIDE | 32 | A8XX- | cmd | (uint) |
| 0x9300 | VPC_ROTATION_CNTL | 32 | A6XX-A7XX | cmd |  |
| 0x9300 | VPC_VS_CNTL | 32 | A8XX- | draw | STRIDE_IN_VPC[7:0] uint<br>POSITIONLOC[15:8] uint<br>PSIZELOC[23:16] uint<br>EXTRAPOS[27:24] uint |
| 0x9301 | VPC_GS_CNTL | 32 | A8XX- | draw | STRIDE_IN_VPC[7:0] uint<br>POSITIONLOC[15:8] uint<br>PSIZELOC[23:16] uint<br>EXTRAPOS[27:24] uint |
| 0x9301 | VPC_VS_CNTL | 32 | A6XX-A7XX | draw | STRIDE_IN_VPC[7:0] uint<br>POSITIONLOC[15:8] uint<br>PSIZELOC[23:16] uint<br>EXTRAPOS[27:24] uint |
| 0x9302 | VPC_DS_CNTL | 32 | A8XX- | draw | STRIDE_IN_VPC[7:0] uint<br>POSITIONLOC[15:8] uint<br>PSIZELOC[23:16] uint<br>EXTRAPOS[27:24] uint |
| 0x9302 | VPC_GS_CNTL | 32 | A6XX-A7XX | draw | STRIDE_IN_VPC[7:0] uint<br>POSITIONLOC[15:8] uint<br>PSIZELOC[23:16] uint<br>EXTRAPOS[27:24] uint |
| 0x9303 | VPC_DS_CNTL | 32 | A6XX-A7XX | draw | STRIDE_IN_VPC[7:0] uint<br>POSITIONLOC[15:8] uint<br>PSIZELOC[23:16] uint<br>EXTRAPOS[27:24] uint |
| 0x9303 | VPC_PS_CNTL | 32 | A8XX- | draw | NUMNONPOSVAR[7:0] uint<br>PRIMIDLOC[15:8] uint<br>VARYING[16] boolean<br>VIEWIDLOC[31:24] uint |
| 0x9304 | VPC_PS_CNTL | 32 | A6XX-A7XX | draw | NUMNONPOSVAR[7:0] uint<br>PRIMIDLOC[15:8] uint<br>VARYING[16] boolean<br>VIEWIDLOC[31:24] uint |
| 0x9304 | VPC_SO_CNTL | 32 | A8XX- | draw | BUF0_STREAM[2:0] uint<br>BUF1_STREAM[5:3] uint<br>BUF2_STREAM[8:6] uint<br>BUF3_STREAM[11:9] uint<br>STREAM_ENABLE[18:15] hex |
| 0x9305 | VPC_SO_CNTL | 32 | A6XX-A7XX | draw | BUF0_STREAM[2:0] uint<br>BUF1_STREAM[5:3] uint<br>BUF2_STREAM[8:6] uint<br>BUF3_STREAM[11:9] uint<br>STREAM_ENABLE[18:15] hex |
| 0x9305 | VPC_SO_OVERRIDE | 32 | A8XX- | draw | DISABLE[0] boolean |
| 0x9306 | VPC_PS_RAST_CNTL | 32 | A8XX- | draw | MODE[1:0] a6xx_polygon_mode (1=POLYMODE6_POINTS, 2=POLYMODE6_LINES, 3=POLYMODE6_TRIANGLES) |
| 0x9306 | VPC_SO_OVERRIDE | 32 | A6XX-A7XX | draw | DISABLE[0] boolean |
| 0x9307 | VPC_PS_RAST_CNTL | 32 | A6XX-A7XX | draw | MODE[1:0] a6xx_polygon_mode (1=POLYMODE6_POINTS, 2=POLYMODE6_LINES, 3=POLYMODE6_TRIANGLES) |
| 0x9307 | VPC_VS_CLIP_CULL_CNTL | 32 | A8XX | draw | CLIP_MASK[7:0] uint<br>CLIP_DIST_03_LOC[15:8] uint<br>CLIP_DIST_47_LOC[23:16] uint |
| 0x9308 | VPC_ATTR_BUF_GMEM_SIZE | 32 | A7XX | cmd | (uint) |
| 0x9308 | VPC_GS_CLIP_CULL_CNTL | 32 | A8XX | draw | CLIP_MASK[7:0] uint<br>CLIP_DIST_03_LOC[15:8] uint<br>CLIP_DIST_47_LOC[23:16] uint |
| 0x9309 | VPC_ATTR_BUF_GMEM_BASE | 32 | A7XX | cmd | (hex) |
| 0x9309 | VPC_DS_CLIP_CULL_CNTL | 32 | A8XX | draw | CLIP_MASK[7:0] uint<br>CLIP_DIST_03_LOC[15:8] uint<br>CLIP_DIST_47_LOC[23:16] uint |
| 0x930a | VPC_MESH_CNTL | 32 | A7XX | draw | MESHSHADEREN[0] boolean<br>VIEW[1] boolean<br>LAYER[2] boolean<br>SHADINGRATE[3] boolean |
| 0x930a | VPC_VS_SIV_CNTL | 32 | A8XX- | draw | LAYERLOC[7:0] uint<br>VIEWLOC[15:8] uint<br>SHADINGRATELOC[23:16] uint (A7XX-) |
| 0x930b | VPC_GS_SIV_CNTL | 32 | A8XX- | draw | LAYERLOC[7:0] uint<br>VIEWLOC[15:8] uint<br>SHADINGRATELOC[23:16] uint (A7XX-) |
| 0x930c | VPC_DS_SIV_CNTL | 32 | A8XX- | draw | LAYERLOC[7:0] uint<br>VIEWLOC[15:8] uint<br>SHADINGRATELOC[23:16] uint (A7XX-) |
| 0x930d | VPC_RAST_STREAM_CNTL | 32 | A8XX- | draw | STREAM[1:0] uint<br>DISCARD[2] boolean |
| 0x930e | VPC_RAST_CNTL | 32 | A8XX- | draw | MODE[1:0] a6xx_polygon_mode (1=POLYMODE6_POINTS, 2=POLYMODE6_LINES, 3=POLYMODE6_TRIANGLES) |
| 0x930f | VPC_PC_CNTL | 32 | A8XX- | draw | PRIMITIVE_RESTART[0] boolean<br>PROVOKING_VTX_LAST[1] boolean<br>D3D_VERTEX_ORDERING[2] boolean<br>UNK3[3] boolean |
| 0x9310 | VPC_REPLACE_MODE_CNTL | 32 | A8XX- | cmd | INVERT[0] boolean |
| 0x9311 | VPC_PA_CNTL | 32 | A8XX- | cmd | NUMTOTALPAVAR[7:0] uint<br>STARTVARYID4PA[15:8] uint<br>VPCPAFETCHEN[16] boolean |
| 0x9311 | VPC_VS_CLIP_CULL_CNTL_V2 | 32 | A6XX-A7XX | draw | CLIP_MASK[7:0] uint<br>CLIP_DIST_03_LOC[15:8] uint<br>CLIP_DIST_47_LOC[23:16] uint |
| 0x9312 | VPC_GS_CLIP_CULL_CNTL_V2 | 32 | A6XX-A7XX | draw | CLIP_MASK[7:0] uint<br>CLIP_DIST_03_LOC[15:8] uint<br>CLIP_DIST_47_LOC[23:16] uint |
| 0x9312 | VPC_ROTATION_CNTL | 32 | A8XX- | cmd |  |
| 0x9313 | VPC_DS_CLIP_CULL_CNTL_V2 | 32 | A6XX-A7XX | draw | CLIP_MASK[7:0] uint<br>CLIP_DIST_03_LOC[15:8] uint<br>CLIP_DIST_47_LOC[23:16] uint |
| 0x9313 | VPC_MESH_CNTL | 32 | A8XX- | draw | MESHSHADEREN[0] boolean<br>VIEW[1] boolean<br>LAYER[2] boolean<br>SHADINGRATE[3] boolean |
| 0x9314 | VPC_ATTR_BUF_GMEM_SIZE | 32 | A8XX- | cmd | (uint) |
| 0x9314 | VPC_VS_SIV_CNTL_V2 | 32 | A6XX-A7XX | draw | LAYERLOC[7:0] uint<br>VIEWLOC[15:8] uint<br>SHADINGRATELOC[23:16] uint (A7XX-) |
| 0x9315 | VPC_ATTR_BUF_GMEM_BASE | 32 | A8XX- | cmd | (hex) |
| 0x9315 | VPC_GS_SIV_CNTL_V2 | 32 | A6XX-A7XX | draw | LAYERLOC[7:0] uint<br>VIEWLOC[15:8] uint<br>SHADINGRATELOC[23:16] uint (A7XX-) |
| 0x9316 | VPC_DS_SIV_CNTL_V2 | 32 | A6XX-A7XX | draw | LAYERLOC[7:0] uint<br>VIEWLOC[15:8] uint<br>SHADINGRATELOC[23:16] uint (A7XX-) |
| 0x9316 | VPC_POS_BUF_GMEM_SIZE | 32 | A8XX- | cmd | (uint) |
| 0x9317 | VPC_POS_BUF_GMEM_BASE | 32 | A8XX- | cmd | (hex) |
| 0x9317 | VPC_RAST_STREAM_CNTL_V2 | 32 | A7XX | draw | STREAM[1:0] uint<br>DISCARD[2] boolean |
| 0x9318 | VPC_BV_POS_BUF_GMEM_SIZE | 32 | A8XX- | cmd | (uint) |
| 0x9319 | VPC_BV_POS_BUF_GMEM_BASE | 32 | A8XX- | cmd | (hex) |
| 0x931a | VPC_STEREO_RENDERING_CNTL | 32 | A8XX- | draw | ENABLE[0] boolean<br>DISABLEMULTIPOS[1] boolean<br>VIEWS[6:2] uint |
| 0x9600 | VPC_DBG_ECO_CNTL | 32 | A6XX-A7XX | cmd |  |
| 0x9600 | VPC_STATUS | 32 | A8XX- |  |  |
| 0x9601 | VPC_ADDR_MODE_CNTL | 32 | A6XX | cmd | (a5xx_address_mode) |
| 0x9602 | VPC_CONTEXT_SWITCH_SO_SAVE_ADDR | 64 | A8XX- |  | (waddress) |
| 0x9602 | VPC_LB_MODE_CNTL | 32 | A6XX-A7XX | init |  |
| 0x9603 | VPC_STATUS | 32 | A6XX-A7XX |  |  |
| 0x9604 | VPC_DBG_ECO_CNTL_2 | 32 | A8XX- |  |  |
| 0x960a | VPC_FLATSHADE_MODE_CNTL | 32 | A7XX |  |  |
| 0x9634 | VPC_CONTEXT_SWITCH_SO_SAVE_ADDR | 64 | A6XX-A7XX |  | (waddress) |
| 0x9680 | VPC_DBG_ECO_CNTL | 32 | A8XX- |  |  |
| 0x9740 | VPC_LB_MODE_CNTL | 32 | A8XX- |  |  |
| 0x9741 | VPC_FLATSHADE_MODE_CNTL | 32 | A8XX- |  |  |
| 0x9742 | VPC_DBG_ECO_CNTL_1 | 32 | A8XX- |  |  |
| 0x9745 | VPC_DBG_ECO_CNTL_3 | 32 | A8XX- |  |  |
| 0x9b0c | PC_VS_INPUT_CNTL | 32 | A8XX- | draw | INSTR_CNT[5:0] uint<br>SIDEBAND_CNT[8:6] uint |
| 0xa000 | VFD_CNTL_0 | 32 |  | draw | FETCH_CNT[5:0] uint<br>DECODE_CNT[13:8] uint |
| 0xa0d0 | VFD_DEST_CNTL_INSTR[32] (stride 1) | 32 |  | draw | WRITEMASK[3:0] hex<br>REGID[11:4] a3xx_regid |
| 0xa800 | SP_VS_CNTL_0 | 32 |  | draw | THREADMODE[0] a3xx_threadmode (0=MULTI, 1=SINGLE)<br>HALFREGFOOTPRINT[6:1] uint<br>FULLREGFOOTPRINT[12:7] uint<br>BRANCHSTACK[19:13] uint<br>FULLREGFOOTPRINT_LSB[27] uint (A8XX-)<br>HALFREGFOOTPRINT_LSB[30] uint (A8XX-)<br>MERGEDREGS[20] boolean<br>EARLYPREAMBLE[21] boolean |
| 0xa801 | SP_VS_BOOLEAN_CF_MASK | 32 |  |  | (hex) |
| 0xa802 | SP_VS_OUTPUT_CNTL | 32 |  | draw | OUT[5:0] uint |
| 0xa803 | SP_VS_OUTPUT_REG[16] (stride 1) | 32 |  | draw | A_REGID[7:0] a3xx_regid<br>A_COMPMASK[11:8] hex<br>B_REGID[23:16] a3xx_regid<br>B_COMPMASK[27:24] hex |
| 0xa813 | SP_VS_VPC_DEST_REG[8] (stride 1) | 32 |  | draw | OUTLOC0[7:0] uint<br>OUTLOC1[15:8] uint<br>OUTLOC2[23:16] uint<br>OUTLOC3[31:24] uint |
| 0xa81b | SP_VS_PROGRAM_COUNTER_OFFSET | 32 |  | draw | (uint) |
| 0xa81c | SP_VS_BASE | 64 |  | draw | (address) |
| 0xa81e | SP_VS_PVT_MEM_PARAM | 32 |  | draw | MEMSIZEPERITEM[7:0] (value >> 9)<br>HWSTACKSIZEPERTHREAD[31:24] |
| 0xa81f | SP_VS_PVT_MEM_BASE | 64 |  | draw | (waddress) |
| 0xa821 | SP_VS_PVT_MEM_SIZE | 32 |  | draw | TOTALPVTMEMSIZE[17:0] (value >> 12)<br>PERWAVEMEMLAYOUT[31] boolean |
| 0xa822 | SP_VS_TSIZE | 32 |  | draw | (uint) |
| 0xa823 | SP_VS_CONFIG | 32 |  | draw | BINDLESS_TEX[0] boolean<br>BINDLESS_SAMP[1] boolean<br>BINDLESS_UAV[2] boolean<br>BINDLESS_UBO[3] boolean<br>ENABLED[8] boolean<br>NTEX[16:9] uint<br>NSAMP[21:17] uint<br>NUAV[28:22] uint |
| 0xa824 | SP_VS_INSTR_SIZE | 32 |  | draw | (uint) |
| 0xa825 | SP_VS_PVT_MEM_STACK_OFFSET | 32 |  | draw | OFFSET[18:0] (value >> 11) |
| 0xa826 | SP_VS_HYSTERESIS | 32 | A6XX-A7XX |  |  |
| 0xa826 | SP_VS_HYSTERESIS | 32 | A8XX- |  |  |
| 0xa827 | SP_VS_CONST_CONFIG | 32 | A7XX- | draw | CONSTLEN[7:0] uint (value >> 2)<br>ENABLED[8] boolean<br>READ_IMM_SHARED_CONSTS[9] boolean (A7XX-) |
| 0xa82d | SP_VS_VGS_CNTL | 32 | A7XX- | cmd |  |
| 0xa82f | SP_HS_VGS_CNTL | 32 | A7XX- | cmd |  |
| 0xa830 | SP_HS_CNTL_0 | 32 |  | draw | THREADMODE[0] a3xx_threadmode (0=MULTI, 1=SINGLE)<br>HALFREGFOOTPRINT[6:1] uint<br>FULLREGFOOTPRINT[12:7] uint<br>BRANCHSTACK[19:13] uint<br>FULLREGFOOTPRINT_LSB[27] uint (A8XX-)<br>HALFREGFOOTPRINT_LSB[30] uint (A8XX-)<br>EARLYPREAMBLE[20] boolean |
| 0xa831 | SP_HS_CNTL_1 | 32 |  | draw | (uint) |
| 0xa832 | SP_HS_BOOLEAN_CF_MASK | 32 |  | draw | (hex) |
| 0xa833 | SP_HS_PROGRAM_COUNTER_OFFSET | 32 |  | draw | (uint) |
| 0xa834 | SP_HS_BASE | 64 |  | draw | (address) |
| 0xa836 | SP_HS_PVT_MEM_PARAM | 32 |  | draw | MEMSIZEPERITEM[7:0] (value >> 9)<br>HWSTACKSIZEPERTHREAD[31:24] |
| 0xa837 | SP_HS_PVT_MEM_BASE | 64 |  | draw | (waddress) |
| 0xa839 | SP_HS_PVT_MEM_SIZE | 32 |  | draw | TOTALPVTMEMSIZE[17:0] (value >> 12)<br>PERWAVEMEMLAYOUT[31] boolean |
| 0xa83a | SP_HS_TSIZE | 32 |  | draw | (uint) |
| 0xa83b | SP_HS_CONFIG | 32 |  | draw | BINDLESS_TEX[0] boolean<br>BINDLESS_SAMP[1] boolean<br>BINDLESS_UAV[2] boolean<br>BINDLESS_UBO[3] boolean<br>ENABLED[8] boolean<br>NTEX[16:9] uint<br>NSAMP[21:17] uint<br>NUAV[28:22] uint |
| 0xa83c | SP_HS_INSTR_SIZE | 32 |  | draw | (uint) |
| 0xa83d | SP_HS_PVT_MEM_STACK_OFFSET | 32 |  | draw | OFFSET[18:0] (value >> 11) |
| 0xa83e | SP_HS_HYSTERESIS | 32 | A6XX-A7XX |  |  |
| 0xa83e | SP_HS_HYSTERESIS | 32 | A8XX- |  |  |
| 0xa83f | SP_HS_CONST_CONFIG | 32 | A7XX- | draw | CONSTLEN[7:0] uint (value >> 2)<br>ENABLED[8] boolean<br>READ_IMM_SHARED_CONSTS[9] boolean (A7XX-) |
| 0xa840 | SP_DS_CNTL_0 | 32 |  | draw | THREADMODE[0] a3xx_threadmode (0=MULTI, 1=SINGLE)<br>HALFREGFOOTPRINT[6:1] uint<br>FULLREGFOOTPRINT[12:7] uint<br>BRANCHSTACK[19:13] uint<br>FULLREGFOOTPRINT_LSB[27] uint (A8XX-)<br>HALFREGFOOTPRINT_LSB[30] uint (A8XX-)<br>EARLYPREAMBLE[20] boolean |
| 0xa841 | SP_DS_BOOLEAN_CF_MASK | 32 |  |  | (hex) |
| 0xa842 | SP_DS_OUTPUT_CNTL | 32 |  | draw | OUT[5:0] uint |
| 0xa843 | SP_DS_OUTPUT_REG[16] (stride 1) | 32 |  | draw | A_REGID[7:0] a3xx_regid<br>A_COMPMASK[11:8] hex<br>B_REGID[23:16] a3xx_regid<br>B_COMPMASK[27:24] hex |
| 0xa853 | SP_DS_VPC_DEST_REG[8] (stride 1) | 32 |  | draw | OUTLOC0[7:0] uint<br>OUTLOC1[15:8] uint<br>OUTLOC2[23:16] uint<br>OUTLOC3[31:24] uint |
| 0xa85b | SP_DS_PROGRAM_COUNTER_OFFSET | 32 |  | draw | (uint) |
| 0xa85c | SP_DS_BASE | 64 |  | draw | (address) |
| 0xa85e | SP_DS_PVT_MEM_PARAM | 32 |  | draw | MEMSIZEPERITEM[7:0] (value >> 9)<br>HWSTACKSIZEPERTHREAD[31:24] |
| 0xa85f | SP_DS_PVT_MEM_BASE | 64 |  | draw | (waddress) |
| 0xa861 | SP_DS_PVT_MEM_SIZE | 32 |  | draw | TOTALPVTMEMSIZE[17:0] (value >> 12)<br>PERWAVEMEMLAYOUT[31] boolean |
| 0xa862 | SP_DS_TSIZE | 32 |  | draw | (uint) |
| 0xa863 | SP_DS_CONFIG | 32 |  | draw | BINDLESS_TEX[0] boolean<br>BINDLESS_SAMP[1] boolean<br>BINDLESS_UAV[2] boolean<br>BINDLESS_UBO[3] boolean<br>ENABLED[8] boolean<br>NTEX[16:9] uint<br>NSAMP[21:17] uint<br>NUAV[28:22] uint |
| 0xa864 | SP_DS_INSTR_SIZE | 32 |  | draw | (uint) |
| 0xa865 | SP_DS_PVT_MEM_STACK_OFFSET | 32 |  | draw | OFFSET[18:0] (value >> 11) |
| 0xa866 | SP_DS_HYSTERESIS | 32 | A6XX-A7XX |  |  |
| 0xa866 | SP_DS_HYSTERESIS | 32 | A8XX- |  |  |
| 0xa867 | SP_DS_CONST_CONFIG | 32 | A7XX- | draw | CONSTLEN[7:0] uint (value >> 2)<br>ENABLED[8] boolean<br>READ_IMM_SHARED_CONSTS[9] boolean (A7XX-) |
| 0xa868 | SP_DS_VGS_CNTL | 32 | A7XX- | cmd |  |
| 0xa870 | SP_GS_CNTL_0 | 32 |  | draw | THREADMODE[0] a3xx_threadmode (0=MULTI, 1=SINGLE)<br>HALFREGFOOTPRINT[6:1] uint<br>FULLREGFOOTPRINT[12:7] uint<br>BRANCHSTACK[19:13] uint<br>FULLREGFOOTPRINT_LSB[27] uint (A8XX-)<br>HALFREGFOOTPRINT_LSB[30] uint (A8XX-)<br>EARLYPREAMBLE[20] boolean |
| 0xa871 | SP_GS_CNTL_1 | 32 |  | draw | (uint) |
| 0xa872 | SP_GS_BOOLEAN_CF_MASK | 32 |  | draw | (hex) |
| 0xa873 | SP_GS_OUTPUT_CNTL | 32 |  | draw | OUT[5:0] uint<br>FLAGS_REGID[13:6] a3xx_regid |
| 0xa874 | SP_GS_OUTPUT_REG[16] (stride 1) | 32 |  | draw | A_REGID[7:0] a3xx_regid<br>A_COMPMASK[11:8] hex<br>B_REGID[23:16] a3xx_regid<br>B_COMPMASK[27:24] hex |
| 0xa884 | SP_GS_VPC_DEST_REG[8] (stride 1) | 32 |  | draw | OUTLOC0[7:0] uint<br>OUTLOC1[15:8] uint<br>OUTLOC2[23:16] uint<br>OUTLOC3[31:24] uint |
| 0xa88c | SP_GS_PROGRAM_COUNTER_OFFSET | 32 |  | draw | (uint) |
| 0xa88d | SP_GS_BASE | 64 |  | draw | (address) |
| 0xa88f | SP_GS_PVT_MEM_PARAM | 32 |  | draw | MEMSIZEPERITEM[7:0] (value >> 9)<br>HWSTACKSIZEPERTHREAD[31:24] |
| 0xa890 | SP_GS_PVT_MEM_BASE | 64 |  | draw | (waddress) |
| 0xa892 | SP_GS_PVT_MEM_SIZE | 32 |  | draw | TOTALPVTMEMSIZE[17:0] (value >> 12)<br>PERWAVEMEMLAYOUT[31] boolean |
| 0xa893 | SP_GS_TSIZE | 32 |  | draw | (uint) |
| 0xa894 | SP_GS_CONFIG | 32 |  | draw | BINDLESS_TEX[0] boolean<br>BINDLESS_SAMP[1] boolean<br>BINDLESS_UAV[2] boolean<br>BINDLESS_UBO[3] boolean<br>ENABLED[8] boolean<br>NTEX[16:9] uint<br>NSAMP[21:17] uint<br>NUAV[28:22] uint |
| 0xa895 | SP_GS_INSTR_SIZE | 32 |  | draw | (uint) |
| 0xa896 | SP_GS_PVT_MEM_STACK_OFFSET | 32 |  | draw | OFFSET[18:0] (value >> 11) |
| 0xa897 | SP_GS_HYSTERESIS | 32 | A6XX-A7XX |  |  |
| 0xa897 | SP_GS_HYSTERESIS | 32 | A8XX- |  |  |
| 0xa898 | SP_GS_CONST_CONFIG | 32 | A7XX- | draw | CONSTLEN[7:0] uint (value >> 2)<br>ENABLED[8] boolean<br>READ_IMM_SHARED_CONSTS[9] boolean (A7XX-) |
| 0xa899 | SP_GS_VGS_CNTL | 32 | A7XX- | cmd |  |
| 0xa8a0 | SP_VS_SAMPLER_BASE | 64 |  | cmd | (address) |
| 0xa8a2 | SP_HS_SAMPLER_BASE | 64 |  | cmd | (address) |
| 0xa8a4 | SP_DS_SAMPLER_BASE | 64 |  | cmd | (address) |
| 0xa8a6 | SP_GS_SAMPLER_BASE | 64 |  | cmd | (address) |
| 0xa8a8 | SP_VS_TEXMEMOBJ_BASE | 64 |  | cmd | (address) |
| 0xa8aa | SP_HS_TEXMEMOBJ_BASE | 64 |  | cmd | (address) |
| 0xa8ac | SP_DS_TEXMEMOBJ_BASE | 64 |  | cmd | (address) |
| 0xa8ae | SP_GS_TEXMEMOBJ_BASE | 64 |  | cmd | (address) |
| 0xa980 | SP_PS_CNTL_0 | 32 |  | draw | THREADMODE[0] a3xx_threadmode (0=MULTI, 1=SINGLE)<br>HALFREGFOOTPRINT[6:1] uint<br>FULLREGFOOTPRINT[12:7] uint<br>BRANCHSTACK[19:13] uint<br>FULLREGFOOTPRINT_LSB[27] uint (A8XX-)<br>HALFREGFOOTPRINT_LSB[30] uint (A8XX-)<br>THREADSIZE[20] a6xx_threadsize (0=THREAD64, 1=THREAD128)<br>UNK21[21] boolean<br>VARYING[22] boolean<br>LODPIXMASK[23] boolean<br>INOUTREGOVERLAP[24] boolean<br>UNK25[25] boolean<br>PIXLODENABLE[26] boolean<br>EARLYPREAMBLE[28] boolean<br>MERGEDREGS[31] boolean |
| 0xa981 | SP_PS_BOOLEAN_CF_MASK | 32 |  |  | (hex) |
| 0xa982 | SP_PS_PROGRAM_COUNTER_OFFSET | 32 |  | draw | (uint) |
| 0xa983 | SP_PS_BASE | 64 |  | draw | (address) |
| 0xa985 | SP_PS_PVT_MEM_PARAM | 32 |  | draw | MEMSIZEPERITEM[7:0] (value >> 9)<br>HWSTACKSIZEPERTHREAD[31:24] |
| 0xa986 | SP_PS_PVT_MEM_BASE | 64 |  | draw | (waddress) |
| 0xa988 | SP_PS_PVT_MEM_SIZE | 32 |  | draw | TOTALPVTMEMSIZE[17:0] (value >> 12)<br>PERWAVEMEMLAYOUT[31] boolean |
| 0xa989 | SP_BLEND_CNTL | 32 | A6XX-A7XX | draw | ENABLE_BLEND[7:0]<br>INDEPENDENT_BLEND_EN[8] boolean<br>DUAL_COLOR_IN_ENABLE[9] boolean<br>ALPHA_TO_COVERAGE[10] boolean |
| 0xa989 | SP_BLEND_CNTL | 32 | A8XX- | draw | ENABLE_BLEND[7:0]<br>INDEPENDENT_BLEND_EN[8] boolean<br>DUAL_COLOR_IN_ENABLE[9] boolean<br>ALPHA_TO_COVERAGE[10] boolean<br>ALPHA_TO_ONE[11] boolean (A8XX-) |
| 0xa98a | SP_SRGB_CNTL | 32 |  | draw | SRGB_MRT0[0] boolean<br>SRGB_MRT1[1] boolean<br>SRGB_MRT2[2] boolean<br>SRGB_MRT3[3] boolean<br>SRGB_MRT4[4] boolean<br>SRGB_MRT5[5] boolean<br>SRGB_MRT6[6] boolean<br>SRGB_MRT7[7] boolean |
| 0xa98b | SP_PS_OUTPUT_MASK | 32 |  | draw | RT0[3:0]<br>RT1[7:4]<br>RT2[11:8]<br>RT3[15:12]<br>RT4[19:16]<br>RT5[23:20]<br>RT6[27:24]<br>RT7[31:28] |
| 0xa98c | SP_PS_OUTPUT_CNTL | 32 |  | draw | DUAL_COLOR_IN_ENABLE[0] boolean<br>DEPTH_REGID[15:8] a3xx_regid<br>SAMPMASK_REGID[23:16] a3xx_regid<br>STENCILREF_REGID[31:24] a3xx_regid |
| 0xa98d | SP_PS_MRT_CNTL | 32 |  | draw | MRT[3:0] uint |
| 0xa98e | SP_PS_OUTPUT_REG[8] (stride 1) | 32 |  | draw | REGID[7:0] a3xx_regid<br>HALF_PRECISION[8] boolean |
| 0xa996 | SP_PS_MRT_REG[8] (stride 1) | 32 |  | draw | COLOR_FORMAT[7:0] a6xx_format<br>COLOR_SINT[8] boolean<br>COLOR_UINT[9] boolean<br>UNK10[10] boolean |
| 0xa99e | SP_PS_INITIAL_TEX_LOAD_CNTL | 32 |  | draw | COUNT[2:0] uint<br>IJ_WRITE_DISABLE[3] boolean<br>ENDOFQUAD[4] boolean<br>WRITE_COLOR_TO_OUTPUT[5] boolean<br>CONSTSLOTID[14:6] uint<br>CONSTSLOTID4COORD[24:16] uint (A7XX-) |
| 0xa99f | SP_PS_INITIAL_TEX_LOAD_CMD[4] (stride 1) | 32 | A6XX | draw | SRC[6:0] uint<br>SAMP_ID[10:7] uint<br>TEX_ID[15:11] uint<br>DST[21:16] a3xx_regid<br>WRMASK[25:22] hex<br>HALF[26] boolean<br>UNK27[27] boolean<br>BINDLESS[28] boolean<br>CMD[31:29] a6xx_tex_prefetch_cmd (0x0=TEX_PREFETCH_UNK0, 0x1=TEX_PREFETCH_SAM, 0x2=TEX_PREFETCH_GATHER4R, 0x3=TEX_PREFETCH_GATHER4G, 0x4=TEX_PREFETCH_GATHER4B, 0x5=TEX_PREFETCH_GATHER4A, 0x6=TEX_PREFETCH_UNK6, 0x7=TEX_PREFETCH_UNK7) |
| 0xa99f | SP_PS_INITIAL_TEX_LOAD_CMD[4] (stride 1) | 32 | A7XX- | draw | SRC[6:0] uint<br>SAMP_ID[9:7] uint<br>TEX_ID[12:10] uint<br>DST[18:13] a3xx_regid<br>WRMASK[22:19] hex<br>HALF[23] boolean<br>BINDLESS[25] boolean<br>CMD[29:26] a6xx_tex_prefetch_cmd (0x0=TEX_PREFETCH_UNK0, 0x1=TEX_PREFETCH_SAM, 0x2=TEX_PREFETCH_GATHER4R, 0x3=TEX_PREFETCH_GATHER4G, 0x4=TEX_PREFETCH_GATHER4B, 0x5=TEX_PREFETCH_GATHER4A, 0x6=TEX_PREFETCH_UNK6, 0x7=TEX_PREFETCH_UNK7) |
| 0xa9a3 | SP_PS_INITIAL_TEX_INDEX_CMD[4] (stride 1) | 32 |  | draw | SAMP_ID[15:0] uint<br>TEX_ID[31:16] uint |
| 0xa9a7 | SP_PS_TSIZE | 32 |  | draw | (uint) |
| 0xa9a8 | SP_UNKNOWN_A9A8 | 32 |  | cmd |  |
| 0xa9a9 | SP_PS_PVT_MEM_STACK_OFFSET | 32 |  | draw | OFFSET[18:0] (value >> 11) |
| 0xa9aa | SP_RENDER_CNTL | 32 | A7XX- | draw | FS_DISABLE[0] boolean |
| 0xa9ab | SP_PS_HYSTERESIS | 32 | A6XX-A7XX |  |  |
| 0xa9ab | SP_PS_HYSTERESIS | 32 | A8XX- |  |  |
| 0xa9ac | SP_DITHER_CNTL | 32 | A7XX- | cmd | DITHER_MODE_MRT0[1:0] adreno_rb_dither_mode (0=DITHER_DISABLE, 1=DITHER_ALWAYS, 2=DITHER_IF_ALPHA_OFF)<br>DITHER_MODE_MRT1[3:2] adreno_rb_dither_mode (0=DITHER_DISABLE, 1=DITHER_ALWAYS, 2=DITHER_IF_ALPHA_OFF)<br>DITHER_MODE_MRT2[5:4] adreno_rb_dither_mode (0=DITHER_DISABLE, 1=DITHER_ALWAYS, 2=DITHER_IF_ALPHA_OFF)<br>DITHER_MODE_MRT3[7:6] adreno_rb_dither_mode (0=DITHER_DISABLE, 1=DITHER_ALWAYS, 2=DITHER_IF_ALPHA_OFF)<br>DITHER_MODE_MRT4[9:8] adreno_rb_dither_mode (0=DITHER_DISABLE, 1=DITHER_ALWAYS, 2=DITHER_IF_ALPHA_OFF)<br>DITHER_MODE_MRT5[11:10] adreno_rb_dither_mode (0=DITHER_DISABLE, 1=DITHER_ALWAYS, 2=DITHER_IF_ALPHA_OFF)<br>DITHER_MODE_MRT6[13:12] adreno_rb_dither_mode (0=DITHER_DISABLE, 1=DITHER_ALWAYS, 2=DITHER_IF_ALPHA_OFF)<br>DITHER_MODE_MRT7[15:14] adreno_rb_dither_mode (0=DITHER_DISABLE, 1=DITHER_ALWAYS, 2=DITHER_IF_ALPHA_OFF) |
| 0xa9ad | SP_VRS_CONFIG | 32 | A7XX- | draw | PIPELINE_FSR_ENABLE[0] boolean<br>ATTACHMENT_FSR_ENABLE[1] boolean<br>PRIMITIVE_FSR_ENABLE[3] boolean |
| 0xa9ae | SP_PS_CNTL_1 | 32 | A7XX | draw | SYSVAL_REGS_COUNT[7:0] uint<br>DEFER_WAVE_ALLOC_DIS[8] boolean<br>EVICT_BUF_MODE[10:9]<br>NUM_TOTAL_VAR[20:13] |
| 0xa9ae | SP_PS_CNTL_1 | 32 | A8XX- | draw | SYSVAL_REGS_COUNT[7:0] uint<br>DEFER_WAVE_ALLOC_DIS[8] boolean<br>EVICT_BUF_MODE[10:9]<br>NUM_TOTAL_VAR[20:13]<br>WAVE_PAIR_MODE[12:11] a8xx_wave_pair_mode (0=A8XX_WAVE_PAIR_ENABLE, 1=A8XX_WAVE_PAIR_DISABLE) |
| 0xa9b0 | SP_CS_CNTL_0 | 32 |  | compute | THREADMODE[0] a3xx_threadmode (0=MULTI, 1=SINGLE)<br>HALFREGFOOTPRINT[6:1] uint<br>FULLREGFOOTPRINT[12:7] uint<br>BRANCHSTACK[19:13] uint<br>FULLREGFOOTPRINT_LSB[27] uint (A8XX-)<br>HALFREGFOOTPRINT_LSB[30] uint (A8XX-)<br>THREADSIZE[20] a6xx_threadsize (0=THREAD64, 1=THREAD128)<br>UNK21[21] boolean<br>COMPUTERRMODEEN[22] boolean<br>EARLYPREAMBLE[23] boolean<br>MERGEDREGS[31] boolean |
| 0xa9b1 | SP_CS_CNTL_1 | 32 |  | compute | SHARED_SIZE[4:0] uint<br>CONSTANTRAMMODE[6:5] a6xx_const_ram_mode (0x0=CONSTLEN_128, 0x1=CONSTLEN_192, 0x2=CONSTLEN_256, 0x3=CONSTLEN_512)<br>ALT_LM_ENCODE[26] boolean |
| 0xa9b2 | SP_CS_BOOLEAN_CF_MASK | 32 |  | compute | (hex) |
| 0xa9b3 | SP_CS_PROGRAM_COUNTER_OFFSET | 32 |  | compute | (uint) |
| 0xa9b4 | SP_CS_BASE | 64 |  | compute | (address) |
| 0xa9b6 | SP_CS_PVT_MEM_PARAM | 32 |  | compute | MEMSIZEPERITEM[7:0] (value >> 9)<br>HWSTACKSIZEPERTHREAD[31:24] |
| 0xa9b7 | SP_CS_PVT_MEM_BASE | 64 |  | compute | (waddress) |
| 0xa9b9 | SP_CS_PVT_MEM_SIZE | 32 |  | compute | TOTALPVTMEMSIZE[17:0] (value >> 12)<br>PERWAVEMEMLAYOUT[31] boolean |
| 0xa9ba | SP_CS_TSIZE | 32 |  | compute | (uint) |
| 0xa9bb | SP_CS_CONFIG | 32 |  | compute | BINDLESS_TEX[0] boolean<br>BINDLESS_SAMP[1] boolean<br>BINDLESS_UAV[2] boolean<br>BINDLESS_UBO[3] boolean<br>ENABLED[8] boolean<br>NTEX[16:9] uint<br>NSAMP[21:17] uint<br>NUAV[28:22] uint |
| 0xa9bc | SP_CS_INSTR_SIZE | 32 |  | compute | (uint) |
| 0xa9bd | SP_CS_PVT_MEM_STACK_OFFSET | 32 |  | compute | OFFSET[18:0] (value >> 11) |
| 0xa9be | SP_CS_HYSTERESIS | 32 | A6XX-A7XX | compute |  |
| 0xa9be | SP_CS_HYSTERESIS | 32 | A8XX- | compute |  |
| 0xa9bf | SP_A2D_OUTPUT_INFO | 32 | A7XX- | blit | HALF_PRECISION[0] boolean<br>IFMT_TYPE[2:1] adreno_2d_output_ifmt_type (0=OUTPUT_IFMT_2D_FLOAT, 1=OUTPUT_IFMT_2D_SINT, 2=OUTPUT_IFMT_2D_UINT)<br>COLOR_FORMAT[10:3] a6xx_format<br>SRGB[11] boolean<br>MASK[15:12] |
| 0xa9c0 | SP_CS_BINDLESS_INVALIDATE | 32 |  | compute |  |
| 0xa9c2 | SP_CS_WIE_CNTL_0 | 32 |  | compute | WGIDCONSTID[7:0] a3xx_regid<br>WGSIZECONSTID[15:8] a3xx_regid<br>WGOFFSETCONSTID[23:16] a3xx_regid<br>LOCALIDREGID[31:24] a3xx_regid |
| 0xa9c3 | SP_CS_WIE_CNTL_1 | 32 | A6XX | compute | LINEARLOCALIDREGID[7:0] a3xx_regid<br>SINGLE_SP_CORE[8] boolean<br>THREADSIZE[9] a6xx_threadsize (0=THREAD64, 1=THREAD128)<br>THREADSIZE_SCALAR[10] boolean |
| 0xa9c3 | SP_CS_WIE_CNTL_1 | 32 | A7XX- | compute | LINEARLOCALIDREGID[7:0] a3xx_regid<br>THREADSIZE[8] a6xx_threadsize (0=THREAD64, 1=THREAD128)<br>THREADSIZE_SCALAR[9] boolean<br>WORKITEMRASTORDER[15] a7xx_workitem_rast_order (0x0=WORKITEMRASTORDER_LINEAR, 0x1=WORKITEMRASTORDER_TILED) |
| 0xa9c5 | SP_CS_VGS_CNTL | 32 | A7XX- | cmd |  |
| 0xa9c6 | SP_PS_WAVE_CNTL | 32 | A7XX | draw | THREADSIZE[0] a6xx_threadsize (0=THREAD64, 1=THREAD128)<br>VARYINGS[1] boolean<br>UNK2[11:2] |
| 0xa9c6 | SP_PS_WAVE_CNTL | 32 | A8XX- | draw | VARYINGS[1] boolean |
| 0xa9c7 | SP_LB_PARAM_LIMIT | 32 | A7XX- | draw | PRIMALLOCTHRESHOLD[2:0] uint |
| 0xa9c8 | SP_REG_PROG_ID_0 | 32 | A7XX- | draw | FACEREGID[7:0] a3xx_regid<br>SAMPLEID[15:8] a3xx_regid<br>SAMPLEMASK[23:16] a3xx_regid<br>CENTERRHW[31:24] a3xx_regid |
| 0xa9c9 | SP_REG_PROG_ID_1 | 32 | A7XX- | draw | IJ_PERSP_PIXEL[7:0] a3xx_regid<br>IJ_LINEAR_PIXEL[15:8] a3xx_regid<br>IJ_PERSP_CENTROID[23:16] a3xx_regid<br>IJ_LINEAR_CENTROID[31:24] a3xx_regid |
| 0xa9ca | SP_REG_PROG_ID_2 | 32 | A7XX- | draw | IJ_PERSP_SAMPLE[7:0] a3xx_regid<br>IJ_LINEAR_SAMPLE[15:8] a3xx_regid<br>XYCOORDREGID[23:16] a3xx_regid<br>ZWCOORDREGID[31:24] a3xx_regid |
| 0xa9cb | SP_REG_PROG_ID_3 | 32 | A7XX- | draw | LINELENGTHREGID[7:0] a3xx_regid<br>FOVEATIONQUALITYREGID[15:8] a3xx_regid |
| 0xa9cd | SP_CS_CONST_CONFIG | 32 | A7XX- | compute | CONSTLEN[7:0] uint (value >> 2)<br>ENABLED[8] boolean<br>READ_IMM_SHARED_CONSTS[9] boolean (A7XX-) |
| 0xa9d4 | SP_CS_NDRANGE_0 | 32 | A7XX- | compute | KERNELDIM[1:0] uint<br>LOCALSIZEX[11:2] uint<br>LOCALSIZEY[21:12] uint<br>LOCALSIZEZ[31:22] uint |
| 0xa9d5 | SP_CS_NDRANGE_1 | 32 | A7XX- | compute | GLOBALSIZE_X[31:0] uint |
| 0xa9d6 | SP_CS_NDRANGE_2 | 32 | A7XX- | compute | GLOBALOFF_X[31:0] uint |
| 0xa9d7 | SP_CS_NDRANGE_3 | 32 | A7XX- | compute | GLOBALSIZE_Y[31:0] uint |
| 0xa9d8 | SP_CS_NDRANGE_4 | 32 | A7XX- | compute | GLOBALOFF_Y[31:0] uint |
| 0xa9d9 | SP_CS_NDRANGE_5 | 32 | A7XX- | compute | GLOBALSIZE_Z[31:0] uint |
| 0xa9da | SP_CS_NDRANGE_6 | 32 | A7XX- | compute | GLOBALOFF_Z[31:0] uint |
| 0xa9db | SP_CS_WGE_CNTL | 32 | A7XX- | compute | LINEARLOCALIDREGID[7:0] a3xx_regid<br>THREADSIZE[9] a6xx_threadsize (0=THREAD64, 1=THREAD128)<br>WORKGROUPRASTORDERZFIRSTEN[11] boolean<br>WGTILEWIDTH[25:20]<br>WGTILEHEIGHT[31:26] |
| 0xa9dc | SP_CS_KERNEL_GROUP_X | 32 | A7XX- | compute |  |
| 0xa9dd | SP_CS_KERNEL_GROUP_Y | 32 | A7XX- | compute |  |
| 0xa9de | SP_CS_KERNEL_GROUP_Z | 32 | A7XX- | compute |  |
| 0xa9df | SP_CS_NDRANGE_7 | 32 | A7XX- | compute | LOCALSIZEX[11:2] uint<br>LOCALSIZEY[21:12] uint<br>LOCALSIZEZ[31:22] uint |
| 0xa9e0 | SP_PS_SAMPLER_BASE | 64 |  | draw | (address) |
| 0xa9e2 | SP_CS_SAMPLER_BASE | 64 |  | compute | (address) |
| 0xa9e4 | SP_PS_TEXMEMOBJ_BASE | 64 |  | draw | (address) |
| 0xa9e6 | SP_CS_TEXMEMOBJ_BASE | 64 |  | compute | (address) |
| 0xa9e8 | SP_CS_BINDLESS_BASE_DESCRIPTOR[5] (stride 2) | 64 | A6XX | compute | DESC_SIZE[1:0] a6xx_bindless_descriptor_size (1=BINDLESS_DESCRIPTOR_16B, 3=BINDLESS_DESCRIPTOR_64B)<br>ADDR[63:2] address (value >> 2) |
| 0xa9e8 | SP_CS_BINDLESS_BASE_DESCRIPTOR[8] (stride 2) | 64 | A7XX- | compute | DESC_SIZE[1:0] a6xx_bindless_descriptor_size (1=BINDLESS_DESCRIPTOR_16B, 3=BINDLESS_DESCRIPTOR_64B)<br>ADDR[63:2] address (value >> 2) |
| 0xa9f2 | SP_CS_UAV_BASE | 64 | A6XX | compute | (address) |
| 0xa9f8 | SP_CS_UAV_BASE | 64 | A7XX- | compute | (address) |
| 0xaa00 | SP_CS_USIZE | 32 |  | compute | (uint) |
| 0xaa01 | SP_PS_VGS_CNTL | 32 | A7XX- | cmd | (uint) |
| 0xaa02 | SP_PS_OUTPUT_CONST_CNTL | 32 | A7XX- | cmd | ENABLED[0] boolean |
| 0xaa03 | SP_PS_OUTPUT_CONST_MASK | 32 | A7XX- | cmd | RT0[3:0]<br>RT1[7:4]<br>RT2[11:8]<br>RT3[15:12]<br>RT4[19:16]<br>RT5[23:20]<br>RT6[27:24]<br>RT7[31:28] |
| 0xaa04 | SP_MRT_BLEND_CNTL_REG[8] (stride 1) | 32 | A8XX- |  | COLOR_BLEND_EN[0] boolean<br>ALPHA_BLEND_EN[1] boolean<br>COMPONENT_WRITE_MASK[10:7] |
| 0xaa0c | SP_ALPHA_TEST_CNTL | 32 | A8XX- |  | ALPHA_TEST[8] boolean |
| 0xaaf2 | SP_UNKNOWN_AAF2 | 32 |  | cmd | (uint) |
| 0xab00 | SP_MODE_CNTL | 32 |  | draw | CONSTANT_DEMOTION_ENABLE[0] boolean<br>ISAMMODE[2:1] a6xx_isam_mode (0x1=ISAMMODE_CL, 0x2=ISAMMODE_GL)<br>SHARED_CONSTS_ENABLE[3] boolean |
| 0xab01 | SP_UNKNOWN_AB01 | 32 | A7XX- | cmd |  |
| 0xab02 | SP_HLSQ_MODE_CNTL | 32 | A7XX- | cmd | SHARED_CONSTS_ENABLE[0] boolean |
| 0xab03 | SP_PS_CONST_CONFIG | 32 | A7XX- | draw | CONSTLEN[7:0] uint (value >> 2)<br>ENABLED[8] boolean<br>READ_IMM_SHARED_CONSTS[9] boolean (A7XX-) |
| 0xab04 | SP_PS_CONFIG | 32 |  | draw | BINDLESS_TEX[0] boolean<br>BINDLESS_SAMP[1] boolean<br>BINDLESS_UAV[2] boolean<br>BINDLESS_UBO[3] boolean<br>ENABLED[8] boolean<br>NTEX[16:9] uint<br>NSAMP[21:17] uint<br>NUAV[28:22] uint |
| 0xab05 | SP_PS_INSTR_SIZE | 32 |  | draw | (uint) |
| 0xab06 | SP_BIN_SIZE | 32 | A8XX- | cmd | BINW[9:0] uint (value >> 5)<br>BINH[26:16] uint (value >> 4) |
| 0xab07 | SP_WINDOW_OFFSET | 32 | A8XX- | cmd | X[13:0] uint<br>Y[29:16] uint |
| 0xab08 | SP_GFX_BINDLESS_INVALIDATE | 32 |  | draw |  |
| 0xab09 | SP_GFX_USIZE | 32 | A8XX- | cmd | (uint) |
| 0xab0a | SP_GFX_BINDLESS_BASE_DESCRIPTOR[8] (stride 2) | 64 | A7XX- | draw | DESC_SIZE[1:0] a6xx_bindless_descriptor_size (1=BINDLESS_DESCRIPTOR_16B, 3=BINDLESS_DESCRIPTOR_64B)<br>ADDR[63:2] address (value >> 2) |
| 0xab10 | SP_GFX_BINDLESS_BASE_DESCRIPTOR[5] (stride 2) | 64 | A6XX | draw | DESC_SIZE[1:0] a6xx_bindless_descriptor_size (1=BINDLESS_DESCRIPTOR_16B, 3=BINDLESS_DESCRIPTOR_64B)<br>ADDR[63:2] address (value >> 2) |
| 0xab1a | SP_GFX_UAV_BASE | 64 |  | cmd | (address) |
| 0xab1c | SP_DRAW_INITIATOR | 32 | A7XX- |  | STATE_ID[7:0] |
| 0xab1d | SP_KERNEL_INITIATOR | 32 | A7XX- |  | STATE_ID[7:0] |
| 0xab1e | SP_EVENT_INITIATOR | 32 | A7XX- |  | STATE_ID[23:16]<br>EVENT[6:0] vgt_event_type |
| 0xab1f | SP_UPDATE_CNTL | 32 | A7XX | cmd,compute | VS_STATE[0] boolean<br>HS_STATE[1] boolean<br>DS_STATE[2] boolean<br>GS_STATE[3] boolean<br>FS_STATE[4] boolean<br>CS_STATE[5] boolean<br>CS_UAV[6] boolean<br>GFX_UAV[7] boolean<br>CS_BINDLESS[16:9] hex<br>GFX_BINDLESS[24:17] hex |
| 0xab1f | SP_UPDATE_CNTL | 32 | A8XX | cmd,compute | VS_STATE[0] boolean<br>HS_STATE[1] boolean<br>DS_STATE[2] boolean<br>GS_STATE[3] boolean<br>FS_STATE[4] boolean<br>CS_STATE[5] boolean |
| 0xab20 | SP_GFX_USIZE | 32 | A6XX-A7XX | cmd | (uint) |
| 0xab21 | SP_WINDOW_OFFSET | 32 | A7XX | cmd | X[13:0] uint<br>Y[29:16] uint |
| 0xab22 | SP_UNKNOWN_AB22 | 32 | A7XX | cmd |  |
| 0xab23 | SP_UNKNOWN_AB23 | 32 | A8XX- |  |  |
| 0xacc0 | SP_A2D_OUTPUT_INFO | 32 | A6XX | blit | HALF_PRECISION[0] boolean<br>IFMT_TYPE[2:1] adreno_2d_output_ifmt_type (0=OUTPUT_IFMT_2D_FLOAT, 1=OUTPUT_IFMT_2D_SINT, 2=OUTPUT_IFMT_2D_UINT)<br>COLOR_FORMAT[10:3] a6xx_format<br>SRGB[11] boolean<br>MASK[15:12] |
| 0xae00 | SP_DBG_ECO_CNTL | 32 |  | init |  |
| 0xae01 | SP_ADDR_MODE_CNTL | 32 | A6XX |  | (a5xx_address_mode) |
| 0xae01 | SP_SHADER_PROFILING | 32 | A8XX- |  |  |
| 0xae02 | SP_NC_MODE_CNTL | 32 |  |  |  |
| 0xae03 | SP_CHICKEN_BITS | 32 |  | init | EOLM_ENABLE[1] boolean |
| 0xae04 | SP_NC_MODE_CNTL_2 | 32 |  | init | F16_NO_INF[3] boolean |
| 0xae05 | SP_SS_CHICKEN_BITS_0 | 32 | A8XX- |  |  |
| 0xae06 | SP_ISDB_CNTL | 32 | A7XX- | init |  |
| 0xae08 | SP_CHICKEN_BITS_1 | 32 | A7XX- | init |  |
| 0xae09 | SP_CHICKEN_BITS_2 | 32 | A7XX- | init | INDEPENDENT_ICACHE_MISS[30] boolean |
| 0xae0a | SP_CHICKEN_BITS_3 | 32 | A7XX- | init |  |
| 0xae0b | SP_CHICKEN_BITS_4 | 32 | A8XX- |  |  |
| 0xae0c | SP_STATUS | 32 |  |  |  |
| 0xae0e | SP_L0_PERF_TUNE | 32 | A8XX- |  |  |
| 0xae10 | SP_HLSQ_GC_GMEM_RANGE_MIN | 64 | A8XX- |  |  |
| 0xae12 | SP_HLSQ_LPAC_GMEM_RANGE_MIN | 64 | A8XX- |  |  |
| 0xae14 | SP_CHICKEN_BITS_5 | 32 | A8XX- |  |  |
| 0xae15 | SP_LPAC_CPI_STATUS | 32 | A8XX- |  |  |
| 0xae16 | SP_LPAC_DBG_STATUS | 32 | A8XX- |  |  |
| 0xae17 | SP_LPAC_ISDB_BATCH_COUNT | 32 | A8XX- |  |  |
| 0xae18 | SP_LPAC_ISDB_BATCH_COUNT_INCR_EN | 32 | A8XX- |  |  |
| 0xae19 | SP_LPAC_ISDB_BATCH_COUNT_SHADERS | 32 | A8XX- |  |  |
| 0xae30 | SP_ISDB_BATCH_COUNT | 32 | A7XX- |  |  |
| 0xae31 | SP_ISDB_BATCH_COUNT_INCR_EN | 32 | A7XX- |  |  |
| 0xae32 | SP_ISDB_BATCH_COUNT_SHADERS | 32 | A7XX- |  |  |
| 0xae35 | SP_ISDB_DEBUG_CONFIG | 32 | A7XX- |  |  |
| 0xae3a | SP_SELF_THROTTLE_CONTROL | 32 | A7XX- |  |  |
| 0xae3b | SP_DISPATCH_CNTL | 32 | A7XX- |  |  |
| 0xae3c | SP_SW_DEBUG_ADDR | 64 | A7XX- |  |  |
| 0xae3e | SP_ISDB_DEBUG_ADDR | 64 | A7XX- |  |  |
| 0xae52 | SP_CONTEXT_SWITCH_GFX_PREEMPTION_SAFE_MODE | 32 |  |  |  |
| 0xae6a | SP_UNKNOWN_AE6A | 32 | A7XX- | init |  |
| 0xae6b | SP_HLSQ_TIMEOUT_THRESHOLD_DP | 32 | A7XX- | init |  |
| 0xae6c | SP_HLSQ_DBG_ECO_CNTL | 32 | A7XX- | init |  |
| 0xae6d | SP_READ_SEL | 32 | A7XX- |  | CONTEXT[30:26]<br>SLICE[25:21]<br>LOCATION[20:18] a7xx_state_location (0=A7XX_HLSQ_STATE, 1=A7XX_HLSQ_DP, 2=A7XX_SP_TOP, 3=A7XX_USPTP, 4=A7XX_HLSQ_DP_STR)<br>PIPE[17:16] adreno_pipe (0=PIPE_NONE, 1=PIPE_BR, 2=PIPE_BV, 3=PIPE_LPAC, 4=PIPE_AQE0, 5=PIPE_AQE1, 6=PIPE_DDE_BR, 7=PIPE_DDE_BV)<br>STATETYPE[15:8] a7xx_statetype_id<br>USPTP[7:4]<br>SPTP[3:0] |
| 0xae71 | SP_DBG_CNTL | 32 | A7XX- |  |  |
| 0xae73 | SP_HLSQ_DBG_ECO_CNTL_1 | 32 | A7XX- |  |  |
| 0xae74 | SP_HLSQ_DBG_ECO_CNTL_2 | 32 | A7XX- |  |  |
| 0xae76 | SP_HLSQ_DBG_ECO_CNTL_3 | 32 | A8XX- |  |  |
| 0xb190 | SP_UNKNOWN_B190 | 32 |  |  |  |
| 0xb191 | SP_UNKNOWN_B191 | 32 |  |  |  |
| 0xb2cd | SP_PS_UNKNOWN_B4CD | 32 | A7XX | blit |  |
| 0xb2ce | SP_PS_UNKNOWN_B4CE | 32 | A7XX | blit |  |
| 0xb2cf | SP_PS_UNKNOWN_B4CF | 32 | A7XX | blit |  |
| 0xb2d0 | SP_PS_UNKNOWN_B4D0 | 32 | A7XX | blit |  |
| 0xb310 | SP_UNKNOWN_B310 | 32 | A7XX- | cmd |  |
| 0xb4cd | SP_PS_UNKNOWN_B4CD | 32 | A6XX | blit |  |
| 0xb4ce | SP_PS_UNKNOWN_B4CE | 32 | A6XX | blit |  |
| 0xb4cf | SP_PS_UNKNOWN_B4CF | 32 | A6XX | blit |  |
| 0xb4d0 | SP_PS_UNKNOWN_B4D0 | 32 | A6XX | blit |  |
| 0xb4d1 | SP_WINDOW_OFFSET | 32 | A6XX | cmd | X[13:0] uint<br>Y[29:16] uint |
| 0xb800 | SP_VS_CONST_CONFIG | 32 | A6XX | draw | CONSTLEN[7:0] uint (value >> 2)<br>ENABLED[8] boolean<br>READ_IMM_SHARED_CONSTS[9] boolean (A7XX-) |
| 0xb801 | SP_HS_CONST_CONFIG | 32 | A6XX | draw | CONSTLEN[7:0] uint (value >> 2)<br>ENABLED[8] boolean<br>READ_IMM_SHARED_CONSTS[9] boolean (A7XX-) |
| 0xb802 | SP_DS_CONST_CONFIG | 32 | A6XX | draw | CONSTLEN[7:0] uint (value >> 2)<br>ENABLED[8] boolean<br>READ_IMM_SHARED_CONSTS[9] boolean (A7XX-) |
| 0xb803 | SP_GS_CONST_CONFIG | 32 | A6XX | draw | CONSTLEN[7:0] uint (value >> 2)<br>ENABLED[8] boolean<br>READ_IMM_SHARED_CONSTS[9] boolean (A7XX-) |
| 0xb820 | HLSQ_LOAD_STATE_GEOM_CMD | 32 |  |  |  |
| 0xb821 | HLSQ_LOAD_STATE_GEOM_EXT_SRC_ADDR | 64 |  |  | (address) |
| 0xb823 | HLSQ_LOAD_STATE_GEOM_DATA | 32 |  |  |  |
| 0xb980 | SP_PS_WAVE_CNTL | 32 | A6XX | draw | THREADSIZE[0] a6xx_threadsize (0=THREAD64, 1=THREAD128)<br>VARYINGS[1] boolean<br>UNK2[11:2] |
| 0xb981 | HLSQ_UNKNOWN_B981 | 32 | A6XX | draw | (boolean) |
| 0xb982 | SP_LB_PARAM_LIMIT | 32 | A6XX | draw | PRIMALLOCTHRESHOLD[2:0] uint |
| 0xb983 | SP_REG_PROG_ID_0 | 32 | A6XX | draw | FACEREGID[7:0] a3xx_regid<br>SAMPLEID[15:8] a3xx_regid<br>SAMPLEMASK[23:16] a3xx_regid<br>CENTERRHW[31:24] a3xx_regid |
| 0xb984 | SP_REG_PROG_ID_1 | 32 | A6XX | draw | IJ_PERSP_PIXEL[7:0] a3xx_regid<br>IJ_LINEAR_PIXEL[15:8] a3xx_regid<br>IJ_PERSP_CENTROID[23:16] a3xx_regid<br>IJ_LINEAR_CENTROID[31:24] a3xx_regid |
| 0xb985 | SP_REG_PROG_ID_2 | 32 | A6XX | draw | IJ_PERSP_SAMPLE[7:0] a3xx_regid<br>IJ_LINEAR_SAMPLE[15:8] a3xx_regid<br>XYCOORDREGID[23:16] a3xx_regid<br>ZWCOORDREGID[31:24] a3xx_regid |
| 0xb986 | SP_REG_PROG_ID_3 | 32 | A6XX | draw | LINELENGTHREGID[7:0] a3xx_regid<br>FOVEATIONQUALITYREGID[15:8] a3xx_regid |
| 0xb987 | SP_CS_CONST_CONFIG | 32 | A6XX | compute | CONSTLEN[7:0] uint (value >> 2)<br>ENABLED[8] boolean<br>READ_IMM_SHARED_CONSTS[9] boolean (A7XX-) |
| 0xb990 | SP_CS_NDRANGE_0 | 32 | A6XX | compute | KERNELDIM[1:0] uint<br>LOCALSIZEX[11:2] uint<br>LOCALSIZEY[21:12] uint<br>LOCALSIZEZ[31:22] uint |
| 0xb991 | SP_CS_NDRANGE_1 | 32 | A6XX | compute | GLOBALSIZE_X[31:0] uint |
| 0xb992 | SP_CS_NDRANGE_2 | 32 | A6XX | compute | GLOBALOFF_X[31:0] uint |
| 0xb993 | SP_CS_NDRANGE_3 | 32 | A6XX | compute | GLOBALSIZE_Y[31:0] uint |
| 0xb994 | SP_CS_NDRANGE_4 | 32 | A6XX | compute | GLOBALOFF_Y[31:0] uint |
| 0xb995 | SP_CS_NDRANGE_5 | 32 | A6XX | compute | GLOBALSIZE_Z[31:0] uint |
| 0xb996 | SP_CS_NDRANGE_6 | 32 | A6XX | compute | GLOBALOFF_Z[31:0] uint |
| 0xb997 | SP_CS_CONST_CONFIG_0 | 32 | A6XX | compute | WGIDCONSTID[7:0] a3xx_regid<br>WGSIZECONSTID[15:8] a3xx_regid<br>WGOFFSETCONSTID[23:16] a3xx_regid<br>LOCALIDREGID[31:24] a3xx_regid |
| 0xb998 | SP_CS_WGE_CNTL | 32 | A6XX | compute | LINEARLOCALIDREGID[7:0] a3xx_regid<br>SINGLE_SP_CORE[8] boolean<br>THREADSIZE[9] a6xx_threadsize (0=THREAD64, 1=THREAD128)<br>THREADSIZE_SCALAR[10] boolean |
| 0xb999 | SP_CS_KERNEL_GROUP_X | 32 | A6XX | compute |  |
| 0xb99a | SP_CS_KERNEL_GROUP_Y | 32 | A6XX | compute |  |
| 0xb99b | SP_CS_KERNEL_GROUP_Z | 32 | A6XX | compute |  |
| 0xb9a0 | HLSQ_LOAD_STATE_FRAG_CMD | 32 |  |  |  |
| 0xb9a1 | HLSQ_LOAD_STATE_FRAG_EXT_SRC_ADDR | 64 |  |  | (address) |
| 0xb9a3 | HLSQ_LOAD_STATE_FRAG_DATA | 32 |  |  |  |
| 0xb9c0 | HLSQ_CS_BINDLESS_BASE_DESCRIPTOR[5] (stride 2) | 64 | A6XX | compute | DESC_SIZE[1:0] a6xx_bindless_descriptor_size (1=BINDLESS_DESCRIPTOR_16B, 3=BINDLESS_DESCRIPTOR_64B)<br>ADDR[63:2] address (value >> 2) |
| 0xb9d0 | HLSQ_CS_CTRL_REG1 | 32 | A6XX | compute | SHARED_SIZE[4:0] uint<br>CONSTANTRAMMODE[6:5] a6xx_const_ram_mode (0x0=CONSTLEN_128, 0x1=CONSTLEN_192, 0x2=CONSTLEN_256, 0x3=CONSTLEN_512) |
| 0xbb00 | SP_DRAW_INITIATOR | 32 | A6XX |  | STATE_ID[7:0] |
| 0xbb01 | SP_KERNEL_INITIATOR | 32 | A6XX |  | STATE_ID[7:0] |
| 0xbb02 | SP_EVENT_INITIATOR | 32 | A6XX |  | STATE_ID[23:16]<br>EVENT[6:0] vgt_event_type |
| 0xbb08 | SP_UPDATE_CNTL | 32 | A6XX | cmd,compute | VS_STATE[0] boolean<br>HS_STATE[1] boolean<br>DS_STATE[2] boolean<br>GS_STATE[3] boolean<br>FS_STATE[4] boolean<br>CS_STATE[5] boolean<br>CS_UAV[6] boolean<br>GFX_UAV[7] boolean<br>CS_SHARED_CONST[19] boolean<br>GFX_SHARED_CONST[8] boolean<br>CS_BINDLESS[13:9] hex<br>GFX_BINDLESS[18:14] hex |
| 0xbb10 | SP_PS_CONST_CONFIG | 32 | A6XX | draw | CONSTLEN[7:0] uint (value >> 2)<br>ENABLED[8] boolean<br>READ_IMM_SHARED_CONSTS[9] boolean (A7XX-) |
| 0xbb11 | HLSQ_SHARED_CONSTS | 32 | A6XX | cmd,compute | ENABLE[0] boolean |
| 0xbb20 | HLSQ_BINDLESS_BASE_DESCRIPTOR[5] (stride 2) | 64 | A6XX | cmd | DESC_SIZE[1:0] a6xx_bindless_descriptor_size (1=BINDLESS_DESCRIPTOR_16B, 3=BINDLESS_DESCRIPTOR_64B)<br>ADDR[63:2] address (value >> 2) |
| 0xbd80 | HLSQ_2D_EVENT_CMD | 32 |  |  | STATE_ID[15:8]<br>EVENT[6:0] vgt_event_type |
| 0xbe00 | HLSQ_UNKNOWN_BE00 | 32 | A6XX | init |  |
| 0xbe01 | HLSQ_UNKNOWN_BE01 | 32 | A6XX | init |  |
| 0xbe04 | HLSQ_DBG_ECO_CNTL | 32 | A6XX | init |  |
| 0xbe05 | HLSQ_ADDR_MODE_CNTL | 32 | A6XX |  | (a5xx_address_mode) |
| 0xbe08 | HLSQ_UNKNOWN_BE08 | 32 |  |  |  |
| 0xbe22 | HLSQ_CONTEXT_SWITCH_GFX_PREEMPTION_SAFE_MODE | 32 | A6XX |  |  |
| 0xc000 | SP_AHB_READ_APERTURE | 32 | A7XX- |  |  |
| 0xc800 | HLSQ_DBG_AHB_READ_APERTURE | 32 |  |  |  |
| 0xd000 | HLSQ_DBG_READ_SEL | 32 |  |  |  |
