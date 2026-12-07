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
#include "Kernel/Interrupts.hpp"
#include "Process/AddressSpace.hpp"
#include "Process/WindowsFiles.hpp"
#include "Process/WindowsIo.hpp"
#include "Process/WindowsObjects.hpp"
#include "Process/WindowsThreads.hpp"
#include "Process/WindowsLocks.hpp"
#include "Process/WindowsJobs.hpp"
#include "Process/WindowsDebug.hpp"
#include "Process/WindowsDialogs.hpp"
#include "Process/WindowsFonts.hpp"
#include "Process/WindowsOpenGl.hpp"
#include "Process/WindowsAudio.hpp"
#include "Process/WindowsCabinet.hpp"
#include "Process/WindowsGamepad.hpp"
#include "Process/WindowsVirtGpu.hpp"
#include "Process/WindowsEa.hpp"
#include "Process/WindowsMailslots.hpp"
#include "Process/WindowsRegistry.hpp"
#include "Process/WindowsMemory.hpp"
#include "Process/WindowsMisc.hpp"
#include "Process/WindowsPorts.hpp"
#include "Process/WindowsSockets.hpp"
#include "Process/WindowsModules.hpp"
#include "Process/WindowsPipes.hpp"
#include "Process/WindowsProcess.hpp"
#include "Process/WindowsStartup.hpp"
#include "Process/WindowsSystem.hpp"
#include "Process/WindowsTokens.hpp"
#include "Process/WindowsCrypto.hpp"
#include "Process/Process.hpp"
#include "Process/Syscall.hpp"
#include "Process/WindowsSyscalls.hpp"

