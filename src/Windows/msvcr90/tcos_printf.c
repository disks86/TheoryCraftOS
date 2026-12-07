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
/* The printf variants of msvcr90.dll / msvcr80.dll that Wine's msvcrt has no code for (its spec lists them as "@ stub"): the stdout forms with a locale,
 * positional parameters (_printf_p) or the secure checks (_printf_s_l), and the console forms (_cprintf_p, _cprintf_s, _vcwprintf_p_l, ...). They follow
 * Microsoft's documented behaviour as Wine's own file.c and console.c implement it for the other members of the families: the work is done by Wine's
 * formatter (printf.h, pf_printf_a / pf_printf_w), whose MSVCRT_PRINTF_POSITIONAL_PARAMS option gives the %n$ parameters of the _p forms and whose
 * MSVCRT_PRINTF_INVOKE_INVALID_PARAM_HANDLER option gives the checks of the _s forms (a bad format calls the invalid parameter handler, sets errno to
 * EINVAL and returns -1). A NULL format calls the invalid parameter handler, sets errno to EINVAL and returns -1 in every form, as in Microsoft's CRT. */

#include <stdio.h>
#include <conio.h>
#include "msvcrt.h"
#include "mtdll.h"
#include "wine/debug.h"

/* (Wine's functions this file builds on, which its headers do not declare) */
int CDECL _vfprintf_p_l(FILE *file, const char *format, _locale_t locale, va_list valist);
int CDECL _vfwprintf_p_l(FILE *file, const wchar_t *format, _locale_t locale, va_list valist);
int CDECL _putch_nolock(int c);
wchar_t CDECL _putwch_nolock(wchar_t c);
int CDECL _cputws(const wchar_t *str);

/* ---- stdout ---------------------------------------------------------------------------------------------------------------------------------------- */

/*********************************************************************
 *		_vprintf_l (MSVCR80.@)
 */
int CDECL _vprintf_l(const char *format, _locale_t locale, va_list valist)
{
    return _vfprintf_l(stdout, format, locale, valist);
}

/*********************************************************************
 *		_vprintf_p_l (MSVCR80.@)
 */
int CDECL _vprintf_p_l(const char *format, _locale_t locale, va_list valist)
{
    return _vfprintf_p_l(stdout, format, locale, valist);
}

/*********************************************************************
 *		_vprintf_p (MSVCR80.@)
 */
int CDECL _vprintf_p(const char *format, va_list valist)
{
    return _vfprintf_p_l(stdout, format, NULL, valist);
}

/*********************************************************************
 *		_vprintf_s_l (MSVCR80.@)
 */
int CDECL _vprintf_s_l(const char *format, _locale_t locale, va_list valist)
{
    return _vfprintf_s_l(stdout, format, locale, valist);
}

/*********************************************************************
 *		_vwprintf_p_l (MSVCR80.@)
 */
int CDECL _vwprintf_p_l(const wchar_t *format, _locale_t locale, va_list valist)
{
    return _vfwprintf_p_l(stdout, format, locale, valist);
}

/*********************************************************************
 *		_vwprintf_p (MSVCR80.@)
 */
int CDECL _vwprintf_p(const wchar_t *format, va_list valist)
{
    return _vfwprintf_p_l(stdout, format, NULL, valist);
}

/*********************************************************************
 *		_vwprintf_s_l (MSVCR80.@)
 */
int CDECL _vwprintf_s_l(const wchar_t *format, _locale_t locale, va_list valist)
{
    return _vfwprintf_s_l(stdout, format, locale, valist);
}

/*********************************************************************
 *		_printf_l (MSVCR80.@)
 */
int WINAPIV _printf_l(const char *format, _locale_t locale, ...)
{
    va_list valist;
    int ret;

    va_start(valist, locale);
    ret = _vfprintf_l(stdout, format, locale, valist);
    va_end(valist);
    return ret;
}

