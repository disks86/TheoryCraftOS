# PowerVR Rogue: control stream, PPP, PDS-data, texture, PBE and IPF word layouts

Companion to [PowerVrRogue.md](PowerVrRogue.md), section "Rendering and compute state". Generated from the Mesa csbgen
XML files `src/imagination/csbgen/rogue/*.xml` (Mesa 27.0.0-devel, commit 3a97c266); only the structural data (bit
positions, types, enumerations, defaults, units) is converted. Each `### NAME (n dwords)` table is one hardware word
group: bit numbers count from bit 0 of the first 32-bit word, so in a 2-dword group bits 63:32 are in the second word.
Words are stored little-endian in memory in ascending order.

How to read the Notes column:

- `address >> s`: the field holds a GPU virtual address shifted right by `s`; the address must be aligned to `1 << s`.
  A field named `...msb` with `address >> 32` holds bits 39:32 of an address whose lower bits are in a `...lsb` field.
- `default X`: the value the field must hold (block headers use this to select the block type).
- `UNIT_SIZE=n`: the field counts units of `n` bytes (round the byte size up to the unit). `MAX_SIZE`, `ALIGNMENT` and
  similar names are limits on the value.
- `only if <feature>`: the field exists only on cores with that device feature; on other cores the bits are reserved.
- `type`: `uint`/`int` integers, `bool` one bit, `address` a shifted GPU address, `float` IEEE single, an enumeration
  name refers to the table at the top of the file section.

File sections: `vdm.xml` the vertex data master (VDM) control stream that a geometry job walks; `cdm.xml` the
compute data master (CDM) control stream; `ppp.xml` the primitive pre-processor (TA) state words that a VDM
`PPP_STATE` block points at; `pds.xml` the PDS DOUT data words (DOUTD/DOUTI/DOUTU/DOUTW sources); `ipf.xml` the
image (tile) parameter format written by the tiling engine and read by the ISP; `lls.xml` low-level-scheduling
(context store/resume) layouts; `texstate.xml` texture image and sampler state words consumed by the TPU; `pbestate.xml`
pixel back end (PBE) state and register words used by the end-of-tile program; `cr.xml` the control registers that
user space sets up through the kernel command streams; `kmd_stream.xml` the words of the kernel command streams
themselves (see [PowerVrRogue.KernelStreams.md](PowerVrRogue.KernelStreams.md)).

## `rogue/vdm.xml` (prefix VDMCTRL)

Constants:

| Name | Value |
|------|------:|
| GUARD_SIZE_DEFAULT | 64 |

Enumerations:

| Enum | Values |
|------|--------|
| BLOCK_TYPE | PPP_STATE_UPDATE=0, PDS_STATE_UPDATE=1, VDM_STATE_UPDATE=2, INDEX_LIST=3, STREAM_LINK=4, STREAM_RETURN=5, STREAM_TERMINATE=6, CONTROL=7 |
| DM_TARGET | VDM=0, DDM=1 |
| FLATSHADE_CONTROL | VERTEX_0=0, VERTEX_1=1, VERTEX_2=2 |
| INDEX_SIZE | B8=0, B16=1, B32=2 |
| PRIMITIVE_TOPOLOGY | POINT_LIST=0, LINE_LIST=1, LINE_LIST_ADJ=2, LINE_STRIP=3, LINE_STRIP_ADJ=4, LINE_LOOP=5, TRI_LIST=6, TRI_LIST_ADJ=7, TRI_LIST_EDGE=8, TRI_STRIP=9, TRI_STRIP_ADJ=10, TRI_FAN=11, PATCH_LIST=12 |
| SD_TYPE | NONE=0, PDS=1, USC=2 |
| USC_TARGET | ALL=0, ANY=1 |
| UVS_SCRATCH_SIZE_SELECT | FIVE=0, ONE=1 |

### PPP_STATE0 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:29 | block_type | BLOCK_TYPE | default PPP_STATE_UPDATE |
| 15:8 | word_count | uint |  |
| 7:0 | addrmsb | address | address >> 32 |

### PPP_STATE1 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:2 | addrlsb | address | address >> 2 |

### PDS_STATE0 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:29 | block_type | BLOCK_TYPE | default PDS_STATE_UPDATE |
| 28 | dm_target | DM_TARGET |  |
| 25 | usc_target | USC_TARGET |  |
| 24:16 | usc_common_size | uint | UNIT_SIZE=64 |
| 15:10 | usc_unified_size | uint | UNIT_SIZE=16 |
| 9:6 | pds_temp_size | uint | UNIT_SIZE=16 |
| 5:0 | pds_data_size | uint | UNIT_SIZE=16 |

### PDS_STATE1 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:4 | pds_data_addr | address | address >> 4 |
| 3:2 | sd_type | SD_TYPE |  |
| 1:0 | sd_next_type | SD_TYPE |  |

### PDS_STATE2 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:4 | pds_code_addr | address | address >> 4 |

### STREAM_LINK0 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:29 | block_type | BLOCK_TYPE | default STREAM_LINK |
| 28 | with_return | bool |  |
| 27 | compare_present | bool |  |
| 26:24 | compare_mode | uint |  |
| 23:8 | compare_data | uint |  |
| 7:0 | link_addrmsb | address | address >> 32 |

### STREAM_LINK1 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:2 | link_addrlsb | address | address >> 2 |

### STREAM_RETURN (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:29 | block_type | BLOCK_TYPE | default STREAM_RETURN |

### STREAM_TERMINATE (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:29 | block_type | BLOCK_TYPE | default STREAM_TERMINATE |
| 0 | context | bool |  |

### VDM_STATE0 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:29 | block_type | BLOCK_TYPE | default VDM_STATE_UPDATE |
| 28 | cut_index_present | bool |  |
| 27 | vs_data_addr_present | bool |  |
| 26 | vs_other_present | bool |  |
| 24 | ds_present | bool |  |
| 23 | gs_present | bool |  |
| 22 | hs_present | bool |  |
| 14:7 | cam_size | uint |  |
| 6 | uvs_scratch_size_select | UVS_SCRATCH_SIZE_SELECT |  |
| 5 | cut_index_enable | bool |  |
| 4 | tess_enable | bool |  |
| 3 | gs_enable | bool |  |
| 2:1 | flatshade_control | FLATSHADE_CONTROL |  |
| 0 | generate_primitive_id | bool |  |

### VDM_STATE1 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:0 | cut_index | uint |  |

### VDM_STATE2 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:4 | vs_pds_data_base_addr | address | address >> 4 |

### VDM_STATE3 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:4 | vs_pds_code_base_addr | address | address >> 4 |

### VDM_STATE4 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 7:0 | vs_output_size | uint | UNIT_SIZE=4 |

### VDM_STATE5 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31 | vs_max_instances_ext | bool |  |
| 29:25 | vs_max_instances | uint |  |
| 24:16 | vs_usc_common_size | uint | UNIT_SIZE=64 |
| 15:10 | vs_usc_unified_size | uint | UNIT_SIZE=16 |
| 9:6 | vs_pds_temp_size | uint | UNIT_SIZE=16 |
| 5:0 | vs_pds_data_size | uint | UNIT_SIZE=16 |

### INDEX_LIST0 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:29 | block_type | BLOCK_TYPE | default INDEX_LIST |
| 28 | index_addr_present | bool |  |
| 27 | index_count_present | bool |  |
| 26 | index_instance_count_present | bool |  |
| 25 | index_offset_present | bool |  |
| 24 | start_present | bool |  |
| 23 | indirect_addr_present | bool |  |
| 22 | split_count_present | bool |  |
| 19 | degen_cull_enable | bool | only if VDM_DEGENERATE_CULLING |
| 18:17 | index_size | INDEX_SIZE |  |
| 16:12 | patch_count | uint |  |
| 11:8 | primitive_topology | PRIMITIVE_TOPOLOGY |  |
| 7:0 | index_base_addrmsb | address | address >> 32 |

### INDEX_LIST1 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:0 | index_base_addrlsb | address | address >> 0 |

### INDEX_LIST2 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:0 | index_count | uint |  |

### INDEX_LIST3 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:0 | instance_count | uint |  |

### INDEX_LIST4 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:0 | index_offset | uint |  |

### INDEX_LIST5 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:0 | start_index | uint |  |

### INDEX_LIST6 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:0 | start_instance | uint |  |

### INDEX_LIST7 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 7:0 | indirect_base_addrmsb | address | address >> 32 |

### INDEX_LIST8 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:2 | indirect_base_addrlsb | address | address >> 2 |

### INDEX_LIST9 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 15:0 | split_count | uint |  |

## `rogue/cdm.xml` (prefix CDMCTRL)

Constants:

| Name | Value |
|------|------:|
| GUARD_SIZE_DEFAULT | 64 |

Enumerations:

| Enum | Values |
|------|--------|
| BLOCK_TYPE | COMPUTE_KERNEL=0, STREAM_LINK=1, STREAM_TERMINATE=2 |
| USC_TARGET | ALL=0, ANY=1 |
| SD_TYPE | NONE=0, PDS=1, USC=2 |

### KERNEL0 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:30 | block_type | BLOCK_TYPE | default COMPUTE_KERNEL |
| 29 | indirect_present | bool |  |
| 28 | global_offsets_present | bool |  |
| 27 | event_object_present | bool |  |
| 26:18 | usc_common_size | uint | UNIT_SIZE=64; MAX_SIZE=256 |
| 17:12 | usc_unified_size | uint | UNIT_SIZE=16 |
| 11:8 | pds_temp_size | uint | UNIT_SIZE=16 |
| 7:2 | pds_data_size | uint | UNIT_SIZE=16 |
| 1 | usc_target | USC_TARGET |  |
| 0 | fence | bool |  |

### KERNEL1 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:4 | data_addr | address | address >> 4 |
| 3:2 | sd_type | SD_TYPE |  |
| 1 | usc_common_shared | bool |  |

### KERNEL2 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:4 | code_addr | address | address >> 4 |
| 0 | one_wg_per_task | bool |  |

### KERNEL3 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:0 | workgroup_x | uint |  |

### KERNEL4 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:0 | workgroup_y | uint |  |

### KERNEL5 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:0 | workgroup_z | uint |  |

### KERNEL6 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 7:0 | indirect_addrmsb | address | address >> 32 |

### KERNEL7 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:2 | indirect_addrlsb | address | address >> 2 |

### KERNEL8 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:27 | max_instances | uint | MAX_SIZE=31 |
| 26:18 | workgroup_size_x | uint |  |
| 17:9 | workgroup_size_y | uint |  |
| 8:0 | workgroup_size_z | uint |  |

### KERNEL9 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:0 | global_offset_x | uint |  |

### KERNEL10 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:0 | global_offset_y | uint |  |

### KERNEL11 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:0 | global_offset_z | uint |  |

### STREAM_LINK0 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:30 | block_type | BLOCK_TYPE | default STREAM_LINK |
| 7:0 | link_addrmsb | address | address >> 32 |

### STREAM_LINK1 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:2 | link_addrlsb | address | address >> 2 |

### STREAM_TERMINATE (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:30 | block_type | BLOCK_TYPE | default STREAM_TERMINATE |

## `rogue/ppp.xml` (prefix TA)

Constants:

| Name | Value |
|------|------:|
| REGION_CLIP_MAX | 0x1FF |

Enumerations:

