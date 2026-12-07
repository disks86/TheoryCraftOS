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

/* win32u.dll: the system-call stubs of win32k (the NtUser* and NtGdi* services that user32.dll and gdi32.dll call), numbered from NT_SERVICE_WIN32K_BASE (see
 * src/Windows/tcos_syscalls.h). The stubs are generated: win32u/services.inc.
 *
 * A service that has to call a window procedure or a hook (creating a window, sending a message, getting a message that a sent message is waiting before,
 * SetWindowPos, ...) does it the way Windows' win32k does: the kernel enters user mode at ntdll's KiUserCallbackDispatcher for each call, which goes to
 * user32.dll's KernelCallbackTable (user32/callback.inc, docs/win32k/User.md), and the service returns when it is done. So a stub here is only the call of the
 * kernel; the exported functions in C are those of the 32-bit library that convert structures (wow64.inc) and MsgWaitForMultipleObjectsEx. */
#include "../tcos_syscalls.h"

#define _STR(x) _STR2(x)
#define _STR2(x) #x

#include "../tcos_chkstk.h"      /* (the compiler's stack probe: the stack grows through its guard page) */

#ifdef __i386__
/* The library of 32-bit programs (docs/Wow64.md). A parameter is 32 bits here and 64 bits in the kernel, which has one set of services, written for
 * 64-bit programs: a service is called through INT 2E with every argument widened (see the stubs below), and the structures the kernel reads and
 * writes keep their 64-bit layouts - the libraries that call these services (user32.dll, gdi32.dll) hand them over that way, or wow64.inc converts
 * them. (What a window procedure is given is converted by user32.dll, which the kernel calls it through: user32/callback.inc.) */
typedef unsigned long U;           /* every parameter and result of a service is one register */
#define PROC_CALL __stdcall        /* (the entry point takes its arguments off the stack) */
#else
typedef unsigned long long U;      /* every parameter and result of a service is one register */
#define PROC_CALL
#endif
typedef unsigned long long U64;
typedef unsigned int U32;
typedef unsigned short U16;
typedef unsigned char U8;

