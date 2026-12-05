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
#include "Utility/ArrayView.hpp"

namespace process {

class Process;

// Structured exception handling, the kernel's half: a fault of a Windows program becomes an EXCEPTION_RECORD and a CONTEXT on the program's own stack, and the thread
// continues in ntdll's KiUserExceptionDispatcher, which finds the handlers (the unwinder is in ntdll.dll, as on Windows). NtContinue puts a CONTEXT back.

// The registers of a thread in user mode (x86-64), as far as a CONTEXT has them.
struct X86Context {
  enum Register : uint32_t { kRax, kRcx, kRdx, kRbx, kRsp, kRbp, kRsi, kRdi, kR8, kR9, kR10, kR11, kR12, kR13, kR14, kR15 };
  uint64_t gpr[16] = {};
  uint64_t rip = 0;
  uint64_t rflags = 0x202;
  uint8_t fpu[512] = {};      // FXSAVE image (x87 and SSE state, MXCSR at byte 24)
  uint8_t ymm_high[256] = {};      // bits 255:128 of YMM0..15 (AVX); not part of the CONTEXT in memory, kept across an exception by the emulator
};

constexpr uint32_t kContextBytes = 0x4D0;           // sizeof(CONTEXT) of x64
constexpr uint32_t kExceptionRecordBytes = 0x98;    // sizeof(EXCEPTION_RECORD)
constexpr uint32_t kContextAmd64 = 0x100000, kContextControl = 1, kContextInteger = 2, kContextSegments = 4, kContextFloatingPoint = 8;

// A 32-bit program's (i386): its own CONTEXT and EXCEPTION_RECORD layouts, which the functions below read and write for a process of UserArch::X86_32.
constexpr uint32_t kContextBytes32 = 0x2CC, kExceptionRecordBytes32 = 0x50;
constexpr uint32_t kContextI386 = 0x10000, kContextExtendedRegisters = 0x20;      // (control, integer, segments and floating point are the same bits)

constexpr uint32_t kStatusAccessViolation = 0xC0000005u;

struct ExceptionInfo {
  uint32_t code = 0;
  uint32_t flags = 0;
  uint64_t address = 0;
  uint32_t count = 0;
  uint64_t information[15] = {};
};

// What an x86 exception means as an NT exception (STATUS_ACCESS_VIOLATION for a page fault, ...). `error` is the CPU's error code, `cr2` the faulting address. A
// breakpoint is reported at the INT3 itself; the context stays after it (a 32-bit program's CONTEXT is at the INT3, which dispatch_exception sees to). False for an exception that cannot be delivered (machine check, ...).
bool fault_to_exception(uint64_t vector, uint64_t error, uint64_t cr2, X86Context* at, ExceptionInfo* out);

// Pushes the CONTEXT of `at` and the EXCEPTION_RECORD of `info` on the program's stack and sets up `*entry` to call dispatcher(record, context): ntdll's
// KiUserExceptionDispatcher. False if the stack cannot take them (the program has run out of stack: it ends).
bool dispatch_exception(Process& process, const X86Context& at, const ExceptionInfo& info, uint64_t dispatcher, X86Context* entry);

// NtContinue: loads what the CONTEXT at `address` (in the program's memory) holds, according to its ContextFlags, into `*context`. The values are made safe first (a
// program can ask for its own registers, not for the kernel's: canonical addresses, no privileged flags, only the usable bits of MXCSR). False if the CONTEXT cannot be
// read or is not an x64 one.
bool apply_context(Process& process, uint64_t address, X86Context* context);

// GetThreadContext: writes `context` into the CONTEXT at `address`, the parts its ContextFlags (which the program set) ask for; the rest of the record is left alone. False if
// the memory cannot be written or the flags are not those of an x64 CONTEXT.
bool store_context(Process& process, uint64_t address, const X86Context& context);

// The flags a caller of GetThreadContext may set to learn where the thread is (CONTEXT_EXCEPTION_REQUEST), and those the answer then carries.
constexpr uint32_t kContextExceptionActive = 0x08000000u, kContextServiceActive = 0x10000000u, kContextExceptionRequest = 0x40000000u,
                   kContextExceptionReporting = 0x80000000u;

// Which CONTEXT a buffer is, and what the thread whose registers go into it or come out of it is. The two need not match: a 64-bit debugger reads the registers of a
// thread of a 32-bit program as an x64 CONTEXT (NtGetContextThread) or as a WOW64_CONTEXT, the i386 layout (ThreadWow64Context). The functions above take both from
// the process whose memory the buffer is in.
struct ContextView {
  bool layout32 = false;      // the buffer is an i386 CONTEXT (WOW64_CONTEXT), 0x2CC bytes; otherwise an x64 one
  bool thread32 = false;      // the thread runs 32-bit code: its code segment is the 32-bit one, and its instruction and stack pointers stay below 2 GiB
  bool in_service = false;    // the thread is inside a system service (CONTEXT_SERVICE_ACTIVE, for a caller that asks with CONTEXT_EXCEPTION_REQUEST)
};
bool apply_context(Process& process, uint64_t address, X86Context* context, const ContextView& view);
bool store_context(Process& process, uint64_t address, const X86Context& context, const ContextView& view);

// The WoW64 CPU area of a thread of a 32-bit program (WOW64_CPURESERVED: Flags, Machine = IMAGE_FILE_MACHINE_I386, then the thread's WOW64_CONTEXT at offset 4 and
// a pointer to its extended context at 0x2D0), where TEB64.TlsSlots[WOW64_TLS_CPURESERVED] points (docs/Wow64.md). Writes all of the registers into it, with
// WOW64_CONTEXT_ALL; false if the memory cannot be written.
constexpr uint32_t kWow64CpuAreaBytes = 0x2D8;
bool write_wow64_cpu_area(Process& process, uint64_t address, const X86Context& context);

}  // namespace process
