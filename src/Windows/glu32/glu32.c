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

/* glu32.dll for TheoryCraftOS: OpenGL Utility Library over opengl32.dll. This part has the error strings, version string,
 * projection and matrix helpers, image scaling, mipmaps and quadrics (sphere, disk, partial disk, cylinder) as Windows
 * and Wine implement them; image.inc and quadric.inc hold those two families. tess.inc implements the polygon
 * tessellator (winding rules, intersections with combine callbacks, holes and boundary output) and nurbs.inc the NURBS
 * curve and surface renderer (rational B-splines, trimming curves, sampling and callbacks). */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <GL/glu.h>
#include <math.h>
#include <stdint.h>
#include <stddef.h>

#include "../tcos_chkstk.h"
#include "../tcos_memory.h"

#define EXPORT __declspec(dllexport)

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#ifndef GL_TABLE_TOO_LARGE
#define GL_TABLE_TOO_LARGE 0x8031
#endif
#ifndef GL_INVALID_FRAMEBUFFER_OPERATION_EXT
#define GL_INVALID_FRAMEBUFFER_OPERATION_EXT 0x0506
#endif

/* The i386 CRT exports the double-precision routines only (as d2d1 does). */
static float sin_float(float x) { return (float)sin((double)x); }
static float cos_float(float x) { return (float)cos((double)x); }
static float sqrt_float(float x) { return (float)sqrt((double)x); }

/* ---- Error strings. Wine's glu32 table is the reference Windows follows, down to the wording of each string. */
#define WIDE_LITERAL(s) L##s
#define GLU_ERROR_ENTRY(code, text) { (code), text, WIDE_LITERAL(text) }
typedef struct GluErrorText {
  GLenum code;
  const char *ascii;
  const WCHAR *wide;
} GluErrorText;

static const GluErrorText g_glu_errors[] = {
    GLU_ERROR_ENTRY(GL_NO_ERROR, "no error"),
    GLU_ERROR_ENTRY(GL_INVALID_ENUM, "invalid enumerant"),
    GLU_ERROR_ENTRY(GL_INVALID_VALUE, "invalid value"),
    GLU_ERROR_ENTRY(GL_INVALID_OPERATION, "invalid operation"),
    GLU_ERROR_ENTRY(GL_STACK_OVERFLOW, "stack overflow"),
    GLU_ERROR_ENTRY(GL_STACK_UNDERFLOW, "stack underflow"),
    GLU_ERROR_ENTRY(GL_OUT_OF_MEMORY, "out of memory"),
    GLU_ERROR_ENTRY(GL_TABLE_TOO_LARGE, "table too large"),
    GLU_ERROR_ENTRY(GL_INVALID_FRAMEBUFFER_OPERATION_EXT, "invalid framebuffer operation"),
    GLU_ERROR_ENTRY(GLU_INVALID_ENUM, "invalid enumerant"),
    GLU_ERROR_ENTRY(GLU_INVALID_VALUE, "invalid value"),
    GLU_ERROR_ENTRY(GLU_OUT_OF_MEMORY, "out of memory"),
    GLU_ERROR_ENTRY(GLU_INCOMPATIBLE_GL_VERSION, "incompatible gl version"),
    GLU_ERROR_ENTRY(GLU_TESS_ERROR1, "gluTessBeginPolygon() must precede a gluTessEndPolygon()"),
    GLU_ERROR_ENTRY(GLU_TESS_ERROR2, "gluTessBeginContour() must precede a gluTessEndContour()"),
    GLU_ERROR_ENTRY(GLU_TESS_ERROR3, "gluTessEndPolygon() must follow a gluTessBeginPolygon()"),
    GLU_ERROR_ENTRY(GLU_TESS_ERROR4, "gluTessEndContour() must follow a gluTessBeginContour()"),
    GLU_ERROR_ENTRY(GLU_TESS_ERROR5, "a coordinate is too large"),
    GLU_ERROR_ENTRY(GLU_TESS_ERROR6, "need combine callback"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR1, "spline order un-supported"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR2, "too few knots"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR3, "valid knot range is empty"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR4, "decreasing knot sequence knot"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR5, "knot multiplicity greater than order of spline"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR6, "gluEndCurve() must follow gluBeginCurve()"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR7, "gluBeginCurve() must precede gluEndCurve()"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR8, "missing or extra geometric data"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR9, "can't draw piecewise linear trimming curves"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR10, "missing or extra domain data"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR11, "missing or extra domain data"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR12, "gluEndTrim() must precede gluEndSurface()"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR13, "gluBeginSurface() must precede gluEndSurface()"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR14, "curve of improper type passed as trim curve"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR15, "gluBeginSurface() must precede gluBeginTrim()"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR16, "gluEndTrim() must follow gluBeginTrim()"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR17, "gluBeginTrim() must precede gluEndTrim()"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR18, "invalid or missing trim curve"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR19, "gluBeginTrim() must precede gluPwlCurve()"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR20, "piecewise linear trimming curve referenced twice"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR21, "piecewise linear trimming curve and nurbs curve mixed"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR22, "improper usage of trim data type"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR23, "nurbs curve referenced twice"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR24, "nurbs curve and piecewise linear trimming curve mixed"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR25, "nurbs surface referenced twice"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR26, "invalid property"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR27, "gluEndSurface() must follow gluBeginSurface()"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR28, "intersecting or misoriented trim curves"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR29, "intersecting trim curves"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR30, "UNUSED"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR31, "unconnected trim curves"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR32, "unknown knot error"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR33, "negative vertex count encountered"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR34, "negative byte-stride encountered"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR35, "unknown type descriptor"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR36, "null control point reference"),
    GLU_ERROR_ENTRY(GLU_NURBS_ERROR37, "duplicate point on piecewise linear trimming curve"),
};

