/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 */

/* glide2x.dll: textures (TMUs), guTex*, the 3df file loader and RLE. Included by glide2x.c. */

static int glide_tmu_ok(GrChipID_t tmu) { return tmu == GR_TMU0 || tmu == GR_TMU1 || tmu == GR_TMU2; }

EXPORT FxU32 FX_CALL grTexCalcMemRequired(GrLOD_t small, GrLOD_t large, GrAspectRatio_t aspect, GrTextureFormat_t format) {
  return glide_tex_mem_required(small, large, aspect, format, GR_MIPMAPLEVELMASK_BOTH);
}
EXPORT FxU32 FX_CALL grTexTextureMemRequired(FxU32 evenOdd, GrTexInfo *info) {
  if (!info) return 0;
  return glide_tex_mem_required(info->smallLod, info->largeLod, info->aspectRatio, info->format, evenOdd);
}
EXPORT FxU32 FX_CALL grTexMinAddress(GrChipID_t tmu) { return glide_tmu_ok(tmu) ? 0 : 0; }
EXPORT FxU32 FX_CALL grTexMaxAddress(GrChipID_t tmu) { return glide_tmu_ok(tmu) ? GLIDE_TEX_MEM_SIZE - 8u : 0; }

EXPORT void FX_CALL grTexNCCTable(GrChipID_t tmu, GrNCCTable_t table) {
  if (!glide_tmu_ok(tmu) || tmu == GR_TMU2) return;
  g.tmu[tmu].ncc = table ? 1 : 0;
}
EXPORT void FX_CALL grTexSource(GrChipID_t tmu, FxU32 startAddress, FxU32 evenOdd, GrTexInfo *info) {
  if (!glide_tmu_ok(tmu) || tmu == GR_TMU2 || !info) return;
  if (evenOdd == 0 || evenOdd > GR_MIPMAPLEVELMASK_BOTH) return;
  FxU32 need = grTexTextureMemRequired(evenOdd, info);
  if (startAddress >= GLIDE_TEX_MEM_SIZE || need > GLIDE_TEX_MEM_SIZE || startAddress > GLIDE_TEX_MEM_SIZE - need) return;
  GlideTmuState *t = &g.tmu[tmu];
  t->has_source = FXTRUE;
  t->source_address = startAddress;
  t->source_evenodd = evenOdd;
  t->source_info = *info;
  t->source_info.data = NULL;
  t->bound_tex = NULL;
}
EXPORT void FX_CALL grTexClampMode(GrChipID_t tmu, GrTextureClampMode_t s, GrTextureClampMode_t t) {
  if (!glide_tmu_ok(tmu) || tmu == GR_TMU2) return;
  g.tmu[tmu].clamp_s = s == GR_TEXTURECLAMP_CLAMP ? GR_TEXTURECLAMP_CLAMP : GR_TEXTURECLAMP_WRAP;
  g.tmu[tmu].clamp_t = t == GR_TEXTURECLAMP_CLAMP ? GR_TEXTURECLAMP_CLAMP : GR_TEXTURECLAMP_WRAP;
}
EXPORT void FX_CALL grTexCombine(GrChipID_t tmu, GrCombineFunction_t rgb_function, GrCombineFactor_t rgb_factor, GrCombineFunction_t alpha_function,
                                 GrCombineFactor_t alpha_factor, FxBool rgb_invert, FxBool alpha_invert) {
  if (!glide_tmu_ok(tmu) || tmu == GR_TMU2) return;
  if (rgb_function < GR_COMBINE_FUNCTION_ZERO || rgb_function > GR_COMBINE_FUNCTION_SCALE_MINUS_LOCAL_ADD_LOCAL_ALPHA) return;
  if (alpha_function < GR_COMBINE_FUNCTION_ZERO || alpha_function > GR_COMBINE_FUNCTION_SCALE_MINUS_LOCAL_ADD_LOCAL_ALPHA) return;
  GlideTmuState *t = &g.tmu[tmu];
  t->rgb_func = rgb_function; t->rgb_factor = rgb_factor; t->rgb_invert = rgb_invert != 0;
  t->alpha_func = alpha_function; t->alpha_factor = alpha_factor; t->alpha_invert = alpha_invert != 0;
}
EXPORT void FX_CALL grTexCombineFunction(GrChipID_t tmu, GrTextureCombineFnc_t fnc) {
  if (!glide_tmu_ok(tmu) || tmu == GR_TMU2) return;
  switch (fnc) {
    case GR_TEXTURECOMBINE_ZERO:
      grTexCombine(tmu, GR_COMBINE_FUNCTION_ZERO, GR_COMBINE_FACTOR_ZERO, GR_COMBINE_FUNCTION_ZERO, GR_COMBINE_FACTOR_ZERO, FXFALSE, FXFALSE); break;
    case GR_TEXTURECOMBINE_DECAL:
      grTexCombine(tmu, GR_COMBINE_FUNCTION_LOCAL, GR_COMBINE_FACTOR_NONE, GR_COMBINE_FUNCTION_LOCAL, GR_COMBINE_FACTOR_NONE, FXFALSE, FXFALSE); break;
    case GR_TEXTURECOMBINE_OTHER:
      grTexCombine(tmu, GR_COMBINE_FUNCTION_SCALE_OTHER, GR_COMBINE_FACTOR_ONE, GR_COMBINE_FUNCTION_SCALE_OTHER, GR_COMBINE_FACTOR_ONE, FXFALSE, FXFALSE); break;
    case GR_TEXTURECOMBINE_ADD:
      grTexCombine(tmu, GR_COMBINE_FUNCTION_SCALE_OTHER_ADD_LOCAL, GR_COMBINE_FACTOR_ONE, GR_COMBINE_FUNCTION_SCALE_OTHER_ADD_LOCAL, GR_COMBINE_FACTOR_ONE, FXFALSE, FXFALSE); break;
    case GR_TEXTURECOMBINE_MULTIPLY:
      grTexCombine(tmu, GR_COMBINE_FUNCTION_SCALE_OTHER, GR_COMBINE_FACTOR_LOCAL, GR_COMBINE_FUNCTION_SCALE_OTHER, GR_COMBINE_FACTOR_LOCAL, FXFALSE, FXFALSE); break;
    case GR_TEXTURECOMBINE_SUBTRACT:
      grTexCombine(tmu, GR_COMBINE_FUNCTION_SCALE_OTHER_MINUS_LOCAL, GR_COMBINE_FACTOR_ONE, GR_COMBINE_FUNCTION_SCALE_OTHER_MINUS_LOCAL, GR_COMBINE_FACTOR_ONE, FXFALSE, FXFALSE); break;
    case GR_TEXTURECOMBINE_DETAIL:
      grTexCombine(tmu, GR_COMBINE_FUNCTION_SCALE_OTHER, GR_COMBINE_FACTOR_LOCAL_ALPHA, GR_COMBINE_FUNCTION_SCALE_OTHER, GR_COMBINE_FACTOR_LOCAL_ALPHA, FXFALSE, FXFALSE); break;
    case GR_TEXTURECOMBINE_DETAIL_OTHER:
      grTexCombine(tmu, GR_COMBINE_FUNCTION_SCALE_OTHER, GR_COMBINE_FACTOR_OTHER_ALPHA, GR_COMBINE_FUNCTION_SCALE_OTHER, GR_COMBINE_FACTOR_OTHER_ALPHA, FXFALSE, FXFALSE); break;
    case GR_TEXTURECOMBINE_TRILINEAR_ODD:
    case GR_TEXTURECOMBINE_TRILINEAR_EVEN:
      grTexCombine(tmu, GR_COMBINE_FUNCTION_LOCAL, GR_COMBINE_FACTOR_NONE, GR_COMBINE_FUNCTION_LOCAL, GR_COMBINE_FACTOR_NONE, FXFALSE, FXFALSE); break;
    case GR_TEXTURECOMBINE_ONE:
      grTexCombine(tmu, GR_COMBINE_FUNCTION_LOCAL, GR_COMBINE_FACTOR_ONE, GR_COMBINE_FUNCTION_LOCAL, GR_COMBINE_FACTOR_ONE, FXFALSE, FXFALSE); break;
    default: break;
  }
}
EXPORT void FX_CALL grTexDetailControl(GrChipID_t tmu, int lodBias, FxU8 detailScale, float detailMax) {
  if (!glide_tmu_ok(tmu) || tmu == GR_TMU2) return;
  if (lodBias < -32 || lodBias > 31 || detailScale > 7 || detailMax < 0.0f || detailMax > 1.0f) return;
  g.tmu[tmu].detail_bias = lodBias; g.tmu[tmu].detail_scale = detailScale; g.tmu[tmu].detail_max = detailMax;
}
EXPORT void FX_CALL grTexFilterMode(GrChipID_t tmu, GrTextureFilterMode_t minfilter, GrTextureFilterMode_t magfilter) {
  if (!glide_tmu_ok(tmu) || tmu == GR_TMU2) return;
  g.tmu[tmu].minfilter = minfilter == GR_TEXTUREFILTER_BILINEAR ? GR_TEXTUREFILTER_BILINEAR : GR_TEXTUREFILTER_POINT_SAMPLED;
  g.tmu[tmu].magfilter = magfilter == GR_TEXTUREFILTER_BILINEAR ? GR_TEXTUREFILTER_BILINEAR : GR_TEXTUREFILTER_POINT_SAMPLED;
}
EXPORT void FX_CALL grTexLodBiasValue(GrChipID_t tmu, float bias) {
  if (!glide_tmu_ok(tmu) || tmu == GR_TMU2) return;
  g.tmu[tmu].lodbias = bias;
}

