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

// Type-C ports of display versions 11 and later (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.7): the three modes (legacy, DP-alt,
// TBT-alt), the live status that selects one, the FIA registers (modular or not), TC-cold blocking per platform, PHY ownership with
// the connect and disconnect sequences of each version (11-12 FIA, 13 DDI_BUF_CTL with TCSS_DDI_STATUS, 14+ TCSS power request and
// the version 30 TCSS display mailbox), the maximum lane count (the FIA lane assignment or the pin assignment), the main-link lane
// enables of DFLEXDPMLE1, the read-out of the firmware's state at load, the VBT legacy-flag fix and the link reset.
//
//   live status          11-12: PORT_TX_DFLEXDPSP [idx*8+5] DP-alt, [idx*8+6] TBT; 13: GEN11_DE_HPD_ISR [16+tc] / [tc];
//                        14+: PICAINTERRUPT_ISR [16+tc] / [tc]; legacy: SDEISR (14+: only for a VBT legacy port). An all-ones read
//                        (TC-cold, a gone device) contributes nothing.
//   mode choice          the highest live bit (legacy > DP-alt > TBT); none: legacy for a VBT legacy port, else TBT.
//   TC-cold              11: legacy ports hold the port's AUX domain, others nothing; 12 and 14+: TC_COLD_OFF; 13 (ADL-P): legacy and
//                        DP-alt the port's AUX_USBC domain, TBT TC_COLD_OFF. Taken through ITcPowerDomains (counted get/put).
//   ownership            11-12 DFLEXDPCSSS [idx] (needs DFLEXDPPMS [idx]); 13 DDI_BUF_CTL [6]; 14+ PORT_BUF_CTL1 [6].
//
// The power domains are taken with this object's mutex held; ITcPowerDomains must not call back into it. Not for interrupt context:
// the connect waits sleep.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDdi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPowerWellTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPowerWells.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_display_skl {

enum class TcMode : uint8_t { Disconnected, Tbt, DpAlt, Legacy };
const char* tc_mode_name(TcMode mode);

enum class [[nodiscard]] TcStatus : uint8_t {
  Ok,
  NotTypeC,            // the index names no Type-C port of this part
  AlreadyConnected,
  NotConnected,
  TcColdBlockFailed,   // the power domain that blocks TC-cold could not be taken
  PowerDomainFailed,   // version 13: the port's DDI power domain could not be taken
  PhyNotReady,         // the PHY did not report ready (11-12 DFLEXDPPMS, 13+ TCSS_DDI_STATUS within 500 ms)
  TcssPowerTimeout,    // 14+: PORT_BUF_CTL1.TCSS_POWER_STATE did not follow the request within 5 ms
  MailboxTimeout,      // version 30: the TCSS display mailbox stayed busy for 10 ms
  LiveStatusLost,      // DP-alt: the DP-alt live bit was gone after ownership was taken
  NotEnoughLanes,      // the PHY gives fewer lanes than the mode needs
  BadLaneCount,        // DFLEXDPMLE1: not 1, 2 or 4 lanes, or more than the port has
  DeviceNotAnswering,  // a FIA register read all-ones with TC-cold blocked
  PortInUse,           // disconnect while a PLL or port on the PHY is enabled
  OutputsFailed,       // link reset: the outputs on the port could not be disabled
};
const char* tc_status_name(TcStatus status);

// Live-status bits as tc_live_status() returns them.
inline constexpr uint8_t kTcLiveLegacy = 1u << 0, kTcLiveDpAlt = 1u << 1, kTcLiveTbt = 1u << 2;

// The power domains Type-C needs (TC-cold blocking, the version 13 DDI domain). IntelDisplaySklTypeCPowerWells below passes them to
// IntelDisplaySklPowerWells.
class ITcPowerDomains {
 public:
  [[nodiscard]] virtual bool get(power::Domain domain) = 0;
  virtual void put(power::Domain domain) = 0;

 protected:
  ~ITcPowerDomains() = default;
};

// ITcPowerDomains over the display's power wells (15.1).
class IntelDisplaySklTypeCPowerWells final : public ITcPowerDomains {
 public:
  explicit IntelDisplaySklTypeCPowerWells(IntelDisplaySklPowerWells& wells) : wells_(wells) {}
  [[nodiscard]] bool get(power::Domain domain) override { return wells_.get(domain) == PowerWellStatus::Ok; }
  void put(power::Domain domain) override { (void)wells_.put(domain); }

