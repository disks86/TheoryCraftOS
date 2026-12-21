# Qualcomm Adreno A4xx format table

Companion to [AdrenoA4xx.md](AdrenoA4xx.md). For each API format, the hardware codes the A4xx units take:
the vertex fetch format (`VFD_DECODE_INSTR.FORMAT`), the texture format (`TEX_CONST_0.FMT`, also the image/SSBO
format), the render target format (`RB_MRT_BUF_INFO.COLOR_FORMAT` and `RB_COPY_DEST_INFO.FORMAT`) and the component
swap (`COLOR_SWAP` / `SWAP` fields). Generated from the format table of Mesa's A4xx driver (3a97c266); numeric
values come from the register database. "-" means the unit cannot use the format.

Rules that are not in the table:

- sRGB formats use the UNORM code with the SRGB bit set: `TEX_CONST_0.SRGB` for sampling, `RB_MRT_BUF_INFO.COLOR_SRGB`
  for rendering. ASTC sRGB needs the A420 workaround described in the main document.
- Depth formats are separate: Z16 is DEPTH4_16 (1); Z24X8, Z24S8, X8Z24 and S8Z24 are DEPTH4_24_8 (2); Z32F and
  Z32F_S8X24 are DEPTH4_32 (3). Z32F_S8X24 stores stencil in a separate 8-bit surface (`RB_STENCIL_INFO`).
- Pure integer vertex formats set `VFD_DECODE_INSTR.INT`. USCALED/SSCALED formats use the same integer fetch code without
  INT; that the fetcher then converts the value to float is implied by this use (unverified).
- Swap codes: WZYX (0) is the natural order of R-first formats (R8G8B8A8). WXYZ (1) serves B8G8R8A8 and B5G6R5,
  ZYXW (2) serves A8R8G8B8, XYZW (3) serves A8B8G8R8, each with the same R8G8B8A8 / 8_8_8_8 code.
- Depth/stencil surfaces are sampled through ordinary texture codes (Z24 variants as X8Z24_UNORM, Z32F as 32_FLOAT).

