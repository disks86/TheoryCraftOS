/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/* What glide2x.dll computes the same way on every machine and tests/GlideCoreTest.cpp checks on the host: the Voodoo texture memory layout (levels,
 * aspect ratios, 8/16-bit texels), the conversion of every Glide texture format to A8R8G8B8, the fog table, the 3df file header, clipping and RLE.
 * Plain C, no system headers beyond stdint/stddef; the DLL and the test compile it. */
#ifndef TCOS_GLIDE_CORE_H
#define TCOS_GLIDE_CORE_H

#include "glide2x.h"
#pragma GCC diagnostic ignored "-Wunused-function"

/* Texture memory: 4 MiB per TMU. */
#define GLIDE_TEX_MEM_SIZE 0x400000u

/* The host dimensions of a level of a mipmap: [aspect 0..6][lod 0..8]. */
typedef struct { uint16_t w, h; } GlideWH;
static const GlideWH glide_wh[7][9] = {
  {{256,32},{128,16},{64,8},{32,4},{16,2},{8,1},{4,1},{2,1},{1,1}},
  {{256,64},{128,32},{64,16},{32,8},{16,4},{8,2},{4,1},{2,1},{1,1}},
  {{256,128},{128,64},{64,32},{32,16},{16,8},{8,4},{4,2},{2,1},{1,1}},
  {{256,256},{128,128},{64,64},{32,32},{16,16},{8,8},{4,4},{2,2},{1,1}},
  {{128,256},{64,128},{32,64},{16,32},{8,16},{4,8},{2,4},{1,2},{1,1}},
  {{64,256},{32,128},{16,64},{8,32},{4,16},{2,8},{1,4},{1,2},{1,1}},
  {{32,256},{16,128},{8,64},{4,32},{2,16},{1,8},{1,4},{1,2},{1,1}},
};
/* The size of each level in texels (at least 4: the hardware reads 8 bytes of 8-bit texels), [mirrored aspect 0..3][lod 0..8]. */
static const uint32_t glide_level_texels[4][9] = {
  {0x2000,0x800,0x200,0x80,0x20,0x10,0x8,0x4,0x4},
  {0x4000,0x1000,0x400,0x100,0x40,0x10,0x8,0x4,0x4},
  {0x8000,0x2000,0x800,0x200,0x80,0x20,0x8,0x4,0x4},
  {0x10000,0x4000,0x1000,0x400,0x100,0x40,0x10,0x4,0x4},
};
static int glide_mirror_aspect(int aspect) {
  if (aspect < 0 || aspect > 6) return 3;
  return aspect > GR_ASPECT_1x1 ? GR_ASPECT_1x8 - aspect : aspect;
}
static uint32_t glide_tex_level_bytes(int aspect, int lod, int format) {
  aspect = glide_mirror_aspect(aspect);
  if (lod < 0 || lod > 8) return 0;
  uint32_t texels = glide_level_texels[aspect][lod];
  return (format >= GR_TEXFMT_16BIT ? texels * 2u : texels);
}
static int glide_format_16bit(int format) { return format >= GR_TEXFMT_16BIT; }

/* Bytes needed for a mipmap chain (glide's _grTexTextureMemRequired, rounded to 8). */
static FxU32 glide_tex_mem_required(int smallLod, int largeLod, int aspect, int format, FxU32 evenOdd) {
  if (smallLod < 0 || smallLod > 8) smallLod = 8;
  if (largeLod < 0 || largeLod > 8) largeLod = 0;
  if (evenOdd == 0 || evenOdd > GR_MIPMAPLEVELMASK_BOTH) return 0;
  aspect = glide_mirror_aspect(aspect);
  uint32_t total = 0;
  if (largeLod <= smallLod) {
    for (int lod = largeLod; lod <= smallLod; ++lod) {
      if (evenOdd == GR_MIPMAPLEVELMASK_BOTH || ((lod & 1) == (evenOdd == GR_MIPMAPLEVELMASK_EVEN ? 0 : 1)))
        total += glide_level_texels[aspect][lod];
    }
  }
  if (glide_format_16bit(format)) total *= 2u;
  total = (total + 7u) & ~7u;
  return total;
}

