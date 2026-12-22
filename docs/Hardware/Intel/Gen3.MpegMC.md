# Intel Gen3 MPEG-2 motion compensation (945 class)

Companion to [Gen3.md](Gen3.md). It describes the MPEG-2 motion compensation (MC) engine of the 945G/GM/GME, G33, Q33, Q35 and
Pineview graphics, which is driven through the 3D command client with the `3DMPEG` packets, and the 3D state the engine reads.
The constant values are listed in part 4 of [Gen3.Gen2Commands.md](Gen3.Gen2Commands.md).

## 1. Sources and scope

- xf86-video-intel (commit 4a64400) `xvmc/i915_structs.h` (packet and state layouts as C bit fields) and `xvmc/i915_xvmc.c` (the
  complete MC client: one-time state, per-picture state, per-macroblock commands). This client was written by Intel for these
  chips. `xvmc/intel_xvmc.c` holds the correction-data size table.
- xf86-video-intel `src/uxa/intel_hwmc.c` and `src/sna/sna_video_hwmc.c`: which chips the X server offers MC on. UXA refuses the
  915G/GM and Gen2; SNA requires the 945 class or later. Both offer MPEG-1 and MPEG-2, 4:2:0, at most 720 x 576.
- libdrm `intel/intel_decode.c`: packet lengths.

Only motion compensation (decode mode 0) has a client. The packets for slice-level decoding (`3DMPEG_SLICE`,
`3DMPEG_QM_PALETTE_LOAD`, decode mode 1 "VLD/IDCT/MC") are defined in the same header, and INSTDONE has VLD, IQ and IDCT unit bits,
but nothing drives them; see section 7.

## 2. Model

The engine reconstructs one picture (frame or field) into a planar 4:2:0 surface:

- For each macroblock it fetches prediction blocks from the past (forward) and future (backward) reference pictures through the
  texture samplers, using the motion vectors in the macroblock command, averages them for bidirectional prediction, adds the
  correction (residual) data that software has already decoded and inverse-transformed, and writes the 16 x 16 luma and 8 x 8
  chroma blocks into the destination planes.
- The per-pixel combination is done by ordinary Gen3 fragment programs that the client loads (section 4.3); the engine supplies the
  texture coordinates of the prediction blocks.
- The three planes are separate buffers: luma as the colour buffer, the two chroma planes as auxiliary colour buffers.

## 3. Surfaces and buffers

Layout used by the client (any layout the buffer packets can describe works; this one is what was tested):

| Item | Layout |
|---|---|
| Plane pitch | Luma: width rounded up to 1024 bytes. Chroma: (width / 2) rounded up to 1024 bytes |
| Surface | Y plane (height rows), then U plane (height / 2 rows), then V plane (height / 2 rows), contiguous, linear (not tiled) |
| Reference pictures | Earlier decoded surfaces of the same layout, read through map state |
| Correction data | One linear buffer of 128 pages (512 KiB). For each macroblock that has coded blocks, one 64-entry block of signed 16-bit values (128 bytes) per set bit of the coded block pattern, in pattern order; macroblocks without coded blocks contribute nothing. The client copies the blocks of the whole call into this buffer in macroblock order before it emits the commands |

The engine is told where the correction data is through a buffer info packet with buffer id 5 (section 4.2); it reads the data
sequentially as it processes macroblocks.

## 4. State

### 4.1 One-time state (sent before each picture by the client)

1. Load state immediate 1 with S3 and S6 (header length 1):
   - S3: perspective-correction disable for all eight texture coordinate sets (bit 4n for set n).
   - S6: colour buffer write enable, depth test enable bit set, source blend factor 1 and destination blend factor 1 in their
     fields ([Gen3.md](Gen3.md) section 11.5 for the field positions).
