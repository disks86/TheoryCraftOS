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
#pragma once
#include <stdint.h>
#include "Process/CommonDialog.hpp"
#include "Process/LinuxState.hpp"
#include "Process/ProcessFiles.hpp"
#include "Process/StartupSpec.hpp"
#include "Process/Syscall.hpp"
#include "Utility/ArrayView.hpp"

namespace process {

class AddressSpace;
struct X86Context;

// Process and thread ids. As on Windows, every id is a multiple of 4 (Windows ignores the low two bits of a client id: NtOpenProcess(pid | 3) opens pid).
// A process id is below kProcessIdLimit; a thread id is (counter << kThreadIdShift) | process id, so the low 20 bits of a thread id name its process and a thread
// id is never a process id. A Windows program's main thread is counter 1 (Windows never gives a thread the id of a process); a Linux program's main thread has the
// process's own id (getpid() == gettid() there), and its other threads count from 1.
inline constexpr uint32_t kThreadIdShift = 20;
inline constexpr uint64_t kProcessIdLimit = uint64_t{1} << kThreadIdShift;
inline constexpr uint64_t kClientIdIgnoredBits = 3;
constexpr uint64_t windows_main_thread_id(uint64_t pid) { return (uint64_t{1} << kThreadIdShift) | pid; }
constexpr uint64_t process_of_thread_id(uint64_t tid) { return tid & (kProcessIdLimit - 1); }
constexpr bool is_thread_id(uint64_t id) { return id >= kProcessIdLimit; }
// A fresh process id: a multiple of 4 below kProcessIdLimit, one after the other (wrapping), shared by every kind of program so two runtimes never hand out the same
// one at the same time. `in_use` (may be null) says an id still names a process; such an id is passed over. 0 if every id is taken.
uint64_t allocate_process_id(bool (*in_use)(uint64_t id) = nullptr);

// The static thread-local data of one module (its TLS directory): the initial bytes, and the zero fill after them. Each thread gets its own copy of every module's.
struct TlsTemplate {
  uint64_t address = 0, bytes = 0, zero_fill = 0;
};
constexpr uint32_t kMaxTlsModules = 16;

// The program's address space, as the kernel reaches it from a system call. A read or write fails (false) when any byte of the range is not mapped
// for the program (or not writable): a bad pointer from user mode must never fault the kernel.
class IUserMemory {
 public:
  virtual bool read(uint64_t address, ByteView out) = 0;
  virtual bool write(uint64_t address, ConstByteView data) = 0;
  // Whether a write of that many bytes would succeed, without changing any: a call that takes data from somewhere looks before it does. (A fake memory that does not say
  // is taken to be writable: the write itself still checks.)
  [[nodiscard]] virtual bool writable(uint64_t address, uint64_t size) { (void)address; (void)size; return true; }
  // An atomic compare-and-exchange of the aligned 32-bit word at `address` (what the program's threads change with their own atomic instructions meanwhile:
  // a futex word). *observed: the value it had. False if the word cannot be written. This default reads then writes: atomic only while no other thread of
  // the program runs (one CPU, or a fake memory in a test); memory other threads really share (AddressSpace) overrides it.
  virtual bool compare_exchange32(uint64_t address, uint32_t expected, uint32_t desired, uint32_t* observed) {
    if (address & 3) return false;
    uint8_t b[4];
    if (!read(address, ByteView(b, 4))) return false;
    *observed = uint32_t{b[0]} | uint32_t{b[1]} << 8 | uint32_t{b[2]} << 16 | uint32_t{b[3]} << 24;
    if (*observed != expected) return true;
    const uint8_t d[4] = {uint8_t(desired), uint8_t(desired >> 8), uint8_t(desired >> 16), uint8_t(desired >> 24)};
    return write(address, ConstByteView(d, 4));
  }

 protected:
  IUserMemory() = default;
  ~IUserMemory() = default;
};

// Where a new thread of the program starts. The thread has its own stack and thread pointer (the TEB, for Windows); everything else is the process's.
struct ThreadStart {
  uint64_t entry = 0;                     // the first instruction
  uint64_t argument = 0, argument2 = 0;   // the first two argument registers (RCX, RDX)
  uint64_t stack_pointer = 0;
  uint64_t fs_base = 0, gs_base = 0;
  uint64_t id = 0;
};

// One library that LoadLibrary brought into the process.
struct LoadedModule {
  uint64_t base = 0, size = 0, entry = 0;      // entry: DllMain (0 if none)
  char name[40] = {};                           // canonical ("msvcrt.dll"), NUL-terminated
  bool private_layer = false;                   // loaded only as an internal layer of a System32 library (Windows/tcos_dll_layering.h)
  char directory[300] = {};                     // the Windows folder of its file ("C:\\Games\\X\\", UTF-8, NUL-terminated); empty: C:\\Windows\\System32
};
// What loads and unloads libraries in a Windows process after it has started (the user-program layer implements it; the process does not know how libraries are found).
// Where diagnostics of the process layer go (the kernel points it at the debug console; host tests leave it unset).
extern void (*g_process_log)(const char* text);
void process_log(StringView text);

class IModuleHost {
 public:
  // Loads the library in `file` under `canonical_name` and the libraries it imports that are missing, and says in `out` (at most `capacity`) which libraries are new, in the
  // order their entry points must run. Returns an NTSTATUS; nothing stays loaded on failure.
  // With `bind` false only the library itself is mapped: its imports are not loaded or resolved and it gets no thread-local data (LOAD_LIBRARY DONT_RESOLVE_DLL_REFERENCES).
  // `os_path` is where the file is in the OS file system: the library is known by it, so that another file of the same name is another library.
  virtual uint32_t load_module(ConstByteView file, StringView canonical_name, StringView os_path, LoadedModule* out, uint32_t capacity, uint32_t* count, bool bind = true) = 0;
  // LoadLibrary of a library that is loaded already: one more use. By its canonical name (a load by bare name: the first library of that name), or by its file (a load
  // by path; the OS path, any case). False if there is none.
  virtual bool reference_module(StringView canonical_name, uint64_t* base) = 0;
  virtual bool reference_module_file(StringView os_path, uint64_t* base) { (void)os_path; (void)base; return false; }
  // One more use of the library whose image starts at `base` (LdrAddRefDll). False if there is none.
  virtual bool reference_module_base(uint64_t base) { (void)base; return false; }
  // The canonical name of the library whose image holds `address`; false if there is none.
  virtual bool module_name_at(uint64_t address, char (&name)[40]) const { (void)address; (void)name; return false; }
  // The system path of the file the library (or program) whose image holds `address` was loaded from; false if there is none or it is not known.
  virtual bool module_file_at(uint64_t address, String* out) const { (void)address; (void)out; return false; }
  // Did the program bring this C runtime itself ("msvcr100.dll", lower case), so that the name is that file here and not ucrtbase.dll (ModuleSet::library_name())?
  virtual bool owns_runtime(StringView plain_name) const { (void)plain_name; return false; }
  // FreeLibrary: one use less. The libraries that nobody uses any more are listed in `out` (at most `capacity`) in the order their entry points have to be called with
  // DLL_PROCESS_DETACH; they stay mapped until unload_module(). Returns an NTSTATUS.
  virtual uint32_t release_module(uint64_t base, LoadedModule* out, uint32_t capacity, uint32_t* count) = 0;
  virtual uint32_t unload_module(uint64_t base) = 0;
  // The library at `from` depends on the one at `to` (a forwarded export of `from` was resolved through it). An NTSTATUS.
  virtual uint32_t link_modules(uint64_t from, uint64_t to) = 0;

