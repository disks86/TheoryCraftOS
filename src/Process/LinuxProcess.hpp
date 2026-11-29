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
#include "Process/LinuxSignalContext.hpp"
#include "Process/Syscall.hpp"
#include "Process/WindowsException.hpp"      // X86Context: the registers of an x86-64 thread

// The Linux calls about the process itself: its signals (LinuxSignals.cpp), and fork, wait, ids, limits, scheduling and the like (LinuxProcess.cpp). Each
// sys_ function returns the value for the result register: the result, or -errno.
namespace process::linuxabi {

// --- signals ---------------------------------------------------------------------------------------------------------------------------------------------
// The kernel keeps what a program says about its signals (handlers, masks, the alternate stack) and carries them out: a signal whose action is the default ends
// the process (or is ignored, for the ones that are by default), an ignored one is dropped, a blocked one waits, and one with a handler has its handler entered.
//
// Entering a handler is done by whoever runs the program, with the functions below, at the points where a thread is about to go back to user mode: after a
// system call, at a timer tick that found it in user mode, and when the processor reports a fault (SIGSEGV, SIGFPE, SIGILL, SIGBUS, SIGTRAP). The handler gets
// the frame Linux gives it on its CPU (siginfo_t, ucontext_t with the registers and the floating-point state: x86-64, AArch64, RISC-V and LoongArch each have their own)
// and returns through rt_sigreturn. Where the runtime enters no handlers (LinuxProcessState::handlers_run is false: a process nobody
// runs) a signal with a handler stays pending, where sigpending, sigtimedwait (sigwait) and sigsuspend (which then returns) find it.
//
// Signals come from the process itself (kill, tgkill, raise, abort), from its timers (alarm, setitimer), from the processor, from another process's kill()
// and from a child that ended (SIGCHLD). The last two arrive without the process's lock (Process::post_linux_signal). A call that waits (read on a pipe or
// socket, futex, wait4, nanosleep, poll, ...) is cut short with EINTR when a signal is there for its thread, and started again after the handler when the
// action has SA_RESTART and the call is one Linux restarts.

// What the calling thread keeps for itself (made on first use; the first thread's if the table is full).
LinuxProcessState::Thread& thread_state(Process& p);
// A thread ended: its entry is free again.
void thread_gone(Process& p, uint64_t tid);
// The process raises `signal` (1..64) for itself (`for_thread` 0) or for one of its threads: see above. `code` is the si_code a handler is told. Anything
// else is ignored.
void raise_signal(Process& p, uint32_t signal, uint64_t for_thread = 0, int32_t code = 0);
// A thread made by clone() starts with the mask of the thread that made it.
void inherit_thread_mask(Process& p, uint64_t new_tid);

// --- for whoever runs the program (all with the process lock held, on the thread in question) ---
// Is a signal there that the calling thread has to act on now (a handler to enter, or a default action that ends the process)? A call that waits asks this
// in its loop and answers EINTR.
bool signal_interrupts(Process& p);
// Could deliver_signals() have anything to do? (Cheap: asked after every system call.)
bool signals_wanted(Process& p);
// The same without the lock, for a timer tick: might thread `tid` have a signal to act on at `now_ns` of the host's monotonic clock? A hint only.
bool signal_hint(Process& p, uint64_t tid, uint64_t now_ns);
// The system call the thread is returning from, for SA_RESTART: its number, and whether it is one that starts again (call_restarts).
struct InterruptedCall {
  uint64_t number = 0;
  bool restarts = false;
  uint64_t first_argument = 0;      // (AArch64, RISC-V and LoongArch: the call's result is in the register its first argument was in)
};
bool call_restarts(UserArch arch, const SyscallRequest& request);
// Is this number a system call of this CPU's table (whatever it answers)? For the test that the table has every call Linux has.
bool call_known(UserArch arch, uint64_t number);
// Acts on the signals that are pending for the calling thread, whose registers are `context`: default actions are carried out (the process may have ended
// when this returns), and the first signal with a handler has its frame written to the thread's stack and `context` pointed at the handler. `call`: the
// system call being returned from (its result is in the context), or null. True if `context` changed.
bool deliver_signals(Process& p, X86Context* context, const InterruptedCall* call);
bool deliver_signals(Process& p, LinuxSignalContext* context, const InterruptedCall* call);      // (an AArch64, RISC-V or LoongArch thread)
// rt_sigreturn (Process::take_signal_return): `context` (the registers at the call) becomes what the handler's frame says, the signal mask too. False if the
// frame cannot be read: the process is then to be ended (SIGSEGV).
bool signal_return(Process& p, X86Context* context);
bool signal_return(Process& p, LinuxSignalContext* context);
// The processor reported exception `vector` (with its error code, and the address of a page fault) at `context`. True: the signal's handler was entered
// (`context` changed). False: there is none to enter, and the process has been ended by the signal.
bool deliver_fault(Process& p, X86Context* context, uint64_t vector, uint64_t error, uint64_t address);
bool deliver_fault(Process& p, LinuxSignalContext* context, uint64_t vector, uint64_t error, uint64_t address);

// Raises the signals of the timers that ran out (alarm, setitimer). Cheap when none is armed: the system-call dispatcher calls it for every call.
void check_timers(Process& p);

uint64_t sys_rt_sigaction(Process& p, UserArch arch, uint64_t signal, uint64_t action, uint64_t old_action, uint64_t set_size);
uint64_t sys_rt_sigprocmask(Process& p, uint64_t how, uint64_t set, uint64_t old_set, uint64_t set_size);
uint64_t sys_sigaltstack(Process& p, uint64_t stack, uint64_t old_stack);
uint64_t sys_rt_sigpending(Process& p, uint64_t set, uint64_t set_size);
uint64_t sys_rt_sigtimedwait(Process& p, uint64_t set, uint64_t info, uint64_t timeout, uint64_t set_size);
// sigsuspend(mask) and pause() (`has_mask` false: with the mask the thread has): waits until a signal with a handler arrives (EINTR) or one ends the process.
uint64_t sys_rt_sigsuspend(Process& p, uint64_t mask, uint64_t set_size, bool has_mask);
uint64_t sys_kill(Process& p, uint64_t pid, uint64_t signal);
// tgkill(tgid, tid, signal); tkill(tid, signal) is the same with the caller's own process.
uint64_t sys_tgkill(Process& p, uint64_t tgid, uint64_t tid, uint64_t signal);
uint64_t sys_rt_sigreturn(Process& p);
uint64_t sys_alarm(Process& p, uint64_t seconds);
uint64_t sys_getitimer(Process& p, uint64_t which, uint64_t value);
uint64_t sys_setitimer(Process& p, uint64_t which, uint64_t value, uint64_t old_value);
// For SIGCHLD's siginfo: a child that has ended and was not waited for yet, and how (si_code, si_pid, si_status). False if there is none.
bool child_exit_info(Process& p, LinuxProcessState::Info* info);
// signalfd (the descriptor is LinuxSockets.cpp's): the signals of `mask` that are pending for the calling thread or the process, without taking them (for
// poll()), and a read of them as struct signalfd_siginfo records, which takes them.
uint64_t signalfd_pending(Process& p, uint64_t mask);
uint64_t signalfd_read(Process& p, uint64_t mask, uint64_t buffer, uint64_t count, bool non_blocking);
// POSIX timers: they raise their signal (SIGEV_SIGNAL, SIGEV_THREAD_ID) or only keep time (SIGEV_NONE). Looked at where the interval timers are.
uint64_t sys_timer_create(Process& p, uint64_t clock, uint64_t event, uint64_t id_address);
uint64_t sys_timer_settime(Process& p, uint64_t id, uint64_t flags, uint64_t value, uint64_t old_value);
uint64_t sys_timer_gettime(Process& p, uint64_t id, uint64_t value);
uint64_t sys_timer_getoverrun(Process& p, uint64_t id);
uint64_t sys_timer_delete(Process& p, uint64_t id);

// --- fork and wait ---------------------------------------------------------------------------------------------------------------------------------------
// fork() makes a second process that is a copy of the first: its memory (copied at once, page by page: there is no copy-on-write), its descriptors (the open
// files are shared, as on Linux), its signal settings, and one thread that returns 0 from the call the parent's thread returns the child's id from. vfork()
// and clone() without CLONE_THREAD (what posix_spawn uses, with CLONE_VM | CLONE_VFORK) are the same copy: the child does not share the parent's memory and
// the parent does not wait for it, which only a program that counts on either could tell. The runtime does the copying once the call is over
// (Process::take_fork, UserProgram::fork_from); without one that can (IProcessRuntime::supports_linux_fork) the answer is ENOSYS.
struct ForkOptions {
  uint64_t stack = 0;                // the child's stack pointer (0: the caller's)
  bool set_tls = false;
  uint64_t tls = 0;
  uint64_t parent_tid_at = 0;        // CLONE_PARENT_SETTID: the child's id is stored here, in the parent
  uint64_t set_child_tid = 0;        // CLONE_CHILD_SETTID: and here, in the child
  uint64_t clear_child_tid = 0;      // CLONE_CHILD_CLEARTID
};
uint64_t sys_fork(Process& p, const ForkOptions& options);
// The child of a fork() gets what the parent has (LinuxProcessState, the descriptors, the break): called by UserProgram::fork_from once the child's memory is a copy.
void inherit_fork_state(Process& child, Process& parent, const LinuxProcessState::ForkRequest& request);
// The fork could not be made after all: the parent forgets the child it was told about.
void fork_failed(Process& parent, uint64_t pid);
// For a runtime that lets go of a child's record when it has ended: the parent keeps how it ended until wait() asks.
void note_child_exit(Process& parent, uint64_t pid, uint32_t code, uint32_t signal);
uint64_t sys_wait4(Process& p, uint64_t pid, uint64_t status_at, uint64_t options, uint64_t usage_at);
uint64_t sys_waitid(Process& p, uint64_t id_type, uint64_t id, uint64_t info_at, uint64_t options, uint64_t usage_at);

// --- who the process is ------------------------------------------------------------------------------------------------------------------------------------
enum class IdCall : uint8_t { Getuid, Geteuid, Getgid, Getegid, Setuid, Setgid, Setreuid, Setregid, Setresuid, Setresgid, Getresuid, Getresgid, Setfsuid, Setfsgid };
uint64_t sys_id(Process& p, IdCall call, uint64_t a, uint64_t b, uint64_t c);
uint64_t sys_getgroups(Process& p, uint64_t size, uint64_t list);
uint64_t sys_setgroups(Process& p, uint64_t size, uint64_t list);
uint64_t sys_getpgid(Process& p, uint64_t pid);
uint64_t sys_setpgid(Process& p, uint64_t pid, uint64_t group);
uint64_t sys_getsid(Process& p, uint64_t pid);
uint64_t sys_setsid(Process& p);
uint64_t sys_capget(Process& p, uint64_t header, uint64_t data);
uint64_t sys_capset(Process& p, uint64_t header, uint64_t data);

// --- limits, usage, scheduling -------------------------------------------------------------------------------------------------------------------------------
// prlimit64(pid, resource, new, old); getrlimit and setrlimit are it with one of the two.
uint64_t sys_prlimit(Process& p, uint64_t pid, uint64_t resource, uint64_t new_limit, uint64_t old_limit);
uint64_t sys_getrusage(Process& p, uint64_t who, uint64_t usage);
uint64_t sys_times(Process& p, uint64_t buffer);
uint64_t sys_sysinfo(Process& p, uint64_t info);
uint64_t sys_getpriority(Process& p, uint64_t which, uint64_t who);
uint64_t sys_setpriority(Process& p, uint64_t which, uint64_t who, uint64_t priority);
// Linux has no call for a process's GPU priority, so a process's nice value and scheduling policy stand for it (docs/GpuScheduling.md): the class of its GPU
// work, numbered as gpusched::PriorityClass - SCHED_IDLE 0 (Idle), nice 10 .. 19 1 (BelowNormal), -9 .. 9 2 (Normal), -19 .. -10 3 (AboveNormal), -20 or a
// realtime policy 4 (High).
uint8_t gpu_class_of(int32_t nice, uint32_t policy);
// Who is told a process's class when its nice value or policy changes (the system's Direct3D kernel; nullptr: nobody).
void set_gpu_class_hook(void (*hook)(uint64_t pid, uint8_t priority_class));
enum class SchedCall : uint8_t { SetParam, GetParam, SetScheduler, GetScheduler, PriorityMax, PriorityMin, RrInterval, SetAttr, GetAttr };
uint64_t sys_sched(Process& p, SchedCall call, uint64_t a, uint64_t b, uint64_t c, uint64_t d);
uint64_t sys_sched_setaffinity(Process& p, uint64_t pid, uint64_t size, uint64_t mask_address);
uint64_t sys_getcpu(Process& p, uint64_t cpu, uint64_t node);
uint64_t sys_personality(Process& p, uint64_t persona);
uint64_t sys_prctl(Process& p, UserArch arch, uint64_t option, uint64_t a, uint64_t b);
uint64_t sys_membarrier(Process& p, uint64_t command, uint64_t flags);

// --- LinuxAio.cpp: Linux's own asynchronous I/O. A request is carried out when it is submitted; io_getevents collects the results.
uint64_t sys_io_setup(Process& p, uint64_t count, uint64_t context_address);
uint64_t sys_io_destroy(Process& p, uint64_t id);
uint64_t sys_io_submit(Process& p, uint64_t id, uint64_t count, uint64_t list);
uint64_t sys_io_cancel(Process& p, uint64_t id, uint64_t request, uint64_t result);
uint64_t sys_io_getevents(Process& p, uint64_t id, uint64_t least, uint64_t most, uint64_t events, uint64_t timeout);

// pidfd: a descriptor for a process (the caller, a child, or any process there is). It can be polled (readable once the process has ended), waited
// for (waitid with P_PIDFD) and signalled.
uint64_t sys_pidfd_open(Process& p, uint64_t pid, uint64_t flags);
uint64_t sys_pidfd_send_signal(Process& p, uint64_t fd, uint64_t signal, uint64_t info, uint64_t flags);
uint64_t sys_pidfd_getfd(Process& p, uint64_t fd, uint64_t target, uint64_t flags);
// The process a pidfd stands for; false if `fd` is none.
bool pidfd_process(Process& p, uint64_t fd, uint64_t* pid);
// For poll(): has the process ended?
bool pidfd_ready(Process& p, uint64_t pid);

// --- LinuxMisc.cpp: calls that have little to do here but answer as a Linux kernel on such a machine would
// Memory policy on a machine with one memory node: every policy is accepted and comes to the same; a node other than 0 is refused.
uint64_t sys_get_mempolicy(Process& p, uint64_t mode, uint64_t nodemask, uint64_t max_node, uint64_t address, uint64_t flags);
uint64_t sys_set_mempolicy(Process& p, uint64_t mode, uint64_t nodemask, uint64_t max_node);
uint64_t sys_mbind(Process& p, uint64_t address, uint64_t length, uint64_t mode, uint64_t nodemask, uint64_t max_node, uint64_t flags);
uint64_t sys_set_mempolicy_home_node(Process& p, uint64_t address, uint64_t length, uint64_t node, uint64_t flags);
uint64_t sys_migrate_pages(Process& p, uint64_t pid, uint64_t max_node, uint64_t old_nodes, uint64_t new_nodes);
uint64_t sys_move_pages(Process& p, uint64_t pid, uint64_t count, uint64_t pages, uint64_t nodes, uint64_t status, uint64_t flags);
// Protection keys: none to be had (ENOSPC, as on a processor without them); pkey_mprotect with key -1 is mprotect (LinuxSyscalls.cpp).
uint64_t sys_pkey_alloc(Process& p, uint64_t flags, uint64_t access);
uint64_t sys_pkey_free(Process& p, uint64_t key);
// kcmp: for the calling process only. KCMP_FILE tells whether two descriptors are one open file (0), or orders them (1, 2).
uint64_t sys_kcmp(Process& p, uint64_t pid1, uint64_t pid2, uint64_t type, uint64_t index1, uint64_t index2);
// process_vm_readv / process_vm_writev: within the calling process; another process's memory is EPERM.
uint64_t sys_process_vm(Process& p, uint64_t pid, uint64_t local, uint64_t local_count, uint64_t remote, uint64_t remote_count, uint64_t flags, bool write);
uint64_t sys_cachestat(Process& p, uint64_t fd, uint64_t range, uint64_t out, uint64_t flags);
uint64_t sys_set_robust_list(Process& p, uint64_t head, uint64_t size);
uint64_t sys_get_robust_list(Process& p, uint64_t pid, uint64_t head_at, uint64_t size_at);
// The CPU time of the process (`thread` false) or of the calling thread, in nanoseconds (0 where nothing counts it).
uint64_t cpu_time_ns(Process& p, bool thread);

}  // namespace process::linuxabi