// The Windows system-call interface: the NT native services a PE program reaches through ntdll.dll. A PE program never executes SYSCALL itself; the
// ntdll we load into it holds the stubs ("mov r10, rcx; mov eax, number; syscall; ret"), so the numbers below are this OS's own (see
// WindowsSyscallNumber), not those of any one Windows build, which change from release to release. Results are NTSTATUS values.
namespace process {

// win32k (src/Process/Win32k) hooks itself in here when install()ed; without it the services of win32k answer STATUS_NOT_IMPLEMENTED.
uint64_t (*g_win32k_dispatch)(Process&, const SyscallRequest&, bool* handled) = nullptr;
uint64_t (*g_win32k_callback_return)(Process&, const SyscallRequest&) = nullptr;
void (*g_win32k_process_exited)(uint64_t pid) = nullptr;

namespace {

constexpr uint32_t kStatusObjectNameNotFound = 0xC0000034u;
constexpr uint32_t kStatusSuccess = 0, kStatusNoYield = 0x40000024u, kStatusNotImplemented = 0xC0000002u, kStatusInvalidHandle = 0xC0000008u,
                   kStatusInvalidParameter = 0xC000000Du, kStatusAccessViolation = 0xC0000005u, kStatusEndOfFile = 0xC0000011u, kStatusAccessDenied = 0xC0000022u,
                   kStatusNoMemory = 0xC0000017u, kStatusConflictingAddresses = 0xC0000018u, kStatusUnableToFreeVm = 0xC000001Au, kStatusInvalidPageProtection = 0xC0000045u;
constexpr uint64_t kCurrentProcess = ~uint64_t{0};      // NtCurrentProcess()
constexpr uint64_t kStackArgumentBase = 0x28;           // return address + 32 bytes of home space
constexpr uint64_t kUnixToNtSeconds = 11644473600ull;   // 1601-01-01 to 1970-01-01
constexpr uint64_t kMaxIoBytes = 0x7FFFF000u;

uint64_t nt_time_now(Process& process) { return (process.host().realtime_ns() / 100) + kUnixToNtSeconds * 10000000ull; }      // 100 ns units since 1601

uint32_t nt_query_system_time(Process& process, const SyscallRequest& r) {
  return process.write_user_u64(r.args[0], nt_time_now(process)) ? kStatusSuccess : kStatusAccessViolation;
}

// NtContinue(PCONTEXT Context, BOOLEAN TestAlert): the thread goes on with the registers of the CONTEXT (loaded into the CPU by whoever runs the program, see
// Process::take_context_restore()). Used by ntdll to resume after a handler dealt with an exception, and by KiUserApcDispatcher after an APC. With TestAlert the
// user APCs queued for the thread are delivered first, from that CONTEXT, as NtTestAlert does (the alert itself is left: Windows' NtContinue does not take it).
uint32_t continue_with(Process& process, uint64_t context, bool test_alert) {
  uint8_t probe[8];
  if (!process.read_user(context, ByteView(probe))) [[unlikely]] return kStatusAccessViolation;
  process.request_context_restore(context);
  if (test_alert) process.request_user_apcs();
  return kStatusSuccess;
}
uint32_t nt_continue(Process& process, const SyscallRequest& r) { return continue_with(process, r.args[0], (r.args[1] & 0xFF) != 0); }

// NtContinueEx(PCONTEXT Context, PKCONTINUE_ARGUMENT Argument): NtContinue with a KCONTINUE_ARGUMENT (ContinueType, ContinueFlags, Reserved[2]) - or, as on
// Windows, a BOOLEAN TestAlert in its place when the value is not above 0xFF. KCONTINUE_FLAG_TEST_ALERT (1) is NtContinue's TestAlert; KCONTINUE_FLAG_DELIVER_APC
// (2) lets the special user APCs still queued be delivered, which every return to user mode does here. (The type - KCONTINUE_UNWIND, _RESUME, _LONGJUMP, _SET -
// changes nothing for the registers the thread goes on with.)
uint32_t nt_continue_ex(Process& process, const SyscallRequest& r) {
  if (r.args[1] <= 0xFF) return continue_with(process, r.args[0], r.args[1] != 0);
  uint8_t argument[8];
  if (!process.read_user(r.args[1], ByteView(argument))) [[unlikely]] return kStatusAccessViolation;
  const uint32_t flags = uint32_t(argument[4]) | uint32_t(argument[5]) << 8 | uint32_t(argument[6]) << 16 | uint32_t(argument[7]) << 24;      // ContinueFlags
  return continue_with(process, r.args[0], (flags & 1) != 0);
}

// A wrapped service: the exported name of a service that ntdll.dll implements in C (alone, or doing work of its own around the kernel's service, such as giving
// a new object its security or running the APCs that ended a wait) is a stub of the shape Windows' ntdll.dll has ("mov r10, rcx; mov eax, number; syscall; ret",
// 32 bytes), so that programs that check or copy the stubs (Chromium's sandbox patches NtCreateFile and others in its children; Wine's tests read every number)
// find what they expect. Its EAX is the service's number with kWindowsWrappedServiceFlag, and the 8 bytes after its RET hold the address of the C function: the
// thread goes on there, as if the stub had jumped to it. A copy of the 32 bytes elsewhere works too.
uint32_t nt_tcos_wrapped(Process& process, const SyscallRequest& r) {
  uint64_t target = 0;
  if (r.user_pc == 0 || r.user_pc > ~uint64_t{0} - 9 || !process.read_user_u64(r.user_pc + 1, &target)) return kStatusAccessViolation;
  AddressSpace* space = process.address_space();
  if (!space || !space->check(target, 1, kProtExecute)) return kStatusAccessViolation;      // (only code: the program cannot be sent to its data this way)
  process.request_resume_at(target);
  return kStatusSuccess;
}

// NtRaiseException(PEXCEPTION_RECORD, PCONTEXT, BOOLEAN FirstChance). The first chance goes to the program's KiUserExceptionDispatcher, which tells the debugger and
// looks for handlers; the last chance (nobody handled it) ends the process with the exception code as its exit code.
uint32_t nt_raise_exception_final(Process& process, const SyscallRequest& r) {
  if ((r.args[2] & 0xFF) != 0 && process.exception_dispatcher() != 0 && process.runtime()) {      // the first chance: to KiUserExceptionDispatcher, as Windows does
    X86Context current;
    if (!process.runtime()->get_context(process.runtime()->current_thread_id(), &current)) [[unlikely]] return 0xC0000001u;
    uint64_t entry_at = 0;
    if (const uint32_t status = raise_exception_first_chance(process, r.args[0], r.args[1], current, &entry_at)) [[unlikely]] return status;
    process.request_context_restore(entry_at, false, true);
    return kStatusSuccess;
  }
  uint8_t code[4];
  if (!process.read_user(r.args[0], ByteView(code))) return kStatusAccessViolation;
  process.terminate(uint32_t(code[0]) | uint32_t(code[1]) << 8 | uint32_t(code[2]) << 16 | uint32_t(code[3]) << 24);
  return kStatusSuccess;
}

// NtClose(Handle). The pseudo handles (-1 the process, -2 the thread, -4..-6 its tokens: what NtCurrentProcess() and the like give) close as nothing, with success,
// as on Windows 10 and later. Closing what is not a handle (not NULL, which is never one) in a process a debugger is attached to raises STATUS_INVALID_HANDLE in
// the thread first, as Windows does (KeRaiseUserException): the debugger, then the handlers see it, and if it is continued NtClose returns STATUS_INVALID_HANDLE.
uint32_t nt_close_raising(Process& process, const SyscallRequest& r) {
  const int64_t value = process.arch() == UserArch::X86_32 ? int64_t(int32_t(uint32_t(r.args[0]))) : int64_t(r.args[0]);
  if (value >= -6 && value <= -1) return kStatusSuccess;
  const uint32_t status = windowsabi::nt_close(process, r);
  if (status != kStatusInvalidHandle || r.args[0] == 0 || process.exception_dispatcher() == 0 || !process.runtime()) return status;
  if (windowsabi::debug_object_of(process.id()) == 0) return status;
  X86Context current;
  if (!process.runtime()->get_context(process.runtime()->current_thread_id(), &current)) [[unlikely]] return status;
  ExceptionInfo info;
  info.code = kStatusInvalidHandle;
  uint64_t entry_at = 0;
  if (raise_service_exception(process, current, info, status, &entry_at) != kStatusSuccess) [[unlikely]] return status;
  process.request_context_restore(entry_at, false, true);
  return status;
}

// NtDelayExecution(BOOLEAN Alertable, PLARGE_INTEGER DelayInterval): negative = relative, in 100 ns units; positive = an absolute system time.
uint32_t nt_delay_execution(Process& process, const SyscallRequest& r) {
  uint64_t raw = 0;
  if (!process.read_user_u64(r.args[1], &raw)) return kStatusAccessViolation;
  uint64_t units = 0;
  if (int64_t(raw) < 0) {
    units = uint64_t(0) - raw;
  } else {
    const uint64_t now = nt_time_now(process);
    units = raw > now ? raw - now : 0;
  }
  const uint64_t nanoseconds = units > ~uint64_t{0} / 100 ? ~uint64_t{0} : units * 100;
  if (process.runtime()) return windowsabi::delay_execution(process, nanoseconds, (r.args[0] & 0xFF) != 0);      // (alertable: an APC may end it)
  process.block_sleep(nanoseconds);
  return kStatusSuccess;
}

// NtQueryTimerResolution(PULONG Minimum, PULONG Maximum, PULONG Current) and NtSetTimerResolution(ULONG Desired, BOOLEAN Set, PULONG Current): the system's clock ticks
// are a 10 ms scheduler tick with a finer clock. A program may ask for a period between the maximum (finest) and the minimum (coarsest) resolution; the current
// resolution is the finest of what was asked for (one request per program, replaced by the next, taken back with Set = FALSE) and the system's own 10 ms.
constexpr uint32_t kTimerMinimum = 156250, kTimerMaximum = 10000, kTimerInitial = 10000, kStatusTimerResolutionNotSet = 0xC0000245u;
struct TimerRequests {
  static constexpr uint32_t kSlots = 32;
  uint64_t pid[kSlots] = {};
  uint32_t value[kSlots] = {};
  uint8_t lock = 0;
};
TimerRequests g_timer_requests;
struct TimerRequestsLock {      // (a few instructions long; it spins without masking interrupts)
  TimerRequestsLock() {
    while (__atomic_exchange_n(&g_timer_requests.lock, 1, __ATOMIC_ACQUIRE)) {
      while (__atomic_load_n(&g_timer_requests.lock, __ATOMIC_RELAXED)) kernel::cpu_relax();   // (a plain load while it is held: no line bouncing)
    }
  }
  ~TimerRequestsLock() { __atomic_store_n(&g_timer_requests.lock, 0, __ATOMIC_RELEASE); }
};
uint32_t current_timer_resolution() {      // (with the lock held)
  uint32_t best = kTimerInitial;
  for (uint32_t i = 0; i < TimerRequests::kSlots; ++i) if (g_timer_requests.value[i] != 0 && g_timer_requests.value[i] < best) best = g_timer_requests.value[i];
  return best;
}

uint32_t nt_query_timer_resolution(Process& process, const SyscallRequest& r) {
  uint32_t current = 0;
  { TimerRequestsLock lock; current = current_timer_resolution(); }
  const uint32_t values[3] = {kTimerMinimum, kTimerMaximum, current};
  for (uint32_t i = 0; i < 3; ++i) if (r.args[i] == 0) return kStatusAccessViolation;
  for (uint32_t i = 0; i < 3; ++i) {
    uint8_t raw[4] = {uint8_t(values[i]), uint8_t(values[i] >> 8), uint8_t(values[i] >> 16), uint8_t(values[i] >> 24)};
    if (!process.write_user(r.args[i], ConstByteView(raw, 4))) return kStatusAccessViolation;
  }
  return kStatusSuccess;
}
uint32_t nt_set_timer_resolution(Process& process, const SyscallRequest& r) {
  if (r.args[2] == 0) return kStatusAccessViolation;
  uint32_t desired = uint32_t(r.args[0]), current = 0, status = kStatusSuccess;
  const bool set = (r.args[1] & 0xFF) != 0;
  {
    TimerRequestsLock lock;
    uint32_t slot = TimerRequests::kSlots, free_slot = TimerRequests::kSlots;
    for (uint32_t i = 0; i < TimerRequests::kSlots; ++i) {
      if (g_timer_requests.value[i] != 0 && g_timer_requests.pid[i] == process.id()) slot = i;
      if (g_timer_requests.value[i] == 0 && free_slot == TimerRequests::kSlots) free_slot = i;
    }
    if (set) {
      if (desired < kTimerMaximum) desired = kTimerMaximum;
      if (desired > kTimerMinimum) desired = kTimerMinimum;
      if (slot == TimerRequests::kSlots) slot = free_slot;
      if (slot != TimerRequests::kSlots) { g_timer_requests.pid[slot] = process.id(); g_timer_requests.value[slot] = desired; }
    } else if (slot == TimerRequests::kSlots) {
      status = kStatusTimerResolutionNotSet;
    } else {
      g_timer_requests.value[slot] = 0;
    }
    current = current_timer_resolution();
  }
  return process.write_user_u32(r.args[2], current) ? status : kStatusAccessViolation;
}

// NtQueryPerformanceCounter(PLARGE_INTEGER Counter, PLARGE_INTEGER Frequency): 100 ns ticks, so the frequency is 10 MHz.
uint32_t nt_query_performance_counter(Process& process, const SyscallRequest& r) {
  uint64_t counter = 0;
  if (!performance_counter_from_tsc(&counter)) counter = process.host().monotonic_ns() / 100;      // (the counter ntdll reads in user mode, where the kernel set its rate)
  if (r.args[0] == 0 || !process.write_user_u64(r.args[0], counter)) return kStatusAccessViolation;
  if (r.args[1] != 0 && !process.write_user_u64(r.args[1], 10000000ull)) return kStatusAccessViolation;
  return kStatusSuccess;
}

bool is_wrapped_service(uint64_t number) { return (number & ~uint64_t{0xFFFF}) == kWindowsWrappedServiceFlag && (number & 0xFFFF) < kWindowsServiceCount; }

bool is_service(uint64_t number) { return number < kWindowsServiceCount || (number >= kWin32kServiceBase && number < kWin32kServiceEnd); }

}  // namespace

class WindowsSyscalls final : public ISyscallInterface {
 public:
  SyscallAbi abi() const override { return SyscallAbi::Windows; }
  UserArch arch() const override { return UserArch::X86_64; }

