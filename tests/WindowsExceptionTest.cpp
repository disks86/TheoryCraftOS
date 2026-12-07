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

// Host tests of the kernel's half of structured exception handling: faults as NT exceptions, the records pushed on the program's stack, and NtContinue's CONTEXT.
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
#include "Process/AddressSpace.hpp"
#include "Process/Process.hpp"
#include "Process/Syscall.hpp"
#include "Process/WindowsException.hpp"
#include "Process/WindowsSyscalls.hpp"
#include "Process/WindowsThreads.hpp"

using namespace process;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

// A stack region [kBase, kBase + size); everything else faults.
constexpr uint64_t kBase = 0x7FFF0000ull, kSize = 0x10000;
struct FakeMemory final : IUserMemory {
  std::vector<uint8_t> bytes = std::vector<uint8_t>(kSize, 0);
  bool read(uint64_t a, ByteView out) override {
    if (a < kBase || a - kBase > bytes.size() || out.size() > bytes.size() - (a - kBase)) return false;
    for (uint64_t i = 0; i < out.size(); ++i) out[i] = bytes[a - kBase + i];
    return true;
  }
  bool write(uint64_t a, ConstByteView in) override {
    if (a < kBase || a - kBase > bytes.size() || in.size() > bytes.size() - (a - kBase)) return false;
    for (uint64_t i = 0; i < in.size(); ++i) bytes[a - kBase + i] = in[i];
    return true;
  }
  uint64_t u64(uint64_t a) { uint64_t v = 0; for (int i = 0; i < 8; ++i) v |= uint64_t{bytes[a - kBase + i]} << (8 * i); return v; }
  uint32_t u32(uint64_t a) { return uint32_t(u64(a)); }
  uint16_t u16(uint64_t a) { return uint16_t(u64(a)); }
  void put32(uint64_t a, uint32_t v) { for (int i = 0; i < 4; ++i) bytes[a - kBase + i] = uint8_t(v >> (8 * i)); }
  void put64(uint64_t a, uint64_t v) { for (int i = 0; i < 8; ++i) bytes[a - kBase + i] = uint8_t(v >> (8 * i)); }
};
struct Host final : IProcessHost {
  bool write_console(uint32_t, ConstByteView) override { return true; }
  bool read_console(ByteView, uint64_t* got) override { *got = 0; return true; }
  uint64_t realtime_ns() override { return 0; }
  uint64_t monotonic_ns() override { return 0; }
  void sleep_ns(uint64_t) override {}
  void yield() override {}
};

static void test_mapping() {
  X86Context at;
  at.rip = 0x1000;
  ExceptionInfo e;
  CHECK(fault_to_exception(14, 0x2, 0x1234, &at, &e) && e.code == 0xC0000005u && e.count == 2 && e.information[0] == 1 && e.information[1] == 0x1234 && e.address == 0x1000);
  CHECK(fault_to_exception(14, 0x4, 0x10, &at, &e) && e.information[0] == 0 && e.information[1] == 0x10);
  CHECK(fault_to_exception(14, 0x14, 0x1000, &at, &e) && e.information[0] == 8);      // instruction fetch
  CHECK(fault_to_exception(0, 0, 0, &at, &e) && e.code == 0xC0000094u);
  CHECK(fault_to_exception(6, 0, 0, &at, &e) && e.code == 0xC000001Du);
  CHECK(fault_to_exception(13, 0, 0, &at, &e) && e.code == 0xC0000096u);
  at.rip = 0x2001;
  CHECK(fault_to_exception(3, 0, 0, &at, &e) && e.code == 0x80000003u && at.rip == 0x2001 && e.address == 0x2000);      // reported at the INT3; the context stays after it
  CHECK(!fault_to_exception(8, 0, 0, &at, &e));      // double fault
  CHECK(!fault_to_exception(18, 0, 0, &at, &e));     // machine check
  at.fpu[24] = 0x04;      // MXCSR: the divide-by-zero flag
  CHECK(fault_to_exception(19, 0, 0, &at, &e) && e.code == 0xC000008Eu);
}

static void test_dispatch() {
  FakeMemory mem;
  Host host;
  Process p(1, ProcessBinding{SyscallAbi::Windows, UserArch::X86_64, syscall_interface(SyscallAbi::Windows, UserArch::X86_64)}, mem, host);
  X86Context at, entry;
  for (int i = 0; i < 16; ++i) at.gpr[i] = 0x1000 + uint64_t(i);
  at.gpr[X86Context::kRsp] = kBase + kSize - 0x100;
  at.rip = 0x401234;
  at.rflags = 0x246;
  at.fpu[24] = 0x80; at.fpu[25] = 0x1F;      // MXCSR 0x1F80
  at.fpu[160] = 0x77;                        // XMM0
  ExceptionInfo info;
  info.code = 0xC0000005u;
  info.address = 0x401234;
  info.count = 2;
  info.information[0] = 1;
  info.information[1] = 0xDEAD;
  CHECK(dispatch_exception(p, at, info, 0x180001000, &entry));
  CHECK(entry.rip == 0x180001000 && (entry.gpr[X86Context::kRsp] & 15) == 0);
  const uint64_t frame = entry.gpr[X86Context::kRsp], record = entry.gpr[X86Context::kRcx], context = entry.gpr[X86Context::kRdx];
  CHECK(context == frame + 0x40 && record == context + kContextBytes && record % 16 == 0 && context % 16 == 0);
  // the machine frame: rip, cs, eflags, rsp, ss
  CHECK(mem.u64(frame) == 0x401234 && mem.u64(frame + 16) == 0x246 && mem.u64(frame + 24) == kBase + kSize - 0x100);
  // the record
  CHECK(mem.u32(record) == 0xC0000005u && mem.u64(record + 0x10) == 0x401234 && mem.u32(record + 0x18) == 2 && mem.u64(record + 0x20) == 1 && mem.u64(record + 0x28) == 0xDEAD);
  // the context: flags, rax, rsp, rip, xmm0
  CHECK((mem.u32(context + 0x30) & 0x100000) && mem.u64(context + 0x78) == 0x1000 && mem.u64(context + 0x98) == kBase + kSize - 0x100 && mem.u64(context + 0xF8) == 0x401234);
  CHECK(mem.u32(context + 0x34) == 0x1F80 && mem.bytes[context + 0x1A0 - kBase] == 0x77);
  CHECK(mem.u16(context + 0x38) == 0x33 && mem.u16(context + 0x3A) == 0x2B && mem.u16(context + 0x3C) == 0x2B && mem.u16(context + 0x3E) == 0x53 &&
        mem.u16(context + 0x40) == 0x2B && mem.u16(context + 0x42) == 0x2B);      // SegCs SegDs SegEs SegFs SegGs SegSs: 64-bit Windows' selectors
  CHECK(record + kExceptionRecordBytes <= kBase + kSize - 0x100);      // everything is below the faulting stack pointer

  // a stack too small, or none: nothing is written, the program ends
  X86Context low = at;
  low.gpr[X86Context::kRsp] = kBase + 0x100;
  CHECK(!dispatch_exception(p, low, info, 0x180001000, &entry));
  low.gpr[X86Context::kRsp] = 0;
  CHECK(!dispatch_exception(p, low, info, 0x180001000, &entry));
  low.gpr[X86Context::kRsp] = 0xFFFF800000000000ull;
  CHECK(!dispatch_exception(p, low, info, 0x180001000, &entry));
  CHECK(!dispatch_exception(p, at, info, 0, &entry));      // no dispatcher
}

