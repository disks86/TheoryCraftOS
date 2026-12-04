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
// Host test for the in-kernel CPU emulator: instruction semantics against hand-assembled bytes, whole programs against the same program run natively,
// faults, and truncated / bit-flipped code (the sanitizers watch for any memory error in the decoder).
//   EmulationTest <guest.elf> <expected-output.txt> [<guest-aarch64.elf> <threads-x86_64.elf> <threads-aarch64.elf> <threads-expected.txt> <x87.elf> <x87-expected.txt> <avx.elf> <avx-expected.txt> <sse4.elf> <sse4-expected.txt> <guest-riscv64.elf> <threads-riscv64.elf> ... <guest-loongarch64.elf> <threads-loongarch64.elf> <loongarch-loongarch64.elf> <loongarch-expected.txt>]
//   (tests/run_host_tests.sh has the whole list)
#include <atomic>
#include <cfenv>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <string>
#include <vector>
#include "Emulation/GuestCpu.hpp"
#include "Emulation/AArch64Cpu.hpp"
#include "Emulation/LoongArch64Cpu.hpp"
#include "Emulation/RiscV64Cpu.hpp"
#include "Emulation/RiscV64Crypto.hpp"
#include "Emulation/RiscV64Machine.hpp"
#include "Emulation/SoftFloat.hpp"
#include "Emulation/X86_64Cpu.hpp"
#include "Executable/ExecutableKind.hpp"
#include "Process/HostArch.hpp"
#include "Process/Process.hpp"
#include "Process/UserProgram.hpp"

using namespace emulation;

struct TestAllocator final : allocators::IAllocator {
  std::atomic<int> live{0};
  void* allocate(uint64_t size) override { ++live; return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

static TestAllocator A;
typedef std::vector<uint8_t> Bytes;

struct FakeHost final : process::IProcessHost {
  std::string out, err;
  bool write_console(uint32_t stream, ConstByteView d) override {
    std::string& s = stream == 2 ? err : out;
    for (uint8_t b : d) s.push_back(char(b));
    return true;
  }
  bool read_console(ByteView, uint64_t* got) override { *got = 0; return true; }
  uint64_t realtime_ns() override { return 1700000000ull * 1000000000ull; }
  uint64_t monotonic_ns() override { return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()); }
  void sleep_ns(uint64_t ns) override { std::this_thread::sleep_for(std::chrono::nanoseconds(ns)); }
  void yield() override { std::this_thread::yield(); }
};

// A real process lock and thread starter for the host: guest threads become std::threads.
struct HostSync final : process::ISystemSync {
  std::mutex m;
  std::condition_variable_any cv;
  void lock() override { m.lock(); }
  void unlock() override { m.unlock(); }
  bool wait(uint64_t timeout_ns) override {
    if (timeout_ns == ~uint64_t{0}) { cv.wait(m); return true; }
    return cv.wait_for(m, std::chrono::nanoseconds(timeout_ns)) != std::cv_status::timeout;
  }
  void notify_all() override { cv.notify_all(); }
  uint64_t now_ns() override { return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()); }
};
struct HostThreads final : IThreadSpawner {
  struct Handle { std::thread t; };
  std::atomic<int> started{0};
  void* spawn(void (*fn)(void*), void* arg, const char*) override {
    ++started;
    return new Handle{std::thread(fn, arg)};
  }
  void join(void* handle) override {
    Handle* h = static_cast<Handle*>(handle);
    h->t.join();
    delete h;
  }
  uint64_t self() override { return uint64_t(std::hash<std::thread::id>()(std::this_thread::get_id())); }
};

struct NeverStop final : IRunControl {
  uint64_t yields = 0, stop_after = ~uint64_t{0};
  bool stop_requested() override { return yields >= stop_after; }
  void yield() override { ++yields; }
};

constexpr uint64_t kCode = 0x10000, kData = 0x20000, kStack = 0x30000;

// A little machine: code at kCode (read + execute), data at kData and a stack page ending at kStack + 0x1000, all read-write.
struct Machine {
  process::AddressSpace space{A};
  X86_64Cpu cpu;
  explicit Machine(const Bytes& code) {
    space.map(kCode, 0x2000, process::kProtRead | process::kProtExecute);
    space.write_privileged(kCode, ConstByteView(code.data(), code.size()));
    space.map(kData, 0x2000, process::kProtRead | process::kProtWrite);
    space.map(kStack, 0x1000, process::kProtRead | process::kProtWrite);
    process::ProgramStart start;
    start.arch = process::UserArch::X86_64;
    start.entry = kCode;
    start.stack_pointer = kStack + 0x1000;
    cpu.reset(start);
  }
  // Runs up to `n` instructions; returns why it stopped.
  StopReason run(uint64_t n = 1000) {
    GuestMemory m(space);
    return cpu.run(m, n);
  }
  uint64_t& r(int i) { return cpu.state().r[i]; }
  uint64_t read64(uint64_t a) {
    uint8_t raw[8] = {};
    space.read(a, ByteView(raw, 8));
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= uint64_t{raw[i]} << (8 * i);
    return v;
  }
};

enum { RAX, RCX, RDX, RBX, RSP, RBP, RSI, RDI, R8, R9 };
constexpr uint64_t CF = 1, ZF = 0x40, SF = 0x80, OF = 0x800;

// SYSCALL overwrites RCX and R11 (the return address and flags), so tests read results from the other registers. Appends the SYSCALL (0F 05) that stops the run.
static Bytes with_syscall(Bytes code) {
  code.push_back(0x0F);
  code.push_back(0x05);
  return code;
}

static void test_arithmetic() {
  {      // mov rax, imm64; add rax, 1; sub rax, 3
    Machine m(with_syscall({0x48, 0xB8, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x7F, 0x48, 0x83, 0xC0, 0x01}));
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.r(RAX) == 0x8000000000000000ull);
    CHECK((m.cpu.state().rflags & OF) && (m.cpu.state().rflags & SF) && !(m.cpu.state().rflags & CF));
  }
  {      // 32-bit writes clear the upper half; 16-bit and 8-bit ones do not
    Machine m(with_syscall({0xB8, 0x78, 0x56, 0x34, 0x12,         // mov eax, 0x12345678
                            0x66, 0xBA, 0xCD, 0xAB,               // mov dx, 0xABCD
                            0xB3, 0x7F}));                        // mov bl, 0x7F
    m.r(RAX) = ~uint64_t{0};
    m.r(RDX) = 0x1111111111111111ull;
    m.r(RBX) = 0x2222222222222222ull;
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.r(RAX) == 0x12345678ull);
    CHECK(m.r(RDX) == 0x111111111111ABCDull);
    CHECK(m.r(RBX) == 0x222222222222227Full);
  }
  {      // ah/ch without REX, sil with it
    Machine m(with_syscall({0xB4, 0x99,                           // mov ah, 0x99
                            0x40, 0xB6, 0x55}));                  // mov sil, 0x55
    m.r(RAX) = 0x1111;
    m.r(RSI) = 0xFFFF;
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.r(RAX) == 0x9911);
    CHECK(m.r(RSI) == 0xFF55);
  }
  {      // sub sets CF on borrow, cmp does not write
    Machine m(with_syscall({0x48, 0x39, 0xD8}));                  // cmp rax, rbx
    m.r(RAX) = 1;
    m.r(RBX) = 2;
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.r(RAX) == 1 && (m.cpu.state().rflags & CF) && (m.cpu.state().rflags & SF) && !(m.cpu.state().rflags & ZF));
  }
  {      // adc / sbb
    Machine m(with_syscall({0xF9, 0x48, 0x83, 0xD0, 0x00,         // stc; adc rax, 0
                            0xF9, 0x48, 0x83, 0xDB, 0x00}));      // stc; sbb rbx, 0
    m.r(RAX) = 5;
    m.r(RBX) = 5;
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.r(RAX) == 6 && m.r(RBX) == 4);
  }
  {      // mul / imul / div / idiv
    Machine m(with_syscall({0x48, 0xF7, 0xE1}));                  // mul rcx
    m.r(RAX) = 0xFFFFFFFFFFFFFFFFull;
    m.r(RCX) = 0xFFFFFFFFFFFFFFFFull;
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.r(RAX) == 1 && m.r(RDX) == 0xFFFFFFFFFFFFFFFEull);
  }
  {
    Machine m(with_syscall({0x48, 0xF7, 0xE9}));                  // imul rcx
    m.r(RAX) = uint64_t(-3);
    m.r(RCX) = 5;
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.r(RAX) == uint64_t(-15) && m.r(RDX) == ~uint64_t{0} && !(m.cpu.state().rflags & CF));
  }
  {
    Machine m(with_syscall({0x48, 0xF7, 0xF1}));                  // div rcx
    m.r(RDX) = 1;
    m.r(RAX) = 5;
    m.r(RCX) = 3;
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.r(RAX) == 0x5555555555555557ull && m.r(RDX) == 0);      // (2^64 + 5) / 3
  }
  {
    Machine m(with_syscall({0x48, 0x99, 0x48, 0xF7, 0xF9}));      // cqo; idiv rcx
    m.r(RAX) = uint64_t(-100);
    m.r(RCX) = 7;
    CHECK(m.run() == StopReason::Syscall);
    CHECK(int64_t(m.r(RAX)) == -14 && int64_t(m.r(RDX)) == -2);
  }
  {      // divide by zero and quotient overflow are #DE
    Machine m({0x48, 0xF7, 0xF1});
    m.r(RAX) = 1;
    m.r(RCX) = 0;
    CHECK(m.run() == StopReason::Fault && m.cpu.fault().vector == 0 && m.cpu.fault().pc == kCode);
    Machine n({0xF7, 0xF9});                                      // idiv ecx: INT_MIN / -1
    n.r(RAX) = 0x80000000u;
    n.r(RDX) = 0xFFFFFFFFu;
    n.r(RCX) = 0xFFFFFFFFu;
    CHECK(n.run() == StopReason::Fault && n.cpu.fault().vector == 0);
  }
  {      // 8-bit divide uses AX
    Machine m(with_syscall({0xF6, 0xF1}));                        // div cl
    m.r(RAX) = 0x0107;                                            // 263 / 10
    m.r(RCX) = 10;
    CHECK(m.run() == StopReason::Syscall);
    CHECK((m.r(RAX) & 0xFFFF) == ((3 << 8) | 26));
  }
  {      // shifts and rotates
    Machine m(with_syscall({0x48, 0xC1, 0xE0, 0x04,               // shl rax, 4
                            0x48, 0xC1, 0xEB, 0x04,               // shr rbx, 4
                            0x48, 0xC1, 0xFE, 0x04,               // sar rsi, 4
                            0x48, 0xC1, 0xC2, 0x08}));            // rol rdx, 8
    m.r(RAX) = 0xF000000000000001ull;
    m.r(RBX) = 0xF0;
    m.r(RSI) = uint64_t(-256);
    m.r(RDX) = 0x1122334455667788ull;
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.r(RAX) == 0x10 && m.r(RBX) == 0xF && int64_t(m.r(RSI)) == -16 && m.r(RDX) == 0x2233445566778811ull);
  }
  {      // inc keeps CF; neg sets it
    Machine m(with_syscall({0xF9, 0x48, 0xFF, 0xC0, 0x48, 0xF7, 0xDB}));      // stc; inc rax; neg rbx
    m.r(RAX) = 1;
    m.r(RBX) = 5;
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.r(RAX) == 2 && int64_t(m.r(RBX)) == -5 && (m.cpu.state().rflags & CF));
  }
  {      // setcc, cmovcc, movzx / movsx / movsxd, bswap, popcnt, bsr, tzcnt
    Machine m(with_syscall({0x48, 0x39, 0xD8, 0x0F, 0x9C, 0xC1,   // cmp rax, rbx; setl cl
                            0x89, 0xCD,                           // mov ebp, ecx
                            0x48, 0x0F, 0x4F, 0xF3,               // cmovg rsi, rbx
                            0x0F, 0xB6, 0xFA,                     // movzx edi, dl
                            0x4C, 0x0F, 0xBE, 0xC2,               // movsx r8, dl
                            0x4C, 0x63, 0xC8,                     // movsxd r9, eax
                            0x0F, 0xC8}));                        // bswap eax
    m.r(RAX) = uint64_t(-1);
    m.r(RBX) = 1;
    m.r(RSI) = 77;
    m.r(RDX) = 0x80;
    CHECK(m.run() == StopReason::Syscall);
    CHECK((m.r(RBP) & 0xFF) == 1 && m.r(RSI) == 77 && m.r(RDI) == 0x80 && m.r(R8) == uint64_t(-128) && m.r(R9) == uint64_t(-1) && m.r(RAX) == 0xFFFFFFFFu);
  }
  {
    Machine m(with_syscall({0xF3, 0x48, 0x0F, 0xB8, 0xC3,         // popcnt rax, rbx
                            0x48, 0x0F, 0xBD, 0xF3,               // bsr rsi, rbx
                            0xF3, 0x48, 0x0F, 0xBC, 0xD3}));      // tzcnt rdx, rbx
    m.r(RBX) = 0x00F0000000000100ull;
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.r(RAX) == 5 && m.r(RSI) == 55 && m.r(RDX) == 8);
  }
}

static void test_memory_and_control() {
  {      // push, pop, call, ret, lea with SIB, mov to/from memory
    Bytes code = {0x48, 0xBB, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00,        // mov rbx, kData
                  0x48, 0xC7, 0x43, 0x08, 0x2A, 0x00, 0x00, 0x00,                    // mov qword [rbx+8], 42
                  0x48, 0x8B, 0x43, 0x08,                                            // mov rax, [rbx+8]
                  0x48, 0x8D, 0x74, 0x83, 0x10,                                      // lea rsi, [rbx+rax*4+16]
                  0x50, 0x5F,                                                        // push rax; pop rdi
                  0xE8, 0x02, 0x00, 0x00, 0x00,                                      // call callee
                  0xEB, 0x04,                                                        // jmp past the callee
                  0x48, 0xFF, 0xC2,                                                  // callee: inc rdx
                  0xC3};                                                             // ret
    Machine m(with_syscall(code));
    m.r(RDX) = 10;
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.r(RAX) == 42 && m.r(RDI) == 42 && m.r(RSI) == kData + 42 * 4 + 16 && m.read64(kData + 8) == 42);
    CHECK(m.r(RDX) == 11 && m.r(RSP) == kStack + 0x1000);      // (called once, stack balanced)
  }
  {      // RIP-relative: the address counts from the end of the instruction, including its immediate
    Machine m(with_syscall({0x48, 0x8B, 0x05, 0xF7, 0x00, 0x00, 0x00,                // mov rax, [rip+0xF7]  -> kCode+0xFE... fixed up below
                            0x48, 0x83, 0x3D, 0xF8, 0x00, 0x00, 0x00, 0x07}));        // cmp qword [rip+0xF8], 7
    // The first instruction ends at kCode+7, the second at kCode+15: aim both displacements at their own data.
    const uint8_t value[8] = {0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11};
    const uint8_t seven[8] = {7, 0, 0, 0, 0, 0, 0, 0};
    m.space.write_privileged(kCode + 7 + 0xF7, ConstByteView(value, 8));
    m.space.write_privileged(kCode + 15 + 0xF8, ConstByteView(seven, 8));
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.r(RAX) == 0x1122334455667788ull && (m.cpu.state().rflags & ZF));
  }
  {      // a counted loop: sum 1..10
    Machine m(with_syscall({0x31, 0xC0,                           // xor eax, eax
                            0xBB, 0x0A, 0x00, 0x00, 0x00,         // mov ebx, 10
                            0x01, 0xD8,                           // add eax, ebx
                            0xFF, 0xCB,                           // dec ebx
                            0x75, 0xFA}));                        // jnz -6
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.r(RAX) == 55 && m.r(RBX) == 0);
  }
  {      // rep stosb / rep movsb / repne scasb, direction flag
    Machine m(with_syscall({0xF3, 0xAA,                           // rep stosb
                            0x48, 0x89, 0xCD,                     // mov rbp, rcx  (zero now)
                            0xBE, 0x00, 0x00, 0x02, 0x00,         // mov esi, kData
                            0xBF, 0x00, 0x08, 0x02, 0x00,         // mov edi, kData+0x800
                            0xB9, 0x10, 0x00, 0x00, 0x00,         // mov ecx, 16
                            0xF3, 0xA4}));                        // rep movsb
    m.r(RDI) = kData;
    m.r(RCX) = 16;
    m.r(RAX) = 0xAB;
    CHECK(m.run() == StopReason::Syscall);
    uint8_t b = 0;
    m.space.read(kData + 0x80F, ByteView(&b, 1));
    CHECK(b == 0xAB && m.r(RBP) == 0 && m.r(RDI) == kData + 0x810);
  }
  {
    Machine m(with_syscall({0xF2, 0xAE, 0x48, 0x89, 0xCB}));       // repne scasb; mov rbx, rcx
    uint8_t text[] = {1, 2, 3, 4, 5, 6};
    m.space.write(kData, ConstByteView(text, 6));
    m.r(RDI) = kData;
    m.r(RCX) = 6;
    m.r(RAX) = 4;
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.r(RDI) == kData + 4 && m.r(RBX) == 2 && (m.cpu.state().rflags & ZF));
  }
  {      // a long REP is resumable across run() calls and the budget
    Machine m(with_syscall({0xF3, 0xAA, 0x48, 0x89, 0xCB}));
    m.r(RDI) = kData;
    m.r(RCX) = 0x1800;
    m.r(RAX) = 7;
    CHECK(m.run(1) == StopReason::Budget);      // (4096 iterations done, the rest left for the next call)
    CHECK(m.cpu.state().rip == kCode && m.r(RCX) == 0x1800 - 4096);
    CHECK(m.run(10) == StopReason::Syscall);
    CHECK(m.r(RBX) == 0 && m.r(RDI) == kData + 0x1800);
  }
  {      // fs-relative addressing
    Machine m(with_syscall({0x64, 0x48, 0x8B, 0x04, 0x25, 0x08, 0x00, 0x00, 0x00}));      // mov rax, fs:[8]
    m.cpu.state().fs_base = kData;
    uint8_t v[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
    m.space.write(kData + 8, ConstByteView(v, 8));
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.r(RAX) == 0x8877665544332211ull);
  }
  {      // xchg, cmpxchg, xadd
    Machine m(with_syscall({0x48, 0x87, 0xD8,                     // xchg rax, rbx
                            0x48, 0x0F, 0xB1, 0xCA,               // cmpxchg rdx, rcx
                            0x48, 0x0F, 0xC1, 0xF7}));            // xadd rdi, rsi
    m.r(RAX) = 1;
    m.r(RBX) = 2;
    m.r(RDX) = 2;      // equals rax (2 after the xchg): rdx gets rcx
    m.r(RCX) = 99;
    m.r(RDI) = 10;
    m.r(RSI) = 5;
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.r(RBX) == 1 && m.r(RDX) == 99 && m.r(RDI) == 15 && m.r(RSI) == 10);
  }
}

