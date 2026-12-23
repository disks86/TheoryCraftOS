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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklTypeC.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklHotplug.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPhyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"

namespace hardware::intel_display_skl {
namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
using D = power::Domain;

// Ice Lake: TC1-TC4 are ports C-F and their AUX wells serve AUX_C-AUX_F (PowerWells companion, list icl).
constexpr D kIclAux[4] = {D::AuxC, D::AuxD, D::AuxE, D::AuxF};
constexpr D kUsbcAux[6] = {D::AuxUsbc1, D::AuxUsbc2, D::AuxUsbc3, D::AuxUsbc4, D::AuxUsbc5, D::AuxUsbc6};
constexpr D kDdiLanesTc[6] = {D::PortDdiLanesTc1, D::PortDdiLanesTc2, D::PortDdiLanesTc3,
                              D::PortDdiLanesTc4, D::PortDdiLanesTc5, D::PortDdiLanesTc6};

// The pin assignment nibble as the hardware reports it (0 none, 1 A ... 6 F); other values are not an assignment.
PinAssignment pin_from_nibble(uint32_t nibble) { return nibble <= 6 ? PinAssignment(nibble) : PinAssignment::None; }

// XELPDP_PORT_BUF_CTL1 of a Type-C port (14+): 0x16F200 + 0x200 x (port - TC1) for TC1-TC4, the rule of 6.3 (the companion's table
// lists only TC1-TC3).
uint32_t tc_port_buf_ctl1(uint8_t port) { return 0x16F200u + 0x200u * uint32_t(port - kPortTc1); }

}  // namespace

const char* tc_mode_name(TcMode mode) {
  switch (mode) {
    case TcMode::Disconnected: return "disconnected";
    case TcMode::Tbt: return "tbt-alt";
    case TcMode::DpAlt: return "dp-alt";
    case TcMode::Legacy: return "legacy";
  }
  return "?";
}

const char* tc_status_name(TcStatus status) {
  switch (status) {
    case TcStatus::Ok: return "ok";
    case TcStatus::NotTypeC: return "not a Type-C port";
    case TcStatus::AlreadyConnected: return "already connected";
    case TcStatus::NotConnected: return "not connected";
    case TcStatus::TcColdBlockFailed: return "TC-cold could not be blocked";
    case TcStatus::PowerDomainFailed: return "DDI power domain failed";
    case TcStatus::PhyNotReady: return "PHY not ready";
    case TcStatus::TcssPowerTimeout: return "TCSS power state time-out";
    case TcStatus::MailboxTimeout: return "TCSS mailbox time-out";
    case TcStatus::LiveStatusLost: return "DP-alt live status lost";
    case TcStatus::NotEnoughLanes: return "not enough lanes";
    case TcStatus::BadLaneCount: return "bad lane count";
    case TcStatus::DeviceNotAnswering: return "device not answering";
    case TcStatus::PortInUse: return "port in use";
    case TcStatus::OutputsFailed: return "outputs could not be disabled";
  }
  return "?";
}

TcMode tc_target_mode(uint8_t live, bool legacy_port) {
  if (live & kTcLiveLegacy) return TcMode::Legacy;
  if (live & kTcLiveDpAlt) return TcMode::DpAlt;
  if (live & kTcLiveTbt) return TcMode::Tbt;
  return legacy_port ? TcMode::Legacy : TcMode::Tbt;
}

uint8_t tc_lanes_from_assignment(uint32_t nibble) {
  // Indexed by the nibble: single lane bits 1, the pairs 0x3/0xC 2, all four 4, anything else no valid assignment.
  static constexpr uint8_t kLanes[16] = {0, 1, 1, 2, 1, 0, 0, 0, 1, 0, 0, 0, 2, 0, 0, 4};
  return kLanes[nibble & 0xFu];
}

uint8_t tc_lanes_from_pin_assignment(PinAssignment assignment) {
  switch (assignment) {
    case PinAssignment::C:
    case PinAssignment::E: return 4;
    case PinAssignment::D: return 2;
    default: return 0;
  }
}

