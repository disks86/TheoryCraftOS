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

/* The few Windows types and constants the two libraries need, written out here instead of taken from windows.h (which declares the very functions
 * these libraries define, as imports). The layouts are the Windows x64 ones: programs built for Windows pass these structures. */
#ifndef TCOS_WIN_H
#define TCOS_WIN_H

typedef unsigned char BYTE, UCHAR, BOOLEAN, *PBYTE, *PUCHAR;
typedef char CHAR;
typedef unsigned short WORD, USHORT, WCHAR, ATOM;
typedef short SHORT;
typedef int INT, BOOL, LONG, NTSTATUS;
typedef unsigned int UINT, DWORD, ULONG, *PDWORD, *PULONG;
typedef long long LONGLONG, INT64, LONG64;
typedef unsigned long long ULONGLONG, UINT64, DWORD64, ULONG64;
/* The integers as wide as a pointer. These libraries are built twice: for x86-64 (C:\Windows\System32) and for i386 (C:\Windows\SysWOW64, the libraries
 * of 32-bit programs, see docs/Wow64.md). Everything below that depends on the width says so with __i386__. */
#ifdef __i386__
typedef int LONG_PTR, SSIZE_T, INT_PTR;
typedef unsigned int ULONG_PTR, SIZE_T, UINT_PTR, DWORD_PTR, *PSIZE_T;
#else
typedef long long LONG_PTR, SSIZE_T, INT_PTR;
typedef unsigned long long ULONG_PTR, SIZE_T, UINT_PTR, DWORD_PTR, *PSIZE_T;
#endif
typedef void VOID, *PVOID, *LPVOID, *HANDLE, *HMODULE, *HINSTANCE, *HLOCAL, *HGLOBAL, *HKEY, *FARPROC;
typedef const void *LPCVOID;
typedef CHAR *LPSTR, *PSTR;
typedef const CHAR *LPCSTR, *PCSTR;
typedef WCHAR *LPWSTR, *PWSTR;
typedef const WCHAR *LPCWSTR, *PCWSTR;
typedef BOOL *LPBOOL, *PBOOL;
typedef LONG *PLONG;
typedef DWORD *LPDWORD;
typedef HANDLE *PHANDLE;
typedef ULONG64 *PULONG64;
typedef ULONG_PTR size_t_;
typedef __builtin_va_list va_list_;

#define NULL ((void *)0)
#define TRUE 1
#define FALSE 0
/* The calling convention of the Windows interfaces: on x86-64 there is only one; on i386 it is stdcall (the function takes its arguments off the stack). */
#ifdef __i386__
#define WINAPI __stdcall
#define NTAPI __stdcall
#define CALLBACK __stdcall
#else
#define WINAPI
#define NTAPI
#define CALLBACK
#endif
#define EXPORT __declspec(dllexport)
#ifndef IMPORT
#define IMPORT __declspec(dllimport)      /* (ntdll.dll itself defines IMPORT as nothing first: it implements these) */
#endif
#define INFINITE 0xFFFFFFFFu
#define INVALID_HANDLE_VALUE ((HANDLE)(LONG_PTR)-1)
#define INVALID_FILE_SIZE 0xFFFFFFFFu
#define INVALID_SET_FILE_POINTER 0xFFFFFFFFu
#define INVALID_FILE_ATTRIBUTES 0xFFFFFFFFu
#define MAX_PATH 260
#define NT_SUCCESS(s) ((NTSTATUS)(s) >= 0)

typedef union _LARGE_INTEGER { struct { DWORD LowPart; LONG HighPart; }; LONGLONG QuadPart; } LARGE_INTEGER, *PLARGE_INTEGER;
typedef union _ULARGE_INTEGER { struct { DWORD LowPart; DWORD HighPart; }; ULONGLONG QuadPart; } ULARGE_INTEGER, *PULARGE_INTEGER;
typedef struct _FILETIME { DWORD dwLowDateTime, dwHighDateTime; } FILETIME, *LPFILETIME;
typedef struct _SYSTEMTIME { WORD wYear, wMonth, wDayOfWeek, wDay, wHour, wMinute, wSecond, wMilliseconds; } SYSTEMTIME, *LPSYSTEMTIME;
typedef struct _LIST_ENTRY { struct _LIST_ENTRY *Flink, *Blink; } LIST_ENTRY;
typedef struct _UNICODE_STRING { USHORT Length, MaximumLength; PWSTR Buffer; } UNICODE_STRING, *PUNICODE_STRING;

typedef struct _ANSI_STRING { USHORT Length, MaximumLength; PSTR Buffer; } ANSI_STRING, *PANSI_STRING;
typedef struct _IO_STATUS_BLOCK { union { NTSTATUS Status; PVOID Pointer; }; ULONG_PTR Information; } IO_STATUS_BLOCK, *PIO_STATUS_BLOCK;
typedef struct _OBJECT_ATTRIBUTES {
  ULONG Length;
  HANDLE RootDirectory;
  PUNICODE_STRING ObjectName;
  ULONG Attributes;
  PVOID SecurityDescriptor, SecurityQualityOfService;
} OBJECT_ATTRIBUTES, *POBJECT_ATTRIBUTES;
typedef unsigned short *LPWORD;
typedef unsigned long long *PULONGLONG;
typedef DWORD LCID;
typedef DWORD LCTYPE;
typedef LONG_PTR LPARAM;      /* (as wide as a pointer; CALLBACK is defined above, with the calling convention of a 32-bit program) */
typedef int *LPINT;
typedef unsigned short LANGID;
typedef struct _FILETIME *PFILETIME;
typedef void *HRSRC;
typedef void (WINAPI *LPFIBER_START_ROUTINE)(PVOID);
typedef struct _SECURITY_ATTRIBUTES { DWORD nLength; LPVOID lpSecurityDescriptor; BOOL bInheritHandle; } SECURITY_ATTRIBUTES, *LPSECURITY_ATTRIBUTES;
typedef struct _OVERLAPPED { ULONG_PTR Internal, InternalHigh; union { struct { DWORD Offset, OffsetHigh; }; PVOID Pointer; }; HANDLE hEvent; } OVERLAPPED, *LPOVERLAPPED;

/* NTSTATUS values */
#define STATUS_SUCCESS ((NTSTATUS)0)
#define STATUS_BUFFER_OVERFLOW ((NTSTATUS)0x80000005)
#define STATUS_NO_MORE_FILES ((NTSTATUS)0x80000006)
#define STATUS_NOT_IMPLEMENTED ((NTSTATUS)0xC0000002)
#define STATUS_INVALID_INFO_CLASS ((NTSTATUS)0xC0000003)
#define STATUS_INFO_LENGTH_MISMATCH ((NTSTATUS)0xC0000004)
#define STATUS_ACCESS_VIOLATION ((NTSTATUS)0xC0000005)
#define STATUS_INVALID_HANDLE ((NTSTATUS)0xC0000008)
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000D)
#define STATUS_END_OF_FILE ((NTSTATUS)0xC0000011)
#define STATUS_ALERTED ((NTSTATUS)0x101)
#define STATUS_USER_APC ((NTSTATUS)0xC0)
#define STATUS_NO_MEMORY ((NTSTATUS)0xC0000017)
#define STATUS_NO_MORE_ENTRIES ((NTSTATUS)0x8000001A)
#define STATUS_CONFLICTING_ADDRESSES ((NTSTATUS)0xC0000018)
#define STATUS_ACCESS_DENIED ((NTSTATUS)0xC0000022)
#define STATUS_OBJECT_NAME_INVALID ((NTSTATUS)0xC0000033)
#define STATUS_OBJECT_NAME_NOT_FOUND ((NTSTATUS)0xC0000034)
#define STATUS_OBJECT_NAME_COLLISION ((NTSTATUS)0xC0000035)
#define STATUS_OBJECT_PATH_NOT_FOUND ((NTSTATUS)0xC000003A)
#define STATUS_SHARING_VIOLATION ((NTSTATUS)0xC0000043)
#define STATUS_DISK_FULL ((NTSTATUS)0xC000007F)
#define STATUS_FILE_IS_A_DIRECTORY ((NTSTATUS)0xC00000BA)
#define STATUS_DIRECTORY_NOT_EMPTY ((NTSTATUS)0xC0000101)
#define STATUS_NOT_A_DIRECTORY ((NTSTATUS)0xC0000103)
#define STATUS_TOO_MANY_OPENED_FILES ((NTSTATUS)0xC000011F)
#define STATUS_INVALID_SYSTEM_SERVICE ((NTSTATUS)0xC000001C)
#define STATUS_IO_DEVICE_ERROR ((NTSTATUS)0xC0000185)

