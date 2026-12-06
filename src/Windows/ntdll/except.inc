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

/* Structured exception handling of ntdll.dll: the x64 table-driven unwinder (.pdata and UNWIND_INFO), the dispatcher that walks the stack looking for handlers, and
 * RtlUnwindEx, which runs the termination handlers on the way to the frame that handles the exception. Included by ntdll.c. C++ exceptions of mingw (libgcc's
 * _GCC_specific_handler) and __try/__except (__C_specific_handler) are two language handlers over this. */

#define UWOP_PUSH_NONVOL 0
#define UWOP_ALLOC_LARGE 1
#define UWOP_ALLOC_SMALL 2
#define UWOP_SET_FPREG 3
#define UWOP_SAVE_NONVOL 4
#define UWOP_SAVE_NONVOL_FAR 5
#define UWOP_EPILOG 6
#define UWOP_SAVE_XMM128 8
#define UWOP_SAVE_XMM128_FAR 9
#define UWOP_PUSH_MACHFRAME 10
#define STATUS_NONCONTINUABLE_EXCEPTION_ ((NTSTATUS)0xC0000025)
#define STATUS_UNWIND_ ((NTSTATUS)0xC0000027)
#define MAX_FRAMES 20000

typedef struct { BYTE VersionFlags, SizeOfProlog, CountOfCodes, FrameRegOffset; } UNWIND_INFO_HEADER;
typedef EXCEPTION_DISPOSITION (*LANGUAGE_HANDLER)(EXCEPTION_RECORD *, PVOID, CONTEXT *, DISPATCHER_CONTEXT *);
typedef LONG (NTAPI *VECTORED_HANDLER)(PEXCEPTION_POINTERS);

/* NtContinue(Context, TestAlert): the stub is a wrapped one - with TestAlert the APCs queued for the thread run first (as NtTestAlert), then the kernel loads the
 * CONTEXT. */
NT_SERVICE_RAW(NtContinue);
NT_SERVICE_WRAPPED(NtContinue);
NTSTATUS NTAPI RawNtContinue(CONTEXT *, BOOLEAN);
NTSTATUS NTAPI TcosWrappedNtContinue(CONTEXT *context, BOOLEAN test_alert) {
  if (test_alert) run_apcs();
  return RawNtContinue(context, FALSE);
}
__asm__(".text\n.globl RawNtRaiseException\nRawNtRaiseException:\n mov %rcx, %r10\n mov $" _STR(NT_SERVICE_NtRaiseException) ", %eax\n syscall\n ret\n");
IMPORT NTSTATUS NTAPI NtContinue(CONTEXT *, BOOLEAN);
IMPORT NTSTATUS NTAPI RawNtRaiseException(EXCEPTION_RECORD *, CONTEXT *, BOOLEAN);

EXPORT void NTAPI RtlRaiseException(EXCEPTION_RECORD *record);
EXPORT void NTAPI RtlExitUserThread(NTSTATUS);

static ULONG64 *int_register(CONTEXT *c, unsigned index) { return &c->Rax + index; }

/* ---- finding the function of an address --------------------------------------------------------------------------------------------------------------------- */

/* The tables of functions added at run time (RtlAddFunctionTable, RtlAddGrowableFunctionTable, RtlInstallFunctionTableCallback), after Wine's: a list of ranges of addresses, each
 * with a table of RUNTIME_FUNCTIONs (relative to the range's base; `count` of them are in use) or a callback that finds the function. */
typedef struct DynamicTable {
  struct DynamicTable *next;
  ULONG64 base, end;
  PRUNTIME_FUNCTION table;
  ULONG count, max_count;
  PRUNTIME_FUNCTION (NTAPI *callback)(ULONG64 pc, PVOID context);
  PVOID context;
} DynamicTable;
static DynamicTable *g_dynamic_tables;
static volatile int g_dynamic_lock;
static void dynamic_lock(void) { while (__atomic_exchange_n(&g_dynamic_lock, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause(); }
static void dynamic_unlock(void) { __atomic_store_n(&g_dynamic_lock, 0, __ATOMIC_RELEASE); }

static PRUNTIME_FUNCTION find_in_table(PRUNTIME_FUNCTION table, ULONG count, ULONG64 rva) {
  ULONG low = 0, high = count;
  while (low < high) {
    const ULONG mid = low + (high - low) / 2;
    if (rva < table[mid].BeginAddress) high = mid;
    else if (rva >= table[mid].EndAddress) low = mid + 1;
    else return &table[mid];
  }
  return NULL;
}
/* The entry that describes the function; an entry chained to another one (UnwindData with bit 0 set) is followed. */
static PRUNTIME_FUNCTION find_function_info(PRUNTIME_FUNCTION table, ULONG count, ULONG64 base, ULONG64 pc) {
  PRUNTIME_FUNCTION f = find_in_table(table, count, pc - base);
  while (f && (f->UnwindData & 1)) f = (PRUNTIME_FUNCTION)(base + (f->UnwindData & ~1u));
  return f;
}

/* The module of the loader lists that holds `pc`: its base, or 0. */
static ULONG64 module_of(ULONG64 pc, ULONG64 *size) {
  PEB *peb = NtCurrentPeb();
  if (!peb || !peb->Ldr) return 0;
  LIST_ENTRY *head = &peb->Ldr->InLoadOrderModuleList;
  for (LIST_ENTRY *e = head->Flink; e && e != head; e = e->Flink) {
    LDR_DATA_TABLE_ENTRY *m = (LDR_DATA_TABLE_ENTRY *)e;
    const ULONG64 base = (ULONG64)m->DllBase;
    if (base && pc >= base && pc < base + m->SizeOfImage) { if (size) *size = m->SizeOfImage; return base; }
  }
  return 0;
}

EXPORT PVOID NTAPI RtlPcToFileHeader(PVOID pc, PVOID *base) {
  const ULONG64 b = module_of((ULONG64)pc, NULL);
  if (base) *base = (PVOID)b;
  return (PVOID)b;
}

/* The table of exception data of the module that holds `pc` (its base, and the size in bytes of the table); NULL, with the base left alone, if no module holds it. */
EXPORT PRUNTIME_FUNCTION NTAPI RtlLookupFunctionTable(ULONG64 pc, PULONG64 base, PULONG length) {
  const ULONG64 image = module_of(pc, NULL);
  if (!image) return NULL;
  *base = image;
  const BYTE *pe = (const BYTE *)image;
  const ULONG nt = *(const ULONG *)(pe + 0x3C);
  const ULONG rva = *(const ULONG *)(pe + nt + 24 + 0x70 + 3 * 8);        /* DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION] */
  const ULONG size = *(const ULONG *)(pe + nt + 24 + 0x70 + 3 * 8 + 4);
  if (length) *length = rva ? size : 0;
  return rva ? (PRUNTIME_FUNCTION)(pe + rva) : NULL;
}

/* The function entry of `pc`: the module's table, then the tables added at run time, whose callbacks are asked only with `ask_callbacks` (a stack walk does not run
 * a program's code, as on Windows). */
static PRUNTIME_FUNCTION lookup_function(ULONG64 pc, PULONG64 base, int ask_callbacks) {
  ULONG size = 0;
  ULONG64 image = 0;
  PRUNTIME_FUNCTION table = RtlLookupFunctionTable(pc, &image, &size);
  if (table) {
    if (base) *base = image;
    return find_function_info(table, size / sizeof(RUNTIME_FUNCTION), image, pc);
  }
  PRUNTIME_FUNCTION found = NULL;
  int in_range = 0;
  dynamic_lock();
  for (DynamicTable *t = g_dynamic_tables; t; t = t->next) {
    if (pc < t->base || pc >= t->end) continue;
    in_range = 1;
    image = t->base;
    if (t->callback) {
      if (!ask_callbacks) break;
      PRUNTIME_FUNCTION (NTAPI *callback)(ULONG64, PVOID) = t->callback;
      PVOID context = t->context;
      dynamic_unlock();      /* (the callback may do anything) */
      found = callback(pc, context);
      if (found && base) *base = image;
      return found;
    }
    found = find_function_info(t->table, t->count, t->base, pc);
    break;
  }
  dynamic_unlock();
  if (found) { if (base) *base = image; return found; }
  if (!in_range && base) *base = 0;
  return NULL;
}
EXPORT PRUNTIME_FUNCTION NTAPI RtlLookupFunctionEntry(ULONG64 pc, PULONG64 base, PUNWIND_HISTORY_TABLE history) {
  (void)history;
  return lookup_function(pc, base, 1);
}

EXPORT NTSTATUS NTAPI RtlAddGrowableFunctionTable(PVOID *handle, PRUNTIME_FUNCTION functions, ULONG count, ULONG max_count, ULONG64 base, ULONG64 end) {
  DynamicTable *t = RtlAllocateHeap(RtlProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*t));
  if (!t) return STATUS_NO_MEMORY;
  t->base = base; t->end = end; t->table = functions; t->count = count; t->max_count = max_count;
  dynamic_lock();
  DynamicTable **tail = &g_dynamic_tables;
  while (*tail) tail = &(*tail)->next;
  *tail = t;
  dynamic_unlock();
  *handle = t;
  return STATUS_SUCCESS;
}
EXPORT void NTAPI RtlGrowFunctionTable(PVOID handle, ULONG count) {
  dynamic_lock();
  for (DynamicTable *t = g_dynamic_tables; t; t = t->next) if (t == handle) { if (count > t->count && count <= t->max_count) t->count = count; break; }
  dynamic_unlock();
}
static DynamicTable *dynamic_remove(int by_handle, PVOID key) {
  dynamic_lock();
  for (DynamicTable **p = &g_dynamic_tables; *p; p = &(*p)->next) {
    if (by_handle ? (PVOID)*p == key : (PVOID)(*p)->table == key) { DynamicTable *t = *p; *p = t->next; dynamic_unlock(); return t; }
  }
  dynamic_unlock();
  return NULL;
}
EXPORT void NTAPI RtlDeleteGrowableFunctionTable(PVOID handle) {
  DynamicTable *t = dynamic_remove(1, handle);
  if (t) RtlFreeHeap(RtlProcessHeap(), 0, t);
}
EXPORT BOOLEAN NTAPI RtlAddFunctionTable(PRUNTIME_FUNCTION table, ULONG count, ULONG64 base) {
  PVOID handle;
  return RtlAddGrowableFunctionTable(&handle, table, count, 0, base, count ? base + table[count - 1].EndAddress : base) == STATUS_SUCCESS;
}
EXPORT BOOLEAN NTAPI RtlDeleteFunctionTable(PRUNTIME_FUNCTION table) {
  DynamicTable *t = dynamic_remove(0, table);
  if (!t) return FALSE;
  RtlFreeHeap(RtlProcessHeap(), 0, t);
  return TRUE;
}
EXPORT BOOLEAN NTAPI RtlInstallFunctionTableCallback(ULONG64 id, ULONG64 base, ULONG length, PVOID callback, PVOID context, PCWSTR out_of_process) {
  (void)out_of_process;
  if ((id & 3) != 3) return FALSE;      /* both low bits must be set */
  DynamicTable *t = RtlAllocateHeap(RtlProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*t));
  if (!t) return FALSE;
  t->base = base; t->end = base + length; t->table = (PRUNTIME_FUNCTION)id; t->callback = (PRUNTIME_FUNCTION (NTAPI *)(ULONG64, PVOID))callback; t->context = context;
  dynamic_lock();
  DynamicTable **tail = &g_dynamic_tables;
  while (*tail) tail = &(*tail)->next;
  *tail = t;
  dynamic_unlock();
  return TRUE;
}