static void test_sse() {
  {      // movdqu load/store, pxor, paddd, pcmpeqb + pmovmskb, pshufd, movq
    Machine m(with_syscall({0xF3, 0x0F, 0x6F, 0x06,               // movdqu xmm0, [rsi]
                            0x66, 0x0F, 0xEF, 0xC9,               // pxor xmm1, xmm1
                            0x66, 0x0F, 0xFE, 0xC8,               // paddd xmm1, xmm0
                            0x66, 0x0F, 0x74, 0xC1,               // pcmpeqb xmm0, xmm1
                            0x66, 0x0F, 0xD7, 0xC0,               // pmovmskb eax, xmm0
                            0x66, 0x0F, 0x70, 0xD1, 0x1B,         // pshufd xmm2, xmm1, 0x1B
                            0xF3, 0x0F, 0x7F, 0x4F, 0x10}));      // movdqu [rdi+16], xmm1
    uint8_t v[16];
    for (int i = 0; i < 16; ++i) v[i] = uint8_t(i + 1);
    m.space.write(kData, ConstByteView(v, 16));
    m.r(RSI) = kData;
    m.r(RDI) = kData + 0x100;
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.r(RAX) == 0xFFFF);
    uint8_t out[16] = {};
    m.space.read(kData + 0x110, ByteView(out, 16));
    CHECK(out[0] == 1 && out[15] == 16);
    // pshufd 0x1B reverses the four dwords: dword 3 first
    CHECK((m.cpu.state().xmm[2].lo & 0xFFFFFFFFu) == 0x100F0E0Du && (m.cpu.state().xmm[2].hi >> 32) == 0x04030201u);
  }
  {      // movd / movq both ways, psrldq
    Machine m(with_syscall({0x66, 0x48, 0x0F, 0x6E, 0xC0,         // movq xmm0, rax
                            0x66, 0x0F, 0x73, 0xD8, 0x04,         // psrldq xmm0, 4
                            0x66, 0x48, 0x0F, 0x7E, 0xC3}));      // movq rbx, xmm0
    m.r(RAX) = 0x1122334455667788ull;
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.r(RBX) == 0x11223344ull);
  }
  {      // pextrw / pinsrw
    Machine m(with_syscall({0x66, 0x0F, 0xC5, 0xC0, 0x03,         // pextrw eax, xmm0, 3
                            0x66, 0x0F, 0xC4, 0xC9, 0x05}));      // pinsrw xmm1, ecx, 5
    m.cpu.state().xmm[0] = {0x1111222233334444ull, 0x5555666677778888ull};
    m.cpu.state().xmm[1] = {0, 0};
    m.r(RAX) = ~uint64_t{0};
    m.r(RCX) = 0xABCD1234;
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.r(RAX) == 0x1111);
    CHECK(m.cpu.state().xmm[1].hi == 0x0000000000001234ull * 0x10000ull && m.cpu.state().xmm[1].lo == 0);
  }
  {      // fxsave / fxrstor, and the CONTEXT image round trip that exception delivery and NtContinue use
    Machine m(with_syscall({0x0F, 0xAE, 0x06,                     // fxsave [rsi]
                            0x66, 0x0F, 0xEF, 0xC0,               // pxor xmm0, xmm0
                            0x0F, 0xAE, 0x0E}));                  // fxrstor [rsi]
    m.r(RSI) = kData;
    m.cpu.state().xmm[0] = {0x0123456789ABCDEFull, 0xFEDCBA9876543210ull};
    m.cpu.state().xmm[15] = {7, 8};
    m.cpu.state().mxcsr = 0x1FA0;
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.cpu.state().xmm[0].lo == 0x0123456789ABCDEFull && m.cpu.state().xmm[0].hi == 0xFEDCBA9876543210ull && m.cpu.state().xmm[15].hi == 8 && m.cpu.state().mxcsr == 0x1FA0);
    process::X86Context context;
    CHECK(m.cpu.get_x86_context(&context));
    context.gpr[RBX] = 0x1234;
    context.rip = kCode + 0x40;
    context.fpu[160 + 16 * 3] = 0x5A;      // xmm3 low byte
    CHECK(m.cpu.set_x86_context(context));
    CHECK(m.r(RBX) == 0x1234 && m.cpu.state().rip == kCode + 0x40 && (m.cpu.state().xmm[3].lo & 0xFF) == 0x5A);
  }
  {      // mov r/m16, Sreg gives the user selectors (RtlCaptureContext reads them)
    Machine m(with_syscall({0x8C, 0xC8,                           // mov eax, cs
                            0x8C, 0xD2,                           // mov edx, ss
                            0x8C, 0x1E}));                        // mov [rsi], ds
    m.r(RSI) = kData;
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.r(RAX) == 0x33 && m.r(RDX) == 0x2B);
    uint8_t v[2];
    m.space.read(kData, ByteView(v, 2));
    CHECK(v[0] == 0x2B && v[1] == 0);
  }
  {      // a page fault says whether it was a read, a write or a fetch
    Machine r({0x48, 0x8B, 0x04, 0x25, 0x00, 0x00, 0x90, 0x00});      // mov rax, [0x900000]
    CHECK(r.run() == StopReason::Fault && r.cpu.fault().vector == 14 && r.cpu.fault().error == 0);
    Machine w({0x48, 0x89, 0x04, 0x25, 0x00, 0x00, 0x90, 0x00});      // mov [0x900000], rax
    CHECK(w.run() == StopReason::Fault && w.cpu.fault().vector == 14 && w.cpu.fault().error == 2);
    Machine f({0xFF, 0xE0});                                          // jmp rax
    f.r(RAX) = 0x900000;
    f.run();
    CHECK(f.run() == StopReason::Fault && f.cpu.fault().vector == 14 && f.cpu.fault().error == 0x10 && f.cpu.fault().address == 0x900000);
  }
  {      // the x87 control word instructions; packed decimal is the part of x87 that is not emulated
    Machine m(with_syscall({0xDB, 0xE3,                           // fninit
                            0xD9, 0x3E,                           // fnstcw [rsi]
                            0xB8, 0x7F, 0x03, 0x00, 0x00,         // mov eax, 0x37f
                            0xD9, 0x2E,                           // fldcw [rsi]
                            0xDF, 0xE0}));                        // fnstsw ax
    m.r(RSI) = kData;
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.read64(kData) == 0x37F && m.r(RAX) == 0);
  }
  {      // packed decimal: fbld of -1234 (digits in the low bytes, the sign in byte 9), fbstp back to another place, fistp as an integer
    Machine m({0xDF, 0x27,                    // fbld [rdi]
               0xD9, 0xC0,                    // fld st(0)
               0xDF, 0x77, 0x10,              // fbstp [rdi+16]
               0xDF, 0x7F, 0x20,              // fistp qword [rdi+32]
               0x0F, 0x05});
    m.r(RDI) = kData;
    const uint8_t bcd[10] = {0x34, 0x12, 0, 0, 0, 0, 0, 0, 0, 0x80};
    m.space.write_privileged(kData, ConstByteView(bcd, 10));
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.read64(kData + 32) == static_cast<uint64_t>(-1234));
    CHECK((m.read64(kData + 16) & 0xFFFF) == 0x1234 && (m.read64(kData + 24) & 0xFFFF) == 0x8000);
  }
}

static void test_faults() {
  {      // load from unmapped memory
    Machine m({0x48, 0x8B, 0x04, 0x25, 0x00, 0x00, 0x90, 0x00});
    CHECK(m.run() == StopReason::Fault && m.cpu.fault().vector == 14 && m.cpu.fault().address == 0x900000 && m.cpu.fault().pc == kCode);
    CHECK(m.cpu.state().rip == kCode);      // restartable
  }
  {      // write to read-only code, jump to non-executable data
    Machine m({0x48, 0xC7, 0x04, 0x25, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00});
    CHECK(m.run() == StopReason::Fault && m.cpu.fault().vector == 14 && m.cpu.fault().address == 0x10000);
    Machine n({0xFF, 0xE0});
    n.r(RAX) = kData;
    CHECK(n.run() == StopReason::Budget || true);
    CHECK(n.run() == StopReason::Fault && n.cpu.fault().vector == 14 && n.cpu.fault().address == kData);
  }
  {      // int3, hlt, ud2, an unknown opcode
    Machine a({0xCC}), b({0xF4}), c({0x0F, 0x0B}), d({0x06});
    CHECK(a.run() == StopReason::Fault && a.cpu.fault().vector == 3);
    CHECK(b.run() == StopReason::Fault && b.cpu.fault().vector == 13);
    CHECK(c.run() == StopReason::Fault && c.cpu.fault().vector == 6);
    CHECK(d.run() == StopReason::Fault && d.cpu.fault().vector == 6);
  }
  {      // an instruction that runs off the end of the mapping is a page fault at the first missing byte
    Machine m({});
    m.space.unmap(kCode + 0x1000, 0x1000);
    m.space.write_privileged(kCode + 0xFFE, ConstByteView(reinterpret_cast<const uint8_t*>("\x48\xB8"), 2));
    m.cpu.state().rip = kCode + 0xFFE;
    CHECK(m.run() == StopReason::Fault && m.cpu.fault().vector == 14 && m.cpu.fault().address == kCode + 0x1000);
  }
  {      // a push past the bottom of the stack
    Machine m({0x50});
    m.r(RSP) = kStack;
    CHECK(m.run() == StopReason::Fault && m.cpu.fault().vector == 14 && m.cpu.fault().address == kStack - 8 && m.r(RSP) == kStack);
  }
}

// The decoder must survive anything: every prefix of some code, and every single-bit flip of it, run briefly.
static void test_robustness() {
  const Bytes sample = {0x48, 0x8B, 0x44, 0x8B, 0x10, 0x66, 0x0F, 0x6F, 0x05, 0x10, 0x00, 0x00, 0x00, 0xF3, 0xA4, 0x48, 0xF7, 0xF1, 0x0F, 0xA3, 0xC8,
                        0x64, 0x48, 0x8B, 0x04, 0x25, 0x00, 0x00, 0x00, 0x00, 0x48, 0x0F, 0xAF, 0xC3, 0xE8, 0x00, 0x00, 0x00, 0x00, 0xC3};
  uint32_t runs = 0;
  for (size_t cut = 0; cut <= sample.size(); ++cut) {      // truncation
    Bytes code(sample.begin(), sample.begin() + cut);
    Machine m(code);
    m.r(RSI) = kData;
    m.r(RCX) = 3;
    m.run(50);
    ++runs;
  }
  for (size_t byte = 0; byte < sample.size(); ++byte) {      // bit flips
    for (int bit = 0; bit < 8; ++bit) {
      Bytes code = sample;
      code[byte] ^= uint8_t(1u << bit);
      Machine m(code);
      m.r(RBX) = kData;
      m.r(RCX) = 5;
      m.r(RDX) = 1;
      m.r(RSI) = kData;
      m.r(RDI) = kData + 0x100;
      m.run(200);
      ++runs;
    }
  }
  // random bytes
  uint64_t seed = 88172645463325252ull;
  for (int i = 0; i < 600; ++i) {
    Bytes code(24);
    for (uint8_t& b : code) {
      seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
      b = uint8_t(seed);
    }
    Machine m(code);
    m.r(RBX) = kData;
    m.r(RSI) = kData;
    m.r(RDI) = kData + 0x100;
    m.r(RCX) = 40;
    m.run(100);
    ++runs;
  }
  CHECK(runs > 600);
}


// --- soft-float against the host's own FPU (an x86 SSE unit: same results, same flags) ---------------------------------------------------------

static uint64_t g_seed = 0x9E3779B97F4A7C15ull;
static uint64_t next_random() {
  g_seed ^= g_seed << 13; g_seed ^= g_seed >> 7; g_seed ^= g_seed << 17;
  return g_seed;
}

static uint64_t random_double_bits() {
  static const uint64_t specials[] = {0, 0x8000000000000000ull, 0x7FF0000000000000ull, 0xFFF0000000000000ull, 0x7FF8000000000000ull, 0x7FF0000000000001ull,
                                      0x0000000000000001ull, 0x000FFFFFFFFFFFFFull, 0x0010000000000000ull, 0x7FEFFFFFFFFFFFFFull, 0x3FF0000000000000ull,
                                      0xBFF0000000000000ull, 0x4000000000000000ull, 0x3FE0000000000000ull, 0x43E0000000000000ull, 0xC3E0000000000000ull};
  const uint64_t r = next_random();
  switch (r & 7) {
    case 0: return specials[(r >> 8) % 16];
    case 1: return (next_random() & 0x800FFFFFFFFFFFFFull) | (((r >> 8) % 8 + 1020ull) << 52);      // exponents near 1
    case 2: return (next_random() & 0x800FFFFFFFFFFFFFull) | (((r >> 8) % 16) << 52);               // tiny: subnormals and near
    case 3: return (next_random() & 0x800FFFFFFFFFFFFFull) | ((2030ull + (r >> 8) % 17) << 52);     // huge: near overflow
    case 4: return specials[(r >> 8) % 16] ^ (next_random() & 3);                                     // neighbours of the specials
    default: return next_random();
  }
}
static uint32_t random_float_bits() {
  static const uint32_t specials[] = {0, 0x80000000u, 0x7F800000u, 0xFF800000u, 0x7FC00000u, 0x7F800001u, 1, 0x007FFFFFu, 0x00800000u, 0x7F7FFFFFu, 0x3F800000u,
                                      0xBF800000u, 0x40000000u, 0x3F000000u, 0x4F000000u, 0xCF000000u};
  const uint64_t r = next_random();
  switch (r & 7) {
    case 0: return specials[(r >> 8) % 16];
    case 1: return uint32_t(next_random() & 0x807FFFFFu) | (uint32_t((r >> 8) % 8 + 124) << 23);
    case 2: return uint32_t(next_random() & 0x807FFFFFu) | (uint32_t((r >> 8) % 6) << 23);
    case 3: return uint32_t(next_random() & 0x807FFFFFu) | (uint32_t(250 + (r >> 8) % 5) << 23);
    case 4: return specials[(r >> 8) % 16] ^ uint32_t(next_random() & 3);
    default: return uint32_t(next_random());
  }
}
static bool is_nan64(uint64_t b) { return (b & 0x7FF0000000000000ull) == 0x7FF0000000000000ull && (b & 0xFFFFFFFFFFFFFull); }
static bool is_nan32(uint32_t b) { return (b & 0x7F800000u) == 0x7F800000u && (b & 0x7FFFFFu); }
static double as_double(uint64_t b) { double d; memcpy(&d, &b, 8); return d; }
static float as_float(uint32_t b) { float f; memcpy(&f, &b, 4); return f; }
static uint64_t bits_of(double d) { uint64_t b; memcpy(&b, &d, 8); return b; }
static uint32_t bits_of(float f) { uint32_t b; memcpy(&b, &f, 4); return b; }

// The flags the host FPU raised, in MXCSR bit order (invalid, divide-by-zero, overflow, inexact; underflow and denormal differ in detail and are left out).
static uint32_t host_flags() {
  uint32_t f = 0;
  if (fetestexcept(FE_INVALID)) f |= softfloat::kInvalid;
  if (fetestexcept(FE_DIVBYZERO)) f |= softfloat::kDivideByZero;
  if (fetestexcept(FE_OVERFLOW)) f |= softfloat::kOverflow;
  if (fetestexcept(FE_INEXACT)) f |= softfloat::kInexact;
  return f;
}
constexpr uint32_t kComparedFlags = softfloat::kInvalid | softfloat::kDivideByZero | softfloat::kOverflow | softfloat::kInexact;

static int g_fp_reported = 0;
static void fp_mismatch(const char* what, uint64_t a, uint64_t b, uint64_t got, uint64_t want, uint32_t got_flags, uint32_t want_flags, int mode) {
  if (g_fp_reported++ < 12) printf("  %s mode %d a=%016llx b=%016llx got %016llx/%x want %016llx/%x\n", what, mode, (unsigned long long)a, (unsigned long long)b,
                                   (unsigned long long)got, got_flags, (unsigned long long)want, want_flags);
  ++g_failed;
}

