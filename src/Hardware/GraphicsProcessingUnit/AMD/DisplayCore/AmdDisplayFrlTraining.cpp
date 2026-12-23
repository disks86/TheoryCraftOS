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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayFrlTraining.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayStreamEncoder.hpp"

namespace hardware::amd_display {

namespace {

using S = AmdDisplayStatus;
using O = AmdDisplayFrlOutcome;
using G = AmdDcnGroup;

constexpr uint8_t kRateMask = 0x0F;
constexpr uint8_t kLaneDropRate = 0xF, kLaneFfeChange = 0xE, kLaneKeepGoing = 3;

// The four lane requests of 0x41/0x42: lane 0 = 0x41 [3:0], lane 1 = 0x41 [7:4], lane 2 = 0x42 [3:0], lane 3 = 0x42 [7:4]. On 3 lanes
// lane 3 counts as satisfied (0).
struct LaneRequests {
  uint8_t lane[4];
};
LaneRequests split(uint8_t ltp01, uint8_t ltp23, uint32_t lanes) {
  LaneRequests r{{uint8_t(ltp01 & 0xF), uint8_t(ltp01 >> 4), uint8_t(ltp23 & 0xF), uint8_t(ltp23 >> 4)}};
  if (lanes == 3) r.lane[3] = 0;
  return r;
}
bool any(const LaneRequests& r, uint32_t lanes, uint8_t value) {
  bool found = false;
  for (uint32_t i = 0; i < lanes; ++i) found |= r.lane[i] == value;
  return found;
}
bool all_zero(const LaneRequests& r) { return (r.lane[0] | r.lane[1] | r.lane[2] | r.lane[3]) == 0; }

}  // namespace

// --- SCDC -------------------------------------------------------------------------------------------------------------------------

bool amd_display_scdc_read(II2cBus& ddc, uint8_t offset, uint8_t* value) {
  uint8_t at = offset;
  II2cBus::Message messages[2] = {{kAmdDisplayScdcAddress, false, ByteView(&at, 1)}, {kAmdDisplayScdcAddress, true, ByteView(value, 1)}};
  return ddc.transfer(ArrayView<II2cBus::Message>(messages));
}

bool amd_display_scdc_write(II2cBus& ddc, uint8_t offset, uint8_t value) {
  uint8_t bytes[2] = {offset, value};
  II2cBus::Message messages[1] = {{kAmdDisplayScdcAddress, false, ByteView(bytes, 2)}};
  return ddc.transfer(ArrayView<II2cBus::Message>(messages));
}

// --- Training ---------------------------------------------------------------------------------------------------------------------

bool AmdDisplayFrlTrainer::apply_ffe(const AmdDisplayFrlPhyLink& link, uint32_t rate) {
  return phy_.set_ffe(link, amd_display_frl_ffe_preset(ffe_level_, ffe_type_), amd_display_frl_phy_clock_10khz(rate));
}

bool AmdDisplayFrlTrainer::step_ffe(const AmdDisplayFrlPhyLink& link, uint32_t rate) {
  ffe_level_ = ffe_level_ + 1 > max_ffe_ ? 0 : ffe_level_ + 1;
  return apply_ffe(link, rate);
}

AmdDisplayStatus AmdDisplayFrlTrainer::attempt(const AmdDisplayFrlPhyLink& link, uint32_t rate, const AmdDisplayFrlTrainingOptions& options,
                                               AmdDisplayFrlOutcome* outcome) {
  const AmdDisplayFrlRate* row = amd_display_frl_rate(rate);
  if (row == nullptr || link.lanes != row->lanes) [[unlikely]] return S::BadArgument;
  *outcome = O::Abort;
  test_mode_ = false;

  // 1. The source test request: the no-timeout test mode.
  if (!amd_display_scdc_read(ddc_, kScdcSourceTest, &source_test_)) [[unlikely]] return S::Ok;
  test_mode_ = options.no_timeout_test && (source_test_ & kScdcFltNoTimeout) != 0;

  // 2. FRL off at the sink; the sink and source versions.
  uint8_t config1 = 0, sink_version = 0;
  if (!amd_display_scdc_read(ddc_, kScdcConfig1, &config1)) [[unlikely]] return S::Ok;
  if ((config1 & kRateMask) != 0 && !amd_display_scdc_write(ddc_, kScdcConfig1, 0)) [[unlikely]] return S::Ok;
  if (!amd_display_scdc_read(ddc_, kScdcSinkVersion, &sink_version)) [[unlikely]] return S::Ok;
  if (sink_version == 0) {
    *outcome = O::NoFrl;
    return S::Ok;
  }
  if (sink_version == 1 && !amd_display_scdc_write(ddc_, kScdcSourceVersion, 1)) [[unlikely]] return S::Ok;

  // 3. FLT_READY (the document goes on after the 220 ms either way), FLT_UPDATE cleared, FFE level 0 of the requested type.
  const uint64_t ready_start = time_.now_us();
  for (;;) {
    uint8_t status0 = 0;
    if (!amd_display_scdc_read(ddc_, kScdcStatus0, &status0)) [[unlikely]] return S::Ok;
    if ((status0 & kScdcFltReady) != 0 || time_.now_us() - ready_start >= kReadyLimitUs) break;
    time_.delay_us(kPollUs);
  }
  if (!amd_display_scdc_write(ddc_, kScdcUpdate0, kScdcFltUpdate)) [[unlikely]] return S::Ok;
  ffe_level_ = 0;
  ffe_type_ = amd_display_frl_ffe_type(source_test_);
  const uint32_t rate_max = amd_display_frl_max_ffe(rate);
  max_ffe_ = options.ffe_limit < rate_max ? options.ffe_limit : rate_max;
  if (!apply_ffe(link, rate)) [[unlikely]] return S::Ok;

  // 4. The rate and the highest FFE level.
  if (!amd_display_scdc_write(ddc_, kScdcConfig1, uint8_t(rate | max_ffe_ << 4))) [[unlikely]] return S::Ok;

  // 5. The pattern loop.
  const uint64_t limit = test_mode_ ? options.test_limit_us : rate >= 7 ? kTrainingLimitFastUs : kTrainingLimitUs;
  const uint64_t start = time_.now_us();
  for (;;) {
    uint8_t update = 0;
    if (!amd_display_scdc_read(ddc_, kScdcUpdate0, &update)) [[unlikely]] return S::Ok;
    if (update & kScdcFltUpdate) {
      uint8_t ltp01 = 0, ltp23 = 0;
      if (!amd_display_scdc_read(ddc_, kScdcLtpLanes01, &ltp01) || !amd_display_scdc_read(ddc_, kScdcLtpLanes23, &ltp23) ||
          !amd_display_scdc_write(ddc_, kScdcUpdate0, kScdcFltUpdate)) [[unlikely]]
        return S::Ok;
      const LaneRequests r = split(ltp01, ltp23, link.lanes);
      if (all_zero(r)) {
        *outcome = O::Trained;
        return S::Ok;
      }
      if (any(r, link.lanes, kLaneDropRate)) {
        *outcome = O::DropRate;
        return S::Ok;
      }
      if (any(r, link.lanes, kLaneFfeChange)) {
        if (max_ffe_ == 0) {
          *outcome = O::DropRate;
          return S::Ok;
        }
        if (!step_ffe(link, rate)) [[unlikely]] return S::Ok;
      } else if (!any(r, link.lanes, kLaneKeepGoing)) {
        const S status = encoder_.set_training_patterns(ConstByteView(r.lane, link.lanes));
        if (status != S::Ok) [[unlikely]] return status;
      }
    }
    if (time_.now_us() - start >= limit) break;
    time_.delay_us(kPollUs);
  }
  // 6. Timeout: FRL off at the sink.
  if (!amd_display_scdc_write(ddc_, kScdcConfig1, 0)) [[unlikely]] return S::Ok;
  *outcome = O::Timeout;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayFrlTrainer::service_hpd_rx(const AmdDisplayFrlPhyLink& link, uint32_t rate, AmdDisplayFrlHpdRx* out) {
  *out = AmdDisplayFrlHpdRx{};
  const AmdDisplayFrlRate* row = amd_display_frl_rate(rate);
  if (row == nullptr || link.lanes != row->lanes) [[unlikely]] return S::BadArgument;
  uint8_t update = 0;
  if (!amd_display_scdc_read(ddc_, kScdcUpdate0, &update)) [[unlikely]] return S::Failed;
  if (update & kScdcFrlStart) {
    out->frl_start = true;
    if (!amd_display_scdc_write(ddc_, kScdcUpdate0, kScdcFrlStart)) [[unlikely]] return S::Failed;
  }
  if (update & kScdcSourceTestUpdate) {
    out->source_test_update = true;
    if (!amd_display_scdc_read(ddc_, kScdcSourceTest, &source_test_) || !amd_display_scdc_write(ddc_, kScdcUpdate0, kScdcSourceTestUpdate)) [[unlikely]]
      return S::Failed;
    out->source_test = source_test_;
  }
  if (update & kScdcFltUpdate) {
    out->flt_update = true;
    uint8_t ltp01 = 0, ltp23 = 0;
    if (!amd_display_scdc_read(ddc_, kScdcLtpLanes01, &ltp01) || !amd_display_scdc_read(ddc_, kScdcLtpLanes23, &ltp23) ||
        !amd_display_scdc_write(ddc_, kScdcUpdate0, kScdcFltUpdate)) [[unlikely]]
      return S::Failed;
    const LaneRequests r = split(ltp01, ltp23, link.lanes);
    if (any(r, link.lanes, kLaneFfeChange) && max_ffe_ != 0) {
      if (!step_ffe(link, rate)) [[unlikely]] return S::Failed;
      out->ffe_adjusted = true;
    } else {
      out->retrain = !all_zero(r);
    }
  }
  return S::Ok;
}

// --- Link bring-up ----------------------------------------------------------------------------------------------------------------

AmdDisplayStatus AmdDisplayFrlLink::off(const AmdDisplayFrlPhyLink& phy) {
  const S status = encoder_.disable();
  const bool phy_off = phy_.disable(phy);
  if (status != S::Ok) [[unlikely]] return status;
  return phy_off ? S::Ok : S::Failed;
}

AmdDisplayStatus AmdDisplayFrlLink::enable(const AmdDisplayFrlLinkConfig& config, AmdDisplayFrlLinkResult* result) {
  *result = AmdDisplayFrlLinkResult{};
  if (amd_display_frl_rate(config.rate) == nullptr || config.attempts == 0) [[unlikely]] return S::BadArgument;
  if (!encoder_.supported()) [[unlikely]] return S::NotSupported;
  uint32_t rate = config.rate;
  AmdDisplayFrlPhyLink phy = config.phy;
  bool trained = false;
  for (uint32_t attempt = 0; attempt < config.attempts && rate != 0; ++attempt) {
    if (attempt != 0) time_.delay_us(kRetryDelayUs);
    const AmdDisplayFrlRate* row = amd_display_frl_rate(rate);
    phy.lanes = row->lanes;
    phy.character_khz = row->character_khz;
    result->rate = rate;
    result->attempts = attempt + 1;
    // 1. The PHY at the rate; 2. the link encoder; 3. one training attempt.
    if (!phy_.enable(phy)) [[unlikely]] {
      result->outcome = O::Abort;
      return S::Failed;
    }
    S status = encoder_.setup(phy.lanes, config.ips_v2);
    if (status != S::Ok) [[unlikely]] {
      (void)off(phy);
      return status;
    }
    AmdDisplayFrlOutcome outcome = O::Abort;
    status = trainer_.attempt(phy, rate, config.training, &outcome);
    result->outcome = outcome;
    if (status != S::Ok) [[unlikely]] {
      (void)off(phy);
      return status;
    }
    if (outcome == O::Trained) {
      trained = true;
      break;
    }
    // Every other outcome turns the link output off again.
    status = off(phy);
    if (outcome == O::NoFrl) return status;
    if (outcome == O::Abort) [[unlikely]] return S::Failed;
    if (status != S::Ok) [[unlikely]] return status;
    rate = amd_display_frl_lower_rate(rate);
  }
  if (!trained) [[unlikely]] return S::Failed;

  // 4. The stream's clock: the source per 12.7, and the DTBCLK DTO at the pixel rate on DCN 3.1 to 3.6.
  AmdPixelClockPlan plan;
  S status = clock_.select_source(config.otg, AmdDisplayClockSignal::HdmiFrl, config.pixel_clock_100hz, config.bpc, config.encoding,
                                  config.dprefclk_khz, config.dtbclk, &plan);
  const G group = amd_dcn_group(version_);
  if (status == S::Ok && (group == G::Dcn31 || group == G::Dcn32 || group == G::Dcn35)) {
    AmdDtbclkDtoRequest request = config.dtbclk;
    request.hdmi = true;
    status = clock_.enable_dtbclk_dto(config.otg, request);
  }
  // 5. The output.
  if (status == S::Ok) status = encoder_.enable_output(config.rc_compress_disable);
  if (status != S::Ok) [[unlikely]] {
    (void)off(phy);
    return status;
  }
  // 6. FRL start, unless the sink asked for no timeouts.
  if ((trainer_.source_test() & kScdcFltNoTimeout) == 0) {
    for (uint32_t poll = 0; poll < kStartPolls; ++poll) {
      uint8_t update = 0;
      if (!amd_display_scdc_read(ddc_, kScdcUpdate0, &update)) [[unlikely]] {
        result->outcome = O::Abort;
        (void)off(phy);
        return S::Failed;
      }
      if (update & kScdcFrlStart) {
        result->frl_start_seen = true;
        if (!amd_display_scdc_write(ddc_, kScdcUpdate0, kScdcFrlStart)) [[unlikely]] {
          result->outcome = O::Abort;
          (void)off(phy);
          return S::Failed;
        }
        break;
      }
      if (update & kScdcFltUpdate) {   // the retrain is the HPD RX handling's
        if (!amd_display_scdc_write(ddc_, kScdcUpdate0, kScdcFltUpdate)) [[unlikely]] {
          result->outcome = O::Abort;
          (void)off(phy);
          return S::Failed;
        }
        break;
      }
      time_.delay_us(kStartPollUs);
    }
  }
  // 7. HDMISTREAMCLK (DCN 3.1 and later).
  if (amd_dcn_at_least_31(group)) {
    status = amd_display_frl_set_stream_clock(clock_, registers_, version_, config.otg, true);
    if (status != S::Ok) [[unlikely]] {
      (void)off(phy);
      return status;
    }
  }
  result->outcome = O::Trained;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayFrlLink::disable(const AmdDisplayFrlPhyLink& phy, uint32_t otg) {
  S status = S::Ok;
  if (amd_dcn_at_least_31(amd_dcn_group(version_))) status = amd_display_frl_set_stream_clock(clock_, registers_, version_, otg, false);
  const S link = off(phy);
  return status != S::Ok ? status : link;
}

}  // namespace hardware::amd_display