// Builds a CONTEXT in `mem` at `at`.
static void build_context(FakeMemory& mem, uint64_t at, uint32_t flags, uint64_t rip, uint64_t rsp, uint64_t rax, uint32_t eflags, uint32_t mxcsr) {
  for (uint32_t i = 0; i < kContextBytes; ++i) mem.bytes[at - kBase + i] = 0;
  mem.put32(at + 0x30, flags);
  mem.put32(at + 0x34, mxcsr);
  mem.put32(at + 0x44, eflags);
  mem.put64(at + 0x78, rax);
  mem.put64(at + 0x98, rsp);
  mem.put64(at + 0xA0, 0xBBBB);      // rbp
  mem.put64(at + 0xF8, rip);
  mem.put32(at + 0x118, mxcsr);
}

static void test_apply() {
  FakeMemory mem;
  Host host;
  Process p(1, ProcessBinding{SyscallAbi::Windows, UserArch::X86_64, syscall_interface(SyscallAbi::Windows, UserArch::X86_64)}, mem, host);
  const uint64_t at = kBase + 0x1000;
  X86Context c;
  for (int i = 0; i < 16; ++i) c.gpr[i] = 0x55;
  c.rip = 0x111;
  // a full context
  build_context(mem, at, 0x10000B, 0x401000, 0x7FFF8000, 77, 0x246, 0x1F80);
  CHECK(apply_context(p, at, &c) && c.rip == 0x401000 && c.gpr[X86Context::kRsp] == 0x7FFF8000 && c.gpr[X86Context::kRax] == 77 && c.gpr[X86Context::kRbp] == 0xBBBB);
  CHECK((c.rflags & 0x200) && (c.rflags & 0x3000) == 0 && (c.rflags & 0x40));      // IF on, IOPL off, ZF as asked
  // only the control part: the general registers are left alone
  c = X86Context();
  for (int i = 0; i < 16; ++i) c.gpr[i] = 0x55;
  build_context(mem, at, 0x100001, 0x402000, 0x7FFF9000, 99, 0x246, 0x1F80);
  CHECK(apply_context(p, at, &c) && c.rip == 0x402000 && c.gpr[X86Context::kRax] == 0x55 && c.gpr[X86Context::kRsp] == 0x7FFF9000);
  // privileged flag bits are masked: IOPL 3, NT, VM, RF, AC, TF
  build_context(mem, at, 0x10000B, 0x401000, 0x7FFF8000, 1, 0xFFFFFFFFu, 0x1F80);
  CHECK(apply_context(p, at, &c) && (c.rflags & 0x3000) == 0 && !(c.rflags & 0x4000) && !(c.rflags & 0x20000) && !(c.rflags & 0x10000) && !(c.rflags & 0x40000));      // (the trap flag is a program's to set: single-stepping)
  // a rip or rsp that is not a user address would fault the kernel in IRET: refused
  build_context(mem, at, 0x10000B, 0xFFFF800000001000ull, 0x7FFF8000, 1, 0x246, 0x1F80);
  CHECK(!apply_context(p, at, &c));
  build_context(mem, at, 0x10000B, 0x401000, 0xFFFF800000001000ull, 1, 0x246, 0x1F80);
  CHECK(!apply_context(p, at, &c));
  // reserved MXCSR bits would fault FXRSTOR: masked
  build_context(mem, at, 0x10000B, 0x401000, 0x7FFF8000, 1, 0x246, 0xFFFFFFFFu);
  CHECK(apply_context(p, at, &c) && c.fpu[26] == 0 && c.fpu[27] == 0 && c.fpu[24] == 0xBF);
  // not an x64 context
  build_context(mem, at, 0x10000B & ~0x100000u, 0x401000, 0x7FFF8000, 1, 0x246, 0x1F80);
  CHECK(!apply_context(p, at, &c));
  // truncated: the CONTEXT runs off the end of the memory
  build_context(mem, kBase + kSize - kContextBytes, 0x10000B, 0x401000, 0x7FFF8000, 1, 0x246, 0x1F80);
  CHECK(apply_context(p, kBase + kSize - kContextBytes, &c));
  CHECK(!apply_context(p, kBase + kSize - kContextBytes + 1, &c));
  CHECK(!apply_context(p, 0x1000, &c));
}

// Bit flips of a good context must never make the kernel accept something that would fault it.
static void test_flips() {
  FakeMemory mem;
  Host host;
  Process p(1, ProcessBinding{SyscallAbi::Windows, UserArch::X86_64, syscall_interface(SyscallAbi::Windows, UserArch::X86_64)}, mem, host);
  const uint64_t at = kBase + 0x1000;
  for (uint32_t bit = 0; bit < kContextBytes * 8; ++bit) {
    build_context(mem, at, 0x10000B, 0x401000, 0x7FFF8000, 1, 0x246, 0x1F80);
    mem.bytes[at - kBase + bit / 8] ^= uint8_t(1u << (bit % 8));
    X86Context c;
    if (!apply_context(p, at, &c)) continue;
    CHECK(c.rip < 0x0000800000000000ull && c.gpr[X86Context::kRsp] < 0x0000800000000000ull);
    CHECK((c.rflags & ~uint64_t{0x0DD5 | 0x202}) == 0);
    uint32_t mxcsr = uint32_t(c.fpu[24]) | uint32_t(c.fpu[25]) << 8 | uint32_t(c.fpu[26]) << 16 | uint32_t(c.fpu[27]) << 24;
    CHECK((mxcsr & ~0xFFBFu) == 0);
  }
}

