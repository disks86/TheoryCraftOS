# Qualcomm Adreno A3xx: format tables

Companion to [AdrenoA3xx.md](AdrenoA3xx.md). One row per API format that A3xx supports in at least one unit. Columns:

- Vertex: the `a3xx_vtx_fmt` value for VFD_DECODE_INSTR.FORMAT (vertex fetch). `-` means the format cannot be fetched as a vertex
  attribute.
- Texture: the `a3xx_tex_fmt` value for A3XX_TEX_CONST dword 0 FMT. `-` means it cannot be sampled.
- Render target: the `a3xx_color_fmt` value for RB_MRT[n].BUF_INFO.COLOR_FORMAT, RB_COPY_DEST_INFO.FORMAT and
  SP_FS_IMAGE_OUTPUT[n].MRTFORMAT. `-` means it cannot be rendered to or resolved into.
- Swap: the `a3xx_color_swap` value used with the same format in VFD_DECODE_INSTR.SWAP, RB_MRT[n].BUF_INFO.COLOR_SWAP and
  RB_COPY_DEST_INFO.SWAP.
  Texture sampling expresses the swap through the descriptor swizzle instead (see the main document, section 11).

The texture format names the memory layout. The API meaning of a component (luminance, alpha, intensity, BGR order) is
given by the texture swizzle: compose the format's own channel mapping with the view swizzle and write the result into SWIZ_X..W
(values X=0, Y=1, Z=2, W=3, ZERO=4, ONE=5).

