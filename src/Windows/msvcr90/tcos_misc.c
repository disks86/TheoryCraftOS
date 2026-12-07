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
/* The C runtime functions of msvcr90.dll / msvcr80.dll that Wine's msvcrt lists as "@ stub" and that are neither printf, console, multibyte nor C++
 * support: heap helpers, the 32-bit-time / 64-bit-size find functions, the secure forms of _lsearch, _strerror and _umask, the thread data (ptd) and
 * fiber-local-storage helpers, port I/O, the system time, and the two fatal error reports. Each follows Microsoft's CRT of Visual C++ 2005/2008 (the
 * source file is named at each function) on top of Wine's internals: msvcrt_set_errno for the error mapping, thread_data_t for the ptd, Wine's heap,
 * find and directory functions. */

#include <stdio.h>
#include <stdlib.h>
#include <malloc.h>
#include <time.h>
#include <direct.h>
#include <sys/stat.h>
#include <corecrt_io.h>
#include "ntstatus.h"
#include "windef.h"
#include "winternl.h"
#include "msvcrt.h"
#include "mtdll.h"
#include "wine/debug.h"

extern DWORD msvcrt_tls_index;           /* main.c: the TLS slot holding the thread's thread_data_t */
extern int MSVCRT_app_type;              /* data.c: set by __set_app_type */
extern unsigned int MSVCRT__winver;      /* data.c */
extern unsigned int MSVCRT__osplatform;  /* data.c */
extern char *MSVCRT__sys_errlist[];      /* errno.c */
extern unsigned int MSVCRT__sys_nerr;    /* errno.c */

unsigned int* CDECL __p__amblksiz(void);
void CDECL _crt_debugger_hook(int reserved);
intptr_t CDECL _wfindfirst64(const wchar_t *fspec, struct _wfinddata64_t *ft);
int CDECL _wfindnext64(intptr_t hand, struct _wfinddata64_t *ft);
int CDECL _findclose(intptr_t hand);
char* CDECL _getdcwd(int drive, char *buf, int size);
wchar_t* CDECL _wgetdcwd(int drive, wchar_t *buf, int size);
void* CDECL _recalloc(void *mem, size_t num, size_t size);

/* ---- secure forms ----------------------------------------------------------------------------------------------------------------------------------- */

/*********************************************************************
 *		_lsearch_s (MSVCR80.@)
 *
 * Microsoft's lsearch.c: the linear search of _lsearch with a context for the comparison; the key is appended when it is not found.
 */
void* CDECL _lsearch_s(const void *key, void *base, unsigned int *num, unsigned int width,
                       int (__cdecl *compare)(void *, const void *, const void *), void *context)
{
    unsigned int i;
    char *place = base;

    if (!MSVCRT_CHECK_PMT(key != NULL)) return NULL;
    if (!MSVCRT_CHECK_PMT(num != NULL)) return NULL;
    if (!MSVCRT_CHECK_PMT(base != NULL)) return NULL;
    if (!MSVCRT_CHECK_PMT(width > 0)) return NULL;
    if (!MSVCRT_CHECK_PMT(compare != NULL)) return NULL;

    for (i = 0; i < *num; i++, place += width)
        if (!compare(context, key, place)) return place;

    memcpy(place, key, width);
    (*num)++;
    return place;
}

/*********************************************************************
 *		_strerror_s (MSVCR80.@)
 *
 * The message of _strerror ("<message>: <text of errno>\n", or "<text of errno>\n" without a message) in a buffer of the caller's. As Microsoft's
 * strerror.c, the parts are cut to what fits: the caller's message leaves room for ": \n" and the NUL, the system text for "\n" and the NUL.
 */
int CDECL _strerror_s(char *buffer, size_t size, const char *message)
{
    int err = *_errno();
    const char *text;
    size_t len = 0, n;

    if (!MSVCRT_CHECK_PMT(buffer != NULL)) return EINVAL;
    if (!MSVCRT_CHECK_PMT(size > 0)) return EINVAL;

    if (err < 0 || err > (int)MSVCRT__sys_nerr) err = MSVCRT__sys_nerr;
    text = MSVCRT__sys_errlist[err];
    buffer[0] = 0;

    if (message && *message && size > 4)
    {
        n = strnlen(message, size - 4);
        memcpy(buffer, message, n);
        memcpy(buffer + n, ": ", 2);
        len = n + 2;
    }
    if (size - len > 2)
    {
        n = strnlen(text, size - len - 2);
        memcpy(buffer + len, text, n);
        len += n;
    }
    if (size - len > 1)
        buffer[len++] = '\n';
    buffer[len] = 0;
    return 0;
}