/* Win32 errors */
#define ERROR_SUCCESS 0
#define ERROR_INVALID_FUNCTION 1
#define ERROR_FILE_NOT_FOUND 2
#define ERROR_BAD_EXE_FORMAT 193
#define ERROR_FILENAME_EXCED_RANGE 206
#define ERROR_INVALID_FLAGS 1004
#define ERROR_ALREADY_THREAD 1281
#define ERROR_BAD_LENGTH 24
#define ERROR_REQUEST_ABORTED 1235
#define ERROR_PIPE_BUSY 231
#define PATH_CHARS (MAX_PATH * 4)
#define ERROR_PATH_NOT_FOUND 3
#define ERROR_TOO_MANY_OPEN_FILES 4
#define ERROR_ACCESS_DENIED 5
#define ERROR_INVALID_HANDLE 6
#define ERROR_NOT_ENOUGH_MEMORY 8
#define ERROR_INVALID_DATA 13
#define ERROR_OUTOFMEMORY 14
#define ERROR_NO_MORE_FILES 18
#define ERROR_SHARING_VIOLATION 32
#define ERROR_HANDLE_EOF 38
#define ERROR_NOT_SUPPORTED 50
#define ERROR_NOT_OWNER 288
#define ERROR_TIMEOUT 1460
#define ERROR_TOO_MANY_POSTS 298
#define WAIT_IO_COMPLETION 0xC0
#define CREATE_SUSPENDED 0x4
#define ERROR_FILE_EXISTS 80
#define ERROR_INVALID_PARAMETER 87
#define ERROR_INSUFFICIENT_BUFFER 122
#define ERROR_INVALID_NAME 123
#define ERROR_MOD_NOT_FOUND 126
#define ERROR_PROC_NOT_FOUND 127
#define ERROR_DIR_NOT_EMPTY 145
#define ERROR_ALREADY_EXISTS 183
#define ERROR_MORE_DATA 234
#define ERROR_NO_MORE_ITEMS 259
#define ERROR_DIRECTORY 267
#define ERROR_DISK_FULL 112
#define ERROR_ENVVAR_NOT_FOUND 203
#define ERROR_NOACCESS 998
#define ERROR_INVALID_USER_BUFFER 1784
#define FILE_ATTRIBUTE_ARCHIVE 0x20
#define ERROR_IO_INCOMPLETE 996
#define ERROR_IO_PENDING 997
#ifndef STATUS_PENDING
#define STATUS_PENDING ((NTSTATUS)0x00000103)
#endif
#define ERROR_NOT_LOCKED 158
#define ERROR_DISCARDED 157
#ifndef NO_ERROR
#define NO_ERROR 0
#endif
#define ERROR_UNSUPPORTED_TYPE 1630
#define ERROR_INVALID_ADDRESS 487
#define ERROR_ARITHMETIC_OVERFLOW 534
#define ERROR_MR_MID_NOT_FOUND 317
#define ERROR_NOT_FOUND 1168
#define ERROR_UNHANDLED_EXCEPTION 574
#define ERROR_IO_DEVICE 1117

/* File access, share, disposition, attribute, move, seek, std handle and misc constants */
#define GENERIC_READ 0x80000000u
#define GENERIC_WRITE 0x40000000u
#define GENERIC_EXECUTE 0x20000000u
#define GENERIC_ALL 0x10000000u
#define FILE_READ_DATA 0x0001
#define FILE_WRITE_DATA 0x0002
#define FILE_APPEND_DATA 0x0004
#define FILE_READ_ATTRIBUTES 0x0080
#define FILE_WRITE_ATTRIBUTES 0x0100
#define DELETE 0x00010000
#define SYNCHRONIZE 0x00100000
#define FILE_SHARE_READ 1
#define FILE_SHARE_WRITE 2
#define FILE_SHARE_DELETE 4
#define CREATE_NEW 1
#define CREATE_ALWAYS 2
#define OPEN_EXISTING 3
#define OPEN_ALWAYS 4
#define TRUNCATE_EXISTING 5
#define FILE_ATTRIBUTE_READONLY 0x1
#define FILE_ATTRIBUTE_HIDDEN 0x2
#define FILE_ATTRIBUTE_DIRECTORY 0x10
#define FILE_ATTRIBUTE_NORMAL 0x80
#define FILE_ATTRIBUTE_REPARSE_POINT 0x400
#define SYMBOLIC_LINK_FLAG_DIRECTORY 0x1
#define FILE_FLAG_DELETE_ON_CLOSE 0x04000000
#define FILE_FLAG_BACKUP_SEMANTICS 0x02000000
#define FILE_BEGIN 0
#define FILE_CURRENT 1
#define FILE_END 2
#define FILE_TYPE_UNKNOWN 0
#define FILE_TYPE_DISK 1
#define FILE_TYPE_CHAR 2
#define FILE_TYPE_PIPE 3
#define STD_INPUT_HANDLE ((DWORD)-10)
#define STD_OUTPUT_HANDLE ((DWORD)-11)
#define STD_ERROR_HANDLE ((DWORD)-12)
#define MOVEFILE_REPLACE_EXISTING 1
#define MEM_COMMIT 0x1000
#define MEM_RESERVE 0x2000
#define MEM_DECOMMIT 0x4000
#define MEM_RELEASE 0x8000
#define MEM_FREE 0x10000
#define MEM_PRIVATE 0x20000
#define PAGE_NOACCESS 0x01
#define PAGE_READONLY 0x02
#define PAGE_READWRITE 0x04
#define PAGE_EXECUTE 0x10
#define PAGE_EXECUTE_READ 0x20
#define PAGE_EXECUTE_READWRITE 0x40
#define HEAP_NO_SERIALIZE 0x1
#define HEAP_ZERO_MEMORY 0x8
#define HEAP_GENERATE_EXCEPTIONS 0x4
#define LMEM_ZEROINIT 0x40
#define GMEM_ZEROINIT 0x40
#define GMEM_MOVEABLE 0x2
#define DLL_PROCESS_ATTACH 1
#define DLL_THREAD_ATTACH 2
#define DLL_THREAD_DETACH 3
#define DLL_PROCESS_DETACH 0
#define TLS_OUT_OF_INDEXES 0xFFFFFFFFu
#define WAIT_OBJECT_0 0
#define WAIT_ABANDONED 0x80
#define STATUS_OBJECT_NAME_EXISTS ((NTSTATUS)0x40000000)
#define WAIT_TIMEOUT 258
#define WAIT_FAILED 0xFFFFFFFFu
#define CP_ACP 0
#define CP_OEMCP 1
#define CP_UTF8 65001
#define ENABLE_PROCESSED_INPUT 1
#define ENABLE_LINE_INPUT 2
#define ENABLE_ECHO_INPUT 4
#define ENABLE_PROCESSED_OUTPUT 1
#define ENABLE_WRAP_AT_EOL_OUTPUT 2

