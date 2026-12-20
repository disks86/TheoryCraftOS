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

/* gdiplus.dll: GpPath, its curves and flattening, the path iterator and the world-bounds queries. Included by gdiplus.c. */

typedef struct GpPath {
  INT32 kind;                 /* 3: path */
  GpFillMode fill_mode;
  INT32 count, cap;
  GpPointF *points;
  BYTE *types;
} GpPath;

typedef struct GpPathData {
  INT32 Count;
  GpPointF *Points;
  BYTE *Types;
} GpPathData;

typedef struct FlatContour {
  GpPointF *pts;
  INT32 count;
  BOOL closed;
} FlatContour;
typedef struct FlatPath {
  FlatContour *v;
  int n, cap;
  GpFillMode fill_mode;
} FlatPath;

static BOOL valid_fill_mode(INT32 m) { return m == FillModeAlternate || m == FillModeWinding; }

static BOOL path_reserve(GpPath *p, INT32 need) {
  if (need <= p->cap) return TRUE;
  INT32 nc = p->cap ? p->cap : 16;
  while (nc < need) {
    if (nc > 0x3FFFFFFF) return FALSE;
    nc *= 2;
  }
  GpPointF *np = mem_alloc((size_t)nc * sizeof(*np));
  BYTE *nt = mem_alloc((size_t)nc * sizeof(*nt));
  if (!np || !nt) { if (np) mem_free(np); if (nt) mem_free(nt); return FALSE; }
  if (p->count > 0) {
    memcpy(np, p->points, (size_t)p->count * sizeof(*np));
    memcpy(nt, p->types, (size_t)p->count * sizeof(*nt));
  }
  if (p->points) mem_free(p->points);
  if (p->types) mem_free(p->types);
  p->points = np; p->types = nt; p->cap = nc;
  return TRUE;
}
static GpPath *path_alloc(GpFillMode mode) {
  GpPath *p = mem_alloc(sizeof(*p));
  if (!p) return NULL;
  p->kind = 3;
  p->fill_mode = mode;
  return p;
}
static void path_free(GpPath *p) {
  if (!p) return;
  if (p->points) mem_free(p->points);
  if (p->types) mem_free(p->types);
  mem_free(p);
}
static BOOL path_push(GpPath *p, BYTE type, float x, float y) {
  if (!path_reserve(p, p->count + 1)) return FALSE;
  p->points[p->count].X = x; p->points[p->count].Y = y;
  p->types[p->count] = type;
  ++p->count;
  return TRUE;
}
static BOOL path_last_closed(const GpPath *p) {
  return p->count > 0 && (p->types[p->count - 1] & PathPointTypeCloseSubpath) != 0;
}
static BOOL path_last_is(const GpPath *p, float x, float y) {
  if (p->count <= 0) return FALSE;
  const GpPointF *q = &p->points[p->count - 1];
  return q->X == x && q->Y == y;
}
static BOOL path_ensure_point(GpPath *p, float x, float y) {
  if (p->count == 0) return path_push(p, PathPointTypeStart, x, y);
  if (path_last_closed(p)) return path_push(p, PathPointTypeStart, x, y);
  if (!path_last_is(p, x, y)) return path_push(p, PathPointTypeLine, x, y);
  return TRUE;
}
static BOOL path_append_bezier(GpPath *p, float x0, float y0, float c1x, float c1y, float c2x, float c2y, float x3, float y3, BOOL close) {
  if (!path_ensure_point(p, x0, y0)) return FALSE;
  if (!path_push(p, PathPointTypeBezier, c1x, c1y)) return FALSE;
  if (!path_push(p, PathPointTypeBezier, c2x, c2y)) return FALSE;
  if (!path_push(p, (BYTE)(PathPointTypeBezier | (close ? PathPointTypeCloseSubpath : 0)), x3, y3)) return FALSE;
  return TRUE;
}