/* Offset of level `lod` from the start of the block `largeLod` of chain `evenOdd` downloaded at startAddress. */
static uint32_t glide_level_offset(uint32_t startAddress, int largeLod, int lod, int aspect, int format, FxU32 evenOdd) {
  if (evenOdd == 0 || evenOdd > GR_MIPMAPLEVELMASK_BOTH) evenOdd = GR_MIPMAPLEVELMASK_BOTH;
  aspect = glide_mirror_aspect(aspect);
  uint32_t before = 0, off = 0;
  int wanted_even = (evenOdd == GR_MIPMAPLEVELMASK_EVEN) ? 0 : (evenOdd == GR_MIPMAPLEVELMASK_ODD ? 1 : -1);
  for (int l = largeLod; l <= lod; ++l) {
    if (wanted_even >= 0 && (l & 1) != wanted_even) continue;
    if (l == lod) { off = before; break; }
    before += glide_level_texels[aspect][l];
  }
  if (glide_format_16bit(format)) { before *= 2u; off *= 2u; }
  /* The hardware aligns the start address of the block to 8 and levels after it in the layout keep their offsets; return the byte offset of
   * the level relative to startAddress (startAddress is the first byte of the block's first level). */
  (void)startAddress;
  return off;
}

/* A8R8G8B8 conversion of one texel (ARGB packed 0xAARRGGBB). `palette` is the 256-entry GuTexPalette, for P8 / AP88. */
static uint32_t glide_texel_to_a8r8g8b8(int format, uint32_t texel, const FxU32 *palette) {
  uint32_t r = 0, g = 0, b = 0, a = 255;
  switch (format) {
    case GR_TEXFMT_RGB_332:
      r = ((texel >> 5) & 7) * 255 / 7; g = ((texel >> 2) & 7) * 255 / 7; b = (texel & 3) * 255 / 3; break;
    case GR_TEXFMT_YIQ_422: {
      /* Approximated by the Y (intensity) component: YIQ colour conversion needs I/Q, which an 8-bit texel carries as one shared chroma. */
      uint32_t y = (texel >> 4) & 0xf; r = g = b = (y * 255 + 7) / 15; break;
    }
    case GR_TEXFMT_ALPHA_8: r = g = b = 255; a = texel & 255; break;
    case GR_TEXFMT_INTENSITY_8: r = g = b = texel & 255; break;
    case GR_TEXFMT_ALPHA_INTENSITY_44: r = g = b = (texel & 0xf) * 17; a = ((texel >> 4) & 0xf) * 17; break;
    case GR_TEXFMT_P_8: { uint32_t p = palette ? palette[texel & 255] : 0; r = (p >> 16) & 255; g = (p >> 8) & 255; b = p & 255; a = 255; break; }
    case GR_TEXFMT_ARGB_8332: a = (texel >> 8) & 0xff; r = ((texel >> 5) & 7) * 255 / 7; g = ((texel >> 2) & 7) * 255 / 7; b = (texel & 3) * 255 / 3; break;
    case GR_TEXFMT_AYIQ_8422: a = (texel >> 8) & 0xff; { uint32_t y = (texel >> 4) & 0xf; r = g = b = y * 17; } break;
    case GR_TEXFMT_RGB_565: r = ((texel >> 11) & 31) * 255 / 31; g = ((texel >> 5) & 63) * 255 / 63; b = (texel & 31) * 255 / 31; break;
    case GR_TEXFMT_ARGB_1555: a = (texel & 0x8000) ? 255 : 0; r = ((texel >> 10) & 31) * 255 / 31; g = ((texel >> 5) & 31) * 255 / 31; b = (texel & 31) * 255 / 31; break;
    case GR_TEXFMT_ARGB_4444: a = ((texel >> 12) & 15) * 17; r = ((texel >> 8) & 15) * 17; g = ((texel >> 4) & 15) * 17; b = (texel & 15) * 17; break;
    case GR_TEXFMT_ALPHA_INTENSITY_88: a = (texel >> 8) & 0xff; r = g = b = texel & 0xff; break;
    case GR_TEXFMT_AP_88: {
      a = (texel >> 8) & 0xff; uint32_t p = palette ? palette[texel & 255] : 0; r = (p >> 16) & 255; g = (p >> 8) & 255; b = p & 255; break;
    }
    default: break;
  }
  return (a << 24) | (r << 16) | (g << 8) | b;
}

/* Fog table index to W: W = 2^(3 + index/4) / (8 - index%4). Stored as an integer in 1/256ths to stay free of floating point on the host path. */
static uint32_t glide_fog_index_to_w_x256(int index) {
  if (index < 0) index = 0;
  if (index > 63) index = 63;
  int group = index >> 2, frac = index & 3;
  uint32_t pow2 = 8u << group;      /* 2^(3 + group) */
  return (pow2 << 8) / (uint32_t)(8 - frac);
}