typedef struct _CRITICAL_SECTION {
  PVOID DebugInfo;
  LONG LockCount, RecursionCount;
  HANDLE OwningThread, LockSemaphore;
  ULONG_PTR SpinCount;
} CRITICAL_SECTION, *LPCRITICAL_SECTION, RTL_CRITICAL_SECTION, *PRTL_CRITICAL_SECTION;

typedef struct _MEMORY_BASIC_INFORMATION {
  PVOID BaseAddress, AllocationBase;
#ifdef __i386__
  DWORD AllocationProtect;
  SIZE_T RegionSize;
  DWORD State, Protect, Type;
#else
  DWORD AllocationProtect, __alignment1;
  SIZE_T RegionSize;
  DWORD State, Protect, Type, __alignment2;
#endif
} MEMORY_BASIC_INFORMATION, *PMEMORY_BASIC_INFORMATION;

typedef struct _SYSTEM_INFO {
  union { DWORD dwOemId; struct { WORD wProcessorArchitecture, wReserved; }; };
  DWORD dwPageSize;
  LPVOID lpMinimumApplicationAddress, lpMaximumApplicationAddress;
  DWORD_PTR dwActiveProcessorMask;
  DWORD dwNumberOfProcessors, dwProcessorType, dwAllocationGranularity;
  WORD wProcessorLevel, wProcessorRevision;
} SYSTEM_INFO, *LPSYSTEM_INFO;

typedef struct _OSVERSIONINFOA { DWORD dwOSVersionInfoSize, dwMajorVersion, dwMinorVersion, dwBuildNumber, dwPlatformId; CHAR szCSDVersion[128]; } OSVERSIONINFOA, *LPOSVERSIONINFOA;
typedef struct _OSVERSIONINFOW { DWORD dwOSVersionInfoSize, dwMajorVersion, dwMinorVersion, dwBuildNumber, dwPlatformId; WCHAR szCSDVersion[128]; } OSVERSIONINFOW, *LPOSVERSIONINFOW;
typedef struct _RTL_OSVERSIONINFOW { ULONG dwOSVersionInfoSize, dwMajorVersion, dwMinorVersion, dwBuildNumber, dwPlatformId; WCHAR szCSDVersion[128]; } RTL_OSVERSIONINFOW;
typedef struct _RTL_OSVERSIONINFOEXW { ULONG dwOSVersionInfoSize, dwMajorVersion, dwMinorVersion, dwBuildNumber, dwPlatformId; WCHAR szCSDVersion[128]; USHORT wServicePackMajor, wServicePackMinor, wSuiteMask; UCHAR wProductType, wReserved; } RTL_OSVERSIONINFOEXW;
typedef struct _OSVERSIONINFOEXA { DWORD dwOSVersionInfoSize, dwMajorVersion, dwMinorVersion, dwBuildNumber, dwPlatformId; CHAR szCSDVersion[128]; WORD wServicePackMajor, wServicePackMinor, wSuiteMask; BYTE wProductType, wReserved; } OSVERSIONINFOEXA, *LPOSVERSIONINFOEXA;
typedef struct _OSVERSIONINFOEXW { DWORD dwOSVersionInfoSize, dwMajorVersion, dwMinorVersion, dwBuildNumber, dwPlatformId; WCHAR szCSDVersion[128]; WORD wServicePackMajor, wServicePackMinor, wSuiteMask; BYTE wProductType, wReserved; } OSVERSIONINFOEXW, *LPOSVERSIONINFOEXW;

typedef struct _PROCESS_INFORMATION { HANDLE hProcess, hThread; DWORD dwProcessId, dwThreadId; } PROCESS_INFORMATION, *LPPROCESS_INFORMATION;
#define STILL_ACTIVE 259
#define CREATE_UNICODE_ENVIRONMENT 0x400
typedef struct _MEMORYSTATUSEX { DWORD dwLength, dwMemoryLoad; ULONGLONG ullTotalPhys, ullAvailPhys, ullTotalPageFile, ullAvailPageFile, ullTotalVirtual, ullAvailVirtual, ullAvailExtendedVirtual; } MEMORYSTATUSEX, *LPMEMORYSTATUSEX;
typedef struct _MEMORYSTATUS { DWORD dwLength, dwMemoryLoad; SIZE_T dwTotalPhys, dwAvailPhys, dwTotalPageFile, dwAvailPageFile, dwTotalVirtual, dwAvailVirtual; } MEMORYSTATUS, *LPMEMORYSTATUS;
#define THREAD_PRIORITY_LOWEST (-2)
#define THREAD_PRIORITY_BELOW_NORMAL (-1)
#define THREAD_PRIORITY_NORMAL 0
#define THREAD_PRIORITY_ABOVE_NORMAL 1
#define THREAD_PRIORITY_HIGHEST 2
#define THREAD_PRIORITY_IDLE (-15)
#define THREAD_PRIORITY_TIME_CRITICAL 15
#define NORMAL_PRIORITY_CLASS 0x20
#define IDLE_PRIORITY_CLASS 0x40
#define HIGH_PRIORITY_CLASS 0x80
#define REALTIME_PRIORITY_CLASS 0x100
#define BELOW_NORMAL_PRIORITY_CLASS 0x4000
#define ABOVE_NORMAL_PRIORITY_CLASS 0x8000
#define THREAD_PRIORITY_ERROR_RETURN 0x7FFFFFFF
typedef struct _STARTUPINFOA {
  DWORD cb; LPSTR lpReserved, lpDesktop, lpTitle;
  DWORD dwX, dwY, dwXSize, dwYSize, dwXCountChars, dwYCountChars, dwFillAttribute, dwFlags;
  WORD wShowWindow, cbReserved2; BYTE *lpReserved2; HANDLE hStdInput, hStdOutput, hStdError;
} STARTUPINFOA, *LPSTARTUPINFOA;
typedef struct _STARTUPINFOW {
  DWORD cb; LPWSTR lpReserved, lpDesktop, lpTitle;
  DWORD dwX, dwY, dwXSize, dwYSize, dwXCountChars, dwYCountChars, dwFillAttribute, dwFlags;
  WORD wShowWindow, cbReserved2; BYTE *lpReserved2; HANDLE hStdInput, hStdOutput, hStdError;
} STARTUPINFOW, *LPSTARTUPINFOW;

