# Intel Gen11 (Ice Lake, Elkhart Lake, Jasper Lake): video engine programming

Companion to [Gen11IceLake.md](Gen11IceLake.md), section 13. The command layouts are in
[Gen11IceLake.VideoCommands.md](Gen11IceLake.VideoCommands.md); this file gives the order in which a driver emits them, the
status registers it reads back, the size of every scratch buffer it must allocate, and the rules for splitting work across two
VDBOXes. Mesa's Vulkan video driver (`src/intel/vulkan/genX_cmd_video.c`, `genX_cmd_video_enc.c`) covers H.264/H.265/AV1 only on
later generations; the Gen11 facts below come from Intel's media driver, which is the reference for this generation.

Source tree for everything not marked otherwise: `intel-media-driver` (`media_driver/agnostic/gen11/...` for Gen11 classes,
`media_driver/agnostic/common/...` for the shared code they derive from, `media_common/agnostic/common/hw/vdbox/mhw_vdbox.h` for
enumerations). File names below are relative to those folders. Codec syntax (what to put into each field from the bitstream
headers) follows the codec specifications (ITU-T H.264, H.265, ISO 13818-2, SMPTE 421M, ITU-T T.81, VP8 RFC 6386, VP9 bitstream
specification); this file does not restate them.

## 1. Platform media capabilities

From `media_driver/linux/gen11/ddi/media_sku_wa_g11.cpp` and `media_sysinfo_g11.cpp`:

| Item | Ice Lake | Elkhart / Jasper Lake |
|---|---|---|
| Decode, MFX | AVC (long format), MPEG-2, VC-1, JPEG, VP8 | same |
| Decode, HCP | HEVC Main, Main10, 4:2:2 10-bit, 4:4:4 8/10-bit; VP9 profile 0-3 (8/10-bit, 4:2:0 and 4:4:4) | same |
| Encode | AVC (PAK and VDEnc), MPEG-2, JPEG, VP8, HEVC (PAK and VDEnc, Main/Main10/4:4:4 8 and 10-bit; 4:2:2 VDEnc off), VP9 VDEnc (8/10-bit, 4:2:0 and 4:4:4) | same set as reported by the kernel's codec query |
| SFC | present (`FtrSFCPipe`) | present |
| Second VCS | not exposed to the media driver as a separate ring (`FtrVcs2 = 0`, "virtual VDBOX ring is used"); the second VDBOX is reached through the balanced engine and scalability (section 6) | only one VDBOX |
| VEBOX slices | two when the part has at least 4 subslices (`GEN11_VEBOX2_SUBSLICES`) (`FtrSingleVeboxSlice` cleared), else one | one |
| Memory compression for codec surfaces | off (`FtrMemoryCompression`, `FtrHcpDecMemoryCompression` = 0, `WaDisableCodecMmc`) | off |
| Surface tiling | Tile-Y (`FtrTileY`) | Tile-Y |
| Workarounds that change programming | `WaDummyReference` (send a dummy reference index list for intra slices, section 3.3), `Wa4kAlignUVOffsetNV12LinearSurface` (UV plane of linear NV12 at a 4 KiB boundary), `WaAlignYUVResourceToLCU` (source and reconstructed surfaces padded to the LCU size), `Wa_Vp9UnalignedHeight`, `Wa16KInputHeightNV12Planar420`, `WaArbitraryNumMbsInSlice`, `WaSuperSliceHeaderPacking` | same table |

Threads per EU are 7 (`GEN11_THREADS_PER_EU`); the media driver computes the thread count as EUs x 7.

## 2. Registers the driver reads and writes