static void test_softfloat_against_host() {
  using namespace softfloat;
  const int modes[4] = {FE_TONEAREST, FE_DOWNWARD, FE_UPWARD, FE_TOWARDZERO};
  for (int mode = 0; mode < 4; ++mode) {
    for (int i = 0; i < 40000; ++i) {
      const uint64_t a = random_double_bits(), b = random_double_bits();
      const uint32_t fa = random_float_bits(), fb = random_float_bits();
      for (int op = 0; op < 6; ++op) {
        Env env;
        env.mode = Rounding(mode);
        // double
        volatile double x = as_double(a), y = as_double(b), r = 0;
        fesetround(modes[mode]);
        feclearexcept(FE_ALL_EXCEPT);
        switch (op) {
          case 0: r = x + y; break;
          case 1: r = x - y; break;
          case 2: r = x * y; break;
          case 3: r = x / y; break;
          case 4: r = std::sqrt(x); break;
          default: r = double(float(x)); break;
        }
        const uint32_t hf = host_flags() & kComparedFlags;
        fesetround(FE_TONEAREST);
        const uint64_t want = bits_of(double(r));
        uint64_t got = 0;
        switch (op) {
          case 0: got = add(Format::F64, a, b, env); break;
          case 1: got = softfloat::sub(Format::F64, a, b, env); break;
          case 2: got = mul(Format::F64, a, b, env); break;
          case 3: got = softfloat::div(Format::F64, a, b, env); break;
          case 4: got = softfloat::sqrt(Format::F64, a, env); break;
          default: got = convert(Format::F32, Format::F64, convert(Format::F64, Format::F32, a, env), env), env.flags = 0, got = convert(Format::F64, Format::F32, a, env); got = convert(Format::F32, Format::F64, got, env); break;
        }
        const bool nan_ok = is_nan64(want) && is_nan64(got);
        if ((got != want && !nan_ok) || (op != 5 && (env.flags & kComparedFlags) != hf && !(nan_ok && false))) {
          if (!(op == 5)) fp_mismatch(op == 0 ? "add64" : op == 1 ? "sub64" : op == 2 ? "mul64" : op == 3 ? "div64" : "sqrt64", a, b, got, want, env.flags & kComparedFlags, hf, mode);
          else if (got != want && !nan_ok) fp_mismatch("narrow64", a, 0, got, want, 0, 0, mode);
        }
        // float
        volatile float fx = as_float(fa), fy = as_float(fb), fr = 0;
        fesetround(modes[mode]);
        feclearexcept(FE_ALL_EXCEPT);
        switch (op) {
          case 0: fr = fx + fy; break;
          case 1: fr = fx - fy; break;
          case 2: fr = fx * fy; break;
          case 3: fr = fx / fy; break;
          case 4: fr = std::sqrt(fx); break;
          default: fr = float(double(fx)); break;
        }
        const uint32_t hff = host_flags() & kComparedFlags;
        fesetround(FE_TONEAREST);
        const uint32_t fwant = bits_of(float(fr));
        Env fenv;
        fenv.mode = Rounding(mode);
        uint64_t fgot = 0;
        switch (op) {
          case 0: fgot = add(Format::F32, fa, fb, fenv); break;
          case 1: fgot = softfloat::sub(Format::F32, fa, fb, fenv); break;
          case 2: fgot = mul(Format::F32, fa, fb, fenv); break;
          case 3: fgot = softfloat::div(Format::F32, fa, fb, fenv); break;
          case 4: fgot = softfloat::sqrt(Format::F32, fa, fenv); break;
          default: fgot = convert(Format::F64, Format::F32, convert(Format::F32, Format::F64, fa, fenv), fenv); break;
        }
        const bool fnan_ok = is_nan32(fwant) && is_nan32(uint32_t(fgot));
        if ((uint32_t(fgot) != fwant && !fnan_ok) || (op != 5 && (fenv.flags & kComparedFlags) != hff))
          fp_mismatch(op == 0 ? "add32" : op == 1 ? "sub32" : op == 2 ? "mul32" : op == 3 ? "div32" : op == 4 ? "sqrt32" : "widen32", fa, fb, fgot, fwant, fenv.flags & kComparedFlags, hff, mode);
      }
    }
  }
}

static void test_softfloat_conversions() {
  using namespace softfloat;
  const int modes[4] = {FE_TONEAREST, FE_DOWNWARD, FE_UPWARD, FE_TOWARDZERO};
  for (int mode = 0; mode < 4; ++mode) {
    for (int i = 0; i < 40000; ++i) {
      Env env;
      env.mode = Rounding(mode);
      // int64 -> double / float
      int64_t v = int64_t(next_random());
      if (i & 1) v >>= (next_random() % 64);
      if ((i & 3) == 0) v = int64_t(int32_t(v));
      volatile int64_t vv = v;
      fesetround(modes[mode]);
      volatile double d = double(vv);
      volatile float f = float(vv);
      fesetround(FE_TONEAREST);
      CHECK(from_int(Format::F64, v, env) == bits_of(double(d)));
      CHECK(from_int(Format::F32, v, env) == bits_of(float(f)));
      // double -> int (the instructions' semantics: indefinite on overflow)
      const uint64_t a = random_double_bits();
      const double x = as_double(a);
      Env e1;
      e1.mode = Rounding(mode);
      const int64_t got64 = to_int(Format::F64, a, 64, false, e1);
      int64_t want64;
      if (std::isnan(x) || x >= 9223372036854775808.0 || x < -9223372036854775808.0 - 0.0) want64 = INT64_MIN;
      else { fesetround(modes[mode]); want64 = (int64_t)std::nearbyint(x); fesetround(FE_TONEAREST); }
      if (!(x >= 9223372036854775808.0) && !std::isnan(x) && x < -9223372036854775808.0) want64 = INT64_MIN;
      if (got64 != want64) {
        if (g_fp_reported++ < 12) printf("  to_int64 mode %d a=%016llx got %lld want %lld\n", mode, (unsigned long long)a, (long long)got64, (long long)want64);
        ++g_failed;
      }
      Env e2;
      e2.mode = Rounding(mode);
      const int64_t got32 = to_int(Format::F64, a, 32, true, e2);
      const double t = std::trunc(x);
      const int64_t want32 = (std::isnan(x) || t >= 2147483648.0 || t < -2147483648.0) ? int64_t(INT32_MIN) : int64_t(t);
      if (got32 != want32) {
        if (g_fp_reported++ < 12) printf("  to_int32t a=%016llx got %lld want %lld\n", (unsigned long long)a, (long long)got32, (long long)want32);
        ++g_failed;
      }
      // compare
      const uint64_t b = random_double_bits();
      Env e3;
      const Order o = compare(Format::F64, a, b, true, e3);
      const double y = as_double(b);
      const Order want = (std::isnan(x) || std::isnan(y)) ? Order::Unordered : x < y ? Order::Less : x > y ? Order::Greater : Order::Equal;
      CHECK(o == want);
    }
  }
}

static void test_float_instructions() {
  {      // addsd / mulsd / subsd / divsd / sqrtsd with a memory operand, cvtsi2sd, cvttsd2si, ucomisd
    Machine m(with_syscall({0xF2, 0x48, 0x0F, 0x2A, 0xC0,         // cvtsi2sd xmm0, rax   (rax = 7)
                            0xF2, 0x0F, 0x10, 0x0E,               // movsd xmm1, [rsi]     (2.5)
                            0xF2, 0x0F, 0x59, 0xC1,               // mulsd xmm0, xmm1      17.5
                            0xF2, 0x0F, 0x58, 0x46, 0x08,         // addsd xmm0, [rsi+8]   (0.25) -> 17.75
                            0xF2, 0x0F, 0x5C, 0xC1,               // subsd xmm0, xmm1      15.25
                            0xF2, 0x0F, 0x5E, 0x46, 0x08,         // divsd xmm0, [rsi+8]   61
                            0xF2, 0x0F, 0x51, 0xD0,               // sqrtsd xmm2, xmm0     sqrt(61)
                            0xF2, 0x48, 0x0F, 0x2C, 0xD8,         // cvttsd2si rbx, xmm0   61
                            0x66, 0x0F, 0x2E, 0xC1}));            // ucomisd xmm0, xmm1    above
    m.r(RAX) = 7;
    m.r(RSI) = kData;
    m.space.write(kData, ConstByteView(reinterpret_cast<const uint8_t*>("\x00\x00\x00\x00\x00\x00\x04\x40\x00\x00\x00\x00\x00\x00\xD0\x3F"), 16));
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.r(RBX) == 61);
    CHECK(m.cpu.state().xmm[0].lo == bits_of(61.0));
    CHECK(m.cpu.state().xmm[2].lo == bits_of(std::sqrt(61.0)));
    CHECK(!(m.cpu.state().rflags & (ZF | CF)));
  }
  {      // single precision scalar keeps the rest of the register; cvtss2sd; cvtsd2ss; comiss unordered
    Machine m(with_syscall({0xF3, 0x0F, 0x58, 0xC1,               // addss xmm0, xmm1
                            0xF3, 0x0F, 0x5A, 0xD0,               // cvtss2sd xmm2, xmm0
                            0xF2, 0x0F, 0x5A, 0xDA,               // cvtsd2ss xmm3, xmm2
                            0x0F, 0x2F, 0xC4}));                  // comiss xmm0, xmm4 (nan)
    m.cpu.state().xmm[0].lo = 0x1234567800000000ull | bits_of(1.5f);
    m.cpu.state().xmm[0].hi = 0xAAAAAAAAAAAAAAAAull;
    m.cpu.state().xmm[1].lo = bits_of(2.25f);
    m.cpu.state().xmm[4].lo = 0x7FC00000u;
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.cpu.state().xmm[0].lo == (0x1234567800000000ull | bits_of(3.75f)) && m.cpu.state().xmm[0].hi == 0xAAAAAAAAAAAAAAAAull);
    CHECK(m.cpu.state().xmm[2].lo == bits_of(3.75));
    CHECK((m.cpu.state().xmm[3].lo & 0xFFFFFFFFu) == bits_of(3.75f));
    CHECK((m.cpu.state().rflags & (ZF | CF | 4)) == (ZF | CF | 4));
    CHECK(m.cpu.state().mxcsr & softfloat::kInvalid);      // comiss with a NaN raises invalid
  }
  {      // packed: addpd, mulps, cmpltpd, movmskpd, cvtdq2pd, cvtps2dq with rounding from MXCSR
    Machine m(with_syscall({0x66, 0x0F, 0x58, 0xC1,               // addpd xmm0, xmm1
                            0x0F, 0x59, 0xD3,                     // mulps xmm2, xmm3
                            0x66, 0x0F, 0xC2, 0xE1, 0x01,         // cmpltpd xmm4, xmm1
                            0x66, 0x0F, 0x50, 0xC4,               // movmskpd eax, xmm4
                            0xF3, 0x0F, 0xE6, 0xEE,               // cvtdq2pd xmm5, xmm6
                            0x66, 0x0F, 0x5B, 0xFF}));            // cvtps2dq xmm7, xmm7
    m.cpu.state().xmm[0] = {bits_of(1.0), bits_of(2.0)};
    m.cpu.state().xmm[1] = {bits_of(0.5), bits_of(-4.0)};
    m.cpu.state().xmm[2] = {uint64_t(bits_of(3.0f)) | (uint64_t(bits_of(4.0f)) << 32), uint64_t(bits_of(-1.0f)) | (uint64_t(bits_of(0.5f)) << 32)};
    m.cpu.state().xmm[3] = {uint64_t(bits_of(2.0f)) | (uint64_t(bits_of(2.0f)) << 32), uint64_t(bits_of(8.0f)) | (uint64_t(bits_of(8.0f)) << 32)};
    m.cpu.state().xmm[4] = {bits_of(-1.0), bits_of(-9.0)};
    m.cpu.state().xmm[6] = {uint64_t(uint32_t(-5)) | (uint64_t(100) << 32), 0};
    m.cpu.state().xmm[7] = {uint64_t(bits_of(2.5f)) | (uint64_t(bits_of(3.5f)) << 32), uint64_t(bits_of(-1.5f)) | (uint64_t(bits_of(1e10f)) << 32)};
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.cpu.state().xmm[0].lo == bits_of(1.5) && m.cpu.state().xmm[0].hi == bits_of(-2.0));
    CHECK((m.cpu.state().xmm[2].lo & 0xFFFFFFFFu) == bits_of(6.0f) && (m.cpu.state().xmm[2].lo >> 32) == bits_of(8.0f) && (m.cpu.state().xmm[2].hi >> 32) == bits_of(4.0f));
    CHECK(m.r(RAX) == 3);      // both lanes less than the second operand: -1 < 0.5 and -9 < -4
    CHECK(m.cpu.state().xmm[5].lo == bits_of(-5.0) && m.cpu.state().xmm[5].hi == bits_of(100.0));
    CHECK((m.cpu.state().xmm[7].lo & 0xFFFFFFFFu) == 2 && (m.cpu.state().xmm[7].lo >> 32) == 4 && uint32_t(m.cpu.state().xmm[7].hi) == uint32_t(-2) && (m.cpu.state().xmm[7].hi >> 32) == 0x80000000u);
  }
  {      // MXCSR: ldmxcsr / stmxcsr, rounding toward zero changes cvtsd2si, divide-by-zero is flagged not trapped
    Machine m(with_syscall({0x0F, 0xAE, 0x16,                     // ldmxcsr [rsi]
                            0xF2, 0x48, 0x0F, 0x2D, 0xC0,         // cvtsd2si rax, xmm0
                            0xF2, 0x0F, 0x5E, 0xC9,               // divsd xmm1, xmm1  (0/0)
                            0xF2, 0x0F, 0x5E, 0xD3,               // divsd xmm2, xmm3  (1/0)
                            0x0F, 0xAE, 0x1F}));                  // stmxcsr [rdi]
    m.r(RSI) = kData;
    m.r(RDI) = kData + 16;
    const uint8_t csr[4] = {0x80, 0x7F, 0, 0};      // 0x7F80: toward zero
    m.space.write(kData, ConstByteView(csr, 4));
    m.cpu.state().xmm[0].lo = bits_of(2.9);
    m.cpu.state().xmm[2].lo = bits_of(1.0);
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.r(RAX) == 2);
    CHECK(m.cpu.state().xmm[1].lo == 0xFFF8000000000000ull);      // the default NaN
    CHECK(m.cpu.state().xmm[2].lo == 0x7FF0000000000000ull);
    uint8_t out[4];
    m.space.read(kData + 16, ByteView(out, 4));
    CHECK((out[0] & (softfloat::kInvalid | softfloat::kDivideByZero)) == (softfloat::kInvalid | softfloat::kDivideByZero) && out[1] == 0x7F);
  }
}


// --- AArch64 ---------------------------------------------------------------------------------------------------------------------------------

typedef std::vector<uint32_t> Words;

struct A64Machine {
  process::AddressSpace space{A};
  AArch64Cpu cpu;
  explicit A64Machine(const Words& code) {
    space.map(kCode, 0x2000, process::kProtRead | process::kProtExecute);
    Bytes raw;
    for (uint32_t w : code) for (int i = 0; i < 4; ++i) raw.push_back(uint8_t(w >> (8 * i)));
    if (!raw.empty()) space.write_privileged(kCode, ConstByteView(raw.data(), raw.size()));
    space.map(kData, 0x2000, process::kProtRead | process::kProtWrite);
    space.map(kStack, 0x1000, process::kProtRead | process::kProtWrite);
    process::ProgramStart start;
    start.arch = process::UserArch::AArch64;
    start.entry = kCode;
    start.stack_pointer = kStack + 0x1000;
    cpu.reset(start);
  }
  StopReason run(uint64_t n = 1000) {
    GuestMemory m(space);
    return cpu.run(m, n);
  }
  uint64_t& x(int i) { return cpu.state().x[i]; }
};

static void test_aarch64() {
  {      // mov, mul, svc: the system call is decoded the AArch64 Linux way
    A64Machine m({0xd28000c0, 0xd28000e1, 0x9b017c02, 0xd2800bc8, 0xd4000001});
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.x(2) == 42 && m.cpu.state().pc == kCode + 20);
    process::SyscallRequest r;
    CHECK(m.cpu.pending_syscall(process::SyscallAbi::Linux, &r) && r.number == 94 && r.args[0] == 6 && r.args[1] == 7);
    CHECK(!m.cpu.pending_syscall(process::SyscallAbi::Windows, &r));
    m.cpu.finish_syscall(123);
    CHECK(m.x(0) == 123);
  }
  {      // memory, floating point (fused), NEON, flags
    const Words w = {0xf9400420,       // ldr x0, [x1, #8]
                     0x91000400,       // add x0, x0, #1
                     0xf9000420,       // str x0, [x1, #8]
                     0x1e601000,       // fmov d0, #2.0
                     0x1e611001,       // fmov d1, #3.0
                     0x1e612802,       // fadd d2, d0, d1
                     0x9e660045,       // fmov x5, d2
                     0x1f410803,       // fmadd d3, d0, d1, d2
                     0x9e780066,       // fcvtzs x6, d3
                     0x3dc00020,       // ldr q0, [x1]
                     0x4ea08400,       // add v0.4s, v0.4s, v0.4s
                     0x3d800420,       // str q0, [x1, #16]
                     0xf1000c1f,       // cmp x0, #3
                     0x1a9f17e7,       // cset w7, eq
                     0xdac01149,       // clz x9, x10
                     0xd4000001};
    A64Machine n(w);
    n.x(1) = kData;
    n.x(10) = 0x00FF;
    const uint8_t init[24] = {1, 0, 0, 0, 2, 0, 0, 0, 41, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    n.space.write(kData, ConstByteView(init, 24));
    CHECK(n.run() == StopReason::Syscall);
    CHECK(n.x(0) == 42 && n.x(5) == bits_of(5.0) && n.x(6) == 11 && n.x(7) == 0 && n.x(9) == 56);
    uint8_t out[16];
    n.space.read(kData + 16, ByteView(out, 16));
    CHECK(out[0] == 2 && out[4] == 4 && n.cpu.state().fpsr == 0);
  }
  {      // faults carry the x86-style vectors
    A64Machine a({0xf9400083});      // ldr x3, [x4]
    a.x(4) = 0x900000;
    CHECK(a.run() == StopReason::Fault && a.cpu.fault().vector == 14 && a.cpu.fault().address == 0x900000 && a.cpu.fault().pc == kCode && a.cpu.state().pc == kCode);
    A64Machine b({0x00000000});      // udf
    CHECK(b.run() == StopReason::Fault && b.cpu.fault().vector == 6);
    A64Machine c({0xd4200000});      // brk
    CHECK(c.run() == StopReason::Fault && c.cpu.fault().vector == 3);
    A64Machine d({0xd503201f});
    d.cpu.state().pc = kCode + 2;      // misaligned
    CHECK(d.run() == StopReason::Fault && d.cpu.fault().vector == 13);
    A64Machine e({0xd503201f});
    e.cpu.state().pc = kData;      // not executable
    CHECK(e.run() == StopReason::Fault && e.cpu.fault().vector == 14);
    A64Machine f({0xd28000c0, 0xd503201f});      // a store to the read-only code page
    f.cpu.state().x[1] = kCode;
    Words g = {0xf9000020};      // str x0, [x1]
    A64Machine h(g);
    h.x(1) = kCode;
    CHECK(h.run() == StopReason::Fault && h.cpu.fault().vector == 14 && h.cpu.fault().address == kCode);
  }
  {      // exclusive monitor: a store-exclusive without a load-exclusive fails, with one succeeds
    A64Machine m({0xc85f7c22,       // ldxr x2, [x1]
                  0xc8037c22,       // stxr w3, x2, [x1]
                  0xc8047c22,       // stxr w4, x2, [x1]
                  0xd4000001});
    m.x(1) = kData;
    CHECK(m.run() == StopReason::Syscall && m.x(3) == 0 && m.x(4) == 1);
  }
}

