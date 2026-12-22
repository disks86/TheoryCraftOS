# Intel Gen6 Sandy Bridge: video decode, encode and the media pipeline

Companion to [Gen6SandyBridge.md](Gen6SandyBridge.md), sections 13.1 and 13.2. It describes how a driver programs the multi-format
codec engine (MFX) on the video ring for decoding AVC (H.264), MPEG-2 and VC-1, how AVC encoding splits between motion estimation
kernels on the render engine (VME) and the bitstream packer on the video ring (PAK), and how the media pipeline of the render engine
is set up. The command layouts, bit by bit, are in [Gen6SandyBridge.Commands.md](Gen6SandyBridge.Commands.md); this file gives the
order of the commands, the values that go into their fields and the sizes of the buffers they point to.

Sources (all facts below come from these unless another source is named beside them):

- intel-vaapi-driver (the VA-API driver for Intel generations 4 to 9), `src/gen6_mfd.c` (decode), `src/gen6_mfc.c` and
  `src/gen6_mfc_common.c` (PAK), `src/gen6_vme.c` (motion estimation), `src/i965_gpe_utils.c` (media pipeline helpers),
  `src/i965_decoder_utils.c` (bitstream offsets, reference lists), `src/i965_defines.h` (opcodes and enumerations),
  `src/i965_device_info.c` (the Sandy Bridge capability record), `src/intel_batchbuffer.c` (flushes on the video ring). This is the
  production media driver for Sandy Bridge.
- Intel, "Intel OpenSource HD Graphics Programmer's Reference Manual (PRM) for the 2011 Intel Core Processor Family" (May 2011,
  the Sandy Bridge PRM): Volume 1 Part 4 "Video Codec Engine" (VCS registers and MI commands), Volume 2 Part 2 "Media" (media
  pipeline, MEDIA_VFE_STATE, interface descriptors, thread payload), Volume 1 Part 2 section 5.3 (programming notes).

Where the PRM and the driver differ, both are given.

## 1. What the hardware does

| Codec | Profiles the driver exposes | Level | Notes |
|-------|----------------------------|-------|-------|
| MPEG-2 | Simple, Main | VLD (bitstream) decode | Only the pre-deblocking output is written. |
| VC-1 | Simple, Main, Advanced | VLD decode | The driver supports progressive pictures only (interlaced frame and field pictures are rejected). |
| AVC (H.264) | Constrained Baseline, Main, High (and decoding of Stereo High) | VLD decode | 4:2:0 and monochrome only; 4:2:2 and 4:4:4 are not decoded by this engine. |
| AVC | Constrained Baseline, Main, High | Encode | Progressive frames only; CQP, CBR and VBR rate control (CBR/VBR by re-encoding the frame, section 5.6). |

- Maximum picture size the driver allows: 2048 x 2048. The AVC image state holds the width and height in macroblocks in 8-bit
  fields and the frame size in macroblocks in a 15-bit field; the product of width and height in macroblocks must not have bit 15 set.
- All decoded pictures are NV12 (planar 4:2:0, chroma interleaved U then V) in Y-major tiled memory. The engine cannot write a
  linear surface.
- The inverse-transform (IT) decode level exists in the command set (MFD_IT_OBJECT) but no driver uses it on this generation.
- The media pipeline of the render engine no longer has the fixed-function MPEG-2 VLD and AVC/VC-1 IT units of earlier generations
  (PRM Vol. 2 Part 2, section 1.3.1.1): on Sandy Bridge all codec work is on the video ring, and the media pipeline only runs
  general-purpose kernels (post-processing, encoding motion estimation).

## 2. Common rules for the video ring

### 2.1 Opcodes

Every MFX command has command type 3 and a header `(3 << 29) | (pipeline << 27) | (opcode << 24) | (sub-opcode A << 21) |
(sub-opcode B << 16) | (dword count - 2)`, with pipeline 2 for MFX:

| Command | Opcode, A, B | Dwords | Used for |
|---------|--------------|--------|----------|
| MFX_PIPE_MODE_SELECT | 0, 0, 0 | 4 | all |
| MFX_SURFACE_STATE | 0, 0, 1 | 6 | all |
| MFX_PIPE_BUF_ADDR_STATE | 0, 0, 2 | 24 | all |
| MFX_IND_OBJ_BASE_ADDR_STATE | 0, 0, 3 | 11 | all |
| MFX_BSP_BUF_BASE_ADDR_STATE | 0, 0, 4 | 4 | all |
| MFX_AVC_IMG_STATE | 1, 0, 0 | 13 | AVC |
| MFX_AVC_QM_STATE | 1, 0, 1 | 2 + matrices | AVC |
| MFX_AVC_DIRECTMODE_STATE | 1, 0, 2 | 69 | AVC |
| MFX_AVC_SLICE_STATE | 1, 0, 3 | 11 | AVC |
| MFX_AVC_REF_IDX_STATE | 1, 0, 4 | 10 | AVC |
| MFX_AVC_WEIGHTOFFSET_STATE | 1, 0, 5 | 98 | AVC |
| MFD_AVC_BSD_OBJECT | 1, 1, 8 | 6 | AVC decode |
| MFC_AVC_FQM_STATE | 1, 2, 2 | 113 | AVC encode |
| MFC_AVC_INSERT_OBJECT | 1, 2, 8 | 2 + data | AVC encode |
| MFC_AVC_PAK_OBJECT | 1, 2, 9 | 11 | AVC encode |
| MFX_VC1_PIC_STATE | 2, 0, 0 | 6 | VC-1 |
| MFX_VC1_PRED_PIPE_STATE | 2, 0, 1 | 7 | VC-1 |
| MFX_VC1_DIRECTMODE_STATE | 2, 0, 2 | 3 | VC-1 |
| MFD_VC1_BSD_OBJECT | 2, 1, 8 | 4 | VC-1 |
| MFX_MPEG2_PIC_STATE | 3, 0, 0 | 4 | MPEG-2 |
| MFX_MPEG2_QM_STATE | 3, 0, 1 | 18 | MPEG-2 |
| MFD_MPEG2_BSD_OBJECT | 3, 1, 8 | 5 | MPEG-2 |

