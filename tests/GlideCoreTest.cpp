// Host-side tests of src/Windows/glide2x/glide_core.h, the parts of glide2x.dll that are the same on every machine:
// the texture memory layout (levels, aspect ratios, 8/16-bit texels), the conversion of each Voodoo texture format to
// A8R8G8B8, the fog table, the 3df file header, clipping and RLE16.
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include "glide2x.h"
#include "glide_core.h"

static int g_checks = 0, g_failed = 0;
#define CHECK(x)                                                              \
  do {                                                                        \
    ++g_checks;                                                               \
    if (!(x)) {                                                               \
      ++g_failed;                                                             \
      fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #x);   \
    }                                                                         \
  } while (0)

static void test_layout() {
  CHECK(sizeof(GrVertex) == 60);
  CHECK(GLIDE_NUM_TMU == 2);
  // The host dimensions of a level: 1x1 at lod 0 is 256x256; lod 4 is 16x16; aspect 2x1 halves the height.
  CHECK(glide_wh[GR_ASPECT_1x1][GR_LOD_256].w == 256 && glide_wh[GR_ASPECT_1x1][GR_LOD_256].h == 256);
  CHECK(glide_wh[GR_ASPECT_1x1][GR_LOD_16].w == 16 && glide_wh[GR_ASPECT_1x1][GR_LOD_16].h == 16);
  CHECK(glide_wh[GR_ASPECT_2x1][GR_LOD_256].w == 256 && glide_wh[GR_ASPECT_2x1][GR_LOD_256].h == 128);
  CHECK(glide_wh[GR_ASPECT_8x1][GR_LOD_256].h == 32);
  CHECK(glide_wh[GR_ASPECT_1x8][GR_LOD_256].w == 32);
  // Mirroring maps an aspect to its swap: 2x1 (2) and 1x2 (4) have the same blocks.
  CHECK(glide_mirror_aspect(GR_ASPECT_2x1) == glide_mirror_aspect(GR_ASPECT_1x2));
  CHECK(glide_mirror_aspect(GR_ASPECT_1x1) == GR_ASPECT_1x1);
  // Small levels are at least 4 texels (8 bytes of 8-bit texels), the hardware's minimum transfer.
  CHECK(glide_level_texels[GR_ASPECT_1x1][GR_LOD_1] == 4);
  CHECK(glide_level_texels[GR_ASPECT_8x1][GR_LOD_1] == 4);
  // A full 256x256 RGB565 chain: the sum of the texel counts times two, rounded to 8.
  uint32_t texels = 0;
  for (int lod = 0; lod <= 8; ++lod) texels += glide_level_texels[GR_ASPECT_1x1][lod];
  CHECK(texels == 87384u);
  CHECK(glide_tex_mem_required(GR_LOD_1, GR_LOD_256, GR_ASPECT_1x1, GR_TEXFMT_RGB_565, GR_MIPMAPLEVELMASK_BOTH) == ((texels * 2u + 7u) & ~7u));
  CHECK(glide_tex_mem_required(GR_LOD_1, GR_LOD_256, GR_ASPECT_1x1, GR_TEXFMT_P_8, GR_MIPMAPLEVELMASK_BOTH) == ((texels + 7u) & ~7u));
  // One layer of the chain (even levels) has only those levels' sizes.
  uint32_t even = 0;
  for (int lod = 0; lod <= 8; lod += 2) even += glide_level_texels[GR_ASPECT_1x1][lod];
  CHECK(glide_tex_mem_required(GR_LOD_1, GR_LOD_256, GR_ASPECT_1x1, GR_TEXFMT_RGB_565, GR_MIPMAPLEVELMASK_EVEN) == ((even * 2u + 7u) & ~7u));
  CHECK(glide_tex_mem_required(GR_LOD_1, GR_LOD_256, GR_ASPECT_1x1, GR_TEXFMT_RGB_565, 0) == 0);
  // Level offsets within a chain: lod 0 is 0, lod 1 is after lod 0.
  CHECK(glide_level_offset(0, GR_LOD_256, GR_LOD_256, GR_ASPECT_1x1, GR_TEXFMT_P_8, GR_MIPMAPLEVELMASK_BOTH) == 0);
  CHECK(glide_level_offset(0, GR_LOD_256, GR_LOD_128, GR_ASPECT_1x1, GR_TEXFMT_P_8, GR_MIPMAPLEVELMASK_BOTH) == 0x10000u);
  CHECK(glide_level_offset(0, GR_LOD_256, GR_LOD_128, GR_ASPECT_1x1, GR_TEXFMT_RGB_565, GR_MIPMAPLEVELMASK_BOTH) == 0x20000u);
}

