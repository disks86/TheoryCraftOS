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
/* The exports of Windows' msvcrt.dll that Wine's msvcrt.spec leaves out (its "# stub" lines) or does not list, and that no other file here has:
 *
 * - The debug-report and debug-heap interface of <crtdbg.h> (_CrtDbgReport, _CrtSetReportMode, _malloc_dbg, ...). msvcrt.dll is a release C runtime:
 *   it keeps no debug headers around its heap blocks, so the _dbg allocators are the ordinary ones (what <crtdbg.h> makes of them without _DEBUG), a
 *   pointer is never a debug block (_CrtIsMemoryBlock FALSE, _CrtReportBlockType -1), and a memory state has no blocks in it. The reports themselves work
 *   as in Microsoft's dbgrpt.c: the modes, files and hooks are kept per report type and a report goes to the debugger, a file or a message box.
 * - _fileinfo and its accessors, _chvalidator, _winput_s / _woutput_s (in scanf.c and here), and on i386 _CallMemberFunction0/1/2 and the SSE2 square
 *   root of the /fp:precise math helpers.
 * The other names of that list are mapped to existing functions by tcos_exports_msvcrt.spec. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include <mbstring.h>
#include <signal.h>
#include "windef.h"
#include "winbase.h"
#include "winuser.h"
#include "msvcrt.h"
#include "mtdll.h"
#include "wine/asm.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(msvcrt);

/* ---- _fileinfo -------------------------------------------------------------------------------------------------------------------------------------- */

/* Microsoft's C runtime has it to choose whether the open files are described to a child process in its environment (the _C_FILE_INFO variable of the
 * MS-DOS runtime). The Win32 runtime always passes them in STARTUPINFO's lpReserved2 (process.c), so the value is kept for the program to read back. */
int MSVCRT__fileinfo = 0;

/*********************************************************************
 *		__p__fileinfo (MSVCRT.@)
 */
int* CDECL __p__fileinfo(void)
{
    return &MSVCRT__fileinfo;
}

/*********************************************************************
 *		_get_fileinfo (MSVCRT.@)
 */
errno_t CDECL _get_fileinfo(int *value)
{
    if (!MSVCRT_CHECK_PMT(value != NULL)) return EINVAL;
    *value = MSVCRT__fileinfo;
    return 0;
}

/*********************************************************************
 *		_set_fileinfo (MSVCRT.@)
 */
errno_t CDECL _set_fileinfo(int value)
{
    MSVCRT__fileinfo = value;
    return 0;
}

/* ---- _chvalidator ----------------------------------------------------------------------------------------------------------------------------------- */

/*********************************************************************
 *		_chvalidator (MSVCRT.@)
 *
 * The debug form of the character classification macros (Microsoft's ctype.h with _DEBUG): the class bits of c, which must be EOF or an unsigned char.
 */
int CDECL _chvalidator(int c, int mask)
{
    return _isctype(c, mask);
}

/*********************************************************************
 *		_chvalidator_l (MSVCRT.@)
 */
int CDECL _chvalidator_l(_locale_t locale, int c, int mask)
{
    return _isctype_l(c, mask, locale);
}

/* ---- the debug reports (Microsoft's dbgrpt.c) ------------------------------------------------------------------------------------------------------- */

#define CRT_WARN   0
#define CRT_ERROR  1
#define CRT_ASSERT 2
#define CRT_ERRCNT 3
#define CRTDBG_MODE_FILE   0x1
#define CRTDBG_MODE_DEBUG  0x2
#define CRTDBG_MODE_WNDW   0x4
#define CRTDBG_REPORT_MODE (-1)
#define CRTDBG_INVALID_HFILE ((HANDLE)(INT_PTR)-1)
#define CRTDBG_HFILE_ERROR   ((HANDLE)(INT_PTR)-2)
#define CRTDBG_FILE_STDOUT   ((HANDLE)(INT_PTR)-4)
#define CRTDBG_FILE_STDERR   ((HANDLE)(INT_PTR)-5)
#define CRTDBG_REPORT_FILE   ((HANDLE)(INT_PTR)-6)
#define CRT_RPTHOOK_INSTALL 0
#define CRT_RPTHOOK_REMOVE  1
#define CRTDBG_REPORT_FLAG  (-1)
#define CRTDBG_ALLOC_MEM_DF 0x01
#define MAX_REPORT 4096