/*********************************************************************
 *		_printf_p (MSVCR80.@)
 */
int WINAPIV _printf_p(const char *format, ...)
{
    va_list valist;
    int ret;

    va_start(valist, format);
    ret = _vfprintf_p_l(stdout, format, NULL, valist);
    va_end(valist);
    return ret;
}

/*********************************************************************
 *		_printf_p_l (MSVCR80.@)
 */
int WINAPIV _printf_p_l(const char *format, _locale_t locale, ...)
{
    va_list valist;
    int ret;

    va_start(valist, locale);
    ret = _vfprintf_p_l(stdout, format, locale, valist);
    va_end(valist);
    return ret;
}

/*********************************************************************
 *		_printf_s_l (MSVCR80.@)
 */
int WINAPIV _printf_s_l(const char *format, _locale_t locale, ...)
{
    va_list valist;
    int ret;

    va_start(valist, locale);
    ret = _vfprintf_s_l(stdout, format, locale, valist);
    va_end(valist);
    return ret;
}

/*********************************************************************
 *		_wprintf_p (MSVCR80.@)
 */
int WINAPIV _wprintf_p(const wchar_t *format, ...)
{
    va_list valist;
    int ret;

    va_start(valist, format);
    ret = _vfwprintf_p_l(stdout, format, NULL, valist);
    va_end(valist);
    return ret;
}

/*********************************************************************
 *		_wprintf_p_l (MSVCR80.@)
 */
int WINAPIV _wprintf_p_l(const wchar_t *format, _locale_t locale, ...)
{
    va_list valist;
    int ret;

    va_start(valist, locale);
    ret = _vfwprintf_p_l(stdout, format, locale, valist);
    va_end(valist);
    return ret;
}

/*********************************************************************
 *		_wprintf_s_l (MSVCR80.@)
 */
int WINAPIV _wprintf_s_l(const wchar_t *format, _locale_t locale, ...)
{
    va_list valist;
    int ret;

    va_start(valist, locale);
    ret = _vfwprintf_s_l(stdout, format, locale, valist);
    va_end(valist);
    return ret;
}

/* ---- console --------------------------------------------------------------------------------------------------------------------------------------- */

/* The output goes through Wine's _cputs / _putch (console.c), so it reaches the same console handle (CONOUT$) as _cprintf. The formatter hands over pieces
 * that are not NUL-terminated and may hold NUL characters (%c of 0): each run without a NUL is copied out and written with _cputs, each NUL with _putch. */
static int tcos_puts_console_a(void *ctx, int len, const char *str)
{
    char chunk[256];
    int done = 0;

    while (done < len)
    {
        int n = 0;

        if (!str[done])
        {
            if (_putch_nolock(0) == EOF) return -1;
            done++;
            continue;
        }
        while (done + n < len && str[done + n] && n < (int)sizeof(chunk) - 1)
        {
            chunk[n] = str[done + n];
            n++;
        }
        chunk[n] = 0;
        if (_cputs(chunk)) return -1;
        done += n;
    }
    return len;
}

static int tcos_puts_console_w(void *ctx, int len, const wchar_t *str)
{
    wchar_t chunk[256];
    int done = 0;

    while (done < len)
    {
        int n = 0;

        if (!str[done])
        {
            if (_putwch_nolock(0) == WEOF) return -1;
            done++;
            continue;
        }
        while (done + n < len && str[done + n] && n < (int)ARRAY_SIZE(chunk) - 1)
        {
            chunk[n] = str[done + n];
            n++;
        }
        chunk[n] = 0;
        if (_cputws(chunk)) return -1;
        done += n;
    }
    return len;
}