/*********************************************************************
 *		_umask_s (MSVCR80.@)
 *
 * Microsoft's umask.c: the old mask goes to *oldmode; only _S_IREAD and _S_IWRITE may be set.
 */
int CDECL _umask_s(int mode, int *oldmode)
{
    int old;

    if (!MSVCRT_CHECK_PMT(oldmode != NULL)) return EINVAL;
    old = _umask(0);
    _umask(old);
    *oldmode = old;
    if (!MSVCRT_CHECK_PMT((mode & ~(_S_IREAD | _S_IWRITE)) == 0)) return EINVAL;
    _umask(mode & (_S_IREAD | _S_IWRITE));
    return 0;
}

/* ---- directories ------------------------------------------------------------------------------------------------------------------------------------ */

/* (a time that does not fit in 32 bits is -1, as Microsoft's __time32_t conversions give it) */
static __time32_t tcos_time32(__time64_t t)
{
    return (t < 0 || t > 0x7fffffff) ? -1 : (__time32_t)t;
}

static void tcos_wfd64_to_wfd32i64(const struct _wfinddata64_t *in, struct _wfinddata32i64_t *out)
{
    out->attrib = in->attrib;
    out->time_create = tcos_time32(in->time_create);
    out->time_access = tcos_time32(in->time_access);
    out->time_write = tcos_time32(in->time_write);
    out->size = in->size;
    memcpy(out->name, in->name, sizeof(out->name));
}

static BOOL tcos_wfd64_to_fd32i64(const struct _wfinddata64_t *in, struct _finddata32i64_t *out)
{
    out->attrib = in->attrib;
    out->time_create = tcos_time32(in->time_create);
    out->time_access = tcos_time32(in->time_access);
    out->time_write = tcos_time32(in->time_write);
    out->size = in->size;
    return convert_wcs_to_acp_utf8(in->name, out->name, ARRAY_SIZE(out->name)) != 0;
}

#if _MSVCR_VER >= 80      /* (for msvcrt.dll, also built from these sources, its headers make these names those of its own _findfirsti64 ...) */
/*********************************************************************
 *		_wfindfirst32i64 (MSVCR80.@)
 */
intptr_t CDECL _wfindfirst32i64(const wchar_t *fspec, struct _wfinddata32i64_t *ft)
{
    struct _wfinddata64_t wfd;
    intptr_t ret = _wfindfirst64(fspec, &wfd);

    if (ret != -1) tcos_wfd64_to_wfd32i64(&wfd, ft);
    return ret;
}

/*********************************************************************
 *		_wfindnext32i64 (MSVCR80.@)
 */
int CDECL _wfindnext32i64(intptr_t hand, struct _wfinddata32i64_t *ft)
{
    struct _wfinddata64_t wfd;
    int ret = _wfindnext64(hand, &wfd);

    if (!ret) tcos_wfd64_to_wfd32i64(&wfd, ft);
    return ret;
}

/*********************************************************************
 *		_findfirst32i64 (MSVCR80.@)
 */
intptr_t CDECL _findfirst32i64(const char *fspec, struct _finddata32i64_t *ft)
{
    struct _wfinddata64_t wfd;
    wchar_t *fspecW = NULL;
    intptr_t ret;

    if (fspec && !(fspecW = wstrdupa_utf8(fspec))) return -1;
    ret = _wfindfirst64(fspecW, &wfd);
    free(fspecW);
    if (ret != -1 && !tcos_wfd64_to_fd32i64(&wfd, ft))
    {
        _findclose(ret);
        return -1;
    }
    return ret;
}

/*********************************************************************
 *		_findnext32i64 (MSVCR80.@)
 */
int CDECL _findnext32i64(intptr_t hand, struct _finddata32i64_t *ft)
{
    struct _wfinddata64_t wfd;
    int ret = _wfindnext64(hand, &wfd);

    if (!ret && !tcos_wfd64_to_fd32i64(&wfd, ft)) ret = -1;
    return ret;
}

#endif

/*********************************************************************
 *		_getdcwd_nolock (MSVCR80.@)
 *
 * _getdcwd without taking the environment lock: Wine's _getdcwd takes none, the system call keeps the current directories consistent.
 */
