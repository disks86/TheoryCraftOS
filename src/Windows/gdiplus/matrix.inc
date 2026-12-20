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

/* gdiplus.dll: GpMatrix and the affine transform arithmetic. Included by gdiplus.c. */

enum { MatrixOrderPrepend = 0, MatrixOrderAppend = 1 };
enum { CoordinateSpaceWorld = 0, CoordinateSpacePage = 1, CoordinateSpaceDevice = 2 };
enum {
  PathPointTypeStart = 0x00,
  PathPointTypeLine = 0x01,
  PathPointTypeBezier = 0x03,
  PathPointTypeBezier3 = 0x03,
  PathPointTypePathTypeMask = 0x07,
  PathPointTypePathDashMode = 0x10,
  PathPointTypePathMarker = 0x20,
  PathPointTypeCloseSubpath = 0x80
};

/* GDI+ matrices use the row-vector form: x' = x*m0 + y*m2 + m4, y' = x*m1 + y*m3 + m5. */
typedef struct GpMatrix {
  REAL m[6];
} GpMatrix;

static void mat_identity(GpMatrix *m) {
  m->m[0] = 1.0f; m->m[1] = 0.0f; m->m[2] = 0.0f; m->m[3] = 1.0f; m->m[4] = 0.0f; m->m[5] = 0.0f;
}
static BOOL mat_invertible(const GpMatrix *m) {
  const float det = m->m[0] * m->m[3] - m->m[1] * m->m[2];
  return det != 0.0f && (det > 1.0e-30f || det < -1.0e-30f);
}
static void mat_apply(const GpMatrix *m, float x, float y, float *ox, float *oy) {
  *ox = x * m->m[0] + y * m->m[2] + m->m[4];
  *oy = x * m->m[1] + y * m->m[3] + m->m[5];
}
static void mat_apply_vec(const GpMatrix *m, float x, float y, float *ox, float *oy) {
  *ox = x * m->m[0] + y * m->m[2];
  *oy = x * m->m[1] + y * m->m[3];
}
/* out = a * b (point * a, then * b in the row-vector convention). out may alias a or b. */
static void mat_mul(const GpMatrix *a, const GpMatrix *b, GpMatrix *out) {
  GpMatrix r;
  r.m[0] = a->m[0] * b->m[0] + a->m[1] * b->m[2];
  r.m[1] = a->m[0] * b->m[1] + a->m[1] * b->m[3];
  r.m[2] = a->m[2] * b->m[0] + a->m[3] * b->m[2];
  r.m[3] = a->m[2] * b->m[1] + a->m[3] * b->m[3];
  r.m[4] = a->m[4] * b->m[0] + a->m[5] * b->m[2] + b->m[4];
  r.m[5] = a->m[4] * b->m[1] + a->m[5] * b->m[3] + b->m[5];
  *out = r;
}
static BOOL mat_inverse(const GpMatrix *m, GpMatrix *out) {
  const float det = m->m[0] * m->m[3] - m->m[1] * m->m[2];
  if (det == 0.0f || (det < 1.0e-30f && det > -1.0e-30f)) return FALSE;
  GpMatrix r;
  r.m[0] = m->m[3] / det;
  r.m[1] = -m->m[1] / det;
  r.m[2] = -m->m[2] / det;
  r.m[3] = m->m[0] / det;
  r.m[4] = (m->m[2] * m->m[5] - m->m[3] * m->m[4]) / det;
  r.m[5] = (m->m[1] * m->m[4] - m->m[0] * m->m[5]) / det;
  *out = r;
  return TRUE;
}
static BOOL mat_is_identity(const GpMatrix *m) {
  return m->m[0] == 1.0f && m->m[1] == 0.0f && m->m[2] == 0.0f && m->m[3] == 1.0f && m->m[4] == 0.0f && m->m[5] == 0.0f;
}
static float mat_absf(float x) { return x < 0.0f ? -x : x; }
/* Small float helpers (the DLL is linked without a C library or libm). */
static float gp_fabsf(float x) { return x < 0.0f ? -x : x; }
static float gp_floorf(float x) {
  if (x > 1.0e9f || x < -1.0e9f) return x;
  int i = (int)x;
  if ((float)i > x) --i;
  return (float)i;
}
static float gp_ceilf(float x) {
  if (x > 1.0e9f || x < -1.0e9f) return x;
  int i = (int)x;
  if ((float)i < x) ++i;
  return (float)i;
}
/* Sine and cosine without libm, with range reduction to [-pi, pi]. */
static void mat_sincos_deg(float degrees, float *s, float *c) {
  const float pi = 3.14159265358979323846f;
  float x = degrees * (pi / 180.0f);
  while (x > pi) x -= 2.0f * pi;
  while (x < -pi) x += 2.0f * pi;
  const float x2 = x * x;
  float sv = x, cv = 1.0f, term = x;
  for (int i = 1; i <= 9; ++i) {
    term *= -x2 / (float)((2 * i) * (2 * i + 1));
    sv += term;
  }
  term = 1.0f;
  for (int i = 1; i <= 9; ++i) {
    term *= -x2 / (float)((2 * i - 1) * (2 * i));
    cv += term;
  }
  *s = sv; *c = cv;
}
static float gp_sqrtf(float x) {
  if (!(x > 0.0f)) return 0.0f;
  float r = x;
  for (int i = 0; i < 24; ++i) r = 0.5f * (r + x / r);
  return r;
}
static float gp_sinf_local(float rad) {
  float s, c;
  mat_sincos_deg(rad * 57.2957795130823208768f, &s, &c);
  return s;
}
static float gp_cosf_local(float rad) {
  float s, c;
  mat_sincos_deg(rad * 57.2957795130823208768f, &s, &c);
  return c;
}
static float gp_tanf_local(float rad) {
  float s, c;
  mat_sincos_deg(rad * 57.2957795130823208768f, &s, &c);
  return c != 0.0f ? s / c : 0.0f;
}
static BOOL valid_order(INT32 order) { return order == MatrixOrderPrepend || order == MatrixOrderAppend; }

