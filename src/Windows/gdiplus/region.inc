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

/* gdiplus.dll: GpRegion expression tree, combination, transforms, scans and GDI region conversion. Included by gdiplus.c. */

typedef enum {
  REG_EMPTY = 0,
  REG_INFINITE = 1,
  REG_RECT = 2,
  REG_PATH = 3,
  REG_COMBINE = 4
} RegKind;

typedef struct RegContour {
  GpPointF *pts;
  INT32 count;
} RegContour;

typedef struct GpRegion {
  INT32 kind;
  GpRectF rect;              /* REG_RECT, normalized */
  RegContour *contours;      /* REG_PATH */
  int contour_count;
  GpFillMode fill_mode;
  CombineMode combine;
  struct GpRegion *left, *right;
} GpRegion;

static GpRegion *reg_new(INT32 kind) {
  GpRegion *r = mem_alloc(sizeof(*r));
  if (!r) return NULL;
  memset(r, 0, sizeof(*r));
  r->kind = kind;
  r->fill_mode = FillModeAlternate;
  return r;
}
static void reg_clear(GpRegion *r) {
  if (!r) return;
  if (r->kind == REG_COMBINE) {
    if (r->left) { reg_clear(r->left); }
    if (r->right) { reg_clear(r->right); }
    if (r->left) mem_free(r->left);
    if (r->right) mem_free(r->right);
  } else if (r->kind == REG_PATH) {
    for (int i = 0; i < r->contour_count; ++i) if (r->contours[i].pts) mem_free(r->contours[i].pts);
    if (r->contours) mem_free(r->contours);
  }
  memset(r, 0, sizeof(*r));
}
static GpRegion *reg_clone(const GpRegion *src) {
  if (!src) return NULL;
  GpRegion *r = reg_new(src->kind);
  if (!r) return NULL;
  r->rect = src->rect;
  r->fill_mode = src->fill_mode;
  r->combine = src->combine;
  if (src->kind == REG_COMBINE) {
    r->left = reg_clone(src->left);
    r->right = reg_clone(src->right);
    if (!r->left || !r->right) { reg_clear(r); mem_free(r); return NULL; }
  } else if (src->kind == REG_PATH) {
    r->contour_count = src->contour_count;
    if (src->contour_count > 0) {
      r->contours = mem_alloc((size_t)src->contour_count * sizeof(*r->contours));
      if (!r->contours) { reg_clear(r); mem_free(r); return NULL; }
      memset(r->contours, 0, (size_t)src->contour_count * sizeof(*r->contours));
      for (int i = 0; i < src->contour_count; ++i) {
        const INT32 n = src->contours[i].count;
        r->contours[i].count = n;
        if (n > 0) {
          r->contours[i].pts = mem_alloc((size_t)n * sizeof(GpPointF));
          if (!r->contours[i].pts) { reg_clear(r); mem_free(r); return NULL; }
          memcpy(r->contours[i].pts, src->contours[i].pts, (size_t)n * sizeof(GpPointF));
        }
      }
    }
  }
  return r;
}
/* Move src into dst and free the src shell. */
static void reg_assign_move(GpRegion *dst, GpRegion *src) {
  reg_clear(dst);
  GpRegion tmp = *src;
  *dst = tmp;
  mem_free(src);
}
static GpRegion *reg_from_path(const GpPath *path) {
  GpRegion *r = reg_new(REG_PATH);
  if (!r) return NULL;
  r->fill_mode = path ? path->fill_mode : FillModeAlternate;
  if (!path) return r;
  FlatPath fp;
  if (!path_flatten(path, &fp)) { reg_clear(r); mem_free(r); return NULL; }
  r->contour_count = fp.n;
  if (fp.n > 0) {
    r->contours = mem_alloc((size_t)fp.n * sizeof(*r->contours));
    if (!r->contours) { flat_free(&fp); reg_clear(r); mem_free(r); return NULL; }
    memset(r->contours, 0, (size_t)fp.n * sizeof(*r->contours));
    for (int i = 0; i < fp.n; ++i) {
      const INT32 n = fp.v[i].count;
      r->contours[i].count = n;
      if (n > 0) {
        r->contours[i].pts = mem_alloc((size_t)n * sizeof(GpPointF));
        if (!r->contours[i].pts) { flat_free(&fp); reg_clear(r); mem_free(r); return NULL; }
        memcpy(r->contours[i].pts, fp.v[i].pts, (size_t)n * sizeof(GpPointF));
      }
    }
  }
  flat_free(&fp);
  return r;
}
static GpRegion *reg_from_rect(REAL x, REAL y, REAL w, REAL h) {
  GpRegion *r = reg_new(REG_RECT);
  if (!r) return NULL;
  if (w < 0.0f) { x += w; w = -w; }
  if (h < 0.0f) { y += h; h = -h; }
  r->rect.X = x; r->rect.Y = y; r->rect.Width = w; r->rect.Height = h;
  return r;
}

static BOOL reg_contains(const GpRegion *r, float x, float y);
static BOOL reg_contains_pair(const GpRegion *l, const GpRegion *q, CombineMode mode, float x, float y) {
  const BOOL lv = reg_contains(l, x, y);
  const BOOL qv = reg_contains(q, x, y);
  switch (mode) {
    case CombineModeIntersect: return lv && qv;
    case CombineModeUnion: return lv || qv;
    case CombineModeXor: return lv != qv;
    case CombineModeExclude: return lv && !qv;
    case CombineModeComplement: return !lv && qv;
    default: return lv;
  }
}
static BOOL reg_contains(const GpRegion *r, float x, float y) {
  if (!r) return FALSE;
  switch (r->kind) {
    case REG_EMPTY: return FALSE;
    case REG_INFINITE: return TRUE;
    case REG_RECT:
      return x >= r->rect.X && x < r->rect.X + r->rect.Width &&
             y >= r->rect.Y && y < r->rect.Y + r->rect.Height;
    case REG_PATH: {
      int total = 0;
      for (int c = 0; c < r->contour_count; ++c) {
        const RegContour *ct = &r->contours[c];
        if (ct->count < 3) continue;
        int wn = 0;
        for (INT32 i = 0; i < ct->count; ++i) {
          const GpPointF *a = &ct->pts[i];
          const GpPointF *b = &ct->pts[(i + 1) % ct->count];
          const float is_left = (b->X - a->X) * (y - a->Y) - (x - a->X) * (b->Y - a->Y);
          if (a->Y <= y) { if (b->Y > y && is_left > 0.0f) ++wn; }
          else { if (b->Y <= y && is_left < 0.0f) --wn; }
        }
        total += wn;
      }
      if (r->fill_mode == FillModeWinding) return total != 0;
      return (total & 1) != 0;
    }
    case REG_COMBINE:
      return reg_contains_pair(r->left, r->right, r->combine, x, y);
    default: return FALSE;
  }
}

