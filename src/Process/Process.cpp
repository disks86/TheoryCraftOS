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
#include "Process/Process.hpp"
#include "Process/LinuxIpc.hpp"
#include "Process/LinuxProcess.hpp"
#include "Process/WindowsMailslots.hpp"
#include "Process/WindowsRegistry.hpp"
#include "Process/WindowsPipes.hpp"
#include "Process/WindowsSockets.hpp"
#include "Process/Objects.hpp"
#include "Process/WindowsDebug.hpp"
#include "Process/WindowsTokens.hpp"
#include "Process/WindowsMemory.hpp"
#include "Process/UnixSockets.hpp"

namespace process {

extern void (*g_win32k_process_exited)(uint64_t pid);      // (WindowsSyscalls.cpp; set by win32k::install())

void (*g_process_log)(const char* text) = nullptr;
void process_log(StringView text) {
  if (!g_process_log) return;
  char line[1024];
  uint64_t n = 0;
  for (; n < text.size() && n + 2 < sizeof(line); ++n) line[n] = text[n];
  line[n++] = '\n';
  line[n] = 0;
  g_process_log(line);
}

namespace {
constexpr uint64_t kChunk = 1024;
constexpr uint64_t kUnknownLinux = ~uint64_t{37};      // -ENOSYS
constexpr uint64_t kUnknownWindows = 0xC000001Cu;      // STATUS_INVALID_SYSTEM_SERVICE
}  // namespace

Process::Process(uint64_t id, const ProcessBinding& binding, IUserMemory& memory, IProcessHost& host)
    : id_(id), binding_(binding), memory_(memory), host_(host), files_(binding.abi == SyscallAbi::Windows ? PathStyle::Windows : PathStyle::Posix) {
  linux_.threads[0].tid = id;      // (the first thread of a Linux process has the process's id)
  linux_.threads[0].used = true;
  if (binding.abi == SyscallAbi::Windows) thread_counter_ = 1;      // (counter 1 is the main thread's: windows_main_thread_id)
}

uint64_t allocate_process_id(bool (*in_use)(uint64_t id)) {
  // Ids start above the small numbers fixed programs and tests use, and step by 4 to kProcessIdLimit, then wrap.
  constexpr uint64_t kFirst = 0x400, kStep = 4, kCount = (kProcessIdLimit - kFirst) / kStep;
  static uint64_t next = 0;
  for (uint64_t tries = 0; tries < kCount; ++tries) {
    const uint64_t n = __atomic_fetch_add(&next, 1, __ATOMIC_RELAXED);
    const uint64_t id = kFirst + (n % kCount) * kStep;
    if (!in_use || !in_use(id)) return id;
  }
  return 0;
}

uint64_t Process::syscall(const SyscallRequest& request) {
  if (!binding_.interface || exited()) return binding_.abi == SyscallAbi::Windows ? kUnknownWindows : kUnknownLinux;
  return binding_.interface->dispatch(*this, request);
}

namespace {
bool is_object_kind(DescriptorKind k) { return k == DescriptorKind::Event || k == DescriptorKind::Mutex || k == DescriptorKind::Semaphore || k == DescriptorKind::Process || k == DescriptorKind::Timer || k == DescriptorKind::Section || k == DescriptorKind::Job || k == DescriptorKind::ChangeNotification || k == DescriptorKind::DebugObject || k == DescriptorKind::Token || k == DescriptorKind::KeyedEvent || k == DescriptorKind::IoCompletion || k == DescriptorKind::Reserve || k == DescriptorKind::ObjectDirectory || k == DescriptorKind::SymbolicLink || k == DescriptorKind::Port || k == DescriptorKind::DxgSharedResource || k == DescriptorKind::DxgSharedSync; }
}  // namespace

Process::~Process() {
  for (ThreadRecord& t : threads_) {      // (the count of threads with a special APC queued is of every program)
    t.apc_count = 0;
    note_special_apcs(t);
  }
  // Its open files are closed as a program would close them: the locks and the share of a file that belong to an open file go with it (they are kept by the open
  // file's address, which the next one made may get), and a file marked delete-on-close is removed.
  for (uint64_t slot = 0; slot < kMaxDescriptors; ++slot)
    if (files_.kind(slot) == DescriptorKind::File || files_.kind(slot) == DescriptorKind::Directory) files_.close(slot);
  if (binding_.abi == SyscallAbi::Linux) linuxabi::ipc_process_gone(id_);      // (what its semaphore operations with SEM_UNDO came to is taken back)
  if (ObjectManager* objects = system_objects()) {
    if (binding_.abi == SyscallAbi::Linux) objects->unlock_all(&linux_state_);      // (the record locks fcntl() gave the process)
    for (uint64_t slot = 0; slot < kMaxDescriptors; ++slot) {
      if (is_object_kind(files_.kind(slot))) objects->release(uint32_t(files_.token(slot)));
      else if (files_.kind(slot) == DescriptorKind::Pipe) windowsabi::pipe_token_release(files_.token(slot));
      else if (files_.kind(slot) == DescriptorKind::Socket) windowsabi::socket_token_release(files_.token(slot));
      else if (files_.kind(slot) == DescriptorKind::UnixSocket) descriptor_token_release(DescriptorKind::UnixSocket, files_.token(slot));
      else if (files_.kind(slot) == DescriptorKind::Mailslot) windowsabi::mailslot_token_release(files_.token(slot));
      else if (files_.kind(slot) == DescriptorKind::Key) windowsabi::key_token_release(files_.token(slot));
    }
  } else {      // (no object manager: the sockets, which need none, are still let go)
    for (uint64_t slot = 0; slot < kMaxDescriptors; ++slot)
      if (files_.kind(slot) == DescriptorKind::Socket || files_.kind(slot) == DescriptorKind::UnixSocket) descriptor_token_release(files_.kind(slot), files_.token(slot));
  }
}

bool Process::close_descriptor(uint64_t slot) {
  const DescriptorKind kind = files_.kind(slot);
  const uint64_t token = files_.token(slot);
  if (!files_.close(slot)) return false;
  if (is_object_kind(kind)) if (ObjectManager* objects = system_objects()) objects->release(uint32_t(token));
  if (kind == DescriptorKind::DebugObject) windowsabi::debug_drain_kills(runtime_);
  if (kind == DescriptorKind::Pipe) { windowsabi::pipe_handle_closed(*this, token); windowsabi::pipe_token_release(token); }
  if (kind == DescriptorKind::Socket) windowsabi::socket_token_release(token);
  if (kind == DescriptorKind::UnixSocket) descriptor_token_release(kind, token);
  if (kind == DescriptorKind::Mailslot) windowsabi::mailslot_token_release(token);
  if (kind == DescriptorKind::Key) { windowsabi::key_handle_closed(*this, (slot + 1) * 4); windowsabi::key_token_release(token); }
  return true;
}

void descriptor_token_add(DescriptorKind kind, uint64_t token) {
  if (kind == DescriptorKind::UnixSocket) { if (UnixSocketManager* sockets = system_unix_sockets()) sockets->add_ref(uint32_t(token)); return; }
  if (kind == DescriptorKind::Socket) { windowsabi::socket_token_add(token); return; }      // (the network's sockets need no object manager)
  ObjectManager* objects = system_objects();
  if (!objects) return;
  if (kind == DescriptorKind::Pipe) windowsabi::pipe_token_add(token);
  else if (kind == DescriptorKind::Socket) windowsabi::socket_token_add(token);
  else if (kind == DescriptorKind::Mailslot) windowsabi::mailslot_token_add(token);
  else if (kind == DescriptorKind::Key) windowsabi::key_token_add(token);
  else if (is_object_kind(kind) && kind != DescriptorKind::Token) objects->add_ref(uint32_t(token));      // (an inherited token handle never took a use: kept as it was)
}

void descriptor_token_release(DescriptorKind kind, uint64_t token) {
  if (kind == DescriptorKind::UnixSocket) { if (UnixSocketManager* sockets = system_unix_sockets()) sockets->release(uint32_t(token)); return; }
  if (kind == DescriptorKind::Socket) { windowsabi::socket_token_release(token); return; }
  ObjectManager* objects = system_objects();
  if (!objects) return;
  if (kind == DescriptorKind::Pipe) windowsabi::pipe_token_release(token);
  else if (kind == DescriptorKind::Socket) windowsabi::socket_token_release(token);
  else if (kind == DescriptorKind::Mailslot) windowsabi::mailslot_token_release(token);
  else if (kind == DescriptorKind::Key) windowsabi::key_token_release(token);
  else if (is_object_kind(kind)) objects->release(uint32_t(token));
}

void Process::release_handles() {
  for (uint64_t slot = 0; slot < kMaxDescriptors; ++slot) if (files_.kind(slot) != DescriptorKind::Closed) close_descriptor(slot);
}

void Process::terminate(uint32_t code) {
  if (exited()) return;
  exit_code_ = code;
  __atomic_store_n(&exited_, true, __ATOMIC_RELEASE);
  host_.wake_blocked();
  if (runtime_) runtime_->notify();
  windowsabi::debug_process_exited(id_, code);
  windowsabi::token_process_exited(id_);
  if (g_win32k_process_exited) g_win32k_process_exited(id_);      // (its windows, device contexts and other win32k objects go)
  // (a Linux process: its semaphore operations made with SEM_UNDO are taken back now, before whoever waits for it hears that it ended)
  if (binding_.abi == SyscallAbi::Linux) linuxabi::ipc_process_gone(id_);
  if (ObjectManager* objects = system_objects()) {      // what it owned is abandoned; whoever waits for it or for them looks again
    objects->abandon_process(id_);
    objects->pipe_owner_gone(id_);      // (what its threads wait for on a pipe is cancelled)
    objects->process_exited(id_, code);
    objects->notify();
  }
}

void Process::post_linux_signal(uint32_t signal) {
  if (binding_.abi != SyscallAbi::Linux || signal == 0 || signal > LinuxProcessState::kSignals || exited()) return;
  __atomic_or_fetch(&posted_signals_, uint64_t{1} << (signal - 1), __ATOMIC_ACQ_REL);
  // Whatever a thread of the process waits in looks again: its own waits, the system's objects, the sockets. (A read of the console is not cut short: the host's
  // way of ending one means "the program is going away".)
  if (IProcessRuntime* runtime = runtime_) runtime->notify();
  if (ObjectManager* objects = system_objects()) objects->notify();
  if (UnixSocketManager* sockets = system_unix_sockets()) {
    sockets->sync().lock();
    sockets->sync().notify_all();
    sockets->sync().unlock();
  }
}

bool Process::signal_interrupts() { return binding_.abi == SyscallAbi::Linux && linuxabi::signal_interrupts(*this); }

uint64_t Process::wait_slice(uint64_t wanted_ns) {
  if (binding_.abi != SyscallAbi::Linux) return wanted_ns;
  constexpr uint64_t kLongest = 50000000u, kShortest = 1000000u;      // 50 ms; a timer that is due is not waited for in less than 1 ms steps
  // (without a runtime the process has one thread and nobody else can reach it: only its own timers can end a wait early)
  uint64_t slice = !runtime_ || wanted_ns < kLongest ? wanted_ns : kLongest;
  const uint64_t now = host_.monotonic_ns();
  for (const LinuxProcessState::IntervalTimer& timer : linux_state_.timers) {
    if (timer.deadline_ns == 0) continue;
    const uint64_t left = timer.deadline_ns > now ? timer.deadline_ns - now : 0;
    if (left < slice) slice = left < kShortest ? (wanted_ns < kShortest ? wanted_ns : kShortest) : left;
  }
  for (const LinuxProcessState::PosixTimer& timer : linux_state_.posix_timers) {
    if (!timer.used || timer.deadline_ns == 0) continue;
    const uint64_t left = timer.deadline_ns > now ? timer.deadline_ns - now : 0;
    if (left < slice) slice = left < kShortest ? (wanted_ns < kShortest ? wanted_ns : kShortest) : left;
  }
  return slice;
}

void Process::note_view_file(uint64_t base, StringView path) {
  if (path.empty() || path.size() > sizeof(ViewFile::path)) return;
  ViewFile* slot = nullptr;
  for (ViewFile& v : view_files_) if (v.base == base) slot = &v;
  if (!slot) { slot = &view_files_[view_file_next_]; view_file_next_ = (view_file_next_ + 1) % 32; }
  slot->base = base;
  slot->size = uint32_t(path.size());
  for (uint32_t i = 0; i < slot->size; ++i) slot->path[i] = path[i];
}

bool Process::view_file_name(uint64_t base, char (&out)[40]) const {
  for (const ViewFile& v : view_files_) {
    if (v.base != base || base == 0 || v.size == 0) continue;
    uint32_t start = 0;
    for (uint32_t i = 0; i < v.size; ++i) if (v.path[i] == '/' || v.path[i] == '\\') start = i + 1;
    uint32_t n = 0;
    for (uint32_t i = start; i < v.size && n < 39; ++i) { const char c = v.path[i]; out[n++] = c >= 'A' && c <= 'Z' ? char(c + 32) : c; }
    out[n] = 0;
    return n != 0;
  }
  return false;
}

bool Process::view_file_path(uint64_t base, String* out) const {
  for (const ViewFile& v : view_files_) {
    if (v.base != base || base == 0 || v.size == 0) continue;
    return out->assign(StringView(v.path, v.size));
  }
  return false;
}

void Process::register_main_thread(uint64_t id, uint64_t teb) {
  ThreadRecord* t = add_thread(id);
  if (!t) return;
  t->started = true;
  t->teb = teb;
  for (uint32_t i = 0; i < 8; ++i) t->start_address |= uint64_t{image_information_[i]} << (8 * i);      // the image's entry point (SECTION_IMAGE_INFORMATION.TransferAddress), what Windows reports as its Win32 start address
}

Process::ThreadRecord* Process::find_thread(uint64_t id) {
  for (ThreadRecord& t : threads_) if (t.used && t.id == id) return &t;
  return nullptr;
}

Process::ThreadRecord* Process::add_thread(uint64_t id) {
  for (int pass = 0; pass < 2; ++pass) {
    if (pass == 1) {
      // The table is full: a thread that has ended and that no handle refers to any more is forgotten (the main thread's record stays).
      for (ThreadRecord& t : threads_) {
        if (!t.used || !t.finished || t.id == main_thread_id()) continue;
        bool referenced = false;
        for (uint64_t slot = 0; slot < kMaxDescriptors && !referenced; ++slot) referenced = files_.kind(slot) == DescriptorKind::Thread && files_.token(slot) == t.id;
        if (!referenced) t.used = false;
      }
    }
    for (ThreadRecord& t : threads_) {
      if (t.used) continue;
      t.apc_count = 0;
      note_special_apcs(t);      // (a thread that ended with a special APC still queued)
      t = ThreadRecord();
      t.used = true;
      t.id = id;
      return &t;
    }
  }
  return nullptr;
}

uint32_t Process::thread_snapshot(uint64_t* ids, uint64_t* starts, int32_t* priorities, uint32_t capacity) const {
  uint32_t n = 0;
  for (const ThreadRecord& t : threads_) {
    if (!t.used || t.finished || n >= capacity) continue;
    ids[n] = t.id; starts[n] = t.start_address; priorities[n] = t.priority;
    ++n;
  }
  return n;
}

uint32_t Process::live_threads() const {
  uint32_t n = 0;
  for (const ThreadRecord& t : threads_) if (t.used && !t.finished) ++n;
  return n;
}

namespace {
// Gives the process lock back for the length of a blocking host call.
class Unlocked {
 public:
  explicit Unlocked(IProcessRuntime* runtime) : runtime_(runtime) { if (runtime_) runtime_->unlock(); }
  ~Unlocked() { if (runtime_) runtime_->lock(); }
  Unlocked(const Unlocked&) = delete;
  Unlocked& operator=(const Unlocked&) = delete;