EXPORT const GLubyte *WINAPI gluErrorString(GLenum error) {
  for (size_t i = 0; i < sizeof(g_glu_errors) / sizeof(g_glu_errors[0]); ++i)
    if (g_glu_errors[i].code == error) return (const GLubyte *)g_glu_errors[i].ascii;
  return NULL;
}

EXPORT const WCHAR *WINAPI gluErrorUnicodeStringEXT(GLenum error) {
  for (size_t i = 0; i < sizeof(g_glu_errors) / sizeof(g_glu_errors[0]); ++i)
    if (g_glu_errors[i].code == error) return g_glu_errors[i].wide;
  return NULL;
}

EXPORT const GLubyte *WINAPI gluGetString(GLenum name) {
  if (name == GLU_VERSION) return (const GLubyte *)"1.2.2.0 Microsoft Corporation";
  if (name == GLU_EXTENSIONS) return (const GLubyte *)"";
  return NULL;
}

/* ---- Matrix helpers. */
EXPORT void WINAPI gluOrtho2D(GLdouble left, GLdouble right, GLdouble bottom, GLdouble top) {
  glOrtho(left, right, bottom, top, -1.0, 1.0);
}

EXPORT void WINAPI gluPerspective(GLdouble fovy, GLdouble aspect, GLdouble zNear, GLdouble zFar) {
  const GLdouble delta_z = zFar - zNear;
  const GLdouble radians = fovy / 2.0 * M_PI / 180.0;
  const GLdouble sine = sin(radians);
  if (delta_z == 0.0 || sine == 0.0 || aspect == 0.0) return;
  const GLdouble cotangent = cos(radians) / sine;
  GLdouble m[16] = {0};
  m[0] = cotangent / aspect;
  m[5] = cotangent;
  m[10] = -(zFar + zNear) / delta_z;
  m[11] = -1.0;
  m[14] = -2.0 * zNear * zFar / delta_z;
  m[15] = 0.0;
  glMultMatrixd(m);
}