typedef struct RegBounds {
  BOOL empty;
  BOOL infinite;
  GpRectF r;
} RegBounds;
static RegBounds reg_bounds(const GpRegion *r) {
  RegBounds b;
  memset(&b, 0, sizeof(b));
  if (!r) { b.empty = TRUE; return b; }
  switch (r->kind) {
    case REG_EMPTY: b.empty = TRUE; return b;
    case REG_INFINITE: b.infinite = TRUE; return b;
    case REG_RECT:
      b.r = r->rect;
      if (b.r.Width <= 0.0f || b.r.Height <= 0.0f) b.empty = TRUE;
      return b;
    case REG_PATH: {
      BOOL any = FALSE;
      float x0 = 1.0e30f, y0 = 1.0e30f, x1 = -1.0e30f, y1 = -1.0e30f;
      for (int c = 0; c < r->contour_count; ++c)
        for (INT32 i = 0; i < r->contours[c].count; ++i) {
          const GpPointF *p = &r->contours[c].pts[i];
          if (p->X < x0) x0 = p->X;
          if (p->Y < y0) y0 = p->Y;
          if (p->X > x1) x1 = p->X;
          if (p->Y > y1) y1 = p->Y;
          any = TRUE;
        }
      if (!any) { b.empty = TRUE; return b; }
      b.r.X = x0; b.r.Y = y0; b.r.Width = x1 - x0; b.r.Height = y1 - y0;
      if (b.r.Width <= 0.0f || b.r.Height <= 0.0f) b.empty = TRUE;
      return b;
    }
    case REG_COMBINE: {
      const RegBounds l = reg_bounds(r->left), q = reg_bounds(r->right);
      if (r->combine == CombineModeReplace) return q;
      if (r->combine == CombineModeIntersect) {
        if (l.empty || q.empty) { b.empty = TRUE; return b; }
        if (l.infinite && q.infinite) { b.infinite = TRUE; return b; }
        if (l.infinite) return q;
        if (q.infinite) return l;
        const float x0 = l.r.X > q.r.X ? l.r.X : q.r.X;
        const float y0 = l.r.Y > q.r.Y ? l.r.Y : q.r.Y;
        const float x1 = (l.r.X + l.r.Width) < (q.r.X + q.r.Width) ? (l.r.X + l.r.Width) : (q.r.X + q.r.Width);
        const float y1 = (l.r.Y + l.r.Height) < (q.r.Y + q.r.Height) ? (l.r.Y + l.r.Height) : (q.r.Y + q.r.Height);
        if (x1 <= x0 || y1 <= y0) { b.empty = TRUE; return b; }
        b.r.X = x0; b.r.Y = y0; b.r.Width = x1 - x0; b.r.Height = y1 - y0;
        return b;
      }
      if (r->combine == CombineModeExclude) {
        if (l.empty || q.infinite) { b.empty = TRUE; return b; }
        if (q.empty) return l;
        if (l.infinite) { b.infinite = TRUE; return b; }
      }
      if (r->combine == CombineModeComplement) {
        if (q.empty || l.infinite) { b.empty = TRUE; return b; }
        if (l.empty) return q;
      }
      /* Union, Xor and complement: compute a tight bounding box by sampling the grid
       * formed by both operand bounding boxes. */
      if (l.infinite || q.infinite) { b.infinite = TRUE; return b; }
      if (l.empty) return q;
      if (q.empty) return l;
      const float x0 = l.r.X < q.r.X ? l.r.X : q.r.X;
      const float y0 = l.r.Y < q.r.Y ? l.r.Y : q.r.Y;
      const float x1 = (l.r.X + l.r.Width) > (q.r.X + q.r.Width) ? (l.r.X + l.r.Width) : (q.r.X + q.r.Width);
      const float y1 = (l.r.Y + l.r.Height) > (q.r.Y + q.r.Height) ? (l.r.Y + l.r.Height) : (q.r.Y + q.r.Height);
      float xs[2 * 64 + 6], ys[2 * 64 + 6];
      int nxs = 0, nys = 0;
      xs[nxs++] = l.r.X; xs[nxs++] = l.r.X + l.r.Width;
      xs[nxs++] = q.r.X; xs[nxs++] = q.r.X + q.r.Width;
      ys[nys++] = l.r.Y; ys[nys++] = l.r.Y + l.r.Height;
      ys[nys++] = q.r.Y; ys[nys++] = q.r.Y + q.r.Height;
      { const GpRegion *st[64]; int sp = 0; st[sp++] = r->left; st[sp++] = r->right;
        while (sp > 0) {
          const GpRegion *nn = st[--sp];
          if (nn->kind == REG_RECT) {
            if (nxs < 126) { xs[nxs++] = nn->rect.X; xs[nxs++] = nn->rect.X + nn->rect.Width; }
            if (nys < 126) { ys[nys++] = nn->rect.Y; ys[nys++] = nn->rect.Y + nn->rect.Height; }
          } else if (nn->kind == REG_PATH) {
            for (int c = 0; c < nn->contour_count; ++c)
              for (INT32 k = 0; k < nn->contours[c].count; ++k) {
                if (nxs < 126) xs[nxs++] = nn->contours[c].pts[k].X;
                if (nys < 126) ys[nys++] = nn->contours[c].pts[k].Y;
              }
          } else if (nn->kind == REG_COMBINE) {
            if (sp < 62) { st[sp++] = nn->left; st[sp++] = nn->right; }
          }
        }
      }
      for (int i = 0; i < nxs; ++i) for (int j = i + 1; j < nxs; ++j) if (xs[j] < xs[i]) { float t = xs[i]; xs[i] = xs[j]; xs[j] = t; }
      for (int i = 0; i < nys; ++i) for (int j = i + 1; j < nys; ++j) if (ys[j] < ys[i]) { float t = ys[i]; ys[i] = ys[j]; ys[j] = t; }
      int ux = 0, uy = 0;
      for (int i = 0; i < nxs; ++i) if (!ux || xs[i] - xs[ux - 1] > 1.0e-5f) xs[ux++] = xs[i];
      for (int i = 0; i < nys; ++i) if (!uy || ys[i] - ys[uy - 1] > 1.0e-5f) ys[uy++] = ys[i];
      BOOL any = FALSE;
      float bx0 = 1.0e30f, by0 = 1.0e30f, bx1 = -1.0e30f, by1 = -1.0e30f;
      for (int yi = 0; yi + 1 < uy; ++yi) {
        for (int xi = 0; xi + 1 < ux; ++xi) {
          if (!(xs[xi + 1] > xs[xi]) || !(ys[yi + 1] > ys[yi])) continue;
          const float cx = (xs[xi] + xs[xi + 1]) * 0.5f, cy = (ys[yi] + ys[yi + 1]) * 0.5f;
          if (!reg_contains_pair(r->left, r->right, r->combine, cx, cy)) continue;
          any = TRUE;
          if (xs[xi] < bx0) bx0 = xs[xi];
          if (xs[xi + 1] > bx1) bx1 = xs[xi + 1];
          if (ys[yi] < by0) by0 = ys[yi];
          if (ys[yi + 1] > by1) by1 = ys[yi + 1];
        }
      }
      if (!any) { b.empty = TRUE; return b; }
      b.r.X = bx0; b.r.Y = by0; b.r.Width = bx1 - bx0; b.r.Height = by1 - by0;
      return b;
    }
    default: b.empty = TRUE; return b;
  }
}