The media driver names VDBOX registers by their VCS0 address (engine base `0x1C0000`). Before it emits MI_LOAD_REGISTER_IMM,
MI_STORE_REGISTER_MEM, MI_LOAD_REGISTER_MEM or MI_LOAD_REGISTER_REG on a video engine it converts any address in
`0x1C0000`-`0x1FFFFF` to `address & 0x3FFF` and sets the command's "add CS MMIO start offset" bit (MI_LRI DW0 bit 19, MI_SRM/MI_LRM
DW0 bit 19, MI_LRR bits 18 (source) and 19 (destination); bit names in [Gen11IceLake.Commands.md](Gen11IceLake.Commands.md)). The
command streamer then adds its own base, so the same batch works on VCS0 and on the second VDBOX (`mhw_mi_g11_X.cpp`,
`IsRelativeMMIO` and the Add*Cmd overrides). A driver that patches absolute addresses per engine instead must use the second
VDBOX's base from section 5.1 of the main document.

| Offset (VCS0) | Name in the media driver | Use |
|---|---|---|
| `0x1C008C` | CS engine ID | Read to learn which VDBOX a balanced context ran on |
| `0x1C0178` / `0x1C017C` | watchdog counter control / threshold (engine + `0x178` / `0x17C`) | Media watchdog: the driver writes the threshold and starts it around each frame (`AddWatchdogTimerStartCmd`), stops it afterwards |
| `0x1C0600` + 8n | GPR n (engine + `0x600`) | Scratch for MI_MATH and conditional batch ends |
| `0x1C0800` | MFX error flags | Read after an MFX frame; non-zero means a decode error |
| `0x1C0850` | MFX frame CRC | Debug CRC of the decoded frame |
| `0x1C0868` | MFX MB count | Macroblocks decoded; compared with the expected count for error concealment |
| `0x1C08A0` | MFC bitstream byte count (frame) | Encoded bytes of an MFX encode |
| `0x1C08A4` | MFC bitstream syntax-element bit count | |
| `0x1C08B4` / `0x1C08B8` | MFC image status mask / control | Control layout in the table below; the BRC pass loop tests it and stores it per pass |
| `0x1C08BC` | MFC QP status count | |
| `0x1C08D0` | MFC bitstream byte count per slice | |
| `0x1C0954` | MFC AVC number of slices | |
| `0x1C0900`-`0x1C0928` | VP8 BSP encode statistics (MFX_VP8_BRC_*) | VP8 encode BRC inputs |
| `0x1C2000` | HUC_STATUS | Bit 15 is set by firmware while the kernel ran without a critical error (HEVC short-to-long conversion fails when it is clear); bit 30 HEVC/VP9 VDEnc BRC error, bit 29 AVC VDEnc BRC error, bit 31 "re-encode" request from the PAK integration kernel (`mhw_vdbox_huc_interface.h`) |
| `0x1C2014` | HuC micro-kernel header info | |
| `0x1C23B0` | HUC_STATUS2 | Bit 6 set means a valid kernel image is loaded in IMEM; bits 15:1 are error flags |
| `0x1C2800` | HCP decode status | |
| `0x1C2804` | HCP CABAC status | |
| `0x1C2828` | HCP front-end stream-out data size | Size written by the CABAC front end in scalable decode |
| `0x1C28A0` / `0x1C28A4` | HCP encoded bitstream byte count (frame / frame without header) | |
| `0x1C28A8` | HCP syntax-element bit count | |
| `0x1C28B8` / `0x1C28BC` | HCP image status mask / control | Same use as the MFC pair |
| `0x1C28C0` | HCP QP status count | |
| `0x1C28C8` | HCP slice count | |
| `0x1C28DC` | VDEnc mode timer | |
| `0x1C28E0` / `0x1C28E4` | HCP VP9 encoded byte count (frame / without header) | |
| `0x1C28F0` / `0x1C28F4` | HCP VP9 image status mask / control | |

Image status control as the media driver decodes it (`mhw_vdbox_hcp_interface.h`, `MHW_VDBOX_IMAGE_STATUS_CONTROL`):