/* The fog value for a given W (the table's linearly interpolated entry, 0 = no fog, 255 = full fog), x256 fixed point W. */
static FxU8 glide_fog_for_w(const GrFog_t table[64], uint32_t w_x256) {
  /* Find the table segment: W(index) <= w < W(index + 1); the table maps W from 1 at index 0 up. Outside is full/no fog per the table's ends. */
  if (w_x256 <= glide_fog_index_to_w_x256(0)) return table[0];
  if (w_x256 >= glide_fog_index_to_w_x256(63)) return table[63];
  int lo = 0, hi = 63;
  while (hi - lo > 1) {
    int mid = (lo + hi) >> 1;
    if (glide_fog_index_to_w_x256(mid) <= w_x256) lo = mid; else hi = mid;
  }
  uint32_t w0 = glide_fog_index_to_w_x256(lo), w1 = glide_fog_index_to_w_x256(hi);
  uint32_t f = (uint32_t)(table[hi] - table[lo]) * 256u * (w_x256 - w0) / (w1 - w0);
  int v = (int)table[lo] + (int)(f >> 8);
  return (FxU8)(v < 0 ? 0 : v > 255 ? 255 : v);
}

/* The texture W given 1/W (`oow`): W = 1 / oow, clamped; returns W * 256. In a span, oow = 0 means infinitely far (W huge). */
static uint32_t glide_w_from_oow(float oow) {
  if (!(oow > 0.0f)) return 0x7fffffffu;
  float w = 1.0f / oow;
  if (w > 65000.0f) return 0x7fffffffu;
  return (uint32_t)(w * 256.0f);
}

/* Clip a line to the rectangle [minx,maxx] x [miny,maxy] (Liang-Barsky), with interpolated vertex fields. Returns 1 and writes a,b if any part is visible. */
static int glide_clip_line(const GrVertex *in0, const GrVertex *in1, float minx, float miny, float maxx, float maxy, GrVertex *a, GrVertex *b) {
  const float x0 = in0->x, y0 = in0->y, dx = in1->x - in0->x, dy = in1->y - in0->y;
  float t0 = 0.0f, t1 = 1.0f;
  const float p[4] = {-dx, dx, -dy, dy};
  const float q[4] = {x0 - minx, maxx - x0, y0 - miny, maxy - y0};
  for (int i = 0; i < 4; ++i) {
    if (p[i] == 0.0f) { if (q[i] < 0.0f) return 0; continue; }
    float r = q[i] / p[i];
    if (p[i] < 0.0f) { if (r > t1) return 0; if (r > t0) t0 = r; }
    else { if (r < t0) return 0; if (r < t1) t1 = r; }
  }
  if (t0 > t1) return 0;
  const unsigned char *s0 = (const unsigned char *)in0, *s1 = (const unsigned char *)in1;
  unsigned char *d0 = (unsigned char *)a, *d1 = (unsigned char *)b;
  for (unsigned i = 0; i < sizeof(GrVertex); i += 4) {
    const float v0 = *(const float *)(const void *)(s0 + i), v1 = *(const float *)(const void *)(s1 + i);
    *(float *)(void *)(d0 + i) = v0 + (v1 - v0) * t0;
    *(float *)(void *)(d1 + i) = v0 + (v1 - v0) * t1;
  }
  return 1;
}