typedef struct _WIN32_FIND_DATAA {
  DWORD dwFileAttributes; FILETIME ftCreationTime, ftLastAccessTime, ftLastWriteTime;
  DWORD nFileSizeHigh, nFileSizeLow, dwReserved0, dwReserved1; CHAR cFileName[MAX_PATH]; CHAR cAlternateFileName[14];
} WIN32_FIND_DATAA, *LPWIN32_FIND_DATAA;
typedef struct _WIN32_FIND_DATAW {
  DWORD dwFileAttributes; FILETIME ftCreationTime, ftLastAccessTime, ftLastWriteTime;
  DWORD nFileSizeHigh, nFileSizeLow, dwReserved0, dwReserved1; WCHAR cFileName[MAX_PATH]; WCHAR cAlternateFileName[14];
} WIN32_FIND_DATAW, *LPWIN32_FIND_DATAW;
typedef struct _BY_HANDLE_FILE_INFORMATION {
  DWORD dwFileAttributes; FILETIME ftCreationTime, ftLastAccessTime, ftLastWriteTime;
  DWORD dwVolumeSerialNumber, nFileSizeHigh, nFileSizeLow, nNumberOfLinks, nFileIndexHigh, nFileIndexLow;
} BY_HANDLE_FILE_INFORMATION, *LPBY_HANDLE_FILE_INFORMATION;
typedef struct _WIN32_FILE_ATTRIBUTE_DATA {
  DWORD dwFileAttributes; FILETIME ftCreationTime, ftLastAccessTime, ftLastWriteTime; DWORD nFileSizeHigh, nFileSizeLow;
} WIN32_FILE_ATTRIBUTE_DATA, *LPWIN32_FILE_ATTRIBUTE_DATA;
typedef struct _COORD { SHORT X, Y; } COORD;
typedef struct _SMALL_RECT { SHORT Left, Top, Right, Bottom; } SMALL_RECT;
typedef struct _CONSOLE_SCREEN_BUFFER_INFO { COORD dwSize, dwCursorPosition; WORD wAttributes; SMALL_RECT srWindow; COORD dwMaximumWindowSize; } CONSOLE_SCREEN_BUFFER_INFO, *PCONSOLE_SCREEN_BUFFER_INFO;
typedef struct _TIME_ZONE_INFORMATION { LONG Bias; WCHAR StandardName[32]; SYSTEMTIME StandardDate; LONG StandardBias; WCHAR DaylightName[32]; SYSTEMTIME DaylightDate; LONG DaylightBias; } TIME_ZONE_INFORMATION, *LPTIME_ZONE_INFORMATION;
typedef struct _SLIST_ENTRY { struct _SLIST_ENTRY *Next; } SLIST_ENTRY, *PSLIST_ENTRY;
typedef union _SLIST_HEADER { struct { ULONGLONG Alignment, Region; }; struct { PSLIST_ENTRY Next; ULONGLONG Depth; }; } SLIST_HEADER, *PSLIST_HEADER;
typedef struct _RTL_RUN_ONCE { PVOID Ptr; } INIT_ONCE, *PINIT_ONCE;
typedef struct _RTL_SRWLOCK { PVOID Ptr; } SRWLOCK, *PSRWLOCK;
typedef struct _RTL_CONDITION_VARIABLE { PVOID Ptr; } CONDITION_VARIABLE, *PCONDITION_VARIABLE;
/* Exceptions and the x64 CONTEXT (the layout programs and libgcc know). */
#define EXCEPTION_NONCONTINUABLE 0x1
#define EXCEPTION_UNWINDING 0x2
#define EXCEPTION_EXIT_UNWIND 0x4
#define EXCEPTION_STACK_INVALID 0x8
#define EXCEPTION_NESTED_CALL 0x10
#define EXCEPTION_TARGET_UNWIND 0x20
#define EXCEPTION_COLLIDED_UNWIND 0x40
#define EXCEPTION_EXECUTE_HANDLER 1
#define EXCEPTION_CONTINUE_SEARCH 0
#define EXCEPTION_CONTINUE_EXECUTION (-1)
#define CONTEXT_AMD64 0x100000
#ifdef __i386__
#define CONTEXT_i386 0x10000
#define CONTEXT_CONTROL (CONTEXT_i386 | 0x1)      /* Ebp, Eip, SegCs, EFlags, Esp, SegSs */
#define CONTEXT_INTEGER (CONTEXT_i386 | 0x2)      /* Edi, Esi, Ebx, Edx, Ecx, Eax */
#define CONTEXT_SEGMENTS (CONTEXT_i386 | 0x4)
#define CONTEXT_FLOATING_POINT (CONTEXT_i386 | 0x8)
#define CONTEXT_DEBUG_REGISTERS (CONTEXT_i386 | 0x10)
#define CONTEXT_EXTENDED_REGISTERS (CONTEXT_i386 | 0x20)
#define CONTEXT_FULL (CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_SEGMENTS)
#else
#define CONTEXT_CONTROL (CONTEXT_AMD64 | 0x1)
#define CONTEXT_INTEGER (CONTEXT_AMD64 | 0x2)
#define CONTEXT_SEGMENTS (CONTEXT_AMD64 | 0x4)
#define CONTEXT_FLOATING_POINT (CONTEXT_AMD64 | 0x8)
#define CONTEXT_FULL (CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_FLOATING_POINT)
#endif
#define CONTEXT_UNWOUND_TO_CALL 0x20000000
#define UNW_FLAG_NHANDLER 0
#define UNW_FLAG_EHANDLER 1
#define UNW_FLAG_UHANDLER 2
#define UNW_FLAG_CHAININFO 4
typedef enum _EXCEPTION_DISPOSITION { ExceptionContinueExecution, ExceptionContinueSearch, ExceptionNestedException, ExceptionCollidedUnwind } EXCEPTION_DISPOSITION;
typedef struct __attribute__((aligned(16))) _M128A { ULONGLONG Low; LONGLONG High; } M128A;
struct _EXCEPTION_RECORD {
  DWORD ExceptionCode, ExceptionFlags;
  struct _EXCEPTION_RECORD *ExceptionRecord;
  PVOID ExceptionAddress;
  DWORD NumberParameters;
  ULONG_PTR ExceptionInformation[15];
};
typedef struct _EXCEPTION_RECORD EXCEPTION_RECORD;
#ifdef __i386__
/* The CONTEXT of i386 (716 bytes), and the frame a function chains at FS:[0] for its exception handler. */
typedef struct _FLOATING_SAVE_AREA {
  DWORD ControlWord, StatusWord, TagWord, ErrorOffset, ErrorSelector, DataOffset, DataSelector;
  BYTE RegisterArea[80];
  DWORD Cr0NpxState;
} FLOATING_SAVE_AREA;
struct _CONTEXT {
  DWORD ContextFlags;
  DWORD Dr0, Dr1, Dr2, Dr3, Dr6, Dr7;
  FLOATING_SAVE_AREA FloatSave;
  DWORD SegGs, SegFs, SegEs, SegDs;
  DWORD Edi, Esi, Ebx, Edx, Ecx, Eax;
  DWORD Ebp, Eip, SegCs, EFlags, Esp, SegSs;
  BYTE ExtendedRegisters[512];      /* FXSAVE image */
};
struct _EXCEPTION_RECORD;
typedef struct _EXCEPTION_REGISTRATION_RECORD {
  struct _EXCEPTION_REGISTRATION_RECORD *Prev;
  int (__cdecl *Handler)(struct _EXCEPTION_RECORD *, struct _EXCEPTION_REGISTRATION_RECORD *, struct _CONTEXT *, struct _EXCEPTION_REGISTRATION_RECORD **);
} EXCEPTION_REGISTRATION_RECORD;
#define EXCEPTION_CHAIN_END ((EXCEPTION_REGISTRATION_RECORD *)(ULONG_PTR)-1)
#else
struct __attribute__((aligned(16))) _CONTEXT {
  ULONG64 P1Home, P2Home, P3Home, P4Home, P5Home, P6Home;
  DWORD ContextFlags, MxCsr;
  WORD SegCs, SegDs, SegEs, SegFs, SegGs, SegSs;
  DWORD EFlags;
  ULONG64 Dr0, Dr1, Dr2, Dr3, Dr6, Dr7;
  ULONG64 Rax, Rcx, Rdx, Rbx, Rsp, Rbp, Rsi, Rdi, R8, R9, R10, R11, R12, R13, R14, R15;
  ULONG64 Rip;
  BYTE FltSave[512] __attribute__((aligned(16)));      /* FXSAVE image: the XMM registers are at byte 160 */
  M128A VectorRegister[26];
  ULONG64 VectorControl, DebugControl, LastBranchToRip, LastBranchFromRip, LastExceptionToRip, LastExceptionFromRip;
};
#endif
typedef struct _CONTEXT CONTEXT;
typedef CONTEXT *PCONTEXT;
/* Where the data directories are in the optional header of the images this library sees: a PE32 image's are 16 bytes earlier than a PE32+ one's. */
#ifdef __i386__
#define PE_DIRECTORIES 0x60
#else
#define PE_DIRECTORIES 0x70
#endif
/* The instruction pointer of a CONTEXT, whichever processor it is for. */
#ifdef __i386__
#define CONTEXT_PC(c) ((c)->Eip)
#else
#define CONTEXT_PC(c) ((c)->Rip)
#endif
#define CONTEXT_XMM(c, n) (((M128A *)((c)->FltSave + 160))[n])
typedef struct _RUNTIME_FUNCTION { DWORD BeginAddress, EndAddress, UnwindData; } RUNTIME_FUNCTION, *PRUNTIME_FUNCTION;
typedef struct _UNWIND_HISTORY_TABLE UNWIND_HISTORY_TABLE, *PUNWIND_HISTORY_TABLE;
typedef EXCEPTION_DISPOSITION (*PEXCEPTION_ROUTINE)(EXCEPTION_RECORD *, PVOID, CONTEXT *, PVOID);
typedef struct _DISPATCHER_CONTEXT {
  ULONG64 ControlPc, ImageBase;
  PRUNTIME_FUNCTION FunctionEntry;
  ULONG64 EstablisherFrame, TargetIp;
  CONTEXT *ContextRecord;
  PEXCEPTION_ROUTINE LanguageHandler;
  PVOID HandlerData;
  PUNWIND_HISTORY_TABLE HistoryTable;
  DWORD ScopeIndex, Fill0;
} DISPATCHER_CONTEXT;
typedef struct _KNONVOLATILE_CONTEXT_POINTERS { ULONG64 *Xmm[16]; ULONG64 *Integer[16]; } KNONVOLATILE_CONTEXT_POINTERS;
typedef struct _EXCEPTION_POINTERS { EXCEPTION_RECORD *ExceptionRecord; CONTEXT *ContextRecord; } EXCEPTION_POINTERS, *PEXCEPTION_POINTERS;
typedef LONG (WINAPI *LPTOP_LEVEL_EXCEPTION_FILTER)(PEXCEPTION_POINTERS);
typedef BOOL (WINAPI *PHANDLER_ROUTINE)(DWORD);
typedef BOOL (WINAPI *PINIT_ONCE_FN)(PINIT_ONCE, PVOID, PVOID *);
typedef DWORD (WINAPI *LPTHREAD_START_ROUTINE)(LPVOID);
typedef void (WINAPI *PFLS_CALLBACK_FUNCTION)(PVOID);

