# NVE0 Kepler: video decode (VP5) and encode engines

Companion of [NVE0Kepler.md](NVE0Kepler.md), section 13.2. It describes the Kepler video decoder ("VP5": MSVLD, MSPDEC and
MSPPP) as the open drivers program it, and what is known about the MSENC encoder.

Sources:

- Mesa `src/gallium/drivers/nouveau/nvc0/nvc0_video.c`, `nvc0_video_bsp.c`, `nvc0_video_vp.c`, `nvc0_video_ppp.c`,
  `nouveau_vp3_video.c`, `nouveau_vp3_video.h`, `nouveau_vp3_video_bsp.c`, `nouveau_vp3_video_vp.c` (the VP3/VP4/VP5 decoder
  shared by the nv50 and nvc0 drivers; Kepler takes the `chipset >= 0xe0` paths), `include/drm-uapi/nouveau_drm.h`.
- Linux `nvkm/engine/msvld/gk104.c`, `nvkm/engine/mspdec/gk104.c`, `nvkm/engine/msppp/gf100.c`, `nvkm/engine/falcon.c` (loader,
  section 8.4 of the main document).
- envytools (not mainline; facts from it are marked "envytools"): `docs/hw/vdec/vp3/pvld.rst`, `ppdec.rst`, `pppp.rst`,
  `docs/hw/vdec/pvenc.rst`, `docs/hw/fifo/intro.rst` (engine IDs), `docs/nvrm/rnndb/nvrm_object.xml` (class numbers),
  `rnndb/vdec/pvenc.xml`.

The decode protocol below is the one NVIDIA's video firmware implements. It was reverse-engineered by the Mesa developers; field
names in quotes are Mesa's names, and fields Mesa itself does not understand are listed as such. Nothing here was checked against
NVIDIA documentation, which does not exist for this generation.

## 1. Engines

| Engine | Base | Class | PTOP type | Role | Falcon (envytools) | PMC intr / enable bit (envytools) | MMU fault engine / hub client (envytools) |
|---|---|---|---|---|---|---|---|
| MSVLD ("BSP", PVLD) | 0x084000 | 0x95b1 GK104_MSVLD | 0x0a | bitstream parsing (entropy decode) | version 4, code 0x2000 bytes, data 0x1000 bytes, secret-capable | 15 / 15 | 0x10 / 0x0d |
| MSPDEC ("VP", PPDEC) | 0x085000 | 0x95b2 GK104_MSPDEC | 0x08 | picture decode: inverse transform, motion compensation, deblocking (vµc microcode) | version 4, code 0x1400, data 0x1000 | 17 / 17 | 0x14 / 0x0b |
| MSPPP ("PPP", PPPP) | 0x086000 | 0x90b3 GF100_MSPPP | 0x09 | post-processing: copies the decoded picture into the output surfaces | version 4, code 0xa00, data 0x800 | 0 / 1 | 0x11 / 0x0c |
| MSENC (PVENC) | 0x1c2000 (envytools) | 0x90b7 (envytools, "VENC_GK104") | 0x0b | H.264 encode | version 4, code 0x4000, data 0x1800, not secret-capable | 16 / 18 | 0x19 / 0x1b |

The PMC bits are envytools' numbers; a driver should take the interrupt and reset bits from PTOP (main document, section 5.3)
instead. The MMU fault engine IDs agree with the gk104 table in the main document (section 14.3). FIFO engine IDs (envytools
`fifo/intro.rst`): MSPDEC 1, MSPPP 2, MSVLD 3 on GK104 and GK208; MSENC 6 on GK104, 5 on GK208.

Each engine has its own runlist and its own channels: on Kepler a channel feeds exactly one engine. Mesa opens three channels for
one decoder, created with the Linux engine selector NOUVEAU_FIFO_ENGINE_BSP (0x08), _VP (0x02) and _PPP (0x04), and binds the
engine object on subchannel 2 of each channel (method 0x0000 = object handle). On Fermi all three objects share one channel on
subchannels 5, 6 and 7.

## 2. Firmware

- The three decode falcons run NVIDIA's firmware, extracted from the proprietary driver (`nouveau/nvXX_fuc084`, `_fuc085`,
  `_fuc086`, or the separate `...c`/`...d` code and data files), loaded by the kernel as in section 8.4 of the main document.
