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
/* Checks of the parts of msvcp90.dll that Wine has no code (and no tests) for: moneypunct<char> of the "C" and a named locale, messages<char>,
 * TR1's multi-word arithmetic (_MP_*) and Dinkumware's floating-point helpers (_Dnorm, _FDnorm, _Poly). The expected values are those of the C++
 * standard and of the C runtime's localeconv() (msvcr90's) for the locale. */

#include <stdio.h>
#include <string.h>
#include <locale.h>

#include <windef.h>
#include <winbase.h>
#include "wine/test.h"

#ifdef _WIN64
#define N(x64, x86) x64
#define THISCALL
#else
#define N(x64, x86) x86
#define THISCALL __attribute__((thiscall))
#endif

#define BSTR_CHAR(name) "?" name "@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@"

typedef struct { char field[4]; } pattern;
typedef struct { void *allocator; union { char buf[16]; char *ptr; } data; size_t size, res; } basic_string_char;

static HMODULE msvcp;
static void* (THISCALL *p_moneypunct_ctor_refs)(void*, size_t);
static void* (THISCALL *p_moneypunct_ctor_name)(void*, const char*, size_t);
static void (THISCALL *p_moneypunct_dtor)(void*);
static const void *p_moneypunct_vtable;
static char (THISCALL *p_decimal_point)(const void*);
static char (THISCALL *p_thousands_sep)(const void*);
static int (THISCALL *p_frac_digits)(const void*);
static pattern* (THISCALL *p_neg_format)(const void*, pattern*);
static pattern* (THISCALL *p_pos_format)(const void*, pattern*);
static basic_string_char* (THISCALL *p_curr_symbol)(const void*, basic_string_char*);
static basic_string_char* (THISCALL *p_negative_sign)(const void*, basic_string_char*);
static void* (THISCALL *p_messages_ctor_refs)(void*, size_t);
static void (THISCALL *p_messages_dtor)(void*);
static int (THISCALL *p_messages_open)(const void*, const basic_string_char*, const void*);
static basic_string_char* (THISCALL *p_messages_get)(const void*, basic_string_char*, int, int, int, const basic_string_char*);
static void (THISCALL *p_messages_close)(const void*, int);
static const char* (THISCALL *p_string_c_str)(const basic_string_char*);
static basic_string_char* (THISCALL *p_string_ctor_cstr)(basic_string_char*, const char*);
static void (THISCALL *p_string_dtor)(basic_string_char*);
static void* (THISCALL *p_locale_ctor)(void*);
static void (THISCALL *p_locale_dtor)(void*);
typedef struct { void *strbuf; unsigned char got; char val; } istreambuf_iterator;
typedef struct { unsigned char failed; void *strbuf; } ostreambuf_iterator;
static void* (THISCALL *p_istringstream_ctor_str)(void*, const basic_string_char*, int, int);
static void* (THISCALL *p_ostringstream_ctor_mode)(void*, int, int);
static void* (THISCALL *p_money_get_ctor_refs)(void*, size_t);
static void* (THISCALL *p_money_put_ctor_refs)(void*, size_t);
static void (THISCALL *p_money_get_dtor)(void*);
static void (THISCALL *p_money_put_dtor)(void*);
static void* (THISCALL *p_locale_ctor_name)(void*, const char*, int);
static void (THISCALL *p_istringstream_vbase_dtor)(void*);
static void (THISCALL *p_ostringstream_vbase_dtor)(void*);
static istreambuf_iterator* (THISCALL *p_money_get_str)(const void*, istreambuf_iterator*, istreambuf_iterator, istreambuf_iterator, int, void*, int*,
        basic_string_char*);
