# PowerVR Rogue: kernel command and context-state streams

Companion to [PowerVrRogue.md](PowerVrRogue.md), section "Kernel-to-user interface". Generated from Linux
`drivers/gpu/drm/imagination/pvr_stream_defs.c` (Linux 7.4-rc7, commit 21eda3ea) with member offsets measured by
compiling the firmware-interface headers. User space does not hand the kernel firmware structures directly: it
passes a packed byte stream, and the kernel copies each value, in the order listed, into the named member of the
destination firmware structure (all other members stay zero, and the kernel then fills the members it owns, such
as flags, the frame number and the HWRT address).

Stream layout:

- `u32 main_stream_len` (bytes, counted from the start of the stream, including these two words), `u32 padding`
  (must be 0). `main_stream_len` must be at least 8 and at most the total stream size.
- Main stream: the entries of the main table in order. Before each entry the read position is rounded up to the
  entry's natural alignment (4 bytes for a `32` entry, 8 for a `64` entry, 8 for an `array` entry; the extension
  headers are 4-byte aligned), so user space must insert the same zero padding. An entry whose condition is false
  for this core is absent from the stream (not zero-filled). Each entry must fit inside `main_stream_len`; an
  entry whose destination offset lies beyond the destination structure is rejected.
- Optional extension part: if bytes remain in the stream after the last main entry (the extension part starts at
  that position, not at `main_stream_len`), they are a sequence of `u32` extension headers.
  Header bits 31:29 = header type (index into the command's extension-header list), bit 28 = another header
  follows, bits 27:0 = data bits. Each set data bit must be in the header's valid mask; for each extension
  stream whose bit is set, its entries follow the header immediately. A core with a uAPI quirk that has a
  "must have" bit (see below) must send that bit, or the submission is rejected with EINVAL; a set bit whose uAPI
  quirk the core does not have is also rejected. With no extension part, the submission is rejected if the core
  has any must-have bit for this command.
- Sizes: `64` = 8 bytes, `32` = 4 bytes, `array` = the whole destination member copied as raw bytes.

Must-have bits: BRN47217 forces FRAG header 0 bit 0; BRN49927 forces GEOM header 0 bit 0, FRAG header 0 bit 1
and COMPUTE header 0 bit 0. Note that in this kernel version the FRAG header-0 valid mask contains only bit 1
(BRN49927), so a stream carrying the BRN47217 bit is rejected as invalid: a core with BRN47217 cannot submit
fragment jobs through this kernel (observed from the definitions; no BVNC the kernel supports has BRN47217).

## GEOM (`pvr_cmd_geom_stream`, destination `struct rogue_fwif_cmd_geom`, 112 bytes)

### Main stream

| # | Destination member | Dest offset | Size | Present when |
|---|--------------------|------------:|------|--------------|
| 0 | regs.vdm_ctrl_stream_base | 0x010 | 64 (8 B) | always |
| 1 | regs.tpu_border_colour_table | 0x018 | 64 (8 B) | always |
| 2 | regs.vdm_draw_indirect0 | 0x020 | 64 (8 B) | vdm_drawindirect |
| 3 | regs.vdm_draw_indirect1 | 0x028 | 32 (4 B) | vdm_drawindirect |
| 4 | regs.ppp_ctrl | 0x02C | 32 (4 B) | always |
| 5 | regs.te_psg | 0x030 | 32 (4 B) | always |
| 6 | regs.vdm_context_resume_task0_size | 0x038 | 32 (4 B) | always |
| 7 | regs.vdm_context_resume_task3_size | 0x03C | 32 (4 B) | vdm_object_level_lls |
| 8 | regs.view_idx | 0x044 | 32 (4 B) | always |
| 9 | regs.pds_coeff_free_prog | 0x048 | 32 (4 B) | tessellation |

### Extension header type 0 (valid mask `PVR_STREAM_EXTHDR_GEOM0_VALID`)

Header bit `PVR_STREAM_EXTHDR_GEOM0_BRN49927` (uAPI quirk BRN49927):

| # | Destination member | Dest offset | Size | Present when |
|---|--------------------|------------:|------|--------------|
| 0 | regs.tpu | 0x034 | 32 (4 B) | always |

## FRAG (`pvr_cmd_frag_stream`, destination `struct rogue_fwif_cmd_frag`, 480 bytes)

### Main stream

| # | Destination member | Dest offset | Size | Present when |
|---|--------------------|------------:|------|--------------|
| 0 | regs.isp_scissor_base | 0x070 | 64 (8 B) | always |
| 1 | regs.isp_dbias_base | 0x078 | 64 (8 B) | always |
| 2 | regs.isp_oclqry_base | 0x080 | 64 (8 B) | always |
| 3 | regs.isp_zlsctl | 0x088 | 64 (8 B) | always |
| 4 | regs.isp_zload_store_base | 0x090 | 64 (8 B) | always |
| 5 | regs.isp_stencil_load_store_base | 0x098 | 64 (8 B) | always |
| 6 | regs.fb_cdc_zls | 0x0A0 | 64 (8 B) | requires_fb_cdc_zls_setup |
| 7 | regs.pbe_word | 0x0A8 | array (192 B) | always |
| 8 | regs.tpu_border_colour_table | 0x168 | 64 (8 B) | always |
| 9 | regs.pds_bgnd | 0x170 | array (24 B) | always |
| 10 | regs.pds_pr_bgnd | 0x1A0 | array (24 B) | always |
| 11 | regs.usc_clear_register | 0x014 | array (32 B) | always |
| 12 | regs.usc_pixel_output_ctrl | 0x010 | 32 (4 B) | always |
| 13 | regs.isp_bgobjdepth | 0x034 | 32 (4 B) | always |
| 14 | regs.isp_bgobjvals | 0x038 | 32 (4 B) | always |
| 15 | regs.isp_aa | 0x03C | 32 (4 B) | always |
| 16 | regs.isp_xtp_pipe_enable | 0x040 | 32 (4 B) | s7_top_infrastructure |
| 17 | regs.isp_ctl | 0x044 | 32 (4 B) | always |
| 18 | regs.event_pixel_pds_info | 0x04C | 32 (4 B) | always |
| 19 | regs.pixel_phantom | 0x050 | 32 (4 B) | cluster_grouping |
| 20 | regs.view_idx | 0x054 | 32 (4 B) | always |
| 21 | regs.event_pixel_pds_data | 0x058 | 32 (4 B) | always |
| 22 | regs.isp_oclqry_stride | 0x060 | 32 (4 B) | gpu_multicore_support |
| 23 | regs.isp_zls_pixels | 0x064 | 32 (4 B) | zls_subtile |
| 24 | regs.rgx_cr_blackpearl_fix | 0x068 | 32 (4 B) | isp_zls_d24_s8_packing_ogl_mode |
| 25 | zls_stride | 0x1D4 | 32 (4 B) | always |
| 26 | sls_stride | 0x1D8 | 32 (4 B) | always |
| 27 | execute_count | 0x1DC | 32 (4 B) | gpu_multicore_support |

### Extension header type 0 (valid mask `PVR_STREAM_EXTHDR_FRAG0_VALID`)

Header bit `PVR_STREAM_EXTHDR_FRAG0_BRN47217` (uAPI quirk BRN47217):

| # | Destination member | Dest offset | Size | Present when |
|---|--------------------|------------:|------|--------------|
| 0 | regs.isp_oclqry_stride | 0x060 | 32 (4 B) | always |

Header bit `PVR_STREAM_EXTHDR_FRAG0_BRN49927` (uAPI quirk BRN49927):

| # | Destination member | Dest offset | Size | Present when |
|---|--------------------|------------:|------|--------------|
| 0 | regs.tpu | 0x048 | 32 (4 B) | always |

## COMPUTE (`pvr_cmd_compute_stream`, destination `struct rogue_fwif_cmd_compute`, 96 bytes)

### Main stream

| # | Destination member | Dest offset | Size | Present when |
|---|--------------------|------------:|------|--------------|
| 0 | regs.tpu_border_colour_table | 0x008 | 64 (8 B) | always |
| 1 | regs.cdm_cb_queue | 0x010 | 64 (8 B) | cdm_user_mode_queue |
| 2 | regs.cdm_cb_base | 0x018 | 64 (8 B) | cdm_user_mode_queue |
| 3 | regs.cdm_cb | 0x020 | 64 (8 B) | cdm_user_mode_queue |
| 4 | regs.cdm_ctrl_stream_base | 0x028 | 64 (8 B) | not cdm_user_mode_queue |
| 5 | regs.cdm_context_state_base_addr | 0x030 | 64 (8 B) | always |
| 6 | regs.cdm_resume_pds1 | 0x03C | 32 (4 B) | always |
| 7 | regs.cdm_item | 0x040 | 32 (4 B) | compute_morton_capable |
| 8 | regs.compute_cluster | 0x044 | 32 (4 B) | cluster_grouping |
| 9 | regs.tpu_tag_cdm_ctrl | 0x048 | 32 (4 B) | tpu_dm_global_registers |
| 10 | stream_start_offset | 0x058 | 32 (4 B) | cdm_user_mode_queue |
| 11 | execute_count | 0x05C | 32 (4 B) | gpu_multicore_support |

### Extension header type 0 (valid mask `PVR_STREAM_EXTHDR_COMPUTE0_VALID`)

Header bit `PVR_STREAM_EXTHDR_COMPUTE0_BRN49927` (uAPI quirk BRN49927):

| # | Destination member | Dest offset | Size | Present when |
|---|--------------------|------------:|------|--------------|
| 0 | regs.tpu | 0x038 | 32 (4 B) | always |

## TRANSFER (`pvr_cmd_transfer_stream`, destination `struct rogue_fwif_cmd_transfer`, 192 bytes)

### Main stream

| # | Destination member | Dest offset | Size | Present when |
|---|--------------------|------------:|------|--------------|
| 0 | regs.pds_bgnd0_base | 0x050 | 64 (8 B) | always |
| 1 | regs.pds_bgnd1_base | 0x058 | 64 (8 B) | always |
| 2 | regs.pds_bgnd3_sizeinfo | 0x060 | 64 (8 B) | always |
| 3 | regs.isp_mtile_base | 0x068 | 64 (8 B) | always |
| 4 | regs.pbe_wordx_mrty | 0x070 | array (72 B) | always |
| 5 | regs.isp_bgobjvals | 0x008 | 32 (4 B) | always |
| 6 | regs.usc_pixel_output_ctrl | 0x00C | 32 (4 B) | always |
| 7 | regs.usc_clear_register0 | 0x010 | 32 (4 B) | always |
| 8 | regs.usc_clear_register1 | 0x014 | 32 (4 B) | always |
| 9 | regs.usc_clear_register2 | 0x018 | 32 (4 B) | always |
| 10 | regs.usc_clear_register3 | 0x01C | 32 (4 B) | always |
| 11 | regs.isp_mtile_size | 0x020 | 32 (4 B) | always |
| 12 | regs.isp_render_origin | 0x024 | 32 (4 B) | always |
| 13 | regs.isp_ctl | 0x028 | 32 (4 B) | always |
| 14 | regs.isp_aa | 0x030 | 32 (4 B) | always |
| 15 | regs.event_pixel_pds_info | 0x034 | 32 (4 B) | always |
| 16 | regs.event_pixel_pds_code | 0x038 | 32 (4 B) | always |
| 17 | regs.event_pixel_pds_data | 0x03C | 32 (4 B) | always |
| 18 | regs.isp_render | 0x040 | 32 (4 B) | always |
| 19 | regs.isp_rgn | 0x044 | 32 (4 B) | always |
| 20 | regs.isp_xtp_pipe_enable | 0x02C | 32 (4 B) | s7_top_infrastructure |
| 21 | regs.frag_screen | 0x048 | 32 (4 B) | gpu_multicore_support |

## STATIC_RENDER_CONTEXT (`pvr_static_render_context_state_stream`, destination `struct rogue_fwif_geom_registers_caswitch`, 184 bytes)

### Main stream

| # | Destination member | Dest offset | Size | Present when |
|---|--------------------|------------:|------|--------------|
| 0 | geom_reg_vdm_context_state_base_addr | 0x000 | 64 (8 B) | always |
| 1 | geom_reg_vdm_context_state_resume_addr | 0x008 | 64 (8 B) | always |
| 2 | geom_reg_ta_context_state_base_addr | 0x010 | 64 (8 B) | always |
| 3 | geom_state[0].geom_reg_vdm_context_store_task0 | 0x018 | 64 (8 B) | always |
| 4 | geom_state[0].geom_reg_vdm_context_store_task1 | 0x020 | 64 (8 B) | always |
| 5 | geom_state[0].geom_reg_vdm_context_store_task2 | 0x028 | 64 (8 B) | always |
| 6 | geom_state[0].geom_reg_vdm_context_store_task3 | 0x048 | 64 (8 B) | always |
| 7 | geom_state[0].geom_reg_vdm_context_store_task4 | 0x050 | 64 (8 B) | always |
| 8 | geom_state[0].geom_reg_vdm_context_resume_task0 | 0x030 | 64 (8 B) | always |
| 9 | geom_state[0].geom_reg_vdm_context_resume_task1 | 0x038 | 64 (8 B) | always |
| 10 | geom_state[0].geom_reg_vdm_context_resume_task2 | 0x040 | 64 (8 B) | always |
| 11 | geom_state[0].geom_reg_vdm_context_resume_task3 | 0x058 | 64 (8 B) | always |
| 12 | geom_state[0].geom_reg_vdm_context_resume_task4 | 0x060 | 64 (8 B) | always |
| 13 | geom_state[1].geom_reg_vdm_context_store_task0 | 0x068 | 64 (8 B) | always |
| 14 | geom_state[1].geom_reg_vdm_context_store_task1 | 0x070 | 64 (8 B) | always |
| 15 | geom_state[1].geom_reg_vdm_context_store_task2 | 0x078 | 64 (8 B) | always |
| 16 | geom_state[1].geom_reg_vdm_context_store_task3 | 0x098 | 64 (8 B) | always |
| 17 | geom_state[1].geom_reg_vdm_context_store_task4 | 0x0A0 | 64 (8 B) | always |
| 18 | geom_state[1].geom_reg_vdm_context_resume_task0 | 0x080 | 64 (8 B) | always |
| 19 | geom_state[1].geom_reg_vdm_context_resume_task1 | 0x088 | 64 (8 B) | always |
| 20 | geom_state[1].geom_reg_vdm_context_resume_task2 | 0x090 | 64 (8 B) | always |
| 21 | geom_state[1].geom_reg_vdm_context_resume_task3 | 0x0A8 | 64 (8 B) | always |
| 22 | geom_state[1].geom_reg_vdm_context_resume_task4 | 0x0B0 | 64 (8 B) | always |

## STATIC_COMPUTE_CONTEXT (`pvr_static_compute_context_state_stream`, destination `struct rogue_fwif_cdm_registers_cswitch`, 56 bytes)

### Main stream

| # | Destination member | Dest offset | Size | Present when |
|---|--------------------|------------:|------|--------------|
| 0 | cdmreg_cdm_context_pds0 | 0x000 | 64 (8 B) | always |
| 1 | cdmreg_cdm_context_pds1 | 0x008 | 64 (8 B) | always |
| 2 | cdmreg_cdm_terminate_pds | 0x010 | 64 (8 B) | always |
| 3 | cdmreg_cdm_terminate_pds1 | 0x018 | 64 (8 B) | always |
| 4 | cdmreg_cdm_resume_pds0 | 0x020 | 64 (8 B) | always |
| 5 | cdmreg_cdm_context_pds0_b | 0x028 | 64 (8 B) | always |
| 6 | cdmreg_cdm_resume_pds0_b | 0x030 | 64 (8 B) | always |

