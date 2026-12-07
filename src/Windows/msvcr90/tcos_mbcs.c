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
/* The multibyte-character functions of msvcr90.dll / msvcr80.dll that Wine's msvcrt lists as "@ stub", after Microsoft's CRT of Visual C++ 2005/2008
 * (ismbbyte.c, mbsset_s.inl, mbsnset_s.inl, mbsnbset_s.inl, mbsncat_s.inl, mbsncoll.c, mbsnicoll.c, mbsninc.c, mbsstr.c, mbstrlen.c), on Wine's
 * multibyte tables (threadmbcinfo: mbctype, mbcasemap, ismbcodepage) as mbcs.c builds them:
 *  - _ismbbalnum ... _ismbbpunct (and their _l forms) test one byte, the character type of the locale's LC_CTYPE (pctype) or the _MS / _MP bits of the
 *    multibyte code page (katakana symbols and punctuation of code page 932), and return 1 or 0.
 *  - The _s forms check their buffer as the other secure functions do: a NULL buffer or a size of 0 calls the invalid parameter handler and returns EINVAL;
 *    a result that does not fit (no room for its NUL) empties the buffer, calls the handler and returns EINVAL (the _set forms) or ERANGE (_mbsncat_s,
 *    STRUNCATE with _TRUNCATE). A character value that is not a valid character of the code page, or a string ending in half a character, gives EILSEQ
 *    in errno and as the result, without the handler. In a single-byte code page they are strset_s / strnset_s / strncat_s.
 *  - _mbsncoll / _mbsnicoll compare the first n characters with the code page's locale (CompareString), returning _NLSCMPERROR with errno EINVAL on
 *    failure. _mbsninc_l, _mbsstr_l and _mbstrnlen(_l) step by whole characters; _mbstrnlen returns -1 with errno EILSEQ for an invalid character.
 * Also here: _strset_s, _iswcsym_l / _iswcsymf_l, __wcsncnt and __p__mbcasemap. */

#include <stdio.h>
#include <limits.h>
#include <mbctype.h>
#include <mbstring.h>
#include <wctype.h>
#include "msvcrt.h"
#include "mtdll.h"
#include "winnls.h"
#include "wine/debug.h"

int CDECL _strncoll_l(const char *str1, const char *str2, size_t count, _locale_t locale);
int CDECL _strnicoll_l(const char *str1, const char *str2, size_t count, _locale_t locale);
int CDECL _isleadbyte_l(int c, _locale_t locale);
int CDECL _strnset_s(char *str, size_t size, int c, size_t count);
int CDECL _mbsbtype_l(const unsigned char *str, size_t count, _locale_t locale);
int CDECL _iswalnum_l(wchar_t wc, _locale_t locale);
int CDECL _iswalpha_l(wchar_t wc, _locale_t locale);

static pthreadmbcinfo tcos_mbcinfo(_locale_t locale)
{
    return locale ? locale->mbcinfo : get_mbcinfo();
}

static pthreadlocinfo tcos_locinfo(_locale_t locale)
{
    return locale ? locale->locinfo : get_locinfo();
}

/* ---- byte classification ----------------------------------------------------------------------------------------------------------------------------- */

/* (Microsoft's x_ismbbtype_l: the byte's LC_CTYPE type against cmask, or its multibyte code page type against kmask) */
static int tcos_ismbbtype(unsigned int c, _locale_t locale, int cmask, int kmask)
{
    c &= 0xff;
    return (tcos_locinfo(locale)->pctype[c] & cmask) || (tcos_mbcinfo(locale)->mbctype[c + 1] & kmask);
}