/* ---- unwinding one frame -------------------------------------------------------------------------------------------------------------------------------------- */

static void remember(KNONVOLATILE_CONTEXT_POINTERS *ptrs, unsigned reg, ULONG64 *where) { if (ptrs) ptrs->Integer[reg] = where; }

static int unwind_opcode_size(BYTE code, BYTE info) {
  switch (code) {
    case UWOP_ALLOC_LARGE: return 2 + (info != 0);
    case UWOP_SAVE_NONVOL: case UWOP_SAVE_XMM128: case UWOP_EPILOG: return 2;
    case UWOP_SAVE_NONVOL_FAR: case UWOP_SAVE_XMM128_FAR: return 3;
    default: return 1;
  }
}

/* The start of the function a (possibly chained) entry belongs to. */
static const BYTE *unwind_main_function_start(const RUNTIME_FUNCTION *f, ULONG64 base) {
  while (f->UnwindData) {
    const UNWIND_INFO_HEADER *info = (const UNWIND_INFO_HEADER *)(base + f->UnwindData);
    if (!(info->VersionFlags >> 3 & UNW_FLAG_CHAININFO)) break;
    f = (const RUNTIME_FUNCTION *)((const BYTE *)(info + 1) + 2 * ((info->CountOfCodes + 1) & ~1u));
  }
  return (const BYTE *)(base + f->BeginAddress);
}
static int unwind_in_function(const BYTE *pc, ULONG64 base, const RUNTIME_FUNCTION *function) {
  ULONG64 pc_base = 0;
  if ((ULONG64)(pc - (const BYTE *)base) >= function->BeginAddress && (ULONG64)(pc - (const BYTE *)base) < function->EndAddress) return 1;
  const RUNTIME_FUNCTION *f = RtlLookupFunctionEntry((ULONG64)pc, &pc_base, NULL);
  return f && unwind_main_function_start(f, pc_base) == unwind_main_function_start(function, base);
}

/* Is `pc` at the start of a function epilogue (adds to rsp or lea of rsp, pops, then ret or a jump out of the function)? */
static int unwind_inside_epilog(const BYTE *pc, ULONG64 base, const RUNTIME_FUNCTION *function) {
  if ((pc[0] & 0xf8) == 0x48) {      /* add or lea first, with rex.W */
    switch (pc[1]) {
      case 0x81: if (pc[0] == 0x48 && pc[2] == 0xc4) { pc += 7; break; } return 0;      /* add $nnnn,%rsp */
      case 0x83: if (pc[0] == 0x48 && pc[2] == 0xc4) { pc += 4; break; } return 0;      /* add $n,%rsp */
      case 0x8d:      /* lea n(reg),%rsp */
        if (pc[0] & 0x06) return 0;
        if (((pc[2] >> 3) & 7) != 4) return 0;
        if ((pc[2] & 7) == 4) return 0;
        if ((pc[2] >> 6) == 1) { pc += 4; break; }
        if ((pc[2] >> 6) == 2) { pc += 7; break; }
        return 0;
    }
  }
  for (;;) {
    BYTE rex = 0;
    if ((*pc & 0xf0) == 0x40) rex = *pc++ & 0x0f;
    switch (*pc) {
      case 0x58: case 0x59: case 0x5a: case 0x5b: case 0x5c: case 0x5d: case 0x5e: case 0x5f: ++pc; continue;      /* pop */
      case 0xc2: case 0xc3: return 1;      /* ret */
      case 0xe9: { LONG rel; memcpy(&rel, pc + 1, 4); pc += 5 + rel; return !unwind_in_function(pc, base, function); }      /* jmp nnnn */
      case 0xeb: pc += 2 + (signed char)pc[1]; return !unwind_in_function(pc, base, function);      /* jmp n */
      case 0xf3: return pc[1] == 0xc3;      /* rep; ret */
      case 0xff:      /* jmp */
        if (rex && rex != 8) return 0;
        if (pc[1] == 0x25) return 1;
        return rex && ((pc[1] >> 3) & 7) == 4;
    }
    return 0;
  }
}

/* Runs the epilogue at `pc` on the context (it was checked with unwind_inside_epilog). */
static void unwind_interpret_epilog(const BYTE *pc, CONTEXT *c, KNONVOLATILE_CONTEXT_POINTERS *ptrs) {
  for (;;) {
    BYTE rex = 0;
    if ((*pc & 0xf0) == 0x40) rex = *pc++ & 0x0f;
    switch (*pc) {
      case 0x58: case 0x59: case 0x5a: case 0x5b: case 0x5c: case 0x5d: case 0x5e: case 0x5f: {
        const unsigned reg = *pc - 0x58 + (rex & 1) * 8;
        ULONG64 *where = (ULONG64 *)c->Rsp;
        *int_register(c, reg) = *where;
        remember(ptrs, reg, where);
        c->Rsp += 8;
        ++pc;
        continue;
      }
      case 0x81: { LONG n; memcpy(&n, pc + 2, 4); c->Rsp += n; pc += 6; continue; }      /* add $nnnn,%rsp */
      case 0x83: c->Rsp += (signed char)pc[2]; pc += 3; continue;      /* add $n,%rsp */
      case 0x8d:
        if ((pc[1] >> 6) == 1) { c->Rsp = *int_register(c, (pc[1] & 7) + (rex & 1) * 8) + (signed char)pc[2]; pc += 3; }      /* lea n(reg),%rsp */
        else { LONG n; memcpy(&n, pc + 2, 4); c->Rsp = *int_register(c, (pc[1] & 7) + (rex & 1) * 8) + n; pc += 6; }
        continue;
      case 0xc2: { USHORT n; memcpy(&n, pc + 1, 2); c->Rip = *(const ULONG64 *)c->Rsp; c->Rsp += 8 + n; return; }      /* ret $nn */
      case 0xe9: case 0xeb: case 0xc3: case 0xf3: case 0xff: c->Rip = *(const ULONG64 *)c->Rsp; c->Rsp += 8; return;
    }
    return;
  }
}