uint32_t tc_main_link_enables(uint8_t lanes, bool reversed) {
  switch (lanes) {
    case 1: return reversed ? 0x8u : 0x1u;   // ML3 / ML0
    case 2: return reversed ? 0xCu : 0x3u;   // ML3_2 / ML1_0
    case 4: return 0xFu;                     // ML3_0
    default: return 0;
  }
}

IntelDisplaySklTypeC::IntelDisplaySklTypeC(driver::IRegisterSpace& registers, driver::ITimeSource& time, const DisplayInfo& info, PchType pch,
                                           ITcPowerDomains& power)
    : registers_(registers), time_(time), info_(info), pch_(pch), power_(power) {
  for (uint8_t& port : port_of_tc_) port = kPortCount;
  if (info_.version < 11) return;
  for (uint8_t port = 0; port < kPortCount; ++port) {
    if (!info_.has_port(port)) continue;
    const uint8_t tc = port_to_tc(info_, port);
    if (tc >= kMaxTc) continue;
    port_of_tc_[tc] = port;
    tc_count_ = tc + 1 > tc_count_ ? uint8_t(tc + 1) : tc_count_;
  }
  // 13+ are always modular; 11 never is; 12 reads the bit the first time TC-cold is blocked.
  modular_fia_ = info_.version >= 13;
  fia_known_ = info_.version != 12;
}

void IntelDisplaySklTypeC::set_vbt_legacy(uint8_t tc, bool legacy) {
  if (!valid(tc)) [[unlikely]] return;
  set_legacy_bit(tc, legacy);
}

bool IntelDisplaySklTypeC::legacy(uint8_t tc) const { return valid(tc) && legacy_bit(tc); }

bool IntelDisplaySklTypeC::legacy_bit(uint8_t tc) const { return ((__atomic_load_n(&legacy_mask_, __ATOMIC_ACQUIRE) >> tc) & 1u) != 0; }

void IntelDisplaySklTypeC::set_legacy_bit(uint8_t tc, bool legacy) {
  const uint8_t bit = uint8_t(1u << tc);
  if (legacy) {
    __atomic_fetch_or(&legacy_mask_, bit, __ATOMIC_ACQ_REL);
  } else {
    __atomic_fetch_and(&legacy_mask_, uint8_t(~bit), __ATOMIC_ACQ_REL);
  }
}

TcMode IntelDisplaySklTypeC::mode(uint8_t tc) const {
  kernel::ScopedMutex lock(mutex_);
  return valid(tc) ? ports_[tc].mode : TcMode::Disconnected;
}

uint8_t IntelDisplaySklTypeC::max_lanes(uint8_t tc) const {
  kernel::ScopedMutex lock(mutex_);
  return valid(tc) ? ports_[tc].lanes : 0;
}

PinAssignment IntelDisplaySklTypeC::pin_assignment(uint8_t tc) const {
  kernel::ScopedMutex lock(mutex_);
  return valid(tc) ? ports_[tc].pin : PinAssignment::None;
}

bool IntelDisplaySklTypeC::tc_cold_blocked(uint8_t tc) const {
  kernel::ScopedMutex lock(mutex_);
  return valid(tc) && ports_[tc].cold_blocked;
}

uint32_t IntelDisplaySklTypeC::links(uint8_t tc) const {
  kernel::ScopedMutex lock(mutex_);
  return valid(tc) ? ports_[tc].links : 0;
}

uint8_t IntelDisplaySklTypeC::fia_of(uint8_t tc) const { return modular_fia_ ? uint8_t(tc / 2) : 0; }
uint8_t IntelDisplaySklTypeC::fia_index_of(uint8_t tc) const { return modular_fia_ ? uint8_t(tc % 2) : tc; }

bool IntelDisplaySklTypeC::detect_fia() {
  if (fia_known_) return true;
  const uint32_t sp = registers_.read32(reg::PortTxDflexdpsp(0));
  if (sp == kAllOnes) [[unlikely]] return false;
  modular_fia_ = (sp & reg::kModularFiaMask.mask()) != 0;
  fia_known_ = true;
  return true;
}