int CDECL _ismbbkalnum_l(unsigned int c, _locale_t locale) { return tcos_ismbbtype(c, locale, 0, _MS); }
int CDECL _ismbbkalnum(unsigned int c) { return tcos_ismbbtype(c, NULL, 0, _MS); }
int CDECL _ismbbkprint_l(unsigned int c, _locale_t locale) { return tcos_ismbbtype(c, locale, 0, _MS | _MP); }
int CDECL _ismbbkprint(unsigned int c) { return tcos_ismbbtype(c, NULL, 0, _MS | _MP); }
int CDECL _ismbbkpunct_l(unsigned int c, _locale_t locale) { return tcos_ismbbtype(c, locale, 0, _MP); }
int CDECL _ismbbkpunct(unsigned int c) { return tcos_ismbbtype(c, NULL, 0, _MP); }
int CDECL _ismbbalnum_l(unsigned int c, _locale_t locale) { return tcos_ismbbtype(c, locale, _ALPHA | _DIGIT, _MS); }
int CDECL _ismbbalnum(unsigned int c) { return tcos_ismbbtype(c, NULL, _ALPHA | _DIGIT, _MS); }
int CDECL _ismbbalpha_l(unsigned int c, _locale_t locale) { return tcos_ismbbtype(c, locale, _ALPHA, _MS); }
int CDECL _ismbbalpha(unsigned int c) { return tcos_ismbbtype(c, NULL, _ALPHA, _MS); }
int CDECL _ismbbgraph_l(unsigned int c, _locale_t locale) { return tcos_ismbbtype(c, locale, _PUNCT | _ALPHA | _DIGIT, _MS | _MP); }
int CDECL _ismbbgraph(unsigned int c) { return tcos_ismbbtype(c, NULL, _PUNCT | _ALPHA | _DIGIT, _MS | _MP); }
int CDECL _ismbbprint_l(unsigned int c, _locale_t locale) { return tcos_ismbbtype(c, locale, _BLANK | _PUNCT | _ALPHA | _DIGIT, _MS | _MP); }
int CDECL _ismbbprint(unsigned int c) { return tcos_ismbbtype(c, NULL, _BLANK | _PUNCT | _ALPHA | _DIGIT, _MS | _MP); }
int CDECL _ismbbpunct_l(unsigned int c, _locale_t locale) { return tcos_ismbbtype(c, locale, _PUNCT, _MP); }
int CDECL _ismbbpunct(unsigned int c) { return tcos_ismbbtype(c, NULL, _PUNCT, _MP); }

/*********************************************************************
 *		__p__mbcasemap (MSVCR80.@)
 *
 * The case map of the multibyte code page: the other case of each single-byte letter (mbctype marks the letters with _SBUP / _SBLOW).
 */
unsigned char* CDECL __p__mbcasemap(void)
{
    return get_mbcinfo()->mbcasemap;
}

/*********************************************************************
 *		_iswcsym_l (MSVCR80.@)
 */
int CDECL _iswcsym_l(wint_t c, _locale_t locale)
{
    return _iswalnum_l(c, locale) || c == '_';
}

/*********************************************************************
 *		_iswcsymf_l (MSVCR80.@)
 */
int CDECL _iswcsymf_l(wint_t c, _locale_t locale)
{
    return _iswalpha_l(c, locale) || c == '_';
}

/*********************************************************************
 *		__wcsncnt (MSVCR80.@)
 *
 * The number of characters of the string, at most count (Microsoft's wcsncnt.c).
 */
size_t CDECL __wcsncnt(const wchar_t *str, size_t count)
{
    size_t n = 0;

    while (n < count && str[n]) n++;
    return n;
}

/* ---- setting ---------------------------------------------------------------------------------------------------------------------------------------- */

/*********************************************************************
 *		_strset_s (MSVCR80.@)
 */
int CDECL _strset_s(char *str, size_t size, int c)
{
    char *p = str;

    if (!MSVCRT_CHECK_PMT(str != NULL)) return EINVAL;
    if (!MSVCRT_CHECK_PMT(size != 0)) return EINVAL;

    while (*p && --size) *p++ = c;
    if (!size)
    {
        str[0] = 0;
        MSVCRT_INVALID_PMT("str[size] is not NULL terminated", EINVAL);
        return EINVAL;
    }
    return 0;
}

/* a character value that is not a whole character of the code page: a lead byte alone, or a double-byte value without a lead byte or with a NUL */
static BOOL tcos_bad_mbc_value(unsigned int c, _locale_t locale)
{
    unsigned char hi = (c >> 8) & 0xff, lo = c & 0xff;

    return hi ? (!lo || !_ismbblead_l(hi, locale)) : _ismbblead_l(lo, locale);
}

static int tcos_mbcs_error(unsigned char *dst)
{
    dst[0] = 0;
    *_errno() = EILSEQ;
    return EILSEQ;
}

static int tcos_not_terminated(unsigned char *dst)
{
    dst[0] = 0;
    MSVCRT_INVALID_PMT("the string is not NULL terminated", EINVAL);
    return EINVAL;
}

/*********************************************************************
 *		_mbsset_s_l (MSVCR80.@)
 */