EXPORT GpStatus WINAPI GdipCreatePath(GpFillMode fill, GpPath **path) {
  if (!path) return GP_INVALID_PARAMETER;
  GpStatus st = check_initialized(); if (st != GP_OK) return st;
  if (!valid_fill_mode((INT32)fill)) { *path = NULL; return GP_INVALID_PARAMETER; }
  GpPath *p = path_alloc(fill);
  if (!p) { *path = NULL; return GP_OUT_OF_MEMORY; }
  *path = p;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipCreatePath2(const GpPointF *points, const BYTE *types, INT32 count, GpFillMode fill, GpPath **path) {
  if (!path) return GP_INVALID_PARAMETER;
  GpStatus st = check_initialized(); if (st != GP_OK) return st;
  if (!points || !types) return GP_INVALID_PARAMETER;
  if (!valid_fill_mode((INT32)fill)) return GP_INVALID_PARAMETER;
  if (count <= 0) { *path = NULL; return GP_OUT_OF_MEMORY; }
  GpPath *p = path_alloc(fill);
  if (!p) { *path = NULL; return GP_OUT_OF_MEMORY; }
  INT32 i = 0;
  BOOL incomplete = FALSE;
  while (i < count) {
    const BYTE mask = types[i] & PathPointTypePathTypeMask;
    if (mask == PathPointTypeStart || mask == PathPointTypeLine) {
      if (!path_push(p, types[i], points[i].X, points[i].Y)) { path_free(p); *path = NULL; return GP_OUT_OF_MEMORY; }
      ++i;
    } else if (mask == PathPointTypeBezier) {
      if (i + 2 >= count || (types[i + 1] & PathPointTypePathTypeMask) != PathPointTypeBezier ||
          (types[i + 2] & PathPointTypePathTypeMask) != PathPointTypeBezier) {
        incomplete = TRUE;
        break;
      }
      for (int k = 0; k < 3; ++k) if (!path_push(p, types[i + k], points[i + k].X, points[i + k].Y)) { path_free(p); *path = NULL; return GP_OUT_OF_MEMORY; }
      i += 3;
    } else {
      incomplete = TRUE;
      break;
    }
  }
  if (incomplete) p->count = 0;
  *path = p;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipCreatePath2I(const GpPoint *points, const BYTE *types, INT32 count, GpFillMode fill, GpPath **path) {
  if (!path) return GP_INVALID_PARAMETER;
  if (!points || !types) return GP_INVALID_PARAMETER;
  if (count <= 0) { *path = NULL; return GP_OUT_OF_MEMORY; }
  GpPointF *pf = mem_alloc((size_t)count * sizeof(*pf));
  if (!pf) { *path = NULL; return GP_OUT_OF_MEMORY; }
  for (INT32 i = 0; i < count; ++i) { pf[i].X = (REAL)points[i].X; pf[i].Y = (REAL)points[i].Y; }
  GpStatus st = GdipCreatePath2(pf, types, count, fill, path);
  mem_free(pf);
  return st;
}
EXPORT GpStatus WINAPI GdipDeletePath(GpPath *path) {
  if (!path || path->kind != 3) return GP_INVALID_PARAMETER;
  path_free(path);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipClonePath(GpPath *path, GpPath **clone) {
  if (!path || path->kind != 3 || !clone) return GP_INVALID_PARAMETER;
  GpStatus st = check_initialized(); if (st != GP_OK) return st;
  GpPath *p = path_alloc(path->fill_mode);
  if (!p) { *clone = NULL; return GP_OUT_OF_MEMORY; }
  if (path->count > 0) {
    if (!path_reserve(p, path->count)) { path_free(p); *clone = NULL; return GP_OUT_OF_MEMORY; }
    memcpy(p->points, path->points, (size_t)path->count * sizeof(*p->points));
    memcpy(p->types, path->types, (size_t)path->count * sizeof(*p->types));
    p->count = path->count;
  }
  *clone = p;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipResetPath(GpPath *path) {
  if (!path || path->kind != 3) return GP_INVALID_PARAMETER;
  path->count = 0;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetPointCount(GpPath *path, INT32 *count) {
  if (!path || path->kind != 3 || !count) return GP_INVALID_PARAMETER;
  *count = path->count;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetPathTypes(GpPath *path, BYTE *types, INT32 count) {
  if (!path || path->kind != 3 || !types || count < path->count) return GP_INVALID_PARAMETER;
  if (path->count > 0) memcpy(types, path->types, (size_t)path->count);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetPathPoints(GpPath *path, GpPointF *points, INT32 count) {
  if (!path || path->kind != 3 || !points || count < path->count) return GP_INVALID_PARAMETER;
  if (path->count > 0) memcpy(points, path->points, (size_t)path->count * sizeof(*points));
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetPathPointsI(GpPath *path, GpPoint *points, INT32 count) {
  if (!path || path->kind != 3 || !points || count < path->count) return GP_INVALID_PARAMETER;
  for (INT32 i = 0; i < path->count; ++i) { points[i].X = (INT32)path->points[i].X; points[i].Y = (INT32)path->points[i].Y; }
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetPathFillMode(GpPath *path, GpFillMode *fill) {
  if (!path || path->kind != 3 || !fill) return GP_INVALID_PARAMETER;
  *fill = path->fill_mode;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetPathFillMode(GpPath *path, GpFillMode fill) {
  if (!path || path->kind != 3 || !valid_fill_mode((INT32)fill)) return GP_INVALID_PARAMETER;
  path->fill_mode = fill;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetPathData(GpPath *path, GpPathData *data) {
  if (!path || path->kind != 3 || !data || !data->Points || !data->Types || data->Count < path->count) return GP_INVALID_PARAMETER;
  for (INT32 i = 0; i < path->count; ++i) { data->Points[i] = path->points[i]; data->Types[i] = path->types[i]; }
  data->Count = path->count;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipStartPathFigure(GpPath *path) {
  if (!path || path->kind != 3) return GP_INVALID_PARAMETER;
  if (path->count > 0) {
    const GpPointF last = path->points[path->count - 1];
    if (!path_push(path, PathPointTypeStart, last.X, last.Y)) return GP_OUT_OF_MEMORY;
  }
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipClosePathFigure(GpPath *path) {
  if (!path || path->kind != 3) return GP_INVALID_PARAMETER;
  if (path->count > 0) path->types[path->count - 1] |= PathPointTypeCloseSubpath;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipClosePathFigures(GpPath *path) {
  if (!path || path->kind != 3) return GP_INVALID_PARAMETER;
  for (INT32 i = 0; i < path->count; ++i) {
    if (path->types[i] & PathPointTypePathMarker) {
      if (i > 0) path->types[i - 1] |= PathPointTypeCloseSubpath;
    }
  }
  if (path->count > 0) path->types[path->count - 1] |= PathPointTypeCloseSubpath;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetPathMarker(GpPath *path) {
  if (!path || path->kind != 3) return GP_INVALID_PARAMETER;
  if (path->count > 0) path->types[path->count - 1] |= PathPointTypePathMarker;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipClearPathMarkers(GpPath *path) {
  if (!path || path->kind != 3) return GP_INVALID_PARAMETER;
  for (INT32 i = 0; i < path->count; ++i) path->types[i] &= (BYTE)~PathPointTypePathMarker;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipAddPathLine(GpPath *path, REAL x1, REAL y1, REAL x2, REAL y2) {
  if (!path || path->kind != 3) return GP_INVALID_PARAMETER;
  if (!path_ensure_point(path, x1, y1)) return GP_OUT_OF_MEMORY;
  if (!path_push(path, PathPointTypeLine, x2, y2)) return GP_OUT_OF_MEMORY;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipAddPathLineI(GpPath *path, INT32 x1, INT32 y1, INT32 x2, INT32 y2) {
  return GdipAddPathLine(path, (REAL)x1, (REAL)y1, (REAL)x2, (REAL)y2);
}
EXPORT GpStatus WINAPI GdipAddPathLine2(GpPath *path, const GpPointF *points, INT32 count) {
  if (!path || path->kind != 3 || !points || count <= 0) return GP_INVALID_PARAMETER;
  if (path->count == 0) {
    if (!path_push(path, PathPointTypeStart, points[0].X, points[0].Y)) return GP_OUT_OF_MEMORY;
  } else if (path_last_closed(path)) {
    if (!path_push(path, PathPointTypeStart, points[0].X, points[0].Y)) return GP_OUT_OF_MEMORY;
  } else {
    if (!path_push(path, PathPointTypeLine, points[0].X, points[0].Y)) return GP_OUT_OF_MEMORY;
  }
  for (INT32 i = 1; i < count; ++i) if (!path_push(path, PathPointTypeLine, points[i].X, points[i].Y)) return GP_OUT_OF_MEMORY;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipAddPathLine2I(GpPath *path, const GpPoint *points, INT32 count) {
  if (!points || count <= 0) return GP_INVALID_PARAMETER;
  GpPointF *pf = mem_alloc((size_t)count * sizeof(*pf));
  if (!pf) return GP_OUT_OF_MEMORY;
  for (INT32 i = 0; i < count; ++i) { pf[i].X = (REAL)points[i].X; pf[i].Y = (REAL)points[i].Y; }
  GpStatus st = GdipAddPathLine2(path, pf, count);
  mem_free(pf);
  return st;
}
EXPORT GpStatus WINAPI GdipAddPathArc(GpPath *path, REAL x, REAL y, REAL w, REAL h, REAL start, REAL sweep) {
  if (!path || path->kind != 3 || !(w > 0.0f) || !(h > 0.0f)) return GP_INVALID_PARAMETER;
  if (!(sweep >= -360.0f && sweep <= 360.0f)) {
    if (sweep > 360.0f) sweep = 360.0f;
    else if (sweep < -360.0f) sweep = -360.0f;
  }
  const float cx = x + w * 0.5f, cy = y + h * 0.5f, rx = w * 0.5f, ry = h * 0.5f;
  float s0, c0;
  mat_sincos_deg(start, &s0, &c0);
  const float px0 = cx + rx * c0, py0 = cy + ry * s0;
  if (path->count == 0) {
    if (!path_push(path, PathPointTypeStart, px0, py0)) return GP_OUT_OF_MEMORY;
  } else if (path_last_closed(path)) {
    if (!path_push(path, PathPointTypeStart, px0, py0)) return GP_OUT_OF_MEMORY;
  } else {
    if (!path_last_is(path, px0, py0)) {
      if (!path_push(path, PathPointTypeLine, px0, py0)) return GP_OUT_OF_MEMORY;
    }
  }
  if (sweep == 0.0f) return GP_OK;
  int segs = (int)gp_ceilf(gp_fabsf(sweep) / 90.0f);
  if (segs < 1) segs = 1;
  if (sweep < 0.0f) segs = -segs;
  const float dtheta = sweep / (float)segs;
  const float rad = dtheta * 0.01745329251994329577f;
  const float sh = gp_sinf_local(rad * 0.5f), ch = gp_cosf_local(rad * 0.5f);
  float k = gp_tanf_local(rad * 0.25f) * (4.0f / 3.0f);
  (void)sh; (void)ch;
  float a = start;
  for (int i = 0; i < (segs < 0 ? -segs : segs); ++i) {
    const float b = a + dtheta;
    float sa, ca, sb, cb;
    mat_sincos_deg(a, &sa, &ca);
    mat_sincos_deg(b, &sb, &cb);
    const float p0x = cx + rx * ca, p0y = cy + ry * sa;
    const float p3x = cx + rx * cb, p3y = cy + ry * sb;
    const float c1x = p0x - k * rx * sa, c1y = p0y + k * ry * ca;
    const float c2x = p3x + k * rx * sb, c2y = p3y - k * ry * cb;
    if (!path_append_bezier(path, p0x, p0y, c1x, c1y, c2x, c2y, p3x, p3y, FALSE)) return GP_OUT_OF_MEMORY;
    a = b;
  }
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipAddPathArcI(GpPath *path, INT32 x, INT32 y, INT32 w, INT32 h, REAL start, REAL sweep) {
  return GdipAddPathArc(path, (REAL)x, (REAL)y, (REAL)w, (REAL)h, start, sweep);
}
static GpStatus add_arc_closed(GpPath *path, REAL x, REAL y, REAL w, REAL h, REAL start, REAL sweep) {
  if (!path || path->kind != 3 || !(w > 0.0f) || !(h > 0.0f)) return GP_INVALID_PARAMETER;
  const float cx = x + w * 0.5f, cy = y + h * 0.5f, rx = w * 0.5f, ry = h * 0.5f;
  float s0, c0;
  mat_sincos_deg(start, &s0, &c0);
  const float px0 = cx + rx * c0, py0 = cy + ry * s0;
  if (path->count == 0 || path_last_closed(path)) {
    if (!path_push(path, PathPointTypeStart, px0, py0)) return GP_OUT_OF_MEMORY;
  } else if (!path_last_is(path, px0, py0)) {
    if (!path_push(path, PathPointTypeLine, px0, py0)) return GP_OUT_OF_MEMORY;
  }
  int segs = (int)gp_ceilf(gp_fabsf(sweep) / 90.0f);
  if (segs < 1) segs = 1;
  const float dtheta = sweep / (float)segs;
  const float rad = dtheta * 0.01745329251994329577f;
  float k = gp_tanf_local(rad * 0.25f) * (4.0f / 3.0f);
  if (dtheta < 0.0f) k = -k;
  float a = start;
  for (int i = 0; i < segs; ++i) {
    const float b = a + dtheta;
    float sa, ca, sb, cb;
    mat_sincos_deg(a, &sa, &ca);
    mat_sincos_deg(b, &sb, &cb);
    const float p0x = cx + rx * ca, p0y = cy + ry * sa;
    const float p3x = cx + rx * cb, p3y = cy + ry * sb;
    const float c1x = p0x - k * rx * sa, c1y = p0y + k * ry * ca;
    const float c2x = p3x + k * rx * sb, c2y = p3y - k * ry * cb;
    if (!path_append_bezier(path, p0x, p0y, c1x, c1y, c2x, c2y, p3x, p3y, i == segs - 1)) return GP_OUT_OF_MEMORY;
    a = b;
  }
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipAddPathEllipse(GpPath *path, REAL x, REAL y, REAL w, REAL h) {
  if (!path || path->kind != 3 || !(w > 0.0f) || !(h > 0.0f)) return GP_INVALID_PARAMETER;
  return add_arc_closed(path, x, y, w, h, 0.0f, 360.0f);
}
EXPORT GpStatus WINAPI GdipAddPathEllipseI(GpPath *path, INT32 x, INT32 y, INT32 w, INT32 h) {
  return GdipAddPathEllipse(path, (REAL)x, (REAL)y, (REAL)w, (REAL)h);
}
EXPORT GpStatus WINAPI GdipAddPathPie(GpPath *path, REAL x, REAL y, REAL w, REAL h, REAL start, REAL sweep) {
  if (!path || path->kind != 3 || !(w > 0.0f) || !(h > 0.0f)) return GP_INVALID_PARAMETER;
  const float cx = x + w * 0.5f, cy = y + h * 0.5f, rx = w * 0.5f, ry = h * 0.5f;
  float s0, c0;
  mat_sincos_deg(start, &s0, &c0);
  const float px0 = cx + rx * c0, py0 = cy + ry * s0;
  if (path->count == 0 || path_last_closed(path)) {
    if (!path_push(path, PathPointTypeStart, cx, cy)) return GP_OUT_OF_MEMORY;
  } else if (!path_last_is(path, cx, cy)) {
    if (!path_push(path, PathPointTypeLine, cx, cy)) return GP_OUT_OF_MEMORY;
  }
  if (!path_push(path, PathPointTypeLine, px0, py0)) return GP_OUT_OF_MEMORY;
  int segs = (int)gp_ceilf(gp_fabsf(sweep) / 90.0f);
  if (segs < 1) segs = 1;
  if (sweep < 0.0f) segs = -segs;
  const float dtheta = sweep / (float)segs;
  const float rad = dtheta * 0.01745329251994329577f;
  float k = gp_tanf_local(rad * 0.25f) * (4.0f / 3.0f);
  float a = start;
  for (int i = 0; i < (segs < 0 ? -segs : segs); ++i) {
    const float b = a + dtheta;
    float sa, ca, sb, cb;
    mat_sincos_deg(a, &sa, &ca);
    mat_sincos_deg(b, &sb, &cb);
    const float p0x = cx + rx * ca, p0y = cy + ry * sa;
    const float p3x = cx + rx * cb, p3y = cy + ry * sb;
    const float c1x = p0x - k * rx * sa, c1y = p0y + k * ry * ca;
    const float c2x = p3x + k * rx * sb, c2y = p3y - k * ry * cb;
    if (!path_append_bezier(path, p0x, p0y, c1x, c1y, c2x, c2y, p3x, p3y, i == (segs < 0 ? -segs : segs) - 1)) return GP_OUT_OF_MEMORY;
    a = b;
  }
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipAddPathPieI(GpPath *path, INT32 x, INT32 y, INT32 w, INT32 h, REAL start, REAL sweep) {
  return GdipAddPathPie(path, (REAL)x, (REAL)y, (REAL)w, (REAL)h, start, sweep);
}
EXPORT GpStatus WINAPI GdipAddPathBezier(GpPath *path, REAL x1, REAL y1, REAL x2, REAL y2, REAL x3, REAL y3, REAL x4, REAL y4) {
  if (!path || path->kind != 3) return GP_INVALID_PARAMETER;
  if (!path_append_bezier(path, x1, y1, x2, y2, x3, y3, x4, y4, FALSE)) return GP_OUT_OF_MEMORY;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipAddPathBezierI(GpPath *path, INT32 x1, INT32 y1, INT32 x2, INT32 y2, INT32 x3, INT32 y3, INT32 x4, INT32 y4) {
  return GdipAddPathBezier(path, (REAL)x1, (REAL)y1, (REAL)x2, (REAL)y2, (REAL)x3, (REAL)y3, (REAL)x4, (REAL)y4);
}
EXPORT GpStatus WINAPI GdipAddPathBeziers(GpPath *path, const GpPointF *points, INT32 count) {
  if (!path || path->kind != 3 || !points || count < 4 || (count - 1) % 3 != 0) return GP_INVALID_PARAMETER;
  if (path->count == 0) {
    if (!path_push(path, PathPointTypeStart, points[0].X, points[0].Y)) return GP_OUT_OF_MEMORY;
  } else if (!path_last_is(path, points[0].X, points[0].Y)) {
    if (path_last_closed(path)) {
      if (!path_push(path, PathPointTypeStart, points[0].X, points[0].Y)) return GP_OUT_OF_MEMORY;
    } else if (!path_push(path, PathPointTypeLine, points[0].X, points[0].Y)) return GP_OUT_OF_MEMORY;
  }
  for (INT32 i = 1; i + 2 < count; i += 3) {
    if (!path_push(path, PathPointTypeBezier, points[i].X, points[i].Y)) return GP_OUT_OF_MEMORY;
    if (!path_push(path, PathPointTypeBezier, points[i + 1].X, points[i + 1].Y)) return GP_OUT_OF_MEMORY;
    if (!path_push(path, PathPointTypeBezier, points[i + 2].X, points[i + 2].Y)) return GP_OUT_OF_MEMORY;
  }
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipAddPathBeziersI(GpPath *path, const GpPoint *points, INT32 count) {
  if (!points || count < 4) return GP_INVALID_PARAMETER;
  GpPointF *pf = mem_alloc((size_t)count * sizeof(*pf));
  if (!pf) return GP_OUT_OF_MEMORY;
  for (INT32 i = 0; i < count; ++i) { pf[i].X = (REAL)points[i].X; pf[i].Y = (REAL)points[i].Y; }
  GpStatus st = GdipAddPathBeziers(path, pf, count);
  mem_free(pf);
  return st;
}
EXPORT GpStatus WINAPI GdipAddPathRectangle(GpPath *path, REAL x, REAL y, REAL w, REAL h) {
  if (!path || path->kind != 3) return GP_INVALID_PARAMETER;
  if (!path_push(path, PathPointTypeStart, x, y)) return GP_OUT_OF_MEMORY;
  if (!path_push(path, PathPointTypeLine, x + w, y)) return GP_OUT_OF_MEMORY;
  if (!path_push(path, PathPointTypeLine, x + w, y + h)) return GP_OUT_OF_MEMORY;
  if (!path_push(path, (BYTE)(PathPointTypeLine | PathPointTypeCloseSubpath), x, y + h)) return GP_OUT_OF_MEMORY;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipAddPathRectangleI(GpPath *path, INT32 x, INT32 y, INT32 w, INT32 h) {
  return GdipAddPathRectangle(path, (REAL)x, (REAL)y, (REAL)w, (REAL)h);
}
EXPORT GpStatus WINAPI GdipAddPathRectangles(GpPath *path, const GpRectF *rects, INT32 count) {
  if (!path || path->kind != 3 || !rects || count <= 0) return GP_INVALID_PARAMETER;
  for (INT32 i = 0; i < count; ++i) {
    GpStatus st = GdipAddPathRectangle(path, rects[i].X, rects[i].Y, rects[i].Width, rects[i].Height);
    if (st != GP_OK) return st;
  }
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipAddPathRectanglesI(GpPath *path, const GpRect *rects, INT32 count) {
  if (!path || path->kind != 3 || !rects || count <= 0) return GP_INVALID_PARAMETER;
  for (INT32 i = 0; i < count; ++i) {
    GpStatus st = GdipAddPathRectangle(path, (REAL)rects[i].X, (REAL)rects[i].Y, (REAL)rects[i].Width, (REAL)rects[i].Height);
    if (st != GP_OK) return st;
  }
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipAddPathPolygon(GpPath *path, const GpPointF *points, INT32 count) {
  if (!path || path->kind != 3 || !points || count < 3) return GP_INVALID_PARAMETER;
  if (!path_push(path, PathPointTypeStart, points[0].X, points[0].Y)) return GP_OUT_OF_MEMORY;
  for (INT32 i = 1; i < count; ++i) {
    BYTE t = (BYTE)(PathPointTypeLine | (i == count - 1 ? PathPointTypeCloseSubpath : 0));
    if (!path_push(path, t, points[i].X, points[i].Y)) return GP_OUT_OF_MEMORY;
  }
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipAddPathPolygonI(GpPath *path, const GpPoint *points, INT32 count) {
  if (!points || count < 3) return GP_INVALID_PARAMETER;
  GpPointF *pf = mem_alloc((size_t)count * sizeof(*pf));
  if (!pf) return GP_OUT_OF_MEMORY;
  for (INT32 i = 0; i < count; ++i) { pf[i].X = (REAL)points[i].X; pf[i].Y = (REAL)points[i].Y; }
  GpStatus st = GdipAddPathPolygon(path, pf, count);
  mem_free(pf);
  return st;
}
/* Cardinal spline to cubic Beziers, matching GDI+'s tension convention. */
static void cardinal_tangent(const GpPointF *all, INT32 n, INT32 i, BOOL closed, float *tx, float *ty) {
  const GpPointF *p;
  if (closed) {
    const GpPointF *prev = &all[(i - 1 + n) % n];
    const GpPointF *next = &all[(i + 1) % n];
    *tx = (next->X - prev->X) * 0.5f; *ty = (next->Y - prev->Y) * 0.5f;
  } else if (i <= 0) {
    p = &all[1]; *tx = p->X - all[0].X; *ty = p->Y - all[0].Y;
  } else if (i >= n - 1) {
    p = &all[n - 2]; *tx = all[n - 1].X - p->X; *ty = all[n - 1].Y - p->Y;
  } else {
    *tx = (all[i + 1].X - all[i - 1].X) * 0.5f; *ty = (all[i + 1].Y - all[i - 1].Y) * 0.5f;
  }
  /* For GDI+ the tangent is (next - prev), without the half factor on interior points. */
  if (!closed && i > 0 && i < n - 1) { *tx *= 2.0f; *ty *= 2.0f; }
  else if (closed) { *tx *= 2.0f; *ty *= 2.0f; }
}
static GpStatus path_add_spline(GpPath *path, const GpPointF *points, INT32 count, INT32 offset, INT32 segments, REAL tension, BOOL closed, BOOL append_start) {
  if (!path || path->kind != 3 || !points) return GP_INVALID_PARAMETER;
  if (count <= 0 || offset < 0 || segments < 0 || offset > count) return GP_INVALID_PARAMETER;
  if (!closed && (segments < 1 || offset + segments >= count)) return GP_INVALID_PARAMETER;
  if (closed && count < 3) return GP_INVALID_PARAMETER;
  if (segments == 0) return GP_OK;
  const float scale = tension / 3.0f;
  GpPointF start = points[offset];
  if (append_start) {
    if (path->count == 0 || path_last_closed(path)) {
      if (!path_push(path, PathPointTypeStart, start.X, start.Y)) return GP_OUT_OF_MEMORY;
    } else if (!path_last_is(path, start.X, start.Y)) {
      if (!path_push(path, PathPointTypeLine, start.X, start.Y)) return GP_OUT_OF_MEMORY;
    }
  }
  for (INT32 s = 0; s < segments; ++s) {
    const INT32 i = offset + s;
    const INT32 j = closed ? (i + 1) % count : i + 1;
    float t0x, t0y, t1x, t1y;
    if (closed) {
      const GpPointF *pm = &points[(i - 1 + count) % count];
      const GpPointF *np = &points[(i + 1) % count];
      t0x = np->X - pm->X; t0y = np->Y - pm->Y;
      const GpPointF *jm = &points[(j - 1 + count) % count];
      const GpPointF *jn = &points[(j + 1) % count];
      t1x = jn->X - jm->X; t1y = jn->Y - jm->Y;
    } else {
      cardinal_tangent(points, count, i, FALSE, &t0x, &t0y);
      cardinal_tangent(points, count, j, FALSE, &t1x, &t1y);
    }
    const GpPointF *a = &points[i], *b = &points[j];
    const float c1x = a->X + t0x * scale, c1y = a->Y + t0y * scale;
    const float c2x = b->X - t1x * scale, c2y = b->Y - t1y * scale;
    const BOOL last = s == segments - 1;
    if (!path_append_bezier(path, a->X, a->Y, c1x, c1y, c2x, c2y, b->X, b->Y, closed && last)) return GP_OUT_OF_MEMORY;
  }
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipAddPathCurve(GpPath *path, const GpPointF *points, INT32 count) {
  if (!path || path->kind != 3 || !points || count < 2) return GP_INVALID_PARAMETER;
  return path_add_spline(path, points, count, 0, count - 1, 0.5f, FALSE, TRUE);
}
EXPORT GpStatus WINAPI GdipAddPathCurve2(GpPath *path, const GpPointF *points, INT32 count, REAL tension) {
  if (!path || path->kind != 3 || !points || count < 2) return GP_INVALID_PARAMETER;
  return path_add_spline(path, points, count, 0, count - 1, tension, FALSE, TRUE);
}
EXPORT GpStatus WINAPI GdipAddPathCurve3(GpPath *path, const GpPointF *points, INT32 count, INT32 offset, INT32 segments, REAL tension) {
  if (!path || path->kind != 3 || !points || count < 2) return GP_INVALID_PARAMETER;
  if (offset < 0 || segments < 1 || offset + segments >= count) return GP_INVALID_PARAMETER;
  return path_add_spline(path, points, count, offset, segments, tension, FALSE, TRUE);
}
EXPORT GpStatus WINAPI GdipAddPathClosedCurve(GpPath *path, const GpPointF *points, INT32 count) {
  if (!path || path->kind != 3 || !points || count < 3) return GP_INVALID_PARAMETER;
  return path_add_spline(path, points, count, 0, count, 0.5f, TRUE, TRUE);
}
EXPORT GpStatus WINAPI GdipAddPathClosedCurve2(GpPath *path, const GpPointF *points, INT32 count, REAL tension) {
  if (!path || path->kind != 3 || !points || count < 3) return GP_INVALID_PARAMETER;
  return path_add_spline(path, points, count, 0, count, tension, TRUE, TRUE);
}
EXPORT GpStatus WINAPI GdipAddPathCurveI(GpPath *path, const GpPoint *points, INT32 count) {
  if (!points || count < 2) return GP_INVALID_PARAMETER;
  GpPointF *pf = mem_alloc((size_t)count * sizeof(*pf));
  if (!pf) return GP_OUT_OF_MEMORY;
  for (INT32 i = 0; i < count; ++i) { pf[i].X = (REAL)points[i].X; pf[i].Y = (REAL)points[i].Y; }
  GpStatus st = GdipAddPathCurve(path, pf, count);
  mem_free(pf); return st;
}
EXPORT GpStatus WINAPI GdipAddPathCurve2I(GpPath *path, const GpPoint *points, INT32 count, REAL tension) {
  if (!points || count < 2) return GP_INVALID_PARAMETER;
  GpPointF *pf = mem_alloc((size_t)count * sizeof(*pf));
  if (!pf) return GP_OUT_OF_MEMORY;
  for (INT32 i = 0; i < count; ++i) { pf[i].X = (REAL)points[i].X; pf[i].Y = (REAL)points[i].Y; }
  GpStatus st = GdipAddPathCurve2(path, pf, count, tension);
  mem_free(pf); return st;
}
EXPORT GpStatus WINAPI GdipAddPathCurve3I(GpPath *path, const GpPoint *points, INT32 count, INT32 offset, INT32 segments, REAL tension) {
  if (!points || count < 2) return GP_INVALID_PARAMETER;
  GpPointF *pf = mem_alloc((size_t)count * sizeof(*pf));
  if (!pf) return GP_OUT_OF_MEMORY;
  for (INT32 i = 0; i < count; ++i) { pf[i].X = (REAL)points[i].X; pf[i].Y = (REAL)points[i].Y; }
  GpStatus st = GdipAddPathCurve3(path, pf, count, offset, segments, tension);
  mem_free(pf); return st;
}
EXPORT GpStatus WINAPI GdipAddPathClosedCurveI(GpPath *path, const GpPoint *points, INT32 count) {
  if (!points || count < 3) return GP_INVALID_PARAMETER;
  GpPointF *pf = mem_alloc((size_t)count * sizeof(*pf));
  if (!pf) return GP_OUT_OF_MEMORY;
  for (INT32 i = 0; i < count; ++i) { pf[i].X = (REAL)points[i].X; pf[i].Y = (REAL)points[i].Y; }
  GpStatus st = GdipAddPathClosedCurve(path, pf, count);
  mem_free(pf); return st;
}
EXPORT GpStatus WINAPI GdipAddPathClosedCurve2I(GpPath *path, const GpPoint *points, INT32 count, REAL tension) {
  if (!points || count < 3) return GP_INVALID_PARAMETER;
  GpPointF *pf = mem_alloc((size_t)count * sizeof(*pf));
  if (!pf) return GP_OUT_OF_MEMORY;
  for (INT32 i = 0; i < count; ++i) { pf[i].X = (REAL)points[i].X; pf[i].Y = (REAL)points[i].Y; }
  GpStatus st = GdipAddPathClosedCurve2(path, pf, count, tension);
  mem_free(pf); return st;
}
EXPORT GpStatus WINAPI GdipAddPathPath(GpPath *path, const GpPath *adding, BOOL connect) {
  if (!path || path->kind != 3 || !adding || adding->kind != 3) return GP_INVALID_PARAMETER;
  if (adding->count <= 0) return GP_OK;
  if (connect && path->count > 0 && !path_last_closed(path)) {
    if (!path_last_is(path, adding->points[0].X, adding->points[0].Y))
      if (!path_push(path, PathPointTypeLine, adding->points[0].X, adding->points[0].Y)) return GP_OUT_OF_MEMORY;
    for (INT32 i = 1; i < adding->count; ++i)
      if (!path_push(path, adding->types[i], adding->points[i].X, adding->points[i].Y)) return GP_OUT_OF_MEMORY;
    return GP_OK;
  }
  for (INT32 i = 0; i < adding->count; ++i)
    if (!path_push(path, adding->types[i], adding->points[i].X, adding->points[i].Y)) return GP_OUT_OF_MEMORY;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetPathLastPoint(GpPath *path, GpPointF *last) {
  if (!path || path->kind != 3 || !last) return GP_INVALID_PARAMETER;
  if (path->count > 0) *last = path->points[path->count - 1];
  else { last->X = 0.0f; last->Y = 0.0f; }
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipTransformPath(GpPath *path, GpMatrix *matrix) {
  if (!path || path->kind != 3) return GP_INVALID_PARAMETER;
  if (!matrix) return GP_INVALID_PARAMETER;
  for (INT32 i = 0; i < path->count; ++i) {
    float x, y;
    mat_apply(matrix, path->points[i].X, path->points[i].Y, &x, &y);
    path->points[i].X = x; path->points[i].Y = y;
  }
  return GP_OK;
}

/* ---- flattening ---- */
static void flat_free(FlatPath *fp) {
  if (!fp) return;
  for (int i = 0; i < fp->n; ++i) if (fp->v[i].pts) mem_free(fp->v[i].pts);
  if (fp->v) mem_free(fp->v);
  memset(fp, 0, sizeof(*fp));
}
static BOOL flat_new_contour(FlatPath *fp, BOOL closed) {
  if (fp->n >= fp->cap) {
    const int nc = fp->cap ? fp->cap * 2 : 8;
    FlatContour *nv = mem_grow(fp->v, (size_t)nc * sizeof(*nv));
    if (!nv) return FALSE;
    fp->v = nv; fp->cap = nc;
  }
  memset(&fp->v[fp->n], 0, sizeof(fp->v[fp->n]));
  fp->v[fp->n].closed = closed;
  ++fp->n;
  return TRUE;
}
static BOOL flat_contour_push(FlatContour *c, float x, float y) {
  GpPointF *np = mem_grow(c->pts, (size_t)(c->count + 1) * sizeof(*np));
  if (!np) return FALSE;
  c->pts = np;
  c->pts[c->count].X = x; c->pts[c->count].Y = y;
  ++c->count;
  return TRUE;
}
static void cubic_point(const GpPointF *p0, const GpPointF *p1, const GpPointF *p2, const GpPointF *p3, float t, float *x, float *y) {
  const float u = 1.0f - t;
  const float b0 = u * u * u, b1 = 3.0f * u * u * t, b2 = 3.0f * u * t * t, b3 = t * t * t;
  *x = b0 * p0->X + b1 * p1->X + b2 * p2->X + b3 * p3->X;
  *y = b0 * p0->Y + b1 * p1->Y + b2 * p2->Y + b3 * p3->Y;
}
static BOOL path_flatten(const GpPath *path, FlatPath *fp) {
  memset(fp, 0, sizeof(*fp));
  if (!path || path->kind != 3) return FALSE;
  fp->fill_mode = path->fill_mode;
  FlatContour *cur = NULL;
  for (INT32 i = 0; i < path->count; ++i) {
    const BYTE t = path->types[i];
    const BYTE mask = t & PathPointTypePathTypeMask;
    if (mask == PathPointTypeStart) {
      if (cur && cur->count == 0) { --fp->n; cur = NULL; }
      if (!flat_new_contour(fp, FALSE)) return FALSE;
      cur = &fp->v[fp->n - 1];
      if (!flat_contour_push(cur, path->points[i].X, path->points[i].Y)) return FALSE;
      if (t & PathPointTypeCloseSubpath) cur->closed = TRUE;
    } else if (mask == PathPointTypeLine) {
      if (!cur) { if (!flat_new_contour(fp, FALSE)) return FALSE; cur = &fp->v[fp->n - 1]; }
      if (path->count > 0 && i > 0) {
        /* ensure we have a start point if data began with a Line */
        if (cur->count == 0 && !flat_contour_push(cur, path->points[i - 1].X, path->points[i - 1].Y)) return FALSE;
      }
      if (!flat_contour_push(cur, path->points[i].X, path->points[i].Y)) return FALSE;
      if (t & PathPointTypeCloseSubpath) cur->closed = TRUE;
    } else if (mask == PathPointTypeBezier) {
      if (i + 2 >= path->count) break;
      if (!cur) { if (!flat_new_contour(fp, FALSE)) return FALSE; cur = &fp->v[fp->n - 1]; }
      if (cur->count == 0) {
        if (i > 0) { if (!flat_contour_push(cur, path->points[i - 1].X, path->points[i - 1].Y)) return FALSE; }
        else { if (!flat_contour_push(cur, path->points[i].X, path->points[i].Y)) return FALSE; }
      }
      const GpPointF p0 = cur->pts[cur->count - 1];
      const GpPointF p1 = path->points[i], p2 = path->points[i + 1], p3 = path->points[i + 2];
      const float dx1 = p1.X - p0.X, dy1 = p1.Y - p0.Y;
      const float dx2 = p2.X - p1.X, dy2 = p2.Y - p1.Y;
      const float dx3 = p3.X - p2.X, dy3 = p3.Y - p2.Y;
      const float len = gp_sqrtf(dx1 * dx1 + dy1 * dy1) + gp_sqrtf(dx2 * dx2 + dy2 * dy2) + gp_sqrtf(dx3 * dx3 + dy3 * dy3);
      int n = (int)(gp_sqrtf(len) * 1.5f) + 4;
      if (n < 8) n = 8;
      if (n > 96) n = 96;
      for (int k = 1; k <= n; ++k) {
        float x, y;
        cubic_point(&p0, &p1, &p2, &p3, (float)k / (float)n, &x, &y);
        if (!flat_contour_push(cur, x, y)) return FALSE;
      }
      const BYTE t3 = path->types[i + 2];
      if (t3 & PathPointTypeCloseSubpath) cur->closed = TRUE;
      if (t3 & PathPointTypePathMarker) cur = NULL;
      i += 2;
      continue;
    }
    if (t & PathPointTypePathMarker) {
      if (cur && (t & PathPointTypeCloseSubpath)) cur->closed = TRUE;
      cur = NULL;
    }
  }
  for (int c = 0; c < fp->n; ++c) if (fp->v[c].count == 0) { /* drop empty */ }
  return TRUE;
}
static int contour_crossings(const FlatContour *c, float x, float y) {
  int wn = 0;
  for (INT32 i = 0; i < c->count; ++i) {
    const GpPointF *a = &c->pts[i];
    const GpPointF *b = &c->pts[(i + 1) % c->count];
    if (a->Y <= y) {
      if (b->Y > y) {
        const float is_left = (b->X - a->X) * (y - a->Y) - (x - a->X) * (b->Y - a->Y);
        if (is_left > 0.0f) ++wn;
      }
    } else if (b->Y <= y) {
      const float is_left = (b->X - a->X) * (y - a->Y) - (x - a->X) * (b->Y - a->Y);
      if (is_left < 0.0f) --wn;
    }
  }
  return wn;
}
static BOOL flat_contains(const FlatPath *fp, float x, float y) {
  int total = 0;
  for (int i = 0; i < fp->n; ++i) {
    if (fp->v[i].count < 3) continue;
    total += contour_crossings(&fp->v[i], x, y);
  }
  if (fp->fill_mode == FillModeWinding) return total != 0;
  return (total & 1) != 0;
}

/* ---- path bounds and helpers ---- */
static void flat_bounds(const FlatPath *fp, GpRectF *r) {
  float x0 = 1.0e30f, y0 = 1.0e30f, x1 = -1.0e30f, y1 = -1.0e30f;
  BOOL any = FALSE;
  for (int i = 0; i < fp->n; ++i) {
    for (INT32 k = 0; k < fp->v[i].count; ++k) {
      const GpPointF *p = &fp->v[i].pts[k];
      if (p->X < x0) x0 = p->X;
      if (p->Y < y0) y0 = p->Y;
      if (p->X > x1) x1 = p->X;
      if (p->Y > y1) y1 = p->Y;
      any = TRUE;
    }
  }
  if (!any) { r->X = r->Y = r->Width = r->Height = 0.0f; return; }
  r->X = x0; r->Y = y0; r->Width = x1 - x0; r->Height = y1 - y0;
}
static GpStatus path_world_bounds(GpPath *path, GpRectF *rect, const GpMatrix *matrix, const GpPen *pen) {
  if (!path || path->kind != 3 || !rect) return GP_INVALID_PARAMETER;
  FlatPath fp;
  if (!path_flatten(path, &fp)) return GP_OUT_OF_MEMORY;
  if (matrix) {
    for (int i = 0; i < fp.n; ++i) for (INT32 k = 0; k < fp.v[i].count; ++k) {
      float x, y;
      mat_apply(matrix, fp.v[i].pts[k].X, fp.v[i].pts[k].Y, &x, &y);
      fp.v[i].pts[k].X = x; fp.v[i].pts[k].Y = y;
    }
  }
  flat_bounds(&fp, rect);
  flat_free(&fp);
  if (pen) {
    REAL w = pen->width;
    switch (pen->unit) {
      case UnitPoint: w *= 96.0f / 72.0f; break;
      case UnitInch: w *= 96.0f; break;
      case UnitDocument: w *= 96.0f / 300.0f; break;
      case UnitMillimeter: w *= 96.0f / 25.4f; break;
      default: break;
    }
    const float e = w * 0.5f;
    rect->X -= e; rect->Y -= e; rect->Width += 2.0f * e; rect->Height += 2.0f * e;
  }
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetPathWorldBounds(GpPath *path, GpRectF *rect, const GpMatrix *matrix, const GpPen *pen) {
  return path_world_bounds(path, rect, matrix, pen);
}
EXPORT GpStatus WINAPI GdipGetPathWorldBoundsI(GpPath *path, GpRect *rect, const GpMatrix *matrix, const GpPen *pen) {
  if (!rect) return GP_INVALID_PARAMETER;
  GpRectF r;
  GpStatus st = path_world_bounds(path, &r, matrix, pen);
  if (st != GP_OK) return st;
  rect->X = (INT32)r.X; rect->Y = (INT32)r.Y; rect->Width = (INT32)r.Width; rect->Height = (INT32)r.Height;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetPathBounds(GpPath *path, GpRectF *rect) {
  return path_world_bounds(path, rect, NULL, NULL);
}
EXPORT GpStatus WINAPI GdipGetPathBoundsI(GpPath *path, GpRect *rect) {
  return GdipGetPathWorldBoundsI(path, rect, NULL, NULL);
}
EXPORT GpStatus WINAPI GdipFlattenPath(GpPath *path, GpMatrix *matrix, REAL flatness) {
  (void)flatness;
  if (!path || path->kind != 3) return GP_INVALID_PARAMETER;
  if (matrix) { GpStatus st = GdipTransformPath(path, matrix); if (st != GP_OK) return st; }
  FlatPath fp;
  if (!path_flatten(path, &fp)) return GP_OUT_OF_MEMORY;
  GpPath *out = path_alloc(path->fill_mode);
  if (!out) { flat_free(&fp); return GP_OUT_OF_MEMORY; }
  for (int c = 0; c < fp.n; ++c) {
    const FlatContour *fc = &fp.v[c];
    if (fc->count <= 0) continue;
    if (!path_push(out, PathPointTypeStart, fc->pts[0].X, fc->pts[0].Y)) { path_free(out); flat_free(&fp); return GP_OUT_OF_MEMORY; }
    for (INT32 k = 1; k < fc->count; ++k) {
      BYTE t = (BYTE)(PathPointTypeLine | ((fc->closed && k == fc->count - 1) ? PathPointTypeCloseSubpath : 0));
      if (!path_push(out, t, fc->pts[k].X, fc->pts[k].Y)) { path_free(out); flat_free(&fp); return GP_OUT_OF_MEMORY; }
    }
  }
  flat_free(&fp);
  if (out->points) mem_free(path->points);
  if (out->types) mem_free(path->types);
  path->points = out->points; path->types = out->types; path->count = out->count; path->cap = out->cap;
  mem_free(out);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipReversePath(GpPath *path) {
  if (!path || path->kind != 3) return GP_INVALID_PARAMETER;
  if (path->count <= 1) return GP_OK;
  GpPath *out = path_alloc(path->fill_mode);
  if (!out) return GP_OUT_OF_MEMORY;
  /* Split raw points into subpaths and reverse each one, reversing cubic controls too. */
  INT32 i = 0;
  while (i < path->count) {
    INT32 start = i, end = i + 1;
    while (end < path->count && (path->types[end] & PathPointTypePathTypeMask) != PathPointTypeStart) ++end;
    /* Parse the subpath into a small raw segment list. */
    INT32 n = end - start;
    GpPointF *pts = mem_alloc((size_t)n * sizeof(*pts));
    BYTE *types = mem_alloc((size_t)n);
    if (!pts || !types) { if (pts) mem_free(pts); if (types) mem_free(types); path_free(out); return GP_OUT_OF_MEMORY; }
    memcpy(pts, &path->points[start], (size_t)n * sizeof(*pts));
    memcpy(types, &path->types[start], (size_t)n);
    const BOOL closed = (types[n - 1] & PathPointTypeCloseSubpath) != 0;
    /* Build reversed point list: walk backwards; cubic group of 3 points reverses c2,c1,end. */
    GpPath *seg = path_alloc(path->fill_mode);
    if (!seg) { mem_free(pts); mem_free(types); path_free(out); return GP_OUT_OF_MEMORY; }
    /* Record segment boundaries in reverse. */
    INT32 k = n - 1;
    /* last point becomes the new Start; drop the close flag from the old last point handling below */
    BYTE lastt = types[n - 1] & (BYTE)~PathPointTypeCloseSubpath;
    if (!path_push(seg, PathPointTypeStart, pts[n - 1].X, pts[n - 1].Y)) { path_free(seg); mem_free(pts); mem_free(types); path_free(out); return GP_OUT_OF_MEMORY; }
    /* determine if last segment is a cubic: the three points ending at n-1 have Bezier types */
    k = n - 1;
    while (k > 0) {
      const BYTE m = types[k] & PathPointTypePathTypeMask;
      if (m == PathPointTypeBezier && k >= 3 &&
          (types[k - 1] & PathPointTypePathTypeMask) == PathPointTypeBezier &&
          (types[k - 2] & PathPointTypePathTypeMask) == PathPointTypeBezier) {
        /* cubic from point k-3 to k, controls k-2,k-1; reversed: controls k-1,k-2, end k-3 */
        const INT32 e = k - 3;
        if (!path_push(seg, PathPointTypeBezier, pts[k - 1].X, pts[k - 1].Y) ||
            !path_push(seg, PathPointTypeBezier, pts[k - 2].X, pts[k - 2].Y) ||
            !path_push(seg, (BYTE)(PathPointTypeBezier | ((e == 0 && closed) ? PathPointTypeCloseSubpath : 0)), pts[e].X, pts[e].Y)) {
          path_free(seg); mem_free(pts); mem_free(types); path_free(out); return GP_OUT_OF_MEMORY;
        }
        k = e;
      } else {
        const INT32 e = k - 1;
        if (!path_push(seg, (BYTE)(PathPointTypeLine | ((e == 0 && closed) ? PathPointTypeCloseSubpath : 0)), pts[e].X, pts[e].Y)) {
          path_free(seg); mem_free(pts); mem_free(types); path_free(out); return GP_OUT_OF_MEMORY;
        }
        k = e;
      }
    }
    (void)lastt;
    for (INT32 q = 0; q < seg->count; ++q)
      if (!path_push(out, seg->types[q], seg->points[q].X, seg->points[q].Y)) { path_free(seg); mem_free(pts); mem_free(types); path_free(out); return GP_OUT_OF_MEMORY; }
    path_free(seg);
    mem_free(pts); mem_free(types);
    i = end;
  }
  if (out->points) mem_free(path->points);
  if (out->types) mem_free(path->types);
  path->points = out->points; path->types = out->types; path->count = out->count; path->cap = out->cap;
  mem_free(out);
  return GP_OK;
}

/* ---- path iterator ---- */
typedef struct GpPathIterator {
  GpPath *path;
  BOOL valid;
  INT32 subpath_pos, marker_pos, type_pos, scan_pos;
} GpPathIterator;

static void path_iter_reset(GpPathIterator *it) {
  it->subpath_pos = 0; it->marker_pos = 0; it->type_pos = 0; it->scan_pos = 0; it->valid = TRUE;
}
EXPORT GpStatus WINAPI GdipCreatePathIter(GpPathIterator **iter, GpPath *path) {
  if (!iter) return GP_INVALID_PARAMETER;
  GpStatus st = check_initialized(); if (st != GP_OK) return st;
  GpPathIterator *it = mem_alloc(sizeof(*it));
  if (!it) { *iter = NULL; return GP_OUT_OF_MEMORY; }
  it->path = path;
  path_iter_reset(it);
  *iter = it;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipDeletePathIter(GpPathIterator *iter) {
  if (!iter) return GP_INVALID_PARAMETER;
  mem_free(iter);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipPathIterGetCount(GpPathIterator *iter, INT32 *count) {
  if (!iter || !count) return GP_INVALID_PARAMETER;
  *count = iter->path && iter->path->kind == 3 ? iter->path->count : 0;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipPathIterHasCurve(GpPathIterator *iter, BOOL *has) {
  if (!iter || !has) return GP_INVALID_PARAMETER;
  BOOL h = FALSE;
  if (iter->path && iter->path->kind == 3)
    for (INT32 i = 0; i < iter->path->count; ++i)
      if ((iter->path->types[i] & PathPointTypePathTypeMask) == PathPointTypeBezier) { h = TRUE; break; }
  *has = h;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipPathIterGetSubpathCount(GpPathIterator *iter, INT32 *count) {
  if (!iter || !count) return GP_INVALID_PARAMETER;
  INT32 n = 0;
  if (iter->path && iter->path->kind == 3)
    for (INT32 i = 0; i < iter->path->count; ++i)
      if ((iter->path->types[i] & PathPointTypePathTypeMask) == PathPointTypeStart) ++n;
  *count = n;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipPathIterIsValid(GpPathIterator *iter, BOOL *valid) {
  if (!iter || !valid) return GP_INVALID_PARAMETER;
  *valid = iter->valid;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipPathIterRewind(GpPathIterator *iter) {
  if (!iter) return GP_INVALID_PARAMETER;
  path_iter_reset(iter);
  return GP_OK;
}
static BOOL path_find_subpath(GpPath *p, INT32 pos, INT32 *start, INT32 *end, BOOL *closed) {
  if (!p || pos < 0 || pos >= p->count) return FALSE;
  /* find next Start at or after pos */
  while (pos < p->count && (p->types[pos] & PathPointTypePathTypeMask) != PathPointTypeStart) ++pos;
  if (pos >= p->count) return FALSE;
  INT32 s = pos;
  INT32 e = s;
  while (e + 1 < p->count) {
    if ((p->types[e + 1] & PathPointTypePathTypeMask) == PathPointTypeStart) break;
    if (p->types[e] & PathPointTypePathMarker) break;
    ++e;
  }
  *start = s; *end = e;
  *closed = (p->types[e] & PathPointTypeCloseSubpath) != 0;
  return TRUE;
}
EXPORT GpStatus WINAPI GdipPathIterNextSubpath(GpPathIterator *iter, INT32 *result, INT32 *start, INT32 *end, BOOL *closed) {
  if (!iter || !result) return GP_INVALID_PARAMETER;
  *result = 0;
  if (!iter->path || iter->path->kind != 3) return GP_OK;
  INT32 s, e; BOOL c;
  if (!path_find_subpath(iter->path, iter->subpath_pos, &s, &e, &c)) {
    if (start) *start = 0; if (end) *end = 0; if (closed) *closed = TRUE;
    return GP_OK;
  }
  if (start) *start = s; if (end) *end = e; if (closed) *closed = c;
  *result = e - s + 1;
  iter->subpath_pos = e + 1;
  iter->scan_pos = s;
  iter->type_pos = s;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipPathIterNextSubpathPath(GpPathIterator *iter, INT32 *result, GpPath *retpath, BOOL *closed) {
  if (!iter || !result || !retpath || !closed) return GP_INVALID_PARAMETER;
  *result = 0;
  if (!iter->path || iter->path->kind != 3) return GP_OK;
  INT32 s, e; BOOL c;
  if (!path_find_subpath(iter->path, iter->subpath_pos, &s, &e, &c)) return GP_OK;
  retpath->count = 0;
  for (INT32 i = s; i <= e; ++i) {
    BYTE t = iter->path->types[i];
    if (i == e && !c) t &= (BYTE)~PathPointTypeCloseSubpath;
    if (!path_push(retpath, t, iter->path->points[i].X, iter->path->points[i].Y)) return GP_OUT_OF_MEMORY;
  }
  *result = e - s + 1;
  *closed = c;
  iter->subpath_pos = e + 1;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipPathIterNextMarker(GpPathIterator *iter, INT32 *result, INT32 *start, INT32 *end) {
  if (!iter || !result) return GP_INVALID_PARAMETER;
  *result = 0;
  if (!iter->path || iter->path->kind != 3) return GP_OK;
  GpPath *p = iter->path;
  if (iter->marker_pos >= p->count) return GP_OK;
  INT32 s = iter->marker_pos;
  INT32 e = s;
  while (e < p->count) {
    if (e > s && (p->types[e] & PathPointTypePathTypeMask) == PathPointTypeStart) break;
    if (p->types[e] & PathPointTypePathMarker) { break; }
    ++e;
  }
  if (e >= p->count) e = p->count - 1;
  if (start) *start = s; if (end) *end = e;
  *result = e - s + 1;
  iter->marker_pos = e + 1;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipPathIterNextMarkerPath(GpPathIterator *iter, INT32 *result, GpPath *retpath) {
  if (!iter || !result || !retpath) return GP_INVALID_PARAMETER;
  INT32 s, e;
  if (GdipPathIterNextMarker(iter, result, &s, &e) != GP_OK) return GP_INVALID_PARAMETER;
  if (*result == 0) return GP_OK;
  retpath->count = 0;
  for (INT32 i = s; i <= e; ++i)
    if (!path_push(retpath, iter->path->types[i], iter->path->points[i].X, iter->path->points[i].Y)) return GP_OUT_OF_MEMORY;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipPathIterNextPathType(GpPathIterator *iter, INT32 *result, BYTE *type, INT32 *start, INT32 *end) {
  if (!iter || !result) return GP_INVALID_PARAMETER;
  *result = 0;
  if (!iter->path || iter->path->kind != 3) return GP_OK;
  GpPath *p = iter->path;
  if (iter->type_pos >= p->count) return GP_OK;
  /* Path types are runs of Line versus Bezier (the Start point belongs to the first Line run). */
  INT32 s = iter->type_pos;
  BYTE m = p->types[s] & PathPointTypePathTypeMask;
  if (m == PathPointTypeStart) m = PathPointTypeLine;
  INT32 e = s;
  while (e + 1 < p->count && (p->types[e + 1] & PathPointTypePathTypeMask) == PathPointTypeStart) ++e;
  if (e + 1 < p->count) {
    BYTE nextm = p->types[e + 1] & PathPointTypePathTypeMask;
    if (nextm == m) { /* walk a run of same type */ }
    while (e + 1 < p->count) {
      BYTE nm = p->types[e + 1] & PathPointTypePathTypeMask;
      if (nm != m) break;
      ++e;
    }
  }
  if (type) *type = m;
  if (start) *start = s; if (end) *end = e;
  *result = e - s + 1;
  iter->type_pos = e + 1;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipPathIterEnumerate(GpPathIterator *iter, INT32 *result, GpPointF *points, BYTE *types, INT32 count) {
  if (!iter || !result || !points || !types || count < 0) return GP_INVALID_PARAMETER;
  *result = 0;
  if (!iter->path || iter->path->kind != 3 || count == 0) return GP_OK;
  INT32 n = iter->path->count - iter->scan_pos;
  if (n > count) n = count;
  if (n < 0) n = 0;
  for (INT32 i = 0; i < n; ++i) {
    points[i] = iter->path->points[iter->scan_pos + i];
    types[i] = iter->path->types[iter->scan_pos + i];
  }
  *result = n;
  iter->scan_pos += n;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipPathIterCopyData(GpPathIterator *iter, INT32 *result, GpPointF *points, BYTE *types, INT32 start, INT32 end) {
  if (!iter || !result) return GP_INVALID_PARAMETER;
  *result = 0;
  if (!iter->path || iter->path->kind != 3) return GP_OK;
  INT32 n = end - start + 1;
  if (n <= 0 || start < 0 || end >= iter->path->count) return GP_INVALID_PARAMETER;
  if (points && types) {
    for (INT32 i = 0; i < n; ++i) {
      points[i] = iter->path->points[start + i];
      types[i] = iter->path->types[start + i];
    }
  }
  *result = n;
  return GP_OK;
}