The intel-vaapi-driver writes the AVC slice state as 11 dwords. The Mesa description gives the command a length of 10 dwords but
defines fields up to dword 10; dwords 7 to 10 are zero in decoding and hold rate-control settings in encoding (section 5.3).

Enumerations: codec (standard select) MPEG-2 = 0, VC-1 = 1, AVC = 2; decode = 0, encode = 1; VLD mode = 0, IT mode = 1; surface
format planar 4:2:0 8-bit = 4, monochrome = 12.

### 2.2 Flushes and batches

- Put every video batch in the video ring (VCS); the kernel side (wake-up sequence, breadcrumbs) is in the main document, section
  10.3.
- Start each picture with MI_FLUSH_DW with bit 7 (video pipeline cache invalidate) set. The driver uses the 4-dword form of
  MI_FLUSH_DW (header `0x13000002`) with no post-sync operation for this.
- MI_FLUSH_DW (PRM Vol. 1 Part 4, section 1.2.7): bit 7 invalidates the video cache at the end of the flush; bit 18 invalidates
  the TLBs, and is honoured only when the post-sync operation (bits 15:14) is 1 (write immediate) or 3 (write the timestamp);
  bit 21 makes the address an index into the hardware status page (the per-process page when the batch is non-secure and the
  per-process address space bit is set); bit 8 raises the sync-completion interrupt; bit 17 clears GFDT-marked lines from the
  LLC (needs a store); dword 1 bit 2 selects the GGTT (1) or PPGTT (0) for the store. Post-sync 3 writes the 32-bit timestamp in
  units of 640 ns with the upper dword zero.
- PRM requirement for this generation: an MI_NOOP with its "identification number write" bit set must follow the last MI_FLUSH_DW
  before the ring runs empty (head equal to tail). Early steppings (A) cannot write a qword when address bit 5 is set.
- The video engine has no hardware context: each batch programs the whole MFX state.
- The driver submits every picture as one batch, and an encode picture as a batch that chains to a second-level batch of slice
  commands with MI_BATCH_BUFFER_START (bit 8 set, the same address space as the first level).

### 2.3 Buffer addresses

Every address field in MFX_PIPE_BUF_ADDR_STATE, MFX_BSP_BUF_BASE_ADDR_STATE and MFX_IND_OBJ_BASE_ADDR_STATE is a graphics address
of a buffer bound for the video engine; write 0 for an unused buffer. The decoder writes the pre- and post-deblocking outputs and
every row-store buffer; reference pictures are only read.

## 3. Decoding

### 3.1 Order of commands for one picture

1. MI_FLUSH_DW with the video-cache invalidate (section 2.2).
2. MFX_PIPE_MODE_SELECT.
3. MFX_SURFACE_STATE for the decoded picture.
4. MFX_PIPE_BUF_ADDR_STATE.
5. MFX_BSP_BUF_BASE_ADDR_STATE.
6. The codec's picture state: AVC: MFX_AVC_IMG_STATE, MFX_AVC_QM_STATE (only when the stream carries scaling matrices),
   MFX_AVC_DIRECTMODE_STATE. VC-1: MFX_VC1_PIC_STATE, MFX_VC1_PRED_PIPE_STATE, MFX_VC1_DIRECTMODE_STATE. MPEG-2:
   MFX_MPEG2_PIC_STATE, MFX_MPEG2_QM_STATE (only for the matrices that were loaded).
7. For each buffer of slice data: MFX_IND_OBJ_BASE_ADDR_STATE pointing at it, then for each slice in it the slice state and the
   BSD object (sections 3.4 to 3.6).
8. AVC only: a final "phantom" slice (section 3.4).
9. End of batch; the kernel appends its flush and breadcrumb.

### 3.2 Common commands

MFX_PIPE_MODE_SELECT, decode:

| Dword | Bits | Value |
|-------|------|-------|
| 1 | 1:0 | codec (2.1) |
| 1 | 4 | 0 = decode |
| 1 | 5 | 0 (stitch mode off) |
| 1 | 7 | 0 (the driver calls the bit "TLB prefetch disable"; Mesa's description names it "ZLR TLB prefetch enable") |
| 1 | 8 | pre-deblocking output enable |
| 1 | 9 | post-deblocking output enable |
| 1 | 10 | 0 (stream-out off) |
| 1 | 16 | 0 = VLD |
| 2 | 0 | 1 = always compute the AVC loop-filter boundary strength (the driver sets it for every codec) |
| 2 | 4:2 | per error class (CABAC/CAVLC decode, macroblock data, MV/POC table) 0 = stop decoding on that error, 1 = continue; the driver writes 0 |
| 2 | 6 | 1 (Mesa's description: clock-gate enable at slice level; the driver comments the bit as "must be 1") |
| 3 | | 0 |

Which output is enabled: AVC enables post-deblocking (and disables pre-deblocking) when any slice of the picture has
`disable_deblocking_filter_idc` other than 1, otherwise the reverse; VC-1 enables post-deblocking when the loop filter is on, else
pre-deblocking; MPEG-2 always pre-deblocking only.

MFX_SURFACE_STATE (dword 1 is 0; dword 5 is 0):

| Dword | Bits | Value |
|-------|------|-------|
| 2 | 31:19 | height in pixels - 1 |
| 2 | 18:6 | width in pixels - 1 |
| 3 | 31:28 | surface format: 4 (planar 4:2:0) |
| 3 | 27 | 1: chroma is interleaved (NV12) |
| 3 | 19:3 | pitch in bytes - 1 |
| 3 | 1 | 1: tiled (must be set) |
| 3 | 0 | 1: Y-major tiling |
| 4 | 12:0 | Y offset of the chroma plane in rows (the luma plane's allocated height); the X offset (bits 28:16) is 0 |

MFX_PIPE_BUF_ADDR_STATE, decode (24 dwords):

| Dword | Buffer |
|-------|--------|
| 1 | pre-deblocking output (the decoded surface when deblocking is off; else 0) |
| 2 | post-deblocking output (the decoded surface when deblocking is on; else 0) |
| 3 | 0 (encode: uncompressed source picture) |
| 4 | 0 (encode: stream-out buffer) |
| 5 | intra row store |
| 6 | deblocking-filter row store |
| 7 to 22 | reference pictures 0 to 15 (frame store slots; 0 when unused) |
| 23 | 0 (encode: macroblock status buffer) |

MFX_BSP_BUF_BASE_ADDR_STATE (4 dwords): dword 1 bitstream-parser / MPC row store, dword 2 MPR row store, dword 3 VC-1 bit-plane
buffer.

MFX_IND_OBJ_BASE_ADDR_STATE, decode (11 dwords): dword 1 the base of the buffer holding the slice data; every other dword 0 (the
upper bounds and the MV, IT coefficient, IT deblocking and PAK-BSE objects are not used in VLD decoding).

Scratch buffer sizes, with `w` and `h` the picture width and height in macroblocks:

| Buffer | AVC | VC-1 | MPEG-2 |
|--------|-----|------|--------|
| Intra row store | 64 * w bytes | not used | not used |
| Deblocking-filter row store | 4 * 64 * w bytes | 7 * 64 * w bytes | not used |
| Bitstream-parser / MPC row store | 96 * w bytes | 96 * w bytes | 96 * w bytes |
| MPR row store | 64 * w bytes | not used | not used |
| Direct-mode motion vectors, per picture | 64 * 128 * h bytes (top), and as much again for the bottom field | 64 * 128 * h bytes | not used |
| VC-1 bit plane | not used | (w + 1) / 2 * h bytes | not used |

The direct-mode buffers are sized as if the picture were 128 macroblocks wide, whatever its real width: the hardware addresses them
that way. They belong to a picture and are kept with it for as long as it is used as a reference.

### 3.3 Reference frame stores

AVC and VC-1 address references through 16 frame-store slots (dwords 7 to 22 of MFX_PIPE_BUF_ADDR_STATE, and the slot pairs of
MFX_AVC_DIRECTMODE_STATE). The driver keeps a table from surface to slot, reusing the slot of a surface that is still a
reference and filling free slots with new ones. A slot that is not filled must hold 0, and no command may refer to it: binding a
reference index to an empty slot hangs the engine, so the driver forces the reference counts of a P or B slice to 0 when no
reference surfaces are bound.

### 3.4 AVC

MFX_AVC_IMG_STATE (13 dwords; dwords 5 to 12 are 0 for decoding):

| Dword | Bits | Value |
|-------|------|-------|
| 1 | 14:0 | w * h (the driver masks it to 15 bits; Mesa's description gives bits 15:0) |
| 2 | 7:0 / 23:16 | w / h (frame height in macroblocks, also for field pictures) |
| 3 | 7:0 | 16 (the driver's value for the current frame-store ID) |
| 3 | 9:8 | picture structure: 0 frame, 1 top field, 3 bottom field |
| 3 | 10 | scaling matrices present (0: use the built-in flat matrices) |
| 3 | 12 | 1 (the driver documents it as a hardware requirement; the Mesa description names the bit "monochrome PWT decoding mode") |
| 3 | 20:16 | `chroma_qp_index_offset` (5 bits, two's complement) |
| 3 | 28:24 | `second_chroma_qp_index_offset` |
| 4 | 0 | field picture |
| 4 | 1 | MBAFF frame (`mb_adaptive_frame_field_flag` and not a field picture) |
| 4 | 2 | `frame_mbs_only_flag` |
| 4 | 3 | `transform_8x8_mode_flag` |
| 4 | 4 | `direct_8x8_inference_flag` |
| 4 | 5 | `constrained_intra_pred_flag` |
| 4 | 6 | 1 when the picture is not a reference |
| 4 | 7 | 1 = CABAC |
| 4 | 11:10 | `chroma_format_idc` (0 or 1 only) |

MFX_AVC_QM_STATE: dword 1 bits 7:0 = which lists follow (0x3F: the six 4x4 lists; 0xFF: also the two 8x8 lists when
`transform_8x8_mode_flag` is set), bits 15:8 = lists for which the built-in default is used (the driver writes 0). Then six 4x4
lists of 16 bytes (intra Y, Cb, Cr, inter Y, Cb, Cr) and, if announced, two 8x8 lists of 64 bytes (intra Y, inter Y), copied
unchanged from the VA-API matrix buffer. The command is left out when the picture has no scaling matrices.

MFX_AVC_DIRECTMODE_STATE (69 dwords): dwords 1 to 32 are the direct-mode MV buffers of the 16 frame stores, two per store (top,
bottom; for a frame decoded without a separate bottom buffer the top buffer is given twice), 0 for empty stores; dwords 33 and 34
those of the current picture; dwords 35 to 66 the picture order counts of the 16 stores (top, bottom); dwords 67 and 68 those of
the current picture.

MFX_AVC_SLICE_STATE, decode (11 dwords; dwords 7 to 10 are 0):

| Dword | Bits | Value |
|-------|------|-------|
| 1 | 3:0 | slice type: P = 0, B = 1, I = 2 (SP and SI decode as P and I) |
| 2 | 2:0 | luma log2 weight denominator |
| 2 | 10:8 | chroma log2 weight denominator |
| 2 | 21:16 | number of active list-0 references (0 for I slices) |
| 2 | 29:24 | number of active list-1 references (B only) |
| 3 | 3:0 | `slice_alpha_c0_offset_div2` (4-bit two's complement) |
| 3 | 11:8 | `slice_beta_offset_div2` |
| 3 | 21:16 | slice QP (26 + `pic_init_qp_minus26` + `slice_qp_delta`) |
| 3 | 25:24 | `cabac_init_idc` |
| 3 | 28:27 | `disable_deblocking_filter_idc` |
| 3 | 29 | `direct_spatial_mv_pred_flag` |
| 3 | 31:30 | weighted prediction: `weighted_pred_flag` for P, `weighted_bipred_idc` for B |
| 4 | 14:0 | first macroblock number of the slice |
| 4 | 23:16 | its horizontal position in macroblocks |
| 4 | 31:24 | its vertical position in macroblocks (in an MBAFF frame: in macroblock pairs times 2) |
| 5 | 7:0 / 23:16 | horizontal / vertical position of the first macroblock of the next slice (for the last slice: 0 and the picture height in macroblocks, field height for a field picture) |
| 6 | 19 | 1 on the last slice of the picture |

With implicit weighted bi-prediction (`weighted_bipred_idc` = 2) both denominators are written as 5.

MFX_AVC_REF_IDX_STATE (10 dwords), sent once for list 0 on P slices and once each for lists 0 and 1 on B slices, not on I slices:
dword 1 = list number; dwords 2 to 9 hold 32 one-byte entries, entry n in byte n. Each entry: bit 6 = long-term reference, bit 5 =
the entry refers to a whole frame (not one field), bits 4:1 = frame-store slot, bit 0 = bottom field. Unused entries are 0xFF. An
entry whose picture is not in any slot is written with bit 7 set.

MFX_AVC_WEIGHTOFFSET_STATE (98 dwords): dword 1 = list number; then 32 entries of six signed 16-bit values (luma weight, luma
offset, Cb weight, Cb offset, Cr weight, Cr offset). Sent for P slices with `weighted_pred_flag` (list 0) and for B slices with
`weighted_bipred_idc` = 1 (lists 0 and 1).

MFD_AVC_BSD_OBJECT (6 dwords):

| Dword | Bits | Value |
|-------|------|-------|
| 1 | 21:0 | slice data size in bytes minus the byte offset of the slice data within it |
| 2 | 28:0 | byte offset of the slice data in the indirect buffer |
| 3 | | 0 |
| 4 | 2:0 | 7 - (bit offset of the first macroblock & 7) |
| 4 | 6 | 1 |
| 4 | 7 | 1 |
| 4 | 31:16 | (bit offset of the first macroblock) / 8 |
| 5 | | 0 |

The bit offset of the first macroblock is counted from the slice header start, after removing emulation-prevention bytes the
driver finds in the header; with CABAC it is rounded up to a byte boundary (the `cabac_alignment_one_bit` padding).

Phantom slices: the hardware must see slices that cover the whole picture.

- If the first slice of the picture does not start at macroblock 0, emit before it a slice state whose position is 0 and whose
  "next slice" position is that of the first real slice, followed by an MFD_AVC_BSD_OBJECT whose dwords are all 0.
- After the last slice always emit a slice state for a slice that starts at vertical position = picture height in macroblocks,
  horizontal position 0, first macroblock number = w * h (divided by 2 for a field picture), next position 0, followed by an
  all-zero MFD_AVC_BSD_OBJECT.

### 3.5 MPEG-2

MFX_MPEG2_PIC_STATE (4 dwords):

| Dword | Bits | Value |
|-------|------|-------|
| 1 | 6 | `alternate_scan` |
| 1 | 7 | `intra_vlc_format` |
| 1 | 8 | `q_scale_type` |
| 1 | 9 | `concealment_motion_vectors` |
| 1 | 10 | `frame_pred_frame_dct` |
| 1 | 11 | top field first; for a field picture the driver computes it from whether this is the first field and which field it is |
| 1 | 13:12 | `picture_structure` (1 top field, 2 bottom field, 3 frame) |
| 1 | 15:14 | `intra_dc_precision` |
| 1 | 19:16, 23:20, 27:24, 31:28 | `f_code[0][0]`, `f_code[0][1]`, `f_code[1][0]`, `f_code[1][1]` |
| 2 | 10:9 | `picture_coding_type` (1 I, 2 P, 3 B): the driver writes the type shifted left by 9; Mesa's description gives the field as bits 10:0 |
| 3 | 7:0 / 23:16 | w / h in macroblocks (h of the field for field pictures) |

MFX_MPEG2_QM_STATE (18 dwords), sent once per loaded matrix: dword 1 = 0 for the intra matrix, 1 for the non-intra matrix; dwords
2 to 17 = the 64 matrix bytes in raster order (the driver converts the zig-zag order of the bitstream).

MFD_MPEG2_BSD_OBJECT (5 dwords), one per slice:

| Dword | Bits | Value |
|-------|------|-------|
| 1 | 16:0 | slice data size - (macroblock bit offset / 8) |
| 2 | 28:0 | slice data offset + (macroblock bit offset / 8) |
| 3 | 2:0 | macroblock bit offset & 7 |
| 3 | 3 | last slice of the picture |
| 3 | 5 | last slice of the picture |
| 3 | 15:8 | macroblock count of the slice: position of the next slice's first macroblock minus this one's (the last slice runs to the end of the picture) |
| 3 | 23:16 | vertical position (`slice_vertical_position`) |
| 3 | 31:24 | horizontal position |
| 4 | 28:24 | `quantiser_scale_code` |

Some VA-API clients report `slice_vertical_position` in frame rows for field pictures; the driver detects a value beyond the field
height and halves the positions.

### 3.6 VC-1

Picture types the driver programs: I = 0, P = 1, B = 2, BI = 3. A skipped picture is coded as a P picture whose bit plane marks
every macroblock skipped (bit-plane value 2 for every macroblock) and with the bit-plane buffer present.

MFX_VC1_PIC_STATE (6 dwords):

| Dword | Bits | Value |
|-------|------|-------|
| 1 | 7:0 / 23:16 | w / h in macroblocks (the driver writes them at bit 0 and bit 16 without masking) |
| 2 | 1:0 | frame coding mode: 0 progressive, 1 interlaced frame, 2 field top first, 3 field bottom first |
| 2 | 4:2 | picture type |
| 2 | 5 | second field |
| 2 | 7:6 | conditional overlap: 0 none, 2 all macroblocks, 3 signalled per macroblock |
| 2 | 8 | `pic_quantizer_type` |
| 2 | 9 | `halfqp` |
| 2 | 11:10 | `dq_profile` (alternate PQUANT configuration) |
| 2 | 15:12 | alternate PQUANT edge mask (derived from the DQUANT edge fields) |
| 2 | 20:16 | `pquant` |
| 2 | 21 | implicit quantizer (quantizer = 0 in the entry point) |
| 2 | 22 | overlap smoothing on (derived by the VC-1 rules from the profile, picture type, PQUANT and the overlap flag) |
| 2 | 23 | loop filter |
| 2 | 28:24 | alternate PQUANT |
| 2 | 29 | 1 (error concealment on) |
| 2 | 31 | sync marker present |
| 3 | 4:0 | `reference_distance` |
| 3 | 5 | number of reference pictures |
| 3 | 6 | reference field polarity |
| 3 | 9:8 | unified MV mode: 0 mixed MV, 1 one MV, 2 one MV half-pel, 3 one MV half-pel bilinear |
| 3 | 10 | fast UV motion compensation |
| 3 | 11 | 4MV switch |
| 3 | 13:12 | extended MV range |
| 3 | 15:14 | extended differential MV range |
| 3 | 22:16 | raw-coded bit-plane flags: field transform, AC prediction, overflags, direct MB, skip MB, MV type, forward MB (bits 16 to 22) |
| 3 | 23 | bit plane present (any bit plane is coded non-raw) |
| 4 | 2:0 | CBP table |
| 4 | 3 | intra transform DC table |
| 4 | 5:4 | `transform_ac_codingset_idx1` |
| 4 | 7:6 | AC coding set for luma: `transform_ac_codingset_idx2` for intra pictures, else `idx1` |
| 4 | 10:8 | MB mode table |
| 4 | 11 | macroblock-level transform type flag |
| 4 | 13:12 | frame-level transform type |
| 4 | 17:16 | 2MV block pattern table |
| 4 | 19:18 | 4MV block pattern table |
| 4 | 22:20 | MV table |
| 4 | 31:24 | B fraction scale factor, from the BFRACTION code through the table below |
| 5 | 7:0 | (w + 1) / 2 - 1, w in macroblocks: the bit-plane buffer pitch in bytes, minus one |
| 5 | 12:8 | backward reference distance for B pictures: `reference_distance - ((scale factor * reference_distance) >> 8) - 1`, at least 0 |
| 5 | 13 | direct-MV surface valid (a B picture whose backward reference was a P picture) |

B fraction scale factors, by BFRACTION code 0 to 20: 128, 85, 170, 64, 192, 51, 102, 153, 204, 43, 215, 37, 74, 111, 148, 185, 222,
32, 96, 160, 224.

MFX_VC1_PRED_PIPE_STATE (7 dwords): dword 1 bits 3:2 profile (0 simple, 1 main, 2 advanced), bit 4 rounding control; dword 2 bits
5:0 luma scale and bits 21:16 luma shift of intensity compensation for the forward reference; dword 6 bits 3:2 intensity
compensation of the single forward reference (the driver writes 1 when it is on), bit 16 range-reduction frame, bit 18 fast UV motion compensation, bits 20:19
interpolation: 0 half-pel bicubic, 1 quarter-pel bicubic, 2 half-pel bilinear. Other dwords 0.

MFX_VC1_DIRECTMODE_STATE (3 dwords): dword 1 the direct-MV buffer the current picture writes (P and skipped pictures), dword 2 the
direct-MV buffer read (the backward reference's, for B pictures).

Bit-plane buffer: 4 bits per macroblock, two macroblocks per byte, rows padded to whole bytes; the driver repacks the VA-API bit
planes into this layout, with the bit order of each nibble as the hardware expects (see `gen6_mfd_vc1_decode_init`).

MFD_VC1_BSD_OBJECT (4 dwords), one per slice: dword 1 = slice data size - (macroblock bit offset / 8); dword 2 = slice data offset +
(macroblock bit offset / 8); dword 3 bits 2:0 = macroblock bit offset & 7, bits 23:16 = the next slice's vertical position (h for
the last slice), bits 31:24 = this slice's vertical position. In the advanced profile the macroblock bit offset reported by VA-API
counts emulation-prevention bytes; the driver recomputes it over the slice header.

## 4. The media pipeline on the render engine

Used on Sandy Bridge by video post-processing and by encode motion estimation. Source: PRM Vol. 2 Part 2, sections 1.3 to 1.8;
the values are those intel-vaapi-driver uses for motion estimation.

### 4.1 Command sequence

1. A flush: MI_FLUSH or a PIPE_CONTROL (mandatory).
2. PIPELINE_SELECT = 1 (media). May be left out if the media pipeline was already selected in the same context.
3. STATE_BASE_ADDRESS (at least one, before the other state). Its indirect object base and upper bound govern the indirect data of
   MEDIA_OBJECT; its dynamic state base and upper bound govern the CURBE and interface descriptor loads.
4. STATE_SIP if a kernel uses a system routine.
5. MEDIA_VFE_STATE (at least one). Loading it discards every outstanding URB handle and allocates new ones from its numbers.
6. MEDIA_CURBE_LOAD (optional).
7. MEDIA_INTERFACE_DESCRIPTOR_LOAD (at least one).
8. MEDIA_OBJECT commands (or MEDIA_OBJECT_WALKER).

The media pipeline does not pipeline state changes: after a primitive (step 8), steps 3 to 7 may only be repeated after a flush
(MI_FLUSH or PIPE_CONTROL), or after MEDIA_STATE_FLUSH, which fences state changes without waiting for running threads. A change of
MEDIA_VFE_STATE needs MI_FLUSH unless only its scoreboard fields change, for which MEDIA_STATE_FLUSH is enough.

### 4.2 State commands

MEDIA_VFE_STATE (8 dwords):

| Dword | Bits | Meaning |
|-------|------|---------|
| 1 | 31:10 | scratch space base, offset from the general state base, 1 KiB aligned |
| 1 | 7:4 | stack size, 0 to 11 for 1 KiB to 2 MiB |
| 1 | 3:0 | per-thread scratch space: on this generation 0 to 11 mean 1 KiB to 12 KiB in 1 KiB steps (not a power of two as in the 3D stages) |
| 2 | 31:16 | maximum number of threads - 1; at most EUs * threads per EU - 1 |
| 2 | 15:8 | number of URB entries, 0 to 64 |
| 2 | 7 | reset the message gateway timer |
| 2 | 6 | bypass the gateway open/close protocol |
| 2 | 5 | fast preempt |
| 4 | 31:16 | URB entry size in 256-bit registers |
| 4 | 15:0 | CURBE allocation size in 256-bit registers |
| 5 | 31 | scoreboard enable |
| 5 | 30 | scoreboard type: 0 stalling, 1 non-stalling |
| 5 | 7:0 | scoreboard mask, one bit per dependency |
| 6, 7 | | per dependency n (0 to 7) a signed 4-bit X delta and Y delta, n = 0 in dword 6 bits 7:0 (X in the low nibble), up to n = 7 in dword 7 bits 31:24 |

The URB entries and the CURBE share the 32 KiB unified return buffer: entry size * entry count + CURBE size + 32 must not exceed
1024 registers of 32 bytes (the PRM also lists a 2048-register limit for a 64 KiB buffer, for GT2).

MEDIA_CURBE_LOAD (4 dwords): dword 2 = length of the constant data in bytes (a multiple of 32, at most the CURBE allocation); dword
3 = its offset from the dynamic state base (32-byte aligned).

MEDIA_INTERFACE_DESCRIPTOR_LOAD (4 dwords): dword 2 = total length of the descriptors in bytes (32 to 992: 1 to 31 descriptors of
32 bytes); dword 3 = offset from the dynamic state base (32-byte aligned).

INTERFACE_DESCRIPTOR_DATA (8 dwords, 32 bytes):

| Dword | Bits | Meaning |
|-------|------|---------|
| 0 | 31:6 | kernel start, offset from the instruction base, 64-byte aligned |
| 1 | 7 | software exception enable |
| 1 | 11 | mask-stack exception enable |
| 1 | 13 | illegal-opcode exception enable |
| 1 | 16 | floating-point mode: 0 IEEE, 1 alternate |
| 1 | 17 | thread priority: 1 high |
| 1 | 18 | single program flow |
| 2 | 31:5 | sampler state table, offset from the dynamic state base |
| 2 | 4:2 | sampler count in groups of four (0 none, 1 = 1 to 4, ... 4 = 13 to 16); used only to prefetch |
| 3 | 31:5 | binding table, offset from the surface state base |
| 3 | 4:0 | binding table entry count (prefetch) |
| 4 | 31:16 | constant (CURBE) read length in registers |
| 4 | 15:0 | constant read offset |
| 5 | 3:0 | barrier ID (which of the 16 gateway barriers the kernel's threads use) |
| 6, 7 | | 0 |

MEDIA_OBJECT: dword 1 = interface descriptor index; dword 2 = indirect data length (0 when all data is inline); dword 3 = indirect
data offset; dword 4 = scoreboard X/Y and dword 5 scoreboard mask (when the scoreboard is used); inline data from dword 6 on. Every
MEDIA_OBJECT starts one root thread.

### 4.3 Thread payload

A root thread's r0 (built by the thread spawner; PRM Vol. 2 Part 2, section 1.8.1.1):

| Dword | Bits | Meaning |
|-------|------|---------|
| r0.0 | 31:24 | scoreboard mask of the thread |
| r0.0 | 15:0 | URB handle |
| r0.1 | 24:16 / 8:0 | scoreboard Y / X |
| r0.2 | 27:24 | barrier ID |
| r0.2 | 23:16 | barrier offset (in registers) |
| r0.2 | 8:4 | interface descriptor index |
| r0.3 | 31:5 | sampler state pointer |
| r0.3 | 3:0 | per-thread scratch size (the PRM's payload table describes it as a power of two, 1 KiB to 2 MiB, while MEDIA_VFE_STATE's field is linear in 1 KiB steps; the value is copied from the state, so a kernel that only passes it on needs no decoding) |
| r0.4 | 31:5 | binding table pointer |
| r0.5 | 31:10 | scratch space pointer |
| r0.5 | 7:0 | thread ID (FFTID), used when the thread ends |

Then, if the descriptor has a constant read length, the CURBE registers, then the inline and indirect data of the MEDIA_OBJECT. A
root thread must end with a message to the thread spawner (end of thread). The EU instruction set and the message formats are in
[ExecutionUnitIsa.md](ExecutionUnitIsa.md).

## 5. AVC encoding

Encoding one frame takes two batches: motion estimation and mode decision on the render engine's media pipeline (VME), then
entropy coding and reconstruction on the video ring (PAK). The VME kernels write one record per macroblock; the PAK batch turns each
record into an MFC_AVC_PAK_OBJECT.

### 5.1 Motion estimation (render engine)

Kernels: intel-vaapi-driver ships them pre-assembled (`shaders/vme/intra_frame.g6b`, `inter_frame.g6b`, `batchbuffer.g6b`, built
from the `.asm` sources next to them). The intra kernel serves I frames, the inter kernel P frames; the batch-buffer kernel can
build the PAK commands on the GPU (section 5.4).

Binding table of the VME kernels:

| Index | Surface |
|-------|---------|
| 0 | current picture, as a VME source surface (SURFACE_STATE of the "advanced" kind used by the VME unit) |
| 1 | list-0 reference picture (VME surface) |
| 2 | list-1 reference picture |
| 3 | VME output buffer: 16 bytes per macroblock for intra frames, 160 bytes per macroblock for inter frames (128 bytes of motion vectors, 32 bytes of mode and cost results) |
| 4 | current picture as a media read/write surface |
| 5 | the PAK batch buffer the batch-buffer kernel writes |

The sampler-state slot of the interface descriptor points to the VME state: 32 dwords of search and cost parameters. The driver's
values: dwords 0 to 13 the search path for the chosen quality level, dword 14 = 0x4A4A, dwords 16 and 17 = 0x4A4A4A4A (mode
costs; for intra frames dword 16 comes from a per-QP table), dword 18 = 0x21110100, dword 19 = 0x61514131, the rest 0.

Constant data (CURBE): dword 31 limits the number of motion vectors per macroblock pair: 32, or 16 from level 3.0, or 8 from level
3.1, as the AVC level requires.

Pipeline set-up: MEDIA_VFE_STATE with maximum threads field 59 (60 threads, on GT1 as well, although the PRM's limit there is 6 x 4 =
24), 16 URB entries, URB entry size field 58 and CURBE allocation field 36 (the driver computes both as size - 1 from 59 and 37
registers; the PRM defines only the CURBE field as size - 1, so the URB entries are 58 registers by the PRM's reading);
STATE_BASE_ADDRESS with only the surface state base set; one interface descriptor per kernel. Then the first-level batch jumps to a
second-level batch of MEDIA_OBJECT commands, one per macroblock row segment, each with three inline dwords:

| Inline dword | Value |
|--------------|-------|
| 0 | w << 16 / y << 8 / x: picture width in macroblocks and the position of the first macroblock |
| 1 | count << 16 / transform-8x8 flag / first-in-row flag in bit 1 |
| 2 | quality level |

The second-level batch ends with a zero dword and MI_BATCH_BUFFER_END.

### 5.2 PAK set-up (video ring)

Order: MI_FLUSH_DW, MFX_PIPE_MODE_SELECT, MFX_SURFACE_STATE, MFX_PIPE_BUF_ADDR_STATE, MFX_IND_OBJ_BASE_ADDR_STATE,
MFX_BSP_BUF_BASE_ADDR_STATE, MFX_AVC_IMG_STATE, MFX_AVC_QM_STATE, MFC_AVC_FQM_STATE, MFX_AVC_DIRECTMODE_STATE,
MFX_AVC_REF_IDX_STATE, then a jump to the second-level batch of slices (section 5.4).

Differences from decoding:

- MFX_PIPE_MODE_SELECT dword 1: bit 4 = 1 (encode), bit 10 = 1 (stream-out on), codec AVC, post-deblocking output on.
- MFX_PIPE_BUF_ADDR_STATE: dword 2 the reconstructed picture (post-deblocking), dword 3 the uncompressed source picture, dword 4 the
  stream-out buffer, dwords 5 and 6 the intra and deblocking row stores, dwords 7 to 22 references, dword 23 the macroblock status
  buffer (16 bytes per macroblock).
- MFX_IND_OBJ_BASE_ADDR_STATE: dword 3 = the VME output buffer (the hardware reads motion vectors from it), dword 9 = start of the
  output bitstream ("PAK-BSE" object), dword 10 = its upper bound. The driver places the bitstream in the coded buffer after a 4
  KiB header, and the upper bound at the end of the buffer rounded down to 4 KiB.
- MFX_BSP_BUF_BASE_ADDR_STATE: dword 1 = bitstream-parser row store of 128 * w bytes; the others 0.
- Direct-mode MV buffers are 68 * w * h bytes per field (top and bottom) for encoding.

MFX_AVC_IMG_STATE, encode:

| Dword | Bits | Value |
|-------|------|-------|
| 1, 2 | | as for decoding (the encoder masks the macroblock count with 0xFFFF instead of 0x7FFF) |
| 3 | | chroma QP offsets 0, bit 12 set, structure 0 (frame), frame-store ID 0 |
| 4 | 31:16 | minimum frame size (the driver: 400 bytes) |
| 4 | 12 | MV unpacked (the VME records hold unpacked vectors) |
| 4 | 11:10 | 1 (4:2:0) |
| 4 | 7, 4, 3, 2 | CABAC, direct 8x8 inference, transform 8x8, frame MBs only (1) |
| 5 | 3:0 | report enables: frame bit-rate minimum and maximum, inter and intra macroblock maximum size |
| 5 | 9 | macroblock-level rate control |
| 5 | 12 | force the CBP of inter macroblocks to zero when allowed |
| 5 | 16 | frame-size rate control |
| 6 | 11:0 / 27:16 | intra / inter macroblock conformance limit (the driver: 0x800 and 0x600 bits) |
| 8 | | slice QP delta maxima, four signed bytes (the driver: 0x01020304) |
| 9 | | slice QP delta minima (the driver: 0xFEFDFCFB) |
| 10 | | frame bit-rate maximum (bits 27:16) and minimum (bits 11:0), each with a unit bit (31, 15) (the driver: 0x80601004) |
| 11 | | the corresponding deltas (the driver: 0x00800001) |

MFX_AVC_QM_STATE for encoding: all 16s (flat), lists mask 0xFF, 58 dwords. MFC_AVC_FQM_STATE (113 dwords, the forward quantizer
matrices): every 16-bit entry 0x1000, that is all dwords 0x10001000 (the flat matrix in the forward form the driver uses).
MFX_AVC_DIRECTMODE_STATE in encoding gives each frame store's POC as half its index.

### 5.3 Slice commands

For each slice the second-level batch holds: MFX_AVC_SLICE_STATE, the slice header inserted with MFC_AVC_INSERT_OBJECT, one
MFC_AVC_PAK_OBJECT per macroblock, then a tail MFC_AVC_INSERT_OBJECT.

MFX_AVC_SLICE_STATE, encode, besides the decode fields:

| Dword | Bits | Value |
|-------|------|-------|
| 6 | 30 | reset the rate-control counters at the start of this slice |
| 6 | 27:24 | rate-control stable tolerance (the driver: 4) |
| 6 | 19 | last slice |
| 6 | 17 | slice header is inserted by the driver |
| 6 | 16 | slice data present |
| 6 | 15 | tail inserted |
| 6 | 13 | emulation-prevention byte insertion for the slice data |
| 7 | 28:0 | byte offset of this slice's output in the PAK-BSE buffer |
| 8 | 31:24 / 23:16 | rate control: largest negative and positive QP modification |
| 8 | 15:8 / 7:0 | shrink resistance and initial value, grow resistance and initial value (4 bits each) |
| 9 | 23:0 | six 4-bit QP correction steps |

MFC_AVC_INSERT_OBJECT: dword 1 bits 13:8 = number of valid bits in the last data dword, bits 7:4 = number of leading bytes exempt
from emulation prevention (the NAL header), bit 3 = insert emulation-prevention bytes, bit 2 = last header before the slice data,
bit 1 = end of slice; then the data dwords (big-endian bit order as in the bitstream). The tail object of the last slice carries 2
zero dwords with 8 valid bits in the last; other slices 1 dword.

MFC_AVC_PAK_OBJECT (11 dwords), from the VME record of the macroblock (`msg` = its dwords):

| Dword | Intra macroblock | Inter macroblock |
|-------|------------------|------------------|
| 1 | 0 | number of motion vectors (from the record) |
| 2 | 0 | byte offset of the macroblock's vectors in the VME output buffer |
| 3 | bits 19:17 coded-DC flags for Y, Cb, Cr; bits 15:0 from `msg[0]` (macroblock type and flags) | `msg[0]` |
| 4 | 0xFFFF << 16 (CBP) / y << 8 / x | same |
| 5 | 0x000F000F | same |
| 6 | bit 26 last macroblock of the slice; bits 5:0 QP | same |
| 7 | intra prediction modes from `msg[1]` | `msg[1]` |
| 8, 9 | intra prediction modes from `msg[2]`, `msg[3] & 0xFC` | reference indices |
| 10 | maximum size in bytes << 24 / target size << 16 | same |

The intra flag of a VME record is bit 13 of its first dword.

### 5.4 Software or GPU-built slice batches

The driver can build the slice batch on the CPU (reading the VME output after the render batch has completed) or let the
batch-buffer kernel write it on the GPU into binding-table slot 5, so that the CPU never waits between the two batches. The
second-level batch ends with a zero dword and MI_BATCH_BUFFER_END; the first-level PAK batch starts it with MI_BATCH_BUFFER_START
(bit 8 set).

### 5.5 Status registers of the codec

Read with MI_STORE_REGISTER_MEM from the video ring after the PAK objects, or by MMIO when idle (PRM Vol. 1 Part 4, section 1.1.8):

| Offset | Name | Meaning |
|--------|------|---------|
| 0x12400 | MFC_VIN_AVD_ERROR_FLAGS | AVC decode front-end error flags; the only write is one that clears bits. Bit 0 BSD error, bit 1 VLD error, bit 2 MPR error, bit 3 premature completion of the bitstream decoder, bit 4 concealment applied, bit 5 rewind; bits 0 to 3 are latched only when the matching error-handling bit of the BSD object is set |
| 0x12404 | MFC_VIN_AVD_ERROR_CNTR | bits 11:0: count of decode errors of any of the four kinds, saturating (no wrap); written to reset it |
| 0x12408 | MFC_BITSTREAM_BYTECOUNT_SLICE | bytes written for the last slice |
| 0x1240C | MFC_BITSTREAM_SE_BITCOUNT_SLICE | syntax-element bits of the last slice |
| 0x12410 | MFC_AVC_CABAC_INSERTION_COUNT | CABAC zero words inserted |
| 0x12414 | MFC_AVC_MINSIZE_PADDING_COUNT | padding bytes added to reach the minimum frame size |
| 0x12418 | MFC_IMAGE_STATUS_MASK | mask for the status control register |
| 0x1241C | MFC_IMAGE_STATUS_CONTROL | bit 0 a macroblock exceeded the conformance size, bit 1 frame size over or under the limits, bits 23:16 the QP change the hardware suggests for a re-encode |
| 0x12420 | MFC_BITSTREAM_BYTECOUNT_FRAME | bytes written for the frame |
| 0x12424 | MFC_BITSTREAM_SE_BITCOUNT_FRAME | syntax-element bits of the frame |
| 0x12428 | MFC_AVC_CABAC_BIN_COUNT_FRAME | CABAC bins of the frame |

### 5.6 Rate control

For CQP the frame is encoded once. For CBR and VBR the driver encodes, reads the frame size from the coded buffer, runs its
hypothetical-reference-decoder model and, when the frame violates it, changes the QP and encodes the same frame again; when the QP
is already at its limit it gives up and keeps the frame.

## 6. Open points

- The VME unit's own message format (the messages the motion-estimation kernels send) is not in any published Sandy Bridge PRM
  volume (Vol. 4 Part 2 only names its shared-function ID, 8); the only public trace is how intel-vaapi-driver's kernel sources
  (`src/shaders/vme/*.asm`, `vme.inc`) fill it. A driver can use the pre-assembled kernels of intel-vaapi-driver.
- The IT decode level (MFD_IT_OBJECT) and interlaced VC-1 have no driver that uses them; their programming is only given by the
  command layouts.
- Nothing here was checked on real hardware by this project.
