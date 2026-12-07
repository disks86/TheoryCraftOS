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
/* The C++ support of msvcr90.dll / msvcr80.dll that Wine's msvcrt lists as "@ stub", after Microsoft's CRT of Visual C++ 2005/2008 (typinfo.cpp,
 * hooks.cpp, handler.cpp, validate.cpp, undname.cxx and the C++ exception handling of frame.cpp), on Wine's structures (cxx.h, cppexcept.h):
 *  - type_info::_Name_base / _Name_base_internal: the undecorated name of a type, made once and kept in the type_info; the block is linked into the
 *    caller's __type_info_node list, which __clean_type_info_names_internal walks when the module goes away. _Type_info_dtor / _Type_info_dtor_internal /
 *    _type_info_dtor_internal_method free it (and its node in the list of this DLL).
 *  - set_terminate(int), set_unexpected(int), _set_se_translator(int), _set_new_handler(int): the overloads that let set_terminate(0) and friends compile;
 *    0 removes the handler and returns the old one. Microsoft's release CRT only asserts in its debug build on another value, and changes nothing then.
 *  - _inconsistency: the C++ exception handling found its data damaged: terminate().
 *  - _ValidateRead / _ValidateWrite / _ValidateExecute: whether the memory can be read, written or executed (IsBadReadPtr / IsBadWritePtr / IsBadCodePtr).
 *  - __TypeMatch, __BuildCatchObjectHelper, __BuildCatchObject, __FrameUnwindFilter and the __CxxCallUnwind*Dtor functions: the pieces of the C++
 *    exception handler that the code of C++/CLI (mixed-mode) modules calls itself: whether a catch block takes a thrown type, the copy of the thrown
 *    object into the catch block's frame, and the destructor calls of an unwind, during which another C++ exception ends the program.
 *  - _NLG_Dispatch2, _NLG_Return, _NLG_Return2 (__NLG_Dispatch2, __NLG_Return2 on x64): in Microsoft's CRT these are code labels inside its non-local
 *    goto notification (_NLG_Notify) and its unwind helpers, exported so that a debugger can put breakpoints on them; they are not functions with a
 *    calling contract. Here they are a single return instruction each, so that a breakpoint on them is valid and a call returns at once. This CRT's
 *    unwinding (Wine's) does not go through them, so such a breakpoint does not stop at a catch block or __finally as it does with Microsoft's CRT. */

#include <stdarg.h>
#include <stdlib.h>
#include "windef.h"
#include "winternl.h"
#include "winbase.h"
#include "wine/exception.h"
#include "wine/debug.h"
#include "wine/asm.h"
#include "msvcrt.h"
#include "mtdll.h"
#include "cppexcept.h"

#define UNDNAME_32_BIT_DECODE 0x0800      /* (imagehlp.h) */
#define UNDNAME_NO_ARGUMENTS  0x2000

typedef int (__cdecl *tcos_new_handler_func)(size_t);
tcos_new_handler_func CDECL _set_new_handler(tcos_new_handler_func func);
terminate_function CDECL set_terminate(terminate_function func);
unexpected_function CDECL set_unexpected(unexpected_function func);
_se_translator_function CDECL _set_se_translator(_se_translator_function func);

/* ---- type_info -------------------------------------------------------------------------------------------------------------------------------------- */

struct __type_info_node
{
    void *memPtr;
    struct __type_info_node *next;
};

/* the names this DLL's own type_info::name made (Microsoft's __type_info_root_node of the DLL); _Type_info_dtor takes a freed name out of it */
static struct __type_info_node tcos_type_info_root;

static const char *tcos_type_info_name(type_info *ti, struct __type_info_node *root)
{
    if (!ti->name)
    {
        /* (the mangled name starts with '.', which is not part of the name: as Wine's type_info_name) */
        char *name = __unDName(0, ti->mangled + 1, 0, malloc, free, UNDNAME_NO_ARGUMENTS | UNDNAME_32_BIT_DECODE);
        struct __type_info_node *node;
        size_t len;

        if (!name) return NULL;
        len = strlen(name);
        while (len && name[len - 1] == ' ') name[--len] = 0;      /* (the undecorated name may end in blanks) */

        node = malloc(sizeof(*node));
        if (!node)
        {
            free(name);
            return NULL;
        }
        _lock(_TYPEINFO_LOCK);
        if (!ti->name)
        {
            ti->name = name;
            if (root)
            {
                node->memPtr = name;
                node->next = root->next;
                root->next = node;
            }
            else
                free(node);
        }
        else
        {
            /* another thread made the name in the meantime */
            free(node);
            free(name);
        }
        _unlock(_TYPEINFO_LOCK);
    }
    return ti->name;
}

