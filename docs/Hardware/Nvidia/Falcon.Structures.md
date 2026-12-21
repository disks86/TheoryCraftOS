# NVIDIA Falcon: firmware data structure layouts

Companion to [Falcon.md](Falcon.md). Byte layouts of the structures shared between the host driver and Falcon firmware
(ACR WPR headers, LS and HS firmware headers, bootloader DMEM descriptors, RTOS init messages and commands). All fields are
little-endian. Offsets were computed from the structure definitions in `include/nvfw/*.h` of the Linux nouveau driver
(`drivers/gpu/drm/nouveau/include/nvfw/`) by compiling them and reading the debug layout, so packing and holes are exact.
Structures named `_v1`/`_v2` in Linux whose fields are declared packed have no padding; holes are listed as "(hole)".
A field inside an array of structures is shown as `name[].field` with its offset inside one element and the element stride.

## struct wpr_header (20 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 4 | falcon_id | u32 | LSF falcon ID (table in Falcon.md); 0xffffffff terminates the header list |
| 0x004 | 4 | lsb_offset | u32 | Byte offset of this falcon's LSB header from the start of the WPR blob |
| 0x008 | 4 | bootstrap_owner | u32 | LSF ID of the falcon that loads this one (PMU on GM200, SEC2 on GP102/GV100, GSPLITE on TU102+) |
| 0x00c | 4 | lazy_bootstrap | u32 | 1 = loaded later on request by the RTOS, not by the HS ACR binary |
| 0x010 | 4 | status | u32 | WPR status (0..7, see Falcon.md) |

## struct wpr_header_v1 (24 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 4 | falcon_id | u32 | LSF falcon ID (table in Falcon.md); 0xffffffff terminates the header list |
| 0x004 | 4 | lsb_offset | u32 | Byte offset of this falcon's LSB header from the start of the WPR blob |
| 0x008 | 4 | bootstrap_owner | u32 | LSF ID of the falcon that loads this one (PMU on GM200, SEC2 on GP102/GV100, GSPLITE on TU102+) |
| 0x00c | 4 | lazy_bootstrap | u32 | 1 = loaded later on request by the RTOS, not by the HS ACR binary |
| 0x010 | 4 | bin_version | u32 | Version from the LS signature (v1) used for revocation checks |
| 0x014 | 4 | status | u32 | WPR status (0..7, see Falcon.md) |

## struct wpr_header_v2 (32 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 2 | hdr.identifier | u16 |  |
| 0x002 | 2 | hdr.version | u16 |  |
| 0x004 | 4 | hdr.size | u32 |  |
| 0x008 | 4 | wpr.falcon_id | u32 | LSF falcon ID (table in Falcon.md); 0xffffffff terminates the header list |
| 0x00c | 4 | wpr.lsb_offset | u32 | Byte offset of this falcon's LSB header from the start of the WPR blob |
| 0x010 | 4 | wpr.bootstrap_owner | u32 | LSF ID of the falcon that loads this one (PMU on GM200, SEC2 on GP102/GV100, GSPLITE on TU102+) |
| 0x014 | 4 | wpr.lazy_bootstrap | u32 | 1 = loaded later on request by the RTOS, not by the HS ACR binary |
| 0x018 | 4 | wpr.bin_version | u32 |  |
| 0x01c | 4 | wpr.status | u32 | WPR status (0..7, see Falcon.md) |

## struct lsf_signature (76 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 32 | prd_keys[2][16] | u8 |  |
| 0x020 | 32 | dbg_keys[2][16] | u8 |  |
| 0x040 | 4 | b_prd_present | u32 |  |
| 0x044 | 4 | b_dbg_present | u32 |  |
| 0x048 | 4 | falcon_id | u32 |  |

## struct lsf_signature_v1 (192 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 32 | prd_keys[2][16] | u8 |  |
| 0x020 | 32 | dbg_keys[2][16] | u8 |  |
| 0x040 | 4 | b_prd_present | u32 |  |
| 0x044 | 4 | b_dbg_present | u32 |  |
| 0x048 | 4 | falcon_id | u32 |  |
| 0x04c | 4 | supports_versioning | u32 |  |
| 0x050 | 4 | version | u32 |  |
| 0x054 | 4 | depmap_count | u32 |  |
| 0x058 | 88 | depmap[88] | u8 |  |
| 0x0b0 | 16 | kdf[16] | u8 |  |

## struct lsb_header_tail (48 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 4 | ucode_off | u32 | Offset of the LS image (bootloader code + app) in the WPR blob |
| 0x004 | 4 | ucode_size | u32 | Bytes of code (BL + resident code) to load into IMEM |
| 0x008 | 4 | data_size | u32 | Bytes of data to load into DMEM |
| 0x00c | 4 | bl_code_size | u32 | Bootloader code size (aligned 256) |
| 0x010 | 4 | bl_imem_off | u32 | IMEM address of the bootloader (start_tag << 8) |
| 0x014 | 4 | bl_data_off | u32 | Offset of the BL DMEM descriptor in the WPR blob |
| 0x018 | 4 | bl_data_size | u32 | Size of the BL DMEM descriptor (aligned 256) |
| 0x01c | 4 | app_code_off | u32 | Application code offset inside the image |
| 0x020 | 4 | app_code_size | u32 | Application code size |
| 0x024 | 4 | app_data_off | u32 | Application data offset inside the image |
| 0x028 | 4 | app_data_size | u32 | Application data size |
| 0x02c | 4 | flags | u32 | LOAD_CODE_AT_0 0x1, DMACTL_REQ_CTX 0x4, FORCE_PRIV_LOAD 0x8 |

