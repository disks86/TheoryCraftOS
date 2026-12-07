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
/* Checks of the exports of msvcr90.dll (and the few that only msvcr80.dll has) that Wine's msvcrt has as "@ stub" and this OS implements
 * (src/Windows/msvcr90/tcos_*.c): the positional and secure printf forms on stdout and the console, the secure console and stdin line readers, the
 * multibyte byte classifiers and secure string functions, the heap, find, error and thread data helpers, the fatal error reports, and the C++ support
 * (type_info names, the int overloads of the handler setters, the pieces of the C++ exception handler). The expected values are those Microsoft
 * documents for these functions (the CRT reference and the CRT sources of Visual C++ 2005/2008); the functions are found with GetProcAddress, as Wine's
 * msvcr90 tests find theirs. */

#include <stdarg.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <io.h>
#include <locale.h>
#include <mbctype.h>
#include <sys/stat.h>
#include <time.h>

#include <windef.h>
#include <winbase.h>
#include <winnls.h>
#include <winuser.h>
#include <wincon.h>
#include "wine/test.h"

#ifdef _WIN64
#define THISCALL
#else
#define THISCALL __attribute__((thiscall))
#endif

#ifndef STRUNCATE
#define STRUNCATE 80
#endif
#define NLSCMPERROR 0x7fffffff

/* ---- the functions ------------------------------------------------------------------------------------------------------------------------------ */

typedef void (__cdecl *iph_func)(const wchar_t *, const wchar_t *, const wchar_t *, unsigned int, uintptr_t);
static iph_func (__cdecl *p_set_invalid_parameter_handler)(iph_func);
static int* (__cdecl *p_errno)(void);
static unsigned long* (__cdecl *p_doserrno)(void);
static _locale_t (__cdecl *p_create_locale)(int, const char *);
static void (__cdecl *p_free_locale)(_locale_t);
static int (__cdecl *p_setmbcp)(int);
static int (__cdecl *p_getmbcp)(void);

static int (WINAPIV *p_printf_p)(const char *, ...);
static int (WINAPIV *p_printf_l)(const char *, _locale_t, ...);
static int (WINAPIV *p_printf_p_l)(const char *, _locale_t, ...);
static int (WINAPIV *p_printf_s_l)(const char *, _locale_t, ...);
static int (WINAPIV *p_wprintf_p)(const wchar_t *, ...);
static int (WINAPIV *p_wprintf_p_l)(const wchar_t *, _locale_t, ...);
static int (WINAPIV *p_wprintf_s_l)(const wchar_t *, _locale_t, ...);
static int (__cdecl *p_vprintf_l)(const char *, _locale_t, va_list);
static int (__cdecl *p_vprintf_p)(const char *, va_list);
static int (__cdecl *p_vprintf_p_l)(const char *, _locale_t, va_list);
static int (__cdecl *p_vprintf_s_l)(const char *, _locale_t, va_list);
static int (__cdecl *p_vwprintf_p)(const wchar_t *, va_list);
static int (__cdecl *p_vwprintf_p_l)(const wchar_t *, _locale_t, va_list);
static int (__cdecl *p_vwprintf_s_l)(const wchar_t *, _locale_t, va_list);
static int (WINAPIV *p_cprintf_p)(const char *, ...);
static int (WINAPIV *p_cprintf_p_l)(const char *, _locale_t, ...);
static int (WINAPIV *p_cprintf_s)(const char *, ...);
static int (WINAPIV *p_cprintf_s_l)(const char *, _locale_t, ...);
static int (WINAPIV *p_cwprintf_p)(const wchar_t *, ...);
static int (WINAPIV *p_cwprintf_p_l)(const wchar_t *, _locale_t, ...);
static int (WINAPIV *p_cwprintf_s)(const wchar_t *, ...);
static int (WINAPIV *p_cwprintf_s_l)(const wchar_t *, _locale_t, ...);
static int (__cdecl *p_vcprintf_p)(const char *, va_list);
static int (__cdecl *p_vcprintf_p_l)(const char *, _locale_t, va_list);
static int (__cdecl *p_vcprintf_s)(const char *, va_list);
static int (__cdecl *p_vcprintf_s_l)(const char *, _locale_t, va_list);
static int (__cdecl *p_vcwprintf_p)(const wchar_t *, va_list);
static int (__cdecl *p_vcwprintf_p_l)(const wchar_t *, _locale_t, va_list);
static int (__cdecl *p_vcwprintf_s)(const wchar_t *, va_list);
static int (__cdecl *p_vcwprintf_s_l)(const wchar_t *, _locale_t, va_list);

static int (__cdecl *p_cgets_s)(char *, size_t, size_t *);
static int (__cdecl *p_cgetws_s)(wchar_t *, size_t, size_t *);
static wchar_t* (__cdecl *p_cgetws)(wchar_t *);
static wchar_t* (__cdecl *p_getws_s)(wchar_t *, size_t);

static int (__cdecl *p_ismbbalnum)(unsigned int);
static int (__cdecl *p_ismbbalnum_l)(unsigned int, _locale_t);
static int (__cdecl *p_ismbbalpha)(unsigned int);
static int (__cdecl *p_ismbbalpha_l)(unsigned int, _locale_t);
static int (__cdecl *p_ismbbgraph)(unsigned int);
static int (__cdecl *p_ismbbgraph_l)(unsigned int, _locale_t);
static int (__cdecl *p_ismbbkalnum)(unsigned int);
static int (__cdecl *p_ismbbkalnum_l)(unsigned int, _locale_t);
static int (__cdecl *p_ismbbkprint)(unsigned int);
static int (__cdecl *p_ismbbkprint_l)(unsigned int, _locale_t);
static int (__cdecl *p_ismbbkpunct)(unsigned int);
static int (__cdecl *p_ismbbkpunct_l)(unsigned int, _locale_t);
static int (__cdecl *p_ismbbprint)(unsigned int);
static int (__cdecl *p_ismbbprint_l)(unsigned int, _locale_t);
static int (__cdecl *p_ismbbpunct)(unsigned int);
static int (__cdecl *p_ismbbpunct_l)(unsigned int, _locale_t);
static int (__cdecl *p_strset_s)(char *, size_t, int);
static int (__cdecl *p_mbsset_s)(unsigned char *, size_t, unsigned int);
static int (__cdecl *p_mbsset_s_l)(unsigned char *, size_t, unsigned int, _locale_t);
static int (__cdecl *p_mbsnset_s)(unsigned char *, size_t, unsigned int, size_t);
static int (__cdecl *p_mbsnset_s_l)(unsigned char *, size_t, unsigned int, size_t, _locale_t);
static int (__cdecl *p_mbsnbset_s)(unsigned char *, size_t, unsigned int, size_t);
static int (__cdecl *p_mbsnbset_s_l)(unsigned char *, size_t, unsigned int, size_t, _locale_t);
static int (__cdecl *p_mbsncat_s)(unsigned char *, size_t, const unsigned char *, size_t);
static int (__cdecl *p_mbsncat_s_l)(unsigned char *, size_t, const unsigned char *, size_t, _locale_t);
static int (__cdecl *p_mbsncoll)(const unsigned char *, const unsigned char *, size_t);
static int (__cdecl *p_mbsncoll_l)(const unsigned char *, const unsigned char *, size_t, _locale_t);
static int (__cdecl *p_mbsnicoll)(const unsigned char *, const unsigned char *, size_t);
static int (__cdecl *p_mbsnicoll_l)(const unsigned char *, const unsigned char *, size_t, _locale_t);
static unsigned char* (__cdecl *p_mbsninc_l)(const unsigned char *, size_t, _locale_t);
static unsigned char* (__cdecl *p_mbsstr_l)(const unsigned char *, const unsigned char *, _locale_t);
static size_t (__cdecl *p_mbstrnlen)(const char *, size_t);
static size_t (__cdecl *p_mbstrnlen_l)(const char *, size_t, _locale_t);
static unsigned char* (__cdecl *p___p__mbcasemap)(void);
static int (__cdecl *p_iswcsym_l)(wint_t, _locale_t);
static int (__cdecl *p_iswcsymf_l)(wint_t, _locale_t);
static size_t (__cdecl *p___wcsncnt)(const wchar_t *, size_t);

static void* (__cdecl *p_lsearch_s)(const void *, void *, unsigned int *, unsigned int, int (__cdecl *)(void *, const void *, const void *), void *);
static int (__cdecl *p_strerror_s)(char *, size_t, const char *);
static int (__cdecl *p_umask_s)(int, int *);
static intptr_t (__cdecl *p_findfirst32i64)(const char *, struct _finddata32i64_t *);
static int (__cdecl *p_findnext32i64)(intptr_t, struct _finddata32i64_t *);
static intptr_t (__cdecl *p_wfindfirst32i64)(const wchar_t *, struct _wfinddata32i64_t *);
static int (__cdecl *p_wfindnext32i64)(intptr_t, struct _wfinddata32i64_t *);
static int (__cdecl *p_findclose)(intptr_t);
static char* (__cdecl *p_getdcwd_nolock)(int, char *, int);
static wchar_t* (__cdecl *p_wgetdcwd_nolock)(int, wchar_t *, int);
static char* (__cdecl *p_getdcwd)(int, char *, int);
static void (__cdecl *p_freea)(void *);
static void (__cdecl *p_freea_s)(void *);
static void* (__cdecl *p_recalloc_crt)(void *, size_t, size_t);
static unsigned long (__cdecl *p_set_malloc_crt_max_wait)(unsigned long);
static int (__cdecl *p_get_amblksiz)(size_t *);
static int (__cdecl *p_set_amblksiz)(size_t);
static size_t (__cdecl *p_heapused)(size_t *, size_t *);
static size_t (__cdecl *p_msize)(void *);
static void (__cdecl *p_dosmaperr)(unsigned long);
static unsigned int (__cdecl *p_getsystime)(struct tm *);
static unsigned int (__cdecl *p_setsystime)(struct tm *, unsigned int);
static int (__cdecl *p_inp)(unsigned short);
static int (__cdecl *p_get_app_type)(void);
static void (__cdecl *p_set_app_type)(int);
static unsigned long (__cdecl *p_get_flsindex)(void);
static unsigned long (__cdecl *p_get_tlsindex)(void);
typedef void* (WINAPI *fls_getvalue_func)(DWORD);
static fls_getvalue_func (__cdecl *p_set_flsgetvalue)(void);
static fls_getvalue_func p_fls_getvalue;
static BOOL (WINAPI *p_fls_setvalue)(DWORD, void *);
static void* (__cdecl *p_getptd)(void);
static void (__cdecl *p_initptd)(void *, void *);
static void (WINAPI *p_freefls)(void *);
static void (__cdecl *p_report_gsfailure)(void);
static void (__cdecl *p_invoke_watson)(const wchar_t *, const wchar_t *, const wchar_t *, unsigned int, uintptr_t);

typedef struct { const void *vtable; char *name; char mangled[32]; } t_type_info;
typedef struct t_node { void *memPtr; struct t_node *next; } t_node;
typedef void (__cdecl *handler_func)(void);
static const char* (__cdecl *p_Name_base)(const t_type_info *, t_node *);
static const char* (__cdecl *p_Name_base_internal)(const t_type_info *, t_node *);
static void (__cdecl *p_Type_info_dtor)(t_type_info *);
static void (__cdecl *p_Type_info_dtor_internal)(t_type_info *);
static void (THISCALL *p_type_info_dtor_internal_method)(t_type_info *);
static handler_func (__cdecl *p_set_terminate)(handler_func);
static handler_func (__cdecl *p_set_terminate_zero)(int);
static handler_func (__cdecl *p_get_terminate)(void);
static handler_func (__cdecl *p_set_unexpected)(handler_func);
static handler_func (__cdecl *p_set_unexpected_zero)(int);
typedef void (__cdecl *se_func)(unsigned int, EXCEPTION_POINTERS *);
static se_func (__cdecl *p_set_se_translator)(se_func);
static se_func (__cdecl *p_set_se_translator_zero)(int);
typedef int (__cdecl *new_func)(size_t);
static new_func (__cdecl *p_set_new_handler)(new_func);
static new_func (__cdecl *p_set_new_handler_zero)(int);
static new_func (__cdecl *p_query_new_handler)(void);
static void (__cdecl *p_inconsistency)(void);
static int (__cdecl *p_ValidateRead)(const void *, unsigned int);
static int (__cdecl *p_ValidateWrite)(void *, unsigned int);
static int (__cdecl *p_ValidateExecute)(FARPROC);
static char* (__cdecl *p_unDNameHelper)(char *, const char *, int, unsigned short);
static int (__cdecl *p_TypeMatch)(const void *, const void *, const void *);
static int (__cdecl *p_BuildCatchObjectHelper)(EXCEPTION_RECORD *, void *, const void *, const void *);
static void (__cdecl *p_BuildCatchObject)(EXCEPTION_RECORD *, void *, const void *, const void *);
static int (__cdecl *p_FrameUnwindFilter)(EXCEPTION_POINTERS *);
static void (WINAPI *p_CxxCallUnwindDtor)(void (__cdecl *)(void *), void *);
static void (WINAPI *p_CxxCallUnwindDelDtor)(void (__cdecl *)(void *), void *);
static void (WINAPI *p_CxxCallUnwindStdDelDtor)(void (__cdecl *)(void *), void *);
static void (WINAPI *p_CxxCallUnwindVecDtor)(void (__cdecl *)(void *, size_t, int, void (__cdecl *)(void *)), void *, size_t, int, void (__cdecl *)(void *));
static void (__cdecl *p_NLG_Dispatch2)(void);
static void (__cdecl *p_NLG_Return)(void);
static void (__cdecl *p_NLG_Return2)(void);