  // The calls that waited in the kernel and finished since (the answer of another thread, another program, the end of a handle) are applied to this program's memory before
  // the call begins and once it is over, so that whatever the program looks at next is there.
  uint64_t dispatch(Process& process, const SyscallRequest& r) const override {
    if (is_wrapped_service(r.number)) return nt_tcos_wrapped(process, r);      // (only on to ntdll's C function: no service of the kernel runs)
    windowsabi::io_reap_if_needed(process);
    const uint64_t result = dispatch_service(process, r);
    // An alertable wait that ended with STATUS_USER_APC: the APC is delivered as the service returns (Windows' KiDeliverApc on the way out of the wait). (Not for
    // the window manager's services, whose results are no NTSTATUS - nor NtCallbackReturn, which answers what such a service did.)
    if (uint32_t(result) == 0xC0u && !(r.number >= kWin32kServiceBase && r.number < kWin32kServiceEnd) && r.number != uint64_t(WindowsSyscallNumber::NtCallbackReturn))
      process.request_user_apcs(true);
    count_io(process, r, result);
    windowsabi::io_reap_if_needed(process);
    return result;
  }

  // The I/O counters of the program (ProcessIoCounters): a read, a write, or another request of a file or device (its information, a control code, a directory,
  // a lock, a flush, an open). The bytes are those of a read or write that completed at the call (its IO_STATUS_BLOCK.Information).
  static void count_io(Process& process, const SyscallRequest& r, uint64_t result) {
    if (r.number > 0xFFFFFFFFu) [[unlikely]] return;
    Process::IoCounters& io = process.io_counters;
    const bool read = static_cast<WindowsSyscallNumber>(r.number) == WindowsSyscallNumber::NtReadFile;
    switch (static_cast<WindowsSyscallNumber>(r.number)) {
      case WindowsSyscallNumber::NtReadFile:
      case WindowsSyscallNumber::NtWriteFile: {
        Process::count(read ? io.read_operations : io.write_operations, 1);
        uint64_t moved = 0;
        if (uint32_t(result) == 0 && r.args[4] != 0 && process.read_user_u64(r.args[4] + 8, &moved)) Process::count(read ? io.read_bytes : io.write_bytes, moved);
        return;
      }
      case WindowsSyscallNumber::NtDeviceIoControlFile:
      case WindowsSyscallNumber::NtFsControlFile: {      // (the bytes a control request returned: its IO_STATUS_BLOCK, the fifth argument as for a read)
        Process::count(io.other_operations, 1);
        uint64_t moved = 0;
        if (uint32_t(result) == 0 && r.args[4] != 0 && process.read_user_u64(r.args[4] + 8, &moved)) Process::count(io.other_bytes, moved);
        return;
      }
      case WindowsSyscallNumber::NtCreateFile: case WindowsSyscallNumber::NtOpenFile: case WindowsSyscallNumber::NtQueryInformationFile:
      case WindowsSyscallNumber::NtSetInformationFile: case WindowsSyscallNumber::NtQueryDirectoryFile: case WindowsSyscallNumber::NtQueryVolumeInformationFile:
      case WindowsSyscallNumber::NtFlushBuffersFile: case WindowsSyscallNumber::NtLockFile: case WindowsSyscallNumber::NtUnlockFile: case WindowsSyscallNumber::NtNotifyChangeDirectoryFile:
        Process::count(io.other_operations, 1);
        return;
      default: return;
    }
  }

