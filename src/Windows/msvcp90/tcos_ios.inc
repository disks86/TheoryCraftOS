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
/* Stream functions of msvcp80/msvcp90 that Wine's ios.c has no code for (included at its end): operator>> and operator<< of complex<float/double/long
 * double> on wchar_t and unsigned short streams (as Wine has them for char: "(real,imag)", "(real)" or "real"), and msvcp80's
 * basic_ostream(_Uninitialized). */

typedef double ldouble;      /* (long double is double in Visual C++) */

#define TCOS_COMPLEX_READ(S, istream, type, ftype, read)                                                                                                  \
istream* __cdecl basic_istream_##S##_read_complex_##type(istream *this, complex_##ftype *v)                                                               \
{                                                                                                                                                         \
    basic_ios_wchar *base = basic_istream_wchar_get_basic_ios(this);                                                                                      \
    type r, i;                                                                                                                                            \
                                                                                                                                                          \
    ws_basic_istream_wchar(this);                                                                                                                         \
    if(basic_istream_wchar_peek(this) == '(') {                                                                                                           \
        unsigned short c;                                                                                                                                 \
                                                                                                                                                          \
        basic_istream_wchar_get(this);                                                                                                                    \
        read(this, &r);                                                                                                                                   \
        if(ios_base_fail(&base->base))                                                                                                                    \
            return this;                                                                                                                                  \
        ws_basic_istream_wchar(this);                                                                                                                     \
        c = basic_istream_wchar_peek(this);                                                                                                               \
        if(c == ',') {                                                                                                                                    \
            basic_istream_wchar_get(this);                                                                                                                \
            read(this, &i);                                                                                                                               \
            if(ios_base_fail(&base->base))                                                                                                                \
                return this;                                                                                                                              \
            ws_basic_istream_wchar(this);                                                                                                                 \
            if(basic_istream_wchar_peek(this) != ')') {                                                                                                   \
                basic_ios_wchar_setstate(base, IOSTATE_failbit);                                                                                          \
                return this;                                                                                                                              \
            }                                                                                                                                             \
            basic_istream_wchar_get(this);                                                                                                                \
            v->real = r;                                                                                                                                  \
            v->imag = i;                                                                                                                                  \
        } else if(c == ')') {                                                                                                                             \
            basic_istream_wchar_get(this);                                                                                                                \
            v->real = r;                                                                                                                                  \
            v->imag = 0;                                                                                                                                  \
        } else {                                                                                                                                          \
            basic_ios_wchar_setstate(base, IOSTATE_failbit);                                                                                              \
            return this;                                                                                                                                  \
        }                                                                                                                                                 \
    } else {                                                                                                                                              \
        read(this, &r);                                                                                                                                   \
        if(ios_base_fail(&base->base))                                                                                                                    \
            return this;                                                                                                                                  \
        v->real = r;                                                                                                                                      \
        v->imag = 0;                                                                                                                                      \
    }                                                                                                                                                     \
    return this;                                                                                                                                          \
}

/* ??$?5M_WU?$char_traits@_W@std@@@std@@YAAAV?$basic_istream@_WU?$char_traits@_W@std@@@0@AAV10@AAV?$complex@M@0@@Z and the G, N and O ones */
TCOS_COMPLEX_READ(wchar, basic_istream_wchar, float, float, basic_istream_wchar_read_float)
TCOS_COMPLEX_READ(wchar, basic_istream_wchar, double, double, basic_istream_wchar_read_double)
TCOS_COMPLEX_READ(wchar, basic_istream_wchar, ldouble, double, basic_istream_wchar_read_ldouble)
#undef TCOS_COMPLEX_READ

/* operator<<: the number written to a string stream with the stream's locale, precision and flags, then the string to the stream; unsigned short's
 * streams use a string stream of unsigned short, whose facets are the locale's unsigned short facets */
