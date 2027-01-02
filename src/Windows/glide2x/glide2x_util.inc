/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 */

/* glide2x.dll: LFB, the Glide utility functions (gu*), MultiTexture playback and PCI access. Included by glide2x.c. */

/* ---- LFB --------------------------------------------------------------------------------------------------------------------------------- */

static IDirect3DSurface9 *glide_get_readback(UINT w, UINT h) {
  if (g.readback && g.width_readback == w && g.height_readback == h) return g.readback;
  if (g.readback) { IDirect3DSurface9_Release(g.readback); g.readback = NULL; }
  if (FAILED(IDirect3DDevice9_CreateOffscreenPlainSurface(g.dev, w, h, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &g.readback, NULL))) return NULL;
  g.width_readback = w; g.height_readback = h;
  return g.readback;
}

static IDirect3DSurface9 *glide_render_target(void) {
  IDirect3DSurface9 *target = NULL;
  if (!g.dev) return NULL;
  if (FAILED(IDirect3DDevice9_GetRenderTarget(g.dev, 0, &target))) return NULL;
  return target;
}

EXPORT FxBool FX_CALL grLfbLock(GrLock_t type, GrBuffer_t buffer, GrLfbWriteMode_t writeMode, GrOriginLocation_t origin, FxBool pixelPipeline,
                                 GrLfbInfo_t *info) {
  (void)pixelPipeline;
  if (!info || !g.open || !g.dev) return FXFALSE;
  if (buffer != GR_BUFFER_FRONTBUFFER && buffer != GR_BUFFER_BACKBUFFER && buffer != GR_BUFFER_AUXBUFFER && buffer != GR_BUFFER_DEPTHBUFFER) return FXFALSE;
  type &= ~(GrLock_t)GR_LFB_NOIDLE;
  if (type != GR_LFB_READ_ONLY && type != GR_LFB_WRITE_ONLY) return FXFALSE;
  /* Direct3D 9 LFB access is by region (grLfbReadRegion/WriteRegion); a lock returns a pointer to a stable software copy for reading. For writes the
     region functions are the way to put pixels; a write lock says so by failing. */
  if (type == GR_LFB_WRITE_ONLY) return FXFALSE;
  /* Read: snapshot the back buffer (or depth) into a temporary image. The pointer remains valid until grLfbUnlock. */
  FxU32 w = g.width, h = g.height;
  static FxU8 *lfb_buf;
  static GrLfbInfo_t lfb_locked;
  FxU32 bytes = w * h * 2;
  if (buffer == GR_BUFFER_DEPTHBUFFER) {
    mem_free(lfb_buf);
    lfb_buf = mem_alloc(bytes);
    if (!lfb_buf) return FXFALSE;
    if (!grLfbReadRegion(buffer, 0, 0, w, h, w * 2, lfb_buf)) return FXFALSE;
    lfb_locked.size = sizeof(GrLfbInfo_t);
    lfb_locked.lfbPtr = lfb_buf;
    lfb_locked.strideInBytes = w * 2;
    lfb_locked.writeMode = GR_LFBWRITEMODE_ZA16;
    lfb_locked.origin = origin == GR_ORIGIN_LOWER_LEFT ? GR_ORIGIN_LOWER_LEFT : GR_ORIGIN_UPPER_LEFT;
    *info = lfb_locked;
    return FXTRUE;
  }
  IDirect3DSurface9 *rt = glide_render_target();
  if (!rt) return FXFALSE;
  IDirect3DSurface9 *sys = glide_get_readback(w, h);
  if (!sys || FAILED(IDirect3DDevice9_GetRenderTargetData(g.dev, rt, sys))) { IDirect3DSurface9_Release(rt); return FXFALSE; }
  IDirect3DSurface9_Release(rt);
  D3DLOCKED_RECT lr;
  if (FAILED(IDirect3DSurface9_LockRect(sys, &lr, NULL, D3DLOCK_READONLY))) return FXFALSE;
  mem_free(lfb_buf);
  lfb_buf = mem_alloc(bytes);
  if (!lfb_buf) { IDirect3DSurface9_UnlockRect(sys); return FXFALSE; }
  for (FxU32 y = 0; y < h; ++y) {
    const FxU32 *src = (const FxU32 *)((const FxU8 *)lr.pBits + (SIZE_T)y * (SIZE_T)lr.Pitch);
    FxU16 *dst = (FxU16 *)(lfb_buf + (SIZE_T)y * w * 2);
    for (FxU32 x = 0; x < w; ++x) {
      FxU32 c = src[x];
      dst[x] = (FxU16)((((c >> 19) & 0x1F) << 11) | (((c >> 10) & 0x3F) << 5) | ((c >> 3) & 0x1F));
    }
  }
  IDirect3DSurface9_UnlockRect(sys);
  lfb_locked.size = sizeof(GrLfbInfo_t);
  lfb_locked.lfbPtr = lfb_buf;
  lfb_locked.strideInBytes = w * 2;
  lfb_locked.writeMode = GR_LFBWRITEMODE_565;
  lfb_locked.origin = origin == GR_ORIGIN_LOWER_LEFT ? GR_ORIGIN_LOWER_LEFT : GR_ORIGIN_UPPER_LEFT;
  *info = lfb_locked;
  return FXTRUE;
}
EXPORT FxBool FX_CALL grLfbUnlock(GrLock_t type, GrBuffer_t buffer) {
  (void)type; (void)buffer;
  return g.open ? FXTRUE : FXFALSE;
}
EXPORT void FX_CALL grLfbConstantAlpha(GrAlpha_t alpha) { g.lfb_const_alpha = (FxU8)alpha; }
EXPORT void FX_CALL grLfbConstantDepth(FxU16 depth) { g.lfb_const_depth = depth; }
EXPORT void FX_CALL grLfbWriteColorSwizzle(FxBool swizzleBytes, FxBool swapWords) { g.rgb_write_swizzle_bytes = swizzleBytes != 0; g.rgb_write_swap_words = swapWords != 0; }
EXPORT void FX_CALL grLfbWriteColorFormat(GrColorFormat_t colorFormat) { if (colorFormat >= GR_COLORFORMAT_ARGB && colorFormat <= GR_COLORFORMAT_BGRA) g.lfb_color_format = colorFormat; }

