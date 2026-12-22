# Intel Gen9 (Skylake family) media engines: codecs, sequences, HuC, VEBOX and SFC

Companion to [Gen9Skylake.md](Gen9Skylake.md), section 13. The main document covers engine discovery, rings and the
command encodings of MFX/HCP/VDEnc/HuC (those encodings are in [Gen9Skylake.Commands.md](Gen9Skylake.Commands.md)).
This file holds what a media driver needs on top: which codec runs on which Gen9 part, the order of commands for each
decode and encode job, the scratch buffers each job needs and their sizes, the HuC bit-rate-control workloads and their
memory layouts, the VP9 probability buffer, the encoder status registers, and the VEBOX and SFC state.

Mesa and Linux do not drive the media engines beyond giving them a ring. Everything here comes from the two Intel
VA-API drivers kept under `reference/`, and from the Skylake PRM volumes 2a, 2c, 9 and 15
(IHD-OS-SKL-Vol 2a/2c/9/15-05.16, https://www.x.org/docs/intel/SKL/rev01/). The two drivers are named
**i965-va** (intel-vaapi-driver, the older driver: `i965_device_info.c`, `gen8_mfd.c`, `gen9_mfd.c`, `gen9_vdenc.c`,
`gen75_vpp_vebox.c`, `vp9_probs.h`) and **iHD** (intel-media-driver: `media_sku_wa_g9.cpp`, `media_sysinfo_g9.cpp`,
`mhw_mmio_g9.h`, `mhw_vdbox_huc_interface.h`, `codechal_*`, `mhw_vebox_hwcmd_g9_X.h`, `mhw_sfc_hwcmd_g9_X.h`).
Where they differ, both are given.

## 1. Codec capabilities per part

Both drivers agree on the table below; i965-va from `i965_device_info.c` (per-platform codec flags), iHD from
`media_sku_wa_g9.cpp` (per-platform feature table). "Enc" means the PAK runs on the fixed-function MFX or HCP unit and
the mode decision runs either in EU kernels (VME) or in the VDEnc block (low-power, "LP").

| Codec / profile | SKL | BXT/APL | KBL, CFL, CML | GLK |
|---|---|---|---|---|
| MPEG-2 decode | yes | yes | yes | yes |
| MPEG-2 encode (VME + MFX) | yes | no | yes | no |
| VC-1 decode | yes | yes | yes | yes |
| H.264 decode (incl. MVC, up to High) | yes | yes | yes | yes |
| H.264 encode, VME + MFX | yes | yes | yes | yes |
| H.264 encode, VDEnc LP | yes | yes | yes | yes |
| JPEG decode (up to 8192 x 8192) | yes | yes | yes | yes |
| JPEG encode (baseline) | yes | yes | yes | yes |
| VP8 decode | yes | yes | yes | yes |
| VP8 encode (VME + MFX) | yes | yes | yes | yes |
| HEVC Main decode | yes | yes | yes | yes |
| HEVC Main10 decode | no | yes | yes | yes |
| HEVC Main encode (VME + HCP) | yes | yes | yes | yes |
| HEVC Main10 encode | no | no | yes | yes |
| VP9 profile 0 decode | no (hybrid EU decoder only in the old hybrid driver) | yes | yes | yes |
| VP9 profile 2 (10-bit) decode | no | no | yes | yes |
| VP9 profile 0 encode (VME + HCP) | no | no | yes | yes |
| Memory compression of media surfaces | yes | no (`FtrMemoryCompression` off, `WaDisableCodecMmc`) | yes | no |

Other limits common to the family: i965-va limits decode and encode to 4096 x 4096 except JPEG (8192 x 8192); the
second VDBox (GT3/GT4, see the main document
section 1.3) has no SFC and, in i965-va, HEVC and VP9 decode are forced onto VCS0 (`gen9_mfd.c`).

## 2. Decode command sequences

Each job is one batch submitted to a VCS ring. The order of commands is fixed per codec; i965-va (`gen8_mfd.c` for
MFX codecs, which it uses unchanged on Gen9, `gen9_mfd.c` for HCP codecs) and iHD (`codechal_decode_*.cpp`) emit the
same order. Each job begins with `MI_FLUSH_DW` and ends with `MI_FLUSH_DW` (iHD writes a status dword with it).

### 2.1 H.264 (MFX)

1. `MFX_PIPE_MODE_SELECT` (mode AVC, decoder, VLD).
2. Optional SFC commands (iHD only, section 7) when the output is scaled or converted on the fly.
3. `MFX_SURFACE_STATE` for the destination.
4. `MFX_PIPE_BUF_ADDR_STATE` (destination, the reference list, row-store buffers below).
5. `MFX_IND_OBJ_BASE_ADDR_STATE` (the bitstream buffer).
6. `MFX_BSP_BUF_BASE_ADDR_STATE` (BSD/MPC and MPR row stores).
7. `MFD_AVC_DPB_STATE` (iHD only; i965-va omits it on Gen9 and relies on the PICID state).
8. `MFD_AVC_PICID_STATE`, `MFX_AVC_IMG_STATE`, `MFX_QM_STATE` (once per matrix type), `MFX_AVC_DIRECTMODE_STATE`.
9. If the first slice does not start at macroblock 0, a phantom slice: `MFX_AVC_SLICE_STATE` covering the missing
   macroblocks plus an empty `MFD_AVC_BSD_OBJECT`, so the hardware fills them in.
10. Per slice: `MFX_AVC_REF_IDX_STATE` (L0, and L1 for B), `MFX_AVC_WEIGHTOFFSET_STATE` when explicit weighting is on
    (L0, and L1 for B), `MFX_AVC_SLICE_STATE`, `MFD_AVC_BSD_OBJECT`. iHD can also emit `MFD_AVC_SLICEADDR` ahead of
    a slice (`codechal_decode_avc.cpp`).

Row-store buffer sizes (i965-va, in bytes, `wmb` = picture width in macroblocks):

| Buffer | Size |
|---|---|
| Intra row store | wmb x 64 |
| Deblocking filter row store | wmb x 64 x 4 |
| BSD/MPC row store | wmb x 64 x 2 |
| MPR row store | wmb x 64 x 2 |
| Direct MV buffer, one per decoded surface, kept with the surface for later use as a reference | wmb x hmb x 128 (whole frame, whatever the field coding) |

### 2.2 MPEG-2, VC-1, VP8, JPEG (MFX)

| Codec | Picture-level after the common 1-6 | Per slice |
|---|---|---|
| MPEG-2 | `MFX_MPEG2_PIC_STATE`, `MFX_QM_STATE` (intra and non-intra) | `MFD_MPEG2_BSD_OBJECT` |
| VC-1 | `MFX_VC1_PIC_STATE`, `MFX_VC1_PRED_PIPE_STATE`, `MFX_VC1_DIRECTMODE_STATE` | `MFD_VC1_BSD_OBJECT` |
| VP8 | `MFX_VP8_PIC_STATE` (carries the probability buffer and segmentation) | one `MFD_VP8_BSD_OBJECT` per frame (up to 8 partitions) |
| JPEG | `MFX_JPEG_PIC_STATE`, `MFX_QM_STATE` per component table, `MFX_JPEG_HUFF_TABLE_STATE` per Huffman table | `MFD_JPEG_BSD_OBJECT` per scan |

JPEG workaround (i965-va `gen8_mfd_jpeg_wa`, applied to every JPEG job on Gen8 and Gen9): before the JPEG commands,
decode a built-in 16 x 16 intra H.264 slice into a scratch surface (a complete AVC sequence of steps 1-10 with a
fixed tiny bitstream). Without it the first JPEG decode after an AVC job can hang. iHD has no such step on Gen9; the
two drivers disagree and neither cites the hardware erratum by name.

### 2.3 HEVC (HCP)

1. `HCP_PIPE_MODE_SELECT` (codec HEVC, decoder).
2. Optional SFC commands (iHD).
3. `HCP_SURFACE_STATE` (destination; for 10-bit, P010 layout).
4. `HCP_PIPE_BUF_ADDR_STATE` (destination, references, collocated MV buffers, the scratch buffers below).
5. `HCP_IND_OBJ_BASE_ADDR_STATE` (bitstream).
6. `HCP_QM_STATE` (one per size and prediction type), `HCP_PIC_STATE`, `HCP_TILE_STATE` when tiles are on.
7. Per slice: `HCP_SLICE_STATE`, `HCP_REF_IDX_STATE` (L0, L1 for B), `HCP_WEIGHTOFFSET_STATE` when weighted, then
   `HCP_BSD_OBJECT`.

iHD on Gen9 can also take the "short format" path, where the HuC firmware (kernel descriptor 1, "S2L") parses the
slice headers and writes the long-format slice commands into a second-level batch; HuC is then run on the VCS ring
before the HCP commands, and success is checked by storing `HUC_STATUS2` (bit 6, IMEM loaded) and `HUC_STATUS`
(bit 15 cleared by the firmware on a critical error). i965-va only uses long format.

Scratch buffers (i965-va `gen9_hcpd_hevc_decode_init`). Sizes are computed in 64-byte cache lines and then
multiplied by 64. `w`, `h` are the picture size in pixels, `wctb`, `hctb` the size in CTBs; `shift` is 3 for 8-bit and
2 for 10-bit content:

| Buffer | Cache lines |
|---|---|
| Deblocking filter line | ALIGN(w, 32) >> shift |
| Deblocking filter tile line | ALIGN(w, 32) >> shift |
| Deblocking filter tile column | ALIGN(h + 6 x hctb, 32) >> shift |
| Metadata line | (((w + 15) >> 4) x 188 + 9 x wctb + 1023) >> 9 |
| Metadata tile line | (((w + 15) >> 4) x 172 + 9 x wctb + 1023) >> 9 |
| Metadata tile column, 16-pixel CTB | (((h + 15) >> 4) x 256 + 9 x hctb + 1023) >> 9 |
| Metadata tile column, larger CTB | (((h + 15) >> 4) x 176 + 89 x hctb + 1023) >> 9 |
| SAO line | ALIGN(w / 2 + 3 x wctb, 16) >> shift |
| SAO tile line | ALIGN(w / 2 + 6 x wctb, 16) >> shift |
| SAO tile column | ALIGN(h / 2 + 6 x hctb, 16) >> shift |
| Collocated MV per picture, 16-pixel CTB | ((w + 63) >> 6) x ((h + 15) >> 4) |
| Collocated MV per picture, larger CTB | ((w + 31) >> 5) x ((h + 31) >> 5) |

### 2.4 VP9 (HCP)

1. `HCP_PIPE_MODE_SELECT` (codec VP9).
2. `HCP_SURFACE_STATE` four times: surface id 0 the destination, ids 2, 3 and 4 the LAST, GOLDEN and ALTREF
   references (each with its own pitch, so a reference of another size can be scaled; a missing reference repeats the
   destination's values). Dword 1 holds the id in bits 31:28 and pitch - 1 below it; dword 2 holds the format
   (P010 or planar 4:2:0 8-bit) in bits 31:28 and the Y-to-Cb offset in rows below it.
3. `HCP_PIPE_BUF_ADDR_STATE`, `HCP_IND_OBJ_BASE_ADDR_STATE`.
4. `HCP_VP9_SEGMENT_STATE`: eight times (segment IDs 0-7) when segmentation is on, else once for segment 0.
5. `HCP_VP9_PIC_STATE`.
6. `HCP_BSD_OBJECT` for the whole compressed frame (tiles are found by the hardware).

Scratch buffers (i965-va `gen9_hcpd_vp9_decode_init`), in 64-byte cache lines; `wsb`, `hsb` are the frame size in
64 x 64 superblocks. Profile 2 (10-bit) doubles the deblocking sizes:

| Buffer | Cache lines (8-bit) | 10-bit |
|---|---|---|
| Deblocking filter line | wsb x 18 | wsb x 36 |
| Deblocking filter tile line | wsb x 18 | wsb x 36 |
| Deblocking filter tile column | hsb x 17 | hsb x 34 |
| Metadata line | wsb x 5 | same |
| Metadata tile line | wsb x 5 | same |
| Metadata tile column | hsb x 5 | same |
| HVD line row store | wsb x 1 | same |
| HVD tile row store | wsb x 1 | same |
| Probability buffer | 32 (2048 bytes) | same |
| Segment ID buffer (cleared to zero on a key, intra-only or error-resilient frame and on a size change) | wsb x hsb x 1 | same |
| MV temporal buffer, current and previous frame | wsb x hsb x 9 | same |

The previous frame's MV buffer is used (bit 10 of the VP9 picture state dword that carries it, "use previous frame
MVs") only when the current frame is neither error-resilient, intra-only nor a key frame, the previous frame had the
same size, was shown, and was neither intra-only nor a key frame.

#### VP9 probability buffer layout (2048 bytes)

The driver keeps four 2048-byte frame contexts in memory and copies the one selected by `frame_context_idx` into the
buffer before each frame. The hardware adapts the probabilities in place (when `HCP_VP9_PIC_STATE` says to, that is
when the frame is neither error-resilient nor in frame-parallel mode) and the driver copies the buffer back into the
context named by `refresh_frame_context` after the frame. Layout (i965-va `vp9_probs.h`, modified from libvpx):

| Offset | Bytes | Contents |
|---|---|---|
| 0 | 2 | Transform size probabilities, 8x8: [2 contexts][1] |
| 2 | 4 | Transform size, 16x16: [2][2] |
| 6 | 6 | Transform size, 32x32: [2][3] |
| 12 | 52 | Padding |
| 64 | 396 | Coefficient probabilities 4x4: [132][3] (2 planes x 2 ref types x 6 bands x 6 contexts, the unused band-0 contexts kept) |
| 460 | 396 | Coefficient probabilities 8x8 |
| 856 | 396 | Coefficient probabilities 16x16 |
| 1252 | 396 | Coefficient probabilities 32x32 |
| 1648 | 16 | Padding |
| 1664 | 3 | Skip [3] |
| 1667 | 21 | Inter mode [7][3] |
| 1688 | 8 | Switchable interpolation filter [4][2] |
| 1696 | 4 | Intra/inter [4] |
| 1700 | 5 | Compound/single [5] |
| 1705 | 10 | Single reference [5][2] |
| 1715 | 5 | Compound reference [5] |
| 1720 | 36 | Y mode [4][9] |
| 1756 | 48 | Partition [16][3] |
| 1804 | 3 | MV joints [3] |
| 1807 | 22 | MV component 0: sign [1], classes [10], class0 [1], bits [10] |
| 1829 | 22 | MV component 1, same layout |
| 1851 | 6 | MV class0 fractional, component 0: [2][3] |
| 1857 | 3 | MV fractional, component 0: [3] |
| 1860 | 6 | MV class0 fractional, component 1: [2][3] |
| 1866 | 3 | MV fractional, component 1: [3] |
| 1869 | 2 | MV class0 high precision, components 0 and 1 |
| 1871 | 2 | MV high precision, components 0 and 1 |
| 1873 | 47 | Padding |
| 1920 | 90 | UV mode [10][9] |
| 2010 | 7 | Segment tree [7] |
| 2017 | 3 | Segment prediction [3] |
| 2020 | 28 | Padding |

Rules the driver follows when loading the buffer:

1. On a key frame, an intra-only frame or an error-resilient frame with `reset_frame_context` 3 (or a key frame), all
   four contexts are reset to the default inter probabilities (bytes 0-2009) and the default segment probabilities.
2. With `reset_frame_context` 2 on an intra-only frame, only the selected context is reset.
3. When segmentation is on and its map is updated, bytes 2010-2019 of the selected context are overwritten with the
   segment tree and prediction probabilities from the frame header.
4. On a key frame or an intra-only frame, bytes 1667-2009 (343 bytes: the inter and mode probabilities) are loaded with
   the key-frame defaults instead of the context's values; after such a frame only bytes 0-1666 are copied back into the
   context.

## 3. Encode sequences

### 3.1 H.264 VDEnc (low power) with HuC bit-rate control

Per frame, for each PAK pass (one pass with constant QP; with BRC, up to the configured number of passes, a later pass
running only if the previous one exceeded the frame size limit):

1. With BRC, on the first frame or after a reset: a HuC **BRC init/reset** workload (section 4) with kernel
   descriptor 4.
2. With BRC, every pass: a HuC **BRC update** workload with kernel descriptor 5. The firmware reads the previous pass's
   statistics and writes a second-level batch holding `MFX_AVC_IMG_STATE` and `VDENC_IMG_STATE` with the new QP.
3. The MFX and VDEnc pipeline:
   1. With BRC, `MI_CONDITIONAL_BATCH_BUFFER_END` on the stored `HUC_STATUS2` value and mask (the PAK is skipped
      if the HuC image was not loaded); on a pass after the first, a second one on the stored `HUC_STATUS` value with
      mask bit 31 (the BRC update firmware reports in bit 31 whether another PAK pass is needed).
   2. `MFX_PIPE_MODE_SELECT` (AVC, encoder, VDEnc mode), `MFX_SURFACE_STATE` three times: id 0 the reconstructed
      picture, id 4 the source, id 5 the 4x down-scaled reconstruction.
   3. `MFX_PIPE_BUF_ADDR_STATE`, `MFX_IND_OBJ_BASE_ADDR_STATE`, `MFX_BSP_BUF_BASE_ADDR_STATE`.
   4. `VDENC_PIPE_MODE_SELECT`, `VDENC_SRC_SURFACE_STATE`, `VDENC_REF_SURFACE_STATE`, `VDENC_DS_REF_SURFACE_STATE`,
      `VDENC_PIPE_BUF_ADDR_STATE`, `VDENC_CONST_QPT_STATE`.
   5. Without BRC: `MFX_AVC_IMG_STATE` and `VDENC_IMG_STATE` directly. With BRC: `MI_BATCH_BUFFER_START` (second
      level) into the HuC-written batch.
   6. `MFX_QM_STATE`, `MFX_FQM_STATE` (forward quantiser matrices).
   7. Per slice: `MFX_AVC_REF_IDX_STATE`, `MFX_AVC_WEIGHTOFFSET_STATE` when weighted, `MFX_AVC_SLICE_STATE`, the
      packed headers (SPS, PPS, SEI, slice header) through `MFX_INSERT_OBJECT`. On KBL and GLK (i965-va's
      `gen95` path) each slice is then followed by `VDENC_WEIGHTSOFFSETS_STATE`, `VDENC_WALKER_STATE` for that slice
      and `VD_PIPELINE_FLUSH` (MFX and VDEnc done); on SKL and BXT VDEnc works per frame, so one
      `VDENC_WALKER_STATE` and one `VD_PIPELINE_FLUSH` follow the last slice. On KBL, when no other NAL unit was
      inserted before the slice header, a single zero byte must be inserted first.
   8. `MI_FLUSH_DW`, then store the status registers of section 5 with `MI_STORE_REGISTER_MEM` so the next pass and
      the driver can read them.

### 3.2 H.264, MPEG-2 and VP8 with VME

The mode decision runs as an EU kernel on the render ring (MEDIA_OBJECT or MEDIA_OBJECT_WALKER with the VME shared
function), writing a per-macroblock output buffer; a separate PAK batch on the VCS ring then runs the MFX pipeline
(`MFX_PIPE_MODE_SELECT` encoder, surfaces, buffers, picture state, per slice the slice state, packed headers and the
`MFC_AVC_PAK_OBJECT` / `MFX_VP8_PAK_OBJECT` commands, or one batch of PAK objects generated by the kernel). The VME
and BRC kernels are binary EU programs shipped inside each driver (i965-va `shaders/vme/*.g9b`, `shaders/brc/*`;
iHD `*_kernel_*.c` arrays); their source is not published, so a reimplementation must ship those binaries or write new
kernels (main document section 19).

### 3.3 HEVC and VP9 with VME + HCP PAK

1. EU kernels on the render ring: down-scaling (4x, 16x, 32x), hierarchical motion estimation, the BRC kernels (init,
   frame update, LCU update), then the mode-decision kernels (i965-va `gen9_hevc_encoder.c`, kernels in
   `gen9_hevc_enc_kernels_binary.c`; VP9 in `gen9_vp9_encoder.c`).
2. PAK on the VCS ring per pass: `MI_CONDITIONAL_BATCH_BUFFER_END` (pass > 0), register loads of the BRC results,
   `HCP_PIPE_MODE_SELECT` (encoder), `HCP_SURFACE_STATE` (source and reconstruction), `HCP_PIPE_BUF_ADDR_STATE`,
   `HCP_IND_OBJ_BASE_ADDR_STATE`, `HCP_QM_STATE`, `HCP_FQM_STATE`, `HCP_PIC_STATE` (from the BRC batch when BRC is
   on), per slice `HCP_REF_IDX_STATE`, `HCP_WEIGHTOFFSET_STATE`, `HCP_SLICE_STATE`, the packed headers through
   `HCP_INSERT_PAK_OBJECT`, then the kernel-generated CU and PAK object batch; finally store the HCP status
   registers.

## 4. HuC workloads

HuC on Gen9 runs firmware loaded and authenticated by the kernel (main document section 15 and
[GuCHuC.md](GuCHuC.md)); the media driver only starts kernels already in the image. A HuC workload is a sequence on a
VCS ring:

1. `HUC_IMEM_STATE` (5 dwords): kernel descriptor in the last dword selects which firmware kernel runs.
2. `HUC_PIPE_MODE_SELECT` (3 dwords): bit 10 of dword 1 enables stream objects, bit 4 enables indirect stream-out;
   dword 2 is the media soft-reset counter.
3. `HUC_DMEM_STATE` (6 dwords): address of the parameter block copied into the HuC data memory, its length (a multiple
   of 64 bytes) and the destination offset in DMEM (0x2000 in i965-va, `HUC_DMEM_DATA_OFFSET`).
4. `HUC_VIRTUAL_ADDR_STATE` (49 dwords): up to 16 buffers the kernel reads and writes, each a 64-bit address plus a
   memory-object-control dword; a region left zero is unused.
5. `HUC_IND_OBJ_BASE_ADDR_STATE` and `HUC_STREAM_OBJECT` when the kernel parses a bitstream (HEVC short-format decode):
   `HUC_STREAM_OBJECT` (5 dwords) has dword 1 the input length, dword 2 bit 31 (must be 1) and the input start offset,
   dword 3 the output start offset, and dword 4 bit 29 bitstream enable, bits 28:27 length mode, bit 26 stream-out,
   bit 25 emulation-prevention byte removal, bit 24 start-code search, bits 23:16, 15:8 and 7:0 the three start-code bytes
   (i965-va `gen9_vdenc.c`; it is also used, with the bitstream bit clear, in the AVC BRC workloads).
6. `MI_STORE_REGISTER_MEM` of `HUC_STATUS2` (0xD3B0 on VCS0) so the driver can see whether the image was loaded (bit 6
   set; Linux uses bit 7 of the same register to check firmware authentication).
7. `HUC_START` (2 dwords, last-stream-object bit set).
8. `VD_PIPELINE_FLUSH` (2 dwords): dword 1 bits 19 (MFX command flush), 18 (MFL), 17 (VDEnc), 16 (HEVC) wait for the
   named units; bits 4 (message parser done), 3 (MFX done), 2 (MFL done), 1 (VDEnc done) wait for completion.
9. `MI_FLUSH_DW`, then (after BRC update) store `HUC_STATUS` (0xD000) and a mask 0x80000000 next to it; a following
   `MI_CONDITIONAL_BATCH_BUFFER_END` compares against them.

Kernel descriptors used by iHD on Gen9-family firmware (`codechal_*.h`): 1 HEVC short-to-long slice parser, 4 AVC
VDEnc BRC init/reset, 5 AVC VDEnc BRC update, 8 HEVC BRC init, 9 HEVC BRC update, 10 HEVC BRC low-delay, 11 VP9 VDEnc
BRC init, 12 VP9 VDEnc BRC update, 13 VP9 probability update, 14 command initialiser, 15 PAK integration, 16 look-ahead
analysis. Which of them a given HuC image contains is decided by the firmware build, not by the hardware; i965-va uses
only 4 and 5 on Gen9.

### 4.1 AVC BRC parameter blocks (DMEM)

The two DMEM layouts below are what i965-va's `gen9_vdenc.h` declares (`huc_brc_init_dmem`, `huc_brc_update_dmem`).
Values written into the constant-data buffer (`huc_brc_update_constant_data`: QP adjustment tables, distortion
thresholds, mode and MV cost tables) are tuning data in `gen9_vdenc.c`, not hardware facts; they are not reproduced.
iHD's equivalent structures (`codechal_vdenc_avc_g9.cpp`) have the same sizes.


#### `huc_brc_init_dmem` (192 bytes)

| Offset | Field | Type | Bytes |
|---|---|---|---|
| 0x000 | brc_func | uint8_t | 1 |
| 0x001 | os_enabled | uint8_t | 1 |
| 0x002 | pad0 | uint8_t[2] | 2 |
| 0x004 | brc_flag | uint16_t | 2 |
| 0x006 | pad1 | uint16_t | 2 |
| 0x008 | frame_width | uint16_t | 2 |
| 0x00A | frame_height | uint16_t | 2 |
| 0x00C | target_bitrate | uint32_t | 4 |
| 0x010 | min_rate | uint32_t | 4 |
| 0x014 | max_rate | uint32_t | 4 |
| 0x018 | buffer_size | uint32_t | 4 |
| 0x01C | init_buffer_fullness | uint32_t | 4 |
| 0x020 | profile_level_max_frame | uint32_t | 4 |
| 0x024 | frame_rate_m | uint32_t | 4 |
| 0x028 | frame_rate_d | uint32_t | 4 |
| 0x02C | num_p_in_gop | uint16_t | 2 |
| 0x02E | num_b_in_gop | uint16_t | 2 |
| 0x030 | min_qp | uint16_t | 2 |
| 0x032 | max_qp | uint16_t | 2 |
| 0x034 | dev_thresh_pb0 | int8_t[8] | 8 |
| 0x03C | dev_thresh_vbr0 | int8_t[8] | 8 |
| 0x044 | dev_thresh_i0 | int8_t[8] | 8 |
| 0x04C | init_qp_ip | uint8_t | 1 |
| 0x04D | pad2 | uint8_t | 1 |
| 0x04E | init_qp_b | uint8_t | 1 |
| 0x04F | mb_qp_ctrl | uint8_t | 1 |
| 0x050 | slice_size_ctrl_en | uint8_t | 1 |
| 0x051 | intra_qp_delta | int8_t[3] | 3 |
| 0x054 | skip_qp_delta | int8_t | 1 |
| 0x055 | dist_qp_delta | int8_t[4] | 4 |
| 0x059 | oscillation_qp_delta | uint8_t | 1 |
| 0x05A | first_iframe_no_hrd_check | uint8_t | 1 |
| 0x05B | skip_frame_enable_flag | uint8_t | 1 |
| 0x05C | top_qp_delta_thr_for_2nd_pass | uint8_t | 1 |
| 0x05D | top_frame_size_threshold_for_2nd_pass | uint8_t | 1 |
| 0x05E | bottom_frame_size_threshold_for_2nd_pass | uint8_t | 1 |
| 0x05F | qp_select_for_first_pass | uint8_t | 1 |
| 0x060 | mb_header_compensation | uint8_t | 1 |
| 0x061 | over_shoot_carry_flag | uint8_t | 1 |
| 0x062 | over_shoot_skip_frame_pct | uint8_t | 1 |
| 0x063 | estrate_thresh_p0 | uint8_t[7] | 7 |
| 0x06A | estrate_thresh_b0 | uint8_t[7] | 7 |
| 0x071 | estrate_thresh_i0 | uint8_t[7] | 7 |
| 0x078 | fqp_enable | uint8_t | 1 |
| 0x079 | scenario_info | uint8_t | 1 |
| 0x07A | static_Region_streamin | uint8_t | 1 |
| 0x07B | delta_qp_adaptation | uint8_t | 1 |
| 0x07C | max_crf_quality_factor | uint8_t | 1 |
| 0x07D | crf_quality_factor | uint8_t | 1 |
| 0x07E | bottom_qp_delta_thr_for_2nd_pass | uint8_t | 1 |
| 0x07F | sliding_window_size | uint8_t | 1 |
| 0x080 | sliding_widow_rc_enable | uint8_t | 1 |
| 0x081 | sliding_window_max_rate_ratio | uint8_t | 1 |
| 0x082 | low_delay_golden_frame_boost | uint8_t | 1 |
| 0x083 | pad3 | uint8_t[61] | 61 |

#### `huc_brc_update_dmem` (448 bytes)

| Offset | Field | Type | Bytes |
|---|---|---|---|
| 0x000 | brc_func | uint8_t | 1 |
| 0x001 | pad0 | uint8_t[3] | 3 |
| 0x004 | target_size | uint32_t | 4 |
| 0x008 | frame_number | uint32_t | 4 |
| 0x00C | peak_tx_bits_per_frame | uint32_t | 4 |
| 0x010 | frame_budget | uint32_t | 4 |
| 0x014 | frame_byte_count | uint32_t | 4 |
| 0x018 | timing_budget_overflow | uint32_t | 4 |
| 0x01C | slice_size_violation | uint32_t | 4 |
| 0x020 | ipcm_non_conformant | uint32_t | 4 |
| 0x024 | start_global_adjust_frame | uint16_t[4] | 8 |
| 0x02C | mb_budget | uint16_t[52] | 104 |
| 0x094 | target_slice_size | uint16_t | 2 |
| 0x096 | slcsz_thr_deltai | uint16_t[42] | 84 |
| 0x0EA | slcsz_thr_deltap | uint16_t[42] | 84 |
| 0x13E | num_of_frames_skipped | uint16_t | 2 |
| 0x140 | skip_frame_size | uint16_t | 2 |
| 0x142 | static_region_pct | uint16_t | 2 |
| 0x144 | global_rate_ratio_threshold | uint8_t[7] | 7 |
| 0x14B | current_frame_type | uint8_t | 1 |
| 0x14C | start_global_adjust_mult | uint8_t[5] | 5 |
| 0x151 | start_global_adjust_div | uint8_t[5] | 5 |
| 0x156 | global_rate_ratio_threshold_qp | uint8_t[8] | 8 |
| 0x15E | current_pak_pass | uint8_t | 1 |
| 0x15F | max_num_passes | uint8_t | 1 |
| 0x160 | scene_change_width | uint8_t[2] | 2 |
| 0x162 | scene_change_detect_enable | uint8_t | 1 |
| 0x163 | scene_change_prev_intra_percent_threshold | uint8_t | 1 |
| 0x164 | scene_change_cur_intra_perent_threshold | uint8_t | 1 |
| 0x165 | ip_average_coeff | uint8_t | 1 |
| 0x166 | min_qp_adjustment | uint8_t | 1 |
| 0x167 | timing_budget_check | uint8_t | 1 |
| 0x168 | roi_qp_delta_i8 | int8_t[4] | 4 |
| 0x16C | cqp_qp_value | uint8_t | 1 |
| 0x16D | cqp_fqp | uint8_t | 1 |
| 0x16E | hme_detection_enable | uint8_t | 1 |
| 0x16F | hme_cost_enable | uint8_t | 1 |
| 0x170 | disable_pframe_8x8_transform | uint8_t | 1 |
| 0x171 | skl_cabac_wa_enable | uint8_t | 1 |
| 0x172 | roi_source | uint8_t | 1 |
| 0x173 | slice_size_consertative_threshold | uint8_t | 1 |
| 0x174 | max_target_slice_size | uint16_t | 2 |
| 0x176 | max_num_slice_allowed | uint16_t | 2 |
| 0x178 | second_level_batchbuffer_size | uint16_t | 2 |
| 0x17A | second_level_batchbuffer_b_offset | uint16_t | 2 |
| 0x17C | avc_img_state_offset | uint16_t | 2 |
| 0x17E | ave_hme_dist | uint16_t | 2 |
| 0x180 | hme_dist_available | uint8_t | 1 |
| 0x181 | pad1 | uint8_t[63] | 63 |


## 5. Encoder and decoder status registers

Offsets for the first VDBox (VCS0); iHD `mhw_mmio_g9.h` gives the same registers at +0xA000 (0x1Cxxx) for the second
VDBox (VCS1) on GT3/GT4. A driver reads them with `MI_STORE_REGISTER_MEM` at the end of the batch.

| Offset VCS0 | Offset VCS1 | Register | Meaning |
|---|---|---|---|
| 0x12800 | 0x1C800 | MFX_ERROR_FLAG | MFX decode error flags |
| 0x12850 | 0x1C850 | MFX_FRAME_CRC | CRC of the decoded frame |
| 0x12868 | 0x1C868 | MFX_MB_COUNT | Macroblocks decoded |
| 0x128A0 | 0x1C8A0 | MFC_BITSTREAM_BYTECOUNT_FRAME | Bytes written for the frame (AVC/MPEG-2) |
| 0x128A4 | 0x1C8A4 | MFC_BITSTREAM_SE_BITCOUNT_FRAME | Syntax-element bits for the frame |
| 0x128B4 | 0x1C8B4 | MFC_IMAGE_STATUS_MASK | Which status conditions end a pass |
| 0x128B8 | 0x1C8B8 | MFC_IMAGE_STATUS_CTRL | Frame-size-exceeded and pass status |
| 0x128BC | 0x1C8BC | MFC_QP_STATUS_COUNT | Cumulative QP adjustment |
| 0x128D0 | 0x1C8D0 | MFC_BITSTREAM_BYTECOUNT_SLICE | Bytes of the last slice |
| 0x12900 | 0x1C900 | MFC_VP8_IMAGE_STATUS_MASK | VP8 status mask |
| 0x12904 | 0x1C904 | MFC_VP8_IMAGE_STATUS_CTRL | VP8 status |
| 0x12908 | 0x1C908 | MFC_VP8_BITSTREAM_BYTECOUNT_FRAME | VP8 bytes for the frame |
| 0x12910 | 0x1C910 | MFX_VP8_BRC_DQ_INDEX | VP8 multi-pass quantiser index |
| 0x12914 | 0x1C914 | MFX_VP8_BRC_LOOP_FILTER | VP8 multi-pass loop filter level |
| 0x12918, 0x1291C | 0x1C918, 0x1C91C | MFX_VP8_BRC_CUMULATIVE_DQ_INDEX01/23 | VP8 cumulative quantiser deltas |
| 0x12920, 0x12924 | 0x1C920, 0x1C924 | MFX_VP8_BRC_CUMULATIVE_LOOP_FILTER01/23 | VP8 cumulative loop filter deltas |
| 0x12928 | 0x1C928 | MFX_VP8_BRC_CONVERGENCE_STATUS | VP8 multi-pass convergence |
| 0x12954 | 0x1C954 | MFC_AVC_NUM_SLICES | Slices written |
| 0x1E900 | - | HCP_DEC_STATUS | HEVC/VP9 decode status |
| 0x1E904 | - | HCP_CABAC_STATUS | HEVC CABAC status |
| 0x1E9A0 | - | HCP_ENC_BITSTREAM_BYTECOUNT_FRAME | HEVC bytes for the frame |
| 0x1E9A4 | - | HCP_ENC_BITSTREAM_BYTECOUNT_FRAME_NO_HEADER | HEVC bytes without inserted headers |
| 0x1E9A8 | - | HCP_ENC_BITSTREAM_SE_BITCOUNT_FRAME | HEVC syntax-element bits |
| 0x1E9B8 | - | HCP_ENC_IMAGE_STATUS_MASK | HEVC status mask |
| 0x1E9BC | - | HCP_ENC_IMAGE_STATUS_CTRL | HEVC status |
| 0x1E9C0 | - | HCP_ENC_QP_STATUS_COUNT | HEVC cumulative QP adjustment |
| 0x1E9E0 | - | HCP_VP9_ENC_BITSTREAM_BYTECOUNT_FRAME | VP9 bytes for the frame |
| 0x1E9E4 | - | HCP_VP9_ENC_BITSTREAM_BYTECOUNT_FRAME_NO_HEADER | VP9 bytes without the uncompressed header |
| 0x1E9F0 | - | HCP_VP9_ENC_IMAGE_STATUS_MASK | VP9 status mask |
| 0x1E9F4 | - | HCP_VP9_ENC_IMAGE_STATUS_CTRL | VP9 status |
| 0x0D000 | - | HUC_STATUS | HuC firmware status (bit 31: BRC asks for another PAK pass; bit 15: cleared on a critical HEVC S2L error) |
| 0x0D014 | - | HUC_UKERNEL_HDR_INFO | HuC kernel header information |
| 0x0D3B0 | - | HUC_STATUS2 | Bit 6 IMEM loaded (media drivers); bit 7 firmware verified (Linux) |
| 0x12600-0x1267C | 0x1C600-0x1C67C | VCS general-purpose registers | 16 x 64-bit, used by MI_MATH in multi-pass BRC |
| 0x1A600-0x1A67C | - | VECS general-purpose registers | Same, on the video enhancement ring |

The HCP unit exists only in VDBox 0 on Gen9, so the HCP registers have no VCS1 copy.

## 6. VEBOX (video enhancement box)

Source for this section: SKL PRM Vol 9 "Media VEBOX" (IHD-OS-SKL-Vol 9-05.16) for the procedure and the statistics
layouts, iHD `mhw_vebox_hwcmd_g9_X.h` for the command and state tables in section 8.

### 6.1 Per-frame procedure

1. `VEBOX_STATE` (16 dwords): which functions run (denoise, deinterlace, IECP, gamut, LACE, the camera pipe) and the
   addresses of the state tables: DN/DI (`VEBOX_DNDI_STATE`), IECP (`VEBOX_IECP_STATE`, which embeds the STD/STE, ACE,
   TCC, ProcAmp, CSC, alpha/AOI and CCM blocks), gamut (`VEBOX_GAMUT_STATE`), vertex table, capture pipe and LACE LUT.
   Each pointer is 4 KiB-aligned (bits 47:12) and the tables are read from memory when the command runs.
2. `VEBOX_SURFACE_STATE` twice: once for the input (surface identification 0) and once for the output (1); the
   other surfaces (previous frame, denoised output, STMM history, statistics) are addresses in the next command.
3. `VEB_DI_IECP` (24 dwords, dword-length field 0x16, in iHD): the start and end X of the input region to process and
   the addresses of current and previous input, STMM input and output, denoised current output, the two deinterlaced
   output frames, the statistics output, the alpha/vignette correction surface, the LACE/ACE/RGB histogram output and
   the skin-score output (dwords 22-23), each with its own memory object control bits. The SKL PRM Vol 2a lists the
   same fields up to dword 23 but gives 0x14 (22 dwords) as the length field's default; iHD's 24-dword form is the one
   a working driver sends.
   Alternatively `VEBOX_TILING_CONVERT` (5 dwords) copies one surface to another changing only the tiling.
4. `MI_FLUSH_DW` with a post-sync write.

The VEBOX runs on the VECS ring. On GT3/GT4 a second VEBox shares that ring and takes half of each frame automatically;
`VEBOX_STATE` dword 1 bits 15:14 choose both slices, slice 0 or slice 1 (main document section 1.3: 0 on single-VEBox parts, and
1 on GT3/GT4 whenever the output goes to the SFC, which is wired to VEBox 0). The first frame of
a DN/DI sequence sets "DN/DI first frame" in `VEBOX_STATE`, telling the hardware the previous clean surface and the
STMM history are not valid yet.

### 6.2 Statistics output surface

1. When denoise or deinterlace is on, the surface starts with 16 bytes of encoder statistics per 16 x 4 block of the
   output. Its pitch is the output width rounded up to a multiple of 64 and its height a quarter of the output height.
   `Encoder_size` = pitch x (height + 3) / 4. With both off, no encoder statistics are written and the per-command
   statistics start at offset 0. "Disable encoder statistics" in `VEBOX_STATE` suppresses the block data without moving
   the other offsets.
2. Per-command statistics follow at these offsets from the base:

| Block | DI on | DI off, DN on | DI and DN off |
|---|---|---|---|
| Previous frame, slice 0 | Encoder_size | not written | not written |
| Current frame, slice 0 | Encoder_size + 0x80 | Encoder_size + 0x00 | 0x00 |
| Previous frame, slice 1 | Encoder_size + 0x100 | not written | not written |
| Current frame, slice 1 | Encoder_size + 0x180 | Encoder_size + 0x80 | 0x80 |

   Each block is written once per VEBOX slice (a single-slice part writes zeros in the slice-1 block); software adds
   the two blocks dword by dword, clamping each sum to 0xFFFFFFFF. With DI on, the deinterlacer produces two output
   frames and the IECP statistics are gathered for each, hence previous and current blocks.
3. Inside a block (offsets from the block start):

| Offset | Contents |
|---|---|
| 0x00-0x28 | FMD variances 0-10 (zero when DI is off; blocks touching the frame edge are excluded) |
| 0x2C | GNE sum, luma (sum of block noise estimates of the blocks that passed) |
| 0x30 | GNE sum, chroma U |
| 0x34 | GNE sum, chroma V |
| 0x38 | GNE count, luma |
| 0x3C | GNE count, chroma U |
| 0x40 | GNE count, chroma V (GNE values are zero when DN is off) |
| 0x44 | Ymax in bits 31:16, Ymin in bits 15:0 (16-bit comparison; 8-bit luma is shifted up by 8; Ymin starts at 0xFFFF, Ymax at 0) |
| 0x48 | Skin-tone pixel count, bits 28:0 (zero when STD/STE is off) |
| 0x4C | Gamut compression: sum of distances of out-of-range pixels to the range boundary, clamped to 0xFFFFFFFF |
| 0x50 | Gamut compression: count of out-of-range pixels, bits 28:0 |

   The PRM's surface drawings place 11 dwords of FMD (or white-balance statistics when DI is off), 6 dwords of GNE,
   2 of STD, 2 of GCC, 2 of auto-focus and 9 reserved dwords in each 32-dword block, which is consistent with the
   table above.

### 6.3 Histogram output surface

A separate surface holds the ACE, LACE and RGB histograms. The offsets do not depend on which histograms are enabled; a
disabled histogram is simply not written:

| Histogram | Offset |
|---|---|
| Red, slice 0 | 0x0000 |
| Green, slice 0 | 0x0400 |
| Blue, slice 0 | 0x0800 |
| Red, slice 1 | 0x0C00 |
| Green, slice 1 | 0x1000 |
| Blue, slice 1 | 0x1400 |
| ACE previous frame, slice 0 (DI on only) | 0x1800 |
| ACE current frame, slice 0 | 0x1C00 |
| ACE previous frame, slice 1 (DI on only) | 0x2000 |
| ACE current frame, slice 1 | 0x2400 |
| LACE current | 0x1800 |
| LACE previous (DI on only) | 0x1800 + LACE histogram size |

The ACE histogram has 256 bins indexed by luma bits 9:2, one dword per bin (bins are 24 bits; bits 31:24 are zero; a
count that overflows is clamped).

### 6.4 STMM and denoise history surface

One surface is both read (previous frame) and written (current frame). Each 64-byte cache line covers a 16 x 4 luma
region:

| Bytes | Contents |
|---|---|
| 0, 1 | STMM for luma row 0, x 0-1 and x 2-3 |
| 2 | Luma denoise history of the 4 x 4 block at (0, 0) |
| 3 | Unused |
| 4-5 | STMM for row 0, x 4-7 |
| 6 | Luma denoise history of the block at x 4 |
| 7 | Unused |
| 8-15 | The same for the blocks at x 8 and x 12 |
| 16, 17 | STMM for row 1, x 0-3 |
| 18 | U denoise history |
| 19 | Unused |
| 20-31 | The same for x 4, 8, 12 |
| 32, 33 | STMM for row 2, x 0-3 |
| 34 | V denoise history |
| 35 | Unused |
| 36-47 | The same for x 4, 8, 12 |
| 48, 49 | STMM for row 3, x 0-3 |
| 50-51 | Unused |
| 52-63 | The same for x 4, 8, 12 |

(The PRM labels the last row's repeat "36-47", which is a typo for 52-63: the line is 64 bytes.)

### 6.5 IECP state rules

For every piecewise-linear function in `VEBOX_IECP_STATE` (skin-tone detection Y, P, saturation and hue points; ACE
Ymin, Y1-Y10, Ymax; forward gamma; gamut expansion gamma) the control points must increase monotonically, and points
with equal values must have equal biases. ACE has no bias field for Ymin and Ymax: their biases equal the point values.

## 7. SFC (scaler and format converter)

New with Gen9 (SKL PRM Vol 15, IHD-OS-SKL-Vol 15-05.16). SFC is a fixed-function block fed directly by the VDBox
decoder or the VEBOX over an internal bus, so a decoded or enhanced picture is scaled, colour-converted and rotated
on its way to memory without an intermediate surface. Gen9 has one SFC, reachable from VDBox 0 and VEBox 0.

1. Lock it from the feeding engine's batch with `SFC_LOCK` (dword 1 bit 0: 0 VDBox, 1 VEBOX; bit 1 "pre-scaled output surface
   output enable" also writes the unscaled picture to memory: iHD's decoder sets it when the feeder is the VDBox and the
   job is not JPEG, and its video-processing path sets it when the VEBOX runs denoise or deinterlace).
2. `SFC_STATE` (32 dwords): pipe mode, input chroma subsampling and ordering (table below), input size, output format
   and surface, scaling, rotation and colour-conversion settings.
3. If scaling: `SFC_AVS_STATE`, `SFC_AVS_LUMA_Coeff_Table`, `SFC_AVS_CHROMA_Coeff_Table`.
4. If colour conversion or image enhancement: `SFC_IEF_STATE`.
5. `SFC_FRAME_START`.
6. Then the decoder or VEBOX commands of the job; with VEBOX feeding SFC in AVS mode, IECP must be enabled in
   `VEBOX_STATE` (each IECP function can still be off).

Limits used by iHD (`mhw_sfc.h`): input and output 128 to 4096 pixels in each direction, scaling factor 1/8 to 8,
VEBOX input width aligned to 16 and height to 4. Interlaced and MBAFF content is not supported (progressive only).

`SFC_STATE` pipe modes: 0 VDBox to SFC (scaling only), 1 VEBOX to SFC (scaling, IEF and rotation), 4 VEBOX to SFC
integral image. Rotation (`SFC_STATE` dword 4 bits 17:16): 0 none, 1 90 degrees clockwise, 2 180, 3 270 (the PRM
overview mentions 90 degrees as the Gen9 feature). Output formats: 0 AYUV, 1 A8B8G8R8, 2 A2R10G10B10, 3 R5G6B5,
4 NV12, 5 YUYV, 6 UYVY, 7 32-bit integral image, 8 64-bit integral image.

Input chroma subsampling and ordering mode by source (iHD `mhw_sfc_hwcmd_g9_X.h`):

| Source | Surface | Chroma subsampling | Ordering mode |
|---|---|---|---|
| VC-1 without loop filter and overlap smoothing | NV12 | 1 | 0 |
| VC-1 with loop filter or overlap smoothing | - | not supported with SFC | - |
| AVC without loop filter | monochrome | 0 | 0 |
| AVC without loop filter | NV12 | 1 | 0 |
| AVC with loop filter | monochrome | 0 | 1 |
| AVC or VP8 with loop filter | NV12 | 1 | 1 |
| VP8 without loop filter | NV12 | 1 | 4 |
| JPEG | monochrome | 0 | 2 |
| JPEG | 4:2:0 | 1 | 3 |
| JPEG | 4:2:2 horizontal, 2 Y blocks | 2 | 2 |
| JPEG | 4:2:2 horizontal, 4 Y blocks | 2 | 3 |
| JPEG | 4:4:4 | 4 | 2 |
| VEBOX, DN/DI/IECP | monochrome, NV12, 4:2:2 H, 4:4:4 | 0, 1, 2, 4 | 0 |
| VEBOX, camera pipe (demosaic) | monochrome, NV12, 4:2:2 H, 4:4:4 | 0, 1, 2, 4 | 1 |

Ordering modes: 0 16 x 16 block Z-scan, 1 16 x 16 Z-scan shifted up 4 pixels (deblocked output), 2 8 x 8 JPEG Z-scan,
3 16 x 16 JPEG Z-scan (the value used for 4:2:0 and 4-block 4:2:2 JPEG; the media driver's enumeration omits it, the
table above uses it), 4 16 x 16 VP8 row scan.

HEVC and VP9 decode can also feed SFC on Gen9 in iHD (`codechal_decode_sfc_hevc.cpp`), using pipe mode 0.

## 8. VEBOX and SFC command and state tables

Generated from iHD's Gen9 command definitions (`mhw_vebox_hwcmd_g9_X.h`, `mhw_sfc_hwcmd_g9_X.h`) by a script. Bit
positions are within the dword named in the first column; a 64-bit field is shown at its low dword. The SFC commands
are also in [Gen9Skylake.Commands.md](Gen9Skylake.Commands.md) from the PRM; they are repeated here because the media
driver names the values of their enumerated fields. Reserved fields are left out. Tables without a DW0 opcode line are
state structures read from memory, not commands.

`VEBOX_IECP_STATE` (the block `VEBOX_STATE` points at for IECP) is, in iHD, these structures back to back in this order:
`VEBOX_STD_STE_STATE` (29 dwords), `VEBOX_ACE_LACE_STATE` (13), `VEBOX_TCC_STATE` (11), `VEBOX_PROCAMP_STATE` (2),
`VEBOX_CSC_STATE` (12), `VEBOX_ALPHA_AOI_STATE` (3), `VEBOX_CCM_STATE` (9), `VEBOX_FRONT_END_CSC_STATE` (12). The
SFC AVS coefficient commands are in [Gen9Skylake.Commands.md](Gen9Skylake.Commands.md); iHD's form of them is a
command dword followed by 32 phases of 8-bit coefficients: for luma, 4 dwords per phase holding taps 0-7 for X and Y
interleaved (X tap in the low byte of each pair), 129 dwords in all; for chroma, 2 dwords per phase holding taps 2-5,
65 dwords in all.

### VEBOX_ACE_LACE_STATE

13 dwords (Intel media driver `mhw_vebox_hwcmd_g9_X.h`).

| DW | Bits | Field | Values |
|---|---|---|---|
| 0 | 0 | ACE Enable |  |
| 0 | 6:2 | Skin Threshold |  |
| 0 | 12 | Lace Histogram Enable |  |
| 0 | 13 | Lace Histogram Size | 0=128 binhistogram; 1=256 binhistogram |
| 0 | 15:14 | Lace Single Histogram Set | 0=current; 1=previous; 2=currentprevious; 3=previouscurrent |
| 0 | 31:16 | Min Ace Luma |  |
| 1 | 7:0 | Ymin |  |
| 1 | 15:8 | Y1 |  |
| 1 | 23:16 | Y2 |  |
| 1 | 31:24 | Y3 |  |
| 2 | 7:0 | Y4 |  |
| 2 | 15:8 | Y5 |  |
| 2 | 23:16 | Y6 |  |
| 2 | 31:24 | Y7 |  |
| 3 | 7:0 | Y8 |  |
| 3 | 15:8 | Y9 |  |
| 3 | 23:16 | Y10 |  |
| 3 | 31:24 | Ymax |  |
| 4 | 7:0 | B1 |  |
| 4 | 15:8 | B2 |  |
| 4 | 23:16 | B3 |  |
| 4 | 31:24 | B4 |  |
| 5 | 7:0 | B5 |  |
| 5 | 15:8 | B6 |  |
| 5 | 23:16 | B7 |  |
| 5 | 31:24 | B8 |  |
| 6 | 7:0 | B9 |  |
| 6 | 15:8 | B10 |  |
| 7 | 10:0 | S0 |  |
| 7 | 26:16 | S1 |  |
| 8 | 10:0 | S2 |  |
| 8 | 26:16 | S3 |  |
| 9 | 10:0 | S4 |  |
| 9 | 26:16 | S5 |  |
| 10 | 10:0 | S6 |  |
| 10 | 26:16 | S7 |  |
| 11 | 10:0 | S8 |  |
| 11 | 26:16 | S9 |  |
| 12 | 10:0 | S10 |  |
| 12 | 31:16 | Max Ace Luma |  |

### VEBOX_ALPHA_AOI_STATE

3 dwords (Intel media driver `mhw_vebox_hwcmd_g9_X.h`).

| DW | Bits | Field | Values |
|---|---|---|---|
| 0 | 15:0 | Color Pipe Alpha |  |
| 0 | 16 | Alpha From State Select | 0=alphaistakenfrommessage; 1=alphaistakenfromstate |
| 0 | 17 | Full Image Histogram |  |
| 1 | 13:0 | Aoi Min X |  |
| 1 | 29:16 | Aoi Max X |  |
| 2 | 13:0 | Aoi Min Y |  |
| 2 | 29:16 | Aoi Max Y |  |

### VEBOX_CAPTURE_PIPE_STATE

7 dwords (Intel media driver `mhw_vebox_hwcmd_g9_X.h`).

| DW | Bits | Field | Values |
|---|---|---|---|
| 0 | 5:0 | Good Pixel Neighbor Threshold |  |
| 0 | 15:8 | Average Color Threshold |  |
| 0 | 19:16 | Green Imbalance Threshold |  |
| 0 | 22:20 | Shift Min Cost |  |
| 0 | 29:24 | Good Pixel Threshold |  |
| 1 | 3:0 | Bad Color Threshold3 |  |
| 1 | 7:4 | Number Big Pixel Threshold |  |
| 1 | 15:8 | Bad Color Threshold2 |  |
| 1 | 23:16 | Bad Color Threshold1 |  |
| 1 | 27:24 | Good Intesity Threshold |  |
| 1 | 31:28 | Scale For Min Cost |  |
| 2 | 0 | White Balance Correction Enable |  |
| 2 | 1 | Black Point Correction Enable |  |
| 2 | 2 | Vignette Correction Format | 0=u88; 1=u412 |
| 2 | 3 | RGB Histogram Enable |  |
| 2 | 4 | Black Point Offset Green Bottom MSB |  |
| 2 | 5 | Black Point Offset Blue MSB |  |
| 2 | 6 | Black Point Offset Green Top MSB |  |
| 2 | 7 | Black Point Offset Red MSB |  |
| 2 | 15:8 | Uv Threshold Value | 64=0.25 * 255 = 64 |
| 2 | 23:16 | YOutlier Value |  |
| 2 | 31:24 | YBright Value |  |
| 3 | 15:0 | Black Point Offset Green Top |  |
| 3 | 31:16 | Black Point Offset Red |  |
| 4 | 15:0 | Black Point Offset Green Bottom |  |
| 4 | 31:16 | Black Point Offset Blue |  |
| 5 | 15:0 | White Balance Green Top Correction |  |
| 5 | 31:16 | White Balance Red Correction |  |
| 6 | 15:0 | White Balance Green Bottom Correction |  |
| 6 | 31:16 | White Balance Blue Correction |  |

### VEBOX_CCM_STATE

9 dwords (Intel media driver `mhw_vebox_hwcmd_g9_X.h`).

| DW | Bits | Field | Values |
|---|---|---|---|
| 0 | 16:0 | C1 | 1141=11414096 |
| 0 | 31 | Color Correction Matrix Enable |  |
| 1 | 16:0 | C0 | 2792=27924096 |
| 2 | 16:0 | C3 | 71=714096 |
| 3 | 16:0 | C2 | 34=344096 |
| 4 | 16:0 | C5 | 131020=524096 |
| 5 | 16:0 | C4 | 3363=33634096 |
| 6 | 16:0 | C7 | 168=1684096 |
| 7 | 16:0 | C6 | 131060=124096 |
| 8 | 16:0 | C8 | 3434=34344096 |

### VEBOX_CSC_STATE

12 dwords (Intel media driver `mhw_vebox_hwcmd_g9_X.h`).

| DW | Bits | Field | Values |
|---|---|---|---|
| 0 | 18:0 | C0 | 65536=or10 |
| 0 | 30 | Yuv Channel Swap |  |
| 0 | 31 | Transform Enable |  |
| 1 | 18:0 | C1 |  |
| 2 | 18:0 | C2 |  |
| 3 | 18:0 | C3 |  |
| 4 | 18:0 | C4 | 65536=or10 |
| 5 | 18:0 | C5 |  |
| 6 | 18:0 | C6 |  |
| 7 | 18:0 | C7 |  |
| 8 | 18:0 | C8 | 65536=or10 |
| 9 | 15:0 | Offset In1 |  |
| 9 | 31:16 | Offset Out1 |  |
| 10 | 15:0 | Offset In2 |  |
| 10 | 31:16 | Offset Out2 |  |
| 11 | 15:0 | Offset In3 |  |
| 11 | 31:16 | Offset Out3 |  |

### VEBOX_DNDI_STATE

18 dwords (Intel media driver `mhw_vebox_hwcmd_g9_X.h`).

| DW | Bits | Field | Values |
|---|---|---|---|
| 0 | 4:0 | Denoise Moving Pixel Threshold |  |
| 0 | 11:8 | Denoise History Increase | 15=maximum allowed |
| 0 | 19:12 | Denoise Maximum History |  |
| 0 | 31:20 | Denoise STAD Threshold |  |
| 1 | 9:0 | Low Temporal Difference Threshold |  |
| 1 | 19:10 | Temporal Difference Threshold |  |
| 1 | 31:20 | Denoise ASD Threshold |  |
| 2 | 15:10 | Initial Denoise History |  |
| 2 | 27:16 | Denoise Threshold for Sum of Complexity Measure |  |
| 2 | 28 | Progressive Dn | 0=dn assumes interlaced video and filters alternate lines together; 1=dn assumes progressive video and filters neighboring lines together |
| 3 | 11:0 | Block Noise Estimate Noise Threshold |  |
| 3 | 19:12 | Block Noise Estimate Edge Threshold | 255=maximium value |
| 3 | 27:20 | Hot Pixel Threshold |  |
| 3 | 31:28 | Hot Pixel Count |  |
| 4 | 5:0 | Chroma Low Temporal Difference Threshold |  |
| 4 | 11:6 | Chroma Temporal Difference Threshold |  |
| 4 | 12 | Chroma Denoise Enable | 0=the u and v channels will be passed to the next stage after dn unchanged.; 1=the u and v chroma channels will be denoise filtered. |
| 4 | 23:16 | Chroma Denoise STAD Threshold |  |
| 5 | 4:0 | Dn Wr0 |  |
| 5 | 9:5 | Dn Wr1 |  |
| 5 | 14:10 | Dn Wr2 |  |
| 5 | 19:15 | Dn Wr3 |  |
| 5 | 24:20 | Dn Wr4 |  |
| 5 | 29:25 | Dn Wr5 |  |
| 6 | 12:0 | Dn Thmin |  |
| 6 | 28:16 | Dn Thmax |  |
| 7 | 12:0 | Dn Dyn Thmin |  |
| 7 | 28:16 | Dn Prt5 |  |
| 8 | 12:0 | Dn Prt3 |  |
| 8 | 28:16 | Dn Prt4 |  |
| 9 | 12:0 | Dn Prt1 |  |
| 9 | 28:16 | Dn Prt2 |  |
| 10 | 4:0 | Dn Wd20 |  |
| 10 | 9:5 | Dn Wd21 |  |
| 10 | 14:10 | Dn Wd22 |  |
| 10 | 28:16 | Dn Prt0 |  |
| 11 | 4:0 | Dn Wd00 |  |
| 11 | 9:5 | Dn Wd01 |  |
| 11 | 14:10 | Dn Wd02 |  |
| 11 | 19:15 | Dn Wd10 |  |
| 11 | 24:20 | Dn Wd11 |  |
| 11 | 29:25 | Dn Wd12 |  |
| 12 | 1:0 | Smooth MV Threshold |  |
| 12 | 5:2 | Sad Tight Threshold |  |
| 12 | 9:6 | Content Adaptive Threshold Slope | 9=cat slope value = 10 |
| 12 | 12:10 | Stmm C2 |  |
| 13 | 7:0 | Maximum STMM |  |
| 13 | 13:8 | Multiplier for VECM |  |
| 13 | 23:16 | Blending constant across time for small values of STMM |  |
| 13 | 30:24 | Blending constant across time for large values of STMM |  |
| 13 | 31 | Stmm Blending Constant Select | 0=use the blending constant for small values of stmm for stmm md th; 1=use the blending constant for large values of stmm for stmm md th |
| 14 | 7:0 | SDI Delta |  |
| 14 | 15:8 | SDI Threshold |  |
| 14 | 19:16 | STMM Output Shift |  |
| 14 | 21:20 | Stmm Shift Up | 0=shiftby6; 1=shiftby7; 2=shiftby8 |
| 14 | 23:22 | Stmm Shift Down | 0=shiftby4; 1=shiftby5; 2=shiftby6 |
| 14 | 31:24 | Minimum STMM |  |
| 15 | 7:0 | FMD Temporal Difference Threshold |  |
| 15 | 15:8 | SDI Fallback Mode 2 Constant (Angle2x1) |  |
| 15 | 23:16 | SDI Fallback Mode 1 T2 Constant |  |
| 15 | 31:24 | SDI Fallback Mode 1 T1 Constant |  |
| 16 | 3 | Dn Di Top First | 0=bottom field occurs first in sequence; 1=top field occurs first in sequence |
| 16 | 7 | MCDI Enable |  |
| 16 | 13:8 | FMD Tear Threshold |  |
| 16 | 15:14 | Cat Threshold |  |
| 16 | 23:16 | FMD #2 Vertical Difference Threshold |  |
| 16 | 31:24 | FMD #1 Vertical Difference Threshold |  |
| 17 | 3:0 | Sad Tha |  |
| 17 | 7:4 | Sad Thb |  |
| 17 | 9:8 | Progressive Cadence Reconstruction For1 St Field Of Current Frame | 0=deinterlace; 1=puttogetherwithpreviousfieldinsequence; 2=puttogetherwithnextfieldinsequence |
| 17 | 15:10 | Mc Pixel Consistency Threshold |  |
| 17 | 17:16 | Progressive Cadence Reconstruction For2 Nd Field Of Previous Frame | 0=deinterlace; 1=puttogetherwithpreviousfieldinsequence; 2=puttogetherwithnextfieldinsequence |
| 17 | 22:19 | Neighbor Pixel Threshold |  |

### VEBOX_FRONT_END_CSC_STATE

12 dwords (Intel media driver `mhw_vebox_hwcmd_g9_X.h`).

| DW | Bits | Field | Values |
|---|---|---|---|
| 0 | 18:0 | Fecsc C0 Transform Coefficient | 65536=or10 |
| 0 | 31 | Front End CSC Transform Enable |  |
| 1 | 18:0 | Fecsc C1 Transform Coefficient | 0=or00 |
| 2 | 18:0 | Fecsc C2 Transform Coefficient | 0=or00 |
| 3 | 18:0 | Fecsc C3 Transform Coefficient | 0=or00 |
| 4 | 18:0 | Fecsc C4 Transform Coefficient | 65536=or10 |
| 5 | 18:0 | Fecsc C5 Transform Coefficient | 0=or00 |
| 6 | 18:0 | Fecsc C6 Transform Coefficient | 0=or00 |
| 7 | 18:0 | Fecsc C7 Transform Coefficient | 0=or00 |
| 8 | 18:0 | Fecsc C8 Transform Coefficient | 65536=or10 |
| 9 | 15:0 | Fec Sc Offset In1 Offset In For YR |  |
| 9 | 31:16 | Fec Sc Offset Out1 Offset Out For YR |  |
| 10 | 15:0 | Fec Sc Offset In2 Offset Out For UG |  |
| 10 | 31:16 | Fec Sc Offset Out2 Offset Out For UG |  |
| 11 | 15:0 | Fec Sc Offset In3 Offset Out For VB |  |
| 11 | 31:16 | Fec Sc Offset Out3 Offset Out For VB |  |

### VEBOX_GAMUT_STATE

38 dwords (Intel media driver `mhw_vebox_hwcmd_g9_X.h`).

| DW | Bits | Field | Values |
|---|---|---|---|
| 0 | 9:0 | Cm W |  |
| 0 | 15 | Global Mode Enable | 0=advancemode; 1=basicmode |
| 0 | 24:16 | AR |  |
| 1 | 6:0 | AB |  |
| 1 | 14:8 | AG |  |
| 1 | 25:16 | Cm S |  |
| 2 | 7:0 | RI |  |
| 2 | 15:8 | Cm I |  |
| 2 | 25:16 | RS |  |
| 3 | 14:0 | C0 |  |
| 3 | 30:16 | C1 |  |
| 4 | 14:0 | C2 |  |
| 4 | 30:16 | C3 |  |
| 5 | 14:0 | C4 |  |
| 5 | 30:16 | C5 |  |
| 6 | 14:0 | C6 |  |
| 6 | 30:16 | C7 |  |
| 7 | 14:0 | C8 |  |
| 8 | 7:0 | Pwl Gamma Point1 |  |
| 8 | 15:8 | Pwl Gamma Point2 |  |
| 8 | 23:16 | Pwl Gamma Point3 |  |
| 8 | 31:24 | Pwl Gamma Point4 |  |
| 9 | 7:0 | Pwl Gamma Point5 |  |
| 9 | 15:8 | Pwl Gamma Point6 |  |
| 9 | 23:16 | Pwl Gamma Point7 |  |
| 9 | 31:24 | Pwl Gamma Point8 |  |
| 10 | 7:0 | Pwl Gamma Point9 |  |
| 10 | 15:8 | Pwl Gamma Point10 |  |
| 10 | 23:16 | Pwl Gamma Point11 |  |
| 11 | 7:0 | Pwl Gamma Bias1 |  |
| 11 | 15:8 | Pwl Gamma Bias2 |  |
| 11 | 23:16 | Pwl Gamma Bias3 |  |
| 11 | 31:24 | Pwl Gamma Bias4 |  |
| 12 | 7:0 | Pwl Gamma Bias5 |  |
| 12 | 15:8 | Pwl Gamma Bias6 |  |
| 12 | 23:16 | Pwl Gamma Bias7 |  |
| 12 | 31:24 | Pwl Gamma Bias8 |  |
| 13 | 7:0 | Pwl Gamma Bias9 |  |
| 13 | 15:8 | Pwl Gamma Bias10 |  |
| 13 | 23:16 | Pwl Gamma Bias11 |  |
| 14 | 11:0 | PWL_Gamma_ Slope_0 |  |
| 14 | 27:16 | PWL_Gamma_ Slope_1 |  |
| 15 | 11:0 | PWL_Gamma_ Slope_2 |  |
| 15 | 27:16 | PWL_Gamma_ Slope_3 |  |
| 16 | 11:0 | PWL_Gamma_ Slope_4 |  |
| 16 | 27:16 | PWL_Gamma_ Slope_5 |  |
| 17 | 11:0 | PWL_Gamma_ Slope_6 |  |
| 17 | 27:16 | PWL_Gamma_ Slope_7 |  |
| 18 | 11:0 | PWL_Gamma_ Slope_8 |  |
| 18 | 27:16 | PWL_Gamma_ Slope_9 |  |
| 19 | 11:0 | PWL_Gamma_ Slope_10 |  |
| 19 | 27:16 | PWL_Gamma_ Slope_11 |  |
| 20 | 7:0 | Pwl Inv Gamma Point1 |  |
| 20 | 15:8 | Pwl Inv Gamma Point2 |  |
| 20 | 23:16 | Pwl Inv Gamma Point3 |  |
| 20 | 31:24 | Pwl Inv Gamma Point4 |  |
| 21 | 7:0 | Pwl Inv Gamma Point5 |  |
| 21 | 15:8 | Pwl Inv Gamma Point6 |  |
| 21 | 23:16 | Pwl Inv Gamma Point7 |  |
| 21 | 31:24 | Pwl Inv Gamma Point8 |  |
| 22 | 7:0 | Pwl Inv Gamma Point9 |  |
| 22 | 15:8 | Pwl Inv Gamma Point10 |  |
| 22 | 23:16 | Pwl Inv Gamma Point11 |  |
| 23 | 7:0 | Pwl Inv Gamma Bias1 |  |
| 23 | 15:8 | Pwl Inv Gamma Bias2 |  |
| 23 | 23:16 | Pwl Inv Gamma Bias3 |  |
| 23 | 31:24 | Pwl Inv Gamma Bias4 |  |
| 24 | 7:0 | Pwl Inv Gamma Bias5 |  |
| 24 | 15:8 | Pwl Inv Gamma Bias6 |  |
| 24 | 23:16 | Pwl Inv Gamma Bias7 |  |
| 24 | 31:24 | Pwl Inv Gamma Bias8 |  |
| 25 | 7:0 | Pwl Inv Gamma Bias9 |  |
| 25 | 15:8 | Pwl Inv Gamma Bias10 |  |
| 25 | 23:16 | Pwl Inv Gamma Bias11 |  |
| 26 | 11:0 | PWL_INV_GAMMA_ Slope_0 |  |
| 26 | 27:16 | PWL_INV_GAMMA_ Slope_1 |  |
| 27 | 11:0 | PWL_INV_GAMMA_ Slope_2 |  |
| 27 | 27:16 | PWL_INV_GAMMA_ Slope_3 |  |
| 28 | 11:0 | PWL_INV_GAMMA_ Slope_4 |  |
| 28 | 27:16 | PWL_INV_GAMMA_ Slope_5 |  |
| 29 | 11:0 | PWL_INV_GAMMA_ Slope_6 |  |
| 29 | 27:16 | PWL_INV_GAMMA_ Slope_7 |  |
| 30 | 11:0 | PWL_INV_GAMMA_ Slope_8 |  |
| 30 | 27:16 | PWL_INV_GAMMA_ Slope_9 |  |
| 31 | 11:0 | PWL_INV_GAMMA_ Slope_10 |  |
| 31 | 27:16 | PWL_INV_GAMMA_ Slope_11 |  |
| 32 | 14:0 | Offset In R |  |
| 32 | 30:16 | Offset In G |  |
| 33 | 14:0 | Offset In B |  |
| 33 | 30:16 | Offset Out B |  |
| 34 | 14:0 | Offset Out R |  |
| 34 | 30:16 | Offset Out G |  |
| 35 | 9:0 | D1 Out |  |
| 35 | 19:10 | DOut Default |  |
| 35 | 29:20 | DIn Default |  |
| 35 | 30 | Fullrangemappingenable | 0=basicmode; 1=advancemode |
| 36 | 9:0 | D1 In |  |
| 36 | 30:28 | Compressionlineshift |  |
| 36 | 31 | Xvyccdecencenable | 0=todisablebothxvyccdecodeandxvyccencode; 1=bothxvyccdecodeandxvyccencodeareenabled |
| 37 | 0 | Cpi Override | 1=overridecpicalculation |
| 37 | 24:11 | Basicmodescalingfactor |  |
| 37 | 29 | Lumachormaonlycorrection | 0=lumaonlycorrection; 1=chormaonlycorrection |
| 37 | 31:30 | Gcc Basicmodeselection | 0=default; 1=scalingfactor; 2=singleaxisgammacorrection; 3=scalingfactorwithfixedluma |

### VEBOX_STD_STE_STATE

29 dwords (Intel media driver `mhw_vebox_hwcmd_g9_X.h`).

| DW | Bits | Field | Values |
|---|---|---|---|
| 0 | 0 | STD Enable |  |
| 0 | 1 | STE Enable |  |
| 0 | 2 | Output Control | 0=outputpixels; 1=outputstddecisions |
| 0 | 9:4 | Sat Max |  |
| 0 | 15:10 | Hue Max |  |
| 0 | 23:16 | UMid |  |
| 0 | 31:24 | VMid |  |
| 1 | 7:0 | Sin |  |
| 1 | 17:10 | Cos |  |
| 1 | 20:18 | Hs Margin |  |
| 1 | 27:21 | Diamond Du |  |
| 1 | 30:28 | Diamond Margin |  |
| 1 | 31 | STD Score Output |  |
| 2 | 6:0 | Diamond Dv |  |
| 2 | 12:7 | Diamond Th |  |
| 2 | 20:13 | Diamond Alpha |  |
| 3 | 7 | VY_STD_Enable |  |
| 3 | 15:8 | YPoint1 |  |
| 3 | 23:16 | YPoint2 |  |
| 3 | 31:24 | YPoint3 |  |
| 4 | 7:0 | YPoint4 |  |
| 4 | 12:8 | YSlope1 |  |
| 4 | 17:13 | YSlope2 |  |
| 5 | 15:0 | INV_Margin_VYL |  |
| 5 | 31:16 | Inv Skin Types Margin | 20=skintypemargin |
| 6 | 15:0 | Inv Margin Vyu |  |
| 6 | 23:16 | P0 L |  |
| 6 | 31:24 | P1 L |  |
| 7 | 7:0 | P2 L |  |
| 7 | 15:8 | P3 L |  |
| 7 | 23:16 | B0 L |  |
| 7 | 31:24 | B1 L |  |
| 8 | 7:0 | B2 L |  |
| 8 | 15:8 | B3 L |  |
| 8 | 26:16 | S0 L |  |
| 9 | 10:0 | S1 L |  |
| 9 | 21:11 | S2 L |  |
| 10 | 10:0 | S3 L |  |
| 10 | 18:11 | P0 U |  |
| 10 | 26:19 | P1 U |  |
| 11 | 7:0 | P2 U |  |
| 11 | 15:8 | P3 U |  |
| 11 | 23:16 | B0 U |  |
| 11 | 31:24 | B1 U |  |
| 12 | 7:0 | B2 U |  |
| 12 | 15:8 | B3 U |  |
| 12 | 26:16 | S0 U |  |
| 13 | 10:0 | S1 U |  |
| 13 | 21:11 | S2 U |  |
| 14 | 10:0 | S3 U |  |
| 14 | 11 | Skin Types Enable | 0=disable |
| 14 | 19:12 | Skin Types Thresh |  |
| 14 | 27:20 | Skin Types Margin |  |
| 15 | 6:0 | Satp1 |  |
| 15 | 13:7 | Satp2 |  |
| 15 | 20:14 | Satp3 |  |
| 15 | 30:21 | Satb1 |  |
| 16 | 9:0 | Satb2 |  |
| 16 | 19:10 | Satb3 |  |
| 16 | 30:20 | Sats0 |  |
| 17 | 10:0 | Sats1 |  |
| 17 | 21:11 | Sats2 |  |
| 18 | 10:0 | Sats3 |  |
| 18 | 17:11 | Huep1 | 122=6 |
| 18 | 24:18 | Huep2 |  |
| 18 | 31:25 | Huep3 |  |
| 19 | 9:0 | Hueb1 |  |
| 19 | 19:10 | Hueb2 |  |
| 19 | 29:20 | Hueb3 |  |
| 20 | 10:0 | Hues0 |  |
| 20 | 21:11 | Hues1 |  |
| 21 | 10:0 | Hues2 |  |
| 21 | 21:11 | Hues3 |  |
| 22 | 6:0 | Satp1 Dark |  |
| 22 | 13:7 | Satp2 Dark |  |
| 22 | 20:14 | Satp3 Dark |  |
| 22 | 30:21 | Satb1 Dark |  |
| 23 | 9:0 | Satb2 Dark |  |
| 23 | 19:10 | Satb3 Dark |  |
| 23 | 30:20 | Sats0 Dark |  |
| 24 | 10:0 | Sats1 Dark |  |
| 24 | 21:11 | Sats2 Dark |  |
| 25 | 10:0 | Sats3 Dark |  |
| 25 | 17:11 | Huep1 Dark |  |
| 25 | 24:18 | Huep2 Dark |  |
| 25 | 31:25 | Huep3 Dark |  |
| 26 | 9:0 | Hueb1 Dark |  |
| 26 | 19:10 | Hueb2 Dark |  |
| 26 | 29:20 | Hueb3 Dark |  |
| 27 | 10:0 | Hues0 Dark |  |
| 27 | 21:11 | Hues1 Dark |  |
| 28 | 10:0 | Hues2 Dark |  |
| 28 | 21:11 | Hues3 Dark |  |

### VEBOX_TCC_STATE

11 dwords (Intel media driver `mhw_vebox_hwcmd_g9_X.h`).

| DW | Bits | Field | Values |
|---|---|---|---|
| 0 | 7 | TCC Enable |  |
| 0 | 15:8 | Satfactor1 |  |
| 0 | 23:16 | Satfactor2 |  |
| 0 | 31:24 | Satfactor3 |  |
| 1 | 15:8 | Satfactor4 |  |
| 1 | 23:16 | Satfactor5 |  |
| 1 | 31:24 | Satfactor6 |  |
| 2 | 9:0 | Basecolor1 |  |
| 2 | 19:10 | Basecolor2 |  |
| 2 | 29:20 | Basecolor3 |  |
| 3 | 9:0 | Basecolo4 |  |
| 3 | 19:10 | Basecolor5 |  |
| 3 | 29:20 | Basecolor6 |  |
| 4 | 15:0 | Colortransitslope2 |  |
| 4 | 31:16 | Colortransitslope23 |  |
| 5 | 15:0 | Colortransitslope34 |  |
| 5 | 31:16 | Colortransitslope45 |  |
| 6 | 15:0 | Colortransitslope56 |  |
| 6 | 31:16 | Colortransitslope61 |  |
| 7 | 11:2 | Colorbias1 |  |
| 7 | 21:12 | Colorbias2 |  |
| 7 | 31:22 | Colorbias3 |  |
| 8 | 11:2 | Colorbias4 |  |
| 8 | 21:12 | Colorbias5 |  |
| 8 | 31:22 | Colorbias6 |  |
| 9 | 2:0 | Ste Slope Bits |  |
| 9 | 12:8 | Ste Threshold |  |
| 9 | 18:16 | Uv Threshold Bits |  |
| 9 | 30:24 | Uv Threshold |  |
| 10 | 8:0 | Uvmaxcolor |  |
| 10 | 31:16 | Inv Uvmaxcolor |  |

### VEBOX_PROCAMP_STATE

2 dwords (Intel media driver `mhw_vebox_hwcmd_g9_X.h`).

| DW | Bits | Field | Values |
|---|---|---|---|
| 0 | 0 | Procamp Enable |  |
| 0 | 12:1 | Brightness | 0=or00 |
| 0 | 27:17 | Contrast | 128=10infixedpointu47 |
| 1 | 15:0 | Sin CS |  |
| 1 | 31:16 | Cos CS |  |

### VEBOX_STATE

DW0 opcode bits `0x74020000`; 16 dwords (Intel media driver `mhw_vebox_hwcmd_g9_X.h`).

| DW | Bits | Field | Values |
|---|---|---|---|
| 0 | 11:0 | Dword Length |  |
| 0 | 20:16 | Subopcode B |  |
| 0 | 23:21 | Subopcode A |  |
| 0 | 26:24 | Command Opcode | 4=vebox |
| 0 | 28:27 | Pipeline | 2=media |
| 0 | 31:29 | Command Type | 3=parallelvideopipe |
| 1 | 0 | Color Gamut Expansion Enable |  |
| 1 | 1 | Color Gamut Compression Enable |  |
| 1 | 2 | Global IECP Enable |  |
| 1 | 3 | Dn Enable | 0=donotdenoiseframe; 1=denoiseframe |
| 1 | 4 | Di Enable | 0=donotcalculatedi; 1=calculatedi |
| 1 | 5 | Dn Di First Frame | 0=notfirstfield previouscleansurfacestateisvalid; 1=firstfield previouscleansurfacestateisinvalid |
| 1 | 6 | Downsample Method422to420 | 0=droplowerchromaofthepair; 1=averageverticallyalignedchromas |
| 1 | 7 | Downsample Method444to422 | 0=droprightchromaofthepair; 1=averagehorizontallyalignedchromas |
| 1 | 9:8 | Di Output Frames | 0=outputbothframes; 1=outputpreviousframeonly; 2=outputcurrentframeonly |
| 1 | 10 | Demosaic Enable |  |
| 1 | 11 | Vignette Enable |  |
| 1 | 12 | Alpha Plane Enable |  |
| 1 | 13 | Hot Pixel Filtering Enable |  |
| 1 | 15:14 | Single Slice Vebox Enable | 0=bothslicesenabled; 1=slice0enabled; 2=slice1enables |
| 1 | 16 | LACE Correction Enable |  |
| 1 | 17 | Disable Encoder Statistics |  |
| 1 | 18 | Disable Temporal Denoise Filter |  |
| 1 | 19 | Single Pipe Enable | 0=default; 1=enable |
| 1 | 21 | Forward Gamma Correction Enable |  |
| 1 | 31:25 | State Surface Control Bits |  |
| 2 | 31:12 | DN/DI State Pointer Low |  |
| 3 | 15:0 | DN/DI State Pointer High |  |
| 4 | 31:12 | IECP State Pointer Low |  |
| 5 | 15:0 | IECP State Pointer High |  |
| 6 | 31:12 | Gamut State Pointer Low |  |
| 7 | 15:0 | Gamut State Pointer High |  |
| 8 | 31:12 | Vertex Table State Pointer Low |  |
| 9 | 15:0 | Vertex Table State Pointer High |  |
| 10 | 31:12 | Capture Pipe State Pointer Low |  |
| 11 | 15:0 | Capture Pipe State Pointer High |  |
| 12 | 31:12 | LACE LUT Table State Pointer Low |  |
| 13 | 15:0 | LACE LUT Table State Pointer High |  |
| 13 | 31:30 | Arbitration Priority Control For Lace Lut | 0=highestpriority; 1=secondhighestpriority; 2=thirdhighestpriority; 3=lowestpriority |
| 14 | 63:12 (64-bit field, continues into DW15) | Gamma Correction Values Address |  |

### VEBOX_SURFACE_STATE

DW0 opcode bits `0x74000000`; 9 dwords (Intel media driver `mhw_vebox_hwcmd_g9_X.h`).

| DW | Bits | Field | Values |
|---|---|---|---|
| 0 | 11:0 | Dword Length |  |
| 0 | 20:16 | Subopcode B | 0=vebox |
| 0 | 23:21 | Subopcode A | 0=vebox |
| 0 | 26:24 | Media Command Opcode | 4=vebox |
| 0 | 28:27 | Media Command Pipeline | 2=media |
| 0 | 31:29 | Command Type | 3=parallelvideopipe |
| 1 | 0 | Surface Identification | 0=inputsurfaceanddenoisedcurrentoutputsurface; 1=outputsurface allexceptthedenoisedcurrentoutputsurface |
| 2 | 17:4 | Width |  |
| 2 | 31:18 | Height |  |
| 3 | 0 | Tile Walk | 0=tilewalkxmajor; 1=tilewalkymajor |
| 3 | 1 | Tiled Surface | 0=false; 1=true |
| 3 | 2 | Half Pitch for Chroma |  |
| 3 | 19:3 | Surface Pitch |  |
| 3 | 24 | Bayer Pattern Format | 0=8 bitinputata8 bitstride; 1=16 bitinputata16 bitstride |
| 3 | 26:25 | Bayer Pattern Offset | 0=y0isblue; 1=y0isred; 2=y0isgreen pixelatx1 y0isred; 3=y0isgreen pixelatx1 y0isblue |
| 3 | 27 | Interleave Chroma |  |
| 3 | 31:28 | Surface Format | 0=ycrcbnormal; 1=ycrcbswapuvy; 2=ycrcbswapuv; 3=ycrcbswapy; 4=planar4208; 5=packed444a8; 6=packed42216; 7=r10g10b10a2unormr10g10b10a2unormsrgb; 8=r8g8b8a8unormr8g8b8a8unormsrgb; 9=packed44416; 10=planar42216; 11=y8unorm; 12=planar42016; 13=r16g16b16a16; 14=bayerpattern; 15=y16unorm |
| 4 | 14:0 | Y Offset for U |  |
| 4 | 28:16 | X Offset for U |  |
| 5 | 14:0 | Y Offset for V |  |
| 5 | 28:16 | X Offset for V |  |
| 6 | 14:0 | Y Offset for Frame |  |
| 6 | 30:16 | X Offset for Frame |  |
| 7 | 16:0 | Derived Surface Pitch |  |
| 8 | 16:0 | Surface Pitch for Skin Score Output Surfaces |  |

### VEBOX_TILING_CONVERT

DW0 opcode bits `0x74010000` (command type 3, pipeline 2, opcode 4, sub-opcode A 0, sub-opcode B 1, as iHD's constructor sets them; its enumerations leave these values unnamed); 5 dwords (Intel media driver `mhw_vebox_hwcmd_g9_X.h`).

| DW | Bits | Field | Values |
|---|---|---|---|
| 0 | 11:0 | Dword Length |  |
| 0 | 20:16 | Subopcode B |  |
| 0 | 23:21 | Subopcode A |  |
| 0 | 26:24 | Command Opcode |  |
| 0 | 28:27 | Pipeline |  |
| 0 | 31:29 | Command Type |  |
| 1 | 10:0 | Input Surface Control Bits |  |
| 1 | 63:12 (64-bit field, continues into DW2) | Input Address |  |
| 3 | 10:0 | Output Surface Control Bits |  |
| 3 | 63:12 (64-bit field, continues into DW4) | Output Address |  |

### VEB_DI_IECP

DW0 opcode bits `0x74030000`; 24 dwords (Intel media driver `mhw_vebox_hwcmd_g9_X.h`).

| DW | Bits | Field | Values |
|---|---|---|---|
| 0 | 11:0 | Dword Length |  |
| 0 | 20:16 | Subopb | 3=vebdiiecp |
| 0 | 23:21 | Subopa | 0=vebdiiecp |
| 0 | 26:24 | Opcode | 4=vebox |
| 0 | 28:27 | Pipeline | 2=media |
| 0 | 31:29 | Command Type | 3=parallelvideopipe |
| 1 | 13:0 | Ending X |  |
| 1 | 29:16 | Starting X |  |
| 2 | 6:1 | Current Frame Surface Control Bits Index To Memory Object Control State Mocs Tables |  |
| 2 | 7 | Current Frame Surface Control Bits Memory Compression Enable |  |
| 2 | 8 | Current Frame Surface Control Bits Memory Compression Mode |  |
| 2 | 10:9 | Current Frame Surface Control Bits Tiled Resource Mode For Output Frame Surface Base Address |  |
| 2 | 31:12 | Current Frame Input Address |  |
| 3 | 15:0 | Current Frame Input Address High |  |
| 3 | 31:30 | Current Frame Input Surface Arbitration Priority Control |  |
| 4 | 6:1 | Previous Frame Surface Control Bits Index To Memory Object Control State Mocs Tables |  |
| 4 | 7 | Previous Frame Surface Control Bits Memory Compression Enable |  |
| 4 | 8 | Previous Frame Surface Control Bits Memory Compression Mode |  |
| 4 | 10:9 | Previous Frame Surface Control Bits Tiled Resource Mode For Output Frame Surface Base Address |  |
| 4 | 31:12 | Previous Frame Input Address |  |
| 5 | 15:0 | Previous Frame Input Address High |  |
| 5 | 31:30 | Previous Frame Input Surface Arbitration Priority Control |  |
| 6 | 6:1 | Stmm Input Surface Control Bits Index To Memory Object Control State Mocs Tables |  |
| 6 | 7 | Stmm Input Surface Control Bits Memory Compression Enable |  |
| 6 | 8 | Stmm Input Surface Control Bits Memory Compression Mode |  |
| 6 | 10:9 | Stmm Input Surface Control Bits Tiled Resource Mode For Output Frame Surface Base Address |  |
| 6 | 31:12 | Stmm Input Address |  |
| 7 | 15:0 | Stmm Input Address High |  |
| 7 | 31:30 | Stmm Input Surface Arbitration Priority Control |  |
| 8 | 6:1 | Stmm Output Surface Control Bits Index To Memory Object Control State Mocs Tables |  |
| 8 | 7 | Stmm Output Surface Control Bits Memory Compression Enable |  |
| 8 | 8 | Stmm Output Surface Control Bits Memory Compression Mode |  |
| 8 | 10:9 | Stmm Output Surface Control Bits Tiled Resource Mode For Output Frame Surface Base Address |  |
| 8 | 31:12 | Stmm Output Address |  |
| 9 | 15:0 | Stmm Output Address High |  |
| 9 | 31:30 | Stmm Output Surface Arbitration Priority Control |  |
| 10 | 6:1 | Denoised Current Output Surface Control Bits Index To Memory Object Control State Mocs Tables |  |
| 10 | 7 | Denoised Current Output Surface Control Bits Memory Compression Enable |  |
| 10 | 8 | Denoised Current Output Surface Control Bits Memory Compression Mode |  |
| 10 | 10:9 | Denoised Current Output Surface Control Bits Tiled Resource Mode For Output Frame Surface Base Address |  |
| 10 | 31:12 | Denoised Current Frame Output Address |  |
| 11 | 15:0 | Denoised Current Frame Output Address High |  |
| 11 | 31:30 | Denoised Current Output Surface Arbitration Priority Control |  |
| 12 | 6:1 | Current Frame Output Surface Control Bits Index To Memory Object Control State Mocs Tables |  |
| 12 | 7 | Current Frame Output Surface Control Bits Memory Compression Enable |  |
| 12 | 8 | Current Frame Output Surface Control Bits Memory Compression Mode |  |
| 12 | 10:9 | Current Frame Output Surface Control Bits Tiled Resource Mode For Output Frame Surface Base Address |  |
| 12 | 31:12 | Current Frame Output Address |  |
| 13 | 15:0 | Current Frame Output Address High |  |
| 13 | 31:30 | Current Frame Output Surface Arbitration Priority Control | 0=highestpriority; 1=secondhighestpriority; 2=thirdhighestpriority; 3=lowestpriority |
| 14 | 6:1 | Previous Frame Output Surface Control Bits Index To Memory Object Control State Mocs Tables |  |
| 14 | 7 | Previous Frame Output Surface Control Bits Memory Compression Enable |  |
| 14 | 8 | Previous Frame Output Surface Control Bits Memory Compression Mode |  |
| 14 | 10:9 | Previous Frame Output Surface Control Bits Tiled Resource Mode For Output Frame Surface Base Address |  |
| 14 | 31:12 | Previous Frame Output Address |  |
| 15 | 15:0 | Previous Frame Output Address High |  |
| 15 | 31:30 | Previous Frame Output Surface Arbitration Priority Control |  |
| 16 | 6:1 | Statistics Output Surface Control Bits Index To Memory Object Control State Mocs Tables |  |
| 16 | 7 | Statistics Output Surface Control Bits Memory Compression Enable |  |
| 16 | 8 | Statistics Output Surface Control Bits Memory Compression Mode |  |
| 16 | 10:9 | Statistics Output Surface Control Bits Tiled Resource Mode For Output Frame Surface Base Address |  |
| 16 | 31:12 | Statistics Output Address |  |
| 17 | 15:0 | Statistics Output Address High |  |
| 17 | 31:30 | Statistics Output Surface Arbitration Priority Control | 0=highestpriority; 1=secondhighestpriority; 2=thirdhighestpriority; 3=lowestpriority |
| 18 | 6:1 | Alpha Vignette Control Bits Index To Memory Object Control State Mocs Tables |  |
| 18 | 7 | Alpha Vignette Control Bits Memory Compression Enable |  |
| 18 | 8 | Alpha Vignette Control Bits Memory Compression Mode |  |
| 18 | 10:9 | Alpha Vignette Control Bits Tiled Resource Mode For Output Frame Surface Base Address |  |
| 18 | 31:12 | Alpha Vignette Correction Address |  |
| 19 | 15:0 | Alpha/Vignette Correction Address High |  |
| 19 | 31:30 | Alpha Vignette Correction Surface Arbitration Priority Control | 0=highestpriority; 1=secondhighestpriority; 2=thirdhighestpriority; 3=lowestpriority |
| 20 | 6:1 | Lace Ace Rgb Histogram Control Bits Index To Memory Object Control State Mocs Tables |  |
| 20 | 7 | Lace Ace Rgb Histogram Control Bits Memory Compression Enable |  |
| 20 | 8 | Lace Ace Rgb Histogram Control Bits Memory Compression Mode |  |
| 20 | 10:9 | Lace Ace Rgb Histogram Control Bits Tiled Resource Mode For Output Frame Surface Base Address |  |
| 20 | 31:12 | Lace Ace Rgb Histogram Output Address |  |
| 21 | 15:0 | Lace Ace Rgb Histogram Output Address High |  |
| 21 | 31:30 | Lace Ace Rgb Histogram Surface Arbitration Priority Control |  |
| 22 | 6:1 | Skin Score Output Control Bits Index To Memory Object Control State Mocs Tables |  |
| 22 | 7 | Skin Score Output Control Bits Memory Compression Enable |  |
| 22 | 8 | Skin Score Output Control Bits Memory Compression Mode |  |
| 22 | 10:9 | Skin Score Output Control Bits Tiled Resource Mode For Output Frame Surface Base Address |  |
| 22 | 31:12 | Skin Score Output Address |  |
| 23 | 15:0 | Skin Score Output Address High |  |
| 23 | 31:30 | Skin Score Output Surface Arbitration Priority Control |  |

### VEB_DI_IECP_COMMAND_SURFACE_CONTROL_BITS

1 dwords (Intel media driver `mhw_vebox_hwcmd_g9_X.h`).

| DW | Bits | Field | Values |
|---|---|---|---|
| 0 | 6:1 | Index to Memory Object Control State (MOCS) Tables |  |
| 0 | 7 | Memory Compression Enable |  |
| 0 | 8 | Memory Compression Mode | 0=horizontalcompressionmode; 1=verticalcompressionmode |
| 0 | 10:9 | Tiled Resource Mode For Output Frame Surface Base Address | 0=trmodenone; 1=trmodetileyf; 2=trmodetileys |

### VEBOX_VERTEX_TABLE_ENTRY

1 dwords (Intel media driver `mhw_vebox_hwcmd_g9_X.h`).

| DW | Bits | Field | Values |
|---|---|---|---|
| 0 | 11:0 | Vertex table entry 0 - Cv(12 bits) |  |
| 0 | 27:16 | Vertex table entry 0 - Lv(12 bits) |  |

### SFC_AVS_STATE

DW0 opcode bits `0x75020000`; 3 dwords (Intel media driver `mhw_sfc_hwcmd_g9_X.h`).

| DW | Bits | Field | Values |
|---|---|---|---|
| 0 | 11:0 | Dword Length |  |
| 0 | 20:16 | Subopcodeb | 2=sfcavsstate |
| 0 | 22:21 | Subopcodea | 0=common |
| 0 | 26:23 | Media Command Opcode | 10=mediamisc |
| 0 | 28:27 | Pipeline | 2=media |
| 0 | 31:29 | Command Type | 3=parallelvideopipe |
| 1 | 2:0 | Transition Area with 8 Pixels |  |
| 1 | 6:4 | Transition Area with 4 Pixels |  |
| 1 | 31:24 | Sharpness Level | 0=contribute 1 from the smooth scalar; 255=contribute 1 from the sharp scalar |
| 2 | 7:0 | MAX Derivative Point 8 |  |
| 2 | 23:16 | Max Derivative 4 Pixels |  |

### SFC_IEF_STATE

DW0 opcode bits `0x75030000`; 24 dwords (Intel media driver `mhw_sfc_hwcmd_g9_X.h`).

| DW | Bits | Field | Values |
|---|---|---|---|
| 0 | 11:0 | Dword Length |  |
| 0 | 20:16 | Subopcodeb | 3=sfciefstate |
| 0 | 22:21 | Subopcodea | 0=common |
| 0 | 26:23 | Media Command Opcode | 10=mediamisc |
| 0 | 28:27 | Pipeline | 2=media |
| 0 | 31:29 | Command Type | 3=parallelvideopipe |
| 1 | 5:0 | Gain Factor |  |
| 1 | 11:6 | Weak Edge Threshold |  |
| 1 | 17:12 | Strong Edge Threshold |  |
| 1 | 22:18 | R3 XCoefficient |  |
| 1 | 27:23 | R3 CCoefficient |  |
| 2 | 7:0 | Global Noise Estimation |  |
| 2 | 10:8 | Non Edge Weight |  |
| 2 | 13:11 | Regular Weight |  |
| 2 | 16:14 | Strong Edge Weight |  |
| 2 | 21:17 | R5 XCoefficient |  |
| 2 | 26:22 | R5 Cx Coefficient |  |
| 2 | 31:27 | R5 CCoefficient |  |
| 3 | 7:0 | STD Sin(alpha) |  |
| 3 | 15:8 | STD Cos(alpha) |  |
| 3 | 21:16 | Sat Max |  |
| 3 | 27:22 | Hue Max |  |
| 4 | 10:0 | S3 U |  |
| 4 | 14:12 | Diamond Margin |  |
| 4 | 15 | Vy Std Enable |  |
| 4 | 23:16 | UMid |  |
| 4 | 31:24 | VMid |  |
| 5 | 6:0 | Diamond Dv |  |
| 5 | 12:7 | Diamond Th |  |
| 5 | 20:13 | Diamond Alpha |  |
| 5 | 23:21 | Hs Margin |  |
| 5 | 30:24 | Diamond Du |  |
| 5 | 31 | Skin Detail Factor | 0=detailrevealed; 1=notdetailrevealed |
| 6 | 7:0 | YPoint1 |  |
| 6 | 15:8 | YPoint2 |  |
| 6 | 23:16 | YPoint3 |  |
| 6 | 31:24 | YPoint4 |  |
| 7 | 15:0 | Inv Margin Vyl |  |
| 8 | 15:0 | Inv Margin Vyu |  |
| 8 | 23:16 | P0 L |  |
| 8 | 31:24 | P1 L |  |
| 9 | 7:0 | P2 L |  |
| 9 | 15:8 | P3 L |  |
| 9 | 23:16 | B0 L |  |
| 9 | 31:24 | B1 L |  |
| 10 | 7:0 | B2 L |  |
| 10 | 15:8 | B3 L |  |
| 10 | 26:16 | S0 L |  |
| 10 | 31:27 | YSlope2 |  |
| 11 | 10:0 | S1 L |  |
| 11 | 21:11 | S2 L |  |
| 12 | 10:0 | S3 L |  |
| 12 | 18:11 | P0 U |  |
| 12 | 26:19 | P1 U |  |
| 12 | 31:27 | YSlope1 |  |
| 13 | 7:0 | P2 U |  |
| 13 | 15:8 | P3 U |  |
| 13 | 23:16 | B0 U |  |
| 13 | 31:24 | B1 U |  |
| 14 | 7:0 | B2 U |  |
| 14 | 15:8 | B3 U |  |
| 14 | 26:16 | S0 U |  |
| 15 | 10:0 | S1 U |  |
| 15 | 21:11 | S2 U |  |
| 16 | 0 | Transform Enable |  |
| 16 | 1 | YUV Channel Swap |  |
| 16 | 15:3 | C0 |  |
| 16 | 28:16 | C1 |  |
| 17 | 12:0 | C2 |  |
| 17 | 25:13 | C3 |  |
| 18 | 12:0 | C4 |  |
| 18 | 25:13 | C5 |  |
| 19 | 12:0 | C6 |  |
| 19 | 25:13 | C7 |  |
| 20 | 12:0 | C8 |  |
| 21 | 10:0 | Offset In1 |  |
| 21 | 21:11 | Offset Out1 |  |
| 22 | 10:0 | Offset In2 |  |
| 22 | 21:11 | Offset Out2 |  |
| 23 | 10:0 | Offset In3 |  |
| 23 | 21:11 | Offset Out3 |  |

### SFC_LOCK

DW0 opcode bits `0x75000000`; 2 dwords (Intel media driver `mhw_sfc_hwcmd_g9_X.h`).

| DW | Bits | Field | Values |
|---|---|---|---|
| 0 | 11:0 | Dword Length |  |
| 0 | 20:16 | Subopcodeb | 0=sfclock |
| 0 | 22:21 | Subopcodea | 0=common |
| 0 | 26:23 | Media Command Opcode | 10=mediamisc |
| 0 | 28:27 | Pipeline | 2=media |
| 0 | 31:29 | Command Type | 3=parallelvideopipe |
| 1 | 0 | VE-SFC Pipe Select |  |
| 1 | 1 | Pre-Scaled Output Surface Output Enable |  |

### SFC_STATE

DW0 opcode bits `0x75010000`; 34 dwords in the Intel media driver `mhw_sfc_hwcmd_g9_X.h` (dwords 32 and 33 reserved, so its dword-length field is 0x20); the SKL PRM Vol 2a gives 32 dwords (length 0x1E). The fields below are the same in both.

| DW | Bits | Field | Values |
|---|---|---|---|
| 0 | 11:0 | Dword Length |  |
| 0 | 20:16 | Subopcodeb | 1=sfcstate |
| 0 | 22:21 | Subopcodea | 0=common |
| 0 | 26:23 | Media Command Opcode | 10=mediamisc |
| 0 | 28:27 | Pipeline | 2=media |
| 0 | 31:29 | Command Type | 3=parallelvideopipe |
| 1 | 3:0 | Sfc Pipe Mode | 0=vd-to-sfc avs; 1=ve-to-sfc avs + ief + rotation; 4=ve-to-sfc integral image |
| 1 | 7:4 | Sfc Input Chroma Sub Sampling | 0=400; 1=420; 2=422horizonatal; 4=4 4 4progressiveinterleaved |
| 1 | 10:8 | Vd Ve Input Ordering Mode | 0=16x16 block z-scan order - no shift; 1=16x16 block z-scan order - 4 pixels shift upward; 2=8x8 block jpeg z-scan order; 4=16x16 block vp8 row-scan order - no shift |
| 2 | 11:0 | Input Frame Resolution Width |  |
| 2 | 27:16 | Input Frame Resolution Height |  |
| 3 | 3:0 | Output Surface Format Type | 0=ayuv; 1=a8b8g8r8; 2=a2r10g10b10; 3=r5g6b5; 4=nv12; 5=yuyv; 6=uyvy; 7=integral 32; 8=integral 64 |
| 3 | 5 | Rgba Channel Swap Enable |  |
| 3 | 7:6 | Pre- AVS Chroma Downsampling Enable |  |
| 3 | 10:8 | Pre-AVS Chroma Downsampling co-siting position Vertical Direction |  |
| 3 | 14:12 | Pre-AVS Chroma Downsampling co-siting position Horizontal Direction |  |
| 4 | 0 | Ief Enable | 0=disable; 1=enable |
| 4 | 1 | Skin Tone Tuned IEF_Enable |  |
| 4 | 2 | Ief4 Smooth Enable | 0=ief is operating as a content adaptive detail filter based on 5x5 region.; 1=ief is operating as a content adaptive smooth filter based on 3x3 region |
| 4 | 5:4 | Avs Filter Mode | 0=5x5poly phasefilterbilinear adaptive; 1=8x8poly phasefilterbilinear adaptive; 2=bilinearfilteronly |
| 4 | 6 | Adaptive Filter For All Channels | 0=disableadaptivefilteronuvrbchannels; 1=enableadaptivefilteronuvrbchannels |
| 4 | 7 | Avs Scaling Enable | 0=disable; 1=enable |
| 4 | 8 | Bypass YAdaptive Filtering | 0=enableyadaptivefiltering; 1=disableyadaptivefiltering |
| 4 | 9 | Bypass XAdaptive Filtering | 0=enablexadaptivefiltering; 1=disablexadaptivefiltering |
| 4 | 12 | Chroma Upsampling Enable |  |
| 4 | 17:16 | Rotation Mode | 0=0 degrees; 1=90clockwise; 2=180clockwise; 3=270clockwise |
| 4 | 18 | Color Fill Enable |  |
| 4 | 19 | CSC Enable |  |
| 5 | 11:0 | Source Region Width |  |
| 5 | 27:16 | Source Region Height |  |
| 6 | 11:0 | Source Region Horizontal Offset |  |
| 6 | 27:16 | Source Region Vertical Offset |  |
| 7 | 11:0 | Output Frame Width |  |
| 7 | 27:16 | Output Frame Height |  |
| 8 | 11:0 | Scaled Region Size Width |  |
| 8 | 27:16 | Scaled Region Size Height |  |
| 9 | 12:0 | Scaled Region Horizontal Offset |  |
| 9 | 28:16 | Scaled Region Vertical Offset |  |
| 10 | 9:0 | Gray Bar Pixel - U/G |  |
| 10 | 25:16 | Gray Bar Pixel - Y/R |  |
| 11 | 9:0 | Gray Bar Pixel - A |  |
| 11 | 25:16 | Gray Bar Pixel - V/B |  |
| 12 | 9:0 | UV Default value for U channel (For Mono Input Support) |  |
| 12 | 25:16 | UV Default value for V channel (For Mono Input Support) |  |
| 13 | 9:0 | Alpha Default Value |  |
| 14 | 20:0 | Scaling Factor Height | 0=reserved |
| 15 | 20:0 | Scaling Factor Width | 0=reserved |
| 17 | 31:12 | Output Frame Surface Base Address |  |
| 18 | 15:0 | Output Frame Surface Base Address High |  |
| 19 | 6:1 | Output Frame Surface Base Address - Index to Memory Object Control State (MOCS) Tables |  |
| 19 | 8:7 | Output Frame Surface Base Address - Arbitration Priority Control |  |
| 19 | 9 | Output Frame Surface Base Address - Memory Compression Enable |  |
| 19 | 10 | Output Frame Surface Base Address Memory Compression Mode | 0=verticalcompression; 1=horizontalcompression |
| 19 | 12 | Output Frame Surface Base Address Row Store Scratch Buffer Cache Select | 0=output frame surface base address row store scratch buffer cache select disable |
| 19 | 14:13 | Output Surface Tiled Mode | 0=trmodenone; 1=trmodetileyf; 2=trmodetileys |
| 20 | 31:12 | AVS Line Buffer Surface Base Address |  |
| 21 | 15:0 | AVS Line Buffer Surface Base Address High |  |
| 22 | 6:1 | AVS Line Buffer Base Address - Index to Memory Object Control State (MOCS) Tables |  |
| 22 | 8:7 | AVS Line Buffer Base Address - Arbitration Priority Control |  |
| 22 | 9 | Avs Line Buffer Base Address Memory Compression Enable | 0=avs line buffer base address memory compression enable disable |
| 22 | 10 | Avs Line Buffer Base Address Memory Compression Mode | 0=avs line buffer base address memory compression mode horizontalcompressionmode |
| 22 | 12 | Avs Line Buffer Base Address Row Store Scratch Buffer Cache Select | 0=avs line buffer base address row store scratch buffer cache select llc |
| 22 | 14:13 | Avs Line Buffer Tiled Mode | 0=trmodenone; 1=trmodetileyf; 2=trmodetileys |
| 23 | 31:12 | IEF Line Buffer Surface Base Address |  |
| 24 | 15:0 | IEF Line Buffer Surface Base Address High |  |
| 25 | 6:1 | IEF Line Buffer Base Address - Index to Memory Object Control State (MOCS) Tables |  |
| 25 | 8:7 | IEF Line Buffer Base Address - Arbitration Priority Control |  |
| 25 | 9 | Ief Line Buffer Base Address Memory Compression Enable | 0=ief line buffer base address memory compression enable disable |
| 25 | 10 | Ief Line Buffer Base Address Memory Compression Mode |  |
| 25 | 12 | Ief Line Buffer Base Address Row Store Scratch Buffer Cache Select | 0=ief line buffer base address row store scratch buffer cache select llc |
| 25 | 14:13 | Ief Line Buffer Tiled Mode | 0=trmodenone; 1=trmodetileyf; 2=trmodetileys |
| 29 | 0 | Output Surface Tile Walk | 0=tilewalkxmajor; 1=tilewalkymajor |
| 29 | 1 | Output Surface Tiled | 0=false; 1=true |
| 29 | 2 | Output Surface Half Pitch For Chroma |  |
| 29 | 19:3 | Output Surface Pitch |  |
| 29 | 27 | Output Surface Interleave Chroma Enable |  |
| 29 | 31:28 | Output Surface Format |  |
| 30 | 13:0 | Output Surface Y Offset For U |  |
| 30 | 29:16 | Output Surface X Offset For U |  |
| 31 | 13:0 | Output Surface Y Offset For V |  |
| 31 | 29:16 | Output Surface X Offset For V |  |


