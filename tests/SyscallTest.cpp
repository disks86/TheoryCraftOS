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
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
#include "FileSystem/Ram/RamFileSystem.hpp"
#include "Media/CabinetService.hpp"
#include "Media/Zip.hpp"
#include "Process/Process.hpp"
#include "Process/HostArch.hpp"
#include "Process/Syscall.hpp"
#include "Process/WindowsSyscalls.hpp"
#include "Crypto/Ecc.hpp"

using namespace process;

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  void* allocate(uint64_t size) override { ++live; return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

static TestAllocator A;
typedef std::vector<uint8_t> Bytes;

// One mapped region [kBase, kBase + size); everything else faults.
constexpr uint64_t kBase = 0x10000;
struct FakeMemory final : IUserMemory {
  Bytes bytes = Bytes(0x2000, 0);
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
  void put(uint64_t a, const std::string& s) { for (size_t i = 0; i < s.size(); ++i) bytes[a - kBase + i] = uint8_t(s[i]); }
  void put64(uint64_t a, uint64_t v) { for (int i = 0; i < 8; ++i) bytes[a - kBase + i] = uint8_t(v >> (8 * i)); }
  uint64_t get64(uint64_t a) { uint64_t v = 0; for (int i = 0; i < 8; ++i) v |= uint64_t{bytes[a - kBase + i]} << (8 * i); return v; }
};

struct FakeHost final : IProcessHost {
  std::string out, err, input;
  uint64_t slept = 0, yields = 0, real = 1700000000ull * 1000000000ull + 5, mono = 42;
  bool write_console(uint32_t stream, ConstByteView d) override {
    std::string& s = stream == 2 ? err : out;
    for (uint8_t b : d) s.push_back(char(b));
    return true;
  }
  bool read_console(ByteView o, uint64_t* got) override {
    uint64_t n = input.size() < o.size() ? input.size() : o.size();
    for (uint64_t i = 0; i < n; ++i) o[i] = uint8_t(input[i]);
    input.erase(0, n);
    *got = n;
    return true;
  }
  uint64_t realtime_ns() override { return real; }
  uint64_t monotonic_ns() override { return mono; }
  void sleep_ns(uint64_t ns) override { slept += ns; }
  void yield() override { ++yields; }
  uint64_t rng = 0x9E3779B97F4A7C15ull;
  bool random_bytes(ByteView o) override { for (uint8_t& b : o) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; b = uint8_t(rng); } return true; }
};

static Bytes elf_header(uint16_t machine, uint8_t cls = 2, uint8_t data = 1, uint8_t osabi = 0, uint16_t type = 2) {
  Bytes b(64, 0);
  b[0] = 0x7F; b[1] = 'E'; b[2] = 'L'; b[3] = 'F'; b[4] = cls; b[5] = data; b[6] = 1; b[7] = osabi;
  b[16] = uint8_t(type); b[18] = uint8_t(machine); b[19] = uint8_t(machine >> 8); b[20] = 1;
  b[52] = 64; b[54] = 56; b[58] = 64;
  return b;
}

static Bytes pe_header(uint16_t machine, uint16_t characteristics, uint16_t subsystem) {
  Bytes b(0x400, 0);
  auto u16 = [&](size_t o, uint16_t v) { b[o] = uint8_t(v); b[o + 1] = uint8_t(v >> 8); };
  auto u32 = [&](size_t o, uint32_t v) { u16(o, uint16_t(v)); u16(o + 2, uint16_t(v >> 16)); };
  b[0] = 'M'; b[1] = 'Z'; u32(0x3C, 0x40);
  b[0x40] = 'P'; b[0x41] = 'E';
  u16(0x44, machine); u16(0x46, 1); u16(0x54, 240); u16(0x56, characteristics);
  const size_t o = 0x58;
  u16(o, 0x20B); u32(o + 16, 0x1000); u32(o + 20, 0x1000); b[o + 24 + 4] = 1; u32(o + 32, 0x1000); u32(o + 36, 0x200);
  u32(o + 56, 0x2000); u32(o + 60, 0x200); u16(o + 68, subsystem); u32(o + 108, 16);
  const size_t s = 0x148;
  b[s] = '.'; b[s + 1] = 't'; u32(s + 8, 0x100); u32(s + 12, 0x1000); u32(s + 16, 0x200); u32(s + 20, 0x200);
  u32(s + 36, 0x60000020u);
  return b;
}

// The same as a PE32 image (a 32-bit program): the optional header is 224 bytes, with a 32-bit image base after BaseOfData.
static Bytes pe32_header(uint16_t machine, uint16_t characteristics, uint16_t subsystem) {
  Bytes b(0x400, 0);
  auto u16 = [&](size_t o, uint16_t v) { b[o] = uint8_t(v); b[o + 1] = uint8_t(v >> 8); };
  auto u32 = [&](size_t o, uint32_t v) { u16(o, uint16_t(v)); u16(o + 2, uint16_t(v >> 16)); };
  b[0] = 'M'; b[1] = 'Z'; u32(0x3C, 0x40);
  b[0x40] = 'P'; b[0x41] = 'E';
  u16(0x44, machine); u16(0x46, 1); u16(0x54, 224); u16(0x56, characteristics);
  const size_t o = 0x58;
  u16(o, 0x10B); u32(o + 16, 0x1000); u32(o + 20, 0x1000); u32(o + 28, 0x400000); u32(o + 32, 0x1000); u32(o + 36, 0x200);
  u32(o + 56, 0x2000); u32(o + 60, 0x200); u16(o + 68, subsystem); u32(o + 92, 16);
  const size_t s = 0x138;
  b[s] = '.'; b[s + 1] = 't'; u32(s + 8, 0x100); u32(s + 12, 0x1000); u32(s + 16, 0x200); u32(s + 20, 0x200);
  u32(s + 36, 0x60000020u);
  return b;
}

static ProcessBinding binding_for(SyscallAbi abi, UserArch arch) {
  return ProcessBinding{abi, arch, syscall_interface(abi, arch)};
}

static SyscallRequest req(uint64_t n, uint64_t a0 = 0, uint64_t a1 = 0, uint64_t a2 = 0) {
  SyscallRequest r;
  r.number = n; r.args[0] = a0; r.args[1] = a1; r.args[2] = a2;
  return r;
}
static int64_t sres(uint64_t v) { return int64_t(v); }

static void test_selection() {
  CHECK(abi_for_executable(exe::ExecutableKind::Elf) == SyscallAbi::Linux);
  CHECK(abi_for_executable(exe::ExecutableKind::Pe) == SyscallAbi::Windows);
  CHECK(abi_for_executable(exe::ExecutableKind::None) == SyscallAbi::None);

  ProcessBinding b;
  Bytes e = elf_header(62);
  exe::ElfFile elf(A);
  CHECK(elf.parse(ConstByteView(e.data(), e.size())));
  CHECK(bind_executable(elf, &b) && b.abi == SyscallAbi::Linux && b.arch == UserArch::X86_64 && b.interface);

  Bytes arm = elf_header(183, 2, 1, 3, 3);       // GNU ABI, position independent
  CHECK(elf.parse(ConstByteView(arm.data(), arm.size())));
  CHECK(bind_executable(elf, &b) && b.arch == UserArch::AArch64);
  Bytes rv = elf_header(243);
  CHECK(elf.parse(ConstByteView(rv.data(), rv.size())));
  CHECK(bind_executable(elf, &b) && b.arch == UserArch::RiscV64);
  Bytes la = elf_header(258);
  CHECK(elf.parse(ConstByteView(la.data(), la.size())));
  CHECK(bind_executable(elf, &b) && b.abi == SyscallAbi::Linux && b.arch == UserArch::LoongArch64 && b.interface && b.interface->arch() == UserArch::LoongArch64);

  b = ProcessBinding{};
  Bytes bsd = elf_header(62, 2, 1, 9);           // FreeBSD
  CHECK(elf.parse(ConstByteView(bsd.data(), bsd.size())));
  CHECK(!bind_executable(elf, &b) && b.abi == SyscallAbi::None);
  Bytes ppc = elf_header(20, 1, 2);
  if (elf.parse(ConstByteView(ppc.data(), ppc.size()))) CHECK(!bind_executable(elf, &b));
  Bytes mips = elf_header(8);
  CHECK(elf.parse(ConstByteView(mips.data(), mips.size())));
  CHECK(!bind_executable(elf, &b));

  exe::PeFile pe(A);
  Bytes p = pe_header(0x8664, 0x0002, 3);
  CHECK(pe.parse(ConstByteView(p.data(), p.size())));
  CHECK(bind_executable(pe, &b) && b.abi == SyscallAbi::Windows && b.arch == UserArch::X86_64 && b.interface);
  Bytes dll = pe_header(0x8664, 0x2002, 3);
  CHECK(pe.parse(ConstByteView(dll.data(), dll.size())));
  b = ProcessBinding{};
  CHECK(!bind_executable(pe, &b));
  Bytes arm_pe = pe_header(0xAA64, 0x0002, 3);
  if (pe.parse(ConstByteView(arm_pe.data(), arm_pe.size()))) CHECK(!bind_executable(pe, &b));
  Bytes efi = pe_header(0x8664, 0x0002, 10);
  CHECK(pe.parse(ConstByteView(efi.data(), efi.size())));
  CHECK(!bind_executable(pe, &b));

  // A 32-bit Windows program (PE32 for i386) speaks the same services; the kinds do not mix (a PE32 image for x86-64, a PE32+ image for i386).
  Bytes p32 = pe32_header(0x014C, 0x0102, 3);
  CHECK(pe.parse(ConstByteView(p32.data(), p32.size())) && !pe.is_pe32_plus() && pe.image_base() == 0x400000);
  b = ProcessBinding{};
  CHECK(bind_executable(pe, &b) && b.abi == SyscallAbi::Windows && b.arch == UserArch::X86_32 && b.interface == syscall_interface(SyscallAbi::Windows, UserArch::X86_64));
  Bytes dll32 = pe32_header(0x014C, 0x2102, 3);
  CHECK(pe.parse(ConstByteView(dll32.data(), dll32.size())));
  b = ProcessBinding{};
  CHECK(!bind_executable(pe, &b));
  Bytes odd = pe32_header(0x8664, 0x0002, 3);
  if (pe.parse(ConstByteView(odd.data(), odd.size()))) CHECK(!bind_executable(pe, &b));
  Bytes odd_plus = pe_header(0x014C, 0x0002, 3);
  if (pe.parse(ConstByteView(odd_plus.data(), odd_plus.size()))) CHECK(!bind_executable(pe, &b));
  CHECK(syscall_interface(SyscallAbi::Linux, UserArch::X86_32) == nullptr);
  CHECK(runs_natively(UserArch::X86_32) == (native_arch() == UserArch::X86_64) && user_arch_for(exe::Architecture::X86_32) == UserArch::X86_32);

  CHECK(syscall_interface(SyscallAbi::Windows, UserArch::AArch64) == nullptr);
  CHECK(syscall_interface(SyscallAbi::None, UserArch::X86_64) == nullptr);
}

