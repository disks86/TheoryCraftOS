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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacySideband.hpp"

namespace hardware::intel_display_legacy {

namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
// Poll steps: the IOSF doorbell is a busy-wait (section 6.2), SBI and pcode answer in microseconds to milliseconds.
constexpr uint64_t kIosfPollUs = 2;
constexpr uint64_t kSbiPollUs = 10;
constexpr uint64_t kPcodePollUs = 10;

// Waits until (register & mask) == 0. DeviceGone as soon as the register reads all-ones (no mailbox register can: their top bits are
// reserved or zero while idle).
SidebandStatus wait_clear(driver::IRegisterSpace& mmio, driver::ITimeSource& time, uint32_t offset, uint32_t mask, uint64_t timeout_us,
                          uint64_t interval_us, SidebandStatus on_timeout, uint32_t* last) {
  bool gone = false;
  const bool done = driver::IRegisterSpace::poll(time, timeout_us, interval_us, [&] {
    const uint32_t value = mmio.read32(offset);
    if (last) *last = value;
    gone = value == kAllOnes;
    return gone || (value & mask) == 0;
  });
  if (gone) [[unlikely]] return SidebandStatus::DeviceGone;
  if (!done) [[unlikely]] return on_timeout;
  return SidebandStatus::Ok;
}

class CStateScope {
 public:
  CStateScope(ICStateGuard* guard, bool needed) : guard_(needed ? guard : nullptr) {
    if (guard_) guard_->enter();
  }
  ~CStateScope() {
    if (guard_) guard_->leave();
  }
  CStateScope(const CStateScope&) = delete;
  CStateScope& operator=(const CStateScope&) = delete;

 private:
  ICStateGuard* guard_;
};

}  // namespace

// --- IOSF (section 6.2)

SidebandStatus Sideband::iosf_locked(const IosfUnit& unit, bool write, uint32_t address, uint32_t* value) {
  const CStateScope cstate(cstate_guard_, unit.port == iosf::kPunit.port);
  SidebandStatus status = wait_clear(mmio_, time_, iosf::kDoorbell, iosf::kBusy, iosf::kIdleTimeoutUs, kIosfPollUs, SidebandStatus::Busy, nullptr);
  if (status != SidebandStatus::Ok) [[unlikely]] return status;
  mmio_.write32(iosf::kAddress, address);
  mmio_.write32(iosf::kData, write ? *value : 0);
  mmio_.write32(iosf::kDoorbell, iosf::doorbell(write ? unit.write_opcode : unit.read_opcode, unit.port));
  status = wait_clear(mmio_, time_, iosf::kDoorbell, iosf::kBusy, iosf::kCompletionTimeoutUs, kIosfPollUs, SidebandStatus::Timeout, nullptr);
  if (status != SidebandStatus::Ok) [[unlikely]] return status;
  if (!write) *value = mmio_.read32(iosf::kData);
  return SidebandStatus::Ok;
}

SidebandStatus Sideband::iosf_read(const IosfUnit& unit, uint32_t address, uint32_t* value) {
  kernel::ScopedMutex guard(iosf_lock_);
  uint32_t result = 0;
  const SidebandStatus status = iosf_locked(unit, false, address, &result);
  *value = status == SidebandStatus::Ok ? result : 0;
  return status;
}

SidebandStatus Sideband::iosf_write(const IosfUnit& unit, uint32_t address, uint32_t value) {
  kernel::ScopedMutex guard(iosf_lock_);
  return iosf_locked(unit, true, address, &value);
}

SidebandStatus Sideband::iosf_update(const IosfUnit& unit, uint32_t address, uint32_t mask, uint32_t bits) {
  kernel::ScopedMutex guard(iosf_lock_);
  uint32_t value = 0;
  const SidebandStatus status = iosf_locked(unit, false, address, &value);
  if (status != SidebandStatus::Ok) [[unlikely]] return status;
  value = (value & ~mask) | (bits & mask);
  return iosf_locked(unit, true, address, &value);
}

// --- SBI (section 6.3)