static void test_services() {
  FakeMemory mem;
  Host host;
  Process p(1, ProcessBinding{SyscallAbi::Windows, UserArch::X86_64, syscall_interface(SyscallAbi::Windows, UserArch::X86_64)}, mem, host);
  const ISyscallInterface* iface = syscall_interface(SyscallAbi::Windows, UserArch::X86_64);
  const uint64_t at = kBase + 0x1000;
  build_context(mem, at, 0x10000B, 0x401000, 0x7FFF8000, 1, 0x246, 0x1F80);
  SyscallRequest r;
  r.number = uint64_t(WindowsSyscallNumber::NtContinue);
  r.args[0] = at;
  CHECK(iface->dispatch(p, r) == 0);
  uint64_t where = 0;
  CHECK(p.take_context_restore(&where) && where == at && !p.take_context_restore(&where));
  r.args[0] = 0x1000;      // not mapped
  CHECK(iface->dispatch(p, r) == 0xC0000005u);
  CHECK(!p.take_context_restore(&where));
  // NtRaiseException is the last chance: the process ends with the exception code
  mem.put32(kBase + 0x2000, 0xE06D7363u);
  r.number = uint64_t(WindowsSyscallNumber::NtRaiseException);
  r.args[0] = kBase + 0x2000;
  CHECK(iface->dispatch(p, r) == 0 && p.exited() && p.exit_code() == 0xE06D7363u);
  p.set_exception_dispatcher(0x180001000);
  CHECK(p.exception_dispatcher() == 0x180001000);
}

struct MallocAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t align) override { return aligned_alloc(align, (size + align - 1) / align * align); }
  void deallocate(void* p) override { free(p); }
};

// A wrapped service: a Windows-shaped stub of a function ntdll.dll implements in C, its number with kWindowsWrappedServiceFlag in EAX; the address after its RET
// says where the thread goes on (the C function).
static void test_wrapped_stub() {
  FakeMemory mem;
  Host host;
  MallocAllocator allocator;
  AddressSpace space(allocator);
  constexpr uint64_t kCode = 0x180001000ull, kData = 0x180010000ull;
  CHECK(space.map(kCode, 0x1000, kProtRead | kProtExecute) && space.map(kData, 0x1000, kProtRead | kProtWrite));
  Process p(1, ProcessBinding{SyscallAbi::Windows, UserArch::X86_64, syscall_interface(SyscallAbi::Windows, UserArch::X86_64)}, mem, host);
  p.attach_address_space(space, 0x10000000);
  const ISyscallInterface* iface = syscall_interface(SyscallAbi::Windows, UserArch::X86_64);
  // the stub of NtCreateFile at kBase + 0x3000: 4C 8B D1 | B8 <number | 0x10000> | 0F 05 | C3 | <address of the C function>
  const uint64_t stub = kBase + 0x3000;
  const uint32_t wrapped = uint32_t(WindowsSyscallNumber::NtCreateFile) | kWindowsWrappedServiceFlag;
  const uint8_t head[11] = {0x4C, 0x8B, 0xD1, 0xB8, uint8_t(wrapped), uint8_t(wrapped >> 8), uint8_t(wrapped >> 16), uint8_t(wrapped >> 24), 0x0F, 0x05, 0xC3};
  for (int i = 0; i < 11; ++i) mem.bytes[stub - kBase + i] = head[i];
  mem.put64(stub + 11, kCode + 0x40);
  SyscallRequest r;
  r.number = wrapped;
  r.user_pc = stub + 10;      // (after SYSCALL: the RET)
  r.args[0] = 0x1111;
  uint64_t where = 0;
  CHECK(iface->dispatch(p, r) == 0 && p.take_resume_at(&where) && where == kCode + 0x40 && !p.take_resume_at(&where));
  // a decoded SYSCALL knows where it was made: RCX
  X86UserRegisters regs;
  regs.rax = wrapped; regs.rcx = stub + 10; regs.r10 = 0x1111;
  SyscallRequest decoded;
  CHECK(decode_x86_64(SyscallAbi::Windows, regs, &decoded) && decoded.user_pc == stub + 10 && decoded.args[0] == 0x1111);
  // never to data, nor to what is not mapped, nor from a stub that cannot be read
  mem.put64(stub + 11, kData);
  CHECK(iface->dispatch(p, r) == 0xC0000005u && !p.take_resume_at(&where));
  mem.put64(stub + 11, 0x7000000000ull);
  CHECK(iface->dispatch(p, r) == 0xC0000005u && !p.take_resume_at(&where));
  r.user_pc = kBase + kSize - 4;      // (its 8 bytes run past the memory)
  CHECK(iface->dispatch(p, r) == 0xC0000005u && !p.take_resume_at(&where));
  r.user_pc = ~uint64_t{0} - 2;      // (wraps)
  CHECK(iface->dispatch(p, r) == 0xC0000005u && !p.take_resume_at(&where));
  r.user_pc = 0;
  CHECK(iface->dispatch(p, r) == 0xC0000005u && !p.take_resume_at(&where));
  // the flag with a number that is no service, or another bit above it, is no wrapped service
  r.user_pc = stub + 10;
  mem.put64(stub + 11, kCode + 0x40);
  r.number = kWindowsWrappedServiceFlag | kWindowsServiceCount;
  CHECK(iface->dispatch(p, r) == kStatusInvalidSystemService && !p.take_resume_at(&where));
  r.number = (kWindowsWrappedServiceFlag << 1) | uint32_t(WindowsSyscallNumber::NtCreateFile);
  CHECK(iface->dispatch(p, r) == kStatusInvalidSystemService && !p.take_resume_at(&where));
}