char* CDECL _getdcwd_nolock(int drive, char *buf, int size)
{
    return _getdcwd(drive, buf, size);
}

/*********************************************************************
 *		_wgetdcwd_nolock (MSVCR80.@)
 */
wchar_t* CDECL _wgetdcwd_nolock(int drive, wchar_t *buf, int size)
{
    return _wgetdcwd(drive, buf, size);
}

/* ---- heap ------------------------------------------------------------------------------------------------------------------------------------------- */

/* malloc.h's _malloca markers: _malloca puts one before the block it returns, to tell _freea whether the block is on the heap or on the stack */
#ifdef _WIN64
#define TCOS_ALLOCA_S_MARKER_SIZE 16
#else
#define TCOS_ALLOCA_S_MARKER_SIZE 8
#endif
#define TCOS_ALLOCA_S_HEAP_MARKER 0xDDDD
#undef _freea      /* (Wine's malloc.h makes _malloca / _freea malloc / free, without the markers) */

/*********************************************************************
 *		_freea (MSVCR80.@)
 *
 * Frees a block from _malloca: one that _malloca took from the heap (its marker says so) goes back to it, one on the stack is left alone.
 */
void CDECL _freea(void *ptr)
{
    if (ptr)
    {
        unsigned int *marker = (unsigned int *)((char *)ptr - TCOS_ALLOCA_S_MARKER_SIZE);

        if (*marker == TCOS_ALLOCA_S_HEAP_MARKER) free(marker);
    }
}

/*********************************************************************
 *		_freea_s (MSVCR80.@)
 *
 * The name _freea had in the first releases of Visual C++ 2005; the same function.
 */
void CDECL _freea_s(void *ptr)
{
    _freea(ptr);
}

/* Microsoft's crtheap.c: the CRT's internal allocations wait for memory to come free, a second more each time, until _maxwait milliseconds have passed
 * (0, the default, gives up at once). */
static unsigned long tcos_malloc_crt_max_wait;

/* (whether to try again after a failed allocation; *wait is the pause before the next try) */
static BOOL tcos_crt_wait(unsigned long *wait)
{
    unsigned long max_wait = tcos_malloc_crt_max_wait;

    if (!max_wait || *wait > max_wait) return FALSE;
    Sleep(*wait);
    *wait += 1000;
    return *wait <= max_wait;
}

/*********************************************************************
 *		_set_malloc_crt_max_wait (MSVCR80.@)
 */
unsigned long CDECL _set_malloc_crt_max_wait(unsigned long newvalue)
{
    return InterlockedExchange((LONG *)&tcos_malloc_crt_max_wait, newvalue);
}

/*********************************************************************
 *		@_calloc_crt@8 (MSVCR80.@)
 */
void* __fastcall tcos_calloc_crt(size_t count, size_t size)
{
    unsigned long wait = 0;
    void *ret;

    do ret = calloc(count, size);
    while (!ret && tcos_crt_wait(&wait));
    return ret;
}

/*********************************************************************
 *		@_realloc_crt@8 (MSVCR80.@)
 */
void* __fastcall tcos_realloc_crt(void *ptr, size_t size)
{
    unsigned long wait = 0;
    void *ret;

    do ret = realloc(ptr, size);
    while (!ret && size && tcos_crt_wait(&wait));
    return ret;
}

#if _MSVCR_VER >= 80      /* (msvcrt.dll, built from these sources too, has no _recalloc) */
/*********************************************************************
 *		_recalloc_crt (MSVCR80.@)
 */
void* CDECL _recalloc_crt(void *ptr, size_t count, size_t size)
{
    unsigned long wait = 0;
    void *ret;

    do ret = _recalloc(ptr, count, size);
    while (!ret && count && size && tcos_crt_wait(&wait));
    return ret;
}
#endif

/*********************************************************************
 *		_get_amblksiz (MSVCR80.@)
 *
 * The granularity in which the heap grows (amblksiz.c).
 */
int CDECL _get_amblksiz(size_t *value)
{
    if (!MSVCRT_CHECK_PMT(value != NULL)) return EINVAL;
    *value = *__p__amblksiz();
    return 0;
}

/*********************************************************************
 *		_set_amblksiz (MSVCR80.@)
 */
