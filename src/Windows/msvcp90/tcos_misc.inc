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
/* Functions of msvcp80/msvcp90 that Wine's sources have no code for (included at the end of math.c): Dinkumware's run-time support (_Atexit, the _Mtx
 * locks, _Once, _Xfsopen), the _Ctraits<> functions, the floating-point helpers (_Dnorm, _Poly, _Dunscale, _Dtentox and the string conversions of
 * msvcp80) and TR1's multi-word arithmetic of the random-number engines (_MP_*). The functions are those of the Dinkumware library the real DLLs are
 * built from; the codes returned are its classes of a number: 0 zero, -1 finite (_FINITE), 1 infinite (_INFCODE), 2 not a number (_NANCODE), as
 * _Dtest gives them. */

#include <ctype.h>
#include <float.h>
#include <locale.h>

/* ---- _Atexit: functions to call when the library ends (at most ten, last registered first called) ---------------------------------------------- */

#define TCOS_ATEXIT_MAX 10
static void (__cdecl *tcos_atexit_funcs[TCOS_ATEXIT_MAX])(void);
static int tcos_atexit_next = TCOS_ATEXIT_MAX;

/* ?_Atexit@@YAXP6AXXZ@Z: Dinkumware aborts when the table is full, since the function would otherwise never be called */
void __cdecl _Atexit(void (__cdecl *func)(void))
{
    if(!tcos_atexit_next)
        abort();
    tcos_atexit_funcs[--tcos_atexit_next] = func;
}

/* DLL_PROCESS_DETACH (msvcp_main.c) */
void tcos_run_atexit(void)
{
    while(tcos_atexit_next < TCOS_ATEXIT_MAX) {
        void (__cdecl *func)(void) = tcos_atexit_funcs[tcos_atexit_next++];
        if(func) func();
    }
}

/* ---- _Mtx*: Dinkumware's recursive locks, critical sections ------------------------------------------------------------------------------------- */

void __cdecl _Mtxinit(CRITICAL_SECTION *mtx) { InitializeCriticalSection(mtx); }
void __cdecl _Mtxdst(CRITICAL_SECTION *mtx) { DeleteCriticalSection(mtx); }
void __cdecl _Mtxlock(CRITICAL_SECTION *mtx) { EnterCriticalSection(mtx); }
void __cdecl _Mtxunlock(CRITICAL_SECTION *mtx) { LeaveCriticalSection(mtx); }

/* _Once: func once for the flag (0 not called, 1 being called, 2 called); a second caller waits until the first one's call has returned */
void __cdecl _Once(LONG *flag, void (__cdecl *func)(void))
{
    LONG old;

    if(*flag == 2)
        return;
    old = InterlockedExchange(flag, 1);
    if(old == 0) {
        func();
        InterlockedExchange(flag, 2);
    } else if(old == 2) {
        InterlockedExchange(flag, 2);      /* (it had been called: 2 again) */
    } else {
        while(*(volatile LONG*)flag != 2)
            Sleep(1);
    }
}

/* ?_Xfsopen@std@@YAPAU_iobuf@@PB_W0H@Z: a file stream's file opened by name: mode is the index of the fopen mode of the open mode (basic_filebuf::open) */
FILE* __cdecl std__Xfsopen(const wchar_t *name, int mode, int prot)
{
    static const wchar_t * const modes[] = { L"r", L"w", L"w", L"a", L"rb", L"wb", L"wb", L"ab", L"r+", L"w+", L"a+", L"r+b", L"w+b", L"a+b" };

    if((unsigned int)mode >= ARRAY_SIZE(modes)) {
        *_errno() = EINVAL;
        return NULL;
    }
    return _wfsopen(name, modes[mode], prot);
}

/* ---- _Ctraits<float, double, long double>: _Exp (y * e^x * 2^scale), _Infv and _Nanv ------------------------------------------------------------ */

