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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyCdclk.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacySidebandRegisters.hpp"

namespace hardware::intel_display_legacy {

namespace {

constexpr uint32_t div_round(uint64_t value, uint64_t divisor) { return static_cast<uint32_t>((value + divisor / 2) / divisor); }

// The LCPLL_CTL bits of which only LCPLL_PLL_LOCK may be set before a Broadwell change (step 2).
constexpr uint32_t kLcpllStateBits = reg::kLcpllPllDisable | reg::kLcpllPllLock | reg::kLcpllCdClockDisable | reg::kLcpllRootCdClockDisable |
                                     reg::kLcpllCd2xClockDisable | reg::kLcpllPowerDownAllow | reg::kLcpllCdSourceFclk;
constexpr uint32_t kLcpllFrequencyMask = 3u << 26;

// The voltage level of the clock the LCPLL frequency field selects (used to give pcode back the current level).
// Field 0 (450000) has level 0, 1 (540000) level 1, 2 (337500) level 2, 3 (675000) level 3: the level equals the field.
uint8_t bdw_level_of_field(uint32_t lcpll_ctl) { return static_cast<uint8_t>((lcpll_ctl >> 26) & 3u); }

DisplayStatus bdw_set_cdclk(const DisplayIo& io, const CdclkChoice& choice) {
  const Optional<uint32_t> field = cdclk::bdw_lcpll_frequency(choice.cdclk);
  const Optional<uint8_t> level = cdclk::bdw_voltage_level(choice.cdclk);
  if (!field.has_value() || !level.has_value() || *level != choice.voltage_level) [[unlikely]] return DisplayStatus::InvalidArgument;
  Sideband* sideband = io.sideband();
  if (sideband == nullptr) [[unlikely]] return DisplayStatus::NoSideband;
  const uint32_t lcpll = io.read(reg::kLcpllCtl);
  if (lcpll == 0xFFFFFFFFu) [[unlikely]] return DisplayStatus::DeviceGone;
  if ((lcpll & kLcpllStateBits) != reg::kLcpllPllLock) [[unlikely]] return DisplayStatus::WrongState;
  const uint8_t current_level = bdw_level_of_field(lcpll);

  // Step 1: ask pcode; on failure nothing changes.
  uint8_t error = 0;
  SidebandStatus sb = sideband->pcode_write(pcode::kDisplayFrequencyChange, 0, &error);
  if (sb != SidebandStatus::Ok) [[unlikely]] return from_sideband(sb);

  // Step 3: move the CDCLK to FCLK while the LCPLL divider changes.
  (void)io.modify(reg::kLcpllCtl, 0, reg::kLcpllCdSourceFclk);
  if (!io.wait(reg::kLcpllCtl, reg::kLcpllCdSourceFclkDone, reg::kLcpllCdSourceFclkDone, cdclk::kFclkSwitchTimeoutUs, 1)) [[unlikely]] {
    (void)io.modify(reg::kLcpllCtl, reg::kLcpllCdSourceFclk, 0);
    (void)sideband->pcode_write(pcode::kDeWriteFrequency, current_level, &error);
    return DisplayStatus::Timeout;
  }
  // Step 4: the new frequency.
  (void)io.modify(reg::kLcpllCtl, kLcpllFrequencyMask, *field);
  // Step 5: back to the LCPLL.
  (void)io.modify(reg::kLcpllCtl, reg::kLcpllCdSourceFclk, 0);
  const bool returned = io.wait(reg::kLcpllCtl, reg::kLcpllCdSourceFclkDone, 0, cdclk::kFclkReturnTimeoutUs, 1);
  // Step 6: CDCLK_FREQ in MHz minus 1.
  io.write(reg::kCdclkFreq, cdclk::cdclk_freq_value(choice.cdclk));
  // Step 7: the new voltage level.
  sb = sideband->pcode_write(pcode::kDeWriteFrequency, *level, &error);
  if (sb != SidebandStatus::Ok) [[unlikely]] return from_sideband(sb);
  if (!returned) [[unlikely]] return DisplayStatus::Timeout;
  return DisplayStatus::Ok;
}

// Writes the Punit DSPSSPM guarantee field and waits for the status field to report the same level.
DisplayStatus punit_frequency(const DisplayIo& io, uint32_t guarantee_mask, uint32_t guarantee_shift, uint32_t status_mask,
                              uint32_t status_shift, uint8_t level) {
  Sideband* sideband = io.sideband();
  const uint32_t address = sb::address(sb::kPunitRegDspsspm);
  SidebandStatus status = sideband->iosf_update(iosf::kPunit, address, guarantee_mask, (uint32_t{level} << guarantee_shift) & guarantee_mask);
  if (status != SidebandStatus::Ok) [[unlikely]] return from_sideband(status);
  const uint32_t want = (uint32_t{level} << status_shift) & status_mask;
  const bool done = driver::IRegisterSpace::poll(io.time(), cdclk::kPunitTimeoutUs, cdclk::kPunitPollUs, [&] {
    uint32_t value = 0;
    status = sideband->iosf_read(iosf::kPunit, address, &value);
    return status != SidebandStatus::Ok || (value & status_mask) == want;
  });
  if (status != SidebandStatus::Ok) [[unlikely]] return from_sideband(status);
  if (!done) [[unlikely]] return DisplayStatus::Timeout;
  return DisplayStatus::Ok;
}

DisplayStatus vlv_cck_divider(const DisplayIo& io, uint32_t divider) {
  Sideband* sideband = io.sideband();
  const uint32_t address = sb::address(sb::kCckDisplayClockControl);
  SidebandStatus status = sideband->iosf_update(iosf::kCck, address, 0x1Fu, divider);
  if (status != SidebandStatus::Ok) [[unlikely]] return from_sideband(status);
  const bool done = driver::IRegisterSpace::poll(io.time(), cdclk::kCckTimeoutUs, cdclk::kCckPollUs, [&] {
    uint32_t value = 0;
    status = sideband->iosf_read(iosf::kCck, address, &value);
    return status != SidebandStatus::Ok || ((value >> 8) & 0x1Fu) == divider;
  });
  if (status != SidebandStatus::Ok) [[unlikely]] return from_sideband(status);
  if (!done) [[unlikely]] return DisplayStatus::Timeout;
  return DisplayStatus::Ok;
}

// The CDCLK values Valleyview and Cherryview can run (section 7.5 choice rules).
bool vlv_chv_valid(Platform platform, uint32_t cdclk_khz, uint32_t vco_khz) {
  const uint32_t freq_320 = (uint64_t{vco_khz} * 2) % 320000 != 0 ? 333333u : 320000u;
  const bool common = cdclk_khz == 200000 || cdclk_khz == 266667 || cdclk_khz == freq_320;
  return common || (platform == Platform::Valleyview && cdclk_khz == 400000);
}

}  // namespace

Optional<cdclk::PfiWrites> cdclk::pfi_writes(Platform platform, uint32_t cdclk_khz, uint32_t czclk_khz) {
  if (platform != Platform::Valleyview && platform != Platform::Cherryview) [[unlikely]] return {};
  const bool cherryview = platform == Platform::Cherryview;
  const uint32_t default_credit = pfi_credit(cherryview ? 12u : 8u);
  const uint32_t fast = cherryview ? reg::kPfiCredit63 : pfi_credit(15u);
  const uint32_t credits = cdclk_khz >= czclk_khz ? fast : default_credit;
  return PfiWrites{reg::kVgaFastModeDisable | default_credit, reg::kVgaFastModeDisable | credits | reg::kPfiCreditResend};
}

DisplayStatus program_pfi_credits(const DisplayIo& io, uint32_t cdclk_khz, uint32_t vco_khz) {
  const Platform platform = io.platform();
  if (platform != Platform::Valleyview && platform != Platform::Cherryview) [[unlikely]] return DisplayStatus::WrongPlatform;
  Sideband* sideband = io.sideband();
  if (sideband == nullptr) [[unlikely]] return DisplayStatus::NoSideband;
  uint32_t control = 0;
  const SidebandStatus status = sideband->iosf_read(iosf::kCck, sb::address(sb::kCckCzClockControl), &control);
  if (status != SidebandStatus::Ok) [[unlikely]] return from_sideband(status);
  const uint32_t czclk = cck_clock(vco_khz, control);
  const Optional<cdclk::PfiWrites> writes = cdclk::pfi_writes(platform, cdclk_khz, czclk);
  if (!writes.has_value()) [[unlikely]] return DisplayStatus::WrongPlatform;
  io.write(reg::kGciControl, writes->first);
  io.write(reg::kGciControl, writes->second);
  return DisplayStatus::Ok;
}

DisplayStatus set_cdclk(const DisplayIo& io, const CdclkChoice& choice, uint32_t vco_khz) {
  const Platform platform = io.platform();
  if (platform == Platform::Broadwell) return bdw_set_cdclk(io, choice);
  if (platform != Platform::Valleyview && platform != Platform::Cherryview) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (vco_khz == 0 || !vlv_chv_valid(platform, choice.cdclk, vco_khz)) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (io.sideband() == nullptr) [[unlikely]] return DisplayStatus::NoSideband;

  DisplayStatus status;
  if (platform == Platform::Valleyview) {
    const uint8_t level = choice.cdclk >= 320000 ? 2 : (choice.cdclk >= 266667 ? 1 : 0);
    if (level != choice.voltage_level) [[unlikely]] return DisplayStatus::InvalidArgument;
    status = punit_frequency(io, cdclk::kVlvGuaranteeMask, cdclk::kVlvGuaranteeShift, cdclk::kVlvStatusMask, cdclk::kVlvStatusShift, level);
    if (status != DisplayStatus::Ok) [[unlikely]] return status;
    if (choice.cdclk == 400000) {
      status = vlv_cck_divider(io, div_round(uint64_t{vco_khz} * 2, choice.cdclk) - 1);
      if (status != DisplayStatus::Ok) [[unlikely]] return status;
    }
    const SidebandStatus sb_status =
        io.sideband()->iosf_update(iosf::kBunit, sb::address(sb::kBunitRegBisoc), cdclk::kBisocMask, cdclk::bisoc_value(choice.cdclk));
    if (sb_status != SidebandStatus::Ok) [[unlikely]] return from_sideband(sb_status);
  } else {
    const uint32_t level = div_round(uint64_t{vco_khz} * 2, choice.cdclk) - 1;
    if (level != choice.voltage_level || level > 0x1F) [[unlikely]] return DisplayStatus::InvalidArgument;
    status = punit_frequency(io, cdclk::kChvGuaranteeMask, cdclk::kChvGuaranteeShift, cdclk::kChvStatusMask, cdclk::kChvStatusShift,
                             static_cast<uint8_t>(level));
    if (status != DisplayStatus::Ok) [[unlikely]] return status;
  }
  return program_pfi_credits(io, choice.cdclk, vco_khz);
}

}  // namespace hardware::intel_display_legacy
