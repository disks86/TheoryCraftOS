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
  uint8_t ymm_high[256] = {};      // bits 255:128 of YMM0..15 (AVX, XSAVE component 2); kept across an exception by the emulator
  // The extended (XSAVE) state beyond x87 and SSE that a CONTEXT carries in its XSTATE (CONTEXT_XSTATE): which components this context holds (bit 2 AVX, whose
  // registers are ymm_high; 5, 6, 7 AVX-512), and which of those are in use - a clear bit there means the component is in its initial state (all zero), whatever
  // the bytes say. No bit in `xstate_present`: the context has the legacy registers only, and a thread given it keeps the extended registers it has.
  uint64_t xstate_present = 0;
  uint64_t xstate_in_use = 0;
  uint8_t opmask[64] = {};         // k0..k7 (component 5)
  uint8_t zmm_high[512] = {};      // bits 511:256 of ZMM0..15 (component 6)
  uint8_t zmm_upper[1024] = {};    // ZMM16..31 (component 7)
  // The hardware breakpoints (CONTEXT_DEBUG_REGISTERS): Dr0..Dr3, Dr6, Dr7. `debug_present`: the context holds them (a thread given it gets them); without it the
  // thread keeps the ones it has.
  enum DebugRegister : uint32_t { kDr0, kDr1, kDr2, kDr3, kDr6, kDr7 };
  uint64_t dr[6] = {};
  bool debug_present = false;
};

// The registers of XSAVE component `feature` in `context` (2, 5, 6, 7); empty for another one.
ByteView xstate_component(X86Context& context, uint32_t feature);
ConstByteView xstate_component(const X86Context& context, uint32_t feature);

// How this machine lays out the XSAVE components the kernel enables (XCR0) - CPUID leaf 0xD - which KUSER_SHARED_DATA.XState tells programs and the XSTATE of
// their CONTEXTs follows. Offsets count from the start of an XSAVE area (its 512-byte legacy part first, then the 64-byte header); in the standard layout every
// component has its fixed offset, in the compacted one (XSAVEC) the components present follow one another, each 64-byte aligned where `aligned` says so.
struct XStateLayout {
  uint64_t enabled = 0;            // XCR0: x87, SSE and the components switched with threads (0: no XSAVE, or no AVX)
  uint64_t aligned = 0;            // components that start on 64 bytes when compacted (CPUID.(0xD,i):ECX bit 1)
  bool optimized = false;          // XSAVEOPT
  bool compaction = false;         // XSAVEC: CONTEXTs use the compacted layout
  uint32_t offset[64] = {};
  uint32_t size[64] = {};
  uint32_t standard_bytes = 0;     // a standard-layout area for everything enabled (legacy part and header included)
  uint32_t compacted_bytes = 0;    // a compacted one
};
const XStateLayout& xstate_layout();
constexpr uint32_t kXStateLegacyBytes = 512, kXStateHeaderBytes = 64;
constexpr uint64_t kXStateCompacted = uint64_t{1} << 63;      // XCOMP_BV bit 63: the area is compacted
// Where component `feature` starts in an area whose header has `compaction_mask` (bit 63 clear: the standard layout).
uint32_t xstate_offset(const XStateLayout& layout, uint64_t compaction_mask, uint32_t feature);
// The size of the XSTATE of a CONTEXT (header and components, without the legacy part) that holds the components of `mask`, laid out by `compaction_mask`.
uint32_t xstate_bytes(const XStateLayout& layout, uint64_t compaction_mask, uint64_t mask);
// KUSER_SHARED_DATA.XState (XSTATE_CONFIGURATION, 0x348 bytes at 0x3D8) for `layout`.
constexpr uint32_t kXStateConfigurationAt = 0x3D8, kXStateConfigurationBytes = 0x348;
void write_xstate_configuration(const XStateLayout& layout, ByteView out);

constexpr uint32_t kContextBytes = 0x4D0;           // sizeof(CONTEXT) of x64
constexpr uint32_t kExceptionRecordBytes = 0x98;    // sizeof(EXCEPTION_RECORD)
constexpr uint32_t kContextAmd64 = 0x100000, kContextControl = 1, kContextInteger = 2, kContextSegments = 4, kContextFloatingPoint = 8, kContextDebugRegisters = 0x10;