/* Apply a basic transform to a matrix in GDI+ order (Prepend is the new transform on the left). */
static void mat_combine(GpMatrix *m, const GpMatrix *t, INT32 order) {
  GpMatrix r;
  if (order == MatrixOrderPrepend) mat_mul(t, m, &r);
  else mat_mul(m, t, &r);
  *m = r;
}
static void mat_translate(GpMatrix *m, REAL x, REAL y, INT32 order) {
  GpMatrix t; mat_identity(&t); t.m[4] = x; t.m[5] = y;
  mat_combine(m, &t, order);
}
static void mat_scale(GpMatrix *m, REAL x, REAL y, INT32 order) {
  GpMatrix t; mat_identity(&t); t.m[0] = x; t.m[3] = y;
  mat_combine(m, &t, order);
}
static void mat_rotate(GpMatrix *m, REAL angle, INT32 order) {
  float s, c;
  mat_sincos_deg(angle, &s, &c);
  GpMatrix t; mat_identity(&t);
  t.m[0] = c; t.m[1] = s; t.m[2] = -s; t.m[3] = c;
  mat_combine(m, &t, order);
}
static void mat_shear(GpMatrix *m, REAL x, REAL y, INT32 order) {
  GpMatrix t; mat_identity(&t); t.m[2] = x; t.m[1] = y;
  mat_combine(m, &t, order);
}