 private:
  IProcessRuntime* runtime_;
};
}  // namespace

void Process::block_sleep(uint64_t ns) {
  if (!runtime_) {
    host_.sleep_ns(ns);
    return;
  }
  // With threads the sleep is a wait that the process ending (or a kill) cuts short; other changes in the process wake it too, so it keeps track of its deadline.
  const uint64_t now = host_.monotonic_ns();
  const uint64_t end = ns > ~uint64_t{0} - now ? ~uint64_t{0} : now + ns;
  while (!runtime_->interrupted() && !exited()) {
    const uint64_t t = host_.monotonic_ns();
    if (t >= end) break;
    runtime_->wait(end == ~uint64_t{0} ? ~uint64_t{0} : end - t);
  }
}

void Process::block_yield() {
  Unlocked u(runtime_);
  host_.yield();
}

bool Process::block_read_console(ByteView out, uint64_t* got) {
  Unlocked u(runtime_);
  return host_.read_console(out, got);
}


bool Process::read_user_u64(uint64_t address, uint64_t* out) {
  uint8_t raw[8];
  if (!read_user(address, ByteView(raw, 8))) [[unlikely]] return false;
  uint64_t value = 0;
  for (uint32_t i = 0; i < 8; ++i) value |= uint64_t{raw[i]} << (8 * i);
  *out = value;
  return true;
}

bool Process::read_user(uint64_t address, ByteView out) {
  if (memory_.read(address, out)) return true;
  return windowsabi::grow_own_stack(*this, address, out.size()) && memory_.read(address, out);
}

bool Process::write_user(uint64_t address, ConstByteView data) {
  if (memory_.write(address, data)) return true;
  return windowsabi::grow_own_stack(*this, address, data.size()) && memory_.write(address, data);
}

bool Process::user_writable(uint64_t address, uint64_t size) {
  if (memory_.writable(address, size)) return true;
  return windowsabi::grow_own_stack(*this, address, size) && memory_.writable(address, size);
}

bool Process::write_user_u64(uint64_t address, uint64_t value) {
  uint8_t raw[8];
  for (uint32_t i = 0; i < 8; ++i) raw[i] = uint8_t(value >> (8 * i));
  return write_user(address, ConstByteView(raw, 8));
}

bool Process::write_user_u32(uint64_t address, uint32_t value) {
  uint8_t raw[4];
  for (uint32_t i = 0; i < 4; ++i) raw[i] = uint8_t(value >> (8 * i));
  return write_user(address, ConstByteView(raw, 4));
}

uint64_t copy_user_to_console(Process& process, uint32_t stream, uint64_t address, uint64_t count, bool* faulted) {
  *faulted = false;
  uint8_t buffer[kChunk];
  uint64_t done = 0;
  while (done < count) {
    const uint64_t n = count - done < kChunk ? count - done : kChunk;
    if (address > ~uint64_t{0} - done - n + 1) { *faulted = true; break; }      // the range would wrap past the end of the address space
    uint64_t ok = n;
    if (!process.read_user(address + done, ByteView(buffer, n))) {
      // The piece runs into unmapped memory: send the bytes before the hole, as a real kernel does, and report the fault.
      *faulted = true;
      ok = 0;
      while (ok < n && process.read_user(address + done + ok, ByteView(buffer + ok, 1))) ++ok;
    }
    if (ok && !process.host().write_console(stream, ConstByteView(buffer, ok))) { *faulted = false; break; }
    done += ok;
    if (*faulted) break;
  }
  return done;
}

uint64_t copy_console_to_user(Process& process, uint64_t address, uint64_t count, bool* faulted) {
  *faulted = false;
  uint8_t buffer[kChunk];
  const uint64_t n = count < kChunk ? count : kChunk;      // one read: a terminal read returns what is there, not what was asked for
  if (n == 0) return 0;
  uint64_t got = 0;
  if (!process.block_read_console(ByteView(buffer, n), &got) || got > n) return 0;
  if (!process.write_user(address, ConstByteView(buffer, got))) { *faulted = true; return 0; }
  return got;
}

}  // namespace process