| Enum | Values |
|------|--------|
| CLIP_MODE | NO_FRONT_OR_REAR=0, FRONT_REAR=1, FRONT_REAR_DEPTH=2 |
| CMPMODE | NEVER=0, LESS=1, EQUAL=2, LESS_OR_EQUAL=3, GREATER=4, NOT_EQUAL=5, GREATER_OR_EQUAL=6, ALWAYS=7 |
| CULLMODE | NO_CULLING=0, CULL_CW=1, CULL_CCW=2 |
| FLATSHADE | VTX_VERTEX_0=1, VTX_VERTEX_1=2, VTX_VERTEX_2=3 |
| GS_OUTPUT_TOPOLOGY | POINT_LIST=0, LINE_STRIP=1, TRI_STRIP=2 |
| ISPB_STENCILOP | KEEP=0, ZERO=1, REPLACE=2, INCREMENT_SATURATE=3, DECREMENT_SATURATE=4, INVERT=5, INCREMENT=6, DECREMENT=7 |
| OBJTYPE | TRIANGLE=0, LINE=1, SPRITE_10UV=2, SPRITE_UV=3, SPRITE_01UV=4, LINE_FILLED_TRIANGLE=5, POINT_FILLED_TRIANGLE=6, TESSELLATED_OBJECT_NO_GS=7, TESSELLATED_OBJECT_WITH_GS=8 |
| PASSTYPE | OPAQUE=0, TRANSLUCENT=1, PUNCH_THROUGH=2, VIEWPORT_OBJECT=3, FAST_PUNCH_THROUGH=4, DEPTH_FEEDBACK=5, ANTI_ALIASED=6 |
| REGION_CLIP_MODE | NONE=0, OUTSIDE=1 |

### STATE_HEADER (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 26 | not_final_term | bool |  |
| 25 | pres_terminate | bool |  |
| 24 | context_switch | bool |  |
| 23 | pres_stream_out_program | bool |  |
| 22 | pres_stream_out_size | bool |  |
| 21 | pres_ppp_ctrl | bool |  |
| 20 | pres_varying_word2 | bool |  |
| 19 | pres_varying_word1 | bool |  |
| 18 | pres_varying_word0 | bool |  |
| 17 | pres_outselects | bool |  |
| 16 | pres_wclamp | bool |  |
| 15:12 | view_port_count | uint |  |
| 11 | pres_viewport | bool |  |
| 10 | pres_region_clip | bool |  |
| 9 | pres_pds_state_ptr3 | bool |  |
| 8 | pres_pds_state_ptr2 | bool |  |
| 7 | pres_pds_state_ptr1 | bool |  |
| 6 | pres_pds_state_ptr0 | bool |  |
| 5 | pres_ispctl_dbsc | bool |  |
| 4 | pres_ispctl_bb | bool |  |
| 3 | pres_ispctl_ba | bool |  |
| 2 | pres_ispctl_fb | bool |  |
| 1 | pres_ispctl_fa | bool |  |
| 0 | pres_ispctl | bool |  |

### STATE_ISPCTL (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:26 | validid | uint |  |
| 25:22 | upass | uint |  |
| 21 | tagwritedisable | bool |  |
| 20 | ovgmtestdisable | bool |  |
| 19 | two_sided | bool |  |
| 18 | bpres | bool |  |
| 17 | dbenable | bool |  |
| 16 | scenable | bool |  |
| 15 | vistest | bool |  |
| 14 | visbool | bool |  |
| 13:0 | visreg | uint |  |

### STATE_ISPA (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:28 | objtype | OBJTYPE |  |
| 26:24 | passtype | PASSTYPE |  |
| 23 | ovgvispassmaskop | bool |  |
| 22 | maskval | bool |  |
| 21 | dwritedisable | bool |  |
| 20 | dfbztestenable | bool |  |
| 19:17 | dcmpmode | CMPMODE |  |
| 16 | linefilllastpixel | bool |  |
| 15:8 | pointlinewidth | uint | SIZE_MAX=255 |
| 7:0 | sref | uint | SIZE_MAX=255 |

### STATE_ISPB (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 27:25 | scmpmode | CMPMODE |  |
| 24:22 | sop1 | ISPB_STENCILOP |  |
| 21:19 | sop2 | ISPB_STENCILOP |  |
| 18:16 | sop3 | ISPB_STENCILOP |  |
| 15:8 | scmpmask | uint |  |
| 7:0 | swmask | uint |  |

### REGION_CLIP0 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31 | mode | REGION_CLIP_MODE |  |
| 24:16 | left | uint |  |
| 8:0 | right | uint |  |

### REGION_CLIP1 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 24:16 | top | uint |  |
| 8:0 | bottom | uint |  |

### WCLAMP (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:0 | val | uint |  |

### STATE_ISPDBSC (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:16 | dbindex | uint |  |
| 15:0 | scindex | uint |  |

### OUTPUT_SEL (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:24 | vtxsize | uint |  |
| 21 | tsp_unclamped_z_pres | bool |  |
| 20 | render_tgt_pres | bool |  |
| 19 | vpt_tgt_pres | bool |  |
| 18 | psprite_size_pres | bool |  |
| 17 | isp_position_depth_clamp_z | bool |  |
| 16 | rhw_pres | bool |  |
| 15 | cullplane7 | bool |  |
| 14 | cullplane6 | bool |  |
| 13 | cullplane5 | bool |  |
| 12 | cullplane4 | bool |  |
| 11 | cullplane3 | bool |  |
| 10 | cullplane2 | bool |  |
| 9 | cullplane1 | bool |  |
| 8 | cullplane0 | bool |  |
| 7 | plane7 | bool |  |
| 6 | plane6 | bool |  |
| 5 | plane5 | bool |  |
| 4 | plane4 | bool |  |
| 3 | plane3 | bool |  |
| 2 | plane2 | bool |  |
| 1 | plane1 | bool |  |
| 0 | plane0 | bool |  |

### STATE_VARYING0 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 23:16 | f32_npc | uint |  |
| 15:8 | f32_flat | uint |  |
| 7:0 | f32_linear | uint |  |

### STATE_VARYING1 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:24 | f16_npc | uint |  |
| 23:16 | f16_flat | uint |  |
| 15:8 | f16_linear | uint |  |

### STATE_VARYING2 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 19:16 | output_clip_planes | uint |  |

### STATE_TERMINATE0 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 26:18 | clip_right | uint | BLOCK_SIZE_IN_PIXELS=32 |
| 17:9 | clip_top | uint | BLOCK_SIZE_IN_PIXELS=32 |
| 8:0 | clip_bottom | uint | BLOCK_SIZE_IN_PIXELS=32 |

### STATE_TERMINATE1 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:23 | clip_left | uint | BLOCK_SIZE_IN_PIXELS=32 |
| 10:0 | render_target | uint |  |

### STATE_STREAM_OUT0 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:24 | stream3_size | uint |  |
| 23:16 | stream2_size | uint |  |
| 15:8 | stream1_size | uint |  |
| 1 | stream0_mem_output | bool |  |
| 0 | stream0_ta_output | bool |  |

### STATE_STREAM_OUT1 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 10 | sync | bool |  |
| 9:4 | pds_data_size | uint | UNIT_SIZE=16 |
| 3:0 | pds_temp_size | uint | UNIT_SIZE=16 |

### STATE_STREAM_OUT2 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:4 | pds_data_addr | address | address >> 4 |

### STATE_PDS_SHADERBASE (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:4 | addr | address | address >> 4; CODE_OFFSET=32 |

### STATE_PDS_TEXUNICODEBASE (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:4 | addr | address | address >> 4 |

### STATE_PDS_VARYINGBASE (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:4 | addr | address | address >> 4 |

### STATE_PDS_TEXTUREDATABASE (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:4 | addr | address | address >> 4 |

### STATE_PDS_UNIFORMDATABASE (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:4 | addr | address | address >> 4 |

### STATE_PDS_SIZEINFO1 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:23 | pds_uniformsize | uint | UNIT_SIZE=4 |
| 22:16 | pds_texturestatesize | uint | UNIT_SIZE=4 |
| 15:10 | pds_varyingsize | uint | UNIT_SIZE=4 |
| 9:4 | usc_varyingsize | uint | UNIT_SIZE=16; MAX_SIZE=63 |
| 3:0 | pds_tempsize | uint | UNIT_SIZE=4 |

### STATE_PDS_SIZEINFO2 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:23 | usc_sharedsize | uint | UNIT_SIZE=16 |
| 14 | pds_tri_merge_disable | bool |  |
| 13:0 | pds_batchnum | uint |  |

### STATE_PPP_CTRL (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 15 | prim_msaa | bool |  |
| 14:13 | gs_output_topology | GS_OUTPUT_TOPOLOGY |  |
| 12 | pres_prim_id | bool |  |
| 11:10 | clip_mode | CLIP_MODE |  |
| 9 | drawclippededges | bool |  |
| 8:7 | flatshade_vtx | FLATSHADE |  |
| 6 | pretransform | bool |  |
| 5 | wclampen | bool |  |
| 4 | wbuffen | bool |  |
| 3 | resetbbox | bool |  |
| 2 | updatebbox | bool |  |
| 1:0 | cullmode | CULLMODE |  |

## `rogue/pds.xml` (prefix PDSINST)

Enumerations:

| Enum | Values |
|------|--------|
| CMODE_LD | CACHED=0, BYPASS=1, FORCE_LINE_FILL=2 |
| DOUTD_DEST | UNIFIED_STORE=0, COMMON_STORE=1 |
| DEST | UNIFIED_STORE=0, COMMON_STORE=1 |
| DOUTI_SHADEMODEL | FLAT_VERTEX0=0, FLAT_VERTEX1=1, FLAT_VERTEX2=2, GOURUAD=3 |
| DOUTI_SIZE | 1D=0, 2D=1, 3D=2, 4D=3 |
| DOUTU_SAMPLE_RATE | INSTANCE=0, SELECTIVE=1, FULL=2 |
| SLC_MODE_LD | BYPASS=0, CACHED=1, CACHED_RD_NA=3 |
| WORDSIZE | ONE=0, TWO=1, THREE=2, FOUR=3 |

### DDMAD_FIELDS_SRC3 (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 63:33 | msize | uint | only if PDS_DDMADT |
| 32 | test | bool | only if PDS_DDMADT |
| 31 | last | bool |  |
| 30:29 | wordsize | WORDSIZE |  |
| 28 | dest | DEST |  |
| 27:26 | cmode | CMODE_LD |  |
| 25:13 | a0 | uint |  |
| 12 | repeat | bool |  |
| 11:0 | bsize | uint |  |

### DOUTU_SRC0 (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 41 | dual_phase | bool |  |
| 40:35 | temps | uint | UNIT_SIZE=2 |
| 34:33 | sample_rate | DOUTU_SAMPLE_RATE |  |
| 31:2 | exe_off | address | address >> 2 |

### DOUT_FIELDS_DOUTD_SRC0 (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 61:60 | slcmode | SLC_MODE_LD | only if SLC_MCU_CACHE_CONTROLS |
| 52:40 | doffset | uint |  |
| 39:0 | sbase | address | address >> 0 |

### DOUT_FIELDS_DOUTD_SRC1 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31 | last | bool |  |
| 30:29 | wordsize | WORDSIZE |  |
| 28 | dest | DOUTD_DEST |  |
| 27:26 | cmode | CMODE_LD |  |
| 25:13 | a0 | uint | UNIT_SIZE=4 |
| 12 | repeat | bool |  |
| 11:0 | bsize | uint |  |

### DOUT_FIELDS_DOUTI_SRC (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 27 | depthbias | bool |  |
| 26 | primitiveid | bool |  |
| 25:24 | shademodel | DOUTI_SHADEMODEL |  |
| 23 | pointsprite | bool |  |
| 22 | wraps | bool |  |
| 21 | wrapv | bool |  |
| 20 | wrapu | bool |  |
| 19:18 | size | DOUTI_SIZE |  |
| 17 | f16 | bool |  |
| 16 | perspective | bool |  |
| 15:8 | f32_offset | uint |  |
| 7:0 | f16_offset | uint |  |

## `rogue/ipf.xml` (prefix IPF)

Constants:

| Name | Value |
|------|------:|
| TILE_SIZE_PIXELS | 32 |
| CONTROL_STREAM_SIZE_DWORDS | 32 |
| ISP_VERTEX_XY_BIAS_VALUE | 4096 |
| ISP_VERTEX_XY_BIAS_VALUE_SIPF | 2048 |

Enumerations:

| Enum | Values |
|------|--------|
| COMPRESSION_FORMAT | UNIQUE_1=0, ORIGIN_1_DELTA_1=1, ORIGIN_1_DELTA_2=2, ORIGIN_1_DELTA_3=3, ORIGIN_1_DELTA_4=4, ORIGIN_1_DELTA_5=5, ORIGIN_1_DELTA_6=6, ORIGIN_1_DELTA_7=7, RAW_BYTE=8, UNIQUE_2=9, ORIGIN_2_DELTA_1=10, ORIGIN_2_DELTA_2=11, ORIGIN_2_DELTA_3=12, ORIGIN_2_DELTA_4=13, ORIGIN_2_DELTA_5=14, ORIGIN_2_DELTA_6=15 |
| CS_MASK_FMT | INDEX=0, BYTE=1, BIT=2, FULL=3 |
| CS_TYPE | PRIM=0, LINK=2, TERM=3 |
| CS_CTRL_TYPE_SIPF2 | PRIM=0, LINK=1, TERM=3 |

### INDEX_DATA_WORDS_SIPF (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 63 | ix_triangle3_bf_flag | bool |  |
| 62 | ix_triangle3_edge_flag_ca | bool |  |
| 61:58 | ix_triangle3_index_2 | uint |  |
| 57 | ix_triangle3_edge_flag_bc | bool |  |
| 56:53 | ix_triangle3_index_1 | uint |  |
| 52 | ix_triangle3_edge_flag_ab | bool |  |
| 51:48 | ix_triangle3_index_0 | uint |  |
| 47 | ix_triangle2_bf_flag | bool |  |
| 46 | ix_triangle2_edge_flag_ca | bool |  |
| 45:42 | ix_triangle2_index_2 | uint |  |
| 41 | ix_triangle2_edge_flag_bc | bool |  |
| 40:37 | ix_triangle2_index_1 | uint |  |
| 36 | ix_triangle2_edge_flag_ab | bool |  |
| 35:32 | ix_triangle2_index_0 | uint |  |
| 31 | ix_triangle1_bf_flag | bool |  |
| 30 | ix_triangle1_edge_flag_ca | bool |  |
| 29:26 | ix_triangle1_index_2 | uint |  |
| 25 | ix_triangle1_edge_flag_bc | bool |  |
| 24:21 | ix_triangle1_index_1 | uint |  |
| 20 | ix_triangle1_edge_flag_ab | bool |  |
| 19:16 | ix_triangle1_index_0 | uint |  |
| 15 | ix_triangle0_bf_flag | bool |  |
| 14 | ix_triangle0_edge_flag_ca | bool |  |
| 13:10 | ix_triangle0_index_2 | uint |  |
| 9 | ix_triangle0_edge_flag_bc | bool |  |
| 8:5 | ix_triangle0_index_1 | uint |  |
| 4 | ix_triangle0_edge_flag_ab | bool |  |
| 3:0 | ix_triangle0_index_0 | uint |  |

### VERTEX_FORMAT_WORD_SIPF2 (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 63:42 | vf_isp_format_word | uint |  |
| 41:39 | vf_isp_state_size | uint |  |
| 38 | vf_tsp_vtx_raw | bool |  |
| 37 | vf_isp_vtx_raw | bool |  |
| 36:30 | vf_varying_total_16 | uint |  |
| 29:23 | vf_varying_total_32 | uint |  |
| 22:11 | vf_varying_vertex_bits | uint |  |
| 10:6 | vf_primitive_total | uint |  |
| 5:2 | vf_vertex_total | uint |  |
| 1 | vf_prim_msaa_disable | bool |  |
| 0 | vf_vertex_clipped | bool |  |

### SCISSOR_WORD_0 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:16 | scw0_xmin | uint |  |
| 15:0 | scw0_xmax | uint |  |

### SCISSOR_WORD_1 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:16 | scw1_ymin | uint |  |
| 15:0 | scw1_ymax | uint |  |

### CONTROL_STREAM (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:30 | cs_type | CS_TYPE |  |
| 29:3 | cs_link | address | address >> 7; UNIT_SIZE=128 |

### CONTROL_STREAM_LINK_SIPF2 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:2 | cs_link | address | address >> 6; UNIT_SIZE=64 |
| 1:0 | cs_ctrl_type | CS_CTRL_TYPE_SIPF2 | default LINK |

### CONTROL_STREAM_TERMINATE_SIPF2 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 7:2 | rsvd | uint |  |
| 1:0 | cs_ctrl_type | CS_CTRL_TYPE_SIPF2 | default TERM |

### PRIMITIVE_HEADER_SIPF2 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 7 | cs_valid_tile3 | bool |  |
| 6 | cs_valid_tile2 | bool |  |
| 5 | cs_valid_tile1 | bool |  |
| 4 | cs_valid_tile0 | bool |  |
| 3:2 | cs_mask_num_bytes | uint |  |
| 1 | cs_prim_base_size | bool |  |
| 0 | cs_ctrl_type | CS_CTRL_TYPE_SIPF2 | default PRIM |

### PRIMITIVE_FORMAT (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:30 | cs_type | CS_TYPE |  |
| 29 | cs_isp_state_read | bool |  |
| 28:26 | cs_isp_state_size | uint |  |
| 25:19 | cs_prim_total | uint |  |
| 18:17 | cs_mask_fmt | CS_MASK_FMT |  |
| 16 | cs_prim_base_pres | bool |  |
| 15:0 | cs_prim_base_offset | uint |  |

### PRIMITIVE_BASE (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:0 | cs_prim_base | address | address >> 2 |

### PRIMITIVE_BASE_SIPF2 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:0 | cs_prim_base | address | address >> 3 |

### BYTE_BASED_MASK_ONE_BYTE_WORD_0_SIPF2 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31 | cs_mask_one_byte_tile3_7 | bool |  |
| 30 | cs_mask_one_byte_tile3_6 | bool |  |
| 29 | cs_mask_one_byte_tile3_5 | bool |  |
| 28 | cs_mask_one_byte_tile3_4 | bool |  |
| 27 | cs_mask_one_byte_tile3_3 | bool |  |
| 26 | cs_mask_one_byte_tile3_2 | bool |  |
| 25 | cs_mask_one_byte_tile3_1 | bool |  |
| 24 | cs_mask_one_byte_tile3_0 | bool |  |
| 23 | cs_mask_one_byte_tile2_7 | bool |  |
| 22 | cs_mask_one_byte_tile2_6 | bool |  |
| 21 | cs_mask_one_byte_tile2_5 | bool |  |
| 20 | cs_mask_one_byte_tile2_4 | bool |  |
| 19 | cs_mask_one_byte_tile2_3 | bool |  |
| 18 | cs_mask_one_byte_tile2_2 | bool |  |
| 17 | cs_mask_one_byte_tile2_1 | bool |  |
| 16 | cs_mask_one_byte_tile2_0 | bool |  |
| 15 | cs_mask_one_byte_tile1_7 | bool |  |
| 14 | cs_mask_one_byte_tile1_6 | bool |  |
| 13 | cs_mask_one_byte_tile1_5 | bool |  |
| 12 | cs_mask_one_byte_tile1_4 | bool |  |
| 11 | cs_mask_one_byte_tile1_3 | bool |  |
| 10 | cs_mask_one_byte_tile1_2 | bool |  |
| 9 | cs_mask_one_byte_tile1_1 | bool |  |
| 8 | cs_mask_one_byte_tile1_0 | bool |  |
| 7 | cs_mask_one_byte_tile0_7 | bool |  |
| 6 | cs_mask_one_byte_tile0_6 | bool |  |
| 5 | cs_mask_one_byte_tile0_5 | bool |  |
| 4 | cs_mask_one_byte_tile0_4 | bool |  |
| 3 | cs_mask_one_byte_tile0_3 | bool |  |
| 2 | cs_mask_one_byte_tile0_2 | bool |  |
| 1 | cs_mask_one_byte_tile0_1 | bool |  |
| 0 | cs_mask_one_byte_tile0_0 | bool |  |

### BYTE_BASED_MASK_TWO_BYTE_WORD_0_SIPF2 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31 | cs_mask_two_byte_tile1_15 | bool |  |
| 30 | cs_mask_two_byte_tile1_14 | bool |  |
| 29 | cs_mask_two_byte_tile1_13 | bool |  |
| 28 | cs_mask_two_byte_tile1_12 | bool |  |
| 27 | cs_mask_two_byte_tile1_11 | bool |  |
| 26 | cs_mask_two_byte_tile1_10 | bool |  |
| 25 | cs_mask_two_byte_tile1_9 | bool |  |
| 24 | cs_mask_two_byte_tile1_8 | bool |  |
| 23 | cs_mask_two_byte_tile1_7 | bool |  |
| 22 | cs_mask_two_byte_tile1_6 | bool |  |
| 21 | cs_mask_two_byte_tile1_5 | bool |  |
| 20 | cs_mask_two_byte_tile1_4 | bool |  |
| 19 | cs_mask_two_byte_tile1_3 | bool |  |
| 18 | cs_mask_two_byte_tile1_2 | bool |  |
| 17 | cs_mask_two_byte_tile1_1 | bool |  |
| 16 | cs_mask_two_byte_tile1_0 | bool |  |
| 15 | cs_mask_two_byte_tile0_15 | bool |  |
| 14 | cs_mask_two_byte_tile0_14 | bool |  |
| 13 | cs_mask_two_byte_tile0_13 | bool |  |
| 12 | cs_mask_two_byte_tile0_12 | bool |  |
| 11 | cs_mask_two_byte_tile0_11 | bool |  |
| 10 | cs_mask_two_byte_tile0_10 | bool |  |
| 9 | cs_mask_two_byte_tile0_9 | bool |  |
| 8 | cs_mask_two_byte_tile0_8 | bool |  |
| 7 | cs_mask_two_byte_tile0_7 | bool |  |
| 6 | cs_mask_two_byte_tile0_6 | bool |  |
| 5 | cs_mask_two_byte_tile0_5 | bool |  |
| 4 | cs_mask_two_byte_tile0_4 | bool |  |
| 3 | cs_mask_two_byte_tile0_3 | bool |  |
| 2 | cs_mask_two_byte_tile0_2 | bool |  |
| 1 | cs_mask_two_byte_tile0_1 | bool |  |
| 0 | cs_mask_two_byte_tile0_0 | bool |  |

### BYTE_BASED_MASK_TWO_BYTE_WORD_1_SIPF2 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31 | cs_mask_two_byte_tile3_15 | bool |  |
| 30 | cs_mask_two_byte_tile3_14 | bool |  |
| 29 | cs_mask_two_byte_tile3_13 | bool |  |
| 28 | cs_mask_two_byte_tile3_12 | bool |  |
| 27 | cs_mask_two_byte_tile3_11 | bool |  |
| 26 | cs_mask_two_byte_tile3_10 | bool |  |
| 25 | cs_mask_two_byte_tile3_9 | bool |  |
| 24 | cs_mask_two_byte_tile3_8 | bool |  |
| 23 | cs_mask_two_byte_tile3_7 | bool |  |
| 22 | cs_mask_two_byte_tile3_6 | bool |  |
| 21 | cs_mask_two_byte_tile3_5 | bool |  |
| 20 | cs_mask_two_byte_tile3_4 | bool |  |
| 19 | cs_mask_two_byte_tile3_3 | bool |  |
| 18 | cs_mask_two_byte_tile3_2 | bool |  |
| 17 | cs_mask_two_byte_tile3_1 | bool |  |
| 16 | cs_mask_two_byte_tile3_0 | bool |  |
| 15 | cs_mask_two_byte_tile2_15 | bool |  |
| 14 | cs_mask_two_byte_tile2_14 | bool |  |
| 13 | cs_mask_two_byte_tile2_13 | bool |  |
| 12 | cs_mask_two_byte_tile2_12 | bool |  |
| 11 | cs_mask_two_byte_tile2_11 | bool |  |
| 10 | cs_mask_two_byte_tile2_10 | bool |  |
| 9 | cs_mask_two_byte_tile2_9 | bool |  |
| 8 | cs_mask_two_byte_tile2_8 | bool |  |
| 7 | cs_mask_two_byte_tile2_7 | bool |  |
| 6 | cs_mask_two_byte_tile2_6 | bool |  |
| 5 | cs_mask_two_byte_tile2_5 | bool |  |
| 4 | cs_mask_two_byte_tile2_4 | bool |  |
| 3 | cs_mask_two_byte_tile2_3 | bool |  |
| 2 | cs_mask_two_byte_tile2_2 | bool |  |
| 1 | cs_mask_two_byte_tile2_1 | bool |  |
| 0 | cs_mask_two_byte_tile2_0 | bool |  |