/* (as vfprintf_helper of file.c: the positional parameters are gathered first; a format that mixes them with ordinary ones is an invalid parameter) */
static int tcos_vcprintf_a(DWORD options, const char *format, _locale_t locale, va_list valist)
{
    printf_arg args_ctx[_ARGMAX+1];
    int ret;

    if (!MSVCRT_CHECK_PMT(format != NULL)) return -1;

    if (options & MSVCRT_PRINTF_POSITIONAL_PARAMS)
    {
        memset(args_ctx, 0, sizeof(args_ctx));
        ret = create_positional_ctx_a(args_ctx, format, valist);
        if (ret < 0)
        {
            _invalid_parameter(NULL, NULL, NULL, 0, 0);
            *_errno() = EINVAL;
            return ret;
        }
        else if (!ret)
            options &= ~MSVCRT_PRINTF_POSITIONAL_PARAMS;
    }

    _lock(_CONIO_LOCK);
    ret = pf_printf_a(tcos_puts_console_a, NULL, format, locale, options,
            options & MSVCRT_PRINTF_POSITIONAL_PARAMS ? arg_clbk_positional : arg_clbk_valist,
            options & MSVCRT_PRINTF_POSITIONAL_PARAMS ? args_ctx : NULL, &valist);
    _unlock(_CONIO_LOCK);
    return ret;
}

static int tcos_vcprintf_w(DWORD options, const wchar_t *format, _locale_t locale, va_list valist)
{
    printf_arg args_ctx[_ARGMAX+1];
    int ret;

    if (!MSVCRT_CHECK_PMT(format != NULL)) return -1;

    if (options & MSVCRT_PRINTF_POSITIONAL_PARAMS)
    {
        memset(args_ctx, 0, sizeof(args_ctx));
        ret = create_positional_ctx_w(args_ctx, format, valist);
        if (ret < 0)
        {
            _invalid_parameter(NULL, NULL, NULL, 0, 0);
            *_errno() = EINVAL;
            return ret;
        }
        else if (!ret)
            options &= ~MSVCRT_PRINTF_POSITIONAL_PARAMS;
    }

    _lock(_CONIO_LOCK);
    ret = pf_printf_w(tcos_puts_console_w, NULL, format, locale, options,
            options & MSVCRT_PRINTF_POSITIONAL_PARAMS ? arg_clbk_positional : arg_clbk_valist,
            options & MSVCRT_PRINTF_POSITIONAL_PARAMS ? args_ctx : NULL, &valist);
    _unlock(_CONIO_LOCK);
    return ret;
}

#define TCOS_POSITIONAL (MSVCRT_PRINTF_POSITIONAL_PARAMS | MSVCRT_PRINTF_INVOKE_INVALID_PARAM_HANDLER)
#define TCOS_SECURE     MSVCRT_PRINTF_INVOKE_INVALID_PARAM_HANDLER

/*********************************************************************
 *		_vcprintf_p_l (MSVCR80.@)
 */
int CDECL _vcprintf_p_l(const char *format, _locale_t locale, va_list valist)
{
    return tcos_vcprintf_a(TCOS_POSITIONAL, format, locale, valist);
}

/*********************************************************************
 *		_vcprintf_p (MSVCR80.@)
 */
int CDECL _vcprintf_p(const char *format, va_list valist)
{
    return tcos_vcprintf_a(TCOS_POSITIONAL, format, NULL, valist);
}

/*********************************************************************
 *		_vcprintf_s_l (MSVCR80.@)
 */
int CDECL _vcprintf_s_l(const char *format, _locale_t locale, va_list valist)
{
    return tcos_vcprintf_a(TCOS_SECURE, format, locale, valist);
}

/*********************************************************************
 *		_vcprintf_s (MSVCR80.@)
 */
int CDECL _vcprintf_s(const char *format, va_list valist)
{
    return tcos_vcprintf_a(TCOS_SECURE, format, NULL, valist);
}

/*********************************************************************
 *		_vcwprintf_p_l (MSVCR80.@)
 */
int CDECL _vcwprintf_p_l(const wchar_t *format, _locale_t locale, va_list valist)
{
    return tcos_vcprintf_w(TCOS_POSITIONAL, format, locale, valist);
}