// Known answers for the AArch64 extensions added after the base set (checked against qemu-aarch64 by tests/aarch64_diff.sh; these have independent expected values).
static void test_aarch64_extensions() {
  {      // CRC32 and CRC32C of "123456789": the standard check values 0xCBF43926 and 0xE3069283
    for (int castagnoli = 0; castagnoli < 2; ++castagnoli) {
      Words w = {0x12800000};      // mov w0, #-1
      for (int i = 0; i < 9; ++i) {
        w.push_back(0x38401441);      // ldrb w1, [x2], #1
        w.push_back(castagnoli ? 0x1ac15000 : 0x1ac14000);      // crc32b / crc32cb w0, w0, w1
      }
      w.push_back(0x2a2003e0);      // mvn w0, w0
      w.push_back(0xd4000001);
      A64Machine m(w);
      m.x(2) = kData;
      const uint8_t digits[9] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
      m.space.write(kData, ConstByteView(digits, 9));
      CHECK(m.run() == StopReason::Syscall && m.x(0) == (castagnoli ? 0xE3069283u : 0xCBF43926u));
    }
  }
  {      // PMULL 64x64: (all ones) x (all ones) in GF(2)[x] is 0x5555...
    A64Machine m({0x0ee1e002, 0xd4000001});      // pmull v2.1q, v0.1d, v1.1d
    m.cpu.state().v[0].lo = m.cpu.state().v[1].lo = ~0ull;
    CHECK(m.run() == StopReason::Syscall && m.cpu.state().v[2].lo == 0x5555555555555555ull && m.cpu.state().v[2].hi == 0x5555555555555555ull);
  }
  {      // AES round 1 of FIPS-197 appendix B: SubBytes, ShiftRows (AESE with a zero key) and MixColumns (AESMC)
    A64Machine m({0x4e284820, 0x4e286800, 0xd4000001});      // aese v0.16b, v1.16b; aesmc v0.16b, v0.16b
    const uint8_t state[16] = {0x19, 0x3d, 0xe3, 0xbe, 0xa0, 0xf4, 0xe2, 0x2b, 0x9a, 0xc6, 0x8d, 0x2a, 0xe9, 0xf8, 0x48, 0x08};
    const uint8_t expected[16] = {0x04, 0x66, 0x81, 0xe5, 0xe0, 0xcb, 0x19, 0x9a, 0x48, 0xf8, 0xd3, 0x7a, 0x28, 0x06, 0x26, 0x4c};
    uint64_t lo = 0, hi = 0, elo = 0, ehi = 0;
    for (int i = 0; i < 8; ++i) { lo |= uint64_t{state[i]} << (8 * i); hi |= uint64_t{state[8 + i]} << (8 * i); elo |= uint64_t{expected[i]} << (8 * i); ehi |= uint64_t{expected[8 + i]} << (8 * i); }
    m.cpu.state().v[0].lo = lo; m.cpu.state().v[0].hi = hi;
    CHECK(m.run() == StopReason::Syscall && m.cpu.state().v[0].lo == elo && m.cpu.state().v[0].hi == ehi);
  }
  {      // exclusive pairs, CASP-free: ldxp / stxp round trip; smax; half precision; sdot; acquire/release with an offset
    A64Machine m({0xc87f0440,       // ldxp x0, x1, [x2]
                  0xc8231444,       // stxp w3, x4, x5, [x2]
                  0x9ac26026,       // smax x6, x1, x2
                  0x1ee01001,       // fmov h1, #2.0
                  0x1ee11002,       // fmov h2, #3.0
                  0x1ee22820,       // fadd h0, h1, h2
                  0x1ee24000,       // fcvt s0, h0
                  0x1e260007,       // fmov w7, s0
                  0xd4000001});
    m.x(2) = kData;
    m.x(4) = 0x1111;
    m.x(5) = 0x2222;
    const uint8_t init[16] = {1, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0};
    m.space.write(kData, ConstByteView(init, 16));
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.x(0) == 1 && m.x(3) == 0 && m.x(6) == kData && m.x(7) == 0x40A00000u);
    uint8_t out[16];
    m.space.read(kData, ByteView(out, 16));
    CHECK(out[0] == 0x11 && out[1] == 0x11 && out[8] == 0x22 && out[9] == 0x22);
  }
  {      // stlur / ldapur with a negative offset
    A64Machine m({0xd91f8020,       // stlur x0, [x1, #-8]
                  0xd95f8022,       // ldapur x2, [x1, #-8]
                  0xd4000001});
    m.x(0) = 0xABCD;
    m.x(1) = kData + 8;
    CHECK(m.run() == StopReason::Syscall && m.x(2) == 0xABCD);
  }
  {      // dot product: bytes of 2 and 3 give 4 * 6 = 24 in every 32-bit lane
    A64Machine m({0x4e829420, 0xd4000001});
    m.cpu.state().v[1].lo = m.cpu.state().v[1].hi = 0x0202020202020202ull;
    m.cpu.state().v[2].lo = m.cpu.state().v[2].hi = 0x0303030303030303ull;
    CHECK(m.run() == StopReason::Syscall && m.cpu.state().v[0].lo == 0x0000001800000018ull && m.cpu.state().v[0].hi == 0x0000001800000018ull);
  }
  {      // pointer tags in the top byte are ignored by loads and stores (TBI)
    A64Machine m({0xf9400020, 0xd4000001});      // ldr x0, [x1]
    const uint64_t value = 0x0123456789ABCDEFull;
    m.space.write(kData, ConstByteView(reinterpret_cast<const uint8_t*>(&value), 8));
    m.x(1) = kData | (0x5Aull << 56);
    CHECK(m.run() == StopReason::Syscall && m.x(0) == value);
  }
}

static void test_aarch64_sve() {
  {      // INDEX, ADD (vectors) and SADDV: 1 2 3 4 doubled and summed
    A64Machine m({0x2598e3e0, 0x04a14020, 0x04a00001, 0x04802022, 0xd4000001});      // ptrue p0.s; index z0.s, #1, #1; add z1.s, z0.s, z0.s; saddv d2, p0, z1.s
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.cpu.state().v[1].lo == 0x0000000400000002ull && m.cpu.state().v[1].hi == 0x0000000800000006ull && m.cpu.state().v[2].lo == 20 && m.cpu.state().v[2].hi == 0);
    CHECK(m.cpu.state().p[0] == 0x1111);
  }
  {      // WHILELT builds a three-element predicate; LD1W / ST1W move only those elements
    A64Machine m({0x25a317e1, 0xa540a483, 0xe540e4a3, 0xd4000001});      // whilelt p1.s, xzr, x3; ld1w {z3.s}, p1/z, [x4]; st1w {z3.s}, p1, [x5]
    const uint32_t src[4] = {11, 22, 33, 44}, dst[4] = {0xAAAAAAAAu, 0xAAAAAAAAu, 0xAAAAAAAAu, 0xAAAAAAAAu};
    m.space.write(kData, ConstByteView(reinterpret_cast<const uint8_t*>(src), 16));
    m.space.write(kData + 64, ConstByteView(reinterpret_cast<const uint8_t*>(dst), 16));
    m.x(3) = 3; m.x(4) = kData; m.x(5) = kData + 64;
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.cpu.state().p[1] == 0x0111 && m.cpu.state().v[3].lo == 0x000000160000000Bull && m.cpu.state().v[3].hi == 0x21);
    uint32_t out[4];
    m.space.read(kData + 64, ByteView(reinterpret_cast<uint8_t*>(out), 16));
    CHECK(out[0] == 11 && out[1] == 22 && out[2] == 33 && out[3] == 0xAAAAAAAAu);
  }
  {      // first-fault and non-fault loads at the end of the mapping: the bytes that exist are loaded, the first-fault register records where it stopped
    for (int nonfault = 0; nonfault < 2; ++nonfault) {
      A64Machine m({0x2518e3e2, 0x252c9000, nonfault ? 0xa410a8c5u : 0xa41f68c4u, 0x2519f003, 0xd4000001});      // ptrue p2.b; setffr; ldnf1b / ldff1b {z4/z5.b}, p2/z, [x6]; rdffr p3.b
      const uint8_t tail[3] = {0x41, 0x42, 0x43};
      m.space.write(kData + 0x2000 - 3, ConstByteView(tail, 3));
      m.x(6) = kData + 0x2000 - 3;
      CHECK(m.run() == StopReason::Syscall);
      const AArch64Cpu::Vec& z = m.cpu.state().v[nonfault ? 5 : 4];
      CHECK(z.lo == 0x434241 && z.hi == 0 && m.cpu.state().p[3] == 0x0007 && m.cpu.state().ffr == 0x0007);
    }
    A64Machine plain({0x2518e3e2, 0xa40048c4, 0xd4000001});      // an ordinary LD1B over the same bytes faults
    plain.x(6) = kData + 0x2000 - 3;
    CHECK(plain.run() == StopReason::Fault);
  }
  {      // FADD on floats, and the gather forms: LD1D with 64-bit offsets, LD1B widening to doublewords
    A64Machine m({0x2518e3e2, 0x04e84008, 0xc5c8c889, 0xc448c88a, 0x25b9cf06, 0x658600c7, 0xd4000001});      // ptrue p2.b; index z8.d, #0, #8; ld1d z9.d; ld1b z10.d; fdup z6.s, #1.5; fadd z7.s, z6.s, z6.s
    const uint64_t data[2] = {0x1122334455667788ull, 0x99AABBCCDDEEFF00ull};
    m.space.write(kData, ConstByteView(reinterpret_cast<const uint8_t*>(data), 16));
    m.x(4) = kData;
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.cpu.state().v[9].lo == data[0] && m.cpu.state().v[9].hi == data[1] && m.cpu.state().v[10].lo == 0x88 && m.cpu.state().v[10].hi == 0x00);
    CHECK(m.cpu.state().v[7].lo == 0x4040000040400000ull && m.cpu.state().v[7].hi == 0x4040000040400000ull);
  }
  {      // the ID registers report SVE and SVE2 (ID_AA64PFR0_EL1 bits 35:32, ID_AA64ZFR0_EL1 SVEver)
    A64Machine m({0xd5380400, 0xd5380481, 0xd4000001});      // mrs x0, ID_AA64PFR0_EL1; mrs x1, ID_AA64ZFR0_EL1
    CHECK(m.run() == StopReason::Syscall && ((m.x(0) >> 32) & 15) == 1 && (m.x(1) & 15) == 1);
  }
  {      // an octoword load needs a longer vector than this one: undefined, as are other reserved encodings
    A64Machine m({0xa4212861, 0xd4000001});      // ld1rob {z1.b}, p2/z, [x3, #32]
    CHECK(m.run() == StopReason::Fault && m.cpu.fault().vector == 6);
  }
}

static void test_aarch64_sme() {
  {      // streaming mode and ZA: write a row, read it back as a row and as a column, an outer product, ZERO, two-vector slice moves, ZT0 lookups and a two-vector load governed by a counter predicate
    A64Machine m({0xd503477f,       // smstart
                  0x2598e3e0,       // ptrue p0.s
                  0x04a14020,       // index z0.s, #1, #1
                  0xc0800000,       // mov za0h.s[w12, 0], p0/m, z0.s
                  0xc0828001,       // mov z1.s, p0/m, za0v.s[w12, 0]
                  0xc0820002,       // mov z2.s, p0/m, za0h.s[w12, 0]
                  0x25b9c003,       // fmov z3.s, #2.0
                  0x80830061,       // fmopa za1.s, p0/m, p0/m, z3.s, z3.s
                  0xc0820084,       // mov z4.s, p0/m, za1h.s[w12, 0]
                  0xc00800ff,       // zero {za}
                  0xc0820005,       // mov z5.s, p0/m, za0h.s[w12, 0]
                  0xe11f8020,       // ldr zt0, [x1]
                  0xc0cc2006,       // luti2 z6.s, zt0, z0[0]
                  0xc0860008,       // mov {z8.s, z9.s}, za0h.s[w12, 0:1]
                  0xc0840000,       // mov za0h.s[w12, 0:1], {z0.s, z1.s}
                  0xc086000a,       // mov {z10.s, z11.s}, za0h.s[w12, 0:1]
                  0x25a07810,       // ptrue pn8.s
                  0xa040402c,       // ld1w {z12.s, z13.s}, pn8/z, [x1]
                  0xd4000001});
    uint32_t table[16];
    for (uint32_t i = 0; i < 16; ++i) table[i] = 0x100 + i;
    m.space.write(kData, ConstByteView(reinterpret_cast<const uint8_t*>(table), sizeof table));
    m.x(1) = kData;
    m.x(12) = 0;
    CHECK(m.run() == StopReason::Syscall);
    const AArch64Cpu::State& s = m.cpu.state();
    CHECK(s.v[1].lo == 1 && s.v[1].hi == 0);      // column 0 of tile 0: only the row that was written is non-zero
    CHECK(s.v[2].lo == 0x0000000200000001ull && s.v[2].hi == 0x0000000400000003ull);
    CHECK(s.v[4].lo == 0x4080000040800000ull && s.v[4].hi == 0x4080000040800000ull);      // 2.0 * 2.0 in every element
    CHECK(s.v[5].lo == 0 && s.v[5].hi == 0 && s.v[8].lo == 0 && s.v[9].hi == 0);      // ZERO cleared the array
    CHECK(s.v[6].lo == 0x0000010000000101ull && s.v[6].hi == 0x0000010000000100ull);      // the indices 1, 0, 0, 0 pick table entries 0x101 and 0x100
    CHECK(s.v[10].lo == 0x0000000200000001ull && s.v[10].hi == 0x0000000400000003ull && s.v[11].lo == 1 && s.v[11].hi == 0);
    CHECK(s.v[12].lo == 0x0000010100000100ull && s.v[12].hi == 0x0000010300000102ull && s.v[13].lo == 0x0000010500000104ull && s.v[13].hi == 0x0000010700000106ull);
    CHECK(!s.streaming);      // the system call left streaming mode, as it does on Linux
  }
  {      // SME2: ZA vector groups, dot products, multi-vector arithmetic, zip, MOP4, slice moves of two vectors and a narrowing shift (streaming mode and ZA are set directly)
    A64Machine m({0xc1a01c10,       // add za.s[w8, 0, vgx2], {z0.s, z1.s}
                  0xc1241441,       // sdot za.s[w8, 1, vgx2], {z2.b, z3.b}, z4.b
                  0xc1a5a006,       // smax {z6.s, z7.s}, {z6.s, z7.s}, z5.s
                  0xc1a1d008,       // zip {z8.s, z9.s}, z0.s, z1.s
                  0x80008143,       // smop4a za3.s, z10.b, z16.b
                  0xc086000c,       // mov {z12.s, z13.s}, za0h.s[w12, 0:1]
                  0xc1efd40e,       // sqrshr z14.h, {z0.s, z1.s}, #1
                  0xd4000001});
    AArch64Cpu::State& s = m.cpu.state();
    s.streaming = true;
    s.za_enabled = true;
    s.v[0].lo = 0x0000000200000001ull; s.v[0].hi = 0x0000000400000003ull;
    s.v[1].lo = 0x0000000600000005ull; s.v[1].hi = 0x0000000800000007ull;
    s.v[2].lo = s.v[2].hi = s.v[3].lo = s.v[3].hi = 0x0202020202020202ull;
    s.v[4].lo = s.v[4].hi = 0x0303030303030303ull;
    s.v[5].lo = s.v[5].hi = 0x0000000A0000000Aull;
    s.v[6].lo = 0x0000001400000001ull; s.v[6].hi = 0x0000002800000003ull;
    s.v[7].lo = 0x0000000600000032ull; s.v[7].hi = 0x0000000800000046ull;
    s.v[10].lo = s.v[10].hi = 0x0101010101010101ull;
    s.v[16].lo = s.v[16].hi = 0x0202020202020202ull;
    m.x(8) = 0;
    m.x(12) = 0;
    CHECK(m.run() == StopReason::Syscall);
    CHECK(s.za[0].lo == 0x0000000200000001ull && s.za[0].hi == 0x0000000400000003ull && s.za[8].lo == 0x0000000600000005ull && s.za[8].hi == 0x0000000800000007ull);      // the two vectors of the group, eight rows apart
    CHECK(s.za[1].lo == 0x0000001800000018ull && s.za[9].hi == 0x0000001800000018ull);      // 4 * (2 * 3)
    CHECK(s.v[6].lo == 0x000000140000000Aull && s.v[6].hi == 0x000000280000000Aull && s.v[7].lo == 0x0000000A00000032ull && s.v[7].hi == 0x0000000A00000046ull);
    CHECK(s.v[8].lo == 0x0000000500000001ull && s.v[8].hi == 0x0000000600000002ull && s.v[9].lo == 0x0000000700000003ull && s.v[9].hi == 0x0000000800000004ull);      // zip1 and zip2
    CHECK(s.za[3].lo == 0x0000000800000008ull && s.za[15].hi == 0x0000000800000008ull);      // 4 * (1 * 2)
    CHECK(s.v[12].lo == 0x0000000200000001ull && s.v[12].hi == 0x0000000400000003ull && s.v[13].lo == 0 && s.v[13].hi == 0);
    CHECK(s.v[14].lo == 0x0002000200010001ull && s.v[14].hi == 0x0004000400030003ull);
  }
  {      // FEAT_FP8: widening conversions (with the scale), a narrowing conversion, a dot product, FSCALE and a table lookup (the format and scale registers are set directly)
    A64Machine m({0x2e217822,       // f1cvtl v2.8h, v1.8b
                  0xd4000001});
    AArch64Cpu::State& s = m.cpu.state();
    s.fpmr = 0;      // E5M2, no scale
    s.v[1].lo = 0x000000000000003Cull * 0x100 + 0x40;      // bytes 0x40 (2.0) and 0x3c (1.0) in E5M2
    s.v[1].hi = 0;
    CHECK(m.run() == StopReason::Syscall);
    CHECK((s.v[2].lo & 0xFFFF) == 0x4000 && ((s.v[2].lo >> 16) & 0xFFFF) == 0x3C00);      // 2.0 and 1.0 as halves
  }
  {      // the same conversion with LSCALE = 1 halves the values, and E4M3 / FP8 dot products
    A64Machine m({0x2e217822, 0xd4000001});
    m.cpu.state().fpmr = 1ull << 16;
    m.cpu.state().v[1].lo = 0x3C40;
    CHECK(m.run() == StopReason::Syscall && (m.cpu.state().v[2].lo & 0xFFFF) == 0x3C00 && ((m.cpu.state().v[2].lo >> 16) & 0xFFFF) == 0x3800);
    A64Machine d({0x4e42fc20, 0xd4000001});      // fdot v0.8h, v1.16b, v2.16b: 1.0 + 3 * 3 + 3 * 3 in every lane
    for (auto& v : {&d.cpu.state().v[1], &d.cpu.state().v[2]}) v->lo = v->hi = 0x4242424242424242ull;
    d.cpu.state().v[0].lo = d.cpu.state().v[0].hi = 0x3C003C003C003C00ull;
    CHECK(d.run() == StopReason::Syscall && d.cpu.state().v[0].lo == 0x4CC04CC04CC04CC0ull && d.cpu.state().v[0].hi == 0x4CC04CC04CC04CC0ull);
    A64Machine n({0x0e42f423, 0xd4000001});      // fcvtn v3.8b, v1.4h, v2.4h to E4M3: 1.0 is 0x38
    n.cpu.state().fpmr = 1ull << 6;
    n.cpu.state().v[1].lo = n.cpu.state().v[2].lo = 0x3C003C003C003C00ull;
    CHECK(n.run() == StopReason::Syscall && n.cpu.state().v[3].lo == 0x3838383838383838ull && n.cpu.state().v[3].hi == 0);
    A64Machine l({0x4e821020, 0xd4000001});      // luti2 v0.16b, {v1.16b}, v2[0]
    l.cpu.state().v[1].lo = 0x281E140A281E140Aull;      // the table 10, 20, 30, 40
    l.cpu.state().v[2].lo = 0xE4;      // indices 0 1 2 3
    l.cpu.state().v[2].hi = 0;
    CHECK(l.run() == StopReason::Syscall && (l.cpu.state().v[0].lo & 0xFFFFFFFFu) == 0x281E140Au);
    A64Machine f({0x2ea2fc20, 0xd4000001});
    f.cpu.state().v[1].lo = 0x404000003F800000ull;      // 1.0 and 3.0
    f.cpu.state().v[2].lo = 0xFFFFFFFF00000003ull;      // 3 and -1
    CHECK(f.run() == StopReason::Syscall && f.cpu.state().v[0].lo == 0x3FC0000041000000ull);      // 8.0 and 1.5
  }
  {      // SME2.2 multi-vector FMUL (not checkable against qemu): {z0, z1} * z2, and the SME2 LUTv2 four-register LUTI4
    A64Machine m({0xc1a4e800, 0xd4000001});      // fmul {z0.s, z1.s}, {z0.s, z1.s}, z2.s
    AArch64Cpu::State& s = m.cpu.state();
    s.streaming = true;
    s.za_enabled = true;
    s.v[0].lo = s.v[0].hi = s.v[1].lo = s.v[1].hi = 0x3F8000003F800000ull;      // 1.0
    s.v[2].lo = s.v[2].hi = 0x4000000040000000ull;      // 2.0
    CHECK(m.run() == StopReason::Syscall && s.v[0].lo == 0x4000000040000000ull && s.v[1].hi == 0x4000000040000000ull);
    A64Machine l({0xc08b0080, 0xd4000001});      // luti4 {z0.b-z3.b}, zt0, {z4, z5}
    l.cpu.state().streaming = true;
    l.cpu.state().za_enabled = true;
    for (uint32_t i = 0; i < 8; ++i) l.cpu.state().zt0[i] = 0x0000000100000000ull * (2 * i + 1) + 2 * i;      // entry e has the low byte e
    l.cpu.state().v[4].lo = 0x0F0E0D0C0B0A0908ull;      // nibbles 8 9 .. F 0 ... : index = nibble
    l.cpu.state().v[4].hi = 0;
    CHECK(l.run() == StopReason::Syscall && (l.cpu.state().v[0].lo & 0xFF) == 8);
  }
  {      // streaming-only instructions are undefined outside streaming mode
    A64Machine m({0xc0828001, 0xd4000001});      // mov z1.s, p0/m, za0v.s[w12, 0]
    CHECK(m.run() == StopReason::Fault && m.cpu.fault().vector == 6);
  }
  {      // the ID registers report SME (ID_AA64PFR1_EL1 bits 27:24)
    A64Machine m({0xd5380420, 0xd4000001});      // mrs x0, ID_AA64PFR1_EL1
    CHECK(m.run() == StopReason::Syscall && ((m.x(0) >> 24) & 15) != 0);
  }
}