### BYTE_BASED_MASK_THREE_BYTE_WORD_0_SIPF2 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31 | cs_mask_three_byte_tile1_7 | bool |  |
| 30 | cs_mask_three_byte_tile1_6 | bool |  |
| 29 | cs_mask_three_byte_tile1_5 | bool |  |
| 28 | cs_mask_three_byte_tile1_4 | bool |  |
| 27 | cs_mask_three_byte_tile1_3 | bool |  |
| 26 | cs_mask_three_byte_tile1_2 | bool |  |
| 25 | cs_mask_three_byte_tile1_1 | bool |  |
| 24 | cs_mask_three_byte_tile1_0 | bool |  |
| 23 | cs_mask_three_byte_tile0_23 | bool |  |
| 22 | cs_mask_three_byte_tile0_22 | bool |  |
| 21 | cs_mask_three_byte_tile0_21 | bool |  |
| 20 | cs_mask_three_byte_tile0_20 | bool |  |
| 19 | cs_mask_three_byte_tile0_19 | bool |  |
| 18 | cs_mask_three_byte_tile0_18 | bool |  |
| 17 | cs_mask_three_byte_tile0_17 | bool |  |
| 16 | cs_mask_three_byte_tile0_16 | bool |  |
| 15 | cs_mask_three_byte_tile0_15 | bool |  |
| 14 | cs_mask_three_byte_tile0_14 | bool |  |
| 13 | cs_mask_three_byte_tile0_13 | bool |  |
| 12 | cs_mask_three_byte_tile0_12 | bool |  |
| 11 | cs_mask_three_byte_tile0_11 | bool |  |
| 10 | cs_mask_three_byte_tile0_10 | bool |  |
| 9 | cs_mask_three_byte_tile0_9 | bool |  |
| 8 | cs_mask_three_byte_tile0_8 | bool |  |
| 7 | cs_mask_three_byte_tile0_7 | bool |  |
| 6 | cs_mask_three_byte_tile0_6 | bool |  |
| 5 | cs_mask_three_byte_tile0_5 | bool |  |
| 4 | cs_mask_three_byte_tile0_4 | bool |  |
| 3 | cs_mask_three_byte_tile0_3 | bool |  |
| 2 | cs_mask_three_byte_tile0_2 | bool |  |
| 1 | cs_mask_three_byte_tile0_1 | bool |  |
| 0 | cs_mask_three_byte_tile0_0 | bool |  |

### BYTE_BASED_MASK_THREE_BYTE_WORD_1_SIPF2 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31 | cs_mask_three_byte_tile2_15 | bool |  |
| 30 | cs_mask_three_byte_tile2_14 | bool |  |
| 29 | cs_mask_three_byte_tile2_13 | bool |  |
| 28 | cs_mask_three_byte_tile2_12 | bool |  |
| 27 | cs_mask_three_byte_tile2_11 | bool |  |
| 26 | cs_mask_three_byte_tile2_10 | bool |  |
| 25 | cs_mask_three_byte_tile2_9 | bool |  |
| 24 | cs_mask_three_byte_tile2_8 | bool |  |
| 23 | cs_mask_three_byte_tile2_7 | bool |  |
| 22 | cs_mask_three_byte_tile2_6 | bool |  |
| 21 | cs_mask_three_byte_tile2_5 | bool |  |
| 20 | cs_mask_three_byte_tile2_4 | bool |  |
| 19 | cs_mask_three_byte_tile2_3 | bool |  |
| 18 | cs_mask_three_byte_tile2_2 | bool |  |
| 17 | cs_mask_three_byte_tile2_1 | bool |  |
| 16 | cs_mask_three_byte_tile2_0 | bool |  |
| 15 | cs_mask_three_byte_tile1_23 | bool |  |
| 14 | cs_mask_three_byte_tile1_22 | bool |  |
| 13 | cs_mask_three_byte_tile1_21 | bool |  |
| 12 | cs_mask_three_byte_tile1_20 | bool |  |
| 11 | cs_mask_three_byte_tile1_19 | bool |  |
| 10 | cs_mask_three_byte_tile1_18 | bool |  |
| 9 | cs_mask_three_byte_tile1_17 | bool |  |
| 8 | cs_mask_three_byte_tile1_16 | bool |  |
| 7 | cs_mask_three_byte_tile1_15 | bool |  |
| 6 | cs_mask_three_byte_tile1_14 | bool |  |
| 5 | cs_mask_three_byte_tile1_13 | bool |  |
| 4 | cs_mask_three_byte_tile1_12 | bool |  |
| 3 | cs_mask_three_byte_tile1_11 | bool |  |
| 2 | cs_mask_three_byte_tile1_10 | bool |  |
| 1 | cs_mask_three_byte_tile1_9 | bool |  |
| 0 | cs_mask_three_byte_tile1_8 | bool |  |

### BYTE_BASED_MASK_THREE_BYTE_WORD_2_SIPF2 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31 | cs_mask_three_byte_tile3_23 | bool |  |
| 30 | cs_mask_three_byte_tile3_22 | bool |  |
| 29 | cs_mask_three_byte_tile3_21 | bool |  |
| 28 | cs_mask_three_byte_tile3_20 | bool |  |
| 27 | cs_mask_three_byte_tile3_19 | bool |  |
| 26 | cs_mask_three_byte_tile3_18 | bool |  |
| 25 | cs_mask_three_byte_tile3_17 | bool |  |
| 24 | cs_mask_three_byte_tile3_16 | bool |  |
| 23 | cs_mask_three_byte_tile3_15 | bool |  |
| 22 | cs_mask_three_byte_tile3_14 | bool |  |
| 21 | cs_mask_three_byte_tile3_13 | bool |  |
| 20 | cs_mask_three_byte_tile3_12 | bool |  |
| 19 | cs_mask_three_byte_tile3_11 | bool |  |
| 18 | cs_mask_three_byte_tile3_10 | bool |  |
| 17 | cs_mask_three_byte_tile3_9 | bool |  |
| 16 | cs_mask_three_byte_tile3_8 | bool |  |
| 15 | cs_mask_three_byte_tile3_7 | bool |  |
| 14 | cs_mask_three_byte_tile3_6 | bool |  |
| 13 | cs_mask_three_byte_tile3_5 | bool |  |
| 12 | cs_mask_three_byte_tile3_4 | bool |  |
| 11 | cs_mask_three_byte_tile3_3 | bool |  |
| 10 | cs_mask_three_byte_tile3_2 | bool |  |
| 9 | cs_mask_three_byte_tile3_1 | bool |  |
| 8 | cs_mask_three_byte_tile3_0 | bool |  |
| 7 | cs_mask_three_byte_tile2_23 | bool |  |
| 6 | cs_mask_three_byte_tile2_22 | bool |  |
| 5 | cs_mask_three_byte_tile2_21 | bool |  |
| 4 | cs_mask_three_byte_tile2_20 | bool |  |
| 3 | cs_mask_three_byte_tile2_19 | bool |  |
| 2 | cs_mask_three_byte_tile2_18 | bool |  |
| 1 | cs_mask_three_byte_tile2_17 | bool |  |
| 0 | cs_mask_three_byte_tile2_16 | bool |  |

### COMPRESSION_SIZE_WORD (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:27 | cs_isp_comp_table_size | uint |  |
| 26:21 | cs_tsp_comp_format_size | uint |  |
| 18:9 | cs_tsp_comp_table_size | uint |  |
| 8:0 | cs_tsp_comp_vertex_size | uint |  |

### ISP_COMPRESSION_WORD_0 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:28 | cf_isp_comp_fmt_z1 | COMPRESSION_FORMAT |  |
| 27:24 | cf_isp_comp_fmt_z0 | COMPRESSION_FORMAT |  |
| 23:20 | cf_isp_comp_fmt_y2 | COMPRESSION_FORMAT |  |
| 19:16 | cf_isp_comp_fmt_y1 | COMPRESSION_FORMAT |  |
| 15:12 | cf_isp_comp_fmt_y0 | COMPRESSION_FORMAT |  |
| 11:8 | cf_isp_comp_fmt_x2 | COMPRESSION_FORMAT |  |
| 7:4 | cf_isp_comp_fmt_x1 | COMPRESSION_FORMAT |  |
| 3:0 | cf_isp_comp_fmt_x0 | COMPRESSION_FORMAT |  |

### ISP_COMPRESSION_WORD_1 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 16 | vf_prim_msaa | bool |  |
| 15 | vf_prim_id_pres | bool |  |
| 14 | vf_vertex_clipped | bool |  |
| 13:8 | vf_vertex_total | uint |  |
| 7:4 | cf_isp_comp_fmt_z3 | COMPRESSION_FORMAT |  |
| 3:0 | cf_isp_comp_fmt_z2 | COMPRESSION_FORMAT |  |

### INDEX_DATA (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 30 | ix_edge_flag1_ab | bool |  |
| 29:24 | ix_index1_0 | uint |  |
| 23 | ix_bf_flag0 | bool |  |
| 22 | ix_edge_flag0_ca | bool |  |
| 21:16 | ix_index0_2 | uint |  |
| 14 | ix_edge_flag0_bc | bool |  |
| 13:8 | ix_index0_1 | uint |  |
| 6 | ix_edge_flag0_ab | bool |  |
| 5:0 | ix_index0_0 | uint |  |

### ISP_VERTEX_XY (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 23 | sign | bool |  |
| 22:8 | integer | uint |  |
| 7:0 | frac | uint |  |

### ISP_VERTEX_XY_SIPF (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 16:4 | integer | uint | MAX_VAL=0x1FFF |
| 3:0 | frac | uint | MAX_VAL=0xF |

### ISP_VERTEX_WORD_SIPF (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 63:34 | z | uint |  |
| 33:17 | y | uint |  |
| 16:0 | x | uint |  |

### ISP_VERTEX_WORD_0 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:24 | y0 | uint |  |
| 23:0 | x0 | uint |  |

### ISP_VERTEX_WORD_1 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:16 | z0 | uint |  |
| 15:0 | y0 | uint | SHIFT=8 |

### ISP_VERTEX_WORD_2 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:16 | x1 | uint |  |
| 15:0 | z0 | uint | SHIFT=16 |

### ISP_VERTEX_WORD_3 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:8 | y1 | uint |  |
| 7:0 | x1 | uint | SHIFT=16 |

### ISP_VERTEX_WORD_4 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:0 | z1 | uint |  |

## `rogue/lls.xml` (prefix LLS)

Constants:

| Name | Value |
|------|------:|
| CDM_CONTEXT_RESUME_BUFFER_ALIGNMENT | 16 |
| CDM_CONTEXT_RESUME_BUFFER_SIZE | 72 |
| PDS_PERSISTENT_TEMPS_BUFFER_ALIGNMENT | 16 |
| PDS_PERSISTENT_TEMPS_BUFFER_SIZE | 128 |
| TA_STATE_BUFFER_ALIGNMENT | 16 |
| TA_STATE_BUFFER_SIZE | 484 |
| USC_SHARED_REGS_BUFFER_ALIGNMENT | 16 |
| USC_SHARED_REGS_BUFFER_SIZE | 16384 |
| VDM_CONTEXT_RESUME_BUFFER_ALIGNMENT | 16 |
| VDM_CONTEXT_RESUME_BUFFER_SIZE | 92 |

## `rogue/texstate.xml` (prefix TEXSTATE)

