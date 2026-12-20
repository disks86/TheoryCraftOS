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

/* gdiplus.dll: the software rasteriser and the drawing primitives (fills, strokes, images). Included by gdiplus.c. */


static BOOL gfx_aa(GpGraphics *g) {
  return g->smoothing_mode == SmoothingModeHighQuality || g->smoothing_mode == SmoothingModeAntiAlias || g->smoothing_mode == SmoothingModeAntiAlias8x8;
}
static int gfx_aa_n(GpGraphics *g) { return g->smoothing_mode == SmoothingModeAntiAlias8x8 ? 8 : 4; }

static GpStatus brush_color(GpBrush *brush, ARGB *color) {
  if (!brush) return GP_INVALID_PARAMETER;
  if (brush->type != BrushTypeSolidColor) return GP_NOT_IMPLEMENTED;
  *color = brush->color;
  return GP_OK;
}

/* Transform world-space points into device coordinates for the rasteriser. */
static GpStatus make_device_points(GpGraphics *g, const GpPointF *pts, INT32 count, GpPointF **out) {
  GpPointF *dev = mem_alloc((size_t)(count > 0 ? count : 1) * sizeof(*dev));
  if (!dev) return GP_OUT_OF_MEMORY;
  GpMatrix m;
  graphics_world_to_device(g, &m);
  for (INT32 i = 0; i < count; ++i) mat_apply(&m, pts[i].X, pts[i].Y, &dev[i].X, &dev[i].Y);
  *out = dev;
  return GP_OK;
}
static BOOL gfx_identity_transform(GpGraphics *g) {
  GpMatrix m;
  graphics_world_to_device(g, &m);
  return mat_is_identity(&m);
}

/* Fill one flattened path (already in device coordinates). */
static GpStatus fill_flatpath_device(GpGraphics *g, ARGB color, const FlatPath *fp) {
  GpRectF b;
  flat_bounds(fp, &b);
  if (b.Width <= 0.0f && b.Height <= 0.0f) return GP_OK;
  const float shift = gfx_shift(g);
  INT32 bx0, by0, bx1, by1;
  pixel_bbox_std(b.X + shift, b.Y + shift, b.X + b.Width + shift, b.Y + b.Height + shift, &bx0, &by0, &bx1, &by1);
  Target t;
  GpStatus st = target_begin(&t, g, bx0, by0, bx1, by1);
  if (st != GP_OK) return st;
  if (!t.active) return GP_OK;
  const BOOL aa = gfx_aa(g);
  const int n = aa ? gfx_aa_n(g) : 1;
  for (INT32 py = t.by; py < t.by + t.bh; ++py) {
    for (INT32 px = t.bx; px < t.bx + t.bw; ++px) {
      if (!gfx_pixel_visible(g, px, py)) continue;
      UINT32 cov = 0;
      if (aa) {
        int inside = 0;
        for (int sy = 0; sy < n; ++sy) {
          const float yy = (float)py + (sy + 0.5f) / (float)n - shift;
          for (int sx = 0; sx < n; ++sx) {
            const float xx = (float)px + (sx + 0.5f) / (float)n - shift;
            if (flat_contains(fp, xx, yy)) ++inside;
          }
        }
        const UINT32 total = (UINT32)(n * n);
        cov = ((UINT32)inside * 255u + total / 2u) / total;
      } else {
        const float xx = (float)px + 0.5f - shift, yy = (float)py + 0.5f - shift;
        if (flat_contains(fp, xx, yy)) cov = 255;
      }
      if (cov) target_blend(&t, px, py, color, cov);
    }
  }
  target_finish(&t);
  return GP_OK;
}
static GpStatus fill_path_impl(GpGraphics *g, GpBrush *brush, GpPath *path) {
  if (!g || g->kind != 2 || !brush || !path || path->kind != 3) return GP_INVALID_PARAMETER;
  ARGB color;
  GpStatus st = brush_color(brush, &color);
  if (st != GP_OK) return st;
  FlatPath fp;
  if (!path_flatten(path, &fp)) return GP_OUT_OF_MEMORY;
  GpMatrix wd;
  graphics_world_to_device(g, &wd);
  for (int c = 0; c < fp.n; ++c)
    for (INT32 i = 0; i < fp.v[c].count; ++i) {
      float x, y;
      mat_apply(&wd, fp.v[c].pts[i].X, fp.v[c].pts[i].Y, &x, &y);
      fp.v[c].pts[i].X = x; fp.v[c].pts[i].Y = y;
    }
  st = fill_flatpath_device(g, color, &fp);
  flat_free(&fp);
  return st;
}

/* ---- filled rectangles and ellipses ---- */
static GpStatus fill_rect_impl(GpGraphics *g, GpBrush *brush, REAL x, REAL y, REAL w, REAL h) {
  if (!g || g->kind != 2 || !brush) return GP_INVALID_PARAMETER;
  ARGB color;
  GpStatus st = brush_color(brush, &color);
  if (st != GP_OK) return st;
  if (!(w > 0.0f) || !(h > 0.0f)) return GP_OK;
  const GpPointF pts[4] = { { x, y }, { x + w, y }, { x + w, y + h }, { x, y + h } };
  GpPointF *dev = NULL;
  st = make_device_points(g, pts, 4, &dev);
  if (st != GP_OK) return st;
  GpPath *path = NULL;
  st = GdipCreatePath(FillModeAlternate, &path);
  if (st == GP_OK) {
    path->fill_mode = FillModeAlternate;
    path_push(path, PathPointTypeStart, dev[0].X, dev[0].Y);
    path_push(path, PathPointTypeLine, dev[1].X, dev[1].Y);
    path_push(path, PathPointTypeLine, dev[2].X, dev[2].Y);
    path_push(path, (BYTE)(PathPointTypeLine | PathPointTypeCloseSubpath), dev[3].X, dev[3].Y);
    FlatPath fp;
    if (path_flatten(path, &fp)) { st = fill_flatpath_device(g, color, &fp); flat_free(&fp); }
    else st = GP_OUT_OF_MEMORY;
    path_free(path);
  }
  mem_free(dev);
  return st;
}

static GpStatus fill_ellipse_impl(GpGraphics *g, GpBrush *brush, REAL x, REAL y, REAL w, REAL h) {
  if (!g || g->kind != 2 || !brush) return GP_INVALID_PARAMETER;
  if (!gfx_identity_transform(g)) {
    GpPath *p = NULL;
    GpStatus st = GdipCreatePath(FillModeAlternate, &p);
    if (st != GP_OK) return st;
    st = GdipAddPathEllipse(p, x, y, w, h);
    if (st == GP_OK) st = fill_path_impl(g, brush, p);
    path_free(p);
    return st;
  }
  if (!g || g->kind != 2 || !brush) return GP_INVALID_PARAMETER;
  ARGB color;
  GpStatus st = brush_color(brush, &color);
  if (st != GP_OK) return st;
  if (!(w > 0.0f) || !(h > 0.0f)) return GP_OK;
  const float shift = gfx_shift(g);
  const float x0 = x + shift, y0 = y + shift, x1 = x0 + w, y1 = y0 + h;
  const float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f;
  const float rx = w * 0.5f, ry = h * 0.5f;
  INT32 bx0, by0, bx1, by1;
  pixel_bbox_std(x0, y0, x1, y1, &bx0, &by0, &bx1, &by1);
  Target t;
  st = target_begin(&t, g, bx0, by0, bx1, by1);
  if (st != GP_OK) return st;
  if (!t.active) return GP_OK;
  const BOOL aa = gfx_aa(g);
  const int n = aa ? gfx_aa_n(g) : 1;
  for (INT32 py = t.by; py < t.by + t.bh; ++py) {
    for (INT32 px = t.bx; px < t.bx + t.bw; ++px) {
      if (!gfx_pixel_visible(g, px, py)) continue;
      UINT32 cov = 0;
      if (aa) {
        int inside = 0;
        for (int sy = 0; sy < n; ++sy) {
          const float yy = (float)py + (sy + 0.5f) / (float)n;
          const float dy = (yy - cy) / ry;
          for (int sx = 0; sx < n; ++sx) {
            const float xx = (float)px + (sx + 0.5f) / (float)n;
            const float dx = (xx - cx) / rx;
            if (dx * dx + dy * dy <= 1.0f) ++inside;
          }
        }
        const UINT32 total = (UINT32)(n * n);
        cov = ((UINT32)inside * 255u + total / 2u) / total;
      } else {
        const float dx = ((float)px + 0.5f - cx) / rx;
        const float dy = ((float)py + 0.5f - cy) / ry;
        if (dx * dx + dy * dy <= 1.0f) cov = 255;
      }
      if (cov) target_blend(&t, px, py, color, cov);
    }
  }
  target_finish(&t);
  return GP_OK;
}

