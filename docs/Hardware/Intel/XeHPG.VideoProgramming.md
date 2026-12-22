# Intel Xe-HPG / Xe-LPM: video codec programming

Companion to [XeHPG.md](XeHPG.md) section 13. It gives the order in which a driver emits the video commands for each codec, the
internal buffers the hardware needs and their sizes, and the registers that report status. The command layouts are in
[XeHPG.CommandsVideo.md](XeHPG.CommandsVideo.md) (MFX, HCP, AVP, VDENC, HuC, SFC), [XeHPG.Commands.md](XeHPG.Commands.md) (MI
commands) and [XeHPG.CommandsVebox.md](XeHPG.CommandsVebox.md) (VEBOX).

Sources. Neither Linux nor Mesa's gallium drivers program the fixed-function codecs of this family beyond Mesa's Vulkan video
(`src/intel/vulkan/genX_cmd_video.c`, `genX_cmd_video_enc.c`: H.264, H.265, AV1 and VP9 decode, H.264 and H.265 encode). The sequences
below are taken from the Intel media driver (intel/media-driver, commit b8a5644), which is the reference user-space driver for these
parts:

- Meteor Lake / Arrow Lake media GT (Xe_LPM+, media 13.00): `media_softlet/agnostic/Xe_M_plus/Xe_LPM_plus_base/codec/hal/dec/*`
  and `.../codec/hal/enc/*`, registers in `media_softlet/agnostic/Xe_M_plus/Xe_LPM_plus/hw/mhw_mmio_xe_lpm_plus.h`.
- DG2 / ATS-M (Xe_HPM, media 12.55): `media_driver/media_softlet/agnostic/Xe_M/Xe_M_base/*` and `.../Xe_HPM/*`; the command order is
  the same as on Meteor Lake except where noted.
- Shared packet code: `media_softlet/agnostic/common/codec/hal/dec/*/packet/*` and `.../enc/*/packet/*`; buffer sizes in
  `media_softlet/agnostic/common/hw/vdbox/mhw_vdbox_hcp_impl.h`, `mhw_vdbox_avp_impl.h`, `mhw_vdbox_mfx_impl.h`; HuC in
  `mhw_vdbox_huc_impl.h`; register defaults in `media_softlet/agnostic/common/hw/mhw_mi_impl.h`.

Where Mesa's Vulkan driver does something differently it is said so.

## 1. Engines and register addressing

Decode and encode run on video decode engines (VCS, "VDBOX"); scaling, colour conversion and de-noise/de-interlace on video
enhancement engines (VECS, "VEBOX") and on the SFC attached to an even VCS or to a VECS. Engine register bases are in
[XeHPG.md](XeHPG.md) 5.2 (VCS0 `0x1c0000`, VCS1 `0x1c4000`, VCS2 `0x1d0000`, VCS3 `0x1d4000`, VECS0 `0x1c8000`, VECS1
`0x1d8000`). All registers below are given as offsets from the VDBOX base; within a command stream use the absolute offset of the
engine the batch runs on (the media driver writes them with `MI_STORE_REGISTER_MEM` and `MI_LOAD_REGISTER_IMM`). On the Meteor Lake
media GT the CPU reaches the same registers at `+0x380000`; commands use the offsets without it.