 protected:
  IModuleHost() = default;
  ~IModuleHost() = default;
};

// A program for CreateProcess: the file's bytes and the strings the new process starts with (all valid for the length of the call).
struct ChildSpec {
  uint64_t pid = 0;                      // chosen beforehand (IProcessRuntime::allocate_process_id)
  ConstByteView image;                   // the executable file
  StringView image_path;                 // as the program sees it ("C:\\dir\\program.exe")
  StringView program_file;               // the same file in the OS file system ("/Windows/dir/program.exe"), where known: a Windows program's DLL search
  StringView command_line;
  StringView working_directory;          // in the program's world ("/dir" is C:\\dir)
  ArrayView<const StringView> environment;      // "NAME=value" each
  bool suspended = false;                // it does not run until resume_process()
  bool inherit_handles = false;          // the child gets the parent's inheritable handles, at the same numbers
  bool use_std_handles = false;          // the child's standard input, output and error are these values (0: none, ~0: invalid; handles of the parent are inherited with the rest)
  uint64_t std_handles[3] = {};
  bool console_std[3] = {};              // the child's own console for this standard device is made inheritable (a pseudo console stands in for what it cannot have)
  static constexpr uint32_t kMaxInheritList = 64;
  bool restrict_inherit = false;         // only the handles in inherit_list (descriptor numbers) are inherited (PROC_THREAD_ATTRIBUTE_HANDLE_LIST)
  uint32_t inherit_list_count = 0;
  uint64_t inherit_list[kMaxInheritList] = {};
  bool copy_std[3] = {};                 // the parent's handle for this standard device is duplicated into the child at the same number (with its flags), inheriting or not
  StartupSpec startup;                   // the STARTUPINFO of the parent and the console of the child
  // A Linux program started by execve: its exact arguments (argv[0] included; when empty, the image path and the words of the command line are), the path
  // /proc/self/exe shows, and the parent's descriptors that are not close-on-exec at the same numbers (the standard ones too) instead of the Windows rules.
  ArrayView<const StringView> arguments;
  StringView executable_path;
  bool linux_exec = false;
};

// What a process needs to run more than one thread: supplied by whoever runs the program (the kernel). Without one a process has a single thread. The process has
// one lock; a system call holds it while it runs and gives it up while it blocks (sleeping, waiting, reading the console), so the threads of a process never
// look at its tables at the same time.
class IProcessRuntime {
 public:
  virtual void lock() = 0;
  virtual void unlock() = 0;
  // With the lock held: sleeps (the lock is released meanwhile) until notify() or the timeout (nanoseconds, ~0 = none); the lock is held again on return. False on timeout.
  virtual bool wait(uint64_t timeout_ns) = 0;
  virtual void notify() = 0;                          // wakes every thread in wait()
  virtual bool interrupted() = 0;                     // the program was told to stop (Ctrl+C): waits end
  virtual bool start_thread(const ThreadStart& start, bool suspended) = 0;
  virtual bool resume_thread(uint64_t id) = 0;        // a thread created suspended starts
  virtual uint64_t current_thread_id() = 0;
  // Does the runtime start the threads that Linux clone() asks for (it must copy the calling thread's registers: Process::take_clone)? Without it clone() says -ENOSYS.
  virtual bool supports_linux_threads() { return false; }
  // Does the runtime make the processes that Linux fork() asks for (it must copy the program and the calling thread's registers: Process::take_fork)? Without it
  // fork() says -ENOSYS.
  virtual bool supports_linux_fork() { return false; }
  // Stopping and ending other threads. A thread asked to suspend stops at its next system call or timer tick ("parked"); its registers are then kept.
  virtual void request_suspend(uint64_t id) { (void)id; }
  virtual void request_resume(uint64_t id) { (void)id; }
  virtual bool is_parked(uint64_t id) { (void)id; return false; }
  // A thread that waits inside a system call stops here when it was asked to suspend (with the process lock held): 0 nothing to do, 1 it was parked and runs on, 2 it ended.
  virtual int park_point() { return 0; }
  // Would park_point() stop the calling thread now (a lock-free look)? A wait asks this before it lets go of the system lock to park: the lock is held
  // from the last look at what it waits for to the wait itself, so that a wake-up cannot fall in between.
  virtual bool park_wanted() { return false; }
  // The registers of a thread that is parked (or has not started yet), or of the calling thread inside its system call; false if it is none of these. set_context
  // takes effect when it runs again (for the calling thread: when the call returns).
  virtual bool get_context(uint64_t id, X86Context* out) { (void)id; (void)out; return false; }
  virtual bool set_context(uint64_t id, const X86Context& context) { (void)id; (void)context; return false; }
  // Is the thread inside a system call (a parked one: it stopped in a wait, not at a timer tick)? CONTEXT_SERVICE_ACTIVE of GetThreadContext.
  virtual bool in_system_call(uint64_t id) { (void)id; return false; }
  // The thread ends itself (as if it had called ExitThread with `code`) as soon as it is told: at its next system call or timer tick.
  virtual void request_terminate(uint64_t id, uint32_t code) { (void)id; (void)code; }
  // Other processes (CreateProcess). The new process shares the console of this one. spawn_process returns an NTSTATUS (0xC0000002: not supported here).
  virtual uint64_t allocate_process_id() { return 0; }
  // The same with the program `parent_pid` standing in for the parent (PROC_THREAD_ATTRIBUTE_PARENT_PROCESS): the child inherits from it and is its child.
  virtual uint32_t spawn_process_for(uint64_t parent_pid, const ChildSpec& spec) { (void)parent_pid; return spawn_process(spec); }
  virtual uint32_t spawn_process(const ChildSpec& spec) { (void)spec; return 0xC0000002u; }
  virtual bool terminate_process(uint64_t pid, uint32_t code) { (void)pid; (void)code; return false; }
  virtual bool resume_process(uint64_t pid) { (void)pid; return false; }
  // A process this one started (spawn_process): has it ended, and with which code? False if it is not one of this process's children.
  virtual bool query_child(uint64_t pid, bool* exited, uint32_t* code) { (void)pid; (void)exited; (void)code; return false; }
  // Sends a signal to another Linux process (kill): it is posted there (Process::post_linux_signal) and the process acts on it itself. False if there is no such
  // process, or it is not one this can be done to (a Windows program).
  virtual bool send_signal(uint64_t pid, uint32_t signal) { (void)pid; (void)signal; return false; }
  // For a child that has ended (a Linux process): the signal that ended it (LinuxProcessState::exit_signal), 0 if it ended by itself or is not known.
  virtual uint32_t child_exit_signal(uint64_t pid) { (void)pid; return 0; }
  // A program made suspended whose first thread has not been resumed yet (it has run nothing).
  virtual bool process_not_started(uint64_t pid) { (void)pid; return false; }
  // The machine: how many cores threads can run on, and the memory.
  virtual uint32_t processor_count() { return 1; }
  virtual void memory_status(uint64_t* total_bytes, uint64_t* free_bytes) { *total_bytes = *free_bytes = 0; }
  // Which cores a thread (id 0: every thread of the process, and the ones made later) may run on: bit n is core n. False if the mask names no core that exists.
  virtual bool set_affinity(uint64_t thread_id, uint64_t mask) { (void)thread_id; (void)mask; return mask == 1; }
  virtual uint64_t affinity(uint64_t thread_id) { (void)thread_id; return 1; }
  // FlushProcessWriteBuffers: every core has drained its store buffers when this returns (the other cores are interrupted).
  virtual void flush_write_buffers() {}
  // The thread's priority in the kernel scheduler: 0 (lowest) .. 31 (highest); a thread always runs ahead of every lower one, round-robin among equals. False if the
  // thread is unknown. (Windows' SetThreadPriority is relative to the process's priority class; windowsabi works that out before calling this.)
  virtual bool set_priority(uint64_t thread_id, int32_t absolute_priority) { (void)thread_id; (void)absolute_priority; return false; }
  // CPU time used, in units of 100 ns (thread_id 0: the whole process, including threads that ended). False if the thread is unknown.
  virtual bool cpu_time(uint64_t thread_id, uint64_t* hundred_ns) { (void)thread_id; *hundred_ns = 0; return true; }
  // The core the calling thread runs on right now.
  virtual uint32_t current_processor() { return 0; }
  // The running programs (Toolhelp, EnumProcesses): returns how many entries it wrote.
  struct ProcessEntry { uint64_t pid = 0, parent = 0; uint32_t threads = 0; char name[24] = {}; uint64_t memory_bytes = 0, create_time = 0; uint32_t session = 1; };
  virtual uint32_t list_processes(ProcessEntry* out, uint32_t capacity) { (void)out; (void)capacity; return 0; }
  // Work on the memory and threads of another running program (by process id). The runtime takes that program's lock and gives up the caller's meanwhile; the work is done by
  // windowsabi::run_remote(). Returns an NTSTATUS.
  struct RemoteOp {
    enum Kind : uint8_t { Read, Write, Allocate, Free, Protect, Query, CreateThread, ThreadStatus, TerminateThread, ResumeThread, Unmap, ProcessInfo, MapView, Duplicate, GetContext, SetContext, SuspendThread, TakeHandle, ReleaseThread,
                  GetWriteWatch, ResetWriteWatch, Handles } kind = Read;
    uint64_t address = 0, size = 0;       // Allocate/Free/Protect: in and out (as the NT services have them); Read/Write: the address; CreateThread: the start routine; thread calls: the thread id
    ByteView out;                         // Read: where the bytes go
    ConstByteView in;                     // Write: the bytes
    uint64_t done = 0;                    // Read/Write: how many bytes were copied
    uint32_t type = 0, protect = 0, old_protect = 0;
    uint8_t info[48] = {};                // Query: MEMORY_BASIC_INFORMATION
    uint8_t image[64] = {};               // ProcessInfo: the SECTION_IMAGE_INFORMATION of the program; its PEB address comes back in `address`
    uint64_t cpu_time = 0, create_time = 0, mapped_bytes = 0, resident_bytes = 0;      // ProcessInfo: its CPU time (100 ns), when it started, what its memory spans and uses
    uint64_t argument = 0, stack_size = 0, thread_id = 0;      // CreateThread (thread_id comes back); ThreadStatus: exit code (STILL_ACTIVE if it runs) comes back in `size`
    uint64_t io[6] = {};                  // ProcessInfo: its IO_COUNTERS (read, write, other operations; read, write, other bytes)
    uint64_t wow64_peb = 0;               // ProcessInfo: a 32-bit program's 32-bit PEB (ProcessWow64Information), 0 for a 64-bit one
    bool suspended = false;
    X86Context* context = nullptr;        // GetContext/SetContext: the registers of thread_id (a single object of the caller, only used during the call)
    SharedPointer<OpenObject> object;     // TakeHandle/Duplicate of a handle whose kind keeps an open object (a file, a directory): the object both handles share
    // Handles: the program's open handles go into `out` as windowsabi::HandleRecord entries (WindowsSystem.hpp), as many as fit; `done` comes back with how many it has.
  };
  // How long the `index`-th processor (counting the ones threads can run on) has been idle and busy since it started, in 100 ns units (the busy time is not split into time
  // in programs and time in the kernel). False if there is no such processor.
  virtual bool processor_times(uint32_t index, uint64_t* idle, uint64_t* busy) { (void)index; *idle = *busy = 0; return false; }
  // The kernel's own image (SystemModuleInformation): where it was loaded, how big it is, and from its PE header the checksum, the link time stamp and the
  // preferred base. False when that is not known.
  struct KernelImage { uint64_t base = 0, size = 0, default_base = 0; uint32_t checksum = 0, timestamp = 0; };
  virtual bool kernel_image(KernelImage* out) { (void)out; return false; }
  virtual uint32_t remote_operation(uint64_t pid, RemoteOp& op) { (void)pid; (void)op; return 0xC0000002u; }
  // The live threads and the loaded modules of the running program with this process id (the program first among the modules); each returns how many it wrote.
  struct ThreadEntry { uint64_t id = 0, start_address = 0; int32_t priority = 0; uint64_t teb = 0, stack_base = 0, stack_limit = 0; };      // (the TEB, and the stack its NT_TIB describes)
  struct ModuleEntry { uint64_t base = 0, size = 0, entry = 0; bool program = false; char name[40] = {}; };
  virtual uint32_t list_threads(uint64_t pid, ThreadEntry* out, uint32_t capacity) { (void)pid; (void)out; (void)capacity; return 0; }
  virtual uint32_t list_modules(uint64_t pid, ModuleEntry* out, uint32_t capacity) { (void)pid; (void)out; (void)capacity; return 0; }
  // Is there a running program with this process id (OpenProcess)?
  virtual bool process_exists(uint64_t pid) { (void)pid; return false; }