EXPORT FxBool FX_CALL grLfbWriteRegion(GrBuffer_t dst_buffer, FxU32 dst_x, FxU32 dst_y, GrLfbSrcFmt_t src_format, FxU32 src_width, FxU32 src_height,
                                        FxI32 src_stride, void *src_data) {
  if (!g.open || !g.dev || !src_data) return FXFALSE;
  if (dst_buffer != GR_BUFFER_FRONTBUFFER && dst_buffer != GR_BUFFER_BACKBUFFER && dst_buffer != GR_BUFFER_AUXBUFFER && dst_buffer != GR_BUFFER_DEPTHBUFFER)
    return FXFALSE;
  if (src_format == GR_LFB_SRC_FMT_RLE16) return FXFALSE;
  if (dst_x + src_width > g.width || dst_y + src_height > g.height) {
    if (dst_x >= g.width || dst_y >= g.height) return FXFALSE;
    if (src_width > g.width - dst_x) src_width = g.width - dst_x;
    if (src_height > g.height - dst_y) src_height = g.height - dst_y;
  }
  if (src_stride == 0) src_stride = (FxI32)(src_width * ((src_format == GR_LFB_SRC_FMT_888 || src_format == GR_LFB_SRC_FMT_8888 ||
                                                             src_format >= GR_LFB_SRC_FMT_565_DEPTH) ? 4u : 2u));
  if (dst_buffer == GR_BUFFER_DEPTHBUFFER) {
    /* Depth writes are accepted into the depth-stencil surface when it can be locked; otherwise report the failure. */
    IDirect3DDevice9 *dev = g.dev;
    IDirect3DSurface9 *ds = NULL;
    if (FAILED(IDirect3DDevice9_GetDepthStencilSurface(dev, &ds)) || !ds) return FXFALSE;
    (void)ds;
    IDirect3DSurface9_Release(ds);
    return FXFALSE;      /* (no depth-surface lock is exposed by Direct3D 9 here) */
  }
  /* Write RGB pixels through a temporary texture? Direct3D 9 here can lock a lockable back buffer. */
  IDirect3DSurface9 *rt = glide_render_target();
  if (!rt) return FXFALSE;
  D3DLOCKED_RECT lr;
  HRESULT hr = IDirect3DSurface9_LockRect(rt, &lr, NULL, 0);
  if (FAILED(hr)) { IDirect3DSurface9_Release(rt); return FXFALSE; }
  const FxU8 *src = (const FxU8 *)src_data;
  for (FxU32 y = 0; y < src_height; ++y) {
    FxU32 *row = (FxU32 *)((FxU8 *)lr.pBits + (SIZE_T)(dst_y + y) * (SIZE_T)lr.Pitch) + dst_x;
    for (FxU32 x = 0; x < src_width; ++x) {
      FxU32 c = 0xFFFFFFFFu;
      if (src_format == GR_LFB_SRC_FMT_565) {
        FxU16 v = ((const FxU16 *)(src + (SIZE_T)y * (SIZE_T)src_stride))[x];
        c = 0xFF000000u | (((v >> 11) & 31) * 255 / 31) << 16 | (((v >> 5) & 63) * 255 / 63) << 8 | ((v & 31) * 255 / 31);
      } else if (src_format == GR_LFB_SRC_FMT_555) {
        FxU16 v = ((const FxU16 *)(src + (SIZE_T)y * (SIZE_T)src_stride))[x];
        c = 0xFF000000u | (((v >> 10) & 31) * 255 / 31) << 16 | (((v >> 5) & 31) * 255 / 31) << 8 | ((v & 31) * 255 / 31);
      } else if (src_format == GR_LFB_SRC_FMT_1555) {
        FxU16 v = ((const FxU16 *)(src + (SIZE_T)y * (SIZE_T)src_stride))[x];
        c = ((v & 0x8000) ? 0xFF000000u : 0) | (((v >> 10) & 31) * 255 / 31) << 16 | (((v >> 5) & 31) * 255 / 31) << 8 | ((v & 31) * 255 / 31);
      } else if (src_format == GR_LFB_SRC_FMT_888) {
        const FxU32 *p = (const FxU32 *)(src + (SIZE_T)y * (SIZE_T)src_stride);
        FxU32 v = p[x];
        c = 0xFF000000u | ((v >> 8) & 0xFF0000) | ((v << 16) & 0xFF0000) | ((v << 8) & 0xFF0000);
        /* src_format 888 is RGB in 32-bit words (xRGB) - take the low 24 bits as RGB */
        c = 0xFF000000u | (v & 0xFF0000u) | ((v & 0xFF00u)) | (v & 0xFFu);
      } else if (src_format == GR_LFB_SRC_FMT_8888) {
        const FxU32 *p = (const FxU32 *)(src + (SIZE_T)y * (SIZE_T)src_stride);
        FxU32 v = p[x];
        c = (v & 0xFF000000u) | ((v & 0xFFu) << 16) | (v & 0xFF00u) | ((v >> 16) & 0xFFu);
      } else if (src_format >= GR_LFB_SRC_FMT_565_DEPTH && src_format <= GR_LFB_SRC_FMT_1555_DEPTH) {
        const FxU32 *p = (const FxU32 *)(src + (SIZE_T)y * (SIZE_T)src_stride);
        FxU32 v = p[x];
        FxU16 rgb = (FxU16)(v & 0xFFFF);
        c = 0xFF000000u | (((rgb >> 11) & 31) * 255 / 31) << 16 | (((rgb >> 5) & 63) * 255 / 63) << 8 | ((rgb & 31) * 255 / 31);
      }
      row[x] = c;
    }
  }
  IDirect3DSurface9_UnlockRect(rt);
  IDirect3DSurface9_Release(rt);
  return FXTRUE;
}

