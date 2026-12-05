/* More of kernel32: small functions that need nothing new from the kernel, fibers, and the thread pool with timer queues (included by kernel32.c). */

/* ---- small things -------------------------------------------------------------------------------------------------------------------------------------- */

EXPORT int WINAPI MulDiv(int number, int numerator, int denominator) {
  if (denominator == 0) return -1;
  const long long product = (long long)number * numerator;
  const long long d = denominator;
  const long long half = (d < 0 ? -d : d) / 2;
  const long long rounded = (product >= 0) == (d >= 0) ? (product >= 0 ? product + half : product - half) : (product >= 0 ? product + half : product - half);
  const long long result = rounded / d;
  if (result > 0x7FFFFFFFll || result < -0x7FFFFFFFll - 1) return -1;
  return (int)result;
}
EXPORT LONG WINAPI CompareFileTime(const FILETIME *a, const FILETIME *b) {
  const ULONGLONG x = ((ULONGLONG)a->dwHighDateTime << 32) | a->dwLowDateTime, y = ((ULONGLONG)b->dwHighDateTime << 32) | b->dwLowDateTime;
  return x < y ? -1 : x > y ? 1 : 0;
}
EXPORT BOOL WINAPI FileTimeToDosDateTime(const FILETIME *ft, LPWORD date, LPWORD time) {
  SYSTEMTIME st;
  if (!FileTimeToSystemTime(ft, &st) || st.wYear < 1980 || st.wYear > 2107) { set_error(ERROR_INVALID_PARAMETER); return FALSE; }
  *date = (WORD)(((st.wYear - 1980) << 9) | (st.wMonth << 5) | st.wDay);
  *time = (WORD)((st.wHour << 11) | (st.wMinute << 5) | (st.wSecond / 2));
  return TRUE;
}
EXPORT BOOL WINAPI DosDateTimeToFileTime(WORD date, WORD time, LPFILETIME ft) {
  SYSTEMTIME st;
  memset(&st, 0, sizeof(st));
  st.wYear = (WORD)(1980 + (date >> 9));
  st.wMonth = (WORD)((date >> 5) & 15);
  st.wDay = (WORD)(date & 31);
  st.wHour = (WORD)(time >> 11);
  st.wMinute = (WORD)((time >> 5) & 63);
  st.wSecond = (WORD)((time & 31) * 2);
  if (!SystemTimeToFileTime(&st, ft)) { set_error(ERROR_INVALID_PARAMETER); return FALSE; }
  return TRUE;
}

/* Pointers hidden in memory: turned with a per-process cookie. */
static ULONG_PTR pointer_cookie(void) {
  static volatile ULONG_PTR cookie;
  if (!cookie) {
    ULONG c = 0;
    NtQueryInformationProcess(NtCurrentProcess(), 36, &c, sizeof(c), NULL);      /* ProcessCookie */
    cookie = ((ULONG_PTR)c << 32) | c | 1;
  }
  return cookie;
}
EXPORT PVOID WINAPI EncodePointer(PVOID p) { const ULONG_PTR c = pointer_cookie(); ULONG_PTR v = (ULONG_PTR)p ^ c; const unsigned r = (unsigned)(c & 63); return (PVOID)(r ? (v >> r) | (v << (64 - r)) : v); }
EXPORT PVOID WINAPI DecodePointer(PVOID p) { const ULONG_PTR c = pointer_cookie(); ULONG_PTR v = (ULONG_PTR)p; const unsigned r = (unsigned)(c & 63); v = r ? (v << r) | (v >> (64 - r)) : v; return (PVOID)(v ^ c); }
EXPORT PVOID WINAPI EncodeSystemPointer(PVOID p) { return EncodePointer(p); }
EXPORT PVOID WINAPI DecodeSystemPointer(PVOID p) { return DecodePointer(p); }

/* The IsBad... functions look at the page protections (a pointer the program may use without a fault). */
static BOOL range_allowed(const void *p, SIZE_T length, BOOL write) {
  if (length == 0) return TRUE;
  if (!p) return FALSE;
  const BYTE *at = p, *end = at + length;
  if (end < at) return FALSE;
  while (at < end) {
    MEMORY_BASIC_INFORMATION info;
    if (!VirtualQuery(at, &info, sizeof(info)) || info.State != MEM_COMMIT) return FALSE;
    const DWORD prot = info.Protect & 0xFF;
    const BOOL readable = prot == PAGE_READONLY || prot == PAGE_READWRITE || prot == 0x08 || prot == 0x20 || prot == 0x40 || prot == 0x80;
    const BOOL writable = prot == PAGE_READWRITE || prot == 0x08 || prot == 0x40 || prot == 0x80;
    if (write ? !writable : !readable) return FALSE;
    at = (const BYTE *)info.BaseAddress + info.RegionSize;
  }
  return TRUE;
}
EXPORT BOOL WINAPI IsBadReadPtr(const void *p, UINT_PTR length) { return !range_allowed(p, length, FALSE); }
EXPORT BOOL WINAPI IsBadWritePtr(LPVOID p, UINT_PTR length) { return !range_allowed(p, length, TRUE); }
EXPORT BOOL WINAPI IsBadCodePtr(FARPROC p) { return !range_allowed((const void *)p, 1, FALSE); }
EXPORT BOOL WINAPI IsBadStringPtrA(LPCSTR s, UINT_PTR max) {
  for (UINT_PTR i = 0; i < max; ++i) { if (!range_allowed(s + i, 1, FALSE)) return TRUE; if (!s[i]) return FALSE; }
  return FALSE;
}
EXPORT BOOL WINAPI IsBadStringPtrW(LPCWSTR s, UINT_PTR max) {
  for (UINT_PTR i = 0; i < max; ++i) { if (!range_allowed(s + i, 2, FALSE)) return TRUE; if (!s[i]) return FALSE; }
  return FALSE;
}
EXPORT BOOL WINAPI FlushInstructionCache(HANDLE process, LPCVOID base, SIZE_T size) { (void)process; (void)base; (void)size; return TRUE; }      /* (x86 keeps instruction and data caches coherent) */