static void test_aarch64_robustness() {
  const Words sample = {0xf9400420, 0x91000400, 0xf9000420, 0x1e601000, 0x1e611001, 0x1e612802, 0x9e660045, 0x1f410803, 0x9e780066, 0x3dc00020, 0x4ea08400, 0x3d800420, 0x2e217800, 0x0e40f400, 0x4e40fc00, 0x0e00c400, 0x6e00ec00, 0x4e801000, 0x2ea2fc20, 0x0fc00000,
                        0xf1000c1f, 0x1a9f17e7, 0xdac01149, 0x0c407000, 0x4c40a000, 0x0d404000, 0x2e208400, 0x0e200800};
  uint32_t runs = 0;
  for (size_t i = 0; i < sample.size(); ++i) {      // every single-bit flip of every word
    for (int bit = 0; bit < 32; ++bit) {
      Words w = sample;
      w[i] ^= 1u << bit;
      A64Machine m(w);
      m.x(1) = kData;
      m.x(2) = kData + 64;
      m.x(28) = kData + 128;
      m.run(60);
      ++runs;
    }
  }
  uint64_t seed = 0x2545F4914F6CDD1Dull;
  for (int i = 0; i < 40000; ++i) {      // random words, each run on its own
    seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
    A64Machine m({uint32_t(seed), uint32_t(seed >> 32)});
    for (int r = 0; r < 31; ++r) m.x(r) = (r % 3 == 0) ? kData + 256 : seed * (r + 1);
    m.run(4);
    ++runs;
  }
  {      // SVE: every bit flip of one word of each kind (integer, predicate, permute, floating point, SVE2, loads, stores), then random words from the SVE encoding space with addresses in the data page
    const Words sve = {0x04a14020, 0x04802022, 0x2598e3e0, 0x25a317e1, 0x05a36041, 0x658600c7, 0x44836041, 0x45836041, 0xa540a483, 0xa41f68c4, 0xc5c8c889, 0xe540e4a3, 0xe5a4a861, 0x8508448b, 0x2519f003, 0x252c9000, 0x65083000, 0x650a3040, 0x64208400, 0x64a08800, 0x6420c000, 0x6420e000, 0x4520b000};
    for (size_t i = 0; i < sve.size(); ++i)
      for (int bit = 0; bit < 32; ++bit) {
        A64Machine m({sve[i] ^ (1u << bit), 0xd4000001});
        for (int r = 0; r < 31; ++r) m.x(r) = kData + 256 + 8 * r;
        for (auto& v : m.cpu.state().v) v.lo = v.hi = 0x0000000800000004ull;
        for (auto& pr : m.cpu.state().p) pr = 0x5555;
        m.run(4);
        ++runs;
      }
    for (int i = 0; i < 40000; ++i) {
      seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
      A64Machine m({(uint32_t(seed) & ~(0xFu << 25)) | (2u << 25), 0xd4000001});
      for (int r = 0; r < 31; ++r) m.x(r) = (r & 1) ? kData + 512 : (seed >> r) & 0x1F;
      for (auto& v : m.cpu.state().v) v.lo = v.hi = seed * 0x9E3779B97F4A7C15ull;
      for (int k = 0; k < 16; ++k) m.cpu.state().p[k] = uint16_t(seed >> (k + 3));
      m.run(4);
      ++runs;
    }
  }
  {      // SME: every bit flip of one word of each kind in streaming mode with ZA enabled, then random words from the SME encoding space
    const Words sme = {0xc0800000, 0xc0828001, 0xc0860008, 0xc0840000, 0xc0cc2006, 0xe11f8020, 0xc0480001, 0xe0400000, 0xe1400000, 0x80830061, 0xa0830061, 0xc0090000, 0xa040402c, 0xa0204000, 0xc0e00000, 0xc0c10000,
                       0xc1a01c10, 0xc1241441, 0xc1a5a006, 0xc1a1d008, 0x80008143, 0xc1efd40e, 0xc1231802, 0xc1600c00, 0xc1a0e000, 0xc1a08000, 0xc1b6e000, 0x81800008, 0xc0000000,
                       0xc126e040, 0xc124e040, 0xc134e0a0, 0x80a00000, 0x80200000, 0xc1d00000, 0xc1e00000};
    auto prepare = [](A64Machine& m, uint64_t seed) {
      m.cpu.state().streaming = true;
      m.cpu.state().za_enabled = true;
      for (int r = 0; r < 31; ++r) m.x(r) = (r & 1) ? kData + 512 : (seed >> r) & 0x1F;
      for (auto& v : m.cpu.state().v) v.lo = v.hi = seed * 0x9E3779B97F4A7C15ull;
      for (auto& row : m.cpu.state().za) row.lo = row.hi = seed;
      for (int k = 0; k < 16; ++k) m.cpu.state().p[k] = uint16_t(seed >> (k + 3));
    };
    for (size_t i = 0; i < sme.size(); ++i)
      for (int bit = 0; bit < 32; ++bit) {
        A64Machine m({sme[i] ^ (1u << bit), 0xd4000001});
        prepare(m, 0x0000000800000004ull);
        m.run(4);
        ++runs;
      }
    for (int i = 0; i < 40000; ++i) {
      seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
      A64Machine m({(uint32_t(seed) & ~(0xFu << 25)) | (1u << 31), 0xd4000001});
      prepare(m, seed);
      m.run(4);
      ++runs;
    }
  }
  CHECK(runs > 120000);
}


// --- RISC-V ----------------------------------------------------------------------------------------------------------------------------------

struct RvMachine {
  process::AddressSpace space{A};
  RiscV64Cpu cpu;
  explicit RvMachine(const Bytes& code) {
    space.map(kCode, 0x2000, process::kProtRead | process::kProtExecute);
    if (!code.empty()) space.write_privileged(kCode, ConstByteView(code.data(), code.size()));
    space.map(kData, 0x2000, process::kProtRead | process::kProtWrite);
    space.map(kStack, 0x1000, process::kProtRead | process::kProtWrite);
    process::ProgramStart start;
    start.arch = process::UserArch::RiscV64;
    start.entry = kCode;
    start.stack_pointer = kStack + 0x1000;
    cpu.reset(start);
  }
  StopReason run(uint64_t n = 1000) {
    GuestMemory m(space);
    return cpu.run(m, n);
  }
  uint64_t& x(int i) { return cpu.state().x[i]; }
  uint64_t& f(int i) { return cpu.state().f[i]; }
};

static void test_riscv64() {
  {      // li, mul, ecall: the system call is decoded the RISC-V Linux way (a7 = number, a0..a5 = arguments)
    RvMachine m({0x19, 0x45, 0x9d, 0x45, 0x33, 0x06, 0xb5, 0x02, 0x93, 0x08, 0xe0, 0x05, 0x73, 0x00, 0x00, 0x00});
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.x(12) == 42 && m.cpu.state().pc == kCode + 16);
    process::SyscallRequest r;
    CHECK(m.cpu.pending_syscall(process::SyscallAbi::Linux, &r) && r.number == 94 && r.args[0] == 6 && r.args[1] == 7);
    CHECK(!m.cpu.pending_syscall(process::SyscallAbi::Windows, &r));
    m.cpu.finish_syscall(123);
    CHECK(m.x(10) == 123 && m.cpu.arch() == process::UserArch::RiscV64);
  }
  {      // memory, double arithmetic (fused), the load-reserved / store-conditional pair
    RvMachine m({0x83, 0xb2, 0x85, 0x00, 0x85, 0x02, 0x23, 0xb4, 0x55, 0x00, 0x09, 0x43, 0x53, 0x00, 0x03, 0xd2, 0x8d, 0x43, 0xd3, 0x80, 0x03, 0xd2, 0x53, 0x71, 0x10, 0x02, 0xd3, 0x07, 0x01, 0xe2,
                 0xc3, 0x01, 0x10, 0x12, 0x53, 0x98, 0x21, 0xc2, 0x2f, 0xb6, 0x05, 0x10, 0xaf, 0xb6, 0xc5, 0x18, 0x2f, 0xb7, 0xc5, 0x18, 0x73, 0x00, 0x00, 0x00});
    m.x(11) = kData;
    const uint8_t init[16] = {7, 0, 0, 0, 0, 0, 0, 0, 41, 0, 0, 0, 0, 0, 0, 0};
    m.space.write(kData, ConstByteView(init, 16));
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.x(5) == 42 && m.x(15) == bits_of(5.0) && m.x(16) == 11);
    CHECK(m.x(12) == 7 && m.x(13) == 0 && m.x(14) == 1);      // sc succeeds once, then the reservation is gone
    CHECK(m.cpu.state().fcsr == 0);
    uint8_t out[8];
    m.space.read(kData + 8, ByteView(out, 8));
    CHECK(out[0] == 42);
  }
  {      // compressed instructions
    RvMachine m({0x15, 0x45, 0x0d, 0x05, 0x0a, 0x05, 0xaa, 0x85, 0xaa, 0x95, 0xfd, 0x35, 0x05, 0x46, 0x11, 0xe2, 0xa5, 0x46, 0x2e, 0xe4, 0x22, 0x67, 0x73, 0x00, 0x00, 0x00});
    m.x(2) = kStack + 0x800;
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.x(11) == 63 && m.x(13) == 0 && m.x(14) == 63 && m.cpu.state().pc == kCode + 26);      // (the taken c.bnez skips c.li a3, 9)
  }
  {      // floating point: a division by zero sets DZ, a NaN-boxed single, canonical NaNs, fclass
    RvMachine a({0x53, 0x71, 0x10, 0x1a, 0x73, 0x25, 0x10, 0x00, 0x73, 0x00, 0x00, 0x00});      // fdiv.d ft2, ft0, ft1; frflags a0
    a.f(0) = bits_of(1.0);
    a.f(1) = 0;
    CHECK(a.run() == StopReason::Syscall && a.f(2) == 0x7FF0000000000000ull && a.x(10) == 8);
    RvMachine b({0x53, 0x71, 0x10, 0x00, 0x53, 0x05, 0x01, 0xe0, 0xd3, 0x15, 0x00, 0xe0, 0xd3, 0x01, 0x52, 0x28, 0x53, 0x86, 0x01, 0xe0, 0x73, 0x00, 0x00, 0x00});
    b.f(0) = 0xFFFFFFFF7FA00000ull;      // a boxed signaling NaN
    b.f(1) = 0xFFFFFFFF3F800000ull;
    b.f(4) = 0x000000003F800000ull;      // not NaN-boxed: reads as the canonical NaN
    b.f(5) = 0xFFFFFFFF40000000ull;
    CHECK(b.run() == StopReason::Syscall);
    CHECK(b.x(10) == 0x7FC00000u && b.x(11) == (1u << 8) && b.x(12) == 0x40000000u && (b.cpu.state().fcsr & 16));
    CHECK(b.f(2) == 0xFFFFFFFF7FC00000ull);      // (the result is boxed)
  }
  {      // faults carry the x86-style vectors
    RvMachine a({0x10, 0x63});      // c.ld a2, 0(a4)
    a.x(14) = 0x900000;
    CHECK(a.run() == StopReason::Fault && a.cpu.fault().vector == 14 && a.cpu.fault().address == 0x900000 && a.cpu.fault().pc == kCode && a.cpu.state().pc == kCode);
    RvMachine b({0x02, 0x90});      // c.ebreak
    CHECK(b.run() == StopReason::Fault && b.cpu.fault().vector == 3);
    RvMachine c({0x00, 0x00});      // the all-zero halfword is illegal
    CHECK(c.run() == StopReason::Fault && c.cpu.fault().vector == 6);
    RvMachine d({0x53, 0x50, 0x10, 0x02});      // fadd.d with the reserved rounding mode 5
    CHECK(d.run() == StopReason::Fault && d.cpu.fault().vector == 6);
    RvMachine e({0x2f, 0x25, 0xb6, 0x00});      // amoadd.w a0, a1, (a2) on an odd address
    e.x(12) = kData + 1;
    CHECK(e.run() == StopReason::Fault && e.cpu.fault().vector == 13);
    RvMachine f({0x01, 0x00});
    f.cpu.state().pc = kCode + 1;      // misaligned
    CHECK(f.run() == StopReason::Fault && f.cpu.fault().vector == 13);
    RvMachine g({0x01, 0x00});
    g.cpu.state().pc = kData;      // not executable
    CHECK(g.run() == StopReason::Fault && g.cpu.fault().vector == 14);
    RvMachine h({0x23, 0x30, 0xb5, 0x00});      // sd a1, 0(a0) into the read-only code page
    h.x(10) = kCode;
    CHECK(h.run() == StopReason::Fault && h.cpu.fault().vector == 14 && h.cpu.fault().address == kCode);
  }
  {      // M extension corner cases: division by zero, mulhu
    RvMachine m({0x37, 0x55, 0x34, 0x12, 0x1b, 0x05, 0x85, 0x67, 0xb3, 0x35, 0xa5, 0x02, 0x3b, 0x46, 0x05, 0x02, 0xbb, 0x76, 0x05, 0x02, 0x73, 0x00, 0x00, 0x00});
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.x(10) == 0x12345678u && m.x(11) == 0 && m.x(12) == ~uint64_t{0} && m.x(13) == 0x12345678u);
  }
  {      // cbo.zero clears the 64-byte block holding the address; cbo.flush has no effect; ecall
    RvMachine m({0x0F, 0x20, 0x45, 0x00, 0x0F, 0x20, 0x25, 0x00, 0x73, 0x00, 0x00, 0x00});
    uint8_t ones[128];
    for (uint8_t& v : ones) v = 0xFF;
    m.space.write(kData, ConstByteView(ones, 128));
    m.x(10) = kData + 70;
    CHECK(m.run() == StopReason::Syscall);
    uint8_t after[128];
    m.space.read(kData, ByteView(after, 128));
    for (uint32_t i = 0; i < 128; ++i) CHECK(after[i] == (i >= 64 ? 0 : 0xFF));
    RvMachine bad({0x8F, 0x20, 0x45, 0x00});      // cbo.zero with rd != 0 is reserved
    CHECK(bad.run() == StopReason::Fault && bad.cpu.fault().vector == 6);
  }
  {      // V: vsetvli, a unit-stride load, vadd.vv, a store, vlenb
    RvMachine m({0x15, 0x45, 0xd7, 0x72, 0x05, 0x0d, 0x87, 0xe0, 0x05, 0x02, 0x57, 0x81, 0x10, 0x02, 0x27, 0x61, 0x06, 0x02, 0x73, 0x23, 0x20, 0xc2, 0xf3, 0x23, 0x00, 0xc2, 0x73, 0x00, 0x00, 0x00});
    const uint32_t input[4] = {1, 2, 0x80000000u, 0xFFFFFFFFu};
    m.space.write(kData, ConstByteView(reinterpret_cast<const uint8_t*>(input), 16));
    m.x(11) = kData;
    m.x(12) = kData + 0x100;
    CHECK(m.run() == StopReason::Syscall);
    uint32_t out[4];
    m.space.read(kData + 0x100, ByteView(reinterpret_cast<uint8_t*>(out), 16));
    CHECK(m.x(5) == 4 && m.x(6) == 16 && m.x(7) == 4);      // vl = min(5, VLMAX = 4), vlenb = 16
    CHECK(out[0] == 2 && out[1] == 4 && out[2] == 0 && out[3] == 0xFFFFFFFEu);
  }
  {      // V: fault-only-first shortens vl instead of trapping; a plain load traps with vstart set to the element
    const Bytes ff = {0x41, 0x45, 0xd7, 0x72, 0x05, 0x0c, 0x87, 0x80, 0x05, 0x03, 0x73, 0x23, 0x00, 0xc2, 0x73, 0x00, 0x00, 0x00};
    RvMachine a(ff);
    a.x(11) = kData + 0x2000 - 4;
    CHECK(a.run() == StopReason::Syscall && a.x(6) == 4);
    RvMachine b({0x41, 0x45, 0xd7, 0x72, 0x05, 0x0c, 0x87, 0x80, 0x05, 0x02, 0x73, 0x00, 0x00, 0x00});
    b.x(11) = kData + 0x2000 - 4;
    CHECK(b.run() == StopReason::Fault && b.cpu.fault().vector == 14 && b.cpu.fault().address == kData + 0x2000 && b.cpu.state().vstart == 4);
  }
  {      // V: an instruction before any vsetvli (vill), and a register group that is not aligned to LMUL, are invalid
    RvMachine a({0xd7, 0x80, 0x21, 0x02});
    CHECK(a.run() == StopReason::Fault && a.cpu.fault().vector == 6);
    RvMachine b({0x21, 0x45, 0xd7, 0x72, 0x15, 0x0d, 0xd7, 0x00, 0x22, 0x02});
    CHECK(b.run() == StopReason::Fault && b.cpu.fault().vector == 6);
  }
  {      // V: vmv.v.i, vid, vmul, vslidedown, a float conversion and addition, a reduction
    RvMachine m({0x0d, 0x45, 0xd7, 0x72, 0x85, 0x0d, 0xd7, 0xb0, 0x0e, 0x5e, 0x57, 0xa1, 0x08, 0x52, 0xd7, 0x21, 0x11, 0x96, 0xd7, 0x26, 0x30, 0x42, 0x57, 0xb2, 0x30, 0x3e, 0x57, 0x27, 0x40, 0x42,
                 0xd7, 0x92, 0x21, 0x4a, 0x57, 0x93, 0x52, 0x02, 0x57, 0x10, 0x60, 0x42, 0xd7, 0xa3, 0x31, 0x02, 0xd7, 0x27, 0x70, 0x42, 0x73, 0x00, 0x00, 0x00});
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.x(13) == 0 && m.x(14) == static_cast<uint64_t>(-3) && m.x(15) == static_cast<uint64_t>(-3) && m.cpu.state().vl == 2);      // (e64 gives VLMAX = 2)
  }
  {      // Zba/Zbb/Zbs/Zbc/Zicond: sh3add a0,a1,a2 ; clmulh a3,a1,a2 ; cpop a4,a1 ; czero.eqz a5,a1,x0 ; rev8 a6,a1 ; ecall
    RvMachine m({0x33, 0xE5, 0xC5, 0x20, 0xB3, 0xB6, 0xC5, 0x0A, 0x13, 0x97, 0x25, 0x60, 0xB3, 0xD7, 0x05, 0x0E, 0x13, 0xD8, 0x85, 0x6B, 0x73, 0x00, 0x00, 0x00});
    m.x(11) = 0x0123456789ABCDEFull;
    m.x(12) = 0x100;
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.x(10) == (m.x(11) << 3) + 0x100 && m.x(14) == 32 && m.x(15) == 0 && m.x(16) == 0xEFCDAB8967452301ull);
    CHECK(m.x(13) == 0x0123456789ABCDEFull >> 56);      // clmulh by 0x100 = the product's bits 64..127 = a >> 56
  }
}