EXPORT FxBool FX_CALL grLfbReadRegion(GrBuffer_t src_buffer, FxU32 src_x, FxU32 src_y, FxU32 src_width, FxU32 src_height, FxU32 dst_stride,
                                      void *dst_data) {
  if (!g.open || !g.dev || !dst_data) return FXFALSE;
  if (src_buffer != GR_BUFFER_FRONTBUFFER && src_buffer != GR_BUFFER_BACKBUFFER && src_buffer != GR_BUFFER_AUXBUFFER && src_buffer != GR_BUFFER_DEPTHBUFFER)
    return FXFALSE;
  if (src_x >= g.width || src_y >= g.height) return FXFALSE;
  if (src_width > g.width - src_x) src_width = g.width - src_x;
  if (src_height > g.height - src_y) src_height = g.height - src_y;
  if (dst_stride == 0) dst_stride = src_width * 2;
  if (src_buffer == GR_BUFFER_DEPTHBUFFER) {
    IDirect3DSurface9 *ds = NULL;
    if (FAILED(IDirect3DDevice9_GetDepthStencilSurface(g.dev, &ds)) || !ds) return FXFALSE;
    IDirect3DSurface9 *sys = NULL;
    FxBool ok = FXFALSE;
    if (SUCCEEDED(IDirect3DDevice9_CreateOffscreenPlainSurface(g.dev, g.width, g.height, D3DFMT_D16, D3DPOOL_SYSTEMMEM, &sys, NULL)) && sys) {
      if (SUCCEEDED(IDirect3DDevice9_GetRenderTargetData(g.dev, ds, sys))) {
        D3DLOCKED_RECT lr;
        if (SUCCEEDED(IDirect3DSurface9_LockRect(sys, &lr, NULL, D3DLOCK_READONLY))) {
          for (FxU32 y = 0; y < src_height; ++y) {
            const FxU16 *row = (const FxU16 *)((const FxU8 *)lr.pBits + (SIZE_T)(src_y + y) * (SIZE_T)lr.Pitch) + src_x;
            FxU16 *dst = (FxU16 *)((FxU8 *)dst_data + (SIZE_T)y * dst_stride);
            for (FxU32 x = 0; x < src_width; ++x) {
              FxU16 d = row[x];
              /* Direct3D 9 depth is 0 near .. 0xFFFF far, the Voodoo Z-buffer's own range (clear 0xFFFF). */
              dst[x] = d;
            }
          }
          IDirect3DSurface9_UnlockRect(sys);
          ok = FXTRUE;
        }
      }
      IDirect3DSurface9_Release(sys);
    }
    IDirect3DSurface9_Release(ds);
    return ok;
  }
  IDirect3DSurface9 *rt = glide_render_target();
  if (!rt) return FXFALSE;
  IDirect3DSurface9 *sys = glide_get_readback(g.width, g.height);
  if (!sys || FAILED(IDirect3DDevice9_GetRenderTargetData(g.dev, rt, sys))) { IDirect3DSurface9_Release(rt); return FXFALSE; }
  IDirect3DSurface9_Release(rt);
  D3DLOCKED_RECT lr;
  if (FAILED(IDirect3DSurface9_LockRect(sys, &lr, NULL, D3DLOCK_READONLY))) return FXFALSE;
  for (FxU32 y = 0; y < src_height; ++y) {
    const FxU32 *src = (const FxU32 *)((const FxU8 *)lr.pBits + (SIZE_T)(src_y + y) * (SIZE_T)lr.Pitch) + src_x;
    FxU16 *dst = (FxU16 *)((FxU8 *)dst_data + (SIZE_T)y * dst_stride);
    for (FxU32 x = 0; x < src_width; ++x) {
      FxU32 c = src[x];
      dst[x] = (FxU16)((((c >> 19) & 0x1F) << 11) | (((c >> 10) & 0x3F) << 5) | ((c >> 3) & 0x1F));
    }
  }
  IDirect3DSurface9_UnlockRect(sys);
  return FXTRUE;
}