 private:
  IntelDisplaySklPowerWells& wells_;
};

// Link reset (12.7): the full mode-set that switches every output on the Type-C port off. It must drop the port's links
// (IntelDisplaySklTypeC::link_put) before it returns. Called without this object's mutex held.
class ITcOutputs {
 public:
  [[nodiscard]] virtual bool disable_outputs(uint8_t tc) = 0;

 protected:
  ~ITcOutputs() = default;
};

// The mode the highest live bit selects (none: legacy for a legacy port, else TBT).
[[nodiscard]] TcMode tc_target_mode(uint8_t live, bool legacy_port);
// Maximum DP lanes, versions 11-13: the 4-bit lane-assignment nibble of DFLEXDPSP (one lane bit -> 1, 0x3 / 0xC -> 2, 0xF -> 4; any
// other pattern 0).
[[nodiscard]] uint8_t tc_lanes_from_assignment(uint32_t nibble);
// Maximum DP lanes, version 14+: from the pin assignment (C, E -> 4, D -> 2, otherwise 0).
[[nodiscard]] uint8_t tc_lanes_from_pin_assignment(PinAssignment assignment);
// The DFLEXDPMLE1 nibble (before the idx*4 shift): 1 lane ML0 (reversed ML3), 2 lanes ML1_0 (reversed ML3_2), 4 lanes ML3_0; 0 for
// any other count.
[[nodiscard]] uint32_t tc_main_link_enables(uint8_t lanes, bool reversed);

class IntelDisplaySklTypeC {
 public:
  static constexpr uint8_t kMaxTc = 6;
  static constexpr uint64_t kReadyTimeoutUs = 500'000, kReadyIntervalUs = 1'000;
  static constexpr uint64_t kTcssPowerTimeoutUs = 5'000, kTcssPowerIntervalUs = 200;
  static constexpr uint64_t kMailboxTimeoutUs = 10'000, kMailboxIntervalUs = 100;
  static constexpr uint32_t kMailboxCommandPower = 1;

  IntelDisplaySklTypeC(driver::IRegisterSpace& registers, driver::ITimeSource& time, const DisplayInfo& info, PchType pch,
                       ITcPowerDomains& power);

  // Type-C ports this part has (TC1 = 0 ...), and the DDI port index of one (kPortCount when it has none).
  uint8_t tc_count() const { return tc_count_; }
  uint8_t port_of(uint8_t tc) const { return tc < kMaxTc ? port_of_tc_[tc] : uint8_t(kPortCount); }

  // The VBT's legacy flag of a port (a native DP/HDMI connector wired to the Type-C PHY). Set before readout(). Lock-free: legacy() may
  // be called from IPowerWellHooks::tc_port_legacy while connect() holds the mutex and switches the Ice Lake AUX well on.
  void set_vbt_legacy(uint8_t tc, bool legacy);
  bool legacy(uint8_t tc) const;

  // The live status bits (kTcLive*) now. Reads FIA registers on 11-12: TC-cold must be blocked for them to count.
  [[nodiscard]] uint8_t live_status(uint8_t tc);
  // The VBT legacy flag is wrong if exactly one live bit is set and it says otherwise: flip it. True when flipped.
  bool fix_legacy_flag(uint8_t tc, uint8_t live);

  // Load-time read-out: the mode the firmware left the port in, with the power references that mode holds taken over (so that a
  // later disconnect() balances them). The legacy flag is fixed first.
  [[nodiscard]] TcStatus readout(uint8_t tc);
  // Whether the read-out state disagrees with the outputs: an enabled port whose PLL is the TBT PLL on a PHY not in TBT mode, or its
  // own PLL on one in TBT mode or disconnected. Such a port is reset (outputs off, reconnect).
  [[nodiscard]] bool readout_needs_reset(uint8_t tc, bool port_enabled, bool uses_tbt_pll) const;

  // Connect for a mode-set or a detected sink: the mode from the live status, TC-cold blocked, ownership, configuration and the
  // checks against `required_lanes` (0: any). On failure everything taken is released and the port stays disconnected.
  [[nodiscard]] TcStatus connect(uint8_t tc, uint8_t required_lanes);
  // The reverse. PortInUse while links are held (a PLL or port on the PHY enabled).
  [[nodiscard]] TcStatus disconnect(uint8_t tc);

