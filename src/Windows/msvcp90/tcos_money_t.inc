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
/* The monetary facets and messages<> of one element type: _Mpunct<E>, moneypunct<E, false/true>, money_get<E>, money_put<E> and messages<E>. Included by
 * tcos_facets.inc for char (TCOS_S = char), wchar_t (TCOS_S = wchar) and unsigned short (TCOS_S = short, TCOS_SHORT): G's facets have the structures
 * of wchar_t's (TCOS_T = wchar), and functions, vtables and ids of their own, so a locale's moneypunct<unsigned short> is the one its money_get<unsigned
 * short> reads. The semantics are those of the C++ standard library ([locale.moneypunct], [locale.money.get], [locale.money.put],
 * [locale.messages]) as Visual C++ 2005/2008 have them: the "C" locale's moneypunct is that of localeconv() (Dinkumware's _Mpunct::_Init), and messages<>
 * has no catalogs (open answers -1, get answers the default string), as in Visual C++. */

#define TCOS_CAT2(a, b) a##b
#define TCOS_CAT(a, b) TCOS_CAT2(a, b)
#define F(name) TCOS_CAT(TCOS_CAT(name, _), TCOS_S)      /* F(mpunct) -> mpunct_char */
#define T(name) TCOS_CAT(TCOS_CAT(name, _), TCOS_T)      /* the type: unsigned short's facets are wchar_t's structures */
#define E TCOS_E

#if !TCOS_SHORT
typedef struct {
    locale_facet facet;
    const char *grouping;
    E dp;
    E sep;
    const E *curr_symbol;
    const E *plus_sign;
    const E *minus_sign;
    int frac_digits;
    money_pattern pos_format;
    money_pattern neg_format;
    bool intl;
} T(mpunct);

typedef struct {
    locale_facet facet;
    _Cvtvec cvt;
} T(money_get);

typedef struct {
    locale_facet facet;
    _Cvtvec cvt;
} T(money_put);

typedef struct {
    locale_facet facet;
    _Cvtvec cvt;
} T(messages);

/* ---- the strings of the facet: the locale's narrow text in the element type ---------------------------------------------------------------------- */

static E *T(money_str)(const char *text, const _Cvtvec *cvt)
{
#if TCOS_WIDE
    int len = MultiByteToWideChar(cvt->page, 0, text, -1, NULL, 0);
    E *ret;

    if(len <= 0) {
        ret = operator_new(sizeof(E));
        ret[0] = 0;
        return ret;
    }
    ret = operator_new(len * sizeof(E));
    MultiByteToWideChar(cvt->page, 0, text, -1, ret, len);
    return ret;
#else
    size_t len = strlen(text) + 1;
    E *ret = operator_new(len);
    memcpy(ret, text, len);
    return ret;
#endif
}

static E T(money_chr)(char ch, const _Cvtvec *cvt)
{
#if TCOS_WIDE
    return mb_to_wc(ch, cvt);
#else
    return ch;
#endif
}

static size_t T(money_len)(const E *text)
{
    size_t len = 0;
    while(text[len]) len++;
    return len;
}
#endif

/* ---- _Mpunct<E> ------------------------------------------------------------------------------------------------------------------------------- */

extern const vtable_ptr TCOS_CAT(F(mpunct), _vtable);
extern const vtable_ptr TCOS_CAT(F(moneypunct), _vtable);
extern const vtable_ptr TCOS_CAT(F(moneypunct_intl), _vtable);

/* ?_Makpat@?$_Mpunct@D@std@@AAEXAAUpattern@money_base@2@III@Z: the pattern of localeconv()'s cs_precedes, sep_by_space and sign_posn (Dinkumware's table:
 * three groups by sep_by_space, two rows by cs_precedes, five entries by sign_posn; any value out of range, or the international format, gives "$+xv") */
void __thiscall F(mpunct__Makpat)(T(mpunct) *this, money_pattern *pattern, unsigned int sep_by_space, unsigned int cs_precedes, unsigned int sign_posn)
{
    static const char table[] =
        "+v$x" "+v$x" "v$+x" "v+$x" "v$+x"
        "+$vx" "+$vx" "$v+x" "+$vx" "$+vx"
        "+v $" "+v $" "v $+" "v+ $" "v $+"
        "+$ v" "+$ v" "$ v+" "+$ v" "$+ v"
        "+xv$" "+ v$" "v$ +" "v+ $" "v$ +"
        "+x$v" "+$ v" "$v +" "+ $v" "$ +v";
    const char *src = this->intl || sep_by_space > 2 || cs_precedes > 1 || sign_posn > 4
        ? "$+xv" : table + sign_posn * 4 + cs_precedes * 20 + sep_by_space * 40;

    memcpy(pattern->field, src, sizeof(pattern->field));
}

/* ?_Init@?$_Mpunct@D@std@@IAEXABV_Locinfo@2@_N@Z: the locale's monetary data (localeconv()); isdef (a facet use_facet<> makes, _Getcat) replaces the
 * formats by the standard's default { symbol, sign, none, value } */
void __thiscall F(mpunct__Init)(T(mpunct) *this, const _Locinfo *locinfo, bool isdef)
{
    const struct lconv *lc = _Locinfo__Getlconv(locinfo);
    _Cvtvec cvt;
    int frac;

    _Locinfo__Getcvt(locinfo, &cvt);
    this->grouping = money_grouping_str(lc->mon_grouping);
    this->curr_symbol = T(money_str)(this->intl ? lc->int_curr_symbol : lc->currency_symbol, &cvt);
    this->plus_sign = T(money_str)((unsigned char)lc->p_sign_posn > 4 ? "" : lc->positive_sign, &cvt);
    this->minus_sign = T(money_str)((unsigned char)lc->n_sign_posn > 4 ? "-" : lc->negative_sign, &cvt);
    this->dp = T(money_chr)(lc->mon_decimal_point[0], &cvt);
    this->sep = T(money_chr)(lc->mon_thousands_sep[0], &cvt);
    frac = this->intl ? lc->int_frac_digits : lc->frac_digits;
    this->frac_digits = frac < 0 || frac >= CHAR_MAX ? 0 : frac;
    F(mpunct__Makpat)(this, &this->pos_format, lc->p_sep_by_space, lc->p_cs_precedes, lc->p_sign_posn);
    F(mpunct__Makpat)(this, &this->neg_format, lc->n_sep_by_space, lc->n_cs_precedes, lc->n_sign_posn);
    if(isdef) {
        memcpy(this->pos_format.field, "$+xv", 4);
        memcpy(this->neg_format.field, "$+xv", 4);
    }
}

/* ?_Init@?$_Mpunct@D@std@@IAEXABV_Locinfo@2@@Z (msvcp80, which has no isdef) */
void __thiscall F(mpunct__Init_old)(T(mpunct) *this, const _Locinfo *locinfo)
{
    F(mpunct__Init)(this, locinfo, FALSE);
}

/* ?_Tidy@?$_Mpunct@D@std@@AAEXXZ */
void __thiscall F(mpunct__Tidy)(T(mpunct) *this)
{
    operator_delete((char*)this->grouping);
    operator_delete((E*)this->curr_symbol);
    operator_delete((E*)this->plus_sign);
    operator_delete((E*)this->minus_sign);
    this->grouping = NULL;
    this->curr_symbol = this->plus_sign = this->minus_sign = NULL;
}