- On VP5 (chipset 0xd0 and later, which includes all of Kepler) the vµc microcode that MSPDEC runs comes with the falcon firmware.
  The user-space driver does not upload a separate microcode buffer (method 0x70c is 0 and 0x728 is 0 below). VP3 and VP4 chips
  need a per-codec vµc image (`vuc-*` files) in a 16 KiB buffer instead.
- Mesa decides whether decode is available by creating an MSVLD channel and a GK104_MSVLD object on it: if that succeeds it takes
  the firmware as present, and it assumes MSPDEC and MSPPP firmware are present when MSVLD's is.

## 3. Methods common to the three decode classes

| Method | Name (Mesa use) | Data |
|---|---|---|
| 0x0000 | object | engine object handle (bound once per channel) |
| 0x0200 | codec select | BSP and VP: 1 = MPEG-1/2, 2 = VC-1, 3 = H.264. PPP: 3 = MPEG-1/2 and H.264, 2 = VC-1 |
| 0x0204 | watchdog timeout | written with 0 together with 0x0200 (two-word burst) |
| 0x0240 | semaphore address high | bits 39:32 of the GPU address |
| 0x0244 | semaphore address low | bits 31:0 |
| 0x0248 | semaphore payload | 32-bit value written when the semaphore is released |
| 0x0300 | execute | starts the command set up by the 0x0400-0x07ff methods. Bit 0 = 1: release the semaphore (write the payload to the 0x0240 address) when the work is complete; 0: no release |
| 0x0304 | semaphore release only | data 0. Mesa's debug path uses it after 0x0240-0x0248 to check that the fence mechanism works, without starting any work |

Every address given to the methods in sections 4 to 6 is a GPU virtual address shifted right by 8 (256-byte units, 32 bits wide,
so the 40-bit address space is covered). All buffers below are allocated in VRAM with PTE kind 0xfe (generic 16Bx2 block linear)
and tile mode 0x10 (block height 2 GOBs), the layout the engines expect.

## 4. Buffers of one decoder

| Buffer | Size | Users | Content |
|---|---|---|---|
| Bitstream buffer ("bsp_bo"), 2 in rotation | 1 MiB initially; grown in 1 MiB steps when a frame's bitstream plus 256 bytes does not fit | BSP reads, VP reads parameters | layout below |
| Intermediate buffer ("inter_bo"), 2 in rotation (frame sequence number & 1) | align(width * height * 2, 4 MiB) initially, and at least 4 x the bitstream buffer | BSP writes, VP reads | slice parameters, then the "bucket", then the macroblock ring |
| Reference buffer ("ref_bo") | ref_stride * (max_references + 2) + tmp_size | VP writes and reads, PPP reads | decoded pictures in the decoder's own layout, one slot per reference plus the target, plus a temporary area |
| Bit-plane buffer ("bitplane_bo") | 0x400 bytes | BSP | VC-1 bit planes (MPEG-1/2 and VC-1 only; not allocated for H.264) |

Bitstream buffer layout (offsets in bytes):

| Offset | Content |
|---|---|
| 0x000-0x0ff | BSP picture parameters (section 5.2) |
| 0x100-0x1ff | stream parameters ("strparm", section 5.1) |
| 0x200-0x4ff | VP picture parameters (section 6.2) |
| 0x500-0x6ff | status area ("comm", section 7), written by the firmware |
| 0x700- | raw bitstream: the slices of one frame back to back (with their start codes), then the end sequence |

Sizes in 256-byte units used by both BSP and VP (w = width, h = height in pixels; mb(x) = (x + 15) >> 4, mb_half(x) =
(x + 31) >> 5, align64(x) = (x + 63) & ~63):

- slice_size = (0x200 * slice_count) >> 8 (one 512-byte record per slice; slice_count = 1 for MPEG-1/2 and VC-1);
- bucket_size = 0 for MPEG-1/2, mb(w) * 3 otherwise;
- ring_size = (intermediate buffer size >> 8) - bucket_size - slice_size.

The intermediate buffer holds the slice records at offset 0, the bucket at slice_size, and the macroblock ring at
slice_size + bucket_size.

Reference picture layout. Every slot is ref_stride = mb(w) * 16 * (mb_half(h) * 32 + align64(h) / 2) bytes and holds a picture
split into fields, with these offsets in 256-byte units from the slot start:

