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

/* kernelbase.dll for TheoryCraftOS. On Windows kernelbase.dll holds the implementation of most of the Win32 base API and kernel32.dll forwards to it. Here it is a
 * module of its own (its own file, handle and export directory), and the implementation moves into it one coherent part at a time:
 *   - the console control handlers: the list of handlers (SetConsoleCtrlHandler) and CtrlRoutine, the routine a control event runs in a process (GenerateConsoleCtrlEvent
 *     starts a thread at it in every process it reaches). kernel32.dll forwards both here, as on Windows.
 * Every other export of kernelbase.dll is a forwarder to kernel32.dll, where that function is implemented today (kernelbase.def is made at build time from the exports of
 * the kernel32.dll that was built: scripts/gen-kernelbase-def.py). Built freestanding over ntdll.dll and kernel32.dll. */
#include "../tcos_win.h"

#include "../tcos_chkstk.h"      /* (the compiler's stack probe: the stack grows through its guard page) */

IMPORT PVOID NTAPI RtlAllocateHeap(PVOID, ULONG, SIZE_T);
IMPORT PVOID NTAPI RtlReAllocateHeap(PVOID, ULONG, PVOID, SIZE_T);
IMPORT BOOLEAN NTAPI RtlFreeHeap(PVOID, ULONG, PVOID);
IMPORT void NTAPI RtlAcquireSRWLockExclusive(PSRWLOCK);
IMPORT void NTAPI RtlReleaseSRWLockExclusive(PSRWLOCK);
IMPORT void NTAPI RtlExitUserProcess(NTSTATUS);
IMPORT DWORD WINAPI GetCurrentThreadId(void);
IMPORT void WINAPI SetLastError(DWORD);

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
  (void)instance;
  (void)reason;
  (void)reserved;
  return TRUE;
}

/* ------------------------------------------------------------------------------------------------------------------------- console control handlers */

#define KB_CTRL_C_EVENT 0
#define KB_CTRL_BREAK_EVENT 1
#define KB_STATUS_CONTROL_C_EXIT ((NTSTATUS)0xC000013A)
#define KB_DBG_CONTROL_C 0x40010005u
#define KB_DBG_CONTROL_BREAK 0x40010008u
#define KB_EXCEPTION_CONTINUE_SEARCH 0
#define KB_EXCEPTION_CONTINUE_EXECUTION (-1)

/* The handlers, in the order they were added (the newest is called first). The list grows on the process heap: Windows has no limit on it. */
static SRWLOCK g_ctrl_lock;
static PHANDLER_ROUTINE *g_ctrl_handlers;
static DWORD g_ctrl_count, g_ctrl_capacity;

static PVOID process_heap(void) { return NtCurrentPeb()->ProcessHeap; }

/* Bit 0 of the process parameters' ConsoleFlags: the process ignores Ctrl+C (SetConsoleCtrlHandler(NULL, TRUE)). A child process inherits it (CreateProcess copies the
 * flags; CREATE_NEW_PROCESS_GROUP sets it). */
static BOOL ctrl_c_ignored(void) { return (NtCurrentPeb()->ProcessParameters->ConsoleFlags & 1) != 0; }

/* SetConsoleCtrlHandler(handler, add): a handler is added to the list (more than once if asked again) or its newest entry is taken out (FALSE with ERROR_INVALID_PARAMETER
 * if it is not there). NULL sets (add) or clears whether this process ignores Ctrl+C. */
EXPORT BOOL WINAPI SetConsoleCtrlHandler(PHANDLER_ROUTINE handler, BOOL add) {
  if (!handler) {
    RTL_USER_PROCESS_PARAMETERS *parameters = NtCurrentPeb()->ProcessParameters;
    RtlAcquireSRWLockExclusive(&g_ctrl_lock);
    parameters->ConsoleFlags = (parameters->ConsoleFlags & ~1u) | (add ? 1u : 0u);
    RtlReleaseSRWLockExclusive(&g_ctrl_lock);
    return TRUE;
  }
  BOOL ok = FALSE;
  DWORD error = ERROR_INVALID_PARAMETER;
  RtlAcquireSRWLockExclusive(&g_ctrl_lock);
  if (add) {
    if (g_ctrl_count == g_ctrl_capacity) {
      const DWORD capacity = g_ctrl_capacity ? g_ctrl_capacity * 2 : 8;
      PHANDLER_ROUTINE *grown = capacity < g_ctrl_capacity ? NULL
                                : g_ctrl_handlers ? RtlReAllocateHeap(process_heap(), 0, g_ctrl_handlers, (SIZE_T)capacity * sizeof(*grown))
                                                  : RtlAllocateHeap(process_heap(), 0, (SIZE_T)capacity * sizeof(*grown));
      if (grown) {
        g_ctrl_handlers = grown;
        g_ctrl_capacity = capacity;
      }
    }
    if (g_ctrl_count < g_ctrl_capacity) {
      g_ctrl_handlers[g_ctrl_count++] = handler;
      ok = TRUE;
    } else {
      error = ERROR_NOT_ENOUGH_MEMORY;
    }
  } else {
    for (DWORD i = g_ctrl_count; i-- > 0;) {
      if (g_ctrl_handlers[i] != handler) continue;
      for (DWORD j = i; j + 1 < g_ctrl_count; ++j) g_ctrl_handlers[j] = g_ctrl_handlers[j + 1];
      --g_ctrl_count;
      ok = TRUE;
      break;
    }
  }
  RtlReleaseSRWLockExclusive(&g_ctrl_lock);
  if (!ok) SetLastError(error);
  return ok;
}

