# PowerVR Rogue: per-core feature, enhancement and quirk tables

Companion to [PowerVrRogue.md](PowerVrRogue.md). Generated from Mesa `src/imagination/common/device_info/*.h`
(Mesa 27.0.0-devel, commit 3a97c266). These are the user-space (Mesa) views of each core; the kernel gets its own
copy of the BRN/ERN/feature masks from the firmware file (see the main document, "Device information block").
A `Y` means the feature is present (`has_<name>` is true); a number is the feature's value. Blank means absent.

## Cores

| BVNC | Public name | Series | Architecture | device_id | Source file |
|------|-------------|--------|--------------|-----------|-------------|
| 33.15.11.3 | AXE-1-16M | A-Series | ROGUE | 0x33011003 | axe-1-16m.h |
| 30.3.408.101 | AXM-8-256 | A-Series | VOLCANIC | 0x30010101 | axm-8-256.h |
| 36.29.52.182 | BXE-2-32 | B-Series | ROGUE | 0x36052182 | bxe-2-32.h |
| 36.50.54.182 | BXE-4-32 | B-Series | ROGUE | 0x36054182 | bxe-4-32.h |
| 36.52.104.182 | BXM-4-64 | B-Series | ROGUE | 0x36104182 | bxm-4-64.h |
| 36.56.104.183 | BXM-4-64 | B-Series | ROGUE | 0x36104183 | bxm-4-64.h |
| 35.3.408.101 | BXM-8-256 | B-Series | VOLCANIC | 0x35010101 | bxm-8-256.h |
| 36.53.104.796 | BXS-4-64 | B-Series | ROGUE | 0x36104796 | bxs-4-64.h |
| 5.9.1.46 | GX6110 | Rogue | ROGUE | 0x6110 | g6110.h |
| 15.5.1.64 | GE7800 | Rogue | ROGUE | 0x15001064 | ge7800.h |
| 22.67.54.30 | GE8300 | Rogue | ROGUE | 0x22054030 | ge8300.h |
| 22.68.54.30 | GE8300 | Rogue | ROGUE | 0x22054030 | ge8300.h |
| 22.102.54.38 | GE8300 | Rogue | ROGUE | 0x22054038 | ge8300.h |
| 4.40.2.51 | GX6250 | Rogue | ROGUE | 0x6250 | gx6250.h |
| 4.45.2.58 | GX6250 | Rogue | ROGUE | 0x6250 | gx6250.h |
| 4.46.6.62 | GX6650 | Rogue | ROGUE | 0x6650 | gx6650.h |

## Features

