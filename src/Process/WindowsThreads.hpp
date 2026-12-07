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
#include "Process/Process.hpp"
#include "Process/Syscall.hpp"

// The NT services for threads (WindowsSyscalls.cpp maps service numbers to these). Each returns an NTSTATUS.
namespace process::windowsabi {

// Thread ids are (counter << 20) | process id: the process a thread belongs to is its id below this, and a process object whose owner is bigger stands for a thread.
inline constexpr uint64_t kRemoteThreadIdLimit = kProcessIdLimit;

uint32_t nt_create_thread_ex(Process& p, const SyscallRequest& r);
uint32_t nt_terminate_thread(Process& p, const SyscallRequest& r);
// NtTerminateProcess(NULL, code): every thread of the process but the caller ends with `code`, and no thread can be made afterwards.
uint32_t terminate_other_threads(Process& p, uint32_t code);
uint32_t nt_resume_thread(Process& p, const SyscallRequest& r);
uint32_t nt_alert_thread(Process& p, const SyscallRequest& r);
uint32_t nt_alert_resume_thread(Process& p, const SyscallRequest& r);
uint32_t nt_suspend_thread(Process& p, const SyscallRequest& r);
uint32_t nt_get_context_thread(Process& p, const SyscallRequest& r);
uint32_t nt_set_context_thread(Process& p, const SyscallRequest& r);
// The thread has ended (for whatever reason): releases what it had and wakes whoever waits (see the .cpp).
void end_thread(Process& p, Process::ThreadRecord& record, uint32_t code);
uint32_t nt_query_information_thread(Process& p, const SyscallRequest& r);
uint32_t nt_queue_apc_thread(Process& p, const SyscallRequest& r);
// NtQueueApcThreadEx(Thread, ReserveHandle, Routine, A1, A2, A3) and NtQueueApcThreadEx2(Thread, ReserveHandle, Flags, Routine, A1, A2, A3): the reserve handle is 0, a flag value
// or a reserve object (allocated with NtAllocateReserveObject) that is in use until the APC has run.
uint32_t nt_queue_apc_thread_ex(Process& p, const SyscallRequest& r, bool with_flags);
uint32_t nt_test_alert(Process& p, const SyscallRequest& r);
// The calling thread (`thread_id`) goes back to user mode with the registers `*at`: a user APC queued for it is delivered there - a special one always, any with
// `any` (an alertable wait that ended with STATUS_USER_APC: `after_wait`, NtTestAlert, NtContinue with TestAlert). True if `*at` now enters ntdll's
// KiUserApcDispatcher. The program's lock is held.
bool deliver_user_apc(Process& p, uint64_t thread_id, X86Context* at, bool any, bool after_wait);
uint32_t nt_open_thread(Process& p, const SyscallRequest& r);
uint32_t nt_get_next_thread(Process& p, const SyscallRequest& r);
uint32_t nt_set_information_thread(Process& p, const SyscallRequest& r);
// Threads of another program (CreateRemoteThread): called on that program, with its lock held (see IProcessRuntime::remote_operation). The thread is started (or left suspended); the
// caller gets a handle to it that can be waited for.
// `commit` and `reserve`: the stack's sizes as NtCreateThreadEx takes them (0: the image's); `address_limit`: the end of the addresses the stack may lie at (0: none).
uint32_t create_thread_in(Process& target, uint64_t start, uint64_t argument, bool suspended, uint64_t commit, uint64_t reserve, uint64_t address_limit, uint64_t* thread_id);
uint32_t thread_status_in(Process& target, uint64_t thread_id, uint64_t* exit_code);      // 259 (STILL_ACTIVE) if it runs
uint32_t terminate_thread_in(Process& target, uint64_t thread_id, uint32_t code);
// The registers of a thread that has not run or is parked. `*traits` gets what the thread is: kThreadIs32Bit (a thread of a 32-bit program), kThreadInService (it
// waits inside a system call) and kThreadInException (it is stopped at an exception, for its debugger).
constexpr uint32_t kThreadIs32Bit = 1, kThreadInService = 2, kThreadInException = 4;
uint32_t context_in(Process& target, uint64_t thread_id, bool set, X86Context* context, uint32_t* traits);
// Where TEB64.TlsSlots[WOW64_TLS_CPURESERVED] is: the WoW64 CPU area of a thread of a 32-bit program (write_wow64_cpu_area).
constexpr uint64_t kTebCpuReservedSlot = 0x1480 + 8 * 1;
void refresh_wow64_cpu_area(Process& target, const Process::ThreadRecord& record, const X86Context& context);
uint32_t resume_thread_in(Process& target, uint64_t thread_id, uint64_t* previous_count);
uint32_t suspend_thread_in(Process& target, uint64_t thread_id, uint64_t* previous_count);
// A thread that was held for the debugger (see debug_hold) may run now (unless the program suspended it too).
uint32_t release_debug_hold_in(Process& target, uint64_t thread_id);
// A handle to a thread of another program (what CreateRemoteThread gave out) names a thread id; false if the handle is something else.
bool remote_thread_handle(Process& p, uint64_t handle, uint64_t* thread_id);

}  // namespace process::windowsabi
