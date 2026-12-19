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

/* Exports that exist so that a program finds them, but do nothing yet. The list of a DLL is stubs/<dll>.inc (see scripts/gen-windows-stubs.py), the build passes its file name as
 * STUB_FILE and the value the functions return as STUB_RESULT (STATUS_NOT_IMPLEMENTED for ntdll.dll, E_NOTIMPL for the graphics libraries, and so on). A library
 * that is only stubs, or has no entry point of its own, is built with STUB_DLLMAIN too, which adds a default one.
 * A line X(Name) returns STUB_RESULT. A line X(Name, result) returns result instead, for a function whose failure value differs from the library's default (a BOOL that
 * fails with FALSE, a pointer that fails with NULL, a function whose header has no Status code). A line X(Name, result, error) also sets the thread's last error to
 * error, as Windows does for a Win32 function whose failure the caller reads with GetLastError.
 * Every function takes no parameters and leaves the registers of its caller alone, so a call with any arguments is harmless. */

/* The last error lives in the TEB (the offset tcos_win.h's TEB_LAST_ERROR reads: 0x68 in the 64-bit TEB, 0x34 in the 32-bit one). Written here directly so that a
 * library of nothing but stubs needs no import for it. */
#define STUB_LAST_ERROR(error_) do {                                                                            \
    unsigned long stub_error_ = (unsigned long)(error_);                                                         \
    __asm__ volatile("movq %%gs:0x30, %%rax\n\t"                                                                 \
                     "movl %0, 0x68(%%rax)" : : "r"(stub_error_) : "rax", "memory");                            \
  } while (0)
#ifdef __i386__
#undef STUB_LAST_ERROR
#define STUB_LAST_ERROR(error_) do {                                                                            \
    unsigned long stub_error_ = (unsigned long)(error_);                                                         \
    __asm__ volatile("movl %%fs:0x18, %%eax\n\t"                                                                 \
                     "movl %0, 0x34(%%eax)" : : "r"(stub_error_) : "eax", "memory");                            \
  } while (0)
#endif

#define STUB_EXPORT __declspec(dllexport)
#define STUB_X_1(name) STUB_EXPORT unsigned long long name(void) { return STUB_RESULT; }
#define STUB_X_2(name, result) STUB_EXPORT unsigned long long name(void) { return (unsigned long long)(unsigned int)(result); }
#define STUB_X_3(name, result, error)                                                                              \
  STUB_EXPORT unsigned long long name(void) { STUB_LAST_ERROR(error); return (unsigned long long)(unsigned int)(result); }
#define STUB_PICK_(_1, _2, _3, NAME, ...) NAME
#define X(...) STUB_PICK_(__VA_ARGS__, STUB_X_3, STUB_X_2, STUB_X_1)(__VA_ARGS__)

#ifdef STUB_FILE
#define STUB_STRING_(x) #x
#define STUB_STRING(x) STUB_STRING_(x)
#include STUB_STRING(STUB_FILE)
#endif

#ifdef STUB_DLLMAIN
#ifdef __i386__
#define STUB_ENTRY __stdcall      /* (the entry point of a 32-bit library takes its three arguments off the stack) */
#else
#define STUB_ENTRY
#endif
__attribute__((weak)) int STUB_ENTRY DllMain(void* module, unsigned reason, void* reserved) {
  (void)module;
  (void)reason;
  (void)reserved;
  return 1;
}
#endif