Each VDBOX has these register groups (the media driver's names):

| Offset from VDBOX base | Register | Use |
|---|---|---|
| `0x08c` | CS_ENGINE_ID | identifies the engine the batch is on (used to pick per-engine registers in scalable mode) |
| `0x178`, `0x17c` | WATCHDOG_COUNT_CTRL, WATCHDOG_COUNT_THRESHOLD | per-engine watchdog (VECS0 `0x1c8178`, RCS `0x2178`) |
| `0x600-0x67c` | GPR0-GPR15 | command-streamer general purpose registers, used for conditional batch ends and BRC |
| `0x800` | MFX_ERROR_FLAG | MFX decode error flags; the media driver treats `value & 0xfbff` non-zero as an error |
| `0x850` | MFX_FRAME_CRC | CRC of the decoded frame |
| `0x868` | MFX_MB_COUNT | bits 15:0 number of macroblocks with an error (concealed), as the AVC, MPEG-2 and JPEG paths read it; the VP8 path reads bits 31:18 of the same register instead (`decode_vp8_packet.cpp`), and the sources do not say which is right for VP8 |
| `0x8a0` | MFC_BITSTREAM_BYTECOUNT_FRAME | AVC encode: bytes written for the frame |
| `0x8a4` | MFC_BITSTREAM_SE_BITCOUNT_FRAME | AVC encode: syntax-element bits |
| `0x8b4`, `0x8b8` | MFC_IMAGE_STATUS_MASK, MFC_IMAGE_STATUS_CTRL | AVC encode: frame-size overflow and BRC status |
| `0x8bc` | MFC_QP_STATUS_COUNT | AVC encode: QP statistics |
| `0x8d0` | MFC_BITSTREAM_BYTECOUNT_SLICE | AVC encode: bytes of the last slice |
| `0x954` | MFC_AVC_NUM_SLICES | AVC encode: number of slices written |
| `0x2000` | HUC_STATUS | HuC status; bit 15 set = the stream-to-long (S2L) conversion failed |
| `0x2014` | HUC_UKERNEL_HDR_INFO | HuC firmware header information |
| `0x23b0` | HUC_STATUS2 | bit 6 = the HuC firmware is loaded and authenticated (IMEM loaded) |
| `0x2800` | HCP_DEC_STATUS | HEVC/VP9 decode status; bits 31:18 = number of CTBs with errors |
| `0x2804` | HCP_CABAC_STATUS | CABAC errors; `value & 0x0879` non-zero is an error |
| `0x2828` | HCP_DEBUG_FE_STREAM_OUT_SIZE | front-end stream-out size (debug) |
| `0x28a0` | HCP_ENC_BITSTREAM_BYTE_COUNT_FRAME | HEVC encode: bytes for the frame |
| `0x28a4` | HCP_ENC_BITSTREAM_BYTE_COUNT_FRAME_NO_HEADER | without inserted headers |
| `0x28a8` | HCP_ENC_BITSTREAM_SE_BIT_COUNT_FRAME | syntax-element bits |
| `0x28b8`, `0x28bc` | HCP_ENC_IMAGE_STATUS_MASK, _CTRL | HEVC encode status |
| `0x28c0` | HCP_ENC_QP_STATUS_COUNT | |
| `0x28c8` | HCP_ENC_SLICE_COUNT | |
| `0x28dc` | HCP_ENC_VDENC_MODE_TIMER | |
| `0x28e0`, `0x28e4` | HCP_VP9_ENC_BITSTREAM_BYTE_COUNT_FRAME (and NO_HEADER) | VP9 encode |
| `0x28f0`, `0x28f4` | HCP_VP9_ENC_IMAGE_STATUS_MASK, _CTRL | VP9 encode |
| `0x2920` | HCP_FRAME_CRC | CRC of the decoded HEVC/VP9 frame |
| `0x2b08` | AVP_DEC_ERROR_STATUS | AV1 decode error status |
| `0x2e48`-`0x2e64` | AVP_ENC_BITSTREAM_BYTE_COUNT_TILE, _NO_HEADER, CABAC_BIN_COUNT_TILE, CABAC_INSERTION_COUNT, MIN_SIZE_PADDING_COUNT, IMAGE_STATUS_MASK, IMAGE_STATUS_CONTROL, QP_STATUS_COUNT | AV1 encode, one dword each in that order |

VDENC registers start at `0x2d00` from the VDBOX base (absolute `0x1c2d00`, `0x1c6d00`, `0x1d2d00`, `0x1d6d00` for VDBOX 0-3).
The media driver uses the VDBOX 0 offsets of the HuC registers (`mhw_vdbox_huc_impl.h`); HuC work runs on VCS0.

Aux-table base registers for compressed surfaces (Meteor Lake only) are listed in [XeHPG.md](XeHPG.md) 9.9.

## 2. Common frame wrapper

Every frame's batch, for every codec, has this outer shape (media driver `CmdPacket` prolog and epilog, `*_packet.cpp`):

1. `MI_FORCE_WAKEUP` with both mask bits set (dword 1 bits 25 and 24): AVC, MPEG-2, JPEG and VP8 (MFX) set the MFX power well
   control (bit 9) and clear the HEVC one (bit 8); HEVC, VP9 and AV1 (HCP/AVP) set bit 8 and clear bit 9
   (`decode_*_packet.cpp`, `MI_FORCE_WAKEUP` parameters).
2. Prolog: optional marker and predication packets (conditional execution chosen by the application), on Meteor Lake the
   aux-table base load of the engine when compression is in use, and the generic prolog (frame tracking: the driver's fence value
   is stored to its tracking buffer at the end of the batch).
3. Status report start: `MI_STORE_DATA_IMM` of the submission count + 1 into the frame's slot of the status buffer
   (`media_packet_next.cpp`, `StartStatusReportNext`).
4. The codec's picture-level commands (sections 3 to 9).
5. The codec's slice- or tile-level commands, inline or in a second-level batch (`MI_BATCH_BUFFER_START` with the second-level bit).
6. `VD_PIPELINE_FLUSH` (HCP/AVP/VDENC codecs) with the codec's "wait done" and "flush" bits, then `MI_FLUSH_DW` (store a fence value
   if the driver tracks completion that way).
7. Status report end: `MI_STORE_REGISTER_MEM` of the codec's status registers (section 1) into the status buffer, `MI_FLUSH_DW`,
   then the end tag, again an `MI_STORE_DATA_IMM` of the submission count + 1 (`EndStatusReportNext`).
8. `MI_BATCH_BUFFER_END`.

`MFX_WAIT` (video pipe subtype 1, opcode 0, sub-opcode 0; dword 0 bit 8 = wait for the MFX pipe to be idle, bit 9 = also wait for
PXP) separates `*_PIPE_MODE_SELECT` from the commands before and after it in every codec below: the media driver places one
`MFX_WAIT` with bit 8 set immediately before and one immediately after each `MFX_PIPE_MODE_SELECT`, `HCP_PIPE_MODE_SELECT`,
`AVP_PIPE_MODE_SELECT` and `HUC_PIPE_MODE_SELECT`.

`VD_CONTROL_STATE` is used by the HCP, AVP and VDENC paths: once with "initialization" at the start of the picture, around
scalable-mode phases with "pipe lock"/"pipe unlock", and once with "memory implicit flush" at the end of the picture, before
`VD_PIPELINE_FLUSH`.

