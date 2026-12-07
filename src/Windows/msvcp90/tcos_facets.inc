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
/* The facets of msvcp80/msvcp90 that Wine's locale.c has no code for (included at its end, so that it shares its helpers): money_base, messages_base and
 * time_base, _Mpunct<E>, moneypunct<E, Intl>, money_get<E>, money_put<E>, messages<E> for char, wchar_t and unsigned short (tcos_money_t.inc), and
 * time_get<unsigned short> (the functions of time_get<wchar_t>, with a vtable and an id of its own). Their exports are in tcos_exports.spec. */

#include <float.h>

/* money_base::pattern: four parts of a monetary format, Dinkumware's characters for money_base::part */
typedef struct { char field[4]; } money_pattern;
enum { MONEY_SYMBOL = '$', MONEY_SIGN = '+', MONEY_SPACE = ' ', MONEY_VALUE = 'v', MONEY_NONE = 'x' };
#define LC_MESSAGES_MSVCP 6      /* (Dinkumware's _X_MESSAGES: the category after LC_TIME) */

static char *money_grouping_str(const char *grouping)
{
    size_t len = strlen(grouping) + 1;
    char *ret = operator_new(len);
    memcpy(ret, grouping, len);
    return ret;
}

basic_string_char* __thiscall MSVCP_basic_string_char_append(basic_string_char*, const basic_string_char*);
basic_string_char* __thiscall MSVCP_basic_string_char_append_cstr_len(basic_string_char*, const char*, size_t);
basic_string_wchar* __thiscall MSVCP_basic_string_wchar_append(basic_string_wchar*, const basic_string_wchar*);
basic_string_wchar* __thiscall MSVCP_basic_string_wchar_append_cstr_len(basic_string_wchar*, const wchar_t*, size_t);
basic_string_wchar* __thiscall MSVCP_basic_string_wchar_assign(basic_string_wchar*, const basic_string_wchar*);

/* the names the template uses, for each element type */
#define MSVCP_basic_string_ctor_char MSVCP_basic_string_char_ctor
#define MSVCP_basic_string_ctor_cstr_char MSVCP_basic_string_char_ctor_cstr
#define MSVCP_basic_string_append_ch_char MSVCP_basic_string_char_append_ch
#define MSVCP_basic_string_append_str_char MSVCP_basic_string_char_append
#define MSVCP_basic_string_append_len_char MSVCP_basic_string_char_append_cstr_len
#define MSVCP_basic_string_length_char MSVCP_basic_string_char_length
#define MSVCP_basic_string_c_str_char MSVCP_basic_string_char_c_str
#define MSVCP_basic_string_dtor_char MSVCP_basic_string_char_dtor
#define MSVCP_basic_string_assign_char MSVCP_basic_string_char_assign
#define MSVCP_basic_string_clear_char MSVCP_basic_string_char_clear
#define MSVCP_basic_string_ctor_wchar MSVCP_basic_string_wchar_ctor
#define MSVCP_basic_string_ctor_cstr_wchar MSVCP_basic_string_wchar_ctor_cstr
#define MSVCP_basic_string_append_ch_wchar MSVCP_basic_string_wchar_append_ch
#define MSVCP_basic_string_append_str_wchar MSVCP_basic_string_wchar_append
#define MSVCP_basic_string_append_len_wchar MSVCP_basic_string_wchar_append_cstr_len
#define MSVCP_basic_string_length_wchar MSVCP_basic_string_wchar_length
#define MSVCP_basic_string_c_str_wchar MSVCP_basic_string_wchar_c_str
#define MSVCP_basic_string_dtor_wchar MSVCP_basic_string_wchar_dtor
#define MSVCP_basic_string_assign_wchar MSVCP_basic_string_wchar_assign
#define MSVCP_basic_string_clear_wchar MSVCP_basic_string_wchar_clear
#define istreambuf_iterator_val_char istreambuf_iterator_char_val
#define istreambuf_iterator_inc_char istreambuf_iterator_char_inc
#define ostreambuf_iterator_put_char ostreambuf_iterator_char_put
#define istreambuf_iterator_val_wchar istreambuf_iterator_wchar_val
#define istreambuf_iterator_inc_wchar istreambuf_iterator_wchar_inc
#define ostreambuf_iterator_put_wchar ostreambuf_iterator_wchar_put
#define ctype_use_facet_char ctype_char_use_facet
#define ctype_is_ch_char ctype_char_is_ch
#define ctype_widen_ch_char ctype_char_widen_ch
#define ctype_narrow_ch_char ctype_char_narrow_ch
#define ctype_use_facet_wchar ctype_wchar_use_facet
#define ctype_is_ch_wchar ctype_wchar_is_ch
#define ctype_widen_ch_wchar ctype_wchar_widen_ch
#define ctype_narrow_ch_wchar ctype_wchar_narrow_ch