/* PEB, TEB and the loader lists, as far as the libraries read them (offsets of Windows 10 x64). */
typedef struct _LDR_DATA_TABLE_ENTRY {
  LIST_ENTRY InLoadOrderLinks, InMemoryOrderLinks, InInitializationOrderLinks;
  PVOID DllBase, EntryPoint;
  ULONG SizeOfImage;
#ifndef __i386__
  ULONG pad0;
#endif
  UNICODE_STRING FullDllName, BaseDllName;
  ULONG Flags;
  USHORT LoadCount, TlsIndex;
} LDR_DATA_TABLE_ENTRY;
typedef struct _PEB_LDR_DATA {
  ULONG Length; BOOLEAN Initialized; PVOID SsHandle;
  LIST_ENTRY InLoadOrderModuleList, InMemoryOrderModuleList, InInitializationOrderModuleList;
} PEB_LDR_DATA;
typedef struct _RTL_USER_PROCESS_PARAMETERS {
  ULONG MaximumLength, Length, Flags, DebugFlags;
  HANDLE ConsoleHandle; ULONG ConsoleFlags; HANDLE StandardInput, StandardOutput, StandardError;
  UNICODE_STRING CurrentDirectoryPath; HANDLE CurrentDirectoryHandle;
  UNICODE_STRING DllPath, ImagePathName, CommandLine;
  PVOID Environment;
  ULONG StartingX, StartingY, CountX, CountY, CountCharsX, CountCharsY, FillAttribute, WindowFlags, ShowWindowFlags;
  UNICODE_STRING WindowTitle, DesktopInfo;
} RTL_USER_PROCESS_PARAMETERS;
typedef struct _PEB {
  BYTE InheritedAddressSpace, ReadImageFileExecOptions, BeingDebugged, BitField;
  PVOID Mutant, ImageBaseAddress;
  PEB_LDR_DATA *Ldr;
  RTL_USER_PROCESS_PARAMETERS *ProcessParameters;
  PVOID SubSystemData, ProcessHeap;
} PEB;
typedef struct _TEB TEB;

#define TEB_BYTE(teb, offset) ((BYTE *)(teb) + (offset))
#ifdef __i386__
/* The 32-bit TEB (the FS segment), with the offsets of Windows 10 x86. The TEB the kernel's services use is TEB64_OF(teb) (docs/Wow64.md). */
static inline TEB *NtCurrentTeb(void) { TEB *t; __asm__ volatile("movl %%fs:0x18, %0" : "=r"(t)); return t; }
static inline PEB *NtCurrentPeb(void) { PEB *p; __asm__ volatile("movl %%fs:0x30, %0" : "=r"(p)); return p; }
#define TEB_LAST_ERROR(teb) (*(DWORD *)TEB_BYTE(teb, 0x34))
#define TEB_TLS_POINTER(teb) (*(PVOID **)TEB_BYTE(teb, 0x2C))
#define TEB_TLS_SLOTS(teb) ((PVOID *)TEB_BYTE(teb, 0xE10))        /* 64 slots */
#define TEB_TLS_EXPANSION(teb) (*(PVOID **)TEB_BYTE(teb, 0xF94))  /* 1024 more */
#define TEB_FLS_DATA(teb) (*(PVOID **)TEB_BYTE(teb, 0xFB4))
#define TEB_CLIENT_PROCESS(teb) (*(ULONG_PTR *)TEB_BYTE(teb, 0x20))
#define TEB_CLIENT_THREAD(teb) (*(ULONG_PTR *)TEB_BYTE(teb, 0x24))
#define TEB64_OF(teb) ((BYTE *)(teb) - 0x2000)
/* The thread's stack: the 32-bit TEB's (the 64-bit TEB's stack fields describe the WoW64 CPU area, see docs/Wow64.md). */
#define TEB_STACK_BASE(teb) (*(PVOID *)TEB_BYTE(teb, 0x04))
#define TEB_STACK_LIMIT(teb) (*(PVOID *)TEB_BYTE(teb, 0x08))
#define TEB_DEALLOCATION_STACK(teb) (*(PVOID *)TEB_BYTE(teb, 0xE0C))
/* The fields these libraries keep in the TEB and the PEB by their offsets (the x64 ones: private state, and what the kernel reads and writes) are in the
 * 64-bit TEB and PEB here too: TEB_RAW(teb) + offset, PEB_RAW() + offset. What is 8 bytes wide there holds an address below 4 GiB: its low half is it. */