/* RtlVirtualUnwind2 (after Wine's): undoes what the function did to `c` from the point `pc` it is at (a prologue part way, a body, an epilogue) and moves `c` to the caller. */
EXPORT NTSTATUS NTAPI RtlVirtualUnwind2(ULONG type, ULONG_PTR base, ULONG_PTR pc, PRUNTIME_FUNCTION function, CONTEXT *c, BOOLEAN *machine_frame_unwound, PVOID *data, ULONG_PTR *frame_ret,
                                        KNONVOLATILE_CONTEXT_POINTERS *ptrs, ULONG_PTR *limit_low, ULONG_PTR *limit_high, PEXCEPTION_ROUTINE *handler_ret, ULONG flags) {
  (void)limit_low; (void)limit_high; (void)flags;
  ULONG64 frame = c->Rsp;
  int machine_frame = 0, chained = 0;
  ULONG prolog_offset;
  const UNWIND_INFO_HEADER *info;
  const ULONG *tail;
  if (frame_ret) *frame_ret = frame;
  if (machine_frame_unwound) *machine_frame_unwound = FALSE;
  if (!function) {      /* a leaf function: only the return address is on the stack */
    c->Rip = *(const ULONG64 *)c->Rsp;
    c->Rsp += 8;
    c->ContextFlags |= CONTEXT_UNWOUND_TO_CALL;
    if (type && data) *data = NULL;
    if (handler_ret) *handler_ret = NULL;
    return STATUS_SUCCESS;
  }
  for (;;) {
    info = (const UNWIND_INFO_HEADER *)(base + function->UnwindData);
    const BYTE *codes = (const BYTE *)(info + 1);
    const unsigned count = info->CountOfCodes;
    tail = (const ULONG *)(codes + 2 * ((count + 1) & ~1u));
    const unsigned version = info->VersionFlags & 7, flag_bits = info->VersionFlags >> 3;
    if (version != 1 && version != 2) return (NTSTATUS)0xC00000FFu;      /* STATUS_BAD_FUNCTION_TABLE */
    const unsigned frame_register = info->FrameRegOffset & 15, frame_offset = info->FrameRegOffset >> 4;
    if (frame_register) frame = *int_register(c, frame_register) - (ULONG64)frame_offset * 16;
    if (pc >= base + function->BeginAddress && pc < base + function->BeginAddress + info->SizeOfProlog) {      /* inside the prologue */
      prolog_offset = (ULONG)(pc - base - function->BeginAddress);
    } else {
      prolog_offset = ~0u;
      if (!chained && count && unwind_inside_epilog((const BYTE *)pc, base, function)) {
        unwind_interpret_epilog((const BYTE *)pc, c, ptrs);
        if (frame_ret) *frame_ret = frame_register ? c->Rsp - 8 : frame;
        if (handler_ret) *handler_ret = NULL;
        c->ContextFlags |= CONTEXT_UNWOUND_TO_CALL;
        return STATUS_SUCCESS;
      }
    }
    for (unsigned i = 0; i < count; i += unwind_opcode_size(codes[2 * i + 1] & 15, codes[2 * i + 1] >> 4)) {
      const BYTE offset = codes[2 * i], op = codes[2 * i + 1] & 15, inf = codes[2 * i + 1] >> 4;
      if (prolog_offset < offset) continue;      /* this part of the prologue had not run yet */
      switch (op) {
        case UWOP_PUSH_NONVOL: { ULONG64 *where = (ULONG64 *)c->Rsp; *int_register(c, inf) = *where; remember(ptrs, inf, where); c->Rsp += 8; break; }
        case UWOP_ALLOC_LARGE: c->Rsp += inf ? (ULONG64)(*(const USHORT *)(codes + 2 * (i + 1)) | (ULONG64)*(const USHORT *)(codes + 2 * (i + 2)) << 16) : (ULONG64)*(const USHORT *)(codes + 2 * (i + 1)) * 8; break;
        case UWOP_ALLOC_SMALL: c->Rsp += (ULONG64)inf * 8 + 8; break;
        case UWOP_SET_FPREG: c->Rsp = frame; if (frame_ret) *frame_ret = frame; break;
        case UWOP_SAVE_NONVOL: { ULONG64 *where = (ULONG64 *)(frame + (ULONG64)*(const USHORT *)(codes + 2 * (i + 1)) * 8); *int_register(c, inf) = *where; remember(ptrs, inf, where); break; }
        case UWOP_SAVE_NONVOL_FAR: {
          ULONG64 *where = (ULONG64 *)(frame + (*(const USHORT *)(codes + 2 * (i + 1)) | (ULONG64)*(const USHORT *)(codes + 2 * (i + 2)) << 16));
          *int_register(c, inf) = *where;
          remember(ptrs, inf, where);
          break;
        }
        case UWOP_SAVE_XMM128: { const M128A *where = (const M128A *)(frame + (ULONG64)*(const USHORT *)(codes + 2 * (i + 1)) * 16); memcpy(&CONTEXT_XMM(c, inf), where, sizeof(M128A)); if (ptrs) ptrs->Xmm[inf] = (ULONG64 *)where; break; }
        case UWOP_SAVE_XMM128_FAR: {
          const M128A *where = (const M128A *)(frame + (*(const USHORT *)(codes + 2 * (i + 1)) | (ULONG64)*(const USHORT *)(codes + 2 * (i + 2)) << 16));
          memcpy(&CONTEXT_XMM(c, inf), where, sizeof(M128A));
          if (ptrs) ptrs->Xmm[inf] = (ULONG64 *)where;
          break;
        }
        case UWOP_PUSH_MACHFRAME: {
          if (flag_bits & UNW_FLAG_CHAININFO) break;
          if (i + unwind_opcode_size(op, inf) < count) break;      /* (it must be the last code) */
          if (inf) c->Rsp += 8;      /* (an error code first) */
          c->Rip = *(const ULONG64 *)c->Rsp;
          c->Rsp = *(const ULONG64 *)(c->Rsp + 24);
          machine_frame = 1;
          break;
        }
        default: break;      /* UWOP_EPILOG of version 2: nothing to do */
      }
    }
    if (!(flag_bits & UNW_FLAG_CHAININFO)) break;
    function = (const RUNTIME_FUNCTION *)tail;      /* go on with the chained entry */
    chained = 1;
  }
  if (!machine_frame) {
    c->Rip = *(const ULONG64 *)c->Rsp;
    c->Rsp += 8;
    c->ContextFlags |= CONTEXT_UNWOUND_TO_CALL;
  } else {
    c->ContextFlags &= ~(DWORD)CONTEXT_UNWOUND_TO_CALL;
    if (machine_frame_unwound) *machine_frame_unwound = TRUE;
  }
  if (handler_ret) *handler_ret = NULL;
  if (!((info->VersionFlags >> 3) & type)) return STATUS_SUCCESS;      /* no handler of that kind */
  if (prolog_offset != ~0u) return STATUS_SUCCESS;      /* (inside the prologue) */
  if (handler_ret) *handler_ret = (PEXCEPTION_ROUTINE)(base + tail[0]);
  if (data) *data = (PVOID)(tail + 1);
  return STATUS_SUCCESS;
}

EXPORT PEXCEPTION_ROUTINE NTAPI RtlVirtualUnwind(ULONG type, ULONG64 base, ULONG64 pc, PRUNTIME_FUNCTION function, CONTEXT *context, PVOID *data, PULONG64 frame, KNONVOLATILE_CONTEXT_POINTERS *pointers) {
  PEXCEPTION_ROUTINE handler = NULL;
  if (!RtlVirtualUnwind2(type, base, pc, function, context, NULL, data, frame, pointers, NULL, NULL, &handler, 0)) return handler;
  context->Rip = 0;
  return NULL;
}

/* One frame up for the dispatcher and the unwinder: fills `dc` for the frame that `c` is in and moves `c` to the frame's caller. A function without unwind information is a
 * leaf: its return address is on the top of the stack. */
static PEXCEPTION_ROUTINE unwind_step(ULONG type, DISPATCHER_CONTEXT *dc, CONTEXT *c) {
  dc->ScopeIndex = 0;
  dc->Fill0 = 0;
  dc->HandlerData = NULL;
  dc->HistoryTable = NULL;
  dc->LanguageHandler = NULL;
  dc->TargetIp = 0;
  dc->ControlPc = (c->ContextFlags & CONTEXT_UNWOUND_TO_CALL) ? c->Rip - 1 : c->Rip;      /* a return address is one past the call */
  dc->FunctionEntry = RtlLookupFunctionEntry(dc->ControlPc, &dc->ImageBase, NULL);
  if (dc->FunctionEntry) {
    PEXCEPTION_ROUTINE handler = RtlVirtualUnwind(type, dc->ImageBase, dc->ControlPc, dc->FunctionEntry, c, &dc->HandlerData, &dc->EstablisherFrame, NULL);
    dc->LanguageHandler = handler;
    return handler;
  }
  dc->EstablisherFrame = c->Rsp;
  c->Rip = *(const ULONG64 *)c->Rsp;
  c->Rsp += 8;
  c->ContextFlags |= CONTEXT_UNWOUND_TO_CALL;
  return NULL;
}