// INT 2E of a 32-bit Windows program: the number in EAX, the arguments (64 bits each) where EDX points; the services find the ones past the fourth
// where they look for a 64-bit program's stack arguments.
static void test_decode_32() {
  const uint64_t first[4] = {0xFFFFFFFFFFFFFFFFull, 0x1000, 3, 0x2000};
  SyscallRequest q;
  decode_x86_32_windows(7, 0x00123450, ArrayView<const uint64_t>(first, 4), &q);
  CHECK(q.number == 7 && q.args[0] == ~uint64_t{0} && q.args[1] == 0x1000 && q.args[2] == 3 && q.args[3] == 0x2000 && q.args[4] == 0);
  for (uint32_t i = 4; i < 12; ++i) CHECK(q.user_stack + kWindowsStackArgumentBase + (i - 4) * 8 == 0x00123450ull + i * 8);
  decode_x86_32_windows(0xFFFFFFFFu, 0xFFFFFFF0u, ArrayView<const uint64_t>(first, 4), &q);      // (nothing wraps at the top of 32 bits)
  CHECK(q.number == 0xFFFFFFFFu && q.user_stack + kWindowsStackArgumentBase == 0xFFFFFFF0ull + 32);
}

static void test_decode() {
  X86UserRegisters r;
  r.rax = 1; r.rdi = 10; r.rsi = 20; r.rdx = 30; r.r10 = 40; r.r8 = 50; r.r9 = 60; r.rcx = 999; r.rsp = 0x7000;
  SyscallRequest q;
  CHECK(decode_x86_64(SyscallAbi::Linux, r, &q));
  CHECK(q.number == 1 && q.args[0] == 10 && q.args[1] == 20 && q.args[2] == 30 && q.args[3] == 40 && q.args[4] == 50 && q.args[5] == 60);
  r.rax = 0xABCD00000001ull;
  CHECK(decode_x86_64(SyscallAbi::Windows, r, &q));
  CHECK(q.number == 1 && q.args[0] == 40 && q.args[1] == 30 && q.args[2] == 50 && q.args[3] == 60 && q.user_stack == 0x7000);
  CHECK(!decode_x86_64(SyscallAbi::None, r, &q));

  uint64_t x[32] = {};
  for (int i = 0; i < 32; ++i) x[i] = 100 + i;
  CHECK(decode_aarch64_linux(ArrayView<const uint64_t>(x, 31), &q) && q.number == 108 && q.args[0] == 100 && q.args[5] == 105);
  CHECK(decode_riscv64_linux(ArrayView<const uint64_t>(x, 32), &q) && q.number == 117 && q.args[0] == 110 && q.args[5] == 115);
  CHECK(decode_loongarch64_linux(ArrayView<const uint64_t>(x, 32), &q) && q.number == 111 && q.args[0] == 104 && q.args[5] == 109);
  CHECK(!decode_loongarch64_linux(ArrayView<const uint64_t>(x, 12), &q));
  CHECK(!decode_aarch64_linux(ArrayView<const uint64_t>(x, 8), &q));
  CHECK(!decode_riscv64_linux(ArrayView<const uint64_t>(x, 17), &q));
}

static void test_linux() {
  FakeMemory mem; FakeHost host;
  Process p(7, binding_for(SyscallAbi::Linux, UserArch::X86_64), mem, host);
  mem.put(kBase + 0x100, "hello");
  CHECK(p.syscall(req(1, 1, kBase + 0x100, 5)) == 5 && host.out == "hello");
  CHECK(p.syscall(req(1, 2, kBase + 0x100, 2)) == 2 && host.err == "he");
  CHECK(sres(p.syscall(req(1, 1, 0xDEAD0000, 4))) == -14);              // EFAULT
  CHECK(sres(p.syscall(req(1, 1, kBase + 0x1FFE, 8))) == 2);             // partial: the mapped part is written
  CHECK(sres(p.syscall(req(1, 1, ~uint64_t{0} - 1, 16))) == -14);        // wraps the address space
  CHECK(sres(p.syscall(req(1, 9, kBase, 1))) == -9);                     // EBADF
  CHECK(sres(p.syscall(req(1, 0, kBase, 1))) == -9);                     // stdin is not writable
  CHECK(p.syscall(req(1, 1, kBase, 0)) == 0);
  // a huge count is bounded by the mapping, not by memory
  host.out.clear();
  CHECK(sres(p.syscall(req(1, 1, kBase, 0xFFFFFFFFFFFFull))) == 0x2000 && host.out.size() == 0x2000);

  host.input = "abcdef";
  CHECK(p.syscall(req(0, 0, kBase + 0x200, 4)) == 4 && mem.bytes[0x200] == 'a' && mem.bytes[0x203] == 'd');
  CHECK(p.syscall(req(0, 0, kBase + 0x200, 100)) == 2);
  CHECK(p.syscall(req(0, 0, kBase + 0x200, 100)) == 0);                  // end of input
  host.input = "x";
  CHECK(sres(p.syscall(req(0, 0, 0xDEAD0000, 1))) == -14);
  CHECK(sres(p.syscall(req(0, 1, kBase, 1))) == -9);

  // writev: two vectors
  mem.put(kBase + 0x300, "ab"); mem.put(kBase + 0x310, "cde");
  mem.put64(kBase + 0x400, kBase + 0x300); mem.put64(kBase + 0x408, 2);
  mem.put64(kBase + 0x410, kBase + 0x310); mem.put64(kBase + 0x418, 3);
  host.out.clear();
  CHECK(p.syscall(req(20, 1, kBase + 0x400, 2)) == 5 && host.out == "abcde");
  CHECK(sres(p.syscall(req(20, 1, kBase + 0x400, 5000))) == -22);        // more than IOV_MAX
  CHECK(sres(p.syscall(req(20, 1, 0xDEAD0000, 1))) == -14);
  mem.put64(kBase + 0x408, ~uint64_t{0});                                // an absurd length
  CHECK(sres(p.syscall(req(20, 1, kBase + 0x400, 1))) == -22);           // the sum would exceed what one call may move
  mem.put64(kBase + 0x408, 2);

  CHECK(p.syscall(req(39)) == 7 && p.syscall(req(186)) == 7 && p.syscall(req(102)) == 0 && p.syscall(req(104)) == 0);
  CHECK(p.syscall(req(24)) == 0 && host.yields == 1);
  CHECK(sres(p.syscall(req(9999))) == -38);                              // ENOSYS
  CHECK(sres(p.syscall(req(0xFFFFFFFFFFFFFFFFull))) == -38);

  // uname
  CHECK(p.syscall(req(63, kBase + 0x500)) == 0);
  CHECK(std::string((const char*)&mem.bytes[0x500]) == "Linux" && std::string((const char*)&mem.bytes[0x500 + 65 * 4]) == "x86_64");
  CHECK(sres(p.syscall(req(63, 0x10))) == -14);

  // clock_gettime
  CHECK(p.syscall(req(228, 0, kBase + 0x600)) == 0 && mem.get64(kBase + 0x600) == 1700000000 && mem.get64(kBase + 0x608) == 5);
  CHECK(p.syscall(req(228, 1, kBase + 0x600)) == 0 && mem.get64(kBase + 0x600) == 0 && mem.get64(kBase + 0x608) == 42);
  CHECK(sres(p.syscall(req(228, 77, kBase + 0x600))) == -22);
  CHECK(sres(p.syscall(req(228, 0, 0))) == -14);

  // nanosleep
  mem.put64(kBase + 0x700, 2); mem.put64(kBase + 0x708, 500);
  CHECK(p.syscall(req(35, kBase + 0x700, 0)) == 0 && host.slept == 2000000500ull);
  mem.put64(kBase + 0x708, 1000000000ull);
  CHECK(sres(p.syscall(req(35, kBase + 0x700, 0))) == -22);
  mem.put64(kBase + 0x700, ~uint64_t{0});
  mem.put64(kBase + 0x708, 0);
  CHECK(sres(p.syscall(req(35, kBase + 0x700, 0))) == -22);              // negative seconds
  mem.put64(kBase + 0x700, 0x7FFFFFFFFFFFFFFFull);
  CHECK(p.syscall(req(35, kBase + 0x700, 0)) == 0);                       // clamps instead of wrapping

  // time (x86-64 201): the seconds, also stored where asked
  CHECK(p.syscall(req(201, 0)) == 1700000000);
  mem.put64(kBase + 0x710, 0);
  CHECK(p.syscall(req(201, kBase + 0x710)) == 1700000000 && mem.get64(kBase + 0x710) == 1700000000);
  CHECK(sres(p.syscall(req(201, 8))) == -14);
  // clock_nanosleep (glibc's nanosleep): relative, and until a time of the clock (TIMER_ABSTIME; the monotonic clock reads 42 ns here)
  host.slept = 0;
  mem.put64(kBase + 0x700, 0); mem.put64(kBase + 0x708, 300);
  CHECK(p.syscall(req(230, 1, 0, kBase + 0x700)) == 0 && host.slept == 300);
  host.slept = 0;
  mem.put64(kBase + 0x708, 1042);
  CHECK(p.syscall(req(230, 1, 1, kBase + 0x700)) == 0 && host.slept == 1000);
  host.slept = 0;
  mem.put64(kBase + 0x708, 40);
  CHECK(p.syscall(req(230, 1, 1, kBase + 0x700)) == 0 && host.slept == 0);      // already past: no sleep
  CHECK(sres(p.syscall(req(230, 77, 0, kBase + 0x700))) == -22);               // no such clock
  CHECK(sres(p.syscall(req(230, 1, 2, kBase + 0x700))) == -22);                // unknown flag
  CHECK(sres(p.syscall(req(230, 1, 0, 0))) == -14);
  mem.put64(kBase + 0x708, 1000000000ull);
  CHECK(sres(p.syscall(req(230, 0, 0, kBase + 0x700))) == -22);

  // close
  CHECK(p.syscall(req(3, 1)) == 0);
  CHECK(sres(p.syscall(req(1, 1, kBase + 0x100, 5))) == -9);
  CHECK(sres(p.syscall(req(3, 1))) == -9);
  CHECK(sres(p.syscall(req(3, 99))) == -9);

  CHECK(!p.exited());
  p.syscall(req(231, 0x1FF));
  CHECK(p.exited() && p.exit_code() == 0xFF);
  CHECK(sres(p.syscall(req(39))) == -38);                                 // nothing runs after exit
}