## struct lsb_header (124 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 32 | signature.prd_keys[2][16] | u8 |  |
| 0x020 | 32 | signature.dbg_keys[2][16] | u8 |  |
| 0x040 | 4 | signature.b_prd_present | u32 |  |
| 0x044 | 4 | signature.b_dbg_present | u32 |  |
| 0x048 | 4 | signature.falcon_id | u32 | LSF falcon ID (table in Falcon.md); 0xffffffff terminates the header list |
| 0x04c | 4 | tail.ucode_off | u32 | Offset of the LS image (bootloader code + app) in the WPR blob |
| 0x050 | 4 | tail.ucode_size | u32 | Bytes of code (BL + resident code) to load into IMEM |
| 0x054 | 4 | tail.data_size | u32 | Bytes of data to load into DMEM |
| 0x058 | 4 | tail.bl_code_size | u32 | Bootloader code size (aligned 256) |
| 0x05c | 4 | tail.bl_imem_off | u32 | IMEM address of the bootloader (start_tag << 8) |
| 0x060 | 4 | tail.bl_data_off | u32 | Offset of the BL DMEM descriptor in the WPR blob |
| 0x064 | 4 | tail.bl_data_size | u32 | Size of the BL DMEM descriptor (aligned 256) |
| 0x068 | 4 | tail.app_code_off | u32 | Application code offset inside the image |
| 0x06c | 4 | tail.app_code_size | u32 | Application code size |
| 0x070 | 4 | tail.app_data_off | u32 | Application data offset inside the image |
| 0x074 | 4 | tail.app_data_size | u32 | Application data size |
| 0x078 | 4 | tail.flags | u32 | LOAD_CODE_AT_0 0x1, DMACTL_REQ_CTX 0x4, FORCE_PRIV_LOAD 0x8 |

## struct lsb_header_v1 (240 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 32 | signature.prd_keys[2][16] | u8 |  |
| 0x020 | 32 | signature.dbg_keys[2][16] | u8 |  |
| 0x040 | 4 | signature.b_prd_present | u32 |  |
| 0x044 | 4 | signature.b_dbg_present | u32 |  |
| 0x048 | 4 | signature.falcon_id | u32 | LSF falcon ID (table in Falcon.md); 0xffffffff terminates the header list |
| 0x04c | 4 | signature.supports_versioning | u32 |  |
| 0x050 | 4 | signature.version | u32 |  |
| 0x054 | 4 | signature.depmap_count | u32 |  |
| 0x058 | 88 | signature.depmap[88] | u8 |  |
| 0x0b0 | 16 | signature.kdf[16] | u8 |  |
| 0x0c0 | 4 | tail.ucode_off | u32 | Offset of the LS image (bootloader code + app) in the WPR blob |
| 0x0c4 | 4 | tail.ucode_size | u32 | Bytes of code (BL + resident code) to load into IMEM |
| 0x0c8 | 4 | tail.data_size | u32 | Bytes of data to load into DMEM |
| 0x0cc | 4 | tail.bl_code_size | u32 | Bootloader code size (aligned 256) |
| 0x0d0 | 4 | tail.bl_imem_off | u32 | IMEM address of the bootloader (start_tag << 8) |
| 0x0d4 | 4 | tail.bl_data_off | u32 | Offset of the BL DMEM descriptor in the WPR blob |
| 0x0d8 | 4 | tail.bl_data_size | u32 | Size of the BL DMEM descriptor (aligned 256) |
| 0x0dc | 4 | tail.app_code_off | u32 | Application code offset inside the image |
| 0x0e0 | 4 | tail.app_code_size | u32 | Application code size |
| 0x0e4 | 4 | tail.app_data_off | u32 | Application data offset inside the image |
| 0x0e8 | 4 | tail.app_data_size | u32 | Application data size |
| 0x0ec | 4 | tail.flags | u32 | LOAD_CODE_AT_0 0x1, DMACTL_REQ_CTX 0x4, FORCE_PRIV_LOAD 0x8 |