static int stack_contains(ULONG64 address) {
  const ULONG64 base = *(const ULONG64 *)TEB_BYTE(TEB_RAW(NtCurrentTeb()), 0x08), limit = *(const ULONG64 *)TEB_BYTE(TEB_RAW(NtCurrentTeb()), 0x10);
  return base == 0 || (address >= limit && address < base);
}

/* ---- capture and restore ------------------------------------------------------------------------------------------------------------------------------------- */

__asm__(
    ".text\n"
    ".globl RtlCaptureContext\nRtlCaptureContext:\n"
    "  movq %rax, 0x78(%rcx)\n  movq %rcx, 0x80(%rcx)\n  movq %rdx, 0x88(%rcx)\n  movq %rbx, 0x90(%rcx)\n"
    "  leaq 8(%rsp), %rax\n  movq %rax, 0x98(%rcx)\n"
    "  movq %rbp, 0xA0(%rcx)\n  movq %rsi, 0xA8(%rcx)\n  movq %rdi, 0xB0(%rcx)\n"
    "  movq %r8, 0xB8(%rcx)\n  movq %r9, 0xC0(%rcx)\n  movq %r10, 0xC8(%rcx)\n  movq %r11, 0xD0(%rcx)\n"
    "  movq %r12, 0xD8(%rcx)\n  movq %r13, 0xE0(%rcx)\n  movq %r14, 0xE8(%rcx)\n  movq %r15, 0xF0(%rcx)\n"
    "  movq (%rsp), %rax\n  movq %rax, 0xF8(%rcx)\n"
    "  pushfq\n  popq %rax\n  movl %eax, 0x44(%rcx)\n"
    "  movw %cs, 0x38(%rcx)\n  movw %ds, 0x3A(%rcx)\n  movw %es, 0x3C(%rcx)\n  movw %fs, 0x3E(%rcx)\n  movw %gs, 0x40(%rcx)\n  movw %ss, 0x42(%rcx)\n"
    "  stmxcsr 0x34(%rcx)\n"
    "  fxsave 0x100(%rcx)\n"
    "  movl $0x10000F, 0x30(%rcx)\n"
    "  movq 0x78(%rcx), %rax\n"
    "  ret\n"
    "restore_context_raw:\n"      /* (loads every register of the CONTEXT and goes on at its Rip; RtlRestoreContext below does what the record asks for first) */
    "  ldmxcsr 0x34(%rcx)\n"
    "  fxrstor 0x100(%rcx)\n"
    "  movq 0x98(%rcx), %r8\n  movq 0xF8(%rcx), %r9\n"
    "  movq %r9, -8(%r8)\n  leaq -8(%r8), %r8\n"
    "  movq 0x78(%rcx), %rax\n  movq 0x88(%rcx), %rdx\n  movq 0x90(%rcx), %rbx\n  movq 0xA0(%rcx), %rbp\n  movq 0xA8(%rcx), %rsi\n  movq 0xB0(%rcx), %rdi\n"
    "  movq 0xC0(%rcx), %r9\n  movq 0xC8(%rcx), %r10\n  movq 0xD0(%rcx), %r11\n  movq 0xD8(%rcx), %r12\n  movq 0xE0(%rcx), %r13\n  movq 0xE8(%rcx), %r14\n  movq 0xF0(%rcx), %r15\n"
    "  movq %r8, %rsp\n"
    "  movq 0xB8(%rcx), %r8\n  movq 0x80(%rcx), %rcx\n"
    "  ret\n"
    ".section .drectve\n.ascii \" -export:RtlCaptureContext\"\n.text\n");
IMPORT void NTAPI RtlCaptureContext(CONTEXT *);
__attribute__((noreturn)) void restore_context_raw(CONTEXT *);

/* The consolidation callback of STATUS_UNWIND_CONSOLIDATE (how a C++ catch block runs: the callback is the catch funclet, it returns where to go on). It runs on the
 * current stack, under a frame whose unwind data leads to the target context - a machine frame with its Rip and Rsp, and its nonvolatile registers as saved ones -
 * so an exception thrown inside the catch block unwinds through the frames of the target, as on Windows. */
PVOID call_consolidate_callback(CONTEXT *context, PVOID (CALLBACK *callback)(EXCEPTION_RECORD *), EXCEPTION_RECORD *record);
__asm__(
    ".text\n"
    ".seh_proc call_consolidate_callback\n"
    "call_consolidate_callback:\n"
    "  subq $0x28, %rsp\n"
    "  .seh_pushframe\n"
    "  subq $0x60, %rsp\n"
    "  .seh_stackalloc 0x60\n"
    "  movq 0x90(%rcx), %rax\n  movq %rax, 0x20(%rsp)\n  .seh_savereg %rbx, 0x20\n"
    "  movq 0xA0(%rcx), %rax\n  movq %rax, 0x28(%rsp)\n  .seh_savereg %rbp, 0x28\n"
    "  movq 0xA8(%rcx), %rax\n  movq %rax, 0x30(%rsp)\n  .seh_savereg %rsi, 0x30\n"
    "  movq 0xB0(%rcx), %rax\n  movq %rax, 0x38(%rsp)\n  .seh_savereg %rdi, 0x38\n"
    "  movq 0xD8(%rcx), %rax\n  movq %rax, 0x40(%rsp)\n  .seh_savereg %r12, 0x40\n"
    "  movq 0xE0(%rcx), %rax\n  movq %rax, 0x48(%rsp)\n  .seh_savereg %r13, 0x48\n"
    "  movq 0xE8(%rcx), %rax\n  movq %rax, 0x50(%rsp)\n  .seh_savereg %r14, 0x50\n"
    "  movq 0xF0(%rcx), %rax\n  movq %rax, 0x58(%rsp)\n  .seh_savereg %r15, 0x58\n"
    "  .seh_endprologue\n"
    "  movq 0xF8(%rcx), %rax\n  movq %rax, 0x60(%rsp)\n"      /* the machine frame: Rip, then Rsp 0x18 further */
    "  movq 0x98(%rcx), %rax\n  movq %rax, 0x78(%rsp)\n"
    "  movq %r8, %rcx\n"
    "  callq *%rdx\n"
    "  addq $0x88, %rsp\n"
    "  ret\n"
    "  .seh_endproc\n");

#define STATUS_LONGJUMP ((NTSTATUS)0x80000026)
#define STATUS_UNWIND_CONSOLIDATE ((NTSTATUS)0x80000029)
/* _JUMP_BUFFER of x86-64 (setjmp.h): what STATUS_LONGJUMP goes back to. */
typedef struct { ULONG64 Frame, Rbx, Rsp, Rbp, Rsi, Rdi, R12, R13, R14, R15, Rip; ULONG MxCsr; USHORT FpCsr, Spare; M128A Xmm[10]; } TCOS_JUMP_BUFFER;

/* RtlRestoreContext(Context, ExceptionRecord): the thread goes on with the context; for STATUS_LONGJUMP with the registers of the jump buffer, for
 * STATUS_UNWIND_CONSOLIDATE at the address the consolidation callback returns. */
EXPORT void NTAPI RtlRestoreContext(CONTEXT *context, EXCEPTION_RECORD *record) {
  if (record && record->ExceptionCode == (DWORD)STATUS_LONGJUMP && record->NumberParameters >= 1) {
    const TCOS_JUMP_BUFFER *jump = (const TCOS_JUMP_BUFFER *)record->ExceptionInformation[0];
    context->Rbx = jump->Rbx; context->Rsp = jump->Rsp; context->Rbp = jump->Rbp; context->Rsi = jump->Rsi; context->Rdi = jump->Rdi;
    context->R12 = jump->R12; context->R13 = jump->R13; context->R14 = jump->R14; context->R15 = jump->R15;
    context->Rip = jump->Rip;
    for (int i = 0; i < 10; ++i) memcpy(&CONTEXT_XMM(context, i + 6), &jump->Xmm[i], sizeof(M128A));
    context->MxCsr = jump->MxCsr;
    memcpy((BYTE *)context->FltSave + 0x18, &jump->MxCsr, 4);      /* XMM_SAVE_AREA32: MxCsr, ControlWord */
    memcpy((BYTE *)context->FltSave, &jump->FpCsr, 2);
  } else if (record && record->ExceptionCode == (DWORD)STATUS_UNWIND_CONSOLIDATE && record->NumberParameters >= 1) {
    context->Rip = (ULONG64)call_consolidate_callback(context, (PVOID (CALLBACK *)(EXCEPTION_RECORD *))record->ExceptionInformation[0], record);
  }
  restore_context_raw(context);
}

/* ---- vectored handlers and the top-level filter ----------------------------------------------------------------------------------------------------------- */