static void* (THISCALL *p_ios_base_imbue)(void*, void*, const void*);
static ostreambuf_iterator* (THISCALL *p_money_put_str)(const void*, ostreambuf_iterator*, ostreambuf_iterator, int, void*, char, const basic_string_char*);
static void* (THISCALL *p_basic_ios_rdbuf)(const void*);
static int (THISCALL *p_ios_base_setf)(void*, int);
static basic_string_char* (THISCALL *p_ostringstream_str)(const void*, basic_string_char*);
static void (__cdecl *p_MP_Mul)(ULONGLONG*, ULONGLONG, ULONGLONG);
static void (__cdecl *p_MP_Rem)(ULONGLONG*, ULONGLONG);
static void (__cdecl *p_MP_Add)(ULONGLONG*, ULONGLONG);
static ULONGLONG (__cdecl *p_MP_Get)(ULONGLONG*);
static short (__cdecl *p_Dnorm)(unsigned short*);
static short (__cdecl *p_FDnorm)(unsigned short*);
static double (__cdecl *p_Poly)(double, const double*, int);

#define SET(x, name) do { *(void**)&x = (void*)GetProcAddress(msvcp, name); ok(x != NULL, "%s is not exported\n", name); } while(0)

/* The C runtime of msvcp90.dll, msvcr90.dll: the locale data the facets are made from is its own (the test program's C runtime is another one) */
static char* (__cdecl *p_setlocale)(int, const char*);
static struct lconv* (__cdecl *p_localeconv)(void);