static void glide_download_begin(GrChipID_t tmu, FxU32 startAddress, GrTexInfo *info, FxU32 evenOdd) {
  GlideTmuState *t = &g.tmu[tmu];
  FxU32 need = glide_tex_mem_required(info->smallLod, info->largeLod, info->aspectRatio, info->format, evenOdd);
  glide_entry_invalidate_overlapping(t, startAddress, need);
}

EXPORT void FX_CALL grTexDownloadMipMapLevel(GrChipID_t tmu, FxU32 startAddress, GrLOD_t thisLod, GrLOD_t largeLod, GrAspectRatio_t aspect,
                                              GrTextureFormat_t format, FxU32 evenOdd, void *data) {
  if (!glide_tmu_ok(tmu) || tmu == GR_TMU2 || !data) return;
  if (thisLod < largeLod || thisLod > 8 || largeLod < 0 || largeLod > 8) return;
  if (aspect < 0 || aspect > 6 || format < 0 || format > 14) return;
  if (evenOdd == 0 || evenOdd > GR_MIPMAPLEVELMASK_BOTH) return;
  GrTexInfo info;
  info.smallLod = thisLod; info.largeLod = largeLod; info.aspectRatio = aspect; info.format = format; info.data = NULL;
  FxU32 need = glide_tex_mem_required(thisLod, largeLod, aspect, format, evenOdd);
  if (startAddress >= GLIDE_TEX_MEM_SIZE || need > GLIDE_TEX_MEM_SIZE || startAddress > GLIDE_TEX_MEM_SIZE - need) return;
  GlideTmuState *t = &g.tmu[tmu];
  glide_entry_invalidate_overlapping(t, startAddress, need);
  /* The entry describes the whole chain; keep the existing entry if its start address matches. */
  GlideTexEntry *e = NULL;
  for (int i = 0; i < GLIDE_TEX_ENTRIES; ++i) if (t->entries[i].used && t->entries[i].startAddress == startAddress) { e = &t->entries[i]; break; }
  if (e) {
    e->info.smallLod = thisLod; e->info.largeLod = largeLod; e->info.aspectRatio = aspect; e->info.format = format;
    e->evenOdd = evenOdd;
  } else {
    e = glide_entry(t, startAddress, &info, evenOdd, 1);
  }
  if (!e) return;
  int w = glide_wh[aspect][thisLod].w, h = glide_wh[aspect][thisLod].h;
  glide_entry_level(e, thisLod, data, w, h);
}
EXPORT void FX_CALL grTexDownloadMipMapLevelPartial(GrChipID_t tmu, FxU32 startAddress, GrLOD_t thisLod, GrLOD_t largeLod, GrAspectRatio_t aspect,
                                                     GrTextureFormat_t format, FxU32 evenOdd, void *data, int start, int end) {
  if (!glide_tmu_ok(tmu) || tmu == GR_TMU2 || !data) return;
  if (thisLod < largeLod || thisLod > 8 || largeLod < 0 || largeLod > 8) return;
  if (aspect < 0 || aspect > 6 || format < 0 || format > 14) return;
  if (evenOdd == 0 || evenOdd > GR_MIPMAPLEVELMASK_BOTH) return;
  GrTexInfo info = {thisLod, largeLod, aspect, format, NULL};
  FxU32 need = glide_tex_mem_required(thisLod, largeLod, aspect, format, evenOdd);
  if (startAddress >= GLIDE_TEX_MEM_SIZE || need > GLIDE_TEX_MEM_SIZE || startAddress > GLIDE_TEX_MEM_SIZE - need) return;
  GlideTmuState *t = &g.tmu[tmu];
  glide_entry_invalidate_overlapping(t, startAddress, need);
  GlideTexEntry *e = NULL;
  for (int i = 0; i < GLIDE_TEX_ENTRIES; ++i) if (t->entries[i].used && t->entries[i].startAddress == startAddress) { e = &t->entries[i]; break; }
  if (!e) e = glide_entry(t, startAddress, &info, evenOdd, 1);
  if (!e) return;
  e->info.smallLod = thisLod; e->info.largeLod = largeLod; e->info.aspectRatio = aspect; e->info.format = format; e->evenOdd = evenOdd;
  int w = glide_wh[aspect][thisLod].w, h = glide_wh[aspect][thisLod].h;
  if (start < 0) start = 0;
  if (end >= h) end = h - 1;
  if (end < start) return;
  GlideLevel *lv = &e->level[thisLod];
  if (!lv->valid || lv->width != w || lv->height != h) {
    FxU8 *copy = mem_alloc((SIZE_T)w * h * (glide_format_16bit(format) ? 2u : 1u));
    if (!copy) return;
    memset(copy, 0, (SIZE_T)w * h * (glide_format_16bit(format) ? 2u : 1u));
    mem_free(lv->data);
    lv->data = copy; lv->valid = 1; lv->width = w; lv->height = h;
  }
  size_t pixel = glide_format_16bit(format) ? 2u : 1u;
  const FxU8 *src = (const FxU8 *)data;
  for (int row = start; row <= end; ++row) {
    memcpy(lv->data + (SIZE_T)row * w * pixel, src + (SIZE_T)row * w * pixel, (SIZE_T)w * pixel);
  }
  e->dirty = 1;
}
EXPORT void FX_CALL grTexDownloadMipMap(GrChipID_t tmu, FxU32 startAddress, FxU32 evenOdd, GrTexInfo *info) {
  if (!glide_tmu_ok(tmu) || tmu == GR_TMU2 || !info || !info->data) return;
  int small = info->smallLod, large = info->largeLod, aspect = info->aspectRatio, format = info->format;
  if (small < 0 || small > 8 || large < 0 || large > 8 || small < large || aspect < 0 || aspect > 6 || format < 0 || format > 14) return;
  if (evenOdd == 0 || evenOdd > GR_MIPMAPLEVELMASK_BOTH) return;
  FxU32 need = glide_tex_mem_required(small, large, aspect, format, evenOdd);
  if (startAddress >= GLIDE_TEX_MEM_SIZE || need > GLIDE_TEX_MEM_SIZE || startAddress > GLIDE_TEX_MEM_SIZE - need) return;
  GlideTmuState *t = &g.tmu[tmu];
  glide_entry_invalidate_overlapping(t, startAddress, need);
  GrTexInfo stored = *info; stored.data = NULL;
  GlideTexEntry *e = glide_entry(t, startAddress, &stored, evenOdd, 1);
  if (!e) return;
  e->info = stored;
  e->evenOdd = evenOdd;
  const FxU8 *src = (const FxU8 *)info->data;
  size_t pixel = glide_format_16bit(format) ? 2u : 1u;
  for (int lod = large; lod <= small; ++lod) {
    if (evenOdd != GR_MIPMAPLEVELMASK_BOTH && ((lod & 1) != (evenOdd == GR_MIPMAPLEVELMASK_EVEN ? 0 : 1))) continue;
    int w = glide_wh[aspect][lod].w, h = glide_wh[aspect][lod].h;
    size_t bytes = (size_t)w * h * pixel;
    FxU8 *copy = mem_alloc(bytes < 8 ? 8 : bytes);
    if (!copy) return;
    memset(copy, 0, bytes < 8 ? 8 : bytes);
    memcpy(copy, src, bytes);
    GlideLevel *lv = &e->level[lod];
    mem_free(lv->data);
    lv->data = copy; lv->valid = 1; lv->width = w; lv->height = h;
    src += bytes;
  }
  e->dirty = 1;
}