#include "vectored.inc"
static LPTOP_LEVEL_EXCEPTION_FILTER g_top_level_filter;
/* kernel32's UnhandledExceptionFilter (which calls the top-level filter and starts the AeDebug debugger) takes the place of the bare top-level filter once it is loaded. */
static LONG (WINAPI *g_unhandled_hook)(PEXCEPTION_POINTERS);
EXPORT void NTAPI RtlTcosSetUnhandledExceptionHook(LONG (WINAPI *hook)(PEXCEPTION_POINTERS)) { g_unhandled_hook = hook; }
EXPORT LPTOP_LEVEL_EXCEPTION_FILTER NTAPI RtlSetUnhandledExceptionFilter(LPTOP_LEVEL_EXCEPTION_FILTER filter) {
  LPTOP_LEVEL_EXCEPTION_FILTER old = g_top_level_filter;
  g_top_level_filter = filter;
  return old;
}

/* ---- dispatching an exception ------------------------------------------------------------------------------------------------------------------------------- */

/* Every frame handler is called through one of two small functions whose own frames have handlers, as Windows' RtlpExecuteHandlerForException and
 * RtlpExecuteHandlerForUnwind do. Each keeps the DISPATCHER_CONTEXT of the dispatch or unwind that called it at its establisher frame + 0x20, so that an exception
 * raised inside the handler (a nested exception), when its own dispatch or unwind walks up through that frame, can see where the first one was:
 * - tcos_nested_exception_handler (dispatch only): the dispatch of the new exception gets ExceptionNestedException with the establisher frame the first dispatch was
 *   at; the frames up to that one see EXCEPTION_NESTED_CALL.
 * - tcos_unwind_exception_handler (dispatch and unwind): ExceptionCollidedUnwind, with the state of the first unwind (the frame it was at and its CONTEXT) copied
 *   into the caller's DISPATCHER_CONTEXT: the new dispatch or unwind goes on from the frame the first unwind was unwinding (an unwind sees that frame with
 *   EXCEPTION_COLLIDED_UNWIND), and the frames between are passed over. */
EXCEPTION_DISPOSITION tcos_nested_exception_handler(EXCEPTION_RECORD *record, PVOID frame, CONTEXT *context, DISPATCHER_CONTEXT *dc);
EXCEPTION_DISPOSITION tcos_unwind_exception_handler(EXCEPTION_RECORD *record, PVOID frame, CONTEXT *context, DISPATCHER_CONTEXT *dc);
EXCEPTION_DISPOSITION call_seh_handler(EXCEPTION_RECORD *record, PVOID frame, CONTEXT *context, DISPATCHER_CONTEXT *dc, PEXCEPTION_ROUTINE handler);
EXCEPTION_DISPOSITION call_unwind_handler(EXCEPTION_RECORD *record, PVOID frame, CONTEXT *context, DISPATCHER_CONTEXT *dc, PEXCEPTION_ROUTINE handler);
__asm__(
    ".text\n"
    ".seh_proc call_seh_handler\n"
    "call_seh_handler:\n"
    "  subq $0x28, %rsp\n"
    "  .seh_stackalloc 0x28\n"
    "  .seh_endprologue\n"
    "  .seh_handler tcos_nested_exception_handler, @except\n"
    "  movq %r9, 0x20(%rsp)\n"      /* the DISPATCHER_CONTEXT, at the establisher frame + 0x20 */
    "  callq *0x50(%rsp)\n"         /* the handler: the fifth argument */
    "  nop\n"
    "  addq $0x28, %rsp\n"
    "  ret\n"
    "  .seh_endproc\n"
    ".seh_proc call_unwind_handler\n"
    "call_unwind_handler:\n"
    "  subq $0x28, %rsp\n"
    "  .seh_stackalloc 0x28\n"
    "  .seh_endprologue\n"
    "  .seh_handler tcos_unwind_exception_handler, @except, @unwind\n"
    "  movq %r9, 0x20(%rsp)\n"
    "  callq *0x50(%rsp)\n"
    "  nop\n"
    "  addq $0x28, %rsp\n"
    "  ret\n"
    "  .seh_endproc\n");

static const DISPATCHER_CONTEXT *outer_dispatch(PVOID frame) { return *(DISPATCHER_CONTEXT *const *)((BYTE *)frame + 0x20); }
__attribute__((used)) EXCEPTION_DISPOSITION tcos_nested_exception_handler(EXCEPTION_RECORD *record, PVOID frame, CONTEXT *context, DISPATCHER_CONTEXT *dc) {
  (void)context;
  if (record->ExceptionFlags & (EXCEPTION_UNWINDING | EXCEPTION_EXIT_UNWIND)) return ExceptionContinueSearch;
  dc->EstablisherFrame = outer_dispatch(frame)->EstablisherFrame;
  return ExceptionNestedException;
}
__attribute__((used)) EXCEPTION_DISPOSITION tcos_unwind_exception_handler(EXCEPTION_RECORD *record, PVOID frame, CONTEXT *context, DISPATCHER_CONTEXT *dc) {
  (void)record; (void)context;
  const DISPATCHER_CONTEXT *outer = outer_dispatch(frame);
  dc->ControlPc = outer->ControlPc;
  dc->ImageBase = outer->ImageBase;
  dc->FunctionEntry = outer->FunctionEntry;
  dc->EstablisherFrame = outer->EstablisherFrame;
  dc->LanguageHandler = outer->LanguageHandler;
  dc->HandlerData = outer->HandlerData;
  dc->HistoryTable = outer->HistoryTable;
  dc->ScopeIndex = outer->ScopeIndex;
  *dc->ContextRecord = *outer->ContextRecord;
  dc->ContextRecord->ContextFlags &= ~(DWORD)0x40;      /* (a CONTEXT alone: no CONTEXT_EX follows the copy) */
  return ExceptionCollidedUnwind;
}

/* After a collided unwind: the frame the DISPATCHER_CONTEXT names (its ControlPc and function, `c` the CONTEXT in it) is taken off `c`, which then is in its caller. */
static void unwind_collided_frame(const DISPATCHER_CONTEXT *dc, CONTEXT *c) {
  PVOID data = NULL;
  ULONG64 frame = 0;
  RtlVirtualUnwind(UNW_FLAG_NHANDLER, dc->ImageBase, dc->ControlPc, dc->FunctionEntry, c, &data, &frame, NULL);
}

/* The handlers of the frames from the one `context` is in, outwards. TRUE: a handler wants the thread to go on with `context` (which it may have changed). FALSE: nobody handled it. */
static BOOLEAN dispatch_exception(EXCEPTION_RECORD *record, CONTEXT *context);
EXPORT BOOLEAN NTAPI RtlDispatchException(EXCEPTION_RECORD *record, CONTEXT *context) {
  if (!dispatch_exception(record, context)) return FALSE;
  vectored_call(&g_vectored_continue_list, record, context);
  return TRUE;
}
static BOOLEAN dispatch_exception(EXCEPTION_RECORD *record, CONTEXT *context) {
  if (vectored_call(&g_vectored_exception_list, record, context) == EXCEPTION_CONTINUE_EXECUTION) return TRUE;
  CONTEXT current = *context, own;
  current.ContextFlags &= ~(DWORD)0x40;      /* (the unwound contexts are CONTEXTs alone: no CONTEXT_EX and extended state follow them) */
  DISPATCHER_CONTEXT dc;
  EXCEPTION_RECORD again;
  ULONG64 nested_frame = 0;      /* (a nested exception: the frame the first dispatch was at, up to which the handlers see EXCEPTION_NESTED_CALL) */
  for (unsigned depth = 0; depth < MAX_FRAMES && current.Rip != 0; ++depth) {
    own = current;
    PEXCEPTION_ROUTINE handler = unwind_step(UNW_FLAG_EHANDLER, &dc, &current);
  next_handler:
    if (!stack_contains(dc.EstablisherFrame)) return FALSE;
    if (!handler) continue;
    dc.ContextRecord = &own;
    for (;;) {
      const EXCEPTION_DISPOSITION d = call_seh_handler(record, (PVOID)dc.EstablisherFrame, context, &dc, handler);
      if (nested_frame && dc.EstablisherFrame == nested_frame) {      /* (the frame the nested exception came from has had it: the frames outside see it as it is) */
        record->ExceptionFlags &= ~(DWORD)EXCEPTION_NESTED_CALL;
        nested_frame = 0;
      }
      if (d == ExceptionNestedException) {
        record->ExceptionFlags |= EXCEPTION_NESTED_CALL;
        if (dc.EstablisherFrame > nested_frame) nested_frame = dc.EstablisherFrame;
        break;
      }
      if (d == ExceptionCollidedUnwind) {
        /* The exception came from an unwind handler: the search goes on with the frame that unwind was at (its CONTEXT is in `own` now), whose handler is called
         * next, then outwards from it; the frames in between are passed over. */
        current = own;
        unwind_collided_frame(&dc, &current);
        handler = dc.LanguageHandler;
        goto next_handler;
      }
      if (d == ExceptionContinueExecution) {
        if (!(record->ExceptionFlags & EXCEPTION_NONCONTINUABLE)) return TRUE;
        /* A handler may not resume a noncontinuable exception: that is an exception of its own, which the same frame's handler (from where it left off) and the frames
         * outside get to see. */
        again.ExceptionCode = (DWORD)STATUS_NONCONTINUABLE_EXCEPTION_;
        again.ExceptionFlags = EXCEPTION_NONCONTINUABLE;
        again.ExceptionRecord = record;
        again.ExceptionAddress = record->ExceptionAddress;
        again.NumberParameters = 0;
        record = &again;
        continue;
      }
      if (d == ExceptionContinueSearch) break;
      return FALSE;
    }
  }
  return FALSE;
}