static BOOL init(void)
{
    HMODULE msvcr;

    msvcp = LoadLibraryA("msvcp90.dll");
    msvcr = LoadLibraryA("msvcr90.dll");
    if(!msvcp || !msvcr) {
        win_skip("msvcp90.dll or msvcr90.dll not installed\n");
        return FALSE;
    }
    p_setlocale = (void*)GetProcAddress(msvcr, "setlocale");
    p_localeconv = (void*)GetProcAddress(msvcr, "localeconv");
    ok(p_setlocale && p_localeconv, "msvcr90.dll has no setlocale or localeconv\n");
    SET(p_moneypunct_ctor_refs, N("??0?$moneypunct@D$0A@@std@@QEAA@_K@Z", "??0?$moneypunct@D$0A@@std@@QAE@I@Z"));
    SET(p_moneypunct_ctor_name, N("??0?$moneypunct@D$0A@@std@@IEAA@PEBD_K@Z", "??0?$moneypunct@D$0A@@std@@IAE@PBDI@Z"));
    SET(p_moneypunct_dtor, N("??1?$moneypunct@D$0A@@std@@MEAA@XZ", "??1?$moneypunct@D$0A@@std@@MAE@XZ"));
    SET(p_moneypunct_vtable, "??_7?$moneypunct@D$0A@@std@@6B@");
    SET(p_decimal_point, N("?decimal_point@?$_Mpunct@D@std@@QEBADXZ", "?decimal_point@?$_Mpunct@D@std@@QBEDXZ"));
    SET(p_thousands_sep, N("?thousands_sep@?$_Mpunct@D@std@@QEBADXZ", "?thousands_sep@?$_Mpunct@D@std@@QBEDXZ"));
    SET(p_frac_digits, N("?frac_digits@?$_Mpunct@D@std@@QEBAHXZ", "?frac_digits@?$_Mpunct@D@std@@QBEHXZ"));
    SET(p_neg_format, N("?neg_format@?$_Mpunct@D@std@@QEBA?AUpattern@money_base@2@XZ", "?neg_format@?$_Mpunct@D@std@@QBE?AUpattern@money_base@2@XZ"));
    SET(p_pos_format, N("?pos_format@?$_Mpunct@D@std@@QEBA?AUpattern@money_base@2@XZ", "?pos_format@?$_Mpunct@D@std@@QBE?AUpattern@money_base@2@XZ"));
    SET(p_curr_symbol, N("?curr_symbol@?$_Mpunct@D@std@@QEBA?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@XZ",
                "?curr_symbol@?$_Mpunct@D@std@@QBE?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@XZ"));
    SET(p_negative_sign, N("?negative_sign@?$_Mpunct@D@std@@QEBA?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@XZ",
                "?negative_sign@?$_Mpunct@D@std@@QBE?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@XZ"));
    SET(p_messages_ctor_refs, N("??0?$messages@D@std@@QEAA@_K@Z", "??0?$messages@D@std@@QAE@I@Z"));
    SET(p_messages_dtor, N("??1?$messages@D@std@@MEAA@XZ", "??1?$messages@D@std@@MAE@XZ"));
    SET(p_messages_open, N("?open@?$messages@D@std@@QEBAHAEBV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@AEBVlocale@2@@Z",
                "?open@?$messages@D@std@@QBEHABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@ABVlocale@2@@Z"));
    SET(p_messages_get, N("?get@?$messages@D@std@@QEBA?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@HHHAEBV32@@Z",
                "?get@?$messages@D@std@@QBE?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@HHHABV32@@Z"));
    SET(p_messages_close, N("?close@?$messages@D@std@@QEBAXH@Z", "?close@?$messages@D@std@@QBEXH@Z"));
    SET(p_string_c_str, N(BSTR_CHAR("c_str") "QEBAPEBDXZ", BSTR_CHAR("c_str") "QBEPBDXZ"));
    SET(p_string_ctor_cstr, N("??0?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QEAA@PEBD@Z",
                "??0?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAE@PBD@Z"));
    SET(p_string_dtor, N("??1?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QEAA@XZ",
                "??1?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAE@XZ"));
    SET(p_locale_ctor, N("??0locale@std@@QEAA@XZ", "??0locale@std@@QAE@XZ"));
    SET(p_locale_dtor, N("??1locale@std@@QEAA@XZ", "??1locale@std@@QAE@XZ"));
    SET(p_istringstream_ctor_str, N("??0?$basic_istringstream@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QEAA@AEBV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@1@H@Z",
            "??0?$basic_istringstream@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAE@ABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@1@H@Z"));
    SET(p_ostringstream_ctor_mode, N("??0?$basic_ostringstream@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QEAA@H@Z",
            "??0?$basic_ostringstream@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAE@H@Z"));
    SET(p_money_get_ctor_refs, N("??0?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@QEAA@_K@Z",
            "??0?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@QAE@I@Z"));
    SET(p_money_put_ctor_refs, N("??0?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@QEAA@_K@Z",
            "??0?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@QAE@I@Z"));
    SET(p_money_get_dtor, N("??1?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@MEAA@XZ",
            "??1?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@MAE@XZ"));
    SET(p_money_put_dtor, N("??1?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@MEAA@XZ",
            "??1?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@MAE@XZ"));
    SET(p_locale_ctor_name, N("??0locale@std@@QEAA@PEBDH@Z",
            "??0locale@std@@QAE@PBDH@Z"));
    SET(p_istringstream_vbase_dtor, N("??_D?$basic_istringstream@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QEAAXXZ",
            "??_D?$basic_istringstream@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEXXZ"));
    SET(p_ostringstream_vbase_dtor, N("??_D?$basic_ostringstream@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QEAAXXZ",
            "??_D?$basic_ostringstream@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEXXZ"));
    SET(p_money_get_str, N("?get@?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@QEBA?AV?$istreambuf_iterator@DU?$char_traits@D@std@@@2@V32@0_NAEAVios_base@2@AEAHAEAV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@@Z",
            "?get@?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@QBE?AV?$istreambuf_iterator@DU?$char_traits@D@std@@@2@V32@0_NAAVios_base@2@AAHAAV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@@Z"));
    SET(p_ios_base_imbue, N("?imbue@ios_base@std@@QEAA?AVlocale@2@AEBV32@@Z",
            "?imbue@ios_base@std@@QAE?AVlocale@2@ABV32@@Z"));
    SET(p_money_put_str, N("?put@?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@QEBA?AV?$ostreambuf_iterator@DU?$char_traits@D@std@@@2@V32@_NAEAVios_base@2@DAEBV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@@Z",
            "?put@?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@QBE?AV?$ostreambuf_iterator@DU?$char_traits@D@std@@@2@V32@_NAAVios_base@2@DABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@@Z"));
    SET(p_basic_ios_rdbuf, N("?rdbuf@?$basic_ios@DU?$char_traits@D@std@@@std@@QEBAPEAV?$basic_streambuf@DU?$char_traits@D@std@@@2@XZ",
            "?rdbuf@?$basic_ios@DU?$char_traits@D@std@@@std@@QBEPAV?$basic_streambuf@DU?$char_traits@D@std@@@2@XZ"));
    SET(p_ios_base_setf, N("?setf@ios_base@std@@QEAAHH@Z",
            "?setf@ios_base@std@@QAEHH@Z"));
    SET(p_ostringstream_str, N("?str@?$basic_ostringstream@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QEBA?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@XZ",
            "?str@?$basic_ostringstream@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QBE?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@XZ"));
    SET(p_MP_Mul, N("?_MP_Mul@tr1@std@@YAXQEA_K_K1@Z", "?_MP_Mul@tr1@std@@YAXQA_K_K1@Z"));
    SET(p_MP_Rem, N("?_MP_Rem@tr1@std@@YAXQEA_K_K@Z", "?_MP_Rem@tr1@std@@YAXQA_K_K@Z"));
    SET(p_MP_Add, N("?_MP_Add@tr1@std@@YAXQEA_K_K@Z", "?_MP_Add@tr1@std@@YAXQA_K_K@Z"));
    SET(p_MP_Get, N("?_MP_Get@tr1@std@@YA_KQEA_K@Z", "?_MP_Get@tr1@std@@YA_KQA_K@Z"));
    SET(p_Dnorm, "_Dnorm");
    SET(p_FDnorm, "_FDnorm");
    SET(p_Poly, "_Poly");
    return TRUE;
}