| Group | API format | Vertex | Texture | Render target | Swap |
|---|---|---|---|---|---|
| 8-bit | R8_UNORM | VFMT_8_UNORM (44) | TFMT_8_UNORM (48) | RB_R8_UNORM (21) | WZYX (0) |
| 8-bit | R8_SRGB | - | TFMT_8_UNORM (48) | RB_R8_UNORM (21) | WZYX (0) |
| 8-bit | R8_SNORM | VFMT_8_SNORM (52) | TFMT_8_SNORM (52) | - | WZYX (0) |
| 8-bit | R8_UINT | VFMT_8_UINT (40) | TFMT_8_UINT (56) | - | WZYX (0) |
| 8-bit | R8_SINT | VFMT_8_SINT (48) | TFMT_8_SINT (60) | - | WZYX (0) |
| 8-bit | R8_USCALED | VFMT_8_UINT (40) | - | - | WZYX (0) |
| 8-bit | R8_SSCALED | VFMT_8_SINT (48) | - | - | WZYX (0) |
| 8-bit | A8_UNORM | - | TFMT_8_UNORM (48) | RB_A8_UNORM (20) | WZYX (0) |
| 8-bit | L8_UNORM | - | TFMT_8_UNORM (48) | RB_R8_UNORM (21) | WZYX (0) |
| 8-bit | I8_UNORM | - | TFMT_8_UNORM (48) | - | WZYX (0) |
| 8-bit | A8_UINT | - | TFMT_8_UINT (56) | - | WZYX (0) |
| 8-bit | A8_SINT | - | TFMT_8_SINT (60) | - | WZYX (0) |
| 8-bit | L8_UINT | - | TFMT_8_UINT (56) | - | WZYX (0) |
| 8-bit | L8_SINT | - | TFMT_8_SINT (60) | - | WZYX (0) |
| 8-bit | I8_UINT | - | TFMT_8_UINT (56) | - | WZYX (0) |
| 8-bit | I8_SINT | - | TFMT_8_SINT (60) | - | WZYX (0) |
| 8-bit | S8_UINT | - | TFMT_8_UINT (56) | RB_R8_UNORM (21) | WZYX (0) |
| 16-bit | R16_UNORM | VFMT_16_UNORM (28) | TFMT_16_UNORM (76) | - | WZYX (0) |
| 16-bit | R16_SNORM | VFMT_16_SNORM (24) | TFMT_16_SNORM (80) | - | WZYX (0) |
| 16-bit | R16_UINT | VFMT_16_UINT (20) | TFMT_16_UINT (68) | RB_R16_UINT (44) | WZYX (0) |
| 16-bit | R16_SINT | VFMT_16_SINT (16) | TFMT_16_SINT (72) | RB_R16_SINT (40) | WZYX (0) |
| 16-bit | R16_USCALED | VFMT_16_UINT (20) | - | - | WZYX (0) |
| 16-bit | R16_SSCALED | VFMT_16_SINT (16) | - | - | WZYX (0) |
| 16-bit | R16_FLOAT | VFMT_16_FLOAT (4) | TFMT_16_FLOAT (64) | RB_R16_FLOAT (24) | WZYX (0) |
| 16-bit | A16_UNORM | - | TFMT_16_UNORM (76) | - | WZYX (0) |
| 16-bit | A16_SNORM | - | TFMT_16_SNORM (80) | - | WZYX (0) |
| 16-bit | A16_UINT | - | TFMT_16_UINT (68) | - | WZYX (0) |
| 16-bit | A16_SINT | - | TFMT_16_SINT (72) | - | WZYX (0) |
| 16-bit | A16_FLOAT | - | TFMT_16_FLOAT (64) | - | WZYX (0) |
| 16-bit | L16_UNORM | - | TFMT_16_UNORM (76) | - | WZYX (0) |
| 16-bit | L16_SNORM | - | TFMT_16_SNORM (80) | - | WZYX (0) |
| 16-bit | L16_UINT | - | TFMT_16_UINT (68) | - | WZYX (0) |
| 16-bit | L16_SINT | - | TFMT_16_SINT (72) | - | WZYX (0) |
| 16-bit | L16_FLOAT | - | TFMT_16_FLOAT (64) | - | WZYX (0) |
| 16-bit | I16_UNORM | - | TFMT_16_UNORM (76) | - | WZYX (0) |
| 16-bit | I16_SNORM | - | TFMT_16_SNORM (80) | - | WZYX (0) |
| 16-bit | I16_UINT | - | TFMT_16_UINT (68) | - | WZYX (0) |
| 16-bit | I16_SINT | - | TFMT_16_SINT (72) | - | WZYX (0) |
| 16-bit | I16_FLOAT | - | TFMT_16_FLOAT (64) | - | WZYX (0) |
| 16-bit | R8G8_UNORM | VFMT_8_8_UNORM (45) | TFMT_8_8_UNORM (49) | RB_R8G8_UNORM (12) | WZYX (0) |
| 16-bit | R8G8_SRGB | - | TFMT_8_8_UNORM (49) | RB_R8G8_UNORM (12) | WZYX (0) |
| 16-bit | R8G8_SNORM | VFMT_8_8_SNORM (53) | TFMT_8_8_SNORM (53) | RB_R8G8_SNORM (13) | WZYX (0) |
| 16-bit | R8G8_UINT | VFMT_8_8_UINT (41) | TFMT_8_8_UINT (57) | RB_R8G8_UINT (14) | WZYX (0) |
| 16-bit | R8G8_SINT | VFMT_8_8_SINT (49) | TFMT_8_8_SINT (61) | RB_R8G8_SINT (15) | WZYX (0) |
| 16-bit | R8G8_USCALED | VFMT_8_8_UINT (41) | - | - | WZYX (0) |
| 16-bit | R8G8_SSCALED | VFMT_8_8_SINT (49) | - | - | WZYX (0) |
| 16-bit | L8A8_UNORM | - | TFMT_8_8_UNORM (49) | - | WZYX (0) |
| 16-bit | L8A8_UINT | - | TFMT_8_8_UINT (57) | - | WZYX (0) |
| 16-bit | L8A8_SINT | - | TFMT_8_8_SINT (61) | - | WZYX (0) |
| 16-bit | Z16_UNORM | - | TFMT_Z16_UNORM (9) | RB_R8G8_UNORM (12) | WZYX (0) |
| 16-bit | B5G6R5_UNORM | - | TFMT_5_6_5_UNORM (4) | RB_R5G6B5_UNORM (0) | WXYZ (1) |
| 16-bit | B5G5R5A1_UNORM | - | TFMT_5_5_5_1_UNORM (5) | RB_R5G5B5A1_UNORM (1) | WXYZ (1) |
| 16-bit | B5G5R5X1_UNORM | - | TFMT_5_5_5_1_UNORM (5) | RB_R5G5B5A1_UNORM (1) | WXYZ (1) |
| 16-bit | B4G4R4A4_UNORM | - | TFMT_4_4_4_4_UNORM (7) | RB_R4G4B4A4_UNORM (3) | WXYZ (1) |
| 24-bit | R8G8B8_UNORM | VFMT_8_8_8_UNORM (46) | - | - | WZYX (0) |
| 24-bit | R8G8B8_SNORM | VFMT_8_8_8_SNORM (54) | - | - | WZYX (0) |
| 24-bit | R8G8B8_UINT | VFMT_8_8_8_UINT (42) | - | - | WZYX (0) |
| 24-bit | R8G8B8_SINT | VFMT_8_8_8_SINT (50) | - | - | WZYX (0) |
| 24-bit | R8G8B8_USCALED | VFMT_8_8_8_UINT (42) | - | - | WZYX (0) |
| 24-bit | R8G8B8_SSCALED | VFMT_8_8_8_SINT (50) | - | - | WZYX (0) |
| 32-bit | R32_UINT | VFMT_32_UINT (32) | TFMT_32_UINT (88) | RB_R32_UINT (56) | WZYX (0) |
| 32-bit | R32_SINT | VFMT_32_SINT (36) | TFMT_32_SINT (92) | RB_R32_SINT (52) | WZYX (0) |
| 32-bit | R32_USCALED | VFMT_32_UINT (32) | - | - | WZYX (0) |
| 32-bit | R32_SSCALED | VFMT_32_SINT (36) | - | - | WZYX (0) |
| 32-bit | R32_FLOAT | VFMT_32_FLOAT (0) | TFMT_32_FLOAT (84) | RB_R32_FLOAT (48) | WZYX (0) |
| 32-bit | R32_FIXED | VFMT_32_FIXED (8) | - | - | WZYX (0) |
| 32-bit | A32_UINT | - | TFMT_32_UINT (88) | - | WZYX (0) |
| 32-bit | A32_SINT | - | TFMT_32_SINT (92) | - | WZYX (0) |
| 32-bit | A32_FLOAT | - | TFMT_32_FLOAT (84) | - | WZYX (0) |
| 32-bit | L32_UINT | - | TFMT_32_UINT (88) | - | WZYX (0) |
| 32-bit | L32_SINT | - | TFMT_32_SINT (92) | - | WZYX (0) |
| 32-bit | L32_FLOAT | - | TFMT_32_FLOAT (84) | - | WZYX (0) |
| 32-bit | I32_UINT | - | TFMT_32_UINT (88) | - | WZYX (0) |
| 32-bit | I32_SINT | - | TFMT_32_SINT (92) | - | WZYX (0) |
| 32-bit | I32_FLOAT | - | TFMT_32_FLOAT (84) | - | WZYX (0) |
| 32-bit | R16G16_UNORM | VFMT_16_16_UNORM (29) | TFMT_16_16_UNORM (77) | - | WZYX (0) |
| 32-bit | R16G16_SNORM | VFMT_16_16_SNORM (25) | TFMT_16_16_SNORM (81) | - | WZYX (0) |
| 32-bit | R16G16_UINT | VFMT_16_16_UINT (21) | TFMT_16_16_UINT (69) | RB_R16G16_UINT (45) | WZYX (0) |
| 32-bit | R16G16_SINT | VFMT_16_16_SINT (17) | TFMT_16_16_SINT (73) | RB_R16G16_SINT (41) | WZYX (0) |
| 32-bit | R16G16_USCALED | VFMT_16_16_UINT (21) | - | - | WZYX (0) |
| 32-bit | R16G16_SSCALED | VFMT_16_16_SINT (17) | - | - | WZYX (0) |
| 32-bit | R16G16_FLOAT | VFMT_16_16_FLOAT (5) | TFMT_16_16_FLOAT (65) | RB_R16G16_FLOAT (25) | WZYX (0) |
| 32-bit | L16A16_UNORM | - | TFMT_16_16_UNORM (77) | - | WZYX (0) |
| 32-bit | L16A16_SNORM | - | TFMT_16_16_SNORM (81) | - | WZYX (0) |
| 32-bit | L16A16_UINT | - | TFMT_16_16_UINT (69) | - | WZYX (0) |
| 32-bit | L16A16_SINT | - | TFMT_16_16_SINT (73) | - | WZYX (0) |
| 32-bit | L16A16_FLOAT | - | TFMT_16_16_FLOAT (65) | - | WZYX (0) |
| 32-bit | R8G8B8A8_UNORM | VFMT_8_8_8_8_UNORM (47) | TFMT_8_8_8_8_UNORM (51) | RB_R8G8B8A8_UNORM (8) | WZYX (0) |
| 32-bit | R8G8B8X8_UNORM | - | TFMT_8_8_8_8_UNORM (51) | RB_R8G8B8A8_UNORM (8) | WZYX (0) |
| 32-bit | R8G8B8A8_SRGB | - | TFMT_8_8_8_8_UNORM (51) | RB_R8G8B8A8_UNORM (8) | WZYX (0) |
| 32-bit | R8G8B8X8_SRGB | - | TFMT_8_8_8_8_UNORM (51) | RB_R8G8B8A8_UNORM (8) | WZYX (0) |
| 32-bit | R8G8B8A8_SNORM | VFMT_8_8_8_8_SNORM (55) | TFMT_8_8_8_8_SNORM (55) | RB_R8G8B8A8_SNORM (9) | WZYX (0) |
| 32-bit | R8G8B8A8_UINT | VFMT_8_8_8_8_UINT (43) | TFMT_8_8_8_8_UINT (59) | RB_R8G8B8A8_UINT (10) | WZYX (0) |
| 32-bit | R8G8B8A8_SINT | VFMT_8_8_8_8_SINT (51) | TFMT_8_8_8_8_SINT (63) | RB_R8G8B8A8_SINT (11) | WZYX (0) |
| 32-bit | R8G8B8A8_USCALED | VFMT_8_8_8_8_UINT (43) | - | - | WZYX (0) |
| 32-bit | R8G8B8A8_SSCALED | VFMT_8_8_8_8_SINT (51) | - | - | WZYX (0) |
| 32-bit | B8G8R8A8_UNORM | VFMT_8_8_8_8_UNORM (47) | TFMT_8_8_8_8_UNORM (51) | RB_R8G8B8A8_UNORM (8) | WXYZ (1) |
| 32-bit | B8G8R8X8_UNORM | - | TFMT_8_8_8_8_UNORM (51) | RB_R8G8B8A8_UNORM (8) | WXYZ (1) |
| 32-bit | B8G8R8A8_SRGB | VFMT_8_8_8_8_UNORM (47) | TFMT_8_8_8_8_UNORM (51) | RB_R8G8B8A8_UNORM (8) | WXYZ (1) |
| 32-bit | B8G8R8X8_SRGB | - | TFMT_8_8_8_8_UNORM (51) | RB_R8G8B8A8_UNORM (8) | WXYZ (1) |
| 32-bit | A8B8G8R8_UNORM | VFMT_8_8_8_8_UNORM (47) | TFMT_8_8_8_8_UNORM (51) | RB_R8G8B8A8_UNORM (8) | XYZW (3) |
| 32-bit | X8B8G8R8_UNORM | - | TFMT_8_8_8_8_UNORM (51) | RB_R8G8B8A8_UNORM (8) | XYZW (3) |
| 32-bit | A8B8G8R8_SRGB | - | TFMT_8_8_8_8_UNORM (51) | RB_R8G8B8A8_UNORM (8) | XYZW (3) |
| 32-bit | X8B8G8R8_SRGB | - | TFMT_8_8_8_8_UNORM (51) | RB_R8G8B8A8_UNORM (8) | XYZW (3) |
| 32-bit | A8R8G8B8_UNORM | VFMT_8_8_8_8_UNORM (47) | TFMT_8_8_8_8_UNORM (51) | RB_R8G8B8A8_UNORM (8) | ZYXW (2) |
| 32-bit | X8R8G8B8_UNORM | - | TFMT_8_8_8_8_UNORM (51) | RB_R8G8B8A8_UNORM (8) | ZYXW (2) |
| 32-bit | A8R8G8B8_SRGB | - | TFMT_8_8_8_8_UNORM (51) | RB_R8G8B8A8_UNORM (8) | ZYXW (2) |
| 32-bit | X8R8G8B8_SRGB | - | TFMT_8_8_8_8_UNORM (51) | RB_R8G8B8A8_UNORM (8) | ZYXW (2) |
| 32-bit | R10G10B10A2_UNORM | VFMT_10_10_10_2_UNORM (57) | TFMT_10_10_10_2_UNORM (41) | RB_R10G10B10A2_UNORM (16) | WZYX (0) |
| 32-bit | B10G10R10A2_UNORM | VFMT_10_10_10_2_UNORM (57) | TFMT_10_10_10_2_UNORM (41) | RB_R10G10B10A2_UNORM (16) | WXYZ (1) |
| 32-bit | B10G10R10X2_UNORM | - | TFMT_10_10_10_2_UNORM (41) | RB_R10G10B10A2_UNORM (16) | WXYZ (1) |
| 32-bit | R10G10B10A2_SNORM | VFMT_10_10_10_2_SNORM (59) | - | - | WZYX (0) |
| 32-bit | B10G10R10A2_SNORM | VFMT_10_10_10_2_SNORM (59) | - | - | WXYZ (1) |
| 32-bit | R10G10B10A2_UINT | VFMT_10_10_10_2_UINT (56) | TFMT_10_10_10_2_UINT (97) | - | WZYX (0) |
| 32-bit | B10G10R10A2_UINT | VFMT_10_10_10_2_UINT (56) | - | - | WXYZ (1) |
| 32-bit | R10G10B10A2_USCALED | VFMT_10_10_10_2_UINT (56) | - | - | WZYX (0) |
| 32-bit | B10G10R10A2_USCALED | VFMT_10_10_10_2_UINT (56) | - | - | WXYZ (1) |
| 32-bit | R10G10B10A2_SSCALED | VFMT_10_10_10_2_SINT (58) | - | - | WZYX (0) |
| 32-bit | B10G10R10A2_SSCALED | VFMT_10_10_10_2_SINT (58) | - | - | WXYZ (1) |
| 32-bit | R11G11B10_FLOAT | - | TFMT_11_11_10_FLOAT (43) | RB_R11G11B10_FLOAT (28) | WZYX (0) |
| 32-bit | R9G9B9E5_FLOAT | - | TFMT_9_9_9_E5_FLOAT (42) | - | WZYX (0) |
| 32-bit | Z24X8_UNORM | - | TFMT_X8Z24_UNORM (10) | RB_R8G8B8A8_UNORM (8) | WZYX (0) |
| 32-bit | Z24_UNORM_S8_UINT | - | TFMT_X8Z24_UNORM (10) | RB_R8G8B8A8_UNORM (8) | WZYX (0) |
| 32-bit | Z32_FLOAT | - | TFMT_Z32_FLOAT (11) | RB_R8G8B8A8_UNORM (8) | WZYX (0) |
| 32-bit | Z32_FLOAT_S8X24_UINT | - | TFMT_Z32_FLOAT (11) | RB_R8G8B8A8_UNORM (8) | WZYX (0) |
| 48-bit | R16G16B16_UNORM | VFMT_16_16_16_UNORM (30) | - | - | WZYX (0) |
| 48-bit | R16G16B16_SNORM | VFMT_16_16_16_SNORM (26) | - | - | WZYX (0) |
| 48-bit | R16G16B16_UINT | VFMT_16_16_16_UINT (22) | - | - | WZYX (0) |
| 48-bit | R16G16B16_SINT | VFMT_16_16_16_SINT (18) | - | - | WZYX (0) |
| 48-bit | R16G16B16_USCALED | VFMT_16_16_16_UINT (22) | - | - | WZYX (0) |
| 48-bit | R16G16B16_SSCALED | VFMT_16_16_16_SINT (18) | - | - | WZYX (0) |
| 48-bit | R16G16B16_FLOAT | VFMT_16_16_16_FLOAT (6) | - | - | WZYX (0) |
| 64-bit | R16G16B16A16_UNORM | VFMT_16_16_16_16_UNORM (31) | TFMT_16_16_16_16_UNORM (79) | - | WZYX (0) |
| 64-bit | R16G16B16A16_SNORM | VFMT_16_16_16_16_SNORM (27) | TFMT_16_16_16_16_SNORM (83) | - | WZYX (0) |
| 64-bit | R16G16B16A16_UINT | VFMT_16_16_16_16_UINT (23) | TFMT_16_16_16_16_UINT (71) | RB_R16G16B16A16_UINT (47) | WZYX (0) |
| 64-bit | R16G16B16X16_UINT | - | TFMT_16_16_16_16_UINT (71) | RB_R16G16B16A16_UINT (47) | WZYX (0) |
| 64-bit | R16G16B16A16_SINT | VFMT_16_16_16_16_SINT (19) | TFMT_16_16_16_16_SINT (75) | RB_R16G16B16A16_SINT (43) | WZYX (0) |
| 64-bit | R16G16B16X16_SINT | - | TFMT_16_16_16_16_SINT (75) | RB_R16G16B16A16_SINT (43) | WZYX (0) |
| 64-bit | R16G16B16A16_USCALED | VFMT_16_16_16_16_UINT (23) | - | - | WZYX (0) |
| 64-bit | R16G16B16A16_SSCALED | VFMT_16_16_16_16_SINT (19) | - | - | WZYX (0) |
| 64-bit | R16G16B16A16_FLOAT | VFMT_16_16_16_16_FLOAT (7) | TFMT_16_16_16_16_FLOAT (67) | RB_R16G16B16A16_FLOAT (27) | WZYX (0) |
| 64-bit | R16G16B16X16_FLOAT | - | TFMT_16_16_16_16_FLOAT (67) | RB_R16G16B16A16_FLOAT (27) | WZYX (0) |
| 64-bit | R32G32_UINT | VFMT_32_32_UINT (33) | TFMT_32_32_UINT (89) | RB_R32G32_UINT (57) | WZYX (0) |
| 64-bit | R32G32_SINT | VFMT_32_32_SINT (37) | TFMT_32_32_SINT (93) | RB_R32G32_SINT (53) | WZYX (0) |
| 64-bit | R32G32_USCALED | VFMT_32_32_UINT (33) | - | - | WZYX (0) |
| 64-bit | R32G32_SSCALED | VFMT_32_32_SINT (37) | - | - | WZYX (0) |
| 64-bit | R32G32_FLOAT | VFMT_32_32_FLOAT (1) | TFMT_32_32_FLOAT (85) | RB_R32G32_FLOAT (49) | WZYX (0) |
| 64-bit | R32G32_FIXED | VFMT_32_32_FIXED (9) | - | - | WZYX (0) |
| 64-bit | L32A32_UINT | - | TFMT_32_32_UINT (89) | - | WZYX (0) |
| 64-bit | L32A32_SINT | - | TFMT_32_32_SINT (93) | - | WZYX (0) |
| 64-bit | L32A32_FLOAT | - | TFMT_32_32_FLOAT (85) | - | WZYX (0) |
| 96-bit | R32G32B32_UINT | VFMT_32_32_32_UINT (34) | - | - | WZYX (0) |
| 96-bit | R32G32B32_SINT | VFMT_32_32_32_SINT (38) | - | - | WZYX (0) |
| 96-bit | R32G32B32_USCALED | VFMT_32_32_32_UINT (34) | - | - | WZYX (0) |
| 96-bit | R32G32B32_SSCALED | VFMT_32_32_32_SINT (38) | - | - | WZYX (0) |
| 96-bit | R32G32B32_FLOAT | VFMT_32_32_32_FLOAT (2) | - | - | WZYX (0) |
| 96-bit | R32G32B32_FIXED | VFMT_32_32_32_FIXED (10) | - | - | WZYX (0) |
| 128-bit | R32G32B32A32_UINT | VFMT_32_32_32_32_UINT (35) | TFMT_32_32_32_32_UINT (91) | RB_R32G32B32A32_UINT (59) | WZYX (0) |
| 128-bit | R32G32B32X32_UINT | - | TFMT_32_32_32_32_UINT (91) | RB_R32G32B32A32_UINT (59) | WZYX (0) |
| 128-bit | R32G32B32A32_SINT | VFMT_32_32_32_32_SINT (39) | TFMT_32_32_32_32_SINT (95) | RB_R32G32B32A32_SINT (55) | WZYX (0) |
| 128-bit | R32G32B32X32_SINT | - | TFMT_32_32_32_32_SINT (95) | RB_R32G32B32A32_SINT (55) | WZYX (0) |
| 128-bit | R32G32B32A32_USCALED | VFMT_32_32_32_32_UINT (35) | - | - | WZYX (0) |
| 128-bit | R32G32B32A32_SSCALED | VFMT_32_32_32_32_SINT (39) | - | - | WZYX (0) |
| 128-bit | R32G32B32A32_FLOAT | VFMT_32_32_32_32_FLOAT (3) | TFMT_32_32_32_32_FLOAT (87) | RB_R32G32B32A32_FLOAT (51) | WZYX (0) |
| 128-bit | R32G32B32X32_FLOAT | - | TFMT_32_32_32_32_FLOAT (87) | RB_R32G32B32A32_FLOAT (51) | WZYX (0) |
| 128-bit | R32G32B32A32_FIXED | VFMT_32_32_32_32_FIXED (11) | - | - | WZYX (0) |
| compressed | ETC1_RGB8 | - | TFMT_ETC1 (34) | - | WZYX (0) |
| compressed | ETC2_RGB8 | - | TFMT_ETC2_RGB8 (118) | - | WZYX (0) |
| compressed | ETC2_SRGB8 | - | TFMT_ETC2_RGB8 (118) | - | WZYX (0) |
| compressed | ETC2_RGB8A1 | - | TFMT_ETC2_RGB8A1 (117) | - | WZYX (0) |
| compressed | ETC2_SRGB8A1 | - | TFMT_ETC2_RGB8A1 (117) | - | WZYX (0) |
| compressed | ETC2_RGBA8 | - | TFMT_ETC2_RGBA8 (116) | - | WZYX (0) |
| compressed | ETC2_SRGBA8 | - | TFMT_ETC2_RGBA8 (116) | - | WZYX (0) |
| compressed | ETC2_R11_UNORM | - | TFMT_ETC2_R11_UNORM (115) | - | WZYX (0) |
| compressed | ETC2_R11_SNORM | - | TFMT_ETC2_R11_SNORM (114) | - | WZYX (0) |
| compressed | ETC2_RG11_UNORM | - | TFMT_ETC2_RG11_UNORM (113) | - | WZYX (0) |
| compressed | ETC2_RG11_SNORM | - | TFMT_ETC2_RG11_SNORM (112) | - | WZYX (0) |
| compressed | DXT1_RGB | - | TFMT_DXT1 (36) | - | WZYX (0) |
| compressed | DXT1_SRGB | - | TFMT_DXT1 (36) | - | WZYX (0) |
| compressed | DXT1_RGBA | - | TFMT_DXT1 (36) | - | WZYX (0) |
| compressed | DXT1_SRGBA | - | TFMT_DXT1 (36) | - | WZYX (0) |
| compressed | DXT3_RGBA | - | TFMT_DXT3 (37) | - | WZYX (0) |
| compressed | DXT3_SRGBA | - | TFMT_DXT3 (37) | - | WZYX (0) |
| compressed | DXT5_RGBA | - | TFMT_DXT5 (38) | - | WZYX (0) |
| compressed | DXT5_SRGBA | - | TFMT_DXT5 (38) | - | WZYX (0) |
| compressed | ATC_RGB | - | TFMT_ATC_RGB (32) | - | WZYX (0) |
| compressed | ATC_RGBA_EXPLICIT | - | TFMT_ATC_RGBA_EXPLICIT (33) | - | WZYX (0) |
| compressed | ATC_RGBA_INTERPOLATED | - | TFMT_ATC_RGBA_INTERPOLATED (35) | - | WZYX (0) |

## Fragment shader output format

SP_FS_IMAGE_OUTPUT[n].MRTFORMAT takes the render-target format of the attachment with these exceptions: every sRGB format and
R16_FLOAT, R16G16_FLOAT and R11G11B10_FLOAT use RB_R16G16B16A16_FLOAT (the reason is not documented; the blob driver does the same), and
L8_UNORM uses RB_R8G8B8A8_UNORM.

## Depth formats (RB_DEPTH_INFO.DEPTH_FORMAT, adreno_rb_depth_format)

| API format | Depth format | GMEM restore view |
|---|---|---|
| Z16_UNORM | DEPTHX_16 (0) | R8G8_UNORM |
| Z24X8_UNORM, Z24_UNORM_S8_UINT, X8Z24_UNORM, S8_UINT_Z24_UNORM | DEPTHX_24_8 (1) | R8G8B8A8_UNORM (Z24 forms) |
| Z32_FLOAT, Z32_FLOAT_S8X24_UINT | DEPTHX_32 (2) | restored with a depth-writing shader |
| S8_UINT (separate stencil) | RB_STENCIL_INFO | R8_UNORM |