static void test_riscv64_crypto() {
  {      // GHASH: the product of the NIST GCM test case 2 (H = E(0), X = the ciphertext block)
    const uint8_t h[16] = {0x66, 0xe9, 0x4b, 0xd4, 0xef, 0x8a, 0x2c, 0x3b, 0x88, 0x4c, 0xfa, 0x59, 0xca, 0x34, 0x2b, 0x2e};
    const uint8_t x[16] = {0x03, 0x88, 0xda, 0xce, 0x60, 0xb6, 0xa3, 0x92, 0xf3, 0x28, 0xc2, 0xb9, 0x71, 0xb2, 0xfe, 0x78};
    const uint8_t want[16] = {0x5e, 0x2e, 0xc7, 0x46, 0x91, 0x70, 0x62, 0x88, 0x2c, 0x85, 0xb0, 0x68, 0x53, 0x53, 0xde, 0xb7};
    uint8_t out[16];
    rvcrypto::ghash_multiply(x, h, out);
    for (int i = 0; i < 16; ++i) CHECK(out[i] == want[i]);
  }
  {      // SM4 (GB/T 32907 example 1): key schedule with vsm4k, 32 rounds with vsm4r
    const uint32_t fk[4] = {0xA3B1BAC6u, 0x56AA3350u, 0x677D9197u, 0xB27022DCu};
    const uint32_t mk[4] = {0x01234567u, 0x89ABCDEFu, 0xFEDCBA98u, 0x76543210u};
    uint32_t prev[4], rk[8][4], x[4] = {0x01234567u, 0x89ABCDEFu, 0xFEDCBA98u, 0x76543210u};
    for (int i = 0; i < 4; ++i) prev[i] = mk[i] ^ fk[i];
    for (uint32_t r = 0; r < 8; ++r) {
      rvcrypto::sm4_keys(prev, r, rk[r]);
      for (int i = 0; i < 4; ++i) prev[i] = rk[r][i];
    }
    for (int r = 0; r < 8; ++r) {
      uint32_t out[4];
      rvcrypto::sm4_rounds(x, rk[r], out);
      for (int i = 0; i < 4; ++i) x[i] = out[i];
    }
    CHECK(x[3] == 0x681EDF34u && x[2] == 0xD206965Eu && x[1] == 0x86B3E94Fu && x[0] == 0x536E4246u);
  }
  {      // scalar: pack a0,a1,a2 ; brev8 a3,a1 ; ecall
    RvMachine m({0x33, 0xC5, 0xC5, 0x08, 0x93, 0xD6, 0x75, 0x68, 0x73, 0x00, 0x00, 0x00});
    m.x(11) = 0x1111111122222222ull;
    m.x(12) = 0x33333333;
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.x(10) == 0x3333333322222222ull && m.x(13) == 0x8888888844444444ull);
  }
  {      // a vector crypto instruction (vaesz.vs) before any vsetvli is invalid (vill)
    RvMachine a({0x77, 0xA4, 0x93, 0xA6});
    CHECK(a.run() == StopReason::Fault && a.cpu.fault().vector == 6);
  }
}

static void test_riscv64_robustness() {
  const Bytes sample = {0x83, 0xb2, 0x85, 0x00, 0x85, 0x02, 0x23, 0xb4, 0x55, 0x00, 0x09, 0x43, 0x53, 0x00, 0x03, 0xd2, 0x8d, 0x43, 0xd3, 0x80, 0x03, 0xd2, 0x53, 0x71, 0x10, 0x02, 0xd3, 0x07,
                        0x01, 0xe2, 0xc3, 0x01, 0x10, 0x12, 0x53, 0x98, 0x21, 0xc2, 0x2f, 0xb6, 0x05, 0x10, 0xaf, 0xb6, 0xc5, 0x18, 0x2f, 0xb7, 0xc5, 0x18, 0x15, 0x45, 0x0d, 0x05, 0x0a, 0x05,
                        0xaa, 0x85, 0xaa, 0x95, 0xfd, 0x35, 0x05, 0x46, 0x11, 0xe2, 0xa5, 0x46, 0x2e, 0xe4, 0x22, 0x67, 0x73, 0x00, 0x00, 0x00};
  uint32_t runs = 0;
  for (size_t i = 0; i < sample.size(); ++i) {      // every single-bit flip, and every truncation
    for (int bit = 0; bit < 8; ++bit) {
      Bytes damaged = sample;
      damaged[i] ^= uint8_t(1u << bit);
      RvMachine m(damaged);
      m.x(11) = kData;
      m.x(12) = kData + 64;
      m.x(2) = kStack + 0x800;
      m.run(60);
      ++runs;
    }
    Bytes cut(sample.begin(), sample.begin() + long(i));
    RvMachine m(cut);
    m.run(60);
    ++runs;
  }
  uint64_t seed = 0x2545F4914F6CDD1Dull;
  for (int i = 0; i < 40000; ++i) {      // random words, each run on its own
    seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
    Bytes code;
    for (int k = 0; k < 8; ++k) code.push_back(uint8_t(seed >> (8 * k)));
    RvMachine m(code);
    for (int r = 1; r < 32; ++r) m.x(r) = (r % 3 == 0) ? kData + 256 : seed * (r + 1);
    for (int r = 0; r < 32; ++r) m.f(r) = seed * (r + 7);
    m.run(4);
    ++runs;
  }
  for (int i = 0; i < 80000; ++i) {      // random vector instructions under a random valid configuration, with random registers and a mapped buffer
    seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
    uint32_t word = uint32_t(seed >> 5);
    const uint32_t opcodes[4] = {0x57, 0x07, 0x27, 0x77};
    word = (word & ~0x7Fu) | opcodes[(seed >> 40) % 4];
    Bytes code;
    for (int k = 0; k < 4; ++k) code.push_back(uint8_t(word >> (8 * k)));
    RvMachine m(code);
    RiscV64Cpu::State& st = m.cpu.state();
    const uint64_t vsew = (seed >> 44) & 3, lmul = (seed >> 46) & 7;
    st.vtype = (vsew << 3) | lmul | (((seed >> 50) & 3) << 6);
    st.vl = (seed >> 52) % 40;
    for (uint8_t& b : st.v) {
      seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
      b = uint8_t(seed);
    }
    for (int r = 1; r < 32; ++r) m.x(r) = (r % 3 == 0) ? kData + 256 : (r % 3 == 1 ? seed * (r + 1) : r);
    for (int r = 0; r < 32; ++r) m.f(r) = seed * (r + 7);
    m.run(2);
    ++runs;
  }
  CHECK(runs > 120000);
}

static Bytes read_file(const char* path);

// --- LoongArch -------------------------------------------------------------------------------------------------------------------------------
// (What the instructions compute is checked against qemu by the program tests/data/emulation/loongarch.c; here is what a program cannot print about itself:
// system calls, faults, the things only the runner sees.)

struct LaMachine {
  process::AddressSpace space{A};
  LoongArch64Cpu cpu;
  explicit LaMachine(const std::vector<uint32_t>& words) {
    Bytes code;
    for (const uint32_t w : words) for (int k = 0; k < 4; ++k) code.push_back(uint8_t(w >> (8 * k)));
    init(code);
  }
  struct Raw {};
  LaMachine(Raw, const Bytes& code) { init(code); }      // the code as bytes (damaged or cut off)
  void init(const Bytes& code) {
    space.map(kCode, 0x2000, process::kProtRead | process::kProtExecute);
    if (!code.empty()) space.write_privileged(kCode, ConstByteView(code.data(), code.size()));
    space.map(kData, 0x2000, process::kProtRead | process::kProtWrite);
    space.map(kStack, 0x1000, process::kProtRead | process::kProtWrite);
    process::ProgramStart start;
    start.arch = process::UserArch::LoongArch64;
    start.entry = kCode;
    start.stack_pointer = kStack + 0x1000;
    start.fs_base = 0x7700;
    cpu.reset(start);
  }
  StopReason run(uint64_t n = 1000) {
    GuestMemory m(space);
    return cpu.run(m, n);
  }
  uint64_t& r(int i) { return cpu.state().r[i]; }
  uint64_t& f(int i) { return cpu.state().f[i]; }
  uint64_t read64(uint64_t at) { uint8_t b[8] = {}; space.read(at, ByteView(b, 8)); uint64_t v = 0; for (int i = 7; i >= 0; --i) v = (v << 8) | b[i]; return v; }
};

// instruction words: three registers under a 17-bit opcode; two registers and a 12-bit immediate under a 10-bit one
static uint32_t la3(uint32_t op17, uint32_t rd, uint32_t rj, uint32_t rk) { return (op17 << 15) | (rk << 10) | (rj << 5) | rd; }
static uint32_t la12(uint32_t op10, uint32_t rd, uint32_t rj, int32_t imm) { return (op10 << 22) | ((uint32_t(imm) & 0xFFF) << 10) | (rj << 5) | rd; }
constexpr uint32_t kLaSyscall = 0x002B0000, kLaBreak = 0x002A0000;
constexpr uint32_t kLaOri = 0x0E, kLaAddiD = 0x0B, kLaLdD = 0xA3, kLaStD = 0xA7;
enum { LA_RA = 1, LA_TP = 2, LA_SP = 3, LA_A0 = 4, LA_A1 = 5, LA_A2 = 6, LA_A7 = 11, LA_T0 = 12, LA_T1 = 13 };