int CDECL _set_amblksiz(size_t value)
{
    if (!MSVCRT_CHECK_PMT(value != 0)) return EINVAL;
    if (!MSVCRT_CHECK_PMT(value <= UINT_MAX)) return EINVAL;
    *__p__amblksiz() = (unsigned int)value;
    return 0;
}

/*********************************************************************
 *		_heapused (MSVCRT.@)
 *
 * Microsoft's heapused.c: the 16-bit heap statistics have no meaning on the Win32 heap; the function reports ENOSYS and returns 0 on every version
 * of Windows.
 */
size_t CDECL _heapused(size_t *used, size_t *commit)
{
    *_errno() = ENOSYS;
    return 0;
}

/* ---- errors and system information ----------------------------------------------------------------------------------------------------------------- */

/*********************************************************************
 *		_dosmaperr (MSVCR80.@)
 *
 * Sets _doserrno to a system error and errno to its C equivalent, with the table of Microsoft's dosmap.c: the errors it lists map as shown,
 * ERROR_WRITE_PROTECT .. ERROR_SHARING_BUFFER_EXCEEDED give EACCES, ERROR_INVALID_STARTING_CODESEG .. ERROR_INFLOOP_IN_RELOC_CHAIN give ENOEXEC,
 * and everything else gives EINVAL.
 */
static const struct
{
    unsigned short oserror;
    unsigned char  crterror;
} tcos_dosmap[] =
{
    { ERROR_INVALID_FUNCTION,       EINVAL    },
    { ERROR_FILE_NOT_FOUND,         ENOENT    },
    { ERROR_PATH_NOT_FOUND,         ENOENT    },
    { ERROR_TOO_MANY_OPEN_FILES,    EMFILE    },
    { ERROR_ACCESS_DENIED,          EACCES    },
    { ERROR_INVALID_HANDLE,         EBADF     },
    { ERROR_ARENA_TRASHED,          ENOMEM    },
    { ERROR_NOT_ENOUGH_MEMORY,      ENOMEM    },
    { ERROR_INVALID_BLOCK,          ENOMEM    },
    { ERROR_BAD_ENVIRONMENT,        E2BIG     },
    { ERROR_BAD_FORMAT,             ENOEXEC   },
    { ERROR_INVALID_ACCESS,         EINVAL    },
    { ERROR_INVALID_DATA,           EINVAL    },
    { ERROR_INVALID_DRIVE,          ENOENT    },
    { ERROR_CURRENT_DIRECTORY,      EACCES    },
    { ERROR_NOT_SAME_DEVICE,        EXDEV     },
    { ERROR_NO_MORE_FILES,          ENOENT    },
    { ERROR_LOCK_VIOLATION,         EACCES    },
    { ERROR_BAD_NETPATH,            ENOENT    },
    { ERROR_NETWORK_ACCESS_DENIED,  EACCES    },
    { ERROR_BAD_NET_NAME,           ENOENT    },
    { ERROR_FILE_EXISTS,            EEXIST    },
    { ERROR_CANNOT_MAKE,            EACCES    },
    { ERROR_FAIL_I24,               EACCES    },
    { ERROR_INVALID_PARAMETER,      EINVAL    },
    { ERROR_NO_PROC_SLOTS,          EAGAIN    },
    { ERROR_DRIVE_LOCKED,           EACCES    },
    { ERROR_BROKEN_PIPE,            EPIPE     },
    { ERROR_DISK_FULL,              ENOSPC    },
    { ERROR_INVALID_TARGET_HANDLE,  EBADF     },
    { ERROR_WAIT_NO_CHILDREN,       ECHILD    },
    { ERROR_CHILD_NOT_COMPLETE,     ECHILD    },
    { ERROR_DIRECT_ACCESS_HANDLE,   EBADF     },
    { ERROR_NEGATIVE_SEEK,          EINVAL    },
    { ERROR_SEEK_ON_DEVICE,         EACCES    },
    { ERROR_DIR_NOT_EMPTY,          ENOTEMPTY },
    { ERROR_NOT_LOCKED,             EACCES    },
    { ERROR_BAD_PATHNAME,           ENOENT    },
    { ERROR_MAX_THRDS_REACHED,      EAGAIN    },
    { ERROR_LOCK_FAILED,            EACCES    },
    { ERROR_ALREADY_EXISTS,         EEXIST    },
    { ERROR_FILENAME_EXCED_RANGE,   ENOENT    },
    { ERROR_NESTING_NOT_ALLOWED,    EAGAIN    },
    { ERROR_NOT_ENOUGH_QUOTA,       ENOMEM    },
};