EXPORT GpStatus WINAPI GdipCreateMatrix(GpMatrix **matrix) {
  if (!matrix) return GP_INVALID_PARAMETER;
  GpStatus st = check_initialized(); if (st != GP_OK) return st;
  GpMatrix *m = mem_alloc(sizeof(*m));
  if (!m) { *matrix = NULL; return GP_OUT_OF_MEMORY; }
  mat_identity(m);
  *matrix = m;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipCreateMatrix2(REAL m11, REAL m12, REAL m21, REAL m22, REAL dx, REAL dy, GpMatrix **matrix) {
  if (!matrix) return GP_INVALID_PARAMETER;
  GpStatus st = check_initialized(); if (st != GP_OK) return st;
  GpMatrix *m = mem_alloc(sizeof(*m));
  if (!m) { *matrix = NULL; return GP_OUT_OF_MEMORY; }
  m->m[0] = m11; m->m[1] = m12; m->m[2] = m21; m->m[3] = m22; m->m[4] = dx; m->m[5] = dy;
  *matrix = m;
  return GP_OK;
}
/* A matrix that maps three corners of the rectangle to the three points: (x,y)->p0, (x+w,y)->p1, (x,y+h)->p2. */
static GpStatus create_matrix3(REAL rx, REAL ry, REAL rw, REAL rh, REAL p0x, REAL p0y, REAL p1x, REAL p1y, REAL p2x, REAL p2y, GpMatrix **matrix) {
  if (!matrix) return GP_INVALID_PARAMETER;
  GpStatus st = check_initialized(); if (st != GP_OK) return st;
  if (rw == 0.0f || rh == 0.0f) { *matrix = NULL; return GP_OUT_OF_MEMORY; }
  GpMatrix *m = mem_alloc(sizeof(*m));
  if (!m) { *matrix = NULL; return GP_OUT_OF_MEMORY; }
  m->m[0] = (p1x - p0x) / rw; m->m[1] = (p1y - p0y) / rw;
  m->m[2] = (p2x - p0x) / rh; m->m[3] = (p2y - p0y) / rh;
  m->m[4] = p0x - rx * m->m[0] - ry * m->m[2];
  m->m[5] = p0y - rx * m->m[1] - ry * m->m[3];
  *matrix = m;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipCreateMatrix3(const GpRectF *rect, const GpPointF *points, GpMatrix **matrix) {
  if (!rect || !points) return GP_INVALID_PARAMETER;
  return create_matrix3(rect->X, rect->Y, rect->Width, rect->Height, points[0].X, points[0].Y, points[1].X, points[1].Y, points[2].X, points[2].Y, matrix);
}
EXPORT GpStatus WINAPI GdipCreateMatrix3I(const GpRect *rect, const GpPoint *points, GpMatrix **matrix) {
  if (!rect || !points) return GP_INVALID_PARAMETER;
  return create_matrix3((REAL)rect->X, (REAL)rect->Y, (REAL)rect->Width, (REAL)rect->Height,
                        (REAL)points[0].X, (REAL)points[0].Y, (REAL)points[1].X, (REAL)points[1].Y, (REAL)points[2].X, (REAL)points[2].Y, matrix);
}
EXPORT GpStatus WINAPI GdipCloneMatrix(GpMatrix *matrix, GpMatrix **clone) {
  if (!matrix || !clone) return GP_INVALID_PARAMETER;
  GpStatus st = check_initialized(); if (st != GP_OK) return st;
  GpMatrix *m = mem_alloc(sizeof(*m));
  if (!m) { *clone = NULL; return GP_OUT_OF_MEMORY; }
  *m = *matrix;
  *clone = m;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipDeleteMatrix(GpMatrix *matrix) {
  if (!matrix) return GP_INVALID_PARAMETER;
  mem_free(matrix);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipSetMatrixElements(GpMatrix *matrix, REAL m11, REAL m12, REAL m21, REAL m22, REAL dx, REAL dy) {
  if (!matrix) return GP_INVALID_PARAMETER;
  matrix->m[0] = m11; matrix->m[1] = m12; matrix->m[2] = m21; matrix->m[3] = m22; matrix->m[4] = dx; matrix->m[5] = dy;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipGetMatrixElements(const GpMatrix *matrix, REAL *elements) {
  if (!matrix || !elements) return GP_INVALID_PARAMETER;
  for (int i = 0; i < 6; ++i) elements[i] = matrix->m[i];
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipMultiplyMatrix(GpMatrix *matrix, GpMatrix *matrix2, INT32 order) {
  if (!matrix || !matrix2) return GP_INVALID_PARAMETER;
  if (!valid_order(order)) return GP_INVALID_PARAMETER;
  GpMatrix r;
  if (order == MatrixOrderPrepend) mat_mul(matrix2, matrix, &r);
  else mat_mul(matrix, matrix2, &r);
  *matrix = r;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipTranslateMatrix(GpMatrix *matrix, REAL dx, REAL dy, INT32 order) {
  if (!matrix || !valid_order(order)) return GP_INVALID_PARAMETER;
  mat_translate(matrix, dx, dy, order);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipScaleMatrix(GpMatrix *matrix, REAL sx, REAL sy, INT32 order) {
  if (!matrix || !valid_order(order)) return GP_INVALID_PARAMETER;
  mat_scale(matrix, sx, sy, order);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipRotateMatrix(GpMatrix *matrix, REAL angle, INT32 order) {
  if (!matrix || !valid_order(order)) return GP_INVALID_PARAMETER;
  mat_rotate(matrix, angle, order);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipShearMatrix(GpMatrix *matrix, REAL sx, REAL sy, INT32 order) {
  if (!matrix || !valid_order(order)) return GP_INVALID_PARAMETER;
  mat_shear(matrix, sx, sy, order);
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipInvertMatrix(GpMatrix *matrix) {
  if (!matrix) return GP_INVALID_PARAMETER;
  GpMatrix r;
  if (!mat_inverse(matrix, &r)) return GP_INVALID_PARAMETER;
  *matrix = r;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipTransformMatrixPoints(GpMatrix *matrix, GpPointF *points, INT32 count) {
  if (!matrix || !points || count <= 0) return GP_INVALID_PARAMETER;
  for (INT32 i = 0; i < count; ++i) {
    float x, y;
    mat_apply(matrix, points[i].X, points[i].Y, &x, &y);
    points[i].X = x; points[i].Y = y;
  }
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipTransformMatrixPointsI(GpMatrix *matrix, GpPoint *points, INT32 count) {
  if (!matrix || !points || count <= 0) return GP_INVALID_PARAMETER;
  for (INT32 i = 0; i < count; ++i) {
    float x, y;
    mat_apply(matrix, (float)points[i].X, (float)points[i].Y, &x, &y);
    points[i].X = (INT32)x; points[i].Y = (INT32)y;
  }
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipVectorTransformMatrixPoints(GpMatrix *matrix, GpPointF *points, INT32 count) {
  if (!matrix || !points || count <= 0) return GP_INVALID_PARAMETER;
  for (INT32 i = 0; i < count; ++i) {
    float x, y;
    mat_apply_vec(matrix, points[i].X, points[i].Y, &x, &y);
    points[i].X = x; points[i].Y = y;
  }
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipVectorTransformMatrixPointsI(GpMatrix *matrix, GpPoint *points, INT32 count) {
  if (!matrix || !points || count <= 0) return GP_INVALID_PARAMETER;
  for (INT32 i = 0; i < count; ++i) {
    float x, y;
    mat_apply_vec(matrix, (float)points[i].X, (float)points[i].Y, &x, &y);
    points[i].X = (INT32)x; points[i].Y = (INT32)y;
  }
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipIsMatrixInvertible(const GpMatrix *matrix, BOOL *result) {
  if (!matrix || !result) return GP_INVALID_PARAMETER;
  *result = mat_invertible(matrix) ? TRUE : FALSE;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipIsMatrixIdentity(const GpMatrix *matrix, BOOL *result) {
  if (!matrix || !result) return GP_INVALID_PARAMETER;
  *result = mat_is_identity(matrix) ? TRUE : FALSE;
  return GP_OK;
}
EXPORT GpStatus WINAPI GdipIsMatrixEqual(const GpMatrix *a, const GpMatrix *b, BOOL *result) {
  if (!a || !b || !result) return GP_INVALID_PARAMETER;
  BOOL eq = TRUE;
  for (int i = 0; i < 6; ++i) if (mat_absf(a->m[i] - b->m[i]) > 1.0e-4f) eq = FALSE;
  *result = eq;
  return GP_OK;
}