| Bits | MFX (AVC/MPEG-2/JPEG/VP8 encode) | HCP (HEVC/VP9 encode) |
|---|---|---|
| 0 | max macroblock size conformance flag | LCU maximum size violated |
| 1 | frame bit count flag (frame exceeded the size limit) | frame bit count over-run |
| 2 | panic | frame bit count under-run |
| 3 | missing Huffman code (JPEG encode) | reserved |
| 7:4 | reserved | reserved |
| 11:8 | total number of passes | total number of passes |
| 12 | VDEnc slice overflow error | reserved |
| 14:13 | number-of-passes polarity change | reserved |
| 15 | cumulative slice QP polarity change | reserved |
| 22:16 | suggested slice QP delta, bits 6:0 of the field | cumulative frame loop-filter delta |
| 23 | suggested slice QP delta, bit 7 of the field | reserved |
| 31:24 | cumulative slice delta QP | cumulative frame delta QP |

Sources: `media_driver/agnostic/gen11/hw/mhw_mmio_g11.h` (offsets), `mhw_vdbox_hcp_g11_X.cpp`, `mhw_vdbox_mfx_g11_X.cpp`,
`mhw_vdbox_huc_g11_X.cpp` (which register means what). Bit meanings beyond those listed are not given in the sources read.

## 3. Decode command order

Every frame starts with the prolog the driver uses for any batch on a video engine: MI_STORE_DATA_IMM of a "started" tag to the
status buffer, then the codec commands, then
MI_FLUSH_DW (with video pipeline cache invalidate) and MI_STORE_DATA_IMM/MI_STORE_REGISTER_MEM of the status registers above, then
MI_BATCH_BUFFER_END. HCP frames end with VD_PIPELINE_FLUSH (HEVC or VP9 pipeline done, wait for done) before the MI_FLUSH_DW. All
commands on one engine in one batch; MFX_WAIT is inserted between an MFX/HCP pipeline switch inside one batch.

### 3.1 HEVC (HCP, `codechal_decode_hevc.cpp`, `codechal_decode_hevc_g11.cpp`)

Picture level, in order:

1. HCP_PIPE_MODE_SELECT (codec select decode, standard HEVC; pipe work mode and multi-engine mode from section 6).
2. HCP_SURFACE_STATE for the destination, then one per distinct reference surface format when references differ (the Gen11 code
   sends the destination and, for 4:4:4/10-bit, the reference surface state).
3. HCP_PIPE_BUF_ADDR_STATE (destination, the scratch buffers of section 5, collocated MV buffers, reference pictures).
4. HCP_IND_OBJ_BASE_ADDR_STATE (bitstream buffer, size).
5. HCP_QM_STATE for each size/prediction-type pair when scaling lists are on (flat matrices otherwise).
6. HCP_PIC_STATE.
7. HCP_TILE_STATE when tiles are enabled.
8. Scalable mode only: HCP_TILE_CODING for the virtual tile this pipe decodes.

Slice level, per slice (long format): HCP_SLICE_STATE, HCP_REF_IDX_STATE for list 0 (P and B) and list 1 (B), HCP_WEIGHTOFFSET_STATE
for list 0 and list 1 when weighted prediction applies, HCP_BSD_OBJECT. Then VD_PIPELINE_FLUSH and MI_FLUSH_DW.

Short-format input (the application gives only slice data offsets): run the HuC "short to long" (S2L) kernel first, in its own
batch on the same VDBOX:

1. HUC_IMEM_STATE with kernel descriptor 1 (S2L; `m_hucS2lKernelId`).
2. HUC_PIPE_MODE_SELECT (stream-out off, media soft reset counter as given).
3. HUC_IND_OBJ_BASE_ADDR_STATE (bitstream).
4. HUC_VIRTUAL_ADDR_STATE (region 0: the second-level batch the kernel writes; other regions as the S2L interface needs).
5. HUC_DMEM_STATE: DMEM data (picture and slice parameters) loaded at DMEM offset `0x2000` (`HUC_DMEM_OFFSET_RTOS_GEMS`,
   `media_common/agnostic/common/codec/shared/codec_def_common.h`).