int CDECL _mbsset_s_l(unsigned char *dst, size_t size, unsigned int c, _locale_t locale)
{
    unsigned char *p = dst, hi = (c >> 8) & 0xff, lo = c & 0xff;
    size_t avail = size;
    BOOL mbcs_error = FALSE;

    if (!MSVCRT_CHECK_PMT(dst != NULL)) return EINVAL;
    if (!MSVCRT_CHECK_PMT(size != 0)) return EINVAL;
    if (!tcos_mbcinfo(locale)->ismbcodepage) return _strset_s((char *)dst, size, c);
    if (tcos_bad_mbc_value(c, locale)) return tcos_mbcs_error(dst);

    if (hi)
    {
        while (*p && --avail > 0)
        {
            if (!p[1])
            {
                /* no room for the trail byte: the string is cut here rather than left with half a character */
                *p = 0;
                avail++;
                mbcs_error = TRUE;
                break;
            }
            *p++ = hi;
            if (--avail == 0) break;
            *p++ = lo;
        }
    }
    else
    {
        while (*p && --avail > 0) *p++ = lo;
    }

    if (!avail) return tcos_not_terminated(dst);
    if (mbcs_error)
    {
        *_errno() = EILSEQ;
        return EILSEQ;
    }
    return 0;
}

/*********************************************************************
 *		_mbsset_s (MSVCR80.@)
 */
int CDECL _mbsset_s(unsigned char *dst, size_t size, unsigned int c)
{
    return _mbsset_s_l(dst, size, c, NULL);
}

/*********************************************************************
 *		_mbsnset_s_l (MSVCR80.@)
 *
 * Sets the first count characters.
 */
int CDECL _mbsnset_s_l(unsigned char *dst, size_t size, unsigned int c, size_t count, _locale_t locale)
{
    unsigned char *p = dst, hi = (c >> 8) & 0xff, lo = c & 0xff;
    size_t avail = size;
    BOOL mbcs_error = FALSE;

    if (!count && !dst && !size) return 0;
    if (!MSVCRT_CHECK_PMT(dst != NULL)) return EINVAL;
    if (!MSVCRT_CHECK_PMT(size != 0)) return EINVAL;
    if (!tcos_mbcinfo(locale)->ismbcodepage) return _strnset_s((char *)dst, size, c, count);
    if (tcos_bad_mbc_value(c, locale)) return tcos_mbcs_error(dst);

    if (hi)
    {
        while (*p && count > 0 && --avail > 0)
        {
            if (!p[1])
            {
                *p = 0;
                avail++;
                mbcs_error = TRUE;
                break;
            }
            *p++ = hi;
            if (--avail == 0) break;
            *p++ = lo;
            count--;
        }
    }
    else
    {
        while (*p && count > 0 && --avail > 0)
        {
            *p++ = lo;
            count--;
        }
    }
    /* the rest of the string must still end inside the buffer */
    if (avail && !mbcs_error)
        while (*p && --avail > 0) p++;

    if (!avail) return tcos_not_terminated(dst);
    if (mbcs_error)
    {
        *_errno() = EILSEQ;
        return EILSEQ;
    }
    return 0;
}

/*********************************************************************
 *		_mbsnset_s (MSVCR80.@)
 */
int CDECL _mbsnset_s(unsigned char *dst, size_t size, unsigned int c, size_t count)
{
    return _mbsnset_s_l(dst, size, c, count, NULL);
}

/*********************************************************************
 *		_mbsnbset_s_l (MSVCR80.@)
 *
 * Sets the first count bytes. A double-byte character that does not fit in them (or in the string) leaves a blank in its first byte, as _mbsnbset.
 */
int CDECL _mbsnbset_s_l(unsigned char *dst, size_t size, unsigned int c, size_t count, _locale_t locale)
{
    unsigned char *p = dst, hi = (c >> 8) & 0xff, lo = c & 0xff;
    size_t avail = size;

    if (!count && !dst && !size) return 0;
    if (!MSVCRT_CHECK_PMT(dst != NULL)) return EINVAL;
    if (!MSVCRT_CHECK_PMT(size != 0)) return EINVAL;
    if (!tcos_mbcinfo(locale)->ismbcodepage) return _strnset_s((char *)dst, size, c, count);
    if (tcos_bad_mbc_value(c, locale)) return tcos_mbcs_error(dst);

    if (hi)
    {
        while (*p && count > 0 && --avail > 0)
        {
            if (!p[1] || count == 1)
            {
                *p++ = ' ';
                count = 0;
                break;
            }
            *p++ = hi;
            count--;
            if (--avail == 0) break;
            *p++ = lo;
            count--;
        }
    }
    else
    {
        while (*p && count > 0 && --avail > 0)
        {
            *p++ = lo;
            count--;
        }
    }
    if (avail)
        while (*p && --avail > 0) p++;

    if (!avail) return tcos_not_terminated(dst);
    return 0;
}