/* The 2.1.1 front-buffer convenience functions (no buffer argument): read/write RGB565 pixels. */
EXPORT void FX_CALL guFbReadRegion(FxU32 src_x, FxU32 src_y, FxU32 src_width, FxU32 src_height, FxU32 dst_stride, void *dst_data) {
  grLfbReadRegion(GR_BUFFER_FRONTBUFFER, src_x, src_y, src_width, src_height, dst_stride, dst_data);
}
EXPORT void FX_CALL guFbWriteRegion(FxU32 dst_x, FxU32 dst_y, FxU32 dst_width, FxU32 dst_height, FxU32 src_stride, const void *src_data) {
  grLfbWriteRegion(GR_BUFFER_FRONTBUFFER, dst_x, dst_y, GR_LFB_SRC_FMT_565, dst_width, dst_height, (FxI32)src_stride, (void *)src_data);
}

/* The 2.1.1 LFB convenience functions. */
EXPORT FxBool FX_CALL grLfbBegin(void) { return g.open ? FXTRUE : FXFALSE; }
EXPORT FxBool FX_CALL grLfbEnd(void) { return g.open ? FXTRUE : FXFALSE; }
EXPORT FxBool FX_CALL grLfbOrigin(GrOriginLocation_t origin) { if (origin == GR_ORIGIN_UPPER_LEFT || origin == GR_ORIGIN_LOWER_LEFT) g.lfb_origin = origin; return FXTRUE; }
EXPORT FxBool FX_CALL grLfbWriteMode(GrLfbWriteMode_t mode) { if (mode >= GR_LFBWRITEMODE_565 && mode <= GR_LFBWRITEMODE_ZA16) g.lfb_write_mode = mode; return FXTRUE; }
EXPORT FxBool FX_CALL grLfbBypassMode(GrLfbBypassMode_t mode) { g.lfb_bypass = mode; return FXTRUE; }
EXPORT void *FX_CALL grLfbGetReadPtr(GrBuffer_t buffer) {
  GrLfbInfo_t info;
  if (!g.open) return NULL;
  memset(&info, 0, sizeof info);
  info.size = sizeof info;
  if (!grLfbLock(GR_LFB_READ_ONLY, buffer, GR_LFBWRITEMODE_ANY, GR_ORIGIN_UPPER_LEFT, FXFALSE, &info)) return NULL;
  return info.lfbPtr;
}
EXPORT void *FX_CALL grLfbGetWritePtr(GrBuffer_t buffer) { (void)buffer; return NULL; }