// ---- a 32-bit program (i386): its own CONTEXT (0x2CC bytes) and EXCEPTION_RECORD (0x50 bytes) ----
static ProcessBinding binding32() { return ProcessBinding{SyscallAbi::Windows, UserArch::X86_32, syscall_interface(SyscallAbi::Windows, UserArch::X86_32)}; }
static X86Context registers32() {
  X86Context at;
  for (int i = 0; i < 8; ++i) at.gpr[i] = 0x1000 + uint64_t(i);
  at.gpr[X86Context::kRsp] = kBase + kSize - 0x104;
  at.rip = 0x401234;
  at.rflags = 0x246;
  at.fpu[0] = 0x7F; at.fpu[1] = 0x03;        // the x87 control word 0x037F
  at.fpu[2] = 0x00; at.fpu[3] = 0x38;        // status: top of stack = 7
  at.fpu[4] = 0x80;                          // the register in use is the physical one 7, which is ST(0)
  at.fpu[32 + 7] = 0xA0; at.fpu[32 + 8] = 0x00; at.fpu[32 + 9] = 0x40;      // ST(0) = 2.5
  at.fpu[24] = 0x80; at.fpu[25] = 0x1F;      // MXCSR 0x1F80
  at.fpu[160] = 0x77;                        // XMM0
  return at;
}

static void test_dispatch32() {
  FakeMemory mem;
  Host host;
  Process p(1, binding32(), mem, host);
  const X86Context at = registers32();
  X86Context entry;
  ExceptionInfo info;
  info.code = 0xC0000005u;
  info.address = 0x401234;
  info.count = 2;
  info.information[0] = 1;
  info.information[1] = 0x20;
  CHECK(dispatch_exception(p, at, info, 0x70001000, &entry));
  const uint64_t sp = entry.gpr[X86Context::kRsp];
  CHECK(entry.rip == 0x70001000 && (sp & 15) == 0 && sp < at.gpr[X86Context::kRsp] && sp >= kBase);
  const uint64_t record = mem.u32(sp), context = mem.u32(sp + 4);      // the two arguments, as a call leaves them less its return address
  CHECK(record == sp + 8 && context == record + kExceptionRecordBytes32 && context + kContextBytes32 <= at.gpr[X86Context::kRsp]);
  CHECK(mem.u32(record) == 0xC0000005u && mem.u32(record + 4) == 0 && mem.u32(record + 8) == 0 && mem.u32(record + 12) == 0x401234 && mem.u32(record + 16) == 2 &&
        mem.u32(record + 20) == 1 && mem.u32(record + 24) == 0x20);
  CHECK(mem.u32(context) == 0x1002F);      // i386: control, integer, segments, floating point, extended registers
  CHECK(mem.u32(context + 0x9C) == 0x1007 && mem.u32(context + 0xA0) == 0x1006 && mem.u32(context + 0xA4) == 0x1003 && mem.u32(context + 0xA8) == 0x1002 &&
        mem.u32(context + 0xAC) == 0x1001 && mem.u32(context + 0xB0) == 0x1000);      // Edi Esi Ebx Edx Ecx Eax
  CHECK(mem.u32(context + 0xB4) == 0x1005 && mem.u32(context + 0xB8) == 0x401234 && mem.u32(context + 0xBC) == 0x23 && mem.u32(context + 0xC0) == 0x246 &&
        mem.u32(context + 0xC4) == uint32_t(at.gpr[X86Context::kRsp]) && mem.u32(context + 0xC8) == 0x2B);      // Ebp Eip SegCs EFlags Esp SegSs
  CHECK(mem.u32(context + 0x8C) == 0x2B && mem.u32(context + 0x90) == 0x53 && mem.u32(context + 0x94) == 0x2B && mem.u32(context + 0x98) == 0x2B);      // SegGs SegFs SegEs SegDs
  // FloatSave: the control word, the status word, the full tag word (register 7 valid, the others empty), then the registers, ten bytes each
  // (as 64-bit Windows gives them to a WoW64 thread: the upper halves zero)
  CHECK(mem.u32(context + 0x1C) == 0x037Fu && mem.u32(context + 0x20) == 0x3800u && mem.u32(context + 0x24) == 0x3FFFu);
  CHECK(mem.bytes[context + 0x1C + 28 + 7 - kBase] == 0xA0 && mem.bytes[context + 0x1C + 28 + 9 - kBase] == 0x40);
  CHECK(mem.bytes[context + 0xCC + 160 - kBase] == 0x77 && mem.bytes[context + 0xCC + 24 - kBase] == 0x80);      // the FXSAVE image: XMM0, MXCSR
  // a breakpoint: the CONTEXT is at the INT3 itself
  info.code = 0x80000003u;
  info.address = 0x401233;
  info.count = 1;
  CHECK(dispatch_exception(p, at, info, 0x70001000, &entry));
  CHECK(mem.u32(mem.u32(entry.gpr[X86Context::kRsp] + 4) + 0xB8) == 0x401233);
  // no room on the stack, a stack that is not a 32-bit program's, or no dispatcher: not delivered
  X86Context bad = at;
  bad.gpr[X86Context::kRsp] = kBase + 0x100;
  CHECK(!dispatch_exception(p, bad, info, 0x70001000, &entry));
  bad.gpr[X86Context::kRsp] = 0x1000;
  CHECK(!dispatch_exception(p, bad, info, 0x70001000, &entry));
  bad.gpr[X86Context::kRsp] = 0x80000100ull;
  CHECK(!dispatch_exception(p, bad, info, 0x70001000, &entry));
  CHECK(!dispatch_exception(p, at, info, 0, &entry));
  info.count = 16;
  CHECK(!dispatch_exception(p, at, info, 0x70001000, &entry));
}