static void glide_download_table(GrChipID_t tmu, GrTexTable_t type, void *data, int start, int end) {
  if (!glide_tmu_ok(tmu) || tmu == GR_TMU2 || !data) return;
  GlideTmuState *t = &g.tmu[tmu];
  if (type == GR_TEXTABLE_PALETTE) {
    if (start < 0) start = 0;
    if (end > 255) end = 255;
    GuTexPalette *pal = (GuTexPalette *)data;
    for (int i = start; i <= end; ++i) t->palette.data[i] = pal->data[i];
    t->palette_generation++;
    for (int i = 0; i < GLIDE_TEX_ENTRIES; ++i) if (t->entries[i].used) t->entries[i].dirty = 1;
  } else if (type == GR_TEXTABLE_NCC0 || type == GR_TEXTABLE_NCC1) {
    GuNccTable *ncc = (GuNccTable *)data;
    if (type == GR_TEXTABLE_NCC0) t->ncc0 = *ncc; else t->ncc1 = *ncc;
  }
}
EXPORT void FX_CALL grTexDownloadTable(GrChipID_t tmu, GrTexTable_t type, void *data) { glide_download_table(tmu, type, data, 0, type == GR_TEXTABLE_PALETTE ? 255 : 11); }
EXPORT void FX_CALL grTexDownloadTablePartial(GrChipID_t tmu, GrTexTable_t type, void *data, int start, int end) { glide_download_table(tmu, type, data, start, end); }
EXPORT void FX_CALL grTexMipMapMode(GrChipID_t tmu, GrMipMapMode_t mode, FxBool lodBlend) {
  if (!glide_tmu_ok(tmu) || tmu == GR_TMU2) return;
  if (mode < GR_MIPMAP_DISABLE || mode > GR_MIPMAP_NEAREST_DITHER) return;
  g.tmu[tmu].mmap = mode;
  g.tmu[tmu].lodblend = lodBlend != 0;
}
EXPORT void FX_CALL grTexMultibase(GrChipID_t tmu, FxBool enable) {
  if (!glide_tmu_ok(tmu) || tmu == GR_TMU2) return;
  g.tmu[tmu].multibase = enable != 0;
}
EXPORT void FX_CALL grTexMultibaseAddress(GrChipID_t tmu, GrTexBaseRange_t range, FxU32 startAddress, FxU32 evenOdd, GrTexInfo *info) {
  if (!glide_tmu_ok(tmu) || tmu == GR_TMU2 || !info || range > GR_TEXBASE_32_TO_1 || evenOdd == 0 || evenOdd > GR_MIPMAPLEVELMASK_BOTH) return;
  if (startAddress >= GLIDE_TEX_MEM_SIZE) return;
  GlideTmuState *t = &g.tmu[tmu];
  t->multibase_addr[range] = startAddress;
  t->multibase_evenodd[range] = evenOdd;
  t->multibase_info[range] = *info;
  t->multibase_info[range].data = NULL;
}