Enumerations:

| Enum | Values |
|------|--------|
| ADDRMODE | REPEAT=0, FLIP=1, CLAMP_TO_EDGE=2, FLIP_ONCE_THEN_CLAMP=3, CLAMP_TO_BORDER=4, OGL_CLAMP=5 |
| ANISOCTL | DISABLED=0, X2=1, X4=2, X8=3, X16=4 |
| CLAMP | MIN=0, MAX=959, INTEGER_BITS=4, FRACTIONAL_BITS=6 |
| CMP_MODE | NEVER=0, LESS=1, EQUAL=2, LESSEQUAL=3, GREATER=4, NOTEQUAL=5, GREATEREQUAL=6, ALWAYS=7 |
| COMPRESSION_LEVEL | LOSSLESS=0, LOSSY_75=1, LOSSY_50=2, LOSSY_25=3 |
| COMPRESSION_MODE | NONE=0, TPU=1, FB_DIRECT_8X8=2, FB_DIRECT_16X4=3, FB_INDIRECT_1TILE_8X8=4, FB_INDIRECT_1TILE_16X4=5, FB_INDIRECT_4TILE_8X8=6, FB_INDIRECT_4TILE_16X4=7 |
| DADJUST | MIN_UINT=0, ZERO_UINT=4095, MAX_UINT=8191, INTEGER_BITS=5, FRACTIONAL_BITS=8 |
| FILTER | POINT=0, LINEAR=1, BICUBIC=2 |
| FORMAT | U8=0, S8=1, A4R4G4B4=2, A8R3G3B2=3, A1R5G5B5=4, R5G6B5=5, R5sG5sB6=6, U8U8=7, S8S8=8, U16=9, S16=10, F16=11, U8U8U8U8=12, S8S8S8S8=13, A2R10B10G10=14, U16U16=15, S16S16=16, F16F16=17, F32=18, F32_SIGNMASK=19, X8U8S8S8=20, X8U24=21, ST8U24=22, U8X24=23, U32=24, S32=25, SE9995=26, F11F11F10=27, F16F16F16F16=28, U16U16U16U16=29, S16S16S16S16=30, F16F16F16=31, U16U16U16=32, S16S16S16=33, F32F32=34, U32U32=35, S32S32=36, X24U8F32=37, X24X8F32=38, X24G8X32=39, YUV420_2PLANE=54, YVU420_2PLANE=55, YUV420_3PLANE=56, YVU420_3PLANE=57, U8U8U8=58, S8S8S8=59, A2F10F10F10=60, F32F32F32F32=61, U32U32U32U32=62, S32S32S32S32=63, F32F32F32=64, U32U32U32=65, S32S32S32=66, A2_XRBIAS_U10U10U10=67, O8=81, O8O8=82, R5G5B5A1=83, B6G5sR5s=84, R10B10G10A2=85, X8S8S8U8=86, U24ST8=87, F10F11F11=88, VYUY=89, UYVY=90, YVYU=91, YUYV=92, F10F10F10A2=93, YUV420_2PLANE_MACRO_BLOCK=94, YVU420_2PLANE_MACRO_BLOCK=95, ARGBV16_XR10=96, YVU8_422_2PLANE_PACK8=97, YVU8_444_2PLANE_PACK8=98, YVU10_444_1PLANE_PACK10=99, YVU10_422_2PLANE_PACK16=100, YVU10_420_2PLANE_PACK16=101, YVU10_444_2PLANE_PACK16=102, YUV8_422_2PLANE_PACK8=103, YUV8_444_3PLANE_PACK8=104, YUV10_444_3PLANE_PACK16=105, YVU10_420_2PLANE_PACK10=106, YUV10_420_2PLANE_PACK10=107, YVU10_422_2PLANE_PACK10=108, YUV10_422_2PLANE_PACK10=109, YUV10_444_3PLANE_PACK10=110, R8G8_B8G8=111, G8R8_G8B8=112, YVYU_IMPLIED_CSC=113, VYUY_IMPLIED_CSC=114, YUV10_420_2PLANE_PACK10_R=115, YVU10_420_2PLANE_PACK10_R=116, YUV10_420_2PLANE_PACK10_T=117, YVU10_420_2PLANE_PACK10_T=118, YUV8_420_2PLANE_PACK8_P=119, YVU8_420_2PLANE_PACK8_P=120, YUV8_420_2PLANE_PACK8_F=121, YVU8_420_2PLANE_PACK8_F=122, INVALID=0xFFFFFFFF |
| FORMAT_COMPRESSED | ASTC_4x4=0, ASTC_5x4=1, ASTC_5x5=2, ASTC_6x5=3, ASTC_6x6=4, ASTC_8x5=5, ASTC_8x6=6, ASTC_8x8=7, ASTC_10x5=8, ASTC_10x6=9, ASTC_10x8=10, ASTC_10x10=11, ASTC_12x10=12, ASTC_12x12=13, PVRT2BPP=40, PVRT4BPP=41, PVRTII2BPP=42, PVRTII4BPP=43, UBC1=44, UBC2=45, UBC3=46, UBC4=47, SBC4=48, UBC5=49, SBC5=50, UBC6=51, SBC6=52, UBC7=53, ETC2_RGB=68, ETC2A_RGBA=69, ETC2_PUNCHTHROUGHA=70, EAC_R11_UNSIGNED=71, EAC_R11_SIGNED=72, EAC_RG11_UNSIGNED=73, EAC_RG11_SIGNED=74, INVALID=0xFFFFFFFF |
| GAMMA | OFF=0, ON=1 |
| SWIZ | SRCCHAN_0=0, SRCCHAN_1=1, SRCCHAN_2=2, SRCCHAN_3=3, SRC_ONE=4, SRC_ZERO=5 |
| TEXTYPE | 1D=0, 2D=1, 3D=2, CUBE=3, STRIDE=4, PAGETILE=5, BUFFER_LOOKUP=6 |
| TWOCOMP_GAMMA | OFF=0, R=1, RG=3 |
| CHROMAINTERP | ZERO=0, ENABLED=1 |

### IMAGE_WORD0 (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 63:62 | smpcnt | uint |  |
| 61:48 | height | uint |  |
| 47:34 | width | uint | MAX_SIZE=16383 |
| 33:27 | texformat | FORMAT | MAX_SIZE=127 |
| 33:27 | texformat_compressed | FORMAT_COMPRESSED |  |
| 26:17 | minlod | uint |  |
| 16:14 | swiz0 | SWIZ |  |
| 13:11 | swiz1 | SWIZ |  |
| 10:8 | swiz2 | SWIZ |  |
| 7:5 | swiz3 | SWIZ |  |
| 4:3 | twocomp_gamma | TWOCOMP_GAMMA |  |
| 3 | gamma | GAMMA |  |
| 2:0 | textype | TEXTYPE |  |

### IMAGE_WORD1 (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 63:60 | baselevel | uint |  |
| 59 | alpha_msb | bool |  |
| 58 | border | bool |  |
| 57:56 | lossy_compression_mode | COMPRESSION_LEVEL | only if TPU_IMAGE_STATE_V2 and TFBC |
| 56:54 | tpu_image_state_v2_compression_mode | COMPRESSION_MODE | only if TPU_IMAGE_STATE_V2 |
| 57 | tile_size | bool | only if not TPU_IMAGE_STATE_V2 |
| 56 | index_lookup | bool | only if not TPU_IMAGE_STATE_V2 |
| 55 | frame_buffer_compression | bool | only if not TPU_IMAGE_STATE_V2 |
| 54 | frame_buffer_compression_addressing_mode | bool | only if not TPU_IMAGE_STATE_V2 |
| 53:16 | texaddr | address | address >> 2 |
| 15 | mipmaps_present | bool |  |
| 14:4 | depth | uint | MAX_SIZE=2047 |
| 3:0 | num_mip_levels | uint |  |

### STRIDE_IMAGE_WORD1 (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 63:60 | num_mip_levels | uint |  |
| 59 | alpha_msb | bool |  |
| 57:56 | lossy_compression_mode | COMPRESSION_LEVEL | only if TPU_IMAGE_STATE_V2 and TFBC |
| 56:54 | tpu_image_state_v2_compression_mode | COMPRESSION_MODE | only if TPU_IMAGE_STATE_V2 |
| 57 | tile_size | bool | only if not TPU_IMAGE_STATE_V2 |
| 56 | index_lookup | bool | only if not TPU_IMAGE_STATE_V2 |
| 55 | frame_buffer_compression | bool | only if not TPU_IMAGE_STATE_V2 |
| 54 | frame_buffer_compression_addressing_mode | bool | only if not TPU_IMAGE_STATE_V2 |
| 53:16 | texaddr | address | address >> 2 |
| 15 | mipmaps_present | bool |  |
| 14:0 | stride | uint |  |

### YUV_IMAGE_WORD1 (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 63:60 | csc_coeff_index | uint |  |
| 59 | chroma_interpolation_v | CHROMAINTERP |  |
| 53 | chroma_interpolation_u | CHROMAINTERP |  |
| 52:38 | stride | uint |  |
| 37:0 | texaddr | address | address >> 2 |

### SAMPLER_WORD0 (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 63:50 | texaddr_plane2_lo | address | address >> 2 |
| 61:59 | cmp_mode | CMP_MODE |  |
| 58:56 | addrmode_w | ADDRMODE |  |
| 55:50 | bordercolor_index | uint | MAX_SIZE=63 |
| 49 | non_normalized_coords | bool |  |
| 48 | lumakey_alphamult | bool |  |
| 47 | lumakey | bool |  |
| 46:44 | addrmode_v | ADDRMODE |  |
| 43:41 | addrmode_u | ADDRMODE |  |
| 40 | mipfilter | bool |  |
| 39:38 | minfilter | FILTER |  |
| 37:36 | magfilter | FILTER |  |
| 35:33 | anisoctl | ANISOCTL |  |
| 32:23 | maxlod | CLAMP |  |
| 22:13 | minlod | CLAMP |  |
| 12:0 | dadjust | DADJUST |  |

### SAMPLER_WORD1 (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 63 | cemedge_dontfilter | bool |  |
| 61:24 | texaddr_plane3 | address | address >> 2 |
| 23:0 | texaddr_plane2_hi | address | address >> 16 |

## `rogue/pbestate.xml` (prefix PBESTATE)

Enumerations:

| Enum | Values |
|------|--------|
| COMP_IADDR_TYPE | INDIRECT_1TILE=0, INDIRECT_4TILE=1 |
| COMPRESS_SIZE | BLOCK_8X8=0, BLOCK_16X4=1 |
| COMPRESS_SIZE_EXT | BLOCK_8X8_16X4=0, BLOCK_32X2_RSRVD=1 |
| COMPRESSION | DISABLED=0, ENABLED=1 |
| LOSSY | DISABLED=0, ENABLED=1 |
| MEMLAYOUT | LINEAR=0, TWIDDLE_2D=1, TWIDDLE_3D=2, TILED=3 |
| PACKMODE | U8U8U8U8=0x0, S8S8S8S8=0x1, X8U8S8S8=0x2, X8S8S8U8=0x3, A1R5G5B5=0x4, R5G5B5A1=0x5, A4R4G4B4=0x6, A8R3G3B2=0x7, U16U16U16U16=0x8, S16S16S16S16=0x9, F16F16F16F16=0xa, U32U32U32U32=0xb, S32S32S32S32=0xc, F32F32F32F32=0xd, A2R10B10G10=0xe, R10B10G10A2=0xf, A2F10F10F10=0x10, F10F10F10A2=0x11, U8U8U8=0x12, S8S8S8=0x13, R5G6B5=0x14, R5SG5SB6=0x15, B6G5SR5S=0x16, U16U16U16=0x17, S16S16S16=0x18, F16F16F16=0x19, U32U32U32=0x1a, S32S32S32=0x1b, F11F11F10=0x1c, F10F11F11=0x1d, SE9995=0x1e, F32F32F32=0x1f, X24U8F32=0x20, X24X8F32=0x21, X24G8X32=0x22, U8U8=0x23, S8S8=0x24, U16U16=0x25, S16S16=0x26, F16F16=0x27, U32U32=0x28, S32S32=0x29, F32F32=0x2a, U24ST8=0x2b, ST8U24=0x2c, X8U24=0x2d, U8X24=0x2e, U8=0x2f, S8=0x30, U16=0x31, S16=0x32, F16=0x33, U32=0x34, S32=0x35, F32=0x36, PBYTE=0x37, PWORD=0x38, ARGBV16_XR10=0x39, A2_XRBIAS_U10U10U10=0x3a, YUV=0x3b, U10U10U10_XRBIAS_A2=0x3c, INVALID=0xFFFFFFFF |
| PAIR_TILES | DISABLED=0, ENABLED=1 |
| ROTATION_TYPE | 0_DEG=0, 90_DEG=1, 180_DEG=2, 270_DEG=3 |
| SIZE | 1_PIXEL=0, 2_PIXEL=1, 4_PIXEL=2, 8_PIXEL=3, 16_PIXEL=4, 32_PIXEL=5, 64_PIXEL=6, 128_PIXEL=7, 256_PIXEL=8, 512_PIXEL=9, 1K_PIXEL=10, 2K_PIXEL=11, 4K_PIXEL=12, 8K_PIXEL=13, 16K_PIXEL=14 |
| SOURCE_FORMAT | F16_PER_CHANNEL=0, 8_PER_CHANNEL=1 |
| SOURCE_POS | START_BIT0=0, START_BIT32=1, START_BIT64=2, START_BIT96=3 |
| SWIZ | SOURCE_CHAN0=0, SOURCE_CHAN1=1, SOURCE_CHAN2=2, SOURCE_CHAN3=3, ONE=4, ZERO=5 |
| TFBC_LOSSY | LOSSLESS=0, LOSSY75=1, LOSSY50=2, LOSSY25=3 |
| TWOCOMP_GAMMA | GAMMA_BOTTOM_CHANNEL=0, GAMMA_BOTH_CHANNELS=1 |
| Y_FLIP | DISABLED=0, ENABLED=1 |
| YUV_DOWNSCALE | NO_DOWNSCALING=0, ONE_SAMPLE_LEFT=1, EMPTY=2, TWO_SAMPLES=3, FOUR_SAMPLES=4, ONE_SAMPLE_RIGHT=5 |
| YUV_PMODE | UV8_420_2PLANE=0, U8_420_3PLANE=1, V8_420_3PLANE=2, YUV8_422_1PLANE=3, UV8_422_2PLANE=4, UV8_444_2PLANE=5, Y8_23PLANE=6, U8_444_3PLANE=7, V8_444_3PLANE=8, YUV10_444_1PLANE=9, RESERVED_YUV1=10, RESERVED_YUV2=11, YUV10_422_1PLANE=12, UV10_420_2PLANE=13, Y10_23PLANE=14, UV16_420_2PLANE=15, UV16_422_2PLANE=16, UV16_444_2PLANE=17, Y16_23PLANE=18, U16_444_3PLANE=19, V16_444_3PLANE=20 |

### STATE_WORD0 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:0 | address_low | address | address >> 2 |

### STATE_WORD1 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 28 | source_pos_offset_128 | bool | only if 8_OUTPUT_REGISTERS |
| 27:23 | yuv_pmode | YUV_PMODE |  |
| 22:20 | yuv_downscale | YUV_DOWNSCALE |  |
| 19 | source_format | SOURCE_FORMAT |  |
| 18:16 | mrt_index | uint |  |
| 15:14 | source_pos | SOURCE_POS |  |
| 13 | norm | bool |  |
| 12:7 | packmode | PACKMODE |  |
| 6 | emptytile | bool |  |
| 5:0 | address_high | address | address >> 34 |

### REG_WORD0 (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 63:62 | tfbc_lossy | TFBC_LOSSY | LOSSY37_75_TFBC_LOSSY_37_PERCENT_ENABLED=1; only if TFBC |
| 62 | lossy | LOSSY | only if not TFBC |
| 61 | compress_size_ext | COMPRESS_SIZE_EXT |  |
| 60 | comp_iaddr_mode | COMP_IADDR_TYPE |  |
| 59 | comp_cor_enable | bool |  |
| 58 | dither | bool |  |
| 57 | tilerelative | bool |  |
| 56 | downscale | bool |  |
| 55:52 | size_z | SIZE |  |
| 51:50 | rotation | ROTATION_TYPE |  |
| 49:34 | linestride | uint | UNIT_SIZE=2 |
| 33:32 | memlayout | MEMLAYOUT |  |
| 31:29 | swiz_chan3 | SWIZ |  |
| 28:26 | swiz_chan2 | SWIZ |  |
| 25:23 | swiz_chan1 | SWIZ |  |
| 22:20 | swiz_chan0 | SWIZ |  |
| 19:6 | minclip_x | uint |  |
| 5 | twocomp_gamma | TWOCOMP_GAMMA |  |
| 4 | gamma | bool |  |
| 3 | compression | COMPRESSION |  |
| 2 | compress_size | COMPRESS_SIZE |  |
| 1 | comp_indirect_table | bool |  |
| 0 | y_flip | Y_FLIP |  |

### REG_WORD1 (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 63:60 | size_x | SIZE |  |
| 59:46 | minclip_y | uint |  |
| 45:32 | maxclip_x | uint |  |
| 31:28 | size_y | SIZE |  |
| 27:14 | zslice | uint |  |
| 13:0 | maxclip_y | uint |  |

### REG_WORD2 (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 46 | pair_tiles | PAIR_TILES | SHIFT=46; only if PAIRED_TILES |
| 45:32 | surface_y_size | uint |  |
| 31:0 | sw_bytemask | uint |  |

## `rogue/cr.xml` (prefix CR)

Constants:

| Name | Value |
|------|------:|
| PM_VHEAP_TABLE_SIZE | 0x180 |

Enumerations:

| Enum | Values |
|------|--------|
| CDM_ITEM_MODE | FORCE_LINEAR=0, 2D_MORTON=1, 3D_MORTON=2 |
| COMP_IADDR_TYPE | INDIRECT_1TILE=0, INDIRECT_4TILE=1 |
| COMPRESS_SIZE | BLOCK_8X8=0, BLOCK_16X4=1 |
| DIR_TYPE | TL2BR=0, TR2BL=1, BL2TR=2, BR2TL=3 |
| ISP_AA_MODE_TYPE | AA_NONE=0, AA_2X=1, AA_4X=2, AA_8X=3 |
| ISP_RENDER_MODE_TYPE | NORM=0, FAST_2D=2, FAST_SCALE=3 |
| MEMLAYOUT | LINEAR=0, TWIDDLE_2D=1, TWIDDLE_3D=2, TILED=3 |
| PIPE_NUM | PIPE_ONE=0, PIPE_TWO=1, PIPE_THREE=2, PIPE_FOUR=3, PIPE_FIVE=4, PIPE_SIX=5, PIPE_SEVEN=6, PIPE_EIGHT=7, PIPE_NINE=8, PIPE_TEN=9, PIPE_ELEVEN=10, PIPE_TWELVE=11, PIPE_THIRTEEN=12, PIPE_FOURTEEN=13, PIPE_FIFTEEN=14, PIPE_SIXTEEN=15 |
| PIXEL_WIDTH | 2REGISTERS=0, 4REGISTERS=1, 8REGISTERS=2, 1REGISTER=3 |
| ROTATION_TYPE | 0_DEG=0, 90_DEG=1, 180_DEG=2, 270_DEG=3 |
| SIZE | 1_PIXEL=0, 2_PIXEL=1, 4_PIXEL=2, 8_PIXEL=3, 16_PIXEL=4, 32_PIXEL=5, 64_PIXEL=6, 128_PIXEL=7, 256_PIXEL=8, 512_PIXEL=9, 1K_PIXEL=10, 2K_PIXEL=11, 4K_PIXEL=12, 8K_PIXEL=13, 16K_PIXEL=14 |
| SWIZ | SOURCE_CHAN0=0, SOURCE_CHAN1=1, SOURCE_CHAN2=2, SOURCE_CHAN3=3, ONE=4, ZERO=5 |
| TFBC_LOSSY | LOSSLESS=0, LOSSY_75=1, LOSSY_50=2, LOSSY_25=3 |
| TWOCOMP_GAMMA | GAMMA_BOTTOM_CHANNEL=0, GAMMA_BOTH_CHANNELS=1 |
| ZLS_FORMAT_TYPE | F32Z=0, 24BITINT=1, 16BITINT=2, F64Z=3 |

### PM_MTILE_ARRAY (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 39:4 | base_addr | address | address >> 4 |

### PM_VHEAP_TABLE (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 39:4 | base_addr | address | address >> 4 |

### PM_MLIST0_BASE (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 39:4 | addr | address | address >> 4 |

### VDM_CTRL_STREAM_BASE (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 39:2 | addr | address | address >> 2 |

### VDM_CALL_STACK_POINTER (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 39:3 | addr | address | address >> 3 |

### VDM_CONTEXT_STATE_BASE (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 39:4 | addr | address | address >> 4 |

### VDM_CONTEXT_STORE_TASK0 (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 63:32 | pds_state1 | uint |  |
| 31:0 | pds_state0 | uint |  |

### VDM_CONTEXT_STORE_TASK1 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:0 | pds_state2 | uint |  |

### VDM_CONTEXT_STORE_TASK2 (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 63:32 | stream_out2 | uint |  |
| 31:0 | stream_out1 | uint |  |

### VDM_CONTEXT_RESUME_TASK0 (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 63:32 | pds_state1 | uint |  |
| 31:0 | pds_state0 | uint |  |

### VDM_CONTEXT_RESUME_TASK1 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:0 | pds_state2 | uint |  |

### VDM_CONTEXT_RESUME_TASK2 (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 63:32 | stream_out2 | uint |  |
| 31:0 | stream_out1 | uint |  |

### CDM_CONTEXT_STATE_BASE (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 39:4 | addr | address | address >> 4 |

### CDM_CONTEXT_PDS0 (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 63:36 | data_addr | address | address >> 4 |
| 31:4 | code_addr | address | address >> 4 |

### CDM_CTRL_STREAM_BASE (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 39:2 | addr | address | address >> 2 |

### CDM_CONTEXT_PDS1 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 29 | pds_seq_dep | bool |  |
| 28 | usc_seq_dep | bool |  |
| 27 | target | bool |  |
| 26:21 | unified_size | uint |  |
| 20 | common_shared | bool |  |
| 19:11 | common_size | uint | UNIT_SIZE=64 |
| 10:7 | temp_size | uint |  |
| 6:1 | data_size | uint | UNIT_SIZE=16 |
| 0 | fence | bool |  |

### CDM_TERMINATE_PDS (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 63:36 | data_addr | address | address >> 4 |
| 31:4 | code_addr | address | address >> 4 |

### CDM_TERMINATE_PDS1 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 29 | pds_seq_dep | bool |  |
| 28 | usc_seq_dep | bool |  |
| 27 | target | bool |  |
| 26:21 | unified_size | uint |  |
| 20 | common_shared | bool |  |
| 19:11 | common_size | uint |  |
| 10:7 | temp_size | uint |  |
| 6:1 | data_size | uint |  |
| 0 | fence | bool |  |

### CDM_CONTEXT_LOAD_PDS0 (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 63:36 | data_addr | address | address >> 4 |
| 31:4 | code_addr | address | address >> 4 |

### COMPUTE_CLUSTER (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:0 | mask | uint |  |

### CDM_ITEM (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 1:0 | mode | CDM_ITEM_MODE |  |