uint8_t IntelDisplaySklTypeC::live_status(uint8_t tc) {
  kernel::ScopedMutex lock(mutex_);
  if (!valid(tc)) [[unlikely]] return 0;
  return live_locked(tc);
}

uint8_t IntelDisplaySklTypeC::live_locked(uint8_t tc) {
  uint8_t live = 0;
  uint32_t alt_bit = 0, tbt_bit = 0, value = 0;
  if (info_.version <= 12) {
    value = registers_.read32(reg::PortTxDflexdpsp(fia_of(tc)));
    alt_bit = reg::TcLiveStateTc(fia_index_of(tc));
    tbt_bit = reg::TcLiveStateTbt(fia_index_of(tc));
  } else if (info_.version == 13) {
    value = registers_.read32(reg::kGen11DeHpdIsr);
    alt_bit = reg::Gen11TcHotplug(tc);
    tbt_bit = reg::Gen11TbtHotplug(tc);
  } else {
    value = registers_.read32(reg::kPicainterruptIsr);
    alt_bit = reg::XelpdpDpAltHotplug(tc);
    tbt_bit = reg::XelpdpTbtHotplug(tc);
  }
  if (value != kAllOnes) {
    live |= (value & alt_bit) ? kTcLiveDpAlt : 0;
    live |= (value & tbt_bit) ? kTcLiveTbt : 0;
  }
  // Legacy: the south display's hot-plug live state; on 14+ only for a port the VBT calls legacy.
  if (info_.version < 14 || legacy_bit(tc)) {
    const uint32_t sde = registers_.read32(reg::kSdeisr);
    const uint32_t bit = hpd_sde_bits(info_, pch_, 1u << (kHpdTc1 + tc));
    live |= (sde != kAllOnes && (sde & bit) != 0) ? kTcLiveLegacy : 0;
  }
  return live;
}

bool IntelDisplaySklTypeC::fix_legacy_flag(uint8_t tc, uint8_t live) {
  if (tc >= kMaxTc || __builtin_popcount(live) != 1) return false;
  if (!valid(tc)) [[unlikely]] return false;
  const bool live_legacy = live == kTcLiveLegacy;
  if (legacy_bit(tc) == live_legacy) return false;
  set_legacy_bit(tc, live_legacy);
  return true;
}

bool IntelDisplaySklTypeC::tc_cold_domain(uint8_t tc, TcMode mode, power::Domain* domain) const {
  if (mode == TcMode::Disconnected) return false;
  if (info_.version == 11) {
    // Ice Lake: only a legacy port blocks TC-cold, by its AUX well (whose enable sends the TC-cold exit).
    if (mode != TcMode::Legacy || tc >= 4) return false;
    *domain = kIclAux[tc];
    return true;
  }
  if (info_.platform == Platform::AlderLakeP && mode != TcMode::Tbt) {
    *domain = kUsbcAux[tc];
    return true;
  }
  *domain = D::TcColdOff;
  return true;
}

bool IntelDisplaySklTypeC::probe_domain(power::Domain* domain) const {
  // Versions 12 and 14+ block TC-cold the same way in every mode; hold it while the live status and FIA are read. Ice Lake's FIA
  // needs no block for DP-alt/TBT, and ADL-P reads its live status outside the FIA.
  if (info_.version == 12 || info_.version >= 14) {
    *domain = D::TcColdOff;
    return true;
  }
  return false;
}

TcStatus IntelDisplaySklTypeC::block_tc_cold(uint8_t tc, TcMode mode) {
  Port& p = ports_[tc];
  power::Domain domain = D::TcColdOff;
  if (!tc_cold_domain(tc, mode, &domain)) return TcStatus::Ok;
  if (!power_.get(domain)) [[unlikely]] return TcStatus::TcColdBlockFailed;
  p.cold_blocked = true;
  p.cold_domain = domain;
  return TcStatus::Ok;
}

