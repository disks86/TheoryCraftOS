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
#include "Kernel/Interrupts.hpp"
#include "Utility/CacheLine.hpp"

namespace kernel {

struct Thread;

#if defined(__x86_64__)
// Selectors of the per-core GDT. The user ones are where Windows and Linux put theirs on x86-64, because programs look at them: they compare CS with 0x33 or
// 0x23 to tell 64-bit from 32-bit code, far-jump between the two (WoW64's "heaven's gate"), and read them back from CONTEXTs and signal frames.
//   0x08 kernel code, 0x10 kernel data (Interrupts.hpp; SYSCALL loads them from STAR), 0x18 unused,
//   0x23 32-bit user code (compatibility mode: the same CPU, 32-bit operands and addresses), 0x2B user data and stack (flat), 0x33 64-bit user code,
//   0x38 unused, 0x40 the TSS (two slots), 0x53 the 32-bit TEB (FS of a Windows thread; its base is the running thread's FS base, kept in step at every switch).
// With SYSRET (unused: user mode is entered with IRET) STAR's user half 0x23 would give CS 0x33 and SS 0x2B, as it does on Linux and Windows.
constexpr uint16_t kSelectorUserCode32 = 0x20 | 3, kSelectorUserData = 0x28 | 3, kSelectorUserCode = 0x30 | 3, kSelectorTss = 0x40, kSelectorUserTeb = 0x50 | 3;
constexpr uint32_t kGdtSlots = 11, kGdtSlotUserTeb = kSelectorUserTeb >> 3;
// The descriptor of the 32-bit TEB segment with a base: ring-3 read/write data, byte granular, limit 0x3C00 as 64-bit Windows 10 and 11 give it.
constexpr uint64_t teb_segment_descriptor(uint64_t base) {
  return 0x3C00ull | ((base & 0xFFFFFF) << 16) | (uint64_t{0xF3} << 40) | (uint64_t{0x4} << 52) | ((base >> 24 & 0xFF) << 56);
}
constexpr uint8_t kVectorSyscall32 = 0x2E;    // INT 2E: how a 32-bit Windows program calls a system service
constexpr uint8_t kVectorSyscall = 0x80;      // what the SYSCALL entry stub reports as its "interrupt"

// What the CPU and the entry stubs need while they are still on the user page tables, so it all sits in the core's own page (see Core in the thread
// scheduler): GS-relative offsets used by Kernel/UserEntry.S and Kernel/Interrupts.S - keep them in step (they are checked by static_asserts).
struct alignas(kCacheLineBytes) UserEntry {
  uint64_t kernel_cr3 = 0;        //   0: the kernel's page tables
  uint64_t user_cr3 = 0;          //   8: the running thread's page tables (0: it is not a user thread)
  uint64_t kernel_stack = 0;      //  16: top of the running thread's kernel stack
  uint64_t scratch = 0;           //  24: the SYSCALL stub parks the user stack pointer here
  uint64_t entry_stack_top = 0;   //  32: top of this core's entry stack (TSS.rsp0)
  uint64_t tramp_exit = 0;        //  40: address of the exit stub in the trampoline
  alignas(16) uint64_t gdt[kGdtSlots] = {};      //  48
  alignas(16) uint32_t tss[28] = {};             // 144: 104 bytes used
};
static_assert(sizeof(UserEntry) == 256);

// The core's record and entry area, for loading the descriptor tables on that core (UserMode.cpp) and for the scheduler's bookkeeping.
UserEntry* core_user_entry(uint32_t core);
uint64_t core_page(uint32_t core);
uint64_t core_entry_stack_top(uint32_t core);

// Sets the page tables and context of the calling thread, and of the core it is running on, with interrupts off. Used when a kernel thread turns into a
// user-mode thread, and when its tables are rebuilt.
void set_current_user_context(uint64_t cr3, void* context);

// Gives another thread of the same program the page tables it returns to user mode with (after the program's tables were rebuilt). If the thread is the one running on
// this core they are also made current.
// Returns the core the thread is running on right now, or -1.
int32_t set_thread_user_cr3(Thread* thread, uint64_t cr3);

// A set of cores (by index).
struct CoreMask {
  uint64_t words[2] = {};
  void add(uint32_t core) { if (core < 128) words[core / 64] |= uint64_t{1} << (core % 64); }
  bool has(uint32_t core) const { return core < 128 && (words[core / 64] >> (core % 64) & 1); }
  bool empty() const { return !words[0] && !words[1]; }
};
// Interrupts the cores (other than the caller's) and waits until each has been in the kernel since the call began: a core that was running a thread of a program in ring 3 has
// then dropped the program's page tables (the TLB goes with them) and picks up the ones set_thread_user_cr3() gave it. False if a core did not answer within a second.
bool wait_for_kernel_entry(const CoreMask& cores);

// Changes the FS and/or GS base the calling user thread will return to ring 3 with (and keeps them for later switches).
void set_current_user_bases(bool set_fs, uint64_t fs, bool set_gs, uint64_t gs);

// Called on every timer tick that interrupted user mode, with the interrupted frame, which it may change (the user-mode module uses it to stop a program that
// was asked to end while it was running).
using UserTickHook = void (*)(Frame* frame);
void set_user_tick_hook(UserTickHook hook);

// Called on exceptions taken in user mode (instead of the kernel panic).
using UserFaultHandler = Frame* (*)(Frame* frame);
void set_user_fault_handler(UserFaultHandler handler);

#endif

}  // namespace kernel
