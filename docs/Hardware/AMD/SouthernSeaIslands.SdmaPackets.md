# AMD Southern Islands and Sea Islands: SDMA packet fields

Companion of [SouthernSeaIslands.md](SouthernSeaIslands.md), section 10.9. Generated from Linux
`drivers/gpu/drm/amd/amdgpu/iceland_sdma_pkt_open.h` (commit 21eda3ea), the packet definitions of SDMA 2.4 (Topaz/Iceland,
GFX8). Linux and Mesa have no such header for the SDMA 2.0 engines of GFX7. AMD's PAL has one (`sdma20_pkt_struct.h`, branch
`releases/amd-18.40`; not a Linux or Mesa source). Compared field by field with the tables below, it differs only in these
points (everything else matches):

- `src_z`, `dst_z`, `tiled_z`, `linear_z` and `rect_z` of COPY_LINEAR_SUBWIN, COPY_TILED_SUBWIN and COPY_T2T are 12 bits
  (11:0) on SDMA 2.0, 11 bits (10:0) below.
- COPY_T2T word 12 has a `dst_element_size` field (2:0) on SDMA 2.0; it is reserved below. Mesa writes 0 there.
- COND_EXE has no `REFERENCE` word on SDMA 2.0: header, address low, address high, `exec_count` (13:0) in word 3 (4 words).
- INDIRECT has no CSA address words on SDMA 2.0 (4 words: header with `vmid`, base low, base high, `ib_size`), as the radeon
  and amdgpu GFX7 drivers emit it.
- TRAP has no `int_context` word on SDMA 2.0 (header only), as both GFX7 drivers emit it.
- PRE_EXE does not exist on SDMA 2.0.

Field names are those of the SDMA 2.4 header.

Common header word: `op` (bits 7:0) is the opcode and `sub_op` (bits 15:8) the sub-opcode. Opcodes: 0 NOP, 1 COPY, 2 WRITE,
4 INDIRECT, 5 FENCE, 6 TRAP, 7 SEMAPHORE, 8 POLL_REGMEM, 9 COND_EXE, 10 ATOMIC, 11 CONSTANT_FILL, 12 GEN_PTEPDE,
13 TIMESTAMP, 14 SRBM_WRITE, 15 PRE_EXE (the header gives no field layout for ATOMIC and GEN_PTEPDE; GEN_PTEPDE is in main
document section 9.3). COPY sub-opcodes: 0 linear (also broadcast linear with `broadcast` set), 1 tiled (and L2T broadcast with
`broadcast` set), 3 structure (COPY_STRUCT), 4 linear sub-window, 5 tiled sub-window, 6 tile-to-tile (T2T). WRITE sub-opcodes:
0 untiled, 1 tiled. TIMESTAMP sub-opcodes: 0 set, 1 get, 2 get global.