 protected:
  IProcessRuntime() = default;
  ~IProcessRuntime() = default;
};

// How a program can read a host's clocks by itself, without a system call (published in the Linux vDSO's data page): at all times
//   monotonic_ns() == (TSC - tsc_at_start) / tsc_ticks_per_us * 1000   and   realtime_ns() == monotonic_ns() + realtime_offset_ns (modulo 2^64)
// for the processor's timestamp counter TSC (see LinuxVdso/vdso_data.h, which holds the formula both sides use).
struct UserClock {
  uint64_t tsc_ticks_per_us = 0;
  uint64_t tsc_at_start = 0;
  uint64_t realtime_offset_ns = 0;
};

// What a process needs from the rest of the system.
class IProcessHost {
 public:
  virtual bool write_console(uint32_t stream, ConstByteView data) = 0;     // stream 1 = standard output, 2 = standard error
  virtual bool read_console(ByteView out, uint64_t* got) = 0;              // *got = 0 at end of input
  virtual uint64_t realtime_ns() = 0;                                      // nanoseconds since 1970-01-01 UTC
  virtual uint64_t monotonic_ns() = 0;
  virtual void sleep_ns(uint64_t ns) = 0;
  virtual void yield() = 0;
  // Optional: fills `out` with random bytes (getrandom); false if there is no source, which the program sees as "not supported".
  virtual bool random_bytes(ByteView out) { (void)out; return false; }
  // Optional: a program made a system call this OS does not have (for finding out what a program needs).
  virtual void unhandled_syscall(SyscallAbi abi, uint64_t number) { (void)abi; (void)number; }
  // Optional: a program called an imported function no library provides ("kernel32.dll!Foo"; its import slot points at a stub that faults).
  virtual void missing_function_called(StringView name) { (void)name; }
  // Optional: how many bytes of standard input could be read without waiting (a read would also return at once at the end of input or after Ctrl+C: *at_end).
  virtual uint64_t console_input_available(bool* at_end) { *at_end = false; return 0; }
  // Optional: the process ended while one of its threads may be blocked in read_console() or sleep_ns(): make that return.
  virtual void wake_blocked() {}
  // Optional: the screen the program's common dialogs (Windows comdlg32) are shown on; nullptr when it has none.
  virtual ICommonDialogs* common_dialogs() { return nullptr; }
  // Optional: the clocks above as a program can compute them itself (see UserClock). False (the default) when they cannot be: every clock read is then a
  // system call. A host that answers must keep its promise for as long as any of its programs runs.
  virtual bool user_clock(UserClock* out) { (void)out; return false; }