static void test_linux_generic_table() {
  FakeMemory mem; FakeHost host;
  Process p(3, binding_for(SyscallAbi::Linux, UserArch::AArch64), mem, host);
  mem.put(kBase, "hi");
  CHECK(p.syscall(req(64, 1, kBase, 2)) == 2 && host.out == "hi");        // write is 64 here, 1 on x86-64
  CHECK(sres(p.syscall(req(1, 1, kBase, 2))) == -22 && host.out == "hi");   // x86-64's number is another call here (io_destroy: no such context)
  CHECK(sres(p.syscall(req(244, 1, kBase, 2))) == -38);                   // and a number that is no call at all
  CHECK(p.syscall(req(172)) == 3);
  CHECK(p.syscall(req(160, kBase + 0x100)) == 0 && std::string((const char*)&mem.bytes[0x100 + 65 * 4]) == "aarch64");
  CHECK(p.syscall(req(113, 0, kBase + 0x200)) == 0 && mem.get64(kBase + 0x200) == 1700000000);
  p.syscall(req(94, 3));
  CHECK(p.exited() && p.exit_code() == 3);

  FakeMemory mem2; FakeHost host2;
  Process r(4, binding_for(SyscallAbi::Linux, UserArch::RiscV64), mem2, host2);
  CHECK(r.syscall(req(172)) == 4);
  CHECK(std::string("riscv64").size() == 7 && r.syscall(req(160, kBase)) == 0 && std::string((const char*)&mem2.bytes[65 * 4]) == "riscv64");
}

static const uint32_t kNtSuccess = 0, kNtInvalidParameter = 0xC000000Du, kNtInvalidHandle = 0xC0000008u, kNtAccessViolation = 0xC0000005u, kNtEof = 0xC0000011u, kNtDenied = 0xC0000022u,
                      kNtNoService = 0xC000001Cu, kNtNotImpl = 0xC0000002u;
constexpr uint64_t kStack = kBase + 0x1000;

static SyscallRequest nt(WindowsSyscallNumber n, uint64_t a0 = 0, uint64_t a1 = 0, uint64_t a2 = 0, uint64_t a3 = 0) {
  SyscallRequest r;
  r.number = uint64_t(n); r.args[0] = a0; r.args[1] = a1; r.args[2] = a2; r.args[3] = a3; r.user_stack = kStack;
  return r;
}
static uint32_t st(uint64_t v) { return uint32_t(v); }

// Sets the five stack arguments of NtWriteFile/NtReadFile: IoStatusBlock, Buffer, Length, ByteOffset, Key.
static void stack_args(FakeMemory& mem, uint64_t io, uint64_t buffer, uint64_t length) {
  mem.put64(kStack + 0x28, io); mem.put64(kStack + 0x30, buffer); mem.put64(kStack + 0x38, length);
  mem.put64(kStack + 0x40, 0); mem.put64(kStack + 0x48, 0);
}

static void test_windows() {
  FakeMemory mem; FakeHost host;
  Process p(9, binding_for(SyscallAbi::Windows, UserArch::X86_64), mem, host);
  mem.put(kBase + 0x100, "hello");
  stack_args(mem, kBase + 0x200, kBase + 0x100, 5);
  CHECK(st(p.syscall(nt(WindowsSyscallNumber::NtWriteFile, 8))) == kNtSuccess && host.out == "hello");      // handle 8 = slot 1 = stdout
  CHECK(mem.get64(kBase + 0x200) == 0 && mem.get64(kBase + 0x208) == 5);
  CHECK(st(p.syscall(nt(WindowsSyscallNumber::NtWriteFile, 12))) == kNtSuccess && host.err == "hello");
  CHECK(st(p.syscall(nt(WindowsSyscallNumber::NtWriteFile, 4))) == kNtDenied);
  CHECK(st(p.syscall(nt(WindowsSyscallNumber::NtWriteFile, 1))) == kNtInvalidHandle);            // not a handle value
  CHECK(st(p.syscall(nt(WindowsSyscallNumber::NtWriteFile, 0))) == kNtInvalidHandle);
  CHECK(st(p.syscall(nt(WindowsSyscallNumber::NtWriteFile, 4000))) == kNtInvalidHandle);
  CHECK(st(p.syscall(nt(WindowsSyscallNumber::NtWriteFile, 20))) == kNtInvalidHandle);           // closed slot
  stack_args(mem, kBase + 0x200, 0xDEAD0000, 5);
  CHECK(st(p.syscall(nt(WindowsSyscallNumber::NtWriteFile, 8))) == kNtAccessViolation);
  stack_args(mem, 0, kBase + 0x100, 5);
  CHECK(st(p.syscall(nt(WindowsSyscallNumber::NtWriteFile, 8))) == kNtAccessViolation);          // no IoStatusBlock
  stack_args(mem, kBase + 0x200, kBase + 0x100, 0x1FFFFFFFFull);                                 // upper half of Length is ignored: 0x1FFFFFFFF -> 4 GiB-1
  host.out.clear();
  CHECK(st(p.syscall(nt(WindowsSyscallNumber::NtWriteFile, 8))) == kNtSuccess && host.out.size() == 0x1F00);   // bounded by the mapping
  // an APC routine is queued for the calling thread when the call is over (a program without thread records has none to queue it for: the write is still done)
  stack_args(mem, kBase + 0x200, kBase + 0x100, 5);
  CHECK(st(p.syscall(nt(WindowsSyscallNumber::NtWriteFile, 8, 0, 0x1234))) == kNtSuccess);
  // the stack itself unreadable
  SyscallRequest bad = nt(WindowsSyscallNumber::NtWriteFile, 8);
  bad.user_stack = 0xDEAD0000;
  CHECK(st(p.syscall(bad)) == kNtAccessViolation);
  bad.user_stack = ~uint64_t{0} - 4;
  CHECK(st(p.syscall(bad)) == kNtAccessViolation);

  host.input = "xyz";
  stack_args(mem, kBase + 0x200, kBase + 0x300, 8);
  CHECK(st(p.syscall(nt(WindowsSyscallNumber::NtReadFile, 4))) == kNtSuccess && mem.get64(kBase + 0x208) == 3 && mem.bytes[0x300] == 'x');
  CHECK(st(p.syscall(nt(WindowsSyscallNumber::NtReadFile, 4))) == kNtEof && mem.get64(kBase + 0x208) == 0);
  CHECK(st(p.syscall(nt(WindowsSyscallNumber::NtReadFile, 8))) == kNtDenied);

  CHECK(st(p.syscall(nt(WindowsSyscallNumber::NtClose, 8))) == kNtSuccess);
  CHECK(st(p.syscall(nt(WindowsSyscallNumber::NtClose, 8))) == kNtInvalidHandle);
  CHECK(st(p.syscall(nt(WindowsSyscallNumber::NtClose, 6))) == kNtInvalidHandle);
  CHECK(st(p.syscall(nt(WindowsSyscallNumber::NtYieldExecution))) == kNtSuccess && host.yields == 1);

  CHECK(st(p.syscall(nt(WindowsSyscallNumber::NtQuerySystemTime, kBase + 0x400))) == kNtSuccess);
  CHECK(mem.get64(kBase + 0x400) == (1700000000ull + 11644473600ull) * 10000000ull);
  CHECK(st(p.syscall(nt(WindowsSyscallNumber::NtQuerySystemTime, 0))) == kNtAccessViolation);

  mem.put64(kBase + 0x500, uint64_t(-int64_t(30000000)));        // 3 s relative
  CHECK(st(p.syscall(nt(WindowsSyscallNumber::NtDelayExecution, 0, kBase + 0x500))) == kNtSuccess && host.slept == 3000000000ull);
  mem.put64(kBase + 0x500, 0x8000000000000000ull);                // the most negative value must not overflow
  CHECK(st(p.syscall(nt(WindowsSyscallNumber::NtDelayExecution, 0, kBase + 0x500))) == kNtSuccess);
  CHECK(st(p.syscall(nt(WindowsSyscallNumber::NtDelayExecution, 0, 0))) == kNtAccessViolation);

  CHECK(st(p.syscall(nt(static_cast<WindowsSyscallNumber>(kWindowsServiceCount)))) == kNtNoService);      // the first number past the list
  CHECK(st(p.syscall(nt(static_cast<WindowsSyscallNumber>(static_cast<uint32_t>(WindowsSyscallNumber::NtTcosToken))))) == kNtNotImpl);      // a service without code here (NtTcosToken, whose code is in the kernel)
  CHECK(st(p.syscall(nt(static_cast<WindowsSyscallNumber>(kWin32kServiceBase)))) == kNtNotImpl);          // win32k's first and last service
  CHECK(st(p.syscall(nt(static_cast<WindowsSyscallNumber>(kWin32kServiceEnd - 1)))) == kNtNotImpl);
  CHECK(st(p.syscall(nt(static_cast<WindowsSyscallNumber>(kWin32kServiceBase - 1)))) == kNtNoService);     // the gap between the two tables
  CHECK(st(p.syscall(nt(static_cast<WindowsSyscallNumber>(kWin32kServiceEnd)))) == kNtNoService);
  CHECK(st(p.syscall(nt(WindowsSyscallNumber::NtCreateEnclave))) == kNtNotImpl);                            // a service without code
  SyscallRequest wide = nt(WindowsSyscallNumber::NtYieldExecution);
  wide.number |= 0x100000000ull;                                 // decoders mask this; a raw caller gets "no such service"
  CHECK(st(p.syscall(wide)) == kNtNoService);
  CHECK(st(p.syscall(nt(WindowsSyscallNumber::NtTerminateProcess, 77, 1))) == kNtInvalidHandle && !p.exited());
  CHECK(st(p.syscall(nt(WindowsSyscallNumber::NtTerminateProcess, ~uint64_t{0}, 0xC000013A))) == kNtSuccess);
  CHECK(p.exited() && p.exit_code() == 0xC000013Au);
  CHECK(st(p.syscall(nt(WindowsSyscallNumber::NtYieldExecution))) == kNtNoService);
}