short __cdecl _Ctraits_float__Exp(float *x, float y, short scale) { return _FExp(x, y, scale); }
short __cdecl _Ctraits_double__Exp(double *x, double y, short scale) { return _Exp(x, y, scale); }
float __cdecl _Ctraits_float__Infv(float x) { return INFINITY; }
double __cdecl _Ctraits_double__Infv(double x) { return INFINITY; }
float __cdecl _Ctraits_float__Nanv(float x) { return NAN; }
double __cdecl _Ctraits_double__Nanv(double x) { return NAN; }

/* _LExp(long double *x, long double y, long scale): long double is double */
short __cdecl _LExp(double *x, double y, int scale) { return _Exp(x, y, scale); }

/* _Poly and _LPoly: the polynomial tab[0] x^n + tab[1] x^(n-1) + ... + tab[n] (Horner) */
double __cdecl _Poly(double x, const double *tab, int n)
{
    double y = *tab;

    while(0 <= --n)
        y = y * x + *++tab;
    return y;
}

double __cdecl _LPoly(double x, const double *tab, int n) { return _Poly(x, tab, n); }

/* ---- the representation of a double (as four little-endian 16-bit words) and a float (two) ------------------------------------------------------- */

enum { D0 = 3, D1 = 2, D2 = 1, D3 = 0, DOFF = 4, DFRAC = 0x000f, DMASK = 0x7ff0, DMAX = 0x7ff, DBIAS = 0x3fe, DSIGN = 0x8000 };
enum { F0 = 1, F1 = 0, FOFF = 7, FFRAC = 0x007f, FMASK = 0x7f80, FMAX = 0xff, FBIAS = 0x7e, FSIGN = 0x8000 };
enum { CODE_FINITE = -1, CODE_INF = 1, CODE_NAN = 2 };

/* _Dnorm: a denormal (or zero) fraction in sh shifted until its leading 1 is the hidden bit; the exponent correction (1 for no shift) is returned */
short __cdecl _Dnorm(unsigned short *sh)
{
    unsigned short sign = sh[D0] & DSIGN;
    short xchar = 1;

    if((sh[D0] &= DFRAC) != 0 || sh[D1] || sh[D2] || sh[D3]) {
        for(; sh[D0] == 0; xchar -= 16) {
            sh[D0] = sh[D1];
            sh[D1] = sh[D2];
            sh[D2] = sh[D3];
            sh[D3] = 0;
        }
        for(; sh[D0] < 1 << DOFF; --xchar) {
            sh[D0] = (unsigned short)(sh[D0] << 1 | sh[D1] >> 15);
            sh[D1] = (unsigned short)(sh[D1] << 1 | sh[D2] >> 15);
            sh[D2] = (unsigned short)(sh[D2] << 1 | sh[D3] >> 15);
            sh[D3] = (unsigned short)(sh[D3] << 1);
        }
        for(; 1 << (DOFF + 1) <= sh[D0]; ++xchar) {
            sh[D3] = (unsigned short)(sh[D3] >> 1 | sh[D2] << 15);
            sh[D2] = (unsigned short)(sh[D2] >> 1 | sh[D1] << 15);
            sh[D1] = (unsigned short)(sh[D1] >> 1 | sh[D0] << 15);
            sh[D0] >>= 1;
        }
        sh[D0] &= DFRAC;
    }
    sh[D0] |= sign;
    return xchar;
}

/* _FDnorm: _Dnorm of a float */
short __cdecl _FDnorm(unsigned short *sh)
{
    unsigned short sign = sh[F0] & FSIGN;
    short xchar = 1;

    if((sh[F0] &= FFRAC) != 0 || sh[F1]) {
        if(sh[F0] == 0) {
            sh[F0] = sh[F1];
            sh[F1] = 0;
            xchar -= 16;
        }
        for(; sh[F0] < 1 << FOFF; --xchar) {
            sh[F0] = (unsigned short)(sh[F0] << 1 | sh[F1] >> 15);
            sh[F1] = (unsigned short)(sh[F1] << 1);
        }
        for(; 1 << (FOFF + 1) <= sh[F0]; ++xchar) {
            sh[F1] = (unsigned short)(sh[F1] >> 1 | sh[F0] << 15);
            sh[F0] >>= 1;
        }
        sh[F0] &= FFRAC;
    }
    sh[F0] |= sign;
    return xchar;
}