6. HUC_STREAM_OBJECT then HUC_START (last stream object).
7. VD_PIPELINE_FLUSH (HuC done), MI_FLUSH_DW.
8. MI_STORE_REGISTER_MEM of HUC_STATUS2; the HEVC batch starts with MI_CONDITIONAL_BATCH_BUFFER_END on HUC_STATUS bit 15 so that a
   failed conversion skips the frame instead of feeding garbage to the HCP. The HEVC batch then calls the second-level batch the HuC
   wrote (MI_BATCH_BUFFER_START) for the slice commands.

The HuC must be authenticated before HUC_START works: on Gen11 the GuC authenticates it, and the kernel reports success through
`HUC_KERNEL_LOAD_INFO` bit 0 ([GuCHuC.md](GuCHuC.md)).

### 3.2 VP9 (HCP, `codechal_decode_vp9.cpp`, `codechal_decode_vp9_g11.cpp`)

HCP_PIPE_MODE_SELECT; HCP_SURFACE_STATE for the destination and for each of the last, golden and alt-ref references (they may have
different sizes: reference scaling); HCP_PIPE_BUF_ADDR_STATE; HCP_IND_OBJ_BASE_ADDR_STATE; HCP_VP9_SEGMENT_STATE once per enabled
segment (segment 0 only when segmentation is off); HCP_VP9_PIC_STATE; HCP_BSD_OBJECT; VD_PIPELINE_FLUSH; MI_FLUSH_DW. The
probability buffer (`HCP_VP9_PIC_STATE` points to it through the pipe buffer state) is updated by the driver on the CPU between
frames from the uncompressed header and the hardware's backward-adaptation counts; the counts buffer is one of the section 5 buffers.

### 3.3 AVC (MFX, `codechal_decode_avc.cpp`)

Picture level: MFX_PIPE_MODE_SELECT, MFX_SURFACE_STATE, MFX_PIPE_BUF_ADDR_STATE, MFX_IND_OBJ_BASE_ADDR_STATE,
MFX_BSP_BUF_BASE_ADDR_STATE, MFD_AVC_DPB_STATE, MFD_AVC_PICID_STATE (when more than 16 distinct pictures are referenced over time),
MFX_AVC_IMG_STATE, MFX_QM_STATE (4x4 intra/inter, 8x8 intra/inter), MFX_AVC_DIRECTMODE_STATE.

Slice level, per slice:

1. Short format: MFD_AVC_SLICEADDR (for every slice but the last), then MFD_AVC_BSD_OBJECT.
2. Long format, P or B slice: MFX_AVC_REF_IDX_STATE list 0; for a P slice with weighted prediction, or a B slice with explicit
   weighted bi-prediction (`weighted_bipred_idc` 1), MFX_AVC_WEIGHTOFFSET_STATE list 0; for a B slice also MFX_AVC_REF_IDX_STATE
   list 1 and, with explicit weights, MFX_AVC_WEIGHTOFFSET_STATE list 0 and list 1.
3. Long format, I slice: with `WaDummyReference` (set on Gen11) one MFX_AVC_REF_IDX_STATE pointing at a valid dummy surface.
4. MFX_AVC_SLICE_STATE, MFD_AVC_BSD_OBJECT.

### 3.4 Other MFX codecs

