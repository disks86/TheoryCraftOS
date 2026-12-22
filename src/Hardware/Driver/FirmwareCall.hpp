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

// Calls into the platform firmware that sits below the OS (Arm SMCCC: TF-A's SiP services, Qualcomm SCM, Rockchip SIP): some SoC resources must be
// announced to, or switched by, that firmware. A unit takes the interface from DriverServices::firmware_call (null where the platform has none); a test
// passes tests/FakeFirmwareCall.hpp.
//
//   if (firmware && firmware->available()) (void)firmware->call(0x82000003, 0xFF, power_register, mask, 1);
#pragma once
#include <stdint.h>

namespace hardware::driver {

class IFirmwareCall {
 public:
  // False: there is no conduit; call() does nothing and answers all-ones.
  virtual bool available() const = 0;
  // One fast call. `function` is the SMCCC function identifier (w0); a1..a4 go to x1..x4 (x5..x7 are passed as zero). Returns x0 (by SMCCC convention a
  // negative 32-bit value, read as an integer, is an error; 0xFFFFFFFF "not supported").
  virtual uint64_t call(uint32_t function, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4 = 0) = 0;

 protected:
  constexpr IFirmwareCall() = default;
  ~IFirmwareCall() = default;
};

// How the firmware is entered: the devicetree's /psci "method" property, or the ACPI FADT's ARM boot flags.
enum class FirmwareConduit : uint8_t { None, Smc, Hvc };

// The Arm SMCCC conduit of this machine. On other architectures there is none.
class SmcccFirmwareCall final : public IFirmwareCall {
 public:
  constexpr SmcccFirmwareCall() = default;
  explicit constexpr SmcccFirmwareCall(FirmwareConduit conduit) : conduit_(conduit) {}
  void set_conduit(FirmwareConduit conduit) { conduit_ = conduit; }
  FirmwareConduit conduit() const { return conduit_; }
#if defined(__aarch64__)
  bool available() const override { return conduit_ != FirmwareConduit::None; }
  uint64_t call(uint32_t function, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4 = 0) override {
    if (conduit_ == FirmwareConduit::None) [[unlikely]] return ~uint64_t{0};
    return enter(conduit_ == FirmwareConduit::Hvc, function, a1, a2, a3, a4);
  }
#else
  bool available() const override { return false; }
  uint64_t call(uint32_t, uint64_t, uint64_t, uint64_t, uint64_t = 0) override { return ~uint64_t{0}; }
#endif

 private:
#if defined(__aarch64__)
  // The one place the instruction is issued. SMCCC 1.1 (fast call, SMC64/SMC32 convention): arguments in x0..x7, results in x0..x3, x4..x17 may be
  // changed by the callee, everything else (x18 up, the stack pointer) is preserved. x5..x7 are passed as zero, as the convention asks of unused ones.
  static uint64_t enter(bool hvc, uint64_t function, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4) {
    register uint64_t x0 __asm__("x0") = function;
    register uint64_t x1 __asm__("x1") = a1;
    register uint64_t x2 __asm__("x2") = a2;
    register uint64_t x3 __asm__("x3") = a3;
    register uint64_t x4 __asm__("x4") = a4;
    register uint64_t x5 __asm__("x5") = 0;
    register uint64_t x6 __asm__("x6") = 0;
    register uint64_t x7 __asm__("x7") = 0;
#define TCOS_SMCCC_CLOBBERS "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory", "cc"
    if (hvc) __asm__ volatile("hvc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7) : : TCOS_SMCCC_CLOBBERS);
    else __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7) : : TCOS_SMCCC_CLOBBERS);
#undef TCOS_SMCCC_CLOBBERS
    return x0;
  }
#endif
  FirmwareConduit conduit_ = FirmwareConduit::None;
};

}  // namespace hardware::driver
