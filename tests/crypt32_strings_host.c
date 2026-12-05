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

/* crypt32.dll's CryptBinaryToString / CryptStringToBinary (src/Windows/crypt32/base64.inc, C for Windows) built for the host, for CryptStringTest: the few Windows
 * types and functions it uses, then the file itself. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef int BOOL;
typedef uint8_t BYTE;
typedef uint16_t WCHAR;
typedef uint32_t DWORD;
typedef uint64_t ULONGLONG;
typedef size_t SIZE_T;
typedef char *LPSTR;
typedef const char *LPCSTR;
typedef WCHAR *LPWSTR;
typedef const WCHAR *LPCWSTR;
#define TRUE 1
#define FALSE 0
#define WINAPI
#define EXPORT
#define ERROR_SUCCESS 0u
#define ERROR_NOT_ENOUGH_MEMORY 8u
#define ERROR_INVALID_DATA 13u
#define ERROR_INVALID_PARAMETER 87u
#define ERROR_MORE_DATA 234u
#define ERROR_ARITHMETIC_OVERFLOW 534u
#define ERROR_INVALID_USER_BUFFER 1784u
#define CRYPT_STRING_BASE64HEADER 0x0u
#define CRYPT_STRING_BASE64 0x1u
#define CRYPT_STRING_BINARY 0x2u
#define CRYPT_STRING_BASE64REQUESTHEADER 0x3u
#define CRYPT_STRING_HEX 0x4u
#define CRYPT_STRING_HEXASCII 0x5u
#define CRYPT_STRING_BASE64_ANY 0x6u
#define CRYPT_STRING_ANY 0x7u
#define CRYPT_STRING_HEX_ANY 0x8u
#define CRYPT_STRING_BASE64X509CRLHEADER 0x9u
#define CRYPT_STRING_HEXADDR 0xau
#define CRYPT_STRING_HEXASCIIADDR 0xbu
#define CRYPT_STRING_HEXRAW 0xcu
#define CRYPT_STRING_BASE64URI 0xdu
#define CRYPT_STRING_STRICT 0x20000000u
#define CRYPT_STRING_NOCRLF 0x40000000u
#define CRYPT_STRING_NOCR 0x80000000u

static _Thread_local DWORD g_last_error;
static void SetLastError(DWORD error) { g_last_error = error; }
DWORD crypt_string_last_error(void) { return g_last_error; }
static void *heap_alloc(SIZE_T n) { return malloc(n ? n : 1); }
static void heap_free(void *p) { free(p); }
static void mem_copy(void *d, const void *s, SIZE_T n) { if (n) memcpy(d, s, n); }
static void mem_zero(void *d, SIZE_T n) { memset(d, 0, n); }

#include "../src/Windows/crypt32/base64.inc"