typedef int (__cdecl *report_hook)(int type, char *message, int *ret);
typedef int (__cdecl *report_hookw)(int type, wchar_t *message, int *ret);
typedef int (__cdecl *alloc_hook)(int type, void *data, size_t size, int block_type, long request, const unsigned char *file, int line);
typedef void (__cdecl *dump_client)(void *data, size_t size);

struct hook_node
{
    struct hook_node *next;
    report_hook hook;
};

static int report_modes[CRT_ERRCNT] = { CRTDBG_MODE_DEBUG, CRTDBG_MODE_WNDW, CRTDBG_MODE_WNDW };
static HANDLE report_files[CRT_ERRCNT] = { CRTDBG_INVALID_HFILE, CRTDBG_INVALID_HFILE, CRTDBG_INVALID_HFILE };
void CDECL _CrtDbgBreak(void);
static report_hook single_hook;
static struct hook_node *hooks;          /* _CrtSetReportHook2's list, the last installed first */
static alloc_hook allocation_hook;
static dump_client client_dump;
static CRITICAL_SECTION report_cs;
static CRITICAL_SECTION_DEBUG report_cs_debug =
{
    0, 0, &report_cs,
    { &report_cs_debug.ProcessLocksList, &report_cs_debug.ProcessLocksList },
      0, 0, { (DWORD_PTR)(__FILE__ ": report_cs") }
};
static CRITICAL_SECTION report_cs = { &report_cs_debug, -1, 0, 0, 0, 0 };

/* the data of <crtdbg.h> */
int MSVCRT__crtDbgFlag = CRTDBG_ALLOC_MEM_DF;
long MSVCRT__crtBreakAlloc = -1;
long MSVCRT__crtAssertBusy = -1;

/*********************************************************************
 *		_CrtSetReportMode (MSVCRT.@)
 */
int CDECL _CrtSetReportMode(int type, int mode)
{
    int old;

    if (!MSVCRT_CHECK_PMT(type >= 0 && type < CRT_ERRCNT)) return -1;
    if (mode == CRTDBG_REPORT_MODE) return report_modes[type];
    if (!MSVCRT_CHECK_PMT(!(mode & ~(CRTDBG_MODE_FILE | CRTDBG_MODE_DEBUG | CRTDBG_MODE_WNDW)))) return -1;
    old = report_modes[type];
    report_modes[type] = mode;
    return old;
}

/*********************************************************************
 *		_CrtSetReportFile (MSVCRT.@)
 */
HANDLE CDECL _CrtSetReportFile(int type, HANDLE file)
{
    HANDLE old;

    if (!MSVCRT_CHECK_PMT(type >= 0 && type < CRT_ERRCNT)) return CRTDBG_HFILE_ERROR;
    old = report_files[type];
    if (file != CRTDBG_REPORT_FILE) report_files[type] = file;
    return old;
}

/*********************************************************************
 *		_CrtSetReportHook (MSVCRT.@)
 */
report_hook CDECL _CrtSetReportHook(report_hook hook)
{
    report_hook old = single_hook;

    single_hook = hook;
    return old;
}

/*********************************************************************
 *		_CrtSetReportHook2 (MSVCRT.@)
 *
 * Installs or removes a hook of the list; the number of hooks in the list after that, or -1 if the arguments are wrong or there is no memory.
 */
int CDECL _CrtSetReportHook2(int mode, report_hook hook)
{
    struct hook_node **link, *node;
    int count = 0;

    if (!MSVCRT_CHECK_PMT(mode == CRT_RPTHOOK_INSTALL || mode == CRT_RPTHOOK_REMOVE)) return -1;
    if (!MSVCRT_CHECK_PMT(hook != NULL)) return -1;

    EnterCriticalSection(&report_cs);
    for (link = &hooks; *link && (*link)->hook != hook; link = &(*link)->next);
    if (mode == CRT_RPTHOOK_INSTALL)
    {
        if (*link)      /* (installed already: it moves to the front) */
        {
            node = *link;
            *link = node->next;
        }
        else if (!(node = malloc(sizeof(*node))))
        {
            LeaveCriticalSection(&report_cs);
            *_errno() = ENOMEM;
            return -1;
        }
        node->hook = hook;
        node->next = hooks;
        hooks = node;
    }
    else if (*link)
    {
        node = *link;
        *link = node->next;
        free(node);
    }
    for (node = hooks; node; node = node->next) count++;
    LeaveCriticalSection(&report_cs);
    return count;
}

