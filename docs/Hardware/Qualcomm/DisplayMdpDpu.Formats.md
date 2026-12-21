# Qualcomm display: scan-out and writeback pixel formats

Companion of [DisplayMdpDpu.md](DisplayMdpDpu.md). Generated from the MDP format tables of the Linux msm driver.
Each row gives the values that go into the SSPP `SRC_FORMAT` / `SRC_UNPACK_PATTERN` (and WB `DST_FORMAT` /
`DST_PACK_PATTERN`) registers; see section 5 of the main document for the bit positions.

- Element codes: G/Y = 0, B/Cb = 1, R/Cr = 2, A = 3. The unpack pattern register holds e3<<24 | e2<<16 | e1<<8 | e0.
- BPC codes for colour components: 0 = 4 bits, 1 = 5 bits, 2 = 6 bits, 3 = 8 bits; for alpha: 0 = 1 bit, 1 = 4 bits,
  2 = 6 bits, 3 = 8 bits. 10-bit formats are marked by the DX flag and keep the 8-bit codes.
- Chroma: CHROMA_FULL 0, CHROMA_H2V1 1, CHROMA_H1V2 2, CHROMA_420 3. Fetch type: INTERLEAVED 0, PLANAR 1,
  PSEUDO_PLANAR 2. Fetch mode: LINEAR 0, TILE 1, UBWC 2.
- Flags: UNPACK_TIGHT (SRC_FORMAT bit 17), UNPACK_ALIGN_MSB (bit 18), DX (bit 14), YUV (bit 15),
  COMPRESSED (UBWC, fetch mode 2).

## Linear formats