## struct lsb_header_v2 (4944 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 2 | hdr.identifier | u16 |  |
| 0x002 | 2 | hdr.version | u16 |  |
| 0x004 | 4 | hdr.size | u32 |  |
| 0x008 | 2 | signature.hdr.identifier | u16 |  |
| 0x00a | 2 | signature.hdr.version | u16 |  |
| 0x00c | 4 | signature.hdr.size | u32 |  |
| 0x010 | 4 | signature.falcon_id | u32 | LSF falcon ID (table in Falcon.md); 0xffffffff terminates the header list |
| 0x014 | 1 | signature.prd_present | u8 |  |
| 0x015 | 1 | signature.dbg_present | u8 |  |
| 0x016 | 2 | signature.reserved | u16 |  |
| 0x018 | 4 | signature.sig_size | u32 |  |
| 0x01c | 1024 | signature.prod_sig[2][512] | u8 |  |
| 0x41c | 1024 | signature.debug_sig[2][512] | u8 |  |
| 0x81c | 2 | signature.sig_algo_ver | u16 |  |
| 0x81e | 2 | signature.sig_algo | u16 |  |
| 0x820 | 2 | signature.hash_algo_ver | u16 |  |
| 0x822 | 2 | signature.hash_algo | u16 |  |
| 0x824 | 4 | signature.sig_algo_padding_type | u32 |  |
| 0x828 | 88 | signature.depmap[88] | u8 |  |
| 0x880 | 4 | signature.depmap_count | u32 |  |
| 0x884 | 1 | signature.supports_versioning | u8 |  |
| 0x885 | 3 | signature.pad[3] | u8 |  |
| 0x888 | 4 | signature.ls_ucode_version | u32 |  |
| 0x88c | 4 | signature.ls_ucode_id | u32 |  |
| 0x890 | 4 | signature.ucode_ls_encrypted | u32 |  |
| 0x894 | 4 | signature.ls_eng_algo_type | u32 |  |
| 0x898 | 4 | signature.ls_eng_algo_ver | u32 |  |
| 0x89c | 16 | signature.ls_enc_iv[16] | u8 |  |
| 0x8ac | 36 | signature.rsvd[36] | u8 |  |
| 0x8d0 | 4 | ucode_off | u32 | Offset of the LS image (bootloader code + app) in the WPR blob |
| 0x8d4 | 4 | ucode_size | u32 | Bytes of code (BL + resident code) to load into IMEM |
| 0x8d8 | 4 | data_size | u32 | Bytes of data to load into DMEM |
| 0x8dc | 4 | bl_code_size | u32 | Bootloader code size (aligned 256) |
| 0x8e0 | 4 | bl_imem_off | u32 | IMEM address of the bootloader (start_tag << 8) |
| 0x8e4 | 4 | bl_data_off | u32 | Offset of the BL DMEM descriptor in the WPR blob |
| 0x8e8 | 4 | bl_data_size | u32 | Size of the BL DMEM descriptor (aligned 256) |
| 0x8ec | 4 | rsvd0 | u32 |  |
| 0x8f0 | 4 | app_code_off | u32 | Application code offset inside the image |
| 0x8f4 | 4 | app_code_size | u32 | Application code size |
| 0x8f8 | 4 | app_data_off | u32 | Application data offset inside the image |
| 0x8fc | 4 | app_data_size | u32 | Application data size |
| 0x900 | 4 | app_imem_offset | u32 |  |
| 0x904 | 4 | app_dmem_offset | u32 |  |
| 0x908 | 4 | flags | u32 | LOAD_CODE_AT_0 0x1, DMACTL_REQ_CTX 0x4, FORCE_PRIV_LOAD 0x8 |
| 0x90c | 4 | monitor_code_offset | u32 |  |
| 0x910 | 4 | monitor_data_offset | u32 |  |
| 0x914 | 4 | manifest_offset | u32 |  |
| 0x918 | 1 | hs_fmc_params.hs_fmc | u8 |  |
| 0x919 | 3 | hs_fmc_params.padding[3] | u8 |  |
| 0x91c | 2 | hs_fmc_params.pkc_algo | u16 |  |
| 0x91e | 2 | hs_fmc_params.pkc_algo_version | u16 |  |
| 0x920 | 4 | hs_fmc_params.engid_mask | u32 |  |
| 0x924 | 4 | hs_fmc_params.ucode_id | u32 |  |
| 0x928 | 4 | hs_fmc_params.fuse_ver | u32 |  |
| 0x92c | 512 | hs_fmc_params.pkc_signature[512] | u8 |  |
| 0xb2c | 2048 | hs_fmc_params.pkc_key[2048] | u8 |  |
| 0x132c | 4 | hs_fmc_params.rsvd[4] | u8 |  |
| 0x1330 | 1 | hs_ovl_sig_blob_params.hs_ovl_sig_blob_present | u8 |  |
| | 3 | (hole) | | |
| 0x1334 | 4 | hs_ovl_sig_blob_params.hs_ovl_sig_blob_offset | u32 |  |
| 0x1338 | 4 | hs_ovl_sig_blob_params.hs_ovl_sig_blob_size | u32 |  |
| 0x133c | 20 | rsvd[20] | u8 |  |

## struct flcn_acr_desc (608 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 512 | reserved_dmem[512] | u8 |  |
| 0x000 | 16 | signatures[4] | u32 |  |
| 0x200 | 4 | wpr_region_id | u32 | 1 |
| 0x204 | 4 | wpr_offset | u32 |  |
| 0x208 | 4 | mmu_mem_range | u32 |  |
| 0x20c | 4 | regions.no_regions | u32 | 2 |
| 0x210 + i*0x18 + 0x0 | 4 | regions.region_props[].start_addr | u32 | WPR start >> 8; 2 elements |
| 0x210 + i*0x18 + 0x4 | 4 | regions.region_props[].end_addr | u32 | WPR end >> 8; 2 elements |
| 0x210 + i*0x18 + 0x8 | 4 | regions.region_props[].region_id | u32 | 1; 2 elements |
| 0x210 + i*0x18 + 0xc | 4 | regions.region_props[].read_mask | u32 | 0xf; 2 elements |
| 0x210 + i*0x18 + 0x10 | 4 | regions.region_props[].write_mask | u32 | 0xc; 2 elements |
| 0x210 + i*0x18 + 0x14 | 4 | regions.region_props[].client_mask | u32 | 0x2; 2 elements |
| 0x240 | 4 | ucode_blob_size | u32 | Tegra only: blob size |
| | 4 | (hole) | | |
| 0x248 | 8 | ucode_blob_base | u64 | Tegra only: blob address |
| 0x250 | 4 | vpr_desc.vpr_enabled | u32 |  |
| 0x254 | 4 | vpr_desc.vpr_start | u32 |  |
| 0x258 | 4 | vpr_desc.vpr_end | u32 |  |
| 0x25c | 4 | vpr_desc.hdcp_policies | u32 |  |