static void reg_translate_tree(GpRegion *r, float dx, float dy) {
  if (!r) return;
  switch (r->kind) {
    case REG_RECT: r->rect.X += dx; r->rect.Y += dy; break;
    case REG_PATH:
      for (int c = 0; c < r->contour_count; ++c)
        for (INT32 i = 0; i < r->contours[c].count; ++i) {
          r->contours[c].pts[i].X += dx;
          r->contours[c].pts[i].Y += dy;
        }
      break;
    case REG_COMBINE: reg_translate_tree(r->left, dx, dy); reg_translate_tree(r->right, dx, dy); break;
    default: break;
  }
}
static void reg_transform_tree(GpRegion *r, const GpMatrix *m) {
  if (!r || !m) return;
  if (r->kind == REG_RECT) {
    if (m->m[1] == 0.0f && m->m[2] == 0.0f) {
      float x0, y0, x1, y1;
      mat_apply(m, r->rect.X, r->rect.Y, &x0, &y0);
      mat_apply(m, r->rect.X + r->rect.Width, r->rect.Y + r->rect.Height, &x1, &y1);
      if (x1 < x0) { float t = x0; x0 = x1; x1 = t; }
      if (y1 < y0) { float t = y0; y0 = y1; y1 = t; }
      r->rect.X = x0; r->rect.Y = y0; r->rect.Width = x1 - x0; r->rect.Height = y1 - y0;
    } else {
      /* Rotated/sheared rectangle becomes a four-point contour. */
      r->kind = REG_PATH;
      r->contour_count = 1;
      r->contours = mem_alloc(sizeof(*r->contours));
      if (!r->contours) { r->contour_count = 0; return; }
      r->contours[0].count = 4;
      r->contours[0].pts = mem_alloc(4 * sizeof(GpPointF));
      if (!r->contours[0].pts) { r->contours[0].count = 0; return; }
      const float xs[4] = { r->rect.X, r->rect.X + r->rect.Width, r->rect.X + r->rect.Width, r->rect.X };
      const float ys[4] = { r->rect.Y, r->rect.Y, r->rect.Y + r->rect.Height, r->rect.Y + r->rect.Height };
      for (int i = 0; i < 4; ++i) mat_apply(m, xs[i], ys[i], &r->contours[0].pts[i].X, &r->contours[0].pts[i].Y);
      r->fill_mode = FillModeAlternate;
    }
  } else if (r->kind == REG_PATH) {
    for (int c = 0; c < r->contour_count; ++c)
      for (INT32 i = 0; i < r->contours[c].count; ++i) {
        float x, y;
        mat_apply(m, r->contours[c].pts[i].X, r->contours[c].pts[i].Y, &x, &y);
        r->contours[c].pts[i].X = x; r->contours[c].pts[i].Y = y;
      }
  } else if (r->kind == REG_COMBINE) {
    reg_transform_tree(r->left, m); reg_transform_tree(r->right, m);
  }
}

static void reg_combine_move(GpRegion *dst, const GpRegion *src, CombineMode mode) {
  if (mode == CombineModeReplace || !src) {
    if (src) {
      GpRegion *c = reg_clone(src);
      if (c) reg_assign_move(dst, c);
    } else {
      GpRegion *e = reg_new(REG_EMPTY);
      if (e) reg_assign_move(dst, e);
    }
    return;
  }
  GpRegion *node = reg_new(REG_COMBINE);
  if (!node) return;
  node->combine = mode;
  node->left = reg_clone(dst);
  node->right = reg_clone(src);
  if (!node->left || !node->right) {
    if (node->left) { reg_clear(node->left); mem_free(node->left); }
    if (node->right) { reg_clear(node->right); mem_free(node->right); }
    mem_free(node);
    return;
  }
  reg_assign_move(dst, node);
}
static void reg_combine_rect_move(GpRegion *dst, REAL x, REAL y, REAL w, REAL h, CombineMode mode) {
  GpRegion *r = reg_from_rect(x, y, w, h);
  if (!r) return;
  if (mode == CombineModeReplace) {
    reg_assign_move(dst, r);
    return;
  }
  GpRegion *node = reg_new(REG_COMBINE);
  if (!node) { reg_clear(r); mem_free(r); return; }
  node->combine = mode;
  node->left = reg_clone(dst);
  node->right = r;
  if (!node->left) { reg_clear(node->right); mem_free(node->right); mem_free(node); return; }
  reg_assign_move(dst, node);
}