/* The process takes a new console (AllocConsole, AttachConsole): the handlers it had for the old one are gone (whether it ignores Ctrl+C is kept). Called by kernel32.dll's
 * console functions; an export by ordinal only (scripts/gen-kernelbase-def.py), as it is no function of Windows' interface. (cdecl: the .def names it undecorated on i386) */
void __cdecl TcosResetConsoleCtrlHandlers(void);
void __cdecl TcosResetConsoleCtrlHandlers(void) {
  RtlAcquireSRWLockExclusive(&g_ctrl_lock);
  g_ctrl_count = 0;
  RtlReleaseSRWLockExclusive(&g_ctrl_lock);
}

/* A Ctrl+C or Ctrl+Break in a process that is being debugged goes to the debugger first, as DBG_CONTROL_C / DBG_CONTROL_BREAK: if the debugger takes it
 * (DBG_CONTINUE), the handlers do not run. If it passes the exception on, this vectored handler (the first the process has) sees it on the thread that raised it and
 * continues, and the handlers run. */
static volatile LONG g_ctrl_raising_thread;
static volatile LONG g_ctrl_passed_on;
static LONG WINAPI ctrl_exception_filter(PEXCEPTION_POINTERS pointers) {
  const DWORD code = pointers->ExceptionRecord->ExceptionCode;
  if ((code != KB_DBG_CONTROL_C && code != KB_DBG_CONTROL_BREAK) || (DWORD)g_ctrl_raising_thread != GetCurrentThreadId()) return KB_EXCEPTION_CONTINUE_SEARCH;
  g_ctrl_passed_on = 1;
  return KB_EXCEPTION_CONTINUE_EXECUTION;
}
/* TRUE if the debugger took the event. */
static BOOL ctrl_to_debugger(DWORD event) {
  if (!NtCurrentPeb()->BeingDebugged) return FALSE;
  static SRWLOCK raise_lock;      /* (one raise at a time: the filter knows the thread by a global) */
  RtlAcquireSRWLockExclusive(&raise_lock);
  PVOID filter = RtlAddVectoredExceptionHandler(1, (PVOID)ctrl_exception_filter);
  BOOL taken = FALSE;
  if (filter) {
    EXCEPTION_RECORD record;
    BYTE *bytes = (BYTE *)&record;
    for (SIZE_T i = 0; i < sizeof(record); ++i) bytes[i] = 0;
    record.ExceptionCode = event == KB_CTRL_C_EVENT ? KB_DBG_CONTROL_C : KB_DBG_CONTROL_BREAK;
    record.ExceptionAddress = (PVOID)ctrl_to_debugger;
    g_ctrl_raising_thread = (LONG)GetCurrentThreadId();
    g_ctrl_passed_on = 0;
    RtlRaiseException(&record);
    taken = !g_ctrl_passed_on;
    g_ctrl_raising_thread = 0;
    RtlRemoveVectoredExceptionHandler(filter);
  }
  RtlReleaseSRWLockExclusive(&raise_lock);
  return taken;
}

/* CtrlRoutine(event): what a console control event (CTRL_C_EVENT, CTRL_BREAK_EVENT, CTRL_CLOSE_EVENT, CTRL_LOGOFF_EVENT, CTRL_SHUTDOWN_EVENT) runs in a process. The
 * handlers are called newest first until one returns TRUE; if none does, the process ends with STATUS_CONTROL_C_EXIT. A process that ignores Ctrl+C lets CTRL_C_EVENT
 * pass, and a debugger sees Ctrl+C and Ctrl+Break first. The return value is the thread's exit code: 1 when a handler took the event, 0 when nothing was done. */
EXPORT DWORD WINAPI CtrlRoutine(LPVOID parameter) {
  const DWORD event = (DWORD)(ULONG_PTR)parameter;
  if ((event == KB_CTRL_C_EVENT || event == KB_CTRL_BREAK_EVENT) && ctrl_to_debugger(event)) return 0;
  if (event == KB_CTRL_C_EVENT && ctrl_c_ignored()) return 0;
  /* (a copy of the list: a handler may add or remove handlers, and the lock is not held while one runs) */
  PHANDLER_ROUTINE local[32];
  PHANDLER_ROUTINE *handlers = local;
  RtlAcquireSRWLockExclusive(&g_ctrl_lock);
  DWORD count = g_ctrl_count, first = 0;
  if (count > sizeof(local) / sizeof(local[0])) {
    handlers = RtlAllocateHeap(process_heap(), 0, (SIZE_T)count * sizeof(*handlers));
    if (!handlers) {      /* (no memory for the copy: the newest handlers, as many as fit) */
      handlers = local;
      first = count - sizeof(local) / sizeof(local[0]);
      count = sizeof(local) / sizeof(local[0]);
    }
  }
  for (DWORD i = 0; i < count; ++i) handlers[i] = g_ctrl_handlers[first + i];
  RtlReleaseSRWLockExclusive(&g_ctrl_lock);
  BOOL taken = FALSE;
  for (DWORD i = count; i-- > 0 && !taken;) taken = handlers[i](event);
  if (handlers != local) RtlFreeHeap(process_heap(), 0, handlers);
  if (!taken) RtlExitUserProcess(KB_STATUS_CONTROL_C_EXIT);
  return 1;
}