## 3. AVC (H.264) decode, MFX

Picture level (media driver `decode_avc_picture_packet.cpp`, `decode_avc_packet.cpp`):

1. `MFX_WAIT`
2. `MFX_PIPE_MODE_SELECT`: decode mode, standard AVC, VLD (long format) or short format (when HuC or the bitstream parser is not
   used, the media driver uses long format with the slice parameters from the application)
3. `MFX_WAIT`
4. SFC commands if the output is scaled or converted on the fly (`SFC_LOCK`, `SFC_STATE`, `SFC_AVS_STATE`, luma and chroma
   coefficient tables, `SFC_IEF_STATE`, `SFC_FRAME_START` after the slice commands)
5. `MFX_SURFACE_STATE` for the destination
6. `MFX_PIPE_BUF_ADDR_STATE`: destination, the row-store buffers below, reference pictures (16 entries)
7. `MFX_IND_OBJ_BASE_ADDR_STATE`: the bitstream buffer
8. `MFX_BSP_BUF_BASE_ADDR_STATE`: BSD/MPC and MPR row stores
9. `MFD_AVC_DPB_STATE` (short format only): reference list information
10. `MFD_AVC_PICID_STATE`: picture-ID remapping
11. `MFX_AVC_IMG_STATE`
12. `MFX_QM_STATE` four times (intra and inter, 4x4 and 8x8 scaling lists)
13. `MFX_AVC_DIRECTMODE_STATE`: direct-mode MV buffers of the references and the current picture, POC list

Per slice:

- Short format: `MFD_AVC_SLICEADDR` (needed to find the next slice start), then `MFD_AVC_BSD_OBJECT`.
- Long format: if the first slice does not start at macroblock 0, a "phantom" slice covering the missing macroblocks first
  (`MFX_AVC_SLICE_STATE` and an `MFD_AVC_BSD_OBJECT` of zero length); for P and B slices `MFX_AVC_REF_IDX_STATE` (once for P, twice
  for B: list 0 and list 1) and, when weighted prediction is explicit, `MFX_AVC_WEIGHTOFFSET_STATE` (per list); then
  `MFX_AVC_SLICE_STATE` and `MFD_AVC_BSD_OBJECT`.

End: `MI_FLUSH_DW`, status registers MFX_ERROR_FLAG, MFX_FRAME_CRC, MFX_MB_COUNT.

Internal buffers (`media_softlet/agnostic/common/codec/hal/dec/avc/packet/decode_avc_picture_packet.cpp` for the row stores,
`.../avc/features/decode_avc_mv_buffers.cpp` for the MV buffer; sizes for a picture `widthMB` macroblocks wide and `heightMB`
high; `mhw_vdbox_mfx_impl.h` only gives the internal row-store cache addresses used instead of the BSD/MPC and MPR buffers when the
row-store cache is enabled):

| Buffer | Size in bytes |
|---|---|
| deblocking filter row store | widthMB * 4 * 64 |
| BSD/MPC row store | widthMB * 2 * 64 |
| intra row store | widthMB * 64 |
| MPR row store | widthMB * 2 * 64 |
| direct-mode MV buffer, per picture | 64 * widthMB * (heightMB rounded up to even) |

## 4. HEVC (H.265) decode, HCP

Picture level (`decode_hevc_picture_packet.cpp`):

1. `VD_CONTROL_STATE` initialization
2. `MFX_WAIT`, `HCP_PIPE_MODE_SELECT`, `MFX_WAIT`
3. in scalable (multi-VDBOX) decode only: `VD_CONTROL_STATE` pipe lock (real-tile and back-end phases)
4. `HCP_SURFACE_STATE` for the destination and for every reference format (one per surface id)
5. `HCP_PIPE_BUF_ADDR_STATE`: destination, the internal buffers of 4.1, reference pictures and their collocated MV buffers
6. `HCP_IND_OBJ_BASE_ADDR_STATE`: the bitstream
7. `HCP_QM_STATE` (scaling lists for every size and type)
8. `HCP_PIC_STATE`
9. `HCP_TILE_STATE` when tiles are enabled (column and row positions)

Per slice, in a second-level batch:

1. `HCP_PALETTE_INITIALIZER_STATE` (screen-content coding only)
2. `HCP_SLICE_STATE`
3. `HCP_REF_IDX_STATE`: list 0 for P and B slices, list 1 for B slices
4. `HCP_WEIGHTOFFSET_STATE`: list 0, and list 1 for B, when weighted prediction is on
5. `HCP_BSD_OBJECT`: the slice data

End: `VD_CONTROL_STATE` memory implicit flush, `VD_PIPELINE_FLUSH` (wait for HEVC done, flush HEVC, wait for the VD command
parser), `MI_FLUSH_DW`. Status: HCP_DEC_STATUS (affected CTB count = `(value & 0xfffc0000) >> 18`), HCP_CABAC_STATUS (`& 0x0879`),
HCP_FRAME_CRC.

**Short-format HEVC** (the application supplies only slice data, no slice headers parsed by software) first runs the HuC
stream-to-long conversion on the same engine:

1. `HUC_IMEM_STATE` (select the firmware kernel already loaded and authenticated)
2. `MFX_WAIT`, `HUC_PIPE_MODE_SELECT`, `MFX_WAIT`
3. `HUC_IND_OBJ_BASE_ADDR_STATE`: the bitstream
4. `HUC_VIRTUAL_ADDR_STATE`: up to 16 buffers the firmware reads and writes (the long-format slice parameters it produces)
5. `HUC_DMEM_STATE`: the parameter block for the firmware, placed at HuC data memory offset `0x2000`
6. per slice: `HUC_STREAM_OBJECT` (the slice data) and `HUC_START` (with "last stream object" set on the final slice)
7. `VD_PIPELINE_FLUSH` (wait for HuC done, flush HuC)

Then check HUC_STATUS bit 15 (conversion failed) and HUC_STATUS2 bit 6 (firmware loaded). The media driver also defines a HuC
error mask of `0xfffe`, labelled as applying to the second status register, but no code in the tree reads it, so which register
and bits it covers is not shown (`mhw_vdbox_huc_impl.h`). The HEVC long-format decode above follows in the same batch.

### 4.1 HCP internal buffer sizes (HEVC)

From `mhw_vdbox_hcp_impl.h` (`GetHcpBufSize`). `widthInCtb` = ceil(width / 16) and `heightInCtb` = ceil(height / 16): the media
driver uses 16-pixel units for every CTB size (it notes this as a workaround that over-allocates). `log2Ctb` = log2 of the CTB size
(4, 5 or 6); `units` = 2^(log2Ctb - 2) (4x4 blocks along a CTB edge); `bdf` = 2 if the maximum bit depth is above 8, else 1; a cache
line is 64 bytes. Index `[a][b]` below: `a` = 0 for 8-bit (for SAO buffers: below 12-bit), 1 otherwise; `b` = 0, 1, 2 for CTB 16,
32, 64.

| Buffer | Size in bytes |
|---|---|
| deblocking line | ceil(2 * units * f * 128 * bdf / 512) * 64 * widthInCtb, f = 1.5 for 4:4:4, else 1 |
| deblocking tile line | 2 * (the same per-CTB value) * 64 * widthInCtb |
| deblocking tile column | 2 * ceil((2 * units * f * 128 * bdf + 3 * 128 * bdf) / 512) * 64 * heightInCtb, f = 1 for 4:2:0, else 1.5 |
| MV up-right column | 64 * heightInCtb |
| metadata line | (log2Ctb = 6 ? 2 : 1) * 64 * widthInCtb |
| metadata tile line | (log2Ctb = 6 ? 4 : 2) * 64 * widthInCtb |
| metadata tile column | (log2Ctb = 6 ? 4 : 2) * 64 * heightInCtb |
| intra prediction up-right column | c * 64 * heightInCtb, c from the table below |
| intra prediction left reconstruction column | c * 64 * heightInCtb, c from the table below |
| SAO line | c * 64 * widthInCtb |
| SAO tile line | c * 64 * widthInCtb |
| SAO tile column | c * 64 * heightInCtb, c = {8, 10, 18} for 4:2:0 and {10, 14, 24} for 4:2:2 and 4:4:4 (CTB 16, 32, 64); monochrome is rejected |
| SAO row store (HSAO) | align4(widthInCtb + 3 * ceil(width / 128)) * 16 |
| current/collocated MV temporal, per picture | 64 * max(even(ceil(width / 64) * ceil(height / 16)), even(ceil(width / 32) * ceil(height / 32))), where even() rounds up to an even number |
| CABAC stream-out (scalable decode) | align64(widthInCtb * heightInCtb * W + widthInCtb * heightInCtb + 3 * maximum frame size), W = 256 bytes for 8-bit 4:2:0, 384 otherwise |

Per-CTB cache-line counts `c`:

| Buffer | Chroma | [0][0] | [0][1] | [0][2] | [1][0] | [1][1] | [1][2] |
|---|---|---|---|---|---|---|---|
| intra up-right column | 4:2:0, 4:2:2 | 1 | 1 | 1 | 1 | 2 | 2 |
| intra up-right column | 4:4:4 | 1 | 2 | 2 | 2 | 3 | 3 |
| intra left recon column | 4:2:0 | 1 | 2 | 2 | 1 | 2 | 4 |
| intra left recon column | 4:2:2, 4:4:4 | 1 | 2 | 3 | 2 | 3 | 6 |
| SAO line | 4:2:0, 4:2:2 | 2 | 3 | 5 | 2 | 4 | 6 |
| SAO line | 4:4:4 | 3 | 4 | 7 | 3 | 5 | 8 |
| SAO tile line | 4:2:0, 4:2:2 | 4 | 6 | 10 | 4 | 8 | 12 |
| SAO tile line | 4:4:4 | 6 | 8 | 14 | 6 | 10 | 16 |

The row-store buffers (deblocking line, intra, metadata line, SAO line) may instead live in the VDBOX's internal row-store cache
when the picture is narrow enough; the media driver enables that per buffer and then passes a cache address instead of a buffer
(`IsRowStoreCachingSupported`). Using memory buffers is always valid.

## 5. VP9 decode, HCP

Picture level (`decode_vp9_picture_packet.cpp`):

