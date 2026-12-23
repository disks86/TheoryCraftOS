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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklBxtPhy.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPhyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"

namespace hardware::intel_display_skl {
namespace {

// Per PHY index: the BXT_P_CR_GT_DISP_PWRON bit (12.6.2) and the RCOMP source.
constexpr uint32_t kBxtPowerOn[3] = {1u << 0, 1u << 1, 0};
constexpr uint32_t kGlkPowerOn[3] = {1u << 0, 1u << 3, 1u << 1};
constexpr uint8_t kBxtRcomp[3] = {1, IntelDisplaySklBxtPhy::kNoPhy, IntelDisplaySklBxtPhy::kNoPhy};
constexpr uint8_t kGlkRcomp[3] = {1, IntelDisplaySklBxtPhy::kNoPhy, 1};
// Ports A, B, C -> PHY and channel (the same mapping as the port PLLs of 12.4.2).
constexpr uint8_t kBxtPortPhy[3] = {1, 0, 0}, kBxtPortChannel[3] = {0, 0, 1}, kGlkPortPhy[3] = {1, 0, 2};

constexpr uint32_t dw28_bits() {
  return phy::kOcl1PowerDownEn.mask() | phy::kDw28OldoDynPwrDownEn.mask() | phy::kSusClkConfig.place(3);
}
constexpr uint32_t grc_override_bits() { return phy::kGrcDis.mask() | phy::kGrcRdyOvrd.mask(); }
constexpr uint32_t grc_copy(uint8_t code) { return phy::GrcCodeFast(code) | phy::GrcCodeSlow(code) | phy::GrcCodeNom(code); }
constexpr uint32_t grc_copy_mask() {
  return phy::kGrcCodeFastMask.mask() | phy::kGrcCodeSlowMask.mask() | phy::kGrcCodeNomMask.mask();
}

// TX_DW14_LN of a lane: the lane-0 register of the PHY plus the channel and lane offsets (lanes 0-1 at +0/+0x80, 2-3 at
// +0x200/+0x280; the companion's per-lane list).
uint32_t tx_dw14(uint32_t phy_index, uint32_t channel, uint32_t lane) {
  const uint32_t base = phy::BxtPortCl1cmDw0(phy_index);   // the PHY's base
  return base + 0x538u + channel * 0x400u + (lane >> 1) * 0x200u + (lane & 1u) * 0x80u;
}

}  // namespace

const char* bxt_phy_status_name(BxtPhyStatus status) {
  switch (status) {
    case BxtPhyStatus::Ok: return "ok";
    case BxtPhyStatus::NoSuchPhy: return "no such DPIO PHY";
    case BxtPhyStatus::PowerGoodTimeout: return "PHY power good timed out";
    case BxtPhyStatus::GrcTimeout: return "GRC calibration timed out";
    case BxtPhyStatus::SourceFailed: return "RCOMP source PHY failed";
  }
  return "?";
}

uint8_t IntelDisplaySklBxtPhy::phy_count() const {
  if (info_.platform == Platform::Broxton) return 2;
  return info_.platform == Platform::GeminiLake ? 3 : 0;
}

bool IntelDisplaySklBxtPhy::dual_channel(uint8_t phy) const { return info_.platform == Platform::Broxton && phy == 0; }

uint8_t IntelDisplaySklBxtPhy::rcomp_source(uint8_t phy) const {
  if (phy >= phy_count()) [[unlikely]] return kNoPhy;
  return info_.platform == Platform::GeminiLake ? kGlkRcomp[phy] : kBxtRcomp[phy];
}

uint32_t IntelDisplaySklBxtPhy::power_on_bit(uint8_t phy) const {
  if (phy >= phy_count()) [[unlikely]] return 0;
  return info_.platform == Platform::GeminiLake ? kGlkPowerOn[phy] : kBxtPowerOn[phy];
}

uint8_t IntelDisplaySklBxtPhy::phy_of_well(uint8_t well_instance) const {
  if (well_instance >= phy_count()) [[unlikely]] return kNoPhy;
  // Well instance = port (A, BC/B, C): the PHY of that port.
  return info_.platform == Platform::GeminiLake ? kGlkPortPhy[well_instance] : kBxtPortPhy[well_instance];
}

bool IntelDisplaySklBxtPhy::port_phy(uint8_t port, uint32_t* phy_index, uint32_t* channel) const {
  if (!broxton_class() || port > kPortC || !info_.has_port(port)) [[unlikely]] return false;
  const bool glk = info_.platform == Platform::GeminiLake;
  *phy_index = glk ? kGlkPortPhy[port] : kBxtPortPhy[port];
  *channel = glk ? 0u : kBxtPortChannel[port];
  return true;
}

bool IntelDisplaySklBxtPhy::is_enabled(uint8_t phy) {
  const uint32_t bit = power_on_bit(phy);
  if (bit == 0) [[unlikely]] return false;
  if ((r_.read32(reg::kBxtPCrGtDispPwron) & bit) == 0) return false;
  const uint32_t dw0 = r_.read32(phy::BxtPortCl1cmDw0(phy));
  if ((dw0 & (phy::kPhyPowerGood.mask() | phy::kPhyReserved.mask())) != phy::kPhyPowerGood.mask()) return false;
  return (r_.read32(reg::BxtPhyCtlFamily(phy)) & reg::kCommonResetDis.mask()) != 0;
}

bool IntelDisplaySklBxtPhy::verify(uint8_t phy) {
  if (!is_enabled(phy)) return false;
  bool ok = (r_.read32(phy::BxtPortCl1cmDw28(phy)) & dw28_bits()) == dw28_bits();
  if (dual_channel(phy)) ok &= (r_.read32(phy::BxtPortCl2cmDw6(phy)) & phy::kDw6OldoDynPwrDownEn.mask()) != 0;
  const uint8_t source = rcomp_source(phy);
  if (source != kNoPhy) {
    // The code the PHY should carry: the one copied last, else the source's current calibration result.
    const uint8_t code = grc_known_ ? grc_code_ : uint8_t(phy::kGrcCodeMask.take(r_.read32(phy::BxtPortRefDw6(source))));
    ok &= (r_.read32(phy::BxtPortRefDw6(phy)) & grc_copy_mask()) == grc_copy(code);
    ok &= (r_.read32(phy::BxtPortRefDw8(phy)) & grc_override_bits()) == grc_override_bits();
  }
  return ok;
}

BxtPhyStatus IntelDisplaySklBxtPhy::program(uint8_t phy) {
  if (is_enabled(phy)) {
    if (verify(phy)) return BxtPhyStatus::Ok;
    ++reprogrammed_;   // enabled with the wrong settings: run the whole sequence again
  }
  // 1. Power on, then PHY_POWER_GOOD.
  r_.set_bits32(reg::kBxtPCrGtDispPwron, power_on_bit(phy));
  if (!r_.poll32(phy::BxtPortCl1cmDw0(phy), phy::kPhyPowerGood.mask(), phy::kPhyPowerGood.mask(), time_, kPowerGoodTimeoutUs, kPollUs)) [[unlikely]] {
    return BxtPhyStatus::PowerGoodTimeout;
  }
  // 2. IREF offsets.
  r_.update32(phy::BxtPortCl1cmDw9(phy), phy::kIref0rcOffsetMask.mask(), phy::Iref0rcOffset(kIrefOffset));
  r_.update32(phy::BxtPortCl1cmDw10(phy), phy::kIref1rcOffsetMask.mask(), phy::Iref1rcOffset(kIrefOffset));
  // 3. Common lane power-down.
  r_.update32(phy::BxtPortCl1cmDw28(phy), dw28_bits(), dw28_bits());
  if (dual_channel(phy)) r_.set_bits32(phy::BxtPortCl2cmDw6(phy), phy::kDw6OldoDynPwrDownEn.mask());
  // 4. GRC code from the RCOMP source.
  const uint8_t source = rcomp_source(phy);
  if (source != kNoPhy) {
    if (!r_.poll32(phy::BxtPortRefDw3(source), phy::kGrcDone.mask(), phy::kGrcDone.mask(), time_, kGrcTimeoutUs, kPollUs)) [[unlikely]] {
      return BxtPhyStatus::GrcTimeout;
    }
    grc_code_ = uint8_t(phy::kGrcCodeMask.take(r_.read32(phy::BxtPortRefDw6(source))));
    grc_known_ = true;
    r_.update32(phy::BxtPortRefDw6(phy), grc_copy_mask(), grc_copy(grc_code_));
    r_.set_bits32(phy::BxtPortRefDw8(phy), grc_override_bits());
  }
  // 5. Release the common reset (Gemini Lake after 20 us).
  if (info_.platform == Platform::GeminiLake) time_.delay_us(kGlkResetDelayUs);
  r_.set_bits32(reg::BxtPhyCtlFamily(phy), reg::kCommonResetDis.mask());
  return BxtPhyStatus::Ok;
}

BxtPhyStatus IntelDisplaySklBxtPhy::init(uint8_t phy) {
  if (phy >= phy_count()) [[unlikely]] return BxtPhyStatus::NoSuchPhy;
  const uint8_t source = rcomp_source(phy);
  // The GRC code is copied from the source, so the source must be up: bring it up for the copy and take it down again after.
  const bool source_was_enabled = source == kNoPhy || is_enabled(source);
  // uninit() fails only for a PHY index out of range, and both indices were checked above: its result carries nothing here.
  if (!source_was_enabled) {
    if (program(source) != BxtPhyStatus::Ok) [[unlikely]] {
      (void)uninit(source);
      return BxtPhyStatus::SourceFailed;
    }
  }
  const BxtPhyStatus status = program(phy);
  if (status != BxtPhyStatus::Ok) [[unlikely]] (void)uninit(phy);   // not left half powered
  if (!source_was_enabled) (void)uninit(source);
  return status;
}

BxtPhyStatus IntelDisplaySklBxtPhy::uninit(uint8_t phy) {
  if (phy >= phy_count()) [[unlikely]] return BxtPhyStatus::NoSuchPhy;
  r_.clear_bits32(reg::BxtPhyCtlFamily(phy), reg::kCommonResetDis.mask());
  r_.clear_bits32(reg::kBxtPCrGtDispPwron, power_on_bit(phy));
  return BxtPhyStatus::Ok;
}

BxtPhyStatus IntelDisplaySklBxtPhy::power_well(uint8_t well_instance, bool on) {
  const uint8_t phy = phy_of_well(well_instance);
  if (phy == kNoPhy) [[unlikely]] return BxtPhyStatus::NoSuchPhy;
  return on ? init(phy) : uninit(phy);
}

bool IntelDisplaySklBxtPhy::well_enabled(uint8_t well_instance) {
  const uint8_t phy = phy_of_well(well_instance);
  return phy != kNoPhy && is_enabled(phy);
}

uint8_t IntelDisplaySklBxtPhy::lane_optim_mask(uint32_t lane_count) {
  // 1 lane: none; 2 lanes: lanes 0 and 2; 4 lanes: lanes 0, 2 and 3.
  constexpr uint8_t kMask[5] = {0, 0, 0x5, 0x5, 0xD};
  return lane_count < 5 ? kMask[lane_count] : 0;
}

BxtPhyStatus IntelDisplaySklBxtPhy::set_lane_optim(uint8_t port, uint8_t mask) {
  uint32_t phy_index, channel;
  if (!port_phy(port, &phy_index, &channel)) [[unlikely]] return BxtPhyStatus::NoSuchPhy;
  for (uint32_t lane = 0; lane < 4; ++lane) {
    const uint32_t set = (mask >> lane) & 1u ? phy::kLatencyOptim.mask() : 0u;
    r_.update32(tx_dw14(phy_index, channel, lane), phy::kLatencyOptim.mask(), set);
  }
  return BxtPhyStatus::Ok;
}

BxtPhyStatus IntelDisplaySklBxtPhy::lane_optim(uint8_t port, uint8_t* mask) {
  uint32_t phy_index, channel;
  if (!port_phy(port, &phy_index, &channel)) [[unlikely]] return BxtPhyStatus::NoSuchPhy;
  uint8_t result = 0;
  for (uint32_t lane = 0; lane < 4; ++lane) {
    result |= uint8_t(((r_.read32(tx_dw14(phy_index, channel, lane)) & phy::kLatencyOptim.mask()) != 0) << lane);
  }
  *mask = result;
  return BxtPhyStatus::Ok;
}

BxtPhyStatus IntelDisplaySklBxtPhy::lane_status(uint8_t port, BxtLaneStatus* status) {
  uint32_t phy_index, channel;
  if (!port_phy(port, &phy_index, &channel)) [[unlikely]] return BxtPhyStatus::NoSuchPhy;
  const uint32_t ctl = r_.read32(reg::BxtPhyCtl(port));
  status->lane_enabled = (ctl & reg::kBxtPhyLaneEnabled.mask()) != 0;
  status->lane_powerdown_ack = (ctl & reg::kBxtPhyLanePowerdownAck.mask()) != 0;
  status->common_lane_powerdown_ack = (ctl & reg::kBxtPhyCmnlanePowerdownAck.mask()) != 0;
  return BxtPhyStatus::Ok;
}

}  // namespace hardware::intel_display_skl
