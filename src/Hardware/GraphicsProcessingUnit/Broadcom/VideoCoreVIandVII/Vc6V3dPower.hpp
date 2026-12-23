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

// The V3D power domain, reset and clock on the Raspberry Pi 4 and 5, as an IResourceControl the unit uses when the platform lends none
// (docs/Hardware/Broadcom/VideoCoreVIandVII.md sections 4 and 15.1; the PM block's GRAFX sequence is docs/Hardware/Broadcom/VideoCoreIV.md
// section 15).
//
//   power_on(v3d, "")    GRAFX parent switch where Linux runs it (BCM2712; on BCM2711 the firmware owns it), then the V3D sub-domain: the clock
//                        pulse that lets the reset propagate, V3DRSTN, the clock, the ASB master and slave bridges (BCM2711 only).
//   power_off(v3d, "")   the sub-domain off (slave then master bridge stop, clock off, V3DRSTN clear); the parent off only if this object switched
//                        it on.
//   reset_assert/release the PM block's V3D reset: the sub-domain off, then on (only while the domain is on).
//   clock_*              the V3D clock (firmware clock 5) through an IVc6V3dClock; without one the clock is the firmware's (Unsupported).
//
// Every PM and ASB write carries the 0x5a000000 password in bits 31:24 and is a read-modify-write. Enables are counted. Not locked: the device
// serializes its power calls.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"

namespace hardware::vc6_v3d {

// The V3D clock as its owner switches it (on the Raspberry Pi: the VideoCore firmware, clock id 5, through the mailbox).
class IVc6V3dClock {
 public:
  [[nodiscard]] virtual driver::ResourceStatus set_enabled(bool on) = 0;
  [[nodiscard]] virtual driver::ResourceStatus set_rate(uint64_t hertz) = 0;
  virtual uint64_t rate() = 0;   // 0 when unknown

 protected:
  constexpr IVc6V3dClock() = default;
  ~IVc6V3dClock() = default;
};

namespace pm {
// The PM block (VideoCoreIV.md section 15) and the ASB bridge registers of section 4.
inline constexpr uint32_t kPassword = 0x5a000000u;
inline constexpr uint32_t kGrafx2711 = 0x10c, kGrafx2712 = 0x304;   // where V3DRSTN is written
inline constexpr uint32_t kGrafxSwitch = 0x10c;                      // the GRAFX power switch (both chips)
inline constexpr uint32_t kPowup = 1u << 0, kPowok = 1u << 1, kIspow = 1u << 2, kMemrep = 1u << 3, kMrdone = 1u << 4, kIsfunc = 1u << 5,
                          kV3dRstn = 1u << 6;
inline constexpr uint32_t kInrushShift = 13, kInrushMask = 3u << 13;
inline constexpr uint32_t kAsbV3dSlave = 0x08, kAsbV3dMaster = 0x0c, kAsbBridgeId = 0x20;
inline constexpr uint32_t kAsbReqStop = 1u << 0, kAsbAck = 1u << 1;
inline constexpr uint32_t kBridgeIdValue = 0x62726467u;   // "brdg"
inline constexpr uint64_t kAsbTimeoutUs = 100, kPowokTimeoutUs = 3, kMrdoneTimeoutUs = 1, kResetPropagateUs = 1;
}  // namespace pm

class Vc6V3dPmPower final : public driver::IResourceControl {
 public:
  struct Registers {
    driver::IRegisterSpace* pm = nullptr;           // the `pm` window (required)
    driver::IRegisterSpace* asb = nullptr;          // the `asb` window: its BRDG_ID identifies the bridge block (BCM2711)
    driver::IRegisterSpace* rpivid_asb = nullptr;   // the `rpivid_asb` window: the V3D ASB registers (BCM2711)
    bool bcm2712 = false;                           // V3DRSTN in PM_GRAFX_2712 (0x304), no ASB
  };

