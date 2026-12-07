/* Force-included into the sources of msvcp90.dll (adapted from Wine): what Wine's own headers define and mingw's do not. */
#ifndef TCOS_MSVCP_WINE_COMPAT_H
#define TCOS_MSVCP_WINE_COMPAT_H
#define __WINE_ALLOC_SIZE(...) __attribute__((__alloc_size__(__VA_ARGS__)))
#define __WINE_MALLOC __attribute__((__malloc__))
#define __WINE_DEALLOC(...)
#define _CRT_RAND_S      /* (rand_s in <stdlib.h>) */
#ifndef ARRAY_SIZE
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#endif
#define I64_MIN (-9223372036854775807LL - 1)
#define I64_MAX 9223372036854775807LL
#define UI64_MAX 0xFFFFFFFFFFFFFFFFULL
#include <stddef.h>
#include <wchar.h>
/* msvcr90.dll's exports that mingw's headers do not declare */
struct tm;
void __cdecl _invalid_parameter(const wchar_t *expression, const wchar_t *function, const wchar_t *file, unsigned int line, uintptr_t reserved);
void *__cdecl _Gettnames(void);
/* msvcr90.dll has no __acrt_iob_func (the Universal CRT's): its standard streams are the first three of __iob_func()'s array */
#include <stdio.h>
#undef stdin
#undef stdout
#undef stderr
#define stdin (&__iob_func()[0])
#define stdout (&__iob_func()[1])
#define stderr (&__iob_func()[2])
/* mingw's <stdlib.h> sends strtod to its own __strtod and <math.h> hypot to a libmingwex function: here they are msvcr90.dll's */
#include <stdlib.h>
#include <math.h>
#undef strtod
#ifdef __i386__
#define TCOS_CRT_SYMBOL "_"
#else
#define TCOS_CRT_SYMBOL ""
#endif
double __cdecl tcos_crt_strtod(const char *text, char **end) __asm__(TCOS_CRT_SYMBOL "strtod");
#define strtod tcos_crt_strtod
#define hypot _hypot
#ifdef __i386__
/* msvcr90.dll for i386 has no float functions of <math.h> (its float math is the double one's): the same as Microsoft's headers do */
#define hypotf(x, y) ((float)_hypot(x, y))
#define atan2f(y, x) ((float)atan2(y, x))
#define cosf(x) ((float)cos(x))
#define sinf(x) ((float)sin(x))
#define tanf(x) ((float)tan(x))
#define expf(x) ((float)exp(x))
#define logf(x) ((float)log(x))
#define powf(x, y) ((float)pow(x, y))
#define sqrtf(x) ((float)sqrt(x))
#define coshf(x) ((float)cosh(x))
#define sinhf(x) ((float)sinh(x))
#define tanhf(x) ((float)tanh(x))
#define log10f(x) ((float)log10(x))
#else
float __cdecl _hypotf(float x, float y);
#define hypotf _hypotf
#endif
size_t __cdecl _Strftime(char *buffer, size_t size, const char *format, const struct tm *time, void *names);
#endif