EXPORT GpStatus WINAPI GdipCreateRegion(GpRegion **region) {
  if (!region) return GP_INVALID_PARAMETER;
  GpStatus st = check_initialized(); if (st != GP_OK) return st;
  GpRegion *r = reg_new(REG_INFINITE);
  if (!r) { *region = NULL; return GP_OUT_OF_MEMORY; }
  *region = r;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipCreateRegionRect(GpRectF *rect, GpRegion **region) {
  if (!rect || !region) return GP_INVALID_PARAMETER;
  GpStatus st = check_initialized(); if (st != GP_OK) return st;
  GpRegion *r = reg_from_rect(rect->X, rect->Y, rect->Width, rect->Height);
  if (!r) { *region = NULL; return GP_OUT_OF_MEMORY; }
  *region = r;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipCreateRegionRectI(GpRect *rect, GpRegion **region) {
  if (!rect || !region) return GP_INVALID_PARAMETER;
  GpRectF f;
  f.X = (REAL)rect->X; f.Y = (REAL)rect->Y; f.Width = (REAL)rect->Width; f.Height = (REAL)rect->Height;
  return GdipCreateRegionRect(&f, region);
}
EXPORT GpStatus WINAPI GdipCreateRegionPath(GpPath *path, GpRegion **region) {
  if (!path || path->kind != 3 || !region) return GP_INVALID_PARAMETER;
  GpStatus st = check_initialized(); if (st != GP_OK) return st;
  GpRegion *r = reg_from_path(path);
  if (!r) { *region = NULL; return GP_OUT_OF_MEMORY; }
  *region = r;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipCloneRegion(GpRegion *region, GpRegion **clone) {
  if (!region || !clone) return GP_INVALID_PARAMETER;
  GpStatus st = check_initialized(); if (st != GP_OK) return st;
  GpRegion *r = reg_clone(region);
  if (!r) { *clone = NULL; return GP_OUT_OF_MEMORY; }
  *clone = r;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipDeleteRegion(GpRegion *region) {
  if (!region) return GP_INVALID_PARAMETER;
  reg_clear(region);
  mem_free(region);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetEmpty(GpRegion *region) {
  if (!region) return GP_INVALID_PARAMETER;
  GpRegion *r = reg_new(REG_EMPTY);
  if (!r) return GP_OUT_OF_MEMORY;
  reg_assign_move(region, r);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetInfinite(GpRegion *region) {
  if (!region) return GP_INVALID_PARAMETER;
  GpRegion *r = reg_new(REG_INFINITE);
  if (!r) return GP_OUT_OF_MEMORY;
  reg_assign_move(region, r);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipCombineRegionRect(GpRegion *region, const GpRectF *rect, CombineMode mode) {
  if (!region || !rect) return GP_INVALID_PARAMETER;
  reg_combine_rect_move(region, rect->X, rect->Y, rect->Width, rect->Height, mode);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipCombineRegionRectI(GpRegion *region, const GpRect *rect, CombineMode mode) {
  if (!region || !rect) return GP_INVALID_PARAMETER;
  reg_combine_rect_move(region, (REAL)rect->X, (REAL)rect->Y, (REAL)rect->Width, (REAL)rect->Height, mode);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipCombineRegionPath(GpRegion *region, GpPath *path, CombineMode mode) {
  if (!region || !path || path->kind != 3) return GP_INVALID_PARAMETER;
  GpRegion *r = reg_from_path(path);
  if (!r) return GP_OUT_OF_MEMORY;
  if (mode == CombineModeReplace) { reg_assign_move(region, r); return GP_OK; }
  GpRegion *node = reg_new(REG_COMBINE);
  if (!node) { reg_clear(r); mem_free(r); return GP_OUT_OF_MEMORY; }
  node->combine = mode;
  node->left = reg_clone(region);
  node->right = r;
  if (!node->left) { reg_clear(node->right); mem_free(node->right); mem_free(node); return GP_OUT_OF_MEMORY; }
  reg_assign_move(region, node);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipCombineRegionRegion(GpRegion *region, GpRegion *source, CombineMode mode) {
  if (!region || !source) return GP_INVALID_PARAMETER;
  if (region == source) {
    GpRegion *copy = reg_clone(source);
    if (!copy) return GP_OUT_OF_MEMORY;
    reg_combine_move(region, copy, mode);
    reg_clear(copy); mem_free(copy);
    return GP_OK;
  }
  reg_combine_move(region, source, mode);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipTranslateRegion(GpRegion *region, REAL dx, REAL dy) {
  if (!region) return GP_INVALID_PARAMETER;
  reg_translate_tree(region, dx, dy);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipTransformRegion(GpRegion *region, GpMatrix *matrix) {
  if (!region || !matrix) return GP_INVALID_PARAMETER;
  reg_transform_tree(region, matrix);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetRegionBounds(GpRegion *region, GpGraphics *graphics, GpRectF *rect) {
  (void)graphics;
  if (!region || !rect) return GP_INVALID_PARAMETER;
  const RegBounds b = reg_bounds(region);
  if (b.infinite) {
    rect->X = -4194304.0f; rect->Y = -4194304.0f;
    rect->Width = 8388608.0f; rect->Height = 8388608.0f;
  } else if (b.empty) {
    rect->X = rect->Y = rect->Width = rect->Height = 0.0f;
  } else {
    *rect = b.r;
  }
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetRegionBoundsI(GpRegion *region, GpGraphics *graphics, GpRect *rect) {
  if (!rect) return GP_INVALID_PARAMETER;
  GpRectF f;
  GpStatus st = GdipGetRegionBounds(region, graphics, &f);
  if (st != GP_OK) return st;
  rect->X = (INT32)f.X; rect->Y = (INT32)f.Y;
  rect->Width = (INT32)f.Width; rect->Height = (INT32)f.Height;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipIsEmptyRegion(GpRegion *region, GpGraphics *graphics, BOOL *result) {
  (void)graphics;
  if (!region || !result) return GP_INVALID_PARAMETER;
  if (region->kind == REG_EMPTY) { *result = TRUE; return GP_OK; }
  /* A finite region is empty when no scan rectangle exists. */
  if (region->kind == REG_INFINITE) { *result = FALSE; return GP_OK; }
  const RegBounds b = reg_bounds(region);
  *result = b.empty;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipIsInfiniteRegion(GpRegion *region, GpGraphics *graphics, BOOL *result) {
  (void)graphics;
  if (!region || !result) return GP_INVALID_PARAMETER;
  *result = region->kind == REG_INFINITE;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipIsEqualRegion(GpRegion *region1, GpRegion *region2, GpGraphics *graphics, BOOL *result) {
  (void)graphics;
  if (!region1 || !region2 || !result) return GP_INVALID_PARAMETER;
  const RegBounds a = reg_bounds(region1), b = reg_bounds(region2);
  if (a.infinite || b.infinite) { *result = a.infinite && b.infinite; return GP_OK; }
  if (a.empty || b.empty) { *result = a.empty && b.empty; return GP_OK; }
  /* Sample a grid over the union bounding box. */
  const float x0 = a.r.X < b.r.X ? a.r.X : b.r.X;
  const float y0 = a.r.Y < b.r.Y ? a.r.Y : b.r.Y;
  const float x1 = (a.r.X + a.r.Width) > (b.r.X + b.r.Width) ? (a.r.X + a.r.Width) : (b.r.X + b.r.Width);
  const float y1 = (a.r.Y + a.r.Height) > (b.r.Y + b.r.Height) ? (a.r.Y + a.r.Height) : (b.r.Y + b.r.Height);
  const float xs[] = { x0, (x0 + x1) * 0.5f, x1 };
  const float ys[] = { y0, (y0 + y1) * 0.5f, y1 };
  /* Also test the corner edges of each region, since rectangles use half-open tests. */
  BOOL same = TRUE;
  for (int iy = 0; iy < 3 && same; ++iy)
    for (int ix = 0; ix < 3 && same; ++ix) {
      const float x = xs[ix], y = ys[iy];
      if (reg_contains(region1, x, y) != reg_contains(region2, x, y)) same = FALSE;
    }
  if (same) {
    const float ex[] = { a.r.X + 0.01f, a.r.X + a.r.Width - 0.01f, b.r.X + 0.01f, b.r.X + b.r.Width - 0.01f };
    const float ey[] = { a.r.Y + 0.01f, a.r.Y + a.r.Height - 0.01f, b.r.Y + 0.01f, b.r.Y + b.r.Height - 0.01f };
    for (int iy = 0; iy < 4 && same; ++iy)
      for (int ix = 0; ix < 4 && same; ++ix)
        if (reg_contains(region1, ex[ix], ey[iy]) != reg_contains(region2, ex[ix], ey[iy])) same = FALSE;
  }
  *result = same;
  return GP_OK;
}

/* ---- scans ---- */
typedef struct ScanVec {
  GpRectF *v;
  int n, cap;
} ScanVec;
static BOOL scan_push(ScanVec *sv, float x, float y, float w, float h) {
  if (sv->n > 0) {
    GpRectF *prev = &sv->v[sv->n - 1];
    if (prev->X == x && prev->Width == w && gp_fabsf(prev->Y + prev->Height - y) < 0.001f) {
      prev->Height += h;
      return TRUE;
    }
  }
  if (sv->n >= sv->cap) {
    const int nc = sv->cap ? sv->cap * 2 : 16;
    GpRectF *nv = mem_grow(sv->v, (size_t)nc * sizeof(*nv));
    if (!nv) return FALSE;
    sv->v = nv; sv->cap = nc;
  }
  sv->v[sv->n].X = x; sv->v[sv->n].Y = y; sv->v[sv->n].Width = w; sv->v[sv->n].Height = h;
  ++sv->n;
  return TRUE;
}
static void reg_collect_x(const GpRegion *r, float *xs, int *n, int max) {
  if (!r || *n >= max) return;
  switch (r->kind) {
    case REG_RECT:
      if (*n < max) xs[(*n)++] = r->rect.X;
      if (*n < max) xs[(*n)++] = r->rect.X + r->rect.Width;
      break;
    case REG_PATH:
      for (int c = 0; c < r->contour_count; ++c)
        for (INT32 i = 0; i < r->contours[c].count && *n < max; ++i) xs[(*n)++] = r->contours[c].pts[i].X;
      break;
    case REG_COMBINE:
      reg_collect_x(r->left, xs, n, max);
      reg_collect_x(r->right, xs, n, max);
      break;
    default: break;
  }
}
static GpStatus reg_get_scans(const GpRegion *r, ScanVec *out) {
  memset(out, 0, sizeof(*out));
  if (!r) return GP_INVALID_PARAMETER;
  if (r->kind == REG_EMPTY) return GP_OK;
  if (r->kind == REG_INFINITE) {
    scan_push(out, -4194304.0f, -4194304.0f, 8388608.0f, 8388608.0f);
    return GP_OK;
  }
  const RegBounds b = reg_bounds(r);
  if (b.empty) return GP_OK;
  float xs[1024];
  int nx = 0;
  reg_collect_x(r, xs, &nx, 1020);
  if (b.infinite) {
    xs[nx++] = -4194304.0f; xs[nx++] = 4194304.0f;
  } else {
    xs[nx++] = b.r.X; xs[nx++] = b.r.X + b.r.Width;
  }
  /* sort and deduplicate */
  for (int i = 0; i < nx; ++i)
    for (int j = i + 1; j < nx; ++j)
      if (xs[j] < xs[i]) { float t = xs[i]; xs[i] = xs[j]; xs[j] = t; }
  int u = 0;
  for (int i = 0; i < nx; ++i) if (u == 0 || xs[i] - xs[u - 1] > 1.0e-5f) xs[u++] = xs[i];
  nx = u;
  if (nx < 2) return GP_OK;
  float y0 = b.r.Y, y1 = b.r.Y + b.r.Height;
  if (b.infinite) { y0 = -4194304.0f; y1 = 4194304.0f; }
  int iy0 = (int)gp_floorf(y0), iy1 = (int)gp_ceilf(y1);
  if (iy0 < -4194304) iy0 = -4194304;
  if (iy1 > 4194304) iy1 = 4194304;
  for (int y = iy0; y < iy1; ++y) {
    const float sy = (float)y + 0.5f;
    int have = 0;
    float cur_x0 = 0.0f, cur_x1 = 0.0f;
    for (int i = 0; i + 1 < nx; ++i) {
      const float xa = xs[i], xb = xs[i + 1];
      if (!(xb > xa)) continue;
      const float mid = (xa + xb) * 0.5f;
      const BOOL in = reg_contains(r, mid, sy);
      if (in) {
        if (!have) { cur_x0 = xa; cur_x1 = xb; have = 1; }
        else if (gp_fabsf(xa - cur_x1) < 1.0e-4f) cur_x1 = xb;
        else { scan_push(out, cur_x0, (float)y, cur_x1 - cur_x0, 1.0f); cur_x0 = xa; cur_x1 = xb; }
      }
    }
    if (have) scan_push(out, cur_x0, (float)y, cur_x1 - cur_x0, 1.0f);
  }
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetRegionScansCount(GpRegion *region, UINT *count, GpMatrix *matrix) {
  if (!region || !count) return GP_INVALID_PARAMETER;
  GpRegion *tmp = matrix ? reg_clone(region) : NULL;
  if (matrix && !tmp) return GP_OUT_OF_MEMORY;
  if (tmp) reg_transform_tree(tmp, matrix);
  ScanVec sv;
  GpStatus st = reg_get_scans(tmp ? tmp : region, &sv);
  if (tmp) { reg_clear(tmp); mem_free(tmp); }
  if (sv.v) mem_free(sv.v);
  if (st != GP_OK) return st;
  *count = (UINT)sv.n;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetRegionScans(GpRegion *region, GpRectF *rects, INT *count, GpMatrix *matrix) {
  if (!region || !rects || !count) return GP_INVALID_PARAMETER;
  GpRegion *tmp = matrix ? reg_clone(region) : NULL;
  if (matrix && !tmp) return GP_OUT_OF_MEMORY;
  if (tmp) reg_transform_tree(tmp, matrix);
  ScanVec sv;
  GpStatus st = reg_get_scans(tmp ? tmp : region, &sv);
  if (tmp) { reg_clear(tmp); mem_free(tmp); }
  if (st != GP_OK) { if (sv.v) mem_free(sv.v); return st; }
  const int n = sv.n < *count ? sv.n : *count;
  for (int i = 0; i < n; ++i) rects[i] = sv.v[i];
  *count = sv.n;
  if (sv.v) mem_free(sv.v);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetRegionScansI(GpRegion *region, GpRect *rects, INT *count, GpMatrix *matrix) {
  if (!region || !rects || !count) return GP_INVALID_PARAMETER;
  GpRegion *tmp = matrix ? reg_clone(region) : NULL;
  if (matrix && !tmp) return GP_OUT_OF_MEMORY;
  if (tmp) reg_transform_tree(tmp, matrix);
  ScanVec sv;
  GpStatus st = reg_get_scans(tmp ? tmp : region, &sv);
  if (tmp) { reg_clear(tmp); mem_free(tmp); }
  if (st != GP_OK) { if (sv.v) mem_free(sv.v); return st; }
  const int n = sv.n < *count ? sv.n : *count;
  for (int i = 0; i < n; ++i) {
    rects[i].X = (INT32)gp_floorf(sv.v[i].X);
    rects[i].Y = (INT32)gp_floorf(sv.v[i].Y);
    rects[i].Width = (INT32)gp_ceilf(sv.v[i].X + sv.v[i].Width) - rects[i].X;
    rects[i].Height = (INT32)gp_ceilf(sv.v[i].Y + sv.v[i].Height) - rects[i].Y;
  }
  *count = sv.n;
  if (sv.v) mem_free(sv.v);
  return GP_OK;
}

/* ---- GDI HRGN conversion ---- */
EXPORT GpStatus WINAPI GdipCreateRegionHrgn(HRGN hrgn, GpRegion **region) {
  if (!region) return GP_INVALID_PARAMETER;
  if (!hrgn) return GP_INVALID_PARAMETER;
  GpStatus st = check_initialized(); if (st != GP_OK) return st;
  const DWORD bytes = GetRegionData(hrgn, 0, NULL);
  if (!bytes) { *region = NULL; return GP_INVALID_PARAMETER; }
  BYTE *buf = mem_alloc(bytes);
  if (!buf) { *region = NULL; return GP_OUT_OF_MEMORY; }
  if (!GetRegionData(hrgn, bytes, (RGNDATA *)buf)) { mem_free(buf); *region = NULL; return GP_INVALID_PARAMETER; }
  const RGNDATA *rd = (const RGNDATA *)buf;
  GpRegion *r = reg_new(REG_EMPTY);
  if (!r) { mem_free(buf); *region = NULL; return GP_OUT_OF_MEMORY; }
  const RECT *rects = (const RECT *)rd->Buffer;
  if (rd->rdh.nCount == 0) {
    /* Empty HRGN. */
  } else {
    /* Build a union of scan rows. */
    for (DWORD i = 0; i < rd->rdh.nCount; ++i) {
      const REAL x = (REAL)rects[i].left, y = (REAL)rects[i].top;
      const REAL w = (REAL)(rects[i].right - rects[i].left), h = (REAL)(rects[i].bottom - rects[i].top);
      if (w <= 0 || h <= 0) continue;
      if (r->kind == REG_EMPTY) {
        GpRectF rf = { x, y, w, h };
        GdipCombineRegionRect(r, &rf, CombineModeReplace);
      } else {
        GpRectF rf = { x, y, w, h };
        GdipCombineRegionRect(r, &rf, CombineModeUnion);
      }
    }
  }
  mem_free(buf);
  *region = r;
  return GP_OK;
}
static HRGN region_to_hrgn(const GpRegion *r, GpMatrix *to_device) {
  GpRegion *tmp = NULL;
  if (to_device) {
    tmp = reg_clone(r);
    if (!tmp) return NULL;
    reg_transform_tree(tmp, to_device);
    r = tmp;
  }
  ScanVec sv;
  if (reg_get_scans(r, &sv) != GP_OK) { if (tmp) { reg_clear(tmp); mem_free(tmp); } return NULL; }
  HRGN out = NULL;
  for (int i = 0; i < sv.n; ++i) {
    const GpRectF *q = &sv.v[i];
    const INT32 l = (INT32)gp_floorf(q->X), t = (INT32)gp_floorf(q->Y);
    const INT32 rr = (INT32)gp_ceilf(q->X + q->Width), bb = (INT32)gp_ceilf(q->Y + q->Height);
    HRGN part = CreateRectRgn(l, t, rr, bb);
    if (!part) continue;
    if (!out) out = part;
    else {
      HRGN merged = CreateRectRgn(0, 0, 0, 0);
      if (merged) {
        CombineRgn(merged, out, part, RGN_OR);
        DeleteObject(out); DeleteObject(part);
        out = merged;
      } else {
        DeleteObject(part);
      }
    }
  }
  if (!out) out = CreateRectRgn(0, 0, 0, 0);
  if (sv.v) mem_free(sv.v);
  if (tmp) { reg_clear(tmp); mem_free(tmp); }
  return out;
}
EXPORT GpStatus WINAPI GdipGetRegionHRgn(GpRegion *region, GpGraphics *graphics, HRGN *hrgn) {
  if (!region || !hrgn) return GP_INVALID_PARAMETER;
  GpMatrix dev;
  GpMatrix *pm = NULL;
  if (graphics) {
    graphics_world_to_device(graphics, &dev);
    pm = &dev;
  }
  HRGN h = region_to_hrgn(region, pm);
  if (!h) { *hrgn = NULL; return GP_OUT_OF_MEMORY; }
  *hrgn = h;
  return GP_OK;
}

/* ---- region data serialization ---- */
static UINT reg_dwords_align(UINT n) { return (n + 3u) & ~3u; }
static UINT reg_serial_leaf_size(const GpRegion *r, int *path_points) {
  if (r->kind == REG_EMPTY || r->kind == REG_INFINITE) return 20;
  if (r->kind == REG_RECT) return 36;
  if (r->kind == REG_PATH) {
    int n = 0;
    for (int c = 0; c < r->contour_count; ++c) n += (int)r->contours[c].count;
    if (path_points) *path_points = n;
    return 36u + (UINT)n * 8u + reg_dwords_align((UINT)n);
  }
  return 0;
}
static void reg_count_tree(const GpRegion *r, int *nodes, int *combines) {
  if (!r) return;
  ++*nodes;
  if (r->kind == REG_COMBINE) { ++*combines; reg_count_tree(r->left, nodes, combines); reg_count_tree(r->right, nodes, combines); }
}
static void reg_serial_tree_ops(const GpRegion *r, BYTE **pp) {
  if (!r || r->kind != REG_COMBINE) return;
  const UINT op = (UINT)r->combine;
  memcpy(*pp, &op, 4); *pp += 4;
  reg_serial_tree_ops(r->left, pp);
  reg_serial_tree_ops(r->right, pp);
}
static void reg_serial_leaf(const GpRegion *r, BYTE **pp) {
  if (r->kind == REG_COMBINE) { reg_serial_leaf(r->left, pp); reg_serial_leaf(r->right, pp); return; }
  UINT type = 0x10000000u;
  if (r->kind == REG_EMPTY) type |= 2;
  else if (r->kind == REG_INFINITE) type |= 3;
  else if (r->kind == REG_PATH) type |= 1;
  memcpy(*pp, &type, 4); *pp += 4;
  if (r->kind == REG_RECT) {
    memcpy(*pp, &r->rect.X, 4); *pp += 4;
    memcpy(*pp, &r->rect.Y, 4); *pp += 4;
    memcpy(*pp, &r->rect.Width, 4); *pp += 4;
    memcpy(*pp, &r->rect.Height, 4); *pp += 4;
  } else if (r->kind == REG_PATH) {
    int count = 0;
    for (int c = 0; c < r->contour_count; ++c) count += (int)r->contours[c].count;
    const UINT size = 12u + (UINT)count * 8u + reg_dwords_align((UINT)count);
    const UINT magic = 0xdbc01002u, cnt = (UINT)count, flags = 0;
    memcpy(*pp, &size, 4); *pp += 4;
    memcpy(*pp, &magic, 4); *pp += 4;
    memcpy(*pp, &cnt, 4); *pp += 4;
    memcpy(*pp, &flags, 4); *pp += 4;
    for (int c = 0; c < r->contour_count; ++c)
      for (INT32 i = 0; i < r->contours[c].count; ++i) {
        memcpy(*pp, &r->contours[c].pts[i].X, 4); *pp += 4;
        memcpy(*pp, &r->contours[c].pts[i].Y, 4); *pp += 4;
      }
    BYTE *tb = *pp;
    memset(tb, 0, reg_dwords_align((UINT)count));
    int idx = 0;
    for (int c = 0; c < r->contour_count; ++c) {
      for (INT32 i = 0; i < r->contours[c].count; ++i) {
        BYTE t;
        if (i == 0) t = PathPointTypeStart;
        else t = (BYTE)PathPointTypeLine;
        if (i == r->contours[c].count - 1 && r->contours[c].count > 1) t |= PathPointTypeCloseSubpath;
        tb[idx++] = t;
      }
    }
    *pp += reg_dwords_align((UINT)count);
  }
}
static UINT reg_serial_size(const GpRegion *r) {
  if (!r) return 0;
  if (r->kind != REG_COMBINE) return reg_serial_leaf_size(r, NULL);
  int nodes = 0, combines = 0;
  reg_count_tree(r, &nodes, &combines);
  UINT total = 16u + (UINT)combines * 4u;
  /* Sum leaf sizes recursively. */
  const GpRegion *stack[64]; int sp = 0; stack[sp++] = r;
  while (sp > 0) {
    const GpRegion *n = stack[--sp];
    if (n->kind == REG_COMBINE) {
      if (sp < 62) { stack[sp++] = n->right; stack[sp++] = n->left; }
    } else total += reg_serial_leaf_size(n, NULL);
  }
  return total;
}
EXPORT GpStatus WINAPI GdipGetRegionDataSize(GpRegion *region, UINT *size) {
  if (!region || !size) return GP_INVALID_PARAMETER;
  *size = reg_serial_size(region);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetRegionData(GpRegion *region, BYTE *buffer, UINT size, UINT *needed) {
  if (!region || !buffer || size == 0) return GP_INVALID_PARAMETER;
  const UINT need = reg_serial_size(region);
  if (!needed) return GP_INVALID_PARAMETER;
  if (size < need) { *needed = size; return GP_INSUFFICIENT_BUFFER; }
  memset(buffer, 0, need);
  const UINT total_minus8 = need - 8u;
  const UINT checksum = 0;
  const UINT magic = 0xdbc01002u;
  int nodes = 0, combines = 0;
  reg_count_tree(region, &nodes, &combines);
  const UINT node_count = region->kind == REG_COMBINE ? (UINT)nodes : 0u;
  BYTE *p = buffer;
  memcpy(p, &total_minus8, 4); p += 4;
  memcpy(p, &checksum, 4); p += 4;
  memcpy(p, &magic, 4); p += 4;
  memcpy(p, &node_count, 4); p += 4;
  if (region->kind == REG_COMBINE) {
    reg_serial_tree_ops(region, &p);
    reg_serial_leaf(region, &p);
  } else {
    reg_serial_leaf(region, &p);
  }
  *needed = need;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipCreateRegionRgnData(const BYTE *data, INT size, GpRegion **region) {
  if (!region || !data || size < 20) return GP_INVALID_PARAMETER;
  GpStatus st = check_initialized(); if (st != GP_OK) return st;
  const UINT magic = 0xdbc01002u;
  UINT m;
  memcpy(&m, data + 8, 4);
  if (m != magic) { *region = NULL; return GP_GENERIC_ERROR; }
  UINT type;
  memcpy(&type, data + 16, 4);
  if ((type & 0xF0000000u) != 0x10000000u) {
    /* Complex native region tree data is not decoded; report generic failure. */
    *region = NULL;
    return GP_GENERIC_ERROR;
  }
  const UINT sub = type & 0xFu;
  if (sub == 2) {
    GpRegion *r = reg_new(REG_EMPTY);
    if (!r) { *region = NULL; return GP_OUT_OF_MEMORY; }
    *region = r; return GP_OK;
  }
  if (sub == 3) {
    GpRegion *r = reg_new(REG_INFINITE);
    if (!r) { *region = NULL; return GP_OUT_OF_MEMORY; }
    *region = r; return GP_OK;
  }
  if (sub == 0) {
    if (size < 36) { *region = NULL; return GP_INVALID_PARAMETER; }
    GpRegion *r = reg_new(REG_RECT);
    if (!r) { *region = NULL; return GP_OUT_OF_MEMORY; }
    memcpy(&r->rect.X, data + 20, 4);
    memcpy(&r->rect.Y, data + 24, 4);
    memcpy(&r->rect.Width, data + 28, 4);
    memcpy(&r->rect.Height, data + 32, 4);
    *region = r; return GP_OK;
  }
  if (sub == 1) {
    if (size < 36) { *region = NULL; return GP_INVALID_PARAMETER; }
    UINT psize, pmagic, count, flags;
    memcpy(&psize, data + 20, 4);
    memcpy(&pmagic, data + 24, 4);
    memcpy(&count, data + 28, 4);
    memcpy(&flags, data + 32, 4);
    if (pmagic != magic || psize < 12) { *region = NULL; return GP_GENERIC_ERROR; }
    GpRegion *r = reg_new(REG_PATH);
    if (!r) { *region = NULL; return GP_OUT_OF_MEMORY; }
    const BYTE *pts = data + 36;
    const UINT coord_bytes = (flags & 0x4000u) ? 4u : 8u;
    const BYTE *types = pts + (size_t)count * coord_bytes;
    if ((const BYTE *)data + size < types + reg_dwords_align(count)) {
      reg_clear(r); mem_free(r); *region = NULL; return GP_INVALID_PARAMETER;
    }
    /* Split the path points into contours at Start points. */
    int contours = 0;
    for (UINT i = 0; i < count; ++i) if ((types[i] & PathPointTypePathTypeMask) == PathPointTypeStart) ++contours;
    if (count > 0 && contours == 0) contours = 1;
    r->contour_count = contours;
    if (contours > 0) {
      r->contours = mem_alloc((size_t)contours * sizeof(*r->contours));
      if (!r->contours) { reg_clear(r); mem_free(r); *region = NULL; return GP_OUT_OF_MEMORY; }
      memset(r->contours, 0, (size_t)contours * sizeof(*r->contours));
      int ci = -1;
      for (UINT i = 0; i < count; ++i) {
        if (i == 0 || (types[i] & PathPointTypePathTypeMask) == PathPointTypeStart) ++ci;
        GpPointF pt;
        if (flags & 0x4000u) {
          INT16 x, y;
          memcpy(&x, pts + (size_t)i * 4u, 2);
          memcpy(&y, pts + (size_t)i * 4u + 2, 2);
          pt.X = (REAL)x; pt.Y = (REAL)y;
        } else {
          memcpy(&pt.X, pts + (size_t)i * 8u, 4);
          memcpy(&pt.Y, pts + (size_t)i * 8u + 4, 4);
        }
        RegContour *ct = &r->contours[ci];
        GpPointF *np = mem_grow(ct->pts, (size_t)(ct->count + 1) * sizeof(*np));
        if (!np) { reg_clear(r); mem_free(r); *region = NULL; return GP_OUT_OF_MEMORY; }
        ct->pts = np; ct->pts[ct->count++] = pt;
      }
      r->fill_mode = (flags & 0x2000u) ? FillModeWinding : FillModeAlternate;
    }
    *region = r;
    return GP_OK;
  }
  *region = NULL;
  return GP_GENERIC_ERROR;
}

/* Visible-region queries used by GdipIsVisiblePoint/Rect and clipping. */
static BOOL region_visible_point(GpRegion *r, GpGraphics *g, float x, float y) {
  if (!r) return TRUE;
  if (g) {
    GpMatrix dev;
    graphics_world_to_device(g, &dev);
    mat_apply(&dev, x, y, &x, &y);
  }
  return reg_contains(r, x, y);
}
static BOOL region_visible_rect(GpRegion *r, GpGraphics *g, float x, float y, float w, float h) {
  if (!r) return TRUE;
  if (w <= 0.0f || h <= 0.0f) return FALSE;
  /* Transform sample points; exact for axis-aligned, good for general transforms. */
  GpMatrix dev;
  if (g) graphics_world_to_device(g, &dev);
  const float xs[4] = { x, x + w, x, x + w };
  const float ys[4] = { y, y, y + h, y + h };
  float minx = 1.0e30f, miny = 1.0e30f, maxx = -1.0e30f, maxy = -1.0e30f;
  for (int i = 0; i < 4; ++i) {
    float tx = xs[i], ty = ys[i];
    if (g) mat_apply(&dev, xs[i], ys[i], &tx, &ty);
    if (tx < minx) minx = tx;
    if (ty < miny) miny = ty;
    if (tx > maxx) maxx = tx;
    if (ty > maxy) maxy = ty;
  }
  if (!reg_contains(r, (minx + maxx) * 0.5f, (miny + maxy) * 0.5f)) {
    /* Maybe only overlap on part of the rect; test corners and edge midpoints. */
    const float tx[5] = { minx, maxx, minx, maxx, (minx + maxx) * 0.5f };
    const float ty[5] = { miny, miny, maxy, maxy, (miny + maxy) * 0.5f };
    for (int i = 0; i < 5; ++i) if (reg_contains(r, tx[i] + 0.001f, ty[i] + 0.001f)) return TRUE;
    return FALSE;
  }
  return TRUE;
}