EXPORT UINT WINAPI GetSystemWindowsDirectoryW(LPWSTR buffer, UINT capacity) { return GetWindowsDirectoryW(buffer, capacity); }
EXPORT UINT WINAPI GetSystemWindowsDirectoryA(LPSTR buffer, UINT capacity) { return GetWindowsDirectoryA(buffer, capacity); }

EXPORT DWORD WINAPI GetActiveProcessorCount(WORD group) {
  if (group != 0 && group != 0xFFFF) return 0;
  SYSTEM_INFO si;
  GetSystemInfo(&si);
  return si.dwNumberOfProcessors;
}
EXPORT DWORD WINAPI GetMaximumProcessorCount(WORD group) { return GetActiveProcessorCount(group); }
EXPORT WORD WINAPI GetActiveProcessorGroupCount(void) { return 1; }
EXPORT WORD WINAPI GetMaximumProcessorGroupCount(void) { return 1; }
/* The interrupt time (100 ns since boot) is the one of KUSER_SHARED_DATA, the clock QueryPerformanceCounter runs on: reading the counter brings the page up to date, so
 * the "precise" forms and the plain ones are the same here. The unbiased time leaves out the time asleep (InterruptTimeBias). */
static ULONGLONG interrupt_time(void) {
  LARGE_INTEGER c, f;
  ULONGLONG now;
  if (tcos_user_interrupt_time(&now)) return now;      /* (in user mode, from the timestamp counter) */
  NtQueryPerformanceCounter(&c, &f);
  volatile LONG *t = (volatile LONG *)(0x7ffe0000ull + 0x08);      /* KSYSTEM_TIME: LowPart, High1Time, High2Time */
  LONG high;
  ULONG low;
  do { high = t[1]; low = (ULONG)t[0]; } while (high != t[2]);
  return ((ULONGLONG)(ULONG)high << 32) | low;
}
static ULONGLONG interrupt_time_bias(void) { return *(volatile ULONGLONG *)(0x7ffe0000ull + 0x3b0); }
EXPORT BOOL WINAPI QueryUnbiasedInterruptTime(PULONGLONG t) { if (!t) { set_error(ERROR_INVALID_PARAMETER); return FALSE; } *t = interrupt_time() - interrupt_time_bias(); return TRUE; }
EXPORT void WINAPI QueryInterruptTime(PULONGLONG t) { *t = interrupt_time(); }
EXPORT void WINAPI QueryInterruptTimePrecise(PULONGLONG t) { *t = interrupt_time(); }
EXPORT void WINAPI QueryUnbiasedInterruptTimePrecise(PULONGLONG t) { *t = interrupt_time() - interrupt_time_bias(); }
/* Whether two handles refer to the same kernel object (the object manager compares what is behind them). */
NTSTATUS NTAPI NtCompareObjects(HANDLE first, HANDLE second);
EXPORT BOOL WINAPI CompareObjectHandles(HANDLE first, HANDLE second) { return NtCompareObjects(first, second) == 0; }
EXPORT LONG WINAPI ConvertAuxiliaryCounterToPerformanceCounter(ULONGLONG aux, PULONGLONG perf, PULONGLONG error) { return 0x80004001; }      /* E_NOTIMPL: no auxiliary counter */
EXPORT LONG WINAPI ConvertPerformanceCounterToAuxiliaryCounter(ULONGLONG perf, PULONGLONG aux, PULONGLONG error) { return 0x80004001; }
EXPORT DWORD WINAPI GetProcessIdOfThread(HANDLE thread) {
  BYTE info[48];
  if (!NT_SUCCESS(NtQueryInformationThread(thread, 0, info, sizeof(info), NULL))) { set_error(ERROR_INVALID_HANDLE); return 0; }
  return (DWORD)get64(info + 16);
}
EXPORT BOOL WINAPI QueryProcessCycleTime(HANDLE process, PULONG64 cycles) {
  ULONGLONG t[4];
  const NTSTATUS status = NtQueryInformationProcess(process, 4, t, sizeof(t), NULL);
  if (!NT_SUCCESS(status)) return fail_nt(status);
  *cycles = t[3] * 300;      /* (100 ns at about 3 GHz) */
  return TRUE;
}
EXPORT BOOL WINAPI QueryThreadCycleTime(HANDLE thread, PULONG64 cycles) {
  ULONGLONG t[4];
  const NTSTATUS status = NtQueryInformationThread(thread, 1, t, sizeof(t), NULL);
  if (!NT_SUCCESS(status)) return fail_nt(status);
  *cycles = t[3] * 300;
  return TRUE;
}
EXPORT DWORD WINAPI GetProcessVersion(DWORD pid) { (void)pid; return (10u << 16) | 0u; }
EXPORT LCID WINAPI GetUserDefaultLCID(void) { return 0x0409; }
EXPORT LCID WINAPI GetSystemDefaultLCID(void) { return 0x0409; }
EXPORT LANGID WINAPI GetUserDefaultLangID(void) { return 0x0409; }
EXPORT LANGID WINAPI GetSystemDefaultLangID(void) { return 0x0409; }
EXPORT LANGID WINAPI GetUserDefaultUILanguage(void) { return 0x0409; }
EXPORT LANGID WINAPI GetSystemDefaultUILanguage(void) { return 0x0409; }
USHORT NTAPI RtlThreadUILanguageInternal(void);
EXPORT LANGID WINAPI GetThreadUILanguage(void) { return RtlThreadUILanguageInternal(); }
static LCID g_thread_locale = 0x0409;
EXPORT LCID WINAPI GetThreadLocale(void) { return g_thread_locale; }
EXPORT BOOL WINAPI SetThreadLocale(LCID l) { if (!nls_locale_of(l)) { set_error(ERROR_INVALID_PARAMETER); return FALSE; } g_thread_locale = l; return TRUE; }
EXPORT int WINAPI GetUserDefaultLocaleName(LPWSTR name, int capacity) { static const WCHAR n[] = {'e', 'n', '-', 'U', 'S', 0}; if (capacity < 6) return 0; memcpy(name, n, sizeof(n)); return 6; }
EXPORT int WINAPI GetSystemDefaultLocaleName(LPWSTR name, int capacity) { return GetUserDefaultLocaleName(name, capacity); }