| Plane | Offset |
|---|---|
| luma, first field | 0 |
| luma, second field | y2 = mb_half(h) * mb(w) |
| chroma (interleaved CbCr), first field | cbcr = 2 * y2 |
| chroma, second field | cbcr2 = cbcr + mb(w) * (align64(h) >> 6) |

Slots 0..max_references hold pictures (a picture keeps its slot while it is a reference); slot max_references + 1 is a
"null" picture used for missing references. After the slots comes the temporary area: for H.264, tmp_stride * (max_references
+ 1) bytes with tmp_stride = 16 * mb_half(w) * align64(h) * 3 / 2 (one area per picture, the co-located motion data needed by
direct prediction); for VC-1, mb(h) * 16 * mb(w) * 16 bytes; nothing for MPEG-1/2.

## 5. MSVLD (bitstream decoder)

### 5.1 Stream parameters (bitstream buffer + 0x100)

| Offset | Content |
|---|---|
| 0x100 | bits 23:0 total length in bytes of the bitstream at +0x700, including the 16-byte end sequence; bits 31:24 address high bits (0 in Mesa) |
| 0x104-0x10c | further length words (Mesa leaves them 0: one contiguous stream) |
| 0x110 | Mesa writes 1 (described in the Mesa source as the low address bits 24:8 of the stream; with the value 1 the stream starts at the 0x700 address given in method 0x708) |
| 0x114-0x11c | 0 |
| 0x120 | bitstream offset of the chunk (Mesa: 0) |
| 0x124 | content protection: 0 = clear stream |

The remaining bytes up to 0x1ff are cleared to 0 before each frame. End sequence appended after the last slice: four words
(marker, 0, marker, 0), with marker 0xb7010000 for MPEG-1/2 (the MPEG sequence end code), 0x0a010000 for VC-1 and 0x0b010000
for H.264 (end-of-stream NAL).

### 5.2 BSP picture parameters (bitstream buffer + 0x000)

MPEG-1/2:

| Offset | Size | Field |
|---|---|---|
| 0x00 | 16 | width in pixels |
| 0x02 | 16 | height in pixels |
| 0x04 | 8 | picture_structure |
| 0x05 | 8 | picture_coding_type |
| 0x06 | 8 | intra_dc_precision |
| 0x07 | 8 | frame_pred_frame_dct |
| 0x08 | 8 | concealment_motion_vectors |
| 0x09 | 8 | intra_vlc_format |
| 0x0a | 16 | 0 |
| 0x0c-0x0f | 4 x 8 | f_code[0][0], [0][1], [1][0], [1][1], each stored as the bitstream value + 1 |

VC-1 (bytes unless stated):

| Offset | Field | Offset | Field |
|---|---|---|---|
| 0x00 (16 bits) | width | 0x0f | maxbframes |
| 0x02 (16 bits) | height | 0x10 | dquant |
| 0x04 | profile: 0 simple, 1 main, 2 advanced | 0x11 | panscan_flag |
| 0x05 | postprocflag | 0x12 | refdist_flag |
| 0x06 | pulldown | 0x13 | quantizer |
| 0x07 | interlace | 0x14 | extended_mv |
| 0x08 | tfcntrflag | 0x15 | extended_dmv |
| 0x09 | finterpflag | 0x16 | overlap |
| 0x0a | psf | 0x17 | vstransform |
| 0x0b | 0 | | |
| 0x0c | multires | | |
| 0x0d | syncmarker | | |
| 0x0e | rangered | | |

H.264 (32-bit words unless stated):

| Offset | Field | Offset | Field |
|---|---|---|---|
| 0x00 | chroma_format_idc | 0x38 | num_ref_idx_l0_active_minus1 |
| 0x04 | log2_max_frame_num_minus4 | 0x3c | num_ref_idx_l1_active_minus1 |
| 0x08 | pic_order_cnt_type | 0x40 | weighted_pred_flag |
| 0x0c | log2_max_pic_order_cnt_lsb_minus4 | 0x44 | weighted_bipred_idc |
| 0x10 | delta_pic_order_always_zero_flag | 0x48 | pic_init_qp_minus26 |
| 0x14 | frame_mbs_only_flag | 0x4c | deblocking_filter_control_present_flag |
| 0x18 | direct_8x8_inference_flag | 0x50 | redundant_pic_cnt_present_flag |
| 0x1c | width in macroblocks | 0x54 | transform_8x8_mode_flag |
| 0x20 | height in macroblocks | 0x58 | mb_adaptive_frame_field_flag, forced to 0 for a field picture |
| 0x24 | entropy_coding_mode_flag | 0x5c (8 bits) | field_pic_flag |
| 0x28 | bottom_field_pic_order_in_frame_present_flag | 0x5d (8 bits) | bottom_field_flag |
| 0x2c, 0x30, 0x34 | 0 (meaning unknown to Mesa) | 0x5e-0x78 | 0 |