2. Load indirect (header length 6; blocks dynamic, sampler, program and constants; memory select bit set when the block
   addresses are GGTT offsets, clear for physical addresses):
   1. Dynamic block: one dword 0 (no dynamic state).
   2. Sampler block: address with Valid and Force, length 7.
   3. Program block: address with Valid and Force, length 66.
   4. Constant block: address with Valid and Force, length 5.

Contents of the blocks (each block holds ordinary state packets, header included):

| Block | Contents |
|---|---|
| Sampler | Sampler state packet (header length 6) for samplers 0 and 1: no mip filter, linear minification and magnification, 2x anisotropy limit, no shadow, clamp on all three axes, unnormalised (texel) coordinates, LOD bias 0, minimum LOD 0. Sampler 0 reads map 0, sampler 1 reads map 1 |
| Program | Four pixel shader program packets, each with the retain bit (header bit 15) set: program 0 (header length 2, 1 instruction) writes constant c0 to oC with saturate; program 1 (length 14, 5 instructions) declares t0 and t1 (XY) and sampler 0 (2D), samples sampler 0 at t0 into r0 and moves r0 to oC; program 2 (length 14) is the same with t2, t3, sampler 1 and t2; program 3 (length 29, 10 instructions) declares t0 to t3 and samplers 0 and 1, samples sampler 0 at t0 into r0 and sampler 1 at t2 into r1, adds r1 to r0, and multiplies r0 by c0 into oC with saturate |
| Constants | Pixel shader constants packet (header length 4) loading c0 = (0.5, 0.5, 0.5, 0.5) |

By their contents, program 0 produces the constant 0.5 (mid-grey, the prediction of an intra block), program 1 a forward
prediction, program 2 a backward prediction and program 3 the average of both; the client does not say which macroblock type
uses which program. Forward predictions use texture coordinates t0 (and t1 for the
second field vector), backward predictions t2 (and t3). How the engine selects among the four retained programs for each
macroblock is not described in the sources beyond this order (section 7).

The "retain" bit (bit 15 of the map state and pixel shader program headers, from `i915_structs.h`) marks a packet whose contents
the engine keeps for the MC macroblock commands; the client sets it on every map state and program packet it sends for MC.

### 4.2 Per-picture state

Static block (17 dwords, length 16), all buffer packets with buffer info headers of length 1:

| Packet | Fields |
|---|---|
| Buffer info, Y | Buffer id 3 (colour back), aux id 0, linear, X walk, pitch in dwords = luma pitch / 4, address of the Y plane |
| Buffer info, U | Buffer id 4 (auxiliary colour), aux id 0, linear, pitch = chroma pitch / 4, address of the U plane |
| Buffer info, V | Buffer id 4, aux id 1, linear, pitch = chroma pitch / 4, address of the V plane |
| Destination buffer variables (0x85, length 0) | Horizontal and vertical bias 8 (0.5), colour format 8-bit. Frame picture: vertical line stride bits 0. Top field: bit 1 set. Bottom field: bits 1 and 0 set |
| MPEG destination buffer variables (0x87, length 1) | Section 5.1 |
| Buffer info, correction data | Buffer id 5, linear, pitch 0, address of the correction data buffer |

Map block (24 dwords, length 23): three map state packets (header length 6, retain bit set), each loading maps 0 and 1 (map mask
0x3), for Y, then U, then V:

| Map | Contents |
|---|---|
| 0 (forward) | The past reference picture's plane: MS2 address, vertical line stride bits 0; MS3 format class 1 (8-bit), texel format 0 (I8), linear, X walk, width - 1 and height - 1 (half width and height for chroma); MS4 pitch in dwords - 1, depth 0, maximum LOD 0, no cube faces |
| 1 (backward) | The same for the future reference picture. For a P picture the client points both maps at the past picture; for an I picture at the destination itself |

Then a load indirect with static and map blocks (header length 3, Valid and Force on both).

### 4.3 Sequence for one call (one picture, or part of one)