## struct flcn_acr_desc_v1 (632 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 512 | reserved_dmem[512] | u8 |  |
| 0x200 | 16 | signatures[4] | u32 |  |
| 0x210 | 4 | wpr_region_id | u32 | 1 |
| 0x214 | 4 | wpr_offset | u32 |  |
| 0x218 | 4 | mmu_memory_range | u32 |  |
| 0x21c | 4 | regions.no_regions | u32 | 2 |
| 0x220 + i*0x1c + 0x0 | 4 | regions.region_props[].start_addr | u32 | 2 elements |
| 0x220 + i*0x1c + 0x4 | 4 | regions.region_props[].end_addr | u32 | 2 elements |
| 0x220 + i*0x1c + 0x8 | 4 | regions.region_props[].region_id | u32 | 2 elements |
| 0x220 + i*0x1c + 0xc | 4 | regions.region_props[].read_mask | u32 | 2 elements |
| 0x220 + i*0x1c + 0x10 | 4 | regions.region_props[].write_mask | u32 | 2 elements |
| 0x220 + i*0x1c + 0x14 | 4 | regions.region_props[].client_mask | u32 | 2 elements |
| 0x220 + i*0x1c + 0x18 | 4 | regions.region_props[].shadow_mem_start_addr | u32 | Shadow copy start >> 8; 2 elements |
| 0x258 | 4 | ucode_blob_size | u32 |  |
| | 4 | (hole) | | |
| 0x260 | 8 | ucode_blob_base | u64 |  |
| 0x268 | 4 | vpr_desc.vpr_enabled | u32 |  |
| 0x26c | 4 | vpr_desc.vpr_start | u32 |  |
| 0x270 | 4 | vpr_desc.vpr_end | u32 |  |
| 0x274 | 4 | vpr_desc.hdcp_policies | u32 |  |

## struct loader_config (52 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 4 | dma_idx | u32 | DMA index (Tegra PMU LS: 0 UCODE) |
| 0x004 | 4 | code_dma_base | u32 |  |
| 0x008 | 4 | code_size_total | u32 |  |
| 0x00c | 4 | code_size_to_load | u32 |  |
| 0x010 | 4 | code_entry_point | u32 |  |
| 0x014 | 4 | data_dma_base | u32 |  |
| 0x018 | 4 | data_size | u32 |  |
| 0x01c | 4 | overlay_dma_base | u32 |  |
| 0x020 | 4 | argc | u32 |  |
| 0x024 | 4 | argv | u32 | DMEM address of nv_pmu_args |
| 0x028 | 4 | code_dma_base1 | u32 |  |
| 0x02c | 4 | data_dma_base1 | u32 |  |
| 0x030 | 4 | overlay_dma_base1 | u32 |  |

## struct loader_config_v1 (56 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 4 | reserved | u32 |  |
| 0x004 | 4 | dma_idx | u32 |  |
| 0x008 | 8 | code_dma_base | u64 |  |
| 0x010 | 4 | code_size_total | u32 |  |
| 0x014 | 4 | code_size_to_load | u32 |  |
| 0x018 | 4 | code_entry_point | u32 |  |
| 0x01c | 8 | data_dma_base | u64 |  |
| 0x024 | 4 | data_size | u32 |  |
| 0x028 | 8 | overlay_dma_base | u64 |  |
| 0x030 | 4 | argc | u32 |  |
| 0x034 | 4 | argv | u32 |  |

## struct flcn_bl_dmem_desc (76 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 16 | reserved[4] | u32 |  |
| 0x010 | 16 | signature[4] | u32 |  |
| 0x020 | 4 | ctx_dma | u32 | DMA index for the transfers (0 UCODE, 1 VIRT, 6 SEC2_UCODE) |
| 0x024 | 4 | code_dma_base | u32 | Code base >> 8 (bits 39:8) |
| 0x028 | 4 | non_sec_code_off | u32 |  |
| 0x02c | 4 | non_sec_code_size | u32 |  |
| 0x030 | 4 | sec_code_off | u32 |  |
| 0x034 | 4 | sec_code_size | u32 |  |
| 0x038 | 4 | code_entry_point | u32 | IMEM entry of the app |
| 0x03c | 4 | data_dma_base | u32 | Data base >> 8 |
| 0x040 | 4 | data_size | u32 |  |
| 0x044 | 4 | code_dma_base1 | u32 | Code base bits 63:40 |
| 0x048 | 4 | data_dma_base1 | u32 | Data base bits 63:40 |

## struct flcn_bl_dmem_desc_v1 (76 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 16 | reserved[4] | u32 |  |
| 0x010 | 16 | signature[4] | u32 |  |
| 0x020 | 4 | ctx_dma | u32 |  |
| 0x024 | 8 | code_dma_base | u64 | Byte address of code (packed u64) |
| 0x02c | 4 | non_sec_code_off | u32 |  |
| 0x030 | 4 | non_sec_code_size | u32 |  |
| 0x034 | 4 | sec_code_off | u32 |  |
| 0x038 | 4 | sec_code_size | u32 |  |
| 0x03c | 4 | code_entry_point | u32 |  |
| 0x040 | 8 | data_dma_base | u64 | Byte address of data (packed u64) |
| 0x048 | 4 | data_size | u32 |  |

## struct flcn_bl_dmem_desc_v2 (84 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 16 | reserved[4] | u32 |  |
| 0x010 | 16 | signature[4] | u32 |  |
| 0x020 | 4 | ctx_dma | u32 |  |
| 0x024 | 8 | code_dma_base | u64 |  |
| 0x02c | 4 | non_sec_code_off | u32 |  |
| 0x030 | 4 | non_sec_code_size | u32 |  |
| 0x034 | 4 | sec_code_off | u32 |  |
| 0x038 | 4 | sec_code_size | u32 |  |
| 0x03c | 4 | code_entry_point | u32 |  |
| 0x040 | 8 | data_dma_base | u64 |  |
| 0x048 | 4 | data_size | u32 |  |
| 0x04c | 4 | argc | u32 | Argument count (SEC2: 1) |
| 0x050 | 4 | argv | u32 | Argument pointer (SEC2: 0x01000000, start of EMEM) |