### 5.3 Command word (method 0x0700)

| Bits | Meaning |
|---|---|
| 3:0 | stream type: 0 MPEG-1, 1 MPEG-2, 2 VC-1, 3 H.264 |
| 15:4 | number of slices in the frame (bits 11:0 of the count) |
| 16 | reset the status area before decoding (Mesa: 0) |
| 17 | enable the watchdog (Mesa: 1) |
| 18 | report bitstream errors to VP (Mesa: 0, so VP decodes whatever was parsed) |
| 19 | content protection (Mesa: 0) |
| 20 | H.264: bit 12 of the slice count |

### 5.4 Submission

1. Write the picture parameters, the stream parameters and the bitstream into the bitstream buffer (CPU mapping). Clear the status
   area (0x500-0x6ff).
2. Methods 0x0700-0x0710 (one burst): command word; bitstream buffer address + 1 (stream parameters); bitstream buffer address
   + 7 (raw stream); bitstream buffer address + 5 (status area); frame sequence number.
3. MPEG-1/2 and VC-1, methods 0x0400-0x0414: picture parameter address (bitstream buffer + 0); intermediate buffer address;
   intermediate buffer address + slice_size + bucket_size (ring); ring_size << 8 (bytes); bit-plane buffer address; 0x400 (bit-plane
   buffer size).
4. H.264, methods 0x0400-0x041c: picture parameter address; intermediate buffer address; slice_size << 8; ring address; ring size
   in bytes; bucket address (intermediate + slice_size); bucket_size << 8; 0.
5. Method 0x0300 = 0 (or 1 with a semaphore set up in 0x0240-0x0248).

## 6. MSPDEC (picture decoder)

### 6.1 Command word (method 0x0700)

Mesa uses fixed values; its annotation of the bits is: bit 0 and up codec, bit 4 "record interrupts", bit 12 watchdog, bit 16
"no asynchronous shutdown".

| Stream | Value |
|---|---|
| MPEG-1 | 0x00001010 |
| MPEG-2 | 0x00001011 (0x00001111 for a frame given as picture_structure 4, which Mesa never produces) |
| VC-1 (main and advanced profile only; simple profile is refused by Mesa) | 0x00000012 |
| H.264 | 0x00001113 |

### 6.2 VP picture parameters (bitstream buffer + 0x200)

MPEG-1/2:

| Offset | Size | Field |
|---|---|---|
| 0x00 | 16 | width in macroblocks |
| 0x02 | 16 | height in macroblocks |
| 0x04 | 32 | luma stride in bytes (width rounded up to 16) |
| 0x08 | 32 | chroma stride (same value) |
| 0x0c-0x20 | 6 x 32 | plane offsets in 256-byte units: 0, y2, 0, cbcr, cbcr2, cbcr (section 4) |
| 0x24 | 32 | bucket_size (0) |
| 0x28 | 32 | ring_size |
| 0x2c | 16 | 0 (unknown) |
| 0x2e | 16 | alternate_scan |
| 0x30 | 16 | 1 when a field picture is the second field in display order (picture_structure < 3 and picture_structure == 2 - top_field_first) |
| 0x32 | 16 | picture_structure (3 for MPEG-1) |
| 0x34-0x39 | 3 x 16 | 0 |
| 0x3a | 16 | 1 for an I picture |
| 0x3c-0x48 | 4 x 32 | f_code values + 1 |
| 0x4c | 32 | picture_coding_type |
| 0x50 | 32 | intra_dc_precision |
| 0x54 | 32 | q_scale_type |
| 0x58 | 32 | top_field_first |
| 0x5c | 32 | full_pel_forward_vector |
| 0x60 | 32 | full_pel_backward_vector |
| 0x64 | 64 bytes | intra quantiser matrix |
| 0xa4 | 64 bytes | non-intra quantiser matrix |