/* RLE decode: bmData holds 16-bit palette indices RLE-encoded per row (the RLE16 format: runs of (length<<16)|pixel, rows padded to 4 bytes,
   preceded by row offsets in words). Decode the requested window into a P8 level and download it. */
EXPORT void FX_CALL ConvertAndDownloadRle(GrChipID_t tmu, FxU32 startAddress, GrLOD_t thisLod, GrLOD_t largeLod, GrAspectRatio_t aspect,
                                           GrTextureFormat_t format, FxU32 evenOdd, FxU8 *bmData, long bmH, FxU32 u0, FxU32 v0, FxU32 width,
                                           FxU32 height, FxU32 destWidth, FxU32 destHeight, FxU16 *tlut) {
  if (!glide_tmu_ok(tmu) || tmu == GR_TMU2 || !bmData || !tlut) return;
  if (thisLod < largeLod || thisLod > 8 || largeLod < 0 || largeLod > 8 || aspect < 0 || aspect > 6 || format < 0 || format > 14) return;
  if (evenOdd == 0 || evenOdd > GR_MIPMAPLEVELMASK_BOTH) return;
  int w = (int)destWidth, h = (int)destHeight;
  if (w <= 0 || h <= 0 || w > 256 || h > 256) return;
  int sixteen = glide_format_16bit(format);
  size_t pixbytes = sixteen ? 2u : 1u;
  FxU8 *pixels = mem_alloc((SIZE_T)w * h * pixbytes);
  if (!pixels) return;
  memset(pixels, 0, (SIZE_T)w * h * pixbytes);
  /* bmData: the 3df movie RLE packet stream is rows of 32-bit words (length << 16) | pixel16. Decode row by row, clipped to the
     requested window u0..u0+width, v0..v0+height into the destination level (destWidth x destHeight). Rows start at bmData. */
  const FxU32 *words = (const FxU32 *)bmData;
  long rows = bmH > 0 ? bmH : (long)h;
  (void)width; (void)height;
  for (long row = 0; row < rows && (FxU32)(v0 + (FxU32)row) < (FxU32)h; ++row) {
    FxU32 yy = v0 + (FxU32)row;
    if (yy >= (FxU32)h) break;
    int x = 0;
    while (x < w) {
      FxU32 word = *words++;
      FxU32 len = word >> 16;
      FxU16 idx = (FxU16)(word & 0xFFFF);
      if (len == 0) len = 1;
      for (FxU32 k = 0; k < len && x < w; ++k) {
        if (sixteen) ((FxU16 *)pixels)[(size_t)yy * w + (size_t)x++] = idx;
        else pixels[(size_t)yy * w + (size_t)x++] = (FxU8)(idx & 255);
      }
    }
  }
  (void)u0;
  GlideTmuState *t = &g.tmu[tmu];
  for (int i = 0; i < 256; ++i) t->palette.data[i] = tlut[i];
  t->palette_generation++;
  GrTexInfo info = {thisLod, largeLod, aspect, format, NULL};
  FxU32 need = glide_tex_mem_required(thisLod, largeLod, aspect, format, evenOdd);
  if (startAddress < GLIDE_TEX_MEM_SIZE && need <= GLIDE_TEX_MEM_SIZE && startAddress <= GLIDE_TEX_MEM_SIZE - need) {
    glide_entry_invalidate_overlapping(t, startAddress, need);
    GlideTexEntry *e = glide_entry(t, startAddress, &info, evenOdd, 1);
    if (e) {
      e->info = info;
      e->evenOdd = evenOdd;
      glide_entry_level(e, thisLod, pixels, w, h);
      e->dirty = 1;
    }
  }
  mem_free(pixels);
}