static void tcos_type_info_dtor(type_info *ti)
{
    struct __type_info_node *prev, *node;

    _lock(_TYPEINFO_LOCK);
    if (ti->name)
    {
        for (prev = &tcos_type_info_root, node = prev->next; node; prev = node, node = node->next)
        {
            if (node->memPtr == ti->name)
            {
                prev->next = node->next;
                free(node);
                break;
            }
        }
        free(ti->name);
        ti->name = NULL;
    }
    _unlock(_TYPEINFO_LOCK);
}

/*********************************************************************
 *		?_Name_base@type_info@@CAPBDPBV1@PAU__type_info_node@@@Z (MSVCR80.@)
 */
const char * CDECL type_info_Name_base(const type_info *ti, struct __type_info_node *root)
{
    return tcos_type_info_name((type_info *)ti, root);
}

/*********************************************************************
 *		?_Name_base_internal@type_info@@CAPBDPBV1@PAU__type_info_node@@@Z (MSVCR80.@)
 *
 * The same with the CRT's internal allocator, which here is the heap of malloc.
 */
const char * CDECL type_info_Name_base_internal(const type_info *ti, struct __type_info_node *root)
{
    return tcos_type_info_name((type_info *)ti, root);
}

/*********************************************************************
 *		?_Type_info_dtor@type_info@@CAXPAV1@@Z (MSVCR80.@)
 */
void CDECL type_info_Type_info_dtor(type_info *ti)
{
    tcos_type_info_dtor(ti);
}

/*********************************************************************
 *		?_Type_info_dtor_internal@type_info@@CAXPAV1@@Z (MSVCR80.@)
 */
void CDECL type_info_Type_info_dtor_internal(type_info *ti)
{
    tcos_type_info_dtor(ti);
}

/*********************************************************************
 *		?_type_info_dtor_internal_method@type_info@@QAEXXZ (MSVCR80.@)
 */
void __thiscall type_info_dtor_internal_method(type_info *ti)
{
    tcos_type_info_dtor(ti);
}

/* ---- handlers --------------------------------------------------------------------------------------------------------------------------------------- */

/*********************************************************************
 *		?set_terminate@@YAP6AXXZH@Z (MSVCR80.@)
 */
terminate_function CDECL set_terminate_zero(int zero)
{
    return zero ? NULL : set_terminate(NULL);
}

/*********************************************************************
 *		?set_unexpected@@YAP6AXXZH@Z (MSVCR80.@)
 */
unexpected_function CDECL set_unexpected_zero(int zero)
{
    return zero ? NULL : set_unexpected(NULL);
}

/*********************************************************************
 *		?_set_se_translator@@YAP6AXIPAU_EXCEPTION_POINTERS@@@ZH@Z (MSVCR80.@)
 */
_se_translator_function CDECL _set_se_translator_zero(int zero)
{
    return zero ? NULL : _set_se_translator(NULL);
}

/*********************************************************************
 *		?_set_new_handler@@YAP6AHI@ZH@Z (MSVCR80.@)
 */
tcos_new_handler_func CDECL _set_new_handler_zero(int zero)
{
    return zero ? NULL : _set_new_handler(NULL);
}

/*********************************************************************
 *		?_inconsistency@@YAXXZ (MSVCR80.@)
 */
void CDECL _inconsistency(void)
{
    terminate();
}

/*********************************************************************
 *		?_ValidateRead@@YAHPBXI@Z (MSVCR80.@)
 */
int CDECL _ValidateRead(const void *data, unsigned int size)
{
    return !IsBadReadPtr(data, size);
}

/*********************************************************************
 *		?_ValidateWrite@@YAHPAXI@Z (MSVCR80.@)
 */
int CDECL _ValidateWrite(void *data, unsigned int size)
{
    return !IsBadWritePtr(data, size);
}

/*********************************************************************
 *		?_ValidateExecute@@YAHP6GHXZ@Z (MSVCR80.@)
 */
int CDECL _ValidateExecute(FARPROC code)
{
    return !IsBadCodePtr(code);
}

/*********************************************************************
 *		__unDNameHelper (MSVCR80.@)
 *
 * __unDName with the CRT's own allocator.
 */
char* CDECL __unDNameHelper(char *buffer, const char *mangled, int buflen, unsigned short flags)
{
    return __unDName(buffer, mangled, buflen, malloc, free, flags);
}

/* ---- C++ exception handling ------------------------------------------------------------------------------------------------------------------------- */

#define TCOS_HT_IS_COMPLUS_EH 0x80000000      /* a catch block of managed code */
#define TCOS_CT_BY_REFERENCE_ONLY 2           /* (CatchableType) the type can only be caught by reference */
#define TCOS_MANAGED_EXCEPTION 0xe0434f4d     /* the exception code of the CLR */