### PDS_CTRL (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 55 | sm_overlap_enable | bool |  |
| 31:24 | roguexe_max_num_cdm_tasks | uint | only if ROGUEXE and COMPUTE |
| 23:16 | roguexe_max_num_pdm_tasks | uint | only if ROGUEXE and NUM_RASTER_PIPES > 0 |
| 15:8 | roguexe_max_num_vdm_tasks | uint | only if ROGUEXE and NUM_TA > 0 |
| 30:24 | max_num_cdm_tasks | uint | only if not ROGUEXE and COMPUTE |
| 22:16 | max_num_pdm_tasks | uint | only if not ROGUEXE |
| 14:8 | max_num_vdm_tasks | uint | only if not ROGUEXE |

### EVENT_PIXEL_PDS_CODE (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:4 | addr | address | address >> 4 |

### EVENT_PIXEL_PDS_DATA (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:4 | addr | address | address >> 4 |

### EVENT_PIXEL_PDS_INFO (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 14:9 | usc_sr_size | uint | UNIT_SIZE=16 |
| 8:5 | temp_stride | uint | UNIT_SIZE=4 |
| 4:0 | const_size | uint | UNIT_SIZE=4 |

### PDS_BGRND0_BASE (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 63:36 | texunicode_addr | address | address >> 4 |
| 31:4 | shader_addr | address | address >> 4 |

### PDS_BGRND1_BASE (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 63:36 | texturedata_addr | address | address >> 4 |
| 31:4 | varying_addr | address | address >> 4 |

### PDS_BGRND2_BASE (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:4 | uniformdata_addr | address | address >> 4 |

### PDS_BGRND3_SIZEINFO (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 63:55 | usc_sharedsize | uint | UNIT_SIZE=16 |
| 45:32 | pds_batchnum | uint |  |
| 31:23 | pds_uniformsize | uint | UNIT_SIZE=4 |
| 22:16 | pds_texturestatesize | uint | UNIT_SIZE=4 |
| 15:10 | pds_varyingsize | uint | UNIT_SIZE=4 |
| 9:4 | usc_varyingsize | uint | UNIT_SIZE=16 |
| 3:0 | pds_tempsize | uint | UNIT_SIZE=4 |

### TE_AA (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 3 | y2 | bool | only if SIMPLE_INTERNAL_PARAMETER_FORMAT && ISP_SAMPLES_PER_PIXEL > 2 |
| 2 | y | bool |  |
| 1 | x | bool |  |
| 0 | x2 | bool |  |

### TE_MTILE1 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 26:18 | x1 | uint |  |
| 17:9 | x2 | uint |  |
| 8:0 | x3 | uint |  |

### TE_MTILE2 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 26:18 | y1 | uint |  |
| 17:9 | y2 | uint |  |
| 8:0 | y3 | uint |  |

### TE_SCREEN (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 20:12 | ymax | uint |  |
| 8:0 | xmax | uint |  |

### TE_PSG (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 22 | force_protect | uint | only if ROGUEXE and TILE_REGION_PROTECTION |
| 21 | cs_size | uint | only if ROGUEXE |
| 20 | enable_pwr_gate_state | bool | only if ROGUEXE |
| 19 | enable_context_state_restore | bool |  |
| 18 | zonlyrender | bool |  |
| 17 | completeonterminate | bool |  |
| 14 | cache_bypass | bool |  |
| 13 | forcenewstate | bool |  |
| 10:0 | region_stride | uint | UNIT_SIZE=4096 |

### TE_PSGREGION_ADDR (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 33:6 | base | address | address >> 6 |

### TE_TPC_ADDR (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 33:6 | base | address | address >> 6 |

### PPP_MULTISAMPLECTL (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 63:60 | msaa_y7 | uint | only if MAX_MULTISAMPLE == 8 |
| 59:56 | msaa_x7 | uint | only if MAX_MULTISAMPLE == 8 |
| 55:52 | msaa_y6 | uint | only if MAX_MULTISAMPLE == 8 |
| 51:48 | msaa_x6 | uint | only if MAX_MULTISAMPLE == 8 |
| 47:44 | msaa_y5 | uint | only if MAX_MULTISAMPLE == 8 |
| 43:40 | msaa_x5 | uint | only if MAX_MULTISAMPLE == 8 |
| 39:36 | msaa_y4 | uint | only if MAX_MULTISAMPLE == 8 |
| 35:32 | msaa_x4 | uint | only if MAX_MULTISAMPLE == 8 |
| 31:28 | msaa_y3 | uint |  |
| 27:24 | msaa_x3 | uint |  |
| 23:20 | msaa_y2 | uint |  |
| 19:16 | msaa_x2 | uint |  |
| 15:12 | msaa_y1 | uint |  |
| 11:8 | msaa_x1 | uint |  |
| 7:4 | msaa_y0 | uint |  |
| 3:0 | msaa_x0 | uint |  |

### PPP_CTRL (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 12 | vpt_scissor | bool |  |
| 11 | flush_mode | uint |  |
| 10 | bfcull_restrict_clip | bool |  |
| 9 | fixed_point_format | uint |  |
| 8 | default_point_size | bool |  |
| 7 | bfcull1_disable | bool |  |
| 6 | bfcull2_disable | bool |  |
| 5 | fccull_disable | bool |  |
| 4 | oscull_disable | bool |  |
| 2 | socull_disable | bool |  |
| 1 | wclampen | bool |  |
| 0 | opengl | bool |  |

### PPP_SCREEN (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 30:16 | pixymax | uint |  |
| 14:0 | pixxmax | uint |  |

### TA_RTC_ADDR (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 33:6 | base | address | address >> 6 |

### TA_CONTEXT_STATE_BASE (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 39:4 | addr | address | address >> 4 |

### ISP_RENDER (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 5 | disable_eomt | bool |  |
| 4 | resume | bool |  |
| 3:2 | dir_type | DIR_TYPE |  |
| 1:0 | mode_type | ISP_RENDER_MODE_TYPE |  |

### ISP_RENDER_ORIGIN (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 25:16 | x | uint |  |
| 9:0 | y | uint |  |

### ISP_MTILE_BASE (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 39:2 | addr | address | address >> 2 |

### ISP_MTILE_SIZE (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 25:16 | x | uint |  |
| 9:0 | y | uint |  |

### ISP_RGN (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 23:0 | size | uint | UNIT_SIZE=4 |

### ISP_RGN_SIPF (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 28:24 | cs_size_ipf_creq_pf | uint | MAX=31; only if IPF_CREQ_PF |
| 23:0 | size | uint | UNIT_SIZE=1 |

### ISP_BGOBJDEPTH (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:0 | value | uint |  |

### ISP_BGOBJVALS (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 9 | enablebgtag | bool |  |
| 8 | mask | bool |  |
| 7:0 | stencil | uint |  |

### ISP_AA (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 1:0 | mode | ISP_AA_MODE_TYPE | default AA_NONE |

### ISP_CTL (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31 | skip_init_hdrs | bool | only if GPU_MULTICORE_SUPPORT && SIMPLE_INTERNAL_PARAMETER_FORMAT |
| 30 | line_style | bool | only if WIDELINES_AS_RECTANGLES |
| 29 | line_style_pix | bool | only if WIDELINES_AS_RECTANGLES |
| 28 | pair_tiles_vert | bool | only if PAIRED_TILES |
| 27 | pair_tiles | bool | only if PAIRED_TILES |
| 22:21 | num_tiles_per_usc | uint | only if !ROGUE_XE |
| 20 | dbias_is_int | bool |  |
| 19 | overlap_check_mode | bool |  |
| 18 | pt_upfront_depth_disable | bool |  |
| 17 | process_empty_tiles | bool |  |
| 16 | sample_pos | bool |  |
| 15:12 | pipe_enable | PIPE_NUM |  |
| 9:4 | valid_id | uint |  |
| 3:0 | upass_start | uint | SIZE_MAX=15 |

### ISP_ZLSCTL (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 57:48 | zlsextent_y_s | uint |  |
| 47:38 | zlsextent_x_s | uint |  |
| 37 | stencil_extent_enable | bool |  |
| 36:27 | zlsextent_y_z | uint |  |
| 26:25 | zstoreformat | ZLS_FORMAT_TYPE |  |
| 24:23 | zloadformat | ZLS_FORMAT_TYPE |  |
| 22 | fb_storeen | bool |  |
| 21 | fb_loaden | bool |  |
| 20 | mstoreen | bool | only if !ROGUE_XE |
| 19 | zstoreen | bool |  |
| 18 | sstoreen | bool |  |
| 17 | storetwiddled | bool |  |
| 16 | mloaden | bool | only if !ROGUE_XE |
| 15 | zloaden | bool |  |
| 14 | sloaden | bool |  |
| 13 | loadtwiddled | bool |  |
| 12:3 | zlsextent_x_z | uint |  |
| 2 | forcezstore | bool |  |
| 1 | forcezload | bool |  |
| 0 | zonlyrender | bool |  |

### ISP_ZLOAD_BASE (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 39:4 | addr | address | address >> 4 |

### ISP_STENCIL_LOAD_BASE (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 39:4 | addr | address | address >> 4 |
| 0 | enable | bool |  |

### ISP_SCISSOR_BASE (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 39:2 | addr | address | address >> 2 |

### ISP_DBIAS_BASE (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 39:2 | addr | address | address >> 2 |

### ISP_OCLQRY_BASE (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 39:4 | addr | address | address >> 4 |

### ISP_ZLS_PIXELS (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 29:15 | y | uint |  |
| 14:0 | x | uint |  |

### PBE_WORD0_MRT0 (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 63:62 | tfbc_lossy | TFBC_LOSSY | only if TFBC |
| 63 | x_rsrvd | bool | only if not TFBC |
| 60 | pair_tiles | uint | only if TFBC |
| 59 | x_rsrvd2 | bool | only if TFBC |
| 60 | comp_iaddr_mode | COMP_IADDR_TYPE | only if not TFBC |
| 59 | comp_cor_enable | bool | only if not TFBC |
| 58 | dither | bool |  |
| 57 | tilerelative | bool |  |
| 56 | downscale | bool |  |
| 55:52 | size_z | SIZE |  |
| 51:50 | rotation | ROTATION_TYPE |  |
| 49:34 | linestride | uint | ALIGNMENT=2 |
| 33:32 | memlayout | MEMLAYOUT |  |
| 31:29 | swiz_chan3 | SWIZ |  |
| 28:26 | swiz_chan2 | SWIZ |  |
| 25:23 | swiz_chan1 | SWIZ |  |
| 22:20 | swiz_chan0 | SWIZ |  |
| 19:6 | minclip_x | uint |  |
| 5 | twocomp_gamma | TWOCOMP_GAMMA |  |
| 4 | gamma | bool |  |
| 3 | compression | bool |  |
| 2 | compress_size | COMPRESS_SIZE |  |
| 1 | comp_indirect_table | bool |  |
| 0 | y_flip | bool | only if PBE_YFLIP |

### FRAG_SCREEN (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 30:16 | ymax | uint |  |
| 14:0 | xmax | uint |  |

### TPU (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 8 | mcu_pds_l0_off | bool | only if PDSL0SIZE > 0 |
| 7 | tag_cem_64_face_packing | bool | only if TPU_CEM_DATAMASTER_GLOBAL_REGISTERS |
| 6 | tag_enable_mmu_prefetch | bool |  |
| 5 | tag_cem_4k_face_packing | bool |  |
| 4 | madd_config_l0off | bool |  |
| 3 | tag_cem_face_packing | bool |  |
| 2 | tag_cemedge_dontfilter | bool |  |
| 1 | tag_cemgrad_dontnegate | bool | only if TPU_CEM_USG_NORMALISATION |
| 0 | madd_config_dxt35_transovr | bool |  |

### TPU_BORDER_COLOUR_TABLE_PDM (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 37:0 | border_colour_table_address | address | address >> 2 |

### TPU_BORDER_COLOUR_TABLE_VDM (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 37:0 | border_colour_table_address | address | address >> 2 |

### TPU_BORDER_COLOUR_TABLE_CDM (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 37:0 | border_colour_table_address | address | address >> 2 |