/* The clipping of a triangle against the clip rectangle: up to 7 output vertices (Sutherland-Hodgman, each edge once). Returns the count. */
static int glide_clip_triangle(const GrVertex *in, int count, float minx, float miny, float maxx, float maxy, GrVertex *out) {
  GrVertex a[16], b[16];
  if (count > 8) count = 8;
  for (int i = 0; i < count; ++i) a[i] = in[i];
  const float edge[4][2] = {{minx, 0}, {0, miny}, {maxx, 0}, {0, maxy}};
  for (int e = 0; e < 4; ++e) {
    int n = 0;
    for (int i = 0; i < count; ++i) {
      const GrVertex *p = &a[i], *q = &a[(i + 1) % count];
      float pv = e == 0 ? p->x - edge[e][0] : e == 1 ? p->y - edge[e][1] : e == 2 ? edge[e][0] - p->x : edge[e][1] - p->y;
      float qv = e == 0 ? q->x - edge[e][0] : e == 1 ? q->y - edge[e][1] : e == 2 ? edge[e][0] - q->x : edge[e][1] - q->y;
      int pin = pv >= 0.0f, qin = qv >= 0.0f;
      if (pin && n < 16) b[n++] = *p;
      if (pin != qin && n < 16) {
        float t = pv / (pv - qv);
        const unsigned char *ps = (const unsigned char *)p, *qs = (const unsigned char *)q;
        unsigned char *ds = (unsigned char *)&b[n];
        for (unsigned k = 0; k < sizeof(GrVertex); k += 4) {
          float p0 = *(const float *)(const void *)(ps + k), q0 = *(const float *)(const void *)(qs + k);
          *(float *)(void *)(ds + k) = p0 + (q0 - p0) * t;
        }
        n++;
      }
    }
    count = n;
    for (int i = 0; i < count; ++i) a[i] = b[i];
    if (count < 3) return 0;
  }
  for (int i = 0; i < count; ++i) out[i] = a[i];
  return count;
}

/* RLE (guEncodeRLE16): rows of 16-bit pixels encoded as (length << 16) | pixel, lengths of 1..255 per run, 4-byte little-endian words. With `dst` NULL
 * returns the byte count needed. Returns the bytes written. */
static int glide_encode_rle16(void *dst, const void *src, FxU32 width, FxU32 height) {
  const FxU16 *in = (const FxU16 *)src;
  FxU32 *out = (FxU32 *)dst;
  int words = 0;
  for (FxU32 y = 0; y < height; ++y) {
    FxU32 x = 0;
    while (x < width) {
      FxU16 pixel = in[y * width + x];
      FxU32 run = 1;
      while (x + run < width && run < 255 && in[y * width + x + run] == pixel) ++run;
      if (out) *out++ = (run << 16) | pixel;
      words++;
      x += run;
    }
  }
  return words * 4;
}