/* The image bases the RVAs of a catch block and of a thrown type are relative to: the ones the handler put in the thread data (_SetImageBase,
 * _SetThrowImageBase), else the module holding the structure. On i386 the structures hold addresses. */
static uintptr_t tcos_catch_base(const void *catchblock)
{
#ifdef CXX_USE_RVA
    uintptr_t base = (uintptr_t)msvcrt_get_thread_data()->unk8[3];
    return base ? base : cxx_rva_base(catchblock);
#else
    return 0;
#endif
}

static uintptr_t tcos_throw_base(const void *type)
{
#ifdef CXX_USE_RVA
    uintptr_t base = (uintptr_t)msvcrt_get_thread_data()->unk8[4];
    return base ? base : cxx_rva_base(type);
#else
    return 0;
#endif
}

/* the address of the catch block's object: its offset is relative to the frame pointer of the function (i386: the frame pointer lies just above the
 * registration node, Microsoft's FRAME_OFFSET; x64: the node holds the establisher frame) */
static void **tcos_catch_object(void *node, int offset)
{
#ifdef __i386__
    return (void **)((char *)node + sizeof(EXCEPTION_REGISTRATION_RECORD) + sizeof(int) + offset);
#else
    return (void **)(*(char **)node + offset);
#endif
}

/*********************************************************************
 *		__TypeMatch (MSVCR80.@)
 *
 * Whether the catch block takes the thrown type: catch (...), or the same type with at least the thrown const and volatile qualifiers, caught by
 * reference if the type can only be.
 */
int CDECL __TypeMatch(const catchblock_info *catchblock, const cxx_type_info *type, const cxx_exception_type *throw_info)
{
    uintptr_t catch_base = tcos_catch_base(catchblock), throw_base = tcos_throw_base(type);
    const type_info *catch_ti = catchblock->type_info ? cxx_rva(catchblock->type_info, catch_base) : NULL;
    const type_info *ti;

    if (!catch_ti || !catch_ti->mangled[0]) return TRUE;
    ti = cxx_rva(type->type_info, throw_base);
    if (catch_ti != ti && strcmp(catch_ti->mangled, ti->mangled)) return FALSE;
    if ((type->flags & TCOS_CT_BY_REFERENCE_ONLY) && !(catchblock->flags & TYPE_FLAG_REFERENCE)) return FALSE;
    if ((throw_info->flags & TYPE_FLAG_CONST) && !(catchblock->flags & TYPE_FLAG_CONST)) return FALSE;
    if ((throw_info->flags & TYPE_FLAG_VOLATILE) && !(catchblock->flags & TYPE_FLAG_VOLATILE)) return FALSE;
    return TRUE;
}

/*********************************************************************
 *		__BuildCatchObjectHelper (MSVCR80.@)
 *
 * Puts the thrown object where the catch block wants it, when that is a plain copy (a reference, a simple type, a class without copy constructor);
 * returns 1 when the class's copy constructor has to make it, 2 when that constructor takes the virtual base flag, 0 otherwise. Damaged data calls
 * _inconsistency; an exception while copying ends the program (terminate).
 */
int CDECL __BuildCatchObjectHelper(EXCEPTION_RECORD *rec, void *node, const catchblock_info *catchblock, const cxx_type_info *type)
{
    uintptr_t catch_base = tcos_catch_base(catchblock), throw_base = tcos_throw_base(type);
    const type_info *catch_ti = catchblock->type_info ? cxx_rva(catchblock->type_info, catch_base) : NULL;
    void *object = (void *)rec->ExceptionInformation[1];
    void **dest;
    int ret = 0;

    if (!catch_ti || !catch_ti->mangled[0]) return 0;      /* catch (...) */
    if (!catchblock->offset && !(catchblock->flags & TCOS_HT_IS_COMPLUS_EH)) return 0;      /* catch (type) without an object */
    dest = tcos_catch_object(node, catchblock->offset);

    __TRY
    {
        if (catchblock->flags & TYPE_FLAG_REFERENCE)
        {
            if (_ValidateRead(object, 1) && _ValidateWrite(dest, sizeof(void *)))
                *dest = get_this_pointer(&type->offsets, object);
            else
                _inconsistency();
        }
        else if (type->flags & CLASS_IS_SIMPLE_TYPE)
        {
            if (_ValidateRead(object, 1) && _ValidateWrite(dest, 1))
            {
                memmove(dest, object, type->size);
                if (type->size == sizeof(void *) && *dest) *dest = get_this_pointer(&type->offsets, *dest);
            }
            else
                _inconsistency();
        }
        else if (!type->copy_ctor)
        {
            if (_ValidateRead(object, 1) && _ValidateWrite(dest, 1))
                memmove(dest, get_this_pointer(&type->offsets, object), type->size);
            else
                _inconsistency();
        }
        else
        {
            if (_ValidateRead(object, 1) && _ValidateWrite(dest, 1) && _ValidateExecute(cxx_rva(type->copy_ctor, throw_base)))
                ret = (type->flags & CLASS_HAS_VIRTUAL_BASE_CLASS) ? 2 : 1;
            else
                _inconsistency();
        }
    }
    __EXCEPT_ALL
    {
        terminate();
    }
    __ENDTRY
    return ret;
}