1. `VD_CONTROL_STATE` initialization
2. `MFX_WAIT`, `HCP_PIPE_MODE_SELECT` (codec VP9), `MFX_WAIT`
3. `HCP_SURFACE_STATE` for the destination and each reference (last, golden, alternate)
4. `HCP_PIPE_BUF_ADDR_STATE`, `HCP_IND_OBJ_BASE_ADDR_STATE`
5. `HCP_VP9_SEGMENT_STATE` for each of the 8 segments (or one when segmentation is off)
6. `HCP_VP9_PIC_STATE`
7. in scalable mode: `HCP_TILE_CODING` per tile column
8. `HCP_BSD_OBJECT`: the compressed frame data

The probability tables are updated before decoding: either by a HuC "probability update" firmware run in a separate packet (media
driver) or by software. End: `VD_PIPELINE_FLUSH`, `MI_FLUSH_DW`; status HCP_DEC_STATUS and HCP_FRAME_CRC.

### 5.1 HCP internal buffer sizes (VP9)

From `GetVP9BufSize`. `widthSb`, `heightSb` = picture size in 64x64 superblocks. Multipliers in cache lines per superblock:

| Chroma | Bit depth | deblock row (line, tile line) | deblock column | intra prediction |
|---|---|---|---|---|
| 4:2:0 | 8 | 18 | 17 | 2 |
| 4:2:0 | 10, 12 | 36 | 34 | 4 |
| 4:4:4 | 8 | 27 | 25 | 3 |
| 4:4:4 | 10, 12 | 54 | 50 | 6 |

| Buffer | Size in bytes |
|---|---|
| deblocking line, deblocking tile line | widthSb * row multiplier * 64 |
| deblocking tile column | heightSb * column multiplier * 64 |
| metadata line, metadata tile line | widthSb * 5 * 64 |
| metadata tile column | heightSb * 5 * 64 |
| current and collocated MV temporal | widthSb * heightSb * 9 * 64 |
| segment ID | widthSb * heightSb * 64 |
| HVD line, HVD tile | widthSb * 64 |
| intra prediction up-right and left-reconstruction columns (scalable mode) | intra multiplier * heightSb * 64 |
| CABAC stream-out (scalable mode) | align64(n * W + n + 3 * maximum frame size), n = (widthSb * 8) * (heightSb * 8), W as in 4.1 |

Other chroma formats are rejected.

## 6. AV1 decode, AVP

Picture level (`decode_av1_picture_packet.cpp`), emitted once into a second-level batch that is re-run for every tile:

1. `VD_CONTROL_STATE` initialization
2. `MFX_WAIT`, `AVP_PIPE_MODE_SELECT`, `MFX_WAIT`
3. `AVP_SURFACE_STATE` for the reconstructed (destination) picture; for frames that are not key or intra-only frames, one for each
   of the 8 reference slots (intra frame plus the 7 inter references); one for the intra-block-copy picture when intra BC is
   allowed; one for the film-grain output when grain is applied (`AddAllCmds_AVP_SURFACE_STATE`)
4. `AVP_PIPE_BUF_ADDR_STATE`: destination, references, the internal buffers of 6.1, CDF tables
5. `AVP_IND_OBJ_BASE_ADDR_STATE`: the tile-group data
6. `AVP_PIC_STATE`
7. `AVP_INTER_PRED_STATE`
8. `AVP_SEGMENT_STATE` once per active segment

Per tile (`decode_av1_tile_packet.cpp`):

1. `AVP_INLOOP_FILTER_STATE`
2. `AVP_FILM_GRAIN_STATE` when film grain is applied
3. `AVP_TILE_CODING`: tile id, tile-group number and id, tile column and row position in superblocks, tile width and height in
   superblocks minus 1, "first tile in tile group", "last tile in tile group", "last tile of the frame", "last tile of a column",
   "last tile of a row", "disable CDF update" (from the frame header), "disable frame context update" unless this is the
   context-update tile, number of active back-end pipes = 1, number of tile columns and rows in the frame
4. `AVP_BSD_OBJECT`: tile data offset and size

End of frame: `VD_CONTROL_STATE` memory implicit flush (with AVP selected), `VD_PIPELINE_FLUSH` (wait for AVP done, flush AVP),
`MI_FLUSH_DW`. Status: AVP_DEC_ERROR_STATUS.

### 6.1 AVP internal buffer sizes

Generated by a script from the media driver tables `avpBufferSize` and `avpBufferSizeExt` (`mhw_vdbox_avp_impl.h`) and the order
of the `AvpBufferType` enumeration (`mhw_vdbox_avp_cmdpar.h`; the enumeration order, not the comments beside the table rows, is
what the table is indexed by: note that the deblocking tile-line V buffer comes before U). The four W columns are cache lines per
superblock for 8-bit or 10-bit content with 64x64 or 128x128 superblocks; E is a constant number of extra cache lines. In the size
formula, T = superblocks per tile width, F = superblocks per frame width, H = superblocks per frame height. The result is in 64-byte
cache lines: multiply by 64 for bytes.