SidebandStatus Sideband::sbi_locked(sbi::Destination destination, bool write, uint16_t offset, uint32_t* value) {
  SidebandStatus status = wait_clear(mmio_, time_, sbi::kControlStatus, 1u, sbi::kTimeoutUs, kSbiPollUs, SidebandStatus::Busy, nullptr);
  if (status != SidebandStatus::Ok) [[unlikely]] return status;
  mmio_.write32(sbi::kAddress, uint32_t{offset} << 16);
  mmio_.write32(sbi::kData, write ? *value : 0);
  mmio_.write32(sbi::kControlStatus, sbi::control(destination, write));
  uint32_t last = 0;
  status = wait_clear(mmio_, time_, sbi::kControlStatus, 1u, sbi::kTimeoutUs, kSbiPollUs, SidebandStatus::Timeout, &last);
  if (status != SidebandStatus::Ok) [[unlikely]] return status;
  if (((last >> 1) & 0x3) == 1) [[unlikely]] return SidebandStatus::Failed;   // SBI_RESPONSE_FAIL
  if (!write) *value = mmio_.read32(sbi::kData);
  return SidebandStatus::Ok;
}

SidebandStatus Sideband::sbi_read(sbi::Destination destination, uint16_t offset, uint32_t* value) {
  kernel::ScopedMutex guard(sbi_lock_);
  uint32_t result = 0;
  const SidebandStatus status = sbi_locked(destination, false, offset, &result);
  *value = status == SidebandStatus::Ok ? result : 0;
  return status;
}

SidebandStatus Sideband::sbi_write(sbi::Destination destination, uint16_t offset, uint32_t value) {
  kernel::ScopedMutex guard(sbi_lock_);
  return sbi_locked(destination, true, offset, &value);
}

SidebandStatus Sideband::sbi_update(sbi::Destination destination, uint16_t offset, uint32_t mask, uint32_t bits) {
  kernel::ScopedMutex guard(sbi_lock_);
  uint32_t value = 0;
  const SidebandStatus status = sbi_locked(destination, false, offset, &value);
  if (status != SidebandStatus::Ok) [[unlikely]] return status;
  value = (value & ~mask) | (bits & mask);
  return sbi_locked(destination, true, offset, &value);
}

// --- Pcode (section 6.4)

SidebandStatus Sideband::pcode_locked(uint8_t command, uint32_t* data, uint8_t* error, uint64_t timeout_us) {
  if (error) *error = 0;
  SidebandStatus status = wait_clear(mmio_, time_, pcode::kMailbox, pcode::kReady, timeout_us, kPcodePollUs, SidebandStatus::Busy, nullptr);
  if (status != SidebandStatus::Ok) [[unlikely]] return status;
  mmio_.write32(pcode::kData0, *data);
  mmio_.write32(pcode::kData1, 0);
  mmio_.write32(pcode::kMailbox, pcode::kReady | command);
  uint32_t last = 0;
  status = wait_clear(mmio_, time_, pcode::kMailbox, pcode::kReady, timeout_us, kPcodePollUs, SidebandStatus::Timeout, &last);
  if (status != SidebandStatus::Ok) [[unlikely]] return status;
  const uint8_t code = static_cast<uint8_t>(last & 0xFF);
  if (error) *error = code;
  if (code != 0) [[unlikely]] return SidebandStatus::Failed;
  *data = mmio_.read32(pcode::kData0);
  return SidebandStatus::Ok;
}

SidebandStatus Sideband::pcode_write(uint8_t command, uint32_t data, uint8_t* error, uint64_t timeout_us) {
  kernel::ScopedMutex guard(pcode_lock_);
  uint32_t value = data;
  return pcode_locked(command, &value, error, timeout_us);
}

SidebandStatus Sideband::pcode_read(uint8_t command, uint32_t* data, uint8_t* error, uint64_t timeout_us) {
  kernel::ScopedMutex guard(pcode_lock_);
  uint32_t value = *data;
  const SidebandStatus status = pcode_locked(command, &value, error, timeout_us);
  *data = status == SidebandStatus::Ok ? value : 0;
  return status;
}

}  // namespace hardware::intel_display_legacy