#define TEB_RAW(teb) TEB64_OF(teb)
#define PEB_RAW() (*(BYTE **)(TEB64_OF(NtCurrentTeb()) + 0x60))
#else
static inline TEB *NtCurrentTeb(void) { TEB *t; __asm__ volatile("movq %%gs:0x30, %0" : "=r"(t)); return t; }
static inline PEB *NtCurrentPeb(void) { PEB *p; __asm__ volatile("movq %%gs:0x60, %0" : "=r"(p)); return p; }
#define TEB_LAST_ERROR(teb) (*(DWORD *)TEB_BYTE(teb, 0x68))
#define TEB_TLS_POINTER(teb) (*(PVOID **)TEB_BYTE(teb, 0x58))
#define TEB_TLS_SLOTS(teb) ((PVOID *)TEB_BYTE(teb, 0x1480))       /* 64 slots */
#define TEB_TLS_EXPANSION(teb) (*(PVOID **)TEB_BYTE(teb, 0x1780)) /* 1024 more */
#define TEB_FLS_DATA(teb) (*(PVOID **)TEB_BYTE(teb, 0x17C8))
#define TEB_CLIENT_PROCESS(teb) (*(ULONG_PTR *)TEB_BYTE(teb, 0x40))
#define TEB_CLIENT_THREAD(teb) (*(ULONG_PTR *)TEB_BYTE(teb, 0x48))
#define TEB64_OF(teb) ((BYTE *)(teb))
#define TEB_STACK_BASE(teb) (*(PVOID *)TEB_BYTE(teb, 0x08))
#define TEB_STACK_LIMIT(teb) (*(PVOID *)TEB_BYTE(teb, 0x10))
#define TEB_DEALLOCATION_STACK(teb) (*(PVOID *)TEB_BYTE(teb, 0x1478))
#define TEB_RAW(teb) ((BYTE *)(teb))
#define PEB_RAW() ((BYTE *)NtCurrentPeb())
#endif
/* RTL_USER_PROCESS_PARAMETERS by offset, for the code that moves the whole block: where the environment and its size are, how much of the block is
 * fixed fields, and where its strings' headers are (the current directory, DllPath, ImagePathName, CommandLine, WindowTitle, DesktopInfo, ShellInfo,
 * RuntimeData). */
#ifdef __i386__
#define PARAMS_ENVIRONMENT 0x48
#define PARAMS_ENVIRONMENT_SIZE 0x290
#define PARAMS_STRING_OFFSETS {0x24, 0x30, 0x38, 0x40, 0x70, 0x78, 0x80, 0x88}
#define PARAMS_RUNTIME_DATA 0x88
#else
#define PARAMS_ENVIRONMENT 0x80
#define PARAMS_ENVIRONMENT_SIZE 0x3F0
#define PARAMS_STRING_OFFSETS {0x38, 0x50, 0x60, 0x70, 0xB0, 0xC0, 0xD0, 0xE0}
#define PARAMS_RUNTIME_DATA 0xE0
#endif
#define NtCurrentProcess() ((HANDLE)(LONG_PTR)-1)
#define NtCurrentThread() ((HANDLE)(LONG_PTR)-2)

