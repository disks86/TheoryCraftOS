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
/* The exceptions of msvcp90's TR1 (Visual C++ 2008 SP1: std::tr1::bad_function_call, bad_weak_ptr, regex_error and the functions that throw them),
 * std::_Throw (the error report of a library built without exceptions) and the debug and random-number error reports. Included at the end of Wine's
 * exception.c, whose classes these derive from. */

/* ---- std::tr1::bad_function_call: an exception whose what() is "bad function call" ------------------------------------------------------------- */

typedef exception tr1_bad_function_call;
extern const vtable_ptr tr1_bad_function_call_vtable;

static tr1_bad_function_call* tr1_bad_function_call_ctor(tr1_bad_function_call *this)
{
    static const char *name = "bad function call";

    MSVCP_exception_ctor(this, EXCEPTION_NAME(name));
    this->vtable = &tr1_bad_function_call_vtable;
    return this;
}

tr1_bad_function_call* __thiscall tr1_bad_function_call_copy_ctor(tr1_bad_function_call *this, const tr1_bad_function_call *rhs)
{
    exception_copy_ctor(this, rhs);
    this->vtable = &tr1_bad_function_call_vtable;
    return this;
}

DEFINE_RTTI_DATA(tr1_bad_function_call, 0, ".?AVbad_function_call@tr1@std@@", exception_rtti_base_descriptor)
DEFINE_CXX_TYPE(tr1_bad_function_call, MSVCP_exception_dtor, exception_cxx_type_info)

/* ?_Xfunc@tr1@std@@YAXXZ */
void __cdecl DECLSPEC_NORETURN tr1__Xfunc(void)
{
    tr1_bad_function_call e;

    tr1_bad_function_call_ctor(&e);
    _CxxThrowException(&e, &tr1_bad_function_call_exception_type);
}

/* ---- std::tr1::bad_weak_ptr: what() is "tr1::bad_weak_ptr" ---------------------------------------------------------------------------------------- */

typedef exception tr1_bad_weak_ptr;
extern const vtable_ptr tr1_bad_weak_ptr_vtable;

const char* __thiscall tr1_bad_weak_ptr_what(const tr1_bad_weak_ptr *this)
{
    return "tr1::bad_weak_ptr";
}

tr1_bad_weak_ptr* __thiscall tr1_bad_weak_ptr_copy_ctor(tr1_bad_weak_ptr *this, const tr1_bad_weak_ptr *rhs)
{
    exception_copy_ctor(this, rhs);
    this->vtable = &tr1_bad_weak_ptr_vtable;
    return this;
}

DEFINE_RTTI_DATA(tr1_bad_weak_ptr, 0, ".?AVbad_weak_ptr@tr1@std@@", exception_rtti_base_descriptor)
DEFINE_CXX_TYPE(tr1_bad_weak_ptr, MSVCP_exception_dtor, exception_cxx_type_info)

/* ?_Xweak@tr1@std@@YAXXZ */
void __cdecl DECLSPEC_NORETURN tr1__Xweak(void)
{
    tr1_bad_weak_ptr e;

    MSVCP_exception_default_ctor(&e);
    e.vtable = &tr1_bad_weak_ptr_vtable;
    _CxxThrowException(&e, &tr1_bad_weak_ptr_exception_type);
}

/* ---- std::tr1::regex_error: a runtime_error("regular expression error") with the regex_constants::error_type ------------------------------------- */

typedef struct {
    runtime_error base;
    int err;
} tr1_regex_error;
extern const vtable_ptr tr1_regex_error_vtable;

tr1_regex_error* __thiscall tr1_regex_error_copy_ctor(tr1_regex_error *this, const tr1_regex_error *rhs)
{
    runtime_error_copy_ctor(&this->base, &rhs->base);
    this->err = rhs->err;
    this->base.e.vtable = &tr1_regex_error_vtable;
    return this;
}

DEFINE_RTTI_DATA(tr1_regex_error, 0, ".?AVregex_error@tr1@std@@", runtime_error_rtti_base_descriptor, exception_rtti_base_descriptor)
DEFINE_CXX_TYPE(tr1_regex_error, MSVCP_runtime_error_dtor, runtime_error_cxx_type_info, exception_cxx_type_info)

/* ?_Xbad@tr1@std@@YAXW4error_type@regex_constants@12@@Z */
void __cdecl DECLSPEC_NORETURN tr1__Xbad(int err)
{
    static const char *name = "regular expression error";
    tr1_regex_error e;

    MSVCP_runtime_error_ctor(&e.base, EXCEPTION_NAME(name));
    e.base.e.vtable = &tr1_regex_error_vtable;
    e.err = err;
    _CxxThrowException(&e, &tr1_regex_error_exception_type);
}

/* ?_Xoutrange@tr1@std@@YAXXZ: an out_of_range of TR1's containers (array<>::at) */
void __cdecl DECLSPEC_NORETURN tr1__Xoutrange(void)
{
    _Xout_of_range("invalid array<T, N> subscript");
}

/* ---- reports that end the program ----------------------------------------------------------------------------------------------------------------- */

/* ?_Rng_abort@tr1@std@@YAXPBD@Z: a random-number engine or distribution given a wrong parameter */
void __cdecl DECLSPEC_NORETURN tr1__Rng_abort(const char *message)
{
    fputs(message, stderr);
    fputc('\n', stderr);
    abort();
}

/* ?_Throw@std@@YAXABVexception@stdext@@@Z: what a library built without exceptions does in place of a throw: the exception's what() to stderr, and the
 * end of the program */
void __cdecl DECLSPEC_NORETURN std__Throw(const exception *e)
{
    const char *what = CALL_VTBL_FUNC(e, 4, const char*, (const exception*), (e));

    fputs(what ? what : "unknown exception", stderr);
    fputc('\n', stderr);
    abort();
}

/* ?_Debug_message@std@@YAXPBD0@Z: a failed check of the checked iterators (the message and the source file): reported to stderr, and the end of the
 * program */
void __cdecl DECLSPEC_NORETURN std__Debug_message(const char *message, const char *file)
{
    fputs(message, stderr);
    fputs(", file ", stderr);
    fputs(file, stderr);
    fputc('\n', stderr);
    abort();
}

__ASM_BLOCK_BEGIN(tcos_exception_vtables)
    EXCEPTION_VTABLE(tr1_bad_function_call,
            VTABLE_ADD_FUNC(MSVCP_exception_vector_dtor)
            VTABLE_ADD_FUNC(MSVCP_exception_what));
    EXCEPTION_VTABLE(tr1_bad_weak_ptr,
            VTABLE_ADD_FUNC(MSVCP_exception_vector_dtor)
            VTABLE_ADD_FUNC(tr1_bad_weak_ptr_what));
    EXCEPTION_VTABLE(tr1_regex_error,
            VTABLE_ADD_FUNC(MSVCP_runtime_error_vector_dtor)
            VTABLE_ADD_FUNC(MSVCP_runtime_error_what));
__ASM_BLOCK_END

void tcos_init_exception(void *base)
{
    INIT_RTTI(tr1_bad_function_call, base);
    INIT_RTTI(tr1_bad_weak_ptr, base);
    INIT_RTTI(tr1_regex_error, base);
    INIT_CXX_TYPE(tr1_bad_function_call, base);
    INIT_CXX_TYPE(tr1_bad_weak_ptr, base);
    INIT_CXX_TYPE(tr1_regex_error, base);
}
