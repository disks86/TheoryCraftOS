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
/* The handlers behind Wine's __TRY / __EXCEPT / __FINALLY (wine/exception.h) on x86_64, for msvcr90.dll / msvcr80.dll on this OS's ntdll; on i386 they are
 * Wine's own (winecrt0/exception.c), as the frames there are the system's SEH chain.
 *
 * A __TRY block pushes a __WINE_FRAME on the TEB's ExceptionList and saves its registers with __wine_setjmpex. Windows on x86_64 never looks at that list:
 * exceptions are dispatched, and frames unwound, from the unwind tables. So the function holding the block carries a language handler,
 * __tcos_wine_frame_handler (compat/wine/exception.h puts it in the function's unwind information), and that handler does for the __TRY frames lying in its
 * stack frame what Wine's ntdll does for them:
 *  - dispatch: the frames' handlers are asked in the list's order (innermost first). An __EXCEPT whose filter says EXCEPTION_EXECUTE_HANDLER unwinds the
 *    native frames up to the function holding it (RtlUnwindEx, so their own handlers clean up: destructors, __finally, inner __FINALLY blocks), then
 *    drops the __TRY frames inside it and its own, and goes on at its __EXCEPT block (__wine_longjmp).
 *  - unwind: the __FINALLY blocks of the frames lying in the function run, and the frames are taken off the list.
 * The frames that lie in a function's stack frame are those below the stack pointer of its caller. */
#ifdef __x86_64__

#include <stdarg.h>
#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "winternl.h"
#include "wine/exception.h"
#include "wine/asm.h"

#define END_OF_CHAIN ((EXCEPTION_REGISTRATION_RECORD *)~(ULONG_PTR)0)

static inline EXCEPTION_REGISTRATION_RECORD *first_frame(void)
{
    return ((NT_TIB *)NtCurrentTeb())->ExceptionList;
}

static inline void set_first_frame(EXCEPTION_REGISTRATION_RECORD *frame)
{
    ((NT_TIB *)NtCurrentTeb())->ExceptionList = frame;
}

static inline BOOL is_frame(const EXCEPTION_REGISTRATION_RECORD *frame)
{
    return frame && frame != END_OF_CHAIN;
}

/* The stack pointer of the caller of the function `dispatch` is at: the __TRY frames below it belong to that function (or to functions it called). */
static ULONG64 caller_stack_pointer(const DISPATCHER_CONTEXT *dispatch)
{
    CONTEXT context = *dispatch->ContextRecord;
    void *data;
    ULONG64 frame;

    RtlVirtualUnwind(UNW_FLAG_NHANDLER, dispatch->ImageBase, dispatch->ControlPc, dispatch->FunctionEntry, &context, &data, &frame, NULL);
    return context.Rsp;
}

typedef DWORD (__cdecl *wine_frame_handler)(EXCEPTION_RECORD *, EXCEPTION_REGISTRATION_RECORD *, CONTEXT *, EXCEPTION_REGISTRATION_RECORD **);

EXCEPTION_DISPOSITION __cdecl __tcos_wine_frame_handler(EXCEPTION_RECORD *record, void *establisher, CONTEXT *context, DISPATCHER_CONTEXT *dispatch)
{
    EXCEPTION_REGISTRATION_RECORD *frame;
    ULONG64 limit;

    /* (the function an __EXCEPT is in: tcos_wine_unwind_landing finishes the unwind there, once the native frames inside are gone) */
    if (record->ExceptionFlags & EXCEPTION_TARGET_UNWIND)
        return ExceptionContinueSearch;
    limit = caller_stack_pointer(dispatch);
    if (record->ExceptionFlags & (EXCEPTION_UNWINDING | EXCEPTION_EXIT_UNWIND))
    {
        while (is_frame(frame = first_frame()) && (ULONG64)frame < limit)
        {
            ((wine_frame_handler)frame->Handler)(record, frame, context, (EXCEPTION_REGISTRATION_RECORD **)dispatch);
            set_first_frame(frame->Prev);
        }
        return ExceptionContinueSearch;
    }
    for (frame = first_frame(); is_frame(frame) && (ULONG64)frame < limit; frame = frame->Prev)
    {
        if (((wine_frame_handler)frame->Handler)(record, frame, context, (EXCEPTION_REGISTRATION_RECORD **)dispatch) == ExceptionContinueExecution)
            return ExceptionContinueExecution;
    }
    return ExceptionContinueSearch;
}

/* After RtlUnwindEx: in the function holding the __EXCEPT, with its registers, the frame to go back to in RAX. */
void DECLSPEC_NORETURN __cdecl tcos_wine_unwind_finish(__WINE_FRAME *target)
{
    EXCEPTION_REGISTRATION_RECORD *frame;

    /* (__TRY frames nested in the target within the same function: their __FINALLY blocks run, as the unwind would have run them) */
    while (is_frame(frame = first_frame()) && frame != &target->frame)
    {
        EXCEPTION_RECORD record = { STATUS_UNWIND, EXCEPTION_UNWINDING | EXCEPTION_TARGET_UNWIND, NULL, NULL, 0, { 0 } };

        ((wine_frame_handler)frame->Handler)(&record, frame, NULL, NULL);
        set_first_frame(frame->Prev);
    }
    set_first_frame(target->frame.Prev);
    for (;;) __wine_longjmp(&target->jmp, 1);
}