static void vec3_normalize(GLfloat v[3]) {
  const GLfloat r = sqrt_float(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
  if (r == 0.0f) return;
  v[0] /= r;
  v[1] /= r;
  v[2] /= r;
}

static void vec3_cross(const GLfloat a[3], const GLfloat b[3], GLfloat out[3]) {
  out[0] = a[1] * b[2] - a[2] * b[1];
  out[1] = a[2] * b[0] - a[0] * b[2];
  out[2] = a[0] * b[1] - a[1] * b[0];
}

EXPORT void WINAPI gluLookAt(GLdouble eyex, GLdouble eyey, GLdouble eyez, GLdouble centerx, GLdouble centery,
                             GLdouble centerz, GLdouble upx, GLdouble upy, GLdouble upz) {
  GLfloat forward[3], side[3], up[3];
  GLfloat m[16] = {0};
  forward[0] = (GLfloat)(centerx - eyex);
  forward[1] = (GLfloat)(centery - eyey);
  forward[2] = (GLfloat)(centerz - eyez);
  up[0] = (GLfloat)upx;
  up[1] = (GLfloat)upy;
  up[2] = (GLfloat)upz;
  vec3_normalize(forward);
  vec3_cross(forward, up, side);
  vec3_normalize(side);
  vec3_cross(side, forward, up);

  m[0] = side[0];
  m[4] = side[1];
  m[8] = side[2];
  m[1] = up[0];
  m[5] = up[1];
  m[9] = up[2];
  m[2] = -forward[0];
  m[6] = -forward[1];
  m[10] = -forward[2];
  m[15] = 1.0f;
  glMultMatrixf(m);
  glTranslated(-eyex, -eyey, -eyez);
}

EXPORT void WINAPI gluPickMatrix(GLdouble x, GLdouble y, GLdouble deltax, GLdouble deltay, GLint viewport[4]) {
  if (!viewport || deltax <= 0.0 || deltay <= 0.0) return;
  glTranslatef((GLfloat)((viewport[2] - 2 * (x - viewport[0])) / deltax),
               (GLfloat)((viewport[3] - 2 * (y - viewport[1])) / deltay), 0.0f);
  glScalef((GLfloat)(viewport[2] / deltax), (GLfloat)(viewport[3] / deltay), 1.0f);
}

static void mult_matrix_vector(const GLdouble m[16], const GLdouble in[4], GLdouble out[4]) {
  for (int i = 0; i < 4; ++i)
    out[i] = in[0] * m[i] + in[1] * m[4 + i] + in[2] * m[8 + i] + in[3] * m[12 + i];
}

static int invert_matrix(const GLdouble m[16], GLdouble out[16]) {
  GLdouble inv[16];
  inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] +
           m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
  inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] -
           m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
  inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] +
           m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
  inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] -
            m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
  inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] -
           m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
  inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] +
           m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
  inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] -
           m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
  inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] +
            m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
  inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] +
           m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
  inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] -
           m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
  inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] +
            m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
  inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] -
            m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
  inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] -
           m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
  inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] +
           m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
  inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] -
            m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
  inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] +
            m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
  const GLdouble det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
  if (det == 0.0) return 0;
  const GLdouble scale = 1.0 / det;
  for (int i = 0; i < 16; ++i) out[i] = inv[i] * scale;
  return 1;
}

static void mult_matrices(const GLdouble a[16], const GLdouble b[16], GLdouble out[16]) {
  for (int i = 0; i < 4; ++i)
    for (int j = 0; j < 4; ++j)
      out[i * 4 + j] = a[i * 4] * b[j] + a[i * 4 + 1] * b[4 + j] + a[i * 4 + 2] * b[8 + j] + a[i * 4 + 3] * b[12 + j];
}

EXPORT GLint WINAPI gluProject(GLdouble objx, GLdouble objy, GLdouble objz, const GLdouble model[16],
                               const GLdouble proj[16], const GLint viewport[4], GLdouble *winx, GLdouble *winy,
                               GLdouble *winz) {
  if (!model || !proj || !viewport || !winx || !winy || !winz) return GL_FALSE;
  GLdouble in[4] = {objx, objy, objz, 1.0}, out[4];
  mult_matrix_vector(model, in, out);
  mult_matrix_vector(proj, out, in);
  if (in[3] == 0.0) return GL_FALSE;
  in[0] = (in[0] / in[3]) * 0.5 + 0.5;
  in[1] = (in[1] / in[3]) * 0.5 + 0.5;
  in[2] = (in[2] / in[3]) * 0.5 + 0.5;
  *winx = in[0] * viewport[2] + viewport[0];
  *winy = in[1] * viewport[3] + viewport[1];
  *winz = in[2];
  return GL_TRUE;
}

EXPORT GLint WINAPI gluUnProject(GLdouble winx, GLdouble winy, GLdouble winz, const GLdouble model[16],
                                 const GLdouble proj[16], const GLint viewport[4], GLdouble *objx, GLdouble *objy,
                                 GLdouble *objz) {
  if (!model || !proj || !viewport || !objx || !objy || !objz || viewport[2] == 0 || viewport[3] == 0) return GL_FALSE;
  GLdouble final_matrix[16], in[4], out[4];
  mult_matrices(model, proj, final_matrix);
  if (!invert_matrix(final_matrix, final_matrix)) return GL_FALSE;
  in[0] = (winx - viewport[0]) / viewport[2] * 2.0 - 1.0;
  in[1] = (winy - viewport[1]) / viewport[3] * 2.0 - 1.0;
  in[2] = winz * 2.0 - 1.0;
  in[3] = 1.0;
  mult_matrix_vector(final_matrix, in, out);
  if (out[3] == 0.0) return GL_FALSE;
  *objx = out[0] / out[3];
  *objy = out[1] / out[3];
  *objz = out[2] / out[3];
  return GL_TRUE;
}

#include "image.inc"
#include "quadric.inc"
#include "tess.inc"
#include "nurbs.inc"

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID reserved) {
  (void)module;
  (void)reason;
  (void)reserved;
  return TRUE;
}
