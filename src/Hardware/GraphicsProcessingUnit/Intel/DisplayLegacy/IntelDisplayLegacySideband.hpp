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

// The three mailboxes of the legacy display (docs/Hardware/Intel/DisplayLegacy.md section 6):
//   - IOSF sideband (6.2, Valleyview and Cherryview): DPIO PHY, CCK, Punit, Bunit, NC, FLISDSI, GPIO units, CCU.
//   - SBI (6.3, Lynx Point): the PCH clock unit (iCLK) and the FDI receiver PHY (mPHY).
//   - Pcode (6.4, Haswell and Broadwell): CDCLK change handshake, display voltage, IPS, D_COMP.
//
// Each mailbox has its own lock (a kernel::Mutex), held for one whole transaction, so that every user of one device shares it. Calls
// wait (busy polls of up to 100 ms on SBI): never from an interrupt handler. Every failure is returned: a mailbox that stays busy, a
// device that reads all-ones (gone from the bus or powered off), SBI's failure response and pcode's error code.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_display_legacy {

enum class SidebandStatus : uint8_t {
  Ok,
  Busy,         // the mailbox was busy before the request and stayed busy for the whole wait
  Timeout,      // the request was sent but not completed in time
  Failed,       // the unit answered with a failure (SBI response, pcode error code)
  DeviceGone,   // the mailbox read all-ones
};

// One IOSF unit (section 6.2): its port and its read/write opcodes.
struct IosfUnit {
  uint8_t port;
  uint8_t read_opcode;
  uint8_t write_opcode;
};

namespace iosf {
inline constexpr IosfUnit kBunit{0x03, 0x06, 0x07};
inline constexpr IosfUnit kPunit{0x04, 0x06, 0x07};
inline constexpr IosfUnit kNc{0x11, 0x06, 0x07};
inline constexpr IosfUnit kDpio{0x12, 0x00, 0x01};      // Valleyview PHY; Cherryview PHY0 (ports B and C)
inline constexpr IosfUnit kGpioNc{0x13, 0x06, 0x07};
inline constexpr IosfUnit kCck{0x14, 0x06, 0x07};
inline constexpr IosfUnit kDpio2{0x1A, 0x00, 0x01};     // Cherryview PHY1 (port D)
inline constexpr IosfUnit kFlisDsi{0x1B, 0x06, 0x07};
inline constexpr IosfUnit kGpioSc{0x48, 0x06, 0x07};
inline constexpr IosfUnit kGpioSus{0xA8, 0x06, 0x07};
inline constexpr IosfUnit kCcu{0xA9, 0x06, 0x07};
// Any other GPIO community (the VBT names its port, section 12.22.2) uses the control-register opcodes.
[[nodiscard]] constexpr IosfUnit gpio_port(uint8_t port) { return {port, 0x06, 0x07}; }

// Mailbox registers (section 6.2) and timing.
inline constexpr uint32_t kDoorbell = 0x182100;
inline constexpr uint32_t kData = 0x182104;
inline constexpr uint32_t kAddress = 0x182108;
inline constexpr uint32_t kBusy = 1u << 0;
inline constexpr uint64_t kIdleTimeoutUs = 5000;
inline constexpr uint64_t kCompletionTimeoutUs = 10000;
[[nodiscard]] constexpr uint32_t doorbell(uint8_t opcode, uint8_t port) {
  return uint32_t{opcode} << 16 | uint32_t{port} << 8 | 0xFu << 4 | kBusy;
}
}  // namespace iosf

namespace sbi {
enum class Destination : uint8_t { Iclk, Mphy };
inline constexpr uint32_t kAddress = 0xC6000;
inline constexpr uint32_t kData = 0xC6004;
inline constexpr uint32_t kControlStatus = 0xC6008;
inline constexpr uint64_t kTimeoutUs = 100000;
// SBI_CTL_STAT for one request (section 6.3): destination bit 16, opcode bits 15:8, busy bit 0.
[[nodiscard]] constexpr uint32_t control(Destination destination, bool write) {
  const uint32_t opcode = destination == Destination::Iclk ? (write ? 0x7u : 0x6u) : (write ? 0x3u : 0x2u);
  return (destination == Destination::Mphy ? 1u << 16 : 0u) | opcode << 8 | 1u;
}
}  // namespace sbi