| Codec | Picture level after PIPE_MODE_SELECT, SURFACE, PIPE_BUF_ADDR, IND_OBJ_BASE_ADDR | Per slice | Source |
|---|---|---|---|
| MPEG-2 | MFX_BSP_BUF_BASE_ADDR_STATE, MFX_MPEG2_PIC_STATE, MFX_QM_STATE (intra and non-intra) | MFD_MPEG2_BSD_OBJECT (the driver inserts dummy slices for missing macroblock rows when error concealment is on) | `codechal_decode_mpeg2.cpp` |
| JPEG | MFX_JPEG_PIC_STATE, MFX_QM_STATE per component table, MFX_JPEG_HUFF_TABLE_STATE per DC/AC table pair | MFD_JPEG_BSD_OBJECT per scan | `codechal_decode_jpeg.cpp` |
| VC-1 | MFX_BSP_BUF_BASE_ADDR_STATE, MFX_VC1_PRED_PIPE_STATE, MFD_VC1_LONG_PIC_STATE (or MFD_VC1_SHORT_PIC_STATE), MFX_VC1_DIRECTMODE_STATE | MFD_VC1_BSD_OBJECT; an overlap-smoothing (OLP) kernel then runs on the render engine for intra pictures with overlap transform | `codechal_decode_vc1.cpp` |
| VP8 | MFX_BSP_BUF_BASE_ADDR_STATE, MFX_VP8_PIC_STATE (with the coefficient-probability buffer the driver fills from the frame header) | MFD_VP8_BSD_OBJECT (one per frame, up to 8 token partitions) | `codechal_decode_vp8.cpp` |

## 4. Encode and video processing outlines

### 4.1 HEVC VDEnc (`codechal_vdenc_hevc_g11.cpp`)

1. BRC passes (when bitrate control is on): HuC BRC init/reset (kernel descriptor 8) on the first frame or after a reset, then HuC
   BRC update (descriptor 9; 10 for the low-delay variant, 16 for look-ahead analysis) every pass. Each is a HuC sequence as in 3.1
   (IMEM, pipe mode, DMEM at `0x2000`, virtual address regions, start), wrapped in watchdog start/stop. The update kernel writes the
   second-level batch with the picture-state commands for the pass.
2. MI_CONDITIONAL_BATCH_BUFFER_END on the HuC status (skip the pass when the previous one already met the target).
3. HCP_PIPE_MODE_SELECT, HCP_SURFACE_STATE (source, reconstructed), HCP_PIPE_BUF_ADDR_STATE, HCP_IND_OBJ_BASE_ADDR_STATE,
   HCP_FQM_STATE, HCP_QM_STATE.
4. VDENC_PIPE_MODE_SELECT, VDENC_SRC_SURFACE_STATE, VDENC_REF_SURFACE_STATE, VDENC_DS_REF_SURFACE_STATE (4x down-scaled
   references), VDENC_PIPE_BUF_ADDR_STATE.
5. MI_BATCH_BUFFER_START of the HuC-written (or CPU-written for constant QP) picture-state batch: HCP_PIC_STATE, VDENC_CMD1/CMD2,
   then HCP_HEVC_VP9_RDOQ_STATE.
6. Per tile (Gen11 adds multi-tile and two-pipe encode): HCP_TILE_CODING, then per slice HCP_REF_IDX_STATE, HCP_WEIGHTOFFSET_STATE,
   HCP_SLICE_STATE, the packed slice header (HCP_PAK_INSERT_OBJECT through a second-level batch), VDENC_WEIGHTSOFFSETS_STATE,
   VDENC_WALKER_STATE.
7. VD_PIPELINE_FLUSH, MI_FLUSH_DW; store the HCP byte-count and image-status registers for the next BRC pass. In two-pipe mode the
   tile statistics of both pipes are merged by the HuC PAK integration kernel (descriptor 15) before the next pass.

### 4.2 AVC VDEnc (`codechal_vdenc_avc.cpp`)