void IntelDisplaySklTypeC::unblock_tc_cold(uint8_t tc) {
  Port& p = ports_[tc];
  if (!p.cold_blocked) return;
  power_.put(p.cold_domain);
  p.cold_blocked = false;
}

bool IntelDisplaySklTypeC::ready_now(uint8_t tc, bool* dead) {
  uint32_t value = 0, bit = 0;
  if (info_.version <= 12) {
    value = registers_.read32(reg::PortTxDflexdppms(fia_of(tc)));
    bit = reg::DpPhyModeStatusCompleted(fia_index_of(tc));
  } else {
    value = registers_.read32(reg::TcssDdiStatus(tc));
    bit = reg::kTcssDdiStatusReady.mask();
  }
  if (value == kAllOnes) [[unlikely]] {
    *dead = true;
    return false;
  }
  return (value & bit) != 0;
}

bool IntelDisplaySklTypeC::owned_now(uint8_t tc, bool* dead) {
  uint32_t offset = 0, bit = 0;
  if (info_.version <= 12) {
    offset = reg::PortTxDflexdpcsss(fia_of(tc));
    bit = reg::DpPhyModeStatusNotSafe(fia_index_of(tc));
  } else if (info_.version == 13) {
    offset = reg::DdiBufCtl(port_of_tc_[tc]);
    bit = reg::kDdiBufCtlTcPhyOwnership.mask();
  } else {
    offset = tc_port_buf_ctl1(port_of_tc_[tc]);
    bit = phy::kXelpdpTcPhyOwnership.mask();
  }
  const uint32_t value = registers_.read32(offset);
  if (value == kAllOnes) [[unlikely]] {
    *dead = true;
    return false;
  }
  return (value & bit) != 0;
}

void IntelDisplaySklTypeC::set_owned(uint8_t tc, bool owned) {
  uint32_t offset = 0, bit = 0;
  if (info_.version <= 12) {
    offset = reg::PortTxDflexdpcsss(fia_of(tc));
    bit = reg::DpPhyModeStatusNotSafe(fia_index_of(tc));
  } else if (info_.version == 13) {
    offset = reg::DdiBufCtl(port_of_tc_[tc]);
    bit = reg::kDdiBufCtlTcPhyOwnership.mask();
  } else {
    offset = tc_port_buf_ctl1(port_of_tc_[tc]);
    bit = phy::kXelpdpTcPhyOwnership.mask();
  }
  const uint32_t value = registers_.read32(offset);
  const uint32_t next = owned ? value | bit : value & ~bit;
  if (value != kAllOnes) registers_.write32(offset, next);
}

bool IntelDisplaySklTypeC::wait_bits(uint32_t offset, uint32_t mask, uint32_t want, uint64_t timeout_us, uint64_t interval_us) {
  const uint64_t start = time_.now_us();
  for (;;) {
    const uint32_t value = registers_.read32(offset);
    if (value != kAllOnes && (value & mask) == want) return true;
    if (time_.now_us() - start >= timeout_us) return false;
    time_.delay_us(interval_us);
  }
}

TcStatus IntelDisplaySklTypeC::read_config(uint8_t tc, TcMode mode, bool readout) {
  Port& p = ports_[tc];
  p.pin = PinAssignment::None;
  p.lanes = 4;   // not DP-alt: all four lanes
  if (mode != TcMode::DpAlt) return TcStatus::Ok;
  // Pin assignment: DFLEXPA1 on 11-14, TCSS_DDI_STATUS [28:25] on 20+.
  if (info_.version >= 20) {
    const uint32_t status = registers_.read32(reg::TcssDdiStatus(tc));
    if (status == kAllOnes) [[unlikely]] return TcStatus::DeviceNotAnswering;
    p.pin = pin_from_nibble(reg::kTcssDdiStatusPinAssignmentMask.take(status));
  } else {
    const uint32_t pa = registers_.read32(reg::PortTxDflexpa1(fia_of(tc)));
    if (pa == kAllOnes) [[unlikely]] return TcStatus::DeviceNotAnswering;
    p.pin = pin_from_nibble((pa >> (4u * fia_index_of(tc))) & 0xFu);
  }
  if (info_.version >= 14) {
    p.lanes = tc_lanes_from_pin_assignment(p.pin);
    // At read-out a pin assignment giving no lanes is taken as 4 (the firmware drove the port that way).
    if (readout && p.lanes == 0) p.lanes = 4;
    return TcStatus::Ok;
  }
  const uint32_t sp = registers_.read32(reg::PortTxDflexdpsp(fia_of(tc)));
  if (sp == kAllOnes) [[unlikely]] return TcStatus::DeviceNotAnswering;
  p.lanes = tc_lanes_from_assignment(sp >> (8u * fia_index_of(tc)));
  return TcStatus::Ok;
}