static void test_texel_formats() {
  uint32_t palette[256];
  for (int i = 0; i < 256; ++i) palette[i] = 0xFF000000u | (uint32_t)(i << 16) | (uint32_t)(i << 8) | (uint32_t)i;
  palette[0x12] = 0xFF102030u;
  // RGB 332: 0xFF is white; 0xE0 is red.
  CHECK(glide_texel_to_a8r8g8b8(GR_TEXFMT_RGB_332, 0xFF, palette) == 0xFFFFFFFFu);
  CHECK(glide_texel_to_a8r8g8b8(GR_TEXFMT_RGB_332, 0xE0, palette) == 0xFFFF0000u);
  // RGB 565: red, green, blue.
  CHECK(glide_texel_to_a8r8g8b8(GR_TEXFMT_RGB_565, 0xF800, palette) == 0xFFFF0000u);
  CHECK(glide_texel_to_a8r8g8b8(GR_TEXFMT_RGB_565, 0x07E0, palette) == 0xFF00FF00u);
  CHECK(glide_texel_to_a8r8g8b8(GR_TEXFMT_RGB_565, 0x001F, palette) == 0xFF0000FFu);
  // ARGB 1555: bit 15 set is opaque, clear is transparent; 0x7C00 is red.
  CHECK(glide_texel_to_a8r8g8b8(GR_TEXFMT_ARGB_1555, 0xFC00, palette) == 0xFFFF0000u);
  CHECK(glide_texel_to_a8r8g8b8(GR_TEXFMT_ARGB_1555, 0x7C00, palette) == 0x00FF0000u);
  // ARGB 4444: 0xF00F is opaque red; 0x8000 is half alpha black.
  CHECK(glide_texel_to_a8r8g8b8(GR_TEXFMT_ARGB_4444, 0xFF00, palette) == 0xFFFF0000u);
  CHECK(glide_texel_to_a8r8g8b8(GR_TEXFMT_ARGB_4444, 0x8000, palette) == 0x88000000u);
  // Alpha 8, intensity 8, alpha/intensity 44, alpha/intensity 88.
  CHECK(glide_texel_to_a8r8g8b8(GR_TEXFMT_ALPHA_8, 0x40, palette) == 0x40FFFFFFu);
  CHECK(glide_texel_to_a8r8g8b8(GR_TEXFMT_INTENSITY_8, 0x40, palette) == 0xFF404040u);
  CHECK(glide_texel_to_a8r8g8b8(GR_TEXFMT_ALPHA_INTENSITY_44, 0x7A, palette) == 0x77AAAAAAu);
  CHECK(glide_texel_to_a8r8g8b8(GR_TEXFMT_ALPHA_INTENSITY_88, 0x8040, palette) == 0x80404040u);
  // Palettised: P8 takes the palette's RGB and is opaque; AP88 keeps its own alpha.
  CHECK(glide_texel_to_a8r8g8b8(GR_TEXFMT_P_8, 0x12, palette) == 0xFF102030u);
  CHECK(glide_texel_to_a8r8g8b8(GR_TEXFMT_P_8, 0x12, nullptr) == 0xFF000000u);
  CHECK(glide_texel_to_a8r8g8b8(GR_TEXFMT_AP_88, 0x4012, palette) == 0x40102030u);
  // ARGB 8332 and AYIQ 8422 keep their high alpha byte.
  CHECK(glide_texel_to_a8r8g8b8(GR_TEXFMT_ARGB_8332, 0x80E0, palette) == 0x80FF0000u);
  CHECK(glide_texel_to_a8r8g8b8(GR_TEXFMT_AYIQ_8422, 0x80F0, palette) == 0x80FFFFFFu);
}

static void test_fog() {
  // guFogTableIndexToW: 2^(3 + index/4) / (8 - index%4), here in 1/256ths of W.
  CHECK(glide_fog_index_to_w_x256(0) == 256);          // W = 1
  CHECK(glide_fog_index_to_w_x256(3) == 409);          // W = 8/5 = 1.6, 1/256ths rounded down
  CHECK(glide_fog_index_to_w_x256(4) == 512);          // W = 2
  CHECK(glide_fog_index_to_w_x256(8) == 1024);         // W = 4
  GrFog_t table[64];
  for (int i = 0; i < 64; ++i) table[i] = (GrFog_t)i;
  CHECK(glide_fog_for_w(table, 256) == 0);
  CHECK(glide_fog_for_w(table, 512) == 4);
  CHECK(glide_fog_for_w(table, 1024) == 8);
  CHECK(glide_fog_for_w(table, 0) == 0);
  CHECK(glide_fog_for_w(table, 0x7fffffffu) == 63);
  // Halfway in W between index 0 (W=1) and index 1 (W=8/7): between table[0] and table[1], rounded down.
  uint32_t w0 = glide_fog_index_to_w_x256(0), w1 = glide_fog_index_to_w_x256(1);
  FxU8 mid = glide_fog_for_w(table, (w0 + w1) / 2);
  CHECK(mid >= 0 && mid <= 1);
  // 1/W to W*256: 1/0.5 = 2 -> 512; 0 means infinitely far.
  CHECK(glide_w_from_oow(0.5f) == 512);
  CHECK(glide_w_from_oow(2.0f) == 128);
  CHECK(glide_w_from_oow(0.0f) > 0x40000000u);
}