HuC BRC init/reset (descriptor 4) and update (5); MI_CONDITIONAL_BATCH_BUFFER_END; VDENC_CONTROL_STATE; MFX_PIPE_MODE_SELECT,
MFX_SURFACE_STATE, MFX_PIPE_BUF_ADDR_STATE, MFX_IND_OBJ_BASE_ADDR_STATE, MFX_BSP_BUF_BASE_ADDR_STATE; VDENC_PIPE_MODE_SELECT,
VDENC_SRC_SURFACE_STATE, VDENC_REF_SURFACE_STATE, VDENC_DS_REF_SURFACE_STATE, VDENC_PIPE_BUF_ADDR_STATE, VDENC_CONST_QP_STATE; the
image-state batch (MFX_AVC_IMG_STATE, VDENC_AVC_COSTS_STATE, VDENC_CMD3, VDENC_IMG_STATE); MFX_QM_STATE, MFX_FQM_STATE,
MFX_AVC_DIRECTMODE_STATE; per slice the slice commands of 3.3 plus the packed headers and VDENC_WALKER_STATE; VD_PIPELINE_FLUSH,
MI_FLUSH_DW.

### 4.3 VP9 VDEnc (`codechal_vdenc_vp9_base.cpp`, `codechal_vdenc_vp9_g11.cpp`)

HuC BRC init (11), BRC update (12), probability update (13); HCP_PIPE_MODE_SELECT, MFX_WAIT, HCP_SURFACE_STATE (source,
reconstructed, references), HCP_PIPE_BUF_ADDR_STATE, HCP_IND_OBJ_BASE_ADDR_STATE, the VDENC state commands as in 4.1, the
HuC-written picture-state batch (HCP_VP9_PIC_STATE, HCP_VP9_SEGMENT_STATE, VDENC_CMD1/CMD2), per tile HCP_TILE_CODING and
VDENC_WALKER_STATE, VD_PIPELINE_FLUSH, MI_FLUSH_DW. The HuC command initializer kernel (descriptor 14) can build the picture-level
commands on the HuC instead of the CPU.

### 4.4 VEBOX with optional SFC (`vphal_render_vebox_base.cpp`, `vphal_render_sfc_base.cpp`)

1. VEBOX_STATE (DN/DI/IECP enables, pointers to the DNDI, IECP, gamut, vertex and capture-pipe state tables in memory).
2. VEBOX_SURFACE_STATE for the input, then for the output (when the output is written by the VEBOX itself).
3. With SFC output: SFC_LOCK, SFC_STATE, SFC_AVS_STATE, SFC_AVS_LUMA_Coeff_Table, SFC_AVS_CHROMA_Coeff_Table (when scaling with
   the 8-tap filter), SFC_IEF_STATE (when detail enhancement or CSC is on), SFC_FRAME_START.
4. VEB_DI_IECP (input, output, previous/denoised/statistics surfaces, the region of the frame).
5. MI_FLUSH_DW with a post-sync write of the status tag.

The SFC is shared with the VDBOX; whichever engine issues SFC_LOCK owns it until the frame ends. Only VCS0 is wired to the SFC on Ice
Lake (main document section 13).

## 5. Scratch buffer sizes (HCP)

`mhw_vdbox_hcp_g11_X.cpp`, `GetHevcBufferSize` and `GetVp9BufferSize`. Conventions: `W` and `H` are the picture size in pixels;
`Wctb`, `Hctb` are, for HEVC, the picture width and height in pixels divided by 16 and rounded up (the function always assumes the
smallest, 16x16, LCU so that the buffers suit any LCU size; the caller passes pixels), and for VP9 the width and height in 64x64
superblocks, which the caller passes directly; a cache line is 64 bytes; `/` is integer division. `bd` is 2 when the bit depth is
above 8, else 1. `nbu = 1 << (log2 LCU size - 2)`.

### 5.1 HEVC