/* ---- guTex* (utility texture memory manager) --------------------------------------------------------------------------------------------- */

typedef struct GlideGuTex {
  FxBool used;
  GrMipMapInfo info;
  int alloc_base[2];
  FxBool guard[2];
} GlideGuTex;
static GlideGuTex g_gutex[64];
static GrMipMapId_t g_gutex_current[2] = {GR_NULL_MIPMAP_HANDLE, GR_NULL_MIPMAP_HANDLE};
static FxU32 g_gutex_next[2];

static void glide_gutex_reset_tmu(int tmu) {
  g_gutex_next[tmu] = 0;
  for (int i = 0; i < 64; ++i) if (g_gutex[i].used && g_gutex[i].info.tmu == tmu) g_gutex[i].used = FXFALSE;
}
static FxU32 glide_gutex_used(int tmu) {
  FxU32 end = 0;
  for (int i = 0; i < 64; ++i) {
    if (!g_gutex[i].used || g_gutex[i].info.tmu != tmu || !g_gutex[i].guard[tmu]) continue;
    FxU32 base = (FxU32)g_gutex[i].info.tmu_base_address;
    FxU32 size = grTexTextureMemRequired(g_gutex[i].info.odd_even_mask, (GrTexInfo *)&(GrTexInfo){g_gutex[i].info.lod_min, g_gutex[i].info.lod_max,
                                                                                                      g_gutex[i].info.aspect_ratio, g_gutex[i].info.format, NULL});
    if (base + size > end) end = base + size;
  }
  return end;
}

EXPORT GrMipMapId_t FX_CALL guTexAllocateMemory(GrChipID_t tmu, FxU8 oddEvenMask, int width, int height, GrTextureFormat_t format,
                                                 GrMipMapMode_t mmMode, GrLOD_t smallestLod, GrLOD_t largestLod, GrAspectRatio_t aspect,
                                                 GrTextureClampMode_t sClamp, GrTextureClampMode_t tClamp, GrTextureFilterMode_t minfilter,
                                                 GrTextureFilterMode_t magfilter, float lodBias, FxBool trilinear) {
  if (tmu != GR_TMU0 && tmu != GR_TMU1) return GR_NULL_MIPMAP_HANDLE;
  if (smallestLod < 1 || smallestLod > 8 || largestLod < 0 || largestLod > 8 || smallestLod < largestLod || aspect < 0 || aspect > 6 || format < 0 || format > 14)
    return GR_NULL_MIPMAP_HANDLE;
  if (oddEvenMask == 0 || oddEvenMask > GR_MIPMAPLEVELMASK_BOTH) oddEvenMask = GR_MIPMAPLEVELMASK_BOTH;
  (void)width; (void)height;
  FxU32 size = grTexCalcMemRequired(smallestLod, largestLod, aspect, format);
  FxU32 base = (glide_gutex_used(tmu) + 7u) & ~7u;
  if (size > GLIDE_TEX_MEM_SIZE || base > GLIDE_TEX_MEM_SIZE - size) return GR_NULL_MIPMAP_HANDLE;
  int slot = -1;
  for (int i = 0; i < 64; ++i) if (!g_gutex[i].used) { slot = i; break; }
  if (slot < 0) return GR_NULL_MIPMAP_HANDLE;
  GlideGuTex *e = &g_gutex[slot];
  memset(e, 0, sizeof *e);
  e->used = FXTRUE;
  int aw = glide_wh[aspect][largestLod].w, ah = glide_wh[aspect][largestLod].h;
  e->info.sst = 0; e->info.valid = FXTRUE;
  e->info.width = width ? width : aw; e->info.height = height ? height : ah;
  e->info.aspect_ratio = aspect; e->info.data = NULL;
  e->info.format = format; e->info.mipmap_mode = mmMode;
  e->info.magfilter_mode = magfilter; e->info.minfilter_mode = minfilter;
  e->info.s_clamp_mode = sClamp; e->info.t_clamp_mode = tClamp;
  e->info.tLOD = 0; e->info.tTextureMode = 0; e->info.lod_bias = (FxU32)(lodBias * 16.0f);
  e->info.lod_min = smallestLod; e->info.lod_max = largestLod;
  e->info.tmu = tmu; e->info.odd_even_mask = oddEvenMask;
  e->info.tmu_base_address = base;
  e->info.trilinear = trilinear != 0;
  for (int i = 0; i < 12; ++i) e->info.ncc_table.packed_data[i] = 0;
  e->guard[tmu] = FXTRUE;
  return (GrMipMapId_t)(slot + 1);
}