static void report_unhandled(const EXCEPTION_RECORD *record) {
  HANDLE err = NtCurrentPeb()->ProcessParameters ? NtCurrentPeb()->ProcessParameters->StandardError : NULL;
  if (!err) return;
  char text[96] = "Unhandled exception 0x";
  unsigned n = (unsigned)strlen(text);
  for (int shift = 28; shift >= 0; shift -= 4) text[n++] = "0123456789ABCDEF"[(record->ExceptionCode >> shift) & 15];
  const char *at = " at 0x";
  for (unsigned i = 0; at[i]; ++i) text[n++] = at[i];
  for (int shift = 60; shift >= 0; shift -= 4) text[n++] = "0123456789ABCDEF"[((ULONG64)record->ExceptionAddress >> shift) & 15];
  text[n++] = '\n';
  IO_STATUS_BLOCK iosb;
  NtWriteFile(err, NULL, NULL, NULL, &iosb, text, n, NULL, NULL);
}

/* ---- the debugger ------------------------------------------------------------------------------------------------------------------------------------------ */

#define DBG_CONTINUE_STATUS ((NTSTATUS)0x00010002)
#define DBG_EXCEPTION_HANDLED_STATUS ((NTSTATUS)0x00010001)
static BOOL being_debugged(void) { return NtCurrentPeb()->BeingDebugged != 0; }
/* The debugger attached to the process (if any) is told about the exception and answers: TRUE if it handled it (the program goes on where the context says; a breakpoint
 * the kernel reported at the int3 itself is stepped over, as the processor does after one). */
static BOOL debugger_handled(EXCEPTION_RECORD *record, CONTEXT *context, BOOLEAN first_chance) {
  if (!being_debugged()) return FALSE;
  /* The debugger reads (GetThreadContext) and may change a copy of the context, with its CONTEXT_EX and XSTATE where it has them: what it sets takes effect if it
   * continues the thread (it goes on from the copy here), not for the handlers if it passes the exception on - as on Windows. The copy keeps the context's place
   * within 64 bytes, so that its XSTATE stays aligned. */
  BYTE buffer[sizeof(CONTEXT) + 0x20 + 64 + 3072 + 64] __attribute__((aligned(64)));
  ULONG length = sizeof(CONTEXT);
  const ULONG all_length = ((const ULONG *)(context + 1))[1];      /* CONTEXT_EX.All.Length: from the CONTEXT to the end of the XSTATE */
  if ((context->ContextFlags & 0x40 /* CONTEXT_XSTATE */) && all_length >= sizeof(CONTEXT) && all_length <= sizeof(buffer) - 64) length = all_length;
  CONTEXT *seen = (CONTEXT *)(buffer + ((ULONG_PTR)context & 63));
  memcpy(seen, context, length);
  if (length == sizeof(CONTEXT)) seen->ContextFlags &= ~(DWORD)0x40;
  /* DBG_CONTINUE and DBG_EXCEPTION_HANDLED both end the dispatch: the thread goes on (as Windows' KiDispatchException does for either); DBG_EXCEPTION_NOT_HANDLED
   * passes the exception on to the handlers. */
  const NTSTATUS answer = NtTcosDebugException(record, first_chance, seen);
  if (answer != DBG_CONTINUE_STATUS && answer != DBG_EXCEPTION_HANDLED_STATUS) return FALSE;
  NtContinue(seen, FALSE);
  return TRUE;
}

/* Nobody handled it: the top-level filter gets its say, then the process ends with the exception's code. */
#define TEB_REMOTE_BREAK(teb) (*(BYTE *)((BYTE *)(teb) + 0x1668))      /* set in the thread DbgUiIssueRemoteBreakin makes */
static __attribute__((noreturn, noinline)) void unhandled_exception(EXCEPTION_RECORD *record, CONTEXT *context) {
  if (TEB_REMOTE_BREAK(NtCurrentTeb()) == 1) RtlExitUserThread(0);      /* (DbgUiRemoteBreakin ignores a breakpoint nobody handled) */
  if (TEB_REMOTE_BREAK(NtCurrentTeb()) == 2) {      /* (so does the first breakpoint of a program: it goes on after the int3, as Windows' __except around it does) */
    TEB_REMOTE_BREAK(NtCurrentTeb()) = 0;
    if (record->ExceptionCode == 0x80000003u /* STATUS_BREAKPOINT */) context->Rip++;
    NtContinue(context, FALSE);
  }
  if (g_init_guard && g_init_guard_teb == NtCurrentTeb()) __builtin_longjmp(g_init_guard, 1);      /* (a library's entry point failed: see call_library_entry) */
  EXCEPTION_POINTERS pointers = {record, context};
  /* The filter RtlSetUnhandledExceptionFilter set takes the place of kernel32's UnhandledExceptionFilter, as on Windows (where kernel32 sets its own that way). */
  if (g_top_level_filter) {
    if (g_top_level_filter(&pointers) == EXCEPTION_CONTINUE_EXECUTION) NtContinue(context, FALSE);
  } else if (g_unhandled_hook) {
    if (g_unhandled_hook(&pointers) == EXCEPTION_CONTINUE_EXECUTION) NtContinue(context, FALSE);
  }
  /* Then the debugger's second chance (kernel32's filter leaves it to one that is attached, or that it started post mortem), as on Windows, where the filter is a
   * handler of the thread's first frame. */
  if (debugger_handled(record, context, FALSE)) NtContinue(context, FALSE);
  report_unhandled(record);
  RawNtRaiseException(record, context, FALSE);
  RtlExitUserProcess((NTSTATUS)record->ExceptionCode);
  for (;;) {}
}

/* The kernel starts the thread here when the program faults (see dispatch_exception in src/Process/WindowsException.cpp), with Windows' layout at rsp: the CONTEXT,
 * its CONTEXT_EX at 0x4D0 (and the XSTATE it points to at 0x5C0), the EXCEPTION_RECORD at 0x4F0 and the machine frame at 0x590. The machine frame is what lets the
 * unwinder get from the handlers' frames to the faulting instruction (UWOP_PUSH_MACHFRAME, .seh_pushframe); the non-volatile registers come from the CONTEXT.
 * The record and the CONTEXT are found from rsp alone (a program that hooks this function enters it with other registers). */
__attribute__((noreturn, noinline)) void tcos_dispatch_exception(EXCEPTION_RECORD *record, CONTEXT *context) {
  if (record->ExceptionCode == 0xC0000409u /* STATUS_STACK_BUFFER_OVERRUN */ && (record->ExceptionFlags & EXCEPTION_NONCONTINUABLE)) {
    /* __fastfail (INT 29): the process is in a state nothing may run in. No handler and no filter sees it - a debugger has it as a second chance - and it ends. */
    if (debugger_handled(record, context, FALSE)) NtContinue(context, FALSE);
    RawNtRaiseException(record, context, FALSE);
    RtlExitUserProcess((NTSTATUS)record->ExceptionCode);
  }
  /* The kernel gives a breakpoint's CONTEXT a byte back from where the thread would go on - at an INT3, as on Windows, which is what the handlers see (one that goes
   * on steps over it). The debugger's first chance has it where the thread would go on, as Wine shows it. */
  const BOOL breakpoint = record->ExceptionCode == 0x80000003u /* STATUS_BREAKPOINT */;
  if (breakpoint) context->Rip++;
  if (debugger_handled(record, context, TRUE)) NtContinue(context, FALSE);
  if (breakpoint) context->Rip--;
  if (RtlDispatchException(record, context)) NtContinue(context, FALSE);
  unhandled_exception(record, context);
}
/* Wow64PrepareForException: what a WoW64 process's 64-bit ntdll calls first with the exception (record, context) - set by wow64.dll, which this system's
 * WoW64 does not load (its 32-bit side is the kernel's), so it stays NULL; KiUserExceptionDispatcher reads it as Windows' does, which programs check for. */