1. Copy the correction blocks of all macroblocks of the call into the correction buffer (section 3).
2. Emit the one-time state (section 4.1).
3. Fill the static and map blocks (section 4.2) and emit their load indirect.
4. `3DMPEG_SET_ORIGIN` with the position of the first macroblock of the call.
5. For each macroblock, in order: `3DMPEG_MACROBLOCK_IPICTURE` for an intra macroblock, else `3DMPEG_MACROBLOCK` with one or two
   motion vector pairs (section 5.3).
6. Flush the batch.

Rules from the client:

- A macroblock position beyond the picture (x greater than width / 16, or y greater than height / 16) can lock up the engine; the
  client resets such coordinates to 0.
- A non-intra macroblock without the "pattern" flag must have coded block pattern 0.
- When the coded block pattern is 0, set the DCT type to frame.
- The correction data of one call must fit the 512 KiB buffer.

## 5. Packets

All 3DMPEG packets are 3D client packets (bits 31:29 = 3) with a 10-bit opcode in bits 28:19: opcode = sub-opcode + (0x1e << 5),
which is 3D opcode 0x1e in bits 28:24 and the sub-opcode in bits 23:19. Header length fields are in bits 18:0 (bits 3:0 for the
quantiser matrix load).

| Packet | Sub-opcode | Header | Dwords | Used by the client |
|---|---|---|---|---|
| 3DMPEG_MACROBLOCK_IPICTURE | 0x01 | 0x7e080000 | 1 | yes |
| 3DMPEG_SET_ORIGIN | 0x10 | 0x7e800000 | 2 (length 0) | yes |
| 3DMPEG_MACROBLOCK | 0x11 | 0x7e880000 + length | 2 + vector dwords (length 2 or 4; the header defines a 5-vector form too) | yes |
| 3DMPEG_SLICE | 0x12 | 0x7e900000 + length | 3 | no |
| 3DMPEG_QM_PALETTE_LOAD | 0x13 | 0x7e980000 + length | 17 | no |

The 3D-state packet for the MPEG variables is `3DSTATE_DEST_BUFFER_VARIABLES_MPEG`, 0x7d870001 (3 dwords).

### 5.1 MPEG destination buffer variables (0x1d, sub-opcode 0x87)

| Dword | Bits | Field |
|---|---|---|
| 1 | 31:30 | Decode mode: 0 = motion compensation only, 1 = VLD, IDCT and MC |
| 1 | 29 | Rounding control (0 for MPEG-1 and MPEG-2) |
| 1 | 28 | Bidirectional average control (0 for MPEG-1, MPEG-2 and MPEG-4) |
| 1 | 23:16 | Abort on error (the client writes 1) |
| 1 | 15 | Intra 8-bit: 0 = correction data is 16-bit signed |
| 1 | 13 | Mismatch control |
| 1 | 12 | Top field first. The client intends: frame pictures 1; first field of a top-field picture 1, second 0; first field of a bottom-field picture 0, second 1. Its test, however, takes the frame-picture branch for any picture structure with a field bit set, so in practice it always writes 1 (`xvmc/i915_xvmc.c`, `i915_mc_static_indirect_state_set`); what the engine does with 0 is unobserved |
| 1 | 11:10 | Horizontal subsample factor: 0 = 1:1, 1 = 2:1, 2 = 4:1 (the client writes 0) |
| 1 | 9:8 | Vertical subsample factor: 0 = 1:1, 1 = 2:1 (the client writes 0) |
| 1 | 6:0 | Picture width in macroblocks |
| 2 | 31:16 | f_code fields, 4 bits each: f_code[1][1] in 31:28, f_code[1][0] in 27:24, f_code[0][1] in 23:20, f_code[0][0] in 19:16 |
| 2 | 15 | Intra VLC format |
| 2 | 14:13 | Intra DC precision |
| 2 | 10 | Frame-predicted frame DCT |
| 2 | 9 | Concealment motion vectors |
| 2 | 8 | Quantiser scale type |
| 2 | 5 | Scan order (alternate scan) |
| 2 | 2:1 | Picture coding type: 1 = I, 2 = P, 3 = B |