/* 3df header: parse the text lines (`3df v1 RGB332 ...`). Returns 1 and fills `out` when the header names a valid Glide format and LOD range. */
static int glide_parse_3df_header(const char *header, Gu3dfInfo *out) {
  /* The four lines of a 3df header are joined by spaces: "3df v<version> <formatname> lod range: <small> <large> aspect ratio: <aw> <ah>" */
  char flat[256];
  unsigned n = 0;
  for (unsigned i = 0; header[i] && n + 1 < sizeof flat; ++i) flat[n++] = (header[i] == '\n' || header[i] == '\r' || header[i] == '\t') ? ' ' : header[i];
  flat[n] = 0;
  int version = 0, smallLod = -1, largeLod = -1, aw = 0, ah = 0;
  char fmtName[32] = {0};
  if (flat[0] != '3' || flat[1] != 'd' || flat[2] != 'f') return 0;
  int pos = 0;
  /* tokens */
  const char *p = flat;
  while (*p == ' ') ++p;
  if (p[0] == '3' && p[1] == 'd' && p[2] == 'f') p += 3;
  while (*p == ' ') ++p;
  if (*p == 'v' || *p == 'V') ++p;
  int k = 0;
  while (*p >= '0' && *p <= '9' && k < 8) { version = version * 10 + (*p - '0'); ++p; ++k; }
  while (*p == ' ') ++p;
  k = 0;
  while (*p && *p != ' ' && k < (int)sizeof fmtName - 1) fmtName[k++] = *p++;
  fmtName[k] = 0;
  /* Find "lod range:" */
  const char *lodTag = 0;
  for (const char *s = p; *s; ++s) {
    if ((s[0] == 'l' || s[0] == 'L') && (s[1] == 'o' || s[1] == 'O') && (s[2] == 'd' || s[2] == 'D')) { lodTag = s; break; }
  }
  if (!lodTag) return 0;
  p = lodTag;
  while (*p && *p != ':') ++p;
  if (*p == ':') ++p;
  while (*p == ' ') ++p;
  if (!(*p >= '0' && *p <= '9')) return 0;
  while (*p >= '0' && *p <= '9') { smallLod = (smallLod < 0 ? 0 : smallLod * 10) + (*p - '0'); ++p; }
  while (*p == ' ') ++p;
  if (!(*p >= '0' && *p <= '9')) return 0;
  largeLod = 0;
  while (*p >= '0' && *p <= '9') { largeLod = largeLod * 10 + (*p - '0'); ++p; }
  const char *aspTag = 0;
  for (const char *s = p; *s; ++s) {
    if ((s[0] == 'a' || s[0] == 'A') && (s[1] == 's' || s[1] == 'S') && (s[2] == 'p' || s[2] == 'P')) { aspTag = s; break; }
  }
  if (!aspTag) return 0;
  p = aspTag;
  while (*p && *p != ':') ++p;
  if (*p == ':') ++p;
  while (*p == ' ') ++p;
  if (!(*p >= '0' && *p <= '9')) return 0;
  while (*p >= '0' && *p <= '9') { aw = aw * 10 + (*p - '0'); ++p; }
  while (*p == ' ') ++p;
  if (!(*p >= '0' && *p <= '9')) return 0;
  while (*p >= '0' && *p <= '9') { ah = ah * 10 + (*p - '0'); ++p; }
  (void)version; (void)pos;
  int format = -1;
  if (!fmtName[0]) return 0;
  /* The names the 3df tools wrote: RGB332, YIQ422, ALPHA8, INTENSITY8, AI44, P8, ARGB8332, AYIQ8422, RGB565, ARGB1555, ARGB4444, AI88, AP88. */
  static const struct { const char *name; int format; } names[] = {
    {"I8", GR_TEXFMT_INTENSITY_8}, {"A8", GR_TEXFMT_ALPHA_8}, {"AI44", GR_TEXFMT_ALPHA_INTENSITY_44}, {"YIQ", GR_TEXFMT_YIQ_422},
    {"YIQ422", GR_TEXFMT_YIQ_422}, {"RGB332", GR_TEXFMT_RGB_332}, {"RGB565", GR_TEXFMT_RGB_565}, {"ARGB8332", GR_TEXFMT_ARGB_8332},
    {"ARGB1555", GR_TEXFMT_ARGB_1555}, {"AYIQ8422", GR_TEXFMT_AYIQ_8422}, {"ARGB4444", GR_TEXFMT_ARGB_4444}, {"AI88", GR_TEXFMT_ALPHA_INTENSITY_88},
    {"P8", GR_TEXFMT_P_8}, {"AP88", GR_TEXFMT_AP_88}, {"INTENSITY8", GR_TEXFMT_INTENSITY_8}, {"ALPHA8", GR_TEXFMT_ALPHA_8},
  };
  for (unsigned i = 0; i < sizeof names / sizeof names[0]; ++i) {
    const char *a = fmtName, *b = names[i].name;
    int eq = 1;
    while (*a && *b) { char ca = *a >= 'a' && *a <= 'z' ? *a - 32 : *a; if (ca != *b) { eq = 0; break; } ++a; ++b; }
    if (eq && !*a && !*b) { format = names[i].format; break; }
  }
  int smallIdx = -1, largeIdx = -1;
  for (int l = 0; l <= 8; ++l) {
    int pixels = 256 >> l;
    if (pixels == smallLod) smallIdx = l;
    if (pixels == largeLod) largeIdx = l;
  }
  if (smallIdx < 0) smallIdx = smallLod;
  if (largeIdx < 0) largeIdx = largeLod;
  smallLod = smallIdx; largeLod = largeIdx;
  if (format < 0 || smallLod < 0 || smallLod > 8 || largeLod < 0 || largeLod > 8 || smallLod < largeLod) return 0;
  int aspect = -1;
  if (aw == 8 && ah == 1) aspect = GR_ASPECT_8x1; else if (aw == 4 && ah == 1) aspect = GR_ASPECT_4x1;
  else if (aw == 2 && ah == 1) aspect = GR_ASPECT_2x1; else if (aw == 1 && ah == 1) aspect = GR_ASPECT_1x1;
  else if (aw == 1 && ah == 2) aspect = GR_ASPECT_1x2; else if (aw == 1 && ah == 4) aspect = GR_ASPECT_1x4;
  else if (aw == 1 && ah == 8) aspect = GR_ASPECT_1x8;
  if (aspect < 0) return 0;
  if (out) {
    out->header.width = glide_wh[aspect][largeLod].w;
    out->header.height = glide_wh[aspect][largeLod].h;
    out->header.small_lod = smallLod;
    out->header.large_lod = largeLod;
    out->header.aspect_ratio = aspect;
    out->header.format = format;
    out->mem_required = glide_tex_mem_required(smallLod, largeLod, aspect, format, GR_MIPMAPLEVELMASK_BOTH);
  }
  return 1;
}

#endif