## struct nvfw_bin_hdr (24 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 4 | bin_magic | u32 | 0x000010de or 0x3b1d14f0 |
| 0x004 | 4 | bin_ver | u32 |  |
| 0x008 | 4 | bin_size | u32 |  |
| 0x00c | 4 | header_offset | u32 | Offset of the per-format header (nvfw_hs_header or nvfw_bl_desc) |
| 0x010 | 4 | data_offset | u32 | Offset of the image |
| 0x014 | 4 | data_size | u32 | Image size |

## struct nvfw_bl_desc (24 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 4 | start_tag | u32 |  |
| 0x004 | 4 | dmem_load_off | u32 |  |
| 0x008 | 4 | code_off | u32 |  |
| 0x00c | 4 | code_size | u32 |  |
| 0x010 | 4 | data_off | u32 |  |
| 0x014 | 4 | data_size | u32 |  |

## struct nvfw_hs_header (32 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 4 | sig_dbg_offset | u32 |  |
| 0x004 | 4 | sig_dbg_size | u32 |  |
| 0x008 | 4 | sig_prod_offset | u32 |  |
| 0x00c | 4 | sig_prod_size | u32 |  |
| 0x010 | 4 | patch_loc | u32 | Offset of a u32 holding the image offset where the signature goes (or the value itself, magic 0x3b1d14f0) |
| 0x014 | 4 | patch_sig | u32 | Offset of a u32 holding the signature index offset (or value) |
| 0x018 | 4 | hdr_offset | u32 | Offset of nvfw_hs_load_header |
| 0x01c | 4 | hdr_size | u32 |  |

## struct nvfw_hs_header_v2 (36 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 4 | sig_prod_offset | u32 |  |
| 0x004 | 4 | sig_prod_size | u32 |  |
| 0x008 | 4 | patch_loc | u32 |  |
| 0x00c | 4 | patch_sig | u32 |  |
| 0x010 | 4 | meta_data_offset | u32 | Offset of {fuse_ver, engine_id, ucode_id} |
| 0x014 | 4 | meta_data_size | u32 |  |
| 0x018 | 4 | num_sig | u32 | Number of signatures in sig_prod (each sig_prod_size / num_sig) |
| 0x01c | 4 | header_offset | u32 | Offset of nvfw_hs_load_header_v2 |
| 0x020 | 4 | header_size | u32 |  |

## struct nvfw_ls_desc_head (132 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 4 | descriptor_size | u32 |  |
| 0x004 | 4 | image_size | u32 |  |
| 0x008 | 4 | tools_version | u32 |  |
| 0x00c | 4 | app_version | u32 |  |
| 0x010 | 64 | date[64] | char |  |
| 0x050 | 4 | bootloader_start_offset | u32 |  |
| 0x054 | 4 | bootloader_size | u32 |  |
| 0x058 | 4 | bootloader_imem_offset | u32 |  |
| 0x05c | 4 | bootloader_entry_point | u32 |  |
| 0x060 | 4 | app_start_offset | u32 |  |
| 0x064 | 4 | app_size | u32 |  |
| 0x068 | 4 | app_imem_offset | u32 |  |
| 0x06c | 4 | app_imem_entry | u32 |  |
| 0x070 | 4 | app_dmem_offset | u32 |  |
| 0x074 | 4 | app_resident_code_offset | u32 |  |
| 0x078 | 4 | app_resident_code_size | u32 |  |
| 0x07c | 4 | app_resident_data_offset | u32 |  |
| 0x080 | 4 | app_resident_data_size | u32 |  |

## struct nvfw_ls_desc (652 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 4 | head.descriptor_size | u32 |  |
| 0x004 | 4 | head.image_size | u32 |  |
| 0x008 | 4 | head.tools_version | u32 |  |
| 0x00c | 4 | head.app_version | u32 |  |
| 0x010 | 64 | head.date[64] | char |  |
| 0x050 | 4 | head.bootloader_start_offset | u32 |  |
| 0x054 | 4 | head.bootloader_size | u32 |  |
| 0x058 | 4 | head.bootloader_imem_offset | u32 |  |
| 0x05c | 4 | head.bootloader_entry_point | u32 |  |
| 0x060 | 4 | head.app_start_offset | u32 |  |
| 0x064 | 4 | head.app_size | u32 |  |
| 0x068 | 4 | head.app_imem_offset | u32 |  |
| 0x06c | 4 | head.app_imem_entry | u32 |  |
| 0x070 | 4 | head.app_dmem_offset | u32 |  |
| 0x074 | 4 | head.app_resident_code_offset | u32 |  |
| 0x078 | 4 | head.app_resident_code_size | u32 |  |
| 0x07c | 4 | head.app_resident_data_offset | u32 |  |
| 0x080 | 4 | head.app_resident_data_size | u32 |  |
| 0x084 | 4 | nb_overlays | u32 |  |
| 0x88 + i*0x8 + 0x0 | 4 | load_ovl[].start | u32 | 64 elements |
| 0x88 + i*0x8 + 0x4 | 4 | load_ovl[].size | u32 | 64 elements |
| 0x288 | 4 | compressed | u32 |  |