 protected:
  IProcessHost() = default;
  ~IProcessHost() = default;
};

// One user-mode process as far as system calls go: its ABI, its descriptors, its exit state. Both interfaces share the descriptor table; Linux
// uses the slot number as the file descriptor, Windows uses (slot + 1) * 4 as the handle value.
class Process {
 public:
  static constexpr uint32_t kMaxDescriptors = ProcessFiles::kMaxDescriptors;

  Process(uint64_t id, const ProcessBinding& binding, IUserMemory& memory, IProcessHost& host);
  ~Process();
  Process(const Process&) = delete;
  Process& operator=(const Process&) = delete;

  uint64_t id() const { return id_; }
  uint64_t parent_id() const { return parent_id_; }      // the process that started it (0: none)
  void set_parent_id(uint64_t id) { parent_id_ = id; }
  SyscallAbi abi() const { return binding_.abi; }
  UserArch arch() const { return binding_.arch; }

  // Runs one system call through the process's interface. A process without an interface (or one that already exited) gets the ABI's "no such call".
  uint64_t syscall(const SyscallRequest& request);

  bool exited() const { return __atomic_load_n(&exited_, __ATOMIC_ACQUIRE); }
  uint32_t exit_code() const { return exit_code_; }
  // The first ending counts: a process that already exited (ExitProcess) keeps its code when its other threads are stopped.
  void terminate(uint32_t code);