/*********************************************************************
 *		__BuildCatchObject (MSVCR80.@)
 *
 * Puts the thrown object where the catch block wants it, calling its copy constructor when it has one.
 */
void CDECL __BuildCatchObject(EXCEPTION_RECORD *rec, void *node, const catchblock_info *catchblock, const cxx_type_info *type)
{
    int how = __BuildCatchObjectHelper(rec, node, catchblock, type);

    if (!how) return;
    __TRY
    {
        void **dest = tcos_catch_object(node, catchblock->offset);
        void *object = get_this_pointer(&type->offsets, (void *)rec->ExceptionInformation[1]);

        call_copy_ctor(cxx_rva(type->copy_ctor, tcos_throw_base(type)), dest, object, how == 2);
    }
    __EXCEPT_ALL
    {
        terminate();
    }
    __ENDTRY
}

/*********************************************************************
 *		__FrameUnwindFilter (MSVCR80.@)
 *
 * The filter around the destructor calls of an unwind: a C++ exception thrown from a destructor while another one is being handled ends the program
 * (terminate); a managed exception leaves the count of exceptions being thrown; anything else goes on to the outer handlers.
 */
int CDECL __FrameUnwindFilter(EXCEPTION_POINTERS *ptrs)
{
    thread_data_t *data;

    switch (ptrs->ExceptionRecord->ExceptionCode)
    {
    case CXX_EXCEPTION:
        msvcrt_get_thread_data()->processing_throw = 0;
        terminate();
        return EXCEPTION_CONTINUE_SEARCH;
    case TCOS_MANAGED_EXCEPTION:
        data = msvcrt_get_thread_data();
        if (data->processing_throw > 0) data->processing_throw--;
        return EXCEPTION_CONTINUE_SEARCH;
    default:
        return EXCEPTION_CONTINUE_SEARCH;
    }
}

static LONG CALLBACK tcos_unwind_filter(EXCEPTION_POINTERS *ptrs)
{
    return __FrameUnwindFilter(ptrs);
}

/*********************************************************************
 *		__CxxCallUnwindDtor (MSVCR80.@)
 *
 * Calls a destructor of an unwind (code of a C++/CLI module) under __FrameUnwindFilter.
 */
void WINAPI __CxxCallUnwindDtor(void (__cdecl *dtor)(void *), void *object)
{
    __TRY
    {
        dtor(object);
    }
    __EXCEPT(tcos_unwind_filter)
    {
    }
    __ENDTRY
}

/*********************************************************************
 *		__CxxCallUnwindDelDtor (MSVCR80.@)
 */
void WINAPI __CxxCallUnwindDelDtor(void (__cdecl *dtor)(void *), void *object)
{
    __TRY
    {
        dtor(object);
    }
    __EXCEPT(tcos_unwind_filter)
    {
    }
    __ENDTRY
}

/*********************************************************************
 *		__CxxCallUnwindStdDelDtor (MSVCR80.@)
 */
void WINAPI __CxxCallUnwindStdDelDtor(void (__cdecl *dtor)(void *), void *object)
{
    __TRY
    {
        dtor(object);
    }
    __EXCEPT(tcos_unwind_filter)
    {
    }
    __ENDTRY
}

/*********************************************************************
 *		__CxxCallUnwindVecDtor (MSVCR80.@)
 *
 * Calls the vector destructor helper (which destroys count objects of size bytes at array with dtor) under __FrameUnwindFilter.
 */
void WINAPI __CxxCallUnwindVecDtor(void (__cdecl *vec_dtor)(void *, size_t, int, void (__cdecl *)(void *)),
                                   void *array, size_t size, int count, void (__cdecl *dtor)(void *))
{
    __TRY
    {
        vec_dtor(array, size, count, dtor);
    }
    __EXCEPT(tcos_unwind_filter)
    {
    }
    __ENDTRY
}

/* ---- non-local goto notification labels ------------------------------------------------------------------------------------------------------------- */

__ASM_GLOBAL_FUNC( tcos_NLG_Dispatch2, "ret" )
__ASM_GLOBAL_FUNC( tcos_NLG_Return, "ret" )
__ASM_GLOBAL_FUNC( tcos_NLG_Return2, "ret" )