static void test_clip() {
  GrVertex a, b;
  memset(&a, 0, sizeof a); memset(&b, 0, sizeof b);
  a.x = -10; a.y = 5; a.r = 0; b.x = 10; b.y = 5; b.r = 255;
  GrVertex c0, c1;
  CHECK(glide_clip_line(&a, &b, 0, 0, 100, 100, &c0, &c1));
  CHECK(c0.x == 0.0f && c1.x == 10.0f);
  CHECK(c0.r == 127.5f && c1.r == 255.0f);
  CHECK(!glide_clip_line(&a, &b, 20, 0, 100, 100, &c0, &c1));      // (entirely left)
  // A big triangle covering the clip rectangle clips to a polygon whose vertices are all inside it.
  GrVertex tri[3];
  memset(tri, 0, sizeof tri);
  tri[0].x = -100; tri[0].y = -100; tri[1].x = 300; tri[1].y = -100; tri[2].x = 100; tri[2].y = 300;
  GrVertex out[16];
  int n = glide_clip_triangle(tri, 3, 0, 0, 100, 100, out);
  CHECK(n >= 3);
  for (int i = 0; i < n; ++i) CHECK(out[i].x >= -0.01f && out[i].x <= 100.01f && out[i].y >= -0.01f && out[i].y <= 100.01f);
  // A triangle outside gives nothing.
  tri[0].x = -100; tri[0].y = -100; tri[1].x = -50; tri[1].y = -100; tri[2].x = -75; tri[2].y = -50;
  CHECK(glide_clip_triangle(tri, 3, 0, 0, 100, 100, out) == 0);
}

static void test_rle() {
  FxU16 pixels[8] = {0x1111, 0x1111, 0x1111, 0x2222, 0x3333, 0x3333, 0x4444, 0x5555};
  uint32_t words[8] = {0};
  int bytes = glide_encode_rle16(words, pixels, 8, 1);
  CHECK(bytes == 5 * 4);
  CHECK(glide_encode_rle16(nullptr, pixels, 8, 1) == 5 * 4);
  CHECK(words[0] == ((3u << 16) | 0x1111u));
  CHECK(words[1] == ((1u << 16) | 0x2222u));
  CHECK(words[2] == ((2u << 16) | 0x3333u));
  CHECK(words[3] == ((1u << 16) | 0x4444u));
  CHECK(words[4] == ((1u << 16) | 0x5555u));
  // Rows are encoded separately (no run crosses a row) and runs stop at 255.
  FxU16 row[256];
  for (int i = 0; i < 256; ++i) row[i] = 0xABCD;
  CHECK(glide_encode_rle16(nullptr, row, 256, 1) == 2 * 4);
  uint32_t w2[2] = {0};
  CHECK(glide_encode_rle16(w2, row, 256, 1) == 8);
  CHECK(w2[0] == ((255u << 16) | 0xABCDu) && w2[1] == ((1u << 16) | 0xABCDu));
}

static void test_3df_header() {
  Gu3dfInfo info;
  memset(&info, 0, sizeof info);
  const char *hdr = "3df v1 RGB565 lod range: 1 256 aspect ratio: 1 1\n\n\n\n";
  CHECK(glide_parse_3df_header(hdr, &info));
  CHECK(info.header.format == GR_TEXFMT_RGB_565);
  CHECK(info.header.small_lod == GR_LOD_1 && info.header.large_lod == GR_LOD_256);
  CHECK(info.header.aspect_ratio == GR_ASPECT_1x1);
  CHECK(info.header.width == 256 && info.header.height == 256);
  CHECK(info.mem_required == glide_tex_mem_required(GR_LOD_1, GR_LOD_256, GR_ASPECT_1x1, GR_TEXFMT_RGB_565, GR_MIPMAPLEVELMASK_BOTH));
  memset(&info, 0, sizeof info);
  CHECK(glide_parse_3df_header("3df v1 P8 lod range: 32 128 aspect ratio: 2 1\n\n\n\n", &info));
  CHECK(info.header.format == GR_TEXFMT_P_8);
  CHECK(info.header.small_lod == GR_LOD_32 && info.header.large_lod == GR_LOD_128);
  CHECK(info.header.aspect_ratio == GR_ASPECT_2x1 && info.header.width == 128 && info.header.height == 64);
  CHECK(!glide_parse_3df_header("not a 3df file\n\n\n\n", &info));
  CHECK(!glide_parse_3df_header("3df v1 RGB565 lod range: 256 1 aspect ratio: 1 1\n\n\n\n", &info));      // (small > large)
}

int main() {
  test_layout();
  test_texel_formats();
  test_fog();
  test_clip();
  test_rle();
  test_3df_header();
  printf("GlideCoreTest: %d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