| Fourcc | Fetch type | Planes | Bytes/px (plane 0) | Alpha | Elements e0..e3 | BPC G/Y | BPC B/Cb | BPC R/Cr | BPC A | Chroma | Unpack count | Fetch mode | Flags | Tile height |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| ARGB8888 | INTERLEAVED | 1 | 4 | yes | B/Cb G/Y R/Cr A | BPC8 (3) | BPC8 (3) | BPC8 (3) | BPC8A (3) | CHROMA_FULL | 4 | LINEAR | UNPACK_TIGHT | DEFAULT |
| ABGR8888 | INTERLEAVED | 1 | 4 | yes | R/Cr G/Y B/Cb A | BPC8 (3) | BPC8 (3) | BPC8 (3) | BPC8A (3) | CHROMA_FULL | 4 | LINEAR | UNPACK_TIGHT | DEFAULT |
| XBGR8888 | INTERLEAVED | 1 | 4 | no | R/Cr G/Y B/Cb A | BPC8 (3) | BPC8 (3) | BPC8 (3) | BPC8A (3) | CHROMA_FULL | 4 | LINEAR | UNPACK_TIGHT | DEFAULT |
| RGBA8888 | INTERLEAVED | 1 | 4 | yes | A B/Cb G/Y R/Cr | BPC8 (3) | BPC8 (3) | BPC8 (3) | BPC8A (3) | CHROMA_FULL | 4 | LINEAR | UNPACK_TIGHT | DEFAULT |
| BGRA8888 | INTERLEAVED | 1 | 4 | yes | A R/Cr G/Y B/Cb | BPC8 (3) | BPC8 (3) | BPC8 (3) | BPC8A (3) | CHROMA_FULL | 4 | LINEAR | UNPACK_TIGHT | DEFAULT |
| BGRX8888 | INTERLEAVED | 1 | 4 | no | A R/Cr G/Y B/Cb | BPC8 (3) | BPC8 (3) | BPC8 (3) | BPC8A (3) | CHROMA_FULL | 4 | LINEAR | UNPACK_TIGHT | DEFAULT |
| XRGB8888 | INTERLEAVED | 1 | 4 | no | B/Cb G/Y R/Cr A | BPC8 (3) | BPC8 (3) | BPC8 (3) | BPC8A (3) | CHROMA_FULL | 4 | LINEAR | UNPACK_TIGHT | DEFAULT |
| RGBX8888 | INTERLEAVED | 1 | 4 | no | A B/Cb G/Y R/Cr | BPC8 (3) | BPC8 (3) | BPC8 (3) | BPC8A (3) | CHROMA_FULL | 4 | LINEAR | UNPACK_TIGHT | DEFAULT |
| RGB888 | INTERLEAVED | 1 | 3 | no | B/Cb G/Y R/Cr - | BPC8 (3) | BPC8 (3) | BPC8 (3) | 0 | CHROMA_FULL | 3 | LINEAR | UNPACK_TIGHT | DEFAULT |
| BGR888 | INTERLEAVED | 1 | 3 | no | R/Cr G/Y B/Cb - | BPC8 (3) | BPC8 (3) | BPC8 (3) | 0 | CHROMA_FULL | 3 | LINEAR | UNPACK_TIGHT | DEFAULT |
| RGB565 | INTERLEAVED | 1 | 2 | no | B/Cb G/Y R/Cr - | BPC6 (2) | BPC5 (1) | BPC5 (1) | 0 | CHROMA_FULL | 3 | LINEAR | UNPACK_TIGHT | DEFAULT |
| BGR565 | INTERLEAVED | 1 | 2 | no | R/Cr G/Y B/Cb - | BPC6 (2) | BPC5 (1) | BPC5 (1) | 0 | CHROMA_FULL | 3 | LINEAR | UNPACK_TIGHT | DEFAULT |
| ARGB1555 | INTERLEAVED | 1 | 2 | yes | B/Cb G/Y R/Cr A | BPC5 (1) | BPC5 (1) | BPC5 (1) | BPC1A (0) | CHROMA_FULL | 4 | LINEAR | UNPACK_TIGHT | DEFAULT |
| ABGR1555 | INTERLEAVED | 1 | 2 | yes | R/Cr G/Y B/Cb A | BPC5 (1) | BPC5 (1) | BPC5 (1) | BPC1A (0) | CHROMA_FULL | 4 | LINEAR | UNPACK_TIGHT | DEFAULT |
| RGBA5551 | INTERLEAVED | 1 | 2 | yes | A B/Cb G/Y R/Cr | BPC5 (1) | BPC5 (1) | BPC5 (1) | BPC1A (0) | CHROMA_FULL | 4 | LINEAR | UNPACK_TIGHT | DEFAULT |
| BGRA5551 | INTERLEAVED | 1 | 2 | yes | A R/Cr G/Y B/Cb | BPC5 (1) | BPC5 (1) | BPC5 (1) | BPC1A (0) | CHROMA_FULL | 4 | LINEAR | UNPACK_TIGHT | DEFAULT |
| XRGB1555 | INTERLEAVED | 1 | 2 | no | B/Cb G/Y R/Cr A | BPC5 (1) | BPC5 (1) | BPC5 (1) | BPC1A (0) | CHROMA_FULL | 4 | LINEAR | UNPACK_TIGHT | DEFAULT |
| XBGR1555 | INTERLEAVED | 1 | 2 | no | R/Cr G/Y B/Cb A | BPC5 (1) | BPC5 (1) | BPC5 (1) | BPC1A (0) | CHROMA_FULL | 4 | LINEAR | UNPACK_TIGHT | DEFAULT |
| RGBX5551 | INTERLEAVED | 1 | 2 | no | A B/Cb G/Y R/Cr | BPC5 (1) | BPC5 (1) | BPC5 (1) | BPC1A (0) | CHROMA_FULL | 4 | LINEAR | UNPACK_TIGHT | DEFAULT |
| BGRX5551 | INTERLEAVED | 1 | 2 | no | A R/Cr G/Y B/Cb | BPC5 (1) | BPC5 (1) | BPC5 (1) | BPC1A (0) | CHROMA_FULL | 4 | LINEAR | UNPACK_TIGHT | DEFAULT |
| ARGB4444 | INTERLEAVED | 1 | 2 | yes | B/Cb G/Y R/Cr A | BPC4 (0) | BPC4 (0) | BPC4 (0) | BPC4A (1) | CHROMA_FULL | 4 | LINEAR | UNPACK_TIGHT | DEFAULT |
| ABGR4444 | INTERLEAVED | 1 | 2 | yes | R/Cr G/Y B/Cb A | BPC4 (0) | BPC4 (0) | BPC4 (0) | BPC4A (1) | CHROMA_FULL | 4 | LINEAR | UNPACK_TIGHT | DEFAULT |
| RGBA4444 | INTERLEAVED | 1 | 2 | yes | A B/Cb G/Y R/Cr | BPC4 (0) | BPC4 (0) | BPC4 (0) | BPC4A (1) | CHROMA_FULL | 4 | LINEAR | UNPACK_TIGHT | DEFAULT |
| BGRA4444 | INTERLEAVED | 1 | 2 | yes | A R/Cr G/Y B/Cb | BPC4 (0) | BPC4 (0) | BPC4 (0) | BPC4A (1) | CHROMA_FULL | 4 | LINEAR | UNPACK_TIGHT | DEFAULT |
| XRGB4444 | INTERLEAVED | 1 | 2 | no | B/Cb G/Y R/Cr A | BPC4 (0) | BPC4 (0) | BPC4 (0) | BPC4A (1) | CHROMA_FULL | 4 | LINEAR | UNPACK_TIGHT | DEFAULT |
| XBGR4444 | INTERLEAVED | 1 | 2 | no | R/Cr G/Y B/Cb A | BPC4 (0) | BPC4 (0) | BPC4 (0) | BPC4A (1) | CHROMA_FULL | 4 | LINEAR | UNPACK_TIGHT | DEFAULT |
| RGBX4444 | INTERLEAVED | 1 | 2 | no | A B/Cb G/Y R/Cr | BPC4 (0) | BPC4 (0) | BPC4 (0) | BPC4A (1) | CHROMA_FULL | 4 | LINEAR | UNPACK_TIGHT | DEFAULT |
| BGRX4444 | INTERLEAVED | 1 | 2 | no | A R/Cr G/Y B/Cb | BPC4 (0) | BPC4 (0) | BPC4 (0) | BPC4A (1) | CHROMA_FULL | 4 | LINEAR | UNPACK_TIGHT | DEFAULT |
| BGRA1010102 | INTERLEAVED | 1 | 4 | yes | A R/Cr G/Y B/Cb | BPC8 (3) | BPC8 (3) | BPC8 (3) | BPC8A (3) | CHROMA_FULL | 4 | LINEAR | UNPACK_TIGHT+DX | DEFAULT |
| RGBA1010102 | INTERLEAVED | 1 | 4 | yes | A B/Cb G/Y R/Cr | BPC8 (3) | BPC8 (3) | BPC8 (3) | BPC8A (3) | CHROMA_FULL | 4 | LINEAR | UNPACK_TIGHT+DX | DEFAULT |
| ABGR2101010 | INTERLEAVED | 1 | 4 | yes | R/Cr G/Y B/Cb A | BPC8 (3) | BPC8 (3) | BPC8 (3) | BPC8A (3) | CHROMA_FULL | 4 | LINEAR | UNPACK_TIGHT+DX | DEFAULT |
| ARGB2101010 | INTERLEAVED | 1 | 4 | yes | B/Cb G/Y R/Cr A | BPC8 (3) | BPC8 (3) | BPC8 (3) | BPC8A (3) | CHROMA_FULL | 4 | LINEAR | UNPACK_TIGHT+DX | DEFAULT |
| XRGB2101010 | INTERLEAVED | 1 | 4 | no | B/Cb G/Y R/Cr A | BPC8 (3) | BPC8 (3) | BPC8 (3) | BPC8A (3) | CHROMA_FULL | 4 | LINEAR | UNPACK_TIGHT+DX | DEFAULT |
| BGRX1010102 | INTERLEAVED | 1 | 4 | no | A R/Cr G/Y B/Cb | BPC8 (3) | BPC8 (3) | BPC8 (3) | BPC8A (3) | CHROMA_FULL | 4 | LINEAR | UNPACK_TIGHT+DX | DEFAULT |
| XBGR2101010 | INTERLEAVED | 1 | 4 | no | R/Cr G/Y B/Cb A | BPC8 (3) | BPC8 (3) | BPC8 (3) | BPC8A (3) | CHROMA_FULL | 4 | LINEAR | UNPACK_TIGHT+DX | DEFAULT |
| RGBX1010102 | INTERLEAVED | 1 | 4 | no | A B/Cb G/Y R/Cr | BPC8 (3) | BPC8 (3) | BPC8 (3) | BPC8A (3) | CHROMA_FULL | 4 | LINEAR | UNPACK_TIGHT+DX | DEFAULT |
| NV12 | PSEUDO_PLANAR | 2 | 2 | no | B/Cb R/Cr - - | BPC8 (3) | BPC8 (3) | BPC8 (3) | 0 | CHROMA_420 | 2 | LINEAR | UNPACK_TIGHT+YUV | DEFAULT |
| NV21 | PSEUDO_PLANAR | 2 | 2 | no | R/Cr B/Cb - - | BPC8 (3) | BPC8 (3) | BPC8 (3) | 0 | CHROMA_420 | 2 | LINEAR | UNPACK_TIGHT+YUV | DEFAULT |
| NV16 | PSEUDO_PLANAR | 2 | 2 | no | B/Cb R/Cr - - | BPC8 (3) | BPC8 (3) | BPC8 (3) | 0 | CHROMA_H2V1 | 2 | LINEAR | UNPACK_TIGHT+YUV | DEFAULT |
| NV61 | PSEUDO_PLANAR | 2 | 2 | no | R/Cr B/Cb - - | BPC8 (3) | BPC8 (3) | BPC8 (3) | 0 | CHROMA_H2V1 | 2 | LINEAR | UNPACK_TIGHT+YUV | DEFAULT |
| P010 | PSEUDO_PLANAR | 2 | 2 | no | B/Cb R/Cr - - | BPC8 (3) | BPC8 (3) | BPC8 (3) | 0 | CHROMA_420 | 2 | LINEAR | UNPACK_ALIGN_MSB+DX+YUV | DEFAULT |
| VYUY | INTERLEAVED | 1 | 2 | no | R/Cr G/Y B/Cb G/Y | BPC8 (3) | BPC8 (3) | BPC8 (3) | 0 | CHROMA_H2V1 | 4 | LINEAR | UNPACK_TIGHT+YUV | DEFAULT |
| UYVY | INTERLEAVED | 1 | 2 | no | B/Cb G/Y R/Cr G/Y | BPC8 (3) | BPC8 (3) | BPC8 (3) | 0 | CHROMA_H2V1 | 4 | LINEAR | UNPACK_TIGHT+YUV | DEFAULT |
| YUYV | INTERLEAVED | 1 | 2 | no | G/Y B/Cb G/Y R/Cr | BPC8 (3) | BPC8 (3) | BPC8 (3) | 0 | CHROMA_H2V1 | 4 | LINEAR | UNPACK_TIGHT+YUV | DEFAULT |
| YVYU | INTERLEAVED | 1 | 2 | no | G/Y R/Cr G/Y B/Cb | BPC8 (3) | BPC8 (3) | BPC8 (3) | 0 | CHROMA_H2V1 | 4 | LINEAR | UNPACK_TIGHT+YUV | DEFAULT |
| YUV420 | PLANAR | 3 | 1 | no | R/Cr B/Cb G/Y - | BPC8 (3) | BPC8 (3) | BPC8 (3) | 0 | CHROMA_420 | 1 | LINEAR | UNPACK_TIGHT+YUV | DEFAULT |
| YVU420 | PLANAR | 3 | 1 | no | B/Cb R/Cr G/Y - | BPC8 (3) | BPC8 (3) | BPC8 (3) | 0 | CHROMA_420 | 1 | LINEAR | UNPACK_TIGHT+YUV | DEFAULT |

