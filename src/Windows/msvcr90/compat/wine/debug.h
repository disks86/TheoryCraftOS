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
/* Wine's debug channels for the sources of msvcr90.dll / msvcr80.dll (src/Windows/msvcr90, Wine's dlls/msvcrt): this OS has no WINEDEBUG and its ntdll
 * no __wine_dbg_* functions, so the messages are compiled out. Their arguments are never evaluated, as in Wine with the channel off, and TRACE_ON() is
 * false, so the dump helpers behind it are dropped by the compiler; the debugstr helpers are only named inside those dead calls (nothing links them). */
#ifndef TCOS_MSVCR_WINE_DEBUG_H
#define TCOS_MSVCR_WINE_DEBUG_H
#include <windef.h>

#define WINE_DEFAULT_DEBUG_CHANNEL(ch) static const char __attribute__((unused)) tcos_debug_channel[] = #ch
#define WINE_DECLARE_DEBUG_CHANNEL(ch) static const char __attribute__((unused)) tcos_debug_channel_##ch[] = #ch
#define TCOS_DEBUG_OFF(...) do { if (0) { tcos_debug_discard(__VA_ARGS__); } } while (0)
static inline void tcos_debug_discard(const char *format, ...) { (void)format; }
#define TRACE(...) TCOS_DEBUG_OFF(__VA_ARGS__)
#define WARN(...) TCOS_DEBUG_OFF(__VA_ARGS__)
#define FIXME(...) TCOS_DEBUG_OFF(__VA_ARGS__)
#define ERR(...) TCOS_DEBUG_OFF(__VA_ARGS__)
#define MESSAGE(...) TCOS_DEBUG_OFF(__VA_ARGS__)
#define TRACE_(ch) TRACE
#define WARN_(ch) WARN
#define FIXME_(ch) FIXME
#define ERR_(ch) ERR
#define TRACE_ON(ch) 0
#define WARN_ON(ch) 0
#define FIXME_ON(ch) 0
#define ERR_ON(ch) 0

const char *__cdecl wine_dbg_sprintf(const char *format, ...);
const char *__cdecl wine_dbgstr_an(const char *s, int n);
const char *__cdecl wine_dbgstr_wn(const WCHAR *s, int n);
static inline const char *wine_dbgstr_a(const char *s) { return wine_dbgstr_an(s, -1); }
static inline const char *wine_dbgstr_w(const WCHAR *s) { return wine_dbgstr_wn(s, -1); }
static inline const char *debugstr_an(const char *s, int n) { return wine_dbgstr_an(s, n); }
static inline const char *debugstr_wn(const WCHAR *s, int n) { return wine_dbgstr_wn(s, n); }
static inline const char *debugstr_a(const char *s) { return wine_dbgstr_an(s, -1); }
static inline const char *debugstr_w(const WCHAR *s) { return wine_dbgstr_wn(s, -1); }
#endif