TcStatus IntelDisplaySklTypeC::verify(uint8_t tc, TcMode mode, uint8_t required_lanes) {
  if (mode == TcMode::DpAlt && (live_locked(tc) & kTcLiveDpAlt) == 0) [[unlikely]] return TcStatus::LiveStatusLost;
  if (ports_[tc].lanes < required_lanes || ports_[tc].lanes == 0) [[unlikely]] return TcStatus::NotEnoughLanes;
  return TcStatus::Ok;
}

TcStatus IntelDisplaySklTypeC::tcss_mailbox(uint32_t data) {
  const uint32_t busy = phy::kTcssDispMailboxInCmdRunBusy.mask();
  if (!wait_bits(phy::kTcssDispMailboxInCmd, busy, 0, kMailboxTimeoutUs, kMailboxIntervalUs)) [[unlikely]] return TcStatus::MailboxTimeout;
  registers_.write32(phy::kTcssDispMailboxInData, data);
  registers_.write32(phy::kTcssDispMailboxInCmd, busy | phy::TcssDispMailboxInCmdData(kMailboxCommandPower));
  if (!wait_bits(phy::kTcssDispMailboxInCmd, busy, 0, kMailboxTimeoutUs, kMailboxIntervalUs)) [[unlikely]] return TcStatus::MailboxTimeout;
  return TcStatus::Ok;
}

// 14+: the TCSS power request (version 30 sends it through the mailbox first); `on` waits for the PHY ready bit too.
TcStatus IntelDisplaySklTypeC::tcss_power(uint8_t tc, bool on) {
  if (info_.version >= 30) {
    const TcStatus mailbox = tcss_mailbox(on ? 1u : 0u);
    if (mailbox != TcStatus::Ok) [[unlikely]] return mailbox;
  }
  const uint32_t ctl1 = tc_port_buf_ctl1(port_of_tc_[tc]);
  const uint32_t request = phy::kXelpdpTcssPowerRequest.mask(), state = phy::kXelpdpTcssPowerState.mask();
  const uint32_t value = registers_.read32(ctl1);
  if (value == kAllOnes) [[unlikely]] return TcStatus::DeviceNotAnswering;
  registers_.write32(ctl1, on ? value | request : value & ~request);
  if (on && !wait_bits(reg::TcssDdiStatus(tc), reg::kTcssDdiStatusReady.mask(), reg::kTcssDdiStatusReady.mask(), kReadyTimeoutUs,
                       kReadyIntervalUs)) [[unlikely]] {
    return TcStatus::PhyNotReady;
  }
  if (!wait_bits(ctl1, state, on ? state : 0, kTcssPowerTimeoutUs, kTcssPowerIntervalUs)) [[unlikely]] return TcStatus::TcssPowerTimeout;
  return TcStatus::Ok;
}

TcStatus IntelDisplaySklTypeC::connect_tbt(uint8_t tc) {
  // The Thunderbolt controller owns the PHY: block TC-cold, no pin configuration.
  const TcStatus cold = block_tc_cold(tc, TcMode::Tbt);
  if (cold != TcStatus::Ok) [[unlikely]] return cold;
  Port& p = ports_[tc];
  p.mode = TcMode::Tbt;
  p.pin = PinAssignment::None;
  p.lanes = 4;
  return TcStatus::Ok;
}