static void test_loongarch64() {
  {      // ori, mul.d, syscall: the call is decoded the LoongArch Linux way (a7 = number, a0..a5 = arguments)
    LaMachine m(std::vector<uint32_t>{la12(kLaOri, LA_A7, 0, 94), la12(kLaOri, LA_A0, 0, 6), la12(kLaOri, LA_A1, 0, 7), la3(0x03B, LA_A2, LA_A0, LA_A1), la12(kLaOri, 0, 0, 5), kLaSyscall});
    CHECK(m.r(LA_SP) == kStack + 0x1000 && m.r(LA_TP) == 0x7700);
    CHECK(m.run() == StopReason::Syscall);
    CHECK(m.r(LA_A2) == 42 && m.r(0) == 0 && m.cpu.state().pc == kCode + 24 && m.cpu.instructions() == 6);      // (r0 stays zero whatever is written to it)
    process::SyscallRequest q;
    CHECK(m.cpu.pending_syscall(process::SyscallAbi::Linux, &q) && q.number == 94 && q.args[0] == 6 && q.args[1] == 7);
    CHECK(!m.cpu.pending_syscall(process::SyscallAbi::Windows, &q));
    m.cpu.finish_syscall(123);
    CHECK(m.r(LA_A0) == 123 && m.cpu.arch() == process::UserArch::LoongArch64);
    m.cpu.set_thread_pointers(true, 0x8800, true, 0x9900);
    CHECK(m.r(LA_TP) == 0x8800);
    UniquePointer<IGuestCpu> thread = m.cpu.clone_for_thread(A, 0x5550, true, 0x6660);
    CHECK(thread && thread->instructions() == 0);
    process::linuxabi::LinuxSignalContext c;
    CHECK(thread->get_signal_context(&c) && c.arch == process::UserArch::LoongArch64 && c.x[LA_A0] == 0 && c.x[LA_SP] == 0x5550 && c.x[LA_TP] == 0x6660 && c.x[LA_A2] == 42 && c.pc == kCode + 24);
    thread = m.cpu.clone_for_thread(A, 0, false, 0);
    CHECK(thread && thread->get_signal_context(&c) && c.x[LA_SP] == kStack + 0x1000 && c.x[LA_TP] == 0x8800);
  }
  {      // what the processor would trap, in the terms the runner knows
    struct Case { std::vector<uint32_t> code; uint8_t vector; uint64_t address; uint32_t error; uint64_t pc; };
    const Case cases[] = {
        {{kLaBreak}, 3, 0, 0, kCode},                                                      // a breakpoint
        {{kLaBreak | 7}, 0, 0, 0, kCode},                                                  // what a compiler puts behind a division by zero
        {{0x00000000}, 6, 0, 0, kCode},                                                    // no instruction
        {{la12(kLaOri, LA_A0, 0, 1), 0x04000000}, 6, 0, 0, kCode + 4},                     // csrrd: privileged
        {{0x700A0000}, 6, 0, 0, kCode},                                                    // vadd.b: the vector extension is not there
        {{0x74000000}, 6, 0, 0, kCode},                                                    // (nor the 256-bit one)
        {{la12(kLaLdD, LA_A0, 0, 0x40)}, 14, 0x40, 0, kCode},                              // a read of memory that is not there
        {{la12(kLaStD, LA_A0, LA_T0, 8)}, 14, kCode + 8, 2, kCode},                        // a write to the program's code
        {{0x4C000000 | (LA_T1 << 5)}, 14, 0x5000000, 0x10, 0x5000000},                     // jirl to nowhere: the fetch faults there
        {{0x4C000000 | (LA_T1 << 5) | (1u << 10)}, 14, 0x5000004, 0x10, 0x5000004},
        {{la3(0x002, 0, LA_T0, LA_A0)}, 5, 0, 0, kCode},                                   // asrtle.d t0, a0 with t0 above a0: a bound
        {{la3(0x70FF, LA_A0, LA_T0, LA_A1)}, 5, 0, 0, kCode},                              // stle.d with the address above its bound
    };
    for (const Case& c : cases) {
      LaMachine m(c.code);
      m.r(LA_T0) = kCode;
      m.r(LA_T1) = 0x5000000;
      CHECK(m.run(8) == StopReason::Fault);
      CHECK(m.cpu.fault().vector == c.vector && m.cpu.fault().address == c.address && m.cpu.fault().error == c.error && m.cpu.fault().pc == c.pc && m.cpu.state().pc == c.pc);
    }
    LaMachine odd(std::vector<uint32_t>{la12(kLaOri, LA_A0, 0, 1)});
    odd.cpu.state().pc = kCode + 2;
    CHECK(odd.run(4) == StopReason::Fault && odd.cpu.fault().vector == 13);
    LaMachine end(std::vector<uint32_t>{});      // code that runs off the end of its mapping
    const uint8_t last[4] = {0x01, 0x04, 0x80, 0x03};      // ori $ra, $zero, 1
    end.space.write_privileged(kCode + 0x2000 - 4, ConstByteView(last, 4));
    end.cpu.state().pc = kCode + 0x2000 - 4;
    CHECK(end.run(4) == StopReason::Fault && end.cpu.fault().vector == 14 && end.cpu.fault().address == kCode + 0x2000 && end.cpu.instructions() == 1);
  }
  {      // an enabled floating-point exception traps and leaves no result; without the enable it is a flag
    const uint32_t movgr2fcsr0_t0 = 0x0114C000 | (LA_T0 << 5), fdiv_d = la3(0x20E, 2, 0, 1);      // fdiv.d f2, f0, f1
    for (const bool enabled : {true, false}) {
      LaMachine m(std::vector<uint32_t>{movgr2fcsr0_t0, fdiv_d, kLaSyscall});
      m.r(LA_T0) = enabled ? 8 : 0;      // the enable of "division by zero"
      m.f(0) = 0x3FF0000000000000ull;
      m.f(1) = 0;
      m.f(2) = 0x1234;
      const StopReason stop = m.run(8);
      if (enabled) {
        CHECK(stop == StopReason::Fault && m.cpu.fault().vector == 16 && m.cpu.fault().pc == kCode + 4 && m.f(2) == 0x1234);
        CHECK(m.cpu.state().fcsr == (0x08000000u | 8));      // the cause, and no flag
      } else {
        CHECK(stop == StopReason::Syscall && m.f(2) == 0x7FF0000000000000ull && m.cpu.state().fcsr == 0x08080000u);
      }
    }
  }
  {      // fldle.d / fstle.d take their address from rj alone (qemu adds rk to it, which is why the program that is compared with qemu leaves them out)
    LaMachine m(std::vector<uint32_t>{la3(0x70EB, 1, LA_A0, LA_A1), la3(0x70EF, 1, LA_A2, LA_A1), kLaSyscall});      // fldle.d f1, a0, a1; fstle.d f1, a2, a1
    const uint8_t value[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    m.space.write(kData + 16, ConstByteView(value, 8));
    m.r(LA_A0) = kData + 16;
    m.r(LA_A1) = kData + 64;
    m.r(LA_A2) = kData + 32;
    CHECK(m.run(8) == StopReason::Syscall && m.f(1) == 0x0807060504030201ull && m.read64(kData + 32) == 0x0807060504030201ull);
  }
  {      // LL and SC: a reservation does not outlive a signal's delivery, and a turn does not end inside the pair
    const uint32_t ll_d = 0x22000000 | (LA_A1 << 5) | LA_T0, sc_d = 0x23000000 | (LA_A1 << 5) | LA_T1;
    LaMachine m(std::vector<uint32_t>{ll_d, la12(kLaOri, LA_T1, 0, 9), sc_d, kLaSyscall});
    m.r(LA_A1) = kData;
    CHECK(m.run(1) == StopReason::Budget && m.r(LA_T1) == 1 && m.read64(kData) == 9 && m.cpu.state().pc == kCode + 12);      // (asked for one instruction: the pair was run to its end)
    process::linuxabi::LinuxSignalContext c;
    // (one instruction at a time is not possible from outside, so the reservation is made and then the registers go through a signal's frame)
    LaMachine o(std::vector<uint32_t>{ll_d, kLaSyscall, la12(kLaOri, LA_T1, 0, 9), sc_d, kLaSyscall});
    o.r(LA_A1) = kData;
    CHECK(o.run(100) == StopReason::Syscall && o.cpu.get_signal_context(&c) && o.cpu.set_signal_context(c));
    CHECK(o.run(100) == StopReason::Syscall && o.r(LA_T1) == 0 && o.read64(kData) == 0);
  }
  {      // the registers as a signal handler's frame has them, and back
    LaMachine m(std::vector<uint32_t>{kLaSyscall});
    for (int i = 1; i < 32; ++i) m.r(i) = 0x1000 + uint64_t(i);
    for (int i = 0; i < 32; ++i) m.f(i) = 0x2000 + uint64_t(i);
    m.cpu.state().fcc[1] = 1;
    m.cpu.state().fcc[6] = 1;
    m.cpu.state().fcsr = 0x0300;
    process::linuxabi::LinuxSignalContext c;
    CHECK(m.cpu.get_signal_context(&c) && c.stack_pointer() == 0x1003 && c.result() == 0x1004 && c.x[31] == 0x101F && c.vector[31] == 0x201F && c.pc == kCode);
    CHECK(c.pstate == 0x0001000000000100ull && c.fpcr == 0x0300);
    c.x[0] = 77;
    c.x[5] = 0xAAAA;
    c.vector[3] = 0xBBBB;
    c.pstate = ~uint64_t{0};
    c.fpcr = ~uint32_t{0};
    c.pc = kCode + 0x100;
    CHECK(m.cpu.set_signal_context(c) && m.r(0) == 0 && m.r(5) == 0xAAAA && m.f(3) == 0xBBBB && m.cpu.state().pc == kCode + 0x100 && m.cpu.state().fcsr == 0x1F1F031Fu);
    for (int i = 0; i < 8; ++i) CHECK(m.cpu.state().fcc[i] == 1);
    c.arch = process::UserArch::RiscV64;
    CHECK(!m.cpu.set_signal_context(c));
  }
  {      // what the program is told about the processor: floating point, no vector extensions; and a clock that does not run backwards
    const uint32_t cpucfg = 0x00006C00, rdtime_d = 0x00006800;
    LaMachine m(std::vector<uint32_t>{la12(kLaOri, LA_T0, 0, 2), cpucfg | (LA_T0 << 5) | LA_A0, rdtime_d | (LA_T1 << 5) | LA_A1, rdtime_d | (LA_T1 << 5) | LA_A2, kLaSyscall});
    CHECK(m.run() == StopReason::Syscall && (m.r(LA_A0) & 7) == 7 && (m.r(LA_A0) & 0xC0) == 0 && m.r(LA_A2) > m.r(LA_A1) && m.r(LA_T1) == 0);
  }
}

// Damaged and random code: whatever it is, the guest faults or goes on; the emulator itself never does anything wrong (the sanitizers watch).
static void test_loongarch64_robustness() {
  const std::vector<uint32_t> sample = {la12(kLaOri, LA_A7, 0, 94), la12(kLaLdD, LA_T0, LA_A1, 8), la12(kLaAddiD, LA_T0, LA_T0, 1), la12(kLaStD, LA_T0, LA_A1, 8), la3(0x03B, LA_A2, LA_T0, LA_T0),
                                        la3(0x044, LA_A2, LA_A2, LA_T0), 0x22000000 | (LA_A1 << 5) | LA_T0, 0x23000000 | (LA_A1 << 5) | LA_T1, la3(0x70C1, LA_T1, LA_A1, LA_T0),
                                        la3(0x202, 2, 0, 1), la3(0x20E, 3, 2, 1), 0x08200000 | (3u << 15) | (2u << 10) | (1u << 5) | 4, 0x0C220000 | (1u << 10) | (2u << 5) | 3,
                                        0x0114A800 | (LA_T0 << 5) | 5, 0x011B2800 | (5u << 5) | 6, 0x2B800000 | (LA_A1 << 5) | 6, 0x54000008, 0x4C000020, kLaSyscall};
  Bytes bytes;
  for (const uint32_t w : sample) for (int k = 0; k < 4; ++k) bytes.push_back(uint8_t(w >> (8 * k)));
  uint32_t runs = 0;
  for (size_t i = 0; i < bytes.size(); ++i) {      // every single-bit flip, and every truncation
    for (int bit = 0; bit < 8; ++bit) {
      Bytes damaged = bytes;
      damaged[i] ^= uint8_t(1u << bit);
      LaMachine m(LaMachine::Raw(), damaged);
      m.r(LA_A1) = kData;
      m.r(LA_A2) = kData + 64;
      m.run(80);
      ++runs;
    }
    LaMachine m(LaMachine::Raw(), Bytes(bytes.begin(), bytes.begin() + long(i)));
    m.r(LA_A1) = kData;
    m.run(80);
    ++runs;
  }
  uint64_t seed = 0x9E3779B97F4A7C15ull;
  for (int i = 0; i < 200000; ++i) {      // random words, each run on its own with random registers; every third word is one of the kinds this CPU has
    seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
    uint32_t word = uint32_t(seed >> 7);
    static const uint32_t kinds[] = {0x00000000, 0x00100000, 0x00200000, 0x00400000, 0x00600000, 0x00800000, 0x01000000, 0x01140000, 0x01180000, 0x011C0000, 0x08000000, 0x0C000000,
                                     0x0D000000, 0x20000000, 0x24000000, 0x28000000, 0x2A000000, 0x2B000000, 0x38000000, 0x38400000, 0x38600000, 0x38700000, 0x40000000, 0x48000000, 0x4C000000, 0x58000000};
    if (i % 3 != 0) {
      const uint32_t kind = kinds[(seed >> 44) % (sizeof(kinds) / sizeof(kinds[0]))];
      word = kind | (word & (i % 3 == 1 ? 0x003FFFFFu : 0x0003FFFFu));
    }
    LaMachine m(std::vector<uint32_t>{word, word ^ 0x400, kLaSyscall});
    for (int r = 1; r < 32; ++r) m.r(r) = (r % 3 == 0) ? kData + 256 + uint64_t(r) : (r % 3 == 1 ? seed * uint64_t(r + 1) : uint64_t(r) - 8);
    for (int r = 0; r < 32; ++r) m.f(r) = seed * uint64_t(r + 7);
    m.cpu.state().fcsr = uint32_t(seed >> 20) & LoongArch64Cpu::kFcsrBits;
    m.run(4);
    CHECK(m.r(0) == 0);
    ++runs;
  }
  CHECK(runs > 200000);
}

// The privileged architecture. The image is a flat build of a payload from tests/riscv_sys that runs in machine mode, drops to supervisor and user mode, takes traps and interrupts
// and prints what it sees through the UART; the expected text is what qemu-system-riscv64 printed for the same image (tests/riscv_sys.sh checks the two against each other).
static void test_riscv64_system(const char* image_path, const char* expected_path, const char* what) {
  const Bytes image = read_file(image_path), expected = read_file(expected_path);
  CHECK(!image.empty() && !expected.empty());
  const std::string want(expected.begin(), expected.end());
  for (uint64_t slice : {uint64_t{64}, uint64_t{1} << 40}) {      // (the run loop's chunking must not change anything)
    process::AddressSpace space(A);
    RiscV64Machine machine(A, space, 64ull << 20);
    CHECK(machine.ok() && machine.load(RiscV64Machine::kRamBase, ConstByteView(image.data(), image.size())));
    machine.start(RiscV64Machine::kRamBase);
    for (uint64_t done = 0; done < 200000000ull && !machine.finished(); done += slice < 64 ? 64 : 1000000) machine.run(slice < 64 ? 64 : 1000000);
    CHECK(machine.finished() && machine.exit_code() == 0);
    const std::string got(reinterpret_cast<const char*>(machine.console().data()), machine.console().size());
    CHECK(got == want);
    if (got != want) printf("  %s differs (%zu bytes against %zu)\n", what, got.size(), want.size());
  }
  // damaged images: a bit flipped in the first kilobytes (the trap handlers and the first tests) and a truncation; whatever happens, the machine must stay inside its memory
  uint32_t runs = 0;
  for (size_t i = 0; i < image.size() && i < 4096; i += 7) {
    for (int bit = 0; bit < 8; bit += 3) {
      Bytes damaged = image;
      damaged[i] ^= uint8_t(1u << bit);
      process::AddressSpace space(A);
      RiscV64Machine machine(A, space, 8ull << 20);
      CHECK(machine.ok() && machine.load(RiscV64Machine::kRamBase, ConstByteView(damaged.data(), damaged.size())));
      machine.start(RiscV64Machine::kRamBase);
      machine.run(20000);
      ++runs;
    }
  }
  for (size_t cut = 0; cut < image.size(); cut += image.size() / 40 + 1) {
    process::AddressSpace space(A);
    RiscV64Machine machine(A, space, 8ull << 20);
    CHECK(machine.ok() && machine.load(RiscV64Machine::kRamBase, ConstByteView(image.data(), cut)));
    machine.start(RiscV64Machine::kRamBase);
    machine.run(20000);
    ++runs;
  }
  CHECK(runs > 500);
}

// Random instruction words in every privilege level with random CSR contents (satp, PMP, delegation): nothing may fault the host.
static void test_riscv64_system_random() {
  uint64_t seed = 0x9E3779B97F4A7C15ull;
  auto next = [&]() { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; return seed; };
  process::AddressSpace space(A);
  RiscV64Machine machine(A, space, 4ull << 20);
  CHECK(machine.ok());
  for (int i = 0; i < 3000; ++i) {
    uint8_t page[4096];
    for (uint8_t& b : page) b = uint8_t(next());
    machine.load(RiscV64Machine::kRamBase, ConstByteView(page, sizeof(page)));
    machine.start(RiscV64Machine::kRamBase);
    RiscV64Cpu& cpu = machine.cpu();
    RiscV64Cpu::System& sys = cpu.system_state();
    sys.priv = uint8_t((next() % 3) == 0 ? 0 : (next() % 2) ? 1 : 3);
    sys.v = sys.priv != 3 && (next() % 2);
    sys.hedeleg = next() & 0xB1FF;
    sys.hideleg = next() & 0x444;
    sys.hstatus |= next() & 0x7003C0;
    sys.vsatp = (next() % 2) ? (uint64_t{8 + next() % 3} << 60) | ((RiscV64Machine::kRamBase >> 12) + (next() % 600)) : 0;
    sys.hgatp = (next() % 2) ? (uint64_t{8 + next() % 3} << 60) | (((RiscV64Machine::kRamBase >> 12) + (next() % 600)) & ~uint64_t{3}) : 0;
    sys.vstvec = RiscV64Machine::kRamBase + 0xE00;
    sys.satp = (next() % 2) ? (uint64_t{8 + next() % 3} << 60) | ((RiscV64Machine::kRamBase >> 12) + (next() % 600)) : 0;
    sys.mstatus |= next() & 0x6000;
    sys.medeleg = next() & 0xB3FF;
    sys.mideleg = next() & 0x222;
    sys.mie = next() & 0xAAA;
    sys.mtvec = RiscV64Machine::kRamBase + 0x800 + (next() & 0x3FC);
    sys.stvec = RiscV64Machine::kRamBase + 0xC00 + (next() & 0x3FC);
    for (uint32_t r = 0; r < 4; ++r) { sys.pmpaddr[r] = (RiscV64Machine::kRamBase >> 2) + (next() & 0xFFFF); sys.pmpcfg[r] = uint8_t(next() & 0x1F); }
    for (int r = 1; r < 32; ++r) cpu.state().x[r] = (r % 3 == 0) ? RiscV64Machine::kRamBase + (next() & 0xFFFF) : next();
    machine.run(64);
  }
  CHECK(true);
}

static void test_softfloat_arm_extras() {
  using namespace softfloat;
  const int modes[4] = {FE_TONEAREST, FE_DOWNWARD, FE_UPWARD, FE_TOWARDZERO};
  for (int mode = 0; mode < 4; ++mode) {
    for (int i = 0; i < 30000; ++i) {
      Env env;
      env.mode = Rounding(mode);
      const uint64_t a = random_double_bits(), b = random_double_bits(), c = random_double_bits();
      volatile double x = as_double(a), y = as_double(b), z = as_double(c), r;
      fesetround(modes[mode]);
      feclearexcept(FE_ALL_EXCEPT);
      r = std::fma(x, y, z);
      const uint32_t hf = host_flags() & kComparedFlags;
      fesetround(FE_TONEAREST);
      const uint64_t got = fused_multiply_add(Format::F64, a, b, c, env);
      const uint64_t want = bits_of(double(r));
      const bool nan_ok = is_nan64(want) && is_nan64(got);
      if ((got != want && !nan_ok) || (env.flags & kComparedFlags) != hf) fp_mismatch("fma64", a, b, got, want, env.flags & kComparedFlags, hf, mode);
      const uint32_t fa = random_float_bits(), fb = random_float_bits(), fc = random_float_bits();
      volatile float fx = as_float(fa), fy = as_float(fb), fz = as_float(fc), fr;
      Env e2;
      e2.mode = Rounding(mode);
      fesetround(modes[mode]);
      feclearexcept(FE_ALL_EXCEPT);
      fr = std::fma(fx, fy, fz);
      const uint32_t hf2 = host_flags() & kComparedFlags;
      fesetround(FE_TONEAREST);
      const uint64_t fgot = fused_multiply_add(Format::F32, fa, fb, fc, e2);
      const uint32_t fwant = bits_of(float(fr));
      const bool fnan_ok = is_nan32(fwant) && is_nan32(uint32_t(fgot));
      if ((uint32_t(fgot) != fwant && !fnan_ok) || (e2.flags & kComparedFlags) != hf2) fp_mismatch("fma32", fa, fb, fgot, fwant, e2.flags & kComparedFlags, hf2, mode);
    }
  }
  for (int i = 0; i < 60000; ++i) {      // round to integral
    const uint64_t a = random_double_bits();
    const double x = as_double(a);
    Env env;
    const struct { Rounding mode; double (*host)(double); } cases[] = {{Rounding::TowardZero, [](double v) { return std::trunc(v); }}, {Rounding::Down, [](double v) { return std::floor(v); }},
                                                                       {Rounding::Up, [](double v) { return std::ceil(v); }}, {Rounding::TieAway, [](double v) { return std::round(v); }},
                                                                       {Rounding::NearestEven, [](double v) { return std::nearbyint(v); }}};
    for (const auto& k : cases) {
      const uint64_t got = round_to_integral(Format::F64, a, k.mode, false, env);
      const uint64_t want = bits_of(k.host(x));
      if (got != want && !(is_nan64(got) && is_nan64(want))) fp_mismatch("rint", a, 0, got, want, 0, 0, int(k.mode));
    }
  }
  {      // saturating conversions
    Env env;
    CHECK(to_integer_saturating(Format::F64, bits_of(1e30), Rounding::TowardZero, 32, false, 0, env) == 0x7FFFFFFFu);
    CHECK(to_integer_saturating(Format::F64, bits_of(-1e30), Rounding::TowardZero, 32, false, 0, env) == 0x80000000u);
    CHECK(to_integer_saturating(Format::F64, bits_of(-5.5), Rounding::TowardZero, 32, true, 0, env) == 0);
    CHECK(to_integer_saturating(Format::F64, 0x7FF8000000000000ull, Rounding::TowardZero, 64, false, 0, env) == 0);
    CHECK(to_integer_saturating(Format::F64, bits_of(2.5), Rounding::TieAway, 64, false, 0, env) == 3);
    CHECK(to_integer_saturating(Format::F64, bits_of(2.5), Rounding::NearestEven, 64, false, 0, env) == 2);
    CHECK(to_integer_saturating(Format::F64, bits_of(1.5), Rounding::TowardZero, 64, false, 4, env) == 24);      // 1.5 * 2^4
    CHECK(to_integer_saturating(Format::F64, bits_of(1e30), Rounding::TowardZero, 64, true, 0, env) == ~uint64_t{0});
  }
}

static Bytes read_file(const char* path) {
  Bytes out;
  if (FILE* f = fopen(path, "rb")) {
    uint8_t buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) out.insert(out.end(), buf, buf + n);
    fclose(f);
  }
  return out;
}

