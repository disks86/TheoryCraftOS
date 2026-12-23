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

// Power, clock and reset of V3D on the Raspberry Pi (docs/Hardware/Broadcom/VideoCoreIV.md sections 4, 8 and 15).
//
// Two paths exist, and Raspberry Pi devicetrees use both at once: the firmware switches the V3D power domain (SET_DOMAIN_STATE, firmware domain 11)
// and the V3D clock (clock 5) through the mailbox, while the reset line `<&pm BCM2835_RESET_V3D>` belongs to the PM block, whose "reset" is the V3D
// sub-domain switched off and on again with the ASB bridges stopped around it. On a tree without the firmware power driver the PM block also does the
// power domain (GRAFX, then the V3D sub-domain).
//
// Vc4V3dPmBlock is the PM block and the ASB bridges, Vc4V3dFirmware the mailbox side, and Vc4V3dPower puts them together as the unit's own
// driver::IResourceControl, used when the platform lends none (DriverServices::resources null): the device's only power domain (""), its only clock
// ("") and its only reset ("") by the names the binding gives them. A Cygnus has no PM block and no firmware; its clock and power are the platform's.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/Platform/RaspberryPi/VcMailbox.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::vc4_v3d {

// The V3D clock as the PM sequences switch it (the firmware's clock 5 on the Pi).
class IV3dClock {
 public:
  [[nodiscard]] virtual driver::ResourceStatus enable() = 0;
  [[nodiscard]] virtual driver::ResourceStatus disable() = 0;

 protected:
  constexpr IV3dClock() = default;
  ~IV3dClock() = default;
};

// The PM block's GRAFX domain and V3D sub-domain, and the ASB bridges in front of V3D (section 15). Every PM and ASB write is a read-modify-write
// with the password 0x5a000000 in bits 31:24. Not synchronized: Vc4V3dPower serializes the calls.
class Vc4V3dPmBlock {
 public:
  static constexpr uint64_t kPowerGoodTimeoutUs = 3;   // per inrush step
  static constexpr uint64_t kRepairTimeoutUs = 1;
  static constexpr uint64_t kBridgeTimeoutUs = 100;
  static constexpr uint64_t kResetPulseUs = 1;         // the clock is run this long to let the reset propagate
  static constexpr uint64_t kPmWindowBytes = 0x114, kAsbWindowBytes = 0x24;

  enum class Status : uint8_t { Ok, PowerTimeout, RepairTimeout, BridgeTimeout, ClockFailed };
  static const char* status_name(Status status);

  Vc4V3dPmBlock(driver::IRegisterSpace& pm, driver::IRegisterSpace& asb, driver::ITimeSource& time) : pm_(pm), asb_(asb), time_(time) {}

  // ASB BRDG_ID reads "brdg": the bridge block is where it is said to be.
  [[nodiscard]] bool bridge_present();

  // GRAFX on (steps 1 to 5): nothing to do if POWUP is already set (the firmware left it on; then grafx_off() leaves it on too). Every inrush
  // setting 0..3 is stepped through with its 3 us POWOK poll, as Linux does, and success is judged after the last. A failure undoes what was done.
  [[nodiscard]] Status grafx_on();
  // ISFUNC, then ISPOW, then POWUP cleared; only if grafx_on() switched the domain on.
  void grafx_off();
  bool grafx_powered();

  // The V3D sub-domain: on = clock pulse of 1 us, V3DRSTN set, clock on, the master then the slave bridge released (each ACK clear within 100 us).
  // A failure stops the released bridges again, turns the clock off and clears V3DRSTN. Off = the slave then the master bridge stopped (ACK set
  // within 100 us each), clock off, V3DRSTN cleared; a bridge that does not acknowledge is reported, and the rest of the sequence still runs (the
  // block is going down either way).
  [[nodiscard]] Status v3d_on(IV3dClock& clock);
  [[nodiscard]] Status v3d_off(IV3dClock& clock);
  // The reset line: the sub-domain off, then on.
  [[nodiscard]] Status reset(IV3dClock& clock);
  // The reset reads as asserted while V3DRSTN is 0.
  bool reset_asserted();

 private:
  uint32_t pm_read();
  void pm_write(uint32_t value);
  void pm_update(uint32_t mask, uint32_t value);
  void asb_update(uint32_t offset, uint32_t mask, uint32_t value);
  [[nodiscard]] bool bridge_release(uint32_t offset);
  [[nodiscard]] bool bridge_stop(uint32_t offset);

  driver::IRegisterSpace& pm_;
  driver::IRegisterSpace& asb_;
  driver::ITimeSource& time_;
  bool grafx_switched_on_ = false;
};