| Name | 33.15.11.3 | 30.3.408.101 | 36.29.52.182 | 36.50.54.182 | 36.52.104.182 | 36.56.104.183 | 35.3.408.101 | 36.53.104.796 | 5.9.1.46 | 15.5.1.64 | 22.67.54.30 | 22.68.54.30 | 22.102.54.38 | 4.40.2.51 | 4.45.2.58 | 4.46.6.62 |
|------|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|
| astc |  | Y | Y | Y | Y | Y | Y | Y |  | Y | Y | Y | Y | Y | Y | Y |
| cluster_grouping |  | Y |  |  |  |  | Y |  |  |  |  |  |  | Y | Y | Y |
| common_store_size_in_dwords | 8192 |  | 13312 | 16384 | 19456 | 19456 |  | 21504 | 21504 | 21504 | 16384 | 16384 | 16384 | 20480 | 24576 | 20480 |
| compute | Y | Y | Y | Y | Y | Y | Y | Y | Y | Y | Y | Y | Y | Y | Y | Y |
| compute_morton_capable |  | Y |  |  |  |  | Y |  |  |  |  |  |  | Y | Y | Y |
| compute_overlap |  | Y | Y | Y | Y | Y | Y | Y |  |  | Y | Y | Y | Y | Y | Y |
| eight_output_registers |  | Y |  |  |  |  | Y |  |  |  |  |  |  | Y | Y | Y |
| fbcdc_algorithm |  | 4 | 50 | 50 | 50 | 50 | 4 | 50 | 2 | 2 |  |  |  | 2 | 2 | 2 |
| gpu_multicore_support |  |  | Y | Y | Y | Y |  | Y |  |  |  |  |  |  |  |  |
| gs_rta_support |  | Y | Y | Y | Y | Y | Y | Y | Y | Y | Y | Y | Y | Y | Y | Y |
| ipf_creq_pf | Y |  | Y | Y | Y | Y |  | Y |  |  | Y | Y | Y |  |  |  |
| isp_max_tiles_in_flight | 1 | 4 | 2 | 4 | 6 | 6 | 4 | 6 | 1 | 2 | 4 | 4 | 4 | 4 | 4 | 8 |
| isp_samples_per_pixel | 1 | 2 | 1 | 1 | 1 | 1 | 2 | 4 | 2 | 2 | 1 | 1 | 1 | 2 | 2 | 2 |
| max_instances_per_pds_task | 32 | 128 | 32 | 32 | 32 | 32 | 128 | 32 | 32 | 32 | 32 | 32 | 32 | 32 | 32 | 32 |
| max_multisample | 4 | 8 | 4 | 4 | 4 | 4 | 8 | 4 | 4 | 4 | 4 | 4 | 4 | 8 | 8 | 8 |
| max_partitions | 4 |  | 8 | 10 | 12 | 12 |  | 16 | 12 | 12 | 10 | 10 | 10 | 8 | 8 | 8 |
| max_usc_tasks | 24 | 61 | 72 | 104 | 156 | 156 | 61 | 156 | 96 | 96 | 104 | 104 | 104 | 56 | 56 | 56 |
| num_clusters | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 2 | 2 | 6 |
| num_raster_pipes | 1 |  | 1 | 1 | 1 | 1 |  | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 2 |
| paired_tiles |  |  | Y | Y | Y | Y |  | Y |  |  |  |  |  |  |  |  |
| pbe2_in_xe | Y |  | Y | Y | Y | Y |  | Y |  |  | Y | Y | Y |  |  |  |
| pbe_filterable_f16 | Y | Y | Y | Y | Y | Y | Y | Y | Y | Y | Y | Y | Y | Y | Y | Y |
| pbe_stride_align_1pixel |  | Y |  |  |  |  | Y |  |  |  |  |  |  |  |  |  |
| pbe_yuv | Y | Y | Y | Y | Y | Y | Y | Y |  |  | Y | Y | Y | Y | Y | Y |
| pds_ddmadt |  | Y | Y | Y | Y | Y | Y | Y |  |  |  |  |  |  |  |  |
| requires_fb_cdc_zls_setup |  |  |  |  |  |  |  |  | Y | Y |  |  |  | Y | Y | Y |
| roguexe | Y |  | Y | Y | Y | Y |  | Y | Y | Y | Y | Y | Y |  |  |  |
| s8xe | Y |  | Y | Y | Y | Y |  | Y |  |  | Y | Y | Y |  |  |  |
| screen_size8K | Y |  | Y | Y | Y | Y |  | Y |  |  |  |  |  |  |  |  |
| simple_internal_parameter_format | Y |  | Y | Y | Y | Y |  | Y |  |  | Y | Y | Y |  |  |  |
| simple_internal_parameter_format_v1 |  |  |  |  |  |  |  |  |  |  | Y | Y | Y |  |  |  |
| simple_internal_parameter_format_v2 | Y |  | Y | Y | Y | Y |  | Y |  |  |  |  |  |  |  |  |
| simple_parameter_format_version | 2 |  | 2 | 2 | 2 | 2 |  | 2 |  |  | 1 | 1 | 1 |  |  |  |
| slc_cache_line_size_bits | 512 | 1024 | 512 | 512 | 512 | 512 | 1024 | 512 | 512 | 512 | 512 | 512 | 512 | 512 | 512 | 512 |
| slc_mcu_cache_controls |  |  |  |  |  |  |  |  |  |  |  |  |  | Y | Y | Y |
| tf_bicubic_filter |  |  |  |  |  |  |  |  |  |  |  |  |  | Y | Y | Y |
| tile_per_usc |  | Y |  |  |  |  | Y |  |  |  |  |  |  |  |  |  |
| tile_size_16x16 | Y |  | Y | Y | Y | Y |  | Y |  |  | Y | Y | Y |  |  |  |
| tile_size_x | 16 | 32 | 16 | 16 | 16 | 16 | 32 | 16 | 32 | 32 | 16 | 16 | 16 | 32 | 32 | 32 |
| tile_size_y | 16 | 32 | 16 | 16 | 16 | 16 | 32 | 16 | 32 | 32 | 16 | 16 | 16 | 32 | 32 | 32 |
| tpu_array_textures |  | Y |  |  |  |  | Y |  |  |  |  |  |  | Y | Y | Y |
| tpu_border_colour_enhanced | Y | Y | Y | Y | Y | Y | Y | Y |  |  |  |  |  |  |  |  |
| tpu_dm_global_registers |  | Y |  | Y | Y | Y | Y | Y |  |  |  |  |  |  |  |  |
| tpu_extended_integer_lookup | Y | Y | Y | Y | Y | Y | Y | Y |  |  |  |  |  | Y | Y | Y |
| tpu_image_state_v2 | Y | Y | Y | Y | Y | Y | Y | Y |  |  |  |  |  | Y | Y | Y |
| tpu_parallel_instances | 1 | 8 | 2 | 4 | 4 | 4 | 8 | 4 | 4 | 4 | 4 | 4 | 4 | 4 | 4 | 4 |
| transform_feedback_query_bits | 32 | 32 | 32 | 32 | 32 | 32 | 32 | 32 | 32 | 32 | 32 | 32 | 32 | 32 | 32 | 32 |
| unified_store_depth | 64 | 256 | 128 | 208 | 256 | 256 | 256 | 256 | 208 | 208 | 208 | 208 | 208 | 256 | 256 | 256 |
| usc_alu_roundingmode_rne |  |  | Y | Y | Y | Y |  | Y |  |  |  |  |  |  |  |  |
| usc_f16sop_u8 | Y |  | Y | Y | Y | Y |  | Y |  | Y | Y | Y | Y | Y | Y | Y |
| usc_itr_parallel_instances | 4 | 32 | 8 | 16 | 16 | 16 | 32 | 16 | 16 | 16 | 16 | 16 | 16 | 8 | 8 | 8 |
| usc_itrsmp |  | Y | Y | Y | Y | Y | Y | Y |  |  | Y | Y | Y | Y | Y | Y |
| usc_itrsmp_enhanced |  | Y | Y | Y | Y | Y | Y | Y |  |  | Y | Y | Y |  |  |  |
| usc_min_output_registers_per_pix | 1 | 2 | 2 | 2 | 2 | 2 | 2 | 2 | 2 | 2 | 2 | 2 | 2 | 2 | 2 | 2 |
| usc_pixel_partition_mask | Y |  | Y | Y | Y | Y |  | Y |  |  |  |  |  |  |  |  |
| usc_slots | 14 | 48 | 32 | 64 | 64 | 64 | 48 | 64 | 56 | 56 | 64 | 64 | 64 | 32 | 32 | 32 |
| uvs_banks | 2 | 8 | 4 | 8 | 8 | 8 | 8 | 8 | 8 | 8 | 4 | 4 | 4 | 8 | 8 | 8 |
| uvs_pba_entries | 320 | 320 | 320 | 160 | 160 | 160 | 320 | 160 | 160 | 320 | 320 | 320 | 320 | 320 | 320 | 320 |
| uvs_vtx_entries | 288 | 288 | 288 | 144 | 144 | 144 | 288 | 144 | 144 | 288 | 288 | 288 | 288 | 288 | 288 | 288 |
| vdm_cam_size | 32 | 128 | 64 | 64 | 64 | 64 | 128 | 64 | 64 | 128 | 64 | 64 | 64 | 256 | 256 | 256 |
| vdm_degenerate_culling | Y |  |  |  |  |  |  | Y |  |  |  |  |  |  |  |  |
| xpu_max_slaves |  |  | 3 | 3 | 3 | 3 |  | 3 |  |  |  |  |  |  |  |  |
| xt_top_infrastructure |  |  |  |  |  |  |  |  |  |  |  |  |  | Y | Y | Y |
| zls_subtile |  | Y |  |  |  |  | Y |  |  |  |  |  |  | Y | Y | Y |