/*********************************************************************
 *		_mbsnbset_s (MSVCR80.@)
 */
int CDECL _mbsnbset_s(unsigned char *dst, size_t size, unsigned int c, size_t count)
{
    return _mbsnbset_s_l(dst, size, c, count, NULL);
}

/* ---- concatenation ---------------------------------------------------------------------------------------------------------------------------------- */

/*********************************************************************
 *		_mbsncat_s_l (MSVCR80.@)
 *
 * Appends at most count characters of src (all of it, cut to fit, with _TRUNCATE).
 */
int CDECL _mbsncat_s_l(unsigned char *dst, size_t size, const unsigned char *src, size_t count, _locale_t locale)
{
    unsigned char *p = dst, *last_whole;
    size_t avail = size;
    BOOL mbcs_error = FALSE, truncate = (count == _TRUNCATE);

    if (!count && !dst && !size) return 0;
    if (!MSVCRT_CHECK_PMT(dst != NULL)) return EINVAL;
    if (!MSVCRT_CHECK_PMT(size != 0)) return EINVAL;
    if (!count) return 0;
    if (!MSVCRT_CHECK_PMT(src != NULL))
    {
        *dst = 0;
        return EINVAL;
    }
    if (!tcos_mbcinfo(locale)->ismbcodepage) return strncat_s((char *)dst, size, (const char *)src, count);

    while (avail > 0 && *p)
    {
        p++;
        avail--;
    }
    if (!avail) return tcos_not_terminated(dst);

    /* a lead byte left alone at the end of dst is overwritten */
    if (p != dst && _mbsbtype_l(dst, p - 1 - dst, locale) == _MBC_LEAD)
    {
        p--;
        avail++;
    }

    last_whole = p;
    while (*src && (truncate || count > 0))
    {
        size_t len = 1;

        if (_ismbblead_l(*src, locale))
        {
            if (!src[1])
            {
                /* src ends in half a character: it is not copied */
                mbcs_error = TRUE;
                break;
            }
            len = 2;
        }
        if (avail <= len)
        {
            /* no room for this character and the NUL after it */
            if (truncate)
            {
                *last_whole = 0;
                return STRUNCATE;
            }
            dst[0] = 0;
            MSVCRT_INVALID_PMT("dst[size] is too small", ERANGE);
            return ERANGE;
        }
        p[0] = src[0];
        if (len == 2) p[1] = src[1];
        p += len;
        src += len;
        avail -= len;
        last_whole = p;
        if (!truncate) count--;
    }
    *p = 0;

    if (mbcs_error)
    {
        *_errno() = EILSEQ;
        return EILSEQ;
    }
    return 0;
}

/*********************************************************************
 *		_mbsncat_s (MSVCR80.@)
 */
int CDECL _mbsncat_s(unsigned char *dst, size_t size, const unsigned char *src, size_t count)
{
    return _mbsncat_s_l(dst, size, src, count, NULL);
}

/* ---- comparison and stepping ------------------------------------------------------------------------------------------------------------------------ */

/* the bytes of the first count whole characters (Microsoft's _mbsnbcnt_l: a lead byte followed by the NUL is not counted) */
static size_t tcos_mbsnbcnt(const unsigned char *str, size_t count, _locale_t locale)
{
    const unsigned char *p = str;
    BOOL mb = tcos_mbcinfo(locale)->ismbcodepage;

    while (count-- && *p)
    {
        if (mb && _ismbblead_l(*p, locale))
        {
            if (!p[1]) break;
            p++;
        }
        p++;
    }
    return p - str;
}

static int tcos_mbsncoll(const unsigned char *str1, const unsigned char *str2, size_t count, _locale_t locale, DWORD flags)
{
    pthreadmbcinfo mbcinfo;
    int ret;

    if (!MSVCRT_CHECK_PMT(str1 != NULL)) return _NLSCMPERROR;
    if (!MSVCRT_CHECK_PMT(str2 != NULL)) return _NLSCMPERROR;
    if (!MSVCRT_CHECK_PMT(count <= INT_MAX)) return _NLSCMPERROR;
    if (!count) return 0;

    mbcinfo = tcos_mbcinfo(locale);
    if (!mbcinfo->ismbcodepage)
        return flags ? _strnicoll_l((const char *)str1, (const char *)str2, count, locale)
                     : _strncoll_l((const char *)str1, (const char *)str2, count, locale);

    ret = CompareStringA(mbcinfo->mblcid, flags, (const char *)str1, tcos_mbsnbcnt(str1, count, locale),
                         (const char *)str2, tcos_mbsnbcnt(str2, count, locale));
    if (!ret)
    {
        *_errno() = EINVAL;
        return _NLSCMPERROR;
    }
    return ret - CSTR_EQUAL;
}

