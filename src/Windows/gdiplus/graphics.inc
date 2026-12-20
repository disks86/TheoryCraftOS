/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as
 * published by the Free Software Foundation, either version 3 of the
 * License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/* gdiplus.dll: GpGraphics, its world/page transforms and device-space clip region, the render-target buffers and the graphics state. Included by gdiplus.c. */

#define MAX_SAVED_STATES 16

typedef struct SavedState {
  UINT32 token;
  INT32 compositing_mode, compositing_quality, smoothing_mode, pixel_offset_mode, interpolation_mode;
  INT32 text_rendering_hint;
  GpMatrix world;
  GpUnit page_unit;
  REAL page_scale;
  GpRegion *clip;
} SavedState;

typedef struct GpGraphics {
  int kind;                           /* 2: graphics */
  GpBitmap *bitmap;                   /* held with a reference when bitmap-backed */
  HDC hdc;                            /* the caller's DC when DC-backed */
  REAL dpi_x, dpi_y;
  GpRectF bounds;                     /* target bounds in device pixels */
  INT32 compositing_mode;
  INT32 compositing_quality;
  INT32 smoothing_mode;
  INT32 pixel_offset_mode;
  INT32 interpolation_mode;
  INT32 text_rendering_hint;
  GpMatrix world;                     /* world -> page */
  GpUnit page_unit;
  REAL page_scale;
  GpRegion *clip;                     /* device-space clipping region */
  SavedState saved[MAX_SAVED_STATES];
  int saved_count;
  UINT32 next_token;
} GpGraphics;

/* Convenience wrapper structure used by the rasteriser: a rectangle of the target (in pixel coordinates)
 * read into a straight-ARGB uint32 buffer, then written back to the bitmap or DC. */
typedef struct Target {
  GpGraphics *g;
  BOOL active;
  BOOL is_bitmap;
  INT32 bx, by, bw, bh;
  UINT32 *pixels;
  HDC hdc, memdc;
  HBITMAP dib, old_dib;
  void *dib_bits;
} Target;

