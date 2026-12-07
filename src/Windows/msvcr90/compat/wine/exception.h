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
/* Wine's wine/exception.h for msvcr90.dll / msvcr80.dll on this OS. Wine's __TRY blocks keep their frames in the TEB's ExceptionList: on i386 that is the
 * system's own SEH chain (fs:0), which this OS's ntdll walks as Windows does. On x86_64 Windows has no such chain (the frames are found from the unwind
 * tables), and only Wine's own ntdll looks at that list there; so on x86_64 every function holding a __TRY also gets a language handler of its own,
 * __tcos_wine_frame_handler (winecrt0/tcos_frames_x86_64.c), which the native dispatch and unwind call for that function's frame and which runs the
 * __TRY frames that lie in it. Everything else is Wine's header. */
#ifndef TCOS_MSVCR_WINE_EXCEPTION_H
#define TCOS_MSVCR_WINE_EXCEPTION_H
#include_next <wine/exception.h>
#if defined(__x86_64__) && !defined(USE_COMPILER_EXCEPTIONS)
#undef __TRY
#define __TRY \
    do { __WINE_FRAME __f; \
         int __first = 1; \
         __asm__ __volatile__( ".seh_handler __tcos_wine_frame_handler, @except, @unwind" ); \
         for (;;) if (!__first) \
         { \
             do {
#endif
#endif