static void check_string(basic_string_char *str, const char *expected, const char *what)
{
    const char *text = p_string_c_str(str);
    ok(!strcmp(text, expected), "%s = \"%s\", expected \"%s\"\n", what, text, expected);
    p_string_dtor(str);
}

static void test_moneypunct(void)
{
    void *obj[32];
    basic_string_char str;
    pattern pat;

    /* the "C" locale: p_localeconv() has no monetary data, so no decimal point or separator, no digits after it, "-" for negative values */
    p_moneypunct_ctor_refs(obj, 0);
    ok(obj[0] == p_moneypunct_vtable, "the vtable is %p, expected %p\n", obj[0], p_moneypunct_vtable);
    ok(p_decimal_point(obj) == 0, "decimal_point() = %d\n", p_decimal_point(obj));
    ok(p_thousands_sep(obj) == 0, "thousands_sep() = %d\n", p_thousands_sep(obj));
    ok(p_frac_digits(obj) == 0, "frac_digits() = %d\n", p_frac_digits(obj));
    check_string(p_curr_symbol(obj, &str), "", "curr_symbol()");
    check_string(p_negative_sign(obj, &str), "-", "negative_sign()");
    memset(&pat, 0, sizeof(pat));
    p_pos_format(obj, &pat);
    ok(!memcmp(pat.field, "$+xv", 4), "pos_format() = %.4s\n", pat.field);
    p_neg_format(obj, &pat);
    ok(!memcmp(pat.field, "$+xv", 4), "neg_format() = %.4s\n", pat.field);
    p_moneypunct_dtor(obj);

    /* a named locale: the data of the C runtime's p_localeconv() for it */
    if(!p_setlocale(LC_MONETARY, "German_Germany.1252")) {
        skip("no German locale\n");
        return;
    } else {
        struct lconv *lc = p_localeconv();
        char expected_dp = lc->mon_decimal_point[0], expected_sep = lc->mon_thousands_sep[0];
        int expected_frac = lc->frac_digits;
        char symbol[16];

        lstrcpynA(symbol, lc->currency_symbol, sizeof(symbol));
        p_setlocale(LC_MONETARY, "C");
        p_moneypunct_ctor_name(obj, "German_Germany.1252", 0);
        ok(p_decimal_point(obj) == expected_dp && expected_dp == ',', "decimal_point() = '%c'\n", p_decimal_point(obj));
        ok(p_thousands_sep(obj) == expected_sep && expected_sep == '.', "thousands_sep() = '%c'\n", p_thousands_sep(obj));
        ok(p_frac_digits(obj) == expected_frac && expected_frac == 2, "frac_digits() = %d\n", p_frac_digits(obj));
        check_string(p_curr_symbol(obj, &str), symbol, "curr_symbol()");
        check_string(p_negative_sign(obj, &str), "-", "negative_sign()");
        p_neg_format(obj, &pat);
        /* "-1.234,56 €": the sign, the value, a space, the symbol */
        ok(!memcmp(pat.field, "+v $", 4), "neg_format() = %.4s\n", pat.field);
        p_moneypunct_dtor(obj);
    }
}