## UBWC (compressed) formats

| Fourcc | Fetch type | Planes | Bytes/px (plane 0) | Alpha | Elements e0..e3 | BPC G/Y | BPC B/Cb | BPC R/Cr | BPC A | Chroma | Unpack count | Fetch mode | Flags | Tile height |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| BGR565 | INTERLEAVED | 2 | 2 | no | R/Cr G/Y B/Cb - | BPC6 (2) | BPC5 (1) | BPC5 (1) | 0 | CHROMA_FULL | 3 | UBWC | UNPACK_TIGHT+COMPRESSED | UBWC |
| ABGR8888 | INTERLEAVED | 2 | 4 | yes | R/Cr G/Y B/Cb A | BPC8 (3) | BPC8 (3) | BPC8 (3) | BPC8A (3) | CHROMA_FULL | 4 | UBWC | UNPACK_TIGHT+COMPRESSED | UBWC |
| ARGB8888 | INTERLEAVED | 2 | 4 | yes | R/Cr G/Y B/Cb A | BPC8 (3) | BPC8 (3) | BPC8 (3) | BPC8A (3) | CHROMA_FULL | 4 | UBWC | UNPACK_TIGHT+COMPRESSED | UBWC |
| XBGR8888 | INTERLEAVED | 2 | 4 | no | R/Cr G/Y B/Cb A | BPC8 (3) | BPC8 (3) | BPC8 (3) | BPC8A (3) | CHROMA_FULL | 4 | UBWC | UNPACK_TIGHT+COMPRESSED | UBWC |
| XRGB8888 | INTERLEAVED | 2 | 4 | no | R/Cr G/Y B/Cb A | BPC8 (3) | BPC8 (3) | BPC8 (3) | BPC8A (3) | CHROMA_FULL | 4 | UBWC | UNPACK_TIGHT+COMPRESSED | UBWC |
| ABGR2101010 | INTERLEAVED | 2 | 4 | yes | R/Cr G/Y B/Cb A | BPC8 (3) | BPC8 (3) | BPC8 (3) | BPC8A (3) | CHROMA_FULL | 4 | UBWC | UNPACK_TIGHT+DX+COMPRESSED | UBWC |
| XBGR2101010 | INTERLEAVED | 2 | 4 | yes | R/Cr G/Y B/Cb A | BPC8 (3) | BPC8 (3) | BPC8 (3) | BPC8A (3) | CHROMA_FULL | 4 | UBWC | UNPACK_TIGHT+DX+COMPRESSED | UBWC |
| XRGB2101010 | INTERLEAVED | 2 | 4 | yes | R/Cr G/Y B/Cb A | BPC8 (3) | BPC8 (3) | BPC8 (3) | BPC8A (3) | CHROMA_FULL | 4 | UBWC | UNPACK_TIGHT+DX+COMPRESSED | UBWC |
| ARGB2101010 | INTERLEAVED | 2 | 4 | yes | R/Cr G/Y B/Cb A | BPC8 (3) | BPC8 (3) | BPC8 (3) | BPC8A (3) | CHROMA_FULL | 4 | UBWC | UNPACK_TIGHT+DX+COMPRESSED | UBWC |
| NV12 | PSEUDO_PLANAR | 4 | 2 | no | B/Cb R/Cr - - | BPC8 (3) | BPC8 (3) | BPC8 (3) | 0 | CHROMA_420 | 2 | UBWC | UNPACK_TIGHT+YUV+COMPRESSED | NV12 |
| P010 | PSEUDO_PLANAR | 4 | 2 | no | B/Cb R/Cr - - | BPC8 (3) | BPC8 (3) | BPC8 (3) | 0 | CHROMA_420 | 2 | UBWC | UNPACK_TIGHT+YUV+COMPRESSED+DX | UBWC |