/* even-odd / winding point-in-polygon for an array of GpPointF (GDI+ coordinates) */
static BOOL polygon_contains(const GpPointF *pts, int n, float x, float y, BOOL winding) {
  int crossings = 0, wn = 0;
  for (int i = 0; i < n; ++i) {
    const GpPointF *a = &pts[i];
    const GpPointF *b = &pts[(i + 1) % n];
    if (a->Y <= y) {
      if (b->Y > y) {
        const float is_left = (b->X - a->X) * (y - a->Y) - (x - a->X) * (b->Y - a->Y);
        if (is_left > 0.0f) { ++crossings; ++wn; }
      }
    } else {
      if (b->Y <= y) {
        const float is_left = (b->X - a->X) * (y - a->Y) - (x - a->X) * (b->Y - a->Y);
        if (is_left < 0.0f) { ++crossings; --wn; }
      }
    }
  }
  return winding ? wn != 0 : (crossings & 1) != 0;
}

static GpStatus fill_polygon_impl(GpGraphics *g, GpBrush *brush, const GpPointF *pts, INT32 count, GpFillMode mode) {
  if (!g || g->kind != 2 || !brush || !pts || count <= 0) return GP_INVALID_PARAMETER;
  if ((INT32)mode != FillModeAlternate && (INT32)mode != FillModeWinding) return GP_INVALID_PARAMETER;
  ARGB color;
  GpStatus st = brush_color(brush, &color);
  if (st != GP_OK) return st;
  if (count < 3) return GP_OK;
  GpPointF *dev = NULL;
  st = make_device_points(g, pts, count, &dev);
  if (st != GP_OK) return st;
  const float shift = gfx_shift(g);
  float xmin = dev[0].X, ymin = dev[0].Y, xmax = dev[0].X, ymax = dev[0].Y;
  for (INT32 i = 1; i < count; ++i) {
    if (dev[i].X < xmin) xmin = dev[i].X;
    if (dev[i].Y < ymin) ymin = dev[i].Y;
    if (dev[i].X > xmax) xmax = dev[i].X;
    if (dev[i].Y > ymax) ymax = dev[i].Y;
  }
  INT32 bx0, by0, bx1, by1;
  pixel_bbox_std(xmin + shift, ymin + shift, xmax + shift, ymax + shift, &bx0, &by0, &bx1, &by1);
  Target t;
  st = target_begin(&t, g, bx0, by0, bx1, by1);
  if (st == GP_OK && t.active) {
    const BOOL aa = gfx_aa(g);
    const int n = aa ? gfx_aa_n(g) : 1;
    const BOOL winding = (INT32)mode == FillModeWinding;
    for (INT32 py = t.by; py < t.by + t.bh; ++py) {
      for (INT32 px = t.bx; px < t.bx + t.bw; ++px) {
        if (!gfx_pixel_visible(g, px, py)) continue;
        UINT32 cov = 0;
        if (aa) {
          int inside = 0;
          for (int sy = 0; sy < n; ++sy) {
            const float yy = (float)py + (sy + 0.5f) / (float)n - shift;
            for (int sx = 0; sx < n; ++sx) {
              const float xx = (float)px + (sx + 0.5f) / (float)n - shift;
              if (polygon_contains(dev, count, xx, yy, winding)) ++inside;
            }
          }
          const UINT32 total = (UINT32)(n * n);
          cov = ((UINT32)inside * 255u + total / 2u) / total;
        } else {
          const float xx = (float)px + 0.5f - shift, yy = (float)py + 0.5f - shift;
          if (polygon_contains(dev, count, xx, yy, winding)) cov = 255;
        }
        if (cov) target_blend(&t, px, py, color, cov);
      }
    }
    target_finish(&t);
  } else if (st == GP_OK && t.active) {
    target_finish(&t);
  }
  mem_free(dev);
  return st;
}

/* ---- strokes: lines, polylines, rectangles, ellipses, polygon outlines ---- */
typedef struct StrokeSeg {
  float x0, y0, x1, y1, ux, uy, len;
  int cs, ce;                 /* cap types: 0 flat, 1 square, 2 round, 3 triangle */
} StrokeSeg;
typedef struct StrokeJoin {
  int kind;                   /* 0: round disk, 1: polygon */
  float cx, cy, h;
  float px[4], py[4];
  int n;
} StrokeJoin;
typedef struct SegVec { StrokeSeg *v; int n, cap; } SegVec;
typedef struct JoinVec { StrokeJoin *v; int n, cap; } JoinVec;

static BOOL segvec_push(SegVec *v, const StrokeSeg *s) {
  if (v->n >= v->cap) {
    const int nc = v->cap ? v->cap * 2 : 16;
    StrokeSeg *nv = mem_grow(v->v, (size_t)nc * sizeof(*nv));
    if (!nv) return FALSE;
    v->v = nv; v->cap = nc;
  }
  v->v[v->n++] = *s;
  return TRUE;
}
static BOOL joinvec_push(JoinVec *v, const StrokeJoin *j) {
  if (v->n >= v->cap) {
    const int nc = v->cap ? v->cap * 2 : 16;
    StrokeJoin *nv = mem_grow(v->v, (size_t)nc * sizeof(*nv));
    if (!nv) return FALSE;
    v->v = nv; v->cap = nc;
  }
  v->v[v->n++] = *j;
  return TRUE;
}
static BOOL add_join(JoinVec *jv, float vx, float vy, float ax, float ay, float bx, float by, GpPen *pen, float h) {
  /* directions ax,ay (incoming unit) and bx,by (outgoing unit) */
  const float cross = ax * by - ay * bx;
  const float dot = ax * bx + ay * by;
  StrokeJoin j;
  memset(&j, 0, sizeof(j));
  if (gp_fabsf(cross) < 1.0e-6f) {
    if (dot > 0.0f) return TRUE;        /* straight on: the two segment strips already meet */
    j.kind = 0; j.cx = vx; j.cy = vy; j.h = h;
    return joinvec_push(jv, &j);
  }
  if (pen->line_join == LineJoinRound) {
    j.kind = 0; j.cx = vx; j.cy = vy; j.h = h;
    return joinvec_push(jv, &j);
  }
  float nax, nay, nbx, nby;
  if (cross > 0.0f) { nax = ay; nay = -ax; nbx = by; nby = -bx; }
  else { nax = -ay; nay = ax; nbx = -by; nby = bx; }
  const float p1x = vx + nax * h, p1y = vy + nay * h;
  const float p2x = vx + nbx * h, p2y = vy + nby * h;
  /* miter point: intersection of (p1 + ax*t) and (p2 + bx*u) */
  const float dx = p2x - p1x, dy = p2y - p1y;
  const float t = (dx * by - dy * bx) / cross;
  const float mx = p1x + ax * t, my = p1y + ay * t;
  const float mlen2 = (mx - vx) * (mx - vx) + (my - vy) * (my - vy);
  const float limit = (pen->miter_limit > 1.0f ? pen->miter_limit : 1.0f) * h;
  j.kind = 1;
  if (mlen2 <= limit * limit && t > 0.0f) {
    j.px[0] = vx; j.py[0] = vy;
    j.px[1] = p1x; j.py[1] = p1y;
    j.px[2] = mx; j.py[2] = my;
    j.px[3] = p2x; j.py[3] = p2y;
    j.n = 4;
  } else {
    j.px[0] = vx; j.py[0] = vy;
    j.px[1] = p1x; j.py[1] = p1y;
    j.px[2] = p2x; j.py[2] = p2y;
    j.n = 3;
  }
  return joinvec_push(jv, &j);
}

