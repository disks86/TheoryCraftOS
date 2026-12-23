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

// Display power wells and power domains (docs/Hardware/Intel/DisplaySkylakeAndLater.md 15.1, the PowerWells companion through the
// generated IntelDisplaySklPowerWellTables.hpp).
//
// A function (a pipe, a port's lanes, an AUX channel, audio...) is a power domain; get(domain) switches on, in the list's order, every
// well that serves it, and put(domain) switches them off in reverse once their last user is gone. Wells are counted, domains are not.
//
//   main / DDI wells (hsw, icl_ddi):  PG1 waits for the PG0 fuses first (ADL-P: Wa_16013190616 before it); request bit 2i+1 in the
//                                     DRIVER register; the state bit 2i within 1 ms (or a fixed 600 µs); this gate's fuses; pipe
//                                     interrupts back. Off: pipe interrupts reset, request cleared, state waited for unless another
//                                     requester (BIOS, KVMR, DEBUG) keeps the well on.
//   AUX wells (icl_aux):              Ice Lake combo PHY lane enable and Wa #1178; Type-C TBT_IO selection, Ice Lake TC-cold exit,
//                                     version 12+ Dekel microcontroller health
//   TC_cold_off:                      pcode TGL_PCODE_TCCOLD block/unblock, 3 tries
//   xelpdp AUX:                       XELPDP_DP_AUX_CH_CTL power request (LT PHY: status poll; otherwise fixed delays)
//   PICA:                             XE2LPD_PICA_PW_CTL request/status
//   DC off:                           IntelDisplaySklDcStates (15.2)
//   Broxton DPIO common lanes:        the PHY's own init/uninit (12.6.2) through the hooks
//
// One mutex serialises all of it. Hooks are called with the mutex held and must not call back into this object. Not for interrupt
// context (the waits sleep).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDcStates.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDekel.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPcode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPowerWellTables.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_display_skl {

enum class [[nodiscard]] PowerWellStatus : uint8_t {
  Ok,
  Timeout,             // the state bit (or status, or fuse distribution) did not follow in time
  FuseTimeout,         // a power gate's fuse distribution did not finish
  PcodeFailed,         // TC-cold block/unblock or exit failed after its retries
  DcState,             // the DC-off well could not change the DC state (IntelDisplaySklDcStates said why)
  PhyFailed,           // a Broxton DPIO common lane well: the PHY init/uninit hook failed
  UnknownWell,         // no well of this name / id in the platform's list
  DeviceNotAnswering,  // a register read all-ones
};
const char* power_well_status_name(PowerWellStatus status);

// The PowerWells companion list a part uses.
[[nodiscard]] power::WellList well_list_of(const DisplayInfo& info);

class IPowerWellHooks {
 public:
  // Step 5 of the enable sequence: the interrupt registers of these pipes lost their contents; program them again (14.1).
  virtual void pipe_interrupts_restore(uint8_t pipe_mask) = 0;
  // Before a well with pipe interrupts goes off.
  virtual void pipe_interrupts_reset(uint8_t pipe_mask) = 0;
  // A well with has_vga came on: disable the VGA plane again (12.16.9).
  virtual void vga_disable() = 0;
  // Broxton/Gemini Lake DPIO common lane well `phy` (0 = A, 1 = BC / B, 2 = C) on or off: initialise / uninitialise the PHY (12.6.2).
  [[nodiscard]] virtual bool dpio_common_power(uint8_t phy, bool on) = 0;
  // Whether that PHY's common lane is powered and initialised now (read-out and sanitize).
  virtual bool dpio_common_enabled(uint8_t phy) = 0;
  // Wa #1178: whether AUX channel `aux_ch` drives an eDP panel (from the VBT).
  virtual bool aux_drives_edp(uint8_t aux_ch) = 0;
  // Ice Lake: whether the Type-C port `tc_port` (TC1 = 0) is wired as a legacy (non-Type-C connector) port, which needs a TC-cold exit
  // before its AUX well (12.7).
  virtual bool tc_port_legacy(uint8_t tc_port) = 0;

 protected:
  ~IPowerWellHooks() = default;
};

class IntelDisplaySklPowerWells {
 public:
  static constexpr uint32_t kMainBios = 0x45400, kMainDriver = 0x45404, kMainKvmr = 0x45408, kMainDebug = 0x4540C;
  static constexpr uint32_t kAuxBios = 0x45440, kAuxDriver = 0x45444, kAuxDebug = 0x4544C;
  static constexpr uint32_t kDdiBios = 0x45450, kDdiDriver = 0x45454, kDdiDebug = 0x4545C;
  static constexpr uint32_t kFuseStatus = 0x42000;
  static constexpr uint64_t kStateTimeoutUs = 1'000, kFixedEnableDelayUs = 600, kFuseTimeoutUs = 1'000;
  static constexpr uint64_t kLtAuxEnableUs = 2'000, kLtAuxDisableUs = 1'000, kAuxEnableDelayUs = 600, kAuxDisableDelayUs = 10;
  static constexpr uint64_t kPicaTimeoutUs = 1'000, kDekelHealthTimeoutUs = 1'000, kDekelHealthIntervalUs = 100;
  static constexpr uint32_t kTcColdTries = 3;
  static constexpr uint64_t kTcColdRetryUs = 1'000, kTcColdSettleUs = 1'000;
  static constexpr uint32_t kMaxWells = 48;