static T(mpunct)* F(mpunct_init_object)(T(mpunct) *this, const vtable_ptr *vtable, size_t refs, bool intl)
{
    locale_facet_ctor_refs(&this->facet, refs);
    this->facet.vtable = vtable;
    this->intl = intl;
    this->grouping = NULL;
    this->curr_symbol = this->plus_sign = this->minus_sign = NULL;
    return this;
}

/* ??0?$_Mpunct@D@std@@QAE@ABV_Locinfo@1@I_N1@Z: _Mpunct(const _Locinfo&, size_t refs, bool intl, bool isdef) */
T(mpunct)* __thiscall F(mpunct_ctor_locinfo)(T(mpunct) *this, const _Locinfo *locinfo, size_t refs, bool intl, bool isdef)
{
    F(mpunct_init_object)(this, &TCOS_CAT(F(mpunct), _vtable), refs, intl);
    F(mpunct__Init)(this, locinfo, isdef);
    return this;
}

/* ??0?$_Mpunct@D@std@@IAE@PBDI_N1@Z: _Mpunct(const char *locale name, size_t refs, bool intl, bool isdef) */
T(mpunct)* __thiscall F(mpunct_ctor_name)(T(mpunct) *this, const char *name, size_t refs, bool intl, bool isdef)
{
    _Locinfo locinfo;

    F(mpunct_init_object)(this, &TCOS_CAT(F(mpunct), _vtable), refs, intl);
    _Locinfo_ctor_cstr(&locinfo, name);
    F(mpunct__Init)(this, &locinfo, isdef);
    _Locinfo_dtor(&locinfo);
    return this;
}

/* ??0?$_Mpunct@D@std@@QAE@ABV_Locinfo@1@I_N@Z (msvcp80): _Mpunct(const _Locinfo&, size_t refs, bool intl) */
T(mpunct)* __thiscall F(mpunct_ctor_locinfo_old)(T(mpunct) *this, const _Locinfo *locinfo, size_t refs, bool intl)
{
    return F(mpunct_ctor_locinfo)(this, locinfo, refs, intl, FALSE);
}

/* ??0?$_Mpunct@D@std@@IAE@PBDI_N@Z (msvcp80): _Mpunct(const char *locale name, size_t refs, bool intl) */
T(mpunct)* __thiscall F(mpunct_ctor_name_old)(T(mpunct) *this, const char *name, size_t refs, bool intl)
{
    return F(mpunct_ctor_name)(this, name, refs, intl, FALSE);
}

/* ??0?$_Mpunct@D@std@@QAE@I_N@Z: _Mpunct(size_t refs, bool intl), the "C" locale */
T(mpunct)* __thiscall F(mpunct_ctor_refs)(T(mpunct) *this, size_t refs, bool intl)
{
    _Locinfo locinfo;

    F(mpunct_init_object)(this, &TCOS_CAT(F(mpunct), _vtable), refs, intl);
    _Locinfo_ctor(&locinfo);
    F(mpunct__Init)(this, &locinfo, FALSE);
    _Locinfo_dtor(&locinfo);
    return this;
}

/* ??1?$_Mpunct@D@std@@MAE@XZ (and moneypunct's destructors) */
void __thiscall F(mpunct_dtor)(T(mpunct) *this)
{
    F(mpunct__Tidy)(this);
    locale_facet_dtor(&this->facet);
}

T(mpunct)* __thiscall F(mpunct_vector_dtor)(T(mpunct) *this, unsigned int flags)
{
    if(flags & 2) {
        /* an array, with the number of elements stored before the first object */
        INT_PTR i, *ptr = (INT_PTR *)this-1;

        for(i=*ptr-1; i>=0; i--)
            F(mpunct_dtor)(this+i);
        operator_delete(ptr);
    } else {
        F(mpunct_dtor)(this);
        if(flags & 1)
            operator_delete(this);
    }
    return this;
}

/* the virtual functions: vtable entries 1 to 9 (0 is the destructor) */
#define call_mpunct_do(this, index, ret, type, args) CALL_VTBL_FUNC(this, 4 * (index), ret, type, args)

E __thiscall F(mpunct_do_decimal_point)(const T(mpunct) *this) { return this->dp; }
E __thiscall F(mpunct_decimal_point)(const T(mpunct) *this) { return call_mpunct_do(this, 1, E, (const T(mpunct)*), (this)); }
E __thiscall F(mpunct_do_thousands_sep)(const T(mpunct) *this) { return this->sep; }
E __thiscall F(mpunct_thousands_sep)(const T(mpunct) *this) { return call_mpunct_do(this, 2, E, (const T(mpunct)*), (this)); }
basic_string_char* __thiscall F(mpunct_do_grouping)(const T(mpunct) *this, basic_string_char *ret)
{
    return MSVCP_basic_string_char_ctor_cstr(ret, this->grouping);
}
basic_string_char* __thiscall F(mpunct_grouping)(const T(mpunct) *this, basic_string_char *ret)
{
    return call_mpunct_do(this, 3, basic_string_char*, (const T(mpunct)*, basic_string_char*), (this, ret));
}
T(basic_string)* __thiscall F(mpunct_do_curr_symbol)(const T(mpunct) *this, T(basic_string) *ret)
{
    return F(MSVCP_basic_string_ctor_cstr)(ret, this->curr_symbol);
}
T(basic_string)* __thiscall F(mpunct_curr_symbol)(const T(mpunct) *this, T(basic_string) *ret)
{
    return call_mpunct_do(this, 4, T(basic_string)*, (const T(mpunct)*, T(basic_string)*), (this, ret));
}
T(basic_string)* __thiscall F(mpunct_do_positive_sign)(const T(mpunct) *this, T(basic_string) *ret)
{
    return F(MSVCP_basic_string_ctor_cstr)(ret, this->plus_sign);
}
T(basic_string)* __thiscall F(mpunct_positive_sign)(const T(mpunct) *this, T(basic_string) *ret)
{
    return call_mpunct_do(this, 5, T(basic_string)*, (const T(mpunct)*, T(basic_string)*), (this, ret));
}
T(basic_string)* __thiscall F(mpunct_do_negative_sign)(const T(mpunct) *this, T(basic_string) *ret)
{
    return F(MSVCP_basic_string_ctor_cstr)(ret, this->minus_sign);
}
T(basic_string)* __thiscall F(mpunct_negative_sign)(const T(mpunct) *this, T(basic_string) *ret)
{
    return call_mpunct_do(this, 6, T(basic_string)*, (const T(mpunct)*, T(basic_string)*), (this, ret));
}
int __thiscall F(mpunct_do_frac_digits)(const T(mpunct) *this) { return this->frac_digits; }
int __thiscall F(mpunct_frac_digits)(const T(mpunct) *this) { return call_mpunct_do(this, 7, int, (const T(mpunct)*), (this)); }
money_pattern* __thiscall F(mpunct_do_pos_format)(const T(mpunct) *this, money_pattern *ret)
{
    *ret = this->pos_format;
    return ret;
}
money_pattern* __thiscall F(mpunct_pos_format)(const T(mpunct) *this, money_pattern *ret)
{
    return call_mpunct_do(this, 8, money_pattern*, (const T(mpunct)*, money_pattern*), (this, ret));
}
money_pattern* __thiscall F(mpunct_do_neg_format)(const T(mpunct) *this, money_pattern *ret)
{
    *ret = this->neg_format;
    return ret;
}
money_pattern* __thiscall F(mpunct_neg_format)(const T(mpunct) *this, money_pattern *ret)
{
    return call_mpunct_do(this, 9, money_pattern*, (const T(mpunct)*, money_pattern*), (this, ret));
}