  // Versions 11-13, DP-alt and legacy: the main-link lane enables before the port is enabled (lane reversal only in legacy mode).
  // Version 14+ and TBT: nothing to write, Ok.
  [[nodiscard]] TcStatus set_main_link_lanes(uint8_t tc, uint8_t lanes, bool reversed);

  // An enabled link (a PLL or the DDI) on the PHY: counted; disconnect() refuses while any is held.
  [[nodiscard]] bool link_get(uint8_t tc);
  void link_put(uint8_t tc);
  uint32_t links(uint8_t tc) const;

  // Link reset: a DP-alt port with links whose live status now selects another mode.
  [[nodiscard]] bool needs_link_reset(uint8_t tc);
  // Disables the outputs (`outputs`), disconnects and connects in the mode the live status selects.
  [[nodiscard]] TcStatus reset_link(uint8_t tc, uint8_t required_lanes, ITcOutputs& outputs);

  TcMode mode(uint8_t tc) const;
  uint8_t max_lanes(uint8_t tc) const;               // valid while connected
  PinAssignment pin_assignment(uint8_t tc) const;    // valid while connected (DP-alt); None otherwise
  bool tc_cold_blocked(uint8_t tc) const;

  // The FIA block and the index in it (12.7): 11 FIA1/tc; 12 modular if DFLEXDPSP(FIA1).MODULAR_FIA, else FIA1/tc; 13+ modular.
  // Before the first connect/readout on 12 the modular bit is not known yet and FIA1 is assumed.
  uint8_t fia_of(uint8_t tc) const;
  uint8_t fia_index_of(uint8_t tc) const;

 private:
  struct Port {
    TcMode mode = TcMode::Disconnected;
    PinAssignment pin = PinAssignment::None;
    uint8_t lanes = 0;
    bool cold_blocked = false;
    bool ddi_domain = false;          // version 13: the DDI power domain held
    power::Domain cold_domain = power::Domain::TcColdOff;
    uint32_t links = 0;
  };

  bool valid(uint8_t tc) const { return tc < tc_count_ && port_of_tc_[tc] != kPortCount; }
  bool legacy_bit(uint8_t tc) const;
  void set_legacy_bit(uint8_t tc, bool legacy);
  uint8_t live_locked(uint8_t tc);
  bool tc_cold_domain(uint8_t tc, TcMode mode, power::Domain* domain) const;
  // The domain that must be held before the live status of 11-12 can be read (TGL class: TC_COLD_OFF for every mode).
  bool probe_domain(power::Domain* domain) const;
  TcStatus block_tc_cold(uint8_t tc, TcMode mode);
  void unblock_tc_cold(uint8_t tc);
  [[nodiscard]] bool detect_fia();
  bool ready_now(uint8_t tc, bool* dead);
  bool owned_now(uint8_t tc, bool* dead);
  void set_owned(uint8_t tc, bool owned);
  TcStatus read_config(uint8_t tc, TcMode mode, bool readout);
  TcStatus connect_locked(uint8_t tc, uint8_t required_lanes);
  TcStatus connect_tbt(uint8_t tc);
  TcStatus connect_fia(uint8_t tc, TcMode mode, uint8_t required_lanes);
  TcStatus connect_adlp(uint8_t tc, TcMode mode, uint8_t required_lanes);
  TcStatus connect_xelpdp(uint8_t tc, TcMode mode, uint8_t required_lanes);
  TcStatus verify(uint8_t tc, TcMode mode, uint8_t required_lanes);
  TcStatus disconnect_locked(uint8_t tc);
  [[nodiscard]] bool wait_bits(uint32_t offset, uint32_t mask, uint32_t want, uint64_t timeout_us, uint64_t interval_us);
  TcStatus tcss_mailbox(uint32_t data);
  TcStatus tcss_power(uint8_t tc, bool on);

  driver::IRegisterSpace& registers_;
  driver::ITimeSource& time_;
  const DisplayInfo info_;
  const PchType pch_;
  ITcPowerDomains& power_;
  mutable kernel::Mutex mutex_;
  Port ports_[kMaxTc];
  uint8_t port_of_tc_[kMaxTc];
  uint8_t tc_count_ = 0;
  uint8_t legacy_mask_ = 0;   // bit per TC port, atomic
  bool modular_fia_ = false;
  bool fia_known_ = false;
};

}  // namespace hardware::intel_display_skl