| Buffer | Size in bytes |
|---|---|
| Deblocking filter line, deblocking filter tile line | `((2 * nbu * f * 128 * bd + 511) / 512) * 64 * Wctb`, with `f` = 1.5 for 4:4:4 and 1 otherwise (the media driver computes it in floating point and truncates) |
| Deblocking filter tile column | `((2 * nbu * f * 128 * bd + 3 * 128 * bd + 511) / 512) * 64 * Hctb`, with `f` = 1 for 4:2:0 and 1.5 otherwise |
| MV up-right column | `(LCU 64 ? 2 : 1) * 64 * Hctb` |
| Metadata line, metadata tile line | `(LCU 64 ? 2 : 1) * 64 * Wctb` (the Gen11 code uses the same expression for both) |
| Metadata tile column | `(LCU 64 ? 2 : 1) * 64 * Hctb` |
| Intra prediction up-right column, intra prediction left recon column | `k * 64 * Hctb`, `k` from the table below |
| SAO line, SAO tile line | `k * 64 * Wctb`, `k` from the table below |
| SAO tile column | `k * 64 * Hctb`, `k` from the table below |
| Current MV temporal (collocated) buffer | `max(((W + 63) / 64) * ((H + 15) / 16), ((W + 31) / 32) * ((H + 31) / 32))`, rounded up to an even number, times 64 |
| CABAC stream-out (scalable decode) | `Wctb * Hctb * worst-case CU/TU info + Wctb * Hctb + 3 * max frame size`, aligned to 64; worst-case CU/TU info is 4 cache lines for 8-bit 4:2:0 and 6 cache lines for every other format (any 10-bit, 4:2:2, 4:4:4) (`mhw_vdbox_hcp_g11_X.h`) |

`k` for the intra-prediction column buffers, indexed by bit depth and LCU size 16/32/64:

| Chroma | 8-bit | 10-bit |
|---|---|---|
| 4:2:2, 4:4:4 | 1, 2, 3 | 2, 3, 6 |
| 4:2:0, monochrome | 1, 1, 2 | 1, 2, 4 |

`k` for the SAO line buffers:

| Chroma | 8-bit | 10-bit |
|---|---|---|
| 4:2:0, 4:2:2 | 2, 3, 5 | 2, 3, 5 |
| 4:4:4 | 2, 4, 7 | 3, 4, 8 |

`k` for the SAO tile-column buffer, indexed by chroma and LCU size (bit depth does not matter):

| Chroma | LCU 16 | LCU 32 | LCU 64 |
|---|---|---|---|
| 4:2:0 | 4 | 5 | 9 |
| 4:2:2 | 5 | 7 | 12 |
| 4:4:4 | 5 | 7 | 12 |

Monochrome is rejected by the SAO tile-column calculation.

### 5.2 VP9

`Wsb`, `Hsb` are the picture size in 64x64 superblocks.

| Buffer | 4:2:0 8-bit | 4:2:0 10-bit | 4:4:4 8-bit | 4:4:4 10-bit |
|---|---|---|---|---|
| Deblocking filter line, tile line | `18 * 64 * Wsb` | `36 * 64 * Wsb` | `27 * 64 * Wsb` | `54 * 64 * Wsb` |
| Deblocking filter tile column | `17 * 64 * Hsb` | `34 * 64 * Hsb` | `25 * 64 * Hsb` | `50 * 64 * Hsb` |
| Intra prediction up-right column, left recon column (scalable decode) | `2 * 64 * Hsb` | `4 * 64 * Hsb` | `3 * 64 * Hsb` | `6 * 64 * Hsb` |

Other chroma formats (4:2:2, 4:4:0) are rejected by the size function.

| Buffer | Size in bytes |
|---|---|
| HVD line, HVD tile line | `64 * Wsb` |
| Metadata line, tile line | `5 * 64 * Wsb` |
| Metadata tile column | `5 * 64 * Hsb` |
| Current and collocated MV temporal | `9 * 64 * Wsb * Hsb` |
| Segment ID | `64 * Wsb * Hsb` |
| CABAC stream-out (scalable decode) | as for HEVC with `Wctb * Hctb` replaced by `(Wsb * 8) * (Hsb * 8)` (8x8 minimum blocks), aligned to 64 |

### 5.3 Row-store cache (on-chip SRAM instead of memory)

For small pictures some line buffers can live in the VDBOX's internal row-store SRAM. HCP_PIPE_BUF_ADDR_STATE then carries the cache
select bit and an SRAM address (in cache lines) instead of a memory address (`GetRowstoreCachingAddrs`, `mhw_vdbox_hcp_g11_X.cpp`):