#define MSVCP_basic_string_ctor_short MSVCP_basic_string_wchar_ctor
#define MSVCP_basic_string_ctor_cstr_short MSVCP_basic_string_wchar_ctor_cstr
#define MSVCP_basic_string_append_ch_short MSVCP_basic_string_wchar_append_ch
#define MSVCP_basic_string_append_str_short MSVCP_basic_string_wchar_append
#define MSVCP_basic_string_append_len_short MSVCP_basic_string_wchar_append_cstr_len
#define MSVCP_basic_string_length_short MSVCP_basic_string_wchar_length
#define MSVCP_basic_string_c_str_short MSVCP_basic_string_wchar_c_str
#define MSVCP_basic_string_dtor_short MSVCP_basic_string_wchar_dtor
#define MSVCP_basic_string_assign_short MSVCP_basic_string_wchar_assign
#define MSVCP_basic_string_clear_short MSVCP_basic_string_wchar_clear
#define istreambuf_iterator_val_short istreambuf_iterator_wchar_val
#define istreambuf_iterator_inc_short istreambuf_iterator_wchar_inc
#define ostreambuf_iterator_put_short ostreambuf_iterator_wchar_put
#define ctype_use_facet_short ctype_short_use_facet      /* (ctype<unsigned short> has ctype<wchar_t>'s structure) */
#define ctype_is_ch_short ctype_wchar_is_ch
#define ctype_widen_ch_short ctype_wchar_widen_ch
#define ctype_narrow_ch_short ctype_wchar_narrow_ch

/* _String_const_iterator<E> as msvcp80/msvcp90 pass it (by value): the string and the position */
typedef struct { const void *bstr; const char *pos; } String_iterator_char;
typedef struct { const void *bstr; const wchar_t *pos; } String_iterator_wchar;

#define TCOS_E char
#define TCOS_S char
#define TCOS_T char
#define TCOS_WIDE 0
#define TCOS_SHORT 0
#include "tcos_money_t.inc"
#undef TCOS_E
#undef TCOS_S
#undef TCOS_T
#undef TCOS_WIDE
#undef TCOS_SHORT
#define TCOS_E wchar_t
#define TCOS_S wchar
#define TCOS_T wchar
#define TCOS_WIDE 1
#define TCOS_SHORT 0
#include "tcos_money_t.inc"
#undef TCOS_S
#undef TCOS_SHORT
#define TCOS_S short
#define TCOS_SHORT 1
#include "tcos_money_t.inc"
#undef TCOS_E
#undef TCOS_S
#undef TCOS_T
#undef TCOS_WIDE
#undef TCOS_SHORT


/* ---- money_base, messages_base and time_base: the facet base classes, whose only virtual function is the destructor ---------------------------------- */

typedef struct { locale_facet facet; } tcos_base_facet;

#define TCOS_BASE_FACET(name)                                                                                                                             \
extern const vtable_ptr name##_vtable;                                                                                                                    \
/* ??0name@std@@QAE@I@Z */                                                                                                                                \
tcos_base_facet* __thiscall name##_ctor_refs(tcos_base_facet *this, size_t refs)                                                                          \
{                                                                                                                                                         \
    locale_facet_ctor_refs(&this->facet, refs);                                                                                                           \
    this->facet.vtable = &name##_vtable;                                                                                                                  \
    return this;                                                                                                                                          \
}                                                                                                                                                         \
/* ??_Fname@std@@QAEXXZ: the default constructor (refs 0) */                                                                                             \
tcos_base_facet* __thiscall name##_ctor(tcos_base_facet *this)                                                                                            \
{                                                                                                                                                         \
    return name##_ctor_refs(this, 0);                                                                                                                     \
}                                                                                                                                                         \
/* ??1name@std@@UAE@XZ */                                                                                                                                 \
void __thiscall name##_dtor(tcos_base_facet *this)                                                                                                        \
{                                                                                                                                                         \
    locale_facet_dtor(&this->facet);                                                                                                                      \
}                                                                                                                                                         \
tcos_base_facet* __thiscall name##_vector_dtor(tcos_base_facet *this, unsigned int flags)                                                                 \
{                                                                                                                                                         \
    if(flags & 2) {                                                                                                                                       \
        INT_PTR i, *ptr = (INT_PTR *)this-1;                                                                                                              \
                                                                                                                                                          \
        for(i=*ptr-1; i>=0; i--)                                                                                                                          \
            name##_dtor(this+i);                                                                                                                          \
        operator_delete(ptr);                                                                                                                             \
    } else {                                                                                                                                              \
        name##_dtor(this);                                                                                                                                \
        if(flags & 1)                                                                                                                                     \
            operator_delete(this);                                                                                                                        \
    }                                                                                                                                                     \
    return this;                                                                                                                                          \
}
TCOS_BASE_FACET(money_base)
TCOS_BASE_FACET(messages_base)
TCOS_BASE_FACET(time_base)
#undef TCOS_BASE_FACET