// A 32-bit program's (i386): its own CONTEXT and EXCEPTION_RECORD layouts, which the functions below read and write for a process of UserArch::X86_32.
constexpr uint32_t kContextBytes32 = 0x2CC, kExceptionRecordBytes32 = 0x50;
constexpr uint32_t kContextI386 = 0x10000, kContextExtendedRegisters = 0x20;      // (control, integer, segments and floating point are the same bits)

constexpr uint32_t kStatusAccessViolation = 0xC0000005u;
constexpr uint32_t kContextXState = 0x40;      // CONTEXT_XSTATE (with the architecture's flag): a CONTEXT_EX and an XSTATE follow the CONTEXT

struct ExceptionInfo {
  uint32_t code = 0;
  uint32_t flags = 0;
  uint64_t address = 0;
  uint32_t count = 0;
  uint64_t information[15] = {};
};

// What an x86 exception means as an NT exception (STATUS_ACCESS_VIOLATION for a page fault, ...). `error` is the CPU's error code, `cr2` the faulting address. A
// breakpoint is reported at the INT3 itself; the context stays after it (a 32-bit program's CONTEXT is at the INT3, which dispatch_exception sees to). False for an exception that cannot be delivered (machine check, ...).
// `code` is what could be read of the instruction at the fault (up to 16 bytes; for a general-protection fault it tells a privileged instruction from an access
// violation, as Windows does), `code32` whether it is 32-bit code. An INT 2D (a debug service) is a breakpoint after it, INT 2C an assertion failure, INT 29
// (__fastfail) STATUS_STACK_BUFFER_OVERRUN that cannot be continued, which ntdll gives to no handler.
// NtRaiseException with FirstChance TRUE: the exception the program raises - the EXCEPTION_RECORD at `record_at` with the CONTEXT at `context_at` - goes to
// KiUserExceptionDispatcher the way a fault does, as on Windows (a breakpoint's CONTEXT a byte back; the debugger has it from there). `current` is the thread's
// registers, for what the CONTEXT's flags leave out. The thread is to go on from the CONTEXT this writes at `*entry_at`, the way NtContinue goes on.
// STATUS_ACCESS_VIOLATION for memory that cannot be used, STATUS_INVALID_PARAMETER for more than 15 parameters.
uint32_t raise_exception_first_chance(Process& process, uint64_t record_at, uint64_t context_at, const X86Context& current, uint64_t* entry_at);
// Raises `info` in the calling thread from inside a system service, as Windows' KeRaiseUserException does (NtClose of a handle that is not one, in a process a
// debugger is attached to): `current` is the thread as it entered the service; if a handler (or the debugger) continues the exception, the thread returns from the
// service with `result`. The thread is to go on from the CONTEXT this writes at `*entry_at`. STATUS_ACCESS_VIOLATION if its stack cannot take the frame.
uint32_t raise_service_exception(Process& process, const X86Context& current, const ExceptionInfo& info, uint32_t result, uint64_t* entry_at);
bool fault_to_exception(uint64_t vector, uint64_t error, uint64_t cr2, X86Context* at, ExceptionInfo* out, ConstByteView code = ConstByteView(), bool code32 = false);
// The debug services of INT 2D that a 64-bit program's thread goes on from without an exception (BREAKPOINT_PRINT, _LOAD_SYMBOLS, _UNLOAD_SYMBOLS, _COMMAND_STRING:
// there is no kernel debugger to tell): the service number is in RAX. The thread goes on 3 bytes after the INT 2D, as on Windows (the byte after it is skipped).
constexpr bool debug_service_is_silent(uint64_t service) { return service == 1 || service == 3 || service == 4 || service == 5; }

// Pushes the CONTEXT of `at` and the EXCEPTION_RECORD of `info` on the program's stack and sets up `*entry` to call dispatcher(record, context): ntdll's
// KiUserExceptionDispatcher. False if the stack cannot take them (the program has run out of stack: it ends).
bool dispatch_exception(Process& process, const X86Context& at, const ExceptionInfo& info, uint64_t dispatcher, X86Context* entry);