EXPORT FxBool FX_CALL guTexChangeAttributes(GrMipMapId_t mmid, int width, int height, GrTextureFormat_t format, GrMipMapMode_t mmMode,
                                             GrLOD_t smallestLod, GrLOD_t largestLod, GrAspectRatio_t aspect, GrTextureClampMode_t sClamp,
                                             GrTextureClampMode_t tClamp, GrTextureFilterMode_t minfilter, GrTextureFilterMode_t magfilter) {
  if (mmid == GR_NULL_MIPMAP_HANDLE || mmid < 1 || mmid > 64) return FXFALSE;
  GlideGuTex *e = &g_gutex[mmid - 1];
  if (!e->used) return FXFALSE;
  if (smallestLod < 1 || smallestLod > 8 || largestLod < 0 || largestLod > 8 || smallestLod < largestLod || aspect < 0 || aspect > 6 || format < 0 || format > 14)
    return FXFALSE;
  FxU32 need = grTexCalcMemRequired(smallestLod, largestLod, aspect, format);
  FxU32 base = e->info.tmu_base_address;
  if (need > GLIDE_TEX_MEM_SIZE || base > GLIDE_TEX_MEM_SIZE - need) return FXFALSE;
  e->info.width = width ? width : glide_wh[aspect][largestLod].w;
  e->info.height = height ? height : glide_wh[aspect][largestLod].h;
  e->info.format = format; e->info.mipmap_mode = mmMode; e->info.lod_min = smallestLod; e->info.lod_max = largestLod;
  e->info.aspect_ratio = aspect; e->info.s_clamp_mode = sClamp; e->info.t_clamp_mode = tClamp;
  e->info.minfilter_mode = minfilter; e->info.magfilter_mode = magfilter;
  return FXTRUE;
}
EXPORT void FX_CALL guTexCombineFunction(GrChipID_t tmu, GrTextureCombineFnc_t fnc) { grTexCombineFunction(tmu, fnc); }
EXPORT GrMipMapId_t FX_CALL guTexGetCurrentMipMap(GrChipID_t tmu) { return (tmu == GR_TMU0 || tmu == GR_TMU1) ? g_gutex_current[tmu] : GR_NULL_MIPMAP_HANDLE; }
EXPORT GrMipMapInfo *FX_CALL guTexGetMipMapInfo(GrMipMapId_t mmid) {
  if (mmid == GR_NULL_MIPMAP_HANDLE || mmid < 1 || mmid > 64 || !g_gutex[mmid - 1].used) return NULL;
  return &g_gutex[mmid - 1].info;
}
EXPORT FxU32 FX_CALL guTexMemQueryAvail(GrChipID_t tmu) {
  if (tmu != GR_TMU0 && tmu != GR_TMU1) return 0;
  FxU32 used = glide_gutex_used(tmu);
  return used < GLIDE_TEX_MEM_SIZE ? GLIDE_TEX_MEM_SIZE - used : 0;
}
EXPORT void FX_CALL guTexMemReset(void) {
  memset(g_gutex, 0, sizeof g_gutex);
  g_gutex_current[0] = g_gutex_current[1] = GR_NULL_MIPMAP_HANDLE;
  g_gutex_next[0] = g_gutex_next[1] = 0;
}
EXPORT void FX_CALL guTexDownloadMipMap(GrMipMapId_t mmid, const void *src, const GuNccTable *table) {
  if (mmid == GR_NULL_MIPMAP_HANDLE || mmid < 1 || mmid > 64 || !g_gutex[mmid - 1].used || !src) return;
  GlideGuTex *e = &g_gutex[mmid - 1];
  GrTexInfo info = {e->info.lod_min, e->info.lod_max, e->info.aspect_ratio, e->info.format, (void *)src};
  if (table) {
    GrTexTable_t type = e->info.ncc_table.packed_data[0] == 0 && table == &e->info.ncc_table ? GR_TEXTABLE_NCC0 : GR_TEXTABLE_NCC0;
    grTexDownloadTable((GrChipID_t)e->info.tmu, type, (void *)table);
    e->info.ncc_table = *table;
  }
  grTexDownloadMipMap((GrChipID_t)e->info.tmu, e->info.tmu_base_address, e->info.odd_even_mask, &info);
}
EXPORT void FX_CALL guTexDownloadMipMapLevel(GrMipMapId_t mmid, GrLOD_t lod, const void **src) {
  if (mmid == GR_NULL_MIPMAP_HANDLE || mmid < 1 || mmid > 64 || !g_gutex[mmid - 1].used || !src || !*src) return;
  GlideGuTex *e = &g_gutex[mmid - 1];
  if (lod < e->info.lod_max || lod > e->info.lod_min) return;
  grTexDownloadMipMapLevel((GrChipID_t)e->info.tmu, e->info.tmu_base_address, lod, e->info.lod_max, e->info.aspect_ratio, e->info.format,
                           e->info.odd_even_mask, (void *)*src);
  FxU32 size = glide_wh[e->info.aspect_ratio][lod].w * glide_wh[e->info.aspect_ratio][lod].h * (glide_format_16bit(e->info.format) ? 2u : 1u);
  *src = (const FxU8 *)*src + size;
}
EXPORT void FX_CALL guTexSource(GrMipMapId_t mmid) {
  if (mmid == GR_NULL_MIPMAP_HANDLE || mmid < 1 || mmid > 64 || !g_gutex[mmid - 1].used) return;
  GlideGuTex *e = &g_gutex[mmid - 1];
  int tmu = e->info.tmu;
  GrTexInfo info = {e->info.lod_min, e->info.lod_max, e->info.aspect_ratio, e->info.format, NULL};
  grTexSource((GrChipID_t)tmu, e->info.tmu_base_address, e->info.odd_even_mask, &info);
  grTexClampMode((GrChipID_t)tmu, e->info.s_clamp_mode, e->info.t_clamp_mode);
  grTexFilterMode((GrChipID_t)tmu, e->info.minfilter_mode, e->info.magfilter_mode);
  grTexMipMapMode((GrChipID_t)tmu, e->info.mipmap_mode, e->info.trilinear);
  grTexLodBiasValue((GrChipID_t)tmu, (float)e->info.lod_bias / 16.0f);
  g_gutex_current[tmu] = mmid;
}