`*_sw` fields are the endian-swap mode of each access (the radeon and amdgpu drivers name word 2 of COPY linear "src/dst
endian swap") and `*_ha` bits a further access attribute; no source gives the value encodings, and both kernel drivers and Mesa
write 0 (no swap). The tiling-information fields (`element_size`, `array_mode`, `mit_mode`, `tilesplit_size`, `bank_w`,
`bank_h`, `num_bank`, `mat_aspt`, `pipe_config`) use the encodings of the tile-mode and macro-tile registers (main document
section 9.8); `element_size` is log2 of the bytes per element.

### COPY_LINEAR

| Word | Name | Field | Bits |
|---|---|---|---|
| 0 | HEADER | `op` | 7:0 |
| 0 | HEADER | `sub_op` | 15:8 |
| 0 | HEADER | `broadcast` | 27 |
| 1 | COUNT | `count` | 21:0 |
| 2 | PARAMETER | `dst_sw` | 17:16 |
| 2 | PARAMETER | `dst_ha` | 22 |
| 2 | PARAMETER | `src_sw` | 25:24 |
| 2 | PARAMETER | `src_ha` | 30 |
| 3 | SRC_ADDR_LO | `src_addr_31_0` | 31:0 |
| 4 | SRC_ADDR_HI | `src_addr_63_32` | 31:0 |
| 5 | DST_ADDR_LO | `dst_addr_31_0` | 31:0 |
| 6 | DST_ADDR_HI | `dst_addr_63_32` | 31:0 |

### COPY_BROADCAST_LINEAR

| Word | Name | Field | Bits |
|---|---|---|---|
| 0 | HEADER | `op` | 7:0 |
| 0 | HEADER | `sub_op` | 15:8 |
| 0 | HEADER | `broadcast` | 27 |
| 1 | COUNT | `count` | 21:0 |
| 2 | PARAMETER | `dst2_sw` | 9:8 |
| 2 | PARAMETER | `dst2_ha` | 14 |
| 2 | PARAMETER | `dst1_sw` | 17:16 |
| 2 | PARAMETER | `dst1_ha` | 22 |
| 2 | PARAMETER | `src_sw` | 25:24 |
| 2 | PARAMETER | `src_ha` | 30 |
| 3 | SRC_ADDR_LO | `src_addr_31_0` | 31:0 |
| 4 | SRC_ADDR_HI | `src_addr_63_32` | 31:0 |
| 5 | DST1_ADDR_LO | `dst1_addr_31_0` | 31:0 |
| 6 | DST1_ADDR_HI | `dst1_addr_63_32` | 31:0 |
| 7 | DST2_ADDR_LO | `dst2_addr_31_0` | 31:0 |
| 8 | DST2_ADDR_HI | `dst2_addr_63_32` | 31:0 |

### COPY_LINEAR_SUBWIN

| Word | Name | Field | Bits |
|---|---|---|---|
| 0 | HEADER | `op` | 7:0 |
| 0 | HEADER | `sub_op` | 15:8 |
| 0 | HEADER | `elementsize` | 31:29 |
| 1 | SRC_ADDR_LO | `src_addr_31_0` | 31:0 |
| 2 | SRC_ADDR_HI | `src_addr_63_32` | 31:0 |
| 3 | DW_3 | `src_x` | 13:0 |
| 3 | DW_3 | `src_y` | 29:16 |
| 4 | DW_4 | `src_z` | 10:0 |
| 4 | DW_4 | `src_pitch` | 29:16 |
| 5 | DW_5 | `src_slice_pitch` | 27:0 |
| 6 | DST_ADDR_LO | `dst_addr_31_0` | 31:0 |
| 7 | DST_ADDR_HI | `dst_addr_63_32` | 31:0 |
| 8 | DW_8 | `dst_x` | 13:0 |
| 8 | DW_8 | `dst_y` | 29:16 |
| 9 | DW_9 | `dst_z` | 10:0 |
| 9 | DW_9 | `dst_pitch` | 29:16 |
| 10 | DW_10 | `dst_slice_pitch` | 27:0 |
| 11 | DW_11 | `rect_x` | 13:0 |
| 11 | DW_11 | `rect_y` | 29:16 |
| 12 | DW_12 | `rect_z` | 10:0 |
| 12 | DW_12 | `dst_sw` | 17:16 |
| 12 | DW_12 | `dst_ha` | 22 |
| 12 | DW_12 | `src_sw` | 25:24 |
| 12 | DW_12 | `src_ha` | 30 |

### COPY_TILED

| Word | Name | Field | Bits |
|---|---|---|---|
| 0 | HEADER | `op` | 7:0 |
| 0 | HEADER | `sub_op` | 15:8 |
| 0 | HEADER | `detile` | 31 |
| 1 | TILED_ADDR_LO | `tiled_addr_31_0` | 31:0 |
| 2 | TILED_ADDR_HI | `tiled_addr_63_32` | 31:0 |
| 3 | DW_3 | `pitch_in_tile` | 10:0 |
| 3 | DW_3 | `height` | 29:16 |
| 4 | DW_4 | `slice_pitch` | 21:0 |
| 5 | DW_5 | `element_size` | 2:0 |
| 5 | DW_5 | `array_mode` | 6:3 |
| 5 | DW_5 | `mit_mode` | 10:8 |
| 5 | DW_5 | `tilesplit_size` | 13:11 |
| 5 | DW_5 | `bank_w` | 16:15 |
| 5 | DW_5 | `bank_h` | 19:18 |
| 5 | DW_5 | `num_bank` | 22:21 |
| 5 | DW_5 | `mat_aspt` | 25:24 |
| 5 | DW_5 | `pipe_config` | 30:26 |
| 6 | DW_6 | `x` | 13:0 |
| 6 | DW_6 | `y` | 29:16 |
| 7 | DW_7 | `z` | 11:0 |
| 7 | DW_7 | `linear_sw` | 17:16 |
| 7 | DW_7 | `tile_sw` | 25:24 |
| 8 | LINEAR_ADDR_LO | `linear_addr_31_0` | 31:0 |
| 9 | LINEAR_ADDR_HI | `linear_addr_63_32` | 31:0 |
| 10 | LINEAR_PITCH | `linear_pitch` | 18:0 |
| 11 | COUNT | `count` | 19:0 |

### COPY_L2T_BROADCAST

| Word | Name | Field | Bits |
|---|---|---|---|
| 0 | HEADER | `op` | 7:0 |
| 0 | HEADER | `sub_op` | 15:8 |
| 0 | HEADER | `videocopy` | 26 |
| 0 | HEADER | `broadcast` | 27 |
| 1 | TILED_ADDR_LO_0 | `tiled_addr0_31_0` | 31:0 |
| 2 | TILED_ADDR_HI_0 | `tiled_addr0_63_32` | 31:0 |
| 3 | TILED_ADDR_LO_1 | `tiled_addr1_31_0` | 31:0 |
| 4 | TILED_ADDR_HI_1 | `tiled_addr1_63_32` | 31:0 |
| 5 | DW_5 | `pitch_in_tile` | 10:0 |
| 5 | DW_5 | `height` | 29:16 |
| 6 | DW_6 | `slice_pitch` | 21:0 |
| 7 | DW_7 | `element_size` | 2:0 |
| 7 | DW_7 | `array_mode` | 6:3 |
| 7 | DW_7 | `mit_mode` | 10:8 |
| 7 | DW_7 | `tilesplit_size` | 13:11 |
| 7 | DW_7 | `bank_w` | 16:15 |
| 7 | DW_7 | `bank_h` | 19:18 |
| 7 | DW_7 | `num_bank` | 22:21 |
| 7 | DW_7 | `mat_aspt` | 25:24 |
| 7 | DW_7 | `pipe_config` | 30:26 |
| 8 | DW_8 | `x` | 13:0 |
| 8 | DW_8 | `y` | 29:16 |
| 9 | DW_9 | `z` | 11:0 |
| 10 | DW_10 | `dst2_sw` | 9:8 |
| 10 | DW_10 | `dst2_ha` | 14 |
| 10 | DW_10 | `linear_sw` | 17:16 |
| 10 | DW_10 | `tile_sw` | 25:24 |
| 11 | LINEAR_ADDR_LO | `linear_addr_31_0` | 31:0 |
| 12 | LINEAR_ADDR_HI | `linear_addr_63_32` | 31:0 |
| 13 | LINEAR_PITCH | `linear_pitch` | 18:0 |
| 14 | COUNT | `count` | 19:0 |

### COPY_T2T

| Word | Name | Field | Bits |
|---|---|---|---|
| 0 | HEADER | `op` | 7:0 |
| 0 | HEADER | `sub_op` | 15:8 |
| 1 | SRC_ADDR_LO | `src_addr_31_0` | 31:0 |
| 2 | SRC_ADDR_HI | `src_addr_63_32` | 31:0 |
| 3 | DW_3 | `src_x` | 13:0 |
| 3 | DW_3 | `src_y` | 29:16 |
| 4 | DW_4 | `src_z` | 10:0 |
| 4 | DW_4 | `src_pitch_in_tile` | 27:16 |
| 5 | DW_5 | `src_slice_pitch` | 21:0 |
| 6 | DW_6 | `src_element_size` | 2:0 |
| 6 | DW_6 | `src_array_mode` | 6:3 |
| 6 | DW_6 | `src_mit_mode` | 10:8 |
| 6 | DW_6 | `src_tilesplit_size` | 13:11 |
| 6 | DW_6 | `src_bank_w` | 16:15 |
| 6 | DW_6 | `src_bank_h` | 19:18 |
| 6 | DW_6 | `src_num_bank` | 22:21 |
| 6 | DW_6 | `src_mat_aspt` | 25:24 |
| 6 | DW_6 | `src_pipe_config` | 30:26 |
| 7 | DST_ADDR_LO | `dst_addr_31_0` | 31:0 |
| 8 | DST_ADDR_HI | `dst_addr_63_32` | 31:0 |
| 9 | DW_9 | `dst_x` | 13:0 |
| 9 | DW_9 | `dst_y` | 29:16 |
| 10 | DW_10 | `dst_z` | 10:0 |
| 10 | DW_10 | `dst_pitch_in_tile` | 27:16 |
| 11 | DW_11 | `dst_slice_pitch` | 21:0 |
| 12 | DW_12 | `dst_array_mode` | 6:3 |
| 12 | DW_12 | `dst_mit_mode` | 10:8 |
| 12 | DW_12 | `dst_tilesplit_size` | 13:11 |
| 12 | DW_12 | `dst_bank_w` | 16:15 |
| 12 | DW_12 | `dst_bank_h` | 19:18 |
| 12 | DW_12 | `dst_num_bank` | 22:21 |
| 12 | DW_12 | `dst_mat_aspt` | 25:24 |
| 12 | DW_12 | `dst_pipe_config` | 30:26 |
| 13 | DW_13 | `rect_x` | 13:0 |
| 13 | DW_13 | `rect_y` | 29:16 |
| 14 | DW_14 | `rect_z` | 10:0 |
| 14 | DW_14 | `dst_sw` | 17:16 |
| 14 | DW_14 | `src_sw` | 25:24 |

### COPY_TILED_SUBWIN

| Word | Name | Field | Bits |
|---|---|---|---|
| 0 | HEADER | `op` | 7:0 |
| 0 | HEADER | `sub_op` | 15:8 |
| 0 | HEADER | `detile` | 31 |
| 1 | TILED_ADDR_LO | `tiled_addr_31_0` | 31:0 |
| 2 | TILED_ADDR_HI | `tiled_addr_63_32` | 31:0 |
| 3 | DW_3 | `tiled_x` | 13:0 |
| 3 | DW_3 | `tiled_y` | 29:16 |
| 4 | DW_4 | `tiled_z` | 10:0 |
| 4 | DW_4 | `pitch_in_tile` | 27:16 |
| 5 | DW_5 | `slice_pitch` | 21:0 |
| 6 | DW_6 | `element_size` | 2:0 |
| 6 | DW_6 | `array_mode` | 6:3 |
| 6 | DW_6 | `mit_mode` | 10:8 |
| 6 | DW_6 | `tilesplit_size` | 13:11 |
| 6 | DW_6 | `bank_w` | 16:15 |
| 6 | DW_6 | `bank_h` | 19:18 |
| 6 | DW_6 | `num_bank` | 22:21 |
| 6 | DW_6 | `mat_aspt` | 25:24 |
| 6 | DW_6 | `pipe_config` | 30:26 |
| 7 | LINEAR_ADDR_LO | `linear_addr_31_0` | 31:0 |
| 8 | LINEAR_ADDR_HI | `linear_addr_63_32` | 31:0 |
| 9 | DW_9 | `linear_x` | 13:0 |
| 9 | DW_9 | `linear_y` | 29:16 |
| 10 | DW_10 | `linear_z` | 10:0 |
| 10 | DW_10 | `linear_pitch` | 29:16 |
| 11 | DW_11 | `linear_slice_pitch` | 27:0 |
| 12 | DW_12 | `rect_x` | 13:0 |
| 12 | DW_12 | `rect_y` | 29:16 |
| 13 | DW_13 | `rect_z` | 10:0 |
| 13 | DW_13 | `linear_sw` | 17:16 |
| 13 | DW_13 | `tile_sw` | 25:24 |

### COPY_STRUCT

| Word | Name | Field | Bits |
|---|---|---|---|
| 0 | HEADER | `op` | 7:0 |
| 0 | HEADER | `sub_op` | 15:8 |
| 0 | HEADER | `detile` | 31 |
| 1 | SB_ADDR_LO | `sb_addr_31_0` | 31:0 |
| 2 | SB_ADDR_HI | `sb_addr_63_32` | 31:0 |
| 3 | START_INDEX | `start_index` | 31:0 |
| 4 | COUNT | `count` | 31:0 |
| 5 | DW_5 | `stride` | 10:0 |
| 5 | DW_5 | `struct_sw` | 17:16 |
| 5 | DW_5 | `struct_ha` | 22 |
| 5 | DW_5 | `linear_sw` | 25:24 |
| 5 | DW_5 | `linear_ha` | 30 |
| 6 | LINEAR_ADDR_LO | `linear_addr_31_0` | 31:0 |
| 7 | LINEAR_ADDR_HI | `linear_addr_63_32` | 31:0 |

### WRITE_UNTILED

| Word | Name | Field | Bits |
|---|---|---|---|
| 0 | HEADER | `op` | 7:0 |
| 0 | HEADER | `sub_op` | 15:8 |
| 1 | DST_ADDR_LO | `dst_addr_31_0` | 31:0 |
| 2 | DST_ADDR_HI | `dst_addr_63_32` | 31:0 |
| 3 | DW_3 | `count` | 21:0 |
| 3 | DW_3 | `sw` | 25:24 |
| 4 | DATA0 | `data0` | 31:0 |

### WRITE_TILED

| Word | Name | Field | Bits |
|---|---|---|---|
| 0 | HEADER | `op` | 7:0 |
| 0 | HEADER | `sub_op` | 15:8 |
| 1 | DST_ADDR_LO | `dst_addr_31_0` | 31:0 |
| 2 | DST_ADDR_HI | `dst_addr_63_32` | 31:0 |
| 3 | DW_3 | `pitch_in_tile` | 10:0 |
| 3 | DW_3 | `height` | 29:16 |
| 4 | DW_4 | `slice_pitch` | 21:0 |
| 5 | DW_5 | `element_size` | 2:0 |
| 5 | DW_5 | `array_mode` | 6:3 |
| 5 | DW_5 | `mit_mode` | 10:8 |
| 5 | DW_5 | `tilesplit_size` | 13:11 |
| 5 | DW_5 | `bank_w` | 16:15 |
| 5 | DW_5 | `bank_h` | 19:18 |
| 5 | DW_5 | `num_bank` | 22:21 |
| 5 | DW_5 | `mat_aspt` | 25:24 |
| 5 | DW_5 | `pipe_config` | 30:26 |
| 6 | DW_6 | `x` | 13:0 |
| 6 | DW_6 | `y` | 29:16 |
| 7 | DW_7 | `z` | 11:0 |
| 7 | DW_7 | `sw` | 25:24 |
| 8 | COUNT | `count` | 21:0 |
| 9 | DATA0 | `data0` | 31:0 |

### WRITE_INCR

| Word | Name | Field | Bits |
|---|---|---|---|
| 0 | HEADER | `op` | 7:0 |
| 0 | HEADER | `sub_op` | 15:8 |
| 1 | DST_ADDR_LO | `dst_addr_31_0` | 31:0 |
| 2 | DST_ADDR_HI | `dst_addr_63_32` | 31:0 |
| 3 | MASK_DW0 | `mask_dw0` | 31:0 |
| 4 | MASK_DW1 | `mask_dw1` | 31:0 |
| 5 | INIT_DW0 | `init_dw0` | 31:0 |
| 6 | INIT_DW1 | `init_dw1` | 31:0 |
| 7 | INCR_DW0 | `incr_dw0` | 31:0 |
| 8 | INCR_DW1 | `incr_dw1` | 31:0 |
| 9 | COUNT | `count` | 18:0 |

### INDIRECT

| Word | Name | Field | Bits |
|---|---|---|---|
| 0 | HEADER | `op` | 7:0 |
| 0 | HEADER | `sub_op` | 15:8 |
| 0 | HEADER | `vmid` | 19:16 |
| 1 | BASE_LO | `ib_base_31_0` | 31:0 |
| 2 | BASE_HI | `ib_base_63_32` | 31:0 |
| 3 | IB_SIZE | `ib_size` | 19:0 |
| 4 | CSA_ADDR_LO | `csa_addr_31_0` | 31:0 |
| 5 | CSA_ADDR_HI | `csa_addr_63_32` | 31:0 |

### SEMAPHORE

| Word | Name | Field | Bits |
|---|---|---|---|
| 0 | HEADER | `op` | 7:0 |
| 0 | HEADER | `sub_op` | 15:8 |
| 0 | HEADER | `write_one` | 29 |
| 0 | HEADER | `signal` | 30 |
| 0 | HEADER | `mailbox` | 31 |
| 1 | ADDR_LO | `addr_31_0` | 31:0 |
| 2 | ADDR_HI | `addr_63_32` | 31:0 |

### FENCE

| Word | Name | Field | Bits |
|---|---|---|---|
| 0 | HEADER | `op` | 7:0 |
| 0 | HEADER | `sub_op` | 15:8 |
| 1 | ADDR_LO | `addr_31_0` | 31:0 |
| 2 | ADDR_HI | `addr_63_32` | 31:0 |
| 3 | DATA | `data` | 31:0 |

### SRBM_WRITE

| Word | Name | Field | Bits |
|---|---|---|---|
| 0 | HEADER | `op` | 7:0 |
| 0 | HEADER | `sub_op` | 15:8 |
| 0 | HEADER | `byte_en` | 31:28 |
| 1 | ADDR | `addr` | 15:0 |
| 2 | DATA | `data` | 31:0 |

### PRE_EXE

| Word | Name | Field | Bits |
|---|---|---|---|
| 0 | HEADER | `op` | 7:0 |
| 0 | HEADER | `sub_op` | 15:8 |
| 0 | HEADER | `dev_sel` | 23:16 |
| 1 | EXEC_COUNT | `exec_count` | 13:0 |

### COND_EXE

| Word | Name | Field | Bits |
|---|---|---|---|
| 0 | HEADER | `op` | 7:0 |
| 0 | HEADER | `sub_op` | 15:8 |
| 1 | ADDR_LO | `addr_31_0` | 31:0 |
| 2 | ADDR_HI | `addr_63_32` | 31:0 |
| 3 | REFERENCE | `reference` | 31:0 |
| 4 | EXEC_COUNT | `exec_count` | 13:0 |

### CONSTANT_FILL

| Word | Name | Field | Bits |
|---|---|---|---|
| 0 | HEADER | `op` | 7:0 |
| 0 | HEADER | `sub_op` | 15:8 |
| 0 | HEADER | `sw` | 17:16 |
| 0 | HEADER | `fillsize` | 31:30 |
| 1 | DST_ADDR_LO | `dst_addr_31_0` | 31:0 |
| 2 | DST_ADDR_HI | `dst_addr_63_32` | 31:0 |
| 3 | DATA | `src_data_31_0` | 31:0 |
| 4 | COUNT | `count` | 21:0 |

### POLL_REGMEM

| Word | Name | Field | Bits |
|---|---|---|---|
| 0 | HEADER | `op` | 7:0 |
| 0 | HEADER | `sub_op` | 15:8 |
| 0 | HEADER | `hdp_flush` | 26 |
| 0 | HEADER | `func` | 30:28 |
| 0 | HEADER | `mem_poll` | 31 |
| 1 | ADDR_LO | `addr_31_0` | 31:0 |
| 2 | ADDR_HI | `addr_63_32` | 31:0 |
| 3 | VALUE | `value` | 31:0 |
| 4 | MASK | `mask` | 31:0 |
| 5 | DW5 | `interval` | 15:0 |
| 5 | DW5 | `retry_count` | 27:16 |

### TIMESTAMP_SET

| Word | Name | Field | Bits |
|---|---|---|---|
| 0 | HEADER | `op` | 7:0 |
| 0 | HEADER | `sub_op` | 15:8 |
| 1 | INIT_DATA_LO | `init_data_31_0` | 31:0 |
| 2 | INIT_DATA_HI | `init_data_63_32` | 31:0 |

### TIMESTAMP_GET

| Word | Name | Field | Bits |
|---|---|---|---|
| 0 | HEADER | `op` | 7:0 |
| 0 | HEADER | `sub_op` | 15:8 |
| 1 | WRITE_ADDR_LO | `write_addr_31_3` | 31:3 |
| 2 | WRITE_ADDR_HI | `write_addr_63_32` | 31:0 |

### TIMESTAMP_GET_GLOBAL

| Word | Name | Field | Bits |
|---|---|---|---|
| 0 | HEADER | `op` | 7:0 |
| 0 | HEADER | `sub_op` | 15:8 |
| 1 | WRITE_ADDR_LO | `write_addr_31_3` | 31:3 |
| 2 | WRITE_ADDR_HI | `write_addr_63_32` | 31:0 |

### TRAP

| Word | Name | Field | Bits |
|---|---|---|---|
| 0 | HEADER | `op` | 7:0 |
| 0 | HEADER | `sub_op` | 15:8 |
| 1 | INT_CONTEXT | `int_context` | 27:0 |

### NOP

| Word | Name | Field | Bits |
|---|---|---|---|
| 0 | HEADER | `op` | 7:0 |
| 0 | HEADER | `sub_op` | 15:8 |
| 0 | HEADER | `count` | 29:16 |