  // `dekel` is used on versions 12-13 for the Type-C AUX health check. `dc` is the DC state machine behind the DC-off well.
  IntelDisplaySklPowerWells(driver::IRegisterSpace& registers, driver::ITimeSource& time, const DisplayInfo& info, IntelDisplaySklPcode& pcode,
                            IntelDisplaySklDekel& dekel, IntelDisplaySklDcStates& dc, IPowerWellHooks& hooks);

  ArrayView<const power::WellDesc> wells() const { return wells_; }
  // Index of a well in wells() by fixed id or name; -1 when the list has none.
  [[nodiscard]] int find(power::WellId id) const;
  [[nodiscard]] int find(const char* name) const;
  // Whether any well of the list serves the domain (a domain no well serves is always available: the always-on well).
  [[nodiscard]] bool domain_switched(power::Domain domain) const;

  // A user of `domain`: every well serving it is on when Ok is returned. On failure the wells switched on by this call are off again.
  [[nodiscard]] PowerWellStatus get(power::Domain domain);
  // Drops a user. The first failure to switch a well off is returned; the others are still switched off.
  PowerWellStatus put(power::Domain domain);
  // Users of a well (index into wells()).
  uint32_t users(uint32_t well) const;

  // The core sequences (7.1) switch PW1, MISC_IO and PICA themselves, outside the counting: on/off of one well by index.
  [[nodiscard]] PowerWellStatus enable_well(uint32_t well);
  [[nodiscard]] PowerWellStatus disable_well(uint32_t well);
  // Whether a well is on as the driver sees it: its DRIVER request and its state bit (Skylake class PW1/MISC_IO: a BIOS request too).
  [[nodiscard]] bool hardware_enabled(uint32_t well);

  // 15.1 take-over at load: every request bit set in a BIOS register moves to the DRIVER register.
  void take_over_bios_requests();
  // 15.3: switches off every well that is on without a user (firmware left it on), always-on wells excepted. Returns the first failure.
  PowerWellStatus sanitize();

  // The AUX control register of a channel on version 14+ (A 0, B 1, C 2, USBC1 3 ... USBC4 6).
  [[nodiscard]] uint32_t xelpdp_aux_ctl(uint8_t aux_ch) const;
  // How often a Type-C AUX well came on without the Dekel microcontroller reporting health within 1 ms (a warning, as 15.1 treats it).
  uint32_t dekel_not_ready() const { return dekel_not_ready_; }
  // How often the Ice Lake TC-cold exit failed after its retries (the AUX well was still requested, as 15.1 says).
  uint32_t tc_cold_exit_failures() const { return tc_cold_exit_failures_; }

 private:
  struct Group {
    uint32_t bios, driver, kvmr, debug;   // 0: the group has no such register
  };
  Group group_of(const power::WellDesc& well) const;
  PowerWellStatus enable_locked(uint32_t well);
  PowerWellStatus disable_locked(uint32_t well);
  bool enabled_locked(uint32_t well);
  PowerWellStatus request_on(const power::WellDesc& well);
  PowerWellStatus request_off(const power::WellDesc& well);
  PowerWellStatus wait_fuses(uint32_t power_gate);
  uint32_t power_gate_of(const power::WellDesc& well) const;
  PowerWellStatus aux_on(const power::WellDesc& well);
  PowerWellStatus aux_off(const power::WellDesc& well);
  PowerWellStatus tc_cold(bool block);
  bool aux_is_tc(const power::WellDesc& well, uint8_t* tc_port, uint8_t* aux_ch) const;

  driver::IRegisterSpace& r_;
  driver::ITimeSource& time_;
  DisplayInfo info_;
  IntelDisplaySklPcode& pcode_;
  IntelDisplaySklDekel& dekel_;
  IntelDisplaySklDcStates& dc_;
  IPowerWellHooks& hooks_;
  ArrayView<const power::WellDesc> wells_;
  mutable kernel::Mutex mutex_;
  uint32_t count_[kMaxWells] = {};
  uint32_t dekel_not_ready_ = 0;
  uint32_t tc_cold_exit_failures_ = 0;
};

}  // namespace hardware::intel_display_skl