/* The services of the kernel (ntdll.dll's stubs), with their NT names. */
IMPORT NTSTATUS NTAPI NtReadFile(HANDLE, HANDLE, PVOID, PVOID, PIO_STATUS_BLOCK, PVOID, ULONG, PLARGE_INTEGER, PULONG);
IMPORT NTSTATUS NTAPI NtWriteFile(HANDLE, HANDLE, PVOID, PVOID, PIO_STATUS_BLOCK, PVOID, ULONG, PLARGE_INTEGER, PULONG);
IMPORT NTSTATUS NTAPI RtlTcosReadFileBlocking(HANDLE, HANDLE, PVOID, PVOID, PIO_STATUS_BLOCK, PVOID, ULONG, PLARGE_INTEGER, PULONG);      /* (the reads and writes of kernel32.dll wait in the kernel, even on a pipe handle opened for overlapped calls) */
IMPORT NTSTATUS NTAPI RtlTcosWriteFileBlocking(HANDLE, HANDLE, PVOID, PVOID, PIO_STATUS_BLOCK, PVOID, ULONG, PLARGE_INTEGER, PULONG);
IMPORT NTSTATUS NTAPI NtClose(HANDLE);
IMPORT NTSTATUS NTAPI NtTerminateProcess(HANDLE, NTSTATUS);
IMPORT void NTAPI RtlRaiseException(EXCEPTION_RECORD *);
IMPORT NTSTATUS NTAPI NtCreateThreadEx(PHANDLE, ULONG, PVOID, HANDLE, PVOID, PVOID, ULONG, SIZE_T, SIZE_T, SIZE_T, PVOID);
IMPORT NTSTATUS NTAPI NtTerminateThread(HANDLE, NTSTATUS);
IMPORT NTSTATUS NTAPI NtWaitForSingleObject(HANDLE, BOOLEAN, PLARGE_INTEGER);
IMPORT NTSTATUS NTAPI NtResumeThread(HANDLE, PULONG);
IMPORT NTSTATUS NTAPI NtDebugActiveProcess(HANDLE, HANDLE);
IMPORT NTSTATUS NTAPI NtDebugContinue(HANDLE, PVOID, NTSTATUS);
IMPORT NTSTATUS NTAPI NtRemoveProcessDebug(HANDLE, HANDLE);
IMPORT NTSTATUS NTAPI NtWaitForDebugEvent(HANDLE, BOOLEAN, PLARGE_INTEGER, PVOID);
IMPORT NTSTATUS NTAPI NtSetInformationDebugObject(HANDLE, ULONG, PVOID, ULONG, PULONG);
IMPORT NTSTATUS NTAPI NtTcosDebugException(PVOID, BOOLEAN, PVOID);
IMPORT NTSTATUS NTAPI NtTcosLinkModules(PVOID, PVOID);      /* the library at the first base depends on the one at the second (a forwarded export was resolved through it) */
IMPORT NTSTATUS NTAPI DbgUiConnectToDbg(void);
IMPORT HANDLE NTAPI DbgUiGetThreadDebugObject(void);
IMPORT NTSTATUS NTAPI DbgUiIssueRemoteBreakin(HANDLE);
IMPORT NTSTATUS NTAPI NtQueryInformationThread(HANDLE, ULONG, PVOID, ULONG, PULONG);
IMPORT NTSTATUS NTAPI NtCreateEvent(PHANDLE, ULONG, POBJECT_ATTRIBUTES, ULONG, BOOLEAN);
IMPORT NTSTATUS NTAPI NtOpenEvent(PHANDLE, ULONG, POBJECT_ATTRIBUTES);
IMPORT NTSTATUS NTAPI NtSetEvent(HANDLE, PLONG);
IMPORT NTSTATUS NTAPI NtResetEvent(HANDLE, PLONG);
IMPORT NTSTATUS NTAPI NtPulseEvent(HANDLE, PLONG);
IMPORT NTSTATUS NTAPI NtCreateMutant(PHANDLE, ULONG, POBJECT_ATTRIBUTES, BOOLEAN);
IMPORT NTSTATUS NTAPI NtOpenMutant(PHANDLE, ULONG, POBJECT_ATTRIBUTES);
IMPORT NTSTATUS NTAPI NtReleaseMutant(HANDLE, PLONG);
IMPORT NTSTATUS NTAPI NtCreateSemaphore(PHANDLE, ULONG, POBJECT_ATTRIBUTES, LONG, LONG);
IMPORT NTSTATUS NTAPI NtOpenSemaphore(PHANDLE, ULONG, POBJECT_ATTRIBUTES);
IMPORT NTSTATUS NTAPI NtReleaseSemaphore(HANDLE, LONG, PLONG);
IMPORT NTSTATUS NTAPI NtWaitForMultipleObjects(ULONG, const HANDLE *, ULONG, BOOLEAN, PLARGE_INTEGER);
IMPORT NTSTATUS NTAPI NtSuspendThread(HANDLE, PULONG);
IMPORT NTSTATUS NTAPI NtGetContextThread(HANDLE, CONTEXT *);
IMPORT NTSTATUS NTAPI NtSetContextThread(HANDLE, const CONTEXT *);
IMPORT BOOLEAN NTAPI RtlTryEnterCriticalSection(PRTL_CRITICAL_SECTION);
IMPORT NTSTATUS NTAPI NtQueryInformationProcess(HANDLE, ULONG, PVOID, ULONG, PULONG);
IMPORT NTSTATUS NTAPI NtQuerySystemInformation(ULONG, PVOID, ULONG, PULONG);
IMPORT NTSTATUS NTAPI NtQuerySystemInformationEx(ULONG, PVOID, ULONG, PVOID, ULONG, PULONG);
IMPORT NTSTATUS NTAPI NtSetInformationThread(HANDLE, ULONG, PVOID, ULONG);
IMPORT NTSTATUS NTAPI NtSetInformationProcess(HANDLE, ULONG, PVOID, ULONG);
IMPORT ULONG NTAPI NtGetCurrentProcessorNumber(void);
IMPORT NTSTATUS NTAPI LdrLoadDll(PWSTR, PULONG, PUNICODE_STRING, PVOID *);
IMPORT NTSTATUS NTAPI LdrUnloadDll(PVOID);
IMPORT NTSTATUS NTAPI NtLoadModule(PUNICODE_STRING, PVOID *, PVOID, ULONG, PULONG, ULONG);      /* the last: 1 = only map the library (no imports, no entry point) */
IMPORT NTSTATUS NTAPI NtUnloadModule(PVOID);
IMPORT NTSTATUS NTAPI NtQueryObject(HANDLE, ULONG, PVOID, ULONG, PULONG);
IMPORT NTSTATUS NTAPI NtSetInformationObject(HANDLE, ULONG, PVOID, ULONG);
IMPORT NTSTATUS NTAPI NtCreatePipe(PHANDLE, PHANDLE, POBJECT_ATTRIBUTES, ULONG);
IMPORT NTSTATUS NTAPI NtCreateNamedPipeFile(PHANDLE, ULONG, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK, ULONG, ULONG, ULONG, ULONG, ULONG, ULONG, ULONG, ULONG, ULONG, PLARGE_INTEGER);
IMPORT NTSTATUS NTAPI NtCancelSynchronousIoFile(HANDLE, PIO_STATUS_BLOCK, PIO_STATUS_BLOCK);
IMPORT NTSTATUS NTAPI NtCancelIoFile(HANDLE, PIO_STATUS_BLOCK);
IMPORT NTSTATUS NTAPI NtCancelIoFileEx(HANDLE, PIO_STATUS_BLOCK, PIO_STATUS_BLOCK);
IMPORT NTSTATUS NTAPI NtCreateIoCompletion(PHANDLE, ULONG, POBJECT_ATTRIBUTES, ULONG);
IMPORT NTSTATUS NTAPI NtSetIoCompletion(HANDLE, ULONG_PTR, ULONG_PTR, NTSTATUS, ULONG_PTR);
IMPORT NTSTATUS NTAPI NtRemoveIoCompletion(HANDLE, ULONG_PTR *, ULONG_PTR *, PIO_STATUS_BLOCK, PLARGE_INTEGER);
IMPORT NTSTATUS NTAPI NtRemoveIoCompletionEx(HANDLE, PVOID, ULONG, PULONG, PLARGE_INTEGER, BOOLEAN);
IMPORT NTSTATUS NTAPI NtQueryIoCompletion(HANDLE, ULONG, PVOID, ULONG, PULONG);
IMPORT NTSTATUS NTAPI NtFsControlFile(HANDLE, HANDLE, PVOID, PVOID, PIO_STATUS_BLOCK, ULONG, PVOID, ULONG, PVOID, ULONG);
IMPORT NTSTATUS NTAPI RtlTcosFsControlFileBlocking(HANDLE, HANDLE, PVOID, PVOID, PIO_STATUS_BLOCK, ULONG, PVOID, ULONG, PVOID, ULONG);      /* (NtFsControlFile that waits in the kernel even on a handle opened for overlapped calls) */
typedef BOOLEAN *PBOOLEAN;
IMPORT NTSTATUS NTAPI NtQueueApcThread(HANDLE, PVOID, ULONG_PTR, ULONG_PTR, ULONG_PTR);
IMPORT NTSTATUS NTAPI NtQueueApcThreadEx(HANDLE, HANDLE, PVOID, ULONG_PTR, ULONG_PTR, ULONG_PTR);      /* (the second: a reserve object, or 1 for a special APC) */
IMPORT NTSTATUS NTAPI NtQueueApcThreadEx2(HANDLE, HANDLE, ULONG, PVOID, ULONG_PTR, ULONG_PTR, ULONG_PTR);      /* (ULONG: QUEUE_USER_APC_FLAGS) */
IMPORT NTSTATUS NTAPI NtContinueEx(CONTEXT *, PVOID);      /* (PVOID: a KCONTINUE_ARGUMENT, or a BOOLEAN TestAlert) */
IMPORT NTSTATUS NTAPI NtTestAlert(void);
IMPORT NTSTATUS NTAPI NtCallbackReturn(PVOID, ULONG, NTSTATUS);      /* (ends a call of the kernel into user mode: KiUserCallbackDispatcher) */
IMPORT NTSTATUS NTAPI NtSignalAndWaitForSingleObject(HANDLE, HANDLE, BOOLEAN, PLARGE_INTEGER);
IMPORT NTSTATUS NTAPI NtCreateTimer(PHANDLE, ULONG, POBJECT_ATTRIBUTES, ULONG);
IMPORT NTSTATUS NTAPI NtOpenTimer(PHANDLE, ULONG, POBJECT_ATTRIBUTES);
IMPORT NTSTATUS NTAPI NtSetTimer(HANDLE, PLARGE_INTEGER, PVOID, PVOID, BOOLEAN, LONG, PBOOLEAN);
IMPORT NTSTATUS NTAPI NtCancelTimer(HANDLE, PBOOLEAN);
IMPORT NTSTATUS NTAPI NtQueryTimer(HANDLE, ULONG, PVOID, ULONG, PULONG);
IMPORT NTSTATUS NTAPI NtQueryTimerResolution(PULONG, PULONG, PULONG);
IMPORT NTSTATUS NTAPI NtSetTimerResolution(ULONG, BOOLEAN, PULONG);
IMPORT NTSTATUS NTAPI NtOpenThread(PHANDLE, ULONG, POBJECT_ATTRIBUTES, PVOID);
IMPORT NTSTATUS NTAPI NtOpenProcess(PHANDLE, ULONG, POBJECT_ATTRIBUTES, PVOID);
IMPORT NTSTATUS NTAPI NtCreateSection(PHANDLE, ULONG, POBJECT_ATTRIBUTES, PLARGE_INTEGER, ULONG, ULONG, HANDLE);
IMPORT NTSTATUS NTAPI NtOpenSection(PHANDLE, ULONG, POBJECT_ATTRIBUTES);
IMPORT NTSTATUS NTAPI NtMapViewOfSection(HANDLE, HANDLE, PVOID *, ULONG_PTR, SIZE_T, PLARGE_INTEGER, PSIZE_T, ULONG, ULONG, ULONG);
IMPORT NTSTATUS NTAPI NtUnmapViewOfSection(HANDLE, PVOID);
IMPORT NTSTATUS NTAPI NtLockFile(HANDLE, HANDLE, PVOID, PVOID, PIO_STATUS_BLOCK, PLARGE_INTEGER, PLARGE_INTEGER, ULONG, BOOLEAN, BOOLEAN);
IMPORT NTSTATUS NTAPI NtUnlockFile(HANDLE, PIO_STATUS_BLOCK, PLARGE_INTEGER, PLARGE_INTEGER, ULONG);
IMPORT ULONG NTAPI RtlGetProcessHeaps(ULONG, PVOID *);
IMPORT NTSTATUS NTAPI RtlWalkHeap(PVOID, PVOID);
IMPORT NTSTATUS NTAPI NtCreateJobObject(PHANDLE, ULONG, POBJECT_ATTRIBUTES);
IMPORT NTSTATUS NTAPI NtOpenJobObject(PHANDLE, ULONG, POBJECT_ATTRIBUTES);
IMPORT NTSTATUS NTAPI NtAssignProcessToJobObject(HANDLE, HANDLE);
IMPORT NTSTATUS NTAPI NtTerminateJobObject(HANDLE, NTSTATUS);
IMPORT NTSTATUS NTAPI NtQueryInformationJobObject(HANDLE, ULONG, PVOID, ULONG, PULONG);
IMPORT NTSTATUS NTAPI NtSetInformationJobObject(HANDLE, ULONG, PVOID, ULONG);
IMPORT NTSTATUS NTAPI NtIsProcessInJob(HANDLE, HANDLE);
IMPORT NTSTATUS NTAPI NtReadVirtualMemory(HANDLE, PVOID, PVOID, SIZE_T, PSIZE_T);
IMPORT NTSTATUS NTAPI NtWriteVirtualMemory(HANDLE, PVOID, PVOID, SIZE_T, PSIZE_T);
IMPORT NTSTATUS NTAPI NtCreateSymbolicLink(POBJECT_ATTRIBUTES, PUNICODE_STRING, BOOLEAN);
IMPORT NTSTATUS NTAPI NtCreateSocket(ULONG, ULONG, ULONG, PHANDLE);
IMPORT NTSTATUS NTAPI NtBindSocket(HANDLE, const void *, ULONG);
IMPORT NTSTATUS NTAPI NtConnectSocket(HANDLE, const void *, ULONG);
IMPORT NTSTATUS NTAPI NtListenSocket(HANDLE, ULONG);
IMPORT NTSTATUS NTAPI NtAcceptSocket(HANDLE, PHANDLE, PVOID, PULONG);
IMPORT NTSTATUS NTAPI NtSendSocket(HANDLE, PVOID, ULONG, PULONG, const void *, ULONG);
IMPORT NTSTATUS NTAPI NtReceiveSocket(HANDLE, PVOID, ULONG, PULONG, PVOID, PULONG, PBOOLEAN);
IMPORT NTSTATUS NTAPI NtSocketControl(HANDLE, ULONG, PVOID, ULONG, PVOID, ULONG);
IMPORT NTSTATUS NTAPI NtSelectSockets(PULONG, PULONG, PULONG, PULONG, PULONG, PULONG, PLARGE_INTEGER, PULONG);
IMPORT NTSTATUS NTAPI NtCreateChangeNotification(POBJECT_ATTRIBUTES, ULONG, ULONG, PHANDLE);
IMPORT NTSTATUS NTAPI NtCreateMailslotFile(PHANDLE, ULONG, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK, ULONG, ULONG, ULONG, PLARGE_INTEGER);
IMPORT NTSTATUS NTAPI NtNotifyChangeDirectoryFile(HANDLE, HANDLE, PVOID, PVOID, PIO_STATUS_BLOCK, PVOID, ULONG, ULONG, BOOLEAN);
IMPORT NTSTATUS NTAPI NtFlushVirtualMemory(HANDLE, PVOID *, PSIZE_T, PIO_STATUS_BLOCK);
IMPORT NTSTATUS NTAPI NtReleaseModule(PVOID, PVOID, ULONG, PULONG);
IMPORT NTSTATUS NTAPI TcosCreateUserProcess(PHANDLE, PHANDLE, PUNICODE_STRING, PUNICODE_STRING, PUNICODE_STRING, PVOID, ULONG, PULONG, PULONG, HANDLE, HANDLE, HANDLE, PVOID);
IMPORT NTSTATUS NTAPI NtDuplicateObject(HANDLE, HANDLE, HANDLE, PHANDLE, ULONG, ULONG, ULONG);
IMPORT void NTAPI RtlExitUserThread(NTSTATUS);
IMPORT LPTOP_LEVEL_EXCEPTION_FILTER NTAPI RtlSetUnhandledExceptionFilter(LPTOP_LEVEL_EXCEPTION_FILTER);
IMPORT PVOID NTAPI RtlAddVectoredExceptionHandler(ULONG, PVOID);
IMPORT ULONG NTAPI RtlRemoveVectoredExceptionHandler(PVOID);
IMPORT NTSTATUS NTAPI NtYieldExecution(void);
IMPORT NTSTATUS NTAPI NtDelayExecution(BOOLEAN, PLARGE_INTEGER);
IMPORT NTSTATUS NTAPI NtQuerySystemTime(PLARGE_INTEGER);
IMPORT NTSTATUS NTAPI NtAllocateVirtualMemory(HANDLE, PVOID *, ULONG_PTR, PSIZE_T, ULONG, ULONG);
IMPORT NTSTATUS NTAPI NtFreeVirtualMemory(HANDLE, PVOID *, PSIZE_T, ULONG);
IMPORT NTSTATUS NTAPI NtProtectVirtualMemory(HANDLE, PVOID *, PSIZE_T, ULONG, PULONG);
IMPORT NTSTATUS NTAPI NtCreateFile(PHANDLE, ULONG, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK, PLARGE_INTEGER, ULONG, ULONG, ULONG, ULONG, PVOID, ULONG);
IMPORT NTSTATUS NTAPI NtOpenFile(PHANDLE, ULONG, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK, ULONG, ULONG);
IMPORT NTSTATUS NTAPI NtQueryInformationFile(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, ULONG);
IMPORT NTSTATUS NTAPI NtSetInformationFile(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, ULONG);
IMPORT NTSTATUS NTAPI NtQueryDirectoryFile(HANDLE, HANDLE, PVOID, PVOID, PIO_STATUS_BLOCK, PVOID, ULONG, ULONG, BOOLEAN, PUNICODE_STRING, BOOLEAN);
IMPORT NTSTATUS NTAPI NtQueryAttributesFile(POBJECT_ATTRIBUTES, PVOID);
IMPORT NTSTATUS NTAPI NtDeleteFile(POBJECT_ATTRIBUTES);
IMPORT NTSTATUS NTAPI NtFlushBuffersFile(HANDLE, PIO_STATUS_BLOCK);
IMPORT NTSTATUS NTAPI NtQueryVolumeInformationFile(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, ULONG);
IMPORT NTSTATUS NTAPI NtQueryPerformanceCounter(PLARGE_INTEGER, PLARGE_INTEGER);
IMPORT NTSTATUS NTAPI NtQueryVirtualMemory(HANDLE, PVOID, ULONG, PVOID, SIZE_T, PSIZE_T);