/* msvcr80.dll only */
static void* (__fastcall *p80_calloc_crt)(size_t, size_t);
static void* (__fastcall *p80_realloc_crt)(void *, size_t);
static void (__cdecl *p80_free)(void *);
static unsigned int* (__cdecl *p80_p__osplatform)(void);
static int (__cdecl *p80_get_winver)(unsigned int *);
static ULONG_PTR (__cdecl *p80_GetImageBase)(void);
static void (__cdecl *p80_SetImageBase)(ULONG_PTR);
static ULONG_PTR (__cdecl *p80_GetThrowImageBase)(void);
static void (__cdecl *p80_SetThrowImageBase)(ULONG_PTR);
static fls_getvalue_func p80_fls_getvalue;
static unsigned long (__cdecl *p80_get_flsindex)(void);
static void* (__cdecl *p80_getptd)(void);
static iph_func (__cdecl *p80_set_invalid_parameter_handler)(iph_func);
static void (__cdecl *p80_NLG_Dispatch2)(void);
static void (__cdecl *p80_NLG_Return2)(void);

static HMODULE hcrt, hcrt80;

#define SET(x, y) do { x = (void *)GetProcAddress(hcrt, y); ok(x != NULL, "%s is not exported\n", y); } while (0)
#define SET80(x, y) do { x = (void *)GetProcAddress(hcrt80, y); ok(x != NULL, "msvcr80: %s is not exported\n", y); } while (0)

#ifdef _WIN64
#define N(x64, x86) x64
#else
#define N(x64, x86) x86
#endif

/* ---- the invalid parameter handler -------------------------------------------------------------------------------------------------------------- */

static int invalid_parameter_calls;

static void __cdecl test_invalid_parameter_handler(const wchar_t *expression, const wchar_t *function, const wchar_t *file, unsigned int line,
                                                   uintptr_t arg)
{
    invalid_parameter_calls++;
}

/* checks that the expression called the handler once (or not at all) and left errno at the value */
#define EXPECT_IPH(n) (invalid_parameter_calls = 0, *p_errno() = 0xdead)
#define CHECK_IPH(n, err) do { \
        ok(invalid_parameter_calls == (n), "the invalid parameter handler was called %d times, expected %d\n", invalid_parameter_calls, (n)); \
        ok(*p_errno() == (err), "errno is %d, expected %d\n", *p_errno(), (err)); \
    } while (0)

static BOOL init(void)
{
    hcrt = GetModuleHandleA("msvcr90.dll");
    if (!hcrt) hcrt = LoadLibraryA("msvcr90.dll");
    if (!hcrt)
    {
        win_skip("msvcr90.dll is not available\n");
        return FALSE;
    }
    SET(p_set_invalid_parameter_handler, "_set_invalid_parameter_handler");
    SET(p_errno, "_errno");
    SET(p_doserrno, "__doserrno");
    SET(p_create_locale, "_create_locale");
    SET(p_free_locale, "_free_locale");
    SET(p_setmbcp, "_setmbcp");
    SET(p_getmbcp, "_getmbcp");

    SET(p_printf_p, "_printf_p");
    SET(p_printf_l, "_printf_l");
    SET(p_printf_p_l, "_printf_p_l");
    SET(p_printf_s_l, "_printf_s_l");
    SET(p_wprintf_p, "_wprintf_p");
    SET(p_wprintf_p_l, "_wprintf_p_l");
    SET(p_wprintf_s_l, "_wprintf_s_l");
    SET(p_vprintf_l, "_vprintf_l");
    SET(p_vprintf_p, "_vprintf_p");
    SET(p_vprintf_p_l, "_vprintf_p_l");
    SET(p_vprintf_s_l, "_vprintf_s_l");
    SET(p_vwprintf_p, "_vwprintf_p");
    SET(p_vwprintf_p_l, "_vwprintf_p_l");
    SET(p_vwprintf_s_l, "_vwprintf_s_l");
    SET(p_cprintf_p, "_cprintf_p");
    SET(p_cprintf_p_l, "_cprintf_p_l");
    SET(p_cprintf_s, "_cprintf_s");
    SET(p_cprintf_s_l, "_cprintf_s_l");
    SET(p_cwprintf_p, "_cwprintf_p");
    SET(p_cwprintf_p_l, "_cwprintf_p_l");
    SET(p_cwprintf_s, "_cwprintf_s");
    SET(p_cwprintf_s_l, "_cwprintf_s_l");
    SET(p_vcprintf_p, "_vcprintf_p");
    SET(p_vcprintf_p_l, "_vcprintf_p_l");
    SET(p_vcprintf_s, "_vcprintf_s");
    SET(p_vcprintf_s_l, "_vcprintf_s_l");
    SET(p_vcwprintf_p, "_vcwprintf_p");
    SET(p_vcwprintf_p_l, "_vcwprintf_p_l");
    SET(p_vcwprintf_s, "_vcwprintf_s");
    SET(p_vcwprintf_s_l, "_vcwprintf_s_l");

    SET(p_cgets_s, "_cgets_s");
    SET(p_cgetws_s, "_cgetws_s");
    SET(p_cgetws, "_cgetws");
    SET(p_getws_s, "_getws_s");

    SET(p_ismbbalnum, "_ismbbalnum");
    SET(p_ismbbalnum_l, "_ismbbalnum_l");
    SET(p_ismbbalpha, "_ismbbalpha");
    SET(p_ismbbalpha_l, "_ismbbalpha_l");
    SET(p_ismbbgraph, "_ismbbgraph");
    SET(p_ismbbgraph_l, "_ismbbgraph_l");
    SET(p_ismbbkalnum, "_ismbbkalnum");
    SET(p_ismbbkalnum_l, "_ismbbkalnum_l");
    SET(p_ismbbkprint, "_ismbbkprint");
    SET(p_ismbbkprint_l, "_ismbbkprint_l");
    SET(p_ismbbkpunct, "_ismbbkpunct");
    SET(p_ismbbkpunct_l, "_ismbbkpunct_l");
    SET(p_ismbbprint, "_ismbbprint");
    SET(p_ismbbprint_l, "_ismbbprint_l");
    SET(p_ismbbpunct, "_ismbbpunct");
    SET(p_ismbbpunct_l, "_ismbbpunct_l");
    SET(p_strset_s, "_strset_s");
    SET(p_mbsset_s, "_mbsset_s");
    SET(p_mbsset_s_l, "_mbsset_s_l");
    SET(p_mbsnset_s, "_mbsnset_s");
    SET(p_mbsnset_s_l, "_mbsnset_s_l");
    SET(p_mbsnbset_s, "_mbsnbset_s");
    SET(p_mbsnbset_s_l, "_mbsnbset_s_l");
    SET(p_mbsncat_s, "_mbsncat_s");
    SET(p_mbsncat_s_l, "_mbsncat_s_l");
    SET(p_mbsncoll, "_mbsncoll");
    SET(p_mbsncoll_l, "_mbsncoll_l");
    SET(p_mbsnicoll, "_mbsnicoll");
    SET(p_mbsnicoll_l, "_mbsnicoll_l");
    SET(p_mbsninc_l, "_mbsninc_l");
    SET(p_mbsstr_l, "_mbsstr_l");
    SET(p_mbstrnlen, "_mbstrnlen");
    SET(p_mbstrnlen_l, "_mbstrnlen_l");
    SET(p___p__mbcasemap, "__p__mbcasemap");
    SET(p_iswcsym_l, "_iswcsym_l");
    SET(p_iswcsymf_l, "_iswcsymf_l");
    SET(p___wcsncnt, "__wcsncnt");

    SET(p_lsearch_s, "_lsearch_s");
    SET(p_strerror_s, "_strerror_s");
    SET(p_umask_s, "_umask_s");
    SET(p_findfirst32i64, "_findfirst32i64");
    SET(p_findnext32i64, "_findnext32i64");
    SET(p_wfindfirst32i64, "_wfindfirst32i64");
    SET(p_wfindnext32i64, "_wfindnext32i64");
    SET(p_findclose, "_findclose");
    SET(p_getdcwd_nolock, "_getdcwd_nolock");
    SET(p_wgetdcwd_nolock, "_wgetdcwd_nolock");
    SET(p_getdcwd, "_getdcwd");
    SET(p_freea, "_freea");
    SET(p_freea_s, "_freea_s");
    SET(p_recalloc_crt, "_recalloc_crt");
    SET(p_set_malloc_crt_max_wait, "_set_malloc_crt_max_wait");
    SET(p_get_amblksiz, "_get_amblksiz");
    SET(p_set_amblksiz, "_set_amblksiz");
    SET(p_heapused, "_heapused");
    SET(p_msize, "_msize");
    SET(p_dosmaperr, "_dosmaperr");
    SET(p_getsystime, "_getsystime");
    SET(p_setsystime, "_setsystime");
#ifndef _WIN64
    SET(p_inp, "_inp");
    ok(GetProcAddress(hcrt, "_inpw") != NULL && GetProcAddress(hcrt, "_inpd") != NULL && GetProcAddress(hcrt, "_outp") != NULL
       && GetProcAddress(hcrt, "_outpw") != NULL && GetProcAddress(hcrt, "_outpd") != NULL, "the port functions are not exported\n");
#endif
    SET(p_get_app_type, "__get_app_type");
    SET(p_set_app_type, "__set_app_type");
    SET(p_get_flsindex, "__get_flsindex");
    SET(p_get_tlsindex, "__get_tlsindex");
    SET(p_set_flsgetvalue, "__set_flsgetvalue");
    SET(p_fls_getvalue, "___fls_getvalue@4");
    SET(p_fls_setvalue, "___fls_setvalue@8");
    SET(p_getptd, "_getptd");
    SET(p_initptd, "_initptd");
    SET(p_freefls, "_freefls");
    SET(p_report_gsfailure, "__report_gsfailure");
    SET(p_invoke_watson, "_invoke_watson");

    SET(p_Name_base, N("?_Name_base@type_info@@CAPEBDPEBV1@PEAU__type_info_node@@@Z", "?_Name_base@type_info@@CAPBDPBV1@PAU__type_info_node@@@Z"));
    SET(p_Name_base_internal, N("?_Name_base_internal@type_info@@CAPEBDPEBV1@PEAU__type_info_node@@@Z",
                                "?_Name_base_internal@type_info@@CAPBDPBV1@PAU__type_info_node@@@Z"));
    SET(p_Type_info_dtor, N("?_Type_info_dtor@type_info@@CAXPEAV1@@Z", "?_Type_info_dtor@type_info@@CAXPAV1@@Z"));
    SET(p_Type_info_dtor_internal, N("?_Type_info_dtor_internal@type_info@@CAXPEAV1@@Z", "?_Type_info_dtor_internal@type_info@@CAXPAV1@@Z"));
    SET(p_type_info_dtor_internal_method, N("?_type_info_dtor_internal_method@type_info@@QEAAXXZ", "?_type_info_dtor_internal_method@type_info@@QAEXXZ"));
    SET(p_set_terminate, "?set_terminate@@YAP6AXXZP6AXXZ@Z");
    SET(p_set_terminate_zero, "?set_terminate@@YAP6AXXZH@Z");
    SET(p_get_terminate, "_get_terminate");
    SET(p_set_unexpected, "?set_unexpected@@YAP6AXXZP6AXXZ@Z");
    SET(p_set_unexpected_zero, "?set_unexpected@@YAP6AXXZH@Z");
    SET(p_set_se_translator, N("?_set_se_translator@@YAP6AXIPEAU_EXCEPTION_POINTERS@@@ZP6AXI0@Z@Z", "?_set_se_translator@@YAP6AXIPAU_EXCEPTION_POINTERS@@@ZP6AXI0@Z@Z"));
    SET(p_set_se_translator_zero, N("?_set_se_translator@@YAP6AXIPEAU_EXCEPTION_POINTERS@@@ZH@Z", "?_set_se_translator@@YAP6AXIPAU_EXCEPTION_POINTERS@@@ZH@Z"));
    SET(p_set_new_handler, N("?_set_new_handler@@YAP6AH_K@ZP6AH0@Z@Z", "?_set_new_handler@@YAP6AHI@ZP6AHI@Z@Z"));
    SET(p_set_new_handler_zero, N("?_set_new_handler@@YAP6AH_K@ZH@Z", "?_set_new_handler@@YAP6AHI@ZH@Z"));
    SET(p_query_new_handler, N("?_query_new_handler@@YAP6AH_K@ZXZ", "?_query_new_handler@@YAP6AHI@ZXZ"));
    SET(p_inconsistency, "?_inconsistency@@YAXXZ");
    SET(p_ValidateRead, N("?_ValidateRead@@YAHPEBXI@Z", "?_ValidateRead@@YAHPBXI@Z"));
    SET(p_ValidateWrite, N("?_ValidateWrite@@YAHPEAXI@Z", "?_ValidateWrite@@YAHPAXI@Z"));
    SET(p_ValidateExecute, N("?_ValidateExecute@@YAHP6A_JXZ@Z", "?_ValidateExecute@@YAHP6GHXZ@Z"));
    SET(p_unDNameHelper, "__unDNameHelper");
    SET(p_TypeMatch, "__TypeMatch");
    SET(p_BuildCatchObjectHelper, "__BuildCatchObjectHelper");
    SET(p_BuildCatchObject, "__BuildCatchObject");
    SET(p_FrameUnwindFilter, "__FrameUnwindFilter");
    SET(p_CxxCallUnwindDtor, "__CxxCallUnwindDtor");
    SET(p_CxxCallUnwindDelDtor, "__CxxCallUnwindDelDtor");
    SET(p_CxxCallUnwindStdDelDtor, "__CxxCallUnwindStdDelDtor");
    SET(p_CxxCallUnwindVecDtor, "__CxxCallUnwindVecDtor");
    SET(p_NLG_Dispatch2, "_NLG_Dispatch2");
    SET(p_NLG_Return, "_NLG_Return");
    SET(p_NLG_Return2, "_NLG_Return2");

    hcrt80 = LoadLibraryA("msvcr80.dll");
    if (hcrt80)
    {
        SET80(p80_calloc_crt, "@_calloc_crt@8");
        SET80(p80_realloc_crt, "@_realloc_crt@8");
        SET80(p80_free, "free");
        SET80(p80_p__osplatform, "__p__osplatform");
        SET80(p80_get_winver, "_get_winver");
        SET80(p80_get_flsindex, "__get_flsindex");
        SET80(p80_set_invalid_parameter_handler, "_set_invalid_parameter_handler");
        SET80(p80_getptd, "_getptd");
#ifdef _WIN64
        SET80(p80_GetImageBase, "_GetImageBase");
        SET80(p80_SetImageBase, "_SetImageBase");
        SET80(p80_GetThrowImageBase, "_GetThrowImageBase");
        SET80(p80_SetThrowImageBase, "_SetThrowImageBase");
        SET80(p80_fls_getvalue, "__fls_getvalue");
        SET80(p80_NLG_Dispatch2, "__NLG_Dispatch2");
        SET80(p80_NLG_Return2, "__NLG_Return2");
        ok(GetProcAddress(hcrt80, "__fls_setvalue") != NULL, "msvcr80: __fls_setvalue is not exported\n");
#else
        SET80(p80_fls_getvalue, "___fls_getvalue@4");
        SET80(p80_NLG_Dispatch2, "_NLG_Dispatch2");
        SET80(p80_NLG_Return2, "_NLG_Return2");
#endif
    }
    else
        skip("msvcr80.dll is not available\n");

    p_set_invalid_parameter_handler(test_invalid_parameter_handler);
    if (hcrt80) p80_set_invalid_parameter_handler(test_invalid_parameter_handler);
    return TRUE;
}