static void test_messages(void)
{
    void *obj[16], *loc[4];
    basic_string_char catalog, dflt, ret;

    p_messages_ctor_refs(obj, 0);
    p_locale_ctor(loc);
    p_string_ctor_cstr(&catalog, "catalog");
    p_string_ctor_cstr(&dflt, "default text");
    /* Visual C++ has no message catalogs: none opens, and get() answers the default */
    ok(p_messages_open(obj, &catalog, loc) == -1, "open() = %d\n", p_messages_open(obj, &catalog, loc));
    check_string(p_messages_get(obj, &ret, 0, 1, 2, &dflt), "default text", "get()");
    p_messages_close(obj, 0);
    p_string_dtor(&dflt);
    p_string_dtor(&catalog);
    p_locale_dtor(loc);
    p_messages_dtor(obj);
}

/* the basic_ios of a string stream: its virtual base, at the offset its vbtable gives */
static char* stream_ios(void *stream)
{
    return (char*)stream + ((int*)*(void**)stream)[1];
}

static void put_money(void *facet, const char *locale_name, int flags, const char *digits, const char *expected)
{
    void *stream[64], *loc[4], *old[4];
    basic_string_char val, str;
    ostreambuf_iterator dest, ret;
    char *ios;

    p_ostringstream_ctor_mode(stream, 2 /* out */, 1);
    ios = stream_ios(stream);
    if(locale_name) {
        p_locale_ctor_name(loc, locale_name, 0x3f);
        p_ios_base_imbue(ios, old, loc);
        p_locale_dtor(old);
        p_locale_dtor(loc);
    }
    p_ios_base_setf(ios, flags);
    dest.failed = 0;
    dest.strbuf = p_basic_ios_rdbuf(ios);
    p_string_ctor_cstr(&val, digits);
    p_money_put_str(facet, &ret, dest, 0, ios, ' ', &val);
    p_string_dtor(&val);
    check_string(p_ostringstream_str(stream, &str), expected, "money_put::put()");
    p_ostringstream_vbase_dtor(stream);
}

static void get_money(void *facet, const char *locale_name, int flags, const char *text, const char *expected, int expected_err)
{
    void *stream[64], *loc[4], *old[4];
    basic_string_char in, val;
    istreambuf_iterator first, last, ret;
    int err = 0;
    char *ios;

    p_string_ctor_cstr(&in, text);
    p_istringstream_ctor_str(stream, &in, 1 /* in */, 1);
    p_string_dtor(&in);
    ios = stream_ios(stream);
    if(locale_name) {
        p_locale_ctor_name(loc, locale_name, 0x3f);
        p_ios_base_imbue(ios, old, loc);
        p_locale_dtor(old);
        p_locale_dtor(loc);
    }
    p_ios_base_setf(ios, flags);
    memset(&first, 0, sizeof(first));
    memset(&last, 0, sizeof(last));
    first.strbuf = p_basic_ios_rdbuf(ios);
    p_string_ctor_cstr(&val, "unchanged");
    p_money_get_str(facet, &ret, first, last, 0, ios, &err, &val);
    ok(err == expected_err, "money_get::get(\"%s\"): state %x, expected %x\n", text, err, expected_err);
    check_string(&val, expected, "money_get::get()");
    p_istringstream_vbase_dtor(stream);
}