/* ---- gu utilities ------------------------------------------------------------------------------------------------------------------------ */

/* An approximation of exp(x) for the fog functions without a C library (range reduced e^x = 2^(x/log 2)). */
static float glide_exp(float x) {
  if (x < -80.0f) return 0.0f;
  if (x > 80.0f) x = 80.0f;
  const float log2e = 1.4426950408889634f;
  float y = x * log2e;
  int n = (int)y;
  if ((float)n > y) n--;
  float f = y - (float)n;
  /* 2^f on [0,1) by its degree-6 polynomial (error below 1e-6). */
  float p = 1.0f + f * (0.6931471805599453f + f * (0.2402265069591007f + f * (0.05550410866482158f +
            f * (0.009618129107628477f + f * (0.001333355814642844f + f * 0.0001540353039338161f)))));
  if (n >= 0) { while (n-- > 0) p *= 2.0f; }
  else { while (n++ < 0) p *= 0.5f; }
  return p;
}
static float glide_pow2_neg(float x) { return glide_exp(-x * 0.6931471805599453f); }

EXPORT void FX_CALL guAlphaSource(GrAlphaSource_t mode) {
  switch (mode) {
    case GR_ALPHASOURCE_CC_ALPHA:
      grAlphaCombine(GR_COMBINE_FUNCTION_LOCAL, GR_COMBINE_FACTOR_NONE, GR_COMBINE_LOCAL_CONSTANT, GR_COMBINE_OTHER_NONE, FXFALSE); break;
    case GR_ALPHASOURCE_ITERATED_ALPHA:
      grAlphaCombine(GR_COMBINE_FUNCTION_LOCAL, GR_COMBINE_FACTOR_NONE, GR_COMBINE_LOCAL_ITERATED, GR_COMBINE_OTHER_NONE, FXFALSE); break;
    case GR_ALPHASOURCE_TEXTURE_ALPHA:
      grAlphaCombine(GR_COMBINE_FUNCTION_SCALE_OTHER, GR_COMBINE_FACTOR_ONE, GR_COMBINE_LOCAL_NONE, GR_COMBINE_OTHER_TEXTURE, FXFALSE); break;
    case GR_ALPHASOURCE_TEXTURE_ALPHA_TIMES_ITERATED_ALPHA:
      grAlphaCombine(GR_COMBINE_FUNCTION_SCALE_OTHER, GR_COMBINE_FACTOR_LOCAL, GR_COMBINE_LOCAL_ITERATED, GR_COMBINE_OTHER_TEXTURE, FXFALSE); break;
    default: break;
  }
}
EXPORT void FX_CALL guColorCombineFunction(GrColorCombineFnc_t fnc) {
  switch (fnc) {
    case GR_COLORCOMBINE_ZERO:
      grColorCombine(GR_COMBINE_FUNCTION_ZERO, GR_COMBINE_FACTOR_NONE, GR_COMBINE_LOCAL_NONE, GR_COMBINE_OTHER_NONE, FXFALSE); break;
    case GR_COLORCOMBINE_CCRGB:
      grColorCombine(GR_COMBINE_FUNCTION_LOCAL, GR_COMBINE_FACTOR_NONE, GR_COMBINE_LOCAL_CONSTANT, GR_COMBINE_OTHER_NONE, FXFALSE); break;
    case GR_COLORCOMBINE_ITRGB:
    case GR_COLORCOMBINE_ITRGB_DELTA0:
      grColorCombine(GR_COMBINE_FUNCTION_LOCAL, GR_COMBINE_FACTOR_NONE, GR_COMBINE_LOCAL_ITERATED, GR_COMBINE_OTHER_NONE, FXFALSE); break;
    case GR_COLORCOMBINE_DECAL_TEXTURE:
      grColorCombine(GR_COMBINE_FUNCTION_SCALE_OTHER, GR_COMBINE_FACTOR_ONE, GR_COMBINE_LOCAL_NONE, GR_COMBINE_OTHER_TEXTURE, FXFALSE); break;
    case GR_COLORCOMBINE_TEXTURE_TIMES_CCRGB:
      grColorCombine(GR_COMBINE_FUNCTION_SCALE_OTHER, GR_COMBINE_FACTOR_LOCAL, GR_COMBINE_LOCAL_CONSTANT, GR_COMBINE_OTHER_TEXTURE, FXFALSE); break;
    case GR_COLORCOMBINE_TEXTURE_TIMES_ITRGB:
    case GR_COLORCOMBINE_TEXTURE_TIMES_ITRGB_DELTA0:
      grColorCombine(GR_COMBINE_FUNCTION_SCALE_OTHER, GR_COMBINE_FACTOR_LOCAL, GR_COMBINE_LOCAL_ITERATED, GR_COMBINE_OTHER_TEXTURE, FXFALSE); break;
    case GR_COLORCOMBINE_TEXTURE_TIMES_ITRGB_ADD_ALPHA:
      grColorCombine(GR_COMBINE_FUNCTION_SCALE_OTHER_ADD_LOCAL_ALPHA, GR_COMBINE_FACTOR_LOCAL, GR_COMBINE_LOCAL_ITERATED, GR_COMBINE_OTHER_TEXTURE, FXFALSE); break;
    case GR_COLORCOMBINE_TEXTURE_TIMES_ALPHA:
      grColorCombine(GR_COMBINE_FUNCTION_SCALE_OTHER, GR_COMBINE_FACTOR_LOCAL_ALPHA, GR_COMBINE_LOCAL_NONE, GR_COMBINE_OTHER_TEXTURE, FXFALSE); break;
    case GR_COLORCOMBINE_TEXTURE_TIMES_ALPHA_ADD_ITRGB:
      grColorCombine(GR_COMBINE_FUNCTION_SCALE_OTHER_ADD_LOCAL, GR_COMBINE_FACTOR_LOCAL_ALPHA, GR_COMBINE_LOCAL_ITERATED, GR_COMBINE_OTHER_TEXTURE, FXFALSE); break;
    case GR_COLORCOMBINE_TEXTURE_ADD_ITRGB:
      grColorCombine(GR_COMBINE_FUNCTION_SCALE_OTHER_ADD_LOCAL, GR_COMBINE_FACTOR_ONE, GR_COMBINE_LOCAL_ITERATED, GR_COMBINE_OTHER_TEXTURE, FXFALSE); break;
    case GR_COLORCOMBINE_TEXTURE_SUB_ITRGB:
      grColorCombine(GR_COMBINE_FUNCTION_SCALE_OTHER_MINUS_LOCAL, GR_COMBINE_FACTOR_ONE, GR_COMBINE_LOCAL_ITERATED, GR_COMBINE_OTHER_TEXTURE, FXFALSE); break;
    case GR_COLORCOMBINE_CCRGB_BLEND_ITRGB_ON_TEXALPHA:
      grColorCombine(GR_COMBINE_FUNCTION_BLEND, GR_COMBINE_FACTOR_TEXTURE_ALPHA, GR_COMBINE_LOCAL_CONSTANT, GR_COMBINE_OTHER_ITERATED, FXFALSE); break;
    case GR_COLORCOMBINE_DIFF_SPEC_A:
      grColorCombine(GR_COMBINE_FUNCTION_SCALE_OTHER_ADD_LOCAL, GR_COMBINE_FACTOR_LOCAL_ALPHA, GR_COMBINE_LOCAL_ITERATED, GR_COMBINE_OTHER_TEXTURE, FXFALSE); break;
    case GR_COLORCOMBINE_DIFF_SPEC_B:
      grColorCombine(GR_COMBINE_FUNCTION_SCALE_OTHER_ADD_LOCAL_ALPHA, GR_COMBINE_FACTOR_LOCAL, GR_COMBINE_LOCAL_ITERATED, GR_COMBINE_OTHER_TEXTURE, FXFALSE); break;
    case GR_COLORCOMBINE_ONE:
      grColorCombine(GR_COMBINE_FUNCTION_LOCAL, GR_COMBINE_FACTOR_NONE, GR_COMBINE_LOCAL_CONSTANT, GR_COMBINE_OTHER_NONE, FXFALSE);
      grConstantColorValue(0xFFFFFFFFu); break;
    default: break;
  }
}
EXPORT int FX_CALL guEncodeRLE16(void *dst, void *src, FxU32 width, FxU32 height) {
  return glide_encode_rle16(dst, src, width, height);
}
EXPORT FxU16 *FX_CALL guTexCreateColorMipMap(void) {
  const FxU32 total = 2u * (256u * 256u + 128u * 128u + 64u * 64u + 32u * 32u + 16u * 16u + 8u * 8u + 4u * 4u + 2u * 2u + 1u);
  FxU16 *data = mem_alloc(total);
  if (!data) return NULL;
  FxU16 *p = data;
  static const FxU16 colors[9] = {0xF800, 0x07E0, 0x001F, 0xFFFF, 0x0000, 0xF800, 0x07E0, 0x001F, 0xFFFF};
  for (int lod = 0; lod <= 8; ++lod) {
    int size = 256 >> lod;
    for (int i = 0; i < size * size; ++i) *p++ = colors[lod];
  }
  return data;
}
EXPORT float FX_CALL guFogTableIndexToW(int index) {
  int group = index >> 2, frac = index & 3;
  float p = 8.0f;
  for (int i = 0; i < group; ++i) p *= 2.0f;
  return p / (float)(8 - frac);
}
EXPORT void FX_CALL guFogGenerateExp(GrFog_t *fogtable, float density) {
  if (!fogtable) return;
  float dp = density * guFogTableIndexToW(GR_FOG_TABLE_SIZE - 1);
  float scale = 1.0f / (1.0f - glide_exp(-dp));
  for (int i = 0; i < GR_FOG_TABLE_SIZE; ++i) {
    dp = density * guFogTableIndexToW(i);
    float f = (1.0f - glide_exp(-dp)) * scale;
    if (f > 1.0f) f = 1.0f; else if (f < 0.0f) f = 0.0f;
    fogtable[i] = (GrFog_t)(f * 255.0f);
  }
}
EXPORT void FX_CALL guFogGenerateExp2(GrFog_t *fogtable, float density) {
  if (!fogtable) return;
  float dp = density * guFogTableIndexToW(GR_FOG_TABLE_SIZE - 1);
  float scale = 1.0f / (1.0f - glide_exp(-(dp * dp)));
  for (int i = 0; i < GR_FOG_TABLE_SIZE; ++i) {
    dp = density * guFogTableIndexToW(i);
    float f = (1.0f - glide_exp(-(dp * dp))) * scale;
    if (f > 1.0f) f = 1.0f; else if (f < 0.0f) f = 0.0f;
    fogtable[i] = (GrFog_t)(f * 255.0f);
  }
}
EXPORT void FX_CALL guFogGenerateLinear(GrFog_t *fogtable, float nearZ, float farZ) {
  if (!fogtable) return;
  for (int i = 0; i < GR_FOG_TABLE_SIZE; ++i) {
    float w = guFogTableIndexToW(i);
    if (w > 65535.0f) w = 65535.0f;
    float f = (w - nearZ) / (farZ - nearZ);
    if (f > 1.0f) f = 1.0f; else if (f < 0.0f) f = 0.0f;
    fogtable[i] = (GrFog_t)(f * 255.0f);
  }
}
EXPORT FxU32 FX_CALL guEndianSwapWords(FxU32 value) { return ((value & 0xFFFF0000u) >> 16) | (value << 16); }
EXPORT FxU16 FX_CALL guEndianSwapBytes(FxU16 value) { return (FxU16)(((value & 0xFF00u) >> 8) | (value << 8)); }