/* ---- time_get<unsigned short>: time_get<wchar_t>'s functions, with its own constructors, vtable and id -------------------------------------------- */

/* ?id@?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@2V0locale@2@A */
locale_id time_get_short_id = {0};
extern const vtable_ptr time_get_short_vtable;

/* ??0?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QAE@ABV_Locinfo@1@I@Z */
time_get_wchar* __thiscall time_get_short_ctor_locinfo(time_get_wchar *this, const _Locinfo *locinfo, size_t refs)
{
    time_get_wchar_ctor_locinfo(this, locinfo, refs);
    this->facet.vtable = &time_get_short_vtable;
    return this;
}

/* ??0?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@IAE@PBDI@Z */
time_get_wchar* __thiscall time_get_short_ctor_name(time_get_wchar *this, const char *name, size_t refs)
{
    time_get_wchar_ctor_name(this, name, refs);
    this->facet.vtable = &time_get_short_vtable;
    return this;
}

/* ??0?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QAE@I@Z */
time_get_wchar* __thiscall time_get_short_ctor_refs(time_get_wchar *this, size_t refs)
{
    time_get_wchar_ctor_refs(this, refs);
    this->facet.vtable = &time_get_short_vtable;
    return this;
}

/* ??_F?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@QAEXXZ */
time_get_wchar* __thiscall time_get_short_ctor(time_get_wchar *this)
{
    return time_get_short_ctor_refs(this, 0);
}

/* ?_Getcat@?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@SAIPAPBVfacet@locale@2@PBV42@@Z */
unsigned int __cdecl time_get_short__Getcat(const locale_facet **facet, const locale *loc)
{
    if(facet && !*facet) {
        _Locinfo locinfo;

        *facet = operator_new(sizeof(time_get_wchar));
        _Locinfo_ctor_cstr(&locinfo, locale_string_char_c_str(&loc->ptr->name));
        time_get_short_ctor_locinfo((time_get_wchar*)*facet, &locinfo, 0);
        _Locinfo_dtor(&locinfo);
    }
    return LC_TIME;
}

/* ?_Getcat@?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@SAIPAPBVfacet@locale@2@@Z (msvcp80) */
unsigned int __cdecl time_get_short__Getcat_old(const locale_facet **facet)
{
    return time_get_short__Getcat(facet, locale_classic());
}

/* msvcp80's time_get<char> and time_get<wchar_t>::_Getcat, which have no locale */
unsigned int __cdecl time_get_char__Getcat_old(const locale_facet **facet)
{
    return time_get_char__Getcat(facet, locale_classic());
}

unsigned int __cdecl time_get_wchar__Getcat_old(const locale_facet **facet)
{
    return time_get_wchar__Getcat(facet, locale_classic());
}

static time_get_wchar* time_get_short_use_facet(const locale *loc)
{
    static time_get_wchar *obj = NULL;
    _Lockit lock;
    const locale_facet *fac;

    _Lockit_ctor_locktype(&lock, _LOCK_LOCALE);
    fac = locale__Getfacet(loc, locale_id_operator_size_t(&time_get_short_id));
    if(fac) {
        _Lockit_dtor(&lock);
        return (time_get_wchar*)fac;
    }
    if(obj) {
        _Lockit_dtor(&lock);
        return obj;
    }
    time_get_short__Getcat(&fac, loc);
    obj = (time_get_wchar*)fac;
    call_locale_facet__Incref(&obj->facet);
    locale_facet_register(&obj->facet);
    _Lockit_dtor(&lock);
    return obj;
}