| # | Buffer | W: 8-bit SB64 | 8-bit SB128 | 10-bit SB64 | 10-bit SB128 | E: 8-bit SB64 | 8-bit SB128 | 10-bit SB64 | 10-bit SB128 | Size in cache lines |
|---|---|---|---|---|---|---|---|---|---|---|
| 0 | segmentIdBuffer | 2 | 8 | 2 | 8 | 0 | 0 | 0 | 0 | (SB128 ? 8 : 2) * F * H |
| 1 | mvTemporalBuffer | 4 | 16 | 4 | 16 | 0 | 0 | 0 | 0 | (SB128 ? 16 : 4) * F * H |
| 2 | bsdLineBuffer | 2 | 4 | 2 | 4 | 0 | 0 | 0 | 0 | T * W |
| 3 | bsdTileLineBuffer | 2 | 4 | 2 | 4 | 0 | 0 | 0 | 0 | F * W |
| 4 | intraPredLineBuffer | 2 | 4 | 4 | 8 | 0 | 0 | 0 | 0 | T * W |
| 5 | intraPredTileLineBuffer | 2 | 4 | 4 | 8 | 0 | 0 | 0 | 0 | F * W |
| 6 | spatialMvLineBuffer | 4 | 8 | 4 | 8 | 0 | 0 | 0 | 0 | T * W |
| 7 | spatialMvTileLineBuffer | 4 | 8 | 4 | 8 | 0 | 0 | 0 | 0 | F * W |
| 8 | lrMetaTileColBuffer | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1 | H * W + E |
| 9 | lrTileLineYBuffer | 7 | 7 | 7 | 7 | 0 | 0 | 0 | 0 | tile columns * 7 |
| 10 | lrTileLineUBuffer | 5 | 5 | 5 | 5 | 0 | 0 | 0 | 0 | tile columns * 5 |
| 11 | lrTileLineVBuffer | 5 | 5 | 5 | 5 | 0 | 0 | 0 | 0 | tile columns * 5 |
| 12 | deblockLineYBuffer | 9 | 17 | 11 | 21 | 0 | 0 | 0 | 0 | T * W |
| 13 | deblockLineUBuffer | 3 | 4 | 3 | 5 | 0 | 0 | 0 | 0 | T * W |
| 14 | deblockLineVBuffer | 3 | 4 | 3 | 5 | 0 | 0 | 0 | 0 | T * W |
| 15 | deblockTileLineYBuffer | 9 | 17 | 11 | 21 | 0 | 0 | 0 | 0 | F * W |
| 16 | deblockTileLineVBuffer | 3 | 4 | 3 | 5 | 0 | 0 | 0 | 0 | F * W |
| 17 | deblockTileLineUBuffer | 3 | 4 | 3 | 5 | 0 | 0 | 0 | 0 | F * W |
| 18 | deblockTileColYBuffer | 8 | 16 | 10 | 20 | 0 | 0 | 0 | 0 | H * W |
| 19 | deblockTileColUBuffer | 2 | 4 | 3 | 5 | 0 | 0 | 0 | 0 | H * W |
| 20 | deblockTileColVBuffer | 2 | 4 | 3 | 5 | 0 | 0 | 0 | 0 | H * W |
| 21 | cdefLineBuffer | 8 | 16 | 10 | 20 | 1 | 1 | 2 | 2 | T * W + E |
| 22 | cdefTileLineBuffer | 8 | 16 | 10 | 20 | 1 | 1 | 2 | 2 | F * W + E |
| 23 | cdefTileColBuffer | 8 | 16 | 10 | 20 | 1 | 1 | 2 | 2 | H * W + E |
| 24 | cdefMetaTileLineBuffer | 1 | 1 | 1 | 1 | 0 | 0 | 0 | 0 | tile columns |
| 25 | cdefMetaTileColBuffer | 1 | 1 | 1 | 1 | 1 | 1 | 1 | 1 | H * W + E |
| 26 | cdefTopLeftCornerBuffer | 1 | 1 | 1 | 1 | 0 | 0 | 0 | 0 | tiles in frame * W |
| 27 | superResTileColYBuffer | 22 | 44 | 29 | 58 | 22 | 44 | 29 | 58 | H * W + E |
| 28 | superResTileColUBuffer | 8 | 16 | 10 | 20 | 8 | 16 | 10 | 20 | H * W + E |
| 29 | superResTileColVBuffer | 8 | 16 | 10 | 20 | 8 | 16 | 10 | 20 | H * W + E |
| 30 | lrTileColYBuffer | 9 | 17 | 11 | 22 | 2 | 2 | 2 | 2 | H * W + E |
| 31 | lrTileColUBuffer | 5 | 9 | 6 | 12 | 1 | 1 | 1 | 1 | H * W + E |
| 32 | lrTileColVBuffer | 5 | 9 | 6 | 12 | 1 | 1 | 1 | 1 | H * W + E |
| 33 | frameStatusErrBuffer | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 1 |
| 34 | dbdStreamoutBuffer | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 1 |
| 35 | fgTileColBuffer | 2 | 4 | 3 | 5 | 1 | 1 | 1 | 1 | H * W + E |
| 36 | fgSampleTmpBuffer | 96 | 96 | 192 | 192 | 0 | 0 | 0 | 0 | W + E |
| 37 | lrTileColAlignBuffer | 4 | 8 | 5 | 10 | 1 | 1 | 1 | 1 | H * W + E |

Size formulas by class (`CalculateBufferSize`):