#define TCOS_COMPLEX_PRINT(S, ctor, type, ftype, print)                                                                                                   \
basic_ostream_wchar* __cdecl basic_ostream_##S##_print_complex_##type(basic_ostream_wchar *ostr, const complex_##ftype *val)                              \
{                                                                                                                                                         \
    struct {                                                                                                                                              \
        basic_ostringstream_wchar obj;                                                                                                                    \
        basic_ios_wchar vbase;                                                                                                                            \
    } oss;                                                                                                                                                \
    ios_base *ostringstream_ios_base, *ostream_ios_base;                                                                                                  \
    locale loc;                                                                                                                                           \
    basic_string_wchar str;                                                                                                                               \
                                                                                                                                                          \
    ctor(&oss.obj, 0, TRUE);                                                                                                                             \
    ostringstream_ios_base = &oss.vbase.base;                                                                                                             \
    ostream_ios_base = &basic_ostream_wchar_get_basic_ios(ostr)->base;                                                                                    \
    ios_base_imbue(ostringstream_ios_base, &loc, IOS_LOCALE(ostream_ios_base));                                                                           \
    locale_dtor(&loc);                                                                                                                                    \
    ios_base_precision_set(ostringstream_ios_base, ios_base_precision_get(ostream_ios_base));                                                             \
    ios_base_flags_set(ostringstream_ios_base, ios_base_flags_get(ostream_ios_base));                                                                     \
                                                                                                                                                          \
    basic_ostream_wchar_print_ch(&oss.obj.base, '(');                                                                                                     \
    print(&oss.obj.base, val->real);                                                                                                                      \
    basic_ostream_wchar_print_ch(&oss.obj.base, ',');                                                                                                     \
    print(&oss.obj.base, val->imag);                                                                                                                      \
    basic_ostream_wchar_print_ch(&oss.obj.base, ')');                                                                                                     \
                                                                                                                                                          \
    basic_ostringstream_wchar_str_get(&oss.obj, &str);                                                                                                    \
    basic_ostringstream_wchar_dtor(&oss.vbase);                                                                                                           \
    basic_ostream_wchar_print_bstr(ostr, &str);                                                                                                           \
    MSVCP_basic_string_wchar_dtor(&str);                                                                                                                  \
    return ostr;                                                                                                                                          \
}
TCOS_COMPLEX_PRINT(wchar, basic_ostringstream_wchar_ctor_mode, float, float, basic_ostream_wchar_print_float)
TCOS_COMPLEX_PRINT(wchar, basic_ostringstream_wchar_ctor_mode, double, double, basic_ostream_wchar_print_double)
TCOS_COMPLEX_PRINT(wchar, basic_ostringstream_wchar_ctor_mode, ldouble, double, basic_ostream_wchar_print_ldouble)
TCOS_COMPLEX_PRINT(short, basic_ostringstream_short_ctor_mode, float, float, basic_ostream_wchar_print_float)
TCOS_COMPLEX_PRINT(short, basic_ostringstream_short_ctor_mode, double, double, basic_ostream_wchar_print_double)
TCOS_COMPLEX_PRINT(short, basic_ostringstream_short_ctor_mode, ldouble, double, basic_ostream_wchar_print_ldouble)
#undef TCOS_COMPLEX_PRINT

/* msvcp80's basic_ostream(_Uninitialized): Visual C++ 2005's always adds the stream to the standard ones (ios_base::_Addstd), as msvcp90's does with
 * _Addit true; the last argument is the hidden flag of a constructor of a class with a virtual base (construct basic_ios) */
basic_ostream_char* __thiscall basic_ostream_char_ctor_uninitialized_old(basic_ostream_char *this, int uninitialized, bool virt_init)
{
    return basic_ostream_char_ctor_uninitialized(this, uninitialized, TRUE, virt_init);
}

basic_ostream_wchar* __thiscall basic_ostream_wchar_ctor_uninitialized_old(basic_ostream_wchar *this, int uninitialized, bool virt_init)
{
    return basic_ostream_wchar_ctor_uninitialized(this, uninitialized, TRUE, virt_init);
}

basic_ostream_wchar* __thiscall basic_ostream_short_ctor_uninitialized_old(basic_ostream_wchar *this, int uninitialized, bool virt_init)
{
    return basic_ostream_short_ctor_uninitialized(this, uninitialized, TRUE, virt_init);
}

/* ---- _UShinit: the initialiser of the standard streams of unsigned short (ucin, ucout, ucerr, uclog), as _Winit is of wchar_t's ------------------- */

/* ?_Init_cnt@_UShinit@std@@0HA */
int _UShinit__Init_cnt = -1;

/* ??0_UShinit@std@@QAE@XZ */
void* __thiscall _UShinit_ctor(void *this)
{
    if(_UShinit__Init_cnt < 0)
        _UShinit__Init_cnt = 1;
    else
        _UShinit__Init_cnt++;
    return this;
}

/* ??1_UShinit@std@@QAE@XZ: the last one flushes the output streams */
void __thiscall _UShinit_dtor(void *this)
{
    _UShinit__Init_cnt--;
    if(!_UShinit__Init_cnt) {
        basic_ostream_wchar_flush(&ucout.obj);
        basic_ostream_wchar_flush(&ucerr.obj);
        basic_ostream_wchar_flush(&uclog.obj);
    }
}

/* operator= of the classes of no data members (_UShinit, char_traits<>, _Allocator_base<>, _Container_base_secure, _Init_locks, _String_base, _Iosb<int>,
 * _Locbase<int>): there is nothing to copy */
void* __thiscall tcos_empty_class_assign(void *this, const void *rhs)
{
    return this;
}