/* (RtlUnwindEx continues here with the stack pointer of the function holding the __EXCEPT: below it, there is room for the call) */
extern void tcos_wine_unwind_landing(void);
__ASM_GLOBAL_FUNC( tcos_wine_unwind_landing,
                   __ASM_SEH(".seh_endprologue\n\t")
                   "movq %rax,%rcx\n\t"
                   "andq $~15,%rsp\n\t"
                   "subq $0x20,%rsp\n\t"
                   "call " __ASM_NAME("tcos_wine_unwind_finish") "\n\t"
                   "int3" )

static void DECLSPEC_NORETURN unwind_frame(EXCEPTION_RECORD *record, EXCEPTION_REGISTRATION_RECORD *frame, DISPATCHER_CONTEXT *dispatch)
{
    __WINE_FRAME *wine_frame = (__WINE_FRAME *)frame;

    /* hack to make GetExceptionCode() work in handler (as Wine's) */
    wine_frame->ExceptionCode   = record->ExceptionCode;
    wine_frame->ExceptionRecord = wine_frame;

    RtlUnwindEx((void *)dispatch->EstablisherFrame, (void *)tcos_wine_unwind_landing, record, wine_frame, NULL, dispatch->HistoryTable);
    for (;;) RaiseException(STATUS_INVALID_UNWIND_TARGET, EXCEPTION_NONCONTINUABLE, 0, NULL);
}

static DWORD filter_result(LONG filter, EXCEPTION_RECORD *record, EXCEPTION_REGISTRATION_RECORD *frame, EXCEPTION_REGISTRATION_RECORD **pdispatcher)
{
    switch (filter)
    {
    case EXCEPTION_CONTINUE_SEARCH:
        return ExceptionContinueSearch;
    case EXCEPTION_CONTINUE_EXECUTION:
        return ExceptionContinueExecution;
    }
    unwind_frame(record, frame, (DISPATCHER_CONTEXT *)pdispatcher);
}

DWORD __cdecl __wine_exception_handler(EXCEPTION_RECORD *record, EXCEPTION_REGISTRATION_RECORD *frame, CONTEXT *context,
                                       EXCEPTION_REGISTRATION_RECORD **pdispatcher)
{
    __WINE_FRAME *wine_frame = (__WINE_FRAME *)frame;
    EXCEPTION_POINTERS ptrs = { record, context };

    if (record->ExceptionFlags & (EXCEPTION_UNWINDING | EXCEPTION_EXIT_UNWIND | EXCEPTION_NESTED_CALL))
        return ExceptionContinueSearch;
    return filter_result(wine_frame->u.filter(&ptrs), record, frame, pdispatcher);
}

DWORD __cdecl __wine_exception_ctx_handler(EXCEPTION_RECORD *record, EXCEPTION_REGISTRATION_RECORD *frame, CONTEXT *context,
                                           EXCEPTION_REGISTRATION_RECORD **pdispatcher)
{
    __WINE_FRAME *wine_frame = (__WINE_FRAME *)frame;
    EXCEPTION_POINTERS ptrs = { record, context };

    if (record->ExceptionFlags & (EXCEPTION_UNWINDING | EXCEPTION_EXIT_UNWIND | EXCEPTION_NESTED_CALL))
        return ExceptionContinueSearch;
    return filter_result(wine_frame->u.filter_ctx(&ptrs, wine_frame->ctx), record, frame, pdispatcher);
}

DWORD __cdecl __wine_exception_handler_page_fault(EXCEPTION_RECORD *record, EXCEPTION_REGISTRATION_RECORD *frame, CONTEXT *context,
                                                  EXCEPTION_REGISTRATION_RECORD **pdispatcher)
{
    if (record->ExceptionFlags & (EXCEPTION_UNWINDING | EXCEPTION_EXIT_UNWIND | EXCEPTION_NESTED_CALL))
        return ExceptionContinueSearch;
    if (record->ExceptionCode != STATUS_ACCESS_VIOLATION)
        return ExceptionContinueSearch;
    unwind_frame(record, frame, (DISPATCHER_CONTEXT *)pdispatcher);
}

DWORD __cdecl __wine_exception_handler_all(EXCEPTION_RECORD *record, EXCEPTION_REGISTRATION_RECORD *frame, CONTEXT *context,
                                           EXCEPTION_REGISTRATION_RECORD **pdispatcher)
{
    if (record->ExceptionFlags & (EXCEPTION_UNWINDING | EXCEPTION_EXIT_UNWIND | EXCEPTION_NESTED_CALL))
        return ExceptionContinueSearch;
    unwind_frame(record, frame, (DISPATCHER_CONTEXT *)pdispatcher);
}

DWORD __cdecl __wine_finally_handler(EXCEPTION_RECORD *record, EXCEPTION_REGISTRATION_RECORD *frame, CONTEXT *context,
                                     EXCEPTION_REGISTRATION_RECORD **pdispatcher)
{
    if (record->ExceptionFlags & (EXCEPTION_UNWINDING | EXCEPTION_EXIT_UNWIND))
        ((__WINE_FRAME *)frame)->u.finally_func(FALSE);
    return ExceptionContinueSearch;
}

DWORD __cdecl __wine_finally_ctx_handler(EXCEPTION_RECORD *record, EXCEPTION_REGISTRATION_RECORD *frame, CONTEXT *context,
                                         EXCEPTION_REGISTRATION_RECORD **pdispatcher)
{
    if (record->ExceptionFlags & (EXCEPTION_UNWINDING | EXCEPTION_EXIT_UNWIND))
    {
        __WINE_FRAME *wine_frame = (__WINE_FRAME *)frame;
        wine_frame->u.finally_func_ctx(FALSE, wine_frame->ctx);
    }
    return ExceptionContinueSearch;
}

#endif /* __x86_64__ */