// The firmware's side (section 8): the power-domain interface and the V3D clock.
class Vc4V3dFirmware {
 public:
  static constexpr uint32_t kTagGetDomainState = 0x00030030, kTagSetDomainState = 0x00038030;
  static constexpr uint32_t kDomainV3d = 11;       // RPI_POWER_DOMAIN_V3D (10) + 1
  static constexpr uint32_t kDomainArm = 23;       // the probe: RPI_POWER_DOMAIN_ARM (22) + 1
  static constexpr uint32_t kProbeState = 0xffffffff;
  static constexpr uint32_t kClockV3d = 5;

  explicit Vc4V3dFirmware(VcMailbox& mailbox) : mailbox_(mailbox) {}

  // GET_DOMAIN_STATE(23, 0xffffffff): the interface exists only if the call works and the state comes back changed (an old firmware skips unknown
  // tags without an error). Asked once; later calls give the first answer.
  bool domains_available();
  // SET_DOMAIN_STATE(11, on): false without the interface, if the call fails, or if the answer is for another domain or another state.
  [[nodiscard]] bool set_domain(bool on);
  // SET_CLOCK_STATE(5, on), checked as the answer says (id 5, "does not exist" clear, the state asked for).
  [[nodiscard]] bool set_clock(bool on);
  [[nodiscard]] bool clock_rate(uint32_t* hz);
  [[nodiscard]] bool max_clock_rate(uint32_t* hz);
  [[nodiscard]] bool min_clock_rate(uint32_t* hz);
  // SET_CLOCK_RATE(5, hz, skip-turbo 0); the rate set comes back.
  [[nodiscard]] bool set_clock_rate(uint32_t hz, uint32_t* actual_hz);

 private:
  [[nodiscard]] bool get_clock(uint32_t tag, uint32_t* hz);
  VcMailbox& mailbox_;
  bool probed_ = false;
  bool available_ = false;
};

// The unit's IResourceControl for the V3D node. Either part may be absent: without a mailbox there is no clock and no firmware domain (the power
// domain then comes from the PM block, which needs the clock too, so it answers Unsupported); without the PM block there is no reset (NotFound) and
// the power domain must come from the firmware. Enables are counted; a domain or clock is switched off only by the call that brings its count to 0,
// and only if this object switched it on. Thread-safe.
class Vc4V3dPower final : public driver::IResourceControl {
 public:
  struct Parts {
    Vc4V3dPmBlock* pm = nullptr;
    Vc4V3dFirmware* firmware = nullptr;
  };
  explicit Vc4V3dPower(const Parts& parts) : parts_(parts), clock_(*this) {}

  // What the power domain was switched with.
  enum class DomainPath : uint8_t { None, Firmware, PmBlock };
  DomainPath domain_path() const { return path_; }

  driver::ResourceStatus clock_enable(const driver::PlatformDevice& device, StringView name) override;
  driver::ResourceStatus clock_disable(const driver::PlatformDevice& device, StringView name) override;
  driver::ResourceStatus clock_set_rate(const driver::PlatformDevice& device, StringView name, uint64_t hertz) override;
  uint64_t clock_rate(const driver::PlatformDevice& device, StringView name) override;
  driver::ResourceStatus reset_assert(const driver::PlatformDevice& device, StringView name) override;
  driver::ResourceStatus reset_release(const driver::PlatformDevice& device, StringView name) override;
  driver::ResourceStatus supply_enable(const driver::PlatformDevice& device, StringView name) override;
  driver::ResourceStatus supply_disable(const driver::PlatformDevice& device, StringView name) override;
  driver::ResourceStatus supply_set_voltage(const driver::PlatformDevice& device, StringView name, uint32_t min_microvolts, uint32_t max_microvolts) override;
  driver::ResourceStatus power_on(const driver::PlatformDevice& device, StringView name) override;
  driver::ResourceStatus power_off(const driver::PlatformDevice& device, StringView name) override;
  driver::ResourceStatus set_bandwidth(const driver::PlatformDevice& device, StringView path, uint32_t average_kbps, uint32_t peak_kbps) override;
  driver::ResourceStatus set_operating_point(const driver::PlatformDevice& device, uint64_t hertz, uint32_t microvolts) override;

  uint32_t power_count() const { return power_count_; }
  uint32_t clock_count() const { return clock_count_; }

 private:
  // The clock as the PM sequences switch it: the firmware clock, uncounted (the sequences pulse it).
  class FirmwareClock final : public IV3dClock {
   public:
    explicit FirmwareClock(Vc4V3dPower& power) : power_(power) {}
    driver::ResourceStatus enable() override;
    driver::ResourceStatus disable() override;

   private:
    Vc4V3dPower& power_;
  };

  static driver::ResourceStatus from_pm(Vc4V3dPmBlock::Status status);
  Parts parts_;
  FirmwareClock clock_;
  kernel::Mutex mutex_;
  uint32_t power_count_ = 0;
  uint32_t clock_count_ = 0;
  DomainPath path_ = DomainPath::None;
};

}  // namespace hardware::vc4_v3d