/* ---- moneypunct<E, false> and moneypunct<E, true> ------------------------------------------------------------------------------------------------ */

/* ?id@?$moneypunct@D$0A@@std@@2V0locale@2@A and ?id@?$moneypunct@D$00@std@@2V0locale@2@A */
locale_id F(moneypunct_id) = {0};
locale_id F(moneypunct_intl_id) = {0};
/* ?intl@?$moneypunct@D$0A@@std@@2_NB and ?intl@?$moneypunct@D$00@std@@2_NB */
const bool F(moneypunct_intl_false) = FALSE;
const bool F(moneypunct_intl_true) = TRUE;

#define TCOS_MONEYPUNCT(kind, INTL)                                                                                                                         \
/* ??0?$moneypunct@D$0A@@std@@QAE@ABV_Locinfo@1@I_N@Z */                                                                                                  \
T(mpunct)* __thiscall F(moneypunct##kind##_ctor_locinfo)(T(mpunct) *this, const _Locinfo *locinfo, size_t refs, bool isdef)                              \
{                                                                                                                                                         \
    F(mpunct_init_object)(this, &TCOS_CAT(F(moneypunct##kind), _vtable), refs, INTL);                                                                              \
    F(mpunct__Init)(this, locinfo, isdef);                                                                                                               \
    return this;                                                                                                                                          \
}                                                                                                                                                         \
/* ??0?$moneypunct@D$0A@@std@@QAE@ABV_Locinfo@1@I@Z (msvcp80) */                                                                                        \
T(mpunct)* __thiscall F(moneypunct##kind##_ctor_locinfo_old)(T(mpunct) *this, const _Locinfo *locinfo, size_t refs)                                       \
{                                                                                                                                                         \
    return F(moneypunct##kind##_ctor_locinfo)(this, locinfo, refs, FALSE);                                                                                \
}                                                                                                                                                         \
/* ??0?$moneypunct@D$0A@@std@@IAE@PBDI@Z */                                                                                                               \
T(mpunct)* __thiscall F(moneypunct##kind##_ctor_name)(T(mpunct) *this, const char *name, size_t refs)                                                    \
{                                                                                                                                                         \
    _Locinfo locinfo;                                                                                                                                     \
                                                                                                                                                          \
    F(mpunct_init_object)(this, &TCOS_CAT(F(moneypunct##kind), _vtable), refs, INTL);                                                                              \
    _Locinfo_ctor_cstr(&locinfo, name);                                                                                                                   \
    F(mpunct__Init)(this, &locinfo, FALSE);                                                                                                              \
    _Locinfo_dtor(&locinfo);                                                                                                                              \
    return this;                                                                                                                                          \
}                                                                                                                                                         \
/* ??0?$moneypunct@D$0A@@std@@QAE@I@Z */                                                                                                                  \
T(mpunct)* __thiscall F(moneypunct##kind##_ctor_refs)(T(mpunct) *this, size_t refs)                                                                     \
{                                                                                                                                                         \
    _Locinfo locinfo;                                                                                                                                     \
                                                                                                                                                          \
    F(mpunct_init_object)(this, &TCOS_CAT(F(moneypunct##kind), _vtable), refs, INTL);                                                                              \
    _Locinfo_ctor(&locinfo);                                                                                                                              \
    F(mpunct__Init)(this, &locinfo, FALSE);                                                                                                              \
    _Locinfo_dtor(&locinfo);                                                                                                                              \
    return this;                                                                                                                                          \
}                                                                                                                                                         \
/* ??_F?$moneypunct@D$0A@@std@@QAEXXZ */                                                                                                                  \
T(mpunct)* __thiscall F(moneypunct##kind##_ctor)(T(mpunct) *this)                                                                                        \
{                                                                                                                                                         \
    return F(moneypunct##kind##_ctor_refs)(this, 0);                                                                                                     \
}                                                                                                                                                         \
/* ?_Getcat@?$moneypunct@D$0A@@std@@SAIPAPBVfacet@locale@2@PBV42@@Z: the facet of the locale's monetary category */                                       \
size_t __cdecl F(moneypunct##kind##__Getcat)(const locale_facet **facet, const locale *loc)                                                              \
{                                                                                                                                                         \
    if(facet && !*facet) {                                                                                                                                \
        _Locinfo locinfo;                                                                                                                                 \
                                                                                                                                                          \
        *facet = operator_new(sizeof(T(mpunct)));                                                                                                         \
        _Locinfo_ctor_cstr(&locinfo, locale_string_char_c_str(&loc->ptr->name));                                                                          \
        F(moneypunct##kind##_ctor_locinfo)((T(mpunct)*)*facet, &locinfo, 0, TRUE);                                                                        \
        _Locinfo_dtor(&locinfo);                                                                                                                          \
    }                                                                                                                                                     \
    return LC_MONETARY;                                                                                                                                   \
}                                                                                                                                                         \
/* ?_Getcat@?$moneypunct@D$0A@@std@@SAIPAPBVfacet@locale@2@@Z (msvcp80): the facet of the "C" locale */                                                 \
size_t __cdecl F(moneypunct##kind##__Getcat_old)(const locale_facet **facet)                                                                            \
{                                                                                                                                                         \
    return F(moneypunct##kind##__Getcat)(facet, locale_classic());                                                                                       \
}                                                                                                                                                         \
T(mpunct)* F(moneypunct##kind##_use_facet)(const locale *loc)                                                                                            \
{                                                                                                                                                         \
    static T(mpunct) *obj = NULL;                                                                                                                         \
    _Lockit lock;                                                                                                                                         \
    const locale_facet *fac;                                                                                                                              \
                                                                                                                                                          \
    _Lockit_ctor_locktype(&lock, _LOCK_LOCALE);                                                                                                           \
    fac = locale__Getfacet(loc, locale_id_operator_size_t(&F(moneypunct##kind##_id)));                                                                   \
    if(fac) {                                                                                                                                             \
        _Lockit_dtor(&lock);                                                                                                                              \
        return (T(mpunct)*)fac;                                                                                                                           \
    }                                                                                                                                                     \
    if(obj) {                                                                                                                                             \
        _Lockit_dtor(&lock);                                                                                                                              \
        return obj;                                                                                                                                       \
    }                                                                                                                                                     \
    F(moneypunct##kind##__Getcat)(&fac, loc);                                                                                                            \
    obj = (T(mpunct)*)fac;                                                                                                                                \
    call_locale_facet__Incref(&obj->facet);                                                                                                               \
    locale_facet_register(&obj->facet);                                                                                                                   \
    _Lockit_dtor(&lock);                                                                                                                                  \
    return obj;                                                                                                                                           \
}
TCOS_MONEYPUNCT(, FALSE)
TCOS_MONEYPUNCT(_intl, TRUE)
#undef TCOS_MONEYPUNCT

static T(mpunct)* F(money_punct)(const locale *loc, bool intl)
{
    return intl ? F(moneypunct_intl_use_facet)(loc) : F(moneypunct_use_facet)(loc);
}

/* ---- money_get<E> ------------------------------------------------------------------------------------------------------------------------------ */

/* ?id@?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@2V0locale@2@A */
locale_id F(money_get_id) = {0};
extern const vtable_ptr TCOS_CAT(F(money_get), _vtable);

/* ?_Init@?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@IAEXABV_Locinfo@2@@Z */
void __thiscall F(money_get__Init)(T(money_get) *this, const _Locinfo *locinfo)
{
    _Locinfo__Getcvt(locinfo, &this->cvt);
}

/* ??0?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@QAE@ABV_Locinfo@1@I@Z */
T(money_get)* __thiscall F(money_get_ctor_locinfo)(T(money_get) *this, const _Locinfo *locinfo, size_t refs)
{
    locale_facet_ctor_refs(&this->facet, refs);
    this->facet.vtable = &TCOS_CAT(F(money_get), _vtable);
    F(money_get__Init)(this, locinfo);
    return this;
}

/* ??0?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@QAE@I@Z */
T(money_get)* __thiscall F(money_get_ctor_refs)(T(money_get) *this, size_t refs)
{
    _Locinfo locinfo;

    _Locinfo_ctor(&locinfo);
    F(money_get_ctor_locinfo)(this, &locinfo, refs);
    _Locinfo_dtor(&locinfo);
    return this;
}

/* ??_F?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@QAEXXZ */
T(money_get)* __thiscall F(money_get_ctor)(T(money_get) *this)
{
    return F(money_get_ctor_refs)(this, 0);
}

/* ??1?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@MAE@XZ */
void __thiscall F(money_get_dtor)(T(money_get) *this)
{
    locale_facet_dtor(&this->facet);
}

T(money_get)* __thiscall F(money_get_vector_dtor)(T(money_get) *this, unsigned int flags)
{
    if(flags & 2) {
        INT_PTR i, *ptr = (INT_PTR *)this-1;

        for(i=*ptr-1; i>=0; i--)
            F(money_get_dtor)(this+i);
        operator_delete(ptr);
    } else {
        F(money_get_dtor)(this);
        if(flags & 1)
            operator_delete(this);
    }
    return this;
}

/* ?_Getcat@?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@SAIPAPBVfacet@locale@2@PBV42@@Z */
size_t __cdecl F(money_get__Getcat)(const locale_facet **facet, const locale *loc)
{
    if(facet && !*facet) {
        _Locinfo locinfo;

        *facet = operator_new(sizeof(T(money_get)));
        _Locinfo_ctor_cstr(&locinfo, locale_string_char_c_str(&loc->ptr->name));
        F(money_get_ctor_locinfo)((T(money_get)*)*facet, &locinfo, 0);
        _Locinfo_dtor(&locinfo);
    }
    return LC_MONETARY;
}

/* msvcp80's _Getcat, which has no locale: the facet of the "C" locale */
size_t __cdecl F(money_get__Getcat_old)(const locale_facet **facet)
{
    return F(money_get__Getcat)(facet, locale_classic());
}

/* Does the text at the iterator match the whole of `text`? It consumes the characters that match. */
static bool F(money_get_match)(T(istreambuf_iterator) *first, const E *text)
{
    for(; *text; text++) {
        if(!first->strbuf || F(istreambuf_iterator_val)(first) != *text)
            return FALSE;
        F(istreambuf_iterator_inc)(first);
    }
    return TRUE;
}

static void F(money_get_skip_space)(T(istreambuf_iterator) *first, const T(ctype) *ctype, size_t *count)
{
    *count = 0;
    while(first->strbuf && F(ctype_is_ch)(ctype, _SPACE, F(istreambuf_iterator_val)(first))) {
        F(istreambuf_iterator_inc)(first);
        (*count)++;
    }
}

/* ?_Getmfld@?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@ABA?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@AAV?$istreambuf_iterator@DU?$char_traits@D@std@@@2@0_NAAVios_base@2@@Z
 * Reads a monetary field of the format of moneypunct<E, intl> of the stream's locale: the result is the digits (the widened '0'..'9') of the value in
 * units of the smallest currency unit (the fraction digits, padded with '0' to frac_digits, follow the integer ones without a decimal point), with a
 * widened '-' in front if the negative sign was there. An empty string means no valid field (the caller sets failbit). The grouping is checked when
 * thousands separators were read. */
T(basic_string)* __thiscall F(money_get__Getmfld)(const T(money_get) *this, T(basic_string) *ret, T(istreambuf_iterator) *first,
        T(istreambuf_iterator) *last, bool intl, ios_base *base)
{
    const T(mpunct) *punct = F(money_punct)(IOS_LOCALE(base), intl);
    const T(ctype) *ctype = F(ctype_use_facet)(IOS_LOCALE(base));
    money_pattern pattern;
    const E *sign = NULL;      /* the sign string whose first character was read: its other characters come at the end */
    bool negative = FALSE, ok = TRUE, have_digits = FALSE, grouped = FALSE;
    char groups[256];      /* the digit counts of the integer part's groups, from the left */
    size_t group_count = 0, digits_in_group = 0, int_digits = 0, frac_read = 0, spaces;
    int part, frac_digits = punct->frac_digits;
    E zero = F(ctype_widen_ch)(ctype, '0');

    F(MSVCP_basic_string_ctor)(ret);
    F(mpunct_neg_format)(punct, &pattern);
    for(part = 0; part < 4 && ok; part++) {
        switch(pattern.field[part]) {
        case MONEY_SYMBOL: {
            /* optional unless showbase, or unless something must still follow it (a sign of more than one character, or a later field) */
            bool required = (base->fmtfl & FMTFLAG_showbase) ||
                (sign && sign[0] && sign[1]) || (part < 2 && pattern.field[part + 1] != MONEY_NONE && pattern.field[3] != MONEY_SYMBOL);
            const E *symbol = punct->curr_symbol;
            size_t i = 0;

            if(!required && !(base->fmtfl & FMTFLAG_showbase)) {
                /* consumed only if it is there */
                while(symbol[i] && first->strbuf && F(istreambuf_iterator_val)(first) == symbol[i]) {
                    F(istreambuf_iterator_inc)(first);
                    i++;
                }
                if(i && symbol[i]) ok = FALSE;      /* a part of it */
            } else if(!F(money_get_match)(first, symbol)) {
                ok = FALSE;
            }
            break;
        }
        case MONEY_SIGN:
            if(!first->strbuf) {
                if(punct->plus_sign[0] && punct->minus_sign[0]) ok = FALSE;
                else if(!punct->plus_sign[0] && punct->minus_sign[0]) sign = NULL;
                break;
            }
            if(punct->plus_sign[0] && F(istreambuf_iterator_val)(first) == punct->plus_sign[0]) {
                sign = punct->plus_sign;
                F(istreambuf_iterator_inc)(first);
            } else if(punct->minus_sign[0] && F(istreambuf_iterator_val)(first) == punct->minus_sign[0]) {
                sign = punct->minus_sign;
                negative = TRUE;
                F(istreambuf_iterator_inc)(first);
            } else if(punct->plus_sign[0] && punct->minus_sign[0]) {
                ok = FALSE;      /* one of the two is required */
            } else if(!punct->plus_sign[0] && punct->minus_sign[0]) {
                negative = FALSE;      /* no sign: the positive one, which is empty */
            }
            break;
        case MONEY_SPACE:
            if(part == 3) break;      /* at the end: nothing is consumed */
            F(money_get_skip_space)(first, ctype, &spaces);
            if(!spaces) ok = FALSE;      /* at least one white space character */
            break;
        case MONEY_NONE:
            if(part == 3) break;
            F(money_get_skip_space)(first, ctype, &spaces);
            break;
        case MONEY_VALUE: {
            bool frac = FALSE;

            while(first->strbuf) {
                E ch = F(istreambuf_iterator_val)(first);

                if(F(ctype_is_ch)(ctype, _DIGIT, ch)) {
                    char digit = F(ctype_narrow_ch)(ctype, ch, '0');

                    if(frac) {
                        if(frac_read < (size_t)frac_digits) {
                            F(MSVCP_basic_string_append_ch)(ret, zero + (digit - '0'));
                            frac_read++;
                        }
                    } else {
                        /* leading zeros of the integer part are dropped (one stays if all are) */
                        if(int_digits || digit != '0')
                            F(MSVCP_basic_string_append_ch)(ret, zero + (digit - '0'));
                        int_digits++;
                        digits_in_group++;
                    }
                    have_digits = TRUE;
                } else if(!frac && frac_digits > 0 && ch == punct->dp) {
                    frac = TRUE;
                } else if(!frac && punct->sep && ch == punct->sep && punct->grouping[0] > 0 && punct->grouping[0] < CHAR_MAX) {
                    if(!digits_in_group || group_count == sizeof(groups)) {
                        ok = FALSE;
                        break;
                    }
                    groups[group_count++] = (char)(digits_in_group > 127 ? 127 : digits_in_group);
                    digits_in_group = 0;
                    grouped = TRUE;
                } else {
                    break;
                }
                F(istreambuf_iterator_inc)(first);
            }
            if(!have_digits) {
                ok = FALSE;
                break;
            }
            if(!int_digits || F(MSVCP_basic_string_length)(ret) == frac_read) {
                /* only zeros (or no integer digits): one zero for the integer part */
                if(!F(MSVCP_basic_string_length)(ret) || F(MSVCP_basic_string_length)(ret) == frac_read) {
                    T(basic_string) tmp;

                    F(MSVCP_basic_string_ctor)(&tmp);
                    F(MSVCP_basic_string_append_ch)(&tmp, zero);
                    F(MSVCP_basic_string_append_str)(&tmp, ret);
                    F(MSVCP_basic_string_assign)(ret, &tmp);
                    F(MSVCP_basic_string_dtor)(&tmp);
                }
            }
            for(; frac_read < (size_t)frac_digits; frac_read++)
                F(MSVCP_basic_string_append_ch)(ret, zero);
            if(grouped) {
                /* the groups, from the right: the last one counts digits_in_group; each must equal the grouping's size for it, and the leftmost
                 * may be shorter */
                const char *g = punct->grouping;
                size_t idx = group_count;
                size_t size = digits_in_group;
                bool leftmost;

                for(;;) {
                    leftmost = idx == 0;
                    if(*g <= 0 || *g >= CHAR_MAX) break;      /* no further grouping: any size */
                    if(leftmost ? size > (size_t)*g || !size : size != (size_t)*g) {
                        ok = FALSE;
                        break;
                    }
                    if(leftmost) break;
                    if(g[1]) g++;
                    size = (unsigned char)groups[--idx];
                }
            }
            break;
        }
        default:
            ok = FALSE;
            break;
        }
    }
    /* the other characters of the sign */
    if(ok && sign && sign[0] && !F(money_get_match)(first, sign + 1))
        ok = FALSE;
    if(!ok) {
        F(MSVCP_basic_string_clear)(ret);
        return ret;
    }
    if(negative) {
        T(basic_string) tmp;

        F(MSVCP_basic_string_ctor)(&tmp);
        F(MSVCP_basic_string_append_ch)(&tmp, F(ctype_widen_ch)(ctype, '-'));
        F(MSVCP_basic_string_append_str)(&tmp, ret);
        F(MSVCP_basic_string_assign)(ret, &tmp);
        F(MSVCP_basic_string_dtor)(&tmp);
    }
    return ret;
}

/* ?do_get@?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@MBE?AV?$istreambuf_iterator@DU?$char_traits@D@std@@@2@V32@0_NAAVios_base@2@AAHAAV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@@Z */
T(istreambuf_iterator)* __thiscall F(money_get_do_get_str)(const T(money_get) *this, T(istreambuf_iterator) *ret, T(istreambuf_iterator) first,
        T(istreambuf_iterator) last, bool intl, ios_base *base, int *err, T(basic_string) *val)
{
    T(basic_string) field;

    F(money_get__Getmfld)(this, &field, &first, &last, intl, base);
    if(!F(MSVCP_basic_string_length)(&field))
        *err |= IOSTATE_failbit;
    else
        F(MSVCP_basic_string_assign)(val, &field);
    F(MSVCP_basic_string_dtor)(&field);
    if(!first.strbuf)
        *err |= IOSTATE_eofbit;
    *ret = first;
    return ret;
}

/* ?do_get@?$money_get@DV?$istreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@MBE?AV?$istreambuf_iterator@DU?$char_traits@D@std@@@2@V32@0_NAAVios_base@2@AAHAAO@Z */
T(istreambuf_iterator)* __thiscall F(money_get_do_get_ldouble)(const T(money_get) *this, T(istreambuf_iterator) *ret, T(istreambuf_iterator) first,
        T(istreambuf_iterator) last, bool intl, ios_base *base, int *err, double *val)
{
    const T(ctype) *ctype = F(ctype_use_facet)(IOS_LOCALE(base));
    T(basic_string) field;
    size_t len, i;

    F(money_get__Getmfld)(this, &field, &first, &last, intl, base);
    len = F(MSVCP_basic_string_length)(&field);
    if(!len) {
        *err |= IOSTATE_failbit;
    } else {
        /* the digits in narrow characters: '-' and '0'..'9' */
        const E *text = F(MSVCP_basic_string_c_str)(&field);
        char *narrow = operator_new(len + 1), *end;
        double value;

        for(i = 0; i < len; i++)
            narrow[i] = F(ctype_narrow_ch)(ctype, text[i], '0');
        narrow[len] = 0;
        errno = 0;
        value = strtod(narrow, &end);
        if(errno == ERANGE || *end)
            *err |= IOSTATE_failbit;
        else
            *val = value;
        operator_delete(narrow);
    }
    F(MSVCP_basic_string_dtor)(&field);
    if(!first.strbuf)
        *err |= IOSTATE_eofbit;
    *ret = first;
    return ret;
}

T(istreambuf_iterator)* __thiscall F(money_get_get_str)(const T(money_get) *this, T(istreambuf_iterator) *ret, T(istreambuf_iterator) first,
        T(istreambuf_iterator) last, bool intl, ios_base *base, int *err, T(basic_string) *val)
{
    return CALL_VTBL_FUNC(this, 4, T(istreambuf_iterator)*, (const T(money_get)*, T(istreambuf_iterator)*, T(istreambuf_iterator), T(istreambuf_iterator),
                bool, ios_base*, int*, T(basic_string)*), (this, ret, first, last, intl, base, err, val));
}

T(istreambuf_iterator)* __thiscall F(money_get_get_ldouble)(const T(money_get) *this, T(istreambuf_iterator) *ret, T(istreambuf_iterator) first,
        T(istreambuf_iterator) last, bool intl, ios_base *base, int *err, double *val)
{
    return CALL_VTBL_FUNC(this, 8, T(istreambuf_iterator)*, (const T(money_get)*, T(istreambuf_iterator)*, T(istreambuf_iterator), T(istreambuf_iterator),
                bool, ios_base*, int*, double*), (this, ret, first, last, intl, base, err, val));
}

/* ---- money_put<E> ------------------------------------------------------------------------------------------------------------------------------ */

/* ?id@?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@2V0locale@2@A */
locale_id F(money_put_id) = {0};
extern const vtable_ptr TCOS_CAT(F(money_put), _vtable);

/* ?_Init@?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@IAEXABV_Locinfo@2@@Z */
void __thiscall F(money_put__Init)(T(money_put) *this, const _Locinfo *locinfo)
{
    _Locinfo__Getcvt(locinfo, &this->cvt);
}

T(money_put)* __thiscall F(money_put_ctor_locinfo)(T(money_put) *this, const _Locinfo *locinfo, size_t refs)
{
    locale_facet_ctor_refs(&this->facet, refs);
    this->facet.vtable = &TCOS_CAT(F(money_put), _vtable);
    F(money_put__Init)(this, locinfo);
    return this;
}

T(money_put)* __thiscall F(money_put_ctor_refs)(T(money_put) *this, size_t refs)
{
    _Locinfo locinfo;

    _Locinfo_ctor(&locinfo);
    F(money_put_ctor_locinfo)(this, &locinfo, refs);
    _Locinfo_dtor(&locinfo);
    return this;
}

T(money_put)* __thiscall F(money_put_ctor)(T(money_put) *this)
{
    return F(money_put_ctor_refs)(this, 0);
}

void __thiscall F(money_put_dtor)(T(money_put) *this)
{
    locale_facet_dtor(&this->facet);
}

T(money_put)* __thiscall F(money_put_vector_dtor)(T(money_put) *this, unsigned int flags)
{
    if(flags & 2) {
        INT_PTR i, *ptr = (INT_PTR *)this-1;

        for(i=*ptr-1; i>=0; i--)
            F(money_put_dtor)(this+i);
        operator_delete(ptr);
    } else {
        F(money_put_dtor)(this);
        if(flags & 1)
            operator_delete(this);
    }
    return this;
}

size_t __cdecl F(money_put__Getcat)(const locale_facet **facet, const locale *loc)
{
    if(facet && !*facet) {
        _Locinfo locinfo;

        *facet = operator_new(sizeof(T(money_put)));
        _Locinfo_ctor_cstr(&locinfo, locale_string_char_c_str(&loc->ptr->name));
        F(money_put_ctor_locinfo)((T(money_put)*)*facet, &locinfo, 0);
        _Locinfo_dtor(&locinfo);
    }
    return LC_MONETARY;
}

/* msvcp80's _Getcat, which has no locale: the facet of the "C" locale */
size_t __cdecl F(money_put__Getcat_old)(const locale_facet **facet)
{
    return F(money_put__Getcat)(facet, locale_classic());
}

/* ?_Put@?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@CA?AV?$ostreambuf_iterator@DU?$char_traits@D@std@@@2@V32@V?$_String_const_iterator@DU?$char_traits@D@std@@V?$allocator@D@2@@2@I@Z
 * (static) writes `count` elements from a string iterator */
T(ostreambuf_iterator)* __cdecl F(money_put__Put)(T(ostreambuf_iterator) *ret, T(ostreambuf_iterator) dest, T(String_iterator) src, size_t count)
{
    const E *p = src.pos;

    for(; count > 0; count--)
        F(ostreambuf_iterator_put)(&dest, *p++);
    *ret = dest;
    return ret;
}

/* ?_Rep@?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@CA?AV?$ostreambuf_iterator@DU?$char_traits@D@std@@@2@V32@DI@Z
 * (static) writes `count` copies of an element */
T(ostreambuf_iterator)* __cdecl F(money_put__Rep)(T(ostreambuf_iterator) *ret, T(ostreambuf_iterator) dest, E ch, size_t count)
{
    for(; count > 0; count--)
        F(ostreambuf_iterator_put)(&dest, ch);
    *ret = dest;
    return ret;
}

/* ?_Putmfld@?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@ABA?AV?$ostreambuf_iterator@DU?$char_traits@D@std@@@2@V32@_NAAVios_base@2@D_NV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@@Z
 * Writes the digits `digits` (the value in units of the smallest currency unit) as a monetary field of moneypunct<E, intl>: the decimal point before
 * the last frac_digits digits, the integer part grouped, the currency symbol if showbase, the sign's first element where the pattern has it and its
 * others after the field, padded with `fill` to the stream's width (where the pattern has space or none for internal adjustment). */
T(ostreambuf_iterator)* __thiscall F(money_put__Putmfld)(const T(money_put) *this, T(ostreambuf_iterator) *ret, T(ostreambuf_iterator) dest,
        bool intl, ios_base *base, E fill, bool negative, T(basic_string) digits)
{
    const T(mpunct) *punct = F(money_punct)(IOS_LOCALE(base), intl);
    const T(ctype) *ctype = F(ctype_use_facet)(IOS_LOCALE(base));
    const E *sign = negative ? punct->minus_sign : punct->plus_sign;
    const E *src = F(MSVCP_basic_string_c_str)(&digits);
    size_t ndigits = F(MSVCP_basic_string_length)(&digits), frac = punct->frac_digits > 0 ? punct->frac_digits : 0;
    size_t i, length, pad, int_len, out_len, internal_at = 4;
    money_pattern pattern;
    T(basic_string) value;
    E zero = F(ctype_widen_ch)(ctype, '0');
    int part;

    /* the value: digits as given, at least frac + 1 of them (leading zeros added), the decimal point, the integer part grouped */
    F(MSVCP_basic_string_ctor)(&value);
    int_len = ndigits > frac ? ndigits - frac : 0;
    {
        /* the integer digits, with separators inserted from the right per grouping */
        E *buffer;
        size_t groups_max = int_len ? int_len : 1;
        size_t pos, written = 0;
        const char *g = punct->grouping;
        size_t in_group = 0, group_size = *g > 0 && *g < CHAR_MAX ? (size_t)*g : 0;

        buffer = operator_new((groups_max * 2 + 1) * sizeof(E));
        pos = groups_max * 2;
        if(!int_len) {
            buffer[--pos] = zero;
            written++;
        }
        for(i = int_len; i > 0; i--) {
            if(group_size && in_group == group_size && punct->sep) {
                buffer[--pos] = punct->sep;
                written++;
                in_group = 0;
                if(g[1] > 0 && g[1] < CHAR_MAX) { g++; group_size = (size_t)*g; }
                else if(g[1]) group_size = 0;      /* (CHAR_MAX or negative: no more grouping) */
            }
            buffer[--pos] = src[i - 1];
            written++;
            in_group++;
        }
        F(MSVCP_basic_string_append_len)(&value, buffer + pos, written);
        operator_delete(buffer);
    }
    if(frac) {
        F(MSVCP_basic_string_append_ch)(&value, punct->dp);
        for(i = ndigits; i < frac; i++)
            F(MSVCP_basic_string_append_ch)(&value, zero);
        for(i = ndigits > frac ? ndigits - frac : 0; i < ndigits; i++)
            F(MSVCP_basic_string_append_ch)(&value, src[i]);
    }

    if(negative) F(mpunct_neg_format)(punct, &pattern);
    else F(mpunct_pos_format)(punct, &pattern);

    /* the length of the whole field */
    out_len = F(MSVCP_basic_string_length)(&value) + T(money_len)(sign);
    for(part = 0; part < 4; part++) {
        if(pattern.field[part] == MONEY_SYMBOL && (base->fmtfl & FMTFLAG_showbase))
            out_len += T(money_len)(punct->curr_symbol);
        else if(pattern.field[part] == MONEY_SPACE)
            out_len++;
        if((pattern.field[part] == MONEY_SPACE || pattern.field[part] == MONEY_NONE) && internal_at == 4)
            internal_at = part;
    }
    length = base->wide > 0 ? (size_t)base->wide : 0;
    pad = length > out_len ? length - out_len : 0;

    if(pad && (base->fmtfl & FMTFLAG_adjustfield) != FMTFLAG_left && (base->fmtfl & FMTFLAG_adjustfield) != FMTFLAG_internal) {
        F(money_put__Rep)(&dest, dest, fill, pad);
        pad = 0;
    }
    if(pad && (base->fmtfl & FMTFLAG_adjustfield) == FMTFLAG_internal && internal_at == 4) {
        /* nowhere inside: before the field */
        F(money_put__Rep)(&dest, dest, fill, pad);
        pad = 0;
    }
    for(part = 0; part < 4; part++) {
        switch(pattern.field[part]) {
        case MONEY_SYMBOL:
            if(base->fmtfl & FMTFLAG_showbase) {
                const E *p;
                for(p = punct->curr_symbol; *p; p++)
                    F(ostreambuf_iterator_put)(&dest, *p);
            }
            break;
        case MONEY_SIGN:
            if(sign[0])
                F(ostreambuf_iterator_put)(&dest, sign[0]);
            break;
        case MONEY_VALUE: {
            const E *p = F(MSVCP_basic_string_c_str)(&value);
            size_t n = F(MSVCP_basic_string_length)(&value);
            for(i = 0; i < n; i++)
                F(ostreambuf_iterator_put)(&dest, p[i]);
            break;
        }
        case MONEY_SPACE:
        case MONEY_NONE:
            if(pattern.field[part] == MONEY_SPACE)
                F(ostreambuf_iterator_put)(&dest, F(ctype_widen_ch)(ctype, ' '));
            if(pad && (base->fmtfl & FMTFLAG_adjustfield) == FMTFLAG_internal && (size_t)part == internal_at) {
                F(money_put__Rep)(&dest, dest, fill, pad);
                pad = 0;
            }
            break;
        }
    }
    if(sign[0]) {
        const E *p;
        for(p = sign + 1; *p; p++)
            F(ostreambuf_iterator_put)(&dest, *p);
    }
    if(pad)      /* left adjustment */
        F(money_put__Rep)(&dest, dest, fill, pad);
    base->wide = 0;
    F(MSVCP_basic_string_dtor)(&value);
    F(MSVCP_basic_string_dtor)(&digits);
    *ret = dest;
    return ret;
}

/* ?do_put@?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@MBE?AV?$ostreambuf_iterator@DU?$char_traits@D@std@@@2@V32@_NAAVios_base@2@DABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@@Z
 * The digits of the string: an optional leading '-' (negative), then the digits up to the first element that is not one. */
T(ostreambuf_iterator)* __thiscall F(money_put_do_put_str)(const T(money_put) *this, T(ostreambuf_iterator) *ret, T(ostreambuf_iterator) dest,
        bool intl, ios_base *base, E fill, const T(basic_string) *val)
{
    const T(ctype) *ctype = F(ctype_use_facet)(IOS_LOCALE(base));
    const E *p = F(MSVCP_basic_string_c_str)(val);
    size_t n = F(MSVCP_basic_string_length)(val), i = 0;
    bool negative = FALSE;
    T(basic_string) digits;

    F(MSVCP_basic_string_ctor)(&digits);
    if(n && p[0] == F(ctype_widen_ch)(ctype, '-')) {
        negative = TRUE;
        i++;
    }
    for(; i < n && F(ctype_is_ch)(ctype, _DIGIT, p[i]); i++)
        F(MSVCP_basic_string_append_ch)(&digits, p[i]);
    return F(money_put__Putmfld)(this, ret, dest, intl, base, fill, negative, digits);
}

/* ?do_put@?$money_put@DV?$ostreambuf_iterator@DU?$char_traits@D@std@@@std@@@std@@MBE?AV?$ostreambuf_iterator@DU?$char_traits@D@std@@@2@V32@_NAAVios_base@2@DO@Z
 * A long double (here a double, as Visual C++'s) of units: rounded to an integer, its decimal digits. */
T(ostreambuf_iterator)* __thiscall F(money_put_do_put_ldouble)(const T(money_put) *this, T(ostreambuf_iterator) *ret, T(ostreambuf_iterator) dest,
        bool intl, ios_base *base, E fill, double val)
{
    const T(ctype) *ctype = F(ctype_use_facet)(IOS_LOCALE(base));
    T(basic_string) digits;
    bool negative = val < 0;
    char buffer[400];      /* (DBL_MAX has 309 integer digits) */
    int len, i;

    if(negative) val = -val;
    if(val != val || val > DBL_MAX) {
        /* not a number of units: nothing to write but the padding of an empty field */
        len = 0;
    } else {
        len = sprintf(buffer, "%.0f", val);      /* (at most 309 digits: val <= DBL_MAX) */
        if(len < 0 || len >= (int)sizeof(buffer)) len = 0;
    }
    F(MSVCP_basic_string_ctor)(&digits);
    for(i = 0; i < len; i++)
        F(MSVCP_basic_string_append_ch)(&digits, F(ctype_widen_ch)(ctype, buffer[i]));
    if(negative) {
        /* "-0" is not negative */
        for(i = 0; i < len && buffer[i] == '0'; i++) ;
        if(i == len) negative = FALSE;
    }
    return F(money_put__Putmfld)(this, ret, dest, intl, base, fill, negative, digits);
}

T(ostreambuf_iterator)* __thiscall F(money_put_put_str)(const T(money_put) *this, T(ostreambuf_iterator) *ret, T(ostreambuf_iterator) dest,
        bool intl, ios_base *base, E fill, const T(basic_string) *val)
{
    return CALL_VTBL_FUNC(this, 4, T(ostreambuf_iterator)*, (const T(money_put)*, T(ostreambuf_iterator)*, T(ostreambuf_iterator), bool, ios_base*,
                E, const T(basic_string)*), (this, ret, dest, intl, base, fill, val));
}

T(ostreambuf_iterator)* __thiscall F(money_put_put_ldouble)(const T(money_put) *this, T(ostreambuf_iterator) *ret, T(ostreambuf_iterator) dest,
        bool intl, ios_base *base, E fill, double val)
{
    return CALL_VTBL_FUNC(this, 8, T(ostreambuf_iterator)*, (const T(money_put)*, T(ostreambuf_iterator)*, T(ostreambuf_iterator), bool, ios_base*,
                E, double), (this, ret, dest, intl, base, fill, val));
}

/* ---- messages<E> ------------------------------------------------------------------------------------------------------------------------------ */

/* ?id@?$messages@D@std@@2V0locale@2@A */
locale_id F(messages_id) = {0};
extern const vtable_ptr TCOS_CAT(F(messages), _vtable);

/* ?_Init@?$messages@D@std@@IAEXABV_Locinfo@2@@Z */
void __thiscall F(messages__Init)(T(messages) *this, const _Locinfo *locinfo)
{
    _Locinfo__Getcvt(locinfo, &this->cvt);
}

T(messages)* __thiscall F(messages_ctor_locinfo)(T(messages) *this, const _Locinfo *locinfo, size_t refs)
{
    locale_facet_ctor_refs(&this->facet, refs);
    this->facet.vtable = &TCOS_CAT(F(messages), _vtable);
    F(messages__Init)(this, locinfo);
    return this;
}

/* ??0?$messages@D@std@@IAE@PBDI@Z */
T(messages)* __thiscall F(messages_ctor_name)(T(messages) *this, const char *name, size_t refs)
{
    _Locinfo locinfo;

    _Locinfo_ctor_cstr(&locinfo, name);
    F(messages_ctor_locinfo)(this, &locinfo, refs);
    _Locinfo_dtor(&locinfo);
    return this;
}

T(messages)* __thiscall F(messages_ctor_refs)(T(messages) *this, size_t refs)
{
    _Locinfo locinfo;

    _Locinfo_ctor(&locinfo);
    F(messages_ctor_locinfo)(this, &locinfo, refs);
    _Locinfo_dtor(&locinfo);
    return this;
}

T(messages)* __thiscall F(messages_ctor)(T(messages) *this)
{
    return F(messages_ctor_refs)(this, 0);
}

void __thiscall F(messages_dtor)(T(messages) *this)
{
    locale_facet_dtor(&this->facet);
}

T(messages)* __thiscall F(messages_vector_dtor)(T(messages) *this, unsigned int flags)
{
    if(flags & 2) {
        INT_PTR i, *ptr = (INT_PTR *)this-1;

        for(i=*ptr-1; i>=0; i--)
            F(messages_dtor)(this+i);
        operator_delete(ptr);
    } else {
        F(messages_dtor)(this);
        if(flags & 1)
            operator_delete(this);
    }
    return this;
}

size_t __cdecl F(messages__Getcat)(const locale_facet **facet, const locale *loc)
{
    if(facet && !*facet) {
        _Locinfo locinfo;

        *facet = operator_new(sizeof(T(messages)));
        _Locinfo_ctor_cstr(&locinfo, locale_string_char_c_str(&loc->ptr->name));
        F(messages_ctor_locinfo)((T(messages)*)*facet, &locinfo, 0);
        _Locinfo_dtor(&locinfo);
    }
    return LC_MESSAGES_MSVCP;
}

/* msvcp80's _Getcat, which has no locale: the facet of the "C" locale */
size_t __cdecl F(messages__Getcat_old)(const locale_facet **facet)
{
    return F(messages__Getcat)(facet, locale_classic());
}

/* ?do_open@?$messages@D@std@@MBEHABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@ABVlocale@2@@Z: Visual C++ has no message catalogs, so
 * none opens: -1, as the standard says for a catalog that cannot be opened */
int __thiscall F(messages_do_open)(const T(messages) *this, const basic_string_char *catalog, const locale *loc)
{
    return -1;
}

int __thiscall F(messages_open)(const T(messages) *this, const basic_string_char *catalog, const locale *loc)
{
    return CALL_VTBL_FUNC(this, 4, int, (const T(messages)*, const basic_string_char*, const locale*), (this, catalog, loc));
}

/* ?do_get@?$messages@D@std@@MBE?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@2@HHHABV32@@Z: the default text (there is no catalog to
 * look the message up in) */
T(basic_string)* __thiscall F(messages_do_get)(const T(messages) *this, T(basic_string) *ret, int catalog, int set, int message, const T(basic_string) *dflt)
{
    F(MSVCP_basic_string_ctor)(ret);
    F(MSVCP_basic_string_assign)(ret, dflt);
    return ret;
}

T(basic_string)* __thiscall F(messages_get)(const T(messages) *this, T(basic_string) *ret, int catalog, int set, int message, const T(basic_string) *dflt)
{
    return CALL_VTBL_FUNC(this, 8, T(basic_string)*, (const T(messages)*, T(basic_string)*, int, int, int, const T(basic_string)*),
            (this, ret, catalog, set, message, dflt));
}

/* ?do_close@?$messages@D@std@@MBEXH@Z: there is nothing open to close */
void __thiscall F(messages_do_close)(const T(messages) *this, int catalog)
{
}

void __thiscall F(messages_close)(const T(messages) *this, int catalog)
{
    CALL_VTBL_FUNC(this, 12, void, (const T(messages)*, int), (this, catalog));
}

/* ---- use_facet<> of the stream facets: the locale's facet, else one of the locale made once ------------------------------------------------------ */

#define TCOS_USE_FACET(name)                                                                                                                              \
T(name)* F(name##_use_facet)(const locale *loc)                                                                                                           \
{                                                                                                                                                         \
    static T(name) *obj = NULL;                                                                                                                           \
    _Lockit lock;                                                                                                                                         \
    const locale_facet *fac;                                                                                                                              \
                                                                                                                                                          \
    _Lockit_ctor_locktype(&lock, _LOCK_LOCALE);                                                                                                           \
    fac = locale__Getfacet(loc, locale_id_operator_size_t(&F(name##_id)));                                                                               \
    if(fac) {                                                                                                                                             \
        _Lockit_dtor(&lock);                                                                                                                              \
        return (T(name)*)fac;                                                                                                                             \
    }                                                                                                                                                     \
    if(obj) {                                                                                                                                             \
        _Lockit_dtor(&lock);                                                                                                                              \
        return obj;                                                                                                                                       \
    }                                                                                                                                                     \
    F(name##__Getcat)(&fac, loc);                                                                                                                         \
    obj = (T(name)*)fac;                                                                                                                                  \
    call_locale_facet__Incref(&obj->facet);                                                                                                               \
    locale_facet_register(&obj->facet);                                                                                                                   \
    _Lockit_dtor(&lock);                                                                                                                                  \
    return obj;                                                                                                                                           \
}
TCOS_USE_FACET(money_get)
TCOS_USE_FACET(money_put)
TCOS_USE_FACET(messages)
#undef TCOS_USE_FACET

#undef F
#undef T
#undef E
#undef TCOS_CAT
#undef TCOS_CAT2