/* ---- the stubs --------------------------------------------------------------------------------------------------------------------------------------------------- */
#ifdef __i386__
#include "../tcos_wow64_win32k.h"
WOW_WIN32K_CODE(_wow_win32k_service, "");
#define NT_SERVICE_ASM(label, number) WOW_WIN32K_STUB(label, number, _wow_win32k_service)
#else
#define NT_SERVICE_ASM(label, number)                                                                                                                          \
  __asm__(".text\n.globl " #label "\n" #label ":\n mov %rcx, %r10\n mov $" _STR(number) ", %eax\n syscall\n ret\n")
#endif
#define NT_SERVICE_EXPORT(name) __asm__(".section .drectve\n.ascii \" -export:" #name "\"\n.text\n")

/* The services that have a wrapper below: WRAPPED_<name> expands to "~," which the macros recognise. */
#define WRAPPED_NtUserMsgWaitForMultipleObjectsEx ~,
#ifdef __i386__      /* (the services whose structures are converted for a 32-bit program: wow64.inc) */
#define WRAPPED_NtUserBeginPaint ~,
#define WRAPPED_NtUserBuildHimcList ~,
#define WRAPPED_NtUserBuildHwndList ~,
#define WRAPPED_NtUserCallHwndParam ~,
#define WRAPPED_NtUserCallMsgFilter ~,
#define WRAPPED_NtUserCallNextHookEx ~,
#define WRAPPED_NtUserCallTwoParam ~,
#define WRAPPED_NtUserChangeDisplaySettings ~,
#define WRAPPED_NtUserCreateDesktopEx ~,
#define WRAPPED_NtUserCreateWindowEx ~,
#define WRAPPED_NtUserCreateWindowStation ~,
#define WRAPPED_NtUserDefSetText ~,
#define WRAPPED_NtUserDispatchMessage ~,
#define WRAPPED_NtUserEndPaint ~,
#define WRAPPED_NtUserEnumDisplayDevices ~,
#define WRAPPED_NtUserEnumDisplaySettings ~,
#define WRAPPED_NtUserFindExistingCursorIcon ~,
#define WRAPPED_NtUserFindWindowEx ~,
#define WRAPPED_NtUserGetAtomName ~,
#define WRAPPED_NtUserGetClassInfoEx ~,
#define WRAPPED_NtUserGetClassName ~,
#define WRAPPED_NtUserGetClipboardData ~,
#define WRAPPED_NtUserGetCursorInfo ~,
#define WRAPPED_NtUserGetGUIThreadInfo ~,
#define WRAPPED_NtUserGetIconInfo ~,
#define WRAPPED_NtUserGetImeHotKey ~,
#define WRAPPED_NtUserGetImeInfoEx ~,
#define WRAPPED_NtUserGetKeyboardLayoutList ~,
#define WRAPPED_NtUserGetMessage ~,
#define WRAPPED_NtUserGetRawInputData ~,
#define WRAPPED_NtUserGetRawInputDeviceList ~,
#define WRAPPED_NtUserGetRegisteredRawInputDevices ~,
#define WRAPPED_NtUserLoadKeyboardLayoutEx ~,
#define WRAPPED_NtUserMessageCall ~,
#define WRAPPED_NtUserOpenDesktop ~,
#define WRAPPED_NtUserOpenWindowStation ~,
#define WRAPPED_NtUserPeekMessage ~,
#define WRAPPED_NtUserRegisterClassExWOW ~,
#define WRAPPED_NtUserRegisterRawInputDevices ~,
#define WRAPPED_NtUserRegisterWindowMessage ~,
#define WRAPPED_NtUserSendInput ~,
#define WRAPPED_NtUserSetClipboardData ~,
#define WRAPPED_NtUserSetCursorIconData ~,
#define WRAPPED_NtUserSetImeInfoEx ~,
#define WRAPPED_NtUserSystemParametersInfo ~,
#define WRAPPED_NtUserSystemParametersInfoForDpi ~,
#define WRAPPED_NtUserThunkedMenuInfo ~,
#define WRAPPED_NtUserThunkedMenuItemInfo ~,
#define WRAPPED_NtUserTrackMouseEvent ~,
#define WRAPPED_NtUserTranslateMessage ~,
#define WRAPPED_NtUserUnregisterClass ~,
#endif

#define SECOND_OF(a, b, ...) b
#define IS_PROBE(...) SECOND_OF(__VA_ARGS__, 0, )
#define PASTE(a, b) PASTE2(a, b)
#define PASTE2(a, b) a##b
#define PROBE_TEST(name) IS_PROBE(WRAPPED_##name 1)
#define NT_SERVICE_0(name) NT_SERVICE_ASM(name, NT_SERVICE_##name); NT_SERVICE_EXPORT(name)
#define NT_SERVICE_1(name) NT_SERVICE_ASM(name##_raw, NT_SERVICE_##name)
#define NT_SERVICE(name) PASTE(NT_SERVICE_, PROBE_TEST(name))(name)

#include "services.inc"

#ifdef __i386__
/* ---- the structures of window messages, for a 32-bit program --------------------------------------------------------------------------------------------------
 * The kernel reads and writes the structure a message's lparam points to in its 64-bit layout. Those with handles or pointers in them differ in a 32-bit program:
 * CREATESTRUCT, WINDOWPOS, NCCALCSIZE_PARAMS, COPYDATASTRUCT (wow64.inc converts them for the messages a program sends; user32/callback.inc for the ones its
 * window procedures are given). */
#define WM_CREATE_ 0x0001u
#define WM_WINDOWPOSCHANGING_ 0x0046u
#define WM_WINDOWPOSCHANGED_ 0x0047u
#define WM_COPYDATA_ 0x004Au
#define WM_NCCREATE_ 0x0081u
#define WM_NCCALCSIZE_ 0x0083u
typedef struct { U32 params, instance, menu, parent; int cy, cx, y, x; U32 style, name, cls, ex_style; } CreateStruct32;
typedef struct { U32 hwnd, after; int x, y, cx, cy; U32 flags; } WindowPos32;
typedef struct { int rects[12]; U32 pos; WindowPos32 window_pos; } NcCalcSize32;
typedef struct { U32 data, bytes, pointer; } CopyData32;

static U64 get64(const U8* at) { U64 v; __builtin_memcpy(&v, at, 8); return v; }
static U32 get32(const U8* at) { U32 v; __builtin_memcpy(&v, at, 4); return v; }
static void put32(U8* at, U32 v) { __builtin_memcpy(at, &v, 4); }
static void put64s(U8* at, U32 v) { const long long wide = (int)v; __builtin_memcpy(at, &wide, 8); }      /* (a handle: with its sign) */

static void window_pos_to_32(WindowPos32* out, const U8* in) {
  out->hwnd = (U32)get64(in); out->after = (U32)get64(in + 8);
  out->x = (int)get32(in + 16); out->y = (int)get32(in + 20); out->cx = (int)get32(in + 24); out->cy = (int)get32(in + 28); out->flags = get32(in + 32);
}
static void window_pos_from_32(U8* out, const WindowPos32* in) {
  put64s(out, in->hwnd); put64s(out + 8, in->after);
  put32(out + 16, (U32)in->x); put32(out + 20, (U32)in->y); put32(out + 24, (U32)in->cx); put32(out + 28, (U32)in->cy); put32(out + 32, in->flags);
}

#include "wow64.inc"
#endif

/* ---- waiting for objects and input --------------------------------------------------------------------------------------------------------------------------------- */
extern U NtUserMsgWaitForMultipleObjectsEx_raw(U, U, U, U, U);

#ifdef __i386__
/* (the kernel reads 64-bit handles and 64-bit arguments: see the stubs above) */
static long nt_wait_for_multiple_objects(unsigned count, const void* handles, unsigned wait_type, unsigned alertable, const long long* timeout) {
  long long wide[64];
  if (count > 64) return (long)0xC00000EFu;      /* STATUS_INVALID_PARAMETER_1 */
  for (unsigned i = 0; i < count; ++i) wide[i] = ((const int*)handles)[i];
  const U64 arguments[5] = {count, (U)wide, wait_type, alertable, (U)timeout};
  long status;
  __asm__ volatile("int $0x2e" : "=a"(status) : "a"(NT_SERVICE_NtWaitForMultipleObjects), "d"(arguments) : "memory", "cc");
  return status;
}
#else
static long nt_wait_for_multiple_objects(unsigned count, const void* handles, unsigned wait_type, unsigned alertable, const long long* timeout) {
  long status;
  __asm__ volatile(
      "sub $0x38, %%rsp\n"
      "mov %[timeout], 0x28(%%rsp)\n"
      "mov %[count], %%r10d\n"      /* Count */
      "mov %[handles], %%rdx\n"
      "mov %[type], %%r8d\n"
      "mov %[alert], %%r9d\n"
      "mov $" _STR(NT_SERVICE_NtWaitForMultipleObjects) ", %%eax\n"
      "syscall\n"
      "add $0x38, %%rsp\n"
      : "=a"(status)
      : [count] "r"(count), [handles] "r"(handles), [type] "r"(wait_type), [alert] "r"(alertable), [timeout] "r"(timeout)
      : "rcx", "rdx", "r8", "r9", "r10", "r11", "memory", "cc");
  return status;
}
#endif

/* MsgWaitForMultipleObjectsEx: the kernel half waits for input and time; the objects are polled between slices of the wait (10 ms at most), so they are noticed within
 * that time. Answers WAIT_OBJECT_0 + n for object n, WAIT_OBJECT_0 + count for input, WAIT_TIMEOUT. */
__attribute__((dllexport)) U NtUserMsgWaitForMultipleObjectsEx(U count, U handles, U timeout, U mask, U flags) {
  if (count == 0) return NtUserMsgWaitForMultipleObjectsEx_raw(0, 0, timeout, mask, flags);
  U32 remaining = (U32)timeout;
  for (;;) {
    const long long zero = 0;
    const long status = nt_wait_for_multiple_objects((unsigned)count, (const void*)handles, (flags & 1) ? 0 : 1, (flags & 2) ? 1 : 0, &zero);
    if ((unsigned long)status < count || ((unsigned long)status >= 0x80 && (unsigned long)status < 0x80 + count)) return (U)(unsigned long)status;      /* signalled / abandoned */
    U32 slice = remaining < 10 ? remaining : 10;
    if (remaining == 0xFFFFFFFFu) slice = 10;
    const U r = NtUserMsgWaitForMultipleObjectsEx_raw(0, 0, slice, mask, flags);
    if (r != 0x102) return r == 0 ? count : (r == 0xFFFFFFFFu ? r : count);      /* input is there (the kernel answers the count it was given: 0) */
    if (remaining != 0xFFFFFFFFu) {
      if (remaining <= slice) return 0x102;
      remaining -= slice;
    }
  }
}

int PROC_CALL DllMain(void* module, unsigned reason, void* reserved) {
  (void)module;
  (void)reason;
  (void)reserved;
  return 1;
}