static void test_context32() {
  FakeMemory mem;
  Host host;
  Process p(1, binding32(), mem, host);
  const uint64_t at = kBase + 0x1000;
  const X86Context from = registers32();
  // GetThreadContext writes the parts the flags ask for and leaves the rest of the record alone
  for (uint32_t i = 0; i < kContextBytes32; ++i) mem.bytes[at - kBase + i] = 0xEE;
  mem.put32(at, 0x10001);      // control only
  CHECK(store_context(p, at, from));
  CHECK(mem.u32(at + 0xB8) == 0x401234 && mem.u32(at + 0xC4) == uint32_t(from.gpr[X86Context::kRsp]) && mem.u32(at + 0xB4) == 0x1005);
  CHECK(mem.u32(at + 0xB0) == 0xEEEEEEEEu && mem.u32(at + 0x1C) == 0xEEEEEEEEu && mem.u32(at + 0xCC) == 0xEEEEEEEEu);
  mem.put32(at, 0x1002F);
  CHECK(store_context(p, at, from));
  // and SetThreadContext / NtContinue reads it back: the same registers
  X86Context c;
  for (uint64_t& value : c.gpr) value = 0xDEADBEEF00000000ull;
  CHECK(apply_context(p, at, &c));
  for (int i = 0; i < 8; ++i) CHECK(c.gpr[i] == from.gpr[i]);
  CHECK(c.rip == 0x401234 && c.rflags == 0x246 && c.fpu[160] == 0x77 && c.fpu[24] == 0x80 && c.fpu[25] == 0x1F);
  // the x87 state from the FloatSave area alone (no extended registers): the SSE registers stay what they were
  mem.put32(at, 0x10008);
  X86Context x87;
  x87.fpu[160] = 0x99;
  x87.fpu[24] = 0x80; x87.fpu[25] = 0x1F;
  CHECK(apply_context(p, at, &x87));
  CHECK(x87.fpu[0] == 0x7F && x87.fpu[1] == 0x03 && x87.fpu[3] == 0x38 && x87.fpu[4] == 0x80 && x87.fpu[32 + 7] == 0xA0 && x87.fpu[32 + 9] == 0x40 && x87.fpu[160] == 0x99 &&
        x87.fpu[24] == 0x80);
  // a program cannot give itself privileged flags, or addresses that are not a 32-bit program's
  mem.put32(at, 0x10001);
  mem.put32(at + 0xC0, 0x00243246u | 0x100);      // IOPL 3, NT, VM, AC, TF
  CHECK(apply_context(p, at, &c) && (c.rflags & 0x3000) == 0 && !(c.rflags & 0x4000) && !(c.rflags & 0x20000) && !(c.rflags & 0x40000) && (c.rflags & 0x200));
  mem.put32(at + 0xB8, 0x80000000u);
  CHECK(!apply_context(p, at, &c));
  mem.put32(at + 0xB8, 0x401000);
  mem.put32(at + 0xC4, 0xFFFFF000u);
  CHECK(!apply_context(p, at, &c));
  mem.put32(at + 0xC4, 0x7FFF8000u);
  CHECK(apply_context(p, at, &c));
  mem.put32(at, 0x10000B);      // an x64 CONTEXT's flags: not this program's
  CHECK(!apply_context(p, at, &c) && !store_context(p, at, from));
  // MXCSR's reserved bits (loading them would fault in the kernel)
  mem.put32(at, 0x10020);
  mem.put32(at + 0xCC + 24, 0xFFFFFFFFu);
  CHECK(apply_context(p, at, &c) && c.fpu[26] == 0 && c.fpu[27] == 0 && c.fpu[24] == 0xBF);
  // truncated: a CONTEXT that runs off the end of the mapped memory
  mem.put32(kBase + kSize - kContextBytes32, 0x10001);
  mem.put32(kBase + kSize - kContextBytes32 + 0xB8, 0x401000);
  mem.put32(kBase + kSize - kContextBytes32 + 0xC4, 0x7FFF8000u);
  CHECK(apply_context(p, kBase + kSize - kContextBytes32, &c));
  CHECK(!apply_context(p, kBase + kSize - kContextBytes32 + 1, &c) && !store_context(p, kBase + kSize - kContextBytes32 + 1, from));
  CHECK(!apply_context(p, 0x1000, &c));
}

// Bit flips of a good 32-bit context must never make the kernel accept something that would fault it.
static void test_flips32() {
  FakeMemory mem;
  Host host;
  Process p(1, binding32(), mem, host);
  const uint64_t at = kBase + 0x1000;
  const X86Context from = registers32();
  std::vector<uint8_t> good;
  mem.put32(at, 0x1002F);
  CHECK(store_context(p, at, from));
  good.assign(mem.bytes.begin() + 0x1000, mem.bytes.begin() + 0x1000 + kContextBytes32);
  for (uint32_t bit = 0; bit < kContextBytes32 * 8; ++bit) {
    for (uint32_t i = 0; i < kContextBytes32; ++i) mem.bytes[0x1000 + i] = good[i];
    mem.bytes[0x1000 + bit / 8] ^= uint8_t(1u << (bit % 8));
    X86Context c;
    if (!apply_context(p, at, &c)) continue;
    CHECK(c.rip < 0x80000000ull && c.gpr[X86Context::kRsp] < 0x80000000ull);
    for (int i = 0; i < 8; ++i) CHECK((c.gpr[i] >> 32) == 0);
    CHECK((c.rflags & ~uint64_t{0x0DD5 | 0x202}) == 0);
    const uint32_t mxcsr = uint32_t(c.fpu[24]) | uint32_t(c.fpu[25]) << 8 | uint32_t(c.fpu[26]) << 16 | uint32_t(c.fpu[27]) << 24;
    CHECK((mxcsr & ~0xFFBFu) == 0);
  }
}