| Class | Buffers | Cache lines |
|---|---|---|
| row store | bsd line, spatial MV line, intra prediction line, deblocking line Y/U/V | T * W |
| row store with extra | CDEF line | T * W + E |
| tile line | bsd, spatial MV, intra prediction, deblocking Y/U/V tile line | F * W |
| tile line with extra | CDEF tile line | F * W + E |
| tile column | deblocking tile column Y/U/V | H * W |
| tile column with extra | CDEF tile column, CDEF meta tile column, super-resolution tile column Y/U/V, loop-restoration tile column Y/U/V, loop-restoration meta tile column, loop-restoration tile column align, film-grain tile column | H * W + E |
| per tile | CDEF top-left corner | (tiles in the frame) * W |
| per tile column | CDEF meta tile line | tile columns |
| per tile column | loop-restoration tile line Y | tile columns * 7 |
| per tile column | loop-restoration tile line U, V | tile columns * 5 |
| frame | segment ID | (128x128 superblocks ? 8 : 2) * F * H |
| frame | MV temporal (current and each collocated) | (128x128 ? 16 : 4) * F * H |
| fixed | frame status error, DBD stream-out | 1 |
| fixed | film-grain sample template | W + E |

Encode-only buffers computed by the same function (bytes before the final multiplication by 64, as the media driver computes
them): tile-size stream-out = tile columns^2 * 64; tile statistics stream-out = 512; CU stream-out = align64(F * H * (CUs per
superblock: 256 for 128x128, 64 for 64x64) * 8); SSE line and tile line (single pipe) = ((F + 3) * 64 * 16) << 1.

## 7. JPEG, MPEG-2 and VP8 decode, MFX

JPEG (`decode_jpeg_picture_packet.cpp`): `MFX_WAIT`, `MFX_PIPE_MODE_SELECT` (JPEG), `MFX_WAIT`, `MFX_SURFACE_STATE`,
`MFX_PIPE_BUF_ADDR_STATE`, `MFX_IND_OBJ_BASE_ADDR_STATE`, `MFX_JPEG_PIC_STATE`; then `MFX_QM_STATE` for each quantization table
used, `MFX_JPEG_HUFF_TABLE_STATE` for each Huffman table, and per scan `MFD_JPEG_BSD_OBJECT`; `MI_FLUSH_DW`.

MPEG-2 (`decode_mpeg2_picture_packet.cpp`): `MFX_WAIT`, `MFX_PIPE_MODE_SELECT` (MPEG-2, VLD), `MFX_WAIT`, `MFX_SURFACE_STATE`,
`MFX_PIPE_BUF_ADDR_STATE`, `MFX_IND_OBJ_BASE_ADDR_STATE`, `MFX_BSP_BUF_BASE_ADDR_STATE` (only when the deblocking/BSD row store is
needed), `MFX_MPEG2_PIC_STATE`, `MFX_QM_STATE` twice (intra and non-intra matrices); per slice `MFD_MPEG2_BSD_OBJECT` in a
second-level batch (the media driver also inserts "phantom" slices to cover macroblocks the bitstream skipped); `MI_FLUSH_DW`.

VP8 (`decode_vp8_picture_packet.cpp`): `MFX_WAIT`, `MFX_PIPE_MODE_SELECT` (VP8), `MFX_WAIT`, `MFX_SURFACE_STATE`,
`MFX_PIPE_BUF_ADDR_STATE`, `MFX_IND_OBJ_BASE_ADDR_STATE`, `MFX_BSP_BUF_BASE_ADDR_STATE`, `MFX_VP8_PIC_STATE`,
`MFD_VP8_BSD_OBJECT`; `MI_FLUSH_DW`.

Status for all three: MFX_ERROR_FLAG, MFX_FRAME_CRC, MFX_MB_COUNT.

## 8. Encode with VDENC

### 8.1 AVC encode

Per frame (media driver `encode_avc_vdenc_packet.cpp`; BRC = bit-rate control run by HuC firmware before the frame):

1. `MI_FORCE_WAKEUP` (MFX well), `VDENC_CONTROL_STATE` (initialization)
2. `MFX_WAIT`, `MFX_PIPE_MODE_SELECT` (encode, AVC, VDENC enabled), `MFX_WAIT`
3. `MFX_SURFACE_STATE` for the reconstructed picture and the source
4. `MFX_PIPE_BUF_ADDR_STATE` (reconstructed picture, references, row stores, stream-out), `MFX_IND_OBJ_BASE_ADDR_STATE` (the
   output bitstream and its end), `MFX_BSP_BUF_BASE_ADDR_STATE`
5. `VDENC_PIPE_MODE_SELECT`, `VDENC_SRC_SURFACE_STATE`, `VDENC_REF_SURFACE_STATE`, `VDENC_DS_REF_SURFACE_STATE` (4x down-scaled
   references), `VDENC_PIPE_BUF_ADDR_STATE`
6. `MFX_AVC_IMG_STATE`, `VDENC_CMD3`, `VDENC_AVC_IMG_STATE`: emitted directly, or, with BRC, placed by the HuC firmware in a
   second-level batch that this batch calls
7. `MFX_QM_STATE`, `MFX_FQM_STATE` (forward quantizer matrices), `MFX_AVC_DIRECTMODE_STATE` (B frames)
8. per slice: `MFX_AVC_REF_IDX_STATE` and `MFX_AVC_WEIGHTOFFSET_STATE` (P and B), `MFX_AVC_SLICE_STATE` and
   `VDENC_AVC_SLICE_STATE` (or the BRC second-level batch), `MFX_PAK_INSERT_OBJECT` for each header to insert (SPS, PPS, slice
   header, with the "last header" bit on the final one), `VDENC_WEIGHTSOFFSETS_STATE`, `VDENC_WALKER_STATE`