/*********************************************************************
 *		_mbsncoll_l (MSVCR80.@)
 */
int CDECL _mbsncoll_l(const unsigned char *str1, const unsigned char *str2, size_t count, _locale_t locale)
{
    return tcos_mbsncoll(str1, str2, count, locale, 0);
}

/*********************************************************************
 *		_mbsncoll (MSVCRT.@)
 */
int CDECL _mbsncoll(const unsigned char *str1, const unsigned char *str2, size_t count)
{
    return tcos_mbsncoll(str1, str2, count, NULL, 0);
}

/*********************************************************************
 *		_mbsnicoll_l (MSVCR80.@)
 */
int CDECL _mbsnicoll_l(const unsigned char *str1, const unsigned char *str2, size_t count, _locale_t locale)
{
    return tcos_mbsncoll(str1, str2, count, locale, NORM_IGNORECASE);
}

/*********************************************************************
 *		_mbsnicoll (MSVCRT.@)
 */
int CDECL _mbsnicoll(const unsigned char *str1, const unsigned char *str2, size_t count)
{
    return tcos_mbsncoll(str1, str2, count, NULL, NORM_IGNORECASE);
}

/*********************************************************************
 *		_mbsninc_l (MSVCR80.@)
 */
unsigned char* CDECL _mbsninc_l(const unsigned char *str, size_t count, _locale_t locale)
{
    if (!str) return NULL;
    return (unsigned char *)str + tcos_mbsnbcnt(str, count, locale);
}

/*********************************************************************
 *		_mbsstr_l (MSVCR80.@)
 *
 * The first occurrence of needle that starts on a character boundary of haystack.
 */
unsigned char* CDECL _mbsstr_l(const unsigned char *haystack, const unsigned char *needle, _locale_t locale)
{
    size_t len;

    if (!MSVCRT_CHECK_PMT(needle != NULL)) return NULL;
    if (!*needle) return (unsigned char *)haystack;
    if (!MSVCRT_CHECK_PMT(haystack != NULL)) return NULL;
    if (!tcos_mbcinfo(locale)->ismbcodepage)
        return (unsigned char *)strstr((const char *)haystack, (const char *)needle);

    len = strlen((const char *)needle);
    for (; *haystack; haystack++)
    {
        if (*haystack == *needle && !strncmp((const char *)haystack, (const char *)needle, len))
            return (unsigned char *)haystack;
        if (_ismbblead_l(*haystack, locale))
        {
            haystack++;
            if (!*haystack) break;
        }
    }
    return NULL;
}

/*********************************************************************
 *		_mbstrnlen_l (MSVCR80.@)
 *
 * The number of characters (of the locale's LC_CTYPE code page) in the first size bytes of the string; -1 with errno EILSEQ if they hold an invalid
 * character.
 */
size_t CDECL _mbstrnlen_l(const char *str, size_t size, _locale_t locale)
{
    pthreadlocinfo locinfo;
    size_t n, i, bytes;

    if (!MSVCRT_CHECK_PMT(str != NULL)) return -1;
    if (!MSVCRT_CHECK_PMT(size <= INT_MAX)) return -1;

    locinfo = tcos_locinfo(locale);
    if (locinfo->mb_cur_max == 1)
        return strnlen(str, size);

    bytes = strnlen(str, size);
    if (bytes && !MultiByteToWideChar(locinfo->lc_codepage, MB_ERR_INVALID_CHARS, str, bytes, NULL, 0))
    {
        *_errno() = EILSEQ;
        return -1;
    }

    for (n = 0, i = 0; i < size && str[i]; n++, i++)
    {
        if (_isleadbyte_l((unsigned char)str[i], locale))
        {
            i++;
            if (i >= size || !str[i]) break;
        }
    }
    return i >= size ? size : n;
}

/*********************************************************************
 *		_mbstrnlen (MSVCR80.@)
 */
size_t CDECL _mbstrnlen(const char *str, size_t size)
{
    return _mbstrnlen_l(str, size, NULL);
}
