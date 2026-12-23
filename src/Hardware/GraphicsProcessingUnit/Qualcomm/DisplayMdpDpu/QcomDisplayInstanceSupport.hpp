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

// What the unit's driver instances share (QcomDisplayRegistration.cpp for the DPU binding, QcomDisplayMdpInstance.cpp for the MDP5 and
// MDP4 bindings):
//   FirmwareResources  every resource left as the firmware set it, for a platform without a clock driver (services.resources null);
//   RegisterWindows    the register windows of one instance, each mapped through driver_register_space() (the machine's MMIO, or the
//                      register-space source of a test board), kept in fixed storage for the instance's lifetime;
//   RoutineGate        keeps the interrupt routines away from the registers while suspend() or release() turns the clocks off.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"

namespace hardware::qcom_display {

// An interrupt routine may already be past its "ready" check when suspend() turns the GDSC and clocks off; a register read of an
// unclocked MDSS block does not answer (the bus hangs or aborts), so a flag alone is not enough. A routine enters the gate before its
// first register access and leaves after its last; close() shuts the gate and returns once no routine is inside, so the caller may then
// power the blocks down. Lock-free on the routine side (interrupt context, any core). enter() raises the count and then reads the gate,
// close() shuts the gate and then reads the count, both sequentially consistent, so one of the two always sees the other.
class RoutineGate {
 public:
  [[nodiscard]] bool enter() {
    __atomic_add_fetch(&inside_, 1, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&open_, __ATOMIC_SEQ_CST)) return true;
    leave();
    return false;
  }
  void leave() { __atomic_sub_fetch(&inside_, 1, __ATOMIC_RELEASE); }
  void open() { __atomic_store_n(&open_, true, __ATOMIC_SEQ_CST); }
  // Not from a routine. Waits in 1 us steps: a routine is short (registers and atomics only).
  void close(driver::ITimeSource& time) {
    __atomic_store_n(&open_, false, __ATOMIC_SEQ_CST);
    while (__atomic_load_n(&inside_, __ATOMIC_SEQ_CST) != 0) time.delay_us(1);
  }
  bool is_open() const { return __atomic_load_n(&open_, __ATOMIC_ACQUIRE); }
  uint32_t inside() const { return __atomic_load_n(&inside_, __ATOMIC_ACQUIRE); }

 private:
  uint32_t inside_ = 0;
  bool open_ = false;
};

// Enters `gate` for the lifetime of the guard; `entered()` says whether the routine may touch the registers.
class RoutineGuard {
 public:
  explicit RoutineGuard(RoutineGate& gate) : gate_(gate), entered_(gate.enter()) {}
  ~RoutineGuard() {
    if (entered_) gate_.leave();
  }
  RoutineGuard(const RoutineGuard&) = delete;
  RoutineGuard& operator=(const RoutineGuard&) = delete;
  bool entered() const { return entered_; }

 private:
  RoutineGate& gate_;
  bool entered_;
};

class FirmwareResources final : public driver::IResourceControl {
 public:
  driver::ResourceStatus clock_enable(const driver::PlatformDevice&, StringView) override { return driver::ResourceStatus::Unsupported; }
  driver::ResourceStatus clock_disable(const driver::PlatformDevice&, StringView) override { return driver::ResourceStatus::Unsupported; }
  driver::ResourceStatus clock_set_rate(const driver::PlatformDevice&, StringView, uint64_t) override { return driver::ResourceStatus::Unsupported; }
  uint64_t clock_rate(const driver::PlatformDevice&, StringView) override { return 0; }
  driver::ResourceStatus reset_assert(const driver::PlatformDevice&, StringView) override { return driver::ResourceStatus::Unsupported; }
  driver::ResourceStatus reset_release(const driver::PlatformDevice&, StringView) override { return driver::ResourceStatus::Unsupported; }
  driver::ResourceStatus supply_enable(const driver::PlatformDevice&, StringView) override { return driver::ResourceStatus::Unsupported; }
  driver::ResourceStatus supply_disable(const driver::PlatformDevice&, StringView) override { return driver::ResourceStatus::Unsupported; }
  driver::ResourceStatus supply_set_voltage(const driver::PlatformDevice&, StringView, uint32_t, uint32_t) override {
    return driver::ResourceStatus::Unsupported;
  }
  driver::ResourceStatus power_on(const driver::PlatformDevice&, StringView) override { return driver::ResourceStatus::Unsupported; }
  driver::ResourceStatus power_off(const driver::PlatformDevice&, StringView) override { return driver::ResourceStatus::Unsupported; }
  driver::ResourceStatus set_bandwidth(const driver::PlatformDevice&, StringView, uint32_t, uint32_t) override {
    return driver::ResourceStatus::Unsupported;
  }
  driver::ResourceStatus set_operating_point(const driver::PlatformDevice&, uint64_t, uint32_t) override {
    return driver::ResourceStatus::Unsupported;
  }
};

class RegisterWindows {
 public:
  static constexpr uint32_t kWindows = 16;

  explicit RegisterWindows(const driver::DriverServices& services) : services_(services) {}
  RegisterWindows(const RegisterWindows&) = delete;
  RegisterWindows& operator=(const RegisterWindows&) = delete;

  // The window of `range`, or null when it cannot be mapped or every slot is taken.
  driver::IRegisterSpace* map(const driver::PlatformRange& range) { return map(range.base, range.bytes); }
  driver::IRegisterSpace* map(uint64_t base, uint64_t bytes) {
    if (used_ >= kWindows) [[unlikely]] return nullptr;
    return driver::driver_register_space(services_, base, bytes, storage_[used_++]);
  }
  // Forgets every window (after everything that used them is gone).
  void reset() { used_ = 0; }

 private:
  const driver::DriverServices& services_;
  driver::MmioRegisterSpace storage_[kWindows];
  uint32_t used_ = 0;
};

}  // namespace hardware::qcom_display