/* _Dunscale (msvcp80): *x split into a fraction of 1/2 <= |f| < 1 (left in *x) and the power of two (*exp); the class of the number is returned */
short __cdecl _Dunscale(short *exp, double *x)
{
    unsigned short sh[4];
    short xchar;

    memcpy(sh, x, sizeof(sh));
    xchar = (short)((sh[D0] & DMASK) >> DOFF);
    if(xchar == DMAX) {
        *exp = 0;
        return (sh[D0] & DFRAC) || sh[D1] || sh[D2] || sh[D3] ? CODE_NAN : CODE_INF;
    }
    if(0 < xchar || (xchar = _Dnorm(sh)) <= 0) {
        sh[D0] = (unsigned short)((sh[D0] & ~DMASK) | DBIAS << DOFF);
        *exp = (short)(xchar - DBIAS);
        memcpy(x, sh, sizeof(sh));
        return CODE_FINITE;
    }
    *exp = 0;
    return 0;
}

short __cdecl _FDunscale(short *exp, float *x)
{
    unsigned short sh[2];
    short xchar;

    memcpy(sh, x, sizeof(sh));
    xchar = (short)((sh[F0] & FMASK) >> FOFF);
    if(xchar == FMAX) {
        *exp = 0;
        return (sh[F0] & FFRAC) || sh[F1] ? CODE_NAN : CODE_INF;
    }
    if(0 < xchar || (xchar = _FDnorm(sh)) <= 0) {
        sh[F0] = (unsigned short)((sh[F0] & ~FMASK) | FBIAS << FOFF);
        *exp = (short)(xchar - FBIAS);
        memcpy(x, sh, sizeof(sh));
        return CODE_FINITE;
    }
    *exp = 0;
    return 0;
}

short __cdecl _LDunscale(short *exp, double *x) { return _Dunscale(exp, x); }

/* _Dtentox (msvcp80): *x times ten to the n; ERANGE on overflow or underflow; the class of the result is returned */
short __cdecl _Dtentox(double *x, long n)
{
    double value = *x;
    short code;

    /* by powers of 1e22 (exact in a double) and the rest, so that the result overflows or underflows only if it really does */
    while(n > 0 && value != 0 && fabs(value) <= DBL_MAX) {
        int step = n > 22 ? 22 : (int)n;
        value *= pow(10.0, step);
        n -= step;
    }
    while(n < 0 && value != 0 && fabs(value) <= DBL_MAX) {
        int step = n < -22 ? 22 : (int)-n;
        value /= pow(10.0, step);
        n += step;
    }
    code = _Dtest(&value);
    if((code == CODE_INF && fabs(*x) <= DBL_MAX) || (code == 0 && *x != 0))
        *_errno() = ERANGE;
    *x = value;
    return code;
}

short __cdecl _FDtentox(float *x, long n)
{
    double value = *x;
    short code = _Dtentox(&value, n);

    if(code == CODE_FINITE && (fabs(value) > FLT_MAX || (value != 0 && fabs(value) < FLT_MIN * FLT_EPSILON))) {
        *_errno() = ERANGE;      /* (finite as a double, not as a float) */
    }
    *x = (float)value;
    return _FDtest(x);
}

short __cdecl _LDtentox(double *x, long n) { return _Dtentox(x, n); }

/* ---- msvcp80's parts of the string conversions (_Stodx, _Stofx and _Stoldx are Wine's, locale.c): _Stopfx (the prefix), _Stoflt and _Stoxflt (the
 * digits) ---------------------------------------------------------------------------------------------------------------------------------------- */

enum { FL_ERR = 0, FL_HEX = 1, FL_DEC = 2, FL_INF = 3, FL_NAN = 4, FL_NEG = 8 };
#define TCOS_NDIG 8      /* decimal digits in a word of _Stoflt's result */
#define TCOS_XDIG 7      /* hexadecimal digits in a word of _Stoxflt's */
#define TCOS_MAX_SIG 36