/* writes text to a report file of _CrtSetReportFile */
static void report_to_file(HANDLE file, const char *text)
{
    DWORD written;

    if (file == CRTDBG_FILE_STDOUT) file = GetStdHandle(STD_OUTPUT_HANDLE);
    else if (file == CRTDBG_FILE_STDERR) file = GetStdHandle(STD_ERROR_HANDLE);
    if (file == CRTDBG_INVALID_HFILE || file == CRTDBG_HFILE_ERROR || !file) return;
    WriteFile(file, text, strlen(text), &written, NULL);
}

/* the message box of a report: TRUE to break into the debugger (Retry); Abort ends the program as abort() does */
static int report_window(int type, const wchar_t *module, const wchar_t *file, int line, const wchar_t *message)
{
    static const wchar_t *const kinds[CRT_ERRCNT] = { L"Warning!", L"Error!", L"Assertion Failed!" };
    wchar_t program[MAX_PATH], text[MAX_REPORT + 2 * MAX_PATH + 512], line_text[16];
    int result;

    if (!GetModuleFileNameW(NULL, program, MAX_PATH)) wcscpy(program, L"<program name unknown>");
    _itow(line, line_text, 10);
    _snwprintf(text, ARRAY_SIZE(text) - 1, L"Debug %ls\n\nProgram: %ls%ls%ls%ls%ls%ls%ls%ls%ls\n\n(Press Retry to debug the application)",
               kinds[type], program,
               module ? L"\nModule: " : L"", module ? module : L"",
               file ? L"\nFile: " : L"", file ? file : L"",
               file && line > 0 ? L"\nLine: " : L"", file && line > 0 ? line_text : L"",
               message && *message ? L"\n\n" : L"", message ? message : L"");
    text[ARRAY_SIZE(text) - 1] = 0;
    result = MessageBoxW(NULL, text, L"Microsoft Visual C++ Debug Library",
                         MB_TASKMODAL | MB_ICONHAND | MB_ABORTRETRYIGNORE | MB_SETFOREGROUND);
    if (result == IDABORT)
    {
        raise(SIGABRT);
        _exit(3);
    }
    return result == IDRETRY;
}

/* A report, its text made already: the hooks, then each output its mode chooses. 1 for the caller to break into the debugger, 0 to go on, -1 on an
 * error. The message is the narrow text the hooks see; wide is the same text for the message box. */
static int deliver_report(int type, char *message, const wchar_t *wide, const wchar_t *module, const wchar_t *file, int line)
{
    struct hook_node *node;
    report_hook single;
    int result = 0, mode;
    HANDLE out;

    EnterCriticalSection(&report_cs);
    for (node = hooks; node; node = node->next)
    {
        if (node->hook(type, message, &result))
        {
            LeaveCriticalSection(&report_cs);
            return result;
        }
    }
    single = single_hook;
    mode = report_modes[type];
    out = report_files[type];
    LeaveCriticalSection(&report_cs);
    if (single && single(type, message, &result)) return result;

    if (mode & CRTDBG_MODE_FILE) report_to_file(out, message);
    if (mode & CRTDBG_MODE_DEBUG) OutputDebugStringA(message);
    if (mode & CRTDBG_MODE_WNDW) return report_window(type, module, file, line, wide);
    return 0;
}