// A 64-bit debugger and a thread of a 32-bit program: the x64 CONTEXT shows the 32-bit code segment, the WOW64_CONTEXT layout is used whatever the caller's width,
// CONTEXT_EXCEPTION_REQUEST is answered, and the WoW64 CPU area has the layout RtlWow64GetCpuAreaInfo describes.
static void test_wow64_views() {
  FakeMemory mem;
  Host host;
  const ProcessBinding binding64{SyscallAbi::Windows, UserArch::X86_64, syscall_interface(SyscallAbi::Windows, UserArch::X86_64)};
  Process p(1, binding64, mem, host);
  const uint64_t at = kBase + 0x1000;
  const X86Context from = registers32();
  // the x64 CONTEXT of a thread that runs 32-bit code
  for (uint32_t i = 0; i < kContextBytes; ++i) mem.bytes[at - kBase + i] = 0;
  mem.put32(at + 0x30, kContextAmd64 | kContextControl | kContextSegments | kContextExceptionRequest);
  CHECK(store_context(p, at, from, ContextView{false, true, true}));
  CHECK(mem.u32(at + 0x30) == (kContextAmd64 | kContextControl | kContextSegments | kContextExceptionRequest | kContextExceptionReporting | kContextServiceActive));
  CHECK((mem.u32(at + 0x38) & 0xFFFF) == 0x23 && (mem.u32(at + 0x40) & 0xFFFF) == 0x2B && (mem.u32(at + 0x3E) & 0xFFFF) == 0x53 && (mem.u32(at + 0x3A) & 0xFFFF) == 0x2B && (mem.u32(at + 0x42) & 0xFFFF) == 0x2B);
  CHECK(mem.u64(at + 0xF8) == 0x401234);
  // ... and of a 64-bit thread, not in a system service: CONTEXT_EXCEPTION_REPORTING alone; without the request the flags stay as they were
  mem.put32(at + 0x30, kContextAmd64 | kContextControl | kContextExceptionRequest | kContextServiceActive);
  CHECK(store_context(p, at, from, ContextView{false, false, false}));
  CHECK(mem.u32(at + 0x30) == (kContextAmd64 | kContextControl | kContextExceptionRequest | kContextExceptionReporting) && (mem.u32(at + 0x38) & 0xFFFF) == 0x33);
  mem.put32(at + 0x30, kContextAmd64 | kContextControl);
  CHECK(store_context(p, at, from, ContextView{false, true, true}) && mem.u32(at + 0x30) == (kContextAmd64 | kContextControl));
  // setting it: 32-bit code cannot be put above 2 GiB, 64-bit code can
  mem.put64(at + 0xF8, 0x80001000ull);
  X86Context c;
  CHECK(!apply_context(p, at, &c, ContextView{false, true, false}));
  CHECK(apply_context(p, at, &c, ContextView{false, false, false}) && c.rip == 0x80001000ull);
  mem.put64(at + 0xF8, 0x401000);
  CHECK(apply_context(p, at, &c, ContextView{false, true, false}) && c.rip == 0x401000);
  // the WOW64_CONTEXT, from a 64-bit process
  for (uint32_t i = 0; i < kContextBytes32; ++i) mem.bytes[at - kBase + i] = 0x55;
  mem.put32(at, 0x1003Fu | kContextExceptionRequest);
  CHECK(store_context(p, at, from, ContextView{true, true, false}));
  CHECK(mem.u32(at) == (0x1003Fu | kContextExceptionRequest | kContextExceptionReporting));
  CHECK(mem.u32(at + 0xB8) == 0x401234 && mem.u32(at + 0xBC) == 0x23 && mem.u32(at + 0xC0) == 0x246 && mem.u32(at + 0xB0) == 0x1000);
  CHECK(mem.u32(at + 0x04) == 0x55555555u);      // (the debug registers are not among the parts written)
  for (uint64_t& value : c.gpr) value = 0;
  CHECK(apply_context(p, at, &c, ContextView{true, true, false}) && c.rip == 0x401234 && c.gpr[X86Context::kRax] == 0x1000);
  mem.put32(at, kContextAmd64 | kContextControl);      // (an x64 CONTEXT's flags in a WOW64_CONTEXT)
  CHECK(!store_context(p, at, from, ContextView{true, true, false}) && !apply_context(p, at, &c, ContextView{true, true, false}));
  // the x87 opcode (FOP) travels in the upper half of FloatSave.ErrorSelector, both ways
  X86Context with_opcode = from;
  with_opcode.fpu[6] = 0xD9; with_opcode.fpu[7] = 0x05;      // FOP 0x5D9
  with_opcode.fpu[12] = 0x23;                                  // FCS
  mem.put32(at, 0x10008);
  CHECK(store_context(p, at, with_opcode, ContextView{true, true, false}));
  CHECK(mem.u32(at + 0x1C + 16) == (0x23u | 0x5D9u << 16));
  X86Context back;
  CHECK(apply_context(p, at, &back, ContextView{true, true, false}) && back.fpu[6] == 0xD9 && back.fpu[7] == 0x05 && back.fpu[12] == 0x23);
  // the CPU area: WOW64_CPURESERVED {Flags, Machine}, the context at 4 with WOW64_CONTEXT_ALL, ContextEx at 0x2D0
  const uint64_t area = kBase + 0x3000;
  for (uint32_t i = 0; i < kWow64CpuAreaBytes + 8; ++i) mem.bytes[area - kBase + i] = 0xEE;
  CHECK(write_wow64_cpu_area(p, area, from));
  CHECK((mem.u32(area) & 0xFFFF) == 0 && (mem.u32(area + 2) & 0xFFFF) == 0x014C && mem.u32(area + 4) == 0x1003Fu);
  CHECK(mem.u32(area + 4 + 0xB8) == 0x401234 && mem.u32(area + 4 + 0xBC) == 0x23 && mem.u32(area + 4 + 0xB0) == 0x1000 && mem.u32(area + 4 + 0xCC + 24) == 0x1F80);
  CHECK(mem.u64(area + 0x2D0) == 0 && mem.bytes[area + kWow64CpuAreaBytes - kBase] == 0xEE);      // (nothing past its end)
  CHECK(!write_wow64_cpu_area(p, kBase + kSize - kWow64CpuAreaBytes + 1, from));      // truncated
}