void CDECL _dosmaperr(__msvcrt_ulong oserror)
{
    unsigned int i;

    *__doserrno() = oserror;
    for (i = 0; i < ARRAY_SIZE(tcos_dosmap); i++)
    {
        if (tcos_dosmap[i].oserror == oserror)
        {
            *_errno() = tcos_dosmap[i].crterror;
            return;
        }
    }
    if (oserror >= ERROR_WRITE_PROTECT && oserror <= ERROR_SHARING_BUFFER_EXCEEDED)
        *_errno() = EACCES;
    else if (oserror >= ERROR_INVALID_STARTING_CODESEG && oserror <= ERROR_INFLOOP_IN_RELOC_CHAIN)
        *_errno() = ENOEXEC;
    else
        *_errno() = EINVAL;
}

/*********************************************************************
 *		__get_app_type (MSVCR80.@)
 */
int CDECL __get_app_type(void)
{
    return MSVCRT_app_type;
}

/*********************************************************************
 *		_get_winver (MSVCR80.@)
 */
int CDECL _get_winver(unsigned int *value)
{
    if (!MSVCRT_CHECK_PMT(value != NULL)) return EINVAL;
    *value = MSVCRT__winver;
    return 0;
}

/*********************************************************************
 *		__p__osplatform (MSVCR80.@)
 */
unsigned int* CDECL __p__osplatform(void)
{
    return &MSVCRT__osplatform;
}

/*********************************************************************
 *		_getsystime (MSVCRT.@)
 *
 * Microsoft's systime.c: the local time into *tm (normalised by mktime, which fills tm_wday, tm_yday and tm_isdst); returns the milliseconds.
 */
unsigned int CDECL _getsystime(struct tm *tm)
{
    SYSTEMTIME st;

    if (!MSVCRT_CHECK_PMT(tm != NULL)) return 0;
    GetLocalTime(&st);
    tm->tm_isdst = -1;
    tm->tm_sec = st.wSecond;
    tm->tm_min = st.wMinute;
    tm->tm_hour = st.wHour;
    tm->tm_mday = st.wDay;
    tm->tm_mon = st.wMonth - 1;
    tm->tm_year = st.wYear - 1900;
    tm->tm_wday = st.wDayOfWeek;
    _mktime64(tm);
    return st.wMilliseconds;
}

/*********************************************************************
 *		_setsystime (MSVCRT.@)
 *
 * Sets the local time from *tm and ms; returns 0, or the system error (with errno set from it) when the time cannot be set (it needs the
 * SE_SYSTEMTIME_NAME privilege).
 */
unsigned int CDECL _setsystime(struct tm *tm, unsigned int ms)
{
    SYSTEMTIME st;
    DWORD err;

    if (!MSVCRT_CHECK_PMT(tm != NULL)) return EINVAL;
    st.wYear = tm->tm_year + 1900;
    st.wMonth = tm->tm_mon + 1;
    st.wDay = tm->tm_mday;
    st.wDayOfWeek = tm->tm_wday;
    st.wHour = tm->tm_hour;
    st.wMinute = tm->tm_min;
    st.wSecond = tm->tm_sec;
    st.wMilliseconds = ms;
    if (SetLocalTime(&st)) return 0;
    err = GetLastError();
    msvcrt_set_errno(err);
    return err;
}

/* ---- port I/O --------------------------------------------------------------------------------------------------------------------------------------- */

#ifdef __i386__
/* Microsoft's inp.asm / outp.asm: the in and out instructions themselves. They are privileged: in a user-mode process (I/O privilege level 0, no I/O
 * permission bitmap) Windows raises EXCEPTION_PRIV_INSTRUCTION, and so does this OS. They are executed here all the same, so that a program that has
 * been given port access, or that catches the exception, sees exactly what it sees on Windows. */

/*********************************************************************
 *		_inp (MSVCRT.@)
 */
int CDECL _inp(unsigned short port)
{
    unsigned char value;

    __asm__ __volatile__("inb %w1, %b0" : "=a"(value) : "Nd"(port));
    return value;
}

/*********************************************************************
 *		_inpw (MSVCRT.@)
 */