static int report_narrow(int type, const char *file, int line, const char *module, const char *format, va_list args)
{
    char message[MAX_REPORT], text[MAX_REPORT + MAX_PATH + 64];
    wchar_t wide[MAX_REPORT], wfile[MAX_PATH], wmodule[MAX_PATH];
    int assert_busy, result;

    if (!MSVCRT_CHECK_PMT(type >= 0 && type < CRT_ERRCNT)) return -1;
    message[0] = 0;
    if (format && _vsnprintf(message, MAX_REPORT - 1, format, args) < 0)
        strcpy(message, "_CrtDbgReport: String too long or IO Error");
    message[MAX_REPORT - 1] = 0;

    assert_busy = type == CRT_ASSERT && InterlockedIncrement(&MSVCRT__crtAssertBusy) > 0;
    if (type == CRT_ASSERT)
        _snprintf(text, sizeof(text) - 1, "%s%s%s%sAssertion failed%s%s\n", file ? file : "", file ? "(" : "",
                  file ? _itoa(line, (char[16]){0}, 10) : "", file ? ") : " : "", format ? ": " : "!", message);
    else
        _snprintf(text, sizeof(text) - 1, "%s%s%s%s%s", file ? file : "", file ? "(" : "", file ? _itoa(line, (char[16]){0}, 10) : "",
                  file ? ") : " : "", message);
    text[sizeof(text) - 1] = 0;
    if (assert_busy)      /* (an assertion while one is reported: no second message box, only the debugger) */
    {
        OutputDebugStringA("Second Chance Assertion Failed: ");
        OutputDebugStringA(text);
        InterlockedDecrement(&MSVCRT__crtAssertBusy);
        _CrtDbgBreak();
        return -1;
    }
    MultiByteToWideChar(CP_ACP, 0, message, -1, wide, ARRAY_SIZE(wide));
    if (file) MultiByteToWideChar(CP_ACP, 0, file, -1, wfile, ARRAY_SIZE(wfile));
    if (module) MultiByteToWideChar(CP_ACP, 0, module, -1, wmodule, ARRAY_SIZE(wmodule));
    result = deliver_report(type, text, wide, module ? wmodule : NULL, file ? wfile : NULL, line);
    if (type == CRT_ASSERT) InterlockedDecrement(&MSVCRT__crtAssertBusy);
    return result;
}

static int report_wide(int type, const wchar_t *file, int line, const wchar_t *module, const wchar_t *format, va_list args)
{
    wchar_t message[MAX_REPORT], text[MAX_REPORT + MAX_PATH + 64], number[16];
    char narrow[2 * (MAX_REPORT + MAX_PATH + 64)];
    int assert_busy, result;

    if (!MSVCRT_CHECK_PMT(type >= 0 && type < CRT_ERRCNT)) return -1;
    message[0] = 0;
    if (format && _vsnwprintf(message, MAX_REPORT - 1, format, args) < 0)
        wcscpy(message, L"_CrtDbgReport: String too long or IO Error");
    message[MAX_REPORT - 1] = 0;

    assert_busy = type == CRT_ASSERT && InterlockedIncrement(&MSVCRT__crtAssertBusy) > 0;
    if (file) _itow(line, number, 10);
    if (type == CRT_ASSERT)
        _snwprintf(text, ARRAY_SIZE(text) - 1, L"%ls%ls%ls%lsAssertion failed%ls%ls\n", file ? file : L"", file ? L"(" : L"", file ? number : L"",
                   file ? L") : " : L"", format ? L": " : L"!", message);
    else
        _snwprintf(text, ARRAY_SIZE(text) - 1, L"%ls%ls%ls%ls%ls", file ? file : L"", file ? L"(" : L"", file ? number : L"",
                   file ? L") : " : L"", message);
    text[ARRAY_SIZE(text) - 1] = 0;
    if (!WideCharToMultiByte(CP_ACP, 0, text, -1, narrow, sizeof(narrow), NULL, NULL)) narrow[0] = 0;
    if (assert_busy)
    {
        OutputDebugStringW(L"Second Chance Assertion Failed: ");
        OutputDebugStringW(text);
        InterlockedDecrement(&MSVCRT__crtAssertBusy);
        _CrtDbgBreak();
        return -1;
    }
    result = deliver_report(type, narrow, message, module, file, line);
    if (type == CRT_ASSERT) InterlockedDecrement(&MSVCRT__crtAssertBusy);
    return result;
}

/*********************************************************************
 *		_CrtDbgReportV (MSVCRT.@)
 */
int CDECL _CrtDbgReportV(int type, const char *file, int line, const char *module, const char *format, va_list args)
{
    return report_narrow(type, file, line, module, format, args);
}

/*********************************************************************
 *		_CrtDbgReport (MSVCRT.@)
 */
int WINAPIV _CrtDbgReport(int type, const char *file, int line, const char *module, const char *format, ...)
{
    va_list args;
    int ret;

    va_start(args, format);
    ret = report_narrow(type, file, line, module, format, args);
    va_end(args);
    return ret;
}

/*********************************************************************
 *		_CrtDbgReportWV (MSVCRT.@)
 */