## Enhancements (ERN)

| Name | 33.15.11.3 | 30.3.408.101 | 36.29.52.182 | 36.50.54.182 | 36.52.104.182 | 36.56.104.183 | 35.3.408.101 | 36.53.104.796 | 5.9.1.46 | 15.5.1.64 | 22.67.54.30 | 22.68.54.30 | 22.102.54.38 | 4.40.2.51 | 4.45.2.58 | 4.46.6.62 |
|------|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|
| 35421 | Y |  | Y | Y | Y | Y |  | Y | Y | Y | Y | Y | Y | Y | Y | Y |
| 38020 |  |  |  |  |  |  |  |  |  |  |  |  |  | Y | Y | Y |
| 38748 | Y |  | Y | Y | Y | Y |  | Y |  |  | Y | Y | Y | Y | Y | Y |
| 42064 |  |  |  |  |  |  |  |  |  |  |  |  |  | Y | Y | Y |
| 42307 | Y |  | Y | Y | Y | Y |  | Y |  |  | Y | Y | Y | Y | Y | Y |
| 45493 | Y |  | Y | Y | Y | Y |  | Y |  |  |  |  |  |  | Y | Y |

## Quirks (BRN, hardware bugs with workarounds)

| Name | 33.15.11.3 | 30.3.408.101 | 36.29.52.182 | 36.50.54.182 | 36.52.104.182 | 36.56.104.183 | 35.3.408.101 | 36.53.104.796 | 5.9.1.46 | 15.5.1.64 | 22.67.54.30 | 22.68.54.30 | 22.102.54.38 | 4.40.2.51 | 4.45.2.58 | 4.46.6.62 |
|------|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|
| 44079 |  |  |  |  | Y | Y |  | Y | Y | Y |  |  |  | Y | Y | Y |
| 47727 |  |  |  |  |  |  |  |  | Y |  |  |  |  | Y |  |  |
| 48492 |  |  |  |  |  |  |  |  | Y | Y |  |  |  | Y |  |  |
| 48545 |  |  |  |  |  |  |  |  | Y |  |  |  |  | Y |  |  |
| 49032 |  |  |  |  |  |  |  |  | Y | Y |  |  |  | Y |  |  |
| 49927 |  |  |  |  |  |  |  |  | Y | Y | Y | Y | Y | Y | Y | Y |
| 51025 |  |  |  |  |  |  |  |  | Y |  |  |  |  | Y | Y | Y |
| 51210 |  |  |  |  |  |  |  |  | Y |  |  |  |  | Y | Y | Y |
| 51764 |  |  |  |  |  |  |  |  |  |  |  |  |  | Y | Y | Y |
| 52354 |  |  |  |  |  |  |  |  |  |  |  |  |  | Y | Y | Y |
| 52942 |  |  |  |  |  |  |  |  | Y | Y |  |  |  | Y | Y | Y |
| 58839 |  |  |  |  |  |  |  |  | Y | Y |  |  |  | Y | Y | Y |
| 62269 |  |  |  |  |  |  |  |  | Y | Y |  |  |  | Y | Y | Y |
| 66011 |  |  |  |  |  |  |  |  | Y | Y | Y | Y | Y | Y | Y | Y |
| 70165 | Y | Y | Y | Y | Y | Y | Y | Y | Y | Y | Y | Y | Y | Y | Y | Y |
| 72168 |  |  | Y | Y | Y | Y |  | Y |  |  |  |  |  |  |  |  |
| 72463 |  |  | Y | Y | Y | Y |  | Y |  |  |  |  |  |  |  |  |
| 74056 | Y | Y | Y | Y | Y | Y | Y | Y | Y | Y | Y | Y | Y | Y | Y | Y |

