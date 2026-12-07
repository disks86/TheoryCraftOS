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

/* The calls of the window manager into user32.dll (docs/win32k/User.md). As on Windows, win32k calls a window procedure, a hook or a timer procedure of a thread by
 * entering user mode at ntdll's KiUserCallbackDispatcher, which calls the function of PEB->KernelCallbackTable the kernel names with the input it copied to the
 * thread's stack; the function ends the call with NtCallbackReturn, and the service that made it goes on in the kernel. The table is set when the library is loaded
 * (DllMain). Its one entry here, user_callback_upcall, makes one upcall: the input is the upcall's record (UserUpcall), the output the procedure's result (8 bytes)
 * followed by the record's payload - the structure lparam pointed to - as the procedure left it. Included by user32.c. */
typedef unsigned long long UINT64_;
typedef unsigned int UINT32_;
typedef unsigned short UINT16_;
#ifdef __i386__
typedef unsigned long U_;            /* every argument of a procedure is one register */
#define PROC_CALL_ __stdcall         /* (window procedures, hooks and timer procedures take their arguments off the stack) */
#else
typedef unsigned long long U_;
#define PROC_CALL_
#endif

/* The record of an upcall, as the kernel writes it (Win32kUser.hpp: UpcallRecord), then payload_len bytes of payload. */
typedef struct {
  UINT64_ id;
  UINT32_ kind, flags;
  UINT64_ proc, hwnd;
  UINT32_ msg, payload_len;
  UINT64_ wparam, lparam, extra[3];
  UINT16_ fix_at, fix_to;
  UINT32_ reserved;
  BYTE payload[];
} UserUpcall;
_Static_assert(__builtin_offsetof(UserUpcall, payload) == 88, "the record the kernel writes");
#define UPF_CREATESTRUCT 1
#define UPF_PAYLOAD_LPARAM 2
#define KIND_WNDPROC 1
#define KIND_HOOK 2
#define KIND_WINEVENT 3
#define KIND_SENDASYNC 4
#define KIND_TIMER 5

/* The pointers a CREATESTRUCT needs that the kernel does not have: the window name and the class name of the CreateWindowEx call of this thread. */
static struct { volatile UINT64_ tid; UINT64_ name, cls; } g_create[32];