  IProcessHost& host() { return host_; }
  // (in a Windows program, an access to the calling thread's stack below what it has committed grows the stack first, as the program's own access would)
  bool read_user(uint64_t address, ByteView out);
  bool write_user(uint64_t address, ConstByteView data);
  [[nodiscard]] bool user_writable(uint64_t address, uint64_t size);
  bool compare_exchange_user32(uint64_t address, uint32_t expected, uint32_t desired, uint32_t* observed) { return memory_.compare_exchange32(address, expected, desired, observed); }
  bool read_user_u64(uint64_t address, uint64_t* out);
  bool write_user_u64(uint64_t address, uint64_t value);
  bool write_user_u32(uint64_t address, uint32_t value);

  // The address space the process runs in, when the kernel manages it (memory system calls need it; without one they fail). `heap_start` is where the
  // Linux program break begins (page-aligned, just past the image).
  void attach_address_space(AddressSpace& space, uint64_t heap_start) { space_ = &space; heap_start_ = heap_break_ = heap_start; }
  AddressSpace* address_space() { return space_; }
  uint64_t heap_start() const { return heap_start_; }
  uint64_t heap_break() const { return heap_break_; }
  void set_heap_break(uint64_t value) { heap_break_ = value; }
  // Where the next search for free memory starts (mmap, NtAllocateVirtualMemory); moves up as memory is handed out.
  uint64_t mmap_cursor() const { return mmap_cursor_; }
  void set_mmap_cursor(uint64_t value) { mmap_cursor_ = value; }

  // The thread pointers of the program's (one) thread: the FS base (Linux thread-local storage, set by arch_prctl) and the GS base (the Windows TEB). They
  // live here, in the portable part; whoever runs the program applies a changed one to the CPU after the system call (take_*_change()).
  uint64_t fs_base() const { return fs_base_; }
  uint64_t gs_base() const { return gs_base_; }
  void set_fs_base(uint64_t value) { fs_base_ = value; fs_changed_ = true; }
  void set_gs_base(uint64_t value) { gs_base_ = value; gs_changed_ = true; }
  // The program starts with these (not reported as a change).
  void set_initial_thread_pointers(uint64_t fs, uint64_t gs) { fs_base_ = fs; gs_base_ = gs; fs_changed_ = gs_changed_ = false; }
  // True once after the base was set.
  bool take_fs_change(uint64_t* value) { *value = fs_base_; const bool c = fs_changed_; fs_changed_ = false; return c; }
  bool take_gs_change(uint64_t* value) { *value = gs_base_; const bool c = gs_changed_; gs_changed_ = false; return c; }

  // Structured exception handling (Windows): where a fault of the program is delivered (ntdll's KiUserExceptionDispatcher; 0 = nowhere, the program ends), and the
  // CONTEXT that NtContinue asked for (whoever runs the program loads it into the CPU's registers after the call: take_context_restore()).
  uint64_t exception_dispatcher() const { return exception_dispatcher_; }
  void set_exception_dispatcher(uint64_t address) { exception_dispatcher_ = address; }
  // ntdll's LdrInitializeThunk and ntdll's base (a 64-bit Windows program; 0 = none): where each thread first enters user mode, with the CONTEXT of its start.
  uint64_t thread_initializer() const { return thread_initializer_; }
  uint64_t ntdll_base() const { return ntdll_base_; }
  void set_thread_initializer(uint64_t address, uint64_t ntdll) { thread_initializer_ = address; ntdll_base_ = ntdll; }
  // ntdll's KiUserApcDispatcher (0 = none: no user APC can be delivered), where the kernel sends a thread to run a user APC (see windowsabi::deliver_user_apcs).
  uint64_t apc_dispatcher() const { return apc_dispatcher_; }
  void set_apc_dispatcher(uint64_t address) { apc_dispatcher_ = address; }
  // ntdll's KiUserCallbackDispatcher (0 = none: the window manager hands its calls of window procedures and hooks to the thread the old way, see docs/win32k/User.md),
  // where the kernel enters user mode for a call into user32.dll's KernelCallbackTable, as Windows' KeUserModeCallback does.
  uint64_t callback_dispatcher() const { return callback_dispatcher_; }
  void set_callback_dispatcher(uint64_t address) { callback_dispatcher_ = address; }
  // The calling thread may take any user APC as the service returns, not only the special ones: an alertable wait ended with STATUS_USER_APC (`after_wait`: the
  // service's status is changed to STATUS_SUCCESS if only APCs without a routine were waiting), NtTestAlert, or NtContinue with TestAlert (whoever runs the program
  // delivers them after the call: take_user_apc_request()).
  void request_user_apcs(bool after_wait = false) { user_apcs_requested_ = true; user_apcs_after_wait_ = after_wait; }
  bool take_user_apc_request(bool* after_wait) {
    *after_wait = user_apcs_after_wait_;
    const bool requested = user_apcs_requested_;
    user_apcs_requested_ = user_apcs_after_wait_ = false;
    return requested;
  }
  // (`set_context`: NtSetContextThread of the calling thread asked for it, not NtContinue - see trap_at_service_return in Kernel/UserMode.cpp.)
  // (`to_dispatcher`: the CONTEXT sends the thread to one of ntdll's dispatchers - KiUserExceptionDispatcher - as the kernel's own entry into user mode, which the
  // process's instrumentation callback is told about; NtContinue is not.)
  void request_context_restore(uint64_t address, bool set_context = false, bool to_dispatcher = false) {
    context_restore_ = address; context_restore_pending_ = true; context_restore_set_ = set_context; context_restore_dispatch_ = to_dispatcher;
  }
  bool take_context_restore(uint64_t* address, bool* set_context = nullptr, bool* to_dispatcher = nullptr) {
    *address = context_restore_;
    if (set_context) *set_context = context_restore_set_;
    if (to_dispatcher) *to_dispatcher = context_restore_dispatch_;
    const bool p = context_restore_pending_;
    context_restore_pending_ = false;
    return p;
  }
  // A wrapped service (kWindowsWrappedServiceFlag): the thread goes on at `address` instead of after the call, with RCX = R10 (its first argument again) and the other registers as they were
  // (whoever runs the program applies it after the call: take_resume_at()).
  void request_resume_at(uint64_t address) { resume_at_ = address; resume_pending_ = true; }
  // ProcessInstrumentationCallback (NtSetInformationProcess, a 64-bit Windows process): where each of the process's threads goes when the kernel returns to user
  // mode - from a system service that started while it was set, into a dispatcher (KiUserExceptionDispatcher), or after NtSetContextThread of the thread itself
  // - with R10 the address it would have gone to; 0 = none. Read without the process lock by the kernel's way back to user mode.
  uint64_t instrumentation_callback() const { return __atomic_load_n(&instrumentation_callback_, __ATOMIC_ACQUIRE); }
  void set_instrumentation_callback(uint64_t address) { __atomic_store_n(&instrumentation_callback_, address, __ATOMIC_RELEASE); }
  bool take_resume_at(uint64_t* address) { *address = resume_at_; const bool p = resume_pending_; resume_pending_ = false; return p; }