int CDECL _CrtDbgReportWV(int type, const wchar_t *file, int line, const wchar_t *module, const wchar_t *format, va_list args)
{
    return report_wide(type, file, line, module, format, args);
}

/*********************************************************************
 *		_CrtDbgReportW (MSVCRT.@)
 */
int WINAPIV _CrtDbgReportW(int type, const wchar_t *file, int line, const wchar_t *module, const wchar_t *format, ...)
{
    va_list args;
    int ret;

    va_start(args, format);
    ret = report_wide(type, file, line, module, format, args);
    va_end(args);
    return ret;
}

/*********************************************************************
 *		_CrtDbgBreak (MSVCRT.@)
 */
void CDECL _CrtDbgBreak(void)
{
    DebugBreak();
}

/* ---- the debug heap's interface --------------------------------------------------------------------------------------------------------------------- */

/* Microsoft's _CrtMemState */
typedef struct
{
    void *block_header;
    size_t counts[5];
    size_t sizes[5];
    size_t high_water;
    size_t total;
} crt_mem_state;

static const char *const block_names[5] = { "Free", "Normal", "CRT", "Ignore", "Client" };

/*********************************************************************
 *		_CrtSetDbgFlag (MSVCRT.@)
 */
int CDECL _CrtSetDbgFlag(int flag)
{
    int old = MSVCRT__crtDbgFlag;

    if (flag == CRTDBG_REPORT_FLAG) return old;
    MSVCRT__crtDbgFlag = flag;
    return old;
}

/*********************************************************************
 *		_CrtSetBreakAlloc (MSVCRT.@)
 */
long CDECL _CrtSetBreakAlloc(long request)
{
    long old = MSVCRT__crtBreakAlloc;

    MSVCRT__crtBreakAlloc = request;
    return old;
}

/*********************************************************************
 *		_CrtSetAllocHook (MSVCRT.@)
 */
alloc_hook CDECL _CrtSetAllocHook(alloc_hook hook)
{
    alloc_hook old = allocation_hook;

    allocation_hook = hook;
    return old;
}

/*********************************************************************
 *		_CrtSetDumpClient (MSVCRT.@)
 */
dump_client CDECL _CrtSetDumpClient(dump_client dump)
{
    dump_client old = client_dump;

    client_dump = dump;
    return old;
}

/*********************************************************************
 *		_CrtCheckMemory (MSVCRT.@)
 *
 * TRUE if the heap's structures are sound.
 */
int CDECL _CrtCheckMemory(void)
{
    return _heapchk() == _HEAPOK;
}

/*********************************************************************
 *		_CrtIsValidHeapPointer (MSVCRT.@)
 *
 * Is the pointer the start of a block of the C runtime's heap?
 */
int CDECL _CrtIsValidHeapPointer(const void *pointer)
{
    if (!pointer) return FALSE;
    return HeapValidate((HANDLE)_get_heap_handle(), 0, pointer);
}

/*********************************************************************
 *		_CrtIsValidPointer (MSVCRT.@)
 */
int CDECL _CrtIsValidPointer(const void *pointer, unsigned int size, int writable)
{
    if (!pointer) return FALSE;
    if (IsBadReadPtr(pointer, size)) return FALSE;
    return !writable || !IsBadWritePtr((void *)pointer, size);
}

/*********************************************************************
 *		_CrtIsMemoryBlock (MSVCRT.@)
 *
 * Is the pointer a block of the debug heap? msvcrt.dll keeps no debug blocks, so none is.
 */
int CDECL _CrtIsMemoryBlock(const void *pointer, unsigned int size, long *request, char **file, int *line)
{
    if (request) *request = 0;
    if (file) *file = NULL;
    if (line) *line = 0;
    return FALSE;
}

/*********************************************************************
 *		_CrtReportBlockType (MSVCRT.@)
 *
 * The type of a debug heap block, or -1 for a pointer that is not one (any pointer here).
 */
int CDECL _CrtReportBlockType(const void *pointer)
{
    return -1;
}

/*********************************************************************
 *		_CrtSetDbgBlockType (MSVCRT.@)
 *
 * Changes the type of a debug heap block; a pointer that is not one (any pointer here) is left alone, as in Microsoft's.
 */
void CDECL _CrtSetDbgBlockType(void *pointer, int type)
{
}

/*********************************************************************
 *		_CrtDoForAllClientObjects (MSVCRT.@)
 *
 * Calls the function for each client block of the debug heap: there are none.
 */