static UINT64_ current_thread_id(void) {
#ifdef __i386__
  UINT32_ tid;
  __asm__ volatile("movl %%fs:0x24, %0" : "=r"(tid));     /* TEB.ClientId.UniqueThread of the 32-bit TEB */
#else
  UINT64_ tid;
  __asm__ volatile("mov %%gs:0x48, %0" : "=r"(tid));      /* TEB.ClientId.UniqueThread */
#endif
  return tid;
}
static int create_context_enter(UINT64_ name, UINT64_ cls) {
  const UINT64_ tid = current_thread_id();
  for (int i = 0; i < 32; ++i) {
    UINT64_ expected = 0;
    if (__atomic_compare_exchange_n(&g_create[i].tid, &expected, tid, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
      g_create[i].name = name;
      g_create[i].cls = cls;
      return i;
    }
  }
  return -1;
}
static void create_context_leave(int slot) {
  if (slot >= 0) __atomic_store_n(&g_create[slot].tid, 0, __ATOMIC_RELEASE);
}
/* (the innermost CreateWindowEx of the thread: a window created while another one is being created is found first) */
static int create_context_find(UINT64_ *name, UINT64_ *cls) {
  const UINT64_ tid = current_thread_id();
  int found = -1;
  for (int i = 0; i < 32; ++i) {
    if (__atomic_load_n(&g_create[i].tid, __ATOMIC_ACQUIRE) == tid && i > found) found = i;
  }
  if (found < 0) return 0;
  *name = g_create[found].name;
  *cls = g_create[found].cls;
  return 1;
}

#ifdef __i386__
/* ---- the structures of a window procedure's messages, for a 32-bit program -------------------------------------------------------------------------------------
 * The kernel hands over the structure a message's lparam points to in its 64-bit layout (the payload of the upcall). A 32-bit window procedure gets
 * the 32-bit layout, made here, and what it changed goes back into the payload before the kernel takes it. Only the structures with handles or
 * pointers in them differ: CREATESTRUCT, WINDOWPOS, NCCALCSIZE_PARAMS, COPYDATASTRUCT. */
#define WM_CREATE_ 0x0001u
#define WM_WINDOWPOSCHANGING_ 0x0046u
#define WM_WINDOWPOSCHANGED_ 0x0047u
#define WM_COPYDATA_ 0x004Au
#define WM_NCCREATE_ 0x0081u
#define WM_NCCALCSIZE_ 0x0083u
typedef struct { UINT32_ params, instance, menu, parent; int cy, cx, y, x; UINT32_ style, name, cls, ex_style; } CreateStruct32;
typedef struct { UINT32_ hwnd, after; int x, y, cx, cy; UINT32_ flags; } WindowPos32;
typedef struct { int rects[12]; UINT32_ pos; WindowPos32 window_pos; } NcCalcSize32;
typedef struct { UINT32_ data, bytes, pointer; } CopyData32;
typedef union { CreateStruct32 create; WindowPos32 pos; NcCalcSize32 calc; CopyData32 copy; } Message32;

static UINT64_ get64(const BYTE *at) { UINT64_ v; __builtin_memcpy(&v, at, 8); return v; }
static UINT32_ get32(const BYTE *at) { UINT32_ v; __builtin_memcpy(&v, at, 4); return v; }
static void put32(BYTE* at, UINT32_ v) { __builtin_memcpy(at, &v, 4); }
static void put64s(BYTE* at, UINT32_ v) { const long long wide = (int)v; __builtin_memcpy(at, &wide, 8); }      /* (a handle: with its sign) */

static void window_pos_to_32(WindowPos32* out, const BYTE *in) {
  out->hwnd = (UINT32_)get64(in); out->after = (UINT32_)get64(in + 8);
  out->x = (int)get32(in + 16); out->y = (int)get32(in + 20); out->cx = (int)get32(in + 24); out->cy = (int)get32(in + 28); out->flags = get32(in + 32);
}
static void window_pos_from_32(BYTE *out, const WindowPos32* in) {
  put64s(out, in->hwnd); put64s(out + 8, in->after);
  put32(out + 16, (UINT32_)in->x); put32(out + 20, (UINT32_)in->y); put32(out + 24, (UINT32_)in->cx); put32(out + 28, (UINT32_)in->cy); put32(out + 32, in->flags);
}
/* The 32-bit form of the upcall's payload in `m`, if the message has one; 0 if the payload is passed as it is. */
static int message_to_32(const UserUpcall* u, Message32* m) {
  const BYTE* p = u->payload;
  if ((u->flags & UPF_CREATESTRUCT) && u->payload_len >= 80) {
    m->create.params = (UINT32_)get64(p); m->create.instance = (UINT32_)get64(p + 8); m->create.menu = (UINT32_)get64(p + 16); m->create.parent = (UINT32_)get64(p + 24);
    m->create.cy = (int)get32(p + 32); m->create.cx = (int)get32(p + 36); m->create.y = (int)get32(p + 40); m->create.x = (int)get32(p + 44);
    m->create.style = get32(p + 48); m->create.name = (UINT32_)get64(p + 56); m->create.cls = (UINT32_)get64(p + 64); m->create.ex_style = get32(p + 72);
    return 1;
  }
  if (u->kind != KIND_WNDPROC) return 0;
  if ((u->msg == WM_WINDOWPOSCHANGING_ || u->msg == WM_WINDOWPOSCHANGED_) && u->payload_len >= 40) { window_pos_to_32(&m->pos, p); return 1; }
  if (u->msg == WM_NCCALCSIZE_ && u->wparam && u->payload_len >= 104) {
    __builtin_memcpy(m->calc.rects, p, 48);
    m->calc.pos = (UINT32_)&m->calc.window_pos;
    window_pos_to_32(&m->calc.window_pos, p + 56);
    return 1;
  }
  if (u->msg == WM_COPYDATA_ && u->payload_len >= 24) {
    m->copy.data = (UINT32_)get64(p); m->copy.bytes = get32(p + 8); m->copy.pointer = (UINT32_)(p + 24);
    return 1;
  }
  return 0;
}
/* What the procedure changed, back in the payload. */
static void message_from_32(UserUpcall* u, const Message32* m) {
  BYTE* p = u->payload;
  if (u->flags & UPF_CREATESTRUCT) {
    put32(p + 32, (UINT32_)m->create.cy); put32(p + 36, (UINT32_)m->create.cx); put32(p + 40, (UINT32_)m->create.y); put32(p + 44, (UINT32_)m->create.x);
  } else if (u->msg == WM_WINDOWPOSCHANGING_ || u->msg == WM_WINDOWPOSCHANGED_) {
    window_pos_from_32(p, &m->pos);
  } else if (u->msg == WM_NCCALCSIZE_) {
    __builtin_memcpy(p, m->calc.rects, 48);
    window_pos_from_32(p + 56, &m->calc.window_pos);
  }
}
#endif


/* KernelCallbackTable[0]: one upcall. The input is its record; the call ends with NtCallbackReturn, whose output - the result, then the payload - is written over
 * the end of the record's header, just before the payload. */
static NTSTATUS WINAPI user_callback_upcall(void *input, ULONG length) {
  UserUpcall *u = (UserUpcall *)input;
  if (length < sizeof(UserUpcall) || u->payload_len > length - sizeof(UserUpcall)) return NtCallbackReturn(NULL, 0, STATUS_INVALID_PARAMETER);
  UINT64_ lparam = u->lparam, result = 0;
  if (u->flags & UPF_PAYLOAD_LPARAM) {
    if (u->fix_at != 0xFFFF && (UINT32_)u->fix_at + 8u <= u->payload_len && u->fix_to < u->payload_len) {
      const UINT64_ inner = (UINT64_)(U_)(u->payload + u->fix_to);
      __builtin_memcpy(u->payload + u->fix_at, &inner, 8);
    }
    lparam = (UINT64_)(U_)u->payload;
  }
  if ((u->flags & UPF_CREATESTRUCT) && u->payload_len >= 80) {      /* CREATESTRUCTW: lpszName at 56, lpszClass at 64 */
    UINT64_ name = 0, cls = 0;
    if (create_context_find(&name, &cls)) { __builtin_memcpy(u->payload + 56, &name, 8); __builtin_memcpy(u->payload + 64, &cls, 8); }
  }
#ifdef __i386__
  Message32 message32;
  const int converted = (u->flags & UPF_PAYLOAD_LPARAM) && message_to_32(u, &message32);
  if (converted) lparam = (UINT64_)(U_)&message32;
#endif
  switch (u->kind) {
    case KIND_WNDPROC:
      result = ((U_ (PROC_CALL_ *)(U_, UINT32_, U_, U_))(U_)u->proc)((U_)u->hwnd, u->msg, (U_)u->wparam, (U_)lparam);
      break;
    case KIND_HOOK:      /* HOOKPROC(code, wparam, lparam); the "hwnd" of the record is the hook handle */
      result = ((U_ (PROC_CALL_ *)(int, U_, U_))(U_)u->proc)((int)u->msg, (U_)u->wparam, (U_)lparam);
      break;
    case KIND_WINEVENT:      /* WINEVENTPROC(hook, event, hwnd, object id, child id, thread, time) */
      ((void (PROC_CALL_ *)(U_, UINT32_, U_, int, int, UINT32_, UINT32_))(U_)u->proc)((U_)u->wparam, u->msg, (U_)u->hwnd, (int)u->lparam, (int)u->extra[0], (UINT32_)u->extra[1],
                                                                                    (UINT32_)u->extra[2]);
      break;
    case KIND_TIMER:      /* TIMERPROC(hwnd, WM_TIMER, id, tick) */
      ((void (PROC_CALL_ *)(U_, UINT32_, U_, UINT32_))(U_)u->proc)((U_)u->hwnd, u->msg, (U_)u->wparam, (UINT32_)u->lparam);
      break;
    default:
      break;
  }
#ifdef __i386__
  if (converted) message_from_32(u, &message32);
  result = (UINT64_)(long long)(int)(UINT32_)result;      /* (an LRESULT: with its sign) */
#endif
  BYTE *output = u->payload - 8;      /* (over fix_at, fix_to and reserved, which are used) */
  __builtin_memcpy(output, &result, 8);
  return NtCallbackReturn(output, 8 + u->payload_len, STATUS_SUCCESS);
}

/* PEB->KernelCallbackTable. */
static void *const g_kernel_callbacks[] = {(void *)user_callback_upcall};

/* The library's entry point: the process's calls from the kernel come to its table from now on. */
#ifdef __i386__
#define KERNEL_CALLBACK_TABLE_AT 0x2C      /* (the 32-bit PEB's) */
#else
#define KERNEL_CALLBACK_TABLE_AT 0x58
#endif
EXPORT BOOL WINAPI DllMain(HANDLE module, DWORD reason, void *reserved) {
  (void)module; (void)reserved;
  if (reason == 1 /* DLL_PROCESS_ATTACH */) *(void *const **)((BYTE *)NtCurrentPeb() + KERNEL_CALLBACK_TABLE_AT) = g_kernel_callbacks;
  return TRUE;
}
