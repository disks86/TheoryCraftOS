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

/* d2d1.dll for TheoryCraftOS: the pure helper functions of Direct2D (matrix arithmetic, trigonometry and colour-space
 * conversion), as Wine implements them. The COM objects and creation functions are still stubs (src/Windows/stubs/d2d1.inc). */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <math.h>

#define EXPORT __declspec(dllexport)

typedef struct D2D1_POINT_2F_ { float x, y; } D2D1_POINT_2F_;

typedef struct D2D1_MATRIX_3X2_F_ {
  union {
    struct { float _11, _12, _21, _22, _31, _32; };
    struct { float m11, m12, m21, m22, dx, dy; };
    float m[3][2];
  };
} D2D1_MATRIX_3X2_F_;

typedef struct D2D1_COLOR_F_ { float r, g, b, a; } D2D1_COLOR_F_;

typedef enum D2D1_COLOR_SPACE_ {
  D2D1_COLOR_SPACE_CUSTOM_ = 0,
  D2D1_COLOR_SPACE_SRGB_ = 1,
  D2D1_COLOR_SPACE_SCRGB_ = 2,
} D2D1_COLOR_SPACE_;

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* (double-precision msvcrt entry points: the i386 CRT has no sinf/cosf/tanf/sqrtf/powf exports) */
static float sin_float(float x) { return (float)sin((double)x); }
static float cos_float(float x) { return (float)cos((double)x); }
static float tan_float(float x) { return (float)tan((double)x); }
static float sqrt_float(float x) { return (float)sqrt((double)x); }
static float pow_float(float x, float y) { return (float)pow((double)x, (double)y); }

EXPORT void WINAPI D2D1MakeRotateMatrix(float angle, D2D1_POINT_2F_ center, D2D1_MATRIX_3X2_F_ *matrix) {
  const float theta = angle * ((float)M_PI / 180.0f);
  const float sin_theta = sin_float(theta);
  const float cos_theta = cos_float(theta);

  /* translate(center) * rotate(theta) * translate(-center) */
  matrix->_11 = cos_theta;
  matrix->_12 = sin_theta;
  matrix->_21 = -sin_theta;
  matrix->_22 = cos_theta;
  matrix->_31 = center.x - center.x * cos_theta + center.y * sin_theta;
  matrix->_32 = center.y - center.x * sin_theta - center.y * cos_theta;
}

EXPORT void WINAPI D2D1MakeSkewMatrix(float angle_x, float angle_y, D2D1_POINT_2F_ center, D2D1_MATRIX_3X2_F_ *matrix) {
  const float tan_x = tan_float(angle_x * ((float)M_PI / 180.0f));
  const float tan_y = tan_float(angle_y * ((float)M_PI / 180.0f));

  /* translate(-center) * skew() * translate(center) */
  matrix->_11 = 1.0f;
  matrix->_12 = tan_y;
  matrix->_21 = tan_x;
  matrix->_22 = 1.0f;
  matrix->_31 = -tan_x * center.y;
  matrix->_32 = -tan_y * center.x;
}

EXPORT BOOL WINAPI D2D1IsMatrixInvertible(const D2D1_MATRIX_3X2_F_ *matrix) {
  return (matrix->_11 * matrix->_22 - matrix->_21 * matrix->_12) != 0.0f;
}

EXPORT BOOL WINAPI D2D1InvertMatrix(D2D1_MATRIX_3X2_F_ *matrix) {
  const D2D1_MATRIX_3X2_F_ m = *matrix;
  const float d = m._11 * m._22 - m._21 * m._12;

  if (d == 0.0f) return FALSE;
  matrix->_11 = m._22 / d;
  matrix->_21 = -m._21 / d;
  matrix->_31 = (m._21 * m._32 - m._31 * m._22) / d;
  matrix->_12 = -m._12 / d;
  matrix->_22 = m._11 / d;
  matrix->_32 = -(m._11 * m._32 - m._31 * m._12) / d;
  return TRUE;
}

EXPORT float WINAPI D2D1ComputeMaximumScaleFactor(const D2D1_MATRIX_3X2_F_ *matrix) {
  const float (*m)[2] = matrix->m;
  const float a1 = m[0][0] * m[0][0] + m[1][0] * m[1][0];
  const float a2 = m[0][1] * m[0][1] + m[1][1] * m[1][1];
  const float c = m[0][0] * m[0][1] + m[1][0] * m[1][1];

  return sqrt_float(0.5f * (a1 + a2 + sqrt_float((a1 - a2) * (a1 - a2) + 4 * c * c)));
}

EXPORT void WINAPI D2D1SinCos(float angle, float *s, float *c) {
  *s = sin_float(angle);
  *c = cos_float(angle);
}

EXPORT float WINAPI D2D1Tan(float angle) { return tan_float(angle); }

EXPORT float WINAPI D2D1Vec3Length(float x, float y, float z) {
  return sqrt_float(x * x + y * y + z * z);
}

/* See IEC 61966-2-1:1999; also described in the EXT_texture_sRGB OpenGL extension, among others. */
static float srgb_transfer_function(float x) {
  if (x <= 0.0f) return 0.0f;
  if (x >= 1.0f) return 1.0f;
  if (x <= 0.0031308f) return 12.92f * x;
  return 1.055f * pow_float(x, 1.0f / 2.4f) - 0.055f;
}

static float srgb_inverse_transfer_function(float x) {
  if (x <= 0.0f) return 0.0f;
  if (x >= 1.0f) return 1.0f;
  if (x <= 0.04045f) return x / 12.92f;
  return pow_float((x + 0.055f) / 1.055f, 2.4f);
}

EXPORT D2D1_COLOR_F_ WINAPI D2D1ConvertColorSpace(D2D1_COLOR_SPACE_ src, D2D1_COLOR_SPACE_ dst, const D2D1_COLOR_F_ *colour) {
  D2D1_COLOR_F_ ret;

  if (src == D2D1_COLOR_SPACE_CUSTOM_ || dst == D2D1_COLOR_SPACE_CUSTOM_) {
    ret.r = ret.g = ret.b = ret.a = 0.0f;
    return ret;
  }
  if (src == dst) return *colour;

  if (src == D2D1_COLOR_SPACE_SRGB_ && dst == D2D1_COLOR_SPACE_SCRGB_) {
    ret.r = srgb_inverse_transfer_function(colour->r);
    ret.g = srgb_inverse_transfer_function(colour->g);
    ret.b = srgb_inverse_transfer_function(colour->b);
    ret.a = colour->a;
    return ret;
  }
  if (src == D2D1_COLOR_SPACE_SCRGB_ && dst == D2D1_COLOR_SPACE_SRGB_) {
    ret.r = srgb_transfer_function(colour->r);
    ret.g = srgb_transfer_function(colour->g);
    ret.b = srgb_transfer_function(colour->b);
    ret.a = colour->a;
    return ret;
  }

  ret.r = ret.g = ret.b = ret.a = 0.0f;
  return ret;
}

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID reserved) {
  (void)module;
  (void)reason;
  (void)reserved;
  return TRUE;
}