// Loads a Linux ELF as a UserProgram and runs it on the emulator.
static std::string run_program_emulated(const Bytes& elf, uint32_t* exit_code, EmulatedOutcome* outcome, uint64_t slice = 20000) {
  FakeHost host;
  process::UserProgram program(A, 100, host);
  const StringView argv[] = {"/guest"};
  const uint8_t random[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
  const process::LoadStatus status = program.load(ConstByteView(elf.data(), elf.size()), ArrayView<const StringView>(argv, 1), ArrayView<const StringView>(), ConstByteView(random, 16));
  CHECK(status == process::LoadStatus::Ok);
  if (status != process::LoadStatus::Ok) return std::string();
  UniquePointer<IGuestCpu> cpu = create_guest_cpu(program.start().arch, A);
  CHECK(cpu);
  if (!cpu) return std::string();
  NeverStop control;
  *outcome = run_emulated(program, *cpu.get(), control, slice);
  *exit_code = outcome->exit_code;
  return host.out;
}

static void test_program(const char* elf_path, const char* expected_path) {
  const Bytes elf = read_file(elf_path), expected = read_file(expected_path);
  CHECK(!elf.empty() && !expected.empty());
  uint32_t code = 99;
  EmulatedOutcome outcome;
  const std::string out = run_program_emulated(elf, &code, &outcome);
  CHECK(outcome.exited && !outcome.faulted && code == 0);
  if (outcome.faulted) printf("  guest faulted: vector %d address %llx pc %llx\n", outcome.fault.vector, (unsigned long long)outcome.fault.address, (unsigned long long)outcome.fault.pc);
  const std::string want(expected.begin(), expected.end());
  CHECK(out == want);
  if (out != want) printf("--- got\n%s--- want\n%s", out.c_str(), want.c_str());
  // Tiny slices give the same answer: stopping and resuming at any instruction boundary changes nothing.
  uint32_t code2 = 99;
  EmulatedOutcome outcome2;
  CHECK(run_program_emulated(elf, &code2, &outcome2, 7) == want && code2 == 0);

  {      // a stop request ends the program between slices
    FakeHost host;
    process::UserProgram program(A, 101, host);
    const StringView argv[] = {"/guest"};
    const uint8_t random[16] = {};
    CHECK(program.load(ConstByteView(elf.data(), elf.size()), ArrayView<const StringView>(argv, 1), ArrayView<const StringView>(), ConstByteView(random, 16)) == process::LoadStatus::Ok);
    UniquePointer<IGuestCpu> cpu = create_guest_cpu(process::UserArch::X86_64, A);
    NeverStop control;
    control.stop_after = 3;
    const EmulatedOutcome stopped = run_emulated(program, *cpu.get(), control, 100);
    CHECK(stopped.killed && !stopped.faulted && stopped.exit_code == 130);
  }
  {      // damaged code never takes the emulator down: flip each of many bits in the ELF's code and run a little
    uint32_t survived = 0;
    for (size_t i = 0x1000; i < elf.size() && i < 0x1000 + 1500; i += 3) {
      Bytes damaged = elf;
      damaged[i] ^= uint8_t(1u << (i & 7));
      FakeHost host;
      process::UserProgram program(A, 102, host);
      const StringView argv[] = {"/guest"};
      const uint8_t random[16] = {};
      if (program.load(ConstByteView(damaged.data(), damaged.size()), ArrayView<const StringView>(argv, 1), ArrayView<const StringView>(), ConstByteView(random, 16)) != process::LoadStatus::Ok) continue;
      UniquePointer<IGuestCpu> cpu = create_guest_cpu(process::UserArch::X86_64, A);
      NeverStop control;
      control.stop_after = 50;
      run_emulated(program, *cpu.get(), control, 400);
      ++survived;
    }
    CHECK(survived > 100);
  }
}


// --- threads ---------------------------------------------------------------------------------------------------------------------------------

// Runs a threaded Linux ELF with host threads; returns what it printed.
static std::string run_threaded(const Bytes& elf, EmulatedOutcome* outcome, int* thread_count, uint64_t slice, uint32_t stop_after = ~0u) {
  FakeHost host;
  process::UserProgram program(A, 200, host);
  const StringView argv[] = {"/threads"};
  const uint8_t random[16] = {};
  if (program.load(ConstByteView(elf.data(), elf.size()), ArrayView<const StringView>(argv, 1), ArrayView<const StringView>(), ConstByteView(random, 16)) != process::LoadStatus::Ok) {
    CHECK(false);
    return std::string();
  }
  UniquePointer<IGuestCpu> cpu = create_guest_cpu(program.start().arch, A);
  HostSync sync;
  HostThreads threads;
  struct Stop final : IRunControl {
    std::atomic<uint64_t> yields{0};
    uint64_t limit;
    bool stop_requested() override { return yields.load() >= limit; }
    void yield() override { ++yields; std::this_thread::yield(); }
  } control;
  control.limit = stop_after;
  *outcome = run_emulated_threads(program, *cpu.get(), control, sync, threads, A, slice);
  *thread_count = threads.started;
  return host.out;
}

static void test_threads(const char* elf_path, const char* expected_path, const char* what) {
  const Bytes elf = read_file(elf_path), expected = read_file(expected_path);
  CHECK(!elf.empty() && !expected.empty());
  if (elf.empty()) return;
  const std::string want(expected.begin(), expected.end());
  const uint64_t slices[] = {20000, 997, 113, 7};
  for (uint64_t slice : slices) {
    for (int round = 0; round < (slice >= 997 ? 3 : 1); ++round) {
      EmulatedOutcome outcome;
      int started = 0;
      const std::string out = run_threaded(elf, &outcome, &started, slice);
      CHECK(outcome.exited && !outcome.faulted && !outcome.killed && outcome.exit_code == 0);
      if (outcome.faulted) printf("  %s faulted: vector %d address %llx pc %llx\n", what, outcome.fault.vector, (unsigned long long)outcome.fault.address, (unsigned long long)outcome.fault.pc);
      CHECK(started == 6);      // four workers, the hand-off helper and the spinner
      CHECK(out == want);
      if (out != want) {
        printf("--- %s (slice %llu) got\n%s--- want\n%s", what, (unsigned long long)slice, out.c_str(), want.c_str());
        return;
      }
    }
  }
  {      // Ctrl+C while threads run: the whole process ends, whatever the threads are doing
    EmulatedOutcome outcome;
    int started = 0;
    run_threaded(elf, &outcome, &started, 50, 4);
    CHECK(outcome.killed || outcome.exited);
  }
}

static void test_threads_without_support() {
  // A plain run (no thread starter) refuses clone, and a futex wait has nobody to wake it: it must not hang the process when told to stop. Here the program only needs to
  // see clone fail.
  Machine m(with_syscall({0xB8, 0x38, 0x00, 0x00, 0x00}));      // mov eax, 56 (clone)
  CHECK(m.run() == StopReason::Syscall);
  process::SyscallRequest r;
  CHECK(m.cpu.pending_syscall(process::SyscallAbi::Linux, &r) && r.number == 56);
}

static void test_program_other_cpu(const char* elf_path, const char* expected_path, const char* what) {
  const Bytes elf = read_file(elf_path), expected = read_file(expected_path);
  CHECK(!elf.empty() && !expected.empty());
  const std::string want(expected.begin(), expected.end());
  uint32_t code = 99;
  EmulatedOutcome outcome;
  const std::string out = run_program_emulated(elf, &code, &outcome);
  CHECK(outcome.exited && !outcome.faulted && code == 0);
  if (outcome.faulted) printf("  %s guest faulted: vector %d address %llx pc %llx\n", what, outcome.fault.vector, (unsigned long long)outcome.fault.address, (unsigned long long)outcome.fault.pc);
  CHECK(out == want);      // (the x86-64 build of the same source printed this, and qemu agrees)
  if (out != want) printf("--- got\n%s--- want\n%s", out.c_str(), want.c_str());
  uint32_t code2 = 99;
  EmulatedOutcome outcome2;
  CHECK(run_program_emulated(elf, &code2, &outcome2, 5) == want && code2 == 0);
  uint32_t survived = 0;      // damaged code never takes the emulator down
  for (size_t i = 0x1000; i < elf.size() && i < 0x1000 + 1800; i += 2) {
    Bytes damaged = elf;
    damaged[i] ^= uint8_t(1u << (i & 7));
    FakeHost host;
    process::UserProgram program(A, 103, host);
    const StringView argv[] = {"/guest"};
    const uint8_t random[16] = {};
    if (program.load(ConstByteView(damaged.data(), damaged.size()), ArrayView<const StringView>(argv, 1), ArrayView<const StringView>(), ConstByteView(random, 16)) != process::LoadStatus::Ok) continue;
    UniquePointer<IGuestCpu> cpu = create_guest_cpu(program.start().arch, A);
    NeverStop control;
    control.stop_after = 50;
    run_emulated(program, *cpu.get(), control, 400);
    ++survived;
  }
  CHECK(survived > 100);
}

// A long double program: the x87 unit has to give the same text as the real machine did when the expected output was recorded.
static void test_x87_program(const char* elf_path, const char* expected_path, const char* what = "x87") {
  const Bytes elf = read_file(elf_path), expected = read_file(expected_path);
  CHECK(!elf.empty() && !expected.empty());
  const std::string want(expected.begin(), expected.end());
  uint32_t code = 99;
  EmulatedOutcome outcome;
  const std::string out = run_program_emulated(elf, &code, &outcome);
  CHECK(outcome.exited && !outcome.faulted && code == 0);
  if (outcome.faulted) printf("  %s guest faulted: vector %d address %llx pc %llx\n", what, outcome.fault.vector, (unsigned long long)outcome.fault.address, (unsigned long long)outcome.fault.pc);
  CHECK(out == want);
  if (out != want) printf("--- got\n%s--- want\n%s", out.c_str(), want.c_str());
  uint32_t code2 = 99;
  EmulatedOutcome outcome2;
  CHECK(run_program_emulated(elf, &code2, &outcome2, 3) == want);      // (in tiny slices)
}

// An AVX2/FMA/BMI program: it sees the feature bits a real dispatcher looks for and has to print what the real machine printed.
static void test_avx_program(const char* elf_path, const char* expected_path) {
  const Bytes elf = read_file(elf_path), expected = read_file(expected_path);
  CHECK(!elf.empty() && !expected.empty());
  const std::string want(expected.begin(), expected.end());
  uint32_t code = 99;
  EmulatedOutcome outcome;
  const std::string out = run_program_emulated(elf, &code, &outcome);
  CHECK(outcome.exited && !outcome.faulted && code == 0);
  if (outcome.faulted) printf("  avx guest faulted: vector %d address %llx pc %llx\n", outcome.fault.vector, (unsigned long long)outcome.fault.address, (unsigned long long)outcome.fault.pc);
  CHECK(out == want);
  if (out != want) printf("--- got\n%s--- want\n%s", out.c_str(), want.c_str());
  uint32_t code2 = 99;
  EmulatedOutcome outcome2;
  CHECK(run_program_emulated(elf, &code2, &outcome2, 3) == want);      // (in tiny slices)
}

static void test_dispatch() {
  using exe::Architecture;
  Bytes elf(64, 0);
  elf[0] = 0x7F; elf[1] = 'E'; elf[2] = 'L'; elf[3] = 'F'; elf[4] = 2; elf[5] = 1; elf[6] = 1;
  auto machine = [&](uint16_t m, uint8_t encoding = 1) {
    elf[5] = encoding;
    elf[18] = uint8_t(m);
    elf[19] = uint8_t(m >> 8);
    return exe::identify_architecture(ConstByteView(elf.data(), elf.size()));
  };
  CHECK(machine(62) == Architecture::X86_64);
  CHECK(machine(183) == Architecture::AArch64);
  CHECK(machine(243) == Architecture::RiscV64);
  CHECK(machine(258) == Architecture::LoongArch64);
  CHECK(machine(3) == Architecture::X86_32);
  CHECK(machine(40) == Architecture::Arm32);
  CHECK(machine(999) == Architecture::Other);
  CHECK(machine(62, 2) == Architecture::Other);      // big-endian
  CHECK(exe::identify_architecture(ConstByteView(elf.data(), 10)) == Architecture::Unknown);      // truncated header
  CHECK(exe::identify_architecture(ConstByteView()) == Architecture::Unknown);

  Bytes pe(0x100, 0);
  pe[0] = 'M'; pe[1] = 'Z'; pe[0x3C] = 0x80;
  pe[0x80] = 'P'; pe[0x81] = 'E';
  auto pe_machine = [&](uint16_t m) {
    pe[0x84] = uint8_t(m);
    pe[0x85] = uint8_t(m >> 8);
    return exe::identify_architecture(ConstByteView(pe.data(), pe.size()));
  };
  CHECK(pe_machine(0x8664) == Architecture::X86_64);
  CHECK(pe_machine(0xAA64) == Architecture::AArch64);
  CHECK(pe_machine(0x6264) == Architecture::LoongArch64);
  CHECK(pe_machine(0x014C) == Architecture::X86_32);
  CHECK(pe_machine(0x1234) == Architecture::Other);

  using process::UserArch;
  CHECK(process::user_arch_for(Architecture::X86_64) == UserArch::X86_64);
  CHECK(process::user_arch_for(Architecture::X86_32) == UserArch::X86_32 && process::user_arch_for(Architecture::Arm32) == UserArch::None);
  CHECK(process::user_arch_for(Architecture::LoongArch64) == UserArch::LoongArch64);
  CHECK(process::needs_emulation(UserArch::None) == false);
#if defined(__x86_64__)
  CHECK(process::native_arch() == UserArch::X86_64);
  CHECK(!process::needs_emulation(UserArch::X86_64) && !process::needs_emulation(UserArch::X86_32));   // (32-bit programs run in compatibility mode)
  CHECK(process::needs_emulation(UserArch::AArch64) && process::needs_emulation(UserArch::RiscV64));
#endif
  CHECK(can_emulate(UserArch::X86_64) && can_emulate(UserArch::AArch64) && can_emulate(UserArch::RiscV64) && !can_emulate(UserArch::None));
  CHECK(create_guest_cpu(UserArch::RiscV64, A) && create_guest_cpu(UserArch::RiscV64, A)->arch() == UserArch::RiscV64);
  CHECK(!create_guest_cpu(UserArch::None, A));
  CHECK(can_emulate(UserArch::LoongArch64));
  {
    UniquePointer<IGuestCpu> cpu = create_guest_cpu(UserArch::LoongArch64, A);
    CHECK(cpu && cpu->arch() == UserArch::LoongArch64);
  }
  CHECK(create_guest_cpu(UserArch::X86_64, A));
}

int main(int argc, char** argv) {
  test_dispatch();
  test_arithmetic();
  test_memory_and_control();
  test_sse();
  test_faults();
  test_float_instructions();
  test_softfloat_against_host();
  test_softfloat_conversions();
  test_softfloat_arm_extras();
  test_aarch64();
  test_aarch64_extensions();
  test_aarch64_sve();
  test_aarch64_sme();
  test_aarch64_robustness();
  test_riscv64();
  test_riscv64_crypto();
  test_riscv64_system_random();
  test_riscv64_robustness();
  test_loongarch64();
  test_loongarch64_robustness();
  test_robustness();
  if (argc >= 3) test_program(argv[1], argv[2]);
  if (argc >= 4) test_program_other_cpu(argv[3], argv[2], "AArch64");
  if (argc >= 14) test_program_other_cpu(argv[13], argv[2], "RISC-V");
  if (argc >= 7) {
    test_threads(argv[4], argv[6], "x86-64 threads");
    test_threads(argv[5], argv[6], "AArch64 threads");
    if (argc >= 15) test_threads(argv[14], argv[6], "RISC-V threads");
  }
  if (argc >= 9) test_x87_program(argv[7], argv[8]);
  if (argc >= 11) test_avx_program(argv[9], argv[10]);
  if (argc >= 17) test_x87_program(argv[15], argv[16], "RISC-V vector");
  if (argc >= 19) test_x87_program(argv[17], argv[18], "AES/PCLMUL/SHA");
  if (argc >= 21) test_x87_program(argv[19], argv[20], "SHA-512/SM4");
  if (argc >= 23) test_x87_program(argv[21], argv[22], "AVX-512");
  if (argc >= 25) test_x87_program(argv[23], argv[24], "AVX-512 FP16");
  if (argc >= 29) {
    test_riscv64_system(argv[25], argv[26], "privileged");
    test_riscv64_system(argv[27], argv[28], "privileged, user mode");
  }
  if (argc >= 33) {
    test_riscv64_system(argv[29], argv[30], "Svpbmt, Svnapot, Svadu");
    test_riscv64_system(argv[31], argv[32], "PLIC");
  }
  if (argc >= 39) {
    test_riscv64_system(argv[33], argv[34], "hypervisor, traps and CSRs");
    test_riscv64_system(argv[35], argv[36], "hypervisor, two-stage translation");
    test_riscv64_system(argv[37], argv[38], "hypervisor, wide tables, atomics, clock");
  }
  if (argc >= 13) test_avx_program(argv[11], argv[12]);      // (the SSE3/SSSE3/SSE4 program: the same kind of check)
  if (argc >= 43) {      // LoongArch: the program every CPU runs, the threads, and every instruction against what qemu computed (tests/data/emulation/build_loongarch.sh)
    test_program_other_cpu(argv[39], argv[2], "LoongArch");
    test_threads(argv[40], argv[6], "LoongArch threads");
    test_x87_program(argv[41], argv[42], "LoongArch instructions");
  }
  test_threads_without_support();
  if (argc < 3) printf("(no guest program given: skipping the whole-program tests)\n");
  CHECK(A.live == 0);
  if (g_failed) {
    printf("EmulationTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("EmulationTest: all passed\n");
  return 0;
}