/* ---- 3df texture files ------------------------------------------------------------------------------------------------------------------- */

static FxU16 glide_be16(const FxU8 *p) { return (FxU16)(((FxU16)p[0] << 8) | p[1]); }
static FxU32 glide_be32(const FxU8 *p) { return ((FxU32)p[0] << 24) | ((FxU32)p[1] << 16) | ((FxU32)p[2] << 8) | p[3]; }

/* Reads a whole file into memory (HeapAlloc; the caller frees with mem_free). */
static FxU8 *glide_read_file(const char *name, FxU32 *size_out) {
  if (!name) return NULL;
  HANDLE f = CreateFileA(name, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
  if (f == INVALID_HANDLE_VALUE) return NULL;
  LARGE_INTEGER size;
  if (!GetFileSizeEx(f, &size) || size.QuadPart <= 0 || size.QuadPart > 32 * 1024 * 1024) { CloseHandle(f); return NULL; }
  FxU8 *buf = mem_alloc((SIZE_T)size.QuadPart + 1);
  if (!buf) { CloseHandle(f); return NULL; }
  DWORD got = 0;
  BOOL ok = ReadFile(f, buf, (DWORD)size.QuadPart, &got, NULL);
  CloseHandle(f);
  if (!ok || got != (DWORD)size.QuadPart) { mem_free(buf); return NULL; }
  buf[got] = 0;
  *size_out = got;
  return buf;
}

/* Parses the 4-line header of a 3df file from the start of buf. */
static int glide_3df_header(const FxU8 *buf, FxU32 size, Gu3dfInfo *info, FxU32 *data_offset) {
  char header[256];
  unsigned n = 0, newlines = 0, i = 0;
  while (i < size && newlines < 4 && n + 2 < sizeof header) {
    char c = (char)buf[i++];
    header[n++] = c == '\n' ? ' ' : c;
    if (c == '\n') ++newlines;
  }
  if (newlines < 4) return 0;
  header[n] = 0;
  /* The header is "3df v<version> <format> lod range: <small pixels> <large pixels> aspect ratio: <aw> <ah>". */
  int small_pixels = 0, large_pixels = 0, aw = 0, ah = 0, version = 0, k = 0;
  char fmt[32] = {0};
  const char *p = header;
  while (*p == ' ') ++p;
  if (p[0] != '3' || p[1] != 'd' || p[2] != 'f') return 0;
  p += 3;
  while (*p == ' ') ++p;
  if (*p == 'v') ++p;
  while (*p >= '0' && *p <= '9' && k < 8) { version = version * 10 + (*p - '0'); ++p; ++k; }
  while (*p == ' ') ++p;
  k = 0;
  while (*p && *p != ' ' && k < (int)sizeof fmt - 1) { char c = *p++; if (c >= 'a' && c <= 'z') c = (char)(c - 32); fmt[k++] = c; }
  fmt[k] = 0;
  const char *q = p;
  while (*q) {
    if ((q[0] == 'l' || q[0] == 'L') && (q[1] == 'o' || q[1] == 'O') && (q[2] == 'd' || q[2] == 'D')) break;
    ++q;
  }
  if (!*q) return 0;
  while (*q && *q != ':') ++q;
  if (*q) ++q;
  small_pixels = 0; large_pixels = 0;
  while (*q == ' ') ++q;
  if (*q < '0' || *q > '9') return 0;
  while (*q >= '0' && *q <= '9') { small_pixels = small_pixels * 10 + (*q - '0'); ++q; }
  while (*q == ' ') ++q;
  if (*q < '0' || *q > '9') return 0;
  while (*q >= '0' && *q <= '9') { large_pixels = large_pixels * 10 + (*q - '0'); ++q; }
  q = p;
  while (*q) {
    if ((q[0] == 'a' || q[0] == 'A') && (q[1] == 's' || q[1] == 'S') && (q[2] == 'p' || q[2] == 'P')) break;
    ++q;
  }
  if (!*q) return 0;
  while (*q && *q != ':') ++q;
  if (*q) ++q;
  aw = 0; ah = 0;
  while (*q == ' ') ++q;
  if (*q < '0' || *q > '9') return 0;
  while (*q >= '0' && *q <= '9') { aw = aw * 10 + (*q - '0'); ++q; }
  while (*q == ' ') ++q;
  if (*q < '0' || *q > '9') return 0;
  while (*q >= '0' && *q <= '9') { ah = ah * 10 + (*q - '0'); ++q; }
  (void)version;
  /* Format names. */
  static const struct { const char *name; int fmt; } names[] = {
    {"I8", GR_TEXFMT_INTENSITY_8}, {"A8", GR_TEXFMT_ALPHA_8}, {"AI44", GR_TEXFMT_ALPHA_INTENSITY_44}, {"YIQ", GR_TEXFMT_YIQ_422},
    {"YIQ422", GR_TEXFMT_YIQ_422}, {"RGB332", GR_TEXFMT_RGB_332}, {"RGB565", GR_TEXFMT_RGB_565}, {"ARGB8332", GR_TEXFMT_ARGB_8332},
    {"ARGB1555", GR_TEXFMT_ARGB_1555}, {"AYIQ8422", GR_TEXFMT_AYIQ_8422}, {"ARGB4444", GR_TEXFMT_ARGB_4444}, {"AI88", GR_TEXFMT_ALPHA_INTENSITY_88},
    {"P8", GR_TEXFMT_P_8}, {"AP88", GR_TEXFMT_AP_88}, {"INTENSITY8", GR_TEXFMT_INTENSITY_8}, {"ALPHA8", GR_TEXFMT_ALPHA_8},
  };
  int format = -1;
  for (unsigned j = 0; j < sizeof names / sizeof names[0]; ++j) { const char *a = fmt, *b = names[j].name; int eq = 1; while (*a && *b) { if (*a != *b) { eq = 0; break; } ++a; ++b; } if (eq && !*a && !*b) { format = names[j].fmt; break; } }
  if (format < 0) return 0;
  int aspect = -1;
  if (aw == ah) aspect = GR_ASPECT_1x1;
  else if (aw == ah * 2) aspect = GR_ASPECT_2x1; else if (aw == ah * 4) aspect = GR_ASPECT_4x1; else if (aw == ah * 8) aspect = GR_ASPECT_8x1;
  else if (ah == aw * 2) aspect = GR_ASPECT_1x2; else if (ah == aw * 4) aspect = GR_ASPECT_1x4; else if (ah == aw * 8) aspect = GR_ASPECT_1x8;
  if (aspect < 0) return 0;
  int largeLod = -1, smallLod = -1;
  for (int lod = 0; lod <= 8; ++lod) {
    int pixels = 256 >> lod;
    if (pixels == large_pixels) largeLod = lod;
    if (pixels == small_pixels) smallLod = lod;
  }
  if (largeLod < 0 || smallLod < 0 || smallLod < largeLod) return 0;
  info->header.width = glide_wh[aspect][largeLod].w;
  info->header.height = glide_wh[aspect][largeLod].h;
  info->header.small_lod = smallLod;
  info->header.large_lod = largeLod;
  info->header.aspect_ratio = aspect;
  info->header.format = format;
  info->mem_required = glide_tex_mem_required(smallLod, largeLod, aspect, format, GR_MIPMAPLEVELMASK_BOTH);
  if (data_offset) *data_offset = i;
  return 1;
}

EXPORT FxBool FX_CALL gu3dfGetInfo(const char *filename, Gu3dfInfo *info) {
  if (!filename || !info) return FXFALSE;
  FxU32 size = 0;
  FxU8 *buf = glide_read_file(filename, &size);
  if (!buf) return FXFALSE;
  Gu3dfInfo tmp;
  memset(&tmp, 0, sizeof tmp);
  int ok = glide_3df_header(buf, size, &tmp, NULL);
  mem_free(buf);
  if (!ok) return FXFALSE;
  info->header = tmp.header;
  info->mem_required = tmp.mem_required;
  return FXTRUE;
}

EXPORT FxBool FX_CALL gu3dfLoad(const char *filename, Gu3dfInfo *info) {
  if (!filename || !info || !info->data) return FXFALSE;
  FxU32 size = 0;
  FxU8 *buf = glide_read_file(filename, &size);
  if (!buf) return FXFALSE;
  Gu3dfInfo hdr;
  FxU32 off = 0;
  memset(&hdr, 0, sizeof hdr);
  if (!glide_3df_header(buf, size, &hdr, &off)) { mem_free(buf); return FXFALSE; }
  info->header = hdr.header;
  info->mem_required = hdr.mem_required;
  FxU32 pos = off;
  if (hdr.header.format == GR_TEXFMT_YIQ_422 || hdr.header.format == GR_TEXFMT_AYIQ_8422) {
    if (pos + 16 * 2 + 24 * 2 > size) { mem_free(buf); return FXFALSE; }
    for (int i = 0; i < 16; ++i) info->table.nccTable.yRGB[i] = (FxU8)(glide_be16(buf + pos + i * 2) & 0xFF);
    pos += 32;
    for (int i = 0; i < 4; ++i) for (int j = 0; j < 3; ++j) { info->table.nccTable.iRGB[i][j] = (FxI16)(glide_be16(buf + pos) & 0x1FF); pos += 2; }
    for (int i = 0; i < 4; ++i) for (int j = 0; j < 3; ++j) { info->table.nccTable.qRGB[i][j] = (FxI16)(glide_be16(buf + pos) & 0x1FF); pos += 2; }
    for (int i = 0; i < 4; ++i) {
      info->table.nccTable.packed_data[i] = (FxU32)info->table.nccTable.yRGB[i * 4] | ((FxU32)info->table.nccTable.yRGB[i * 4 + 1] << 8) |
                                             ((FxU32)info->table.nccTable.yRGB[i * 4 + 2] << 16) | ((FxU32)info->table.nccTable.yRGB[i * 4 + 3] << 24);
    }
    for (int i = 0; i < 4; ++i) {
      info->table.nccTable.packed_data[i + 4] = ((FxU32)info->table.nccTable.iRGB[i][0] << 18) | ((FxU32)info->table.nccTable.iRGB[i][1] << 9) |
                                               (FxU32)info->table.nccTable.iRGB[i][2];
      info->table.nccTable.packed_data[i + 8] = ((FxU32)info->table.nccTable.qRGB[i][0] << 18) | ((FxU32)info->table.nccTable.qRGB[i][1] << 9) |
                                               (FxU32)info->table.nccTable.qRGB[i][2];
    }
  }
  if (hdr.header.format == GR_TEXFMT_P_8 || hdr.header.format == GR_TEXFMT_AP_88) {
    if (pos + 256 * 4 > size) { mem_free(buf); return FXFALSE; }
    for (int i = 0; i < 256; ++i) info->table.palette.data[i] = glide_be32(buf + pos + i * 4);
    pos += 1024;
  }
  if (pos + hdr.mem_required > size) { mem_free(buf); return FXFALSE; }
  if (hdr.header.format >= GR_TEXFMT_16BIT) {
    FxU16 *dst = (FxU16 *)info->data;
    FxU32 count = hdr.mem_required / 2u;
    for (FxU32 i = 0; i < count; ++i) dst[i] = glide_be16(buf + pos + i * 2);
  } else {
    memcpy(info->data, buf + pos, hdr.mem_required);
  }
  mem_free(buf);
  return FXTRUE;
}