VC-1:

| Offset | Size | Field |
|---|---|---|
| 0x00 | 32 | bucket_size |
| 0x04 | 32 | 0 |
| 0x08 | 32 | ring_size |
| 0x0c, 0x10 | 32 each | luma and chroma stride: mb(w) * 16 |
| 0x14-0x28 | 6 x 32 | plane offsets as for MPEG |
| 0x2c | 16 | width in pixels |
| 0x2e | 16 | height rounded up to 16 |
| 0x30 | 8 | profile (0 simple, 1 main, 2 advanced) |
| 0x31 | 8 | loopfilter |
| 0x32 | 8 | fastuvmc |
| 0x33 | 8 | dquant |
| 0x34 | 8 | overlap |
| 0x35 | 8 | quantizer |
| 0x36 | 8 | 0 (unknown) |
| 0x37 | 8 | 0 |

H.264 (bit fields are numbered from bit 0 of the little-endian 32-bit word):

| Offset | Field |
|---|---|
| 0x00, 0x02 (16 bits each) | width, height in macroblocks |
| 0x04, 0x08 | luma and chroma stride: mb(w) * 16 |
| 0x0c-0x20 | 6 plane offsets as for MPEG |
| 0x24 | tmp_stride >> 8 |
| 0x28 | bucket_size |
| 0x2c | ring_size |
| 0x30 | bit 0 mb_adaptive_frame_field_flag (0 for field pictures); 1 direct_8x8_inference_flag; 2 weighted_pred_flag; 3 constrained_intra_pred_flag; 4 is_reference; 5 field_pic_flag; 6 bottom_field_flag; 7 second field of a frame; 11:8 log2_max_frame_num_minus4; 13:12 chroma_format_idc; 15:14 pic_order_cnt_type; 21:16 pic_init_qp_minus26 (signed); 26:22 chroma_qp_index_offset (signed); 31:27 second_chroma_qp_index_offset (signed) |
| 0x34 | bits 1:0 weighted_bipred_idc; 8:2 index of the current picture in the decoder's queue (Mesa: 0); 13:9 reference slot of the target picture; 29:14 frame_num; 31:30 0 |
| 0x38, 0x3c | TopFieldOrderCnt, BottomFieldOrderCnt of the current picture |
| 0x40 + r*16, r = 0..15 | reference r, word 0: bits 6:0 queue index (r + 1); 11:7 reference slot; 12 top field is a reference; 13 bottom field is a reference; 14 long-term; 15 0; 16 the reference was coded as fields; 20:17 top field marking (0 unused, 1 short-term, 2 long-term; only when that field has been decoded); 24:21 bottom field marking (same); 31:25 0 |
| 0x44 + r*16, 0x48 + r*16 | reference r field order counts (top, bottom) |
| 0x4c + r*16 | reference r FrameNum (or LongTermFrameIdx) |
| 0x140 | 4x4 scaling lists, 6 x 16 bytes |
| 0x1a0 | 8x8 scaling lists, 2 x 64 bytes |
| 0x220 | 0 (Mesa: count of extra reorder entries, unused) |
| 0x224-0x2f3 | 0 |

The "second field" bit is set when the target slot already holds the opposite field of the same frame. The 0x30 bits for a
reference's top/bottom "is reference" are only filled for references that were decoded as frames.

### 6.3 Submission

1. Methods 0x0700-0x0718: command word; frame sequence number; 0; 0 (microcode sizes, VP3/VP4 only); bitstream buffer address + 2
   (VP picture parameters); intermediate buffer address; intermediate buffer address + slice_size + bucket_size (ring).
2. When bucket_size is not 0 (VC-1 and H.264), methods 0x071c-0x0720: temporary area address (reference buffer + ref_stride *
   (max_references + 2)); bucket address (intermediate buffer + slice_size).
3. Methods 0x0724-0x0734: status area address (bitstream buffer + 5); 0 (microcode address, VP3/VP4 only); target picture slot
   address; reference 0 slot address; reference 1 slot address. (Mesa's source comments label these differently, but the burst
   writes the words in this method order.)
4. More than two references: methods 0x0400 + (r - 2) * 4 for r = 2 .. max_references - 1 (up to 0x0434), the slot address of
   reference r. An unused reference gets the address of the last valid reference before it, or the null slot.