// A user APC through KiUserApcDispatcher, as the kernel delivers it (Windows' APC_STACK_LAYOUT: what the dispatcher, its unwind information and the programs
// that hook it read).
static void test_user_apc() {
  FakeMemory mem;
  Host host;
  Process p(1, ProcessBinding{SyscallAbi::Windows, UserArch::X86_64, syscall_interface(SyscallAbi::Windows, UserArch::X86_64)}, mem, host);
  X86Context at, entry;
  for (int i = 0; i < 16; ++i) at.gpr[i] = 0x1000 + uint64_t(i);
  at.gpr[X86Context::kRax] = 0xC0;      // STATUS_USER_APC: the wait's status, which the CONTEXT carries back
  at.gpr[X86Context::kRsp] = kBase + kSize - 0x108;
  at.rip = 0x401234;
  at.rflags = 0x246;
  at.fpu[160] = 0x77;      // XMM0
  UserApc apc{0x402000, 0x1234, 0x5678, 0xDEADBEEF, 0};
  CHECK(dispatch_user_apc(p, at, apc, 0x180002000, &entry));
  const uint64_t frame = entry.gpr[X86Context::kRsp];
  CHECK(entry.rip == 0x180002000 && frame % 64 == 0 && frame + 0x560 <= at.gpr[X86Context::kRsp] && frame >= kBase);
  // P1Home..P4Home: the arguments and the routine; the CONTEXT the thread goes on from
  CHECK(mem.u64(frame) == 0x1234 && mem.u64(frame + 8) == 0x5678 && mem.u64(frame + 0x10) == 0xDEADBEEF && mem.u64(frame + 0x18) == 0x402000);
  CHECK(mem.u32(frame + 0x30) == 0x10000F && mem.u64(frame + 0x78) == 0xC0 && mem.u64(frame + 0x98) == at.gpr[X86Context::kRsp] && mem.u64(frame + 0xF8) == 0x401234);
  CHECK(mem.u32(frame + 0x44) == 0x246 && mem.u16(frame + 0x38) == 0x33 && mem.bytes[frame + 0x1A0 - kBase] == 0x77);
  // CONTEXT_EX: All -0x4D0/0x4F0, Legacy -0x4D0/0x4D0, XState none
  CHECK(mem.u32(frame + 0x4D0) == uint32_t(-0x4D0) && mem.u32(frame + 0x4D4) == 0x4F0 && mem.u32(frame + 0x4D8) == uint32_t(-0x4D0) && mem.u32(frame + 0x4DC) == 0x4D0 &&
        mem.u32(frame + 0x4E0) == 0x20 && mem.u32(frame + 0x4E4) == 0);
  // KCONTINUE_ARGUMENT: KCONTINUE_RESUME, TEST_ALERT | DELIVER_APC after a normal APC
  CHECK(mem.u32(frame + 0x4F0) == 1 && mem.u32(frame + 0x4F4) == 3);
  // APC_CALLBACK_DATA: Parameter, ContextRecord
  CHECK(mem.u64(frame + 0x510) == 0x5678 && mem.u64(frame + 0x518) == frame);
  // the machine frame
  CHECK(mem.u64(frame + 0x530) == 0x401234 && mem.u64(frame + 0x538) == 0x33 && mem.u64(frame + 0x540) == 0x246 && mem.u64(frame + 0x548) == at.gpr[X86Context::kRsp] &&
        mem.u64(frame + 0x550) == 0x2B);
  // a special APC continues with DELIVER_APC only; QUEUE_USER_APC_CALLBACK_DATA_CONTEXT passes the APC_CALLBACK_DATA as the second argument
  apc.flags = 1 | 0x10000;
  CHECK(dispatch_user_apc(p, at, apc, 0x180002000, &entry));
  const uint64_t frame2 = entry.gpr[X86Context::kRsp];
  CHECK(mem.u32(frame2 + 0x4F4) == 2 && mem.u64(frame2 + 8) == frame2 + 0x510 && mem.u64(frame2 + 0x510) == 0x5678 && mem.u64(frame2 + 0x518) == frame2);
  // no room, or no dispatcher
  X86Context low = at;
  low.gpr[X86Context::kRsp] = kBase + 0x100;
  CHECK(!dispatch_user_apc(p, low, apc, 0x180002000, &entry));
  CHECK(!dispatch_user_apc(p, at, apc, 0, &entry));

  // The kernel's choice (windowsabi::deliver_user_apc): a special APC at any return, first; a normal one only when the thread may take it; one without a routine
  // only ends the wait (STATUS_USER_APC becomes STATUS_SUCCESS when nothing else was queued).
  p.set_apc_dispatcher(0x180002000);
  p.register_main_thread(p.main_thread_id(), 0x7FF00000);
  Process::ThreadRecord* record = p.find_thread(p.main_thread_id());
  CHECK(record != nullptr);
  if (!record) return;
  CHECK(Process::queue_apc(*record, Process::ThreadRecord::Apc{0x402000, 1, 2, 3}));
  CHECK(!Process::special_apc_queued(*record));
  Process::ThreadRecord::Apc special{0x403000, 4, 5, 6};
  special.flags = 1;
  CHECK(Process::queue_apc(*record, special));
  CHECK(Process::special_apc_queued(*record) && Process::any_special_apc_queued());
  X86Context now = at;
  CHECK(windowsabi::deliver_user_apc(p, p.main_thread_id(), &now, false, false));      // the special one, at an ordinary return
  CHECK(now.rip == 0x180002000 && mem.u64(now.gpr[X86Context::kRsp] + 0x18) == 0x403000 && !Process::special_apc_queued(*record) && record->apc_count == 1);
  now = at;
  CHECK(!windowsabi::deliver_user_apc(p, p.main_thread_id(), &now, false, false) && now.rip == at.rip);      // the normal one waits for an alertable state
  CHECK(windowsabi::deliver_user_apc(p, p.main_thread_id(), &now, true, true) && mem.u64(now.gpr[X86Context::kRsp] + 0x18) == 0x402000 && record->apc_count == 0);
  CHECK(Process::queue_apc(*record, Process::ThreadRecord::Apc{0, 0, 0, 0}));
  now = at;
  CHECK(!windowsabi::deliver_user_apc(p, p.main_thread_id(), &now, true, true) && now.gpr[X86Context::kRax] == 0 && record->apc_count == 0);
  // a frame the stack cannot take: the APC stays queued
  CHECK(Process::queue_apc(*record, special));
  now = low;
  CHECK(!windowsabi::deliver_user_apc(p, p.main_thread_id(), &now, false, false) && record->apc_count == 1 && Process::special_apc_queued(*record));
}

static void test_user_apc32() {
  FakeMemory mem;
  Host host;
  Process p(1, binding32(), mem, host);
  const X86Context at = registers32();
  X86Context entry;
  UserApc apc{0x402000, 0x1234, 0x5678, 0xDEADBEEF, 0};
  CHECK(dispatch_user_apc(p, at, apc, 0x70002000, &entry));
  const uint64_t frame = entry.gpr[X86Context::kRsp];
  CHECK(entry.rip == 0x70002000 && frame % 16 == 0 && frame + 0x308 <= at.gpr[X86Context::kRsp] && frame >= kBase);
  // routine, arguments, TestAlert (TRUE after a normal APC)
  CHECK(mem.u32(frame) == 0x402000 && mem.u32(frame + 4) == 0x1234 && mem.u32(frame + 8) == 0x5678 && mem.u32(frame + 12) == 0xDEADBEEF && mem.u32(frame + 16) == 1);
  // the CONTEXT at 0x14: i386 flags, Eip, Esp, Eax
  CHECK(mem.u32(frame + 0x14) == 0x1002F && mem.u32(frame + 0x14 + 0xB8) == 0x401234 && mem.u32(frame + 0x14 + 0xC4) == uint32_t(at.gpr[X86Context::kRsp]) &&
        mem.u32(frame + 0x14 + 0xB0) == 0x1000 && mem.u32(frame + 0x14 + 0xBC) == 0x23);
  // CONTEXT_EX at 0x2E0, APC_CALLBACK_DATA at 0x2F8
  CHECK(mem.u32(frame + 0x2E0) == uint32_t(-0x2CC) && mem.u32(frame + 0x2E4) == 0x2CC + 0x18 && mem.u32(frame + 0x2EC) == 0x2CC && mem.u32(frame + 0x2F0) == 0x18);
  CHECK(mem.u32(frame + 0x2F8) == 0x5678 && mem.u32(frame + 0x2FC) == frame + 0x14);
  apc.flags = 1 | 0x10000;
  CHECK(dispatch_user_apc(p, at, apc, 0x70002000, &entry));
  const uint64_t frame2 = entry.gpr[X86Context::kRsp];
  CHECK(mem.u32(frame2 + 16) == 0 && mem.u32(frame2 + 8) == frame2 + 0x2F8);
  X86Context bad = at;
  bad.gpr[X86Context::kRsp] = 0x80000100ull;
  CHECK(!dispatch_user_apc(p, bad, apc, 0x70002000, &entry));
}

