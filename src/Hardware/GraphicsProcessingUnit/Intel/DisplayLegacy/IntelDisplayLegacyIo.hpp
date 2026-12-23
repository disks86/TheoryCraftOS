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

// What every register sequence of the legacy display is given (docs/Hardware/Intel/DisplayLegacy.md sections 6 and 7): the MMIO BAR,
// the time source every wait goes through, the identity of the chip, its register map, and the sideband mailboxes (IOSF on
// Valleyview/Cherryview, SBI on Lynx Point, pcode on Haswell/Broadwell). DisplayIo is a non-owning bundle of references; the owner of
// the display (the family unit) keeps the objects alive for as long as the bundle is used.
//
// The sequences return a DisplayStatus; each one says in its header which statuses it can return and what it left behind.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisterMap.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacySideband.hpp"

namespace hardware::intel_display_legacy {

enum class DisplayStatus : uint8_t {
  Ok,
  Timeout,           // a bit the document says to wait for did not change in time
  SidebandFailed,    // an IOSF, SBI or pcode transaction failed (busy, timeout, failure answer, all-ones)
  NoSideband,        // the platform needs a sideband mailbox and none was given
  InvalidArgument,   // a pipe, PLL, value or combination the hardware does not have
  WrongState,        // a precondition of the document does not hold (a transcoder still running, a PLL still on)
  WrongPlatform,     // the sequence does not exist on this platform
  Refused,           // the document forbids the operation on this platform (the i830 pipes and PLLs stay on)
  DeviceGone,        // the device read all-ones
  LinkFailed,        // an AUX (DPCD) access to the sink failed
  NotAvailable,      // a provider outside the display engine that the step needs (SoC I2C, PMIC, GPIO community, PWM) was not given
};

[[nodiscard]] constexpr const char* display_status_name(DisplayStatus status) {
  switch (status) {
    case DisplayStatus::Ok: return "ok";
    case DisplayStatus::Timeout: return "timeout";
    case DisplayStatus::SidebandFailed: return "sideband failed";
    case DisplayStatus::NoSideband: return "no sideband";
    case DisplayStatus::InvalidArgument: return "invalid argument";
    case DisplayStatus::WrongState: return "wrong state";
    case DisplayStatus::WrongPlatform: return "wrong platform";
    case DisplayStatus::Refused: return "refused";
    case DisplayStatus::DeviceGone: return "device gone";
    case DisplayStatus::LinkFailed: return "link failed";
    case DisplayStatus::NotAvailable: return "not available";
  }
  return "unknown";
}

class DisplayIo {
 public:
  DisplayIo(driver::IRegisterSpace& mmio, driver::ITimeSource& time, const Chip& chip, const RegisterMap& map, Sideband* sideband)
      : mmio_(mmio), time_(time), chip_(chip), map_(map), sideband_(sideband) {}

  driver::IRegisterSpace& mmio() const { return mmio_; }
  driver::ITimeSource& time() const { return time_; }
  const Chip& chip() const { return chip_; }
  Platform platform() const { return chip_.platform; }
  const RegisterMap& map() const { return map_; }
  Sideband* sideband() const { return sideband_; }

  [[nodiscard]] uint32_t address(const reg::Reg& r, uint32_t index = 0, uint32_t element = 0) const { return map_.address(r, index, element); }
  [[nodiscard]] uint32_t read(const reg::Reg& r, uint32_t index = 0, uint32_t element = 0) const {
    return mmio_.read32(map_.address(r, index, element));
  }
  void write(const reg::Reg& r, uint32_t value, uint32_t index = 0, uint32_t element = 0) const {
    mmio_.write32(map_.address(r, index, element), value);
  }
  // Read, clear `clear`, set `set`, write. Returns the value written.
  uint32_t modify(const reg::Reg& r, uint32_t clear, uint32_t set, uint32_t index = 0) const {
    const uint32_t address = map_.address(r, index);
    const uint32_t value = (mmio_.read32(address) & ~clear) | set;
    mmio_.write32(address, value);
    return value;
  }
  // The posting read of section 6.1: makes sure the last write reached the hardware before a delay starts.
  void post(const reg::Reg& r, uint32_t index = 0) const { (void)mmio_.read32(map_.address(r, index)); }
  // Waits until (register & mask) == expected, polling every `interval_us` for up to `timeout_us`.
  [[nodiscard]] bool wait(const reg::Reg& r, uint32_t mask, uint32_t expected, uint64_t timeout_us, uint64_t interval_us, uint32_t index = 0,
                          uint32_t* last = nullptr) const {
    return mmio_.poll32(map_.address(r, index), mask, expected, time_, timeout_us, interval_us, last);
  }
  void delay_us(uint64_t us) const { time_.delay_us(us); }

 private:
  driver::IRegisterSpace& mmio_;
  driver::ITimeSource& time_;
  const Chip& chip_;
  const RegisterMap& map_;
  Sideband* sideband_;
};

// A sideband status as a display status.
[[nodiscard]] constexpr DisplayStatus from_sideband(SidebandStatus status) {
  return status == SidebandStatus::Ok ? DisplayStatus::Ok
                                      : (status == SidebandStatus::DeviceGone ? DisplayStatus::DeviceGone : DisplayStatus::SidebandFailed);
}

}  // namespace hardware::intel_display_legacy
