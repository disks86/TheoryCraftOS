/*
 * TheoryCraftOS - OpenCL public headers (CL/cl_platform.h).
 * Types of the Khronos OpenCL C API, as the Khronos specification defines them.
 */
#ifndef TCOS_CL_PLATFORM_H
#define TCOS_CL_PLATFORM_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifdef _WIN32
#ifdef CL_API_EXPORT
#define CL_API_ENTRY __declspec(dllexport)
#elif defined(CL_API_IMPORT)
#define CL_API_ENTRY __declspec(dllimport)
#else
#define CL_API_ENTRY
#endif
#define CL_API_CALL __stdcall
#define CL_CALLBACK __stdcall
#else
#if defined(__GNUC__) || defined(__clang__)
#define CL_API_ENTRY __attribute__((visibility("default")))
#else
#define CL_API_ENTRY
#endif
#define CL_API_CALL
#define CL_CALLBACK
#endif

#define CL_API_SUFFIX__VERSION_1_0
#define CL_API_SUFFIX__VERSION_1_1
#define CL_API_SUFFIX__VERSION_1_2
#define CL_API_SUFFIX__VERSION_2_0
#define CL_API_SUFFIX__VERSION_2_1
#define CL_API_SUFFIX__VERSION_3_0

typedef int8_t   cl_char;
typedef uint8_t  cl_uchar;
typedef int16_t  cl_short;
typedef uint16_t cl_ushort;
typedef int32_t  cl_int;
typedef uint32_t cl_uint;
typedef int64_t  cl_long;
typedef uint64_t cl_ulong;

typedef uint16_t cl_half;
typedef float    cl_float;
typedef double   cl_double;

typedef uint32_t cl_bool;
typedef uint64_t cl_bitfield;
typedef intptr_t cl_intptr_t;
typedef uintptr_t cl_uintptr_t;

typedef intptr_t  cl_ssize_t;
typedef intptr_t  cl_ptrdiff_t;

#define CL_FALSE 0
#define CL_TRUE 1
#define CL_BLOCKING CL_TRUE
#define CL_NON_BLOCKING CL_FALSE

#define CL_CHAR_BIT 8
#define CL_SCHAR_MAX 127
#define CL_SCHAR_MIN (-127 - 1)
#define CL_CHAR_MAX CL_SCHAR_MAX
#define CL_CHAR_MIN CL_SCHAR_MIN
#define CL_UCHAR_MAX 255
#define CL_SHRT_MAX 32767
#define CL_SHRT_MIN (-32767 - 1)
#define CL_USHRT_MAX 65535
#define CL_INT_MAX 2147483647
#define CL_INT_MIN (-2147483647 - 1)
#define CL_UINT_MAX 0xffffffffU
#define CL_LONG_MAX ((cl_long)0x7FFFFFFFFFFFFFFFLL)
#define CL_LONG_MIN ((cl_long)(-0x7FFFFFFFFFFFFFFFLL - 1))
#define CL_ULONG_MAX ((cl_ulong)0xFFFFFFFFFFFFFFFFULL)
#define CL_FLT_DIG 6
#define CL_FLT_MANT_DIG 24
#define CL_FLT_MAX_10_EXP 38
#define CL_FLT_MAX_EXP 128
#define CL_FLT_MIN_10_EXP (-37)
#define CL_FLT_MIN_EXP (-125)
#define CL_FLT_MAX 340282346638528859811704183484516925440.0f
#define CL_FLT_MIN 1.175494350822287507969e-38f
#define CL_FLT_EPSILON 1.1920928955078125e-7f
#define CL_DBL_DIG 15
#define CL_DBL_MANT_DIG 53
#define CL_DBL_MAX 1.797693134862315708146e308
#define CL_DBL_MIN 2.225073858507201383090e-308
#define CL_DBL_EPSILON 2.220446049250313080847e-16

/* IEEE 754 float to a bit pattern, in constant expressions. */
static inline cl_uint cl_float_to_uint(cl_float f) {
  union { cl_float f; cl_uint u; } x;
  x.f = f;
  return x.u;
}
static inline cl_float cl_uint_to_float(cl_uint u) {
  union { cl_float f; cl_uint u; } x;
  x.u = u;
  return x.f;
}

#ifdef __cplusplus
}
#endif
#endif
