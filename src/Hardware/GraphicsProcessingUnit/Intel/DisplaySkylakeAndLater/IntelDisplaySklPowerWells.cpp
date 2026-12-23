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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPowerWells.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPhyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"

namespace hardware::intel_display_skl {
namespace {

using power::WellDesc;
using power::WellKind;
constexpr uint64_t kPollIntervalUs = 10;

constexpr bool skylake_class(Platform p) {
  return p == Platform::Skylake || p == Platform::KabyLake || p == Platform::CoffeeLake || p == Platform::CometLake;
}
constexpr uint32_t req_bit(uint8_t index) { return reg::HswPwrWellCtlReq(index); }
constexpr uint32_t state_bit(uint8_t index) { return reg::HswPwrWellCtlState(index); }

bool same_name(const char* a, const char* b) {
  while (*a && *a == *b) {
    ++a;
    ++b;
  }
  return *a == *b;
}

// Waits for (value & bit) == (set ? bit : 0). A register that reads all-ones is a device that is gone, even when the bit "matches".
PowerWellStatus wait_bit(driver::IRegisterSpace& r, driver::ITimeSource& time, uint32_t offset, uint32_t bit, bool set, uint64_t timeout_us,
                         PowerWellStatus timeout_status = PowerWellStatus::Timeout) {
  uint32_t last = 0;
  const bool ok = r.poll32(offset, bit, set ? bit : 0u, time, timeout_us, kPollIntervalUs, &last);
  if (last == 0xFFFFFFFFu) [[unlikely]] return PowerWellStatus::DeviceNotAnswering;
  if (!ok) [[unlikely]] return timeout_status;
  return PowerWellStatus::Ok;
}

}  // namespace

const char* power_well_status_name(PowerWellStatus status) {
  switch (status) {
    case PowerWellStatus::Ok: return "ok";
    case PowerWellStatus::Timeout: return "power well state did not follow the request";
    case PowerWellStatus::FuseTimeout: return "fuse distribution did not finish";
    case PowerWellStatus::PcodeFailed: return "pcode TC-cold request failed";
    case PowerWellStatus::DcState: return "DC state change failed";
    case PowerWellStatus::PhyFailed: return "DPIO PHY power change failed";
    case PowerWellStatus::UnknownWell: return "no such power well";
    case PowerWellStatus::DeviceNotAnswering: return "device not answering";
  }
  return "?";
}

power::WellList well_list_of(const DisplayInfo& info) {
  using L = power::WellList;
  switch (info.platform) {
    case Platform::Broxton: return L::Bxt;
    case Platform::GeminiLake: return L::Glk;
    case Platform::IceLake:
    case Platform::JasperLake:
    case Platform::ElkhartLake: return L::Icl;
    case Platform::TigerLake: return L::Tgl;
    case Platform::RocketLake: return L::Rkl;
    case Platform::Dg1: return L::Dg1;
    case Platform::AlderLakeS: return L::Adls;
    case Platform::AlderLakeP: return L::Xelpd;
    case Platform::Dg2: return L::Xehpd;
    case Platform::MeteorLake:
    case Platform::Battlemage: return L::Xelpdp;
    case Platform::LunarLake: return L::Xe2lpd;
    case Platform::PantherLake: return info.subplatform == Subplatform::WildcatLake ? L::Wcl : L::Xe3lpd;
    case Platform::NovaLake: return L::Xe3plpd;
    default: return L::Skl;   // Skylake, Kaby Lake, Coffee Lake, Comet Lake
  }
}

IntelDisplaySklPowerWells::IntelDisplaySklPowerWells(driver::IRegisterSpace& registers, driver::ITimeSource& time, const DisplayInfo& info,
                                                     IntelDisplaySklPcode& pcode, IntelDisplaySklDekel& dekel, IntelDisplaySklDcStates& dc,
                                                     IPowerWellHooks& hooks)
    : r_(registers), time_(time), info_(info), pcode_(pcode), dekel_(dekel), dc_(dc), hooks_(hooks), wells_(power::wells_of(well_list_of(info))) {
  if (wells_.size() > kMaxWells) [[unlikely]] wells_ = wells_.first(kMaxWells);
}

int IntelDisplaySklPowerWells::find(power::WellId id) const {
  for (uint32_t i = 0; i < wells_.size(); ++i) {
    if (wells_[i].id == id) return int(i);
  }
  return -1;
}

int IntelDisplaySklPowerWells::find(const char* name) const {
  for (uint32_t i = 0; i < wells_.size(); ++i) {
    if (same_name(wells_[i].name, name)) return int(i);
  }
  return -1;
}

bool IntelDisplaySklPowerWells::domain_switched(power::Domain domain) const {
  bool any = false;
  for (const WellDesc& well : wells_) any |= well.domains.has(domain);
  return any;
}

uint32_t IntelDisplaySklPowerWells::users(uint32_t well) const {
  kernel::ScopedMutex lock(mutex_);
  return well < wells_.size() ? count_[well] : 0u;
}

uint32_t IntelDisplaySklPowerWells::xelpdp_aux_ctl(uint8_t aux_ch) const {
  // 15.1/12.16.1: A, B, C at 0x64010 + 0x100 n (version 14) or 0x16FA10 + 0x200 n (20+); the Type-C channels at 0x16F210 + 0x200 (n - 3).
  // The companion's table lists USBC1-USBC3; USBC4 follows the same stride (as the message bus registers of the same block do).
  if (aux_ch < 3) return info_.version >= 20 ? 0x16FA10u + 0x200u * aux_ch : 0x64010u + 0x100u * aux_ch;
  if (aux_ch <= 8) return 0x16F210u + 0x200u * (aux_ch - 3u);
  return reg::kNoRegister;
}

IntelDisplaySklPowerWells::Group IntelDisplaySklPowerWells::group_of(const WellDesc& well) const {
  switch (well.kind) {
    case WellKind::IclDdi: return Group{kDdiBios, kDdiDriver, 0, kDdiDebug};
    case WellKind::IclAux: return Group{kAuxBios, kAuxDriver, 0, kAuxDebug};
    default: return Group{kMainBios, kMainDriver, kMainKvmr, kMainDebug};
  }
}

uint32_t IntelDisplaySklPowerWells::power_gate_of(const WellDesc& well) const {
  // Version 9/10: PW1 is index 14 (PG1), PW2 15 (PG2). Version 11+: index i is PG(i + 1) (PW_A-D: PG6-PG9).
  return info_.version >= 11 ? uint32_t(well.index) + 1u : uint32_t(well.index) - 13u;
}

PowerWellStatus IntelDisplaySklPowerWells::wait_fuses(uint32_t power_gate) {
  return wait_bit(r_, time_, kFuseStatus, reg::SklFusePgDistStatus(power_gate), true, kFuseTimeoutUs, PowerWellStatus::FuseTimeout);
}

PowerWellStatus IntelDisplaySklPowerWells::request_on(const WellDesc& well) {
  const Group g = group_of(well);
  r_.set_bits32(g.driver, req_bit(well.index));
  if (well.flags & power::kFlagFixedEnableDelay) {
    // 15.1 step 3: these wells are not polled; the hardware needs 600-1200 µs.
    time_.delay_us(kFixedEnableDelayUs);
    return PowerWellStatus::Ok;
  }
  const uint64_t timeout = well.enable_timeout_ms ? uint64_t(well.enable_timeout_ms) * 1000u : kStateTimeoutUs;
  return wait_bit(r_, time_, g.driver, state_bit(well.index), true, timeout);
}

PowerWellStatus IntelDisplaySklPowerWells::request_off(const WellDesc& well) {
  const Group g = group_of(well);
  r_.clear_bits32(g.driver, req_bit(well.index));
  // Another requester keeps the well on: that is not an error, and there is nothing to wait for.
  uint32_t others = r_.read32(g.bios);
  if (g.kvmr) others |= r_.read32(g.kvmr);
  others |= r_.read32(g.debug);
  if (others == 0xFFFFFFFFu) [[unlikely]] return PowerWellStatus::DeviceNotAnswering;
  if (others & req_bit(well.index)) return PowerWellStatus::Ok;
  return wait_bit(r_, time_, g.driver, state_bit(well.index), false, kStateTimeoutUs);
}

bool IntelDisplaySklPowerWells::aux_is_tc(const WellDesc& well, uint8_t* tc_port, uint8_t* aux_ch) const {
  if (well.flags & power::kFlagTcTbt) {
    // The TBT wells follow the native AUX wells: TBT1 is index 8 on Ice Lake, 9 from Tiger Lake on.
    const uint8_t first = info_.version == 11 ? 8 : 9;
    const uint8_t tc = uint8_t(well.index - first);
    *tc_port = tc;
    *aux_ch = 0xFF;
    for (uint8_t port = 0; port < kPortCount; ++port) {
      if (info_.has_port(port) && port_to_tc(info_, port) == tc) *aux_ch = port;
    }
    return true;
  }
  // The native AUX wells: index = AUX channel = port index (A 0, B 1, C 2, TC1/USBC1 3, ..., D/E_XELPD 7/8).
  *aux_ch = well.index;
  *tc_port = port_to_tc(info_, well.index);
  return *tc_port != 0xFF;
}

PowerWellStatus IntelDisplaySklPowerWells::tc_cold(bool block) {
  PcodeStatus status = PcodeStatus::Ok;
  for (uint32_t tries = 0; tries < kTcColdTries; ++tries) {
    if (tries) time_.delay_us(kTcColdRetryUs);
    uint32_t low = block ? reg::kTglPcodeExitTccoldDataLBlockReq : reg::kTglPcodeExitTccoldDataLUnblockReq.mask();
    uint32_t high = 0;
    status = pcode_.read(pcode::kTcCold, &low, &high);
    if (status == PcodeStatus::Ok && !(block && (low & reg::kTglPcodeExitTccoldDataLExitFailed.mask()))) return PowerWellStatus::Ok;
    if (status == PcodeStatus::DeviceNotAnswering) [[unlikely]] break;
  }
  return status == PcodeStatus::DeviceNotAnswering ? PowerWellStatus::DeviceNotAnswering : PowerWellStatus::PcodeFailed;
}

PowerWellStatus IntelDisplaySklPowerWells::aux_on(const WellDesc& well) {
  const Group g = group_of(well);
  uint8_t tc = 0xFF, aux = 0xFF;
  if (aux_is_tc(well, &tc, &aux)) {
    const bool tbt = well.flags & power::kFlagTcTbt;
    if (aux != 0xFF) r_.update32(reg::DpAuxChCtl(aux), reg::kDpAuxChCtlTbtIo.mask(), tbt ? reg::kDpAuxChCtlTbtIo.mask() : 0u);
    r_.set_bits32(g.driver, req_bit(well.index));
    bool timeout_expected = tbt;
    if (info_.version == 11 && !tbt && hooks_.tc_port_legacy(tc)) {
      // Ice Lake legacy port: leave TC-cold first (up to 3 tries 1 ms apart), then give it 1 ms.
      PcodeStatus exit = PcodeStatus::Ok;
      for (uint32_t tries = 0; tries < kTcColdTries; ++tries) {
        if (tries) time_.delay_us(kTcColdRetryUs);
        exit = pcode_.write(pcode::kExitTcCold, 0);
        if (exit == PcodeStatus::Ok) break;
      }
      if (exit != PcodeStatus::Ok) [[unlikely]] ++tc_cold_exit_failures_;
      time_.delay_us(kTcColdSettleUs);
      timeout_expected = true;
    }
    if (well.flags & power::kFlagFixedEnableDelay) {
      time_.delay_us(kFixedEnableDelayUs);
    } else {
      const uint64_t timeout = well.enable_timeout_ms ? uint64_t(well.enable_timeout_ms) * 1000u : kStateTimeoutUs;
      uint32_t last = 0;
      const bool on = r_.poll32(g.driver, state_bit(well.index), state_bit(well.index), time_, timeout, kPollIntervalUs, &last);
      if (last == 0xFFFFFFFFu) [[unlikely]] {
        r_.clear_bits32(g.driver, req_bit(well.index));
        return PowerWellStatus::DeviceNotAnswering;
      }
      if (!on && !timeout_expected) [[unlikely]] {
        r_.clear_bits32(g.driver, req_bit(well.index));
        return PowerWellStatus::Timeout;
      }
    }
    if (info_.version >= 12 && !tbt) {
      // The Dekel PHY microcontroller reports health within 1 ms; 15.1 treats a miss as a warning.
      const bool healthy = driver::IRegisterSpace::poll(time_, kDekelHealthTimeoutUs, kDekelHealthIntervalUs, [&] {
        uint32_t value = 0;
        return dekel_.read(tc, phy::DklCmnUcDw27(tc), &value) && (value & phy::kDklCmnUcDw27UcHealth);
      });
      if (!healthy) [[unlikely]] ++dekel_not_ready_;
    }
    return PowerWellStatus::Ok;
  }
  if (info_.platform == Platform::IceLake) {
    const uint8_t phy_id = port_to_phy(info_, aux);
    r_.set_bits32(g.driver, req_bit(well.index));
    r_.set_bits32(phy::IclPortClDw12(phy_id), phy::kIclLaneEnableAux.mask());
    const PowerWellStatus status = wait_bit(r_, time_, g.driver, state_bit(well.index), true, kStateTimeoutUs);
    if (status != PowerWellStatus::Ok) [[unlikely]] {
      r_.clear_bits32(phy::IclPortClDw12(phy_id), phy::kIclLaneEnableAux.mask());
      r_.clear_bits32(g.driver, req_bit(well.index));
      return status;
    }
    if (aux <= kPortB && !hooks_.aux_drives_edp(aux)) {   // Wa #1178
      r_.set_bits32(phy::IclPortTxDw6Aux(phy_id), phy::kOFuncOvrdEn.mask() | phy::kOLdoBypassCri.mask());
    }
    return PowerWellStatus::Ok;
  }
  const PowerWellStatus status = request_on(well);
  if (status != PowerWellStatus::Ok) [[unlikely]] r_.clear_bits32(g.driver, req_bit(well.index));
  return status;
}

PowerWellStatus IntelDisplaySklPowerWells::aux_off(const WellDesc& well) {
  uint8_t tc = 0xFF, aux = 0xFF;
  if (!aux_is_tc(well, &tc, &aux) && info_.platform == Platform::IceLake) {
    r_.clear_bits32(phy::IclPortClDw12(port_to_phy(info_, aux)), phy::kIclLaneEnableAux.mask());
  }
  return request_off(well);
}

PowerWellStatus IntelDisplaySklPowerWells::enable_locked(uint32_t index) {
  const WellDesc& well = wells_[index];
  switch (well.kind) {
    case WellKind::AlwaysOn: return PowerWellStatus::Ok;
    case WellKind::Hsw:
    case WellKind::IclDdi: {
      const Group g = group_of(well);
      const bool fuses = well.flags & power::kFlagHasFuses;
      const uint32_t pg = fuses ? power_gate_of(well) : 0;
      if (fuses && pg == 1) {
        if (info_.platform == Platform::AlderLakeP) r_.set_bits32(reg::kGen8ChickenDcpr1, reg::kDisableFlrSrc.mask());   // Wa_16013190616
        const PowerWellStatus status = wait_fuses(0);
        if (status != PowerWellStatus::Ok) [[unlikely]] return status;
      }
      PowerWellStatus status = request_on(well);
      if (status == PowerWellStatus::Ok && fuses) status = wait_fuses(pg);
      if (status != PowerWellStatus::Ok) [[unlikely]] {
        r_.clear_bits32(g.driver, req_bit(well.index));
        return status;
      }
      if (well.irq_pipes) hooks_.pipe_interrupts_restore(well.irq_pipes);
      if (well.flags & power::kFlagHasVga) hooks_.vga_disable();
      return PowerWellStatus::Ok;
    }
    case WellKind::IclAux: return aux_on(well);
    case WellKind::DcOff: return dc_.well_on() == DcStatus::Ok ? PowerWellStatus::Ok : PowerWellStatus::DcState;
    case WellKind::BxtDpioCommon: return hooks_.dpio_common_power(well.instance, true) ? PowerWellStatus::Ok : PowerWellStatus::PhyFailed;
    case WellKind::TcColdOff: return tc_cold(true);
    case WellKind::XelpdpAux: {
      const uint32_t ctl = xelpdp_aux_ctl(well.instance);
      if (ctl == reg::kNoRegister) [[unlikely]] return PowerWellStatus::UnknownWell;
      const uint32_t request = reg::kXelpdpDpAuxChCtlPowerRequest.mask(), status = reg::kXelpdpDpAuxChCtlPowerStatus.mask();
      r_.set_bits32(ctl, request);
      if (info_.version >= 35) {
        const PowerWellStatus result = wait_bit(r_, time_, ctl, status, true, kLtAuxEnableUs);
        if (result != PowerWellStatus::Ok) [[unlikely]] {
          r_.clear_bits32(ctl, request);
          return result;
        }
      } else {
        time_.delay_us(kAuxEnableDelayUs);
      }
      return PowerWellStatus::Ok;
    }
    case WellKind::Pica: {
      const uint32_t request = reg::kXe2lpdPicaCtlPowerRequest.mask(), status = reg::kXe2lpdPicaCtlPowerStatus.mask();
      r_.set_bits32(reg::kXe2lpdPicaPwCtl, request);
      const PowerWellStatus result = wait_bit(r_, time_, reg::kXe2lpdPicaPwCtl, status, true, kPicaTimeoutUs);
      if (result != PowerWellStatus::Ok) [[unlikely]] r_.clear_bits32(reg::kXe2lpdPicaPwCtl, request);
      return result;
    }
  }
  return PowerWellStatus::UnknownWell;
}

PowerWellStatus IntelDisplaySklPowerWells::disable_locked(uint32_t index) {
  const WellDesc& well = wells_[index];
  switch (well.kind) {
    case WellKind::AlwaysOn: return PowerWellStatus::Ok;
    case WellKind::Hsw:
    case WellKind::IclDdi:
      if (well.irq_pipes) hooks_.pipe_interrupts_reset(well.irq_pipes);
      return request_off(well);
    case WellKind::IclAux: return aux_off(well);
    case WellKind::DcOff: dc_.well_off(); return PowerWellStatus::Ok;
    case WellKind::BxtDpioCommon: return hooks_.dpio_common_power(well.instance, false) ? PowerWellStatus::Ok : PowerWellStatus::PhyFailed;
    case WellKind::TcColdOff: return tc_cold(false);
    case WellKind::XelpdpAux: {
      const uint32_t ctl = xelpdp_aux_ctl(well.instance);
      if (ctl == reg::kNoRegister) [[unlikely]] return PowerWellStatus::UnknownWell;
      r_.clear_bits32(ctl, reg::kXelpdpDpAuxChCtlPowerRequest.mask());
      if (info_.version >= 35) return wait_bit(r_, time_, ctl, reg::kXelpdpDpAuxChCtlPowerStatus.mask(), false, kLtAuxDisableUs);
      {
        time_.delay_us(kAuxDisableDelayUs);
      }
      return PowerWellStatus::Ok;
    }
    case WellKind::Pica: {
      r_.clear_bits32(reg::kXe2lpdPicaPwCtl, reg::kXe2lpdPicaCtlPowerRequest.mask());
      return wait_bit(r_, time_, reg::kXe2lpdPicaPwCtl, reg::kXe2lpdPicaCtlPowerStatus.mask(), false, kPicaTimeoutUs);
    }
  }
  return PowerWellStatus::UnknownWell;
}

bool IntelDisplaySklPowerWells::enabled_locked(uint32_t index) {
  const WellDesc& well = wells_[index];
  switch (well.kind) {
    case WellKind::AlwaysOn: return true;
    case WellKind::Hsw:
    case WellKind::IclDdi:
    case WellKind::IclAux: {
      const Group g = group_of(well);
      uint32_t value = r_.read32(g.driver);
      if (value == 0xFFFFFFFFu) [[unlikely]] return false;
      // Skylake class: the DMC sets the BIOS request of PW1 and MISC_IO on DC exit; it counts as on.
      if (skylake_class(info_.platform) && (well.id == power::WellId::Pw1 || well.id == power::WellId::MiscIo)) value |= r_.read32(g.bios);
      const uint32_t both = req_bit(well.index) | state_bit(well.index);
      return (value & both) == both;
    }
    case WellKind::DcOff: {
      const uint32_t value = r_.read32(reg::kDcStateEn);
      return value != 0xFFFFFFFFu && (value & IntelDisplaySklDcStates::kStateMask) == 0;
    }
    case WellKind::BxtDpioCommon: return hooks_.dpio_common_enabled(well.instance);
    case WellKind::TcColdOff: return count_[index] != 0;   // pcode has no read-back of the block
    case WellKind::XelpdpAux: {
      const uint32_t ctl = xelpdp_aux_ctl(well.instance);
      if (ctl == reg::kNoRegister) [[unlikely]] return false;
      const uint32_t value = r_.read32(ctl);
      return value != 0xFFFFFFFFu && (value & reg::kXelpdpDpAuxChCtlPowerRequest.mask());
    }
    case WellKind::Pica: {
      const uint32_t value = r_.read32(reg::kXe2lpdPicaPwCtl);
      return value != 0xFFFFFFFFu && (value & reg::kXe2lpdPicaCtlPowerRequest.mask());
    }
  }
  return false;
}

PowerWellStatus IntelDisplaySklPowerWells::get(power::Domain domain) {
  kernel::ScopedMutex lock(mutex_);
  for (uint32_t i = 0; i < wells_.size(); ++i) {
    if (!wells_[i].domains.has(domain)) continue;
    if (count_[i]++ != 0) continue;
    const PowerWellStatus status = enable_locked(i);
    if (status == PowerWellStatus::Ok) continue;
    // Undo this call: this well's count, and the wells it already switched (in reverse).
    count_[i] = 0;
    for (uint32_t j = i; j-- > 0;) {
      if (!wells_[j].domains.has(domain)) continue;
      if (--count_[j] == 0) (void)disable_locked(j);
    }
    return status;
  }
  return PowerWellStatus::Ok;
}

PowerWellStatus IntelDisplaySklPowerWells::put(power::Domain domain) {
  kernel::ScopedMutex lock(mutex_);
  PowerWellStatus first = PowerWellStatus::Ok;
  for (uint32_t i = uint32_t(wells_.size()); i-- > 0;) {
    if (!wells_[i].domains.has(domain) || count_[i] == 0) continue;
    if (--count_[i] != 0) continue;
    const PowerWellStatus status = disable_locked(i);
    if (status != PowerWellStatus::Ok && first == PowerWellStatus::Ok) [[unlikely]] first = status;
  }
  return first;
}

PowerWellStatus IntelDisplaySklPowerWells::enable_well(uint32_t well) {
  if (well >= wells_.size()) [[unlikely]] return PowerWellStatus::UnknownWell;
  kernel::ScopedMutex lock(mutex_);
  return enable_locked(well);
}

PowerWellStatus IntelDisplaySklPowerWells::disable_well(uint32_t well) {
  if (well >= wells_.size()) [[unlikely]] return PowerWellStatus::UnknownWell;
  kernel::ScopedMutex lock(mutex_);
  return disable_locked(well);
}

bool IntelDisplaySklPowerWells::hardware_enabled(uint32_t well) {
  if (well >= wells_.size()) [[unlikely]] return false;
  kernel::ScopedMutex lock(mutex_);
  return enabled_locked(well);
}

void IntelDisplaySklPowerWells::take_over_bios_requests() {
  kernel::ScopedMutex lock(mutex_);
  uint32_t mask_main = 0, mask_aux = 0, mask_ddi = 0;
  for (const WellDesc& well : wells_) {
    if (well.index == power::kNoIndex) continue;
    switch (well.kind) {
      case WellKind::Hsw: mask_main |= req_bit(well.index); break;
      case WellKind::IclAux: mask_aux |= req_bit(well.index); break;
      case WellKind::IclDdi: mask_ddi |= req_bit(well.index); break;
      default: break;
    }
  }
  const struct {
    uint32_t bios, driver, mask;
  } groups[] = {{kMainBios, kMainDriver, mask_main}, {kAuxBios, kAuxDriver, mask_aux}, {kDdiBios, kDdiDriver, mask_ddi}};
  for (const auto& g : groups) {
    if (g.mask == 0) continue;
    const uint32_t bios = r_.read32(g.bios);
    if (bios == 0xFFFFFFFFu) [[unlikely]] return;
    const uint32_t moved = bios & g.mask;
    if (!moved) continue;
    const uint32_t driver = r_.read32(g.driver);
    if ((driver & moved) != moved) r_.write32(g.driver, driver | moved);
    r_.write32(g.bios, bios & ~moved);
  }
}

PowerWellStatus IntelDisplaySklPowerWells::sanitize() {
  kernel::ScopedMutex lock(mutex_);
  PowerWellStatus first = PowerWellStatus::Ok;
  for (uint32_t i = uint32_t(wells_.size()); i-- > 0;) {
    const WellDesc& well = wells_[i];
    if (count_[i] != 0 || (well.flags & power::kFlagAlwaysOn) || well.kind == WellKind::AlwaysOn) continue;
    if (!enabled_locked(i)) continue;
    const PowerWellStatus status = disable_locked(i);
    if (status != PowerWellStatus::Ok && first == PowerWellStatus::Ok) [[unlikely]] first = status;
  }
  return first;
}

}  // namespace hardware::intel_display_skl