| Group | API format | Vertex fetch | Texture | Render target | Swap |
|---|---|---|---|---|---|
| 8-bit | R8_UNORM | VFMT4_8_UNORM (44) | TFMT4_8_UNORM (4) | RB4_R8_UNORM (2) | WZYX (0) |
| 8-bit | R8_SRGB | - | TFMT4_8_UNORM (4) | RB4_R8_UNORM (2) | WZYX (0) |
| 8-bit | R8_SNORM | VFMT4_8_SNORM (52) | TFMT4_8_SNORM (5) | RB4_R8_SNORM (3) | WZYX (0) |
| 8-bit | R8_UINT | VFMT4_8_UINT (40) | TFMT4_8_UINT (6) | RB4_R8_UINT (4) | WZYX (0) |
| 8-bit | R8_SINT | VFMT4_8_SINT (48) | TFMT4_8_SINT (7) | RB4_R8_SINT (5) | WZYX (0) |
| 8-bit | R8_USCALED | VFMT4_8_UINT (40) | - | - | WZYX (0) |
| 8-bit | R8_SSCALED | VFMT4_8_SINT (48) | - | - | WZYX (0) |
| 8-bit | A8_UNORM | - | TFMT4_8_UNORM (4) | RB4_A8_UNORM (1) | WZYX (0) |
| 8-bit | L8_UNORM | - | TFMT4_8_UNORM (4) | RB4_R8_UNORM (2) | WZYX (0) |
| 8-bit | L8_SNORM | - | TFMT4_8_SNORM (5) | RB4_R8_SNORM (3) | WZYX (0) |
| 8-bit | I8_UNORM | - | TFMT4_8_UNORM (4) | - | WZYX (0) |
| 8-bit | I8_SNORM | - | TFMT4_8_SNORM (5) | - | WZYX (0) |
| 8-bit | A8_UINT | - | TFMT4_8_UINT (6) | - | WZYX (0) |
| 8-bit | A8_SINT | - | TFMT4_8_SINT (7) | - | WZYX (0) |
| 8-bit | L8_UINT | - | TFMT4_8_UINT (6) | - | WZYX (0) |
| 8-bit | L8_SINT | - | TFMT4_8_SINT (7) | - | WZYX (0) |
| 8-bit | I8_UINT | - | TFMT4_8_UINT (6) | - | WZYX (0) |
| 8-bit | I8_SINT | - | TFMT4_8_SINT (7) | - | WZYX (0) |
| 8-bit | S8_UINT | - | TFMT4_8_UINT (6) | RB4_R8_UNORM (2) | WZYX (0) |
| 16-bit | R16_UNORM | VFMT4_16_UNORM (28) | TFMT4_16_UNORM (18) | RB4_R16_UNORM (19) | WZYX (0) |
| 16-bit | R16_SNORM | VFMT4_16_SNORM (24) | TFMT4_16_SNORM (19) | RB4_R16_SNORM (20) | WZYX (0) |
| 16-bit | R16_UINT | VFMT4_16_UINT (20) | TFMT4_16_UINT (21) | RB4_R16_UINT (22) | WZYX (0) |
| 16-bit | R16_SINT | VFMT4_16_SINT (16) | TFMT4_16_SINT (22) | RB4_R16_SINT (23) | WZYX (0) |
| 16-bit | R16_USCALED | VFMT4_16_UINT (20) | - | - | WZYX (0) |
| 16-bit | R16_SSCALED | VFMT4_16_SINT (16) | - | - | WZYX (0) |
| 16-bit | R16_FLOAT | VFMT4_16_FLOAT (5) | TFMT4_16_FLOAT (20) | RB4_R16_FLOAT (21) | WZYX (0) |
| 16-bit | A16_UNORM | - | TFMT4_16_UNORM (18) | - | WZYX (0) |
| 16-bit | A16_SNORM | - | TFMT4_16_SNORM (19) | - | WZYX (0) |
| 16-bit | A16_UINT | - | TFMT4_16_UINT (21) | - | WZYX (0) |
| 16-bit | A16_SINT | - | TFMT4_16_SINT (22) | - | WZYX (0) |
| 16-bit | A16_FLOAT | - | TFMT4_16_FLOAT (20) | - | WZYX (0) |
| 16-bit | L16_UNORM | - | TFMT4_16_UNORM (18) | RB4_R16_UNORM (19) | WZYX (0) |
| 16-bit | L16_SNORM | - | TFMT4_16_SNORM (19) | RB4_R16_SNORM (20) | WZYX (0) |
| 16-bit | L16_UINT | - | TFMT4_16_UINT (21) | RB4_R16_UINT (22) | WZYX (0) |
| 16-bit | L16_SINT | - | TFMT4_16_SINT (22) | RB4_R16_SINT (23) | WZYX (0) |
| 16-bit | L16_FLOAT | - | TFMT4_16_FLOAT (20) | RB4_R16_FLOAT (21) | WZYX (0) |
| 16-bit | I16_UNORM | - | TFMT4_16_UNORM (18) | - | WZYX (0) |
| 16-bit | I16_SNORM | - | TFMT4_16_SNORM (19) | - | WZYX (0) |
| 16-bit | I16_UINT | - | TFMT4_16_UINT (21) | - | WZYX (0) |
| 16-bit | I16_SINT | - | TFMT4_16_SINT (22) | - | WZYX (0) |
| 16-bit | I16_FLOAT | - | TFMT4_16_FLOAT (20) | - | WZYX (0) |
| 16-bit | R8G8_UNORM | VFMT4_8_8_UNORM (45) | TFMT4_8_8_UNORM (14) | RB4_R8G8_UNORM (15) | WZYX (0) |
| 16-bit | R8G8_SRGB | - | TFMT4_8_8_UNORM (14) | RB4_R8G8_UNORM (15) | WZYX (0) |
| 16-bit | R8G8_SNORM | VFMT4_8_8_SNORM (53) | TFMT4_8_8_SNORM (15) | RB4_R8G8_SNORM (16) | WZYX (0) |
| 16-bit | R8G8_UINT | VFMT4_8_8_UINT (41) | TFMT4_8_8_UINT (16) | RB4_R8G8_UINT (17) | WZYX (0) |
| 16-bit | R8G8_SINT | VFMT4_8_8_SINT (49) | TFMT4_8_8_SINT (17) | RB4_R8G8_SINT (18) | WZYX (0) |
| 16-bit | R8G8_USCALED | VFMT4_8_8_UINT (41) | - | - | WZYX (0) |
| 16-bit | R8G8_SSCALED | VFMT4_8_8_SINT (49) | - | - | WZYX (0) |
| 16-bit | L8A8_UNORM | - | TFMT4_8_8_UNORM (14) | - | WZYX (0) |
| 16-bit | L8A8_SNORM | - | TFMT4_8_8_SNORM (15) | - | WZYX (0) |
| 16-bit | L8A8_UINT | - | TFMT4_8_8_UINT (16) | - | WZYX (0) |
| 16-bit | L8A8_SINT | - | TFMT4_8_8_SINT (17) | - | WZYX (0) |
| 16-bit | B5G6R5_UNORM | - | TFMT4_5_6_5_UNORM (11) | RB4_R5G6B5_UNORM (14) | WXYZ (1) |
| 16-bit | B5G5R5A1_UNORM | - | TFMT4_5_5_5_1_UNORM (9) | RB4_R5G5B5A1_UNORM (10) | WXYZ (1) |
| 16-bit | B5G5R5X1_UNORM | - | TFMT4_5_5_5_1_UNORM (9) | RB4_R5G5B5A1_UNORM (10) | WXYZ (1) |
| 16-bit | B4G4R4A4_UNORM | - | TFMT4_4_4_4_4_UNORM (8) | RB4_R4G4B4A4_UNORM (8) | WXYZ (1) |
| 24-bit | R8G8B8_UNORM | VFMT4_8_8_8_UNORM (46) | - | - | WZYX (0) |
| 24-bit | R8G8B8_SNORM | VFMT4_8_8_8_SNORM (54) | - | - | WZYX (0) |
| 24-bit | R8G8B8_UINT | VFMT4_8_8_8_UINT (42) | - | - | WZYX (0) |
| 24-bit | R8G8B8_SINT | VFMT4_8_8_8_SINT (50) | - | - | WZYX (0) |
| 24-bit | R8G8B8_USCALED | VFMT4_8_8_8_UINT (42) | - | - | WZYX (0) |
| 24-bit | R8G8B8_SSCALED | VFMT4_8_8_8_SINT (50) | - | - | WZYX (0) |
| 32-bit | R32_UINT | VFMT4_32_UINT (32) | TFMT4_32_UINT (44) | RB4_R32_UINT (46) | WZYX (0) |
| 32-bit | R32_SINT | VFMT4_32_SINT (36) | TFMT4_32_SINT (45) | RB4_R32_SINT (47) | WZYX (0) |
| 32-bit | R32_USCALED | VFMT4_32_UINT (32) | - | - | WZYX (0) |
| 32-bit | R32_SSCALED | VFMT4_32_SINT (36) | - | - | WZYX (0) |
| 32-bit | R32_FLOAT | VFMT4_32_FLOAT (1) | TFMT4_32_FLOAT (43) | RB4_R32_FLOAT (45) | WZYX (0) |
| 32-bit | R32_FIXED | VFMT4_32_FIXED (9) | - | - | WZYX (0) |
| 32-bit | A32_UINT | - | TFMT4_32_UINT (44) | - | WZYX (0) |
| 32-bit | A32_SINT | - | TFMT4_32_SINT (45) | - | WZYX (0) |
| 32-bit | A32_FLOAT | - | TFMT4_32_FLOAT (43) | - | WZYX (0) |
| 32-bit | L32_UINT | - | TFMT4_32_UINT (44) | RB4_R32_UINT (46) | WZYX (0) |
| 32-bit | L32_SINT | - | TFMT4_32_SINT (45) | RB4_R32_SINT (47) | WZYX (0) |
| 32-bit | L32_FLOAT | - | TFMT4_32_FLOAT (43) | RB4_R32_FLOAT (45) | WZYX (0) |
| 32-bit | I32_UINT | - | TFMT4_32_UINT (44) | - | WZYX (0) |
| 32-bit | I32_SINT | - | TFMT4_32_SINT (45) | - | WZYX (0) |
| 32-bit | I32_FLOAT | - | TFMT4_32_FLOAT (43) | - | WZYX (0) |
| 32-bit | R16G16_UNORM | VFMT4_16_16_UNORM (29) | TFMT4_16_16_UNORM (38) | RB4_R16G16_UNORM (40) | WZYX (0) |
| 32-bit | R16G16_SNORM | VFMT4_16_16_SNORM (25) | TFMT4_16_16_SNORM (39) | RB4_R16G16_SNORM (41) | WZYX (0) |
| 32-bit | R16G16_UINT | VFMT4_16_16_UINT (21) | TFMT4_16_16_UINT (41) | RB4_R16G16_UINT (43) | WZYX (0) |
| 32-bit | R16G16_SINT | VFMT4_16_16_SINT (17) | TFMT4_16_16_SINT (42) | RB4_R16G16_SINT (44) | WZYX (0) |
| 32-bit | R16G16_USCALED | VFMT4_16_16_UINT (21) | - | - | WZYX (0) |
| 32-bit | R16G16_SSCALED | VFMT4_16_16_SINT (17) | - | - | WZYX (0) |
| 32-bit | R16G16_FLOAT | VFMT4_16_16_FLOAT (6) | TFMT4_16_16_FLOAT (40) | RB4_R16G16_FLOAT (42) | WZYX (0) |
| 32-bit | L16A16_UNORM | - | TFMT4_16_16_UNORM (38) | - | WZYX (0) |
| 32-bit | L16A16_SNORM | - | TFMT4_16_16_SNORM (39) | - | WZYX (0) |
| 32-bit | L16A16_UINT | - | TFMT4_16_16_UINT (41) | - | WZYX (0) |
| 32-bit | L16A16_SINT | - | TFMT4_16_16_SINT (42) | - | WZYX (0) |
| 32-bit | L16A16_FLOAT | - | TFMT4_16_16_FLOAT (40) | - | WZYX (0) |
| 32-bit | R8G8B8A8_UNORM | VFMT4_8_8_8_8_UNORM (47) | TFMT4_8_8_8_8_UNORM (28) | RB4_R8G8B8A8_UNORM (26) | WZYX (0) |
| 32-bit | R8G8B8X8_UNORM | - | TFMT4_8_8_8_8_UNORM (28) | RB4_R8G8B8A8_UNORM (26) | WZYX (0) |
| 32-bit | R8G8B8A8_SRGB | - | TFMT4_8_8_8_8_UNORM (28) | RB4_R8G8B8A8_UNORM (26) | WZYX (0) |
| 32-bit | R8G8B8X8_SRGB | - | TFMT4_8_8_8_8_UNORM (28) | RB4_R8G8B8A8_UNORM (26) | WZYX (0) |
| 32-bit | R8G8B8A8_SNORM | VFMT4_8_8_8_8_SNORM (55) | TFMT4_8_8_8_8_SNORM (29) | RB4_R8G8B8A8_SNORM (28) | WZYX (0) |
| 32-bit | R8G8B8A8_UINT | VFMT4_8_8_8_8_UINT (43) | TFMT4_8_8_8_8_UINT (30) | RB4_R8G8B8A8_UINT (29) | WZYX (0) |
| 32-bit | R8G8B8A8_SINT | VFMT4_8_8_8_8_SINT (51) | TFMT4_8_8_8_8_SINT (31) | RB4_R8G8B8A8_SINT (30) | WZYX (0) |
| 32-bit | R8G8B8A8_USCALED | VFMT4_8_8_8_8_UINT (43) | - | - | WZYX (0) |
| 32-bit | R8G8B8A8_SSCALED | VFMT4_8_8_8_8_SINT (51) | - | - | WZYX (0) |
| 32-bit | B8G8R8A8_UNORM | VFMT4_8_8_8_8_UNORM (47) | TFMT4_8_8_8_8_UNORM (28) | RB4_R8G8B8A8_UNORM (26) | WXYZ (1) |
| 32-bit | B8G8R8X8_UNORM | - | TFMT4_8_8_8_8_UNORM (28) | RB4_R8G8B8A8_UNORM (26) | WXYZ (1) |
| 32-bit | B8G8R8A8_SRGB | VFMT4_8_8_8_8_UNORM (47) | TFMT4_8_8_8_8_UNORM (28) | RB4_R8G8B8A8_UNORM (26) | WXYZ (1) |
| 32-bit | B8G8R8X8_SRGB | - | TFMT4_8_8_8_8_UNORM (28) | RB4_R8G8B8A8_UNORM (26) | WXYZ (1) |
| 32-bit | A8B8G8R8_UNORM | VFMT4_8_8_8_8_UNORM (47) | TFMT4_8_8_8_8_UNORM (28) | RB4_R8G8B8A8_UNORM (26) | XYZW (3) |
| 32-bit | X8B8G8R8_UNORM | - | TFMT4_8_8_8_8_UNORM (28) | RB4_R8G8B8A8_UNORM (26) | XYZW (3) |
| 32-bit | A8B8G8R8_SRGB | - | TFMT4_8_8_8_8_UNORM (28) | RB4_R8G8B8A8_UNORM (26) | XYZW (3) |
| 32-bit | X8B8G8R8_SRGB | - | TFMT4_8_8_8_8_UNORM (28) | RB4_R8G8B8A8_UNORM (26) | XYZW (3) |
| 32-bit | A8R8G8B8_UNORM | VFMT4_8_8_8_8_UNORM (47) | TFMT4_8_8_8_8_UNORM (28) | RB4_R8G8B8A8_UNORM (26) | ZYXW (2) |
| 32-bit | X8R8G8B8_UNORM | - | TFMT4_8_8_8_8_UNORM (28) | RB4_R8G8B8A8_UNORM (26) | ZYXW (2) |
| 32-bit | A8R8G8B8_SRGB | - | TFMT4_8_8_8_8_UNORM (28) | RB4_R8G8B8A8_UNORM (26) | ZYXW (2) |
| 32-bit | X8R8G8B8_SRGB | - | TFMT4_8_8_8_8_UNORM (28) | RB4_R8G8B8A8_UNORM (26) | ZYXW (2) |
| 32-bit | R10G10B10A2_UNORM | VFMT4_10_10_10_2_UNORM (57) | TFMT4_10_10_10_2_UNORM (33) | RB4_R10G10B10A2_UNORM (31) | WZYX (0) |
| 32-bit | B10G10R10A2_UNORM | VFMT4_10_10_10_2_UNORM (57) | TFMT4_10_10_10_2_UNORM (33) | RB4_R10G10B10A2_UNORM (31) | WXYZ (1) |
| 32-bit | B10G10R10X2_UNORM | - | TFMT4_10_10_10_2_UNORM (33) | RB4_R10G10B10A2_UNORM (31) | WXYZ (1) |
| 32-bit | R10G10B10A2_SNORM | VFMT4_10_10_10_2_SNORM (59) | - | - | WZYX (0) |
| 32-bit | B10G10R10A2_SNORM | VFMT4_10_10_10_2_SNORM (59) | - | - | WXYZ (1) |
| 32-bit | R10G10B10A2_UINT | VFMT4_10_10_10_2_UINT (56) | TFMT4_10_10_10_2_UINT (34) | RB4_R10G10B10A2_UINT (34) | WZYX (0) |
| 32-bit | B10G10R10A2_UINT | VFMT4_10_10_10_2_UINT (56) | TFMT4_10_10_10_2_UINT (34) | RB4_R10G10B10A2_UINT (34) | WXYZ (1) |
| 32-bit | R10G10B10A2_USCALED | VFMT4_10_10_10_2_UINT (56) | - | - | WZYX (0) |
| 32-bit | B10G10R10A2_USCALED | VFMT4_10_10_10_2_UINT (56) | - | - | WXYZ (1) |
| 32-bit | R10G10B10A2_SSCALED | VFMT4_10_10_10_2_SINT (58) | - | - | WZYX (0) |
| 32-bit | B10G10R10A2_SSCALED | VFMT4_10_10_10_2_SINT (58) | - | - | WXYZ (1) |
| 32-bit | R11G11B10_FLOAT | VFMT4_11_11_10_FLOAT (13) | TFMT4_11_11_10_FLOAT (37) | RB4_R11G11B10_FLOAT (39) | WZYX (0) |
| 32-bit | R9G9B9E5_FLOAT | - | TFMT4_9_9_9_E5_FLOAT (32) | - | WZYX (0) |
| 32-bit | Z16_UNORM | - | TFMT4_16_UNORM (18) | RB4_R8G8_UNORM (15) | WZYX (0) |
| 32-bit | Z24X8_UNORM | - | TFMT4_X8Z24_UNORM (71) | RB4_R8G8B8A8_UNORM (26) | WZYX (0) |
| 32-bit | X24S8_UINT | - | TFMT4_8_8_8_8_UINT (30) | RB4_R8G8B8A8_UINT (29) | XYZW (3) |
| 32-bit | Z24_UNORM_S8_UINT | - | TFMT4_X8Z24_UNORM (71) | RB4_R8G8B8A8_UNORM (26) | WZYX (0) |
| 32-bit | Z32_FLOAT | - | TFMT4_32_FLOAT (43) | RB4_R8G8B8A8_UNORM (26) | WZYX (0) |
| 32-bit | Z32_FLOAT_S8X24_UINT | - | TFMT4_32_FLOAT (43) | RB4_R8G8B8A8_UNORM (26) | WZYX (0) |
| 32-bit | X32_S8X24_UINT | - | TFMT4_8_UINT (6) | RB4_R8_UINT (4) | WZYX (0) |
| 48-bit | R16G16B16_UNORM | VFMT4_16_16_16_UNORM (30) | - | - | WZYX (0) |
| 48-bit | R16G16B16_SNORM | VFMT4_16_16_16_SNORM (26) | - | - | WZYX (0) |
| 48-bit | R16G16B16_UINT | VFMT4_16_16_16_UINT (22) | - | - | WZYX (0) |
| 48-bit | R16G16B16_SINT | VFMT4_16_16_16_SINT (18) | - | - | WZYX (0) |
| 48-bit | R16G16B16_USCALED | VFMT4_16_16_16_UINT (22) | - | - | WZYX (0) |
| 48-bit | R16G16B16_SSCALED | VFMT4_16_16_16_SINT (18) | - | - | WZYX (0) |
| 48-bit | R16G16B16_FLOAT | VFMT4_16_16_16_FLOAT (7) | - | - | WZYX (0) |
| 64-bit | R16G16B16A16_UNORM | VFMT4_16_16_16_16_UNORM (31) | TFMT4_16_16_16_16_UNORM (51) | RB4_R16G16B16A16_UNORM (52) | WZYX (0) |
| 64-bit | R16G16B16X16_UNORM | VFMT4_16_16_16_16_UNORM (31) | TFMT4_16_16_16_16_UNORM (51) | RB4_R16G16B16A16_UNORM (52) | WZYX (0) |
| 64-bit | R16G16B16A16_SNORM | VFMT4_16_16_16_16_SNORM (27) | TFMT4_16_16_16_16_SNORM (52) | RB4_R16G16B16A16_SNORM (53) | WZYX (0) |
| 64-bit | R16G16B16X16_SNORM | VFMT4_16_16_16_16_SNORM (27) | TFMT4_16_16_16_16_SNORM (52) | RB4_R16G16B16A16_SNORM (53) | WZYX (0) |
| 64-bit | R16G16B16A16_UINT | VFMT4_16_16_16_16_UINT (23) | TFMT4_16_16_16_16_UINT (54) | RB4_R16G16B16A16_UINT (55) | WZYX (0) |
| 64-bit | R16G16B16X16_UINT | - | TFMT4_16_16_16_16_UINT (54) | RB4_R16G16B16A16_UINT (55) | WZYX (0) |
| 64-bit | R16G16B16A16_SINT | VFMT4_16_16_16_16_SINT (19) | TFMT4_16_16_16_16_SINT (55) | RB4_R16G16B16A16_SINT (56) | WZYX (0) |
| 64-bit | R16G16B16X16_SINT | - | TFMT4_16_16_16_16_SINT (55) | RB4_R16G16B16A16_SINT (56) | WZYX (0) |
| 64-bit | R16G16B16A16_USCALED | VFMT4_16_16_16_16_UINT (23) | - | - | WZYX (0) |
| 64-bit | R16G16B16A16_SSCALED | VFMT4_16_16_16_16_SINT (19) | - | - | WZYX (0) |
| 64-bit | R16G16B16A16_FLOAT | VFMT4_16_16_16_16_FLOAT (8) | TFMT4_16_16_16_16_FLOAT (53) | RB4_R16G16B16A16_FLOAT (54) | WZYX (0) |
| 64-bit | R16G16B16X16_FLOAT | - | TFMT4_16_16_16_16_FLOAT (53) | RB4_R16G16B16A16_FLOAT (54) | WZYX (0) |
| 64-bit | R32G32_UINT | VFMT4_32_32_UINT (33) | TFMT4_32_32_UINT (57) | RB4_R32G32_UINT (58) | WZYX (0) |
| 64-bit | R32G32_SINT | VFMT4_32_32_SINT (37) | TFMT4_32_32_SINT (58) | RB4_R32G32_SINT (59) | WZYX (0) |
| 64-bit | R32G32_USCALED | VFMT4_32_32_UINT (33) | - | - | WZYX (0) |
| 64-bit | R32G32_SSCALED | VFMT4_32_32_SINT (37) | - | - | WZYX (0) |
| 64-bit | R32G32_FLOAT | VFMT4_32_32_FLOAT (2) | TFMT4_32_32_FLOAT (56) | RB4_R32G32_FLOAT (57) | WZYX (0) |
| 64-bit | R32G32_FIXED | VFMT4_32_32_FIXED (10) | - | - | WZYX (0) |
| 64-bit | L32A32_UINT | - | TFMT4_32_32_UINT (57) | - | WZYX (0) |
| 64-bit | L32A32_SINT | - | TFMT4_32_32_SINT (58) | - | WZYX (0) |
| 64-bit | L32A32_FLOAT | - | TFMT4_32_32_FLOAT (56) | - | WZYX (0) |
| 96-bit | R32G32B32_UINT | VFMT4_32_32_32_UINT (34) | TFMT4_32_32_32_UINT (60) | - | WZYX (0) |
| 96-bit | R32G32B32_SINT | VFMT4_32_32_32_SINT (38) | TFMT4_32_32_32_SINT (61) | - | WZYX (0) |
| 96-bit | R32G32B32_USCALED | VFMT4_32_32_32_UINT (34) | - | - | WZYX (0) |
| 96-bit | R32G32B32_SSCALED | VFMT4_32_32_32_SINT (38) | - | - | WZYX (0) |
| 96-bit | R32G32B32_FLOAT | VFMT4_32_32_32_FLOAT (3) | TFMT4_32_32_32_FLOAT (59) | - | WZYX (0) |
| 96-bit | R32G32B32_FIXED | VFMT4_32_32_32_FIXED (11) | - | - | WZYX (0) |
| 128-bit | R32G32B32A32_UINT | VFMT4_32_32_32_32_UINT (35) | TFMT4_32_32_32_32_UINT (64) | RB4_R32G32B32A32_UINT (61) | WZYX (0) |
| 128-bit | R32G32B32X32_UINT | - | TFMT4_32_32_32_32_UINT (64) | RB4_R32G32B32A32_UINT (61) | WZYX (0) |
| 128-bit | R32G32B32A32_SINT | VFMT4_32_32_32_32_SINT (39) | TFMT4_32_32_32_32_SINT (65) | RB4_R32G32B32A32_SINT (62) | WZYX (0) |
| 128-bit | R32G32B32X32_SINT | - | TFMT4_32_32_32_32_SINT (65) | RB4_R32G32B32A32_SINT (62) | WZYX (0) |
| 128-bit | R32G32B32A32_USCALED | VFMT4_32_32_32_32_UINT (35) | - | - | WZYX (0) |
| 128-bit | R32G32B32A32_SSCALED | VFMT4_32_32_32_32_SINT (39) | - | - | WZYX (0) |
| 128-bit | R32G32B32A32_FLOAT | VFMT4_32_32_32_32_FLOAT (4) | TFMT4_32_32_32_32_FLOAT (63) | RB4_R32G32B32A32_FLOAT (60) | WZYX (0) |
| 128-bit | R32G32B32X32_FLOAT | - | TFMT4_32_32_32_32_FLOAT (63) | RB4_R32G32B32A32_FLOAT (60) | WZYX (0) |
| 128-bit | R32G32B32A32_FIXED | VFMT4_32_32_32_32_FIXED (12) | - | - | WZYX (0) |
| compressed | ETC1_RGB8 | - | TFMT4_ETC1 (107) | - | WZYX (0) |
| compressed | ETC2_RGB8 | - | TFMT4_ETC2_RGB8 (108) | - | WZYX (0) |
| compressed | ETC2_SRGB8 | - | TFMT4_ETC2_RGB8 (108) | - | WZYX (0) |
| compressed | ETC2_RGB8A1 | - | TFMT4_ETC2_RGB8A1 (110) | - | WZYX (0) |
| compressed | ETC2_SRGB8A1 | - | TFMT4_ETC2_RGB8A1 (110) | - | WZYX (0) |
| compressed | ETC2_RGBA8 | - | TFMT4_ETC2_RGBA8 (109) | - | WZYX (0) |
| compressed | ETC2_SRGBA8 | - | TFMT4_ETC2_RGBA8 (109) | - | WZYX (0) |
| compressed | ETC2_R11_UNORM | - | TFMT4_ETC2_R11_UNORM (105) | - | WZYX (0) |
| compressed | ETC2_R11_SNORM | - | TFMT4_ETC2_R11_SNORM (106) | - | WZYX (0) |
| compressed | ETC2_RG11_UNORM | - | TFMT4_ETC2_RG11_UNORM (103) | - | WZYX (0) |
| compressed | ETC2_RG11_SNORM | - | TFMT4_ETC2_RG11_SNORM (104) | - | WZYX (0) |
| compressed | DXT1_RGB | - | TFMT4_DXT1 (86) | - | WZYX (0) |
| compressed | DXT1_SRGB | - | TFMT4_DXT1 (86) | - | WZYX (0) |
| compressed | DXT1_RGBA | - | TFMT4_DXT1 (86) | - | WZYX (0) |
| compressed | DXT1_SRGBA | - | TFMT4_DXT1 (86) | - | WZYX (0) |
| compressed | DXT3_RGBA | - | TFMT4_DXT3 (87) | - | WZYX (0) |
| compressed | DXT3_SRGBA | - | TFMT4_DXT3 (87) | - | WZYX (0) |
| compressed | DXT5_RGBA | - | TFMT4_DXT5 (88) | - | WZYX (0) |
| compressed | DXT5_SRGBA | - | TFMT4_DXT5 (88) | - | WZYX (0) |
| compressed | BPTC_RGBA_UNORM | - | TFMT4_BPTC (99) | - | WZYX (0) |
| compressed | BPTC_SRGBA | - | TFMT4_BPTC (99) | - | WZYX (0) |
| compressed | BPTC_RGB_FLOAT | - | TFMT4_BPTC_FLOAT (98) | - | WZYX (0) |
| compressed | BPTC_RGB_UFLOAT | - | TFMT4_BPTC_UFLOAT (97) | - | WZYX (0) |
| compressed | RGTC1_UNORM | - | TFMT4_RGTC1_UNORM (90) | - | WZYX (0) |
| compressed | RGTC1_SNORM | - | TFMT4_RGTC1_SNORM (91) | - | WZYX (0) |
| compressed | RGTC2_UNORM | - | TFMT4_RGTC2_UNORM (94) | - | WZYX (0) |
| compressed | RGTC2_SNORM | - | TFMT4_RGTC2_SNORM (95) | - | WZYX (0) |
| compressed | LATC1_UNORM | - | TFMT4_RGTC1_UNORM (90) | - | WZYX (0) |
| compressed | LATC1_SNORM | - | TFMT4_RGTC1_SNORM (91) | - | WZYX (0) |
| compressed | LATC2_UNORM | - | TFMT4_RGTC2_UNORM (94) | - | WZYX (0) |
| compressed | LATC2_SNORM | - | TFMT4_RGTC2_SNORM (95) | - | WZYX (0) |
| compressed | ASTC_4x4 | - | TFMT4_ASTC_4x4 (111) | - | WZYX (0) |
| compressed | ASTC_5x4 | - | TFMT4_ASTC_5x4 (112) | - | WZYX (0) |
| compressed | ASTC_5x5 | - | TFMT4_ASTC_5x5 (113) | - | WZYX (0) |
| compressed | ASTC_6x5 | - | TFMT4_ASTC_6x5 (114) | - | WZYX (0) |
| compressed | ASTC_6x6 | - | TFMT4_ASTC_6x6 (115) | - | WZYX (0) |
| compressed | ASTC_8x5 | - | TFMT4_ASTC_8x5 (116) | - | WZYX (0) |
| compressed | ASTC_8x6 | - | TFMT4_ASTC_8x6 (117) | - | WZYX (0) |
| compressed | ASTC_8x8 | - | TFMT4_ASTC_8x8 (118) | - | WZYX (0) |
| compressed | ASTC_10x5 | - | TFMT4_ASTC_10x5 (119) | - | WZYX (0) |
| compressed | ASTC_10x6 | - | TFMT4_ASTC_10x6 (120) | - | WZYX (0) |
| compressed | ASTC_10x8 | - | TFMT4_ASTC_10x8 (121) | - | WZYX (0) |
| compressed | ASTC_10x10 | - | TFMT4_ASTC_10x10 (122) | - | WZYX (0) |
| compressed | ASTC_12x10 | - | TFMT4_ASTC_12x10 (123) | - | WZYX (0) |
| compressed | ASTC_12x12 | - | TFMT4_ASTC_12x12 (124) | - | WZYX (0) |
| compressed | ASTC_4x4_SRGB | - | TFMT4_ASTC_4x4 (111) | - | WZYX (0) |
| compressed | ASTC_5x4_SRGB | - | TFMT4_ASTC_5x4 (112) | - | WZYX (0) |
| compressed | ASTC_5x5_SRGB | - | TFMT4_ASTC_5x5 (113) | - | WZYX (0) |
| compressed | ASTC_6x5_SRGB | - | TFMT4_ASTC_6x5 (114) | - | WZYX (0) |
| compressed | ASTC_6x6_SRGB | - | TFMT4_ASTC_6x6 (115) | - | WZYX (0) |
| compressed | ASTC_8x5_SRGB | - | TFMT4_ASTC_8x5 (116) | - | WZYX (0) |
| compressed | ASTC_8x6_SRGB | - | TFMT4_ASTC_8x6 (117) | - | WZYX (0) |
| compressed | ASTC_8x8_SRGB | - | TFMT4_ASTC_8x8 (118) | - | WZYX (0) |
| compressed | ASTC_10x5_SRGB | - | TFMT4_ASTC_10x5 (119) | - | WZYX (0) |
| compressed | ASTC_10x6_SRGB | - | TFMT4_ASTC_10x6 (120) | - | WZYX (0) |
| compressed | ASTC_10x8_SRGB | - | TFMT4_ASTC_10x8 (121) | - | WZYX (0) |
| compressed | ASTC_10x10_SRGB | - | TFMT4_ASTC_10x10 (122) | - | WZYX (0) |
| compressed | ASTC_12x10_SRGB | - | TFMT4_ASTC_12x10 (123) | - | WZYX (0) |
| compressed | ASTC_12x12_SRGB | - | TFMT4_ASTC_12x12 (124) | - | WZYX (0) |