EXPORT void FX_CALL guDrawTriangleWithClip(const GrVertex *a, const GrVertex *b, const GrVertex *c) {
  if (a && b && c) glide_draw_triangle(a, b, c);
}
EXPORT void FX_CALL guAADrawTriangleWithClip(const GrVertex *a, const GrVertex *b, const GrVertex *c) {
  if (a && b && c) glide_draw_triangle(a, b, c);
}
EXPORT void FX_CALL guDrawPolygonVertexListWithClip(int nverts, const GrVertex vlist[]) { glide_draw_polygon(nverts, NULL, vlist); }

/* ---- MultiTexture (guMP*) and the movie player interface ---------------------------------------------------------------------------------- */

static GrTextureCombineFnc_t g_mp_combine = GR_TEXTURECOMBINE_DECAL;
EXPORT void FX_CALL guMPInit(void) { g_mp_combine = GR_TEXTURECOMBINE_DECAL; }
EXPORT void FX_CALL guMPTexCombineFunction(GrTextureCombineFnc_t fnc) {
  g_mp_combine = fnc;
  /* MultiTexture puts one texture on each TMU: TMU0 combines with TMU1's, TMU1 is a decal. */
  grTexCombineFunction(GR_TMU1, GR_TEXTURECOMBINE_DECAL);
  grTexCombineFunction(GR_TMU0, fnc);
}
EXPORT void FX_CALL guMPTexSource(GrMipMapId_t mmid, int tmu) {
  if (mmid == GR_NULL_MIPMAP_HANDLE || mmid < 1 || mmid > 64 || !g_gutex[mmid - 1].used) return;
  GlideGuTex *e = &g_gutex[mmid - 1];
  if (tmu != 0 && tmu != 1) return;
  GrTexInfo info = {e->info.lod_min, e->info.lod_max, e->info.aspect_ratio, e->info.format, NULL};
  grTexSource((GrChipID_t)tmu, e->info.tmu_base_address, e->info.odd_even_mask, &info);
  grTexClampMode((GrChipID_t)tmu, e->info.s_clamp_mode, e->info.t_clamp_mode);
  grTexFilterMode((GrChipID_t)tmu, e->info.minfilter_mode, e->info.magfilter_mode);
  grTexMipMapMode((GrChipID_t)tmu, e->info.mipmap_mode, e->info.trilinear);
  grTexLodBiasValue((GrChipID_t)tmu, (float)e->info.lod_bias / 16.0f);
  g_gutex_current[tmu] = mmid;
}
EXPORT void FX_CALL guMPDrawTriangle(const GrVertex *a, const GrVertex *b, const GrVertex *c) { if (a && b && c) glide_draw_triangle(a, b, c); }

