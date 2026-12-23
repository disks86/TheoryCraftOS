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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklCore.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklWorkarounds.hpp"

namespace hardware::intel_display_skl {
namespace {

constexpr CoreStatus fail(CoreInitResult* result, uint8_t step, CoreStatus status) {
  result->failed_step = step;
  return status;
}

CoreStatus from_dc(DcStatus status) {
  return status == DcStatus::DeviceNotAnswering ? CoreStatus::DeviceNotAnswering : CoreStatus::DcState;
}
CoreStatus from_well(PowerWellStatus status) {
  return status == PowerWellStatus::DeviceNotAnswering ? CoreStatus::DeviceNotAnswering : CoreStatus::PowerWell;
}

}  // namespace

const char* core_status_name(CoreStatus status) {
  switch (status) {
    case CoreStatus::Ok: return "ok";
    case CoreStatus::DcState: return "DC states could not be disabled";
    case CoreStatus::PowerWell: return "a core power well did not switch";
    case CoreStatus::Cdclk: return "CD clock could not be programmed";
    case CoreStatus::Dbuf: return "DBUF slice did not follow its request";
    case CoreStatus::PmDemand: return "PM demand request failed";
    case CoreStatus::Dmc: return "DMC program could not be loaded";
    case CoreStatus::DeviceNotAnswering: return "device not answering";
  }
  return "?";
}

CoreStatus IntelDisplaySklCore::enable_well(power::WellId id, const char* name) {
  const int index = id != power::WellId::None ? p_.wells.find(id) : p_.wells.find(name);
  if (index < 0) return CoreStatus::Ok;   // the platform's list has no such well
  const PowerWellStatus status = p_.wells.enable_well(uint32_t(index));
  if (status != PowerWellStatus::Ok) [[unlikely]] return from_well(status);
  return CoreStatus::Ok;
}

void IntelDisplaySklCore::reset_handshake() {
  if (info_.version >= 35) return;   // neither bit on version 35
  const uint32_t pch_bit = reg::kResetPchHandshakeEnable.mask(), pica_bit = reg::kMtlResetPicaHandshakeEn.mask();
  // Broxton and Gemini Lake have no PCH (PchType::None): the bit must be 0 there.
  uint32_t value = pch_ != PchType::None ? pch_bit : 0u;
  uint32_t mask = pch_bit;
  if (info_.version >= 14) {
    value |= pica_bit;
    mask |= pica_bit;
  }
  r_.update32(reg::kHswNdeRstwrnOpt, mask, value);
}

uint32_t IntelDisplaySklCore::wait_snps_calibration() {
  if (info_.platform != Platform::Dg2) return 0;
  uint32_t failed = 0;
  for (uint8_t phy = kPhyA; phy <= kPhyE; ++phy) {
    bool present = false;
    for (uint8_t port = 0; port < kPortCount; ++port) present |= info_.has_port(port) && port_to_phy(info_, port) == phy;
    if (!present) continue;
    if (!r_.poll32(reg::Dg2PhyMisc(phy), reg::kDg2PhyDpTxAckMask.mask(), 0, time_, kSnpsCalibrationUs, kSnpsPollUs)) [[unlikely]] {
      failed |= 1u << phy;
    }
  }
  return failed;
}

CoreStatus IntelDisplaySklCore::init(const CoreInitOptions& options, CoreInitResult* result) {
  *result = CoreInitResult{};
  // Step 1: DC states off, then the DC-off domain held for the sequence.
  DcStatus dc = p_.dc.sync();
  if (dc == DcStatus::Ok) dc = p_.dc.set_state(0);
  if (dc != DcStatus::Ok) [[unlikely]] return fail(result, 1, from_dc(dc));
  const PowerWellStatus held = p_.wells.get(power::Domain::DcOff);
  if (held != PowerWellStatus::Ok) [[unlikely]] return fail(result, 1, from_well(held));
  const CoreStatus status = init_locked(options, result);
  (void)p_.wells.put(power::Domain::DcOff);
  initialised_ = status == CoreStatus::Ok;
  return status;
}

CoreStatus IntelDisplaySklCore::init_locked(const CoreInitOptions& options, CoreInitResult* result) {
  using W = Workaround;
  // Step 2.
  if (workaround_applies(info_, pch_, W::Wa14011294188)) r_.set_bits32(reg::kSouthDspclkGateD, reg::kPchDpmgunitClockGateDisable.mask());
  // Step 3.
  reset_handshake();
  // Step 4.
  if (info_.version >= 11 && info_.version <= 13) result->combo_phys_programmed = p_.combo.init_all();
  // Step 5.
  CoreStatus status = enable_well(power::WellId::Pw1, nullptr);
  if (status == CoreStatus::Ok && info_.version <= 10) status = enable_well(power::WellId::MiscIo, nullptr);
  if (status == CoreStatus::Ok && info_.version >= 20 && options.pica) {
    for (uint32_t i = 0; i < p_.wells.wells().size(); ++i) {
      if (p_.wells.wells()[i].kind != power::WellKind::Pica) continue;
      const PowerWellStatus pica = p_.wells.enable_well(i);
      if (pica != PowerWellStatus::Ok) [[unlikely]] status = from_well(pica);
      break;
    }
  }
  if (status != CoreStatus::Ok) [[unlikely]] return fail(result, 5, status);
  if (info_.version == 14) r_.clear_bits32(reg::kDcStateEn, reg::kHoldPhyPg1Latch.mask() | reg::kHoldPhyClkreqPg1Latch.mask());
  // (Version 30+: EDP_ON_TYPEC was read by identify(), DisplayInfo::edp_on_type_c.)
  // Step 6.
  const CdclkStatus cd = p_.cdclk.init(&result->cdclk_kept);
  if (cd != CdclkStatus::Ok) [[unlikely]] {
    return fail(result, 6, cd == CdclkStatus::DeviceNotAnswering ? CoreStatus::DeviceNotAnswering : CoreStatus::Cdclk);
  }
  // Step 7.
  p_.dbuf.init_trackers();
  // Step 8.
  const uint8_t slices = uint8_t(p_.dbuf.enabled_slices() | kDbufS1);
  const DbufStatus db = p_.dbuf.set_slices(slices);
  if (db != DbufStatus::Ok) [[unlikely]] {
    return fail(result, 8, db == DbufStatus::DeviceNotAnswering ? CoreStatus::DeviceNotAnswering : CoreStatus::Dbuf);
  }
  result->dbuf_slices = slices;
  if (info_.version >= 14) {
    const PmDemandStatus pm = p_.pm_demand.init(slices);
    if (pm != PmDemandStatus::Ok) [[unlikely]] {
      return fail(result, 8, pm == PmDemandStatus::DeviceNotAnswering ? CoreStatus::DeviceNotAnswering : CoreStatus::PmDemand);
    }
  }
  // Step 9.
  if (info_.version >= 11 && info_.version <= 13 && info_.platform != Platform::AlderLakeP) p_.dbuf.init_abox_credits();
  // Step 10 (NotSupported: the part has no BW buddy in use).
  if (info_.version >= 12 && (!info_.discrete || info_.platform == Platform::Dg1)) {
    (void)p_.dbuf.program_bw_buddy(options.dram, options.dram_channels);
  }
  // Step 11.
  result->snps_uncalibrated = wait_snps_calibration();
  // Step 12 (open point of section 19: the named bit is set, the reference's bit 0 is not).
  if (info_.platform == Platform::Battlemage) r_.set_bits32(reg::kChickenMisc2, reg::kBmgDarbHalfBlkEndBurst.mask());
  // Step 13.
  if (options.resume && p_.dmc && p_.dmc->ready()) {
    if (!p_.dmc->load(options.pipe_dmcs)) [[unlikely]] return fail(result, 13, CoreStatus::Dmc);
    p_.dc.set_dmc_loaded(true);
    result->dmc_loaded = true;
  }
  // Steps 14-16.
  if (workaround_applies(info_, pch_, W::Wa14011508470)) {
    r_.set_bits32(reg::kGen11ChickenDcpr2, reg::kDcprClearMemstatDis.mask() | reg::kDcprSendRespImm.mask() | reg::kDcprMaskLpmode.mask() |
                                                reg::kDcprMaskMaxlatencyMemupClr.mask());
  }
  if (workaround_applies(info_, pch_, W::Wa14011503030)) r_.write32(reg::kXelpdDisplayErrFatalMask, kDisplayErrFatalMaskAll);
  if (workaround_applies(info_, pch_, W::Wa15013987218)) {
    r_.set_bits32(reg::kSouthDspclkGateD, reg::kPchGmbusunitClockGateDisable.mask());
    r_.clear_bits32(reg::kSouthDspclkGateD, reg::kPchGmbusunitClockGateDisable.mask());
  }
  // 15.5: after the core is up, before outputs.
  p_.gating.init();
  return CoreStatus::Ok;
}

CoreStatus IntelDisplaySklCore::uninit() {
  initialised_ = false;
  const DcStatus dc = p_.dc.set_state(0);
  if (dc != DcStatus::Ok) [[unlikely]] return from_dc(dc);
  if (info_.version >= 13 && info_.platform != Platform::Dg2) p_.dbuf.mbus_unjoin();
  const DbufStatus db = p_.dbuf.set_slices(0);
  CoreStatus first = CoreStatus::Ok;
  if (db != DbufStatus::Ok) [[unlikely]] first = db == DbufStatus::DeviceNotAnswering ? CoreStatus::DeviceNotAnswering : CoreStatus::Dbuf;
  const CdclkStatus cd = p_.cdclk.uninit();
  if (cd != CdclkStatus::Ok && first == CoreStatus::Ok) [[unlikely]] {
    first = cd == CdclkStatus::DeviceNotAnswering ? CoreStatus::DeviceNotAnswering : CoreStatus::Cdclk;
  }
  const int pw1 = p_.wells.find(power::WellId::Pw1);
  if (pw1 >= 0) {
    const PowerWellStatus off = p_.wells.disable_well(uint32_t(pw1));
    if (off != PowerWellStatus::Ok && first == CoreStatus::Ok) [[unlikely]] first = from_well(off);
    time_.delay_us(kPw1OffSettleUs);
  }
  if (info_.version >= 11 && info_.version <= 13) p_.combo.uninit_all();
  return first;
}

}  // namespace hardware::intel_display_skl