/*********************************************************************
 *		_vcwprintf_p (MSVCR80.@)
 */
int CDECL _vcwprintf_p(const wchar_t *format, va_list valist)
{
    return tcos_vcprintf_w(TCOS_POSITIONAL, format, NULL, valist);
}

/*********************************************************************
 *		_vcwprintf_s_l (MSVCR80.@)
 */
int CDECL _vcwprintf_s_l(const wchar_t *format, _locale_t locale, va_list valist)
{
    return tcos_vcprintf_w(TCOS_SECURE, format, locale, valist);
}

/*********************************************************************
 *		_vcwprintf_s (MSVCR80.@)
 */
int CDECL _vcwprintf_s(const wchar_t *format, va_list valist)
{
    return tcos_vcprintf_w(TCOS_SECURE, format, NULL, valist);
}

/*********************************************************************
 *		_cprintf_p (MSVCR80.@)
 */
int WINAPIV _cprintf_p(const char *format, ...)
{
    va_list valist;
    int ret;

    va_start(valist, format);
    ret = tcos_vcprintf_a(TCOS_POSITIONAL, format, NULL, valist);
    va_end(valist);
    return ret;
}

/*********************************************************************
 *		_cprintf_p_l (MSVCR80.@)
 */
int WINAPIV _cprintf_p_l(const char *format, _locale_t locale, ...)
{
    va_list valist;
    int ret;

    va_start(valist, locale);
    ret = tcos_vcprintf_a(TCOS_POSITIONAL, format, locale, valist);
    va_end(valist);
    return ret;
}

/*********************************************************************
 *		_cprintf_s (MSVCR80.@)
 */
int WINAPIV _cprintf_s(const char *format, ...)
{
    va_list valist;
    int ret;

    va_start(valist, format);
    ret = tcos_vcprintf_a(TCOS_SECURE, format, NULL, valist);
    va_end(valist);
    return ret;
}

/*********************************************************************
 *		_cprintf_s_l (MSVCR80.@)
 */
int WINAPIV _cprintf_s_l(const char *format, _locale_t locale, ...)
{
    va_list valist;
    int ret;

    va_start(valist, locale);
    ret = tcos_vcprintf_a(TCOS_SECURE, format, locale, valist);
    va_end(valist);
    return ret;
}

/*********************************************************************
 *		_cwprintf_p (MSVCR80.@)
 */
int WINAPIV _cwprintf_p(const wchar_t *format, ...)
{
    va_list valist;
    int ret;

    va_start(valist, format);
    ret = tcos_vcprintf_w(TCOS_POSITIONAL, format, NULL, valist);
    va_end(valist);
    return ret;
}

/*********************************************************************
 *		_cwprintf_p_l (MSVCR80.@)
 */
int WINAPIV _cwprintf_p_l(const wchar_t *format, _locale_t locale, ...)
{
    va_list valist;
    int ret;

    va_start(valist, locale);
    ret = tcos_vcprintf_w(TCOS_POSITIONAL, format, locale, valist);
    va_end(valist);
    return ret;
}

/*********************************************************************
 *		_cwprintf_s (MSVCR80.@)
 */
int WINAPIV _cwprintf_s(const wchar_t *format, ...)
{
    va_list valist;
    int ret;

    va_start(valist, format);
    ret = tcos_vcprintf_w(TCOS_SECURE, format, NULL, valist);
    va_end(valist);
    return ret;
}

/*********************************************************************
 *		_cwprintf_s_l (MSVCR80.@)
 */
int WINAPIV _cwprintf_s_l(const wchar_t *format, _locale_t locale, ...)
{
    va_list valist;
    int ret;

    va_start(valist, locale);
    ret = tcos_vcprintf_w(TCOS_SECURE, format, locale, valist);
    va_end(valist);
    return ret;
}