## struct nvfw_ls_desc_v1 (656 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 4 | head.descriptor_size | u32 |  |
| 0x004 | 4 | head.image_size | u32 |  |
| 0x008 | 4 | head.tools_version | u32 |  |
| 0x00c | 4 | head.app_version | u32 |  |
| 0x010 | 64 | head.date[64] | char |  |
| 0x050 | 4 | head.bootloader_start_offset | u32 |  |
| 0x054 | 4 | head.bootloader_size | u32 |  |
| 0x058 | 4 | head.bootloader_imem_offset | u32 |  |
| 0x05c | 4 | head.bootloader_entry_point | u32 |  |
| 0x060 | 4 | head.app_start_offset | u32 |  |
| 0x064 | 4 | head.app_size | u32 |  |
| 0x068 | 4 | head.app_imem_offset | u32 |  |
| 0x06c | 4 | head.app_imem_entry | u32 |  |
| 0x070 | 4 | head.app_dmem_offset | u32 |  |
| 0x074 | 4 | head.app_resident_code_offset | u32 |  |
| 0x078 | 4 | head.app_resident_code_size | u32 |  |
| 0x07c | 4 | head.app_resident_data_offset | u32 |  |
| 0x080 | 4 | head.app_resident_data_size | u32 |  |
| 0x084 | 4 | nb_imem_overlays | u32 |  |
| 0x088 | 4 | nb_dmem_overlays | u32 |  |
| 0x8c + i*0x8 + 0x0 | 4 | load_ovl[].start | u32 | 64 elements |
| 0x8c + i*0x8 + 0x4 | 4 | load_ovl[].size | u32 | 64 elements |
| 0x28c | 4 | compressed | u32 |  |

## struct nvfw_ls_desc_v2 (656 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 4 | descriptor_size | u32 |  |
| 0x004 | 4 | image_size | u32 |  |
| 0x008 | 4 | tools_version | u32 |  |
| 0x00c | 4 | app_version | u32 |  |
| 0x010 | 64 | date[64] | char |  |
| 0x050 | 4 | secure_bootloader | u32 |  |
| 0x054 | 4 | bootloader_start_offset | u32 |  |
| 0x058 | 4 | bootloader_size | u32 |  |
| 0x05c | 4 | bootloader_imem_offset | u32 |  |
| 0x060 | 4 | bootloader_entry_point | u32 |  |
| 0x064 | 4 | app_start_offset | u32 |  |
| 0x068 | 4 | app_size | u32 |  |
| 0x06c | 4 | app_imem_offset | u32 |  |
| 0x070 | 4 | app_imem_entry | u32 |  |
| 0x074 | 4 | app_dmem_offset | u32 |  |
| 0x078 | 4 | app_resident_code_offset | u32 |  |
| 0x07c | 4 | app_resident_code_size | u32 |  |
| 0x080 | 4 | app_resident_data_offset | u32 |  |
| 0x084 | 4 | app_resident_data_size | u32 |  |
| 0x088 | 4 | nb_imem_overlays | u32 |  |
| 0x08c | 4 | nb_dmem_overlays | u32 |  |
| 0x90 + i*0x8 + 0x0 | 4 | load_ovl[].start | u32 | 64 elements |
| 0x90 + i*0x8 + 0x4 | 4 | load_ovl[].size | u32 | 64 elements |

## struct nvfw_ls_hsbl_bin_hdr (16 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 4 | bin_magic | u32 |  |
| 0x004 | 4 | bin_ver | u32 |  |
| 0x008 | 4 | bin_size | u32 |  |
| 0x00c | 4 | header_offset | u32 |  |

## struct nvfw_ls_hsbl_hdr (28 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 4 | sig_prod_offset | u32 |  |
| 0x004 | 4 | sig_prod_size | u32 |  |
| 0x008 | 4 | patch_loc | u32 |  |
| 0x00c | 4 | patch_sig | u32 |  |
| 0x010 | 4 | meta_data_offset | u32 |  |
| 0x014 | 4 | meta_data_size | u32 |  |
| 0x018 | 4 | num_sig | u32 |  |

## struct nv_pmu_args (44 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 4 | reserved | u32 |  |
| 0x004 | 4 | freq_hz | u32 |  |
| 0x008 | 4 | trace_size | u32 |  |
| 0x00c | 4 | trace_dma_base | u32 |  |
| 0x010 | 2 | trace_dma_base1 | u16 |  |
| 0x012 | 1 | trace_dma_offset | u8 |  |
| | 1 | (hole) | | |
| 0x014 | 4 | trace_dma_idx | u32 |  |
| 0x018 | 1 | secure_mode | _Bool |  |
| 0x019 | 1 | raise_priv_sec | _Bool |  |
| | 2 | (hole) | | |
| 0x01c | 4 | gc6_ctx.dma_base | u32 |  |
| 0x020 | 2 | gc6_ctx.dma_base1 | u16 |  |
| 0x022 | 1 | gc6_ctx.dma_offset | u8 |  |
| | 1 | (hole) | | |
| 0x024 | 2 | gc6_ctx.fb_size | u16 |  |
| 0x026 | 1 | gc6_ctx.dma_idx | u8 |  |
| | 1 | (padding) | | |
| 0x028 | 1 | pad | u8 |  |
| | 3 | (padding) | | |

## struct nv_pmu_init_msg (42 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 1 | hdr.unit_id | u8 |  |
| 0x001 | 1 | hdr.size | u8 |  |
| 0x002 | 1 | hdr.ctrl_flags | u8 |  |
| 0x003 | 1 | hdr.seq_id | u8 |  |
| 0x004 | 1 | msg_type | u8 |  |
| 0x005 | 1 | pad | u8 |  |
| 0x006 | 2 | os_debug_entry_point | u16 |  |
| 0x8 + i*0x6 + 0x0 | 2 | queue_info[].size | u16 | Queue size in bytes; 5 elements |
| 0x8 + i*0x6 + 0x2 | 2 | queue_info[].offset | u16 | DMEM offset of the queue; 5 elements |
| 0x8 + i*0x6 + 0x4 | 1 | queue_info[].index | u8 | Head/tail register index; 5 elements |
| 0x8 + i*0x6 + 0x5 | 1 | queue_info[].pad | u8 | 5 elements |
| 0x026 | 2 | sw_managed_area_offset | u16 |  |
| 0x028 | 2 | sw_managed_area_size | u16 |  |