TcStatus IntelDisplaySklTypeC::connect_fia(uint8_t tc, TcMode mode, uint8_t required_lanes) {
  TcStatus status = block_tc_cold(tc, mode);
  if (status != TcStatus::Ok) [[unlikely]] return status;
  bool dead = false;
  if (!ready_now(tc, &dead)) [[unlikely]] {
    unblock_tc_cold(tc);
    return dead ? TcStatus::DeviceNotAnswering : TcStatus::PhyNotReady;
  }
  set_owned(tc, true);
  status = read_config(tc, mode, false);
  if (status == TcStatus::Ok) status = verify(tc, mode, required_lanes);
  if (status != TcStatus::Ok) [[unlikely]] {
    set_owned(tc, false);
    unblock_tc_cold(tc);
    return status;
  }
  ports_[tc].mode = mode;
  return TcStatus::Ok;
}

TcStatus IntelDisplaySklTypeC::connect_adlp(uint8_t tc, TcMode mode, uint8_t required_lanes) {
  Port& p = ports_[tc];
  if (!power_.get(kDdiLanesTc[tc])) [[unlikely]] return TcStatus::PowerDomainFailed;
  p.ddi_domain = true;
  set_owned(tc, true);
  TcStatus status = TcStatus::Ok;
  if (!wait_bits(reg::TcssDdiStatus(tc), reg::kTcssDdiStatusReady.mask(), reg::kTcssDdiStatusReady.mask(), kReadyTimeoutUs,
                 kReadyIntervalUs)) [[unlikely]] {
    status = TcStatus::PhyNotReady;
  }
  if (status == TcStatus::Ok) status = block_tc_cold(tc, mode);
  if (status == TcStatus::Ok) status = read_config(tc, mode, false);
  if (status == TcStatus::Ok) status = verify(tc, mode, required_lanes);
  if (status != TcStatus::Ok) [[unlikely]] {
    unblock_tc_cold(tc);
    set_owned(tc, false);
    power_.put(kDdiLanesTc[tc]);
    p.ddi_domain = false;
    return status;
  }
  p.mode = mode;
  return TcStatus::Ok;
}

TcStatus IntelDisplaySklTypeC::connect_xelpdp(uint8_t tc, TcMode mode, uint8_t required_lanes) {
  TcStatus status = block_tc_cold(tc, mode);
  if (status != TcStatus::Ok) [[unlikely]] return status;
  status = tcss_power(tc, true);
  bool requested = status != TcStatus::MailboxTimeout;
  if (status == TcStatus::Ok) {
    set_owned(tc, true);
    status = read_config(tc, mode, false);
    if (status == TcStatus::Ok) status = verify(tc, mode, required_lanes);
    if (status != TcStatus::Ok) [[unlikely]] set_owned(tc, false);
  }
  if (status != TcStatus::Ok) [[unlikely]] {
    if (requested) (void)tcss_power(tc, false);
    unblock_tc_cold(tc);
    return status;
  }
  ports_[tc].mode = mode;
  return TcStatus::Ok;
}

TcStatus IntelDisplaySklTypeC::connect_locked(uint8_t tc, uint8_t required_lanes) {
  if (!valid(tc)) [[unlikely]] return TcStatus::NotTypeC;
  if (ports_[tc].mode != TcMode::Disconnected) [[unlikely]] return TcStatus::AlreadyConnected;
  // Hold the mode-independent block while the live status (11-12: in the FIA) and the FIA layout are read.
  power::Domain probe = D::TcColdOff;
  const bool probing = probe_domain(&probe);
  if (probing && !power_.get(probe)) [[unlikely]] return TcStatus::TcColdBlockFailed;
  TcStatus status = TcStatus::Ok;
  if (!detect_fia()) [[unlikely]] status = TcStatus::DeviceNotAnswering;
  if (status == TcStatus::Ok) {
    const uint8_t live = live_locked(tc);
    // The VBT legacy flag is fixed when exactly one live bit contradicts it.
    (void)fix_legacy_flag(tc, live);
    const TcMode mode = tc_target_mode(live, legacy_bit(tc));
    if (mode == TcMode::Tbt) {
      status = connect_tbt(tc);
    } else if (info_.version <= 12) {
      status = connect_fia(tc, mode, required_lanes);
    } else if (info_.version == 13) {
      status = connect_adlp(tc, mode, required_lanes);
    } else {
      status = connect_xelpdp(tc, mode, required_lanes);
    }
  }
  if (probing) power_.put(probe);
  return status;
}