void CDECL _CrtDoForAllClientObjects(void (__cdecl *callback)(void *, void *), void *context)
{
    if (!MSVCRT_CHECK_PMT(callback != NULL)) return;
}

/*********************************************************************
 *		_CrtMemCheckpoint (MSVCRT.@)
 *
 * The state of the debug heap: no blocks.
 */
void CDECL _CrtMemCheckpoint(crt_mem_state *state)
{
    if (!MSVCRT_CHECK_PMT(state != NULL)) return;
    memset(state, 0, sizeof(*state));
}

/*********************************************************************
 *		_CrtMemDifference (MSVCRT.@)
 *
 * The difference of two states; TRUE if they differ in the blocks that count (not the free and ignored ones).
 */
int CDECL _CrtMemDifference(crt_mem_state *difference, const crt_mem_state *old_state, const crt_mem_state *new_state)
{
    int i, significant = FALSE;

    if (!MSVCRT_CHECK_PMT(difference != NULL && old_state != NULL && new_state != NULL)) return FALSE;
    for (i = 0; i < 5; i++)
    {
        difference->sizes[i] = new_state->sizes[i] - old_state->sizes[i];
        difference->counts[i] = new_state->counts[i] - old_state->counts[i];
        if ((difference->sizes[i] || difference->counts[i]) && i != 0 && i != 3) significant = TRUE;
    }
    difference->high_water = new_state->high_water - old_state->high_water;
    difference->total = new_state->total - old_state->total;
    difference->block_header = NULL;
    return significant;
}

/*********************************************************************
 *		_CrtMemDumpStatistics (MSVCRT.@)
 */
void CDECL _CrtMemDumpStatistics(const crt_mem_state *state)
{
    int i;

    if (!MSVCRT_CHECK_PMT(state != NULL)) return;
    for (i = 0; i < 5; i++)
        _CrtDbgReport(CRT_WARN, NULL, 0, NULL, "%Iu bytes in %Iu %s Blocks.\n", state->sizes[i], state->counts[i], block_names[i]);
    _CrtDbgReport(CRT_WARN, NULL, 0, NULL, "Largest number used: %Iu bytes.\n", state->high_water);
    _CrtDbgReport(CRT_WARN, NULL, 0, NULL, "Total allocations: %Iu bytes.\n", state->total);
}

/*********************************************************************
 *		_CrtMemDumpAllObjectsSince (MSVCRT.@)
 *
 * Reports the blocks allocated since the state: there are none to report.
 */
void CDECL _CrtMemDumpAllObjectsSince(const crt_mem_state *state)
{
    _CrtDbgReport(CRT_WARN, NULL, 0, NULL, "Dumping objects ->\n");
    _CrtDbgReport(CRT_WARN, NULL, 0, NULL, "Object dump complete.\n");
}

/*********************************************************************
 *		_CrtDumpMemoryLeaks (MSVCRT.@)
 *
 * Reports the blocks still allocated; TRUE if there are any. Without debug blocks there are none, and nothing is reported (Microsoft's reports
 * only when there are leaks).
 */
int CDECL _CrtDumpMemoryLeaks(void)
{
    return FALSE;
}

/* The allocators of the debug heap: the block type, file and line are what the debug heap would note in the block's header. */