### TPU_TAG_CDM_CTRL (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 3 | af_ratio_truncate_to_integer | bool |  |
| 2 | af_ratio_truncate_to_half | bool |  |
| 1 | af_filtering_mode | bool |  |
| 0 | yuv_cam_invalidate | bool |  |

### USC_PIXEL_OUTPUT_CTRL (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 20:3 | partition_mask | uint |  |
| 2 | enable_4th_partition | bool |  |
| 1:0 | width | PIXEL_WIDTH |  |

### USC_CLEAR_REGISTER (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:0 | val | uint |  |

### FB_CDC_ZLS (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 42 | fbc_iaddr_mode | bool | only if !ROGUEXE |
| 41 | fbdc_iaddr_mode | bool | only if !ROGUEXE |
| 40:34 | fbdc_stencil_fmt | uint | only if !ROGUEXE || (ROGUEXE && FB_CDC_V4) |
| 33:27 | fbdc_depth_fmt | uint | only if !ROGUEXE || (ROGUEXE && FB_CDC_V4) |
| 26:4 | fbc_num_tiles | uint |  |
| 1 | fbc_iaddr | bool |  |
| 0 | fbdc_iaddr | bool |  |

## `rogue/kmd_stream.xml` (prefix KMD_STREAM)

Constants:

| Name | Value |
|------|------:|
| EXTHDR_DATA_MASK | 0xFFFFFFF |
| USC_CLEAR_REGISTER_COUNT | 8 |

Enumerations:

| Enum | Values |
|------|--------|
| EXTHDR_TYPE_COMPUTE | 0=0 |
| EXTHDR_TYPE_FRAG | 0=0 |
| EXTHDR_TYPE_GEOM | 0=0 |
| PIXEL_PHANTOM_STATE | DISABLED=0x0, ENABLED=0xF |

### EXTHDR_COMPUTE0 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:29 | type | EXTHDR_TYPE_COMPUTE | default 0 |
| 28 | continuation | bool |  |
| 0 | has_brn49927 | bool |  |

### EXTHDR_FRAG0 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:29 | type | EXTHDR_TYPE_FRAG | default 0 |
| 28 | continuation | bool |  |
| 1 | has_brn49927 | bool |  |
| 0 | has_brn47217 | bool |  |

### EXTHDR_GEOM0 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:29 | type | EXTHDR_TYPE_GEOM | default 0 |
| 28 | continuation | bool |  |
| 0 | has_brn49927 | bool |  |

### HDR (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:0 | length | uint |  |

### PIXEL_PHANTOM (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 7:4 | phantom_1 | PIXEL_PHANTOM_STATE |  |
| 3:0 | phantom_0 | PIXEL_PHANTOM_STATE |  |

### VIEW_IDX (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 7:0 | idx | uint |  |

### stream CMD_COMPUTE (up to 18 dwords, fields packed in order)

| Field | Size (bits) | Type | Present when |
|-------|------------:|------|--------------|
| tpu_border_colour_table | 64 | uint | always |
| cdm_cb_queue | 64 | uint | PVR_FEATURE_CDM_USER_MODE_QUEUE |
| cbm_cb_base | 64 | address | PVR_FEATURE_CDM_USER_MODE_QUEUE |
| cdm_cb | 64 | uint | PVR_FEATURE_CDM_USER_MODE_QUEUE |
| cdm_ctrl_stream_base | 64 | address | PVR_FEATURE_CDM_USER_MODE_QUEUE |
| cdm_context_state_base_addr | 64 | address | always |
| cdm_resume_pds1 | 32 | uint | always |
| cdm_item | 32 | uint | PVR_FEATURE_COMPUTE_MORTON_CAPABLE |
| compute_cluster | 32 | uint | PVR_FEATURE_CLUSTER_GROUPING |
| tpu_tag_cdm_ctrl | 32 | uint | PVR_FEATURE_TPU_DM_GLOBAL_REGISTERS |
| stream_start_offset | 32 | uint | PVR_FEATURE_CDM_USER_MODE_QUEUE |
| execute_count | 32 | uint | PVR_FEATURE_GPU_MULTICORE_SUPPORT |

### stream CMD_COMPUTE_EXT_BRN49927 (up to 1 dwords, fields packed in order)

| Field | Size (bits) | Type | Present when |
|-------|------------:|------|--------------|
| tpu | 32 | uint | always |

### stream CMD_FRAG (up to 100 dwords, fields packed in order)

| Field | Size (bits) | Type | Present when |
|-------|------------:|------|--------------|
| isp_scissor_base | 64 | address | always |
| isp_dbias_base | 64 | address | always |
| isp_oclqry_base | 64 | address | always |
| isp_zlsctl | 64 | address | always |
| isp_zload_store_base | 64 | address | always |
| isp_stencil_load_store_base | 64 | address | always |
| fb_cdc_zls | 64 | uint | PVR_FEATURE_REQUIRES_FB_CDC_ZLS_SETUP |
| pbe_word | 1536 | uint_array | always |
| tpu_border_colour_table | 64 | uint | always |
| pds_bgnd | 192 | uint_array | always |
| pds_pr_bgnd | 192 | uint_array | always |
| usc_clear_register | 256 | uint_array | always |
| usc_pixel_output_ctrl | 32 | uint | always |
| isp_bgobjdepth | 32 | uint | always |
| isp_bgobjvals | 32 | uint | always |
| isp_aa | 32 | uint | always |
| isp_xtp_pipe_enable | 32 | uint | PVR_FEATURE_S7_TOP_INFRASTRUCTURE |
| isp_ctl | 32 | uint | always |
| event_pixel_pds_info | 32 | uint | always |
| pixel_phantom | 32 | uint | PVR_FEATURE_CLUSTER_GROUPING |
| view_idx | 32 | uint | always |
| event_pixel_pds_data | 32 | uint | always |
| isp_oclqry_stride | 32 | uint | PVR_FEATURE_GPU_MULTICORE_SUPPORT |
| isp_zls_pixels | 32 | uint | PVR_FEATURE_ZLS_SUBTILE |
| rgx_cr_blackpearl_fix | 32 | uint | PVR_FEATURE_ISP_ZLS_D24_S8_PACKING_OGL_MODE |
| zls_stride | 32 | uint | always |
| sls_stride | 32 | uint | always |
| execute_count | 32 | uint | PVR_FEATURE_GPU_MULTICORE_SUPPORT |

### stream CMD_FRAG_EXT_BRN47217 (up to 1 dwords, fields packed in order)

| Field | Size (bits) | Type | Present when |
|-------|------------:|------|--------------|
| isp_oclqry_stride | 32 | uint | always |

### stream CMD_FRAG_EXT_BRN49927 (up to 1 dwords, fields packed in order)

| Field | Size (bits) | Type | Present when |
|-------|------------:|------|--------------|
| tpu | 32 | uint | always |

### stream CMD_GEOM (up to 13 dwords, fields packed in order)

| Field | Size (bits) | Type | Present when |
|-------|------------:|------|--------------|
| vdm_ctrl_stream_base | 64 | address | always |
| tpu_border_colour_table | 64 | uint | always |
| vdm_draw_indirect0 | 64 | uint | PVR_FEATURE_VDM_DRAWINDIRECT |
| vdm_draw_indirect1 | 32 | uint | PVR_FEATURE_VDM_DRAWINDIRECT |
| ppp_ctrl | 32 | uint | always |
| te_psg | 32 | uint | always |
| vdm_context_resume_task0_size | 32 | uint | always |
| vdm_context_resume_task3_size | 32 | uint | PVR_FEATURE_VDM_OBJECT_LEVEL_LLS |
| view_idx | 32 | uint | always |
| pds_coeff_free_prog | 32 | uint | PVR_FEATURE_TESSELLATION |

### stream CMD_GEOM_EXT_BRN49927 (up to 1 dwords, fields packed in order)

| Field | Size (bits) | Type | Present when |
|-------|------------:|------|--------------|
| tpu | 32 | uint | always |

### stream CMD_TRANSFER (up to 43 dwords, fields packed in order)

| Field | Size (bits) | Type | Present when |
|-------|------------:|------|--------------|
| pds_bgnd0_base | 64 | address | always |
| pds_bgnd1_base | 64 | address | always |
| pds_bgnd3_sizeinfo | 64 | uint | always |
| isp_mtile_base | 64 | address | always |
| pbr_wordx_mrty | 576 | uint_array | always |
| isp_bgobjvals | 32 | uint | always |
| usc_pixel_output_ctrl | 32 | uint | always |
| usc_clear_register0 | 32 | uint | always |
| usc_clear_register1 | 32 | uint | always |
| usc_clear_register2 | 32 | uint | always |
| usc_clear_register3 | 32 | uint | always |
| isp_mtile_size | 32 | uint | always |
| isp_render_origin | 32 | uint | always |
| isp_ctl | 32 | uint | always |
| isp_aa | 32 | uint | always |
| event_pixel_pds_info | 32 | uint | always |
| event_pixel_pds_code | 32 | uint | always |
| event_pixel_pds_data | 32 | uint | always |
| isp_render | 32 | uint | always |
| isp_rgn | 32 | uint | always |
| isp_xtp_pipe_enable | 32 | uint | PVR_FEATURE_S7_TOP_INFRASTRUCTURE |
| frag_screen | 32 | uint | PVR_FEATURE_GPU_MULTICORE_SUPPORT |

### stream STATIC_COMPUTE_CONTEXT_STATE (up to 14 dwords, fields packed in order)

| Field | Size (bits) | Type | Present when |
|-------|------------:|------|--------------|
| cdm_reg_context_pds0 | 64 | uint | always |
| cdm_reg_context_pds1 | 64 | uint | always |
| cdm_reg_terminate_pds0 | 64 | uint | always |
| cdm_reg_terminate_pds1 | 64 | uint | always |
| cdm_reg_resume_pds0 | 64 | uint | always |
| cdm_reg_context_pds0_b | 64 | uint | always |
| cdm_reg_resume_pds0_b | 64 | uint | always |

### stream STATIC_RENDER_CONTEXT_STATE (up to 46 dwords, fields packed in order)

| Field | Size (bits) | Type | Present when |
|-------|------------:|------|--------------|
| geom_reg_vdm_context_state_base_addr | 64 | address | always |
| geom_reg_vdm_context_state_resume_addr | 64 | address | always |
| geom_reg_ta_context_state_base_addr | 64 | address | always |
| geom_state0_geom_reg_vdm_context_store_task0 | 64 | uint | always |
| geom_state0_geom_reg_vdm_context_store_task1 | 64 | uint | always |
| geom_state0_geom_reg_vdm_context_store_task2 | 64 | uint | always |
| geom_state0_geom_reg_vdm_context_store_task3 | 64 | uint | always |
| geom_state0_geom_reg_vdm_context_store_task4 | 64 | uint | always |
| geom_state0_geom_reg_vdm_context_resume_task0 | 64 | uint | always |
| geom_state0_geom_reg_vdm_context_resume_task1 | 64 | uint | always |
| geom_state0_geom_reg_vdm_context_resume_task2 | 64 | uint | always |
| geom_state0_geom_reg_vdm_context_resume_task3 | 64 | uint | always |
| geom_state0_geom_reg_vdm_context_resume_task4 | 64 | uint | always |
| geom_state1_geom_reg_vdm_context_store_task0 | 64 | uint | always |
| geom_state1_geom_reg_vdm_context_store_task1 | 64 | uint | always |
| geom_state1_geom_reg_vdm_context_store_task2 | 64 | uint | always |
| geom_state1_geom_reg_vdm_context_store_task3 | 64 | uint | always |
| geom_state1_geom_reg_vdm_context_store_task4 | 64 | uint | always |
| geom_state1_geom_reg_vdm_context_resume_task0 | 64 | uint | always |
| geom_state1_geom_reg_vdm_context_resume_task1 | 64 | uint | always |
| geom_state1_geom_reg_vdm_context_resume_task2 | 64 | uint | always |
| geom_state1_geom_reg_vdm_context_resume_task3 | 64 | uint | always |
| geom_state1_geom_reg_vdm_context_resume_task4 | 64 | uint | always |