9. `VD_PIPELINE_FLUSH` (wait for MFX and VDENC done, flush both), `MI_FLUSH_DW`
10. Status: MFC_BITSTREAM_BYTECOUNT_FRAME, MFC_BITSTREAM_SE_BITCOUNT_FRAME, MFC_IMAGE_STATUS_MASK and _CTRL, MFC_QP_STATUS_COUNT,
    MFC_BITSTREAM_BYTECOUNT_SLICE, MFC_AVC_NUM_SLICES

### 8.2 HEVC encode

Per frame (`encode_hevc_vdenc_packet.cpp`):

1. `MI_FORCE_WAKEUP` (HEVC well), `VDENC_CONTROL_STATE`, `VD_CONTROL_STATE` initialization
2. `MFX_WAIT`, `HCP_PIPE_MODE_SELECT` (encode, VDENC), `MFX_WAIT`
3. VDENC picture commands as in 8.1 step 5
4. `HCP_SURFACE_STATE` (source and reconstructed), `HCP_PIPE_BUF_ADDR_STATE`, `HCP_IND_OBJ_BASE_ADDR_STATE`, `HCP_FQM_STATE`,
   `HCP_QM_STATE`
5. `VDENC_CMD1`, `HCP_PIC_STATE`, `VDENC_CMD2`: directly or in the HuC BRC second-level batch
6. `HEVC_VP9_RDOQ_STATE` (rate-distortion optimized quantization tables)
7. per slice: `HCP_REF_IDX_STATE`, `HCP_WEIGHTOFFSET_STATE`, `HCP_SLICE_STATE`, `HCP_PAK_INSERT_OBJECT` (headers),
   `VDENC_HEVC_VP9_TILE_SLICE_STATE`, `VDENC_WALKER_STATE`
8. `VD_CONTROL_STATE` memory implicit flush, `VD_PIPELINE_FLUSH`, `MI_FLUSH_DW`
9. Status: the HCP_ENC_* registers of section 1

VP9 encode uses the same HCP/VDENC structure with `HCP_VP9_PIC_STATE`, `HCP_VP9_SEGMENT_STATE` and the HCP_VP9_ENC_* registers;
AV1 encode (DG2 and later) uses `AVP_*` commands in the AV1 decode order plus `AVP_PAK_INSERT_OBJECT`, `VDENC_*` and the
AVP_ENC_* registers.

## 9. VEBOX and SFC

A VEBOX operation (de-noise, de-interlace, colour processing, and scaling through the SFC) on a VECS engine
(`vp_vebox_cmd_packet*.cpp`):

1. Prolog (as in section 2, with the VEBOX aux-table base on Meteor Lake)
2. `VEBOX_STATE`: which functions are on, and the addresses of the state blocks built in memory beforehand (DN/DI state, IECP
   state, gamut/HDR state, vertex table, capture-pipe state, LACE and 3D LUT tables); layouts in
   [XeHPG.CommandsVebox.md](XeHPG.CommandsVebox.md)
3. `VEBOX_SURFACE_STATE` twice: input (surface identification 0) and output (1)
4. if the SFC is used: `SFC_LOCK`, `SFC_STATE`, `SFC_AVS_STATE`, `SFC_AVS_LUMA_COEFF_TABLE`, `SFC_AVS_CHROMA_COEFF_TABLE`,
   `SFC_IEF_STATE`, `SFC_FRAME_START`
5. `VEB_DI_IECP`: start and end column, and the addresses and memory controls of the current and previous input, the
   spatial-temporal motion history in and out, the de-noised output, the current and previous output frames and the statistics
   output; one command processes the whole frame (or a column range when the work is split)
6. `MI_FLUSH_DW`

The VEBOX's DN/DI and IECP blocks have many parameters with no single right value; the media driver's defaults are in
`vp_vebox_cmd_packet*.cpp` and `mhw_vebox_xe_hpm_impl.h` (DG2) / `mhw_vebox_xe_lpm_plus_base_next_impl.h` (Meteor Lake). The
SFC lock and engine-reset handling are in [XeHPG.md](XeHPG.md) section 13.

## 10. Mesa's Vulkan video

Mesa's anv (`src/intel/vulkan/genX_cmd_video.c`, `genX_cmd_video_enc.c`) implements H.264, H.265, AV1 and VP9 decode and H.264
and H.265 encode with the same command order as above: `MI_FORCE_WAKEUP` with the codec's power well, `MFX_WAIT` around the
pipe-mode commands, `VD_CONTROL_STATE` and `VD_PIPELINE_FLUSH` in the same places, HuC runs for H.265 decode, GPU-side VP9
probability updates, and second-level batches for rate control in encode. It has no JPEG, MPEG-2, VP8 or VEBOX path. It applies
workaround 16021867713 (Meteor Lake media) in its pipe-mode programming; the kernel applies the clock-gating part (see
[XeHPG.Workarounds.md](XeHPG.Workarounds.md)). It is a second, independent implementation to compare against when a sequence
above does not work.
