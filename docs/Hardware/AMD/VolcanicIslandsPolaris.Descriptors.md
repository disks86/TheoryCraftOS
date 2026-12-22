# AMD GFX8: resource descriptors, surface metadata and barriers

Companion of [VolcanicIslandsPolaris.md](VolcanicIslandsPolaris.md), sections 11.3 to 11.5. Written by hand (not generated) from
Mesa `src/amd/common/ac_descriptors.c`, `ac_descriptors.h`, `ac_formats.c`, `ac_surface.c`, `ac_barrier.c`, `ac_cmdbuf_cp.c`,
`ac_gpu_info.c`, `sid.h`, `addrlib/src/r800/ciaddrlib.cpp`, and the radeonsi and RADV users of them, at Mesa commit 3a97c266.
The meaning of bit 31 of the cache-sync packets (section 7) comes from AMD PAL 18.40, a non-mainline source, and is marked there.
Every bit position named here is in [VolcanicIslandsPolaris.Registers.md](VolcanicIslandsPolaris.Registers.md) under
`SQ_IMG_RSRC_WORD0..7`, `SQ_BUF_RSRC_WORD0..3`, `SQ_IMG_SAMP_WORD0..3`, `CB_COLOR0_*`, `DB_*` and `CP_COHER_CNTL`; this file gives
the rules for filling them. Descriptors are 32-bit little-endian words in memory that shaders load with scalar memory loads
(see [GcnShaderIsa.md](GcnShaderIsa.md) for the load instructions and their alignment rules).

## 1. Image descriptor (8 dwords, `SQ_IMG_RSRC_WORD0..7`)