## struct nv_pmu_acr_init_wpr_region_cmd (16 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 1 | cmd.hdr.unit_id | u8 |  |
| 0x001 | 1 | cmd.hdr.size | u8 |  |
| 0x002 | 1 | cmd.hdr.ctrl_flags | u8 |  |
| 0x003 | 1 | cmd.hdr.seq_id | u8 |  |
| 0x004 | 1 | cmd.cmd_type | u8 |  |
| | 3 | (hole) | | |
| 0x008 | 4 | region_id | u32 |  |
| 0x00c | 4 | wpr_offset | u32 |  |

## struct nv_pmu_acr_init_wpr_region_msg (12 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 1 | msg.hdr.unit_id | u8 |  |
| 0x001 | 1 | msg.hdr.size | u8 |  |
| 0x002 | 1 | msg.hdr.ctrl_flags | u8 |  |
| 0x003 | 1 | msg.hdr.seq_id | u8 |  |
| 0x004 | 1 | msg.msg_type | u8 |  |
| | 3 | (hole) | | |
| 0x008 | 4 | error_code | u32 |  |

## struct nv_pmu_acr_bootstrap_falcon_cmd (16 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 1 | cmd.hdr.unit_id | u8 |  |
| 0x001 | 1 | cmd.hdr.size | u8 |  |
| 0x002 | 1 | cmd.hdr.ctrl_flags | u8 |  |
| 0x003 | 1 | cmd.hdr.seq_id | u8 |  |
| 0x004 | 1 | cmd.cmd_type | u8 |  |
| | 3 | (hole) | | |
| 0x008 | 4 | flags | u32 |  |
| 0x00c | 4 | falcon_id | u32 |  |

## struct nv_pmu_acr_bootstrap_falcon_msg (12 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 1 | msg.hdr.unit_id | u8 |  |
| 0x001 | 1 | msg.hdr.size | u8 |  |
| 0x002 | 1 | msg.hdr.ctrl_flags | u8 |  |
| 0x003 | 1 | msg.hdr.seq_id | u8 |  |
| 0x004 | 1 | msg.msg_type | u8 |  |
| | 3 | (hole) | | |
| 0x008 | 4 | falcon_id | u32 |  |

## struct nv_pmu_acr_bootstrap_multiple_falcons_cmd (28 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 1 | cmd.hdr.unit_id | u8 |  |
| 0x001 | 1 | cmd.hdr.size | u8 |  |
| 0x002 | 1 | cmd.hdr.ctrl_flags | u8 |  |
| 0x003 | 1 | cmd.hdr.seq_id | u8 |  |
| 0x004 | 1 | cmd.cmd_type | u8 |  |
| | 3 | (hole) | | |
| 0x008 | 4 | flags | u32 |  |
| 0x00c | 4 | falcon_mask | u32 |  |
| 0x010 | 4 | use_va_mask | u32 |  |
| 0x014 | 4 | wpr_lo | u32 |  |
| 0x018 | 4 | wpr_hi | u32 |  |

## struct nv_pmu_acr_bootstrap_multiple_falcons_msg (12 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 1 | msg.hdr.unit_id | u8 |  |
| 0x001 | 1 | msg.hdr.size | u8 |  |
| 0x002 | 1 | msg.hdr.ctrl_flags | u8 |  |
| 0x003 | 1 | msg.hdr.seq_id | u8 |  |
| 0x004 | 1 | msg.msg_type | u8 |  |
| | 3 | (hole) | | |
| 0x008 | 4 | falcon_mask | u32 |  |

## struct nv_sec2_args (20 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 4 | freq_hz | u32 |  |
| 0x004 | 4 | falc_trace_size | u32 |  |
| 0x008 | 4 | falc_trace_dma_base | u32 |  |
| 0x00c | 4 | falc_trace_dma_idx | u32 |  |
| 0x010 | 1 | secure_mode | _Bool |  |
| | 3 | (padding) | | |

## struct nv_sec2_init_msg (32 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 1 | hdr.unit_id | u8 |  |
| 0x001 | 1 | hdr.size | u8 |  |
| 0x002 | 1 | hdr.ctrl_flags | u8 |  |
| 0x003 | 1 | hdr.seq_id | u8 |  |
| 0x004 | 1 | msg_type | u8 |  |
| 0x005 | 1 | num_queues | u8 |  |
| 0x006 | 2 | os_debug_entry_point | u16 |  |
| 0x8 + i*0x8 + 0x0 | 4 | queue_info[].offset | u32 | 2 elements |
| 0x8 + i*0x8 + 0x4 | 2 | queue_info[].size | u16 | 2 elements |
| 0x8 + i*0x8 + 0x6 | 1 | queue_info[].index | u8 | Head/tail register index; 2 elements |
| 0x8 + i*0x8 + 0x7 | 1 | queue_info[].id | u8 | 0 command queue, 1 message queue; 2 elements |
| 0x018 | 4 | sw_managed_area_offset | u32 |  |
| 0x01c | 2 | sw_managed_area_size | u16 |  |
| | 2 | (padding) | | |