unsigned short CDECL _inpw(unsigned short port)
{
    unsigned short value;

    __asm__ __volatile__("inw %w1, %w0" : "=a"(value) : "Nd"(port));
    return value;
}

/*********************************************************************
 *		_inpd (MSVCRT.@)
 */
__msvcrt_ulong CDECL _inpd(unsigned short port)
{
    unsigned int value;

    __asm__ __volatile__("inl %w1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

/*********************************************************************
 *		_outp (MSVCRT.@)
 */
int CDECL _outp(unsigned short port, int value)
{
    __asm__ __volatile__("outb %b0, %w1" : : "a"((unsigned char)value), "Nd"(port));
    return value;
}

/*********************************************************************
 *		_outpw (MSVCRT.@)
 */
unsigned short CDECL _outpw(unsigned short port, unsigned short value)
{
    __asm__ __volatile__("outw %w0, %w1" : : "a"(value), "Nd"(port));
    return value;
}

/*********************************************************************
 *		_outpd (MSVCRT.@)
 */
__msvcrt_ulong CDECL _outpd(unsigned short port, __msvcrt_ulong value)
{
    __asm__ __volatile__("outl %0, %w1" : : "a"((unsigned int)value), "Nd"(port));
    return value;
}
#endif

/* ---- thread data ------------------------------------------------------------------------------------------------------------------------------------ */

/* Microsoft's tidtable.c keeps the thread data (ptd) in a fiber-local-storage slot (__flsindex), read through FlsGetValue, or on systems without FLS
 * through TlsGetValue (__fls_getvalue is whichever of the two the CRT uses); a second, thread-local slot (__getvalueindex) caches that getter. This CRT
 * keeps the ptd, Wine's thread_data_t, in the thread-local slot msvcrt_tls_index, so __get_flsindex gives that slot and __fls_getvalue /
 * __fls_setvalue are TlsGetValue / TlsSetValue: the configuration Microsoft's CRT has without FLS. */

/*********************************************************************
 *		__get_flsindex (MSVCR80.@)
 */
__msvcrt_ulong CDECL __get_flsindex(void)
{
    return msvcrt_tls_index;
}

/*********************************************************************
 *		___fls_getvalue@4 (MSVCR80.@)  __fls_getvalue (x86_64)
 */
void* WINAPI tcos_fls_getvalue(DWORD index)
{
    return TlsGetValue(index);
}

/*********************************************************************
 *		___fls_setvalue@8 (MSVCR80.@)  __fls_setvalue (x86_64)
 */
BOOL WINAPI tcos_fls_setvalue(DWORD index, void *value)
{
    return TlsSetValue(index, value);
}

static LONG tcos_getvalue_index = TLS_OUT_OF_INDEXES;

/*********************************************************************
 *		__get_tlsindex (MSVCR80.@)
 *
 * The thread-local slot in which __set_flsgetvalue caches the getter of the ptd slot (made on first use).
 */
__msvcrt_ulong CDECL __get_tlsindex(void)
{
    LONG index = tcos_getvalue_index;

    if (index == (LONG)TLS_OUT_OF_INDEXES)
    {
        LONG made = TlsAlloc();

        if (made == (LONG)TLS_OUT_OF_INDEXES) return TLS_OUT_OF_INDEXES;
        index = InterlockedCompareExchange(&tcos_getvalue_index, made, TLS_OUT_OF_INDEXES);
        if (index != (LONG)TLS_OUT_OF_INDEXES)
            TlsFree(made);      /* another thread made the slot first */
        else
            index = made;
    }
    return index;
}

typedef void* (WINAPI *tcos_flsgetvalue_func)(DWORD);

/*********************************************************************
 *		__set_flsgetvalue (MSVCR80.@)
 *
 * Returns the getter of the ptd slot (__fls_getvalue), and caches it in this thread's __get_tlsindex slot when it is not there yet.
 */
tcos_flsgetvalue_func CDECL __set_flsgetvalue(void)
{
    DWORD index = __get_tlsindex();
    tcos_flsgetvalue_func getter;

    if (index == TLS_OUT_OF_INDEXES) return tcos_fls_getvalue;
    getter = TlsGetValue(index);
    if (!getter)
    {
        getter = tcos_fls_getvalue;
        TlsSetValue(index, getter);
    }
    return getter;
}

/* (Wine's grab_locinfo of locale.c, which it keeps to itself: one more reference to each part of a locale) */
static void tcos_grab_locinfo(pthreadlocinfo locinfo)
{
    int i;

    InterlockedIncrement((LONG *)&locinfo->refcount);
    for (i = LC_MIN + 1; i <= LC_MAX; i++)
    {
        InterlockedIncrement((LONG *)locinfo->lc_category[i].refcount);
        if (locinfo->lc_category[i].wrefcount)
            InterlockedIncrement((LONG *)locinfo->lc_category[i].wrefcount);
    }
    if (locinfo->lconv_intl_refcount)
        InterlockedIncrement((LONG *)locinfo->lconv_intl_refcount);
    if (locinfo->lconv_num_refcount)
        InterlockedIncrement((LONG *)locinfo->lconv_num_refcount);
    if (locinfo->lconv_mon_refcount)
        InterlockedIncrement((LONG *)locinfo->lconv_mon_refcount);
    if (locinfo->ctype1_refcount)
        InterlockedIncrement((LONG *)locinfo->ctype1_refcount);
    InterlockedIncrement(&locinfo->lc_time_curr->refcount);
}

/*********************************************************************
 *		_initptd (MSVCR80.@)
 *
 * Microsoft's tidtable.c: fills in a thread data block that the caller allocated (zeroed): the seed of rand, the C locale cache, and references to
 * the given locale (the global one when it is NULL) and the global multibyte code page. As in Microsoft's CRT, a thread in the global locale mode
 * moves to the global locale when that changes.
 */
void CDECL _initptd(thread_data_t *ptd, pthreadlocinfo locinfo)
{
    ptd->random_seed = 1;
    ptd->thread_errno = 0;
    ptd->cached_locale[0] = 'C';
    ptd->cached_locale[1] = 0;

    _lock(_MB_CP_LOCK);
    ptd->mbcinfo = MSVCRT_locale->mbcinfo;
    InterlockedIncrement(&ptd->mbcinfo->refcount);
    _unlock(_MB_CP_LOCK);

    _lock(_SETLOCALE_LOCK);
    ptd->locinfo = locinfo ? locinfo : MSVCRT_locale->locinfo;
    tcos_grab_locinfo(ptd->locinfo);
    _unlock(_SETLOCALE_LOCK);
    ptd->locale_flags = LOCALE_FREE;
}

/*********************************************************************
 *		_freefls (MSVCR80.@)
 *
 * Microsoft's tidtable.c: the FLS callback that frees a thread data block, the buffers it holds and its references to the locale. A block of this
 * CRT's own (the calling thread's) goes back to the heap it came from and leaves the thread's slot; any other block is one the caller made with
 * _calloc_crt and goes back to the CRT heap, as in Microsoft's CRT.
 */
void WINAPI _freefls(void *data)
{
    thread_data_t *ptd = data;

    if (!ptd) return;
    free(ptd->efcvt_buffer);
    free(ptd->asctime_buffer);
    free(ptd->wasctime_buffer);
    free(ptd->strerror_buffer);
    free(ptd->wcserror_buffer);
    free(ptd->time_buffer);
    free(ptd->tmpnam_buffer);
    free(ptd->wtmpnam_buffer);
    if (ptd->locale_flags & LOCALE_FREE)
    {
        free_locinfo(ptd->locinfo);
        free_mbcinfo(ptd->mbcinfo);
    }
    if (TlsGetValue(msvcrt_tls_index) == ptd)
    {
        TlsSetValue(msvcrt_tls_index, NULL);
        HeapFree(GetProcessHeap(), 0, ptd);
    }
    else
        free(ptd);
}

#ifdef __x86_64__
/* The image bases that the C++ exception handling of Microsoft's x64 CRT resolves RVAs against: that of the function handling the exception and that of
 * the module that threw it. Microsoft keeps them in the ptd (_ImageBase and _ThrowImageBase, after _pFrameInfoChain); here they are the matching
 * reserved slots of thread_data_t. */
#define TCOS_PTD_IMAGE_BASE       3
#define TCOS_PTD_THROW_IMAGE_BASE 4

/*********************************************************************
 *		_GetImageBase (MSVCR80.@)
 */
ULONG_PTR CDECL _GetImageBase(void)
{
    return (ULONG_PTR)msvcrt_get_thread_data()->unk8[TCOS_PTD_IMAGE_BASE];
}

/*********************************************************************
 *		_SetImageBase (MSVCR80.@)
 */
void CDECL _SetImageBase(ULONG_PTR base)
{
    msvcrt_get_thread_data()->unk8[TCOS_PTD_IMAGE_BASE] = (void *)base;
}

/*********************************************************************
 *		_GetThrowImageBase (MSVCR80.@)
 */
ULONG_PTR CDECL _GetThrowImageBase(void)
{
    return (ULONG_PTR)msvcrt_get_thread_data()->unk8[TCOS_PTD_THROW_IMAGE_BASE];
}

/*********************************************************************
 *		_SetThrowImageBase (MSVCR80.@)
 */
void CDECL _SetThrowImageBase(ULONG_PTR base)
{
    msvcrt_get_thread_data()->unk8[TCOS_PTD_THROW_IMAGE_BASE] = (void *)base;
}
#endif

/* ---- fatal error reports ---------------------------------------------------------------------------------------------------------------------------- */

#define TCOS_CRT_DEBUGGER_GSFAILURE        1
#define TCOS_CRT_DEBUGGER_INVALIDPARAMETER 2

/* Reports a fatal error as Microsoft's CRT of Visual C++ 2005/2008 does (gs_report.c, invarg.c): an exception record describing it, with the context of
 * the caller, goes to UnhandledExceptionFilter (any filter of the program's is removed first, so that Windows Error Reporting or the debugger set up
 * with AeDebug sees it), and the process ends with the status. */
static void DECLSPEC_NORETURN tcos_fatal_report(DWORD code, DWORD flags, DWORD status, void *address, int hook)
{
    EXCEPTION_RECORD record;
    CONTEXT context;
    EXCEPTION_POINTERS pointers = { &record, &context };
    BOOL debugger = IsDebuggerPresent();
    LONG ret;

    memset(&context, 0, sizeof(context));
    RtlCaptureContext(&context);
#ifdef __x86_64__
    context.Rip = (ULONG_PTR)address;
#else
    context.Eip = (ULONG_PTR)address;
#endif
    memset(&record, 0, sizeof(record));
    record.ExceptionCode = code;
    record.ExceptionFlags = flags;
    record.ExceptionAddress = address;

#if _MSVCR_VER >= 80      /* (msvcrt.dll has no _crt_debugger_hook) */
    if (hook == TCOS_CRT_DEBUGGER_GSFAILURE) _crt_debugger_hook(hook);
#endif
    SetUnhandledExceptionFilter(NULL);
    ret = UnhandledExceptionFilter(&pointers);
#if _MSVCR_VER >= 80
    if (!debugger && (hook == TCOS_CRT_DEBUGGER_GSFAILURE || ret == EXCEPTION_CONTINUE_SEARCH))
        _crt_debugger_hook(hook);
#endif
    TerminateProcess(GetCurrentProcess(), status);
    for (;;) ExitProcess(status);      /* (TerminateProcess of the own process does not return) */
}

/*********************************************************************
 *		__report_gsfailure (MSVCR80.@)
 *
 * Called by the /GS check of a function whose stack cookie was overwritten: the process ends with STATUS_STACK_BUFFER_OVERRUN, reported as a
 * non-continuable exception of that code at the caller.
 */
void __cdecl DECLSPEC_NORETURN __report_gsfailure(void)
{
    tcos_fatal_report(STATUS_STACK_BUFFER_OVERRUN, EXCEPTION_NONCONTINUABLE, STATUS_STACK_BUFFER_OVERRUN,
                      __builtin_return_address(0), TCOS_CRT_DEBUGGER_GSFAILURE);
    for (;;) ;
}

/*********************************************************************
 *		_invoke_watson (MSVCR80.@)
 *
 * The end of a program after an invalid parameter (the default invalid parameter handler of Microsoft's CRT): reported as STATUS_INVALID_PARAMETER at
 * the caller, the process ends with STATUS_INVALID_CRUNTIME_PARAMETER.
 */
void __cdecl DECLSPEC_NORETURN _invoke_watson(const wchar_t *expr, const wchar_t *func, const wchar_t *file, unsigned int line, uintptr_t reserved)
{
    tcos_fatal_report(STATUS_INVALID_PARAMETER, 0, STATUS_INVALID_CRUNTIME_PARAMETER,
                      __builtin_return_address(0), TCOS_CRT_DEBUGGER_INVALIDPARAMETER);
    for (;;) ;
}