void *tcos_wow64_prepare_for_exception = 0;
__asm__(
    ".text\n"
    ".globl KiUserExceptionDispatcher\n"
    ".seh_proc KiUserExceptionDispatcher\n"
    "KiUserExceptionDispatcher:\n"
    "  .seh_pushframe\n"
    "  .seh_stackalloc 0x590\n"
    "  .seh_savereg %rbx, 0x90\n"
    "  .seh_savereg %rbp, 0xa0\n"
    "  .seh_savereg %rsi, 0xa8\n"
    "  .seh_savereg %rdi, 0xb0\n"
    "  .seh_savereg %r12, 0xd8\n"
    "  .seh_savereg %r13, 0xe0\n"
    "  .seh_savereg %r14, 0xe8\n"
    "  .seh_savereg %r15, 0xf0\n"
    "  .seh_endprologue\n"
    "  cld\n"
    "  movq tcos_wow64_prepare_for_exception(%rip), %rax\n"
    "  testq %rax, %rax\n"
    "  jz 1f\n"
    "  movq %rsp, %rdx\n"
    "  leaq 0x4f0(%rsp), %rcx\n"
    "  subq $0x20, %rsp\n"
    "  call *%rax\n"
    "  addq $0x20, %rsp\n"
    "1:\n"
    "  movq %rsp, %rdx\n"           /* the CONTEXT */
    "  leaq 0x4f0(%rsp), %rcx\n"    /* the EXCEPTION_RECORD */
    "  call tcos_dispatch_exception\n"
    "  int3\n"
    "  .seh_endproc\n"
    ".section .drectve\n.ascii \" -export:KiUserExceptionDispatcher\"\n.text\n");

EXPORT void NTAPI RtlRaiseException(EXCEPTION_RECORD *record) {
  CONTEXT context;
  RtlCaptureContext(&context);
  /* The exception is raised where RtlRaiseException was called from: take this function's frame off the context, as if it had returned. */
  DISPATCHER_CONTEXT dc;
  unwind_step(UNW_FLAG_NHANDLER, &dc, &context);
  context.ContextFlags &= ~(DWORD)CONTEXT_UNWOUND_TO_CALL;
  record->ExceptionAddress = (PVOID)context.Rip;
  if (being_debugged()) RawNtRaiseException(record, &context, TRUE);      /* (as Windows: with a debugger, the kernel raises it - it comes back at KiUserExceptionDispatcher) */
  if (RtlDispatchException(record, &context)) NtContinue(&context, FALSE);
  unhandled_exception(record, &context);
}
EXPORT void NTAPI RtlRaiseStatus(NTSTATUS status) {
  EXCEPTION_RECORD record = {(DWORD)status, EXCEPTION_NONCONTINUABLE, NULL, NULL, 0, {0}};
  RtlRaiseException(&record);
}
/* NtRaiseException is the kernel's: the first chance comes back at KiUserExceptionDispatcher (the debugger, then the handlers), the last one ends the process. */
TCOS_WRAPPED_EXPORT NTSTATUS NTAPI TCOS_WRAPPED_NAME(NtRaiseException)(EXCEPTION_RECORD *record, CONTEXT *context, BOOLEAN first_chance) {
  return RawNtRaiseException(record, context, first_chance);
}

/* ---- unwinding to a frame ----------------------------------------------------------------------------------------------------------------------------------- */

/* Walks the frames from the caller of RtlUnwindEx out to `target_frame` (NULL: all of them), giving each frame's handler its chance to clean up (EXCEPTION_UNWINDING), then
 * continues at `target_ip` in the target frame with `return_value` in RAX. */
EXPORT void NTAPI RtlUnwindEx(PVOID target_frame, PVOID target_ip, EXCEPTION_RECORD *record, PVOID return_value, CONTEXT *original, PUNWIND_HISTORY_TABLE history) {
  EXCEPTION_RECORD local;
  CONTEXT own, next;
  CONTEXT *const context_buffer = original ? original : &own;      /* (Windows unwinds in the caller's CONTEXT, which the handlers and the callback see) */
#define context (*context_buffer)
  DISPATCHER_CONTEXT dc;
  RtlCaptureContext(&context);
  /* start at the caller of this function */
  unwind_step(UNW_FLAG_NHANDLER, &dc, &context);
  if (record) {
    local = *record;
  } else {
    memset(&local, 0, sizeof(local));
    local.ExceptionCode = (DWORD)STATUS_UNWIND_;
    local.ExceptionAddress = (PVOID)context.Rip;
  }
  local.ExceptionFlags |= EXCEPTION_UNWINDING | (target_frame ? 0 : EXCEPTION_EXIT_UNWIND);
  next = context;
  for (unsigned depth = 0; depth < MAX_FRAMES && next.Rip != 0; ++depth) {
    PEXCEPTION_ROUTINE handler = unwind_step(UNW_FLAG_UHANDLER, &dc, &next);
  unwind_frame:
    if (!dc.EstablisherFrame || !stack_contains(dc.EstablisherFrame)) break;
    const int at_target = target_frame && dc.EstablisherFrame == (ULONG64)target_frame;
    if (handler) {
      dc.ContextRecord = &context;
      dc.TargetIp = (ULONG64)target_ip;
      dc.HistoryTable = history;
      if (at_target) local.ExceptionFlags |= EXCEPTION_TARGET_UNWIND;
      const EXCEPTION_DISPOSITION d = call_unwind_handler(&local, (PVOID)dc.EstablisherFrame, &context, &dc, handler);
      if (d == ExceptionCollidedUnwind) {
        /* The handler started this unwind while another unwind was calling it: this one takes over where that one was - the frame it was unwinding (its CONTEXT
         * is in `context` now), which sees EXCEPTION_COLLIDED_UNWIND, then the frames outside it. */
        next = context;
        unwind_collided_frame(&dc, &next);
        handler = dc.LanguageHandler;
        local.ExceptionFlags |= EXCEPTION_COLLIDED_UNWIND;
        goto unwind_frame;
      }
      if (d != ExceptionContinueSearch) {      /* (an unwind handler may only go on with the search) */
        EXCEPTION_RECORD invalid = {(DWORD)0xC0000026u /* STATUS_INVALID_DISPOSITION */, EXCEPTION_NONCONTINUABLE, &local, (PVOID)context.Rip, 0, {0}};
        RtlRaiseException(&invalid);
      }
      local.ExceptionFlags &= ~(DWORD)EXCEPTION_COLLIDED_UNWIND;
    }
    if (at_target) break;
    context = next;
  }
  context.Rax = (ULONG64)return_value;
  if (local.ExceptionCode != (DWORD)STATUS_UNWIND_CONSOLIDATE) context.Rip = (ULONG64)target_ip;      /* (a consolidation goes on where its callback says) */
  context.ContextFlags &= ~(DWORD)CONTEXT_UNWOUND_TO_CALL;
  RtlRestoreContext(&context, &local);
#undef context
}
EXPORT void NTAPI RtlUnwind(PVOID target_frame, PVOID target_ip, EXCEPTION_RECORD *record, PVOID return_value) {
  CONTEXT context;
  RtlUnwindEx(target_frame, target_ip, record, return_value, &context, NULL);
}

/* Is `pc` in committed memory that can run? (A return address without unwind information is taken only from there.) */
static int code_at(ULONG64 pc) {
  MEMORY_BASIC_INFORMATION mbi;
  SIZE_T got = 0;
  if (!NT_SUCCESS(NtQueryVirtualMemory(NtCurrentProcess(), (PVOID)pc, 0 /* MemoryBasicInformation */, &mbi, sizeof(mbi), &got))) return 0;
  return mbi.State == MEM_COMMIT && (mbi.Protect & 0xF0 /* PAGE_EXECUTE, _READ, _READWRITE, _WRITECOPY */) != 0 && !(mbi.Protect & 0x100 /* PAGE_GUARD */);
}

/* The return addresses of the callers of the function that called this one (the return address into that function and `skip` more are left out), by the unwind information, as Windows'
 * RtlWalkFrameChain finds them: the walk ends at a return address of 0, at a frame outside the thread's stack, and at a frame that has no unwind information - that
 * return address itself is still reported if it is code, but nothing beyond it (a frame without unwind information cannot be taken apart). The callbacks of
 * RtlInstallFunctionTableCallback are not asked. `hash` (if not NULL) is the sum of the addresses reported. */
static __attribute__((noinline)) ULONG walk_frame_chain(ULONG skip, ULONG count, PVOID *frames, PULONG hash) {
  CONTEXT context;
  RtlCaptureContext(&context);      /* (in this function: the first step leaves it, the second its caller) */
  ULONG got = 0, seen = 0, sum = 0;
  skip += 1;
  for (unsigned depth = 0; depth < MAX_FRAMES && got < count; ++depth) {
    ULONG64 image = 0, frame = 0;
    PVOID data = NULL;
    const ULONG64 control_pc = depth ? context.Rip - 1 : context.Rip;      /* (a return address is one past its call) */
    PRUNTIME_FUNCTION function = lookup_function(control_pc, &image, 0);
    if (!function) break;
    PEXCEPTION_ROUTINE handler = NULL;
    if (RtlVirtualUnwind2(UNW_FLAG_NHANDLER, image, control_pc, function, &context, NULL, &data, &frame, NULL, NULL, NULL, &handler, 0)) break;
    if (!context.Rip || !stack_contains(context.Rsp)) break;
    const int unwindable = lookup_function(context.Rip - 1, &image, 0) != NULL;
    if (!unwindable && !code_at(context.Rip)) break;
    if (seen++ >= skip) {
      frames[got++] = (PVOID)context.Rip;
      sum += (ULONG)context.Rip;
    }
    if (!unwindable) break;
  }
  if (hash) *hash = sum;
  __asm__ volatile("" ::: "memory");      /* (no tail call into here from the exports: their own frame is the one left out) */
  return got;
}