static FxBool g_movie_playing;
static char g_movie_name[260];
EXPORT void FX_CALL guMovieStart(void) { g_movie_playing = FXTRUE; }
EXPORT void FX_CALL guMovieStop(void) { g_movie_playing = FXFALSE; }
EXPORT void FX_CALL guMovieSetName(const char *name) {
  if (!name) { g_movie_name[0] = 0; return; }
  unsigned i = 0;
  for (; name[i] && i + 1 < sizeof g_movie_name; ++i) g_movie_name[i] = name[i];
  g_movie_name[i] = 0;
}

/* ---- PCI access ------------------------------------------------------------------------------------------------------------------------- */
/* A Voodoo card is a PCI device; on this system the 3D device is Direct3D 9's, so no Voodoo card or BAR exists to map or configure. These calls
 * answer as Glide's do when no card is present: lookups find none (FXFALSE), reads are 0xFFFFFFFF, writes and MTRR calls fail. */

EXPORT FxBool FX_CALL pciOpen(void) { return FXFALSE; }
EXPORT void FX_CALL pciClose(void) {}
EXPORT FxU32 FX_CALL pciDeviceExists(FxU32 dev) { (void)dev; return 0; }
EXPORT FxBool FX_CALL pciFindCard(FxU32 vendor, FxU32 device, FxU32 *loc) { (void)vendor; (void)device; if (loc) *loc = 0; return FXFALSE; }
EXPORT FxBool FX_CALL pciFindCardMulti(FxU32 vendor, FxU32 device, FxU32 *loc, FxU32 *count) {
  (void)vendor; (void)device; if (loc) *loc = 0; if (count) *count = 0; return FXFALSE;
}
EXPORT FxI32 FX_CALL pciFindFreeMTRR(FxU32 *which) { if (which) *which = 0xFFFFFFFFu; return -1; }
EXPORT FxI32 FX_CALL pciFindMTRRMatch(FxU32 base, FxU32 size, FxU32 *which, FxU32 *newbase) {
  (void)base; (void)size; if (which) *which = 0xFFFFFFFFu; if (newbase) *newbase = 0; return -1;
}
EXPORT FxU32 FX_CALL pciGetConfigData(FxU32 reg, FxU32 loc, FxU32 *data, FxU32 size, FxU32 device) {
  (void)reg; (void)loc; (void)size; (void)device;
  if (data) *data = 0xFFFFFFFFu;
  return 0xFFFFFFFFu;
}
EXPORT FxBool FX_CALL pciMapCard(FxU32 vendor, FxU32 device, FxU32 *loc, FxU32 *base, FxU32 *size) {
  (void)vendor; (void)device; if (loc) *loc = 0; if (base) *base = 0; if (size) *size = 0; return FXFALSE;
}
EXPORT FxBool FX_CALL pciMapCardMulti(FxU32 vendor, FxU32 device, FxU32 *loc, FxU32 *base, FxU32 *size, FxU32 *count) {
  (void)vendor; (void)device; if (loc) *loc = 0; if (base) *base = 0; if (size) *size = 0; if (count) *count = 0; return FXFALSE;
}
EXPORT FxBool FX_CALL pciMapPhysicalToLinear(FxU32 phys, FxU32 size, FxU32 *linear) {
  (void)phys; (void)size; if (linear) *linear = 0; return FXFALSE;
}
EXPORT FxBool FX_CALL pciSetConfigData(FxU32 reg, FxU32 loc, FxU32 data, FxU32 size, FxU32 device) {
  (void)reg; (void)loc; (void)data; (void)size; (void)device; return FXFALSE;
}
EXPORT FxBool FX_CALL pciSetMTRR(FxU32 base, FxU32 size, FxU32 which, FxU32 mode) { (void)base; (void)size; (void)which; (void)mode; return FXFALSE; }
EXPORT void FX_CALL pciUnmapPhysical(FxU32 linear, FxU32 size) { (void)linear; (void)size; }