/* ---- stdout capture ----------------------------------------------------------------------------------------------------------------------------- */

static char capture_path[MAX_PATH];
static int capture_saved_fd;

static void capture_begin(void)
{
    int fd;

    fflush(stdout);
    capture_saved_fd = _dup(1);
    /* text mode: in binary mode the wide functions write their UTF-16 units unconverted */
    fd = _open(capture_path, _O_CREAT | _O_TRUNC | _O_WRONLY | _O_TEXT, _S_IREAD | _S_IWRITE);
    ok(fd != -1, "cannot create %s\n", capture_path);
    _dup2(fd, 1);
    _close(fd);
}

/* the bytes written to stdout since capture_begin */
static int capture_end(char *buf, int size)
{
    int fd, len;

    fflush(stdout);
    _dup2(capture_saved_fd, 1);
    _close(capture_saved_fd);
    fd = _open(capture_path, _O_RDONLY | _O_BINARY);
    len = _read(fd, buf, size - 1);
    _close(fd);
    if (len < 0) len = 0;
    buf[len] = 0;
    return len;
}

static int __cdecl vcall_vprintf_p(const char *format, ...)
{
    va_list va;
    int ret;

    va_start(va, format);
    ret = p_vprintf_p(format, va);
    va_end(va);
    return ret;
}

static int __cdecl vcall_vprintf_l(int which, _locale_t locale, const char *format, ...)
{
    va_list va;
    int ret;

    va_start(va, format);
    ret = which == 0 ? p_vprintf_l(format, locale, va) : which == 1 ? p_vprintf_p_l(format, locale, va) : p_vprintf_s_l(format, locale, va);
    va_end(va);
    return ret;
}

static int __cdecl vcall_vwprintf(int which, _locale_t locale, const wchar_t *format, ...)
{
    va_list va;
    int ret;

    va_start(va, format);
    ret = which == 0 ? p_vwprintf_p(format, va) : which == 1 ? p_vwprintf_p_l(format, locale, va) : p_vwprintf_s_l(format, locale, va);
    va_end(va);
    return ret;
}

static void test_printf(void)
{
    char out[256];
    int ret;
    _locale_t de = p_create_locale(LC_ALL, "German_Germany.1252");

    capture_begin();
    ret = p_printf_p("%2$s %1$s|", "world", "hello");
    ok(ret == 12, "_printf_p returned %d\n", ret);
    ret = p_printf_p("%s %d|", "plain", 7);
    ok(ret == 8, "_printf_p returned %d\n", ret);
    ret = p_printf_l("%.2f|", NULL, 1.5);
    ok(ret == 5, "_printf_l returned %d\n", ret);
    ret = p_printf_p_l("%2$d-%1$d|", NULL, 1, 2);
    ok(ret == 4, "_printf_p_l returned %d\n", ret);
    ret = p_printf_s_l("%s|", NULL, "secure");
    ok(ret == 7, "_printf_s_l returned %d\n", ret);
    ret = p_wprintf_p(L"%2$ls%1$ls|", L"b", L"a");
    ok(ret == 3, "_wprintf_p returned %d\n", ret);
    ret = p_wprintf_p_l(L"%1$d|", NULL, 9);
    ok(ret == 2, "_wprintf_p_l returned %d\n", ret);
    ret = p_wprintf_s_l(L"%d|", NULL, 10);
    ok(ret == 3, "_wprintf_s_l returned %d\n", ret);
    ret = vcall_vprintf_p("%3$c%2$c%1$c|", 'z', 'y', 'x');
    ok(ret == 4, "_vprintf_p returned %d\n", ret);
    ret = vcall_vprintf_l(0, NULL, "%x|", 255);
    ok(ret == 3, "_vprintf_l returned %d\n", ret);
    ret = vcall_vprintf_l(1, NULL, "%2$s%1$s|", "2", "1");
    ok(ret == 3, "_vprintf_p_l returned %d\n", ret);
    ret = vcall_vprintf_l(2, NULL, "%u|", 5u);
    ok(ret == 2, "_vprintf_s_l returned %d\n", ret);
    ret = vcall_vwprintf(0, NULL, L"%2$d%1$d|", 4, 3);
    ok(ret == 3, "_vwprintf_p returned %d\n", ret);
    ret = vcall_vwprintf(1, NULL, L"%1$ls|", L"w");
    ok(ret == 2, "_vwprintf_p_l returned %d\n", ret);
    ret = vcall_vwprintf(2, NULL, L"%ls|", L"s");
    ok(ret == 2, "_vwprintf_s_l returned %d\n", ret);
    if (de)
    {
        /* the decimal point of the locale given */
        ret = p_printf_l("%.1f|", de, 2.5);
        ok(ret == 4, "_printf_l returned %d\n", ret);
        ret = p_printf_p_l("%1$.1f|", de, 3.5);
        ok(ret == 4, "_printf_p_l returned %d\n", ret);
    }
    capture_end(out, sizeof(out));
    ok(!strcmp(out, de ? "hello world|plain 7|1.50|2-1|secure|ab|9|10|xyz|ff|12|5|34|w|s|2,5|3,5|"
                       : "hello world|plain 7|1.50|2-1|secure|ab|9|10|xyz|ff|12|5|34|w|s|"), "stdout got %s\n", out);

    /* a NULL format, and a format that mixes positional and plain parameters */
    EXPECT_IPH(1);
    ret = p_printf_p(NULL);
    ok(ret == -1, "_printf_p returned %d\n", ret);
    CHECK_IPH(1, EINVAL);
    capture_begin();
    EXPECT_IPH(1);
    ret = p_printf_p("%1$d %d", 1, 2);
    ok(ret == -1, "_printf_p returned %d\n", ret);
    CHECK_IPH(1, EINVAL);
    EXPECT_IPH(1);
    ret = p_wprintf_p(L"%1$d %d", 1, 2);
    ok(ret == -1, "_wprintf_p returned %d\n", ret);
    CHECK_IPH(1, EINVAL);
    capture_end(out, sizeof(out));
    ok(!out[0], "stdout got %s\n", out);
    EXPECT_IPH(1);
    ret = p_printf_s_l(NULL, NULL);
    ok(ret == -1, "_printf_s_l returned %d\n", ret);
    CHECK_IPH(1, EINVAL);
    EXPECT_IPH(1);
    ret = p_wprintf_s_l(NULL, NULL);
    ok(ret == -1, "_wprintf_s_l returned %d\n", ret);
    CHECK_IPH(1, EINVAL);

    if (de) p_free_locale(de);
}

/* ---- the console -------------------------------------------------------------------------------------------------------------------------------- */

static HANDLE con_out, con_in;