// KeUserModeCallback's entry into KiUserCallbackDispatcher (enter_user_callback): the input on the stack, Windows' frame, and the registers the thread enters with -
// the nonvolatile ones zero but RBP, the floating-point state left alone (the CONTEXT has no CONTEXT_FLOATING_POINT).
static void test_user_callback() {
  FakeMemory mem;
  Host host;
  Process p(1, ProcessBinding{SyscallAbi::Windows, UserArch::X86_64, syscall_interface(SyscallAbi::Windows, UserArch::X86_64)}, mem, host);
  X86Context at;
  for (int i = 0; i < 16; ++i) at.gpr[i] = 0x1000 + uint64_t(i);
  at.gpr[X86Context::kRsp] = kBase + kSize - 0x108;
  at.rip = 0x401234;
  at.rflags = 0x246;
  const uint8_t input[20] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20};
  uint64_t entry_at = 0;
  CHECK(!enter_user_callback(p, at, 0, ConstByteView(input), &entry_at));      // no dispatcher
  p.set_callback_dispatcher(0x180003000);
  CHECK(enter_user_callback(p, at, 7, ConstByteView(input), &entry_at));
  X86Context entry = at;
  CHECK(apply_context(p, entry_at, &entry));
  const uint64_t frame = entry.gpr[X86Context::kRsp], top = at.gpr[X86Context::kRsp];
  CHECK(entry.rip == 0x180003000 && frame % 16 == 0 && entry_at + kContextBytes <= frame);
  CHECK(mem.u32(entry_at + 0x30) == 0x100007);      // CONTEXT_CONTROL | INTEGER | SEGMENTS: the x87 and SSE state are not in it
  const uint64_t input_at = mem.u64(frame + 0x20);
  CHECK(input_at == frame + 0x58 && input_at + sizeof(input) <= top && top - (input_at + sizeof(input)) <= 16 && mem.u32(frame + 0x28) == sizeof(input) &&
        mem.u32(frame + 0x2C) == 7);
  bool same = true;
  for (uint32_t i = 0; i < sizeof(input); ++i) same &= mem.bytes[input_at - kBase + i] == input[i];
  CHECK(same);
  // the machine frame of the service's caller
  CHECK(mem.u64(frame + 0x30) == 0x401234 && mem.u64(frame + 0x38) == 0x33 && mem.u64(frame + 0x40) == 0x246 && mem.u64(frame + 0x48) == top && mem.u64(frame + 0x50) == 0x2B);
  CHECK(entry.gpr[X86Context::kRbx] == 0 && entry.gpr[X86Context::kRsi] == 0 && entry.gpr[X86Context::kRdi] == 0 && entry.gpr[X86Context::kR12] == 0 &&
        entry.gpr[X86Context::kR15] == 0 && entry.gpr[X86Context::kRbp] == at.gpr[X86Context::kRbp] && entry.gpr[X86Context::kRcx] == input_at &&
        entry.gpr[X86Context::kRdx] == sizeof(input) && entry.gpr[X86Context::kR8] == 7 && entry.rflags == 0x202);
  // a stack that cannot take it, an input too long
  X86Context low = at;
  low.gpr[X86Context::kRsp] = kBase + 0x100;
  CHECK(!enter_user_callback(p, low, 0, ConstByteView(input), &entry_at));
  std::vector<uint8_t> huge(kMaxUserCallbackInput + 1);
  CHECK(!enter_user_callback(p, at, 0, ConstByteView(huge.data(), huge.size()), &entry_at));
}

// The same for a 32-bit thread: the stack of a stdcall call (return address into the caller, ApiNumber, InputBuffer, Length), two zeros, the service's stack
// pointer, then the input, which ends less than 16 bytes below that stack pointer (what Wine's test_KiUserCallbackDispatcher checks).
static void test_user_callback32() {
  FakeMemory mem;
  Host host;
  Process p(1, binding32(), mem, host);
  const X86Context at = registers32();
  p.set_callback_dispatcher(0x70003000);
  const uint8_t input[24] = {0xAA, 0xBB};
  uint64_t entry_at = 0;
  CHECK(enter_user_callback(p, at, 3, ConstByteView(input), &entry_at));
  X86Context entry = at;
  CHECK(apply_context(p, entry_at, &entry));
  const uint64_t esp = entry.gpr[X86Context::kRsp], top = at.gpr[X86Context::kRsp] & 0xFFFFFFFFu;
  CHECK(entry.rip == 0x70003000 && esp % 16 == 12 && mem.u32(entry_at) == 0x10007);
  CHECK(mem.u32(esp) == uint32_t(at.rip) && mem.u32(esp + 4) == 3 && mem.u32(esp + 8) == esp + 28 && mem.u32(esp + 12) == sizeof(input) && mem.u32(esp + 16) == 0 &&
        mem.u32(esp + 20) == 0 && mem.u32(esp + 24) == top);
  CHECK(esp + 28 + sizeof(input) <= top && top - (esp + 28 + sizeof(input)) < 16 && mem.bytes[esp + 28 - kBase] == 0xAA && mem.bytes[esp + 29 - kBase] == 0xBB);
  CHECK(entry.gpr[X86Context::kRbx] == 0 && entry.gpr[X86Context::kRsi] == 0 && entry.gpr[X86Context::kRdi] == 0 && entry.gpr[X86Context::kRbp] == at.gpr[X86Context::kRbp]);
}

int main() {
  test_wrapped_stub();
  test_mapping();
  test_dispatch();
  test_apply();
  test_flips();
  test_services();
  test_dispatch32();
  test_context32();
  test_flips32();
  test_wow64_views();
  test_user_apc();
  test_user_apc32();
  test_user_callback();
  test_user_callback32();
  if (g_failed) { printf("WindowsExceptionTest: %d failed\n", g_failed); return 1; }
  printf("WindowsExceptionTest: all passed\n");
  return 0;
}