static void test_money_get_put(void)
{
    void *put[16], *get[16];

    p_money_put_ctor_refs(put, 0);
    p_money_get_ctor_refs(get, 0);
    /* the "C" locale: no grouping, no fraction digits, the default pattern { symbol, sign, none, value } */
    put_money(put, NULL, 0, "-1234", "-1234");
    put_money(put, NULL, 0, "1234567", "1234567");
    get_money(get, NULL, 0, "-1234", "-1234", 0x1 /* eofbit */);
    get_money(get, NULL, 0, "x", "unchanged", 0x2 /* failbit */);
    /* German: thousands grouped by '.', two fraction digits after ',', the currency symbol with showbase (0x8) */
    if(!p_setlocale(LC_MONETARY, "German_Germany.1252")) {
        skip("no German locale\n");
    } else {
        char symbol[16], expected[32];

        lstrcpynA(symbol, p_localeconv()->currency_symbol, sizeof(symbol));
        p_setlocale(LC_MONETARY, "C");
        sprintf(expected, "-1.234,56 %s", symbol);      /* sign, value, space, symbol */
        put_money(put, "German_Germany.1252", 0x8, "-123456", expected);
        put_money(put, "German_Germany.1252", 0, "7", "0,07 ");      /* the space field is written without showbase too */
        get_money(get, "German_Germany.1252", 0x8, expected, "-123456", 0x1);
        get_money(get, "German_Germany.1252", 0, "1.234,5 ", "123450", 0x1);      /* a space field that is not last needs a space */
        get_money(get, "German_Germany.1252", 0, "12.34,56", "unchanged", 0x3);      /* (a group of two digits) */
    }
    p_money_get_dtor(get);
    p_money_put_dtor(put);
}

static void test_mp(void)
{
    ULONGLONG w[5];

    /* (2^64 - 1)^2 = 0xfffffffffffffffe0000000000000001, in 32-bit digits from the least significant */
    p_MP_Mul(w, ~0ull, ~0ull);
    ok(w[0] == 1 && w[1] == 0 && w[2] == 0xfffffffe && w[3] == 0xffffffff && w[4] == 0,
            "_MP_Mul: %I64x %I64x %I64x %I64x %I64x\n", w[0], w[1], w[2], w[3], w[4]);
    p_MP_Add(w, 5);
    ok(p_MP_Get(w) == 6, "_MP_Get = %I64u\n", p_MP_Get(w));
    p_MP_Rem(w, 1000000007);
    ok(p_MP_Get(w) == 114944274 && !w[2] && !w[3] && !w[4], "_MP_Rem = %I64u\n", p_MP_Get(w));
}

static void test_floating_point(void)
{
    static const double tab[] = { 1, 2, 3 };
    union { double d; unsigned short sh[4]; } d;
    union { float f; unsigned short sh[2]; } f;
    short exp;

    ok(p_Poly(2.0, tab, 2) == 11.0, "_Poly = %f\n", p_Poly(2.0, tab, 2));
    /* the smallest denormal: its fraction is 2^-52 below the hidden bit, so the exponent correction is 1 - 52 */
    d.d = 4.9406564584124654e-324;
    exp = p_Dnorm(d.sh);
    ok(exp == -51 && d.sh[3] == 0 && d.sh[2] == 0 && d.sh[1] == 0 && d.sh[0] == 0, "_Dnorm = %d (%04x %04x %04x %04x)\n", exp, d.sh[3], d.sh[2],
            d.sh[1], d.sh[0]);
    d.d = -0.0;
    exp = p_Dnorm(d.sh);
    ok(exp == 1 && d.sh[3] == 0x8000, "_Dnorm(-0) = %d %04x\n", exp, d.sh[3]);
    f.f = 1.40129846e-45f;
    exp = p_FDnorm(f.sh);
    ok(exp == -22 && f.sh[1] == 0 && f.sh[0] == 0, "_FDnorm = %d (%04x %04x)\n", exp, f.sh[1], f.sh[0]);
}

START_TEST(tcos_facets)
{
    if(!init())
        return;
    test_moneypunct();
    test_messages();
    test_money_get_put();
    test_mp();
    test_floating_point();
    FreeLibrary(msvcp);
}