static GpStatus target_begin(Target *t, GpGraphics *g, INT32 x0, INT32 y0, INT32 x1, INT32 y1) {
  memset(t, 0, sizeof(*t));
  t->g = g;
  INT32 L = (INT32)g->bounds.X, T = (INT32)g->bounds.Y;
  INT32 R = L + (INT32)g->bounds.Width, B = T + (INT32)g->bounds.Height;
  if (x0 < L) x0 = L;
  if (y0 < T) y0 = T;
  if (x1 > R) x1 = R;
  if (y1 > B) y1 = B;
  if (x1 <= x0 || y1 <= y0) return GP_OK;
  const INT32 bw = x1 - x0, bh = y1 - y0;
  t->bx = x0; t->by = y0; t->bw = bw; t->bh = bh;
  t->is_bitmap = g->bitmap != NULL;
  if (t->is_bitmap) {
    t->pixels = mem_alloc((size_t)bw * (size_t)bh * sizeof(UINT32));
    if (!t->pixels) return GP_OUT_OF_MEMORY;
    GpBitmap *b = g->bitmap;
    for (INT32 j = 0; j < bh; ++j) {
      const INT32 py = y0 + j;
      for (INT32 i = 0; i < bw; ++i) {
        const INT32 px = x0 + i;
        t->pixels[(size_t)j * (size_t)bw + (size_t)i] =
            (px >= 0 && py >= 0 && (UINT32)px < b->width && (UINT32)py < b->height) ? bitmap_get_argb(b, (UINT32)px, (UINT32)py) : 0;
      }
    }
  } else {
    BITMAPINFO bi;
    memset(&bi, 0, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = bw;
    bi.bmiHeader.biHeight = -bh;       /* top-down */
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    t->hdc = g->hdc;
    t->memdc = CreateCompatibleDC(g->hdc);
    if (!t->memdc) return GP_OUT_OF_MEMORY;
    t->dib = CreateDIBSection(g->hdc, &bi, DIB_RGB_COLORS, &t->dib_bits, NULL, 0);
    if (!t->dib || !t->dib_bits) {
      if (t->dib) DeleteObject(t->dib);
      DeleteDC(t->memdc);
      memset(t, 0, sizeof(*t));
      return GP_OUT_OF_MEMORY;
    }
    t->old_dib = (HBITMAP)SelectObject(t->memdc, t->dib);
    if (!BitBlt(t->memdc, 0, 0, bw, bh, g->hdc, x0, y0, SRCCOPY)) {
      SelectObject(t->memdc, t->old_dib);
      DeleteObject(t->dib);
      DeleteDC(t->memdc);
      memset(t, 0, sizeof(*t));
      return GP_WIN32_ERROR;
    }
    t->pixels = (UINT32 *)t->dib_bits;
    const size_t n = (size_t)bw * (size_t)bh;
    for (size_t i = 0; i < n; ++i) t->pixels[i] |= 0xFF000000u;      /* an HDC target is opaque to GDI+ compositing */
  }
  t->active = TRUE;
  return GP_OK;
}

static void target_finish(Target *t) {
  if (!t->active) return;
  if (t->is_bitmap) {
    GpBitmap *b = t->g->bitmap;
    for (INT32 j = 0; j < t->bh; ++j) {
      const INT32 py = t->by + j;
      if (py < 0 || (UINT32)py >= b->height) continue;
      for (INT32 i = 0; i < t->bw; ++i) {
        const INT32 px = t->bx + i;
        if (px < 0 || (UINT32)px >= b->width) continue;
        bitmap_set_argb(b, (UINT32)px, (UINT32)py, t->pixels[(size_t)j * (size_t)t->bw + (size_t)i]);
      }
    }
    if (t->pixels) mem_free(t->pixels);
  } else {
    BitBlt(t->hdc, t->bx, t->by, t->bw, t->bh, t->memdc, 0, 0, SRCCOPY);
    SelectObject(t->memdc, t->old_dib);
    DeleteObject(t->dib);
    DeleteDC(t->memdc);
  }
  memset(t, 0, sizeof(*t));
}

/* Composite one source pixel (straight ARGB) with an 8-bit coverage mask onto the target buffer. */
static void target_blend(Target *t, INT32 x, INT32 y, ARGB src, UINT32 cov) {
  if (!t->active || cov == 0) return;
  if (x < t->bx || x >= t->bx + t->bw || y < t->by || y >= t->by + t->bh) return;
  UINT32 *p = &t->pixels[(size_t)(y - t->by) * (size_t)t->bw + (size_t)(x - t->bx)];
  UINT32 sa = (((src >> 24) & 255u) * cov + 127u) / 255u;
  UINT32 sr = (src >> 16) & 255u, sg = (src >> 8) & 255u, sb = src & 255u;
  if (t->g->compositing_mode == CompositingModeSourceCopy) {
    if (sa == 0) *p = 0;
    else *p = (sa << 24) | (sr << 16) | (sg << 8) | sb;
    return;
  }
  const UINT32 d = *p;
  const UINT32 da = d >> 24, dr = (d >> 16) & 255u, dg = (d >> 8) & 255u, db = d & 255u;
  if (sa == 255u) { *p = 0xFF000000u | (sr << 16) | (sg << 8) | sb; return; }
  const UINT32 inv = 255u - sa;
  const UINT32 outa = sa + (da * inv + 127u) / 255u;
  if (outa == 0) { *p = 0; return; }
  UINT32 r = (sr * sa + (dr * da * inv + 127u) / 255u) / outa;
  UINT32 g = (sg * sa + (dg * da * inv + 127u) / 255u) / outa;
  UINT32 b = (sb * sa + (db * da * inv + 127u) / 255u) / outa;
  if (r > 255u) r = 255u;
  if (g > 255u) g = 255u;
  if (b > 255u) b = 255u;
  *p = (outa << 24) | (r << 16) | (g << 8) | b;
}

static void target_put(Target *t, INT32 x, INT32 y, ARGB src) {
  if (!t->active) return;
  if (x < t->bx || x >= t->bx + t->bw || y < t->by || y >= t->by + t->bh) return;
  t->pixels[(size_t)(y - t->by) * (size_t)t->bw + (size_t)(x - t->bx)] = src;
}

static float gfx_shift(GpGraphics *g) { return g->pixel_offset_mode == PixelOffsetModeHalf ? 0.0f : 0.5f; }

/* ---- page units and world/device transforms ---- */
static float graphics_unit_factor_x(GpGraphics *g, GpUnit unit) {
  switch (unit) {
    case UnitPoint: return g->dpi_x / 72.0f;
    case UnitInch: return g->dpi_x;
    case UnitDocument: return g->dpi_x / 300.0f;
    case UnitMillimeter: return g->dpi_x / 25.4f;
    default: return 1.0f;
  }
}
static float graphics_unit_factor_y(GpGraphics *g, GpUnit unit) {
  switch (unit) {
    case UnitPoint: return g->dpi_y / 72.0f;
    case UnitInch: return g->dpi_y;
    case UnitDocument: return g->dpi_y / 300.0f;
    case UnitMillimeter: return g->dpi_y / 25.4f;
    default: return 1.0f;
  }
}
static void graphics_page_matrix(GpGraphics *g, GpMatrix *out) {
  mat_identity(out);
  out->m[0] = g->page_scale * graphics_unit_factor_x(g, g->page_unit);
  out->m[3] = g->page_scale * graphics_unit_factor_y(g, g->page_unit);
}
static void graphics_world_to_device(GpGraphics *g, GpMatrix *out) {
  GpMatrix page;
  graphics_page_matrix(g, &page);
  mat_mul(&g->world, &page, out);
}
static BOOL graphics_device_to_world(GpGraphics *g, GpMatrix *out) {
  GpMatrix page, invp, invw;
  graphics_page_matrix(g, &page);
  if (!mat_inverse(&page, &invp)) return FALSE;
  if (!mat_inverse(&g->world, &invw)) return FALSE;
  mat_mul(&invp, &invw, out);
  return TRUE;
}
static void graphics_page_to_device(GpGraphics *g, GpMatrix *out) { graphics_page_matrix(g, out); }

/* Transform between CoordinateSpaceWorld, CoordinateSpacePage and CoordinateSpaceDevice. */
static BOOL graphics_space_matrix(GpGraphics *g, INT32 src, INT32 dst, GpMatrix *out) {
  GpMatrix a, b, inv;
  switch (src) {
    case CoordinateSpaceWorld: graphics_world_to_device(g, &a); break;
    case CoordinateSpacePage: graphics_page_to_device(g, &a); break;
    case CoordinateSpaceDevice: mat_identity(&a); break;
    default: return FALSE;
  }
  switch (dst) {
    case CoordinateSpaceWorld:
      if (g->page_unit != UnitPixel && g->page_unit != UnitDisplay && g->page_unit != UnitWorld) {
        if (!graphics_device_to_world(g, &b)) return FALSE;
      } else {
        GpMatrix page, invp;
        graphics_page_matrix(g, &page);
        if (!mat_inverse(&page, &invp) || !mat_inverse(&g->world, &inv)) return FALSE;
        mat_mul(&invp, &inv, &b);
      }
      break;
    case CoordinateSpacePage: {
      GpMatrix page;
      graphics_page_matrix(g, &page);
      if (!mat_inverse(&page, &b)) return FALSE;
      break;
    }
    case CoordinateSpaceDevice: mat_identity(&b); break;
    default: return FALSE;
  }
  mat_mul(&a, &b, out);
  return TRUE;
}

static BOOL clip_has_point(GpRegion *clip, float x, float y) { return reg_contains(clip, x, y); }

/* Is pixel (px,py) inside the clip region? Pixel centres lie on integer coordinates for PixelOffsetModeNone/Default,
 * and on half-integers for PixelOffsetModeHalf. */
static BOOL gfx_pixel_visible(GpGraphics *g, INT32 px, INT32 py) {
  const float shift = gfx_shift(g);
  const float cx = (float)px + 0.5f - shift;
  const float cy = (float)py + 0.5f - shift;
  if (cx < g->bounds.X || cy < g->bounds.Y || cx >= g->bounds.X + g->bounds.Width || cy >= g->bounds.Y + g->bounds.Height) return FALSE;
  return clip_has_point(g->clip, cx, cy);
}
static void graphics_set_clip_rect_device(GpGraphics *g, const GpRectF *r) {
  GpRegion *nr = reg_from_rect(r->X, r->Y, r->Width, r->Height);
  if (!nr) return;
  if (g->clip) { reg_clear(g->clip); mem_free(g->clip); }
  g->clip = nr;
}
static void graphics_clip_combine(GpGraphics *g, const GpRegion *region, CombineMode mode) {
  if (!g->clip) {
    GpRegion *empty = reg_new(REG_EMPTY);
    if (!empty) return;
    g->clip = empty;
  }
  if (mode == CombineModeReplace) {
    GpRegion *c = reg_clone(region);
    if (c) { reg_clear(g->clip); mem_free(g->clip); g->clip = c; }
    return;
  }
  if (region) reg_combine_move(g->clip, region, mode);
}

static GpGraphics *graphics_alloc(void) {
  GpGraphics *g = mem_alloc(sizeof(*g));
  if (!g) return NULL;
  g->kind = 2;
  g->compositing_mode = CompositingModeSourceOver;
  g->compositing_quality = CompositingQualityDefault;
  g->smoothing_mode = SmoothingModeDefault;
  g->pixel_offset_mode = PixelOffsetModeDefault;
  g->interpolation_mode = InterpolationModeDefault;
  mat_identity(&g->world);
  g->page_unit = UnitDisplay;
  g->page_scale = 1.0f;
  g->clip = reg_new(REG_EMPTY);
  if (!g->clip) { mem_free(g); return NULL; }
  return g;
}

static GpStatus graphics_from_hdc(HDC hdc, GpGraphics **out) {
  if (!out) return GP_INVALID_PARAMETER;
  *out = NULL;
  GpStatus st = check_initialized();
  if (st != GP_OK) return st;
  if (!hdc) return GP_OUT_OF_MEMORY;      /* Windows reports OutOfMemory for a NULL DC */
  GpGraphics *g = graphics_alloc();
  if (!g) return GP_OUT_OF_MEMORY;
  g->hdc = hdc;
  RECT rc;
  if (GetClipBox(hdc, &rc) > 0 && rc.right > rc.left && rc.bottom > rc.top) {
    g->bounds.X = (REAL)rc.left; g->bounds.Y = (REAL)rc.top;
    g->bounds.Width = (REAL)(rc.right - rc.left); g->bounds.Height = (REAL)(rc.bottom - rc.top);
  } else {
    const int w = GetDeviceCaps(hdc, HORZRES), h = GetDeviceCaps(hdc, VERTRES);
    g->bounds.X = 0.0f; g->bounds.Y = 0.0f;
    g->bounds.Width = (REAL)(w > 0 ? w : 0); g->bounds.Height = (REAL)(h > 0 ? h : 0);
  }
  g->dpi_x = (REAL)GetDeviceCaps(hdc, LOGPIXELSX);
  g->dpi_y = (REAL)GetDeviceCaps(hdc, LOGPIXELSY);
  if (!(g->dpi_x > 0.0f)) g->dpi_x = 96.0f;
  if (!(g->dpi_y > 0.0f)) g->dpi_y = 96.0f;
  graphics_set_clip_rect_device(g, &g->bounds);
  *out = g;
  return GP_OK;
}

EXPORT GpStatus WINAPI GdipCreateFromHDC(HDC hdc, GpGraphics **graphics) { return graphics_from_hdc(hdc, graphics); }
EXPORT GpStatus WINAPI GdipCreateFromHDC2(HDC hdc, HANDLE hToken, GpGraphics **graphics) { (void)hToken; return graphics_from_hdc(hdc, graphics); }

EXPORT GpStatus WINAPI GdipGetImageGraphicsContext(GpImage *image, GpGraphics **graphics) {
  if (!graphics) return GP_INVALID_PARAMETER;
  *graphics = NULL;
  GpStatus st = check_initialized();
  if (st != GP_OK) return st;
  if (!image) return GP_INVALID_PARAMETER;
  GpBitmap *b = (GpBitmap *)image;
  if (b->kind != 1) return GP_INVALID_PARAMETER;
  GpGraphics *g = graphics_alloc();
  if (!g) return GP_OUT_OF_MEMORY;
  g->bitmap = b;
  b->refs++;
  g->dpi_x = b->res_x;
  g->dpi_y = b->res_y;
  g->bounds.X = 0.0f; g->bounds.Y = 0.0f;
  g->bounds.Width = (REAL)b->width; g->bounds.Height = (REAL)b->height;
  graphics_set_clip_rect_device(g, &g->bounds);
  *graphics = g;
  return GP_OK;
}

EXPORT GpStatus WINAPI GdipDeleteGraphics(GpGraphics *graphics) {
  if (!graphics || graphics->kind != 2) return GP_INVALID_PARAMETER;
  for (int i = 0; i < graphics->saved_count; ++i)
    if (graphics->saved[i].clip) { reg_clear(graphics->saved[i].clip); mem_free(graphics->saved[i].clip); }
  if (graphics->clip) { reg_clear(graphics->clip); mem_free(graphics->clip); }
  if (graphics->bitmap) bitmap_release(graphics->bitmap);
  mem_free(graphics);
  return GP_OK;
}

EXPORT GpStatus WINAPI GdipFlush(GpGraphics *graphics, GpFlushIntention intention) {
  if (!graphics || graphics->kind != 2) return GP_INVALID_PARAMETER;
  (void)intention;
  return GP_OK;
}

EXPORT GpStatus WINAPI GdipGetDpiX(GpGraphics *graphics, REAL *dpi) {
  if (!graphics || graphics->kind != 2 || !dpi) return GP_INVALID_PARAMETER;
  *dpi = graphics->dpi_x; return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetDpiY(GpGraphics *graphics, REAL *dpi) {
  if (!graphics || graphics->kind != 2 || !dpi) return GP_INVALID_PARAMETER;
  *dpi = graphics->dpi_y; return GP_OK;
}

EXPORT GpStatus WINAPI GdipSetCompositingMode(GpGraphics *graphics, CompositingMode mode) {
  if (!graphics || graphics->kind != 2) return GP_INVALID_PARAMETER;
  if ((INT32)mode != CompositingModeSourceOver && (INT32)mode != CompositingModeSourceCopy) return GP_INVALID_PARAMETER;
  graphics->compositing_mode = (INT32)mode; return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetCompositingMode(GpGraphics *graphics, CompositingMode *mode) {
  if (!graphics || graphics->kind != 2 || !mode) return GP_INVALID_PARAMETER;
  *mode = (CompositingMode)graphics->compositing_mode; return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetCompositingQuality(GpGraphics *graphics, CompositingQuality quality) {
  if (!graphics || graphics->kind != 2) return GP_INVALID_PARAMETER;
  if ((INT32)quality < 0 || (INT32)quality > 4) return GP_INVALID_PARAMETER;
  graphics->compositing_quality = (INT32)quality; return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetCompositingQuality(GpGraphics *graphics, CompositingQuality *quality) {
  if (!graphics || graphics->kind != 2 || !quality) return GP_INVALID_PARAMETER;
  *quality = (CompositingQuality)graphics->compositing_quality; return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetSmoothingMode(GpGraphics *graphics, SmoothingMode mode) {
  if (!graphics || graphics->kind != 2) return GP_INVALID_PARAMETER;
  if ((INT32)mode < 0 || (INT32)mode > 5) return GP_INVALID_PARAMETER;
  graphics->smoothing_mode = (INT32)mode; return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetSmoothingMode(GpGraphics *graphics, SmoothingMode *mode) {
  if (!graphics || graphics->kind != 2 || !mode) return GP_INVALID_PARAMETER;
  *mode = (SmoothingMode)graphics->smoothing_mode; return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetPixelOffsetMode(GpGraphics *graphics, PixelOffsetMode mode) {
  if (!graphics || graphics->kind != 2) return GP_INVALID_PARAMETER;
  if ((INT32)mode < 0 || (INT32)mode > 4) return GP_INVALID_PARAMETER;
  graphics->pixel_offset_mode = (INT32)mode; return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetPixelOffsetMode(GpGraphics *graphics, PixelOffsetMode *mode) {
  if (!graphics || graphics->kind != 2 || !mode) return GP_INVALID_PARAMETER;
  *mode = (PixelOffsetMode)graphics->pixel_offset_mode; return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetInterpolationMode(GpGraphics *graphics, InterpolationMode mode) {
  if (!graphics || graphics->kind != 2) return GP_INVALID_PARAMETER;
  if ((INT32)mode < 0 || (INT32)mode > 7) return GP_INVALID_PARAMETER;
  graphics->interpolation_mode = (INT32)mode; return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetInterpolationMode(GpGraphics *graphics, InterpolationMode *mode) {
  if (!graphics || graphics->kind != 2 || !mode) return GP_INVALID_PARAMETER;
  *mode = (InterpolationMode)graphics->interpolation_mode; return GP_OK;
}

/* ---- world transform ---- */
EXPORT GpStatus WINAPI GdipSetWorldTransform(GpGraphics *graphics, GpMatrix *matrix) {
  if (!graphics || graphics->kind != 2 || !matrix) return GP_INVALID_PARAMETER;
  graphics->world = *matrix;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipResetWorldTransform(GpGraphics *graphics) {
  if (!graphics || graphics->kind != 2) return GP_INVALID_PARAMETER;
  mat_identity(&graphics->world);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetWorldTransform(GpGraphics *graphics, GpMatrix *matrix) {
  if (!graphics || graphics->kind != 2 || !matrix) return GP_INVALID_PARAMETER;
  *matrix = graphics->world;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipMultiplyWorldTransform(GpGraphics *graphics, const GpMatrix *matrix, INT32 order) {
  if (!graphics || graphics->kind != 2 || !matrix || !valid_order(order)) return GP_INVALID_PARAMETER;
  mat_combine(&graphics->world, matrix, order);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipTranslateWorldTransform(GpGraphics *graphics, REAL dx, REAL dy, INT32 order) {
  if (!graphics || graphics->kind != 2 || !valid_order(order)) return GP_INVALID_PARAMETER;
  mat_translate(&graphics->world, dx, dy, order);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipScaleWorldTransform(GpGraphics *graphics, REAL sx, REAL sy, INT32 order) {
  if (!graphics || graphics->kind != 2 || !valid_order(order)) return GP_INVALID_PARAMETER;
  mat_scale(&graphics->world, sx, sy, order);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipRotateWorldTransform(GpGraphics *graphics, REAL angle, INT32 order) {
  if (!graphics || graphics->kind != 2 || !valid_order(order)) return GP_INVALID_PARAMETER;
  mat_rotate(&graphics->world, angle, order);
  return GP_OK;
}

/* ---- page unit / scale ---- */
EXPORT GpStatus WINAPI GdipGetPageUnit(GpGraphics *graphics, GpUnit *unit) {
  if (!graphics || graphics->kind != 2 || !unit) return GP_INVALID_PARAMETER;
  *unit = graphics->page_unit;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetPageScale(GpGraphics *graphics, REAL *scale) {
  if (!graphics || graphics->kind != 2 || !scale) return GP_INVALID_PARAMETER;
  *scale = graphics->page_scale;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetPageUnit(GpGraphics *graphics, GpUnit unit) {
  if (!graphics || graphics->kind != 2 || !valid_unit(unit)) return GP_INVALID_PARAMETER;
  graphics->page_unit = unit;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetPageScale(GpGraphics *graphics, REAL scale) {
  if (!graphics || graphics->kind != 2 || !(scale > 0.0f)) return GP_INVALID_PARAMETER;
  graphics->page_scale = scale;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipResetPageTransform(GpGraphics *graphics) {
  if (!graphics || graphics->kind != 2) return GP_INVALID_PARAMETER;
  graphics->page_unit = UnitDisplay;
  graphics->page_scale = 1.0f;
  return GP_OK;
}

/* ---- transforms of points between coordinate spaces ---- */
EXPORT GpStatus WINAPI GdipTransformPoints(GpGraphics *graphics, INT32 dest_space, INT32 src_space, GpPointF *points, INT32 count) {
  if (!graphics || graphics->kind != 2 || !points || count <= 0) return GP_INVALID_PARAMETER;
  if (src_space < CoordinateSpaceWorld || src_space > CoordinateSpaceDevice) return GP_INVALID_PARAMETER;
  if (dest_space < CoordinateSpaceWorld || dest_space > CoordinateSpaceDevice) return GP_INVALID_PARAMETER;
  GpMatrix m;
  if (!graphics_space_matrix(graphics, src_space, dest_space, &m)) return GP_INVALID_PARAMETER;
  for (INT32 i = 0; i < count; ++i) {
    float x, y;
    mat_apply(&m, points[i].X, points[i].Y, &x, &y);
    points[i].X = x; points[i].Y = y;
  }
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipTransformPointsI(GpGraphics *graphics, INT32 dest_space, INT32 src_space, GpPoint *points, INT32 count) {
  if (!points || count <= 0) return GP_INVALID_PARAMETER;
  GpPointF *pf = mem_alloc((size_t)count * sizeof(*pf));
  if (!pf) return GP_OUT_OF_MEMORY;
  for (INT32 i = 0; i < count; ++i) { pf[i].X = (REAL)points[i].X; pf[i].Y = (REAL)points[i].Y; }
  GpStatus st = GdipTransformPoints(graphics, dest_space, src_space, pf, count);
  if (st == GP_OK)
    for (INT32 i = 0; i < count; ++i) { points[i].X = (INT32)pf[i].X; points[i].Y = (INT32)pf[i].Y; }
  mem_free(pf);
  return st;
}

/* ---- clipping ---- */
static void graphics_clip_rect_world(GpGraphics *graphics, REAL x, REAL y, REAL width, REAL height, CombineMode combine, BOOL *done) {
  *done = FALSE;
  if ((INT32)combine < CombineModeReplace || (INT32)combine > CombineModeComplement) return;
  *done = TRUE;
  if (!(width > 0.0f) || !(height > 0.0f)) {
    if (combine == CombineModeReplace || combine == CombineModeIntersect || combine == CombineModeComplement) {
      GpRegion *empty = reg_new(REG_EMPTY);
      if (empty) { graphics_clip_combine(graphics, empty, CombineModeReplace); reg_clear(empty); mem_free(empty); }
    }
    return;
  }
  GpMatrix wd;
  graphics_world_to_device(graphics, &wd);
  GpPath *path = path_alloc(FillModeAlternate);
  if (!path) return;
  path_push(path, PathPointTypeStart, x, y);
  path_push(path, PathPointTypeLine, x + width, y);
  path_push(path, PathPointTypeLine, x + width, y + height);
  path_push(path, (BYTE)(PathPointTypeLine | PathPointTypeCloseSubpath), x, y + height);
  GdipTransformPath(path, &wd);
  GpRegion *r = reg_from_path(path);
  path_free(path);
  if (!r) return;
  graphics_clip_combine(graphics, r, combine);
  reg_clear(r); mem_free(r);
}
EXPORT GpStatus WINAPI GdipSetClipRect(GpGraphics *graphics, REAL x, REAL y, REAL width, REAL height, CombineMode combine) {
  if (!graphics || graphics->kind != 2) return GP_INVALID_PARAMETER;
  if ((INT32)combine < CombineModeReplace || (INT32)combine > CombineModeComplement) return GP_INVALID_PARAMETER;
  BOOL done;
  graphics_clip_rect_world(graphics, x, y, width, height, combine, &done);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetClipRectI(GpGraphics *graphics, INT32 x, INT32 y, INT32 width, INT32 height, CombineMode combine) {
  return GdipSetClipRect(graphics, (REAL)x, (REAL)y, (REAL)width, (REAL)height, combine);
}
EXPORT GpStatus WINAPI GdipSetClipPath(GpGraphics *graphics, GpPath *path, CombineMode combine) {
  if (!graphics || graphics->kind != 2 || !path || path->kind != 3) return GP_INVALID_PARAMETER;
  if ((INT32)combine < CombineModeReplace || (INT32)combine > CombineModeComplement) return GP_INVALID_PARAMETER;
  GpPath *copy = NULL;
  if (GdipClonePath(path, &copy) != GP_OK) return GP_OUT_OF_MEMORY;
  GpMatrix wd;
  graphics_world_to_device(graphics, &wd);
  GdipTransformPath(copy, &wd);
  GpRegion *r = reg_from_path(copy);
  path_free(copy);
  if (!r) return GP_OUT_OF_MEMORY;
  graphics_clip_combine(graphics, r, combine);
  reg_clear(r); mem_free(r);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetClipRegion(GpGraphics *graphics, GpRegion *region, CombineMode combine) {
  if (!graphics || graphics->kind != 2 || !region) return GP_INVALID_PARAMETER;
  if ((INT32)combine < CombineModeReplace || (INT32)combine > CombineModeComplement) return GP_INVALID_PARAMETER;
  GpRegion *r = reg_clone(region);
  if (!r) return GP_OUT_OF_MEMORY;
  GpMatrix wd;
  graphics_world_to_device(graphics, &wd);
  reg_transform_tree(r, &wd);
  graphics_clip_combine(graphics, r, combine);
  reg_clear(r); mem_free(r);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetClipGraphics(GpGraphics *graphics, GpGraphics *source, CombineMode combine) {
  if (!graphics || graphics->kind != 2 || !source || source->kind != 2) return GP_INVALID_PARAMETER;
  if ((INT32)combine < CombineModeReplace || (INT32)combine > CombineModeComplement) return GP_INVALID_PARAMETER;
  graphics_clip_combine(graphics, source->clip, combine);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetClipHrgn(GpGraphics *graphics, HRGN hrgn, CombineMode combine) {
  if (!graphics || graphics->kind != 2 || !hrgn) return GP_INVALID_PARAMETER;
  if ((INT32)combine < CombineModeReplace || (INT32)combine > CombineModeComplement) return GP_INVALID_PARAMETER;
  GpRegion *r = NULL;
  GpStatus st = GdipCreateRegionHrgn(hrgn, &r);
  if (st != GP_OK) return st;
  graphics_clip_combine(graphics, r, combine);
  reg_clear(r); mem_free(r);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipResetClip(GpGraphics *graphics) {
  if (!graphics || graphics->kind != 2) return GP_INVALID_PARAMETER;
  graphics_set_clip_rect_device(graphics, &graphics->bounds);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipTranslateClip(GpGraphics *graphics, REAL dx, REAL dy) {
  if (!graphics || graphics->kind != 2) return GP_INVALID_PARAMETER;
  GpMatrix wd;
  graphics_world_to_device(graphics, &wd);
  float x0, y0, x1, y1;
  mat_apply(&wd, 0.0f, 0.0f, &x0, &y0);
  mat_apply(&wd, dx, dy, &x1, &y1);
  reg_translate_tree(graphics->clip, x1 - x0, y1 - y0);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipTranslateClipI(GpGraphics *graphics, INT32 dx, INT32 dy) {
  return GdipTranslateClip(graphics, (REAL)dx, (REAL)dy);
}
EXPORT GpStatus WINAPI GdipGetClip(GpGraphics *graphics, GpRegion *region) {
  if (!graphics || graphics->kind != 2 || !region) return GP_INVALID_PARAMETER;
  GpRegion *r = reg_clone(graphics->clip);
  if (!r) return GP_OUT_OF_MEMORY;
  GpMatrix dw;
  if (graphics_device_to_world(graphics, &dw)) reg_transform_tree(r, &dw);
  reg_assign_move(region, r);
  return GP_OK;
}
static BOOL clip_region_empty_device(GpGraphics *g) {
  const RegBounds b = reg_bounds(g->clip);
  return b.empty;
}
static void graphics_clip_bounds_world(GpGraphics *g, const GpRectF *dev, GpRectF *out) {
  GpMatrix dw;
  if (dev->Width <= 0.0f || dev->Height <= 0.0f) {
    out->X = out->Y = out->Width = out->Height = 0.0f;
    return;
  }
  if (!graphics_device_to_world(g, &dw)) {
    /* Non-invertible transform: report the device rectangle. */
    *out = *dev;
    return;
  }
  const float xs[4] = { dev->X, dev->X + dev->Width, dev->X + dev->Width, dev->X };
  const float ys[4] = { dev->Y, dev->Y, dev->Y + dev->Height, dev->Y + dev->Height };
  float x0 = 1.0e30f, y0 = 1.0e30f, x1 = -1.0e30f, y1 = -1.0e30f;
  for (int i = 0; i < 4; ++i) {
    float tx, ty;
    mat_apply(&dw, xs[i], ys[i], &tx, &ty);
    if (tx < x0) x0 = tx; if (ty < y0) y0 = ty;
    if (tx > x1) x1 = tx; if (ty > y1) y1 = ty;
  }
  out->X = x0; out->Y = y0; out->Width = x1 - x0; out->Height = y1 - y0;
}
EXPORT GpStatus WINAPI GdipGetClipBounds(GpGraphics *graphics, GpRectF *rect) {
  if (!graphics || graphics->kind != 2 || !rect) return GP_INVALID_PARAMETER;
  GpRectF dev;
  const RegBounds b = reg_bounds(graphics->clip);
  if (b.empty || b.infinite) {
    if (b.infinite) dev = graphics->bounds;
    else { rect->X = rect->Y = rect->Width = rect->Height = 0.0f; return GP_OK; }
  } else dev = b.r;
  graphics_clip_bounds_world(graphics, &dev, rect);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetClipBoundsI(GpGraphics *graphics, GpRect *rect) {
  if (!graphics || graphics->kind != 2 || !rect) return GP_INVALID_PARAMETER;
  GpRectF r;
  GdipGetClipBounds(graphics, &r);
  rect->X = (INT32)r.X; rect->Y = (INT32)r.Y; rect->Width = (INT32)r.Width; rect->Height = (INT32)r.Height;
  return GP_OK;
}
static void visible_clip_bounds_device(GpGraphics *g, GpRectF *out) {
  GpRectF c;
  const RegBounds b = reg_bounds(g->clip);
  if (b.infinite) c = g->bounds;
  else if (b.empty) { out->X = out->Y = out->Width = out->Height = 0.0f; return; }
  else c = b.r;
  const float bx0 = g->bounds.X, by0 = g->bounds.Y;
  const float bx1 = bx0 + g->bounds.Width, by1 = by0 + g->bounds.Height;
  float x0 = c.X, y0 = c.Y, x1 = c.X + c.Width, y1 = c.Y + c.Height;
  if (x0 < bx0) x0 = bx0;
  if (y0 < by0) y0 = by0;
  if (x1 > bx1) x1 = bx1;
  if (y1 > by1) y1 = by1;
  if (x1 < x0) x1 = x0;
  if (y1 < y0) y1 = y0;
  out->X = x0; out->Y = y0; out->Width = x1 - x0; out->Height = y1 - y0;
}
EXPORT GpStatus WINAPI GdipGetVisibleClipBounds(GpGraphics *graphics, GpRectF *rect) {
  if (!graphics || graphics->kind != 2 || !rect) return GP_INVALID_PARAMETER;
  GpRectF dev;
  visible_clip_bounds_device(graphics, &dev);
  graphics_clip_bounds_world(graphics, &dev, rect);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetVisibleClipBoundsI(GpGraphics *graphics, GpRect *rect) {
  if (!graphics || graphics->kind != 2 || !rect) return GP_INVALID_PARAMETER;
  GpRectF r;
  GdipGetVisibleClipBounds(graphics, &r);
  rect->X = (INT32)r.X; rect->Y = (INT32)r.Y; rect->Width = (INT32)r.Width; rect->Height = (INT32)r.Height;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipIsClipEmpty(GpGraphics *graphics, BOOL *result) {
  if (!graphics || graphics->kind != 2 || !result) return GP_INVALID_PARAMETER;
  *result = clip_region_empty_device(graphics);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipIsVisibleClipEmpty(GpGraphics *graphics, BOOL *result) {
  if (!graphics || graphics->kind != 2 || !result) return GP_INVALID_PARAMETER;
  GpRectF dev;
  visible_clip_bounds_device(graphics, &dev);
  *result = dev.Width <= 0.0f || dev.Height <= 0.0f;
  return GP_OK;
}

/* ---- visibility queries ---- */
static BOOL graphics_visible_point_device(GpGraphics *g, float dx, float dy) {
  if (dx < g->bounds.X || dy < g->bounds.Y || dx >= g->bounds.X + g->bounds.Width || dy >= g->bounds.Y + g->bounds.Height) return FALSE;
  return reg_contains(g->clip, dx, dy);
}
EXPORT GpStatus WINAPI GdipIsVisiblePoint(GpGraphics *graphics, REAL x, REAL y, BOOL *result) {
  if (!graphics || graphics->kind != 2 || !result) return GP_INVALID_PARAMETER;
  GpMatrix wd;
  graphics_world_to_device(graphics, &wd);
  float dx, dy;
  mat_apply(&wd, x, y, &dx, &dy);
  *result = graphics_visible_point_device(graphics, dx, dy);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipIsVisiblePointI(GpGraphics *graphics, INT32 x, INT32 y, BOOL *result) {
  return GdipIsVisiblePoint(graphics, (REAL)x, (REAL)y, result);
}
EXPORT GpStatus WINAPI GdipIsVisibleRect(GpGraphics *graphics, REAL x, REAL y, REAL width, REAL height, BOOL *result) {
  if (!graphics || graphics->kind != 2 || !result) return GP_INVALID_PARAMETER;
  if (!(width > 0.0f) || !(height > 0.0f)) { *result = FALSE; return GP_OK; }
  GpMatrix wd;
  graphics_world_to_device(graphics, &wd);
  const float xs[4] = { x, x + width, x + width, x };
  const float ys[4] = { y, y, y + height, y + height };
  float minx = 1.0e30f, miny = 1.0e30f, maxx = -1.0e30f, maxy = -1.0e30f;
  for (int i = 0; i < 4; ++i) {
    float tx, ty;
    mat_apply(&wd, xs[i], ys[i], &tx, &ty);
    if (tx < minx) minx = tx; if (ty < miny) miny = ty;
    if (tx > maxx) maxx = tx; if (ty > maxy) maxy = ty;
  }
  /* Test the center, corners and edge midpoints of the transformed bounding box. */
  const float px[9] = { (minx + maxx) * 0.5f, minx, maxx, minx, maxx, minx, maxx, (minx + maxx) * 0.5f, (minx + maxx) * 0.5f };
  const float py[9] = { (miny + maxy) * 0.5f, miny, miny, maxy, maxy, (miny + maxy) * 0.5f, (miny + maxy) * 0.5f, miny, maxy };
  BOOL vis = FALSE;
  for (int i = 0; i < 9 && !vis; ++i) if (graphics_visible_point_device(graphics, px[i], py[i])) vis = TRUE;
  if (!vis) {
    /* Also test clip region bounds center against the transformed rectangle. */
    const RegBounds b = reg_bounds(graphics->clip);
    if (!b.empty && !b.infinite) {
      const float cx = b.r.X + b.r.Width * 0.5f, cy = b.r.Y + b.r.Height * 0.5f;
      if (cx >= minx && cx <= maxx && cy >= miny && cy <= maxy) vis = TRUE;
    }
  }
  *result = vis;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipIsVisibleRectI(GpGraphics *graphics, INT32 x, INT32 y, INT32 width, INT32 height, BOOL *result) {
  return GdipIsVisibleRect(graphics, (REAL)x, (REAL)y, (REAL)width, (REAL)height, result);
}
EXPORT GpStatus WINAPI GdipIsVisiblePathPoint(GpPath *path, REAL x, REAL y, GpGraphics *graphics, BOOL *result) {
  if (!path || path->kind != 3 || !result) return GP_INVALID_PARAMETER;
  if (graphics && graphics->kind != 2) return GP_INVALID_PARAMETER;
  FlatPath fp;
  if (!path_flatten(path, &fp)) return GP_OUT_OF_MEMORY;
  BOOL inside = flat_contains(&fp, x, y);
  flat_free(&fp);
  if (inside && graphics) {
    BOOL vis = FALSE;
    GdipIsVisiblePoint(graphics, x, y, &vis);
    inside = vis;
  }
  *result = inside;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipIsVisiblePathPointI(GpPath *path, INT32 x, INT32 y, GpGraphics *graphics, BOOL *result) {
  return GdipIsVisiblePathPoint(path, (REAL)x, (REAL)y, graphics, result);
}
EXPORT GpStatus WINAPI GdipIsVisibleRegionPoint(GpRegion *region, REAL x, REAL y, GpGraphics *graphics, BOOL *result) {
  if (!region || !result) return GP_INVALID_PARAMETER;
  if (graphics && graphics->kind != 2) return GP_INVALID_PARAMETER;
  BOOL inside = region_visible_point(region, graphics, x, y);
  if (inside && graphics) {
    BOOL vis = FALSE;
    GdipIsVisiblePoint(graphics, x, y, &vis);
    inside = vis;
  }
  *result = inside;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipIsVisibleRegionPointI(GpRegion *region, INT32 x, INT32 y, GpGraphics *graphics, BOOL *result) {
  return GdipIsVisibleRegionPoint(region, (REAL)x, (REAL)y, graphics, result);
}
EXPORT GpStatus WINAPI GdipIsVisibleRegionRect(GpRegion *region, REAL x, REAL y, REAL width, REAL height, GpGraphics *graphics, BOOL *result) {
  if (!region || !result) return GP_INVALID_PARAMETER;
  if (graphics && graphics->kind != 2) return GP_INVALID_PARAMETER;
  BOOL inside = region_visible_rect(region, graphics, x, y, width, height);
  if (inside && graphics) {
    BOOL vis = FALSE;
    GdipIsVisibleRect(graphics, x, y, width, height, &vis);
    inside = vis;
  }
  *result = inside;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipIsVisibleRegionRectI(GpRegion *region, INT32 x, INT32 y, INT32 width, INT32 height, GpGraphics *graphics, BOOL *result) {
  return GdipIsVisibleRegionRect(region, (REAL)x, (REAL)y, (REAL)width, (REAL)height, graphics, result);
}

/* ---- saved graphics state ---- */
EXPORT GpStatus WINAPI GdipSaveGraphics(GpGraphics *graphics, GraphicsState *state) {
  if (!graphics || graphics->kind != 2 || !state) return GP_INVALID_PARAMETER;
  if (graphics->saved_count >= MAX_SAVED_STATES) return GP_OUT_OF_MEMORY;
  SavedState *s = &graphics->saved[graphics->saved_count++];
  memset(s, 0, sizeof(*s));
  s->token = ++graphics->next_token;
  if (!s->token) s->token = ++graphics->next_token;
  s->compositing_mode = graphics->compositing_mode;
  s->compositing_quality = graphics->compositing_quality;
  s->smoothing_mode = graphics->smoothing_mode;
  s->pixel_offset_mode = graphics->pixel_offset_mode;
  s->interpolation_mode = graphics->interpolation_mode;
  s->text_rendering_hint = graphics->text_rendering_hint;
  s->world = graphics->world;
  s->page_unit = graphics->page_unit;
  s->page_scale = graphics->page_scale;
  s->clip = reg_clone(graphics->clip);
  if (!s->clip) { --graphics->saved_count; return GP_OUT_OF_MEMORY; }
  *state = (GraphicsState)s->token;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipRestoreGraphics(GpGraphics *graphics, GraphicsState state) {
  if (!graphics || graphics->kind != 2 || state == 0) return GP_INVALID_PARAMETER;
  for (int i = graphics->saved_count - 1; i >= 0; --i) {
    if (graphics->saved[i].token == (UINT32)state) {
      SavedState *s = &graphics->saved[i];
      graphics->compositing_mode = s->compositing_mode;
      graphics->compositing_quality = s->compositing_quality;
      graphics->smoothing_mode = s->smoothing_mode;
      graphics->pixel_offset_mode = s->pixel_offset_mode;
      graphics->interpolation_mode = s->interpolation_mode;
      graphics->text_rendering_hint = s->text_rendering_hint;
      graphics->world = s->world;
      graphics->page_unit = s->page_unit;
      graphics->page_scale = s->page_scale;
      GpRegion *old = graphics->clip;
      graphics->clip = s->clip;
      s->clip = NULL;
      if (old) { reg_clear(old); mem_free(old); }
      for (int k = i + 1; k < graphics->saved_count; ++k)
        if (graphics->saved[k].clip) { reg_clear(graphics->saved[k].clip); mem_free(graphics->saved[k].clip); }
      graphics->saved_count = i;
      return GP_OK;
    }
  }
  return GP_INVALID_PARAMETER;
}

EXPORT GpStatus WINAPI GdipGraphicsClear(GpGraphics *graphics, ARGB color) {
  if (!graphics || graphics->kind != 2) return GP_INVALID_PARAMETER;
  GpRectF cb;
  const RegBounds b = reg_bounds(graphics->clip);
  if (b.infinite) cb = graphics->bounds;
  else if (b.empty) cb = (GpRectF){ 0, 0, 0, 0 };
  else cb = b.r;
  if (cb.Width <= 0.0f || cb.Height <= 0.0f) return GP_OK;
  const INT32 x0 = (INT32)(cb.X < graphics->bounds.X ? graphics->bounds.X : cb.X);
  const INT32 y0 = (INT32)(cb.Y < graphics->bounds.Y ? graphics->bounds.Y : cb.Y);
  const INT32 bx1 = (INT32)(cb.X + cb.Width), by1 = (INT32)(cb.Y + cb.Height);
  Target t;
  GpStatus st = target_begin(&t, graphics, x0, y0, bx1, by1);
  if (st != GP_OK) return st;
  if (t.active) {
    for (INT32 y = t.by; y < t.by + t.bh; ++y)
      for (INT32 x = t.bx; x < t.bx + t.bw; ++x)
        if (gfx_pixel_visible(graphics, x, y)) target_put(&t, x, y, color);
    target_finish(&t);
  }
  return GP_OK;
}

/* bbox as integer pixel indices covering a shape whose bounds are in standard coordinates */
static void pixel_bbox_std(float x0, float y0, float x1, float y1, INT32 *px0, INT32 *py0, INT32 *px1, INT32 *py1) {
  if (x1 < x0) { float t = x0; x0 = x1; x1 = t; }
  if (y1 < y0) { float t = y0; y0 = y1; y1 = t; }
  INT32 ix0 = (INT32)x0; if ((float)ix0 > x0) --ix0;
  INT32 iy0 = (INT32)y0; if ((float)iy0 > y0) --iy0;
  INT32 ix1 = (INT32)x1; if ((float)ix1 < x1) ++ix1;
  INT32 iy1 = (INT32)y1; if ((float)iy1 < y1) ++iy1;
  *px0 = ix0; *py0 = iy0; *px1 = ix1; *py1 = iy1;
}