In MC mode the client fills only the dword 1 fields above and the picture coding type; the dword 2 bitstream fields serve the VLD
mode.

### 5.2 SET_ORIGIN and MACROBLOCK_IPICTURE

SET_ORIGIN dword 1: bits 14:8 horizontal position and bits 6:0 vertical position, in macroblocks.

MACROBLOCK_IPICTURE: a single dword; bit 5 = DCT type field (1) or frame (0). The prediction is program 0's constant, plus the
correction blocks.

### 5.3 MACROBLOCK

| Dword | Bits | Field |
|---|---|---|
| 1 | 30:24 | Skipped macroblocks (the client writes 0) |
| 1 | 21:16 | Coded block pattern, one bit per 8 x 8 block, as the XvMC interface passes it (the MPEG-2 order: bit 5 the first luma block down to bit 0 the Cr block) |
| 1 | 15:12 | Motion vertical field select bits |
| 1 | 9:8 | Motion type (the MPEG-2 frame_motion_type or field_motion_type code) |
| 1 | 5 | DCT type: 1 = field |
| 1 | 3 | H.263 four-vector mode (0 for MPEG-2) |
| 1 | 2 | Backward prediction |
| 1 | 1 | Forward prediction |
| 1 | 0 | Intra (0 in this packet) |
| 2.. | 31:16, 15:0 | One motion vector per dword: vertical component in bits 31:16, horizontal in bits 15:0, both signed 16-bit, in the half-sample units of the bitstream |

Header length 2 (two vector dwords: forward vector, backward vector) for:

- frame pictures with frame prediction,
- field pictures with field prediction or dual prime.

Header length 4 (four vector dwords: first forward, first backward, second forward, second backward) for:

- frame pictures with field prediction or dual prime: the client halves the vertical components (arithmetic shift right by one),
  because the vectors address fields of the frame,
- field pictures with 16 x 8 prediction.

### 5.4 SLICE and QM_PALETTE_LOAD (not used by any client)

SLICE: dword 1 bits 30:24 horizontal position, 22:16 vertical position, 14:8 macroblock count, 2:0 bit offset of the first
macroblock; dword 2 bits 28:24 quantiser scale code, 16:0 slice data length minus 1. QM_PALETTE_LOAD carries 16 dwords of
quantiser matrix.

## 6. Correction data size

Bytes of correction data per macroblock = 128 x (number of set bits in the 6-bit coded block pattern). The client takes it from a
64-entry table indexed by the pattern (`intel_xvmc.c`), whose entries are exactly that product.

## 7. Open gaps

No public source answers these. Motion compensation works without them when the client sequence of section 4.3 is followed; they
matter only for slice-level decoding and for the fields the client leaves at fixed values.

- The engine's handling of top-field-first = 0 (the client always sends 1, section 5.1).
- How the engine steps from one macroblock to the next after SET_ORIGIN (raster order with wrap at the picture width of the MPEG
  variables is implied by the client, which sends one SET_ORIGIN per call, but no source states it), and what "skipped
  macroblocks" does.
- How the engine chooses among the four retained programs, and what the retain bit means for other packets.
- Slice-level decoding (decode mode 1, SLICE, QM_PALETTE_LOAD, the bitstream fields of the MPEG variables): defined in the header,
  never used by any client; the input format of the slice data is not described.
- The meaning of the abort-on-error field values, the mismatch-control bit and the subsample factors other than 1:1.
- The 5-vector macroblock form (H.263 four-vector mode).
- Searched: xf86-video-intel (uxa, sna, xvmc), Mesa, mesa-amber, libdrm, igt-gpu-tools, intel-vaapi-driver (no Gen3 decoder),
  Linux. Hardware experiment: on a 945GM, decode a known MPEG-2 stream with the client sequence above, then vary one field at a
  time (skipped macroblocks, retain bits, decode mode) and compare the output planes with a software decoder.
