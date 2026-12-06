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
#include "Process/WindowsDebug.hpp"
#include "Process/Objects.hpp"
#include "Process/WindowsFiles.hpp"
#include "Process/WindowsProcess.hpp"
#include "Process/WindowsThreads.hpp"
#include "Process/WindowsWait.hpp"
#include "Utility/ByteStream.hpp"

namespace process::windowsabi {

namespace {

constexpr uint32_t kSuccess = 0, kAccessViolation = 0xC0000005u, kInvalidHandle = 0xC0000008u, kInvalidParameter = 0xC000000Du, kAccessDenied = 0xC0000022u,
                   kNotImplemented = 0xC0000002u, kNoResources = 0xC000009Au, kPortAlreadySet = 0xC0000048u, kPortNotSet = 0xC0000353u, kInfoLengthMismatch = 0xC0000004u,
                   kInvalidInfoClass = 0xC0000003u, kObjectTypeMismatch = 0xC0000024u, kProcessIsTerminating = 0xC000010Au;
constexpr uint32_t kDbgContinue = 0x00010002u, kDbgNotHandled = 0x80010001u;
constexpr uint64_t kPending = kWaitPending;

// DBG_STATE
enum : uint32_t { kStateCreateThread = 2, kStateCreateProcess = 3, kStateExitThread = 4, kStateExitProcess = 5, kStateException = 6, kStateLoadDll = 9, kStateUnloadDll = 10 };

constexpr uint32_t kMaxObjects = 8, kMaxEvents = 48, kMaxAttached = 16, kInfoBytes = 0xA8;      // the state-specific part of a DBGUI_WAIT_STATE_CHANGE (0x18 .. 0xC0)

struct Event {
  bool used = false, delivered = false, continued = false, blocking = false, orphan = false, deferred = false, hold = false;
  bool suspended = false;      // the event's thread was suspended when it was posted (an attach reports what exists), and runs again when the event is continued
  bool gated = false;          // the event's thread is a new one that has not started: it starts when the event is continued
  bool wow64 = false;          // an exception of 32-bit code (a WoW64 program): its breakpoints and single steps are STATUS_WX86_* to a 64-bit debugger
  uint64_t seq = 0;      // the order the events were queued in
  uint32_t state = 0, status = kDbgNotHandled;
  uint64_t pid = 0, tid = 0, base = 0, start = 0, context = 0;      // context: the CONTEXT the thread waits with (an exception); base/start: the image base and start address of a process or thread, the base of a library
  uint8_t info[kInfoBytes] = {};
};
struct DebugObject {
  bool used = false;
  uint32_t object = 0, flags = 0;
  Event events[kMaxEvents];
};
struct Attached { bool used = false; uint64_t pid = 0; uint32_t object = 0; bool children = false; };

DebugObject g_objects[kMaxObjects];
uint64_t g_pending_kills[kMaxAttached];      // programs whose debugger is gone and asked for them to end with it (guarded like the rest; ended later, see debug_drain_kills)
Attached g_attached[kMaxAttached];
// The programs whose debugger does not debug the programs they start (EPROCESS.NoDebugInherit: DEBUG_ONLY_THIS_PROCESS, an attach to a running program, or
// ProcessDebugFlags set to 0). As on Windows it outlasts the attachment and the program's end (a handle to an ended program still answers); an id given to
// a new program starts it afresh (debug_forget_process). When the table is full the oldest entry makes room. Guarded like the rest.
constexpr uint32_t kMaxNoInherit = 64;
uint64_t g_no_inherit[kMaxNoInherit];
uint32_t g_no_inherit_next = 0;      // (the slot the next entry takes when none is free)
void set_no_inherit_locked(uint64_t pid, bool no_inherit) {
  uint64_t* free_slot = nullptr;
  for (uint64_t& entry : g_no_inherit) {
    if (entry == pid) {
      if (!no_inherit) entry = 0;
      return;
    }
    if (entry == 0 && !free_slot) free_slot = &entry;
  }
  if (!no_inherit) return;
  if (!free_slot) {
    free_slot = &g_no_inherit[g_no_inherit_next];
    g_no_inherit_next = (g_no_inherit_next + 1) % kMaxNoInherit;
  }
  *free_slot = pid;
}
struct ThreadRef { uint64_t pid = 0, tid = 0; bool gated = false; };
constexpr uint32_t kMaxResumes = 128;
ThreadRef g_pending_resumes[kMaxResumes];      // threads held for an event that went with its debug object (guarded like the rest; resumed later, see debug_drain_kills)

void resume_thread(IProcessRuntime* runtime, uint64_t pid, uint64_t tid) {
  if (!runtime) return;
  IProcessRuntime::RemoteOp op;
  op.kind = IProcessRuntime::RemoteOp::ResumeThread;
  op.thread_id = tid;
  runtime->remote_operation(pid, op);
}
void release_thread(IProcessRuntime* runtime, uint64_t pid, uint64_t tid) {
  if (!runtime) return;
  IProcessRuntime::RemoteOp op;
  op.kind = IProcessRuntime::RemoteOp::ReleaseThread;
  op.thread_id = tid;
  runtime->remote_operation(pid, op);
}
// What an event that is gone leaves to undo for its thread.
void undo_hold(IProcessRuntime* runtime, const ThreadRef& r) { if (r.gated) release_thread(runtime, r.pid, r.tid); else resume_thread(runtime, r.pid, r.tid); }
bool suspend_thread(IProcessRuntime* runtime, uint64_t pid, uint64_t tid) {
  if (!runtime) [[unlikely]] return false;
  IProcessRuntime::RemoteOp op;
  op.kind = IProcessRuntime::RemoteOp::SuspendThread;
  op.thread_id = tid;
  return runtime->remote_operation(pid, op) == kSuccess;
}
// (the system lock held) Remembers a held thread whose event is gone.
void defer_resume_locked(uint64_t pid, uint64_t tid, bool gated) {
  for (ThreadRef& r : g_pending_resumes) if (r.pid == 0) { r.pid = pid; r.tid = tid; r.gated = gated; return; }
}

void put(uint8_t* at, uint64_t value, uint32_t bytes) { for (uint32_t i = 0; i < bytes; ++i) at[i] = uint8_t(value >> (8 * i)); }

bool slot_of(uint64_t handle, uint64_t* slot) {
  handle &= ~uint64_t{3};
  if (handle == 0 || handle / 4 > Process::kMaxDescriptors) return false;
  *slot = handle / 4 - 1;
  return true;
}
// The debug object of a handle (with the system lock not held).
DebugObject* object_of_handle(Process& p, uint64_t handle, uint32_t* status) {
  uint64_t slot = 0;
  if (!slot_of(handle, &slot) || p.files().kind(slot) == DescriptorKind::Closed) { *status = kInvalidHandle; return nullptr; }
  if (p.files().kind(slot) != DescriptorKind::DebugObject) { *status = kObjectTypeMismatch; return nullptr; }
  const uint32_t id = uint32_t(p.files().token(slot));
  for (DebugObject& o : g_objects) if (o.used && o.object == id) return &o;
  *status = kInvalidHandle;
  return nullptr;
}
Attached* attachment_of(uint64_t pid) {
  for (Attached& a : g_attached) if (a.used && a.pid == pid) return &a;
  return nullptr;
}
DebugObject* object_by_id(uint32_t id) {
  for (DebugObject& o : g_objects) if (o.used && o.object == id) return &o;
  return nullptr;
}

// Queues an event (the system lock held). Returns it, or null if the queue is full.
uint64_t g_next_seq = 1;
Event* post_locked(DebugObject& o, uint32_t state, uint64_t pid, uint64_t tid, bool blocking) {
  for (Event& e : o.events) {
    if (e.used) continue;
    e = Event();
    e.used = true;
    e.seq = g_next_seq++;
    e.state = state;
    e.pid = pid;
    e.tid = tid;
    e.blocking = blocking;
    return &e;
  }
  return nullptr;
}

// A handle in the calling process to a process or thread (by its id) for an event.
uint64_t give_object_handle(Process& p, uint64_t id) {
  ObjectManager* objects = system_objects();
  if (!objects || id == 0) return 0;
  const bool exists = id == p.id() || (p.runtime() && p.runtime()->process_exists(process_of_thread_id(id)));
  ObjectManager::Created c = objects->open_process(id, exists);
  if (c.id == 0) c = objects->create_process(id);
  if (c.id == 0) return 0;
  const int64_t slot = p.files().open_token(DescriptorKind::Process, c.id);
  if (slot < 0) { objects->release(c.id); return 0; }
  return (uint64_t(slot) + 1) * 4;
}

// Writes the event as a DBGUI_WAIT_STATE_CHANGE; the handles in it are made for the caller.
bool write_state_change(Process& p, uint64_t at, const Event& e) {
  uint8_t out[0x18 + kInfoBytes] = {};
  put(out + 0, e.state, 4);
  put(out + 8, e.pid, 8);
  put(out + 16, e.tid, 8);
  for (uint32_t i = 0; i < kInfoBytes; ++i) out[0x18 + i] = e.info[i];
  switch (e.state) {
    case kStateCreateProcess:
      put(out + 0x18, give_object_handle(p, e.pid), 8);      // HandleToProcess
      put(out + 0x20, give_object_handle(p, e.tid), 8);      // HandleToThread
      put(out + 0x38, e.base, 8);                            // BaseOfImage
      put(out + 0x50, e.start, 8);                           // InitialThread.StartAddress
      break;
    case kStateCreateThread:
      put(out + 0x18, give_object_handle(p, e.tid), 8);
      put(out + 0x28, e.start, 8);
      break;
    case kStateLoadDll: put(out + 0x20, e.base, 8); break;
    case kStateUnloadDll: put(out + 0x18, e.base, 8); break;
    case kStateException:
      // A 64-bit debugger sees a breakpoint or single step of a WoW64 program's 32-bit code as Windows reports it there: STATUS_WX86_BREAKPOINT,
      // STATUS_WX86_SINGLE_STEP (a 32-bit debugger sees the 32-bit codes)
      if (e.wow64 && p.arch() != UserArch::X86_32) {
        const uint32_t code = uint32_t(e.info[0]) | uint32_t(e.info[1]) << 8 | uint32_t(e.info[2]) << 16 | uint32_t(e.info[3]) << 24;
        if (code == 0x80000003u) put(out + 0x18, 0x4000001Fu, 4);
        else if (code == 0x80000004u) put(out + 0x18, 0x4000001Eu, 4);
      }
      break;
    default: break;
  }
  return p.write_user(at, ConstByteView(out, sizeof(out)));
}

uint64_t timeout_ns_of(Process& p, uint64_t at, bool* bad) {
  if (at == 0) return ~uint64_t{0};
  uint64_t raw = 0;
  if (!p.read_user_u64(at, &raw)) { *bad = true; return 0; }
  uint64_t units = 0;
  if (int64_t(raw) < 0) units = uint64_t(0) - raw;
  else return 0;      // (an absolute time is taken as: no wait)
  return units > ~uint64_t{0} / 100 ? ~uint64_t{0} : units * 100;
}

// The events that tell a debugger what a program already has when it is attached: the program, its libraries and its threads.
struct Snapshot {
  uint64_t base = 0, start = 0, main_thread = 0;
  IProcessRuntime::ThreadEntry threads[64];
  uint32_t thread_count = 0;
  IProcessRuntime::ModuleEntry modules[64];
  uint32_t module_count = 0;
};
// PEB.BeingDebugged of the program: in its PEB, and in a 32-bit program's 32-bit PEB too (`peb32`, 0 for none), which is the one its code reads.
void set_being_debugged(IProcessRuntime* runtime, uint64_t pid, uint64_t peb, uint64_t peb32, bool debugged) {
  const uint8_t value = debugged ? 1 : 0;
  const uint64_t pebs[2] = {peb, peb32};
  for (const uint64_t at : pebs) {
    if (at == 0) continue;
    IProcessRuntime::RemoteOp write;
    write.kind = IProcessRuntime::RemoteOp::Write;
    write.address = at + 2;
    write.in = ConstByteView(&value, 1);
    runtime->remote_operation(pid, write);
  }
}

bool take_snapshot(Process& p, uint64_t pid, Snapshot* s) {
  IProcessRuntime* runtime = p.runtime();
  if (!runtime || !runtime->process_exists(pid)) return false;
  IProcessRuntime::RemoteOp op;
  op.kind = IProcessRuntime::RemoteOp::ProcessInfo;
  if (runtime->remote_operation(pid, op) != kSuccess) return false;
  const uint64_t peb = op.address;
  s->start = 0;
  for (uint32_t i = 0; i < 8; ++i) s->start |= uint64_t{op.image[i]} << (8 * i);      // TransferAddress
  uint8_t base[8] = {};
  IProcessRuntime::RemoteOp read;
  read.kind = IProcessRuntime::RemoteOp::Read;
  read.address = peb + 0x10;
  read.size = 8;
  read.out = ByteView(base, 8);
  if (runtime->remote_operation(pid, read) == kSuccess) for (uint32_t i = 0; i < 8; ++i) s->base |= uint64_t{base[i]} << (8 * i);
  s->thread_count = runtime->list_threads(pid, s->threads, 64);
  s->module_count = runtime->list_modules(pid, s->modules, 64);
  s->main_thread = windows_main_thread_id(pid);
  set_being_debugged(runtime, pid, peb, op.wow64_peb, true);
  return true;
}

void clear_being_debugged(Process& p, uint64_t pid) {
  IProcessRuntime* runtime = p.runtime();
  if (!runtime) return;
  IProcessRuntime::RemoteOp op;
  op.kind = IProcessRuntime::RemoteOp::ProcessInfo;
  if (runtime->remote_operation(pid, op) != kSuccess) return;
  set_being_debugged(runtime, pid, op.address, op.wow64_peb, false);
}

// `at_creation`: the program is attached as it is made (a debugged program's child, or CreateProcess with DEBUG_PROCESS: NtCreateUserProcess with a debug
// object), before it ran; `inherit`: its children are attached too.
uint32_t attach(Process& p, uint32_t object_id, uint64_t pid, bool at_creation, bool inherit) {
  ObjectManager* objects = system_objects();
  if (!objects) return kNotImplemented;
  Snapshot* snapshot = static_cast<Snapshot*>(p.files().allocator().allocate(sizeof(Snapshot)));
  if (!snapshot) return kNoResources;
  new (snapshot) Snapshot();
  if (!take_snapshot(p, pid, snapshot)) { p.files().allocator().deallocate(snapshot); return kProcessIsTerminating; }
  uint32_t status = kSuccess;
  // The threads the debugger is told about stay suspended until it has continued their events: as Windows' fake create messages (DbgkpPostFakeThreadMessages)
  // do, each thread of the program gets one more suspension - also one that is suspended already, or a program made suspended that has not run yet (ResumeThread
  // then says 2) - which the continue of its event (or the debugger's detach) takes back. (A child that a debugged program starts is held by its own
  // first event instead, as is a program attached as it is made.)
  IProcessRuntime* runtime = p.runtime();
  const bool hold = !at_creation && runtime;
  bool held_main = hold && suspend_thread(runtime, pid, snapshot->main_thread);
  bool held[64] = {};
  for (uint32_t i = 0; hold && i < snapshot->thread_count; ++i) if (snapshot->threads[i].id != snapshot->main_thread) held[i] = suspend_thread(runtime, pid, snapshot->threads[i].id);
  ISystemSync& sync = objects->sync();
  sync.lock();
  DebugObject* o = object_by_id(object_id);
  Attached* slot = nullptr;
  if (!o) status = kInvalidHandle;
  else if (attachment_of(pid)) status = kPortAlreadySet;
  else for (Attached& a : g_attached) if (!a.used) { slot = &a; break; }
  if (status == kSuccess && !slot) status = kNoResources;
  if (status == kSuccess) {
    slot->used = true; slot->pid = pid; slot->object = object_id; slot->children = inherit;
    set_no_inherit_locked(pid, !inherit);
    if (Event* e = post_locked(*o, kStateCreateProcess, pid, snapshot->main_thread, false)) { e->base = snapshot->base; e->start = snapshot->start; e->suspended = held_main; held_main = false; }
    // ntdll first, then the threads, then the other libraries
    for (uint32_t i = 0; i < snapshot->module_count; ++i) {
      const IProcessRuntime::ModuleEntry& m = snapshot->modules[i];
      if (m.program || !(m.name[0] == 'n' && m.name[1] == 't' && m.name[2] == 'd' && m.name[3] == 'l' && m.name[4] == 'l')) continue;
      if (Event* e = post_locked(*o, kStateLoadDll, pid, snapshot->main_thread, false)) e->base = m.base;
    }
    for (uint32_t i = 0; i < snapshot->thread_count; ++i) {
      const IProcessRuntime::ThreadEntry& t = snapshot->threads[i];
      if (t.id == snapshot->main_thread) continue;
      if (Event* e = post_locked(*o, kStateCreateThread, pid, t.id, false)) { e->start = t.start_address; e->suspended = held[i]; held[i] = false; }
    }
    for (uint32_t i = 0; i < snapshot->module_count; ++i) {
      const IProcessRuntime::ModuleEntry& m = snapshot->modules[i];
      if (m.program || (m.name[0] == 'n' && m.name[1] == 't' && m.name[2] == 'd' && m.name[3] == 'l' && m.name[4] == 'l')) continue;
      if (Event* e = post_locked(*o, kStateLoadDll, pid, snapshot->main_thread, false)) e->base = m.base;
    }
    sync.notify_all();
  }
  sync.unlock();
  if (held_main) resume_thread(runtime, pid, snapshot->main_thread);      // (what no event took over)
  for (uint32_t i = 0; i < snapshot->thread_count; ++i) if (held[i]) resume_thread(runtime, pid, snapshot->threads[i].id);
  p.files().allocator().deallocate(snapshot);
  return status;
}

}  // namespace

void debug_note_created(uint32_t object, uint32_t flags) {
  ObjectManager* objects = system_objects();
  if (!objects) return;
  objects->sync().lock();
  for (DebugObject& o : g_objects) {
    if (o.used) continue;
    o = DebugObject();
    o.used = true;
    o.object = object;
    o.flags = flags;
    break;
  }
  objects->sync().unlock();
}

// (the system lock is held) The last handle to the debug object is gone: what it debugged goes on by itself, and whoever waited for an answer gets one.
void debug_object_freed_locked(uint32_t object) {
  bool kill = false;
  for (const DebugObject& o : g_objects) if (o.used && o.object == object && (o.flags & 1)) kill = true;
  for (Attached& a : g_attached) {
    if (!a.used || a.object != object) continue;
    if (kill) for (uint64_t& slot : g_pending_kills) if (slot == 0) { slot = a.pid; break; }
    a = Attached();
  }
  for (DebugObject& o : g_objects) {
    if (!o.used || o.object != object) continue;
    for (Event& e : o.events) {
      if (!e.used) continue;
      if (e.suspended || e.gated) defer_resume_locked(e.pid, e.tid, e.gated);
      if (e.blocking && !e.orphan) { e.continued = true; e.status = 0xC0000354u /* STATUS_DEBUGGER_INACTIVE: not handled */; e.delivered = true; }      // (the program that waits frees it)
      else e = Event();
    }
    o.used = false;
  }
}

// The programs that were debugged with kill-on-close end now (STATUS_DEBUGGER_INACTIVE); called with no lock held.
void debug_drain_kills(IProcessRuntime* runtime) {
  ObjectManager* objects = system_objects();
  if (!objects || !runtime) return;
  uint64_t pids[kMaxAttached] = {};
  objects->sync().lock();
  for (uint32_t i = 0; i < kMaxAttached; ++i) { pids[i] = g_pending_kills[i]; g_pending_kills[i] = 0; }
  objects->sync().unlock();
  for (uint64_t pid : pids) if (pid != 0) runtime->terminate_process(pid, 0xC0000354u);
  ThreadRef resumes[kMaxResumes];
  objects->sync().lock();
  for (uint32_t i = 0; i < kMaxResumes; ++i) { resumes[i] = g_pending_resumes[i]; g_pending_resumes[i] = ThreadRef(); }
  objects->sync().unlock();
  for (const ThreadRef& r : resumes) if (r.pid != 0) undo_hold(runtime, r);
}

uint32_t debug_object_of(uint64_t pid) {
  ObjectManager* objects = system_objects();
  if (!objects) return 0;
  objects->sync().lock();
  const Attached* a = attachment_of(pid);
  const uint32_t id = a ? a->object : 0;
  objects->sync().unlock();
  return id;
}

// ProcessDebugObjectHandle: a new handle in the calling process to the debug object the program is attached to, or 0 if none is.
uint64_t debug_object_handle(Process& p, uint64_t pid) {
  ObjectManager* objects = system_objects();
  if (!objects) return 0;
  const uint32_t id = debug_object_of(pid);
  if (id == 0) return 0;
  objects->add_ref(id);      // (taken before the check below: if the object went in between, the id may name another object, and the reference is given back)
  if (debug_object_of(pid) != id) [[unlikely]] {
    objects->release(id);
    return 0;
  }
  const int64_t slot = p.files().open_token(DescriptorKind::DebugObject, id);
  if (slot < 0) [[unlikely]] {
    objects->release(id);
    return 0;
  }
  return (uint64_t(slot) + 1) * 4;
}

bool debug_wants_child(uint64_t parent_pid) {
  ObjectManager* objects = system_objects();
  if (!objects) return false;
  objects->sync().lock();
  const Attached* a = attachment_of(parent_pid);
  const bool wants = a && a->children;
  objects->sync().unlock();
  return wants;
}
void debug_set_inherit(uint64_t pid, bool inherit) {
  ObjectManager* objects = system_objects();
  if (!objects) return;
  objects->sync().lock();
  if (Attached* a = attachment_of(pid)) a->children = inherit;
  set_no_inherit_locked(pid, !inherit);
  objects->sync().unlock();
}
bool debug_inherits(uint64_t pid) {
  ObjectManager* objects = system_objects();
  if (!objects) return true;
  objects->sync().lock();
  bool inherits = true;
  for (const uint64_t entry : g_no_inherit) inherits = inherits && entry != pid;
  objects->sync().unlock();
  return inherits;
}
uint32_t debug_attach_child(Process& parent, uint64_t child_pid) {
  ObjectManager* objects = system_objects();
  if (!objects) return kNotImplemented;
  objects->sync().lock();
  const Attached* a = attachment_of(parent.id());
  const uint32_t object = a ? a->object : 0;
  objects->sync().unlock();
  return object ? attach(parent, object, child_pid, true, true) : kSuccess;
}

uint32_t debug_attach_new_process(Process& creator, uint64_t debug_object_handle, uint64_t child_pid, bool inherit) {
  uint32_t status = kSuccess;
  if (!object_of_handle(creator, debug_object_handle, &status)) [[unlikely]] return status;
  uint64_t slot = 0;
  slot_of(debug_object_handle, &slot);
  return attach(creator, uint32_t(creator.files().token(slot)), child_pid, true, inherit);
}

// A blocking event of the calling program: queued, then waited for until the debugger has answered. Returns the answer.
static uint32_t post_and_wait(Process& p, uint32_t state, uint64_t tid, const uint8_t* info, uint32_t info_bytes, uint64_t context = 0, uint64_t base = 0) {
  ObjectManager* objects = system_objects();
  if (!objects) return kDbgNotHandled;
  ISystemSync& sync = objects->sync();
  sync.lock();
  const Attached* a = attachment_of(p.id());
  DebugObject* o = a ? object_by_id(a->object) : nullptr;
  Event* e = o ? post_locked(*o, state, p.id(), tid, true) : nullptr;
  if (!e) { sync.unlock(); return kDbgNotHandled; }
  for (uint32_t i = 0; i < info_bytes && i < kInfoBytes; ++i) e->info[i] = info[i];
  e->context = context;
  e->base = base;
  e->wow64 = state == kStateException && p.arch() == UserArch::X86_32;
  sync.notify_all();
  sync.unlock();
  uint32_t answer = kDbgNotHandled;
  const uint32_t waited = wait_until(p, ~uint64_t{0}, [&]() -> uint64_t {
    if (!e->used) return kSuccess;
    if (e->continued) { answer = e->status; *e = Event(); return kSuccess; }
    return kPending;
  });
  if (waited != kSuccess) {      // (the program ends): the event stays for the debugger if it was delivered, else it goes
    sync.lock();
    if (e->used && e->state == state && e->tid == tid && !e->continued) { e->orphan = true; if (!e->delivered) *e = Event(); }
    sync.unlock();
  }
  return answer;
}

static bool post_plain(uint64_t pid, uint32_t state, uint64_t tid, uint64_t base, uint64_t start, uint32_t status, bool gated = false) {
  ObjectManager* objects = system_objects();
  if (!objects) return false;
  bool posted = false;
  ISystemSync& sync = objects->sync();
  sync.lock();
  const Attached* a = attachment_of(pid);
  DebugObject* o = a ? object_by_id(a->object) : nullptr;
  if (o) {
    if (Event* e = post_locked(*o, state, pid, tid, false)) {
      e->base = base;
      e->start = start;
      e->gated = gated;
      posted = true;
      if (state == kStateExitThread || state == kStateExitProcess) put(e->info, status, 4);      // ExitStatus is at 0x18
      sync.notify_all();
    }
  }
  sync.unlock();
  return posted;
}

void debug_thread_created(Process& p, uint64_t thread_id, uint64_t start, bool held) {
  const bool posted = debug_object_of(p.id()) != 0 && post_plain(p.id(), kStateCreateThread, thread_id, 0, start, 0, held);
  if (held && !posted) release_debug_hold_in(p, thread_id);      // (nobody will continue it)
}
void debug_thread_exited(Process& p, uint64_t thread_id, uint32_t code) { if (debug_object_of(p.id())) post_plain(p.id(), kStateExitThread, thread_id, 0, 0, code); }
// A library loaded or unloaded by the calling thread: as on Windows (DbgkMapViewOfSection, DbgkUnMapViewOfSection) the thread waits until the debugger has
// continued the event, so the library is still there (or already gone) while the debugger looks at it (GetMappedFileName, reading its headers).
void debug_module_loaded(Process& p, uint64_t base) {
  if (debug_object_of(p.id()) && p.runtime()) (void)post_and_wait(p, kStateLoadDll, p.runtime()->current_thread_id(), nullptr, 0, 0, base);
}
void debug_module_unloaded(Process& p, uint64_t base) {
  if (debug_object_of(p.id()) && p.runtime()) (void)post_and_wait(p, kStateUnloadDll, p.runtime()->current_thread_id(), nullptr, 0, 0, base);
}

void debug_process_exited(uint64_t pid, uint32_t code) {
  ObjectManager* objects = system_objects();
  if (!objects) return;
  ISystemSync& sync = objects->sync();
  sync.lock();
  Attached* a = attachment_of(pid);
  DebugObject* o = a ? object_by_id(a->object) : nullptr;
  if (o) {
    for (Event& e : o->events) if (e.used && e.pid == pid && e.blocking) { e.orphan = true; if (!e.delivered) e = Event(); }
    if (Event* e = post_locked(*o, kStateExitProcess, pid, windows_main_thread_id(pid), false)) put(e->info, code, 4);
    sync.notify_all();
  }
  if (a) *a = Attached();
  sync.unlock();
}
void debug_forget_process(uint64_t pid) {
  ObjectManager* objects = system_objects();
  if (!objects) return;
  objects->sync().lock();
  set_no_inherit_locked(pid, false);
  objects->sync().unlock();
}

uint32_t nt_debug_active_process(Process& p, const SyscallRequest& r) {
  bool exited = false;
  uint32_t code = 0;
  uint64_t pid = 0;
  if (!process_handle_info(p, r.args[0], &exited, &code, &pid)) return kInvalidHandle;
  uint32_t status = kSuccess;
  DebugObject* o = object_of_handle(p, r.args[1], &status);
  if (!o) return status;
  if (exited) return kProcessIsTerminating;
  if (pid == p.id()) return kAccessDenied;
  uint64_t slot = 0;
  slot_of(r.args[1], &slot);
  return attach(p, uint32_t(p.files().token(slot)), pid, false, false);
}

uint32_t nt_remove_process_debug(Process& p, const SyscallRequest& r) {
  bool exited = false;
  uint32_t code = 0;
  uint64_t pid = 0;
  if (!process_handle_info(p, r.args[0], &exited, &code, &pid)) return kInvalidHandle;
  uint32_t status = kSuccess;
  DebugObject* o = object_of_handle(p, r.args[1], &status);
  if (!o) return status;
  ObjectManager* objects = system_objects();
  ISystemSync& sync = objects->sync();
  sync.lock();
  Attached* a = attachment_of(pid);
  if (!a || a->object != o->object) { sync.unlock(); return kPortNotSet; }
  ThreadRef resumes[kMaxEvents];
  uint32_t resume_count = 0;
  for (Event& e : o->events) {      // what waits for an answer gets one; the rest of this program's events are dropped
    if (!e.used || e.pid != pid) continue;
    if ((e.suspended || e.gated) && resume_count < kMaxEvents) resumes[resume_count++] = {e.pid, e.tid, e.gated};
    e.suspended = false;
    e.gated = false;
    if (e.blocking && !e.orphan) { e.continued = true; e.status = 0xC0000354u /* STATUS_DEBUGGER_INACTIVE: not handled */; e.delivered = true; }
    else e = Event();
  }
  *a = Attached();
  sync.notify_all();
  sync.unlock();
  if (!exited) {
    for (uint32_t i = 0; i < resume_count; ++i) undo_hold(p.runtime(), resumes[i]);
    clear_being_debugged(p, pid);
  }
  return kSuccess;
}

uint32_t nt_wait_for_debug_event(Process& p, const SyscallRequest& r) {
  uint64_t state_at = 0;
  if (!argument(p, r, 3, &state_at)) return kAccessViolation;
  uint32_t status = kSuccess;
  DebugObject* o = object_of_handle(p, r.args[0], &status);
  if (!o) return status;
  bool bad = false;
  const uint64_t timeout = timeout_ns_of(p, r.args[2], &bad);
  if (bad) return kAccessViolation;
  // An event the debugger answered with DBG_REPLY_LATER is held back while its thread is suspended: the suspend counts are looked at before the wait.
  if (IProcessRuntime* runtime = p.runtime()) {
    struct Probe { uint64_t pid, tid; };
    Probe probes[kMaxEvents];
    uint32_t probe_count = 0;
    ObjectManager* objects = system_objects();
    objects->sync().lock();
    for (const Event& e : o->events) if (e.used && e.deferred && !e.delivered && probe_count < kMaxEvents) probes[probe_count++] = {e.pid, e.tid};
    objects->sync().unlock();
    bool held[kMaxEvents] = {};
    for (uint32_t i = 0; i < probe_count; ++i) {
      IProcessRuntime::RemoteOp op;
      op.kind = IProcessRuntime::RemoteOp::ThreadStatus;
      op.thread_id = probes[i].tid;
      held[i] = runtime->remote_operation(probes[i].pid, op) == kSuccess && op.old_protect > 0;
    }
    objects->sync().lock();
    for (Event& e : o->events) {
      if (!e.used || !e.deferred) continue;
      e.hold = false;
      for (uint32_t i = 0; i < probe_count; ++i) if (probes[i].tid == e.tid && probes[i].pid == e.pid && held[i]) e.hold = true;
    }
    objects->sync().unlock();
  }
  Event copy;
  const uint32_t waited = wait_until(p, timeout, [&]() -> uint64_t {
    if (!o->used) return kInvalidHandle;
    // As on Windows, a program's next event is not reported until the debugger has continued the one of that program it was given (the events of other
    // programs are: a debugger that never continued a program's last event, its exit, still gets the next program's).
    auto waits_for_continue = [&](uint64_t pid) {
      for (const Event& e : o->events) if (e.used && e.delivered && !e.continued && e.pid == pid) return true;
      return false;
    };
    Event* next = nullptr;
    for (Event& e : o->events) {
      if (!e.used || e.delivered || e.orphan) continue;
      if (e.deferred && e.hold) continue;
      if (waits_for_continue(e.pid)) continue;
      if (!next || e.seq < next->seq) next = &e;
    }
    // (an event is also not reported before an older held back event of its thread)
    if (next) for (const Event& e : o->events) if (e.used && !e.delivered && !e.orphan && e.deferred && e.hold && e.tid == next->tid && e.seq < next->seq) next = nullptr;
    if (!next) return kPending;
    next->delivered = true;
    next->deferred = false;
    copy = *next;
    return kSuccess;
  });
  if (waited != kSuccess) return waited == 0x101 ? 0x101u : waited;
  return write_state_change(p, state_at, copy) ? kSuccess : kAccessViolation;
}

uint32_t nt_debug_continue(Process& p, const SyscallRequest& r) {
  uint8_t id[16];
  if (r.args[1] == 0 || !p.read_user(r.args[1], ByteView(id, 16))) return kAccessViolation;
  uint64_t pid = 0, tid = 0;
  for (uint32_t i = 0; i < 8; ++i) { pid |= uint64_t{id[i]} << (8 * i); tid |= uint64_t{id[8 + i]} << (8 * i); }
  // The answers there are: DBG_CONTINUE, DBG_EXCEPTION_HANDLED, DBG_EXCEPTION_NOT_HANDLED and DBG_REPLY_LATER; anything else is STATUS_INVALID_PARAMETER, as
  // on Windows (and the event stays to be answered).
  const uint32_t answer = uint32_t(r.args[2]);
  if (answer != kDbgContinue && answer != kDbgNotHandled && answer != 0x00010001u && answer != 0x40010001u) [[unlikely]] return kInvalidParameter;
  uint32_t status = kSuccess;
  DebugObject* o = object_of_handle(p, r.args[0], &status);
  if (!o) return status;
  ObjectManager* objects = system_objects();
  ISystemSync& sync = objects->sync();
  sync.lock();
  status = kInvalidParameter;
  bool resume = false, release = false;
  for (Event& e : o->events) {
    if (!e.used || !e.delivered || e.continued || e.pid != pid || e.tid != tid) continue;
    if (answer != 0x40010001u && e.suspended) { resume = true; e.suspended = false; }
    if (answer != 0x40010001u && e.gated) { release = true; e.gated = false; }
    if (answer == 0x40010001u) { e.delivered = false; e.deferred = true; }      // DBG_REPLY_LATER: the debugger gets the event again (when its thread runs)
    else if (e.blocking && !e.orphan) { e.continued = true; e.status = answer; }
    else e = Event();
    status = kSuccess;
    break;
  }
  sync.notify_all();
  sync.unlock();
  if (resume) resume_thread(p.runtime(), pid, tid);
  if (release) release_thread(p.runtime(), pid, tid);
  return status;
}

// The class and the length are checked before the handle, as on Windows: any class but DebugObjectKillProcessOnExitInformation (1) is
// STATUS_INVALID_PARAMETER, and a length other than a ULONG's is STATUS_INFO_LENGTH_MISMATCH with the length wanted in ReturnLength.
uint32_t nt_set_information_debug_object(Process& p, const SyscallRequest& r) {
  uint64_t returned = 0;
  if (!argument(p, r, 4, &returned)) [[unlikely]] return kAccessViolation;
  if (uint32_t(r.args[1]) != 1) [[unlikely]] return kInvalidParameter;
  if ((r.args[3] & 0xFFFFFFFFu) != 4) [[unlikely]] {
    if (returned != 0 && !p.write_user_u32(returned, 4)) [[unlikely]] return kAccessViolation;
    return kInfoLengthMismatch;
  }
  uint32_t status = kSuccess;
  DebugObject* o = object_of_handle(p, r.args[0], &status);
  if (!o) [[unlikely]] return status;
  uint8_t raw[4] = {};
  if (!p.read_user(r.args[2], ByteView(raw, 4))) [[unlikely]] return kAccessViolation;
  const uint32_t flags = raw[0] | (uint32_t{raw[1]} << 8) | (uint32_t{raw[2]} << 16) | (uint32_t{raw[3]} << 24);
  if (flags & ~uint32_t{1}) [[unlikely]] return kInvalidParameter;
  ObjectManager* objects = system_objects();
  objects->sync().lock();
  o->flags = (o->flags & ~uint32_t{1}) | flags;
  objects->sync().unlock();
  if (returned != 0 && !p.write_user_u32(returned, 0)) return kAccessViolation;
  return kSuccess;
}

uint32_t nt_suspend_resume_process(Process& p, const SyscallRequest& r, bool suspend) {
  bool exited = false;
  uint32_t code = 0;
  uint64_t pid = 0;
  if (!process_handle_info(p, r.args[0], &exited, &code, &pid)) return r.args[0] == ~uint64_t{0} ? kAccessDenied : kInvalidHandle;
  if (exited) return kProcessIsTerminating;
  IProcessRuntime* runtime = p.runtime();
  if (!runtime || pid == p.id()) return kNotImplemented;
  IProcessRuntime::ThreadEntry threads[64];
  const uint32_t count = runtime->list_threads(pid, threads, 64);
  for (uint32_t i = 0; i < count; ++i) {
    IProcessRuntime::RemoteOp op;
    op.kind = suspend ? IProcessRuntime::RemoteOp::SuspendThread : IProcessRuntime::RemoteOp::ResumeThread;
    op.thread_id = threads[i].id;
    runtime->remote_operation(pid, op);
  }
  return kSuccess;
}

uint32_t nt_tcos_debug_exception(Process& p, const SyscallRequest& r) {
  if (!debug_object_of(p.id())) return kDbgNotHandled;
  // The EXCEPTION_RECORD goes to the debugger in the 64-bit layout; a 32-bit program's (EXCEPTION_RECORD32, 0x50 bytes) is widened
  uint8_t info[0xA8] = {};
  if (p.arch() == UserArch::X86_32) {
    uint8_t record[0x50];
    if (!p.read_user(r.args[0], ByteView(record, sizeof(record)))) [[unlikely]] return kDbgNotHandled;
    ByteReader in{ConstByteView(record, sizeof(record))};
    const uint32_t code = in.le32(), flags = in.le32(), nested = in.le32(), address = in.le32();
    uint32_t count = in.le32();
    count = count < 15 ? count : 15;
    put(info + 0x00, code, 4);
    put(info + 0x04, flags, 4);
    put(info + 0x08, nested, 8);
    put(info + 0x10, address, 8);
    put(info + 0x18, count, 4);
    for (uint32_t i = 0; i < 15; ++i) put(info + 0x20 + 8 * i, in.le32(), 8);
  } else {
    uint8_t record[0x98];
    if (!p.read_user(r.args[0], ByteView(record, sizeof(record)))) [[unlikely]] return kDbgNotHandled;
    for (uint32_t i = 0; i < sizeof(record); ++i) info[i] = record[i];
  }
  put(info + 0x98, (r.args[1] & 0xFF) ? 1 : 0, 4);      // FirstChance
  return post_and_wait(p, kStateException, p.runtime() ? p.runtime()->current_thread_id() : p.main_thread_id(), info, sizeof(info), r.args[2]);
}

// A thread that waits for the debugger at an exception is stopped at that exception: its registers are the CONTEXT it waits with.
bool debug_stopped_context(uint64_t pid, uint64_t tid, uint64_t* address) {
  ObjectManager* objects = system_objects();
  if (!objects) return false;
  bool found = false;
  objects->sync().lock();
  const Attached* a = attachment_of(pid);
  DebugObject* o = a ? object_by_id(a->object) : nullptr;
  if (o) for (const Event& e : o->events) if (e.used && e.blocking && !e.orphan && !e.continued && e.pid == pid && e.tid == tid && e.context != 0) { *address = e.context; found = true; break; }
  objects->sync().unlock();
  return found;
}

}  // namespace process::windowsabi
