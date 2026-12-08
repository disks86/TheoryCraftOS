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
#include "Process/WindowsThreads.hpp"
#include "Process/WindowsPorts.hpp"
#include "Process/WindowsObjects.hpp"
#include "Process/WindowsTokens.hpp"
#include "Process/AddressSpace.hpp"
#include "Process/WindowsFiles.hpp"
#include "Process/WindowsProcess.hpp"
#include "Process/WindowsDebug.hpp"
#include "Process/Objects.hpp"
#include "Process/WindowsException.hpp"
#include "Process/WindowsStartup.hpp"
#include "Process/WindowsMemory.hpp"

namespace process::windowsabi {

namespace {

constexpr uint32_t kSuccess = 0, kTimeout = 0x102, kAlerted = 0x101, kInvalidHandle = 0xC0000008u, kInvalidParameter = 0xC000000Du, kAccessViolation = 0xC0000005u,
                   kNotImplemented = 0xC0000002u, kObjectTypeMismatch = 0xC0000024u, kInsufficientResources = 0xC000009Au, kInfoLengthMismatch = 0xC0000004u,
                   kInvalidInfoClass = 0xC0000003u;
constexpr uint64_t kCurrentThread = ~uint64_t{1};      // NtCurrentThread() = (HANDLE)-2
constexpr uint32_t kCreateSuspended = 1;
constexpr uint32_t kStillActive = 259;

// The thread a handle names: the pseudo handle of the calling thread, or a thread descriptor. Null if it is neither.
// A handle made with fewer rights than a thread has (OpenThread with an access mask) lacks the rights in its `denied` set; the current-thread pseudo handle has them all.
bool thread_handle_lacks(Process& p, uint64_t handle, uint32_t rights) {
  if (handle == kCurrentThread || handle == 0 || handle % 4 != 0 || handle / 4 > Process::kMaxDescriptors) return false;
  return (p.files().denied_access(handle / 4 - 1) & rights) == rights;
}

// The thread a handle names. NULL is no handle (only NtTerminateThread takes it for the calling thread: null_is_current).
Process::ThreadRecord* thread_of(Process& p, uint64_t handle, bool null_is_current = false) {
  if (handle == kCurrentThread || (handle == 0 && null_is_current)) return p.runtime() ? p.find_thread(p.runtime()->current_thread_id()) : p.find_thread(p.main_thread_id());
  if (handle % 4 != 0 || handle / 4 > Process::kMaxDescriptors) return nullptr;
  const uint64_t slot = handle / 4 - 1;
  if (p.files().kind(slot) != DescriptorKind::Thread) return nullptr;
  return p.find_thread(p.files().token(slot));
}

// The status for a handle that names no thread: STATUS_OBJECT_TYPE_MISMATCH for a handle of another kind (the current-process pseudo handle, a descriptor that is open),
// STATUS_INVALID_HANDLE for one that names nothing.
uint32_t not_a_thread_status(Process& p, uint64_t handle) {
  if (handle == ~uint64_t{0}) return kObjectTypeMismatch;      // NtCurrentProcess()
  if (handle == 0 || handle % 4 != 0 || handle / 4 > Process::kMaxDescriptors) return kInvalidHandle;
  const DescriptorKind kind = p.files().kind(handle / 4 - 1);
  return kind == DescriptorKind::Closed || kind == DescriptorKind::Thread ? kInvalidHandle : kObjectTypeMismatch;      // (a thread handle whose record is gone: as before)
}

bool put32(Process& p, uint64_t address, uint32_t v) {
  const uint8_t raw[4] = {uint8_t(v), uint8_t(v >> 8), uint8_t(v >> 16), uint8_t(v >> 24)};
  return p.write_user(address, ConstByteView(raw, 4));
}

}  // namespace

bool remote_thread_handle(Process& p, uint64_t handle, uint64_t* thread_id) {
  if (handle == 0 || handle % 4 != 0 || handle / 4 > Process::kMaxDescriptors) return false;
  const uint64_t slot = handle / 4 - 1;
  ObjectManager* objects = system_objects();
  if (!objects || p.files().kind(slot) != DescriptorKind::Process) return false;
  bool exited = false;
  uint32_t code = 0;
  uint64_t owner = 0;
  if (!objects->query_process(uint32_t(p.files().token(slot)), &exited, &code, &owner) || owner < kRemoteThreadIdLimit) return false;
  *thread_id = owner;
  return true;
}

// A thread of a 32-bit program: its FS base is its 32-bit TEB, and its start routine finds its two arguments on the stack.
static bool start_32bit_thread(Process& process, uint64_t teb, uint64_t stack_top, uint64_t start, uint64_t argument, ThreadStart* ts) {
  if (process.arch() != UserArch::X86_32) return true;
  ts->fs_base = teb + kWindowsTeb32Offset;
  IUserMemory* memory = process.address_space();
  return memory && windows_initial_stack_32(*memory, stack_top, static_cast<uint32_t>(start), static_cast<uint32_t>(argument), &ts->stack_pointer);
}

// The stack of a new thread from NtCreateThreadEx's StackSize (what it commits) and MaximumStackSize (what it reserves), 0 for the image's (SizeOfStackCommit,
// SizeOfStackReserve): at least two pages committed; a commit as large as the reserve makes the reserve the commit rounded up to 1 MiB; the reserve is rounded up to the
// allocation granularity. False for sizes no address space holds.
static bool thread_stack_sizes(const Process& p, uint64_t commit, uint64_t reserve, WindowsThreadInput* in) {
  constexpr uint64_t kMaxReserve = 1ull << 40, kMinCommit = 2 * AddressSpace::kPageSize, kMiB = 1ull << 20;
  uint64_t image_reserve = 0, image_commit = 0;
  for (uint32_t i = 0; i < 8; ++i) {      // SECTION_IMAGE_INFORMATION.MaximumStackSize, CommittedStackSize
    image_reserve |= uint64_t{p.image_information()[16 + i]} << (8 * i);
    image_commit |= uint64_t{p.image_information()[24 + i]} << (8 * i);
  }
  if (commit == 0) commit = image_commit;
  if (reserve == 0) reserve = image_reserve != 0 ? image_reserve : p.thread_support().stack_bytes;
  if (commit > kMaxReserve || reserve > kMaxReserve) [[unlikely]] return false;
  commit = (commit + AddressSpace::kPageSize - 1) & ~(AddressSpace::kPageSize - 1);
  commit = commit < kMinCommit ? kMinCommit : commit;
  if (commit >= reserve) reserve = (commit + kMiB - 1) & ~(kMiB - 1);
  in->stack_bytes = (reserve + AddressSpace::kWindowsGranularity - 1) & ~(AddressSpace::kWindowsGranularity - 1);
  in->stack_commit = commit;
  return true;
}

uint32_t create_thread_in(Process& target, uint64_t start, uint64_t argument_value, bool suspended, uint64_t commit, uint64_t reserve, uint64_t address_limit, uint64_t* thread_id) {
  IProcessRuntime* runtime = target.runtime();
  AddressSpace* space = target.address_space();
  const Process::ThreadSupport& support = target.thread_support();
  if (!runtime || !space || support.start_thunk == 0) return kNotImplemented;      // not a Windows program with threads
  if (start == 0 || start >= 0x0000800000000000ull) return kInvalidParameter;
  WindowsThreadInput in;
  if (!thread_stack_sizes(target, commit, reserve, &in)) [[unlikely]] return kInvalidParameter;
  in.address_limit = address_limit;
  Process::ThreadRecord* record = target.add_thread(target.next_thread_id());
  if (!record) return kInsufficientResources;
  const uint64_t id = record->id;
  in.peb = support.peb;
  in.process_id = target.id();
  in.thread_id = id;
  for (uint32_t i = 0; i < support.tls_count; ++i) in.tls[i] = support.tls[i];
  in.tls_count = support.tls_count;
  WindowsThread thread;
  if (build_windows_thread(*space, in, &thread) != LoadStatus::Ok) {
    record->used = false;
    return in.address_limit != 0 ? 0xC0000017u : kInsufficientResources;      // (STATUS_NO_MEMORY: nothing free below the zero bits' limit)
  }
  record->teb = thread.teb;
  record->start_address = start;
  record->region_base = thread.region_base;
  record->region_size = thread.region_size;
  ThreadStart ts;
  ts.entry = support.start_thunk;
  ts.argument = start;
  ts.argument2 = argument_value;
  ts.stack_pointer = thread.stack_pointer;
  ts.gs_base = thread.teb;
  if (!start_32bit_thread(target, thread.teb, thread.stack_top, start, argument_value, &ts)) return kAccessViolation;
  ts.id = id;
  const bool gate = !suspended && debug_object_of(target.id()) != 0;      // (a thread of a debugged program does not run before its event is continued)
  if (!runtime->start_thread(ts, suspended || gate)) {
    space->unmap(thread.region_base, thread.region_size);
    record->used = false;
    return kInsufficientResources;
  }
  record->started = !(suspended || gate);
  record->suspend_count = suspended ? 1 : 0;
  record->debug_hold = gate;
  *thread_id = id;
  debug_thread_created(target, id, start, gate);
  return kSuccess;
}

uint32_t thread_status_in(Process& target, uint64_t thread_id, uint64_t* exit_code) {
  Process::ThreadRecord* record = target.find_thread(thread_id);
  if (!record) { *exit_code = kStillActive + 1; return kInvalidHandle; }
  *exit_code = record->finished ? record->exit_code : kStillActive;
  return kSuccess;
}

// The WoW64 CPU area of a thread of a 32-bit program (TEB64.TlsSlots[WOW64_TLS_CPURESERVED]) holds its registers as the kernel last read or changed them for a caller
// (on Windows, as they were when the thread last left 32-bit code; here a thread of a 32-bit program never runs 64-bit code in user mode).
void refresh_wow64_cpu_area(Process& target, const Process::ThreadRecord& record, const X86Context& context) {
  if (target.arch() != UserArch::X86_32 || record.teb == 0) return;
  uint64_t area = 0;
  if (!target.read_user_u64(record.teb + kTebCpuReservedSlot, &area) || area == 0) [[unlikely]] return;
  (void)write_wow64_cpu_area(target, area, context);      // (a program that unmapped its own CPU area has no copy of its registers there; nothing else depends on it)
}

// The registers of a thread of `target` that has not run yet (or is parked), for GetContext/SetContext.
uint32_t context_in(Process& target, uint64_t thread_id, bool set, X86Context* context, uint32_t* traits) {
  Process::ThreadRecord* record = target.find_thread(thread_id);
  IProcessRuntime* runtime = target.runtime();
  *traits = target.arch() == UserArch::X86_32 ? kThreadIs32Bit : 0;
  if (!record || !runtime || !context) return kInvalidHandle;
  if (record->finished) return 0xC000004Bu;      // STATUS_THREAD_IS_TERMINATING
  uint64_t stopped_at = 0;
  if (debug_stopped_context(target.id(), thread_id, &stopped_at)) {      // (waiting for a debugger at an exception: its registers are those of the exception)
    *traits |= kThreadInException;
    if (set) return store_context(target, stopped_at, *context) ? kSuccess : kAccessViolation;
    return apply_context(target, stopped_at, context) ? kSuccess : kAccessViolation;
  }
  X86Context probe;
  if (!runtime->get_context(record->id, &probe)) return record->suspend_count == 0 ? 0xC000000Du : 0xC0000001u;      // (it runs: a thread that is not parked has no registers to give)
  if (runtime->in_system_call(record->id)) *traits |= kThreadInService;
  if (set) {
    if (!runtime->set_context(record->id, *context)) return 0xC0000001u;
    refresh_wow64_cpu_area(target, *record, *context);
    return kSuccess;
  }
  *context = probe;
  refresh_wow64_cpu_area(target, *record, probe);
  return kSuccess;
}

// A thread that debugged (DbgUiSetThreadDebugObject keeps the handle in its TEB, at 0x1660) lets go of it when it ends; one that is ended from outside never gets to.
static void close_thread_debug_object(Process& target, const Process::ThreadRecord& record) {
  uint64_t handle = 0;
  if (record.teb == 0 || !target.read_user_u64(record.teb + 0x1660, &handle) || handle == 0 || handle % 4 != 0 || handle / 4 > Process::kMaxDescriptors) return;
  const uint64_t slot = handle / 4 - 1;
  if (target.files().kind(slot) == DescriptorKind::DebugObject) target.close_descriptor(slot);
}

uint32_t terminate_thread_in(Process& target, uint64_t thread_id, uint32_t code) {
  Process::ThreadRecord* record = target.find_thread(thread_id);
  if (!record) return kInvalidHandle;
  if (record->finished) return kSuccess;
  close_thread_debug_object(target, *record);
  if (!record->started) { end_thread(target, *record, code); return kSuccess; }
  if (!target.runtime()) return kNotImplemented;
  target.runtime()->request_terminate(record->id, code);
  if (ObjectManager* objects = system_objects()) objects->notify();
  return kSuccess;
}

uint32_t suspend_thread_in(Process& target, uint64_t thread_id, uint64_t* previous_count) {
  Process::ThreadRecord* record = target.find_thread(thread_id);
  if (!record || !target.runtime()) return kInvalidHandle;
  if (record->finished) return 0xC000004Bu;      // STATUS_THREAD_IS_TERMINATING
  if (record->suspend_count >= 127) return 0xC000004Au;      // STATUS_SUSPEND_COUNT_EXCEEDED
  *previous_count = uint32_t(record->suspend_count++);
  if (*previous_count == 0 && record->started) {
    target.runtime()->request_suspend(record->id);
    if (ObjectManager* objects = system_objects()) objects->notify();      // (a thread that waits looks again and stops)
  }
  return kSuccess;
}

uint32_t release_debug_hold_in(Process& target, uint64_t thread_id) {
  Process::ThreadRecord* record = target.find_thread(thread_id);
  if (!record || !target.runtime()) return kInvalidHandle;
  if (!record->debug_hold) return kSuccess;
  record->debug_hold = false;
  if (!record->started && record->suspend_count == 0 && !record->finished) {
    if (!target.runtime()->resume_thread(record->id)) return kInsufficientResources;
    record->started = true;
  }
  return kSuccess;
}

uint32_t resume_thread_in(Process& target, uint64_t thread_id, uint64_t* previous_count) {
  Process::ThreadRecord* record = target.find_thread(thread_id);
  if (!record || !target.runtime()) return kInvalidHandle;
  *previous_count = uint32_t(record->suspend_count);
  if (record->suspend_count > 0 && !record->finished) {
    if (--record->suspend_count == 0) {
      if (!record->started) {
        if (record->debug_hold) return kSuccess;      // (it starts when the debugger has continued its event)
        if (!target.runtime()->resume_thread(record->id)) { ++record->suspend_count; return kInsufficientResources; }
        record->started = true;
      } else {
        target.runtime()->request_resume(record->id);
      }
    }
  }
  return kSuccess;
}

// NtCreateThreadEx(PHANDLE Thread, ACCESS_MASK, POBJECT_ATTRIBUTES, HANDLE Process, PVOID StartRoutine, PVOID Argument, ULONG CreateFlags, SIZE_T ZeroBits,
//                  SIZE_T StackSize, SIZE_T MaximumStackSize, PVOID AttributeList)
uint32_t nt_create_thread_ex(Process& p, const SyscallRequest& r) {
  uint64_t start = 0, argument_value = 0, flags = 0, stack_size = 0, max_stack = 0;
  if (!windowsabi::argument(p, r, 4, &start) || !windowsabi::argument(p, r, 5, &argument_value) || !windowsabi::argument(p, r, 6, &flags) || !windowsabi::argument(p, r, 8, &stack_size) ||
      !windowsabi::argument(p, r, 9, &max_stack))
    return kAccessViolation;
  uint64_t address_limit = 0, zero_bits = 0;
  if (!windowsabi::argument(p, r, 7, &zero_bits)) [[unlikely]] return kAccessViolation;
  const uint32_t limited = windowsabi::zero_bits_limit(zero_bits, &address_limit);      // ZeroBits: where the stack may lie
  if (limited != kSuccess) [[unlikely]] return limited;
  IProcessRuntime* runtime = p.runtime();
  AddressSpace* space = p.address_space();
  const Process::ThreadSupport& support = p.thread_support();
  if (!runtime || !space || support.start_thunk == 0) return kNotImplemented;      // a process of one thread
  if (p.threads_terminated() && r.args[3] == ~uint64_t{0}) return 0xC000010Au;      // STATUS_PROCESS_IS_TERMINATING
  if (r.args[3] != ~uint64_t{0}) {      // a thread in another program: the handle names it by its id and can be waited for
    bool exited = false;
    uint32_t code = 0;
    uint64_t pid = 0;
    ObjectManager* objects = system_objects();
    if (!objects || !process_handle_info(p, r.args[3], &exited, &code, &pid)) return kInvalidHandle;
    if (pid == p.id() && p.threads_terminated()) return 0xC0000022u;      // STATUS_ACCESS_DENIED (the program is ending)
    if (pid != p.id()) {
      if (exited) return 0xC000010Au;      // STATUS_PROCESS_IS_TERMINATING
      IProcessRuntime::RemoteOp op;
      op.kind = IProcessRuntime::RemoteOp::CreateThread;
      op.address = start; op.argument = argument_value; op.suspended = (flags & kCreateSuspended) != 0;
      op.stack_size = stack_size; op.size = max_stack; op.done = address_limit;      // (commit, reserve and the zero bits' limit: see run_remote)
      const uint32_t status = runtime->remote_operation(pid, op);
      if (status != kSuccess) [[unlikely]] return status;
      const ObjectManager::Created c = objects->create_process(op.thread_id);      // (an object that is signalled when the thread ends; see ObjectManager::process_exited)
      if (c.id == 0) return c.status;
      const int64_t slot = p.files().open_token(DescriptorKind::Process, c.id);
      if (slot < 0) { objects->release(c.id); return kInsufficientResources; }
      if (!p.write_user_u64(r.args[0], (uint64_t(slot) + 1) * 4)) { p.close_descriptor(uint64_t(slot)); return kAccessViolation; }
      IProcessRuntime::RemoteOp check;      // (it may have ended before the object existed)
      check.kind = IProcessRuntime::RemoteOp::ThreadStatus;
      check.thread_id = op.thread_id;
      if (runtime->remote_operation(pid, check) == kSuccess && check.size != kStillActive) objects->process_exited(op.thread_id, uint32_t(check.size));
      return kSuccess;
    }
  }
  if (start == 0 || start >= 0x0000800000000000ull) return kInvalidParameter;
  WindowsThreadInput in;
  if (!thread_stack_sizes(p, stack_size, max_stack, &in)) [[unlikely]] return kInvalidParameter;
  in.address_limit = address_limit;
  Process::ThreadRecord* record = p.add_thread(p.next_thread_id());
  if (!record) return kInsufficientResources;
  const uint64_t id = record->id;
  in.peb = support.peb;
  in.process_id = p.id();
  in.thread_id = id;
  for (uint32_t i = 0; i < support.tls_count; ++i) in.tls[i] = support.tls[i];
  in.tls_count = support.tls_count;
  WindowsThread thread;
  if (build_windows_thread(*space, in, &thread) != LoadStatus::Ok) {
    record->used = false;
    return in.address_limit != 0 ? 0xC0000017u : kInsufficientResources;      // (STATUS_NO_MEMORY: nothing free below the zero bits' limit)
  }
  const int64_t slot = p.files().open_token(DescriptorKind::Thread, id);
  const uint64_t handle = slot < 0 ? 0 : (uint64_t(slot) + 1) * 4;
  if (slot < 0 || !p.write_user_u64(r.args[0], handle)) {
    if (slot >= 0) p.files().close(uint64_t(slot));
    space->unmap(thread.region_base, thread.region_size);
    record->used = false;
    return slot < 0 ? kInsufficientResources : kAccessViolation;
  }
  record->teb = thread.teb;
  record->start_address = start;
  record->hidden_from_debugger = (flags & 4) != 0;      // THREAD_CREATE_FLAGS_HIDE_FROM_DEBUGGER
  if (flags & 2) {      // THREAD_CREATE_FLAGS_SKIP_THREAD_ATTACH: TEB.SameTebFlags.SkipThreadAttach (ntdll then neither tells the libraries about the thread nor gives it thread-local storage)
    const uint8_t same_teb_flags[2] = {0x08, 0x00};
    p.write_user(thread.teb + 0x17EE, ConstByteView(same_teb_flags, 2));
  }
  record->region_base = thread.region_base;
  record->region_size = thread.region_size;
  ThreadStart ts;
  ts.entry = support.start_thunk;
  ts.argument = start;
  ts.argument2 = argument_value;
  ts.stack_pointer = thread.stack_pointer;
  ts.gs_base = thread.teb;
  if (!start_32bit_thread(p, thread.teb, thread.stack_top, start, argument_value, &ts)) return kAccessViolation;
  ts.id = id;
  const bool suspended = (flags & kCreateSuspended) != 0;
  const bool gate = !suspended && debug_object_of(p.id()) != 0;      // (a thread of a debugged program does not run before its event is continued)
  if (!runtime->start_thread(ts, suspended || gate)) {
    p.files().close(uint64_t(slot));
    space->unmap(thread.region_base, thread.region_size);
    record->used = false;
    return kInsufficientResources;
  }
  record->started = !(suspended || gate);
  record->suspend_count = suspended ? 1 : 0;
  record->debug_hold = gate;
  debug_thread_created(p, id, start, gate);
  return kSuccess;
}

// A thread has ended (itself, or because it was told to): its stack, TEB and TLS block go, its mutexes are abandoned, whoever waits for it looks again, and the last thread
// takes the process with it.
void end_thread(Process& p, Process::ThreadRecord& record, uint32_t code) {
  record.finished = true;
  record.exit_code = code;
  // The APCs still queued for it are never delivered (their reserve objects can be used again), as on Windows.
  for (uint32_t i = 0; i < record.apc_count; ++i) if (record.apcs[i].reserve) reserve_give_back(record.apcs[i].reserve);
  record.apc_count = 0;
  Process::note_special_apcs(record);
  token_thread_ended(record.id);      // (its impersonation token goes with it)
  if (record.region_size && p.address_space()) {
    // (the region is the stack, then the TEB and the TLS block: the stack of a thread that became a fiber may be switched to later, so only what follows it goes)
    const bool keep = record.keep_stack && record.teb > record.region_base && record.teb - record.region_base < record.region_size;
    const uint64_t from = keep ? record.teb : record.region_base;
    p.address_space()->unmap(from, record.region_size - (from - record.region_base));
    record.region_size = 0;
  }
  for (uint32_t i = 0; i < kMaxTlsModules; ++i) {      // thread-local blocks of libraries loaded after the thread began
    if (record.extra_tls[i] != 0 && p.address_space()) p.address_space()->unmap(record.extra_tls[i], record.extra_tls_size[i]);
    record.extra_tls[i] = 0;
    record.extra_tls_size[i] = 0;
  }
  if (ObjectManager* objects = system_objects()) { objects->abandon_thread(record.id); objects->io_cancel_thread(record.id); objects->process_exited(record.id, code); }      // (the second: a handle to the thread from another program)
  debug_thread_exited(p, record.id, code);
  ports_thread_ended(p.id(), record.id);      // (a server of a port the thread registered with is told)
  if (p.live_threads() == 0) p.terminate(code);
  if (p.runtime()) p.runtime()->notify();
  if (ObjectManager* objects = system_objects()) objects->notify();
}

// NtTerminateThread(HANDLE Thread, NTSTATUS ExitStatus): the calling thread ends at once; another one is told to end (it does at its next system call or timer tick).
uint32_t nt_terminate_thread(Process& p, const SyscallRequest& r) {
  if (thread_handle_lacks(p, r.args[0], 0x1)) return 0xC0000022u;
  uint64_t remote_id = 0;
  if (remote_thread_handle(p, r.args[0], &remote_id)) {
    IProcessRuntime::RemoteOp op;
    op.kind = IProcessRuntime::RemoteOp::TerminateThread;
    op.thread_id = remote_id; op.size = uint32_t(r.args[1]);
    return p.runtime() ? p.runtime()->remote_operation(remote_id & (kRemoteThreadIdLimit - 1), op) : kNotImplemented;
  }
  Process::ThreadRecord* record = thread_of(p, r.args[0], true);
  if (!record) return kInvalidHandle;
  const uint64_t self = p.runtime() ? p.runtime()->current_thread_id() : p.main_thread_id();
  const uint32_t code = uint32_t(r.args[1]);
  if (record->id == self) {
    end_thread(p, *record, code);
    p.request_thread_exit(code);      // (the thread never returns to user mode)
    return kSuccess;
  }
  if (record->finished) return kSuccess;
  close_thread_debug_object(p, *record);
  if (!record->started) {      // it never ran: nothing to stop
    end_thread(p, *record, code);
    return kSuccess;
  }
  if (!p.runtime()) return kNotImplemented;
  p.runtime()->request_terminate(record->id, code);
  if (ObjectManager* objects = system_objects()) objects->notify();      // (a thread waiting inside the kernel looks again and finds it is to end)
  return kSuccess;
}

uint32_t terminate_other_threads(Process& p, uint32_t code) {
  if (!p.runtime()) return kNotImplemented;
  const uint64_t self = p.runtime()->current_thread_id();
  p.set_threads_terminated();
  for (uint32_t i = 0; i < Process::kMaxThreads; ++i) {
    Process::ThreadRecord* record = p.thread_at(i);
    if (!record || !record->used || record->finished || record->id == self) continue;
    if (!record->started) { end_thread(p, *record, code); continue; }
    p.runtime()->request_terminate(record->id, code);
  }
  if (ObjectManager* objects = system_objects()) objects->notify();
  return kSuccess;
}

// NtSuspendThread(HANDLE Thread, PULONG PreviousSuspendCount)
uint32_t nt_suspend_thread(Process& p, const SyscallRequest& r) {
  if (thread_handle_lacks(p, r.args[0], 0x2)) return 0xC0000022u;
  {      // a thread of another program: one made by CreateRemoteThread, or the main thread whose handle CreateProcess gave out
    uint64_t remote_id = 0;
    if (remote_thread_handle(p, r.args[0], &remote_id)) {
      IProcessRuntime::RemoteOp op;
      op.kind = IProcessRuntime::RemoteOp::SuspendThread;
      op.thread_id = remote_id;
      const uint64_t pid = process_of_thread_id(remote_id);
      // (the main thread of a program made suspended that has not run counts that suspension too)
      const uint32_t creation = remote_id == windows_main_thread_id(pid) && p.runtime() && p.runtime()->process_not_started(pid) ? 1 : 0;
      const uint32_t status = p.runtime() ? p.runtime()->remote_operation(pid, op) : kNotImplemented;
      if (status == kSuccess && r.args[1] != 0 && !put32(p, r.args[1], uint32_t(op.size) + creation)) return kAccessViolation;
      return status == 0xC000010Au ? 0xC000004Bu : status;
    }
  }
  Process::ThreadRecord* record = thread_of(p, r.args[0]);
  if (!record) return kInvalidHandle;
  if (record->finished) return 0xC000004Bu;      // STATUS_THREAD_IS_TERMINATING
  if (record->suspend_count >= 127) return 0xC000004Au;      // STATUS_SUSPEND_COUNT_EXCEEDED
  const uint32_t previous = uint32_t(record->suspend_count++);
  if (previous == 0 && record->started && p.runtime()) {
    p.runtime()->request_suspend(record->id);
    if (ObjectManager* objects = system_objects()) objects->notify();
  }
  if (r.args[1] != 0 && !put32(p, r.args[1], previous)) return kAccessViolation;
  return kSuccess;
}

// NtResumeThread(HANDLE Thread, PULONG PreviousSuspendCount)
// NtAlertThread(HANDLE): the thread's next alertable wait ends with STATUS_ALERTED (or its current one does).
uint32_t nt_alert_thread(Process& p, const SyscallRequest& r) {
  Process::ThreadRecord* record = thread_of(p, r.args[0]);
  if (!record) return kInvalidHandle;
  if (record->finished) return 0xC0000001u;
  record->alert_pending = true;
  if (p.runtime()) p.runtime()->notify();
  if (ObjectManager* objects = system_objects()) objects->notify();
  return kSuccess;
}

// NtAlertResumeThread(HANDLE, PULONG PreviousSuspendCount)
uint32_t nt_alert_resume_thread(Process& p, const SyscallRequest& r) {
  const uint32_t status = nt_resume_thread(p, r);
  if (status != kSuccess) [[unlikely]] return status;
  return nt_alert_thread(p, r);
}

uint32_t nt_resume_thread(Process& p, const SyscallRequest& r) {
  if (thread_handle_lacks(p, r.args[0], 0x2)) return 0xC0000022u;
  uint64_t remote_id = 0;
  if (remote_thread_handle(p, r.args[0], &remote_id)) {
    IProcessRuntime::RemoteOp op;
    op.kind = IProcessRuntime::RemoteOp::ResumeThread;
    op.thread_id = remote_id;
    const uint64_t pid = process_of_thread_id(remote_id);
    if (!p.runtime()) return kNotImplemented;
    if (remote_id == windows_main_thread_id(pid) && p.runtime()->process_not_started(pid)) {
      // A program made suspended that has not run: its main thread's count is that suspension and the ones added since (SuspendThread, a debugger's attach),
      // and the creation's goes first - the program starts, and its thread stops before its first instruction while it is still suspended (see user_main).
      // The previous count says both.
      IProcessRuntime::RemoteOp thread_status;
      thread_status.kind = IProcessRuntime::RemoteOp::ThreadStatus;
      thread_status.thread_id = remote_id;
      const uint32_t added = p.runtime()->remote_operation(pid, thread_status) == kSuccess ? thread_status.old_protect : 0;
      const uint32_t previous = (p.runtime()->resume_process(pid) ? 1u : 0u) + added;
      if (r.args[1] != 0 && !put32(p, r.args[1], previous)) return kAccessViolation;
      return kSuccess;
    }
    uint32_t status = p.runtime()->remote_operation(pid, op);
    uint64_t previous = op.size;
    if (remote_id == windows_main_thread_id(pid) && !(status == kSuccess && previous > 0)) {
      // The main thread whose handle CreateProcess gave out, not suspended with SuspendThread: a program made with CREATE_SUSPENDED starts now (its one suspension);
      // one that has ended has nothing to resume.
      if (status != kSuccess && status != 0xC000010Au) return status;
      previous = p.runtime()->resume_process(pid) ? 1 : 0;
      status = kSuccess;
    }
    if (status == kSuccess && r.args[1] != 0 && !put32(p, r.args[1], uint32_t(previous))) return kAccessViolation;
    return status;
  }
  {      // the handle of a Linux program CreateProcess started (its process object stands for its main thread, whose id is the process's)
    bool other = false;
    uint32_t previous = 0;
    const uint32_t status = resume_process_handle(p, r.args[0], &previous, &other);
    if (other) {
      if (status == kSuccess && r.args[1] != 0 && !put32(p, r.args[1], previous)) return kAccessViolation;
      return status;
    }
  }
  Process::ThreadRecord* record = thread_of(p, r.args[0]);
  if (!record) return kInvalidHandle;
  const uint32_t previous = uint32_t(record->suspend_count);
  if (record->suspend_count > 0 && !record->finished && p.runtime()) {
    if (--record->suspend_count == 0) {
      if (!record->started) {      // created suspended: it starts now
        if (record->debug_hold) {      // (not before the debugger has continued the event that reports it)
          if (r.args[1] != 0 && !put32(p, r.args[1], previous)) return kAccessViolation;
          return kSuccess;
        }
        if (!p.runtime()->resume_thread(record->id)) { ++record->suspend_count; return kInsufficientResources; }
        record->started = true;
      } else {
        p.runtime()->request_resume(record->id);
      }
    }
  }
  if (r.args[1] != 0 && !put32(p, r.args[1], previous)) return kAccessViolation;
  return kSuccess;
}

// NtGetContextThread(HANDLE Thread, PCONTEXT) and NtSetContextThread(HANDLE Thread, PCONTEXT): the thread must be suspended (the call waits a moment for it to stop).
// The registers of a thread of another program that may be running: it is suspended for the moment (and waited for) unless it is stopped already. `*suspended_here` says it has to
// be resumed when the caller is done. `*traits` gets what the program says about the thread (kThreadIs32Bit, kThreadInService).
uint32_t remote_get_context(Process& p, uint64_t pid, uint64_t tid, X86Context* context, bool* suspended_here, uint32_t* traits) {
  IProcessRuntime::RemoteOp op;
  op.kind = IProcessRuntime::RemoteOp::GetContext;
  op.thread_id = tid; op.context = context;
  // A thread that is suspended or stopped at a debug event keeps its registers still. One that merely waits in the kernel may look parked now and run a moment later (the
  // registers read would then not be the ones written back), so it is suspended first like any thread that runs.
  uint64_t ignored = 0;
  IProcessRuntime::RemoteOp state;
  state.kind = IProcessRuntime::RemoteOp::ThreadStatus;
  state.thread_id = tid;
  const bool still = debug_stopped_context(pid, tid, &ignored) || (p.runtime()->remote_operation(pid, state) == kSuccess && state.old_protect > 0);
  uint32_t status = p.runtime()->remote_operation(pid, op);
  *traits = op.type;
  // A thread that is suspended but has not stopped yet (it was suspended a moment ago, or has just started: it stops at its next system call or timer tick)
  // is waited for, as Windows' GetThreadContext waits for the suspension to take effect.
  for (uint32_t waited = 0; status == 0xC0000001u && still && waited < 3000; ++waited) {
    p.block_sleep(1000000);
    status = p.runtime()->remote_operation(pid, op);
    *traits = op.type;
  }
  if (status != kSuccess && status != 0xC000000Du) [[unlikely]] return status;      // (a thread that is gone, or not to be had)
  if (status == kSuccess && still) return status;
  IProcessRuntime::RemoteOp stop;
  stop.kind = IProcessRuntime::RemoteOp::SuspendThread;
  stop.thread_id = tid;
  if (p.runtime()->remote_operation(pid, stop) != kSuccess) return status;
  *suspended_here = true;
  for (uint32_t waited = 0; waited < 3000; ++waited) {
    status = p.runtime()->remote_operation(pid, op);
    *traits = op.type;
    if (status != 0xC0000001u) break;
    p.block_sleep(1000000);
  }
  return status;
}
void remote_release_context(Process& p, uint64_t pid, uint64_t tid) {
  IProcessRuntime::RemoteOp go;
  go.kind = IProcessRuntime::RemoteOp::ResumeThread;
  go.thread_id = tid;
  p.runtime()->remote_operation(pid, go);
}

// The registers of `record`, a thread of this program that is suspended (or not started yet): read into or set from the CONTEXT at `buffer`. The call waits for the
// thread to stop, at its next system call or timer tick.
uint32_t parked_context_call(Process& p, Process::ThreadRecord& record, uint64_t buffer, bool set, ContextView view) {
  IProcessRuntime* runtime = p.runtime();
  for (uint32_t waited = 0; record.started && !runtime->is_parked(record.id); ++waited) {
    if (waited > 5000 || p.exited()) [[unlikely]] return 0xC0000001u;
    p.block_sleep(1000000);
    if (record.finished) [[unlikely]] return 0xC000004Bu;
  }
  X86Context context;
  if (!runtime->get_context(record.id, &context)) [[unlikely]] return 0xC0000001u;
  view.in_service = runtime->in_system_call(record.id);
  if (!set) {
    const uint32_t status = store_context_status(p, buffer, context, view);
    if (status != kSuccess && status != 0x80000005u) [[unlikely]] return status;      // (STATUS_BUFFER_OVERFLOW: the CONTEXT is written, the XSTATE was too small)
    refresh_wow64_cpu_area(p, record, context);
    return status;
  }
  if (const uint32_t status = apply_context_status(p, buffer, &context, view)) [[unlikely]] return status;
  if (!runtime->set_context(record.id, context)) [[unlikely]] return 0xC0000001u;
  refresh_wow64_cpu_area(p, record, context);
  return kSuccess;
}

// Reads or writes the registers of the thread `handle` names through the CONTEXT at `buffer` in the caller's memory: an x64 CONTEXT for a 64-bit caller and an i386 one for
// a 32-bit caller (NtGetContextThread, NtSetContextThread), or with `wow64` always the i386 one, WOW64_CONTEXT, of a thread of a 32-bit program (ThreadWow64Context;
// STATUS_INVALID_PARAMETER for a thread that runs 64-bit code).
uint32_t context_call(Process& p, uint64_t handle, uint64_t buffer, bool set, bool wow64) {
  const bool caller32 = p.arch() == UserArch::X86_32;
  auto view_of = [&](uint32_t traits) {
    return ContextView{wow64 || caller32, (traits & kThreadIs32Bit) != 0, (traits & kThreadInService) != 0, (traits & kThreadInException) != 0};
  };
  // A thread of another program, which `pid` runs: suspended for the moment if it runs, then read and perhaps written.
  auto remote = [&](uint64_t pid, uint64_t tid) -> uint32_t {
    X86Context context;
    bool suspended_here = false;
    uint32_t traits = 0;
    const uint32_t status = remote_get_context(p, pid, tid, &context, &suspended_here, &traits);
    const ContextView view = view_of(traits);
    uint32_t result = status;
    if (status == kSuccess && wow64 && !view.thread32) {
      result = kInvalidParameter;
    } else if (status == kSuccess && set) {
      result = apply_context_status(p, buffer, &context, view);
      if (result == kSuccess) {
        IProcessRuntime::RemoteOp op;
        op.kind = IProcessRuntime::RemoteOp::SetContext;
        op.thread_id = tid; op.context = &context;
        result = p.runtime()->remote_operation(pid, op);
      }
    } else if (status == kSuccess) {
      result = store_context_status(p, buffer, context, view);
    }
    if (suspended_here) remote_release_context(p, pid, tid);
    return result == 0xC000010Au || result == kInvalidHandle || result == 0xC000000Bu ? 0xC000004Bu : result;      // (the program is gone: the thread is terminating)
  };
  uint64_t remote_id = 0;
  // A thread of another program: one made by CreateRemoteThread, or the main thread whose handle CreateProcess gave out.
  if (remote_thread_handle(p, handle, &remote_id) && p.runtime()) return remote(process_of_thread_id(remote_id), remote_id);
  Process::ThreadRecord* record = thread_of(p, handle);
  if (!record) return kInvalidHandle;
  IProcessRuntime* runtime = p.runtime();
  if (!runtime) return kNotImplemented;
  if (wow64 && !caller32) return kInvalidParameter;      // (a thread of this 64-bit program runs 64-bit code)
  if (record->finished) return 0xC000004Bu;
  if (record->id == runtime->current_thread_id()) {      // the calling thread's own: its registers as they are at this call; set, they take effect when it returns
    // (A WOW64_CONTEXT is a 32-bit caller's own CONTEXT layout, so what NtContinue reads is right for it too.)
    if (set) {
      X86Context trial;      // (a CONTEXT that cannot be used fails here, not when the call returns)
      if (const uint32_t status = apply_context_status(p, buffer, &trial, view_of((caller32 ? kThreadIs32Bit : 0) | kThreadInService))) [[unlikely]] return status;
      p.request_context_restore(buffer, true);      // (the way NtContinue goes on: only the parts the ContextFlags name change)
      return kSuccess;
    }
    X86Context context;
    if (!runtime->get_context(record->id, &context)) return 0xC0000001u;
    return store_context_status(p, buffer, context, view_of((caller32 ? kThreadIs32Bit : 0) | kThreadInService));      // (it is in this call)
  }
  // A thread that runs is suspended for the call, as Windows does (GetThreadContext of a running thread is its registers at some point while the call ran; set,
  // it goes on from the new ones), and resumed after it unless something else suspended it meanwhile.
  const bool suspended_here = record->started && record->suspend_count == 0;
  if (suspended_here) {
    ++record->suspend_count;
    runtime->request_suspend(record->id);
    if (ObjectManager* objects = system_objects()) objects->notify();      // (a thread in a wait parks in it)
  }
  const uint32_t status = parked_context_call(p, *record, buffer, set, view_of(caller32 ? kThreadIs32Bit : 0));
  if (suspended_here && record->suspend_count > 0 && !record->finished && --record->suspend_count == 0) runtime->request_resume(record->id);
  return status;
}
uint32_t nt_get_context_thread(Process& p, const SyscallRequest& r) { return context_call(p, r.args[0], r.args[1], false, false); }

// ThreadWow64Context (29) of NtQueryInformationThread and NtSetInformationThread: the WOW64_CONTEXT of a thread of a 32-bit program, which the caller's ContextFlags
// choose the parts of (RtlWow64GetThreadContext, RtlWow64SetThreadContext). The handle needs THREAD_GET_CONTEXT or THREAD_SET_CONTEXT; the buffer is exactly one
// WOW64_CONTEXT; nothing is written to ReturnLength.
constexpr uint32_t kThreadWow64Context = 29;
uint32_t wow64_context_information(Process& p, uint64_t handle, uint64_t buffer, uint32_t length, bool set) {
  if (thread_handle_lacks(p, handle, set ? 0x10 : 0x8)) [[unlikely]] return 0xC0000022u;      // STATUS_ACCESS_DENIED
  if (length != kContextBytes32) [[unlikely]] return kInfoLengthMismatch;
  if (buffer == 0) [[unlikely]] return kAccessViolation;
  return context_call(p, handle, buffer, set, true);
}
uint32_t nt_set_context_thread(Process& p, const SyscallRequest& r) { return context_call(p, r.args[0], r.args[1], true, false); }

// NtQueueApcThread(Thread, ApcRoutine, Arg1, Arg2, Arg3): the routine will be called with the arguments in that thread when it waits alertably (SleepEx, WaitForSingleObjectEx, ...)
// or tests for it (NtTestAlert); an alertable wait that is going on ends at once.
uint32_t nt_queue_apc_thread(Process& p, const SyscallRequest& r) {
  uint64_t arg3 = 0;
  if (!windowsabi::argument(p, r, 4, &arg3)) return kAccessViolation;
  Process::ThreadRecord* record = thread_of(p, r.args[0]);
  if (!record) return kInvalidHandle;
  if (record->finished) return 0xC0000001u;      // STATUS_UNSUCCESSFUL (the thread has ended)
  if (!Process::queue_apc(*record, Process::ThreadRecord::Apc{r.args[1], r.args[2], r.args[3], arg3})) return kInsufficientResources;
  if (p.runtime()) p.runtime()->notify();
  if (ObjectManager* objects = system_objects()) objects->notify();
  return kSuccess;
}

uint32_t nt_queue_apc_thread_ex(Process& p, const SyscallRequest& r, bool with_flags) {
  uint64_t routine = 0, a1 = 0, a2 = 0, a3 = 0, flags = 0;
  const uint32_t first = with_flags ? 3 : 2;
  if (with_flags && !windowsabi::argument(p, r, 2, &flags)) return kAccessViolation;
  if (!windowsabi::argument(p, r, first, &routine) || !windowsabi::argument(p, r, first + 1, &a1) || !windowsabi::argument(p, r, first + 2, &a2) || !windowsabi::argument(p, r, first + 3, &a3))
    return kAccessViolation;
  // (QUEUE_USER_APC_FLAGS_SPECIAL_USER_APC and QUEUE_USER_APC_CALLBACK_DATA_CONTEXT; NtQueueApcThreadEx's reserve handle 1 is the first of them)
  constexpr uint64_t kKnownFlags = Process::ThreadRecord::kApcSpecial | Process::ThreadRecord::kApcCallbackDataContext;
  if (flags & ~kKnownFlags) [[unlikely]] return 0xC00000EFu;      // STATUS_INVALID_PARAMETER_3
  if (!with_flags && r.args[1] == 1) flags = Process::ThreadRecord::kApcSpecial;
  // A special user APC interrupts the thread wherever it is in user mode, which a 32-bit (WoW64) thread cannot take on Windows: STATUS_NOT_SUPPORTED.
  if ((flags & Process::ThreadRecord::kApcSpecial) && p.arch() == UserArch::X86_32) [[unlikely]] return 0xC00000BBu;
  Process::ThreadRecord* record = thread_of(p, r.args[0]);
  if (!record) return kInvalidHandle;
  const uint64_t reserve_handle = r.args[1];
  uint32_t reserve = 0;
  if (reserve_handle > 1) {      // (0 and 1, QUEUE_USER_APC_FLAGS_SPECIAL_USER_APC, are not handles; 0x10000, QUEUE_USER_APC_CALLBACK_DATA_CONTEXT, is not one that can be used here)
    if (reserve_handle == 0x10000) return kInvalidHandle;
    if (reserve_handle == ~uint64_t{0} || reserve_handle == ~uint64_t{1}) return 0xC0000024u;      // (the pseudo handles of the process and the thread)
    if (const uint32_t status = reserve_take_handle(p, reserve_handle, &reserve)) return status;
  }
  if (record->finished) { if (reserve) reserve_give_back(reserve); return 0xC0000001u; }
  Process::ThreadRecord::Apc apc{routine, a1, a2, a3};
  apc.reserve = reserve;
  apc.flags = uint32_t(flags);
  if (!Process::queue_apc(*record, apc)) { if (reserve) reserve_give_back(reserve); return kInsufficientResources; }
  if (p.runtime()) p.runtime()->notify();
  if (ObjectManager* objects = system_objects()) objects->notify();
  return kSuccess;
}

// NtTestAlert(): STATUS_ALERTED if the calling thread was alerted (NtAlertThread), which the call takes, else STATUS_SUCCESS; the user APCs queued for it are
// delivered as the call returns (see deliver_user_apc), as Windows' KeTestAlertThread arranges.
uint32_t nt_test_alert(Process& p, const SyscallRequest&) {
  Process::ThreadRecord* record = thread_of(p, kCurrentThread);
  if (!record) [[unlikely]] return kInvalidHandle;
  const bool alerted = record->alert_pending;
  record->alert_pending = false;
  if (record->apc_count > 0) p.request_user_apcs();
  return alerted ? kAlerted : kSuccess;
}

// A user APC for the calling thread as it goes back to user mode, as Windows' kernel delivers one (KiDeliverApc, KiInitializeUserApc): the oldest special user APC,
// else - with `any` - the oldest one. The thread enters ntdll's KiUserApcDispatcher with the frame dispatch_user_apc writes on its stack, and comes back to `*at`
// when the dispatcher's NtContinue(Ex) loads the CONTEXT there; with its TestAlert the next one is delivered from that call. One that has no routine only ended the
// wait it was queued in: it is dropped. `after_wait`: an alertable wait ended with STATUS_USER_APC, which becomes STATUS_SUCCESS if no APC with a routine was
// waiting. True if `*at` is now the entry into KiUserApcDispatcher.
bool deliver_user_apc(Process& p, uint64_t thread_id, X86Context* at, bool any, bool after_wait) {
  constexpr uint32_t kUserApc = 0xC0;      // STATUS_USER_APC
  Process::ThreadRecord* record = p.find_thread(thread_id);
  if (!record || p.apc_dispatcher() == 0) [[unlikely]] return false;
  Process::ThreadRecord::Apc apc;
  while (Process::take_apc(*record, &apc, !any)) {
    if (apc.routine == 0) {
      if (apc.reserve) reserve_give_back(apc.reserve);
      continue;
    }
    X86Context entry;
    if (!dispatch_user_apc(p, *at, UserApc{apc.routine, apc.a1, apc.a2, apc.a3, apc.flags}, p.apc_dispatcher(), &entry)) [[unlikely]] {
      Process::untake_apc(*record, apc);      // (no stack for the frame: it stays queued)
      return false;
    }
    if (apc.reserve) reserve_give_back(apc.reserve);
    *at = entry;
    return true;
  }
  if (after_wait && uint32_t(at->gpr[X86Context::kRax]) == kUserApc) at->gpr[X86Context::kRax] = kSuccess;
  return false;
}

// NtOpenThread(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PCLIENT_ID): a thread of this process by its id.
uint32_t nt_open_thread(Process& p, const SyscallRequest& r) {
  uint8_t id[16];
  if (r.args[3] == 0 || !p.read_user(r.args[3], ByteView(id, 16))) return kAccessViolation;
  uint64_t process_id = 0, thread_id = 0;
  for (uint32_t i = 0; i < 8; ++i) { process_id |= uint64_t{id[i]} << (8 * i); thread_id |= uint64_t{id[8 + i]} << (8 * i); }
  // As on Windows, the low two bits of both ids are ignored (tid | 3 opens tid). A process id, or 0, names no thread; a process id given with the thread must be its own.
  process_id &= ~kClientIdIgnoredBits;
  thread_id &= ~kClientIdIgnoredBits;
  if (!is_thread_id(thread_id)) [[unlikely]] return 0xC000000Bu;      // STATUS_INVALID_CID
  if (process_id != 0 && process_id != process_of_thread_id(thread_id)) [[unlikely]] return 0xC000000Bu;
  process_id = process_of_thread_id(thread_id);
  if (process_id != p.id()) {      // a thread of another program: the handle is the one CreateRemoteThread gives out (the main thread's is the program's own, as CreateProcess's)
    ObjectManager* objects = system_objects();
    IProcessRuntime* runtime = p.runtime();
    if (!objects || !runtime || !runtime->process_exists(process_id)) return 0xC000000Bu;      // STATUS_INVALID_CID
    IProcessRuntime::RemoteOp check;
    check.kind = IProcessRuntime::RemoteOp::ThreadStatus;
    check.thread_id = thread_id;
    if (runtime->remote_operation(process_id, check) != kSuccess) return 0xC000000Bu;
    const ObjectManager::Created c = objects->create_process(thread_id);      // (an object that stands for the thread: see remote_thread_handle)
    if (c.id == 0) return c.status;
    const int64_t remote_slot = p.files().open_token(DescriptorKind::Process, c.id);
    if (remote_slot < 0) { objects->release(c.id); return kInsufficientResources; }
    if (!p.write_user_u64(r.args[0], (uint64_t(remote_slot) + 1) * 4)) { p.close_descriptor(uint64_t(remote_slot)); return kAccessViolation; }
    if (check.size != kStillActive) objects->process_exited(thread_id, uint32_t(check.size));
    return kSuccess;
  }
  Process::ThreadRecord* record = p.find_thread(thread_id);
  if (!record || record->finished) return 0xC000000Bu;      // STATUS_INVALID_CID
  uint32_t granted = 0;
  if (const uint32_t refused = open_with_descriptor(p, 'h', thread_id, uint32_t(r.args[1]), kThreadMapping, &granted)) return refused;
  const int64_t slot = p.files().open_token(DescriptorKind::Thread, thread_id);
  if (slot < 0) return kInsufficientResources;
  uint8_t attributes[4] = {};
  if (r.args[2] != 0) p.read_user(r.args[2] + 24, ByteView(attributes, 4));
  p.files().set_handle_flags(uint64_t(slot), (attributes[0] & 2) != 0, false);
  {      // the rights asked for (generic ones mapped); the others are denied to the handle
    p.files().set_denied_access(uint64_t(slot), ~granted & 0x1FFFFFu);
  }
  if (!p.write_user_u64(r.args[0], (uint64_t(slot) + 1) * 4)) { p.files().close(uint64_t(slot)); return kAccessViolation; }
  return kSuccess;
}

// NtGetNextThread(Process, Thread, DesiredAccess, HandleAttributes, Flags, PHANDLE NewThread): a handle to the thread that follows `Thread` (the first when it is null) among the
// threads of the process whose objects are there (one that ended, while a handle keeps it); flag 1 walks backwards. Only the calling process can be walked.
uint32_t nt_get_next_thread(Process& p, const SyscallRequest& r) {
  uint64_t flags_arg = 0, out = 0;
  if (!windowsabi::argument(p, r, 4, &flags_arg) || !windowsabi::argument(p, r, 5, &out)) [[unlikely]] return kAccessViolation;
  if (out == 0 || !p.write_user_u64(out, 0)) [[unlikely]] return kAccessViolation;      // (*NewThread is 0 whenever the call fails)
  const uint32_t flags = uint32_t(flags_arg);      // (a ULONG: the upper half of its stack slot is not the caller's)
  if (!windowsabi::names_own_process(p, r.args[0])) [[unlikely]] return kInvalidHandle;      // (the threads of another program are not walked: its handles are refused)
  if (flags & ~1u) [[unlikely]] return kInvalidParameter;
  const bool backwards = (flags & 1) != 0;
  uint64_t after = 0;
  if (r.args[1] != 0) {
    Process::ThreadRecord* from = thread_of(p, r.args[1]);
    if (!from) return kInvalidHandle;
    after = from->id;
  }
  // The live threads in the order they were made (their ids grow).
  Process::ThreadRecord* best = nullptr;
  for (uint32_t i = 0; i < Process::kMaxThreads; ++i) {
    Process::ThreadRecord* t = p.thread_at(i);
    if (!t || !t->used) continue;
    if (after != 0 && (backwards ? t->id >= after : t->id <= after)) continue;
    if (t->finished) {      // a thread that ended is still walked while its object is there: while a handle of the process refers to it
      bool referenced = false;
      for (uint64_t slot = 0; slot < Process::kMaxDescriptors && !referenced; ++slot) referenced = p.files().kind(slot) == DescriptorKind::Thread && p.files().token(slot) == t->id;
      if (!referenced) continue;
    }
    if (!best || (backwards ? t->id > best->id : t->id < best->id)) best = t;
  }
  // A thread that cannot be opened with the rights asked for is passed over: asking for none passes over every one (STATUS_NO_MORE_ENTRIES).
  if (!best || uint32_t(r.args[2]) == 0) return 0x8000001Au;      // STATUS_NO_MORE_ENTRIES
  uint32_t granted = 0;
  if (const uint32_t refused = open_with_descriptor(p, 'h', best->id, uint32_t(r.args[2]), kThreadMapping, &granted)) return refused;
  const int64_t slot = p.files().open_token(DescriptorKind::Thread, best->id);
  if (slot < 0) return kInsufficientResources;
  p.files().set_handle_flags(uint64_t(slot), (r.args[3] & 2) != 0, false);
  p.files().set_denied_access(uint64_t(slot), ~granted & 0x1FFFFFu);
  if (!p.write_user_u64(out, (uint64_t(slot) + 1) * 4)) { p.files().close(uint64_t(slot)); return kAccessViolation; }
  return kSuccess;
}

// NtQueryInformationThread(Thread, Class, Buffer, Length, ReturnLength): basic information (0), times (1), the start address (9), whether it is the last thread (12),
// the WOW64_CONTEXT of a thread of a 32-bit program (29) and the suspend count (35).
uint32_t nt_query_information_thread(Process& p, const SyscallRequest& r) {
  uint64_t returned = 0;
  if (!windowsabi::argument(p, r, 4, &returned)) return kAccessViolation;
  if (uint32_t(r.args[1]) == kThreadWow64Context) return wow64_context_information(p, r.args[0], r.args[2], uint32_t(r.args[3]), false);      // (of another program's thread too)
  {      // the fixed-size classes check the length (and ThreadHideFromDebugger the ReturnLength pointer) before the handle
    const uint32_t info_class = uint32_t(r.args[1]), length = uint32_t(r.args[3]);
    if (info_class == 17 && returned != 0 && !p.user_writable(returned, 4)) [[unlikely]] return kAccessViolation;
    const uint32_t exact = info_class == 17 ? 1u : info_class == 9 ? 8u : (info_class == 12 || info_class == 20 || info_class == 33 || info_class == 35) ? 4u : 0u;
    if (exact != 0 && length != exact) [[unlikely]] return kInfoLengthMismatch;
  }
  uint64_t remote_id = 0;
  if (remote_thread_handle(p, r.args[0], &remote_id)) {      // a thread of another program: what the object knows (basic information only)
    // (the main thread, whose handle CreateProcess gave out: what its program knows of it too)
    const bool main_thread_of_other = remote_id == windows_main_thread_id(process_of_thread_id(remote_id));
    const uint32_t remote_class = uint32_t(r.args[1]);
    if (remote_class != 0 && remote_class != 20 && !(remote_class == 9 && main_thread_of_other)) return kInvalidInfoClass;
    if (remote_class == 0 && uint32_t(r.args[3]) < 48) return kInfoLengthMismatch;
    bool exited = false;
    uint32_t code = 0;
    uint64_t owner = 0;
    uint64_t slot = r.args[0] / 4 - 1;
    if (!system_objects()->query_process(uint32_t(p.files().token(slot)), &exited, &code, &owner)) return kInvalidHandle;
    if (remote_class == 20) {      // ThreadIsTerminated
      if (returned != 0 && !p.write_user_u32(returned, 4)) return kAccessViolation;
      return p.write_user_u32(r.args[2], exited ? 1u : 0u) ? kSuccess : kAccessViolation;
    }
    if (remote_class == 9) {      // ThreadQuerySetWin32StartAddress of a main thread: its image's entry point (SECTION_IMAGE_INFORMATION.TransferAddress)
      IProcessRuntime::RemoteOp op;
      op.kind = IProcessRuntime::RemoteOp::ProcessInfo;
      uint64_t entry = 0;
      if (!exited && p.runtime() && p.runtime()->remote_operation(process_of_thread_id(owner), op) == kSuccess) for (uint32_t i = 0; i < 8; ++i) entry |= uint64_t{op.image[i]} << (8 * i);
      if (returned != 0 && !p.write_user_u32(returned, 8)) return kAccessViolation;
      return p.write_user_u64(r.args[2], entry) ? kSuccess : kAccessViolation;
    }
    uint8_t info[48] = {};
    if (main_thread_of_other && p.runtime() && !exited) {      // where its TEB is
      IProcessRuntime::RemoteOp op;
      op.kind = IProcessRuntime::RemoteOp::ProcessInfo;
      if (p.runtime()->remote_operation(process_of_thread_id(owner), op) == kSuccess) for (uint32_t i = 0; i < 8; ++i) info[8 + i] = uint8_t(op.argument >> (8 * i));
    }
    const uint32_t status_value = exited ? code : kStillActive;
    for (uint32_t i = 0; i < 4; ++i) info[i] = uint8_t(status_value >> (8 * i));
    for (uint32_t i = 0; i < 8; ++i) { info[16 + i] = uint8_t(process_of_thread_id(owner) >> (8 * i)); info[24 + i] = uint8_t(owner >> (8 * i)); }
    if (returned != 0 && !p.write_user_u32(returned, 48)) return kAccessViolation;
    return p.write_user(r.args[2], ConstByteView(info, 48)) ? kSuccess : kAccessViolation;
  }
  {      // THREAD_QUERY_INFORMATION, or for the few classes of limited information THREAD_QUERY_LIMITED_INFORMATION will do
    const uint32_t wanted_class = uint32_t(r.args[1]);
    const bool limited_ok = wanted_class == 0 || wanted_class == 1 || wanted_class == 12 || wanted_class == 14 || wanted_class == 38;
    if (thread_handle_lacks(p, r.args[0], limited_ok ? (0x40 | 0x800) : 0x40)) return 0xC0000022u;
  }
  Process::ThreadRecord* record = thread_of(p, r.args[0]);
  if (!record) return kInvalidHandle;
  const uint32_t info_class = uint32_t(r.args[1]), length = uint32_t(r.args[3]);
  if (info_class == 38) {      // ThreadNameInformation: a UNICODE_STRING that points into the buffer, right after itself, and the characters
    const uint32_t needed = 16 + record->description_bytes;
    if (returned != 0 && !p.write_user_u32(returned, needed)) return kAccessViolation;
    if (length < needed) return 0xC0000023u;      // STATUS_BUFFER_TOO_SMALL
    uint8_t head[16] = {};
    for (uint32_t i = 0; i < 2; ++i) { head[i] = uint8_t(record->description_bytes >> (8 * i)); head[2 + i] = uint8_t(record->description_bytes >> (8 * i)); }
    for (uint32_t i = 0; i < 8; ++i) head[8 + i] = uint8_t((r.args[2] + 16) >> (8 * i));
    if (!p.write_user(r.args[2], ConstByteView(head, 16))) return kAccessViolation;
    if (record->description_bytes != 0 && !p.write_user(r.args[2] + 16, ConstByteView(reinterpret_cast<const uint8_t*>(record->description), record->description_bytes))) return kAccessViolation;
    return kSuccess;
  }
  uint8_t out[48] = {};
  auto put = [&](uint32_t at, uint64_t v, uint32_t size) { for (uint32_t i = 0; i < size; ++i) out[at + i] = uint8_t(v >> (8 * i)); };
  uint32_t size = 0;
  switch (info_class) {
    case 0: {      // THREAD_BASIC_INFORMATION
      IProcessRuntime* runtime = p.runtime();
      put(0, record->finished ? record->exit_code : kStillActive, 4);      // ExitStatus
      put(8, record->teb, 8);                                               // TebBaseAddress
      put(16, p.id(), 8);                                                   // ClientId.UniqueProcess
      put(24, record->id, 8);                                               // ClientId.UniqueThread
      put(32, runtime ? runtime->affinity(record->id) : 1, 8);              // AffinityMask
      put(40, uint32_t(record->current_priority != 0 ? record->current_priority : thread_priority_level(p, record->priority)), 4);      // Priority (absolute)
      put(44, uint32_t(record->priority), 4);                               // BasePriority (relative to the class)
      size = 48;
      break;
    }
    case 1: {      // KERNEL_USER_TIMES
      uint64_t used = 0;
      if (p.runtime()) p.runtime()->cpu_time(record->id, &used);
      put(24, used, 8);      // UserTime (the time is not split into kernel and user)
      size = 32;
      break;
    }
    case 9: put(0, record->start_address, 8); size = 8; break;      // ThreadQuerySetWin32StartAddress
    case 12: put(0, p.live_threads() <= 1 ? 1 : 0, 4); size = 4; break;      // ThreadAmILastThread
    case 17: put(0, record->hidden_from_debugger ? 1 : 0, 1); size = 1; break;      // ThreadHideFromDebugger
    case 20: put(0, record->finished ? 1 : 0, 4); size = 4; break;      // ThreadIsTerminated
    case 33: put(2, record->ideal_processor, 1); size = 4; break;      // ThreadIdealProcessorEx: PROCESSOR_NUMBER { Group 0, Number, Reserved }
    case 35: put(0, uint32_t(record->suspend_count), 4); size = 4; break;      // ThreadSuspendCount
    default: return kInvalidInfoClass;
  }
  if (returned != 0 && !put32(p, returned, size)) return kAccessViolation;
  if (length < size) return kInfoLengthMismatch;
  return p.write_user(r.args[2], ConstByteView(out, size)) ? kSuccess : kAccessViolation;
}

// NtSetInformationThread(Thread, Class, Buffer, Length): priority (2, 3: the value is kept for the program to read back), affinity (4), ideal processor (13, which
// only has to name a core that exists), and hiding from a debugger (17: nothing to hide from).
uint32_t nt_set_information_thread(Process& p, const SyscallRequest& r) {
  if (uint32_t(r.args[1]) == kThreadWow64Context) return wow64_context_information(p, r.args[0], r.args[2], uint32_t(r.args[3]), true);
  if (uint32_t(r.args[1]) == 7) {      // ThreadEnableAlignmentFaultFixup: a BOOLEAN, checked before the handle
    if (uint32_t(r.args[3]) != 1) [[unlikely]] return kInfoLengthMismatch;
    uint8_t enable = 0;
    if (r.args[2] == 0 || !p.read_user(r.args[2], ByteView(&enable, 1))) [[unlikely]] return kAccessViolation;
  }
  if (thread_handle_lacks(p, r.args[0], uint32_t(r.args[1]) == 38 ? (0x20 | 0x400) : 0x20)) return 0xC0000022u;      // THREAD_SET_INFORMATION (THREAD_SET_LIMITED_INFORMATION is enough to name a thread)
  const uint32_t info_class = uint32_t(r.args[1]), length = uint32_t(r.args[3]);
  if (info_class == 5) {      // ThreadImpersonationToken: the thread impersonates the token (0: it stops); any thread, another program's too (the token service finds it)
    // (a HANDLE: four bytes from a 32-bit program, which a handle value always fits in)
    const bool caller32 = p.arch() == UserArch::X86_32;
    if (length != (caller32 ? 4u : 8u)) [[unlikely]] return kInfoLengthMismatch;
    uint64_t token = 0;
    if (caller32) {
      uint8_t narrow[4] = {};
      if (r.args[2] == 0 || !p.read_user(r.args[2], ByteView(narrow, 4))) [[unlikely]] return kAccessViolation;
      token = uint64_t{narrow[0]} | uint64_t{narrow[1]} << 8 | uint64_t{narrow[2]} << 16 | uint64_t{narrow[3]} << 24;
    } else if (!p.read_user_u64(r.args[2], &token)) [[unlikely]] {
      return kAccessViolation;
    }
    SyscallRequest forward;
    forward.args[0] = 5 /* TCOS_TOKEN_SET_THREAD */;
    forward.args[1] = r.args[0];
    forward.args[2] = token;
    forward.user_stack = r.user_stack;
    return nt_tcos_token(p, forward);
  }
  uint64_t remote_id = 0;
  if (remote_thread_handle(p, r.args[0], &remote_id)) return kSuccess;      // (the scheduling of another program's thread is that program's own: accepted, not applied)
  Process::ThreadRecord* record = thread_of(p, r.args[0]);
  if (!record) [[unlikely]] return not_a_thread_status(p, r.args[0]);
  uint8_t in[16] = {};
  if (info_class == 38) {      // ThreadNameInformation: the name is what the UNICODE_STRING in the buffer points to
    if (length != 16) return kInfoLengthMismatch;
    uint8_t head[16];
    if (r.args[2] == 0 || !p.read_user(r.args[2], ByteView(head, 16))) return kAccessViolation;
    uint32_t bytes = uint32_t(head[0]) | uint32_t(head[1]) << 8;
    uint64_t at = 0;
    for (uint32_t i = 0; i < 8; ++i) at |= uint64_t{head[8 + i]} << (8 * i);
    bytes &= ~1u;
    if (bytes > Process::ThreadRecord::kMaxDescriptionChars * 2) return kInvalidParameter;
    uint16_t text[Process::ThreadRecord::kMaxDescriptionChars] = {};
    if (bytes != 0 && (at == 0 || !p.read_user(at, ByteView(reinterpret_cast<uint8_t*>(text), bytes)))) return kAccessViolation;
    for (uint32_t i = 0; i < Process::ThreadRecord::kMaxDescriptionChars; ++i) record->description[i] = text[i];
    record->description_bytes = bytes;
    return kSuccess;
  }
  auto need = [&](uint32_t bytes) -> uint32_t {
    if (length != bytes) return kInfoLengthMismatch;
    return p.read_user(r.args[2], ByteView(in, bytes)) ? kSuccess : kAccessViolation;
  };
  switch (info_class) {
    case 2: {      // ThreadPriority: the absolute level (1 .. 31) the thread runs at, until its base or its process's class is set again
      const uint32_t status = need(4);
      if (status != kSuccess) [[unlikely]] return status;
      const int32_t value = int32_t(in[0] | (uint32_t{in[1]} << 8) | (uint32_t{in[2]} << 16) | (uint32_t{in[3]} << 24));
      if (value < 1 || value > 31) [[unlikely]] return kInvalidParameter;
      if (value >= 16 && p.priority_class != 0x100) [[unlikely]] return 0xC0000061u;      // STATUS_PRIVILEGE_NOT_HELD: the realtime band, outside a realtime process (SeIncreaseBasePriorityPrivilege)
      record->current_priority = value;
      if (p.runtime()) p.runtime()->set_priority(record->id, value);
      return kSuccess;
    }
    case 3: {      // ThreadBasePriority: relative to the process's class (THREAD_PRIORITY_IDLE -15 .. THREAD_PRIORITY_TIME_CRITICAL 15)
      const uint32_t status = need(4);
      if (status != kSuccess) [[unlikely]] return status;
      const int32_t value = int32_t(in[0] | (uint32_t{in[1]} << 8) | (uint32_t{in[2]} << 16) | (uint32_t{in[3]} << 24));
      if (value < -16 || value > 16) [[unlikely]] return kInvalidParameter;
      record->priority = value;
      record->current_priority = 0;
      if (p.runtime()) p.runtime()->set_priority(record->id, thread_priority_level(p, value));
      return kSuccess;
    }
    case 4: {      // ThreadAffinityMask
      const uint32_t status = need(8);
      if (status != kSuccess) [[unlikely]] return status;
      uint64_t mask = 0;
      for (uint32_t i = 0; i < 8; ++i) mask |= uint64_t{in[i]} << (8 * i);
      if (mask == 0) [[unlikely]] return kInvalidParameter;
      if (mask == ~uint64_t{0}) mask = 0;      // "all processors": the thread follows the process's mask
      return p.runtime() && p.runtime()->set_affinity(record->id, mask) ? kSuccess : kInvalidParameter;
    }
    case 13: {     // ThreadIdealProcessor: the status is the previous ideal processor; MAXIMUM_PROCESSORS (64) only asks for it
      const uint32_t status = need(4);
      if (status != kSuccess) [[unlikely]] return status;
      const uint32_t core = in[0] | (uint32_t{in[1]} << 8) | (uint32_t{in[2]} << 16) | (uint32_t{in[3]} << 24);
      const uint32_t previous = record->ideal_processor;
      if (core == 64) return previous;
      if (!p.runtime() || core >= p.runtime()->processor_count()) [[unlikely]] return kInvalidParameter;
      record->ideal_processor = core;
      return previous;
    }
    case 7:        // ThreadEnableAlignmentFaultFixup (length and buffer checked above): the x86 cores this runs on carry out a misaligned access in hardware
      return kSuccess;      // (the alignment-check flag is never set for a program, so fixing up is what always happens)
    case 9: {      // ThreadQuerySetWin32StartAddress: what NtQueryInformationThread reports from now on
      const uint32_t status = need(8);
      if (status != kSuccess) [[unlikely]] return status;
      uint64_t start = 0;
      for (uint32_t i = 0; i < 8; ++i) start |= uint64_t{in[i]} << (8 * i);
      record->start_address = start;
      return kSuccess;
    }
    case 30: {     // ThreadGroupInformation: a GROUP_AFFINITY
      const uint32_t status = need(16);
      if (status != kSuccess) [[unlikely]] return status;
      uint64_t mask = 0;
      for (uint32_t i = 0; i < 8; ++i) mask |= uint64_t{in[i]} << (8 * i);
      if (in[8] != 0 || in[9] != 0) return kInvalidParameter;
      if (p.runtime() && (mask & ~p.runtime()->affinity(0))) p.runtime()->set_affinity(~uint64_t{0}, ~uint64_t{0});      // (a mask the process was not allowed: the process's own goes back to every processor)
      return p.runtime() && p.runtime()->set_affinity(record->id, mask) ? kSuccess : kInvalidParameter;
    }
    case 10: {     // ThreadZeroTlsCell: TLS slot `index` (a ULONG) becomes 0 in every thread of the process (TlsFree), the 64 of the TEB or the 1024 expansion slots
      const uint32_t status = need(4);
      if (status != kSuccess) [[unlikely]] return status;
      const uint32_t index = in[0] | (uint32_t{in[1]} << 8) | (uint32_t{in[2]} << 16) | (uint32_t{in[3]} << 24);
      constexpr uint32_t kTlsSlots = 64, kTlsExpansionSlots = 1024;
      if (index >= kTlsSlots + kTlsExpansionSlots) [[unlikely]] return kInvalidParameter;
      // (a 32-bit program's slots are those of the 32-bit TEB, 0x2000 after the 64-bit one: 4-byte slots at 0xE10, the expansion pointer at 0xF94)
      const bool wow64 = p.arch() == UserArch::X86_32;
      const uint64_t teb_offset = wow64 ? 0x2000 : 0, slots = wow64 ? 0xE10 : 0x1480, expansion = wow64 ? 0xF94 : 0x1780, slot_bytes = wow64 ? 4 : 8;
      const uint8_t zero[8] = {};
      for (uint32_t i = 0; i < Process::kMaxThreads; ++i) {
        const Process::ThreadRecord* t = p.thread_at(i);
        if (!t || !t->used || t->finished || t->teb == 0) continue;
        const uint64_t teb = t->teb + teb_offset;
        uint64_t at = 0;
        if (index < kTlsSlots) {
          at = teb + slots + uint64_t{index} * slot_bytes;
        } else {
          uint64_t table = 0;
          if (wow64) {
            uint8_t raw[4];
            if (!p.read_user(teb + expansion, ByteView(raw, 4))) continue;
            table = raw[0] | (uint64_t{raw[1]} << 8) | (uint64_t{raw[2]} << 16) | (uint64_t{raw[3]} << 24);
          } else if (!p.read_user_u64(teb + expansion, &table)) {
            continue;
          }
          if (table == 0) continue;      // (that thread never had expansion slots)
          at = table + uint64_t{index - kTlsSlots} * slot_bytes;
        }
        (void)p.write_user(at, ConstByteView(zero, slot_bytes));      // (a thread whose expansion table the program freed has no slot to clear)
      }
      return kSuccess;
    }
    case 17: if (length != 0) return kInfoLengthMismatch; record->hidden_from_debugger = true; return kSuccess;
    case 0x80:     // this OS's own class: the thread's stack stays when the thread ends (the thread became a fiber, which another one may switch to after that)
      if (length != 0) return kInfoLengthMismatch;
      record->keep_stack = true;
      return kSuccess;
    default: return kInvalidInfoClass;
  }
}

}  // namespace process::windowsabi