// A Linux program cannot reach NT services and a PE program cannot reach Linux ones: the same number means different things.
// NtTcosCrypto: known answers of the primitives bcrypt.dll is made of, then bad pointers and lengths.
static std::string hex_of(const FakeMemory& m, uint64_t at, size_t n) {
  std::string r;
  for (size_t i = 0; i < n; ++i) { char b[3]; snprintf(b, sizeof b, "%02x", m.bytes[at - kBase + i]); r += b; }
  return r;
}
static void test_crypto() {
  FakeMemory mem; FakeHost host;
  Process p(11, binding_for(SyscallAbi::Windows, UserArch::X86_64), mem, host);
  filesystem::RamFileSystem fs(A);
  p.files().attach(A, fs, StringView("/Windows"));
  auto run = [&](std::initializer_list<uint64_t> words) {
    uint64_t at = kBase;
    for (uint64_t w : words) { mem.put64(at, w); at += 8; }
    for (; at < kBase + 14 * 8; at += 8) mem.put64(at, 0);
    return st(p.syscall(nt(WindowsSyscallNumber::NtTcosCrypto, kBase)));
  };
  const uint64_t D = kBase + 0x200, K = kBase + 0x400, O = kBase + 0x800, X = kBase + 0xA00, Y = kBase + 0xC00;
  mem.put(D, "abc");
  CHECK(run({1, 2, 0, D, 3, 0, 0, O}) == 0);      // SHA-256
  CHECK(hex_of(mem, O, 32) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  CHECK(run({1, 6, 0, D, 3, 0, 0, O}) == 0 && hex_of(mem, O, 16) == "a448017aaf21d8525fc10ae87aa6729d");      // MD4
  for (int i = 0; i < 20; ++i) mem.bytes[K - kBase + i] = 0x0b;
  mem.put(D, "Hi There");
  CHECK(run({1, 2, 1, D, 8, K, 20, O}) == 0);      // HMAC-SHA-256, RFC 4231 case 1
  CHECK(hex_of(mem, O, 32) == "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
  mem.put(K, "password"); mem.put(D, "salt");
  CHECK(run({2, 1, K, 8, D, 4, 2, O, 20}) == 0 && hex_of(mem, O, 20) == "ea6c014dc72d6f8ccd1ed92ace1d41f0d8de8957");      // PBKDF2-HMAC-SHA-1, RFC 6070
  CHECK(run({2, 1, K, 8, D, 4, 0, O, 20}) == kNtInvalidParameter);      // no iterations
  // HKDF-SHA-256, RFC 5869 case 1
  for (int i = 0; i < 22; ++i) mem.bytes[K - kBase + i] = 0x0b;
  for (int i = 0; i < 13; ++i) mem.bytes[D - kBase + i] = uint8_t(i);
  for (int i = 0; i < 10; ++i) mem.bytes[X - kBase + i] = uint8_t(0xF0 + i);
  CHECK(run({3, 2, 0, K, 22, D, 13, X, 10, 42, O}) == 0);
  CHECK(hex_of(mem, O, 42) == "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865");
  // AES-128 (FIPS 197): ECB; CBC and CFB round trips, the chaining value comes back
  for (int i = 0; i < 16; ++i) { mem.bytes[K - kBase + i] = uint8_t(i); mem.bytes[D - kBase + i] = uint8_t(i * 0x11); }
  CHECK(run({4, 0, 1, K, 16, 0, D, O, 16}) == 0 && hex_of(mem, O, 16) == "69c4e0d86a7b0430d8cdb78070b4c55a");
  CHECK(run({4, 0, 0, K, 16, 0, O, X, 16}) == 0 && hex_of(mem, X, 16) == hex_of(mem, D, 16));
  for (uint32_t mode = 1; mode <= 3; ++mode) {
    const uint32_t n = mode == 1 ? 32 : 37;
    for (int i = 0; i < 16; ++i) mem.bytes[Y - kBase + i] = uint8_t(0xA0 + i);      // IV
    for (uint32_t i = 0; i < n; ++i) mem.bytes[D - kBase + i] = uint8_t(i * 7 + 1);
    CHECK(run({4, mode, 1, K, 16, Y, D, O, n}) == 0);
    const std::string iv_after = hex_of(mem, Y, 16);
    CHECK(mode == 3 || iv_after == hex_of(mem, O + n - 16, 16));      // (the last block of ciphertext)
    CHECK(hex_of(mem, O, n) != hex_of(mem, D, n));
    for (int i = 0; i < 16; ++i) mem.bytes[Y - kBase + i] = uint8_t(0xA0 + i);
    CHECK(run({4, mode, 0, K, 16, Y, O, X, n}) == 0 && hex_of(mem, X, n) == hex_of(mem, D, n) && hex_of(mem, Y, 16) == iv_after);
  }
  CHECK(run({4, 1, 1, K, 16, Y, D, O, 17}) == kNtInvalidParameter);      // CBC wants whole blocks
  CHECK(run({4, 1, 1, K, 15, Y, D, O, 16}) == kNtInvalidParameter);      // not an AES key
  CHECK(run({4, 9, 1, K, 16, Y, D, O, 16}) == kNtInvalidParameter);
  // DES and triple DES (operation 9) against OpenSSL: SP 800-67's three keys and plaintext, the two-key form (K1 K2 K1) and single DES, in
  // ECB, CBC, CFB-64 and CFB-8; every one decrypts back, and the chaining value that comes back continues the stream.
  {
    struct DesCase {
      uint32_t key_size, mode;
      const char* cipher;
      uint32_t kind = 0, bits = 0;      // (word 9: 0 the DES family, 1 DESX, 2 RC2; word 10: RC2's effective key length)
    };
    static const DesCase cases[] = {
        {24, 0, "a826fd8ce53b855fcce21c8112256fe668d5c05dd9b6b900"}, {24, 1, "ad7ff467a5ff0161ac76c53ab6e7df516eb0807b06690f67"},
        {24, 2, "5bf2add57f9a3729f7e99fdba0c72760d6924986c5d7651e"}, {24, 3, "5b556cd531a0f85dcd8f49ba6fbf67c9972d51e0106dfa22"},
        {16, 0, "c44862f70cf2fbdc9077d0909fa91b884cabd61fc58e0cbb"}, {16, 1, "972d1736cd05d61ec72cdd0dcdd4300cad64e578b0d447e4"},
        {8, 0, "a28e91724c4bba31167e47ec24f71d632c1a917234425365"},  {8, 1, "dbe02f6073edb718bd011d6a6a2ac0f651b288ae1cfc8025"},
        {8, 2, "084565691182fe2d005c3d74230455dc365b47589d60bbaa"},  {8, 3, "08e0d51f1445c0f061ffbbaf1974705907bee89369c26df3"},
        // DESX (OpenSSL's desx-cbc), and RC2 with a 128-bit key (effective 128), a 40-bit and a 64-bit key (effective as long)
        {24, 1, "5d8ca310632e279a8c5d82b0010fa087784b8a327c6ae74d", 1}, {24, 0, nullptr, 1}, {24, 2, nullptr, 1}, {24, 3, nullptr, 1},
        {16, 0, "428e4f82ef4f85e83b1eaf84998224f3b360c3836da727ad", 2, 128}, {16, 1, "ea733e261727ced2786f883b8613e76280b306ea1371a6d3", 2, 128},
        {16, 2, "382dace23807ced728be4220e34098a2a52fcb2ef2fab776", 2, 128}, {16, 3, nullptr, 2, 128},
        {5, 1, "78c1b543810255222067af7a5c03d131d825198f3b6d02d3", 2, 40},   {8, 1, "82ad1f77ee936f752305c2009b6a17a7b74a25e5fcbb8b21", 2, 64}};
    static const uint8_t key[24] = {0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef, 0x01,
                                    0x45, 0x67, 0x89, 0xab, 0xcd, 0xef, 0x01, 0x23};
    static const uint8_t iv[8] = {0xf0, 0xe1, 0xd2, 0xc3, 0xb4, 0xa5, 0x96, 0x87};
    const char* plain = "The qufck brown fox jump";
    for (const DesCase& c : cases) {
      for (int i = 0; i < 24; ++i) mem.bytes[K - kBase + i] = key[i];
      for (int i = 0; i < 8; ++i) mem.bytes[Y - kBase + i] = iv[i];
      mem.put(D, plain);
      CHECK(run({9, c.mode, 1, K, c.key_size, c.mode ? Y : 0, D, O, 24, c.kind, c.bits}) == 0);
      CHECK(c.cipher ? hex_of(mem, O, 24) == c.cipher : hex_of(mem, O, 24) != hex_of(mem, D, 24));
      const std::string sealed = hex_of(mem, O, 24);
      if (c.mode == 1 || c.mode == 2) CHECK(hex_of(mem, Y, 8) == hex_of(mem, O + 16, 8));      // (the last block of ciphertext)
      if (c.mode == 3) CHECK(hex_of(mem, Y, 8) == hex_of(mem, O + 16, 8));      // (the last eight bytes of it)
      for (int i = 0; i < 8; ++i) mem.bytes[Y - kBase + i] = iv[i];
      CHECK(run({9, c.mode, 0, K, c.key_size, c.mode ? Y : 0, O, X, 24, c.kind, c.bits}) == 0 && hex_of(mem, X, 24) == hex_of(mem, D, 24));
      // in two calls, the chaining value carried between them
      if (c.mode) {
        for (int i = 0; i < 8; ++i) mem.bytes[Y - kBase + i] = iv[i];
        CHECK(run({9, c.mode, 1, K, c.key_size, Y, D, X, 16, c.kind, c.bits}) == 0 && run({9, c.mode, 1, K, c.key_size, Y, D + 16, X + 16, 8, c.kind, c.bits}) == 0);
        CHECK(hex_of(mem, X, 24) == sealed);
      }
    }
    // CFB-64 takes a last partial block: 21 bytes are OpenSSL's first 21
    for (int i = 0; i < 8; ++i) mem.bytes[Y - kBase + i] = iv[i];
    CHECK(run({9, 2, 1, K, 24, Y, D, O, 21}) == 0 && hex_of(mem, O, 21) == "5bf2add57f9a3729f7e99fdba0c72760d6924986c5");
    for (int i = 0; i < 8; ++i) mem.bytes[Y - kBase + i] = iv[i];
    CHECK(run({9, 2, 0, K, 24, Y, O, X, 21}) == 0 && hex_of(mem, X, 21) == hex_of(mem, D, 21));
    CHECK(run({9, 0, 1, K, 24, 0, D, O, 12}) == kNtInvalidParameter);      // ECB and CBC want whole blocks
    CHECK(run({9, 1, 1, K, 24, Y, D, O, 20}) == kNtInvalidParameter);
    CHECK(run({9, 1, 1, K, 20, Y, D, O, 16}) == kNtInvalidParameter);      // a key of 8, 16 or 24 bytes
    CHECK(run({9, 1, 1, K, 0, Y, D, O, 16}) == kNtInvalidParameter);
    CHECK(run({9, 1, 1, K, 24, 0, D, O, 16}) == kNtInvalidParameter);      // a chaining mode needs its IV
    CHECK(run({9, 4, 1, K, 24, Y, D, O, 16}) == kNtInvalidParameter);
    CHECK(run({9, 1, 1, K, 24, 0x10, D, O, 16}) == kNtAccessViolation);
    CHECK(run({9, 1, 1, K, 16, Y, D, O, 16, 1}) == kNtInvalidParameter);           // DESX wants 24 bytes
    CHECK(run({9, 1, 1, K, 16, Y, D, O, 16, 2, 0}) == kNtInvalidParameter);        // RC2: an effective length of 1 to 1024 bits
    CHECK(run({9, 1, 1, K, 16, Y, D, O, 16, 2, 1025}) == kNtInvalidParameter);
    CHECK(run({9, 1, 1, K, 0, Y, D, O, 16, 2, 64}) == kNtInvalidParameter);        // and a key of 1 to 128 bytes
    CHECK(run({9, 1, 1, K, 129, Y, D, O, 16, 2, 64}) == kNtInvalidParameter);
    CHECK(run({9, 1, 1, K, 16, Y, D, O, 16, 3}) == kNtInvalidParameter);           // no fourth cipher
  }
  // AES-GCM: round trip, a flipped tag or data byte is refused, and nothing is released
  for (int i = 0; i < 12; ++i) mem.bytes[Y - kBase + i] = uint8_t(i);
  mem.put(D, "authenticated message");
  const uint64_t AAD = kBase + 0x600, TAG = kBase + 0x700;
  mem.put(AAD, "header");
  CHECK(run({5, 1, K, 16, Y, 12, AAD, 6, D, 21, O, TAG}) == 0);
  CHECK(hex_of(mem, O, 21) != hex_of(mem, D, 21));
  CHECK(run({5, 0, K, 16, Y, 12, AAD, 6, O, 21, X, TAG}) == 0 && hex_of(mem, X, 21) == hex_of(mem, D, 21));
  mem.bytes[TAG - kBase] ^= 1;
  CHECK(run({5, 0, K, 16, Y, 12, AAD, 6, O, 21, X, TAG}) == 0xC000A002u);
  mem.bytes[TAG - kBase] ^= 1; mem.bytes[O - kBase + 3] ^= 0x80;
  CHECK(run({5, 0, K, 16, Y, 12, AAD, 6, O, 21, X, TAG}) == 0xC000A002u);
  CHECK(run({5, 1, K, 16, Y, 8, AAD, 6, D, 21, O, TAG}) == 0xC00000BBu);      // only 12 byte nonces
  // MD2 (hash 7), HMAC-MD2 and HMAC-MD4 (an independent MD2 and OpenSSL's HMAC-MD4; a key longer than the block is hashed first), and AES-CMAC
  // (hash 8) with a 128-bit (RFC 4493) and a 256-bit key (OpenSSL)
  mem.put(D, "abc");
  CHECK(run({1, 7, 0, D, 3, 0, 0, O}) == 0 && hex_of(mem, O, 16) == "da853b0d3f88d99b30283a69e6ded6bb");
  mem.put(D, "The quick brown fox jumps over the lazy dog");
  mem.put(K, "key");
  CHECK(run({1, 7, 1, D, 43, K, 3, O}) == 0 && hex_of(mem, O, 16) == "13758b9534bfb38d850457814613b0c1");
  CHECK(run({1, 6, 1, D, 43, K, 3, O}) == 0 && hex_of(mem, O, 16) == "8d3366c440a9c65124ab0b5f4ca27338");
  for (int i = 0; i < 100; ++i) mem.bytes[X - kBase + i] = uint8_t(i);
  CHECK(run({1, 7, 1, D, 43, X, 100, O}) == 0 && hex_of(mem, O, 16) == "fda42240138e353a2a95f8631ca7a7d8");
  CHECK(run({1, 6, 1, D, 43, X, 100, O}) == 0 && hex_of(mem, O, 16) == "bbf22deaef8ad708e4c143f86811008d");
  {
    static const uint8_t cmac_key[16] = {0x2b, 0x7e, 0x15, 0x16, 0x28, 0xae, 0xd2, 0xa6, 0xab, 0xf7, 0x15, 0x88, 0x09, 0xcf, 0x4f, 0x3c};
    static const uint8_t cmac_msg[16] = {0x6b, 0xc1, 0xbe, 0xe2, 0x2e, 0x40, 0x9f, 0x96, 0xe9, 0x3d, 0x7e, 0x11, 0x73, 0x93, 0x17, 0x2a};
    for (int i = 0; i < 16; ++i) { mem.bytes[K - kBase + i] = cmac_key[i]; mem.bytes[D - kBase + i] = cmac_msg[i]; }
    CHECK(run({1, 8, 0, D, 16, K, 16, O}) == 0 && hex_of(mem, O, 16) == "070a16b46b4d4144f79bdd9dd04a287c");
    for (int i = 0; i < 32; ++i) mem.bytes[K - kBase + i] = uint8_t(i);
    for (int i = 0; i < 64; ++i) mem.bytes[D - kBase + i] = uint8_t(i * 7 + 1);
    CHECK(run({1, 8, 0, D, 40, K, 32, O}) == 0 && hex_of(mem, O, 16) == "ec245fd6101e7c47ba8b1bedb2e1d53f");
    CHECK(run({1, 8, 0, D, 40, K, 20, O}) == kNtInvalidParameter);
  }
  // AES-GCM in pieces (operation 10) and AES-CCM (operation 11) against OpenSSL: the key 00..1f, nonce a0.., AAD 40.. (20 bytes), data 10..
  // (37 bytes)
  {
    const uint64_t N = kBase + 0x1000, A20 = kBase + 0x1020, P37 = kBase + 0x1040, G = kBase + 0x1080, T = kBase + 0x10A0, C = kBase + 0x1100,
                   B = kBase + 0x1180;
    for (int i = 0; i < 32; ++i) mem.bytes[K - kBase + i] = uint8_t(i);
    for (int i = 0; i < 13; ++i) mem.bytes[N - kBase + i] = uint8_t(0xa0 + i);
    for (int i = 0; i < 20; ++i) mem.bytes[A20 - kBase + i] = uint8_t(0x40 + i);
    for (int i = 0; i < 37; ++i) mem.bytes[P37 - kBase + i] = uint8_t(0x10 + i);
    auto zero_state = [&] { for (int i = 0; i < 16; ++i) mem.bytes[G - kBase + i] = 0; };
    const char* gcm_ct = "ba972aa86a9c251d9261af1b5a0fae7f73cf012ba7321b880d395bb06ea0a187aa9277023b";
    zero_state();
    CHECK(run({10, 1, K, 16, N, A20, 20, P37, 37, C, G, T, 0, 1 | (16 << 8)}) == 0);      // one piece
    CHECK(hex_of(mem, C, 37) == gcm_ct && hex_of(mem, T, 16) == "835eec4fbfed930b59455e8122ee61d3");
    // in pieces: the AAD alone, then 16 + 16 bytes, then the last 5 with the tag; a 12-byte tag is the full tag's first 12 bytes
    zero_state();
    CHECK(run({10, 1, K, 16, N, A20, 20, 0, 0, C, G, T, 0, 0}) == 0);
    CHECK(run({10, 1, K, 16, N, 0, 0, P37, 32, C, G, T, 20, 0}) == 0);
    CHECK(run({10, 1, K, 16, N, 0, 0, P37 + 32, 5, C + 32, G, T, 20 | (uint64_t(32) << 32), 1 | (12 << 8)}) == 0);
    CHECK(hex_of(mem, C, 37) == gcm_ct && hex_of(mem, T, 12) == "835eec4fbfed930b59455e81");
    // decryption with the 12-byte tag; a changed tag byte is refused and no data comes out
    zero_state();
    for (int i = 0; i < 37; ++i) mem.bytes[B - kBase + i] = 0;
    CHECK(run({10, 0, K, 16, N, A20, 20, C, 37, B, G, T, 0, 1 | (12 << 8)}) == 0 && hex_of(mem, B, 37) == hex_of(mem, P37, 37));
    mem.bytes[T - kBase + 11] ^= 1;
    zero_state();
    for (int i = 0; i < 37; ++i) mem.bytes[B - kBase + i] = 0;
    CHECK(run({10, 0, K, 16, N, A20, 20, C, 37, B, G, T, 0, 1 | (12 << 8)}) == 0xC000A002u && mem.bytes[B - kBase] == 0);
    // AES-192
    zero_state();
    CHECK(run({10, 1, K, 24, N, A20, 20, P37, 37, C, G, T, 0, 1 | (16 << 8)}) == 0);
    CHECK(hex_of(mem, C, 37) == "2b73ac71ed460e64e62ca5daf3c0ea66b4360931b91768febaa500c05a9f9614bb6ff69fec" && hex_of(mem, T, 16) == "81a713278d8efb9d207d28788020f2f4");
    // pieces that are not whole blocks before the last, AAD after data, a tag of 0 or 17 bytes, unknown flags, a bad key
    zero_state();
    CHECK(run({10, 1, K, 16, N, 0, 0, P37, 5, C, G, T, 0, 0}) == 0);
    CHECK(run({10, 1, K, 16, N, 0, 0, P37, 5, C, G, T, uint64_t(5) << 32, 0}) == kNtInvalidParameter);
    CHECK(run({10, 1, K, 16, N, A20, 4, 0, 0, C, G, T, uint64_t(16) << 32, 0}) == kNtInvalidParameter);
    CHECK(run({10, 1, K, 16, N, A20, 4, 0, 0, C, G, T, 3, 0}) == kNtInvalidParameter);
    CHECK(run({10, 1, K, 16, N, A20, 20, P37, 37, C, G, T, 0, 1}) == kNtInvalidParameter);
    CHECK(run({10, 1, K, 16, N, A20, 20, P37, 37, C, G, T, 0, 1 | (17 << 8)}) == kNtInvalidParameter);
    CHECK(run({10, 1, K, 16, N, A20, 20, P37, 37, C, G, T, 0, 4}) == kNtInvalidParameter);
    CHECK(run({10, 1, K, 20, N, A20, 20, P37, 37, C, G, T, 0, 1 | (16 << 8)}) == kNtInvalidParameter);
    CHECK(run({10, 1, K, 16, N, A20, 20, P37, 37, C, 0x10, T, 0, 1 | (16 << 8)}) == kNtAccessViolation);
    // CCM
    CHECK(run({11, 1, K, 16, N, 13, A20, 20, P37, 37, C, T, 16}) == 0);
    CHECK(hex_of(mem, C, 37) == "49bc52c763bb0af75c8c8f63a8a40cf314abaef7afcbfbb53da0857fa3bda5f2fba5e90c62" && hex_of(mem, T, 16) == "5fd336005bffbc133c1f171620203ae9");
    CHECK(run({11, 0, K, 16, N, 13, A20, 20, C, 37, B, T, 16}) == 0 && hex_of(mem, B, 37) == hex_of(mem, P37, 37));
    CHECK(run({11, 1, K, 24, N, 12, A20, 20, P37, 37, C, T, 8}) == 0);
    CHECK(hex_of(mem, C, 37) == "0b4f7968de491cd91f1dd4423ec26ab848ed9691d1330d6cb6b5e99541b3f526a319328758" && hex_of(mem, T, 8) == "769e252c64990a46");
    mem.bytes[C - kBase + 36] ^= 0x40;
    for (int i = 0; i < 37; ++i) mem.bytes[B - kBase + i] = 0;
    CHECK(run({11, 0, K, 24, N, 12, A20, 20, C, 37, B, T, 8}) == 0xC000A002u && mem.bytes[B - kBase] == 0);
    CHECK(run({11, 1, K, 16, N, 6, A20, 20, P37, 37, C, T, 16}) == kNtInvalidParameter);      // nonces of 7 to 13 bytes
    CHECK(run({11, 1, K, 16, N, 14, A20, 20, P37, 37, C, T, 16}) == kNtInvalidParameter);
    CHECK(run({11, 1, K, 16, N, 13, A20, 20, P37, 37, C, T, 5}) == kNtInvalidParameter);      // even tags of 4 to 16 bytes
    CHECK(run({11, 1, K, 16, N, 13, A20, 20, P37, 37, C, T, 18}) == kNtInvalidParameter);
    CHECK(run({11, 1, K, 16, N, 13, A20, 20, 0xDEAD0000, 37, C, T, 16}) == kNtAccessViolation);
  }
  // Elliptic curves: two key pairs agree on the secret; a signature checks and a changed digest does not
  // (the NIST curves, then brainpoolP160r1, brainpoolP256r1, brainpoolP512t1, secp256k1 and x962P239v3: the kernel numbers the curves after P-521 from 4)
  for (uint32_t curve : {0u, 1u, 2u, 4u, 10u, 17u, 21u, 26u}) {
    const uint32_t fs = crypto::ec_field_size(static_cast<crypto::EcCurve>(curve < 3 ? curve : curve - 1)), ps = 1 + 2 * fs;
    const uint64_t PA = kBase + 0x100, PB = kBase + 0x180, QA = kBase + 0x300, QB = kBase + 0x3A0, S1 = kBase + 0x500, S2 = kBase + 0x560, SIG = kBase + 0x600, DG = kBase + 0x700;
    CHECK(run({6, 1, curve, 0, 0, 0, 0, 0, 0, PA}) == 0 && run({6, 1, curve, 0, 0, 0, 0, 0, 0, PB}) == 0);
    CHECK(run({6, 2, curve, PA, fs, 0, 0, 0, 0, QA}) == 0 && run({6, 2, curve, PB, fs, 0, 0, 0, 0, QB}) == 0);
    CHECK(mem.bytes[QA - kBase] == 4);
    CHECK(run({6, 3, curve, PA, fs, QB, ps, 0, 0, S1}) == 0 && run({6, 3, curve, PB, fs, QA, ps, 0, 0, S2}) == 0);
    CHECK(hex_of(mem, S1, fs) == hex_of(mem, S2, fs));
    for (int i = 0; i < 32; ++i) mem.bytes[DG - kBase + i] = uint8_t(i * 5);
    CHECK(run({6, 4, curve, PA, fs, DG, 32, 0, 0, SIG}) == 0);
    CHECK(run({6, 5, curve, QA, ps, DG, 32, SIG, 2 * fs, 0}) == 0);
    CHECK(run({6, 5, curve, QB, ps, DG, 32, SIG, 2 * fs, 0}) == 0xC000A000u);      // another key
    mem.bytes[DG - kBase] ^= 1;
    CHECK(run({6, 5, curve, QA, ps, DG, 32, SIG, 2 * fs, 0}) == 0xC000A000u);
    mem.bytes[QB - kBase + 5] ^= 1;      // off the curve
    CHECK(run({6, 3, curve, PA, fs, QB, ps, 0, 0, S1}) == kNtInvalidParameter);
    CHECK(run({6, 5, curve, QA, ps, DG, 32, SIG, 2 * fs - 1, 0}) == 0xC000A000u);      // truncated signature
  }
  CHECK(run({6, 1, crypto::kEcCurveCount + 1, 0, 0, 0, 0, 0, 0, O}) == kNtInvalidParameter);      // no such curve
  // Curve25519 (curve 3): RFC 7748's vector (6.1), its "point" 04 || u || zeros, the secret most significant byte first, and an all-zero result refused
  {
    const uint64_t PA = kBase + 0x100, QA = kBase + 0x300, QB = kBase + 0x3A0, S1 = kBase + 0x500;
    auto put = [&](uint64_t at, const char* hex) {
      for (int i = 0; hex[2 * i]; ++i) {
        auto nib = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
        mem.bytes[at - kBase + i] = uint8_t(nib(hex[2 * i]) * 16 + nib(hex[2 * i + 1]));
      }
    };
    put(PA, "77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a");
    CHECK(run({6, 2, 3, PA, 32, 0, 0, 0, 0, QA}) == 0);
    CHECK(hex_of(mem, QA, 65) == "04" "8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a" "0000000000000000000000000000000000000000000000000000000000000000");
    put(QB, "de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f");
    CHECK(run({6, 3, 3, PA, 32, QB, 32, 0, 0, S1}) == 0);
    CHECK(hex_of(mem, S1, 32) == "4217161e3c9bf076339ed147c9217ee0250f3580f43b8e72e12dcea45b9d5d4a");
    CHECK(run({6, 1, 3, 0, 0, 0, 0, 0, 0, S1}) == 0);
    for (int i = 0; i < 32; ++i) mem.bytes[QB - kBase + i] = 0;      // u = 0: a point of small order, whose secret is zero
    CHECK(run({6, 3, 3, PA, 32, QB, 32, 0, 0, S1}) == kNtInvalidParameter);
    CHECK(run({6, 2, 3, PA, 31, 0, 0, 0, 0, QA}) == kNtInvalidParameter);
  }
  // DSA (operation 12): a 512-bit FIPS 186-2 domain, a key in it, a signature; then modular exponentiation (operation 13)
  {
    const uint64_t P = kBase + 0x1200, Q = kBase + 0x1240, G = kBase + 0x1260, SEED = kBase + 0x12A0, CNT = kBase + 0x12C0, X = kBase + 0x12D0,
                   Y = kBase + 0x1300, Y2 = kBase + 0x1340, DG = kBase + 0x1380, SIG = kBase + 0x13A0;
    CHECK(run({12, 1, 2, P, 64, Q, 20, G, SEED, 20, CNT}) == 0);
    CHECK((mem.bytes[P - kBase] & 0x80) && (mem.bytes[Q - kBase] & 0x80) && (mem.bytes[P - kBase + 63] & 1) && (mem.bytes[Q - kBase + 19] & 1));
    CHECK(mem.bytes[CNT - kBase + 2] == 0 && mem.bytes[CNT - kBase + 3] == 0 && (mem.bytes[CNT - kBase + 1] < 16));      // counter < 4096
    CHECK(run({12, 2, P, 64, Q, 20, G, X, Y}) == 0);
    CHECK(run({12, 3, P, 64, Q, 20, G, X, Y2}) == 0 && hex_of(mem, Y, 64) == hex_of(mem, Y2, 64));
    for (int i = 0; i < 20; ++i) mem.bytes[DG - kBase + i] = uint8_t(i * 9);
    CHECK(run({12, 4, P, 64, Q, 20, G, X, DG, 20, SIG}) == 0);
    CHECK(run({12, 5, P, 64, Q, 20, G, Y, DG, 20, SIG}) == 0);
    mem.bytes[SIG - kBase + 39] ^= 1;
    CHECK(run({12, 5, P, 64, Q, 20, G, Y, DG, 20, SIG}) == 0xC000A000u);
    CHECK(run({12, 1, 3, P, 64, Q, 20, G, SEED, 20, CNT}) == kNtInvalidParameter);      // no such standard
    CHECK(run({12, 1, 2, P, 64, Q, 32, G, SEED, 20, CNT}) == kNtInvalidParameter);      // FIPS 186-2 has a 160-bit q
    CHECK(run({12, 4, P, 64, Q, 20, G, X, DG, 0, SIG}) == kNtInvalidParameter);         // no digest
    CHECK(run({12, 6}) == kNtInvalidParameter);
    // 2^10 mod 1009 = 15; an even modulus is refused
    mem.bytes[DG - kBase] = 0x03; mem.bytes[DG - kBase + 1] = 0xf1; mem.bytes[DG - kBase + 2] = 2; mem.bytes[DG - kBase + 3] = 10;
    CHECK(run({13, DG, 2, DG + 2, 1, DG + 3, 1, SIG, 1}) == 0 && hex_of(mem, SIG, 2) == "000f");
    CHECK(run({13, DG, 2, DG + 2, 1, DG + 3, 1, SIG, 0}) == 0 && hex_of(mem, SIG, 2) == "000f");
    mem.bytes[DG - kBase + 1] = 0xf0;
    CHECK(run({13, DG, 2, DG + 2, 1, DG + 3, 1, SIG, 1}) == kNtInvalidParameter);
    CHECK(run({13, DG, 0, DG + 2, 1, DG + 3, 1, SIG, 1}) == kNtInvalidParameter);
  }
  // bad pointers, lengths and operations
  CHECK(run({1, 2, 0, 0xDEAD0000, 3, 0, 0, O}) == kNtAccessViolation);
  CHECK(run({1, 2, 0, D, 3, 0, 0, 0xDEAD0000}) == kNtAccessViolation);
  CHECK(run({1, 2, 0, D, ~uint64_t{0}, 0, 0, O}) == kNtInvalidParameter);      // far too long
  CHECK(run({1, 99, 0, D, 3, 0, 0, O}) == kNtInvalidParameter);                 // no such algorithm
  CHECK(run({99}) == kNtInvalidParameter);
  CHECK(st(p.syscall(nt(WindowsSyscallNumber::NtTcosCrypto, 0xDEAD0000))) == kNtAccessViolation);
  CHECK(run({7, 0, 2, D, 0, D, 0, D, D, 0}) == kNtInvalidParameter);            // empty RSA key
  CHECK(A.live >= 0);
}

// NtTcosCabinet (cabinet.dll's FDI): a cabinet of the cabinet reader's fixtures in the program's memory is described and its files taken out, then bad
// pointers, lengths, indices and a damaged cabinet. (tests/CabinetTest.cpp has the reader and the service's two functions against every fixture.)
static void test_cabinet() {
  FakeMemory mem; FakeHost host;
  Process p(12, binding_for(SyscallAbi::Windows, UserArch::X86_64), mem, host);
  filesystem::RamFileSystem fs(A);
  p.files().attach(A, fs, StringView("/Windows"));
  auto run = [&](std::initializer_list<uint64_t> words) {
    uint64_t at = kBase;
    for (uint64_t w : words) { mem.put64(at, w); at += 8; }
    for (; at < kBase + 8 * 8; at += 8) mem.put64(at, 0);
    return st(p.syscall(nt(WindowsSyscallNumber::NtTcosCabinet, kBase)));
  };
  CHECK(run({1, kBase + 0x100, 64, kBase + 0x200, 280}) == 0xC00000BBu);      // nothing serves it yet: STATUS_NOT_SUPPORTED
  media::install_windows_cabinet();

  // lzx21.cab: one LZX folder with one.txt (9000 bytes), two.bin (768) and three.bin (400); see tests/data/cabinet/manifest.txt.
  Bytes cabinet;
  if (FILE* f = fopen("tests/data/cabinet/lzx21.cab", "rb")) {
    uint8_t chunk[4096];
    size_t n;
    while ((n = fread(chunk, 1, sizeof chunk, f)) > 0) cabinet.insert(cabinet.end(), chunk, chunk + n);
    fclose(f);
  }
  CHECK(cabinet.size() > 36 && cabinet.size() < 0x2000);
  if (cabinet.size() <= 36 || cabinet.size() >= 0x2000) return;
  mem.bytes.assign(0x8000, 0);
  const uint64_t C = kBase + 0x1000, R = kBase + 0x3000, O = kBase + 0x4000, N = cabinet.size(), kEnd = kBase + 0x8000;
  for (size_t i = 0; i < cabinet.size(); ++i) mem.bytes[C - kBase + i] = cabinet[i];
  const uint32_t kTooSmall = 0xC0000023u, kCorrupt = 0xC0000102u;

  CHECK(run({1, C, N, R, 3 * 280}) == 0);
  CHECK(mem.get64(kBase + 5 * 8) == 3 && mem.get64(kBase + 6 * 8) == 280);
  CHECK(mem.get64(R) == 9000 && mem.get64(R + 280) == 768 && mem.get64(R + 560) == 400);
  CHECK((mem.get64(R + 8) & 0xFFFFFFFFu) == 7 && hex_of(mem, R + 24, 8) == "6f6e652e74787400");      // "one.txt"
  CHECK((mem.get64(R + 16) & 0xFFFF) == 0x20 && hex_of(mem, R + 560 + 24, 10) == "74687265652e62696e00");      // archive; "three.bin"
  mem.bytes[R - kBase] = 0xEE;
  CHECK(run({1, C, N, R, 3 * 280 - 1}) == kTooSmall && mem.get64(kBase + 5 * 8) == 3 && mem.bytes[R - kBase] == 0xEE);      // the count, and nothing written
  CHECK(run({1, C, N, 0, 0}) == kTooSmall && mem.get64(kBase + 5 * 8) == 3);      // how a caller asks how many there are
  CHECK(run({1, C, N, 0xDEAD0000, 3 * 280}) == kNtAccessViolation);
  CHECK(run({1, C, N, kEnd - 280, 3 * 280}) == kNtAccessViolation);      // the records would run past the program's memory

  const uint64_t sizes[3] = {9000, 768, 400};
  const uint32_t crcs[3] = {0x6f97c30eu, 0xb0c0df2au, 0x65451b8cu};
  for (uint64_t i = 0; i < 3; ++i) {
    for (uint64_t at = O; at < kEnd; ++at) mem.bytes[at - kBase] = 0xEE;
    CHECK(run({2, C, N, i, O, 0x4000}) == 0 && mem.get64(kBase + 6 * 8) == sizes[i]);
    CHECK(media::crc32(ConstByteView(mem.bytes.data() + (O - kBase), sizes[i])) == crcs[i]);
    CHECK(mem.bytes[O - kBase + sizes[i]] == 0xEE);      // nothing past the file
    CHECK(run({2, C, N, i, O, sizes[i]}) == 0);          // room for exactly the file
    mem.bytes[O - kBase] = 0xEE;
    CHECK(run({2, C, N, i, O, sizes[i] - 1}) == kTooSmall && mem.get64(kBase + 6 * 8) == sizes[i] && mem.bytes[O - kBase] == 0xEE);
  }
  CHECK(run({2, C, N, 3, O, 0x4000}) == kNtInvalidParameter);                 // no such file
  CHECK(run({2, C, N, ~uint64_t{0}, O, 0x4000}) == kNtInvalidParameter);
  CHECK(run({2, C, N, 0, 0xDEAD0000, 0x4000}) == kNtAccessViolation);         // nowhere to put it
  CHECK(run({2, C, N, 0, kEnd - 100, ~uint64_t{0}}) == kNtAccessViolation);   // a capacity that is a lie
  // the cabinet itself: bad pointers and lengths
  CHECK(run({1, 0xDEAD0000, N, R, 3 * 280}) == kNtAccessViolation);
  CHECK(run({1, C, 0, R, 3 * 280}) == kNtInvalidParameter);
  CHECK(run({1, C, ~uint64_t{0}, R, 3 * 280}) == kNtInvalidParameter);          // far too long
  CHECK(run({1, C, (uint64_t{512} << 20) + 1, R, 3 * 280}) == kNtInvalidParameter);
  CHECK(run({1, kEnd - 16, N, R, 3 * 280}) == kNtAccessViolation);              // runs past the program's memory
  CHECK(run({1, C, 35, R, 3 * 280}) == kCorrupt);                               // not even a header
  CHECK(run({1, C, N / 2, R, 3 * 280}) == 0);                                   // cut short: the directory is still there ...
  CHECK(run({2, C, N / 2, 2, O, 0x4000}) == kCorrupt);                          // ... the last file's data is not
  CHECK(run({2, C, N - 1, 2, O, 0x4000}) == kCorrupt);
  mem.bytes[C - kBase] ^= 1;                                                    // not "MSCF"
  CHECK(run({1, C, N, R, 3 * 280}) == kCorrupt && run({2, C, N, 0, O, 0x4000}) == kCorrupt);
  mem.bytes[C - kBase] ^= 1;
  mem.bytes[C - kBase + 118 + 5] ^= 0x80;                                       // the data block's header: more compressed bytes than a block can have
  CHECK(run({1, C, N, R, 3 * 280}) == 0 && run({2, C, N, 2, O, 0x4000}) == kCorrupt);
  mem.bytes[C - kBase + 118 + 5] ^= 0x80;
  CHECK(run({2, C, N, 2, O, 0x4000}) == 0);
  // operations that do not exist, arguments that are not there
  CHECK(run({0, C, N, R, 3 * 280}) == kNtInvalidParameter && run({3, C, N, R, 3 * 280}) == kNtInvalidParameter);
  CHECK(st(p.syscall(nt(WindowsSyscallNumber::NtTcosCabinet, 0xDEAD0000))) == kNtAccessViolation);
  CHECK(st(p.syscall(nt(WindowsSyscallNumber::NtTcosCabinet, kEnd - 56))) == kNtAccessViolation);      // seven of the eight numbers
  CHECK(A.live >= 0);
}

static void test_isolation() {
  FakeMemory mem; FakeHost host;
  Process lin(1, binding_for(SyscallAbi::Linux, UserArch::X86_64), mem, host);
  Process win(2, binding_for(SyscallAbi::Windows, UserArch::X86_64), mem, host);
  mem.put(kBase, "A");
  stack_args(mem, kBase + 0x200, kBase, 1);
  CHECK(lin.syscall(req(1, 1, kBase, 1)) == 1);                                   // 1 = write on Linux
  CHECK(st(win.syscall(nt(WindowsSyscallNumber::NtWriteFile, 8))) == kNtSuccess);  // 1 = NtWriteFile on Windows, different arguments
  CHECK(win.abi() == SyscallAbi::Windows && lin.abi() == SyscallAbi::Linux);
  Process none(3, ProcessBinding{}, mem, host);
  CHECK(sres(none.syscall(req(1))) == -38);
}

// ntdll.dll's C code (src/Windows/tcos_syscalls.h) and the kernel (WindowsSyscallNumber) must number the services alike.
static void test_service_numbers_agree() {
  struct Pair { const char* name; WindowsSyscallNumber number; };
  const Pair table[] = {
      {"NtReadFile", WindowsSyscallNumber::NtReadFile}, {"NtWriteFile", WindowsSyscallNumber::NtWriteFile}, {"NtClose", WindowsSyscallNumber::NtClose},
      {"NtTerminateProcess", WindowsSyscallNumber::NtTerminateProcess}, {"NtYieldExecution", WindowsSyscallNumber::NtYieldExecution},
      {"NtDelayExecution", WindowsSyscallNumber::NtDelayExecution}, {"NtQuerySystemTime", WindowsSyscallNumber::NtQuerySystemTime},
      {"NtAllocateVirtualMemory", WindowsSyscallNumber::NtAllocateVirtualMemory}, {"NtFreeVirtualMemory", WindowsSyscallNumber::NtFreeVirtualMemory},
      {"NtProtectVirtualMemory", WindowsSyscallNumber::NtProtectVirtualMemory}, {"NtCreateFile", WindowsSyscallNumber::NtCreateFile},
      {"NtOpenFile", WindowsSyscallNumber::NtOpenFile}, {"NtQueryInformationFile", WindowsSyscallNumber::NtQueryInformationFile},
      {"NtSetInformationFile", WindowsSyscallNumber::NtSetInformationFile}, {"NtQueryDirectoryFile", WindowsSyscallNumber::NtQueryDirectoryFile},
      {"NtQueryAttributesFile", WindowsSyscallNumber::NtQueryAttributesFile}, {"NtDeleteFile", WindowsSyscallNumber::NtDeleteFile},
      {"NtFlushBuffersFile", WindowsSyscallNumber::NtFlushBuffersFile}, {"NtQueryVolumeInformationFile", WindowsSyscallNumber::NtQueryVolumeInformationFile},
      {"NtQueryPerformanceCounter", WindowsSyscallNumber::NtQueryPerformanceCounter}, {"NtQueryVirtualMemory", WindowsSyscallNumber::NtQueryVirtualMemory},
      {"NtQueryInformationProcess", WindowsSyscallNumber::NtQueryInformationProcess},
      {"NtContinue", WindowsSyscallNumber::NtContinue},
      {"NtRaiseException", WindowsSyscallNumber::NtRaiseException},
      {"NtCreateThreadEx", WindowsSyscallNumber::NtCreateThreadEx},
      {"NtTerminateThread", WindowsSyscallNumber::NtTerminateThread},
      {"NtWaitForSingleObject", WindowsSyscallNumber::NtWaitForSingleObject},
      {"NtResumeThread", WindowsSyscallNumber::NtResumeThread},
      {"NtQueryInformationThread", WindowsSyscallNumber::NtQueryInformationThread},
      {"NtCreateEvent", WindowsSyscallNumber::NtCreateEvent},
      {"NtOpenEvent", WindowsSyscallNumber::NtOpenEvent},
      {"NtSetEvent", WindowsSyscallNumber::NtSetEvent},
      {"NtResetEvent", WindowsSyscallNumber::NtResetEvent},
      {"NtPulseEvent", WindowsSyscallNumber::NtPulseEvent},
      {"NtCreateMutant", WindowsSyscallNumber::NtCreateMutant},
      {"NtOpenMutant", WindowsSyscallNumber::NtOpenMutant},
      {"NtReleaseMutant", WindowsSyscallNumber::NtReleaseMutant},
      {"NtCreateSemaphore", WindowsSyscallNumber::NtCreateSemaphore},
      {"NtOpenSemaphore", WindowsSyscallNumber::NtOpenSemaphore},
      {"NtReleaseSemaphore", WindowsSyscallNumber::NtReleaseSemaphore},
      {"NtWaitForMultipleObjects", WindowsSyscallNumber::NtWaitForMultipleObjects},
      {"NtDuplicateObject", WindowsSyscallNumber::NtDuplicateObject},
      {"NtSuspendThread", WindowsSyscallNumber::NtSuspendThread},
      {"NtGetContextThread", WindowsSyscallNumber::NtGetContextThread},
      {"NtSetContextThread", WindowsSyscallNumber::NtSetContextThread},
      {"NtCreateUserProcess", WindowsSyscallNumber::NtCreateUserProcess},
      {"NtQuerySystemInformation", WindowsSyscallNumber::NtQuerySystemInformation},
      {"NtCreateJobObject", WindowsSyscallNumber::NtCreateJobObject},
      {"NtOpenJobObject", WindowsSyscallNumber::NtOpenJobObject},
      {"NtAssignProcessToJobObject", WindowsSyscallNumber::NtAssignProcessToJobObject},
      {"NtTerminateJobObject", WindowsSyscallNumber::NtTerminateJobObject},
      {"NtQueryInformationJobObject", WindowsSyscallNumber::NtQueryInformationJobObject},
      {"NtSetInformationJobObject", WindowsSyscallNumber::NtSetInformationJobObject},
      {"NtIsProcessInJob", WindowsSyscallNumber::NtIsProcessInJob},
      {"NtReadVirtualMemory", WindowsSyscallNumber::NtReadVirtualMemory},
      {"NtWriteVirtualMemory", WindowsSyscallNumber::NtWriteVirtualMemory},
      {"NtCreateSymbolicLink", WindowsSyscallNumber::NtCreateSymbolicLink},
      {"NtCreateSocket", WindowsSyscallNumber::NtCreateSocket},
      {"NtBindSocket", WindowsSyscallNumber::NtBindSocket},
      {"NtConnectSocket", WindowsSyscallNumber::NtConnectSocket},
      {"NtListenSocket", WindowsSyscallNumber::NtListenSocket},
      {"NtAcceptSocket", WindowsSyscallNumber::NtAcceptSocket},
      {"NtSendSocket", WindowsSyscallNumber::NtSendSocket},
      {"NtReceiveSocket", WindowsSyscallNumber::NtReceiveSocket},
      {"NtSocketControl", WindowsSyscallNumber::NtSocketControl},
      {"NtSelectSockets", WindowsSyscallNumber::NtSelectSockets},
      {"NtCreateChangeNotification", WindowsSyscallNumber::NtCreateChangeNotification},
      {"NtCreateMailslotFile", WindowsSyscallNumber::NtCreateMailslotFile},
      {"NtNotifyChangeDirectoryFile", WindowsSyscallNumber::NtNotifyChangeDirectoryFile},
      {"NtSetInformationThread", WindowsSyscallNumber::NtSetInformationThread},
      {"NtSetInformationProcess", WindowsSyscallNumber::NtSetInformationProcess},
      {"NtGetCurrentProcessorNumber", WindowsSyscallNumber::NtGetCurrentProcessorNumber},
      {"NtLoadModule", WindowsSyscallNumber::NtLoadModule},
      {"NtUnloadModule", WindowsSyscallNumber::NtUnloadModule},
      {"NtReleaseModule", WindowsSyscallNumber::NtReleaseModule},
      {"NtQueryObject", WindowsSyscallNumber::NtQueryObject},
      {"NtSetInformationObject", WindowsSyscallNumber::NtSetInformationObject},
      {"NtCreatePipe", WindowsSyscallNumber::NtCreatePipe},
      {"NtCreateNamedPipeFile", WindowsSyscallNumber::NtCreateNamedPipeFile},
      {"NtFsControlFile", WindowsSyscallNumber::NtFsControlFile},
      {"NtQueueApcThread", WindowsSyscallNumber::NtQueueApcThread},
      {"NtSignalAndWaitForSingleObject", WindowsSyscallNumber::NtSignalAndWaitForSingleObject},
      {"NtCreateTimer", WindowsSyscallNumber::NtCreateTimer},
      {"NtOpenTimer", WindowsSyscallNumber::NtOpenTimer},
      {"NtSetTimer", WindowsSyscallNumber::NtSetTimer},
      {"NtCancelTimer", WindowsSyscallNumber::NtCancelTimer},
      {"NtQueryTimer", WindowsSyscallNumber::NtQueryTimer},
      {"NtQueryTimerResolution", WindowsSyscallNumber::NtQueryTimerResolution},
      {"NtSetTimerResolution", WindowsSyscallNumber::NtSetTimerResolution},
      {"NtOpenThread", WindowsSyscallNumber::NtOpenThread},
      {"NtOpenProcess", WindowsSyscallNumber::NtOpenProcess},
      {"NtCreateSection", WindowsSyscallNumber::NtCreateSection},
      {"NtOpenSection", WindowsSyscallNumber::NtOpenSection},
      {"NtMapViewOfSection", WindowsSyscallNumber::NtMapViewOfSection},
      {"NtUnmapViewOfSection", WindowsSyscallNumber::NtUnmapViewOfSection},
      {"NtFlushVirtualMemory", WindowsSyscallNumber::NtFlushVirtualMemory},
      {"NtLockFile", WindowsSyscallNumber::NtLockFile},
      {"NtUnlockFile", WindowsSyscallNumber::NtUnlockFile},
  };
  FILE* header = fopen("src/Windows/tcos_syscalls.h", "r");
  CHECK(header != nullptr);
  if (!header) return;
  std::string enum_text;
  if (FILE* hpp = fopen("src/Process/WindowsSyscalls.hpp", "r")) {
    char chunk[4096];
    for (size_t got; (got = fread(chunk, 1, sizeof(chunk), hpp)) > 0;) enum_text.append(chunk, got);
    fclose(hpp);
  }
  CHECK(!enum_text.empty());
  size_t generated = 0;
  char line[256];
  size_t found = 0;
  while (fgets(line, sizeof(line), header)) {
    char name[96];
    unsigned number;
    if (sscanf(line, "#define NT_SERVICE_%95s %u", name, &number) != 2) continue;
    if (std::string(name) == "COUNT") {
      CHECK(number == kWindowsServiceCount);
      continue;
    }
    if (std::string(name) == "WIN32K_BASE" || std::string(name) == "WIN32K_END") {
      CHECK(number == (std::string(name) == "WIN32K_BASE" ? kWin32kServiceBase : kWin32kServiceEnd));
      continue;
    }
    bool known = false;
    for (const Pair& pair : table) {
      if (std::string(pair.name) != name) continue;
      known = true;
      ++found;
      CHECK(uint32_t(pair.number) == number);
    }
    if (!known) {      // a service without code: the header and the enum of WindowsSyscallNumber must agree on it
      ++generated;
      const std::string wanted = "  " + std::string(name) + " = " + std::to_string(number) + ",";
      CHECK(enum_text.find("\n" + wanted + "\n") != std::string::npos);
    }
  }
  fclose(header);
  CHECK(found == sizeof(table) / sizeof(table[0]));
  CHECK(found + generated == kWindowsServiceCount + (kWin32kServiceEnd - kWin32kServiceBase));      // every number below the count is a service of the header
}

int main() {
  test_selection();
  test_decode_32();
  test_decode();
  test_linux();
  test_linux_generic_table();
  test_windows();
  test_crypto();
  test_cabinet();
  test_isolation();
  test_service_numbers_agree();
  CHECK(A.live == 0);
  if (g_failed) {
    printf("%d check(s) failed\n", g_failed);
    return 1;
  }
  printf("SyscallTest: all passed\n");
  return 0;
}