static BOOL console_init(void)
{
    int attempt;

    /* (a process started without a console of its own, or with one that has no screen buffer to read back, gets a new one) */
    for (attempt = 0; attempt < 2; attempt++)
    {
        if (attempt) FreeConsole();
        AllocConsole();
        con_out = CreateFileA("CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        con_in = CreateFileA("CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (con_out != INVALID_HANDLE_VALUE && con_in != INVALID_HANDLE_VALUE) return TRUE;
        if (con_out != INVALID_HANDLE_VALUE) CloseHandle(con_out);
        if (con_in != INVALID_HANDLE_VALUE) CloseHandle(con_in);
    }
    return FALSE;
}

/* moves the cursor to the start of a clean line; the characters printed after it are read back with console_read */
static COORD console_mark(void)
{
    CONSOLE_SCREEN_BUFFER_INFO info;
    DWORD written;
    COORD pos;

    GetConsoleScreenBufferInfo(con_out, &info);
    pos.X = 0;
    pos.Y = info.dwCursorPosition.Y + 1 < info.dwSize.Y ? info.dwCursorPosition.Y + 1 : 0;
    FillConsoleOutputCharacterA(con_out, ' ', info.dwSize.X, pos, &written);
    SetConsoleCursorPosition(con_out, pos);
    return pos;
}

static void console_read(COORD pos, char *buf, int len)
{
    DWORD got = 0;

    ReadConsoleOutputCharacterA(con_out, buf, len, pos, &got);
    buf[got] = 0;
}

static int __cdecl vcall_vcprintf(int which, _locale_t locale, const char *format, ...)
{
    va_list va;
    int ret;

    va_start(va, format);
    switch (which)
    {
    case 0: ret = p_vcprintf_p(format, va); break;
    case 1: ret = p_vcprintf_p_l(format, locale, va); break;
    case 2: ret = p_vcprintf_s(format, va); break;
    default: ret = p_vcprintf_s_l(format, locale, va); break;
    }
    va_end(va);
    return ret;
}

static int __cdecl vcall_vcwprintf(int which, _locale_t locale, const wchar_t *format, ...)
{
    va_list va;
    int ret;

    va_start(va, format);
    switch (which)
    {
    case 0: ret = p_vcwprintf_p(format, va); break;
    case 1: ret = p_vcwprintf_p_l(format, locale, va); break;
    case 2: ret = p_vcwprintf_s(format, va); break;
    default: ret = p_vcwprintf_s_l(format, locale, va); break;
    }
    va_end(va);
    return ret;
}

static void test_cprintf(void)
{
    char out[128];
    COORD pos;
    int ret;

    pos = console_mark();
    ret = p_cprintf_p("%2$s-%1$d|", 5, "x");
    ok(ret == 4, "_cprintf_p returned %d\n", ret);
    ret = p_cprintf_p_l("%1$s|", NULL, "pl");
    ok(ret == 3, "_cprintf_p_l returned %d\n", ret);
    ret = p_cprintf_s("%d|", 42);
    ok(ret == 3, "_cprintf_s returned %d\n", ret);
    ret = p_cprintf_s_l("%s|", NULL, "sl");
    ok(ret == 3, "_cprintf_s_l returned %d\n", ret);
    ret = p_cwprintf_p(L"%2$ls%1$ls|", L"b", L"a");
    ok(ret == 3, "_cwprintf_p returned %d\n", ret);
    ret = p_cwprintf_p_l(L"%1$d|", NULL, 7);
    ok(ret == 2, "_cwprintf_p_l returned %d\n", ret);
    ret = p_cwprintf_s(L"%ls|", L"w");
    ok(ret == 2, "_cwprintf_s returned %d\n", ret);
    ret = p_cwprintf_s_l(L"%d|", NULL, 8);
    ok(ret == 2, "_cwprintf_s_l returned %d\n", ret);
    ret = vcall_vcprintf(0, NULL, "%2$d%1$d|", 1, 2);
    ok(ret == 3, "_vcprintf_p returned %d\n", ret);
    ret = vcall_vcprintf(1, NULL, "%1$c|", 'q');
    ok(ret == 2, "_vcprintf_p_l returned %d\n", ret);
    ret = vcall_vcprintf(2, NULL, "%x|", 10);
    ok(ret == 2, "_vcprintf_s returned %d\n", ret);
    ret = vcall_vcprintf(3, NULL, "%o|", 8);
    ok(ret == 3, "_vcprintf_s_l returned %d\n", ret);
    ret = vcall_vcwprintf(0, NULL, L"%2$d%1$d|", 3, 4);
    ok(ret == 3, "_vcwprintf_p returned %d\n", ret);
    ret = vcall_vcwprintf(1, NULL, L"%1$d|", 5);
    ok(ret == 2, "_vcwprintf_p_l returned %d\n", ret);
    ret = vcall_vcwprintf(2, NULL, L"%d|", 6);
    ok(ret == 2, "_vcwprintf_s returned %d\n", ret);
    ret = vcall_vcwprintf(3, NULL, L"%d|", 7);
    ok(ret == 2, "_vcwprintf_s_l returned %d\n", ret);
    /* a NUL character in the output goes to the console too */
    ret = p_cprintf_s("%c%s|", 0, "n");
    ok(ret == 3, "_cprintf_s returned %d\n", ret);
    console_read(pos, out, 49);
    ok(!memcmp(out, "x-5|pl|42|sl|ab|7|w|8|21|q|a|10|43|5|6|7|", 41), "the console got %s\n", out);
    ok(out[41] == 0 || out[41] == ' ', "the console got %#x for the NUL\n", out[41]);
    ok(out[42] == 'n' && out[43] == '|', "the console got %s\n", out + 42);

    EXPECT_IPH(1);
    ret = p_cprintf_s(NULL);
    ok(ret == -1, "_cprintf_s returned %d\n", ret);
    CHECK_IPH(1, EINVAL);
    EXPECT_IPH(1);
    ret = p_cprintf_p("%1$d %d", 1, 2);
    ok(ret == -1, "_cprintf_p returned %d\n", ret);
    CHECK_IPH(1, EINVAL);
    EXPECT_IPH(1);
    ret = p_cwprintf_p(NULL);
    ok(ret == -1, "_cwprintf_p returned %d\n", ret);
    CHECK_IPH(1, EINVAL);
}

static void console_type(const char *text)
{
    INPUT_RECORD ir[64];
    DWORD n = 0, written;

    for (; *text && n + 2 <= ARRAY_SIZE(ir); text++)
    {
        int i;

        for (i = 0; i < 2; i++, n++)
        {
            memset(&ir[n], 0, sizeof(ir[n]));
            ir[n].EventType = KEY_EVENT;
            ir[n].Event.KeyEvent.bKeyDown = !i;
            ir[n].Event.KeyEvent.wRepeatCount = 1;
            ir[n].Event.KeyEvent.wVirtualKeyCode = *text == '\r' ? VK_RETURN : VkKeyScanA(*text) & 0xff;
            ir[n].Event.KeyEvent.uChar.AsciiChar = *text;
        }
    }
    WriteConsoleInputA(con_in, ir, n, &written);
}

static void test_cgets(void)
{
    char buf[16];
    wchar_t wbuf[16];
    size_t got;
    int ret;

    FlushConsoleInputBuffer(con_in);
    console_mark();
    console_type("hello\r");
    memset(buf, 'X', sizeof(buf));
    got = 99;
    ret = p_cgets_s(buf, sizeof(buf), &got);
    ok(!ret, "_cgets_s returned %d\n", ret);
    ok(got == 5 && !strcmp(buf, "hello"), "_cgets_s got %Iu %s\n", got, buf);

    /* at most size - 1 characters; the rest of the line waits for the next read */
    console_mark();
    console_type("abcdefg\r");
    got = 99;
    ret = p_cgets_s(buf, 4, &got);
    ok(!ret, "_cgets_s returned %d\n", ret);
    ok(got == 3 && !strcmp(buf, "abc"), "_cgets_s got %Iu %s\n", got, buf);
    ret = p_cgets_s(buf, sizeof(buf), &got);
    ok(!ret, "_cgets_s returned %d\n", ret);
    ok(got == 4 && !strcmp(buf, "defg"), "_cgets_s got %Iu %s\n", got, buf);

    console_mark();
    console_type("wide\r");
    ret = p_cgetws_s(wbuf, ARRAY_SIZE(wbuf), &got);
    ok(!ret, "_cgetws_s returned %d\n", ret);
    ok(got == 4 && !wcscmp(wbuf, L"wide"), "_cgetws_s got %Iu %s\n", got, wine_dbgstr_w(wbuf));

    console_mark();
    console_type("xyz\r");
    wbuf[0] = 10;
    ok(p_cgetws(wbuf) == wbuf + 2, "_cgetws did not return buffer + 2\n");
    ok(wbuf[1] == 3 && !wcscmp(wbuf + 2, L"xyz"), "_cgetws got %u %s\n", wbuf[1], wine_dbgstr_w(wbuf + 2));

    EXPECT_IPH(1);
    ret = p_cgets_s(NULL, 10, &got);
    ok(ret == EINVAL, "_cgets_s returned %d\n", ret);
    CHECK_IPH(1, EINVAL);
    EXPECT_IPH(1);
    ret = p_cgets_s(buf, 0, &got);
    ok(ret == EINVAL, "_cgets_s returned %d\n", ret);
    CHECK_IPH(1, EINVAL);
    strcpy(buf, "keep");
    EXPECT_IPH(1);
    ret = p_cgets_s(buf, sizeof(buf), NULL);
    ok(ret == EINVAL, "_cgets_s returned %d\n", ret);
    CHECK_IPH(1, EINVAL);
    ok(!buf[0], "_cgets_s did not empty the buffer\n");
    EXPECT_IPH(1);
    ret = p_cgetws_s(NULL, 10, &got);
    ok(ret == EINVAL, "_cgetws_s returned %d\n", ret);
    CHECK_IPH(1, EINVAL);
    EXPECT_IPH(1);
    ok(p_cgetws(NULL) == NULL, "_cgetws did not fail\n");
    CHECK_IPH(1, EINVAL);
    FlushConsoleInputBuffer(con_in);
}

static void test_getws_s(void)
{
    static const char text[] = "line1\r\nabcdefghij\n";
    wchar_t buf[16];
    int fd, saved;

    /* text mode: in binary mode the wide functions write their UTF-16 units unconverted */
    fd = _open(capture_path, _O_CREAT | _O_TRUNC | _O_WRONLY | _O_TEXT, _S_IREAD | _S_IWRITE);
    _write(fd, text, sizeof(text) - 1);
    _close(fd);

    saved = _dup(0);
    fd = _open(capture_path, _O_RDONLY | _O_TEXT);
    _dup2(fd, 0);
    _close(fd);
    clearerr(stdin);

    ok(p_getws_s(buf, ARRAY_SIZE(buf)) == buf, "_getws_s failed\n");
    ok(!wcscmp(buf, L"line1"), "_getws_s got %s\n", wine_dbgstr_w(buf));
    buf[0] = 'X';
    EXPECT_IPH(1);
    ok(p_getws_s(buf, 5) == NULL, "_getws_s did not fail\n");
    CHECK_IPH(1, ERANGE);
    ok(!buf[0], "_getws_s did not empty the buffer\n");
    EXPECT_IPH(1);
    ok(p_getws_s(NULL, 5) == NULL, "_getws_s did not fail\n");
    CHECK_IPH(1, EINVAL);
    EXPECT_IPH(1);
    ok(p_getws_s(buf, 0) == NULL, "_getws_s did not fail\n");
    CHECK_IPH(1, EINVAL);

    _dup2(saved, 0);
    _close(saved);
    clearerr(stdin);
}

/* ---- multibyte ---------------------------------------------------------------------------------------------------------------------------------- */

static void test_ismbb(void)
{
    _locale_t jp = p_create_locale(LC_ALL, "Japanese_Japan.932");
    int cp = p_getmbcp();

    ok(p_ismbbalnum('a') == 1 && p_ismbbalnum('5') == 1 && !p_ismbbalnum('!') && !p_ismbbalnum(' '), "_ismbbalnum is wrong\n");
    ok(p_ismbbalpha('Z') == 1 && !p_ismbbalpha('5'), "_ismbbalpha is wrong\n");
    ok(p_ismbbgraph('!') == 1 && p_ismbbgraph('a') == 1 && !p_ismbbgraph(' '), "_ismbbgraph is wrong\n");
    ok(p_ismbbprint(' ') == 1 && p_ismbbprint('a') == 1 && !p_ismbbprint('\n'), "_ismbbprint is wrong\n");
    ok(p_ismbbpunct('!') == 1 && !p_ismbbpunct('a') && !p_ismbbpunct(' '), "_ismbbpunct is wrong\n");
    ok(p_ismbbalnum(0x100 | 'a') == 1, "_ismbbalnum does not look at the low byte only\n");

    /* code page 932: 0xa1 .. 0xa5 are katakana punctuation (_MP), 0xa6 .. 0xdf katakana letters (_MS) */
    p_setmbcp(932);
    ok(p_ismbbkalnum(0xb1) == 1 && !p_ismbbkalnum(0xa1) && !p_ismbbkalnum('a'), "_ismbbkalnum is wrong\n");
    ok(p_ismbbkpunct(0xa1) == 1 && !p_ismbbkpunct(0xb1) && !p_ismbbkpunct('!'), "_ismbbkpunct is wrong\n");
    ok(p_ismbbkprint(0xa1) == 1 && p_ismbbkprint(0xb1) == 1 && !p_ismbbkprint('a'), "_ismbbkprint is wrong\n");
    ok(p_ismbbalpha(0xb1) == 1 && !p_ismbbalpha(0xa1), "_ismbbalpha is wrong in code page 932\n");
    ok(p_ismbbpunct(0xa1) == 1 && p_ismbbgraph(0xa1) == 1 && p_ismbbprint(0xb1) == 1, "_ismbbpunct / graph / print are wrong in code page 932\n");
    ok(!p_ismbbalnum(0x81), "_ismbbalnum takes a lead byte\n");
    p_setmbcp(1252);
    ok(!p_ismbbkalnum(0xb1) && !p_ismbbkpunct(0xa1), "_ismbbk* is wrong in code page 1252\n");
    ok(p___p__mbcasemap() != NULL, "__p__mbcasemap returned NULL\n");
    p_setmbcp(cp);

    if (jp)
    {
        ok(p_ismbbkalnum_l(0xb1, jp) == 1 && p_ismbbkpunct_l(0xa1, jp) == 1 && p_ismbbkprint_l(0xb1, jp) == 1, "_ismbbk*_l is wrong\n");
        ok(p_ismbbalnum_l(0xb1, jp) == 1 && p_ismbbalpha_l(0xb1, jp) == 1 && p_ismbbpunct_l(0xa1, jp) == 1, "_ismbb*_l is wrong\n");
        ok(p_ismbbgraph_l(0xa1, jp) == 1 && p_ismbbprint_l(0xa1, jp) == 1, "_ismbbgraph_l / print_l is wrong\n");
        ok(p_ismbbalnum_l('x', NULL) == 1 && !p_ismbbkalnum_l(0xb1, NULL), "_ismbb*_l without a locale is wrong\n");
    }
    else
        skip("no Japanese locale\n");

    ok(p_iswcsym_l('_', NULL) && p_iswcsym_l('a', NULL) && p_iswcsym_l('7', NULL) && !p_iswcsym_l('-', NULL), "_iswcsym_l is wrong\n");
    ok(p_iswcsymf_l('_', NULL) && p_iswcsymf_l('a', NULL) && !p_iswcsymf_l('7', NULL), "_iswcsymf_l is wrong\n");
    ok(p___wcsncnt(L"abc", 2) == 2 && p___wcsncnt(L"abc", 10) == 3 && p___wcsncnt(L"", 5) == 0, "__wcsncnt is wrong\n");

    if (jp) p_free_locale(jp);
}

static void test_mbs_set(void)
{
    unsigned char buf[16];
    int cp = p_getmbcp(), ret;
    _locale_t jp = p_create_locale(LC_ALL, "Japanese_Japan.932");

    strcpy((char *)buf, "abc");
    ret = p_strset_s((char *)buf, 4, 'z');
    ok(!ret && !strcmp((char *)buf, "zzz"), "_strset_s returned %d %s\n", ret, buf);
    EXPECT_IPH(1);
    ret = p_strset_s((char *)buf, 3, 'y');
    ok(ret == EINVAL && !buf[0], "_strset_s returned %d %s\n", ret, buf);
    CHECK_IPH(1, EINVAL);
    EXPECT_IPH(1);
    ret = p_strset_s(NULL, 3, 'y');
    ok(ret == EINVAL, "_strset_s returned %d\n", ret);
    CHECK_IPH(1, EINVAL);

    p_setmbcp(932);
    strcpy((char *)buf, "abcd");
    ret = p_mbsset_s(buf, sizeof(buf), 0x8140);
    ok(!ret && !strcmp((char *)buf, "\x81\x40\x81\x40"), "_mbsset_s returned %d %s\n", ret, buf);
    /* an odd number of bytes: the last character does not fit and is cut */
    strcpy((char *)buf, "abc");
    EXPECT_IPH(0);
    ret = p_mbsset_s(buf, sizeof(buf), 0x8140);
    ok(ret == EILSEQ && !strcmp((char *)buf, "\x81\x40"), "_mbsset_s returned %d %s\n", ret, buf);
    CHECK_IPH(0, EILSEQ);
    /* a lead byte alone is not a character */
    strcpy((char *)buf, "abc");
    EXPECT_IPH(0);
    ret = p_mbsset_s(buf, sizeof(buf), 0x81);
    ok(ret == EILSEQ && !buf[0], "_mbsset_s returned %d %s\n", ret, buf);
    CHECK_IPH(0, EILSEQ);
    strcpy((char *)buf, "abc");
    ret = p_mbsset_s(buf, sizeof(buf), 'q');
    ok(!ret && !strcmp((char *)buf, "qqq"), "_mbsset_s returned %d %s\n", ret, buf);
    strcpy((char *)buf, "abcd");
    EXPECT_IPH(1);
    ret = p_mbsset_s(buf, 4, 0x8140);
    ok(ret == EINVAL && !buf[0], "_mbsset_s returned %d %s\n", ret, buf);
    CHECK_IPH(1, EINVAL);
    EXPECT_IPH(1);
    ret = p_mbsset_s(NULL, 4, 'a');
    ok(ret == EINVAL, "_mbsset_s returned %d\n", ret);
    CHECK_IPH(1, EINVAL);

    strcpy((char *)buf, "abcdef");
    ret = p_mbsnset_s(buf, sizeof(buf), 0x8140, 2);
    ok(!ret && !strcmp((char *)buf, "\x81\x40\x81\x40" "ef"), "_mbsnset_s returned %d %s\n", ret, buf);
    strcpy((char *)buf, "abcdef");
    ret = p_mbsnset_s(buf, sizeof(buf), 'x', 2);
    ok(!ret && !strcmp((char *)buf, "xxcdef"), "_mbsnset_s returned %d %s\n", ret, buf);
    ok(!p_mbsnset_s(NULL, 0, 'x', 0), "_mbsnset_s failed on nothing\n");
    strcpy((char *)buf, "abcdef");
    EXPECT_IPH(1);
    ret = p_mbsnset_s(buf, 6, 'x', 2);
    ok(ret == EINVAL && !buf[0], "_mbsnset_s returned %d %s\n", ret, buf);
    CHECK_IPH(1, EINVAL);

    strcpy((char *)buf, "abcdef");
    ret = p_mbsnbset_s(buf, sizeof(buf), 0x8140, 3);
    ok(!ret && !strcmp((char *)buf, "\x81\x40 def"), "_mbsnbset_s returned %d %s\n", ret, buf);
    strcpy((char *)buf, "abcdef");
    ret = p_mbsnbset_s(buf, sizeof(buf), 0x8140, 4);
    ok(!ret && !strcmp((char *)buf, "\x81\x40\x81\x40" "ef"), "_mbsnbset_s returned %d %s\n", ret, buf);
    strcpy((char *)buf, "abcdef");
    EXPECT_IPH(1);
    ret = p_mbsnbset_s(NULL, 3, 'x', 1);
    ok(ret == EINVAL, "_mbsnbset_s returned %d\n", ret);
    CHECK_IPH(1, EINVAL);
    p_setmbcp(cp);

    if (jp)
    {
        strcpy((char *)buf, "ab");
        ret = p_mbsset_s_l(buf, sizeof(buf), 0x8141, jp);
        ok(!ret && !strcmp((char *)buf, "\x81\x41"), "_mbsset_s_l returned %d %s\n", ret, buf);
        strcpy((char *)buf, "abcd");
        ret = p_mbsnset_s_l(buf, sizeof(buf), 0x8141, 1, jp);
        ok(!ret && !strcmp((char *)buf, "\x81\x41" "cd"), "_mbsnset_s_l returned %d %s\n", ret, buf);
        strcpy((char *)buf, "abcd");
        ret = p_mbsnbset_s_l(buf, sizeof(buf), 0x8141, 1, jp);
        ok(!ret && !strcmp((char *)buf, " bcd"), "_mbsnbset_s_l returned %d %s\n", ret, buf);
        p_free_locale(jp);
    }
}

static void test_mbs_cat_coll(void)
{
    unsigned char buf[16];
    const unsigned char *s;
    int cp = p_getmbcp(), ret;
    _locale_t jp = p_create_locale(LC_ALL, "Japanese_Japan.932");

    p_setmbcp(932);
    strcpy((char *)buf, "ab");
    ret = p_mbsncat_s(buf, sizeof(buf), (const unsigned char *)"\x81\x40\x81\x41" "c", 2);
    ok(!ret && !strcmp((char *)buf, "ab\x81\x40\x81\x41"), "_mbsncat_s returned %d %s\n", ret, buf);
    strcpy((char *)buf, "ab");
    ret = p_mbsncat_s(buf, sizeof(buf), (const unsigned char *)"xyz", 5);
    ok(!ret && !strcmp((char *)buf, "abxyz"), "_mbsncat_s returned %d %s\n", ret, buf);
    /* a lead byte left at the end of the destination is overwritten */
    strcpy((char *)buf, "a\x81");
    ret = p_mbsncat_s(buf, sizeof(buf), (const unsigned char *)"z", 1);
    ok(!ret && !strcmp((char *)buf, "az"), "_mbsncat_s returned %d %s\n", ret, buf);
    /* too small: emptied, ERANGE; with _TRUNCATE: the whole characters that fit, STRUNCATE */
    strcpy((char *)buf, "ab");
    EXPECT_IPH(1);
    ret = p_mbsncat_s(buf, 5, (const unsigned char *)"\x81\x40\x81\x41", 2);
    ok(ret == ERANGE && !buf[0], "_mbsncat_s returned %d %s\n", ret, buf);
    CHECK_IPH(1, ERANGE);
    strcpy((char *)buf, "ab");
    ret = p_mbsncat_s(buf, 6, (const unsigned char *)"\x81\x40\x81\x41", _TRUNCATE);
    ok(ret == STRUNCATE && !strcmp((char *)buf, "ab\x81\x40"), "_mbsncat_s returned %d %s\n", ret, buf);
    /* a source ending in half a character */
    strcpy((char *)buf, "ab");
    EXPECT_IPH(0);
    ret = p_mbsncat_s(buf, sizeof(buf), (const unsigned char *)"c\x81", 5);
    ok(ret == EILSEQ && !strcmp((char *)buf, "abc"), "_mbsncat_s returned %d %s\n", ret, buf);
    CHECK_IPH(0, EILSEQ);
    EXPECT_IPH(1);
    ret = p_mbsncat_s(buf, sizeof(buf), NULL, 1);
    ok(ret == EINVAL && !buf[0], "_mbsncat_s returned %d %s\n", ret, buf);
    CHECK_IPH(1, EINVAL);
    ok(!p_mbsncat_s(NULL, 0, NULL, 0), "_mbsncat_s failed on nothing\n");
    memcpy(buf, "abcd", 4);
    EXPECT_IPH(1);
    ret = p_mbsncat_s(buf, 4, (const unsigned char *)"x", 1);
    ok(ret == EINVAL && !buf[0], "_mbsncat_s returned %d %s\n", ret, buf);
    CHECK_IPH(1, EINVAL);

    ok(p_mbsncoll((const unsigned char *)"abc", (const unsigned char *)"abd", 2) == 0, "_mbsncoll compared past n\n");
    ok(p_mbsncoll((const unsigned char *)"abc", (const unsigned char *)"abd", 3) < 0, "_mbsncoll is wrong\n");
    ok(p_mbsncoll((const unsigned char *)"\x82\xa0z", (const unsigned char *)"\x82\xa0y", 1) == 0, "_mbsncoll counts bytes, not characters\n");
    ok(p_mbsncoll((const unsigned char *)"\x82\xa0z", (const unsigned char *)"\x82\xa0y", 2) > 0, "_mbsncoll is wrong\n");
    ok(p_mbsnicoll((const unsigned char *)"ABC", (const unsigned char *)"abd", 2) == 0, "_mbsnicoll is wrong\n");
    ok(p_mbsnicoll((const unsigned char *)"ABC", (const unsigned char *)"abd", 3) < 0, "_mbsnicoll is wrong\n");
    ok(p_mbsncoll((const unsigned char *)"a", (const unsigned char *)"b", 0) == 0, "_mbsncoll of 0 characters is not 0\n");
    EXPECT_IPH(1);
    ok(p_mbsncoll(NULL, (const unsigned char *)"a", 1) == NLSCMPERROR, "_mbsncoll did not fail\n");
    CHECK_IPH(1, EINVAL);
    EXPECT_IPH(1);
    ok(p_mbsnicoll((const unsigned char *)"a", NULL, 1) == NLSCMPERROR, "_mbsnicoll did not fail\n");
    CHECK_IPH(1, EINVAL);
    p_setmbcp(cp);
    ok(p_mbsncoll((const unsigned char *)"abc", (const unsigned char *)"abd", 2) == 0, "_mbsncoll is wrong in code page %d\n", cp);

    if (jp)
    {
        s = (const unsigned char *)"\x81\x40" "a";
        ok(p_mbsninc_l(s, 1, jp) == s + 2, "_mbsninc_l stepped %d bytes\n", (int)(p_mbsninc_l(s, 1, jp) - s));
        ok(p_mbsninc_l(s, 5, jp) == s + 3, "_mbsninc_l went past the end\n");
        s = (const unsigned char *)"a\x81";
        ok(p_mbsninc_l(s, 2, jp) == s + 1, "_mbsninc_l stepped over half a character\n");
        ok(p_mbsninc_l(NULL, 1, jp) == NULL, "_mbsninc_l of NULL is not NULL\n");

        s = (const unsigned char *)"\x81\x40\x40";
        ok(p_mbsstr_l(s, (const unsigned char *)"\x40", jp) == s + 2, "_mbsstr_l found a trail byte\n");
        ok(p_mbsstr_l(s, (const unsigned char *)"\x40", NULL) == s + 1 || p_getmbcp() == 932, "_mbsstr_l is wrong in a single-byte code page\n");
        ok(p_mbsstr_l(s, (const unsigned char *)"", jp) == s, "_mbsstr_l of an empty needle is wrong\n");
        ok(p_mbsstr_l(s, (const unsigned char *)"zz", jp) == NULL, "_mbsstr_l found what is not there\n");
        EXPECT_IPH(1);
        ok(p_mbsstr_l(NULL, (const unsigned char *)"a", jp) == NULL, "_mbsstr_l did not fail\n");
        CHECK_IPH(1, EINVAL);

        ok(p_mbsncoll_l((const unsigned char *)"\x82\xa0z", (const unsigned char *)"\x82\xa0y", 1, jp) == 0, "_mbsncoll_l is wrong\n");
        ok(p_mbsnicoll_l((const unsigned char *)"Ab", (const unsigned char *)"aC", 1, jp) == 0, "_mbsnicoll_l is wrong\n");
        strcpy((char *)buf, "x");
        ok(!p_mbsncat_s_l(buf, sizeof(buf), (const unsigned char *)"\x81\x40", 1, jp) && !strcmp((char *)buf, "x\x81\x40"),
           "_mbsncat_s_l is wrong\n");

        ok(p_mbstrnlen_l("\x81\x40" "ab", 10, jp) == 3, "_mbstrnlen_l returned %Id\n", p_mbstrnlen_l("\x81\x40" "ab", 10, jp));
        /* when the walk reaches size, Microsoft's mbstrnlen.c returns size itself, not the character count */
        ok(p_mbstrnlen_l("\x81\x40" "ab", 3, jp) == 3, "_mbstrnlen_l returned %Id\n", p_mbstrnlen_l("\x81\x40" "ab", 3, jp));
        ok(p_mbstrnlen_l("\x81\x40" "abc", 4, jp) == 4, "_mbstrnlen_l returned %Id\n", p_mbstrnlen_l("\x81\x40" "abc", 4, jp));
        p_free_locale(jp);
    }
    ok(p_mbstrnlen("abcdef", 3) == 3 && p_mbstrnlen("ab", 10) == 2, "_mbstrnlen is wrong\n");
    EXPECT_IPH(1);
    ok(p_mbstrnlen(NULL, 3) == (size_t)-1, "_mbstrnlen did not fail\n");
    CHECK_IPH(1, EINVAL);
}

/* ---- C runtime helpers -------------------------------------------------------------------------------------------------------------------------- */

static void *lsearch_context;

static int __cdecl lsearch_compare(void *context, const void *a, const void *b)
{
    lsearch_context = context;
    return *(const int *)a - *(const int *)b;
}

static void test_lsearch_s(void)
{
    int array[8] = { 1, 2, 3 }, key = 2;
    unsigned int num = 3;
    int *found;

    found = p_lsearch_s(&key, array, &num, sizeof(int), lsearch_compare, (void *)0x1234);
    ok(found == array + 1 && num == 3, "_lsearch_s found %p, num %u\n", found, num);
    ok(lsearch_context == (void *)0x1234, "the context was %p\n", lsearch_context);
    key = 7;
    found = p_lsearch_s(&key, array, &num, sizeof(int), lsearch_compare, NULL);
    ok(found == array + 3 && num == 4 && array[3] == 7, "_lsearch_s did not append: %p, num %u\n", found, num);

    EXPECT_IPH(1);
    ok(p_lsearch_s(NULL, array, &num, sizeof(int), lsearch_compare, NULL) == NULL, "_lsearch_s did not fail\n");
    CHECK_IPH(1, EINVAL);
    EXPECT_IPH(1);
    ok(p_lsearch_s(&key, array, NULL, sizeof(int), lsearch_compare, NULL) == NULL, "_lsearch_s did not fail\n");
    CHECK_IPH(1, EINVAL);
    EXPECT_IPH(1);
    ok(p_lsearch_s(&key, NULL, &num, sizeof(int), lsearch_compare, NULL) == NULL, "_lsearch_s did not fail\n");
    CHECK_IPH(1, EINVAL);
    EXPECT_IPH(1);
    ok(p_lsearch_s(&key, array, &num, 0, lsearch_compare, NULL) == NULL, "_lsearch_s did not fail\n");
    CHECK_IPH(1, EINVAL);
    EXPECT_IPH(1);
    ok(p_lsearch_s(&key, array, &num, sizeof(int), NULL, NULL) == NULL, "_lsearch_s did not fail\n");
    CHECK_IPH(1, EINVAL);
}

static void test_strerror_s(void)
{
    char buf[128];
    int ret;

    *p_errno() = ENOENT;
    ret = p_strerror_s(buf, sizeof(buf), "msg");
    ok(!ret && !strcmp(buf, "msg: No such file or directory\n"), "_strerror_s returned %d %s\n", ret, buf);
    *p_errno() = ENOENT;
    ret = p_strerror_s(buf, sizeof(buf), NULL);
    ok(!ret && !strcmp(buf, "No such file or directory\n"), "_strerror_s returned %d %s\n", ret, buf);
    *p_errno() = ENOENT;
    ret = p_strerror_s(buf, sizeof(buf), "");
    ok(!ret && !strcmp(buf, "No such file or directory\n"), "_strerror_s returned %d %s\n", ret, buf);
    /* cut to fit: the message leaves room for ": \n", the text for "\n" */
    *p_errno() = ENOENT;
    ret = p_strerror_s(buf, 8, "message");
    ok(!ret && !strcmp(buf, "mess: \n"), "_strerror_s returned %d %s\n", ret, buf);
    *p_errno() = ENOENT;
    ret = p_strerror_s(buf, 6, NULL);
    ok(!ret && !strcmp(buf, "No s\n"), "_strerror_s returned %d %s\n", ret, buf);

    EXPECT_IPH(1);
    ok(p_strerror_s(NULL, 10, "m") == EINVAL, "_strerror_s did not fail\n");
    CHECK_IPH(1, EINVAL);
    EXPECT_IPH(1);
    ok(p_strerror_s(buf, 0, "m") == EINVAL, "_strerror_s did not fail\n");
    CHECK_IPH(1, EINVAL);
}

static void test_umask_s(void)
{
    int old = -1, first;

    ok(!p_umask_s(0, &first), "_umask_s failed\n");
    ok(!p_umask_s(_S_IWRITE, &old) && old == 0, "_umask_s returned the old mask %#x\n", old);
    ok(!p_umask_s(0, &old) && old == _S_IWRITE, "_umask_s returned the old mask %#x\n", old);
    old = -1;
    EXPECT_IPH(1);
    ok(p_umask_s(0x1000, &old) == EINVAL, "_umask_s took a bad mode\n");
    CHECK_IPH(1, EINVAL);
    ok(old == 0, "the old mask is %#x\n", old);
    EXPECT_IPH(1);
    ok(p_umask_s(0, NULL) == EINVAL, "_umask_s took no pointer\n");
    CHECK_IPH(1, EINVAL);
    p_umask_s(first, &old);
}

static void test_find32i64(void)
{
    char dir[MAX_PATH], path[MAX_PATH], spec[MAX_PATH], cwd[MAX_PATH], *res;
    wchar_t wspec[MAX_PATH], wcwd[MAX_PATH];
    struct _finddata32i64_t fd;
    struct _wfinddata32i64_t wfd;
    __time32_t now = (__time32_t)time(NULL);
    intptr_t h;
    int f;

    GetTempPathA(MAX_PATH, dir);
    strcat(dir, "tcos_find");
    CreateDirectoryA(dir, NULL);
    sprintf(path, "%s\\file.txt", dir);
    f = _open(path, _O_CREAT | _O_TRUNC | _O_WRONLY | _O_BINARY, _S_IREAD | _S_IWRITE);
    _write(f, "12345", 5);
    _close(f);
    sprintf(spec, "%s\\*.txt", dir);

    h = p_findfirst32i64(spec, &fd);
    ok(h != -1, "_findfirst32i64 failed, errno %d\n", *p_errno());
    if (h != -1)
    {
        ok(!strcmp(fd.name, "file.txt"), "name %s\n", fd.name);
        ok(fd.size == 5, "size %I64d\n", fd.size);
        ok(fd.attrib & _A_ARCH, "attrib %#x\n", fd.attrib);
        ok(fd.time_write >= now - 86400 && fd.time_write <= now + 86400, "time_write %ld, now %ld\n", (long)fd.time_write, (long)now);
        *p_errno() = 0;
        ok(p_findnext32i64(h, &fd) == -1 && *p_errno() == ENOENT, "_findnext32i64 found more\n");
        p_findclose(h);
    }
    MultiByteToWideChar(CP_ACP, 0, spec, -1, wspec, MAX_PATH);
    h = p_wfindfirst32i64(wspec, &wfd);
    ok(h != -1, "_wfindfirst32i64 failed, errno %d\n", *p_errno());
    if (h != -1)
    {
        ok(!wcscmp(wfd.name, L"file.txt") && wfd.size == 5, "got %s %I64d\n", wine_dbgstr_w(wfd.name), wfd.size);
        ok(p_wfindnext32i64(h, &wfd) == -1, "_wfindnext32i64 found more\n");
        p_findclose(h);
    }
    sprintf(spec, "%s\\*.none", dir);
    *p_errno() = 0;
    ok(p_findfirst32i64(spec, &fd) == -1 && *p_errno() == ENOENT, "_findfirst32i64 found a missing file, errno %d\n", *p_errno());
    DeleteFileA(path);
    RemoveDirectoryA(dir);

    res = p_getdcwd_nolock(0, cwd, sizeof(cwd));
    ok(res == cwd, "_getdcwd_nolock failed\n");
    ok(!strcmp(cwd, p_getdcwd(0, path, sizeof(path))), "_getdcwd_nolock got %s\n", cwd);
    ok(p_wgetdcwd_nolock(0, wcwd, MAX_PATH) == wcwd, "_wgetdcwd_nolock failed\n");
    *p_errno() = 0;
    ok(p_getdcwd_nolock(0, cwd, 1) == NULL && *p_errno() == ERANGE, "_getdcwd_nolock took a small buffer\n");
}

static void test_heap(void)
{
    char *block;
    int *ints;
    size_t value, old;

    /* _malloca's markers: 0xdddd before a heap block, 0xcccc before one on the stack */
    block = malloc(N(16, 8) + 32);
    *(unsigned int *)block = 0xcccc;
    p_freea(block + N(16, 8));
    ok(p_msize(block) >= N(16, 8) + 32, "_freea freed a stack block\n");
    *(unsigned int *)block = 0xdddd;
    p_freea(block + N(16, 8));      /* freed: nothing to check but that it does not crash */
    block = malloc(N(16, 8) + 8);
    *(unsigned int *)block = 0xdddd;
    p_freea_s(block + N(16, 8));
    p_freea(NULL);

    ints = malloc(2 * sizeof(int));
    ints[0] = 1;
    ints[1] = 2;
    ints = p_recalloc_crt(ints, 4, sizeof(int));
    ok(ints && ints[0] == 1 && ints[1] == 2 && !ints[2] && !ints[3], "_recalloc_crt did not keep and clear\n");
    free(ints);

    ok(p_set_malloc_crt_max_wait(5) == 0, "the first wait is not 0\n");
    ok(p_set_malloc_crt_max_wait(0) == 5, "_set_malloc_crt_max_wait did not keep the value\n");

    ok(!p_get_amblksiz(&old), "_get_amblksiz failed\n");
    ok(!p_set_amblksiz(64), "_set_amblksiz failed\n");
    ok(!p_get_amblksiz(&value) && value == 64, "_get_amblksiz got %Iu\n", value);
    EXPECT_IPH(1);
    ok(p_set_amblksiz(0) == EINVAL, "_set_amblksiz took 0\n");
    CHECK_IPH(1, EINVAL);
    EXPECT_IPH(1);
    ok(p_get_amblksiz(NULL) == EINVAL, "_get_amblksiz took NULL\n");
    CHECK_IPH(1, EINVAL);
    p_set_amblksiz(old);

    *p_errno() = 0;
    ok(p_heapused(&value, &old) == 0 && *p_errno() == ENOSYS, "_heapused: errno %d\n", *p_errno());

    if (hcrt80)
    {
        ints = p80_calloc_crt(3, sizeof(int));
        ok(ints && !ints[0] && !ints[2], "@_calloc_crt@8 failed\n");
        ints = p80_realloc_crt(ints, 8 * sizeof(int));
        ok(ints && !ints[0], "@_realloc_crt@8 failed\n");
        p80_free(ints);
    }
}

static void test_errors_and_info(void)
{
    struct tm tm;
    SYSTEMTIME st;
    unsigned int ms, ret;
    int type;

    p_dosmaperr(ERROR_FILE_NOT_FOUND);
    ok(*p_errno() == ENOENT && *p_doserrno() == ERROR_FILE_NOT_FOUND, "errno %d doserrno %lu\n", *p_errno(), *p_doserrno());
    p_dosmaperr(ERROR_ACCESS_DENIED);
    ok(*p_errno() == EACCES, "errno %d\n", *p_errno());
    p_dosmaperr(ERROR_NOT_READY);          /* in the ERROR_WRITE_PROTECT .. ERROR_SHARING_BUFFER_EXCEEDED range */
    ok(*p_errno() == EACCES && *p_doserrno() == ERROR_NOT_READY, "errno %d\n", *p_errno());
    p_dosmaperr(ERROR_INVALID_STACKSEG);   /* in the ERROR_INVALID_STARTING_CODESEG .. ERROR_INFLOOP_IN_RELOC_CHAIN range */
    ok(*p_errno() == ENOEXEC, "errno %d\n", *p_errno());
    p_dosmaperr(ERROR_NOT_ENOUGH_MEMORY);
    ok(*p_errno() == ENOMEM, "errno %d\n", *p_errno());
    p_dosmaperr(12345);
    ok(*p_errno() == EINVAL && *p_doserrno() == 12345, "errno %d\n", *p_errno());

    type = p_get_app_type();
    p_set_app_type(2);
    ok(p_get_app_type() == 2, "__get_app_type returned %d\n", p_get_app_type());
    p_set_app_type(type);

    GetLocalTime(&st);
    memset(&tm, 0xcc, sizeof(tm));
    ms = p_getsystime(&tm);
    ok(ms < 1000, "_getsystime returned %u\n", ms);
    ok(tm.tm_year + 1900 == st.wYear || tm.tm_year + 1900 == st.wYear + 1, "year %d\n", tm.tm_year);
    ok(tm.tm_mon >= 0 && tm.tm_mon < 12 && tm.tm_mday >= 1 && tm.tm_mday <= 31 && tm.tm_yday >= 0 && tm.tm_yday <= 365, "bad date\n");
    ok(tm.tm_isdst == 0 || tm.tm_isdst == 1, "tm_isdst %d\n", tm.tm_isdst);
    EXPECT_IPH(1);
    ok(p_getsystime(NULL) == 0, "_getsystime of NULL\n");
    CHECK_IPH(1, EINVAL);

    /* the time it is: nothing changes when the process may set it, and the system error comes back when it may not */
    ms = p_getsystime(&tm);
    SetLastError(0xdeadbeef);
    ret = p_setsystime(&tm, ms);
    ok(ret == 0 || ret == GetLastError(), "_setsystime returned %u, last error %lu\n", ret, GetLastError());
    EXPECT_IPH(1);
    ok(p_setsystime(NULL, 0) == EINVAL, "_setsystime of NULL\n");
    CHECK_IPH(1, EINVAL);

    if (hcrt80)
    {
        OSVERSIONINFOA osvi;
        unsigned int winver = 0;

        osvi.dwOSVersionInfoSize = sizeof(osvi);
        GetVersionExA(&osvi);
        ok(*p80_p__osplatform() == osvi.dwPlatformId, "_osplatform %u\n", *p80_p__osplatform());
        ok(!p80_get_winver(&winver) && winver == ((osvi.dwMajorVersion << 8) | osvi.dwMinorVersion), "_get_winver got %#x\n", winver);
        invalid_parameter_calls = 0;
        ok(p80_get_winver(NULL) == EINVAL, "_get_winver took NULL\n");
        ok(invalid_parameter_calls == 1, "the msvcr80 handler was not called\n");
    }
}

/* ---- thread data -------------------------------------------------------------------------------------------------------------------------------- */

/* the start of Microsoft's _tiddata, which Wine's thread_data_t keeps */
typedef struct { DWORD tid; HANDLE handle; int err; unsigned long doserr; int fpds; unsigned int holdrand; } t_ptd_head;

static DWORD WINAPI image_base_thread(void *arg)
{
    return p80_GetImageBase() == 0 && p80_GetThrowImageBase() == 0;
}

static void test_thread_data(void)
{
    fls_getvalue_func getter;
    DWORD index, slot;
    t_ptd_head *ptd;

    index = p_get_flsindex();
    ok(p_fls_getvalue(index) == p_getptd(), "__fls_getvalue(__get_flsindex()) is not the ptd\n");
    getter = p_set_flsgetvalue();
    ok(getter != NULL && getter(index) == p_getptd(), "__set_flsgetvalue returned a getter that does not give the ptd\n");
    ok(p_get_tlsindex() != TLS_OUT_OF_INDEXES, "__get_tlsindex failed\n");
    ok(TlsGetValue(p_get_tlsindex()) == (void *)getter, "the getter is not cached in the __get_tlsindex slot\n");
    ok(p_set_flsgetvalue() == getter, "__set_flsgetvalue changed\n");
    slot = TlsAlloc();
    ok(p_fls_setvalue(slot, (void *)0x1234), "__fls_setvalue failed\n");
    ok(p_fls_getvalue(slot) == (void *)0x1234 && TlsGetValue(slot) == (void *)0x1234, "__fls_setvalue did not set the value\n");
    TlsFree(slot);
    ok(((t_ptd_head *)p_getptd())->tid == GetCurrentThreadId(), "the ptd is not the thread's\n");

    ptd = calloc(1, 0x1000);
    p_initptd(ptd, NULL);
    ok(ptd->holdrand == 1, "_initptd set the seed to %u\n", ptd->holdrand);
    p_freefls(ptd);
    p_freefls(NULL);

    if (hcrt80)
    {
        HANDLE thread;
        DWORD code = 0;

        ok(p80_fls_getvalue(p80_get_flsindex()) == p80_getptd(), "msvcr80's __fls_getvalue is not its ptd\n");
#ifdef _WIN64
        p80_SetImageBase(0x140000000);
        p80_SetThrowImageBase(0x180000000);
        ok(p80_GetImageBase() == 0x140000000 && p80_GetThrowImageBase() == 0x180000000, "the image bases were not kept\n");
        thread = CreateThread(NULL, 0, image_base_thread, NULL, 0, NULL);
        WaitForSingleObject(thread, INFINITE);
        GetExitCodeThread(thread, &code);
        CloseHandle(thread);
        ok(code == 1, "the image bases are not per thread\n");
        p80_SetImageBase(0);
        p80_SetThrowImageBase(0);
#endif
        p80_NLG_Dispatch2();
        p80_NLG_Return2();
    }
}

/* ---- C++ support -------------------------------------------------------------------------------------------------------------------------------- */

static void __cdecl dummy_handler(void) { }
static void __cdecl dummy_se(unsigned int code, EXCEPTION_POINTERS *ep) { }
static int __cdecl dummy_new(size_t size) { return 0; }

static void test_type_info(void)
{
    t_type_info ti = { NULL, NULL, ".H" }, ti2 = { NULL, NULL, ".?AVfoo@@" };
    t_node root = { NULL, NULL }, *node;
    const char *name;
    char *undname;

    name = p_Name_base(&ti, &root);
    ok(name && !strcmp(name, "int"), "_Name_base returned %s\n", name);
    ok(ti.name == name, "the name is not kept in the type_info\n");
    ok(root.next && root.next->memPtr == name, "the name is not in the list\n");
    ok(p_Name_base(&ti, &root) == name, "_Name_base made a second name\n");
    node = root.next;
    ok(node && !node->next, "the list has more than one name\n");
    root.next = NULL;
    free(node);
    p_Type_info_dtor(&ti);
    ok(ti.name == NULL, "_Type_info_dtor did not free the name\n");

    name = p_Name_base_internal(&ti2, NULL);
    ok(name && !strcmp(name, "class foo"), "_Name_base_internal returned %s\n", name);
    p_Type_info_dtor_internal(&ti2);
    ok(ti2.name == NULL, "_Type_info_dtor_internal did not free the name\n");
    name = p_Name_base(&ti2, NULL);
    ok(name && !strcmp(name, "class foo"), "_Name_base returned %s\n", name);
    p_type_info_dtor_internal_method(&ti2);
    ok(ti2.name == NULL, "_type_info_dtor_internal_method did not free the name\n");

    undname = p_unDNameHelper(NULL, "?foo@@YAXXZ", 0, 0);
    ok(undname && !strcmp(undname, "void __cdecl foo(void)"), "__unDNameHelper returned %s\n", undname);
    free(undname);
}

static void test_zero_setters(void)
{
    handler_func old;

    p_set_terminate(dummy_handler);
    ok(p_set_terminate_zero(1) == NULL && p_get_terminate() == dummy_handler, "set_terminate(1) changed the handler\n");
    ok(p_set_terminate_zero(0) == dummy_handler && p_get_terminate() == NULL, "set_terminate(0) did not remove the handler\n");

    old = p_set_unexpected(dummy_handler);
    ok(p_set_unexpected_zero(0) == dummy_handler, "set_unexpected(0) did not return the handler\n");
    ok(p_set_unexpected(old) == NULL, "set_unexpected(0) did not remove the handler\n");

    p_set_se_translator(dummy_se);
    ok(p_set_se_translator_zero(1) == NULL, "_set_se_translator(1) returned a handler\n");
    ok(p_set_se_translator_zero(0) == dummy_se, "_set_se_translator(0) did not return the handler\n");
    ok(p_set_se_translator(NULL) == NULL, "_set_se_translator(0) did not remove the handler\n");

    p_set_new_handler(dummy_new);
    ok(p_set_new_handler_zero(0) == dummy_new && p_query_new_handler() == NULL, "_set_new_handler(0) did not remove the handler\n");
}

static void test_validate(void)
{
    static const char ro[] = "read only";
    char rw[4];
    void *code = VirtualAlloc(NULL, 4096, MEM_COMMIT, PAGE_READONLY);

    ok(p_ValidateRead(rw, sizeof(rw)) == 1 && p_ValidateRead(ro, 1) == 1, "_ValidateRead failed\n");
    ok(!p_ValidateRead(NULL, 1), "_ValidateRead took NULL\n");
    ok(p_ValidateWrite(rw, sizeof(rw)) == 1, "_ValidateWrite failed\n");
    ok(!p_ValidateWrite(code, 1), "_ValidateWrite took read-only memory\n");
    ok(!p_ValidateWrite(NULL, 1), "_ValidateWrite took NULL\n");
    ok(p_ValidateExecute((FARPROC)GetProcAddress(GetModuleHandleA("kernel32.dll"), "GetTickCount")) == 1, "_ValidateExecute failed\n");
    ok(!p_ValidateExecute(NULL), "_ValidateExecute took NULL\n");
    VirtualFree(code, 0, MEM_RELEASE);
}

/* the C++ exception structures (Wine's cppexcept.h / cxx.h: Microsoft's HandlerType, CatchableType and ThrowInfo); on x64 they hold RVAs */
#ifdef _WIN64
typedef struct { UINT flags; UINT type_info; int offset; UINT handler; UINT frame; } t_catchblock;
typedef struct { UINT flags; UINT type_info; int this_offset, vbase_descr, vbase_offset; UINT size; UINT copy_ctor; } t_ctype;
typedef struct { UINT flags; UINT destructor; UINT custom_handler; UINT table; } t_throw;
#define RVA(p) ((UINT)((char *)(p) - (char *)GetModuleHandleA(NULL)))
#else
typedef struct { UINT flags; const void *type_info; int offset; void *handler; } t_catchblock;
typedef struct { UINT flags; const void *type_info; int this_offset, vbase_descr, vbase_offset; UINT size; void *copy_ctor; } t_ctype;
typedef struct { UINT flags; void *destructor; void *custom_handler; void *table; } t_throw;
#define RVA(p) ((void *)(p))
#endif

typedef struct { int value; int copied; } t_obj;

static t_type_info ti_int = { NULL, NULL, ".H" }, ti_int2 = { NULL, NULL, ".H" }, ti_obj = { NULL, NULL, ".?AUobj@@" }, ti_empty = { NULL, NULL, "" };
static t_catchblock cb;
static t_ctype ct;
static t_throw th;
static int copy_calls;

static void * THISCALL obj_copy_ctor(t_obj *this, const t_obj *src)
{
    copy_calls++;
    this->value = src->value;
    this->copied = 1;
    return this;
}

static void test_type_match(void)
{
    memset(&cb, 0, sizeof(cb));
    memset(&ct, 0, sizeof(ct));
    ct.vbase_descr = -1;      /* no virtual base table */
    memset(&th, 0, sizeof(th));
    ct.type_info = RVA(&ti_int);
    ct.size = sizeof(int);
    ct.flags = 1;      /* simple type */

    ok(p_TypeMatch(&cb, &ct, &th) == 1, "catch (...) did not match\n");
    cb.type_info = RVA(&ti_empty);
    ok(p_TypeMatch(&cb, &ct, &th) == 1, "a catch type without a name did not match\n");
    cb.type_info = RVA(&ti_int);
    ok(p_TypeMatch(&cb, &ct, &th) == 1, "the same type did not match\n");
    cb.type_info = RVA(&ti_int2);
    ok(p_TypeMatch(&cb, &ct, &th) == 1, "the same name did not match\n");
    cb.type_info = RVA(&ti_obj);
    ok(p_TypeMatch(&cb, &ct, &th) == 0, "another type matched\n");
    cb.type_info = RVA(&ti_int);
    th.flags = 1;      /* const thrown */
    ok(p_TypeMatch(&cb, &ct, &th) == 0, "a const object matched a non-const catch\n");
    cb.flags = 1;
    ok(p_TypeMatch(&cb, &ct, &th) == 1, "a const object did not match a const catch\n");
    th.flags = 2;      /* volatile thrown */
    ok(p_TypeMatch(&cb, &ct, &th) == 0, "a volatile object matched a non-volatile catch\n");
    th.flags = 0;
    ct.flags = 2;      /* by reference only */
    ok(p_TypeMatch(&cb, &ct, &th) == 0, "a by-reference-only type matched a catch by value\n");
    cb.flags = 8;
    ok(p_TypeMatch(&cb, &ct, &th) == 1, "a by-reference-only type did not match a catch by reference\n");
}

static void test_build_catch_object(void)
{
    EXCEPTION_RECORD rec;
    char frame[64];
    ULONG_PTR establisher = (ULONG_PTR)frame;
    void *node = N((void *)&establisher, (void *)frame);
    char *base = N(frame, frame + 12);      /* (x86: the frame pointer lies just above the 12-byte registration node) */
    t_obj thrown = { 42, 0 };
    int value = 7, ret;

    memset(&rec, 0, sizeof(rec));
    rec.ExceptionCode = 0xe06d7363;
    rec.ExceptionInformation[1] = (ULONG_PTR)&value;
    memset(&cb, 0, sizeof(cb));
    memset(&ct, 0, sizeof(ct));
    ct.vbase_descr = -1;      /* no virtual base table */
    cb.type_info = RVA(&ti_int);
    cb.offset = 8;
    ct.type_info = RVA(&ti_int);
    ct.size = sizeof(int);
    ct.flags = 1;

    /* a simple type is copied */
    memset(frame, 0, sizeof(frame));
    ret = p_BuildCatchObjectHelper(&rec, node, &cb, &ct);
    ok(ret == 0 && *(int *)(base + 8) == 7, "the int was not copied: %d %d\n", ret, *(int *)(base + 8));
    memset(frame, 0, sizeof(frame));
    p_BuildCatchObject(&rec, node, &cb, &ct);
    ok(*(int *)(base + 8) == 7, "__BuildCatchObject did not copy the int\n");

    /* a reference gets the object's address */
    memset(frame, 0, sizeof(frame));
    cb.flags = 8;
    ret = p_BuildCatchObjectHelper(&rec, node, &cb, &ct);
    ok(ret == 0 && *(void **)(base + 8) == &value, "the reference was not set\n");

    /* catch (...) and a catch without an object leave the frame alone */
    memset(frame, 0, sizeof(frame));
    cb.flags = 0;
    cb.type_info = 0;
    ret = p_BuildCatchObjectHelper(&rec, node, &cb, &ct);
    ok(ret == 0 && !*(int *)(base + 8), "catch (...) got an object\n");
    cb.type_info = RVA(&ti_int);
    cb.offset = 0;
    ret = p_BuildCatchObjectHelper(&rec, node, &cb, &ct);
    ok(ret == 0 && !*(int *)base, "a catch without an object got one\n");

    /* a class with a copy constructor */
    rec.ExceptionInformation[1] = (ULONG_PTR)&thrown;
    cb.type_info = RVA(&ti_obj);
    cb.offset = 8;
    ct.type_info = RVA(&ti_obj);
    ct.size = sizeof(t_obj);
    ct.flags = 0;
    ct.copy_ctor = RVA(obj_copy_ctor);
    memset(frame, 0, sizeof(frame));
    copy_calls = 0;
    ret = p_BuildCatchObjectHelper(&rec, node, &cb, &ct);
    ok(ret == 1 && !copy_calls && !((t_obj *)(base + 8))->value, "the helper returned %d, %d copies\n", ret, copy_calls);
    p_BuildCatchObject(&rec, node, &cb, &ct);
    ok(copy_calls == 1 && ((t_obj *)(base + 8))->value == 42 && ((t_obj *)(base + 8))->copied, "the copy constructor did not run\n");
    ct.flags = 4;      /* with a virtual base */
    ok(p_BuildCatchObjectHelper(&rec, node, &cb, &ct) == 2, "a class with a virtual base did not give 2\n");
    /* a class without one is copied bytewise */
    ct.flags = 0;
    ct.copy_ctor = 0;
    memset(frame, 0, sizeof(frame));
    ok(p_BuildCatchObjectHelper(&rec, node, &cb, &ct) == 0 && ((t_obj *)(base + 8))->value == 42, "the class was not copied\n");
}

static int dtor_calls;
static void *dtor_object;
static void __cdecl test_dtor(void *object)
{
    dtor_calls++;
    dtor_object = object;
}

static void __cdecl test_vec_dtor(void *array, size_t size, int count, void (__cdecl *dtor)(void *))
{
    int i;

    for (i = 0; i < count; i++) dtor((char *)array + i * size);
}

static void test_unwind_helpers(void)
{
    EXCEPTION_RECORD rec;
    EXCEPTION_POINTERS ptrs = { &rec, NULL };
    char array[12];

    memset(&rec, 0, sizeof(rec));
    rec.ExceptionCode = EXCEPTION_ACCESS_VIOLATION;
    ok(p_FrameUnwindFilter(&ptrs) == EXCEPTION_CONTINUE_SEARCH, "__FrameUnwindFilter handled an access violation\n");
    rec.ExceptionCode = 0xe0434f4d;
    ok(p_FrameUnwindFilter(&ptrs) == EXCEPTION_CONTINUE_SEARCH, "__FrameUnwindFilter handled a managed exception\n");

    dtor_calls = 0;
    p_CxxCallUnwindDtor(test_dtor, (void *)0x10);
    ok(dtor_calls == 1 && dtor_object == (void *)0x10, "__CxxCallUnwindDtor did not call the destructor\n");
    p_CxxCallUnwindDelDtor(test_dtor, (void *)0x20);
    ok(dtor_calls == 2 && dtor_object == (void *)0x20, "__CxxCallUnwindDelDtor did not call the destructor\n");
    p_CxxCallUnwindStdDelDtor(test_dtor, (void *)0x30);
    ok(dtor_calls == 3 && dtor_object == (void *)0x30, "__CxxCallUnwindStdDelDtor did not call the destructor\n");
    p_CxxCallUnwindVecDtor(test_vec_dtor, array, 4, 3, test_dtor);
    ok(dtor_calls == 6 && dtor_object == array + 8, "__CxxCallUnwindVecDtor did not destroy the array\n");

    /* the debugger notification labels return */
    p_NLG_Dispatch2();
    p_NLG_Return();
    p_NLG_Return2();
}

/* ---- the functions that end the process --------------------------------------------------------------------------------------------------------- */

static LONG CALLBACK exit_on_exception(EXCEPTION_POINTERS *ptrs)
{
    ExitProcess(ptrs->ExceptionRecord->ExceptionCode);
    return EXCEPTION_CONTINUE_SEARCH;
}

static void __cdecl exit_terminate_handler(void)
{
    ExitProcess(0x42);
}

static void run_child(const char *mode)
{
    if (!strcmp(mode, "inp"))
    {
        AddVectoredExceptionHandler(1, exit_on_exception);
        if (p_inp) p_inp(0x80);
        ExitProcess(0);
    }
    if (!strcmp(mode, "gsfailure"))
    {
        SetErrorMode(SEM_NOGPFAULTERRORBOX);
        p_report_gsfailure();
        ExitProcess(1);
    }
    if (!strcmp(mode, "watson"))
    {
        SetErrorMode(SEM_NOGPFAULTERRORBOX);
        p_invoke_watson(NULL, NULL, NULL, 0, 0);
        ExitProcess(1);
    }
    if (!strcmp(mode, "inconsistency"))
    {
        p_set_terminate(exit_terminate_handler);
        p_inconsistency();
        ExitProcess(1);
    }
    if (!strcmp(mode, "unwindfilter"))
    {
        EXCEPTION_RECORD rec;
        EXCEPTION_POINTERS ptrs = { &rec, NULL };

        memset(&rec, 0, sizeof(rec));
        rec.ExceptionCode = 0xe06d7363;
        p_set_terminate(exit_terminate_handler);
        p_FrameUnwindFilter(&ptrs);
        ExitProcess(1);
    }
    ExitProcess(2);
}

static DWORD child_exit_code(const char *mode)
{
    char cmd[MAX_PATH * 2], **argv;
    STARTUPINFOA si = { sizeof(si) };
    PROCESS_INFORMATION pi;
    DWORD code = 0xdeadbeef;

    winetest_get_mainargs(&argv);
    sprintf(cmd, "\"%s\" tcos_exports %s", argv[0], mode);
    if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) return code;
    WaitForSingleObject(pi.hProcess, 30000);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return code;
}