  // --- threads (Windows). The table lives here; the runtime starts the CPU's threads. Google Chrome's browser process alone runs more than 64 at once
  // (a thread it cannot start is a CHECK failure), so the table holds 256 (about 2 KiB each).
  static constexpr uint32_t kMaxThreads = 256;
  struct ThreadRecord {
    uint64_t id = 0;
    bool used = false, started = false, finished = false;
    int32_t suspend_count = 0;                        // SuspendThread calls not yet undone (a thread created suspended starts at 1)
    bool debug_hold = false;                          // a thread of a debugged program is not started until the debugger has continued the event that reported it (ReleaseThread)
    uint32_t exit_code = 259;                         // STILL_ACTIVE
    uint64_t extra_tls[kMaxTlsModules] = {};          // blocks of libraries loaded after the thread began: [index] = base (each is one region of extra_tls_size[index] bytes)
    uint64_t extra_tls_size[kMaxTlsModules] = {};
    // (reserve: the reserve object whose memory it uses, given back when it runs; flags: QUEUE_USER_APC_FLAGS_SPECIAL_USER_APC (1), QUEUE_USER_APC_CALLBACK_DATA_CONTEXT
    // (0x10000))
    struct Apc { uint64_t routine = 0, a1 = 0, a2 = 0, a3 = 0; uint32_t reserve = 0, flags = 0; };
    static constexpr uint32_t kApcSpecial = 1, kApcCallbackDataContext = 0x10000;
    // An asynchronous procedure call waiting for the thread (QueueUserAPC, a timer, ReadFileEx)
    static constexpr uint32_t kMaxApcs = 32;
    Apc apcs[kMaxApcs];
    uint32_t apc_count = 0;
    // Whether a special user APC is queued: read without the process lock by the clock tick, which interrupts a thread running in user mode to deliver it.
    bool special_apc_queued = false;
    bool alerted = false;                             // NtAlertThreadByThreadId was called and NtWaitForAlertByThreadId has not taken it yet (WaitOnAddress)
    uint64_t start_address = 0;                       // where the thread began (the start routine), 0 if not known
    uint32_t completion_port = 0;                     // the I/O completion port object the thread took a packet from last (while it is associated with one, its packets go before its APCs)
    int32_t priority = 0;                             // THREAD_PRIORITY_NORMAL; kept for the program to read back
    int32_t current_priority = 0;                     // ThreadPriority: an absolute level set directly (0: the one the class and `priority` give)
    static constexpr uint32_t kMaxDescriptionChars = 255;
    uint16_t description[kMaxDescriptionChars] = {};  // SetThreadDescription
    uint32_t description_bytes = 0;
    uint64_t teb = 0, region_base = 0, region_size = 0;      // the thread's TEB and the one region that holds its stack, TEB and TLS block
    bool hidden_from_debugger = false;                // ThreadHideFromDebugger (also THREAD_CREATE_FLAGS_HIDE_FROM_DEBUGGER)
    bool alert_pending = false;                       // NtAlertThread / NtAlertThreadByThreadId: the next alertable wait (or NtWaitForAlertByThreadId) of the thread ends at once
    uint32_t ideal_processor = 0;                     // ThreadIdealProcessor: the core the scheduler should prefer (a hint; MAXIMUM_PROCESSORS asks for it without changing it)
    bool keep_stack = false;                          // the stack is a fiber now (ConvertThreadToFiber): it outlives the thread, only the TEB and the TLS block go when the thread ends
  };
  // What the program can set and read back about itself.
  uint32_t priority_class = 0x20;                     // NORMAL_PRIORITY_CLASS
  uint32_t error_mode = 0;
  int32_t base_priority = 0;                          // ProcessBasePriority: a base level set directly (1 .. 31; 0: the priority class's). SetPriorityClass clears it.
  uint64_t create_time = 0;                           // 100 ns units since 1601 (0: not known)
  // ProcessIoCounters (IO_COUNTERS): the I/O services the program called, by kind, and the bytes the ones that completed at the call moved. Every thread of the
  // program adds to them, so they are updated with atomic adds.
  struct IoCounters { uint64_t read_operations = 0, write_operations = 0, other_operations = 0, read_bytes = 0, write_bytes = 0, other_bytes = 0; };
  IoCounters io_counters;
  static void count(uint64_t& counter, uint64_t amount) { __atomic_fetch_add(&counter, amount, __ATOMIC_RELAXED); }
  static uint64_t counted(const uint64_t& counter) { return __atomic_load_n(&counter, __ATOMIC_RELAXED); }
  void set_module_host(IModuleHost* host) { module_host_ = host; }
  IModuleHost* module_host() { return module_host_; }
  void attach_runtime(IProcessRuntime* runtime) { runtime_ = runtime; }
  IProcessRuntime* runtime() { return runtime_; }
  // The thread the process started with.
  void register_main_thread(uint64_t id, uint64_t teb);
  // The file behind a view of a section (its base address and the file's system path), for NtAreMappedFilesTheSame and MemoryMappedFilenameInformation. The table
  // keeps the latest 32 (a path longer than the table holds is not noted).
  void note_view_file(uint64_t base, StringView path);
  // The lower-case file name (no folders, cut to 39 characters) of the view at `base`.
  bool view_file_name(uint64_t base, char (&out)[40]) const;
  // The system path of the file of the view at `base`.
  [[nodiscard]] bool view_file_path(uint64_t base, String* out) const;
  // The Windows startup data a new thread needs: the PEB, the image's static TLS template (see build_windows_thread), and the ntdll function new threads begin in.
  struct ThreadSupport {
    uint64_t peb = 0, start_thunk = 0;
    TlsTemplate tls[kMaxTlsModules];      // module index -> its template
    uint32_t tls_count = 0;
    bool tls_taken[kMaxTlsModules] = {};              // slots in use (the start-up modules' and those of libraries loaded since); a library's slot is free again when it is unloaded
    uint64_t stack_bytes = 1ull << 20;                // the default size of a new thread's stack
  };
  void set_thread_support(const ThreadSupport& support) { thread_support_ = support; }
  const ThreadSupport& thread_support() const { return thread_support_; }
  ThreadRecord* find_thread(uint64_t id);
  // NtTerminateProcess(NULL) has ended every thread but the caller: no thread can be made any more.
  bool threads_terminated() const { return threads_terminated_; }
  // What NtQueryInformationProcess(ProcessImageInformation) answers: set when the program is loaded.
  const uint8_t (&image_information() const)[64] { return image_information_; }
  void set_image_information(const uint8_t (&bytes)[64]) { for (uint32_t i = 0; i < 64; ++i) image_information_[i] = bytes[i]; }
  void set_threads_terminated() { threads_terminated_ = true; }
  static bool queue_apc(ThreadRecord& t, const ThreadRecord::Apc& apc) {
    if (t.apc_count >= ThreadRecord::kMaxApcs) [[unlikely]] return false;
    t.apcs[t.apc_count++] = apc;
    note_special_apcs(t);
    return true;
  }
  static void note_special_apcs(ThreadRecord& t) {
    bool special = false;
    for (uint32_t i = 0; i < t.apc_count; ++i) special |= (t.apcs[i].flags & ThreadRecord::kApcSpecial) != 0;
    if (special == t.special_apc_queued) return;
    __atomic_store_n(&t.special_apc_queued, special, __ATOMIC_RELEASE);
    __atomic_fetch_add(&special_apc_threads_, special ? 1u : uint32_t(-1), __ATOMIC_RELEASE);
  }
  static bool special_apc_queued(const ThreadRecord& t) { return __atomic_load_n(&t.special_apc_queued, __ATOMIC_ACQUIRE); }
  // Whether any thread of any program has a special user APC queued: what the clock tick looks at before it looks for the thread's record.
  static bool any_special_apc_queued() { return __atomic_load_n(&special_apc_threads_, __ATOMIC_ACQUIRE) != 0; }
  // The APC that runs next: the oldest special user APC (they go before the others, as on Windows), else the oldest (none with `special_only`).
  static bool take_apc(ThreadRecord& t, ThreadRecord::Apc* out, bool special_only = false) {
    uint32_t at = t.apc_count;
    for (uint32_t i = 0; i < t.apc_count && at == t.apc_count; ++i) if (t.apcs[i].flags & ThreadRecord::kApcSpecial) at = i;
    if (at == t.apc_count) {
      if (special_only || t.apc_count == 0) return false;
      at = 0;
    }
    *out = t.apcs[at];
    for (uint32_t i = at + 1; i < t.apc_count; ++i) t.apcs[i - 1] = t.apcs[i];
    --t.apc_count;
    note_special_apcs(t);
    return true;
  }
  // An APC that was taken goes back to the front of the queue (it could not be handed to the thread).
  static void untake_apc(ThreadRecord& t, const ThreadRecord::Apc& apc) {
    if (t.apc_count >= ThreadRecord::kMaxApcs) [[unlikely]] return;      // (cannot happen: it was taken from there)
    for (uint32_t i = t.apc_count; i > 0; --i) t.apcs[i] = t.apcs[i - 1];
    t.apcs[0] = apc;
    ++t.apc_count;
    note_special_apcs(t);
  }
  // The threads that have started and not ended, for the process lists.
  uint32_t thread_snapshot(uint64_t* ids, uint64_t* starts, int32_t* priorities, uint32_t capacity) const;
  ThreadRecord* thread_at(uint32_t index) { return index < kMaxThreads ? &threads_[index] : nullptr; }
  ThreadSupport& thread_support_mutable() { return thread_support_; }
  ThreadRecord* add_thread(uint64_t id);
  uint32_t live_threads() const;
  uint64_t next_thread_id() { return (uint64_t{++thread_counter_} << kThreadIdShift) | id_; }
  // The id of the program's first thread: windows_main_thread_id() for a Windows program, the process id for a Linux one (see kThreadIdShift).
  uint64_t main_thread_id() const { return binding_.abi == SyscallAbi::Windows ? windows_main_thread_id(id_) : id_; }
  // The calling thread ended itself (NtTerminateThread): whoever runs the program ends the CPU thread once the call returns. Returns the code.
  void request_thread_exit(uint32_t code) { thread_exit_pending_ = true; thread_exit_code_ = code; }
  bool take_thread_exit(uint32_t* code) { *code = thread_exit_code_; const bool p = thread_exit_pending_; thread_exit_pending_ = false; return p; }

