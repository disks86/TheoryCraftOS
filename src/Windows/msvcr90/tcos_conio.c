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
/* The secure line reading functions of msvcr90.dll / msvcr80.dll that Wine's msvcrt lists as "@ stub": _cgets_s, _cgetws_s and _cgetws (a line from the
 * console) and _getws_s (a line from stdin). They follow Microsoft's CRT of Visual C++ 2005/2008 (cgets.c, cgetws.c, gets.c):
 *  - _cgets_s / _cgetws_s: a NULL buffer, a size of 0 or a NULL pSizeRead call the invalid parameter handler and return EINVAL (with errno EINVAL); the
 *    buffer is emptied first when it can be. The line is read with the console in line, echo and processed input mode, at most size - 1 characters; the
 *    "\r\n" that ends it is dropped (also when only its '\r' fitted). If the console cannot be read, errno is set from the system error and returned.
 *  - _cgetws: buffer[0] holds the room in characters, the line goes to buffer + 2 and its length to buffer[1] (through _cgetws_s, as Microsoft's).
 *  - _getws_s: as Wine's gets_s (file.c) for wide characters: '\r' is dropped, the line ends at '\n' or at the end of the file; a line longer than the
 *    buffer empties the buffer and calls the invalid parameter handler (errno ERANGE), returning NULL. */

#include <stdio.h>
#include <conio.h>
#include "msvcrt.h"
#include "mtdll.h"
#include "wincon.h"
#include "wine/debug.h"

wint_t CDECL _fgetwc_nolock(FILE *file);

/* (Wine's console.c keeps its CONIN$ handle to itself; the reads here open their own for the length of the call) */
static HANDLE tcos_open_conin(void)
{
    return CreateFileA("CONIN$", GENERIC_WRITE | GENERIC_READ, FILE_SHARE_WRITE | FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
}

/* the number of characters of the line left once its "\r\n" is taken off (Microsoft's cgets.c) */
static size_t tcos_strip_line_end_a(char *string, size_t num_read, size_t room)
{
    if (num_read >= 2 && string[num_read - 2] == '\r')
        num_read -= 2;
    else if (num_read == room && num_read && string[num_read - 1] == '\r')
        num_read -= 1;      /* the "\r\n" straddles the end of the buffer */
    else if (num_read == 1 && string[0] == '\n')
        num_read = 0;       /* the '\n' left behind by such a line */
    string[num_read] = 0;
    return num_read;
}

static size_t tcos_strip_line_end_w(wchar_t *string, size_t num_read, size_t room)
{
    if (num_read >= 2 && string[num_read - 2] == '\r')
        num_read -= 2;
    else if (num_read == room && num_read && string[num_read - 1] == '\r')
        num_read -= 1;
    else if (num_read == 1 && string[0] == '\n')
        num_read = 0;
    string[num_read] = 0;
    return num_read;
}

/*********************************************************************
 *		_cgets_s (MSVCR80.@)
 */
int CDECL _cgets_s(char *string, size_t size, size_t *size_read)
{
    DWORD oldmode = 0, got = 0, room;
    HANDLE console;
    int err = 0;

    if (!MSVCRT_CHECK_PMT(string != NULL)) return EINVAL;
    if (!MSVCRT_CHECK_PMT(size > 0)) return EINVAL;
    string[0] = 0;
    if (!MSVCRT_CHECK_PMT(size_read != NULL)) return EINVAL;
    *size_read = 0;

    room = size - 1 > 0xffffffff ? 0xffffffff : (DWORD)(size - 1);
    _lock(_CONIO_LOCK);
    console = tcos_open_conin();
    if (console == INVALID_HANDLE_VALUE)
    {
        msvcrt_set_errno(GetLastError());
        err = *_errno();
    }
    else
    {
        GetConsoleMode(console, &oldmode);
        SetConsoleMode(console, ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT | ENABLE_PROCESSED_INPUT);
        if (room && !ReadConsoleA(console, string, room, &got, NULL))
        {
            msvcrt_set_errno(GetLastError());
            err = *_errno();
            string[0] = 0;
        }
        else
            *size_read = tcos_strip_line_end_a(string, got, room);
        SetConsoleMode(console, oldmode);
        CloseHandle(console);
    }
    _unlock(_CONIO_LOCK);
    return err;
}

/*********************************************************************
 *		_cgetws_s (MSVCR80.@)
 */
int CDECL _cgetws_s(wchar_t *string, size_t size, size_t *size_read)
{
    DWORD oldmode = 0, got = 0, room;
    HANDLE console;
    int err = 0;

    if (!MSVCRT_CHECK_PMT(string != NULL)) return EINVAL;
    if (!MSVCRT_CHECK_PMT(size > 0)) return EINVAL;
    string[0] = 0;
    if (!MSVCRT_CHECK_PMT(size_read != NULL)) return EINVAL;
    *size_read = 0;

    room = size - 1 > 0xffffffff ? 0xffffffff : (DWORD)(size - 1);
    _lock(_CONIO_LOCK);
    console = tcos_open_conin();
    if (console == INVALID_HANDLE_VALUE)
    {
        msvcrt_set_errno(GetLastError());
        err = *_errno();
    }
    else
    {
        GetConsoleMode(console, &oldmode);
        SetConsoleMode(console, ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT | ENABLE_PROCESSED_INPUT);
        if (room && !ReadConsoleW(console, string, room, &got, NULL))
        {
            msvcrt_set_errno(GetLastError());
            err = *_errno();
            string[0] = 0;
        }
        else
            *size_read = tcos_strip_line_end_w(string, got, room);
        SetConsoleMode(console, oldmode);
        CloseHandle(console);
    }
    _unlock(_CONIO_LOCK);
    return err;
}

/*********************************************************************
 *		_cgetws (MSVCR80.@)
 */
wchar_t* CDECL _cgetws(wchar_t *string)
{
    size_t size_read = 0;
    int err;

    if (!MSVCRT_CHECK_PMT(string != NULL)) return NULL;
    if (!MSVCRT_CHECK_PMT(string[0] > 0)) return NULL;

    err = _cgetws_s(string + 2, string[0], &size_read);
    string[1] = (wchar_t)size_read;
    return err ? NULL : string + 2;
}

/*********************************************************************
 *		_getws_s (MSVCR80.@)
 */
wchar_t* CDECL _getws_s(wchar_t *buf, size_t len)
{
    wchar_t *buf_start = buf;
    wint_t cc;

    if (!MSVCRT_CHECK_PMT(buf != NULL)) return NULL;
    if (!MSVCRT_CHECK_PMT(len != 0)) return NULL;

    _lock_file(stdin);
    for (cc = _fgetwc_nolock(stdin); len != 0 && cc != WEOF && cc != '\n'; cc = _fgetwc_nolock(stdin))
    {
        if (cc != '\r')
        {
            *buf++ = (wchar_t)cc;
            len--;
        }
    }
    _unlock_file(stdin);

    if (!len)
    {
        *buf_start = 0;
        MSVCRT_INVALID_PMT("buffer too small", ERANGE);
        return NULL;
    }
    if (cc == WEOF && buf_start == buf)
        return NULL;
    *buf = 0;
    return buf_start;
}