  uint64_t dispatch_service(Process& process, const SyscallRequest& r) const {
    if (r.number > 0xFFFFFFFFu) return kStatusInvalidSystemService;
    refresh_shared_user_data(process.host());
    if (IProcessRuntime* runtime = process.runtime()) note_shared_user_data_memory(*runtime);
    switch (static_cast<WindowsSyscallNumber>(r.number)) {
      case WindowsSyscallNumber::NtCancelIoFile: return windowsabi::nt_cancel_io_file(process, r);
      case WindowsSyscallNumber::NtCancelIoFileEx: return windowsabi::nt_cancel_io_file_ex(process, r);
      case WindowsSyscallNumber::NtSetIoCompletion: return windowsabi::nt_set_io_completion(process, r);
      case WindowsSyscallNumber::NtSetIoCompletionEx: return windowsabi::nt_set_io_completion_ex(process, r);
      case WindowsSyscallNumber::NtRemoveIoCompletion: return windowsabi::nt_remove_io_completion(process, r);
      case WindowsSyscallNumber::NtRemoveIoCompletionEx: return windowsabi::nt_remove_io_completion_ex(process, r);
      case WindowsSyscallNumber::NtQueryIoCompletion: return windowsabi::nt_query_io_completion(process, r);
      case WindowsSyscallNumber::NtReadFile: windowsabi::note_read_buffer(process, r); return windowsabi::nt_read_file(process, r);
      case WindowsSyscallNumber::NtWriteFile: return windowsabi::nt_write_file(process, r);
      case WindowsSyscallNumber::NtClose: return nt_close_raising(process, r);
      case WindowsSyscallNumber::NtCreateFile: return windowsabi::nt_create_file(process, r);
      case WindowsSyscallNumber::NtOpenFile: return windowsabi::nt_open_file(process, r);
      case WindowsSyscallNumber::NtQueryInformationFile: return windowsabi::nt_query_information_file(process, r);
      case WindowsSyscallNumber::NtSetInformationFile: return windowsabi::nt_set_information_file(process, r);
      case WindowsSyscallNumber::NtQueryDirectoryFile: return windowsabi::nt_query_directory_file(process, r);
      case WindowsSyscallNumber::NtQueryAttributesFile: return windowsabi::nt_query_attributes_file(process, r);
      case WindowsSyscallNumber::NtDeleteFile: return windowsabi::nt_delete_file(process, r);
      case WindowsSyscallNumber::NtFlushBuffersFile: return windowsabi::nt_flush_buffers_file(process, r);
      case WindowsSyscallNumber::NtQueryVolumeInformationFile: return windowsabi::nt_query_volume_information_file(process, r);
      case WindowsSyscallNumber::NtQueryPerformanceCounter: return nt_query_performance_counter(process, r);
      case WindowsSyscallNumber::NtQueryVirtualMemory: return windowsabi::nt_query_virtual_memory(process, r);
      case WindowsSyscallNumber::NtQueryInformationProcess: return windowsabi::nt_query_information_process(process, r);
      case WindowsSyscallNumber::NtGetCurrentProcessorNumber: return process.runtime() ? process.runtime()->current_processor() : 0;
      case WindowsSyscallNumber::NtLoadModule: return windowsabi::nt_load_module(process, r);
      case WindowsSyscallNumber::NtQueueApcThread: return windowsabi::nt_queue_apc_thread(process, r);
      case WindowsSyscallNumber::NtTestAlert: return windowsabi::nt_test_alert(process, r);
      case WindowsSyscallNumber::NtSignalAndWaitForSingleObject: return windowsabi::nt_signal_and_wait(process, r);
      case WindowsSyscallNumber::NtCreateTimer: return windowsabi::nt_create_timer(process, r);
      case WindowsSyscallNumber::NtOpenTimer: return windowsabi::nt_open_timer(process, r);
      case WindowsSyscallNumber::NtSetTimer: return windowsabi::nt_set_timer(process, r);
      case WindowsSyscallNumber::NtCancelTimer: return windowsabi::nt_cancel_timer(process, r);
      case WindowsSyscallNumber::NtQueryTimer: return windowsabi::nt_query_timer(process, r);
      case WindowsSyscallNumber::NtQueryTimerResolution: return nt_query_timer_resolution(process, r);
      case WindowsSyscallNumber::NtSetTimerResolution: return nt_set_timer_resolution(process, r);
      case WindowsSyscallNumber::NtOpenThread: return windowsabi::nt_open_thread(process, r);
      case WindowsSyscallNumber::NtOpenProcess: return windowsabi::nt_open_process(process, r);
      case WindowsSyscallNumber::NtCreateSection: return windowsabi::nt_create_section(process, r);
      case WindowsSyscallNumber::NtQuerySection: return windowsabi::nt_query_section(process, r);
      case WindowsSyscallNumber::NtOpenSection: return windowsabi::nt_open_section(process, r);
      case WindowsSyscallNumber::NtMapViewOfSection: return windowsabi::nt_map_view_of_section(process, r);
      case WindowsSyscallNumber::NtMapViewOfSectionEx: return windowsabi::nt_map_view_of_section_ex(process, r);
      case WindowsSyscallNumber::NtUnmapViewOfSection: return windowsabi::nt_unmap_view_of_section(process, r);
      case WindowsSyscallNumber::NtAreMappedFilesTheSame: return windowsabi::nt_are_mapped_files_the_same(process, r);
      // NtCallbackReturn(Result, ResultLength, Status) ends a call of the kernel into user mode (KiUserCallbackDispatcher): the window manager's calls of window
      // procedures and hooks. STATUS_NO_CALLBACK_ACTIVE outside one, as on Windows.
      case WindowsSyscallNumber::NtCallbackReturn: return g_win32k_callback_return ? g_win32k_callback_return(process, r) : 0xC0000258u;
      case WindowsSyscallNumber::NtFlushProcessWriteBuffers: if (process.runtime()) process.runtime()->flush_write_buffers(); return 0;
      case WindowsSyscallNumber::NtFlushVirtualMemory: return windowsabi::nt_flush_virtual_memory(process, r);
      case WindowsSyscallNumber::NtLockFile: return windowsabi::nt_lock_file(process, r);
      case WindowsSyscallNumber::NtUnlockFile: return windowsabi::nt_unlock_file(process, r);
      case WindowsSyscallNumber::NtCreateJobObject: return windowsabi::nt_create_job_object(process, r);
      case WindowsSyscallNumber::NtOpenJobObject: return windowsabi::nt_open_job_object(process, r);
      case WindowsSyscallNumber::NtAllocateReserveObject: return windowsabi::nt_allocate_reserve_object(process, r);
      case WindowsSyscallNumber::NtQueueApcThreadEx: return windowsabi::nt_queue_apc_thread_ex(process, r, false);
      case WindowsSyscallNumber::NtQueueApcThreadEx2: return windowsabi::nt_queue_apc_thread_ex(process, r, true);
      case WindowsSyscallNumber::NtCreateKeyedEvent: return windowsabi::nt_create_keyed_event(process, r);
      case WindowsSyscallNumber::NtOpenKeyedEvent: return windowsabi::nt_open_keyed_event(process, r);
      case WindowsSyscallNumber::NtCreateIoCompletion: return windowsabi::nt_create_io_completion(process, r);
      case WindowsSyscallNumber::NtCreateDirectoryObject: return windowsabi::nt_create_directory_object(process, r);
      case WindowsSyscallNumber::NtOpenDirectoryObject: return windowsabi::nt_open_directory_object(process, r);
      case WindowsSyscallNumber::NtQueryDirectoryObject: return windowsabi::nt_query_directory_object(process, r);
      case WindowsSyscallNumber::NtCreateSymbolicLinkObject: return windowsabi::nt_create_symbolic_link_object(process, r);
      case WindowsSyscallNumber::NtOpenSymbolicLinkObject: return windowsabi::nt_open_symbolic_link_object(process, r);
      case WindowsSyscallNumber::NtQuerySymbolicLinkObject: return windowsabi::nt_query_symbolic_link_object(process, r);
      case WindowsSyscallNumber::NtOpenIoCompletion: return windowsabi::nt_open_io_completion(process, r);
      case WindowsSyscallNumber::NtAssignProcessToJobObject: return windowsabi::nt_assign_process_to_job_object(process, r);
      case WindowsSyscallNumber::NtTerminateJobObject: return windowsabi::nt_terminate_job_object(process, r);
      case WindowsSyscallNumber::NtQueryInformationJobObject: return windowsabi::nt_query_information_job_object(process, r);
      case WindowsSyscallNumber::NtSetInformationJobObject: return windowsabi::nt_set_information_job_object(process, r);
      case WindowsSyscallNumber::NtIsProcessInJob: return windowsabi::nt_is_process_in_job(process, r);
      case WindowsSyscallNumber::NtCreatePipe: return windowsabi::nt_create_pipe(process, r);
      case WindowsSyscallNumber::NtCreateNamedPipeFile: return windowsabi::nt_create_named_pipe_file(process, r);
      case WindowsSyscallNumber::NtDeviceIoControlFile: return windowsabi::nt_device_io_control_file(process, r);
      case WindowsSyscallNumber::NtDebugActiveProcess: return windowsabi::nt_debug_active_process(process, r);
      case WindowsSyscallNumber::NtRemoveProcessDebug: return windowsabi::nt_remove_process_debug(process, r);
      case WindowsSyscallNumber::NtWaitForDebugEvent: return windowsabi::nt_wait_for_debug_event(process, r);
      case WindowsSyscallNumber::NtDebugContinue: return windowsabi::nt_debug_continue(process, r);
      case WindowsSyscallNumber::NtSetInformationDebugObject: return windowsabi::nt_set_information_debug_object(process, r);
      case WindowsSyscallNumber::NtCreateDebugObject: return windowsabi::nt_create_debug_object(process, r);
      case WindowsSyscallNumber::NtSuspendProcess: return windowsabi::nt_suspend_resume_process(process, r, true);
      case WindowsSyscallNumber::NtResumeProcess: return windowsabi::nt_suspend_resume_process(process, r, false);
      case WindowsSyscallNumber::NtTcosDebugException: return windowsabi::nt_tcos_debug_exception(process, r);
      case WindowsSyscallNumber::NtTcosLinkModules: return windowsabi::nt_link_modules(process, r);
      case WindowsSyscallNumber::NtTcosToken: return windowsabi::nt_tcos_token(process, r);
      case WindowsSyscallNumber::NtTcosAccessCheck: return windowsabi::nt_tcos_access_check(process, r);
      case WindowsSyscallNumber::NtTcosCommonDialog: return windowsabi::nt_tcos_common_dialog(process, r);
      case WindowsSyscallNumber::NtTcosCrypto: return windowsabi::nt_tcos_crypto(process, r);
      case WindowsSyscallNumber::NtTcosDwm: {      // the desktop window manager's service (dwmapi.dll): it is win32k's, so without win32k it is not there
        bool handled = false;
        if (g_win32k_dispatch) { const uint64_t result = g_win32k_dispatch(process, r, &handled); if (handled) return result; }
        return kStatusNotImplemented;
      }
      case WindowsSyscallNumber::NtTcosFont: return windowsabi::nt_tcos_font(process, r);
      case WindowsSyscallNumber::NtTcosOpenGl: return windowsabi::nt_tcos_opengl(process, r);
      case WindowsSyscallNumber::NtTcosAudio: return windowsabi::nt_tcos_audio(process, r);
      case WindowsSyscallNumber::NtTcosCabinet: return windowsabi::nt_tcos_cabinet(process, r);
      case WindowsSyscallNumber::NtTcosGamepad: return windowsabi::nt_tcos_gamepad(process, r);
      case WindowsSyscallNumber::NtTcosVirtGpu: return windowsabi::nt_tcos_virtgpu(process, r);
      case WindowsSyscallNumber::NtCancelSynchronousIoFile: return windowsabi::nt_cancel_synchronous_io_file(process, r);
      case WindowsSyscallNumber::NtFsControlFile: return windowsabi::nt_fs_control_file(process, r);
      case WindowsSyscallNumber::NtQueryObject: return windowsabi::nt_query_object(process, r);
      case WindowsSyscallNumber::NtSetInformationObject: return windowsabi::nt_set_information_object(process, r);
      case WindowsSyscallNumber::NtCompareObjects: return windowsabi::nt_compare_objects(process, r);
      case WindowsSyscallNumber::NtReleaseModule: return windowsabi::nt_release_module(process, r);
      case WindowsSyscallNumber::NtUnloadModule: return windowsabi::nt_unload_module(process, r);
      case WindowsSyscallNumber::NtSetInformationProcess: return windowsabi::nt_set_information_process(process, r);
      case WindowsSyscallNumber::NtSetInformationThread: return windowsabi::nt_set_information_thread(process, r);
      case WindowsSyscallNumber::NtQuerySystemInformation: return windowsabi::nt_query_system_information(process, r);
      case WindowsSyscallNumber::NtQuerySystemInformationEx: return windowsabi::nt_query_system_information_ex(process, r);
      case WindowsSyscallNumber::NtContinue: return nt_continue(process, r);
      case WindowsSyscallNumber::NtContinueEx: return nt_continue_ex(process, r);
      case WindowsSyscallNumber::NtCreateThreadEx: return windowsabi::nt_create_thread_ex(process, r);
      case WindowsSyscallNumber::NtTerminateThread: return windowsabi::nt_terminate_thread(process, r);
      case WindowsSyscallNumber::NtWaitForSingleObject: return windowsabi::nt_wait_for_single_object(process, r);
      case WindowsSyscallNumber::NtResumeThread: return windowsabi::nt_resume_thread(process, r);
      case WindowsSyscallNumber::NtQueryInformationThread: return windowsabi::nt_query_information_thread(process, r);
      case WindowsSyscallNumber::NtCreateEvent: return windowsabi::nt_create_event(process, r);
      case WindowsSyscallNumber::NtOpenEvent: return windowsabi::nt_open_event(process, r);
      case WindowsSyscallNumber::NtSetEvent: return windowsabi::nt_set_event(process, r);
      case WindowsSyscallNumber::NtResetEvent: return windowsabi::nt_reset_event(process, r);
      case WindowsSyscallNumber::NtPulseEvent: return windowsabi::nt_pulse_event(process, r);
      case WindowsSyscallNumber::NtCreateMutant: return windowsabi::nt_create_mutant(process, r);
      case WindowsSyscallNumber::NtOpenMutant: return windowsabi::nt_open_mutant(process, r);
      case WindowsSyscallNumber::NtReleaseMutant: return windowsabi::nt_release_mutant(process, r);
      case WindowsSyscallNumber::NtCreateSemaphore: return windowsabi::nt_create_semaphore(process, r);
      case WindowsSyscallNumber::NtOpenSemaphore: return windowsabi::nt_open_semaphore(process, r);
      case WindowsSyscallNumber::NtReleaseSemaphore: return windowsabi::nt_release_semaphore(process, r);
      case WindowsSyscallNumber::NtWaitForMultipleObjects: return windowsabi::nt_wait_for_multiple_objects(process, r);
      case WindowsSyscallNumber::NtDuplicateObject: return windowsabi::nt_duplicate_object(process, r);
      case WindowsSyscallNumber::NtSuspendThread: return windowsabi::nt_suspend_thread(process, r);
      case WindowsSyscallNumber::NtGetContextThread: return windowsabi::nt_get_context_thread(process, r);
      case WindowsSyscallNumber::NtCreateUserProcess: return windowsabi::nt_create_user_process(process, r);
      case WindowsSyscallNumber::NtSetContextThread: return windowsabi::nt_set_context_thread(process, r);
      case WindowsSyscallNumber::NtRaiseException: return nt_raise_exception_final(process, r);
      case WindowsSyscallNumber::NtTerminateProcess:
        if (r.args[0] == 0) return windowsabi::terminate_other_threads(process, uint32_t(r.args[1]));
        if (r.args[0] != kCurrentProcess) {      // a process this one created
          bool handled = false;
          const uint32_t status = windowsabi::terminate_process_handle(process, r.args[0], uint32_t(r.args[1]), &handled);
          return status;
        }
        process.terminate(uint32_t(r.args[1]));
        return kStatusSuccess;
      case WindowsSyscallNumber::NtYieldExecution: process.block_yield(); return kStatusSuccess;
      case WindowsSyscallNumber::NtDelayExecution: return nt_delay_execution(process, r);
      case WindowsSyscallNumber::NtQuerySystemTime: return nt_query_system_time(process, r);
      case WindowsSyscallNumber::NtConvertBetweenAuxiliaryCounterAndPerformanceCounter: return (r.args[1] == 0 || r.args[2] == 0) ? 0xC0000005u : 0xC00000BBu;      // no auxiliary counter: STATUS_NOT_SUPPORTED
      case WindowsSyscallNumber::NtAllocateVirtualMemory: return windowsabi::nt_allocate_virtual_memory(process, r);
      case WindowsSyscallNumber::NtAllocateVirtualMemoryEx: return windowsabi::nt_allocate_virtual_memory_ex(process, r);
      case WindowsSyscallNumber::NtGetWriteWatch: return windowsabi::nt_get_write_watch(process, r);
      case WindowsSyscallNumber::NtResetWriteWatch: return windowsabi::nt_reset_write_watch(process, r);
      case WindowsSyscallNumber::NtSetInformationVirtualMemory: return windowsabi::nt_set_information_virtual_memory(process, r);
      case WindowsSyscallNumber::NtAlertThreadByThreadId: return windowsabi::nt_alert_thread_by_thread_id(process, r);
      case WindowsSyscallNumber::NtWaitForAlertByThreadId: return windowsabi::nt_wait_for_alert_by_thread_id(process, r);
      case WindowsSyscallNumber::NtFreeVirtualMemory: return windowsabi::nt_free_virtual_memory(process, r);
      case WindowsSyscallNumber::NtProtectVirtualMemory: return windowsabi::nt_protect_virtual_memory(process, r);
      case WindowsSyscallNumber::NtReadVirtualMemory: return windowsabi::nt_read_virtual_memory(process, r);
      case WindowsSyscallNumber::NtWriteVirtualMemory: return windowsabi::nt_write_virtual_memory(process, r);
      case WindowsSyscallNumber::NtCreateSymbolicLink: return windowsabi::nt_create_symbolic_link(process, r);
      case WindowsSyscallNumber::NtCreateSocket: return windowsabi::nt_create_socket(process, r);
      case WindowsSyscallNumber::NtBindSocket: return windowsabi::nt_bind_socket(process, r);
      case WindowsSyscallNumber::NtConnectSocket: return windowsabi::nt_connect_socket(process, r);
      case WindowsSyscallNumber::NtListenSocket: return windowsabi::nt_listen_socket(process, r);
      case WindowsSyscallNumber::NtAcceptSocket: return windowsabi::nt_accept_socket(process, r);
      case WindowsSyscallNumber::NtSendSocket: return windowsabi::nt_send_socket(process, r);
      case WindowsSyscallNumber::NtReceiveSocket: return windowsabi::nt_receive_socket(process, r);
      case WindowsSyscallNumber::NtSocketControl: return windowsabi::nt_socket_control(process, r);
      case WindowsSyscallNumber::NtSelectSockets: return windowsabi::nt_select_sockets(process, r);
      case WindowsSyscallNumber::NtCreateChangeNotification: return windowsabi::nt_create_change_notification(process, r);
      case WindowsSyscallNumber::NtCreateMailslotFile: return windowsabi::nt_create_mailslot_file(process, r);
      case WindowsSyscallNumber::NtCreateKey: return windowsabi::nt_create_key(process, r);
      case WindowsSyscallNumber::NtOpenKey: return windowsabi::nt_open_key(process, r);
      case WindowsSyscallNumber::NtOpenKeyEx: return windowsabi::nt_open_key_ex(process, r);
      case WindowsSyscallNumber::NtQueryKey: return windowsabi::nt_query_key(process, r);
      case WindowsSyscallNumber::NtEnumerateKey: return windowsabi::nt_enumerate_key(process, r);
      case WindowsSyscallNumber::NtEnumerateValueKey: return windowsabi::nt_enumerate_value_key(process, r);
      case WindowsSyscallNumber::NtQueryValueKey: return windowsabi::nt_query_value_key(process, r);
      case WindowsSyscallNumber::NtSetValueKey: return windowsabi::nt_set_value_key(process, r);
      case WindowsSyscallNumber::NtDeleteKey: return windowsabi::nt_delete_key(process, r);
      case WindowsSyscallNumber::NtDeleteValueKey: return windowsabi::nt_delete_value_key(process, r);
      case WindowsSyscallNumber::NtShutdownSystem: return windowsabi::nt_shutdown_system(process, r);
      case WindowsSyscallNumber::NtFlushKey: return windowsabi::nt_flush_key(process, r);
      case WindowsSyscallNumber::NtAlertThread: return windowsabi::nt_alert_thread(process, r);
      case WindowsSyscallNumber::NtAlertResumeThread: return windowsabi::nt_alert_resume_thread(process, r);
      case WindowsSyscallNumber::NtWaitForKeyedEvent: return windowsabi::nt_wait_for_keyed_event(process, r);
      case WindowsSyscallNumber::NtReleaseKeyedEvent: return windowsabi::nt_release_keyed_event(process, r);
      case WindowsSyscallNumber::NtClearEvent: return windowsabi::nt_clear_event(process, r);
      case WindowsSyscallNumber::NtQueryEvent: return windowsabi::nt_query_event(process, r);
      case WindowsSyscallNumber::NtQueryMutant: return windowsabi::nt_query_mutant(process, r);
      case WindowsSyscallNumber::NtQuerySemaphore: return windowsabi::nt_query_semaphore(process, r);
      case WindowsSyscallNumber::NtSetEventBoostPriority: return windowsabi::nt_set_event_boost_priority(process, r);
      case WindowsSyscallNumber::NtGetCurrentProcessorNumberEx: return windowsabi::nt_get_current_processor_number_ex(process, r);
      case WindowsSyscallNumber::NtQueryDefaultLocale: return windowsabi::nt_query_default_locale(process, r);
      case WindowsSyscallNumber::NtSetDefaultLocale: return windowsabi::nt_set_default_locale(process, r);
      case WindowsSyscallNumber::NtQueryDefaultUILanguage: return windowsabi::nt_query_default_ui_language(process, r);
      case WindowsSyscallNumber::NtSetDefaultUILanguage: return windowsabi::nt_set_default_ui_language(process, r);
      case WindowsSyscallNumber::NtQueryInstallUILanguage: return windowsabi::nt_query_install_ui_language(process, r);
      case WindowsSyscallNumber::NtIsUILanguageComitted: case WindowsSyscallNumber::NtFlushInstallUILanguage: case WindowsSyscallNumber::NtFlushInstructionCache:
      case WindowsSyscallNumber::NtFlushWriteBuffer: case WindowsSyscallNumber::NtSetDebugFilterState: case WindowsSyscallNumber::NtSetIntervalProfile:
      case WindowsSyscallNumber::NtLockVirtualMemory: case WindowsSyscallNumber::NtUnlockVirtualMemory: case WindowsSyscallNumber::NtCloseObjectAuditAlarm:
      case WindowsSyscallNumber::NtDeleteObjectAuditAlarm: case WindowsSyscallNumber::NtOpenObjectAuditAlarm: case WindowsSyscallNumber::NtPrivilegeObjectAuditAlarm:
      case WindowsSyscallNumber::NtPrivilegedServiceAuditAlarm: case WindowsSyscallNumber::NtDisplayString: case WindowsSyscallNumber::NtSetDefaultHardErrorPort:
      case WindowsSyscallNumber::NtTraceEvent: case WindowsSyscallNumber::NtDisableLastKnownGood: case WindowsSyscallNumber::NtEnableLastKnownGood:
        return windowsabi::nt_succeed(process, r);
      case WindowsSyscallNumber::NtQueryDebugFilterState: case WindowsSyscallNumber::NtQueryIntervalProfile: return windowsabi::nt_query_interval_profile(process, r);
      case WindowsSyscallNumber::NtAllocateUuids: return windowsabi::nt_allocate_uuids(process, r);
      case WindowsSyscallNumber::NtSetUuidSeed: return windowsabi::nt_set_uuid_seed(process, r);
      case WindowsSyscallNumber::NtPowerInformation: return windowsabi::nt_power_information(process, r);
      case WindowsSyscallNumber::NtSetThreadExecutionState: return windowsabi::nt_set_thread_execution_state(process, r);
      case WindowsSyscallNumber::NtRaiseHardError: return windowsabi::nt_raise_hard_error(process, r);
      case WindowsSyscallNumber::NtMakeTemporaryObject: return windowsabi::nt_make_object_temporary(process, r);
      case WindowsSyscallNumber::NtMakePermanentObject: return windowsabi::nt_make_object_permanent(process, r);
      case WindowsSyscallNumber::NtSetSystemInformation: return windowsabi::nt_set_system_information(process, r);
      // NtSetLdtEntries: x64 Windows has no local descriptor tables, for 64-bit programs or WoW64 ones, and says STATUS_NOT_IMPLEMENTED; so does this OS.
      case WindowsSyscallNumber::NtSetLdtEntries: return 0xC0000002u;
      // NtSystemDebugControl talks to the kernel debugger; there is none attached to this kernel: STATUS_DEBUGGER_INACTIVE, as Windows answers then.
      case WindowsSyscallNumber::NtSystemDebugControl: return 0xC0000354u;
      case WindowsSyscallNumber::NtSetSystemTime: case WindowsSyscallNumber::NtLoadDriver: case WindowsSyscallNumber::NtUnloadDriver:
      case WindowsSyscallNumber::NtInitiatePowerAction: case WindowsSyscallNumber::NtSetSystemPowerState:
      case WindowsSyscallNumber::NtCreatePagingFile:
        return windowsabi::nt_privilege_not_held(process, r);
      case WindowsSyscallNumber::NtCreatePort: case WindowsSyscallNumber::NtCreateWaitablePort: return windowsabi::nt_create_port(process, r);
      case WindowsSyscallNumber::NtConnectPort: return windowsabi::nt_connect_port(process, r, false);
      case WindowsSyscallNumber::NtSecureConnectPort: return windowsabi::nt_connect_port(process, r, true);
      case WindowsSyscallNumber::NtListenPort: return windowsabi::nt_listen_port(process, r);
      case WindowsSyscallNumber::NtAcceptConnectPort: return windowsabi::nt_accept_connect_port(process, r);
      case WindowsSyscallNumber::NtCompleteConnectPort: return windowsabi::nt_complete_connect_port(process, r);
      case WindowsSyscallNumber::NtRequestPort: return windowsabi::nt_request_port(process, r);
      case WindowsSyscallNumber::NtRequestWaitReplyPort: return windowsabi::nt_request_wait_reply_port(process, r);
      case WindowsSyscallNumber::NtReplyPort: return windowsabi::nt_reply_port(process, r);
      case WindowsSyscallNumber::NtReplyWaitReceivePort: return windowsabi::nt_reply_wait_receive_port(process, r, false);
      case WindowsSyscallNumber::NtReplyWaitReceivePortEx: return windowsabi::nt_reply_wait_receive_port(process, r, true);
      case WindowsSyscallNumber::NtReplyWaitReplyPort: return windowsabi::nt_reply_wait_reply_port(process, r);
      case WindowsSyscallNumber::NtQueryInformationPort: return windowsabi::nt_query_information_port(process, r);
      case WindowsSyscallNumber::NtRegisterThreadTerminatePort: return windowsabi::nt_register_thread_terminate_port(process, r);
      case WindowsSyscallNumber::NtAlpcCreatePort: return windowsabi::nt_alpc_create_port(process, r);
      case WindowsSyscallNumber::NtAlpcConnectPort: return windowsabi::nt_alpc_connect_port(process, r);
      case WindowsSyscallNumber::NtAlpcAcceptConnectPort: return windowsabi::nt_alpc_accept_connect_port(process, r);
      case WindowsSyscallNumber::NtAlpcSendWaitReceivePort: return windowsabi::nt_alpc_send_wait_receive_port(process, r);
      case WindowsSyscallNumber::NtAlpcDisconnectPort: return windowsabi::nt_alpc_disconnect_port(process, r);
      case WindowsSyscallNumber::NtAlpcQueryInformation: return windowsabi::nt_alpc_query_information(process, r);
      case WindowsSyscallNumber::NtAlpcSetInformation: return windowsabi::nt_alpc_set_information(process, r);
      case WindowsSyscallNumber::NtAlpcCancelMessage: case WindowsSyscallNumber::NtAlpcCreateSecurityContext: case WindowsSyscallNumber::NtAlpcDeleteSecurityContext:
      case WindowsSyscallNumber::NtAlpcRevokeSecurityContext: return windowsabi::nt_alpc_validate_port(process, r);
      case WindowsSyscallNumber::NtCreateWnfStateName: return windowsabi::nt_create_wnf_state_name(process, r);
      case WindowsSyscallNumber::NtUpdateWnfStateData: return windowsabi::nt_update_wnf_state_data(process, r);
      case WindowsSyscallNumber::NtQueryWnfStateData: return windowsabi::nt_query_wnf_state_data(process, r);
      case WindowsSyscallNumber::NtDeleteWnfStateData: return windowsabi::nt_delete_wnf_state_data(process, r);
      case WindowsSyscallNumber::NtDeleteWnfStateName: return windowsabi::nt_delete_wnf_state_name(process, r);
      case WindowsSyscallNumber::NtQueryWnfStateNameInformation: return windowsabi::nt_query_wnf_state_name_information(process, r);
      case WindowsSyscallNumber::NtGetNextThread: return windowsabi::nt_get_next_thread(process, r);
      case WindowsSyscallNumber::NtGetNextProcess: return windowsabi::nt_get_next_process(process, r);
      case WindowsSyscallNumber::NtQueryLicenseValue: return windowsabi::nt_query_license_value(process, r);
      case WindowsSyscallNumber::NtQueryEaFile: return windowsabi::nt_query_ea_file(process, r);
      case WindowsSyscallNumber::NtSetEaFile: return windowsabi::nt_set_ea_file(process, r);
      case WindowsSyscallNumber::NtQueryQuotaInformationFile: case WindowsSyscallNumber::NtSetQuotaInformationFile: return 0xC00000BBu;
      case WindowsSyscallNumber::NtSetVolumeInformationFile: case WindowsSyscallNumber::NtSetInformationSymbolicLink: return 0xC00000BBu;
      case WindowsSyscallNumber::NtThawRegistry: case WindowsSyscallNumber::NtInitializeRegistry:      // hives are not kept in files: nothing can be loaded, saved or replaced
        return windowsabi::nt_privilege_not_held(process, r);
      case WindowsSyscallNumber::NtRenameKey: return windowsabi::nt_rename_key(process, r);
      case WindowsSyscallNumber::NtQueryMultipleValueKey: return windowsabi::nt_query_multiple_value_key(process, r);
      case WindowsSyscallNumber::NtSetInformationKey: return windowsabi::nt_set_information_key(process, r);
      case WindowsSyscallNumber::NtNotifyChangeKey: return windowsabi::nt_notify_change_key(process, r);
      case WindowsSyscallNumber::NtNotifyChangeMultipleKeys: return windowsabi::nt_notify_change_multiple_keys(process, r);
      case WindowsSyscallNumber::NtSaveKey: return windowsabi::nt_save_key(process, r);
      case WindowsSyscallNumber::NtSaveKeyEx: return windowsabi::nt_save_key_ex(process, r);
      case WindowsSyscallNumber::NtRestoreKey: return windowsabi::nt_restore_key(process, r);
      case WindowsSyscallNumber::NtReplaceKey: return windowsabi::nt_replace_key(process, r);
      case WindowsSyscallNumber::NtLoadKey: case WindowsSyscallNumber::NtLoadKey2: return windowsabi::nt_load_key(process, r);
      case WindowsSyscallNumber::NtLoadKeyEx: case WindowsSyscallNumber::NtLoadKey3: return windowsabi::nt_load_key_ex(process, r);
      case WindowsSyscallNumber::NtUnloadKey: case WindowsSyscallNumber::NtUnloadKey2: case WindowsSyscallNumber::NtUnloadKeyEx: return windowsabi::nt_unload_key(process, r);
      case WindowsSyscallNumber::NtQueryOpenSubKeys: return windowsabi::nt_query_open_sub_keys(process, r);
      case WindowsSyscallNumber::NtCompactKeys: return windowsabi::nt_compact_keys(process, r);
      case WindowsSyscallNumber::NtLockRegistryKey: return windowsabi::nt_lock_registry_key(process, r);
      case WindowsSyscallNumber::NtCreateKeyTransacted: return windowsabi::nt_create_key_transacted(process, r);
      case WindowsSyscallNumber::NtOpenKeyTransacted: case WindowsSyscallNumber::NtOpenKeyTransactedEx: return windowsabi::nt_open_key_transacted(process, r);
      case WindowsSyscallNumber::NtNotifyChangeDirectoryFile: return windowsabi::nt_notify_change_directory_file(process, r);
      // A service of the list that has no code yet answers like a real kernel does for a call it does not support; a number outside the list is no service.
      default:
        if (r.number >= kWin32kServiceBase && r.number < kWin32kServiceEnd && g_win32k_dispatch) {
          bool handled = false;
          const uint64_t result = g_win32k_dispatch(process, r, &handled);
          if (handled) return result;
        }
        process.host().unhandled_syscall(SyscallAbi::Windows, r.number); return is_service(r.number) ? kStatusNotImplemented : kStatusInvalidSystemService;
    }
  }
};

namespace {
constexpr WindowsSyscalls kInstance;
}  // namespace

const ISyscallInterface& windows_interface() { return kInstance; }

}  // namespace process