  // --- Linux threads (clone, futex). The table lives here; the runtime starts the CPU threads. All of it is touched with the process lock held.
  struct LinuxThreadState {
    static constexpr uint32_t kMaxThreads = 64, kMaxWaiters = 256;      // (a thread in futex_waitv takes a waiter for each of its words)
    struct Thread { uint64_t tid = 0, clear_child_tid = 0; bool used = false; };
    struct Waiter { uint64_t address = 0; uint32_t bitset = 0; bool used = false, woken = false; uint64_t owner = 0; uint32_t index = 0; };      // (owner, index: futex_waitv, the thread that waits and which of its words this is)
    // clone() decided to make a thread: the runtime copies the calling thread's registers for it (see take_clone).
    struct CloneRequest { bool pending = false; uint64_t tid = 0, stack = 0, tls = 0; bool set_tls = false; };
    Thread threads[kMaxThreads];
    Waiter waiters[kMaxWaiters];
    CloneRequest clone;
  };
  LinuxThreadState& linux_threads() { return linux_; }
  bool take_clone(LinuxThreadState::CloneRequest* out) { *out = linux_.clone; const bool p = linux_.clone.pending; linux_.clone = LinuxThreadState::CloneRequest(); return p; }

  // --- the rest of a Linux process's own state (signals, ids, limits, timers, the processes fork() made)
  LinuxProcessState& linux_state() { return linux_state_; }
  // fork() asked for a child (see LinuxProcessState::ForkRequest): true once after the call that did.
  bool take_fork(LinuxProcessState::ForkRequest* out) { *out = linux_state_.fork; const bool p = linux_state_.fork.pending; linux_state_.fork = LinuxProcessState::ForkRequest(); return p; }
  // A signal for a Linux process from outside its own system calls (another process's kill(), a child that ended): kept until a thread of the process next looks
  // (linuxabi::deliver_signals), and whatever it waits in is woken. Takes no lock of the process: safe from any thread that keeps the process alive.
  void post_linux_signal(uint32_t signal);
  uint64_t take_posted_signals() { return __atomic_exchange_n(&posted_signals_, 0, __ATOMIC_ACQ_REL); }
  uint64_t posted_signals() const { return __atomic_load_n(&posted_signals_, __ATOMIC_ACQUIRE); }
  // rt_sigreturn asked for the registers a handler interrupted: true once after the call that did (see linuxabi::signal_return).
  bool take_signal_return() { const bool r = linux_state_.return_requested; linux_state_.return_requested = false; return r; }
  // Should a call of this process that waits stop waiting because a signal is there for the calling thread (the call then answers EINTR)? Always false for a
  // Windows process. Called with the process lock held.
  bool signal_interrupts();
  // How long a wait of `wanted_ns` may sleep before it looks again: no longer than until the process's next interval timer runs out, and never so long that a
  // signal posted from outside (whose wake-up can come between a waiter's look and its sleep) is kept waiting.
  uint64_t wait_slice(uint64_t wanted_ns);
  // For a child made by fork(): the break and the place memory is handed out from, as the parent has them.
  void set_memory_cursors(uint64_t heap_break, uint64_t mmap_cursor) { heap_break_ = heap_break; mmap_cursor_ = mmap_cursor; }