static BOOL poly_hit(const float *px, const float *py, int n, float x, float y) {
  int crossings = 0;
  for (int i = 0; i < n; ++i) {
    const int k = (i + 1) % n;
    const float ay = py[i], by = py[k];
    if (ay <= y) {
      if (by > y) {
        if ((px[k] - px[i]) * (y - ay) - (x - px[i]) * (by - ay) > 0.0f) ++crossings;
      }
    } else {
      if (by <= y) {
        if ((px[k] - px[i]) * (y - ay) - (x - px[i]) * (by - ay) < 0.0f) ++crossings;
      }
    }
  }
  return (crossings & 1) != 0;
}

static BOOL seg_contains(const StrokeSeg *s, float px, float py, float h) {
  const float dx = px - s->x0, dy = py - s->y0;
  const float t = dx * s->ux + dy * s->uy;
  const float perp2 = dx * dx + dy * dy - t * t;
  if (perp2 > h * h) return FALSE;
  const float perp = gp_sqrtf(perp2 > 0.0f ? perp2 : 0.0f);
  if (t >= 0.0f && t <= s->len) return TRUE;
  if (t < 0.0f) {
    const float e = -t;
    switch (s->cs) {
      case 1: return e <= h;                                     /* square */
      case 2: return dx * dx + dy * dy <= h * h;                 /* round */
      case 3: return e <= h && perp <= h - e;                    /* triangle */
      default: return FALSE;
    }
  } else {
    const float e = t - s->len;
    switch (s->ce) {
      case 1: return e <= h;
      case 2: {
        const float ex = px - s->x1, ey = py - s->y1;
        return ex * ex + ey * ey <= h * h;
      }
      case 3: return e <= h && perp <= h - e;
      default: return FALSE;
    }
  }
}

static BOOL stroke_contains(const SegVec *sv, const JoinVec *jv, float px, float py, float h) {
  for (int i = 0; i < sv->n; ++i) if (seg_contains(&sv->v[i], px, py, h)) return TRUE;
  for (int i = 0; i < jv->n; ++i) {
    const StrokeJoin *j = &jv->v[i];
    if (j->kind == 0) {
      const float dx = px - j->cx, dy = py - j->cy;
      if (dx * dx + dy * dy <= j->h * j->h) return TRUE;
    } else {
      if (poly_hit(j->px, j->py, j->n, px, py)) return TRUE;
    }
  }
  return FALSE;
}

static float pen_width_pixels(GpGraphics *g, GpPen *pen) {
  float w = pen->width;
  if ((INT32)pen->unit == UnitPixel) return w;
  if ((INT32)pen->unit == UnitWorld) {
    GpMatrix wd;
    graphics_world_to_device(g, &wd);
    const float det = gp_fabsf(wd.m[0] * wd.m[3] - wd.m[1] * wd.m[2]);
    return w * gp_sqrtf(det);
  }
  switch (pen->unit) {
    case UnitPoint: w *= g->dpi_x / 72.0f; break;
    case UnitInch: w *= g->dpi_x; break;
    case UnitDocument: w *= g->dpi_x / 300.0f; break;
    case UnitMillimeter: w *= g->dpi_x / 25.4f; break;
    default: break;
  }
  if ((INT32)pen->unit == UnitDisplay) w *= g->page_scale;
  else w *= g->page_scale;
  return w;
}

static void add_seg(SegVec *sv, float x0, float y0, float x1, float y1, int cs, int ce) {
  const float dx = x1 - x0, dy = y1 - y0;
  const float len2 = dx * dx + dy * dy;
  if (len2 < 1.0e-12f) return;
  const float len = gp_sqrtf(len2);
  StrokeSeg s;
  s.x0 = x0; s.y0 = y0; s.x1 = x1; s.y1 = y1;
  s.ux = dx / len; s.uy = dy / len; s.len = len;
  s.cs = cs; s.ce = ce;
  segvec_push(sv, &s);
}