EXPORT USHORT NTAPI RtlCaptureStackBackTrace(ULONG skip, ULONG count, PVOID *frames, PULONG hash) {
  const ULONG got = walk_frame_chain(skip, count, frames, hash);
  __asm__ volatile("" ::: "memory");
  return (USHORT)got;
}
/* RtlWalkFrameChain(Callers, Count, Flags): the frames to skip are in bits 8 and up of the flags (RTL_STACK_WALKING_MODE_FRAMES_TO_SKIP_SHIFT); in user mode the
 * stack walked is the user-mode one whatever RTL_WALK_USER_MODE_STACK says. */
EXPORT ULONG NTAPI RtlWalkFrameChain(PVOID *callers, ULONG count, ULONG flags) {
  const ULONG got = walk_frame_chain(flags >> 8, count, callers, NULL);
  __asm__ volatile("" ::: "memory");
  return got;
}
/* RtlGetCallersAddress(CallersAddress, CallersCaller): the return address into the caller of the function that called it, and the one above that; NULL where the
 * stack has no more frames. */
EXPORT void NTAPI RtlGetCallersAddress(PVOID *caller, PVOID *caller_of_caller) {
  PVOID frames[2] = { NULL, NULL };
  walk_frame_chain(1, 2, frames, NULL);      /* (the return address into the function that called this one is left out) */
  __asm__ volatile("" ::: "memory");
  if (caller) *caller = frames[0];
  if (caller_of_caller) *caller_of_caller = frames[1];
}

/* ---- the C language handler (__try/__except/__finally of Microsoft and clang-style code) ------------------------------------------------------------- */

typedef struct { ULONG BeginAddress, EndAddress, HandlerAddress, JumpTarget; } C_SCOPE_RECORD;
typedef struct { ULONG Count; C_SCOPE_RECORD ScopeRecord[1]; } C_SCOPE_TABLE;
typedef LONG (*C_FILTER)(EXCEPTION_POINTERS *, PVOID);
typedef void (*C_TERMINATION)(BOOLEAN, PVOID);

EXPORT EXCEPTION_DISPOSITION __C_specific_handler(EXCEPTION_RECORD *record, PVOID frame, CONTEXT *context, DISPATCHER_CONTEXT *dc) {
  const C_SCOPE_TABLE *table = (const C_SCOPE_TABLE *)dc->HandlerData;
  const ULONG64 base = dc->ImageBase;
  if (record->ExceptionFlags & (EXCEPTION_UNWINDING | EXCEPTION_EXIT_UNWIND)) {
    for (ULONG i = dc->ScopeIndex; i < table->Count; ++i) {
      const C_SCOPE_RECORD *s = &table->ScopeRecord[i];
      if (dc->ControlPc < base + s->BeginAddress || dc->ControlPc >= base + s->EndAddress) continue;
      if (s->JumpTarget) continue;      /* an __except scope has nothing to run while unwinding */
      if ((record->ExceptionFlags & EXCEPTION_TARGET_UNWIND) && dc->TargetIp >= base + s->BeginAddress && dc->TargetIp < base + s->EndAddress) return ExceptionContinueSearch;
      dc->ScopeIndex = i + 1;
      ((C_TERMINATION)(base + s->HandlerAddress))(TRUE, frame);
    }
    return ExceptionContinueSearch;
  }
  for (ULONG i = dc->ScopeIndex; i < table->Count; ++i) {
    const C_SCOPE_RECORD *s = &table->ScopeRecord[i];
    if (dc->ControlPc < base + s->BeginAddress || dc->ControlPc >= base + s->EndAddress) continue;
    if (!s->JumpTarget) continue;      /* a __finally scope */
    if (s->HandlerAddress != EXCEPTION_EXECUTE_HANDLER) {
      EXCEPTION_POINTERS pointers = {record, context};
      dc->ScopeIndex = i + 1;      /* an exception raised in the filter goes on with the next scope */
      const LONG verdict = ((C_FILTER)(base + s->HandlerAddress))(&pointers, frame);
      if (verdict == EXCEPTION_CONTINUE_SEARCH) continue;
      if (verdict == EXCEPTION_CONTINUE_EXECUTION) return ExceptionContinueExecution;
    }
    RtlUnwindEx(frame, (PVOID)(base + s->JumpTarget), record, (PVOID)(ULONG_PTR)record->ExceptionCode, dc->ContextRecord, dc->HistoryTable);      /* (the __except block finds the code in RAX, as GetExceptionCode() reads it) */
  }
  return ExceptionContinueSearch;
}

/* ---- DbgUi: what a debugger uses to talk to the kernel (the debug object of the thread is kept in its TEB) ------------------------------------------------- */

IMPORT NTSTATUS NTAPI NtCreateDebugObject(PHANDLE, ULONG, POBJECT_ATTRIBUTES, ULONG);
IMPORT NTSTATUS NTAPI NtWaitForDebugEvent(HANDLE, BOOLEAN, PLARGE_INTEGER, PVOID);
IMPORT NTSTATUS NTAPI NtDebugContinue(HANDLE, PVOID, NTSTATUS);
IMPORT NTSTATUS NTAPI NtRemoveProcessDebug(HANDLE, HANDLE);
IMPORT NTSTATUS NTAPI NtDebugActiveProcess(HANDLE, HANDLE);
IMPORT NTSTATUS NTAPI NtClose(HANDLE);
EXPORT void NTAPI RtlExitUserThread(NTSTATUS);
#define TEB_DEBUG_OBJECT(teb) (*(HANDLE *)((BYTE *)(teb) + 0x1660))
EXPORT __attribute__((naked)) void NTAPI DbgBreakPoint(void) { __asm__ volatile("int3\n\tret"); }
EXPORT HANDLE NTAPI DbgUiGetThreadDebugObject(void) { return TEB_DEBUG_OBJECT(NtCurrentTeb()); }
EXPORT void NTAPI DbgUiSetThreadDebugObject(HANDLE object) { TEB_DEBUG_OBJECT(NtCurrentTeb()) = object; }
EXPORT NTSTATUS NTAPI DbgUiConnectToDbg(void) {
  if (TEB_DEBUG_OBJECT(NtCurrentTeb())) return STATUS_SUCCESS;
  OBJECT_ATTRIBUTES attributes = {sizeof(attributes), NULL, NULL, 0, NULL, NULL};
  HANDLE object = NULL;
  const NTSTATUS status = NtCreateDebugObject(&object, 0x1F000F, &attributes, 1 /* DEBUG_KILL_ON_CLOSE */);
  if (NT_SUCCESS(status)) TEB_DEBUG_OBJECT(NtCurrentTeb()) = object;
  return status;
}
EXPORT NTSTATUS NTAPI DbgUiWaitStateChange(PVOID state_change, PLARGE_INTEGER timeout) { return NtWaitForDebugEvent(TEB_DEBUG_OBJECT(NtCurrentTeb()), TRUE, timeout, state_change); }
EXPORT NTSTATUS NTAPI DbgUiContinue(PVOID client_id, NTSTATUS status) { return NtDebugContinue(TEB_DEBUG_OBJECT(NtCurrentTeb()), client_id, status); }
EXPORT NTSTATUS NTAPI DbgUiStopDebugging(HANDLE process) { return NtRemoveProcessDebug(process, TEB_DEBUG_OBJECT(NtCurrentTeb())); }
/* The thread that DbgUiIssueRemoteBreakin makes in the program runs this: the breakpoint is the debugger's way in. */
EXPORT void NTAPI DbgUiRemoteBreakin(PVOID parameter) {
  (void)parameter;
  TEB_REMOTE_BREAK(NtCurrentTeb()) = 1;
  if (being_debugged()) DbgBreakPoint();
  RtlExitUserThread(0);
}
EXPORT NTSTATUS NTAPI DbgUiIssueRemoteBreakin(HANDLE process) {
  HANDLE thread = NULL;
  const NTSTATUS status = NtCreateThreadEx(&thread, 0x1FFFFF, NULL, process, (PVOID)DbgUiRemoteBreakin, NULL, 0, 0, 0, 0, NULL);
  if (NT_SUCCESS(status)) NtClose(thread);
  return status;
}
EXPORT NTSTATUS NTAPI DbgUiDebugActiveProcess(HANDLE process) {
  NTSTATUS status = NtDebugActiveProcess(process, TEB_DEBUG_OBJECT(NtCurrentTeb()));
  if (NT_SUCCESS(status)) {
    status = DbgUiIssueRemoteBreakin(process);
    if (!NT_SUCCESS(status)) DbgUiStopDebugging(process);
  }
  return status;
}