  // --- blocking helpers for the system calls: they give up the process lock while the thread is stuck.
  void block_sleep(uint64_t ns);
  void block_yield();
  bool block_read_console(ByteView out, uint64_t* got);

  // The process's files and descriptors. Without a file system attached only the console descriptors work.
  ProcessFiles& files() { return files_; }
  // Gives the process its tree: "/Linux" is the root of a Linux process, "/Windows" is C:\\ of a Windows one, both in `fs`.
  void attach_file_system(allocators::IAllocator& allocator, filesystem::IFileSystem& fs) {
    files_.attach(allocator, fs, binding_.abi == SyscallAbi::Windows ? StringView("/Windows") : StringView("/Linux"));
  }
  DescriptorKind descriptor(uint64_t slot) const { return files_.kind(slot); }
  // Closes a descriptor; a handle to a synchronization object lets go of the object.
  bool close_descriptor(uint64_t slot);
  // Lets go of every handle (what a process's end does to its table): the other side of a pipe sees the end, a mutex it owned is free. Only for when no thread of it runs.
  void release_handles();

 private:
  uint64_t id_;
  uint64_t parent_id_ = 0;
  ProcessBinding binding_;
  IUserMemory& memory_;
  IProcessHost& host_;
  bool exited_ = false;
  uint32_t exit_code_ = 0;
  IProcessRuntime* runtime_ = nullptr;
  ThreadRecord threads_[kMaxThreads];
  LinuxThreadState linux_;
  LinuxProcessState linux_state_;
  uint64_t posted_signals_ = 0;      // (atomic) bit n - 1: signal n was posted from outside and not folded into linux_state_ yet
  ThreadSupport thread_support_;
  uint32_t thread_counter_ = 0, thread_exit_code_ = 0;
  bool thread_exit_pending_ = false;
  bool threads_terminated_ = false;
  struct ViewFile { uint64_t base = 0; uint32_t size = 0; char path[40] = {}; };
  ViewFile view_files_[32];
  uint32_t view_file_next_ = 0;
  uint8_t image_information_[64] = {};
  IModuleHost* module_host_ = nullptr;
  uint64_t fs_base_ = 0, gs_base_ = 0;
  bool fs_changed_ = false, gs_changed_ = false;
  uint64_t exception_dispatcher_ = 0, context_restore_ = 0;
  bool context_restore_pending_ = false, context_restore_set_ = false, context_restore_dispatch_ = false;
  uint64_t apc_dispatcher_ = 0;
  uint64_t callback_dispatcher_ = 0;
  static inline uint32_t special_apc_threads_ = 0;
  bool user_apcs_requested_ = false, user_apcs_after_wait_ = false;
  uint64_t resume_at_ = 0;
  uint64_t instrumentation_callback_ = 0;
  uint64_t thread_initializer_ = 0, ntdll_base_ = 0;
  bool resume_pending_ = false;
  AddressSpace* space_ = nullptr;
  uint64_t heap_start_ = 0, heap_break_ = 0, mmap_cursor_ = 0x00007F0000000000ull;
  ProcessFiles files_;
};

// Moves bytes between the program and the console in small pieces, so a huge or half-mapped buffer cannot make the kernel allocate or fault. Return
// the number of bytes moved; `*faulted` says the program's memory ended the transfer early.
// The use a descriptor's token keeps of the system object it names (a pipe, a socket, a synchronization object, ...): one more when a descriptor is copied
// (duplicated, inherited, carried by a unix socket message), one less when a copy goes. Kinds without a shared object do nothing.
void descriptor_token_add(DescriptorKind kind, uint64_t token);
void descriptor_token_release(DescriptorKind kind, uint64_t token);

uint64_t copy_user_to_console(Process& process, uint32_t stream, uint64_t address, uint64_t count, bool* faulted);
uint64_t copy_console_to_user(Process& process, uint64_t address, uint64_t count, bool* faulted);

}  // namespace process