namespace pcode {
inline constexpr uint32_t kMailbox = 0x138124;
inline constexpr uint32_t kData0 = 0x138128;
inline constexpr uint32_t kData1 = 0x13812C;
inline constexpr uint32_t kReady = 1u << 31;
inline constexpr uint8_t kWriteDComp = 0x11;              // GEN6_PCODE_WRITE_D_COMP (Haswell)
inline constexpr uint8_t kDeWriteFrequency = 0x17;        // HSW_PCODE_DE_WRITE_FREQ_REQ
inline constexpr uint8_t kDisplayFrequencyChange = 0x18;  // BDW_PCODE_DISPLAY_FREQ_CHANGE_REQ
inline constexpr uint8_t kIpsControl = 0x19;              // DISPLAY_IPS_CONTROL (Broadwell)
inline constexpr uint32_t kIpsEnable = 1u << 31;
inline constexpr uint32_t kIpsPcodeControl = 1u << 30;
// Wait budgets (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md, pcode mailbox): writes 1 ms, reads 20 ms.
inline constexpr uint64_t kWriteTimeoutUs = 1000;
inline constexpr uint64_t kReadTimeoutUs = 20000;
}  // namespace pcode

// Keeps the CPUs out of deep C-states while a Valleyview Punit transaction runs (section 6.2). Lent by the platform; optional.
class ICStateGuard {
 public:
  virtual void enter() = 0;
  virtual void leave() = 0;

 protected:
  constexpr ICStateGuard() = default;
  ~ICStateGuard() = default;
};

class Sideband {
 public:
  // `mmio` is the whole MMIO BAR of the display device.
  Sideband(driver::IRegisterSpace& mmio, driver::ITimeSource& time, ICStateGuard* cstate_guard = nullptr)
      : mmio_(mmio), time_(time), cstate_guard_(cstate_guard) {}
  Sideband(const Sideband&) = delete;
  Sideband& operator=(const Sideband&) = delete;

  [[nodiscard]] SidebandStatus iosf_read(const IosfUnit& unit, uint32_t address, uint32_t* value);
  [[nodiscard]] SidebandStatus iosf_write(const IosfUnit& unit, uint32_t address, uint32_t value);
  // Read, change the bits of `mask` to `bits`, write back: one locked transaction pair, so no other user's write falls between.
  [[nodiscard]] SidebandStatus iosf_update(const IosfUnit& unit, uint32_t address, uint32_t mask, uint32_t bits);

  [[nodiscard]] SidebandStatus sbi_read(sbi::Destination destination, uint16_t offset, uint32_t* value);
  [[nodiscard]] SidebandStatus sbi_write(sbi::Destination destination, uint16_t offset, uint32_t value);
  [[nodiscard]] SidebandStatus sbi_update(sbi::Destination destination, uint16_t offset, uint32_t mask, uint32_t bits);

  // One pcode transaction. `error` (if given) receives the completion code of the low byte of the mailbox (0 = success); a non-zero
  // code is returned as Failed. `data` is the request value; for a read it receives the reply.
  [[nodiscard]] SidebandStatus pcode_write(uint8_t command, uint32_t data, uint8_t* error = nullptr, uint64_t timeout_us = pcode::kWriteTimeoutUs);
  [[nodiscard]] SidebandStatus pcode_read(uint8_t command, uint32_t* data, uint8_t* error = nullptr, uint64_t timeout_us = pcode::kReadTimeoutUs);

 private:
  SidebandStatus iosf_locked(const IosfUnit& unit, bool write, uint32_t address, uint32_t* value);
  SidebandStatus sbi_locked(sbi::Destination destination, bool write, uint16_t offset, uint32_t* value);
  SidebandStatus pcode_locked(uint8_t command, uint32_t* data, uint8_t* error, uint64_t timeout_us);

  driver::IRegisterSpace& mmio_;
  driver::ITimeSource& time_;
  ICStateGuard* cstate_guard_;
  kernel::Mutex iosf_lock_;
  kernel::Mutex sbi_lock_;
  kernel::Mutex pcode_lock_;
};

}  // namespace hardware::intel_display_legacy
