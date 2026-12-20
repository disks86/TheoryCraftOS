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

/* gdiplus.dll: GpGraphics, the clip region, the render-target buffers and the graphics state. Included by gdiplus.c. */

#define MAX_CLIP_RECTS 64
#define MAX_SAVED_STATES 16

typedef struct Clip {
  int count;
  GpRectF rects[MAX_CLIP_RECTS];      /* disjoint rectangles in GDI+ page coordinates */
} Clip;

typedef struct SavedState {
  UINT32 token;
  INT32 compositing_mode, compositing_quality, smoothing_mode, pixel_offset_mode, interpolation_mode;
  Clip clip;
} SavedState;

typedef struct GpGraphics {
  int kind;                           /* 2: graphics */
  GpBitmap *bitmap;                   /* held with a reference when bitmap-backed */
  HDC hdc;                            /* the caller's DC when DC-backed */
  REAL dpi_x, dpi_y;
  GpRectF bounds;                     /* target bounds in GDI+ coordinates (pixels) */
  INT32 compositing_mode;
  INT32 compositing_quality;
  INT32 smoothing_mode;
  INT32 pixel_offset_mode;
  INT32 interpolation_mode;
  Clip clip;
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

static BOOL clip_has_point(const Clip *c, float x, float y) {
  for (int i = 0; i < c->count; ++i) {
    const GpRectF *r = &c->rects[i];
    if (x >= r->X && x < r->X + r->Width && y >= r->Y && y < r->Y + r->Height) return TRUE;
  }
  return FALSE;
}

/* Is pixel (px,py) inside the clip region? Pixel centres lie on integer coordinates for PixelOffsetModeNone/Default,
 * and on half-integers for PixelOffsetModeHalf. */
static BOOL gfx_pixel_visible(GpGraphics *g, INT32 px, INT32 py) {
  const float shift = gfx_shift(g);
  const float cx = (float)px + 0.5f - shift;
  const float cy = (float)py + 0.5f - shift;
  if (cx < g->bounds.X || cy < g->bounds.Y || cx >= g->bounds.X + g->bounds.Width || cy >= g->bounds.Y + g->bounds.Height) return FALSE;
  return clip_has_point(&g->clip, cx, cy);
}

static void clip_set_bounds(Clip *c, const GpRectF *b) {
  c->count = 0;
  if (b->Width > 0.0f && b->Height > 0.0f && c->count < MAX_CLIP_RECTS) {
    c->rects[0] = *b;
    c->count = 1;
  }
}

/* Combine the current clip (a list of disjoint rectangles) with one rectangle according to mode.
 * A grid over all rectangle edges makes every set operation exact; the kept cells are merged into
 * as few rectangles as possible. */
static void clip_combine(Clip *c, const GpRectF *nr, CombineMode mode) {
  GpRectF n = *nr;
  const BOOL valid = n.Width > 0.0f && n.Height > 0.0f;
  if (mode == CombineModeReplace) {
    c->count = 0;
    if (valid) { c->rects[0] = n; c->count = 1; }
    return;
  }
  if (!valid && (mode == CombineModeIntersect || mode == CombineModeComplement)) { c->count = 0; return; }
  if (!valid && (mode == CombineModeUnion || mode == CombineModeExclude)) return;

  float xs[2 * MAX_CLIP_RECTS + 2], ys[2 * MAX_CLIP_RECTS + 2];
  int nx = 0, ny = 0;
  for (int i = 0; i < c->count; ++i) {
    xs[nx++] = c->rects[i].X; xs[nx++] = c->rects[i].X + c->rects[i].Width;
    ys[ny++] = c->rects[i].Y; ys[ny++] = c->rects[i].Y + c->rects[i].Height;
  }
  if (valid) {
    xs[nx++] = n.X; xs[nx++] = n.X + n.Width;
    ys[ny++] = n.Y; ys[ny++] = n.Y + n.Height;
  }
  for (int i = 0; i < nx; ++i) for (int j = i + 1; j < nx; ++j) if (xs[j] < xs[i]) { float t = xs[i]; xs[i] = xs[j]; xs[j] = t; }
  for (int i = 0; i < ny; ++i) for (int j = i + 1; j < ny; ++j) if (ys[j] < ys[i]) { float t = ys[i]; ys[i] = ys[j]; ys[j] = t; }
  int ux = 0, uy = 0;
  for (int i = 0; i < nx; ++i) if (!ux || xs[i] != xs[ux - 1]) xs[ux++] = xs[i];
  for (int i = 0; i < ny; ++i) if (!uy || ys[i] != ys[uy - 1]) ys[uy++] = ys[i];

  Clip out;
  out.count = 0;
  for (int yi = 0; yi + 1 < uy; ++yi) {
    for (int xi = 0; xi + 1 < ux; ++xi) {
      if (xs[xi + 1] <= xs[xi] || ys[yi + 1] <= ys[yi]) continue;
      const float cx = (xs[xi] + xs[xi + 1]) * 0.5f, cy = (ys[yi] + ys[yi + 1]) * 0.5f;
      const BOOL in_old = clip_has_point(c, cx, cy);
      BOOL in_new = FALSE;
      if (valid && cx >= n.X && cx < n.X + n.Width && cy >= n.Y && cy < n.Y + n.Height) in_new = TRUE;
      BOOL keep = FALSE;
      switch (mode) {
        case CombineModeIntersect: keep = in_old && in_new; break;
        case CombineModeUnion: keep = in_old || in_new; break;
        case CombineModeXor: keep = in_old != in_new; break;
        case CombineModeExclude: keep = in_old && !in_new; break;
        case CombineModeComplement: keep = !in_old && in_new; break;
        default: break;
      }
      if (!keep) continue;
      /* Merge with an existing output rectangle that shares a full edge. */
      BOOL merged = FALSE;
      for (int k = 0; k < out.count && !merged; ++k) {
        GpRectF *o = &out.rects[k];
        if (o->Y == ys[yi] && o->Height == ys[yi + 1] - ys[yi] && o->X + o->Width == xs[xi]) {
          o->Width += xs[xi + 1] - xs[xi]; merged = TRUE;
        } else if (o->X == xs[xi] && o->Width == xs[xi + 1] - xs[xi] && o->Y + o->Height == ys[yi]) {
          o->Height += ys[yi + 1] - ys[yi]; merged = TRUE;
        }
      }
      if (!merged && out.count < MAX_CLIP_RECTS) {
        out.rects[out.count].X = xs[xi]; out.rects[out.count].Y = ys[yi];
        out.rects[out.count].Width = xs[xi + 1] - xs[xi]; out.rects[out.count].Height = ys[yi + 1] - ys[yi];
        ++out.count;
      }
    }
  }
  *c = out;
}

static void clip_bounds(const Clip *c, GpRectF *out) {
  if (!c->count) { out->X = out->Y = out->Width = out->Height = 0.0f; return; }
  float x0 = c->rects[0].X, y0 = c->rects[0].Y, x1 = x0 + c->rects[0].Width, y1 = y0 + c->rects[0].Height;
  for (int i = 1; i < c->count; ++i) {
    const GpRectF *r = &c->rects[i];
    if (r->X < x0) x0 = r->X;
    if (r->Y < y0) y0 = r->Y;
    if (r->X + r->Width > x1) x1 = r->X + r->Width;
    if (r->Y + r->Height > y1) y1 = r->Y + r->Height;
  }
  out->X = x0; out->Y = y0; out->Width = x1 - x0; out->Height = y1 - y0;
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
  clip_set_bounds(&g->clip, &g->bounds);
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
  clip_set_bounds(&g->clip, &g->bounds);
  *graphics = g;
  return GP_OK;
}

EXPORT GpStatus WINAPI GdipDeleteGraphics(GpGraphics *graphics) {
  if (!graphics || graphics->kind != 2) return GP_INVALID_PARAMETER;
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

EXPORT GpStatus WINAPI GdipSetClipRect(GpGraphics *graphics, REAL x, REAL y, REAL width, REAL height, CombineMode combine) {
  if (!graphics || graphics->kind != 2) return GP_INVALID_PARAMETER;
  if ((INT32)combine < CombineModeReplace || (INT32)combine > CombineModeComplement) return GP_INVALID_PARAMETER;
  GpRectF r = { x, y, width, height };
  clip_combine(&graphics->clip, &r, combine);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetClipRectI(GpGraphics *graphics, INT32 x, INT32 y, INT32 width, INT32 height, CombineMode combine) {
  return GdipSetClipRect(graphics, (REAL)x, (REAL)y, (REAL)width, (REAL)height, combine);
}
EXPORT GpStatus WINAPI GdipResetClip(GpGraphics *graphics) {
  if (!graphics || graphics->kind != 2) return GP_INVALID_PARAMETER;
  clip_set_bounds(&graphics->clip, &graphics->bounds);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetClipBounds(GpGraphics *graphics, GpRectF *rect) {
  if (!graphics || graphics->kind != 2 || !rect) return GP_INVALID_PARAMETER;
  clip_bounds(&graphics->clip, rect);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetClipBoundsI(GpGraphics *graphics, GpRect *rect) {
  if (!graphics || graphics->kind != 2 || !rect) return GP_INVALID_PARAMETER;
  GpRectF r;
  clip_bounds(&graphics->clip, &r);
  rect->X = (INT32)r.X; rect->Y = (INT32)r.Y; rect->Width = (INT32)r.Width; rect->Height = (INT32)r.Height;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetVisibleClipBounds(GpGraphics *graphics, GpRectF *rect) {
  if (!graphics || graphics->kind != 2 || !rect) return GP_INVALID_PARAMETER;
  GpRectF c;
  clip_bounds(&graphics->clip, &c);
  /* The visible clip is the clip region intersected with the target bounds. */
  float x0 = c.X, y0 = c.Y, x1 = c.X + c.Width, y1 = c.Y + c.Height;
  const float bx0 = graphics->bounds.X, by0 = graphics->bounds.Y;
  const float bx1 = bx0 + graphics->bounds.Width, by1 = by0 + graphics->bounds.Height;
  if (x0 < bx0) x0 = bx0;
  if (y0 < by0) y0 = by0;
  if (x1 > bx1) x1 = bx1;
  if (y1 > by1) y1 = by1;
  if (x1 < x0) x1 = x0;
  if (y1 < y0) y1 = y0;
  rect->X = x0; rect->Y = y0; rect->Width = x1 - x0; rect->Height = y1 - y0;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetVisibleClipBoundsI(GpGraphics *graphics, GpRect *rect) {
  GpRectF r;
  GpStatus st = GdipGetVisibleClipBounds(graphics, &r);
  if (st != GP_OK) return st;
  if (!rect) return GP_INVALID_PARAMETER;
  rect->X = (INT32)r.X; rect->Y = (INT32)r.Y; rect->Width = (INT32)r.Width; rect->Height = (INT32)r.Height;
  return GP_OK;
}

EXPORT GpStatus WINAPI GdipSaveGraphics(GpGraphics *graphics, GraphicsState *state) {
  if (!graphics || graphics->kind != 2 || !state) return GP_INVALID_PARAMETER;
  if (graphics->saved_count >= MAX_SAVED_STATES) return GP_OUT_OF_MEMORY;
  SavedState *s = &graphics->saved[graphics->saved_count++];
  s->token = ++graphics->next_token;
  if (!s->token) s->token = ++graphics->next_token;
  s->compositing_mode = graphics->compositing_mode;
  s->compositing_quality = graphics->compositing_quality;
  s->smoothing_mode = graphics->smoothing_mode;
  s->pixel_offset_mode = graphics->pixel_offset_mode;
  s->interpolation_mode = graphics->interpolation_mode;
  s->clip = graphics->clip;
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
      graphics->clip = s->clip;
      graphics->saved_count = i;
      return GP_OK;
    }
  }
  return GP_INVALID_PARAMETER;
}

EXPORT GpStatus WINAPI GdipGraphicsClear(GpGraphics *graphics, ARGB color) {
  if (!graphics || graphics->kind != 2) return GP_INVALID_PARAMETER;
  GpRectF cb;
  clip_bounds(&graphics->clip, &cb);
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