static GpStatus stroke_draw(GpGraphics *g, GpPen *pen, const GpPointF *pts_in, INT32 count, BOOL closed) {
  if (count < 2) return GP_OK;
  const float w = pen_width_pixels(g, pen);
  if (!(w > 0.0f)) return GP_OK;
  const float h = w * 0.5f;
  const float shift = gfx_shift(g);
  float *px = mem_alloc((size_t)count * sizeof(float));
  float *py = mem_alloc((size_t)count * sizeof(float));
  if (!px || !py) { if (px) mem_free(px); if (py) mem_free(py); return GP_OUT_OF_MEMORY; }
  GpMatrix wd;
  graphics_world_to_device(g, &wd);
  for (INT32 i = 0; i < count; ++i) {
    float dx, dy;
    mat_apply(&wd, pts_in[i].X, pts_in[i].Y, &dx, &dy);
    px[i] = dx + shift; py[i] = dy + shift;
  }

  SegVec sv; memset(&sv, 0, sizeof(sv));
  JoinVec jv; memset(&jv, 0, sizeof(jv));

  /* dash pattern in pixels (GDI+ dash lengths are multiples of the pen width) */
  int dash_n = 0;
  float dash_static[6];
  float *dash_pattern = NULL;
  const BOOL solid = pen->dash_style == DashStyleSolid || (pen->dash_style == DashStyleCustom && pen->dash_count <= 0);
  if (!solid) {
    const float *src = NULL;
    switch (pen->dash_style) {
      case DashStyleDash: { static const float p[] = { 3, 1 }; src = p; dash_n = 2; break; }
      case DashStyleDot: { static const float p[] = { 1, 1 }; src = p; dash_n = 2; break; }
      case DashStyleDashDot: { static const float p[] = { 3, 1, 1, 1 }; src = p; dash_n = 4; break; }
      case DashStyleDashDotDot: { static const float p[] = { 3, 1, 1, 1, 1, 1 }; src = p; dash_n = 6; break; }
      case DashStyleCustom: src = pen->dash_array; dash_n = pen->dash_count; break;
      default: break;
    }
    if (dash_n > 0 && src) {
      if (dash_n <= 6) dash_pattern = dash_static; else dash_pattern = mem_alloc((size_t)dash_n * sizeof(float));
      if (!dash_pattern) { mem_free(px); mem_free(py); return GP_OUT_OF_MEMORY; }
      for (int i = 0; i < dash_n; ++i) dash_pattern[i] = src[i] * w;
    }
  }
  BOOL ok = TRUE;
  if (solid || dash_n <= 0) {
    const int edges = closed ? count : count - 1;
    int prev_vertex = -1;
    int first_vertex = -1;
    for (int i = 0; i < edges && ok; ++i) {
      const int a = i, b = (i + 1) % count;
      const float dx = px[b] - px[a], dy = py[b] - py[a];
      if (dx * dx + dy * dy < 1.0e-12f) continue;
      if (prev_vertex >= 0) {
        const StrokeSeg *prev = &sv.v[sv.n - 1];
        const float len = gp_sqrtf(dx * dx + dy * dy);
        ok = add_join(&jv, px[a], py[a], prev->ux, prev->uy, dx / len, dy / len, pen, h);
        if (!ok) break;
      } else {
        first_vertex = a;
      }
      add_seg(&sv, px[a], py[a], px[b], py[b], 0, 0);
      prev_vertex = b;
    }
    if (ok && closed && sv.n > 0 && first_vertex >= 0) {
      const StrokeSeg *prev = &sv.v[sv.n - 1];
      const StrokeSeg *first = &sv.v[0];
      ok = add_join(&jv, px[0], py[0], prev->ux, prev->uy, first->ux, first->uy, pen, h);
    }
    if (ok && !closed && sv.n > 0) {
      sv.v[0].cs = (int)pen->start_cap;
      sv.v[sv.n - 1].ce = (int)pen->end_cap;
    }
  } else {
    float total = 0.0f;
    for (int i = 0; i < dash_n; ++i) total += dash_pattern[i];
    if (total > 0.0f) {
      int di = 0;
      float rem = dash_pattern[0];
      BOOL on = TRUE;
      float off = pen->dash_offset * w;
      if (off >= total || off < 0.0f) {
        /* normalize without fmod: subtract whole periods */
        const int periods = (int)(off / total);
        off -= (float)periods * total;
        while (off < 0.0f) off += total;
        while (off >= total) off -= total;
      }
      while (off > 0.0f) {
        if (off >= rem) { off -= rem; di = (di + 1) % dash_n; rem = dash_pattern[di]; on = !on; }
        else { rem -= off; off = 0.0f; }
      }
      const int dcap = (int)pen->dash_cap;
      const int edges = closed ? count : count - 1;
      for (int i = 0; i < edges && ok; ++i) {
        const int a = i, b = (i + 1) % count;
        const float dx = px[b] - px[a], dy = py[b] - py[a];
        const float len2 = dx * dx + dy * dy;
        if (len2 < 1.0e-12f) continue;
        const float len = gp_sqrtf(len2);
        const float ux = dx / len, uy = dy / len;
        float t = 0.0f;
        while (t < len - 1.0e-6f) {
          float piece = rem;
          if (piece > len - t) piece = len - t;
          if (on && piece > 1.0e-6f) {
            add_seg(&sv, px[a] + ux * t, py[a] + uy * t, px[a] + ux * (t + piece), py[a] + uy * (t + piece), dcap, dcap);
          }
          t += piece;
          rem -= piece;
          if (rem <= 1.0e-6f) {
            di = (di + 1) % dash_n;
            rem = dash_pattern[di];
            on = !on;
          }
        }
      }
    }
  }
  if (dash_pattern && dash_pattern != dash_static) mem_free(dash_pattern);

  if (!ok) { if (sv.v) mem_free(sv.v); if (jv.v) mem_free(jv.v); mem_free(px); mem_free(py); return GP_OUT_OF_MEMORY; }
  if (sv.n == 0) { if (sv.v) mem_free(sv.v); if (jv.v) mem_free(jv.v); mem_free(px); mem_free(py); return GP_OK; }

  /* bounding box of the stroke, expanded generously for caps and miter joins */
  float xmin = 1.0e30f, ymin = 1.0e30f, xmax = -1.0e30f, ymax = -1.0e30f;
  for (int i = 0; i < sv.n; ++i) {
    const StrokeSeg *s = &sv.v[i];
    if (s->x0 < xmin) xmin = s->x0; if (s->x0 > xmax) xmax = s->x0;
    if (s->y0 < ymin) ymin = s->y0; if (s->y0 > ymax) ymax = s->y0;
    if (s->x1 < xmin) xmin = s->x1; if (s->x1 > xmax) xmax = s->x1;
    if (s->y1 < ymin) ymin = s->y1; if (s->y1 > ymax) ymax = s->y1;
  }
  float expand = h + h;      /* square/triangle caps at most h beyond the end */
  if (jv.n > 0 && pen->line_join != LineJoinRound) {
    const float ml = pen->miter_limit > 1.0f ? pen->miter_limit : 1.0f;
    if (h * ml > expand) expand = h * ml;
  }
  expand += 1.0f;
  INT32 bx0, by0, bx1, by1;
  pixel_bbox_std(xmin - expand, ymin - expand, xmax + expand, ymax + expand, &bx0, &by0, &bx1, &by1);
  Target t;
  GpStatus st = target_begin(&t, g, bx0, by0, bx1, by1);
  if (st != GP_OK) { if (sv.v) mem_free(sv.v); if (jv.v) mem_free(jv.v); mem_free(px); mem_free(py); return st; }
  if (t.active) {
    const ARGB color = pen->brush->color;
    const BOOL aa = gfx_aa(g);
    const int n = aa ? gfx_aa_n(g) : 1;
    for (INT32 y = t.by; y < t.by + t.bh; ++y) {
      for (INT32 x = t.bx; x < t.bx + t.bw; ++x) {
        if (!gfx_pixel_visible(g, x, y)) continue;
        UINT32 cov = 0;
        if (aa) {
          int inside = 0;
          for (int sy = 0; sy < n; ++sy) {
            const float yy = (float)y + (sy + 0.5f) / (float)n;
            for (int sx = 0; sx < n; ++sx) {
              const float xx = (float)x + (sx + 0.5f) / (float)n;
              if (stroke_contains(&sv, &jv, xx, yy, h)) ++inside;
            }
          }
          const UINT32 total = (UINT32)(n * n);
          cov = ((UINT32)inside * 255u + total / 2u) / total;
        } else {
          if (stroke_contains(&sv, &jv, (float)x + 0.5f, (float)y + 0.5f, h)) cov = 255;
        }
        if (cov) target_blend(&t, x, y, color, cov);
      }
    }
    target_finish(&t);
  }
  if (sv.v) mem_free(sv.v);
  if (jv.v) mem_free(jv.v);
  mem_free(px); mem_free(py);
  return GP_OK;
}

/* ---- image drawing ---- */
static float unit_to_pixels_factor(GpUnit unit, float dpi, BOOL is_graphics) {
  (void)is_graphics;
  switch (unit) {
    case UnitPoint: return dpi / 72.0f;
    case UnitInch: return dpi;
    case UnitDocument: return dpi / 300.0f;
    case UnitMillimeter: return dpi / 25.4f;
    case UnitDisplay: case UnitPixel: case UnitWorld: default: return 1.0f;
  }
}

typedef struct RGBAf { float a, r, g, b; } RGBAf;
static RGBAf premul_of(ARGB c) {
  RGBAf v;
  v.a = (float)((c >> 24) & 255); v.r = (float)((c >> 16) & 255); v.g = (float)((c >> 8) & 255); v.b = (float)(c & 255);
  v.r *= v.a / 255.0f; v.g *= v.a / 255.0f; v.b *= v.a / 255.0f;
  return v;
}
static ARGB straight_of(RGBAf v) {
  float a = v.a; if (a <= 0.0f) return 0;
  float r = v.r * 255.0f / a, g = v.g * 255.0f / a, b = v.b * 255.0f / a;
  if (a > 255.0f) a = 255.0f;
  if (r > 255.0f) r = 255.0f; if (g > 255.0f) g = 255.0f; if (b > 255.0f) b = 255.0f;
  UINT32 ia = (UINT32)(a + 0.5f), ir = (UINT32)(r + 0.5f), ig = (UINT32)(g + 0.5f), ib = (UINT32)(b + 0.5f);
  return (ia << 24) | (ir << 16) | (ig << 8) | ib;
}