| Codec and picture | Deblocking/intra (DAT) | Deblocking filter (DF) | SAO |
|---|---|---|---|
| HEVC, width <= 1920, 8-bit, not 4:4:4 | SRAM 0 | SRAM 120 | SRAM 360 |
| HEVC, width <= 1920, 8-bit, 4:4:4 | memory | SRAM 0 | SRAM 360 |
| HEVC, width <= 1920, 10-bit, not 4:4:4 | SRAM 0 | SRAM 120 | memory |
| HEVC, width <= 1920, 10-bit, 4:4:4 | SRAM 0 | memory | SRAM 120 |
| HEVC, 1920 < width <= 3840 | memory | memory | SRAM 0 |
| HEVC, wider | memory | memory | memory |
| VP9, width <= 1920, 4:2:0 8-bit | memory | SRAM 30 | n/a (HVD line in SRAM 0) |
| VP9, other formats, width <= 1920 | SRAM 30 | memory | n/a (HVD line in SRAM 0) |
| VP9, 1920 < width <= 3840 | SRAM 60 | memory | n/a (HVD line in SRAM 0) |
| VP9, wider | memory | memory | memory |

VDEnc VP9 uses SRAM offset 180 for its row store at width <= 1920 (570 for the 4:4:4/10-bit layout, `mhw_vdbox_vdenc_g11_X.h`).
Each entry applies only when the platform reports that cache as supported; otherwise the buffer is in memory.

## 6. Two-VDBOX scalable decode (HEVC and VP9)

`codechal_decode_scalability.cpp` / `.h`, used by `codechal_decode_hevc_g11.cpp` and `codechal_decode_vp9_g11.cpp`.

- A frame is decoded in one front-end pass (CABAC, pipe work mode 1 `CABAC_FE`, multi-engine mode 0) and one back-end pass per pipe
  (pipe work mode 2 `CODEC_BE`, multi-engine mode 1 left, 2 right, 3 middle for a third pipe). Pipe work mode 0 and multi-engine mode
  0 are the single-pipe legacy mode (enumerations in `mhw_vdbox.h`; fields in HCP_PIPE_MODE_SELECT DW1).
- The front end writes the CABAC stream-out buffer (5.1) and its size register (`0x1C2828`); each back end decodes one vertical
  "virtual tile" given by HCP_TILE_CODING.
- Synchronisation is by memory semaphores: the front end signals with MI_STORE_DATA_IMM / MI_ATOMIC, the back ends wait with
  MI_SEMAPHORE_WAIT (equal to the signalled value), and all back ends wait on a shared semaphore so that they start together; a final
  semaphore marks the frame done.
- When to go scalable, with two VDBOXes: when the picture is at least 4K for range-extension formats, or at least 5K for 8-bit and
  10-bit 4:2:0 (thresholds 3840x1440, 3996x1716, 5120x2160, 7680x4320 in `codechal_decode_scalability.h`), and never when the width is
  2048 or less with uneven splitting. Three pipes are reserved for 8K and above on parts with more VDBOXes, which Gen11 does not have.
- The kernel must load-balance the context across both VDBOXes (the balanced engine of the main document, section 10) so that each
  pass lands on a different box; the media driver relies on the kernel's virtual engine for this and refuses scalable mode without it.

## 7. What this file does not settle

- Bit-level meaning of the status registers beyond the bits named in section 2 (no source read gives them).
- The HuC kernels' DMEM interfaces (structure layouts the firmware expects) are defined by the media driver's structures for each
  kernel (`codechal_vdenc_hevc_g11.h`, `codechal_decode_hevc.h` and the like); they are firmware ABI, not hardware, and are not
  restated here.
- The rate-control and mode-decision algorithms of the encoders are in the HuC firmware and the VDEnc hardware, not in any source.
