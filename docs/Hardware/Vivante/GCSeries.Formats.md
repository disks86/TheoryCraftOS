# Vivante GC series: format tables

Generated companion to [GCSeries.md](GCSeries.md), from `src/etnaviv/layout/eil_format_table.yaml` in Mesa, with the
numeric values taken from the rules-ng headers. One row per API format (Gallium `PIPE_FORMAT_` name, which spells
components from the lowest address). Columns give the hardware code for each unit that can handle the format:

- Vertex: FE_DATA_TYPE_* in FE_VERTEX_ELEMENT_CONFIG.TYPE (NFE_GENERIC_ATTRIB_CONFIG0 on HALTI5).
- Texture: TE_SAMPLER_CONFIG0.FORMAT (5 bits) for base formats; `CONFIG1.FORMAT_EXT=` for extended formats (CONFIG0
  FORMAT then left 0); `ASTC0.ASTC_FORMAT=` for ASTC (CONFIG1.FORMAT_EXT = EXT_ASTC 0x14, code in NTE_SAMPLER_ASTC0).
- PE: render target PE_FORMAT_*; codes below 0x11 (R16F) go in PE_COLOR_FORMAT.FORMAT, codes from 0x11 up go in
  PE_COLOR_FORMAT.FORMAT_EXT with FORMAT_MASK set; the same code goes in PE_RT_CONFIG.FORMAT for render targets 1..7.
- Depth: PE_DEPTH_CONFIG.DEPTH_FORMAT. TS: COMPRESSION_FORMAT_* for tile-status compression. RS: RS_FORMAT_* for
  the resolve engine. BLT: BLT_FORMAT_* for the BLT engine.
- `[FEATURE]` after a code: the unit handles the format only on cores with that feature. RB swap: the format is the
  hardware format with red and blue exchanged (PE swaps on write; textures get a swizzle). Emulated: the format is
  stored as the named format by the driver (DEPTH32F: 32-bit float depth stored as D24S8; 128BIT: one 128-bit pixel
  stored as two 64-bit G32R32 planes, the second plane at half the level size, sampled through a second sampler).