5. H.264: method 0x0438 = slice count.
6. Method 0x0300 = 0 (or 1 with a semaphore).

Reference slots are managed by the driver: a picture keeps its slot while the stream uses it as a reference; a slot is freed when
a non-reference picture has been fully decoded (both fields); a new target takes a free slot, else the first slot
that the current frame does not reference.

## 7. Status area (bitstream buffer + 0x500)

Written by the firmware; Mesa reads it only in its debug build.

| Offset | Content |
|---|---|
| 0x000 | BSP: sequence number of the last frame processed |
| 0x004 | BSP: byte offset reached in the stream |
| 0x008 + i*4, i = 0..15 | BSP status of frame (sequence & 15); Mesa treats 2 as a successful parse |
| 0x048 + i*4 | BSP stream position per frame |
| 0x100 | VP: sequence number of the last frame processed |
| 0x104 | VP: bitstream byte offset acknowledged |
| 0x108 + i*4 | VP status per frame (sequence & 15); 0 and 1 mean no error, larger values an error |
| 0x148 + i*2 | VP: macroblock row reached per frame |
| 0x168 | VP stage; low byte 0xff when the frame has finished |
| 0x16c (16 bits), 0x16e (16 bits) | parse end-position count, interrupt record count |
| 0x170 (16 bytes), 0x180 (16 words) | interrupt records: code byte and position |
| 0x1c0 (16 words) | parse end positions |

## 8. MSPPP (post-processing)

The decoder writes pictures in its own field-split layout; MSPPP converts the target into the output surfaces. Mesa's output
is NV12 only, as two interlaced surfaces: luma (R8, a 2-layer array of width x (height + 1) / 2, one layer per field) and chroma
(R8G8, same with half width and height). Progressive output is not offered.

1. Methods 0x0700-0x0724 (one burst):
   - 0x700: (out_stride << 24) | (out_stride << 16) | mode, where out_stride = mb(output surface width) and mode = 0x1410 MPEG-1,
     0x1411 MPEG-2, 0x1412 VC-1, 0x1413 H.264;
   - 0x704: (in_stride << 24) | (in_stride << 16) | (mb(h) << 8) | mb(w), in_stride = mb(w) (the decoder's width);
   - 0x708, 0x70c, 0x710, 0x714: input slot address, + y2, + cbcr, + cbcr2 (section 4);
   - 0x718, 0x71c: luma surface layer 0 and layer 1 addresses (layer 1 = surface start + half its size);
   - 0x720, 0x724: chroma surface layer 0 and layer 1 addresses.
2. VC-1 only: method 0x0400 = PQUANT << 11. Mesa does not support the VC-1 post-processing deblock (it refuses streams that ask for
   it).
3. Methods 0x0734, 0x0738: frame sequence number; 0x10.
4. Method 0x0300 = 0 (or 1 with a semaphore).

## 9. Order and limits

For each frame: BSP (section 5) on the MSVLD channel, then VP (section 6) on the MSPDEC channel, then PPP (section 8) on the
MSPPP channel. The three channels run independently; Mesa relies on the two-deep rotation of the bitstream and intermediate
buffers, and the kernel's per-submission fences, to keep a stage from overwriting data the next stage has not consumed. A driver
that needs strict ordering uses the 0x0240-0x0248 semaphores with host semaphore acquires on the next channel (main document,
section 10.8).

Limits Mesa reports for VP5 (all Kepler parts):

| Codec | Max width | Max height | Max macroblocks |
|---|---|---|---|
| MPEG-1, MPEG-2 | 4032 | 4048 | 65536 |
| VC-1 (main, advanced) | 2048 | 2048 | 8190 |
| H.264 (up to 16 references) | 4032 | 4080 | 65536 |

Widths must be multiples of 16 for MPEG-1/2. MPEG-4 part 2, HEVC and any 4:2:2 or 4:4:4 or high bit depth format are not
supported by this protocol in Mesa.

## 10. MSENC

The encoder falcon exists on all Kepler chips that list PTOP type 0x0b (envytools gives it a FIFO engine ID on GK104 and GK208).
Its class is 0x90b7 (envytools' NVIDIA RM object list). No open driver loads firmware into it or drives it, and no source
describes its method interface or firmware protocol. Its instance-block context pointer is 0x290 (main document, section 10.3).
See the main document, section 19.