/* The interrupt time (100 ns since the kernel started), which is also the performance counter (10 MHz), read in user mode from the timestamp counter: the kernel puts
 * the TSC's rate (ticks per microsecond) at KUSER_SHARED_DATA + 0xF00 and the TSC at its start at + 0xF08 (past Windows' own fields; process::kSharedUserDataTscRate),
 * and computes its own clocks the same way, (TSC - start) / rate * 10, so the two agree to the tick. Returns 0 when the kernel published no rate: the caller asks the
 * kernel (a system service, which takes the process's lock: a program as busy as Chrome asks for the time thousands of times a second). */
static inline int tcos_user_interrupt_time(ULONGLONG *time) {
  const ULONGLONG rate = *(volatile ULONGLONG *)(0x7ffe0000ull + 0xF00);
  if (!rate) return 0;
  ULONG lo, hi;
  __asm__ __volatile__("lfence; rdtsc" : "=a"(lo), "=d"(hi) :: "memory");      /* (lfence: not read ahead of the instructions before it) */
  const ULONGLONG tsc = ((ULONGLONG)hi << 32) | lo, start = *(volatile ULONGLONG *)(0x7ffe0000ull + 0xF08);
  *time = (tsc > start ? tsc - start : 0) / rate * 10;
  return 1;
}

#endif