TcStatus IntelDisplaySklTypeC::connect(uint8_t tc, uint8_t required_lanes) {
  kernel::ScopedMutex lock(mutex_);
  return connect_locked(tc, required_lanes);
}

TcStatus IntelDisplaySklTypeC::disconnect_locked(uint8_t tc) {
  if (!valid(tc)) [[unlikely]] return TcStatus::NotTypeC;
  Port& p = ports_[tc];
  if (p.mode == TcMode::Disconnected) [[unlikely]] return TcStatus::NotConnected;
  if (p.links != 0) [[unlikely]] return TcStatus::PortInUse;
  TcStatus status = TcStatus::Ok;
  if (p.mode != TcMode::Tbt) {
    // Release ownership (14+: and the TCSS power request, waiting for the state to clear), then unblock TC-cold.
    set_owned(tc, false);
    if (info_.version >= 14) status = tcss_power(tc, false);
  }
  unblock_tc_cold(tc);
  if (p.ddi_domain) {
    power_.put(kDdiLanesTc[tc]);
    p.ddi_domain = false;
  }
  p.mode = TcMode::Disconnected;
  p.pin = PinAssignment::None;
  p.lanes = 0;
  return status;
}

TcStatus IntelDisplaySklTypeC::disconnect(uint8_t tc) {
  kernel::ScopedMutex lock(mutex_);
  return disconnect_locked(tc);
}

TcStatus IntelDisplaySklTypeC::readout(uint8_t tc) {
  kernel::ScopedMutex lock(mutex_);
  if (!valid(tc)) [[unlikely]] return TcStatus::NotTypeC;
  Port& p = ports_[tc];
  if (p.mode != TcMode::Disconnected) [[unlikely]] return TcStatus::AlreadyConnected;
  // Block TC-cold for the reads with the domain the port's likely mode uses (legacy for a VBT legacy port, else DP-alt), then take
  // the domain of the mode found and let the temporary one go.
  const TcMode guess = legacy_bit(tc) ? TcMode::Legacy : TcMode::DpAlt;
  power::Domain probe = D::TcColdOff;
  const bool probing = tc_cold_domain(tc, guess, &probe);
  if (probing && !power_.get(probe)) [[unlikely]] return TcStatus::TcColdBlockFailed;
  TcStatus status = detect_fia() ? TcStatus::Ok : TcStatus::DeviceNotAnswering;
  TcMode mode = TcMode::Disconnected;
  if (status == TcStatus::Ok) {
    const uint8_t live = live_locked(tc);
    (void)fix_legacy_flag(tc, live);
    const bool legacy_port = legacy_bit(tc);
    bool dead = false;
    const bool ready = info_.version >= 20 || ready_now(tc, &dead);
    const bool owned = ready && owned_now(tc, &dead);
    if (dead) [[unlikely]] {
      status = TcStatus::DeviceNotAnswering;
    } else if (owned) {
      const TcMode live_mode = tc_target_mode(live, false);
      mode = live != 0 && (live_mode == TcMode::Legacy || live_mode == TcMode::DpAlt) ? live_mode
             : legacy_port                                                             ? TcMode::Legacy
                                                                                       : TcMode::DpAlt;
    } else if ((live & (kTcLiveDpAlt | kTcLiveTbt)) != 0 || (live == 0 && !legacy_port)) {
      mode = TcMode::Tbt;
    }
  }
  if (status == TcStatus::Ok && mode != TcMode::Disconnected) {
    status = block_tc_cold(tc, mode);
    if (status == TcStatus::Ok && info_.platform == Platform::AlderLakeP && mode != TcMode::Tbt) {
      // The firmware's ownership is taken over with the DDI power domain connect() would hold.
      if (power_.get(kDdiLanesTc[tc])) {
        p.ddi_domain = true;
      } else [[unlikely]] {
        unblock_tc_cold(tc);
        status = TcStatus::PowerDomainFailed;
      }
    }
    if (status == TcStatus::Ok) status = read_config(tc, mode, true);
    if (status == TcStatus::Ok) {
      p.mode = mode;
    } else [[unlikely]] {
      unblock_tc_cold(tc);
      if (p.ddi_domain) power_.put(kDdiLanesTc[tc]);
      p.ddi_domain = false;
      p.lanes = 0;
      p.pin = PinAssignment::None;
    }
  }
  if (probing) power_.put(probe);
  return status;
}