static bool tcos_match_word(const char **ps, const char *word)
{
    const char *s = *ps;

    for(; *word; s++, word++) {
        if(tolower((unsigned char)*s) != *word)
            return FALSE;
    }
    *ps = s;
    return TRUE;
}

/* _Stopfx: white space, sign and the kind of number at *ps: FL_DEC, FL_HEX (after "0x"), FL_INF ("inf" or "infinity"), FL_NAN ("nan" or "nan(...)"),
 * with FL_NEG for a '-'; *ps is left at the digits. FL_ERR (and *endptr = the start) for an "i" or "n" that is not one of those. */
int __cdecl _Stopfx(const char **ps, char **endptr)
{
    const char *s = *ps;
    int code = 0;

    while(isspace((unsigned char)*s))
        s++;
    if(*s == '-') {
        code = FL_NEG;
        s++;
    } else if(*s == '+') {
        s++;
    }
    if(*s == 'n' || *s == 'N') {
        if(!tcos_match_word(&s, "nan")) {
            if(endptr) *endptr = (char*)*ps;
            return FL_ERR;
        }
        if(*s == '(') {
            const char *q = s + 1;

            while(isalnum((unsigned char)*q) || *q == '_')
                q++;
            if(*q == ')')
                s = q + 1;
        }
        code |= FL_NAN;
    } else if(*s == 'i' || *s == 'I') {
        if(!tcos_match_word(&s, "inf")) {
            if(endptr) *endptr = (char*)*ps;
            return FL_ERR;
        }
        tcos_match_word(&s, "inity");
        code |= FL_INF;
    } else if(*s == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
        code |= FL_HEX;
    } else {
        code |= FL_DEC;
    }
    *ps = s;
    if(endptr && (code & ~FL_NEG) != FL_DEC && (code & ~FL_NEG) != FL_HEX)
        *endptr = (char*)s;
    return code;
}

/* _Stoflt: the decimal digits at s as words of TCOS_NDIG digits (lo[1..], most significant first) and the power of ten of the last digit (lo[0]), at most
 * maxsig words; the number of words is returned (0 when there is no number: *endptr = s0) */
int __cdecl _Stoflt(const char *s0, const char *s, char **endptr, long *lo, int maxsig)
{
    char buf[TCOS_MAX_SIG + 1];
    char dp = localeconv()->decimal_point[0];
    int nsig = 0, seen = 0, word = 0;

    maxsig *= TCOS_NDIG;
    if(maxsig > TCOS_MAX_SIG)
        maxsig = TCOS_MAX_SIG;
    lo[0] = 0;
    lo[1] = 0;
    for(; *s == '0'; s++)
        seen = 1;
    for(; isdigit((unsigned char)*s); s++, seen = 1) {
        if(nsig <= maxsig)
            buf[nsig++] = (char)(*s - '0');
        else
            lo[0]++;
    }
    if(*s == dp)
        s++;
    if(nsig == 0) {
        for(; *s == '0'; s++, seen = 1)
            lo[0]--;
    }
    for(; isdigit((unsigned char)*s); s++, seen = 1) {
        if(nsig <= maxsig) {
            buf[nsig++] = (char)(*s - '0');
            lo[0]--;
        }
    }
    if(maxsig < nsig) {
        /* the digit past the last one rounds it */
        if(buf[maxsig] >= 5)
            buf[maxsig - 1]++;
        nsig = maxsig;
        lo[0]++;
    }
    for(; 0 < nsig && buf[nsig - 1] == 0; nsig--)
        lo[0]++;
    if(nsig == 0)
        buf[nsig++] = 0;
    if(seen) {
        int bufidx = 0, wordidx = TCOS_NDIG - nsig % TCOS_NDIG;

        word = wordidx % TCOS_NDIG == 0 ? 0 : 1;
        for(; bufidx < nsig; wordidx++, bufidx++) {
            if(wordidx % TCOS_NDIG == 0)
                lo[++word] = buf[bufidx];
            else
                lo[word] = lo[word] * 10 + buf[bufidx];
        }
        if(*s == 'e' || *s == 'E') {
            const char *ssav = s;
            char esign = (*++s == '+' || *s == '-') ? *s++ : '+';
            int eseen = 0;
            long lexp = 0;

            for(; isdigit((unsigned char)*s); s++, eseen = 1) {
                if(lexp < 100000000)
                    lexp = lexp * 10 + (*s - '0');
            }
            if(esign == '-')
                lexp = -lexp;
            lo[0] += lexp;
            if(!eseen)
                s = ssav;
        }
    }
    if(!seen)
        word = 0;
    if(endptr)
        *endptr = (char*)(seen ? s : s0);
    return word;
}