void* CDECL _malloc_dbg(size_t size, int type, const char *file, int line) { return malloc(size); }
void* CDECL _calloc_dbg(size_t count, size_t size, int type, const char *file, int line) { return calloc(count, size); }
void* CDECL _realloc_dbg(void *pointer, size_t size, int type, const char *file, int line) { return realloc(pointer, size); }
void* CDECL _expand_dbg(void *pointer, size_t size, int type, const char *file, int line) { return _expand(pointer, size); }
void CDECL _free_dbg(void *pointer, int type) { free(pointer); }
size_t CDECL _msize_dbg(void *pointer, int type) { return _msize(pointer); }
char* CDECL _strdup_dbg(const char *text, int type, const char *file, int line) { return _strdup(text); }
wchar_t* CDECL _wcsdup_dbg(const wchar_t *text, int type, const char *file, int line) { return _wcsdup(text); }
unsigned char* CDECL mbsdup_dbg(const unsigned char *text, int type, const char *file, int line) { return (unsigned char *)_strdup((const char *)text); }      /* (_mbsdup is _strdup) */
char* CDECL _tempnam_dbg(const char *dir, const char *prefix, int type, const char *file, int line) { return _tempnam(dir, prefix); }
wchar_t* CDECL _wtempnam_dbg(const wchar_t *dir, const wchar_t *prefix, int type, const char *file, int line) { return _wtempnam(dir, prefix); }
char* CDECL _fullpath_dbg(char *absolute, const char *relative, size_t size, int type, const char *file, int line)
{
    return _fullpath(absolute, relative, size);
}
wchar_t* CDECL _wfullpath_dbg(wchar_t *absolute, const wchar_t *relative, size_t size, int type, const char *file, int line)
{
    return _wfullpath(absolute, relative, size);
}
void* CDECL _aligned_malloc_dbg(size_t size, size_t alignment, const char *file, int line) { return _aligned_malloc(size, alignment); }
void* CDECL _aligned_realloc_dbg(void *pointer, size_t size, size_t alignment, const char *file, int line)
{
    return _aligned_realloc(pointer, size, alignment);
}
void* CDECL _aligned_offset_malloc_dbg(size_t size, size_t alignment, size_t offset, const char *file, int line)
{
    return _aligned_offset_malloc(size, alignment, offset);
}
void* CDECL _aligned_offset_realloc_dbg(void *pointer, size_t size, size_t alignment, size_t offset, const char *file, int line)
{
    return _aligned_offset_realloc(pointer, size, alignment, offset);
}
void CDECL _aligned_free_dbg(void *pointer) { _aligned_free(pointer); }

/* ---- _woutput_s ------------------------------------------------------------------------------------------------------------------------------------- */

/*********************************************************************
 *		_woutput_s (MSVCRT.@)
 *
 * The engine of the secure wide printf functions (Microsoft's output.c built with FORMAT_VALIDATIONS and _UNICODE): writes to the stream. Its partner
 * _winput_s is in scanf.c, next to the engine it calls.
 */
int CDECL _woutput_s(FILE *stream, const wchar_t *format, va_list args)
{
    return _vfwprintf_s_l(stream, format, NULL, args);
}

#ifdef __i386__

/* ---- the member function calls of the C++ exception support (i386) ---------------------------------------------------------------------------------- */

/*********************************************************************
 *		_CallMemberFunction0 (MSVCRT.@)
 *
 * void __stdcall _CallMemberFunction0(void *this, void *function): calls a member function without arguments (a destructor) on the object. The
 * function is __thiscall: this in ecx, and it removes its own arguments; this one's two are taken off first, so the member function returns straight
 * to the caller.
 */
__ASM_STDCALL_FUNC( _CallMemberFunction0, 8,
                   "popl %edx\n\t"           /* the return address */
                   "popl %ecx\n\t"           /* this */
                   "popl %eax\n\t"           /* the member function */
                   "pushl %edx\n\t"
                   "jmp *%eax" )

/*********************************************************************
 *		_CallMemberFunction1 (MSVCRT.@)
 *
 * void __stdcall _CallMemberFunction1(void *this, void *function, void *other): a member function with one argument (a copy constructor).
 */
__ASM_STDCALL_FUNC( _CallMemberFunction1, 12,
                   "popl %edx\n\t"
                   "popl %ecx\n\t"
                   "popl %eax\n\t"
                   "pushl %edx\n\t"          /* (the argument stays where it is, below the return address) */
                   "jmp *%eax" )

/*********************************************************************
 *		_CallMemberFunction2 (MSVCRT.@)
 *
 * void __stdcall _CallMemberFunction2(void *this, void *function, void *other, int flag): a member function with two arguments (the copy
 * constructor of a class with virtual bases, which takes whether to construct them).
 */
__ASM_STDCALL_FUNC( _CallMemberFunction2, 16,
                   "popl %edx\n\t"
                   "popl %ecx\n\t"
                   "popl %eax\n\t"
                   "pushl %edx\n\t"
                   "jmp *%eax" )

/*********************************************************************
 *		_libm_sse2_sqrt_precise (MSVCRT.@)
 *
 * The SSE2 square root of the /fp:precise math helpers: the argument and the result in xmm0.
 */
__ASM_GLOBAL_FUNC( _libm_sse2_sqrt_precise,
                   "sqrtsd %xmm0, %xmm0\n\t"
                   "ret" )

#endif