| Format | Vertex | Texture | PE | Depth | TS | RS | BLT | RB swap | Emulated |
|---|---|---|---|---|---|---|---|---|---|
| R8_UNORM | UNSIGNED_BYTE (0x1) | L8 (0x2) [HALTI0] | R8 (0x23) [HALTI5] |  |  |  | R8 (0x23) |  |  |
| R8_SNORM | BYTE (0x0) | CONFIG1.FORMAT_EXT=EXT_R8_SNORM (0xE) [HALTI1] |  |  |  |  |  |  |  |
| R8_UINT | BYTE_I (0xE) [HALTI2] | CONFIG1.FORMAT_EXT=EXT_R8I (0x15) [HALTI2] | R8I (0x17) [HALTI5] |  |  |  | R8 (0x23) |  |  |
| R8_SINT | BYTE_I (0xE) [HALTI2] | CONFIG1.FORMAT_EXT=EXT_R8I (0x15) [HALTI2] | R8I (0x17) [HALTI5] |  |  |  | R8 (0x23) |  |  |
| R8_USCALED | UNSIGNED_BYTE (0x1) |  |  |  |  |  |  |  |  |
| R8_SSCALED | BYTE (0x0) |  |  |  |  |  |  |  |  |
| A8_UNORM |  | A8 (0x1) |  |  |  |  | A8 (0x10) |  |  |
| L8_UNORM |  | L8 (0x2) |  |  |  |  | L8 (0x21) |  |  |
| I8_UNORM |  | I8 (0x3) |  |  |  |  |  |  |  |
| R16_UNORM | UNSIGNED_SHORT (0x3) |  |  |  |  |  |  |  |  |
| R16_SNORM | SHORT (0x2) |  |  |  |  |  |  |  |  |
| R16_UINT | SHORT_I (0xF) [HALTI2] | CONFIG1.FORMAT_EXT=EXT_R16I (0x18) [HALTI2] | R16I (0x1A) [HALTI2] |  |  | A4R4G4B4 (0x1) | A4R4G4B4 (0x1) |  |  |
| R16_SINT | SHORT_I (0xF) [HALTI2] | CONFIG1.FORMAT_EXT=EXT_R16I (0x18) [HALTI2] | R16I (0x1A) [HALTI2] |  |  | A4R4G4B4 (0x1) | A4R4G4B4 (0x1) |  |  |
| R16_USCALED | UNSIGNED_SHORT (0x3) |  |  |  |  |  |  |  |  |
| R16_SSCALED | SHORT (0x2) |  |  |  |  |  |  |  |  |
| R16_FLOAT | HALF_FLOAT (0x9) | CONFIG1.FORMAT_EXT=EXT_R16F (0x7) [HALTI2] | R16F (0x11) [HALTI2] |  |  |  |  |  |  |
| B4G4R4A4_UNORM |  | A4R4G4B4 (0x5) | A4R4G4B4 (0x1) |  | A4R4G4B4 (0x0) | A4R4G4B4 (0x1) | A4R4G4B4 (0x1) |  |  |
| B4G4R4X4_UNORM |  | X4R4G4B4 (0x6) | X4R4G4B4 (0x0) |  | A4R4G4B4 (0x0) | X4R4G4B4 (0x0) | X4R4G4B4 (0x0) |  |  |
| L8A8_UNORM |  | A8L8 (0x4) |  |  |  |  | A8L8 (0x20) |  |  |
| Z16_UNORM |  | D16 (0x10) |  | D16 (0x0) | D16 (0x8) | D16 (0x18) [HALTI5] | D16 (0x18) |  |  |
| B5G6R5_UNORM |  | R5G6B5 (0xB) | R5G6B5 (0x4) |  | R5G6B5 (0x2) | R5G6B5 (0x4) | R5G6B5 (0x4) |  |  |
| B5G5R5A1_UNORM |  | A1R5G5B5 (0xC) | A1R5G5B5 (0x3) |  | A1R5G5B5 (0x1) | A1R5G5B5 (0x3) | A1R5G5B5 (0x3) |  |  |
| B5G5R5X1_UNORM |  | X1R5G5B5 (0xD) | X1R5G5B5 (0x2) |  | A1R5G5B5 (0x1) | X1R5G5B5 (0x2) | X1R5G5B5 (0x2) |  |  |
| R8G8_UNORM | UNSIGNED_BYTE (0x1) | CONFIG1.FORMAT_EXT=EXT_G8R8 (0x6) [HALTI0] | G8R8 (0x1F) [HALTI2] |  |  |  | R8G8 (0x24) |  |  |
| R8G8_SNORM | BYTE (0x0) | CONFIG1.FORMAT_EXT=EXT_G8R8_SNORM (0xF) [HALTI1] |  |  |  |  |  |  |  |
| R8G8_UINT | BYTE_I (0xE) [HALTI2] | CONFIG1.FORMAT_EXT=EXT_G8R8I (0x16) [HALTI2] | G8R8I (0x18) [HALTI2] |  |  | A4R4G4B4 (0x1) | R8G8 (0x24) |  |  |
| R8G8_SINT | BYTE_I (0xE) [HALTI2] | CONFIG1.FORMAT_EXT=EXT_G8R8I (0x16) [HALTI2] | G8R8I (0x18) [HALTI2] |  |  | A4R4G4B4 (0x1) | R8G8 (0x24) |  |  |
| R8G8_USCALED | UNSIGNED_BYTE (0x1) |  |  |  |  |  |  |  |  |
| R8G8_SSCALED | BYTE (0x0) |  |  |  |  |  |  |  |  |
| R8G8B8_UNORM | UNSIGNED_BYTE (0x1) |  |  |  |  |  |  |  |  |
| R8G8B8_SNORM | BYTE (0x0) |  |  |  |  |  |  |  |  |
| R8G8B8_UINT | BYTE_I (0xE) [HALTI2] |  |  |  |  |  |  |  |  |
| R8G8B8_SINT | BYTE_I (0xE) [HALTI2] |  |  |  |  |  |  |  |  |
| R8G8B8_USCALED | UNSIGNED_BYTE (0x1) |  |  |  |  |  |  |  |  |
| R8G8B8_SSCALED | BYTE (0x0) |  |  |  |  |  |  |  |  |
| R32_UNORM | UNSIGNED_INT (0x5) |  |  |  |  |  |  |  |  |
| R32_SNORM | INT (0x4) |  |  |  |  |  |  |  |  |
| R32_UINT | FLOAT (0x8) [HALTI2] | CONFIG1.FORMAT_EXT=EXT_R32F (0xA) [HALTI2] | R32F (0x14) [HALTI2] |  |  | A8R8G8B8 (0x6) | A8R8G8B8 (0x6) |  |  |
| R32_SINT | FLOAT (0x8) [HALTI2] | CONFIG1.FORMAT_EXT=EXT_R32F (0xA) [HALTI2] | R32F (0x14) [HALTI2] |  |  | A8R8G8B8 (0x6) | A8R8G8B8 (0x6) |  |  |
| R32_USCALED | UNSIGNED_INT (0x5) |  |  |  |  |  |  |  |  |
| R32_SSCALED | INT (0x4) |  |  |  |  |  |  |  |  |
| R32_FLOAT | FLOAT (0x8) | CONFIG1.FORMAT_EXT=EXT_R32F (0xA) [HALTI2] | R32F (0x14) [HALTI2] |  |  |  |  |  |  |
| R32_FIXED | FIXED (0xB) |  |  |  |  |  |  |  |  |
| Z32_FLOAT |  | CONFIG1.FORMAT_EXT=EXT_R32F (0xA) [HALTI2] |  | D24S8 (0x10) |  |  |  |  | DEPTH32F as S8_UINT_Z24_UNORM |
| Z32_FLOAT_S8X24_UINT |  | CONFIG1.FORMAT_EXT=EXT_R32F (0xA) [HALTI2] |  | D24S8 (0x10) |  |  |  |  | DEPTH32F as S8_UINT_Z24_UNORM |
| R16G16_UNORM | UNSIGNED_SHORT (0x3) |  |  |  |  |  |  |  |  |
| R16G16_SNORM | SHORT (0x2) |  |  |  |  |  |  |  |  |
| R16G16_UINT | SHORT_I (0xF) [HALTI2] | CONFIG1.FORMAT_EXT=EXT_G16R16I (0x19) [HALTI2] | G16R16I (0x1B) [HALTI2] |  |  | A8R8G8B8 (0x6) | A8R8G8B8 (0x6) |  |  |
| R16G16_SINT | SHORT_I (0xF) [HALTI2] | CONFIG1.FORMAT_EXT=EXT_G16R16I (0x19) [HALTI2] | G16R16I (0x1B) [HALTI2] |  |  | A8R8G8B8 (0x6) | A8R8G8B8 (0x6) |  |  |
| R16G16_USCALED | UNSIGNED_SHORT (0x3) |  |  |  |  |  |  |  |  |
| R16G16_SSCALED | SHORT (0x2) |  |  |  |  |  |  |  |  |
| R16G16_FLOAT | HALF_FLOAT (0x9) | CONFIG1.FORMAT_EXT=EXT_G16R16F (0x8) [HALTI2] | G16R16F (0x12) [HALTI2] |  |  |  |  |  |  |
| A8B8G8R8_UNORM | UNSIGNED_BYTE (0x1) |  |  |  |  |  |  |  |  |
| R8G8B8A8_UNORM | UNSIGNED_BYTE (0x1) | A8R8G8B8 (0x7) | A8R8G8B8 (0x6) |  | A8R8G8B8 (0x3) | A8R8G8B8 (0x6) | A8R8G8B8 (0x6) | yes |  |
| R8G8B8A8_SNORM | BYTE (0x0) | CONFIG1.FORMAT_EXT=EXT_A8B8G8R8_SNORM (0x11) [HALTI1] |  |  |  |  |  |  |  |
| R8G8B8X8_UNORM |  | X8R8G8B8 (0x8) | X8R8G8B8 (0x5) |  | X8R8G8B8 (0x4) | X8R8G8B8 (0x5) | X8R8G8B8 (0x5) | yes |  |
| R8G8B8X8_SNORM |  | CONFIG1.FORMAT_EXT=EXT_X8B8G8R8_SNORM (0x10) [HALTI1] |  |  |  |  |  |  |  |
| R8G8B8A8_UINT | BYTE_I (0xE) [HALTI2] | CONFIG1.FORMAT_EXT=EXT_A8B8G8R8I (0x17) [HALTI2] | A8B8G8R8I (0x19) [HALTI2] |  |  | A8R8G8B8 (0x6) | A8R8G8B8 (0x6) |  |  |
| R8G8B8A8_SINT | BYTE_I (0xE) [HALTI2] | CONFIG1.FORMAT_EXT=EXT_A8B8G8R8I (0x17) [HALTI2] | A8B8G8R8I (0x19) [HALTI2] |  |  | A8R8G8B8 (0x6) | A8R8G8B8 (0x6) |  |  |
| R8G8B8A8_USCALED | UNSIGNED_BYTE (0x1) |  | A8R8G8B8 (0x6) |  |  |  |  | yes |  |
| R8G8B8A8_SSCALED | BYTE (0x0) |  | A8R8G8B8 (0x6) |  |  |  |  | yes |  |
| B8G8R8A8_UNORM | UNSIGNED_BYTE_BGRA (0xA) [HALTI0] | A8R8G8B8 (0x7) | A8R8G8B8 (0x6) |  | A8R8G8B8 (0x3) | A8R8G8B8 (0x6) | A8R8G8B8 (0x6) |  |  |
| B8G8R8X8_UNORM |  | X8R8G8B8 (0x8) | X8R8G8B8 (0x5) |  | X8R8G8B8 (0x4) | X8R8G8B8 (0x5) | X8R8G8B8 (0x5) |  |  |
| R10G10B10A2_UNORM | UNSIGNED_INT_2_10_10_10_REV (0x7) [HALTI2] | CONFIG1.FORMAT_EXT=EXT_A2B10G10R10 (0xC) [HALTI0] | A2B10G10R10 (0x16) [HALTI0] |  |  | A2R10G10B10 (0x16) | A2R10G10B10 (0x16) |  |  |
| R10G10B10X2_UNORM |  | CONFIG1.FORMAT_EXT=EXT_A2B10G10R10 (0xC) [HALTI0] | A2B10G10R10 (0x16) [HALTI0] |  |  | A2R10G10B10 (0x16) | A2R10G10B10 (0x16) |  |  |
| R10G10B10A2_SNORM | INT_2_10_10_10_REV (0x6) [HALTI2] |  |  |  |  |  |  |  |  |
| R10G10B10A2_UINT |  | CONFIG1.FORMAT_EXT=EXT_A2B10G10R10UI (0x1C) [HALTI2] | A2B10G10R10UI (0x1E) [HALTI2] |  |  |  | A2R10G10B10 (0x16) |  |  |
| R10G10B10A2_USCALED | UNSIGNED_INT_2_10_10_10_REV (0x7) [HALTI2] |  |  |  |  |  |  |  |  |
| R10G10B10A2_SSCALED | INT_2_10_10_10_REV (0x6) [HALTI2] |  |  |  |  |  |  |  |  |
| B10G10R10A2_UNORM | UNSIGNED_INT_10_10_10_2 (0xD) [HALTI2] |  |  |  |  |  |  |  |  |
| B10G10R10A2_SNORM | INT_10_10_10_2 (0xC) [HALTI2] |  |  |  |  |  |  |  |  |
| B10G10R10A2_USCALED | UNSIGNED_INT_10_10_10_2 (0xD) [HALTI2] |  |  |  |  |  |  |  |  |
| B10G10R10A2_SSCALED | INT_10_10_10_2 (0xC) [HALTI2] |  |  |  |  |  |  |  |  |
| X8Z24_UNORM |  | D24X8 (0x11) |  | D24S8 (0x10) | D24X8 (0x6) | D32 (0x17) [HALTI5] | X24S8 (0x17) |  |  |
| S8_UINT_Z24_UNORM |  | D24X8 (0x11) |  | D24S8 (0x10) | D24S8 (0x5) | D32 (0x17) [HALTI5] | X24S8 (0x17) |  |  |
| S8_UINT |  | CONFIG1.FORMAT_EXT=EXT_R8I (0x15) [S8] |  | D24S8 (0x10) [S8] |  | S8 (0x10) | A8 (0x10) |  |  |
| S8X24_UINT |  | CONFIG1.FORMAT_EXT=EXT_D24S8 (0x22) [HALTI2] |  |  |  |  |  |  |  |
| X32_S8X24_UINT |  | CONFIG1.FORMAT_EXT=EXT_D24S8 (0x22) [HALTI2] |  |  |  |  |  |  |  |
| R9G9B9E5_FLOAT |  | E5B9G9R9 (0x1D) [HALTI2] |  |  |  |  |  |  |  |
| R11G11B10_FLOAT |  | CONFIG1.FORMAT_EXT=EXT_B10G11R11F (0x1B) [HALTI2] | B10G11R11F (0x1D) [HALTI2] |  |  |  |  |  |  |
| R16G16B16_UNORM | UNSIGNED_SHORT (0x3) |  |  |  |  |  |  |  |  |
| R16G16B16_SNORM | SHORT (0x2) |  |  |  |  |  |  |  |  |
| R16G16B16_UINT | SHORT_I (0xF) [HALTI2] |  |  |  |  |  |  |  |  |
| R16G16B16_SINT | SHORT_I (0xF) [HALTI2] |  |  |  |  |  |  |  |  |
| R16G16B16_USCALED | UNSIGNED_SHORT (0x3) |  |  |  |  |  |  |  |  |
| R16G16B16_SSCALED | SHORT (0x2) |  |  |  |  |  |  |  |  |
| R16G16B16_FLOAT | HALF_FLOAT (0x9) |  |  |  |  |  |  |  |  |
| R16G16B16A16_UNORM | UNSIGNED_SHORT (0x3) |  |  |  |  |  |  |  |  |
| R16G16B16A16_SNORM | SHORT (0x2) |  |  |  |  |  |  |  |  |
| R16G16B16A16_UINT | SHORT_I (0xF) [HALTI2] | CONFIG1.FORMAT_EXT=EXT_A16B16G16R16I (0x1A) [HALTI2] | A16B16G16R16I (0x1C) [HALTI2] |  |  |  |  |  |  |
| R16G16B16A16_SINT | SHORT_I (0xF) [HALTI2] | CONFIG1.FORMAT_EXT=EXT_A16B16G16R16I (0x1A) [HALTI2] | A16B16G16R16I (0x1C) [HALTI2] |  |  |  |  |  |  |
| R16G16B16A16_USCALED | UNSIGNED_SHORT (0x3) |  |  |  |  |  |  |  |  |
| R16G16B16A16_SSCALED | SHORT (0x2) |  |  |  |  |  |  |  |  |
| R16G16B16A16_FLOAT | HALF_FLOAT (0x9) | CONFIG1.FORMAT_EXT=EXT_A16B16G16R16F (0x9) [HALTI2] | A16B16G16R16F (0x13) [HALTI2] |  |  |  |  |  |  |
| R32G32_UNORM | UNSIGNED_INT (0x5) |  |  |  |  |  |  |  |  |
| R32G32_SNORM | INT (0x4) |  |  |  |  |  |  |  |  |
| R32G32_UINT | FLOAT (0x8) [HALTI2] | CONFIG1.FORMAT_EXT=EXT_G32R32F (0xB) [HALTI2] | G32R32F (0x15) [HALTI2] |  |  |  |  |  |  |
| R32G32_SINT | FLOAT (0x8) [HALTI2] | CONFIG1.FORMAT_EXT=EXT_G32R32F (0xB) [HALTI2] | G32R32F (0x15) [HALTI2] |  |  |  |  |  |  |
| R32G32_USCALED | UNSIGNED_INT (0x5) |  |  |  |  |  |  |  |  |
| R32G32_SSCALED | INT (0x4) |  |  |  |  |  |  |  |  |
| R32G32_FLOAT | FLOAT (0x8) | CONFIG1.FORMAT_EXT=EXT_G32R32F (0xB) [HALTI2] | G32R32F (0x15) [HALTI2] |  |  |  |  |  |  |
| R32G32_FIXED | FIXED (0xB) |  |  |  |  |  |  |  |  |
| R32G32B32_UNORM | UNSIGNED_INT (0x5) |  |  |  |  |  |  |  |  |
| R32G32B32_SNORM | INT (0x4) |  |  |  |  |  |  |  |  |
| R32G32B32_UINT | FLOAT (0x8) [HALTI2] |  |  |  |  |  |  |  |  |
| R32G32B32_SINT | FLOAT (0x8) [HALTI2] |  |  |  |  |  |  |  |  |
| R32G32B32_USCALED | UNSIGNED_INT (0x5) |  |  |  |  |  |  |  |  |
| R32G32B32_SSCALED | INT (0x4) |  |  |  |  |  |  |  |  |
| R32G32B32_FLOAT | FLOAT (0x8) |  |  |  |  |  |  |  |  |
| R32G32B32_FIXED | FIXED (0xB) |  |  |  |  |  |  |  |  |
| R32G32B32A32_UNORM | UNSIGNED_INT (0x5) |  |  |  |  |  |  |  |  |
| R32G32B32A32_SNORM | INT (0x4) |  |  |  |  |  |  |  |  |
| R32G32B32A32_UINT | FLOAT (0x8) [HALTI2] | CONFIG1.FORMAT_EXT=EXT_G32R32I (0x24) [HALTI5] | G32R32F (0x15) [HALF_FLOAT] |  |  |  |  |  | 128BIT as R32G32_UINT |
| R32G32B32A32_SINT | FLOAT (0x8) [HALTI2] | CONFIG1.FORMAT_EXT=EXT_G32R32I (0x24) [HALTI5] | G32R32F (0x15) [HALF_FLOAT] |  |  |  |  |  | 128BIT as R32G32_SINT |
| R32G32B32A32_USCALED | UNSIGNED_INT (0x5) |  |  |  |  |  |  |  |  |
| R32G32B32A32_SSCALED | INT (0x4) |  |  |  |  |  |  |  |  |
| R32G32B32A32_FLOAT | FLOAT (0x8) | CONFIG1.FORMAT_EXT=EXT_G32R32F (0xB) [HALF_FLOAT] | G32R32F (0x15) [HALF_FLOAT] |  |  |  |  |  | 128BIT as R32G32_FLOAT |
| R32G32B32A32_FIXED | FIXED (0xB) |  |  |  |  |  |  |  |  |
| ETC1_RGB8 |  | ETC1 (0x1E) [ETC1_TEXTURE_COMPRESSION] |  |  |  |  |  |  |  |
| DXT1_RGB |  | DXT1 (0x13) [DXT_TEXTURE_COMPRESSION] |  |  |  |  |  |  |  |
| DXT1_RGBA |  | DXT1 (0x13) [DXT_TEXTURE_COMPRESSION] |  |  |  |  |  |  |  |
| DXT3_RGBA |  | DXT2_DXT3 (0x14) [DXT_TEXTURE_COMPRESSION] |  |  |  |  |  |  |  |
| DXT5_RGBA |  | DXT4_DXT5 (0x15) [DXT_TEXTURE_COMPRESSION] |  |  |  |  |  |  |  |
| ETC2_RGB8 |  | CONFIG1.FORMAT_EXT=EXT_NONE (0x0) [HALTI0] |  |  |  |  |  |  |  |
| ETC2_RGB8A1 |  | CONFIG1.FORMAT_EXT=EXT_RGB8_PUNCHTHROUGH_ALPHA1_ETC2 (0x1) [HALTI0] |  |  |  |  |  |  |  |
| ETC2_RGBA8 |  | CONFIG1.FORMAT_EXT=EXT_RGBA8_ETC2_EAC (0x2) [HALTI0] |  |  |  |  |  |  |  |
| ETC2_R11_UNORM |  | CONFIG1.FORMAT_EXT=EXT_R11_EAC (0x3) [HALTI0] |  |  |  |  |  |  |  |
| ETC2_R11_SNORM |  | CONFIG1.FORMAT_EXT=EXT_SIGNED_R11_EAC (0xD) [HALTI1] |  |  |  |  |  |  |  |
| ETC2_RG11_UNORM |  | CONFIG1.FORMAT_EXT=EXT_RG11_EAC (0x4) [HALTI0] |  |  |  |  |  |  |  |
| ETC2_RG11_SNORM |  | CONFIG1.FORMAT_EXT=EXT_SIGNED_RG11_EAC (0x5) [HALTI1] |  |  |  |  |  |  |  |
| ASTC_4x4 |  | ASTC0.ASTC_FORMAT=ASTC_RGBA_4x4 (0x0) [TEXTURE_ASTC] |  |  |  |  |  |  |  |
| ASTC_5x4 |  | ASTC0.ASTC_FORMAT=ASTC_RGBA_5x4 (0x1) [TEXTURE_ASTC] |  |  |  |  |  |  |  |
| ASTC_5x5 |  | ASTC0.ASTC_FORMAT=ASTC_RGBA_5x5 (0x2) [TEXTURE_ASTC] |  |  |  |  |  |  |  |
| ASTC_6x5 |  | ASTC0.ASTC_FORMAT=ASTC_RGBA_6x5 (0x3) [TEXTURE_ASTC] |  |  |  |  |  |  |  |
| ASTC_6x6 |  | ASTC0.ASTC_FORMAT=ASTC_RGBA_6x6 (0x4) [TEXTURE_ASTC] |  |  |  |  |  |  |  |
| ASTC_8x5 |  | ASTC0.ASTC_FORMAT=ASTC_RGBA_8x5 (0x5) [TEXTURE_ASTC] |  |  |  |  |  |  |  |
| ASTC_8x6 |  | ASTC0.ASTC_FORMAT=ASTC_RGBA_8x6 (0x6) [TEXTURE_ASTC] |  |  |  |  |  |  |  |
| ASTC_8x8 |  | ASTC0.ASTC_FORMAT=ASTC_RGBA_8x8 (0x7) [TEXTURE_ASTC] |  |  |  |  |  |  |  |
| ASTC_10x5 |  | ASTC0.ASTC_FORMAT=ASTC_RGBA_10x5 (0x8) [TEXTURE_ASTC] |  |  |  |  |  |  |  |
| ASTC_10x6 |  | ASTC0.ASTC_FORMAT=ASTC_RGBA_10x6 (0x9) [TEXTURE_ASTC] |  |  |  |  |  |  |  |
| ASTC_10x8 |  | ASTC0.ASTC_FORMAT=ASTC_RGBA_10x8 (0xA) [TEXTURE_ASTC] |  |  |  |  |  |  |  |
| ASTC_10x10 |  | ASTC0.ASTC_FORMAT=ASTC_RGBA_10x10 (0xB) [TEXTURE_ASTC] |  |  |  |  |  |  |  |
| ASTC_12x10 |  | ASTC0.ASTC_FORMAT=ASTC_RGBA_12x10 (0xC) [TEXTURE_ASTC] |  |  |  |  |  |  |  |
| ASTC_12x12 |  | ASTC0.ASTC_FORMAT=ASTC_RGBA_12x12 (0xD) [TEXTURE_ASTC] |  |  |  |  |  |  |  |
| YUYV |  | YUY2 (0xE) | YUY2 (0x7) |  |  |  |  |  |  |
| UYVY |  | UYVY (0xF) |  |  |  |  |  |  |  |
| NV12 |  | YUY2 (0xE) [YUV420_TILER] |  |  |  |  |  |  |  |