static void test_process_end(void)
{
    DWORD code;

#ifndef _WIN64
    code = child_exit_code("inp");
    ok(code == EXCEPTION_PRIV_INSTRUCTION, "_inp in user mode ended with %#lx\n", code);
#endif
    code = child_exit_code("gsfailure");
    ok(code == STATUS_STACK_BUFFER_OVERRUN, "__report_gsfailure ended with %#lx\n", code);
    code = child_exit_code("watson");
    ok(code == STATUS_INVALID_CRUNTIME_PARAMETER, "_invoke_watson ended with %#lx\n", code);
    code = child_exit_code("inconsistency");
    ok(code == 0x42, "_inconsistency ended with %#lx\n", code);
    code = child_exit_code("unwindfilter");
    ok(code == 0x42, "__FrameUnwindFilter of a C++ exception ended with %#lx\n", code);
}

START_TEST(tcos_exports)
{
    char **argv;
    int argc;
    char tmp[MAX_PATH];

    if (!init()) return;
    argc = winetest_get_mainargs(&argv);
    if (argc >= 3)
    {
        run_child(argv[2]);
        return;
    }

    GetTempPathA(MAX_PATH, tmp);
    GetTempFileNameA(tmp, "tce", 0, capture_path);

    test_printf();
    if (console_init())
    {
        test_cprintf();
        test_cgets();
    }
    else
        skip("no console\n");
    test_getws_s();
    test_ismbb();
    test_mbs_set();
    test_mbs_cat_coll();
    test_lsearch_s();
    test_strerror_s();
    test_umask_s();
    test_find32i64();
    test_heap();
    test_errors_and_info();
    test_thread_data();
    test_type_info();
    test_zero_setters();
    test_validate();
    test_type_match();
    test_build_catch_object();
    test_unwind_helpers();
    test_process_end();

    DeleteFileA(capture_path);
}