bool IntelDisplaySklTypeC::readout_needs_reset(uint8_t tc, bool port_enabled, bool uses_tbt_pll) const {
  kernel::ScopedMutex lock(mutex_);
  if (!valid(tc) || !port_enabled) return false;
  const TcMode m = ports_[tc].mode;
  if (m == TcMode::Disconnected) return true;
  return (m == TcMode::Tbt) != uses_tbt_pll;
}

TcStatus IntelDisplaySklTypeC::set_main_link_lanes(uint8_t tc, uint8_t lanes, bool reversed) {
  kernel::ScopedMutex lock(mutex_);
  if (!valid(tc)) [[unlikely]] return TcStatus::NotTypeC;
  const Port& p = ports_[tc];
  if (p.mode == TcMode::Disconnected) [[unlikely]] return TcStatus::NotConnected;
  const uint32_t enables = tc_main_link_enables(lanes, reversed && p.mode == TcMode::Legacy);
  if (enables == 0 || lanes > p.lanes) [[unlikely]] return TcStatus::BadLaneCount;
  if (info_.version >= 14 || p.mode == TcMode::Tbt) return TcStatus::Ok;
  const uint32_t offset = phy::PortTxDflexdpmle1(fia_of(tc));
  const uint32_t shift = 4u * fia_index_of(tc);
  const uint32_t value = registers_.read32(offset);
  if (value == kAllOnes) [[unlikely]] return TcStatus::DeviceNotAnswering;
  registers_.write32(offset, (value & ~(0xFu << shift)) | enables << shift);
  return TcStatus::Ok;
}

bool IntelDisplaySklTypeC::link_get(uint8_t tc) {
  kernel::ScopedMutex lock(mutex_);
  if (!valid(tc) || ports_[tc].mode == TcMode::Disconnected) [[unlikely]] return false;
  ++ports_[tc].links;
  return true;
}

void IntelDisplaySklTypeC::link_put(uint8_t tc) {
  kernel::ScopedMutex lock(mutex_);
  if (!valid(tc) || ports_[tc].links == 0) [[unlikely]] return;
  --ports_[tc].links;
}

bool IntelDisplaySklTypeC::needs_link_reset(uint8_t tc) {
  kernel::ScopedMutex lock(mutex_);
  if (!valid(tc)) [[unlikely]] return false;
  const Port& p = ports_[tc];
  if (p.mode != TcMode::DpAlt || p.links == 0) return false;
  return tc_target_mode(live_locked(tc), legacy_bit(tc)) != TcMode::DpAlt;
}

TcStatus IntelDisplaySklTypeC::reset_link(uint8_t tc, uint8_t required_lanes, ITcOutputs& outputs) {
  if (!valid(tc)) [[unlikely]] return TcStatus::NotTypeC;
  // The outputs' mode-set runs without the mutex: it drops the links through link_put().
  if (!outputs.disable_outputs(tc)) [[unlikely]] return TcStatus::OutputsFailed;
  kernel::ScopedMutex lock(mutex_);
  if (ports_[tc].mode != TcMode::Disconnected) {
    const TcStatus down = disconnect_locked(tc);
    if (down == TcStatus::PortInUse) [[unlikely]] return down;
  }
  return connect_locked(tc, required_lanes);
}

}  // namespace hardware::intel_display_skl