// A user APC the kernel delivers, as Windows' KiInitializeUserApc does: the routine, its three arguments and the QUEUE_USER_APC_FLAGS it was queued with
// (QUEUE_USER_APC_FLAGS_SPECIAL_USER_APC 1, QUEUE_USER_APC_CALLBACK_DATA_CONTEXT 0x10000: the second argument becomes the APC_CALLBACK_DATA of the frame).
struct UserApc { uint64_t routine = 0, a1 = 0, a2 = 0, a3 = 0; uint32_t flags = 0; };
// Pushes the frame that ntdll's KiUserApcDispatcher finds at its stack pointer on the thread's stack below `at` - the registers the thread goes on from once the
// APC has run - and sets up `*entry` to enter `dispatcher` there. The frame is Windows': for a 64-bit thread the CONTEXT (P1Home..P3Home the arguments, P4Home
// the routine), its CONTEXT_EX at 0x4D0, the KCONTINUE_ARGUMENT for NtContinueEx at 0x4F0 (TEST_ALERT | DELIVER_APC after a normal APC, DELIVER_APC after a
// special one), the APC_CALLBACK_DATA at 0x510 and the machine frame at 0x530 (0x560 bytes); for a 32-bit thread the routine, the three arguments and the TestAlert
// for NtContinue, the CONTEXT at 0x14, its CONTEXT_EX at 0x2E0 and the APC_CALLBACK_DATA at 0x2F8 (0x308 bytes). False if the stack cannot take the frame.
bool dispatch_user_apc(Process& process, const X86Context& at, const UserApc& apc, uint64_t dispatcher, X86Context* entry);

// KeUserModeCallback's way into user mode: the calling thread, which is in a system service with the registers `at`, enters ntdll's KiUserCallbackDispatcher(ApiNumber
// `api`, InputBuffer, Length) with a copy of `input` on its stack below `at`'s stack pointer, as Windows does - for a 64-bit thread the frame Windows has (InputBuffer at
// 0x20, Length at 0x28, ApiNumber at 0x2C, the machine frame of the service's caller at 0x30, the input at 0x58), for a 32-bit one the stack of a call (the return address into the
// service's caller, ApiNumber, InputBuffer, Length, two zeros, the service's stack pointer, then the input). RBX, RSI, RDI and R12-R15 start at zero and RBP is kept.
// The thread is to go on from the CONTEXT this writes at `*entry_at`; false if the process has no dispatcher, the input is too long or the stack cannot take it.
constexpr uint64_t kMaxUserCallbackInput = 0x10000;
bool enter_user_callback(Process& process, const X86Context& at, uint32_t api, ConstByteView input, uint64_t* entry_at);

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
  bool in_exception = false;  // the thread is stopped at an exception it is dispatching, for its debugger (CONTEXT_EXCEPTION_ACTIVE)
};
bool apply_context(Process& process, uint64_t address, X86Context* context, const ContextView& view);
bool store_context(Process& process, uint64_t address, const X86Context& context, const ContextView& view);
// The same with the NTSTATUS a system service answers: STATUS_ACCESS_VIOLATION for memory that cannot be read or written, STATUS_INVALID_PARAMETER for a CONTEXT that is
// not of the expected layout or whose XSTATE is malformed, STATUS_NOT_SUPPORTED for CONTEXT_XSTATE on a machine without extended state, and (store_context_status)
// STATUS_BUFFER_OVERFLOW when the XSTATE is too small for the components asked for (its header says which, the rest of the CONTEXT is written).
uint32_t apply_context_status(Process& process, uint64_t address, X86Context* context, const ContextView& view);
uint32_t store_context_status(Process& process, uint64_t address, const X86Context& context, const ContextView& view);

// The WoW64 CPU area of a thread of a 32-bit program (WOW64_CPURESERVED: Flags, Machine = IMAGE_FILE_MACHINE_I386, then the thread's WOW64_CONTEXT at offset 4 and
// a pointer to its extended context at 0x2D0), where TEB64.TlsSlots[WOW64_TLS_CPURESERVED] points (docs/Wow64.md). Writes all of the registers into it, with
// WOW64_CONTEXT_ALL; false if the memory cannot be written.
constexpr uint32_t kWow64CpuAreaBytes = 0x2D8;
bool write_wow64_cpu_area(Process& process, uint64_t address, const X86Context& context);

}  // namespace process