## struct nv_sec2_init_msg_v1 (64 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 1 | hdr.unit_id | u8 |  |
| 0x001 | 1 | hdr.size | u8 |  |
| 0x002 | 1 | hdr.ctrl_flags | u8 |  |
| 0x003 | 1 | hdr.seq_id | u8 |  |
| 0x004 | 1 | msg_type | u8 |  |
| 0x005 | 1 | num_queues | u8 |  |
| 0x006 | 2 | os_debug_entry_point | u16 |  |
| 0x8 + i*0x8 + 0x0 | 4 | queue_info[].offset | u32 | 2 elements |
| 0x8 + i*0x8 + 0x4 | 2 | queue_info[].size | u16 | 2 elements |
| 0x8 + i*0x8 + 0x6 | 1 | queue_info[].index | u8 | 2 elements |
| 0x8 + i*0x8 + 0x7 | 1 | queue_info[].id | u8 | 2 elements |
| 0x018 | 4 | sw_managed_area_offset | u32 |  |
| 0x01c | 2 | sw_managed_area_size | u16 |  |
| | 2 | (hole) | | |
| 0x020 | 32 | unkn[8] | u32 |  |

## struct nv_sec2_acr_bootstrap_falcon_cmd (16 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 1 | cmd.hdr.unit_id | u8 |  |
| 0x001 | 1 | cmd.hdr.size | u8 |  |
| 0x002 | 1 | cmd.hdr.ctrl_flags | u8 |  |
| 0x003 | 1 | cmd.hdr.seq_id | u8 |  |
| 0x004 | 1 | cmd.cmd_type | u8 |  |
| | 3 | (hole) | | |
| 0x008 | 4 | flags | u32 |  |
| 0x00c | 4 | falcon_id | u32 |  |

## struct nv_sec2_acr_bootstrap_falcon_msg (16 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 1 | msg.hdr.unit_id | u8 |  |
| 0x001 | 1 | msg.hdr.size | u8 |  |
| 0x002 | 1 | msg.hdr.ctrl_flags | u8 |  |
| 0x003 | 1 | msg.hdr.seq_id | u8 |  |
| 0x004 | 1 | msg.msg_type | u8 |  |
| | 3 | (hole) | | |
| 0x008 | 4 | error_code | u32 |  |
| 0x00c | 4 | falcon_id | u32 |  |

## struct nv_sec2_acr_bootstrap_falcon_cmd_v1 (24 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 1 | cmd.hdr.unit_id | u8 |  |
| 0x001 | 1 | cmd.hdr.size | u8 |  |
| 0x002 | 1 | cmd.hdr.ctrl_flags | u8 |  |
| 0x003 | 1 | cmd.hdr.seq_id | u8 |  |
| 0x004 | 1 | cmd.cmd_type | u8 |  |
| | 3 | (hole) | | |
| 0x008 | 4 | flags | u32 |  |
| 0x00c | 4 | falcon_id | u32 |  |
| 0x010 | 4 | unkn08 | u32 |  |
| 0x014 | 4 | unkn0c | u32 |  |

## struct nv_sec2_acr_bootstrap_falcon_msg_v1 (20 bytes)

| Offset | Size | Field | Type | Notes |
|---|---|---|---|---|
| 0x000 | 1 | msg.hdr.unit_id | u8 |  |
| 0x001 | 1 | msg.hdr.size | u8 |  |
| 0x002 | 1 | msg.hdr.ctrl_flags | u8 |  |
| 0x003 | 1 | msg.hdr.seq_id | u8 |  |
| 0x004 | 1 | msg.msg_type | u8 |  |
| | 3 | (hole) | | |
| 0x008 | 4 | error_code | u32 |  |
| 0x00c | 4 | falcon_id | u32 |  |
| 0x010 | 4 | unkn08 | u32 |  |

## struct nvfw_hs_load_header (variable)

| Offset | Size | Field | Notes |
|---|---|---|---|
| 0x000 | 4 | non_sec_code_off | Offset of the non-secure (boot) code in the image |
| 0x004 | 4 | non_sec_code_size | Size of the non-secure code |
| 0x008 | 4 | data_dma_base | Offset of the data segment in the image (DMEM is loaded from here) |
| 0x00c | 4 | data_size | Data size |
| 0x010 | 4 | num_apps | Number of secure applications N |
| 0x014 | 4*N | apps[0..N-1] | Code offset of each app |
| 0x014+4N | 4*N | apps[N..2N-1] | Code size of each app |

## struct nvfw_hs_load_header_v2 (variable)

| Offset | Size | Field | Notes |
|---|---|---|---|
| 0x000 | 4 | os_code_offset | Non-secure code offset |
| 0x004 | 4 | os_code_size | Non-secure code size |
| 0x008 | 4 | os_data_offset | Data offset |
| 0x00c | 4 | os_data_size | Data size |
| 0x010 | 4 | num_apps | Number of apps N |
| 0x014 + i*16 | 4 | app[i].offset | Secure code offset |
| 0x018 + i*16 | 4 | app[i].size | Secure code size |
| 0x01c + i*16 | 4 | app[i].data_offset | App data offset |
| 0x020 + i*16 | 4 | app[i].data_size | App data size |

## HS v2 metadata (12 bytes, at nvfw_hs_header_v2.meta_data_offset)

| Offset | Size | Field | Notes |
|---|---|---|---|
| 0x0 | 4 | fuse_ver | Firmware fuse version (anti-rollback) |
| 0x4 | 4 | engine_id | Engine mask (bit0 SEC2, bit2 NVDEC, bit10 GSP) |
| 0x8 | 4 | ucode_id | Ucode ID used to pick the fuse register |