static GpStatus image_draw_rect(GpGraphics *g, GpBitmap *img, float dx, float dy, float dw, float dh,
                                float sx, float sy, float sw, float sh) {
  if (!(dw > 0.0f) || !(dh > 0.0f) || !(sw > 0.0f) || !(sh > 0.0f)) return GP_OK;
  const INT32 bx0 = (INT32)gp_floorf(dx), by0 = (INT32)gp_floorf(dy);
  const INT32 bx1 = (INT32)gp_ceilf(dx + dw), by1 = (INT32)gp_ceilf(dy + dh);
  Target t;
  GpStatus st = target_begin(&t, g, bx0, by0, bx1, by1);
  if (st != GP_OK) return st;
  if (!t.active) return GP_OK;
  const BOOL nearest = g->interpolation_mode == InterpolationModeNearestNeighbor;
  const int sx_min = (INT32)gp_floorf(sx), sx_max = (INT32)gp_ceilf(sx + sw) - 1;
  const int sy_min = (INT32)gp_floorf(sy), sy_max = (INT32)gp_ceilf(sy + sh) - 1;
  for (INT32 y = t.by; y < t.by + t.bh; ++y) {
    const float cy = (float)y + 0.5f;
    if (cy < dy || cy >= dy + dh) continue;
    const float ty = (cy - dy) / dh;
    const float srcy = sy + ty * sh;
    for (INT32 x = t.bx; x < t.bx + t.bw; ++x) {
      if (!gfx_pixel_visible(g, x, y)) continue;
      const float cx = (float)x + 0.5f;
      if (cx < dx || cx >= dx + dw) continue;
      const float tx = (cx - dx) / dw;
      const float srcx = sx + tx * sw;
      ARGB c;
      if (nearest) {
        int ix = (INT32)gp_floorf(srcx), iy = (INT32)gp_floorf(srcy);
        if (ix < sx_min) ix = sx_min; if (ix > sx_max) ix = sx_max;
        if (iy < sy_min) iy = sy_min; if (iy > sy_max) iy = sy_max;
        if (ix < 0) ix = 0; if ((UINT32)ix >= img->width) ix = (INT32)img->width - 1;
        if (iy < 0) iy = 0; if ((UINT32)iy >= img->height) iy = (INT32)img->height - 1;
        c = bitmap_get_argb(img, (UINT32)ix, (UINT32)iy);
      } else {
        const float fx = srcx - 0.5f, fy = srcy - 0.5f;
        int ix0 = (INT32)gp_floorf(fx), iy0 = (INT32)gp_floorf(fy);
        const float fracx = fx - (float)ix0, fracy = fy - (float)iy0;
        int ix1 = ix0 + 1, iy1 = iy0 + 1;
        if (ix0 < sx_min) ix0 = sx_min; if (ix0 > sx_max) ix0 = sx_max;
        if (ix1 < sx_min) ix1 = sx_min; if (ix1 > sx_max) ix1 = sx_max;
        if (iy0 < sy_min) iy0 = sy_min; if (iy0 > sy_max) iy0 = sy_max;
        if (iy1 < sy_min) iy1 = sy_min; if (iy1 > sy_max) iy1 = sy_max;
        if (ix0 < 0) ix0 = 0; if ((UINT32)ix0 >= img->width) ix0 = (INT32)img->width - 1;
        if (ix1 < 0) ix1 = 0; if ((UINT32)ix1 >= img->width) ix1 = (INT32)img->width - 1;
        if (iy0 < 0) iy0 = 0; if ((UINT32)iy0 >= img->height) iy0 = (INT32)img->height - 1;
        if (iy1 < 0) iy1 = 0; if ((UINT32)iy1 >= img->height) iy1 = (INT32)img->height - 1;
        const RGBAf c00 = premul_of(bitmap_get_argb(img, (UINT32)ix0, (UINT32)iy0));
        const RGBAf c10 = premul_of(bitmap_get_argb(img, (UINT32)ix1, (UINT32)iy0));
        const RGBAf c01 = premul_of(bitmap_get_argb(img, (UINT32)ix0, (UINT32)iy1));
        const RGBAf c11 = premul_of(bitmap_get_argb(img, (UINT32)ix1, (UINT32)iy1));
        const float w00 = (1.0f - fracx) * (1.0f - fracy), w10 = fracx * (1.0f - fracy);
        const float w01 = (1.0f - fracx) * fracy, w11 = fracx * fracy;
        RGBAf v;
        v.a = c00.a * w00 + c10.a * w10 + c01.a * w01 + c11.a * w11;
        v.r = c00.r * w00 + c10.r * w10 + c01.r * w01 + c11.r * w11;
        v.g = c00.g * w00 + c10.g * w10 + c01.g * w01 + c11.g * w11;
        v.b = c00.b * w00 + c10.b * w10 + c01.b * w01 + c11.b * w11;
        c = straight_of(v);
      }
      if (c == 0 && t.g->compositing_mode == CompositingModeSourceOver) continue;
      target_blend(&t, x, y, c, 255);
    }
  }
  target_finish(&t);
  return GP_OK;
}

static GpStatus draw_image_rect_rect(GpGraphics *g, GpBitmap *img, REAL dx, REAL dy, REAL dw, REAL dh,
                                     REAL sx, REAL sy, REAL sw, REAL sh, GpUnit unit,
                                     const void *attrs, void *abort, void *cbdata) {
  (void)cbdata;
  if (!g || g->kind != 2 || !img || img->kind != 1) return GP_INVALID_PARAMETER;
  if (attrs || abort) return GP_NOT_IMPLEMENTED;
  if ((INT32)unit < UnitWorld || (INT32)unit > UnitMillimeter) return GP_INVALID_PARAMETER;
  const float fx = unit_to_pixels_factor(unit, img->res_x, FALSE);
  const float fy = unit_to_pixels_factor(unit, img->res_y, FALSE);
  return image_draw_rect(g, img, dx, dy, dw, dh, sx * fx, sy * fy, sw * fx, sh * fy);
}

static GpStatus draw_image_full(GpGraphics *g, GpBitmap *img, REAL x, REAL y) {
  if (!g || g->kind != 2 || !img || img->kind != 1) return GP_INVALID_PARAMETER;
  const float dw = (float)img->width * g->dpi_x / img->res_x;
  const float dh = (float)img->height * g->dpi_y / img->res_y;
  return image_draw_rect(g, img, x, y, dw, dh, 0.0f, 0.0f, (float)img->width, (float)img->height);
}