/* ---- the facets of a locale's categories (locale::_Locimp::_Makexloc, _Makewloc and _Makeushloc) ------------------------------------------------- */

/* Adds a facet of the element type: the one of `loc` if there is a locale to copy, else one made from `locinfo`. */
#define TCOS_ADD_FACET(type, size, getcat, use_facet, ctor, id)                                                                                           \
    if(cat & (1 << (getcat(NULL, NULL) - 1))) {                                                                                                           \
        type *f;                                                                                                                                          \
                                                                                                                                                          \
        if(loc) {                                                                                                                                         \
            f = (type*)use_facet(loc);                                                                                                                    \
        } else {                                                                                                                                          \
            f = operator_new(size);                                                                                                                       \
            ctor;                                                                                                                                         \
        }                                                                                                                                                 \
        locale__Locimp__Addfac(locimp, &f->facet, locale_id_operator_size_t(&id));                                                                         \
    }

#define TCOS_ADD_MONEY_FACETS(S, T)                                                                                                                       \
static void tcos_add_facets_##S(const _Locinfo *locinfo, category cat, locale__Locimp *locimp, const locale *loc)                                         \
{                                                                                                                                                         \
    TCOS_ADD_FACET(mpunct_##T, sizeof(mpunct_##T), moneypunct__Getcat_##S, moneypunct_use_facet_##S,                                                       \
            moneypunct_ctor_locinfo_##S(f, locinfo, 0, FALSE), moneypunct_id_##S)                                                                         \
    TCOS_ADD_FACET(mpunct_##T, sizeof(mpunct_##T), moneypunct_intl__Getcat_##S, moneypunct_intl_use_facet_##S,                                             \
            moneypunct_intl_ctor_locinfo_##S(f, locinfo, 0, FALSE), moneypunct_intl_id_##S)                                                               \
    TCOS_ADD_FACET(money_get_##T, sizeof(money_get_##T), money_get__Getcat_##S, money_get_use_facet_##S,                                                   \
            money_get_ctor_locinfo_##S(f, locinfo, 0), money_get_id_##S)                                                                                  \
    TCOS_ADD_FACET(money_put_##T, sizeof(money_put_##T), money_put__Getcat_##S, money_put_use_facet_##S,                                                   \
            money_put_ctor_locinfo_##S(f, locinfo, 0), money_put_id_##S)                                                                                  \
    TCOS_ADD_FACET(messages_##T, sizeof(messages_##T), messages__Getcat_##S, messages_use_facet_##S,                                                       \
            messages_ctor_locinfo_##S(f, locinfo, 0), messages_id_##S)                                                                                    \
}
TCOS_ADD_MONEY_FACETS(char, char)
TCOS_ADD_MONEY_FACETS(wchar, wchar)
TCOS_ADD_MONEY_FACETS(short, wchar)

void tcos_facets_makexloc(const _Locinfo *locinfo, category cat, locale__Locimp *locimp, const locale *loc)
{
    tcos_add_facets_char(locinfo, cat, locimp, loc);
}

void tcos_facets_makewloc(const _Locinfo *locinfo, category cat, locale__Locimp *locimp, const locale *loc)
{
    tcos_add_facets_wchar(locinfo, cat, locimp, loc);
}

void tcos_facets_makeushloc(const _Locinfo *locinfo, category cat, locale__Locimp *locimp, const locale *loc)
{
    tcos_add_facets_short(locinfo, cat, locimp, loc);
    TCOS_ADD_FACET(time_get_wchar, sizeof(time_get_wchar), time_get_short__Getcat, time_get_short_use_facet,
            time_get_short_ctor_locinfo(f, locinfo, 0), time_get_short_id)
}
#undef TCOS_ADD_MONEY_FACETS
#undef TCOS_ADD_FACET

/* ---- RTTI and vtables ----------------------------------------------------------------------------------------------------------------------------- */

DEFINE_RTTI_DATA(money_base, 0, ".?AUmoney_base@std@@", locale_facet_rtti_base_descriptor)
DEFINE_RTTI_DATA(messages_base, 0, ".?AUmessages_base@std@@", locale_facet_rtti_base_descriptor)
#define TCOS_MONEY_RTTI(S, G)                                                                                                                             \
DEFINE_RTTI_DATA(mpunct_##S, 0, ".?AV?$_Mpunct@" G "@std@@", money_base_rtti_base_descriptor, locale_facet_rtti_base_descriptor)                         \
DEFINE_RTTI_DATA(moneypunct_##S, 0, ".?AV?$moneypunct@" G "$0A@@std@@", mpunct_##S##_rtti_base_descriptor, money_base_rtti_base_descriptor,                \
        locale_facet_rtti_base_descriptor)                                                                                                                \
DEFINE_RTTI_DATA(moneypunct_intl_##S, 0, ".?AV?$moneypunct@" G "$00@std@@", mpunct_##S##_rtti_base_descriptor, money_base_rtti_base_descriptor,            \
        locale_facet_rtti_base_descriptor)                                                                                                                \
DEFINE_RTTI_DATA(money_get_##S, 0, ".?AV?$money_get@" G "V?$istreambuf_iterator@" G "U?$char_traits@" G "@std@@@std@@@std@@",                            \
        money_base_rtti_base_descriptor, locale_facet_rtti_base_descriptor)                                                                               \
DEFINE_RTTI_DATA(money_put_##S, 0, ".?AV?$money_put@" G "V?$ostreambuf_iterator@" G "U?$char_traits@" G "@std@@@std@@@std@@",                            \
        money_base_rtti_base_descriptor, locale_facet_rtti_base_descriptor)                                                                               \
DEFINE_RTTI_DATA(messages_##S, 0, ".?AV?$messages@" G "@std@@", messages_base_rtti_base_descriptor, locale_facet_rtti_base_descriptor)
TCOS_MONEY_RTTI(char, "D")
TCOS_MONEY_RTTI(wchar, "_W")
TCOS_MONEY_RTTI(short, "G")
#undef TCOS_MONEY_RTTI
DEFINE_RTTI_DATA(time_get_short, 0, ".?AV?$time_get@GV?$istreambuf_iterator@GU?$char_traits@G@std@@@std@@@std@@", time_base_rtti_base_descriptor,
        locale_facet_rtti_base_descriptor)

/* the vtables: the destructor, then the virtual functions in Visual C++'s order (overloads of one name in reverse order of declaration) */
#define TCOS_MPUNCT_VTABLE(name, S)                                                                                                                       \
    __ASM_VTABLE(name,                                                                                                                                    \
            VTABLE_ADD_FUNC(mpunct_vector_dtor_##S)                                                                                                       \
            VTABLE_ADD_FUNC(mpunct_do_decimal_point_##S)                                                                                                  \
            VTABLE_ADD_FUNC(mpunct_do_thousands_sep_##S)                                                                                                  \
            VTABLE_ADD_FUNC(mpunct_do_grouping_##S)                                                                                                       \
            VTABLE_ADD_FUNC(mpunct_do_curr_symbol_##S)                                                                                                    \
            VTABLE_ADD_FUNC(mpunct_do_positive_sign_##S)                                                                                                  \
            VTABLE_ADD_FUNC(mpunct_do_negative_sign_##S)                                                                                                  \
            VTABLE_ADD_FUNC(mpunct_do_frac_digits_##S)                                                                                                    \
            VTABLE_ADD_FUNC(mpunct_do_pos_format_##S)                                                                                                     \
            VTABLE_ADD_FUNC(mpunct_do_neg_format_##S));
#define TCOS_MONEY_VTABLES(S)                                                                                                                             \
    TCOS_MPUNCT_VTABLE(mpunct_##S, S)                                                                                                                     \
    TCOS_MPUNCT_VTABLE(moneypunct_##S, S)                                                                                                                 \
    TCOS_MPUNCT_VTABLE(moneypunct_intl_##S, S)                                                                                                            \
    __ASM_VTABLE(money_get_##S,                                                                                                                           \
            VTABLE_ADD_FUNC(money_get_vector_dtor_##S)                                                                                                    \
            VTABLE_ADD_FUNC(money_get_do_get_str_##S)                                                                                                     \
            VTABLE_ADD_FUNC(money_get_do_get_ldouble_##S));                                                                                               \
    __ASM_VTABLE(money_put_##S,                                                                                                                           \
            VTABLE_ADD_FUNC(money_put_vector_dtor_##S)                                                                                                    \
            VTABLE_ADD_FUNC(money_put_do_put_str_##S)                                                                                                     \
            VTABLE_ADD_FUNC(money_put_do_put_ldouble_##S));                                                                                               \
    __ASM_VTABLE(messages_##S,                                                                                                                            \
            VTABLE_ADD_FUNC(messages_vector_dtor_##S)                                                                                                     \
            VTABLE_ADD_FUNC(messages_do_open_##S)                                                                                                         \
            VTABLE_ADD_FUNC(messages_do_get_##S)                                                                                                          \
            VTABLE_ADD_FUNC(messages_do_close_##S));

__ASM_BLOCK_BEGIN(tcos_facet_vtables)
    __ASM_VTABLE(money_base, VTABLE_ADD_FUNC(money_base_vector_dtor));
    __ASM_VTABLE(messages_base, VTABLE_ADD_FUNC(messages_base_vector_dtor));
    __ASM_VTABLE(time_base, VTABLE_ADD_FUNC(time_base_vector_dtor));
    TCOS_MONEY_VTABLES(char)
    TCOS_MONEY_VTABLES(wchar)
    TCOS_MONEY_VTABLES(short)
    __ASM_VTABLE(time_get_short,
            VTABLE_ADD_FUNC(time_get_wchar_vector_dtor)
            VTABLE_ADD_FUNC(time_get_wchar_do_date_order)
            VTABLE_ADD_FUNC(time_get_wchar_do_get_time)
            VTABLE_ADD_FUNC(time_get_wchar_do_get_date)
            VTABLE_ADD_FUNC(time_get_wchar_do_get_weekday)
            VTABLE_ADD_FUNC(time_get_wchar_do_get_monthname)
            VTABLE_ADD_FUNC(time_get_wchar_do_get_year));
__ASM_BLOCK_END
#undef TCOS_MONEY_VTABLES
#undef TCOS_MPUNCT_VTABLE

void tcos_init_facets(void *base)
{
    INIT_RTTI(money_base, base);
    INIT_RTTI(messages_base, base);
#define TCOS_MONEY_INIT_RTTI(S)                                                                                                                           \
    INIT_RTTI(mpunct_##S, base);                                                                                                                          \
    INIT_RTTI(moneypunct_##S, base);                                                                                                                      \
    INIT_RTTI(moneypunct_intl_##S, base);                                                                                                                 \
    INIT_RTTI(money_get_##S, base);                                                                                                                       \
    INIT_RTTI(money_put_##S, base);                                                                                                                       \
    INIT_RTTI(messages_##S, base);
    TCOS_MONEY_INIT_RTTI(char)
    TCOS_MONEY_INIT_RTTI(wchar)
    TCOS_MONEY_INIT_RTTI(short)
#undef TCOS_MONEY_INIT_RTTI
    INIT_RTTI(time_get_short, base);
}

/* ---- msvcp80's numpunct<>: the constructors and _Init without msvcp90's isdef argument (Visual C++ 2005's take the locale's data as it is) ------- */

#define TCOS_NUMPUNCT_OLD(S, type, init)                                                                                                                  \
/* ??0?$numpunct@D@std@@QAE@ABV_Locinfo@1@I@Z */                                                                                                          \
type* __thiscall numpunct_##S##_ctor_locinfo_old(type *this, const _Locinfo *locinfo, size_t refs)                                                        \
{                                                                                                                                                         \
    return numpunct_##S##_ctor_locinfo(this, locinfo, refs, FALSE);                                                                                       \
}                                                                                                                                                         \
/* ??0?$numpunct@D@std@@IAE@PBDI@Z */                                                                                                                     \
type* __thiscall numpunct_##S##_ctor_name_old(type *this, const char *name, size_t refs)                                                                  \
{                                                                                                                                                         \
    return numpunct_##S##_ctor_name(this, name, refs, FALSE);                                                                                             \
}                                                                                                                                                         \
/* ?_Init@?$numpunct@D@std@@IAEXABV_Locinfo@2@@Z */                                                                                                       \
void __thiscall numpunct_##S##__Init_old(type *this, const _Locinfo *locinfo)                                                                             \
{                                                                                                                                                         \
    init(this, locinfo, FALSE);                                                                                                                           \
}
TCOS_NUMPUNCT_OLD(char, numpunct_char, numpunct_char__Init)
TCOS_NUMPUNCT_OLD(wchar, numpunct_wchar, numpunct_wchar__Init)
TCOS_NUMPUNCT_OLD(short, numpunct_wchar, numpunct_wchar__Init)
#undef TCOS_NUMPUNCT_OLD