static int tcos_xdigit(char c)
{
    if(c >= '0' && c <= '9') return c - '0';
    if(c >= 'a' && c <= 'f') return c - 'a' + 10;
    if(c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* _Stoxflt: _Stoflt for the hexadecimal digits after "0x": words of TCOS_XDIG digits, lo[0] the power of two of the last digit ('p' exponent) */
int __cdecl _Stoxflt(const char *s0, const char *s, char **endptr, long *lo, int maxsig)
{
    char buf[TCOS_MAX_SIG + 1];
    char dp = localeconv()->decimal_point[0];
    int nsig = 0, seen = 0, word = 0, d;

    maxsig *= TCOS_XDIG;
    if(maxsig > TCOS_MAX_SIG)
        maxsig = TCOS_MAX_SIG;
    lo[0] = 0;
    lo[1] = 0;
    for(; *s == '0'; s++)
        seen = 1;
    for(; (d = tcos_xdigit(*s)) >= 0; s++, seen = 1) {
        if(nsig <= maxsig)
            buf[nsig++] = (char)d;
        else
            lo[0] += 4;
    }
    if(*s == dp)
        s++;
    if(nsig == 0) {
        for(; *s == '0'; s++, seen = 1)
            lo[0] -= 4;
    }
    for(; (d = tcos_xdigit(*s)) >= 0; s++, seen = 1) {
        if(nsig <= maxsig) {
            buf[nsig++] = (char)d;
            lo[0] -= 4;
        }
    }
    if(maxsig < nsig) {
        if(buf[maxsig] >= 8)
            buf[maxsig - 1]++;
        nsig = maxsig;
        lo[0] += 4;
    }
    for(; 0 < nsig && buf[nsig - 1] == 0; nsig--)
        lo[0] += 4;
    if(nsig == 0)
        buf[nsig++] = 0;
    if(seen) {
        int bufidx = 0, wordidx = TCOS_XDIG - nsig % TCOS_XDIG;

        word = wordidx % TCOS_XDIG == 0 ? 0 : 1;
        for(; bufidx < nsig; wordidx++, bufidx++) {
            if(wordidx % TCOS_XDIG == 0)
                lo[++word] = buf[bufidx];
            else
                lo[word] = lo[word] * 16 + buf[bufidx];
        }
        if(*s == 'p' || *s == 'P') {
            const char *ssav = s;
            char esign = (*++s == '+' || *s == '-') ? *s++ : '+';
            int eseen = 0;
            long lexp = 0;

            for(; isdigit((unsigned char)*s); s++, eseen = 1) {
                if(lexp < 100000000)
                    lexp = lexp * 10 + (*s - '0');
            }
            if(esign == '-')
                lexp = -lexp;
            lo[0] += lexp;
            if(!eseen)
                s = ssav;
        }
    }
    if(!seen)
        word = 0;
    if(endptr)
        *endptr = (char*)(seen ? s : s0);
    return word;
}

/* ---- tr1 random-number engines: unsigned numbers of _MP_len 32-bit digits (each in an unsigned long long), least significant first -------------- */

#define TCOS_MP_LEN 5
#define TCOS_MP_MASK 0xffffffffull

/* ?_MP_Get@tr1@std@@YA_KQA_K@Z: the low 64 bits */
ULONGLONG __cdecl tr1__MP_Get(ULONGLONG *u)
{
    return (u[1] << 32) + u[0];
}

/* ?_MP_Add@tr1@std@@YAXQA_K_K@Z: u += v */
void __cdecl tr1__MP_Add(ULONGLONG *u, ULONGLONG v)
{
    int i;

    for(i = 0; i < TCOS_MP_LEN; i++) {
        v += u[i];
        u[i] = v & TCOS_MP_MASK;
        v >>= 32;
    }
}

/* ?_MP_Mul@tr1@std@@YAXQA_K_K1@Z: w = u * v (Knuth's algorithm M on two digits each) */
void __cdecl tr1__MP_Mul(ULONGLONG *w, ULONGLONG u0, ULONGLONG v0)
{
    ULONGLONG u[2] = { u0 & TCOS_MP_MASK, u0 >> 32 }, v[2] = { v0 & TCOS_MP_MASK, v0 >> 32 };
    int i, j;

    for(i = 0; i < TCOS_MP_LEN; i++)
        w[i] = 0;
    for(j = 0; j < 2; j++) {
        ULONGLONG k = 0;

        for(i = 0; i < 2; i++) {
            ULONGLONG t = u[i] * v[j] + w[i + j] + k;      /* (< 2^64: (2^32-1)^2 + 2 (2^32-1)) */
            w[i + j] = t & TCOS_MP_MASK;
            k = t >> 32;
        }
        w[j + 2] = k;
    }
}

/* ?_MP_Rem@tr1@std@@YAXQA_K_K@Z: u = u mod v (bit by bit from the top, so that no step needs more than 64 bits) */
void __cdecl tr1__MP_Rem(ULONGLONG *u, ULONGLONG v)
{
    ULONGLONG r = 0;
    int i, bit;

    if(!v)
        return;      /* (an engine never has a modulus of 0) */
    for(i = TCOS_MP_LEN - 1; i >= 0; i--) {
        for(bit = 31; bit >= 0; bit--) {
            bool carry = r >> 63;

            r = r << 1 | ((u[i] >> bit) & 1);
            if(carry || r >= v)
                r -= v;
        }
    }
    u[0] = r & TCOS_MP_MASK;
    u[1] = r >> 32;
    for(i = 2; i < TCOS_MP_LEN; i++)
        u[i] = 0;
}

/* ---- constants of <complex> and of Dinkumware's math that the DLL exports ---------------------------------------------------------------------------- */

/* the static constants of log(complex<>): ln 2 as a high part exact in few bits (_Cm) and the rest (_Cl) */
const float tcos_complex_log_Cm_float = 22713.0f / 32768.0f;
const float tcos_complex_log_Cl_float = 1.4286068203094172321214581765680755e-6f;
const double tcos_complex_log_Cm_double = 22713.0 / 32768.0;
const double tcos_complex_log_Cl_double = 1.4286068203094172321214581765680755e-6;
/* the static constants of _Fabs(complex<>): the square root of 2, and 1 + sqrt(2) as a high and a low part */
const float tcos_complex_fabs_Root2_float = 1.4142135623730950488016887242096981f;
const float tcos_complex_fabs_Oneplusroot2high_float = 10125945.0f / 4194304.0f;
const float tcos_complex_fabs_Oneplusroot2low_float = 1.4341252375973918872420969807856967e-8f;
const double tcos_complex_fabs_Root2_double = 1.4142135623730950488016887242096981;
const double tcos_complex_fabs_Oneplusroot2high_double = 10125945.0 / 4194304.0;
const double tcos_complex_fabs_Oneplusroot2low_double = 1.4341252375973918872420969807856967e-8;
/* _Rteps (the square root of the precision: 2^-27 for double and long double, 2^-12 for float) and _Xbig (its inverse times a half: 2^25, 2^10) */
const double tcos__Rteps = 0x1p-27;
const float tcos__FRteps = 0x1p-12f;
const double tcos__LRteps = 0x1p-27;
const double tcos__Xbig = 0x1p25;
const float tcos__FXbig = 0x1p10f;
const double tcos__LXbig = 0x1p25;