/* ---- exported fill primitives ---- */
EXPORT GpStatus WINAPI GdipFillRectangle(GpGraphics *graphics, GpBrush *brush, REAL x, REAL y, REAL width, REAL height) {
  return fill_rect_impl(graphics, brush, x, y, width, height);
}
EXPORT GpStatus WINAPI GdipFillRectangleI(GpGraphics *graphics, GpBrush *brush, INT32 x, INT32 y, INT32 width, INT32 height) {
  return fill_rect_impl(graphics, brush, (REAL)x, (REAL)y, (REAL)width, (REAL)height);
}
EXPORT GpStatus WINAPI GdipFillRectangles(GpGraphics *graphics, GpBrush *brush, const GpRectF *rects, INT32 count) {
  if (!graphics || graphics->kind != 2 || !brush || !rects || count <= 0) return GP_INVALID_PARAMETER;
  for (INT32 i = 0; i < count; ++i) {
    GpStatus st = fill_rect_impl(graphics, brush, rects[i].X, rects[i].Y, rects[i].Width, rects[i].Height);
    if (st != GP_OK) return st;
  }
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipFillRectanglesI(GpGraphics *graphics, GpBrush *brush, const GpRect *rects, INT32 count) {
  if (!graphics || graphics->kind != 2 || !brush || !rects || count <= 0) return GP_INVALID_PARAMETER;
  for (INT32 i = 0; i < count; ++i) {
    GpStatus st = fill_rect_impl(graphics, brush, (REAL)rects[i].X, (REAL)rects[i].Y, (REAL)rects[i].Width, (REAL)rects[i].Height);
    if (st != GP_OK) return st;
  }
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipFillEllipse(GpGraphics *graphics, GpBrush *brush, REAL x, REAL y, REAL width, REAL height) {
  return fill_ellipse_impl(graphics, brush, x, y, width, height);
}
EXPORT GpStatus WINAPI GdipFillEllipseI(GpGraphics *graphics, GpBrush *brush, INT32 x, INT32 y, INT32 width, INT32 height) {
  return fill_ellipse_impl(graphics, brush, (REAL)x, (REAL)y, (REAL)width, (REAL)height);
}
EXPORT GpStatus WINAPI GdipFillPolygon(GpGraphics *graphics, GpBrush *brush, const GpPointF *points, INT32 count, GpFillMode mode) {
  return fill_polygon_impl(graphics, brush, points, count, mode);
}
EXPORT GpStatus WINAPI GdipFillPolygonI(GpGraphics *graphics, GpBrush *brush, const GpPoint *points, INT32 count, GpFillMode mode) {
  if (!points || count <= 0) return GP_INVALID_PARAMETER;
  GpPointF *pf = mem_alloc((size_t)count * sizeof(*pf));
  if (!pf) return GP_OUT_OF_MEMORY;
  for (INT32 i = 0; i < count; ++i) { pf[i].X = (REAL)points[i].X; pf[i].Y = (REAL)points[i].Y; }
  GpStatus st = fill_polygon_impl(graphics, brush, pf, count, mode);
  mem_free(pf);
  return st;
}
EXPORT GpStatus WINAPI GdipFillPolygon2(GpGraphics *graphics, GpBrush *brush, const GpPointF *points, INT32 count) {
  return fill_polygon_impl(graphics, brush, points, count, FillModeAlternate);
}
EXPORT GpStatus WINAPI GdipFillPolygon2I(GpGraphics *graphics, GpBrush *brush, const GpPoint *points, INT32 count) {
  return GdipFillPolygonI(graphics, brush, points, count, FillModeAlternate);
}

static GpStatus fill_region_impl(GpGraphics *g, GpBrush *brush, GpRegion *region) {
  if (!g || g->kind != 2 || !brush || !region) return GP_INVALID_PARAMETER;
  ARGB color;
  GpStatus st = brush_color(brush, &color);
  if (st != GP_OK) return st;
  GpRegion *r = reg_clone(region);
  if (!r) return GP_OUT_OF_MEMORY;
  GpMatrix wd;
  graphics_world_to_device(g, &wd);
  reg_transform_tree(r, &wd);
  const RegBounds b = reg_bounds(r);
  GpRectF rb;
  if (b.empty) { reg_clear(r); mem_free(r); return GP_OK; }
  if (b.infinite) rb = g->bounds;
  else rb = b.r;
  const float shift = gfx_shift(g);
  INT32 bx0, by0, bx1, by1;
  pixel_bbox_std(rb.X + shift, rb.Y + shift, rb.X + rb.Width + shift, rb.Y + rb.Height + shift, &bx0, &by0, &bx1, &by1);
  Target t;
  st = target_begin(&t, g, bx0, by0, bx1, by1);
  if (st == GP_OK && t.active) {
    const BOOL aa = gfx_aa(g);
    const int n = aa ? gfx_aa_n(g) : 1;
    for (INT32 py = t.by; py < t.by + t.bh; ++py) {
      for (INT32 px = t.bx; px < t.bx + t.bw; ++px) {
        if (!gfx_pixel_visible(g, px, py)) continue;
        UINT32 cov = 0;
        if (aa) {
          int inside = 0;
          for (int sy = 0; sy < n; ++sy) {
            const float yy = (float)py + (sy + 0.5f) / (float)n - shift;
            for (int sx = 0; sx < n; ++sx) {
              const float xx = (float)px + (sx + 0.5f) / (float)n - shift;
              if (reg_contains(r, xx, yy)) ++inside;
            }
          }
          const UINT32 total = (UINT32)(n * n);
          cov = ((UINT32)inside * 255u + total / 2u) / total;
        } else {
          const float xx = (float)px + 0.5f - shift, yy = (float)py + 0.5f - shift;
          if (reg_contains(r, xx, yy)) cov = 255;
        }
        if (cov) target_blend(&t, px, py, color, cov);
      }
    }
    target_finish(&t);
  }
  reg_clear(r); mem_free(r);
  return st;
}
EXPORT GpStatus WINAPI GdipFillPath(GpGraphics *graphics, GpBrush *brush, GpPath *path) {
  return fill_path_impl(graphics, brush, path);
}
EXPORT GpStatus WINAPI GdipFillRegion(GpGraphics *graphics, GpBrush *brush, GpRegion *region) {
  return fill_region_impl(graphics, brush, region);
}

/* ---- exported stroke primitives ---- */
static GpStatus check_pen_and_graphics(GpGraphics *g, GpPen *pen) {
  if (!g || g->kind != 2 || !pen) return GP_INVALID_PARAMETER;
  if (!pen->brush) return GP_INVALID_PARAMETER;
  if (pen->brush->type != BrushTypeSolidColor) return GP_NOT_IMPLEMENTED;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipDrawLine(GpGraphics *graphics, GpPen *pen, REAL x1, REAL y1, REAL x2, REAL y2) {
  GpStatus st = check_pen_and_graphics(graphics, pen);
  if (st != GP_OK) return st;
  GpPointF pts[2] = { { x1, y1 }, { x2, y2 } };
  return stroke_draw(graphics, pen, pts, 2, FALSE);
}
EXPORT GpStatus WINAPI GdipDrawLineI(GpGraphics *graphics, GpPen *pen, INT32 x1, INT32 y1, INT32 x2, INT32 y2) {
  return GdipDrawLine(graphics, pen, (REAL)x1, (REAL)y1, (REAL)x2, (REAL)y2);
}
EXPORT GpStatus WINAPI GdipDrawLines(GpGraphics *graphics, GpPen *pen, const GpPointF *points, INT32 count) {
  GpStatus st = check_pen_and_graphics(graphics, pen);
  if (st != GP_OK) return st;
  if (!points || count < 2) return GP_INVALID_PARAMETER;
  return stroke_draw(graphics, pen, points, count, FALSE);
}
EXPORT GpStatus WINAPI GdipDrawLinesI(GpGraphics *graphics, GpPen *pen, const GpPoint *points, INT32 count) {
  if (!points || count < 2) return GP_INVALID_PARAMETER;
  GpPointF *pf = mem_alloc((size_t)count * sizeof(*pf));
  if (!pf) return GP_OUT_OF_MEMORY;
  for (INT32 i = 0; i < count; ++i) { pf[i].X = (REAL)points[i].X; pf[i].Y = (REAL)points[i].Y; }
  GpStatus st = GdipDrawLines(graphics, pen, pf, count);
  mem_free(pf);
  return st;
}
static GpStatus draw_rect_impl(GpGraphics *g, GpPen *pen, REAL x, REAL y, REAL w, REAL h) {
  GpStatus st = check_pen_and_graphics(g, pen);
  if (st != GP_OK) return st;
  if (!(w > 0.0f) || !(h > 0.0f)) return GP_OK;
  GpPointF pts[4] = { { x, y }, { x + w, y }, { x + w, y + h }, { x, y + h } };
  return stroke_draw(g, pen, pts, 4, TRUE);
}
EXPORT GpStatus WINAPI GdipDrawRectangle(GpGraphics *graphics, GpPen *pen, REAL x, REAL y, REAL width, REAL height) {
  return draw_rect_impl(graphics, pen, x, y, width, height);
}
EXPORT GpStatus WINAPI GdipDrawRectangleI(GpGraphics *graphics, GpPen *pen, INT32 x, INT32 y, INT32 width, INT32 height) {
  return draw_rect_impl(graphics, pen, (REAL)x, (REAL)y, (REAL)width, (REAL)height);
}
EXPORT GpStatus WINAPI GdipDrawRectangles(GpGraphics *graphics, GpPen *pen, const GpRectF *rects, INT32 count) {
  if (!graphics || graphics->kind != 2 || !pen || !rects || count <= 0) return GP_INVALID_PARAMETER;
  for (INT32 i = 0; i < count; ++i) {
    GpStatus st = draw_rect_impl(graphics, pen, rects[i].X, rects[i].Y, rects[i].Width, rects[i].Height);
    if (st != GP_OK) return st;
  }
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipDrawRectanglesI(GpGraphics *graphics, GpPen *pen, const GpRect *rects, INT32 count) {
  if (!graphics || graphics->kind != 2 || !pen || !rects || count <= 0) return GP_INVALID_PARAMETER;
  for (INT32 i = 0; i < count; ++i) {
    GpStatus st = draw_rect_impl(graphics, pen, (REAL)rects[i].X, (REAL)rects[i].Y, (REAL)rects[i].Width, (REAL)rects[i].Height);
    if (st != GP_OK) return st;
  }
  return GP_OK;
}
static GpStatus draw_ellipse_impl(GpGraphics *g, GpPen *pen, REAL x, REAL y, REAL w, REAL h) {
  GpStatus st = check_pen_and_graphics(g, pen);
  if (st != GP_OK) return st;
  if (!(w > 0.0f) || !(h > 0.0f)) return GP_OK;
  const float cx = x + w * 0.5f, cy = y + h * 0.5f, rx = w * 0.5f, ry = h * 0.5f;
  int n = 32 + (int)(rx > ry ? rx : ry);
  if (n > 256) n = 256;
  if (n < 16) n = 16;
  GpPointF *pts = mem_alloc((size_t)n * sizeof(*pts));
  if (!pts) return GP_OUT_OF_MEMORY;
  /* a small fixed table of sine/cosine via a rotating recurrence keeps this free of libm */
  const float step = 6.28318530717958647692f / (float)n;
  float c = 1.0f, s = 0.0f;
  const float cs = 1.0f - step * step * 0.5f + step * step * step * step / 24.0f;
  const float sn = step - step * step * step / 6.0f;
  for (int i = 0; i < n; ++i) {
    pts[i].X = cx + rx * c;
    pts[i].Y = cy + ry * s;
    const float nc = c * cs - s * sn, ns = s * cs + c * sn;
    c = nc; s = ns;
  }
  st = stroke_draw(g, pen, pts, n, TRUE);
  mem_free(pts);
  return st;
}
EXPORT GpStatus WINAPI GdipDrawEllipse(GpGraphics *graphics, GpPen *pen, REAL x, REAL y, REAL width, REAL height) {
  return draw_ellipse_impl(graphics, pen, x, y, width, height);
}
EXPORT GpStatus WINAPI GdipDrawEllipseI(GpGraphics *graphics, GpPen *pen, INT32 x, INT32 y, INT32 width, INT32 height) {
  return draw_ellipse_impl(graphics, pen, (REAL)x, (REAL)y, (REAL)width, (REAL)height);
}
EXPORT GpStatus WINAPI GdipDrawPolygon(GpGraphics *graphics, GpPen *pen, const GpPointF *points, INT32 count) {
  GpStatus st = check_pen_and_graphics(graphics, pen);
  if (st != GP_OK) return st;
  if (!points || count < 2) return GP_INVALID_PARAMETER;
  return stroke_draw(graphics, pen, points, count, TRUE);
}
EXPORT GpStatus WINAPI GdipDrawPolygonI(GpGraphics *graphics, GpPen *pen, const GpPoint *points, INT32 count) {
  if (!points || count < 2) return GP_INVALID_PARAMETER;
  GpPointF *pf = mem_alloc((size_t)count * sizeof(*pf));
  if (!pf) return GP_OUT_OF_MEMORY;
  for (INT32 i = 0; i < count; ++i) { pf[i].X = (REAL)points[i].X; pf[i].Y = (REAL)points[i].Y; }
  GpStatus st = GdipDrawPolygon(graphics, pen, pf, count);
  mem_free(pf);
  return st;
}
EXPORT GpStatus WINAPI GdipDrawPath(GpGraphics *graphics, GpPen *pen, GpPath *path) {
  GpStatus st = check_pen_and_graphics(graphics, pen);
  if (st != GP_OK) return st;
  if (!path || path->kind != 3) return GP_INVALID_PARAMETER;
  FlatPath fp;
  if (!path_flatten(path, &fp)) return GP_OUT_OF_MEMORY;
  for (int c = 0; c < fp.n && st == GP_OK; ++c) {
    if (fp.v[c].count >= 2) st = stroke_draw(graphics, pen, fp.v[c].pts, fp.v[c].count, fp.v[c].closed);
  }
  flat_free(&fp);
  return st;
}

/* WidenPath: build a simple flattened outline of the path around pen width. */
static void path_offset_contour(GpPath *out, const FlatContour *fc, float h, BOOL inward) {
  if (fc->count < 2 || !(h > 0.0f)) return;
  GpPointF *pts = mem_alloc((size_t)fc->count * sizeof(*pts));
  if (!pts) return;
  for (INT32 i = 0; i < fc->count; ++i) {
    const INT32 i0 = fc->closed ? (i - 1 + fc->count) % fc->count : (i > 0 ? i - 1 : 0);
    const INT32 i1 = fc->closed ? (i + 1) % fc->count : (i + 1 < fc->count ? i + 1 : i);
    const GpPointF *p = &fc->pts[i], *a = &fc->pts[i0], *b = &fc->pts[i1];
    float n0x = 0, n0y = 0, n1x = 0, n1y = 0;
    if (!(i == 0 && !fc->closed)) {
      const float dx = p->X - a->X, dy = p->Y - a->Y;
      const float l = gp_sqrtf(dx * dx + dy * dy);
      if (l > 1.0e-9f) { n0x = -dy / l; n0y = dx / l; }
    }
    if (!(i == fc->count - 1 && !fc->closed)) {
      const float dx = b->X - p->X, dy = b->Y - p->Y;
      const float l = gp_sqrtf(dx * dx + dy * dy);
      if (l > 1.0e-9f) { n1x = -dy / l; n1y = dx / l; }
    }
    float nx = n0x + n1x, ny = n0y + n1y;
    const float nl = gp_sqrtf(nx * nx + ny * ny);
    if (nl < 1.0e-6f) { nx = n0x; ny = n0y; }
    else { nx /= nl; ny /= nl; }
    const float scale = inward ? -h : h;
    pts[i].X = p->X + nx * scale;
    pts[i].Y = p->Y + ny * scale;
  }
  const INT32 n = fc->count;
  for (INT32 i = 0; i < n; ++i) {
    BYTE t = i == 0 ? PathPointTypeStart : (BYTE)PathPointTypeLine;
    if (i == n - 1) t |= PathPointTypeCloseSubpath;
    path_push(out, t, pts[i].X, pts[i].Y);
  }
  mem_free(pts);
}
EXPORT GpStatus WINAPI GdipWidenPath(GpPath *path, GpPen *pen, GpMatrix *matrix, REAL flatness) {
  (void)flatness;
  if (!path || path->kind != 3 || !pen) return GP_INVALID_PARAMETER;
  if (!(pen->width > 0.0f)) return GP_OK;
  FlatPath fp;
  if (!path_flatten(path, &fp)) return GP_OUT_OF_MEMORY;
  if (matrix) {
    for (int c = 0; c < fp.n; ++c)
      for (INT32 k = 0; k < fp.v[c].count; ++k) {
        float x, y;
        mat_apply(matrix, fp.v[c].pts[k].X, fp.v[c].pts[k].Y, &x, &y);
        fp.v[c].pts[k].X = x; fp.v[c].pts[k].Y = y;
      }
  }
  GpPath *out = path_alloc(FillModeWinding);
  if (!out) { flat_free(&fp); return GP_OUT_OF_MEMORY; }
  const float h = pen->width * 0.5f;
  for (int c = 0; c < fp.n; ++c) {
    const FlatContour *fc = &fp.v[c];
    if (fc->count < 2) continue;
    if (fc->closed) {
      path_offset_contour(out, fc, h, FALSE);
      path_offset_contour(out, fc, h, TRUE);
    } else {
      /* open contour: left side forward, right side backward, as one closed polygon */
      const INT32 n = fc->count;
      GpPointF *left = mem_alloc((size_t)n * sizeof(*left));
      GpPointF *right = mem_alloc((size_t)n * sizeof(*right));
      if (!left || !right) { if (left) mem_free(left); if (right) mem_free(right); path_free(out); flat_free(&fp); return GP_OUT_OF_MEMORY; }
      for (INT32 i = 0; i < n; ++i) {
        const INT32 i0 = i > 0 ? i - 1 : 0, i1 = i + 1 < n ? i + 1 : n - 1;
        const GpPointF *p = &fc->pts[i], *a = &fc->pts[i0], *b = &fc->pts[i1];
        float n0x = 0, n0y = 0, n1x = 0, n1y = 0;
        if (i > 0) { const float dx = p->X - a->X, dy = p->Y - a->Y, l = gp_sqrtf(dx * dx + dy * dy); if (l > 1.0e-9f) { n0x = -dy / l; n0y = dx / l; } }
        if (i < n - 1) { const float dx = b->X - p->X, dy = b->Y - p->Y, l = gp_sqrtf(dx * dx + dy * dy); if (l > 1.0e-9f) { n1x = -dy / l; n1y = dx / l; } }
        float nx = n0x + n1x, ny = n0y + n1y;
        const float nl = gp_sqrtf(nx * nx + ny * ny);
        if (nl < 1.0e-6f) { nx = n0x; ny = n0y; } else { nx /= nl; ny /= nl; }
        left[i].X = p->X + nx * h; left[i].Y = p->Y + ny * h;
        right[i].X = p->X - nx * h; right[i].Y = p->Y - ny * h;
      }
      path_push(out, PathPointTypeStart, left[0].X, left[0].Y);
      for (INT32 i = 1; i < n; ++i) path_push(out, PathPointTypeLine, left[i].X, left[i].Y);
      for (INT32 i = n - 1; i >= 0; --i)
        path_push(out, (BYTE)(PathPointTypeLine | (i == 0 ? PathPointTypeCloseSubpath : 0)), right[i].X, right[i].Y);
      mem_free(left); mem_free(right);
    }
  }
  flat_free(&fp);
  if (out->points) mem_free(path->points);
  if (out->types) mem_free(path->types);
  path->points = out->points; path->types = out->types; path->count = out->count; path->cap = out->cap;
  path->fill_mode = FillModeWinding;
  mem_free(out);
  return GP_OK;
}

/* ---- exported image drawing ---- */
EXPORT GpStatus WINAPI GdipDrawImage(GpGraphics *graphics, GpImage *image, REAL x, REAL y) {
  return draw_image_full(graphics, (GpBitmap *)image, x, y);
}
EXPORT GpStatus WINAPI GdipDrawImageI(GpGraphics *graphics, GpImage *image, INT32 x, INT32 y) {
  return draw_image_full(graphics, (GpBitmap *)image, (REAL)x, (REAL)y);
}
EXPORT GpStatus WINAPI GdipDrawImageRect(GpGraphics *graphics, GpImage *image, REAL x, REAL y, REAL width, REAL height) {
  if (!image) return GP_INVALID_PARAMETER;
  GpBitmap *b = (GpBitmap *)image;
  if (b->kind != 1) return GP_INVALID_PARAMETER;
  return image_draw_rect(graphics, b, x, y, width, height, 0.0f, 0.0f, (float)b->width, (float)b->height);
}
EXPORT GpStatus WINAPI GdipDrawImageRectI(GpGraphics *graphics, GpImage *image, INT32 x, INT32 y, INT32 width, INT32 height) {
  return GdipDrawImageRect(graphics, image, (REAL)x, (REAL)y, (REAL)width, (REAL)height);
}
EXPORT GpStatus WINAPI GdipDrawImageRectRect(GpGraphics *graphics, GpImage *image, REAL dx, REAL dy, REAL dw, REAL dh,
                                             REAL sx, REAL sy, REAL sw, REAL sh, GpUnit unit,
                                             const void *attrs, void *abort, void *cbdata) {
  return draw_image_rect_rect(graphics, (GpBitmap *)image, dx, dy, dw, dh, sx, sy, sw, sh, unit, attrs, abort, cbdata);
}
EXPORT GpStatus WINAPI GdipDrawImageRectRectI(GpGraphics *graphics, GpImage *image, INT32 dx, INT32 dy, INT32 dw, INT32 dh,
                                              INT32 sx, INT32 sy, INT32 sw, INT32 sh, GpUnit unit,
                                              const void *attrs, void *abort, void *cbdata) {
  return draw_image_rect_rect(graphics, (GpBitmap *)image, (REAL)dx, (REAL)dy, (REAL)dw, (REAL)dh,
                              (REAL)sx, (REAL)sy, (REAL)sw, (REAL)sh, unit, attrs, abort, cbdata);
}
EXPORT GpStatus WINAPI GdipDrawImagePointRect(GpGraphics *graphics, GpImage *image, REAL x, REAL y,
                                              REAL sx, REAL sy, REAL sw, REAL sh, GpUnit unit) {
  if (!graphics || graphics->kind != 2 || !image) return GP_INVALID_PARAMETER;
  GpBitmap *b = (GpBitmap *)image;
  if (b->kind != 1) return GP_INVALID_PARAMETER;
  if ((INT32)unit < UnitWorld || (INT32)unit > UnitMillimeter) return GP_INVALID_PARAMETER;
  const float fx = unit_to_pixels_factor(unit, b->res_x, FALSE), fy = unit_to_pixels_factor(unit, b->res_y, FALSE);
  const float spw = sw * fx, sph = sh * fy;
  const float dw = spw * graphics->dpi_x / b->res_x, dh = sph * graphics->dpi_y / b->res_y;
  return image_draw_rect(graphics, b, x, y, dw, dh, sx * fx, sy * fy, spw, sph);
}
EXPORT GpStatus WINAPI GdipDrawImagePointRectI(GpGraphics *graphics, GpImage *image, INT32 x, INT32 y,
                                               INT32 sx, INT32 sy, INT32 sw, INT32 sh, GpUnit unit) {
  return GdipDrawImagePointRect(graphics, image, (REAL)x, (REAL)y, (REAL)sx, (REAL)sy, (REAL)sw, (REAL)sh, unit);
}