/* A device control request: no device here answers one. */
EXPORT BOOL WINAPI DeviceIoControl(HANDLE h, DWORD code, LPVOID in, DWORD in_size, LPVOID out, DWORD out_size, LPDWORD returned, LPOVERLAPPED overlapped) {
  (void)h; (void)code; (void)in; (void)in_size; (void)out; (void)out_size;
  if (returned) *returned = 0;
  complete_overlapped(overlapped, (NTSTATUS)0xC0000010, 0);
  set_error(ERROR_INVALID_FUNCTION);
  return FALSE;
}
/* Hard and symbolic links: supported where the mounted file system has a notion of a file separate from its one name (not every one does; CreateHardLink on a
 * directory, or where the file system has none of this, fails with ERROR_NOT_SUPPORTED, which is also what a real hard link on FAT gets). */
VOID NTAPI TcosNoteFileLink(PCWSTR existing, PCWSTR link);
EXPORT BOOL WINAPI CreateHardLinkW(LPCWSTR link, LPCWSTR target, LPSECURITY_ATTRIBUTES sa) {
  (void)sa;
  WCHAR source_buffer[PATH_CHARS + 8], link_buffer[PATH_CHARS + 8];
  UNICODE_STRING source_name, link_name;
  OBJECT_ATTRIBUTES source_attributes, link_attributes;
  if (!nt_name(target, source_buffer, &source_name, &source_attributes) || !nt_name(link, link_buffer, &link_name, &link_attributes)) {
    set_error(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  HANDLE h = NULL;
  IO_STATUS_BLOCK iosb;
  NTSTATUS status = NtOpenFile(&h, FILE_READ_ATTRIBUTES | SYNCHRONIZE, &source_attributes, &iosb, 7, FILE_SYNCHRONOUS_IO_NONALERT_);
  if (!NT_SUCCESS(status)) return fail_nt(status);
  const ULONG name_bytes = link_name.Length;
  const ULONG length_at = 2 * sizeof(HANDLE), name_at = length_at + 4;      /* (FILE_LINK_INFORMATION: the name's length and the name follow a handle, as in a rename) */
  BYTE *info = RtlAllocateHeap(heap(), HEAP_ZERO_MEMORY, name_at + name_bytes + 2);
  if (!info) { NtClose(h); set_error(ERROR_NOT_ENOUGH_MEMORY); return FALSE; }
  *(ULONG *)(info + length_at) = name_bytes;      /* [0]: ReplaceIfExists, left 0: CreateHardLink fails if the name is taken */
  memcpy(info + name_at, link_name.Buffer, name_bytes);
  status = NtSetInformationFile(h, &iosb, info, name_at + name_bytes, 11);      /* FileLinkInformation */
  RtlFreeHeap(heap(), 0, info);
  NtClose(h);
  if (!NT_SUCCESS(status)) return fail_nt(status);
  WCHAR existing_full[PATH_CHARS], link_full[PATH_CHARS];      /* (the loader knows a library by its file: a second name of it is the same library) */
  if (full_path_w(target, existing_full, PATH_CHARS) && full_path_w(link, link_full, PATH_CHARS)) TcosNoteFileLink(existing_full, link_full);
  return TRUE;
}
EXPORT BOOL WINAPI CreateHardLinkA(LPCSTR link, LPCSTR target, LPSECURITY_ATTRIBUTES sa) {
  WCHAR *a = to_wide(link), *b = to_wide(target);
  const BOOL ok = a && b ? CreateHardLinkW(a, b, sa) : FALSE;
  free_wide(a);
  free_wide(b);
  return ok;
}
EXPORT BOOLEAN WINAPI CreateSymbolicLinkW(LPCWSTR link, LPCWSTR target, DWORD flags) {
  WCHAR link_buffer[PATH_CHARS + 8];
  UNICODE_STRING link_name;
  OBJECT_ATTRIBUTES link_attributes;
  if (!nt_name(link, link_buffer, &link_name, &link_attributes) || !target || !*target) { set_error(ERROR_INVALID_PARAMETER); return FALSE; }
  /* The target is given to the kernel as the program wrote it (not resolved against this process's directory): a relative one is the link's own business, resolved
   * against the link's directory, exactly like a real symbolic link. */
  UNICODE_STRING raw_target;
  raw_target.Buffer = (WCHAR *)target;
  raw_target.Length = raw_target.MaximumLength = (USHORT)(wcslen(target) * 2);
  if (!(flags & SYMBOLIC_LINK_FLAG_DIRECTORY) && is_separator(link[wcslen(link) - 1])) { set_error(ERROR_INVALID_NAME); return FALSE; }      /* (a link to a file is not named as a folder) */
  const NTSTATUS status = NtCreateSymbolicLink(&link_attributes, &raw_target, (flags & SYMBOLIC_LINK_FLAG_DIRECTORY) ? 1 : 0);
  if (NT_SUCCESS(status)) set_error(ERROR_SUCCESS);
  return NT_SUCCESS(status) ? TRUE : fail_nt(status);
}
EXPORT BOOLEAN WINAPI CreateSymbolicLinkA(LPCSTR link, LPCSTR target, DWORD flags) {
  WCHAR *a = to_wide(link), *b = target ? to_wide(target) : NULL;
  const BOOLEAN ok = a && b ? CreateSymbolicLinkW(a, b, flags) : FALSE;
  free_wide(a);
  free_wide(b);
  return ok;
}

/* ---- fibers -------------------------------------------------------------------------------------------------------------------------------------------- */

/* A fiber is a stack and the registers a switch has to keep. The thread's own stack is the first fiber (ConvertThreadToFiber). The thread's fiber-local storage is shared. */
typedef struct Fiber {
  PVOID fiber_data;                /* what CreateFiber was given (first, where the inline GetFiberData() of the headers looks: it reads the first word of the current fiber) */
  PVOID rsp;                       /* the saved stack pointer of a fiber that is not running */
  PVOID stack_base, stack_limit;   /* the stack's top and its bottom (the TEB's StackBase and StackLimit while it runs) */
  PVOID allocation;                /* the memory to free; NULL for the thread's own stack */
  LPFIBER_START_ROUTINE start;
  BOOL thread_fiber;
  DWORD magic;
  PVOID fls;                       /* the fiber's fiber local storage (TEB->FlsSlots while it runs) */
  PVOID actctx_stack;              /* its stack of activation contexts (TEB->ActivationContextStackPointer while it runs; a new fiber has none until it activates one) */
} Fiber;
#define FIBER_MAGIC 0x46494252u
#define TEB_FIBER_DATA(teb) (*(Fiber **)TEB_BYTE(TEB_RAW(teb), 0x20))
#define TEB_STACK_BASE(teb) (*(PVOID *)TEB_BYTE(TEB_RAW(teb), 0x08))
#define TEB_STACK_LIMIT(teb) (*(PVOID *)TEB_BYTE(TEB_RAW(teb), 0x10))
#define TEB_FLS_SLOTS_PTR(teb) (*(PVOID *)TEB_BYTE(TEB_RAW(teb), 0x17c8))
#define TEB_ACTCTX_STACK_PTR(teb) (*(PVOID *)TEB_BYTE(TEB_RAW(teb), 0x2c8))
IMPORT void NTAPI RtlFreeActivationContextStack(PVOID stack);
#define TEB_SAME_FLAGS(teb) (*(USHORT *)TEB_BYTE(TEB_RAW(teb), 0x17ee))      /* bit 2: HasFiberData */
IMPORT void NTAPI RtlProcessFlsData(PVOID data, ULONG flags);

/* switch_stacks(save, target): keeps the registers a Windows function has to keep (and xmm6-xmm15) on the stack, saves the stack pointer in *save and goes on with the one
   in `target`, which has the same layout. */
#ifdef __i386__
/* On i386: ebx, ebp, edi and esi are the registers a function has to keep (the arguments are on the stack), and a new fiber's first return finds the fiber in esi. */
__asm__(".text\n.globl _tcos_switch_stacks\n_tcos_switch_stacks:\n"
        " push %ebx\n push %ebp\n push %edi\n push %esi\n"
        " mov 20(%esp), %eax\n mov 24(%esp), %edx\n"
        " mov %esp, (%eax)\n mov %edx, %esp\n"
        " pop %esi\n pop %edi\n pop %ebp\n pop %ebx\n ret\n"
        ".globl _tcos_fiber_entry\n_tcos_fiber_entry:\n"
        " push %esi\n call _tcos_fiber_main\n int3\n");
#else
__asm__(".text\n.globl tcos_switch_stacks\ntcos_switch_stacks:\n"
        " push %rbx\n push %rbp\n push %rdi\n push %rsi\n push %r12\n push %r13\n push %r14\n push %r15\n"
        " sub $160, %rsp\n"
        " movups %xmm6, 0(%rsp)\n movups %xmm7, 16(%rsp)\n movups %xmm8, 32(%rsp)\n movups %xmm9, 48(%rsp)\n movups %xmm10, 64(%rsp)\n"
        " movups %xmm11, 80(%rsp)\n movups %xmm12, 96(%rsp)\n movups %xmm13, 112(%rsp)\n movups %xmm14, 128(%rsp)\n movups %xmm15, 144(%rsp)\n"
        " mov %rsp, (%rcx)\n mov %rdx, %rsp\n"
        " movups 0(%rsp), %xmm6\n movups 16(%rsp), %xmm7\n movups 32(%rsp), %xmm8\n movups 48(%rsp), %xmm9\n movups 64(%rsp), %xmm10\n"
        " movups 80(%rsp), %xmm11\n movups 96(%rsp), %xmm12\n movups 112(%rsp), %xmm13\n movups 128(%rsp), %xmm14\n movups 144(%rsp), %xmm15\n"
        " add $160, %rsp\n"
        " pop %r15\n pop %r14\n pop %r13\n pop %r12\n pop %rsi\n pop %rdi\n pop %rbp\n pop %rbx\n ret\n"
        ".globl tcos_fiber_entry\ntcos_fiber_entry:\n"      /* a new fiber's first return lands here with the fiber in r12 */
        " mov %r12, %rcx\n sub $32, %rsp\n call tcos_fiber_main\n int3\n");
#endif
extern void tcos_switch_stacks(PVOID *save, PVOID target);
extern void tcos_fiber_entry(void);

void tcos_fiber_main(Fiber *fiber) {
  fiber->start(fiber->fiber_data);
  ExitThread(0);      /* (a fiber that returns ends the thread) */
}

static Fiber *current_fiber(void) {
  if (!(TEB_SAME_FLAGS(NtCurrentTeb()) & 4)) return NULL;      /* (a thread that is not a fiber has its version, 0x1e00, where the fiber would be) */
  Fiber *f = TEB_FIBER_DATA(NtCurrentTeb());
  return f && f->magic == FIBER_MAGIC ? f : NULL;
}
EXPORT PVOID WINAPI ConvertThreadToFiberEx(PVOID parameter, DWORD flags) {
  (void)flags;
  if (current_fiber()) { set_error(1280 /* ERROR_ALREADY_FIBER */); return NULL; }
  Fiber *f = HeapAlloc(heap(), HEAP_ZERO_MEMORY, sizeof(Fiber));
  if (!f) { set_error(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
  f->fiber_data = parameter;
  f->stack_base = TEB_STACK_BASE(NtCurrentTeb());
  f->stack_limit = TEB_STACK_LIMIT(NtCurrentTeb());
  f->thread_fiber = TRUE;
  f->magic = FIBER_MAGIC;
  f->fls = TEB_FLS_SLOTS_PTR(NtCurrentTeb());
  f->actctx_stack = TEB_ACTCTX_STACK_PTR(NtCurrentTeb());
  TEB_FIBER_DATA(NtCurrentTeb()) = f;
  TEB_SAME_FLAGS(NtCurrentTeb()) |= 4;
  NtSetInformationThread(NtCurrentThread(), 0x80, NULL, 0);      /* (the stack is a fiber's now: it stays if the thread ends before the fiber is switched to or deleted) */
  return f;
}
EXPORT PVOID WINAPI ConvertThreadToFiber(PVOID parameter) { return ConvertThreadToFiberEx(parameter, 0); }
EXPORT BOOL WINAPI ConvertFiberToThread(void) {
  Fiber *f = current_fiber();
  if (!f) { set_error(1281 /* ERROR_ALREADY_THREAD */); return FALSE; }
  TEB_FIBER_DATA(NtCurrentTeb()) = NULL;
  TEB_SAME_FLAGS(NtCurrentTeb()) &= (USHORT)~4;
  if (f->thread_fiber) {      /* (from another fiber the thread's own stays as it is: it can be switched to, and deleted, later) */
    f->magic = 0;
    HeapFree(heap(), 0, f);
  }
  return TRUE;
}
EXPORT BOOL WINAPI IsThreadAFiber(void) { return current_fiber() != NULL; }
EXPORT PVOID WINAPI GetCurrentFiber(void) { return current_fiber(); }
EXPORT PVOID WINAPI GetFiberData(void) { Fiber *f = current_fiber(); return f ? f->fiber_data : NULL; }
EXPORT PVOID WINAPI CreateFiberEx(SIZE_T commit, SIZE_T reserve, DWORD flags, LPFIBER_START_ROUTINE start, PVOID parameter) {
  (void)flags;
  if (!start) { set_error(ERROR_INVALID_PARAMETER); return NULL; }
  SIZE_T size = reserve ? reserve : commit ? commit : 1024 * 1024;
  size = (size + 0xFFF) & ~(SIZE_T)0xFFF;
  if (size < 16384) size = 16384;
  BYTE *stack = VirtualAlloc(NULL, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
  Fiber *f = HeapAlloc(heap(), HEAP_ZERO_MEMORY, sizeof(Fiber));
  if (!stack || !f) { if (stack) VirtualFree(stack, 0, MEM_RELEASE); if (f) HeapFree(heap(), 0, f); set_error(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
  f->fiber_data = parameter;
  f->start = start;
  f->allocation = stack;
  f->stack_limit = stack;
  f->stack_base = stack + size;
  f->magic = FIBER_MAGIC;
  /* The first switch to it pops the registers and "returns" to tcos_fiber_entry with the fiber in r12; the layout is what tcos_switch_stacks saved. */
  ULONG_PTR *top = (ULONG_PTR *)((((ULONG_PTR)stack + size) & ~(ULONG_PTR)15) - 64);
#ifdef __i386__
  ULONG_PTR *frame = top - 5;      /* esi edi ebp ebx and the return address */
  memset(frame, 0, (top - frame) * sizeof(ULONG_PTR));
  frame[0] = (ULONG_PTR)f;      /* esi */
  frame[4] = (ULONG_PTR)tcos_fiber_entry;
#else
  ULONG_PTR *frame = top - (160 / 8) - 9;      /* xmm save area, then rbx rbp rdi rsi r12 r13 r14 r15 and the return address */
  memset(frame, 0, (top - frame) * 8);
  ULONG_PTR *regs = frame + 160 / 8;      /* r15 r14 r13 r12 rsi rdi rbp rbx ret */
  regs[3] = (ULONG_PTR)f;      /* r12 */
  regs[8] = (ULONG_PTR)tcos_fiber_entry;
#endif
  f->rsp = frame;
  return f;
}
EXPORT PVOID WINAPI CreateFiber(SIZE_T stack_size, LPFIBER_START_ROUTINE start, PVOID parameter) { return CreateFiberEx(stack_size, stack_size, 0, start, parameter); }
EXPORT void WINAPI SwitchToFiber(PVOID target) {
  Fiber *to = target, *from = current_fiber();
  if (!from || !to || to->magic != FIBER_MAGIC) return;
  if (to == from) return;
  from->fls = TEB_FLS_SLOTS_PTR(NtCurrentTeb());
  TEB_FLS_SLOTS_PTR(NtCurrentTeb()) = to->fls;
  from->actctx_stack = TEB_ACTCTX_STACK_PTR(NtCurrentTeb());
  TEB_ACTCTX_STACK_PTR(NtCurrentTeb()) = to->actctx_stack;
  TEB_FIBER_DATA(NtCurrentTeb()) = to;
  TEB_STACK_BASE(NtCurrentTeb()) = to->stack_base;
  TEB_STACK_LIMIT(NtCurrentTeb()) = to->stack_limit;
  tcos_switch_stacks(&from->rsp, to->rsp);
}
EXPORT void WINAPI DeleteFiber(PVOID fiber) {
  Fiber *f = fiber;
  if (!f || f->magic != FIBER_MAGIC) return;
  if (f == current_fiber()) {      /* a fiber deleting itself ends the thread */
    if (f->thread_fiber) { ConvertFiberToThread(); return; }
    ExitThread(0);
  }
  f->magic = 0;
  if (f->actctx_stack && !f->thread_fiber) RtlFreeActivationContextStack(f->actctx_stack);
  if (f->fls && !f->thread_fiber) RtlProcessFlsData(f->fls, 3);      /* (the fiber's values: the callbacks run, then the memory goes) */
  if (f->allocation) VirtualFree(f->allocation, 0, MEM_RELEASE);
  HeapFree(heap(), 0, f);
}

/* ---- the thread pool, timer queues and registered waits --------------------------------------------------------------------------------------------------- */

/* The thread pool is ntdll's (Tp*), as on Windows: most functions are forwarded to it (kernel32.def), the ones here turn its status into the last error. */
IMPORT NTSTATUS NTAPI TpAllocPool(PVOID *pool, PVOID reserved);
IMPORT NTSTATUS NTAPI TpSetPoolMinThreads(PVOID pool, ULONG minimum);
IMPORT NTSTATUS NTAPI TpAllocCleanupGroup(PVOID *group);
IMPORT NTSTATUS NTAPI TpAllocWork(PVOID *work, PVOID callback, PVOID context, PVOID environment);
IMPORT NTSTATUS NTAPI TpAllocTimer(PVOID *timer, PVOID callback, PVOID context, PVOID environment);
IMPORT NTSTATUS NTAPI TpAllocWait(PVOID *wait, PVOID callback, PVOID context, PVOID environment);
IMPORT NTSTATUS NTAPI TpSimpleTryPost(PVOID callback, PVOID context, PVOID environment);
IMPORT NTSTATUS NTAPI TpCallbackMayRunLong(PVOID instance);
IMPORT NTSTATUS NTAPI RtlQueueWorkItem(PVOID function, PVOID context, ULONG flags);

static BOOL tp_status(NTSTATUS status) { return NT_SUCCESS(status) ? TRUE : fail_nt(status); }
EXPORT BOOL WINAPI CallbackMayRunLong(PVOID instance) { return tp_status(TpCallbackMayRunLong(instance)); }
EXPORT PVOID WINAPI CreateThreadpool(PVOID reserved) { PVOID pool = NULL; return tp_status(TpAllocPool(&pool, reserved)) ? pool : NULL; }
EXPORT BOOL WINAPI SetThreadpoolThreadMinimum(PVOID pool, DWORD minimum) { return tp_status(TpSetPoolMinThreads(pool, minimum)); }
EXPORT PVOID WINAPI CreateThreadpoolCleanupGroup(void) { PVOID group = NULL; return tp_status(TpAllocCleanupGroup(&group)) ? group : NULL; }
EXPORT BOOL WINAPI TrySubmitThreadpoolCallback(PVOID callback, PVOID context, PVOID environment) {
  if (!callback) { set_error(ERROR_INVALID_PARAMETER); return FALSE; }
  return tp_status(TpSimpleTryPost(callback, context, environment));
}
static PVOID tp_create(NTSTATUS (NTAPI *allocate)(PVOID *, PVOID, PVOID, PVOID), PVOID callback, PVOID context, PVOID environment) {
  PVOID object = NULL;
  if (!callback) { set_error(ERROR_INVALID_PARAMETER); return NULL; }
  return tp_status(allocate(&object, callback, context, environment)) ? object : NULL;
}
EXPORT PVOID WINAPI CreateThreadpoolWork(PVOID callback, PVOID context, PVOID environment) { return tp_create(TpAllocWork, callback, context, environment); }
EXPORT PVOID WINAPI CreateThreadpoolTimer(PVOID callback, PVOID context, PVOID environment) { return tp_create(TpAllocTimer, callback, context, environment); }
EXPORT PVOID WINAPI CreateThreadpoolWait(PVOID callback, PVOID context, PVOID environment) { return tp_create(TpAllocWait, callback, context, environment); }

typedef DWORD (WINAPI *WORKER_FUNCTION)(PVOID);
EXPORT BOOL WINAPI QueueUserWorkItem(WORKER_FUNCTION function, PVOID context, ULONG flags) {
  if (!function) { set_error(ERROR_INVALID_PARAMETER); return FALSE; }
  return tp_status(RtlQueueWorkItem((PVOID)function, context, flags));
}

/* The timers of the timer queues live in one list that a thread of its own watches; their callbacks run in the pool. */
typedef void (WINAPI *WAITORTIMERCALLBACK_)(PVOID, BOOLEAN);
typedef struct TpTimer {
  struct TpTimer *next;
  PVOID callback, context;
  ULONGLONG due;            /* GetTickCount64 milliseconds; 0: not armed */
  DWORD period;
  volatile LONG pending;    /* callbacks posted and not finished */
  HANDLE idle;
  BOOL closing;
  DWORD flags;
  void *queue;
  BOOL fired;               /* a timer that runs once has been started: it can no longer be changed */
  BOOL delete_requested;    /* deleted while a callback was running: whoever ends the last callback frees it */
  HANDLE completion;        /* set when that has happened */
  struct TpQueueDelete *queue_delete;
} TpTimer;
typedef struct TpQueueDelete { volatile LONG remaining; HANDLE event; } TpQueueDelete;
static struct { CRITICAL_SECTION lock; TpTimer *list; HANDLE wake; HANDLE thread; volatile LONG state; } g_timers;

static void timer_after_callbacks(TpTimer *t);
static DWORD WINAPI run_timer(PVOID parameter) {
  TpTimer *t = parameter;
  ((WAITORTIMERCALLBACK_)t->callback)(t->context, TRUE);
  if (InterlockedDecrement(&t->pending) == 0) {
    SetEvent(t->idle);
    timer_after_callbacks(t);
  }
  return 0;
}
/* Starts the timer's callback (it was counted in `pending`). */
static void timer_post(TpTimer *t) {
  if (!NT_SUCCESS(RtlQueueWorkItem((PVOID)run_timer, t, t->flags & 0x10 /* WT_EXECUTELONGFUNCTION */)) && InterlockedDecrement(&t->pending) == 0) SetEvent(t->idle);
}
static DWORD WINAPI timer_thread(LPVOID p) {
  (void)p;
  for (;;) {
    EnterCriticalSection(&g_timers.lock);
    const ULONGLONG now = GetTickCount64();
    ULONGLONG next = ~(ULONGLONG)0;
    for (TpTimer *t = g_timers.list; t; t = t->next) {
      if (t->due == 0 || t->closing) continue;
      if (t->due <= now) {
        if (InterlockedIncrement(&t->pending) == 1) ResetEvent(t->idle);
        timer_post(t);
        t->due = t->period ? now + t->period : 0;
        t->fired = t->period == 0;
      }
      if (t->due != 0 && t->due < next) next = t->due;
    }
    LeaveCriticalSection(&g_timers.lock);
    WaitForSingleObject(g_timers.wake, next == ~(ULONGLONG)0 ? INFINITE : (DWORD)(next > now ? (next - now > 0x7FFFFFFF ? 0x7FFFFFFF : next - now) : 0));
  }
  return 0;
}
static void timers_start(void) {
  if (g_timers.state == 2) return;
  if (InterlockedCompareExchange(&g_timers.state, 1, 0) == 0) {
    RtlInitializeCriticalSection(&g_timers.lock);
    g_timers.wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    g_timers.thread = CreateThread(NULL, 0, timer_thread, NULL, 0, NULL);
    InterlockedExchange(&g_timers.state, 2);
  } else {
    while (g_timers.state != 2) Sleep(0);
  }
}
static TpTimer *timer_new(PVOID callback, PVOID context) {
  timers_start();
  TpTimer *t = HeapAlloc(heap(), HEAP_ZERO_MEMORY, sizeof(TpTimer));
  if (!t) { set_error(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
  t->callback = callback;
  t->context = context;
  t->idle = CreateEventW(NULL, TRUE, TRUE, NULL);
  EnterCriticalSection(&g_timers.lock);
  t->next = g_timers.list;
  g_timers.list = t;
  LeaveCriticalSection(&g_timers.lock);
  return t;
}
static void timer_arm(TpTimer *t, ULONGLONG delay_ms, DWORD period) {
  EnterCriticalSection(&g_timers.lock);
  t->due = GetTickCount64() + delay_ms + 1;
  t->period = period;
  t->fired = FALSE;
  LeaveCriticalSection(&g_timers.lock);
  SetEvent(g_timers.wake);
}
static void timer_disarm(TpTimer *t) {
  EnterCriticalSection(&g_timers.lock);
  t->due = 0;
  LeaveCriticalSection(&g_timers.lock);
}
static void timer_free(TpTimer *t) {
  EnterCriticalSection(&g_timers.lock);
  t->closing = TRUE;
  t->due = 0;
  for (TpTimer **link = &g_timers.list; *link; link = &(*link)->next) if (*link == t) { *link = t->next; break; }
  LeaveCriticalSection(&g_timers.lock);
  WaitForSingleObject(t->idle, INFINITE);
  CloseHandle(t->idle);
  HeapFree(heap(), 0, t);
}
/* Timer queues: a handle is a list owner; the timers it made are freed with it. A timer deleted while one of its callbacks runs goes when the last callback ends (the call
 * says 997; a completion event is set then; INVALID_HANDLE_VALUE waits). */
typedef struct TpQueue { int dummy; } TpQueue;
static void timer_unlink(TpTimer *t) {
  for (TpTimer **link = &g_timers.list; *link; link = &(*link)->next) if (*link == t) { *link = t->next; break; }
}
static void timer_destroy(TpTimer *t) { CloseHandle(t->idle); HeapFree(heap(), 0, t); }
static void timer_after_callbacks(TpTimer *t) {
  EnterCriticalSection(&g_timers.lock);
  if (!t->delete_requested || t->pending != 0) { LeaveCriticalSection(&g_timers.lock); return; }
  t->delete_requested = FALSE;
  timer_unlink(t);
  HANDLE completion = t->completion;
  TpQueueDelete *qd = t->queue_delete;
  LeaveCriticalSection(&g_timers.lock);
  timer_destroy(t);
  if (completion) SetEvent(completion);
  if (qd && InterlockedDecrement(&qd->remaining) == 0) { if (qd->event) SetEvent(qd->event); HeapFree(heap(), 0, qd); }
}
EXPORT HANDLE WINAPI CreateTimerQueue(void) { timers_start(); return HeapAlloc(heap(), HEAP_ZERO_MEMORY, sizeof(TpQueue)); }
EXPORT BOOL WINAPI CreateTimerQueueTimer(PHANDLE new_timer, HANDLE queue, WAITORTIMERCALLBACK_ callback, PVOID context, DWORD due_ms, DWORD period_ms, ULONG flags) {
  if (!new_timer || !callback) { set_error(ERROR_INVALID_PARAMETER); return FALSE; }
  TpTimer *t = timer_new((PVOID)callback, context);
  if (!t) return FALSE;
  t->queue = queue;
  t->flags = flags;
  if (due_ms == 0) {      /* due now: the callback is started before the call returns */
    EnterCriticalSection(&g_timers.lock);
    if (InterlockedIncrement(&t->pending) == 1) ResetEvent(t->idle);
    t->period = period_ms;
    t->fired = period_ms == 0;
    t->due = period_ms ? GetTickCount64() + period_ms + 1 : 0;
    LeaveCriticalSection(&g_timers.lock);
    timer_post(t);
    SetEvent(g_timers.wake);
  } else timer_arm(t, due_ms, period_ms);
  *new_timer = t;
  return TRUE;
}
EXPORT BOOL WINAPI ChangeTimerQueueTimer(HANDLE queue, HANDLE timer, ULONG due_ms, ULONG period_ms) {
  (void)queue;
  TpTimer *t = timer;
  if (!t) { set_error(ERROR_INVALID_PARAMETER); return FALSE; }
  EnterCriticalSection(&g_timers.lock);
  const BOOL done = t->fired && t->period == 0;      /* (a once-only timer that has started takes no new time) */
  LeaveCriticalSection(&g_timers.lock);
  if (!done) timer_arm(t, due_ms, period_ms);
  return TRUE;
}
EXPORT BOOL WINAPI CancelTimerQueueTimer(HANDLE queue, HANDLE timer) { (void)queue; timer_disarm(timer); return TRUE; }
EXPORT BOOL WINAPI DeleteTimerQueueTimer(HANDLE queue, HANDLE timer, HANDLE completion) {
  (void)queue;
  TpTimer *t = timer;
  if (!t) { set_error(ERROR_INVALID_PARAMETER); return FALSE; }
  EnterCriticalSection(&g_timers.lock);
  t->closing = TRUE;
  t->due = 0;
  const BOOL running = t->pending != 0;
  if (running && completion != INVALID_HANDLE_VALUE) {
    t->delete_requested = TRUE;
    t->completion = completion;
    LeaveCriticalSection(&g_timers.lock);
    set_error(997);
    return FALSE;
  }
  LeaveCriticalSection(&g_timers.lock);
  timer_free(t);      /* (waits for a running callback when asked to) */
  if (completion && completion != INVALID_HANDLE_VALUE) SetEvent(completion);
  return TRUE;
}
EXPORT BOOL WINAPI DeleteTimerQueueEx(HANDLE queue, HANDLE completion) {
  if (!queue) { set_error(ERROR_INVALID_HANDLE); return FALSE; }
  const BOOL wait = completion == INVALID_HANDLE_VALUE;
  TpQueueDelete *qd = wait ? NULL : HeapAlloc(heap(), HEAP_ZERO_MEMORY, sizeof(*qd));
  if (qd) { qd->remaining = 1; qd->event = completion; }
  TpTimer *mine[64];
  int n = 0;
  BOOL pending_any = FALSE;
  EnterCriticalSection(&g_timers.lock);
  for (TpTimer *t = g_timers.list; t && n < 64; t = t->next) {
    if (t->queue != queue) continue;
    t->closing = TRUE;
    t->due = 0;
    if (t->pending != 0 && qd) { t->delete_requested = TRUE; t->completion = NULL; t->queue_delete = qd; InterlockedIncrement(&qd->remaining); pending_any = TRUE; }
    else mine[n++] = t;
  }
  LeaveCriticalSection(&g_timers.lock);
  for (int i = 0; i < n; ++i) timer_free(mine[i]);
  HeapFree(heap(), 0, queue);
  if (qd && InterlockedDecrement(&qd->remaining) == 0) { if (qd->event) SetEvent(qd->event); HeapFree(heap(), 0, qd); pending_any = FALSE; }
  if (pending_any) { set_error(997); return FALSE; }
  return TRUE;
}
EXPORT BOOL WINAPI DeleteTimerQueue(HANDLE queue) { return DeleteTimerQueueEx(queue, NULL); }

/* Registered waits are ntdll's (RtlRegisterWait), as on Windows: a few manager threads watch up to 63 handles each and hand the callbacks to the pool.
 * (A thread of its own for each wait ran a busy program - Google Chrome's network service registers one for every socket read that has to wait - out of
 * threads, and a wait whose thread could not be made never fired.) */
IMPORT NTSTATUS NTAPI RtlRegisterWait(PHANDLE out, HANDLE handle, PVOID function, PVOID context, ULONG timeout, ULONG flags);
IMPORT NTSTATUS NTAPI RtlDeregisterWaitEx(HANDLE wait, HANDLE completion);
EXPORT BOOL WINAPI RegisterWaitForSingleObject(PHANDLE new_wait, HANDLE object, WAITORTIMERCALLBACK_ callback, PVOID context, ULONG timeout_ms, ULONG flags) {
  if (!new_wait) { set_error(ERROR_INVALID_PARAMETER); return FALSE; }
  *new_wait = NULL;
  const NTSTATUS status = RtlRegisterWait(new_wait, object, (PVOID)callback, context, timeout_ms, flags);
  return NT_SUCCESS(status) ? TRUE : fail_nt(status);
}
EXPORT BOOL WINAPI UnregisterWaitEx(HANDLE wait, HANDLE completion) {
  if (!wait) { set_error(ERROR_INVALID_HANDLE); return FALSE; }
  const NTSTATUS status = RtlDeregisterWaitEx(wait, completion);
  if (status == (NTSTATUS)0x103) { set_error(997 /* ERROR_IO_PENDING: a callback is still running; the wait goes when it is over */); return FALSE; }
  return NT_SUCCESS(status) ? TRUE : fail_nt(status);
}
EXPORT BOOL WINAPI UnregisterWait(HANDLE wait) { return UnregisterWaitEx(wait, NULL); }
