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
// The CPU side of the VMware backdoor (Svga.md 13.2): the only file of the unit with the trigger instructions. Each transfer is one inline-assembly
// block that names every register the host reads or writes, so the compiler keeps nothing live in them across the call.
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaBackdoor.hpp"

namespace hardware::vmw_svga {

#if defined(__x86_64__)

namespace {

struct CpuidResult {
  uint32_t a = 0, b = 0, c = 0, d = 0;
};

CpuidResult cpuid(uint32_t leaf, uint32_t subleaf = 0) {
  CpuidResult r;
  asm volatile("cpuid" : "=a"(r.a), "=b"(r.b), "=c"(r.c), "=d"(r.d) : "a"(leaf), "c"(subleaf));
  return r;
}

constexpr uint32_t fourcc(char a, char b, char c, char d) {
  return uint32_t(uint8_t(a)) | uint32_t(uint8_t(b)) << 8 | uint32_t(uint8_t(c)) << 16 | uint32_t(uint8_t(d)) << 24;
}

}  // namespace

BackdoorMethod VmwSvgaHostBackdoor::detect() {
  const CpuidResult basic = cpuid(0);
  const CpuidResult features = cpuid(1);
  if ((features.c & (1u << 31)) == 0) return BackdoorMethod::None;   // no hypervisor
  // An Intel TDX guest cannot use the port or vmcall; its TDG.VP.VMCALL form is not implemented (an open gap in the status file).
  if (basic.a >= 0x21) {
    const CpuidResult tdx = cpuid(0x21, 0);
    if (tdx.b == fourcc('I', 'n', 't', 'e') && tdx.d == fourcc('l', 'T', 'D', 'X') && tdx.c == fourcc(' ', ' ', ' ', ' ')) [[unlikely]]
      return BackdoorMethod::None;
  }
  const CpuidResult vendor = cpuid(0x40000000);
  if (vendor.b != fourcc('V', 'M', 'w', 'a') || vendor.c != fourcc('r', 'e', 'V', 'M') || vendor.d != fourcc('w', 'a', 'r', 'e'))
    return BackdoorMethod::None;
  if (vendor.a >= 0x40000010) {
    const CpuidResult vmware = cpuid(0x40000010);
    if ((vmware.c & 2) != 0) return BackdoorMethod::Vmcall;
    if ((vmware.c & 1) != 0) return BackdoorMethod::Vmmcall;
  }
  return BackdoorMethod::Port;
}

void VmwSvgaHostBackdoor::low_bandwidth(BackdoorCall& call) {
  uint32_t ax = kBackdoorMagic, bx = call.bx, cx = call.cx, si = call.si, di = call.di;
  uint32_t dx = call.dx & 0xFFFF0000u;
  switch (method_) {
    case BackdoorMethod::None:
      call = BackdoorCall{};   // (no host: every status reads as failed)
      return;
    case BackdoorMethod::Port:
      dx |= kBackdoorPort;
      asm volatile("inl %%dx, %%eax" : "+a"(ax), "+b"(bx), "+c"(cx), "+d"(dx), "+S"(si), "+D"(di) : : "memory");
      break;
    case BackdoorMethod::Vmcall:   // (flags 0: an LB call)
      asm volatile("vmcall" : "+a"(ax), "+b"(bx), "+c"(cx), "+d"(dx), "+S"(si), "+D"(di) : : "memory");
      break;
    case BackdoorMethod::Vmmcall:
      asm volatile("vmmcall" : "+a"(ax), "+b"(bx), "+c"(cx), "+d"(dx), "+S"(si), "+D"(di) : : "memory");
      break;
  }
  call.ax = ax;
  call.bx = bx;
  call.cx = cx;
  call.dx = dx;
  call.si = si;
  call.di = di;
}

// HB through the I/O port (13.2), whatever the LB method. EBP carries a cookie: it is saved around the transfer, and the stack pointer moves past the
// red zone first so that the push cannot overwrite a leaf caller's locals.
uint32_t VmwSvgaHostBackdoor::send_high(uint16_t channel, uint32_t cookie_high, uint32_t cookie_low, ConstByteView data) {
  if (method_ == BackdoorMethod::None) [[unlikely]] return 0;
  uint64_t ax = kBackdoorMagic, bx = uint64_t{kMessageSuccess} << 16, cx = data.size(), dx = (uint64_t{channel} << 16) | kBackdoorHbPort;
  uint64_t si = reinterpret_cast<uint64_t>(data.data()), di = cookie_low;   // (the address the string instruction reads from)
  register uint64_t bp asm("r8") = cookie_high;
  asm volatile(
      "lea -128(%%rsp), %%rsp\n\t"
      "push %%rbp\n\t"
      "mov %%r8, %%rbp\n\t"
      "rep outsb\n\t"
      "pop %%rbp\n\t"
      "lea 128(%%rsp), %%rsp"
      : "+a"(ax), "+b"(bx), "+c"(cx), "+d"(dx), "+S"(si), "+D"(di)
      : "r"(bp)
      : "memory", "cc");
  return static_cast<uint32_t>(bx);
}

uint32_t VmwSvgaHostBackdoor::receive_high(uint16_t channel, uint32_t cookie_high, uint32_t cookie_low, ByteView data) {
  if (method_ == BackdoorMethod::None) [[unlikely]] return 0;
  uint64_t ax = kBackdoorMagic, bx = uint64_t{kMessageSuccess} << 16, cx = data.size(), dx = (uint64_t{channel} << 16) | kBackdoorHbPort;
  uint64_t si = cookie_high, di = reinterpret_cast<uint64_t>(data.data());   // (the address the string instruction writes to)
  register uint64_t bp asm("r8") = cookie_low;
  asm volatile(
      "lea -128(%%rsp), %%rsp\n\t"
      "push %%rbp\n\t"
      "mov %%r8, %%rbp\n\t"
      "rep insb\n\t"
      "pop %%rbp\n\t"
      "lea 128(%%rsp), %%rsp"
      : "+a"(ax), "+b"(bx), "+c"(cx), "+d"(dx), "+S"(si), "+D"(di)
      : "r"(bp)
      : "memory", "cc");
  return static_cast<uint32_t>(bx);
}

#elif defined(__aarch64__)

namespace {

// X7: 0x86 in bits 63:32, the emulated x86 instruction below (13.2).
constexpr uint64_t kArmLowBandwidth = (uint64_t{0x86} << 32) | 0x0E;   // 4-byte IN, port in DX
constexpr uint64_t kArmHighOut = (uint64_t{0x86} << 32) | 0x18;        // byte REP OUTS
constexpr uint64_t kArmHighIn = (uint64_t{0x86} << 32) | 0x1C;         // byte REP INS

struct ArmRegisters {
  uint64_t ax, bx, cx, dx, si, di, bp;
};

void arm_backdoor(ArmRegisters& r, uint64_t encoding) {
  register uint64_t x0 asm("x0") = r.ax;
  register uint64_t x1 asm("x1") = r.bx;
  register uint64_t x2 asm("x2") = r.cx;
  register uint64_t x3 asm("x3") = r.dx;
  register uint64_t x4 asm("x4") = r.si;
  register uint64_t x5 asm("x5") = r.di;
  register uint64_t x6 asm("x6") = r.bp;
  register uint64_t x7 asm("x7") = encoding;
  asm volatile("mrs xzr, mdccsr_el0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6) : "r"(x7) : "memory");
  r = ArmRegisters{x0, x1, x2, x3, x4, x5, x6};
}

}  // namespace

// No CPUID on arm64: an SVGA device on the bus is taken as the sign of a VMware host.
BackdoorMethod VmwSvgaHostBackdoor::detect() { return BackdoorMethod::Port; }

void VmwSvgaHostBackdoor::low_bandwidth(BackdoorCall& call) {
  if (method_ == BackdoorMethod::None) [[unlikely]] {
    call = BackdoorCall{};
    return;
  }
  ArmRegisters r{kBackdoorMagic, call.bx, call.cx, (call.dx & 0xFFFF0000u) | kBackdoorPort, call.si, call.di, 0};
  arm_backdoor(r, kArmLowBandwidth);
  call.ax = static_cast<uint32_t>(r.ax);
  call.bx = static_cast<uint32_t>(r.bx);
  call.cx = static_cast<uint32_t>(r.cx);
  call.dx = static_cast<uint32_t>(r.dx);
  call.si = static_cast<uint32_t>(r.si);
  call.di = static_cast<uint32_t>(r.di);
}

uint32_t VmwSvgaHostBackdoor::send_high(uint16_t channel, uint32_t cookie_high, uint32_t cookie_low, ConstByteView data) {
  if (method_ == BackdoorMethod::None) [[unlikely]] return 0;
  ArmRegisters r{kBackdoorMagic, uint64_t{kMessageSuccess} << 16, data.size(), (uint64_t{channel} << 16) | kBackdoorHbPort,
                 reinterpret_cast<uint64_t>(data.data()), cookie_low, cookie_high};
  arm_backdoor(r, kArmHighOut);
  return static_cast<uint32_t>(r.bx);
}

uint32_t VmwSvgaHostBackdoor::receive_high(uint16_t channel, uint32_t cookie_high, uint32_t cookie_low, ByteView data) {
  if (method_ == BackdoorMethod::None) [[unlikely]] return 0;
  ArmRegisters r{kBackdoorMagic, uint64_t{kMessageSuccess} << 16, data.size(), (uint64_t{channel} << 16) | kBackdoorHbPort, cookie_high,
                 reinterpret_cast<uint64_t>(data.data()), cookie_low};
  arm_backdoor(r, kArmHighIn);
  return static_cast<uint32_t>(r.bx);
}

#else

BackdoorMethod VmwSvgaHostBackdoor::detect() { return BackdoorMethod::None; }
void VmwSvgaHostBackdoor::low_bandwidth(BackdoorCall& call) { call = BackdoorCall{}; }
uint32_t VmwSvgaHostBackdoor::send_high(uint16_t, uint32_t, uint32_t, ConstByteView) { return 0; }
uint32_t VmwSvgaHostBackdoor::receive_high(uint16_t, uint32_t, uint32_t, ByteView) { return 0; }

#endif

}  // namespace hardware::vmw_svga