| Word | Content on GFX8 |
|---|---|
| 0 | `BASE_ADDRESS` = surface VA >> 8, OR'ed with the surface's tile swizzle for 2D macro-tiled surfaces (the swizzle is only applied to the base level's address) |
| 1 | `BASE_ADDRESS_HI` = VA >> 40; `MIN_LOD` (unsigned 4.8 fixed point, clamped to 0..15); `DATA_FORMAT` and `NUM_FORMAT` (section 4) |
| 2 | `WIDTH` - 1, `HEIGHT` - 1 (of the base level); `PERF_MOD` = 4 |
| 3 | `DST_SEL_X/Y/Z/W` (the view swizzle: 0 zero, 1 one, 4 X, 5 Y, 6 Z, 7 W); `BASE_LEVEL`, `LAST_LEVEL`; `TILING_INDEX` = index into `GB_TILE_MODE0..31` of the base level; `POW2_PAD` = 1 when the surface has more than one level (levels are padded to powers of two); `TYPE` (8 1D, 9 2D, 10 3D, 11 cube, 12 1D array, 13 2D array, 14 2D MSAA, 15 2D MSAA array) |
| 4 | `DEPTH` - 1 (3D depth, or the layer count - 1 for arrays; 6 * layers - 1 for cube arrays as layers); `PITCH` - 1, where pitch is the base level's width in blocks times the block width |
| 5 | `BASE_ARRAY`, `LAST_ARRAY` (first and last layer of the view) |
| 6 | `ALPHA_IS_ON_MSB` (DCC surfaces, section 5.2); `COMPRESSION_EN` = 1 when the view reads through DCC or texture-compatible HTILE metadata |
| 7 | metadata address >> 8: for DCC, (metadata offset + the DCC offset of the view's base level) OR'ed with the tile swizzle << 8 masked to the metadata alignment; for texture-compatible HTILE, the HTILE offset. 0 without metadata |

MSAA images: `BASE_LEVEL` = 0 and `LAST_LEVEL` = log2(samples) (the level fields carry the sample count). On GFX6/GFX7 word 7
held the anisotropic-filtering mask when no DCC exists; GFX8 does not use it that way.

Buffer views of images (texel buffers) use the buffer descriptor below.

## 2. FMASK descriptor (8 dwords, same register layout)

Used to read the FMASK (sample-to-fragment map) of an MSAA colour surface.

| Word | Content |
|---|---|
| 0 | FMASK VA >> 8, OR'ed with the FMASK tile swizzle |
| 1 | VA >> 40; `DATA_FORMAT` = the FMASK format for (samples, fragments): `FMASK8_S2_F1`, `FMASK8_S4_F1`, `FMASK8_S8_F1`, `FMASK8_S2_F2`, `FMASK8_S4_F2`, `FMASK8_S4_F4`, `FMASK16_S16_F1`, `FMASK16_S8_F2`, `FMASK32_S16_F2`, `FMASK32_S8_F4`, `FMASK32_S8_F8`, `FMASK64_S16_F4`, `FMASK64_S16_F8` (all in the `IMG_DATA_FORMAT` enumeration); `NUM_FORMAT` = UINT. When the shader reads FMASK as a plain integer image instead, the data format is 8, 16, 32 or 32_32 UINT by FMASK bits per pixel |
| 2 | width - 1, height - 1 |
| 3 | `DST_SEL_X` = X (Y for the integer view), others 0; `TILING_INDEX` = the FMASK tile index; `TYPE` 2D or 2D array |
| 4 | `DEPTH` = last layer; `PITCH` = FMASK pitch in pixels - 1 |
| 5 | `BASE_ARRAY`, `LAST_ARRAY` |
| 6 | `COMPRESSION_EN` = 1 when the colour surface's CMASK is texture-compatible |
| 7 | then the CMASK VA >> 8 OR'ed with the swizzle |

## 3. Sampler (4 dwords, `SQ_IMG_SAMP_WORD0..3`)

| Word | Content on GFX8 |
|---|---|
| 0 | `CLAMP_X/Y/Z` (0 wrap, 1 mirror, 2 clamp-to-edge, 3 mirror-once-to-edge, 4 clamp-to-half-border, 5 mirror-once-half-border, 6 clamp-to-border, 7 mirror-once-border); `MAX_ANISO_RATIO` (0..4 meaning 1x, 2x, 4x, 8x, 16x); `DEPTH_COMPARE_FUNC`; `FORCE_UNNORMALIZED`; `ANISO_THRESHOLD` = ratio >> 1; `ANISO_BIAS` = ratio (as Mesa programs it); `DISABLE_CUBE_WRAP` when seamless cube maps are off; `COMPAT_MODE` = 1 (GFX8 and GFX9: legacy LOD behaviour); `TRUNC_COORD` for nearest filtering where the API requires truncation; `FILTER_MODE` (blend, min, max reduction) |
| 1 | `MIN_LOD`, `MAX_LOD` (unsigned 4.8, clamped to 0..15); `PERF_MIP` = ratio + 6 when anisotropic, else 0 |
| 2 | `XY_MAG_FILTER`, `XY_MIN_FILTER` (anisotropic variants when ratio > 0), `MIP_FILTER`, `MIP_POINT_PRECLAMP` 0; `LOD_BIAS` (signed 4.8, clamped to -16..16); `DISABLE_LSB_CEIL` = 1 (GFX8 and older); `FILTER_PREC_FIX` = 1; `ANISO_OVERRIDE` (this bit position on GFX8 and GFX9): 1 = the hardware does not apply anisotropic filtering to textures that have a single mip level. radeonsi always sets it; RADV sets it only when its `disable_aniso_single_level` driver option is on, and otherwise leaves single-level textures filtered anisotropically |
| 3 | `BORDER_COLOR_TYPE` (0 transparent black, 1 opaque black, 2 opaque white, 3 from the table); `BORDER_COLOR_PTR` = index into the border-colour table (`TA_BC_BASE_ADDR`, main document section 11.2) |

Reduction (min/max filtering) on GFX8 and older works only for single-channel formats, not for integer formats and not for depth
comparison samplers (`ac_gpu_info`/format checks in Mesa).

## 4. Formats

### 4.1 Image data and number format (`ac_formats.c`)

Number format: SRGB for sRGB formats (including the sRGB BC1 to BC3, BC7 and ETC2 variants); SNORM for signed normalised formats
and for BC4/BC5 SNORM, signed ETC2 R11/RG11 and signed-float BC6 (the hardware treats BC6 as float and uses the SNORM/UNORM
choice to tell signed from unsigned); FLOAT for float formats and for packed formats without a plain channel description; SINT /
UINT for pure integers; SSCALED / USCALED for non-normalised non-integer formats; UNORM otherwise (also for Z24 depth read through
the S8_Z24 layout).

Data format:

| Source format | `IMG_DATA_FORMAT` |
|---|---|
| Z16 | 16 |
| Z24 (with or without stencil, depth first in memory) / stencil-first variants | 8_24 / 24_8 |
| Z32_FLOAT | 32 |
| Z32_FLOAT with S8 | X24_8_32 |
| S8 | 8 |
| Stencil read through a combined Z24S8 view (X24S8, S8X24) | 8_8_8_8 on GFX8 (fixes texture gathers of stencil; GFX9+ uses 8_24/24_8) |
| BC1 / BC2 / BC3 (DXT1/3/5) | BC1 / BC2 / BC3 |
| BC4 / BC5 (RGTC, LATC) | BC4 / BC5 |
| BC6H / BC7 | BC6 / BC7 |
| ETC1/ETC2 RGB8, RGB8A1, RGBA8, R11, RG11 | ETC2_RGB, ETC2_RGBA1, ETC2_RGBA, ETC2_R, ETC2_RG (hardware support only on Stoney, main document section 11.6) |
| Subsampled R8G8_B8G8 / G8R8_G8B8 families | GB_GR / BG_RG |
| R9G9B9E5 float | 5_9_9_9 |
| R11G11B10 float | 10_11_11 |
| 5_6_5, 5_5_5_1 (A1 last), 1_5_5_5 (A1 first), 10_10_10_2 | 5_6_5, 1_5_5_5, 5_5_5_1, 2_10_10_10 (the enumeration names list components from the most significant end) |
| 4_4_4_4 | 4_4_4_4 |
| Uniform 8/16/32-bit, 1, 2 or 4 channels | 8, 8_8, 8_8_8_8; 16, 16_16, 16_16_16_16; 32, 32_32, 32_32_32_32 |
| 32-bit, 3 channels | 32_32_32 (sampling only, not render targets) |
| 64-bit single-channel integer | 32_32 |
| Mixed-size formats other than the above, 3-channel 8/16-bit | not supported |

Carrizo rejects the UINT forms of 5_5_5_1, 1_5_5_5 and 4_4_4_4 (they return wrong data there).

### 4.2 Buffer formats (`SQ_BUF_RSRC_WORD3`)

Number format as for images, except that 32-bit and pure-integer channels are always SINT/UINT. Data format by channel size and
count: 8 → 8, 8_8, 8_8_8_8; 16 → 16, 16_16, 16_16_16_16; 32 → 32, 32_32, 32_32_32, 32_32_32_32; 10_10_10_2 → 2_10_10_10;
R11G11B10 float → 10_11_11. Three-channel 8- and 16-bit formats use the single-channel format and three loads. 64-bit "double"
formats map to 32_32 (one or three channels) or 32_32_32_32 (two or four), loaded in several parts. Mixed sizes are invalid.

### 4.3 Colour-buffer format (`CB_COLORn_INFO`)

- `FORMAT`: by channel count and sizes: 8, 16, 32 (and 64-bit single channel as 32_32); 8_8, 16_16, 32_32; 24_8 / 8_24; 5_6_5;
  X24_8_32_FLOAT; 4_4_4_4, 8_8_8_8, 16_16_16_16, 32_32_32_32; 1_5_5_5 (5551), 5_5_5_1 (1555), 2_10_10_10 (10_10_10_2 in memory
  order), 10_10_10_2; 10_11_11 for R11G11B10 float. SCALED formats and mixed formats are not render targets.
- `NUMBER_TYPE`: FLOAT for float (or no plain channel), SRGB for sRGB, SINT/SNORM for signed, UINT/UNORM for unsigned.
- `COMP_SWAP` by component order: STD (XYZW, XY, X), STD_REV (WZYX, YX, ZYX), ALT (ZYXW, X__Y), ALT_REV (YZWX for array formats,
  ___X, Y__X).
- `ENDIAN`: none on little-endian hosts (8IN16 / 8IN32 swaps exist for big-endian hosts).

### 4.4 Depth formats (`DB_Z_INFO.FORMAT`)

Z_16 for 16-bit depth (with or without stencil), Z_24 for 24-bit depth in either packing, Z_32_FLOAT for float depth with or
without stencil. Stencil is a separate 8-bit plane (`DB_STENCIL_INFO`).

## 5. Buffer descriptor (4 dwords, `SQ_BUF_RSRC_WORD0..3`)

| Word | Content |
|---|---|
| 0 | `BASE_ADDRESS` bits 31:0 |
| 1 | `BASE_ADDRESS_HI` (bits 47:32); `STRIDE` (bytes, 14 bits); `CACHE_SWIZZLE`; `SWIZZLE_ENABLE` |
| 2 | `NUM_RECORDS`: number of records (stride != 0) or bytes (stride 0) |
| 3 | `DST_SEL_X/Y/Z/W`; `NUM_FORMAT`; `DATA_FORMAT`; `ELEMENT_SIZE`; `INDEX_STRIDE`; `ADD_TID_ENABLE`. With `ADD_TID_ENABLE` (scratch and per-lane addressing) the data-format field must be 0, because its bits then extend the stride (stride bits 17:14) |

## 6. Colour and depth metadata on GFX8

### 6.1 DCC (delta colour compression)

- One DCC byte per 256 bytes of colour surface; the DCC buffer of a macro-tiled surface is aligned to banks × pipes × pipe
  interleave bytes (ciaddrlib `HwlComputeDccInfo`). When the size is not a multiple of that alignment it is padded to pipes ×
  interleave and mip levels below it are not individually compressible. For MSAA surfaces whose samples are split over several
  tile splits, the fast-clear part of DCC is the first split's share, and fast clear is disabled when that share is not aligned to
  pipes × interleave.
- `CB_COLORn_DCC_CONTROL`: `MAX_UNCOMPRESSED_BLOCK_SIZE` = 256 bytes (64 bytes for 1-byte-per-pixel MSAA, 128 bytes for
  2-byte-per-pixel MSAA), `MIN_COMPRESSED_BLOCK_SIZE` = 32 bytes on discrete parts and 64 bytes on APUs, `INDEPENDENT_64B_BLOCKS` = 1;
  `CB_COLORn_DCC_BASE` = DCC address >> 8; `CB_COLORn_INFO.DCC_ENABLE` = 1.
- Fast-clear codes written into the DCC buffer (one byte repeated): 0x00 clear to 0000, 0x40 clear to 0001 (alpha 1), 0x80 clear
  to 1110, 0xC0 clear to 1111, 0x20 "use the clear colour registers" (`CB_COLORn_CLEAR_WORD0/1`), 0xFF uncompressed. Codes other
  than 0x20 do not need a fast-clear eliminate before sampling.
- `ALPHA_IS_ON_MSB` (`CB_COLORn_INFO` and image word 6) must say whether alpha is the most significant component of the format
  after swizzle; the DCC encoder's 0001/1110 codes depend on it.

### 6.2 CMASK / FMASK

As on GFX7 ([SouthernSeaIslands.md](SouthernSeaIslands.md)): `CB_COLORn_CMASK`, `_CMASK_SLICE`, `_FMASK`, `_FMASK_SLICE`;
`CB_COLORn_INFO.COMPRESSION` = FMASK compression for MSAA; `CB_COLORn_ATTRIB`: `NUM_SAMPLES`, `NUM_FRAGMENTS`, `FMASK_TILE_MODE_INDEX`,
`TILE_MODE_INDEX`, `FORCE_DST_ALPHA_1`; `CB_COLORn_VIEW`: `SLICE_START`, `SLICE_MAX`.

### 6.3 HTILE and texture-compatible depth

- `DB_HTILE_DATA_BASE` = HTILE address >> 8; `DB_HTILE_SURFACE`: `FULL_CACHE`, `TC_COMPATIBLE` (when the depth surface will be
  sampled without decompression).
- Without TC-compatible HTILE: `DB_DEPTH_INFO.ADDR5_SWIZZLE_MASK` = 1; `DB_Z_INFO.DECOMPRESS_ON_N_ZPLANES` = 15 when Z-plane
  expanded clears are allowed, else 0.
- With TC-compatible HTILE: `DB_Z_INFO.DECOMPRESS_ON_N_ZPLANES` = 5 (1 sample), 3 (2 or 4 samples), 2 (8 or more), and 1 for 16-bit
  depth when plane compression of Z16 is not available (GFX8 cannot compress Z16 planes in TC-compatible mode).
- Which surfaces may be TC-compatible: not on Tonga and Topaz; on the others radeonsi uses it only for Z32_FLOAT, only for the
  2D macro-tiled mode, and not for MSAA surfaces that also have stencil (the tiling of the two planes would differ). The fast
  depth-clear bug and its workaround are in main-document section 16.3.
- `DB_Z_INFO.ZRANGE_PRECISION` selects which end of the depth range the HTILE's compressed min/max encodes precisely; see section
  16.3 of the main document for its use as the workaround.

## 7. Barriers and cache control (GFX6 to GFX8 path of `ac_barrier.c`)

A barrier is a set of flags; the command sequence that implements them on the graphics ring, in order:

1. **Colour-buffer flush**: if colour targets must be flushed (and invalidated) and their metadata too: `EVENT_WRITE`
   `FLUSH_AND_INV_CB_META` (event 46) for metadata only; for data, the `CB_ACTION_ENA` bit (25) and `CB0..7_DEST_BASE_ENA` (bits 6 to 13)
   go into the final `CP_COHER_CNTL`, and on GFX8 additionally an end-of-pipe event `FLUSH_AND_INV_CB_DATA_TS` (45) without a
   data write is emitted, which DCC requires.
2. **Depth-buffer flush**: `EVENT_WRITE` `FLUSH_AND_INV_DB_META` (44) for HTILE; `DB_ACTION_ENA` (bit 26) and `DB_DEST_BASE_ENA`
   (bit 14) in `CP_COHER_CNTL` for data.
3. **Shader waits**: `PS_PARTIAL_FLUSH` (event 16) if pixel shaders must finish, else `VS_PARTIAL_FLUSH` (15) if vertex-stage
   shaders must; on GFX8 and older the VS flush is emitted whenever a CB/DB flush is requested, because `SURFACE_SYNC`'s CB/DB
   actions do nothing when no target is bound. `CS_PARTIAL_FLUSH` (7) for compute. Partial flushes use event index 4.
4. **Wait for end of pipe** (when everything before must be complete, e.g. before reading results or changing memory owned by the
   pipe): an end-of-pipe event `BOTTOM_OF_PIPE_TS` (40) writing an incremented counter value (with the L2 actions of step 6 folded
   in when an L2 flush/invalidate is wanted: `TC_ACTION_ENA` | `TC_WB_ACTION_ENA`; on GFX8 also for metadata-only L2 invalidation),
   then `WAIT_REG_MEM` "equal" on that counter (memory, poll interval 4).
5. **Stream-out and VGT**: `VGT_STREAMOUT_SYNC` (event 8) when stream-out results are consumed; `VGT_FLUSH` (event 36) when the
   VGT state must be flushed (tessellation/GS ring changes).
6. **Cache operation** with `SURFACE_SYNC` (graphics ring, 4 body words: `CP_COHER_CNTL`, size 0xFFFFFFFF, base 0, interval 0xA) or
   `ACQUIRE_MEM` (compute queues, 6 body words: control, size low 0xFFFFFFFF, size high 0xFF, base low/high 0, interval 0xA), with
   `CP_COHER_CNTL` bits:

   | Flag | Bits |
   |---|---|
   | invalidate instruction cache | `SH_ICACHE_ACTION_ENA` (29) |
   | invalidate scalar cache | `SH_KCACHE_ACTION_ENA` (27) |
   | invalidate vector L1 | `TCL1_ACTION_ENA` (22) |
   | invalidate L2 (and write it back) | `TC_ACTION_ENA` (23) \| `TCL1_ACTION_ENA` \| `TC_WB_ACTION_ENA` (18) on GFX8 |
   | write back L2 only | `TC_WB_ACTION_ENA` \| `TC_NC_ACTION_ENA` (3) (GFX8 L2 write-back of non-coherent lines), separately from an L1 invalidation |
   | colour / depth data | `CB_ACTION_ENA`, `CB0..7_DEST_BASE_ENA`, `DB_ACTION_ENA`, `DB_DEST_BASE_ENA` |

   On GFX8 bit 31 of the control word is also set, so that the CP executes the sync on the ME without waiting for the PFP. In
   the packet, bit 31 is not part of the `CP_COHER_CNTL` value: AMD's own driver library (PAL 18.40,
   `src/core/hw/gfxip/gfx6/chip/si_ci_vi_merged_pm4defs.h`, packet structures of `SURFACE_SYNC` and `ACQUIRE_MEM`) defines the
   second packet word as a 31-bit coherence-control field (register bits 30:0) followed by a 1-bit engine select in bit 31:
   0 = PFP, 1 = ME (`SURFACE_SYNC_ENGINE_PFP`/`_ME`). PAL's `gfx6CmdUtil.cpp` fills the engine bit with the caller's choice for
   `SURFACE_SYNC` and with 0 for `ACQUIRE_MEM` on compute queues (which have no PFP). The register's own bit 31
   (`SH_SD_ACTION_ENA` in Mesa's `gfx8.json` and PAL's `CP_COHER_CNTL__SH_SD_ACTION_ENA_MASK__VI`) therefore cannot be requested
   through these packets. Mainline Mesa sets bit 31 (ME) on GFX8 for both packets, including `ACQUIRE_MEM` on compute queues; PAL
   leaves it 0 there. PAL also sets `TC_WB_ACTION_ENA` together with every `TC_ACTION_ENA` on GFX8, as Mesa does.
7. If the next commands are fetched by the PFP (index buffers, indirect arguments) and the wait was on the ME: `PFP_SYNC_ME` (0x42).

Both `SURFACE_SYNC` and `ACQUIRE_MEM` roll the hardware context (a new context is allocated), so barriers between draws cost a
context.

End-of-pipe and end-of-shader events on the GFX8 graphics ring:

- **End of pipe** (`EVENT_WRITE_EOP`, 0x47, 5 body words): as described in main-document section 10.4; GFX7/GFX8 need the
  extra dummy EOP event first (Mesa writes it to a scratch "EOP bug" address with data 0).
- **End of shader** (`EVENT_WRITE_EOS`, 0x48, 4 body words) for `CS_DONE` / `PS_DONE`: event word; address low; address high
  | `DATA_SEL` << 29 (0 append count, 1 GDS, 2 32-bit value); data. Mesa notes that EOS events break a concurrently running CP DMA.
- On compute queues the GFX8 `RELEASE_MEM` (0x49) replaces both (layout in
  [VolcanicIslandsPolaris.Kfd.md](VolcanicIslandsPolaris.Kfd.md) section 2.7).