  // `clock` may be null: the V3D clock is then left as the firmware set it.
  Vc6V3dPmPower(const Registers& registers, driver::ITimeSource& time, IVc6V3dClock* clock) : regs_(registers), time_(time), clock_(clock) {}

  enum class Step : uint8_t { None, NoRegisters, BridgeId, GrafxPowok, GrafxMemoryRepair, MasterBridge, SlaveBridge, Clock, NotOn };
  // Which step the last failed call stopped at.
  Step failed_step() const { return failed_; }
  static const char* step_name(Step step);
  bool domain_on() const { return domain_count_ != 0; }
  bool switched_parent() const { return switched_parent_; }
  bool clock_assumed() const { return clock_ == nullptr; }
  // V3DRSTN from the register the sub-domain writes (section 16: Linux reads 0x10c on BCM2712 too).
  bool in_reset();

  driver::ResourceStatus clock_enable(const driver::PlatformDevice& device, StringView name) override;
  driver::ResourceStatus clock_disable(const driver::PlatformDevice& device, StringView name) override;
  driver::ResourceStatus clock_set_rate(const driver::PlatformDevice& device, StringView name, uint64_t hertz) override;
  uint64_t clock_rate(const driver::PlatformDevice& device, StringView name) override;
  driver::ResourceStatus reset_assert(const driver::PlatformDevice& device, StringView name) override;
  driver::ResourceStatus reset_release(const driver::PlatformDevice& device, StringView name) override;
  driver::ResourceStatus supply_enable(const driver::PlatformDevice&, StringView) override { return driver::ResourceStatus::NotFound; }
  driver::ResourceStatus supply_disable(const driver::PlatformDevice&, StringView) override { return driver::ResourceStatus::NotFound; }
  driver::ResourceStatus supply_set_voltage(const driver::PlatformDevice&, StringView, uint32_t, uint32_t) override { return driver::ResourceStatus::NotFound; }
  driver::ResourceStatus power_on(const driver::PlatformDevice& device, StringView name) override;
  driver::ResourceStatus power_off(const driver::PlatformDevice& device, StringView name) override;
  driver::ResourceStatus set_bandwidth(const driver::PlatformDevice&, StringView, uint32_t, uint32_t) override { return driver::ResourceStatus::NotFound; }
  // The V3D node has no operating-point table and Linux never changes the rate (section 15.5).
  driver::ResourceStatus set_operating_point(const driver::PlatformDevice&, uint64_t, uint32_t) override { return driver::ResourceStatus::Unsupported; }

 private:
  uint32_t grafx() const { return regs_.bcm2712 ? pm::kGrafx2712 : pm::kGrafx2711; }
  driver::IRegisterSpace* v3d_asb() const { return regs_.bcm2712 ? nullptr : regs_.rpivid_asb; }
  void pm_update(uint32_t offset, uint32_t clear, uint32_t set);
  void asb_update(uint32_t offset, uint32_t clear, uint32_t set);
  [[nodiscard]] driver::ResourceStatus clock_on();
  void clock_off();
  [[nodiscard]] driver::ResourceStatus fail(Step step, driver::ResourceStatus status) {
    failed_ = step;
    return status;
  }
  [[nodiscard]] driver::ResourceStatus grafx_on();
  void grafx_off();
  [[nodiscard]] driver::ResourceStatus subdomain_on();
  [[nodiscard]] driver::ResourceStatus subdomain_off();
  [[nodiscard]] driver::ResourceStatus device_clock(bool on);

  Registers regs_;
  driver::ITimeSource& time_;
  IVc6V3dClock* clock_;
  uint32_t domain_count_ = 0;
  uint32_t clock_count_ = 0;        // all users of the V3D clock: the sequence's own enable and the device's
  uint32_t device_clock_count_ = 0; // clock_enable() calls of the device
  bool switched_parent_ = false;
  bool held_in_reset_ = false;      // between reset_assert and reset_release
  Step failed_ = Step::None;
};

}  // namespace hardware::vc6_v3d
