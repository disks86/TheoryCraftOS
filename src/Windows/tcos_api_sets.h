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
/* The API sets ("api-ms-win-core-file-l1-1-0.dll"): contracts that a library of this OS implements. No file has such a name; the loader takes the library instead, which is
 * loaded, listed and found under its own name (GetModuleHandle of the contract gives it too).
 *
 * Shared by the kernel's loader (src/Process/ModuleLoader.cpp), ntdll.dll and kernel32.dll. C and C++. */
#pragma once

/* (the beginning of the contract's name in lower case, the library): the first that fits counts, so the WinRT ones are before the other core ones. */
static const char *const tcos_api_sets[][2] = {
  {"api-ms-win-core-winrt-", "combase.dll"},
  {"api-ms-win-power-", "powrprof.dll"},
  {"api-ms-win-shcore-", "shcore.dll"},
  /* (the "downlevel" sets name the library they came out of; Chromium takes CommandLineToArgvW from shell32's) */
  {"api-ms-win-downlevel-shell32-", "shell32.dll"},
  {"api-ms-win-downlevel-advapi32-", "advapi32.dll"},
  {"api-ms-win-downlevel-kernel32-", "kernel32.dll"},
  {"api-ms-win-downlevel-ole32-", "ole32.dll"},
  {"api-ms-win-downlevel-user32-", "user32.dll"},
  {"api-ms-win-downlevel-shlwapi-", "shlwapi.dll"},
  {"api-ms-win-downlevel-version-", "version.dll"},
  {"api-ms-win-appmodel-", "kernel32.dll"},
  {"api-ms-win-core-", "kernel32.dll"},
  {"api-ms-win-eventing-", "kernel32.dll"},
  {"api-ms-win-security-", "advapi32.dll"},
  {"api-ms-win-crt-", "ucrtbase.dll"},
};

/* The library that implements the API set `name` (`length` characters in any case, with ".dll" or without, no folder), or null if it is not one. A macro, for the names
 * of the kernel (char) and of the DLLs (WCHAR). */
#define TCOS_DEFINE_API_SET_HOST(function, character)                                                             \
  static inline const char *function(const character *name, unsigned long length) {                               \
    for (unsigned long k = 0; k < sizeof tcos_api_sets / sizeof tcos_api_sets[0]; ++k) {                          \
      const char *prefix = tcos_api_sets[k][0];                                                                   \
      unsigned long i = 0;                                                                                        \
      while (i < length && prefix[i] && (name[i] >= 'A' && name[i] <= 'Z' ? name[i] + 32 : name[i]) == prefix[i]) ++i; \
      if (!prefix[i]) return tcos_api_sets[k][1];                                                                 \
    }                                                                                                             \
    return 0;                                                                                                     \
  }
